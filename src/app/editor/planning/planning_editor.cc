#include "app/editor/planning/planning_editor.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/catalog_tile_browser.h"
#include "app/editor/graphics/graphics_association_links.h"
#include "app/editor/oracle/oracle_atlas_bridge.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/editor/oracle/panels/apothecary_panel.h"
#include "app/editor/oracle/planning_board_data.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/platform/asset_loader.h"
#include "core/project.h"
#include "core/project_plan_agent.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/i18n/tr.h"
#include "util/platform_paths.h"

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
  bool IsVisibleByDefault() const override {
    return id_ == "planning.overview";
  }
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

float EmSize() {
  return std::max(ImGui::GetFontSize(), 1.0f);
}

float ButtonWidth(const char* label) {
  const float em = EmSize();
  return ImGui::CalcTextSize(label, nullptr, true).x + em * 1.15f;
}

bool CanFitSameLine(float next_width, float spacing = -1.0f) {
  const float sp = spacing >= 0.0f ? spacing : ImGui::GetStyle().ItemSpacing.x;
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  return ImGui::GetItemRectMax().x + sp + next_width <= right;
}

void SameLineIfFits(float next_width, float spacing = -1.0f) {
  if (!CanFitSameLine(next_width, spacing)) {
    return;
  }
  if (spacing >= 0.0f) {
    ImGui::SameLine(0.0f, spacing);
  } else {
    ImGui::SameLine();
  }
}

bool CompactButton(const char* label) {
  const float em = EmSize();
  gui::StyleVarGuard vars({
      {ImGuiStyleVar_FramePadding, ImVec2(em * 0.55f, em * 0.24f)},
      {ImGuiStyleVar_FrameRounding, em * 0.32f},
  });
  return ImGui::Button(label);
}

bool ChipButton(const char* label, bool active, const ImVec4& tint) {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 bg = gui::ConvertColorToImVec4(theme.background);
  const ImVec4 surface = gui::ConvertColorToImVec4(theme.surface);
  const ImVec4 fill = {tint.x, tint.y, tint.z, active ? tint.w : 0.16f};
  const ImVec4 composite = active ? fill : gui::CompositeColor(fill, surface);
  gui::StyleColorGuard colors({
      {ImGuiCol_Button, active ? fill : surface},
      {ImGuiCol_ButtonHovered,
       {tint.x, tint.y, tint.z, active ? 0.92f : 0.30f}},
      {ImGuiCol_ButtonActive, tint},
      {ImGuiCol_Border, {tint.x, tint.y, tint.z, 0.65f}},
      {ImGuiCol_Text, gui::TextColorForFill(composite, text_primary, bg)},
  });
  gui::StyleVarGuard vars({
      {ImGuiStyleVar_FramePadding, ImVec2(em * 0.58f, em * 0.24f)},
      {ImGuiStyleVar_FrameRounding, em * 0.38f},
      {ImGuiStyleVar_FrameBorderSize, 1.0f},
  });
  return ImGui::Button(label);
}

void DrawPillBadge(const char* text, const ImVec4& accent, bool solid = false) {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 bg = gui::ConvertColorToImVec4(theme.background);
  const ImVec4 fill = {accent.x, accent.y, accent.z, solid ? 0.92f : 0.20f};
  const ImVec4 composite = gui::CompositeColor(fill, bg);
  const ImVec4 fg = gui::TextColorForFill(composite, text_primary, bg);

  const ImVec2 ts = ImGui::CalcTextSize(text, nullptr, true);
  const float pad_x = em * 0.50f;
  const float pad_y = em * 0.18f;
  const ImVec2 size(ts.x + pad_x * 2.0f, ts.y + pad_y * 2.0f);
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  ImGui::Dummy(size);
  if (ImGui::IsRectVisible(p0, ImVec2(p0.x + size.x, p0.y + size.y))) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float rounding = em * 0.45f;
    draw->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y),
                        ImGui::ColorConvertFloat4ToU32(fill), rounding);
    draw->AddRect(
        p0, ImVec2(p0.x + size.x, p0.y + size.y),
        ImGui::ColorConvertFloat4ToU32({accent.x, accent.y, accent.z, 0.65f}),
        rounding, 1.0f);
    draw->AddText(ImVec2(p0.x + pad_x, p0.y + pad_y),
                  ImGui::ColorConvertFloat4ToU32(fg), text);
  }
}

