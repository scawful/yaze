#include "zelda3/sprite/sprite_state_graph.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <utility>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "zelda3/sprite/sprite_capabilities.h"

namespace yaze::zelda3 {
namespace {

std::string Lower(std::string_view text) {
  return absl::AsciiStrToLower(text);
}

std::string_view Trim(std::string_view text) {
  return absl::StripAsciiWhitespace(text);
}

std::pair<std::string_view, std::string_view> SplitComment(
    std::string_view line) {
  char quote = 0;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (quote != 0) {
      if (c == quote) {
        quote = 0;
      }
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == ';') {
      return {line.substr(0, i), Trim(line.substr(i + 1))};
    }
  }
  return {line, std::string_view{}};
}

std::vector<std::string_view> SplitStatements(std::string_view code) {
  std::vector<std::string_view> parts;
  char quote = 0;
  size_t start = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    const char c = code[i];
    if (quote != 0) {
      if (c == quote) {
        quote = 0;
      }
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

bool IsIdentChar(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
}

std::optional<int> ParseAsmNumber(std::string_view raw) {
  raw = Trim(raw);
  if (!raw.empty() && raw.front() == '#') {
    raw.remove_prefix(1);
    raw = Trim(raw);
  }
  if (raw.empty()) {
    return std::nullopt;
  }
  int base = 10;
  if (raw.front() == '$') {
    base = 16;
    raw.remove_prefix(1);
  } else if (raw.size() >= 2 && raw[0] == '0' &&
             (raw[1] == 'x' || raw[1] == 'X')) {
    base = 16;
    raw.remove_prefix(2);
  } else if (raw.front() == '%') {
    base = 2;
    raw.remove_prefix(1);
  }
  if (raw.empty()) {
    return std::nullopt;
  }
  const std::string digits(raw);
  char* end = nullptr;
  const long val = std::strtol(digits.c_str(), &end, base);
  if (end == nullptr || *end != '\0' || val < 0 || val > 0xFFFFFF) {
    return std::nullopt;
  }
  return static_cast<int>(val);
}

std::vector<std::string_view> SplitCommaArgs(std::string_view text) {
  std::vector<std::string_view> args;
  int depth = 0;
  size_t start = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '(') {
      ++depth;
    } else if (text[i] == ')') {
      --depth;
    } else if (text[i] == ',' && depth == 0) {
      args.push_back(Trim(text.substr(start, i - start)));
      start = i + 1;
    }
  }
  const auto tail = Trim(text.substr(start));
  if (!tail.empty()) {
    args.push_back(tail);
  }
  return args;
}

std::pair<std::string, std::string_view> SplitInstruction(
    std::string_view stmt) {
  stmt = Trim(stmt);
  size_t pos = 0;
  while (pos < stmt.size() &&
         std::isalpha(static_cast<unsigned char>(stmt[pos]))) {
    ++pos;
  }
  if (pos != 3) {
    return {{}, {}};
  }
  std::string mnemonic = absl::AsciiStrToUpper(stmt.substr(0, 3));
  if (pos < stmt.size() && stmt[pos] == '.') {
    if (pos + 1 < stmt.size() &&
        (stmt[pos + 1] == 'b' || stmt[pos + 1] == 'B' || stmt[pos + 1] == 'w' ||
         stmt[pos + 1] == 'W' || stmt[pos + 1] == 'l' ||
         stmt[pos + 1] == 'L')) {
      pos += 2;
    }
  }
  if (pos < stmt.size() &&
      !std::isspace(static_cast<unsigned char>(stmt[pos]))) {
    return {{}, {}};
  }
  return {mnemonic, Trim(stmt.substr(std::min(pos, stmt.size())))};
}

std::optional<std::string> ParseLabelDecl(std::string_view stmt) {
  stmt = Trim(stmt);
  if (stmt.empty() || stmt.front() == '%' || stmt.front() == '!' ||
      stmt.front() == ';' || stmt == "{" || stmt == "}" ||
      stmt.front() == '+' || stmt.front() == '-') {
    return std::nullopt;
  }
  // Explicit colon label: `Foo:` or `.sub:`
  if (stmt.back() == ':') {
    const std::string_view name = Trim(stmt.substr(0, stmt.size() - 1));
    if (!name.empty() && std::all_of(name.begin(), name.end(), IsIdentChar)) {
      return std::string(name);
    }
    return std::nullopt;
  }
  return std::nullopt;
}

struct ParsedLine {
  int line_number = 0;
  std::string raw;
  std::string code;
  std::vector<std::string> statements;
  int brace_depth_before = 0;
  int brace_depth_after = 0;
};

struct ParsedAsmDoc {
  std::string path;
  std::vector<ParsedLine> lines;
  // Map label name -> 0-based line index of label declaration.
  std::map<std::string, size_t> label_lines;
  // Also scoped ".local" label resolved per top-level label.
  std::map<std::string, size_t> qualified_label_lines;
};

ParsedAsmDoc ParseAsmDoc(const SpriteAsmSource& src) {
  ParsedAsmDoc doc;
  doc.path = src.path;
  std::istringstream stream(src.text);
  std::string raw_line;
  int line_no = 0;
  int brace_depth = 0;
  std::string current_top_label;

  while (std::getline(stream, raw_line)) {
    if (!raw_line.empty() && raw_line.back() == '\r') {
      raw_line.pop_back();
    }
    ++line_no;
    const auto [code_view, _comment] = SplitComment(raw_line);
    const std::string code(Trim(code_view));

    ParsedLine pl;
    pl.line_number = line_no;
    pl.raw = raw_line;
    pl.code = code;
    pl.brace_depth_before = brace_depth;

    for (char ch : code) {
      if (ch == '{') {
        ++brace_depth;
      } else if (ch == '}') {
        brace_depth = std::max(0, brace_depth - 1);
      }
    }
    pl.brace_depth_after = brace_depth;

    for (auto part : SplitStatements(code)) {
      if (!part.empty()) {
        pl.statements.emplace_back(part);
      }
    }

    // Detect single-statement label or bare label before `{`.
    if (pl.statements.size() == 1) {
      if (auto lbl = ParseLabelDecl(pl.statements[0])) {
        if (lbl->front() != '.') {
          current_top_label = *lbl;
          doc.label_lines.try_emplace(*lbl, doc.lines.size());
        } else if (!current_top_label.empty()) {
          doc.qualified_label_lines.try_emplace(current_top_label + *lbl,
                                                doc.lines.size());
        }
        doc.label_lines.try_emplace(*lbl, doc.lines.size());
      } else {
        const std::string_view token = pl.statements[0];
        if (!token.empty() && token != "{" && token != "}" &&
            token.find(' ') == std::string_view::npos &&
            token.find('\t') == std::string_view::npos &&
            token.front() != '%' && token.front() != '!' &&
            std::all_of(token.begin(), token.end(), IsIdentChar)) {
          // Bare identifier line (e.g., Asar label without `:` above `{`).
          const auto [mnem, _op] = SplitInstruction(token);
          if (mnem.empty()) {
            if (token.front() != '.') {
              current_top_label = std::string(token);
              doc.label_lines.try_emplace(current_top_label, doc.lines.size());
            } else if (!current_top_label.empty()) {
              doc.qualified_label_lines.try_emplace(
                  current_top_label + std::string(token), doc.lines.size());
            }
            doc.label_lines.try_emplace(std::string(token), doc.lines.size());
          }
        }
      }
    }

    doc.lines.push_back(std::move(pl));
  }
  return doc;
}

struct ExtractedJumpTable {
  std::string table_name;
  std::string dispatch_register = "SprAction";
  std::vector<std::string> state_labels;
  size_t source_line_idx = 0;
};

std::string ExtractDispatchRegisterFromLookback(const ParsedAsmDoc& doc,
                                                size_t call_line_idx) {
  const size_t min_idx = call_line_idx > 4 ? call_line_idx - 4 : 0;
  for (size_t i = call_line_idx + 1; i-- > min_idx;) {
    const auto& stmts = doc.lines[i].statements;
    for (size_t s = stmts.size(); s-- > 0;) {
      const auto [mnem, op] = SplitInstruction(stmts[s]);
      if (mnem == "LDA" && !op.empty() && op.front() != '#') {
        const auto args = SplitCommaArgs(op);
        if (!args.empty() && !args[0].empty()) {
          return std::string(args[0]);
        }
      }
    }
  }
  return "SprAction";
}

bool ParseDwTokens(std::string_view stmt, std::vector<std::string>* out) {
  const std::string_view trimmed = Trim(stmt);
  if (trimmed.size() < 3) {
    return false;
  }
  if ((trimmed[0] != 'd' && trimmed[0] != 'D') ||
      (trimmed[1] != 'w' && trimmed[1] != 'W') ||
      !std::isspace(static_cast<unsigned char>(trimmed[2]))) {
    return false;
  }
  const auto args = SplitCommaArgs(trimmed.substr(3));
  for (auto arg : args) {
    if (!arg.empty()) {
      out->emplace_back(arg);
    }
  }
  return !args.empty();
}

std::vector<ExtractedJumpTable> ExtractJumpTables(const ParsedAsmDoc& doc) {
  std::vector<ExtractedJumpTable> tables;
  std::string enclosing_top;

  for (size_t i = 0; i < doc.lines.size(); ++i) {
    const auto& pl = doc.lines[i];
    if (pl.statements.size() == 1) {
      if (auto lbl = ParseLabelDecl(pl.statements[0]);
          lbl && lbl->front() != '.') {
        enclosing_top = *lbl;
      }
    }

    // Form 1: Multi-line or single-line %SpriteJumpTable(...) / %JumpTable(...)
    if (pl.code.find("%SpriteJumpTable") != std::string::npos ||
        pl.code.find("%JumpTable") != std::string::npos) {
      const bool is_generic =
          pl.code.find("%JumpTable(") != std::string::npos &&
          pl.code.find("%SpriteJumpTable") == std::string::npos;
      std::string joined;
      size_t j = i;
      int paren = 0;
      bool started = false;
      for (; j < doc.lines.size(); ++j) {
        if (!joined.empty()) {
          joined.push_back(' ');
        }
        joined += doc.lines[j].code;
        for (char c : doc.lines[j].code) {
          if (c == '(') {
            ++paren;
            started = true;
          } else if (c == ')') {
            --paren;
          }
        }
        if (started && paren <= 0) {
          break;
        }
      }
      const size_t open = joined.find('(');
      const size_t close = joined.rfind(')');
      if (open != std::string::npos && close != std::string::npos &&
          close > open) {
        const auto args = SplitCommaArgs(
            std::string_view(joined).substr(open + 1, close - open - 1));
        if (!args.empty()) {
          ExtractedJumpTable jt;
          jt.table_name = enclosing_top.empty() ? "JumpTable" : enclosing_top;
          jt.source_line_idx = i;
          size_t label_start = 0;
          if (is_generic && args.size() >= 2) {
            const auto reg_args = SplitCommaArgs(args[0]);
            jt.dispatch_register =
                reg_args.empty() ? "SprAction" : std::string(reg_args[0]);
            label_start = 1;
          } else {
            jt.dispatch_register = "SprAction";
          }
          for (size_t a = label_start; a < args.size(); ++a) {
            jt.state_labels.emplace_back(args[a]);
          }
          if (!jt.state_labels.empty()) {
            tables.push_back(std::move(jt));
          }
        }
      }
      i = j;
      continue;
    }

    // Form 2: JSL JumpTableLocal / JSR JumpTableLocal followed by `dw ...`
    for (size_t s = 0; s < pl.statements.size(); ++s) {
      const auto [mnem, op] = SplitInstruction(pl.statements[s]);
      if ((mnem == "JSL" || mnem == "JSR") &&
          Lower(Trim(op)) == "jumptablelocal") {
        ExtractedJumpTable jt;
        jt.table_name =
            enclosing_top.empty() ? "JumpTableLocal" : enclosing_top;
        jt.dispatch_register = ExtractDispatchRegisterFromLookback(doc, i);
        jt.source_line_idx = i;

        // Remaining statements on same line + following lines with `dw`.
        for (size_t rs = s + 1; rs < pl.statements.size(); ++rs) {
          ParseDwTokens(pl.statements[rs], &jt.state_labels);
        }
        for (size_t k = i + 1; k < doc.lines.size(); ++k) {
          const auto& next = doc.lines[k];
          if (next.statements.empty()) {
            continue;
          }
          bool any_dw = false;
          for (const auto& nstmt : next.statements) {
            if (ParseDwTokens(nstmt, &jt.state_labels)) {
              any_dw = true;
            } else {
              any_dw = false;
              break;
            }
          }
          if (!any_dw) {
            break;
          }
        }
        if (!jt.state_labels.empty()) {
          tables.push_back(std::move(jt));
        }
      }

      // Form 3: JSR (.table, X) / JMP (.table, X)
      if ((mnem == "JSR" || mnem == "JMP") && !op.empty() &&
          op.front() == '(') {
        const size_t close = op.find(')');
        if (close != std::string_view::npos) {
          const auto args = SplitCommaArgs(op.substr(1, close - 1));
          if (args.size() == 2 && Lower(args[1]) == "x") {
            const std::string tbl_name(args[0]);
            std::optional<size_t> tbl_line;
            if (!enclosing_top.empty() && tbl_name.front() == '.') {
              auto qit =
                  doc.qualified_label_lines.find(enclosing_top + tbl_name);
              if (qit != doc.qualified_label_lines.end()) {
                tbl_line = qit->second;
              }
            }
            if (!tbl_line.has_value()) {
              auto it = doc.label_lines.find(tbl_name);
              if (it != doc.label_lines.end()) {
                tbl_line = it->second;
              }
            }
            if (tbl_line.has_value()) {
              ExtractedJumpTable jt;
              jt.table_name = tbl_name;
              jt.dispatch_register =
                  ExtractDispatchRegisterFromLookback(doc, i);
              jt.source_line_idx = *tbl_line;
              for (size_t k = *tbl_line + 1; k < doc.lines.size(); ++k) {
                const auto& next = doc.lines[k];
                if (next.statements.empty()) {
                  continue;
                }
                bool any_dw = false;
                for (const auto& nstmt : next.statements) {
                  if (ParseDwTokens(nstmt, &jt.state_labels)) {
                    any_dw = true;
                  } else {
                    any_dw = false;
                    break;
                  }
                }
                if (!any_dw) {
                  break;
                }
              }
              if (!jt.state_labels.empty()) {
                tables.push_back(std::move(jt));
              }
            }
          }
        }
      }
    }
  }
  return tables;
}

std::pair<size_t, size_t> FindRoutineSpan(
    const ParsedAsmDoc& doc, size_t label_idx,
    const std::set<std::string>& stop_labels) {
  if (label_idx >= doc.lines.size()) {
    return {0, 0};
  }
  const int base_depth = doc.lines[label_idx].brace_depth_before;
  bool opened_brace = doc.lines[label_idx].brace_depth_after > base_depth;

  size_t end_idx = label_idx;
  for (size_t i = label_idx + 1; i < doc.lines.size(); ++i) {
    const auto& pl = doc.lines[i];
    if (!opened_brace && pl.code == "{") {
      opened_brace = true;
      end_idx = i;
      continue;
    }
    if (opened_brace) {
      end_idx = i;
      if (pl.brace_depth_after <= base_depth &&
          pl.code.find('}') != std::string::npos) {
        break;
      }
      continue;
    }
    // Unbraced routine: stop at the closing brace of an enclosing block,
    // or at the next top-level label or known state label.
    if (pl.brace_depth_after < base_depth) {
      break;
    }
    if (pl.statements.size() == 1) {
      if (auto lbl = ParseLabelDecl(pl.statements[0])) {
        if (lbl->front() != '.' || stop_labels.count(*lbl) != 0) {
          break;
        }
      }
    }
    end_idx = i;
  }
  return {label_idx, end_idx};
}

bool MatchesActionReg(std::string_view operand,
                      std::string_view dispatch_register) {
  const auto args = SplitCommaArgs(operand);
  if (args.empty()) {
    return false;
  }
  const std::string reg = Lower(args[0]);
  const std::string disp = Lower(dispatch_register);
  if (reg == "spraction" || reg == "$0d80" || reg == "$7e0d80") {
    return true;
  }
  return !disp.empty() && reg == disp;
}

void AppendUniqueInt(std::vector<int>& vec, int val) {
  if (std::find(vec.begin(), vec.end(), val) == vec.end()) {
    vec.push_back(val);
  }
}

void AppendUniqueBadge(std::vector<std::string>& vec,
                       const std::string& badge) {
  if (std::find(vec.begin(), vec.end(), badge) == vec.end()) {
    vec.push_back(badge);
  }
}

std::optional<std::pair<std::string, std::vector<std::string>>> ParseMacroCall(
    std::string_view stmt) {
  stmt = Trim(stmt);
  if (stmt.size() < 2 || stmt.front() != '%') {
    return std::nullopt;
  }
  const size_t open = stmt.find('(');
  const size_t close = stmt.rfind(')');
  if (open == std::string_view::npos || close == std::string_view::npos ||
      close < open) {
    return std::make_pair(std::string(Trim(stmt.substr(1))),
                          std::vector<std::string>{});
  }
  std::string name(Trim(stmt.substr(1, open - 1)));
  std::vector<std::string> args;
  for (auto a : SplitCommaArgs(stmt.substr(open + 1, close - open - 1))) {
    args.emplace_back(a);
  }
  return std::make_pair(std::move(name), std::move(args));
}

std::optional<int> ResolveHelperTargetState(
    const ParsedAsmDoc& doc, const std::string& helper_label,
    std::string_view dispatch_register,
    const std::set<std::string>& stop_labels) {
  auto it = doc.label_lines.find(helper_label);
  if (it == doc.label_lines.end()) {
    return std::nullopt;
  }
  const auto [start_idx, end_idx] =
      FindRoutineSpan(doc, it->second, stop_labels);
  std::optional<int> imm_a;
  for (size_t i = start_idx; i <= end_idx && i < doc.lines.size(); ++i) {
    for (const auto& stmt : doc.lines[i].statements) {
      if (auto macro = ParseMacroCall(stmt)) {
        const std::string mlower = Lower(macro->first);
        if ((mlower == "gotoaction" || mlower == "setaction") &&
            !macro->second.empty()) {
          if (auto target = ParseAsmNumber(macro->second[0])) {
            return target;
          }
        }
      }
      const auto [mnem, op] = SplitInstruction(stmt);
      if (mnem == "LDA") {
        if (!op.empty() && op.front() == '#') {
          imm_a = ParseAsmNumber(op);
        } else {
          imm_a.reset();
        }
      } else if (mnem == "STA" && MatchesActionReg(op, dispatch_register)) {
        if (imm_a.has_value()) {
          return imm_a;
        }
      } else if (mnem == "STZ" && MatchesActionReg(op, dispatch_register)) {
        return 0;
      }
    }
  }
  return std::nullopt;
}

}  // namespace

