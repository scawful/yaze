#!/usr/bin/env python3
"""Fast UI/UX mechanical pre-commit and diff gate for YAZE editor code.

Complements scripts/agents/imgui-literal-audit.sh (repo-wide textual budgets)
by enforcing high-signal UI/UX rules on added/modified lines in --staged and
--diff-base modes, or auditing the full src/app/editor tree with --all.

Rules enforced under src/app/editor/:
  1. clipped-icon-button:
     ImGui::SmallButton(ICON_MD_...) with only an icon (and optional ##id)
     -> use gui::CenteredIconButton or gui::SmallIconButton.
  2. hardcoded-color-literal:
     IM_COL32(, ImGui::PushStyleColor(, or hardcoded ImVec4( color literals
     -> use ThemeManager / gui::StyleColorGuard / gui::Get*Color()
     (allows ImVec4(0, 0, 0, 0) transparent and // yaze-lint: allow-color).
  3. unguarded-hover-tooltip:
     ImGui::BeginTooltip() under overworld/graphics/sprite/dungeon/planning/
     oracle without a preceding ~15-line guard (ShouldShowHoverTooltip,
     show_hover, show_tile_hover, KeyAlt, or // yaze-lint: allow-tooltip).
  4. unwired-embedded-tool:
     Added WorkbenchTool( or WindowPresentationPolicy::EmbeddedTool(
     registrations whose panel ID or class name is not referenced outside its
     own definition in a host/rail/menu/toolbar file under src/app/
     (honors // yaze-lint: allow-embedded).
  5. hardcoded-item-width:
     SetNextItemWidth(<num >= 80>) with raw pixel literals >= 80 not wrapped in
     ScaledPx / ScaledSize / GetFontSize() * ... (honors // yaze-lint: allow-width).
  6. generic-overflow-button:
     Keep drawing actions direct and use the existing editor menus for options.

Usage:
  python3 scripts/agents/ui-ux-lint.py --staged [--json]
  python3 scripts/agents/ui-ux-lint.py --diff-base <rev> [--json]
  python3 scripts/agents/ui-ux-lint.py --files <paths...> [--json]
  python3 scripts/agents/ui-ux-lint.py --all [--strict] [--verbose] [--json]
"""

from __future__ import annotations

import argparse
import codecs
import json
import re
import subprocess
import sys
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Iterable

RULE_CLIPPED_ICON = "clipped-icon-button"
RULE_COLOR_LITERAL = "hardcoded-color-literal"
RULE_HOVER_TOOLTIP = "unguarded-hover-tooltip"
RULE_UNWIRED_EMBEDDED = "unwired-embedded-tool"
RULE_ITEM_WIDTH = "hardcoded-item-width"
RULE_OVERFLOW = "generic-overflow-button"

ALL_RULES = (
    RULE_CLIPPED_ICON,
    RULE_COLOR_LITERAL,
    RULE_HOVER_TOOLTIP,
    RULE_UNWIRED_EMBEDDED,
    RULE_ITEM_WIDTH,
    RULE_OVERFLOW,
)

EDITOR_PREFIX = "src/app/editor/"
CPP_SUFFIXES = (".cc", ".cpp", ".cxx", ".h", ".hpp", ".hh")
APP_SUFFIXES = (".cc", ".cpp", ".cxx", ".h", ".hpp", ".hh", ".mm")

HOVER_TOOLTIP_DIRS = (
    "src/app/editor/overworld/",
    "src/app/editor/graphics/",
    "src/app/editor/sprite/",
    "src/app/editor/dungeon/",
    "src/app/editor/planning/",
    "src/app/editor/oracle/",
)
HOVER_GUARD_TOKENS = (
    "ShouldShowHoverTooltip",
    "show_hover",
    "show_tile_hover",
    "KeyAlt",
)
HOVER_LOOKBACK_LINES = 15

HARDCODED_ITEM_WIDTH_MIN_PX = 80.0

ALLOW_DIRECTIVE_RE = re.compile(
    r"\byaze-lint\s*:\s*allow-(color|tooltip|embedded|width)\b"
)
CPP_LEX_RE = re.compile(
    r"//[^\n]*"
    r"|/\*[\s\S]*?(?:\*/|\Z)"
    r'|(?:u8|u|U|L)?R"([^()\s\\]{0,16})\([\s\S]*?\)\1"'
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'"
)
POLICY_HELPER_FN_RE = re.compile(
    r"\bWindowPresentationPolicy\s+\w+\s*\([^;{}]*\)\s*\{"
)

SMALL_BUTTON_RE = re.compile(r"(?<![.\w:])(?:ImGui::)?SmallButton\s*\(")
ICON_MACRO_RE = re.compile(r"\bICON_MD_[A-Z0-9_]+\b")
IM_COL32_RE = re.compile(r"\bIM_COL32\s*\(")
PUSH_STYLE_COLOR_RE = re.compile(r"(?<![.\w:])(?:ImGui::)?PushStyleColor\s*\(")
IMVEC4_RE = re.compile(r"(?<![.\w:])ImVec4(?:\s+\w+)?\s*([({])")
BEGIN_TOOLTIP_RE = re.compile(r"(?<![.\w:])(?:ImGui::)?BeginTooltip\s*\(")
END_TOOLTIP_RE = re.compile(r"(?<![.\w:])(?:ImGui::)?EndTooltip\s*\(")
SET_NEXT_ITEM_WIDTH_RE = re.compile(r"(?<![.\w:])(?:ImGui::)?SetNextItemWidth\s*\(")

REGISTER_WINDOW_CONTENT_RE = re.compile(r"\bRegisterWindowContent\s*\(")
REGISTER_PANEL_RE = re.compile(r"\bRegisterPanel\s*\(")
EMBEDDED_POLICY_CALL_RE = re.compile(
    r"(?:\bWindowPresentationPolicy::EmbeddedTool|\bWorkbenchTool)\s*\("
)
GET_PRESENTATION_POLICY_RE = re.compile(
    r"\b(?:(?P<cls>\w+)::)?GetPresentationPolicy\s*\(\s*\)\s*const\b[^{;]*"
)
CLASS_DECL_RE = re.compile(
    r"\b(?:class|struct)\s+(?:[A-Z_][A-Z0-9_]*\s+)*(\w+)\s*(?:final\s*)?:\s*[^{};]+\{"
)
PURE_VIRTUAL_RE = re.compile(
    r"\bvirtual\b[^;{}]*\)\s*(?:const)?\s*(?:noexcept)?\s*=\s*0\s*;"
)
CONSTANT_RE = re.compile(r'\b(k\w+)\s*(?:\[\s*\])?\s*=\s*"([^"\n]+)"\s*;')
DESCRIPTOR_ID_RE = re.compile(r"\.(?:card_id|id)\s*=\s*([^,}\n]+)")

NUMERIC_LIT_RE = re.compile(
    r"^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?[fF]?$"
)
BINARY_NUMERIC_EXPR_RE = re.compile(
    r"^([+-]?(?:\d+(?:\.\d*)?|\.\d+)[fF]?)\s*([*/+-])\s*"
    r"([+-]?(?:\d+(?:\.\d*)?|\.\d+)[fF]?)$"
)


