# Editor infrastructure refactoring

Status: IN_PROGRESS
Owner: codex-editor-infra
Updated: 2026-12-04
Universe task: `task_20261204T073159Z_20130`
Branch: `codex/editor-lifecycle-infrastructure`

## Outcome

Make editor activation, session switching, and persistence independently testable
without growing `EditorManager` or creating another application-sized manager.
Keep the existing commands, shortcuts, panel identities, save safeguards, and
session-owned models. This supports the [capability plan](editor-capability-parity-plan.md);
it does not replace its feature priorities.

## Verified source baseline

Inspected `bf2945f506a19f29c2c91325305c202fec76ade4` on December 4:

- `editor_manager.cc` has 7,170 lines; its header and eight implementation files
  total 18,754 lines. File splitting has not removed the manager's responsibility
  for project persistence, asset loading, external-file conflicts, and UI wiring.
- `EditorSet` already owns a lazy map of polymorphic editors and propagates
  `EditorDependencies`. `EditorRegistry` already provides factories and metadata.
  Extend these instead of introducing another registry or service locator.
- `RomSession` already owns the ROM, game data, editor set, and per-editor
  initialization/load flags. The manager still implements their state transitions.
- `RomLifecycleManager`, `ProjectManager`, and `SessionCoordinator` exist, but
  the manager still owns substantial save/open orchestration. Their names and
  comments are not proof that extraction is complete.
- The previous plan marked phases 1–5 complete. Its container/factory/inheritance
  work is present, but its zero-concrete-editor-include completion criterion is
  not met by current source. Preserve the working abstractions and replace that
  historical completion claim with the bounded work below.

## Sequence and acceptance

| Slice | Responsibility and consumer | Required proof | State |
| --- | --- | --- | --- |
| 1. On-demand activation | `RomSession::EnsureEditorAssetsLoaded` owns initialize/load order and progress; `EditorRegistry` owns prerequisites; `EditorManager` restores UI layout only after successful progress. | Shared-data and editor-load failures remain retryable; Message initializes after shared data; ROM-less editors initialize without loading; repeated activation does not reopen closed panels; sessions remain isolated. | Windows app build and 36 focused tests passed; native macOS acceptance pending. |
| 2. Full/lazy asset loading | Reconcile `LoadAssets`, `LoadAssetsLazy`, and on-demand activation around the same session lifecycle. Keep graphics-source/palette binding validation before retiring display resources. | Explicit-layout failure preserves existing display/model state; full and lazy open reach equivalent loaded models; startup hints and Assembly special handling retain behavior. | Session-owned full/lazy reload verified: Windows app build and 46 focused tests passed. On-demand shared-data decoding and flag encapsulation remain; native acceptance pending. |
| 3. Save/open orchestration | Move cohesive preparation/commit/rollback operations into existing persistence components; keep dialogs and notifications in the shell. | Failed serialization/write preserves all drafts and dirty state; confirmation resumes only its originating session; Save As and independent reopen preserve current data and source identity. | Planned after activation qualification. |
| 4. Dependency and teardown ownership | Narrow `EditorDependencies` where concrete consumers justify it; centralize session attachment/detachment and release callbacks before owners disappear. | Switch two sessions repeatedly, close one, quit with materialized editors; no stale callbacks or cross-session state; normal command/shortcut routing remains intact. | Planned; follow existing teardown guards. |

Each slice must remove responsibility from the manager, wire its real consumer,
and remove the old implementation together. No broad renaming, replacement
manager, new window hierarchy, or public lifecycle API solely for tests.

## Slice 1 brief

Workflow: activate an editor from normal navigation or an existing command.
Obstacle: lifecycle decisions and per-session state transitions lived inside the
application shell, requiring a complete manager to test failure and retry order.

Owned files: manager implementation/header, `session_types.h`,
`system/session/editor_asset_lifecycle.cc`, registry implementation/header,
editor/test CMake source lists, and `editor_asset_lifecycle_test.cc`.

The session method accepts a synchronous shared-data loader, never stores it,
and returns whether successful work advanced initialization/loading. The manager
keeps its public API and uses that result to restore layout. Shared-data decoding,
full startup loading, save policy, and ROM mutations retain their existing paths.
The state arrays stay in their current location for compatibility. Slice 2 moved
full-load/reset operations to the session; encapsulating remaining direct flag
accesses is still open.

Ten focused lifecycle tests cover failure/retry, ordering, idempotence, ROM-less
activation, invalid type bounds, and two independent sessions. Existing
`EditorManagerTest` panel-visibility cases remain the integration acceptance path.
The synthetic in-memory ROM is only a lifecycle fixture, not game/ROM correctness
or native interaction proof.

## Full/lazy follow-up findings

`LoadAssets` initializes its selected editor list before the ordinary shared-data
load, but stages explicit graphics layouts before reset. Assembly is marked
loaded during initialization and excluded from its load-step list. On-demand
activation requires shared data before Message initialization and otherwise
initializes before loading data. `MessageEditor::Initialize` resolves its font
palette and font graphics, so this difference needs characterization rather than
assuming all initialization is only window registration.

