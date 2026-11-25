#include "app/editor/planning/planning_editor.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/platform/asset_loader.h"
#include "core/project.h"
#include "core/project_plan_agent.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/i18n/tr.h"

namespace yaze::editor {
namespace {

constexpr const char* kCategory = "Planning";
constexpr const char* kMilestoneStatuses[] = {"planned", "active", "done"};
constexpr const char* kItemStatuses[] = {"implemented", "prototype", "decided",
                                         "proposed", "open"};
constexpr const char* kDecisionStatuses[] = {"open", "decided", "dropped"};
constexpr const char* kStepKinds[] = {"story",  "errand", "dungeon",
                                      "shrine", "boss",   "optional"};

class PlanningPanel : public WindowContent {
 public:
  PlanningPanel(std::string id, std::string name, const char* icon,
                int priority, std::function<void()> draw)
      : id_(std::move(id)),
        name_(std::move(name)),
        icon_(icon),
        priority_(priority),
        draw_(std::move(draw)) {}

  std::string GetId() const override { return id_; }
  std::string GetDisplayName() const override { return name_; }
  std::string GetIcon() const override { return icon_; }
  std::string GetEditorCategory() const override { return kCategory; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }
  int GetPriority() const override { return priority_; }
  bool IsVisibleByDefault() const override { return true; }
  float GetPreferredWidth() const override { return 640.0f; }
  void Draw(bool* /*p_open*/) override {
    if (draw_) {
      draw_();
    }
  }

