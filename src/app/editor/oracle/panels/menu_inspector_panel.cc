#include "app/editor/oracle/panels/menu_inspector_panel.h"
#include "util/i18n/tr.h"

#include <filesystem>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/themed_widgets.h"
#include "core/project.h"

namespace yaze::editor {

namespace {

std::string DetermineInitialProjectPath() {
  if (auto* project = ContentRegistry::Context::current_project()) {
    if (!project->code_folder.empty()) {
      return project->GetAbsolutePath(project->code_folder);
    }
    if (!project->filepath.empty()) {
      return std::filesystem::path(project->filepath).parent_path().string();
    }
  }
  return std::filesystem::current_path().string();
}

}  // namespace

void OracleMenuInspectorPanel::EnsureProjectPath() {
  if (project_path_.empty()) {
    project_path_ = DetermineInitialProjectPath();
  }

  if (!attempted_initial_load_ && !project_path_.empty()) {
    attempted_initial_load_ = true;
    RefreshRegistry();
  }
}

void OracleMenuInspectorPanel::RefreshRegistry() {
  auto registry_or = core::BuildOracleMenuRegistry(project_path_);
  if (!registry_or.ok()) {
    has_registry_ = false;
    last_error_ = std::string(registry_or.status().message());
    status_message_.clear();
    filtered_components_.clear();
    selected_component_list_index_ = -1;
    return;
  }

  registry_ = std::move(registry_or.value());
  has_registry_ = true;
  last_error_.clear();
  status_message_ = absl::StrFormat(
      "Loaded %zu asm files, %zu bins, %zu draw routines, %zu components.",
      registry_.asm_files.size(), registry_.bins.size(),
      registry_.draw_routines.size(), registry_.components.size());

  filtered_components_.clear();
  selected_component_list_index_ = -1;
}

bool OracleMenuInspectorPanel::MatchesFilter(const std::string& value,
                                             const std::string& filter) const {
  if (filter.empty()) {
    return true;
  }
  const std::string value_lower = absl::AsciiStrToLower(value);
  const std::string filter_lower = absl::AsciiStrToLower(filter);
  return value_lower.find(filter_lower) != std::string::npos;
}

void OracleMenuInspectorPanel::DrawToolbar() {
  ImGui::InputText(tr("Project Root"), &project_path_);
  ImGui::SameLine();
  if (ImGui::Button(tr("Auto Detect"))) {
    project_path_ = DetermineInitialProjectPath();
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("Refresh"))) {
    RefreshRegistry();
  }
}

void OracleMenuInspectorPanel::DrawSummary() const {
  if (!has_registry_) {
    return;
  }
  ImGui::TextDisabled(
      tr("ASM: %zu  Bins: %zu  Draw: %zu  Components: %zu  Warnings: %zu"),
      registry_.asm_files.size(), registry_.bins.size(),
      registry_.draw_routines.size(), registry_.components.size(),
      registry_.warnings.size());
}

