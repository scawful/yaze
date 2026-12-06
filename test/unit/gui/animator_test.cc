#include "app/gui/animation/animator.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <gtest/gtest.h>

#include "app/editor/menu/right_drawer_manager.h"
#include "app/gui/canvas/canvas_touch_handler.h"
#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/touch_input.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze::gui {
namespace {

class AnimatorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    IMGUI_CHECKVERSION();
    context_ = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();
    auto& animator = GetAnimator();
    animator.SetMotionPreferences(false, MotionProfile::kStandard);
    animator.ClearAllAnimations();
  }

  void TearDown() override {
    auto& animator = GetAnimator();
    animator.SetMotionPreferences(false, MotionProfile::kStandard);
    animator.ClearAllAnimations();
    ImGui::EndFrame();
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }

  ImGuiContext* context_ = nullptr;
};

TEST_F(AnimatorTest,
       ApplyPanelTransitionPreWithoutTransitionDoesNotMutateStyleStack) {
  ImGuiContext* context = ImGui::GetCurrentContext();
  ASSERT_NE(context, nullptr);
  const int before = context->StyleVarStack.Size;

  GetAnimator().ApplyPanelTransitionPre("panel.none");
  GetAnimator().ApplyPanelTransitionPost("panel.none");

  EXPECT_EQ(context->StyleVarStack.Size, before);
}

TEST_F(AnimatorTest, ApplyPanelTransitionPushesAndPopsStyleStack) {
  auto& animator = GetAnimator();
  if (!animator.IsEnabled()) {
    GTEST_SKIP() << "Animations disabled by active theme";
  }

  ImGuiContext* context = ImGui::GetCurrentContext();
  ASSERT_NE(context, nullptr);
  const int before = context->StyleVarStack.Size;

  animator.BeginPanelTransition("panel.fade", TransitionType::kFade);
  animator.ApplyPanelTransitionPre("panel.fade");
  EXPECT_EQ(context->StyleVarStack.Size, before + 1);

  animator.ApplyPanelTransitionPost("panel.fade");
  EXPECT_EQ(context->StyleVarStack.Size, before);
}

TEST_F(AnimatorTest, ReducedMotionDisablesAnimationsAndSnapsToTarget) {
  auto& animator = GetAnimator();
  animator.SetMotionPreferences(true, MotionProfile::kStandard);

  EXPECT_FALSE(animator.IsEnabled());

  animator.Animate("panel.reduced", "alpha", 0.0f, 4.0f);
  const float value = animator.Animate("panel.reduced", "alpha", 1.0f, 4.0f);
  EXPECT_FLOAT_EQ(value, 1.0f);
}

TEST_F(AnimatorTest, MotionProfileControlsStepSpeed) {
  auto& animator = GetAnimator();
  if (!animator.IsEnabled()) {
    GTEST_SKIP() << "Animations disabled by active theme";
  }

  const auto sample_step = [&animator](MotionProfile profile,
                                       const char* panel_id) {
    animator.SetMotionPreferences(false, profile);
    animator.Animate(panel_id, "alpha", 0.0f, 3.5f);
    return animator.Animate(panel_id, "alpha", 1.0f, 3.5f);
  };

  const float snappy = sample_step(MotionProfile::kSnappy, "panel.snappy");
  const float standard =
      sample_step(MotionProfile::kStandard, "panel.standard");
  const float relaxed = sample_step(MotionProfile::kRelaxed, "panel.relaxed");

  EXPECT_GT(snappy, standard);
  EXPECT_GT(standard, relaxed);
}

