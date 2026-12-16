#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_CATALOG_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_CATALOG_COMMANDS_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/handlers/game/overworld_structure_audits.h"
#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

struct Tile16CatalogQuadrant {
  int quadrant = 0;
  std::string corner;
  uint16_t tile8_id = 0;
  int slot = 0;
  int sheet_id = -1;
  std::string source_kind;
  int palette = 0;
  bool flip_x = false;
  bool flip_y = false;
  bool priority = false;
  uint8_t tile_type = 0;
  TileTerrainClass terrain_class = TileTerrainClass::kSolid;
  bool graphics_valid = false;
};

struct Tile16CatalogEntry {
  uint16_t tile_id = 0;
  bool page_override = false;
  bool display_override = false;
  int usage_map = 0;
  int usage_area = 0;
  int usage_world = 0;
  int usage_global = 0;
  std::string primary_terrain;
  bool uniform_terrain = true;
  std::vector<std::string> terrain_tags;
  std::vector<int> slots;
  std::vector<int> palettes;
  bool graphics_safe = false;
  bool palette_safe = false;
  bool tile_type_anomaly = false;
  std::string anomaly_detail;
  bool hazard_portal_64 = false;
  bool hazard_minish_65 = false;
  std::array<Tile16CatalogQuadrant, 4> quadrants{};
  // Raw 16x16 RGBA pixels rendered with the target map's resolved tileset,
  // palette, and optional graphics-preview transfers.
  std::vector<uint8_t> rgba_16x16;
  // Populated when a contact-sheet PNG is rendered.
  int cell_col = -1;
  int cell_row = -1;
  int cell_x = -1;
  int cell_y = -1;
};

struct Tile16ContactSheetOptions {
  int scale = 2;
  int columns = 16;
  bool collision_bar = false;
  std::string title;
};

struct Tile16ContactSheetResult {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> png_bytes;
};

// Renders a clean labeled contact-sheet PNG for the given Tile16 entries.
// Labels and optional collision indicators live strictly inside the dark cell
// header above each tile; zero debug overlays are drawn over tile art pixels.
absl::StatusOr<Tile16ContactSheetResult> RenderTile16ContactSheet(
    std::vector<Tile16CatalogEntry>* entries,
    const Tile16ContactSheetOptions& options);

// Classifies the combined terrain summary across 4 quadrants.
std::string ComputePrimaryTerrain(
    const std::array<TileTerrainClass, 4>& classes, bool* uniform_out,
    std::vector<std::string>* tags_out);

class OverworldTile16CatalogCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-tile16-catalog"; }
  bool AcceptsCompiledBuildReceipt() const override { return true; }
  std::string GetOutputTitle() const override {
    return "Overworld Tile16 Visual Catalog";
  }
  std::string GetDescription() const {
    return "Export a visual labeled Tile16 contact-sheet PNG and semantic "
           "collision/palette/usage JSON catalog for a target overworld map "
           "(honoring --graphics-preview and page_tile16 overrides)";
  }
  std::string GetUsage() const override {
    return "overworld-tile16-catalog --map=<hex> "
           "[--project-context=<project.yaze> "
           "[--compiled-build-receipt=<build.json>]] "
           "[--scope=area|map|world|all|unused] [--tiles=<hex,...>] "
           "[--terrain=walkable|solid|deep_water|shallow_water|ledge|pit|"
           "interactive|mixed] [--palette-safe=any|on|off] "
           "[--anomalies-only] [--min-usage=<int>] [--sort=usage|id] "
           "[--limit=<int>] [--source-root=<dir>] "
           "[--graphics-preview=on|off|<manifest.json>] "
           "[--out-png=<sheet.png>] [--out-json=<catalog.json>] "
           "[--scale=1..4] [--columns=<int>] [--collision-bar=on|off] "
           "[--format=json|text]";
  }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;

 private:
  std::string GetDefaultFormat() const override { return "json"; }
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_TILE16_CATALOG_COMMANDS_H_
