#ifndef YAZE_APP_TESTING_UI_SNAPSHOT_TESTS_H_
#define YAZE_APP_TESTING_UI_SNAPSHOT_TESTS_H_

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

struct ImGuiTestEngine;

namespace yaze::test {

// Only the hidden snapshot plan enables this observer. All calls, including
// activation and collection, run on the UI thread. Emit a sample only when
// the canvas actually submitted the requested preview and the renderer
// presented that frame. Count superseded requests separately.
class UiPreviewTiming {
 public:
  struct Sample {
    std::string surface;
    int choice;
    int64_t elapsed_us;
  };
  struct Results {
    std::vector<Sample> samples;
    int skipped = 0;
  };
  static void Start() {
    results_ = {};
    target_ = nullptr;
    on_present_ = {};
    enabled_ = true;
  }
  static void OnPresentedFrame(std::function<void()> callback) {
    if (enabled_)
      on_present_ = std::move(callback);
  }
  static void Begin(const char* surface, const void* target, int choice) {
    if (!enabled_ || !target)
      return;
    if (target_)
      ++results_.skipped;
    start_ = Clock::now();
    surface_ = surface;
    target_ = target;
    choice_ = choice;
    drawn_ = false;
  }
  static void Drawn(const void* target, int choice) {
    if (enabled_ && target_ && target == target_ && choice == choice_)
      drawn_ = true;
  }
  static void AfterPresent() {
    if (enabled_ && on_present_)
      on_present_();
    if (!enabled_ || !target_ || !drawn_)
      return;
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
        Clock::now() - start_);
    results_.samples.push_back({surface_, choice_, us.count()});
    target_ = nullptr;
  }
  static Results Stop() {
    enabled_ = false;
    on_present_ = {};
    if (target_)
      ++results_.skipped;
    target_ = nullptr;
    return std::move(results_);
  }

 private:
  using Clock = std::chrono::steady_clock;
  static inline bool enabled_ = false;
  static inline std::function<void()> on_present_;
  static inline const void* target_ = nullptr;
  static inline bool drawn_ = false;
  static inline std::string surface_;
  static inline int choice_;
  static inline Clock::time_point start_;
  static Results results_;
};

inline UiPreviewTiming::Results UiPreviewTiming::results_{};

// When YAZE_UI_SNAPSHOT_PLAN names a plan file (see ui_snapshot_plan.h),
// queues one test that walks the plan, writes the captures and result.json,
// then quits. Without the variable this registers nothing. Driven by
// scripts/agents/ui_snapshot.py against a hidden --service instance.
void RegisterUiSnapshotTest(ImGuiTestEngine* engine);

}  // namespace yaze::test

#endif  // YAZE_APP_TESTING_UI_SNAPSHOT_TESTS_H_
