#include "app/gui/layout/viewport_layout_state.h"

#include <chrono>

#include "app/gui/core/ui_config.h"
#include "gtest/gtest.h"

namespace yaze::gui {
namespace {

using namespace std::chrono_literals;

TEST(ViewportLayoutStateTest, ClassifiesCanonicalBreakpoints) {
  ViewportLayoutController controller;
  const auto t0 = std::chrono::steady_clock::now();

  // 320pt iPad Slide Over
  ViewportLayoutInput slide_over;
  slide_over.work_size = ImVec2(320.0f, 568.0f);
  slide_over.touch_screen_capability = true;
  const auto slide_state = controller.Update(slide_over, t0);
  EXPECT_EQ(slide_state.size_class, SizeClass::kCompact);
  EXPECT_EQ(slide_state.height_class, HeightClass::kShort);
  EXPECT_EQ(slide_state.orientation, Orientation::kPortrait);
  EXPECT_EQ(slide_state.input_mode, InputMode::kTouch);
  EXPECT_TRUE(slide_state.ShouldSuspendIniWrites());

  // 480px yabai 1/3 tile
  controller.Reset();
  ViewportLayoutInput yabai_third;
  yabai_third.work_size = ImVec2(480.0f, 900.0f);
  const auto third_state = controller.Update(yabai_third, t0);
  EXPECT_EQ(third_state.size_class, SizeClass::kCompact);
  EXPECT_EQ(third_state.height_class, HeightClass::kRegular);
  EXPECT_EQ(third_state.orientation, Orientation::kPortrait);
  EXPECT_EQ(third_state.input_mode, InputMode::kPointer);
  EXPECT_TRUE(third_state.ShouldSuspendIniWrites());

  // 720px half-tile
  controller.Reset();
  ViewportLayoutInput half_tile;
  half_tile.work_size = ImVec2(720.0f, 900.0f);
  const auto half_state = controller.Update(half_tile, t0);
  EXPECT_EQ(half_state.size_class, SizeClass::kMedium);
  EXPECT_EQ(half_state.height_class, HeightClass::kRegular);
  EXPECT_TRUE(half_state.ShouldSuspendIniWrites());

  // 1440px desktop
  controller.Reset();
  ViewportLayoutInput desktop;
  desktop.work_size = ImVec2(1440.0f, 900.0f);
  const auto desktop_state = controller.Update(desktop, t0);
  EXPECT_EQ(desktop_state.size_class, SizeClass::kExpanded);
  EXPECT_EQ(desktop_state.height_class, HeightClass::kRegular);
  EXPECT_EQ(desktop_state.orientation, Orientation::kLandscape);
  EXPECT_FALSE(desktop_state.ShouldSuspendIniWrites());
}

TEST(ViewportLayoutStateTest, SizeClassHysteresisPreventsBoundaryOscillation) {
  ViewportLayoutController controller;
  const auto t0 = std::chrono::steady_clock::now();

  ViewportLayoutInput input;
  input.work_size = ImVec2(1440.0f, 900.0f);
  EXPECT_EQ(controller.Update(input, t0).size_class, SizeClass::kExpanded);

  // Within +/-24pt hysteresis band around 1024 (< 1000 drops to kMedium).
  input.work_size.x = 1010.0f;
  EXPECT_EQ(controller.Update(input, t0 + 10ms).size_class,
            SizeClass::kExpanded);

  input.work_size.x = 999.0f;
  EXPECT_EQ(controller.Update(input, t0 + 20ms).size_class, SizeClass::kMedium);

  // Stay kMedium until crossing exit threshold >= 1056pt.
  input.work_size.x = 1040.0f;
  EXPECT_EQ(controller.Update(input, t0 + 30ms).size_class, SizeClass::kMedium);

  input.work_size.x = 1056.0f;
  EXPECT_EQ(controller.Update(input, t0 + 40ms).size_class,
            SizeClass::kExpanded);

  // Compact band: < 620pt enter, >= 648pt exit.
  input.work_size.x = 619.0f;
  EXPECT_EQ(controller.Update(input, t0 + 50ms).size_class,
            SizeClass::kCompact);

  input.work_size.x = 640.0f;
  EXPECT_EQ(controller.Update(input, t0 + 60ms).size_class,
            SizeClass::kCompact);

  input.work_size.x = 648.0f;
  EXPECT_EQ(controller.Update(input, t0 + 70ms).size_class, SizeClass::kMedium);

  input.work_size.x = 625.0f;
  EXPECT_EQ(controller.Update(input, t0 + 80ms).size_class, SizeClass::kMedium);
}

TEST(ViewportLayoutStateTest, HeightClassShortHysteresis) {
  ViewportLayoutController controller;
  const auto t0 = std::chrono::steady_clock::now();

  ViewportLayoutInput input;
  input.work_size = ImVec2(1280.0f, 720.0f);
  EXPECT_EQ(controller.Update(input, t0).height_class, HeightClass::kRegular);

  input.work_size.y = 590.0f;
  EXPECT_EQ(controller.Update(input, t0 + 10ms).height_class,
            HeightClass::kShort);

  input.work_size.y = 615.0f;
  EXPECT_EQ(controller.Update(input, t0 + 20ms).height_class,
            HeightClass::kShort);

  input.work_size.y = 624.0f;
  EXPECT_EQ(controller.Update(input, t0 + 30ms).height_class,
            HeightClass::kRegular);
}

TEST(ViewportLayoutStateTest, InputModeTracksLivePointerTouchAndHybrid) {
  ViewportLayoutController controller;
  const auto t0 = std::chrono::steady_clock::now();

  ViewportLayoutInput input;
  input.work_size = ImVec2(1024.0f, 768.0f);
  input.touch_screen_capability = true;
  EXPECT_EQ(controller.Update(input, t0).input_mode, InputMode::kTouch);

  input.touch_active = true;
  input.mouse_source = ImGuiMouseSource_TouchScreen;
  EXPECT_EQ(controller.Update(input, t0 + 16ms).input_mode, InputMode::kTouch);

  input.touch_active = false;
  input.pointer_active = true;
  input.mouse_source = ImGuiMouseSource_Mouse;
  const auto hybrid = controller.Update(input, t0 + 32ms);
  EXPECT_EQ(hybrid.input_mode, InputMode::kHybrid);
  EXPECT_TRUE(hybrid.ShouldPreferTouchMetrics());
}

TEST(ViewportLayoutStateTest,
     ResizePhaseDebouncesAt150MsAndGuardsMinimizedZero) {
  ViewportLayoutController controller;
  const auto t0 = std::chrono::steady_clock::now();

  ViewportLayoutInput input;
  input.work_size = ImVec2(1440.0f, 900.0f);
  EXPECT_EQ(controller.Update(input, t0).resize_phase, ResizePhase::kIdle);

  // Instant yabai tile event -> ResizePhase::kResizing.
  input.work_size = ImVec2(480.0f, 900.0f);
  input.resize_event_pending = true;
  EXPECT_EQ(controller.Update(input, t0 + 10ms).resize_phase,
            ResizePhase::kResizing);

  // Minimized 0x0 frame must not clear resize or drop state.
  ViewportLayoutInput minimized;
  minimized.work_size = ImVec2(0.0f, 0.0f);
  EXPECT_EQ(controller.Update(minimized, t0 + 50ms).size_class,
            SizeClass::kCompact);

  // Still inside 150ms settle window.
  input.resize_event_pending = false;
  EXPECT_EQ(controller.Update(input, t0 + 100ms).resize_phase,
            ResizePhase::kResizing);
  EXPECT_TRUE(controller.state().ShouldSuspendIniWrites());

  // Crosses 150ms stable threshold -> single-frame kSettled pulse -> kIdle.
  EXPECT_EQ(controller.Update(input, t0 + 165ms).resize_phase,
            ResizePhase::kSettled);
  EXPECT_TRUE(controller.state().ShouldSuspendIniWrites());
  EXPECT_EQ(controller.Update(input, t0 + 181ms).resize_phase,
            ResizePhase::kIdle);
}

TEST(ViewportLayoutStateTest, TilingWmModeAndScopedOverrideRestoreState) {
  ResetCurrentViewportLayoutState();
  ViewportLayoutController controller;
  controller.SetTilingWmMode(true);

  ViewportLayoutInput input;
  input.work_size = ImVec2(1440.0f, 900.0f);
  const auto state = controller.Update(input);
  EXPECT_TRUE(state.tiling_wm_mode);
  SetCurrentViewportLayoutState(state);
  EXPECT_TRUE(GetCurrentViewportLayoutState().tiling_wm_mode);

  {
    ViewportLayoutState override_state;
    override_state.size_class = SizeClass::kCompact;
    override_state.work_size = ImVec2(320.0f, 568.0f);
    override_state.tiling_wm_mode = false;
    ScopedViewportLayoutOverride scope(override_state);
    EXPECT_TRUE(IsViewportLayoutOverrideActive());
    EXPECT_EQ(GetCurrentViewportLayoutState().size_class, SizeClass::kCompact);
    EXPECT_FALSE(GetCurrentViewportLayoutState().tiling_wm_mode);
  }

  EXPECT_FALSE(IsViewportLayoutOverrideActive());
  EXPECT_EQ(GetCurrentViewportLayoutState().size_class, SizeClass::kExpanded);
  EXPECT_TRUE(GetCurrentViewportLayoutState().tiling_wm_mode);
  ResetCurrentViewportLayoutState();
}

TEST(ViewportLayoutStateTest, UiScaleHelpersCombineFontScaleMainAndDpi) {
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiStyle& style = ImGui::GetStyle();
  style.FontScaleMain = 1.25f;
  style.FontScaleDpi = 1.5f;

  EXPECT_FLOAT_EQ(GetEffectiveUiScale(), 1.875f);
  EXPECT_FLOAT_EQ(ScaledPx(16.0f), 30.0f);
  const ImVec2 scaled = ScaledSize(32.0f, 40.0f);
  EXPECT_FLOAT_EQ(scaled.x, 60.0f);
  EXPECT_FLOAT_EQ(scaled.y, 75.0f);

  ImGui::DestroyContext(ctx);
}

TEST(ViewportLayoutStateTest, LogicalBreakpointsEvaluateAgainstUiScale) {
  ViewportLayoutController controller;
  const auto t0 = std::chrono::steady_clock::now();

  ViewportLayoutInput scaled_medium;
  scaled_medium.work_size = ImVec2(1440.0f, 900.0f);
  scaled_medium.ui_scale = 2.0f;
  const auto medium_state = controller.Update(scaled_medium, t0);
  EXPECT_FLOAT_EQ(medium_state.EffectiveScale(), 2.0f);
  EXPECT_FLOAT_EQ(medium_state.LogicalWidth(), 720.0f);
  EXPECT_FLOAT_EQ(medium_state.LogicalHeight(), 450.0f);
  EXPECT_EQ(medium_state.size_class, SizeClass::kMedium);
  EXPECT_EQ(medium_state.height_class, HeightClass::kShort);

  controller.Reset();
  ViewportLayoutInput scaled_expanded;
  scaled_expanded.work_size = ImVec2(1600.0f, 960.0f);
  scaled_expanded.ui_scale = 1.5f;
  const auto expanded_state = controller.Update(scaled_expanded, t0);
  EXPECT_EQ(expanded_state.size_class, SizeClass::kExpanded);
}

}  // namespace
}  // namespace yaze::gui
