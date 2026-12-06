#!/usr/bin/env bash
# Pre-push validation script for yaze.
# Fast-by-default checks with change-aware UI regression coverage.
# Always runs the ROM guard (scripts/check-no-roms.sh) first; it has no skip flag.
#
# Usage:
#   scripts/pre-push.sh [--skip-tests] [--skip-format] [--skip-build] [--skip-ui-regression] [--build-dir <dir>]
#
# Options:
#   --skip-tests          Skip unit smoke tests and UI regression tests
#   --skip-format         Skip format-check target
#   --skip-build          Skip build verification
#   --skip-ui-regression  Skip change-aware UI regression tests
#   --build-dir <dir>     Build directory to use (default: build)
#   --help                Show this help text
#
# A passing scripts/remote/mm-test.sh test run of HEAD (build/remote-mm/*/summary.txt)
# replaces the local build and smoke tests. Pure documentation pushes also skip
# C++ build/smoke while still running the ROM guard and registration checks.
#
# Env:
#   YAZE_PREPUSH_BUILD_DIR   Build directory override
#   YAZE_PREPUSH_TIMEOUT     Test timeout in seconds (default: 120)
#   YAZE_PREPUSH_SMOKE_FILTER
#   YAZE_PREPUSH_UI_FILTER

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/lib/clang_tools.sh
source "${SCRIPT_DIR}/lib/clang_tools.sh"

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

SKIP_TESTS=false
SKIP_FORMAT=false
SKIP_BUILD=false
SKIP_UI_REGRESSION=false
BUILD_DIR="${YAZE_PREPUSH_BUILD_DIR:-build}"
TEST_TIMEOUT="${YAZE_PREPUSH_TIMEOUT:-120}"
SMOKE_TEST_FILTER="${YAZE_PREPUSH_SMOKE_FILTER:-WorkspaceWindowManagerPolicyTest.*}"
UI_TEST_FILTER="${YAZE_PREPUSH_UI_FILTER:-WorkspaceWindowManagerPolicyTest.*:UserSettingsLayoutDefaultsTest.*:LayoutPresetsTest.*:AnimatorTest.*}"

print_header() { echo -e "\n${BLUE}=== $1 ===${NC}"; }
print_ok() { echo -e "${GREEN}[ok] $1${NC}"; }
print_err() { echo -e "${RED}[err] $1${NC}"; }
print_warn() { echo -e "${YELLOW}[warn] $1${NC}"; }
print_info() { echo -e "${BLUE}[info] $1${NC}"; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --skip-tests)
      SKIP_TESTS=true
      shift
      ;;
    --skip-format)
      SKIP_FORMAT=true
      shift
      ;;
    --skip-build)
      SKIP_BUILD=true
      shift
      ;;
    --skip-ui-regression)
      SKIP_UI_REGRESSION=true
      shift
      ;;
    --build-dir)
      BUILD_DIR="$2"
      shift 2
      ;;
    --help|-h)
      sed -n '1,28p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      print_err "Unknown option: $1"
      exit 4
      ;;
  esac
done

check_git_repo() {
  if ! git rev-parse --git-dir >/dev/null 2>&1; then
    print_err "Not in a git repository"
    exit 4
  fi
}