@dataclass(frozen=True)
class Violation:
    rule: str
    path: str
    line: int
    message: str
    remediation: str
    snippet: str = ""

    def format_text(self) -> str:
        lines = [
            f"{self.path}:{self.line}: [{self.rule}] {self.message}",
            f"  Fix: {self.remediation}",
        ]
        if self.snippet:
            lines.append(f"  > {self.snippet}")
        return "\n".join(lines)


@dataclass
class SourceMasks:
    raw: str
    code_only: str
    code_with_strings: str
    raw_lines: list[str]
    code_only_lines: list[str]
    directives: dict[int, set[str]]
    code_lines: set[int]


def _blank_keeping_newlines(segment: str) -> str:
    if "\n" not in segment:
        return " " * len(segment)
    return "".join("\n" if ch == "\n" else " " for ch in segment)


def mask_cpp(text: str) -> tuple[str, str]:
    """Return (code_only, code_with_strings) preserving exact byte offsets/newlines."""
    only: list[str] = []
    with_str: list[str] = []
    pos = 0
    for match in CPP_LEX_RE.finditer(text):
        start, end = match.span()
        if start > pos:
            chunk = text[pos:start]
            only.append(chunk)
            with_str.append(chunk)
        token = match.group(0)
        if token.startswith("//") or token.startswith("/*"):
            blanked = _blank_keeping_newlines(token)
            only.append(blanked)
            with_str.append(blanked)
        elif match.group(1) is not None:
            delim = match.group(1)
            prefix_end = token.find("(") + 1
            suffix_len = len(delim) + 2  # ){delim}"
            inner = token[prefix_end:-suffix_len]
            with_str.append(token)
            only.append(
                token[:prefix_end]
                + _blank_keeping_newlines(inner)
                + token[-suffix_len:]
            )
        else:
            with_str.append(token)
            if len(token) >= 2:
                only.append(
                    token[0] + _blank_keeping_newlines(token[1:-1]) + token[-1]
                )
            else:
                only.append(token)
        pos = end
    if pos < len(text):
        tail = text[pos:]
        only.append(tail)
        with_str.append(tail)
    return "".join(only), "".join(with_str)


def build_source_masks(raw_text: str) -> SourceMasks:
    """Build exact-offset comment/string masks and per-line lint directives."""
    code_only, code_with_strings = mask_cpp(raw_text)
    raw_lines = raw_text.splitlines()
    code_only_lines = code_only.splitlines()
    directives: dict[int, set[str]] = {}
    code_lines: set[int] = set()

    for idx, raw_line in enumerate(raw_lines, start=1):
        code_part = code_only_lines[idx - 1] if idx - 1 < len(code_only_lines) else ""
        if code_part.strip():
            code_lines.add(idx)
        for match in ALLOW_DIRECTIVE_RE.finditer(raw_line):
            # Ignore matches inside C++ string literals (only honor comments).
            pos = match.start()
            if idx - 1 < len(code_only_lines) and pos < len(code_only_lines[idx - 1]):
                if code_only_lines[idx - 1][pos] != " ":
                    continue
            directives.setdefault(idx, set()).add(match.group(1))

    return SourceMasks(
        raw=raw_text,
        code_only=code_only,
        code_with_strings=code_with_strings,
        raw_lines=raw_lines,
        code_only_lines=code_only_lines,
        directives=directives,
        code_lines=code_lines,
    )


def line_at(text: str, offset: int) -> int:
    return text.count("\n", 0, offset) + 1


def snippet_at(masks: SourceMasks, line: int) -> str:
    if 1 <= line <= len(masks.raw_lines):
        return masks.raw_lines[line - 1].strip()
    return ""


def has_allow_for_span(
    masks: SourceMasks, start_line: int, end_line: int, kind: str
) -> bool:
    """Honor inline allow on [start_line..end_line] or standalone comment above."""
    for ln in range(start_line, end_line + 1):
        if kind in masks.directives.get(ln, ()):
            return True
    prev = start_line - 1
    while prev >= 1 and prev not in masks.code_lines:
        if kind in masks.directives.get(prev, ()):
            return True
        if not masks.raw_lines[prev - 1].strip():
            break
        prev -= 1
    return False


def find_matching_delim(
    code_only: str, open_idx: int, open_ch: str = "(", close_ch: str = ")"
) -> int | None:
    depth = 0
    n = len(code_only)
    for i in range(open_idx, n):
        ch = code_only[i]
        if ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth -= 1
            if depth == 0:
                return i
    return None


def split_top_level(expr: str, sep: str = ",") -> list[str]:
    parts: list[str] = []
    depth_paren = 0
    depth_brace = 0
    depth_bracket = 0
    in_quote: str | None = None
    i = 0
    start = 0
    n = len(expr)
    while i < n:
        ch = expr[i]
        if in_quote is not None:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == in_quote:
                in_quote = None
            i += 1
            continue
        if ch in ('"', "'"):
            in_quote = ch
        elif ch == "(":
            depth_paren += 1
        elif ch == ")":
            depth_paren = max(0, depth_paren - 1)
        elif ch == "{":
            depth_brace += 1
        elif ch == "}":
            depth_brace = max(0, depth_brace - 1)
        elif ch == "[":
            depth_bracket += 1
        elif ch == "]":
            depth_bracket = max(0, depth_bracket - 1)
        elif (
            ch == sep
            and depth_paren == 0
            and depth_brace == 0
            and depth_bracket == 0
        ):
            parts.append(expr[start:i].strip())
            start = i + 1
        i += 1
    tail = expr[start:].strip()
    if tail:
        parts.append(tail)
    return parts


def strip_outer_parens(expr: str) -> str:
    s = expr.strip()
    while s.startswith("(") and s.endswith(")"):
        close = find_matching_delim(s, 0, "(", ")")
        if close == len(s) - 1:
            s = s[1:-1].strip()
        else:
            break
    return s


def find_top_level_ternary(expr: str) -> tuple[str, str, str] | None:
    """Split `cond ? a : b` at top-level `?` and matching `:`."""
    depth_p = 0
    depth_b = 0
    depth_k = 0
    in_quote: str | None = None
    q_idx: int | None = None
    ternary_nesting = 0
    i = 0
    n = len(expr)
    while i < n:
        ch = expr[i]
        if in_quote is not None:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == in_quote:
                in_quote = None
            i += 1
            continue
        if ch in ('"', "'"):
            in_quote = ch
        elif ch == "(":
            depth_p += 1
        elif ch == ")":
            depth_p = max(0, depth_p - 1)
        elif ch == "{":
            depth_b += 1
        elif ch == "}":
            depth_b = max(0, depth_b - 1)
        elif ch == "[":
            depth_k += 1
        elif ch == "]":
            depth_k = max(0, depth_k - 1)
        elif depth_p == 0 and depth_b == 0 and depth_k == 0:
            if ch == "?":
                if q_idx is None:
                    q_idx = i
                else:
                    ternary_nesting += 1
            elif ch == ":" and q_idx is not None:
                if i + 1 < n and expr[i + 1] == ":":
                    i += 2
                    continue
                if i > 0 and expr[i - 1] == ":":
                    i += 1
                    continue
                if ternary_nesting == 0:
                    return (
                        expr[:q_idx].strip(),
                        expr[q_idx + 1 : i].strip(),
                        expr[i + 1 :].strip(),
                    )
                ternary_nesting -= 1
        i += 1
    return None


