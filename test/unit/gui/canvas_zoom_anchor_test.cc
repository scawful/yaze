#include <gtest/gtest.h>

#include <cmath>

#include "app/editor/graphics/pixel_editor_panel.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/canvas/canvas_geometry.h"
#include "app/gui/canvas/canvas_interaction_handler.h"
#include "imgui/imgui.h"
#include "testing.h"

namespace yaze::test {

namespace {

struct ScopedImGuiTestContext {
  ImGuiContext* previous = nullptr;
  ImGuiContext* current = nullptr;

  ScopedImGuiTestContext() {
    previous = ImGui::GetCurrentContext();
    current = ImGui::CreateContext();
    ImGui::SetCurrentContext(current);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(640.0f, 480.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigInputTrickleEventQueue = false;
  }

  ~ScopedImGuiTestContext() {
    ImGui::DestroyContext(current);
    ImGui::SetCurrentContext(previous);
  }
};

}  // namespace

TEST(CanvasGeometryTest, ComputeScrollForZoomAtScreenPos_LocksPointUnderMouse) {
  gui::CanvasGeometry geom;
  geom.canvas_p0 = ImVec2(10.0f, 20.0f);
  geom.scrolling = ImVec2(5.0f, -5.0f);

  const float old_scale = 1.0f;
  const float new_scale = 2.0f;
  const ImVec2 mouse_screen_pos(123.0f, 77.0f);

  const ImVec2 new_scroll = gui::ComputeScrollForZoomAtScreenPos(
      geom, old_scale, new_scale, mouse_screen_pos);

  // Verify: the canvas-space coordinate under the mouse is invariant.
  const ImVec2 old_origin = gui::GetCanvasOrigin(geom);
  const ImVec2 canvas_coord((mouse_screen_pos.x - old_origin.x) / old_scale,
                            (mouse_screen_pos.y - old_origin.y) / old_scale);

  gui::CanvasGeometry geom_zoomed = geom;
  geom_zoomed.scrolling = new_scroll;
  const ImVec2 new_origin = gui::GetCanvasOrigin(geom_zoomed);

  const ImVec2 mouse_after(new_origin.x + canvas_coord.x * new_scale,
                           new_origin.y + canvas_coord.y * new_scale);

  EXPECT_FLOAT_EQ(mouse_after.x, mouse_screen_pos.x);
  EXPECT_FLOAT_EQ(mouse_after.y, mouse_screen_pos.y);
}

TEST(CanvasInteractionFsmTest, HysteresisDeadbandBeforeDragTransition) {
  gui::CanvasInteractionHandler handler;
  handler.Initialize("FsmDragCanvas");
  handler.SetMode(gui::TileInteractionMode::kSelectSingle);
  handler.SetDragHysteresis(5.0f);

  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kIdle);
  EXPECT_FALSE(handler.HasPointerCapture());

  // Press enters kPendingDrag with pointer capture.
  gui::CanvasPointerInput press;
  press.pointer_screen_pos = ImVec2(100.0f, 100.0f);
  press.pointer_canvas_pos = ImVec2(16.0f, 16.0f);
  press.is_hovered = true;
  press.primary_down = true;
  press.primary_pressed = true;
  EXPECT_EQ(handler.StepPointer(press), gui::CanvasPointerEvent::kNone);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kPendingDrag);
  EXPECT_TRUE(handler.HasPointerCapture());

