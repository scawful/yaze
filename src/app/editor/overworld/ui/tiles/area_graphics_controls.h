#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_TILES_AREA_GRAPHICS_CONTROLS_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_TILES_AREA_GRAPHICS_CONTROLS_H_

#include <functional>

namespace yaze::editor {

class OverworldEditor;

/// Render area banner, Sheets, Tile8 Grid, and Palettes tabs inside the
/// Overworld Graphics panel.
void DrawAreaGraphicsControls(OverworldEditor* editor,
                              const std::function<void()>& draw_tile8_tab = {});

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_TILES_AREA_GRAPHICS_CONTROLS_H_
