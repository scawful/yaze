#!/bin/zsh
# Standalone test copy only. No tablet pack or live project writes.
set -euo pipefail
tools=${0:A:h}
config=${YAZE_SURFACE_PATHS:-"$HOME/Applications/Yaze iPad Import 911/surface_paths.zsh"}
source "$config"
export PATH="$HOME/.local/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
project=${1:-$project}
dest=${2:-"${project:h}/Desktop Surfaces $(date +%Y%m%d-%H%M%S).yazeproj"}
project=${project:A}
dest=${dest:A}
args=()
flags=()
if grep -q '^minish_terrain=M1' "$project/project.yaze"; then
  args=(--nest-module "$oracle")
  flags=(--enable minish_module_1c)
fi
"$python" -E -s -B "$tools/tablet_surface_import.py" --desktop --review \
  --project "$project" --decoder "$decoder" --output "$dest" "${args[@]}"
cd "$dest"
export MESEN2_OOS_ROOT ASAR_BIN
quiet-build -- python3 compiler-source/Scripts/Build/dev_project_build.py \
  --project "$dest/project.yaze" "${flags[@]}"
if (( ${#args} )); then
  "$python" -E -s -B "$tools/tablet_minish_build.py" --decoder "$decoder" --verify "$dest"
fi
"$python" -E -s -B "$tools/check_desktop_surfaces.py" "$project" "$dest" "$decoder"
