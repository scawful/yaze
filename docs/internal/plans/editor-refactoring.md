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
| 2. Full/lazy asset loading | Reconcile `LoadAssets`, `LoadAssetsLazy`, and on-demand activation around the same session lifecycle. Keep graphics-source/palette binding validation before retiring display resources. | Explicit-layout failure preserves existing display/model state; full and lazy open reach equivalent loaded models; startup hints and Assembly special handling retain behavior. | Full/lazy and on-demand shared-data loading now belong to the session; progress flags are private. Follow-up regression validation is recorded below; native acceptance pending. |
| 3. Save/open orchestration | Move cohesive preparation/commit/rollback operations into existing persistence components; keep dialogs and notifications in the shell. | Failed serialization/write preserves all drafts and dirty state; confirmation resumes only its originating session; Save As and independent reopen preserve current data and source identity. | Coordinated-save preflight (`PrepareProjectSaveArtifacts`) and publication/commit/rollback (`PublishCoordinatedProjectSave`) extracted into `RomSession`; 14 focused tests cover preflight, hook order, target validation, backup/retirement/publication rollback, and bundle manifest updates. |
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
Slice 2 moved full-load/reset and on-demand shared-data decoding into the
session. Progress flags are now private; shell callers query per-editor state
and ROM replacement restores progress only for an already-materialized editor
after its model refresh succeeds.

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
before display retirement. The reload and shared-data tests now characterize
these cases and preserve their failure ordering. Native editor qualification remains separate.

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
  qualify the session loading boundary, resolve the recorded upstream CI
  failures, then extract cohesive save/open preparation and rollback operations.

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

## Slice 2 follow-up: shared decoding and private progress

`RomSession::EnsureGameDataLoaded` now owns on-demand palette/layout resolution,
graphics-source loading, decoding, display publication, editor data propagation,
and palette registration. Its optional layout-failure diagnostic lets the shell
preserve the existing ROM-identity remediation text only for layout resolution
failures. `EditorManager` retains the active `ContentRegistry` binding and UI
wording. Cached loads preserve edits and display identity.

Initialization and asset-loaded state now live in a private array of
`EditorAssetState` pairs. `GetEditorAssetState` is a bounds-checked value query;
`IsGameDataLoaded` exposes the shared-data state. ROM replacement captures those
values and calls `RestoreRefreshedEditorAssetState` after refreshing the existing
model, preserving monotonic progress and the previous rollback behavior. UI,
session switching, and WASM model-readiness consumers use the query API. Test
fixtures that deliberately skip native decoding use a test-only friend peer,
not production setters.

Six added tests exercise missing-ROM retry, cached edit/display preservation,
layout-refusal classification and retry, decode failure and retry, refusal to
materialize an editor during state restoration, and preservation of advanced
progress. Existing replacement/revert and manager UI tests qualify the caller
migrations. The WASM consumer is migrated in source; the Windows build does not
compile the WASM target.

Follow-up validation at implementation commit `8586c6067bf7`: Windows
`ci-windows` / `RelWithDebInfo` built `yaze` and `yaze_test_unit` in 25.6 seconds;
90 tests passed, zero failures/skips, in 79 seconds. Remote job:
`20261204-094943-56507`. The selection includes all 23 session lifecycle/reload
cases, manager/registry/editor-set coverage, Settings, backup restore, session
ROM identity, and selected graphics/screen replacement controls. Receipt:
`build/remote-mm/codex-editor-lifecycle-infrastructure/`. The documentation
successor refreshes the exact-HEAD receipt before push.

Pinned clang-format 22.1.5, whitespace, and pre-commit checks passed. A fresh
editor-guardrails run reports the same recorded ImGui budgets and five obsolete
BeginChild calls; no new guardrail category appeared. No native application was
installed or launched, and no user ROM was edited.

### Upstream CI triage at b7417bac0

- Linux job `144930659958` stopped while compiling. Its check annotation says
  "The hosted runner lost communication with the server." No compiler failure
  was reported in the downloaded log.
- macOS, Windows, and Cloud Bootstrap fail
  `CatalogTileBrowserTest.McgfxBrowserSupportsGridMirrorTogglesInteractiveNudgeAndSave`
  on missing grid/mirror draw colors. Running that case alone on Windows also
  fails at lines 635 and 638. Its unchanged fixture directly owns GameData and
  the browser and does not instantiate EditorManager or RomSession. This is an
  independent browser failure, not an interaction with the new lifecycle tests.
