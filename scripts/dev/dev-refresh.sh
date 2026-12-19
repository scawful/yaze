#!/usr/bin/env bash
# Fast UI / QoL dev iteration loop for Yaze Dev.app.
#
# Reuses the configured build directory matching the current worktree (skipping
# CMake reconfigure and z3ed rebuild unless --with-cli is passed), updates
# ~/.local/yaze/dev/current + ~/Applications/Yaze Dev.app, prunes old dev
# releases to keep N=3, and optionally relaunches the app.
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$script_dir/../.." && pwd)"
source_repo="${YAZE_NIGHTLY_SOURCE_REPO:-$repo_root}"
build_dir="${YAZE_NIGHTLY_BUILD_DIR:-}"
with_cli=0
qualify=0
relaunch=0
relaunch_arg=""

usage() {
  cat <<'USAGE'
Usage: dev-refresh.sh [--with-cli] [--qualify] [--relaunch [ROM_OR_PROJECT]] [--build-dir PATH]

Fast Lane 1 iteration for small UI/QoL edits:
  --with-cli         Also rebuild z3ed (default: yaze target only if z3ed exists)
  --qualify          Run site-local verify-render fixture before activating
  --relaunch [PATH]  Quit any running Yaze Dev instance and reopen Yaze Dev.app
  --build-dir PATH   Explicit CMake build dir (auto-detected under ~/.yaze/dev by default)
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --with-cli) with_cli=1; shift ;;
    --qualify) qualify=1; shift ;;
    --build-dir) build_dir="${2:-}"; shift 2 ;;
    --relaunch)
      relaunch=1
      if [[ $# -ge 2 && "${2:-}" != --* ]]; then
        relaunch_arg="$2"
        shift 2
      else
        shift
      fi
      ;;
    -h|--help) usage; exit 0 ;;
    *) echo "[dev-refresh] Unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

# Auto-detect an existing build directory under ~/.yaze/dev whose
# CMAKE_HOME_DIRECTORY matches source_repo so we reuse warm incremental caches.
if [[ -z "$build_dir" && -d "$HOME/.yaze/dev" ]]; then
  for candidate in "$HOME/.yaze/dev"/build-*; do
    [[ -f "$candidate/CMakeCache.txt" ]] || continue
    owner="$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$candidate/CMakeCache.txt" | head -n 1)"
    if [[ -n "$owner" && "$owner" -ef "$source_repo" ]]; then
      build_dir="$candidate"
      break
    fi
  done
fi
build_dir="${build_dir:-$HOME/.yaze/dev/build-dev}"

args=(--fast)
(( with_cli == 1 )) && args+=(--with-cli)
(( qualify == 1 )) && args+=(--qualify)

echo "[dev-refresh] Source:    $source_repo"
echo "[dev-refresh] Build dir: $build_dir"
YAZE_CHANNEL=dev \
YAZE_NIGHTLY_SOURCE_REPO="$source_repo" \
YAZE_NIGHTLY_BUILD_DIR="$build_dir" \
  "$repo_root/scripts/install-nightly-local.sh" "${args[@]}"

if (( relaunch == 1 )) && [[ "$(uname -s)" == "Darwin" ]]; then
  app_link="$HOME/Applications/Yaze Dev.app"
  if [[ -e "$app_link" ]]; then
    pkill -f "$HOME/.local/yaze/dev/.*/yaze.app/Contents/MacOS/yaze" 2>/dev/null || true
    sleep 0.4
    if [[ -n "$relaunch_arg" ]]; then
      open -a "$app_link" "$relaunch_arg"
    else
      open -a "$app_link"
    fi
    echo "[dev-refresh] Relaunched $app_link"
  fi
fi
