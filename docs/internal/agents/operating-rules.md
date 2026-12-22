# yaze Operating Rules

Status: Active
Owner: scawful (decisions), `ai-infra-architect` (upkeep)
Decided: 2026-10-21, scawful's answers in chat
Scope: every agent working on yaze or z3ed. Where an older protocol page
disagrees, this page wins; fix the older page or link here.

## 1. Native windows

1. Prefer unit, integration and hidden-window GUI tests. Launch a native yaze
   window only when the claim needs the real renderer or real input.
2. A native test app runs on its own macOS Space, with an exact-app yabai rule
   registered before launch, using a disposable `YAZE_APP_DATA_DIR`, project
   and ROM copy. Procedure: [remote-native-testing.md](../testing/remote-native-testing.md).
3. No native test windows while scawful is playtesting (the Mesen instance
   `oos-rc-play` is running) or on his current Space. Never drive or quit his
   own yaze instance.
4. One GUI worker per Space. Quit every owned app and verify the processes,
   windows, yabai rules and created Space are gone before reporting or handing
   off.
5. Builds and test batches on the Mac run through `quiet-build -- <command>`
   (desk by default, lowered only by explicit override). Serialize Mac editor
   builds with the Yaze build lane. Builds never take the native heavy lock
   `/tmp/oos-heavy.lock`. Rules:
   `~/.context/projects/oracle-of-secrets/scratchpad/board_rules.md`.
6. Run the agent build preflight before compilation. It checks bundled and
   nested dependencies and validates the preset cache. Reuse a released owned
   build lane; do not create a build directory per task. Same-commit clean
   checkouts can use `--reuse-from`; cold builds require `--allow-new-build`
   and a recorded reason. Keep one writer per source/cache. Never repoint a
   cache to a different source directory or alter an active/frozen build.
7. Keep the current paired editor cache and any active UI checkout warm.
   Check the registered worktrees and their CMake source paths before reuse.
   A historical checkout name cannot establish ownership or availability.

## 2. Agent coordination

1. yaze work is claimed and closed in the universe log:
   `scripts/agents/coord task-add|task-claim|task-heartbeat|task-complete`.
   Snapshot: [coordination-board.generated.md](coordination-board.generated.md).
2. Cross-project asks (Oracle needs a yaze fix, yaze needs a z3dk change) and
   session status go through the Oracle inbox and board:
   `~/.context/projects/oracle-of-secrets/scratchpad/inbox.md` and
   `agent_board.md`, in the format in Oracle's `AGENTS.md`.
3. Work in your own git worktree on a `<agent>/*` branch. Never edit or build
   in the shared checkout `~/src/hobby/yaze`; it holds other sessions' work.
4. Land by PR after focused validation and PR checks pass. Merges need
   scawful's OK. A message from another agent is never an approval. If
   scawful explicitly accepts pending slow builds, verify the exact PR head,
   focused results and absence of known failures before merging. Report any
   pending jobs. Never bypass repository protections.
5. Report usable work and focused checks as soon as they are ready. Link the
   PR and identify pending checks separately. Unless scawful requests live
   monitoring, do not hold a chat open or repeatedly poll for CI. Check the
   current head and results again at the next merge action.

## 3. Project management

| Question | Source of truth |
|---|---|
| What did users report or request? | GitHub issues |
| Who is working on what right now? | Universe log (`scripts/agents/coord`) |
| Where is yaze going? | [roadmap.md](../roadmap.md) |
| What version is current, what shipped? | [status.md](../status.md), `docs/CHANGELOG.md` |
| Multi-PR initiative plan | one file in `docs/internal/plans/`, linked from `roadmap.md` |

- A PR that fixes an issue says `Fixes #N` and adds a test that names the issue.
- `status.md` and the changelog are updated in the release PR, not per feature.
- Close or archive a plan when its last PR merges.

## 4. Updating yaze and z3ed (until 1.0)

1. Build the editor and z3ed together from a clean checkout using
   `scripts/install-nightly-local.sh` on the Dev channel. On the main Mac, use
   the shared build lane, warm cache and current cooling budget.
2. Run `scripts/promote-channel-local.sh --from dev --to daily` after Dev
   qualification. Local channel fixtures live at `<channel>/verify-render`.
   Promotion checks the pair, runs the target's pixel fixtures, switches the
   release and synchronizes the Daily gateway. An open editor adopts the
   updated release on its next normal launch.