ImVec4 PillColorForButtonType(gui::ButtonType type) {
  switch (type) {
    case gui::ButtonType::Success:
      return gui::GetSuccessColor();
    case gui::ButtonType::Warning:
      return gui::GetWarningColor();
    case gui::ButtonType::Error:
      return gui::GetErrorColor();
    case gui::ButtonType::Info:
      return gui::GetInfoColor();
    default:
      return gui::ConvertColorToImVec4(
          gui::ThemeManager::Get().GetCurrentTheme().text_secondary);
  }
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
  CancelPendingRemoval();
  ClearReference();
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
  ClearReference();
  load_error_.clear();
  save_error_.clear();
  step_id_edit_for_.clear();
  step_id_error_.clear();
  CancelPendingRemoval();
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
  CancelPendingRemoval();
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

void PlanningEditor::DrawPlanningNavigation() {
  // Overview, Route and Queue open directly from the quick navigation bar
  // above the header; this popup lists every planning destination.
  SameLineIfFits(ButtonWidth("Tools"));
  if (CompactButton("Tools")) {
    ImGui::OpenPopup("##planning_panels_popup");
  }
  if (!ImGui::BeginPopup("##planning_panels_popup")) {
    return;
  }
  struct PanelItem {
    const char* icon;
    const char* label;
    const char* window_id;
  };
  static constexpr PanelItem kPanels[] = {
      {ICON_MD_DASHBOARD, "Plan Overview", "planning.overview"},
      {ICON_MD_ROUTE, "Route", "planning.route"},
      {ICON_MD_ASSIGNMENT, "Queue & Ops", "planning.ops"},
      {ICON_MD_RATE_REVIEW, "Review Boards", "agent.review_boards"},
      {ICON_MD_TIMELINE, "Item Progression", "oracle.item_progression"},
      {ICON_MD_PUBLIC, "World Atlas", "oracle.world_atlas"},
      {ICON_MD_SCIENCE, "Apothecary", "oracle.apothecary"},
      {ICON_MD_ACCOUNT_TREE, "Story Event Graph", "oracle.story_event_graph"},
      {ICON_MD_DASHBOARD, "Progression State", "oracle.progression_dashboard"},
      {ICON_MD_VERIFIED, "Hack Validation", "oracle.validation"},
      {ICON_MD_VIEW_MODULE, "Menu Inspector", "oracle.menu_inspector"},
      {ICON_MD_STICKY_NOTE_2, "Annotations", "oracle.annotations"},
      {ICON_MD_COLLECTIONS_BOOKMARK, "Sheet Browser",
       "graphics.sheet_browser_v2"},
      {ICON_MD_COLLECTIONS, "Project Assets", "graphics.project_assets"},
  };
  auto* wm = dependencies_.window_manager;
  if (wm) {
    const size_t sid = wm->GetActiveSessionId();
    if (ImGui::BeginTable("##planning_destinations", 2,
                          ImGuiTableFlags_SizingFixedFit)) {
      for (const auto& panel : kPanels) {
        gui::IdScope row(panel.window_id);
        ImGui::TableNextColumn();
        const std::string label =
            absl::StrFormat("%s %s", panel.icon, panel.label);
        if (ImGui::Selectable(label.c_str())) {
          if (std::string_view(panel.window_id) ==
              "graphics.sheet_browser_v2") {
            RequestCatalogTileBrowserFocus({});
          }
          OpenAgentWindow(panel.window_id);
        }
        ImGui::TableNextColumn();
        const bool detached = wm->IsWindowPoppedOut(sid, panel.window_id);
        if (gui::CenteredIconButton(
                detached ? ICON_MD_TAB : ICON_MD_OPEN_IN_NEW,
                ImGui::GetFrameHeight())) {
          if (detached) {
            wm->DockWindowToMain(sid, panel.window_id);
          } else {
            OpenOrPopOutBoardWindow(panel.window_id, true);
          }
          ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemTooltip("%s",
                              detached ? "Dock in main window" : "Pop out");
      }
      ImGui::EndTable();
    }
  }
  ImGui::EndPopup();
}

bool PlanningEditor::IsLiveRomActive() const {
  const Rom* active_rom = rom() ? rom() : ContentRegistry::Context::rom();
  return active_rom && active_rom->is_loaded() && board_snapshot_ &&
         board_snapshot_->rom_reconciled;
}

void PlanningEditor::DrawQuickNavBar(std::string_view current_id) {
  struct QuickNavItem {
    const char* icon;
    const char* label;
    const char* window_id;
    const char* tooltip;
  };
  static constexpr QuickNavItem kNavItems[] = {
      {ICON_MD_DASHBOARD, "Overview", "planning.overview",
       "Plan goal, milestones, decisions, and pending targets"},
      {ICON_MD_ROUTE, "Route", "planning.route",
       "Edit route steps, targets, and progression items"},
      {ICON_MD_ASSIGNMENT, "Ops", "planning.ops",
       "View work queue, locks, review pulse, and custom GFX catalog"},
      {ICON_MD_PUBLIC, "World Atlas", "oracle.world_atlas",
       "Open World Atlas (live OW/UW maps & pins)"},
      {ICON_MD_TIMELINE, "Item Progression", "oracle.item_progression",
       "Open Item Progression (beats, quests, chest sync)"},
      {ICON_MD_SCIENCE, "Apothecary", "oracle.apothecary",
       "Open Apothecary (live 3BPP/4BPP sprite & item workbench)"},
  };

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);

  EnsureBoardSnapshotFresh();
  if (board_snapshot_ && !board_snapshot_->rom_scan_error.empty()) {
    gui::StatusBadge("ROM scan failed", gui::ButtonType::Warning);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("%s", board_snapshot_->rom_scan_error.c_str());
  } else if (IsLiveRomActive()) {
    gui::StatusBadge("Live ROM", gui::ButtonType::Success);
  } else {
    gui::StatusBadge("Board Cache", gui::ButtonType::Info);
  }

  for (const auto& item : kNavItems) {
    const std::string lbl = absl::StrFormat("%s %s", item.icon, item.label);
    SameLineIfFits(ButtonWidth(lbl.c_str()));
    const bool active = (current_id == item.window_id);
    if (ChipButton(lbl.c_str(), active, active ? accent_col : surface_col)) {
      OpenWorkflowPanel(item.window_id);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", item.tooltip);
    }
  }
  ImGui::Separator();
}

bool PlanningEditor::DrawPlanHeader(bool show_board_actions) {
  (void)SyncWithProject();
  if (show_board_actions) {
    EnsureOpsSnapshotFresh();
  }
  DrawQuickNavBar(show_board_actions ? "planning.overview" : "planning.route");
  if (!plan_) {
    DrawNoPlan();
    return false;
  }

  const float em = EmSize();
  {
    gui::DisabledScope save_disabled(!dirty_);
    if (CompactButton(ICON_MD_SAVE " Save")) {
      absl::Status status = Save();
      if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(
            status.ok() ? "Plan saved" : std::string(status.message()),
            status.ok() ? ToastType::kSuccess : ToastType::kError);
      }
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(dirty_ ? "Save plan changes to disk"
                             : "No unsaved plan edits");
  }

  SameLineIfFits(ButtonWidth(ICON_MD_UNDO " Revert"));
  {
    gui::DisabledScope revert_disabled(!dirty_);
    if (CompactButton(ICON_MD_UNDO " Revert")) {
      ImGui::OpenPopup("Discard plan edits?");
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(dirty_ ? "Discard unsaved edits and reload from disk"
                             : "No unsaved edits to revert");
  }

  SameLineIfFits(ButtonWidth(ICON_MD_REFRESH " Reload"));
  if (CompactButton(ICON_MD_REFRESH " Reload")) {
    if (dirty_) {
      ImGui::OpenPopup("Discard plan edits?");
    } else {
      board_snapshot_dirty_ = true;
      ops_snapshot_dirty_ = true;
      (void)Reload();
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Reload plan, planning board, and ROM data");
  }
  if (ImGui::BeginPopupModal("Discard plan edits?", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("Revert / Reload discards the unsaved plan edits.");
    if (ImGui::Button("Discard and reload")) {
      board_snapshot_dirty_ = true;
      ops_snapshot_dirty_ = true;
      (void)Reload(true);
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Keep editing")) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  const char* status_text =
      dirty_ ? ICON_MD_EDIT " Unsaved" : ICON_MD_CHECK " Saved";
  SameLineIfFits(ImGui::CalcTextSize(status_text).x + em * 1.1f);
  DrawPillBadge(status_text,
                dirty_ ? gui::GetModifiedColor() : gui::GetSuccessColor());

  SameLineIfFits(ImGui::GetFrameHeight());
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

  DrawPlanningNavigation();

  if (show_board_actions) {
    SameLineIfFits(ButtonWidth(ICON_MD_TUNE " View"));
    if (CompactButton(ICON_MD_TUNE " View##PlanViewOpts")) {
      ImGui::OpenPopup("##plan_view_opts");
    }
    if (ImGui::BeginPopup("##plan_view_opts")) {
      ImGui::Checkbox("Hover details (Alt)##PlanningOverviewHover",
                      &show_hover_details_);
      ImGui::EndPopup();
    }
  }

  if (!save_error_.empty()) {
    gui::ColoredTextF(gui::GetErrorColor(), "%s", save_error_.c_str());
  }

  if (show_board_actions) {
    int open_items_count = 0;
    for (const auto& item : plan_->route_items) {
      const std::string st = absl::AsciiStrToLower(item.status);
      if (st != "implemented" && st != "done" && st != "dropped") {
        ++open_items_count;
      }
    }
    int open_calls_count = 0;
    if (board_snapshot_) {
      for (const auto& e : board_snapshot_->entries) {
        if (e.is_open) {
          ++open_items_count;
        }
      }
      open_calls_count = static_cast<int>(board_snapshot_->open_calls.size());
    }
    const core::HackManifest* manifest =
        (project() != nullptr && project()->hack_manifest.loaded())
            ? &project()->hack_manifest
            : nullptr;
    const auto pending_targets = CollectPendingMapsAndRooms(
        board_snapshot_.get(), plan_ ? &(*plan_) : nullptr,
        ops_snapshot_ ? &(*ops_snapshot_) : nullptr, manifest);

    const std::string items_lbl =
        absl::StrFormat("Open Items: %d", open_items_count);
    DrawPillBadge(items_lbl.c_str(), open_items_count > 0
                                         ? gui::GetWarningColor()
                                         : gui::GetSuccessColor());

    const std::string calls_lbl =
        absl::StrFormat("Open Calls: %d", open_calls_count);
    SameLineIfFits(ImGui::CalcTextSize(calls_lbl.c_str()).x + em * 1.1f);
    DrawPillBadge(calls_lbl.c_str(), open_calls_count > 0
                                         ? gui::GetInfoColor()
                                         : gui::GetDisabledColor());

    const std::string pending_lbl = absl::StrFormat(
        ICON_MD_MAP " Pending Targets: %zu", pending_targets.size());
    SameLineIfFits(ButtonWidth(pending_lbl.c_str()));
    if (ChipButton(pending_lbl.c_str(), expand_pending_hub_,
                   pending_targets.empty() ? gui::GetSuccessColor()
                                           : gui::GetWarningColor())) {
      expand_pending_hub_ = !expand_pending_hub_;
    }
  }

  return plan_.has_value();
}

void PlanningEditor::DrawOverview() {
  if (!DrawPlanHeader(/*show_board_actions=*/true)) {
    return;
  }
  ImGui::Separator();
  if (!ImGui::BeginTabBar("##planning_sections",
                          ImGuiTabBarFlags_FittingPolicyScroll)) {
    return;
  }
  if (ImGui::BeginTabItem("Plan")) {
    if (!plan_->title.empty()) {
      gui::FontScope title_font(nullptr,
                                ImGui::GetStyle().FontSizeBase * 1.35f);
      ImGui::TextWrapped("%s", plan_->title.c_str());
    }
    if (!plan_->about.empty()) {
      ImGui::TextWrapped("%s", plan_->about.c_str());
    }
    DrawGoal();
    DrawMilestones();
    DrawRouteStrip();
    ImGui::EndTabItem();
  }
  if (ImGui::BeginTabItem("Decisions")) {
    DrawDecisionQueue();
    ImGui::EndTabItem();
  }
  if (ImGui::BeginTabItem("Reviews")) {
    DrawReviewWorkspace();
    ImGui::EndTabItem();
  }
  if (ImGui::BeginTabItem("References")) {
    DrawReferences();
    ImGui::EndTabItem();
  }
  const ImGuiTabItemFlags work_flags = expand_pending_hub_
                                           ? ImGuiTabItemFlags_SetSelected
                                           : ImGuiTabItemFlags_None;
  if (ImGui::BeginTabItem("Activity", nullptr, work_flags)) {
    const auto target = work_list_.Draw(
        plan_path_, project() ? project()->rom_metadata.expected_hash : "");
    if (!target.empty())
      OpenTarget(target);
    DrawPendingMapsAndRoomsHub();
    DrawAgentStatus();
    ImGui::EndTabItem();
  }
  ImGui::EndTabBar();
}

void PlanningEditor::DrawGoal() {
  auto& goal = plan_->goal;
  const float em = EmSize();
  ImGui::SeparatorText(ICON_MD_FLAG " Goal");
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  gui::StyleColorGuard card_colors(
      {{ImGuiCol_ChildBg, gui::ConvertColorToImVec4(theme.surface)},
       {ImGuiCol_Border, gui::ConvertColorToImVec4(theme.border)}});
  gui::StyleVarGuard card_vars(
      {{ImGuiStyleVar_ChildRounding, em * 0.45f},
       {ImGuiStyleVar_WindowPadding, ImVec2(em * 0.75f, em * 0.60f)}});
  if (!ImGui::BeginChild(
          "##goal_card", ImVec2(0.0f, 0.0f),
          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
    ImGui::EndChild();
    return;
  }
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
        const ImVec4 col = absl::StrContains(left, "past")
                               ? gui::GetErrorColor()
                               : gui::GetInfoColor();
        SameLineIfFits(ImGui::CalcTextSize(left.c_str()).x + em * 1.1f);
        DrawPillBadge(left.c_str(), col);
      }
    }
    if (!goal.detail.empty()) {
      ImGui::TextWrapped("%s", goal.detail.c_str());
    }
    if (CompactButton(ICON_MD_EDIT " Edit goal")) {
      editing_goal_ = true;
    }
    ImGui::EndChild();
    return;
  }

  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::InputTextWithHint("##goal_title", "What this push delivers",
                               &goal.title)) {
    MarkDirty();
  }
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, em * 9.5f));
  if (ImGui::InputTextWithHint("##goal_due", "YYYY-MM-DD", &goal.due)) {
    MarkDirty();
  }
  if (!left.empty()) {
    SameLineIfFits(ImGui::CalcTextSize(left.c_str()).x);
    ImGui::TextDisabled("%s", left.c_str());
  }
  if (ImGui::InputTextMultiline(
          "##goal_detail", &goal.detail,
          ImVec2(-1.0f, ImGui::GetTextLineHeight() * 4.5f))) {
    MarkDirty();
  }
  if (CompactButton(ICON_MD_CHECK " Done editing")) {
    editing_goal_ = false;
  }
  ImGui::EndChild();
}

void PlanningEditor::DrawMilestones() {
  const float em = EmSize();
  ImGui::SeparatorText(ICON_MD_TIMELINE " Milestones");
  const std::string today = Today();
  const int now_index = MilestoneIndexForDate(*plan_, today);
  if (!plan_->milestones.empty() &&
      ImGui::BeginTable(
          "##milestone_view", 3,
          ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("milestone", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("dates", ImGuiTableColumnFlags_WidthFixed,
                            em * 9.5f);
    ImGui::TableSetupColumn("status", ImGuiTableColumnFlags_WidthFixed,
                            em * 6.5f);
    for (size_t i = 0; i < plan_->milestones.size(); ++i) {
      const auto& m = plan_->milestones[i];
      const bool is_now = static_cast<int>(i) == now_index;
      const bool done = m.status == "done";
      ImGui::TableNextRow();
      if (is_now) {
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1,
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
        ImGui::TextWrapped("%s", m.title.c_str());
      }
      if (is_now) {
        ImGui::SameLine();
        DrawPillBadge("now", gui::GetInfoColor());
      }
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%s - %s", ShortDate(m.start).c_str(),
                          ShortDate(m.end).c_str());
      ImGui::TableNextColumn();
      const bool stale_active =
          m.status == "active" && !m.end.empty() && m.end < today;
      if (stale_active) {
        gui::ColoredText(ICON_MD_WARNING " active", gui::GetWarningColor());
        if (ImGui::IsItemHovered() &&
            ShouldShowHoverDetails(show_hover_details_)) {
          ImGui::SetTooltip(
              "Still marked active, but ended %s.\nSet to done in Edit "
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
  if (!ImGui::TreeNode("##milestones", ICON_MD_EDIT " Edit milestones (%zu)",
                       plan_->milestones.size())) {
    return;
  }
  if (ImGui::BeginTable("##milestone_table", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn(
        gui::ColumnLabel(tr("Milestone"), "milestone").c_str(),
        ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Start"), "start").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, em * 7.5f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("End"), "end").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, em * 7.5f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Status"), "status").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, em * 8.5f);
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < plan_->milestones.size(); ++i) {
      auto& m = plan_->milestones[i];
      gui::IdScope row_id(static_cast<int>(i));
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputText("##title", &m.title)) {
        MarkDirty();
      }
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputText("##start", &m.start)) {
        MarkDirty();
      }
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputText("##end", &m.end)) {
        MarkDirty();
      }
      ImGui::TableNextColumn();
      ImGui::SetNextItemWidth(-1.0f);
      if (StatusCombo("##status", &m.status, kMilestoneStatuses)) {
        MarkDirty();
      }
    }
    ImGui::EndTable();
  }
  if (CompactButton(ICON_MD_ADD " Milestone")) {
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
  const float em = EmSize();
  ImGui::SeparatorText(ICON_MD_ROUTE " Route Progress");
  if (plan_->route_steps.empty()) {
    ImGui::TextDisabled("No route steps yet. Add them in the Route window.");
    return;
  }

  const auto groups = SummarizeRouteGroups(*plan_);
  const float label_width = em * 10.5f;
  const float count_width = em * 5.2f;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);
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
    const float bar_avail = ImGui::GetContentRegionAvail().x;
    if (bar_avail > label_width + count_width + em * 4.0f) {
      ImGui::SameLine(label_width);
      ImGui::TextDisabled("%zu steps", group.step_indices.size());
      ImGui::SameLine(label_width + count_width);
    }
    const float fraction =
        group.items_total > 0
            ? static_cast<float>(group.items_implemented) / group.items_total
            : 0.0f;
    const std::string overlay =
        group.items_total > 0
            ? absl::StrFormat("%d / %d items", group.items_implemented,
                              group.items_total)
            : std::string("no items");
    ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f), overlay.c_str());
    if (!open) {
      continue;
    }

    for (size_t k = 0; k < group.step_indices.size(); ++k) {
      const int i = group.step_indices[k];
      const auto& step = plan_->route_steps[i];
      gui::IdScope step_id(i);
      const std::string label = StepLabel(step);
      if (k > 0) {
        SameLineIfFits(ButtonWidth(label.c_str()));
      }
      const bool selected = selected_step_ == i;
      if (ChipButton(label.c_str(), selected,
                     selected ? accent_col : surface_col)) {
        selected_step_ = selected ? -1 : i;
        selected_item_ = -1;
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
    gui::StyleColorGuard card_colors(
        {{ImGuiCol_ChildBg, surface_col},
         {ImGuiCol_Border, gui::ConvertColorToImVec4(theme.border)}});
    gui::StyleVarGuard card_vars(
        {{ImGuiStyleVar_ChildRounding, em * 0.40f},
         {ImGuiStyleVar_WindowPadding, ImVec2(em * 0.65f, em * 0.50f)}});
    if (ImGui::BeginChild(
            "##selected_step_card", ImVec2(0.0f, 0.0f),
            ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
      ImGui::Text("%s", step.title.c_str());
      if (!step.note.empty()) {
        ImGui::TextWrapped("%s", step.note.c_str());
      }
      DrawTargets(step.targets, "strip");
      DrawAgentObservation("step:" + step.id);
      for (const auto* item : plan_->ItemsAtStep(step.id)) {
        ImGui::BulletText("%s", item->name.c_str());
        SameLineIfFits(ImGui::CalcTextSize(item->status.c_str()).x);
        gui::ColoredText(item->status.c_str(), StatusColor(item->status));
      }
    }
    ImGui::EndChild();
  }
}

void PlanningEditor::DrawDecisionQueue() {
  const float em = EmSize();
  const auto open = plan_->OpenDecisions();
  ImGui::SeparatorText(
      absl::StrFormat(ICON_MD_CHECKLIST " Decisions (%zu open)", open.size())
          .c_str());
  std::vector<size_t> open_indices;
  std::vector<size_t> resolved_indices;
  for (size_t i = 0; i < plan_->decisions.size(); ++i) {
    const auto& d = plan_->decisions[i];
    if (d.status.empty() || d.status == "open") {
      open_indices.push_back(i);
    } else {
      resolved_indices.push_back(i);
    }
  }

  auto draw_decision_row = [&](size_t idx, bool is_open) {
    auto& d = plan_->decisions[idx];
    gui::IdScope decision_id(static_cast<int>(idx));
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
      ImGui::SetNextItemWidth(
          std::min(ImGui::GetContentRegionAvail().x * 0.5f, em * 9.5f));
      if (StatusCombo("Status", &d.status, kDecisionStatuses)) {
        MarkDirty();
      }
      if (ImGui::InputTextMultiline(
              "##answer", &d.answer,
              ImVec2(-1.0f, ImGui::GetTextLineHeight() * 3.0f))) {
        MarkDirty();
      }
      DrawTargets(d.targets, "decision");
      for (const auto& ref : d.refs) {
        ImGui::TextDisabled("%s", ref.c_str());
      }
      DrawAgentObservation("decision:" + d.id);
      ImGui::TreePop();
    }
  };

  for (size_t idx : open_indices) {
    draw_decision_row(idx, true);
  }
  if (!resolved_indices.empty() &&
      ImGui::TreeNode("##resolved_decisions", "Resolved decisions (%zu)",
                      resolved_indices.size())) {
    for (size_t idx : resolved_indices) {
      draw_decision_row(idx, false);
    }
    ImGui::TreePop();
  }
  if (CompactButton(ICON_MD_ADD " Decision")) {
    core::PlanDecision d;
    d.id = plan_->NewDecisionId();
    d.title = "New decision";
    d.status = "open";
    plan_->decisions.push_back(std::move(d));
    MarkDirty();
  }
}

PlanningEditor::~PlanningEditor() {
  ClearReference();
}

void PlanningEditor::ClearReference() {
  if (reference_image_) {
    gfx::Arena::Get().RetireBitmap(*reference_image_);
    reference_image_.reset();
  }
  reference_path_.clear();
  reference_text_.clear();
  reference_zoom_ = 1.0f;
}

void PlanningEditor::SelectReference(const core::PlanReference& ref) {
  ClearReference();
  reference_path_ = ref.path;

  std::filesystem::path path(ref.path);
  if (absl::StartsWith(ref.path, "~/")) {
    path = util::PlatformPaths::GetHomeDirectory() / ref.path.substr(2);
  } else if (path.is_relative()) {
    path = std::filesystem::path(plan_path_).parent_path() / path;
  }
  const auto ext = absl::AsciiStrToLower(path.extension().string());
  std::error_code ec;
  if (ext == ".png") {
    auto image = LoadPlanReferencePng(path);
    if (!image.ok()) {
      reference_text_ = std::string(image.status().message());
      return;
    }
    reference_image_ = std::make_unique<gfx::Bitmap>();
    reference_image_->Create(image->width, image->height, 32, *image->rgba);
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, reference_image_.get());
    return;
  }
  if ((ext == ".md" || ext == ".txt" || ext == ".org" || ext == ".json" ||
       ext == ".log") &&
      std::filesystem::is_regular_file(path, ec)) {
    std::ifstream stream(path, std::ios::binary);
    if (stream) {
      constexpr size_t max_bytes = 256 * 1024;
      reference_text_.resize(max_bytes);
      stream.read(reference_text_.data(), max_bytes);
      reference_text_.resize(static_cast<size_t>(stream.gcount()));
      if (stream.peek() != std::char_traits<char>::eof()) {
        reference_text_ += "\n\n[Preview limited to 256 KiB]";
      }
    }
  }
}

