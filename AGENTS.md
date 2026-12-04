# AGENTS.md

- Work in your own git worktree; never modify `~/src/hobby/yaze` or run `git push` without approval.
- Never open native GUI windows on scawful's active macOS Space or while `oos-rc-play` runs; prefer unit/headless tests.
- Build: `scripts/agent_build.sh --preflight <targets>` then `scripts/agent_build.sh <targets>`.
- Tests: `ctest --preset mac-ai` or `build/presets/mac-ai/bin/Debug/yaze_test_unit --gtest_filter='Suite.Case'`.
- Before finishing: `scripts/agent_check.sh` (all repo contract gates on uncommitted changes).
