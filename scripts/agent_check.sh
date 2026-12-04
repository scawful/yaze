#!/usr/bin/env bash
# agent_check.sh -- run every fast repo contract gate on the current working tree.
#
# Usage:
#   scripts/agent_check.sh [base-ref]      (default base: HEAD)
#
# Checks uncommitted AND untracked changes without touching the index, branch,
# or working tree: a throwaway commit object is built from a temporary index.
# Gates: editor guardrails (panels/, *_panel, dynamic_cast, legacy ImGui APIs,
# literal budget, panel admission, core naming, C++ hygiene), UI/UX lint on
# changed editor files, CMake source registration, and test registration.
#
# Exit codes: 0 all gates passed; 1 one or more gates failed; 2 usage error.

set -uo pipefail

ROOT="$(git rev-parse --show-toplevel 2>/dev/null)" || { echo "not a git repo" >&2; exit 2; }
cd "$ROOT"
BASE="${1:-HEAD}"
git rev-parse --verify -q "$BASE" >/dev/null || { echo "unknown base ref: $BASE" >&2; exit 2; }

TMP_INDEX="$(mktemp)"
trap 'rm -f "$TMP_INDEX"' EXIT
cp "$(git rev-parse --git-path index)" "$TMP_INDEX" 2>/dev/null || true
GIT_INDEX_FILE="$TMP_INDEX" git add -A >/dev/null 2>&1
TREE="$(GIT_INDEX_FILE="$TMP_INDEX" git write-tree)"
HEAD_COMMIT="$(git commit-tree "$TREE" -p "$(git rev-parse "$BASE")" -m agent_check)"

failed=()
run_gate() {
  local name="$1"
  shift
  local out
  if out="$("$@" 2>&1)"; then
    echo "[pass] $name"
  else
    echo "[FAIL] $name"
    printf '%s\n' "$out" | sed 's/^/    /' | head -40
    failed+=("$name")
  fi
}

run_gate "editor guardrails" bash scripts/dev/editor-guardrails.sh "$BASE" "$HEAD_COMMIT"

mapfile -t EDITOR_FILES < <(git diff --name-only --diff-filter=ACMR "$BASE" "$HEAD_COMMIT" -- 'src/app/editor/*.cc' 'src/app/editor/*.h')
if [[ ${#EDITOR_FILES[@]} -gt 0 ]]; then
  run_gate "ui/ux lint" python3 scripts/agents/ui-ux-lint.py --files "${EDITOR_FILES[@]}"
fi
run_gate "cmake source registration" python3 scripts/build_cleaner.py --dry-run --cmake-only
run_gate "test registration" python3 scripts/audit_test_registration.py

if [[ ${#failed[@]} -gt 0 ]]; then
  echo "agent_check: ${#failed[@]} gate(s) failed: ${failed[*]}"
  exit 1
fi
echo "agent_check: all gates passed"
