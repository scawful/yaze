#!/usr/bin/env bash
# Promote a verified release from one local channel to another (default dev -> daily).
#
# The default mode relabels the exact tested artifact: it copies the source
# channel's current release, records channel=<to> in BUILD_INFO.txt and
# manifest.json (yaze reads BUILD_INFO.txt's channel= at runtime), writes
# CHANGES.txt, then activates <to>/current and the "Yaze <To>.app" link.
# --rebuild instead runs install-nightly-local.sh with YAZE_CHANNEL=<to> so the
# channel is compiled in (cold build when the daily build dir is new).
#
# Idempotent: re-running for a commit that is already promoted verifies it and exits 0.
set -euo pipefail

# The editor and z3ed honor this runtime override before BUILD_INFO.txt.
# Qualify the staged files even when the calling shell just built Dev.
unset YAZE_BUILD_CHANNEL

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
installer="$script_dir/install-nightly-local.sh"
channel_root="${YAZE_CHANNEL_ROOT:-$HOME/.local/yaze}"
app_dir="${YAZE_NIGHTLY_APP_DIR:-$HOME/Applications}"
codesign_bin="${YAZE_PROMOTE_CODESIGN:-/usr/bin/codesign}"

from="dev"
to="daily"
source_repo_override=""
rebuild=0
defer_gateway=0

usage() {
  cat <<'USAGE'
Usage: promote-channel-local.sh [--from dev|daily] [--to daily|release] [--source-repo PATH] [--rebuild] [--defer-gateway]

Defaults: --from dev --to daily. Only RelWithDebInfo, clean (dirty=false) releases promote.
--defer-gateway leaves a running gateway alone during desktop promotion.
Run scripts/dev/yaze-gateway.sh sync-daily when its clients can reconnect.
Environment: YAZE_CHANNEL_ROOT (default ~/.local/yaze), YAZE_NIGHTLY_APP_DIR (default ~/Applications).
USAGE
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --from) from="${2:-}"; shift 2 ;;
    --to) to="${2:-}"; shift 2 ;;
    --source-repo) source_repo_override="${2:-}"; shift 2 ;;
    --rebuild) rebuild=1; shift ;;
    --defer-gateway) defer_gateway=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "[promote] Unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

for value in "$from" "$to"; do
  case "$value" in
    dev|daily|release) ;;
    *) echo "[promote] Unknown channel '$value' (expected dev, daily or release)." >&2; exit 2 ;;
  esac
done
if [[ "$from" == "$to" ]]; then
  echo "[promote] --from and --to must differ." >&2
  exit 2
fi
if [[ "$to" == "dev" ]]; then
  echo "[promote] Promotion targets daily or release, not dev." >&2
  exit 2
fi

title_of() {
  case "$1" in dev) echo Dev ;; daily) echo Daily ;; release) echo Release ;; esac
}
info_value() {
  sed -n "s/^$2=//p" "$1/BUILD_INFO.txt" 2>/dev/null | head -n 1
}
sha256_of() {
  /usr/bin/shasum -a 256 "$1" | awk '{print $1}'
}

from_prefix="$channel_root/$from"
to_prefix="$channel_root/$to"
if [[ ! -L "$from_prefix/current" && ! -d "$from_prefix/current" ]]; then
  echo "[promote] No $from release at $from_prefix/current." >&2
  exit 1
fi
from_dir="$(cd -P "$from_prefix/current" && pwd)"

commit="$(info_value "$from_dir" commit)"
build_type="$(info_value "$from_dir" build_type)"
dirty="$(info_value "$from_dir" dirty)"
source_repo="${source_repo_override:-$(info_value "$from_dir" source_repo)}"
if [[ -z "$commit" ]]; then
  echo "[promote] $from_dir/BUILD_INFO.txt has no commit=." >&2
  exit 1
fi
if [[ "$build_type" != "RelWithDebInfo" ]]; then
  echo "[promote] Refusing to promote build_type='${build_type:-<empty>}' to $to; only RelWithDebInfo promotes." >&2
  exit 2
fi
if [[ "$dirty" != "false" ]]; then
  echo "[promote] Refusing to promote a dirty $from build ($commit)." >&2
  exit 2
