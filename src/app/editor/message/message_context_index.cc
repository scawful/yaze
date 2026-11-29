#include "app/editor/message/message_context_index.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <system_error>
#include <unordered_set>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "nlohmann/json.hpp"
#include "zelda3/resource_labels.h"

namespace yaze::editor {

namespace {

namespace fs = std::filesystem;

// Vanilla sprite message routines (bank $05). A = low byte, Y = high byte.
constexpr uint32_t kSolicitedMessage = 0x05E1A7;
constexpr uint32_t kMessageOnContact = 0x05E1F0;
constexpr uint32_t kMessageUnconditional = 0x05E219;
// Dialogue ID consumed by the message module.
constexpr uint32_t kMessageIdRam = 0x1CF0;

constexpr size_t kLookbackStatements = 8;
constexpr size_t kContextStatements = 80;
constexpr size_t kMaxGates = 4;
constexpr size_t kMaxPlaces = 8;

std::string Lower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return out;
}

std::string Upper(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return std::toupper(c); });
  return out;
}

std::string_view Trim(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text[0]))) {
    text.remove_prefix(1);
  }
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  return text;
}

bool IsIdentStart(char c) {
  return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool IsIdentChar(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
}

bool NameSaysMessage(std::string_view name) {
  const std::string lower = Lower(name);
  return lower.find("msg") != std::string::npos ||
         lower.find("message") != std::string::npos;
}

// --- Expression evaluation -------------------------------------------------

struct Symbols {
  std::map<std::string, std::string> labels;   // Name = expr
  std::map<std::string, std::string> defines;  // !Name = expr, unambiguous
};

class Evaluator {
 public:
  Evaluator(const Symbols& symbols,
            const std::map<std::string, std::string>* file_defines)
      : symbols_(symbols), file_defines_(file_defines) {}

  std::optional<int64_t> Eval(std::string_view expr, int depth = 0) const {
    if (depth > 16) {
      return std::nullopt;
    }
    Parser parser{this, expr, 0, depth};
    auto value = parser.Or();
    parser.SkipSpace();
    if (!value.has_value() || parser.pos != expr.size()) {
      return std::nullopt;
    }
    return value;
  }

 private:
  std::optional<int64_t> Define(const std::string& name, int depth) const {
    if (file_defines_ != nullptr) {
      if (auto it = file_defines_->find(name); it != file_defines_->end()) {
        return Eval(it->second, depth + 1);
      }
    }
    if (auto it = symbols_.defines.find(name); it != symbols_.defines.end()) {
      return Eval(it->second, depth + 1);
    }
    return std::nullopt;
  }

  std::optional<int64_t> Label(const std::string& name, int depth) const {
    if (auto it = symbols_.labels.find(name); it != symbols_.labels.end()) {
      return Eval(it->second, depth + 1);
    }
    return std::nullopt;
  }

  struct Parser {
    const Evaluator* owner;
    std::string_view text;
    size_t pos;
    int depth;

    void SkipSpace() {
      while (pos < text.size() &&
             std::isspace(static_cast<unsigned char>(text[pos]))) {
        ++pos;
      }
    }
    bool Accept(std::string_view op) {
      SkipSpace();
      if (text.substr(pos, op.size()) == op) {
        pos += op.size();
        return true;
      }
      return false;
    }
    bool PeekIs(std::string_view op) {
      SkipSpace();
      return text.substr(pos, op.size()) == op;
    }

    std::optional<int64_t> Or() {
      auto value = Xor();
      while (value.has_value() && !PeekIs("||") && Accept("|")) {
        auto rhs = Xor();
        if (!rhs)
          return std::nullopt;
        value = *value | *rhs;
      }
      return value;
    }
    std::optional<int64_t> Xor() {
      auto value = And();
      while (value.has_value() && Accept("^")) {
        auto rhs = And();
        if (!rhs)
          return std::nullopt;
        value = *value ^ *rhs;
      }
      return value;
    }
    std::optional<int64_t> And() {
      auto value = Shift();
      while (value.has_value() && !PeekIs("&&") && Accept("&")) {
        auto rhs = Shift();
        if (!rhs)
          return std::nullopt;
        value = *value & *rhs;
      }
      return value;
    }
    std::optional<int64_t> Shift() {
      auto value = Add();
      while (value.has_value()) {
        if (Accept("<<")) {
          auto rhs = Add();
          if (!rhs || *rhs < 0 || *rhs > 48)
            return std::nullopt;
          value = *value << *rhs;
        } else if (Accept(">>")) {
          auto rhs = Add();
          if (!rhs || *rhs < 0 || *rhs > 48)
            return std::nullopt;
          value = *value >> *rhs;
        } else {
          break;
        }
      }
      return value;
    }
    std::optional<int64_t> Add() {
      auto value = Mul();
      while (value.has_value()) {
        if (Accept("+")) {
          auto rhs = Mul();
          if (!rhs)
            return std::nullopt;
          value = *value + *rhs;
        } else if (Accept("-")) {
          auto rhs = Mul();
          if (!rhs)
            return std::nullopt;
          value = *value - *rhs;
        } else {
          break;
        }
      }
      return value;
    }
    std::optional<int64_t> Mul() {
      auto value = Unary();
      while (value.has_value()) {
        if (Accept("*")) {
          auto rhs = Unary();
          if (!rhs)
            return std::nullopt;
          value = *value * *rhs;
        } else if (Accept("/")) {
          auto rhs = Unary();
          if (!rhs || *rhs == 0)
            return std::nullopt;
          value = *value / *rhs;
        } else {
          break;
        }
      }
      return value;
    }
    std::optional<int64_t> Unary() {
      if (Accept("-")) {
        auto value = Unary();
        if (!value)
          return std::nullopt;
        return -*value;
      }
      if (Accept("~")) {
        auto value = Unary();
        if (!value)
          return std::nullopt;
        return ~*value;
      }
      return Primary();
    }
    std::optional<int64_t> Number(int base) {
      const size_t start = pos;
      int64_t value = 0;
      while (pos < text.size()) {
        const char c = text[pos];
        int digit = -1;
        if (c >= '0' && c <= '9') {
          digit = c - '0';
        } else if (base == 16 && c >= 'a' && c <= 'f') {
          digit = c - 'a' + 10;
        } else if (base == 16 && c >= 'A' && c <= 'F') {
          digit = c - 'A' + 10;
        }
        if (digit < 0 || digit >= base)
          break;
        value = value * base + digit;
        ++pos;
      }
      if (pos == start)
        return std::nullopt;
      return value;
    }
    std::string Ident() {
      const size_t start = pos;
      while (pos < text.size() && IsIdentChar(text[pos])) {
        ++pos;
      }
      return std::string(text.substr(start, pos - start));
    }
    std::optional<int64_t> Primary() {
      SkipSpace();
      if (pos >= text.size())
        return std::nullopt;
      const char c = text[pos];
      if (c == '(') {
        ++pos;
        auto value = Or();
        if (!value || !Accept(")"))
          return std::nullopt;
        return value;
      }
      if (c == '$') {
        ++pos;
        return Number(16);
      }
      if (c == '%') {
        ++pos;
        return Number(2);
      }
      if (std::isdigit(static_cast<unsigned char>(c))) {
        return Number(10);
      }
      if (c == '!') {
        ++pos;
        const std::string name = Ident();
        if (name.empty())
          return std::nullopt;
        return owner->Define(name, depth);
      }
      if (IsIdentStart(c)) {
        const std::string name = Ident();
        return owner->Label(name, depth);
      }
      return std::nullopt;
    }
  };

  const Symbols& symbols_;
  const std::map<std::string, std::string>* file_defines_;
};

// --- Line and statement splitting -----------------------------------------

enum class StatementKind { kInstruction, kTopLabel, kLocalLabel };

struct Statement {
  StatementKind kind = StatementKind::kInstruction;
  int line = 0;
  std::string text;     // Code without comment; label name for labels.
  std::string comment;  // Comment on the source line.
  std::string raw;      // Trimmed source line.
};

// Splits code from a ';' comment, ignoring ';' inside quotes.
std::pair<std::string_view, std::string_view> SplitComment(
    std::string_view line) {
  char quote = 0;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (quote != 0) {
      if (c == quote)
        quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == ';') {
      return {line.substr(0, i), Trim(line.substr(i + 1))};
    }
  }
  return {line, std::string_view()};
}

// Asar separates statements on one line with " : ".
std::vector<std::string_view> SplitStatements(std::string_view code) {
  std::vector<std::string_view> parts;
  char quote = 0;
  size_t start = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    const char c = code[i];
    if (quote != 0) {
      if (c == quote)
        quote = 0;
      continue;
    }
    if (c == '"' || c == '\'') {
      quote = c;
      continue;
    }
    if (c == ':' && i > 0 &&
        std::isspace(static_cast<unsigned char>(code[i - 1])) &&
        (i + 1 == code.size() ||
         std::isspace(static_cast<unsigned char>(code[i + 1])))) {
      parts.push_back(Trim(code.substr(start, i - start)));
      start = i + 1;
    }
  }
  parts.push_back(Trim(code.substr(start)));
  return parts;
}

struct MacroDef {
  std::string name;
  std::vector<std::string> params;
  std::vector<Statement> body;
};

struct ParsedFile {
  std::string path;
  std::vector<Statement> statements;
  std::map<std::string, std::string> defines;
  std::string sprite_expr;
};

// "!Name = expr" (also ?=, #=, :=). Returns {name, expr}.
std::optional<std::pair<std::string, std::string>> ParseDefine(
    std::string_view stmt) {
  if (stmt.empty() || stmt[0] != '!')
    return std::nullopt;
  size_t pos = 1;
  while (pos < stmt.size() && IsIdentChar(stmt[pos]))
    ++pos;
  if (pos == 1)
    return std::nullopt;
  const std::string name(stmt.substr(1, pos - 1));
  std::string_view rest = Trim(stmt.substr(pos));
  if (!rest.empty() && (rest[0] == '?' || rest[0] == '#' || rest[0] == ':')) {
    rest.remove_prefix(1);
  }
  if (rest.empty() || rest[0] != '=' || (rest.size() > 1 && rest[1] == '=')) {
    return std::nullopt;
  }
  return std::make_pair(name, std::string(Trim(rest.substr(1))));
}