 private:
  std::string id_;
  std::string name_;
  std::string icon_;
  int priority_;
  std::function<void()> draw_;
};

template <size_t N>
bool StatusCombo(const char* label, std::string* value,
                 const char* const (&options)[N]) {
  bool changed = false;
  if (ImGui::BeginCombo(label, value->empty() ? "-" : value->c_str())) {
    for (const char* option : options) {
      const bool selected = *value == option;
      if (ImGui::Selectable(option, selected)) {
        *value = option;
        changed = true;
      }
    }
    ImGui::EndCombo();
  }
  return changed;
}

ImVec4 StatusColor(const std::string& status) {
  if (status == "implemented" || status == "done" || status == "decided") {
    return gui::GetSuccessColor();
  }
  if (status == "prototype" || status == "active") {
    return gui::GetInfoColor();
  }
  if (status == "open") {
    return gui::GetWarningColor();
  }
  return gui::GetDisabledColor();
}

std::string Today() {
  return absl::FormatTime("%Y-%m-%d", absl::Now(), absl::LocalTimeZone());
}

std::string DaysUntil(const std::string& date) {
  absl::Time due;
  std::string error;
  if (date.empty() ||
      !absl::ParseTime("%Y-%m-%d", date, absl::LocalTimeZone(), &due, &error)) {
    return "";
  }
  const int64_t days = absl::ToInt64Hours(due - absl::Now()) / 24;
  if (days < 0) {
    return absl::StrFormat("%d days past", -days);
  }
  return absl::StrFormat("%d days left", days);
}

// "2026-11-16" -> "Nov 16"; anything else is returned unchanged.
std::string ShortDate(const std::string& date) {
  absl::Time t;
  std::string error;
  if (date.empty() ||
      !absl::ParseTime("%Y-%m-%d", date, absl::UTCTimeZone(), &t, &error)) {
    return date.empty() ? "?" : date;
  }
  return absl::FormatTime("%b %d", t, absl::UTCTimeZone());
}

std::string JoinTargets(const std::vector<std::string>& targets) {
  return absl::StrJoin(targets, ", ");
}

std::vector<std::string> SplitTargets(const std::string& text) {
  std::vector<std::string> out;
  for (absl::string_view part :
       absl::StrSplit(text, ',', absl::SkipWhitespace())) {
    out.emplace_back(absl::StripAsciiWhitespace(part));
  }
  return out;
}

std::string StepLabel(const core::PlanRouteStep& step) {
  return step.code.empty() ? step.title : step.code;
}

std::string JsonString(const core::PlanJson& obj, const char* key,
                       const char* fallback) {
  auto it = obj.find(key);
  return it != obj.end() && it->is_string() ? it->get<std::string>()
                                            : std::string(fallback);
}

constexpr const char* kRemoveConfirmPopupId = "Remove entry##confirm";

bool MatchesQueueFilter(const core::PlanningQueueItem& item,
                        PlanningQueueFilter filter) {
  switch (filter) {
    case PlanningQueueFilter::kOpen:
      return item.normalized_status == "open";
    case PlanningQueueFilter::kInProgress:
      return item.normalized_status == "in_progress";
    case PlanningQueueFilter::kReady:
      return item.normalized_status == "ready";
    case PlanningQueueFilter::kHeld:
      return item.normalized_status == "held" ||
             item.normalized_status == "blocked";
    case PlanningQueueFilter::kAll:
      return true;
  }
  return true;
}

ImVec4 QueueStatusColor(const std::string& normalized_status) {
  if (normalized_status == "ready" || normalized_status == "done") {
    return gui::GetSuccessColor();
  }
  if (normalized_status == "in_progress") {
    return gui::GetInfoColor();
  }
  if (normalized_status == "open") {
    return gui::GetWarningColor();
  }
  if (normalized_status == "held" || normalized_status == "blocked") {
    return gui::GetErrorColor();
  }
  return gui::GetDisabledColor();
}

}  // namespace

std::vector<int> FilterPlanningQueueItems(
    const std::vector<core::PlanningQueueItem>& items,
    PlanningQueueFilter filter, std::string_view query) {
  const std::string_view trimmed = absl::StripAsciiWhitespace(query);
  std::vector<int> out;
  out.reserve(items.size());
  for (size_t i = 0; i < items.size(); ++i) {
    const auto& item = items[i];
    if (!MatchesQueueFilter(item, filter)) {
      continue;
    }
    if (!trimmed.empty() && !absl::StrContainsIgnoreCase(item.id, trimmed) &&
        !absl::StrContainsIgnoreCase(item.title, trimmed) &&
        !absl::StrContainsIgnoreCase(item.owner, trimmed) &&
        !absl::StrContainsIgnoreCase(item.status, trimmed) &&
        !absl::StrContainsIgnoreCase(item.source, trimmed)) {
      bool target_match = false;
      for (const auto& target : item.targets) {
        if (absl::StrContainsIgnoreCase(target, trimmed)) {
          target_match = true;
          break;
        }
      }
      if (!target_match) {
        continue;
      }
    }
    out.push_back(static_cast<int>(i));
  }
  return out;
}

std::vector<PlanRouteGroupSummary> SummarizeRouteGroups(
    const core::ProjectPlan& plan) {
  std::vector<PlanRouteGroupSummary> groups;
  std::unordered_map<std::string, size_t> group_of_step;
  for (size_t i = 0; i < plan.route_steps.size(); ++i) {
    const auto& step = plan.route_steps[i];
    auto it = std::find_if(groups.begin(), groups.end(), [&](const auto& g) {
      return g.group == step.group;
    });
    if (it == groups.end()) {
      groups.push_back({step.group, {}, 0, 0});
      it = groups.end() - 1;
    }
    it->step_indices.push_back(static_cast<int>(i));
    group_of_step[step.id] = static_cast<size_t>(it - groups.begin());
  }
  for (const auto& item : plan.route_items) {
    auto it = group_of_step.find(item.step);
    if (it == group_of_step.end()) {
      continue;
    }
    auto& group = groups[it->second];
    ++group.items_total;
    if (item.status == "implemented") {
      ++group.items_implemented;
    }
  }
  return groups;
}

int MilestoneIndexForDate(const core::ProjectPlan& plan,
                          std::string_view today) {
  for (size_t i = 0; i < plan.milestones.size(); ++i) {
    const auto& m = plan.milestones[i];
    if (!m.start.empty() && !m.end.empty() && m.start <= today &&
        today <= m.end) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

bool RouteStepMatches(const core::PlanRouteStep& step, std::string_view query) {
  const std::string_view q = absl::StripAsciiWhitespace(query);
  if (q.empty()) {
    return true;
  }
  for (const std::string* field :
       {&step.code, &step.title, &step.group, &step.kind, &step.note}) {
    if (absl::StrContainsIgnoreCase(*field, q)) {
      return true;
    }
  }
  return false;
}

absl::Status ValidateStepIdEdit(const core::ProjectPlan& plan,
                                std::string_view current_id,
                                std::string_view proposed_id) {
  const std::string proposed(proposed_id);
  if (absl::StripAsciiWhitespace(proposed).empty()) {
    return absl::InvalidArgumentError("Step Id cannot be empty");
  }
  if (proposed_id != current_id && plan.FindStep(proposed_id) >= 0) {
    return absl::AlreadyExistsError(
        absl::StrFormat("Another step already uses Id \"%s\"", proposed));
  }
  return absl::OkStatus();
}

void PlanningEditor::Initialize() {
  if (panels_registered_ || !dependencies_.window_manager) {
    return;
  }
  auto* window_manager = dependencies_.window_manager;
  window_manager->RegisterWindowContent(std::make_unique<PlanningPanel>(
      "planning.overview", "Plan Overview", ICON_MD_DASHBOARD, 10,
      [this]() { DrawOverview(); }));
  window_manager->RegisterWindowContent(std::make_unique<PlanningPanel>(
      "planning.route", "Route", ICON_MD_ROUTE, 20, [this]() { DrawRoute(); }));
  window_manager->RegisterWindowContent(std::make_unique<PlanningPanel>(
      "planning.ops", "Queue & Ops", ICON_MD_ASSIGNMENT, 30,
      [this]() { DrawOps(); }));
  panels_registered_ = true;
}

absl::Status PlanningEditor::Update() {
  return SyncWithProject();
}

absl::Status PlanningEditor::Save() {
  if (!plan_ || !dirty_ || plan_path_.empty()) {
    return absl::OkStatus();
  }
  if (!project() || project()->filepath != project_path_ ||
      project()->PlanningFilePath() != plan_path_) {
    return absl::FailedPreconditionError(
        "Restore the plan's project before saving its edits");
  }
  std::string expected_source = loaded_source_;
  std::string disk_source;
  if (core::ProjectPlan::LoadFromFile(plan_path_, &disk_source).ok() &&
      disk_source != loaded_source_) {
    if (!core::AdoptPlanAgentOnlyChanges(&*plan_, loaded_source_,
                                         disk_source)) {
      save_error_ =
          "The plan file changed outside agent status since it was loaded. "
          "Your edits are kept; copy them, then Reload to see the file.";
      return absl::AbortedError(save_error_);
    }
    expected_source = std::move(disk_source);
  }
  absl::Status status = plan_->SaveToFile(plan_path_, expected_source);
  if (!status.ok()) {
    save_error_ = std::string(status.message());
    return status;
  }
  save_error_.clear();
  loaded_source_ = plan_->Serialize();
  dirty_ = false;
  ops_snapshot_dirty_ = true;
  return absl::OkStatus();
}

absl::Status PlanningEditor::SyncWithProject() {
  const std::string path = project() ? project()->PlanningFilePath() : "";
  const std::string project_path = project() ? project()->filepath : "";
  if (path == plan_path_ && project_path == project_path_) {
    return absl::OkStatus();
  }
  if (dirty_) {
    save_error_ = "Save or discard plan edits before replacing their project";
    return absl::FailedPreconditionError(save_error_);
  }
  plan_path_ = path;
  project_path_ = project_path;
  loaded_source_.clear();
  plan_.reset();
  load_error_.clear();
  dirty_ = false;
  selected_step_ = -1;
  selected_item_ = -1;
  ops_snapshot_dirty_ = true;
  ops_snapshot_.reset();
  ops_snapshot_project_path_.clear();
  ops_load_error_.clear();
  if (!plan_path_.empty()) {
    return Reload();
  }
  return absl::OkStatus();
}

absl::Status PlanningEditor::Reload(bool discard_changes) {
  if (dirty_ && !discard_changes) {
    save_error_ = "Save or explicitly discard plan edits before reloading";
    return absl::FailedPreconditionError(save_error_);
  }
  std::string source;
  auto loaded = core::ProjectPlan::LoadFromFile(plan_path_, &source);
  if (!loaded.ok()) {
    load_error_ = std::string(loaded.status().message());
    return loaded.status();
  }
  plan_ = std::move(*loaded);
  loaded_source_ = std::move(source);
  load_error_.clear();
  save_error_.clear();
  step_id_edit_for_.clear();
  step_id_error_.clear();
  dirty_ = false;
  ops_snapshot_dirty_ = true;
  if (selected_step_ >= static_cast<int>(plan_->route_steps.size())) {
    selected_step_ = -1;
  }
  if (selected_item_ >= static_cast<int>(plan_->route_items.size())) {
    selected_item_ = -1;
  }
  return absl::OkStatus();
}

void PlanningEditor::DiscardProjectDraftChanges() {
  dirty_ = false;
  plan_.reset();
  plan_path_.clear();
  project_path_.clear();
  loaded_source_.clear();
  save_error_.clear();
  step_id_edit_for_.clear();
  step_id_error_.clear();
  (void)SyncWithProject();
}

void PlanningEditor::DrawNoPlan() {
  if (!project() || project()->filepath.empty()) {
    ImGui::TextWrapped(
        "Open a .yaze project to plan it. The plan is a JSON file named by "
        "the project's [planning] section.");
    return;
  }
  if (!load_error_.empty()) {
    gui::ColoredTextF(gui::GetErrorColor(), "%s", load_error_.c_str());
    if (ImGui::Button(ICON_MD_REFRESH " Retry")) {
      (void)Reload();
    }
    ImGui::Separator();
  }
  ImGui::TextWrapped(
      load_error_.empty()
          ? "This project has no plan file. Create one, or set [planning] "
            "file= in the .yaze file."
          : "The linked plan could not be loaded. Retry after repairing it, or "
            "create a plan at a new path. Existing files are never replaced.");
  if (new_plan_path_.empty()) {
    const std::filesystem::path project_path(project()->filepath);
    new_plan_path_ = (project_path.parent_path() /
                      (project_path.stem().string() + ".plan.json"))
                         .string();
  }
  ImGui::SetNextItemWidth(-1);
  ImGui::InputText("##new_plan_path", &new_plan_path_);
  if (ImGui::Button(ICON_MD_ADD " Create plan and link it to the project")) {
    absl::Status status =
        core::ProjectPlan::CreateAndLink(project(), new_plan_path_);
    if (!status.ok()) {
      load_error_ = std::string(status.message());
    } else {
      (void)SyncWithProject();
    }
  }
}

bool PlanningEditor::DrawPlanHeader() {
  (void)SyncWithProject();
  if (!plan_) {
    DrawNoPlan();
    return false;
  }
  {
    gui::DisabledScope save_disabled(!dirty_);
    if (ImGui::SmallButton(ICON_MD_SAVE " Save plan")) {
      absl::Status status = Save();
      if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(
            status.ok() ? "Plan saved" : std::string(status.message()),
            status.ok() ? ToastType::kSuccess : ToastType::kError);
      }
    }
  }
  if (!dirty_ && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("No unsaved plan edits");
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Reload")) {
    if (dirty_) {
      ImGui::OpenPopup("Discard plan edits?");
    } else {
      (void)Reload();
    }
  }
  if (ImGui::BeginPopupModal("Discard plan edits?", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("Reload discards the unsaved plan edits.");
    if (ImGui::Button("Discard and reload")) {
      (void)Reload(true);
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Keep editing")) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::SameLine();
  if (dirty_) {
    gui::ColoredText(ICON_MD_EDIT " Unsaved changes", gui::GetModifiedColor());
  } else {
    ImGui::TextDisabled(ICON_MD_CHECK " Saved");
  }
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_FOLDER_OPEN "##CopyPlanPath",
                              ImGui::GetFrameHeight())) {
    ImGui::SetClipboardText(plan_path_.c_str());
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show("Plan file path copied",
                                        ToastType::kInfo);
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Plan file (click to copy):\n%s", plan_path_.c_str());
  }
  if (!save_error_.empty()) {
    gui::ColoredTextF(gui::GetErrorColor(), "%s", save_error_.c_str());
  }
  return plan_.has_value();
}

void PlanningEditor::DrawOverview() {
  if (!DrawPlanHeader()) {
    return;
  }
  DrawWorkflowPanelStrip("planning.overview");
  DrawHoverDetailsToggle(&show_hover_details_, "##PlanningOverviewHover");
  ImGui::Separator();
  if (!plan_->title.empty()) {
    gui::FontScope title_font(nullptr, ImGui::GetStyle().FontSizeBase * 1.4f);
    ImGui::TextUnformatted(plan_->title.c_str());
  }
  if (!plan_->about.empty()) {
    gui::StyleColorGuard about_color(ImGuiCol_Text, gui::GetDisabledColor());
    ImGui::TextWrapped("%s", plan_->about.c_str());
  }
  DrawGoal();
  DrawMilestones();
  DrawRouteStrip();
  DrawDecisionQueue();
  DrawAgentStatus();
  DrawReferences();
}

void PlanningEditor::DrawGoal() {
  auto& goal = plan_->goal;
  ImGui::SeparatorText(ICON_MD_FLAG " Goal");
  const std::string left = DaysUntil(goal.due);
  if (!editing_goal_) {
    {
      gui::FontScope goal_font(nullptr, ImGui::GetStyle().FontSizeBase * 1.15f);
      ImGui::TextWrapped(
          "%s", goal.title.empty() ? "No goal set" : goal.title.c_str());
    }
    if (!goal.due.empty()) {
      ImGui::TextDisabled(ICON_MD_SCHEDULE " Due %s", goal.due.c_str());
      if (!left.empty()) {
        ImGui::SameLine();
        gui::ColoredText(left.c_str(), absl::StrContains(left, "past")
                                           ? gui::GetErrorColor()
                                           : gui::GetInfoColor());
      }
    }
    if (!goal.detail.empty()) {
      ImGui::TextWrapped("%s", goal.detail.c_str());
    }
    if (ImGui::SmallButton(ICON_MD_EDIT " Edit goal")) {
      editing_goal_ = true;
    }
    return;
  }
  ImGui::SetNextItemWidth(-1);
  if (ImGui::InputTextWithHint("##goal_title", "What this push delivers",
                               &goal.title)) {
    MarkDirty();
  }
  ImGui::SetNextItemWidth(120);
  if (ImGui::InputTextWithHint("##goal_due", "YYYY-MM-DD", &goal.due)) {
    MarkDirty();
  }
  if (!left.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", left.c_str());
  }
  if (ImGui::InputTextMultiline("##goal_detail", &goal.detail,
                                ImVec2(-1, ImGui::GetTextLineHeight() * 5))) {
    MarkDirty();
  }
  if (ImGui::SmallButton(ICON_MD_CHECK " Done editing")) {
    editing_goal_ = false;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Back to the read view. Save plan writes the edits.");
  }
}

void PlanningEditor::DrawMilestones() {
  ImGui::SeparatorText(ICON_MD_TIMELINE " Milestones");
  const std::string today = Today();
  const int now_index = MilestoneIndexForDate(*plan_, today);
  if (!plan_->milestones.empty() &&
      ImGui::BeginTable(
          "##milestone_view", 3,
          ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
    const float em = ImGui::GetFontSize();
    ImGui::TableSetupColumn("milestone", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("dates", ImGuiTableColumnFlags_WidthFixed,
                            em * 9.0f);
    ImGui::TableSetupColumn("status", ImGuiTableColumnFlags_WidthFixed,
                            em * 5.0f);
    for (size_t i = 0; i < plan_->milestones.size(); ++i) {
      const auto& m = plan_->milestones[i];
      const bool is_now = static_cast<int>(i) == now_index;
      const bool done = m.status == "done";
      ImGui::TableNextRow();
      if (is_now) {
        ImGui::TableSetBgTarget(ImGuiTableBgTarget_RowBg1,
                                ImGui::GetColorU32(ImGuiCol_Header));
      }
      ImGui::TableNextColumn();
      if (done) {
        gui::ColoredText(ICON_MD_CHECK_CIRCLE, gui::GetSuccessColor());
      } else if (is_now) {
        gui::ColoredText(ICON_MD_PLAY_CIRCLE, gui::GetInfoColor());
      } else {
        ImGui::TextDisabled(ICON_MD_RADIO_BUTTON_UNCHECKED);
      }
      ImGui::SameLine();
      if (done) {
        ImGui::TextDisabled("%s", m.title.c_str());
      } else {
        ImGui::TextUnformatted(m.title.c_str());
      }
      if (is_now) {
        ImGui::SameLine();
        gui::ColoredText("now", gui::GetInfoColor());
      }
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%s - %s", ShortDate(m.start).c_str(),
                          ShortDate(m.end).c_str());
      ImGui::TableNextColumn();
      const bool stale_active =
          m.status == "active" && !m.end.empty() && m.end < today;
      if (stale_active) {
        gui::ColoredText(ICON_MD_WARNING " active", gui::GetWarningColor());
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "Still marked active, but it ended %s.\nSet it to done in Edit "
              "milestones.",
              m.end.c_str());
        }
      } else {
        gui::ColoredText(m.status.empty() ? "-" : m.status.c_str(),
                         StatusColor(m.status));
      }
    }
    ImGui::EndTable();
  }
  if (now_index >= 0 && !plan_->milestones[now_index].detail.empty()) {
    ImGui::TextWrapped("%s", plan_->milestones[now_index].detail.c_str());
  }
  if (!ImGui::TreeNode("##milestones", ICON_MD_EDIT " Edit milestones")) {
    return;
  }
  if (ImGui::BeginTable("##milestone_table", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn(
        gui::ColumnLabel(tr("Milestone"), "milestone").c_str(),
        ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Start"), "start").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("End"), "end").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Status"), "status").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, 110);
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < plan_->milestones.size(); ++i) {
      auto& m = plan_->milestones[i];
      gui::IdScope row_id(static_cast<int>(i));
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1);
      if (ImGui::InputText("##title", &m.title)) {
        MarkDirty();
      }
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1);
      if (ImGui::InputText("##start", &m.start)) {
        MarkDirty();
      }
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1);
      if (ImGui::InputText("##end", &m.end)) {
        MarkDirty();
      }
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1);
      if (StatusCombo("##status", &m.status, kMilestoneStatuses)) {
        MarkDirty();
      }
    }
    ImGui::EndTable();
  }
  if (ImGui::SmallButton(ICON_MD_ADD " Milestone")) {
    core::PlanMilestone m;
    m.id = plan_->NewMilestoneId();
    m.title = "New milestone";
    m.status = "planned";
    plan_->milestones.push_back(std::move(m));
    MarkDirty();
  }
  ImGui::TreePop();
}