TEST_F(AnimatorTest, SpringConvergesCriticallyDampedWithoutOvershoot) {
  auto& animator = GetAnimator();
  if (!animator.IsEnabled()) {
    GTEST_SKIP() << "Animations disabled by active theme";
  }

  SpringConfig config;
  config.stiffness = 300.0f;
  config.damping_ratio = 1.0f;
  config.mass = 1.0f;
  config.rest_threshold = 0.001f;

  // Initial call initializes channel at 0.0f with zero velocity.
  float value = animator.AnimateSpring("panel.spring", "pos", 0.0f, config);
  EXPECT_FLOAT_EQ(value, 0.0f);
  EXPECT_FLOAT_EQ(animator.GetVelocity("panel.spring", "pos"), 0.0f);

  float prev = value;
  float peak_velocity = 0.0f;
  for (int i = 0; i < 120; ++i) {
    value = animator.AnimateSpring("panel.spring", "pos", 100.0f, config);
    EXPECT_GE(value, prev - 1e-4f);
    EXPECT_LE(value, 100.0f + 1e-3f);
    peak_velocity =
        std::max(peak_velocity, animator.GetVelocity("panel.spring", "pos"));
    prev = value;
  }

  EXPECT_GT(peak_velocity, 50.0f);
  EXPECT_FLOAT_EQ(value, 100.0f);
  EXPECT_FLOAT_EQ(animator.GetVelocity("panel.spring", "pos"), 0.0f);
}

TEST_F(AnimatorTest, SpringMidFlightRetargetPreservesPositionAndVelocity) {
  auto& animator = GetAnimator();
  if (!animator.IsEnabled()) {
    GTEST_SKIP() << "Animations disabled by active theme";
  }

  SpringConfig config;
  config.stiffness = 220.0f;
  config.damping_ratio = 1.0f;

  animator.AnimateSpring("panel.retarget", "x", 0.0f, config);
  float mid_value = 0.0f;
  for (int i = 0; i < 6; ++i) {
    mid_value = animator.AnimateSpring("panel.retarget", "x", 100.0f, config);
  }
  const float mid_velocity = animator.GetVelocity("panel.retarget", "x");
  ASSERT_GT(mid_value, 10.0f);
  ASSERT_LT(mid_value, 90.0f);
  ASSERT_GT(mid_velocity, 50.0f);

  // Interrupt mid-flight and retarget back to 0.0f: positive momentum should
  // carry smoothly without snapping abruptly to 0.
  const float after_retarget =
      animator.AnimateSpring("panel.retarget", "x", 0.0f, config);
  EXPECT_GT(after_retarget, mid_value * 0.5f);
  EXPECT_GT(after_retarget, mid_value);  // Positive velocity carries forward

  float value = after_retarget;
  for (int i = 0; i < 150; ++i) {
    value = animator.AnimateSpring("panel.retarget", "x", 0.0f, config);
  }
  EXPECT_FLOAT_EQ(value, 0.0f);
  EXPECT_FLOAT_EQ(animator.GetVelocity("panel.retarget", "x"), 0.0f);
}

TEST_F(AnimatorTest, SpringRespectsReducedMotionAndDeltaTimeClamping) {
  auto& animator = GetAnimator();
  if (!animator.IsEnabled()) {
    GTEST_SKIP() << "Animations disabled by active theme";
  }

  SpringConfig config;
  // Compare an extreme frame hitch against the explicit kMaxDeltaTime clamp.
  ImGui::GetIO().DeltaTime = 5.0f;
  animator.AnimateSpring("panel.hitch", "a", 0.0f, config);
  const float hitched =
      animator.AnimateSpring("panel.hitch", "a", 100.0f, config);

  ImGui::GetIO().DeltaTime = Animator::kMaxDeltaTime;
  animator.AnimateSpring("panel.clamped", "a", 0.0f, config);
  const float clamped =
      animator.AnimateSpring("panel.clamped", "a", 100.0f, config);

  EXPECT_TRUE(std::isfinite(hitched));
  EXPECT_FLOAT_EQ(hitched, clamped);
  EXPECT_LT(hitched, 100.0f);

  // Reduced motion must immediately snap spring channels and clear velocity.
  animator.SetMotionPreferences(true, MotionProfile::kStandard);
  const float snapped =
      animator.AnimateSpring("panel.clamped", "a", 250.0f, config);
  EXPECT_FLOAT_EQ(snapped, 250.0f);
  EXPECT_FLOAT_EQ(animator.GetVelocity("panel.clamped", "a"), 0.0f);
}

