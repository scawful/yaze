#!/usr/bin/env bash
# Guard source occurrences for common ImGui color and unscoped-guard debt patterns.
# This is a textual budget, not a semantic classification of every color.
# Baselines measured after Wave 4 UI/UX cleanup (DisabledScope / IdScope / Theme tokens).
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
CHECKS=(
  "\\bImVec4\\(|37"
  "\\bIM_COL32\\(|27"
  "\\bImGui::PushStyleColor\\(|0"
  "\\bImGui::PushStyleVar\\(|0"
  "\\bImGui::BeginDisabled\\(|125"
  "\\bImGui::PushID\\(|120"
)

count_pattern() {
  local pattern="$1"
  local matches status
  if matches="$(rg --count-matches "$pattern" src/app/editor --glob '*.cc' --glob '*.h')"; then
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
for entry in "${CHECKS[@]}"; do
  pattern="${entry%%|*}"
  baseline="${entry##*|}"
  count="$(count_pattern "$pattern")"
  if [[ "$count" -gt "$baseline" ]]; then
    echo "imgui-literal-audit: ${pattern} count ${count} exceeds baseline ${baseline}"
    rg --count-matches "$pattern" src/app/editor --glob '*.cc' --glob '*.h' \
      | sort -t: -k2 -nr | awk 'NR <= 15'
    failed=1
  else
    echo "imgui-literal-audit: ${pattern} ${count} (baseline ${baseline})"
  fi
done

exit "$failed"
