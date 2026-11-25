#ifndef YAZE_APP_GUI_WIDGETS_OVERLAY_SCRIM_H_
#define YAZE_APP_GUI_WIDGETS_OVERLAY_SCRIM_H_

#include "imgui/imgui.h"

namespace yaze::gui {

struct OverlayScrimOptions {
  float alpha_multiplier = 1.0f;
  float min_alpha = 0.42f;
  bool dismiss_on_escape = true;
  ImGuiID viewport_id = 0;
};

// Draws a translucent dimming backdrop covering [pos, pos + size] and returns
// true when dismissed by clicking the backdrop or pressing Escape (when no
// text input or popup owns focus).
bool DrawOverlayScrim(const char* window_id, const ImVec2& pos,
                      const ImVec2& size,
                      const OverlayScrimOptions& options = {});

}  // namespace yaze::gui

#endif  // YAZE_APP_GUI_WIDGETS_OVERLAY_SCRIM_H_
