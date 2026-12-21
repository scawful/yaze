#!/bin/zsh
# Run alongside the installed paired importer and its local surface_paths.zsh.
set -euo pipefail
cd "${0:A:h}"
export PATH="$HOME/.local/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
source ./surface_paths.zsh
tools=$PWD
args=(--paired)
echo '1  Build saved iPad pages, using C0 for the nest'
echo '2  Build a blank walkable C0 in a fresh copy'
read -r "choice?Choose 1 or 2, or press Return to cancel. "
case "$choice" in
  1) ;;
  2) args=(--blank-nest);;
  *) exit 0;;
esac
dest="${project:h}/Minish Nest $(date +%Y%m%d-%H%M%S).yazeproj"
"$python" -E -s -B tablet_surface_import.py --review --project "$project" --decoder "$decoder" \
  --nest-module "$oracle" --pack "$PWD/surfaces.json" --output "$dest" "${args[@]}"
cd "$dest"
export MESEN2_OOS_ROOT ASAR_BIN
quiet-build -- python3 compiler-source/Scripts/Build/dev_project_build.py --project "$dest/project.yaze" --enable minish_module_1c
"$python" -E -s -B "$tools/tablet_minish_build.py" --decoder "$decoder" --verify "$dest"
echo "Verified test ROM" "$dest/source-native/Roms/oos168x.sfc"