void PlanningEditor::DrawReferences() {
  if (plan_->references.empty()) {
    ImGui::TextDisabled("No references in this plan.");
    return;
  }
  if (reference_path_.empty() && !plan_->references.front().path.empty()) {
    SelectReference(plan_->references.front());
  }
  const auto selected = std::find_if(
      plan_->references.begin(), plan_->references.end(),
      [this](const auto& ref) { return ref.path == reference_path_; });
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##reference", selected == plan_->references.end()
                                           ? "Choose a reference"
                                           : selected->label.c_str())) {
    for (const auto& ref : plan_->references) {
      gui::IdScope ref_id(ref.path.c_str());
      if (ImGui::Selectable(ref.label.c_str(), ref.path == reference_path_)) {
        SelectReference(ref);
      }
    }
    ImGui::EndCombo();
  }
  if (reference_path_.empty())
    return;
  if (CompactButton(ICON_MD_CONTENT_COPY " Copy reference path")) {
    ImGui::SetClipboardText(reference_path_.c_str());
  }
  if (selected != plan_->references.end() &&
      selected->path == reference_path_ &&
      (!selected->author.empty() || !selected->date.empty())) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s %s", selected->author.c_str(),
                        selected->date.c_str());
  }
  ImGui::TextWrapped("%s", reference_path_.c_str());
  if (reference_image_) {
    if (CompactButton("Fit"))
      reference_zoom_ = 1.0f;
    ImGui::SameLine();
    if (CompactButton("-##zoom"))
      reference_zoom_ = std::max(0.25f, reference_zoom_ / 1.5f);
    ImGui::SameLine();
    if (CompactButton("+##zoom"))
      reference_zoom_ = std::min(8.0f, reference_zoom_ * 1.5f);
  }
  if (ImGui::BeginChild(
          "##reference_reader", ImVec2(0, 0), ImGuiChildFlags_Borders,
          reference_image_ ? ImGuiWindowFlags_HorizontalScrollbar : 0)) {
    if (reference_image_) {
      if (reference_image_->texture()) {
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float w = reference_image_->width(),
                    h = reference_image_->height();
        const float scale =
            std::max(0.01f, std::min(avail.x / w, avail.y / h)) *
            reference_zoom_;
        ImGui::Image((ImTextureID)(intptr_t)reference_image_->texture(),
                     ImVec2(w * scale, h * scale));
      }
    } else {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextUnformatted(reference_text_.empty()
                                 ? "No local text preview available."
                                 : reference_text_.c_str());
    }
  }
  ImGui::EndChild();
}

