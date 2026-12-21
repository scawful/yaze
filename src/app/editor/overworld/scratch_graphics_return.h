#pragma once

#include <cstdint>
#include <optional>

#include "app/editor/system/workspace/workspace_window_manager.h"
#include "imgui/imgui_internal.h"

namespace yaze::editor {

// A Scratch catalog visit may create floating windows from the Graphics
// preset. Only those new windows belong to this trip. Never close a panel.
class ScratchGraphicsReturn {
 public:
  ScratchGraphicsReturn(WorkspaceWindowManager& wm, size_t session, bool dirty)
      : session_(session) {
    for (auto& panel : panels_) {
      if (dirty || wm.IsWindowPinned(session, panel.id) ||
          wm.IsProjectViewWindow(session, panel.id) ||
          wm.IsWindowPoppedOut(session, panel.id))
        continue;
      // Restored defaults may already be "open" before their first draw.
      // Protect visible and docked windows. An inactive undocked ImGui
      // cache entry can remain from a previous visit.
      const auto name = wm.GetWorkspaceWindowName(session, panel.id);
      if (wm.IsWindowOpen(session, panel.id) && !name.empty() &&
          ImGui::GetCurrentContext()) {
        const auto* existing = ImGui::FindWindowByName(name.c_str());
        if (existing && (existing->Active || existing->DockId != 0))
          continue;
      }
      panel.candidate = true;
    }
  }

  // Called after Graphics has applied its preset and opened its default tabs.
  void AfterLayout(WorkspaceWindowManager& wm) {
    if (wm.GetActiveSessionId() != session_ ||
        wm.GetActiveCategory() != "Graphics")
      return;
    for (auto& panel : panels_) {
      if (!panel.candidate || !wm.IsWindowOpen(session_, panel.id) ||
          wm.IsWindowPinned(session_, panel.id))
        continue;
      if (const auto* descriptor = wm.GetWindowDescriptor(session_, panel.id))
        panel.revision = descriptor->visibility_revision;
    }
  }

  void Release(WorkspaceWindowManager& wm, bool dirty) {
    if (returned_ || wm.GetActiveSessionId() != session_ ||
        wm.GetActiveCategory() != "Overworld")
      return;
    returned_ = true;
    for (const auto& panel : panels_)
      if (!dirty && panel.revision)
        wm.ReleaseVisitPopOut(session_, panel.id, *panel.revision);
  }

  void FocusScratch(WorkspaceWindowManager& wm) const {
    if (!returned_ || wm.GetActiveSessionId() != session_ ||
        wm.GetActiveCategory() != "Overworld" ||
        !wm.IsWindowOpen(session_, "overworld.scratch") ||
        !ImGui::GetCurrentContext())
      return;
    const auto name = wm.GetWorkspaceWindowName(session_, "overworld.scratch");
    auto* window =
        name.empty() ? nullptr : ImGui::FindWindowByName(name.c_str());
    if (!window || ImGui::GetTopMostPopupModal())
      return;
    ImGui::FocusWindow(window);
    if (auto* node = window->DockNode;
        node && node->TabBar &&
        ImGui::TabBarFindTabByID(node->TabBar, window->TabId))
      node->TabBar->NextSelectedTabId = window->TabId;
  }

 private:
  struct Panel {
    const char* id;
    bool candidate = false;
    std::optional<uint64_t> revision = std::nullopt;
  };
  Panel panels_[2]{{"graphics.pixel_editor"}, {"graphics.sheet_browser_v2"}};
  size_t session_;
  bool returned_ = false;
};

}  // namespace yaze::editor
