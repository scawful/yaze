#!/usr/bin/env bash
set -euo pipefail

LABEL="com.scawful.yaze-remote-gateway"
DOMAIN="gui/$(id -u)"
SERVICE="${DOMAIN}/${LABEL}"
PLIST="${HOME}/Library/LaunchAgents/${LABEL}.plist"
GATEWAY_DIR="${HOME}/.yaze/gateway"
ENV_FILE="${GATEWAY_DIR}/gateway.env"
LOG_FILE="${HOME}/Library/Logs/yaze-remote-gateway.log"
DEFAULT_DEVICE_ID="3F2FF203-318D-59B3-ADBC-651CDBFECEC7"

# Defaults (overridden by ~/.yaze/gateway/gateway.env)
YAZE_GATEWAY_BIN="${GATEWAY_DIR}/z3ed"
YAZE_GATEWAY_HOST="0.0.0.0"
YAZE_GATEWAY_PORT="8080"
YAZE_GATEWAY_PROJECT="${YAZE_ORACLE_PROJECT_ROOT:-${HOME}/Zelda/Projects/Oracle-of-Secrets}/Oracle-of-Secrets.yazeproj/project.yaze"
YAZE_GATEWAY_BOARD_PROXY="http://127.0.0.1:55260"
YAZE_GATEWAY_TOKEN_FILE="${HOME}/.yaze/remote-api.token"
YAZE_GATEWAY_ALLOW_COMMANDS="false"

if [[ -f "${ENV_FILE}" ]]; then
  # shellcheck source=/dev/null
  source "${ENV_FILE}"
fi

detect_lan_ip() {
  local ip=""
  for iface in en0 en1; do
    ip="$(ipconfig getifaddr "${iface}" 2>/dev/null || true)"
    if [[ -n "${ip}" ]]; then
      printf '%s\n' "${ip}"
      return 0
    fi
  done
  printf '192.168.1.216\n'
}

detect_tailscale_ip() {
  local ip=""
  if command -v tailscale >/dev/null 2>&1; then
    ip="$(tailscale ip -4 2>/dev/null | head -n 1 || true)"
  elif [[ -x /Applications/Tailscale.app/Contents/MacOS/Tailscale ]]; then
    ip="$(/Applications/Tailscale.app/Contents/MacOS/Tailscale ip -4 2>/dev/null | head -n 1 || true)"
  fi
  if [[ -n "${ip}" ]]; then
    printf '%s\n' "${ip}"
  else
    printf '100.115.9.3\n'
  fi
}

is_loaded() {
  launchctl print "${SERVICE}" >/dev/null 2>&1
}

wait_for_health() {
  local attempts="${1:-30}"
  local url="http://127.0.0.1:${YAZE_GATEWAY_PORT}/api/v1/health"
  local i=0
  while (( i < attempts )); do
    if curl -fsS --max-time 2 "${url}" >/dev/null 2>&1; then
      return 0
    fi
    sleep 0.5
    i=$((i + 1))
  done
  return 1
}

ensure_token() {
  if [[ ! -s "${YAZE_GATEWAY_TOKEN_FILE}" ]]; then
    echo "Error: token file missing or empty: ${YAZE_GATEWAY_TOKEN_FILE}" >&2
    return 1
  fi
}

cmd_status() {
  echo "Service: ${SERVICE}"
  if is_loaded; then
    launchctl print "${SERVICE}" 2>/dev/null | awk '
      /^[[:space:]]*(state|pid|last exit code|runs) =/ { gsub(/^[[:space:]]+/, ""); print "  launchd: " $0 }
    '
  else
    echo "  launchd: not loaded (${PLIST})"
  fi

  local health_url="http://127.0.0.1:${YAZE_GATEWAY_PORT}/api/v1/health"
  local health_json=""
  if health_json="$(curl -fsS --max-time 2 "${health_url}" 2>/dev/null)"; then
    echo "  gateway (${health_url}): UP ${health_json}"
  else
    echo "  gateway (${health_url}): DOWN"
  fi

  local board_url="${YAZE_GATEWAY_BOARD_PROXY%/}/api/agents"
  local board_code="000"
  board_code="$(curl -s -o /dev/null -w '%{http_code}' --max-time 2 "${board_url}" || true)"
  echo "  board proxy (${board_url}): HTTP ${board_code}"
}

cmd_start() {
  if [[ ! -f "${PLIST}" ]]; then
    echo "Error: LaunchAgent plist not found: ${PLIST}" >&2
    return 1
  fi
  if is_loaded; then
    launchctl kickstart -k "${SERVICE}"
  else
    launchctl bootstrap "${DOMAIN}" "${PLIST}"
  fi
  if ! wait_for_health 30; then
    echo "Error: gateway failed health check on port ${YAZE_GATEWAY_PORT}; inspect ${LOG_FILE}" >&2
    return 1
  fi
  cmd_status
}

