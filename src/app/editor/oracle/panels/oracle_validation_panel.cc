#include "app/editor/oracle/panels/oracle_validation_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/events/core_events.h"
#include "app/editor/hack/workflow/hack_workflow_backend.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"
#include "util/json.h"

namespace yaze::editor {
namespace {

float EmSize() {
  return std::max(ImGui::GetFontSize(), 1.0f);
}

float VisibleLabelReserve(const char* label) {
  const float label_w = ImGui::CalcTextSize(label, nullptr, true).x;
  return label_w > 0.0f ? ImGui::GetStyle().ItemInnerSpacing.x + label_w : 0.0f;
}

float ResponsiveLabeledItemWidth(const char* label, float width_em) {
  const float avail = std::max(
      1.0f, ImGui::GetContentRegionAvail().x - VisibleLabelReserve(label));
  return std::min(avail, EmSize() * width_em);
}

float LabeledControlWidth(const char* label, float box_w) {
  return box_w + VisibleLabelReserve(label);
}

float ButtonWidth(const char* label) {
  return ImGui::CalcTextSize(label, nullptr, true).x +
         ImGui::GetStyle().FramePadding.x * 2.0f;
}

float CheckboxWidth(const char* label) {
  return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
         ImGui::CalcTextSize(label, nullptr, true).x;
}

const char* ResponsiveButtonLabel(const char* full, const char* compact) {
  const float avail = ImGui::GetContentRegionAvail().x;
  return (avail > 1.0f && ButtonWidth(full) > avail) ? compact : full;
}

bool CanFitSameLine(float next_width, float spacing = -1.0f) {
  const float sp = spacing >= 0.0f ? spacing : ImGui::GetStyle().ItemSpacing.x;
  const float line_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  return ImGui::GetItemRectMax().x + sp + next_width <= line_right;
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

bool DrawResponsiveInputInt(const char* label, const char* fallback_id, int* v,
                            float width_em) {
  const float em = EmSize();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float step_min =
      (ImGui::GetFrameHeight() + style.ItemInnerSpacing.x) * 2.0f + em * 2.5f;
  const float label_reserve = VisibleLabelReserve(label);
  const float avail = ImGui::GetContentRegionAvail().x;
  if (avail >= step_min + label_reserve) {
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(label, width_em));
    return ImGui::InputInt(label, v);
  }
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextUnformatted(label);
  }
  ImGui::SetNextItemWidth(
      std::min(std::max(step_min, avail), std::max(step_min, em * width_em)));
  return ImGui::InputInt(fallback_id, v);
}

ImVec4 BoolColor(bool flag) {
  return flag ? gui::GetSuccessColor() : gui::GetErrorColor();
}

const char* CheckStr(bool flag) {
  return flag ? "OK" : "X";
}

void DrawSemanticBadge(const char* text, gui::ButtonType type,
                       bool solid = false) {
  const float em = EmSize();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImVec4 accent = gui::ConvertColorToImVec4(theme.surface);
  switch (type) {
    case gui::ButtonType::Success:
      accent = gui::GetSuccessColor();
      break;
    case gui::ButtonType::Warning:
      accent = gui::GetWarningColor();
      break;
    case gui::ButtonType::Error:
      accent = gui::GetErrorColor();
      break;
    case gui::ButtonType::Info:
      accent = gui::GetInfoColor();
      break;
    default:
      accent = gui::ConvertColorToImVec4(theme.text_secondary);
      break;
  }
  const ImVec4 text_primary = gui::ConvertColorToImVec4(theme.text_primary);
  const ImVec4 bg = gui::ConvertColorToImVec4(theme.background);
  const ImVec4 fill = solid ? ImVec4(accent.x, accent.y, accent.z, 0.90f)
                            : ImVec4(accent.x, accent.y, accent.z, 0.22f);
  const ImVec4 composite = gui::CompositeColor(fill, bg);
  const ImVec4 fg = gui::TextColorForFill(composite, text_primary, bg);

  const ImVec2 ts = ImGui::CalcTextSize(text, nullptr, true);
  const float pad_x = em * 0.52f;
  const float pad_y = em * 0.18f;
  const ImVec2 size(ts.x + pad_x * 2.0f, ts.y + pad_y * 2.0f);
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  ImGui::Dummy(size);
  if (ImGui::IsRectVisible(p0, ImVec2(p0.x + size.x, p0.y + size.y))) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float rounding = em * 0.45f;
    draw->AddRectFilled(p0, ImVec2(p0.x + size.x, p0.y + size.y),
                        ImGui::ColorConvertFloat4ToU32(fill), rounding);
    draw->AddRect(p0, ImVec2(p0.x + size.x, p0.y + size.y),
                  ImGui::ColorConvertFloat4ToU32(
                      ImVec4(accent.x, accent.y, accent.z, 0.65f)),
                  rounding, 1.0f);
    draw->AddText(ImVec2(p0.x + pad_x, p0.y + pad_y),
                  ImGui::ColorConvertFloat4ToU32(fg), text);
  }
}

void DrawCheckBadge(const std::string& state) {
  if (state == "ran") {
    DrawSemanticBadge("ran", gui::ButtonType::Success);
    return;
  }
  if (state == "skipped") {
    DrawSemanticBadge("skipped", gui::ButtonType::Default);
    return;
  }
  DrawSemanticBadge(state.c_str(), gui::ButtonType::Warning);
}

