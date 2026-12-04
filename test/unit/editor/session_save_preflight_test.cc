#include "app/editor/session_types.h"

#include <filesystem>
#include <fstream>
#include <memory>

#include "gtest/gtest.h"
#include "unique_temp_path.h"

namespace yaze::editor {
namespace {

class SessionSavePreflightTest : public testing::Test {
 protected:
  void SetUp() override {
    root_ = test::UniqueTempPath("yaze_save_preflight");
    std::filesystem::create_directories(root_);
    disk_bytes_.assign(0x100000, '\0');
    disk_bytes_[0x7FD9] = 1;
    Write("source.sfc", disk_bytes_);
    Write("manifest.json", "{}\n");
    session_ = std::make_unique<RomSession>();
    ASSERT_TRUE(session_->rom
                    .LoadFromData(std::vector<uint8_t>(disk_bytes_.begin(),
                                                       disk_bytes_.end()))
                    .ok());
    session_->rom.set_filename((root_ / "source.sfc").string());
    session_->CaptureRomIdentity();
    project_.filepath = (root_ / "project.yaze").string();
    project_.rom_filename = "source.sfc";
    project_.hack_manifest_file = "manifest.json";
  }
  void TearDown() override {
    session_.reset();
    std::error_code error;
    std::filesystem::remove_all(root_, error);
  }
  void Write(const std::string& name, const std::string& bytes) {
    std::ofstream stream(root_ / name, std::ios::binary);
    stream.write(bytes.data(), bytes.size());
    ASSERT_TRUE(stream.good());
  }
  std::string Read(const std::string& name) {
    std::ifstream stream(root_ / name, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
  }

  std::filesystem::path root_;
  std::string disk_bytes_;
  project::YazeProject project_;
  std::unique_ptr<RomSession> session_;
};

TEST_F(SessionSavePreflightTest, CleanSaveStagesReadOnlyRomAndManifestGuards) {
  const auto result = session_->PrepareProjectSaveArtifacts(project_);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->updates.size(), 2);
  EXPECT_EQ(result->updates[0].target, root_ / "source.sfc");
  EXPECT_EQ(result->updates[0].before, disk_bytes_);
  EXPECT_EQ(result->updates[0].after, disk_bytes_);
  EXPECT_EQ(result->updates[1].before, "{}\n");
  EXPECT_EQ(result->updates[1].after, "{}\n");
  EXPECT_FALSE(session_->rom.dirty());
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
  EXPECT_FALSE(std::filesystem::exists(root_ / "project.yaze"));
}

TEST_F(SessionSavePreflightTest,
       SerializedCandidateLeavesDiskAndBaselineUntouched) {
  const auto baseline = session_->rom_baseline->backing_sha256;
  ASSERT_TRUE(session_->rom.WriteByte(0x1000, 0x7F).ok());
  const auto result =
      session_->PrepareProjectSaveArtifacts(project_, &session_->rom);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->updates[0].before, disk_bytes_);
  EXPECT_EQ(result->updates[0].after[0x1000], 0x7F);
  EXPECT_EQ(
      result->rom_identity.sha1,
      util::ComputeRomIdentityHashes(session_->rom.data(), session_->rom.size())
          .sha1);
  EXPECT_TRUE(session_->rom.dirty());
  EXPECT_EQ(session_->rom_baseline->backing_sha256, baseline);
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
}

TEST_F(SessionSavePreflightTest,
       ExternalOverwriteApprovalRequiresRomPublication) {
  auto external = disk_bytes_;
  external[0x1000] = 1;
  Write("source.sfc", external);
  const auto approval = core::ComputeSourceArtifactSha256(external);
  EXPECT_FALSE(session_->PrepareProjectSaveArtifacts(project_).ok());
  EXPECT_FALSE(
      session_->PrepareProjectSaveArtifacts(project_, &session_->rom).ok());
  EXPECT_FALSE(
      session_->PrepareProjectSaveArtifacts(project_, nullptr, {}, approval)
          .ok());
  const auto result = session_->PrepareProjectSaveArtifacts(
      project_, &session_->rom, {}, approval);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->updates[0].before, external);
  EXPECT_EQ(result->updates[0].after, disk_bytes_);
  EXPECT_EQ(Read("source.sfc"), external);
}

TEST_F(SessionSavePreflightTest,
       StaleApprovalCannotAuthorizeASecondExternalWrite) {
  auto external = disk_bytes_;
  external[0x1000] = 1;
  const auto approval = core::ComputeSourceArtifactSha256(external);
  external[0x1000] = 2;
  Write("source.sfc", external);
  const auto result = session_->PrepareProjectSaveArtifacts(
      project_, &session_->rom, {}, approval);
  EXPECT_FALSE(result.ok());
  EXPECT_EQ(Read("source.sfc"), external);
}

TEST_F(SessionSavePreflightTest, ApprovalCannotReplaceAMissingSessionBaseline) {
  session_->rom_baseline.reset();
  EXPECT_FALSE(session_
                   ->PrepareProjectSaveArtifacts(
                       project_, &session_->rom, {},
                       core::ComputeSourceArtifactSha256(disk_bytes_))
                   .ok());
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
}

TEST_F(SessionSavePreflightTest,
       EqualBytesInAnotherFileDoNotEstablishOwnership) {
  Write("other.sfc", disk_bytes_);
  project_.rom_filename = "other.sfc";
  const auto result = session_->PrepareProjectSaveArtifacts(
      project_, &session_->rom, {},
      core::ComputeSourceArtifactSha256(disk_bytes_));
  EXPECT_FALSE(result.ok());
  EXPECT_NE(result.status().message().find("no longer belongs"),
            absl::string_view::npos);
  EXPECT_EQ(Read("other.sfc"), disk_bytes_);
}

TEST_F(SessionSavePreflightTest,
       MissingManifestRefusesWithoutConsumingDirtyEdits) {
  ASSERT_TRUE(session_->rom.WriteByte(0x1000, 0x7F).ok());
  project_.hack_manifest_file = "missing.json";
  EXPECT_FALSE(
      session_->PrepareProjectSaveArtifacts(project_, &session_->rom).ok());
  EXPECT_TRUE(session_->rom.dirty());
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
  EXPECT_FALSE(std::filesystem::exists(root_ / "missing.json"));
}

TEST_F(SessionSavePreflightTest,
       OversizedProtectedInputIsRefusedBeforeReading) {
  std::filesystem::resize_file(root_ / "manifest.json", 64 * 1024 * 1024 + 1);
  const auto result =
      session_->PrepareProjectSaveArtifacts(project_, &session_->rom);
  EXPECT_EQ(result.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(result.status().message().find("bounded regular file"),
            absl::string_view::npos);
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
}

}  // namespace
}  // namespace yaze::editor
