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
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"
#include "util/json.h"

namespace yaze::editor {
namespace {
constexpr ImVec4 kGreen{0.2f, 0.75f, 0.3f, 1.0f};
constexpr ImVec4 kRed{0.85f, 0.2f, 0.2f, 1.0f};
constexpr ImVec4 kYellow{0.85f, 0.75f, 0.1f, 1.0f};
constexpr ImVec4 kGrey{0.55f, 0.55f, 0.55f, 1.0f};

ImVec4 BoolColor(bool flag) {
  return flag ? kGreen : kRed;
}

const char* CheckStr(bool flag) {
  return flag ? "OK" : "X";
}

void DrawCheckBadge(const std::string& state) {
  if (state == "ran") {
    ImGui::TextColored(kGreen, tr("[ran]"));
    return;
  }
  if (state == "skipped") {
    ImGui::TextColored(kGrey, tr("[skipped]"));
    return;
  }
  ImGui::TextColored(kYellow, "[%s]", state.c_str());
}

void DrawOptionalBool(const char* label, const std::optional<bool>& flag) {
  ImGui::Text("  %s", label);
  ImGui::SameLine();
  if (flag.has_value()) {
    ImGui::TextColored(BoolColor(*flag), "%s", CheckStr(*flag));
    return;
  }
  ImGui::TextColored(kGrey, "-");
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

void DrawZ3dkArtifactSummary() {
  auto* project = ContentRegistry::Context::current_project();
  if (!project) {
    return;
  }

  Json lint;
  Json annotations;
  Json hooks;
  const bool has_lint =
      LoadJsonSummaryFile(project->GetZ3dkArtifactPath("lint.json"), &lint);
  const bool has_annotations = LoadJsonSummaryFile(
      project->GetZ3dkArtifactPath("annotations.json"), &annotations);
  const bool has_hooks =
      LoadJsonSummaryFile(project->GetZ3dkArtifactPath("hooks.json"), &hooks);
  if (!has_lint && !has_annotations && !has_hooks) {
    return;
  }

  if (!ImGui::CollapsingHeader(tr("z3dk Artifacts"),
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }

  if (has_lint) {
    const int errors = lint.contains("errors") && lint["errors"].is_array()
                           ? static_cast<int>(lint["errors"].size())
                           : 0;
    const int warnings =
        lint.contains("warnings") && lint["warnings"].is_array()
            ? static_cast<int>(lint["warnings"].size())
            : 0;
    ImGui::Text(tr("Lint diagnostics: %d error(s), %d warning(s)"), errors,
                warnings);
  }
  if (has_annotations) {
    const int count = annotations.contains("annotations") &&
                              annotations["annotations"].is_array()
                          ? static_cast<int>(annotations["annotations"].size())
                          : 0;
    ImGui::Text(tr("Annotations: %d"), count);
  }
  if (has_hooks) {
    const int count = hooks.contains("hooks") && hooks["hooks"].is_array()
                          ? static_cast<int>(hooks["hooks"].size())
                          : 0;
    ImGui::Text(tr("Hook/write blocks: %d"), count);
  }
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
    ImGui::TextDisabled("%s", GetDisabledTooltip().c_str());
    return;
  }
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
    ImGui::TextColored(kYellow, "%s", status_message_.c_str());
  }
  if (rom_missing) {
    ImGui::SameLine();
    ImGui::TextColored(kRed, tr("Load a ROM first"));
  }
}

void OracleValidationPanel::DrawResults() {
  if (!last_result_.has_value()) {
    ImGui::TextDisabled(tr("No results yet. Run a check above."));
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

  ImGui::TextColored(overall_ok ? kGreen : kRed, "%s %s", CheckStr(overall_ok),
                     mode_label);
  ImGui::SameLine(0.0f, 16.0f);
  ImGui::TextColored(kGrey, "%s", result.timestamp.c_str());

  ImGui::SetNextItemWidth(380.0f);
  ImGui::InputText("##cli_cmd", const_cast<char*>(result.cli_command.c_str()),
                   result.cli_command.size() + 1, ImGuiInputTextFlags_ReadOnly);
  ImGui::SameLine();
  if (ImGui::SmallButton(tr("Copy"))) {
    ImGui::SetClipboardText(result.cli_command.c_str());
  }

  if (!result.error_message.empty()) {
    ImGui::TextColored(kRed, ICON_MD_ERROR " %s", result.error_message.c_str());
    ImGui::TextDisabled(
        tr("Hint: check that the ROM is loaded and the command is available."));
    DrawRawOutput(result);
    return;
  }

  if (result.json_parse_failed) {
    ImGui::TextColored(kYellow,
                       ICON_MD_WARNING " JSON parse failed - raw output:");
    DrawRawOutput(result);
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
  if (!finding.jump_target.has_value()) {
    return;
  }
  auto* bus = ContentRegistry::Context::event_bus();
  if (bus == nullptr) {
    return;
  }
  const auto& jump = *finding.jump_target;
  if (jump.kind == "overworld") {
    bus->Publish(JumpToMapRequestEvent::CreateAt(jump.id, jump.x, jump.y));
  } else if (jump.kind == "dungeon") {
    bus->Publish(JumpToRoomRequestEvent::Create(jump.id));
  } else if (jump.kind == "message") {
    bus->Publish(JumpToMessageRequestEvent::Create(jump.id));
  }
}

void OracleValidationPanel::DrawDoctorResult(
    const oracle_validation::DoctorResult& doctor) {
  if (ImGui::CollapsingHeader(tr("Doctor Suites"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    for (const auto& suite : doctor.suites) {
      const bool failed = suite.status == "fail";
      const bool skipped = suite.status == "skipped";
      ImGui::TextColored(failed    ? kRed
                         : skipped ? kGrey
                                   : kGreen,
                         "%s", suite.status.c_str());
      ImGui::SameLine();
      ImGui::Text("%s  %d findings  %d errors  %d warnings", suite.name.c_str(),
                  suite.findings, suite.errors, suite.warnings);
      if (!suite.note.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", suite.note.c_str());
      }
    }
  }

  const char* filters[] = {"All", "New Since Baseline"};
  ImGui::SetNextItemWidth(180.0f);
  ImGui::Combo(tr("Findings"), &finding_filter_, filters, 2);
  const auto& rows =
      finding_filter_ == 1 ? doctor.new_findings : doctor.findings;
  if (ImGui::BeginTable("doctor_findings", 4,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                        ImVec2(0.0f, 220.0f))) {
    ImGui::TableSetupColumn(tr("Severity"), ImGuiTableColumnFlags_WidthFixed,
                            70.0f);
    ImGui::TableSetupColumn(tr("Key"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Message"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(tr("Jump"), ImGuiTableColumnFlags_WidthFixed,
                            50.0f);
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < rows.size(); ++i) {
      const auto& finding = rows[i];
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(finding.severity.c_str());
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(finding.finding_key.c_str());
      ImGui::TableSetColumnIndex(2);
      const std::string row_id = "##finding" + std::to_string(i);
      if (ImGui::Selectable((finding.message + row_id).c_str(), false,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        JumpToFinding(finding);
      }
      ImGui::TableSetColumnIndex(3);
      if (finding.jump_target.has_value() &&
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
  }

  if (ImGui::CollapsingHeader(tr("D3 Kalyxo Castle"),
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Text(tr("  Readiness check:"));
    ImGui::SameLine();
    DrawCheckBadge(smoke.d3.readiness_check);
    DrawOptionalBool("  Room 0x32 has collision:", smoke.d3.ok);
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
      for (const auto& err : preflight.errors) {
        ImGui::TextColored(kRed, "  [%s]  %s", err.code.c_str(),
                           err.message.c_str());
        if (err.room_id.has_value()) {
          ImGui::SameLine();
          ImGui::TextColored(kGrey, tr(" room %s"), err.room_id->c_str());
        }
      }
    }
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
