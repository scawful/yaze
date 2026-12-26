# Universe Coordination Spec

Status: ACTIVE  
Owner: `ai-infra-architect`  
Created: 2026-02-24  
Last Reviewed: 2026-12-26

## Goal
Replace manual coordination-board updates with a local, cross-project event log that agents can read/write directly.

## Scope
- Local-first (no server required).
- Cross-project namespace via `project_key`.
- Append-only event history (`events.jsonl`) + materialized state (`state.json`).
- Generated markdown snapshot for humans when needed.

## Storage
- Root: `~/.context/agent-universe/`
- Files:
  - `events.jsonl` (source of truth)
  - `state.json` (derived view)

## Commands
CLI: `scripts/agents/universe-coord.sh`  
Project wrapper: `scripts/agents/coord`
Migration helper: `scripts/agents/migrate-coordination-board.sh`  
Validation harness: `scripts/agents/test-universe-coord.sh`

Supported commands:
- `init`
- `rebuild-state`
- `task-add`
- `task-list`
- `task-claim`
- `task-heartbeat`
- `task-handoff`
- `task-complete`
- `task-generate-board`

## Yaze worktrees and rolling upgrades

Run the updated `scripts/agents/coord` from any checkout. A checkout on an older
branch can call the updated wrapper by absolute path while keeping its own working
directory. Use the **same task ID and agent ID**. No re-import, release, claim
reset or new task is required. Do not remove the log or edit its history.

```bash
# Set this to a checkout containing the updated scripts.
coord=/path/to/updated/yaze/scripts/agents/coord
"$coord" task-list --status active --format json
"$coord" task-list --checkout "$PWD"
"$coord" task-heartbeat --id "$task" --agent "$owner"
"$coord" task-handoff --id "$task" --agent "$owner" --to "$successor"
"$coord" task-claim --id "$task" --agent "$successor"
```

- The wrapper uses project `yaze`. Listing and board generation include legacy
  path keys ending in `yaze`, `yaze-worktrees` paths and Yaze's nested Claude
  worktrees. Explicit non-Yaze projects stay separate. JSON shows the last known
  checkout when available. Older records with only a project name can lack it.
- New tasks without an agent are available to claim. A named assignment reserves
  the task. Same-owner retries are harmless. A handoff reserves the open task for
  the named recipient. Claim before sending a heartbeat. Only the current owner
  can hand off or complete. The recipient can also complete directly as in v1.
- A conflict exits 2 and reports the recorded owner. Reread the task. Never
  infer abandonment from age. For a conditional update pass `--if-version`
  with the task's JSON `version` (last accepted event ID).
- The first upgraded Yaze event carries `yaze_protocol: 2`. Earlier assignments
  replay with historical semantics. Later conflicting events from old writers
  remain in the audit log but do not change the upgraded view. Existing raw
  project keys stay intact for old readers. New records use `yaze`.
- Old scripts may still report success on a conflict, overwrite the derived
  cache or miss tasks in another checkout. Use the updated wrapper for decisions.
  Its list and board replay the log. Its next write or `rebuild-state` refreshes
  the cache. A rebuild alone does not start the transition.

## Carry a role and evidence through a handoff

The responsibility belongs to the task. The assignee is the current agent.
Use short optional fields on task writes. Omitted fields persist even when a
legacy client updates its note. Specify the matching input and artifact in
the evidence. The CLI records this statement without checking its accuracy.

```bash
coord=scripts/agents/coord
"$coord" task-handoff --id "$task" --agent "$owner" --to "$successor" \
  --role native-save --evidence "Cold reopen passed for fixture 12, see report/12.json" \
  --next-action "Match the build receipt to fixture 12" --note "Preserve the open session"
"$coord" task-list --role native-save --format brief
"$coord" task-claim --id "$task" --agent "$successor" --if-version "$version"
"$coord" task-list --id "$task" --format brief
```

Use the version printed by the brief. Claiming reserves responsibility. It
does not prove the successor acted. After doing the work, record the observed
result with `--evidence`. JSON history retains prior observations and their
authors. Completion clears the next action. Default tabular output is unchanged.

## Event Model (JSONL)
Each line is one event object:
- `event_id`
- `type` (`task_added`, `task_claimed`, `task_heartbeat`, `task_handoff`, `task_completed`)
- `ts` (UTC ISO-8601)
- `task_id`
- `project_key`
- `agent`
- optional: `to`, `title`, `priority`, `tags`, `note`, `source`

## Materialized State
`state.json` fields:
- `version`
- `updated_at`
- `tasks` map keyed by `task_id`

Per-task fields:
- `task_id`, `title`, `project_key`, `priority`, `tags`
- `status` (`open`, `active`, `complete`)
- `assignee`
- `created_at`, `updated_at`, `completed_at`
- `last_note`
- `history` (event summaries)

## Concurrency
- Write lock via lock-directory (`$UNIVERSE_DIR/.lock`).
- Event append + state rebuild happen in one locked section.
- State rebuild writes to `state.json.tmp` then atomically renames to `state.json`.
- Read operations are lock-free.

## Migration Plan
1. Keep `docs/internal/agents/coordination-board.md` as legacy history.
2. Import legacy entries with:
   - `scripts/agents/import-coordination-board.py --dry-run`
   - `scripts/agents/import-coordination-board.py --apply`
3. Generate snapshots instead of manual board edits:
   - `scripts/agents/coord task-generate-board --out docs/internal/agents/coordination-board.generated.md`

## Validation / Exit Criteria
- Agents can claim/handoff/complete without editing markdown.
- `task-list` reflects active ownership and recent progress.
- Generated board snapshot renders active/open/completed tasks.
- Legacy import tool can bootstrap state from the current board.

## Validation Commands
- `scripts/agents/test-universe-coord.sh`
- `scripts/agents/protocol-audit.sh`
- `scripts/agents/migrate-coordination-board.sh --dry-run`
- `scripts/agents/migrate-coordination-board.sh --apply`

## Failure Modes and Recovery
- Lock timeout (`error: timeout acquiring lock`):
  - Wait and retry. If stale lock suspected, inspect/remove `$UNIVERSE_DIR/.lock`.
- Invalid/corrupt event line:
  - Append is rejected; no write occurs.
  - Repair by fixing/removing bad lines in `events.jsonl`, then run `rebuild-state`.
- Partial state write risk:
  - Mitigated by atomic temp-file rename.
- Duplicate import runs:
  - Importer de-duplicates by `task_id`; repeated apply appends only new entries.
