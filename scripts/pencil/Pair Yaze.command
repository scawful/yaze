#!/bin/zsh
# Open the invitation window from Finder, in a checkout or a staged release.
set -eu
umask 077
cd "${0:A:h}"
export YAZE_PENCIL_HOME="${YAZE_PENCIL_HOME:-$HOME/Library/Application Support/Yaze/WorldSync}"
if [[ -d mac/bin ]]; then
  cd mac/bin
fi
exec /usr/bin/python3 -I -B -c 'import sys, runpy, os; sys.path.insert(0, os.getcwd()); runpy.run_path("studio_link.py", run_name="__main__")'