void DrawOptionalBool(const char* label, const std::optional<bool>& flag) {
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::Text("  %s", label);
  }
  const char* val_str = flag.has_value() ? CheckStr(*flag) : "-";
  SameLineIfFits(ImGui::CalcTextSize(val_str).x);
  if (flag.has_value()) {
    ImGui::TextColored(BoolColor(*flag), "%s", val_str);
    return;
  }
  ImGui::TextColored(gui::GetDisabledColor(), "%s", val_str);
}

bool LoadJsonSummaryFile(const std::string& path, Json* out) {
  if (path.empty()) {
    return false;
  }
  std::ifstream file(path);
  if (!file.is_open()) {
    return false;
  }
  try {
    file >> *out;
    return true;
  } catch (...) {
    return false;
  }
}

std::string ExtractFirstLintRef(const Json& lint) {
  if (!lint.contains("errors") || !lint["errors"].is_array() ||
      lint["errors"].empty()) {
    return "";
  }
  const auto& first = lint["errors"].front();
  if (!first.is_object()) {
    return "";
  }
  const std::string file = first.value("file", "");
  if (file.empty()) {
    return "";
  }
  const int line = first.value("line", 0);
  return line > 0 ? absl::StrFormat("%s:%d", file, line) : file;
}

}  // namespace

OracleValidationPanel::~OracleValidationPanel() {
  if (pending_.valid()) {
    pending_.wait();
  }
}

std::string OracleValidationPanel::GetId() const {
  return "oracle.validation";
}

std::string OracleValidationPanel::GetDisplayName() const {
  return "Hack Validation";
}

std::string OracleValidationPanel::GetIcon() const {
  return ICON_MD_VERIFIED_USER;
}

std::string OracleValidationPanel::GetEditorCategory() const {
  return "Agent";
}

std::string OracleValidationPanel::GetWorkflowGroup() const {
  return "Validation";
}

std::string OracleValidationPanel::GetWorkflowLabel() const {
  return "Hack Validation";
}

std::string OracleValidationPanel::GetWorkflowDescription() const {
  return "Run project validation and readiness checks for the active hack";
}

bool OracleValidationPanel::IsEnabled() const {
  auto* project = ContentRegistry::Context::current_project();
  auto* backend = ContentRegistry::Context::hack_validation_backend();
  return project != nullptr && project->project_opened() && backend != nullptr;
}

std::string OracleValidationPanel::GetDisabledTooltip() const {
  return "Validation backend is not available for the active hack project";
}

WindowLifecycle OracleValidationPanel::GetWindowLifecycle() const {
  return WindowLifecycle::CrossEditor;
}

float OracleValidationPanel::GetPreferredWidth() const {
  return 540.0f;
}

void OracleValidationPanel::Draw(bool* p_open) {
  (void)p_open;
  if (!IsEnabled()) {
    gui::DrawEmptyState({ICON_MD_VERIFIED_USER, "Validation Unavailable",
                         GetDisabledTooltip().c_str(), nullptr, nullptr, true});
    return;
  }
  PollPendingResult();
  DrawHeaderBar();
  ImGui::Separator();
  DrawActionButtons();
  DrawOptions();
  ImGui::Separator();
  DrawResults();
}

void OracleValidationPanel::DrawHeaderBar() {
  const float em = EmSize();
  const ImGuiStyle& style = ImGui::GetStyle();
  gui::StyleVarGuard btn_vars({
      {ImGuiStyleVar_FramePadding, ImVec2(em * 0.55f, em * 0.28f)},
      {ImGuiStyleVar_FrameRounding, em * 0.35f},
  });

  if (ImGui::Button(ICON_MD_APPS " Panels##ValPanels")) {
    ImGui::OpenPopup("##val_panels_popup");
  }
  DrawWorkflowMenuPopup();

  const char* opts_lbl = ICON_MD_TUNE " View##ValViewOpts";
  const float opts_w =
      ImGui::CalcTextSize("View").x + em * 1.3f + style.FramePadding.x * 2.0f;
  SameLineIfFits(opts_w);
  if (ImGui::Button(opts_lbl)) {
    ImGui::OpenPopup("##val_view_opts");
  }
  if (ImGui::BeginPopup("##val_view_opts")) {
    ImGui::Checkbox("Hover details (Alt)##ValidationHover",
                    &show_hover_details_);
    ImGui::EndPopup();
  }

  const std::string rom_short =
      rom_path_.empty() ? std::string("ROM: (unset)")
                        : std::filesystem::path(rom_path_).filename().string();
  const std::string cfg_summary = absl::StrFormat(
      "%s  ·  doctor: %s/%s", rom_short, doctor_profile_, doctor_mode_);
  SameLineIfFits(ImGui::CalcTextSize(cfg_summary.c_str()).x);
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", cfg_summary.c_str());
  }
}

