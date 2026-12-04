#include "app/editor/session_types.h"

#include <fstream>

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

}  // namespace yaze::editor
