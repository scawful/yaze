#include "core/planning_ops_index.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "app/editor/overworld/live_proposal.h"
#include "core/actor_proposal.h"
#include "core/project.h"
#include "core/project_editor_lock.h"
#include "core/project_plan_agent.h"
#include "core/proposal_queue.h"
#include "core/source_artifact_publisher.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr int kMaxRoomId = 0x127;
constexpr int kMaxOverworldMapId = 0xBF;
constexpr int kLiveProposalMaxCells = 1024;
constexpr int kLiveProposalMaxAttachments = 4;
constexpr int kOverworldMapSideCells = 32;
constexpr int kMaxTile16Id = 0xFFFF;

bool IsAsciiHex(char c) {
  return std::isxdigit(static_cast<unsigned char>(c)) != 0;
}

bool IsAsciiAlnum(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0;
}

bool IsWordChar(char c) {
  return IsAsciiAlnum(c) || c == '_';
}

bool ValidPacketId(std::string_view id, size_t max_len = 96) {
  if (id.empty() || id.size() > max_len ||
      id.find_first_not_of('.') == std::string_view::npos) {
    return false;
  }
  for (const char c : id) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool ValidSha256Hex(std::string_view hash) {
  if (hash.size() != 64) {
    return false;
  }
  for (const char c : hash) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool ValidRelativeAttachmentPng(std::string_view path) {
  if (path.empty() || path.size() > 255 ||
      path.find('\\') != std::string_view::npos ||
      path.find('\0') != std::string_view::npos ||
      !absl::EndsWithIgnoreCase(path, ".png")) {
    return false;
  }
  const fs::path parsed{std::string(path)};
  if (parsed.is_absolute() || parsed.has_root_name() ||
      parsed.has_root_directory()) {
    return false;
  }
  for (const auto& part : parsed) {
    if (part == ".." || part == ".") {
      return false;
    }
  }
  return true;
}

std::string OptionalString(const json& obj, const char* key) {
  if (!obj.is_object()) {
    return {};
  }
  auto it = obj.find(key);
  if (it == obj.end() || !it->is_string()) {
    return {};
  }
  return it->get<std::string>();
}

absl::StatusOr<std::string> ReadFileText(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    return absl::NotFoundError(
        absl::StrFormat("File does not exist: %s", path.string()));
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Cannot read file: %s", path.string()));
  }
  std::string text((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
  if (in.bad()) {
    return absl::DataLossError(
        absl::StrFormat("Failed reading file: %s", path.string()));
  }
  return text;
}

std::optional<absl::Time> ParseIsoTimestamp(std::string_view text) {
  const std::string_view trimmed = absl::StripAsciiWhitespace(text);
  if (trimmed.empty()) {
    return std::nullopt;
  }
  absl::Time parsed;
  std::string err;
  if (absl::ParseTime(absl::RFC3339_full, trimmed, &parsed, &err)) {
    return parsed;
  }
  if (absl::ParseTime("%Y-%m-%d %H:%M:%S", trimmed, absl::UTCTimeZone(),
                      &parsed, &err)) {
    return parsed;
  }
  if (absl::ParseTime("%Y-%m-%d", trimmed, absl::UTCTimeZone(), &parsed,
                      &err)) {
    return parsed;
  }
  return std::nullopt;
}

int PriorityRank(std::string_view priority) {
  const std::string lower = absl::AsciiStrToLower(priority);
  if (lower == "high" || lower == "p0" || lower == "p1") {
    return 0;
  }
  if (lower == "low" || lower == "p3") {
    return 2;
  }
  return 1;
}

int BoardStatusRank(std::string_view status) {
  if (status == "current" || status.empty()) {
    return 0;
  }
  if (status == "superseded") {
    return 2;
  }
  return 1;
}

std::vector<std::string> SplitLines(std::string_view text) {
  std::vector<std::string> lines;
  size_t pos = 0;
  while (pos <= text.size()) {
    const size_t nl = text.find('\n', pos);
    if (nl == std::string_view::npos) {
      std::string_view tail = text.substr(pos);
      if (!tail.empty() && tail.back() == '\r') {
        tail.remove_suffix(1);
      }
      lines.emplace_back(tail);
      break;
    }
    std::string_view line = text.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    lines.emplace_back(line);
    pos = nl + 1;
    if (pos == text.size()) {
      break;
    }
  }
  return lines;
}

std::vector<std::string> SplitMarkdownPipeRow(std::string_view line) {
  std::string_view trimmed = absl::StripAsciiWhitespace(line);
  if (trimmed.empty() || trimmed.front() != '|') {
    return {};
  }
  trimmed.remove_prefix(1);
  if (!trimmed.empty() && trimmed.back() == '|') {
    // Only strip trailing pipe when not escaped (`\|`).
    if (trimmed.size() < 2 || trimmed[trimmed.size() - 2] != '\\') {
      trimmed.remove_suffix(1);
    }
  }
  std::vector<std::string> cells;
  std::string current;
  for (size_t i = 0; i < trimmed.size(); ++i) {
    if (trimmed[i] == '\\' && i + 1 < trimmed.size() && trimmed[i + 1] == '|') {
      current.push_back('|');
      ++i;
      continue;
    }
    if (trimmed[i] == '|') {
      cells.emplace_back(absl::StripAsciiWhitespace(current));
      current.clear();
      continue;
    }
    current.push_back(trimmed[i]);
  }
  cells.emplace_back(absl::StripAsciiWhitespace(current));
  return cells;
}

bool IsMarkdownSeparatorRow(const std::vector<std::string>& cells) {
  if (cells.empty()) {
    return false;
  }
  for (const auto& cell : cells) {
    bool has_dash = false;
    for (const char c : cell) {
      if (c == '-') {
        has_dash = true;
      } else if (c != ':' && c != ' ' && c != '\t') {
        return false;
      }
    }
    if (!has_dash) {
      return false;
    }
  }
  return true;
}

std::string CleanMarkdownDecorators(std::string_view text) {
  std::string out(absl::StripAsciiWhitespace(text));
  while (out.size() >= 2 && ((out.front() == '`' && out.back() == '`') ||
                             (out.front() == '*' && out.back() == '*'))) {
    out = std::string(absl::StripAsciiWhitespace(
        std::string_view(out).substr(1, out.size() - 2)));
  }
  return out;
}

std::vector<std::string> ExtractPlanningTargets(std::string_view text) {
  std::vector<std::string> targets;
  std::unordered_set<std::string> seen;
  auto add = [&](std::string token) {
    if (!token.empty() && seen.insert(token).second) {
      targets.push_back(std::move(token));
    }
  };

  for (size_t i = 0; i < text.size(); ++i) {
    // 1. Explicit typed targets: map:0xXX, room:0xXXX, area:<id>
    auto match_prefix = [&](std::string_view prefix, bool hex_or_int) -> bool {
      if (i + prefix.size() >= text.size()) {
        return false;
      }
      if (i > 0 && IsWordChar(text[i - 1])) {
        return false;
      }
      if (!absl::EqualsIgnoreCase(text.substr(i, prefix.size()), prefix)) {
        return false;
      }
      size_t j = i + prefix.size();
      const size_t val_start = j;
      if (hex_or_int) {
        if (j + 2 <= text.size() && text[j] == '0' &&
            (text[j + 1] == 'x' || text[j + 1] == 'X')) {
          j += 2;
        }
        const size_t digits_start = j;
        while (j < text.size() && IsAsciiHex(text[j])) {
          ++j;
        }
        if (j == digits_start) {
          return false;
        }
      } else {
        while (j < text.size() &&
               (IsAsciiAlnum(text[j]) || text[j] == '_' || text[j] == '-')) {
          ++j;
        }
        if (j == val_start) {
          return false;
        }
      }
      std::string normalized = absl::AsciiStrToLower(prefix);
      normalized.append(text.substr(val_start, j - val_start));
      add(std::move(normalized));
      i = j - 1;
      return true;
    };

    if (match_prefix("map:", true) || match_prefix("room:", true) ||
        match_prefix("area:", false)) {
      continue;
    }

    // 2. Short hex hints: $XX or $XXX (avoid 6-digit RAM addresses and
    // $BB:AAAA bank:addr ROM expressions).
    if (text[i] == '$' && (i == 0 || !IsWordChar(text[i - 1]))) {
      size_t j = i + 1;
      while (j < text.size() && IsAsciiHex(text[j])) {
        ++j;
      }
      const size_t hex_len = j - (i + 1);
      const bool followed_by_bank_colon = (j < text.size() && text[j] == ':');
      const bool followed_by_word = (j < text.size() && IsWordChar(text[j]));
      if (hex_len >= 2 && hex_len <= 3 && !followed_by_bank_colon &&
          !followed_by_word) {
        add(std::string(text.substr(i, j - i)));
        i = j - 1;
      }
    }
  }
  return targets;
}

bool IsBlockingLockSection(std::string_view section) {
  std::string lower = absl::AsciiStrToLower(section);
  if (absl::StrContains(lower, "do not edit")) {
    return true;
  }
  // Inspect the primary heading before parentheticals or dash subtitles.
  std::string primary = lower;
  for (const std::string_view delim : {"(", "—", "--", " - "}) {
    const size_t pos = primary.find(delim);
    if (pos != std::string::npos) {
      primary.resize(pos);
    }
  }
  primary = std::string(absl::StripAsciiWhitespace(primary));
  if (absl::StrContains(primary, "rule") ||
      absl::StrContains(primary, "anchor") ||
      absl::StrContains(primary, "wave")) {
    return false;
  }
  return absl::StrContains(primary, "lock") ||
         absl::StrContains(primary, "blocked");
}

void ParseLockBulletOwnerAndSummary(std::string_view bullet_body,
                                    std::string* owner, std::string* summary) {
  const std::string_view trimmed = absl::StripAsciiWhitespace(bullet_body);
  owner->clear();
  summary->clear();

  // Case 1: Bold lead `- **Owner Name:** details` or `- **Owner Name**: details`
  if (absl::StartsWith(trimmed, "**")) {
    const size_t close = trimmed.find("**", 2);
    if (close != std::string_view::npos && close > 2) {
      std::string_view lead = trimmed.substr(2, close - 2);
      std::string_view rest = trimmed.substr(close + 2);
      if (!lead.empty() && lead.back() == ':') {
        lead.remove_suffix(1);
      }
      rest = absl::StripAsciiWhitespace(rest);
      if (!rest.empty() && rest.front() == ':') {
        rest.remove_prefix(1);
        rest = absl::StripAsciiWhitespace(rest);
      }
      *owner = CleanMarkdownDecorators(lead);
      *summary = rest.empty() ? *owner : std::string(rest);
      return;
    }
  }

  // Case 2: Plain `Owner: summary` prefix (ignoring URLs like `https://`).
  const size_t colon = trimmed.find(':');
  if (colon != std::string_view::npos && colon > 0 && colon <= 64) {
    const bool is_scheme = colon + 2 < trimmed.size() &&
                           trimmed[colon + 1] == '/' &&
                           trimmed[colon + 2] == '/';
    if (!is_scheme) {
      *owner = CleanMarkdownDecorators(trimmed.substr(0, colon));
      *summary =
          std::string(absl::StripAsciiWhitespace(trimmed.substr(colon + 1)));
      if (summary->empty()) {
        *summary = *owner;
      }
      return;
    }
  }

  *summary = std::string(trimmed);
}

bool IsJsonQuestionAnswered(const json& question, const json& latest_answers) {
  if (!question.is_object() || !latest_answers.is_object()) {
    return false;
  }
  const std::string qid = OptionalString(question, "id");
  if (qid.empty()) {
    return false;
  }
  auto ans_it = latest_answers.find(qid);
  if (ans_it == latest_answers.end() || !ans_it->is_object()) {
    return false;
  }
  const json& ans = *ans_it;
  const std::string kind = OptionalString(question, "kind");
  const bool allow_other = question.value("allow_other", false);
  const bool has_other =
      allow_other &&
      !absl::StripAsciiWhitespace(OptionalString(ans, "other")).empty();
  auto val_it = ans.find("value");
  const bool has_value = val_it != ans.end() && !val_it->is_null();

  if (kind == "single") {
    if (has_value && val_it->is_string() &&
        !absl::StripAsciiWhitespace(val_it->get<std::string>()).empty()) {
      return true;
    }
    return has_other;
  }
  if (kind == "multi") {
    if (has_value && val_it->is_array() && !val_it->empty()) {
      return true;
    }
    return has_other;
  }
  if (kind == "text") {
    return has_value && val_it->is_string() &&
           !absl::StripAsciiWhitespace(val_it->get<std::string>()).empty();
  }
  if (kind == "number") {
    return has_value && !val_it->is_boolean() && val_it->is_number() &&
           std::isfinite(val_it->get<double>());
  }
  if (kind == "yes_no") {
    return has_value && val_it->is_boolean();
  }
  return has_value || has_other;
}

bool HasUnansweredRequiredQuestion(const json& board_json,
                                   const json& latest_answers) {
  auto q_it = board_json.find("questions");
  if (q_it == board_json.end() || !q_it->is_array()) {
    return false;
  }
  for (const auto& q : *q_it) {
    if (!q.is_object()) {
      continue;
    }
    if (q.value("required", false) &&
        !IsJsonQuestionAnswered(q, latest_answers)) {
      return true;
    }
  }
  return false;
}

struct ParsedFeedbackState {
  bool exists = false;
  bool valid = false;
  std::string latest_decision;
  std::string latest_at;
  json latest_answers = json::object();
  json feedback_json = json::object();
  int history_count = 0;
  std::string error;
};

ParsedFeedbackState ReadBoardFeedbackState(const fs::path& feedback_path) {
  ParsedFeedbackState state;
  std::error_code ec;
  if (!fs::exists(feedback_path, ec) || ec) {
    return state;
  }
  state.exists = true;
  if (fs::is_symlink(feedback_path, ec) ||
      !fs::is_regular_file(feedback_path, ec)) {
    state.error = "feedback file is not a regular file";
    return state;
  }
  auto text = ReadFileText(feedback_path);
  if (!text.ok()) {
    state.error = std::string(text.status().message());
    return state;
  }
  const json parsed = json::parse(*text, nullptr, /*allow_exceptions=*/false);
  if (parsed.is_discarded() || !parsed.is_object() ||
      !parsed.contains("history") || !parsed.at("history").is_array()) {
    state.error = "feedback file is not a valid feedback object";
    return state;
  }
  const std::string schema = OptionalString(parsed, "schema");
  if (!schema.empty() && schema != kOpsReviewBoardFeedbackSchemaV1 &&
      schema != kOpsReviewBoardFeedbackSchemaV2) {
    state.error = absl::StrFormat("unsupported feedback schema %s", schema);
    return state;
  }
  state.valid = true;
  state.feedback_json = parsed;
  const auto& history = parsed.at("history");
  state.history_count = static_cast<int>(history.size());
  for (const auto& entry : history) {
    if (!entry.is_object()) {
      continue;
    }
    const std::string dec = OptionalString(entry, "decision");
    if (dec == "looks_good" || dec == "needs_changes") {
      state.latest_decision = dec;
    }
    const std::string at = OptionalString(entry, "at");
    if (!at.empty()) {
      state.latest_at = at;
    }
    auto ans_it = entry.find("answers");
    if (ans_it != entry.end() && ans_it->is_object()) {
      for (auto kv = ans_it->begin(); kv != ans_it->end(); ++kv) {
        state.latest_answers[kv.key()] = kv.value();
      }
    }
  }
  if (parsed.contains("answers") && parsed.at("answers").is_object()) {
    state.latest_answers = parsed.at("answers");
  }
  return state;
}

absl::StatusOr<ReviewBoardDetail> ParseReviewBoardDetailFromFolder(
    const fs::path& folder, const std::string& expected_id) {
  const fs::path board_file = folder / "board.json";
  auto text = ReadFileText(board_file);
  if (!text.ok()) {
    return text.status();
  }
  const json root = json::parse(*text, nullptr, /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError("board.json is not a JSON object");
  }
  const std::string schema = OptionalString(root, "schema");
  if (schema != kOpsReviewBoardSchemaV1 && schema != kOpsReviewBoardSchemaV2) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "schema must be %s or %s", std::string(kOpsReviewBoardSchemaV1),
        std::string(kOpsReviewBoardSchemaV2)));
  }
  const std::string id = OptionalString(root, "id");
  if (!ValidPacketId(id, 96)) {
    return absl::InvalidArgumentError(
        "id must be 1-96 characters of A-Z a-z 0-9 . _ -");
  }
  if (!expected_id.empty() && id != expected_id) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "id %s does not match its folder name %s", id, expected_id));
  }
  const std::string title = OptionalString(root, "title");
  if (title.empty()) {
    return absl::InvalidArgumentError("title is required");
  }

  ReviewBoardDetail detail;
  detail.schema = schema;
  detail.why = OptionalString(root, "why");
  detail.status_reason = OptionalString(root, "status_reason");
  detail.board_json = root;

  auto& s = detail.summary;
  s.id = id;
  s.title = title;
  s.ask = OptionalString(root, "ask");
  s.priority = OptionalString(root, "priority");
  if (s.priority.empty()) {
    s.priority = "normal";
  }
  s.author = OptionalString(root, "author");
  s.group = OptionalString(root, "group");
  s.status = OptionalString(root, "status");
  if (s.status.empty()) {
    s.status = "current";
  }
  s.created_at = OptionalString(root, "created_at");
  if (auto sub_it = root.find("subject");
      sub_it != root.end() && sub_it->is_object()) {
    s.subject_kind = OptionalString(*sub_it, "kind");
    s.subject_id = OptionalString(*sub_it, "id");
    detail.subject_label = OptionalString(*sub_it, "label");
  }
  if (auto q_it = root.find("questions");
      q_it != root.end() && q_it->is_array()) {
    s.question_count = static_cast<int>(q_it->size());
  }
  if (auto m_it = root.find("media"); m_it != root.end() && m_it->is_array()) {
    s.media_count = static_cast<int>(m_it->size());
  }

  std::error_code ec;
  const fs::path canonical = fs::weakly_canonical(folder, ec);
  const fs::path resolved_folder = ec ? folder : canonical;
  s.folder = resolved_folder.string();
  const fs::path fb_path =
      resolved_folder / absl::StrFormat("feedback-%s.json", id);
  s.feedback_path = fb_path.string();

  const ParsedFeedbackState fb = ReadBoardFeedbackState(fb_path);
  detail.has_feedback = fb.exists && fb.valid;
  detail.feedback_error = fb.error;
  if (fb.valid) {
    detail.feedback_json = fb.feedback_json;
    s.latest_decision = fb.latest_decision;
    s.latest_feedback_at = fb.latest_at;
  }

  // Exact waiting semantics matching editor ReviewBoardWaitingOnUser.
  if (s.status != "current") {
    s.waiting_on_user = false;
  } else if (HasUnansweredRequiredQuestion(root, fb.latest_answers)) {
    s.waiting_on_user = true;
  } else if (fb.history_count == 0) {
    s.waiting_on_user = true;
  } else if (s.question_count == 0 && s.latest_decision.empty()) {
    s.waiting_on_user = true;
  } else {
    s.waiting_on_user = false;
  }

  return detail;
}