void OracleValidationPanel::DrawWorkflowMenuPopup() {
  if (!ImGui::BeginPopup("##val_panels_popup")) {
    return;
  }
  struct NavEntry {
    const char* icon;
    const char* label;
    const char* id;
  };
  static constexpr NavEntry kEntries[] = {
      {ICON_MD_ASSIGNMENT, "Plan Overview", "planning.overview"},
      {ICON_MD_TIMELINE, "Item Progression", "oracle.item_progression"},
      {ICON_MD_PUBLIC, "World Atlas", "oracle.world_atlas"},
      {ICON_MD_SCIENCE, "Apothecary", "oracle.apothecary"},
      {ICON_MD_ACCOUNT_TREE, "Story Event Graph", "oracle.story_event_graph"},
      {ICON_MD_DASHBOARD, "Progression State", "oracle.progression_dashboard"},
      {ICON_MD_VIEW_MODULE, "Menu Inspector", "oracle.menu_inspector"},
      {ICON_MD_STICKY_NOTE_2, "Annotations", "oracle.annotations"},
      {ICON_MD_COLLECTIONS_BOOKMARK, "Sheet Browser",
       "graphics.sheet_browser_v2"},
      {ICON_MD_COLLECTIONS, "Project Assets", "graphics.project_assets"},
  };
  for (const auto& e : kEntries) {
    if (ImGui::MenuItem(absl::StrFormat("%s %s", e.icon, e.label).c_str())) {
      if (std::string_view(e.id) == "graphics.sheet_browser_v2") {
        RequestCatalogTileBrowserFocus({});
      }
      OpenWorkflowPanel(e.id);
    }
  }
  ImGui::EndPopup();
}

std::string OracleValidationPanel::DefaultRomPath() {
  if (auto* project = ContentRegistry::Context::current_project();
      project && !project->rom_filename.empty()) {
    return project->rom_filename;
  }
  if (auto* rom = ContentRegistry::Context::rom(); rom && rom->is_loaded()) {
    return rom->filename();
  }
  return "roms/zelda3.sfc";
}

void OracleValidationPanel::PollPendingResult() {
  if (!running_) {
    return;
  }
  if (pending_.wait_for(std::chrono::milliseconds(0)) !=
      std::future_status::ready) {
    return;
  }
  last_result_ = pending_.get();
  running_ = false;
  status_message_ = last_result_->command_ok ? "Completed." : "Failed.";
  z3dk_cache_.last_poll_time = -10.0;
}

Rom* OracleValidationPanel::GetRom() const {
  return ContentRegistry::Context::rom();
}

void OracleValidationPanel::LaunchRun(oracle_validation::RunMode mode) {
  if (running_) {
    return;
  }

  oracle_validation::SmokeOptions smoke_opts;
  smoke_opts.rom_path = rom_path_;
  smoke_opts.min_d6_track_rooms = min_d6_track_rooms_;
  smoke_opts.strict_readiness =
      (mode == oracle_validation::RunMode::kStrictReadiness);
  if (write_report_ && !report_path_.empty()) {
    smoke_opts.report_path = report_path_;
  }

  oracle_validation::PreflightOptions preflight_opts;
  preflight_opts.rom_path = rom_path_;
  preflight_opts.required_collision_rooms = required_collision_rooms_;
  if (write_report_ && !report_path_.empty()) {
    preflight_opts.report_path = report_path_;
  }

  Rom* rom_context = nullptr;
  if (rom_path_.empty()) {
    rom_context = GetRom();
  }

  running_ = true;
  status_message_ = "Running...";

  oracle_validation::DoctorOptions doctor_opts;
  doctor_opts.rom_path = rom_path_;
  doctor_opts.profile = doctor_profile_;
  doctor_opts.mode = doctor_mode_;
  doctor_opts.baseline_path = baseline_path_;
  if (auto* project = ContentRegistry::Context::current_project()) {
    doctor_opts.project_path = project->filepath;
    if (!project->code_folder.empty()) {
      doctor_opts.code_folder = project->GetAbsolutePath(project->code_folder);
    }
  }

  pending_ = std::async(std::launch::async, [mode, smoke_opts, preflight_opts,
                                             doctor_opts, rom_context]() {
    if (auto* backend = ContentRegistry::Context::hack_validation_backend()) {
      if (mode == oracle_validation::RunMode::kDoctor) {
        return backend->RunDoctor(doctor_opts, rom_context);
      }
      return backend->RunValidation(mode, smoke_opts, preflight_opts,
                                    rom_context);
    }

    oracle_validation::OracleRunResult result;
    result.mode = mode;
    result.timestamp = oracle_validation::CurrentTimestamp();
    result.error_message = "No hack workflow backend registered";
    result.status_code = absl::StatusCode::kFailedPrecondition;
    return result;
  });
}

