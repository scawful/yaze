#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_SPRITE_AUDITS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_SPRITE_AUDITS_H_

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"
#include "zelda3/sprite/sprite_requirements.h"

namespace yaze::cli::handlers {

// Sprite property tables ($0D:B173 health, $0D:B266 bump, $0D:B632 prize).
inline constexpr int kSpriteHealthPc = 0x6B173;
inline constexpr int kSpriteBumpPc = 0x6B266;
inline constexpr int kSpritePrizePackPc = 0x6B632;
inline constexpr int kSpritesetTablePc = 0x5B57;
inline constexpr int kSpritesetCount = 144;
inline constexpr int kUnderworldSpritesetBase = 0x40;

struct SpriteProperty {
  uint8_t hp = 0;
  uint8_t bump = 0;
  uint8_t prize = 0;
};

struct EncounterSprite {
  int id = 0;
  int x = 0;
  int y = 0;
  bool overlord = false;
  int key_drop = 0;
  std::optional<uint8_t> subtype = std::nullopt;
};

struct EncounterRoom {
  int room_id = 0;
  std::string owner_id;
  std::string owner_name;
  std::vector<EncounterSprite> sprites;
};

struct EncounterArea {
  int map_id = 0;
  int game_state = 0;
  std::vector<EncounterSprite> sprites;
};

struct EncounterPlacement {
  int x = 0;
  int y = 0;
  int key_drop = 0;
};

struct EnemyRollup {
  int sprite_id = 0;
  int count = 0;
  int hp = 0;
  int damage = 0;
  int prize_pack = 0;
  int hp_sum = 0;
  int damage_sum = 0;
  int key_drop_count = 0;
  std::vector<EncounterPlacement> placements;
};

struct RoomEncounterReport {
  int room_id = 0;
  std::string owner_id;
  std::string owner_name;
  int enemy_count = 0;
  int hp_sum = 0;
  int damage_sum = 0;
  int max_hp = 0;
  int max_damage = 0;
  bool spike = false;
  std::vector<std::string> spike_reasons;
  std::vector<EnemyRollup> enemies;
};

struct DungeonEncounterReport {
  std::string owner_id;
  std::string owner_name;
  int enemy_room_count = 0;
  int enemy_count = 0;
  int hp_sum = 0;
  int damage_sum = 0;
  int max_room_hp = 0;
  int max_room_id = -1;
  int enemy_room_hp_mean = 0;
  std::vector<int> rooms;
  std::vector<int> spike_rooms;
};

struct AreaEncounterReport {
  int map_id = 0;
  int game_state = 0;
  int enemy_count = 0;
  int hp_sum = 0;
  int damage_sum = 0;
  int max_hp = 0;
  int max_damage = 0;
  bool spike = false;
  std::vector<std::string> spike_reasons;
  std::vector<EnemyRollup> enemies;
};

struct EncounterCensus {
  std::vector<RoomEncounterReport> rooms;
  std::vector<DungeonEncounterReport> dungeons;
  std::vector<AreaEncounterReport> areas;
};

struct EncounterCensusOptions {
  // One sprite id this many times in a room or area is a count spike.
  int spike_count = 5;
};

// Enemies are non-overlord sprites with health 1..254. A room HP spike is a
// room at least twice the mean of the owner's enemy rooms (needs 3+ such
// rooms). Count spikes fire on their own.
EncounterCensus BuildEncounterCensus(
    const std::vector<EncounterRoom>& rooms,
    const std::vector<EncounterArea>& areas,
    const std::array<SpriteProperty, 256>& properties,
    const EncounterCensusOptions& options = {});

struct SpriteDrawCost {
  int oam = 1;
  int cost = 1;
  // Spriteset-table values the sprite draws from. Zero entries are unused.
  std::vector<uint8_t> required_sheets;
};

using SpriteDrawLookup = std::function<SpriteDrawCost(int sprite_id)>;

struct SpriteAuditPlacementIssue {
  int actor_index = 0;
  uint8_t sprite_id = 0;
  std::string sprite_name;
  int x = 0;
  int y = 0;
  int required_slot = -1;
  uint8_t loaded_sheet = 0;
  std::vector<uint8_t> expected_sheets;
  std::optional<zelda3::SpriteSlotRequirement> alt_slot;
  std::string status;           // "missing_sheet" or "unmapped"
  std::string diagnostic_code;  // "SPR-GFX-001" or "SPR-GFX-002"
  std::string note;
};

struct SpriteWorldGateIssue {
  int actor_index = 0;
  uint8_t sprite_id = 0;
  std::string sprite_name;
  int x = 0;
  int y = 0;
  uint8_t required_world = 0;
  uint8_t room_world = 0;
};

struct RoomSpriteLoadInput {
  int room_id = 0;
  int spriteset = 0;
  uint8_t effective_spr_gfx = 0;
  bool spriteset_ok = true;
  std::array<uint8_t, 4> spriteset_values{};
  std::array<uint8_t, 4> effective_sheets{};
  std::array<uint8_t, 8> sheets{};
  std::vector<int> sprite_ids;
  std::vector<EncounterSprite> sprite_placements;
  std::optional<uint8_t> saved_world;
  std::vector<uint8_t> reaching_worlds;
  bool castle_upload = false;
  bool spark_slot2_draw = false;
};

struct SpriteTypeLoad {
  int sprite_id = 0;
  int count = 0;
  int oam_each = 0;
  int cost_each = 0;
  std::vector<uint8_t> missing_sheets;
  std::string resolved_name;
};

struct SpriteSlotOverwrite {
  int writer_id, reader_id, slot, actor_index, x, y;
  std::string writer_name, reader_name;
};

struct RoomSpriteLoadReport {
  int room_id = 0;
  int spriteset = 0;
  uint8_t effective_spr_gfx = 0;
  bool spriteset_ok = true;
  std::array<uint8_t, 4> spriteset_values{};
  std::array<uint8_t, 4> effective_sheets{};
  std::array<uint8_t, 8> sheets{};
  int sprite_count = 0;
  int oam_estimate = 0;
  int cost_weight = 0;
  bool missing_gfx = false;
  bool slow_risk = false;
  std::vector<uint8_t> missing_sheets;
  std::vector<SpriteTypeLoad> types;
  std::vector<SpriteAuditPlacementIssue> placement_issues;
  std::optional<uint8_t> saved_world;
  std::vector<uint8_t> reaching_worlds;
  std::vector<SpriteWorldGateIssue> world_gate_issues;
  std::vector<zelda3::DynamicVramSlotConflict> dynamic_vram_conflicts;
  std::vector<SpriteSlotOverwrite> slot_overwrites;
};

struct SpriteLoadThresholds {
  int slow_sprites = 8;
  int slow_oam = 16;
  int slow_cost = 32;
};

// `required_sheets` are compared with the room's four spriteset bytes when
// `requirements == nullptr` (legacy vanilla behavior). When `requirements` is
// a project catalog (`oracle.sprite_requirements.v1`), slot-specific Page-1
// matching, `alt_slot`, `page0`/`dynamic_vram` exemptions, and contextual
// overrides are evaluated per placement.
std::vector<RoomSpriteLoadReport> AuditSpriteLoads(
    const std::vector<RoomSpriteLoadInput>& rooms,
    const SpriteDrawLookup& lookup, const SpriteLoadThresholds& thresholds,
    const zelda3::SpriteRequirementsCatalog* requirements = nullptr);

struct OverworldAreaPhaseSpriteAudit {
  int map_id = 0;
  int parent_map_id = 0;
  int game_state = 0;  // 0, 1, 2
  uint8_t spr_gfx = 0;
  bool spriteset_ok = true;
  std::array<uint8_t, 4> effective_sheets{};
  int sprite_count = 0;
  int overlord_count = 0;
  int estimated_oam_tiles = 0;
  bool likely_lag = false;
  std::string stream_error;
  std::vector<SpriteAuditPlacementIssue> missing_gfx;
  std::vector<zelda3::DynamicVramSlotConflict> dynamic_vram_conflicts;
  std::vector<SpriteSlotOverwrite> slot_overwrites;
};

struct OverworldSpriteLoadAuditOptions {
  std::optional<int> map_id;      // Filter to a single map (0x00..0xBF)
  std::optional<int> game_state;  // Filter to phase 0, 1, or 2
  bool include_tail = true;       // Scan 0xA0..0xBF when OOSOW192 is valid
  bool roots_only = false;        // Skip child maps (parent != map_id)
  int slow_sprite_threshold = 12;
  int slow_tile_threshold = 44;
  bool only_issues = false;
};

struct OverworldSpriteLoadAuditResult {
  int map_capacity = 160;
  std::vector<OverworldAreaPhaseSpriteAudit> areas;
};

absl::StatusOr<OverworldSpriteLoadAuditResult> AuditOverworldSpriteLoads(
    const Rom& rom, const OverworldSpriteLoadAuditOptions& options,
    const zelda3::SpriteRequirementsCatalog* requirements = nullptr);

class DungeonEncounterCensusCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-encounter-census"; }
  std::string GetOutputTitle() const override {
    return "Dungeon Encounter Census";
  }
  std::string GetUsage() const override {
    return "dungeon-encounter-census [--room <hex>] [--dungeon <owner>] "
           "[--map <hex>] [--spike-count <n>] [--no-overworld] "
           "[--format <json|text>]";
  }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class SpriteSheetCatalogCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "sprite-sheet-catalog"; }
  std::string GetOutputTitle() const override { return "Sprite Sheet Catalog"; }
  std::string GetUsage() const override {
    return "sprite-sheet-catalog --oracle-root <checkout> "
           "[--room <hex> | --map <hex>] [--strict]";
  }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser&) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class SpritesetSlotCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "gfx-spriteset-slot"; }
  std::string GetOutputTitle() const override {
    return "Shared spriteset slot";
  }
  std::string GetUsage() const override {
    return "gfx-spriteset-slot --project-context <project.yaze> "
           "(--inspect [--row <hex|all>] | --plan <edits.json> | --row <hex> "
           "--slot <0..3> --expect-raw "
           "<hex> "
           "--sheet <global hex> [--world <0..4>]) [--write --out <new "
           "temporary .sfc>]";
  }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override {
    if (parser.HasFlag("inspect"))
      return parser.RequireArgs({"project-context"});
    if (parser.HasFlag("plan") || parser.GetString("plan"))
      return parser.RequireArgs({"plan", "project-context"});
    return parser.RequireArgs(
        {"row", "slot", "expect-raw", "sheet", "project-context"});
  }
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class DungeonSpriteLoadAuditCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-sprite-load-audit"; }
  std::string GetOutputTitle() const override {
    return "Dungeon Sprite Load Audit";
  }
  std::string GetUsage() const override {
    return "dungeon-sprite-load-audit [--room <hex>] "
           "[--project|--project-context <path>] "
           "[--code-folder <dir>] [--requirements <json>] "
           "[--compare <baseline-audit.json>] [--only-issues] "
           "[--slow-sprites <n>] [--slow-oam <n>] [--slow-cost <n>] "
           "[--format <json|text>]";
  }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldSpriteLoadAuditCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-sprite-load-audit"; }
  std::string GetOutputTitle() const override {
    return "Overworld Sprite Load Audit";
  }
  std::string GetUsage() const override {
    return "overworld-sprite-load-audit [--map <hex>] [--state <0|1|2>] "
           "[--project|--project-context <path>] [--code-folder <dir>] "
           "[--requirements <json>] [--compare <baseline-audit.json>] "
           "[--no-tail] [--roots-only] [--slow-sprites <n>] [--slow-tiles <n>] "
           "[--only-issues] [--format <json|text>]";
  }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_SPRITE_AUDITS_H_
