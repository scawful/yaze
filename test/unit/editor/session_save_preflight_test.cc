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

TEST_F(
    SessionSavePreflightTest,
    PublishCoordinatedSaveOrdersHooksCommitsSessionAndUpdatesBundleManifest) {
  const auto bundle = root_ / "sample.yazeproj";
  std::filesystem::create_directories(bundle);
  {
    std::ofstream manifest_out(bundle / "manifest.json", std::ios::binary);
    manifest_out
        << R"({"version":1,"romChecksum":"0000000000000000000000000000000000000000"})";
    ASSERT_TRUE(manifest_out.good());
  }
  project_.filepath = (bundle / "project.yaze").string();
  project_.rom_filename = "../source.sfc";
  project_.hack_manifest_file = "../manifest.json";
  project_.rom_metadata.adopt_hash_on_open = true;
  ASSERT_TRUE(project_.Save().ok());
  std::string initial_descriptor;
  {
    std::ifstream descriptor_in(bundle / "project.yaze", std::ios::binary);
    initial_descriptor.assign(std::istreambuf_iterator<char>(descriptor_in),
                              {});
  }

  ASSERT_TRUE(session_->rom.WriteByte(0x1000, 0x7F).ok());
  session_->backup_restore_pending = true;
  session_->rom_baseline->editing_source_path = "/tmp/original_source.sfc";

  std::vector<std::string> events;
  RomSession::CoordinatedProjectSaveRequest request;
  request.candidate = project_;
  request.expected_descriptor = initial_descriptor;
  request.source_updates.push_back(
      {root_ / "sheet.bin", std::nullopt, "SHEET_BYTES"});
  request.serialized_rom = &session_->rom;
  request.validate_published_project = []() {
    return absl::OkStatus();
  };
  request.create_backup = [&]() {
    events.push_back("backup");
    return absl::OkStatus();
  };
  request.retire_native_transfer = [&]() {
    events.push_back("retire");
    return absl::OkStatus();
  };
  request.run_publication_transaction =
      [&](const std::function<absl::Status()>& publish) {
        events.push_back("transaction");
        return publish();
      };
  request.commit_prepared_rom = [&]() {
    events.push_back("commit");
  };

  const auto result =
      session_->PublishCoordinatedProjectSave(std::move(request));
  ASSERT_TRUE(result.ok()) << result.status();

  EXPECT_EQ(events, (std::vector<std::string>{"backup", "retire", "transaction",
                                              "commit"}));
  EXPECT_FALSE(session_->rom.dirty());
  EXPECT_FALSE(session_->backup_restore_pending);
  ASSERT_TRUE(session_->rom_baseline.has_value());
  EXPECT_EQ(session_->rom_baseline->editing_source_path,
            "/tmp/original_source.sfc");

  const std::string saved_rom = Read("source.sfc");
  EXPECT_EQ(saved_rom[0x1000], 0x7F);
  EXPECT_EQ(session_->rom_baseline->backing_sha256,
            core::ComputeSourceArtifactSha256(saved_rom));
  const auto expected_sha1 =
      util::ComputeRomIdentityHashes(session_->rom.data(), session_->rom.size())
          .sha1;
  EXPECT_EQ(result->project.rom_metadata.expected_hash, expected_sha1);
  EXPECT_EQ(Read("sheet.bin"), "SHEET_BYTES");
  EXPECT_FALSE(result->saved_descriptor.empty());

  std::ifstream manifest_in(bundle / "manifest.json", std::ios::binary);
  const std::string manifest_text{std::istreambuf_iterator<char>(manifest_in),
                                  {}};
  EXPECT_NE(manifest_text.find(expected_sha1), std::string::npos);
}

TEST_F(SessionSavePreflightTest,
       PublishCoordinatedSaveRejectsDuplicateTargetsBeforeBackupOrRetirement) {
  const auto baseline = session_->rom_baseline->backing_sha256;
  ASSERT_TRUE(session_->rom.WriteByte(0x1000, 0x7F).ok());
  session_->backup_restore_pending = true;

  bool backup_called = false;
  bool retire_called = false;
  bool tx_called = false;
  bool commit_called = false;

  RomSession::CoordinatedProjectSaveRequest request;
  request.candidate = project_;
  request.source_updates.push_back(
      {root_ / "source.sfc", disk_bytes_, disk_bytes_});
  request.serialized_rom = &session_->rom;
  request.validate_published_project = []() {
    return absl::OkStatus();
  };
  request.create_backup = [&]() {
    backup_called = true;
    return absl::OkStatus();
  };
  request.retire_native_transfer = [&]() {
    retire_called = true;
    return absl::OkStatus();
  };
  request.run_publication_transaction =
      [&](const std::function<absl::Status()>& publish) {
        tx_called = true;
        return publish();
      };
  request.commit_prepared_rom = [&]() {
    commit_called = true;
  };

  const auto result =
      session_->PublishCoordinatedProjectSave(std::move(request));
  EXPECT_FALSE(result.ok());
  EXPECT_FALSE(backup_called);
  EXPECT_FALSE(retire_called);
  EXPECT_FALSE(tx_called);
  EXPECT_FALSE(commit_called);
  EXPECT_TRUE(session_->rom.dirty());
  EXPECT_TRUE(session_->backup_restore_pending);
  EXPECT_EQ(session_->rom_baseline->backing_sha256, baseline);
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
}

