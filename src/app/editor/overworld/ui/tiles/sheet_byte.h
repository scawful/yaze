#pragma once

#include <algorithm>
#include <cstdint>

#include "app/editor/overworld/ui/shared/overworld_live_layout.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze::editor {

// Only this inspector opts into plain hover-wheel edits. Claim the wheel
// while hovering so ImGui routes the next event away from the parent.
inline bool SheetByte(const char* label, uint8_t* value, uint8_t limit,
                      float width) {
  ImGui::SetNextItemWidth(width);
  const uint8_t zero = 0;
  bool changed =
      CurrentOverworldLayout().graphics.drag_hex
          ? ImGui::DragScalar(label, ImGuiDataType_U8, value, 0.25f, &zero,
                              &limit, "%02X", ImGuiSliderFlags_AlwaysClamp)
          : ImGui::InputScalar(label, ImGuiDataType_U8, value, nullptr, nullptr,
                               "%02X", ImGuiInputTextFlags_CharsHexadecimal);
  if (changed)
    *value = std::min(*value, limit);
  if (ImGui::IsItemHovered() &&
      ImGui::GetIO().MousePos.x < ImGui::GetItemRectMin().x + width &&
      ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY)) {
    const float wheel = ImGui::GetIO().MouseWheel;
    if (wheel != 0) {
      const int next =
          std::clamp(int(*value) + (wheel > 0 ? 1 : -1), 0, int(limit));
      if (next != *value) {
        *value = static_cast<uint8_t>(next);
        if (ImGui::IsItemActive())
          ImGui::ClearActiveID();
        changed = true;
      }
    }
  }
  return changed;
}

}  // namespace yaze::editor
