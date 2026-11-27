#ifndef YAZE_APP_EDITOR_ORACLE_ORACLE_WORKFLOW_UI_H
#define YAZE_APP_EDITOR_ORACLE_ORACLE_WORKFLOW_UI_H

#include <array>
#include <cstring>
#include <filesystem>
#include <string>

#include "app/editor/oracle/oracle_progression_sync.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "imgui/imgui.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

inline bool ShouldShowHoverDetails(bool show_hover_details) {
  return gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details,
                                                         ImGui::GetIO().KeyAlt);
}

inline bool DrawHoverDetailsToggle(bool* show_hover_details,
                                   const char* id_suffix = "##HoverDetails") {
  if (show_hover_details == nullptr) {
    return false;
  }
  const float avail = ImGui::GetContentRegionAvail().x;
  const float full_w = ImGui::GetFrameHeight() +
                       ImGui::GetStyle().ItemInnerSpacing.x +
                       ImGui::CalcTextSize("Hover details (Alt)").x;
  const char* text = (avail > 1.0f && full_w > avail) ? "Hover details"
                                                      : "Hover details (Alt)";
  const std::string label =
      std::string(text) + "###" + (id_suffix ? id_suffix : "HoverDetails");
  return ImGui::Checkbox(label.c_str(), show_hover_details);
}

inline void DrawWorkflowPanelStrip(const char* current_window_id) {
  struct WorkflowStripEntry {
    const char* icon;
    const char* label;
    const char* window_id;
  };
  static constexpr std::array<WorkflowStripEntry, 11> kEntries = {{
      {ICON_MD_ASSIGNMENT, "Plan", "planning.overview"},
      {ICON_MD_TIMELINE, "Progression", "oracle.item_progression"},
      {ICON_MD_PUBLIC, "Atlas", "oracle.world_atlas"},
      {ICON_MD_SCIENCE, "Apothecary", "oracle.apothecary"},
      {ICON_MD_ACCOUNT_TREE, "Story", "oracle.story_event_graph"},
      {ICON_MD_DASHBOARD, "State", "oracle.progression_dashboard"},
      {ICON_MD_VERIFIED, "Validate", "oracle.validation"},
      {ICON_MD_VIEW_MODULE, "Menu", "oracle.menu_inspector"},
      {ICON_MD_STICKY_NOTE_2, "Notes", "oracle.annotations"},
      {ICON_MD_COLLECTIONS_BOOKMARK, "Catalog", "graphics.sheet_browser_v2"},
      {ICON_MD_COLLECTIONS, "Assets", "graphics.project_assets"},
  }};

  const float max_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float spacing_x = ImGui::GetStyle().ItemSpacing.x;
  bool first_on_row = true;

  for (const auto& entry : kEntries) {
    const bool is_current =
        current_window_id != nullptr &&
        std::strcmp(current_window_id, entry.window_id) == 0;
    const std::string button_label =
        std::string(entry.icon) + " " + entry.label + "##wf_" + entry.window_id;
    const std::string visible_text =
        std::string(entry.icon) + " " + entry.label;
    const float needed_w = ImGui::CalcTextSize(visible_text.c_str()).x +
                           ImGui::GetStyle().FramePadding.x * 2.0f;

    if (!first_on_row) {
      const float next_x = ImGui::GetItemRectMax().x + spacing_x + needed_w;
      if (next_x <= max_right) {
        ImGui::SameLine();
      }
    }
    first_on_row = false;

    if (is_current) {
      gui::StatusBadge(entry.label, gui::ButtonType::Info);
    } else if (ImGui::SmallButton(button_label.c_str())) {
      if (std::strcmp(entry.window_id, "graphics.sheet_browser_v2") == 0) {
        RequestCatalogTileBrowserFocus({});
      }
      OpenWorkflowPanel(entry.window_id);
    }
  }
}

