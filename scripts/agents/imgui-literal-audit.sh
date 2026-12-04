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

# pattern|baseline
# Ratcheted 2026-12-04 to measured master (bf2945f50) counts: the older Wave 7
# baselines had drifted below reality, so this gate failed on every tree and
# could not detect a new literal (ablation eval: 8/9 agent replicates added
# ImVec4/PushStyleColor literals unnoticed). Lower these after migrations.
EDITOR_CHECKS=(
  "\\bImVec4\\(|65"
  "\\bIM_COL32\\(|109"
  "\\bPushStyleColor\\(|2"
  "\\bPushStyleVar\\(|5"
  "\\bBeginDisabled\\(|50"
  "\\bPushID\\(|54"
  "\\bPushItemFlag\\(|0"
  "\\bPushFont\\(|0"
  "\\bPushItemWidth\\(|0"
  "\\bPushTextWrapPos\\(|49"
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
      failed=1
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

exit "$failed"
