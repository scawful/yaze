#!/usr/bin/env python3
"""
audit_core_naming.py -- Zero-Leak Naming Rule audit for YAZE core trees.

Enforces docs/internal/agents/operating-rules.md (Zero-Leak Naming Rule):
  Do not introduce new hack-specific names (`Lyra*`, `Oracle*`, `OOS*`,
  `kOracle*`) in `src/zelda3/`, `src/rom/`, or `src/core/`.

Existing legacy occurrences are ratcheted in `scripts/core_naming_baseline.json`
so counts can only decrease over time, and no new file or newly added line may
introduce a hack-specific identifier in those three core directories.

Usage:
  python3 scripts/audit_core_naming.py [--json] [--verbose]
  python3 scripts/audit_core_naming.py --diff <base-ref> <head-ref>
  python3 scripts/audit_core_naming.py --staged
  python3 scripts/audit_core_naming.py --update-baseline
  python3 scripts/audit_core_naming.py --self-test

Exit codes:
  0 -- no new hack-specific leaks found
  1 -- violations detected
  2 -- usage error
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
BASELINE_PATH = PROJECT_ROOT / "scripts" / "core_naming_baseline.json"
CORE_TREES = ("src/zelda3/", "src/rom/", "src/core/")
SCANNED_SUFFIXES = (".h", ".hpp", ".hh", ".cc", ".cpp", ".cxx", ".inc")

# Forbidden hack-specific identifier/comment tokens in core trees.
LEAK_TOKEN_RE = re.compile(
    r"\b(Lyra[A-Za-z0-9_]*|Oracle[A-Za-z0-9_]*|OOS[A-Za-z0-9_]*|kOracle[A-Za-z0-9_]*)\b"
)
# Forbidden hack-specific path/filename tokens for newly introduced core files.
LEAK_PATH_RE = re.compile(r"(?:^|[/_\-.])(lyra|oracle|oos[a-z0-9]*)(?:[/_\-.]|$)", re.IGNORECASE)

FIX_HINT = (
    "Name the generic capability instead of a specific ROM hack "
    "(e.g. SpecialOverworld*, ExpandedOverworld*, HackManifest*)."
)


@dataclass
class Finding:
    path: str
    line: int
    kind: str
    detail: str

    def render(self) -> str:
        loc = f"{self.path}:{self.line}" if self.line > 0 else self.path
        return f"{loc}: [{self.kind}] {self.detail}\n    Fix: {FIX_HINT}"


def is_core_source(rel_path: str) -> bool:
    norm = rel_path.replace("\\", "/")
    if not any(norm.startswith(prefix) for prefix in CORE_TREES):
        return False
    return norm.endswith(SCANNED_SUFFIXES)


def count_leaks_in_text(text: str) -> list[tuple[int, str]]:
    hits: list[tuple[int, str]] = []
    for lineno, line in enumerate(text.splitlines(), 1):
        for m in LEAK_TOKEN_RE.finditer(line):
            hits.append((lineno, m.group(1)))
    return hits


def audit_tree_against_baseline(
    sources: dict[str, str],
    baseline: dict[str, int],
) -> list[Finding]:
    findings: list[Finding] = []
    for rel_path in sorted(sources):
        if not is_core_source(rel_path):
            continue
        allowed = baseline.get(rel_path, 0)
        if rel_path not in baseline and LEAK_PATH_RE.search(rel_path):
            findings.append(
                Finding(
                    path=rel_path,
                    line=0,
                    kind="forbidden-core-filename",
                    detail=f"new core file name contains hack-specific token: {rel_path}",
                )
            )
        hits = count_leaks_in_text(sources[rel_path])
        if len(hits) > allowed:
            sample = ", ".join(f"L{ln}:{tok}" for ln, tok in hits[:5])
            findings.append(
                Finding(
                    path=rel_path,
                    line=hits[0][0],
                    kind="zero-leak-ratchet-exceeded",
                    detail=(
                        f"{len(hits)} hack-specific token(s) exceed baseline {allowed} "
                        f"(examples: {sample})"
                    ),
                )
            )
    return findings


def audit_unified_diff(diff_text: str, added_files: set[str] | None = None) -> list[Finding]:
    findings: list[Finding] = []
    if added_files:
        for rel_path in sorted(added_files):
            if is_core_source(rel_path) and LEAK_PATH_RE.search(rel_path):
                findings.append(
                    Finding(
                        path=rel_path,
                        line=0,
                        kind="forbidden-core-filename",
                        detail=f"newly added core file uses hack-specific name: {rel_path}",
                    )
                )

    current_file: str | None = None
    current_line = 0
    for raw in diff_text.splitlines():
        if raw.startswith("+++ b/"):
            current_file = raw[6:].strip()
            continue
        if raw.startswith("@@ "):
            m = re.search(r"\+(\d+)", raw)
            current_line = int(m.group(1)) if m else 1
            continue
        if raw.startswith("+") and not raw.startswith("+++"):
            if current_file and is_core_source(current_file):
                added_line = raw[1:]
                for m in LEAK_TOKEN_RE.finditer(added_line):
                    findings.append(
                        Finding(
                            path=current_file,
                            line=current_line,
                            kind="new-hack-specific-token",
                            detail=f"introduced hack-specific token `{m.group(1)}` in core tree",
                        )
                    )
            current_line += 1
        elif not raw.startswith("-"):
            current_line += 1
    return findings


def load_core_sources(root: Path = PROJECT_ROOT) -> dict[str, str]:
    sources: dict[str, str] = {}
    for prefix in CORE_TREES:
        base = root / prefix.rstrip("/")
        if not base.exists():
            continue
        for p in sorted(base.rglob("*")):
            if not p.is_file():
                continue
            rel = p.relative_to(root).as_posix()
            if not is_core_source(rel):
                continue
            sources[rel] = p.read_text(encoding="utf-8", errors="replace")
    return sources


def compute_baseline(sources: dict[str, str]) -> dict[str, int]:
    counts: dict[str, int] = {}
    for rel_path in sorted(sources):
        n = len(count_leaks_in_text(sources[rel_path]))
        if n > 0:
            counts[rel_path] = n
    return counts


def run_git(args: list[str], cwd: Path = PROJECT_ROOT) -> str:
    proc = subprocess.run(
        ["git", *args],
        cwd=str(cwd),
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)} failed: {proc.stderr.strip()}")
    return proc.stdout


def run_self_test() -> int:
    failures: list[str] = []

    def check(label: str, cond: bool) -> None:
        if not cond:
            failures.append(label)

    # 1. Clean generic core code passes.
    clean = {
        "src/zelda3/overworld/special_overworld_audit.h": (
            "namespace yaze::zelda3 {\n"
            "struct SpecialOverworldSummary { int map_count = 0; };\n"
            "}\n"
        )
    }
    check("clean core file passes", not audit_tree_against_baseline(clean, {}))

    # 2. New hack-specific symbol in src/zelda3 fails.
    leaky = {
        "src/zelda3/overworld/special_overworld_audit.h": (
            "constexpr int kOracleSpecialMaps = 32;\n"
            "struct LyraRegionInfo {};\n"
        )
    }
    findings = audit_tree_against_baseline(leaky, {})
    check("new hack symbols rejected", len(findings) == 1)

    # 3. New hack-specific filename in src/core fails even with 0 tokens inside.
    leaky_file = {"src/core/oracle_helper.h": "namespace yaze::core { struct Helper {}; }\n"}
    findings = audit_tree_against_baseline(leaky_file, {})
    check("new hack filename rejected", any(f.kind == "forbidden-core-filename" for f in findings))

    # 4. Legacy baseline exempts existing count, rejects +1 regression.
    legacy = {"src/rom/rom.cc": "// Oracle legacy\nint x = 1;\n"}
    check("legacy baseline count passes", not audit_tree_against_baseline(legacy, {"src/rom/rom.cc": 1}))
    regressed = {"src/rom/rom.cc": "// Oracle legacy\n// Lyra regression\n"}
    check("regression above baseline rejected", len(audit_tree_against_baseline(regressed, {"src/rom/rom.cc": 1})) == 1)

    # 5. Presentation layer outside core trees is exempt.
    ui_ok = {"src/app/editor/hack/oracle_panel.cc": "struct OraclePanel {};\n"}
    check("non-core editor hack UI exempt", not audit_tree_against_baseline(ui_ok, {}))

    # 6. Unified diff mode catches newly added tokens and ignores removed lines.
    diff = (
        "diff --git a/src/zelda3/overworld/foo.cc b/src/zelda3/overworld/foo.cc\n"
        "--- a/src/zelda3/overworld/foo.cc\n"
        "+++ b/src/zelda3/overworld/foo.cc\n"
        "@@ -1,2 +1,3 @@\n"
        "-// old Oracle comment\n"
        "+// clean generic comment\n"
        "+int LyraRegionCount() { return 0; }\n"
    )
    df = audit_unified_diff(diff, added_files={"src/zelda3/overworld/foo.cc"})
    check("diff catches added Lyra token", len(df) == 1 and "LyraRegionCount" in df[0].detail)

    if failures:
        for label in failures:
            print(f"SELF-TEST FAIL: {label}", file=sys.stderr)
        return 1
    print("audit_core_naming self-test passed")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Audit Zero-Leak Naming Rule in core trees.")
    parser.add_argument("--diff", nargs=2, metavar=("BASE", "HEAD"), help="Audit added lines/files between git refs.")
    parser.add_argument("--staged", action="store_true", help="Audit staged git changes.")
    parser.add_argument("--update-baseline", action="store_true", help="Regenerate scripts/core_naming_baseline.json.")
    parser.add_argument("--json", action="store_true", help="Emit JSON output.")
    parser.add_argument("--verbose", action="store_true", help="Verbose summary.")
    parser.add_argument("--self-test", action="store_true", help="Run built-in self-tests.")
    args = parser.parse_args()

    if args.self_test:
        return run_self_test()

    if args.update_baseline:
        sources = load_core_sources()
        baseline = compute_baseline(sources)
        BASELINE_PATH.write_text(
            json.dumps(
                {
                    "_comment": (
                        "Legacy Zero-Leak Naming Rule ratchet for src/zelda3/, src/rom/, src/core/. "
                        "Counts may only decrease; no new files or tokens may be added."
                    ),
                    "files": baseline,
                },
                indent=2,
                sort_keys=True,
            )
            + "\n",
            encoding="utf-8",
        )
        print(f"Updated {BASELINE_PATH} ({len(baseline)} legacy files, {sum(baseline.values())} total tokens)")
        return 0

    findings: list[Finding] = []
    if args.diff:
        base_ref, head_ref = args.diff
        diff_text = run_git(["diff", "-U0", base_ref, head_ref, "--", "src/zelda3", "src/rom", "src/core"])
        added_raw = run_git(["diff", "--name-status", "--diff-filter=A", base_ref, head_ref, "--", "src/zelda3", "src/rom", "src/core"])
        added_files = {ln.split("\t", 1)[1].strip() for ln in added_raw.splitlines() if "\t" in ln}
        findings = audit_unified_diff(diff_text, added_files=added_files)
    elif args.staged:
        diff_text = run_git(["diff", "--cached", "-U0", "--", "src/zelda3", "src/rom", "src/core"])
        added_raw = run_git(["diff", "--cached", "--name-status", "--diff-filter=A", "--", "src/zelda3", "src/rom", "src/core"])
        added_files = {ln.split("\t", 1)[1].strip() for ln in added_raw.splitlines() if "\t" in ln}
        findings = audit_unified_diff(diff_text, added_files=added_files)
    else:
        if not BASELINE_PATH.exists():
            print(f"ERROR: missing baseline {BASELINE_PATH}; run --update-baseline", file=sys.stderr)
            return 2
        baseline_data = json.loads(BASELINE_PATH.read_text(encoding="utf-8"))
        baseline = baseline_data.get("files", {})
        sources = load_core_sources()
        findings = audit_tree_against_baseline(sources, baseline)

    if args.json:
        print(json.dumps({"findings": [f.__dict__ for f in findings]}, indent=2))
    else:
        for f in findings:
            print(f.render())
        if not findings and args.verbose:
            print("Zero-Leak Naming Rule audit passed (0 new core leaks).")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
