#include "app/editor/oracle/panels/oracle_validation_panel.h"
#include "util/i18n/tr.h"

#include <chrono>
#include <fstream>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/events/core_events.h"
#include "app/editor/hack/workflow/hack_workflow_backend.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"
#include "util/json.h"

namespace yaze::editor {
namespace {

ImVec4 BoolColor(bool flag) {
  return flag ? gui::GetSuccessColor() : gui::GetErrorColor();
}

const char* CheckStr(bool flag) {
  return flag ? "OK" : "X";
}

void DrawCheckBadge(const std::string& state) {
  if (state == "ran") {
    gui::StatusBadge("ran", gui::ButtonType::Success);
    return;
  }
  if (state == "skipped") {
    gui::StatusBadge("skipped", gui::ButtonType::Default);
    return;
  }
  gui::StatusBadge(state.c_str(), gui::ButtonType::Warning);
}

void DrawOptionalBool(const char* label, const std::optional<bool>& flag) {
  ImGui::Text("  %s", label);
  ImGui::SameLine();
  if (flag.has_value()) {
    ImGui::TextColored(BoolColor(*flag), "%s", CheckStr(*flag));
    return;
  }
  ImGui::TextColored(gui::GetDisabledColor(), "-");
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
  DrawWorkflowPanelStrip("oracle.validation");
  DrawHoverDetailsToggle(&show_hover_details_, "##ValidationHover");
  ImGui::Separator();
  PollPendingResult();
  DrawOptions();
  ImGui::Separator();
  DrawActionButtons();
  ImGui::Separator();
  DrawResults();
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
  ImGui::SeparatorText(tr("Options"));

  ImGui::SetNextItemWidth(320.0f);
  ImGui::InputText(tr("ROM Path"), &rom_path_);
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("From ROM"))) {
    rom_path_ = DefaultRomPath();
  }

  ImGui::SetNextItemWidth(80.0f);
  ImGui::InputInt(tr("Min D6 track rooms"), &min_d6_track_rooms_);
  if (min_d6_track_rooms_ < 0) {
    min_d6_track_rooms_ = 0;
  }

  ImGui::SeparatorText(tr("Preflight options"));
  ImGui::SetNextItemWidth(200.0f);
  ImGui::InputText(tr("Required rooms"), &required_collision_rooms_);
  ImGui::SameLine();
  ImGui::TextDisabled(tr("(e.g. 0x25,0x27)"));

  ImGui::SeparatorText(tr("Doctor"));
  const char* profiles[] = {"fast", "beta", "full"};
  int profile_index = doctor_profile_ == "full"   ? 2
                      : doctor_profile_ == "beta" ? 1
                                                  : 0;
  ImGui::SetNextItemWidth(120.0f);
  if (ImGui::Combo(tr("Profile"), &profile_index, profiles, 3)) {
    doctor_profile_ = profiles[profile_index];
  }
  ImGui::SameLine();
  const char* modes[] = {"auto", "base", "built"};
  int mode_index = doctor_mode_ == "built" ? 2 : doctor_mode_ == "base" ? 1 : 0;
  ImGui::SetNextItemWidth(120.0f);
  if (ImGui::Combo(tr("Mode"), &mode_index, modes, 3)) {
    doctor_mode_ = modes[mode_index];
  }
  ImGui::SetNextItemWidth(280.0f);
  ImGui::InputText(tr("Baseline"), &baseline_path_);

  ImGui::Checkbox(tr("Write report file"), &write_report_);
  if (write_report_) {
    ImGui::SetNextItemWidth(280.0f);
    ImGui::InputText(tr("Report path"), &report_path_);
  }
}