void OracleMenuInspectorPanel::DrawBinsTab() {
  ImGui::Checkbox(tr("Missing bins only"), &bins_missing_only_);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(220.0f);
  ImGui::InputTextWithHint("##BinsFilter", "Filter label, path, ASM...",
                           &bins_filter_);
  if (!bins_filter_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearBinsFilter",
                                ImGui::GetFrameHeight())) {
      bins_filter_.clear();
    }
  }

  std::vector<const core::OracleMenuBinEntry*> visible_bins;
  for (const auto& entry : registry_.bins) {
    if (bins_missing_only_ && entry.exists) {
      continue;
    }
    if (!bins_filter_.empty() && !MatchesFilter(entry.label, bins_filter_) &&
        !MatchesFilter(entry.resolved_bin_path, bins_filter_) &&
        !MatchesFilter(entry.asm_path, bins_filter_)) {
      continue;
    }
    visible_bins.push_back(&entry);
  }

  if (visible_bins.empty()) {
    gui::DrawEmptyState({ICON_MD_FILTER_ALT_OFF, "No matching menu bins",
                         "No bin entries match the current filter.", nullptr,
                         nullptr, true});
    return;
  }

  if (ImGui::BeginTable("oracle_menu_bins_table", 7,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY,
                        ImVec2(0, 320))) {
    ImGui::TableSetupColumn("Label");
    ImGui::TableSetupColumn("Bin Path");
    ImGui::TableSetupColumn("Bytes", ImGuiTableColumnFlags_WidthFixed, 70.0f);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, 78.0f);
    ImGui::TableSetupColumn("ASM");
    ImGui::TableSetupColumn("Line", ImGuiTableColumnFlags_WidthFixed, 50.0f);
    ImGui::TableSetupColumn("Open", ImGuiTableColumnFlags_WidthFixed, 110.0f);
    ImGui::TableHeadersRow();

    for (size_t i = 0; i < visible_bins.size(); ++i) {
      const auto& entry = *visible_bins[i];
      gui::IdScope bin_scope(static_cast<int>(i));

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(entry.label.empty() ? "(unlabeled)"
                                                 : entry.label.c_str());
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(entry.resolved_bin_path.c_str());
      ImGui::TableSetColumnIndex(2);
      ImGui::Text("%llu", static_cast<unsigned long long>(entry.size_bytes));
      ImGui::TableSetColumnIndex(3);
      gui::StatusBadge(
          entry.exists ? "OK" : "MISSING",
          entry.exists ? gui::ButtonType::Success : gui::ButtonType::Error);
      ImGui::TableSetColumnIndex(4);
      ImGui::TextUnformatted(entry.asm_path.c_str());
      ImGui::TableSetColumnIndex(5);
      ImGui::Text("%d", entry.line);
      ImGui::TableSetColumnIndex(6);
      if (ImGui::SmallButton("ASM##open_bin_asm")) {
        (void)DispatchProjectWorkflowTargetJump(
            absl::StrFormat("asm:%s:%d", entry.asm_path, entry.line));
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("Catalog##open_bin_cat")) {
        (void)DispatchProjectWorkflowTargetJump("catalog:" + entry.label);
      }
    }

    ImGui::EndTable();
  }
}

void OracleMenuInspectorPanel::DrawDrawRoutinesTab() {
  ImGui::InputTextWithHint(tr("Filter"), "Routine or ASM path...",
                           &draw_filter_);
  if (!draw_filter_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearDrawFilter",
                                ImGui::GetFrameHeight())) {
      draw_filter_.clear();
    }
  }

  std::vector<const core::OracleMenuDrawRoutine*> visible_routines;
  for (const auto& routine : registry_.draw_routines) {
    if (!MatchesFilter(routine.label, draw_filter_) &&
        !MatchesFilter(routine.asm_path, draw_filter_)) {
      continue;
    }
    visible_routines.push_back(&routine);
  }

  if (visible_routines.empty()) {
    gui::DrawEmptyState({ICON_MD_FILTER_ALT_OFF, "No matching draw routines",
                         "No menu draw routines match the current filter.",
                         nullptr, nullptr, true});
    return;
  }

  if (ImGui::BeginTable("oracle_menu_draw_table", 6,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY,
                        ImVec2(0, 320))) {
    ImGui::TableSetupColumn("Routine");
    ImGui::TableSetupColumn("ASM");
    ImGui::TableSetupColumn("Line", ImGuiTableColumnFlags_WidthFixed, 55.0f);
    ImGui::TableSetupColumn("Refs", ImGuiTableColumnFlags_WidthFixed, 50.0f);
    ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 60.0f);
    ImGui::TableSetupColumn("Open", ImGuiTableColumnFlags_WidthFixed, 60.0f);
    ImGui::TableHeadersRow();

    for (size_t i = 0; i < visible_routines.size(); ++i) {
      const auto& routine = *visible_routines[i];
      gui::IdScope routine_scope(static_cast<int>(i));

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(routine.label.c_str());
      if (ImGui::IsItemHovered() &&
          ShouldShowHoverDetails(show_hover_details_)) {
        ImGui::SetTooltip("%s:%d (%d refs)", routine.asm_path.c_str(),
                          routine.line, routine.references);
      }
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(routine.asm_path.c_str());
      ImGui::TableSetColumnIndex(2);
      ImGui::Text("%d", routine.line);
      ImGui::TableSetColumnIndex(3);
      ImGui::Text("%d", routine.references);
      ImGui::TableSetColumnIndex(4);
      ImGui::TextUnformatted(routine.local ? "local" : "global");
      ImGui::TableSetColumnIndex(5);
      if (ImGui::SmallButton("ASM##open_routine_asm")) {
        (void)DispatchProjectWorkflowTargetJump(
            absl::StrFormat("asm:%s:%d", routine.asm_path, routine.line));
      }
    }

    ImGui::EndTable();
  }
}