// "Name = expr". Returns {name, expr}.
std::optional<std::pair<std::string, std::string>> ParseLabelEquation(
    std::string_view stmt) {
  if (stmt.empty() || !IsIdentStart(stmt[0]))
    return std::nullopt;
  size_t pos = 0;
  while (pos < stmt.size() && IsIdentChar(stmt[pos]))
    ++pos;
  const std::string name(stmt.substr(0, pos));
  std::string_view rest = Trim(stmt.substr(pos));
  if (rest.empty() || rest[0] != '=' || (rest.size() > 1 && rest[1] == '=')) {
    return std::nullopt;
  }
  return std::make_pair(name, std::string(Trim(rest.substr(1))));
}

// Returns the upper-case mnemonic ("LDA") and the operand text.
std::pair<std::string, std::string_view> SplitInstruction(
    std::string_view stmt) {
  size_t pos = 0;
  while (pos < stmt.size() &&
         std::isalpha(static_cast<unsigned char>(stmt[pos]))) {
    ++pos;
  }
  if (pos != 3)
    return {std::string(), std::string_view()};
  std::string mnemonic = Upper(stmt.substr(0, 3));
  if (pos < stmt.size() && stmt[pos] == '.') {
    pos += 2;  // .b / .w / .l
  }
  if (pos < stmt.size() &&
      !std::isspace(static_cast<unsigned char>(stmt[pos]))) {
    return {std::string(), std::string_view()};
  }
  return {mnemonic, Trim(stmt.substr(std::min(pos, stmt.size())))};
}

bool IsDataDirective(std::string_view stmt, std::string_view directive) {
  if (stmt.size() <= directive.size())
    return false;
  return Lower(stmt.substr(0, directive.size())) == directive &&
         std::isspace(static_cast<unsigned char>(stmt[directive.size()]));
}

// Comma-separated operands outside parentheses.
std::vector<std::string_view> SplitArgs(std::string_view text) {
  std::vector<std::string_view> args;
  int depth = 0;
  size_t start = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '(')
      ++depth;
    if (text[i] == ')')
      --depth;
    if (text[i] == ',' && depth == 0) {
      args.push_back(Trim(text.substr(start, i - start)));
      start = i + 1;
    }
  }
  args.push_back(Trim(text.substr(start)));
  return args;
}

// "%Name(args)" -> {name, args}.
std::optional<std::pair<std::string, std::vector<std::string>>> ParseMacroCall(
    std::string_view stmt) {
  if (stmt.size() < 2 || stmt[0] != '%')
    return std::nullopt;
  const size_t open = stmt.find('(');
  const size_t close = stmt.rfind(')');
  std::string name;
  std::vector<std::string> args;
  if (open == std::string_view::npos || close == std::string_view::npos ||
      close < open) {
    name = std::string(Trim(stmt.substr(1)));
  } else {
    name = std::string(Trim(stmt.substr(1, open - 1)));
    const auto inner = Trim(stmt.substr(open + 1, close - open - 1));
    if (!inner.empty()) {
      for (auto arg : SplitArgs(inner))
        args.emplace_back(arg);
    }
  }
  if (name.empty())
    return std::nullopt;
  return std::make_pair(name, args);
}

std::string SubstituteParams(std::string text,
                             const std::vector<std::string>& params,
                             const std::vector<std::string>& args) {
  for (size_t i = 0; i < params.size() && i < args.size(); ++i) {
    const std::string token = "<" + params[i] + ">";
    size_t pos = 0;
    while ((pos = text.find(token, pos)) != std::string::npos) {
      text.replace(pos, token.size(), args[i]);
      pos += args[i].size();
    }
  }
  return text;
}

bool ContainsParam(std::string_view text,
                   const std::vector<std::string>& params) {
  for (const auto& param : params) {
    if (text.find("<" + param + ">") != std::string_view::npos)
      return true;
  }
  return false;
}

// Strips ", X" / ", Y" indexing; returns empty for indirect operands.
std::string_view DirectOperand(std::string_view operand) {
  if (operand.empty() || operand[0] == '[' || operand[0] == '#') {
    return std::string_view();
  }
  const auto args = SplitArgs(operand);
  if (args.empty())
    return std::string_view();
  return args[0];
}

// $xxxx, $00xxxx, or $7Exxxx all name the same work RAM byte.
bool IsWramAddress(int64_t value, uint32_t address) {
  const int64_t bank = (value >> 16) & 0xFF;
  return (value & 0xFFFF) == address && (bank == 0x00 || bank == 0x7E);
}

std::string HexByteList(const std::vector<int>& values) {
  std::string out;
  for (size_t i = 0; i < values.size(); ++i) {
    if (i > 0)
      out += ", ";
    out += absl::StrFormat("$%02X", values[i]);
  }
  return out;
}

void AddUnique(std::vector<int>& values, int value, size_t limit) {
  if (values.size() >= limit)
    return;
  if (std::find(values.begin(), values.end(), value) == values.end()) {
    values.push_back(value);
  }
}

std::string VanillaSramName(int64_t address) {
  switch (address) {
    case 0x7EF3C5:
      return "GameState";
    case 0x7EF3C6:
      return "progress flags";
    case 0x7EF3C7:
      return "map icon";
    default:
      return absl::StrFormat("SRAM $%06X", address);
  }
}

// --- Analysis ---------------------------------------------------------------

struct MessageMacro {
  bool takes_id = false;  // LDA/LDY templates use a macro parameter.
  bool writes_ram = false;
  std::string target;
  std::vector<std::string> params;
  std::string a_template;
  std::string y_template;
};

class Analyzer {
 public:
  Analyzer(const Symbols& symbols, const std::map<std::string, MacroDef>& defs,
           int max_message_id)
      : symbols_(symbols), max_message_id_(max_message_id) {
    ClassifyMacros(defs);
  }

  void Run(const ParsedFile& file, std::vector<MessageReference>& out);

 private:
  struct Context {
    const ParsedFile* file = nullptr;
    const Evaluator* eval = nullptr;
    int sprite_id = -1;
    std::string routine;
    std::string local;
    size_t routine_start = 0;
  };

  bool IsMessageTarget(std::string_view operand, const Evaluator& eval) const;
  bool IsMessageRamStore(const Statement& stmt, const Evaluator& eval) const;
  void ClassifyMacros(const std::map<std::string, MacroDef>& defs);
  MessageReference NewRef(const Context& ctx, size_t index, int id,
                          MessageRefKind kind, std::string detail) const;
  void AddCallSite(const Context& ctx, size_t index, std::string detail,
                   std::vector<MessageReference>& out) const;
  void AddRamStore(const Context& ctx, size_t index,
                   std::vector<MessageReference>& out) const;
  void AddPlacesAndGates(const Context& ctx, size_t index,
                         MessageReference& ref) const;
  bool Accept(int64_t id) const { return id >= 0 && id <= max_message_id_; }

  const Symbols& symbols_;
  int max_message_id_;
  std::map<std::string, MessageMacro> macros_;
};

bool Analyzer::IsMessageTarget(std::string_view operand,
                               const Evaluator& eval) const {
  const std::string name(DirectOperand(operand));
  if (name == "Sprite_ShowSolicitedMessage" ||
      name == "Sprite_ShowMessageOnContact" ||
      name == "Sprite_ShowMessageUnconditional") {
    return true;
  }
  const auto value = eval.Eval(name);
  if (!value)
    return false;
  const uint32_t address = static_cast<uint32_t>(*value) & 0x7FFFFF;
  return address == kSolicitedMessage || address == kMessageOnContact ||
         address == kMessageUnconditional;
}

bool Analyzer::IsMessageRamStore(const Statement& stmt,
                                 const Evaluator& eval) const {
  const auto [mnemonic, operand] = SplitInstruction(stmt.text);
  if (mnemonic != "STA")
    return false;
  const auto direct = DirectOperand(operand);
  if (direct.empty() || direct.size() != Trim(operand).size())
    return false;
  const auto value = eval.Eval(direct);
  return value.has_value() && IsWramAddress(*value, kMessageIdRam);
}

void Analyzer::ClassifyMacros(const std::map<std::string, MacroDef>& defs) {
  // Macros may wrap other macros, so classify until nothing changes.
  const Evaluator eval(symbols_, nullptr);
  for (int pass = 0; pass < 3; ++pass) {
    bool changed = false;
    for (const auto& [name, def] : defs) {
      if (macros_.count(name) != 0)
        continue;
      MessageMacro macro;
      macro.params = def.params;
      bool has_call = false;
      for (const auto& stmt : def.body) {
        if (stmt.kind != StatementKind::kInstruction)
          continue;
        const auto [mnemonic, operand] = SplitInstruction(stmt.text);
        if ((mnemonic == "LDA" || mnemonic == "LDY") && !operand.empty() &&
            operand[0] == '#') {
          (mnemonic == "LDA" ? macro.a_template : macro.y_template) =
              std::string(Trim(operand.substr(1)));
        } else if ((mnemonic == "JSL" || mnemonic == "JSR" ||
                    mnemonic == "JML" || mnemonic == "JMP") &&
                   IsMessageTarget(operand, eval)) {
          has_call = true;
          macro.target = std::string(DirectOperand(operand));
        } else if (IsMessageRamStore(stmt, eval)) {
          has_call = true;
          macro.writes_ram = true;
          macro.target = "$1CF0";
        } else if (auto call = ParseMacroCall(stmt.text)) {
          auto inner = macros_.find(call->first);
          if (inner == macros_.end())
            continue;
          has_call = true;
          macro.target = "%" + call->first;
          macro.writes_ram = inner->second.writes_ram;
          if (inner->second.takes_id) {
            macro.a_template = SubstituteParams(
                inner->second.a_template, inner->second.params, call->second);
            macro.y_template = SubstituteParams(
                inner->second.y_template, inner->second.params, call->second);
          }
        }
      }
      if (!has_call)
        continue;
      macro.takes_id = ContainsParam(macro.a_template, macro.params);
      macros_[name] = std::move(macro);
      changed = true;
    }
    if (!changed)
      break;
  }
}