TEST_F(AnimatorTest, PanelTransitionInterruptibleRetargetingAndReducedMotion) {
  auto& animator = GetAnimator();
  if (!animator.IsEnabled()) {
    GTEST_SKIP() << "Animations disabled by active theme";
  }

  animator.BeginPanelTransition("panel.slide", TransitionType::kSlideLeft);
  Animator::PanelTransition t;
  for (int i = 0; i < 6; ++i) {
    t = animator.UpdatePanelTransition("panel.slide", 8.0f);
  }
  ASSERT_FALSE(t.is_complete);
  const float mid_alpha = t.alpha;
  ASSERT_GT(mid_alpha, 0.1f);
  ASSERT_LT(mid_alpha, 0.95f);

  // Calling BeginPanelTransition again mid-flight must not snap back to 0.
  animator.BeginPanelTransition("panel.slide", TransitionType::kSlideLeft);
  const auto continued = animator.UpdatePanelTransition("panel.slide", 8.0f);
  EXPECT_GE(continued.alpha, mid_alpha);

  // Retarget mid-flight toward closed (0.0) without snapping to 0 or 1.
  animator.RetargetPanelTransition("panel.slide", TransitionType::kSlideLeft,
                                   0.0f);
  const auto reversing = animator.UpdatePanelTransition("panel.slide", 8.0f);
  EXPECT_FALSE(reversing.is_complete);
  EXPECT_GT(reversing.alpha, 0.05f);

  Animator::PanelTransition closed = reversing;
  for (int i = 0; i < 120; ++i) {
    closed = animator.UpdatePanelTransition("panel.slide", 8.0f);
  }
  EXPECT_TRUE(closed.is_complete);
  EXPECT_FLOAT_EQ(closed.alpha, 0.0f);

  // Enabling reduced motion mid-transition settles it immediately.
  animator.BeginPanelTransition("panel.rm", TransitionType::kFade);
  EXPECT_TRUE(animator.IsPanelTransitioning("panel.rm"));
  animator.SetMotionPreferences(true, MotionProfile::kStandard);
  EXPECT_FALSE(animator.IsPanelTransitioning("panel.rm"));
  const auto rm_state = animator.UpdatePanelTransition("panel.rm", 8.0f);
  EXPECT_TRUE(rm_state.is_complete);
  EXPECT_FLOAT_EQ(rm_state.alpha, 1.0f);
}

class AnimatorTouchMotionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    IMGUI_CHECKVERSION();
    context_ = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();
    TouchInput::Shutdown();
    TouchInput::Initialize();
  }

  void TearDown() override {
    TouchInput::Shutdown();
    ImGui::EndFrame();
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }

  ImGuiContext* context_ = nullptr;
};

TEST_F(AnimatorTouchMotionTest,
       InertiaIsFrameRateIndependentAcrossRefreshRates) {
  auto simulate = [](int steps, float dt) {
    CanvasTouchHandler handler;
    handler.Initialize("canvas.inertia");
    handler.GetConfig().inertia_deceleration = 0.92f;
    handler.GetConfig().inertia_min_velocity = 0.5f;
    handler.SetInertiaVelocity(ImVec2(24.0f, -12.0f));
    for (int i = 0; i < steps; ++i) {
      handler.Update(dt);
    }
    return std::pair<ImVec2, ImVec2>(handler.GetScrollOffset(),
                                     handler.GetInertiaVelocity());
  };

  // All three integrate the exact same 0.5s window at 30Hz, 60Hz, and 120Hz.
  const auto [pos_30, vel_30] = simulate(15, 1.0f / 30.0f);
  const auto [pos_60, vel_60] = simulate(30, 1.0f / 60.0f);
  const auto [pos_120, vel_120] = simulate(60, 1.0f / 120.0f);

  EXPECT_GT(pos_60.x, 100.0f);
  EXPECT_LT(pos_60.y, -50.0f);

  EXPECT_NEAR(pos_30.x, pos_60.x, 1e-2f);
  EXPECT_NEAR(pos_30.y, pos_60.y, 1e-2f);
  EXPECT_NEAR(pos_120.x, pos_60.x, 1e-2f);
  EXPECT_NEAR(pos_120.y, pos_60.y, 1e-2f);

  EXPECT_NEAR(vel_30.x, vel_60.x, 1e-2f);
  EXPECT_NEAR(vel_120.x, vel_60.x, 1e-2f);
}