void OracleMenuInspectorPanel::DrawComponentsTab() {
  ImGui::InputTextWithHint(tr("Table Filter"), "Table label...",
                           &component_table_filter_);
  if (!component_table_filter_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearCompFilter",
                                ImGui::GetFrameHeight())) {
      component_table_filter_.clear();
    }
  }

  filtered_components_.clear();
  filtered_components_.reserve(registry_.components.size());
  for (const auto& component : registry_.components) {
    if (!MatchesFilter(component.table_label, component_table_filter_)) {
      continue;
    }
    filtered_components_.push_back(&component);
  }

  if (selected_component_list_index_ >=
      static_cast<int>(filtered_components_.size())) {
    selected_component_list_index_ = -1;
  }

  const float left_width = ImGui::GetContentRegionAvail().x * 0.58f;
  ImGui::BeginChild("oracle_menu_components_list", ImVec2(left_width, 340.0f),
                    ImGuiChildFlags_Borders);
  if (ImGui::BeginTable("oracle_menu_components_table", 5,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Resizable |
                            ImGuiTableFlags_ScrollY)) {
    ImGui::TableSetupColumn("Table");
    ImGui::TableSetupColumn("Index", ImGuiTableColumnFlags_WidthFixed, 55.0f);
    ImGui::TableSetupColumn("Row", ImGuiTableColumnFlags_WidthFixed, 50.0f);
    ImGui::TableSetupColumn("Col", ImGuiTableColumnFlags_WidthFixed, 50.0f);
    ImGui::TableSetupColumn("Ref");
    ImGui::TableHeadersRow();

    for (int i = 0; i < static_cast<int>(filtered_components_.size()); ++i) {
      const auto* component = filtered_components_[i];
      ImGui::TableNextRow();

      ImGui::TableSetColumnIndex(0);
      const bool selected = (selected_component_list_index_ == i);
      std::string row_label =
          absl::StrFormat("%s##oracle_component_%d", component->table_label, i);
      if (ImGui::Selectable(row_label.c_str(), selected,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        selected_component_list_index_ = i;
        edit_row_ = component->row;
        edit_col_ = component->col;
      }

      ImGui::TableSetColumnIndex(1);
      ImGui::Text("%d", component->index);
      ImGui::TableSetColumnIndex(2);
      ImGui::Text("%d", component->row);
      ImGui::TableSetColumnIndex(3);
      ImGui::Text("%d", component->col);
      ImGui::TableSetColumnIndex(4);
      ImGui::Text("%s:%d", component->asm_path.c_str(), component->line);
    }

    ImGui::EndTable();
  }
  ImGui::EndChild();

  ImGui::SameLine();
  ImGui::BeginChild("oracle_menu_component_editor", ImVec2(0, 340.0f),
                    ImGuiChildFlags_Borders);
  if (selected_component_list_index_ < 0 ||
      selected_component_list_index_ >=
          static_cast<int>(filtered_components_.size())) {
    ImGui::TextDisabled(tr("Select a component row to preview/apply edits."));
    ImGui::EndChild();
    return;
  }

  const auto* component = filtered_components_[selected_component_list_index_];
  ImGui::Text(tr("Table: %s"), component->table_label.c_str());
  ImGui::Text(tr("Index: %d"), component->index);
  ImGui::Text(tr("ASM: %s:%d"), component->asm_path.c_str(), component->line);
  if (ImGui::SmallButton(ICON_MD_CODE " Open ASM")) {
    (void)DispatchProjectWorkflowTargetJump(
        absl::StrFormat("asm:%s:%d", component->asm_path, component->line));
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_COLLECTIONS " Project Assets")) {
    OpenWorkflowPanel("graphics.project_assets");
  }
  if (!component->note.empty()) {
    ImGui::TextDisabled(tr("Note: %s"), component->note.c_str());
  }
  ImGui::Separator();

  ImGui::InputInt(tr("Row"), &edit_row_);
  ImGui::InputInt(tr("Col"), &edit_col_);
  if (edit_row_ < 0) {
    edit_row_ = 0;
  }
  if (edit_col_ < 0) {
    edit_col_ = 0;
  }

  if (ImGui::Button(tr("Preview"))) {
    auto edit_or = core::SetOracleMenuComponentOffset(
        registry_.project_root, component->asm_path, component->table_label,
        component->index, edit_row_, edit_col_, false);
    if (!edit_or.ok()) {
      status_message_ =
          absl::StrFormat("Preview failed: %s", edit_or.status().message());
    } else {
      const auto& edit = edit_or.value();
      status_message_ = absl::StrFormat(
          "Preview %s[%d] (%d,%d) -> (%d,%d)", edit.table_label, edit.index,
          edit.old_row, edit.old_col, edit.new_row, edit.new_col);
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(tr("Apply"))) {
    auto edit_or = core::SetOracleMenuComponentOffset(
        registry_.project_root, component->asm_path, component->table_label,
        component->index, edit_row_, edit_col_, true);
    if (!edit_or.ok()) {
      status_message_ =
          absl::StrFormat("Apply failed: %s", edit_or.status().message());
    } else {
      const auto& edit = edit_or.value();
      status_message_ = absl::StrFormat(
          "Applied %s[%d] (%d,%d) -> (%d,%d)", edit.table_label, edit.index,
          edit.old_row, edit.old_col, edit.new_row, edit.new_col);
      RefreshRegistry();
    }
  }

  ImGui::EndChild();
}

