#pragma once
#include <string>
#include <vector>
#include "absl/status/statusor.h"
#include "app/editor/graphics/catalog_tile_transfer.h"
#include "app/editor/overworld/project_graphics_import.h"
namespace yaze::editor {
struct CatalogDropPlan {
  ProjectGraphicsImportPlan result;
  // Reconstructed destination RGBA including underlying cells, row-major.
  std::vector<uint8_t> rgba;
  int reused_cells = 0;
  int reused_characters = 0;
  int new_characters = 0;
  int new_definitions = 0;
  bool can_place = false;
  std::string reason;
};
absl::StatusOr<CatalogDropPlan> PlanCatalogDrop(
    const CatalogAssetPreview& art, const ProjectGraphicsImportContext& context,
    int anchor_x, int anchor_y);
}  // namespace yaze::editor