void PlanningEditor::DrawRoute() {
  if (!DrawPlanHeader(/*show_board_actions=*/false)) {
    return;
  }
  ImGui::Separator();
  route_top_height_ = std::max(ImGui::GetFrameHeightWithSpacing() * 8.0f,
                               ImGui::GetContentRegionAvail().y * 0.52f);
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
  const float em = EmSize();
  ImGui::SetNextItemWidth(
      step_search_.empty()
          ? -1.0f
          : std::max(em * 8.0f, ImGui::GetContentRegionAvail().x -
                                    ImGui::GetFrameHeightWithSpacing()));
  ImGui::InputTextWithHint("##step_search",
                           ICON_MD_SEARCH " Filter steps (title, group, kind)",
                           &step_search_);
  if (!step_search_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearStepSearch",
                                ImGui::GetFrameHeight())) {
      step_search_.clear();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear route step search");
    }
  }
  const bool filtering = !absl::StripAsciiWhitespace(step_search_).empty();
  std::unordered_map<std::string, std::pair<int, int>> item_counts;
  for (const auto& item : plan_->route_items) {
    auto& count = item_counts[item.step];
    count.second += 1;
    if (item.status == "implemented") {
      count.first += 1;
    }
  }
  const float list_height =
      std::max(ImGui::GetFrameHeightWithSpacing() * 4.5f,
               route_top_height_ - ImGui::GetFrameHeightWithSpacing() * 2.5f);
  ImGui::BeginChild("##step_list", ImVec2(0.0f, list_height),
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
    const std::string row_label = absl::StrFormat(
        "%zu. %s%s%s", i + 1, StepLabel(step), step.code.empty() ? "" : "  ",
        step.code.empty() ? "" : step.title);
    if (ImGui::Selectable(row_label.c_str(),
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
    const float right_w = ImGui::CalcTextSize(right.c_str()).x;
    if (!right.empty() &&
        row_width > ImGui::CalcTextSize(row_label.c_str()).x + right_w + em) {
      ImGui::SameLine(row_start + row_width - right_w);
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
  if (CompactButton(ICON_MD_ADD " Step")) {
    core::PlanRouteStep step;
    step.id = plan_->NewStepId();
    step.title = "New step";
    step.kind = "story";
    const size_t at = selected_step_ >= 0 ? selected_step_ + 1 : steps.size();
    steps.insert(steps.begin() + at, std::move(step));
    selected_step_ = static_cast<int>(at);
    MarkDirty();
  }
  SameLineIfFits(ImGui::CalcTextSize("Drag to reorder").x);
  ImGui::TextDisabled("Drag to reorder");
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
  if (pending_removal_ == RemovalKind::kNone) {
    return;
  }
  const std::string message = absl::StrFormat(
      "Remove %s? Planning edits have no undo; reloading the saved plan is "
      "the only way back.",
      pending_removal_label_);
  const bool was_open = ImGui::IsPopupOpen(kRemoveConfirmPopupId);
  if (gui::ConfirmationDialog(kRemoveConfirmPopupId, "Remove from plan?",
                              message.c_str(), "Remove", "Cancel")) {
    ConfirmPendingRemoval();
  } else if (was_open && !ImGui::IsPopupOpen(kRemoveConfirmPopupId)) {
    // User clicked Cancel or dismissed the modal with Escape.
    CancelPendingRemoval();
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
  if (ImGui::BeginTable("##step_form_grid", 2,
                        ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthFixed,
                            EmSize() * 5.2f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

    auto row_label = [](const char* text) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("%s", text);
      ImGui::TableSetColumnIndex(1);
      ImGui::SetNextItemWidth(-1.0f);
    };

    row_label("Id");
    const bool enter_pressed = ImGui::InputText(
        "##step_id", &step_id_edit_, ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemActivated()) {
      step_id_error_.clear();
    }
    if (enter_pressed || ImGui::IsItemDeactivatedAfterEdit()) {
      CommitStepIdEdit(step.id);
    } else if (ImGui::IsItemDeactivated()) {
      // Escaped or deactivated without edit: restore the step's committed Id.
      step_id_edit_ = step.id;
      step_id_edit_for_ = step.id;
      step_id_error_.clear();
    }
    if (!step_id_error_.empty()) {
      gui::ColoredTextF(gui::GetErrorColor(), "%s %s", ICON_MD_ERROR_OUTLINE,
                        step_id_error_.c_str());
    }

    row_label("Code");
    if (ImGui::InputText("##step_code", &step.code)) {
      MarkDirty();
    }

    row_label("Title");
    if (ImGui::InputText("##step_title", &step.title)) {
      MarkDirty();
    }

    row_label("Group");
    if (ImGui::InputText("##step_group", &step.group)) {
      MarkDirty();
    }

    row_label("Kind");
    if (StatusCombo("##step_kind", &step.kind, kStepKinds)) {
      MarkDirty();
    }

    row_label("Targets");
    std::string targets = JoinTargets(step.targets);
    if (ImGui::InputTextWithHint(
            "##step_targets", "room:0x0C, ow:0x4B, sprite:0x2D, item:deku_mask",
            &targets)) {
      step.targets = SplitTargets(targets);
      MarkDirty();
    }

    row_label("Notes");
    if (ImGui::InputTextMultiline("##note", &step.note,
                                  ImVec2(-1, ImGui::GetTextLineHeight() * 4))) {
      MarkDirty();
    }
    ImGui::EndTable();
  }
  DrawTargets(step.targets, "detail");
  DrawAgentObservation("step:" + step.id);
  if (CompactButton(ICON_MD_DELETE " Remove step")) {
    RequestRemoval(
        RemovalKind::kStep, step.id,
        absl::StrFormat("step \"%s\" (Id %s)", StepLabel(step), step.id));
    ImGui::OpenPopup(kRemoveConfirmPopupId);
  }
  DrawRemovalConfirm();
}

void PlanningEditor::DrawItems() {
  auto& items = plan_->route_items;
  const float em = EmSize();
  const std::string step_id =
      selected_step_ >= 0 &&
              selected_step_ < static_cast<int>(plan_->route_steps.size())
          ? plan_->route_steps[selected_step_].id
          : "";
  const std::string items_hdr = absl::StrFormat("Items (%zu)", items.size());
  ImGui::TextUnformatted(items_hdr.c_str());
  const float chk_w = ImGui::GetFrameHeight() +
                      ImGui::GetStyle().ItemInnerSpacing.x +
                      ImGui::CalcTextSize("Selected step only").x;
  SameLineIfFits(chk_w);
  ImGui::Checkbox("Selected step only", &items_at_step_only_);
  if (items_at_step_only_ && step_id.empty() && ImGui::IsItemHovered() &&
      ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::SetTooltip("No step selected, so every item is shown");
  }
  const float search_w = std::min(ImGui::GetContentRegionAvail().x, em * 14.0f);
  SameLineIfFits(std::max(em * 8.0f, search_w));
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, em * 14.0f));
  ImGui::InputTextWithHint("##item_search", ICON_MD_SEARCH " Filter items",
                           &item_search_);
  if (!item_search_.empty()) {
    SameLineIfFits(ImGui::GetFrameHeight());
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearItemSearch",
                                ImGui::GetFrameHeight())) {
      item_search_.clear();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear route item search filter");
    }
  }
  SameLineIfFits(ButtonWidth(ICON_MD_ADD " Item"));
  if (CompactButton(ICON_MD_ADD " Item")) {
    core::PlanRouteItem item;
    item.id = plan_->NewItemId();
    item.name = "New item";
    item.step = step_id;
    item.status = "proposed";
    items.push_back(std::move(item));
    selected_item_ = static_cast<int>(items.size()) - 1;
    MarkDirty();
  }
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
                        ImVec2(0.0f, table_height))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Item"), "item").c_str(),
                            ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Step"), "step").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, em * 6.5f);
    ImGui::TableSetupColumn(
        gui::ColumnLabel(tr("Category"), "category").c_str(),
        ImGuiTableColumnFlags_WidthFixed, em * 7.5f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Status"), "status").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, em * 7.5f);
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

  if (!has_item_detail) {
    return;
  }
  auto& item = items[selected_item_];
  ImGui::SeparatorText(item.name.c_str());
  gui::IdScope item_detail_id("item_detail");
  if (ImGui::BeginTable("##item_form_grid", 2,
                        ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthFixed,
                            EmSize() * 5.2f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
    auto row_label = [](const char* text) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("%s", text);
      ImGui::TableSetColumnIndex(1);
      ImGui::SetNextItemWidth(-1.0f);
    };

    row_label("Name");
    if (ImGui::InputText("##item_name", &item.name)) {
      MarkDirty();
    }

    row_label("Step");
    if (ImGui::BeginCombo("##item_step", item.step.c_str())) {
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

    row_label("Category");
    if (ImGui::InputText("##item_category", &item.category)) {
      MarkDirty();
    }

    row_label("Status");
    if (StatusCombo("##item_status", &item.status, kItemStatuses)) {
      MarkDirty();
    }

    row_label("Required");
    if (ImGui::Checkbox("##item_required", &item.required)) {
      MarkDirty();
    }

    row_label("Where");
    if (ImGui::InputText("##item_where", &item.where)) {
      MarkDirty();
    }
    if (!item.where.empty()) {
      const ResolvedWorkflowTarget wres = ResolveWorkflowTarget(item.where);
      if (wres.kind != WorkflowTargetKind::kUnknown) {
        if (CompactButton(ICON_MD_OPEN_IN_NEW " Jump to Where")) {
          OpenTarget(item.where);
        }
        ImGui::SameLine();
      }
    }
    if (CompactButton(ICON_MD_TIMELINE " Item Progression")) {
      OracleAtlasBridge::Get().FocusProgressionItem(item.id);
      OpenWorkflowPanel("oracle.item_progression");
    }
    ImGui::SameLine();
    if (CompactButton(ICON_MD_SCIENCE " Apothecary")) {
      ApothecaryPanel::RequestFocusSearch(item.name);
      OpenWorkflowPanel("oracle.apothecary");
    }

    row_label("Notes");
    if (ImGui::InputTextMultiline("##item_note", &item.note,
                                  ImVec2(-1, ImGui::GetTextLineHeight() * 3))) {
      MarkDirty();
    }
    ImGui::EndTable();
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
  if (CompactButton(ICON_MD_DELETE " Remove item")) {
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
  const auto observations = section->find("observations");
  const size_t count =
      observations != section->end() && observations->is_object()
          ? observations->size()
          : 0;
  const std::string hdr = absl::StrFormat(
      ICON_MD_SMART_TOY " Agent Status (%zu)###PlanAgentStatus", count);
  if (!ImGui::CollapsingHeader(hdr.c_str())) {
    return;
  }
  ImGui::TextDisabled("Updated %s by %s",
                      JsonString(*section, "updated_utc", "-").c_str(),
                      JsonString(*section, "agent", "-").c_str());
  const auto orphans = core::OrphanedPlanAgentObservations(*plan_);
  if (!orphans.empty()) {
    gui::ColoredTextF(gui::GetWarningColor(),
                      "%zu observations name entries no longer in the plan: %s",
                      orphans.size(), absl::StrJoin(orphans, ", ").c_str());
  }
  if (count == 0) {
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
    gui::IdScope item_id(static_cast<int>(i));
    const core::PlanTarget legacy_target = core::PlanTarget::Parse(targets[i]);
    const ResolvedWorkflowTarget workflow_target =
        ResolveWorkflowTarget(targets[i]);
    const bool is_item_or_apoth =
        absl::StartsWithIgnoreCase(targets[i], "item:") ||
        absl::StartsWithIgnoreCase(targets[i], "apothecary:");
    const bool clickable =
        legacy_target.NumericId() >= 0 ||
        workflow_target.kind != WorkflowTargetKind::kUnknown ||
        is_item_or_apoth;
    if (clickable) {
      if (i > 0) {
        SameLineIfFits(ButtonWidth(targets[i].c_str()) +
                       ImGui::GetFrameHeight());
      }
      if (CompactButton(targets[i].c_str())) {
        OpenTarget(targets[i]);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Jump directly to %s", targets[i].c_str());
      }
      if ((workflow_target.kind == WorkflowTargetKind::kOverworldMap ||
           workflow_target.kind == WorkflowTargetKind::kDungeonRoom) &&
          workflow_target.numeric_id >= 0) {
        ImGui::SameLine(0.0f, 2.0f);
        if (gui::CenteredIconButton(ICON_MD_PUBLIC "##JumpAtlas",
                                    ImGui::GetFrameHeight())) {
          if (workflow_target.kind == WorkflowTargetKind::kDungeonRoom) {
            OracleAtlasBridge::Get().FocusDungeonRoom(
                workflow_target.numeric_id);
          } else {
            OracleAtlasBridge::Get().FocusOverworldMap(
                workflow_target.numeric_id);
          }
          OpenWorkflowPanel("oracle.world_atlas");
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Locate %s in World Atlas", targets[i].c_str());
        }
      } else if (workflow_target.kind == WorkflowTargetKind::kSprite ||
                 workflow_target.kind == WorkflowTargetKind::kCustomGfxSheet ||
                 is_item_or_apoth) {
        ImGui::SameLine(0.0f, 2.0f);
        if (gui::CenteredIconButton(ICON_MD_SCIENCE "##JumpApoth",
                                    ImGui::GetFrameHeight())) {
          ApothecaryPanel::RequestFocusSearch(is_item_or_apoth
                                                  ? workflow_target.raw_value
                                                  : workflow_target.raw_value);
          OpenWorkflowPanel("oracle.apothecary");
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Inspect %s in Apothecary", targets[i].c_str());
        }
      }
    } else {
      if (i > 0) {
        SameLineIfFits(ImGui::CalcTextSize(targets[i].c_str()).x);
      }
      ImGui::TextDisabled("%s", targets[i].c_str());
    }
  }
}

void PlanningEditor::OpenTarget(const std::string& text) {
  if (absl::StartsWithIgnoreCase(text, "apothecary:")) {
    ApothecaryPanel::RequestFocusEntry(text.substr(11));
    OpenWorkflowPanel("oracle.apothecary");
    return;
  }
  if (absl::StartsWithIgnoreCase(text, "item:")) {
    const std::string item_id = text.substr(5);
    OracleAtlasBridge::Get().FocusProgressionItem(item_id);
    OpenWorkflowPanel("oracle.item_progression");
    return;
  }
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
  if (!wm->OpenWindow(sid, window_id))
    return;
  const std::string title = wm->GetWorkspaceWindowName(sid, window_id);
  if (!title.empty())
    ImGui::SetWindowFocus(title.c_str());
  if (const auto* desc = wm->GetWindowDescriptor(sid, window_id);
      desc != nullptr && desc->category != wm->GetActiveCategory()) {
    wm->SetWindowPinned(sid, window_id, true);
  }
}

void PlanningEditor::OpenOrPopOutBoardWindow(const std::string& window_id,
                                             bool pop_out) {
  auto* wm = dependencies_.window_manager;
  if (!wm)
    return;
  const size_t sid = wm->GetActiveSessionId();
  OpenAgentWindow(window_id);
  if (pop_out) {
    wm->PopOutWindow(sid, window_id);
  }
}

void PlanningEditor::DrawReviewWorkspace() {
  constexpr char window_id[] = "agent.review_boards";
  auto* wm = dependencies_.window_manager;
  if (!wm)
    return;
  const size_t sid = wm->GetActiveSessionId();
  auto* content = wm->GetWindowContent(sid, window_id);
  if (!content) {
    wm->RegisterRegistryWindowContentsForSession(sid);
    content = wm->GetWindowContent(sid, window_id);
  }
  if (!content) {
    ImGui::TextWrapped("Review Boards is unavailable in this session.");
    return;
  }
  // Only one host draws a draft. Transfer the same session-owned panel so
  // its board selection, image zoom and unsent replies survive.
  if (wm->IsWindowOpen(sid, window_id)) {
    if (CompactButton("Show reviews here")) {
      wm->CloseWindow(sid, window_id);
    }
    return;
  }
  if (CompactButton(ICON_MD_OPEN_IN_NEW " Open reviews in a window")) {
    OpenOrPopOutBoardWindow(window_id, true);
    return;
  }
  if (ImGui::BeginChild("##plan_reviews")) {
    bool open = true;
    content->Draw(&open);
  }
  ImGui::EndChild();
}

void PlanningEditor::EnsureBoardSnapshotFresh() {
  const std::string current_project_path = project() ? project()->filepath : "";
  Rom* active_rom = rom() ? rom() : ContentRegistry::Context::rom();
  const bool rom_loaded = (active_rom != nullptr && active_rom->is_loaded());
  const bool rom_changed = rom_changes_.Changed(active_rom);

  if (!board_snapshot_dirty_ && board_snapshot_ != nullptr &&
      current_project_path == board_snapshot_project_path_ && !rom_changed) {
    return;
  }
  board_snapshot_dirty_ = false;
  board_snapshot_project_path_ = current_project_path;

  const std::filesystem::path board_dir = ResolvePlanningBoardDir(project());
  auto snap = std::make_shared<PlanningBoardSnapshot>();
  const bool board_ok = !board_dir.empty() &&
                        LoadPlanningBoardSnapshot(board_dir, snap.get()).ok();
  if (rom_loaded) {
    const core::HackManifest* manifest =
        (project() != nullptr && project()->hack_manifest.loaded())
            ? &project()->hack_manifest
            : nullptr;
    auto scan = ReconcilePlanningBoardWithRom(
        snap.get(), active_rom, nullptr, ContentRegistry::Context::game_data(),
        manifest);
    if (!scan.ok())
      snap->rom_scan_error = std::string(scan.status().message());
  }
  if (board_ok || rom_loaded) {
    board_snapshot_ = std::move(snap);
  } else {
    board_snapshot_.reset();
  }
}

std::vector<PendingDesignTarget> CollectPendingMapsAndRooms(
    const PlanningBoardSnapshot* board, const core::ProjectPlan* plan,
    const core::PlanningOpsSnapshot* ops, const core::HackManifest* manifest) {
  std::vector<PendingDesignTarget> out;
  std::unordered_map<std::string, size_t> index_by_key;

  auto merge_target = [&](PendingDesignTarget cand) {
    if (cand.numeric_id < 0) {
      return;
    }
    const std::string key =
        absl::StrFormat("%d:%d", static_cast<int>(cand.kind), cand.numeric_id);
    auto it = index_by_key.find(key);
    if (it == index_by_key.end()) {
      index_by_key[key] = out.size();
      out.push_back(std::move(cand));
      return;
    }
    PendingDesignTarget& existing = out[it->second];
    if (cand.priority < existing.priority) {
      existing.priority = cand.priority;
      existing.category = cand.category;
      if (!cand.title.empty()) {
        existing.title = cand.title;
      }
      if (!cand.source.empty()) {
        existing.source = cand.source;
      }
    }
    if (existing.atlas_pin_id.empty() && !cand.atlas_pin_id.empty()) {
      existing.atlas_pin_id = cand.atlas_pin_id;
    }
    if (!cand.detail.empty() &&
        !absl::StrContains(existing.detail, cand.detail)) {
      if (!existing.detail.empty()) {
        existing.detail += "  |  ";
      }
      existing.detail += cand.detail;
    }
  };

  auto emit_nav_target =
      [&](const NavigationTarget& t, const std::string& title,
          const std::string& detail, const std::string& source,
          PendingDesignCategory cat, int priority,
          const std::string& pin_id = "") {
        if (t.numeric_id < 0) {
          return;
        }
        if (t.kind != NavigationTarget::Kind::kOverworldMap &&
            t.kind != NavigationTarget::Kind::kDungeonRoom) {
          return;
        }
        PendingDesignTarget item;
        item.kind = t.kind == NavigationTarget::Kind::kDungeonRoom
                        ? PendingDesignKind::kDungeonRoom
                        : PendingDesignKind::kOverworldMap;
        item.numeric_id = t.numeric_id;
        item.hex_label = item.kind == PendingDesignKind::kDungeonRoom
                             ? absl::StrFormat("$%03X", t.numeric_id)
                             : absl::StrFormat("$%02X", t.numeric_id);
        item.target = item.kind == PendingDesignKind::kDungeonRoom
                          ? absl::StrFormat("room:0x%03X", t.numeric_id)
                          : absl::StrFormat("ow:0x%02X", t.numeric_id);
        item.title = title.empty() ? t.label : title;
        item.detail = detail;
        item.source = source;
        item.category = cat;
        item.atlas_pin_id = pin_id;
        item.priority = priority;
        merge_target(std::move(item));
      };

  if (board != nullptr) {
    for (const auto& pin : board->pins) {
      if (pin.done) {
        continue;
      }
      const bool is_bug_todo = (pin.kind == "bug" || pin.kind == "todo");
      const PendingDesignCategory cat =
          is_bug_todo ? PendingDesignCategory::kBugOrTodo
                      : PendingDesignCategory::kOpenDesign;
      const int prio = is_bug_todo ? 10 : 20;
      const std::string src = "pin:" + (pin.kind.empty() ? "note" : pin.kind);

      if (pin.world == "dungeons") {
        if (auto rid = RoomNumericIdFromDungeonPixel(pin.x, pin.y)) {
          NavigationTarget nt;
          nt.kind = NavigationTarget::Kind::kDungeonRoom;
          nt.numeric_id = *rid;
          nt.label = absl::StrFormat("Room $%03X", *rid);
          emit_nav_target(nt, pin.text.empty() ? nt.label : pin.text,
                          "Atlas pin (" + pin.world + ")", src, cat, prio,
                          pin.id);
        }
      } else {
        std::optional<int> map_id =
            OverworldMapIdFromWorldPixel(*board, pin.world, pin.x, pin.y);
        if (!map_id.has_value()) {
          if (const AtlasArea* area =
                  FindAreaAtWorldPixel(*board, pin.world, pin.x, pin.y)) {
            int parsed = -1;
            if (util::ParseHexString(area->id, &parsed)) {
              map_id = parsed;
            }
          }
        }
        if (map_id.has_value()) {
          NavigationTarget nt;
          nt.kind = NavigationTarget::Kind::kOverworldMap;
          nt.numeric_id = *map_id;
          nt.label = absl::StrFormat("OW $%02X", *map_id);
          emit_nav_target(nt, pin.text.empty() ? nt.label : pin.text,
                          "Atlas pin (" + pin.world + ")", src, cat, prio,
                          pin.id);
        }
      }

      for (const auto& nt : ExtractNavigationTargets(pin.text, manifest)) {
        emit_nav_target(nt, pin.text, "Referenced in pin", src, cat, prio + 5,
                        pin.id);
      }
    }

    for (const auto& call : board->open_calls) {
      for (const auto& nt : ExtractNavigationTargets(call.text, manifest)) {
        emit_nav_target(nt, call.key, call.text, "open_call",
                        PendingDesignCategory::kOpenDesign, 35);
      }
    }

    for (const auto& entry : board->entries) {
      if (!entry.is_open) {
        continue;
      }
      for (const auto& nt : ExtractNavigationTargetsForEntry(entry, manifest)) {
        emit_nav_target(nt, entry.name,
                        entry.location.empty() ? entry.note : entry.location,
                        "tracker", PendingDesignCategory::kOpenDesign, 40);
      }
    }
  }

  auto emit_raw_target = [&](const std::string& raw, const std::string& title,
                             const std::string& detail,
                             const std::string& source,
                             PendingDesignCategory cat, int priority) {
    const core::PlanTarget pt = core::PlanTarget::Parse(raw);
    const int pt_id = pt.NumericId();
    if (pt_id >= 0 && (pt.kind == "map" || pt.kind == "room")) {
      NavigationTarget nt;
      nt.kind = pt.kind == "room" ? NavigationTarget::Kind::kDungeonRoom
                                  : NavigationTarget::Kind::kOverworldMap;
      nt.numeric_id = pt_id;
      nt.label = pt.kind == "room" ? absl::StrFormat("Room $%03X", pt_id)
                                   : absl::StrFormat("OW $%02X", pt_id);
      emit_nav_target(nt, title, detail, source, cat, priority);
      return;
    }
    for (const auto& nt : ExtractNavigationTargets(raw, manifest)) {
      emit_nav_target(nt, title, detail, source, cat, priority);
    }
  };

  if (plan != nullptr) {
    for (const auto& d : plan->decisions) {
      const std::string st = absl::AsciiStrToLower(d.status);
      if (!st.empty() && st != "open") {
        continue;
      }
      for (const auto& raw : d.targets) {
        emit_raw_target(raw, d.title, d.recommendation, "plan:decision",
                        PendingDesignCategory::kOpenDesign, 45);
      }
    }
    auto is_item_finished = [](const std::string& status) {
      const std::string st = absl::AsciiStrToLower(status);
      return st == "implemented" || st == "done" || st == "dropped";
    };
    for (const auto& step : plan->route_steps) {
      std::string step_status;
      if (step.extra.is_object() && step.extra.contains("status") &&
          step.extra["status"].is_string()) {
        step_status =
            absl::AsciiStrToLower(step.extra["status"].get<std::string>());
      }
      if (step_status == "done" || step_status == "complete" ||
          step_status == "completed" || step_status == "implemented" ||
          step_status == "skipped") {
        continue;
      }
      const auto step_items = plan->ItemsAtStep(step.id);
      if (!step_items.empty() &&
          std::all_of(step_items.begin(), step_items.end(),
                      [&](const core::PlanRouteItem* it) {
                        return it != nullptr && is_item_finished(it->status);
                      })) {
        continue;
      }
      for (const auto& raw : step.targets) {
        emit_raw_target(raw, step.title, step.note, "plan:step",
                        PendingDesignCategory::kPlanStepOrItem, 50);
      }
    }
    for (const auto& item : plan->route_items) {
      if (is_item_finished(item.status)) {
        continue;
      }
      emit_raw_target(absl::StrCat(item.where, " ", item.note), item.name,
                      item.where.empty() ? item.note : item.where, "plan:item",
                      PendingDesignCategory::kPlanStepOrItem, 55);
    }
  }

  if (ops != nullptr) {
    for (const auto& qitem : ops->queue_items) {
      const std::string st = absl::AsciiStrToLower(qitem.normalized_status);
      if (st == "done" || st == "complete" || st == "completed" ||
          st == "closed") {
        continue;
      }
      for (const auto& raw : qitem.targets) {
        emit_raw_target(raw, qitem.title, qitem.status, "ops",
                        PendingDesignCategory::kPlanStepOrItem, 60);
      }
    }
  }

  std::sort(out.begin(), out.end(),
            [](const PendingDesignTarget& a, const PendingDesignTarget& b) {
              if (a.priority != b.priority) {
                return a.priority < b.priority;
              }
              if (a.kind != b.kind) {
                return a.kind < b.kind;
              }
              return a.numeric_id < b.numeric_id;
            });
  return out;
}

std::vector<PendingDesignTarget> FilterPendingMapsAndRooms(
    const std::vector<PendingDesignTarget>& targets, PendingDesignFilter filter,
    std::string_view query) {
  std::vector<PendingDesignTarget> result;
  const std::string lower_q = absl::AsciiStrToLower(query);
  for (const auto& t : targets) {
    switch (filter) {
      case PendingDesignFilter::kAll:
        break;
      case PendingDesignFilter::kRooms:
        if (t.kind != PendingDesignKind::kDungeonRoom) {
          continue;
        }
        break;
      case PendingDesignFilter::kMaps:
        if (t.kind != PendingDesignKind::kOverworldMap) {
          continue;
        }
        break;
      case PendingDesignFilter::kBugsOrTodo:
        if (t.category != PendingDesignCategory::kBugOrTodo) {
          continue;
        }
        break;
      case PendingDesignFilter::kOpenDesign:
        if (t.category != PendingDesignCategory::kOpenDesign) {
          continue;
        }
        break;
    }
    if (!lower_q.empty()) {
      const bool hit =
          absl::StrContains(absl::AsciiStrToLower(t.hex_label), lower_q) ||
          absl::StrContains(absl::AsciiStrToLower(t.target), lower_q) ||
          absl::StrContains(absl::AsciiStrToLower(t.title), lower_q) ||
          absl::StrContains(absl::AsciiStrToLower(t.detail), lower_q) ||
          absl::StrContains(absl::AsciiStrToLower(t.source), lower_q);
      if (!hit) {
        continue;
      }
    }
    result.push_back(t);
  }
  return result;
}

void PlanningEditor::DrawPendingMapsAndRoomsHub() {
  const float em = EmSize();
  const core::HackManifest* manifest =
      (project() != nullptr && project()->hack_manifest.loaded())
          ? &project()->hack_manifest
          : nullptr;
  const auto all_targets = CollectPendingMapsAndRooms(
      board_snapshot_.get(), plan_ ? &(*plan_) : nullptr,
      ops_snapshot_ ? &(*ops_snapshot_) : nullptr, manifest);

  if (expand_pending_hub_) {
    ImGui::SetNextItemOpen(true, ImGuiCond_Always);
    expand_pending_hub_ = false;
  }
  const std::string header = absl::StrFormat(
      ICON_MD_MAP " Pending Maps & Rooms (%zu)###PendingMapsAndRoomsHub",
      all_targets.size());
  if (!ImGui::CollapsingHeader(header.c_str())) {
    return;
  }
  if (all_targets.empty()) {
    ImGui::TextDisabled(
        "No unresolved overworld maps or dungeon rooms detected across pins, "
        "open design calls, plan items, or queue.");
    return;
  }

  int room_count = 0;
  int map_count = 0;
  int bug_todo_count = 0;
  int open_design_count = 0;
  for (const auto& t : all_targets) {
    if (t.kind == PendingDesignKind::kDungeonRoom) {
      ++room_count;
    } else {
      ++map_count;
    }
    if (t.category == PendingDesignCategory::kBugOrTodo) {
      ++bug_todo_count;
    } else if (t.category == PendingDesignCategory::kOpenDesign) {
      ++open_design_count;
    }
  }

  struct HubPill {
    PendingDesignFilter filter;
    const char* label;
    int count;
  };
  const HubPill pills[] = {
      {PendingDesignFilter::kAll, "All", static_cast<int>(all_targets.size())},
      {PendingDesignFilter::kRooms, "Rooms", room_count},
      {PendingDesignFilter::kMaps, "Maps", map_count},
      {PendingDesignFilter::kBugsOrTodo, "Bugs / TODO", bug_todo_count},
      {PendingDesignFilter::kOpenDesign, "Open Design", open_design_count},
  };

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);

  for (size_t i = 0; i < std::size(pills); ++i) {
    const std::string lbl =
        absl::StrFormat("%s (%d)", pills[i].label, pills[i].count);
    if (i > 0) {
      SameLineIfFits(ButtonWidth(lbl.c_str()));
    }
    const bool active = pending_design_filter_ == pills[i].filter;
    if (ChipButton(lbl.c_str(), active, active ? accent_col : surface_col)) {
      pending_design_filter_ = pills[i].filter;
    }
  }

  ImGui::SetNextItemWidth(
      pending_design_search_.empty()
          ? -1.0f
          : std::max(em * 10.0f, ImGui::GetContentRegionAvail().x -
                                     ImGui::GetFrameHeightWithSpacing()));
  ImGui::InputTextWithHint("##pending_maps_rooms_search",
                           ICON_MD_SEARCH
                           " Filter by $hex, room, map, task, source...",
                           &pending_design_search_);
  if (!pending_design_search_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearPendingDesignSearch",
                                ImGui::GetFrameHeight())) {
      pending_design_search_.clear();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear pending maps & rooms filter");
    }
  }

  const auto filtered = FilterPendingMapsAndRooms(
      all_targets, pending_design_filter_, pending_design_search_);
  if (filtered.empty()) {
    ImGui::TextDisabled("No pending maps or rooms match the current filter.");
    return;
  }

  const float max_list_h =
      std::clamp(static_cast<float>(filtered.size()) * (em * 4.4f) + em,
                 em * 8.0f, em * 18.0f);
  if (ImGui::BeginChild("##pending_maps_rooms_list", ImVec2(0.0f, max_list_h),
                        ImGuiChildFlags_Borders)) {
    auto* bus = ContentRegistry::Context::event_bus();
    for (size_t i = 0; i < filtered.size(); ++i) {
      const auto& t = filtered[i];
      gui::IdScope row_id(static_cast<int>(i));
      const bool is_room = t.kind == PendingDesignKind::kDungeonRoom;
      DrawPillBadge(
          absl::StrFormat("%s %s", is_room ? "Room" : "Map", t.hex_label)
              .c_str(),
          PillColorForButtonType(is_room ? gui::ButtonType::Info
                                         : gui::ButtonType::Success));
      const char* cat_lbl =
          t.category == PendingDesignCategory::kBugOrTodo
              ? "Bug/TODO"
              : (t.category == PendingDesignCategory::kOpenDesign
                     ? "Open Design"
                     : "Plan/Ops");
      SameLineIfFits(ImGui::CalcTextSize(cat_lbl).x + em * 1.1f);
      DrawPillBadge(cat_lbl,
                    PillColorForButtonType(
                        t.category == PendingDesignCategory::kBugOrTodo
                            ? gui::ButtonType::Error
                            : (t.category == PendingDesignCategory::kOpenDesign
                                   ? gui::ButtonType::Warning
                                   : gui::ButtonType::Default)));
      ImGui::SameLine();
      ImGui::TextWrapped("%s", t.title.c_str());

      if (!t.detail.empty()) {
        ImGui::TextDisabled("  %s", t.detail.c_str());
      }

      const std::string jump_label = absl::StrFormat(
          "%s Open %s %s", is_room ? ICON_MD_VIEW_MODULE : ICON_MD_MAP,
          is_room ? "Room" : "Map", t.hex_label);
      if (CompactButton(jump_label.c_str())) {
        if (bus != nullptr && t.numeric_id >= 0) {
          if (is_room) {
            bus->Publish(JumpToRoomRequestEvent::Create(
                t.numeric_id, dependencies_.session_id));
          } else {
            bus->Publish(JumpToMapRequestEvent::Create(
                t.numeric_id, dependencies_.session_id));
          }
        } else {
          OpenTarget(t.target);
        }
      }
      SameLineIfFits(ButtonWidth(ICON_MD_PUBLIC " Show on Atlas"));
      if (CompactButton(ICON_MD_PUBLIC " Show on Atlas")) {
        if (!t.atlas_pin_id.empty()) {
          OracleAtlasBridge::Get().FocusPin(t.atlas_pin_id);
        } else if (is_room) {
          OracleAtlasBridge::Get().FocusDungeonRoom(t.numeric_id, t.title);
        } else {
          OracleAtlasBridge::Get().FocusOverworldMap(t.numeric_id, t.title);
        }
        OpenOrPopOutBoardWindow("oracle.world_atlas", false);
      }
      SameLineIfFits(ButtonWidth(ICON_MD_SCIENCE " Apothecary"));
      if (CompactButton(ICON_MD_SCIENCE " Apothecary")) {
        ApothecaryPanel::RequestFocusSearch(t.hex_label);
        OpenOrPopOutBoardWindow("oracle.apothecary", false);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Filter Apothecary sprites & items matching %s",
                          t.hex_label.c_str());
      }
      if (i + 1 < filtered.size()) {
        ImGui::Separator();
      }
    }
  }
  ImGui::EndChild();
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
  const float em = EmSize();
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
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec4 accent_col = gui::ConvertColorToImVec4(theme.accent);
  const ImVec4 surface_col = gui::ConvertColorToImVec4(theme.surface);
  for (size_t i = 0; i < std::size(chips); ++i) {
    const std::string label =
        absl::StrFormat("%s (%d)", chips[i].label, chips[i].count);
    if (i > 0) {
      SameLineIfFits(ButtonWidth(label.c_str()));
    }
    const bool active = ops_queue_filter_ == chips[i].filter;
    if (ChipButton(label.c_str(), active, active ? accent_col : surface_col)) {
      ops_queue_filter_ = chips[i].filter;
    }
  }

  ImGui::SetNextItemWidth(
      ops_queue_search_.empty()
          ? -1.0f
          : std::max(em * 10.0f, ImGui::GetContentRegionAvail().x -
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
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear ops work queue search filter");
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

  const float table_h = std::clamp(ImGui::GetContentRegionAvail().y * 0.44f,
                                   em * 10.0f, em * 20.0f);
  if (ImGui::BeginTable("##ops_queue_table", 6,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_BordersInnerH |
                            ImGuiTableFlags_Resizable,
                        ImVec2(0.0f, table_h))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("ID"), "id").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, em * 5.5f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Work"), "work").c_str(),
                            ImGuiTableColumnFlags_WidthStretch, 0.44f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Owner"), "owner").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, em * 7.5f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Status"), "status").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, em * 7.5f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Targets"), "targets").c_str(),
                            ImGuiTableColumnFlags_WidthStretch, 0.28f);
    ImGui::TableSetupColumn(gui::ColumnLabel(tr("Actions"), "actions").c_str(),
                            ImGuiTableColumnFlags_WidthFixed, em * 6.5f);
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
      if (CompactButton(ICON_MD_SMART_TOY " Ask")) {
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
  if (waiting_boards > 0 || waiting_proposals > 0) {
    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
  }
  const std::string hdr = absl::StrFormat(
      ICON_MD_RATE_REVIEW " Review & Proposal Pulse (%d waiting)###OpsPulse",
      waiting_boards + waiting_proposals);
  if (!ImGui::CollapsingHeader(hdr.c_str())) {
    return;
  }

  gui::ColoredTextF(
      waiting_boards > 0 ? gui::GetWarningColor() : gui::GetSuccessColor(),
      "%d waiting review boards (%zu total)", waiting_boards,
      snapshot.review_boards.size());
  SameLineIfFits(ImGui::CalcTextSize("|  00 waiting proposals (000 total)").x);
  ImGui::TextDisabled("|  %d waiting proposals (%zu total)", waiting_proposals,
                      snapshot.proposals.size());

  if (!snapshot.checkpoints_path.empty() ||
      !snapshot.expectations_path.empty()) {
    ImGui::TextDisabled("Checkpoints: %d  |  Expectations: %d",
                        snapshot.checkpoints_count,
                        snapshot.expectations_count);
  }

  if (CompactButton(ICON_MD_INBOX " Open Agent Desk")) {
    OpenAgentWindow("agent.desk");
  }
  SameLineIfFits(ButtonWidth(ICON_MD_RATE_REVIEW " Open Review Boards"));
  if (CompactButton(ICON_MD_RATE_REVIEW " Open Review Boards")) {
    OpenAgentWindow("agent.review_boards");
  }
}

