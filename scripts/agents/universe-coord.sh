#!/usr/bin/env bash
# universe-coord.sh
#
# Local-first, cross-project agent coordination.
# Source of truth:
#   - $UNIVERSE_DIR/events.jsonl   (append-only event log)
#   - $UNIVERSE_DIR/state.json     (materialized view)
#
# No external service required.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
UNIVERSE_DIR="${UNIVERSE_DIR:-$HOME/.context/agent-universe}"
EVENTS_FILE="$UNIVERSE_DIR/events.jsonl"
STATE_FILE="$UNIVERSE_DIR/state.json"
LOCK_DIR="$UNIVERSE_DIR/.lock"

usage() {
  cat <<'EOF'
Usage: universe-coord.sh <command> [options]

Commands:
  init
  rebuild-state
  task-add --title <text> [--agent <id>] [--project-key <key>] [--priority <A|B|C>] [--note <text>] [--tags <a,b,c>]
  task-list [--project-key <key>] [--checkout <path>] [--status <open|active|complete|all>] [--role <name>] [--id <id>] [--format <text|brief|json>]
  task-claim --id <task_id> --agent <id> [--note <text>]
  task-heartbeat --id <task_id> --agent <id> [--note <text>]
  task-handoff --id <task_id> --agent <id> --to <id> [--note <text>]
  task-complete --id <task_id> --agent <id> [--note <text>]
  task-generate-board [--project-key <key>] [--out <path>]

Optional fields on task writes:
  --role <name>         Responsibility that survives a change of agent
  --next-action <text>  Next concrete action (cleared on completion)
  --evidence <text>     Result and reference to its inputs or artifact

Environment:
  UNIVERSE_DIR   root directory for events/state (default: ~/.context/agent-universe)
  PROJECT_ROOT   checkout path (wrapper defaults to project yaze)
  Use --if-version <event_id> on claim, heartbeat, handoff or complete for conditional updates.
EOF
}

now_iso_utc() {
  date -u +"%Y-%m-%dT%H:%M:%SZ"
}

default_project_key() {
  local root="${PROJECT_ROOT:-$(pwd)}"
  root="$(cd "$root" && pwd)"
  printf "%s" "$root" | sed 's#^/##; s#/#:#g'
}

new_id() {
  local prefix="$1"
  printf "%s_%s_%s" "$prefix" "$(date -u +%Y%m%dT%H%M%SZ)" "$RANDOM"
}

acquire_lock() {
  local attempts=0
  while ! mkdir "$LOCK_DIR" 2>/dev/null; do
    attempts=$((attempts + 1))
    if (( attempts > 400 )); then
      echo "error: timeout acquiring lock: $LOCK_DIR" >&2
      return 1
    fi
    sleep 0.05
  done
}

release_lock() {
  rmdir "$LOCK_DIR" 2>/dev/null || true
}

write_locked() (
  mkdir -p "$UNIVERSE_DIR"
  acquire_lock || exit 1
  trap release_lock EXIT
  touch "$EVENTS_FILE"
  python3 "$SCRIPT_DIR/universe_store.py" "$UNIVERSE_DIR" "${1:-}"
)

append_event_line() {
  write_locked "$1"
}

emit_event_json() {
  # Reads required fields from env; prints single-line JSON.
  python3 - <<'PY'
import json
import os

def split_tags(raw):
    if not raw:
        return []
    return [t.strip() for t in raw.split(",") if t.strip()]

evt = {
    "event_id": os.environ["EV_EVENT_ID"],
    "type": os.environ["EV_TYPE"],
    "ts": os.environ["EV_TS"],
    "task_id": os.environ["EV_TASK_ID"],
    "project_key": os.environ["EV_PROJECT_KEY"],
    "agent": os.environ.get("EV_AGENT", ""),
    "to": os.environ.get("EV_TO", ""),
    "title": os.environ.get("EV_TITLE", ""),
    "priority": os.environ.get("EV_PRIORITY", "B"),
    "tags": split_tags(os.environ.get("EV_TAGS", "")),
    "note": os.environ.get("EV_NOTE", ""),
    "source": os.environ.get("EV_SOURCE", "universe-coord.sh"),
}
for field in ("role", "next_action", "evidence"):
    value = os.environ.get("EV_" + field.upper(), "").strip()
    if value:
        evt[field] = value
if os.environ.get("EV_EXPECTED"):
    evt["if_version"] = os.environ["EV_EXPECTED"]
print(json.dumps(evt, separators=(",", ":"), ensure_ascii=False))
PY
}