MessageReference Analyzer::NewRef(const Context& ctx, size_t index, int id,
                                  MessageRefKind kind,
                                  std::string detail) const {
  const Statement& stmt = ctx.file->statements[index];
  MessageReference ref;
  ref.message_id = id;
  ref.kind = kind;
  ref.file = ctx.file->path;
  ref.line = stmt.line;
  ref.routine = ctx.routine;
  ref.detail = std::move(detail);
  ref.source_line = stmt.raw;
  ref.comment = stmt.comment;
  ref.sprite_id = ctx.sprite_id;
  ref.sprite_expr = ctx.file->sprite_expr;
  AddPlacesAndGates(ctx, index, ref);
  return ref;
}

void Analyzer::AddCallSite(const Context& ctx, size_t index, std::string detail,
                           std::vector<MessageReference>& out) const {
  const auto& statements = ctx.file->statements;
  std::optional<int64_t> a;
  std::optional<int64_t> y;
  bool a_done = false;
  bool y_done = false;
  const size_t floor =
      index > kLookbackStatements
          ? std::max(ctx.routine_start, index - kLookbackStatements)
          : ctx.routine_start;
  for (size_t j = index; j-- > floor && !(a_done && y_done);) {
    const Statement& stmt = statements[j];
    if (stmt.kind == StatementKind::kTopLabel)
      break;
    if (stmt.kind != StatementKind::kInstruction)
      continue;
    if (!stmt.text.empty() && stmt.text[0] == '%')
      break;
    const auto [mnemonic, operand] = SplitInstruction(stmt.text);
    if (mnemonic == "RTS" || mnemonic == "RTL" || mnemonic == "JML" ||
        mnemonic == "JMP" || mnemonic == "BRA" || mnemonic == "BRL" ||
        mnemonic == "JSL" || mnemonic == "JSR") {
      break;
    }
    if (!a_done) {
      if (mnemonic == "LDA") {
        a_done = true;
        if (!operand.empty() && operand[0] == '#') {
          a = ctx.eval->Eval(operand.substr(1));
        }
      } else if (mnemonic == "PLA" || mnemonic == "TXA" || mnemonic == "TYA" ||
                 mnemonic == "XBA" || mnemonic == "TDC") {
        a_done = true;
      }
    }
    if (!y_done) {
      if (mnemonic == "LDY") {
        y_done = true;
        if (!operand.empty() && operand[0] == '#') {
          y = ctx.eval->Eval(operand.substr(1));
        }
      } else if (mnemonic == "PLY" || mnemonic == "TAY" || mnemonic == "TXY" ||
                 mnemonic == "INY" || mnemonic == "DEY") {
        y_done = true;
      }
    }
  }
  if (!a.has_value())
    return;
  int64_t id = *a;
  bool assumed = false;
  if (*a <= 0xFF) {
    if (y.has_value()) {
      id = ((*y & 0xFF) << 8) | (*a & 0xFF);
    } else {
      assumed = true;
    }
  }
  if (!Accept(id))
    return;
  auto ref = NewRef(ctx, index, static_cast<int>(id), MessageRefKind::kSprite,
                    std::move(detail));
  ref.high_byte_assumed = assumed;
  out.push_back(std::move(ref));
}

void Analyzer::AddRamStore(const Context& ctx, size_t index,
                           std::vector<MessageReference>& out) const {
  const auto& statements = ctx.file->statements;
  std::optional<int64_t> a;
  bool wide = false;
  const size_t floor =
      index > kLookbackStatements
          ? std::max(ctx.routine_start, index - kLookbackStatements)
          : ctx.routine_start;
  for (size_t j = index; j-- > floor;) {
    const Statement& stmt = statements[j];
    if (stmt.kind == StatementKind::kTopLabel)
      break;
    if (stmt.kind != StatementKind::kInstruction)
      continue;
    const auto [mnemonic, operand] = SplitInstruction(stmt.text);
    if (mnemonic == "JSL" || mnemonic == "JSR")
      break;
    if (mnemonic != "LDA")
      continue;
    if (!operand.empty() && operand[0] == '#') {
      const auto literal = Trim(operand.substr(1));
      a = ctx.eval->Eval(literal);
      // "#$001F" or "LDA.w" is a 16-bit load of the whole ID.
      wide =
          stmt.text.size() > 4 &&
          (stmt.text[3] == '.' && (stmt.text[4] == 'w' || stmt.text[4] == 'W'));
      if (!literal.empty() && literal[0] == '$') {
        size_t digits = 1;
        while (digits < literal.size() &&
               std::isxdigit(static_cast<unsigned char>(literal[digits]))) {
          ++digits;
        }
        wide = wide || digits - 1 >= 3;
      }
    }
    break;
  }
  if (!a.has_value())
    return;
  int64_t id = *a;
  bool assumed = false;
  if (*a <= 0xFF && !wide) {
    // Look for the high byte written to $1CF1 right after.
    std::optional<int64_t> high;
    std::optional<int64_t> loaded;
    for (size_t j = index + 1;
         j < statements.size() && j <= index + 4 && !high.has_value(); ++j) {
      const Statement& stmt = statements[j];
      if (stmt.kind == StatementKind::kTopLabel)
        break;
      const auto [mnemonic, operand] = SplitInstruction(stmt.text);
      const auto direct = DirectOperand(operand);
      if (mnemonic == "LDA") {
        loaded = (!operand.empty() && operand[0] == '#')
                     ? ctx.eval->Eval(operand.substr(1))
                     : std::nullopt;
      } else if ((mnemonic == "STA" || mnemonic == "STZ") && !direct.empty()) {
        const auto address = ctx.eval->Eval(direct);
        if (address && IsWramAddress(*address, kMessageIdRam + 1)) {
          high = mnemonic == "STZ" ? std::optional<int64_t>(0) : loaded;
          if (!high)
            break;
        }
      }
    }
    if (high.has_value()) {
      id = ((*high & 0xFF) << 8) | (*a & 0xFF);
    } else {
      assumed = true;
    }
  }
  if (!Accept(id))
    return;
  auto ref = NewRef(ctx, index, static_cast<int>(id), MessageRefKind::kCode,
                    "writes $1CF0");
  ref.high_byte_assumed = assumed;
  out.push_back(std::move(ref));
}

void Analyzer::AddPlacesAndGates(const Context& ctx, size_t index,
                                 MessageReference& ref) const {
  const auto& statements = ctx.file->statements;
  const size_t floor =
      index > kContextStatements
          ? std::max(ctx.routine_start, index - kContextStatements)
          : ctx.routine_start;
  std::vector<std::string> gates;
  // Walk back from the ref so the nearest checks are kept first.
  for (size_t k = index; k-- > floor;) {
    const Statement& stmt = statements[k];
    if (stmt.kind != StatementKind::kInstruction)
      continue;
    const auto [mnemonic, operand] = SplitInstruction(stmt.text);
    if (mnemonic.empty())
      continue;
    const bool is_load =
        mnemonic == "LDA" || mnemonic == "LDX" || mnemonic == "LDY";
    const bool is_test = is_load || mnemonic == "CMP" || mnemonic == "BIT" ||
                         mnemonic == "AND" || mnemonic == "ORA";
    if (!is_test)
      continue;
    const auto direct = DirectOperand(operand);
    if (direct.empty())
      continue;
    const auto address = ctx.eval->Eval(direct);
    if (!address)
      continue;

    // Compare values that follow the load, until the next load.
    std::vector<int64_t> compares;
    std::optional<int64_t> mask;
    for (size_t n = k + 1; n < statements.size() && n <= k + 8; ++n) {
      const Statement& next = statements[n];
      if (next.kind == StatementKind::kTopLabel)
        break;
      const auto [next_mnemonic, next_operand] = SplitInstruction(next.text);
      if (next_mnemonic == "LDA" || next_mnemonic == "LDX" ||
          next_mnemonic == "LDY" || next_mnemonic == "JSL" ||
          next_mnemonic == "RTS" || next_mnemonic == "RTL") {
        break;
      }
      if (next_operand.empty() || next_operand[0] != '#')
        continue;
      const auto value = ctx.eval->Eval(next_operand.substr(1));
      if (!value)
        continue;
      if (next_mnemonic == "CMP" || next_mnemonic == "CPX" ||
          next_mnemonic == "CPY") {
        compares.push_back(*value);
      } else if (next_mnemonic == "AND" && !mask) {
        mask = *value;
      }
    }

    if (is_load &&
        (IsWramAddress(*address, 0x8A) || IsWramAddress(*address, 0x040A))) {
      for (int64_t value : compares) {
        AddUnique(ref.overworld_areas, static_cast<int>(value & 0xFF),
                  kMaxPlaces);
      }
      continue;
    }
    if (is_load &&
        (IsWramAddress(*address, 0xA0) || IsWramAddress(*address, 0x048E))) {
      for (int64_t value : compares) {
        AddUnique(ref.rooms, static_cast<int>(value & 0x1FF), kMaxPlaces);
      }
      continue;
    }
    if (*address < 0x7EF000 || *address > 0x7EF4FF ||
        gates.size() >= kMaxGates) {
      continue;
    }
    std::string name;
    const std::string symbol(direct);
    if (!symbol.empty() && (IsIdentStart(symbol[0]) || symbol[0] == '!')) {
      name = absl::StrFormat("%s ($%06X)", symbol, *address);
    } else {
      name = VanillaSramName(*address);
      if (name.rfind("SRAM ", 0) != 0)
        name = absl::StrFormat("%s ($%06X)", name, *address);
    }
    std::string gate;
    if (mnemonic == "CMP") {
      gate = absl::StrFormat("compares with %s", name);
    } else if (!compares.empty()) {
      std::vector<int> values;
      for (int64_t value : compares)
        values.push_back(static_cast<int>(value));
      gate = absl::StrFormat("%s compared with %s", name, HexByteList(values));
    } else if (mask.has_value() || mnemonic == "AND" || mnemonic == "BIT") {
      gate = mask.has_value() ? absl::StrFormat("%s bits $%02X", name, *mask)
                              : absl::StrFormat("tests bits of %s", name);
    } else {
      gate = absl::StrFormat("reads %s", name);
    }
    if (std::find(gates.begin(), gates.end(), gate) == gates.end()) {
      gates.push_back(std::move(gate));
    }
  }
  ref.gates = std::move(gates);
}

