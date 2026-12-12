#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_STRUCTURE_AUDITS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_STRUCTURE_AUDITS_H_

#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"

namespace yaze::zelda3 {
class Overworld;
}  // namespace yaze::zelda3

namespace yaze::cli::handlers {

// One overworld screen. `cells` is row-major, y * kOwMapSide + x.
inline constexpr int kOwMapSide = 32;
inline constexpr int kOwMapCells = kOwMapSide * kOwMapSide;

// Sky cliff rim grammar (A15).
inline constexpr uint16_t kSkyRimWest = 0x8F8;
inline constexpr uint16_t kSkyRimEast = 0x8F9;
inline constexpr uint16_t kSkyFlatFillA = 0x931;
inline constexpr uint16_t kSkyFlatFillB = 0xA0B;
inline constexpr uint16_t kSkyCap = 0xA07;
inline constexpr uint16_t kVanillaTile16Limit = 0x400;

// Waterfall anatomy (A16).
inline constexpr uint16_t kOpenWaterA = 0x2C3;
inline constexpr uint16_t kOpenWaterB = 0x2BC;
inline constexpr uint16_t kFallBodyA = 0x2C5;
inline constexpr uint16_t kFallBodyB = 0x2CD;
inline constexpr uint16_t kFallCrest = 0x313;
inline constexpr uint16_t kFallSplashA = 0x31D;
inline constexpr uint16_t kFallSplashB = 0x2D1;
inline constexpr uint16_t kDryCliffA = 0x116;
inline constexpr uint16_t kDryCliffB = 0x117;
inline constexpr uint16_t kDryCliffC = 0x345;

// Water-edge silhouette (A17). 0x2F6 is the south horizontal wave.
inline constexpr uint16_t kSouthWave = 0x2F6;
inline constexpr uint16_t kWaveNorth = 0x2BC;
inline constexpr uint16_t kWaveSouth = 0x2C3;
inline constexpr uint16_t kWaterSpeckleA = 0xB04;
inline constexpr uint16_t kWaterSpeckleB = 0xB12;

inline int OverworldWorld(int map_id) {
  if (map_id >= 0x80)
    return 2;
  if (map_id >= 0x40)
    return 1;
  return 0;
}

inline uint32_t PageTileKey(int map_id, uint16_t tile_id) {
  return (static_cast<uint32_t>(map_id) << 16) | tile_id;
}

struct MapGrid {
  int map_id = 0;
  std::array<uint8_t, 8> static_graphics{};
  uint8_t area_palette = 0;
  std::vector<uint16_t> cells;
};

// Tile8 slots a Tile16 references. `index_bits[slot]` marks local indexes.
struct SlotUse {
  uint8_t mask = 0;
  std::array<uint64_t, 8> index_bits{};
  std::array<uint8_t, 8> palette{};
};

// Base definitions plus per-map page_tile16 overrides. The override wins.
struct SheetLeakCatalog {
  std::vector<SlotUse> base;
  struct Override {
    int map_id = 0;
    uint16_t tile_id = 0;
    SlotUse use;
  };
  std::vector<Override> page_overrides;
};

struct GrammarFinding {
  std::string kind;
  int map_id = 0;
  int x = 0;
  int y = 0;
  int x1 = -1;
  int y1 = -1;
  uint16_t tile = 0;
  int neighbor_map = -1;
  uint16_t neighbor_tile = 0;
  std::string edge;
  std::string detail;
  int slot = -1;
  int home_sheet = -1;
  int here_sheet = -1;
  int home_palette = -1;
  int here_palette = -1;
};

struct GrammarReport {
  int maps_scanned = 0;
  std::vector<GrammarFinding> findings;
};

struct GrammarOptions {
  // -1 scans every world. 0 light, 1 dark, 2 special.
  int world = -1;
  std::optional<int> only_map;
};

// Flat fill 0x931/0xA0B with north 0xA07 and south 0x8F8/0x8F9, and a
// vanilla tile (<0x400) with no page_tile16 row sitting directly north of
// a vertical rim.
GrammarReport AuditSkyCliffRim(const std::vector<MapGrid>& maps,
                               const std::set<uint32_t>& page_tiles,
                               const GrammarOptions& options = {});

// Crestless tops, columns that end on dry ground, and splash under dry cliffs.
GrammarReport AuditWaterfallAnatomy(const std::vector<MapGrid>& maps,
                                    const GrammarOptions& options = {});

// Misused 0x2F6 waves, one-cell speckles, and water-edge seams.
GrammarReport AuditWaterEdgeSilhouette(const std::vector<MapGrid>& maps,
                                       const GrammarOptions& options = {});

// Same Tile16 drawn where the referenced static sheet or area palette
// disagrees with the context that uses it most.
GrammarReport AuditSheetContextLeaks(const std::vector<MapGrid>& maps,
                                     const SheetLeakCatalog& catalog,
                                     const GrammarOptions& options = {});

// Semantic collision class derived from one OverworldTileTypes byte.
enum class TileTerrainClass {
  kWalkable,
  kShallowWater,
  kDeepWater,
  kLedge,
  kPit,
  kInteractive,
  kSolid,
};

TileTerrainClass ClassifyOverworldTileType(uint8_t tile_type);
const char* TileTerrainClassName(TileTerrainClass terrain_class);

// Returns a short diagnostic description when a Tile16 combines suspiciously
// mismatched quadrant Tile8 collision classes (for example 3 solid quadrants
// plus 1 stray walkable Tile8 without a doorway threshold, or deep water +
// solid + walkable in one tile). Returns std::nullopt for normal tiles.
std::optional<std::string> DescribeTile16TypeAnomaly(
    const std::array<TileTerrainClass, 4>& classes,
    const std::array<uint8_t, 4>& types,
    const std::array<uint16_t, 4>* tile8_ids = nullptr);

// Per-Tile16 quadrant types and character IDs (TL, TR, BL, BR).
struct Tile16CollisionBank {
  std::vector<std::array<uint8_t, 4>> base_quadrants;
  std::vector<std::array<uint16_t, 4>> base_tile8_ids;
};

// Unbanked worlds share the base definitions. A physical page override wins
// over either bank, then the page's collision table resolves the character IDs.
struct Tile16CollisionCatalog : Tile16CollisionBank {
  std::unordered_map<int, Tile16CollisionBank> world_banks;
  struct Override {
    int map_id = 0;
    uint16_t tile_id = 0;
    std::array<uint8_t, 4> quadrants{};
    std::array<uint16_t, 4> tile8_ids{};
    bool has_tile8_ids = false;
  };
  std::vector<Override> page_overrides;
  std::unordered_map<int, std::array<uint8_t, 0x200>> map_tile_types;
};

struct SpritePlacementInput {
  int parent_map = 0;
  int area_width = kOwMapSide;
  int area_height = kOwMapSide;
  int phase = 1;
  int list_index = 0;
  int area_x = 0;
  int area_y = 0;
  uint8_t sprite_id = 0;
};

struct PlacementAuditOptions {
  // -1 scans every world. 0 light, 1 dark, 2 special.
  int world = -1;
  std::optional<int> only_map;
  std::optional<int> phase;
  std::optional<uint8_t> sprite_id;
  bool include_ok = false;
};

struct QuadrantTile8Mismatch {
  int quadrant = 0;
  std::string corner;
  uint16_t tile8_id = 0;
  bool has_tile8_id = false;
  uint8_t tile_type = 0;
  TileTerrainClass terrain_class = TileTerrainClass::kSolid;
};

struct PlacementFinding {
  std::string severity;  // "error", "warning", or "ok"
  std::string kind;
  int parent_map = 0;
  int map_id = 0;
  int phase = 0;
  int list_index = 0;
  int x = 0;
  int y = 0;
  int local_x = 0;
  int local_y = 0;
  uint8_t sprite_id = 0;
  std::string habitat;
  uint16_t tile16 = 0;
  bool has_tile16 = false;
  std::array<uint16_t, 4> quadrant_tile8_ids{};
  bool has_quadrant_tile8_ids = false;
  std::array<uint8_t, 4> quadrant_types{};
  std::array<TileTerrainClass, 4> quadrant_classes{};
  std::vector<QuadrantTile8Mismatch> mismatched_quadrants;
  std::string tile_type_anomaly;
  int walkable_neighbors = 0;
  std::string detail;
};

struct PlacementAuditReport {
  int maps_scanned = 0;
  int placements_scanned = 0;
  int ok_count = 0;
  int error_count = 0;
  int warning_count = 0;
  std::vector<PlacementFinding> findings;
};

// Audits overworld sprite placements against underlying Tile16 4-quadrant
// collision types across game-state phases 0/1/2.
PlacementAuditReport AuditSpritePlacements(
    const std::vector<MapGrid>& maps, const Tile16CollisionCatalog& catalog,
    const std::vector<SpritePlacementInput>& sprites,
    const PlacementAuditOptions& options = {});

// Convenience helper running AuditSpritePlacements directly against an
// already-loaded Overworld model (reused by overworld-placement-audit and
// overworld-set-tiles --check-placements).
absl::StatusOr<PlacementAuditReport> RunOverworldPlacementAudit(
    zelda3::Overworld& overworld, const PlacementAuditOptions& options = {});

class OverworldSkyCliffRimCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-sky-cliff-rim-grammar";
  }
  std::string GetOutputTitle() const override {
    return "Overworld Sky Cliff Rim";
  }
  std::string GetUsage() const override {
    return "overworld-sky-cliff-rim-grammar [--map <hex>] "
           "[--world <light|dark|special|all>] [--format <json|text>]";
  }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldWaterfallAnatomyCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-waterfall-anatomy"; }
  std::string GetOutputTitle() const override {
    return "Overworld Waterfall Anatomy";
  }
  std::string GetUsage() const override {
    return "overworld-waterfall-anatomy [--map <hex>] "
           "[--world <light|dark|special|all>] [--format <json|text>]";
  }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldWaterEdgeSilhouetteCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-water-edge-silhouette";
  }
  std::string GetOutputTitle() const override {
    return "Overworld Water Edge Silhouette";
  }
  std::string GetUsage() const override {
    return "overworld-water-edge-silhouette [--map <hex>] "
           "[--world <light|dark|special|all>] [--format <json|text>]";
  }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldSheetContextLeakCommandHandler
    : public resources::CommandHandler {
 public:
  std::string GetName() const override {
    return "overworld-sheet-context-tile-leak";
  }
  std::string GetOutputTitle() const override {
    return "Overworld Sheet Context Tile Leak";
  }
  std::string GetUsage() const override {
    return "overworld-sheet-context-tile-leak [--map <hex>] "
           "[--world <light|dark|special|all>] [--format <json|text>]";
  }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

class OverworldPlacementAuditCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-placement-audit"; }
  std::string GetOutputTitle() const override {
    return "Overworld Sprite Placement Audit";
  }
  std::string GetUsage() const override {
    return "overworld-placement-audit [--map <hex>] "
           "[--world <light|dark|special|all>] [--phase <0|1|2>] "
           "[--sprite <hex>] [--include-ok] [--format <json|text>]";
  }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_STRUCTURE_AUDITS_H_