void PlanningEditor::DrawRouteStrip() {
  ImGui::SeparatorText(ICON_MD_ROUTE " Route");
  if (plan_->route_steps.empty()) {
    ImGui::TextDisabled("No route steps yet. Add them in the Route window.");
    return;
  }
  const auto groups = SummarizeRouteGroups(*plan_);
  const float label_width = ImGui::GetFontSize() * 9.0f;
  const ImGuiStyle& style = ImGui::GetStyle();
  for (size_t g = 0; g < groups.size(); ++g) {
    const auto& group = groups[g];
    gui::IdScope group_id(static_cast<int>(g));
    const bool has_selection =
        std::find(group.step_indices.begin(), group.step_indices.end(),
                  selected_step_) != group.step_indices.end();
    if (has_selection) {
      ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    }
    const bool open = ImGui::TreeNodeEx(
        "##group", ImGuiTreeNodeFlags_AllowOverlap, "%s",
        group.group.empty() ? "Ungrouped" : group.group.c_str());
    ImGui::SameLine(label_width);
    ImGui::TextDisabled("%zu steps", group.step_indices.size());
    ImGui::SameLine(label_width + ImGui::GetFontSize() * 4.5f);
    const float fraction =
        group.items_total > 0
            ? static_cast<float>(group.items_implemented) / group.items_total
            : 0.0f;
    const std::string overlay =
        group.items_total > 0
            ? absl::StrFormat("%d / %d items implemented",
                              group.items_implemented, group.items_total)
            : std::string("no items");
    ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f), overlay.c_str());
    if (!open) {
      continue;
    }
    // Step chips wrap to the panel width instead of one long scrolling row.
    const float right_edge =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    for (size_t k = 0; k < group.step_indices.size(); ++k) {
      const int i = group.step_indices[k];
      const auto& step = plan_->route_steps[i];
      gui::IdScope step_id(i);
      const std::string label = StepLabel(step);
      if (k > 0) {
        const float width =
            ImGui::CalcTextSize(label.c_str()).x + style.FramePadding.x * 2.0f;
        if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <
            right_edge) {
          ImGui::SameLine();
        }
      }
      const bool selected = selected_step_ == i;
      {
        std::optional<gui::StyleColorGuard> selected_guard;
        if (selected) {
          selected_guard.emplace(
              ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        if (ImGui::SmallButton(label.c_str())) {
          selected_step_ = i;
          selected_item_ = -1;
        }
      }
      if (ImGui::IsItemHovered() &&
          ShouldShowHoverDetails(show_hover_details_)) {
        ImGui::SetTooltip("%s\n%s", step.title.c_str(), step.note.c_str());
      }
    }
    ImGui::TreePop();
  }
  if (selected_step_ >= 0 &&
      selected_step_ < static_cast<int>(plan_->route_steps.size())) {
    const auto& step = plan_->route_steps[selected_step_];
    ImGui::Text("%s", step.title.c_str());
    if (!step.note.empty()) {
      ImGui::TextWrapped("%s", step.note.c_str());
    }
    DrawTargets(step.targets, "strip");
    DrawAgentObservation("step:" + step.id);
    for (const auto* item : plan_->ItemsAtStep(step.id)) {
      ImGui::BulletText("%s", item->name.c_str());
      ImGui::SameLine();
      gui::ColoredText(item->status.c_str(), StatusColor(item->status));
    }
  }
}

