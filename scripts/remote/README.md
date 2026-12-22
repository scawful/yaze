# Remote Windows build box (`mm-test.sh`)

`scripts/remote/mm-test.sh` builds a yaze branch or commit on a Windows PC over
SSH and runs its tests there, so agents do not compile on a laptop. It mirrors
the CI job "Test - Windows 2022 (Core)": preset `ci-windows`, config
`RelWithDebInfo`, clang-cl from the Visual Studio 2022 x64 developer
environment, Ninja Multi-Config, gRPC built from source through CPM. Two
differences from CI: `-DOPENSSL_NO_ASM=ON` (BoringSSL would need NASM, which CI
installs with choco) and `/Z7` debug info (see Caches).

```bash
scripts/remote/mm-test.sh <branch|commit>                        # ctest label "unit"
scripts/remote/mm-test.sh <branch> --filter 'DungeonRoom*'       # yaze_test_unit --gtest_filter
scripts/remote/mm-test.sh <branch> \
  --gtest-args '--gtest_shuffle --gtest_random_seed=1'           # whole binary, one process, shuffled
scripts/remote/mm-test.sh <branch> --full                        # ctest label "stable" (unit + integration)
scripts/remote/mm-test.sh <branch> --target z3ed                 # build only
scripts/remote/mm-test.sh <branch> --oos-rom /private/candidate.sfc \
  --filter 'OverworldRomBuildTest.ChangedNativeTerrainNormalSaveFreshReopenPreservesAllMaps'
scripts/remote/mm-test.sh <branch> --clean --no-ccache           # cold rebuild (timings)
scripts/remote/mm-test.sh --help
```

Run it from any yaze checkout on the Mac. The branch can be local-only: the
script asks the PC which commits it already has and sends the rest as a
`git bundle`.

Run `~/src/scripts/yaze-mm HEAD --results` first to see the local reports for
the exact commit, including their filters and queue time. This takes no slot.
The default is `~/.local/state/yaze/remote-mm/<full commit>/<job>/` and honors
`XDG_STATE_HOME`. Removing a merged checkout leaves the results available.
Use `--out` for a separate destination that you manage. The pre-push check
also reads existing checkout reports. It rechecks the test files and ignores
build-only receipts, partial transfers and jobs with no passing cases.

For a quick compile from a committed checkout on the Mac, use
`~/src/scripts/yaze-mm HEAD --object src/zelda3/dungeon/room_links.cc`.
Repeat `--object` for another source or header under `src/` or `test/`.
The Windows PR selector builds the requested translation units, direct
header consumers it can resolve and their generated prerequisites. Each
named file needs a match. The command records the exact Windows outputs in
`objects.json` and checks them against the requested commit and files.
This step checks compilation only. Use a focused filter for behavior or
build the executable when linkage matters. A filter already builds its
own test target, so pick the one check that answers the question.

Use a new path for `--out`. Each result records the checkout, slot, queue wait,
build time, test time and, when built, the identity reported by z3ed. The Mac
checks the commit and every expected JUnit file before reporting success.

For Medical Mechanica on the LAN, set `MM_HOSTS=mm-lan`. Each host has
its own lock, clone, cache and worktrees. The script prints which host
accepted the job.

Exit codes: `0` pass, `1` test failures (or every test skipped), `2` configure
or build failure, `3` setup/usage/SSH error or build-lock timeout. A cold first build of a preset can take several minutes.
Allow for this when setting the command timeout.

`--oos-rom` copies the selected ROM directly to the private remote job directory
as `test-rom.sfc`, sets `YAZE_TEST_ROM_OOS` for that job, and records its SHA-256
in `out/oos-rom.json`. The runner checks the copied bytes before compilation
and checks they remain unchanged after testing. It does not edit the source ROM
or stage a playtest. ROM fixtures and their evidence are retained under the
existing protected-data policy.

## How it works