`LoadAssetsLazy` stages explicit graphics and palette bindings before resetting
session flags, then defers editor assets. Its dirty-model rejection must remain
before display retirement. The next slice should start with these cases and
preserve their failure ordering, then make the common transition path explicit.

## Verification and remaining work

- Dependency preflight passed after initializing pinned submodules, including
  nested ImPlot. No shared-checkout files were changed.
- Local build refused by the supported helper: `Mac build refused: swap 13.6 of
  15.0 GiB used`. Do not override host pressure for this cross-platform slice.
- Windows `ci-windows` / `RelWithDebInfo` at implementation commit
  `b4c8eb8dc880533484341eb902e060c0e39f76a7`: `yaze` and `yaze_test_unit`
  built; 36 tests passed, zero failures/skips (10 lifecycle, 10 manager,
  9 registry, 7 editor-set). Command:
  `scripts/remote/mm-test.sh codex/editor-lifecycle-infrastructure --target yaze --filter 'EditorAssetLifecycleTest.*:UnitTest_EditorSet.*:UnitTest_EditorRegistry.*:EditorManagerTest.*'`.
  Evidence: `build/remote-mm/codex-editor-lifecycle-infrastructure/` contains
  `summary.txt`, `build.log`, `test.log`, and `junit.xml`; first remote job
  `20261204-023645-88270`. A documentation-only successor must refresh the
  exact-HEAD receipt before push, as required by the existing hook.
- Pinned clang-format 22.1.5 passed for changed lines in six C++ files;
  `git diff bf2945f50 HEAD --check` and panel-policy audit passed. Pre-commit
  checks also passed (including 33 build-helper policy tests).
- `bash scripts/dev/editor-guardrails.sh bf2945f50 HEAD` failed on existing
  whole-tree ImGui literal budgets and five obsolete bool `BeginChild` calls.
  All affected failure-pattern counts in changed files match the base commit;
  untouched files are identical. This is an outstanding baseline failure,
  not a passing guardrail or a reason to raise its budgets.
- Native macOS interaction, clang-tidy with a matching compilation database,
  upstream CI, review, merge, and installed-channel adoption remain separate.
- The broader infrastructure effort remains active. Next executable action is
  narrow the remaining on-demand shared-data loader in EditorManager and audit
  direct load-flag access before beginning save/open orchestration.

## Retained artifacts

Keep the active source/worktree and Windows build cache at
`C:\Users\starw\src\yw\codex-editor-lifecycle-infrastructure\build\presets\ci-windows`
for this unmerged candidate and subsequent lifecycle qualification. Keep the
small local remote-run receipts. No local application build was allocated after
the pressure refusal, and no app was installed. Review retained build output by
December 11, 2026; pending review/acceptance protects it from automatic cleanup.

## Slice 2: full/lazy reload ownership

The manager now selects the startup editors and supplies progress presentation;
`RomSession::ReloadEditorAssets` owns reload preflight, explicit-layout staging,
reset, shared-data publication, and the full-mode initialization/load passes.
`ResetAssetState` also moves to the session and is used by ROM replacement and
session-load handling. The on-demand activation implementation remains intact.

Preserved semantics: ordinary full loading initializes selected editors before
shared data, while explicit graphics are staged before initialization; Assembly
is marked loaded without a Load call; lazy ordinary loading defers shared data;
lazy bound graphics load without materializing editors. Lazy mode's extra
project-pointer validation for palette-only extensions remains explicit rather
than being silently imposed on full mode. Progress callbacks are synchronous;
no shell pointer or UI owner is retained in the session.

Baseline proof before editing: all three selected `GraphicsSaveStoplossTest`
reload controls passed at `21f8e1a7100e`, with zero skips. Receipt:
`build/remote-mm/editor-infra-reload-baseline/`. These cover pending palette/group
edits, read-only expanded graphics, and three malformed-stream failure classes
in both full and lazy mode, including display and palette preservation.

Seven new `EditorAssetReloadTest` cases characterize full-load order and Assembly,
explicit staging, lazy deferral, matching expanded-graphics output, failed-load
retry through activation, missing project bindings, and cross-session display
isolation. All seven passed alongside the first slice and the three existing reload
controls at implementation commit `4f49033711a18efda744fc07098b4356cd31d82c`. Native UI acceptance remains
separate; test ROMs are synthetic fixtures, not campaign/runtime evidence.

### Slice 2 verification

Windows `ci-windows` / `RelWithDebInfo`: `yaze` and `yaze_test_unit` built;
46 tests passed, zero failures/skips: lifecycle 10, reload 7, manager 10,
registry 9, editor-set 7, graphics preservation 3. Remote job:
`20261204-034126-18125`; build 79.8 seconds, test runner 39.8 seconds.
The XML confirms all seven new cases were selected. The exact-HEAD receipt is
refreshed after this documentation update before pushing.

Pinned clang-format 22.1.5 passed for changed lines in six C++ files; pre-commit
and whitespace checks passed. PR #362's initial-head Code Quality job failed
on the previously recorded whole-tree ImGui budgets and obsolete BeginChild
calls, confirmed from job `144923696915`. This remains a CI blocker; do not
raise the budgets or claim the PR is green. Upstream platform tests and native
macOS acceptance are separate from the focused Windows receipt.