void PlanningEditor::DrawDecisionQueue() {
  const auto open = plan_->OpenDecisions();
  ImGui::SeparatorText(
      absl::StrFormat(ICON_MD_CHECKLIST " Decisions (%zu open)", open.size())
          .c_str());
  for (size_t i = 0; i < plan_->decisions.size(); ++i) {
    auto& d = plan_->decisions[i];
    gui::IdScope decision_id(static_cast<int>(i));
    const bool is_open = d.status.empty() || d.status == "open";
    std::string header = d.priority > 0
                             ? absl::StrFormat("%d. %s", d.priority, d.title)
                             : d.title;
    if (!is_open) {
      header += absl::StrFormat(" (%s)", d.status);
    }
    bool expanded = false;
    {
      std::optional<gui::StyleColorGuard> disabled_text_guard;
      if (!is_open) {
        disabled_text_guard.emplace(ImGuiCol_Text, gui::GetDisabledColor());
      }
      expanded = ImGui::TreeNode("##decision", "%s", header.c_str());
    }
    if (expanded) {
      if (!d.recommendation.empty()) {
        ImGui::TextWrapped("Recommendation: %s", d.recommendation.c_str());
      }
      ImGui::SetNextItemWidth(120);
      if (StatusCombo("Status", &d.status, kDecisionStatuses)) {
        MarkDirty();
      }
      if (ImGui::InputTextMultiline(
              "##answer", &d.answer,
              ImVec2(-1, ImGui::GetTextLineHeight() * 3))) {
        MarkDirty();
      }
      DrawTargets(d.targets, "decision");
      for (const auto& ref : d.refs) {
        ImGui::TextDisabled("%s", ref.c_str());
      }
      DrawAgentObservation("decision:" + d.id);
      ImGui::TreePop();
    }
  }
  if (ImGui::SmallButton(ICON_MD_ADD " Decision")) {
    core::PlanDecision d;
    d.id = plan_->NewDecisionId();
    d.title = "New decision";
    d.status = "open";
    plan_->decisions.push_back(std::move(d));
    MarkDirty();
  }
}

void PlanningEditor::DrawReferences() {
  if (plan_->references.empty()) {
    return;
  }
  ImGui::SeparatorText(ICON_MD_EVENT_NOTE " References");
  for (size_t i = 0; i < plan_->references.size(); ++i) {
    const auto& r = plan_->references[i];
    gui::IdScope ref_id(static_cast<int>(i));
    ImGui::BulletText("%s", r.label.c_str());
    if (!r.author.empty() || !r.date.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("%s %s", r.author.c_str(), r.date.c_str());
    }
    if (!r.path.empty()) {
      ImGui::SameLine();
      if (gui::CenteredIconButton(ICON_MD_CONTENT_COPY "##CopyRefPath",
                                  ImGui::GetFrameHeight())) {
        ImGui::SetClipboardText(r.path.c_str());
      }
      if (ImGui::IsItemHovered() &&
          ShouldShowHoverDetails(show_hover_details_)) {
        ImGui::SetTooltip("Copy path: %s", r.path.c_str());
      }
    }
  }
}

void PlanningEditor::DrawRoute() {
  if (!DrawPlanHeader()) {
    return;
  }
  // Steps and their detail take the top ~55% of the window; items fill the
  // rest, so neither list is stuck at a fixed height in a tall window.
  route_top_height_ = std::max(ImGui::GetFrameHeightWithSpacing() * 8.0f,
                               ImGui::GetContentRegionAvail().y * 0.55f);
  if (ImGui::BeginTable(
          "##route_layout", 2,
          ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Steps"), "steps").c_str(),
                            ImGuiTableColumnFlags_WidthStretch, 0.45f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Detail"), "detail").c_str(),
                            ImGuiTableColumnFlags_WidthStretch, 0.55f);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    DrawStepList();
    ImGui::TableNextColumn();
    DrawStepDetail();
    ImGui::EndTable();
  }
  ImGui::Separator();
  DrawItems();
}

void PlanningEditor::DrawStepList() {
  auto& steps = plan_->route_steps;
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##step_search",
                           ICON_MD_SEARCH " Filter steps (title, group, kind)",
                           &step_search_);
  const bool filtering = !absl::StripAsciiWhitespace(step_search_).empty();
  // Items implemented / total per step, shown at the right of each row.
  std::unordered_map<std::string, std::pair<int, int>> item_counts;
  for (const auto& item : plan_->route_items) {
    auto& count = item_counts[item.step];
    count.second += 1;
    if (item.status == "implemented") {
      count.first += 1;
    }
  }
  const float list_height =
      std::max(ImGui::GetFrameHeightWithSpacing() * 4.0f,
               route_top_height_ - ImGui::GetFrameHeightWithSpacing() * 2.0f);
  ImGui::BeginChild("##step_list", ImVec2(0, list_height),
                    ImGuiChildFlags_Borders);
  std::string last_group;
  int move_from = -1;
  int move_to = -1;
  int shown = 0;
  for (size_t i = 0; i < steps.size(); ++i) {
    const auto& step = steps[i];
    if (!RouteStepMatches(step, step_search_)) {
      continue;
    }
    ++shown;
    if (!filtering && !step.group.empty() && step.group != last_group) {
      ImGui::SeparatorText(step.group.c_str());
      last_group = step.group;
    }
    gui::IdScope step_id(static_cast<int>(i));
    const float row_start = ImGui::GetCursorPosX();
    const float row_width = ImGui::GetContentRegionAvail().x;
    if (ImGui::Selectable(absl::StrFormat("%zu. %s%s%s", i + 1, StepLabel(step),
                                          step.code.empty() ? "" : "  ",
                                          step.code.empty() ? "" : step.title)
                              .c_str(),
                          selected_step_ == static_cast<int>(i),
                          ImGuiSelectableFlags_AllowOverlap)) {
      selected_step_ = static_cast<int>(i);
    }
    std::string right;
    if (auto it = item_counts.find(step.id); it != item_counts.end()) {
      right = absl::StrFormat("%d/%d", it->second.first, it->second.second);
    }
    if (!step.kind.empty()) {
      right = right.empty() ? step.kind : step.kind + "  " + right;
    }
    if (!right.empty()) {
      ImGui::SameLine(row_start + row_width -
                      ImGui::CalcTextSize(right.c_str()).x);
      ImGui::TextDisabled("%s", right.c_str());
    }
    if (ImGui::BeginDragDropSource()) {
      const int index = static_cast<int>(i);
      ImGui::SetDragDropPayload("PLAN_STEP", &index, sizeof(index));
      ImGui::TextUnformatted(StepLabel(step).c_str());
      ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
      if (const ImGuiPayload* payload =
              ImGui::AcceptDragDropPayload("PLAN_STEP")) {
        move_from = *static_cast<const int*>(payload->Data);
        move_to = static_cast<int>(i);
      }
      ImGui::EndDragDropTarget();
    }
  }
  if (shown == 0) {
    ImGui::TextDisabled("No steps match \"%s\"", step_search_.c_str());
  }
  ImGui::EndChild();
  if (move_from >= 0 && move_to >= 0 && move_from != move_to) {
    auto moved = std::move(steps[move_from]);
    steps.erase(steps.begin() + move_from);
    steps.insert(steps.begin() + move_to, std::move(moved));
    selected_step_ = move_to;
    MarkDirty();
  }
  if (ImGui::SmallButton(ICON_MD_ADD " Step")) {
    core::PlanRouteStep step;
    step.id = plan_->NewStepId();
    step.title = "New step";
    step.kind = "story";
    const size_t at = selected_step_ >= 0 ? selected_step_ + 1 : steps.size();
    steps.insert(steps.begin() + at, std::move(step));
    selected_step_ = static_cast<int>(at);
    MarkDirty();
  }
  ImGui::SameLine();
  ImGui::TextDisabled("Drag steps to reorder. Right: kind, items done/total");
}

void PlanningEditor::CommitStepIdEdit(std::string step_id) {
  if (!plan_.has_value() || plan_->FindStep(step_id) < 0) {
    return;
  }
  const std::string proposed(absl::StripAsciiWhitespace(step_id_edit_));
  absl::Status status = ValidateStepIdEdit(*plan_, step_id, proposed);
  std::string current = step_id;
  if (status.ok() && proposed != step_id) {
    status = plan_->RenameStep(step_id, proposed);
    if (status.ok()) {
      current = proposed;
      MarkDirty();
    }
  }
  // A rejected Id leaves the old Id in place and shows the reason inline.
  step_id_edit_ = current;
  step_id_edit_for_ = current;
  step_id_error_ = status.ok() ? "" : std::string(status.message());
}

void PlanningEditor::RequestRemoval(RemovalKind kind, const std::string& id,
                                    std::string label) {
  pending_removal_ = kind;
  pending_removal_id_ = id;
  pending_removal_label_ = std::move(label);
}