  // Sub-threshold movement (3px < 5px) stays in kPendingDrag.
  gui::CanvasPointerInput small_move;
  small_move.pointer_screen_pos = ImVec2(103.0f, 100.0f);
  small_move.pointer_canvas_pos = ImVec2(19.0f, 16.0f);
  small_move.is_hovered = true;
  small_move.primary_down = true;
  EXPECT_EQ(handler.StepPointer(small_move), gui::CanvasPointerEvent::kNone);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kPendingDrag);

  // Releasing before exceeding deadband does not emit a drag commit.
  gui::CanvasPointerInput early_release = small_move;
  early_release.primary_down = false;
  early_release.primary_released = true;
  EXPECT_EQ(handler.StepPointer(early_release), gui::CanvasPointerEvent::kNone);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kIdle);
  EXPECT_FALSE(handler.HasPointerCapture());

  // Press again and exceed threshold (3,4 => hypot 5.0 >= 5.0) -> kActiveDrag.
  EXPECT_EQ(handler.StepPointer(press), gui::CanvasPointerEvent::kNone);
  gui::CanvasPointerInput drag_start;
  drag_start.pointer_screen_pos = ImVec2(103.0f, 104.0f);
  drag_start.pointer_canvas_pos = ImVec2(19.0f, 20.0f);
  drag_start.is_hovered = true;
  drag_start.primary_down = true;
  EXPECT_EQ(handler.StepPointer(drag_start), gui::CanvasPointerEvent::kStarted);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kActiveDrag);
  EXPECT_TRUE(handler.HasPointerCapture());

  // Release after active drag commits cleanly.
  gui::CanvasPointerInput commit = drag_start;
  commit.primary_down = false;
  commit.primary_released = true;
  EXPECT_EQ(handler.StepPointer(commit), gui::CanvasPointerEvent::kCommitted);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kIdle);
  EXPECT_FALSE(handler.HasPointerCapture());
}

TEST(CanvasInteractionFsmTest,
     MarqueeSelectionAndPointerCaptureAcrossCanvasEdges) {
  gui::CanvasInteractionHandler handler;
  handler.Initialize("FsmMarqueeCanvas");
  handler.SetMode(gui::TileInteractionMode::kSelectRectangle);
  handler.SetDragHysteresis(4.0f);

  gui::CanvasPointerInput press;
  press.pointer_screen_pos = ImVec2(50.0f, 50.0f);
  press.pointer_canvas_pos = ImVec2(16.0f, 16.0f);
  press.is_hovered = true;
  press.primary_down = true;
  press.primary_pressed = true;
  EXPECT_EQ(handler.StepPointer(press), gui::CanvasPointerEvent::kNone);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kPendingDrag);

  // Move past deadband -> kActiveMarquee.
  gui::CanvasPointerInput move_inside;
  move_inside.pointer_screen_pos = ImVec2(60.0f, 50.0f);
  move_inside.pointer_canvas_pos = ImVec2(32.0f, 16.0f);
  move_inside.is_hovered = true;
  move_inside.primary_down = true;
  EXPECT_EQ(handler.StepPointer(move_inside),
            gui::CanvasPointerEvent::kStarted);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kActiveMarquee);
  EXPECT_TRUE(handler.IsRectSelectActive());

  // Cross outside canvas edge (is_hovered = false): pointer capture retains
  // kActiveMarquee without dropping the gesture.
  gui::CanvasPointerInput outside_edge;
  outside_edge.pointer_screen_pos = ImVec2(240.0f, 180.0f);
  outside_edge.pointer_canvas_pos = ImVec2(128.0f, 96.0f);
  outside_edge.is_hovered = false;
  outside_edge.primary_down = true;
  EXPECT_EQ(handler.StepPointer(outside_edge),
            gui::CanvasPointerEvent::kUpdated);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kActiveMarquee);
  EXPECT_TRUE(handler.HasPointerCapture());
  EXPECT_FLOAT_EQ(handler.GetPointerCurrentCanvasPos().x, 128.0f);
  EXPECT_FLOAT_EQ(handler.GetPointerCurrentCanvasPos().y, 96.0f);

  // Release commits the marquee bounds cleanly.
  gui::CanvasPointerInput release = outside_edge;
  release.primary_down = false;
  release.primary_released = true;
  EXPECT_EQ(handler.StepPointer(release), gui::CanvasPointerEvent::kCommitted);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kIdle);
  EXPECT_FALSE(handler.HasPointerCapture());
  ASSERT_EQ(handler.GetSelectedPoints().size(), 2);
  EXPECT_FLOAT_EQ(handler.GetSelectedPoints()[0].x, 16.0f);
  EXPECT_FLOAT_EQ(handler.GetSelectedPoints()[1].x, 128.0f);
}