TEST_F(AnimatorTouchMotionTest,
       RubberBandOverscrollAndVelocityContinuousSpringBack) {
  CanvasTouchHandler handler;
  handler.Initialize("canvas.rubber");
  auto& cfg = handler.GetConfig();
  cfg.min_pan_x = -100.0f;
  cfg.max_pan_x = 100.0f;
  cfg.enable_rubber_band = true;
  cfg.rubber_band_resistance = 0.55f;
  cfg.rubber_band_stiffness = 180.0f;
  cfg.rubber_band_damping = 1.0f;

  // 1) Drag past max bound applies damped resistance rather than 1:1 or hard
  // snap.
  handler.SetScrollOffset(ImVec2(95.0f, 0.0f));
  handler.ApplyScrollDelta(ImVec2(50.0f, 0.0f));
  const float dragged_x = handler.GetScrollOffset().x;
  EXPECT_GT(dragged_x, 100.0f);
  EXPECT_LT(dragged_x, 145.0f);
  EXPECT_TRUE(handler.IsRubberBanding());

  // Releasing springs smoothly back to max_pan_x = 100.0f.
  for (int i = 0; i < 90; ++i) {
    handler.Update(1.0f / 60.0f);
  }
  EXPECT_FLOAT_EQ(handler.GetScrollOffset().x, 100.0f);
  EXPECT_FALSE(handler.IsRubberBanding());

  // 2) Fling toward boundary preserves outward velocity into damped overscroll
  // and returns smoothly to the bound.
  handler.SetScrollOffset(ImVec2(80.0f, 0.0f));
  handler.SetInertiaVelocity(ImVec2(30.0f, 0.0f));

  float peak_x = 80.0f;
  for (int i = 0; i < 120; ++i) {
    handler.Update(1.0f / 60.0f);
    peak_x = std::max(peak_x, handler.GetScrollOffset().x);
  }
  EXPECT_GT(peak_x, 105.0f);
  EXPECT_FLOAT_EQ(handler.GetScrollOffset().x, 100.0f);
  EXPECT_FLOAT_EQ(handler.GetInertiaVelocity().x, 0.0f);
  EXPECT_FALSE(handler.IsRubberBanding());
}

