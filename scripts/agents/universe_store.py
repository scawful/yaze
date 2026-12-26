"""Replay the shared universe log. Call write() under universe-coord's mkdir lock."""

import json
import os
import sys
from datetime import datetime, timezone
from pathlib import Path


def canonical(key):
    parts = key.strip("/").replace("/", ":").split(":")
    if (
        parts[-1] == "yaze"
        or "yaze-worktrees" in parts
        or parts[-4:-1] == ["yaze", ".claude", "worktrees"]
    ):
        return "yaze"
    return key


def conflict(task, event):
    kind, agent = event["type"], event.get("agent", "")
    if kind == "task_added":
        return "duplicate task" if task else None
    if not task:
        return "unknown task"
    if canonical(event["project_key"]) != canonical(task["project_key"]):
        return "different project"
    if (
        event.get("if_version")
        and event["if_version"] != task["history"][-1]["event_id"]
    ):
        return "stale version"
    if task["status"] == "complete":
        return "already complete"
    owner = task["assignee"]
    if not agent or agent == "unassigned":
        return "missing agent"
    if owner != agent and not (
        kind == "task_claimed"
        and task["status"] == "open"
        and owner in ("", "unassigned")
    ):
        return "assigned to another agent"
    if kind == "task_heartbeat" and task["status"] != "active":
        return "claim before heartbeat"
    if kind == "task_handoff" and event.get("to", "") in ("", "unassigned", agent):
        return "name a different successor"
    return None


def apply(tasks, event):
    tid = event["task_id"]
    task = tasks.setdefault(
        tid,
        dict(
            task_id=tid,
            title="",
            project_key="",
            priority="B",
            tags=[],
            status="open",
            assignee="",
            created_at="",
            updated_at="",
            completed_at="",
            last_note="",
            history=[],
        ),
    )
    kind = event.get("type", "")
    ts = event.get("ts", "")
    task["updated_at"] = ts or task["updated_at"]
    task["project_key"] = event.get("project_key", task["project_key"])
    task["last_note"] = event.get("note", task["last_note"])
    entry = {k: event.get(k, "") for k in ("event_id", "type", "ts", "agent", "note")}
    for field in ("role", "next_action", "evidence"):
        if event.get(field):
            task[field] = entry[field] = event[field]
    if kind == "task_handoff" and event.get("yaze_protocol") == 2:
        entry["to"] = event.get("to", "")

    if kind == "task_completed":
        task.pop("next_action", None)
    task["history"].append(entry)
    if kind == "task_added":
        for field in ("title", "priority", "tags"):
            task[field] = event.get(field, task[field])
        task.update(
            status="open",
            assignee=event.get("agent", task["assignee"]),
            created_at=ts or task["created_at"],
        )
    elif kind == "task_claimed":
        task.update(status="active", assignee=event.get("agent", task["assignee"]))
    elif kind == "task_heartbeat":
        # Historical v1 heartbeats could implicitly transfer ownership.
        if task["status"] == "open":
            task["status"] = "active"
        if event.get("agent"):
            task["assignee"] = event["agent"]
    elif kind == "task_handoff":
        task.update(status="open", assignee=event.get("to", ""))
    elif kind == "task_completed":
        task.update(status="complete", completed_at=ts)
        if event.get("agent"):
            task["assignee"] = event["agent"]
    if event.get("checkout") and kind in ("task_added", "task_claimed"):
        task["checkout"] = event["checkout"]


def replay(path):
    tasks = {}
    guarded = False
    if not path.exists():
        return tasks
    with path.open(encoding="utf-8") as stream:
        for line in stream:
            if not line.strip():
                continue
            event = json.loads(line)
            if not event.get("task_id"):
                continue
            # The first upgraded Yaze write is the cutover. Older binaries can
            # still append v1 events and regenerate state.json during rollout.
            guarded = guarded or event.get("yaze_protocol") == 2
            task = tasks.get(event["task_id"])
            key = event.get("project_key", "")
            if guarded and (
                canonical(key) == "yaze"
                or (task and canonical(task["project_key"]) == "yaze")
            ):
                if conflict(task, event):
                    continue
                if (
                    task
                    and event["type"] == "task_claimed"
                    and task["status"] == "active"
                ):
                    continue
                if task:
                    event["project_key"] = task["project_key"]
                if key != "yaze":
                    event.setdefault("checkout", key)
            elif canonical(key) == "yaze" and key != "yaze":
                # Preserve the last recorded legacy location at cutover.
                if task:
                    task["checkout"] = key
                event.setdefault("checkout", key)
            apply(tasks, event)
    return tasks


def select(path, project, checkout=""):
    # A legacy binary may have rebuilt the cache with v1 rules. Read the log.
    for task in replay(Path(path)).values():
        key = task["project_key"]
        if project and canonical(key) != canonical(project):
            continue
        location = task.get("checkout", key).lstrip("/").replace("/", ":")
        if checkout and location != checkout:
            continue
        if canonical(key) == "yaze":
            task["project_key"] = "yaze"
        # Synthesize handoff details for v1 records without rewriting history.
        for entry in reversed(task["history"]):
            if entry["type"] == "task_handoff":
                task["handoff_note"] = entry["note"]
                break
        task["version"] = task["history"][-1]["event_id"]
        yield task


def write(root, line):
    path = root / "events.jsonl"
    tasks = replay(path)
    if line:
        event = json.loads(line)
        task = tasks.get(event["task_id"])
        # Preserve the generic CLI's legacy behavior for unrelated projects.
        yaze = canonical(event["project_key"]) == "yaze"
        existing_yaze = task and canonical(task["project_key"]) == "yaze"
        error = (
            conflict(task, event)
            if yaze or existing_yaze or "if_version" in event
            else None
        )
        if error:
            print(
                f"error: {event['task_id']}: {error} (owner={(task or {}).get('assignee', '-')})",
                file=sys.stderr,
            )
            return 2
        if (
            yaze
            and task
            and event["type"] == "task_claimed"
            and task["status"] == "active"
        ):
            return 0
        if yaze:
            event["yaze_protocol"] = 2
            # Keep the historical key visible to older checkout-scoped clients.
            event["project_key"] = task["project_key"] if task else "yaze"
            event["checkout"] = (
                str(Path(os.getenv("PROJECT_ROOT") or ".").resolve())
                .lstrip("/")
                .replace("/", ":")
            )
        apply(tasks, event)
        with path.open("a", encoding="utf-8") as stream:
            stream.write(
                json.dumps(event, separators=(",", ":"), ensure_ascii=False) + "\n"
            )
    state = dict(
        version=1,
        updated_at=datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        tasks=tasks,
    )
    tmp = root / "state.json.tmp"
    tmp.write_text(json.dumps(state, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    os.replace(tmp, root / "state.json")
    return 0


if __name__ == "__main__":
    sys.exit(write(Path(sys.argv[1]), sys.argv[2]))
