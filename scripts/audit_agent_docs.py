#!/usr/bin/env python3
"""
audit_agent_docs.py -- Executable agent-documentation hygiene lint for YAZE.

Replaces prose-only doc-hygiene rules and ceremonial persona checks with
mechanical invariants:
  1. Root stays lean: `AGENTS.md` exists and stays <= 4,096 bytes; no duplicate
     `GEMINI.md` or `CLAUDE.md` shadow instruction files at repo root.
  2. No broken relative markdown links inside `AGENTS.md` and active
     `docs/internal/agents/*.md`.
  3. No active doc instructs manual writes to legacy `coordination-board.md`.
  4. Active filenames in `docs/internal/agents/` use kebab-case (except
     `README.md` and `*.generated.md`).

Usage:
  python3 scripts/audit_agent_docs.py [--verbose] [--json]
  python3 scripts/audit_agent_docs.py --self-test
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path

PROJECT_ROOT = Path(__file__).resolve().parent.parent
MAX_AGENTS_MD_BYTES = 4096
FORBIDDEN_ROOT_DUPLICATES = ("GEMINI.md", "CLAUDE.md")

MD_LINK_RE = re.compile(r"\[[^\]]+\]\(([^)]+)\)")
MANUAL_BOARD_WRITE_RE = re.compile(
    r"(add.*entry.*coordination.board|update.*coordination.board|"
    r"post.*to.*coordination.board|edit.*coordination.board)",
    re.IGNORECASE,
)
KEBAB_FILENAME_RE = re.compile(r"^[a-z0-9][a-z0-9.-]*\.md$")


@dataclass
class Finding:
    path: str
    rule: str
    detail: str

    def render(self) -> str:
        return f"{self.path}: [{self.rule}] {self.detail}"


def audit_repo(root: Path = PROJECT_ROOT) -> list[Finding]:
    findings: list[Finding] = []

    agents_md = root / "AGENTS.md"
    if not agents_md.is_file():
        findings.append(Finding("AGENTS.md", "missing-agents-md", "root AGENTS.md is missing"))
    else:
        size = agents_md.stat().st_size
        if size > MAX_AGENTS_MD_BYTES:
            findings.append(
                Finding(
                    "AGENTS.md",
                    "agents-md-size-cap",
                    f"AGENTS.md is {size} bytes (cap: {MAX_AGENTS_MD_BYTES} bytes); move details to code/linters",
                )
            )

    for dup in FORBIDDEN_ROOT_DUPLICATES:
        if (root / dup).exists():
            findings.append(
                Finding(
                    dup,
                    "duplicate-root-instructions",
                    f"remove duplicate root instruction file {dup}; AGENTS.md is the single root router",
                )
            )

    docs_to_check: list[Path] = []
    if agents_md.is_file():
        docs_to_check.append(agents_md)
    agents_dir = root / "docs" / "internal" / "agents"
    if agents_dir.is_dir():
        for p in sorted(agents_dir.glob("*.md")):
            docs_to_check.append(p)
            if p.name != "README.md" and not KEBAB_FILENAME_RE.match(p.name):
                findings.append(
                    Finding(
                        p.relative_to(root).as_posix(),
                        "kebab-case-filename",
                        f"filename {p.name} should use lowercase kebab-case",
                    )
                )

    for doc in docs_to_check:
        rel = doc.relative_to(root).as_posix()
        text = doc.read_text(encoding="utf-8", errors="replace")
        # Check relative markdown links resolve to existing files.
        for m in MD_LINK_RE.finditer(text):
            raw_target = m.group(1).strip()
            if not raw_target or raw_target.startswith(("http://", "https://", "mailto:", "#")):
                continue
            target_no_anchor = raw_target.split("#", 1)[0].strip()
            if not target_no_anchor:
                continue
            resolved = (doc.parent / target_no_anchor).resolve()
            try:
                resolved.relative_to(root.resolve())
            except ValueError:
                findings.append(
                    Finding(rel, "external-relative-link", f"link escapes repo root: {raw_target}")
                )
                continue
            if not resolved.exists():
                findings.append(
                    Finding(rel, "broken-link", f"broken markdown link: {raw_target}")
                )

        if doc.name not in ("coordination-board.md", "coordination-board.generated.md"):
            if MANUAL_BOARD_WRITE_RE.search(text):
                findings.append(
                    Finding(
                        rel,
                        "manual-board-write-instruction",
                        "active doc instructs manual writes to legacy coordination-board.md",
                    )
                )

    return findings


def run_self_test() -> int:
    import tempfile

    failures: list[str] = []

    def check(label: str, cond: bool) -> None:
        if not cond:
            failures.append(label)

    with tempfile.TemporaryDirectory() as td:
        r = Path(td)
        (r / "docs/internal/agents").mkdir(parents=True)
        (r / "docs/internal/agents/operating-rules.md").write_text("# Rules\n", encoding="utf-8")
        (r / "AGENTS.md").write_text(
            "# AGENTS\nSee [rules](docs/internal/agents/operating-rules.md).\n", encoding="utf-8"
        )
        check("clean minimal layout passes", not audit_repo(r))

        (r / "GEMINI.md").write_text("# Duplicate\n", encoding="utf-8")
        check("duplicate GEMINI.md caught", any(f.rule == "duplicate-root-instructions" for f in audit_repo(r)))
        (r / "GEMINI.md").unlink()

        (r / "AGENTS.md").write_text("# AGENTS\n[broken](docs/does-not-exist.md)\n", encoding="utf-8")
        check("broken link caught", any(f.rule == "broken-link" for f in audit_repo(r)))

        (r / "AGENTS.md").write_text("x" * (MAX_AGENTS_MD_BYTES + 1), encoding="utf-8")
        check("size cap caught", any(f.rule == "agents-md-size-cap" for f in audit_repo(r)))

    if failures:
        for label in failures:
            print(f"SELF-TEST FAIL: {label}", file=sys.stderr)
        return 1
    print("audit_agent_docs self-test passed")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Audit agent documentation hygiene.")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--verbose", action="store_true")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()

    if args.self_test:
        return run_self_test()

    findings = audit_repo()
    if args.json:
        print(json.dumps({"findings": [f.__dict__ for f in findings]}, indent=2))
    else:
        for f in findings:
            print(f.render())
        if not findings and args.verbose:
            print("audit_agent_docs passed (0 findings)")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