cmd_stop() {
  if is_loaded; then
    launchctl bootout "${SERVICE}"
  fi
  rm -f "${HOME}/.yaze/gateway.pid"
  echo "Stopped ${SERVICE}"
}

cmd_restart() {
  if is_loaded; then
    launchctl kickstart -k "${SERVICE}"
  else
    if [[ ! -f "${PLIST}" ]]; then
      echo "Error: LaunchAgent plist not found: ${PLIST}" >&2
      return 1
    fi
    launchctl bootstrap "${DOMAIN}" "${PLIST}"
  fi
  if ! wait_for_health 30; then
    echo "Error: gateway failed health check after restart; inspect ${LOG_FILE}" >&2
    return 1
  fi
  cmd_status
}

cmd_logs() {
  if [[ "${1:-}" == "-f" || "${1:-}" == "--follow" ]]; then
    exec tail -f "${LOG_FILE}"
  fi
  tail -n 50 "${LOG_FILE}"
}

cmd_pair_copy() {
  ensure_token
  local lan_ip ts_ip
  lan_ip="$(detect_lan_ip)"
  ts_ip="$(detect_tailscale_ip)"
  YAZE_PAIR_LAN="${lan_ip}" \
  YAZE_PAIR_TS="${ts_ip}" \
  YAZE_PAIR_PORT="${YAZE_GATEWAY_PORT}" \
  YAZE_PAIR_TOKEN_FILE="${YAZE_GATEWAY_TOKEN_FILE}" \
  python3 - <<'PY' | pbcopy
import os
import urllib.parse

with open(os.environ["YAZE_PAIR_TOKEN_FILE"], "r", encoding="utf-8") as fh:
    token = fh.read().strip()

print(
    "yaze://pair?"
    + urllib.parse.urlencode(
        {
            "host": os.environ["YAZE_PAIR_LAN"],
            "ts": os.environ["YAZE_PAIR_TS"],
            "port": os.environ["YAZE_PAIR_PORT"],
            "label": "Oracle M5",
            "token": token,
        }
    )
)
PY
  echo "Copied yaze://pair link to clipboard (LAN ${lan_ip}:${YAZE_GATEWAY_PORT}, Tailscale ${ts_ip}:${YAZE_GATEWAY_PORT})."
}

cmd_launch_phone() {
  ensure_token
  local device_id="${1:-${DEFAULT_DEVICE_ID}}"
  local lan_ip ts_ip token
  lan_ip="$(detect_lan_ip)"
  ts_ip="$(detect_tailscale_ip)"
  token="$(tr -d '\r\n' < "${YAZE_GATEWAY_TOKEN_FILE}")"

  xcrun devicectl device process launch \
    --device "${device_id}" \
    --terminate-existing \
    org.halext.yaze-ios \
    -- \
    -YazeBootstrapHost "${lan_ip}" \
    -YazeBootstrapTailscale "${ts_ip}" \
    -YazeBootstrapPort "${YAZE_GATEWAY_PORT}" \
    -YazeBootstrapLabel "Oracle M5" \
    -YazeBootstrapToken "${token}"
}

cmd_upgrade() {
  local src="${1:-}"
  if [[ -z "${src}" ]]; then
    echo "Usage: $0 upgrade <path-to-z3ed>" >&2
    return 2
  fi
  if [[ ! -f "${src}" || ! -x "${src}" ]]; then
    echo "Error: executable z3ed binary not found at: ${src}" >&2
    return 1
  fi

  local resolved_src src_dir sha ts
  resolved_src="$(python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "$src")"
  src_dir="$(dirname "${resolved_src}")"

  mkdir -p "$GATEWAY_DIR"
  local stage item
  stage=$(mktemp -d "$GATEWAY_DIR/.upgrade.XXXXXX")
  cp "$resolved_src" "$stage/z3ed"
  chmod 755 "$stage/z3ed"
  if [[ -d "$src_dir/assets" ]]; then cp -R "$src_dir/assets" "$stage/assets"; fi
  sha=$(shasum -a 256 "$stage/z3ed" | awk '{print $1}')
  if [[ -f "$src_dir/BUILD_INFO.txt" ]]; then
    local expected
    expected=$(sed -n 's/^cli_sha256=//p' "$src_dir/BUILD_INFO.txt")
    [[ -z "$expected" || "$sha" == "$expected" ]] || { echo "Source CLI hash mismatch" >&2; return 1; }
    cp "$src_dir/BUILD_INFO.txt" "$stage/BUILD_INFO.txt"
  fi
  {
    echo "updated_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "source_bin=$resolved_src"
    if [[ "$src" == "$HOME/.local/yaze/daily/current/z3ed" ]]; then
      echo "gateway_follow=daily"
    else
      echo "gateway_follow=pinned"
    fi
    echo "z3ed_sha256=$sha"
  } >> "$stage/BUILD_INFO.txt"
  # Keep the previous complete deployment for recovery. All copies are ready
  # before changing the three live entries or signalling launchd.
  for item in assets BUILD_INFO.txt z3ed; do
    [[ -e "$stage/$item" ]] || continue
    if [[ -e "$GATEWAY_DIR/$item" ]]; then
      if [[ -e "$GATEWAY_DIR/$item.prev" ]]; then
        mv "$GATEWAY_DIR/$item.prev" "$stage/$item.older"
      fi
      mv "$GATEWAY_DIR/$item" "$GATEWAY_DIR/$item.prev"
    fi
    mv "$stage/$item" "$GATEWAY_DIR/$item"
  done
  if [[ "${2:-restart}" == restart ]] && ! cmd_restart; then
    for item in assets BUILD_INFO.txt z3ed; do
      if [[ -e "$GATEWAY_DIR/$item.prev" ]]; then
        mv "$GATEWAY_DIR/$item" "$stage/$item.failed"
        mv "$GATEWAY_DIR/$item.prev" "$GATEWAY_DIR/$item"
      fi
    done
    cmd_restart || true
    echo "Gateway restart failed. Restored previous release; diagnostic files: $stage" >&2
    return 1
  fi
  rm -rf "$stage"

}