void OracleValidationPanel::DrawOptions() {
  const float em = EmSize();
  const ImGuiStyle& style = ImGui::GetStyle();
  if (rom_path_.empty()) {
    ImGui::SetNextItemOpen(true, ImGuiCond_Once);
  }
  if (!ImGui::CollapsingHeader(tr("Run Options"))) {
    return;
  }

  const char* rom_label = tr("ROM Path");
  const char* from_rom_label = tr("From ROM");
  const float from_rom_w = ButtonWidth(from_rom_label);
  const float avail_x = ImGui::GetContentRegionAvail().x;
  const bool rom_same_line = avail_x - VisibleLabelReserve(rom_label) -
                                 style.ItemSpacing.x - from_rom_w >=
                             em * 8.0f;
  if (rom_same_line) {
    const float max_rom_w =
        std::max(1.0f, avail_x - VisibleLabelReserve(rom_label) -
                           style.ItemSpacing.x - from_rom_w);
    ImGui::SetNextItemWidth(std::min(max_rom_w, em * 20.0f));
  } else {
    ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(rom_label, 20.0f));
  }
  ImGui::InputText(rom_label, &rom_path_);
  if (rom_same_line) {
    ImGui::SameLine();
  }
  if (ImGui::Button(from_rom_label)) {
    rom_path_ = DefaultRomPath();
  }

  DrawResponsiveInputInt(tr("Min D6 track rooms"), "##MinD6TrackRooms",
                         &min_d6_track_rooms_, 6.0f);
  if (min_d6_track_rooms_ < 0) {
    min_d6_track_rooms_ = 0;
  }

  const char* preflight_sep =
      (ImGui::GetContentRegionAvail().x > 1.0f &&
       ImGui::CalcTextSize(tr("Preflight options")).x +
               ImGui::GetStyle().SeparatorTextPadding.x * 2.0f >
           ImGui::GetContentRegionAvail().x)
          ? tr("Preflight")
          : tr("Preflight options");
  ImGui::SeparatorText(preflight_sep);
  ImGui::SetNextItemWidth(
      ResponsiveLabeledItemWidth(tr("Required rooms"), 13.0f));
  ImGui::InputText(tr("Required rooms"), &required_collision_rooms_);
  const char* rooms_hint = tr("(e.g. 0x25,0x27)");
  SameLineIfFits(ImGui::CalcTextSize(rooms_hint).x);
  ImGui::TextDisabled("%s", rooms_hint);

  ImGui::SeparatorText(tr("Doctor"));
  const char* profiles[] = {"fast", "beta", "full"};
  int profile_index = doctor_profile_ == "full"   ? 2
                      : doctor_profile_ == "beta" ? 1
                                                  : 0;
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(tr("Profile"), 7.5f));
  if (ImGui::Combo(tr("Profile"), &profile_index, profiles, 3)) {
    doctor_profile_ = profiles[profile_index];
  }
  const char* modes[] = {"auto", "base", "built"};
  int mode_index = doctor_mode_ == "built" ? 2 : doctor_mode_ == "base" ? 1 : 0;
  SameLineIfFits(LabeledControlWidth(tr("Mode"), em * 7.5f));
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(tr("Mode"), 7.5f));
  if (ImGui::Combo(tr("Mode"), &mode_index, modes, 3)) {
    doctor_mode_ = modes[mode_index];
  }
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(tr("Baseline"), 18.0f));
  ImGui::InputText(tr("Baseline"), &baseline_path_);

  const std::string write_report_full =
      std::string(tr("Write report file")) + "###WriteReportFile";
  const char* write_report_label = (ImGui::GetContentRegionAvail().x > 1.0f &&
                                    CheckboxWidth(tr("Write report file")) >
                                        ImGui::GetContentRegionAvail().x)
                                       ? "Write report###WriteReportFile"
                                       : write_report_full.c_str();
  ImGui::Checkbox(write_report_label, &write_report_);
  if (write_report_) {
    ImGui::SetNextItemWidth(
        ResponsiveLabeledItemWidth(tr("Report path"), 18.0f));
    ImGui::InputText(tr("Report path"), &report_path_);
  }
}

void OracleValidationPanel::DrawActionButtons() {
  Rom* rom = GetRom();
  const bool rom_missing =
      (rom == nullptr || !rom->is_loaded()) && rom_path_.empty();
  {
    gui::DisabledScope disabled(rom_missing || running_);
    const char* smoke_label =
        ResponsiveButtonLabel("Run Structural Smoke###RunStructural",
                              ButtonWidth("Structural Smoke###RunStructural") >
                                          ImGui::GetContentRegionAvail().x &&
                                      ImGui::GetContentRegionAvail().x > 1.0f
                                  ? "Smoke###RunStructural"
                                  : "Structural Smoke###RunStructural");
    if (ImGui::Button(smoke_label)) {
      LaunchRun(oracle_validation::RunMode::kStructural);
    }
    const char* strict_label =
        ResponsiveButtonLabel("Run Strict Readiness###RunStrict",
                              ButtonWidth("Strict Readiness###RunStrict") >
                                          ImGui::GetContentRegionAvail().x &&
                                      ImGui::GetContentRegionAvail().x > 1.0f
                                  ? "Strict###RunStrict"
                                  : "Strict Readiness###RunStrict");
    SameLineIfFits(ButtonWidth(strict_label));
    if (ImGui::Button(strict_label)) {
      LaunchRun(oracle_validation::RunMode::kStrictReadiness);
    }
    const char* preflight_label =
        ResponsiveButtonLabel("Run Oracle Preflight###RunPreflight",
                              ButtonWidth("Oracle Preflight###RunPreflight") >
                                          ImGui::GetContentRegionAvail().x &&
                                      ImGui::GetContentRegionAvail().x > 1.0f
                                  ? "Preflight###RunPreflight"
                                  : "Oracle Preflight###RunPreflight");
    SameLineIfFits(ButtonWidth(preflight_label));
    if (ImGui::Button(preflight_label)) {
      LaunchRun(oracle_validation::RunMode::kPreflight);
    }
    const char* doctor_label =
        ResponsiveButtonLabel(tr("Run Doctor"), "Doctor###RunDoctor");
    SameLineIfFits(ButtonWidth(doctor_label));
    if (ImGui::Button(doctor_label)) {
      LaunchRun(oracle_validation::RunMode::kDoctor);
    }
  }

  if (running_) {
    SameLineIfFits(ImGui::CalcTextSize(status_message_.c_str()).x);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetWarningColor(), "%s", status_message_.c_str());
  }
  if (rom_missing) {
    const char* missing_msg = tr("Load a ROM first");
    SameLineIfFits(ImGui::CalcTextSize(missing_msg).x);
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(gui::GetErrorColor(), "%s", missing_msg);
  }
}

