#include "cli/handlers/game/oracle_alloc_commands.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "core/project.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_tables_descriptor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/room_census.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/resource_labels.h"

namespace yaze::cli::handlers {
namespace {

namespace fs = std::filesystem;

class ScopedLabelManifestRestore {
 public:
  explicit ScopedLabelManifestRestore(zelda3::ResourceLabelProvider& provider)
      : provider_(provider), previous_(provider.hack_manifest()) {}
  ~ScopedLabelManifestRestore() { provider_.SetHackManifest(previous_); }
  ScopedLabelManifestRestore(const ScopedLabelManifestRestore&) = delete;
  ScopedLabelManifestRestore& operator=(const ScopedLabelManifestRestore&) =
      delete;

 private:
  zelda3::ResourceLabelProvider& provider_;
  const core::HackManifest* previous_ = nullptr;
};

uint16_t ReadLe16(std::span<const uint8_t> data, size_t pc) {
  return static_cast<uint16_t>(data[pc]) |
         (static_cast<uint16_t>(data[pc + 1]) << 8);
}

uint32_t ReadLe24(std::span<const uint8_t> data, size_t pc) {
  return static_cast<uint32_t>(data[pc]) |
         (static_cast<uint32_t>(data[pc + 1]) << 8) |
         (static_cast<uint32_t>(data[pc + 2]) << 16);
}

std::string FormatSnes24(uint32_t snes) {
  return absl::StrFormat("$%02X:%04X", (snes >> 16) & 0xFFu, snes & 0xFFFFu);
}

std::string FormatSlotHex(OracleAllocKind kind, int id) {
  if (kind == OracleAllocKind::kRoom || kind == OracleAllocKind::kChest) {
    return absl::StrFormat("0x%03X", id);
  }
  return absl::StrFormat("0x%02X", id);
}

std::string FormatAnySlotHex(const std::string& kind, int id) {
  if (kind == "room" || kind == "chest") {
    return absl::StrFormat("0x%03X", id);
  }
  return absl::StrFormat("0x%02X", id);
}

absl::Status LoadAllocProjectFolder(const fs::path& folder,
                                    core::HackManifest* manifest) {
  for (const fs::path candidate : {folder / "Roms" / "hack_manifest.json",
                                   folder / "hack_manifest.json"}) {
    std::error_code ec;
    if (fs::exists(candidate, ec)) {
      RETURN_IF_ERROR(manifest->LoadFromFile(candidate.string()));
      break;
    }
  }
  return manifest->LoadProjectRegistry(folder.string());
}

absl::Status LoadAllocProjectData(const std::string& project_arg,
                                  core::HackManifest* manifest,
                                  std::string* out_code_folder = nullptr) {
  const fs::path path(project_arg);
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    return absl::NotFoundError(
        absl::StrFormat("--project path does not exist: %s", project_arg));
  }
  const bool is_folder = fs::is_directory(path, ec) &&
                         path.extension() != ".yazeproj" &&
                         !fs::exists(path / "project.yaze", ec);
  if (is_folder) {
    if (out_code_folder != nullptr) {
      *out_code_folder = path.string();
    }
    return LoadAllocProjectFolder(path, manifest);
  }
  project::YazeProject project;
  absl::Status status;
  {
    ScopedLabelManifestRestore restore(zelda3::GetResourceLabels());
    try {
      status = project.Open(project_arg);
    } catch (const std::exception& error) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Cannot load project '%s': %s", project_arg, error.what()));
    }
  }
  if (!status.ok()) {
    return status;
  }
  *manifest = project.hack_manifest;
  if (out_code_folder != nullptr && !project.code_folder.empty()) {
    *out_code_folder = project.GetAbsolutePath(project.code_folder);
  }
  return absl::OkStatus();
}

std::optional<std::string> ReadCodeFolderFromProjectFile(
    const fs::path& project_file) {
  std::error_code ec;
  if (!fs::is_regular_file(project_file, ec)) {
    return std::nullopt;
  }
  std::ifstream in(project_file);
  if (!in.is_open()) {
    return std::nullopt;
  }
  std::string line;
  while (std::getline(in, line)) {
    const std::string_view trimmed = absl::StripAsciiWhitespace(line);
    if (trimmed.empty() || trimmed.front() == '#' || trimmed.front() == ';') {
      continue;
    }
    const size_t eq = trimmed.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    const std::string_view key =
        absl::StripAsciiWhitespace(trimmed.substr(0, eq));
    if (key != "code_folder") {
      continue;
    }
    std::string_view val = absl::StripAsciiWhitespace(trimmed.substr(eq + 1));
    if (val.size() >= 2 && ((val.front() == '"' && val.back() == '"') ||
                            (val.front() == '\'' && val.back() == '\''))) {
      val = val.substr(1, val.size() - 2);
    }
    if (val.empty()) {
      return std::nullopt;
    }
    fs::path resolved{std::string(val)};
    if (resolved.is_relative()) {
      resolved = project_file.parent_path() / resolved;
    }
    return resolved.lexically_normal().string();
  }
  return std::nullopt;
}

bool IsSnesBankColon(std::string_view s, size_t colon_pos) {
  if (colon_pos == 0 || colon_pos + 4 >= s.size()) {
    return false;
  }
  for (size_t i = 1; i <= 4; ++i) {
    if (!absl::ascii_isxdigit(static_cast<unsigned char>(s[colon_pos + i]))) {
      return false;
    }
  }
  if (colon_pos + 5 < s.size() &&
      absl::ascii_isxdigit(static_cast<unsigned char>(s[colon_pos + 5]))) {
    return false;
  }
  size_t hex_before = 0;
  size_t pos = colon_pos;
  while (pos > 0 &&
         absl::ascii_isxdigit(static_cast<unsigned char>(s[pos - 1]))) {
    ++hex_before;
    --pos;
  }
  return hex_before >= 1 && hex_before <= 2 && pos > 0 && s[pos - 1] == '$';
}

std::string_view StripAsmComment(std::string_view line) {
  bool in_quotes = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (c == '"') {
      in_quotes = !in_quotes;
    } else if (c == ';' && !in_quotes) {
      return line.substr(0, i);
    }
  }
  return line;
}

std::vector<std::string_view> SplitAsmStatements(std::string_view code) {
  std::vector<std::string_view> parts;
  bool in_quotes = false;
  size_t start = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    const char c = code[i];
    if (c == '"') {
      in_quotes = !in_quotes;
    } else if (c == ':' && !in_quotes && !IsSnesBankColon(code, i)) {
      parts.push_back(code.substr(start, i - start));
      start = i + 1;
    }
  }
  parts.push_back(code.substr(start));
  return parts;
}

std::vector<std::string_view> SplitCsvRespectingQuotes(std::string_view text) {
  std::vector<std::string_view> items;
  bool in_quotes = false;
  int paren_depth = 0;
  size_t start = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '"') {
      in_quotes = !in_quotes;
    } else if (!in_quotes) {
      if (c == '(') {
        ++paren_depth;
      } else if (c == ')' && paren_depth > 0) {
        --paren_depth;
      } else if (c == ',' && paren_depth == 0) {
        items.push_back(
            absl::StripAsciiWhitespace(text.substr(start, i - start)));
        start = i + 1;
      }
    }
  }
  items.push_back(absl::StripAsciiWhitespace(text.substr(start)));
  return items;
}

class AsmExprParser {
 public:
  explicit AsmExprParser(std::string_view input) : input_(input) {}

  std::optional<int64_t> Parse() {
    auto val = ParseAddSub();
    SkipWs();
    if (!val.has_value() || pos_ != input_.size()) {
      return std::nullopt;
    }
    return val;
  }

 private:
  void SkipWs() {
    while (pos_ < input_.size() &&
           absl::ascii_isspace(static_cast<unsigned char>(input_[pos_]))) {
      ++pos_;
    }
  }

  std::optional<int64_t> ParseAddSub() {
    auto lhs = ParseMulDiv();
    if (!lhs.has_value()) {
      return std::nullopt;
    }
    while (true) {
      SkipWs();
      if (pos_ >= input_.size() ||
          (input_[pos_] != '+' && input_[pos_] != '-')) {
        break;
      }
      const char op = input_[pos_++];
      auto rhs = ParseMulDiv();
      if (!rhs.has_value()) {
        return std::nullopt;
      }
      *lhs = (op == '+') ? (*lhs + *rhs) : (*lhs - *rhs);
    }
    return lhs;
  }

  std::optional<int64_t> ParseMulDiv() {
    auto lhs = ParseUnary();
    if (!lhs.has_value()) {
      return std::nullopt;
    }
    while (true) {
      SkipWs();
      if (pos_ >= input_.size() ||
          (input_[pos_] != '*' && input_[pos_] != '/')) {
        break;
      }
      const char op = input_[pos_++];
      auto rhs = ParseUnary();
      if (!rhs.has_value()) {
        return std::nullopt;
      }
      if (op == '*') {
        *lhs *= *rhs;
      } else {
        if (*rhs == 0) {
          return std::nullopt;
        }
        *lhs /= *rhs;
      }
    }
    return lhs;
  }