TEST(CanvasInteractionFsmTest,
     PointerCancellationResetsTransientSelectionWithoutCommit) {
  gui::CanvasInteractionHandler handler;
  handler.Initialize("FsmCancelCanvas");
  handler.SetMode(gui::TileInteractionMode::kSelectRectangle);
  handler.SetDragHysteresis(4.0f);

  gui::CanvasPointerInput press;
  press.pointer_screen_pos = ImVec2(20.0f, 20.0f);
  press.pointer_canvas_pos = ImVec2(0.0f, 0.0f);
  press.is_hovered = true;
  press.primary_down = true;
  press.primary_pressed = true;
  handler.StepPointer(press);

  gui::CanvasPointerInput drag;
  drag.pointer_screen_pos = ImVec2(40.0f, 40.0f);
  drag.pointer_canvas_pos = ImVec2(32.0f, 32.0f);
  drag.is_hovered = true;
  drag.primary_down = true;
  ASSERT_EQ(handler.StepPointer(drag), gui::CanvasPointerEvent::kStarted);
  ASSERT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kActiveMarquee);
  ASSERT_TRUE(handler.IsRectSelectActive());
  ASSERT_FALSE(handler.GetSelectedPoints().empty());

  // Esc or right-click cancels cleanly while button is still held.
  gui::CanvasPointerInput cancel = drag;
  cancel.cancel_requested = true;
  EXPECT_EQ(handler.StepPointer(cancel), gui::CanvasPointerEvent::kCancelled);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kIdle);
  EXPECT_FALSE(handler.HasPointerCapture());
  EXPECT_FALSE(handler.IsRectSelectActive());
  EXPECT_TRUE(handler.GetSelectedPoints().empty());
  EXPECT_TRUE(handler.GetSelectedTiles().empty());

  // Continued hold + release after cancel must NOT emit a commit or restart.
  gui::CanvasPointerInput held_after_cancel = drag;
  held_after_cancel.primary_pressed = true;
  EXPECT_EQ(handler.StepPointer(held_after_cancel),
            gui::CanvasPointerEvent::kNone);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kIdle);

  gui::CanvasPointerInput release_after_cancel = drag;
  release_after_cancel.primary_down = false;
  release_after_cancel.primary_released = true;
  EXPECT_EQ(handler.StepPointer(release_after_cancel),
            gui::CanvasPointerEvent::kNone);
  EXPECT_FALSE(handler.IsRectSelectActive());

  // Paint mode also captures and cancels cleanly without committing.
  handler.SetMode(gui::TileInteractionMode::kPaintDrag);
  EXPECT_EQ(handler.StepPointer(press), gui::CanvasPointerEvent::kStarted);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kActivePaint);
  EXPECT_TRUE(handler.HasPointerCapture());

  gui::CanvasPointerInput paint_cancel = press;
  paint_cancel.primary_pressed = false;
  paint_cancel.cancel_requested = true;
  EXPECT_EQ(handler.StepPointer(paint_cancel),
            gui::CanvasPointerEvent::kCancelled);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kIdle);
  EXPECT_FALSE(handler.HasPointerCapture());
}

TEST(CanvasInteractionFsmTest, WantTextInputBlocksStartingGesture) {
  gui::CanvasInteractionHandler handler;
  handler.Initialize("FsmTextInputCanvas");
  handler.SetMode(gui::TileInteractionMode::kPaintDrag);

  gui::CanvasPointerInput press;
  press.pointer_screen_pos = ImVec2(32.0f, 32.0f);
  press.pointer_canvas_pos = ImVec2(16.0f, 16.0f);
  press.is_hovered = true;
  press.primary_down = true;
  press.primary_pressed = true;
  press.want_text_input = true;

  EXPECT_EQ(handler.StepPointer(press), gui::CanvasPointerEvent::kNone);
  EXPECT_EQ(handler.GetPointerState(), gui::CanvasPointerState::kIdle);
  EXPECT_FALSE(handler.HasPointerCapture());
}