std::string ReadSiblingProposalDecision(const fs::path& feedback_path) {
  std::error_code ec;
  if (!fs::is_regular_file(feedback_path, ec) || ec) {
    return {};
  }
  auto text = ReadFileText(feedback_path);
  if (!text.ok()) {
    return {};
  }
  const json doc = json::parse(*text, nullptr, /*allow_exceptions=*/false);
  if (doc.is_discarded() || !doc.is_object()) {
    return {};
  }
  if (auto hist_it = doc.find("history");
      hist_it != doc.end() && hist_it->is_array() && !hist_it->empty()) {
    for (auto it = hist_it->rbegin(); it != hist_it->rend(); ++it) {
      if (it->is_object()) {
        const std::string dec = OptionalString(*it, "decision");
        if (!dec.empty()) {
          return dec;
        }
      }
    }
  }
  return OptionalString(doc, "status");
}

bool ProposalStatusIsWaiting(std::string_view status) {
  const std::string lower = absl::AsciiStrToLower(status);
  return lower.empty() || lower == "pending" || lower == "waiting" ||
         lower == "open" || lower == "commented" || lower == "undone" ||
         lower == "accept_failed";
}

absl::StatusOr<int> ReadIntFieldInRange(const json& obj, const char* field,
                                        int min_val, int max_val) {
  auto it = obj.find(field);
  if (it == obj.end() || it->is_boolean() || !it->is_number_integer()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be an integer", field));
  }
  const int64_t val =
      it->is_number_unsigned()
          ? (it->get<uint64_t>() >
                     static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                 ? std::numeric_limits<int64_t>::max()
                 : static_cast<int64_t>(it->get<uint64_t>()))
          : it->get<int64_t>();
  if (val < min_val || val > max_val) {
    return absl::OutOfRangeError(
        absl::StrFormat("%s (%lld) is outside [%d, %d]", field,
                        static_cast<long long>(val), min_val, max_val));
  }
  return static_cast<int>(val);
}