def unquote_cpp_literal(token: str) -> str:
    if len(token) >= 2 and token[0] == '"' and token[-1] == '"':
        inner = token[1:-1]
        try:
            return codecs.decode(inner, "unicode_escape")
        except Exception:
            return inner
    return ""


TOKENIZE_LITERAL_CONCAT_RE = re.compile(
    r'\s*(ICON_MD_[A-Z0-9_]+|"(?:\\.|[^"\\])*"|\(|\))\s*'
)


def eval_icon_literal_concat(expr: str) -> tuple[bool, bool] | None:
    """If `expr` is pure ICON_MD_* + string literal concatenation:

    Returns (has_icon, icon_only_without_visible_text) or None if complex.
    """
    pos = 0
    n = len(expr)
    pieces: list[str] = []
    has_icon = False
    while pos < n:
        m = TOKENIZE_LITERAL_CONCAT_RE.match(expr, pos)
        if not m:
            return None
        tok = m.group(1)
        if tok.startswith("ICON_MD_"):
            has_icon = True
            pieces.append("\x01")
        elif tok.startswith('"'):
            pieces.append(unquote_cpp_literal(tok))
        pos = m.end()
    joined = "".join(pieces)
    visible = joined.split("##", 1)[0].replace("\x01", "").strip()
    return has_icon, (has_icon and visible == "")


def unwrap_c_str(expr: str) -> str:
    s = strip_outer_parens(expr)
    while True:
        s = strip_outer_parens(s)
        m = re.match(r"^(.*)\.(?:c_str|data)\(\s*\)$", s, re.S)
        if not m:
            break
        s = m.group(1).strip()
    return s


def is_icon_only_small_button_arg(expr: str) -> bool:
    """Return True when SmallButton argument renders only ICON_MD_* (plus optional ##id)."""
    s = unwrap_c_str(expr)
    if "ICON_MD_" not in s:
        return False

    ternary = find_top_level_ternary(s)
    if ternary is not None:
        _, t_branch, f_branch = ternary
        t_bad = "ICON_MD_" in t_branch and is_icon_only_small_button_arg(t_branch)
        f_bad = "ICON_MD_" in f_branch and is_icon_only_small_button_arg(f_branch)
        return t_bad or f_bad

    simple = eval_icon_literal_concat(s)
    if simple is not None:
        return simple[1]

    call_m = re.match(
        r"^(?:absl::)?(StrFormat|StrCat)\s*\((.*)\)$", s, re.S
    )
    if call_m:
        fn = call_m.group(1)
        inner = call_m.group(2)
        args = split_top_level(inner)
        if fn == "StrCat":
            has_icon = False
            for arg in args:
                lit = eval_icon_literal_concat(unwrap_c_str(arg))
                if lit is None:
                    return False
                arg_has_icon, arg_icon_only = lit
                if arg_has_icon:
                    has_icon = True
                if not arg_icon_only:
                    # Check if this literal starts with ##id (rest is invisible ID).
                    decoded = "".join(
                        unquote_cpp_literal(t)
                        for t in re.findall(r'"(?:\\.|[^"\\])*"', arg)
                    )
                    if decoded.lstrip().startswith("##"):
                        break
                    if decoded.strip():
                        return False
            return has_icon

        if fn == "StrFormat" and args:
            fmt_lit = eval_icon_literal_concat(unwrap_c_str(args[0]))
            if fmt_lit is None:
                return False
            # Reconstruct format string text before ##.
            fmt_tokens = re.findall(
                r'ICON_MD_[A-Z0-9_]+|"(?:\\.|[^"\\])*"', args[0]
            )
            fmt_parts: list[str] = []
            fmt_has_icon = False
            for tok in fmt_tokens:
                if tok.startswith("ICON_MD_"):
                    fmt_has_icon = True
                    fmt_parts.append("\x01")
                else:
                    fmt_parts.append(unquote_cpp_literal(tok))
            fmt_visible = "".join(fmt_parts).split("##", 1)[0]
            # Count % placeholders in visible section (ignoring %%).
            placeholders = re.findall(r"%(?!%)[0-9.*+-]*[a-zA-Z]", fmt_visible)
            non_placeholder = re.sub(
                r"%(?:%|[0-9.*+-]*[a-zA-Z])", "", fmt_visible
            )
            if non_placeholder.replace("\x01", "").strip():
                return False
            if len(placeholders) == 0:
                return fmt_has_icon
            if len(args) - 1 < len(placeholders):
                return False
            arg_has_icon = False
            for p_idx in range(len(placeholders)):
                p_arg = args[1 + p_idx]
                if "ICON_MD_" not in p_arg or not is_icon_only_small_button_arg(
                    p_arg
                ):
                    return False
                arg_has_icon = True
            return fmt_has_icon or arg_has_icon

    return False


def eval_const_numeric(expr: str) -> float | None:
    """Evaluate a literal numeric constant (or simple constant ratio) if possible."""
    s = strip_outer_parens(expr)
    if NUMERIC_LIT_RE.match(s):
        return float(s.rstrip("fF"))
    m = BINARY_NUMERIC_EXPR_RE.match(s)
    if m:
        lhs = float(m.group(1).rstrip("fF"))
        op = m.group(2)
        rhs = float(m.group(3).rstrip("fF"))
        if op == "/":
            return None if rhs == 0.0 else lhs / rhs
        if op == "*":
            return lhs * rhs
        if op == "+":
            return lhs + rhs
        if op == "-":
            return lhs - rhs
    return None


def check_overflow_buttons(
    path: str, masks: SourceMasks, target_lines: set[int] | None
) -> list[Violation]:
    # Detect aliases too, e.g. const char* actions = ICON_MD_MORE_HORIZ.
    # Keep dialogs ("Open..."), progress text and clipped labels legal.
    icon = re.compile(r"\bICON_(?:MD_MORE_(?:HORIZ|VERT)|FA_ELLIPSIS(?:_H|_V|_VERTICAL)?)\b")
    button = re.compile(r'\b(?:\w*Button|BeginMenu|MenuItem)\s*\(\s*(?:tr\(\s*)?"'
                        r'\s*(?:\.{3}|…|⋯|⋮|More|Customize)\s*(?:##[^"]*)?"')
    lines = {line_at(masks.code_only, m.start()) for m in icon.finditer(masks.code_only)}
    for m in button.finditer(masks.code_with_strings):
        if masks.code_only[m.start()].isspace():
            continue
        lines.add(line_at(masks.code_only, m.end() - 1))
    if target_lines is not None:
        lines &= target_lines
    return [
        Violation(rule=RULE_OVERFLOW, path=path, line=line,
                  message="Generic overflow button hides editor actions.",
                  remediation="Expose the action or use its existing editor menu.",
                  snippet=snippet_at(masks, line))
        for line in sorted(lines)
    ]