// Draws shared SRAM (.srm) import/clear + live Mesen2 sync controls.
// Returns true if `state_out` (if non-null) or `manifest` was updated.
inline bool DrawProgressionSyncBar(OracleProgressionSyncController& sync,
                                   core::HackManifest* manifest,
                                   workflow::ProgressionCapability* backend,
                                   core::OracleProgressionState* state_out,
                                   bool show_hover_details = false,
                                   const char* id_prefix = "prog_sync") {
  bool updated = false;
  sync.RefreshLiveClientBinding();
  sync.EnsureLiveSubscription(ImGui::GetTime());
  if (auto polled =
          sync.PollLiveRefreshIfDue(ImGui::GetTime(), backend, manifest)) {
    if (state_out != nullptr) {
      *state_out = *polled;
    }
    updated = true;
  }

  util::FileDialogOptions options;
  options.filters = {
      {"SRAM (.srm)", "srm"},
      {"All Files", "*"},
  };

  const std::string import_label = std::string(ICON_MD_FILE_OPEN) + " " +
                                   tr("Import .srm") + "##" + id_prefix;
  if (ImGui::SmallButton(import_label.c_str())) {
    const std::string file_path =
        util::FileDialogWrapper::ShowOpenFileDialog(options);
    if (auto imported = sync.ImportSrmFile(file_path, manifest, backend)) {
      if (state_out != nullptr) {
        *state_out = *imported;
      }
      updated = true;
    }
  }
  ImGui::SameLine();
  const std::string clear_id =
      std::string(ICON_MD_CLEAR) + "##clear_" + id_prefix;
  if (gui::CenteredIconButton(clear_id.c_str(), ImGui::GetFrameHeight())) {
    sync.ClearState(manifest, backend);
    if (state_out != nullptr) {
      *state_out = core::OracleProgressionState();
    }
    updated = true;
  }
  if (ImGui::IsItemHovered() && ShouldShowHoverDetails(show_hover_details)) {
    ImGui::SetTooltip(tr("Clear loaded SRAM state"));
  }

  ImGui::SameLine();
  const std::string sync_label =
      std::string(ICON_MD_SYNC) + " " + tr("Sync Mesen") + "##" + id_prefix;
  if (ImGui::SmallButton(sync_label.c_str())) {
    sync.live_refresh_pending.store(false);
    if (auto refreshed = sync.RefreshFromLiveSramNow(backend, manifest)) {
      if (state_out != nullptr) {
        *state_out = *refreshed;
      }
      updated = true;
    }
  }
  if (ImGui::IsItemHovered() && ShouldShowHoverDetails(show_hover_details)) {
    ImGui::SetTooltip(tr("Read Oracle SRAM directly from connected Mesen2"));
  }

  ImGui::SameLine();
  const std::string live_check =
      std::string(tr("Live")) + "##live_" + id_prefix;
  ImGui::Checkbox(live_check.c_str(), &sync.live_sync_enabled);
  if (sync.live_sync_enabled) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(68.0f);
    const std::string slider_id = std::string("##interval_") + id_prefix;
    ImGui::SliderFloat(slider_id.c_str(), &sync.live_refresh_interval_seconds,
                       0.05f, 0.5f, "%.2fs");
  }

  ImGui::SameLine();
  gui::StatusBadge(
      sync.IsLiveConnected() ? "Mesen Connected" : "Mesen Disconnected",
      sync.IsLiveConnected() ? gui::ButtonType::Success
                             : gui::ButtonType::Default);

  if (!sync.loaded_srm_path.empty()) {
    const std::filesystem::path p(sync.loaded_srm_path);
    ImGui::TextDisabled(tr("SRAM: %s"), p.filename().string().c_str());
    if (ImGui::IsItemHovered() && ShouldShowHoverDetails(show_hover_details)) {
      ImGui::SetTooltip("%s", sync.loaded_srm_path.c_str());
    }
  }
  if (!sync.last_srm_error.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), tr("SRAM error: %s"),
                       sync.last_srm_error.c_str());
  }
  if (!sync.live_sync_error.empty()) {
    ImGui::TextColored(gui::GetWarningColor(), tr("Live sync: %s"),
                       sync.live_sync_error.c_str());
  }

  return updated;
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_ORACLE_WORKFLOW_UI_H
