#!/usr/bin/env bash
# Opt-in installer and runner for the macOS yaze dev autobuild LaunchAgent.
# Watches ~/src/hobby/yaze/.git/refs/heads/master and rebuilds the dev channel.
# Does NOT call launchctl load/bootstrap automatically; prints the opt-in command.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEFAULT_REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
REPO_ROOT="${YAZE_NIGHTLY_SOURCE_REPO:-${DEFAULT_REPO_ROOT}}"
CHANNEL="${YAZE_CHANNEL:-dev}"
LABEL="com.scawful.yaze.dev-autobuild"
SRC_PLIST="${SCRIPT_DIR}/${LABEL}.plist"
LAUNCH_AGENTS_DIR="${HOME}/Library/LaunchAgents"
DEST_PLIST="${LAUNCH_AGENTS_DIR}/${LABEL}.plist"
LOG_FILE="${HOME}/Library/Logs/yaze-dev-autobuild.log"
INSTALLER="${REPO_ROOT}/scripts/install-nightly-local.sh"

usage() {
  cat <<EOF
Usage: $(basename "$0") [install|uninstall|status|--run|--help]

Commands:
  install     Install ${LABEL}.plist into ${LAUNCH_AGENTS_DIR} (opt-in; never loads automatically)
  uninstall   Remove ${DEST_PLIST}
  status      Show plist install state, launchd load state, and latest dev build receipt
  --run       Execute one guarded dev channel build if master changed
EOF
}

render_plist() {
  local target_path="$1"
  python3 - "${SRC_PLIST}" "${target_path}" "${REPO_ROOT}" "${HOME}" "${CHANNEL}" "${LOG_FILE}" <<'PY'
import pathlib
import plistlib
import sys

src, dst, repo_root, home, channel, log_file = sys.argv[1:7]
with open(src, "rb") as handle:
    data = plistlib.load(handle)

data["ProgramArguments"] = [
    "/bin/bash",
    f"{repo_root}/scripts/dev/install-dev-autobuild-agent.sh",
    "--run",
]
data["WatchPaths"] = [f"{repo_root}/.git/refs/heads/master"]
env = data.setdefault("EnvironmentVariables", {})
env["HOME"] = home
env["PATH"] = f"/opt/homebrew/bin:/usr/local/bin:{home}/.local/bin:/usr/bin:/bin"
env["YAZE_CHANNEL"] = channel
env["YAZE_NIGHTLY_SOURCE_REPO"] = repo_root
data["StandardOutPath"] = log_file
data["StandardErrorPath"] = log_file

dst_path = pathlib.Path(dst)
dst_path.parent.mkdir(parents=True, exist_ok=True)
with open(dst_path, "wb") as handle:
    plistlib.dump(data, handle)
PY
}

cmd_install() {
  if [[ ! -f "${SRC_PLIST}" ]]; then
    echo "[dev-autobuild] Missing template plist: ${SRC_PLIST}" >&2
    exit 1
  fi
  if command -v plutil >/dev/null 2>&1; then
    plutil -lint "${SRC_PLIST}" >/dev/null
  fi
  mkdir -p "${LAUNCH_AGENTS_DIR}" "$(dirname "${LOG_FILE}")"
  render_plist "${DEST_PLIST}"
  if command -v plutil >/dev/null 2>&1; then
    plutil -lint "${DEST_PLIST}" >/dev/null
  fi
  echo "[dev-autobuild] Installed plist: ${DEST_PLIST}"
  echo "[dev-autobuild] Watching: ${REPO_ROOT}/.git/refs/heads/master"
  echo "[dev-autobuild] Not loaded automatically. To enable opt-in background builds:"
  echo "  launchctl bootstrap gui/$(id -u) \"${DEST_PLIST}\""
  echo "[dev-autobuild] (Legacy syntax: launchctl load -w \"${DEST_PLIST}\")"
}

cmd_uninstall() {
  if [[ -f "${DEST_PLIST}" ]]; then
    rm -f "${DEST_PLIST}"
    echo "[dev-autobuild] Removed ${DEST_PLIST}"
  else
    echo "[dev-autobuild] Plist not installed: ${DEST_PLIST}"
  fi
  echo "[dev-autobuild] If currently loaded in launchd, unload with:"
  echo "  launchctl bootout gui/$(id -u)/${LABEL}"
}