def check_clipped_icon_buttons(
    path: str, masks: SourceMasks, target_lines: set[int] | None
) -> list[Violation]:
    violations: list[Violation] = []
    for match in SMALL_BUTTON_RE.finditer(masks.code_only):
        open_idx = match.end() - 1
        close_idx = find_matching_delim(masks.code_only, open_idx, "(", ")")
        if close_idx is None:
            continue
        start_line = line_at(masks.code_only, match.start())
        end_line = line_at(masks.code_only, close_idx)
        if target_lines is not None and not any(
            ln in target_lines for ln in range(start_line, end_line + 1)
        ):
            continue
        arg_str = masks.code_with_strings[open_idx + 1 : close_idx]
        if "ICON_MD_" not in arg_str:
            continue
        if is_icon_only_small_button_arg(arg_str):
            violations.append(
                Violation(
                    rule=RULE_CLIPPED_ICON,
                    path=path,
                    line=start_line,
                    message="Single-icon ImGui::SmallButton() clips Material icons.",
                    remediation=(
                        "Use gui::CenteredIconButton or gui::SmallIconButton "
                        "(or add visible label text after the icon)."
                    ),
                    snippet=snippet_at(masks, start_line),
                )
            )
    return violations


def check_color_literals(
    path: str, masks: SourceMasks, target_lines: set[int] | None
) -> list[Violation]:
    violations: list[Violation] = []
    seen: set[tuple[int, str]] = set()

    def record(start_line: int, end_line: int, tag: str, message: str) -> None:
        if target_lines is not None and not any(
            ln in target_lines for ln in range(start_line, end_line + 1)
        ):
            return
        if has_allow_for_span(masks, start_line, end_line, "color"):
            return
        key = (start_line, tag)
        if key in seen:
            return
        seen.add(key)
        violations.append(
            Violation(
                rule=RULE_COLOR_LITERAL,
                path=path,
                line=start_line,
                message=message,
                remediation=(
                    "Use ThemeManager / gui::StyleColorGuard / gui::Get*Color() "
                    "(ImVec4(0, 0, 0, 0) transparent is allowed; add "
                    "// yaze-lint: allow-color only if intentional)."
                ),
                snippet=snippet_at(masks, start_line),
            )
        )

    for match in IM_COL32_RE.finditer(masks.code_only):
        open_idx = match.end() - 1
        close_idx = find_matching_delim(masks.code_only, open_idx, "(", ")")
        if close_idx is None:
            continue
        record(
            line_at(masks.code_only, match.start()),
            line_at(masks.code_only, close_idx),
            "IM_COL32",
            "Hardcoded IM_COL32() color literal in editor UI.",
        )

    for match in PUSH_STYLE_COLOR_RE.finditer(masks.code_only):
        open_idx = match.end() - 1
        close_idx = find_matching_delim(masks.code_only, open_idx, "(", ")")
        if close_idx is None:
            continue
        record(
            line_at(masks.code_only, match.start()),
            line_at(masks.code_only, close_idx),
            "PushStyleColor",
            "Raw ImGui::PushStyleColor() in editor UI.",
        )

    for match in IMVEC4_RE.finditer(masks.code_only):
        open_ch = match.group(1)
        close_ch = ")" if open_ch == "(" else "}"
        open_idx = match.end() - 1
        close_idx = find_matching_delim(
            masks.code_only, open_idx, open_ch, close_ch
        )
        if close_idx is None:
            continue
        args = split_top_level(masks.code_only[open_idx + 1 : close_idx])
        if len(args) != 4:
            continue
        vals = [eval_const_numeric(a) for a in args]
        if all(v == 0.0 for v in vals if v is not None) and all(
            v is not None for v in vals
        ):
            continue  # Allow transparent ImVec4(0, 0, 0, 0).
        if all(v is not None for v in vals[:3]):
            record(
                line_at(masks.code_only, match.start()),
                line_at(masks.code_only, close_idx),
                "ImVec4",
                "Hardcoded ImVec4() color literal in editor UI.",
            )

    return violations


def eval_hardcoded_item_width_arg(expr: str) -> float | None:
    """Return max raw-pixel width >= 0 if SetNextItemWidth arg is a constant literal."""
    s = strip_outer_parens(expr)
    if not s:
        return None
    ternary = find_top_level_ternary(s)
    if ternary is not None:
        _, lhs, rhs = ternary
        candidates = [
            v
            for v in (
                eval_hardcoded_item_width_arg(lhs),
                eval_hardcoded_item_width_arg(rhs),
            )
            if v is not None
        ]
        if not candidates:
            return None
        return max(candidates)
    return eval_const_numeric(s)


def check_hardcoded_item_widths(
    path: str, masks: SourceMasks, target_lines: set[int] | None
) -> list[Violation]:
    violations: list[Violation] = []
    for match in SET_NEXT_ITEM_WIDTH_RE.finditer(masks.code_only):
        open_idx = match.end() - 1
        close_idx = find_matching_delim(masks.code_only, open_idx, "(", ")")
        if close_idx is None:
            continue
        start_line = line_at(masks.code_only, match.start())
        end_line = line_at(masks.code_only, close_idx)
        if target_lines is not None and not any(
            ln in target_lines for ln in range(start_line, end_line + 1)
        ):
            continue
        if has_allow_for_span(masks, start_line, end_line, "width"):
            continue
        arg_expr = masks.code_only[open_idx + 1 : close_idx]
        width_val = eval_hardcoded_item_width_arg(arg_expr)
        if width_val is None or width_val < HARDCODED_ITEM_WIDTH_MIN_PX:
            continue
        violations.append(
            Violation(
                rule=RULE_ITEM_WIDTH,
                path=path,
                line=start_line,
                message=(
                    f"Hardcoded pixel ImGui::SetNextItemWidth({width_val:g}) "
                    "overflows narrow or scaled panes."
                ),
                remediation=(
                    "Scale width dynamically via std::min(ImGui::GetContentRegionAvail().x, "
                    "ImGui::GetFontSize() * N.0f), -1.0f stretch, gui::ScaledPx(), or "
                    "LayoutHelpers (add // yaze-lint: allow-width only if fixed)."
                ),
                snippet=snippet_at(masks, start_line),
            )
        )
    return violations


def has_hover_guard(masks: SourceMasks, tooltip_line: int) -> bool:
    start_line = max(1, tooltip_line - HOVER_LOOKBACK_LINES)
    for ln in range(start_line, tooltip_line + 1):
        code_line = (
            masks.code_only_lines[ln - 1]
            if ln - 1 < len(masks.code_only_lines)
            else ""
        )
        if any(tok in code_line for tok in HOVER_GUARD_TOKENS):
            return True

    # Honor // yaze-lint: allow-tooltip on the tooltip line or within the
    # lookback window provided no prior BeginTooltip/EndTooltip sits between it
    # and the current BeginTooltip call.
    for ln in range(tooltip_line, start_line - 1, -1):
        if "tooltip" in masks.directives.get(ln, ()):
            if ln == tooltip_line:
                return True
            intervening = "\n".join(masks.code_only_lines[ln : tooltip_line - 1])
            if not BEGIN_TOOLTIP_RE.search(intervening) and not END_TOOLTIP_RE.search(
                intervening
            ):
                return True
    return False


