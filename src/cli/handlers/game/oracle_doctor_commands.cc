#include "cli/handlers/game/oracle_doctor_commands.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <utility>

#include "absl/flags/declare.h"
#include "absl/flags/flag.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "cli/handlers/game/dungeon_sprite_audits.h"
#include "cli/handlers/game/minecart_commands.h"
#include "cli/handlers/game/oracle_menu_commands.h"
#include "cli/handlers/game/oracle_smoke_check_commands.h"
#include "cli/handlers/game/progression_commands.h"
#include "cli/handlers/tools/dungeon_doctor_commands.h"
#include "cli/handlers/tools/message_doctor_commands.h"
#include "cli/handlers/tools/overworld_connectivity.h"
#include "cli/handlers/tools/overworld_doctor_commands.h"
#include "cli/handlers/tools/overworld_validate_commands.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/water_fill_zone.h"

ABSL_DECLARE_FLAG(std::string, rom);

namespace yaze::cli::handlers {
namespace {

using json = nlohmann::json;

struct SourceContract {
  bool checked = false;
  bool collision_ok = false;
  bool water_ok = false;
  std::string note;
};

bool IsInjectionText(const std::string& text) {
  const std::string lower = absl::AsciiStrToLower(text);
  return absl::StrContains(lower, "water") ||
         absl::StrContains(lower, "collision") ||
         absl::StrContains(lower, "structural");
}

DiagnosticSeverity ParseSeverity(const std::string& text) {
  if (text == "critical") {
    return DiagnosticSeverity::kCritical;
  }
  if (text == "error") {
    return DiagnosticSeverity::kError;
  }
  if (text == "info") {
    return DiagnosticSeverity::kInfo;
  }
  return DiagnosticSeverity::kWarning;
}

bool Blocking(DiagnosticSeverity severity) {
  return severity == DiagnosticSeverity::kError ||
         severity == DiagnosticSeverity::kCritical;
}

std::string FindingIdentity(const DiagnosticFinding& finding) {
  if (!finding.finding_key.empty()) {
    return finding.finding_key;
  }
  return finding.id + "|" + finding.location + "|" + finding.message;
}

std::string BaselineIdentity(const json& finding) {
  if (finding.is_object()) {
    if (finding.contains("finding_key") && finding["finding_key"].is_string()) {
      return finding["finding_key"].get<std::string>();
    }
    return finding.value("id", "") + "|" + finding.value("location", "") + "|" +
           finding.value("message", "");
  }
  return finding.dump();
}

json ReadJsonFile(const std::filesystem::path& path, bool* ok) {
  std::ifstream input(path);
  if (!input) {
    *ok = false;
    return json::object();
  }
  json parsed = json::parse(input, nullptr, false);
  *ok = !parsed.is_discarded();
  return parsed.is_discarded() ? json::object() : parsed;
}

json ParseCommandJson(const std::string& output) {
  const auto start = output.find('{');
  if (start == std::string::npos) {
    return json();
  }
  json parsed = json::parse(output.substr(start), nullptr, false);
  return parsed.is_discarded() ? json() : parsed;
}

const json* PayloadOf(const json& doc) {
  if (!doc.is_object()) {
    return &doc;
  }
  if (doc.contains("findings") || doc.contains("ok") ||
      doc.contains("error_count") || doc.contains("checks")) {
    return &doc;
  }
  for (auto it = doc.begin(); it != doc.end(); ++it) {
    if (it.value().is_object() &&
        (it.value().contains("findings") || it.value().contains("ok") ||
         it.value().contains("error_count") || it.value().contains("checks"))) {
      return &it.value();
    }
  }
  return &doc;
}

DiagnosticFinding FromJsonFinding(const std::string& suite, const json& item,
                                  int index) {
  DiagnosticFinding finding;
  if (item.is_string()) {
    json nested = json::parse(item.get<std::string>(), nullptr, false);
    if (nested.is_object()) {
      return FromJsonFinding(suite, nested, index);
    }
    finding.id = "suite_finding";
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = item.get<std::string>();
  } else if (item.is_object()) {
    finding.id = item.value("id", "suite_finding");
    finding.severity = ParseSeverity(item.value("severity", "warning"));
    finding.message = item.value("message", "");
    finding.location = item.value("location", "");
    finding.suggested_action = item.value("suggested_action", "");
    finding.fixable = item.value("fixable", false);
    finding.finding_key = item.value("finding_key", "");
    if (item.contains("jump_target") && item["jump_target"].is_object()) {
      const auto& jump = item["jump_target"];
      finding.jump_target =
          JumpTarget{jump.value("kind", ""), jump.value("id", -1),
                     jump.value("x", -1), jump.value("y", -1)};
    }
  }
  if (finding.finding_key.empty()) {
    finding.finding_key = absl::StrFormat("%s.%s.%d", suite, finding.id, index);
  }
  return finding;
}

void IngestPayload(const std::string& suite, const json& doc,
                   bool defer_injection, DiagnosticReport& report,
                   json* suite_row) {
  const json* payload = PayloadOf(doc);
  int added = 0;
  int errors = 0;
  int warnings = 0;
  if (payload->is_object() && payload->contains("findings") &&
      (*payload)["findings"].is_array()) {
    int index = 0;
    for (const auto& item : (*payload)["findings"]) {
      auto finding = FromJsonFinding(suite, item, index++);
      if (defer_injection && Blocking(finding.severity) &&
          IsInjectionText(finding.id + " " + finding.message)) {
        finding.severity = DiagnosticSeverity::kInfo;
        finding.finding_key += ".base_deferred";
      }
      if (Blocking(finding.severity)) {
        ++errors;
      } else if (finding.severity == DiagnosticSeverity::kWarning) {
        ++warnings;
      }
      report.AddFinding(finding);
      ++added;
    }
  } else if (payload->is_object() && payload->contains("issues") &&
             (*payload)["issues"].is_array()) {
    int index = 0;
    for (const auto& item : (*payload)["issues"]) {
      DiagnosticFinding finding;
      finding.id = "issue";
      finding.severity = DiagnosticSeverity::kWarning;
      if (item.is_string()) {
        const std::string text = item.get<std::string>();
        finding.message = text;
        if (text.size() > 2 && text.front() == '[') {
          const auto end = text.find(']');
          if (end != std::string::npos) {
            const std::string tag = text.substr(1, end - 1);
            if (tag == "error" || tag == "critical") {
              finding.severity = DiagnosticSeverity::kError;
            } else if (tag == "info") {
              finding.severity = DiagnosticSeverity::kInfo;
            }
            const auto body = text.find_first_not_of(" \t", end + 1);
            const auto colon = body == std::string::npos ? std::string::npos
                                                         : text.find(':', body);
            if (body != std::string::npos && colon != std::string::npos &&
                colon > body) {
              finding.id = text.substr(body, colon - body);
            }
          }
        }
      } else if (item.is_object()) {
        finding = FromJsonFinding(suite, item, index);
      } else {
        finding.message = item.dump();
      }
      if (finding.finding_key.empty()) {
        finding.finding_key =
            absl::StrFormat("%s.%s.%d", suite, finding.id, index);
      }
      if (Blocking(finding.severity)) {
        ++errors;
      } else if (finding.severity == DiagnosticSeverity::kWarning) {
        ++warnings;
      }
      report.AddFinding(finding);
      ++added;
      ++index;
    }
  } else if (payload->is_object()) {
    const bool ok = payload->value("ok", true);
    const int error_count = payload->value("error_count", ok ? 0 : 1);
    if (!ok || error_count > 0) {
      std::string message = payload->value("status", "failed");
      if (payload->contains("checks")) {
        message = payload->at("checks").dump();
      }
      const bool defer =
          defer_injection && IsInjectionText(message + payload->dump());
      DiagnosticFinding finding;
      finding.id = defer ? "base_mode_deferred" : "suite_failed";
      finding.severity =
          defer ? DiagnosticSeverity::kInfo : DiagnosticSeverity::kError;
      finding.message = absl::StrFormat("%s: %s", suite, message);
      finding.finding_key = absl::StrFormat(
          "%s.%s", suite, defer ? "base_mode_deferred" : "failed");
      if (finding.severity == DiagnosticSeverity::kError) {
        ++errors;
      }
      report.AddFinding(finding);
      ++added;
    }
  }
  if (suite_row != nullptr) {
    (*suite_row)["findings"] = added;
    (*suite_row)["errors"] = errors;
    (*suite_row)["warnings"] = warnings;
    (*suite_row)["status"] = errors > 0 ? "fail" : "pass";
  }
}

json RunSuite(const std::string& name, resources::CommandHandler& handler,
              const std::vector<std::string>& args, Rom* rom, bool defer,
              DiagnosticReport& report) {
  json row = {{"name", name},
              {"status", "pass"},
              {"findings", 0},
              {"errors", 0},
              {"warnings", 0}};
  try {
    std::string output;
    const auto status = handler.Run(args, rom, &output);
    json doc = ParseCommandJson(output);
    if (doc.is_null() || doc.empty()) {
      DiagnosticFinding finding;
      finding.id = "suite_no_output";
      finding.severity = status.ok() ? DiagnosticSeverity::kWarning
                                     : DiagnosticSeverity::kError;
      finding.message =
          absl::StrFormat("%s produced no JSON (%s)", name,
                          status.ok() ? "empty" : status.message());
      finding.finding_key = name + ".suite_no_output";
      report.AddFinding(finding);
      row["status"] = Blocking(finding.severity) ? "fail" : "warn";
      row["errors"] = Blocking(finding.severity) ? 1 : 0;
      row["findings"] = 1;
      return row;
    }
    IngestPayload(name, doc, defer, report, &row);
    if (!status.ok() && row.value("errors", 0) == 0 && !defer) {
      row["status"] = "fail";
      row["note"] = std::string(status.message());
    }
  } catch (const std::exception& ex) {
    DiagnosticFinding finding;
    finding.id = "suite_exception";
    finding.severity = DiagnosticSeverity::kError;
    finding.message = absl::StrFormat("%s threw: %s", name, ex.what());
    finding.finding_key = name + ".suite_exception";
    report.AddFinding(finding);
    row["status"] = "fail";
    row["errors"] = 1;
    row["findings"] = 1;
  }
  return row;
}

std::string ReadTextFile(const std::filesystem::path& path) {
  std::ifstream input(path);
  if (!input) {
    return {};
  }
  return std::string(std::istreambuf_iterator<char>(input),
                     std::istreambuf_iterator<char>());
}

SourceContract ValidateAuthoringSources(
    const std::filesystem::path& code_root,
    const std::filesystem::path& collision_path) {
  SourceContract contract;
  contract.checked = true;
  const std::filesystem::path collision =
      !collision_path.empty()
          ? collision_path
          : code_root / "Data" / "dungeons" / "custom_collision.json";
  const std::string collision_text = ReadTextFile(collision);
  if (!collision_text.empty()) {
    auto rooms = zelda3::LoadCustomCollisionRoomsFromJsonString(collision_text);
    contract.collision_ok = rooms.ok() && !rooms->empty();
    contract.note = contract.collision_ok
                        ? absl::StrFormat("custom collision rooms: %d",
                                          static_cast<int>(rooms->size()))
                        : "custom_collision.json failed the authoring contract";
  } else {
    contract.note = "custom_collision.json was not found";
  }
  const std::filesystem::path water =
      code_root / "Data" / "dungeons" / "water_fill_zones.json";
  const std::string water_text = ReadTextFile(water);
  if (!water_text.empty()) {
    auto zones = zelda3::LoadWaterFillZonesFromJsonString(water_text);
    contract.water_ok = zones.ok();
  }
  return contract;
}

bool HeavySuites(const Rom& rom) {
  return rom.size() >= 0x200000;
}

std::string ResolveMode(const std::string& requested,
                        const std::filesystem::path& rom_path,
                        bool from_project) {
  if (requested != "auto") {
    return requested;
  }
  const auto name = absl::AsciiStrToLower(rom_path.filename().string());
  if (name.size() >= 5 && absl::EndsWith(name, "x.sfc")) {
    return "built";
  }
  if (from_project || name == "rom" ||
      rom_path.parent_path().extension() == ".yazeproj") {
    return "base";
  }
  return "built";
}

}  // namespace

FindingPartition PartitionAgainstBaseline(
    const std::vector<DiagnosticFinding>& current,
    const std::vector<nlohmann::json>& baseline_findings) {
  FindingPartition partition;
  std::vector<std::string> baseline_keys;
  baseline_keys.reserve(baseline_findings.size());
  for (const auto& finding : baseline_findings) {
    baseline_keys.push_back(BaselineIdentity(finding));
  }
  std::vector<bool> used(baseline_keys.size(), false);
  for (const auto& finding : current) {
    const std::string key = FindingIdentity(finding);
    bool matched = false;
    for (size_t i = 0; i < baseline_keys.size(); ++i) {
      if (!used[i] && baseline_keys[i] == key) {
        used[i] = true;
        matched = true;
        break;
      }
    }
    if (matched) {
      partition.baselined_findings.push_back(finding);
    } else {
      partition.new_findings.push_back(finding);
    }
  }
  for (size_t i = 0; i < baseline_findings.size(); ++i) {
    if (!used[i]) {
      partition.resolved_findings.push_back(baseline_findings[i]);
    }
  }
  return partition;
}

int CountBlockingFindings(const std::vector<DiagnosticFinding>& findings,
                          bool strict) {
  int count = 0;
  for (const auto& finding : findings) {
    if (strict || Blocking(finding.severity)) {
      ++count;
    }
  }
  return count;
}

absl::Status OracleDoctorCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const bool has_project = parser.GetString("project").has_value();
  const bool has_rom =
      parser.GetString("rom").has_value() || !absl::GetFlag(FLAGS_rom).empty();
  if (!has_project && !has_rom) {
    return absl::InvalidArgumentError(
        "oracle-doctor needs --rom <path> or --project <path.yazeproj>");
  }
  const auto profile = parser.GetString("profile").value_or("fast");
  if (profile != "fast" && profile != "beta" && profile != "full") {
    return absl::InvalidArgumentError("--profile must be fast, beta, or full");
  }
  const auto mode = parser.GetString("mode").value_or("auto");
  if (mode != "auto" && mode != "base" && mode != "built") {
    return absl::InvalidArgumentError("--mode must be auto, base, or built");
  }
  return absl::OkStatus();
}