cmd_status() {
  echo "Label:   ${LABEL}"
  echo "Plist:   ${DEST_PLIST} ($([[ -f "${DEST_PLIST}" ]] && echo installed || echo not installed))"
  echo "Watch:   ${REPO_ROOT}/.git/refs/heads/master"
  echo "Log:     ${LOG_FILE}"
  if command -v launchctl >/dev/null 2>&1; then
    if launchctl print "gui/$(id -u)/${LABEL}" >/dev/null 2>&1; then
      echo "launchd: loaded"
    else
      echo "launchd: not loaded"
    fi
  fi
  local info="${HOME}/.local/yaze/${CHANNEL}/current/BUILD_INFO.txt"
  if [[ -f "${info}" ]]; then
    echo "Current ${CHANNEL} commit: $(sed -n 's/^commit=//p' "${info}" | head -n 1)"
    echo "Current ${CHANNEL} build:  $(sed -n 's/^build_number=//p' "${info}" | head -n 1)"
  else
    echo "Current ${CHANNEL}: <none>"
  fi
}

cmd_run() {
  if [[ ! -x "${INSTALLER}" ]]; then
    echo "[dev-autobuild] Missing installer: ${INSTALLER}" >&2
    exit 1
  fi
  if ! git -C "${REPO_ROOT}" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    echo "[dev-autobuild] Not a git repository: ${REPO_ROOT}" >&2
    exit 1
  fi

  local master_sha=""
  local head_sha=""
  master_sha="$(git -C "${REPO_ROOT}" rev-parse refs/heads/master 2>/dev/null || true)"
  head_sha="$(git -C "${REPO_ROOT}" rev-parse HEAD 2>/dev/null || true)"
  if [[ -z "${master_sha}" ]]; then
    echo "[dev-autobuild] refs/heads/master not found in ${REPO_ROOT}; skipping."
    return 0
  fi
  if [[ "${head_sha}" != "${master_sha}" ]]; then
    echo "[dev-autobuild] HEAD (${head_sha}) != master (${master_sha}); skipping build."
    return 0
  fi

  local info="${HOME}/.local/yaze/${CHANNEL}/current/BUILD_INFO.txt"
  local dirty_now="false"
  if [[ -n "$(git -C "${REPO_ROOT}" status --porcelain 2>/dev/null || true)" ]]; then
    dirty_now="true"
  fi
  if [[ -f "${info}" ]]; then
    local built_sha=""
    local built_dirty=""
    built_sha="$(sed -n 's/^commit=//p' "${info}" | head -n 1)"
    built_dirty="$(sed -n 's/^dirty=//p' "${info}" | head -n 1)"
    if [[ "${built_sha}" == "${master_sha}" && "${built_dirty}" == "false" && "${dirty_now}" == "false" ]]; then
      echo "[dev-autobuild] ${CHANNEL} already up to date at ${master_sha}; skipping."
      return 0
    fi
  fi

  echo "[dev-autobuild] Building ${CHANNEL} at ${master_sha} (dirty=${dirty_now})..."
  local quiet_bin=""
  if command -v quiet-build >/dev/null 2>&1; then
    quiet_bin="$(command -v quiet-build)"
  elif [[ -x "${HOME}/.local/bin/quiet-build" ]]; then
    quiet_bin="${HOME}/.local/bin/quiet-build"
  fi
  if [[ -n "${quiet_bin}" ]]; then
    YAZE_CHANNEL="${CHANNEL}" YAZE_NIGHTLY_SOURCE_REPO="${REPO_ROOT}" \
      "${quiet_bin}" -- "${INSTALLER}"
  else
    YAZE_CHANNEL="${CHANNEL}" YAZE_NIGHTLY_SOURCE_REPO="${REPO_ROOT}" \
      "${INSTALLER}"
  fi
}

case "${1:-install}" in
  install) cmd_install ;;
  uninstall) cmd_uninstall ;;
  status) cmd_status ;;
  --run) cmd_run ;;
  -h|--help) usage ;;
  *)
    echo "[dev-autobuild] Unknown command: $1" >&2
    usage >&2
    exit 2
    ;;
esac