def check_hover_tooltips(
    path: str, masks: SourceMasks, target_lines: set[int] | None
) -> list[Violation]:
    if not path.startswith(HOVER_TOOLTIP_DIRS):
        return []
    violations: list[Violation] = []
    for match in BEGIN_TOOLTIP_RE.finditer(masks.code_only):
        ln = line_at(masks.code_only, match.start())
        if target_lines is not None and ln not in target_lines:
            continue
        if has_hover_guard(masks, ln):
            continue
        violations.append(
            Violation(
                rule=RULE_HOVER_TOOLTIP,
                path=path,
                line=ln,
                message="Unguarded ImGui::BeginTooltip() in hover-sensitive editor.",
                remediation=(
                    "Gate behind a hover-details toggle / Alt peek "
                    "(ShouldShowHoverTooltip, show_hover, show_tile_hover, KeyAlt) "
                    "or add // yaze-lint: allow-tooltip."
                ),
                snippet=snippet_at(masks, ln),
            )
        )
    return violations


def camel_to_snake(name: str) -> str:
    return re.sub(r"(?<!^)(?=[A-Z])", "_", name).lower()


def resolve_id_expr(
    expr: str,
    app_raw_texts: dict[str, str],
    app_masks: dict[str, SourceMasks],
    constants_cache: dict[str, str],
) -> tuple[str | None, str | None]:
    """Return (panel_id_literal, const_name) from a C++ string/constant expression."""
    s = expr.strip()
    lit = re.fullmatch(r'"([^"\n]*)"', s)
    if lit:
        return lit.group(1), None
    const_m = re.search(r"(\bk\w+)\s*$", s)
    if const_m:
        const_name = const_m.group(1)
        if const_name in constants_cache:
            return constants_cache[const_name], const_name
        pat = re.compile(
            r"\b" + re.escape(const_name) + r'\s*(?:\[\s*\])?\s*=\s*"([^"\n]+)"\s*;'
        )
        for rel, raw in app_raw_texts.items():
            if const_name not in raw:
                continue
            masks = app_masks.get(rel)
            if masks is None:
                masks = build_source_masks(raw)
                app_masks[rel] = masks
            found = pat.search(masks.code_with_strings)
            if found:
                constants_cache[const_name] = found.group(1)
                return found.group(1), const_name
        return None, const_name
    return None, None


def resolve_class_window_id(
    class_name: str,
    app_raw_texts: dict[str, str],
    app_masks: dict[str, SourceMasks],
    constants_cache: dict[str, str],
) -> tuple[str | None, str | None]:
    out_of_line_re = re.compile(
        r"\b"
        + re.escape(class_name)
        + r"::GetId\s*\(\s*\)\s*const\s*\{\s*return\s+([^;]+);"
    )
    inline_re = re.compile(
        r"\bGetId\s*\(\s*\)\s*const\s*(?:override\s*)?\{\s*return\s+([^;]+);"
    )
    class_re = re.compile(
        r"\b(?:class|struct)\s+(?:[A-Z_][A-Z0-9_]*\s+)*"
        + re.escape(class_name)
        + r"\s*(?:final\s*)?:\s*[^{};]*\{"
    )
    for rel, raw in app_raw_texts.items():
        if class_name not in raw or "GetId" not in raw:
            continue
        masks = app_masks.get(rel)
        if masks is None:
            masks = build_source_masks(raw)
            app_masks[rel] = masks
        m = out_of_line_re.search(masks.code_with_strings)
        if m:
            return resolve_id_expr(
                m.group(1), app_raw_texts, app_masks, constants_cache
            )
        for cm in class_re.finditer(masks.code_only):
            open_idx = cm.end() - 1
            close_idx = find_matching_delim(masks.code_only, open_idx, "{", "}")
            if close_idx is None:
                continue
            body = masks.code_with_strings[open_idx : close_idx + 1]
            im = inline_re.search(body)
            if im:
                return resolve_id_expr(
                    im.group(1), app_raw_texts, app_masks, constants_cache
                )
    return None, None


def resolve_moved_var_class(
    code_only: str, reg_offset: int, var_name: str
) -> str | None:
    prefix = code_only[:reg_offset]
    make_re = re.compile(
        r"(?:auto|std::unique_ptr<\s*([\w:]+)\s*>)\s+"
        + re.escape(var_name)
        + r"\s*(?:=|\{|\()\s*(?:(?:std|absl)::)?make_unique<\s*([\w:]+)\s*>"
    )
    matches = list(make_re.finditer(prefix))
    if matches:
        last = matches[-1]
        cls = last.group(2) or last.group(1)
        return cls.split("::")[-1]
    new_re = re.compile(
        r"\bstd::unique_ptr<\s*([\w:]+)\s*>\s+" + re.escape(var_name) + r"\b"
    )
    n_matches = list(new_re.finditer(prefix))
    if n_matches:
        return n_matches[-1].group(1).split("::")[-1]
    factory_re = re.compile(
        r"\bauto\s+" + re.escape(var_name) + r"\s*=\s*(?:[\w:]+::)?(\w+)\s*\("
    )
    f_matches = list(factory_re.finditer(prefix))
    if f_matches:
        fn_name = f_matches[-1].group(1)
        if fn_name.startswith("Create"):
            return fn_name[len("Create") :]
    return None


@dataclass
class EmbeddedRegistration:
    start_line: int
    end_line: int
    class_name: str | None
    panel_id: str | None
    id_const: str | None
    var_name: str | None = None


