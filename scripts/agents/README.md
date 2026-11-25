# Agent Helper Scripts

| Script | Description |
|--------|-------------|
| `run-gh-workflow.sh` | Wrapper for `gh workflow run`, prints the run URL for easy tracking. |
| `get-gh-workflow-status.sh` | Checks the status of a GitHub Actions workflow run using `gh run view`. |
| `smoke-build.sh` | Runs `cmake --preset` configure/build in place and reports timing. |
| `ninja-heal.sh` | Repairs corrupted Ninja metadata (`.ninja_deps`/`.ninja_log`) and verifies incremental build stability. |
| `test-build-parallelism-policy.sh` | Verifies that build presets and agent helpers default to four workers while preserving explicit overrides. |
| `test-nightly-local-provenance.sh` | Verifies linked-worktree provenance, staged signing and loader checks, and preservation of the selected nightly when installation fails. |
| `test-installed-macos-quit.sh` | Repeats installed macOS Cocoa Quit and fails on nonzero exit, crashes, stale status/process state, or project/ROM mutation. |
| `ui_snapshot.py` | Screenshots yaze UI surfaces from a hidden `--service` instance (no Dock icon, never focused) on a scratch project copy; writes PNGs, `contact-sheet.png` and `receipt.json` with focus/Dock evidence. `--compare <earlier run>` makes a before/after sheet. |
| `capture-game-room-tilemaps.py` | Loads each dungeon room in an isolated Mesen2-OOS and saves the game's BG1/BG2 tilemaps (`$7E2000`/`$7E4000`) plus a manifest, for Object Coverage's automatic check. Output is ROM-derived: never commit it. |
| `run-tests.sh` | Configures the preset (if needed), builds `yaze_test`, and runs `ctest` with optional args. |
| `test-http-api.sh` | Smoke-checks HTTP API endpoints (health/models/symbols + core POSTs) via curl; defaults to localhost:8080. |
| `test-grpc-api.sh` | Smoke-checks gRPC automation API via grpcurl; defaults to localhost:50052 and the ImGui test harness Ping. |
| `gui-complexity-baseline.sh` | Generates GUI/editor complexity baseline tables (LOC/includes/method counts + hot spans + test fragility metrics). |
| `ralph-loop-codex.sh` | Runs a Ralph Wiggum loop with Codex CLI using a mission prompt file. |
| `ralph-loop-report.sh` | Builds a Markdown report from Ralph loop logs for structured review. |
| `ralph-loop-lock.sh` | Acquire/release simple lock files to prevent multi-agent overlap. |
| `ralph-loop-status.sh` | Print key fields from the Ralph loop state file (delegates to the OOS helper). |
| `gemini-yolo-loop.sh` | Generic Gemini non-interactive loop runner with YOLO mode + completion marker checks. |
| `gemini-oracle-workstream.sh` | Runs the Oracle scratchpad Gemini tasks (dialogue/dimensions/wrap/annotation) via YOLO loops. |
| `universe-coord.sh` | Local cross-project coordination CLI (event log + state + generated board snapshot). |
| `coord` | Project wrapper around `universe-coord.sh` with default yaze `project_key`. |
| `coord-heartbeat.sh` | Convenience helper to heartbeat a specific task or auto-select the most recent active task (prefers the given agent). |
| `import-coordination-board.sh` | Stable entrypoint for legacy board import (delegates to Python importer, dry-run by default). |
| `import-coordination-board.py` | Imports legacy board entries into universe event log (dry-run/apply). |
| `migrate-coordination-board.sh` | Safe migration driver: preview first, optional apply, then generated snapshot output. |
| `test-universe-coord.sh` | Script-level lifecycle/import/migration validation in temp universe dirs. |
| `protocol-audit.sh` | Validates Layer-1/2/3 protocol wiring, persona/prompt consistency, and required coordination scripts. |
| `windows-smoke-build.ps1` | PowerShell variant of the smoke build helper for Visual Studio/Ninja presets on Windows. |
| `../dev/local-workflow.sh` | Standard local development loop (build/test/sync/status/hooks/release-check). |
| `../dev/auto-refactor-gate.sh` | Watches Claude task logs and re-runs a focused EditorManager/Oracle regression gate on each new drop. |
| `../dev/post-refactor-smoke.sh` | Runs post-refactor automated smoke checks and writes manual app-testing steps with QA artifacts. |
| `../install-git-hooks.sh` | Installs both pre-commit and pre-push hooks for local guardrails. |

The nightly fixture models standard Linux `bin/` and macOS app-bundle installs
with fake CMake and signing commands. It checks staging, loader invocation, and
failure preservation; real binary loading and signature validity still require
native deployment checks.

