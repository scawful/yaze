#!/usr/bin/env python3
"""
audit_test_registration.py -- Test source registration integrity audit for YAZE.

For every test suite source discovered under test/ this tool checks that it either:
  1. Appears in at least one compiled source list in test/CMakeLists.txt, OR
  2. Has an explicit entry in the EXCLUSION_LIST below (with a documented reason).

Discovered naming patterns:
  *_test.cc, *_tests.cc, test_*.cc

Exit codes:
  0  -- all tracked test sources are either registered or explicitly excluded
  1  -- unregistered test sources detected (drift)
  2  -- usage error

Usage:
  python3 scripts/audit_test_registration.py [--verbose] [--json]

Self-tests (run when invoked via pytest or --self-test):
  python3 scripts/audit_test_registration.py --self-test
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

PROJECT_ROOT = Path(__file__).resolve().parent.parent
TEST_ROOT = PROJECT_ROOT / "test"
TEST_CMAKE = TEST_ROOT / "CMakeLists.txt"

# Naming patterns for suite sources (not helpers like gui_test_utils.cc).
TEST_SOURCE_GLOBS: tuple[str, ...] = ("*_test.cc", "*_tests.cc", "test_*.cc")

# ---------------------------------------------------------------------------
# Explicit exclusion list: test files intentionally NOT wired into CMakeLists.
# Prefer full relative-to-test-root paths. Bare filenames are allowed only for
# unique helper/entry-point names that are never duplicated under test/.
# ---------------------------------------------------------------------------
EXCLUSION_LIST: dict[str, str] = {
    # ---------------------------------------------------------------------------
    # Shared stubs / entry points -- NOT test suites themselves
    # ---------------------------------------------------------------------------
    # yaze_test.cc is the gtest main entry point included by all suites.
    "yaze_test.cc": "gtest main entry point; compiled into every suite target",
    # app_instance_stub.cc satisfies Application::Instance() for non-GUI tests.
    "app_instance_stub.cc": "shared link stub, not a test suite",
    # gui_test_utils.cc is helper code compiled into the GUI suite only.
    "gui_test_utils.cc": "GUI test helper compiled into yaze_test_gui",
    # The orphan WASM, deprecated rendering, legacy Controller and manual-probe
    # sources that used to be listed here were deleted in the 2026-09-27 test
    # debloat (docs/internal/testing/debloat-phase1-log.md). Nothing built
    # them. Add a new entry only with a reason, and prefer deleting dead tests.
}


def strip_cmake_comments(text: str) -> str:
    """Remove CMake `#` line comments, preserving `#` inside quotes."""
    out_lines: list[str] = []
    for line in text.splitlines():
        result: list[str] = []
        in_single = False
        in_double = False
        i = 0
        while i < len(line):
            ch = line[i]
            if ch == '"' and not in_single:
                in_double = not in_double
                result.append(ch)
            elif ch == "'" and not in_double:
                in_single = not in_single
                result.append(ch)
            elif ch == "#" and not in_single and not in_double:
                break
            else:
                result.append(ch)
            i += 1
        out_lines.append("".join(result))
    return "\n".join(out_lines)


def extract_source_list_from_cmake(cmake_path: Path) -> set[str]:
    """
    Return every relative-to-test-root path that appears as a literal string
    inside a set()/list(APPEND ...) call in cmake_path.

    Commented-out registrations are ignored so disabling a source in CMake
    cannot silently keep the integrity audit green.
    """
    if not cmake_path.exists():
        raise FileNotFoundError(f"CMakeLists not found: {cmake_path}")

    text = strip_cmake_comments(cmake_path.read_text(encoding="utf-8"))
    # Match any token that looks like a relative .cc path
    # Examples:
    #   unit/emu/emulator_test.cc
    #   ../src/cli/service/resources/resource_catalog.cc
    #   integration/dungeon_editor_test.cc
    paths: set[str] = set()
    for m in re.finditer(r"(?<!\$\{)(?<![a-zA-Z_])([\w./]+\.cc)\b", text):
        candidate = m.group(1)
        # Skip cmake built-in keywords disguised as paths
        if candidate.startswith("${") or "/" not in candidate:
            continue
        paths.add(candidate)
    return paths


def discover_test_sources(test_root: Path) -> list[Path]:
    """
    Find suite sources under test_root matching TEST_SOURCE_GLOBS.
    Returns paths relative to test_root.
    """
    results: set[Path] = set()
    for pattern in TEST_SOURCE_GLOBS:
        for p in test_root.rglob(pattern):
            parts = p.parts
            if any(part in {"build", "CMakeFiles", "_deps"} for part in parts):
                continue
            results.add(p.relative_to(test_root))
    return sorted(results)


def is_excluded(rel: Path) -> bool:
    """True if rel is in EXCLUSION_LIST by full path or unique bare filename."""
    rel_str = str(rel).replace("\\", "/")
    if rel_str in EXCLUSION_LIST:
        return True
    # Bare filename keys only match when the file lives at test/<name>.
    if rel.name in EXCLUSION_LIST and len(rel.parts) == 1:
        return True
    return False


def run_audit(verbose: bool = False) -> tuple[list[str], list[str]]:
    """
    Returns (unregistered, excluded) lists of relative path strings.
    """
    registered = extract_source_list_from_cmake(TEST_CMAKE)
    all_tests = discover_test_sources(TEST_ROOT)

    unregistered: list[str] = []
    excluded: list[str] = []

    for rel in all_tests:
        rel_str = str(rel).replace("\\", "/")
        if is_excluded(rel):
            excluded.append(rel_str)
            continue

        # Check if any registered path matches this relative path.
        found = False
        for reg in registered:
            reg_norm = reg.replace("\\", "/")
            if reg_norm.endswith(rel_str) or rel_str.endswith(reg_norm):
                found = True
                break

        if not found:
            unregistered.append(rel_str)
            if verbose:
                print(f"  [UNREGISTERED] {rel_str}")
        elif verbose:
            print(f"  [OK]           {rel_str}")

    return unregistered, excluded


# ---------------------------------------------------------------------------
# Self-tests
# ---------------------------------------------------------------------------

def _self_test_extract_source_list() -> None:
    """Verify the cmake parser extracts at least the well-known baseline tests."""
    sources = extract_source_list_from_cmake(TEST_CMAKE)
    required = [
        "unit/emu/emulator_test.cc",
        "unit/emu/step_controller_test.cc",
        "unit/emu/spc700_reset_test.cc",
        "integration/zelda3/dungeon_object_rendering_tests.cc",
        "integration/dungeon_editor_test.cc",
        "e2e/dungeon_e2e_tests.cc",
    ]
    missing = [r for r in required if not any(s.endswith(r) for s in sources)]
    assert not missing, f"cmake parser missed required sources: {missing}"
    print("  [PASS] cmake parser extracts known sources")


def _self_test_ignores_commented_registrations() -> None:
    """Commented-out .cc paths must not count as registered."""
    sample = """