int CountJsonCheckpoints(const json& root) {
  if (root.is_array()) {
    return static_cast<int>(root.size());
  }
  if (root.is_object()) {
    if (auto it = root.find("checkpoints");
        it != root.end() && it->is_array()) {
      return static_cast<int>(it->size());
    }
  }
  return 0;
}

int CountJsonExpectations(const json& root) {
  if (root.is_array()) {
    return static_cast<int>(root.size());
  }
  if (!root.is_object()) {
    return 0;
  }
  if (auto it = root.find("expectations"); it != root.end() && it->is_array()) {
    return static_cast<int>(it->size());
  }
  int count = 0;
  bool found_progression_arrays = false;
  for (const char* key : {"rules", "gates"}) {
    if (auto it = root.find(key); it != root.end() && it->is_array()) {
      count += static_cast<int>(it->size());
      found_progression_arrays = true;
    }
  }
  if (found_progression_arrays) {
    return count;
  }
  if (auto it = root.find("checks"); it != root.end() && it->is_array()) {
    return static_cast<int>(it->size());
  }
  return 0;
}

void ValidateOptionalContextFiles(const PlanningValidationContext& context,
                                  PlanningValidationResult* result) {
  const std::pair<const char*, const std::string&> files[] = {
      {"queue_file", context.queue_file},
      {"locks_file", context.locks_file},
      {"checkpoints_file", context.checkpoints_file},
      {"expectations_file", context.expectations_file},
  };
  for (const auto& [name, path] : files) {
    if (path.empty()) {
      continue;
    }
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || ec) {
      result->issues.push_back(PlanningValidationIssue{
          .severity = "warning",
          .code = "missing_file",
          .target = name,
          .message =
              absl::StrFormat("Configured %s does not exist: %s", name, path),
      });
      ++result->warning_count;
    }
  }
}

void ValidateTargetsList(const std::vector<std::string>& targets,
                         const std::string& owner_ref,
                         PlanningValidationResult* result) {
  for (const auto& raw_target : targets) {
    const PlanTarget parsed = PlanTarget::Parse(raw_target);
    if (parsed.kind == "room") {
      const int id = parsed.NumericId();
      if (id < 0 || id > kMaxRoomId) {
        result->issues.push_back(PlanningValidationIssue{
            .severity = "error",
            .code = "malformed_target",
            .target = owner_ref,
            .message = absl::StrFormat(
                "Invalid room target \"%s\" (expected 0x000..0x%03X)",
                raw_target, kMaxRoomId),
        });
        ++result->error_count;
      }
    } else if (parsed.kind == "map") {
      const int id = parsed.NumericId();
      if (id < 0 || id > kMaxOverworldMapId) {
        result->issues.push_back(PlanningValidationIssue{
            .severity = "error",
            .code = "malformed_target",
            .target = owner_ref,
            .message = absl::StrFormat(
                "Invalid map target \"%s\" (expected 0x00..0x%02X)", raw_target,
                kMaxOverworldMapId),
        });
        ++result->error_count;
      }
    } else if (!parsed.kind.empty() && parsed.id.empty()) {
      result->issues.push_back(PlanningValidationIssue{
          .severity = "warning",
          .code = "malformed_target",
          .target = owner_ref,
          .message =
              absl::StrFormat("Target \"%s\" has empty identifier", raw_target),
      });
      ++result->warning_count;
    }
  }
}

template <typename Entry>
void CheckCollectionIds(const std::vector<Entry>& entries, const char* kind,
                        PlanningValidationResult* result) {
  std::set<std::string> seen;
  for (size_t i = 0; i < entries.size(); ++i) {
    const std::string& id = entries[i].id;
    if (id.empty()) {
      result->issues.push_back(PlanningValidationIssue{
          .severity = "error",
          .code = "invalid_id",
          .target = absl::StrFormat("%s[%zu]", kind, i),
          .message =
              absl::StrFormat("%s entry at index %zu has an empty ID", kind, i),
      });
      ++result->error_count;
    } else if (!seen.insert(id).second) {
      result->issues.push_back(PlanningValidationIssue{
          .severity = "error",
          .code = "duplicate_id",
          .target = absl::StrFormat("%s:%s", kind, id),
          .message = absl::StrFormat("Duplicate %s ID \"%s\"", kind, id),
      });
      ++result->error_count;
    }
  }
}

}  // namespace

std::string CurrentUtcTimestampIso() {
  return absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", absl::Now(),
                          absl::UTCTimeZone());
}

// ============================================================================
// Markdown Work Queue Parser
// ============================================================================

std::string NormalizePlanningQueueStatus(std::string_view status) {
  std::string lower = absl::AsciiStrToLower(absl::StripAsciiWhitespace(status));
  while (!lower.empty() && (lower.front() == '`' || lower.front() == '*' ||
                            lower.front() == '[')) {
    lower.erase(lower.begin());
  }
  lower = std::string(absl::StripAsciiWhitespace(lower));
  if (lower.empty()) {
    return "open";
  }

  auto starts_with_word = [&](std::string_view word) -> bool {
    if (!absl::StartsWith(lower, word)) {
      return false;
    }
    if (lower.size() == word.size()) {
      return true;
    }
    const char next = lower[word.size()];
    return !IsWordChar(next);
  };

  if (starts_with_word("ready")) {
    return "ready";
  }
  for (const std::string_view kw :
       {"in_progress", "in progress", "wip", "active", "verifying", "claimed",
        "working", "running"}) {
    if (starts_with_word(kw)) {
      return "in_progress";
    }
  }
  for (const std::string_view kw : {"blocked", "stop", "stuck", "failed"}) {
    if (starts_with_word(kw)) {
      return "blocked";
    }
  }
  for (const std::string_view kw :
       {"held", "hold", "on hold", "paused", "deferred", "waiting", "parked"}) {
    if (starts_with_word(kw)) {
      return "held";
    }
  }
  for (const std::string_view kw :
       {"done", "landed", "merged", "closed", "complete", "completed",
        "superseded", "retired", "dropped", "reported", "fixed", "shipped"}) {
    if (starts_with_word(kw)) {
      return "done";
    }
  }
  for (const std::string_view kw : {"open", "queued", "todo", "pending",
                                    "unclaimed", "new", "not started"}) {
    if (starts_with_word(kw)) {
      return "open";
    }
  }

  // Fallback substring scan for rich prose status strings.
  if (absl::StrContains(lower, "blocked") || absl::StrContains(lower, "stop")) {
    return "blocked";
  }
  if (absl::StrContains(lower, "in_progress") ||
      absl::StrContains(lower, "in progress")) {
    return "in_progress";
  }
  if (absl::StrContains(lower, "held") ||
      absl::StrContains(lower, "deferred") ||
      absl::StrContains(lower, "pending")) {
    return "held";
  }
  if (absl::StrContains(lower, "ready")) {
    return "ready";
  }
  if (absl::StrContains(lower, "done") || absl::StrContains(lower, "landed") ||
      absl::StrContains(lower, "merged")) {
    return "done";
  }
  if (absl::StrContains(lower, "open") || absl::StrContains(lower, "queued")) {
    return "open";
  }
  return "other";
}

