# AGENTS.md (Protocol Router)

Operating rules (native windows, coordination, installs, issues, Windows): [`docs/internal/agents/operating-rules.md`](docs/internal/agents/operating-rules.md) — overrides older protocol pages.
Core: load only task-needed context; prefer existing scripts/tools; keep edits minimal; validate before claiming; don't duplicate searchable details.

Windows PR checks compile changed objects and direct header consumers. Full
builds run nightly and for releases. Report focused results and pending checks
promptly. Do not poll CI unless the user requests monitoring. See the merge
rules in [operating rules](docs/internal/agents/operating-rules.md).

For Oracle coordination, follow the current owner and restrictions in `~/.context/projects/oracle-of-secrets/scratchpad/engagement_rules.md`. Continue through checkpoints in the same chat. Run `scripts/dev/check-editor-workflows.sh` for early desktop or tablet checks. Report actual Save, reopen, Build and device results separately.

## Layer 1: Protocol Router


### 1) Task Classification (pick one)
- `ui_ux_editor` uses `yaze-editor-dev`. For panel changes start with Overworld → Panel layout. Bind existing commands and undo paths. The UI lint rejects new generic overflow buttons.
- `build_ci_release`
- `ai_agent_cli`
- `emu_runtime_debug`
- `rom_gameplay_data`
- `testing_harness`
- `docs_process`

### 2) Focused Routing (`Layer 2` files)
Load only the matching persona in `docs/internal/agents/personas.md`, `docs/internal/agents/routing-personas.md`, and relevant entries in `docs/internal/agents/routing-skills-tools.md`.
- Remote native GUI testing: read [`docs/internal/testing/remote-native-testing.md`](docs/internal/testing/remote-native-testing.md) first (dedicated Space, floating rule, quit owned apps when done).
- Editor capability/parity/milestone work: read `docs/internal/plans/editor-capability-parity-plan.md` first.
- Cloud / ROM-less sessions (Linux web/Codex/Cursor): follow `docs/internal/agents/cloud-agents.md` and `scripts/cloud/bootstrap.sh [configure build test]`.

### 3) Essential Repo Facts
- **Build:** `scripts/agent_build.sh yaze` (run `--preflight <targets>` first; reuses preset cache, never takes `/tmp/oos-heavy.lock`; missing cache requires `--allow-new-build`; follows `~/.config/oos/build_mode` unless `--jobs` / `YAZE_BUILD_JOBS`).
- **Tests:** `ctest --preset mac-ai` (`^stable$`); single test via `build/presets/mac-ai/bin/Debug/yaze_test_unit --gtest_filter='Suite.Case'`.
- **Coordination:** `scripts/agents/coord task-{add,claim,heartbeat,handoff,complete,list}`; SoT `~/.context/agent-universe/{events.jsonl,state.json}`; snapshot `docs/internal/agents/coordination-board.generated.md` (`scripts/agents/coord task-generate-board --out ...`).
- **Docs & KB:** `docs/internal/{status,roadmap}.md`, `docs/CHANGELOG.md`; KB `~/.context/knowledge/` (`hobby/yaze.md`, `hobby/oracle-of-secrets.md`, `alttp/*`, `snes/*`, `hobby/{usdasm,mesen2-oos,z3dk}.md`).
- **Oracle:** `oos<VERSION>.sfc` = edit target (`z3ed --write` only here), `oos<VERSION>x.sfc` = patched/emulator only; handoff `../oracle-of-secrets/.context/scratchpad/agent_handoff.md`.

## Layer 2: Focused Persona/Skill Context
Select the smallest subset from `personas.md`, `routing-personas.md`, and `routing-skills-tools.md`.

## Layer 3: Maintenance Agent
Owners: `ai-infra-architect` + `docs-janitor`. Validate protocol changes with `scripts/agents/protocol-audit.sh` and `scripts/agents/test-universe-coord.sh`.
Deliverables: what changed · exact validation commands · residual risks / follow-ups.
