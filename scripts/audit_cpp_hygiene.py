#!/usr/bin/env python3
"""
audit_cpp_hygiene.py -- C++ header hygiene and Windows portability lint for YAZE.

Mechanically enforces rules previously kept as prose in doc-hygiene.md and
operating-rules.md:
  1. no-include-in-namespace: forbid `#include` inside C++ `namespace { ... }`
     blocks (excluding `.inc` generated data fragments).
  2. no-unguarded-posix-include: forbid POSIX-only system headers (`unistd.h`,
     `dirent.h`, `dlfcn.h`, `sys/wait.h`, `sys/mman.h`, `sys/ioctl.h`,
     `termios.h`, `sys/socket.h`, `sys/un.h`, `arpa/inet.h`, `netinet/in.h`,
     `netdb.h`, `poll.h`, `pwd.h`, `pthread.h`) outside platform `#if`/`#ifdef`/
     `#ifndef` guards (`_WIN32`, `WIN32`, `__APPLE__`, `__linux__`, `__unix__`,
     `__EMSCRIPTEN__`).
  3. gui-canvas-facade-ratchet: forbid new `rom/`, `zelda3/`, or `app/editor/`
     includes inside `src/app/gui/canvas/*.h` beyond the legacy baseline.

Usage:
  python3 scripts/audit_cpp_hygiene.py [--verbose] [--json] [files...]
  python3 scripts/audit_cpp_hygiene.py --staged
  python3 scripts/audit_cpp_hygiene.py --self-test
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

PROJECT_ROOT = Path(__file__).resolve().parent.parent
SCANNED_SUFFIXES = (".h", ".hpp", ".hh", ".cc", ".cpp", ".cxx")

POSIX_ONLY_HEADERS = (
    "unistd.h",
    "dirent.h",
    "dlfcn.h",
    "sys/wait.h",
    "sys/mman.h",
    "sys/ioctl.h",
    "termios.h",
    "sys/socket.h",
    "sys/un.h",
    "arpa/inet.h",
    "netinet/in.h",
    "netdb.h",
    "poll.h",
    "pwd.h",
    "pthread.h",
)

POSIX_INCLUDE_RE = re.compile(
    r'^\s*#\s*include\s*[<"]('
    + "|".join(re.escape(h) for h in POSIX_ONLY_HEADERS)
    + r')[>"]'
)
PLATFORM_GUARD_RE = re.compile(
    r"\b(_WIN32|WIN32|__APPLE__|__linux__|__unix__|__EMSCRIPTEN__|YAZE_PLATFORM_)\b"
)
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"][^>"]+[>"])')
HEAVY_FACADE_INCLUDE_RE = re.compile(r'^\s*#\s*include\s*"(rom/|zelda3/|app/editor/)[^"]+"')

# Existing legacy includes in src/app/gui/canvas/ (ratchet: no new ones allowed).
LEGACY_CANVAS_HEAVY_INCLUDES: dict[str, set[str]] = {
    "src/app/gui/canvas/canvas.h": {'"rom/rom.h"', '"zelda3/game_data.h"'},
    "src/app/gui/canvas/canvas_utils.h": {'"rom/rom.h"', '"zelda3/game_data.h"'},
}


@dataclass
class Finding:
    path: str
    line: int
    rule: str
    detail: str

    def render(self) -> str:
        return f"{self.path}:{self.line}: [{self.rule}] {self.detail}"


def audit_file_text(rel_path: str, text: str) -> list[Finding]:
    norm = rel_path.replace("\\", "/")
    if norm.startswith("src/lib/") or "/src/lib/" in norm:
        return []
    findings: list[Finding] = []

    depth = 0
    ns_depths: list[int] = []
    in_block_comment = False
    if_stack: list[bool] = []

    is_canvas_header = norm.startswith("src/app/gui/canvas/") and norm.endswith(".h")
    allowed_heavy = LEGACY_CANVAS_HEAVY_INCLUDES.get(norm, set())

    for lineno, raw in enumerate(text.splitlines(), 1):
        # Strip comments while preserving preprocessor line inspection.
        line = raw
        if in_block_comment:
            if "*/" in line:
                line = line.split("*/", 1)[1]
                in_block_comment = False
            else:
                continue
        line = re.sub(r"//.*", "", line)
        while "/*" in line:
            before, rest = line.split("/*", 1)
            if "*/" in rest:
                line = before + rest.split("*/", 1)[1]
            else:
                line = before
                in_block_comment = True
                break

        s = line.strip()

        # Track preprocessor platform guards.
        if re.match(r"^#\s*if(ndef|def)?\b", s):
            if_stack.append(bool(PLATFORM_GUARD_RE.search(s)))
        elif re.match(r"^#\s*elif\b", s):
            if if_stack:
                if_stack[-1] = bool(PLATFORM_GUARD_RE.search(s))
        elif re.match(r"^#\s*else\b", s):
            # Inside an `#ifdef _WIN32 ... #else ... #endif`, the #else branch is still platform-guarded.
            pass
        elif re.match(r"^#\s*endif\b", s):
            if if_stack:
                if_stack.pop()

        # Rule 1: No #include inside namespace (except .inc data fragments).
        inc_m = INCLUDE_RE.match(line)
        if inc_m and ns_depths:
            target = inc_m.group(1)
            if not target.rstrip('>"').endswith(".inc"):
                findings.append(
                    Finding(
                        path=norm,
                        line=lineno,
                        rule="no-include-in-namespace",
                        detail=f"#include {target} inside active namespace block",
                    )
                )

        # Rule 2: No unguarded POSIX-only headers.
        posix_m = POSIX_INCLUDE_RE.match(line)
        if posix_m and not any(if_stack):
            findings.append(
                Finding(
                    path=norm,
                    line=lineno,
                    rule="no-unguarded-posix-include",
                    detail=(
                        f"POSIX-only header <{posix_m.group(1)}> included without "
                        "platform guard (#ifndef _WIN32 / #ifdef __unix__)"
                    ),
                )
            )

        # Rule 3: No new heavy ROM/game/editor includes in canvas headers.
        if is_canvas_header and HEAVY_FACADE_INCLUDE_RE.match(line):
            assert inc_m is not None
            target = inc_m.group(1)
            if target not in allowed_heavy:
                findings.append(
                    Finding(
                        path=norm,
                        line=lineno,
                        rule="gui-canvas-facade-ratchet",
                        detail=f"new heavy include {target} in GUI canvas header",
                    )
                )

        # Track namespace brace openings (handles `namespace a {`, `namespace a::b {`, anonymous `namespace {`).
        if re.match(r"^namespace\b[^{;=]*\{", s):
            ns_depths.append(depth + 1)

        clean = re.sub(r'"(?:\\.|[^"\\])*"', '""', line)
        clean = re.sub(r"'(?:\\.|[^'\\])*'", "''", clean)
        for ch in clean:
            if ch == "{":
                depth += 1
            elif ch == "}":
                if ns_depths and depth == ns_depths[-1]:
                    ns_depths.pop()
                depth = max(0, depth - 1)

    return findings


def collect_src_files(root: Path = PROJECT_ROOT) -> list[str]:
    files: list[str] = []
    src_dir = root / "src"
    for p in sorted(src_dir.rglob("*")):
        if not p.is_file() or p.suffix not in SCANNED_SUFFIXES:
            continue
        rel = p.relative_to(root).as_posix()
        if rel.startswith("src/lib/"):
            continue
        files.append(rel)
    return files


def run_self_test() -> int:
    failures: list[str] = []

    def check(label: str, cond: bool) -> None:
        if not cond:
            failures.append(label)

    # 1. Clean top-level includes + guarded POSIX pass.
    clean = (
        "#include <filesystem>\n"
        "#ifndef _WIN32\n"
        "#include <unistd.h>\n"
        "#endif\n"
        "namespace yaze::core {\n"
        "int Foo() { return 0; }\n"
        "}\n"
    )
    check("clean file passes", not audit_file_text("src/core/foo.cc", clean))

    # 2. #include inside namespace fails.
    ns_bad = "namespace yaze::core {\n#include <vector>\n}\n"
    f1 = audit_file_text("src/core/bad.h", ns_bad)
    check("include in namespace caught", len(f1) == 1 and f1[0].rule == "no-include-in-namespace")

    # 3. .inc table include inside namespace is exempt.
    inc_ok = 'namespace yaze::zelda3 {\n#include "zelda3/data.inc"\n}\n'
    check(".inc include inside namespace exempt", not audit_file_text("src/zelda3/t.cc", inc_ok))

    # 4. Unguarded POSIX header fails.
    posix_bad = "#include <unistd.h>\nint main() { return 0; }\n"
    f2 = audit_file_text("src/core/posix_bad.cc", posix_bad)
    check("unguarded unistd.h caught", len(f2) == 1 and f2[0].rule == "no-unguarded-posix-include")

    # 5. Guarded under #ifdef _WIN32 ... #else passes.
    win_else_ok = "#ifdef _WIN32\n#include <io.h>\n#else\n#include <unistd.h>\n#endif\n"
    check("#ifdef _WIN32 #else unistd.h allowed", not audit_file_text("src/core/ok.cc", win_else_ok))

    # 6. Heavy include in new canvas header fails.
    canvas_bad = '#include "app/editor/editor.h"\n'
    f3 = audit_file_text("src/app/gui/canvas/new_helper.h", canvas_bad)
    check("heavy include in canvas header caught", len(f3) == 1 and f3[0].rule == "gui-canvas-facade-ratchet")

    if failures:
        for label in failures:
            print(f"SELF-TEST FAIL: {label}", file=sys.stderr)
        return 1
    print("audit_cpp_hygiene self-test passed")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Audit C++ header hygiene and Windows portability.")
    parser.add_argument("files", nargs="*", help="Optional files relative to repo root.")
    parser.add_argument("--staged", action="store_true", help="Audit staged C/C++ files under src/.")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--verbose", action="store_true")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()

    if args.self_test:
        return run_self_test()

    if args.staged:
        proc = subprocess.run(
            ["git", "diff", "--cached", "--name-only", "--diff-filter=ACMR", "--", "src"],
            cwd=str(PROJECT_ROOT),
            capture_output=True,
            text=True,
            check=True,
        )
        targets = [
            f.strip()
            for f in proc.stdout.splitlines()
            if f.strip().endswith(SCANNED_SUFFIXES) and not f.strip().startswith("src/lib/")
        ]
    elif args.files:
        targets = [f for f in args.files if f.endswith(SCANNED_SUFFIXES)]
    else:
        targets = collect_src_files()

    findings: list[Finding] = []
    for rel in targets:
        p = PROJECT_ROOT / rel
        if not p.is_file():
            continue
        findings.extend(audit_file_text(rel, p.read_text(encoding="utf-8", errors="replace")))

    if args.json:
        print(json.dumps({"scanned_files": len(targets), "findings": [f.__dict__ for f in findings]}, indent=2))
    else:
        for f in findings:
            print(f.render())
        if not findings and args.verbose:
            print(f"audit_cpp_hygiene passed ({len(targets)} files scanned, 0 findings)")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
