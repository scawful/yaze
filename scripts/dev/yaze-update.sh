#!/usr/bin/env bash
set -euo pipefail

APP_DST="/Applications/yaze.app"
QUAL_ROOT="${YAZE_QUALIFIED_ROOT:-$HOME/.yaze/qualified}"
LATEST_LINK="$QUAL_ROOT/latest"
ROLLBACK_DIR="$HOME/.yaze/rollback"
LOCAL_Z3ED="$HOME/.local/bin/z3ed"
ORACLE_YAZE_LINK="$HOME/.yaze/oracle/yaze.app"
ORACLE_LAUNCHER="${YAZE_ORACLE_LAUNCHER:-$HOME/Zelda/Projects/Oracle-of-Secrets/Open Oracle.command}"
ORACLE_LOCK_SCRIPT="${YAZE_ORACLE_LOCK_SCRIPT:-$HOME/src/hobby/oracle-of-secrets/Scripts/Agents/project_rom_lock.py}"
CHANNEL_ROOT="${YAZE_CHANNEL_ROOT:-$HOME/.local/yaze}"
DAILY_CURRENT="$CHANNEL_ROOT/daily/current"
# Open Oracle.command is only rewritten when --repin is passed.
REPIN=0
DEFAULT_REPO="$HOME/src/hobby/yaze"

usage() {
  cat <<'EOF'
Usage:
  yaze-update --status
  yaze-update --arm-dungeon [ROOM] [--project PATH] [--port PORT]
  yaze-update --stage [worktree_dir] [--bin-dir PATH] [--stage-only] [--relaunch [--project PATH [--room ROOM]]]
  yaze-update --build [worktree_dir] [--stage-only] [--relaunch [--project PATH [--room ROOM]]]
  yaze-update [--wait-pid PID] [--relaunch [--project PATH [--room ROOM]]] [--repin]

--build uses the mac-main Debug preset with native windows and stages that build's yaze and z3ed.
--stage --bin-dir accepts the exact directory containing yaze.app; relative paths start at the worktree.
Without --bin-dir, --stage retains its mac-ai and build/bin search order.
An install never rewrites Open Oracle.command unless --repin is passed. Relaunching
the Oracle project runs Open Oracle.command, which keeps its environment and hash refresh.
A PATH z3ed that already points into ~/.local/yaze/<channel> is left on that channel.
EOF
}

file_sha256() {
  local target="$1"
  local out
  out=$(/usr/bin/shasum -a 256 "$target")
  printf '%s\n' "${out%% *}"
}

