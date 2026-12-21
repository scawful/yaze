#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_repo="${YAZE_NIGHTLY_SOURCE_REPO:-$repo_root}"

# Channel: dev (daily-driver builds), daily (promoted RelWithDebInfo) or release.
# Derived from YAZE_NIGHTLY_PREFIX's basename when YAZE_CHANNEL is unset; "dev" otherwise.
channel="${YAZE_CHANNEL:-}"
if [[ -z "$channel" ]]; then
  channel="dev"
  case "$(basename "${YAZE_NIGHTLY_PREFIX:-}")" in
    daily) channel="daily" ;;
    release) channel="release" ;;
  esac
fi
case "$channel" in
  dev) channel_title="Dev" ;;
  daily) channel_title="Daily" ;;
  release) channel_title="Release" ;;
  *)
    echo "[nightly-local] Unknown YAZE_CHANNEL '$channel' (expected dev, daily or release)." >&2
    exit 2
    ;;
esac

nightly_build_dir="${YAZE_NIGHTLY_BUILD_DIR:-$HOME/.yaze/$channel/build-$channel}"
nightly_build_type="${YAZE_NIGHTLY_BUILD_TYPE:-RelWithDebInfo}"
nightly_prefix="${YAZE_NIGHTLY_PREFIX:-$HOME/.local/yaze/$channel}"
nightly_component="${YAZE_NIGHTLY_COMPONENT:-yaze}"
nightly_bin_dir="${YAZE_NIGHTLY_BIN_DIR:-$nightly_prefix/bin}"
nightly_app_dir="${YAZE_NIGHTLY_APP_DIR:-$HOME/Applications}"
nightly_app_name="${YAZE_NIGHTLY_APP_NAME:-Yaze $channel_title.app}"
nightly_app_link="${YAZE_NIGHTLY_APP_LINK:-$nightly_app_dir/$nightly_app_name}"
nightly_ai_runtime="${YAZE_NIGHTLY_AI_RUNTIME:-ON}"
nightly_ai_features="${YAZE_NIGHTLY_AI_FEATURES:-$nightly_ai_runtime}"
nightly_agent_cli="${YAZE_NIGHTLY_AGENT_CLI:-ON}"
nightly_http_api="${YAZE_NIGHTLY_HTTP_API:-ON}"
nightly_prefer_system_grpc="${YAZE_NIGHTLY_PREFER_SYSTEM_GRPC:-ON}"
nightly_skip_install_rpath="${YAZE_NIGHTLY_SKIP_INSTALL_RPATH:-AUTO}"
nightly_build_jobs="${YAZE_BUILD_JOBS:-${CMAKE_BUILD_PARALLEL_LEVEL:-4}}"
keep_releases="${YAZE_KEEP_RELEASES:-3}"
fast_dev="${YAZE_FAST_DEV:-0}"
fast_with_cli=0
fast_run_qualify=0

case "$channel" in
  dev)
    channel_bundle_id="org.halext.yaze.dev"
    channel_display_name="Yaze Dev"
    ;;
  daily)
    channel_bundle_id="org.halext.yaze.daily"
    channel_display_name="Yaze"
    ;;
  release)
    channel_bundle_id="org.halext.yaze"
    channel_display_name="Yaze"
    ;;
esac

if [[ "$nightly_prefer_system_grpc" == "AUTO" ]]; then
  if command -v grpc_cpp_plugin >/dev/null 2>&1 && command -v protoc >/dev/null 2>&1; then
    nightly_prefer_system_grpc="ON"
  else
    nightly_prefer_system_grpc="OFF"
  fi
elif [[ "$nightly_prefer_system_grpc" == "ON" ]]; then
  if ! command -v grpc_cpp_plugin >/dev/null 2>&1 || ! command -v protoc >/dev/null 2>&1; then
    echo "[nightly-local] System gRPC requested but protoc/grpc_cpp_plugin missing; falling back to CPM build." >&2
    nightly_prefer_system_grpc="OFF"
  fi
fi

if [[ "$nightly_skip_install_rpath" == "AUTO" ]]; then
  if [[ "$(uname -s)" == "Darwin" ]]; then
    nightly_skip_install_rpath="ON"
  else
    nightly_skip_install_rpath="OFF"
  fi
fi

if [[ "$channel" != "dev" && "$nightly_build_type" != "RelWithDebInfo" ]]; then
  echo "[nightly-local] Channel '$channel' requires YAZE_NIGHTLY_BUILD_TYPE=RelWithDebInfo (got '$nightly_build_type'); refusing." >&2
  exit 2
fi

sha256_of() {
  if command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print $1}'
  else
    sha256sum "$1" | awk '{print $1}'
  fi
}

