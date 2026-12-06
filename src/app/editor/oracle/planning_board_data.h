#ifndef YAZE_APP_EDITOR_ORACLE_PLANNING_BOARD_DATA_H
#define YAZE_APP_EDITOR_ORACLE_PLANNING_BOARD_DATA_H

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/hack_manifest.h"
#include "core/project.h"
#include "imgui/imgui.h"

namespace yaze {
class Rom;
namespace zelda3 {
struct GameData;
class Overworld;
}  // namespace zelda3
}  // namespace yaze

namespace yaze::editor {

// ============================================================================
// Planning Board Data Models (atlas.json, atlas/index.json, pins.json,
// regions.json, world_life.json)
// ============================================================================

struct TrackerBeat {
  std::string id;
  int act = 1;
  std::string label;
  std::string subtitle;
  std::string short_label;
  std::string needs;
  int index = 0;
};

struct TrackerEntry {
  std::string id;
  std::string name;
  std::string short_name;
  std::string icon;
  int act = 1;
  std::string beat;
  std::string earliest;
  int beat_index = 0;
  int earliest_index = 0;
  std::string
      kind;  // required|song|optional_mini|optional|ring|magic|bottle|maple
  std::string location;
  std::string receipt;
  std::string sram;
  std::string note;
  bool is_open = false;
  bool is_landed = false;
  bool is_event = false;
  bool rom_reconciled = false;
  int rom_chest_room = -1;
};

struct TrackerFlag {
  std::string id;
  std::string name;
  std::string sram;
  std::string beat;
  std::string clear_through;
  std::string evidence;
};

struct EarlyAllowedEntry {
  std::string entry;
  std::string reason;
};

struct UpgradeGroup {
  std::string id;
  std::string label;
  std::string kind;
  bool dashed = false;
  std::string status_filter;  // "open" | "landed" | ""
  std::vector<std::vector<std::string>> chains;
  std::vector<std::string> ids;
};

struct OpenCall {
  std::string key;
  std::string text;
  std::vector<std::string> ids;
};

struct ActMetadata {
  int act = 1;
  std::string name;
  std::string subtitle;
};

struct LaneMetadata {
  std::string label;
  std::vector<std::string> kinds;
};

struct AtlasWorld {
  std::string id;     // kalyxo | abyss | special
  std::string label;  // e.g. "Kalyxo (Light World)"
  std::string first;  // hex string: "00", "40", "80"
  int first_int = 0;
};

struct AtlasArea {
  std::string id;     // 2-char hex e.g. "00"
  std::string world;  // kalyxo | abyss | special
  std::string size;   // small | large | wide | tall
  int col = 0;
  int row = 0;
  int w = 1;
  int h = 1;
  std::string img;  // relative to atlas/, e.g. "ow/00.png"
  int sprites = 0;
  int entrances = 0;
  int holes = 0;
  int items = 0;
  bool live_rom_reconciled = false;
};

struct AtlasMarker {
  std::string
      layer;  // heart|entrance|hole|secret|warp|enemy|npc|boss|object|item
  std::string world;
  std::string map;
  float x = 0.0f;
  float y = 0.0f;
  std::string id;
  std::string label;
  std::string detail;
  std::string room;
  std::string dest_area;
  std::string dest_map;
  int phase = -1;  // -1 if unset
  std::string cat;
  std::string cat_src;
};

struct AtlasRoomChest {
  std::string item;
  bool big = false;
  std::string vanilla_name;
};

struct AtlasRoomSprite {
  std::string id;
  int x = 0;
  int y = 0;
  std::string name;
  std::string cat;
  std::string cat_src;
};

struct AtlasRoom {
  std::string id;  // 3-char uppercase hex e.g. "000"
  int id_int = 0;
  std::string label;
  std::string dungeon;
  std::string img;  // relative to atlas/
  std::string gfx;
  std::string img_rom;
  std::vector<AtlasRoomChest> chests;
  std::vector<AtlasRoomSprite> sprites;
  std::string err;
  bool live_rom_reconciled = false;
};

struct AtlasPin {
  std::string id;
  std::string world;  // kalyxo | abyss | special | dungeons | island
  float x = 0.0f;
  float y = 0.0f;
  std::string kind = "note";  // note | idea | todo | question | bug
  std::string text;
  std::string author = "scawful";
  std::string ts;
  bool done = false;
  std::string ref;
  std::string review_status;
  std::string raw_json;  // Preserved serialized object for roundtrip saves
};

struct AtlasRegion {
  std::string id;
  std::string name;
  std::string type;
  std::vector<std::string> maps;
  int revision = 1;
};

struct QuestNpcRef {
  std::string npc_id;
  std::string label;
  std::string icon_url;
  bool has_schedule = false;
  std::string schedule_summary;
};

struct QuestSramClaim {
  std::string symbol;
  std::string address;
  std::string bitmask;
  std::string bit_const;
  bool exclusive = false;
  std::string ownership_mode;
};

struct QuestStage {
  std::string stage_id;
  std::string label;
  std::string npc_id;
  std::string npc_label;
  std::string location_kind;
  std::string location_id;
  std::string map_key;
  std::string map_label;
  std::string map_img;
};

struct WorldQuest {
  std::string quest_id;
  std::string label;
  std::string category;
  std::string status;
  std::string sram_address;
  std::string bitmask;
  std::string sram_symbol;
  std::vector<QuestSramClaim> sram_claims;
  std::vector<QuestNpcRef> npcs;
  std::vector<QuestStage> stages;
  std::vector<std::string> map_keys;
  bool has_schedule = false;
  std::string notes;
};

struct NpcScheduleSlot {
  std::string area;
  std::string map_key;
  std::string map_label;
  int start_hour = 0;
  int end_hour = 23;
  std::string flags_req;
  int facing = 0;
  float world_x = 0.0f;
  float world_y = 0.0f;
  float local_x = 0.0f;
  float local_y = 0.0f;
  float norm_x = 0.0f;
  float norm_y = 0.0f;
};

struct DialogueSnippet {
  std::string id;
  std::string text;
};

struct TradingStep {
  int step = 0;
  std::string hex;
  std::string item_label;
  std::string const_name;
  std::string npc_id;
  std::string npc_label;
  std::string icon_url;
  bool is_dedicated_npc = false;
  std::string map_key;
  std::string map_label;
  std::string map_img;
  std::string status;
  std::string stage_label;
  std::vector<NpcScheduleSlot> schedule;
  std::vector<DialogueSnippet> messages;
};

struct WorldNpc {
  std::string npc_id;
  std::string label;
  std::string sprite_id;
  std::string subtype_hex;
  std::string npc_role;
  std::string region;
  std::string status;
  std::string icon_url;
  std::vector<NpcScheduleSlot> schedule;
  std::vector<std::string> map_keys;
  std::vector<std::string> quest_ids;
  std::vector<std::string> sram_flags;
  std::string source_asm;
  std::string notes;
  std::vector<DialogueSnippet> messages;
};

struct NightDiffEntry {
  std::string id;
  std::string name;
  std::string category;
  int delta = 0;
};

struct WorldLifeMapDiff {
  std::string map_key;
  std::string kind;
  std::string id;
  std::string label;
  std::string world;
  std::string img;
  int day_count = 0;
  int night_count = 0;
  int intro_count = 0;
  bool has_diff = false;
  int scheduled_npc_count = 0;
  std::vector<NightDiffEntry> added;
  std::vector<NightDiffEntry> removed;
};

struct PlanningBoardUpdate {
  std::string id;
  std::string ts;
  std::string agent;
  std::string status;  // needs-you | blocked | working | done | note
  std::string text;
  std::vector<std::string> ids;
  std::string ref;
  std::string board;
  std::string folder;
};

struct RomReconciliationSummary {
  bool rom_loaded = false;
  std::string rom_title;
  int ow_areas_updated = 0;
  int uw_rooms_updated = 0;
  int ow_sprites_found = 0;
  int ow_entrances_found = 0;
  int ow_holes_found = 0;
  int ow_items_found = 0;
  int uw_sprites_found = 0;
  int uw_chests_found = 0;
  int tracker_items_reconciled = 0;
  int day_night_diff_areas = 0;
};

struct PlanningBoardSnapshot {
  std::string rom_scan_error;
  std::filesystem::path board_dir;
  bool board_dir_exists = false;
  bool atlas_loaded = false;
  bool index_loaded = false;
  bool pins_loaded = false;
  bool regions_loaded = false;
  bool world_life_loaded = false;
  bool updates_loaded = false;
  bool rom_reconciled = false;
  RomReconciliationSummary rom_summary;