void OracleValidationPanel::DrawResults() {
  if (!last_result_.has_value()) {
    gui::DrawEmptyState({ICON_MD_VERIFIED, "No Validation Results",
                         "Run Smoke Check, Preflight, or Doctor above to audit "
                         "ROM readiness.",
                         nullptr, nullptr, true});
    DrawZ3dkArtifactSummary();
    return;
  }
  const auto& result = *last_result_;

  const char* mode_label =
      result.mode == oracle_validation::RunMode::kDoctor ? "Oracle Doctor"
      : result.mode == oracle_validation::RunMode::kPreflight
          ? "Oracle Preflight"
          : (result.mode == oracle_validation::RunMode::kStrictReadiness
                 ? "Strict Readiness Smoke"
                 : "Structural Smoke");
  const bool overall_ok =
      result.doctor.has_value() ? result.doctor->ok
      : result.smoke.has_value()
          ? result.smoke->ok
          : (result.preflight.has_value() && result.preflight->ok);

  DrawSemanticBadge(
      overall_ok ? "PASS" : "FAIL",
      overall_ok ? gui::ButtonType::Success : gui::ButtonType::Error,
      /*solid=*/true);
  SameLineIfFits(ImGui::CalcTextSize(mode_label).x);
  ImGui::TextUnformatted(mode_label);
  const float ts_spacing = ImGui::GetStyle().ItemSpacing.x * 2.0f;
  SameLineIfFits(ImGui::CalcTextSize(result.timestamp.c_str()).x, ts_spacing);
  ImGui::TextColored(gui::GetDisabledColor(), "%s", result.timestamp.c_str());

  const float copy_w = ImGui::GetFrameHeight();
  const float cli_avail = ImGui::GetContentRegionAvail().x;
  const float sp = ImGui::GetStyle().ItemSpacing.x;
  ImGui::SetNextItemWidth(std::max(1.0f, cli_avail - copy_w - sp));
  ImGui::InputText("##cli_cmd", const_cast<char*>(result.cli_command.c_str()),
                   result.cli_command.size() + 1, ImGuiInputTextFlags_ReadOnly);
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_CONTENT_COPY "##CopyValidationCli",
                              copy_w)) {
    ImGui::SetClipboardText(result.cli_command.c_str());
  }
  if (ImGui::IsItemHovered() && ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::SetTooltip("%s", tr("Copy CLI command"));
  }

  if (!result.error_message.empty()) {
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextColored(gui::GetErrorColor(), ICON_MD_ERROR " %s",
                         result.error_message.c_str());
      ImGui::TextDisabled("%s", tr("Hint: check that the ROM is loaded and the "
                                   "command is available."));
    }
    DrawRawOutput(result);
    DrawZ3dkArtifactSummary();
    return;
  }

  if (result.json_parse_failed) {
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextColored(gui::GetWarningColor(),
                         ICON_MD_WARNING " JSON parse failed - raw output:");
    }
    DrawRawOutput(result);
    DrawZ3dkArtifactSummary();
    return;
  }

  if (result.smoke.has_value()) {
    DrawSmokeCards(*result.smoke);
  }
  if (result.preflight.has_value()) {
    DrawPreflightCards(*result.preflight);
  }
  if (result.doctor.has_value()) {
    DrawDoctorResult(*result.doctor);
  }
  DrawZ3dkArtifactSummary();
}

void OracleValidationPanel::JumpToFinding(
    const oracle_validation::DoctorFinding& finding) {
  auto* bus = ContentRegistry::Context::event_bus();
  if (finding.jump_target.has_value()) {
    const auto& jump = *finding.jump_target;
    if (jump.kind == "overworld" && bus != nullptr && jump.id >= 0) {
      if (jump.x >= 0 && jump.y >= 0) {
        bus->Publish(JumpToMapRequestEvent::CreateAt(jump.id, jump.x, jump.y));
      } else {
        bus->Publish(JumpToMapRequestEvent::Create(jump.id));
      }
      return;
    }
    if ((jump.kind == "dungeon" || jump.kind == "room") && bus != nullptr &&
        jump.id >= 0) {
      bus->Publish(JumpToRoomRequestEvent::Create(jump.id));
      return;
    }
    if (jump.kind == "message" && bus != nullptr && jump.id >= 0) {
      bus->Publish(JumpToMessageRequestEvent::Create(jump.id));
      return;
    }
    if (jump.kind == "sprite" && bus != nullptr && jump.id >= 0) {
      bus->Publish(JumpToSpriteDirectoryRequestEvent::Create(jump.id));
      return;
    }
    const std::string target_ref =
        !jump.target.empty()
            ? jump.target
            : (jump.id >= 0 ? std::to_string(jump.id) : finding.location);
    if (!jump.kind.empty() && !target_ref.empty() &&
        DispatchProjectWorkflowTargetJump(jump.kind + ":" + target_ref)
            .dispatched) {
      return;
    }
  }
  if (!finding.location.empty()) {
    if (ResolveWorkflowTarget(finding.location).kind !=
        WorkflowTargetKind::kUnknown) {
      (void)DispatchProjectWorkflowTargetJump(finding.location);
    } else if (finding.location.find(".asm") != std::string::npos) {
      (void)DispatchProjectWorkflowTargetJump("asm:" + finding.location);
    }
  }
}

