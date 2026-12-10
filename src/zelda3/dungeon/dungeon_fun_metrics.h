#ifndef YAZE_ZELDA3_DUNGEON_DUNGEON_FUN_METRICS_H_
#define YAZE_ZELDA3_DUNGEON_DUNGEON_FUN_METRICS_H_

// Live fun & difficulty metrics engine for ALTTP dungeon rooms and rollups.
//
// Evaluates directly from in-memory `zelda3::Room` instances (and lists of
// rooms) so both live editor panels (before Save) and CLI tools (`z3ed
// dungeon-fun-score`) share identical scoring semantics.
//
// Supports loading an optional custom sprite metrics registry JSON (auto-
// discovered from ROM/project parent directories or passed explicitly) with a
// clean fallback to vanilla ALTTP sprite names and bump-damage tables
// ($06F427 / $0DB173 / $0DB266).

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze {
class Rom;
namespace zelda3 {

class Room;

// Vanilla LoROM PC offsets for sprite damage and health tables.
inline constexpr uint32_t kBumpDamageGroupsPc = 0x037427;  // 10 x 3 bytes
inline constexpr uint32_t kSpriteHealthTablePc = 0x6B173;  // 256 bytes
inline constexpr uint32_t kSpriteBumpTablePc = 0x6B266;    // 256 bytes

// Severity thresholds for damage-to-heart ratio and sprite slot usage.
inline constexpr double kDamageRatioOkMax = 0.30;
inline constexpr double kDamageRatioWarnMax = 0.35;
inline constexpr double kDefaultOneHitThreshold = 0.25;
inline constexpr int kDefaultDoorwayHazardRadius = 4;  // 16x16 sprite tiles
inline constexpr int kSpriteSlotWarnThreshold = 14;
inline constexpr int kSpriteSlotErrorThreshold = 16;

enum class MailTier : uint8_t {
  kGreen = 0,
  kBlue = 1,
  kRed = 2,
};

const char* MailTierName(MailTier mail);
std::optional<MailTier> ParseMailTier(std::string_view text);

enum class FunMetricSeverity : uint8_t {
  kOk = 0,
  kWarn = 1,
  kFail = 2,
};

const char* FunMetricSeverityName(FunMetricSeverity severity);

// One row of Sprite_BumpDamageGroups ($06F427), stored in 1/8-heart HP units.
struct BumpDamageGroup {
  uint8_t green_hp = 0;
  uint8_t blue_hp = 0;
  uint8_t red_hp = 0;

  uint8_t ForMail(MailTier mail) const {
    switch (mail) {
      case MailTier::kBlue:
        return blue_hp;
      case MailTier::kRed:
        return red_hp;
      case MailTier::kGreen:
      default:
        return green_hp;
    }
  }
};

// ROM-backed (or vanilla fallback) sprite HP and bump-damage lookup tables.
struct SpritePropertyTable {
  std::array<BumpDamageGroup, 10> damage_groups{};
  std::array<uint8_t, 256> sprite_hp{};
  std::array<uint8_t, 256> sprite_bump{};
  bool loaded_from_rom = false;

  static SpritePropertyTable FromVanillaDefaults();
  static SpritePropertyTable FromRom(const Rom* rom);

  int DamageClassToHp(int damage_class, MailTier mail) const;
  double DamageClassToHearts(int damage_class, MailTier mail) const;
  uint8_t HealthFor(int sprite_id) const;
  int DamageClassFor(int sprite_id) const;
};

struct SpriteMetricsSubtypeOverride {
  std::optional<std::string> display_name;
  std::optional<std::string> category;
  std::optional<bool> harmless;
  std::optional<bool> hazard_exempt;
  std::optional<int> damage_class;
  std::optional<double> damage_hearts_green;
  std::optional<double> damage_hearts_blue;
  std::optional<double> damage_hearts_red;
  std::optional<int> hp;
  std::vector<int> room_ids;
};

struct SpriteMetricsEntry {
  int sprite_id = 0;
  std::string display_name;
  std::string vanilla_name;
  std::string category;
  bool hijacked_vanilla = false;
  bool harmless = false;
  bool hazard_exempt = false;
  std::optional<int> damage_class;
  std::optional<double> damage_hearts_green;
  std::optional<double> damage_hearts_blue;
  std::optional<double> damage_hearts_red;
  std::optional<int> hp;
  std::string notes;
  std::map<int, SpriteMetricsSubtypeOverride> subtypes;
};

// Optional custom sprite & damage-stats registry loaded from JSON.
class SpriteMetricsRegistry {
 public:
  SpriteMetricsRegistry() = default;

  static absl::StatusOr<SpriteMetricsRegistry> LoadFromFile(
      const std::filesystem::path& path);
  static absl::StatusOr<SpriteMetricsRegistry> LoadFromJsonString(
      std::string_view json_text, std::string source_label = "");

  // Walks up parent directories of `hint_path` (a ROM file or project folder)
  // looking for a sprite registry JSON under `Data/qa/` (e.g.
  // `sprite_registry.json` or `*_sprite_registry.json`).
  static std::optional<std::filesystem::path> FindDefaultRegistryPath(
      const std::filesystem::path& hint_path);

  bool empty() const { return entries_.empty() && hazard_exempt_ids_.empty(); }
  size_t size() const { return entries_.size(); }
  const std::string& source_path() const { return source_path_; }
  const std::set<int>& hazard_exempt_ids() const { return hazard_exempt_ids_; }

  bool IsHazardExempt(int sprite_id) const;

  // Resolves effective sprite metadata for `(sprite_id, subtype, room_id)`.
  std::optional<SpriteMetricsEntry> Resolve(
      int sprite_id, std::optional<int> subtype = std::nullopt,
      std::optional<int> room_id = std::nullopt) const;

 private:
  std::string source_path_;
  std::set<int> hazard_exempt_ids_;
  std::map<int, SpriteMetricsEntry> entries_;
};

struct SpriteMetricBreakdown {
  int sprite_id = 0;
  int subtype = 0;
  std::string name;
  int x = 0;  // 16x16 sprite tile coordinate (0..31).
  int y = 0;
  int layer = 0;
  int damage_class = 0;
  double damage_green = 0.0;
  double damage_blue = 0.0;
  double damage_red = 0.0;
  double effective_damage = 0.0;
  int hp = 0;
  bool is_enemy = false;
  bool is_overlord = false;
  bool harmless = false;
  bool hazard_exempt = false;
  bool from_registry = false;
};

struct DoorwayHazard {
  int sprite_id = 0;
  std::string name;
  int x = 0;
  int y = 0;
  int anchor_x = 0;
  int anchor_y = 0;
  int distance = 0;
  double hit_hearts = 0.0;
  std::string reason;
};

struct TagWarning {
  int tag_slot = 0;  // 1 or 2.
  uint8_t tag_value = 0;
  std::string tag_name;
  std::string code;
  std::string message;
};

struct FunMetricsOptions {
  int expected_hearts = 6;
  MailTier mail_tier = MailTier::kGreen;
  // When true, ignores `registry` and scores with vanilla ALTTP names,
  // bump-damage tables, and hazard sprite IDs.
  bool vanilla_mode = false;
  double one_hit_threshold = kDefaultOneHitThreshold;
  int doorway_hazard_radius = kDefaultDoorwayHazardRadius;
  // Optional non-owning pointers; null falls back to vanilla / room ROM.
  const SpriteMetricsRegistry* registry = nullptr;
  const SpritePropertyTable* property_table = nullptr;
};

struct RoomFunMetrics {
  int room_id = 0;
  int expected_hearts = 6;
  MailTier mail_tier = MailTier::kGreen;
  int max_hit_hp = 0;  // 1/8-heart units.
  double max_hit_hearts = 0.0;
  double damage_to_heart_ratio = 0.0;
  FunMetricSeverity severity = FunMetricSeverity::kOk;
  int enemy_count = 0;
  bool is_zero_enemy_rest_beat = true;
  bool is_low_threat_breather = true;
  int sprite_slot_count = 0;
  FunMetricSeverity sprite_slot_severity = FunMetricSeverity::kOk;
  std::vector<DoorwayHazard> doorway_hazards;
  std::vector<TagWarning> tag_warnings;
  std::vector<SpriteMetricBreakdown> per_sprite_breakdown;
  bool flagged = false;
};

struct DungeonFunRollup {
  int room_count = 0;
  int flagged_rooms = 0;
  int zero_enemy_rooms = 0;
  int low_threat_rooms = 0;
  double peak_hit_hearts = 0.0;
  double peak_damage_to_heart = 0.0;
  FunMetricSeverity peak_severity = FunMetricSeverity::kOk;
  double combat_rest_rhythm = 0.0;  // zero_enemy_rooms / room_count.
  double breather_ratio = 0.0;      // low_threat_rooms / room_count.
  int max_pressure_streak = 0;
  int total_doorway_hazards = 0;
  int total_tag_warnings = 0;
  std::vector<RoomFunMetrics> rooms;
};

// An author-specified sequence may pass through the same room several times.
// Encounter estimates describe the room's authored roster on each visit.
struct DungeonRouteVisit {
  int room_id;
  int previous_visit;  // Zero-based visit index, or -1 on first arrival.
  int enemy_count;
  double peak_hit_hearts;
  int doorway_hazards;
};

struct DungeonRoutePacing {
  std::vector<DungeonRouteVisit> visits;
  int revisits = 0;
  int longest_encounter_stretch = 0;
};

// An authored campaign scenario. HP uses eighths of a heart and magic uses
// the engine's meter units. Entry items and optional pickups stay distinct.
struct DungeonEntryProfile {
  std::string stop, name, source;
  std::vector<std::string> available_items, optional_items, earned_inside;
  int capacity_min = 0, capacity_reference = 0, capacity_max = 0;
  int current_hp_min = 0, magic_min = 0, magic_max = 0;
  std::vector<MailTier> mail;
  std::vector<std::string> magic_upgrades;
  struct Action {
    std::string name, item, source;
    std::array<int, 3> magic_cost;  // Normal, half and quarter magic.
    int repetition_limit;
    int UsesAt(int magic, std::string_view upgrade) const;
  };
  std::vector<Action> actions;
};
absl::StatusOr<DungeonEntryProfile> ReadDungeonEntryProfile(
    const std::filesystem::path& path, const std::string& stop);

// Both the Workbench and z3ed accept comma-separated hex room IDs.
absl::StatusOr<std::vector<int>> ParseDungeonRouteVisits(
    std::string_view sequence, int room_count);
DungeonRoutePacing DescribeDungeonRoutePacing(
    const std::vector<RoomFunMetrics>& visits);

// Authored alternatives for a room, as recorded by a v1 dungeon route plan.
// Referenced evidence is a citation supplied by the author.
struct DungeonRouteLeg {
  std::string id, from, to, mechanic, note, evidence, known_issue;
  std::vector<std::string> capabilities;
  bool advisory = false;
  // A cited design comparison supplied by the plan author.
  struct Reference {
    std::string work, example, player_action, review_question, source;
  };
  std::vector<Reference> references;
};
using DungeonRouteLegs = std::map<int, std::vector<DungeonRouteLeg>>;
absl::StatusOr<DungeonRouteLegs> LoadDungeonRouteLegs(
    const std::filesystem::path& path, int room_count);

// Static reference snapshot for each of the 12 main vanilla ALTTP dungeons.
struct VanillaDungeonReference {
  std::string_view id;
  std::string_view name;
  std::string_view world;
  std::string_view tier;
  int room_count = 0;
  std::string_view dungeon_item;
  int expected_hearts = 0;
  MailTier expected_mail = MailTier::kGreen;
  double damage_to_heart_ratio = 0.0;
  double max_hit_hearts = 0.0;
  double combat_rest_rhythm = 0.0;
  double breather_ratio = 0.0;
  int max_pressure_streak = 0;
  int flagged_rooms = 0;
  int one_hit_danger_rooms = 0;
  int hazard_near_path_rooms = 0;
};

FunMetricSeverity ClassifyDamageRatio(double ratio);
FunMetricSeverity ClassifySpriteSlotCount(int sprite_count);

// Pure in-memory evaluation of one room (works on unsaved editor edits).
RoomFunMetrics EvaluateRoomFunMetrics(const Room& room,
                                      const FunMetricsOptions& options = {});

// Evaluates a sequence of rooms and rolls up dungeon-wide pacing and danger.
DungeonFunRollup EvaluateDungeonFunRollup(
    const std::vector<const Room*>& rooms,
    const FunMetricsOptions& options = {});

// Aggregates precomputed per-room metrics into a dungeon rollup.
DungeonFunRollup ComputeDungeonFunRollup(
    std::vector<RoomFunMetrics> room_metrics);

// Returns the 12 main vanilla ALTTP dungeon references (EP..GT).
const std::array<VanillaDungeonReference, 12>& GetVanillaDungeonReferences();

// Case-insensitive lookup by short ID (e.g., "EP", "PD", "GT") or full name.
std::optional<VanillaDungeonReference> FindVanillaDungeonReference(
    std::string_view id_or_name);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_DUNGEON_FUN_METRICS_H_