void PlanningEditor::CancelPendingRemoval() {
  pending_removal_ = RemovalKind::kNone;
  pending_removal_id_.clear();
  pending_removal_label_.clear();
}

bool PlanningEditor::ConfirmPendingRemoval() {
  bool removed = false;
  if (plan_.has_value() && pending_removal_ == RemovalKind::kStep) {
    const int index = plan_->FindStep(pending_removal_id_);
    if (index >= 0) {
      auto& steps = plan_->route_steps;
      steps.erase(steps.begin() + index);
      selected_step_ =
          std::min<int>(selected_step_, static_cast<int>(steps.size()) - 1);
      removed = true;
    }
  } else if (plan_.has_value() && pending_removal_ == RemovalKind::kItem) {
    auto& items = plan_->route_items;
    const auto it = std::find_if(
        items.begin(), items.end(),
        [&](const auto& item) { return item.id == pending_removal_id_; });
    if (it != items.end()) {
      items.erase(it);
      selected_item_ = -1;
      removed = true;
    }
  }
  if (removed) {
    MarkDirty();
  }
  CancelPendingRemoval();
  return removed;
}

void PlanningEditor::DrawRemovalConfirm() {
  const std::string message = absl::StrFormat(
      "Remove %s? Planning edits have no undo; reloading the saved plan is "
      "the only way back.",
      pending_removal_label_);
  if (gui::ConfirmationDialog(kRemoveConfirmPopupId, "Remove from plan?",
                              message.c_str(), "Remove", "Cancel")) {
    ConfirmPendingRemoval();
  }
}

void PlanningEditor::DrawStepDetail() {
  auto& steps = plan_->route_steps;
  if (selected_step_ < 0 || selected_step_ >= static_cast<int>(steps.size())) {
    ImGui::TextDisabled("Select a step");
    return;
  }
  auto& step = steps[selected_step_];
  gui::IdScope detail_id("step_detail");
  // Leave room for the field labels ("Targets" is the longest) so they are
  // never pushed off the right edge of a narrow column.
  gui::ItemWidthScope field_width(-ImGui::CalcTextSize("Targets").x -
                                  ImGui::GetStyle().ItemInnerSpacing.x * 2.0f);
  if (step_id_edit_for_ != step.id) {
    // A different step is selected. Commit an edit still pending on the old
    // one (focus left the field by selecting another step), then reseed.
    if (!step_id_edit_for_.empty() && step_id_edit_ != step_id_edit_for_) {
      CommitStepIdEdit(step_id_edit_for_);
    }
    if (step_id_edit_for_ != step.id) {
      step_id_edit_ = step.id;
      step_id_edit_for_ = step.id;
      step_id_error_.clear();
    }
  }
  ImGui::InputText("Id", &step_id_edit_);
  if (ImGui::IsItemActivated()) {
    step_id_error_.clear();
  }
  if (ImGui::IsItemDeactivatedAfterEdit()) {
    CommitStepIdEdit(step.id);
  }
  if (!step_id_error_.empty()) {
    gui::ColoredText(step_id_error_.c_str(), gui::GetErrorColor());
  }
  if (ImGui::InputText("Code", &step.code)) {
    MarkDirty();
  }
  if (ImGui::InputText("Title", &step.title)) {
    MarkDirty();
  }
  if (ImGui::InputText("Group", &step.group)) {
    MarkDirty();
  }
  if (StatusCombo("Kind", &step.kind, kStepKinds)) {
    MarkDirty();
  }
  std::string targets = JoinTargets(step.targets);
  if (ImGui::InputTextWithHint("Targets", "room:0x0C, map:0x4B, area:D1",
                               &targets)) {
    step.targets = SplitTargets(targets);
    MarkDirty();
  }
  DrawTargets(step.targets, "detail");
  if (ImGui::InputTextMultiline("##note", &step.note,
                                ImVec2(-1, ImGui::GetTextLineHeight() * 4))) {
    MarkDirty();
  }
  DrawAgentObservation("step:" + step.id);
  if (ImGui::SmallButton(ICON_MD_DELETE " Remove step")) {
    RequestRemoval(
        RemovalKind::kStep, step.id,
        absl::StrFormat("step \"%s\" (Id %s)", StepLabel(step), step.id));
    ImGui::OpenPopup(kRemoveConfirmPopupId);
  }
  DrawRemovalConfirm();
}

void PlanningEditor::DrawItems() {
  auto& items = plan_->route_items;
  const std::string step_id =
      selected_step_ >= 0 &&
              selected_step_ < static_cast<int>(plan_->route_steps.size())
          ? plan_->route_steps[selected_step_].id
          : "";
  ImGui::Text("Items (%zu)", items.size());
  ImGui::SameLine();
  ImGui::Checkbox("Selected step only", &items_at_step_only_);
  if (items_at_step_only_ && step_id.empty() && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("No step selected, so every item is shown");
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
  ImGui::InputTextWithHint("##item_search", ICON_MD_SEARCH " Filter items",
                           &item_search_);
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_ADD " Item")) {
    core::PlanRouteItem item;
    item.id = plan_->NewItemId();
    item.name = "New item";
    item.step = step_id;
    item.status = "proposed";
    items.push_back(std::move(item));
    selected_item_ = static_cast<int>(items.size()) - 1;
    MarkDirty();
  }
  // The table takes what the window has left, keeping room for the selected
  // item's fields below it.
  const bool has_item_detail =
      selected_item_ >= 0 && selected_item_ < static_cast<int>(items.size());
  const float detail_reserve =
      has_item_detail ? ImGui::GetFrameHeightWithSpacing() * 11.0f : 0.0f;
  const float table_height =
      std::max(ImGui::GetFrameHeightWithSpacing() * 6.0f,
               ImGui::GetContentRegionAvail().y - detail_reserve);
  const std::string_view item_query = absl::StripAsciiWhitespace(item_search_);
  if (ImGui::BeginTable("##items", 5,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_Resizable,
                        ImVec2(0, table_height))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Item"), "item").c_str(),
                            ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Step"), "step").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn(
        gui::ColumnLabel(tr("Category"), "category").c_str(),
        ImGuiTableColumnFlags_WidthFixed, 80);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Status"), "status").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, 90);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Where"), "where").c_str(),
                            ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < items.size(); ++i) {
      const auto& item = items[i];
      if (items_at_step_only_ && !step_id.empty() && item.step != step_id) {
        continue;
      }
      if (!item_query.empty() &&
          !absl::StrContainsIgnoreCase(item.name, item_query) &&
          !absl::StrContainsIgnoreCase(item.category, item_query) &&
          !absl::StrContainsIgnoreCase(item.status, item_query) &&
          !absl::StrContainsIgnoreCase(item.where, item_query)) {
        continue;
      }
      gui::IdScope row_id(static_cast<int>(i));
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      if (ImGui::Selectable(item.name.c_str(),
                            selected_item_ == static_cast<int>(i),
                            ImGuiSelectableFlags_SpanAllColumns)) {
        selected_item_ = static_cast<int>(i);
      }
      ImGui::TableNextColumn();
      const int step_index = plan_->FindStep(item.step);
      ImGui::TextUnformatted(
          step_index >= 0 ? StepLabel(plan_->route_steps[step_index]).c_str()
                          : item.step.c_str());
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(item.category.c_str());
      ImGui::TableNextColumn();
      gui::ColoredText(item.status.c_str(), StatusColor(item.status));
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(item.where.c_str());
    }
    ImGui::EndTable();
  }

  if (selected_item_ < 0 || selected_item_ >= static_cast<int>(items.size())) {
    return;
  }
  auto& item = items[selected_item_];
  ImGui::SeparatorText(item.name.c_str());
  gui::IdScope item_detail_id("item_detail");
  gui::ItemWidthScope field_width(-ImGui::CalcTextSize("Category").x -
                                  ImGui::GetStyle().ItemInnerSpacing.x * 2.0f);
  if (ImGui::InputText("Name", &item.name)) {
    MarkDirty();
  }
  if (ImGui::BeginCombo("Step", item.step.c_str())) {
    for (const auto& step : plan_->route_steps) {
      if (ImGui::Selectable(
              absl::StrFormat("%s  %s", StepLabel(step), step.title).c_str(),
              item.step == step.id)) {
        item.step = step.id;
        MarkDirty();
      }
    }
    ImGui::EndCombo();
  }
  if (ImGui::InputText("Category", &item.category)) {
    MarkDirty();
  }
  if (StatusCombo("Status", &item.status, kItemStatuses)) {
    MarkDirty();
  }
  if (ImGui::Checkbox("Required", &item.required)) {
    MarkDirty();
  }
  if (ImGui::InputText("Where", &item.where)) {
    MarkDirty();
  }
  if (ImGui::InputTextMultiline("##item_note", &item.note,
                                ImVec2(-1, ImGui::GetTextLineHeight() * 3))) {
    MarkDirty();
  }
  DrawAgentObservation("item:" + item.id);
  for (const auto& need : item.needs) {
    const int step_index = plan_->FindStep(need.step);
    ImGui::BulletText("Needed at %s: %s",
                      step_index >= 0
                          ? StepLabel(plan_->route_steps[step_index]).c_str()
                          : need.step.c_str(),
                      need.what.c_str());
  }
  if (ImGui::SmallButton(ICON_MD_DELETE " Remove item")) {
    RequestRemoval(RemovalKind::kItem, item.id,
                   absl::StrFormat("item \"%s\" (Id %s)", item.name, item.id));
    ImGui::OpenPopup(kRemoveConfirmPopupId);
  }
  DrawRemovalConfirm();
}