  std::optional<int64_t> ParseUnary() {
    SkipWs();
    if (pos_ < input_.size() && (input_[pos_] == '+' || input_[pos_] == '-')) {
      const char op = input_[pos_++];
      auto operand = ParseUnary();
      if (!operand.has_value()) {
        return std::nullopt;
      }
      return op == '-' ? -*operand : *operand;
    }
    return ParsePrimary();
  }

  std::optional<int64_t> ParsePrimary() {
    SkipWs();
    if (pos_ >= input_.size()) {
      return std::nullopt;
    }
    if (input_[pos_] == '(') {
      ++pos_;
      auto val = ParseAddSub();
      SkipWs();
      if (!val.has_value() || pos_ >= input_.size() || input_[pos_] != ')') {
        return std::nullopt;
      }
      ++pos_;
      return val;
    }
    if (input_[pos_] == '$') {
      ++pos_;
      return ParseHex(true);
    }
    if (input_[pos_] == '0' && pos_ + 1 < input_.size() &&
        (input_[pos_ + 1] == 'x' || input_[pos_ + 1] == 'X')) {
      pos_ += 2;
      return ParseHex(false);
    }
    if (input_[pos_] == '%') {
      ++pos_;
      size_t digits = 0;
      int64_t val = 0;
      while (pos_ < input_.size() &&
             (input_[pos_] == '0' || input_[pos_] == '1')) {
        if (digits >= 32) {
          return std::nullopt;
        }
        val = (val << 1) | (input_[pos_] - '0');
        ++pos_;
        ++digits;
      }
      if (digits == 0) {
        return std::nullopt;
      }
      return val;
    }
    if (absl::ascii_isdigit(static_cast<unsigned char>(input_[pos_]))) {
      size_t digits = 0;
      int64_t val = 0;
      while (pos_ < input_.size() &&
             absl::ascii_isdigit(static_cast<unsigned char>(input_[pos_]))) {
        if (digits >= 12) {
          return std::nullopt;
        }
        val = val * 10 + (input_[pos_] - '0');
        ++pos_;
        ++digits;
      }
      return val;
    }
    return std::nullopt;
  }

  std::optional<int64_t> ParseHex(bool allow_bank_colon) {
    size_t digits = 0;
    int64_t val = 0;
    bool saw_colon = false;
    while (pos_ < input_.size()) {
      const char c = input_[pos_];
      if (absl::ascii_isxdigit(static_cast<unsigned char>(c))) {
        if (digits >= 8) {
          return std::nullopt;
        }
        const int nibble =
            absl::ascii_isdigit(static_cast<unsigned char>(c))
                ? (c - '0')
                : (absl::ascii_tolower(static_cast<unsigned char>(c)) - 'a' +
                   10);
        val = (val << 4) | nibble;
        ++pos_;
        ++digits;
      } else if (allow_bank_colon && !saw_colon && c == ':' && digits >= 1 &&
                 digits <= 2 && IsSnesBankColon(input_, pos_)) {
        saw_colon = true;
        ++pos_;
      } else {
        break;
      }
    }
    if (digits == 0) {
      return std::nullopt;
    }
    return val;
  }

  std::string_view input_;
  size_t pos_ = 0;
};

std::optional<int64_t> EvalAsmExpr(std::string_view expr) {
  AsmExprParser parser(expr);
  return parser.Parse();
}