std::vector<PlanningQueueItem> ParsePlanningQueueMarkdown(
    std::string_view markdown) {
  std::vector<PlanningQueueItem> items;
  const std::vector<std::string> lines = SplitLines(markdown);

  struct ColumnMap {
    int id = -1;
    int title = -1;
    int owner = -1;
    int status = -1;
    int source = -1;
    int decision = -1;
    int priority = -1;
  };

  size_t i = 0;
  while (i + 1 < lines.size()) {
    const std::vector<std::string> header = SplitMarkdownPipeRow(lines[i]);
    if (header.size() < 2) {
      ++i;
      continue;
    }
    const std::vector<std::string> sep = SplitMarkdownPipeRow(lines[i + 1]);
    if (sep.size() < 2 || !IsMarkdownSeparatorRow(sep)) {
      ++i;
      continue;
    }

    ColumnMap cols;
    for (size_t c = 0; c < header.size(); ++c) {
      const std::string col =
          absl::AsciiStrToLower(CleanMarkdownDecorators(header[c]));
      if (cols.id < 0 && (col == "#" || col == "id" || col == "row" ||
                          col == "queue" || col == "q")) {
        cols.id = static_cast<int>(c);
      } else if (cols.title < 0 &&
                 (col == "work" || col == "title" || col == "scope" ||
                  col == "task" || col == "summary" || col == "description" ||
                  col == "item")) {
        cols.title = static_cast<int>(c);
      } else if (cols.source < 0 &&
                 (col == "source" || col == "ref" || col == "refs" ||
                  col == "doc" || col == "spec" || col == "brief")) {
        cols.source = static_cast<int>(c);
      } else if (cols.decision < 0 &&
                 (col == "decision" || col == "decisions" || col == "ruling" ||
                  col == "approval")) {
        cols.decision = static_cast<int>(c);
      } else if (cols.owner < 0 && (col == "owner" || col == "lane" ||
                                    col == "assignee" || col == "agent")) {
        cols.owner = static_cast<int>(c);
      } else if (cols.status < 0 && (col == "status" || col == "state")) {
        cols.status = static_cast<int>(c);
      } else if (cols.priority < 0 &&
                 (col == "priority" || col == "prio" || col == "p")) {
        cols.priority = static_cast<int>(c);
      }
    }

    // Require a queue-like table (at least id/title plus status/owner/title).
    const bool looks_like_queue = (cols.id >= 0 || cols.title >= 0) &&
                                  (cols.status >= 0 || cols.owner >= 0 ||
                                   (cols.id >= 0 && cols.title >= 0));
    if (!looks_like_queue) {
      i += 2;
      continue;
    }

    i += 2;
    while (i < lines.size()) {
      const std::vector<std::string> row = SplitMarkdownPipeRow(lines[i]);
      if (row.empty()) {
        break;
      }
      if (IsMarkdownSeparatorRow(row)) {
        ++i;
        continue;
      }
      auto get_col = [&](int idx) -> std::string {
        if (idx < 0 || static_cast<size_t>(idx) >= row.size()) {
          return {};
        }
        return row[static_cast<size_t>(idx)];
      };

      PlanningQueueItem item;
      item.id = CleanMarkdownDecorators(get_col(cols.id));
      item.title = get_col(cols.title);
      item.owner = get_col(cols.owner);
      item.status = get_col(cols.status);
      item.normalized_status = NormalizePlanningQueueStatus(item.status);
      item.source = get_col(cols.source);
      item.decision = get_col(cols.decision);
      item.priority = CleanMarkdownDecorators(get_col(cols.priority));
      item.targets = ExtractPlanningTargets(item.title);
      item.line_number = static_cast<int>(i) + 1;

      if (!item.id.empty() || !item.title.empty()) {
        items.push_back(std::move(item));
      }
      ++i;
    }
  }
  return items;
}

// ============================================================================
// Active Locks & Editor Lock Inspection
// ============================================================================

std::vector<PlanningLockEntry> ParsePlanningLocksMarkdown(
    std::string_view markdown) {
  std::vector<PlanningLockEntry> entries;
  const std::vector<std::string> lines = SplitLines(markdown);

  std::string current_section;
  bool section_blocking = false;
  bool in_code_fence = false;

  for (const auto& raw_line : lines) {
    const std::string_view trimmed = absl::StripAsciiWhitespace(raw_line);
    if (absl::StartsWith(trimmed, "```")) {
      in_code_fence = !in_code_fence;
      continue;
    }
    if (in_code_fence || trimmed.empty()) {
      continue;
    }
    if (absl::StartsWith(trimmed, "#")) {
      size_t hashes = 0;
      while (hashes < trimmed.size() && trimmed[hashes] == '#') {
        ++hashes;
      }
      if (hashes >= 2 && hashes < trimmed.size() && trimmed[hashes] == ' ') {
        current_section =
            std::string(absl::StripAsciiWhitespace(trimmed.substr(hashes)));
        section_blocking = IsBlockingLockSection(current_section);
      }
      continue;
    }

    // Count leading spaces to distinguish top-level bullets from sub-bullets.
    size_t indent = 0;
    while (indent < raw_line.size() &&
           (raw_line[indent] == ' ' || raw_line[indent] == '\t')) {
      ++indent;
    }
    const std::string_view after_indent =
        std::string_view(raw_line).substr(indent);
    const bool is_bullet = absl::StartsWith(after_indent, "- ") ||
                           absl::StartsWith(after_indent, "* ");
    if (!is_bullet) {
      continue;
    }
    const std::string_view body =
        absl::StripAsciiWhitespace(after_indent.substr(2));
    if (body.empty()) {
      continue;
    }

    if (indent >= 2 && !entries.empty() &&
        entries.back().section == current_section) {
      if (!entries.back().summary.empty()) {
        entries.back().summary.append("; ");
      }
      entries.back().summary.append(body);
      continue;
    }

    PlanningLockEntry entry;
    entry.section = current_section;
    entry.is_blocking = section_blocking;
    ParseLockBulletOwnerAndSummary(body, &entry.owner, &entry.summary);
    entries.push_back(std::move(entry));
  }
  return entries;
}

std::vector<PlanningLockEntry> ParsePlanningLocksJson(
    std::string_view json_text) {
  std::vector<PlanningLockEntry> entries;
  const json root = json::parse(json_text, nullptr, /*allow_exceptions=*/false);
  if (root.is_discarded()) {
    return entries;
  }
  const json* arr = nullptr;
  if (root.is_array()) {
    arr = &root;
  } else if (root.is_object() && root.contains("locks") &&
             root.at("locks").is_array()) {
    arr = &root.at("locks");
  }
  if (arr == nullptr) {
    return entries;
  }
  for (const auto& item : *arr) {
    if (!item.is_object()) {
      continue;
    }
    PlanningLockEntry entry;
    entry.section = OptionalString(item, "section");
    entry.owner = OptionalString(item, "owner");
    entry.summary = OptionalString(item, "summary");
    if (entry.summary.empty()) {
      entry.summary = OptionalString(item, "path");
    }
    entry.is_blocking = item.value("is_blocking", true);
    entries.push_back(std::move(entry));
  }
  return entries;
}

EditorLockStatus InspectEditorLockFile(const fs::path& lock_path) {
  EditorLockStatus status;
  status.lock_path = lock_path.string();
  std::error_code ec;
  if (!fs::exists(lock_path, ec) || ec) {
    status.exists = false;
    return status;
  }
  status.exists = true;
  auto text = ReadFileText(lock_path);
  if (!text.ok()) {
    status.error = std::string(text.status().message());
    return status;
  }
  auto parsed = ParseEditorLock(*text);
  if (!parsed.ok()) {
    status.error = std::string(parsed.status().message());
    return status;
  }
  status.parse_ok = true;
  status.owner = parsed->owner;
  status.pid = parsed->pid;
  status.since = parsed->since;
  status.description = DescribeEditorLock(*parsed);
  if (parsed->pid <= 0) {
    status.is_live = true;
  } else {
    auto start = ProcessStartString(parsed->pid);
    if (start.ok()) {
      status.is_live = (*start == parsed->start);
    } else if (absl::IsUnimplemented(start.status())) {
      // On platforms without process-start lookup, treat valid locks as live.
      status.is_live = true;
    } else {
      status.is_live = false;
    }
  }
  return status;
}