check_cmake_configured() {
  if [[ ! -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    print_warn "Build directory not configured: $BUILD_DIR"
    print_info "Configure first: cmake --preset dev"
    return 1
  fi
  return 0
}

# A passing scripts/remote/mm-test.sh test run of exactly HEAD stands in for the
# local build and smoke tests, so checkouts that build on the Windows box can push.
use_remote_proof() {
  local head summary clean
  head="$(git rev-parse HEAD)"
  for summary in build/remote-mm/*/summary.txt; do
    [[ -f "$summary" ]] || continue
    clean="$(tr -d '\r' < "$summary")"
    if grep -qx "sha=$head" <<< "$clean" && grep -qx "exit=0" <<< "$clean" \
        && ! grep -qx "mode=build" <<< "$clean"; then
      # A successful remote process can still select zero tests. Check actual
      # cases, including older receipts produced before that harness guard.
      if ! python3 - "${summary%/summary.txt}/junit.xml" <<'PY'
import sys
import xml.etree.ElementTree as ET
try:
    cases = list(ET.parse(sys.argv[1]).getroot().iter("testcase"))
    failed = any(c.find("failure") is not None or c.find("error") is not None
                 or c.get("status") == "fail" for c in cases)
    passed = any(c.find("skipped") is None
                 and c.get("status") not in ("notrun", "disabled")
                 and c.get("result") != "skipped" for c in cases)
    sys.exit(0 if passed and not failed else 1)
except (OSError, ET.ParseError):
    sys.exit(1)
PY
      then
        continue
      fi
      print_ok "Remote proof for ${head:0:9}: ${summary%/summary.txt} ($(grep -m1 '^mode=' <<< "$clean"))"
      return 0
    fi
  done
  return 1
}

run_with_timeout() {
  local timeout_s="$1"
  shift
  if command -v timeout >/dev/null 2>&1; then
    timeout "$timeout_s" "$@"
    return $?
  fi
  if command -v gtimeout >/dev/null 2>&1; then
    gtimeout "$timeout_s" "$@"
    return $?
  fi

  print_warn "timeout utility not found; running without timeout"
  "$@"
}

resolve_test_binary() {
  local name="$1"
  local candidates=(
    "$BUILD_DIR/bin/Debug/$name"
    "$BUILD_DIR/bin/RelWithDebInfo/$name"
    "$BUILD_DIR/bin/Release/$name"
    "$BUILD_DIR/bin/$name"
    "build_ai/bin/Debug/$name"
    "build_ai/bin/RelWithDebInfo/$name"
    "build_ai/bin/Release/$name"
    "build_ai/bin/$name"
  )

  local c
  for c in "${candidates[@]}"; do
    if [[ -x "$c" ]]; then
      echo "$c"
      return 0
    fi
  done
  return 1
}

test_filter_selects_tests() {
  local test_bin="$1"
  local test_filter="$2"
  local positive_filter="${test_filter%%-*}"
  local filter_component
  local listed_tests
  local filter_components=()

  IFS=':' read -r -a filter_components <<<"$positive_filter"
  for filter_component in "${filter_components[@]}"; do
    if [[ -z "$filter_component" ]]; then
      continue
    fi
    if ! listed_tests="$(run_with_timeout "$TEST_TIMEOUT" "$test_bin" \
        --gtest_list_tests --gtest_filter="$filter_component" 2>&1)"; then
      print_err "Unable to list tests for filter: $filter_component"
      return 1
    fi
    if ! grep -Eq '^[^[:space:]].*\.$' <<<"$listed_tests"; then
      print_err "Test filter component selected no tests: $filter_component"
      return 1
    fi
  done
  return 0
}

collect_changed_files() {
  local base=""

  if git rev-parse --verify '@{upstream}' >/dev/null 2>&1; then
    base="$(git merge-base HEAD '@{upstream}' 2>/dev/null || true)"
  fi

  if [[ -n "$base" ]]; then
    git diff --name-only --diff-filter=ACMR "$base"...HEAD
  elif git rev-parse --verify HEAD~1 >/dev/null 2>&1; then
    git diff --name-only --diff-filter=ACMR HEAD~1...HEAD
  fi

  git diff --cached --name-only --diff-filter=ACMR
  git diff --name-only --diff-filter=ACMR
}

has_build_relevant_changes() {
  local files=("$@")
  if [[ ${#files[@]} -eq 0 ]]; then
    return 0
  fi
  local f
  for f in "${files[@]}"; do
    case "$f" in
      docs/*|*.md|*.txt|LICENSE|NOTICE|CITATION.cff)
        ;;
      *)
        return 0
        ;;
    esac
  done
  return 1
}

select_prepush_test_layer() {
  local files=("$@")
  if [[ ${#files[@]} -eq 0 ]]; then
    echo "full"
    return 0
  fi
  local layer="core"
  local f
  for f in "${files[@]}"; do
    case "$f" in
      docs/*|*.md|*.txt|LICENSE|NOTICE|CITATION.cff)
        ;;
      src/util/*|src/rom/*|src/core/*|src/zelda3/*|\
      test/unit/util/*|test/unit/rom/*|test/unit/core/*|test/unit/zelda3/*|test/unit/gfx/*)
        # Keep layer at core or cli if already elevated to cli
        ;;
      src/cli/*|test/unit/cli/*|test/cli/*)
        if [[ "$layer" == "core" ]]; then
          layer="cli"
        fi
        ;;
      *)
        echo "full"
        return 0
        ;;
    esac
  done
  echo "$layer"
}

has_ui_workflow_changes() {
  local files=("$@")
  local f
  for f in "${files[@]}"; do
    case "$f" in
      src/app/editor/menu/activity_bar.cc|src/app/editor/menu/activity_bar.h|\
      src/app/editor/menu/right_drawer_manager.cc|src/app/editor/menu/right_drawer_manager.h|\
      src/app/editor/system/panel_manager.h|\
      src/app/editor/system/workspace/workspace_window_manager.cc|\
      src/app/editor/system/workspace/workspace_window_manager.h|\
      src/app/editor/system/workspace/workspace_window_manager_state.cc|\
      src/app/editor/system/workspace/workspace_window_manager_support.cc|\
      src/app/editor/system/workspace_window_manager.h|\
      src/app/editor/dungeon/dungeon_editor_v2.cc|src/app/editor/dungeon/dungeon_editor_v2.h|\
      src/app/editor/dungeon/workspace/dungeon_workbench_content.cc|src/app/editor/dungeon/workspace/dungeon_workbench_content.h|\
      src/app/gui/widgets/themed_widgets.cc|src/app/gui/widgets/themed_widgets.h|\
      src/app/gui/core/ui_config.h|\
      src/app/gui/animation/animator.cc|src/app/gui/animation/animator.h|\
      test/unit/editor/workspace_window_manager_policy_test.cc|\
      test/unit/editor/user_settings_layout_defaults_test.cc|\
      test/unit/editor/layout_presets_test.cc|\
      test/unit/gui/animator_test.cc)
        return 0
        ;;
    esac
  done
  return 1
}

run_rom_guard() {
  print_header "ROM Guard"
  local guard refs rc=0
  guard="$(dirname "${BASH_SOURCE[0]}")/check-no-roms.sh"
  if [[ -t 0 ]]; then
    bash "$guard" HEAD || rc=$?
  else
    # Git supplies pushed refs, but direct non-interactive calls have empty stdin.
    # Those calls still need a HEAD scan before any build checks.
    refs="$(cat)"
    if [[ -n "$refs" ]]; then
      printf '%s\n' "$refs" | bash "$guard" --pre-push || rc=$?
    else
      bash "$guard" HEAD || rc=$?
    fi
  fi
  if [[ $rc -ne 0 ]]; then
    print_err "ROM guard failed. Do not bypass it with --no-verify."
    exit 5
  fi
  print_ok "No ROM files or pre-purge history"
}

main() {
  print_header "Pre-Push Validation"
  check_git_repo
  run_rom_guard

  local start_time
  start_time="$(date +%s)"

  CHANGED_FILES=()
  local changed_file
  while IFS= read -r changed_file; do
    CHANGED_FILES+=("$changed_file")
  done < <(collect_changed_files | sed '/^$/d' | sort -u)
  print_info "Changed files considered: ${#CHANGED_FILES[@]}"

  local docs_only=false
  if [[ ${#CHANGED_FILES[@]} -gt 0 ]] && ! has_build_relevant_changes "${CHANGED_FILES[@]}"; then
    docs_only=true
    print_info "Docs-only change set detected; skipping C++ build and smoke tests"
    SKIP_BUILD=true
    SKIP_TESTS=true
  fi

  if [[ "$SKIP_BUILD" == false ]] && use_remote_proof; then
    SKIP_BUILD=true
    SKIP_TESTS=true
  fi

  # Formatting and existing test binaries do not need a configured CMake build.
  if [[ "$SKIP_BUILD" == false ]] && ! check_cmake_configured; then
    exit 4
  fi

  # ── Step 0: Source & test registration audits (fast, no build required) ──
  print_header "Step 0/4: Registration Integrity"
  # Use the script's exit status (not stdout grepping). build_cleaner returns
  # non-zero in --dry-run mode when CMake source lists would change.
  if ! python3 scripts/build_cleaner.py --dry-run --cmake-only; then
    print_err "CMake source-list drift detected. Run: python3 scripts/build_cleaner.py --cmake-only"
    exit 5
  fi
  print_ok "CMake source lists: no drift"
  if ! python3 scripts/audit_test_registration.py; then
    print_err "Test registration drift detected. See output above."
    exit 5
  fi
  print_ok "Test registration: all sources accounted for"
  if ! python3 scripts/audit_test_registration.py --self-test; then
    print_err "Test registration audit self-test failed. See output above."
    exit 5
  fi
  print_ok "Test registration audit self-test passed"

  local prepush_layer="full"
  if [[ "$docs_only" == false ]]; then
    prepush_layer="$(select_prepush_test_layer "${CHANGED_FILES[@]}")"
    if [[ "$prepush_layer" != "full" ]]; then
      print_info "Change-aware test layer: ${prepush_layer} (skipping unrelated editor/GUI test rebuild)"
    fi
  fi

  if [[ "$SKIP_BUILD" == false ]]; then
    print_header "Step 1/4: Build Verification"
    local jobs="${YAZE_BUILD_JOBS:-${CMAKE_BUILD_PARALLEL_LEVEL:-4}}"
    local build_targets=(yaze_test_unit)
    if [[ "$prepush_layer" == "core" ]]; then
      build_targets=(yaze_test_core)
    elif [[ "$prepush_layer" == "cli" ]]; then
      build_targets=(yaze_test_core yaze_test_cli)
    fi
    print_info "Building ${build_targets[*]} (jobs=$jobs)"
    if ! cmake --build "$BUILD_DIR" --target "${build_targets[@]}" --parallel "$jobs"; then
      print_err "Build failed"
      exit 1
    fi
    print_ok "Build passed"
  elif [[ "$docs_only" == true ]]; then
    print_warn "Skipping build verification (docs-only push)"
  else
    print_warn "Skipping build verification (--skip-build)"
  fi

  if [[ "$SKIP_TESTS" == false ]]; then
    print_header "Step 2/4: Unit Smoke Tests"

    local smoke_bin=""
    local effective_smoke_filter="$SMOKE_TEST_FILTER"
    if [[ "$prepush_layer" == "core" ]]; then
      smoke_bin="$(resolve_test_binary yaze_test_core || true)"
      if [[ -z "${YAZE_PREPUSH_SMOKE_FILTER:-}" ]]; then
        effective_smoke_filter="FlagTest.*"
      fi
    elif [[ "$prepush_layer" == "cli" ]]; then
      smoke_bin="$(resolve_test_binary yaze_test_cli || true)"
      if [[ -z "${YAZE_PREPUSH_SMOKE_FILTER:-}" ]]; then
        effective_smoke_filter="OverworldTile16Catalog*"
      fi
    fi
    if [[ -z "$smoke_bin" ]]; then
      smoke_bin="$(resolve_test_binary yaze_test_unit || true)"
    fi
    if [[ -z "$smoke_bin" ]]; then
      smoke_bin="$(resolve_test_binary yaze_test || true)"
    fi
    if [[ -z "$smoke_bin" ]]; then
      print_err "Could not locate yaze test binary"
      print_info "Expected e.g. $BUILD_DIR/bin/Debug/yaze_test_unit"
      exit 2
    fi

    print_info "Running smoke filter: $effective_smoke_filter ($smoke_bin)"
    if ! test_filter_selects_tests "$smoke_bin" "$effective_smoke_filter"; then
      print_err "Smoke filter validation failed: $effective_smoke_filter"
      exit 2
    fi
    if ! run_with_timeout "$TEST_TIMEOUT" "$smoke_bin" \
        --gtest_filter="$effective_smoke_filter" --gtest_brief=1; then
      print_err "Unit smoke tests failed"
      exit 2
    fi
    print_ok "Unit smoke tests passed"
  elif [[ "$docs_only" == true ]]; then
    print_warn "Skipping unit smoke tests (docs-only push)"
  else
    print_warn "Skipping unit smoke tests (--skip-tests)"
  fi

  if [[ "$SKIP_FORMAT" == false ]]; then
    print_header "Step 3/4: Code Formatting"

    local cpp_changed=()
    local f
    for f in "${CHANGED_FILES[@]}"; do
      case "$f" in
        *.cc|*.cpp|*.cxx|*.h|*.hpp|*.hh)
          if [[ -f "$f" ]]; then
            cpp_changed+=("$f")
          fi
          ;;
      esac
    done

    if [[ ${#cpp_changed[@]} -eq 0 ]]; then
      print_info "No changed C/C++ files detected; skipping format check"
    else
      local clang_fmt
      clang_fmt="$(yaze_find_clang_format || true)"
      if [[ -z "$clang_fmt" ]]; then
        print_err "clang-format not found"
        exit 3
      fi
      yaze_warn_clang_version "$clang_fmt" clang-format

      print_info "Checking formatting for ${#cpp_changed[@]} changed C/C++ files"
      if ! "$clang_fmt" --dry-run --Werror --style=file "${cpp_changed[@]}"; then
        print_err "Code formatting check failed for changed files"
        print_info "Fix with: scripts/lint.sh fix"
        exit 3
      fi
      print_ok "Code formatting passed"
    fi
  else
    print_warn "Skipping format check (--skip-format)"
  fi

  if [[ "$SKIP_TESTS" == true || "$SKIP_UI_REGRESSION" == true ]]; then
    if [[ "$SKIP_UI_REGRESSION" == true ]]; then
      print_warn "Skipping UI regression tests (--skip-ui-regression)"
    fi
  else
    print_header "Step 4/4: UI Regression (Change-Aware)"
    if has_ui_workflow_changes "${CHANGED_FILES[@]}"; then
      local ui_bin=""
      ui_bin="$(resolve_test_binary yaze_test_unit || true)"
      if [[ -z "$ui_bin" ]]; then
        ui_bin="$(resolve_test_binary yaze_test || true)"
      fi
      if [[ -z "$ui_bin" ]]; then
        print_err "Could not locate yaze test binary for UI regression"
        exit 2
      fi

      print_info "Detected panel/workflow-related changes"
      print_info "Running UI filter: $UI_TEST_FILTER"
      if ! test_filter_selects_tests "$ui_bin" "$UI_TEST_FILTER"; then
        print_err "UI filter validation failed: $UI_TEST_FILTER"
        exit 2
      fi
      if ! run_with_timeout "$TEST_TIMEOUT" "$ui_bin" \
          --gtest_filter="$UI_TEST_FILTER" --gtest_brief=1; then
        print_err "UI regression tests failed"
        exit 2
      fi
      print_ok "UI regression tests passed"
    else
      print_info "No panel/workflow files changed; skipping UI regression step"
    fi
  fi

  local end_time
  end_time="$(date +%s)"
  local duration=$((end_time - start_time))

  print_header "Pre-Push Validation Complete"
  print_ok "All checks passed in ${duration}s"
}

main "$@"
