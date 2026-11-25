#ifndef YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_ASSOCIATION_LINKS_H_
#define YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_ASSOCIATION_LINKS_H_

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/events/core_events.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/style_guard.h"
#include "core/sheet_associations.h"
#include "imgui/imgui.h"

namespace yaze::editor {

enum class AssociationLinkKind {
  kMap,
  kRoom,
  kSprite,
  kSheet,
};

inline size_t ActiveAssociationSessionId() {
  if (auto* lm = ContentRegistry::Context::layout_manager()) {
    if (auto* wm = lm->window_manager()) {
      return wm->GetActiveSessionId();
    }
  }
  return 0;
}

inline bool OpenAssociationWorkspacePanel(const std::string& window_id,
                                          bool pin_cross_category = true) {
  auto* lm = ContentRegistry::Context::layout_manager();
  if (lm == nullptr) {
    return false;
  }
  auto* wm = lm->window_manager();
  if (wm == nullptr) {
    return false;
  }
  const size_t sid = wm->GetActiveSessionId();
  wm->RegisterRegistryWindowContentsForSession(sid);
  wm->OpenWindow(sid, window_id);
  if (pin_cross_category) {
    if (const auto* desc = wm->GetWindowDescriptor(sid, window_id);
        desc != nullptr && desc->category != wm->GetActiveCategory()) {
      wm->SetWindowPinned(sid, window_id, true);
    }
  }
  return wm->GetWindowDescriptor(sid, window_id) != nullptr;
}

inline void PublishAssociationJump(AssociationLinkKind kind, int id,
                                   size_t session_id = 0) {
  auto* bus = ContentRegistry::Context::event_bus();
  if (bus == nullptr || id < 0) {
    return;
  }
  const size_t sid =
      session_id != 0 ? session_id : ActiveAssociationSessionId();
  switch (kind) {
    case AssociationLinkKind::kMap:
      bus->Publish(JumpToMapRequestEvent::Create(id, sid));
      break;
    case AssociationLinkKind::kRoom:
      bus->Publish(JumpToRoomRequestEvent::Create(id, sid));
      break;
    case AssociationLinkKind::kSprite:
      bus->Publish(JumpToSpriteDirectoryRequestEvent::Create(id, sid));
      break;
    case AssociationLinkKind::kSheet:
      bus->Publish(JumpToCustomSheetRequestEvent::Create(
          absl::StrFormat("0x%02X", id), std::nullopt, false, sid));
      break;
  }
}

inline std::string FormatAssociationPillText(const core::AssociationLink& link,
                                             AssociationLinkKind kind) {
  const std::string hex = !link.hex.empty()
                              ? link.hex
                              : (kind == AssociationLinkKind::kRoom
                                     ? absl::StrFormat("0x%03X", link.id)
                                     : absl::StrFormat("0x%02X", link.id));
  if (!link.name.empty()) {
    return absl::StrFormat("%s (%s)", link.name, hex);
  }
  return hex;
}

inline void DrawWrappedSmallButtonsBegin(float button_width, bool& first_in_row,
                                         float row_right) {
  if (!first_in_row && ImGui::GetItemRectMax().x +
                               ImGui::GetStyle().ItemSpacing.x + button_width <=
                           row_right) {
    ImGui::SameLine();
  }
  first_in_row = false;
}

inline void DrawAssociationLinkPills(
    const char* scope_id, const char* label,
    const std::vector<core::AssociationLink>& links, AssociationLinkKind kind,
    const char* tooltip_verb,
    const std::function<void(int)>& on_sheet_click = {},
    size_t max_pills = 24) {
  if (links.empty()) {
    return;
  }
  gui::IdScope scope(scope_id);
  ImGui::TextDisabled("%s:", label);
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  bool first_in_row = true;
  const size_t shown = std::min(links.size(), max_pills);
  for (size_t i = 0; i < shown; ++i) {
    const auto& link = links[i];
    if (link.id < 0) {
      continue;
    }
    const std::string text = FormatAssociationPillText(link, kind);
    const float btn_w = ImGui::CalcTextSize(text.c_str()).x + pad_x;
    DrawWrappedSmallButtonsBegin(btn_w, first_in_row, row_right);
    gui::IdScope item_scope(static_cast<int>(i));
    if (ImGui::SmallButton(text.c_str())) {
      if (kind == AssociationLinkKind::kSheet && on_sheet_click) {
        on_sheet_click(link.id);
      } else {
        PublishAssociationJump(kind, link.id);
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s %s", tooltip_verb, text.c_str());
    }
  }
  if (links.size() > shown) {
    ImGui::SameLine();
    ImGui::TextDisabled("(+%zu more)", links.size() - shown);
  }
}

inline void DrawCompactIdJumpPills(const char* scope_id,
                                   const std::vector<int>& ids,
                                   AssociationLinkKind kind,
                                   const char* tooltip_verb,
                                   size_t max_pills = 16) {
  if (ids.empty()) {
    ImGui::TextUnformatted("-");
    return;
  }
  gui::IdScope scope(scope_id);
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  bool first_in_row = true;
  const size_t shown = std::min(ids.size(), max_pills);
  for (size_t i = 0; i < shown; ++i) {
    const std::string text = (kind == AssociationLinkKind::kRoom)
                                 ? absl::StrFormat("%03X", ids[i])
                                 : absl::StrFormat("%02X", ids[i]);
    const float btn_w = ImGui::CalcTextSize(text.c_str()).x + pad_x;
    DrawWrappedSmallButtonsBegin(btn_w, first_in_row, row_right);
    gui::IdScope item_scope(static_cast<int>(i));
    if (ImGui::SmallButton(text.c_str())) {
      PublishAssociationJump(kind, ids[i]);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s 0x%s", tooltip_verb, text.c_str());
    }
  }
  if (ids.size() > shown) {
    ImGui::SameLine();
    ImGui::TextDisabled("+%zu", ids.size() - shown);
  }
}

inline void DrawPlanningTargetPills(
    const char* scope_id, const char* label,
    const std::vector<std::string>& targets,
    const std::function<void(const std::string&)>& on_open = {}) {
  if (targets.empty()) {
    return;
  }
  gui::IdScope scope(scope_id);
  ImGui::TextDisabled("%s:", label);
  const float row_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2.0f;
  bool first_in_row = true;
  for (size_t i = 0; i < targets.size(); ++i) {
    if (targets[i].empty()) {
      continue;
    }
    const float btn_w = ImGui::CalcTextSize(targets[i].c_str()).x + pad_x;
    DrawWrappedSmallButtonsBegin(btn_w, first_in_row, row_right);
    gui::IdScope item_scope(static_cast<int>(i));
    if (ImGui::SmallButton(targets[i].c_str())) {
      if (on_open) {
        on_open(targets[i]);
      } else {
        OpenAssociationWorkspacePanel("planning.overview");
        OpenAssociationWorkspacePanel("planning.ops");
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Open Planning view for %s", targets[i].c_str());
    }
  }
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_ASSOCIATION_LINKS_H_