Build preflight and reuse:
```bash
# Inspect dependencies and cache; does not compile or fetch.
scripts/agent_build.sh --preflight yaze
# Build incrementally in the existing owned lane.
scripts/agent_build.sh yaze
# Reuse a released clean checkout at the same commit, in place.
scripts/agent_build.sh --reuse-from /absolute/path/to/owned-checkout yaze
# Only when no compatible cache exists; record why a cold build is needed.
scripts/agent_build.sh --allow-new-build yaze
```

Build and test on the Windows box (`mm`, 16 cores) by default; it ships
local-only commits as a git bundle and keeps its own build trees:
```bash
scripts/remote/mm-test.sh <branch> --target yaze           # build only
scripts/remote/mm-test.sh <branch> --filter 'Suite.*'      # focused tests
MM_HOST=eva-02 scripts/remote/mm-test.sh <branch>          # second box, once set up
```
Keep Mac builds for macOS-specific proof. On macOS, `agent_build.sh` refuses
to build when swap is at least 75% used, or when a new build tree would start
with less than 30 GiB free, and prints the `mm-test.sh` command instead.
`YAZE_AGENT_BUILD_LOCAL=1` builds locally anyway.

Desk mode uses the host core count without a priority reduction. Laptop mode
remains restricted. Direct portable CMake/CTest presets retain conservative
defaults; the agent entry point explicitly selects the host policy. A build
cache stays at its original source path. One owner writes each source/cache;
never select another agent's active or retained cache.

The helper refuses a second writer to the same build folder and holds that
lock through configure, compilation and owned-child cleanup. Raw CMake
configure calls also refuse a concurrent configure. New configurations use
the existing `~/.cpm-cache` dependency source cache; an explicit cache choice
and existing configured caches stay unchanged. CPM locks its package fetches.
Do not call raw CMake for a cache benchmark that is meant to test agent PCH
defaults. Use the helper, inspect its selected cache/PCH settings, and check a
few representative objects before considering another full benchmark.

