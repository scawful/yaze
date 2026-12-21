#ifndef YAZE_APP_EDITOR_SYSTEM_SESSION_BUILD_LOG_VIEW_MODEL_H_
#define YAZE_APP_EDITOR_SYSTEM_SESSION_BUILD_LOG_VIEW_MODEL_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::editor {

// Severity of one build-log line or step. Ordered so that a larger value is
// the more important outcome when a step summarizes its lines.
enum class BuildLogSeverity { kInfo, kSuccess, kSkipped, kWarning, kError };

struct BuildLogLine {
  BuildLogSeverity severity = BuildLogSeverity::kInfo;
  std::string text;
  // "file:line" for assembler-style diagnostics, otherwise empty.
  std::string location;
};

struct BuildLogStep {
  std::string title;
  BuildLogSeverity severity = BuildLogSeverity::kInfo;
  std::vector<BuildLogLine> lines;
};

struct BuildLogSummary {
  std::vector<BuildLogStep> steps;
  int passed = 0;
  int warnings = 0;
  int errors = 0;
  int skipped = 0;
  // Path printed by a "Build receipt: <path>" line, if any.
  std::string receipt_path;
};

// Groups command output into steps. "[*] text" starts a step and
// "---  Name  ---" starts a section; "[+]", "[-]" and "[!]" mark passed,
// skipped and failed results; "file:line: warning|error:" and leading
// "warning:"/"error:" are diagnostics. Other lines are step detail.
BuildLogSummary ParseBuildLog(std::string_view log);

struct BuildReceiptCheck {
  std::string name;
  std::string status;  // passed, failed, unavailable, skipped, ...
  bool required = false;
  std::string detail;
};

struct BuildReceiptSummary {
  std::string state;
  int exit_code = 0;
  std::vector<std::string> required_gaps;
  std::vector<std::string> optional_gaps;
  std::vector<BuildReceiptCheck> checks;
};

// Reads the checks of an Oracle-style build receipt JSON document.
absl::StatusOr<BuildReceiptSummary> ParseBuildReceipt(std::string_view json);

// Outcome severity for one build-receipt check. Optional failed/error checks
// report as warnings so they do not masquerade as blocking build errors;
// required checks that fail or did not run report as errors.
BuildLogSeverity ClassifyBuildReceiptCheck(const BuildReceiptCheck& check);

// Deduplicated toolbar counts combining parsed build log output with an
// optional build receipt.
struct BuildLogDisplayCounts {
  int passed = 0;
  int warnings = 0;
  // Required receipt failures plus raw log errors not attributed to a receipt
  // check. Optional check failures never inflate this count.
  int errors = 0;
  // Required receipt checks that failed or did not run.
  int required_failed = 0;
  // Optional receipt checks with failed/error status.
  int optional_failed = 0;
  // Optional unavailable/skipped receipt checks (or raw log skipped lines when
  // no receipt is loaded).
  int skipped = 0;
};

BuildLogDisplayCounts ComputeBuildLogDisplayCounts(
    const BuildLogSummary& summary, const BuildReceiptSummary* receipt);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SYSTEM_SESSION_BUILD_LOG_VIEW_MODEL_H_