void OracleMenuInspectorPanel::Draw(bool* /*p_open*/) {
  DrawWorkflowPanelStrip("oracle.menu_inspector");
  DrawHoverDetailsToggle(&show_hover_details_, "##MenuInspectorHover");
  ImGui::Separator();

  EnsureProjectPath();
  DrawToolbar();

  if (!last_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s", last_error_.c_str());
    return;
  }

  if (!status_message_.empty()) {
    ImGui::TextDisabled("%s", status_message_.c_str());
  }
  DrawSummary();

  if (!has_registry_) {
    gui::DrawEmptyState({ICON_MD_MENU_BOOK, "No Menu Registry Loaded",
                         "Point Project Root to the hack source folder and "
                         "click Refresh.",
                         nullptr, nullptr, true});
    return;
  }

  if (gui::BeginThemedTabBar("oracle_menu_tabs")) {
    if (ImGui::BeginTabItem(tr("Bins"))) {
      DrawBinsTab();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(tr("Draw Routines"))) {
      DrawDrawRoutinesTab();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(tr("Components"))) {
      DrawComponentsTab();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(tr("Warnings"))) {
      if (registry_.warnings.empty()) {
        ImGui::TextDisabled(tr("No warnings."));
      } else {
        for (const auto& warning : registry_.warnings) {
          ImGui::BulletText("%s", warning.c_str());
        }
      }
      ImGui::EndTabItem();
    }
    gui::EndThemedTabBar();
  }
}

REGISTER_PANEL(OracleMenuInspectorPanel);

}  // namespace yaze::editor
