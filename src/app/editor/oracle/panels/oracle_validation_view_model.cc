#include "app/editor/oracle/panels/oracle_validation_view_model.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>

#include "app/editor/oracle/story_event_graph_navigation.h"
#include "nlohmann/json.hpp"

namespace yaze::editor::oracle_validation {
namespace {
using json = nlohmann::json;
}  // namespace

std::string CurrentTimestamp() {
  const auto now = std::chrono::system_clock::now();
  const auto t = std::chrono::system_clock::to_time_t(now);
  char buf[32];
  struct tm tm_utc{};
#ifdef _WIN32
  gmtime_s(&tm_utc, &t);
#else
  gmtime_r(&t, &tm_utc);
#endif
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
  return buf;
}

std::vector<std::string> BuildSmokeArgs(const SmokeOptions& opts) {
  std::vector<std::string> args;
  if (!opts.rom_path.empty()) {
    args.push_back("--rom=" + opts.rom_path);
  }
  if (opts.strict_readiness) {
    args.push_back("--strict-readiness");
  }
  if (opts.min_d6_track_rooms != 0) {
    args.push_back("--min-d6-track-rooms=" +
                   std::to_string(opts.min_d6_track_rooms));
  }
  args.push_back("--format=json");
  if (!opts.report_path.empty()) {
    args.push_back("--report=" + opts.report_path);
  }
  return args;
}

std::vector<std::string> BuildPreflightArgs(const PreflightOptions& opts) {
  std::vector<std::string> args;
  if (!opts.rom_path.empty()) {
    args.push_back("--rom=" + opts.rom_path);
  }
  if (!opts.required_collision_rooms.empty()) {
    args.push_back("--required-collision-rooms=" +
                   opts.required_collision_rooms);
  }
  if (opts.require_write_support) {
    args.push_back("--require-write-support");
  }
  if (opts.skip_collision_maps) {
    args.push_back("--skip-collision-maps");
  }
  args.push_back("--format=json");
  if (!opts.report_path.empty()) {
    args.push_back("--report=" + opts.report_path);
  }
  return args;
}

std::vector<std::string> BuildDoctorArgs(const DoctorOptions& opts) {
  std::vector<std::string> args;
  if (!opts.project_path.empty()) {
    args.push_back("--project=" + opts.project_path);
  }
  if (!opts.rom_path.empty()) {
    args.push_back("--rom=" + opts.rom_path);
  }
  if (!opts.profile.empty()) {
    args.push_back("--profile=" + opts.profile);
  }
  if (!opts.mode.empty()) {
    args.push_back("--mode=" + opts.mode);
  }
  if (!opts.baseline_path.empty()) {
    args.push_back("--baseline=" + opts.baseline_path);
  }
  if (!opts.code_folder.empty()) {
    args.push_back("--code-folder=" + opts.code_folder);
  }
  if (opts.strict) {
    args.push_back("--strict");
  }
  args.push_back("--format=json");
  if (!opts.report_path.empty()) {
    args.push_back("--report=" + opts.report_path);
  }
  return args;
}

namespace {

DoctorFinding ParseDoctorFinding(const json& item, bool is_new) {
  DoctorFinding finding;
  finding.finding_key = item.value("finding_key", "");
  finding.id = item.value("id", "");
  finding.severity = item.value("severity", "");
  finding.message = item.value("message", "");
  finding.location = item.value("location", "");
  finding.suite = item.value("suite", "");
  finding.is_new = is_new;
  if (item.contains("jump_target") && item["jump_target"].is_object()) {
    const auto& jump = item["jump_target"];
    std::string target_str = jump.value("target", "");
    if (target_str.empty()) {
      target_str = jump.value("asset_id", "");
    }
    if (target_str.empty()) {
      target_str = jump.value("symbol", "");
    }
    if (target_str.empty()) {
      target_str = jump.value("event_id", "");
    }
    finding.jump_target = DoctorJumpTarget{
        jump.value("kind", ""), jump.value("id", -1), jump.value("x", -1),
        jump.value("y", -1), std::move(target_str)};
  }
  return finding;
}

std::vector<DoctorFinding> ParseFindingArray(const json& array, bool is_new) {
  std::vector<DoctorFinding> findings;
  if (!array.is_array()) {
    return findings;
  }
  for (const auto& item : array) {
    if (item.is_object()) {
      findings.push_back(ParseDoctorFinding(item, is_new));
    } else if (item.is_string()) {
      json nested = json::parse(item.get<std::string>(), nullptr, false);
      if (nested.is_object()) {
        findings.push_back(ParseDoctorFinding(nested, is_new));
      }
    }
  }
  return findings;
}

}  // namespace

absl::StatusOr<DoctorResult> ParseDoctorOutput(const std::string& json_str) {
  const auto doc = json::parse(json_str, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    return absl::InvalidArgumentError("ParseDoctorOutput: JSON parse failed");
  }
  const json* root = &doc;
  if (!doc.contains("findings") && !doc.contains("suites")) {
    for (auto it = doc.begin(); it != doc.end(); ++it) {
      if (it.value().is_object() &&
          (it.value().contains("findings") || it.value().contains("suites"))) {
        root = &it.value();
        break;
      }
    }
  }

  DoctorResult result;
  result.ok = root->value("ok", false);
  result.profile = root->value("profile", "");
  result.mode = root->value("mode", "");
  result.rom_sha256 = root->value("rom_sha256", "");
  result.new_error_count = root->value("new_error_count", 0);
  result.total_findings = root->value("total_findings", 0);
  for (const auto& suite : root->value("suites", json::array())) {
    if (!suite.is_object()) {
      continue;
    }
    DoctorSuiteSummary summary;
    summary.name = suite.value("name", "");
    summary.status = suite.value("status", "");
    summary.findings = suite.value("findings", 0);
    summary.errors = suite.value("errors", 0);
    summary.warnings = suite.value("warnings", 0);
    summary.note = suite.value("note", "");
    result.suites.push_back(std::move(summary));
  }
  result.findings =
      ParseFindingArray(root->value("findings", json::array()), false);
  result.new_findings =
      ParseFindingArray(root->value("new_findings", json::array()), true);
  result.baselined_findings = ParseFindingArray(
      root->value("baselined_findings", json::array()), false);
  for (const auto& item : root->value("resolved_findings", json::array())) {
    if (item.is_object()) {
      result.resolved_keys.push_back(item.value("finding_key", ""));
    } else if (item.is_string()) {
      result.resolved_keys.push_back(item.get<std::string>());
    }
  }
  for (auto& finding : result.findings) {
    for (const auto& fresh : result.new_findings) {
      if (!finding.finding_key.empty() &&
          finding.finding_key == fresh.finding_key) {
        finding.is_new = true;
      }
    }
  }
  return result;
}

std::string BuildCliCommand(const std::string& command_name,
                            const std::vector<std::string>& args) {
  std::string cmd = "z3ed " + command_name;
  for (const auto& arg : args) {
    cmd += " " + arg;
  }
  return cmd;
}

absl::StatusOr<SmokeResult> ParseSmokeCheckOutput(const std::string& json_str) {
  const auto doc = json::parse(json_str, nullptr, false);
  if (doc.is_discarded()) {
    return absl::InvalidArgumentError(
        "ParseSmokeCheckOutput: JSON parse failed");
  }

  if (!doc.contains("Oracle Smoke Check")) {
    return absl::InvalidArgumentError(
        "ParseSmokeCheckOutput: missing 'Oracle Smoke Check' key");
  }
  const auto& root = doc.at("Oracle Smoke Check");
  const auto& checks = root.value("checks", json::object());

  SmokeResult r;
  r.ok = root.value("ok", false);
  r.status = root.value("status", "");
  r.strict_readiness = root.value("strict_readiness", false);

  const auto& d4 = checks.value("d4_zora_temple", json::object());
  r.d4.structural_ok = d4.value("structural_ok", false);
  r.d4.required_rooms_check = d4.value("required_rooms_check", "skipped");
  if (d4.contains("required_rooms_ok")) {
    r.d4.required_rooms_ok = d4.at("required_rooms_ok").get<bool>();
  }

  const auto& d6 = checks.value("d6_goron_mines", json::object());
  r.d6.ok = d6.value("ok", false);
  r.d6.track_rooms_found = d6.value("track_rooms_found", 0);
  r.d6.min_track_rooms = d6.value("min_track_rooms", 0);
  r.d6.meets_min_track_rooms = d6.value("meets_min_track_rooms", false);

  const auto& d3 = checks.value("d3_kalyxo_castle", json::object());
  r.d3.readiness_check = d3.value("readiness_check", "skipped");
  if (d3.contains("ok")) {
    r.d3.ok = d3.at("ok").get<bool>();
  }

  return r;
}

absl::StatusOr<PreflightResult> ParsePreflightOutput(
    const std::string& json_str) {
  const auto doc = json::parse(json_str, nullptr, false);
  if (doc.is_discarded()) {
    return absl::InvalidArgumentError(
        "ParsePreflightOutput: JSON parse failed");
  }
  if (!doc.contains("Dungeon Oracle Preflight")) {
    return absl::InvalidArgumentError(
        "ParsePreflightOutput: missing 'Dungeon Oracle Preflight' key");
  }
  const auto& root = doc.at("Dungeon Oracle Preflight");

  PreflightResult r;
  r.ok = root.value("ok", false);
  r.error_count = root.value("error_count", 0);
  r.water_fill_region_ok = root.value("water_fill_region_ok", false);
  r.water_fill_table_ok = root.value("water_fill_table_ok", false);
  r.custom_collision_maps_ok = root.value("custom_collision_maps_ok", false);
  r.required_rooms_check = root.value("required_rooms_check", "skipped");
  if (root.contains("required_rooms_ok")) {
    r.required_rooms_ok = root.at("required_rooms_ok").get<bool>();
  }
  r.status = root.value("status", "");

  for (const auto& e : root.value("errors", json::array())) {
    PreflightError err;
    err.code = e.value("code", "");
    err.message = e.value("message", "");
    err.status_code = e.value("status", "");
    if (e.contains("room_id")) {
      err.room_id = e.at("room_id").get<std::string>();
    }
    r.errors.push_back(std::move(err));
  }

  return r;
}

std::vector<const DoctorFinding*> FilterDoctorFindings(
    const DoctorResult& doctor, const DoctorFindingFilterOptions& options) {
  const auto to_lower = [](std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
      return static_cast<char>(std::tolower(c));
    });
    return text;
  };
  const std::string query = to_lower(options.search);
  const auto& source = options.new_only ? doctor.new_findings : doctor.findings;
  std::vector<const DoctorFinding*> out;
  out.reserve(source.size());
  for (const auto& finding : source) {
    const std::string sev = to_lower(finding.severity);
    if (options.severity_filter == 1 && sev != "error" && sev != "fatal" &&
        sev != "critical") {
      continue;
    }
    if (options.severity_filter == 2 && sev != "warning" && sev != "warn") {
      continue;
    }
    if (!query.empty()) {
      const bool match =
          to_lower(finding.finding_key).find(query) != std::string::npos ||
          to_lower(finding.id).find(query) != std::string::npos ||
          sev.find(query) != std::string::npos ||
          to_lower(finding.message).find(query) != std::string::npos ||
          to_lower(finding.location).find(query) != std::string::npos ||
          to_lower(finding.suite).find(query) != std::string::npos;
      if (!match) {
        continue;
      }
    }
    out.push_back(&finding);
  }
  return out;
}

std::optional<int> ParsePreflightRoomId(const std::string& room_id_text) {
  const auto parsed = ParseStoryEventIntLoose(room_id_text);
  if (!parsed.has_value() || *parsed < 0) {
    return std::nullopt;
  }
  return parsed;
}

}  // namespace yaze::editor::oracle_validation