void Analyzer::Run(const ParsedFile& file, std::vector<MessageReference>& out) {
  const Evaluator eval(symbols_, &file.defines);
  Context ctx;
  ctx.file = &file;
  ctx.eval = &eval;
  if (!file.sprite_expr.empty()) {
    if (auto id = eval.Eval(file.sprite_expr)) {
      ctx.sprite_id = static_cast<int>(*id);
    }
  }

  std::string table_label;  // Active msg/message data table.
  int table_index = 0;
  const auto& statements = file.statements;
  for (size_t i = 0; i < statements.size(); ++i) {
    const Statement& stmt = statements[i];
    if (stmt.kind == StatementKind::kTopLabel) {
      ctx.routine = stmt.text;
      ctx.local.clear();
      ctx.routine_start = i;
      table_label = NameSaysMessage(stmt.text) ? stmt.text : std::string();
      table_index = 0;
      continue;
    }
    if (stmt.kind == StatementKind::kLocalLabel) {
      ctx.local = stmt.text;
      table_label =
          NameSaysMessage(stmt.text)
              ? (ctx.routine.empty() ? stmt.text : ctx.routine + stmt.text)
              : std::string();
      table_index = 0;
      continue;
    }

    if (IsDataDirective(stmt.text, "dw")) {
      if (!table_label.empty()) {
        for (auto value_text :
             SplitArgs(Trim(std::string_view(stmt.text).substr(2)))) {
          const auto value = eval.Eval(value_text);
          if (value && *value < 0x8000 && Accept(*value)) {
            Context table_ctx = ctx;
            table_ctx.routine = table_label;
            auto ref = NewRef(table_ctx, i, static_cast<int>(*value),
                              MessageRefKind::kTable,
                              absl::StrFormat("entry %d", table_index));
            ref.indices.push_back(table_index);
            out.push_back(std::move(ref));
          }
          ++table_index;
        }
      }
      continue;
    }
    if (!IsDataDirective(stmt.text, "db")) {
      table_label.clear();
    }

    if (auto define = ParseDefine(stmt.text)) {
      if (NameSaysMessage(define->first)) {
        const auto value = eval.Eval(define->second);
        if (value && Accept(*value)) {
          Context define_ctx = ctx;
          define_ctx.routine = "!" + define->first;
          out.push_back(NewRef(define_ctx, i, static_cast<int>(*value),
                               MessageRefKind::kDefine, "define"));
        }
      }
      continue;
    }

    if (auto call = ParseMacroCall(stmt.text)) {
      auto it = macros_.find(call->first);
      if (it == macros_.end())
        continue;
      const MessageMacro& macro = it->second;
      const std::string detail = "%" + call->first;
      if (!macro.takes_id) {
        if (macro.writes_ram) {
          AddRamStore(ctx, i, out);
        } else {
          AddCallSite(ctx, i, detail, out);
        }
        continue;
      }
      const auto a = eval.Eval(
          SubstituteParams(macro.a_template, macro.params, call->second));
      if (!a)
        continue;
      int64_t id = *a;
      bool assumed = false;
      if (*a <= 0xFF) {
        const auto y = macro.y_template.empty()
                           ? std::nullopt
                           : eval.Eval(SubstituteParams(
                                 macro.y_template, macro.params, call->second));
        if (y) {
          id = ((*y & 0xFF) << 8) | (*a & 0xFF);
        } else {
          assumed = true;
        }
      }
      if (!Accept(id))
        continue;
      auto ref = NewRef(
          ctx, i, static_cast<int>(id),
          macro.writes_ram ? MessageRefKind::kCode : MessageRefKind::kSprite,
          detail);
      ref.high_byte_assumed = assumed;
      out.push_back(std::move(ref));
      continue;
    }

    const auto [mnemonic, operand] = SplitInstruction(stmt.text);
    if ((mnemonic == "JSL" || mnemonic == "JSR" || mnemonic == "JML" ||
         mnemonic == "JMP") &&
        IsMessageTarget(operand, eval)) {
      AddCallSite(ctx, i, std::string(DirectOperand(operand)), out);
    } else if (IsMessageRamStore(stmt, eval)) {
      AddRamStore(ctx, i, out);
    }
  }
}

// Splits one file into statements, defines and macro definitions.
ParsedFile ParseFile(const AsmSourceFile& source,
                     std::map<std::string, MacroDef>& macros,
                     std::map<std::string, std::set<std::string>>& labels,
                     std::map<std::string, std::set<std::string>>& defines) {
  ParsedFile file;
  file.path = source.path;
  MacroDef* macro = nullptr;
  std::istringstream input(source.text);
  std::string line_text;
  int line_no = 0;
  while (std::getline(input, line_text)) {
    ++line_no;
    const std::string_view raw = Trim(line_text);
    if (raw.empty())
      continue;
    auto [code, comment] = SplitComment(raw);
    // C++17 lambdas cannot capture structured bindings (Clang < 16).
    const auto comment_text = comment;
    code = Trim(code);
    if (code.empty())
      continue;

    const std::string lower_head = Lower(code.substr(0, 9));
    if (lower_head.rfind("macro ", 0) == 0) {
      const auto rest = Trim(code.substr(6));
      const size_t open = rest.find('(');
      const size_t close = rest.rfind(')');
      MacroDef def;
      def.name = std::string(Trim(rest.substr(0, open)));
      if (open != std::string_view::npos && close != std::string_view::npos &&
          close > open) {
        const auto inner = Trim(rest.substr(open + 1, close - open - 1));
        if (!inner.empty()) {
          for (auto param : SplitArgs(inner))
            def.params.emplace_back(param);
        }
      }
      macro = &(macros[def.name] = std::move(def));
      continue;
    }
    if (lower_head.rfind("endmacro", 0) == 0) {
      macro = nullptr;
      continue;
    }

    std::vector<Statement>& target =
        macro != nullptr ? macro->body : file.statements;
    auto push = [&](StatementKind kind, std::string_view text) {
      Statement stmt;
      stmt.kind = kind;
      stmt.line = line_no;
      stmt.text = std::string(text);
      stmt.comment = std::string(comment_text);
      stmt.raw = std::string(raw);
      target.push_back(std::move(stmt));
    };

    // Leading label: "Name:", ".name" / ".name:", or "+" / "-".
    std::string_view rest = code;
    if (rest[0] == '+' || rest[0] == '-') {
      size_t pos = 0;
      while (pos < rest.size() && (rest[pos] == '+' || rest[pos] == '-'))
        ++pos;
      if (pos == rest.size() ||
          std::isspace(static_cast<unsigned char>(rest[pos])) ||
          rest[pos] == ':') {
        if (pos < rest.size() && rest[pos] == ':')
          ++pos;
        rest = Trim(rest.substr(pos));
      }
    } else if (rest[0] == '.' && rest.size() > 1 && IsIdentStart(rest[1])) {
      size_t pos = 1;
      while (pos < rest.size() && IsIdentChar(rest[pos]))
        ++pos;
      push(StatementKind::kLocalLabel, rest.substr(0, pos));
      if (pos < rest.size() && rest[pos] == ':')
        ++pos;
      rest = Trim(rest.substr(pos));
    } else if (IsIdentStart(rest[0])) {
      size_t pos = 0;
      while (pos < rest.size() && IsIdentChar(rest[pos]))
        ++pos;
      if (pos < rest.size() && rest[pos] == ':' &&
          (pos + 1 == rest.size() || rest[pos + 1] != '=')) {
        push(StatementKind::kTopLabel, rest.substr(0, pos));
        rest = Trim(rest.substr(pos + 1));
      }
    }
    if (rest.empty())
      continue;

    for (auto part : SplitStatements(rest)) {
      if (part.empty())
        continue;
      if (macro == nullptr) {
        if (auto define = ParseDefine(part)) {
          if (define->first == "SPRID" && file.sprite_expr.empty()) {
            file.sprite_expr = define->second;
          }
          file.defines.emplace(define->first, define->second);
          defines[define->first].insert(define->second);
        } else if (auto equation = ParseLabelEquation(part)) {
          labels[equation->first].insert(equation->second);
        }
      }
      push(StatementKind::kInstruction, part);
    }
  }
  return file;
}

}  // namespace

const char* MessageRefKindName(MessageRefKind kind) {
  switch (kind) {
    case MessageRefKind::kSprite:
      return "Sprite";
    case MessageRefKind::kCode:
      return "Code";
    case MessageRefKind::kTable:
      return "Table";
    case MessageRefKind::kDefine:
      return "Define";
    case MessageRefKind::kSign:
      return "Sign";
    case MessageRefKind::kTelepathy:
      return "Telepathic tile";
    case MessageRefKind::kItem:
      return "Item";
    case MessageRefKind::kNpcRoster:
      return "NPC Roster";
    case MessageRefKind::kQuest:
      return "Quest";
    case MessageRefKind::kStoryEvent:
      return "Story Event";
  }
  return "?";
}

std::string MessageReference::Location() const {
  if (from_rom()) {
    return absl::StrFormat("%s @ PC 0x%06X", file, rom_offset);
  }
  if (from_json() || line <= 0) {
    return file;
  }
  return absl::StrFormat("%s:%d", file, line);
}

std::vector<MessageRomTableSpec> DefaultMessageRomTables(
    bool expanded_overworld_signs) {
  return DefaultMessageRomTables(expanded_overworld_signs,
                                 zelda3::DungeonRoomLayout{});
}