resolve_bin_dir() {
  local wt="$1"
  local explicit_dir="${2:-}"
  if [[ -n "$explicit_dir" ]]; then
    [[ "$explicit_dir" == /* ]] || explicit_dir="$wt/$explicit_dir"
    if [[ ! -x "$explicit_dir/yaze.app/Contents/MacOS/yaze" ]]; then
      printf 'Error: no Yaze executable in the selected directory: %s\n' "$explicit_dir" >&2
      return 1
    fi
    explicit_dir=$(cd "$explicit_dir" && pwd -P)
    local owner cache_dir="$explicit_dir"
    # Out-of-tree builds are valid when CMake records this checkout as owner.
    while [[ "$cache_dir" != / && ! -f "$cache_dir/CMakeCache.txt" ]]; do
      cache_dir=$(dirname "$cache_dir")
    done
    if [[ -f "$cache_dir/CMakeCache.txt" ]]; then
      owner=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$cache_dir/CMakeCache.txt")
    else
      owner=$(git -C "$explicit_dir" rev-parse --show-toplevel 2>/dev/null) || owner=""
    fi
    if [[ -z "$owner" || ! "$owner" -ef "$wt" ]]; then
      printf 'Error: selected build does not belong to %s: %s\n' "$wt" "$explicit_dir" >&2
      return 1
    fi
    printf '%s\n' "$explicit_dir"
    return
  fi
  local candidates=(
    "$wt/build/presets/mac-ai/bin/Debug"
    "$wt/build/presets/mac-ai/bin/RelWithDebInfo"
    "$wt/build/presets/mac-ai/bin/Release"
    "$wt/build/bin/Debug"
    "$wt/build/bin"
  )
  local dir
  for dir in "${candidates[@]}"; do
    if [[ -x "$dir/yaze.app/Contents/MacOS/yaze" ]]; then
      printf '%s\n' "$dir"
      return 0
    fi
  done
  return 1
}

room_helper() {
  local companion
  companion="$(dirname "${BASH_SOURCE[0]}")/yaze_update_resume.py"
  if [[ ! -f "$companion" ]]; then
    companion="$HOME/.yaze/bin/yaze_update_resume.py"
  fi
  /usr/bin/python3 "$companion" "$APP_DST" "$ORACLE_YAZE_LINK" "$QUAL_ROOT" "$@"
}

is_app_running() {
  # A probe error conservatively prevents replacing the current app bundle.
  ! room_helper running "$@"
}

parse_room() {
  local value="$1"
  if [[ "$value" =~ ^0[xX]([0-9A-Fa-f]{1,4})$ ]]; then
    printf '%d\n' "$((16#${BASH_REMATCH[1]}))"
  elif [[ "$value" =~ ^[0-9]{1,5}$ ]] && (( 10#$value <= 65535 )); then
    printf '%d\n' "$((10#$value))"
  else
    printf 'Error: room must be a decimal or hexadecimal number from 0 to 65535.\n' >&2
    return 2
  fi
}

print_status() {
  printf 'Installed app: %s\n' "$APP_DST"
  if [[ -x "$APP_DST/Contents/MacOS/yaze" ]]; then
    printf '  binary_sha256: %s\n' "$(file_sha256 "$APP_DST/Contents/MacOS/yaze")"
  else
    printf '  binary_sha256: <missing>\n'
  fi

  if [[ -e "$LATEST_LINK" ]]; then
    local latest_real
    latest_real=$(cd -P "$LATEST_LINK" && pwd)
    printf 'Staged latest: %s\n' "$latest_real"
    if [[ -f "$latest_real/yaze.sha256" ]]; then
      local staged_sha
      staged_sha=$(awk '{print $1}' "$latest_real/yaze.sha256" | head -n 1)
      printf '  staged_sha256: %s\n' "$staged_sha"
      if [[ -x "$APP_DST/Contents/MacOS/yaze" ]]; then
        local running_sha
        running_sha=$(file_sha256 "$APP_DST/Contents/MacOS/yaze")
        if [[ "$staged_sha" == "$running_sha" ]]; then
          printf '  update_ready:  false (up to date)\n'
        else
          printf '  update_ready:  true\n'
        fi
      fi
    else
      printf '  staged_sha256: <missing yaze.sha256>\n'
    fi
  else
    printf 'Staged latest: <none>\n'
  fi

  if [[ -L "$LOCAL_Z3ED" ]]; then
    printf 'z3ed symlink:  %s -> %s\n' "$LOCAL_Z3ED" "$(readlink "$LOCAL_Z3ED")"
  elif [[ -e "$LOCAL_Z3ED" ]]; then
    printf 'z3ed binary:   %s\n' "$LOCAL_Z3ED"
  else
    printf 'z3ed binary:   <missing>\n'
  fi

  if [[ -L "$ORACLE_YAZE_LINK" ]]; then
    printf 'Oracle yaze:   %s -> %s\n' "$ORACLE_YAZE_LINK" "$(readlink "$ORACLE_YAZE_LINK")"
  else
    printf 'Oracle yaze:   <unlinked>\n'
  fi

  if [[ -f "$ORACLE_LAUNCHER" ]]; then
    if grep -Fq 'if [[ -n "${ORACLE_DRY_RUN:-}" ]]; then' "$ORACLE_LAUNCHER" &&
       grep -Fq 'print -r -- "$oracle_app"' "$ORACLE_LAUNCHER"; then
      local resolved_app
      if resolved_app=$(ORACLE_DRY_RUN=1 "$ORACLE_LAUNCHER"); then
        printf 'Oracle launch: %s\n' "$resolved_app"
      else
        printf 'Oracle launch: launcher verification failed (%s)\n' "$ORACLE_LAUNCHER" >&2
        return 1
      fi
    else
      printf 'Oracle launcher: %s (no verified dry-run available)\n' "$ORACLE_LAUNCHER"
    fi
  fi

  if [[ -e "$DAILY_CURRENT" ]]; then
    printf 'Daily channel: %s -> %s\n' "$DAILY_CURRENT" "$(cd -P "$DAILY_CURRENT" && pwd)"
    printf '  daily_commit:  %s\n' "$(sed -n 's/^commit=//p' "$DAILY_CURRENT/BUILD_INFO.txt" 2>/dev/null | head -n 1)"
    printf '  daily_channel: %s\n' "$(sed -n 's/^channel=//p' "$DAILY_CURRENT/BUILD_INFO.txt" 2>/dev/null | head -n 1)"
  else
    printf 'Daily channel: <none>\n'
  fi
}

stage_worktree() {
  local wt="$1"
  if [[ ! -d "$wt" ]]; then
    printf 'Error: worktree not found: %s\n' "$wt" >&2
    return 1
  fi
  wt=$(cd "$wt" && pwd)
  local bin_dir
  if ! bin_dir=$(resolve_bin_dir "$wt" "${2:-}"); then
    printf 'Error: could not stage Yaze from %s\n' "$wt" >&2
    return 1
  fi

  local src_app="$bin_dir/yaze.app"
  local src_z3ed="$bin_dir/z3ed"
  if [[ ! -x "$src_z3ed" ]]; then
    printf 'Error: matching z3ed is missing from %s\n' "$bin_dir" >&2
    return 1
  fi
  local full_sha short_sha branch dirty
  full_sha=$(git -C "$wt" rev-parse HEAD)
  short_sha=$(git -C "$wt" rev-parse --short=9 HEAD)
  branch=$(git -C "$wt" rev-parse --abbrev-ref HEAD)
  dirty="clean"
  if [[ -n "$(git -C "$wt" status --porcelain)" ]]; then
    dirty="dirty"
  fi

  local qual_dir="$QUAL_ROOT/$full_sha"
  local staging_app="$qual_dir/yaze.app.staging"
  if [[ -d "$qual_dir/yaze.app" ]] && is_app_running "$qual_dir/yaze.app"; then
    printf 'Cannot replace the running qualified bundle at %s. Stage a different commit or close this copy first.\n' "$qual_dir/yaze.app" >&2
    return 1
  fi
  mkdir -p "$qual_dir"
  rm -rf "$staging_app"
  rsync -a --delete "$src_app/" "$staging_app/"
  /usr/bin/codesign --force --deep --sign - "$staging_app" >/dev/null
  /usr/bin/codesign --verify --deep --strict "$staging_app" >/dev/null

  cp -f "$src_z3ed" "$qual_dir/z3ed.tmp"
  chmod +x "$qual_dir/z3ed.tmp"
  /usr/bin/codesign --force --sign - "$qual_dir/z3ed.tmp" >/dev/null
  /usr/bin/codesign --verify --strict "$qual_dir/z3ed.tmp" >/dev/null
  local cli_sha
  cli_sha=$(file_sha256 "$qual_dir/z3ed.tmp")

  rm -rf "$qual_dir/yaze.app"
  mv "$staging_app" "$qual_dir/yaze.app"
  mv -f "$qual_dir/z3ed.tmp" "$qual_dir/z3ed"

  local bin_sha
  bin_sha=$(file_sha256 "$qual_dir/yaze.app/Contents/MacOS/yaze")
  printf '%s  yaze.app/Contents/MacOS/yaze\n' "$bin_sha" > "$qual_dir/yaze.sha256.tmp"
  mv -f "$qual_dir/yaze.sha256.tmp" "$qual_dir/yaze.sha256"

  {
    printf 'commit=%s\n' "$full_sha"
    printf 'short_sha=%s\n' "$short_sha"
    printf 'branch=%s\n' "$branch"
    printf 'dirty=%s\n' "$dirty"
    printf 'binary_sha256=%s\n' "$bin_sha"
    printf 'cli_sha256=%s\n' "$cli_sha"
    printf 'staged_at=%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    printf 'source_worktree=%s\n' "$wt"
    printf 'source_bin_dir=%s\n' "$bin_dir"
    [[ -z "${3:-}" ]] || printf 'build_preset=%s\n' "$3"
  } > "$qual_dir/BUILD_INFO.txt.tmp"
  mv -f "$qual_dir/BUILD_INFO.txt.tmp" "$qual_dir/BUILD_INFO.txt"

  ln -sfn "$qual_dir" "$LATEST_LINK"
  printf 'Staged %s (%s) -> %s\n' "$short_sha" "$bin_sha" "$LATEST_LINK"
}

verify_main_cache() {
  local cache="$1"
  local option
  for option in YAZE_USE_SDL3 YAZE_USE_SDL3_GPU YAZE_BUILD_AGENT_UI YAZE_ENABLE_HTTP_API YAZE_ENABLE_JSON YAZE_ENABLE_GRPC YAZE_BUILD_TESTS; do
    if ! grep -Eiq "^${option}:[^=]+=(ON|TRUE|YES|Y|1)$" "$cache"; then
      printf 'Error: mac-main requires %s=ON in %s. Configure the mac-main preset before staging.\n' "$option" "$cache" >&2
      return 1
    fi
  done
}

build_main_worktree() {
  local wt
  wt=$(cd "$1" && pwd -P)
  local build_dir="${YAZE_BUILD_DIR:-$wt/build/presets/mac-main}"
  [[ "$build_dir" == /* ]] || build_dir="$wt/$build_dir"
  local cache="$build_dir/CMakeCache.txt"
  local bin_dir="$build_dir/bin/Debug"
  local args=(--preset mac-main)
  if [[ -f "$cache" ]]; then
    verify_main_cache "$cache" || return 1
  else
    args+=(--allow-new-build)
  fi
  YAZE_AGENT_BUILD_LOCAL=1 YAZE_BUILD_DIR="$build_dir" \
    "$wt/scripts/agent_build.sh" "${args[@]}" yaze z3ed || return 1
  verify_main_cache "$cache" || return 1
  if [[ ! -x "$bin_dir/z3ed" ]]; then
    printf 'Error: built z3ed not found in %s\n' "$bin_dir" >&2
    return 1
  fi
  stage_worktree "$wt" "$bin_dir" mac-main
}

update_oracle_launcher() {
  local qual_sha="$1"
  local short_sha="$2"
  local bin_sha="$3"
  if [[ ! -f "$ORACLE_LAUNCHER" ]]; then
    return 0
  fi

  local bak="${ORACLE_LAUNCHER}.yaze-update.bak"
  cp -p "$ORACLE_LAUNCHER" "$bak"
  if ! /usr/bin/python3 - "$ORACLE_LAUNCHER" "$qual_sha" "$short_sha" "$bin_sha" <<'PY'
import pathlib, sys
launcher = pathlib.Path(sys.argv[1])
qual_sha, short_sha, bin_sha = sys.argv[2], sys.argv[3], sys.argv[4]
lines = launcher.read_text(encoding="utf-8").splitlines(keepends=True)
if len(lines) < 16:
    raise SystemExit("Unexpected Open Oracle.command line count")
if "oracle_app=" not in lines[6] or "oracle_actual" not in lines[13]:
    raise SystemExit("Unexpected line structure in Open Oracle.command")
lines[3] = f"# Default: qualified Oracle editor ({short_sha} + always-on auto-restore/reload/self-update).\n"
lines[6] = f"  oracle_app=$HOME/.yaze/qualified/{qual_sha}/yaze.app/Contents/MacOS/yaze\n"
# Both commands print the digest first. Keep custom launcher checks intact.
old_digest = '  oracle_actual=$(/usr/bin/shasum -a 256 "$oracle_app")\n'
if old_digest in lines:
    lines[lines.index(old_digest)] = '  oracle_actual=$(/usr/bin/openssl dgst -sha256 -r "$oracle_app")\n'
lines[13] = f'  if [[ "$oracle_actual" != {bin_sha} ]]; then\n'
# This old default overrode the room saved by ordinary workbench navigation.
old_start = 'exec "$oracle_app" --rom_file="$oracle_bundle" --editor=Dungeon --room=216 --startup_welcome=hide --editor_control=true "$@"\n'
room_restore_start = old_start.replace(" --room=216", "")
for default in (old_start, room_restore_start):
    if default in lines:
        lines[lines.index(default)] = room_restore_start.replace(' "$@"', ' --asset_mode=lazy "$@"')
tmp = launcher.with_suffix(".command.tmp")
tmp.write_text("".join(lines), encoding="utf-8")
tmp.chmod(launcher.stat().st_mode)
tmp.replace(launcher)
PY
  then
    mv -f "$bak" "$ORACLE_LAUNCHER"
    return 1
  fi

  if ! /bin/zsh -n "$ORACLE_LAUNCHER"; then
    mv -f "$bak" "$ORACLE_LAUNCHER"
    return 1
  fi
  if [[ "$(grep -c "$qual_sha" "$ORACLE_LAUNCHER")" != "1" ]] || \
     [[ "$(grep -c "$bin_sha" "$ORACLE_LAUNCHER")" != "1" ]]; then
    mv -f "$bak" "$ORACLE_LAUNCHER"
    return 1
  fi
  rm -f "$bak"
}

oracle_bundle_path() {
  printf '%s\n' "${YAZE_ORACLE_BUNDLE:-$(dirname "$ORACLE_LAUNCHER")/Oracle-of-Secrets.yazeproj}"
}

is_oracle_project() {
  local project="${1%/}"
  local bundle
  bundle="$(oracle_bundle_path)"
  bundle="${bundle%/}"
  [[ -n "$project" && ( "$project" == "$bundle" || "$project" -ef "$bundle" ) ]]
}

# Open Oracle.command owns the app data, proposal and sandbox roots and the ROM
# hash refresh; relaunching the Oracle project must go through it.
relaunch_oracle() {
  local room="${1:-}"
  local args=()
  [[ -z "$room" ]] || args+=("--room=$room")
  ( "$ORACLE_LAUNCHER" ${args[@]+"${args[@]}"} </dev/null >/dev/null 2>&1 & )
}

relaunch_app() {
  local project_path="$1"
  local room="${2:-}"
  if [[ -x "$ORACLE_LAUNCHER" ]] && is_oracle_project "$project_path"; then
    relaunch_oracle "$room"
  elif [[ -n "$room" ]]; then
    /usr/bin/open -a "$APP_DST" --args "--rom_file=$project_path" "--editor=Dungeon" "--room=$room" "--asset_mode=lazy"
  elif [[ -n "$project_path" ]]; then
    /usr/bin/open -a "$APP_DST" --args "--rom_file=$project_path"
  else
    /usr/bin/open -a "$APP_DST"
  fi
}

install_latest() {
  local wait_pid="$1"
  local do_relaunch="$2"
  local project_path="$3"
  local room="${4:-}"

  if [[ -n "$wait_pid" ]]; then
    local i=0
    while kill -0 "$wait_pid" >/dev/null 2>&1; do
      i=$((i + 1))
      if (( i > 300 )); then
        printf 'Timed out waiting for PID %s to exit.\n' "$wait_pid" >&2
        return 1
      fi
      /bin/sleep 0.1
    done
  fi

  if [[ "$do_relaunch" == 1 && -n "$wait_pid" && -n "$project_path" && -z "$room" &&
        -f "$QUAL_ROOT/.dungeon-resume/armed-$wait_pid.json" ]]; then
    room=$(room_helper consume "$wait_pid" "$project_path" "$$") || room=""
  fi

  if is_app_running; then
    printf "Error: a managed copy of Yaze is running. Close it or trigger 'Update & Relaunch' from inside Yaze.\n" >&2
    return 1
  fi

  if [[ -f "$ORACLE_LOCK_SCRIPT" ]]; then
    if ! /usr/bin/python3 "$ORACLE_LOCK_SCRIPT" check >/dev/null 2>&1; then
      printf 'Error: Oracle project ROM lock is active. Release or close the active holder first.\n' >&2
      return 1
    fi
  fi

  if [[ ! -e "$LATEST_LINK" ]]; then
    printf 'Error: staged latest channel missing at %s\n' "$LATEST_LINK" >&2
    return 1
  fi
  local latest_dir
  latest_dir=$(cd -P "$LATEST_LINK" && pwd)
  local staged_app="$latest_dir/yaze.app"
  local staged_bin="$staged_app/Contents/MacOS/yaze"
  if [[ ! -x "$staged_bin" || ! -f "$latest_dir/yaze.sha256" ]]; then
    printf 'Error: incomplete staged build in %s\n' "$latest_dir" >&2
    return 1
  fi

  local recorded_sha actual_sha
  recorded_sha=$(awk '{print $1}' "$latest_dir/yaze.sha256" | head -n 1)
  actual_sha=$(file_sha256 "$staged_bin")
  if [[ "$recorded_sha" != "$actual_sha" ]]; then
    printf 'Error: staged SHA-256 mismatch (%s vs %s)\n' "$recorded_sha" "$actual_sha" >&2
    return 1
  fi

  # Older qualified builds recorded only the application digest.
  local cli_sha=""
  if [[ -f "$latest_dir/BUILD_INFO.txt" ]]; then
    cli_sha=$(sed -n 's/^cli_sha256=//p' "$latest_dir/BUILD_INFO.txt")
  fi
  if [[ -n "$cli_sha" ]] &&
     { [[ ! -x "$latest_dir/z3ed" ]] || [[ "$(file_sha256 "$latest_dir/z3ed")" != "$cli_sha" ]]; }; then
    printf 'Error: staged z3ed is missing or its SHA-256 changed in %s\n' "$latest_dir" >&2
    return 1
  fi

  mkdir -p "$ROLLBACK_DIR"
  if [[ -d "$APP_DST" ]]; then
    local stamp
    stamp=$(date +%Y%m%d%H%M%S)
    /usr/bin/ditto "$APP_DST" "$ROLLBACK_DIR/yaze-${stamp}.app"
    local old
    while IFS= read -r old; do
      [[ -n "$old" ]] && rm -rf "$old"
    done < <({ ls -1dt "$ROLLBACK_DIR"/yaze-*.app 2>/dev/null || true; } | tail -n +3)
  fi

  local dst_stage="$(dirname "$APP_DST")/.$(basename "$APP_DST").staging"
  rm -rf "$dst_stage"
  rsync -a --delete "$staged_app/" "$dst_stage/"
  /usr/bin/codesign --verify --deep --strict "$dst_stage" >/dev/null
  if [[ -d "$APP_DST" ]]; then
    rm -rf "$APP_DST"
  fi
  mv "$dst_stage" "$APP_DST"
  /usr/bin/codesign --verify --deep --strict "$APP_DST" >/dev/null
  # Older staged builds do not own proposal links. Register the installed
  # qualified bundle by path without launching it or changing user defaults.
  if [[ "$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "$APP_DST/Contents/Info.plist" 2>/dev/null || true)" == "com.scawful.yaze.qualified" ]]; then
    local lsregister="/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
    # A shortcut-launched qualified copy may outrank the installed bundle.
    # Retire its Finder registration when its Oracle shortcut moves forward.
    local previous_app qualified_root
    previous_app=$(cd -P "$ORACLE_YAZE_LINK" 2>/dev/null && pwd) || previous_app=""
    qualified_root=$(cd -P "$QUAL_ROOT" && pwd)
    if [[ "$previous_app" == "$qualified_root"/*/yaze.app && ! "$previous_app" -ef "$staged_app" ]]; then
      "$lsregister" -u "$previous_app" || printf 'Warning: Finder could not retire %s.\n' "$previous_app" >&2
    fi
    "$lsregister" -f "$APP_DST" || printf 'Warning: Finder could not register %s for proposal documents.\n' "$APP_DST" >&2
  fi

  if [[ -x "$latest_dir/z3ed" ]]; then
    local z3ed_target=""
    [[ ! -L "$LOCAL_Z3ED" ]] || z3ed_target="$(readlink "$LOCAL_Z3ED")"
    if [[ "$z3ed_target" == "$CHANNEL_ROOT"/* ]]; then
      printf 'Left %s on its channel (%s).\n' "$LOCAL_Z3ED" "$z3ed_target"
    else
      mkdir -p "$(dirname "$LOCAL_Z3ED")"
      ln -sfn "$latest_dir/z3ed" "$LOCAL_Z3ED"
    fi
  fi
  mkdir -p "$(dirname "$ORACLE_YAZE_LINK")"
  ln -sfn "$staged_app" "$ORACLE_YAZE_LINK"

  local qual_sha short_sha
  qual_sha=$(basename "$latest_dir")
  short_sha="${qual_sha:0:9}"
  if [[ -f "$latest_dir/BUILD_INFO.txt" ]]; then
    local info_short
    info_short=$(awk -F= '/^short_sha=/{print $2; exit}' "$latest_dir/BUILD_INFO.txt")
    if [[ -n "$info_short" ]]; then
      short_sha="$info_short"
    fi
  fi
  if [[ "$REPIN" == 1 ]]; then
    update_oracle_launcher "$qual_sha" "$short_sha" "$actual_sha"
  else
    printf 'Open Oracle.command left unchanged (pass --repin to repin it).\n'
  fi

  printf 'Installed %s (%s)\n' "$APP_DST" "$actual_sha"
  if [[ "$do_relaunch" == "1" ]]; then
    relaunch_app "$project_path" "$room"
  fi
}

if [[ "${BASH_SOURCE[0]}" != "$0" ]]; then
  return
fi

mode="install"
worktree="$DEFAULT_REPO"
stage_only=0
bin_dir_override=""
wait_pid=""
project_path=""
room=""
arm_requested=0
port=""
relaunch=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --status)
      mode="status"
      shift
      ;;
    --stage)
      mode="stage"
      shift
      if [[ $# -gt 0 && "$1" != --* ]]; then
        worktree="$1"
        shift
      fi
      ;;
    --build)
      mode="build"
      shift
      if [[ $# -gt 0 && "$1" != --* ]]; then
        worktree="$1"
        shift
      fi
      ;;
    --bin-dir)
      if [[ -z "${2:-}" || "$2" == --* ]]; then
        printf 'Error: --bin-dir requires the directory containing yaze.app.\n' >&2
        exit 2
      fi
      bin_dir_override="$2"
      shift 2
      ;;
    --stage-only)
      stage_only=1
      shift
      ;;
    --wait-pid)
      wait_pid="${2:-}"
      if [[ -z "$wait_pid" ]]; then
        printf 'Error: --wait-pid requires a PID\n' >&2
        exit 2
      fi
      shift 2
      ;;
    --arm-dungeon)
      arm_requested=1
      shift
      if [[ $# -gt 0 && "$1" != --* ]]; then
        room=$(parse_room "$1")
        shift
      fi
      ;;
    --room)
      room=$(parse_room "${2:-}")
      shift 2
      ;;
    --port)
      if [[ ! "${2:-}" =~ ^[1-9][0-9]{0,4}$ ]] || (( 10#$2 > 65535 )); then
        printf 'Error: --port requires a TCP port.\n' >&2
        exit 2
      fi
      port="$2"
      shift 2
      ;;
    --project)
      if [[ -z "${2:-}" || "$2" == --* ]]; then
        printf 'Error: --project requires a path.\n' >&2
        exit 2
      fi
      project_path="$2"
      shift 2
      ;;
    --relaunch)
      relaunch=1
      shift
      ;;
    --repin)
      REPIN=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      printf 'Unknown option: %s\n' "$1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

if [[ -n "$bin_dir_override" && "$mode" != stage ]]; then
  printf 'Error: --bin-dir requires --stage.\n' >&2
  exit 2
fi
if [[ "$arm_requested" == 1 ]]; then
  if [[ "$mode" != install || -n "$wait_pid" || "$stage_only" == 1 || "$relaunch" == 1 ]]; then
    printf 'Error: --arm-dungeon must run separately from status, stage or install.\n' >&2
    exit 2
  fi
  arm_args=(arm)
  [[ -z "$room" ]] || arm_args+=(--room "$room")
  [[ -z "$port" ]] || arm_args+=(--port "$port")
  [[ -z "$project_path" ]] || arm_args+=(--project "$project_path")
  room_helper "${arm_args[@]}"
  exit
fi
if [[ -n "$port" || ( -n "$room" && -z "$project_path" ) ]]; then
  printf 'Error: --port requires --arm-dungeon; --room requires --project.\n' >&2
  exit 2
fi
if [[ -n "$wait_pid" && ! "$wait_pid" =~ ^[1-9][0-9]*$ ]]; then
  printf 'Error: --wait-pid requires a positive PID.\n' >&2
  exit 2
fi
if [[ -n "$project_path" && "$relaunch" != "1" ]]; then
  printf 'Error: --project requires --relaunch.\n' >&2
  exit 2
fi

case "$mode" in
  status)
    print_status
    ;;
  build)
    build_main_worktree "$worktree"
    if [[ "$stage_only" == "0" ]]; then
      if is_app_running && [[ -z "$wait_pid" ]]; then
        printf "Yaze is running; staged update only. Click 'Update & Relaunch' in Yaze to finish.\n"
      else
        install_latest "$wait_pid" "$relaunch" "$project_path" "$room"
      fi
    fi
    ;;
  stage)
    stage_worktree "$worktree" "$bin_dir_override"
    if [[ "$stage_only" == "0" ]]; then
      if is_app_running && [[ -z "$wait_pid" ]]; then
        printf "Yaze is running; staged update only. Click 'Update & Relaunch' in Yaze to finish.\n"
      else
        install_latest "$wait_pid" "$relaunch" "$project_path" "$room"
      fi
    fi
    ;;
  install)
    install_latest "$wait_pid" "$relaunch" "$project_path" "$room"
    ;;
esac