TEST(CanvasWheelZoomDisambiguationTest,
     CtrlOrSuperWheelZoomsAnchoredAndClampsScale) {
  gui::CanvasGeometry geom;
  geom.canvas_p0 = ImVec2(20.0f, 30.0f);
  geom.scrolling = ImVec2(10.0f, -12.0f);
  const ImVec2 mouse_pos(150.0f, 110.0f);

  gui::CanvasWheelZoomInput input;
  input.wheel_zoom_enabled = true;
  input.canvas_hovered = true;
  input.ctrl_or_super_down = true;
  input.wheel_y = 1.0f;

  const gui::CanvasWheelZoomResult zoomed_in =
      gui::EvaluateDesktopWheelZoom(input, geom, 1.0f, mouse_pos);
  EXPECT_TRUE(zoomed_in.consumed);
  EXPECT_NEAR(zoomed_in.new_scale, 1.15f, 1e-5f);

  // Confirm cursor anchor invariance.
  const ImVec2 old_origin = gui::GetCanvasOrigin(geom);
  const ImVec2 world_under_mouse(mouse_pos.x - old_origin.x,
                                 mouse_pos.y - old_origin.y);
  gui::CanvasGeometry geom_after = geom;
  geom_after.scrolling = zoomed_in.new_scrolling;
  const ImVec2 new_origin = gui::GetCanvasOrigin(geom_after);
  EXPECT_NEAR(new_origin.x + world_under_mouse.x * zoomed_in.new_scale,
              mouse_pos.x, 1e-3f);
  EXPECT_NEAR(new_origin.y + world_under_mouse.y * zoomed_in.new_scale,
              mouse_pos.y, 1e-3f);

  // Extreme zoom out clamps to min_scale without going negative.
  input.wheel_y = -100.0f;
  const gui::CanvasWheelZoomResult clamped_min =
      gui::EvaluateDesktopWheelZoom(input, geom, 1.0f, mouse_pos, 0.25f, 8.0f);
  EXPECT_TRUE(clamped_min.consumed);
  EXPECT_FLOAT_EQ(clamped_min.new_scale, 0.25f);
}

TEST(CanvasWheelZoomDisambiguationTest,
     NeverStealsWheelFromInputsPopupsOrUnhoveredCanvas) {
  gui::CanvasGeometry geom;
  geom.canvas_p0 = ImVec2(0.0f, 0.0f);
  geom.scrolling = ImVec2(0.0f, 0.0f);
  const ImVec2 mouse_pos(64.0f, 64.0f);

  gui::CanvasWheelZoomInput base;
  base.wheel_zoom_enabled = true;
  base.canvas_hovered = true;
  base.ctrl_or_super_down = true;
  base.wheel_y = 1.0f;

  {
    auto input = base;
    input.want_text_input = true;
    const auto res =
        gui::EvaluateDesktopWheelZoom(input, geom, 2.0f, mouse_pos);
    EXPECT_FALSE(res.consumed);
    EXPECT_FLOAT_EQ(res.new_scale, 2.0f);
  }
  {
    auto input = base;
    input.any_popup_open = true;
    const auto res =
        gui::EvaluateDesktopWheelZoom(input, geom, 2.0f, mouse_pos);
    EXPECT_FALSE(res.consumed);
    EXPECT_FLOAT_EQ(res.new_scale, 2.0f);
  }
  {
    auto input = base;
    input.any_item_active_other = true;
    const auto res =
        gui::EvaluateDesktopWheelZoom(input, geom, 2.0f, mouse_pos);
    EXPECT_FALSE(res.consumed);
    EXPECT_FLOAT_EQ(res.new_scale, 2.0f);
  }
  {
    auto input = base;
    input.canvas_hovered = false;
    const auto res =
        gui::EvaluateDesktopWheelZoom(input, geom, 2.0f, mouse_pos);
    EXPECT_FALSE(res.consumed);
    EXPECT_FLOAT_EQ(res.new_scale, 2.0f);
  }
  {
    auto input = base;
    input.ctrl_or_super_down = false;
    const auto res =
        gui::EvaluateDesktopWheelZoom(input, geom, 2.0f, mouse_pos);
    EXPECT_FALSE(res.consumed);
    EXPECT_FLOAT_EQ(res.new_scale, 2.0f);
  }
  {
    auto input = base;
    input.host_owns_wheel = true;
    const auto res =
        gui::EvaluateDesktopWheelZoom(input, geom, 2.0f, mouse_pos);
    EXPECT_FALSE(res.consumed);
    EXPECT_FLOAT_EQ(res.new_scale, 2.0f);
  }
  {
    auto input = base;
    input.wheel_zoom_enabled = false;
    const auto res =
        gui::EvaluateDesktopWheelZoom(input, geom, 2.0f, mouse_pos);
    EXPECT_FALSE(res.consumed);
    EXPECT_FLOAT_EQ(res.new_scale, 2.0f);
  }
}

