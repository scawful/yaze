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
YAZE_GATEWAY_PROJECT="/Users/scawful/Zelda/Projects/Oracle-of-Secrets/Oracle-of-Secrets.yazeproj/project.yaze"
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

detect_tailscale_cli() {
  if command -v tailscale >/dev/null 2>&1; then
    command -v tailscale
    return 0
  elif [[ -x /Applications/Tailscale.app/Contents/MacOS/Tailscale ]]; then
    printf '/Applications/Tailscale.app/Contents/MacOS/Tailscale\n'
    return 0
  fi
  return 1
}

detect_tailscale_host() {
  local ts_bin=""
  local dns_name=""
  local ip=""
  if ts_bin="$(detect_tailscale_cli)"; then
    dns_name="$("${ts_bin}" status --json 2>/dev/null | python3 -c 'import json,sys; d=json.load(sys.stdin); print((d.get("Self",{}).get("DNSName") or "").strip().rstrip("."))' 2>/dev/null || true)"
    if [[ -n "${dns_name}" ]]; then
      printf '%s\n' "${dns_name}"
      return 0
    fi
    ip="$("${ts_bin}" ip -4 2>/dev/null | head -n 1 || true)"
    if [[ -n "${ip}" ]]; then
      printf '%s\n' "${ip}"
      return 0
    fi
  fi
  printf '100.115.9.3\n'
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

build_pair_url() {
  local lan_ip="$1"
  local ts_host="$2"
  YAZE_PAIR_LAN="${lan_ip}" \
  YAZE_PAIR_TS="${ts_host}" \
  YAZE_PAIR_PORT="${YAZE_GATEWAY_PORT}" \
  YAZE_PAIR_TOKEN_FILE="${YAZE_GATEWAY_TOKEN_FILE}" \
  python3 - <<'PY'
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
}

cmd_pair_copy() {
  ensure_token
  local lan_ip ts_host
  lan_ip="$(detect_lan_ip)"
  ts_host="$(detect_tailscale_host)"
  build_pair_url "${lan_ip}" "${ts_host}" | pbcopy
  echo "Copied yaze://pair link to clipboard (LAN ${lan_ip}:${YAZE_GATEWAY_PORT}, Tailscale ${ts_host}:${YAZE_GATEWAY_PORT})."
}

cmd_pair_qr() {
  ensure_token
  local open_after=false
  if [[ "${1:-}" == "--open" ]]; then
    open_after=true
  fi
  local lan_ip ts_host qr_out tmp_payload
  lan_ip="$(detect_lan_ip)"
  ts_host="$(detect_tailscale_host)"
  qr_out="${GATEWAY_DIR}/pair-qr.png"

  build_pair_url "${lan_ip}" "${ts_host}" | pbcopy
  echo "Copied yaze://pair link to clipboard (LAN ${lan_ip}:${YAZE_GATEWAY_PORT}, Tailscale ${ts_host}:${YAZE_GATEWAY_PORT})."

  tmp_payload="$(mktemp "${TMPDIR:-/tmp}/yaze-pair.XXXXXX")"
  chmod 600 "${tmp_payload}"
  trap 'rm -f "${tmp_payload}"' RETURN
  build_pair_url "${lan_ip}" "${ts_host}" > "${tmp_payload}"

  (
    umask 077
    YAZE_QR_IN="${tmp_payload}" YAZE_QR_OUT="${qr_out}" swift - <<'SWIFT'
import Foundation
import CoreImage
import CoreImage.CIFilterBuiltins
import CoreGraphics
import ImageIO
import UniformTypeIdentifiers

guard let inPath = ProcessInfo.processInfo.environment["YAZE_QR_IN"],
      let payload = try? String(contentsOfFile: inPath, encoding: .utf8)
        .trimmingCharacters(in: .whitespacesAndNewlines),
      !payload.isEmpty else {
  fputs("Error: pairing payload unavailable\n", stderr)
  exit(1)
}

let filter = CIFilter.qrCodeGenerator()
filter.message = Data(payload.utf8)
filter.correctionLevel = "M"
guard let outputImage = filter.outputImage else {
  fputs("Error: failed to generate QR code\n", stderr)
  exit(1)
}

let ciCtx = CIContext()
let extent = outputImage.extent.integral
let modW = Int(extent.width)
let modH = Int(extent.height)
guard modW > 0, modH > 0, let cgMod = ciCtx.createCGImage(outputImage, from: extent) else {
  fputs("Error: failed to rasterize QR modules\n", stderr)
  exit(1)
}

var raw = [UInt8](repeating: 255, count: modW * modH)
let graySpace = CGColorSpaceCreateDeviceGray()
if let modCtx = CGContext(
  data: &raw,
  width: modW,
  height: modH,
  bitsPerComponent: 8,
  bytesPerRow: modW,
  space: graySpace,
  bitmapInfo: CGImageAlphaInfo.none.rawValue
) {
  modCtx.interpolationQuality = .none
  modCtx.draw(cgMod, in: CGRect(x: 0, y: 0, width: modW, height: modH))
}

let pad = 2
let totalW = modW + pad * 2
let totalH = modH + pad * 2
func isDark(_ x: Int, _ y: Int) -> Bool {
  let mx = x - pad
  let my = y - pad
  guard mx >= 0, mx < modW, my >= 0, my < modH else { return false }
  return raw[my * modW + mx] < 128
}

var y = 0
while y < totalH {
  var line = ""
  for x in 0..<totalW {
    let top = isDark(x, y)
    let bot = (y + 1 < totalH) ? isDark(x, y + 1) : false
    switch (top, bot) {
    case (true, true): line.append(" ")
    case (true, false): line.append("▄")
    case (false, true): line.append("▀")
    case (false, false): line.append("█")
    }
  }
  print(line)
  y += 2
}

let scale = 12
let pngPad = 4
let pxW = (modW + pngPad * 2) * scale
let pxH = (modH + pngPad * 2) * scale
if let pngCtx = CGContext(
  data: nil,
  width: pxW,
  height: pxH,
  bitsPerComponent: 8,
  bytesPerRow: pxW,
  space: graySpace,
  bitmapInfo: CGImageAlphaInfo.none.rawValue
) {
  pngCtx.setFillColor(gray: 1.0, alpha: 1.0)
  pngCtx.fill(CGRect(x: 0, y: 0, width: pxW, height: pxH))
  pngCtx.interpolationQuality = .none
  pngCtx.draw(
    cgMod,
    in: CGRect(x: pngPad * scale, y: pngPad * scale, width: modW * scale, height: modH * scale)
  )
  if let finalCG = pngCtx.makeImage(),
     let outPath = ProcessInfo.processInfo.environment["YAZE_QR_OUT"] {
    let outURL = URL(fileURLWithPath: outPath) as CFURL
    if let dest = CGImageDestinationCreateWithURL(outURL, UTType.png.identifier as CFString, 1, nil) {
      CGImageDestinationAddImage(dest, finalCG, nil)
      CGImageDestinationFinalize(dest)
    }
  }
}
SWIFT
  )
  chmod 600 "${qr_out}"
  echo "Saved QR PNG (chmod 600): ${qr_out}"
  if [[ "${open_after}" == "true" ]]; then
    open "${qr_out}"
  fi
}

cmd_launch_phone() {
  ensure_token
  local device_id="${1:-${DEFAULT_DEVICE_ID}}"
  local lan_ip ts_host token
  lan_ip="$(detect_lan_ip)"
  ts_host="$(detect_tailscale_host)"
  token="$(tr -d '\r\n' < "${YAZE_GATEWAY_TOKEN_FILE}")"

  xcrun devicectl device process launch \
    --device "${device_id}" \
    --terminate-existing \
    org.halext.yaze-ios \
    -- \
    -YazeBootstrapHost "${lan_ip}" \
    -YazeBootstrapTailscale "${ts_host}" \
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
  cat > "${GATEWAY_DIR}/BUILD_INFO.txt" <<EOF
updated_at=${ts}
source_bin=${resolved_src}
z3ed_sha256=${sha}
EOF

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
  pair-qr [--open]        Generate pairing QR PNG (~/.yaze/gateway/pair-qr.png), terminal QR, and copy link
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
  pair-qr) shift; cmd_pair_qr "$@" ;;
  launch-phone) shift; cmd_launch_phone "${1:-}" ;;
  upgrade) shift; cmd_upgrade "${1:-}" ;;
  -h|--help|"") usage ;;
  *) echo "Unknown command: $1" >&2; usage >&2; exit 2 ;;
esac