  std::string tracker_updated;
  std::string tracker_description;
  std::vector<TrackerBeat> beats;
  std::vector<TrackerEntry> entries;
  std::vector<TrackerFlag> flags;
  std::vector<EarlyAllowedEntry> early_allowed;
  std::unordered_map<std::string, std::string> icon_data_uris;
  std::vector<UpgradeGroup> upgrade_groups;
  std::vector<OpenCall> open_calls;

  std::string atlas_built;
  std::string atlas_rom_sha256;
  std::string atlas_rom_sha1;
  int screen_size = 512;
  std::vector<AtlasWorld> worlds;
  std::vector<AtlasArea> areas;
  std::vector<AtlasMarker> markers;
  std::vector<AtlasRoom> rooms;

  std::vector<AtlasPin> pins;
  std::vector<AtlasRegion> regions;

  std::vector<WorldQuest> quests;
  std::vector<TradingStep> trading_chain;
  std::vector<WorldNpc> npcs;
  std::vector<std::string> scheduled_npc_ids;
  std::vector<std::string> areas_with_day_night_diff;
  std::vector<WorldLifeMapDiff> world_life_maps;
  std::vector<PlanningBoardUpdate> updates;

  std::unordered_map<std::string, int> beat_index_by_id;
  std::unordered_map<std::string, size_t> entry_index_by_id;
  std::unordered_map<std::string, size_t> room_index_by_id;
  std::unordered_map<std::string, size_t> area_index_by_id;
  std::vector<std::string> warnings;

