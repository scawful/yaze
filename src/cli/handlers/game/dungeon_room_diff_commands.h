#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ROOM_DIFF_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ROOM_DIFF_COMMANDS_H_

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"

namespace yaze {
class Rom;
}  // namespace yaze

namespace yaze::zelda3 {
class Room;
}  // namespace yaze::zelda3

namespace yaze::cli::handlers {

// One entry of a room's tile-object list. Positions are 8px room tiles.
struct RoomDiffObject {
  std::string kind = "object";  // "object", "torch" or "block"
  int id = 0;
  int x = 0;
  int y = 0;
  int size = 0;
  int layer = 0;
  // Hit-test bounds in 8px tiles. Width 0 means "not computed"; only the
  // overlay output needs them.
  int bounds_x = 0;
  int bounds_y = 0;
  int bounds_w = 0;
  int bounds_h = 0;
};

// One room sprite. x and y are the sprite list's own 16px cells, the same
// values dungeon-list-sprites prints.
struct RoomDiffSprite {
  int id = 0;
  int x = 0;
  int y = 0;
  int subtype = 0;
  int layer = 0;
  int key_drop = 0;  // 0 none, 1 small key, 2 big key
  std::string name;
};

struct RoomDiffDoor {
  int position = 0;
  int direction = 0;
  int type = 0;
  int tile_x = 0;  // 8px room tiles
  int tile_y = 0;
  std::string type_name;
  std::string direction_name;
};

struct RoomDiffHeaderField {
  std::string name;
  int value = 0;
  int hex_width = 2;
};

// Everything dungeon-room-diff compares for one room, read with the Room
// loaders dungeon-list-objects, dungeon-list-sprites and dungeon-room-header
// use.
struct RoomDiffSnapshot {
  int room_id = 0;
  std::vector<RoomDiffObject> objects;  // draw order
  std::vector<RoomDiffSprite> sprites;  // list order
  std::vector<RoomDiffDoor> doors;      // list order
  std::vector<RoomDiffHeaderField> header;
  // Custom collision overrides: empty, or 64*64 entries indexed y*64+x where
  // -1 means "no override at this cell".
  std::vector<int> collision;
};

struct RoomDiffObjectRef {
  int index = 0;  // position in the room's object list
  RoomDiffObject object;
};

struct RoomDiffObjectChange {
  RoomDiffObjectRef before;
  RoomDiffObjectRef after;
};

struct RoomDiffSpriteRef {
  int index = 0;
  RoomDiffSprite sprite;
};

struct RoomDiffSpriteChange {
  RoomDiffSpriteRef before;
  RoomDiffSpriteRef after;
};

struct RoomDiffDoorRef {
  int index = 0;
  RoomDiffDoor door;
};

struct RoomDiffDoorChange {
  RoomDiffDoorRef before;
  RoomDiffDoorRef after;
};

struct RoomDiffHeaderChange {
  std::string field;
  int before = 0;
  int after = 0;
  int hex_width = 2;
};

struct RoomDiffCollisionCell {
  int x = 0;
  int y = 0;
  int before = -1;  // -1: no override
  int after = -1;
};

struct RoomDiffResult {
  int room_id = 0;

  int objects_before = 0;
  int objects_after = 0;
  std::vector<RoomDiffObjectRef> objects_added;
  std::vector<RoomDiffObjectRef> objects_removed;
  // Same kind, id and size; x, y or layer differ.
  std::vector<RoomDiffObjectChange> objects_moved;
  // Same kind, id, x, y and layer; size differs.
  std::vector<RoomDiffObjectChange> objects_resized;
  // The objects present in both ROMs are drawn in a different order.
  bool object_order_changed = false;

  int sprites_before = 0;
  int sprites_after = 0;
  std::vector<RoomDiffSpriteRef> sprites_added;
  std::vector<RoomDiffSpriteRef> sprites_removed;
  std::vector<RoomDiffSpriteChange> sprites_moved;

  std::vector<RoomDiffDoorRef> doors_added;
  std::vector<RoomDiffDoorRef> doors_removed;
  // Same wall and position; door type differs.
  std::vector<RoomDiffDoorChange> doors_changed;

  std::vector<RoomDiffHeaderChange> header_changed;
  std::vector<RoomDiffCollisionCell> collision_changed;  // sorted by y, x

  bool HasObjectChanges() const;
  bool HasSpriteChanges() const;
  bool HasDoorChanges() const;
  bool HasChanges() const;
  // Changed categories in a fixed order: objects, sprites, doors, header,
  // collision.
  std::vector<std::string> ChangedCategories() const;
};

// Pure diff of two snapshots. Ambiguous matches (two or more candidates on
// either side) are reported as removed and added, never as moved.
RoomDiffResult DiffRoomSnapshots(const RoomDiffSnapshot& before,
                                 const RoomDiffSnapshot& after);

// One plain sentence per change, in a fixed order.
std::vector<std::string> RoomDiffSentences(const RoomDiffResult& diff);

// Stable JSON object for one room (keys in a fixed order, arrays sorted by
// list index).
std::string RoomDiffJson(const RoomDiffResult& diff);

// Read-only overlay in the "yaze-dungeon-proposal-overlay" version 1 format.
// Emits only rect, marker and remove shapes. `fallback_rooms` names the rooms
// listed when no room has a shape, because the format needs one room.
std::string RoomDiffOverlayJson(const std::vector<RoomDiffResult>& diffs,
                                const std::vector<int>& fallback_rooms,
                                const std::string& before_label,
                                const std::string& after_label);

// Converts a loaded room (header, objects, torches, blocks, sprites) into the
// diff view. `with_bounds` computes object hit-test bounds for the overlay.
RoomDiffSnapshot MakeRoomDiffSnapshot(const zelda3::Room& room, int room_id,
                                      bool with_bounds);

// Loads one room with the shared Room loaders and converts it.
absl::StatusOr<RoomDiffSnapshot> LoadRoomDiffSnapshot(Rom* rom, int room_id,
                                                      bool with_bounds);

/**
 * @brief Compare dungeon rooms between two ROMs: objects, sprites, doors,
 * header fields and custom collision.
 */
class DungeonRoomDiffCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-room-diff"; }
  std::string GetDescription() const {
    return "Compare dungeon rooms between a ROM and a baseline ROM: objects, "
           "sprites, doors, header fields and custom collision";
  }
  std::string GetUsage() const override {
    return "dungeon-room-diff --baseline <before.sfc> [--room <hex id>] "
           "[--rooms <hex id,...>] [--all] [--emit-overlay <path.json>] "
           "[--sprite-registry <path>] [--format <json|text>]";
  }
  std::string GetDefaultFormat() const override { return "text"; }
  // No title: text mode prints only the change sentences.
  std::string GetOutputTitle() const override { return ""; }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ROOM_DIFF_COMMANDS_H_