void OracleValidationPanel::DrawActionButtons() {
  Rom* rom = GetRom();
  const bool rom_missing =
      (rom == nullptr || !rom->is_loaded()) && rom_path_.empty();
  {
    gui::DisabledScope disabled(rom_missing || running_);
    if (ImGui::Button(tr("Run Structural Smoke"))) {
      LaunchRun(oracle_validation::RunMode::kStructural);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Run Strict Readiness"))) {
      LaunchRun(oracle_validation::RunMode::kStrictReadiness);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Run Oracle Preflight"))) {
      LaunchRun(oracle_validation::RunMode::kPreflight);
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Run Doctor"))) {
      LaunchRun(oracle_validation::RunMode::kDoctor);
    }
  }

  if (running_) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetWarningColor(), "%s", status_message_.c_str());
  }
  if (rom_missing) {
    ImGui::SameLine();
    ImGui::TextColored(gui::GetErrorColor(), tr("Load a ROM first"));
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

  gui::StatusBadge(overall_ok ? "PASS" : "FAIL", overall_ok
                                                     ? gui::ButtonType::Success
                                                     : gui::ButtonType::Error);
  ImGui::SameLine();
  ImGui::TextUnformatted(mode_label);
  ImGui::SameLine(0.0f, 16.0f);
  ImGui::TextColored(gui::GetDisabledColor(), "%s", result.timestamp.c_str());

  ImGui::SetNextItemWidth(380.0f);
  ImGui::InputText("##cli_cmd", const_cast<char*>(result.cli_command.c_str()),
                   result.cli_command.size() + 1, ImGuiInputTextFlags_ReadOnly);
  ImGui::SameLine();
  if (gui::CenteredIconButton(ICON_MD_CONTENT_COPY "##CopyValidationCli",
                              ImGui::GetFrameHeight())) {
    ImGui::SetClipboardText(result.cli_command.c_str());
  }
  if (ImGui::IsItemHovered() && ShouldShowHoverDetails(show_hover_details_)) {
    ImGui::SetTooltip("%s", tr("Copy CLI command"));
  }

  if (!result.error_message.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), ICON_MD_ERROR " %s",
                       result.error_message.c_str());
    ImGui::TextDisabled(
        tr("Hint: check that the ROM is loaded and the command is available."));
    DrawRawOutput(result);
    DrawZ3dkArtifactSummary();
    return;
  }

  if (result.json_parse_failed) {
    ImGui::TextColored(gui::GetWarningColor(),
                       ICON_MD_WARNING " JSON parse failed - raw output:");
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
  if (ImGui::CollapsingHeader(tr("Doctor Suites"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    for (const auto& suite : doctor.suites) {
      const bool failed = suite.status == "fail";
      const bool skipped = suite.status == "skipped";
      gui::StatusBadge(suite.status.c_str(), failed ? gui::ButtonType::Error
                                             : skipped
                                                 ? gui::ButtonType::Default
                                                 : gui::ButtonType::Success);
      ImGui::SameLine();
      ImGui::Text("%s  %d findings  %d errors  %d warnings", suite.name.c_str(),
                  suite.findings, suite.errors, suite.warnings);
      if (!suite.note.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", suite.note.c_str());
      }
    }
  }

  const char* scope_filters[] = {"All", "New Since Baseline"};
  ImGui::SetNextItemWidth(160.0f);
  ImGui::Combo(tr("Scope"), &finding_filter_, scope_filters, 2);
  ImGui::SameLine();
  const char* sev_filters[] = {"All Severities", "Errors", "Warnings"};
  ImGui::SetNextItemWidth(130.0f);
  ImGui::Combo("##SeverityFilter", &finding_severity_filter_, sev_filters, 3);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(180.0f);
  ImGui::InputTextWithHint("##FindingSearch", "Filter findings...",
                           &finding_search_);
  if (finding_filter_ != 0 || finding_severity_filter_ != 0 ||
      !finding_search_.empty()) {
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_CLEAR "##ClearDoctorFilters",
                                ImGui::GetFrameHeight())) {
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
  ImGui::SameLine();
  ImGui::TextDisabled("%zu / %zu", filtered.size(), base_rows.size());

  if (filtered.empty()) {
    gui::DrawEmptyState(
        {ICON_MD_FILTER_ALT_OFF, "No matching findings",
         "No doctor findings match the current scope or filter.", nullptr,
         nullptr, true});
    return;
  }

  if (ImGui::BeginTable("doctor_findings", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                        ImVec2(0.0f, 220.0f))) {
    ImGui::TableSetupColumn(tr("Severity"), ImGuiTableColumnFlags_WidthFixed,
                            78.0f);
    ImGui::TableSetupColumn(tr("Key"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Message"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Jump"), ImGuiTableColumnFlags_WidthFixed,
                            50.0f);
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
      gui::StatusBadge(finding.severity.c_str(),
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
      if (can_jump &&
          ImGui::SmallButton((std::string(tr("Go")) + row_id).c_str())) {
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
    ImGui::TextColored(BoolColor(smoke.d4.structural_ok),
                       tr("  Structural  %s"),
                       CheckStr(smoke.d4.structural_ok));
    ImGui::Text(tr("  Required rooms check:"));
    ImGui::SameLine();
    DrawCheckBadge(smoke.d4.required_rooms_check);
    DrawOptionalBool("  Rooms 0x25/0x27 have collision:",
                     smoke.d4.required_rooms_ok);
    ImGui::SameLine();
    if (ImGui::SmallButton("Room 0x25##smoke_25")) {
      (void)DispatchProjectWorkflowTargetJump("room:0x25");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Room 0x27##smoke_27")) {
      (void)DispatchProjectWorkflowTargetJump("room:0x27");
    }
  }

  if (ImGui::CollapsingHeader(tr("D6 Goron Mines"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextColored(
        BoolColor(smoke.d6.meets_min_track_rooms),
        tr("  Track rooms  %d / %d  %s"), smoke.d6.track_rooms_found,
        smoke.d6.min_track_rooms,
        smoke.d6.meets_min_track_rooms ? "(ok)" : "(below threshold)");
    ImGui::TextColored(BoolColor(smoke.d6.ok), tr("  Audit command  %s"),
                       CheckStr(smoke.d6.ok));
    ImGui::SameLine();
    if (ImGui::SmallButton("Open D6##smoke_d6")) {
      (void)DispatchProjectWorkflowTargetJump("area:D6");
    }
  }

  if (ImGui::CollapsingHeader(tr("D3 Kalyxo Castle"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Text(tr("  Readiness check:"));
    ImGui::SameLine();
    DrawCheckBadge(smoke.d3.readiness_check);
    DrawOptionalBool("  Room 0x32 has collision:", smoke.d3.ok);
    ImGui::SameLine();
    if (ImGui::SmallButton("Room 0x32##smoke_32")) {
      (void)DispatchProjectWorkflowTargetJump("room:0x32");
    }
  }
}

void OracleValidationPanel::DrawPreflightCards(
    const oracle_validation::PreflightResult& preflight) {
  if (ImGui::CollapsingHeader(tr("Water Fill"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextColored(BoolColor(preflight.water_fill_region_ok),
                       tr("  Region present  %s"),
                       CheckStr(preflight.water_fill_region_ok));
    ImGui::TextColored(BoolColor(preflight.water_fill_table_ok),
                       tr("  Table valid  %s"),
                       CheckStr(preflight.water_fill_table_ok));
  }

  if (ImGui::CollapsingHeader(tr("Custom Collision"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextColored(BoolColor(preflight.custom_collision_maps_ok),
                       tr("  Maps valid  %s"),
                       CheckStr(preflight.custom_collision_maps_ok));
    ImGui::Text(tr("  Required rooms check:"));
    ImGui::SameLine();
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
        ImGui::TextColored(gui::GetErrorColor(), "  [%s]  %s", err.code.c_str(),
                           err.message.c_str());
        if (err.room_id.has_value()) {
          ImGui::SameLine();
          const auto room_num =
              oracle_validation::ParsePreflightRoomId(*err.room_id);
          if (room_num.has_value()) {
            const std::string btn =
                absl::StrFormat("Room %s##pf_err_%zu", *err.room_id, i);
            if (ImGui::SmallButton(btn.c_str())) {
              if (auto* bus = ContentRegistry::Context::event_bus()) {
                bus->Publish(JumpToRoomRequestEvent::Create(*room_num));
              }
            }
          } else {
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
    ImGui::Text(tr("Lint diagnostics: %d error(s), %d warning(s)"),
                z3dk_cache_.lint_errors, z3dk_cache_.lint_warnings);
    if (!z3dk_cache_.first_lint_ref.empty()) {
      ImGui::SameLine();
      if (ImGui::SmallButton("Open ASM##z3dk_lint")) {
        (void)DispatchProjectWorkflowTargetJump("asm:" +
                                                z3dk_cache_.first_lint_ref);
      }
    }
  }
  if (z3dk_cache_.has_annotations) {
    ImGui::Text(tr("Annotations: %d"), z3dk_cache_.annotations_count);
    ImGui::SameLine();
    if (ImGui::SmallButton("Open Notes##z3dk_ann")) {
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
        result.raw_output.size() + 1, ImVec2(-1.0f, 120.0f),
        ImGuiInputTextFlags_ReadOnly);
  }
}

REGISTER_PANEL(OracleValidationPanel);

}  // namespace yaze::editor