void OracleValidationPanel::DrawDoctorResult(
    const oracle_validation::DoctorResult& doctor) {
  const float em = EmSize();
  const ImGuiStyle& style = ImGui::GetStyle();
  if (ImGui::CollapsingHeader(tr("Doctor Suites"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    for (const auto& suite : doctor.suites) {
      const bool failed = suite.status == "fail";
      const bool skipped = suite.status == "skipped";
      DrawSemanticBadge(suite.status.c_str(), failed ? gui::ButtonType::Error
                                              : skipped
                                                  ? gui::ButtonType::Default
                                                  : gui::ButtonType::Success);
      const std::string stats =
          absl::StrFormat("%s  %d findings  %d errors  %d warnings", suite.name,
                          suite.findings, suite.errors, suite.warnings);
      SameLineIfFits(ImGui::CalcTextSize(stats.c_str()).x);
      {
        gui::TextWrapScope wrap_scope(0.0f);
        ImGui::TextUnformatted(stats.c_str());
      }
      if (!suite.note.empty()) {
        SameLineIfFits(ImGui::CalcTextSize(suite.note.c_str()).x);
        gui::TextWrapScope wrap_scope(0.0f);
        ImGui::TextDisabled("%s", suite.note.c_str());
      }
    }
  }

  const char* scope_filters[] = {"All", "New Since Baseline"};
  ImGui::SetNextItemWidth(ResponsiveLabeledItemWidth(tr("Scope"), 10.5f));
  ImGui::Combo(tr("Scope"), &finding_filter_, scope_filters, 2);
  const float sev_w = std::max(
      em * 9.5f, ImGui::CalcTextSize("All Severities").x +
                     ImGui::GetFrameHeight() + style.FramePadding.x * 3.0f);
  SameLineIfFits(sev_w);
  const char* sev_filters[] = {"All Severities", "Errors", "Warnings"};
  ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x, sev_w));
  ImGui::Combo("##SeverityFilter", &finding_severity_filter_, sev_filters, 3);
  const float search_w = em * 12.0f;
  SameLineIfFits(search_w);
  ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x, search_w));
  ImGui::InputTextWithHint("##FindingSearch", "Filter findings...",
                           &finding_search_);
  if (finding_filter_ != 0 || finding_severity_filter_ != 0 ||
      !finding_search_.empty()) {
    const float clear_w = ImGui::GetFrameHeight();
    SameLineIfFits(clear_w);
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearDoctorFilters",
                                clear_w)) {
      finding_filter_ = 0;
      finding_severity_filter_ = 0;
      finding_search_.clear();
    }
  }

  const auto& base_rows =
      finding_filter_ == 1 ? doctor.new_findings : doctor.findings;
  const oracle_validation::DoctorFindingFilterOptions filter_opts{
      finding_filter_ == 1, finding_severity_filter_, finding_search_};
  const auto filtered =
      oracle_validation::FilterDoctorFindings(doctor, filter_opts);
  const std::string count_str =
      absl::StrFormat("%zu / %zu", filtered.size(), base_rows.size());
  SameLineIfFits(ImGui::CalcTextSize(count_str.c_str()).x);
  ImGui::TextDisabled("%s", count_str.c_str());

  if (filtered.empty()) {
    gui::DrawEmptyState(
        {ICON_MD_FILTER_ALT_OFF, "No matching findings",
         "No doctor findings match the current scope or filter.", nullptr,
         nullptr, true});
    return;
  }

  const float table_avail = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float sev_col_w = std::min(
      table_avail * 0.25f,
      std::max(em * 6.5f, ImGui::CalcTextSize("CRITICAL").x + em * 1.4f));
  const float jump_col_w =
      std::min(table_avail * 0.20f,
               std::max(em * 4.5f, ButtonWidth(tr("Go")) + em * 0.8f));
  if (ImGui::BeginTable("doctor_findings", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable,
                        ImVec2(0.0f, em * 16.0f))) {
    ImGui::TableSetupColumn(tr("Severity"), ImGuiTableColumnFlags_WidthFixed,
                            sev_col_w);
    ImGui::TableSetupColumn(tr("Key"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Message"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Jump"), ImGuiTableColumnFlags_WidthFixed,
                            jump_col_w);
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < filtered.size(); ++i) {
      const auto& finding = *filtered[i];
      const bool can_jump =
          finding.jump_target.has_value() ||
          (!finding.location.empty() &&
           (ResolveWorkflowTarget(finding.location).kind !=
                WorkflowTargetKind::kUnknown ||
            finding.location.find(".asm") != std::string::npos));
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      const bool is_err = finding.severity == "error" ||
                          finding.severity == "fatal" ||
                          finding.severity == "critical";
      const bool is_warn =
          finding.severity == "warning" || finding.severity == "warn";
      DrawSemanticBadge(finding.severity.c_str(),
                        is_err    ? gui::ButtonType::Error
                        : is_warn ? gui::ButtonType::Warning
                                  : gui::ButtonType::Default);
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(finding.finding_key.c_str());
      ImGui::TableSetColumnIndex(2);
      const std::string row_id = "##finding" + std::to_string(i);
      if (ImGui::Selectable((finding.message + row_id).c_str(), false,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        if (can_jump) {
          JumpToFinding(finding);
        }
      }
      if (ImGui::IsItemHovered() &&
          ShouldShowHoverDetails(show_hover_details_) &&
          !finding.location.empty()) {
        ImGui::SetTooltip("Location: %s", finding.location.c_str());
      }
      ImGui::TableSetColumnIndex(3);
      if (can_jump && ImGui::Button((std::string(tr("Go")) + row_id).c_str())) {
        JumpToFinding(finding);
      }
    }
    ImGui::EndTable();
  }
}