absl::Status OracleDoctorCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  const std::string profile = parser.GetString("profile").value_or("fast");
  const bool strict = parser.HasFlag("strict");
  const bool beta = profile == "beta" || profile == "full";
  const bool full = profile == "full";
  std::unique_ptr<Rom> owned_rom;
  std::unique_ptr<project::YazeProject> project;
  std::filesystem::path rom_path;
  std::filesystem::path code_root;
  std::filesystem::path collision_path;
  bool from_project = false;

  if (auto project_arg = parser.GetString("project")) {
    project = std::make_unique<project::YazeProject>();
    auto opened = project->Open(*project_arg);
    if (!opened.ok()) {
      return opened;
    }
    from_project = true;
    if (auto code = parser.GetString("code-folder")) {
      code_root = std::filesystem::path(*code);
    } else if (!project->code_folder.empty()) {
      code_root =
          std::filesystem::path(project->GetAbsolutePath(project->code_folder));
    }
    if (!project->custom_collision_json.empty()) {
      collision_path = std::filesystem::path(
          project->GetAbsolutePath(project->custom_collision_json));
    }
  } else if (auto code = parser.GetString("code-folder")) {
    code_root = std::filesystem::path(*code);
  }

  if (auto rom_arg = parser.GetString("rom")) {
    rom_path = std::filesystem::path(*rom_arg);
  } else if (!absl::GetFlag(FLAGS_rom).empty()) {
    rom_path = std::filesystem::path(absl::GetFlag(FLAGS_rom));
  } else if (project && !project->rom_filename.empty()) {
    rom_path =
        std::filesystem::path(project->GetAbsolutePath(project->rom_filename));
  }

  if (rom != nullptr && rom->is_loaded() && rom_path.empty()) {
    owned_rom.reset();
  } else {
    if (rom_path.empty()) {
      return absl::InvalidArgumentError(
          "oracle-doctor could not resolve a ROM");
    }
    owned_rom = std::make_unique<Rom>();
    auto loaded = owned_rom->LoadFromFile(rom_path.string());
    if (!loaded.ok()) {
      return loaded;
    }
    rom = owned_rom.get();
  }
  if (rom_path.empty() && rom != nullptr) {
    rom_path = std::filesystem::path(rom->filename());
  }

  const std::string mode = ResolveMode(
      parser.GetString("mode").value_or("auto"), rom_path, from_project);
  const bool base_mode = mode == "base";
  SourceContract contract;
  if (base_mode && !code_root.empty()) {
    contract = ValidateAuthoringSources(code_root, collision_path);
  }
  const bool defer_injection = base_mode && contract.collision_ok;

  DiagnosticReport report;
  report.rom_path = rom_path.string();
  json suites = json::array();

  auto add_suite = [&](json row) {
    suites.push_back(std::move(row));
  };

  if (base_mode) {
    DiagnosticFinding finding;
    finding.id = contract.collision_ok ? "authoring_contract"
                                       : "authoring_contract_missing";
    finding.severity = contract.checked && !contract.collision_ok
                           ? DiagnosticSeverity::kError
                           : DiagnosticSeverity::kInfo;
    finding.message =
        contract.checked
            ? contract.note
            : "Base mode has no code folder; collision source was not checked";
    finding.finding_key = "oracle_doctor." + finding.id;
    report.AddFinding(finding);
    add_suite({{"name", "authoring-contract"},
               {"status", Blocking(finding.severity) ? "fail" : "pass"},
               {"findings", 1},
               {"errors", Blocking(finding.severity) ? 1 : 0},
               {"warnings", 0}});
  }

  {
    MessageDoctorCommandHandler handler;
    std::vector<std::string> args = {"--format=json", "--check-width",
                                     "--check-expanded",
                                     "--check-vanilla-leaks"};
    if (!code_root.empty()) {
      args.push_back("--check-asm-refs=" + code_root.string());
    }
    add_suite(RunSuite("message-doctor", handler, args, rom, false, report));
  }

  if (HeavySuites(*rom)) {
    OverworldValidateCommandHandler validate;
    add_suite(RunSuite("overworld-validate", validate,
                       {"--format=json", "--include-tail"}, rom, false,
                       report));
    OverworldDoctorCommandHandler doctor;
    add_suite(RunSuite("overworld-doctor", doctor, {"--format=json"}, rom,
                       false, report));
  } else {
    add_suite({{"name", "overworld-validate"},
               {"status", "skipped"},
               {"note", "ROM is smaller than a full overworld image"}});
    add_suite({{"name", "overworld-doctor"}, {"status", "skipped"}});
  }

  {
    std::vector<EndpointSample> exits;
    std::vector<EndpointSample> entrances;
    AreaBoundsLookup areas;
    json row = {{"name", "overworld-connectivity"},
                {"status", "pass"},
                {"findings", 0},
                {"errors", 0},
                {"warnings", 0}};
    const auto before = report.findings.size();
    auto loaded = LoadEndpointSamples(rom, &exits, &entrances, &areas);
    if (!loaded.ok()) {
      DiagnosticFinding finding;
      finding.id = "connectivity_load_failed";
      finding.severity = DiagnosticSeverity::kError;
      finding.message = std::string(loaded.message());
      finding.finding_key = "overworld.connectivity_load_failed";
      report.AddFinding(finding);
      row["status"] = "fail";
      row["errors"] = 1;
    } else {
      AppendConnectivityFindings(exits, entrances, areas, nullptr, nullptr,
                                 nullptr, report);
    }
    int errors = 0;
    int warnings = 0;
    for (size_t i = before; i < report.findings.size(); ++i) {
      if (Blocking(report.findings[i].severity)) {
        ++errors;
      } else if (report.findings[i].severity == DiagnosticSeverity::kWarning) {
        ++warnings;
      }
    }
    row["findings"] = static_cast<int>(report.findings.size() - before);
    row["errors"] = errors;
    row["warnings"] = warnings;
    if (errors > 0) {
      row["status"] = "fail";
    }
    add_suite(std::move(row));
  }

  if (HeavySuites(*rom)) {
    DungeonOraclePreflightCommandHandler preflight;
    add_suite(RunSuite("dungeon-oracle-preflight", preflight, {"--format=json"},
                       rom, defer_injection, report));
    OracleSmokeCheckCommandHandler smoke;
    std::vector<std::string> smoke_args = {"--format=json"};
    if (!base_mode) {
      smoke_args.push_back("--strict-readiness");
    }
    add_suite(RunSuite("oracle-smoke-check", smoke, smoke_args, rom,
                       defer_injection, report));
  } else {
    add_suite({{"name", "dungeon-oracle-preflight"}, {"status", "skipped"}});
    add_suite({{"name", "oracle-smoke-check"}, {"status", "skipped"}});
  }

  if (from_project) {
    OracleMenuValidateCommandHandler menu;
    // Menu/menu.asm lives in the ASM code folder, not inside the .yazeproj bundle.
    const std::string menu_root =
        !code_root.empty() ? code_root.string()
                           : parser.GetString("project").value_or("");
    add_suite(RunSuite("oracle-menu-validate", menu,
                       {"--format=json", "--project=" + menu_root}, rom, false,
                       report));
  } else {
    add_suite({{"name", "oracle-menu-validate"},
               {"status", "skipped"},
               {"note", "no project"}});
  }

  auto maybe_heavy = [&](const std::string& name, bool enabled, auto&& run) {
    if (!enabled || !HeavySuites(*rom)) {
      json row = {{"name", name}, {"status", "skipped"}};
      if (!enabled) {
        row["note"] = "not included in profile " + profile;
      }
      add_suite(std::move(row));
      return;
    }
    add_suite(run());
  };

  maybe_heavy("dungeon-doctor", beta, [&] {
    DungeonDoctorCommandHandler handler;
    return RunSuite("dungeon-doctor", handler, {"--format=json", "--all"}, rom,
                    false, report);
  });
  maybe_heavy("dungeon-minecart-audit", beta, [&] {
    DungeonMinecartAuditCommandHandler handler;
    return RunSuite("dungeon-minecart-audit", handler,
                    {"--format=json", "--all", "--only-issues"}, rom, false,
                    report);
  });
  maybe_heavy("dungeon-key-balance", beta, [&] {
    DungeonKeyBalanceCommandHandler handler;
    std::vector<std::string> args = {"--format=json"};
    if (auto project_arg = parser.GetString("project")) {
      args.push_back("--project=" + *project_arg);
    }
    return RunSuite("dungeon-key-balance", handler, args, rom, false, report);
  });
  std::vector<std::string> sprite_audit_args = {"--format=json",
                                                "--only-issues"};
  if (auto project_arg = parser.GetString("project")) {
    sprite_audit_args.push_back("--project=" + *project_arg);
  }
  if (!code_root.empty()) {
    sprite_audit_args.push_back("--code-folder=" + code_root.string());
  }
  maybe_heavy("dungeon-sprite-load-audit", full, [&] {
    DungeonSpriteLoadAuditCommandHandler handler;
    return RunSuite("dungeon-sprite-load-audit", handler, sprite_audit_args,
                    rom, false, report);
  });
  maybe_heavy("overworld-sprite-load-audit", full, [&] {
    OverworldSpriteLoadAuditCommandHandler handler;
    return RunSuite("overworld-sprite-load-audit", handler, sprite_audit_args,
                    rom, false, report);
  });

  std::vector<json> baseline_findings;
  if (auto baseline = parser.GetString("baseline")) {
    bool ok = false;
    json doc = ReadJsonFile(std::filesystem::path(*baseline), &ok);
    if (!ok) {
      return absl::InvalidArgumentError("Could not read --baseline JSON");
    }
    const json& list = doc.contains("findings") ? doc["findings"] : doc;
    if (list.is_array()) {
      for (const auto& item : list) {
        baseline_findings.push_back(item);
      }
    }
  }

  const auto partition =
      PartitionAgainstBaseline(report.findings, baseline_findings);
  const int new_errors = CountBlockingFindings(partition.new_findings, strict);
  const std::string sha = core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(rom->data()), rom->size()));

  json findings = json::array();
  json fresh = json::array();
  json known = json::array();
  for (const auto& finding : report.findings) {
    findings.push_back(finding.ToJson());
  }
  for (const auto& finding : partition.new_findings) {
    fresh.push_back(finding.ToJson());
  }
  for (const auto& finding : partition.baselined_findings) {
    known.push_back(finding.ToJson());
  }
  json resolved = json::array();
  for (const auto& finding : partition.resolved_findings) {
    resolved.push_back(finding);
  }

  if (auto written = parser.GetString("write-baseline")) {
    json document = {{"schema_version", 1},
                     {"profile", profile},
                     {"mode", mode},
                     {"rom_sha256", sha},
                     {"findings", findings}};
    const std::filesystem::path destination(*written);
    std::ofstream output(destination);
    if (!output) {
      return absl::InvalidArgumentError(
          "Could not write --write-baseline file");
    }
    output << document.dump(2);
  }
  if (auto report_path = parser.GetString("report")) {
    json document = {{"profile", profile},
                     {"mode", mode},
                     {"rom_sha256", sha},
                     {"ok", new_errors == 0},
                     {"new_error_count", new_errors},
                     {"suites", suites},
                     {"findings", findings},
                     {"new_findings", fresh},
                     {"baselined_findings", known},
                     {"resolved_findings", resolved}};
    const std::filesystem::path destination(*report_path);
    std::ofstream output(destination);
    if (!output) {
      return absl::InvalidArgumentError("Could not write --report file");
    }
    output << document.dump(2);
  }

  formatter.AddField("profile", profile);
  formatter.AddField("mode", mode);
  formatter.AddField("rom_path", rom_path.string());
  formatter.AddField("rom_sha256", sha);
  formatter.AddField("ok", new_errors == 0);
  formatter.AddField("new_error_count", new_errors);
  formatter.AddField("total_findings", report.TotalFindings());
  formatter.AddField("error_count", report.error_count);
  formatter.AddField("warning_count", report.warning_count);
  formatter.AddField("critical_count", report.critical_count);
  formatter.AddRawJsonField("suites", suites.dump());
  auto emit_array = [&](const char* key, const json& array) {
    formatter.BeginArray(key);
    for (const auto& item : array) {
      formatter.AddRawJsonArrayItem(item.dump());
    }
    formatter.EndArray();
  };
  emit_array("findings", findings);
  emit_array("new_findings", fresh);
  emit_array("baselined_findings", known);
  emit_array("resolved_findings", resolved);

  if (parser.GetString("write-baseline").has_value()) {
    return absl::OkStatus();
  }
  if (new_errors > 0) {
    return absl::FailedPreconditionError(
        absl::StrFormat("oracle-doctor found %d new %s", new_errors,
                        strict ? "findings" : "error findings"));
  }
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
