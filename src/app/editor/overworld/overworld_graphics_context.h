#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_GRAPHICS_CONTEXT_H_
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_GRAPHICS_CONTEXT_H_

#include "app/editor/graphics/graphics_edit_context.h"
#include "app/gfx/types/snes_tile.h"
namespace yaze::zelda3 {
class OverworldMap;
}
namespace yaze::editor {
// Uses the selected map's loaded sheet slots and exact raw-index palette.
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
}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_GRAPHICS_CONTEXT_H_