TEST_F(AnimatorTouchMotionTest,
       TouchHysteresisDistinguishesStartAndContinueThresholds) {
  auto& cfg = TouchInput::GetConfig();
  cfg.drag_start_threshold = 10.0f;
  cfg.drag_continue_threshold = 2.0f;
  cfg.pan_threshold = 10.0f;
  cfg.pan_continue_threshold = 2.0f;

  // Single-finger drag hysteresis.
  TouchInput::OnTouchEvent(0, 1, 100.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_FALSE(TouchInput::IsDragActive());

  // Below drag_start_threshold (6px < 10px): still not dragging.
  TouchInput::OnTouchEvent(1, 1, 106.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_FALSE(TouchInput::IsDragActive());

  // Cross drag_start_threshold (12px > 10px): drag activates.
  TouchInput::OnTouchEvent(1, 1, 112.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_TRUE(TouchInput::IsDragActive());

  // Moving back within start threshold (4px from origin) keeps drag active.
  TouchInput::OnTouchEvent(1, 1, 104.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_TRUE(TouchInput::IsDragActive());

  TouchInput::OnTouchEvent(2, 1, 104.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_FALSE(TouchInput::IsDragActive());

  // Two-finger pan start vs. continue hysteresis.
  TouchInput::ResetCanvasState();
  TouchInput::OnTouchEvent(0, 10, 100.0f, 100.0f, 1.0f, 0.0);
  TouchInput::OnTouchEvent(0, 11, 200.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_EQ(TouchInput::GetCurrentGesture().gesture, TouchGesture::kNone);

  // Move 6px (< pan_threshold 10px): pan has not started yet.
  TouchInput::OnTouchEvent(1, 10, 106.0f, 100.0f, 1.0f, 0.0);
  TouchInput::OnTouchEvent(1, 11, 206.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_EQ(TouchInput::GetCurrentGesture().gesture, TouchGesture::kNone);

  // Move another 6px (total 12px > 10px): pan begins.
  TouchInput::OnTouchEvent(1, 10, 112.0f, 100.0f, 1.0f, 0.0);
  TouchInput::OnTouchEvent(1, 11, 212.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_EQ(TouchInput::GetCurrentGesture().gesture, TouchGesture::kPan);
  EXPECT_EQ(TouchInput::GetCurrentGesture().phase, TouchPhase::kBegan);
  const float pan_after_begin = TouchInput::GetPanOffset().x;
  EXPECT_NEAR(pan_after_begin, 12.0f, 1e-3f);

  // Subsequent small 4px step (> pan_continue_threshold 2px, < pan_threshold
  // 10px) continues panning smoothly.
  TouchInput::OnTouchEvent(1, 10, 116.0f, 100.0f, 1.0f, 0.0);
  TouchInput::OnTouchEvent(1, 11, 216.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_EQ(TouchInput::GetCurrentGesture().gesture, TouchGesture::kPan);
  EXPECT_EQ(TouchInput::GetCurrentGesture().phase, TouchPhase::kChanged);
  EXPECT_NEAR(TouchInput::GetPanOffset().x, pan_after_begin + 4.0f, 1e-3f);
}

TEST_F(AnimatorTouchMotionTest,
       TouchPhaseCancelledAbortsActivePanZoomAndInertia) {
  CanvasTouchHandler handler;
  handler.Initialize("canvas.cancel");
  handler.ProcessForCanvas(ImVec2(0, 0), ImVec2(800, 600), /*is_hovered=*/true);

  // Begin a two-finger pan and establish velocity plus pending smooth zoom.
  TouchInput::OnTouchEvent(0, 1, 100.0f, 100.0f, 1.0f, 0.0);
  TouchInput::OnTouchEvent(0, 2, 200.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  handler.Update(1.0f / 60.0f);

  TouchInput::OnTouchEvent(1, 1, 125.0f, 100.0f, 1.0f, 0.0);
  TouchInput::OnTouchEvent(1, 2, 225.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  handler.Update(1.0f / 60.0f);
  handler.ApplyZoomDelta(0.5f, ImVec2(150.0f, 100.0f));
  const float scale_before_cancel = handler.GetScale();
  const ImVec2 offset_before_cancel = handler.GetScrollOffset();

  // Cancel touch input: must emit kCancelled and abort pan, zoom, and inertia.
  TouchInput::OnTouchEvent(3, 1, 125.0f, 100.0f, 1.0f, 0.0);
  TouchInput::Update(1.0f / 60.0f);
  EXPECT_EQ(TouchInput::GetCurrentGesture().phase, TouchPhase::kCancelled);
  EXPECT_FALSE(TouchInput::IsTouchActive());
  EXPECT_FALSE(TouchInput::IsDragActive());

  handler.Update(1.0f / 60.0f);
  EXPECT_FALSE(handler.IsInertiaActive());
  EXPECT_FLOAT_EQ(handler.GetInertiaVelocity().x, 0.0f);
  EXPECT_FLOAT_EQ(handler.GetInertiaVelocity().y, 0.0f);
  EXPECT_FALSE(handler.WasTapped());

  // Subsequent frames must remain stationary (no lingering inertia or zoom).
  TouchInput::Update(1.0f / 60.0f);
  handler.Update(1.0f / 60.0f);
  EXPECT_EQ(TouchInput::GetCurrentGesture().gesture, TouchGesture::kNone);
  EXPECT_FLOAT_EQ(handler.GetScrollOffset().x, offset_before_cancel.x);
  EXPECT_FLOAT_EQ(handler.GetScrollOffset().y, offset_before_cancel.y);
  EXPECT_FLOAT_EQ(handler.GetScale(), scale_before_cancel);
}

TEST(AnimatorOklabColorTest, RoundTripsPrimaryNeutralAndAccentColors) {
  const Color samples[] = {
      {0.0f, 0.0f, 0.0f, 1.0f},    {1.0f, 1.0f, 1.0f, 1.0f},
      {0.5f, 0.5f, 0.5f, 0.75f},   {1.0f, 0.0f, 0.0f, 1.0f},
      {0.0f, 1.0f, 0.0f, 1.0f},    {0.0f, 0.0f, 1.0f, 1.0f},
      {0.34f, 0.77f, 0.60f, 0.9f}, {0.95f, 0.65f, 0.15f, 1.0f},
  };

  for (const Color& sample : samples) {
    const Oklab lab = RgbToOklab(sample);
    const Color round_trip = OklabToRgb(lab, sample.alpha);
    EXPECT_NEAR(round_trip.red, sample.red, 1e-4f);
    EXPECT_NEAR(round_trip.green, sample.green, 1e-4f);
    EXPECT_NEAR(round_trip.blue, sample.blue, 1e-4f);
    EXPECT_FLOAT_EQ(round_trip.alpha, sample.alpha);
  }

  const Oklab black_lab = RgbToOklab(Color{0.0f, 0.0f, 0.0f, 1.0f});
  const Oklab white_lab = RgbToOklab(Color{1.0f, 1.0f, 1.0f, 1.0f});
  const Oklab gray_lab = RgbToOklab(Color{0.5f, 0.5f, 0.5f, 1.0f});
  EXPECT_NEAR(black_lab.l, 0.0f, 1e-5f);
  EXPECT_NEAR(white_lab.l, 1.0f, 1e-4f);
  EXPECT_NEAR(gray_lab.a, 0.0f, 1e-4f);
  EXPECT_NEAR(gray_lab.b, 0.0f, 1e-4f);
}

TEST(AnimatorOklabColorTest,
     PerceptualLightnessAdjustmentIsMonotonicAndGamutSafe) {
  const Color bases[] = {
      {0.45f, 0.45f, 0.45f, 1.0f},
      {0.18f, 0.42f, 0.85f, 0.85f},
      {0.20f, 0.72f, 0.42f, 1.0f},
      {0.82f, 0.24f, 0.26f, 1.0f},
  };
  const float deltas[] = {-0.30f, -0.15f, 0.0f, 0.15f, 0.30f};

  for (const Color& base : bases) {
    float prev_l = -1.0f;
    for (const float delta : deltas) {
      const Color adjusted = AdjustPerceptualLightness(base, delta);
      EXPECT_GE(adjusted.red, 0.0f);
      EXPECT_LE(adjusted.red, 1.0f);
      EXPECT_GE(adjusted.green, 0.0f);
      EXPECT_LE(adjusted.green, 1.0f);
      EXPECT_GE(adjusted.blue, 0.0f);
      EXPECT_LE(adjusted.blue, 1.0f);
      EXPECT_FLOAT_EQ(adjusted.alpha, base.alpha);

      const float l = RgbToOklab(adjusted).l;
      EXPECT_GT(l, prev_l);
      prev_l = l;
    }
  }

  // MixOklab preserves endpoints exactly and interpolates lightness linearly.
  const Color dark_blue{0.10f, 0.20f, 0.55f, 0.5f};
  const Color warm_gold{0.92f, 0.76f, 0.24f, 1.0f};
  const Color at_zero = MixOklab(dark_blue, warm_gold, 0.0f);
  const Color at_one = MixOklab(dark_blue, warm_gold, 1.0f);
  const Color at_half = MixOklab(dark_blue, warm_gold, 0.5f);
  EXPECT_FLOAT_EQ(at_zero.red, dark_blue.red);
  EXPECT_FLOAT_EQ(at_one.blue, warm_gold.blue);
  const float expected_mid_l =
      0.5f * (RgbToOklab(dark_blue).l + RgbToOklab(warm_gold).l);
  EXPECT_NEAR(RgbToOklab(at_half).l, expected_mid_l, 1e-3f);
  EXPECT_NEAR(at_half.alpha, 0.75f, 1e-5f);
}

TEST(AnimatorOklabColorTest, ContrastRatioAndThemePerceptualDerivation) {
  const Color black{0.0f, 0.0f, 0.0f, 1.0f};
  const Color white{1.0f, 1.0f, 1.0f, 1.0f};
  EXPECT_NEAR(RelativeLuminance(black), 0.0f, 1e-5f);
  EXPECT_NEAR(RelativeLuminance(white), 1.0f, 1e-5f);
  EXPECT_NEAR(ContrastRatio(black, white), 21.0f, 1e-3f);
  EXPECT_NEAR(ContrastRatio(white, black), 21.0f, 1e-3f);
  EXPECT_NEAR(ContrastRatio(black, black), 1.0f, 1e-5f);

  const Color pure_black{0.0f, 0.0f, 0.0f, 1.0f};
  const Color charcoal{28.0f / 255.0f, 29.0f / 255.0f, 31.0f / 255.0f, 1.0f};
  const Color gallery_light{247.0f / 255.0f, 248.0f / 255.0f, 250.0f / 255.0f,
                            1.0f};

  // Pure Black and Charcoal step upward by matching OKLab lightness increments.
  const Color pb_e1 =
      ThemeManager::DeriveElevatedSurface(pure_black, 1.0f, false);
  const Color pb_e2 =
      ThemeManager::DeriveElevatedSurface(pure_black, 2.0f, false);
  const Color ch_e1 =
      ThemeManager::DeriveElevatedSurface(charcoal, 1.0f, false);
  const Color ch_e2 =
      ThemeManager::DeriveElevatedSurface(charcoal, 2.0f, false);
  const float pb_step1 = RgbToOklab(pb_e1).l - RgbToOklab(pure_black).l;
  const float pb_step2 = RgbToOklab(pb_e2).l - RgbToOklab(pb_e1).l;
  const float ch_step1 = RgbToOklab(ch_e1).l - RgbToOklab(charcoal).l;
  const float ch_step2 = RgbToOklab(ch_e2).l - RgbToOklab(ch_e1).l;
  EXPECT_NEAR(pb_step1, 0.055f, 2e-3f);
  EXPECT_NEAR(pb_step2, 0.055f, 2e-3f);
  EXPECT_NEAR(ch_step1, pb_step1, 2e-3f);
  EXPECT_NEAR(ch_step2, pb_step2, 2e-3f);

  // Gallery Light steps subtly downward with equal perceptual increments.
  const Color gl_e1 =
      ThemeManager::DeriveElevatedSurface(gallery_light, 1.0f, true);
  const Color gl_e2 =
      ThemeManager::DeriveElevatedSurface(gallery_light, 2.0f, true);
  const float gl_step1 = RgbToOklab(gallery_light).l - RgbToOklab(gl_e1).l;
  const float gl_step2 = RgbToOklab(gl_e1).l - RgbToOklab(gl_e2).l;
  EXPECT_NEAR(gl_step1, 0.035f, 2e-3f);
  EXPECT_NEAR(gl_step2, 0.035f, 2e-3f);

  // Interactive hover/active steps separate cleanly across all three surfaces.
  for (const Color& surface : {pure_black, charcoal, gallery_light}) {
    const Color hover = ThemeManager::DeriveHoverColor(surface, surface);
    const Color active = ThemeManager::DeriveActiveColor(surface, surface);
    const float base_l = RgbToOklab(surface).l;
    const float hover_delta = std::abs(RgbToOklab(hover).l - base_l);
    const float active_delta = std::abs(RgbToOklab(active).l - base_l);
    EXPECT_GT(hover_delta, 0.04f);
    EXPECT_GT(active_delta, hover_delta + 0.03f);
  }
}

class AnimatorRightDrawerSpringTest : public ::testing::Test {
 protected:
  void SetUp() override {
    IMGUI_CHECKVERSION();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    auto& animator = GetAnimator();
    animator.SetMotionPreferences(false, MotionProfile::kStandard);
    animator.ClearAllAnimations();
  }

  void TearDown() override {
    auto& animator = GetAnimator();
    animator.SetMotionPreferences(false, MotionProfile::kStandard);
    animator.ClearAllAnimations();
    if (context_ != nullptr) {
      ImGui::DestroyContext(context_);
      context_ = nullptr;
    }
  }

  void StepDrawerFrame(editor::RightDrawerManager& manager) {
    ImGui::NewFrame();
    manager.Draw();
    ImGui::Render();
  }

  ImGuiContext* context_ = nullptr;
};

TEST_F(AnimatorRightDrawerSpringTest,
       InterruptibleOpenCloseSwitchPreservesVelocityAndHonorsReducedMotion) {
  auto& animator = GetAnimator();
  if (!animator.IsEnabled()) {
    GTEST_SKIP() << "Animations disabled by active theme";
  }

  editor::RightDrawerManager manager;
  manager.OpenDrawer(editor::RightDrawerManager::DrawerType::kHelp);
  EXPECT_TRUE(manager.IsAnimating());

  // Advance mid-flight while opening.
  for (int i = 0; i < 4; ++i) {
    StepDrawerFrame(manager);
  }
  const float mid_open = manager.GetAnimationProgress();
  const float open_vel = manager.GetAnimationVelocity();
  ASSERT_GT(mid_open, 0.1f);
  ASSERT_LT(mid_open, 0.9f);
  ASSERT_GT(open_vel, 1.0f);

  // Interrupt mid-flight with CloseDrawer(): velocity carries forward smoothly
  // on the first frame rather than snapping to 0, then turns around toward 0.
  manager.CloseDrawer();
  EXPECT_TRUE(manager.IsDrawerExpanded());
  StepDrawerFrame(manager);
  EXPECT_GT(manager.GetAnimationProgress(), mid_open);

  for (int i = 0; i < 6; ++i) {
    StepDrawerFrame(manager);
  }
  const float mid_close = manager.GetAnimationProgress();
  const float close_vel = manager.GetAnimationVelocity();
  ASSERT_GT(mid_close, 0.05f);
  ASSERT_LT(mid_close, 0.95f);
  ASSERT_LT(close_vel, -0.5f);

  // Interrupt mid-close by switching to kProject: zero snap, smoothly reverses
  // back to full width.
  manager.OpenDrawer(editor::RightDrawerManager::DrawerType::kProject);
  EXPECT_EQ(manager.GetActiveDrawer(),
            editor::RightDrawerManager::DrawerType::kProject);
  StepDrawerFrame(manager);
  EXPECT_GT(manager.GetAnimationProgress(), 0.01f);
  EXPECT_LT(manager.GetAnimationProgress(), 0.99f);

  for (int i = 0; i < 50; ++i) {
    StepDrawerFrame(manager);
  }
  EXPECT_FALSE(manager.IsAnimating());
  EXPECT_FLOAT_EQ(manager.GetAnimationProgress(), 1.0f);
  EXPECT_FLOAT_EQ(manager.GetDrawerWidth(), manager.GetExpandedDrawerWidth());

  // Reduced motion snaps close and open immediately with zero velocity.
  animator.SetMotionPreferences(true, MotionProfile::kStandard);
  manager.CloseDrawer();
  EXPECT_FALSE(manager.IsAnimating());
  EXPECT_FALSE(manager.IsDrawerExpanded());
  EXPECT_FLOAT_EQ(manager.GetAnimationProgress(), 0.0f);

  manager.OpenDrawer(editor::RightDrawerManager::DrawerType::kHelp);
  EXPECT_FALSE(manager.IsAnimating());
  EXPECT_TRUE(manager.IsDrawerExpanded());
  EXPECT_FLOAT_EQ(manager.GetAnimationProgress(), 1.0f);
}

}  // namespace
}  // namespace yaze::gui