// ============================================================================
// Core Review Board JSON Scanner & Feedback Collector
// ============================================================================

ReviewBoardSummaryScan ScanReviewBoardSummaries(const fs::path& dir) {
  ReviewBoardSummaryScan scan;
  std::error_code ec;
  if (dir.empty() || !fs::is_directory(dir, ec) || ec) {
    return scan;
  }

  std::vector<fs::path> folders;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::error_code entry_ec;
    if (it->is_directory(entry_ec) && !it->is_symlink(entry_ec) && !entry_ec) {
      folders.push_back(it->path());
    }
  }
  std::sort(folders.begin(), folders.end());

  struct SortableSummary {
    ReviewBoardSummary summary;
    int order = 0;
  };
  std::vector<SortableSummary> collected;
  collected.reserve(folders.size());

  for (const auto& folder : folders) {
    const std::string folder_id = folder.filename().string();
    const fs::path board_file = folder / "board.json";
    if (!fs::is_regular_file(board_file, ec) || ec) {
      continue;
    }
    auto detail = ParseReviewBoardDetailFromFolder(folder, folder_id);
    if (!detail.ok()) {
      scan.errors.push_back(
          absl::StrFormat("%s: %s", folder_id, detail.status().message()));
      continue;
    }
    int order = 0;
    if (auto ord_it = detail->board_json.find("order");
        ord_it != detail->board_json.end() && !ord_it->is_boolean() &&
        ord_it->is_number_integer()) {
      order = ord_it->get<int>();
    }
    collected.push_back({std::move(detail->summary), order});
  }

  std::stable_sort(
      collected.begin(), collected.end(),
      [](const SortableSummary& a, const SortableSummary& b) {
        if (a.summary.waiting_on_user != b.summary.waiting_on_user) {
          return a.summary.waiting_on_user;
        }
        const int ra = BoardStatusRank(a.summary.status);
        const int rb = BoardStatusRank(b.summary.status);
        if (ra != rb) {
          return ra < rb;
        }
        const auto ta = ParseIsoTimestamp(a.summary.created_at);
        const auto tb = ParseIsoTimestamp(b.summary.created_at);
        if (ta.has_value() != tb.has_value()) {
          return ta.has_value();
        }
        if (ta.has_value() && *ta != *tb) {
          return *ta > *tb;
        }
        if (a.order != b.order) {
          return a.order < b.order;
        }
        return a.summary.id < b.summary.id;
      });

  scan.boards.reserve(collected.size());
  for (auto& item : collected) {
    scan.boards.push_back(std::move(item.summary));
  }
  return scan;
}

absl::StatusOr<ReviewBoardDetail> LoadReviewBoardDetail(const fs::path& dir,
                                                        std::string_view id) {
  if (!ValidPacketId(id, 96)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Review board id '%s' contains invalid characters", std::string(id)));
  }
  const fs::path folder = dir / std::string(id);
  std::error_code ec;
  if (!fs::is_directory(folder, ec) || ec) {
    return absl::NotFoundError(absl::StrFormat(
        "Review board '%s' not found in %s", std::string(id), dir.string()));
  }
  return ParseReviewBoardDetailFromFolder(folder, std::string(id));
}

absl::StatusOr<ReviewBoardFeedbackCollection> CollectReviewBoardFeedback(
    const fs::path& dir, std::string_view since_iso) {
  std::optional<absl::Time> cutoff;
  if (!absl::StripAsciiWhitespace(since_iso).empty()) {
    cutoff = ParseIsoTimestamp(since_iso);
    if (!cutoff.has_value()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Invalid ISO-8601 timestamp for --since: %s",
                          std::string(since_iso)));
    }
  }

  ReviewBoardFeedbackCollection collection;
  std::optional<absl::Time> newest_seen = cutoff;

  std::error_code ec;
  if (dir.empty() || !fs::is_directory(dir, ec) || ec) {
    if (newest_seen.has_value()) {
      collection.newest_at = absl::FormatTime(
          "%Y-%m-%dT%H:%M:%SZ", *newest_seen, absl::UTCTimeZone());
    }
    return collection;
  }

  std::vector<fs::path> folders;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::error_code entry_ec;
    if (it->is_directory(entry_ec) && !it->is_symlink(entry_ec) && !entry_ec) {
      folders.push_back(it->path());
    }
  }
  std::sort(folders.begin(), folders.end());

  for (const auto& folder : folders) {
    const std::string board_id = folder.filename().string();
    const fs::path fb_file =
        folder / absl::StrFormat("feedback-%s.json", board_id);
    if (fs::is_symlink(fb_file, ec) || !fs::is_regular_file(fb_file, ec) ||
        ec) {
      continue;
    }
    auto text = ReadFileText(fb_file);
    if (!text.ok()) {
      collection.warnings.push_back(
          absl::StrFormat("Skipping unreadable %s: %s", fb_file.string(),
                          text.status().message()));
      continue;
    }
    const json data = json::parse(*text, nullptr, /*allow_exceptions=*/false);
    if (data.is_discarded() || !data.is_object()) {
      collection.warnings.push_back(
          absl::StrFormat("Skipping invalid JSON %s", fb_file.string()));
      continue;
    }
    const std::string schema = OptionalString(data, "schema");
    if (!schema.empty() && schema != kOpsReviewBoardFeedbackSchemaV1 &&
        schema != kOpsReviewBoardFeedbackSchemaV2) {
      collection.warnings.push_back(absl::StrFormat(
          "Skipping unknown schema '%s' in %s", schema, fb_file.string()));
      continue;
    }
    auto hist_it = data.find("history");
    if (hist_it == data.end() || !hist_it->is_array()) {
      continue;
    }

    std::string latest_decision;
    std::string last_new_decision;
    json latest_answers = json::object();
    std::string latest_comment;
    std::string latest_at;
    int new_entries = 0;

    for (const auto& entry : *hist_it) {
      if (!entry.is_object()) {
        continue;
      }
      const std::string dec = OptionalString(entry, "decision");
      if (dec == "looks_good" || dec == "needs_changes") {
        latest_decision = dec;
      }
      const std::string at_raw = OptionalString(entry, "at");
      const auto entry_time = ParseIsoTimestamp(at_raw);

      if (cutoff.has_value()) {
        if (!entry_time.has_value() || *entry_time <= *cutoff) {
          continue;
        }
      }
      if (entry_time.has_value() &&
          (!newest_seen.has_value() || *entry_time > *newest_seen)) {
        newest_seen = entry_time;
      }

      if (auto ans_it = entry.find("answers");
          ans_it != entry.end() && ans_it->is_object()) {
        for (auto kv = ans_it->begin(); kv != ans_it->end(); ++kv) {
          latest_answers[kv.key()] = kv.value();
        }
      }
      const std::string comment = OptionalString(entry, "comment");
      if (!comment.empty()) {
        latest_comment = comment;
      }
      if (!at_raw.empty()) {
        latest_at = at_raw;
      }
      if (!dec.empty()) {
        last_new_decision = dec;
      }
      ++new_entries;
    }

    if (new_entries == 0) {
      continue;
    }

    const std::string summary_decision =
        !latest_decision.empty() ? latest_decision : last_new_decision;
    if (latest_answers.empty() && data.contains("answers") &&
        data.at("answers").is_object()) {
      latest_answers = data.at("answers");
    }

    ReviewBoardFeedbackRecord record;
    record.id = board_id;
    record.status = OptionalString(data, "status");
    if (record.status.empty()) {
      record.status = summary_decision;
    }
    record.latest_decision = summary_decision;
    record.latest_answers_json = latest_answers.dump();
    record.latest_comment = latest_comment;
    record.latest_at = latest_at;
    record.new_entry_count = new_entries;
    record.feedback_path = fb_file.string();
    collection.records.push_back(std::move(record));
  }

  if (newest_seen.has_value()) {
    collection.newest_at = absl::FormatTime("%Y-%m-%dT%H:%M:%SZ", *newest_seen,
                                            absl::UTCTimeZone());
  }
  return collection;
}

absl::StatusOr<std::string> ReadReviewFeedbackWatermark(
    const fs::path& state_file) {
  std::error_code ec;
  if (!fs::exists(state_file, ec)) {
    return std::string();
  }
  auto text = ReadFileText(state_file);
  if (!text.ok()) {
    return text.status();
  }
  const json data = json::parse(*text, nullptr, /*allow_exceptions=*/false);
  if (data.is_discarded() || !data.is_object()) {
    return absl::DataLossError(
        absl::StrFormat("Feedback watermark file is not a JSON object: %s",
                        state_file.string()));
  }
  return OptionalString(data, "last_seen_at");
}

