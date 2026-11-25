#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_GRAPHICS_CONTEXT_H_
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_GRAPHICS_CONTEXT_H_

#include <optional>
#include <string>

#include "app/editor/graphics/graphics_edit_context.h"
#include "app/gfx/types/snes_tile.h"
namespace yaze::zelda3 {
class OverworldMap;
}
namespace yaze::editor {
// Resolved palette group, palette index, and optional color index for an
// overworld map area or specific Tile16 quadrant.
struct OverworldPaletteTarget {
  std::string group_name;  // "ow_main", "ow_aux", or "ow_animated"
  int palette_index = 0;
  int color_index = -1;   // -1 when opening the area's whole palette
  std::string window_id;  // "palette." + group_name
};

// Uses the selected map's loaded sheet slots and exact raw-index palette.
// Resolves 4bpp project preview overrides directly when present in
// map.graphics_preview(), and otherwise resolves the underlying 3bpp sheet.
absl::StatusOr<GraphicsEditTarget> ResolveOverworldQuadrantTarget(
    const zelda3::OverworldMap& map, const gfx::Tile16& tile16, int tile16_id,
    int quadrant, const zelda3::GameData* owner);
// Opens the requested quadrant first and includes every other editable
// quadrant, retaining separate palette/flip context for each use.
absl::StatusOr<GraphicsEditContext> MakeOverworldGraphicsEditContext(
    const zelda3::OverworldMap& map, const gfx::Tile16& tile16, int tile16_id,
    int quadrant, const zelda3::GameData* owner);
// Resolves one Tile8 on the selected map using the chosen palette row (0-7).
absl::StatusOr<GraphicsEditTarget> ResolveOverworldTile8Target(
    const zelda3::OverworldMap& map, int tile8_id, int palette_row,
    const zelda3::GameData* owner);
// Opens a single Tile8's backing sheet in the selected map's live palette.
absl::StatusOr<GraphicsEditContext> MakeOverworldTile8GraphicsEditContext(
    const zelda3::OverworldMap& map, int tile8_id, int palette_row,
    const zelda3::GameData* owner);
// Resolves the writable palette group, palette index, and optional color index
// for an overworld map area (falling back to ow_main / render_main_palette).
absl::StatusOr<OverworldPaletteTarget> ResolveOverworldPaletteTarget(
    const zelda3::OverworldMap& map, std::optional<gfx::Tile16> tile16,
    int quadrant, const zelda3::GameData* owner);
}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_GRAPHICS_CONTEXT_H_