void PlanningEditor::DrawAgentStatus() {
  const core::PlanJson* section = core::FindPlanAgentStatus(*plan_);
  if (section == nullptr) {
    return;
  }
  ImGui::SeparatorText(ICON_MD_SMART_TOY " Agent status");
  const auto observations = section->find("observations");
  const size_t count =
      observations != section->end() && observations->is_object()
          ? observations->size()
          : 0;
  ImGui::TextDisabled("%zu observations, updated %s by %s", count,
                      JsonString(*section, "updated_utc", "-").c_str(),
                      JsonString(*section, "agent", "-").c_str());
  const auto orphans = core::OrphanedPlanAgentObservations(*plan_);
  if (!orphans.empty()) {
    gui::ColoredTextF(gui::GetWarningColor(),
                      "%zu observations name entries no longer in the plan: %s",
                      orphans.size(), absl::StrJoin(orphans, ", ").c_str());
  }
  if (count == 0 ||
      !ImGui::TreeNode("##agent_observations", "Observations (%zu)", count)) {
    return;
  }
  for (auto it = observations->begin(); it != observations->end(); ++it) {
    ImGui::BulletText("%s", it.key().c_str());
    const std::string state = JsonString(it.value(), "state", "");
    if (!state.empty()) {
      ImGui::SameLine();
      gui::ColoredText(state.c_str(), gui::GetInfoColor());
    }
  }
  ImGui::TreePop();
}

void PlanningEditor::DrawAgentObservation(const std::string& key) {
  const core::PlanJson* obs = core::FindPlanAgentObservation(*plan_, key);
  if (obs == nullptr) {
    return;
  }
  gui::IdScope obs_id(key.c_str());
  ImGui::SeparatorText(ICON_MD_SMART_TOY " Agent status");
  const std::string state = JsonString(*obs, "state", "");
  if (!state.empty()) {
    gui::ColoredText(state.c_str(), gui::GetInfoColor());
  }
  for (const char* field : {"summary", "next"}) {
    const std::string text = JsonString(*obs, field, "");
    if (!text.empty()) {
      ImGui::TextWrapped("%s", text.c_str());
    }
  }
  if (auto evidence = obs->find("evidence");
      evidence != obs->end() && evidence->is_array()) {
    for (const auto& entry : *evidence) {
      if (entry.is_string()) {
        ImGui::BulletText("%s", entry.get<std::string>().c_str());
      }
    }
  }
  if (auto prs = obs->find("prs"); prs != obs->end() && prs->is_array()) {
    std::vector<std::string> labels;
    for (const auto& pr : *prs) {
      labels.push_back(pr.is_string() ? pr.get<std::string>()
                                      : "#" + pr.dump());
    }
    ImGui::TextDisabled("PRs: %s", absl::StrJoin(labels, ", ").c_str());
  }
  ImGui::TextDisabled(
      "%s %s - read-only; agents update this, your notes stay "
      "yours",
      JsonString(*obs, "agent", "").c_str(),
      JsonString(*obs, "observed_utc", "").c_str());
}

void PlanningEditor::DrawTargets(const std::vector<std::string>& targets,
                                 const char* id) {
  if (targets.empty()) {
    return;
  }
  gui::IdScope targets_id(id);
  for (size_t i = 0; i < targets.size(); ++i) {
    if (i > 0) {
      ImGui::SameLine();
    }
    gui::IdScope item_id(static_cast<int>(i));
    const core::PlanTarget legacy_target = core::PlanTarget::Parse(targets[i]);
    const ResolvedWorkflowTarget workflow_target =
        ResolveWorkflowTarget(targets[i]);
    const bool clickable = legacy_target.NumericId() >= 0 ||
                           workflow_target.kind != WorkflowTargetKind::kUnknown;
    if (clickable) {
      if (ImGui::SmallButton(targets[i].c_str())) {
        OpenTarget(targets[i]);
      }
      if (ImGui::IsItemHovered() &&
          ShouldShowHoverDetails(show_hover_details_)) {
        ImGui::SetTooltip("Open target: %s", targets[i].c_str());
      }
    } else {
      ImGui::TextDisabled("%s", targets[i].c_str());
    }
  }
}

void PlanningEditor::OpenTarget(const std::string& text) {
  EnsureCustomGfxCatalogFresh();
  const core::HackManifest* manifest =
      (project() != nullptr && project()->hack_manifest.loaded())
          ? &project()->hack_manifest
          : nullptr;
  const core::CustomGfxManifest* custom_gfx =
      custom_gfx_cache_.has_value() ? &(*custom_gfx_cache_) : nullptr;
  const WorkflowJumpResult result = DispatchWorkflowTargetJump(
      text, ContentRegistry::Context::event_bus(), dependencies_.session_id,
      manifest, custom_gfx);
  if (!result.warning.empty() && dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(result.warning, ToastType::kWarning);
  }
}

void PlanningEditor::EnsureCustomGfxCatalogFresh() {
  const std::string current_project_path = project() ? project()->filepath : "";
  if (custom_gfx_cache_attempted_ &&
      current_project_path == custom_gfx_cache_project_) {
    return;
  }
  custom_gfx_cache_project_ = current_project_path;
  custom_gfx_cache_attempted_ = true;
  custom_gfx_cache_.reset();
  if (project() != nullptr && project()->project_opened()) {
    auto loaded = core::CustomGfxManifest::Load(*project());
    if (loaded.ok()) {
      custom_gfx_cache_ = std::move(*loaded);
    }
  }
}

absl::Status PlanningEditor::RefreshOpsSnapshot() {
  ops_snapshot_dirty_ = false;
  ops_load_error_.clear();
  if (!project() || project()->filepath.empty()) {
    ops_snapshot_.reset();
    ops_snapshot_project_path_.clear();
    return absl::OkStatus();
  }
  auto loaded = core::LoadPlanningOpsSnapshot(*project());
  if (!loaded.ok()) {
    ops_load_error_ = std::string(loaded.status().message());
    ops_snapshot_.reset();
    return loaded.status();
  }
  ops_snapshot_project_path_ = project()->filepath;
  ops_snapshot_ = std::move(*loaded);
  return absl::OkStatus();
}

void PlanningEditor::EnsureOpsSnapshotFresh() {
  const std::string current_project_path = project() ? project()->filepath : "";
  if (ops_snapshot_dirty_ || !ops_snapshot_.has_value() ||
      current_project_path != ops_snapshot_project_path_) {
    (void)RefreshOpsSnapshot();
  }
}

void PlanningEditor::AskAgentAboutQueueItem(
    const core::PlanningQueueItem& item) {
  auto* bus = ContentRegistry::Context::event_bus();
  if (!bus) {
    return;
  }
  std::string title = item.id.empty()
                          ? item.title
                          : absl::StrFormat("%s: %s", item.id, item.title);
  std::string context =
      absl::StrFormat("Queue item: %s\nStatus: %s\n", title,
                      item.status.empty() ? "-" : item.status);
  if (!item.owner.empty()) {
    context += "Owner: " + item.owner + "\n";
  }
  if (!item.source.empty()) {
    context += "Source: " + item.source + "\n";
  }
  if (!item.decision.empty()) {
    context += "Decision: " + item.decision + "\n";
  }
  if (!item.targets.empty()) {
    context += "Targets: " + JoinTargets(item.targets) + "\n";
  }
  const std::string prompt = absl::StrFormat(
      "Inspect queue item '%s' and suggest read-only verification steps or "
      "z3ed commands to advance it safely.",
      title);
  bus->Publish(AgentPromptSeedRequestEvent::Create(
      std::move(title), std::move(context), prompt, /*open=*/true,
      dependencies_.session_id));
}

void PlanningEditor::OpenAgentWindow(const std::string& window_id) {
  if (!dependencies_.window_manager) {
    return;
  }
  auto* wm = dependencies_.window_manager;
  const size_t sid = wm->GetActiveSessionId();
  if (wm->GetWindowContent(sid, window_id) == nullptr) {
    wm->RegisterRegistryWindowContentsForSession(sid);
  }
  wm->OpenWindow(sid, window_id);
  if (const auto* desc = wm->GetWindowDescriptor(sid, window_id);
      desc != nullptr && desc->category != wm->GetActiveCategory()) {
    wm->SetWindowPinned(sid, window_id, true);
  }
}