std::vector<MessageRomTableSpec> DefaultMessageRomTables(
    bool expanded_overworld_signs,
    const zelda3::DungeonRoomLayout& room_layout) {
  std::vector<MessageRomTableSpec> tables;
  if (expanded_overworld_signs) {
    tables.push_back(
        {MessageRefKind::kSign, "Overworld signs (expanded)", 0x1417F8, 0xA0});
  } else {
    tables.push_back(
        {MessageRefKind::kSign, "Overworld signs", 0x03F51D, 0x80});
  }
  tables.push_back({MessageRefKind::kTelepathy, "Telepathic tiles",
                    zelda3::kLegacyMessagesIdDungeonPc,
                    zelda3::kLegacyDungeonRoomCount, 0});
  if (room_layout.is_expanded() && room_layout.extra_room_count() > 0 &&
      room_layout.extended_message_table_pc > 0) {
    tables.push_back({MessageRefKind::kTelepathy, "Telepathic tiles (expanded)",
                      room_layout.extended_message_table_pc,
                      room_layout.extra_room_count(),
                      zelda3::kLegacyDungeonRoomCount});
  }
  tables.push_back(
      {MessageRefKind::kItem, "Item receipt text", 0x0442DD, 0x4C});
  return tables;
}

namespace {

std::optional<int> ParseHexOrIntText(std::string_view raw,
                                     bool default_hex = true) {
  raw = Trim(raw);
  if (raw.empty()) {
    return std::nullopt;
  }
  int base = default_hex ? 16 : 0;
  if (raw.size() >= 2 && raw[0] == '0' && (raw[1] == 'x' || raw[1] == 'X')) {
    raw.remove_prefix(2);
    base = 16;
  } else if (raw[0] == '$') {
    raw.remove_prefix(1);
    base = 16;
  }
  if (raw.empty()) {
    return std::nullopt;
  }
  const std::string copy(raw);
  char* end = nullptr;
  const long value = std::strtol(copy.c_str(), &end, base);
  if (end == nullptr || *end != '\0' || value < 0 ||
      value > std::numeric_limits<int>::max()) {
    return std::nullopt;
  }
  return static_cast<int>(value);
}

std::optional<int> ParseJsonIdField(const nlohmann::json& value,
                                    bool default_hex = true) {
  if (value.is_number_integer()) {
    const int64_t n = value.get<int64_t>();
    if (n < 0 || n > std::numeric_limits<int>::max()) {
      return std::nullopt;
    }
    return static_cast<int>(n);
  }
  if (value.is_number_unsigned()) {
    const uint64_t u = value.get<uint64_t>();
    if (u > static_cast<uint64_t>(std::numeric_limits<int>::max())) {
      return std::nullopt;
    }
    return static_cast<int>(u);
  }
  if (value.is_string()) {
    return ParseHexOrIntText(value.get<std::string>(), default_hex);
  }
  return std::nullopt;
}

std::string JsonStringField(const nlohmann::json& obj, const char* key) {
  if (!obj.is_object()) {
    return {};
  }
  const auto it = obj.find(key);
  if (it == obj.end() || !it->is_string()) {
    return {};
  }
  return it->get<std::string>();
}

std::string QuestFlagLabel(const nlohmann::json& flag) {
  if (!flag.is_object())
    return {};
  std::vector<std::string> fields;
  for (const char* key : {"symbol", "address", "bitmask", "bit_const"}) {
    auto value = JsonStringField(flag, key);
    if (!value.empty())
      fields.push_back(std::move(value));
  }
  return absl::StrJoin(fields, " ");
}

int JsonIntField(const nlohmann::json& obj, const char* key, int fallback) {
  if (!obj.is_object()) {
    return fallback;
  }
  const auto it = obj.find(key);
  if (it == obj.end()) {
    return fallback;
  }
  if (it->is_number_integer()) {
    return it->get<int>();
  }
  if (it->is_string()) {
    if (auto parsed = ParseHexOrIntText(it->get<std::string>(), false)) {
      return *parsed;
    }
  }
  return fallback;
}

void PushUniqueInt(std::vector<int>& vec, int value) {
  if (std::find(vec.begin(), vec.end(), value) == vec.end()) {
    vec.push_back(value);
  }
}

std::optional<std::string> ReadOptionalTextFile(const fs::path& path) {
  std::error_code error;
  if (path.empty() || !fs::is_regular_file(path, error)) {
    return std::nullopt;
  }
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return std::nullopt;
  }
  return std::string((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
}

std::vector<int> SortedUnique(const std::vector<int>& values) {
  std::vector<int> out = values;
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

}  // namespace

void MessageContextIndex::Clear() {
  refs_.clear();
  by_id_.clear();
  by_area_.clear();
  by_room_.clear();
  by_sprite_.clear();
  registry_by_id_.clear();
  registry_ranges_.clear();
  quests_.clear();
  quest_index_by_id_.clear();
  npc_to_sprite_.clear();
  npc_quest_ids_.clear();
  searchable_summary_cache_.clear();
  file_count_ = 0;
}

void MessageContextIndex::IndexReferenceReverseLookups(
    const MessageReference& ref) {
  if (ref.message_id < 0) {
    return;
  }
  for (int area : ref.overworld_areas) {
    if (area >= 0) {
      by_area_[area].push_back(ref.message_id);
    }
  }
  for (int room : ref.rooms) {
    if (room >= 0) {
      by_room_[room].push_back(ref.message_id);
    }
  }
  if (ref.kind == MessageRefKind::kSign) {
    for (int area : ref.indices) {
      if (area >= 0) {
        by_area_[area].push_back(ref.message_id);
      }
    }
  } else if (ref.kind == MessageRefKind::kTelepathy) {
    for (int room : ref.indices) {
      if (room >= 0) {
        by_room_[room].push_back(ref.message_id);
      }
    }
  }
  if (ref.sprite_id >= 0) {
    by_sprite_[ref.sprite_id].push_back(ref.message_id);
  }
}

void MessageContextIndex::Add(MessageReference ref) {
  searchable_summary_cache_.erase(ref.message_id);
  by_id_.emplace(ref.message_id, refs_.size());
  IndexReferenceReverseLookups(ref);
  refs_.push_back(std::move(ref));
}

void MessageContextIndex::BackfillQuestSpriteLinks() {
  for (auto& quest : quests_) {
    for (auto& stage : quest.stages) {
      if (stage.sprite_id < 0 && !stage.npc_id.empty()) {
        if (auto it = npc_to_sprite_.find(stage.npc_id);
            it != npc_to_sprite_.end() && it->second >= 0) {
          stage.sprite_id = it->second;
        }
      }
    }
  }
  for (auto& ref : refs_) {
    if (ref.kind == MessageRefKind::kQuest && ref.sprite_id < 0 &&
        !ref.npc_id.empty()) {
      if (auto it = npc_to_sprite_.find(ref.npc_id);
          it != npc_to_sprite_.end() && it->second >= 0) {
        ref.sprite_id = it->second;
        by_sprite_[ref.sprite_id].push_back(ref.message_id);
        searchable_summary_cache_.erase(ref.message_id);
      }
    }
  }
}

void MessageContextIndex::AddNpcRosterJson(std::string_view json_text,
                                           std::string_view source_path) {
  if (json_text.empty()) {
    return;
  }
  const nlohmann::json root =
      nlohmann::json::parse(json_text.begin(), json_text.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object()) {
    return;
  }

  std::map<int, std::string> trade_step_labels;
  if (root.contains("trade_steps") && root["trade_steps"].is_array()) {
    for (const auto& step_json : root["trade_steps"]) {
      if (!step_json.is_object()) {
        continue;
      }
      const int step = JsonIntField(step_json, "step", -1);
      if (step >= 0) {
        std::string label = JsonStringField(step_json, "label");
        if (label.empty()) {
          label = JsonStringField(step_json, "key");
        }
        trade_step_labels[step] = std::move(label);
      }
    }
  }

  int default_sprite_id = -1;
  if (root.contains("sprite_id")) {
    if (auto parsed = ParseJsonIdField(root["sprite_id"])) {
      default_sprite_id = *parsed;
    }
  }

  if (!root.contains("npcs") || !root["npcs"].is_array()) {
    return;
  }

  const std::string file_label = source_path.empty()
                                     ? std::string("Data/npcs/npc_roster.json")
                                     : std::string(source_path);
  for (const auto& npc : root["npcs"]) {
    if (!npc.is_object()) {
      continue;
    }
    const std::string npc_id = JsonStringField(npc, "npc_id");
    const std::string label = JsonStringField(npc, "label");
    int sprite_id = default_sprite_id;
    if (npc.contains("sprite_id")) {
      if (auto parsed = ParseJsonIdField(npc["sprite_id"])) {
        sprite_id = *parsed;
      }
    }
    const int subtype = JsonIntField(npc, "subtype", -1);
    const std::string npc_role = JsonStringField(npc, "npc_role");
    const int trade_step = JsonIntField(npc, "trade_step", -1);
    const std::string notes = JsonStringField(npc, "notes");

    std::string trade_label;
    if (trade_step >= 0) {
      if (auto it = trade_step_labels.find(trade_step);
          it != trade_step_labels.end()) {
        trade_label = it->second;
      }
    }

    if (!npc_id.empty()) {
      if (sprite_id >= 0) {
        npc_to_sprite_[npc_id] = sprite_id;
      }
      if (npc.contains("quest_ids") && npc["quest_ids"].is_array()) {
        auto& qids = npc_quest_ids_[npc_id];
        for (const auto& qid : npc["quest_ids"]) {
          if (qid.is_string()) {
            const std::string value = qid.get<std::string>();
            if (!value.empty() &&
                std::find(qids.begin(), qids.end(), value) == qids.end()) {
              qids.push_back(value);
            }
          }
        }
      }
    }

    std::vector<int> areas;
    std::vector<int> rooms;
    if (npc.contains("schedule") && npc["schedule"].is_array()) {
      for (const auto& slot : npc["schedule"]) {
        if (!slot.is_object()) {
          continue;
        }
        if (slot.contains("area")) {
          if (auto area = ParseJsonIdField(slot["area"])) {
            PushUniqueInt(areas, *area);
          }
        }
        if (slot.contains("room")) {
          if (auto room = ParseJsonIdField(slot["room"])) {
            PushUniqueInt(rooms, *room);
          }
        }
      }
    }
    if (npc.contains("placements") && npc["placements"].is_array()) {
      for (const auto& placement : npc["placements"]) {
        if (!placement.is_object() || !placement.contains("id")) {
          continue;
        }
        const std::string kind = Lower(JsonStringField(placement, "kind"));
        if (auto loc_id = ParseJsonIdField(placement["id"])) {
          if (kind == "ow" || kind == "overworld" || kind == "map") {
            PushUniqueInt(areas, *loc_id);
          } else if (kind == "room" || kind == "dungeon") {
            PushUniqueInt(rooms, *loc_id);
          }
        }
      }
    }
    if (npc.contains("rooms") && npc["rooms"].is_array()) {
      for (const auto& r : npc["rooms"]) {
        if (auto room = ParseJsonIdField(r)) {
          PushUniqueInt(rooms, *room);
        }
      }
    }
    if (npc.contains("room_scope") && npc["room_scope"].is_string()) {
      if (auto room = ParseHexOrIntText(npc["room_scope"].get<std::string>())) {
        PushUniqueInt(rooms, *room);
      }
    }

    if (!npc.contains("message_ids") || !npc["message_ids"].is_array()) {
      continue;
    }
    std::vector<std::string> detail_parts;
    if (!npc_role.empty()) {
      detail_parts.push_back(npc_role);
    }
    if (subtype >= 0) {
      detail_parts.push_back(absl::StrFormat("sub $%02X", subtype & 0xFF));
    }
    if (trade_step >= 0) {
      detail_parts.push_back(
          trade_label.empty()
              ? absl::StrFormat("trade $%02X", trade_step)
              : absl::StrFormat("trade $%02X (%s)", trade_step, trade_label));
    }
    const std::string detail = absl::StrJoin(detail_parts, " | ");

    for (const auto& msg_val : npc["message_ids"]) {
      const auto msg_id = ParseJsonIdField(msg_val);
      if (!msg_id.has_value() || *msg_id < 0 || *msg_id > max_message_id_) {
        continue;
      }
      MessageReference ref;
      ref.message_id = *msg_id;
      ref.kind = MessageRefKind::kNpcRoster;
      ref.file = file_label;
      ref.routine = label.empty() ? npc_id : label;
      ref.detail = detail;
      ref.comment = notes;
      ref.sprite_id = sprite_id;
      ref.subtype = subtype;
      ref.npc_id = npc_id;
      ref.npc_label = label;
      ref.npc_role = npc_role;
      ref.trade_step = trade_step;
      ref.trade_step_label = trade_label;
      ref.overworld_areas = areas;
      ref.rooms = rooms;
      Add(std::move(ref));
    }
  }

  BackfillQuestSpriteLinks();
}

void MessageContextIndex::AddQuestTrackerJson(std::string_view json_text,
                                              std::string_view source_path) {
  if (json_text.empty()) {
    return;
  }
  const nlohmann::json root =
      nlohmann::json::parse(json_text.begin(), json_text.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object() || !root.contains("quests") ||
      !root["quests"].is_array()) {
    return;
  }

  const std::string file_label =
      source_path.empty() ? std::string("Data/npcs/quest_tracker.json")
                          : std::string(source_path);

  for (const auto& q : root["quests"]) {
    if (!q.is_object()) {
      continue;
    }
    QuestSummary quest;
    quest.quest_id = JsonStringField(q, "quest_id");
    quest.label = JsonStringField(q, "label");
    quest.category = JsonStringField(q, "category");
    quest.status = JsonStringField(q, "status");
    quest.sram_symbol = JsonStringField(q, "sram_symbol");
    quest.sram_address = JsonStringField(q, "sram_address");
    quest.bitmask = JsonStringField(q, "bitmask");
    quest.notes = JsonStringField(q, "notes");

    if (q.contains("stages") && q["stages"].is_array()) {
      for (const auto& st : q["stages"]) {
        if (!st.is_object()) {
          continue;
        }
        QuestStageSummary stage;
        stage.stage_id = JsonStringField(st, "stage_id");
        stage.label = JsonStringField(st, "label");
        stage.npc_id = JsonStringField(st, "npc_id");
        if (!stage.npc_id.empty()) {
          if (auto it = npc_to_sprite_.find(stage.npc_id);
              it != npc_to_sprite_.end()) {
            stage.sprite_id = it->second;
          }
        }
        stage.location_kind = Lower(JsonStringField(st, "location_kind"));
        if (st.contains("location_id")) {
          if (auto loc = ParseJsonIdField(st["location_id"])) {
            stage.location_id = *loc;
          }
        }
        if (st.contains("sets_flag") && st["sets_flag"].is_object()) {
          const auto& flag = st["sets_flag"];
          stage.sets_flag = QuestFlagLabel(flag);
          stage.sram_symbol = JsonStringField(flag, "symbol");
          stage.sram_address = JsonStringField(flag, "address");
          stage.sram_bit_const = JsonStringField(flag, "bit_const");
        }
        if (stage.sram_symbol.empty()) {
          stage.sram_symbol = quest.sram_symbol;
        }
        if (stage.sram_address.empty()) {
          stage.sram_address = quest.sram_address;
        }
        stage.grants_item = JsonStringField(st, "grants_item");
        if (st.contains("required_flags") && st["required_flags"].is_array()) {
          for (const auto& flag : st["required_flags"]) {
            auto label = QuestFlagLabel(flag);
            if (!label.empty())
              stage.required_flags.push_back(std::move(label));
          }
        }
        if (st.contains("required_items") && st["required_items"].is_array()) {
          for (const auto& item : st["required_items"]) {
            if (item.is_string()) {
              const std::string val = item.get<std::string>();
              if (!val.empty()) {
                stage.required_items.push_back(val);
              }
            }
          }
        }
        if (st.contains("message_ids") && st["message_ids"].is_array()) {
          for (const auto& msg_val : st["message_ids"]) {
            const auto msg_id = ParseJsonIdField(msg_val);
            if (!msg_id.has_value() || *msg_id < 0 ||
                *msg_id > max_message_id_) {
              continue;
            }
            stage.message_ids.push_back(*msg_id);
          }
        }

        std::string gate;
        if (!stage.sram_symbol.empty()) {
          gate = stage.sram_symbol;
        }
        if (!stage.sram_address.empty()) {
          if (!gate.empty()) {
            absl::StrAppend(&gate, " (", stage.sram_address, ")");
          } else {
            gate = stage.sram_address;
          }
        }
        if (!stage.sram_bit_const.empty()) {
          if (!gate.empty()) {
            absl::StrAppend(&gate, " ", stage.sram_bit_const);
          } else {
            gate = stage.sram_bit_const;
          }
        }

        for (int msg_id : stage.message_ids) {
          MessageReference ref;
          ref.message_id = msg_id;
          ref.kind = MessageRefKind::kQuest;
          ref.file = file_label;
          ref.routine = quest.label.empty() ? quest.quest_id : quest.label;
          ref.detail = stage.label.empty() ? stage.stage_id : stage.label;
          ref.quest_id = quest.quest_id;
          ref.quest_label = quest.label;
          ref.quest_category = quest.category;
          ref.stage_label = stage.label;
          ref.npc_id = stage.npc_id;
          ref.sprite_id = stage.sprite_id;
          ref.required_items = stage.required_items;
          if (!gate.empty()) {
            ref.gates.push_back(gate);
          }
          if (stage.location_id >= 0) {
            if (stage.location_kind == "ow" ||
                stage.location_kind == "overworld" ||
                stage.location_kind == "map") {
              ref.overworld_areas.push_back(stage.location_id);
            } else if (stage.location_kind == "room" ||
                       stage.location_kind == "dungeon") {
              ref.rooms.push_back(stage.location_id);
            }
          }
          Add(std::move(ref));
        }

        quest.stages.push_back(std::move(stage));
      }
    }

    const size_t quest_idx = quests_.size();
    if (!quest.quest_id.empty()) {
      quest_index_by_id_[quest.quest_id] = quest_idx;
    }
    quests_.push_back(std::move(quest));
  }
}

void MessageContextIndex::AddStoryEventsJson(std::string_view json_text,
                                             std::string_view source_path) {
  if (json_text.empty()) {
    return;
  }
  const nlohmann::json root =
      nlohmann::json::parse(json_text.begin(), json_text.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object() || !root.contains("events") ||
      !root["events"].is_array()) {
    return;
  }

  const std::string file_label =
      source_path.empty() ? std::string("Data/planning/story_events.json")
                          : std::string(source_path);

  for (const auto& ev : root["events"]) {
    if (!ev.is_object()) {
      continue;
    }
    std::string event_id = JsonStringField(ev, "stable_id");
    if (event_id.empty()) {
      event_id = JsonStringField(ev, "id");
    }
    if (event_id.empty()) {
      event_id = JsonStringField(ev, "key");
    }
    const std::string name = JsonStringField(ev, "name");
    const std::string notes = JsonStringField(ev, "notes");

    std::vector<std::string> flags;
    if (ev.contains("flags") && ev["flags"].is_array()) {
      for (const auto& f : ev["flags"]) {
        if (f.is_string()) {
          const std::string val = f.get<std::string>();
          if (!val.empty()) {
            flags.push_back(val);
          }
        } else if (f.is_object()) {
          std::string desc = JsonStringField(f, "name");
          const std::string val = JsonStringField(f, "value");
          const std::string reg = JsonStringField(f, "register");
          const int bit = JsonIntField(f, "bit", -1);
          if (!val.empty()) {
            absl::StrAppend(&desc, "=", val);
          }
          if (!reg.empty() && bit >= 0) {
            absl::StrAppendFormat(&desc, " (%s bit %d)", reg, bit);
          }
          if (!desc.empty()) {
            flags.push_back(std::move(desc));
          }
        }
      }
    }

    std::vector<int> areas;
    std::vector<int> rooms;
    if (ev.contains("locations") && ev["locations"].is_array()) {
      for (const auto& loc : ev["locations"]) {
        if (!loc.is_object()) {
          continue;
        }
        if (loc.contains("overworld_id")) {
          if (auto ow = ParseJsonIdField(loc["overworld_id"])) {
            PushUniqueInt(areas, *ow);
          }
        }
        if (loc.contains("special_world_id")) {
          if (auto sw = ParseJsonIdField(loc["special_world_id"])) {
            PushUniqueInt(areas, *sw);
          }
        }
        if (loc.contains("room_id")) {
          if (auto room = ParseJsonIdField(loc["room_id"])) {
            PushUniqueInt(rooms, *room);
          }
        }
      }
    }

    std::vector<std::string> scripts;
    if (ev.contains("scripts") && ev["scripts"].is_array()) {
      for (const auto& sc : ev["scripts"]) {
        if (sc.is_string()) {
          const std::string val = sc.get<std::string>();
          if (!val.empty()) {
            scripts.push_back(val);
          }
        } else if (sc.is_object()) {
          std::string val = JsonStringField(sc, "ref");
          if (val.empty()) {
            val = JsonStringField(sc, "script_id");
          }
          if (val.empty()) {
            val = JsonStringField(sc, "symbol");
          }
          if (val.empty()) {
            val = JsonStringField(sc, "id");
          }
          if (!val.empty()) {
            scripts.push_back(std::move(val));
          }
        }
      }
    }

    const auto* msg_arr =
        ev.contains("text_ids") && ev["text_ids"].is_array()
            ? &ev["text_ids"]
            : (ev.contains("message_ids") && ev["message_ids"].is_array()
                   ? &ev["message_ids"]
                   : nullptr);
    if (msg_arr == nullptr) {
      continue;
    }

    for (const auto& tid : *msg_arr) {
      const auto msg_id = ParseJsonIdField(tid);
      if (!msg_id.has_value() || *msg_id < 0 || *msg_id > max_message_id_) {
        continue;
      }
      MessageReference ref;
      ref.message_id = *msg_id;
      ref.kind = MessageRefKind::kStoryEvent;
      ref.file = file_label;
      ref.routine = event_id;
      ref.detail = name;
      ref.event_id = event_id;
      ref.event_name = name;
      ref.comment = notes;
      ref.gates = flags;
      ref.overworld_areas = areas;
      ref.rooms = rooms;
      ref.scripts = scripts;
      Add(std::move(ref));
    }
  }
}

void MessageContextIndex::AddMessageRegistryJson(std::string_view json_text) {
  if (json_text.empty()) {
    return;
  }
  const nlohmann::json root =
      nlohmann::json::parse(json_text.begin(), json_text.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object() || !root.contains("ranges") ||
      !root["ranges"].is_array()) {
    return;
  }

  for (const auto& item : root["ranges"]) {
    if (!item.is_object() || !item.contains("start") || !item.contains("end")) {
      continue;
    }
    const auto start = ParseJsonIdField(item["start"]);
    const auto end = ParseJsonIdField(item["end"]);
    if (!start.has_value() || !end.has_value() || *end < *start) {
      continue;
    }
    MessageRegistryEntry entry;
    entry.start = *start;
    entry.end = *end;
    entry.owner = JsonStringField(item, "owner");
    entry.status = JsonStringField(item, "status");
    entry.purpose = JsonStringField(item, "purpose");
    entry.expected_content = JsonStringField(item, "expected_content");

    registry_ranges_.push_back(entry);
    const int capped_end = std::min(*end, max_message_id_);
    for (int id = *start; id <= capped_end; ++id) {
      registry_by_id_[id] = entry;
      searchable_summary_cache_.erase(id);
    }
  }
}

void MessageContextIndex::LoadNpcRosterFile(const fs::path& path,
                                            std::string_view source_path) {
  if (auto text = ReadOptionalTextFile(path)) {
    AddNpcRosterJson(*text, source_path);
  }
}

void MessageContextIndex::LoadQuestTrackerFile(const fs::path& path,
                                               std::string_view source_path) {
  if (auto text = ReadOptionalTextFile(path)) {
    AddQuestTrackerJson(*text, source_path);
  }
}

void MessageContextIndex::LoadStoryEventsFile(const fs::path& path,
                                              std::string_view source_path) {
  if (auto text = ReadOptionalTextFile(path)) {
    AddStoryEventsJson(*text, source_path);
  }
}

void MessageContextIndex::LoadMessageRegistryFile(const fs::path& path) {
  if (auto text = ReadOptionalTextFile(path)) {
    AddMessageRegistryJson(*text);
  }
}

void MessageContextIndex::LoadProjectDataFiles(const fs::path& code_root) {
  if (code_root.empty()) {
    return;
  }
  LoadNpcRosterFile(code_root / "Data" / "npcs" / "npc_roster.json",
                    "Data/npcs/npc_roster.json");
  LoadQuestTrackerFile(code_root / "Data" / "npcs" / "quest_tracker.json",
                       "Data/npcs/quest_tracker.json");
  const fs::path primary_story =
      code_root / "Data" / "planning" / "story_events.json";
  std::error_code error;
  if (fs::is_regular_file(primary_story, error)) {
    LoadStoryEventsFile(primary_story, "Data/planning/story_events.json");
  } else {
    LoadStoryEventsFile(
        code_root / "Docs" / "Dev" / "Planning" / "story_events.json",
        "Docs/Dev/Planning/story_events.json");
  }
  LoadMessageRegistryFile(code_root / "Data" / "dialogue" /
                          "message_registry.json");
}

const MessageRegistryEntry* MessageContextIndex::RegistryEntryFor(
    int display_id) const {
  if (auto it = registry_by_id_.find(display_id); it != registry_by_id_.end()) {
    return &it->second;
  }
  for (const auto& range : registry_ranges_) {
    if (display_id >= range.start && display_id <= range.end) {
      return &range;
    }
  }
  return nullptr;
}

std::vector<int> MessageContextIndex::MessagesForArea(int area_id) const {
  const auto it = by_area_.find(area_id);
  if (it == by_area_.end()) {
    return {};
  }
  return SortedUnique(it->second);
}

std::vector<int> MessageContextIndex::MessagesForRoom(int room_id) const {
  const auto it = by_room_.find(room_id);
  if (it == by_room_.end()) {
    return {};
  }
  return SortedUnique(it->second);
}

std::vector<int> MessageContextIndex::MessagesForSprite(int sprite_id) const {
  const auto it = by_sprite_.find(sprite_id);
  if (it == by_sprite_.end()) {
    return {};
  }
  return SortedUnique(it->second);
}

std::vector<const QuestSummary*> MessageContextIndex::QuestsForNpc(
    std::string_view npc_id) const {
  std::vector<const QuestSummary*> out;
  if (npc_id.empty()) {
    return out;
  }
  std::unordered_set<std::string> seen;
  const std::string key(npc_id);
  for (const auto& quest : quests_) {
    const bool matches_stage = std::any_of(
        quest.stages.begin(), quest.stages.end(),
        [&](const QuestStageSummary& st) { return st.npc_id == key; });
    if (matches_stage && seen.insert(quest.quest_id).second) {
      out.push_back(&quest);
    }
  }
  if (auto it = npc_quest_ids_.find(key); it != npc_quest_ids_.end()) {
    for (const auto& qid : it->second) {
      if (auto qit = quest_index_by_id_.find(qid);
          qit != quest_index_by_id_.end() &&
          seen.insert(quests_[qit->second].quest_id).second) {
        out.push_back(&quests_[qit->second]);
      }
    }
  }
  return out;
}

std::vector<const QuestSummary*> MessageContextIndex::QuestsForSprite(
    int sprite_id) const {
  std::vector<const QuestSummary*> out;
  if (sprite_id < 0) {
    return out;
  }
  std::unordered_set<std::string> npc_ids;
  for (const auto& [npc_id, spr_id] : npc_to_sprite_) {
    if (spr_id == sprite_id) {
      npc_ids.insert(npc_id);
    }
  }

  std::unordered_set<std::string> linked_quest_ids;
  for (const auto& npc_id : npc_ids) {
    if (auto it = npc_quest_ids_.find(npc_id); it != npc_quest_ids_.end()) {
      linked_quest_ids.insert(it->second.begin(), it->second.end());
    }
  }

  std::unordered_set<std::string> seen;
  for (const auto& quest : quests_) {
    bool match = linked_quest_ids.count(quest.quest_id) > 0;
    if (!match) {
      for (const auto& stage : quest.stages) {
        if (stage.sprite_id == sprite_id ||
            (!stage.npc_id.empty() && npc_ids.count(stage.npc_id) > 0)) {
          match = true;
          break;
        }
      }
    }
    if (match && seen.insert(quest.quest_id).second) {
      out.push_back(&quest);
    }
  }
  return out;
}

std::string MessageContextIndex::SearchableSummaryFor(int message_id) const {
  if (auto it = searchable_summary_cache_.find(message_id);
      it != searchable_summary_cache_.end()) {
    return it->second;
  }
  std::vector<std::string> parts;
  auto add_non_empty = [&](std::string_view s) {
    if (!s.empty()) {
      parts.emplace_back(s);
    }
  };

  for (const auto* ref : ReferencesFor(message_id)) {
    add_non_empty(ref->routine);
    add_non_empty(ref->detail);
    add_non_empty(ref->comment);
    if (ref->sprite_id >= 0) {
      parts.push_back(absl::StrFormat("$%02X", ref->sprite_id & 0xFF));
      add_non_empty(ref->sprite_expr);
      add_non_empty(zelda3::GetSpriteLabel(ref->sprite_id));
    }
    add_non_empty(ref->npc_id);
    add_non_empty(ref->npc_label);
    add_non_empty(ref->npc_role);
    add_non_empty(ref->trade_step_label);
    add_non_empty(ref->quest_id);
    add_non_empty(ref->quest_label);
    add_non_empty(ref->quest_category);
    add_non_empty(ref->stage_label);
    for (const auto& item : ref->required_items) {
      add_non_empty(item);
    }
    add_non_empty(ref->event_id);
    add_non_empty(ref->event_name);
    for (const auto& script : ref->scripts) {
      add_non_empty(script);
    }
    for (const auto& gate : ref->gates) {
      add_non_empty(gate);
    }
    auto add_area = [&](int area) {
      parts.push_back(absl::StrFormat("$%02X", area & 0xFF));
      add_non_empty(zelda3::GetOverworldMapLabel(area));
    };
    auto add_room = [&](int room) {
      parts.push_back(absl::StrFormat("$%03X", room & 0xFFF));
      add_non_empty(zelda3::GetRoomLabel(room));
    };
    for (int area : ref->overworld_areas) {
      add_area(area);
    }
    for (int room : ref->rooms) {
      add_room(room);
    }
    if (ref->kind == MessageRefKind::kSign) {
      for (int area : ref->indices) {
        add_area(area);
      }
    } else if (ref->kind == MessageRefKind::kTelepathy) {
      for (int room : ref->indices) {
        add_room(room);
      }
    }
  }

  if (const auto* reg = RegistryEntryFor(message_id)) {
    add_non_empty(reg->owner);
    add_non_empty(reg->status);
    add_non_empty(reg->purpose);
  }

  std::string summary = absl::StrJoin(parts, " ");
  searchable_summary_cache_.emplace(message_id, summary);
  return summary;
}

bool MessageContextIndex::HasSpriteOrNpcRef(int message_id) const {
  auto [begin, end] = by_id_.equal_range(message_id);
  for (auto it = begin; it != end; ++it) {
    const auto& ref = refs_[it->second];
    if (ref.kind == MessageRefKind::kSprite ||
        ref.kind == MessageRefKind::kNpcRoster || ref.sprite_id >= 0 ||
        !ref.npc_id.empty()) {
      return true;
    }
  }
  return false;
}

bool MessageContextIndex::HasQuestOrStoryRef(int message_id) const {
  auto [begin, end] = by_id_.equal_range(message_id);
  for (auto it = begin; it != end; ++it) {
    const auto& ref = refs_[it->second];
    if (ref.kind == MessageRefKind::kQuest ||
        ref.kind == MessageRefKind::kStoryEvent) {
      return true;
    }
  }
  return false;
}

bool MessageContextIndex::HasAnyRef(int message_id) const {
  return by_id_.find(message_id) != by_id_.end();
}

bool MessageContextIndex::IsRegistryPlaceholder(int message_id) const {
  const auto* reg = RegistryEntryFor(message_id);
  return reg != nullptr && reg->IsPlaceholderStatus();
}

void MessageContextIndex::AddAsmSources(
    const std::vector<AsmSourceFile>& files) {
  std::map<std::string, MacroDef> macros;
  std::map<std::string, std::set<std::string>> labels;
  std::map<std::string, std::set<std::string>> defines;
  std::vector<ParsedFile> parsed;
  parsed.reserve(files.size());
  for (const auto& file : files) {
    parsed.push_back(ParseFile(file, macros, labels, defines));
  }

  // A name defined with two different values is ambiguous across files.
  Symbols symbols;
  for (auto& [name, values] : labels) {
    if (values.size() == 1)
      symbols.labels.emplace(name, *values.begin());
  }
  for (auto& [name, values] : defines) {
    if (values.size() == 1)
      symbols.defines.emplace(name, *values.begin());
  }

  Analyzer analyzer(symbols, macros, max_message_id_);
  std::vector<MessageReference> found;
  for (const auto& file : parsed) {
    analyzer.Run(file, found);
  }
  for (auto& ref : found)
    Add(std::move(ref));
  file_count_ += files.size();
}

void MessageContextIndex::AddRomTables(
    const uint8_t* data, size_t size,
    const std::vector<MessageRomTableSpec>& tables) {
  if (data == nullptr)
    return;
  for (const auto& table : tables) {
    const size_t end = static_cast<size_t>(table.pc_offset) +
                       static_cast<size_t>(table.count) * 2;
    if (table.count <= 0 || end > size)
      continue;
    std::map<int, std::vector<int>> by_message;
    for (int index = 0; index < table.count; ++index) {
      const size_t offset = table.pc_offset + static_cast<size_t>(index) * 2;
      const int id = data[offset] | (data[offset + 1] << 8);
      if (id >= 0x8000 || id > max_message_id_)
        continue;
      by_message[id].push_back(table.index_base + index);
    }
    for (auto& [id, indices] : by_message) {
      MessageReference ref;
      ref.message_id = id;
      ref.kind = table.kind;
      ref.file = table.name;
      ref.rom_offset = table.pc_offset;
      ref.detail = table.name;
      ref.indices = std::move(indices);
      Add(std::move(ref));
    }
  }
}

std::vector<const MessageReference*> MessageContextIndex::ReferencesFor(
    int message_id) const {
  std::vector<const MessageReference*> out;
  auto [begin, end] = by_id_.equal_range(message_id);
  for (auto it = begin; it != end; ++it) {
    out.push_back(&refs_[it->second]);
  }
  // Calls and code first, then tables, defines and ROM tables.
  std::stable_sort(out.begin(), out.end(),
                   [](const MessageReference* a, const MessageReference* b) {
                     if (a->kind != b->kind)
                       return a->kind < b->kind;
                     if (a->file != b->file)
                       return a->file < b->file;
                     return a->line < b->line;
                   });
  return out;
}

std::vector<AsmSourceFile> CollectAsmSources(const fs::path& root) {
  constexpr uintmax_t kMaxFileBytes = 4u << 20;
  constexpr uintmax_t kMaxTotalBytes = 64u << 20;
  std::vector<AsmSourceFile> files;
  std::error_code error;
  if (!fs::is_directory(root, error))
    return files;
  uintmax_t total = 0;
  fs::recursive_directory_iterator it(
      root, fs::directory_options::skip_permission_denied, error);
  for (; !error && it != fs::recursive_directory_iterator();
       it.increment(error)) {
    const fs::path& path = it->path();
    const std::string name = path.filename().string();
    if (it->is_directory(error)) {
      if (name.empty() || name[0] == '.' || name == "build" ||
          name == "node_modules") {
        it.disable_recursion_pending();
      }
      continue;
    }
    if (Lower(path.extension().string()) != ".asm")
      continue;
    const uintmax_t bytes = it->file_size(error);
    if (error || bytes > kMaxFileBytes || total + bytes > kMaxTotalBytes) {
      error.clear();
      continue;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open())
      continue;
    AsmSourceFile file;
    file.path = fs::relative(path, root, error).generic_string();
    if (error) {
      error.clear();
      file.path = path.generic_string();
    }
    file.text.assign(std::istreambuf_iterator<char>(input),
                     std::istreambuf_iterator<char>());
    total += bytes;
    files.push_back(std::move(file));
  }
  std::sort(files.begin(), files.end(),
            [](const AsmSourceFile& a, const AsmSourceFile& b) {
              return a.path < b.path;
            });
  return files;
}

absl::StatusOr<std::map<int, std::string>> ParseMessageNotes(
    std::string_view json_text) {
  nlohmann::json json =
      nlohmann::json::parse(json_text.begin(), json_text.end(), nullptr,
                            /*allow_exceptions=*/false);
  if (json.is_discarded() || !json.is_object()) {
    return absl::InvalidArgumentError(
        "message_notes.json is not a JSON object");
  }
  std::map<int, std::string> notes;
  if (!json.contains("notes"))
    return notes;
  const auto& entries = json["notes"];
  if (!entries.is_object()) {
    return absl::InvalidArgumentError(
        "message_notes.json \"notes\" must be an object");
  }
  for (const auto& [key, value] : entries.items()) {
    std::string_view id_text = key;
    if (id_text.rfind("0x", 0) == 0 || id_text.rfind("0X", 0) == 0) {
      id_text.remove_prefix(2);
    } else if (!id_text.empty() && id_text[0] == '$') {
      id_text.remove_prefix(1);
    }
    const std::string digits(id_text);
    char* end = nullptr;
    const long id = std::strtol(digits.c_str(), &end, 16);
    if (digits.empty() || end == nullptr || *end != '\0' || id < 0 ||
        !value.is_string()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "message_notes.json has a bad entry \"%s\"; keys are hex IDs such "
          "as \"0x00AD\" and values are text",
          key));
    }
    if (!value.get<std::string>().empty()) {
      notes[static_cast<int>(id)] = value.get<std::string>();
    }
  }
  return notes;
}

