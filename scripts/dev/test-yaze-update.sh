#!/usr/bin/env bash
# Check the relaunch command without launching an app or installing a build.
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
source "$script_dir/yaze-update.sh"

APP_DST="/Applications/Yaze Fixture.app"
calls=()
function /usr/bin/open {
  calls=("$@")
}

project_path='/private/tmp/Yaze Fixture/One & Two=$5.yazeproj'
relaunch_app "$project_path"
[[ "${#calls[@]}" == 4 && "${calls[0]}" == -a && "${calls[1]}" == "$APP_DST" &&
   "${calls[2]}" == --args && "${calls[3]}" == "--rom_file=$project_path" ]]

relaunch_app "$project_path" 258
[[ "${#calls[@]}" == 6 && "${calls[3]}" == "--rom_file=$project_path" &&
   "${calls[4]}" == "--editor=Dungeon" && "${calls[5]}" == "--room=258" ]]

relaunch_app ""
[[ "${#calls[@]}" == 2 && "${calls[0]}" == -a && "${calls[1]}" == "$APP_DST" ]]

# Status is read-only even if the parser changes.
expect_usage_error() {
  local rc=0
  /bin/bash "$script_dir/yaze-update.sh" --status "$@" >/dev/null 2>&1 || rc=$?
  [[ "$rc" == 2 ]]
}
expect_usage_error --relaunch --project
expect_usage_error --project "$project_path"
expect_usage_error --relaunch --room 258
expect_usage_error --relaunch --project "$project_path" --room 65536
expect_usage_error --arm-dungeon
[[ "$(parse_room 0x102)" == 258 && "$(parse_room 0018)" == 18 ]]
printf 'Passed project relaunch, default relaunch and invalid argument checks.\n'
