#ifndef YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_USAGE_PALETTE_H_
#define YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_USAGE_PALETTE_H_

#include <cstdint>
#include <optional>

#include "absl/status/status.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "core/palette_catalog.h"
#include "core/sheet_associations.h"
#include "zelda3/gfx_sheet_inventory.h"

namespace yaze::editor {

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

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_USAGE_PALETTE_H_