absl::Status WriteReviewFeedbackWatermark(const fs::path& state_file,
                                          std::string_view last_seen_at,
                                          int boards_count) {
  if (state_file.empty()) {
    return absl::InvalidArgumentError("Watermark state file path is required");
  }
  std::error_code ec;
  if (state_file.has_parent_path()) {
    fs::create_directories(state_file.parent_path(), ec);
    if (ec) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot create parent directory for %s: %s",
                          state_file.string(), ec.message()));
    }
  }
  const json payload = {
      {"boards_count", boards_count},
      {"last_seen_at", std::string(last_seen_at)},
      {"updated_at", CurrentUtcTimestampIso()},
  };
  return project::WriteProjectFileAtomically(
      state_file.string(), payload.dump(2) + "\n", /*replace_existing=*/true);
}

// ============================================================================
// Landing Requests & Unified Proposals
// ============================================================================

absl::StatusOr<LandingRequest> ParseLandingRequest(std::string_view json_text) {
  const json root = json::parse(json_text, nullptr, /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError("Landing request must be a JSON object");
  }
  if (OptionalString(root, "schema") != kLandingRequestSchema) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Landing request schema must be %s",
                        std::string(kLandingRequestSchema)));
  }

  LandingRequest req;
  req.id = OptionalString(root, "id");
  if (!ValidPacketId(req.id, 96)) {
    return absl::InvalidArgumentError(
        "Landing request id must be 1-96 characters of [A-Za-z0-9._-]");
  }
  req.title = OptionalString(root, "title");
  if (req.title.empty()) {
    return absl::InvalidArgumentError("Landing request title is required");
  }
  req.queue_row = OptionalString(root, "queue_row");
  req.why = OptionalString(root, "why");
  req.candidate_rom = OptionalString(root, "candidate_rom");
  req.candidate_sha256 =
      absl::AsciiStrToLower(OptionalString(root, "candidate_sha256"));
  if (!req.candidate_sha256.empty() && !ValidSha256Hex(req.candidate_sha256)) {
    return absl::InvalidArgumentError(
        "Landing request candidate_sha256 must be 64 hexadecimal characters");
  }
  req.base_sha256 = absl::AsciiStrToLower(OptionalString(root, "base_sha256"));
  if (!req.base_sha256.empty() && !ValidSha256Hex(req.base_sha256)) {
    return absl::InvalidArgumentError(
        "Landing request base_sha256 must be 64 hexadecimal characters");
  }
  if (auto ch_it = root.find("changed");
      ch_it != root.end() && !ch_it->is_null()) {
    if (!ch_it->is_array()) {
      return absl::InvalidArgumentError(
          "Landing request changed must be an array of strings");
    }
    for (const auto& item : *ch_it) {
      if (!item.is_string()) {
        return absl::InvalidArgumentError(
            "Landing request changed must contain strings");
      }
      req.changed.push_back(item.get<std::string>());
    }
  }
  req.diff_png = OptionalString(root, "diff_png");
  req.rollback_hint = OptionalString(root, "rollback_hint");
  req.author = OptionalString(root, "author");
  req.created_at = OptionalString(root, "created_at");
  req.priority = OptionalString(root, "priority");
  if (req.priority.empty()) {
    req.priority = "normal";
  }
  req.status = OptionalString(root, "status");
  if (req.status.empty()) {
    req.status = "pending";
  }
  return req;
}

const char* UnifiedProposalKindName(UnifiedProposalKind kind) {
  switch (kind) {
    case UnifiedProposalKind::kReviewBoard:
      return "review_board";
    case UnifiedProposalKind::kActor:
      return "character";
    case UnifiedProposalKind::kLiveOverworld:
      return "live_overworld";
    case UnifiedProposalKind::kLandingRequest:
      return "landing_request";
    case UnifiedProposalKind::kPlanAgentUpdate:
      return "plan_agent_update";
  }
  return "unknown";
}

absl::StatusOr<ValidatedProposalPacket> ValidateProposalPacket(
    std::string_view json_text, std::string_view fallback_id) {
  const json root = json::parse(json_text, nullptr, /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError("Proposal packet must be a JSON object");
  }
  const std::string schema = OptionalString(root, "schema");
  ValidatedProposalPacket out;
  out.schema = schema;
  out.sha256 = ComputeSourceArtifactSha256(json_text);

  if (schema == kActorProposalSchema) {
    auto actor = ParseActorProposal(json_text);
    if (!actor.ok())
      return actor.status();
    out.kind = UnifiedProposalKind::kActor;
    out.id = actor->id;
    out.title = actor->name;
    out.default_filename = "proposal.json";
    return out;
  }
  if (schema == kOpsLiveOverworldProposalSchemaV2) {
    auto parsed = editor::ParseLiveProposal(json_text, kMaxOverworldMapId + 1,
                                            kMaxTile16Id + 1);
    if (!parsed.ok())
      return parsed.status();
    out.kind = UnifiedProposalKind::kLiveOverworld;
    out.id = parsed->id;
    out.title = parsed->title;
    out.map_id = parsed->map_id;
    out.default_filename = "proposal.json";
    for (const auto& attachment : parsed->attachments)
      out.attachment_paths.push_back(attachment.path);
    return out;
  }
  if (schema == kOpsLiveOverworldProposalSchema) {
    out.kind = UnifiedProposalKind::kLiveOverworld;
    out.id = OptionalString(root, "id");
    if (!ValidPacketId(out.id, 64)) {
      return absl::InvalidArgumentError(
          "Live overworld proposal id must be 1-64 characters of "
          "[A-Za-z0-9._-]");
    }
    out.title = OptionalString(root, "title");
    if (out.title.empty()) {
      return absl::InvalidArgumentError(
          "Live overworld proposal title is required");
    }
    auto map_id = ReadIntFieldInRange(root, "map_id", 0, kMaxOverworldMapId);
    if (!map_id.ok()) {
      return map_id.status();
    }
    out.map_id = *map_id;
    auto cells_it = root.find("cells");
    if (cells_it == root.end() || !cells_it->is_array() || cells_it->empty()) {
      return absl::InvalidArgumentError(
          "Live overworld proposal needs a non-empty cells array");
    }
    if (static_cast<int>(cells_it->size()) > kLiveProposalMaxCells) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Live overworld proposal has more than %d cells",
                          kLiveProposalMaxCells));
    }
    std::vector<bool> seen(kOverworldMapSideCells * kOverworldMapSideCells,
                           false);
    for (const auto& cell : *cells_it) {
      if (!cell.is_object()) {
        return absl::InvalidArgumentError("Each cell must be an object");
      }
      auto x = ReadIntFieldInRange(cell, "x", 0, kOverworldMapSideCells - 1);
      if (!x.ok()) {
        return x.status();
      }
      auto y = ReadIntFieldInRange(cell, "y", 0, kOverworldMapSideCells - 1);
      if (!y.ok()) {
        return y.status();
      }
      auto expected = ReadIntFieldInRange(cell, "expected", 0, kMaxTile16Id);
      if (!expected.ok()) {
        return expected.status();
      }
      auto proposed = ReadIntFieldInRange(cell, "proposed", 0, kMaxTile16Id);
      if (!proposed.ok()) {
        return proposed.status();
      }
      if (*expected == *proposed) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Cell (%d,%d) proposes the tile it expects", *x, *y));
      }
      const size_t idx = static_cast<size_t>(*y) * kOverworldMapSideCells +
                         static_cast<size_t>(*x);
      if (seen[idx]) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Proposal repeats cell (%d,%d)", *x, *y));
      }
      seen[idx] = true;
    }
    if (auto att_it = root.find("attachments");
        att_it != root.end() && !att_it->is_null()) {
      if (!att_it->is_array()) {
        return absl::InvalidArgumentError("attachments must be an array");
      }
      if (static_cast<int>(att_it->size()) > kLiveProposalMaxAttachments) {
        return absl::InvalidArgumentError(
            absl::StrFormat("Proposal has more than %d attachments",
                            kLiveProposalMaxAttachments));
      }
      for (const auto& item : *att_it) {
        if (!item.is_object()) {
          return absl::InvalidArgumentError(
              "Each attachment must be an object");
        }
        const std::string path = OptionalString(item, "path");
        const std::string sha = OptionalString(item, "sha256");
        if (!ValidRelativeAttachmentPng(path)) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Attachment path \"%s\" must be a relative .png path", path));
        }
        if (!ValidSha256Hex(sha)) {
          return absl::InvalidArgumentError(absl::StrFormat(
              "Attachment \"%s\" needs a lowercase 64-hex sha256", path));
        }
        out.attachment_paths.push_back(path);
      }
    }
    out.default_filename = "proposal.json";
    return out;
  }

  if (schema == kLandingRequestSchema) {
    auto req = ParseLandingRequest(json_text);
    if (!req.ok()) {
      return req.status();
    }
    out.kind = UnifiedProposalKind::kLandingRequest;
    out.id = req->id;
    out.title = req->title;
    out.default_filename = "landing_request.json";
    return out;
  }

  if (schema == kPlanAgentUpdateSchema) {
    auto update = PlanAgentUpdate::Parse(json_text);
    if (!update.ok()) {
      return update.status();
    }
    out.kind = UnifiedProposalKind::kPlanAgentUpdate;
    std::string id(fallback_id);
    if (!ValidPacketId(id, 96)) {
      id = "plan-update-" + out.sha256.substr(0, 12);
    }
    out.id = id;
    out.title = absl::StrFormat("Plan agent update (%zu observation%s)",
                                update->observations.size(),
                                update->observations.size() == 1 ? "" : "s");
    out.default_filename = "plan_update.json";
    return out;
  }

  return absl::InvalidArgumentError(absl::StrFormat(
      "Unsupported proposal packet schema \"%s\" (expected %s, %s, or %s)",
      schema, std::string(kOpsLiveOverworldProposalSchema),
      std::string(kLandingRequestSchema), std::string(kPlanAgentUpdateSchema)));
}

