#include "cli/handlers/tools/message_doctor_commands.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string_view>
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
  const int sample = std::min(end, start + 512);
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

// If the default expanded bank starts with the standard 65816 bank-switch
// loader (LDA $02 : AND #$00FF : CMP #$000E : BNE + : LDA #data : STA $00 :
// LDA #bank : STA $02 : JML $0ED3FC), advance past the loader to the payload.
int ResolveExpandedTextStart(const uint8_t* data, size_t size,
                             int configured_start, int end) {
  if (configured_start != editor::kExpandedTextDataDefault ||
      configured_start < 0 ||
      size < static_cast<size_t>(configured_start + 24)) {
    return configured_start;
  }
  const uint8_t* p = data + configured_start;
  const bool matches_loader =
      p[0] == 0xA5 && p[1] == 0x02 && p[2] == 0x29 && p[3] == 0xFF &&
      p[4] == 0x00 && p[5] == 0xC9 && p[6] == 0x0E && p[7] == 0x00 &&
      p[8] == 0xD0 && p[10] == 0xA9 && p[13] == 0x85 && p[14] == 0x00 &&
      p[15] == 0xA9 && p[18] == 0x85 && p[19] == 0x02 && p[20] == 0x5C &&
      p[21] == 0xFC && p[22] == 0xD3 && p[23] == 0x0E;
  if (!matches_loader) {
    return configured_start;
  }
  const uint32_t snes_lo =
      static_cast<uint32_t>(p[11]) | (static_cast<uint32_t>(p[12]) << 8);
  const uint32_t snes_bank = static_cast<uint32_t>(p[16]);
  if (snes_lo < 0x8000) {
    return configured_start;
  }
  const int decoded_pc =
      static_cast<int>(((snes_bank & 0x7Fu) << 15) | (snes_lo & 0x7FFFu));
  if (decoded_pc > configured_start && decoded_pc <= end) {
    return decoded_pc;
  }
  return configured_start;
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

std::optional<int> ParseAsmLiteral(std::string_view token) {
  std::string_view text = absl::StripAsciiWhitespace(token);
  if (!text.empty() && text.front() == '#') {
    text.remove_prefix(1);
  }
  if (text.empty()) {
    return std::nullopt;
  }
  bool hex = false;
  if (text.front() == '$') {
    hex = true;
    text.remove_prefix(1);
  }
  if (text.empty()) {
    return std::nullopt;
  }
  int value = 0;
  try {
    size_t used = 0;
    std::string owned(text);
    value = std::stoi(owned, &used, hex ? 16 : 10);
    if (used != owned.size()) {
      return std::nullopt;
    }
  } catch (const std::exception&) {
    return std::nullopt;
  }
  return value;
}

std::string_view StripAsmComment(std::string_view line) {
  const auto semi = line.find(';');
  if (semi != std::string_view::npos) {
    line = line.substr(0, semi);
  }
  return absl::StripAsciiWhitespace(line);
}

std::vector<std::string_view> SplitAsmStatements(std::string_view code) {
  std::vector<std::string_view> parts;
  size_t start = 0;
  int paren_depth = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    if (code[i] == '(') {
      ++paren_depth;
    } else if (code[i] == ')' && paren_depth > 0) {
      --paren_depth;
    } else if (code[i] == ':' && paren_depth == 0) {
      auto chunk = absl::StripAsciiWhitespace(code.substr(start, i - start));
      if (!chunk.empty()) {
        parts.push_back(chunk);
      }
      start = i + 1;
    }
  }
  auto tail = absl::StripAsciiWhitespace(code.substr(start));
  if (!tail.empty()) {
    parts.push_back(tail);
  }
  return parts;
}

std::optional<int> ParseMessageSourceLabelId(std::string_view trimmed_line) {
  if (!absl::StartsWith(trimmed_line, "Message_") || trimmed_line.empty() ||
      trimmed_line.back() != ':') {
    return std::nullopt;
  }
  std::string_view hex = trimmed_line.substr(8, trimmed_line.size() - 9);
  if (hex.empty()) {
    return std::nullopt;
  }
  for (char c : hex) {
    if (!std::isxdigit(static_cast<unsigned char>(c))) {
      return std::nullopt;
    }
  }
  return ParseAsmLiteral("$" + std::string(hex));
}

int ScanExpandedSourceMaxMessageCount(const std::filesystem::path& code_dir,
                                      int base_count) {
  int max_count = base_count;
  std::error_code ec;
  const auto options =
      std::filesystem::directory_options::skip_permission_denied;
  std::filesystem::recursive_directory_iterator it(code_dir, options, ec);
  const std::filesystem::recursive_directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    std::error_code status_ec;
    if (it->is_directory(status_ec) && !status_ec) {
      const std::string name = it->path().filename().string();
      if (!name.empty() && name.front() == '.') {
        it.disable_recursion_pending();
      }
      continue;
    }
    if (!it->is_regular_file(status_ec) || status_ec) {
      continue;
    }
    if (absl::AsciiStrToLower(it->path().extension().string()) != ".asm") {
      continue;
    }
    std::ifstream file(it->path());
    if (!file) {
      continue;
    }
    std::string line;
    while (std::getline(file, line)) {
      if (auto id = ParseMessageSourceLabelId(StripAsmComment(line))) {
        max_count = std::max(max_count, *id + 1);
      }
    }
  }
  return max_count;
}