- Windows also fails
  `DungeonWallKitStudioPanelTest.PaletteRowReopensAndRefusesAStaleEditor` at
  palette publication. The focused local Windows run skipped this case because
  its child shell cannot execute Python. It has not been reproduced locally.
- Code Quality still fails the previously documented whole-tree ImGui budgets
  and obsolete bool BeginChild calls. No budget changes are included.

Receipts: `build/remote-mm/editor-infra-ci/{linux,mac,windows,cloud}.log` and
`build/remote-mm/editor-infra-ci-repro/`. These failures remain upstream blockers;
focused lifecycle passes must not be represented as a green PR.


## CI recovery and save-preflight extraction

The catalog rendering regression used old hard-coded grid colors after the UI
had moved to theme tokens. Its assertions now check the active theme's rendered
grid colors. Windows kit palette publication passes identifiers through child
process environment data instead of POSIX shell quotes; the test covers spaces,
an apostrophe, percent expansion syntax, and an ampersand, and still checks stale
palette refusal and reopen. Windows uses its installed `python` command, while
POSIX uses `python3`.

WASM collaboration directly uses the networking library, so app core now declares
that dependency. Native networking's Threads/OpenSSL setup is excluded from
Emscripten. The full WASM build/smoke job remains the validation consumer.

`CancelQueuedProjectBuild` now returns the project operation's status. The control
API consumes that result instead of inspecting presentation state, whose getter
can poll the worker to completion. This fixes the macOS race reporting "Project
build did not cancel" after the attempt had already become cancelled. Foreign
sessions remain unable to cancel the owner's build.

Five obsolete bool `BeginChild` arguments were migrated to explicit child flags.
The standalone ImGui audit retains its original strict whole-tree budgets and
still reports legacy debt. The PR guard now compares each changed C++ file to
the merge base and rejects any increase in each debt pattern, including new files
and increases below the aggregate budget. Reductions elsewhere cannot offset an
increase. Seven executable tests cover those contracts and are wired into Code
Quality. This is a change-aware PR check, not a claim that legacy UI debt is gone.

At `46ecf6c01d68`, Windows `ci-windows` / `RelWithDebInfo` built the app and unit
binary; 97 selected tests passed, zero failures/skips. In particular the catalog,
kit palette and build-workflow suites ran successfully. Evidence:
`build/remote-mm/editor-infra-ci-current/fixes-{summary.txt,junit.xml}`. The older
Linux run `47358944725` lost runner communication and blocked the workflow queue;
it was cancelled, then force-cancelled when the normal cancellation did not finish.

### Coordinated-save ownership

`RomSession::PrepareProjectSaveArtifacts` now checks the owning backing ROM,
validates its loaded baseline, reads bounded ROM/manifest/collision inputs, and
calls the existing `RomFileManager::PrepareSaveArtifacts` serializer. It returns
ROM/collision updates and read-only manifest guards. It does not publish files,
make backups, retire receipts, clear dirty state, or advance the loaded baseline.

The shell still owns prompts, backup timing, target validation across all source
producers, publication, and commit/rollback. The existing pre-prompt ownership
check is retained; the independently callable session preflight checks it again.
An external-overwrite approval carries the approved SHA-256, and must match the
actual bytes staged. A second external write cannot inherit that approval.

Eight focused tests cover clean guards, serialized candidate isolation, approval
scope, stale approval, absent baselines, foreign backing files with equal bytes,
missing manifests, and oversized protected inputs. Existing coordinated-save and
external-conflict tests exercise the manager's unchanged publication consumer.

The default RomSession constructor now lives beside its destructor in the
implementation file, so consumers of the header do not require the complete
forward-declared VersionManager type. The standalone preflight fixture exercises
that construction path.

At `ecec780a375c`, the Windows app and unit binary built successfully (80.5s).
The focused save/lifecycle/CI-regression selection passed 191 tests, with zero
failures and four platform skips (195 selected). All eight new preflight tests
ran. Evidence: `build/remote-mm/editor-infra-ci-current/preflight-{summary.txt,junit.xml}`.
Upstream Code Quality, including guardrails, regression tests and formatting,
passed at `46ecf6c01d68`; platform and WASM jobs were still running at this update.