TEST_F(SessionSavePreflightTest,
       PublishCoordinatedSaveStopsOnBackupFailureBeforeRetirementOrWrite) {
  const auto baseline = session_->rom_baseline->backing_sha256;
  ASSERT_TRUE(session_->rom.WriteByte(0x1000, 0x7F).ok());
  session_->backup_restore_pending = true;

  bool retire_called = false;
  bool tx_called = false;
  bool commit_called = false;

  RomSession::CoordinatedProjectSaveRequest request;
  request.candidate = project_;
  request.serialized_rom = &session_->rom;
  request.validate_published_project = []() {
    return absl::OkStatus();
  };
  request.create_backup = []() {
    return absl::InternalError("backup disk full");
  };
  request.retire_native_transfer = [&]() {
    retire_called = true;
    return absl::OkStatus();
  };
  request.run_publication_transaction =
      [&](const std::function<absl::Status()>& publish) {
        tx_called = true;
        return publish();
      };
  request.commit_prepared_rom = [&]() {
    commit_called = true;
  };

  const auto result =
      session_->PublishCoordinatedProjectSave(std::move(request));
  EXPECT_EQ(result.status().code(), absl::StatusCode::kInternal);
  EXPECT_FALSE(retire_called);
  EXPECT_FALSE(tx_called);
  EXPECT_FALSE(commit_called);
  EXPECT_TRUE(session_->rom.dirty());
  EXPECT_TRUE(session_->backup_restore_pending);
  EXPECT_EQ(session_->rom_baseline->backing_sha256, baseline);
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
}

TEST_F(SessionSavePreflightTest,
       PublishCoordinatedSaveStopsOnRetirementFailureBeforePublication) {
  const auto baseline = session_->rom_baseline->backing_sha256;
  ASSERT_TRUE(session_->rom.WriteByte(0x1000, 0x7F).ok());
  session_->backup_restore_pending = true;

  bool backup_called = false;
  bool tx_called = false;
  bool commit_called = false;

  RomSession::CoordinatedProjectSaveRequest request;
  request.candidate = project_;
  request.serialized_rom = &session_->rom;
  request.validate_published_project = []() {
    return absl::OkStatus();
  };
  request.create_backup = [&]() {
    backup_called = true;
    return absl::OkStatus();
  };
  request.retire_native_transfer = []() {
    return absl::FailedPreconditionError("transfer locked");
  };
  request.run_publication_transaction =
      [&](const std::function<absl::Status()>& publish) {
        tx_called = true;
        return publish();
      };
  request.commit_prepared_rom = [&]() {
    commit_called = true;
  };

  const auto result =
      session_->PublishCoordinatedProjectSave(std::move(request));
  EXPECT_EQ(result.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(backup_called);
  EXPECT_FALSE(tx_called);
  EXPECT_FALSE(commit_called);
  EXPECT_TRUE(session_->rom.dirty());
  EXPECT_TRUE(session_->backup_restore_pending);
  EXPECT_EQ(session_->rom_baseline->backing_sha256, baseline);
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
}

TEST_F(SessionSavePreflightTest,
       PublishCoordinatedSaveFailurePreservesDirtyStateBaselineAndDisk) {
  ASSERT_TRUE(project_.Save().ok());
  const std::string initial_descriptor = Read("project.yaze");
  const auto baseline = session_->rom_baseline->backing_sha256;
  ASSERT_TRUE(session_->rom.WriteByte(0x1000, 0x7F).ok());
  session_->backup_restore_pending = true;

  bool commit_called = false;
  RomSession::CoordinatedProjectSaveRequest request;
  request.candidate = project_;
  request.expected_descriptor = initial_descriptor;
  request.source_updates.push_back(
      {root_ / "sheet.bin", std::nullopt, "SHEET_BYTES"});
  request.serialized_rom = &session_->rom;
  request.validate_published_project = []() {
    return absl::FailedPreconditionError("validator refused layout");
  };
  request.commit_prepared_rom = [&]() {
    commit_called = true;
  };

  const auto result =
      session_->PublishCoordinatedProjectSave(std::move(request));
  EXPECT_EQ(result.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(commit_called);
  EXPECT_TRUE(session_->rom.dirty());
  EXPECT_TRUE(session_->backup_restore_pending);
  EXPECT_EQ(session_->rom_baseline->backing_sha256, baseline);
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
  EXPECT_FALSE(std::filesystem::exists(root_ / "sheet.bin"));
}

TEST_F(SessionSavePreflightTest,
       PublishCoordinatedSaveWithoutRomSkipsBackupAndRomCommit) {
  ASSERT_TRUE(project_.Save().ok());
  const std::string initial_descriptor = Read("project.yaze");
  bool backup_called = false;
  bool retire_called = false;
  bool commit_called = false;

  RomSession::CoordinatedProjectSaveRequest request;
  request.candidate = project_;
  request.expected_descriptor = initial_descriptor;
  request.source_updates.push_back(
      {root_ / "sheet.bin", std::nullopt, "SHEET_ONLY"});
  request.serialized_rom = nullptr;
  request.validate_published_project = []() {
    return absl::OkStatus();
  };
  request.create_backup = [&]() {
    backup_called = true;
    return absl::OkStatus();
  };
  request.retire_native_transfer = [&]() {
    retire_called = true;
    return absl::OkStatus();
  };
  request.commit_prepared_rom = [&]() {
    commit_called = true;
  };

  const auto result =
      session_->PublishCoordinatedProjectSave(std::move(request));
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_FALSE(backup_called);
  EXPECT_TRUE(retire_called);
  EXPECT_FALSE(commit_called);
  EXPECT_EQ(Read("sheet.bin"), "SHEET_ONLY");
  EXPECT_EQ(Read("source.sfc"), disk_bytes_);
}

}  // namespace
}  // namespace yaze::editor