std::string NormalizeCondition(std::string_view cond) {
  std::string out;
  out.reserve(cond.size());
  for (size_t i = 0; i < cond.size(); ++i) {
    const char c = cond[i];
    if (absl::ascii_isspace(static_cast<unsigned char>(c))) {
      continue;
    }
    if (c == ':' && IsSnesBankColon(cond, i)) {
      continue;
    }
    out.push_back(
        static_cast<char>(absl::ascii_tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

bool IsPreOosxGuardCondition(std::string_view cond,
                             const std::set<std::string>& pre_oosx_defines) {
  const std::string norm = NormalizeCondition(cond);
  if (absl::StrContains(norm, "read4($68a000)!=$58534f4f")) {
    return true;
  }
  for (const auto& def : pre_oosx_defines) {
    const std::string needle = "!" + def;
    size_t pos = 0;
    while ((pos = norm.find(needle, pos)) != std::string::npos) {
      const size_t after = pos + needle.size();
      const bool boundary =
          after >= norm.size() ||
          (!absl::ascii_isalnum(static_cast<unsigned char>(norm[after])) &&
           norm[after] != '_');
      if (boundary) {
        const std::string_view tail(norm.data() + after, norm.size() - after);
        if (tail.empty() || absl::StartsWith(tail, "==1") ||
            absl::StartsWith(tail, "!=0") || absl::StartsWith(tail, "&&")) {
          return true;
        }
      }
      pos = after;
    }
  }
  return false;
}

bool ConsumeKeyword(std::string_view stmt, std::string_view kw,
                    std::string_view* rest) {
  if (stmt.size() < kw.size()) {
    return false;
  }
  if (!absl::EqualsIgnoreCase(stmt.substr(0, kw.size()), kw)) {
    return false;
  }
  if (stmt.size() > kw.size() &&
      !absl::ascii_isspace(static_cast<unsigned char>(stmt[kw.size()]))) {
    return false;
  }
  if (rest != nullptr) {
    *rest = absl::StripAsciiWhitespace(stmt.substr(kw.size()));
  }
  return true;
}

struct ExpandedEntranceFieldRange {
  uint32_t snes_start;
  uint32_t snes_end_exclusive;
  uint32_t stride;
  const char* name;
  bool is_room;
};

constexpr ExpandedEntranceFieldRange kExpandedEntranceFieldRanges[] = {
    {0x0F8000, 0x0F8200, 2, "Room", true},
    {0x0F8200, 0x0F8A00, 8, "ScrollEdge", false},
    {0x0F8A00, 0x0F8C00, 2, "XScroll", false},
    {0x0F8C00, 0x0F8E00, 2, "YScroll", false},
    {0x0F8E00, 0x0F9000, 2, "YPos", false},
    {0x0F9000, 0x0F9200, 2, "XPos", false},
    {0x0F9200, 0x0F9400, 2, "CamY", false},
    {0x0F9400, 0x0F9600, 2, "CamX", false},
    {0x0F9600, 0x0F9700, 1, "Blockset", false},
    {0x0F9700, 0x0F9800, 1, "Floor", false},
    {0x0F9800, 0x0F9900, 1, "Dungeon", false},
    {0x0F9900, 0x0F9A00, 1, "Door", false},
    {0x0F9A00, 0x0F9B00, 1, "LadderBG", false},
    {0x0F9B00, 0x0F9C00, 1, "Scrolling", false},
    {0x0F9C00, 0x0F9D00, 1, "ScrollQuad", false},
    {0x0F9D00, 0x0F9F00, 2, "Exit", false},
    {0x0F9F00, 0x0FA000, 1, "Music", false},
    {0x0FA000, 0x0FA100, 1, "Extra", false},
};

const ExpandedEntranceFieldRange* LookupExpandedEntranceField(
    uint32_t snes_addr) {
  for (const auto& range : kExpandedEntranceFieldRanges) {
    if (snes_addr >= range.snes_start && snes_addr < range.snes_end_exclusive) {
      return &range;
    }
  }
  return nullptr;
}

bool ContainsOrgKeywordCaseInsensitive(std::string_view text) {
  size_t pos = 0;
  while (pos + 3 <= text.size()) {
    if ((text[pos] == 'o' || text[pos] == 'O') &&
        (text[pos + 1] == 'r' || text[pos + 1] == 'R') &&
        (text[pos + 2] == 'g' || text[pos + 2] == 'G')) {
      const bool left_ok =
          pos == 0 ||
          (!absl::ascii_isalnum(static_cast<unsigned char>(text[pos - 1])) &&
           text[pos - 1] != '_');
      const bool right_ok =
          pos + 3 == text.size() ||
          absl::ascii_isspace(static_cast<unsigned char>(text[pos + 3]));
      if (left_ok && right_ok) {
        return true;
      }
    }
    ++pos;
  }
  return false;
}

void RecordEvidence(OracleAllocAsmScanResult* result,
                    OracleAsmEntranceEvidence ev,
                    std::set<std::string>* dedup_keys) {
  const std::string key = absl::StrFormat(
      "%d|%s|%d|%s|%s", ev.entrance_id, ev.source_file, ev.line, ev.kind,
      ev.room_id.has_value() ? absl::StrFormat("%04X", *ev.room_id) : "-");
  if (!dedup_keys->insert(key).second) {
    return;
  }
  result->entrances[ev.entrance_id].push_back(ev);
  result->evidence.push_back(std::move(ev));
}

void ParseOracleAsmFile(const std::string& text, const std::string& rel_path,
                        OracleAllocAsmScanResult* result,
                        std::set<std::string>* dedup_keys) {
  struct IfFrame {
    bool pre_oosx_only = false;
    bool parent_pre_oosx = false;
  };
  std::optional<uint32_t> current_pc;
  std::vector<std::optional<uint32_t>> pc_stack;
  std::vector<IfFrame> if_stack;
  std::set<std::string> pre_oosx_defines;
  int macro_depth = 0;
  const bool entrance_file =
      absl::EndsWithIgnoreCase(rel_path, "entrances.asm");
  const auto in_table = [&]() {
    return current_pc && (LookupExpandedEntranceField(*current_pc) ||
                          (*current_pc >= 0x5E8000 && *current_pc < 0x5E8300));
  };

  std::istringstream stream(text);
  std::string raw_line;
  int line_no = 0;
  while (std::getline(stream, raw_line)) {
    ++line_no;
    const std::string_view code = StripAsmComment(raw_line);
    if (absl::StripAsciiWhitespace(code).empty()) {
      continue;
    }
    const auto stmts = SplitAsmStatements(code);
    const auto uncertain = [&]() {
      result->warnings.push_back(absl::StrFormat(
          "%s:%d: unresolved entrance directive: %s", rel_path, line_no, code));
      current_pc.reset();
    };
    for (std::string_view raw_stmt : stmts) {
      std::string_view stmt = absl::StripAsciiWhitespace(raw_stmt);
      if (stmt.empty()) {
        continue;
      }
      std::string_view rest;
      if (ConsumeKeyword(stmt, "macro", &rest)) {
        ++macro_depth;
        continue;
      }
      if (ConsumeKeyword(stmt, "endmacro", &rest)) {
        if (macro_depth > 0) {
          --macro_depth;
        }
        continue;
      }
      if (macro_depth > 0) {
        continue;
      }

      if (ConsumeKeyword(stmt, "if", &rest)) {
        const bool parent_pre =
            !if_stack.empty() && if_stack.back().pre_oosx_only;
        const bool pre =
            parent_pre || IsPreOosxGuardCondition(rest, pre_oosx_defines);
        if_stack.push_back({pre, parent_pre});
        continue;
      }
      if (ConsumeKeyword(stmt, "elseif", &rest)) {
        if (!if_stack.empty()) {
          const bool parent_pre = if_stack.back().parent_pre_oosx;
          if_stack.back().pre_oosx_only =
              parent_pre || IsPreOosxGuardCondition(rest, pre_oosx_defines);
        }
        continue;
      }
      if (ConsumeKeyword(stmt, "else", &rest)) {
        if (!if_stack.empty()) {
          if_stack.back().pre_oosx_only = if_stack.back().parent_pre_oosx;
        }
        continue;
      }
      if (ConsumeKeyword(stmt, "endif", &rest)) {
        if (!if_stack.empty()) {
          if_stack.pop_back();
        }
        continue;
      }

      const bool pre_oosx_only =
          !if_stack.empty() && if_stack.back().pre_oosx_only;
      const bool conditional = !if_stack.empty();

      // Track `!Define = 1` / `#= 1` set exclusively under a pre-OOSX guard.
      if (stmt.front() == '!') {
        size_t name_end = 1;
        while (
            name_end < stmt.size() &&
            (absl::ascii_isalnum(static_cast<unsigned char>(stmt[name_end])) ||
             stmt[name_end] == '_')) {
          ++name_end;
        }
        if (name_end > 1) {
          const std::string_view assign =
              absl::StripAsciiWhitespace(stmt.substr(name_end));
          std::string_view rhs;
          if (absl::StartsWith(assign, "#=")) {
            rhs = absl::StripAsciiWhitespace(assign.substr(2));
          } else if (absl::StartsWith(assign, "=")) {
            rhs = absl::StripAsciiWhitespace(assign.substr(1));
          }
          if (!rhs.empty()) {
            const std::string def_name =
                absl::AsciiStrToLower(stmt.substr(1, name_end - 1));
            const auto val = EvalAsmExpr(rhs);
            if (val.has_value() && *val != 0 && pre_oosx_only) {
              pre_oosx_defines.insert(def_name);
            } else if (val.has_value() && *val == 0 && !conditional) {
              pre_oosx_defines.erase(def_name);
            }
          }
        }
        continue;
      }

      if (ConsumeKeyword(stmt, "pushpc", &rest)) {
        pc_stack.push_back(current_pc);
        continue;
      }
      if (ConsumeKeyword(stmt, "pullpc", &rest)) {
        if (!pc_stack.empty()) {
          current_pc = pc_stack.back();
          pc_stack.pop_back();
        } else {
          current_pc.reset();
        }
        continue;
      }
      if (ConsumeKeyword(stmt, "org", &rest)) {
        const auto addr = EvalAsmExpr(rest);
        if (addr.has_value() && *addr >= 0 && *addr <= 0xFFFFFF) {
          current_pc = static_cast<uint32_t>(*addr) & 0x7FFFFF;
        } else {
          // Sprite handlers routinely use symbolic orgs in unrelated banks.
          // Never ignore an unresolved origin in the entrance source or one
          // that explicitly targets either entrance bank.
          const std::string expr = NormalizeCondition(rest);
          if (entrance_file || in_table() ||
              absl::StrContains(expr, "entrance") ||
              absl::StrContains(expr, "$0f") ||
              absl::StrContains(expr, "$8f") ||
              absl::StrContains(expr, "$5e") ||
              absl::StrContains(expr, "$de")) {
            uncertain();
          }
          current_pc.reset();
        }
        continue;
      }
      if (ConsumeKeyword(stmt, "assert", &rest) ||
          ConsumeKeyword(stmt, "fillbyte", &rest)) {
        continue;
      }
      const bool fill = ConsumeKeyword(stmt, "fill", &rest);
      if (fill || ConsumeKeyword(stmt, "skip", &rest)) {
        if (current_pc.has_value()) {
          const auto items = SplitCsvRespectingQuotes(rest);
          const auto count =
              items.empty() ? std::nullopt : EvalAsmExpr(items.front());
          if (!count || *count < 0 || *count > 0x100000) {
            if (in_table()) {
              uncertain();
            }
            current_pc.reset();
            continue;
          }
          const uint32_t end = *current_pc + static_cast<uint32_t>(*count);
          if (fill &&
              ((*current_pc < 0x0FA100 && end > 0x0F8000) ||
               (!pre_oosx_only && *current_pc < 0x5E8300 && end > 0x5E8200))) {
            uncertain();
            continue;
          }
          current_pc = end;
        }
        continue;
      }

      int elem_width = 0;
      if (ConsumeKeyword(stmt, "db", &rest)) {
        elem_width = 1;
      } else if (ConsumeKeyword(stmt, "dw", &rest)) {
        elem_width = 2;
      } else if (ConsumeKeyword(stmt, "dl", &rest)) {
        elem_width = 3;
      }
      if (elem_width == 0 || !current_pc.has_value()) {
        // SplitAsmStatements removes the colon following an Asar label.
        const bool label =
            stmt.data() + stmt.size() < code.data() + code.size() &&
            stmt.data()[stmt.size()] == ':' &&
            stmt.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
                "_") == std::string_view::npos;
        if (in_table() && !label) {
          uncertain();
        }
        continue;
      }

      for (std::string_view item : SplitCsvRespectingQuotes(rest)) {
        if (item.empty()) {
          continue;
        }
        if (elem_width == 1 && item.size() >= 2 && item.front() == '"' &&
            item.back() == '"') {
          if (in_table()) {
            uncertain();
            break;
          }
          *current_pc += static_cast<uint32_t>(item.size() - 2);
          continue;
        }
        const uint32_t addr = *current_pc;
        const auto val = EvalAsmExpr(item);
        const auto* range = LookupExpandedEntranceField(addr);
        if (in_table() &&
            (!val ||
             (range &&
              ((addr - range->snes_start) % range->stride + elem_width >
               range->stride)) ||
             (addr >= 0x5E8200 && elem_width != 1))) {
          uncertain();
          break;
        }
        if (val.has_value()) {
          if (elem_width == 1) {
            const uint8_t byte_val = static_cast<uint8_t>(*val & 0xFF);
            if (addr >= 0x5E8200 && addr < 0x5E8300 && byte_val != 0xFF) {
              OracleAsmEntranceEvidence ev;
              ev.entrance_id = byte_val;
              ev.source_file = rel_path;
              ev.line = line_no;
              ev.kind = "ow-entrance-id";
              ev.detail = absl::StrFormat("%s -> Ent $%02X", FormatSnes24(addr),
                                          byte_val);
              ev.pre_oosx_only = pre_oosx_only;
              ev.conditional = conditional;
              RecordEvidence(result, std::move(ev), dedup_keys);
            } else if (const auto* field = LookupExpandedEntranceField(addr);
                       field != nullptr) {
              const int id =
                  static_cast<int>((addr - field->snes_start) / field->stride);
              if (!field->is_room || byte_val != 0) {
                OracleAsmEntranceEvidence ev;
                ev.entrance_id = id;
                ev.source_file = rel_path;
                ev.line = line_no;
                ev.kind = "table-write";
                ev.detail = absl::StrFormat("%s (%s) = $%02X", field->name,
                                            FormatSnes24(addr), byte_val);
                ev.pre_oosx_only = pre_oosx_only;
                ev.conditional = conditional;
                RecordEvidence(result, std::move(ev), dedup_keys);
              }
            }
          } else if (elem_width == 2) {
            const uint16_t word_val = static_cast<uint16_t>(*val & 0xFFFF);
            if (const auto* field = LookupExpandedEntranceField(addr);
                field != nullptr) {
              const uint32_t offset = addr - field->snes_start;
              const int id = static_cast<int>(offset / field->stride);
              if (field->is_room) {
                if ((offset % 2) == 0 && word_val != 0x0000 &&
                    word_val != 0xFFFF) {
                  OracleAsmEntranceEvidence ev;
                  ev.entrance_id = id;
                  ev.source_file = rel_path;
                  ev.line = line_no;
                  ev.kind = "table-write";
                  ev.detail = absl::StrFormat("%s (%s) = $%04X", field->name,
                                              FormatSnes24(addr), word_val);
                  ev.room_id = word_val;
                  ev.pre_oosx_only = pre_oosx_only;
                  ev.conditional = conditional;
                  RecordEvidence(result, std::move(ev), dedup_keys);
                }
              } else {
                OracleAsmEntranceEvidence ev;
                ev.entrance_id = id;
                ev.source_file = rel_path;
                ev.line = line_no;
                ev.kind = "table-write";
                ev.detail = absl::StrFormat("%s (%s) = $%04X", field->name,
                                            FormatSnes24(addr), word_val);
                ev.pre_oosx_only = pre_oosx_only;
                ev.conditional = conditional;
                RecordEvidence(result, std::move(ev), dedup_keys);
              }
            }
          } else {
            if (const auto* field = LookupExpandedEntranceField(addr);
                field != nullptr) {
              const int id =
                  static_cast<int>((addr - field->snes_start) / field->stride);
              OracleAsmEntranceEvidence ev;
              ev.entrance_id = id;
              ev.source_file = rel_path;
              ev.line = line_no;
              ev.kind = "table-write";
              ev.detail = absl::StrFormat(
                  "%s (%s) = $%06X", field->name, FormatSnes24(addr),
                  static_cast<uint32_t>(*val & 0xFFFFFF));
              ev.pre_oosx_only = pre_oosx_only;
              ev.conditional = conditional;
              RecordEvidence(result, std::move(ev), dedup_keys);
            }
          }
        }
        *current_pc += static_cast<uint32_t>(elem_width);
      }
    }
  }
}

absl::StatusOr<OracleAllocAsmScanResult> ResolveAndScanAsmEntrances(
    const Rom& rom, const std::optional<std::string>& explicit_asm_root,
    const std::optional<std::string>& project_code_folder,
    const project::YazeProject* project_context) {
  if (explicit_asm_root.has_value()) {
    if (explicit_asm_root->empty()) {
      return absl::InvalidArgumentError("--asm-root must not be empty");
    }
    return ScanOracleAsmEntrances(*explicit_asm_root, "explicit");
  }

  auto try_project_dir =
      [](const std::string& dir) -> absl::StatusOr<OracleAllocAsmScanResult> {
    std::error_code ec;
    if (fs::is_directory(dir, ec) && !ec) {
      return ScanOracleAsmEntrances(dir, "project");
    }
    OracleAllocAsmScanResult result;
    result.warnings.push_back(
        absl::StrFormat("Project code_folder is not a directory: %s", dir));
    return result;
  };

  if (project_code_folder.has_value() && !project_code_folder->empty()) {
    return try_project_dir(*project_code_folder);
  }
  if (project_context != nullptr && !project_context->code_folder.empty()) {
    return try_project_dir(
        project_context->GetAbsolutePath(project_context->code_folder));
  }

  if (!rom.filename().empty()) {
    const fs::path rom_dir = fs::path(rom.filename()).parent_path();
    if (!rom_dir.empty()) {
      if (const auto code_dir =
              ReadCodeFolderFromProjectFile(rom_dir / "project.yaze");
          code_dir.has_value()) {
        std::error_code ec;
        if (fs::is_directory(*code_dir, ec) && !ec) {
          return ScanOracleAsmEntrances(*code_dir, "rom-ancestor");
        }
        return try_project_dir(*code_dir);
      }
      fs::path cursor = rom_dir;
      for (int depth = 0; depth < 3 && !cursor.empty(); ++depth) {
        std::error_code ec;
        if (fs::is_regular_file(cursor / "Overworld" / "entrances.asm", ec) &&
            !ec) {
          return ScanOracleAsmEntrances(cursor.string(), "rom-ancestor");
        }
        if (!cursor.has_parent_path() || cursor.parent_path() == cursor) {
          break;
        }
        cursor = cursor.parent_path();
      }
    }
  }

  return OracleAllocAsmScanResult{};
}

absl::StatusOr<OracleAllocNextResult> AllocateNextFromReport(
    const OracleAllocStatusReport& report, OracleAllocKind kind, int count,
    bool include_reclaimable) {
  const OracleAllocDomainStatus* domain = nullptr;
  switch (kind) {
    case OracleAllocKind::kRoom:
      domain = &report.room;
      break;
    case OracleAllocKind::kDungeonEntrance:
      domain = &report.dungeon_entrance;
      break;
    case OracleAllocKind::kOwEntrance:
      domain = &report.ow_entrance;
      break;
    case OracleAllocKind::kExit:
      domain = &report.exit;
      break;
    case OracleAllocKind::kHole:
      domain = &report.hole;
      break;
    case OracleAllocKind::kChest:
      domain = &report.chest;
      break;
  }

  if (domain->blocked) {
    return absl::FailedPreconditionError(domain->blocked_reason);
  }

  OracleAllocNextResult result;
  result.kind = kind;
  result.kind_name = domain->kind;
  result.source = domain->source;
  result.capacity = domain->capacity;
  result.used = domain->used;
  result.free = domain->free;
  result.requested = count;

  for (int id : domain->free_ids) {
    if (static_cast<int>(result.allocated.size()) >= count) {
      break;
    }
    result.allocated.push_back({id, FormatSlotHex(kind, id),
                                OracleAllocSlotRegion(kind, id, report),
                                false});
  }
  if (kind == OracleAllocKind::kRoom && include_reclaimable) {
    for (int id : domain->reclaimable_ids) {
      if (static_cast<int>(result.allocated.size()) >= count) {
        break;
      }
      result.allocated.push_back({id, FormatSlotHex(kind, id),
                                  OracleAllocSlotRegion(kind, id, report),
                                  true});
    }
  }

  if (static_cast<int>(result.allocated.size()) < count) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Insufficient free slots for kind '%s': requested %d, available %d "
        "(used %d / capacity %d)",
        domain->kind, count, static_cast<int>(result.allocated.size()),
        domain->used, domain->capacity));
  }

  return result;
}