const SpriteStateNode* SpriteStateGraph::FindNode(int state_index) const {
  for (const auto& node : nodes) {
    if (node.state_index == state_index) {
      return &node;
    }
  }
  return nullptr;
}

void ComputeStateGraphLayout(SpriteStateGraph& graph) {
  if (graph.nodes.empty()) {
    return;
  }
  std::map<int, int> index_to_pos;
  for (size_t i = 0; i < graph.nodes.size(); ++i) {
    index_to_pos[graph.nodes[i].state_index] = static_cast<int>(i);
  }

  std::vector<std::vector<int>> adj(graph.nodes.size());
  for (auto& edge : graph.edges) {
    edge.is_self_loop = (edge.from_state == edge.to_state);
    auto u_it = index_to_pos.find(edge.from_state);
    auto v_it = index_to_pos.find(edge.to_state);
    if (u_it != index_to_pos.end() && v_it != index_to_pos.end() &&
        u_it->second != v_it->second) {
      adj[static_cast<size_t>(u_it->second)].push_back(v_it->second);
    }
  }

  std::vector<int> layer(graph.nodes.size(), -1);
  for (size_t start = 0; start < graph.nodes.size(); ++start) {
    if (layer[start] >= 0) {
      continue;
    }
    const int base_layer =
        start == 0 ? 0 : (*std::max_element(layer.begin(), layer.end()) + 1);
    std::queue<size_t> q;
    layer[start] = base_layer;
    q.push(start);
    while (!q.empty()) {
      const size_t u = q.front();
      q.pop();
      for (int v_idx : adj[u]) {
        const size_t v = static_cast<size_t>(v_idx);
        if (layer[v] < 0) {
          layer[v] = layer[u] + 1;
          q.push(v);
        }
      }
    }
  }

  std::map<int, std::vector<size_t>> by_layer;
  for (size_t i = 0; i < graph.nodes.size(); ++i) {
    by_layer[layer[i]].push_back(i);
  }

  constexpr float kLayerPitchX = 270.0f;
  constexpr float kRowPitchY = 135.0f;
  for (const auto& [lyr, indices] : by_layer) {
    const float total_h =
        static_cast<float>(std::max<size_t>(1, indices.size()) - 1) *
        kRowPitchY;
    for (size_t row = 0; row < indices.size(); ++row) {
      auto& node = graph.nodes[indices[row]];
      node.pos_x = static_cast<float>(lyr) * kLayerPitchX;
      node.pos_y = static_cast<float>(row) * kRowPitchY - total_h * 0.5f;
    }
  }

  for (auto& edge : graph.edges) {
    auto u_it = index_to_pos.find(edge.from_state);
    auto v_it = index_to_pos.find(edge.to_state);
    if (u_it != index_to_pos.end() && v_it != index_to_pos.end()) {
      edge.is_back_edge =
          !edge.is_self_loop && (layer[static_cast<size_t>(v_it->second)] <=
                                 layer[static_cast<size_t>(u_it->second)]);
    }
  }
}

