#include "core/local_update_channel.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "absl/status/status.h"
#include "core/source_artifact_publisher.h"
#include "unique_temp_path.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;
using ::testing::HasSubstr;

class ScopedEnvVar {
 public:
  ScopedEnvVar(const char* name, const std::string& val) : name_(name) {
    if (const char* cur = std::getenv(name)) {
      prev_ = std::string(cur);
    }
    Set(val);
  }
  ~ScopedEnvVar() {
    if (prev_.has_value()) {
      Set(*prev_);
    } else {
      Unset();
    }
  }

 private:
  void Set(const std::string& val) {
#ifdef _WIN32
    _putenv_s(name_.c_str(), val.c_str());
#else
    setenv(name_.c_str(), val.c_str(), 1);
#endif
  }
  void Unset() {
#ifdef _WIN32
    _putenv_s(name_.c_str(), "");
#else
    unsetenv(name_.c_str());
#endif
  }

  std::string name_;
  std::optional<std::string> prev_;
};

class ScopedDir {
 public:
  explicit ScopedDir(fs::path path) : path_(std::move(path)) {
    fs::create_directories(path_);
  }
  ~ScopedDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

void WriteText(const fs::path& path, const std::string& content) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out << content;
  ASSERT_TRUE(out.good()) << path;
}

TEST(LocalUpdateChannelTest, ReportsNotFoundWhenChannelMissing) {
  ScopedDir dir(yaze::test::UniqueTempPath("local_update_missing"));
  const auto status =
      CheckLocalUpdateChannel(dir.path() / "missing", std::string(64, 'a'));
  EXPECT_EQ(status.status().code(), absl::StatusCode::kNotFound);
}

TEST(LocalUpdateChannelTest, RejectsMalformedDigest) {
  ScopedDir dir(yaze::test::UniqueTempPath("local_update_bad_digest"));
  WriteText(dir.path() / "yaze.sha256", "not-a-sha256  yaze.app\n");
  WriteText(dir.path() / "yaze.app" / "Contents" / "MacOS" / "yaze", "bin");
  const auto status = CheckLocalUpdateChannel(dir.path(), std::string(64, 'a'));
  EXPECT_EQ(status.status().code(), absl::StatusCode::kFailedPrecondition);
}

TEST(LocalUpdateChannelTest, ComparesStagedDigestAgainstRunningBinary) {
  ScopedDir dir(yaze::test::UniqueTempPath("local_update_compare"));
  const fs::path bin = dir.path() / "yaze.app" / "Contents" / "MacOS" / "yaze";
  WriteText(bin, "dummy-yaze-binary");
  const fs::path updater = dir.path() / "yaze-update";
  WriteText(updater, "#!/bin/zsh\n");
  WriteText(dir.path() / "BUILD_INFO.txt",
            "commit=1234567890abcdef\nshort_sha=123456789\n");

  const std::string staged_upper =
      "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF";
  const std::string staged_lower =
      "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  WriteText(dir.path() / "yaze.sha256",
            staged_upper + "  yaze.app/Contents/MacOS/yaze\n");

  auto up_to_date = CheckLocalUpdateChannel(dir.path(), staged_lower, updater);
  ASSERT_TRUE(up_to_date.ok()) << up_to_date.status();
  EXPECT_FALSE(up_to_date->update_available);
  EXPECT_EQ(up_to_date->staged_sha256, staged_lower);
  EXPECT_EQ(up_to_date->running_sha256, staged_lower);
  EXPECT_EQ(up_to_date->updater_script_path, updater);
  EXPECT_THAT(up_to_date->staged_label, HasSubstr("1234567890abcdef"));

  auto update_ready =
      CheckLocalUpdateChannel(dir.path(), std::string(64, 'f'), updater);
  ASSERT_TRUE(update_ready.ok()) << update_ready.status();
  EXPECT_TRUE(update_ready->update_available);
  EXPECT_EQ(update_ready->app_path, dir.path() / "yaze.app");
}

TEST(LocalUpdateChannelTest,
     QualifiedChannelOwnershipMatchesApplicationsAndQualifiedCacheOnly) {
  ScopedDir fake_home(yaze::test::UniqueTempPath("local_update_home"));
  const fs::path home = fake_home.path();

  EXPECT_TRUE(IsExecutableManagedByQualifiedChannel(
      "/Applications/yaze.app/Contents/MacOS/yaze", home));
  EXPECT_TRUE(IsExecutableManagedByQualifiedChannel(
      home / ".yaze" / "qualified" / "c3281ef0e" / "yaze.app" / "Contents" /
          "MacOS" / "yaze",
      home));

  EXPECT_FALSE(IsExecutableManagedByQualifiedChannel(
      home / ".local" / "yaze" / "dev" / "releases" / "20261125" / "yaze.app" /
          "Contents" / "MacOS" / "yaze",
      home));
  EXPECT_FALSE(IsExecutableManagedByQualifiedChannel(
      home / ".local" / "yaze" / "nightly" / "current" / "yaze.app" /
          "Contents" / "MacOS" / "yaze",
      home));
  EXPECT_FALSE(IsExecutableManagedByQualifiedChannel(
      home / "src" / "hobby" / "yaze" / "build" / "bin" / "yaze", home));
}

