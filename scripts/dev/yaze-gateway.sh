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
    ((i++))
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
  resolved_src="$(cd "$(dirname "${src}")" && pwd)/$(basename "${src}")"
  src_dir="$(dirname "${resolved_src}")"

  mkdir -p "${GATEWAY_DIR}"
  if [[ -f "${GATEWAY_DIR}/z3ed" ]]; then
    cp -f "${GATEWAY_DIR}/z3ed" "${GATEWAY_DIR}/z3ed.prev"
    chmod 755 "${GATEWAY_DIR}/z3ed.prev"
  fi

  cp -f "${resolved_src}" "${GATEWAY_DIR}/z3ed.tmp"
  chmod 755 "${GATEWAY_DIR}/z3ed.tmp"
  mv -f "${GATEWAY_DIR}/z3ed.tmp" "${GATEWAY_DIR}/z3ed"

  if [[ -d "${src_dir}/assets" ]]; then
    rm -rf "${GATEWAY_DIR}/assets.tmp"
    cp -R "${src_dir}/assets" "${GATEWAY_DIR}/assets.tmp"
    rm -rf "${GATEWAY_DIR}/assets"
    mv "${GATEWAY_DIR}/assets.tmp" "${GATEWAY_DIR}/assets"
  fi

  sha="$(shasum -a 256 "${GATEWAY_DIR}/z3ed" | awk '{print $1}')"
  ts="$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
  # z3ed reads channel= from the BUILD_INFO.txt beside it at runtime, so
  # carry the source release's channel (e.g. daily) into the gateway copy.
  local channel_line=""
  if [[ -f "${src_dir}/BUILD_INFO.txt" ]]; then
    channel_line="$(grep -m1 '^channel=' "${src_dir}/BUILD_INFO.txt" || true)"
  fi
  {
    echo "updated_at=${ts}"
    echo "source_bin=${resolved_src}"
    echo "z3ed_sha256=${sha}"
    if [[ -n "${channel_line}" ]]; then
      echo "${channel_line}"
    fi
  } > "${GATEWAY_DIR}/BUILD_INFO.txt"

  cmd_restart
}

usage() {
  cat <<EOF
Usage: $(basename "$0") <command> [args]

Commands:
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