fi
"$installer" --verify-release "$from_dir" "$commit"
for pair in "yaze:binary_sha256" "z3ed:cli_sha256"; do
  if [[ "$(sha256_of "$from_dir/${pair%:*}")" != "$(info_value "$from_dir" "${pair#*:}")" ]]; then
    echo "[promote] Source ${pair%:*} differs from its release receipt." >&2
    exit 1
  fi
done

to_current="$to_prefix/current"
prev_commit=""
if [[ -f "$to_current/BUILD_INFO.txt" ]]; then
  prev_commit="$(info_value "$to_current" commit)"
fi

verify_promoted() {
  local dir="$1"
  YAZE_EXPECT_CHANNEL="$to" "$installer" --verify-release "$dir" "$commit"
  [[ -s "$dir/CHANGES.txt" ]] || { echo "[promote] Missing CHANGES.txt in $dir" >&2; return 1; }
  [[ "$(info_value "$dir" build_type)" == "RelWithDebInfo" ]] || { echo "[promote] $dir is not RelWithDebInfo" >&2; return 1; }
  [[ "$(sha256_of "$dir/z3ed")" == "$(info_value "$dir" cli_sha256)" ]] || return 1
  [[ "$(sha256_of "$dir/yaze")" == "$(info_value "$dir" binary_sha256)" ]] || return 1
  local binary
  for binary in z3ed yaze; do
    if ! "$dir/$binary" --version | grep -Fq "· $to"; then
      echo "[promote] $dir/$binary --version does not report channel '$to'." >&2
      return 1
    fi
  done
  if [[ -d "$dir/yaze.app" ]]; then
    "$codesign_bin" --verify --deep --strict "$dir/yaze.app"
  fi
}

link_app() {
  local name="Yaze $(title_of "$to").app"
  local link="$app_dir/$name"
  [[ -d "$to_current/yaze.app" ]] || return 0
  mkdir -p "$app_dir" "$to_prefix/Applications"
  if [[ -e "$link" && ! -L "$link" ]]; then
    echo "[promote] Refusing to replace non-symlink app path: $link" >&2
    return 1
  fi
  # Preserve Finder visibility flags on an existing channel alias.
  if [[ "$(readlink "$link" 2>/dev/null || true)" != "$to_prefix/current/yaze.app" ]]; then
    ln -sfn "$to_prefix/current/yaze.app" "$link"
  fi
  ln -sfn "$link" "$to_prefix/Applications/$name"
}

sync_consumers() {
  if [[ "$defer_gateway" == 1 && "$to" == daily ]]; then
    echo "[promote] Gateway unchanged. Run scripts/dev/yaze-gateway.sh sync-daily after clients finish."
    return 0
  fi
  # Only the local Daily deployment owns this host's gateway. Private
  # promotions and deliberately pinned gateways have independent lifecycles.
  if [[ "$to" == daily && "$channel_root" == "$HOME/.local/yaze" ]]; then
    "$script_dir/dev/yaze-gateway.sh" sync-daily
  fi
}

if [[ -d "$to_current" && "$(info_value "$to_current" commit)" == "$commit" &&
      "$(info_value "$to_current" channel)" == "$to" ]] && verify_promoted "$to_current" >/dev/null 2>&1; then
  "$installer" --qualify-release "$to_current" "$to_prefix"
  link_app
  sync_consumers
  echo "[promote] $to is already at $commit ($(cd -P "$to_current" && pwd)); verified, nothing to do."
  exit 0
fi

if [[ "$rebuild" == 1 ]]; then
  if [[ -z "$source_repo" || ! -d "$source_repo" ]]; then
    echo "[promote] --rebuild needs the source repo (pass --source-repo)." >&2
    exit 1
  fi
  if [[ "$(git -C "$source_repo" rev-parse HEAD)" != "$commit" || -n "$(git -C "$source_repo" status --porcelain)" ]]; then
    echo "[promote] $source_repo must be clean at $commit to rebuild $to." >&2
    exit 1
  fi
  YAZE_CHANNEL="$to" YAZE_NIGHTLY_PREFIX="$to_prefix" YAZE_NIGHTLY_SOURCE_REPO="$source_repo" "$installer"
  verify_promoted "$to_current"
  sync_consumers
  echo "[promote] Rebuilt $to at $commit -> $(cd -P "$to_current" && pwd)"
  exit 0
fi

mkdir -p "$to_prefix/releases"
release_dir="$(mktemp -d "$to_prefix/releases/$(date +%Y%m%d-%H%M%S).XXXXXX")"
failed() {
  local rc=$?
  if [[ -n "${release_dir:-}" && -d "$release_dir" ]]; then
    echo "[promote] Failed; staging directory kept at ${release_dir}.failed" >&2
    mv "$release_dir" "${release_dir}.failed" 2>/dev/null || true
  fi
  exit "$rc"
}
trap failed ERR

/usr/bin/ditto "$from_dir" "$release_dir"
if [[ -d "$release_dir/yaze.app/Contents/MacOS" ]]; then
  ln -sfn "$release_dir/yaze.app/Contents/MacOS/yaze" "$release_dir/yaze"
fi
if [[ -d "$release_dir/yaze.app" ]]; then
  target_bundle_id="org.halext.yaze.$to"
  target_display_name="Yaze"
  if [[ "$to" == "release" ]]; then
    target_bundle_id="org.halext.yaze"
    target_display_name="Yaze"
  fi
  plist_path="$release_dir/yaze.app/Contents/Info.plist"
  if [[ -f "$plist_path" ]]; then
    python3 - "$plist_path" "$target_bundle_id" "$target_display_name" <<'PROMOTE_PLIST_PY'
import plistlib, sys
path, bundle_id, display_name = sys.argv[1:4]
with open(path, "rb") as handle:
    plist = plistlib.load(handle)
plist["CFBundleIdentifier"] = bundle_id
plist["CFBundleDisplayName"] = display_name
with open(path, "wb") as handle:
    plistlib.dump(plist, handle)
PROMOTE_PLIST_PY
    # Info.plist changed; re-seal the bundle signature.
    "$codesign_bin" --force --deep --sign - "$release_dir/yaze.app"
  elif ! "$codesign_bin" --verify --deep --strict "$release_dir/yaze.app" 2>/dev/null; then
    "$codesign_bin" --force --deep --sign - "$release_dir/yaze.app"
  fi
fi

app_bin="$release_dir/yaze.app/Contents/MacOS/yaze"
[[ -x "$app_bin" ]] || app_bin="$release_dir/yaze"
{
  grep -Ev '^(channel|binary_sha256|cli_sha256|installed_at|promoted_from|promoted_from_release|promoted_at)=' "$from_dir/BUILD_INFO.txt"
  echo "channel=$to"
  echo "binary_sha256=$(sha256_of "$app_bin")"
  echo "cli_sha256=$(sha256_of "$release_dir/z3ed")"
  echo "promoted_from=$from"
  echo "promoted_from_release=$(basename "$from_dir")"
  echo "promoted_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "installed_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$release_dir/BUILD_INFO.txt"

YAZE_CHANNEL="$to" python3 - "$release_dir/manifest.json" "$to" <<'PROMOTE_PY'
import json, os, sys
path, channel = sys.argv[1:3]
if os.path.exists(path):
    with open(path) as handle:
        data = json.load(handle)
    data["channel"] = channel
    with open(path, "w") as handle:
        json.dump(data, handle, indent=2)
        handle.write("\n")
PROMOTE_PY

YAZE_CHANNEL="$to" "$installer" --write-changes "$release_dir" "${source_repo:-/nonexistent}" "$prev_commit" "$commit"
verify_promoted "$release_dir"
"$installer" --qualify-release "$release_dir" "$to_prefix"

prev_target=""
if [[ -L "$to_current" ]]; then
  prev_target="$(readlink "$to_current" 2>/dev/null || true)"
fi
current_tmp="$(mktemp -d "$to_prefix/.activate.XXXXXX")"
ln -s "$release_dir" "$current_tmp/current"
if [[ -e "$to_current" && ! -L "$to_current" ]]; then
  echo "[promote] Refusing to replace non-symlink current path: $to_current" >&2
  false
fi
mv -fh "$current_tmp/current" "$to_current"
if [[ -n "$prev_target" && "$prev_target" != "$release_dir" && -d "$prev_target" ]]; then
  to_previous="$to_prefix/previous"
  if [[ ! -e "$to_previous" || -L "$to_previous" ]]; then
    ln -s "$prev_target" "$current_tmp/previous"
    mv -fh "$current_tmp/previous" "$to_previous" || rm -f "$current_tmp/previous"
  fi
fi
rmdir "$current_tmp"
trap - ERR
link_app
verify_promoted "$to_current"
YAZE_CHANNEL="$to" YAZE_NIGHTLY_PREFIX="$to_prefix" "$installer" --prune
if [[ "$to" == "daily" && "$channel_root" == "$HOME/.local/yaze" && -x "$to_current/z3ed" ]]; then
  mkdir -p "$HOME/.local/bin"
  ln -sfn "$to_current/z3ed" "$HOME/.local/bin/z3ed"
fi
sync_consumers
echo "[promote] Promoted $from -> $to at $commit"
echo "[promote] $to_current -> $release_dir"
echo "[promote] CHANGES: $release_dir/CHANGES.txt"