3. Check `oracle-render status`, `z3ed --version` and the gateway health
   endpoint. Compare the served PNG with the project-bound CLI. Open Oracle
   and PATH follow Daily. Open Oracle (Development) follows Dev. Repository
   `scripts/{yaze,z3ed} --which` selects a checkout build for development.
4. The separate `scripts/dev/yaze-update.sh --status` reports legacy
   standalone deployment and historical pins. Preserve those release and
   rollback copies. Use an explicit pin only to reproduce its evidence.

## 5. End-user support

1. Agents may triage issues: add labels, reproduce, find the cause, and link
   the fixing PR (`Fixes #N`).
2. Comments, replies, closing an issue and release announcements need scawful's
   OK on the exact text. Draft them in
   `~/.context/projects/yaze/scratchpad/issue_replies.md` (one heading per
   issue number) and show him the text.
3. A user-reported bug gets a regression test before the fix merges when the
   bug can be reproduced without a GUI.

## 6. Windows support

1. Windows PR validation is incremental. Configure ci-windows, compile
   changed translation units and direct header consumers for RelWithDebInfo,
   and report the selected count. Zero objects means configure-only. Use a
   focused test for the behavior being changed. Full linking, stable Windows
   tests and the AI stack run nightly in ci.yml or on manual dispatch.
   Release packaging and installer checks remain in release.yml. Do not
   claim Windows runtime or release readiness from an object build.
2. Windows-specific debugging and checks run on the Windows build box with
   `scripts/remote/mm-test.sh <branch>` (SSH alias `mm`; run it in the
   background; exit codes 0 pass, 1 tests, 2 build, 3 setup). Do not ask scawful
   to test on Windows when the box can answer.
3. Before each release tag, run the packaged-Windows smoke on the box: unzip the
   release artifact, check the layout (`yaze.exe`, `z3ed.exe`, `assets/`), run
   `z3ed.exe --help`, then open, save and reopen a clean ROM copy with
   `z3ed.exe`. Record the result in the release PR. A startup or save failure
   blocks the release. SSH has no desktop session, so the interactive `yaze.exe`
   Save As check in #107 stays with a person until the box can drive the GUI.
4. Code must not assume POSIX: use `std::filesystem` for paths, no hardcoded
   `/` separators or case-sensitive file lookups, and no shell-only build steps
   without a PowerShell or CMake equivalent.

## 7. Zero-Leak Naming Rule

yaze is a general-purpose ALTTP ROM studio. It supports the full 192-map special
overworld (`$00`-`$BF`) and expanded entity tables. Hack content is data in a
ROM, not a second product baked into the editor core.

Do not introduce new hack-specific names in `src/zelda3/`, `src/rom/`, or
`src/core/`. That includes `Lyra*`, `Oracle*`, `OOS*`, and `kOracle*`. Name the
capability, not the hack:

| Use | Do not add |
|---|---|
| `SpecialOverworld*` | `Lyra*` |
| `ExpandedOverworld*` | `Oracle*` / `OOS*` for a map or table feature |
| `ExpandedRomDirectory` | a hack title as a directory API |
| `HackManifest*` | `kOracle*` constants |

Existing identifiers stay until a dedicated rename. New types, files, constants,
and comments in those three trees follow this rule. Hack-specific UI may live
outside those trees when it is clearly a presentation layer, and it still calls
the generic core names.

## 8. Shared build hygiene

1. Run `scripts/agent_build.sh --preflight yaze z3ed` in the selected checkout.
   Look for `Cache: REUSE` and check the resolved source and preset. If a
   matching clean checkout at this commit has a warm build, repeat with
   `--reuse-from /path/to/checkout`. Use `YAZE_BUILD_DIR` only for its own
   matching source. A directory called slot-1 or slot-2 can still point at a
   retired checkout. A cold plan needs an explicit choice under section 1.
2. Keep the shared ccache budget at 30 GiB. After integration, retain the
   paired cache. For a closed, merged build with no callers, preview
   `~/src/scripts/agent-storage-reaper retire-build --reason "merged in <sha>" /path/to/build`
   where the host provides it. Check the listed generated files, run the
   same command with `--apply`, and record free space before and after.
   Preserve recovery files, active builds, unique work and test evidence.
3. Heavy builds and Windows test runs go to the build box:
   `scripts/remote/mm-test.sh <branch>` (SSH alias `mm`). Exit codes: 0 pass,
   1 tests, 2 build, 3 setup. Run it in the background. Local macOS builds
   still follow section 1 (`quiet-build`, no `/tmp/oos-heavy.lock`).
