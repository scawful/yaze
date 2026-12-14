#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ROOM_DIFF_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_ROOM_DIFF_COMMANDS_H_

#include <cstdint>
#include <map>
#include <set>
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
class RoomObjectLabelTable;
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
  // Display name and its source ("vanilla", "custom" or "unknown"). Not part
  // of object identity; JSON output only.
  std::string name;
  std::string name_source;
  // Catalog name when a project label replaced it; empty otherwise.
  std::string vanilla_name;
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

// What a room draws from outside its own data: the shared tables and sheets
// that decide how its objects look. Compared only when the room data is equal
// in both ROMs.
struct RoomArtSnapshot {
  // Tile words of each distinct tile object the room uses, keyed by object
  // id, as the object parser reads them from the ROM.
  std::map<int, std::vector<uint16_t>> object_tile_words;
  // Graphics sheet id in each of the room's 16 sheet slots (64 tiles each).
  // Empty when the graphics were not loaded.
  std::vector<int> sheet_ids;
  // The 64 pixel bytes of every 8x8 tile the object tile words name, keyed by
  // tile id (sheet slot = tile id / 64).
  std::map<int, std::vector<uint8_t>> tile_pixels;
  int palette_id = 0;
  std::vector<uint32_t> palette_colors;  // 0xRRGGBBAA, the rendered palette
  // Palette indices at least one pixel of the render uses. Empty when not
  // known; every index then counts as used.
  std::set<int> palette_indices_used;
  // The room's composite render as RGBA bytes. Empty when not rendered.
  int render_width = 0;
  int render_height = 0;
  std::vector<uint8_t> render_rgba;
  // Why the room could not be rendered; empty when it was.
  std::string render_error;
};

// One shared source that differs between the two ROMs.
struct RoomDiffSharedArt {
  // "object_tile_words", "graphics_sheet" or "palette"
  std::string kind;
  int id = 0;  // object id, sheet id (after ROM) or palette id
  int hex_width = 2;
  int slot = -1;  // sheet slot for "graphics_sheet"; -1 otherwise
  // Sheet id in the baseline ROM for "graphics_sheet"; equal to id unless the
  // slot holds another sheet.
  int id_before = 0;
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

  // Shared art, filled by ApplyRoomArtDiff for a room whose data above is
  // equal in both ROMs. Order: object tile words by object id, graphics
  // sheets by slot, palette.
  std::vector<RoomDiffSharedArt> shared_art_changed;
  // 8x8 cells that differ between the two renders. -1: not compared.
  int rendered_cells_differ = -1;
  // Why the renders were not compared although the room data is equal; empty
  // when they were compared or when the room data differs.
  std::string render_note;

  bool HasObjectChanges() const;
  bool HasSpriteChanges() const;
  bool HasDoorChanges() const;
  // True when the room data (objects, sprites, doors, header, collision)
  // differs.
  bool HasDataChanges() const;
  bool HasSharedArtChanges() const;
  bool HasChanges() const;
  // Changed categories in a fixed order: objects, sprites, doors, header,
  // collision, shared_art.
  std::vector<std::string> ChangedCategories() const;
};

// Pure diff of two snapshots. Ambiguous matches (two or more candidates on
// either side) are reported as removed and added, never as moved.
RoomDiffResult DiffRoomSnapshots(const RoomDiffSnapshot& before,
                                 const RoomDiffSnapshot& after);

// Compares what an unchanged room draws and records the result in `diff`.
// The two renders are the detector: equal renders mean no change, whatever
// the ROM bytes say. Differing object tile words, graphics sheets and the
// palette are named only as sources of a render difference. Without a render
// on both sides, differing object tile words alone are reported, with
// render_note. Does nothing when the room data differs.
void ApplyRoomArtDiff(const RoomArtSnapshot& before,
                      const RoomArtSnapshot& after, RoomDiffResult* diff);

// One plain sentence per change, in a fixed order. Shared-art sentences start
// with "room data unchanged; ".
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
RoomDiffSnapshot MakeRoomDiffSnapshot(
    const zelda3::Room& room, int room_id, bool with_bounds,
    const zelda3::RoomObjectLabelTable* object_labels = nullptr);

// Loads one room with the shared Room loaders and converts it.
absl::StatusOr<RoomDiffSnapshot> LoadRoomDiffSnapshot(Rom* rom, int room_id,
                                                      bool with_bounds);

// Distinct tile-object ids of a room ("object" entries only), sorted.
std::vector<int> RoomDiffObjectIds(const RoomDiffSnapshot& snapshot);

/**
 * @brief Compare dungeon rooms between two ROMs: objects, sprites, doors,
 * header fields and custom collision. A room whose data is equal is also
 * checked for shared-art changes (object tile words, graphics sheets, palette)
 * and for a different render.
 */
class DungeonRoomDiffCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-room-diff"; }
  std::string GetDescription() const {
    return "Compare dungeon rooms between a ROM and a baseline ROM: objects, "
           "sprites, doors, header fields, custom collision, and shared art "
           "for rooms whose data is unchanged";
  }
  std::string GetUsage() const override {
    return "dungeon-room-diff --baseline <before.sfc> [--room <hex id>] "
           "[--rooms <hex id,...>] [--all] [--emit-overlay <path.json>] "
           "[--graphics-entrance <hex id>] [--animated-frame <0|1|2>] "
           "[--project-context <project.yaze>] [--no-project-wall-kits] "
           "[--sprite-registry <path>] [--object-labels <object_labels.json>] "
           "[--format <json|text>]";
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
