#ifndef YAZE_APP_EDITOR_PALETTE_UTILITY_H
#define YAZE_APP_EDITOR_PALETTE_UTILITY_H

#include <string>
#include <string_view>

#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/core/color.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"

namespace yaze {
namespace core {
class PaletteCatalog;
}
namespace editor {

class PaletteEditor;  // Forward declaration

/**
 * @brief Utility functions for palette operations across editors
 */
namespace palette_utility {

/**
 * @brief Draw a compact horizontal strip of SNES palette swatches.
 * @param palette Source palette
 * @param max_swatches Maximum number of swatches to draw
 * @param swatch_size Size of each square swatch
 * @param start_index Starting color index within `palette`
 */
void DrawCompactSwatchStrip(const gfx::SnesPalette& palette,
                            int max_swatches = 8,
                            const ImVec2& swatch_size = ImVec2(10, 10),
                            int start_index = 0);

/**
 * @brief Truncate display text with "..." so it fits within `max_width` px.
 * Pass plain display text (without ImGui "##id" suffixes).
 */
std::string EllipsizeTextToWidth(std::string_view text, float max_width);

/**
 * @brief Draw a palette selector button that opens palette editor
 * @param label Button label
 * @param group_name The palette group name
 * @param palette_index The palette index within the group
 * @param editor Pointer to palette editor (can be null)
 * @param catalog Optional palette catalog for label resolution
 * @return true if button was clicked
 */
bool DrawPaletteJumpButton(const char* label, const std::string& group_name,
                           int palette_index, PaletteEditor* editor,
                           const core::PaletteCatalog* catalog = nullptr);

/**
 * @brief Draw inline color edit with jump to palette
 * @param label Label for the color widget
 * @param color Color to edit
 * @param group_name Palette group this color belongs to
 * @param palette_index Palette index within group
 * @param color_index Color index within palette
 * @param editor Pointer to palette editor (can be null)
 * @return true if color was changed
 */
bool DrawInlineColorEdit(const char* label, gfx::SnesColor* color,
                         const std::string& group_name, int palette_index,
                         int color_index, PaletteEditor* editor);

/**
 * @brief Draw a compact palette ID selector with preview
 * @param label Label for the widget
 * @param palette_id Current palette ID (in/out)
 * @param group_name The palette group name
 * @param editor Pointer to palette editor (can be null)
 * @param catalog Optional palette catalog for label resolution
 * @return true if palette ID changed
 */
bool DrawPaletteIdSelector(const char* label, int* palette_id,
                           const std::string& group_name, PaletteEditor* editor,
                           const core::PaletteCatalog* catalog = nullptr);

/**
 * @brief Draw color info tooltip on hover
 * @param color The color to show info for
 */
void DrawColorInfoTooltip(const gfx::SnesColor& color);

/**
 * @brief Draw a small palette preview (8 colors in a row)
 * @param group_name Palette group name
 * @param palette_index Palette index
 * @param game_data GameData instance to read palette from
 * @param catalog Optional palette catalog for tooltip label
 */
void DrawPalettePreview(const std::string& group_name, int palette_index,
                        zelda3::GameData* game_data,
                        const core::PaletteCatalog* catalog = nullptr);

}  // namespace palette_utility

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_PALETTE_UTILITY_H
