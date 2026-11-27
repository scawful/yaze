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
[[ "${#calls[@]}" == 7 && "${calls[3]}" == "--rom_file=$project_path" &&
   "${calls[4]}" == "--editor=Dungeon" && "${calls[5]}" == "--room=258" && "${calls[6]}" == "--asset_mode=lazy" ]]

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
expect_usage_error --bin-dir /does-not-exist
printf 'Passed project relaunch, default relaunch and invalid argument checks.\n'

# Migrate the shipped room override once. Explicit user-supplied room flags
# still pass through, and custom launch commands keep their own room.
(
  fixture=$(mktemp -d)
  trap 'rm -rf "$fixture"' EXIT
  ORACLE_LAUNCHER="$fixture/Open Oracle.command"
  cat > "$ORACLE_LAUNCHER" <<'LAUNCHER'
#!/bin/zsh
set -eu
oracle_bundle=$1
# Default editor
# Nightly override
if [[ -z "${ORACLE_EDITOR:-}" ]]; then
  oracle_app=$HOME/old/yaze
  if [[ ! -x "$oracle_app" ]]; then
    exit 1
  fi
  # Verify the executable.
  oracle_actual=$(/usr/bin/shasum -a 256 "$oracle_app")
  oracle_actual=${oracle_actual%% *}
  if [[ "$oracle_actual" != old ]]; then
    exit 1
  fi
fi
exec "$oracle_app" --rom_file="$oracle_bundle" --editor=Dungeon --room=216 --startup_welcome=hide --editor_control=true "$@"
LAUNCHER
  update_oracle_launcher fixture-build fixture fixture-digest
  grep -Fqx 'exec "$oracle_app" --rom_file="$oracle_bundle" --editor=Dungeon --startup_welcome=hide --editor_control=true --asset_mode=lazy "$@"' "$ORACLE_LAUNCHER"
  sed -i.bak 's/--editor=Dungeon --startup/--editor=Dungeon --room=18 --startup/' "$ORACLE_LAUNCHER"
  update_oracle_launcher fixture-build fixture fixture-digest
  grep -Fq -- '--room=18' "$ORACLE_LAUNCHER"
)

