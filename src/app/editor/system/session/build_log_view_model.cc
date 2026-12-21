#include "app/editor/system/session/build_log_view_model.h"

#include <algorithm>
#include <cctype>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"

#if defined(YAZE_WITH_JSON)
#include "nlohmann/json.hpp"
#endif

namespace yaze::editor {

namespace {

constexpr absl::string_view kReceiptPrefix = "Build receipt:";

bool StartsWithNoCase(absl::string_view text, absl::string_view prefix) {
  return text.size() >= prefix.size() &&
         absl::EqualsIgnoreCase(text.substr(0, prefix.size()), prefix);
}

// Accepts "path:line" and "path:line:col". The path may itself contain colons
// (Windows drive letters), so only the trailing numeric segment is required.
bool HasLineSuffix(absl::string_view location) {
  const size_t colon = location.rfind(':');
  if (colon == absl::string_view::npos || colon == 0 ||
      colon + 1 == location.size()) {
    return false;
  }
  return std::all_of(location.begin() + colon + 1, location.end(), [](char c) {
    return std::isdigit(static_cast<unsigned char>(c)) != 0;
  });
}

// "file:line: warning: message" or "file:line:col: error: message".
bool ParseDiagnostic(absl::string_view line, BuildLogLine* out) {
  for (const auto& [marker, severity] :
       {std::pair{absl::string_view(": warning:"), BuildLogSeverity::kWarning},
        std::pair{absl::string_view(": error:"), BuildLogSeverity::kError},
        std::pair{absl::string_view(": fatal error:"),
                  BuildLogSeverity::kError}}) {
    const size_t at = line.find(marker);
    if (at == absl::string_view::npos || at == 0) {
      continue;
    }
    const absl::string_view location = line.substr(0, at);
    if (!HasLineSuffix(location)) {
      continue;
    }
    out->severity = severity;
    out->location = std::string(location.data(), location.size());
    const absl::string_view stripped =
        absl::StripAsciiWhitespace(line.substr(at + marker.size()));
    out->text = std::string(stripped.data(), stripped.size());
    return true;
  }
  return false;
}

// "---  Name  ---" section banners.
bool ParseSection(absl::string_view line, std::string* title) {
  if (!absl::StartsWith(line, "---") || !absl::EndsWith(line, "---") ||
      line.size() <= 6) {
    return false;
  }
  const absl::string_view inner =
      absl::StripAsciiWhitespace(line.substr(3, line.size() - 6));
  if (inner.empty() || inner.find("---") != absl::string_view::npos) {
    return false;
  }
  *title = std::string(inner.data(), inner.size());
  return true;
}

BuildLogLine Classify(absl::string_view line) {
  BuildLogLine result;
  if (ParseDiagnostic(line, &result)) {
    return result;
  }
  const auto tagged = [&](absl::string_view tag, BuildLogSeverity severity) {
    if (!absl::StartsWith(line, tag)) {
      return false;
    }
    result.severity = severity;
    const absl::string_view stripped =
        absl::StripAsciiWhitespace(line.substr(tag.size()));
    result.text = std::string(stripped.data(), stripped.size());
    return true;
  };
  if (tagged("[+]", BuildLogSeverity::kSuccess) ||
      tagged("[-]", BuildLogSeverity::kSkipped) ||
      tagged("[!]", BuildLogSeverity::kError)) {
    return result;
  }
  result.text = std::string(line.data(), line.size());
  if (StartsWithNoCase(line, "error:") || StartsWithNoCase(line, "error ") ||
      StartsWithNoCase(line, "fatal:")) {
    result.severity = BuildLogSeverity::kError;
  } else if (StartsWithNoCase(line, "warning:")) {
    result.severity = BuildLogSeverity::kWarning;
  }
  return result;
}

bool IsTokenChar(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool ContainsTokenNoCase(absl::string_view text, absl::string_view token) {
  if (token.empty() || text.size() < token.size()) {
    return false;
  }
  const size_t limit = text.size() - token.size();
  for (size_t i = 0; i <= limit; ++i) {
    if (i > 0 && IsTokenChar(text[i - 1])) {
      continue;
    }
    const size_t end = i + token.size();
    if (end < text.size() && IsTokenChar(text[end])) {
      continue;
    }
    if (absl::EqualsIgnoreCase(text.substr(i, token.size()), token)) {
      return true;
    }
  }
  return false;
}

}  // namespace

BuildLogSummary ParseBuildLog(std::string_view log) {
  BuildLogSummary summary;
  const auto current = [&summary]() -> BuildLogStep& {
    if (summary.steps.empty()) {
      summary.steps.push_back(BuildLogStep{.title = "Output"});
    }
    return summary.steps.back();
  };
  const absl::string_view log_view(log.data(), log.size());
  for (absl::string_view raw : absl::StrSplit(log_view, '\n')) {
    const absl::string_view line = absl::StripTrailingAsciiWhitespace(raw);
    if (absl::StripAsciiWhitespace(line).empty()) {
      continue;
    }
    if (absl::StartsWith(line, kReceiptPrefix)) {
      const absl::string_view receipt =
          absl::StripAsciiWhitespace(line.substr(kReceiptPrefix.size()));
      summary.receipt_path = std::string(receipt.data(), receipt.size());
      continue;
    }
    std::string section;
    if (absl::StartsWith(line, "[*]")) {
      const absl::string_view title =
          absl::StripAsciiWhitespace(line.substr(3));
      summary.steps.push_back(
          BuildLogStep{.title = std::string(title.data(), title.size())});
      continue;
    }
    if (ParseSection(line, &section)) {
      summary.steps.push_back(BuildLogStep{.title = std::move(section)});
      continue;
    }
    BuildLogLine entry = Classify(line);
    switch (entry.severity) {
      case BuildLogSeverity::kSuccess:
        ++summary.passed;
        break;
      case BuildLogSeverity::kWarning:
        ++summary.warnings;
        break;
      case BuildLogSeverity::kError:
        ++summary.errors;
        break;
      case BuildLogSeverity::kSkipped:
        ++summary.skipped;
        break;
      default:
        break;
    }
    auto& step = current();
    step.severity = std::max(step.severity, entry.severity);
    step.lines.push_back(std::move(entry));
  }
  return summary;
}

absl::StatusOr<BuildReceiptSummary> ParseBuildReceipt(std::string_view json) {
#if defined(YAZE_WITH_JSON)
  const auto document = nlohmann::json::parse(json, nullptr, false);
  if (!document.is_object() || !document.contains("checks") ||
      !document["checks"].is_array()) {
    return absl::InvalidArgumentError("Not a build receipt");
  }
  const auto text = [](const nlohmann::json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>()
                                                 : std::string();
  };
  BuildReceiptSummary summary;
  summary.state = text(document, "state");
  if (const auto finish = document.find("finish");
      finish != document.end() && finish->is_object()) {
    if (const auto code = finish->find("exit_code");
        code != finish->end() && code->is_number_integer()) {
      summary.exit_code = code->get<int>();
    }
    for (const auto& [key, target] :
         {std::pair{"required_gaps", &summary.required_gaps},
          std::pair{"optional_gaps", &summary.optional_gaps}}) {
      if (const auto gaps = finish->find(key);
          gaps != finish->end() && gaps->is_array()) {
        for (const auto& gap : *gaps) {
          if (gap.is_string()) {
            target->push_back(gap.get<std::string>());
          }
        }
      }
    }
  }
  for (const auto& check : document["checks"]) {
    if (!check.is_object()) {
      continue;
    }
    BuildReceiptCheck row;
    row.name = text(check, "name");
    row.status = text(check, "status");
    const auto required = check.find("required");
    row.required = required != check.end() && required->is_boolean() &&
                   required->get<bool>();
    row.detail = text(check, "detail");
    summary.checks.push_back(std::move(row));
  }
  return summary;
#else
  (void)json;
  return absl::UnimplementedError("Build receipts require JSON support");
#endif
}

BuildLogSeverity ClassifyBuildReceiptCheck(const BuildReceiptCheck& check) {
  const bool not_run =
      check.status == "unavailable" || check.status == "skipped";
  const bool failed = check.status == "failed" || check.status == "error";
  if (check.status == "passed") {
    return BuildLogSeverity::kSuccess;
  }
  if (check.required && (failed || not_run)) {
    return BuildLogSeverity::kError;
  }
  if (failed) {
    return BuildLogSeverity::kWarning;
  }
  return not_run ? BuildLogSeverity::kSkipped : BuildLogSeverity::kInfo;
}

BuildLogDisplayCounts ComputeBuildLogDisplayCounts(
    const BuildLogSummary& summary, const BuildReceiptSummary* receipt) {
  BuildLogDisplayCounts counts;
  counts.warnings = summary.warnings;
  if (receipt == nullptr) {
    counts.passed = summary.passed;
    counts.errors = summary.errors;
    counts.skipped = summary.skipped;
    return counts;
  }

  std::vector<absl::string_view> receipt_problem_names;
  receipt_problem_names.reserve(receipt->checks.size());
  for (const auto& check : receipt->checks) {
    const BuildLogSeverity severity = ClassifyBuildReceiptCheck(check);
    switch (severity) {
      case BuildLogSeverity::kSuccess:
        ++counts.passed;
        break;
      case BuildLogSeverity::kError:
        ++counts.required_failed;
        if (!check.name.empty()) {
          receipt_problem_names.push_back(check.name);
        }
        break;
      case BuildLogSeverity::kWarning:
        ++counts.optional_failed;
        if (!check.name.empty()) {
          receipt_problem_names.push_back(check.name);
        }
        break;
      case BuildLogSeverity::kSkipped:
        ++counts.skipped;
        break;
      default:
        break;
    }
  }

  int unmatched_log_errors = 0;
  for (const auto& step : summary.steps) {
    bool step_matches_receipt = false;
    for (const absl::string_view name : receipt_problem_names) {
      if (ContainsTokenNoCase(step.title, name)) {
        step_matches_receipt = true;
        break;
      }
    }
    for (const auto& line : step.lines) {
      if (line.severity != BuildLogSeverity::kError) {
        continue;
      }
      if (step_matches_receipt) {
        continue;
      }
      bool line_matches_receipt = false;
      for (const absl::string_view name : receipt_problem_names) {
        if (ContainsTokenNoCase(line.text, name)) {
          line_matches_receipt = true;
          break;
        }
      }
      if (!line_matches_receipt) {
        ++unmatched_log_errors;
      }
    }
  }

  counts.errors = counts.required_failed + unmatched_log_errors;
  return counts;
}

}  // namespace yaze::editor
