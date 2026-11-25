#ifndef YAZE_APP_TESTING_UI_SNAPSHOT_TESTS_H_
#define YAZE_APP_TESTING_UI_SNAPSHOT_TESTS_H_

struct ImGuiTestEngine;

namespace yaze::test {

// When YAZE_UI_SNAPSHOT_PLAN names a plan file (see ui_snapshot_plan.h),
// queues one test that walks the plan, writes the captures and result.json,
// then quits. Without the variable this registers nothing. Driven by
// scripts/agents/ui_snapshot.py against a hidden --service instance.
void RegisterUiSnapshotTest(ImGuiTestEngine* engine);

}  // namespace yaze::test

#endif  // YAZE_APP_TESTING_UI_SNAPSHOT_TESTS_H_