def find_embedded_registrations(
    path: str,
    masks: SourceMasks,
    app_raw_texts: dict[str, str],
    app_masks: dict[str, SourceMasks],
    constants: dict[str, str],
) -> list[EmbeddedRegistration]:
    registrations: list[EmbeddedRegistration] = []
    covered_offsets: list[tuple[int, int]] = []

    def is_covered(pos: int) -> bool:
        return any(s <= pos <= e for s, e in covered_offsets)

    # Ignore helper wrapper functions returning WindowPresentationPolicy (e.g.,
    # `WindowPresentationPolicy WorkbenchTool(...) { return EmbeddedTool(...); }`).
    for h_m in POLICY_HELPER_FN_RE.finditer(masks.code_only):
        open_idx = h_m.end() - 1
        close_idx = find_matching_delim(masks.code_only, open_idx, "{", "}")
        if close_idx is not None:
            covered_offsets.append((h_m.start(), close_idx))

    # 1. RegisterWindowContent(..., WorkbenchTool(...) | EmbeddedTool(...))
    for m in REGISTER_WINDOW_CONTENT_RE.finditer(masks.code_only):
        open_idx = m.end() - 1
        close_idx = find_matching_delim(masks.code_only, open_idx, "(", ")")
        if close_idx is None:
            continue
        arg_code = masks.code_only[open_idx + 1 : close_idx]
        if not EMBEDDED_POLICY_CALL_RE.search(arg_code):
            continue
        covered_offsets.append((m.start(), close_idx))
        args = split_top_level(arg_code)
        class_name: str | None = None
        var_name: str | None = None
        if args:
            first = args[0]
            made = re.search(r"make_unique<\s*([\w:]+)\s*>", first)
            if made:
                class_name = made.group(1).split("::")[-1]
            else:
                moved = re.search(r"std::move\(\s*(\w+)\s*\)", first)
                if moved:
                    var_name = moved.group(1)
                    class_name = resolve_moved_var_class(
                        masks.code_only, m.start(), var_name
                    )
                else:
                    factory_m = re.search(r"\bCreate([A-Z]\w*)\s*\(", first)
                    if factory_m:
                        class_name = factory_m.group(1)
        panel_id: str | None = None
        id_const: str | None = None
        if class_name:
            panel_id, id_const = resolve_class_window_id(
                class_name, app_raw_texts, app_masks, constants
            )
        registrations.append(
            EmbeddedRegistration(
                start_line=line_at(masks.code_only, m.start()),
                end_line=line_at(masks.code_only, close_idx),
                class_name=class_name,
                panel_id=panel_id,
                id_const=id_const,
                var_name=var_name,
            )
        )

    # 2. RegisterPanel({..., .presentation = WorkbenchTool(...) | EmbeddedTool(...)})
    for m in REGISTER_PANEL_RE.finditer(masks.code_only):
        open_idx = m.end() - 1
        close_idx = find_matching_delim(masks.code_only, open_idx, "(", ")")
        if close_idx is None:
            continue
        arg_code = masks.code_only[open_idx + 1 : close_idx]
        if not EMBEDDED_POLICY_CALL_RE.search(arg_code):
            continue
        covered_offsets.append((m.start(), close_idx))
        arg_str = masks.code_with_strings[open_idx + 1 : close_idx]
        id_m = DESCRIPTOR_ID_RE.search(arg_str)
        panel_id = None
        id_const = None
        if id_m:
            panel_id, id_const = resolve_id_expr(
                id_m.group(1), app_raw_texts, app_masks, constants
            )
        registrations.append(
            EmbeddedRegistration(
                start_line=line_at(masks.code_only, m.start()),
                end_line=line_at(masks.code_only, close_idx),
                class_name=None,
                panel_id=panel_id,
                id_const=id_const,
            )
        )

    # 3. Class inline or out-of-line GetPresentationPolicy() returning EmbeddedTool/WorkbenchTool
    class_spans: list[tuple[int, int, str, bool]] = []
    for cm in CLASS_DECL_RE.finditer(masks.code_only):
        open_idx = cm.end() - 1
        close_idx = find_matching_delim(masks.code_only, open_idx, "{", "}")
        if close_idx is None:
            continue
        body = masks.code_only[open_idx : close_idx + 1]
        is_abstract = PURE_VIRTUAL_RE.search(body) is not None
        class_spans.append((open_idx, close_idx, cm.group(1), is_abstract))

    for pm in GET_PRESENTATION_POLICY_RE.finditer(masks.code_only):
        brace_idx = masks.code_only.find("{", pm.end())
        if brace_idx == -1:
            continue
        # Ensure we didn't jump past a declaration semicolon.
        if ";" in masks.code_only[pm.end() : brace_idx]:
            continue
        close_idx = find_matching_delim(masks.code_only, brace_idx, "{", "}")
        if close_idx is None:
            continue
        body = masks.code_only[brace_idx : close_idx + 1]
        if not EMBEDDED_POLICY_CALL_RE.search(body):
            continue
        covered_offsets.append((pm.start(), close_idx))
        cls_name = pm.group("cls")
        is_abstract = False
        if not cls_name:
            for cs, ce, cname, cabstract in class_spans:
                if cs <= pm.start() <= ce:
                    cls_name = cname
                    is_abstract = cabstract
                    break
        if is_abstract:
            continue
        panel_id = None
        id_const = None
        if cls_name:
            panel_id, id_const = resolve_class_window_id(
                cls_name, app_raw_texts, app_masks, constants
            )
        registrations.append(
            EmbeddedRegistration(
                start_line=line_at(masks.code_only, pm.start()),
                end_line=line_at(masks.code_only, close_idx),
                class_name=cls_name,
                panel_id=panel_id,
                id_const=id_const,
            )
        )

    # 4. Any remaining standalone WorkbenchTool(...) / WindowPresentationPolicy::EmbeddedTool(...)
    for em in EMBEDDED_POLICY_CALL_RE.finditer(masks.code_only):
        if is_covered(em.start()):
            continue
        open_idx = em.end() - 1
        close_idx = find_matching_delim(masks.code_only, open_idx, "(", ")")
        if close_idx is None:
            continue
        registrations.append(
            EmbeddedRegistration(
                start_line=line_at(masks.code_only, em.start()),
                end_line=line_at(masks.code_only, close_idx),
                class_name=None,
                panel_id=None,
                id_const=None,
            )
        )

    return registrations


def is_panel_wired(
    reg_path: str,
    reg: EmbeddedRegistration,
    reg_masks: SourceMasks,
    app_raw_texts: dict[str, str],
    app_masks: dict[str, SourceMasks],
) -> bool:
    if not reg.panel_id and not reg.class_name and not reg.id_const:
        # Unable to resolve a panel ID or class name statically; don't guess blindly.
        return False

    reg_stem = reg_path.rsplit(".", 1)[0]
    ignored_exact = {
        reg_path,
        f"{reg_stem}.h",
        f"{reg_stem}.cc",
        "src/app/editor/system/session/user_settings.cc",
        "src/app/editor/system/workspace/panel_admission.cc",
    }

    # Also ignore the panel's own definition/implementation files and panel
    # registration macros/calls so REGISTER_PANEL(Foo) or
    # RegisterWindowContent(make_unique<Foo>()) alone never counts as wiring.
    if reg.class_name:
        cls_def_re = re.compile(
            r"\b(?:class|struct)\s+(?:[A-Z_][A-Z0-9_]*\s+)*"
            + re.escape(reg.class_name)
            + r"\s*(?:final\s*)?:|\b"
            + re.escape(reg.class_name)
            + r"::|\bREGISTER_(?:PANEL|WINDOW_CONTENT)(?:_FACTORY)?\s*\(\s*"
            + re.escape(reg.class_name)
            + r"\b"
        )
        snake = camel_to_snake(reg.class_name)
        for cand_path, raw in app_raw_texts.items():
            if reg.class_name not in raw:
                continue
            cand_stem = Path(cand_path).stem
            if cand_stem == snake:
                ignored_exact.add(cand_path)
                continue
            masks = app_masks.get(cand_path)
            if masks is None:
                masks = build_source_masks(raw)
                app_masks[cand_path] = masks
            if cls_def_re.search(masks.code_only):
                ignored_exact.add(cand_path)

    # Check explicit UI surface triggers inside the registration file itself
    # (e.g., OpenWindow(kPanelId), ToggleWindow("..."), .target = "...").
    ui_trigger_tokens = [
        t for t in (reg.panel_id, reg.id_const) if t is not None
    ]
    if reg.var_name:
        ui_trigger_tokens.append(f"{reg.var_name}->GetId()")
        ui_trigger_tokens.append(f"{reg.var_name}_->GetId()")
    for tok in ui_trigger_tokens:
        quoted = f'"{tok}"' if tok == reg.panel_id else tok
        ui_re = re.compile(
            r"(?:\b(?:OpenWindow|ToggleWindow|ShowPanel|OpenTool)\s*\([^;{}]*"
            + re.escape(quoted)
            + r"|\.target\s*=\s*"
            + re.escape(quoted)
            + r")"
        )
        if ui_re.search(reg_masks.code_with_strings):
            return True

    # Search all other non-test files under src/app/ for host/rail/menu/toolbar references.
    id_lit = f'"{reg.panel_id}"' if reg.panel_id else None
    cls_re = (
        re.compile(r"\b" + re.escape(reg.class_name) + r"\b")
        if reg.class_name
        else None
    )
    const_re = (
        re.compile(r"\b" + re.escape(reg.id_const) + r"\b")
        if reg.id_const
        else None
    )

    for cand_path, raw in app_raw_texts.items():
        if cand_path in ignored_exact:
            continue
        if (
            cand_path.startswith("src/app/testing/")
            or cand_path.endswith("_test.cc")
            or cand_path.endswith("_test.h")
        ):
            continue
        maybe_hit = (
            (reg.panel_id and reg.panel_id in raw)
            or (reg.class_name and reg.class_name in raw)
            or (reg.id_const and reg.id_const in raw)
        )
        if not maybe_hit:
            continue
        masks = app_masks.get(cand_path)
        if masks is None:
            masks = build_source_masks(raw)
            app_masks[cand_path] = masks
        if id_lit and id_lit in masks.code_with_strings:
            return True
        if const_re and const_re.search(masks.code_only):
            return True
        if cls_re:
            # Strip RegisterWindowContent(...) calls when matching class_name so
            # mere registration in another file without UI wiring fails.
            code_no_reg = masks.code_only
            for rm in REGISTER_WINDOW_CONTENT_RE.finditer(masks.code_only):
                op = rm.end() - 1
                cl = find_matching_delim(masks.code_only, op, "(", ")")
                if cl is not None:
                    code_no_reg = (
                        code_no_reg[: rm.start()]
                        + " " * (cl + 1 - rm.start())
                        + code_no_reg[cl + 1 :]
                    )
            if cls_re.search(code_no_reg):
                return True
    return False