UnifiedProposalScan ScanUnifiedProposals(const fs::path& review_boards_dir,
                                         const fs::path& proposals_dir) {
  UnifiedProposalScan scan;
  std::unordered_set<std::string> seen_packets;

  // 1. Review boards.
  if (!review_boards_dir.empty()) {
    ReviewBoardSummaryScan rb_scan =
        ScanReviewBoardSummaries(review_boards_dir);
    for (const auto& board : rb_scan.boards) {
      UnifiedProposalEntry entry;
      entry.kind = UnifiedProposalKind::kReviewBoard;
      entry.id = board.id;
      entry.title = board.title;
      entry.author = board.author;
      entry.summary = !board.ask.empty() ? board.ask : board.title;
      entry.status =
          !board.latest_decision.empty() ? board.latest_decision : board.status;
      entry.priority = board.priority;
      entry.created_at = board.created_at;
      if (!board.subject_kind.empty() && !board.subject_id.empty()) {
        entry.target = board.subject_kind + ":" + board.subject_id;
      } else {
        entry.target = board.subject_id;
      }
      entry.packet_path = (fs::path(board.folder) / "board.json").string();
      entry.feedback_path = board.feedback_path;
      entry.waiting_on_user = board.waiting_on_user;
      seen_packets.insert(entry.packet_path);
      scan.proposals.push_back(std::move(entry));
    }
    for (auto& err : rb_scan.errors) {
      scan.errors.push_back(std::move(err));
    }
  }

  // 2. Proposals directory (top-level *.json + 1-level subdirs).
  std::error_code ec;
  if (!proposals_dir.empty() && fs::is_directory(proposals_dir, ec) && !ec) {
    struct Candidate {
      fs::path path;
      std::string folder_id;
      bool strict_named = false;
    };
    std::vector<Candidate> candidates;

    auto add_file_if_candidate = [&](const fs::path& file,
                                     const std::string& folder_id) {
      std::error_code file_ec;
      if (fs::is_symlink(file, file_ec) ||
          !fs::is_regular_file(file, file_ec) || file_ec) {
        return;
      }
      if (!absl::EqualsIgnoreCase(file.extension().string(), ".json")) {
        return;
      }
      const std::string fname = file.filename().string();
      if (file == ProposalQueueFile(proposals_dir) ||
          absl::StartsWith(fname, "feedback-") || fname == "board.json") {
        return;
      }
      const bool strict =
          (fname == "proposal.json" || fname == "landing_request.json" ||
           fname == "plan_update.json");
      candidates.push_back({file, folder_id, strict});
    };

    std::vector<fs::directory_entry> top_entries;
    for (fs::directory_iterator it(proposals_dir, ec), end; !ec && it != end;
         it.increment(ec)) {
      top_entries.push_back(*it);
    }
    std::sort(top_entries.begin(), top_entries.end(),
              [](const fs::directory_entry& a, const fs::directory_entry& b) {
                return a.path() < b.path();
              });

    for (const auto& entry : top_entries) {
      std::error_code entry_ec;
      if (entry.is_symlink(entry_ec) || entry_ec) {
        continue;
      }
      if (entry.is_regular_file(entry_ec) && !entry_ec) {
        add_file_if_candidate(entry.path(), "");
      } else if (entry.is_directory(entry_ec) && !entry_ec) {
        const std::string sub_id = entry.path().filename().string();
        std::vector<fs::path> sub_files;
        for (fs::directory_iterator sit(entry.path(), entry_ec), send;
             !entry_ec && sit != send; sit.increment(entry_ec)) {
          sub_files.push_back(sit->path());
        }
        std::sort(sub_files.begin(), sub_files.end());
        for (const auto& sf : sub_files) {
          add_file_if_candidate(sf, sub_id);
        }
      }
    }

    for (const auto& cand : candidates) {
      const fs::path canonical = fs::weakly_canonical(cand.path, ec);
      const fs::path resolved = ec ? cand.path : canonical;
      if (!seen_packets.insert(resolved.string()).second) {
        continue;
      }
      auto text = ReadFileText(resolved);
      if (!text.ok()) {
        if (cand.strict_named) {
          scan.errors.push_back(absl::StrFormat("%s: %s", resolved.string(),
                                                text.status().message()));
        }
        continue;
      }
      const json root = json::parse(*text, nullptr, /*allow_exceptions=*/false);
      if (root.is_discarded() || !root.is_object()) {
        if (cand.strict_named) {
          scan.errors.push_back(
              absl::StrFormat("%s: invalid JSON object", resolved.string()));
        }
        continue;
      }
      const std::string schema = OptionalString(root, "schema");
      if (schema != kActorProposalSchema &&
          schema != kOpsLiveOverworldProposalSchema &&
          schema != kOpsLiveOverworldProposalSchemaV2 &&
          schema != kLandingRequestSchema && schema != kPlanAgentUpdateSchema) {
        if (cand.strict_named) {
          scan.errors.push_back(
              absl::StrFormat("%s: unsupported proposal schema '%s'",
                              resolved.string(), schema));
        }
        continue;
      }

      const std::string fallback_id =
          !cand.folder_id.empty() ? cand.folder_id : resolved.stem().string();
      auto validated = ValidateProposalPacket(*text, fallback_id);
      if (!validated.ok()) {
        scan.errors.push_back(absl::StrFormat("%s: %s", resolved.string(),
                                              validated.status().message()));
        continue;
      }

      UnifiedProposalEntry entry;
      entry.kind = validated->kind;
      entry.id = validated->id;
      entry.title = validated->title;
      entry.packet_path = resolved.string();
      const fs::path fb_path = resolved.parent_path() /
                               absl::StrFormat("feedback-%s.json", entry.id);
      entry.feedback_path = fb_path.string();
      const std::string fb_decision = ReadSiblingProposalDecision(fb_path);

      if (validated->kind == UnifiedProposalKind::kActor) {
        entry.target =
            absl::StrFormat("%s:0x%02X", OptionalString(root, "domain"),
                            root.at("target").get<int>());
        entry.status = fb_decision.empty() ? "pending" : fb_decision;
        entry.waiting_on_user = ProposalStatusIsWaiting(entry.status);
      } else if (validated->kind == UnifiedProposalKind::kLiveOverworld) {
        entry.author = OptionalString(root, "author");
        const std::string why = OptionalString(root, "why");
        const size_t cell_count =
            root.contains("cells") && root.at("cells").is_array()
                ? root.at("cells").size()
                : 0;
        entry.summary =
            !why.empty() ? why
                         : absl::StrFormat(
                               "%zu cell%s on map 0x%02X", cell_count,
                               cell_count == 1 ? "" : "s", validated->map_id);
        entry.priority = OptionalString(root, "priority");
        if (entry.priority.empty()) {
          entry.priority = "normal";
        }
        entry.created_at = OptionalString(root, "created_at");
        entry.target = absl::StrFormat("map:0x%02X", validated->map_id);
        entry.status = fb_decision.empty() ? "pending" : fb_decision;
        entry.waiting_on_user = ProposalStatusIsWaiting(entry.status);
      } else if (validated->kind == UnifiedProposalKind::kLandingRequest) {
        auto req = ParseLandingRequest(*text);
        if (req.ok()) {
          entry.author = req->author;
          entry.summary = !req->why.empty() ? req->why : req->title;
          entry.priority = req->priority;
          entry.created_at = req->created_at;
          entry.target =
              !req->queue_row.empty() ? req->queue_row : req->candidate_rom;
          entry.status = fb_decision.empty() ? req->status : fb_decision;
          entry.waiting_on_user = ProposalStatusIsWaiting(entry.status);
        }
      } else if (validated->kind == UnifiedProposalKind::kPlanAgentUpdate) {
        auto update = PlanAgentUpdate::Parse(*text);
        if (update.ok()) {
          entry.author = update->agent;
          entry.created_at = update->observed_utc;
          entry.priority = "normal";
          if (!update->observations.empty()) {
            entry.target = update->observations.begin().key();
          } else {
            entry.target = "plan";
          }
          entry.summary = absl::StrFormat(
              "%zu observation%s, %zu removal%s", update->observations.size(),
              update->observations.size() == 1 ? "" : "s",
              update->remove.size(), update->remove.size() == 1 ? "" : "s");
          entry.status = fb_decision.empty() ? "pending" : fb_decision;
          entry.waiting_on_user = ProposalStatusIsWaiting(entry.status);
        }
      }

      scan.proposals.push_back(std::move(entry));
    }
  }

  // Sort unified list: waiting first, newest first, then priority, then id.
  std::stable_sort(
      scan.proposals.begin(), scan.proposals.end(),
      [](const UnifiedProposalEntry& a, const UnifiedProposalEntry& b) {
        if (a.waiting_on_user != b.waiting_on_user) {
          return a.waiting_on_user;
        }
        const auto ta = ParseIsoTimestamp(a.created_at);
        const auto tb = ParseIsoTimestamp(b.created_at);
        if (ta.has_value() != tb.has_value()) {
          return ta.has_value();
        }
        if (ta.has_value() && *ta != *tb) {
          return *ta > *tb;
        }
        const int pa = PriorityRank(a.priority);
        const int pb = PriorityRank(b.priority);
        if (pa != pb) {
          return pa < pb;
        }
        return a.id < b.id;
      });

  return scan;
}

