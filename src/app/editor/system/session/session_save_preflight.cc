#include "app/editor/session_types.h"

#include <fstream>
#include <utility>
#include <vector>

#include "core/gfx_sheet_source.h"
#include "core/project_workspace.h"
#include "core/source_artifact_publisher.h"
#include "util/log.h"
#include "util/macro.h"

namespace yaze::editor {
namespace {

absl::StatusOr<std::string> ReadCoordinatedSaveInput(
    const std::filesystem::path& path) {
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error) || error ||
      std::filesystem::file_size(path, error) > 64 * 1024 * 1024 || error) {
    return absl::FailedPreconditionError(
        "Coordinated Save input is not a bounded regular file");
  }
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return absl::FailedPreconditionError(
        "Coordinated Save input is unreadable");
  }
  std::string bytes{std::istreambuf_iterator<char>(input), {}};
  if (input.bad()) {
    return absl::DataLossError("Coordinated Save input read failed");
  }
  return bytes;
}

}  // namespace

absl::StatusOr<RomFileManager::PreparedSaveArtifacts>
RomSession::PrepareProjectSaveArtifacts(
    const project::YazeProject& project, Rom* serialized_rom,
    const std::filesystem::path& collision_source,
    std::string_view approved_backing_sha256) const {
  const auto rom_path = project.GetAbsolutePath(project.rom_filename);
  std::error_code error;
  if (!std::filesystem::equivalent(rom_path, rom.filename(), error) || error) {
    return absl::FailedPreconditionError(
        "Coordinated Save ROM no longer belongs to this project session");
  }
  ASSIGN_OR_RETURN(auto disk_rom, ReadCoordinatedSaveInput(rom_path));
  const auto disk_sha256 = core::ComputeSourceArtifactSha256(disk_rom);
  if (!rom_baseline || (disk_sha256 != rom_baseline->backing_sha256 &&
                        !(serialized_rom && !approved_backing_sha256.empty() &&
                          disk_sha256 == approved_backing_sha256))) {
    return absl::FailedPreconditionError(
        "ROM backing file differs from the loaded source project; draft "
        "retained");
  }
  RomFileManager::PreparedSaveArtifacts artifacts;
  if (serialized_rom) {
    std::optional<std::string> disk_collision;
    if (!collision_source.empty()) {
      const bool exists = std::filesystem::exists(collision_source, error);
      if (error) {
        return absl::FailedPreconditionError(
            "Cannot inspect collision source before coordinated Save");
      }
      if (exists) {
        ASSIGN_OR_RETURN(disk_collision,
                         ReadCoordinatedSaveInput(collision_source));
      }
    }
    ASSIGN_OR_RETURN(artifacts, RomFileManager::PrepareSaveArtifacts(
                                    serialized_rom, rom_path, disk_rom,
                                    collision_source, disk_collision));
  } else {
    artifacts.updates.push_back({rom_path, disk_rom, disk_rom});
  }
  if (!project.hack_manifest_file.empty()) {
    const auto manifest = project.GetAbsolutePath(project.hack_manifest_file);
    ASSIGN_OR_RETURN(auto bytes, ReadCoordinatedSaveInput(manifest));
    artifacts.updates.push_back({manifest, bytes, bytes});
  }
  return artifacts;
}

absl::StatusOr<RomSession::CoordinatedProjectSaveResult>
RomSession::PublishCoordinatedProjectSave(
    CoordinatedProjectSaveRequest request) {
  ASSIGN_OR_RETURN(
      auto artifacts,
      PrepareProjectSaveArtifacts(request.candidate, request.serialized_rom,
                                  request.collision_source,
                                  request.approved_backing_sha256));

  std::string saved_rom_sha1;
  if (request.serialized_rom != nullptr) {
    // Match Open's adoption policy so it leaves the Save receipt valid.
    const auto& identity = artifacts.rom_identity;
    saved_rom_sha1 = identity.sha1;
    request.candidate.rom_metadata.expected_hash =
        request.candidate.rom_metadata.adopt_hash_on_open &&
                !identity.sha1.empty()
            ? identity.sha1
            : identity.crc32;
  }

  auto updates = std::move(request.source_updates);
  for (auto& update : artifacts.updates) {
    updates.push_back(std::move(update));
  }

  std::vector<std::filesystem::path> targets{request.candidate.filepath};
  for (const auto& update : updates) {
    targets.push_back(update.target);
  }
  RETURN_IF_ERROR(core::ValidateSourceArtifactPublicationTargets(targets));

  if (request.serialized_rom != nullptr && request.create_backup) {
    RETURN_IF_ERROR(request.create_backup());
  }
  if (request.retire_native_transfer) {
    RETURN_IF_ERROR(request.retire_native_transfer());
  }

  std::string saved_descriptor;
  auto save_project = [&]() -> absl::Status {
    auto validator =
        request.validate_published_project
            ? request.validate_published_project
            : [&]() {
                return core::GfxSheetSource::Load(request.candidate).status();
              };
    ASSIGN_OR_RETURN(saved_descriptor,
                     request.candidate.SaveWithSourceArtifacts(
                         std::move(updates), std::move(validator),
                         request.expected_descriptor));
    return absl::OkStatus();
  };

  const absl::Status status =
      request.run_publication_transaction
          ? request.run_publication_transaction(save_project)
          : save_project();
  if (!status.ok()) {
    return status;
  }

  if (request.serialized_rom != nullptr) {
    request.serialized_rom->set_dirty(false);
    if (request.commit_prepared_rom) {
      request.commit_prepared_rom();
    }
    CaptureRomIdentity(/*preserve_editing_source=*/true);
    backup_restore_pending = false;
  }

  if (saved_rom_sha1.size() == 40) {
    const std::filesystem::path bundle =
        std::filesystem::path(request.candidate.filepath).parent_path();
    if (bundle.extension() == ".yazeproj" &&
        std::filesystem::exists(bundle / "manifest.json")) {
      if (auto manifest_status =
              project::UpdateBundleManifestRomChecksum(bundle, saved_rom_sha1);
          !manifest_status.ok()) {
        LOG_WARN("RomSession", "manifest romChecksum not updated: %s",
                 std::string(manifest_status.message()).c_str());
      }
    }
  }

  CoordinatedProjectSaveResult result;
  result.project = std::move(request.candidate);
  result.saved_descriptor = std::move(saved_descriptor);
  result.warnings = std::move(artifacts.warnings);
  return result;
}

}  // namespace yaze::editor
