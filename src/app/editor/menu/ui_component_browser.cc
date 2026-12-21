#include "app/editor/menu/ui_component_browser.h"

#include <algorithm>

#include "absl/strings/match.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {
void SizeBrowser() {
  const float em = ImGui::GetFontSize();
  const auto available = ImGui::GetMainViewport()->WorkSize;
  ImGui::SetNextWindowSize(ImVec2(std::min(34 * em, available.x * .9f),
                                  std::min(38 * em, available.y * .85f)),
                           ImGuiCond_Appearing);
}
}  // namespace

void UiComponentBrowser::DrawWindow(bool* open) {
  SizeBrowser();
  if (ImGui::Begin("UI Components##UiAreaAnnotatorComponents", open,
                   ImGuiWindowFlags_NoSavedSettings)) {
    DrawExamples(nullptr);
  }
  ImGui::End();
}

void UiComponentBrowser::DrawPicker(std::string* key) {
  SizeBrowser();
  bool open = true;
  if (ImGui::BeginPopupModal("Components##UiAreaAnnotatorPicker", &open,
                             ImGuiWindowFlags_NoSavedSettings)) {
    const bool nested = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    DrawExamples(key);
    if (!nested && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
      ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

void UiComponentBrowser::DrawExamples(std::string* selection) {
  ImGui::TextWrapped("%s",
                     tr("Try the controls here. Only sample values change."));
  ImGui::SetNextItemWidth(-FLT_MIN);
  if (ImGui::IsWindowAppearing())
    ImGui::SetKeyboardFocusHere();
  const bool filtered = ImGui::InputTextWithHint(
      "##filter", tr("Search keys or names, e.g. InputHex"), &filter_);
  if (!selection && !copied_.empty())
    ImGui::TextWrapped("Copied %s", copied_.c_str());

  if (filtered)
    ImGui::SetNextWindowScroll(ImVec2(0, 0));
  if (ImGui::BeginChild("##examples")) {
    bool found = false;
    auto example = [&](const char* key, const char* name, auto draw) {
      if (!absl::StrContainsIgnoreCase(key, filter_) &&
          !absl::StrContainsIgnoreCase(name, filter_))
        return;
      found = true;
      ImGui::PushID(key);
      ImGui::Separator();
      if (ImGui::SmallButton(selection ? tr("Use") : tr("Copy key"))) {
        if (selection) {
          *selection = key;
          ImGui::CloseCurrentPopup();
        } else {
          ImGui::SetClipboardText(key);
          copied_ = key;
        }
      }
      if (ImGui::GetContentRegionAvail().x >=
          ImGui::CalcTextSize(key).x + ImGui::GetItemRectSize().x +
              ImGui::GetStyle().ItemSpacing.x)
        ImGui::SameLine();
      ImGui::TextWrapped("%s", key);
      ImGui::TextDisabled("%s", name);
      const float width =
          std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 16);
      ImGui::PushItemWidth(width);
      draw(width);
      ImGui::PopItemWidth();
      ImGui::Spacing();
      ImGui::PopID();
    };
    example("yaze.input_hex_byte", "InputHexByte · 2 digits", [&](float w) {
      gui::InputHexByte(
          "##value", &byte_,
          std::max(1.f, w - 2 * ImGui::GetFrameHeightWithSpacing()));
    });
    example("yaze.input_hex_word", "InputHexWord · 4 digits", [&](float w) {
      gui::InputHexWord(
          "##value", &word_,
          std::max(1.f, w - 2 * ImGui::GetFrameHeightWithSpacing()));
    });
    example("yaze.input_hex_byte_plain", "InputHexByte · no step buttons",
            [&](float w) { gui::InputHexByte("##value", &byte_, w, true); });
    example("imgui.input_text", "InputText",
            [&](float) { ImGui::InputText("##value", &text_); });
    example("imgui.input_int", "InputInt",
            [&](float) { ImGui::InputInt("##value", &number_); });
    example("imgui.drag_int", "DragInt",
            [&](float) { ImGui::DragInt("##value", &number_, 1, 0, 255); });
    example("imgui.slider_int", "SliderInt",
            [&](float) { ImGui::SliderInt("##value", &number_, 0, 255); });
    example("imgui.combo", "Combo · dropdown", [&](float) {
      const char* choices[] = {"Floor", "Walls", "Objects"};
      ImGui::Combo("##value", &choice_, choices, IM_ARRAYSIZE(choices));
    });
    example("imgui.radio_button", "RadioButton", [&](float) {
      ImGui::RadioButton("Floor", &choice_, 0);
      ImGui::SameLine();
      ImGui::RadioButton("Walls", &choice_, 1);
    });
    example("imgui.checkbox", "Checkbox",
            [&](float) { ImGui::Checkbox("Show grid", &checked_); });
    example("imgui.input_multiline", "InputTextMultiline", [&](float w) {
      ImGui::InputTextMultiline("##value", &text_,
                                ImVec2(w, 4 * ImGui::GetFontSize()));
    });
    example("yaze.icon_button", "ThemedIconButton", [&](float) {
      if (gui::ThemedIconButton(ICON_MD_VISIBILITY, "Toggle preview",
                                ImVec2(0, 0), checked_))
        checked_ = !checked_;
    });
    example("yaze.primary_button", "PrimaryButton", [&](float) {
      if (gui::PrimaryButton("Apply"))
        ++clicks_;
    });
    example("yaze.themed_button", "ThemedButton", [&](float) {
      if (gui::ThemedButton("Preview"))
        ++clicks_;
    });
    example("imgui.button", "Button", [&](float) {
      if (ImGui::Button("Reset count"))
        clicks_ = 0;
    });
    if (!found)
      ImGui::TextWrapped("%s", tr("No matches. Try hex, button or slider."));
    else if (clicks_)
      ImGui::Text("Sample actions: %d", clicks_);
  }
  ImGui::EndChild();
}
}  // namespace yaze::editor
