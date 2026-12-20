#include "app/editor/layout/layout_coordinator.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

#include "absl/strings/str_format.h"
#include "app/editor/layout/chrome_layout_solver.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/shell/coordinator/ui_coordinator.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/editor_registry.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/layout/viewport_layout_state.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/log.h"
#include "util/platform_paths.h"

namespace yaze {
namespace editor {

void LayoutCoordinator::Initialize(const Dependencies& deps) {
  layout_manager_ = deps.layout_manager;
  window_manager_ = deps.window_manager;
  ui_coordinator_ = deps.ui_coordinator;
  toast_manager_ = deps.toast_manager;
  status_bar_ = deps.status_bar;
  right_drawer_manager_ = deps.right_drawer_manager;
}

// ==========================================================================
// Layout Offset Calculations
// ==========================================================================

LayoutCoordinator::WorkspaceChromeBudget
LayoutCoordinator::ResolveWorkspaceChromeBudget(
    float viewport_width, float activity_bar_width, float left_side_panel_width,
    float right_sidebar_width, float right_sidebar_budget_width,
    float min_canvas_width) {
  const float font_size =
      (ImGui::GetCurrentContext() && ImGui::GetFontSize() > 0.0f)
          ? ImGui::GetFontSize()
          : 13.0f;
  ChromeLayoutInput input;
  if (viewport_width > 0.0f) {
    input.viewport = gui::ResolveActiveViewportLayoutState(
        ImVec2(viewport_width, 720.0f), font_size);
  } else {
    input.viewport.work_size = ImVec2(viewport_width, 720.0f);
    input.viewport.font_size = font_size;
    input.viewport.size_class = gui::SizeClass::kExpanded;
  }
  input.activity_bar_width = activity_bar_width;
  input.left_panel_width = left_side_panel_width;
  input.right_drawer_width = right_sidebar_width;
  input.right_drawer_budget_width = right_sidebar_budget_width >= 0.0f
                                        ? right_sidebar_budget_width
                                        : right_sidebar_width;
  input.min_canvas_width = min_canvas_width;

  const ChromeLayoutMetrics metrics =
      ChromeLayoutSolver::SolveWorkspaceChrome(input);
  return {
      .left_offset = metrics.left_offset,
      .right_offset = metrics.right_offset,
      .side_panels_overlay = metrics.side_panels_overlay,
  };
}

ChromeLayoutMetrics LayoutCoordinator::GetChromeLayoutMetrics() const {
  ImVec2 viewport_size(0.0f, 0.0f);
  float font_size = 13.0f;
  if (ImGui::GetCurrentContext()) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    viewport_size = viewport ? viewport->WorkSize : ImVec2(0.0f, 0.0f);
    if (ImGui::GetFontSize() > 0.0f) {
      font_size = ImGui::GetFontSize();
    }
  }

  ChromeLayoutInput input;
  input.viewport =
      gui::ResolveActiveViewportLayoutState(viewport_size, font_size);

  float activity_width = 0.0f;
  float left_panel_width = 0.0f;
  const bool show_left_chrome =
      ui_coordinator_ && ui_coordinator_->IsPanelSidebarVisible() &&
      ui_coordinator_->ShouldShowActivityBar() && window_manager_ &&
      window_manager_->IsSidebarVisible();
  if (show_left_chrome) {
    activity_width =
        std::ceil(gui::ScaledPx(WorkspaceWindowManager::GetSidebarWidth()));
    if (viewport_size.x > 0.0f) {
      activity_width = std::min(activity_width, viewport_size.x);
    }
    if (window_manager_->IsSidebarExpanded() &&
        window_manager_->GetActiveCategory() !=
            WorkspaceWindowManager::kDashboardCategory) {
      left_panel_width =
          window_manager_->GetActiveSidePanelWidth(viewport_size.x);
      if (viewport_size.x > 0.0f) {
        const float max_panel_width =
            std::max(160.0f, viewport_size.x - activity_width - 12.0f);
        left_panel_width = std::min(left_panel_width, max_panel_width);
      }
    }
  }