Usage examples:
```bash
# Trigger CI workflow with artifacts and HTTP API tests enabled
scripts/agents/run-gh-workflow.sh ci.yml --ref develop upload_artifacts=true enable_http_api_tests=true

# Build the production web package without publishing it
scripts/agents/run-gh-workflow.sh web-build.yml --ref <branch> deploy=false

# Get the status of a workflow run (using either a URL or just the ID)
scripts/agents/get-gh-workflow-status.sh https://github.com/scawful/yaze/actions/runs/19529930066
scripts/agents/get-gh-workflow-status.sh 19529930066

# Smoke build mac-ai preset
scripts/agents/smoke-build.sh mac-ai

# Heal Ninja metadata corruption and verify incremental stability
scripts/agents/ninja-heal.sh --preset dev --build-dir build --parallel 4

# Verify bounded build defaults and explicit overrides
scripts/agents/test-build-parallelism-policy.sh

# Verify local nightly provenance from a linked Git worktree
scripts/agents/test-nightly-local-provenance.sh

# Build & run tests for mac-dbg preset with verbose ctest output
scripts/agents/run-tests.sh mac-dbg --output-on-failure

# Smoke-check HTTP API endpoints (defaults to localhost:8080)
scripts/agents/test-http-api.sh

# Smoke-check gRPC automation API (defaults to localhost:50052)
scripts/agents/test-grpc-api.sh

# Generate GUI/editor complexity baseline report
scripts/agents/gui-complexity-baseline.sh

# Run the Codex Ralph loop with the yaze mission prompt
scripts/agents/ralph-loop-codex.sh --mission docs/internal/plans/ralph-wiggum-codex-mission.md \
  --max-iterations 15 --auto-extend --extend-by 20 --report-every 3 --report-limit 20 \
  --heartbeat-seconds 30 --watchdog-seconds 300 --watchdog-retries 1 \
  --completion-promise "YAZE_RALPH_DONE" -- --full-auto

# Disable colors/prefixing if desired (NO_COLOR also works)
scripts/agents/ralph-loop-codex.sh --mission docs/internal/plans/ralph-wiggum-codex-mission.md \
  --no-color --no-prefix-output -- --profile mac-ai --full-auto

# Generate a Markdown report from loop logs
scripts/agents/ralph-loop-report.sh --limit 25

# Print loop state summary (uses RALPH_OOS_ROOT for the consolidated helper)
scripts/agents/ralph-loop-status.sh

# Lock an area while working on it
scripts/agents/ralph-loop-lock.sh acquire --area ai-integration --owner codex
scripts/agents/ralph-loop-lock.sh status
scripts/agents/ralph-loop-lock.sh release --area ai-integration

# Run one Gemini task section in YOLO mode (with retry loop + marker + per-iteration timeout)
scripts/agents/gemini-yolo-loop.sh \
  --prompt-doc ~/.context/projects/oracle-of-secrets/scratchpad/gemini_prompts_2026-02-12.md \
  --section "Task 2: Object Dimension Validation" \
  --task-name dimensions --max-iterations 2 --timeout-seconds 120 --model gemini-2.5-pro \
  -- --extensions code-review --allowed-mcp-server-names nanobanana

# Run the full Oracle Gemini workstream (all 4 tasks)
scripts/agents/gemini-oracle-workstream.sh \
  --model gemini-2.5-pro --max-iterations 2 --timeout-seconds 120 \
  -- --extensions code-review --allowed-mcp-server-names nanobanana

# Windows smoke build using PowerShell
pwsh -File scripts/agents/windows-smoke-build.ps1 -Preset win-ai -Target z3ed

# Universe coordination (project-scoped wrapper)
scripts/agents/coord task-add --title "Harden bundle archive path semantics" --agent ai-infra-architect
scripts/agents/coord task-claim --id task_20260224T010203Z_12345 --agent ai-infra-architect
scripts/agents/coord task-heartbeat --id task_20260224T010203Z_12345 --agent ai-infra-architect --note "build green; writing tests"
scripts/agents/coord task-complete --id task_20260224T010203Z_12345 --agent ai-infra-architect
scripts/agents/coord task-generate-board --out docs/internal/agents/coordination-board.generated.md

# Heartbeat helper (auto-select latest active task for this project, preferring agent assignee)
scripts/agents/coord-heartbeat.sh --agent ai-infra-architect --note "still refactoring room aliases"
scripts/agents/coord-heartbeat.sh --agent ai-infra-architect --recent-min 180 --dry-run

# Legacy board import (dry-run first)
scripts/agents/import-coordination-board.sh --dry-run
scripts/agents/import-coordination-board.sh --apply
python3 scripts/agents/import-coordination-board.py --dry-run
python3 scripts/agents/import-coordination-board.py --apply

# End-to-end migration helper (safe preview by default)
scripts/agents/migrate-coordination-board.sh --dry-run
scripts/agents/migrate-coordination-board.sh --apply

# Validate coordination scripts in isolated temp dirs
scripts/agents/test-universe-coord.sh

# Validate protocol routing + persona/prompt wiring
scripts/agents/protocol-audit.sh

# Standard local workflow (build + test + sync + status)
scripts/dev/local-workflow.sh all

# Auto-rerun refactor gate whenever Claude log output changes
scripts/dev/auto-refactor-gate.sh --build-dir build_ai --interval 20

# One-shot post-refactor smoke + QA evidence bundle
scripts/dev/post-refactor-smoke.sh --qa-dir QA/$(date +%Y-%m-%d)-post-refactor-smoke

# Install hooks and check release/version hygiene
scripts/install-git-hooks.sh install
scripts/dev/release-version-check.sh --staged

# Run pre-push checks (includes change-aware UI regression gates)
scripts/pre-push.sh
```

z3ed dungeon edit quick reference (dry-run by default; add `--write` to persist):
```bash
# Help-first (shows examples/syntax)
z3ed dungeon-place-sprite --help
z3ed dungeon-remove-sprite --help
z3ed dungeon-place-object --help
z3ed dungeon-set-collision-tile --help

# Place/remove dungeon sprites
z3ed dungeon-place-sprite --room 0x77 --id 0xA3 --x 16 --y 21 --subtype 4 --rom /tmp/oos-work.sfc --format json
z3ed dungeon-remove-sprite --room 0x77 --x 16 --y 21 --rom /tmp/oos-work.sfc --format json

# Selector guardrail: remove-sprite accepts either --index OR --x/--y (not both)
z3ed dungeon-remove-sprite --room 0x77 --index 2 --rom /tmp/oos-work.sfc --format json

# Place room objects (rails/tracks/etc.)
z3ed dungeon-place-object --room 0x98 --id 0x0031 --x 61 --y 61 --size 4 --layer 0 --rom /tmp/oos-work.sfc --format json

# Edit custom collision tiles
z3ed dungeon-set-collision-tile --room 0xB8 --tiles "10,5,0xB7;50,45,0xBA" --rom /tmp/oos-work.sfc --format json

# Readback validation companions
z3ed dungeon-list-sprites --room 0x77 --rom /tmp/oos-work.sfc --format json
z3ed dungeon-list-objects --room 0x98 --rom /tmp/oos-work.sfc --format json
z3ed dungeon-list-custom-collision --room 0xB8 --all --rom /tmp/oos-work.sfc --format json
```