def check_embedded_tools(
    path: str,
    masks: SourceMasks,
    target_lines: set[int] | None,
    app_context_loader,
) -> list[Violation]:
    if "EmbeddedTool" not in masks.code_only and "WorkbenchTool" not in masks.code_only:
        return []
    app_raw_texts, app_masks, constants = app_context_loader()
    registrations = find_embedded_registrations(
        path, masks, app_raw_texts, app_masks, constants
    )
    violations: list[Violation] = []
    for reg in registrations:
        if target_lines is not None and not any(
            ln in target_lines for ln in range(reg.start_line, reg.end_line + 1)
        ):
            continue
        if has_allow_for_span(masks, reg.start_line, reg.end_line, "embedded"):
            continue
        if is_panel_wired(path, reg, masks, app_raw_texts, app_masks):
            continue
        identity = reg.panel_id or reg.class_name or reg.id_const or "<unknown>"
        violations.append(
            Violation(
                rule=RULE_UNWIRED_EMBEDDED,
                path=path,
                line=reg.start_line,
                message=(
                    f"EmbeddedTool/WorkbenchTool panel '{identity}' is not wired "
                    f"into any host/rail/menu/toolbar under src/app/."
                ),
                remediation=(
                    "Reference the panel ID or class in a host/rail/menu/toolbar "
                    "under src/app/ (or add // yaze-lint: allow-embedded if "
                    "intentionally hidden)."
                ),
                snippet=snippet_at(masks, reg.start_line),
            )
        )
    return violations


def parse_unified_diff_added_lines(diff_text: str) -> dict[str, set[int]]:
    """Map repo-relative file path -> set of 1-based added/modified line numbers."""
    added: dict[str, set[int]] = {}
    current_file: str | None = None
    cur_line = 0
    in_hunk = False
    hunk_re = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")

    for line in diff_text.splitlines():
        if line.startswith("diff --git "):
            current_file = None
            in_hunk = False
            continue
        if line.startswith("+++ "):
            target = line[4:].strip()
            if target == "/dev/null":
                current_file = None
            elif target.startswith("b/"):
                current_file = target[2:]
            else:
                current_file = target
            in_hunk = False
            continue
        if line.startswith("@@ "):
            hm = hunk_re.match(line)
            if hm and current_file is not None:
                cur_line = int(hm.group(1))
                in_hunk = True
            else:
                in_hunk = False
            continue
        if not in_hunk or current_file is None:
            continue
        if line.startswith("+"):
            added.setdefault(current_file, set()).add(cur_line)
            cur_line += 1
        elif line.startswith("-"):
            continue
        elif line.startswith("\\"):
            continue
        else:
            cur_line += 1
    return added


def is_editor_cpp(rel_path: str) -> bool:
    return rel_path.startswith(EDITOR_PREFIX) and rel_path.endswith(CPP_SUFFIXES)


def run_git(repo_root: Path, args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["git", "-c", "core.quotePath=false", *args],
        cwd=repo_root,
        capture_output=True,
        text=True,
        check=False,
    )


def load_staged_blobs(repo_root: Path, paths: Iterable[str]) -> dict[str, str]:
    path_list = sorted(set(paths))
    if not path_list:
        return {}
    stdin_payload = "".join(f":{p}\n" for p in path_list)
    proc = subprocess.run(
        ["git", "-c", "core.quotePath=false", "cat-file", "--batch"],
        cwd=repo_root,
        input=stdin_payload.encode("utf-8"),
        capture_output=True,
        check=False,
    )
    if proc.returncode != 0:
        out: dict[str, str] = {}
        for p in path_list:
            show = run_git(repo_root, ["show", f":{p}"])
            if show.returncode == 0:
                out[p] = show.stdout
        return out

    data = proc.stdout
    out = {}
    offset = 0
    for p in path_list:
        nl = data.find(b"\n", offset)
        if nl == -1:
            break
        header = data[offset:nl].decode("utf-8", errors="replace")
        offset = nl + 1
        if header.endswith(" missing"):
            continue
        parts = header.rsplit(" ", 2)
        size = int(parts[-1])
        blob = data[offset : offset + size]
        out[p] = blob.decode("utf-8", errors="replace")
        offset += size + 1  # trailing LF
    return out


def lint_targets(
    repo_root: Path,
    targets: dict[str, tuple[str, set[int] | None]],
    staged_overrides: dict[str, str] | None = None,
) -> list[Violation]:
    """Run editor checks over the selected files and lines."""
    if not targets:
        return []

    cached_app_ctx: tuple[
        dict[str, str], dict[str, SourceMasks], dict[str, str]
    ] | None = None

    def load_app_context():
        nonlocal cached_app_ctx
        if cached_app_ctx is not None:
            return cached_app_ctx
        app_root = repo_root / "src" / "app"
        raw_texts: dict[str, str] = {}
        if app_root.is_dir():
            for p in sorted(app_root.rglob("*")):
                if p.is_file() and p.suffix in APP_SUFFIXES:
                    rel = p.relative_to(repo_root).as_posix()
                    raw_texts[rel] = p.read_text(encoding="utf-8", errors="replace")
        if staged_overrides:
            for rel, content in staged_overrides.items():
                if rel.startswith("src/app/") and rel.endswith(APP_SUFFIXES):
                    raw_texts[rel] = content
        masks_map: dict[str, SourceMasks] = {}
        constants_cache: dict[str, str] = {}
        cached_app_ctx = (raw_texts, masks_map, constants_cache)
        return cached_app_ctx

    violations: list[Violation] = []
    for rel_path in sorted(targets):
        raw_text, target_lines = targets[rel_path]
        if (
            "SmallButton" not in raw_text
            and "IM_COL32" not in raw_text
            and "PushStyleColor" not in raw_text
            and "ImVec4" not in raw_text
            and "BeginTooltip" not in raw_text
            and "EmbeddedTool" not in raw_text
            and "WorkbenchTool" not in raw_text
            and "SetNextItemWidth" not in raw_text
        ):
            continue
        masks = build_source_masks(raw_text)
        violations.extend(check_overflow_buttons(rel_path, masks, target_lines))
        violations.extend(check_clipped_icon_buttons(rel_path, masks, target_lines))
        violations.extend(check_color_literals(rel_path, masks, target_lines))
        violations.extend(check_hover_tooltips(rel_path, masks, target_lines))
        violations.extend(
            check_embedded_tools(rel_path, masks, target_lines, load_app_context)
        )
        violations.extend(check_hardcoded_item_widths(rel_path, masks, target_lines))

    violations.sort(key=lambda v: (v.path, v.line, v.rule))
    return violations


