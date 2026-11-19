#!/usr/bin/env python3
"""Fail if a workflow or script names a CMake preset that is not defined.

Scans literal preset invocations. Shell variables, GitHub expressions, and
placeholders are ignored. Hidden inherited presets count as defined.
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PRESETS_PATH = ROOT / "CMakePresets.json"
SCAN_ROOTS = [
    ROOT / ".github" / "workflows",
    ROOT / "scripts",
    ROOT / "README.md",
    ROOT / "docs" / "internal" / "agents" / "operating-rules.md",
]
# Short preset names have no hyphen, so prose such as "--preset is required"
# must not be treated as a preset. These are the unhyphenated names this repo
# actually uses, plus the ones removed by the hygiene pass so a regression
# that brings the invocation back still fails.
SHORT_PRESET_NAMES = {
    "all",
    "base",
    "ci",
    "coverage",
    "dev",
    "fast",
    "integration",
    "minimal",
    "release",
    "sanitizer",
    "stable",
    "unit",
    "verbose",
}
TOKEN = r"[A-Za-z][A-Za-z0-9_-]*"
PRESET_SPELLING = re.compile(r"^[a-z][a-z0-9]*(?:-[a-z0-9]+)*$")
PATTERNS = [
    re.compile(rf"--preset(?:=|\s+)(?P<name>{TOKEN})\b"),
    re.compile(rf"(?m)^\s*preset:\s*(?P<name>{TOKEN})\s*$"),
    re.compile(rf"""(?m)^[A-Z0-9_]*PRESET=["'](?P<name>{TOKEN})["']"""),
    re.compile(rf"""echo "(?P<name>{TOKEN})"\s*;;"""),
    # Python/default maps such as {"Darwin": "mac-ai", "Linux": "lin-ai"}.
    re.compile(rf"""["'](?:Darwin|Linux|Windows)["']\s*:\s*["'](?P<name>{TOKEN})["']"""),
]


def preset_names() -> set[str]:
    data = json.loads(PRESETS_PATH.read_text())
    names: set[str] = set()
    for kind in ("configurePresets", "buildPresets", "testPresets", "packagePresets"):
        for preset in data.get(kind, []):
            names.add(preset["name"])
    return names


def files():
    for item in SCAN_ROOTS:
        if item.is_file():
            yield item
            continue
        for path in item.rglob("*"):
            if path.is_file() and path.suffix.lower() in {".yml", ".yaml", ".sh", ".py", ".ps1", ".md"}:
                yield path


def interesting(token: str) -> bool:
    if not PRESET_SPELLING.match(token):
        return False
    return "-" in token or token in SHORT_PRESET_NAMES


def main() -> int:
    defined = preset_names()
    missing: dict[str, list[str]] = {}
    checked = 0
    for path in files():
        text = path.read_text(errors="ignore")
        # The broad quoted-string pattern is only applied to lines that already
        # talk about presets, so ordinary string literals are not preset names.
        for lineno, line in enumerate(text.splitlines(), 1):
            for pattern in PATTERNS:
                for match in pattern.finditer(line):
                    token = match.group("name")
                    if not interesting(token):
                        continue
                    checked += 1
                    if token not in defined:
                        rel = str(path.relative_to(ROOT))
                        missing.setdefault(token, []).append(f"{rel}:{lineno}")
    if missing:
        print("Undefined CMake presets referenced by workflows or scripts:")
        for name in sorted(missing):
            places = ", ".join(missing[name][:8])
            extra = "" if len(missing[name]) <= 8 else f" (+{len(missing[name]) - 8})"
            print(f"  {name}: {places}{extra}")
        return 1
    print(f"OK: {checked} literal preset references resolve "
          f"({len(defined)} defined presets)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