# Exercise selection and staging in a disposable channel. The fixture's build
# helper writes distinct artifacts in lieu of compiling the application.
(
  fixture=$(mktemp -d)
  trap 'rm -rf "$fixture"' EXIT
  wt="$fixture/work tree"
  mkdir -p "$wt/scripts"
  git -C "$wt" init -q
  git -C "$wt" -c user.name=Test -c user.email=test@example.invalid \
    -c commit.gpgsign=false -c core.hooksPath=/dev/null commit --allow-empty -qm fixture
  QUAL_ROOT="$fixture/qualified"
  LATEST_LINK="$QUAL_ROOT/latest"
  unset YAZE_BUILD_DIR
  legacy="$wt/build/presets/mac-ai/bin/Debug"
  mkdir -p "$legacy/yaze.app/Contents/MacOS"
  touch "$legacy/yaze.app/Contents/MacOS/yaze"
  chmod +x "$legacy/yaze.app/Contents/MacOS/yaze"
  function /usr/bin/codesign { :; }

  cat > "$wt/scripts/agent_build.sh" <<'MOCK'
#!/bin/bash
set -eu
[[ "$1" == --preset && "$2" == mac-main ]]
shift 2
if [[ ! -f "$YAZE_BUILD_DIR/CMakeCache.txt" ]]; then
  [[ "$1" == --allow-new-build ]]
  shift
fi
[[ "$#" == 2 && "$1" == yaze && "$2" == z3ed ]]
bin="$YAZE_BUILD_DIR/bin/Debug"
mkdir -p "$bin/yaze.app/Contents/MacOS"
for flag in YAZE_USE_SDL3 YAZE_USE_SDL3_GPU YAZE_BUILD_AGENT_UI YAZE_ENABLE_HTTP_API YAZE_ENABLE_JSON YAZE_ENABLE_GRPC YAZE_BUILD_TESTS; do
  echo "$flag:BOOL=ON"
done > "$YAZE_BUILD_DIR/CMakeCache.txt"
echo "CMAKE_HOME_DIRECTORY:INTERNAL=$(cd "$(dirname "$0")/.." && pwd -P)" >> "$YAZE_BUILD_DIR/CMakeCache.txt"
echo windowed > "$bin/yaze.app/Contents/MacOS/yaze"
echo cli > "$bin/z3ed"
chmod +x "$bin/yaze.app/Contents/MacOS/yaze" "$bin/z3ed"
MOCK
  chmod +x "$wt/scripts/agent_build.sh"
  build_main_worktree "$wt"
  [[ "$(cat "$LATEST_LINK/yaze.app/Contents/MacOS/yaze")" == windowed ]]
  [[ "$(cat "$LATEST_LINK/z3ed")" == cli ]]
  grep -Fqx "build_preset=mac-main" "$LATEST_LINK/BUILD_INFO.txt"
  main_bin="$(cd "$wt" && pwd -P)/build/presets/mac-main/bin/Debug"
  grep -Fqx "source_bin_dir=$main_bin" "$LATEST_LINK/BUILD_INFO.txt"

  grep -Fqx "cli_sha256=$(file_sha256 "$main_bin/z3ed")" "$LATEST_LINK/BUILD_INFO.txt"

  # An incomplete input must preserve both members of the published pair.
  if stage_worktree "$wt" "$legacy" >/dev/null 2>&1; then exit 1; fi
  [[ "$(cat "$LATEST_LINK/yaze.app/Contents/MacOS/yaze")" == windowed ]]
  [[ "$(cat "$LATEST_LINK/z3ed")" == cli ]]

  # Installation must stop before touching the destination or rollback storage.
  APP_DST="$fixture/installed.app"
  ROLLBACK_DIR="$fixture/rollback"
  ORACLE_LOCK_SCRIPT="$fixture/no-lock-script"
  ORACLE_LAUNCHER="$fixture/no-launcher"
  ORACLE_YAZE_LINK="$fixture/oracle-app"
  LOCAL_Z3ED="$fixture/bin/z3ed"
  function is_app_running { return 1; }
  printf damaged > "$LATEST_LINK/z3ed"
  if install_latest "" 0 "" "" > "$fixture/install.log" 2>&1; then exit 1; fi
  grep -q 'staged z3ed is missing or its SHA-256 changed' "$fixture/install.log"
  [[ ! -e "$ROLLBACK_DIR" && ! -e "$APP_DST" ]]

  # Finder should retire the exact previous qualified shortcut before
  # registering the installed app. Keep unrelated app registrations intact.
  cp "$main_bin/z3ed" "$LATEST_LINK/z3ed"
  printf 'fixture' > "$LATEST_LINK/yaze.app/Contents/Info.plist"
  function /usr/libexec/PlistBuddy { echo com.scawful.yaze.qualified; }
  function /System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister {
    printf '%s %s\n' "$1" "$2" >> "$fixture/registrations"
  }
  old_app="$QUAL_ROOT/earlier/yaze.app"
  mkdir -p "$old_app"
  ln -s "$old_app" "$ORACLE_YAZE_LINK"
  install_latest "" 0 "" "" > "$fixture/install.log"
  actual_old=$(cd -P "$old_app" && pwd)
  [[ "$(cat "$fixture/registrations")" == "$(printf '%s\n' "-u $actual_old" "-f $APP_DST")" ]]
  : > "$fixture/registrations"
  install_latest "" 0 "" "" > "$fixture/install.log"
  [[ "$(cat "$fixture/registrations")" == "-f $APP_DST" ]]
  : > "$fixture/registrations"
  mkdir -p "$fixture/unrelated/yaze.app"
  ln -sfn "$fixture/unrelated/yaze.app" "$ORACLE_YAZE_LINK"
  install_latest "" 0 "" "" > "$fixture/install.log"
  [[ "$(cat "$fixture/registrations")" == "-f $APP_DST" ]]

  # An install never rewrites Open Oracle.command without --repin, and a PATH
  # z3ed that already lives on a channel stays there.
  ORACLE_LAUNCHER="$fixture/Open Oracle.command"
  printf '#!/bin/zsh\n# sentinel\n' > "$ORACLE_LAUNCHER"
  launcher_before=$(file_sha256 "$ORACLE_LAUNCHER")
  CHANNEL_ROOT="$fixture/channels"
  mkdir -p "$CHANNEL_ROOT/daily/current" "$(dirname "$LOCAL_Z3ED")"
  : > "$CHANNEL_ROOT/daily/current/z3ed"
  ln -sfn "$CHANNEL_ROOT/daily/current/z3ed" "$LOCAL_Z3ED"
  REPIN=0
  install_latest "" 0 "" "" > "$fixture/install.log"
  [[ "$(file_sha256 "$ORACLE_LAUNCHER")" == "$launcher_before" ]]
  grep -q 'left unchanged' "$fixture/install.log"
  [[ "$(readlink "$LOCAL_Z3ED")" == "$CHANNEL_ROOT/daily/current/z3ed" ]]

  [[ "$(resolve_bin_dir "$wt")" == "$legacy" ]]
  [[ "$(resolve_bin_dir "$wt" build/presets/mac-main/bin/Debug)" == "$main_bin" ]]
  if resolve_bin_dir "$wt" build/missing >/dev/null 2>&1; then exit 1; fi
  mkdir -p "$fixture/other/bin"
  cp -R "$main_bin/yaze.app" "$fixture/other/bin"
  echo "CMAKE_HOME_DIRECTORY:INTERNAL=$fixture/other" > "$fixture/other/CMakeCache.txt"
  if resolve_bin_dir "$wt" "$fixture/other/bin" >/dev/null 2>&1; then exit 1; fi
  YAZE_BUILD_DIR="$wt/build/presets/mac-ai"
  echo 'YAZE_USE_SDL3:BOOL=OFF' > "$YAZE_BUILD_DIR/CMakeCache.txt"
  if build_main_worktree "$wt" >/dev/null 2>&1; then exit 1; fi
  [[ ! -s "$legacy/yaze.app/Contents/MacOS/yaze" ]]
)
printf 'Passed native-window build, explicit staging and legacy directory checks.\n'