const char* EntranceLayoutKindName(zelda3::EntranceLayoutKind kind) {
  switch (kind) {
    case zelda3::EntranceLayoutKind::kLegacy:
      return "legacy";
    case zelda3::EntranceLayoutKind::kZscreamExpanded:
      return "zscream-expanded";
  }
  return "unknown";
}

nlohmann::ordered_json DomainToJson(const OracleAllocDomainStatus& domain) {
  nlohmann::ordered_json j;
  j["kind"] = domain.kind;
  j["source"] = domain.source;
  j["capacity"] = domain.capacity;
  j["used"] = domain.used;
  j["free"] = domain.free;
  if (domain.kind == "room") {
    j["reclaimable"] = domain.reclaimable;
  }
  j["blocked"] = domain.blocked;
  if (domain.blocked && !domain.blocked_reason.empty()) {
    j["blocked_reason"] = domain.blocked_reason;
  }
  if (!domain.reserved_ids.empty()) {
    j["reserved_ids"] = domain.reserved_ids;
    j["reserved_reason"] = domain.reserved_reason;
  }
  if (!domain.asm_assigned.empty()) {
    nlohmann::ordered_json assigned_json = nlohmann::ordered_json::array();
    for (const auto& entry : domain.asm_assigned) {
      nlohmann::ordered_json item;
      item["id"] = entry.id;
      item["hex"] = entry.hex;
      item["active"] = entry.active;
      item["rom_state"] = entry.rom_state;
      if (entry.room_id.has_value()) {
        item["room_id"] = *entry.room_id;
        item["room_id_hex"] = absl::StrFormat("0x%03X", *entry.room_id);
      }
      item["pre_oosx_only"] = entry.pre_oosx_only;
      item["conditional"] = entry.conditional;
      item["sources"] = entry.sources;
      if (!entry.detail.empty()) {
        item["detail"] = entry.detail;
      }
      assigned_json.push_back(std::move(item));
    }
    j["asm_assigned"] = std::move(assigned_json);
  }
  if (!domain.conflicts.empty()) {
    nlohmann::ordered_json conflicts_json = nlohmann::ordered_json::array();
    for (const auto& conflict : domain.conflicts) {
      nlohmann::ordered_json item;
      item["id"] = conflict.id;
      item["hex"] = conflict.hex;
      item["kind"] = conflict.kind;
      item["detail"] = conflict.detail;
      item["source"] = conflict.source;
      conflicts_json.push_back(std::move(item));
    }
    j["conflicts"] = std::move(conflicts_json);
  }
  if (domain.first_free().has_value()) {
    j["next_id"] = *domain.first_free();
    j["next_id_hex"] = FormatAnySlotHex(domain.kind, *domain.first_free());
  } else {
    j["next_id"] = nullptr;
    j["next_id_hex"] = nullptr;
  }
  return j;
}

