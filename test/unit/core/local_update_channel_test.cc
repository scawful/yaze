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

}  // namespace
}  // namespace yaze::core