void PlanningEditor::DrawOpsPlanHealth(
    const core::PlanningOpsSnapshot& snapshot) {
  const auto& val = snapshot.validation;
  const bool healthy =
      val.ok() && val.warning_count == 0 && snapshot.load_warnings.empty();
  if (!healthy) {
    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
  }
  const std::string hdr =
      healthy
          ? std::string(ICON_MD_VERIFIED " Plan Health (Healthy)###OpsHealth")
          : absl::StrFormat(ICON_MD_WARNING
                            " Plan Health (%d err, %d warn)###OpsHealth",
                            val.error_count, val.warning_count);
  if (!ImGui::CollapsingHeader(hdr.c_str())) {
    return;
  }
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
  const float em = EmSize();
  const bool catalog_open = ImGui::CollapsingHeader(
      ICON_MD_COLLECTIONS_BOOKMARK
      " Graphics Catalog & Custom Sheets###GraphicsCatalogAndCustomSheets");
  if (!catalog_open) {
    return;
  }
  EnsureCustomGfxCatalogFresh();
  std::string desired_project_catalog;
  if (project() && !project()->art_catalog_file.empty()) {
    desired_project_catalog =
        project()->GetAbsolutePath(project()->art_catalog_file);
  }
  if (!ops_catalog_loaded_ ||
      ops_catalog_project_path_ != desired_project_catalog) {
    ops_catalog_loaded_ = true;
    ops_catalog_project_path_ = desired_project_catalog;
    ops_catalog_sources_.clear();
    ops_catalog_loaded_path_.clear();
    ops_catalog_is_project_ = false;

    bool loaded_from_project = false;
    if (!desired_project_catalog.empty()) {
      auto sources_or = LoadCatalogSheetSources(desired_project_catalog);
      if (sources_or.ok()) {
        ops_catalog_sources_ = std::move(*sources_or);
        ops_catalog_loaded_path_ = desired_project_catalog;
        ops_catalog_is_project_ = true;
        loaded_from_project = true;
      }
    }
    if (!loaded_from_project) {
      const auto bundled =
          AssetLoader::FindAssetFile("graphics/catalog/minish/catalog.json");
      if (bundled.ok()) {
        auto sources_or = LoadCatalogSheetSources(bundled->string());
        if (sources_or.ok()) {
          ops_catalog_sources_ = std::move(*sources_or);
          ops_catalog_loaded_path_ = bundled->string();
        }
      }
    }
  }

  if (CompactButton(ICON_MD_COLLECTIONS_BOOKMARK " Open Sheet Browser")) {
    RequestCatalogTileBrowserFocus({ops_catalog_search_, "", std::nullopt,
                                    false, ops_catalog_loaded_path_});
    OpenWorkflowPanel("graphics.sheet_browser_v2");
  }
  SameLineIfFits(ButtonWidth(ICON_MD_COLLECTIONS " Open Project Assets"));
  if (CompactButton(ICON_MD_COLLECTIONS " Open Project Assets")) {
    OpenWorkflowPanel("graphics.project_assets");
  }

  ImGui::SetNextItemWidth(
      ops_catalog_search_.empty()
          ? -1.0f
          : std::max(em * 10.0f, ImGui::GetContentRegionAvail().x -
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
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear custom GFX & catalog search filter");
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
      DrawPillBadge(depth.c_str(), gui::GetInfoColor());
      ImGui::SameLine();
      ImGui::Text("%s (%s)",
                  asset.label.empty() ? asset.id.c_str() : asset.label.c_str(),
                  asset.id.c_str());
      SameLineIfFits(ButtonWidth("Browse") + ButtonWidth("Pixel Edit") + em);
      if (CompactButton("Browse##cg_browse")) {
        if (auto* bus = ContentRegistry::Context::event_bus()) {
          bus->Publish(JumpToCustomSheetRequestEvent::Create(
              asset.id, std::nullopt, false, dependencies_.session_id));
        }
      }
      SameLineIfFits(ButtonWidth("Pixel Edit"));
      if (CompactButton("Pixel Edit##cg_edit")) {
        if (auto* bus = ContentRegistry::Context::event_bus()) {
          bus->Publish(JumpToCustomSheetRequestEvent::Create(
              asset.id, std::nullopt, true, dependencies_.session_id));
        }
      }
      if (!asset.associations.empty()) {
        ImGui::Indent(em * 0.9f);
        DrawAssociationLinkPills("cg_maps", "Maps", asset.associations.maps,
                                 AssociationLinkKind::kMap,
                                 "Jump to Overworld Map", {}, 8);
        DrawAssociationLinkPills("cg_rooms", "Rooms", asset.associations.rooms,
                                 AssociationLinkKind::kRoom,
                                 "Jump to Dungeon Room", {}, 8);
        DrawAssociationLinkPills(
            "cg_sprites", "Sprites", asset.associations.sprites,
            AssociationLinkKind::kSprite, "Jump to Sprite Directory", {}, 8);
        DrawAssociationLinkPills(
            "cg_sheets", "Sheets", asset.associations.sheets,
            AssociationLinkKind::kSheet, "Jump to Graphics Sheet", {}, 8);
        if (!asset.associations.planning_targets.empty()) {
          DrawTargets(asset.associations.planning_targets, "cg_plan_targets");
        }
        ImGui::Unindent(em * 0.9f);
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
    ImGui::TextDisabled(
        "%s (%zu matching)",
        ops_catalog_is_project_ ? "Project Art Catalog" : "Bundled Art Catalog",
        matches.size());
    constexpr size_t kMaxInlineCatalogRows = 25;
    for (size_t i = 0; i < std::min(matches.size(), kMaxInlineCatalogRows);
         ++i) {
      const auto* source = matches[i];
      gui::IdScope cat_scope(static_cast<int>(i));
      const std::string& label =
          source->name.empty() ? source->title : source->name;
      const std::string& target_id =
          source->asset_id.empty() ? source->id : source->asset_id;
      DrawPillBadge((std::to_string(source->bpp) + "bpp").c_str(),
                    gui::GetDisabledColor());
      SameLineIfFits(ImGui::CalcTextSize("Unbound").x + em * 1.1f);
      DrawPillBadge(source->resources_bound ? "Bound" : "Unbound",
                    source->resources_bound ? gui::GetSuccessColor()
                                            : gui::GetWarningColor());
      if (!source->status.empty()) {
        SameLineIfFits(ImGui::CalcTextSize(source->status.c_str()).x +
                       em * 1.1f);
        DrawPillBadge(source->status.c_str(), gui::GetInfoColor());
      }
      ImGui::SameLine();
      ImGui::Text("%s [%s]", label.c_str(), source->category.c_str());
      SameLineIfFits(ButtonWidth("Catalog"));
      if (CompactButton("Catalog##open_cat_entry")) {
        RequestCatalogTileBrowserFocus({ops_catalog_search_, target_id,
                                        source->resource_kind, false,
                                        ops_catalog_loaded_path_});
        OpenWorkflowPanel("graphics.sheet_browser_v2");
      }
      if (!source->linked_maps.empty() || !source->linked_rooms.empty() ||
          !source->linked_sprites.empty() || !source->linked_sheets.empty() ||
          !source->planning_targets.empty()) {
        ImGui::Indent(em * 0.9f);
        DrawAssociationLinkPills("cat_maps", "Maps", source->linked_maps,
                                 AssociationLinkKind::kMap,
                                 "Jump to Overworld Map", {}, 8);
        DrawAssociationLinkPills("cat_rooms", "Rooms", source->linked_rooms,
                                 AssociationLinkKind::kRoom,
                                 "Jump to Dungeon Room", {}, 8);
        DrawAssociationLinkPills(
            "cat_sprites", "Sprites", source->linked_sprites,
            AssociationLinkKind::kSprite, "Jump to Sprite Directory", {}, 8);
        DrawAssociationLinkPills("cat_sheets", "Sheets", source->linked_sheets,
                                 AssociationLinkKind::kSheet,
                                 "Jump to Graphics Sheet", {}, 8);
        if (!source->planning_targets.empty()) {
          DrawTargets(source->planning_targets, "cat_plan_targets");
        }
        ImGui::Unindent(em * 0.9f);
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
  DrawQuickNavBar("planning.ops");

  if (CompactButton(ICON_MD_REFRESH " Refresh")) {
    custom_gfx_cache_attempted_ = false;
    (void)RefreshOpsSnapshot();
  }
  DrawPlanningNavigation();

  SameLineIfFits(ButtonWidth(ICON_MD_TUNE " View"));
  if (CompactButton(ICON_MD_TUNE " View##OpsViewOpts")) {
    ImGui::OpenPopup("##ops_view_opts");
  }
  if (ImGui::BeginPopup("##ops_view_opts")) {
    ImGui::Checkbox("Hover details (Alt)##PlanningOpsHover",
                    &show_hover_details_);
    ImGui::EndPopup();
  }

  const std::string proj_name =
      std::filesystem::path(project()->filepath).filename().string();
  SameLineIfFits(ImGui::CalcTextSize(proj_name.c_str()).x);
  ImGui::TextDisabled("%s", proj_name.c_str());
  if (ImGui::IsItemHovered() && ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::SetTooltip("%s", project()->filepath.c_str());
  }
  ImGui::Separator();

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