std::string SerializeMessageNotes(const std::map<int, std::string>& notes) {
  nlohmann::ordered_json json;
  json["format"] = "yaze-message-notes";
  json["version"] = 1;
  json["notes"] = nlohmann::ordered_json::object();
  for (const auto& [id, text] : notes) {
    if (text.empty())
      continue;
    json["notes"][absl::StrFormat("0x%04X", id)] = text;
  }
  return json.dump(2) + "\n";
}

absl::StatusOr<std::map<int, std::string>> LoadMessageNotesFile(
    const std::filesystem::path& path) {
  std::error_code error;
  if (!std::filesystem::exists(path, error)) {
    return std::map<int, std::string>{};
  }
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return absl::PermissionDeniedError(
        absl::StrFormat("Cannot read %s", path.string()));
  }
  const std::string text((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
  auto notes = ParseMessageNotes(text);
  if (!notes.ok()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s: %s", path.filename().string(), notes.status().message()));
  }
  return notes;
}

absl::Status SaveMessageNotesFile(const std::filesystem::path& path,
                                  const std::map<int, std::string>& notes) {
  std::error_code error;
  std::filesystem::path temp = path;
  temp += ".tmp";
  {
    std::ofstream output(temp, std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Cannot write %s", temp.string()));
    }
    output << SerializeMessageNotes(notes);
    output.flush();
    if (!output.good()) {
      output.close();
      std::filesystem::remove(temp, error);
      return absl::DataLossError(
          absl::StrFormat("Cannot finish writing %s", temp.string()));
    }
  }
  std::filesystem::rename(temp, path, error);
  if (error) {
    std::error_code ignored;
    std::filesystem::remove(temp, ignored);
    return absl::PermissionDeniedError(absl::StrFormat(
        "Cannot replace %s: %s", path.string(), error.message()));
  }
  return absl::OkStatus();
}

}  // namespace yaze::editor
