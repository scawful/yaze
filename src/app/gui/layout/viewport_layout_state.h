#ifndef YAZE_APP_GUI_LAYOUT_VIEWPORT_LAYOUT_STATE_H_
#define YAZE_APP_GUI_LAYOUT_VIEWPORT_LAYOUT_STATE_H_

#include <chrono>

#include "imgui/imgui.h"

namespace yaze::gui {

enum class SizeClass {
  kCompact,
  kMedium,
  kExpanded,
};

enum class HeightClass {
  kShort,
  kRegular,
};

enum class Orientation {
  kPortrait,
  kLandscape,
};

enum class InputMode {
  kPointer,
  kTouch,
  kHybrid,
};

enum class ResizePhase {
  kIdle,
  kResizing,
  kSettled,
};

struct ViewportLayoutThresholds {
  static constexpr float kCompactEnterWidth = 620.0f;
  static constexpr float kCompactExitWidth = 648.0f;
  static constexpr float kMediumEnterWidth = 1024.0f;
  static constexpr float kExpandedDropWidth = 1000.0f;
  static constexpr float kMediumExitWidth = 1056.0f;
  static constexpr float kShortEnterHeight = 600.0f;
  static constexpr float kShortExitHeight = 624.0f;
  static constexpr float kPortraitAspectRatio = 1.05f;
  static constexpr float kGeometryEpsilon = 0.5f;
  static constexpr int kDefaultResizeSettleMs = 150;
};

struct ViewportLayoutInput {
  ImVec2 work_size = ImVec2(0.0f, 0.0f);
  ImVec2 work_pos = ImVec2(0.0f, 0.0f);
  float font_size = 13.0f;
  float ui_scale = 1.0f;
  bool resize_event_pending = false;
  ImGuiMouseSource mouse_source = ImGuiMouseSource_Mouse;
  bool pointer_active = false;
  bool touch_active = false;
  bool touch_screen_capability = false;
  bool tiling_wm_mode = false;
  std::chrono::milliseconds resize_settle_delay{
      ViewportLayoutThresholds::kDefaultResizeSettleMs};
};

struct ViewportLayoutState {
  SizeClass size_class = SizeClass::kExpanded;
  SizeClass previous_size_class = SizeClass::kExpanded;
  HeightClass height_class = HeightClass::kRegular;
  Orientation orientation = Orientation::kLandscape;
  InputMode input_mode = InputMode::kPointer;
  ResizePhase resize_phase = ResizePhase::kIdle;
  ImVec2 work_size = ImVec2(1280.0f, 720.0f);
  ImVec2 work_pos = ImVec2(0.0f, 0.0f);
  float font_size = 13.0f;
  float ui_scale = 1.0f;
  bool size_class_changed = false;
  bool tiling_wm_mode = false;

  [[nodiscard]] float EffectiveScale() const {
    return ui_scale > 0.01f ? ui_scale : 1.0f;
  }
  [[nodiscard]] float LogicalWidth() const {
    return work_size.x / EffectiveScale();
  }
  [[nodiscard]] float LogicalHeight() const {
    return work_size.y / EffectiveScale();
  }

  [[nodiscard]] bool IsCompact() const {
    return size_class == SizeClass::kCompact;
  }
  [[nodiscard]] bool IsMedium() const {
    return size_class == SizeClass::kMedium;
  }
  [[nodiscard]] bool IsExpanded() const {
    return size_class == SizeClass::kExpanded;
  }
  [[nodiscard]] bool IsShort() const {
    return height_class == HeightClass::kShort;
  }
  [[nodiscard]] bool IsPortrait() const {
    return orientation == Orientation::kPortrait;
  }
  [[nodiscard]] bool IsResizing() const {
    return resize_phase == ResizePhase::kResizing;
  }
  [[nodiscard]] bool ShouldSuspendIniWrites() const {
    return size_class != SizeClass::kExpanded ||
           resize_phase == ResizePhase::kResizing;
  }
  [[nodiscard]] bool ShouldPreferTouchMetrics() const {
    return input_mode == InputMode::kTouch || input_mode == InputMode::kHybrid;
  }
};

class ViewportLayoutController {
 public:
  ViewportLayoutController();

  void Reset();

  const ViewportLayoutState& Update(const ViewportLayoutInput& input,
                                    std::chrono::steady_clock::time_point now =
                                        std::chrono::steady_clock::now());

  const ViewportLayoutState& UpdateFromImGui(
      bool resize_event_pending = false,
      std::chrono::steady_clock::time_point now =
          std::chrono::steady_clock::now());

  void SetTilingWmMode(bool enabled);
  [[nodiscard]] bool tiling_wm_mode() const { return tiling_wm_mode_; }
  [[nodiscard]] const ViewportLayoutState& state() const { return state_; }

 private:
  [[nodiscard]] SizeClass ClassifyWidth(float width) const;
  [[nodiscard]] HeightClass ClassifyHeight(float height) const;
  [[nodiscard]] InputMode ClassifyInput(const ViewportLayoutInput& input);
  [[nodiscard]] ResizePhase AdvanceResizePhase(
      const ViewportLayoutInput& input,
      std::chrono::steady_clock::time_point now);

  bool initialized_ = false;
  bool tiling_wm_mode_ = false;
  bool tiling_wm_override_set_ = false;
  bool saw_touch_ = false;
  bool saw_pointer_ = false;
  ImVec2 last_work_size_ = ImVec2(0.0f, 0.0f);
  std::chrono::steady_clock::time_point last_resize_activity_{};
  ViewportLayoutState state_;
};

// Frame-scoped snapshot published by Controller::OnLoad() (or tests).
const ViewportLayoutState& GetCurrentViewportLayoutState();
void SetCurrentViewportLayoutState(const ViewportLayoutState& state);
void ResetCurrentViewportLayoutState();
bool IsViewportLayoutOverrideActive();
bool HasPublishedViewportLayoutState();
ViewportLayoutState ResolveActiveViewportLayoutState(
    const ImVec2& fallback_work_size, float fallback_font_size = 13.0f);

class ScopedViewportLayoutOverride {
 public:
  explicit ScopedViewportLayoutOverride(const ViewportLayoutState& state);
  ~ScopedViewportLayoutOverride();

  ScopedViewportLayoutOverride(const ScopedViewportLayoutOverride&) = delete;
  ScopedViewportLayoutOverride& operator=(const ScopedViewportLayoutOverride&) =
      delete;

 private:
  ViewportLayoutState previous_;
  bool had_override_ = false;
};

}  // namespace yaze::gui

#endif  // YAZE_APP_GUI_LAYOUT_VIEWPORT_LAYOUT_STATE_H_