def resolve_repo_root(explicit_root: str | None) -> Path:
    if explicit_root:
        return Path(explicit_root).resolve()
    script_root = Path(__file__).resolve().parents[2]
    proc = subprocess.run(
        ["git", "rev-parse", "--show-toplevel"],
        cwd=Path.cwd(),
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode == 0 and proc.stdout.strip():
        return Path(proc.stdout.strip()).resolve()
    return script_root


def collect_targets(
    args: argparse.Namespace, repo_root: Path
) -> tuple[str, dict[str, tuple[str, set[int] | None]], dict[str, str] | None]:
    if args.diff_base is not None:
        verify = run_git(repo_root, ["rev-parse", "--verify", args.diff_base])
        if verify.returncode != 0:
            raise SystemExit(
                f"error: invalid --diff-base revision '{args.diff_base}'"
            )
        diff = run_git(
            repo_root,
            [
                "diff",
                "--no-ext-diff",
                "--no-color",
                "-U0",
                "--diff-filter=ACMR",
                args.diff_base,
                "--",
                "src/app/editor",
            ],
        )
        if diff.returncode != 0:
            raise SystemExit(diff.stderr.strip() or "git diff failed")
        added_map = parse_unified_diff_added_lines(diff.stdout)
        targets: dict[str, tuple[str, set[int] | None]] = {}
        for rel_path, lines in added_map.items():
            if not is_editor_cpp(rel_path):
                continue
            full_path = repo_root / rel_path
            if full_path.is_file():
                targets[rel_path] = (
                    full_path.read_text(encoding="utf-8", errors="replace"),
                    lines,
                )
        return "diff-base", targets, None

    if args.files is not None:
        targets = {}
        for raw_p in args.files:
            candidate = Path(raw_p)
            if not candidate.is_absolute():
                in_repo = (repo_root / candidate).resolve()
                candidate = (
                    in_repo if in_repo.exists() else (Path.cwd() / candidate).resolve()
                )
            else:
                candidate = candidate.resolve()
            if not candidate.exists():
                raise SystemExit(f"error: file not found: {raw_p}")
            try:
                rel_path = candidate.relative_to(repo_root).as_posix()
            except ValueError:
                continue
            if not is_editor_cpp(rel_path) or not candidate.is_file():
                continue
            targets[rel_path] = (
                candidate.read_text(encoding="utf-8", errors="replace"),
                None,
            )
        return "files", targets, None

    if args.all:
        targets = {}
        editor_root = repo_root / "src" / "app" / "editor"
        if editor_root.is_dir():
            for p in sorted(editor_root.rglob("*")):
                if p.is_file() and p.suffix in CPP_SUFFIXES:
                    rel = p.relative_to(repo_root).as_posix()
                    targets[rel] = (
                        p.read_text(encoding="utf-8", errors="replace"),
                        None,
                    )
        return "all", targets, None

    # Default: --staged
    diff = run_git(
        repo_root,
        [
            "diff",
            "--cached",
            "--no-ext-diff",
            "--no-color",
            "-U0",
            "--diff-filter=ACMR",
            "--",
            "src/app/editor",
        ],
    )
    if diff.returncode != 0:
        raise SystemExit(diff.stderr.strip() or "git diff --cached failed")
    added_map = parse_unified_diff_added_lines(diff.stdout)
    staged_names = run_git(
        repo_root,
        ["diff", "--cached", "--name-only", "--diff-filter=ACMR", "--", "src/app"],
    )
    all_staged_app = [
        line.strip()
        for line in staged_names.stdout.splitlines()
        if line.strip().endswith(APP_SUFFIXES)
    ]
    staged_blobs = load_staged_blobs(
        repo_root, set(added_map.keys()) | set(all_staged_app)
    )
    targets = {}
    for rel_path, lines in added_map.items():
        if not is_editor_cpp(rel_path):
            continue
        if rel_path in staged_blobs:
            targets[rel_path] = (staged_blobs[rel_path], lines)
    return "staged", targets, staged_blobs


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="UI/UX mechanical lint gate for src/app/editor/."
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--staged",
        action="store_true",
        help="Inspect added/modified lines in staged git changes (default).",
    )
    mode.add_argument(
        "--diff-base",
        metavar="REV",
        help="Inspect added/modified lines relative to git revision REV.",
    )
    mode.add_argument(
        "--files",
        nargs="+",
        metavar="PATH",
        help="Inspect the specified editor source/header files in full.",
    )
    mode.add_argument(
        "--all",
        action="store_true",
        help="Audit all files under src/app/editor/ (exit 0 unless --strict).",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Exit non-zero in --all mode if any violation is found.",
    )
    parser.add_argument(
        "--verbose",
        "-v",
        action="store_true",
        help="Print individual findings in --all audit mode.",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="Emit machine-readable JSON output.",
    )
    parser.add_argument(
        "--root",
        help="Override repository root directory (primarily for tests).",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    repo_root = resolve_repo_root(args.root)

    mode, targets, staged_blobs = collect_targets(args, repo_root)
    violations = lint_targets(repo_root, targets, staged_overrides=staged_blobs)

    counts = {rule: 0 for rule in ALL_RULES}
    for v in violations:
        counts[v.rule] = counts.get(v.rule, 0) + 1

    should_fail = bool(violations) and (mode != "all" or args.strict)

    if args.json:
        payload = {
            "mode": mode,
            "strict": bool(args.strict or mode != "all"),
            "files_scanned": len(targets),
            "total_violations": len(violations),
            "counts_by_rule": counts,
            "violations": [asdict(v) for v in violations],
        }
        print(json.dumps(payload, indent=2))
    else:
        if mode == "all" and not args.strict and not args.verbose:
            print(
                f"ui-ux-lint ({mode}): scanned {len(targets)} files, "
                f"{len(violations)} audit findings"
            )
            for rule in ALL_RULES:
                print(f"  {rule}: {counts[rule]}")
        else:
            for v in violations:
                print(v.format_text())
            if violations:
                print(
                    f"\nui-ux-lint ({mode}): {len(violations)} violation(s) "
                    f"across {len(targets)} checked file(s)"
                )
            else:
                print(
                    f"ui-ux-lint ({mode}): passed ({len(targets)} editor file(s) checked)"
                )

    return 1 if should_fail else 0


if __name__ == "__main__":
    sys.exit(main())