task_add() {
  local title="" agent="" project_key="" priority="B" note="" tags=""
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --title) title="${2:-}"; shift 2 ;;
      --agent) agent="${2:-}"; shift 2 ;;
      --project-key) project_key="${2:-}"; shift 2 ;;
      --priority) priority="${2:-}"; shift 2 ;;
      --role) EV_ROLE="${2:-}"; shift 2 ;;
      --next-action) EV_NEXT_ACTION="${2:-}"; shift 2 ;;
      --evidence) EV_EVIDENCE="${2:-}"; shift 2 ;;
      --note) note="${2:-}"; shift 2 ;;
      --tags) tags="${2:-}"; shift 2 ;;
      *) echo "error: unknown arg: $1" >&2; return 2 ;;
    esac
  done
  [[ -n "$title" ]] || { echo "error: --title is required" >&2; return 2; }
  [[ -n "$project_key" ]] || project_key="$(default_project_key)"
  [[ -n "$agent" ]] || agent="unassigned"

  local task_id
  task_id="$(new_id task)"
  local event_id
  event_id="$(new_id evt)"
  local event_json

  event_json="$(
    EV_EVENT_ID="$event_id" \
    EV_TYPE="task_added" \
    EV_TS="$(now_iso_utc)" \
    EV_TASK_ID="$task_id" \
    EV_PROJECT_KEY="$project_key" \
    EV_AGENT="$agent" \
    EV_TITLE="$title" \
    EV_PRIORITY="$priority" \
    EV_TAGS="$tags" \
    EV_NOTE="$note" \
    emit_event_json
  )"
  append_event_line "$event_json"

  echo "$task_id"
}

task_claim() {
  local expected="" id="" agent="" project_key="" note=""
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --if-version) expected="${2:-}"; shift 2 ;;
      --id) id="${2:-}"; shift 2 ;;
      --agent) agent="${2:-}"; shift 2 ;;
      --project-key) project_key="${2:-}"; shift 2 ;;
      --role) EV_ROLE="${2:-}"; shift 2 ;;
      --next-action) EV_NEXT_ACTION="${2:-}"; shift 2 ;;
      --evidence) EV_EVIDENCE="${2:-}"; shift 2 ;;
      --note) note="${2:-}"; shift 2 ;;
      *) echo "error: unknown arg: $1" >&2; return 2 ;;
    esac
  done
  [[ -n "$id" && -n "$agent" ]] || { echo "error: --id and --agent are required" >&2; return 2; }
  [[ -n "$project_key" ]] || project_key="$(default_project_key)"
  local event_json

  event_json="$(
    EV_EVENT_ID="$(new_id evt)" \
    EV_TYPE="task_claimed" \
    EV_TS="$(now_iso_utc)" \
    EV_EXPECTED="$expected" \
    EV_TASK_ID="$id" \
    EV_PROJECT_KEY="$project_key" \
    EV_AGENT="$agent" \
    EV_NOTE="$note" \
    emit_event_json
  )"
  append_event_line "$event_json"
}

task_heartbeat() {
  local expected="" id="" agent="" project_key="" note=""
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --if-version) expected="${2:-}"; shift 2 ;;
      --id) id="${2:-}"; shift 2 ;;
      --agent) agent="${2:-}"; shift 2 ;;
      --project-key) project_key="${2:-}"; shift 2 ;;
      --role) EV_ROLE="${2:-}"; shift 2 ;;
      --next-action) EV_NEXT_ACTION="${2:-}"; shift 2 ;;
      --evidence) EV_EVIDENCE="${2:-}"; shift 2 ;;
      --note) note="${2:-}"; shift 2 ;;
      *) echo "error: unknown arg: $1" >&2; return 2 ;;
    esac
  done
  [[ -n "$id" && -n "$agent" ]] || { echo "error: --id and --agent are required" >&2; return 2; }
  [[ -n "$project_key" ]] || project_key="$(default_project_key)"
  local event_json

  event_json="$(
    EV_EVENT_ID="$(new_id evt)" \
    EV_TYPE="task_heartbeat" \
    EV_TS="$(now_iso_utc)" \
    EV_EXPECTED="$expected" \
    EV_TASK_ID="$id" \
    EV_PROJECT_KEY="$project_key" \
    EV_AGENT="$agent" \
    EV_NOTE="$note" \
    emit_event_json
  )"
  append_event_line "$event_json"
}

