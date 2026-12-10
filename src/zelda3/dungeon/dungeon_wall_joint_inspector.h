#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_WALL_JOINT_INSPECTOR_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_WALL_JOINT_INSPECTOR_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/stair_contact.h"

namespace yaze {
class Rom;
namespace zelda3 {

class GameData;
class Room;

enum class WallJointLayerFilter : uint8_t {
  kAuto = 0,
  kBg1 = 1,
  kBg2 = 2,
};

enum class WallJointProvenance : uint8_t {
  kEmpty = 0,
  kWallProfileClassOverride = 1,
  kLegacyTilePatterns = 2,
  kInheritedVanillaRom = 3,
  kCustomObjectBinary = 4,
  kUnmodeledSource = 5,
};

const char* WallJointLayerFilterName(WallJointLayerFilter filter);
const char* WallJointProvenanceName(WallJointProvenance provenance);

struct WallJointDecodedWord {
  uint16_t word = 0;
  uint16_t tile_id = 0;
  uint8_t palette = 0;
  bool priority = false;
  bool h_flip = false;
  bool v_flip = false;
  int vram_slot = 0;
  int tile_in_sheet = 0;
  bool in_bg_sheet_range = false;
};

WallJointDecodedWord DecodeWallJointWord(uint16_t word);

struct WallJointWriterEntry {
  int draw_order = 0;
  std::string
      source_kind;  // room_object, door, special_table, layout_background, unmodeled
  int list_index = -1;    // 0..2 stream index for room_object, -1 otherwise
  int object_index = -1;  // index in room objects for room_object/special_table
  int door_index = -1;    // index in room doors for door
  int object_id = -1;     // 0x000..0xFFF or -1
  int door_type = -1;
  int door_direction = -1;
  std::string door_name;
  int object_x = 0;
  int object_y = 0;
  int object_size = 0;
  std::string target_layer;  // "bg1" or "bg2"
  WallJointDecodedWord tile;
  std::optional<int> pattern_col;
  std::optional<int> pattern_row;
  std::optional<int> pattern_index;
  std::optional<uint32_t> pattern_pc_address;
  std::string class_label;
  std::string role_group;
  WallJointProvenance provenance = WallJointProvenance::kUnmodeledSource;
  bool inherited = false;
  bool unmodeled = false;
  std::string unmodeled_reason;
  bool overwritten_same_layer = false;
  bool is_final_bg_writer = false;
};

struct WallJointNeighborCell {
  int tile_x = 0;
  int tile_y = 0;
  uint16_t bg1_word = 0;
  uint16_t bg2_word = 0;
  std::string effective_layer;  // "bg1", "bg2", or "none"
  WallJointDecodedWord effective_tile;
  int final_object_id = -1;
  std::string final_source_kind;
  std::string provenance;
  bool inherited = false;
  bool unmodeled = false;
  int source_sheet_id = -1;
  std::optional<int> pattern_col;
  std::optional<int> pattern_row;
  bool has_custom_collision = false;
  uint8_t upper_attr = 0;
  uint8_t lower_attr = 0;
};

struct WallJointCharacterUseRoom {
  int room_id = 0;
  int bg1_hits = 0;
  int bg2_hits = 0;
};

struct WallJointInspectRequest {
  Rom* rom = nullptr;
  GameData* game_data = nullptr;      // Optional cached GameData; never mutated
  const Room* loaded_room = nullptr;  // Optional already-rendered Room from UI
  int room_id = 0;
  int tile_x = 0;
  int tile_y = 0;
  WallJointLayerFilter layer = WallJointLayerFilter::kAuto;
  std::optional<int> entrance_id;
  std::optional<int> graphics_entrance_id;
  std::filesystem::path code_folder;
  std::filesystem::path
      contact_library;  // optional explicit project contact measurements
  const DungeonTilePatterns* legacy_patterns = nullptr;
  bool ignore_legacy_tile_patterns = false;
  const WallKitRoomProfile* profile_override = nullptr;
  const std::map<uint32_t, uint16_t>* tile_pattern_word_overrides = nullptr;
  int neighborhood_radius = 0;  // 0..8
  bool scan_character_usage = true;
  int max_usage_scan_rooms = -1;  // -1 = all active rooms in ROM
};

struct WallJointInspectResult {
  int room_id = 0;
  int tile_x = 0;
  int tile_y = 0;
  WallJointLayerFilter layer_filter = WallJointLayerFilter::kAuto;
  std::optional<int> entrance_id;
  std::optional<int> graphics_entrance_id;

