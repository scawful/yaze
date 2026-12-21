#include "app/editor/dungeon/dungeon_mechanic_collision.h"

#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>

#include "core/compiled_build_receipt.h"
#include "core/native_save_receipt.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {
bool GeometryChanged(const zelda3::Room& room) {
  return !room.rom() || !room.rom()->is_loaded() ||
         !room.object_load_status().ok() || room.object_stream_dirty() ||
         room.object_stream_header_dirty() || room.header_dirty() ||
         room.custom_collision_dirty() || room.blocks_dirty() ||
         room.torches_dirty() || room.chests_dirty() || room.water_fill_dirty();
}
}  // namespace

// The collision pass uses tile words. Keep entrance groups, palettes and
// object streams, without decompressing unrelated sheets on the UI thread.
absl::StatusOr<zelda3::RoomCollisionMaps> DungeonMechanicCollision::BuildMaps(
    Rom& rom, int id) {
  if (id == 0x36 || id == 0x37)
    return absl::FailedPreconditionError(
        "Select a water state first. Static Build collision is unavailable "
        "here.");
  if (!rom.is_loaded() ||
      (id != 0x64 && id != 0x14a && id != 0x38 && id != 0x44 && id != 0x45) ||
      id >= zelda3::ResolveRoomCount(rom.vector()))
    return absl::InvalidArgumentError("Room unavailable in this Build.");
  auto game = std::make_unique<zelda3::GameData>();
  auto room = zelda3::LoadRoomFromRom(&rom, id);
  RETURN_IF_ERROR(room.object_load_status());
  zelda3::LoadOptions options;
  options.load_graphics = false;
  options.populate_metadata = false;
  options.expand_rom = false;
  RETURN_IF_ERROR(zelda3::LoadGameData(rom, *game, options));
  room.SetGameData(game.get());
  room.LoadRoomGraphics();
  RETURN_IF_ERROR(room.RenderRoomGraphicsChecked());
  bool replayed = false;
  const auto table =
      zelda3::LoadRoomTileAttributeTable(rom, id, room.blockset(), &replayed);
  if (!replayed && zelda3::UnderworldTileTypesNeedReplay(rom))
    return absl::FailedPreconditionError(
        "Build tile attributes could not be reconstructed.");
  return zelda3::ComputeOracleRoomCollisionMaps(
      rom, zelda3::MakeRoomCollisionInput(room), table,
      room.custom_collision());
}

void DungeonMechanicCollision::UseBuild(const project::YazeProject& project,
                                        const zelda3::Room& room) {
  UseEditable();
  const auto status = ReadBuild(project, room);
  if (!status.ok())
    build_warning_ = std::string(status.message());
}

void DungeonMechanicCollision::UseFootprints(
    const project::YazeProject& project, const zelda3::Room& room) {
  UseEditable();
  const auto status = ReadBuild(project, room, true);
  if (!status.ok())
    build_warning_ = std::string(status.message());
}

const AuthoredFootprints* DungeonMechanicCollision::Footprints(
    const zelda3::Room& room) {
  if (!build_ || !build_->footprints)
    return nullptr;
  if (!MatchesBuild(room) || !build_->save_context.Matches()) {
    UseEditable();
    build_warning_ = "Room or Build changed. Refresh the footprint view.";
    return nullptr;
  }
  return &*build_->footprints;
}

absl::Status DungeonMechanicCollision::ReadBuild(
    const project::YazeProject& project, const zelda3::Room& room,
    bool footprints) {

  if (GeometryChanged(room))
    return absl::FailedPreconditionError(
        "Save and Build the room geometry first.");
  if (project.build_target.empty())
    return absl::FailedPreconditionError("No Build target.");
  auto receipt =
      std::filesystem::u8path(project.GetAbsolutePath(project.build_target));
  receipt.replace_extension(".build.json");
  const auto base = project.GetAbsolutePath(project.rom_filename);
  BoundMap candidate;
  auto watch = [&](const std::filesystem::path& file) {
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(file, ec);
    if (!ec)
      candidate.inputs.push_back({file, time});
    return !ec;
  };
  if (!watch(receipt) || !watch(project.filepath) || !watch(base) ||
      !watch(project.filepath + ".native-save.json"))
    return absl::FailedPreconditionError("Save and Build this project first.");
  if (footprints) {
    // A project switch can retire this pointer without changing the receipt.
    ASSIGN_OR_RETURN(const auto context,
                     core::GetNativeSaveContext(base, project.filepath));
    if (!watch(context.path) || !candidate.save_context.Capture(context.path))
      return absl::FailedPreconditionError(
          "Save and Build this project first.");
  }
  RETURN_IF_ERROR(core::ReadVerifiedCommittedNativeSaveIdentity(
                      base, project.filepath, base)
                      .status());
  ASSIGN_OR_RETURN(const auto identity,
                   core::VerifyProjectBuildReceipt(
                       project, receipt, nullptr, 0,
                       core::BuildReceiptRoot::kProjectOrPublishedSnapshot));
  const auto* editable = room.rom();
  if (identity.native_save_sha256.empty() || !watch(identity.output_rom_path) ||
      core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(editable->data()), editable->size())) !=
          identity.base_rom_sha256)
    return absl::FailedPreconditionError("Build does not match the open ROM.");
  for (const auto& path : identity.publication_inputs)
    if (!watch(path))
      return absl::FailedPreconditionError("Missing Build input.");

  // Match dungeon-tile-types --oracle-custom-collision. Use an isolated
  // ROM and GameData so neither buffers nor art replace the open project.
  auto rom = std::make_unique<Rom>();
  RETURN_IF_ERROR(rom->LoadFromFile(identity.output_rom_path));
  RETURN_IF_ERROR(
      core::CheckCompiledBuildBytes(identity, rom->data(), rom->size()));
  if (footprints) {
    ASSIGN_OR_RETURN(const auto symbols,
                     core::ReadCompiledPlacementSymbols(identity));
    if (!watch(symbols.path))
      return absl::FailedPreconditionError("Missing Build symbols.");
    candidate.footprints =
        AuthoredFootprints::Decode(rom->vector(), room.id(), symbols.directory,
                                   symbols.find, symbols.draw);
    if (!candidate.footprints->error.empty())
      return absl::FailedPreconditionError(candidate.footprints->error);
    if (!candidate.footprints->count)
      return absl::NotFoundError("No Build-only placements in this room.");
  } else {
    ASSIGN_OR_RETURN(candidate.maps, BuildMaps(*rom, room.id()));
  }

  candidate.rom = editable;
  candidate.room = room.id();
  candidate.sha = identity.output_rom_sha256.substr(0, 12);
  candidate.revision = room.composite_source_revision();
  candidate.tile_revision = editable->object_tile_revision();
  build_ = std::move(candidate);
  return absl::OkStatus();
}

bool DungeonMechanicCollision::MatchesBuild(const zelda3::Room& room) const {
  const auto changed = [](const BoundMap::Input& input) {
    std::error_code ec;
    return std::filesystem::last_write_time(input.path, ec) != input.modified ||
           ec;
  };
  return room.rom() == build_->rom && room.id() == build_->room &&
         !GeometryChanged(room) &&
         room.composite_source_revision() == build_->revision &&
         room.rom()->object_tile_revision() == build_->tile_revision &&
         std::none_of(build_->inputs.begin(), build_->inputs.end(), changed);
}

}  // namespace yaze::editor