void PlanningEditor::DrawOpsLocksBanner(
    const core::PlanningOpsSnapshot& snapshot) {
  const bool has_editor_lock =
      snapshot.editor_lock.has_value() && snapshot.editor_lock->exists;
  if (!has_editor_lock && snapshot.locks.empty()) {
    ImGui::TextDisabled(ICON_MD_LOCK_OPEN " No active locks recorded");
    return;
  }

  ImGui::SeparatorText(ICON_MD_LOCK " Active Locks");
  if (has_editor_lock) {
    const auto& lock = *snapshot.editor_lock;
    if (lock.is_live) {
      gui::ColoredTextF(
          gui::GetWarningColor(),
          ICON_MD_LOCK " ROM editor lock active: %s (pid %ld%s%s)",
          lock.owner.empty() ? "unknown" : lock.owner.c_str(), lock.pid,
          lock.since.empty() ? "" : ", since ", lock.since.c_str());
    } else if (!lock.parse_ok) {
      gui::ColoredTextF(gui::GetErrorColor(),
                        ICON_MD_WARNING " Editor lock unreadable: %s",
                        lock.error.c_str());
    } else {
      ImGui::TextDisabled(ICON_MD_LOCK_OPEN
                          " Stale editor lock on disk (%s, pid %ld)",
                          lock.owner.c_str(), lock.pid);
    }
    if (!lock.description.empty()) {
      ImGui::TextDisabled("  %s", lock.description.c_str());
    }
  }

  for (size_t i = 0; i < snapshot.locks.size(); ++i) {
    const auto& entry = snapshot.locks[i];
    const ImVec4 color =
        entry.is_blocking ? gui::GetWarningColor() : gui::GetInfoColor();
    gui::ColoredTextF(color, "%s [%s] %s%s%s",
                      entry.is_blocking ? ICON_MD_LOCK : ICON_MD_INFO,
                      entry.section.empty() ? "Lock" : entry.section.c_str(),
                      entry.owner.empty() ? "" : entry.owner.c_str(),
                      entry.owner.empty() ? "" : ": ", entry.summary.c_str());
  }
}

void PlanningEditor::DrawOpsQueueTable(
    const core::PlanningOpsSnapshot& snapshot) {
  ImGui::SeparatorText(absl::StrFormat(ICON_MD_ASSIGNMENT " Work Queue (%zu)",
                                       snapshot.queue_items.size())
                           .c_str());
  if (snapshot.queue_path.empty()) {
    ImGui::TextDisabled(
        "Set [planning] queue_file= in the project file to inspect a Markdown "
        "work queue.");
    return;
  }

  int open_count = 0;
  int in_progress_count = 0;
  int ready_count = 0;
  int held_count = 0;
  for (const auto& item : snapshot.queue_items) {
    if (item.normalized_status == "open") {
      ++open_count;
    } else if (item.normalized_status == "in_progress") {
      ++in_progress_count;
    } else if (item.normalized_status == "ready") {
      ++ready_count;
    } else if (item.normalized_status == "held" ||
               item.normalized_status == "blocked") {
      ++held_count;
    }
  }

  struct FilterChip {
    PlanningQueueFilter filter;
    const char* label;
    int count;
  };
  const FilterChip chips[] = {
      {PlanningQueueFilter::kOpen, "Open", open_count},
      {PlanningQueueFilter::kInProgress, "In Progress", in_progress_count},
      {PlanningQueueFilter::kReady, "Ready", ready_count},
      {PlanningQueueFilter::kHeld, "Held", held_count},
      {PlanningQueueFilter::kAll, "All",
       static_cast<int>(snapshot.queue_items.size())},
  };
  for (size_t i = 0; i < std::size(chips); ++i) {
    if (i > 0) {
      ImGui::SameLine();
    }
    const bool active = ops_queue_filter_ == chips[i].filter;
    std::optional<gui::StyleColorGuard> active_guard;
    if (active) {
      active_guard.emplace(ImGuiCol_Button,
                           ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    }
    const std::string label =
        absl::StrFormat("%s (%d)", chips[i].label, chips[i].count);
    if (ImGui::SmallButton(label.c_str())) {
      ops_queue_filter_ = chips[i].filter;
    }
  }

  ImGui::SetNextItemWidth(
      ops_queue_search_.empty()
          ? -1.0f
          : std::max(120.0f, ImGui::GetContentRegionAvail().x -
                                 ImGui::GetFrameHeightWithSpacing()));
  ImGui::InputTextWithHint("##ops_queue_search",
                           ICON_MD_SEARCH
                           " Search queue ID, title, owner, target...",
                           &ops_queue_search_);
  if (!ops_queue_search_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearOpsQueueSearch",
                                ImGui::GetFrameHeight())) {
      ops_queue_search_.clear();
    }
  }

  const std::vector<int> visible = FilterPlanningQueueItems(
      snapshot.queue_items, ops_queue_filter_, ops_queue_search_);
  if (visible.empty()) {
    gui::DrawEmptyState(
        {ICON_MD_FILTER_ALT_OFF, "No queue rows match this filter",
         "Adjust status chip or clear search text to see all work items.",
         "Reset filters",
         [this]() {
           ops_queue_filter_ = PlanningQueueFilter::kAll;
           ops_queue_search_.clear();
         },
         true});
    return;
  }

  if (ImGui::BeginTable("##ops_queue_table", 6,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_Resizable,
                        ImVec2(0.0f, 220.0f))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("ID"), "id").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, 72.0f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Work"), "work").c_str(),
                            ImGuiTableColumnFlags_WidthStretch, 0.44f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Owner"), "owner").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, 92.0f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Status"), "status").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, 96.0f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Targets"), "targets").c_str(),
                            ImGuiTableColumnFlags_WidthStretch, 0.28f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Actions"), "actions").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, 88.0f);
    ImGui::TableHeadersRow();

    for (int index : visible) {
      const auto& item = snapshot.queue_items[static_cast<size_t>(index)];
      gui::IdScope row_id(index);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(item.id.c_str());

      ImGui::TableNextColumn();
      ImGui::TextWrapped("%s", item.title.c_str());

      ImGui::TableNextColumn();
      ImGui::TextUnformatted(item.owner.empty() ? "-" : item.owner.c_str());

      ImGui::TableNextColumn();
      gui::ColoredText(item.status.empty() ? "-" : item.status.c_str(),
                       QueueStatusColor(item.normalized_status));

      ImGui::TableNextColumn();
      DrawTargets(item.targets, "queue_target");

      ImGui::TableNextColumn();
      if (ImGui::SmallButton(ICON_MD_SMART_TOY " Ask")) {
        AskAgentAboutQueueItem(item);
      }
      if (ImGui::IsItemHovered() &&
          ShouldShowHoverDetails(show_hover_details_)) {
        ImGui::SetTooltip("Seed Agent Runner with this queue item");
      }
    }
    ImGui::EndTable();
  }
}

void PlanningEditor::DrawOpsReviewPulse(
    const core::PlanningOpsSnapshot& snapshot) {
  ImGui::SeparatorText(ICON_MD_RATE_REVIEW " Review & Proposal Pulse");
  int waiting_boards = 0;
  for (const auto& board : snapshot.review_boards) {
    if (board.waiting_on_user) {
      ++waiting_boards;
    }
  }
  int waiting_proposals = 0;
  for (const auto& prop : snapshot.proposals) {
    if (prop.waiting_on_user) {
      ++waiting_proposals;
    }
  }

  gui::ColoredTextF(
      waiting_boards > 0 ? gui::GetWarningColor() : gui::GetSuccessColor(),
      "%d waiting review boards (%zu total)", waiting_boards,
      snapshot.review_boards.size());
  ImGui::SameLine();
  ImGui::TextDisabled("|  %d waiting proposals (%zu total)", waiting_proposals,
                      snapshot.proposals.size());

  if (!snapshot.checkpoints_path.empty() ||
      !snapshot.expectations_path.empty()) {
    ImGui::TextDisabled("Checkpoints: %d  |  Expectations: %d",
                        snapshot.checkpoints_count,
                        snapshot.expectations_count);
  }

  if (ImGui::SmallButton(ICON_MD_INBOX " Open Agent Desk")) {
    OpenAgentWindow("agent.desk");
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_RATE_REVIEW " Open Review Boards")) {
    OpenAgentWindow("agent.review_boards");
  }
}