  const TrackerEntry* FindEntry(const std::string& id) const;
  const TrackerBeat* FindBeat(const std::string& id) const;
  const AtlasRoom* FindRoom(const std::string& hex_id) const;
  const AtlasArea* FindArea(const std::string& hex_id) const;
  const WorldNpc* FindNpc(const std::string& npc_id) const;
};

// ============================================================================
// Image & Base64 Decoders
// ============================================================================

struct DecodedRgbaImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
};

absl::StatusOr<std::vector<uint8_t>> DecodeBase64(std::string_view input);
absl::StatusOr<DecodedRgbaImage> DecodePngBytesToRgba(
    const std::vector<uint8_t>& png_bytes);
absl::StatusOr<DecodedRgbaImage> DecodeBase64PngDataUri(
    std::string_view data_uri);
absl::StatusOr<DecodedRgbaImage> LoadPngFileToRgba(
    const std::filesystem::path& path);

// ============================================================================
// Directory Resolution, Loaders & Atomic Pin Persistence
// ============================================================================

std::filesystem::path ResolvePlanningBoardDir(
    const project::YazeProject* project = nullptr);

absl::Status LoadPlanningBoardSnapshot(const std::filesystem::path& board_dir,
                                       PlanningBoardSnapshot* out);

absl::Status SaveAtlasPin(const std::filesystem::path& board_dir,
                          const AtlasPin& pin, AtlasPin* saved_out = nullptr);

