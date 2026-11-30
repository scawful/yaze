#ifndef YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_SPRITE_AUDITS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_SPRITE_AUDITS_H_

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"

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

struct RoomSpriteLoadInput {
  int room_id = 0;
  int spriteset = 0;
  bool spriteset_ok = true;
  std::array<uint8_t, 4> spriteset_values{};
  std::array<uint8_t, 8> sheets{};
  std::vector<int> sprite_ids;
};

struct SpriteTypeLoad {
  int sprite_id = 0;
  int count = 0;
  int oam_each = 0;
  int cost_each = 0;
  std::vector<uint8_t> missing_sheets;
};

struct RoomSpriteLoadReport {
  int room_id = 0;
  int spriteset = 0;
  bool spriteset_ok = true;
  std::array<uint8_t, 4> spriteset_values{};
  std::array<uint8_t, 8> sheets{};
  int sprite_count = 0;
  int oam_estimate = 0;
  int cost_weight = 0;
  bool missing_gfx = false;
  bool slow_risk = false;
  std::vector<uint8_t> missing_sheets;
  std::vector<SpriteTypeLoad> types;
};

struct SpriteLoadThresholds {
  int slow_sprites = 8;
  int slow_oam = 16;
  int slow_cost = 32;
};

// `required_sheets` are compared with the room's four spriteset bytes.
// `missing_gfx` is an unreadable spriteset or a required value the room does
// not load. `slow_risk` is count, OAM, or cost at the thresholds.
std::vector<RoomSpriteLoadReport> AuditSpriteLoads(
    const std::vector<RoomSpriteLoadInput>& rooms,
    const SpriteDrawLookup& lookup, const SpriteLoadThresholds& thresholds);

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

class DungeonSpriteLoadAuditCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "dungeon-sprite-load-audit"; }
  std::string GetOutputTitle() const override {
    return "Dungeon Sprite Load Audit";
  }
  std::string GetUsage() const override {
    return "dungeon-sprite-load-audit [--room <hex>] [--slow-sprites <n>] "
           "[--slow-oam <n>] [--slow-cost <n>] [--format <json|text>]";
  }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_DUNGEON_SPRITE_AUDITS_H_