# Relaunching the Oracle project goes through Open Oracle.command so its app
# data, proposal and sandbox roots and ROM hash refresh are never dropped.
(
  fixture=$(mktemp -d)
  trap 'rm -rf "$fixture"' EXIT
  ORACLE_LAUNCHER="$fixture/Open Oracle.command"
  cat > "$ORACLE_LAUNCHER" <<'LAUNCHER'
#!/bin/bash
printf '%s\n' "$@" > "$(dirname "$0")/launched.tmp"
mv "$(dirname "$0")/launched.tmp" "$(dirname "$0")/launched"
LAUNCHER
  chmod +x "$ORACLE_LAUNCHER"
  mkdir -p "$fixture/Oracle-of-Secrets.yazeproj"
  function /usr/bin/open { : > "$fixture/open-called"; }
  wait_for_launch() {
    local i
    for i in $(seq 1 50); do
      [[ -e "$fixture/launched" ]] && return 0
      /bin/sleep 0.1
    done
    return 1
  }

  relaunch_app "$fixture/Oracle-of-Secrets.yazeproj" 258
  wait_for_launch
  [[ "$(cat "$fixture/launched")" == "--room=258" && ! -e "$fixture/open-called" ]]
  rm -f "$fixture/launched"

  relaunch_app "$fixture/Oracle-of-Secrets.yazeproj/"
  wait_for_launch
  [[ -z "$(cat "$fixture/launched")" && ! -e "$fixture/open-called" ]]

  relaunch_app "$fixture/Other.yazeproj" 5
  [[ -e "$fixture/open-called" ]]
)
printf 'Passed Oracle launcher relaunch and no-silent-repin checks.\n'
