#include "app/emu/ui/input_handler.h"

#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/platform/sdl_compat.h"
#include "imgui/imgui.h"

namespace yaze {
namespace emu {
namespace ui {
namespace {

bool InputConfigEquals(const input::InputConfig& a,
                       const input::InputConfig& b) {
  return a.key_a == b.key_a && a.key_b == b.key_b && a.key_x == b.key_x &&
         a.key_y == b.key_y && a.key_l == b.key_l && a.key_r == b.key_r &&
         a.key_up == b.key_up && a.key_down == b.key_down &&
         a.key_left == b.key_left && a.key_right == b.key_right &&
         a.key_start == b.key_start && a.key_select == b.key_select &&
         a.continuous_polling == b.continuous_polling &&
         a.ignore_imgui_text_input == b.ignore_imgui_text_input;
}

}  // namespace

void RenderKeyboardConfig(
    input::InputManager* manager,
    const std::function<void(const input::InputConfig&)>& on_config_changed) {
  if (!manager || !manager->backend())
    return;

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  static const input::InputManager* last_manager = nullptr;
  static input::InputConfig draft_config;
  static bool draft_dirty = false;
  static bool confirm_reset_defaults = false;

  const auto live_config = manager->GetConfig();
  if (last_manager != manager || !draft_dirty) {
    draft_config = live_config;
    last_manager = manager;
    draft_dirty = false;
  }

  ImGui::TextColored(gui::ConvertColorToImVec4(theme.accent),
                     ICON_MD_KEYBOARD " Keyboard Configuration");
  if (draft_dirty) {
    ImGui::SameLine();
    ImGui::TextColored(gui::ConvertColorToImVec4(theme.warning),
                       ICON_MD_EDIT " Unsaved changes");
  }
  ImGui::Separator();

  ImGui::Text("Backend: %s", manager->backend()->GetBackendName().c_str());
  ImGui::Separator();

  ImGui::TextWrapped(
      "Configure keyboard bindings for SNES controller emulation. "
      "Click a button and press a key to rebind (Esc cancels).");
  ImGui::Spacing();

  auto RenderKeyBind = [&](const char* label, int* key) {
    ImGui::Text("%s:", label);
    ImGui::SameLine(150);

    // Show current key
    const char* key_name = SDL_GetKeyName(*key);
    gui::IdScope key_id(label);
    if (ImGui::Button(key_name && key_name[0] != '\0' ? key_name : "(Unbound)",
                      ImVec2(120, 0))) {
      ImGui::OpenPopup("Rebind");
    }

    if (ImGui::BeginPopup("Rebind")) {
      ImGui::Text("Press any key (Esc to cancel)...");
      ImGui::Separator();

      // Poll for key press (cross-version compatible)
      SDL_Event event;
      if (SDL_PollEvent(&event) && event.type == platform::kEventKeyDown) {
        SDL_Keycode keycode = platform::GetKeyFromEvent(event);
        if (keycode == SDLK_ESCAPE) {
          ImGui::CloseCurrentPopup();
        } else if (keycode != SDLK_UNKNOWN) {
          *key = keycode;
          draft_dirty = !InputConfigEquals(draft_config, live_config);
          ImGui::CloseCurrentPopup();
        }
      }

      if (ImGui::Button("Cancel", ImVec2(-1, 0))) {
        ImGui::CloseCurrentPopup();
      }

      ImGui::EndPopup();
    }
  };

  // Face Buttons
  if (ImGui::CollapsingHeader("Face Buttons", ImGuiTreeNodeFlags_DefaultOpen)) {
    RenderKeyBind("A Button", &draft_config.key_a);
    RenderKeyBind("B Button", &draft_config.key_b);
    RenderKeyBind("X Button", &draft_config.key_x);
    RenderKeyBind("Y Button", &draft_config.key_y);
  }

  // D-Pad
  if (ImGui::CollapsingHeader("D-Pad", ImGuiTreeNodeFlags_DefaultOpen)) {
    RenderKeyBind("Up", &draft_config.key_up);
    RenderKeyBind("Down", &draft_config.key_down);
    RenderKeyBind("Left", &draft_config.key_left);
    RenderKeyBind("Right", &draft_config.key_right);
  }

  // Shoulder Buttons
  if (ImGui::CollapsingHeader("Shoulder Buttons")) {
    RenderKeyBind("L Button", &draft_config.key_l);
    RenderKeyBind("R Button", &draft_config.key_r);
  }

  // Start/Select
  if (ImGui::CollapsingHeader("Start/Select")) {
    RenderKeyBind("Start", &draft_config.key_start);
    RenderKeyBind("Select", &draft_config.key_select);
  }

  ImGui::Spacing();
  ImGui::Separator();

  // Input mode
  if (ImGui::Checkbox("Continuous Polling", &draft_config.continuous_polling)) {
    draft_dirty = !InputConfigEquals(draft_config, live_config);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Recommended: ON for games (detects held buttons)\nOFF for event-based "
        "input");
  }

  // Input capture behavior
  if (ImGui::Checkbox("Allow input while typing in UI",
                      &draft_config.ignore_imgui_text_input)) {
    draft_dirty = !InputConfigEquals(draft_config, live_config);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "When enabled, game input is not blocked by ImGui text fields.\n"
        "Useful if emulator input is blocked while typing in other panels.");
  }

  ImGui::Spacing();

  // Apply button (disabled when no unsaved edits exist)
  {
    gui::DisabledScope disable_apply(!draft_dirty);
    if (ImGui::Button(ICON_MD_CHECK " Apply Changes", ImVec2(-1, 30))) {
      manager->SetConfig(draft_config);
      draft_config = manager->GetConfig();
      draft_dirty = false;
      confirm_reset_defaults = false;
      if (on_config_changed) {
        on_config_changed(draft_config);
      }
    }
  }
  if (!draft_dirty &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("No unsaved keyboard configuration changes");
  }

  ImGui::Spacing();

  // Defaults (2-step confirmation to avoid losing custom bindings)
  if (!confirm_reset_defaults) {
    if (ImGui::Button(ICON_MD_RESTART_ALT " Reset to Defaults",
                      ImVec2(-1, 30))) {
      confirm_reset_defaults = true;
    }
  } else {
    if (gui::ColoredButton(ICON_MD_WARNING " Confirm Reset to Defaults",
                           gui::ButtonType::Warning, ImVec2(-1, 30))) {
      draft_config = input::InputConfig();
      input::ApplyDefaultKeyBindings(draft_config);
      manager->SetConfig(draft_config);
      draft_config = manager->GetConfig();
      draft_dirty = false;
      confirm_reset_defaults = false;
      if (on_config_changed) {
        on_config_changed(draft_config);
      }
    }
    if (ImGui::Button("Cancel Reset", ImVec2(-1, 26))) {
      confirm_reset_defaults = false;
    }
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::TextColored(gui::ConvertColorToImVec4(theme.text_disabled),
                     "Default Bindings:");
  ImGui::BulletText("A/B/X/Y: X/Z/S/A");
  ImGui::BulletText("L/R: D/C");
  ImGui::BulletText("D-Pad: Arrow Keys");
  ImGui::BulletText("Start/Select: Enter/RShift");
}

}  // namespace ui
}  // namespace emu
}  // namespace yaze
