#!/usr/bin/env bash
# Audit and clean up redundant local Yaze binaries, old channel releases, and
# legacy updater stores. Dry-run by default; pass --apply to execute deletions.
#
# Never touches active `current`/`previous` channel targets or dirty/unmerged
# git worktrees. Prefers macOS Trash (`trash` / `agent-delete`) when available.
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$script_dir/../.." && pwd)"
installer="$repo_root/scripts/install-nightly-local.sh"

apply=0
include_legacy=0
keep_releases="${YAZE_KEEP_RELEASES:-3}"

usage() {
  cat <<'USAGE'
Usage: yaze-clean-local.sh [--apply] [--include-legacy] [--keep N]

Default mode is dry-run (prints what would be cleaned and reclaimed).
  --apply           Perform pruning/cleanup (moves legacy bundles to Trash when available)
  --include-legacy  Also clean superseded legacy stores (~/.yaze/qualified,
                    ~/.yaze/rollback*, ~/.yaze/nightly, /Applications/.yaze-before-*,
                    /Applications/yaze-Backups, ~/Applications/Yaze Releases)
  --keep N          Keep newest N releases per channel (default: YAZE_KEEP_RELEASES=3)
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --apply) apply=1; shift ;;
    --include-legacy) include_legacy=1; shift ;;
    --keep) keep_releases="${2:-3}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "[yaze-clean] Unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

size_of() {
  du -sh "$1" 2>/dev/null | awk '{print $1}'
}

safe_remove() {
  local target="$1"
  [[ -e "$target" || -L "$target" ]] || return 0
  if (( apply == 0 )); then
    printf '  [dry-run] remove %s (%s)\n' "$target" "$(size_of "$target")"
    return 0
  fi
  if command -v trash >/dev/null 2>&1; then
    trash "$target"
    printf '  [trashed] %s\n' "$target"
  elif command -v agent-delete >/dev/null 2>&1; then
    agent-delete "$target"
    printf '  [trashed] %s\n' "$target"
  else
    rm -rf "$target"
    printf '  [removed] %s\n' "$target"
  fi
}

echo "=== 1. Local channel releases (~/.local/yaze) ==="
for channel in dev daily release; do
  prefix="$HOME/.local/yaze/$channel"
  releases_dir="$prefix/releases"
  [[ -d "$releases_dir" ]] || continue
  count="$(find "$releases_dir" -mindepth 1 -maxdepth 1 -type d ! -name '*.failed' | wc -l | tr -d ' ')"
  printf 'Channel %-7s: %s release(s), total %s\n' "$channel" "$count" "$(size_of "$prefix")"
  if (( apply == 1 )); then
    YAZE_CHANNEL="$channel" YAZE_NIGHTLY_PREFIX="$prefix" YAZE_KEEP_RELEASES="$keep_releases" \
      "$installer" --prune "$keep_releases"
  else
    if (( count > keep_releases )); then
      printf '  [dry-run] would prune ~%d older release(s) (keeping current, previous, newest %d)\n' \
        "$((count - keep_releases))" "$keep_releases"
    fi
  fi
done

echo ""
echo "=== 2. PATH z3ed / yaze binary inventory ==="
while IFS= read -r bin_path; do
  [[ -n "$bin_path" ]] || continue
  resolved="$(realpath "$bin_path" 2>/dev/null || readlink "$bin_path" 2>/dev/null || echo "$bin_path")"
  printf '  %s -> %s\n' "$bin_path" "$resolved"
done < <(which -a z3ed yaze 2>/dev/null | awk '!seen[$0]++' || true)

echo ""
echo "=== 3. Legacy / superseded local stores ==="
legacy_targets=(
  "$HOME/.yaze/rollback"
  "$HOME/.yaze/rollbacks"
  "$HOME/.yaze/nightly"
  "$HOME/Applications/Yaze Releases"
  "/Applications/yaze-Backups"
)
# Preserve ~/.yaze/qualified/latest (and its target pin) while cleaning unreferenced copies.
if [[ -d "$HOME/.yaze/qualified" ]]; then
  qualified_pin=""
  if [[ -L "$HOME/.yaze/qualified/latest" || -d "$HOME/.yaze/qualified/latest" ]]; then
    qualified_pin="$(cd -P "$HOME/.yaze/qualified/latest" 2>/dev/null && pwd || true)"
  fi
  for qdir in "$HOME/.yaze/qualified"/*; do
    [[ -d "$qdir" && ! -L "$qdir" ]] || continue
    qreal="$(cd -P "$qdir" 2>/dev/null && pwd || true)"
    if [[ -n "$qualified_pin" && "$qreal" == "$qualified_pin" ]]; then
      printf '  [keep-pin] %s (%s)\n' "$qdir" "$(size_of "$qdir")"
      continue
    fi
    legacy_targets+=("$qdir")
  done
fi
shopt -s nullglob
for before_app in /Applications/.yaze-before-*.app "$HOME"/Applications/.yaze-before-*.app; do
  legacy_targets+=("$before_app")
done
shopt -u nullglob

found_legacy=0
for item in "${legacy_targets[@]}"; do
  if [[ -e "$item" || -L "$item" ]]; then
    found_legacy=1
    if (( include_legacy == 1 )); then
      safe_remove "$item"
    else
      printf '  [legacy] %s (%s) — pass --include-legacy --apply to clean\n' "$item" "$(size_of "$item")"
    fi
  fi
done
if (( found_legacy == 0 )); then
  echo "  None found."
fi

echo ""
echo "=== 4. Build caches (~/.yaze/{dev,daily}) ==="
for cache_dir in "$HOME/.yaze/dev"/build-* "$HOME/.yaze/daily"/build-*; do
  [[ -d "$cache_dir" ]] || continue
  owner="$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$cache_dir/CMakeCache.txt" 2>/dev/null | head -n 1)"
  status="ok"
  if [[ -n "$owner" && ! -d "$owner" ]]; then
    status="ORPHANED source ($owner)"
  fi
  printf '  %s (%s) -> %s [%s]\n' "$cache_dir" "$(size_of "$cache_dir")" "${owner:-unknown}" "$status"
done

if (( apply == 0 )); then
  echo ""
  echo "[yaze-clean] Dry-run complete. Re-run with --apply (and optionally --include-legacy) to clean."
fi
