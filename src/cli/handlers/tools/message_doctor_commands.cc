#include "cli/handlers/tools/message_doctor_commands.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <unordered_set>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/editor/message/message_data.h"
#include "cli/handlers/tools/diagnostic_types.h"
#include "rom/rom.h"

namespace yaze {
namespace cli {
namespace {

void StampMessage(DiagnosticFinding& finding, int message_id, int line = -1) {
  finding.finding_key =
      absl::StrFormat("message_doctor.%s.%d", finding.id, message_id);
  if (line > 0) {
    finding.finding_key += absl::StrFormat(".L%d", line);
  }
  finding.jump_target = JumpTarget{"message", message_id, -1, -1};
}

int LineNumberFromWarning(const std::string& warning) {
  if (!absl::StartsWith(warning, "Line ")) {
    return -1;
  }
  int line = 0;
  for (size_t i = 5; i < warning.size() && std::isdigit(warning[i]); ++i) {
    line = line * 10 + (warning[i] - '0');
  }
  return line > 0 ? line : -1;
}

void ValidateControlCodes(const editor::MessageData& msg,
                          DiagnosticReport& report) {
  for (size_t i = 0; i < msg.Data.size(); ++i) {
    uint8_t byte = msg.Data[i];
    if (byte >= 0x67 && byte <= 0x80) {
      auto cmd = editor::FindMatchingCommand(byte);
      if (!cmd.has_value()) {
        DiagnosticFinding finding;
        finding.id = "unknown_control_code";
        finding.severity = DiagnosticSeverity::kWarning;
        finding.message = absl::StrFormat(
            "Unknown control code 0x%02X in message %d", byte, msg.ID);
        finding.location = absl::StrFormat("Message %d offset %zu", msg.ID, i);
        finding.fixable = false;
        StampMessage(finding, msg.ID);
        report.AddFinding(finding);
      } else if (cmd->HasArgument) {
        if (i + 1 >= msg.Data.size()) {
          DiagnosticFinding finding;
          finding.id = "missing_command_arg";
          finding.severity = DiagnosticSeverity::kError;
          finding.message = absl::StrFormat(
              "Control code [%s] missing argument in message %d", cmd->Token,
              msg.ID);
          finding.location =
              absl::StrFormat("Message %d offset %zu", msg.ID, i);
          finding.fixable = false;
          StampMessage(finding, msg.ID);
          report.AddFinding(finding);
        } else {
          ++i;
        }
      }
    }
  }
}

void ValidateDictionaryRefs(const editor::MessageData& msg,
                            const std::vector<editor::DictionaryEntry>& dict,
                            DiagnosticReport& report) {
  for (size_t i = 0; i < msg.Data.size(); ++i) {
    uint8_t byte = msg.Data[i];
    if (byte >= editor::DICTOFF) {
      int dict_idx = byte - editor::DICTOFF;
      if (dict_idx >= static_cast<int>(dict.size())) {
        DiagnosticFinding finding;
        finding.id = "invalid_dict_ref";
        finding.severity = DiagnosticSeverity::kError;
        finding.message = absl::StrFormat(
            "Invalid dictionary reference [D:%02X] in message %d (max valid: "
            "%02X)",
            dict_idx, msg.ID, static_cast<int>(dict.size()) - 1);
        finding.location = absl::StrFormat("Message %d offset %zu", msg.ID, i);
        finding.fixable = false;
        StampMessage(finding, msg.ID);
        report.AddFinding(finding);
      }
    }
  }
}

void CheckCorruptionPatterns(const editor::MessageData& msg,
                             DiagnosticReport& report) {
  int zero_run = 0;
  int ff_run = 0;
  const int kCorruptionThreshold = 10;

  for (uint8_t byte : msg.Data) {
    if (byte == 0x00) {
      zero_run++;
      ff_run = 0;
    } else if (byte == 0xFF) {
      ff_run++;
      zero_run = 0;
    } else {
      zero_run = 0;
      ff_run = 0;
    }

    if (zero_run >= kCorruptionThreshold) {
      DiagnosticFinding finding;
      finding.id = "possible_corruption_zeros";
      finding.severity = DiagnosticSeverity::kWarning;
      finding.message = absl::StrFormat(
          "Large block of zeros (%d bytes) in message %d", zero_run, msg.ID);
      finding.location = absl::StrFormat("Message %d", msg.ID);
      finding.suggested_action = "Check if message data is corrupted";
      finding.fixable = false;
      StampMessage(finding, msg.ID);
      report.AddFinding(finding);
      break;
    }

    if (ff_run >= kCorruptionThreshold) {
      DiagnosticFinding finding;
      finding.id = "possible_corruption_ff";
      finding.severity = DiagnosticSeverity::kWarning;
      finding.message = absl::StrFormat(
          "Large block of 0xFF (%d bytes) in message %d", ff_run, msg.ID);
      finding.location = absl::StrFormat("Message %d", msg.ID);
      finding.suggested_action = "Check if message data is corrupted or erased";
      finding.fixable = false;
      StampMessage(finding, msg.ID);
      report.AddFinding(finding);
      break;
    }
  }
}

void ValidateLineWidths(const editor::MessageData& msg,
                        DiagnosticReport& report) {
  auto warnings = editor::ValidateMessageLineWidths(msg.ContentsParsed);
  for (const auto& warning : warnings) {
    DiagnosticFinding finding;
    finding.id = "line_too_wide";
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = absl::StrFormat("Message %d: %s", msg.ID, warning);
    finding.location = absl::StrFormat("Message %d", msg.ID);
    finding.suggested_action = "Shorten line or add a line break command";
    finding.fixable = true;
    StampMessage(finding, msg.ID, LineNumberFromWarning(warning));
    report.AddFinding(finding);
  }
}

bool IsSpaceByte(uint8_t byte) {
  return byte == 0x59 || (byte >= 0x62 && byte <= 0x65);
}

bool IsLineBreak(uint8_t byte) {
  return byte == 0x74 || byte == 0x75 || byte == 0x76 || byte == 0x73 ||
         byte == 0x7E;
}

bool OpensNewBox(uint8_t byte) {
  return byte == 0x73 || byte == 0x7E;
}

struct WidthWalker {
  const std::vector<editor::DictionaryEntry>& dictionary;
  MessageWidthLimits limits;
  std::vector<MessageWidthIssue> issues;
  int line = 1;
  int page = 1;
  int page_lines = 1;
  int visible = 0;
  bool all_spaces = true;
  bool page_flagged = false;
  std::unordered_set<int> dict_stack;