  input.activity_bar_width = activity_width;
  input.left_panel_width = left_panel_width;
  input.right_drawer_width =
      right_drawer_manager_ ? right_drawer_manager_->GetDrawerWidth() : 0.0f;
  input.right_drawer_budget_width =
      right_drawer_manager_ ? right_drawer_manager_->GetExpandedDrawerWidth()
                            : 0.0f;
  input.min_canvas_width = 0.0f;

  return ChromeLayoutSolver::SolveWorkspaceChrome(input);
}

LayoutCoordinator::WorkspaceChromeBudget
LayoutCoordinator::GetWorkspaceChromeBudget() const {
  const ChromeLayoutMetrics metrics = GetChromeLayoutMetrics();
  return {
      .left_offset = metrics.left_offset,
      .right_offset = metrics.right_offset,
      .side_panels_overlay = metrics.side_panels_overlay,
  };
}

float LayoutCoordinator::GetLeftLayoutOffset() const {
  return GetWorkspaceChromeBudget().left_offset;
}

float LayoutCoordinator::GetRightLayoutOffset() const {
  return GetWorkspaceChromeBudget().right_offset;
}

float LayoutCoordinator::GetBottomLayoutOffset() const {
  return (status_bar_ && status_bar_->IsEnabled()) ? status_bar_->GetHeight()
                                                   : 0.0f;
}

// ==========================================================================
// Layout Operations
// ==========================================================================

void LayoutCoordinator::ResetWorkspaceLayout() {
  if (!layout_manager_) {
    return;
  }

  const EditorType target_type =
      (ui_coordinator_ && ui_coordinator_->IsEmulatorVisible())
          ? EditorType::kEmulator
          : layout_manager_->active_editor_type();

  if (window_manager_) {
    const size_t session_id = window_manager_->GetActiveSessionId();
    window_manager_->DockAllPoppedToMain(session_id);
    if (target_type != EditorType::kUnknown) {
      window_manager_->ResetToDefaults(session_id, target_type);
    }
  }

  if (ImGui::GetCurrentContext()) {
    static const char kEmptyIni[] = "\n";
    ImGui::LoadIniSettingsFromMemory(kEmptyIni, sizeof(kEmptyIni) - 1);
  }

  if (auto ini_path = util::PlatformPaths::GetImGuiIniPath(); ini_path.ok()) {
    std::error_code ec;
    std::filesystem::remove(*ini_path, ec);
    if (ec) {
      LOG_WARN("LayoutCoordinator", "Failed to remove ImGui ini: %s",
               ec.message().c_str());
    }
  }

  layout_manager_->ClearPresetOverride();
  layout_manager_->ClearInitializationFlags();

  const ChromeLayoutMetrics chrome = GetChromeLayoutMetrics();
  layout_manager_->SetChromeInsets(chrome.left_offset, chrome.right_offset,
                                   gui::LayoutHelpers::GetTopInset(),
                                   GetBottomLayoutOffset());

  ImGuiContext* imgui_ctx = ImGui::GetCurrentContext();
  if (imgui_ctx && imgui_ctx->WithinFrameScope &&
      target_type != EditorType::kUnknown) {
    layout_manager_->RebuildLayout(
        target_type, LayoutManager::EditorDockspaceId(target_type));
    layout_manager_->ClearRebuildRequest();
    LOG_INFO("LayoutCoordinator", "Workspace layout reset complete for type %d",
             static_cast<int>(target_type));
  } else {
    layout_manager_->RequestRebuild();
    LOG_INFO("LayoutCoordinator", "Layout reset queued for next frame");
  }

  if (toast_manager_ && imgui_ctx && imgui_ctx->WithinFrameScope) {
    toast_manager_->Show("Workspace layout reset to defaults",
                         ToastType::kSuccess);
  }
}

void LayoutCoordinator::ApplyLayoutPreset(const std::string& preset_name,
                                          size_t session_id) {
  if (!window_manager_) {
    return;
  }

  PanelLayoutPreset preset;

  if (!LayoutPresets::TryGetNamedPreset(preset_name, &preset)) {
    LOG_WARN("LayoutCoordinator", "Unknown layout preset: %s",
             preset_name.c_str());
    if (toast_manager_) {
      toast_manager_->Show(absl::StrFormat("Unknown preset: %s", preset_name),
                           ToastType::kWarning);
    }
    return;
  }

  // An open Dungeon Workbench is the dungeon editor's workflow mode, not an
  // optional tool window; a named preset must not switch the user out of it.
  const bool keep_dungeon_workbench = window_manager_->IsWindowOpen(
      session_id, LayoutPresets::Panels::kDungeonWorkbench);

  // Hide all panels first
  window_manager_->HideAll();

  const std::string active_category = window_manager_->GetActiveCategory();
  const bool filter_by_active_category =
      preset.editor_type == EditorType::kUnknown && !active_category.empty();

  // Show only the panels defined in the preset (scoped to the active editor
  // category for cross-editor presets so unrelated Emulator/Memory panels
  // do not hijack the active workspace).
  for (const auto& panel_id : preset.default_visible_panels) {
    if (filter_by_active_category) {
      const WindowDescriptor* desc =
          window_manager_->GetWindowDescriptor(session_id, panel_id);
      if (!desc || desc->category != active_category) {
        continue;
      }
    }
    window_manager_->OpenWindow(session_id, panel_id);
  }
  if (keep_dungeon_workbench) {
    window_manager_->OpenWindow(session_id,
                                LayoutPresets::Panels::kDungeonWorkbench);
  }

  // Request a dock rebuild so the preset positions are applied
  if (layout_manager_) {
    if (preset.editor_type == EditorType::kUnknown) {
      layout_manager_->ClearInitializationFlags();
    }
    layout_manager_->RequestPresetRebuild(preset);
  }

  LOG_INFO("LayoutCoordinator", "Applied layout preset: %s",
           preset_name.c_str());
  if (toast_manager_) {
    toast_manager_->Show(absl::StrFormat("Layout: %s", preset_name),
                         ToastType::kSuccess);
  }
}

std::string LayoutCoordinator::DefaultLayoutBackupName(EditorType type) {
  return "Before default: " + EditorRegistry::GetEditorCategory(type);
}

bool LayoutCoordinator::HasPreviousEditorLayout(EditorType type) const {
  return layout_manager_ &&
         layout_manager_->HasLayout(DefaultLayoutBackupName(type));
}

bool LayoutCoordinator::RestorePreviousEditorLayout(EditorType type) {
  if (!HasPreviousEditorLayout(type))
    return false;
  const std::string backup = DefaultLayoutBackupName(type);
  layout_manager_->LoadLayout(backup);
  layout_manager_->ClearRebuildRequest();
  layout_manager_->DeleteLayout(backup);
  if (toast_manager_) {
    toast_manager_->Show("Previous layout restored", ToastType::kSuccess);
  }
  return true;
}

void LayoutCoordinator::ResetCurrentEditorLayout(EditorType editor_type,
                                                 size_t session_id) {
  if (!window_manager_ || editor_type == EditorType::kUnknown) {
    if (toast_manager_) {
      toast_manager_->Show("No active editor to reset", ToastType::kWarning);
    }
    return;
  }

  // Keep the first pre-reset workspace until it is explicitly restored.
  // Repeated default-layout tests must not overwrite the user's recovery copy.
  if (layout_manager_) {
    const std::string backup = DefaultLayoutBackupName(editor_type);
    if (!layout_manager_->HasLayout(backup)) {
      layout_manager_->SaveCurrentLayout(backup);
    }
  }

  // Return any popped-out category windows to the main workspace before reset.
  const std::string category = EditorRegistry::GetEditorCategory(editor_type);
  if (!category.empty()) {
    window_manager_->DockCategoryToMain(session_id, category);
  }

  // Reset panels to defaults
  window_manager_->ResetToDefaults(session_id, editor_type);

  // Rebuild dock layout for this editor on next frame
  if (layout_manager_) {
    layout_manager_->ClearPresetOverride();
    layout_manager_->ResetToDefaultLayout(editor_type);
    layout_manager_->RequestRebuild();
  }

  LOG_INFO("LayoutCoordinator", "Reset editor layout to defaults for type %d",
           static_cast<int>(editor_type));
  if (toast_manager_) {
    toast_manager_->Show("Default layout applied; previous layout saved",
                         ToastType::kSuccess);
  }
}

// ==========================================================================
// Layout Rebuild Handling
// ==========================================================================

void LayoutCoordinator::ProcessLayoutRebuild(EditorType current_editor_type,
                                             bool is_emulator_visible) {
  if (!layout_manager_) {
    return;
  }

  const ChromeLayoutMetrics chrome = GetChromeLayoutMetrics();
  layout_manager_->SetChromeInsets(chrome.left_offset, chrome.right_offset,
                                   gui::LayoutHelpers::GetTopInset(),
                                   GetBottomLayoutOffset());

  // The editor host shows this editor's dockspace. With no editor open the
  // last one stays so its panels keep their dock nodes.
  EditorType rebuild_type = EditorType::kUnknown;
  if (is_emulator_visible) {
    rebuild_type = EditorType::kEmulator;
  } else if (current_editor_type != EditorType::kUnknown) {
    rebuild_type = current_editor_type;
  }
  if (rebuild_type != EditorType::kUnknown) {
    layout_manager_->SetActiveEditorType(rebuild_type);
  }

  if (!layout_manager_->IsRebuildRequested()) {
    layout_manager_->ProcessPendingDockTabSelections();
    return;
  }

  // Only rebuild if we're in a valid ImGui frame with dockspace
  ImGuiContext* imgui_ctx = ImGui::GetCurrentContext();
  if (!imgui_ctx || !imgui_ctx->WithinFrameScope) {
    return;
  }

  // Execute rebuild if we have a valid editor type
  if (rebuild_type != EditorType::kUnknown) {
    layout_manager_->RebuildLayout(
        rebuild_type, LayoutManager::EditorDockspaceId(rebuild_type));
    LOG_INFO("LayoutCoordinator", "Layout rebuilt for editor type %d",
             static_cast<int>(rebuild_type));
  }

  layout_manager_->ClearRebuildRequest();
}

void LayoutCoordinator::InitializeEditorLayout(EditorType type) {
  if (!layout_manager_) {
    return;
  }

  if (layout_manager_->IsLayoutInitialized(type)) {
    return;
  }

  // Defer layout initialization to ensure we are in the correct scope
  QueueDeferredAction([this, type]() {
    if (layout_manager_ && !layout_manager_->IsLayoutInitialized(type)) {
      layout_manager_->InitializeEditorLayout(
          type, LayoutManager::EditorDockspaceId(type));
    }
  });
}

void LayoutCoordinator::QueueDeferredAction(std::function<void()> action) {
  deferred_actions_.push_back(std::move(action));
  pending_deferred_actions_.fetch_add(1, std::memory_order_relaxed);
}

void LayoutCoordinator::ProcessDeferredActions() {
  if (deferred_actions_.empty()) {
    return;
  }

  std::vector<std::function<void()>> actions_to_execute;
  actions_to_execute.swap(deferred_actions_);
  const int processed_count = static_cast<int>(actions_to_execute.size());

  for (auto& action : actions_to_execute) {
    action();
  }

  if (processed_count > 0) {
    const int remaining = pending_deferred_actions_.fetch_sub(
                              processed_count, std::memory_order_relaxed) -
                          processed_count;
    if (remaining < 0) {
      pending_deferred_actions_.store(0, std::memory_order_relaxed);
    }
  }
}

}  // namespace editor
}  // namespace yaze