std::string FormatAllocStatusText(const OracleAllocStatusReport& report) {
  std::ostringstream os;
  os << absl::StrFormat("OOSR: %s (rooms=%d, dungeon-entrances=%d, %s)\n",
                        report.oosr_present
                            ? absl::StrFormat("v%u", report.oosr_version)
                            : "absent",
                        report.room_count, report.regular_entrance_count,
                        report.entrance_layout_kind);
  os << absl::StrFormat(
      "OOSX: %s (flags=0x%04X, chests=%s / PC 0x%06X)\n",
      report.oosx_present ? absl::StrFormat("v%u", report.oosx_version)
                          : "absent",
      report.oosx_flags, absl::StrFormat("$%06X", report.chests_snes),
      report.chests_pc);
  if (report.asm_scan.scanned) {
    os << absl::StrFormat("ASM: %s (%s, files=%d)\n", report.asm_scan.asm_root,
                          report.asm_scan.discovery,
                          report.asm_scan.files_scanned);
  }
  os << "\n";
  os << "Kind               Cap   Used   Free  Next     Source\n";
  os << "------------------------------------------------------------------\n";
  for (const auto* d :
       {&report.room, &report.dungeon_entrance, &report.ow_entrance,
        &report.exit, &report.hole, &report.chest, &report.dungeon_id}) {
    const std::string next_str =
        d->first_free().has_value()
            ? FormatAnySlotHex(d->kind, *d->first_free())
            : (d->blocked ? "BLOCKED" : "FULL");
    os << absl::StrFormat("%-16s %5d  %5d  %5d  %-8s %s\n", d->kind,
                          d->capacity, d->used, d->free, next_str, d->source);
    if (d->blocked) {
      os << "  " << d->blocked_reason << "\n";
    }
  }
  if (!report.dungeon_entrance.reserved_ids.empty()) {
    std::vector<std::string> hex_ids;
    hex_ids.reserve(report.dungeon_entrance.reserved_ids.size());
    for (int id : report.dungeon_entrance.reserved_ids) {
      hex_ids.push_back(FormatAnySlotHex("dungeon-entrance", id));
    }
    os << absl::StrFormat("\nReserved dungeon-entrance: %s (%s)\n",
                          absl::StrJoin(hex_ids, ", "),
                          report.dungeon_entrance.reserved_reason);
  }
  for (const auto& conflict : report.dungeon_entrance.conflicts) {
    os << absl::StrFormat("CONFLICT dungeon-entrance %s [%s]: %s\n",
                          conflict.hex, conflict.kind, conflict.detail);
  }
  for (const auto& warning : report.asm_scan.warnings) {
    os << absl::StrFormat("ASM warning: %s\n", warning);
  }
  return os.str();
}

}  // namespace

absl::StatusOr<OracleAllocKind> ParseOracleAllocKind(const std::string& raw) {
  const std::string key = absl::AsciiStrToLower(raw);
  if (key == "room" || key == "rooms") {
    return OracleAllocKind::kRoom;
  }
  if (key == "dungeon-entrance" || key == "dungeon_entrance" ||
      key == "dungeon-entrances") {
    return OracleAllocKind::kDungeonEntrance;
  }
  if (key == "ow-entrance" || key == "ow_entrance" || key == "ow-entrances") {
    return OracleAllocKind::kOwEntrance;
  }
  if (key == "exit" || key == "exits") {
    return OracleAllocKind::kExit;
  }
  if (key == "hole" || key == "holes") {
    return OracleAllocKind::kHole;
  }
  if (key == "chest" || key == "chests") {
    return OracleAllocKind::kChest;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("Unknown --kind '%s' (expected: "
                      "room|dungeon-entrance|ow-entrance|exit|hole|chest)",
                      raw));
}

std::string OracleAllocKindName(OracleAllocKind kind) {
  switch (kind) {
    case OracleAllocKind::kRoom:
      return "room";
    case OracleAllocKind::kDungeonEntrance:
      return "dungeon-entrance";
    case OracleAllocKind::kOwEntrance:
      return "ow-entrance";
    case OracleAllocKind::kExit:
      return "exit";
    case OracleAllocKind::kHole:
      return "hole";
    case OracleAllocKind::kChest:
      return "chest";
  }
  return "unknown";
}

std::string OracleAllocSlotRegion(OracleAllocKind kind, int slot_id,
                                  const OracleAllocStatusReport& report) {
  switch (kind) {
    case OracleAllocKind::kRoom:
      return slot_id >= zelda3::kLegacyDungeonRoomCount ? "oosr-tail" : "base";
    case OracleAllocKind::kDungeonEntrance:
      return slot_id >= zelda3::kNumRegularDungeonEntrances
                 ? (report.oosr_present ? "oosr-extended" : "extended")
                 : "base";
    case OracleAllocKind::kOwEntrance:
      return slot_id >= rom::kExpandedOwEntranceBaseCount
                 ? (report.oosx_present ? "oosx-ext" : "extended")
                 : "base";
    case OracleAllocKind::kExit:
      return slot_id >= zelda3::kNumOverworldExits
                 ? (report.oosx_present ? "oosx-exits" : "extended")
                 : "base";
    case OracleAllocKind::kHole:
      return slot_id >= zelda3::kNumOverworldHoles
                 ? (report.oosx_present ? "oosx-holes" : "extended")
                 : "base";
    case OracleAllocKind::kChest:
      return slot_id >= zelda3::kChestTableCapacityRecords
                 ? (report.oosx_present ? "oosx-chests" : "extended")
                 : "base";
  }
  return "base";
}

absl::StatusOr<OracleAllocAsmScanResult> ScanOracleAsmEntrances(
    const std::string& asm_root, const std::string& discovery) {
  if (asm_root.empty()) {
    return absl::InvalidArgumentError("--asm-root must not be empty");
  }
  std::error_code ec;
  if (!fs::is_directory(asm_root, ec) || ec) {
    return absl::NotFoundError(
        absl::StrFormat("--asm-root is not a directory: %s", asm_root));
  }

  OracleAllocAsmScanResult result;
  result.scanned = true;
  result.asm_root = asm_root;
  result.discovery = discovery;

  std::vector<fs::path> asm_files;
  fs::recursive_directory_iterator it(asm_root, ec);
  for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    const std::string name = it->path().filename().string();
    std::error_code type_ec;
    if (!name.empty() && name[0] == '.') {
      if (it->is_directory(type_ec)) {
        it.disable_recursion_pending();
      }
      continue;
    }
    if (it->is_directory(type_ec)) {
      if (it->is_symlink(type_ec)) {
        result.warnings.push_back("Unscanned directory symlink: " +
                                  it->path().string());
      }
      continue;
    }
    if (type_ec) {
      result.warnings.push_back("Cannot inspect: " + it->path().string());
      continue;
    }
    const std::string ext =
        absl::AsciiStrToLower(it->path().extension().string());
    if (ext != ".asm") {
      continue;
    }
    asm_files.push_back(it->path());
  }
  if (ec) {
    result.warnings.push_back(
        absl::StrFormat("Walking --asm-root '%s': %s", asm_root, ec.message()));
  }

  std::sort(asm_files.begin(), asm_files.end());
  const fs::path root_path(asm_root);
  std::set<std::string> dedup_keys;
  for (const fs::path& file : asm_files) {
    std::error_code rel_ec;
    fs::path rel = fs::relative(file, root_path, rel_ec);
    const std::string rel_str = (rel_ec || rel.empty())
                                    ? file.filename().string()
                                    : rel.generic_string();
    std::ifstream in(file);
    if (!in.is_open()) {
      result.warnings.push_back(
          absl::StrFormat("Unreadable ASM file: %s", rel_str));
      continue;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
      result.warnings.push_back(
          absl::StrFormat("Unreadable ASM file: %s", rel_str));
      continue;
    }
    ++result.files_scanned;
    const std::string content = buffer.str();
    if (!ContainsOrgKeywordCaseInsensitive(content)) {
      continue;
    }
    const auto before = result.evidence.size();
    ParseOracleAsmFile(content, rel_str, &result, &dedup_keys);
    if (rel_str == "Overworld/entrances.asm" &&
        result.evidence.size() > before) {
      result.entrance_source_read = true;
    }
  }
  return result;
}

