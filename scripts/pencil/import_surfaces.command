#!/bin/zsh
# Configure this launcher locally alongside the importer and the iPad's pack.
set -euo pipefail
cd "${0:A:h}"
export PATH="$HOME/.local/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
source ./surface_paths.zsh
args=(-- "$@")
if (( $# == 0 )); then
  args=(--paired)
fi
dest="${project:h}/iPad Review $(date +%Y%m%d-%H%M%S).yazeproj"
"$python" -E -s -B tablet_surface_import.py --review --project "$project" --decoder "$decoder" \
  --pack "$PWD/surfaces.json" --output "$dest" "${args[@]}"
echo "The original project is unchanged. Minish pages stay in the review project."
open -R "$dest"
read -r "answer?Build this copy now? [y/N] "
if [[ "$answer" == [Yy] ]]; then
  cd "$dest"
  export MESEN2_OOS_ROOT ASAR_BIN
  quiet-build -- python3 compiler-source/Scripts/Build/dev_project_build.py --project "$dest/project.yaze"
  echo "Build finished in $dest/source-native/Roms"
fi
