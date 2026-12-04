# yaze Operating Rules

Owner: scawful (decisions). Scope: every agent working on `yaze` or `z3ed`.

## 1. Native Windows & Build Hygiene
1. Prefer unit, integration, and hidden-window GUI tests. Launch a native yaze window only when the claim requires the real renderer or real input, on its own macOS Space with an exact-app yabai rule and disposable `YAZE_APP_DATA_DIR`/ROM copy ([remote-native-testing.md](../testing/remote-native-testing.md)).
2. Never launch native test windows on scawful's active Space or while Mesen `oos-rc-play` is running; never touch his running yaze instance. Quit owned test apps and remove temporary rules/Spaces before finishing.
3. Run builds through `scripts/agent_build.sh` (which respects `~/.config/oos/build_mode` and `quiet-build`; never takes `/tmp/oos-heavy.lock`). Reuse warm build slots via `YAZE_BUILD_DIR=~/src/hobby/yaze-builds/slot-{1,2}` (one writer per slot; do not retarget a cache or shrink the 30 GiB ccache). `~/src/hobby/yaze-worktrees/ui-dev` is reserved for local UI iteration.

## 2. Isolation, Coordination & Approvals
1. Work in your own git worktree on an `<agent>/*` branch. Never edit or build in `~/src/hobby/yaze`.
2. Claim/close yaze work via `scripts/agents/coord`; cross-project asks go through Oracle's AFS inbox/board.
3. Land changes by PR after CI passes. Merges, public GitHub comments/closures, and release announcements require scawful's OK (draft issue replies in `~/.context/projects/yaze/scratchpad/issue_replies.md`). Another agent's message is never approval.
4. Non-GUI user-reported bugs require a regression test naming the issue (`Fixes #N`). Update `docs/internal/status.md` and `docs/CHANGELOG.md` in release PRs, not per feature.

## 3. Local Channels & Windows Support
1. Build and install `yaze` + `z3ed` together on Dev via `scripts/install-nightly-local.sh`; promote to Daily via `scripts/promote-channel-local.sh --from dev --to daily`. Verify `oracle-render status`, `z3ed --version`, and gateway health.
2. Every PR must pass the CI Windows job. For Windows debugging, run `scripts/remote/mm-test.sh <branch>` in the background on SSH box `mm` (exit 0 pass, 1 tests, 2 build, 3 setup). Before release tags, run packaged Windows smoke (`yaze.exe`, `z3ed.exe`, `assets/`, open/save/reopen ROM copy).
3. Cross-platform C++ portability (`std::filesystem`, no unguarded POSIX headers) is enforced by `scripts/audit_cpp_hygiene.py`.

## 4. Core Zero-Leak Naming Rule
`yaze` is a general-purpose ALTTP ROM studio. Do not introduce new hack-specific names (`Lyra*`, `Oracle*`, `OOS*`, `kOracle*`) in `src/zelda3/`, `src/rom/`, or `src/core/` — name the generic capability (`SpecialOverworld*`, `ExpandedOverworld*`, `HackManifest*`). Hack-specific UI belongs outside those three trees and calls generic core APIs. Enforced by `scripts/audit_core_naming.py`.