absl::Status ToggleAtlasPinDone(const std::filesystem::path& board_dir,
                                const std::string& pin_id,
                                bool* new_done_out = nullptr);

// ============================================================================
// Metadata & Navigation Target Extraction
// ============================================================================

const std::vector<ActMetadata>& GetTrackerActsMetadata();
const std::vector<LaneMetadata>& GetTrackerLanesMetadata();
std::vector<UpgradeGroup> BuildDefaultUpgradeGroups(
    const std::vector<TrackerEntry>& entries);
std::vector<OpenCall> BuildDefaultOpenCalls();

struct NavigationTarget {
  enum class Kind {
    kOverworldMap,
    kDungeonRoom,
    kDungeonArea,
    kStoryEvent,
  };

  Kind kind = Kind::kOverworldMap;
  std::string
      target;  // e.g. "ow:0x3A", "room:0x04B", "dungeon:D1", "story:B01_INTRO"
  std::string label;  // e.g. "OW $3A", "Room $04B", "D1 Mushroom Grotto"
  int numeric_id = -1;
};

std::string FormatMapHexId(int map_id);
std::string FormatRoomHexId(int room_id);

std::vector<NavigationTarget> ExtractNavigationTargets(
    const std::string& location_or_text,
    const core::HackManifest* manifest = nullptr,
    const std::string& hint_beat_id = "");

std::vector<NavigationTarget> ExtractNavigationTargetsForEntry(
    const TrackerEntry& entry, const core::HackManifest* manifest = nullptr);

std::vector<NavigationTarget> ExtractNavigationTargetsForBeat(
    const TrackerBeat& beat, const std::vector<TrackerEntry>& entries,
    const core::HackManifest* manifest = nullptr);

std::vector<NavigationTarget> ExtractNavigationTargetsForQuest(
    const WorldQuest& quest, const core::HackManifest* manifest = nullptr);

std::vector<NavigationTarget> ExtractNavigationTargetsForTradingStep(
    const TradingStep& step, const core::HackManifest* manifest = nullptr);

const AtlasArea* FindAreaForOverworldMap(const PlanningBoardSnapshot& snapshot,
                                         int map_id);
const AtlasArea* FindAreaAtWorldPixel(const PlanningBoardSnapshot& snapshot,
                                      const std::string& world, float x,
                                      float y);
std::optional<int> OverworldMapIdFromWorldPixel(
    const PlanningBoardSnapshot& snapshot, const std::string& world, float x,
    float y);
std::optional<int> RoomNumericIdFromDungeonPixel(float x, float y);
std::string RoomIdFromDungeonPixel(float x, float y);

// ============================================================================
// Pure Testable Graph & Atlas Geometry Layouts
// ============================================================================

struct RectF {
  float x = 0.0f;
  float y = 0.0f;
  float w = 0.0f;
  float h = 0.0f;
};

struct ActBannerLayout {
  int act = 1;
  std::string name;
  std::string subtitle;
  RectF rect;
};

struct BeatCardLayout {
  std::string entry_id;
  int beat_index = 0;
  int earliest_index = 0;
  RectF rect;
};

struct BeatColumnLayout {
  std::string beat_id;
  int beat_index = 0;
  int act = 1;
  RectF column_rect;
  RectF header_rect;
  std::vector<BeatCardLayout> items;
  std::vector<BeatCardLayout> events;
};

struct BeatEdgeLayout {
  int from_beat_index = 0;
  int to_beat_index = 0;
  ImVec2 from_pos{0.0f, 0.0f};
  ImVec2 to_pos{0.0f, 0.0f};
};

struct BeatPhaseGraphLayout {
  std::vector<ActBannerLayout> acts;
  std::vector<BeatColumnLayout> beats;
  std::vector<BeatEdgeLayout> edges;
  float event_band_y = 0.0f;
  float event_band_h = 0.0f;
  float total_width = 0.0f;
  float total_height = 0.0f;
};

