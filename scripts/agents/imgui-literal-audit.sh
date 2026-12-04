#!/usr/bin/env bash
# Guard source occurrences for common ImGui color and unscoped-guard debt patterns.
# This is a textual budget, not a semantic classification of every color.
# Baselines measured after Wave 7 UI/UX cleanup (closing `using namespace ImGui`
# loopholes in editor + TextWrapScope migration).
# Baselines are the current debt. Lower them after a migration; do not raise
# them to admit new literals. Theme tokens, StyleColorGuard, DisabledScope, and
# IdScope are the path.

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

if ! command -v rg >/dev/null 2>&1; then
  echo "error: ripgrep (rg) is required" >&2
  exit 1
fi

# With --base-ref, the PR gate rejects per-file increases. The no-argument
# maintenance audit continues to enforce the original whole-tree budgets.
base_ref=""
if [[ $# -gt 0 ]]; then
  if [[ $# -ne 2 || "$1" != "--base-ref" ]]; then
    echo "Usage: $0 [--base-ref <commit>]" >&2
    exit 2
  fi
  base_ref="$(git rev-parse --verify "$2^{commit}")"
fi

# pattern|baseline
EDITOR_CHECKS=(
  "\\bImVec4\\(|19"
  "\\bIM_COL32\\(|18"
  "\\bPushStyleColor\\(|0"
  "\\bPushStyleVar\\(|0"
  "\\bBeginDisabled\\(|18"
  "\\bPushID\\(|11"
  "\\bPushItemFlag\\(|0"
  "\\bPushFont\\(|0"
  "\\bPushItemWidth\\(|0"
  "\\bPushTextWrapPos\\(|19"
)

GUI_CHECKS=(
  "\\bImGui::PushStyleColor\\(|15"
  "\\bImGui::PushStyleVar\\(|11"
  "\\bImGui::BeginDisabled\\(|0"
  "\\bImGui::PushID\\(|0"
  "\\bImGui::PushItemFlag\\(|0"
  "\\bImGui::PushFont\\(|0"
  "\\bImGui::PushItemWidth\\(|1"
  "\\bImGui::PushTextWrapPos\\(|0"
)

count_pattern() {
  local pattern="$1"
  local target_dir="$2"
  shift 2
  local matches status
  if matches="$(rg --count-matches "$pattern" "$target_dir" "$@")"; then
    printf '%s\n' "$matches" | awk -F: '{s+=$NF} END {print s+0}'
  else
    status=$?
    if [[ "$status" -eq 1 ]]; then
      printf '0\n'
    else
      return "$status"
    fi
  fi
}

failed=0

run_check_group() {
  local label="$1"
  local target_dir="$2"
  local check_count="$3"
  shift 3
  local entries=("${@:1:$check_count}")
  shift "$check_count"
  local globs=("$@")

  for entry in "${entries[@]}"; do
    local pattern="${entry%%|*}"
    local baseline="${entry##*|}"
    local count
    count="$(count_pattern "$pattern" "$target_dir" "${globs[@]}")"
    if [[ "$count" -gt "$baseline" ]]; then
      echo "imgui-literal-audit (${label}): ${pattern} count ${count} exceeds baseline ${baseline}"
      rg --count-matches "$pattern" "$target_dir" "${globs[@]}" \
        | sort -t: -k2 -nr | awk 'NR <= 15'
      if [[ -z "$base_ref" ]]; then failed=1; fi
    else
      echo "imgui-literal-audit (${label}): ${pattern} ${count} (baseline ${baseline})"
    fi
  done
}

run_check_group "editor" "src/app/editor" "${#EDITOR_CHECKS[@]}" "${EDITOR_CHECKS[@]}" \
  --glob '*.cc' --glob '*.h'

run_check_group "gui" "src/app/gui" "${#GUI_CHECKS[@]}" "${GUI_CHECKS[@]}" \
  --glob '*.cc' --glob '*.h' \
  --glob '!**/style_guard.h' \
  --glob '!**/imgui_memory_editor.h' \
  --glob '!**/widget_id_registry.cc'

if [[ -n "$base_ref" ]]; then
  echo "Whole-tree debt above is informational; original budgets remain unchanged."
  editor_args=()
  for entry in "${EDITOR_CHECKS[@]}"; do
    editor_args+=(--pattern "${entry%%|*}")
  done
  gui_args=()
  for entry in "${GUI_CHECKS[@]}"; do
    gui_args+=(--pattern "${entry%%|*}")
  done
  python3 scripts/agents/imgui-debt-delta.py --base-ref "$base_ref" \
    --root src/app/editor "${editor_args[@]}" || failed=1
  python3 scripts/agents/imgui-debt-delta.py --base-ref "$base_ref" \
    --root src/app/gui "${gui_args[@]}" --exclude style_guard.h \
    --exclude imgui_memory_editor.h --exclude widget_id_registry.cc || failed=1
fi

exit "$failed"