When invoking these scripts for substantial work, record task status in the universe log
(`scripts/agents/coord ...`) and generate a board snapshot only when human-readable context is needed.

Ralph loop logs:
- `.claude/ralph-loop.codex/iteration-*.log` (full console stream per iteration)
- `.claude/ralph-loop.codex/iteration-*.last.txt` (last message per iteration)
- `.claude/ralph-loop.codex/index.md` (embedded last messages for search)
- `.claude/ralph-loop.codex/combined.log` (concatenated console stream)
- `.claude/ralph-loop.codex/iteration-*.repo.txt` (git status snapshot per iteration)
- `.claude/ralph-loop.codex/iteration-*.heartbeat` (heartbeat timestamps)
- `.claude/ralph-loop.codex/iteration-*.watchdog` (watchdog notes if triggered)

Ralph loop state:
- `.claude/ralph-loop.codex.md` (YAML front matter with active flag, iteration counters, timestamps)
- Includes per-iteration metadata like `last_preflight_status`, `last_sanity_status`, `last_exit_status`,
  `last_outcome_status`, `watchdog_triggered`, and resolved Mesen2 socket fields (`mesen_socket_resolved`,
  `mesen_socket_source`, `mesen_socket_resolved_at`).
- `RALPH_OOS_ROOT` overrides the Oracle-of-Secrets root used for default sanity/preflight/registry scripts.

Gemini loop logs:
- Default root: `.claude/gemini-loop/` (override with `--output-root`)
- Per run: `<task>-<timestamp>/base.prompt.md`, `iteration-*.prompt.md`, `iteration-*.log`, `run-summary.md`
- Oracle wrapper default root: `~/.context/projects/oracle-of-secrets/scratchpad/gemini-yolo-runs/`
- `run-summary.md` now records `TimeoutSeconds` and the last exit status so stalled runs are easy to triage.

Note: AFS CLI writes to `~/.context/projects/yaze` are blocked by the sandbox. Use repo `.context` paths for scratchpad updates.

## Reducing Build Times

Local builds can take 10-15+ minutes from scratch. Follow these practices to minimize rebuild time:

### Use a Consistent Build Directory
Defaults now use `build/` for native builds. If you need isolation, set `YAZE_BUILD_DIR` or add a `CMakeUserPresets.json` locally:
```bash
cmake --preset mac-dbg
cmake --build build --parallel 4 --target yaze
```

### Incremental Builds
Once configured, only rebuild—don't reconfigure unless CMakeLists.txt changed:
```bash
# GOOD: Just rebuild (fast, only recompiles changed files)
cmake --build build --parallel 4 --target yaze

# AVOID: Reconfiguring when unnecessary (triggers full dependency resolution)
cmake --preset mac-dbg && cmake --build build
```

### Build Specific Targets
Don't build everything when you only need to verify a specific component:
```bash
# Build only the main editor (skips CLI, tests, etc.)
cmake --build build --parallel 4 --target yaze

# Build only the CLI tool
cmake --build build --parallel 4 --target z3ed

# Build only tests
cmake --build build --parallel 4 --target yaze_test
```

### Parallel Compilation
Local builds default to four workers to avoid starving interactive sessions.
`agent_build.sh` instead follows `~/.config/oos/build_mode` (desk 8, laptop 2,
max 4). Override the limit explicitly when the machine has headroom:
```bash
YAZE_BUILD_JOBS=4 ./scripts/agent_build.sh yaze
CMAKE_BUILD_PARALLEL_LEVEL=8 scripts/agents/run-tests.sh mac-dbg
cmake --build build --target yaze --parallel 8
```

### Quick Syntax Check
For rapid iteration on compile errors, build just the affected library:
```bash
# If fixing errors in src/app/editor/dungeon/, build just the editor lib
cmake --build build --parallel 4 --target yaze_editor
```

### Verifying Changes Before CI
Before pushing to trigger CI builds (which take 15-20 minutes each):
1. Run an incremental local build to catch obvious errors
2. If you modified a specific component, build just that target
3. Only push when local build succeeds

### ccache/sccache (Advanced)
If available, these tools cache compilation results across rebuilds:
```bash
# Check if ccache is installed
which ccache

# View cache statistics
ccache -s
```

The project's CMake configuration automatically uses ccache when available.