set(YAZE_TEST_SRC
  unit/emu/emulator_test.cc
  # unit/emu/spc700_reset_test.cc
  unit/emu/step_controller_test.cc
)
"""
    tmp = TEST_ROOT / "_audit_comment_probe_CMakeLists.txt"
    try:
        tmp.write_text(sample, encoding="utf-8")
        sources = extract_source_list_from_cmake(tmp)
    finally:
        if tmp.exists():
            tmp.unlink()
    assert "unit/emu/emulator_test.cc" in sources
    assert "unit/emu/step_controller_test.cc" in sources
    assert "unit/emu/spc700_reset_test.cc" not in sources, sources
    print("  [PASS] commented-out registrations are ignored")


def _self_test_discovery_naming_patterns() -> None:
    """Discovery must include *_tests.cc and test_*.cc, not only *_test.cc.

    Checked against a synthetic tree: the repository has had no test_*.cc
    sources since afe21eff5, so asserting on the real tree tested its contents
    rather than the discovery globs.
    """
    import tempfile

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for rel in ("unit/foo_test.cc", "e2e/bar_tests.cc", "integration/test_baz.cc",
                    "build/ignored_test.cc", "unit/helper.cc"):
            (root / rel).parent.mkdir(parents=True, exist_ok=True)
            (root / rel).write_text("", encoding="utf-8")
        discovered = {str(p).replace("\\", "/") for p in discover_test_sources(root)}
    expected = {"unit/foo_test.cc", "e2e/bar_tests.cc", "integration/test_baz.cc"}
    assert discovered == expected, discovered
    print("  [PASS] discovery includes *_tests.cc and test_*.cc")


def _self_test_exclusion_list() -> None:
    """Verify every key in EXCLUSION_LIST is either a filename or an existing path."""
    for key in EXCLUSION_LIST:
        # Key should end in .cc and be non-empty
        assert key.endswith(".cc"), f"Bad exclusion key (must end in .cc): {key!r}"
        assert len(key) > 3, f"Suspiciously short exclusion key: {key!r}"
    print("  [PASS] exclusion list is well-formed")


def _self_test_no_unregistered_after_registration() -> None:
    """After registering the known tests, the audit must report zero unregistered."""
    unregistered, _ = run_audit(verbose=False)
    if unregistered:
        print(f"  [FAIL] Audit found unregistered tests: {unregistered}")
        sys.exit(1)
    print("  [PASS] no unregistered test sources detected")


def run_self_tests() -> int:
    print("Running audit_test_registration self-tests...")
    try:
        _self_test_extract_source_list()
        _self_test_ignores_commented_registrations()
        _self_test_discovery_naming_patterns()
        _self_test_exclusion_list()
        _self_test_no_unregistered_after_registration()
    except AssertionError as exc:
        print(f"  [FAIL] {exc}")
        return 1
    print("All self-tests passed.")
    return 0


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def main() -> int:
    parser = argparse.ArgumentParser(
        description="Audit test source registration against test/CMakeLists.txt.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    parser.add_argument("--verbose", "-v", action="store_true",
                        help="Print status for every discovered test file")
    parser.add_argument("--json", action="store_true",
                        help="Output results as JSON to stdout")
    parser.add_argument("--self-test", action="store_true",
                        help="Run built-in self-tests and exit")
    args = parser.parse_args()

    if args.self_test:
        return run_self_tests()

    try:
        unregistered, excluded = run_audit(verbose=args.verbose)
    except FileNotFoundError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    if args.json:
        print(json.dumps({
            "unregistered": unregistered,
            "excluded": excluded,
            "ok": len(unregistered) == 0,
        }, indent=2))
    else:
        if unregistered:
            print(f"\n❌ {len(unregistered)} unregistered test source(s) detected:")
            for u in unregistered:
                print(f"   {u}")
            print("\nAdd each file to test/CMakeLists.txt in the correct source list,")
            print("or add it to EXCLUSION_LIST in scripts/audit_test_registration.py")
            print("with a documented reason.")
        else:
            count = len(excluded)
            print(f"✅ All test sources registered ({count} file(s) explicitly excluded).")

    return 1 if unregistered else 0


if __name__ == "__main__":
    raise SystemExit(main())
