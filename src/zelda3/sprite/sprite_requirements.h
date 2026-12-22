#ifndef YAZE_ZELDA3_SPRITE_SPRITE_REQUIREMENTS_H_
#define YAZE_ZELDA3_SPRITE_SPRITE_REQUIREMENTS_H_

#include <array>
#include <bitset>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "absl/status/statusor.h"
#include "rom/rom.h"

namespace yaze::zelda3 {

enum class GfxSheetWindowWorld : uint8_t;

inline constexpr char kProjectSpriteRequirementsPath[] =
    "Data/qa/sprite_requirements.json";
inline constexpr char kSpriteRequirementsSchemaV1[] =
    "oracle.sprite_requirements.v1";

// PC offset of the 4-byte-per-entry SpriteBlockset table ($00:DB57 -> 0x5B57).
inline constexpr int kSpriteBlocksetTablePc = 0x5B57;
inline constexpr int kSpriteBlocksetTableCount = 144;
inline constexpr uint8_t kSpriteBlocksetGlobalSheetBase = 0x73;

enum class SpriteRequirementScope : uint8_t {
  kBoth,
  kOverworld,
  kDungeon,
};

enum class SpriteRequirementKind : uint8_t {
  kStaticSheet,
  kPage0,
  kDynamicVram,
};

struct SpriteSlotRequirement {
  uint8_t slot = 0;                     // Page-1 slot index 0..3
  std::vector<uint8_t> allowed_sheets;  // Global sheet IDs (0x73..0xFE)
};

struct SpriteSpecificTiles {
  uint8_t slot = 0;
  std::vector<uint8_t> tiles;
  // A weapon or projectile read that coexists with the primary binding.
  bool additional_read = false;
};

struct SpriteDynamicVramInfo {
  std::vector<uint8_t> reads_slots;
  std::vector<uint8_t> vram_slots;
  std::vector<uint8_t> full_slots;
  std::vector<uint8_t> tiles;
  bool boss_dma = false;
};

struct SpriteOverrideCondition {
  std::optional<SpriteRequirementScope> scope;
  std::vector<int> context_ids;
  std::optional<int> context_min;
  std::optional<int> context_max;
  std::vector<int> phases;
  std::vector<uint8_t> subtypes;
  std::vector<uint8_t> spr_gfx;
  std::optional<SpriteSlotRequirement> loaded_slot_not_in;
  std::string contract_area;
  std::string contract_area_set;
  bool needs_castle_upload = false;
};

struct SpriteRequirementOverride {
  SpriteOverrideCondition when;
  bool exempt = false;
  bool unmapped = false;
  std::string name;
  std::optional<SpriteSlotRequirement> primary;
  std::optional<SpriteSlotRequirement> alt_slot;
  std::optional<SpriteDynamicVramInfo> dynamic_vram;
  std::vector<SpriteSpecificTiles> specific_tiles;
  std::string note;
};

struct SpriteRequirementEntry {
  uint8_t id = 0;
  std::string name;
  SpriteRequirementKind kind = SpriteRequirementKind::kStaticSheet;
  SpriteRequirementScope scope = SpriteRequirementScope::kBoth;
  std::optional<SpriteSlotRequirement> primary;
  std::optional<SpriteSlotRequirement> alt_slot;
  std::vector<SpriteRequirementOverride> overrides;
  std::optional<uint8_t> palette_row;
  std::optional<int> oam_tiles_max;
  std::optional<SpriteDynamicVramInfo> dynamic_vram;
  std::vector<SpriteSpecificTiles> specific_tiles;
  // Optional required world flag ($7EF3CA) for actor Prep to keep the sprite
  // alive (e.g. 0x40 for Dark World / Eon Abyss). Absent/null means ungated.
  std::optional<uint8_t> world_gate;
};

// Runtime ASM contracts parsed from a project's code_root (or safe Oracle
// defaults when code_root is absent).
struct SpriteBuildAssignments {
  bool assigns_6b_slot1 = false;
  bool assigns_72_73 = false;
  enum class MushroomSheets { kNone, kLegacyFd, kWorldSplit };
  MushroomSheets mushrooms = MushroomSheets::kNone;
  bool direct_c9_row = false;
  // Rows written by Overworld/custom_gfx.asm into an empty editable table.
  std::array<std::optional<std::array<uint8_t, 4>>, 4> sea_rows{};
  // SpecialOverworld_SkyGateSet swaps OW $87 ss=0x10 -> 0x09 (loads Farore $C8).
  bool sky_gate_swaps_87_to_09 = false;
  std::optional<uint8_t> RawByte(int row, int slot) const;
  // Mushroom_FindSheet takes the first matching table byte. Check the
  // actual window so a Glacia cave or Power Shrine sheet remains independent.
  std::optional<uint8_t> DuplicateMushroomSheet(
      const std::array<uint8_t, 4>& bytes, GfxSheetWindowWorld world) const;
};

bool ProjectDeclaresDirectC9Row(const std::filesystem::path& code_root);
SpriteBuildAssignments ReadSpriteBuildAssignments(
    const std::filesystem::path& code_root);

struct SpriteRuntimeContracts {
  SpriteBuildAssignments assignments;
  std::bitset<256> first_b0_readers;
  int girl_maku_area = 0x5A;
  std::vector<int> sea_zora_cast_ow_areas = {0xA6};
  int eon_owl_area = 0x40;
  uint8_t eon_owl_spriteset = 0x18;
  uint8_t eon_owl_slot = 0;
  uint8_t eon_owl_sheet = 0xB5;
};

// Parsed project sprite requirements catalog (oracle.sprite_requirements.v1) or
// built-in vanilla fallback derived from SpriteOamRegistry.
class SpriteRequirementsCatalog {
 public:
  static absl::StatusOr<SpriteRequirementsCatalog> ParseJson(
      std::string_view json_text, const std::filesystem::path& code_root = {},
      std::string_view source_path = "<memory>");