void OracleValidationPanel::DrawSmokeCards(
    const oracle_validation::SmokeResult& smoke) {
  if (ImGui::CollapsingHeader(tr("D4 Zora Temple"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextColored(BoolColor(smoke.d4.structural_ok),
                         tr("  Structural  %s"),
                         CheckStr(smoke.d4.structural_ok));
    }
    ImGui::TextUnformatted(tr("  Required rooms check:"));
    SameLineIfFits(ButtonWidth(smoke.d4.required_rooms_check.c_str()));
    DrawCheckBadge(smoke.d4.required_rooms_check);
    DrawOptionalBool("  Rooms 0x25/0x27 have collision:",
                     smoke.d4.required_rooms_ok);
    SameLineIfFits(ButtonWidth("Room 0x25##smoke_25"));
    if (ImGui::Button("Room 0x25##smoke_25")) {
      (void)DispatchProjectWorkflowTargetJump("room:0x25");
    }
    SameLineIfFits(ButtonWidth("Room 0x27##smoke_27"));
    if (ImGui::Button("Room 0x27##smoke_27")) {
      (void)DispatchProjectWorkflowTargetJump("room:0x27");
    }
  }

  if (ImGui::CollapsingHeader(tr("D6 Goron Mines"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextColored(
          BoolColor(smoke.d6.meets_min_track_rooms),
          tr("  Track rooms  %d / %d  %s"), smoke.d6.track_rooms_found,
          smoke.d6.min_track_rooms,
          smoke.d6.meets_min_track_rooms ? "(ok)" : "(below threshold)");
    }
    ImGui::TextColored(BoolColor(smoke.d6.ok), tr("  Audit command  %s"),
                       CheckStr(smoke.d6.ok));
    SameLineIfFits(ButtonWidth("Open D6##smoke_d6"));
    if (ImGui::Button("Open D6##smoke_d6")) {
      (void)DispatchProjectWorkflowTargetJump("area:D6");
    }
  }

  if (ImGui::CollapsingHeader(tr("D3 Kalyxo Castle"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextUnformatted(tr("  Readiness check:"));
    SameLineIfFits(ButtonWidth(smoke.d3.readiness_check.c_str()));
    DrawCheckBadge(smoke.d3.readiness_check);
    DrawOptionalBool("  Room 0x32 has collision:", smoke.d3.ok);
    SameLineIfFits(ButtonWidth("Room 0x32##smoke_32"));
    if (ImGui::Button("Room 0x32##smoke_32")) {
      (void)DispatchProjectWorkflowTargetJump("room:0x32");
    }
  }
}

void OracleValidationPanel::DrawPreflightCards(
    const oracle_validation::PreflightResult& preflight) {
  if (ImGui::CollapsingHeader(tr("Water Fill"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextColored(BoolColor(preflight.water_fill_region_ok),
                       tr("  Region present  %s"),
                       CheckStr(preflight.water_fill_region_ok));
    ImGui::TextColored(BoolColor(preflight.water_fill_table_ok),
                       tr("  Table valid  %s"),
                       CheckStr(preflight.water_fill_table_ok));
  }

  if (ImGui::CollapsingHeader(tr("Custom Collision"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::TextColored(BoolColor(preflight.custom_collision_maps_ok),
                         tr("  Maps valid  %s"),
                         CheckStr(preflight.custom_collision_maps_ok));
    }
    ImGui::TextUnformatted(tr("  Required rooms check:"));
    SameLineIfFits(ButtonWidth(preflight.required_rooms_check.c_str()));
    DrawCheckBadge(preflight.required_rooms_check);
    DrawOptionalBool("  Required rooms have data:",
                     preflight.required_rooms_ok);
  }

  if (!preflight.errors.empty()) {
    const std::string errors_label = absl::StrFormat(
        "Errors  (%d)###preflight_errors", preflight.error_count);
    if (ImGui::CollapsingHeader(errors_label.c_str())) {
      for (size_t i = 0; i < preflight.errors.size(); ++i) {
        const auto& err = preflight.errors[i];
        {
          gui::TextWrapScope wrap_scope(0.0f);
          ImGui::TextColored(gui::GetErrorColor(), "  [%s]  %s",
                             err.code.c_str(), err.message.c_str());
        }
        if (err.room_id.has_value()) {
          const auto room_num =
              oracle_validation::ParsePreflightRoomId(*err.room_id);
          if (room_num.has_value()) {
            const std::string btn =
                absl::StrFormat("Room %s##pf_err_%zu", *err.room_id, i);
            SameLineIfFits(ButtonWidth(btn.c_str()));
            if (ImGui::Button(btn.c_str())) {
              if (auto* bus = ContentRegistry::Context::event_bus()) {
                bus->Publish(JumpToRoomRequestEvent::Create(*room_num));
              }
            }
          } else {
            const std::string room_est =
                absl::StrFormat(" room %s", err.room_id->c_str());
            SameLineIfFits(ImGui::CalcTextSize(room_est.c_str()).x);
            ImGui::TextColored(gui::GetDisabledColor(), tr(" room %s"),
                               err.room_id->c_str());
          }
        }
      }
    }
  }
}

void OracleValidationPanel::DrawZ3dkArtifactSummary() {
  auto* project = ContentRegistry::Context::current_project();
  if (!project) {
    return;
  }

  const double now = ImGui::GetTime();
  if (z3dk_cache_.project_key != project->filepath ||
      (now - z3dk_cache_.last_poll_time) >= 1.5) {
    z3dk_cache_.project_key = project->filepath;
    z3dk_cache_.last_poll_time = now;

    Json lint;
    z3dk_cache_.has_lint =
        LoadJsonSummaryFile(project->GetZ3dkArtifactPath("lint.json"), &lint);
    if (z3dk_cache_.has_lint) {
      z3dk_cache_.lint_errors =
          lint.contains("errors") && lint["errors"].is_array()
              ? static_cast<int>(lint["errors"].size())
              : 0;
      z3dk_cache_.lint_warnings =
          lint.contains("warnings") && lint["warnings"].is_array()
              ? static_cast<int>(lint["warnings"].size())
              : 0;
      z3dk_cache_.first_lint_ref = ExtractFirstLintRef(lint);
    } else {
      z3dk_cache_.lint_errors = 0;
      z3dk_cache_.lint_warnings = 0;
      z3dk_cache_.first_lint_ref.clear();
    }

    Json annotations;
    z3dk_cache_.has_annotations = LoadJsonSummaryFile(
        project->GetZ3dkArtifactPath("annotations.json"), &annotations);
    z3dk_cache_.annotations_count =
        (z3dk_cache_.has_annotations && annotations.contains("annotations") &&
         annotations["annotations"].is_array())
            ? static_cast<int>(annotations["annotations"].size())
            : 0;

    Json hooks;
    z3dk_cache_.has_hooks =
        LoadJsonSummaryFile(project->GetZ3dkArtifactPath("hooks.json"), &hooks);
    z3dk_cache_.hooks_count =
        (z3dk_cache_.has_hooks && hooks.contains("hooks") &&
         hooks["hooks"].is_array())
            ? static_cast<int>(hooks["hooks"].size())
            : 0;
  }

  if (!z3dk_cache_.has_lint && !z3dk_cache_.has_annotations &&
      !z3dk_cache_.has_hooks) {
    return;
  }

  if (!ImGui::CollapsingHeader(tr("z3dk Artifacts"),
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }

  if (z3dk_cache_.has_lint) {
    {
      gui::TextWrapScope wrap_scope(0.0f);
      ImGui::Text(tr("Lint diagnostics: %d error(s), %d warning(s)"),
                  z3dk_cache_.lint_errors, z3dk_cache_.lint_warnings);
    }
    if (!z3dk_cache_.first_lint_ref.empty()) {
      SameLineIfFits(ButtonWidth("Open ASM##z3dk_lint"));
      if (ImGui::Button("Open ASM##z3dk_lint")) {
        (void)DispatchProjectWorkflowTargetJump("asm:" +
                                                z3dk_cache_.first_lint_ref);
      }
    }
  }
  if (z3dk_cache_.has_annotations) {
    ImGui::Text(tr("Annotations: %d"), z3dk_cache_.annotations_count);
    SameLineIfFits(ButtonWidth("Open Notes##z3dk_ann"));
    if (ImGui::Button("Open Notes##z3dk_ann")) {
      OpenWorkflowPanel("oracle.annotations");
    }
  }
  if (z3dk_cache_.has_hooks) {
    ImGui::Text(tr("Hook/write blocks: %d"), z3dk_cache_.hooks_count);
  }
}

void OracleValidationPanel::DrawRawOutput(
    const oracle_validation::OracleRunResult& result) {
  if (ImGui::CollapsingHeader(tr("Raw Output (diagnostics)"))) {
    ImGui::InputTextMultiline(
        "##raw", const_cast<char*>(result.raw_output.c_str()),
        result.raw_output.size() + 1, ImVec2(-1.0f, EmSize() * 9.0f),
        ImGuiInputTextFlags_ReadOnly);
  }
}

REGISTER_PANEL(OracleValidationPanel);

}  // namespace yaze::editor