TEST(LocalUpdateChannelTest, DisableLocalUpdateEnvVarsClearDefaultChannelDir) {
  {
    ScopedEnvVar disable("YAZE_DISABLE_LOCAL_UPDATE", "1");
    EXPECT_TRUE(DefaultLocalUpdateChannelDir().empty());
    EXPECT_FALSE(IsLocalUpdateChannelEnabledForCurrentProcess());
  }
  {
    ScopedEnvVar channel_none("YAZE_UPDATE_CHANNEL_DIR", "none");
    EXPECT_TRUE(DefaultLocalUpdateChannelDir().empty());
    EXPECT_FALSE(IsLocalUpdateChannelEnabledForCurrentProcess());
  }
}

TEST(LocalUpdateChannelTest,
     ReadsBuildNumberChangesSummaryAndRollsBackPreviousRelease) {
  ScopedDir dir(yaze::test::UniqueTempPath("local_update_rollback"));
  const fs::path dev_root = dir.path() / "dev";
  const fs::path rel_prev = dev_root / "releases" / "20261203-100000.prev";
  const fs::path rel_curr = dev_root / "releases" / "20261204-120000.curr";

  const fs::path prev_bin = rel_prev / "yaze.app" / "Contents" / "MacOS" / "yaze";
  const fs::path curr_bin = rel_curr / "yaze.app" / "Contents" / "MacOS" / "yaze";
  WriteText(prev_bin, "previous-yaze-binary");
  WriteText(curr_bin, "current-yaze-binary-newer");

  auto prev_sha_or = ComputeSourceArtifactFileSha256(prev_bin);
  auto curr_sha_or = ComputeSourceArtifactFileSha256(curr_bin);
  ASSERT_TRUE(prev_sha_or.ok()) << prev_sha_or.status();
  ASSERT_TRUE(curr_sha_or.ok()) << curr_sha_or.status();

  WriteText(rel_prev / "BUILD_INFO.txt",
            "commit=aaaaaaa1111111\n"
            "describe=v0.9.0-gaaaaaaa\n"
            "version=0.9.0\n"
            "build_number=410\n"
            "channel=dev\n"
            "binary_sha256=" +
                *prev_sha_or + "\n");
  WriteText(rel_prev / "CHANGES.txt",
            "# channel=dev\n## Fixes\n1111111 fix: prior build\n");

  WriteText(rel_curr / "BUILD_INFO.txt",
            "commit=bbbbbbb2222222\n"
            "describe=v0.9.0-gbbbbbbb\n"
            "version=0.9.0\n"
            "build_number=415\n"
            "channel=dev\n"
            "binary_sha256=" +
                *curr_sha_or + "\n");
  WriteText(rel_curr / "CHANGES.txt",
            "# channel=dev\n## Features\n2222222 feat(ui): staged update\n");

  const fs::path current_link = dev_root / "current";
  const fs::path previous_link = dev_root / "previous";
  fs::create_directory_symlink(rel_curr, current_link);
  fs::create_directory_symlink(rel_prev, previous_link);

  // Running on the current build: up to date, has previous release.
  auto status_or = CheckLocalUpdateChannel(current_link, *curr_sha_or);
  ASSERT_TRUE(status_or.ok()) << status_or.status();
  EXPECT_FALSE(status_or->update_available);
  EXPECT_EQ(status_or->version, "0.9.0");
  EXPECT_EQ(status_or->channel, "dev");
  EXPECT_EQ(status_or->build_number, 415);
  EXPECT_THAT(status_or->changes_summary, HasSubstr("feat(ui): staged update"));
  EXPECT_TRUE(status_or->has_previous_release);
  EXPECT_EQ(status_or->previous_build_number, 410);
  EXPECT_EQ(status_or->previous_label, "v0.9.0-gaaaaaaa");

#ifdef _WIN32
  // The atomic current/previous symlink swap is POSIX-only.
  GTEST_SKIP() << "Atomic symlink swap is not supported on Windows";
#endif
  // Roll back current -> previous atomically.
  auto rolled_or = RollbackLocalUpdateChannel(current_link, *curr_sha_or);
  ASSERT_TRUE(rolled_or.ok()) << rolled_or.status();
  EXPECT_TRUE(rolled_or->update_available);
  EXPECT_EQ(rolled_or->build_number, 410);
  EXPECT_EQ(rolled_or->staged_sha256, *prev_sha_or);
  EXPECT_THAT(rolled_or->changes_summary, HasSubstr("fix: prior build"));
  EXPECT_EQ(fs::weakly_canonical(current_link), fs::weakly_canonical(rel_prev));
  EXPECT_EQ(fs::weakly_canonical(previous_link), fs::weakly_canonical(rel_curr));
  EXPECT_TRUE(rolled_or->has_previous_release);
  EXPECT_EQ(rolled_or->previous_build_number, 415);
}

TEST(LocalUpdateChannelTest, RollbackRefusesMissingOrNonSymlinkPaths) {
  ScopedDir dir(yaze::test::UniqueTempPath("local_update_rollback_errors"));
  const fs::path dev_root = dir.path() / "dev";
  fs::create_directories(dev_root);

  auto missing = RollbackLocalUpdateChannel(dev_root / "current",
                                            std::string(64, 'a'));
  EXPECT_EQ(missing.status().code(), absl::StatusCode::kNotFound);

  // Non-symlink previous directory must be refused.
  WriteText(dev_root / "previous" / "yaze.app" / "Contents" / "MacOS" / "yaze",
            "bin");
  auto non_symlink =
      RollbackLocalUpdateChannel(dev_root / "current", std::string(64, 'a'));
  EXPECT_EQ(non_symlink.status().code(), absl::StatusCode::kFailedPrecondition);
}

}  // namespace
}  // namespace yaze::core