// ============================================================================
// Project Plan Validation & Unified Snapshot Loader
// ============================================================================

PlanningValidationResult ValidateProjectPlan(
    const ProjectPlan& plan, const PlanningValidationContext& context) {
  PlanningValidationResult result;

  // 1. Validate IDs across all collections.
  CheckCollectionIds(plan.milestones, "milestone", &result);
  CheckCollectionIds(plan.route_steps, "step", &result);
  CheckCollectionIds(plan.route_items, "item", &result);
  CheckCollectionIds(plan.decisions, "decision", &result);
  if (const auto id_status = plan.ValidateIds();
      !id_status.ok() && result.error_count == 0) {
    result.issues.push_back(PlanningValidationIssue{
        .severity = "error",
        .code = "invalid_id",
        .target = "plan",
        .message = std::string(id_status.message()),
    });
    ++result.error_count;
  }

  // 2. Orphaned agent_status observations.
  for (const auto& orphan : OrphanedPlanAgentObservations(plan)) {
    result.issues.push_back(PlanningValidationIssue{
        .severity = "warning",
        .code = "orphaned_observation",
        .target = orphan,
        .message = absl::StrFormat(
            "agent_status observation \"%s\" does not match any existing plan "
            "entry",
            orphan),
    });
    ++result.warning_count;
  }

  // 3. Empty titles and target bounds on milestones, route steps, items,
  //    and decisions.
  for (const auto& m : plan.milestones) {
    if (absl::StripAsciiWhitespace(m.title).empty()) {
      result.issues.push_back(PlanningValidationIssue{
          .severity = "warning",
          .code = "empty_title",
          .target = "milestone:" + m.id,
          .message =
              absl::StrFormat("Milestone \"%s\" has an empty title", m.id),
      });
      ++result.warning_count;
    }
  }

  for (const auto& step : plan.route_steps) {
    if (absl::StripAsciiWhitespace(step.title).empty()) {
      result.issues.push_back(PlanningValidationIssue{
          .severity = "warning",
          .code = "empty_title",
          .target = "step:" + step.id,
          .message =
              absl::StrFormat("Route step \"%s\" has an empty title", step.id),
      });
      ++result.warning_count;
    }
    ValidateTargetsList(step.targets, "step:" + step.id, &result);
  }

  for (const auto& item : plan.route_items) {
    if (!item.step.empty() && plan.FindStep(item.step) < 0) {
      result.issues.push_back(PlanningValidationIssue{
          .severity = "warning",
          .code = "unknown_step_ref",
          .target = "item:" + item.id,
          .message = absl::StrFormat(
              "Route item \"%s\" references unknown step \"%s\"", item.id,
              item.step),
      });
      ++result.warning_count;
    }
  }

  for (const auto& decision : plan.decisions) {
    ValidateTargetsList(decision.targets, "decision:" + decision.id, &result);
  }

  // 4. Configured optional project files.
  ValidateOptionalContextFiles(context, &result);

  return result;
}

absl::StatusOr<PlanningOpsSnapshot> LoadPlanningOpsSnapshot(
    const project::YazeProject& project) {
  PlanningOpsSnapshot snap;
  snap.project_path = project.filepath;
  snap.plan_path = project.PlanningFilePath();
  snap.queue_path = project.PlanningQueueFilePath();
  snap.locks_path = project.PlanningLocksFilePath();
  snap.review_boards_dir = project.ReviewBoardsDirectoryPath();
  snap.proposals_dir = project.ProposalsDirectoryPath();
  snap.checkpoints_path = project.PlanningCheckpointsFilePath();
  snap.expectations_path = project.PlanningExpectationsFilePath();

  PlanningValidationContext val_ctx;
  val_ctx.queue_file = snap.queue_path;
  val_ctx.locks_file = snap.locks_path;
  val_ctx.checkpoints_file = snap.checkpoints_path;
  val_ctx.expectations_file = snap.expectations_path;

  if (!snap.plan_path.empty()) {
    std::string source;
    auto loaded = ProjectPlan::LoadFromFile(snap.plan_path, &source);
    if (loaded.ok()) {
      snap.has_plan = true;
      snap.plan = std::move(*loaded);
      snap.plan_sha256 = ComputeSourceArtifactSha256(source);
      snap.validation = ValidateProjectPlan(snap.plan, val_ctx);
    } else {
      snap.load_warnings.push_back(
          absl::StrFormat("plan: %s", loaded.status().message()));
      snap.validation.issues.push_back(PlanningValidationIssue{
          .severity = "error",
          .code = "plan_load_failed",
          .target = snap.plan_path,
          .message = std::string(loaded.status().message()),
      });
      ++snap.validation.error_count;
      ValidateOptionalContextFiles(val_ctx, &snap.validation);
    }
  } else {
    ValidateOptionalContextFiles(val_ctx, &snap.validation);
  }

  if (!snap.queue_path.empty()) {
    auto text = ReadFileText(snap.queue_path);
    if (text.ok()) {
      snap.queue_items = ParsePlanningQueueMarkdown(*text);
    } else {
      snap.load_warnings.push_back(
          absl::StrFormat("queue: %s", text.status().message()));
    }
  }

  if (!snap.locks_path.empty()) {
    auto text = ReadFileText(snap.locks_path);
    if (text.ok()) {
      const std::string_view trimmed = absl::StripAsciiWhitespace(*text);
      if (!trimmed.empty() &&
          (trimmed.front() == '{' || trimmed.front() == '[')) {
        snap.locks = ParsePlanningLocksJson(*text);
      } else {
        snap.locks = ParsePlanningLocksMarkdown(*text);
      }
    } else {
      snap.load_warnings.push_back(
          absl::StrFormat("locks: %s", text.status().message()));
    }
  }

  if (!project.rom_metadata.editor_lock_file.empty()) {
    snap.editor_lock = InspectEditorLockFile(
        project.GetAbsolutePath(project.rom_metadata.editor_lock_file));
  }

  if (!snap.review_boards_dir.empty()) {
    ReviewBoardSummaryScan rb =
        ScanReviewBoardSummaries(snap.review_boards_dir);
    snap.review_boards = std::move(rb.boards);
    for (auto& err : rb.errors) {
      snap.load_warnings.push_back("review_board: " + err);
    }
  }

  if (!snap.review_boards_dir.empty() || !snap.proposals_dir.empty()) {
    UnifiedProposalScan prop =
        ScanUnifiedProposals(snap.review_boards_dir, snap.proposals_dir);
    snap.proposals = std::move(prop.proposals);
    // Only record proposal errors that didn't already come from review boards.
    std::unordered_set<std::string> seen(snap.load_warnings.begin(),
                                         snap.load_warnings.end());
    for (const auto& err : prop.errors) {
      if (seen.contains("review_board: " + err)) {
        continue;
      }
      snap.load_warnings.push_back("proposal: " + err);
    }
  }

  if (!snap.checkpoints_path.empty()) {
    auto text = ReadFileText(snap.checkpoints_path);
    if (text.ok()) {
      const json doc = json::parse(*text, nullptr, /*allow_exceptions=*/false);
      if (!doc.is_discarded()) {
        snap.checkpoints_count = CountJsonCheckpoints(doc);
      } else {
        snap.load_warnings.push_back(absl::StrFormat(
            "checkpoints: invalid JSON in %s", snap.checkpoints_path));
      }
    } else {
      snap.load_warnings.push_back(
          absl::StrFormat("checkpoints: %s", text.status().message()));
    }
  }

  if (!snap.expectations_path.empty()) {
    auto text = ReadFileText(snap.expectations_path);
    if (text.ok()) {
      const json doc = json::parse(*text, nullptr, /*allow_exceptions=*/false);
      if (!doc.is_discarded()) {
        snap.expectations_count = CountJsonExpectations(doc);
      } else {
        snap.load_warnings.push_back(absl::StrFormat(
            "expectations: invalid JSON in %s", snap.expectations_path));
      }
    } else {
      snap.load_warnings.push_back(
          absl::StrFormat("expectations: %s", text.status().message()));
    }
  }

  return snap;
}

}  // namespace yaze::core