daily_is_serving() {
  local release="$1"
  curl -fsS --max-time 2 "http://127.0.0.1:${YAZE_GATEWAY_PORT}/api/v1/health" |
    python3 -c 'import json,sys
h=json.load(sys.stdin)
info=dict(line.rstrip().split("=",1) for line in open(sys.argv[1]) if "=" in line)
sys.exit(0 if h.get("git_sha") and info["commit"].startswith(h["git_sha"]) and
    h.get("build_channel")=="daily" and h.get("status")=="ok" and not h.get("stale") else 1)' "$release/BUILD_INFO.txt"
}

cmd_sync_daily() {
  local release="$HOME/.local/yaze/daily/current" info="$GATEWAY_DIR/BUILD_INFO.txt"
  # An independently installed or unconfigured gateway has its own lifecycle.
  [[ -f "$info" && "$YAZE_GATEWAY_BIN" == "$GATEWAY_DIR/z3ed" ]] || return 0
  if ! grep -qx 'gateway_follow=daily' "$info"; then
    # Adopt older installs only when their source explicitly followed current.
    grep -q '^gateway_follow=' "$info" && return 0
    grep -Fxq "source_bin=$release/z3ed" "$info" || return 0
  fi
  [[ -d "$release/assets" ]] || { echo "Daily release assets are missing" >&2; return 1; }
  local mode=stage
  if is_loaded; then mode=restart; fi
  local expected
  expected=$(sed -n 's/^cli_sha256=//p' "$release/BUILD_INFO.txt")
  if [[ -f "$GATEWAY_DIR/z3ed" && -n "$expected" &&
        "$(shasum -a 256 "$GATEWAY_DIR/z3ed" | awk '{print $1}')" == "$expected" ]] &&
     [[ -d "$GATEWAY_DIR/assets" ]] && diff -qr "$release/assets" "$GATEWAY_DIR/assets" >/dev/null &&
     { [[ "$mode" == stage ]] || daily_is_serving "$release"; }; then
    return 0
  fi
  cmd_upgrade "$release/z3ed" "$mode"
  [[ "$mode" == restart ]] || return 0
  daily_is_serving "$release" || { echo "Gateway has not loaded the promoted Daily release and ROM" >&2; return 1; }
}

usage() {
  cat <<EOF
Usage: $(basename "$0") <command> [args]

Commands:
  sync-daily              Refresh a configured Daily gateway after promotion
  status                  Show launchd state, gateway /api/v1/health, and board proxy status
  start                   Load/start LaunchAgent (${LABEL})
  stop                    Unload LaunchAgent (${LABEL})
  restart                 Restart LaunchAgent and verify health
  logs [-f|--follow]      Show or tail ${LOG_FILE}
  pair-copy               Copy yaze://pair link (LAN + Tailscale + Bearer) to clipboard
  launch-phone [id]       Launch org.halext.yaze-ios on paired iPhone with bootstrap args
  upgrade <z3ed-path>     Swap ~/.yaze/gateway/z3ed (+ assets), save .prev backup, and restart
EOF
}

case "${1:-}" in
  sync-daily) cmd_sync_daily ;;
  status) cmd_status ;;
  start) cmd_start ;;
  stop) cmd_stop ;;
  restart) cmd_restart ;;
  logs) shift; cmd_logs "$@" ;;
  pair-copy) cmd_pair_copy ;;
  launch-phone) shift; cmd_launch_phone "${1:-}" ;;
  upgrade) shift; cmd_upgrade "${1:-}" ;;
  -h|--help|"") usage ;;
  *) echo "Unknown command: $1" >&2; usage >&2; exit 2 ;;
esac