  void FlushLine() {
    if (visible > limits.max_line_chars && !all_spaces) {
      issues.push_back(
          MessageWidthIssue{false, line, page, visible, page_lines});
    }
  }

  void BreakLine(uint8_t byte) {
    FlushLine();
    if (OpensNewBox(byte)) {
      page++;
      line++;
      page_lines = 1;
      page_flagged = false;
    } else {
      line++;
      page_lines++;
      if (page_lines > limits.max_lines_per_page && !page_flagged) {
        issues.push_back(
            MessageWidthIssue{true, line, page, visible, page_lines});
        page_flagged = true;
      }
    }
    visible = 0;
    all_spaces = true;
  }

  void Walk(const std::vector<uint8_t>& data, int depth) {
    for (size_t i = 0; i < data.size(); ++i) {
      const uint8_t byte = data[i];
      if (byte == editor::kMessageTerminator || byte == 0xFF) {
        break;
      }
      if (byte == editor::kBankSwitchCommand) {
        continue;
      }
      if (byte >= editor::DICTOFF) {
        const int index = byte - editor::DICTOFF;
        if (index >= 0 && index < static_cast<int>(dictionary.size()) &&
            depth < 4 && dict_stack.insert(index).second) {
          Walk(dictionary[index].Data, depth + 1);
          dict_stack.erase(index);
        }
        continue;
      }
      auto command = editor::FindMatchingCommand(byte);
      if (command.has_value()) {
        if (IsLineBreak(byte)) {
          BreakLine(byte);
        }
        if (command->HasArgument && i + 1 < data.size()) {
          ++i;
        }
        continue;
      }
      if (!IsSpaceByte(byte)) {
        all_spaces = false;
      }
      visible++;
    }
  }
};

bool RegionLooksExpanded(const uint8_t* data, int start, int end) {
  if (start < 0 || end < start) {
    return false;
  }
  const int sample = std::min(end, start + 64);
  bool saw_text = false;
  bool saw_terminator = false;
  for (int i = start; i <= sample; ++i) {
    if (data[i] == editor::kMessageTerminator) {
      saw_terminator = true;
    } else if (data[i] != 0x00 && data[i] != 0xFF) {
      saw_text = true;
    }
  }
  return saw_text && saw_terminator;
}

bool ContainsToken(const std::string& text, const char* token) {
  return absl::StrContains(absl::AsciiStrToLower(text),
                           absl::AsciiStrToLower(token));
}

void CheckVanillaLeaks(const editor::MessageData& msg,
                       DiagnosticReport& report) {
  const std::string& text = msg.ContentsParsed;
  const struct Leak {
    const char* token;
    DiagnosticSeverity severity;
  } leaks[] = {
      {"TODO", DiagnosticSeverity::kWarning},
      {"FIXME", DiagnosticSeverity::kWarning},
      {"Hyrule", DiagnosticSeverity::kInfo},
      {"Agahnim", DiagnosticSeverity::kInfo},
  };
  for (const auto& leak : leaks) {
    if (!ContainsToken(text, leak.token)) {
      continue;
    }
    DiagnosticFinding finding;
    finding.id = "vanilla_leak";
    finding.severity = leak.severity;
    finding.message = absl::StrFormat(
        "Message %d contains placeholder text '%s'", msg.ID, leak.token);
    finding.location = absl::StrFormat("Message %d", msg.ID);
    finding.fixable = true;
    finding.finding_key = absl::StrFormat("message_doctor.vanilla_leak.%d.%s",
                                          msg.ID, leak.token);
    finding.jump_target = JumpTarget{"message", msg.ID, -1, -1};
    report.AddFinding(finding);
  }
}

std::optional<int> ParseAsmLiteral(const std::string& token) {
  std::string text = token;
  if (!text.empty() && text.front() == '#') {
    text.erase(text.begin());
  }
  if (text.empty()) {
    return std::nullopt;
  }
  bool hex = false;
  if (text.front() == '$') {
    hex = true;
    text.erase(text.begin());
  }
  if (text.empty()) {
    return std::nullopt;
  }
  int value = 0;
  try {
    size_t used = 0;
    value = std::stoi(text, &used, hex ? 16 : 10);
    if (used != text.size()) {
      return std::nullopt;
    }
  } catch (const std::exception&) {
    return std::nullopt;
  }
  return value;
}

std::optional<int> LiteralOnLine(const std::string& line) {
  const auto hash = line.find('#');
  if (hash == std::string::npos) {
    return std::nullopt;
  }
  size_t end = hash + 1;
  if (end < line.size() && line[end] == '$') {
    ++end;
  }
  while (end < line.size() &&
         std::isxdigit(static_cast<unsigned char>(line[end]))) {
    ++end;
  }
  if (end == hash + 1) {
    return std::nullopt;
  }
  return ParseAsmLiteral(line.substr(hash, end - hash));
}

bool LineStoresMessageRegister(const std::string& line) {
  const std::string lower = absl::AsciiStrToLower(line);
  return absl::StrContains(lower, "$1cf0") ||
         absl::StrContains(lower, "$7e1cf0") ||
         absl::StrContains(lower, "$001cf0");
}

bool LineCallsShowMessage(const std::string& line) {
  return absl::StrContains(line, "ShowMessage") ||
         absl::StrContains(line, "ShowUnconditionalMessage");
}

void EmitFindings(resources::OutputFormatter& formatter,
                  const DiagnosticReport& report) {
  if (!formatter.IsJson()) {
    return;
  }
  formatter.BeginArray("findings");
  for (const auto& finding : report.findings) {
    formatter.AddRawJsonArrayItem(finding.ToJson().dump());
  }
  formatter.EndArray();
}

}  // namespace

std::vector<MessageWidthIssue> MeasureMessageBox(
    const std::vector<uint8_t>& data,
    const std::vector<editor::DictionaryEntry>& dictionary,
    const MessageWidthLimits& limits) {
  WidthWalker walker{dictionary, limits, {}, 1, 1, 1, 0, true, false, {}};
  walker.Walk(data, 0);
  walker.FlushLine();
  return walker.issues;
}

std::vector<DiagnosticFinding> ScanAsmMessageReferences(
    const std::filesystem::path& code_dir, int message_count,
    const std::vector<int>& empty_ids) {
  std::vector<DiagnosticFinding> findings;
  std::error_code ec;
  if (!std::filesystem::exists(code_dir, ec) ||
      !std::filesystem::is_directory(code_dir, ec)) {
    DiagnosticFinding finding;
    finding.id = "asm_refs_missing_dir";
    finding.severity = DiagnosticSeverity::kError;
    finding.message = absl::StrFormat("Assembly folder does not exist: %s",
                                      code_dir.string());
    finding.finding_key = "message_doctor.asm_refs_missing_dir";
    findings.push_back(finding);
    return findings;
  }

  std::unordered_set<int> empty;
  empty.insert(empty_ids.begin(), empty_ids.end());

  const auto options =
      std::filesystem::directory_options::skip_permission_denied;
  std::filesystem::recursive_directory_iterator it(code_dir, options, ec);
  const std::filesystem::recursive_directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    std::error_code status_ec;
    if (!it->is_regular_file(status_ec) || status_ec) {
      continue;
    }
    std::string extension = it->path().extension().string();
    extension = absl::AsciiStrToLower(extension);
    if (extension != ".asm") {
      continue;
    }
    std::ifstream file(it->path());
    if (!file) {
      continue;
    }
    std::string line;
    std::optional<int> pending_literal;
    int pending_line = 0;
    int line_number = 0;
    while (std::getline(file, line)) {
      ++line_number;
      if (auto literal = LiteralOnLine(line)) {
        pending_literal = literal;
        pending_line = line_number;
      }
      const bool uses_message =
          LineCallsShowMessage(line) || LineStoresMessageRegister(line);
      if (!uses_message || !pending_literal.has_value()) {
        continue;
      }
      if (line_number - pending_line > 6) {
        continue;
      }
      const int message_id = *pending_literal;
      const bool out_of_range =
          message_id < 0 || (message_count >= 0 && message_id >= message_count);
      const bool empty_message = empty.count(message_id) > 0;
      if (!out_of_range && !empty_message) {
        continue;
      }
      DiagnosticFinding finding;
      finding.id =
          out_of_range ? "asm_message_out_of_range" : "asm_message_empty";
      finding.severity = DiagnosticSeverity::kError;
      finding.message = absl::StrFormat(
          "%s references message %d (%s) at %s:%d",
          LineCallsShowMessage(line) ? "ShowMessage" : "STA $1CF0", message_id,
          out_of_range ? "out of range" : "empty",
          it->path().filename().string(), line_number);
      finding.location =
          absl::StrFormat("%s:%d", it->path().generic_string(), line_number);
      finding.finding_key =
          absl::StrFormat("message_doctor.%s.%d.%s.%d", finding.id, message_id,
                          it->path().filename().string(), line_number);
      finding.jump_target = JumpTarget{"message", message_id, -1, -1};
      findings.push_back(finding);
      pending_literal.reset();
    }
  }
  return findings;
}

absl::Status MessageDoctorCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& args,
    resources::OutputFormatter& formatter) {
  bool verbose = args.HasFlag("verbose");
  const bool check_width = args.HasFlag("check-width");
  const bool check_expanded = args.HasFlag("check-expanded");
  const bool check_leaks = args.HasFlag("check-vanilla-leaks");
  const auto asm_dir = args.GetString("check-asm-refs");
  MessageWidthLimits limits;
  if (auto chars = args.GetInt("max-line-chars"); chars.ok()) {
    limits.max_line_chars = *chars;
  }
  if (auto lines = args.GetInt("max-lines-per-page"); lines.ok()) {
    limits.max_lines_per_page = *lines;
  }

  DiagnosticReport report;

  if (!rom || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }

  constexpr size_t kDictionaryBankEnd = 0x78000;
  if (rom->size() < kDictionaryBankEnd) {
    DiagnosticFinding finding;
    finding.id = "dictionary_out_of_bounds";
    finding.severity = DiagnosticSeverity::kCritical;
    finding.message =
        absl::StrFormat("ROM is 0x%zX bytes; the dictionary tables need 0x%zX",
                        rom->size(), kDictionaryBankEnd);
    finding.location = "Dictionary Tables";
    finding.fixable = false;
    finding.finding_key = "message_doctor.dictionary_out_of_bounds";
    report.AddFinding(finding);

    formatter.AddField("total_findings", report.TotalFindings());
    formatter.AddField("critical_count", report.critical_count);
    EmitFindings(formatter, report);
    if (!formatter.IsJson()) {
      std::cout << finding.message << "\n";
    }
    return absl::OkStatus();
  }
  std::vector<editor::DictionaryEntry> dictionary;
  try {
    dictionary = editor::BuildDictionaryEntries(rom);
  } catch (const std::exception& e) {
    DiagnosticFinding finding;
    finding.id = "dictionary_build_failed";
    finding.severity = DiagnosticSeverity::kCritical;
    finding.message =
        absl::StrFormat("Failed to build dictionary: %s", e.what());
    finding.location = "Dictionary Tables";
    finding.fixable = false;
    finding.finding_key = "message_doctor.dictionary_build_failed";
    report.AddFinding(finding);

    formatter.AddField("total_findings", report.TotalFindings());
    formatter.AddField("critical_count", report.critical_count);
    EmitFindings(formatter, report);
    return absl::OkStatus();
  }

  std::vector<editor::MessageData> messages;
  try {
    uint8_t* mutable_data = const_cast<uint8_t*>(rom->data());
    const int scan_end = static_cast<int>(std::min<size_t>(
        rom->size(), static_cast<size_t>(editor::kTextDataEnd)));
    messages =
        editor::ReadAllTextData(mutable_data, editor::kTextData, scan_end);

  } catch (const std::exception& e) {
    DiagnosticFinding finding;
    finding.id = "message_scan_failed";
    finding.severity = DiagnosticSeverity::kCritical;
    finding.message = absl::StrFormat("Failed to scan messages: %s", e.what());
    finding.location = "Message Data Region";
    finding.fixable = false;
    finding.finding_key = "message_doctor.message_scan_failed";
    report.AddFinding(finding);
  }

  int valid_count = 0;
  int empty_count = 0;
  std::vector<int> empty_ids;

  for (const auto& msg : messages) {
    if (msg.Data.empty()) {
      empty_count++;
      empty_ids.push_back(msg.ID);
      continue;
    }

    ValidateControlCodes(msg, report);
    ValidateDictionaryRefs(msg, dictionary, report);
    CheckCorruptionPatterns(msg, report);
    ValidateLineWidths(msg, report);
    if (check_width) {
      for (const auto& issue :
           MeasureMessageBox(msg.Data, dictionary, limits)) {
        DiagnosticFinding finding;
        finding.severity = DiagnosticSeverity::kWarning;
        finding.location = absl::StrFormat("Message %d", msg.ID);
        finding.fixable = true;
        finding.jump_target = JumpTarget{"message", msg.ID, -1, -1};
        if (issue.page_overflow) {
          finding.id = "box_page_overflow";
          finding.message = absl::StrFormat(
              "Message %d page %d has %d lines (max %d)", msg.ID, issue.page,
              issue.page_lines, limits.max_lines_per_page);
          finding.finding_key = absl::StrFormat(
              "message_doctor.box_page_overflow.%d.P%d", msg.ID, issue.page);
        } else {
          finding.id = "box_line_too_wide";
          finding.message = absl::StrFormat(
              "Message %d line %d has %d visible characters (max %d)", msg.ID,
              issue.line, issue.visible_chars, limits.max_line_chars);
          finding.finding_key = absl::StrFormat(
              "message_doctor.box_line_too_wide.%d.L%d", msg.ID, issue.line);
        }
        report.AddFinding(finding);
      }
    }
    if (check_leaks) {
      CheckVanillaLeaks(msg, report);
    }
    valid_count++;
  }

  if (check_expanded) {
    const int start = editor::GetExpandedTextDataStart();
    const int end = editor::GetExpandedTextDataEnd();
    if (rom->size() <= static_cast<size_t>(start) ||
        !RegionLooksExpanded(
            rom->data(), start,
            std::min(end, static_cast<int>(rom->size()) - 1))) {
      formatter.AddField("expanded_messages", "skipped");
    } else {
      try {
        uint8_t* mutable_data = const_cast<uint8_t*>(rom->data());
        const auto expanded = editor::ReadExpandedTextData(
            mutable_data, start,
            std::min(end, static_cast<int>(rom->size()) - 1));
        formatter.AddField("expanded_messages",
                           static_cast<int>(expanded.size()));
        for (const auto& msg : expanded) {
          if (msg.Data.empty()) {
            DiagnosticFinding finding;
            finding.id = "expanded_empty_message";
            finding.severity = DiagnosticSeverity::kWarning;
            finding.message =
                absl::StrFormat("Expanded message %d is empty", msg.ID);
            finding.finding_key = absl::StrFormat(
                "message_doctor.expanded_empty_message.%d", msg.ID);
            finding.jump_target = JumpTarget{"message", msg.ID, -1, -1};
            report.AddFinding(finding);
          }
          if (check_width) {
            for (const auto& issue :
                 MeasureMessageBox(msg.Data, dictionary, limits)) {
              DiagnosticFinding finding;
              finding.id = issue.page_overflow ? "expanded_box_page_overflow"
                                               : "expanded_box_line_too_wide";
              finding.severity = DiagnosticSeverity::kWarning;
              finding.message = absl::StrFormat(
                  "Expanded message %d exceeds the dialogue box", msg.ID);
              finding.finding_key = absl::StrFormat(
                  "message_doctor.%s.%d.L%d", finding.id, msg.ID, issue.line);
              finding.jump_target = JumpTarget{"message", msg.ID, -1, -1};
              report.AddFinding(finding);
            }
          }
        }
      } catch (const std::exception& e) {
        DiagnosticFinding finding;
        finding.id = "expanded_scan_failed";
        finding.severity = DiagnosticSeverity::kError;
        finding.message =
            absl::StrFormat("Expanded message scan failed: %s", e.what());
        finding.finding_key = "message_doctor.expanded_scan_failed";
        report.AddFinding(finding);
      }
    }
  }

  if (asm_dir.has_value()) {
    auto asm_findings =
        ScanAsmMessageReferences(std::filesystem::path(*asm_dir),
                                 static_cast<int>(messages.size()), empty_ids);
    for (auto& finding : asm_findings) {
      report.AddFinding(finding);
    }
    formatter.AddField("asm_ref_findings",
                       static_cast<int>(asm_findings.size()));
  }

  formatter.AddField("messages_scanned", static_cast<int>(messages.size()));
  formatter.AddField("valid_messages", valid_count);
  formatter.AddField("empty_messages", empty_count);
  formatter.AddField("dictionary_entries", static_cast<int>(dictionary.size()));
  formatter.AddField("total_findings", report.TotalFindings());
  formatter.AddField("critical_count", report.critical_count);
  formatter.AddField("error_count", report.error_count);
  formatter.AddField("warning_count", report.warning_count);
  formatter.AddField("info_count", report.info_count);
  formatter.AddField("fixable_count", report.fixable_count);
  if (check_width) {
    formatter.AddField("max_line_chars", limits.max_line_chars);
    formatter.AddField("max_lines_per_page", limits.max_lines_per_page);
  }

  EmitFindings(formatter, report);

  if (!formatter.IsJson()) {
    std::cout << "\n";
    std::cout << "╔════════════════════════════════════════════════════════════"
                 "═══╗\n";
    std::cout << "║                     MESSAGE DOCTOR                         "
                 "   ║\n";
    std::cout << "╠════════════════════════════════════════════════════════════"
                 "═══╣\n";
    std::cout << absl::StrFormat("║  Messages Scanned: %-42d ║\n",
                                 static_cast<int>(messages.size()));
    std::cout << absl::StrFormat("║  Valid Messages: %-44d ║\n", valid_count);
    std::cout << absl::StrFormat("║  Empty Messages: %-44d ║\n", empty_count);
    std::cout << absl::StrFormat("║  Dictionary Entries: %-40d ║\n",
                                 static_cast<int>(dictionary.size()));
    std::cout << "╠════════════════════════════════════════════════════════════"
                 "═══╣\n";
    std::cout << absl::StrFormat(
        "║  Findings: %d total (%d errors, %d warnings, %d info)%-8s ║\n",
        report.TotalFindings(), report.error_count, report.warning_count,
        report.info_count, "");
    if (report.fixable_count > 0) {
      std::cout << absl::StrFormat("║  Fixable Issues: %-44d ║\n",
                                   report.fixable_count);
    }
    std::cout << "╚════════════════════════════════════════════════════════════"
                 "═══╝\n";

    if (verbose && !report.findings.empty()) {
      std::cout << "\n=== Detailed Findings ===\n";
      for (const auto& finding : report.findings) {
        std::cout << "  " << finding.FormatText() << "\n";
      }
    } else if (!verbose && report.HasProblems()) {
      std::cout << "\nUse --verbose to see detailed findings.\n";
    }

    if (!report.HasProblems()) {
      std::cout << "\n  \033[1;32mNo critical issues found.\033[0m\n";
    }
    std::cout << "\n";
  }

  return absl::OkStatus();
}

}  // namespace cli
}  // namespace yaze
