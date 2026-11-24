// Oracle Validation View Model
//
// Pure C++ structs + helpers for:
//   - Parsing oracle-smoke-check and dungeon-oracle-preflight JSON output
//   - Building command argument lists
//   - Reconstructing CLI commands for copy-paste
//
// Separated from the panel to allow independent unit testing.

#ifndef YAZE_APP_EDITOR_ORACLE_PANELS_ORACLE_VALIDATION_VIEW_MODEL_H_
#define YAZE_APP_EDITOR_ORACLE_PANELS_ORACLE_VALIDATION_VIEW_MODEL_H_

#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::editor::oracle_validation {

struct SmokeD4 {
  bool structural_ok = false;
  std::string required_rooms_check;       // "ran" | "skipped"
  std::optional<bool> required_rooms_ok;  // absent when skipped
};

struct SmokeD6 {
  bool ok = false;
  int track_rooms_found = 0;
  int min_track_rooms = 0;
  bool meets_min_track_rooms = false;
};

struct SmokeD3 {
  std::string readiness_check;  // "ran" | "skipped"
  std::optional<bool> ok;       // absent when skipped
};

struct SmokeResult {
  bool ok = false;
  std::string status;  // "pass" | "fail"
  bool strict_readiness = false;
  SmokeD4 d4;
  SmokeD6 d6;
  SmokeD3 d3;
};

struct PreflightError {
  std::string code;
  std::string message;
  std::string status_code;
  std::optional<std::string> room_id;
};

struct PreflightResult {
  bool ok = false;
  int error_count = 0;
  bool water_fill_region_ok = false;
  bool water_fill_table_ok = false;
  bool custom_collision_maps_ok = false;
  std::string required_rooms_check;  // "ran" | "skipped"
  std::optional<bool> required_rooms_ok;
  std::vector<PreflightError> errors;
  std::string status;  // "pass" | "fail"
};

enum class RunMode { kStructural, kStrictReadiness, kPreflight, kDoctor };

struct DoctorJumpTarget {
  std::string kind;
  int id = -1;
  int x = -1;
  int y = -1;
  std::string target;
};

struct DoctorFinding {
  std::string finding_key;
  std::string id;
  std::string severity;
  std::string message;
  std::string location;
  std::string suite;
  bool is_new = false;
  std::optional<DoctorJumpTarget> jump_target;
};

struct DoctorSuiteSummary {
  std::string name;
  std::string status;
  int findings = 0;
  int errors = 0;
  int warnings = 0;
  std::string note;
};

struct DoctorResult {
  bool ok = false;
  std::string profile;
  std::string mode;
  std::string rom_sha256;
  int new_error_count = 0;
  int total_findings = 0;
  std::vector<DoctorSuiteSummary> suites;
  std::vector<DoctorFinding> findings;
  std::vector<DoctorFinding> new_findings;
  std::vector<DoctorFinding> baselined_findings;
  std::vector<std::string> resolved_keys;
};

struct DoctorOptions {
  std::string rom_path;
  std::string project_path;
  std::string profile = "fast";
  std::string mode = "auto";
  std::string baseline_path;
  std::string code_folder;
  std::string report_path;
  bool strict = false;
};

struct OracleRunResult {
  RunMode mode = RunMode::kStructural;

  bool command_ok = false;
  absl::StatusCode status_code = absl::StatusCode::kOk;
  std::string error_message;
  std::string raw_output;
  std::string cli_command;
  std::string timestamp;

  std::optional<SmokeResult> smoke;
  std::optional<PreflightResult> preflight;
  std::optional<DoctorResult> doctor;

  bool json_parse_failed = false;
};

absl::StatusOr<SmokeResult> ParseSmokeCheckOutput(const std::string& json_str);
absl::StatusOr<PreflightResult> ParsePreflightOutput(
    const std::string& json_str);

struct SmokeOptions {
  std::string rom_path;
  int min_d6_track_rooms = 4;
  bool strict_readiness = false;
  std::string report_path;
};

struct PreflightOptions {
  std::string rom_path;
  std::string required_collision_rooms;
  bool require_write_support = false;
  bool skip_collision_maps = false;
  std::string report_path;
};

std::vector<std::string> BuildSmokeArgs(const SmokeOptions& opts);
std::vector<std::string> BuildPreflightArgs(const PreflightOptions& opts);
std::vector<std::string> BuildDoctorArgs(const DoctorOptions& opts);

absl::StatusOr<DoctorResult> ParseDoctorOutput(const std::string& json_str);

struct DoctorFindingFilterOptions {
  bool new_only = false;
  int severity_filter = 0;  // 0 = All, 1 = Errors, 2 = Warnings
  std::string search;
};

std::vector<const DoctorFinding*> FilterDoctorFindings(
    const DoctorResult& doctor, const DoctorFindingFilterOptions& options);

std::optional<int> ParsePreflightRoomId(const std::string& room_id_text);

std::string BuildCliCommand(const std::string& command_name,
                            const std::vector<std::string>& args);

std::string CurrentTimestamp();

}  // namespace yaze::editor::oracle_validation

#endif  // YAZE_APP_EDITOR_ORACLE_PANELS_ORACLE_VALIDATION_VIEW_MODEL_H_
