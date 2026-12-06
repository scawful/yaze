#ifndef YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_USAGE_PALETTE_H_
#define YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_USAGE_PALETTE_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/gfx/types/sheet_role.h"
#include "core/palette_catalog.h"
#include "core/sheet_associations.h"
#include "zelda3/gfx_sheet_inventory.h"

namespace yaze::editor {

enum class SheetSemanticCategory {
  kDungeonWallFloor = 0,
  kOverworldTerrain,
  kSprite,
  kHudFontMenu,
  kAnimated,
  kCustomOracle,
};

struct SheetClassification {
  SheetSemanticCategory category = SheetSemanticCategory::kDungeonWallFloor;
  gfx::SheetRole role = gfx::SheetRole::kUnclassified;
  std::string label;
  std::string short_badge;
  std::string bpp_label;
  std::string provenance;
  bool is_source_backed = false;
  bool is_expanded_oracle = false;
  bool is_shared_with_other_domain = false;
  std::string secondary_note;
};

struct CuratedPaletteGroup {
  std::string group_name;
  std::string display_name;
  bool recommended_for_role = false;
};

const char* SheetSemanticCategoryLabel(SheetSemanticCategory category);
const char* SheetSemanticCategoryBadge(SheetSemanticCategory category);

// Classifies any graphics sheet (0x00..0xFE) using SheetRole, storage format,
// project source/associations metadata, and ROM usage inventory.
SheetClassification ClassifyGraphicsSheet(
    uint16_t sheet_id, const zelda3::GameData* game_data,
    const std::optional<zelda3::GfxSheetInventory>& inventory,
    const core::SheetAssociations* sheet_associations = nullptr);

// Returns palette groups ordered with role-relevant groups first, followed by
// the remaining non-empty palette groups in `game_data`.
std::vector<CuratedPaletteGroup> BuildCuratedPaletteGroups(
    const SheetClassification& classification,
    const zelda3::GameData* game_data);

// Resolves a human-readable name for `(group_name, palette_index)` from
// `PaletteCatalog` (if available) with ALTTP/Oracle built-in fallback names.
std::string DescribePaletteEntry(
    const std::string& group_name, int palette_index,
    const core::PaletteCatalog* palette_catalog = nullptr,
    const zelda3::GameData* game_data = nullptr);

// Resolves a human-readable subpalette/row label for `(group_name,
// palette_index, row_index)` from `PaletteCatalog` with built-in fallbacks.
std::string DescribeSubpaletteRow(
    const std::string& group_name, int palette_index, int row_index,
    const core::PaletteCatalog* palette_catalog = nullptr);

// Resolves a freestanding display palette for a sheet from SheetAssociations,
// PaletteCatalog, Used-by inventory, and SheetRole fallback. Preview-only:
// never writes ROM palette data. Returns null when no role/usage default is
// available (caller keeps Loaded colors).
std::optional<GraphicsPaletteSelection> ResolveUsageDefaultPalette(
    uint16_t sheet_id, zelda3::GameData* game_data,
    const std::optional<zelda3::GfxSheetInventory>& inventory,
    const core::SheetAssociations* sheet_associations = nullptr,
    const core::PaletteCatalog* palette_catalog = nullptr);

// Applies ResolveUsageDefaultPalette when there is no source context and the
// sheet has no explicit per-sheet preview choice yet. Source-bound editing and
// manual browser-wide choices win.
absl::Status ApplyUsageDefaultPaletteIfNeeded(
    GraphicsEditorState& state, uint16_t sheet_id,
    const std::optional<zelda3::GfxSheetInventory>& inventory,
    const core::SheetAssociations* sheet_associations = nullptr,
    const core::PaletteCatalog* palette_catalog = nullptr);

// Seeds representative role/usage default palettes across all active sheets
// when neither source_context nor browser_palette is active. Preserves any
// explicit per-sheet preview choice already set. Returns count seeded.
int SeedBrowserDefaultPalettes(
    GraphicsEditorState& state,
    const std::optional<zelda3::GfxSheetInventory>& inventory,
    const core::SheetAssociations* sheet_associations = nullptr,
    const core::PaletteCatalog* palette_catalog = nullptr);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_USAGE_PALETTE_H_
