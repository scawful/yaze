#!/usr/bin/env bash
set -euo pipefail

APP_DST="/Applications/yaze.app"
QUAL_ROOT="${YAZE_QUALIFIED_ROOT:-$HOME/.yaze/qualified}"
LATEST_LINK="$QUAL_ROOT/latest"
ROLLBACK_DIR="$HOME/.yaze/rollback"
LOCAL_Z3ED="$HOME/.local/bin/z3ed"
ORACLE_YAZE_LINK="$HOME/.yaze/oracle/yaze.app"
ORACLE_LAUNCHER="/Users/scawful/Zelda/Projects/Oracle-of-Secrets/Open Oracle.command"
ORACLE_LOCK_SCRIPT="/Users/scawful/src/hobby/oracle-of-secrets/Scripts/Agents/project_rom_lock.py"
DEFAULT_REPO="$HOME/src/hobby/yaze"

usage() {
  cat <<'EOF'
Usage:
  yaze-update --status
  yaze-update --stage [worktree_dir] [--stage-only] [--relaunch [--project PATH]]
  yaze-update --build [worktree_dir] [--stage-only] [--relaunch [--project PATH]]
  yaze-update [--wait-pid PID] [--relaunch [--project PATH]]

Manage local qualified builds and atomic updates for /Applications/yaze.app.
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

is_app_running() {
  # macOS ps/pgrep command lines can contain an app path as data. Ask the
  # kernel which executable each Yaze process actually mapped.
  # An optional bundle restricts the check to a single staging destination.
  ! /usr/bin/python3 - "$APP_DST" "$ORACLE_YAZE_LINK" "$QUAL_ROOT" "${1:-}" <<'PYPROC'
import ctypes
import os
from pathlib import Path
import re
import subprocess
import sys

installed, oracle, qualified, target = sys.argv[1:]
binary = Path("Contents/MacOS/yaze")
bundles = [target] if target else [installed, oracle]
executables = {(Path(bundle) / binary).resolve() for bundle in bundles}
root = Path(qualified).resolve()
candidates = subprocess.run(
    ["/usr/bin/pgrep", "-x", "yaze"], stdout=subprocess.PIPE, text=True)
if candidates.returncode not in (0, 1):
    sys.exit("Could not enumerate running Yaze processes.")

libproc = ctypes.CDLL("/usr/lib/libproc.dylib")
path = ctypes.create_string_buffer(4096)  # PROC_PIDPATHINFO_MAXSIZE
for pid in candidates.stdout.splitlines():
    if libproc.proc_pidpath(int(pid), path, len(path)) <= 0:
        continue  # Process exited or is inaccessible.
    executable = Path(os.fsdecode(path.value))
    if executable in executables:
        sys.exit(1)
    if not target and executable.is_relative_to(root):
        relative = executable.relative_to(root)
        # The stage_worktree layout uses the full Git object ID.
        if (len(relative.parts) == 5 and
                re.fullmatch(r"[0-9a-f]{40}(?:[0-9a-f]{24})?", relative.parts[0]) and
                Path(*relative.parts[1:]) == Path("yaze.app") / binary):
            sys.exit(1)
PYPROC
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
    local pinned_line
    pinned_line=$(sed -n '7p' "$ORACLE_LAUNCHER" | sed 's/^[[:space:]]*//')
    printf 'Oracle launch: %s\n' "$pinned_line"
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
  if ! bin_dir=$(resolve_bin_dir "$wt"); then
    printf 'Error: built yaze.app not found under %s/build\n' "$wt" >&2
    return 1
  fi

  local src_app="$bin_dir/yaze.app"
  local src_z3ed="$bin_dir/z3ed"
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

  rm -rf "$qual_dir/yaze.app"
  mv "$staging_app" "$qual_dir/yaze.app"

  if [[ -x "$src_z3ed" ]]; then
    cp -f "$src_z3ed" "$qual_dir/z3ed.tmp"
    chmod +x "$qual_dir/z3ed.tmp"
    /usr/bin/codesign --force --sign - "$qual_dir/z3ed.tmp" >/dev/null
    mv -f "$qual_dir/z3ed.tmp" "$qual_dir/z3ed"
  fi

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
    printf 'staged_at=%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    printf 'source_worktree=%s\n' "$wt"
  } > "$qual_dir/BUILD_INFO.txt.tmp"
  mv -f "$qual_dir/BUILD_INFO.txt.tmp" "$qual_dir/BUILD_INFO.txt"

  ln -sfn "$qual_dir" "$LATEST_LINK"
  printf 'Staged %s (%s) -> %s\n' "$short_sha" "$bin_sha" "$LATEST_LINK"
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
lines[13] = f'  if [[ "$oracle_actual" != {bin_sha} ]]; then\n'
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

relaunch_app() {
  local project_path="$1"
  if [[ -n "$project_path" ]]; then
    /usr/bin/open -a "$APP_DST" --args "--rom_file=$project_path"
  else
    /usr/bin/open -a "$APP_DST"
  fi
}

install_latest() {
  local wait_pid="$1"
  local do_relaunch="$2"
  local project_path="$3"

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

  local dst_stage="/Applications/.yaze.app.staging"
  rm -rf "$dst_stage"
  rsync -a --delete "$staged_app/" "$dst_stage/"
  /usr/bin/codesign --verify --deep --strict "$dst_stage" >/dev/null
  if [[ -d "$APP_DST" ]]; then
    rm -rf "$APP_DST"
  fi
  mv "$dst_stage" "$APP_DST"
  /usr/bin/codesign --verify --deep --strict "$APP_DST" >/dev/null

  if [[ -x "$latest_dir/z3ed" ]]; then
    mkdir -p "$(dirname "$LOCAL_Z3ED")"
    ln -sfn "$latest_dir/z3ed" "$LOCAL_Z3ED"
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
  update_oracle_launcher "$qual_sha" "$short_sha" "$actual_sha"

  printf 'Installed %s (%s)\n' "$APP_DST" "$actual_sha"
  if [[ "$do_relaunch" == "1" ]]; then
    relaunch_app "$project_path"
  fi
}

if [[ "${BASH_SOURCE[0]}" != "$0" ]]; then
  return
fi

mode="install"
worktree="$DEFAULT_REPO"
stage_only=0
wait_pid=""
project_path=""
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

if [[ -n "$project_path" && "$relaunch" != "1" ]]; then
  printf 'Error: --project requires --relaunch.\n' >&2
  exit 2
fi

case "$mode" in
  status)
    print_status
    ;;
  build)
    local_wt=$(cd "$worktree" && pwd)
    build_args=(yaze z3ed)
    if [[ ! -f "$local_wt/build/presets/mac-ai/CMakeCache.txt" ]]; then
      build_args=(--allow-new-build "${build_args[@]}")
    fi
    YAZE_AGENT_BUILD_LOCAL=1 "$local_wt/scripts/agent_build.sh" "${build_args[@]}"
    stage_worktree "$local_wt"
    if [[ "$stage_only" == "0" ]]; then
      if is_app_running && [[ -z "$wait_pid" ]]; then
        printf "Yaze is running; staged update only. Click 'Update & Relaunch' in Yaze to finish.\n"
      else
        install_latest "$wait_pid" "$relaunch" "$project_path"
      fi
    fi
    ;;
  stage)
    stage_worktree "$worktree"
    if [[ "$stage_only" == "0" ]]; then
      if is_app_running && [[ -z "$wait_pid" ]]; then
        printf "Yaze is running; staged update only. Click 'Update & Relaunch' in Yaze to finish.\n"
      else
        install_latest "$wait_pid" "$relaunch" "$project_path"
      fi
    fi
    ;;
  install)
    install_latest "$wait_pid" "$relaunch" "$project_path"
    ;;
esac
