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
| 1. On-demand activation | `RomSession::EnsureEditorAssetsLoaded` owns initialize/load order and progress; `EditorRegistry` owns prerequisites; `EditorManager` restores UI layout only after successful progress. | Shared-data and editor-load failures remain retryable; Message initializes after shared data; ROM-less editors initialize without loading; repeated activation does not reopen closed panels; sessions remain isolated. | Candidate implemented; verification below. |
| 2. Full/lazy asset loading | Reconcile `LoadAssets`, `LoadAssetsLazy`, and on-demand activation around the same session lifecycle. Keep graphics-source/palette binding validation before retiring display resources. | Explicit-layout failure preserves existing display/model state; full and lazy open reach equivalent loaded models; startup hints and Assembly special handling retain behavior. | Next; do not mechanically replace the full-loader loops. |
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
The state arrays stay in their current location for compatibility with full-load
and reset callers; encapsulating them belongs with slice 2.

Ten focused lifecycle tests cover failure/retry, ordering, idempotence, ROM-less
activation, invalid type bounds, and two independent sessions. Existing
`EditorManagerTest` panel-visibility cases remain the integration acceptance path.
The synthetic in-memory ROM is only a lifecycle fixture, not game/ROM correctness
or native interaction proof.

## Verification and remaining work

- Dependency preflight passed after initializing pinned submodules, including
  nested ImPlot. No shared-checkout files were changed.
- Local build refused by the supported helper: `Mac build refused: swap 13.6 of
  15.0 GiB used`. Do not override host pressure for this cross-platform slice.
- Use `scripts/remote/mm-test.sh codex/editor-lifecycle-infrastructure --target
  yaze --filter 'EditorAssetLifecycleTest.*:UnitTest_EditorSet.*:UnitTest_EditorRegistry.*:EditorManagerTest.*'`
  for application compilation and focused tests. Record its exact commit and
  result before calling this slice verified.
- Native macOS interaction, clang-tidy with a matching compilation database,
  upstream CI, review, merge, and installed-channel adoption remain separate.
- The broader infrastructure effort remains active after slice 1. Next executable
  action is qualify this candidate, then characterize full/lazy loader ordering
  and failed explicit-layout reloads before changing slice 2.
