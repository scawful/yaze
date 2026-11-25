#include "app/gui/widgets/overlay_scrim.h"

#include <algorithm>

#include "app/gui/core/style_guard.h"

namespace yaze::gui {

bool DrawOverlayScrim(const char* window_id, const ImVec2& pos,
                      const ImVec2& size, const OverlayScrimOptions& options) {
  if (size.x <= 0.0f || size.y <= 0.0f || !window_id) {
    return false;
  }

  constexpr ImGuiWindowFlags kScrimFlags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
      ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse |
      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
      ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBringToFrontOnFocus;

  if (options.viewport_id != 0) {
    ImGui::SetNextWindowViewport(options.viewport_id);
  }
  ImGui::SetNextWindowPos(pos);
  ImGui::SetNextWindowSize(size);

  StyleVarGuard scrim_vars({
      {ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f)},
      {ImGuiStyleVar_WindowBorderSize, 0.0f},
      {ImGuiStyleVar_WindowRounding, 0.0f},
  });

  ImVec4 scrim_color = ImGui::GetStyleColorVec4(ImGuiCol_ModalWindowDimBg);
  scrim_color.w =
      std::max(scrim_color.w, options.min_alpha) * options.alpha_multiplier;
  StyleColorGuard scrim_bg(ImGuiCol_WindowBg, scrim_color);

  bool dismissed = false;
  if (ImGui::Begin(window_id, nullptr, kScrimFlags)) {
    // InvisibleButton captures clicks behind floating overlay drawers.
    const float button_w = std::max(1.0f, size.x);
    const float button_h = std::max(1.0f, size.y);
    if (ImGui::InvisibleButton("##OverlayScrimDismiss",
                               ImVec2(button_w, button_h))) {
      dismissed = true;
    }
  }
  ImGui::End();

  if (options.dismiss_on_escape && !ImGui::GetIO().WantTextInput &&
      !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    dismissed = true;
  }

  return dismissed;
}

}  // namespace yaze::gui
