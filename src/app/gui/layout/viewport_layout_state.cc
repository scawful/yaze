#include "app/gui/layout/viewport_layout_state.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>

#include "app/gui/core/touch_input.h"
#include "app/gui/core/ui_config.h"

namespace yaze::gui {

namespace {

bool ParseEnvBool(const char* name) {
  const char* raw = std::getenv(name);
  if (raw == nullptr || raw[0] == '\0') {
    return false;
  }
  std::string lower;
  for (const char* p = raw; *p != '\0'; ++p) {
    lower.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
  }
  return lower == "1" || lower == "true" || lower == "yes" || lower == "on";
}

struct GlobalViewportStateHolder {
  ViewportLayoutState state;
  bool active_override = false;
  bool published = false;
};

GlobalViewportStateHolder& GetGlobalStateHolder() {
  static GlobalViewportStateHolder holder;
  return holder;
}

}  // namespace

ViewportLayoutController::ViewportLayoutController()
    : tiling_wm_mode_(ParseEnvBool("YAZE_TILING_WM")) {}

void ViewportLayoutController::Reset() {
  initialized_ = false;
  saw_touch_ = false;
  saw_pointer_ = false;
  last_work_size_ = ImVec2(0.0f, 0.0f);
  last_resize_activity_ = {};
  state_ = ViewportLayoutState{};
  state_.tiling_wm_mode = tiling_wm_mode_;
}

void ViewportLayoutController::SetTilingWmMode(bool enabled) {
  tiling_wm_mode_ = enabled;
  tiling_wm_override_set_ = true;
  state_.tiling_wm_mode = enabled;
}

const ViewportLayoutState& ViewportLayoutController::Update(
    const ViewportLayoutInput& input,
    std::chrono::steady_clock::time_point now) {
  const bool valid_geometry =
      input.work_size.x > 0.0f && input.work_size.y > 0.0f;

  // Keep layout classification stable while minimized / zero-sized.
  if (!valid_geometry) {
    state_.size_class_changed = false;
    state_.input_mode = ClassifyInput(input);
    state_.tiling_wm_mode = tiling_wm_override_set_
                                ? tiling_wm_mode_
                                : (tiling_wm_mode_ || input.tiling_wm_mode);
    if (input.resize_event_pending) {
      state_.resize_phase = ResizePhase::kResizing;
      last_resize_activity_ = now;
    }
    return state_;
  }

  const float ui_scale =
      (input.ui_scale > 0.01f && std::isfinite(input.ui_scale)) ? input.ui_scale
                                                                : 1.0f;
  const float logical_width = input.work_size.x / ui_scale;
  const float logical_height = input.work_size.y / ui_scale;

  const SizeClass prev_class =
      initialized_ ? state_.size_class : ClassifyWidth(logical_width);
  const SizeClass next_class = ClassifyWidth(logical_width);
  const HeightClass next_height = ClassifyHeight(logical_height);
  const Orientation next_orientation =
      (input.work_size.y >
       input.work_size.x * ViewportLayoutThresholds::kPortraitAspectRatio)
          ? Orientation::kPortrait
          : Orientation::kLandscape;
  const InputMode next_input = ClassifyInput(input);
  const ResizePhase next_phase = AdvanceResizePhase(input, now);

  state_.previous_size_class = prev_class;
  state_.size_class = next_class;
  state_.height_class = next_height;
  state_.orientation = next_orientation;
  state_.input_mode = next_input;
  state_.resize_phase = next_phase;
  state_.work_size = input.work_size;
  state_.work_pos = input.work_pos;
  state_.font_size = input.font_size > 0.0f ? input.font_size : 13.0f;
  state_.ui_scale = ui_scale;
  state_.size_class_changed = initialized_ && (prev_class != next_class);
  state_.tiling_wm_mode = tiling_wm_override_set_
                              ? tiling_wm_mode_
                              : (tiling_wm_mode_ || input.tiling_wm_mode);

  initialized_ = true;
  return state_;
}

const ViewportLayoutState& ViewportLayoutController::UpdateFromImGui(
    bool resize_event_pending, std::chrono::steady_clock::time_point now) {
  ViewportLayoutInput input;
  input.resize_event_pending = resize_event_pending;
  input.tiling_wm_mode = tiling_wm_mode_;

  if (ImGui::GetCurrentContext() != nullptr) {
    const ImGuiIO& io = ImGui::GetIO();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (viewport != nullptr && viewport->WorkSize.x > 0.0f &&
        viewport->WorkSize.y > 0.0f) {
      input.work_size = viewport->WorkSize;
      input.work_pos = viewport->WorkPos;
    } else {
      input.work_size = io.DisplaySize;
      input.work_pos = ImVec2(0.0f, 0.0f);
    }

    const float font_size = ImGui::GetFontSize();
    input.font_size = font_size > 0.0f ? font_size : 13.0f;
    input.ui_scale = GetEffectiveUiScale();
    input.mouse_source = io.MouseSource;
    input.touch_screen_capability =
        ((io.ConfigFlags & ImGuiConfigFlags_IsTouchScreen) != 0) ||
        TouchInput::IsTouchMode();

    const bool has_pointer_motion =
        std::fabs(io.MouseDelta.x) > 0.1f ||
        std::fabs(io.MouseDelta.y) > 0.1f || io.MouseDown[0] ||
        io.MouseDown[1] || io.MouseDown[2] ||
        std::fabs(io.MouseWheel) > 0.01f || std::fabs(io.MouseWheelH) > 0.01f;

    input.touch_active =
        TouchInput::IsTouchActive() ||
        (io.MouseSource == ImGuiMouseSource_TouchScreen && has_pointer_motion);
    input.pointer_active = (io.MouseSource == ImGuiMouseSource_Mouse ||
                            io.MouseSource == ImGuiMouseSource_Pen) &&
                           has_pointer_motion;
  } else {
    input.work_size = ImVec2(1280.0f, 720.0f);
    input.font_size = 13.0f;
  }

  return Update(input, now);
}

SizeClass ViewportLayoutController::ClassifyWidth(float width) const {
  if (!initialized_) {
    if (width < ViewportLayoutThresholds::kCompactEnterWidth) {
      return SizeClass::kCompact;
    }
    if (width < ViewportLayoutThresholds::kMediumEnterWidth) {
      return SizeClass::kMedium;
    }
    return SizeClass::kExpanded;
  }

  switch (state_.size_class) {
    case SizeClass::kCompact:
      if (width >= ViewportLayoutThresholds::kMediumExitWidth) {
        return SizeClass::kExpanded;
      }
      if (width >= ViewportLayoutThresholds::kCompactExitWidth) {
        return SizeClass::kMedium;
      }
      return SizeClass::kCompact;

    case SizeClass::kMedium:
      if (width < ViewportLayoutThresholds::kCompactEnterWidth) {
        return SizeClass::kCompact;
      }
      if (width >= ViewportLayoutThresholds::kMediumExitWidth) {
        return SizeClass::kExpanded;
      }
      return SizeClass::kMedium;

    case SizeClass::kExpanded:
      if (width < ViewportLayoutThresholds::kCompactEnterWidth) {
        return SizeClass::kCompact;
      }
      if (width < ViewportLayoutThresholds::kExpandedDropWidth) {
        return SizeClass::kMedium;
      }
      return SizeClass::kExpanded;
  }
  return SizeClass::kExpanded;
}

HeightClass ViewportLayoutController::ClassifyHeight(float height) const {
  if (!initialized_) {
    return height < ViewportLayoutThresholds::kShortEnterHeight
               ? HeightClass::kShort
               : HeightClass::kRegular;
  }
  if (state_.height_class == HeightClass::kShort) {
    return height >= ViewportLayoutThresholds::kShortExitHeight
               ? HeightClass::kRegular
               : HeightClass::kShort;
  }
  return height < ViewportLayoutThresholds::kShortEnterHeight
             ? HeightClass::kShort
             : HeightClass::kRegular;
}

InputMode ViewportLayoutController::ClassifyInput(
    const ViewportLayoutInput& input) {
  if (input.touch_active ||
      input.mouse_source == ImGuiMouseSource_TouchScreen) {
    saw_touch_ = true;
  }
  if (input.pointer_active) {
    saw_pointer_ = true;
  }

  if (saw_touch_ && saw_pointer_) {
    return InputMode::kHybrid;
  }
  if (saw_touch_ || (input.touch_screen_capability && !saw_pointer_)) {
    return InputMode::kTouch;
  }
  return InputMode::kPointer;
}

ResizePhase ViewportLayoutController::AdvanceResizePhase(
    const ViewportLayoutInput& input,
    std::chrono::steady_clock::time_point now) {
  if (!initialized_) {
    last_work_size_ = input.work_size;
    if (input.resize_event_pending) {
      last_resize_activity_ = now;
      return ResizePhase::kResizing;
    }
    return ResizePhase::kIdle;
  }

  const bool geometry_changed =
      std::fabs(input.work_size.x - last_work_size_.x) >
          ViewportLayoutThresholds::kGeometryEpsilon ||
      std::fabs(input.work_size.y - last_work_size_.y) >
          ViewportLayoutThresholds::kGeometryEpsilon;

  if (geometry_changed || input.resize_event_pending) {
    last_work_size_ = input.work_size;
    last_resize_activity_ = now;
    return ResizePhase::kResizing;
  }

  if (state_.resize_phase == ResizePhase::kResizing) {
    if ((now - last_resize_activity_) >= input.resize_settle_delay) {
      return ResizePhase::kSettled;
    }
    return ResizePhase::kResizing;
  }

  if (state_.resize_phase == ResizePhase::kSettled) {
    return ResizePhase::kIdle;
  }

  return ResizePhase::kIdle;
}

const ViewportLayoutState& GetCurrentViewportLayoutState() {
  return GetGlobalStateHolder().state;
}

void SetCurrentViewportLayoutState(const ViewportLayoutState& state) {
  auto& holder = GetGlobalStateHolder();
  if (holder.active_override) {
    return;
  }
  holder.state = state;
  holder.published = true;
}

void ResetCurrentViewportLayoutState() {
  auto& holder = GetGlobalStateHolder();
  holder.state = ViewportLayoutState{};
  holder.active_override = false;
  holder.published = false;
}

bool IsViewportLayoutOverrideActive() {
  return GetGlobalStateHolder().active_override;
}

bool HasPublishedViewportLayoutState() {
  return GetGlobalStateHolder().published;
}

ViewportLayoutState ResolveActiveViewportLayoutState(
    const ImVec2& fallback_work_size, float fallback_font_size) {
  const auto& holder = GetGlobalStateHolder();
  if (holder.active_override) {
    return holder.state;
  }
  if (holder.published &&
      (fallback_work_size.x <= 0.0f ||
       std::fabs(holder.state.work_size.x - fallback_work_size.x) <= 1.0f)) {
    return holder.state;
  }
  ViewportLayoutController transient;
  ViewportLayoutInput input;
  input.work_size = fallback_work_size.x > 0.0f && fallback_work_size.y > 0.0f
                        ? fallback_work_size
                        : ImVec2(1280.0f, 720.0f);
  input.font_size = fallback_font_size > 0.0f ? fallback_font_size : 13.0f;
  input.ui_scale =
      ImGui::GetCurrentContext() != nullptr ? GetEffectiveUiScale() : 1.0f;
  input.tiling_wm_mode = holder.state.tiling_wm_mode;
  return transient.Update(input);
}

ScopedViewportLayoutOverride::ScopedViewportLayoutOverride(
    const ViewportLayoutState& state)
    : previous_(GetGlobalStateHolder().state),
      had_override_(GetGlobalStateHolder().active_override) {
  GetGlobalStateHolder().state = state;
  GetGlobalStateHolder().active_override = true;
}

ScopedViewportLayoutOverride::~ScopedViewportLayoutOverride() {
  GetGlobalStateHolder().state = previous_;
  GetGlobalStateHolder().active_override = had_override_;
}

}  // namespace yaze::gui
