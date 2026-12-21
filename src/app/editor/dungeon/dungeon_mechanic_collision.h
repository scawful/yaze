#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_MECHANIC_COLLISION_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_MECHANIC_COLLISION_H_

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/dungeon/authored_footprints.h"
#include "app/editor/dungeon/footprint_save_context.h"
#include "rom/rom.h"
#include "zelda3/dungeon/room_collision.h"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::editor {

// View-local collision for overlays on a drawn room. Match dungeon-tile-types
// --oracle-custom-collision, including explicit zero overrides and the door
// and object passes. Never assume the initial all-zero tilemap is open floor.
class DungeonMechanicCollision {
 public:
  void Reset() {
    maps_.reset();
    UseEditable();
  }
  void UseBuild(const project::YazeProject& project, const zelda3::Room& room);
  void UseFootprints(const project::YazeProject& project,
                     const zelda3::Room& room);
  const AuthoredFootprints* Footprints(const zelda3::Room& room);
  void UseEditable() {
    build_.reset();
    build_warning_.clear();
  }
  const std::string& build_sha() const {
    static const std::string empty;
    return build_ ? build_->sha : empty;
  }
  const std::string& build_warning() const { return build_warning_; }
  // Static reconstruction for an already verified cartridge. The UI always
  // goes through UseBuild to verify the project, Save and Build together.
  static absl::StatusOr<zelda3::RoomCollisionMaps> BuildMaps(Rom& rom, int id);

  const zelda3::RoomCollisionMaps* ForRoom(const zelda3::Room& room) {
    const auto* rom = room.rom();
    if (!rom || !rom->is_loaded() || !room.graphics_revision() ||
        !room.object_load_status().ok()) {
      Reset();
      return nullptr;
    }
    if (build_) {
      if (MatchesBuild(room) && !build_->footprints)
        return &build_->maps;
      UseEditable();
      build_warning_ = "Room or Build changed. Check the Build again.";
    }
    const auto& custom = room.custom_collision();
    if (maps_ && rom == rom_ && id_ == room.id() &&
        revision_ == room.composite_source_revision() &&
        tile_revision_ == rom->object_tile_revision() &&
        blockset_ == room.blockset() && custom_.has_data == custom.has_data &&
        custom_.tiles == custom.tiles &&
        custom_.overrides == custom.overrides) {
      return &*maps_;
    }
    bool replayed = false;
    const auto table = zelda3::LoadRoomTileAttributeTable(
        *rom, room.id(), room.blockset(), &replayed);
    approximate_ = !replayed && zelda3::UnderworldTileTypesNeedReplay(*rom);
    maps_ = zelda3::ComputeOracleRoomCollisionMaps(
        *rom, zelda3::MakeRoomCollisionInput(room), table, custom);
    rom_ = rom;
    id_ = room.id();
    revision_ = room.composite_source_revision();
    tile_revision_ = rom->object_tile_revision();
    blockset_ = room.blockset();
    custom_ = custom;
    return &*maps_;
  }

  bool approximate() const { return !build_ && approximate_; }

 private:
  struct BoundMap {
    const Rom* rom = nullptr;
    int room = -1;
    uint64_t revision = 0;
    uint64_t tile_revision = 0;
    std::string sha;
    std::optional<AuthoredFootprints> footprints;
    FootprintSaveContext save_context;
    zelda3::RoomCollisionMaps maps;
    struct Input {
      std::filesystem::path path;
      std::filesystem::file_time_type modified;
    };
    std::vector<Input> inputs;
  };
  absl::Status ReadBuild(const project::YazeProject& project,
                         const zelda3::Room& room, bool footprints = false);
  bool MatchesBuild(const zelda3::Room& room) const;
  std::optional<BoundMap> build_;
  std::string build_warning_;
  const Rom* rom_ = nullptr;
  int id_ = -1;
  uint64_t revision_ = 0;
  uint64_t tile_revision_ = 0;
  uint8_t blockset_ = 0;
  bool approximate_ = false;
  zelda3::CustomCollisionMap custom_;
  std::optional<zelda3::RoomCollisionMaps> maps_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_MECHANIC_COLLISION_H_