task_handoff() {
  local expected="" id="" agent="" to="" project_key="" note=""
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --if-version) expected="${2:-}"; shift 2 ;;
      --id) id="${2:-}"; shift 2 ;;
      --agent) agent="${2:-}"; shift 2 ;;
      --to) to="${2:-}"; shift 2 ;;
      --project-key) project_key="${2:-}"; shift 2 ;;
      --role) EV_ROLE="${2:-}"; shift 2 ;;
      --next-action) EV_NEXT_ACTION="${2:-}"; shift 2 ;;
      --evidence) EV_EVIDENCE="${2:-}"; shift 2 ;;
      --note) note="${2:-}"; shift 2 ;;
      *) echo "error: unknown arg: $1" >&2; return 2 ;;
    esac
  done
  [[ -n "$id" && -n "$agent" && -n "$to" ]] || {
    echo "error: --id, --agent, and --to are required" >&2
    return 2
  }
  [[ -n "$project_key" ]] || project_key="$(default_project_key)"
  local event_json

  event_json="$(
    EV_EVENT_ID="$(new_id evt)" \
    EV_TYPE="task_handoff" \
    EV_TS="$(now_iso_utc)" \
    EV_EXPECTED="$expected" \
    EV_TASK_ID="$id" \
    EV_PROJECT_KEY="$project_key" \
    EV_AGENT="$agent" \
    EV_TO="$to" \
    EV_NOTE="$note" \
    emit_event_json
  )"
  append_event_line "$event_json"
}

task_complete() {
  local expected="" id="" agent="" project_key="" note=""
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --if-version) expected="${2:-}"; shift 2 ;;
      --id) id="${2:-}"; shift 2 ;;
      --agent) agent="${2:-}"; shift 2 ;;
      --project-key) project_key="${2:-}"; shift 2 ;;
      --role) EV_ROLE="${2:-}"; shift 2 ;;
      --next-action) EV_NEXT_ACTION="${2:-}"; shift 2 ;;
      --evidence) EV_EVIDENCE="${2:-}"; shift 2 ;;
      --note) note="${2:-}"; shift 2 ;;
      *) echo "error: unknown arg: $1" >&2; return 2 ;;
    esac
  done
  [[ -n "$id" && -n "$agent" ]] || { echo "error: --id and --agent are required" >&2; return 2; }
  [[ -n "$project_key" ]] || project_key="$(default_project_key)"
  local event_json

  event_json="$(
    EV_EVENT_ID="$(new_id evt)" \
    EV_TYPE="task_completed" \
    EV_TS="$(now_iso_utc)" \
    EV_EXPECTED="$expected" \
    EV_TASK_ID="$id" \
    EV_PROJECT_KEY="$project_key" \
    EV_AGENT="$agent" \
    EV_NOTE="$note" \
    emit_event_json
  )"
  append_event_line "$event_json"
}

task_list() {
  local checkout="" role="" id="" project_key="" status="all" format="text"
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --project-key) project_key="${2:-}"; shift 2 ;;
      --role) role="${2:-}"; shift 2 ;;
      --id) id="${2:-}"; shift 2 ;;
      --checkout) checkout="${2:-}"; shift 2 ;;
      --status) status="${2:-}"; shift 2 ;;
      --format) format="${2:-}"; shift 2 ;;
      *) echo "error: unknown arg: $1" >&2; return 2 ;;
    esac
  done

  python3 -B - "$EVENTS_FILE" "$project_key" "$status" "$format" "$SCRIPT_DIR" "$checkout" "$role" "$id" <<'PY'
import json
import sys

from pathlib import Path
sys.path.insert(0, sys.argv[5])
from universe_store import select

path, project_key, status_filter, fmt, _, checkout, role, task_id = sys.argv[1:]
if checkout:
    checkout = str(Path(checkout).resolve()).lstrip("/").replace("/", ":")
tasks = [t for t in select(path, project_key, checkout)
         if (not role or t.get("role") == role)
         and (not task_id or t["task_id"] == task_id)]
if status_filter != "all":
    tasks = [t for t in tasks if t.get("status") == status_filter]

