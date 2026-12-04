#!/usr/bin/env bash
# protocol-audit.sh
#
# Validates active agent documentation hygiene and coordination script wiring.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"

error_count=0

log_ok() { echo "OK: $*"; }
log_err() {
  echo "ERROR: $*" >&2
  error_count=$((error_count + 1))
}

require_file() {
  if [[ -f "$1" ]]; then
    log_ok "file exists: $1"
  else
    log_err "missing file: $1"
  fi
}

require_exec() {
  if [[ -x "$1" ]]; then
    log_ok "executable exists: $1"
  else
    log_err "missing executable: $1"
  fi
}

main() {
  cd "$ROOT_DIR"

  require_file "AGENTS.md"
  require_file "docs/internal/agents/operating-rules.md"

  require_exec "scripts/agents/coord"
  require_exec "scripts/agents/coord-heartbeat.sh"
  require_exec "scripts/agents/universe-coord.sh"
  require_exec "scripts/agents/import-coordination-board.sh"
  require_exec "scripts/agents/migrate-coordination-board.sh"
  require_exec "scripts/agents/test-universe-coord.sh"

  if python3 scripts/audit_agent_docs.py --verbose; then
    log_ok "agent doc hygiene audit passed"
  else
    log_err "agent doc hygiene audit failed"
  fi

  if (( error_count > 0 )); then
    echo "FAIL: protocol audit found $error_count issue(s)" >&2
    exit 1
  fi

  echo "PASS: protocol audit"
}

main "$@"