bool OperandTargetsMessageRegister(std::string_view operand) {
  const std::string lower = absl::AsciiStrToLower(operand);
  return absl::StrContains(lower, "$1cf0") ||
         absl::StrContains(lower, "$7e1cf0") ||
         absl::StrContains(lower, "$001cf0");
}

bool TargetCallsShowMessage(std::string_view target) {
  return absl::StrContains(target, "ShowMessage") ||
         absl::StrContains(target, "ShowUnconditionalMessage");
}

struct PendingRegValue {
  int value = 0;
  int line = 0;
  bool wide = false;
};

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
    if (it->is_directory(status_ec) && !status_ec) {
      const std::string name = it->path().filename().string();
      if (!name.empty() && name.front() == '.') {
        it.disable_recursion_pending();
      }
      continue;
    }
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
    const auto filename = it->path().filename().string();
    const auto generic_path = it->path().generic_string();
    auto check_message_id = [&](int message_id, int line_number,
                                const char* site_label) {
      const bool out_of_range =
          message_id < 0 || (message_count >= 0 && message_id >= message_count);
      const bool empty_message = empty.count(message_id) > 0;
      if (!out_of_range && !empty_message) {
        return;
      }
      DiagnosticFinding finding;
      finding.id =
          out_of_range ? "asm_message_out_of_range" : "asm_message_empty";
      finding.severity = DiagnosticSeverity::kError;
      finding.message = absl::StrFormat(
          "%s references message %d (%s) at %s:%d", site_label, message_id,
          out_of_range ? "out of range" : "empty", filename, line_number);
      finding.location = absl::StrFormat("%s:%d", generic_path, line_number);
      finding.finding_key =
          absl::StrFormat("message_doctor.%s.%d.%s.%d", finding.id, message_id,
                          filename, line_number);
      finding.jump_target = JumpTarget{"message", message_id, -1, -1};
      findings.push_back(finding);
    };

    std::string line;
    std::optional<PendingRegValue> pending_a;
    std::optional<PendingRegValue> pending_x;
    std::optional<PendingRegValue> pending_y;
    auto reset_all = [&]() {
      pending_a.reset();
      pending_x.reset();
      pending_y.reset();
    };
    int line_number = 0;
    while (std::getline(file, line)) {
      ++line_number;
      const std::string_view code = StripAsmComment(line);
      if (code.empty()) {
        continue;
      }
      // Standalone label lines reset register tracking.
      if ((code.front() == '.' || code.back() == ':') &&
          code.find_first_of(" \t") == std::string_view::npos) {
        reset_all();
        continue;
      }
      for (std::string_view stmt : SplitAsmStatements(code)) {
        if (stmt.empty()) {
          continue;
        }
        if (stmt.front() == '%') {
          const auto lparen = stmt.find('(');
          const auto rparen = stmt.rfind(')');
          const std::string_view macro_name =
              lparen == std::string_view::npos ? stmt : stmt.substr(0, lparen);
          if (TargetCallsShowMessage(macro_name) &&
              lparen != std::string_view::npos &&
              rparen != std::string_view::npos && rparen > lparen + 1) {
            if (auto literal = ParseAsmLiteral(
                    stmt.substr(lparen + 1, rparen - lparen - 1))) {
              check_message_id(*literal, line_number, "ShowMessage");
            }
          }
          reset_all();
          continue;
        }

        const auto ws = stmt.find_first_of(" \t");
        const std::string_view raw_mnemonic =
            ws == std::string_view::npos ? stmt : stmt.substr(0, ws);
        const std::string_view operand =
            ws == std::string_view::npos
                ? std::string_view{}
                : absl::StripAsciiWhitespace(stmt.substr(ws + 1));

        std::string_view base_mnemonic = raw_mnemonic;
        std::string_view width_suffix;
        if (const auto dot = raw_mnemonic.find('.');
            dot != std::string_view::npos) {
          base_mnemonic = raw_mnemonic.substr(0, dot);
          width_suffix = raw_mnemonic.substr(dot);
        }
        const std::string op = absl::AsciiStrToUpper(base_mnemonic);
        const std::string width = absl::AsciiStrToLower(width_suffix);

        auto load_immediate = [&](std::optional<PendingRegValue>& reg) {
          if (!operand.empty() && operand.front() == '#') {
            if (auto literal = ParseAsmLiteral(operand)) {
              const bool wide = width == ".w" || *literal > 0xFF ||
                                (operand.size() >= 6 && operand[1] == '$');
              reg = PendingRegValue{*literal, line_number, wide};
              return;
            }
          }
          reg.reset();
        };

        if (op == "LDA") {
          load_immediate(pending_a);
        } else if (op == "LDX") {
          load_immediate(pending_x);
        } else if (op == "LDY") {
          load_immediate(pending_y);
        } else if (op == "STA" || op == "STX" || op == "STY" || op == "STZ") {
          if (OperandTargetsMessageRegister(operand)) {
            if (op == "STZ") {
              check_message_id(0, line_number, "STA $1CF0");
            } else {
              auto& reg = op == "STA" ? pending_a
                                      : (op == "STX" ? pending_x : pending_y);
              if (reg.has_value() && line_number - reg->line <= 6) {
                check_message_id(reg->value, line_number, "STA $1CF0");
                reg.reset();
              }
            }
          }
        } else if (op == "JSL" || op == "JSR") {
          if (TargetCallsShowMessage(operand)) {
            if (pending_a.has_value() && line_number - pending_a->line <= 6) {
              int msg_id = pending_a->value;
              if (pending_y.has_value() && line_number - pending_y->line <= 6 &&
                  !pending_a->wide && msg_id >= 0 && msg_id <= 0xFF &&
                  pending_y->value >= 0 && pending_y->value <= 0xFF) {
                msg_id = (pending_y->value << 8) | msg_id;
              }
              check_message_id(msg_id, line_number, "ShowMessage");
            }
          }
          reset_all();
        } else if (op == "PLA" || op == "TXA" || op == "TYA" || op == "ADC" ||
                   op == "SBC" || op == "AND" || op == "ORA" || op == "EOR" ||
                   op == "ASL" || op == "LSR" || op == "ROL" || op == "ROR" ||
                   op == "XBA" ||
                   ((op == "INC" || op == "DEC") &&
                    (operand.empty() ||
                     absl::AsciiStrToUpper(operand) == "A"))) {
          pending_a.reset();
        } else if (op == "PLX" || op == "TAX" || op == "INX" || op == "DEX" ||
                   op == "TSX") {
          pending_x.reset();
        } else if (op == "PLY" || op == "TAY" || op == "INY" || op == "DEY") {
          pending_y.reset();
        } else if (op == "JMP" || op == "JML" || op == "BRA" || op == "BRL" ||
                   op == "BEQ" || op == "BNE" || op == "BCC" || op == "BCS" ||
                   op == "BMI" || op == "BPL" || op == "BVC" || op == "BVS" ||
                   op == "RTS" || op == "RTL" || op == "RTI") {
          reset_all();
        }
      }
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

  int total_message_count = static_cast<int>(messages.size());
  bool expanded_loaded = false;

  if (check_expanded) {
    const int configured_start = editor::GetExpandedTextDataStart();
    const int end = editor::GetExpandedTextDataEnd();
    const int clamped_end = std::min(end, static_cast<int>(rom->size()) - 1);
    const int start = ResolveExpandedTextStart(rom->data(), rom->size(),
                                               configured_start, clamped_end);
    if (rom->size() <= static_cast<size_t>(start) ||
        !RegionLooksExpanded(rom->data(), start, clamped_end)) {
      formatter.AddField("expanded_messages", "skipped");
    } else {
      try {
        uint8_t* mutable_data = const_cast<uint8_t*>(rom->data());
        const auto expanded =
            editor::ReadExpandedTextData(mutable_data, start, clamped_end);
        expanded_loaded = true;
        total_message_count += static_cast<int>(expanded.size());
        formatter.AddField("expanded_messages",
                           static_cast<int>(expanded.size()));
        for (const auto& msg : expanded) {
          const int expanded_id = static_cast<int>(messages.size()) + msg.ID;
          if (msg.Data.empty()) {
            empty_ids.push_back(expanded_id);
            DiagnosticFinding finding;
            finding.id = "expanded_empty_message";
            finding.severity = DiagnosticSeverity::kWarning;
            finding.message =
                absl::StrFormat("Expanded message %d is empty", expanded_id);
            finding.finding_key = absl::StrFormat(
                "message_doctor.expanded_empty_message.%d", expanded_id);
            finding.jump_target = JumpTarget{"message", expanded_id, -1, -1};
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
                  "Expanded message %d exceeds the dialogue box", expanded_id);
              finding.finding_key =
                  absl::StrFormat("message_doctor.%s.%d.L%d", finding.id,
                                  expanded_id, issue.line);
              finding.jump_target = JumpTarget{"message", expanded_id, -1, -1};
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
    const std::filesystem::path asm_path(*asm_dir);
    int asm_message_count = total_message_count;
    if (check_expanded && !expanded_loaded) {
      asm_message_count =
          ScanExpandedSourceMaxMessageCount(asm_path, asm_message_count);
    }
    auto asm_findings =
        ScanAsmMessageReferences(asm_path, asm_message_count, empty_ids);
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