absl::StatusOr<OracleAllocStatusReport> InspectOracleAllocStatusImpl(
    Rom* rom, const core::HackManifest* manifest, bool include_room_census,
    const std::optional<std::string>& explicit_asm_root = std::nullopt,
    const std::optional<std::string>& project_code_folder = std::nullopt,
    const project::YazeProject* project_context = nullptr) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  const auto& rom_data = rom->vector();

  ASSIGN_OR_RETURN(const auto room_layout,
                   zelda3::ResolveDungeonRoomLayout(rom_data));
  ASSIGN_OR_RETURN(const auto entrance_layout,
                   zelda3::ResolveEntranceLayout(
                       rom_data, zelda3::EntranceLayoutAccess::kInspect));
  ASSIGN_OR_RETURN(const auto oosx, rom::InspectExpandedTables(rom_data));
  const auto ow_layout = zelda3::InspectOverworldLayout(
      *rom, zelda3::OverworldLayoutOptions::Defaults());
  if (ow_layout.expanded_tables_invalid) {
    return absl::FailedPreconditionError(ow_layout.expanded_tables_error);
  }

  OracleAllocStatusReport report;
  report.oosr_present = room_layout.is_expanded();
  report.oosr_version = room_layout.is_expanded() ? 1 : 0;
  report.room_count = room_layout.room_count;
  report.regular_entrance_count =
      zelda3::ActiveRegularEntranceCount(entrance_layout);
  report.entrance_layout_kind = EntranceLayoutKindName(entrance_layout.kind);
  report.holes_merged_with_entrances = ow_layout.holes_merged_with_entrances;
  ASSIGN_OR_RETURN(report.asm_scan, ResolveAndScanAsmEntrances(
                                        *rom, explicit_asm_root,
                                        project_code_folder, project_context));

  if (oosx.has_value()) {
    report.oosx_present = true;
    report.oosx_version = oosx->version;
    report.oosx_flags = oosx->flags;
    if (oosx->has_exits_256()) {
      report.oosx_flags_active.push_back("exits_256");
    }
    if (oosx->has_ow_entrances_256()) {
      report.oosx_flags_active.push_back("ow_entrances_256");
    }
    if (oosx->has_holes_64()) {
      report.oosx_flags_active.push_back("holes_64");
    }
    if (oosx->has_chests_512()) {
      report.oosx_flags_active.push_back("chests_512");
    }
    if (oosx->has_dungeon_ids_16()) {
      report.oosx_flags_active.push_back("dungeon_ids_16");
    }
  }

  // 1. Rooms (OOSR + ComputeRoomCensus, skipped on fast non-room queries)
  if (include_room_census) {
    zelda3::RoomCensusOptions census_opts;
    if (manifest != nullptr && manifest->loaded()) {
      if (!manifest->project_registry().dungeons.empty()) {
        census_opts.project = &manifest->project_registry();
      }
      census_opts.manifest = manifest;
    }
    ASSIGN_OR_RETURN(const auto census,
                     zelda3::ComputeRoomCensus(rom, census_opts));
    auto& d = report.room;
    d.kind = "room";
    d.source = report.oosr_present ? "OOSR $0F:FE80" : "legacy";
    d.capacity = static_cast<int>(census.rooms.size());
    d.used = census.in_use_count;
    d.reclaimable = census.reclaimable_count;
    // Prefer expanded OOSR tail slots (0x128..max-1) first, then unused base
    // slots (0x000..0x127).
    const int tail_start =
        std::min(zelda3::kLegacyDungeonRoomCount, d.capacity);
    for (int id = tail_start; id < d.capacity; ++id) {
      if (census.rooms[id].status == zelda3::RoomCensusStatus::kFree) {
        d.free_ids.push_back(id);
      } else if (census.rooms[id].status ==
                 zelda3::RoomCensusStatus::kReclaimable) {
        d.reclaimable_ids.push_back(id);
      }
    }
    for (int id = 0; id < tail_start; ++id) {
      if (census.rooms[id].status == zelda3::RoomCensusStatus::kFree) {
        d.free_ids.push_back(id);
      } else if (census.rooms[id].status ==
                 zelda3::RoomCensusStatus::kReclaimable) {
        d.reclaimable_ids.push_back(id);
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  } else {
    report.room.kind = "room";
    report.room.source = report.oosr_present ? "OOSR $0F:FE80" : "legacy";
    report.room.capacity = report.room_count;
  }

  // 2. Overworld entrances, exits, holes + live entrance ID references
  std::set<int> referenced_dungeon_entrances;
  {
    ASSIGN_OR_RETURN(const auto ow_entrances, zelda3::LoadEntrances(rom));
    auto& d = report.ow_entrance;
    d.kind = "ow-entrance";
    if (ow_layout.split_ow_entrances.has_value()) {
      const auto& split = *ow_layout.split_ow_entrances;
      d.source = absl::StrFormat(
          "%s (%s + %s)", split.is_oosx() ? "OOSX split" : "pre-OOSX overflow",
          FormatSnes24(split.base_snes), FormatSnes24(split.ext_snes));
    } else if (ow_layout.has_expanded_entrances) {
      d.source = "zscream-expanded ($1B:B35F)";
    } else {
      d.source = "legacy ($1B:B96F)";
    }
    d.capacity = static_cast<int>(ow_entrances.size());
    // Pre-OOSX overflow slots 6/7/8 belong to the Oracle build while they
    // are still $FFFF: slot 6 is the Loomi Ent $89 margin, and the
    // "Conditional slot #7/#8 init" in Overworld/entrances.asm writes Ent
    // $8A / $8B there. A sealed OOSX header stops that init.
    std::set<int> reserved_rows;
    if (ow_layout.split_ow_entrances.has_value() &&
        ow_layout.split_ow_entrances->is_pre_oosx()) {
      const int base = ow_layout.split_ow_entrances->base_count;
      reserved_rows = {base + 6, base + 7, base + 8};
      d.reserved_reason =
          "pre-OOSX overflow slots 6-8: Loomi Ent $89 margin and the "
          "Overworld/entrances.asm conditional Ent $8A/$8B init";
    }
    for (size_t i = 0; i < ow_entrances.size(); ++i) {
      if (ow_entrances[i].deleted &&
          reserved_rows.count(static_cast<int>(i)) != 0) {
        d.reserved_ids.push_back(static_cast<int>(i));
      } else if (ow_entrances[i].deleted) {
        d.free_ids.push_back(static_cast<int>(i));
      } else {
        ++d.used;
        referenced_dungeon_entrances.insert(ow_entrances[i].entrance_id_);
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  }

  {
    auto& d = report.hole;
    d.kind = "hole";
    if (report.holes_merged_with_entrances &&
        !(oosx.has_value() && oosx->has_holes_64())) {
      d.source = "merged-in-ow-entrance";
      d.capacity = 0;
      d.used = 0;
      d.free = 0;
      d.blocked = true;
      d.blocked_reason =
          "Overworld holes are merged with ow-entrance (bit 0x8000) on this "
          "ZScream layout; allocate via --kind=ow-entrance";
    } else {
      ASSIGN_OR_RETURN(const auto holes, zelda3::LoadHoles(rom));
      d.source =
          (oosx.has_value() && oosx->has_holes_64())
              ? absl::StrFormat("OOSX %s", FormatSnes24(oosx->holes_base_snes))
              : "legacy ($1B:B800)";
      d.capacity = static_cast<int>(holes.size());
      for (size_t i = 0; i < holes.size(); ++i) {
        if (holes[i].deleted) {
          d.free_ids.push_back(static_cast<int>(i));
        } else {
          ++d.used;
          referenced_dungeon_entrances.insert(holes[i].entrance_id_);
        }
      }
      d.free = static_cast<int>(d.free_ids.size());
    }
  }

  {
    ASSIGN_OR_RETURN(const auto exits, zelda3::LoadExits(rom));
    auto& d = report.exit;
    d.kind = "exit";
    d.source =
        (oosx.has_value() && oosx->has_exits_256())
            ? absl::StrFormat("OOSX %s", FormatSnes24(oosx->exits_base_snes))
            : "legacy ($02:DD8A)";
    d.capacity = static_cast<int>(exits.size());
    for (size_t i = 0; i < exits.size(); ++i) {
      if (exits[i].deleted_) {
        d.free_ids.push_back(static_cast<int>(i));
      } else {
        ++d.used;
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  }

  // 3. Regular Dungeon Entrances (ResolveEntranceLayout + ROM rows + OW refs)
  std::set<int> active_dungeon_ids;
  {
    auto& d = report.dungeon_entrance;
    d.kind = "dungeon-entrance";
    d.source =
        report.oosr_present && entrance_layout.kind ==
                                   zelda3::EntranceLayoutKind::kZscreamExpanded
            ? "OOSR + $0F:8000"
            : (entrance_layout.kind ==
                       zelda3::EntranceLayoutKind::kZscreamExpanded
                   ? "zscream-expanded ($0F:8000)"
                   : "legacy ($02:C813)");
    d.capacity = report.regular_entrance_count;
    const auto& scan = report.asm_scan;
    if ((report.oosr_present || report.oosx_present || scan.scanned ||
         !scan.warnings.empty()) &&
        (!scan.entrance_source_read || !scan.warnings.empty())) {
      d.blocked = true;
      d.source += " (ROM census only)";
      d.blocked_reason = absl::StrFormat(
          "Dungeon entrance allocation requires a complete ASM scan. %s. "
          "Supply --asm-root pointing to the matching compiler source.",
          scan.warnings.empty()
              ? "Missing or unrecognized Overworld/entrances.asm"
              : scan.warnings.front());
    }
    const int expanded_start =
        std::min(zelda3::kNumRegularDungeonEntrances, d.capacity);
    std::vector<bool> slot_free(d.capacity, false);
    std::vector<uint16_t> rom_rooms(d.capacity, 0);
    for (int id = 0; id < d.capacity; ++id) {
      const uint16_t room_word = ReadLe16(
          rom_data, entrance_layout.address(zelda3::EntranceField::kRoom, id));
      rom_rooms[id] = room_word;
      const uint16_t y_scroll = ReadLe16(
          rom_data,
          entrance_layout.address(zelda3::EntranceField::kYScroll, id));
      const uint16_t x_scroll = ReadLe16(
          rom_data,
          entrance_layout.address(zelda3::EntranceField::kXScroll, id));
      const uint16_t y_pos = ReadLe16(
          rom_data,
          entrance_layout.address(zelda3::EntranceField::kYPosition, id));
      const uint16_t x_pos = ReadLe16(
          rom_data,
          entrance_layout.address(zelda3::EntranceField::kXPosition, id));
      const uint8_t dungeon_id = rom_data[entrance_layout.address(
          zelda3::EntranceField::kDungeon, id)];

      const bool tombstoned =
          room_word == 0xFFFF && y_pos == 0xFFFF && x_pos == 0xFFFF;
      const bool blank_row = !tombstoned && room_word == 0 && y_scroll == 0 &&
                             x_scroll == 0 && y_pos == 0 && x_pos == 0;
      const bool is_legacy_spillover =
          id >= zelda3::kNumRegularDungeonEntrances &&
          entrance_layout.kind ==
              zelda3::EntranceLayoutKind::kZscreamExpanded &&
          (room_word != 0 || y_pos != 0 || x_pos != 0) &&
          room_word ==
              ReadLe16(rom_data, zelda3::kLegacyEntranceLayout.address(
                                     zelda3::EntranceField::kRoom, id)) &&
          y_pos ==
              ReadLe16(rom_data, zelda3::kLegacyEntranceLayout.address(
                                     zelda3::EntranceField::kYPosition, id)) &&
          x_pos ==
              ReadLe16(rom_data, zelda3::kLegacyEntranceLayout.address(
                                     zelda3::EntranceField::kXPosition, id)) &&
          dungeon_id == rom_data[zelda3::kLegacyEntranceLayout.address(
                            zelda3::EntranceField::kDungeon, id)];
      const bool referenced = referenced_dungeon_entrances.contains(id);

      if ((blank_row || tombstoned || is_legacy_spillover) && !referenced) {
        slot_free[id] = true;
      } else {
        ++d.used;
        if (dungeon_id != 0xFF && (dungeon_id & 1) == 0) {
          active_dungeon_ids.insert(dungeon_id);
        }
      }
    }
    if (report.asm_scan.scanned && !report.asm_scan.entrances.empty()) {
      std::set<int> asm_reserved_ids;
      std::set<std::string> reserved_files;
      for (const auto& [id, items] : report.asm_scan.entrances) {
        bool any_active = false;
        bool all_pre_oosx = true;
        bool all_conditional = true;
        const OracleAsmEntranceEvidence* primary = nullptr;
        const OracleAsmEntranceEvidence* uncond_room = nullptr;
        std::vector<std::string> sources;
        std::set<std::string> seen_sources;
        auto push_source = [&](const OracleAsmEntranceEvidence& ev) {
          const std::string src =
              absl::StrFormat("%s:%d", ev.source_file, ev.line);
          if (seen_sources.insert(src).second && sources.size() < 8) {
            sources.push_back(src);
          }
        };
        for (const auto& ev : items) {
          const bool ev_active = !(ev.pre_oosx_only && report.oosx_present);
          if (ev_active) {
            any_active = true;
          }
          all_pre_oosx = all_pre_oosx && ev.pre_oosx_only;
          all_conditional = all_conditional && ev.conditional;
          if (ev_active && ev.room_id.has_value()) {
            if (!ev.conditional && uncond_room == nullptr) {
              uncond_room = &ev;
            }
            if (primary == nullptr || !primary->room_id.has_value()) {
              primary = &ev;
            }
          } else if (ev_active && primary == nullptr) {
            primary = &ev;
          }
        }
        if (primary == nullptr) {
          primary = &items.front();
        }
        push_source(*primary);
        for (const auto& ev : items) {
          if (ev.room_id.has_value() || ev.kind == "ow-entrance-id") {
            push_source(ev);
          }
        }
        for (const auto& ev : items) {
          push_source(ev);
        }

        OracleAllocAsmAssignedEntrance entry;
        entry.id = id;
        entry.hex = FormatSlotHex(OracleAllocKind::kDungeonEntrance, id);
        entry.active = any_active;
        entry.rom_state = (id >= 0 && id < d.capacity)
                              ? (slot_free[id] ? "free" : "used")
                              : "out-of-range";
        if (uncond_room != nullptr) {
          entry.room_id = uncond_room->room_id;
        } else if (primary->room_id.has_value()) {
          entry.room_id = primary->room_id;
        }
        entry.pre_oosx_only = all_pre_oosx;
        entry.conditional = all_conditional;
        entry.sources = std::move(sources);
        entry.detail = primary->detail;
        d.asm_assigned.push_back(std::move(entry));

        if (!any_active || id < 0 || id >= d.capacity) {
          continue;
        }
        const std::string primary_src =
            absl::StrFormat("%s:%d", primary->source_file, primary->line);
        const std::string ent_hex =
            FormatSlotHex(OracleAllocKind::kDungeonEntrance, id);
        if (slot_free[id]) {
          slot_free[id] = false;
          asm_reserved_ids.insert(id);
          reserved_files.insert(primary->source_file);
          d.conflicts.push_back(
              {id, ent_hex, "rom-free-asm-assigned",
               absl::StrFormat("ROM slot is free, but ASM assigns %s (%s)",
                               primary->detail, primary_src),
               primary_src});
        } else if (uncond_room != nullptr &&
                   *uncond_room->room_id != rom_rooms[id]) {
          const std::string mismatch_src = absl::StrFormat(
              "%s:%d", uncond_room->source_file, uncond_room->line);
          d.conflicts.push_back(
              {id, ent_hex, "rom-room-mismatch",
               absl::StrFormat(
                   "ROM room is $%04X, but ASM unconditionally assigns $%04X "
                   "(%s)",
                   rom_rooms[id], *uncond_room->room_id, mismatch_src),
               mismatch_src});
        }
      }
      if (!asm_reserved_ids.empty()) {
        d.reserved_ids.assign(asm_reserved_ids.begin(), asm_reserved_ids.end());
        d.reserved_reason =
            absl::StrFormat("ASM-assigned dungeon entrances (%s)",
                            absl::StrJoin(reserved_files, ", "));
        d.source += " + ASM";
      }
    }
    for (int id = expanded_start; id < d.capacity; ++id) {
      if (slot_free[id]) {
        d.free_ids.push_back(id);
      }
    }
    for (int id = 0; id < expanded_start; ++id) {
      if (slot_free[id]) {
        d.free_ids.push_back(id);
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  }

  // 4. Dungeon Chests ($01:EBF6 / $01:EBFB / OOSX chests)
  {
    if (zelda3::kChestsLengthPointer + 1 >= static_cast<int>(rom_data.size()) ||
        zelda3::kChestsDataPointer1 + 2 >= static_cast<int>(rom_data.size())) {
      return absl::OutOfRangeError("ROM chest pointers out of range");
    }
    report.chests_snes = ReadLe24(rom_data, zelda3::kChestsDataPointer1);
    report.chests_pc = SnesToPc(report.chests_snes);
    const uint16_t len_bytes = ReadLe16(rom_data, zelda3::kChestsLengthPointer);

    auto& d = report.chest;
    d.kind = "chest";
    d.capacity = (oosx.has_value() && oosx->has_chests_512())
                     ? oosx->chest_capacity
                     : zelda3::kChestTableCapacityRecords;
    d.source = (oosx.has_value() && oosx->has_chests_512())
                   ? absl::StrFormat("OOSX %s", FormatSnes24(oosx->chests_snes))
                   : "legacy ($01:EBF6)";
    const int cap_bytes = d.capacity * zelda3::kChestTableRecordSize;
    if (len_bytes > cap_bytes ||
        (len_bytes % zelda3::kChestTableRecordSize) != 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Chest table byte length %u is invalid for capacity %d records "
          "(%d bytes)",
          len_bytes, d.capacity, cap_bytes));
    }
    d.used = len_bytes / zelda3::kChestTableRecordSize;
    d.free = d.capacity - d.used;
    for (int slot = d.used; slot < d.capacity; ++slot) {
      d.free_ids.push_back(slot);
    }
  }

  // 5. Dungeon IDs (14 even IDs legacy $00..$1A, 16 even IDs OOSX $00..$1E)
  {
    auto& d = report.dungeon_id;
    d.kind = "dungeon-id";
    d.capacity = (oosx.has_value() && oosx->has_dungeon_ids_16())
                     ? oosx->dungeon_id_capacity
                     : 14;
    d.source = (oosx.has_value() && oosx->has_dungeon_ids_16())
                   ? "OOSX DungeonIDs16 ($00..$1E)"
                   : "legacy ($00..$1A)";
    for (int idx = 0; idx < d.capacity; ++idx) {
      const int even_id = idx * 2;
      if (active_dungeon_ids.contains(even_id)) {
        ++d.used;
      } else {
        d.free_ids.push_back(even_id);
      }
    }
    d.free = static_cast<int>(d.free_ids.size());
  }

  return report;
}

absl::StatusOr<OracleAllocStatusReport> InspectOracleAllocStatus(
    Rom* rom, const core::HackManifest* manifest,
    const std::optional<std::string>& asm_root,
    const project::YazeProject* project_context) {
  return InspectOracleAllocStatusImpl(rom, manifest,
                                      /*include_room_census=*/true, asm_root,
                                      std::nullopt, project_context);
}

absl::StatusOr<OracleAllocNextResult> AllocateNextOracleSlots(
    Rom* rom, OracleAllocKind kind, int count, bool include_reclaimable,
    const core::HackManifest* manifest,
    const std::optional<std::string>& asm_root,
    const project::YazeProject* project_context) {
  if (count <= 0) {
    return absl::InvalidArgumentError("--count must be >= 1");
  }
  ASSIGN_OR_RETURN(
      const auto report,
      InspectOracleAllocStatusImpl(rom, manifest,
                                   /*include_room_census=*/
                                   kind == OracleAllocKind::kRoom, asm_root,
                                   std::nullopt, project_context));
  return AllocateNextFromReport(report, kind, count, include_reclaimable);
}

resources::CommandHandler::Descriptor
OracleAllocStatusCommandHandler::Describe() const {
  Descriptor desc;
  desc.display_name = "Oracle Allocator Status";
  desc.summary =
      "Inspects OOSR v1 ($0F:FE80), OOSX v1 ($6D:8000), and live ROM tables "
      "to report used/free capacities and next deterministic slot across "
      "rooms, dungeon entrances, overworld entrances, exits, holes, chests, "
      "and dungeon IDs.";
  desc.entries = {
      {"--project", "Optional project path or folder for dungeon room owners",
       ""},
      {"--asm-root",
       "Optional ASM/code root to scan for ASM-assigned dungeon entrances "
       "(auto-discovered from --project or ROM ancestors when omitted)",
       ""},
      {"--format", "Output format: json (default) or text", ""},
      {"--json", "Emit structured JSON output", ""},
  };
  return desc;
}

absl::Status OracleAllocStatusCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (auto fmt = parser.GetString("format"); fmt.has_value()) {
    const std::string lower = absl::AsciiStrToLower(*fmt);
    if (lower != "json" && lower != "text") {
      return absl::InvalidArgumentError("--format must be 'json' or 'text'");
    }
  }
  return absl::OkStatus();
}

absl::Status OracleAllocStatusCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  core::HackManifest manifest;
  const core::HackManifest* manifest_ptr = nullptr;
  std::optional<std::string> project_code_folder;
  if (auto project_arg = parser.GetString("project"); project_arg.has_value()) {
    std::string code_folder;
    RETURN_IF_ERROR(
        LoadAllocProjectData(*project_arg, &manifest, &code_folder));
    manifest_ptr = &manifest;
    if (!code_folder.empty()) {
      project_code_folder = std::move(code_folder);
    }
  }
  const auto asm_root = parser.GetString("asm-root");

  ASSIGN_OR_RETURN(const auto report,
                   InspectOracleAllocStatusImpl(
                       rom, manifest_ptr, /*include_room_census=*/true,
                       asm_root, project_code_folder, project_));

  if (formatter.IsText()) {
    formatter.AddRawText(FormatAllocStatusText(report));
    return absl::OkStatus();
  }

  nlohmann::ordered_json layout_json;
  layout_json["oosr_present"] = report.oosr_present;
  layout_json["oosr_version"] = report.oosr_version;
  layout_json["room_count"] = report.room_count;
  layout_json["regular_entrance_count"] = report.regular_entrance_count;
  layout_json["entrance_layout"] = report.entrance_layout_kind;
  layout_json["oosx_present"] = report.oosx_present;
  layout_json["oosx_version"] = report.oosx_version;
  layout_json["oosx_flags"] = absl::StrFormat("0x%04X", report.oosx_flags);
  layout_json["oosx_flags_active"] = report.oosx_flags_active;
  layout_json["chests_snes"] = absl::StrFormat("$%06X", report.chests_snes);
  layout_json["chests_pc"] = absl::StrFormat("0x%06X", report.chests_pc);
  layout_json["holes_merged_with_entrances"] =
      report.holes_merged_with_entrances;
  if (report.asm_scan.scanned) {
    layout_json["asm_root"] = report.asm_scan.asm_root;
    layout_json["asm_discovery"] = report.asm_scan.discovery;
    layout_json["asm_files_scanned"] = report.asm_scan.files_scanned;
  }
  if (!report.asm_scan.warnings.empty()) {
    layout_json["asm_warnings"] = report.asm_scan.warnings;
  }
  formatter.AddRawJsonField("layout", layout_json.dump());

  nlohmann::ordered_json slots_json;
  for (const auto* d :
       {&report.room, &report.dungeon_entrance, &report.ow_entrance,
        &report.exit, &report.hole, &report.chest, &report.dungeon_id}) {
    slots_json[d->kind] = DomainToJson(*d);
  }
  formatter.AddRawJsonField("slots", slots_json.dump());
  return absl::OkStatus();
}

resources::CommandHandler::Descriptor OracleAllocNextCommandHandler::Describe()
    const {
  Descriptor desc;
  desc.display_name = "Oracle Allocator Next Slot";
  desc.summary =
      "Deterministically returns the next free ROM slot(s) for "
      "room|dungeon-entrance|ow-entrance|exit|hole|chest after inspecting "
      "OOSR, OOSX, and live ROM tables.";
  desc.entries = {
      {"--kind",
       "Allocation kind: room, dungeon-entrance, ow-entrance, exit, hole, or "
       "chest",
       ""},
      {"--count", "Number of consecutive free slots to return (default 1)", ""},
      {"--reclaimable",
       "For --kind=room, fall back to reclaimable vanilla rooms if no "
       "completely free rooms remain",
       ""},
      {"--project", "Optional project path or folder for dungeon room owners",
       ""},
      {"--asm-root",
       "Optional ASM/code root to scan for ASM-assigned dungeon entrances "
       "(auto-discovered from --project or ROM ancestors when omitted)",
       ""},
      {"--format", "Output format: json (default) or text", ""},
      {"--json", "Emit structured JSON output", ""},
  };
  return desc;
}

absl::Status OracleAllocNextCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"kind"}));
  ASSIGN_OR_RETURN(const auto kind,
                   ParseOracleAllocKind(parser.GetString("kind").value()));
  (void)kind;
  if (parser.GetString("count").has_value()) {
    ASSIGN_OR_RETURN(const int count, parser.GetInt("count"));
    if (count < 1) {
      return absl::InvalidArgumentError("--count must be >= 1");
    }
  }
  if (auto fmt = parser.GetString("format"); fmt.has_value()) {
    const std::string lower = absl::AsciiStrToLower(*fmt);
    if (lower != "json" && lower != "text") {
      return absl::InvalidArgumentError("--format must be 'json' or 'text'");
    }
  }
  return absl::OkStatus();
}