tasks.sort(key=lambda t: (t.get("updated_at", ""), t.get("task_id", "")), reverse=True)

if fmt == "json":
    print(json.dumps(tasks, indent=2))
    raise SystemExit(0)

if not tasks:
    print("(no tasks)")
    raise SystemExit(0)

if fmt == "brief":
    for task in tasks:
        print(f"{task['task_id']} [{task['status']}] {task['title']}")
        print(f"  Owner: {task['assignee']}  Role: {task.get('role', '-')}")
        for key, label in (("handoff_note", "Handoff"), ("evidence", "Evidence"),
                           ("next_action", "Next"), ("version", "Version")):
            if task.get(key):
                print(f"  {label}: {task[key]}")
    raise SystemExit(0)

print("task_id\tstatus\tassignee\tpriority\ttitle")
for t in tasks:
    print(
        f"{t.get('task_id','')}\t"
        f"{t.get('status','')}\t"
        f"{t.get('assignee','')}\t"
        f"{t.get('priority','')}\t"
        f"{t.get('title','')}"
    )
PY
}

task_generate_board() {
  local project_key="" out_path=""
  while [[ $# -gt 0 ]]; do
    case "$1" in
      --project-key) project_key="${2:-}"; shift 2 ;;
      --out) out_path="${2:-}"; shift 2 ;;
      *) echo "error: unknown arg: $1" >&2; return 2 ;;
    esac
  done

  local markdown
  markdown="$(python3 -B - "$EVENTS_FILE" "$project_key" "$SCRIPT_DIR" <<'PY'
import json
import sys
from datetime import datetime, timezone

sys.path.insert(0, sys.argv[3])
from universe_store import select

project_key = sys.argv[2]
tasks = list(select(sys.argv[1], project_key))

def sort_desc(items):
    return sorted(items, key=lambda t: (t.get("updated_at",""), t.get("task_id","")), reverse=True)

active = sort_desc([t for t in tasks if t.get("status") == "active"])
open_tasks = sort_desc([t for t in tasks if t.get("status") == "open"])
complete = sort_desc([t for t in tasks if t.get("status") == "complete"])[:20]

generated = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
lines = []
lines.append("# Coordination Snapshot (Generated)")
lines.append("")
lines.append(f"- Generated: `{generated}`")
lines.append(f"- Source: `~/.context/agent-universe/events.jsonl`")
if project_key:
    lines.append(f"- Project Key: `{project_key}`")
lines.append("")

def add_section(title, entries):
    lines.append(f"## {title}")
    if not entries:
        lines.append("- (none)")
        lines.append("")
        return
    for t in entries:
        lines.append(
            f"- `{t.get('task_id','')}` [{t.get('priority','B')}] "
            f"{t.get('title','(untitled)')} "
            f"(assignee: `{t.get('assignee','') or 'unassigned'}`, "
            f"updated: `{t.get('updated_at','')}`)"
        )
    lines.append("")

add_section("Active", active)
add_section("Open", open_tasks)
add_section("Recently Completed", complete)
print("\n".join(lines))
PY
)"

  if [[ -n "$out_path" ]]; then
    mkdir -p "$(dirname "$out_path")"
    printf "%s\n" "$markdown" > "$out_path"
    echo "$out_path"
  else
    printf "%s\n" "$markdown"
  fi
}

cmd_init() {
  write_locked
  echo "initialized: $UNIVERSE_DIR"
}

cmd_rebuild_state() {
  write_locked
  echo "rebuilt: $STATE_FILE"
}

main() {
  local cmd="${1:-}"
  local -x EV_ROLE="" EV_NEXT_ACTION="" EV_EVIDENCE=""
  if [[ -z "$cmd" ]]; then
    usage
    exit 2
  fi
  shift || true

  case "$cmd" in
    init) cmd_init "$@" ;;
    rebuild-state) cmd_rebuild_state "$@" ;;
    task-add) task_add "$@" ;;
    task-list) task_list "$@" ;;
    task-claim) task_claim "$@" ;;
    task-heartbeat) task_heartbeat "$@" ;;
    task-handoff) task_handoff "$@" ;;
    task-complete) task_complete "$@" ;;
    task-generate-board) task_generate_board "$@" ;;
    -h|--help|help) usage ;;
    *)
      echo "error: unknown command: $cmd" >&2
      usage
      exit 2
      ;;
  esac
}

main "$@"
