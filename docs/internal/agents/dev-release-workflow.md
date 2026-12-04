# Dev & Release Workflow

- **Local build/test/sync:** `scripts/dev/local-workflow.sh {all|build|test|sync|status|hooks|release-check}` or incremental `scripts/agent_build.sh <targets>` (run `--help` for build-mode/job/cache flags).
- **Channel installs:** see [operating-rules.md](operating-rules.md) §3 (`scripts/install-nightly-local.sh`, `scripts/promote-channel-local.sh`). Diagnostics: `scripts/z3ed --doctor`, `scripts/yaze --doctor`.
- **Git hooks:** `scripts/install-git-hooks.sh install` (`scripts/pre-commit.sh` runs formatting, shell/python syntax, build-parallelism policy, version check, UI/UX lint, core naming, and C++ hygiene; `scripts/pre-push.sh` runs fast unit smoke tests).
- **Versioning:** `VERSION` is source of truth; update `docs/CHANGELOG.md` and `docs/public/reference/changelog.md` in release PRs (`scripts/dev/release-version-check.sh --staged`).
- **Experimental release candidates:** keep `VERSION` numeric (e.g. `0.8.0`), run the Release workflow with `v0.8.0-experimental.1` and `publish=false` first, add an exact `## v0.8.0-experimental.1` section in `docs/public/release-notes.md`, and qualify create/open -> edit -> undo/redo -> save -> reopen on disposable copies before publishing.
- **Release contract checks:**
  ```bash
  python3 scripts/release/test-release-contracts.py
  python3 scripts/dev/test_oracle_smoke_workflow_contract.py
  ```