# CHANGES.txt: commits since the previous release of this channel. Falls back to
# the last 25 commits when there is no (reachable) previous release.
group_changes_commits() {
  local line=""
  local subject=""
  local prefix=""
  local re_feat='^feat(\([^)]*\))?!?:'
  local re_fix='^fix(\([^)]*\))?!?:'
  local re_refactor='^refactor(\([^)]*\))?!?:'
  local -a features=()
  local -a fixes=()
  local -a refactors=()
  local -a other=()

  while IFS= read -r line; do
    [[ -n "$line" ]] || continue
    subject="${line#* }"
    prefix="$(printf '%s' "$subject" | tr '[:upper:]' '[:lower:]')"
    if [[ "$prefix" =~ $re_feat ]]; then
      features+=("$line")
    elif [[ "$prefix" =~ $re_fix ]]; then
      fixes+=("$line")
    elif [[ "$prefix" =~ $re_refactor ]]; then
      refactors+=("$line")
    else
      other+=("$line")
    fi
  done

  if (( ${#features[@]} == 0 && ${#fixes[@]} == 0 && ${#refactors[@]} == 0 && ${#other[@]} == 0 )); then
    printf '# No changes since the previous %s release.\n' "$channel"
    return 0
  fi

  if (( ${#features[@]} > 0 )); then
    printf '## Features\n'
    printf '%s\n' "${features[@]}"
  fi
  if (( ${#fixes[@]} > 0 )); then
    printf '## Fixes\n'
    printf '%s\n' "${fixes[@]}"
  fi
  if (( ${#refactors[@]} > 0 )); then
    printf '## Refactors\n'
    printf '%s\n' "${refactors[@]}"
  fi
  if (( ${#other[@]} > 0 )); then
    printf '## Other\n'
    printf '%s\n' "${other[@]}"
  fi
}

write_changes_file() {
  local target_release_dir="$1"
  local target_source_repo="$2"
  local prev="${3:-}"
  local out="$target_release_dir/CHANGES.txt"
  local head_commit=""
  if ! git -C "$target_source_repo" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    printf '# channel=%s\n# No git history available for %s\n' "$channel" "$target_source_repo" > "$out"
    return 0
  fi
  head_commit="${4:-}"
  if [[ -z "$head_commit" ]]; then
    head_commit="$(git -C "$target_source_repo" rev-parse HEAD)"
  fi
  {
    printf '# channel=%s\n# commit=%s\n' "$channel" "$head_commit"
    if [[ -n "$prev" && "$prev" == "$head_commit" ]]; then
      printf '# previous=%s\n# No changes since the previous %s release.\n' "$prev" "$channel"
    elif [[ -n "$prev" ]] && git -C "$target_source_repo" cat-file -e "${prev}^{commit}" 2>/dev/null; then
      printf '# previous=%s\n' "$prev"
      git -C "$target_source_repo" log --oneline "${prev}..${head_commit}" | group_changes_commits
    else
      printf '# previous=none (last 25 commits)\n'
      git -C "$target_source_repo" log -n 25 --oneline "$head_commit" | group_changes_commits
    fi
  } > "$out"
}

stamp_manifest_channel() {
  local manifest_path="$1/manifest.json"
  local build_num="${2:-0}"
  local git_sha="${3:-}"
  [[ -f "$manifest_path" ]] || return 0
  python3 - "$manifest_path" "$channel" "$build_num" "$git_sha" <<'STAMP_PY'
import json, sys
path, channel, build_num, git_sha = sys.argv[1:5]
with open(path) as handle:
    data = json.load(handle)
data["channel"] = channel
if git_sha:
    data["git_sha"] = git_sha
try:
    data["build_number"] = int(build_num)
except ValueError:
    data["build_number"] = 0
with open(path, "w") as handle:
    json.dump(data, handle, indent=2)
    handle.write("\n")
STAMP_PY
}

verify_release_commit_consistency() {
  local target_release_dir="$1"
  local expected_commit="${2:-}"
  local target_source_repo="${3:-}"
  local expected_status="${4:-__UNCHECKED__}"

  local build_info_path="$target_release_dir/BUILD_INFO.txt"
  if [[ ! -f "$build_info_path" ]]; then
    echo "[nightly-local] Missing BUILD_INFO.txt in $target_release_dir" >&2
    return 1
  fi

  local build_commit=""
  build_commit="$(sed -n 's/^commit=//p' "$build_info_path" | head -n 1)"

  if [[ -n "$expected_commit" ]]; then
    if [[ -n "$target_source_repo" ]] &&
       git -C "$target_source_repo" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
      local live_commit=""
      local live_status=""
      live_commit="$(git -C "$target_source_repo" rev-parse HEAD 2>/dev/null || true)"
      if [[ "$live_commit" != "$expected_commit" ]]; then
        echo "[nightly-local] Source repo HEAD drifted during build: expected=$expected_commit actual=$live_commit" >&2
        return 1
      fi
      if [[ "$expected_status" != "__UNCHECKED__" ]]; then
        live_status="$(git -C "$target_source_repo" status --porcelain 2>/dev/null || true)"
        if [[ "$live_status" != "$expected_status" ]]; then
          echo "[nightly-local] Source repo worktree dirtiness changed during build." >&2
          return 1
        fi
      fi
    fi

    if [[ "$build_commit" != "$expected_commit" ]]; then
      echo "[nightly-local] BUILD_INFO.txt commit mismatch: expected=$expected_commit actual=${build_commit:-<empty>}" >&2
      return 1
    fi
  fi

  local manifest_path="$target_release_dir/manifest.json"
  if [[ -f "$manifest_path" ]]; then
    local manifest_sha=""
    if command -v python3 >/dev/null 2>&1; then
      manifest_sha=$(python3 -c 'import json, sys; print(str(json.load(open(sys.argv[1])).get(sys.argv[2], "")).strip())' "$manifest_path" git_sha)
    else
      manifest_sha=$(grep 'git_sha' "$manifest_path" | head -n 1 | tr -d '\042,' | sed 's/.*git_sha[[:space:]]*:[[:space:]]*//; s/[[:space:]]//g')
    fi

    if [[ -z "$manifest_sha" || "$manifest_sha" == "unknown" ]]; then
      echo "[nightly-local] Invalid git_sha in $manifest_path: '${manifest_sha:-<empty>}'" >&2
      return 1
    fi
    if [[ -z "$build_commit" ]]; then
      echo "[nightly-local] Missing commit= in $build_info_path to verify manifest git_sha ($manifest_sha)" >&2
      return 1
    fi
    if [[ "$build_commit" != "$manifest_sha"* ]]; then
      echo "[nightly-local] Release receipt mismatch before activating current: BUILD_INFO.txt=$build_commit manifest.json=$manifest_sha ($target_release_dir)" >&2
      return 1
    fi
  fi

  local info_channel=""
  local manifest_channel=""
  info_channel="$(sed -n 's/^channel=//p' "$build_info_path" | head -n 1)"
  if [[ -f "$manifest_path" ]] && command -v python3 >/dev/null 2>&1; then
    manifest_channel=$(python3 -c 'import json, sys; print(str(json.load(open(sys.argv[1])).get("channel", "")).strip())' "$manifest_path")
  fi
  if [[ -n "$info_channel" && -n "$manifest_channel" && "$info_channel" != "$manifest_channel" ]]; then
    echo "[nightly-local] Channel mismatch: BUILD_INFO.txt=$info_channel manifest.json=$manifest_channel ($target_release_dir)" >&2
    return 1
  fi
  if [[ -n "${YAZE_EXPECT_CHANNEL:-}" && "$info_channel" != "$YAZE_EXPECT_CHANNEL" ]]; then
    echo "[nightly-local] Channel mismatch: expected=$YAZE_EXPECT_CHANNEL BUILD_INFO.txt=${info_channel:-<empty>} ($target_release_dir)" >&2
    return 1
  fi

  return 0
}

if [[ "${1:-}" == "--print-config" ]]; then
  printf 'channel=%s\nprefix=%s\nbuild_type=%s\nbuild_dir=%s\nbin_dir=%s\napp_link=%s\n' \
    "$channel" "$nightly_prefix" "$nightly_build_type" "$nightly_build_dir" "$nightly_bin_dir" "$nightly_app_link"
  exit 0
fi

if [[ "${1:-}" == "--write-changes" ]]; then
  if [[ $# -lt 3 || $# -gt 5 ]]; then
    echo "Usage: $0 --write-changes <release_dir> <source_repo> [previous_commit] [commit]" >&2
    exit 2
  fi
  write_changes_file "$2" "$3" "${4:-}" "${5:-}"
  exit $?
fi

if [[ "${1:-}" == "--verify-release" ]]; then
  if [[ $# -lt 2 || $# -gt 4 ]]; then
    echo "Usage: $0 --verify-release <release_dir> [expected_commit] [source_repo]" >&2
    exit 2
  fi
  verify_release_commit_consistency "$2" "${3:-}" "${4:-}"
  exit $?
fi

# Site-local pixel fixtures may qualify a release before switching current.
if [[ "${1:-}" == "--qualify-release" ]]; then
  [[ $# -eq 3 ]] || exit 2
  if [[ -e "$3/verify-render" || -L "$3/verify-render" ]]; then
    "$3/verify-render" "$2"
  fi
  exit 0
fi

prune_old_releases() {
  local prefix="${1:-$nightly_prefix}"
  local keep="${2:-$keep_releases}"
  [[ "$keep" =~ ^[0-9]+$ ]] || return 0
  (( keep > 0 )) || return 0
  local releases_dir="$prefix/releases"
  [[ -d "$releases_dir" ]] || return 0

  # An editor can outlive several promotions. Its bundle may still be loading
  # icons, tools and other resources long after "previous" has moved on.
  local running_paths=""
  if [[ "$(uname -s)" == Darwin ]]; then
    # On macOS comm is an absolute path only when printed at full width.
    if ! running_paths="$(ps -axww -o comm=)" || [[ -z "$running_paths" ]]; then
      echo "[nightly-local] Cannot check running releases. Skipping prune." >&2
      return 0
    fi
  elif [[ -d /proc/self ]]; then
    running_paths="$(readlink /proc/[0-9]*/exe 2>/dev/null || true)"
    [[ -n "$running_paths" ]] || return 0
  else
    return 0
  fi

  local current_real=""
  local previous_real=""
  if [[ -L "$prefix/current" || -d "$prefix/current" ]]; then
    current_real="$(cd -P "$prefix/current" 2>/dev/null && pwd || true)"
  fi
  if [[ -L "$prefix/previous" || -d "$prefix/previous" ]]; then
    previous_real="$(cd -P "$prefix/previous" 2>/dev/null && pwd || true)"
  fi

  local -a all_dirs=()
  local entry=""
  while IFS= read -r entry; do
    [[ -n "$entry" ]] && all_dirs+=("$entry")
  done < <(find "$releases_dir" -mindepth 1 -maxdepth 1 -type d ! -name '*.failed' | sort -r)

  local kept=0
  local pruned=0
  local dir_real=""
  for entry in "${all_dirs[@]}"; do
    dir_real="$(cd -P "$entry" 2>/dev/null && pwd || true)"
    [[ -n "$dir_real" ]] || continue
    if [[ -n "$current_real" && "$dir_real" == "$current_real" ]] ||
       [[ -n "$previous_real" && "$dir_real" == "$previous_real" ]]; then
      ((kept += 1))
      continue
    fi
    if (( kept < keep )); then
      ((kept += 1))
      continue
    fi
    if [[ "$running_paths" == *"$dir_real/"* || "$running_paths" == *"$entry/"* ]]; then
      echo "[nightly-local] Keeping open release $entry"
      continue
    fi
    rm -rf "$entry"
    ((pruned += 1))
  done

  if (( pruned > 0 )); then
    echo "[nightly-local] Pruned $pruned old release(s) from $releases_dir (kept $kept)."
  fi
}

if [[ "${1:-}" == "--prune" ]]; then
  prune_old_releases "$nightly_prefix" "${2:-$keep_releases}"
  exit 0
fi

# Share the host compiler slot with agent_build.py across separate caches.
# Diagnostic modes above stay available while another build owns the slot.
gate="$HOME/.config/oos/yaze_build_lock.py"
if [[ "$(uname -s)" == Darwin && ( -f "$gate" || -L "$gate" ) &&
      ( "${OOS_HEAVY_LOCK_LANE:-}" != yaze-build || -z "${OOS_HEAVY_LOCK_OWNER_PID:-}" ) &&
      " $* " != *" --help "* && " $* " != *" -h "* ]]; then
  exec python3 "$gate" run --lane yaze-build --owner "yaze-install-$$" \
    --purpose "Install Yaze $channel" --wait 1800 --poll 5 -- bash "$0" "$@"
fi

while [[ $# -gt 0 ]]; do
  case "$1" in
    --fast)
      fast_dev=1
      shift
      ;;
    --with-cli)
      fast_with_cli=1
      shift
      ;;
    --qualify)
      fast_run_qualify=1
      shift
      ;;
    --keep)
      keep_releases="${2:-3}"
      shift 2
      ;;
    -h|--help)
      cat <<'USAGE'
Usage: install-nightly-local.sh [--fast [--with-cli] [--qualify]] [--keep N]
       install-nightly-local.sh --prune [N]
       install-nightly-local.sh --print-config

Modes:
  --fast      Dev-channel fast UI iteration: skip CMake reconfigure when cache
              matches source_repo, build only yaze (unless --with-cli or z3ed
              missing), use ad-hoc codesign, and skip slow render fixtures.
  --keep N    Retain at most N timestamped releases (plus current/previous).
              Defaults to YAZE_KEEP_RELEASES=3 (0 disables pruning).
  --prune [N] Prune old releases in the target channel without building.
USAGE
      exit 0
      ;;
    *)
      echo "[nightly-local] Unknown option: $1" >&2
      exit 2
      ;;
  esac
done

if [[ "$fast_dev" == "1" && "$channel" != "dev" ]]; then
  echo "[nightly-local] --fast is only allowed on channel=dev (got '$channel')." >&2
  exit 2
fi

ensure_bin_dir() {
  if [[ -L "$nightly_bin_dir" ]]; then
    local target
    target="$(readlink "$nightly_bin_dir")"
    if [[ -n "$target" ]]; then
      if [[ "$target" != /* ]]; then
        target="$(dirname "$nightly_bin_dir")/$target"
      fi
      if [[ ! -d "$target" ]]; then
        mkdir -p "$target"
      fi
    fi
  fi
  mkdir -p "$nightly_bin_dir"
}

ensure_app_link() {
  if [[ "$(uname -s)" != "Darwin" ]]; then
    return
  fi
  local app_source=""
  for candidate in \
    "$release_dir/yaze.app" \
    "$release_dir/Yaze.app" \
    "$release_dir/Yaze Nightly.app"; do
    if [[ -d "$candidate" ]]; then
      app_source="$nightly_prefix/current/$(basename "$candidate")"
      break
    fi
  done
  if [[ -z "$app_source" ]]; then
    return
  fi
  mkdir -p "$nightly_app_dir"
  if [[ -e "$nightly_app_link" && ! -L "$nightly_app_link" ]]; then
    echo "[nightly-local] Refusing to replace non-symlink app path: $nightly_app_link" >&2
    return 1
  fi
  # Preserve Finder visibility flags on an existing channel alias.
  if [[ "$(readlink "$nightly_app_link" 2>/dev/null || true)" != "$app_source" ]]; then
    ln -sfn "$app_source" "$nightly_app_link"
  fi
  mkdir -p "$nightly_prefix/Applications"
  ln -sfn "$nightly_app_link" "$nightly_prefix/Applications/$nightly_app_name"
}

validate_release() {
  local binary
  for binary in yaze z3ed; do
    if [[ ! -f "$release_dir/$binary" || ! -x "$release_dir/$binary" ]]; then
      echo "[nightly-local] Missing executable: $release_dir/$binary" >&2
      return 1
    fi
  done

  if [[ "$(uname -s)" == "Darwin" ]]; then
    local app_dir="$release_dir/yaze.app"
    if [[ ! -f "$app_dir/Contents/MacOS/yaze" || ! -x "$app_dir/Contents/MacOS/yaze" ]]; then
      echo "[nightly-local] Missing macOS app executable: $app_dir" >&2
      return 1
    fi
    if ! command -v codesign >/dev/null 2>&1; then
      echo "[nightly-local] codesign is required before activating a macOS nightly." >&2
      return 1
    fi
    local plist_path="$app_dir/Contents/Info.plist"
    if [[ -f "$plist_path" ]]; then
      local plist_build_number="${build_number:-${pre_build_number:-0}}"
      if [[ -x /usr/libexec/PlistBuddy ]]; then
        set_plist_string() {
          local key="$1"
          local val="$2"
          if /usr/libexec/PlistBuddy -c "Print :$key" "$plist_path" >/dev/null 2>&1; then
            /usr/libexec/PlistBuddy -c "Set :$key $val" "$plist_path"
          else
            /usr/libexec/PlistBuddy -c "Add :$key string $val" "$plist_path"
          fi
        }
        set_plist_string "CFBundleVersion" "$plist_build_number"
        set_plist_string "CFBundleIdentifier" "$channel_bundle_id"
        set_plist_string "CFBundleDisplayName" "$channel_display_name"
      elif command -v python3 >/dev/null 2>&1; then
        python3 - "$plist_path" "$plist_build_number" "$channel_bundle_id" "$channel_display_name" <<'PLIST_PY'
import plistlib, sys
path, build_num, bundle_id, display_name = sys.argv[1:5]
with open(path, "rb") as handle:
    plist = plistlib.load(handle)
plist["CFBundleVersion"] = str(build_num)
plist["CFBundleIdentifier"] = bundle_id
plist["CFBundleDisplayName"] = display_name
with open(path, "wb") as handle:
    plistlib.dump(plist, handle)
PLIST_PY
      fi
    fi
    # First "Developer ID Application" identity in the login keychain, if any.
    find_developer_id_identity() {
      security find-identity -v -p codesigning 2>/dev/null |
        sed -n 's/.*"\(Developer ID Application: [^"]*\)".*/\1/p' |
        head -n 1
    }
    # All installation/resource copying is complete before sealing the bundle.
    local effective_identity="${CODESIGN_IDENTITY:-}"
    if [[ "$fast_dev" == "1" ]]; then
      effective_identity="-"
    elif [[ -z "$effective_identity" && "${YAZE_CODESIGN_AUTO:-1}" != "0" ]] &&
         command -v security >/dev/null 2>&1; then
      effective_identity="$(find_developer_id_identity || true)"
    fi
    if [[ -n "$effective_identity" && "$effective_identity" != "-" ]]; then
      local entitlements_plist
      entitlements_plist="$(mktemp "${TMPDIR:-/tmp}/yaze-entitlements.XXXXXX")"
      cat > "$entitlements_plist" <<'ENTITLEMENTS_EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>com.apple.security.cs.disable-library-validation</key>
  <true/>
</dict>
</plist>
ENTITLEMENTS_EOF
      if ! codesign --force --deep --options runtime --timestamp \
           --entitlements "$entitlements_plist" \
           --sign "$effective_identity" "$app_dir"; then
        echo "[nightly-local] Timestamp server unavailable; retrying codesign without timestamp." >&2
        codesign --force --deep --options runtime --timestamp=none \
          --entitlements "$entitlements_plist" \
          --sign "$effective_identity" "$app_dir"
      fi
      rm -f "$entitlements_plist"
      echo "[nightly-local] Signed yaze.app with: $effective_identity"
    else
      codesign --force --deep --sign - "$app_dir"
      echo "[nightly-local] Signed yaze.app with: ad-hoc (-)"
    fi
    codesign --verify --deep --strict "$app_dir"
  fi

  for binary in yaze z3ed; do
    if ! "$release_dir/$binary" --version; then
      echo "[nightly-local] Executable failed to load: $release_dir/$binary" >&2
      return 1
    fi
  done
}

activate_release() {
  local current="$nightly_prefix/current"
  local previous="$nightly_prefix/previous"
  if [[ -e "$current" && ! -L "$current" ]]; then
    echo "[nightly-local] Refusing to replace non-symlink current path: $current" >&2
    return 1
  fi
  local prev_target=""
  if [[ -L "$current" ]]; then
    prev_target="$(readlink "$current" 2>/dev/null || true)"
  fi
  local activation_dir
  activation_dir="$(mktemp -d "$nightly_prefix/.activate.XXXXXX")"
  ln -s "$release_dir" "$activation_dir/current"
  # Both forms replace the symlink itself, never a directory it points into.
  local rename_flags="-fT"
  if [[ "$(uname -s)" == "Darwin" ]]; then
    rename_flags="-fh"
  fi
  if ! mv "$rename_flags" "$activation_dir/current" "$current"; then
    rm -f "$activation_dir/current"
    rmdir "$activation_dir"
    return 1
  fi
  if [[ -n "$prev_target" && "$prev_target" != "$release_dir" && -d "$prev_target" ]]; then
    if [[ ! -e "$previous" || -L "$previous" ]]; then
      ln -s "$prev_target" "$activation_dir/previous"
      if ! mv "$rename_flags" "$activation_dir/previous" "$previous"; then
        rm -f "$activation_dir/previous"
      fi
    fi
  fi
  rmdir "$activation_dir"
}

normalize_app_bundle() {
  local app_dir=""
  if [[ -d "$release_dir/yaze.app" ]]; then
    app_dir="$release_dir/yaze.app"
  elif [[ -d "$release_dir/Yaze.app" ]]; then
    app_dir="$release_dir/Yaze.app"
    ln -sfn "Yaze.app" "$release_dir/yaze.app"
  elif [[ -d "$release_dir/Contents" ]]; then
    mkdir -p "$release_dir/yaze.app"
    mv "$release_dir/Contents" "$release_dir/yaze.app/"
    app_dir="$release_dir/yaze.app"
  fi

  if [[ -n "$app_dir" ]]; then
    local app_bin="$app_dir/Contents/MacOS/yaze"
    if [[ -x "$app_bin" ]]; then
      ln -sfn "$app_bin" "$release_dir/yaze"
    fi
  fi
}

normalize_bin_layout() {
  local binary
  for binary in yaze z3ed; do
    if [[ ! -e "$release_dir/$binary" && ! -L "$release_dir/$binary" &&
          -f "$release_dir/bin/$binary" && -x "$release_dir/bin/$binary" ]]; then
      ln -s "bin/$binary" "$release_dir/$binary"
    fi
  done
}

fallback_install() {
  echo "[nightly-local] Running fallback install copy."
  rm -rf "$release_dir/yaze.app" "$release_dir/assets"

  if [[ -d "$nightly_build_dir/bin/yaze.app" ]]; then
    cp -R "$nightly_build_dir/bin/yaze.app" "$release_dir/"
  elif [[ -f "$nightly_build_dir/bin/yaze" ]]; then
    cp -f "$nightly_build_dir/bin/yaze" "$release_dir/"
  else
    echo "[nightly-local] Missing yaze build output under $nightly_build_dir/bin" >&2
    return 1
  fi

  if [[ -f "$nightly_build_dir/bin/z3ed" ]]; then
    cp -f "$nightly_build_dir/bin/z3ed" "$release_dir/"
  elif [[ -f "$nightly_build_dir/bin/$nightly_build_type/z3ed" ]]; then
    cp -f "$nightly_build_dir/bin/$nightly_build_type/z3ed" "$release_dir/"
  else
    echo "[nightly-local] Missing z3ed build output under $nightly_build_dir/bin" >&2
    return 1
  fi

  if [[ -d "$source_repo/assets" ]]; then
    cp -R "$source_repo/assets" "$release_dir/assets"
  fi

  if [[ -f "$source_repo/README.md" ]]; then
    cp -f "$source_repo/README.md" "$release_dir/"
  fi
  if [[ -f "$source_repo/LICENSE" ]]; then
    cp -f "$source_repo/LICENSE" "$release_dir/"
  fi
  if [[ -f "$nightly_build_dir/manifest.json" ]]; then
    cp -f "$nightly_build_dir/manifest.json" "$release_dir/"
  fi
}

cmake_generator="Ninja"
if ! command -v ninja >/dev/null 2>&1; then
  cmake_generator="Unix Makefiles"
fi

mkdir -p "$nightly_build_dir"
nightly_lock_dir="$nightly_build_dir/.install-nightly.lock"
if ! mkdir "$nightly_lock_dir" 2>/dev/null; then
  lock_holder="$(cat "$nightly_lock_dir/pid" 2>/dev/null || echo unknown)"
  echo "[nightly-local] Build directory locked by another run ($lock_holder): $nightly_lock_dir" >&2
  exit 1
fi
printf 'pid=%s started_at=%s\n' "$$" "$(date -u +%Y-%m-%dT%H:%M:%SZ)" > "$nightly_lock_dir/pid"
cleanup_nightly_lock() {
  rm -f "$nightly_lock_dir/pid"
  rmdir "$nightly_lock_dir" 2>/dev/null || true
}
trap cleanup_nightly_lock EXIT INT TERM

prev_commit=""
if [[ -f "$nightly_prefix/current/BUILD_INFO.txt" ]]; then
  prev_commit="$(sed -n 's/^commit=//p' "$nightly_prefix/current/BUILD_INFO.txt" | head -n 1)"
fi
pre_commit=""
pre_short_commit=""
pre_build_number="0"
pre_status=""
pre_dirty=""
if git -C "$source_repo" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  pre_commit="$(git -C "$source_repo" rev-parse HEAD 2>/dev/null || true)"
  pre_short_commit="$(git -C "$source_repo" rev-parse --short HEAD 2>/dev/null || true)"
  pre_build_number="$(git -C "$source_repo" rev-list --count HEAD 2>/dev/null || echo 0)"
  if [[ ! "$pre_build_number" =~ ^[0-9]+$ ]]; then
    pre_build_number="0"
  fi
  pre_status="$(git -C "$source_repo" status --porcelain 2>/dev/null || true)"
  if [[ -n "$pre_status" ]]; then
    pre_dirty="true"
  else
    pre_dirty="false"
  fi
fi
build_number="$pre_build_number"

export YAZE_BUILD_CHANNEL="$channel"
need_configure=1
if [[ "$fast_dev" == "1" && -f "$nightly_build_dir/CMakeCache.txt" ]]; then
  cached_home="$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$nightly_build_dir/CMakeCache.txt" | head -n 1)"
  if [[ -n "$cached_home" && "$cached_home" -ef "$source_repo" ]]; then
    need_configure=0
    echo "[nightly-local] --fast: reusing configured CMake cache at $nightly_build_dir"
  fi
fi

if (( need_configure == 1 )); then
  echo "[nightly-local] Configuring build ($cmake_generator, $nightly_build_type, channel=$channel)"
  cmake -S "$source_repo" -B "$nightly_build_dir" -G "$cmake_generator" \
    -DCMAKE_BUILD_TYPE="$nightly_build_type" \
    -DYAZE_ENABLE_GRPC=ON \
    -DYAZE_ENABLE_REMOTE_AUTOMATION=ON \
    -DYAZE_PREFER_SYSTEM_GRPC="$nightly_prefer_system_grpc" \
    -DYAZE_ENABLE_AI_RUNTIME="$nightly_ai_runtime" \
    -DYAZE_ENABLE_AI="$nightly_ai_features" \
    -DYAZE_ENABLE_AGENT_CLI="$nightly_agent_cli" \
    -DYAZE_ENABLE_HTTP_API="$nightly_http_api" \
    -DCMAKE_SKIP_INSTALL_RPATH="$nightly_skip_install_rpath" \
    -DYAZE_BUILD_CHANNEL="$channel" \
    -DYAZE_BUILD_TESTS=OFF
fi

build_targets=(yaze z3ed)
if [[ "$fast_dev" == "1" && "$fast_with_cli" == "0" ]]; then
  if [[ -x "$nightly_build_dir/bin/z3ed" || -x "$nightly_build_dir/bin/$nightly_build_type/z3ed" ]]; then
    build_targets=(yaze)
    echo "[nightly-local] --fast: building yaze only (reusing existing z3ed; pass --with-cli to rebuild z3ed)"
  fi
fi

echo "[nightly-local] Building ${build_targets[*]}"
cmake --build "$nightly_build_dir" --config "$nightly_build_type" \
  --target "${build_targets[@]}" --parallel "$nightly_build_jobs"

stamp="$(date +%Y%m%d-%H%M%S)"
mkdir -p "$nightly_prefix/releases"
release_dir="$(mktemp -d "$nightly_prefix/releases/$stamp.XXXXXX")"

echo "[nightly-local] Installing to $release_dir"
if ! cmake --install "$nightly_build_dir" --prefix "$release_dir" --component "$nightly_component" --config "$nightly_build_type"; then
  echo "[nightly-local] cmake --install failed; attempting fallback copy." >&2
  fallback_install
fi
normalize_app_bundle
normalize_bin_layout
validate_release

commit="$pre_commit"
short_commit="$pre_short_commit"
version=""
dirty="$pre_dirty"
if [[ -f "$source_repo/VERSION" ]]; then
  version="$(tr -d ' \n' < "$source_repo/VERSION")"
fi
describe="$commit"
if [[ -n "$version" && -n "$short_commit" ]]; then
  describe="v${version}-g${short_commit}"
fi

{
  [[ -n "$commit" ]] && echo "commit=$commit"
  [[ -n "$describe" ]] && echo "describe=$describe"
  [[ -n "$version" ]] && echo "version=$version"
  echo "build_number=$build_number"
  [[ -n "$dirty" ]] && echo "dirty=$dirty"
  echo "source_repo=$source_repo"
  echo "channel=$channel"
  echo "build_type=$nightly_build_type"
  echo "binary_sha256=$(sha256_of "$release_dir/yaze.app/Contents/MacOS/yaze" 2>/dev/null || sha256_of "$release_dir/yaze")"
  echo "cli_sha256=$(sha256_of "$release_dir/z3ed")"
  echo "installed_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$release_dir/BUILD_INFO.txt"

stamp_manifest_channel "$release_dir" "$build_number" "$short_commit"
write_changes_file "$release_dir" "$source_repo" "$prev_commit"
if ! "$release_dir/z3ed" --version | grep -Fq "· $channel"; then
  echo "[nightly-local] z3ed --version does not report channel '$channel'." >&2
  exit 1
fi

verify_release_commit_consistency "$release_dir" "$pre_commit" "$source_repo" "$pre_status"

if [[ "$fast_dev" != "1" || "$fast_run_qualify" == "1" ]]; then
  "$0" --qualify-release "$release_dir" "$nightly_prefix"
else
  echo "[nightly-local] --fast: skipped site-local render qualification (pass --qualify to run)"
fi
ensure_bin_dir

write_wrapper() {
  # $1 = wrapper name, $2 = exec target relative to current/ (yaze or a CLI), $3 = extra args
  local name="$1"
  local kind="$2"
  local extra="${3:-}"
  local path="$nightly_bin_dir/$name"
  if [[ "$kind" == "app" ]]; then
    sed -e "s|@PREFIX@|$nightly_prefix|g" -e "s|@NAME@|$name|g" -e "s|@EXTRA@|$extra|g" > "$path" <<'WRAPPER_EOF'
#!/usr/bin/env bash
set -euo pipefail
prefix="${YAZE_CHANNEL_PREFIX:-@PREFIX@}"
binary="$prefix/current/yaze"
resolve_app() {
  local candidate
  for candidate in \
    "$prefix/current/yaze.app/Contents/MacOS/yaze" \
    "$prefix/current/Yaze.app/Contents/MacOS/yaze" \
    "$prefix/current/Contents/MacOS/yaze"; do
    if [[ -x "$candidate" ]]; then
      echo "$candidate"
      return 0
    fi
  done
  return 1
}
if [[ -x "$binary" ]]; then
  exec "$binary" @EXTRA@"$@"
fi
if app_bin="$(resolve_app)"; then
  exec "$app_bin" @EXTRA@"$@"
fi
echo "[@NAME@] Missing install under $prefix/current. Run scripts/install-nightly-local.sh." >&2
exit 1
WRAPPER_EOF
  else
    sed -e "s|@PREFIX@|$nightly_prefix|g" -e "s|@NAME@|$name|g" -e "s|@BINARY@|$kind|g" > "$path" <<'WRAPPER_EOF'
#!/usr/bin/env bash
set -euo pipefail
prefix="${YAZE_CHANNEL_PREFIX:-@PREFIX@}"
binary="$prefix/current/@BINARY@"
if [[ -x "$binary" ]]; then
  exec "$binary" "$@"
fi
echo "[@NAME@] Missing install under $prefix/current. Run scripts/install-nightly-local.sh." >&2
exit 1
WRAPPER_EOF
  fi
  chmod +x "$path"
}

write_wrapper "yaze-$channel" app
write_wrapper "yaze-$channel-grpc" app "--grpc "
write_wrapper "z3ed-$channel" z3ed
if [[ "$channel" == dev && -f "$nightly_bin_dir/z3ed-nightly" ]] &&
   grep -q '/.local/yaze/nightly' "$nightly_bin_dir/z3ed-nightly"; then
  write_wrapper "z3ed-nightly" z3ed
fi
write_wrapper "yaze-mcp-$channel" yaze_mcp

ensure_app_link
activate_release
prune_old_releases "$nightly_prefix" "$keep_releases"
if [[ "${YAZE_SYNC_LOCAL_BIN:-0}" == "1" && -x "$nightly_prefix/current/z3ed" ]]; then
  mkdir -p "$HOME/.local/bin"
  ln -sfn "$nightly_prefix/current/z3ed" "$HOME/.local/bin/z3ed"
fi
if [[ "$channel" == daily && "$nightly_prefix" == "$HOME/.local/yaze/daily" ]]; then
  "$repo_root/scripts/dev/yaze-gateway.sh" sync-daily
fi

echo "[nightly-local] Installed $describe to $release_dir"
if [[ -n "$nightly_app_link" && -L "$nightly_app_link" ]]; then
  echo "[nightly-local] macOS app link: $nightly_app_link"
fi
if ! command -v "yaze-$channel" >/dev/null 2>&1; then
  echo "[nightly-local] Note: $nightly_bin_dir is not on your PATH. Add it to use wrappers."
fi
echo "[nightly-local] Channel: $channel (CHANGES.txt: $release_dir/CHANGES.txt)"
echo "[nightly-local] Wrappers: $nightly_bin_dir/yaze-$channel, yaze-$channel-grpc, z3ed-$channel, yaze-mcp-$channel"