### WASM startup qualification

The final-head WASM link at `e4eb147eee1a` succeeded, exposing a separate browser
startup blocker: Chromium rejected function 11314 with "local count too large".
The downloaded CI artifact has 51,909 locals in that function; its SHA-256 is
`f75e91fa48eaf6f67e9826169e09ce1022b0698b8fbd4c3bf9480a630a599455`.
Node's WebAssembly compiler reproduced the same failure immediately.

Using Binaryen 115 (the version expected by the pinned Emscripten 3.1.51),
`simplify-locals,reorder-locals` reduced the maximum local count to 9,556. The
pass completed in 113 seconds on the Windows build box with two workers. The
smoke preset now requests those passes after Asyncify through Emscripten's
`BINARYEN_EXTRA_PASSES` setting. A coalescing-only experiment was stopped because
its memory footprint was unsuitable for the CI runner.

The optimized artifact validates and passes both Playwright smoke tests in
headless Chrome. All 171 debug API assertions passed, with zero failures/skips.
The test waits for the native control API's ready state (runtime initialization
alone precedes EditorManager setup). Without a ROM it activates Graphics;
with a ROM it retains the Dungeon path. The suite now requires zero debug API
failures, replacing the previous tolerance. CI also validates the bytecode in
Node before browser installation/startup, preserving direct compiler diagnostics.

This artifact experiment is not a fresh preset build. The next hosted WASM run
must establish that the configured linker pipeline emits a valid runnable build.
Evidence: `build/remote-mm/editor-infra-ci-current/wasm-{original.wasm,browser-original.log,browser-fixed.log,simplification.log}`.
The optimized artifact SHA-256 is
`e3c8eca210e6baddffda2d3db7f83824aa0e6356c57b90d15ab3627a3f8d86a7`.

At `e4eb147eee1a`, the full Windows stable run passed all 13 CTest entries
(ten unit shards, integration, discovery and CLI self-test), and built both yaze
and z3ed. Evidence: `build/remote-mm/editor-infra-final-stable-complete/`.
GitHub Cloud Bootstrap and Code Quality also passed; hosted native platform jobs
were still compiling when this update was prepared.

### Hosted WASM CI green and coordinated-save publication extraction

- At `e4eb147eee1a`, hosted `Test - Windows 2022 (Core)`, `Test - macOS 15`,
  `Cloud Bootstrap (lin-test)`, `Code Quality`, `Oracle ROM Smoke Check`,
  `Docs Checks`, `i18n Catalogs`, and security checks all passed.
- At `444c8ee0fa84`, the hosted `wasm-smoke` preset emitted valid bytecode
  (passing Node `WebAssembly.compile`), exposing a Linux headless Asyncify
  race where four read-only `window.yaze.control` queries (`isReady`,
  `getAvailableEditors`, `getVisibleWindows`, `getRomStatus`) returned Promises
  while the main loop suspended.
- `126ae89982e8` and `966b2c20a5d8` tightened `waitForWasmReady` to require
  strict boolean `true` and routed those four read-only control queries through
  synchronous `extern "C" EMSCRIPTEN_KEEPALIVE` + `Module.ccall` exports
  (matching `GetAvailablePanelsFromWeb` and `GetCurrentEditorFromWeb`). Hosted
  `WASM Build Smoke Test` run `47402154329` then passed bytecode validation and
  both Playwright smoke suites with zero failures.
- Slice 3 publication/commit/rollback extraction:
  `RomSession::PublishCoordinatedProjectSave` now owns staging, `expected_hash`
  adoption, publication-target validation, ordered backup/retirement/transaction
  execution, atomic `SaveWithSourceArtifacts`, post-success ROM dirty/baseline/
  backup commit, and `.yazeproj/manifest.json` `romChecksum` update.
  `EditorManager::SaveProject` retains prompts, shell identity refresh, editor
  commit notifications, and toasts. Six new tests in
  `SessionSavePreflightTest` (14 total) cover hook ordering, bundle manifest
  update, duplicate-target rejection, backup/retirement/publication rollback,
  and non-ROM coordinated saves.