1. `ssh` lists the PC's refs; the Mac bundles only the missing commits.
2. `scp` uploads `mm-build.ps1`, `job.txt` and the bundle to
   `%USERPROFILE%\src\yaze-remote\jobs\<id>\`.
3. PowerShell takes the build lock, fetches the commit as
   `refs/mm/commits/<sha>` and reuses a detached checkout under
   `%USERPROFILE%\src\yw` for the preset and configuration. The worker verifies
   its owning repository, recorded HEAD, submodules and untracked files. If
   these checks fail the checkout stays in place for inspection. Otherwise it
   updates from local mirrors and builds incrementally. A changed revision
   refreshes the CMake version stamp.
4. `scp` copies the results back. The Mac counts editor, core and CLI results
   together. An unexpected checkout or missing report fails the job.

Details:

- **Queue.** New clients take turns in ticket order per machine. The first
  waiter grabs `build.lock` when the previous sync, build and tests finish.
  Earlier waiters and the current owner appear while a job waits. Windows
  releases ticket and lock handles on process exit. A lock timeout writes
  `failure.txt` before checkout. Use `MM_LOCK_WAIT_MIN=0` to try once, or leave
  the default 120 minutes for a busy host. Older clients still share the lock
  but cannot see queued tickets. Use the shared launcher across checkouts.
- **Caches.** ccache (`yaze-remote\ccache`, base dir `%USERPROFILE%\src\yw`,
  `hash_dir` off) is shared by all worktrees, and CPM sources (gRPC etc.) are
  shared in `yaze-remote\cpm`, so a new branch recompiles mostly from cache.
  The CPM cache stays outside base_dir to keep Ninja's include paths short.
  The runner keeps C++23, embedded debug information and no precompiled
  headers. The CMake project hook passes the dialect through `-Xclang=-std=`
  so ccache can parse the command. Check hits, misses and `unsupported_options`
  in the receipt. Unsupported options bypass the cache entirely.
- **Load.** The build runs at BelowNormal priority. Parallelism defaults to the
  core count capped by free RAM (about 1.2 GB per job); override with `--jobs`.
- **Test isolation.** Tests run with `YAZE_USER_DOCUMENTS_DIR`,
  `YAZE_APP_DATA_DIR`, `TEMP` and `TMP` pointing into the job dir.
  `test/yaze_test.cc` then gives each test process its own documents and
  app-data dirs under `TEMP`, replacing the inherited two, so parallel ctest
  shards never share settings files or native-save publication locks.
- **Cleanup.** Remote worktrees and job directories are retained. They may
  contain sources, ROMs, profiles or pending test evidence, so age and a cache
  limit cannot authorize removal. Cleanup needs a separate owner review and
  the inventory/capture/restore/freshness preservation gate. The runner removes
  its own lock-owner marker on exit. `--clean` reconfigures the preset and
  uses CMake's `--clean-first` for registered build outputs.

## Configuration

| Variable | Default | Meaning |
|----------|---------|---------|
| `MM_HOST` | unset | SSH alias of one PC to use (key auth, default shell `cmd`); disables fallback |
| `MM_HOSTS` | `mm` | Boxes tried in order when `MM_HOST` is unset: the first ready box with a free build lock runs the job; if all are busy, it waits on the first reachable one |
| `MM_REMOTE_ROOT` | `src/yaze-remote` | Runner dir, relative to the remote home |
| `MM_MAX_WORKTREES` | `8` | Legacy job parameter, accepted for compatibility; automatic worktree/job removal is disabled |
| `MM_LOCK_WAIT_MIN` | `120` | Minutes to wait for the build lock |

The PC-side clone (`%USERPROFILE%\src\yaze`) and worktree root
(`%USERPROFILE%\src\yw`) are fixed in `mm-build.ps1`.

## One-time setup on the PC (user scope, no admin)

Needs: Git for Windows, CMake, PowerShell 7 (`pwsh`), Visual Studio 2022 with
the C++ x64 toolset and "C++ Clang tools for Windows" (clang-cl). Then put
portable tools under the runner dir, `%USERPROFILE%\src\yaze-remote\tools`:

| Tool | Source | Install to |
|------|--------|------------|
| Ninja 1.13.2 | `https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip` | `yaze-remote\tools\ninja\ninja.exe` |
| ccache 4.14.1 | `https://github.com/ccache/ccache/releases/download/v4.14.1/ccache-4.14.1-windows-x86_64.zip` | `yaze-remote\tools\ccache\ccache.exe` |

Do not keep `%USERPROFILE%\tools\ninja` and `%USERPROFILE%\tools\ccache`.
Runners older than `f84273944` delete least-recently-used worktrees and job
dirs older than two days after each build, and stale checkouts still upload
them. They look for tools only in `%USERPROFILE%\tools`, so without it they
stop with exit 3 before syncing. Current runners fall back to the old location
with a warning until the tools are moved. Run `mm-test.sh` from a checkout
that includes the current runner; older helpers report the box as unprepared.

The yaze clone is created on first use from the Mac checkout's `origin` URL
(HTTPS only). Submodule mirrors (`yaze-remote\mods`) are created on first use.

## Limits

- Windows only exercises the Windows build. macOS app, iOS and Mesen work
  still need the Mac.
- `--filter` accepts `[A-Za-z0-9_*?:./-]` only (it crosses `cmd.exe`).
- `--gtest-args` accepts `[A-Za-z0-9_=,.:/ -]` only, is split on whitespace and
  appended verbatim to a direct `yaze_test_unit` invocation. It implies filter
  mode; without `--filter` too, no `--gtest_filter` is passed, so gtest's own
  default (`*`) runs every test in the binary as a single process — needed to
  reproduce a failure that only shows up when other tests share the process
  (e.g. `--gtest_shuffle --gtest_random_seed=N`), since ctest's per-fixture
  shards never do that.
- The branch name or `rev-<sha>` identifies local evidence. Remote jobs
  share `mm-<preset>-<config>` in lowercase. To reuse a previously verified
  worker, put its existing slot name in
  `yaze-remote\slots\<preset>-<config>.txt`. The name must match its stamp
  under `yaze-remote\stamps`. A stale or missing stamp stops reuse.
- Keep a single owner for a submitted revision and target set. Report the
  commit, selected suites, failures and fixture skips. Windows results are
  portable test evidence. The Mac owner verifies the signed app, native
  window behavior and deployment separately.