TEST(CanvasWheelZoomDisambiguationTest,
     ImGuiFrameDesktopWheelZoomRespectsHoverAndWantTextInput) {
  ScopedImGuiTestContext ctx;
  gui::Canvas canvas("WheelZoomCanvas", ImVec2(256.0f, 256.0f));
  canvas.SetWheelZoomEnabled(true);

  auto run_frame = [&](ImVec2 mouse_pos, float wheel_y, bool ctrl_down,
                       bool want_text_input) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(mouse_pos.x, mouse_pos.y);
    if (wheel_y != 0.0f) {
      io.AddMouseWheelEvent(0.0f, wheel_y);
    }
    ImGui::NewFrame();
    io.KeyCtrl = ctrl_down;
    io.WantTextInput = want_text_input;
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(320.0f, 320.0f));
    ImGui::Begin("CanvasWheelHost", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
    canvas.DrawBackground(ImVec2(256.0f, 256.0f));
    // Sample MouseWheel immediately after DrawBackground, before EndFrame()
    // clears per-frame IO deltas.
    const float wheel_after_canvas = io.MouseWheel;
    ImGui::End();
    ImGui::EndFrame();
    return wheel_after_canvas;
  };

  // Warm-up frame establishes hover over the canvas item.
  run_frame(ImVec2(100.0f, 100.0f), 0.0f, false, false);
  EXPECT_FLOAT_EQ(canvas.global_scale(), 1.0f);

  // When WantTextInput is true, wheel zoom must NOT steal the wheel.
  const float wheel_after_text =
      run_frame(ImVec2(100.0f, 100.0f), 1.0f, true, true);
  EXPECT_FLOAT_EQ(canvas.global_scale(), 1.0f);
  EXPECT_FLOAT_EQ(wheel_after_text, 1.0f);

  // When hovered and not editing text, Ctrl+Wheel zooms and consumes wheel.
  const float wheel_after_zoom =
      run_frame(ImVec2(100.0f, 100.0f), 1.0f, true, false);
  EXPECT_NEAR(canvas.global_scale(), 1.15f, 1e-5f);
  EXPECT_FLOAT_EQ(wheel_after_zoom, 0.0f);

  // When pointer leaves the canvas, Ctrl+Wheel does not zoom it.
  const float scale_before_leave = canvas.global_scale();
  run_frame(ImVec2(500.0f, 400.0f), 0.0f, false, false);
  run_frame(ImVec2(500.0f, 400.0f), 1.0f, true, false);
  EXPECT_FLOAT_EQ(canvas.global_scale(), scale_before_leave);
}

TEST(PixelHoverIntentTest, RequiresDwellBeforeTooltipAndResetsOnMove) {
  editor::PixelHoverIntentTracker tracker;
  EXPECT_DOUBLE_EQ(tracker.dwell_seconds, 0.25);

  // First frame on pixel (4, 8): starts dwell timer, does not pop tooltip yet.
  EXPECT_FALSE(tracker.Update(true, 4, 8, 10.00));
  EXPECT_FALSE(tracker.Update(true, 4, 8, 10.20));

  // Once dwell >= 250ms on the same pixel, hover intent activates.
  EXPECT_TRUE(tracker.Update(true, 4, 8, 10.26));

  // Moving to another pixel resets dwell immediately.
  EXPECT_FALSE(tracker.Update(true, 5, 8, 10.30));
  EXPECT_FALSE(tracker.Update(true, 5, 8, 10.50));
  EXPECT_TRUE(tracker.Update(true, 5, 8, 10.56));

  // Leaving the canvas clears hover intent.
  EXPECT_FALSE(tracker.Update(false, 5, 8, 10.60));
  EXPECT_FALSE(tracker.active);

  // Explicit Alt-peek bypasses the dwell delay immediately.
  EXPECT_TRUE(tracker.Update(true, 9, 12, 11.00, /*bypass_dwell=*/true));
}

}  // namespace yaze::test