  static absl::StatusOr<SpriteRequirementsCatalog> LoadFromFile(
      const std::filesystem::path& json_path,
      const std::filesystem::path& code_root = {});

  static SpriteRequirementsCatalog BuiltinVanillaFallback();

  const SpriteRequirementEntry* Find(uint8_t sprite_id) const;
  const SpriteRuntimeContracts& contracts() const { return contracts_; }
  const std::string& source_path() const { return source_path_; }
  bool is_project_catalog() const { return is_project_catalog_; }
  size_t size() const { return entries_.size(); }

 private:
  std::unordered_map<uint8_t, SpriteRequirementEntry> entries_;
  SpriteRuntimeContracts contracts_;
  std::string source_path_;
  bool is_project_catalog_ = false;
};

// Convenience loaders matching the shared zelda3/ handoff contract.
absl::StatusOr<SpriteRequirementsCatalog> LoadSpriteRequirementsFromFile(
    const std::filesystem::path& path,
    const std::filesystem::path& code_root = {});

absl::StatusOr<SpriteRequirementsCatalog> LoadSpriteRequirementsFromJson(
    std::string_view json_text, std::string_view source_path = "<memory>",
    const std::filesystem::path& code_root = {});

// Context describing a single dungeon room or overworld (area, phase) scene.
struct SpriteLocationContext {
  SpriteRequirementScope scope = SpriteRequirementScope::kDungeon;
  int context_id =
      0;  // Dungeon room_id (0x000..0x13F) or OW map_id (0x00..0xBF)
  int parent_id = 0;  // OW parent_id (equals context_id for dungeon/root OW)
  int phase = -1;     // OW game_state (0..2); -1 for dungeon
  uint8_t effective_spr_gfx = 0;
  std::array<uint8_t, 4> raw_sheets = {0, 0, 0, 0};
  std::array<uint8_t, 4> effective_sheets = {0, 0, 0, 0};
  // True only when both load paths and the matching draw routine are present.
  bool spark_slot2_draw = false;
  // Optional known world flag ($7EF3CA) for world-gated Prep checks.
  std::optional<uint8_t> saved_world;
  // Only known for a specific placement. Unknown variants remain conservative.
  std::optional<uint8_t> actor_subtype;
  // The room identity alone does not prove that a compiled guard can draw.
  bool castle_upload = false;
  // Verified $BA dispatch, fixed-page property and all four rotations.
  bool fixed_whirlpool_draw = false;
};

enum class SpriteLoadStatus : uint8_t {
  kSatisfied,       // Required sheet loaded in primary slot or alt_slot
  kExemptPage0,     // Sprite uses Page-0 fixed sheets ($73/$74/$7D/$79/$7A)
  kExemptDynamic,   // Sprite streams/DMAs its own VRAM at runtime
  kExemptOverride,  // Contextual override marks this placement exempt
  kMissingSheet,    // Required sheet not loaded in expected slot (or alt_slot)
  kUnmapped,        // Sprite ID has no rule in the active catalog
};

struct SpriteLoadEvaluation {
  SpriteLoadStatus status = SpriteLoadStatus::kUnmapped;
  uint8_t sprite_id = 0;
  std::string resolved_name;
  std::optional<SpriteSlotRequirement> expected_primary;
  std::optional<SpriteSlotRequirement> expected_alt;
  int matched_slot = -1;             // 0..3 when kSatisfied
  uint8_t actual_primary_sheet = 0;  // effective_sheets[primary.slot] when set
  std::optional<int> oam_tiles_max;
  std::optional<uint8_t> palette_row;
  bool matched_override = false;
  std::optional<uint8_t> world_gate;
  bool world_gate_mismatch = false;
  std::string diagnostic_code;  // "SPR-GFX-001" / "SPR-GFX-002" when !ok()
  std::string note;

