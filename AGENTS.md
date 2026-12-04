# AGENTS.md

Scope: every agent working on `yaze` or `z3ed`. Full policy: [`docs/internal/agents/operating-rules.md`](docs/internal/agents/operating-rules.md).

## Isolation & Approvals
- Work in your own git worktree on an `<agent>/*` branch; never edit or build in the shared checkout `~/src/hobby/yaze`.
- Land changes by PR after CI passes. Merges, public GitHub replies/closures, and releases require scawful's OK.
- Never launch a native GUI window on scawful's macOS Space, touch his running yaze instance, or launch native GUI tests while Mesen `oos-rc-play` is running. Prefer unit/integration/hidden tests; quit any owned window before finishing.

## Build & Test
- Preflight & incremental build: `scripts/agent_build.sh --preflight <targets>` then `scripts/agent_build.sh <targets>` (reuse shared slots via `YAZE_BUILD_DIR=~/src/hobby/yaze-builds/slot-{1,2}`; never take `/tmp/oos-heavy.lock`).
- Full stable suite: `ctest --preset mac-ai`. Single test: `build/presets/mac-ai/bin/Debug/yaze_test_unit --gtest_filter='Suite.Case'`.
- Windows verification: `scripts/remote/mm-test.sh <branch>` (SSH box `mm`, background).
- Linux cloud / ROM-less sessions: `scripts/cloud/bootstrap.sh [configure build test]` (see [`docs/internal/agents/cloud-agents.md`](docs/internal/agents/cloud-agents.md)).

## Enforced Repo Contracts (Run Before Committing)
- **Core Zero-Leak Naming (`scripts/audit_core_naming.py`):** no new `Lyra*`, `Oracle*`, `OOS*`, or `kOracle*` files, types, constants, or comments in `src/zelda3/`, `src/rom/`, or `src/core/`. Name the generic capability (`SpecialOverworld*`, `ExpandedOverworld*`, `HackManifest*`).
- **Editor UI & Panel Admission (`scripts/dev/editor-guardrails.sh`, `scripts/audit_panel_policies.py`):** place new editor UI under `src/app/editor/<domain>/ui/<feature>/<feature>_view.{h,cc}` (no new `panels/` or `*_panel.{h,cc}`), avoid `dynamic_cast<*Editor*>`, override `WindowContent::GetPresentationPolicy()` (e.g. `EmbeddedTool().WithHost(...)`, `Diagnostic().WithHost(...)`, `OptionalPopOut()`), and avoid legacy ImGui 1.93 APIs (`ImGui::Columns`, bool `BeginChild`, `FontGlobalScale`).
- **C++ & Windows Hygiene (`scripts/audit_cpp_hygiene.py`):** no `#include` inside namespaces, no unguarded POSIX headers (`<unistd.h>`, etc. — use `std::filesystem` or `#ifndef _WIN32`), no new ROM/editor includes in `src/app/gui/canvas/*.h`.
- **CMake & Test Registration (`scripts/build_cleaner.py --dry-run --cmake-only`, `scripts/audit_test_registration.py`):** register new `.cc` files in their `*_library.cmake` / `cli_core.cmake` and new unit tests in `test/CMakeLists.txt`.

## References
- Coordination: `scripts/agents/coord task-{add,claim,heartbeat,handoff,complete,list}`.
- Editor capability baseline: [`docs/internal/plans/editor-capability-parity-plan.md`](docs/internal/plans/editor-capability-parity-plan.md).
- Release workflow: [`docs/internal/agents/dev-release-workflow.md`](docs/internal/agents/dev-release-workflow.md).
- ROM write safety: [`docs/internal/agents/rom-safety-guardrails.md`](docs/internal/agents/rom-safety-guardrails.md).