void PlanningEditor::DrawOpsPlanHealth(
    const core::PlanningOpsSnapshot& snapshot) {
  ImGui::SeparatorText(ICON_MD_VERIFIED " Plan Health");
  const auto& val = snapshot.validation;
  if (val.ok() && val.warning_count == 0) {
    gui::ColoredText(ICON_MD_CHECK_CIRCLE " Healthy (0 errors, 0 warnings)",
                     gui::GetSuccessColor());
  } else {
    gui::ColoredTextF(
        val.error_count > 0 ? gui::GetErrorColor() : gui::GetWarningColor(),
        ICON_MD_WARNING " %d error(s), %d warning(s)", val.error_count,
        val.warning_count);
    if (ImGui::TreeNode("##ops_plan_issues", "Diagnostics (%zu)",
                        val.issues.size())) {
      for (size_t i = 0; i < val.issues.size(); ++i) {
        const auto& issue = val.issues[i];
        gui::IdScope issue_id(static_cast<int>(i));
        const ImVec4 col = issue.severity == "error" ? gui::GetErrorColor()
                                                     : gui::GetWarningColor();
        gui::ColoredTextF(col, "[%s/%s] %s: %s", issue.severity.c_str(),
                          issue.code.c_str(), issue.target.c_str(),
                          issue.message.c_str());
      }
      ImGui::TreePop();
    }
  }
  if (!snapshot.load_warnings.empty() &&
      ImGui::TreeNode("##ops_load_warnings", "Load warnings (%zu)",
                      snapshot.load_warnings.size())) {
    for (const auto& warning : snapshot.load_warnings) {
      gui::ColoredTextF(gui::GetWarningColor(), "%s", warning.c_str());
    }
    ImGui::TreePop();
  }
}

void PlanningEditor::DrawOpsCatalogAndAssets() {
  if (!ImGui::CollapsingHeader(ICON_MD_COLLECTIONS_BOOKMARK
                               " Graphics Catalog & Custom Sheets")) {
    return;
  }
  EnsureCustomGfxCatalogFresh();
  if (!ops_catalog_loaded_) {
    ops_catalog_loaded_ = true;
    const auto bundled =
        AssetLoader::FindAssetFile("graphics/catalog/minish/catalog.json");
    if (bundled.ok()) {
      auto sources_or = LoadCatalogSheetSources(bundled->string());
      if (sources_or.ok()) {
        ops_catalog_sources_ = std::move(*sources_or);
      }
    }
  }

  if (ImGui::SmallButton(ICON_MD_COLLECTIONS_BOOKMARK " Open Sheet Browser")) {
    RequestCatalogTileBrowserFocus(
        {ops_catalog_search_, "", std::nullopt, false, ""});
    OpenWorkflowPanel("graphics.sheet_browser_v2");
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_COLLECTIONS " Open Project Assets")) {
    OpenWorkflowPanel("graphics.project_assets");
  }

  ImGui::SetNextItemWidth(
      ops_catalog_search_.empty()
          ? -1.0f
          : std::max(120.0f, ImGui::GetContentRegionAvail().x -
                                 ImGui::GetFrameHeightWithSpacing()));
  ImGui::InputTextWithHint("##ops_catalog_search",
                           ICON_MD_SEARCH
                           " Filter custom GFX assets and catalog entries...",
                           &ops_catalog_search_);
  if (!ops_catalog_search_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearOpsCatalogSearch",
                                ImGui::GetFrameHeight())) {
      ops_catalog_search_.clear();
    }
  }

  const auto matches_query = [this](const std::string& haystack) {
    if (ops_catalog_search_.empty()) {
      return true;
    }
    return absl::StrContains(absl::AsciiStrToLower(haystack),
                             absl::AsciiStrToLower(ops_catalog_search_));
  };

  if (custom_gfx_cache_.has_value() && !custom_gfx_cache_->assets.empty()) {
    ImGui::TextDisabled("Custom GFX Manifest (%zu assets)",
                        custom_gfx_cache_->assets.size());
    int shown_custom = 0;
    for (size_t i = 0; i < custom_gfx_cache_->assets.size(); ++i) {
      const auto& asset = custom_gfx_cache_->assets[i];
      if (!matches_query(asset.id + " " + asset.label + " " + asset.category)) {
        continue;
      }
      ++shown_custom;
      gui::IdScope cg_scope(static_cast<int>(i));
      const std::string depth = std::to_string(asset.bpp) + "bpp";
      gui::StatusBadge(depth.c_str(), gui::ButtonType::Info);
      ImGui::SameLine();
      ImGui::Text("%s (%s)",
                  asset.label.empty() ? asset.id.c_str() : asset.label.c_str(),
                  asset.id.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton("Browse##cg_browse")) {
        if (auto* bus = ContentRegistry::Context::event_bus()) {
          bus->Publish(JumpToCustomSheetRequestEvent::Create(
              asset.id, std::nullopt, false, dependencies_.session_id));
        }
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("Pixel Edit##cg_edit")) {
        if (auto* bus = ContentRegistry::Context::event_bus()) {
          bus->Publish(JumpToCustomSheetRequestEvent::Create(
              asset.id, std::nullopt, true, dependencies_.session_id));
        }
      }
    }
    if (shown_custom == 0) {
      gui::DrawEmptyState({ICON_MD_FILTER_ALT_OFF, "No custom GFX matches",
                           "No manifest assets match the search text.", nullptr,
                           nullptr, true});
    }
  } else {
    gui::DrawEmptyState(
        {ICON_MD_LAYERS, "No Custom GFX Manifest Loaded",
         "Add Data/graphics/yaze_editable_manifest.json or link it in project "
         "settings to edit custom sheets directly.",
         nullptr, nullptr, true});
  }

  if (!ops_catalog_sources_.empty()) {
    std::vector<const CatalogSheetSource*> matches;
    for (const auto& source : ops_catalog_sources_) {
      if (source.page != 0) {
        continue;
      }
      const std::string key =
          source.asset_id.empty() ? source.id : source.asset_id;
      const std::string label =
          source.name.empty() ? source.title : source.name;
      if (matches_query(key + " " + label + " " + source.group + " " +
                        source.category)) {
        matches.push_back(&source);
      }
    }
    ImGui::TextDisabled("Bundled Art Catalog (%zu matching)", matches.size());
    constexpr size_t kMaxInlineCatalogRows = 25;
    for (size_t i = 0; i < std::min(matches.size(), kMaxInlineCatalogRows);
         ++i) {
      const auto* source = matches[i];
      gui::IdScope cat_scope(static_cast<int>(i));
      const std::string& label =
          source->name.empty() ? source->title : source->name;
      const std::string& target_id =
          source->asset_id.empty() ? source->id : source->asset_id;
      gui::StatusBadge((std::to_string(source->bpp) + "bpp").c_str(),
                       gui::ButtonType::Default);
      ImGui::SameLine();
      gui::StatusBadge(source->resources_bound ? "Bound" : "Unbound",
                       source->resources_bound ? gui::ButtonType::Success
                                               : gui::ButtonType::Warning);
      ImGui::SameLine();
      ImGui::Text("%s [%s]", label.c_str(), source->category.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton("Catalog##open_cat_entry")) {
        RequestCatalogTileBrowserFocus(
            {ops_catalog_search_, target_id, source->resource_kind, false, ""});
        OpenWorkflowPanel("graphics.sheet_browser_v2");
      }
    }
    if (matches.empty()) {
      gui::DrawEmptyState(
          {ICON_MD_FILTER_ALT_OFF, "No catalog matches",
           "Clear the search filter or browse in Sheet Browser.", nullptr,
           nullptr, true});
    }
  }
}

void PlanningEditor::DrawOps() {
  (void)SyncWithProject();
  if (!project() || project()->filepath.empty()) {
    gui::EmptyStateOptions empty = gui::EmptyNoProject();
    empty.detail =
        "Open a .yaze project to view its work queue, active locks, review "
        "pulse, graphics catalog, and plan health.";
    gui::DrawEmptyState(empty);
    return;
  }

  EnsureOpsSnapshotFresh();

  DrawWorkflowPanelStrip("planning.ops");
  DrawHoverDetailsToggle(&show_hover_details_, "##PlanningOpsHover");
  ImGui::Separator();

  ImGui::TextDisabled("%s", project()->filepath.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Refresh")) {
    custom_gfx_cache_attempted_ = false;
    (void)RefreshOpsSnapshot();
  }

  if (!ops_load_error_.empty()) {
    gui::ColoredTextF(gui::GetErrorColor(), "%s", ops_load_error_.c_str());
    return;
  }
  if (!ops_snapshot_.has_value()) {
    return;
  }

  const auto& snapshot = *ops_snapshot_;
  DrawOpsLocksBanner(snapshot);
  DrawOpsQueueTable(snapshot);
  DrawOpsReviewPulse(snapshot);
  DrawOpsPlanHealth(snapshot);
  DrawOpsCatalogAndAssets();
}

}  // namespace yaze::editor