absl::Status OracleAllocNextCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const auto kind,
                   ParseOracleAllocKind(parser.GetString("kind").value()));
  int count = 1;
  if (parser.GetString("count").has_value()) {
    ASSIGN_OR_RETURN(count, parser.GetInt("count"));
  }
  const bool include_reclaimable = parser.HasFlag("reclaimable");

  core::HackManifest manifest;
  const core::HackManifest* manifest_ptr = nullptr;
  std::optional<std::string> project_code_folder;
  if (auto project_arg = parser.GetString("project"); project_arg.has_value()) {
    std::string code_folder;
    RETURN_IF_ERROR(
        LoadAllocProjectData(*project_arg, &manifest, &code_folder));
    manifest_ptr = &manifest;
    if (!code_folder.empty()) {
      project_code_folder = std::move(code_folder);
    }
  }
  const auto asm_root = parser.GetString("asm-root");

  ASSIGN_OR_RETURN(
      const auto report,
      InspectOracleAllocStatusImpl(rom, manifest_ptr,
                                   /*include_room_census=*/
                                   kind == OracleAllocKind::kRoom, asm_root,
                                   project_code_folder, project_));
  ASSIGN_OR_RETURN(
      const auto alloc,
      AllocateNextFromReport(report, kind, count, include_reclaimable));

  if (formatter.IsText()) {
    std::ostringstream os;
    os << absl::StrFormat(
        "kind=%s next=%s (%d) region=%s used=%d/%d free=%d source=%s\n",
        alloc.kind_name, alloc.allocated.front().hex,
        alloc.allocated.front().id, alloc.allocated.front().region, alloc.used,
        alloc.capacity, alloc.free, alloc.source);
    if (alloc.allocated.size() > 1) {
      os << "allocated:";
      for (const auto& entry : alloc.allocated) {
        os << " " << entry.hex;
      }
      os << "\n";
    }
    formatter.AddRawText(os.str());
    return absl::OkStatus();
  }

  formatter.AddField("kind", alloc.kind_name);
  formatter.AddField("next_id", alloc.allocated.front().id);
  formatter.AddField("next_id_hex", alloc.allocated.front().hex);
  formatter.AddField("region", alloc.allocated.front().region);
  formatter.AddField("source", alloc.source);
  formatter.AddField("capacity", alloc.capacity);
  formatter.AddField("used", alloc.used);
  formatter.AddField("free", alloc.free);
  formatter.AddField("requested", alloc.requested);

  nlohmann::ordered_json allocated_json = nlohmann::ordered_json::array();
  for (const auto& entry : alloc.allocated) {
    nlohmann::ordered_json item;
    item["id"] = entry.id;
    item["hex"] = entry.hex;
    item["region"] = entry.region;
    item["reclaimable"] = entry.reclaimable;
    allocated_json.push_back(std::move(item));
  }
  formatter.AddRawJsonField("allocated", allocated_json.dump());
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