  uint8_t room_blockset = 0;
  uint8_t effective_blockset = 0;
  uint8_t main_blockset = 0;
  uint8_t palette_id = 0;
  std::array<uint8_t, 8> graphics_sheets{};

  // Active wall-kit / profile resolution.
  std::string
      kit_source_kind;  // compiled_wkpm, project_wall_profiles, preview_override, vanilla
  uint8_t profile_id = 0;
  std::string profile_name;
  std::string kit_name;
  std::string words_file;
  std::vector<int>
      kit_assigned_rooms;  // Other rooms assigned to the kit/profile

  // Final tilemap and composition state at (tile_x, tile_y).
  uint16_t bg1_word = 0;
  uint16_t bg2_word = 0;
  WallJointDecodedWord bg1_tile;
  WallJointDecodedWord bg2_tile;
  std::string effective_layer;  // "bg1", "bg2", or "none"
  WallJointDecodedWord effective_tile;
  std::string composition_mode;
  int same_layer_overwritten_count = 0;
  bool bg_composited = false;
  uint8_t layer_merge_id = 0;
  std::string layer_merge_name;
  bool layer2_on_top = false;
  bool layer2_translucent = false;
  bool layer2_visible = false;

  // Source sheet resolution for effective_tile.
  int source_sheet_id = -1;
  bool sheet_overridden = false;
  bool sheet_remapped = false;
  int remapped_target_sheet = -1;
  int remapped_world = -1;

  // Collision / attribute state at (tile_x, tile_y).
  uint8_t upper_attr = 0;
  std::string upper_name;
  std::string upper_source;
  uint8_t lower_attr = 0;
  std::string lower_name;
  std::string lower_source;
  bool has_custom_collision_override = false;
  uint8_t custom_collision_tile = 0;
  std::string custom_collision_name;

  // Provenance and editable target for effective_writer.
  std::optional<WallJointWriterEntry> final_bg1_writer;
  std::optional<WallJointWriterEntry> final_bg2_writer;
  std::optional<WallJointWriterEntry> effective_writer;
  WallJointProvenance provenance = WallJointProvenance::kEmpty;
  bool inherited = false;
  bool unmodeled = false;
  std::string unmodeled_reason;

  std::string editable_words_file;
  std::optional<uint16_t> editable_class_id;
  std::optional<int> editable_pattern_col;
  std::optional<int> editable_pattern_row;
  std::optional<int> editable_pattern_index;
  std::optional<uint32_t> editable_pc_address;
  std::optional<DoorDirection> editable_door_direction;
  std::optional<DoorType> editable_door_type;

  // All writers that wrote to (tile_x, tile_y) in exact draw order.
  std::vector<WallJointWriterEntry> writers;
  std::string contact_library;
  std::vector<StairContactFinding> stair_contacts;

  // Cross-room usage scan for effective_tile.tile_id on source_sheet_id.
  bool usage_scan_performed = false;
  int rooms_scanned = 0;
  std::vector<WallJointCharacterUseRoom> measured_character_uses;

  // Surrounding cells when neighborhood_radius > 0.
  std::vector<WallJointNeighborCell> neighbors;
};

absl::StatusOr<WallJointInspectResult> InspectWallJoint(
    const WallJointInspectRequest& request);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_WALL_JOINT_INSPECTOR_H_