  bool ok() const {
    return status != SpriteLoadStatus::kMissingSheet &&
           status != SpriteLoadStatus::kUnmapped;
  }
};

// Dungeon effective SpriteBlockset index: room 0x00C9 with spriteset 0x22 uses
// 0x22 directly; all other rooms use room_spriteset + 0x40.
uint8_t DungeonEffectiveSprGfx(int room_id, uint8_t room_spriteset);

// Converts 4 raw SpriteBlockset slot bytes to Page-1 global sheet IDs:
// raw == 0 -> 0x00 (unassigned), raw != 0 -> 0x73 + raw.
std::array<uint8_t, 4> RawSpritesetToGlobalSheets(
    const std::array<uint8_t, 4>& raw_bytes);

// Reads the 4 raw SpriteBlockset bytes for `effective_spr_gfx` (0..143).
absl::StatusOr<std::array<uint8_t, 4>> ReadSpriteBlocksetRaw(
    const Rom& rom, uint8_t effective_spr_gfx);

// Applies non-destructive Oracle load-time sheet overrides (OW 0x40 EonOwl,
// Dungeon 0x00A8/0x00A9 AntiKirby, Dungeon 0x0131 Zora Temple).
std::array<uint8_t, 4> ApplyLoadTimeSheetOverrides(
    const std::array<uint8_t, 4>& raw_global_sheets,
    SpriteRequirementScope scope, int context_id, uint8_t effective_spr_gfx,
    std::span<const uint8_t> present_sprite_ids = {},
    const SpriteRuntimeContracts* contracts = nullptr);

// Reads the ROM's SpriteBlockset row and applies load-time sheet overrides.
absl::StatusOr<std::array<uint8_t, 4>> ResolveEffectiveSpriteSheets(
    const Rom& rom, SpriteRequirementScope scope, int context_id,
    uint8_t effective_spr_gfx, std::span<const uint8_t> present_sprite_ids = {},
    bool apply_oracle_load_overrides = true,
    const SpriteRuntimeContracts* contracts = nullptr);

absl::StatusOr<SpriteLocationContext> BuildDungeonSpriteLocationContext(
    const Rom& rom, int room_id, uint8_t room_spriteset,
    std::span<const uint8_t> present_sprite_ids = {},
    bool apply_oracle_load_overrides = true,
    const SpriteRuntimeContracts* contracts = nullptr);

absl::StatusOr<SpriteLocationContext> BuildOverworldSpriteLocationContext(
    const Rom& rom, int map_id, int parent_id, int phase, uint8_t spr_gfx,
    std::span<const uint8_t> present_sprite_ids = {},
    bool apply_oracle_load_overrides = true,
    const SpriteRuntimeContracts* contracts = nullptr);

// Evaluates a sprite placement against `catalog` (or vanilla SpriteOamRegistry
// fallback when `catalog == nullptr`).
SpriteLoadEvaluation EvaluateSpriteLocationLoad(
    uint8_t sprite_id, const SpriteLocationContext& ctx,
    const SpriteRequirementsCatalog* catalog = nullptr);

// Returns the active dynamic VRAM descriptor for `entry` in `ctx` (a matching
// override's `dynamic_vram` takes precedence over the top-level field; an
// exempt/unmapped/static override suppresses the top-level field).
const SpriteDynamicVramInfo* ResolveEffectiveDynamicVram(
    const SpriteRequirementEntry* entry, const SpriteLocationContext& ctx,
    const SpriteRequirementsCatalog* catalog);

// True when `info` dynamically writes Page-1 VRAM `slot` (0..3) via
// `vram_slots` or `full_slots`. Read-only `reads_slots` do not count as writes.
bool DynamicVramWritesSlot(const SpriteDynamicVramInfo& info, int slot);

// True when `entry` + `eval` consume `slot` (0..3) as a static Page-1 sheet
// (uses `matched_slot` when satisfied; falls back to primary/alt when sheet is
// missing or unresolved).
bool SpriteUsesStaticSlot(const SpriteRequirementEntry* entry,
                          const SpriteLoadEvaluation& eval, int slot);

struct DynamicVramSlotConflict {
  uint8_t dynamic_sprite_id = 0;
  std::string dynamic_sprite_name;
  uint8_t static_sprite_id = 0;
  std::string static_sprite_name;
  uint8_t slot = 0;
  std::vector<uint8_t> static_allowed_sheets;
  // Empty on conservative reports. These are absolute Page 1 tile numbers.
  std::vector<uint8_t> overlapping_tiles;
  bool full_slot = false;
};

struct SpriteActorRef {
  uint8_t id;
  std::optional<uint8_t> subtype;
  bool operator<(const SpriteActorRef& other) const {
    return id != other.id ? id < other.id : subtype < other.subtype;
  }
};

std::vector<DynamicVramSlotConflict> FindDynamicVramPlacementConflicts(
    std::span<const SpriteActorRef> actors, const SpriteLocationContext& ctx,
    const SpriteRequirementsCatalog* catalog);

// Detects collisions where one actor's `dynamic_vram` writes (`vram_slots` /
// `full_slots`) intersect a distinct peer's static Page-1 slot.
std::vector<DynamicVramSlotConflict> FindDynamicVramSlotConflicts(
    std::span<const uint8_t> sprite_ids, const SpriteLocationContext& ctx,
    const SpriteRequirementsCatalog* catalog);

// Page 1 only. Unmarked tiles have no recorded claim in this selection.
struct SpriteSheetFootprint {
  SpriteLoadEvaluation load;
  std::bitset<256> reads;
  std::bitset<256> writes;
  std::string limitation;
};

SpriteSheetFootprint DescribeSpriteSheetFootprint(
    uint8_t id, const SpriteLocationContext& context,
    const SpriteRequirementsCatalog& catalog);

struct SpriteGroupComparison {
  std::vector<SpriteSheetFootprint> actors;
  std::bitset<256> reads, writes, overlaps;
  bool missing_sheet = false;
  bool incomplete = false;
};

struct SpritePoseReads {
  uint8_t actor;
  std::bitset<256> tiles;
};

SpriteGroupComparison CompareSpriteGroup(
    std::span<const uint8_t> actors, const SpriteLocationContext& context,
    const SpriteRequirementsCatalog& catalog,
    std::span<const SpritePoseReads> poses = {});

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_SPRITE_SPRITE_REQUIREMENTS_H_