BeatPhaseGraphLayout ComputeBeatPhaseGraphLayout(
    const PlanningBoardSnapshot& snapshot, float column_width = 212.0f,
    float column_gap = 18.0f, float card_height = 44.0f, float card_gap = 6.0f,
    float header_height = 70.0f);

struct LadderNodeLayout {
  std::string entry_id;
  size_t chain_index = 0;
  size_t step_index = 0;
  int beat_index = 0;
  std::string beat_short;
  RectF rect;
};

struct LadderLinkLayout {
  std::string from_entry_id;
  std::string to_entry_id;
  ImVec2 from_pos{0.0f, 0.0f};
  ImVec2 to_pos{0.0f, 0.0f};
  bool dashed = false;
};

struct LadderTrackLayout {
  std::string group_id;
  std::string label;
  std::string kind;
  bool dashed = false;
  RectF rect;
  std::vector<LadderNodeLayout> nodes;
  std::vector<LadderLinkLayout> links;
};

struct UpgradeLadderLayout {
  std::vector<LadderTrackLayout> tracks;
  float total_width = 0.0f;
  float total_height = 0.0f;
};

UpgradeLadderLayout ComputeUpgradeLadderLayout(
    const PlanningBoardSnapshot& snapshot, float track_label_width = 156.0f,
    float node_width = 166.0f, float node_height = 44.0f,
    float node_gap_x = 34.0f, float row_gap_y = 14.0f);

struct DungeonGroupHeaderLayout {
  std::string name;
  std::string id;
  std::string kind;
  std::string source;  // registry | labels | other
  int room_count = 0;
  float x = 0.0f;
  float y = 0.0f;
  float w = 0.0f;
};

struct DungeonGroupInfo {
  std::string name;
  std::string id;
  std::string kind;
  std::string source;
  std::vector<std::string> room_ids;
};

struct DungeonClusterLayout {
  std::vector<DungeonGroupInfo> groups;
  std::vector<DungeonGroupHeaderLayout> headers;
  std::unordered_map<std::string, ImVec2> room_positions;
  std::unordered_map<std::string, std::string> room_group_names;
  std::unordered_map<std::string, std::string> room_display_labels;
  bool grid_mode = false;
  float total_width = 0.0f;
  float total_height = 0.0f;
};

DungeonClusterLayout ComputeDungeonClusterLayout(
    const std::vector<AtlasRoom>& rooms,
    const std::vector<core::DungeonEntry>& registry_dungeons = {},
    const std::string& filter_dungeon = "", bool grid_mode = false);

ImVec2 ComputeZoomToCursorPan(float current_zoom, ImVec2 current_pan,
                              ImVec2 cursor_rel, float new_zoom);

void ComputeFitZoomAndPan(ImVec2 bounds_min, ImVec2 bounds_max,
                          ImVec2 viewport_size, float* out_zoom,
                          ImVec2* out_pan, float padding_ratio = 0.94f,
                          float min_zoom = 0.05f, float max_zoom = 4.0f);

ImVec2 ComputeAtlasWorldOrigin(const std::string& view_mode,
                               const std::string& world_id,
                               float screen_size = 512.0f);

// Reconciles an already-loaded PlanningBoardSnapshot (or a fresh snapshot
// when no disk planning_board directory exists) against live open ROM /
// Overworld / GameData / HackManifest state so sprite/entrance/hole/item/chest
// counts, markers, and day/night diffs reflect live edits immediately.
absl::StatusOr<RomReconciliationSummary> ReconcilePlanningBoardWithRom(
    PlanningBoardSnapshot* snapshot, Rom* rom,
    const zelda3::Overworld* overworld = nullptr,
    zelda3::GameData* game_data = nullptr,
    const core::HackManifest* manifest = nullptr);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_PLANNING_BOARD_DATA_H