SpriteStateGraph ParseSpriteStateGraphFromSources(
    int sprite_id, const std::vector<SpriteAsmSource>& sources) {
  SpriteStateGraph graph;
  graph.sprite_id = sprite_id;

  std::vector<ParsedAsmDoc> docs;
  docs.reserve(sources.size());
  for (const auto& src : sources) {
    graph.scanned_files.push_back(src.path);
    docs.push_back(ParseAsmDoc(src));
  }

  for (const auto& doc : docs) {
    const auto tables = ExtractJumpTables(doc);
    if (tables.empty()) {
      continue;
    }
    const auto& primary = tables.front();
    graph.dispatch_register = primary.dispatch_register;
    if (tables.size() > 1) {
      graph.warnings.push_back(
          absl::StrFormat("%s has %zu jump tables; showing primary table (%s)",
                          doc.path, tables.size(), primary.table_name));
    }

    std::set<std::string> state_label_set(primary.state_labels.begin(),
                                          primary.state_labels.end());
    std::map<std::string, int> label_to_state;
    for (size_t s = 0; s < primary.state_labels.size(); ++s) {
      label_to_state.try_emplace(primary.state_labels[s], static_cast<int>(s));
    }

    for (size_t s = 0; s < primary.state_labels.size(); ++s) {
      SpriteStateNode node;
      node.state_index = static_cast<int>(s);
      node.label = primary.state_labels[s];
      node.table_name = primary.table_name;
      node.source_file = doc.path;

      auto lbl_it = doc.label_lines.find(node.label);
      if (lbl_it == doc.label_lines.end()) {
        node.asm_snippet = "; Label definition not found in scanned file.";
        graph.nodes.push_back(std::move(node));
        continue;
      }

      const auto [start_idx, end_idx] =
          FindRoutineSpan(doc, lbl_it->second, state_label_set);
      node.start_line = doc.lines[start_idx].line_number;
      node.end_line = doc.lines[end_idx].line_number;

      std::ostringstream snippet;
      std::optional<int> last_imm_a;
      std::optional<int> last_imm_y;

      for (size_t li = start_idx; li <= end_idx && li < doc.lines.size();
           ++li) {
        const auto& pl = doc.lines[li];
        if (li > start_idx) {
          snippet << '\n';
        }
        snippet << pl.raw;

        const std::string lower_line = Lower(pl.code);
        if (absl::StrContains(lower_line, "sprite_move") ||
            absl::StrContains(lower_line, "%movetowardplayer")) {
          AppendUniqueBadge(node.helper_badges, "Sprite_Move");
        }
        if (absl::StrContains(lower_line, "sprite_playercantpassthrough") ||
            absl::StrContains(lower_line, "%playercantpassthrough")) {
          AppendUniqueBadge(node.helper_badges, "Sprite_PlayerCantPassThrough");
        }
        if (absl::StrContains(lower_line, "sprite_drawmultiple") ||
            absl::StrContains(lower_line, "spritedraw_tabulated")) {
          AppendUniqueBadge(node.helper_badges, "Sprite_DrawMultiple");
        }
        if (absl::StrContains(lower_line, "sprite_checkdamagetoplayer") ||
            absl::StrContains(lower_line, "sprite_attemptdamagetoplayer") ||
            absl::StrContains(lower_line, "%dodamagetoplayer")) {
          AppendUniqueBadge(node.helper_badges, "Sprite_CheckDamageToPlayer");
        }
        if (absl::StrContains(lower_line, "sprtimera") ||
            absl::StrContains(lower_line, "$0df0")) {
          AppendUniqueBadge(node.helper_badges, "SprTimerA");
        }

        for (const auto& stmt : pl.statements) {
          if (auto macro = ParseMacroCall(stmt)) {
            const std::string mlower = Lower(macro->first);
            if (mlower == "showsolicitedmessage" ||
                mlower == "showunconditionalmessage" ||
                mlower == "showmessageoncontact") {
              if (!macro->second.empty()) {
                if (auto msg = ParseAsmNumber(macro->second[0]);
                    msg && *msg <= 0xFFFF) {
                  AppendUniqueInt(node.message_ids, *msg);
                }
              }
            } else if ((mlower == "playanimation" ||
                        mlower == "playanimbackwards") &&
                       macro->second.size() >= 3) {
              const auto f0 = ParseAsmNumber(macro->second[0]);
              const auto f1 = ParseAsmNumber(macro->second[1]);
              const auto f2 = ParseAsmNumber(macro->second[2]);
              if (f0 && f1 && f2) {
                node.animations.push_back({*f0, *f1, *f2});
              }
            } else if ((mlower == "gotoaction" || mlower == "setaction") &&
                       !macro->second.empty()) {
              if (auto target = ParseAsmNumber(macro->second[0])) {
                if (*target >= 0 &&
                    *target < static_cast<int>(primary.state_labels.size())) {
                  graph.edges.push_back(
                      {node.state_index, *target,
                       absl::StrFormat("GotoAction(%d)", *target),
                       pl.line_number});
                }
              }
            }
            last_imm_a.reset();
            last_imm_y.reset();
            continue;
          }

          const auto [mnem, op] = SplitInstruction(stmt);
          if (mnem.empty()) {
            continue;
          }
          if (mnem == "LDA") {
            if (!op.empty() && op.front() == '#') {
              last_imm_a = ParseAsmNumber(op);
            } else {
              last_imm_a.reset();
            }
          } else if (mnem == "LDY") {
            if (!op.empty() && op.front() == '#') {
              last_imm_y = ParseAsmNumber(op);
            } else {
              last_imm_y.reset();
            }
          } else if (mnem == "STA" &&
                     MatchesActionReg(op, primary.dispatch_register)) {
            if (last_imm_a.has_value() && *last_imm_a >= 0 &&
                *last_imm_a < static_cast<int>(primary.state_labels.size())) {
              graph.edges.push_back(
                  {node.state_index, *last_imm_a,
                   absl::StrFormat("STA %s #$%02X", primary.dispatch_register,
                                   *last_imm_a),
                   pl.line_number});
            }
          } else if (mnem == "STZ" &&
                     MatchesActionReg(op, primary.dispatch_register)) {
            if (!primary.state_labels.empty()) {
              graph.edges.push_back(
                  {node.state_index, 0,
                   absl::StrCat("STZ ", primary.dispatch_register),
                   pl.line_number});
            }
          } else if (mnem == "INC" &&
                     MatchesActionReg(op, primary.dispatch_register)) {
            const int next_state = node.state_index + 1;
            if (next_state < static_cast<int>(primary.state_labels.size())) {
              graph.edges.push_back(
                  {node.state_index, next_state,
                   absl::StrCat("INC ", primary.dispatch_register),
                   pl.line_number});
            }
          } else if (mnem == "DEC" &&
                     MatchesActionReg(op, primary.dispatch_register)) {
            const int prev_state = node.state_index - 1;
            if (prev_state >= 0) {
              graph.edges.push_back(
                  {node.state_index, prev_state,
                   absl::StrCat("DEC ", primary.dispatch_register),
                   pl.line_number});
            }
          } else if (mnem == "JSL" || mnem == "JSR") {
            const std::string target_lower = Lower(Trim(op));
            if (absl::StrContains(target_lower,
                                  "sprite_showsolicitedmessage") ||
                absl::StrContains(target_lower,
                                  "sprite_showmessageunconditional") ||
                absl::StrContains(target_lower,
                                  "sprite_showmessageoncontact")) {
              if (last_imm_a.has_value()) {
                int msg_id = *last_imm_a;
                if (msg_id <= 0xFF && last_imm_y.has_value()) {
                  msg_id = ((*last_imm_y & 0xFF) << 8) | (msg_id & 0xFF);
                }
                if (msg_id >= 0 && msg_id <= 0xFFFF) {
                  AppendUniqueInt(node.message_ids, msg_id);
                }
              }
            } else if (mnem == "JSR") {
              const std::string target_name(Trim(op));
              if (auto resolved = ResolveHelperTargetState(
                      doc, target_name, primary.dispatch_register,
                      state_label_set)) {
                if (*resolved >= 0 &&
                    *resolved < static_cast<int>(primary.state_labels.size())) {
                  graph.edges.push_back({node.state_index, *resolved,
                                         absl::StrCat("JSR ", target_name),
                                         pl.line_number});
                }
              }
            }
            last_imm_a.reset();
            last_imm_y.reset();
          } else if (mnem == "JMP" || mnem == "BRA" || mnem == "BRL") {
            const std::string target_name(Trim(op));
            auto st_it = label_to_state.find(target_name);
            if (st_it != label_to_state.end()) {
              graph.edges.push_back({node.state_index, st_it->second,
                                     absl::StrCat(mnem, " ", target_name),
                                     pl.line_number});
            } else if (auto resolved = ResolveHelperTargetState(
                           doc, target_name, primary.dispatch_register,
                           state_label_set)) {
              if (*resolved >= 0 &&
                  *resolved < static_cast<int>(primary.state_labels.size())) {
                graph.edges.push_back({node.state_index, *resolved,
                                       absl::StrCat(mnem, " ", target_name),
                                       pl.line_number});
              }
            }
          } else if (mnem == "PLA" || mnem == "TXA" || mnem == "TYA" ||
                     mnem == "XBA" || mnem == "TDC") {
            last_imm_a.reset();
          }
        }
      }

      node.asm_snippet = snippet.str();
      graph.nodes.push_back(std::move(node));
    }

    // Deduplicate identical edges while keeping distinct trigger labels.
    std::vector<SpriteStateTransition> deduped;
    for (const auto& edge : graph.edges) {
      const bool dup = std::any_of(
          deduped.begin(), deduped.end(), [&](const SpriteStateTransition& e) {
            return e.from_state == edge.from_state &&
                   e.to_state == edge.to_state &&
                   e.trigger_label == edge.trigger_label;
          });
      if (!dup) {
        deduped.push_back(edge);
      }
    }
    graph.edges = std::move(deduped);
    ComputeStateGraphLayout(graph);
    break;
  }

  return graph;
}

SpriteStateGraph LoadSpriteStateGraphForEntry(
    const SpriteDirectoryEntry& entry,
    const std::filesystem::path& source_root) {
  std::vector<SpriteAsmSource> sources;
  std::vector<std::string> unreadable;
  if (!source_root.empty()) {
    for (const auto& rel : entry.source_paths) {
      auto text = ReadContiguousSpriteAsmFile(source_root, rel);
      if (text.ok()) {
        sources.push_back({rel, std::move(*text)});
      } else {
        unreadable.push_back(rel);
      }
    }
  }
  SpriteStateGraph graph = ParseSpriteStateGraphFromSources(entry.id, sources);
  graph.unreadable_files = std::move(unreadable);
  return graph;
}

}  // namespace yaze::zelda3
