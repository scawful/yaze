#include "app/gui/widgets/resize_handles.h"

#include <gtest/gtest.h>

#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/widgets/panel_splitter.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze {
namespace gui {
namespace {

using panel_splitter_internal::ResolveHitSlop;
using resize_handles_internal::ApplyDragDelta;
using resize_handles_internal::ExceedsDragDeadband;
using resize_handles_internal::GetDefaultHandleColor;
using resize_handles_internal::HitTestZone;
using resize_handles_internal::ResolveHitTestSize;
using resize_handles_internal::SnapCoord;

class ResizeHandlesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    IMGUI_CHECKVERSION();
    resize_handles_internal::ResetDragStateForTest();
    panel_splitter_internal::ResetDragStateForTest();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigInputTrickleEventQueue = false;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();
  }

  void TearDown() override {
    resize_handles_internal::ResetDragStateForTest();
    panel_splitter_internal::ResetDragStateForTest();
    ImGui::EndFrame();
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }

  void NextFrame() {
    ImGui::EndFrame();
    ImGui::NewFrame();
  }

  ImGuiContext* context_ = nullptr;
};

TEST_F(ResizeHandlesTest, HandleMaskCornersOnlyRejectsEdgeHits) {
  const ImRect rect(100.0f, 100.0f, 200.0f, 200.0f);
  // Mouse in the middle of the top edge (not a corner).
  EXPECT_EQ(
      HitTestZone(ImVec2(150.0f, 100.0f), rect, HandleMask::kCorners, 8.0f),
      HandleZone::kNone);
  // Corners still hit.
  EXPECT_EQ(
      HitTestZone(ImVec2(100.0f, 100.0f), rect, HandleMask::kCorners, 8.0f),
      HandleZone::kNW);
  EXPECT_EQ(
      HitTestZone(ImVec2(200.0f, 200.0f), rect, HandleMask::kCorners, 8.0f),
      HandleZone::kSE);
}

TEST_F(ResizeHandlesTest, HandleMaskEdgesOnlyRejectsCornerHits) {
  const ImRect rect(100.0f, 100.0f, 200.0f, 200.0f);
  // Corner hit under edges-only mask returns none.
  EXPECT_EQ(HitTestZone(ImVec2(100.0f, 100.0f), rect, HandleMask::kEdges, 8.0f),
            HandleZone::kNone);
  // Edge midpoint still hits.
  EXPECT_EQ(HitTestZone(ImVec2(150.0f, 100.0f), rect, HandleMask::kEdges, 8.0f),
            HandleZone::kN);
  EXPECT_EQ(HitTestZone(ImVec2(150.0f, 200.0f), rect, HandleMask::kEdges, 8.0f),
            HandleZone::kS);
  EXPECT_EQ(HitTestZone(ImVec2(100.0f, 150.0f), rect, HandleMask::kEdges, 8.0f),
            HandleZone::kW);
  EXPECT_EQ(HitTestZone(ImVec2(200.0f, 150.0f), rect, HandleMask::kEdges, 8.0f),
            HandleZone::kE);
}

TEST_F(ResizeHandlesTest, HandleMaskAllHitsAllEightZones) {
  const ImRect rect(100.0f, 100.0f, 200.0f, 200.0f);
  EXPECT_EQ(HitTestZone(ImVec2(100.0f, 100.0f), rect, HandleMask::kAll, 8.0f),
            HandleZone::kNW);
  EXPECT_EQ(HitTestZone(ImVec2(200.0f, 100.0f), rect, HandleMask::kAll, 8.0f),
            HandleZone::kNE);
  EXPECT_EQ(HitTestZone(ImVec2(100.0f, 200.0f), rect, HandleMask::kAll, 8.0f),
            HandleZone::kSW);
  EXPECT_EQ(HitTestZone(ImVec2(200.0f, 200.0f), rect, HandleMask::kAll, 8.0f),
            HandleZone::kSE);
  EXPECT_EQ(HitTestZone(ImVec2(150.0f, 100.0f), rect, HandleMask::kAll, 8.0f),
            HandleZone::kN);
  EXPECT_EQ(HitTestZone(ImVec2(150.0f, 200.0f), rect, HandleMask::kAll, 8.0f),
            HandleZone::kS);
  EXPECT_EQ(HitTestZone(ImVec2(100.0f, 150.0f), rect, HandleMask::kAll, 8.0f),
            HandleZone::kW);
  EXPECT_EQ(HitTestZone(ImVec2(200.0f, 150.0f), rect, HandleMask::kAll, 8.0f),
            HandleZone::kE);
}

TEST_F(ResizeHandlesTest, SnapRoundsToNearestMultiple) {
  EXPECT_FLOAT_EQ(SnapCoord(14.0f, 8.0f), 16.0f);
  EXPECT_FLOAT_EQ(SnapCoord(3.0f, 8.0f), 0.0f);
  // std::round is half-away-from-zero, so 4 → 8 (not 0).
  EXPECT_FLOAT_EQ(SnapCoord(4.0f, 8.0f), 8.0f);
  EXPECT_FLOAT_EQ(SnapCoord(5.0f, 8.0f), 8.0f);
  EXPECT_FLOAT_EQ(SnapCoord(-14.0f, 8.0f), -16.0f);
  // snap <= 0 is a no-op.
  EXPECT_FLOAT_EQ(SnapCoord(7.3f, 0.0f), 7.3f);
  EXPECT_FLOAT_EQ(SnapCoord(7.3f, -1.0f), 7.3f);
}

TEST_F(ResizeHandlesTest, MinSizeClampPreventsInvertedRect) {
  // Drag the NW corner past the SE corner with a huge positive delta.
  ImRect rect(0.0f, 0.0f, 100.0f, 100.0f);
  ApplyDragDelta(&rect, HandleZone::kNW, ImVec2(300.0f, 300.0f), 0.0f, 4.0f,
                 4.0f);
  // NW is clamped so the rect preserves the 4x4 minimum.
  EXPECT_FLOAT_EQ(rect.Max.x - rect.Min.x, 4.0f);
  EXPECT_FLOAT_EQ(rect.Max.y - rect.Min.y, 4.0f);
  EXPECT_FLOAT_EQ(rect.Max.x, 100.0f);  // SE anchor untouched
  EXPECT_FLOAT_EQ(rect.Max.y, 100.0f);
  EXPECT_FLOAT_EQ(rect.Min.x, 96.0f);  // NW pushed to the min distance
  EXPECT_FLOAT_EQ(rect.Min.y, 96.0f);
}

TEST_F(ResizeHandlesTest, MinSizeClampWorksOnSECorner) {
  // Drag SE inward past NW with a huge negative delta.
  ImRect rect(0.0f, 0.0f, 100.0f, 100.0f);
  ApplyDragDelta(&rect, HandleZone::kSE, ImVec2(-300.0f, -300.0f), 0.0f, 4.0f,
                 4.0f);
  EXPECT_FLOAT_EQ(rect.Max.x - rect.Min.x, 4.0f);
  EXPECT_FLOAT_EQ(rect.Max.y - rect.Min.y, 4.0f);
  EXPECT_FLOAT_EQ(rect.Min.x, 0.0f);  // NW anchor untouched
  EXPECT_FLOAT_EQ(rect.Min.y, 0.0f);
  EXPECT_FLOAT_EQ(rect.Max.x, 4.0f);
  EXPECT_FLOAT_EQ(rect.Max.y, 4.0f);
}

TEST_F(ResizeHandlesTest, EdgeDragMovesOnlyOneAxis) {
  ImRect rect(0.0f, 0.0f, 100.0f, 100.0f);
  ApplyDragDelta(&rect, HandleZone::kE, ImVec2(10.0f, 20.0f), 0.0f, 4.0f, 4.0f);
  EXPECT_FLOAT_EQ(rect.Max.x, 110.0f);  // moved
  EXPECT_FLOAT_EQ(rect.Max.y, 100.0f);  // untouched
  EXPECT_FLOAT_EQ(rect.Min.x, 0.0f);
  EXPECT_FLOAT_EQ(rect.Min.y, 0.0f);
}

TEST_F(ResizeHandlesTest, SnapAppliedDuringDrag) {
  ImRect rect(0.0f, 0.0f, 100.0f, 100.0f);
  ApplyDragDelta(&rect, HandleZone::kSE, ImVec2(3.0f, 11.0f), 8.0f, 4.0f, 4.0f);
  // 100 + 3 = 103 → snaps to 104; 100 + 11 = 111 → snaps to 112.
  EXPECT_FLOAT_EQ(rect.Max.x, 104.0f);
  EXPECT_FLOAT_EQ(rect.Max.y, 112.0f);
}

TEST_F(ResizeHandlesTest, DefaultColorComesFromTheme) {
  const Color expected = ThemeManager::Get().GetCurrentTheme().selection_handle;
  const ImVec4 actual = GetDefaultHandleColor();
  EXPECT_FLOAT_EQ(actual.x, expected.red);
  EXPECT_FLOAT_EQ(actual.y, expected.green);
  EXPECT_FLOAT_EQ(actual.z, expected.blue);
  EXPECT_FLOAT_EQ(actual.w, expected.alpha);
}

TEST_F(ResizeHandlesTest, RectIsUntouchedWhenNoMouseInteraction) {
  ASSERT_TRUE(ImGui::Begin("root"));
  ImRect rect(10.0f, 20.0f, 110.0f, 120.0f);
  const ImRect before = rect;
  const bool committed = ResizeHandles(&rect);
  EXPECT_FALSE(committed);
  EXPECT_FLOAT_EQ(rect.Min.x, before.Min.x);
  EXPECT_FLOAT_EQ(rect.Min.y, before.Min.y);
  EXPECT_FLOAT_EQ(rect.Max.x, before.Max.x);
  EXPECT_FLOAT_EQ(rect.Max.y, before.Max.y);
  ImGui::End();
}

TEST_F(ResizeHandlesTest, ApplyDragWithNoneZoneIsNoop) {
  ImRect rect(0.0f, 0.0f, 100.0f, 100.0f);
  const ImRect before = rect;
  ApplyDragDelta(&rect, HandleZone::kNone, ImVec2(50.0f, 50.0f), 0.0f, 4.0f,
                 4.0f);
  EXPECT_FLOAT_EQ(rect.Min.x, before.Min.x);
  EXPECT_FLOAT_EQ(rect.Min.y, before.Min.y);
  EXPECT_FLOAT_EQ(rect.Max.x, before.Max.x);
  EXPECT_FLOAT_EQ(rect.Max.y, before.Max.y);
}

TEST_F(ResizeHandlesTest, TouchHitSlopExpandsHitTargetWithoutChangingVisual) {
  // Normal desktop keeps exact visual handle size.
  EXPECT_FLOAT_EQ(ResolveHitTestSize(8.0f, -1.0f, false), 8.0f);
  // Touch / comfortable density expands hit box to at least 24px.
  EXPECT_GE(ResolveHitTestSize(8.0f, -1.0f, true), 24.0f);
  // Explicit slop adds symmetrically on both sides.
  EXPECT_FLOAT_EQ(ResolveHitTestSize(8.0f, 6.0f, false), 20.0f);

  // Off-edge point 10px from SE corner misses 8px hit size, hits 24px touch.
  const ImRect rect(100.0f, 100.0f, 200.0f, 200.0f);
  EXPECT_EQ(HitTestZone(ImVec2(210.0f, 210.0f), rect, HandleMask::kAll, 8.0f),
            HandleZone::kNone);
  EXPECT_EQ(HitTestZone(ImVec2(210.0f, 210.0f), rect, HandleMask::kAll,
                        ResolveHitTestSize(8.0f, -1.0f, true)),
            HandleZone::kSE);

  EXPECT_FALSE(ExceedsDragDeadband(ImVec2(100, 100), ImVec2(102, 101), 3.0f));
  EXPECT_TRUE(ExceedsDragDeadband(ImVec2(100, 100), ImVec2(103, 100), 3.0f));
}

TEST_F(ResizeHandlesTest,
       DragDeadbandHysteresisAndEscCancelRestorePreDragRect) {
  ImGuiIO& io = ImGui::GetIO();
  ImRect rect(100.0f, 100.0f, 200.0f, 200.0f);
  ResizeHandleStyle style;
  style.handle_size = 8.0f;
  style.drag_deadband = 4.0f;

  auto run_frame = [&]() {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(600, 600));
    EXPECT_TRUE(ImGui::Begin("ResizeHost"));
    const bool committed =
        ResizeHandles(&rect, HandleMask::kAll, 0.0f, 777, style);
    ImGui::End();
    return committed;
  };

  // Frame 1: press on SE corner at (200, 200).
  io.AddMousePosEvent(200.0f, 200.0f);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  NextFrame();
  EXPECT_FALSE(run_frame());
  EXPECT_FLOAT_EQ(rect.Max.x, 200.0f);
  EXPECT_FLOAT_EQ(rect.Max.y, 200.0f);

  // Frame 2: sub-deadband jitter (+2px) must not mutate rect.
  io.AddMousePosEvent(202.0f, 201.0f);
  NextFrame();
  EXPECT_FALSE(run_frame());
  EXPECT_FLOAT_EQ(rect.Max.x, 200.0f);
  EXPECT_FLOAT_EQ(rect.Max.y, 200.0f);

  // Frame 3: drag past deadband (+20px) mutates rect smoothly.
  io.AddMousePosEvent(220.0f, 215.0f);
  NextFrame();
  EXPECT_FALSE(run_frame());
  EXPECT_FLOAT_EQ(rect.Max.x, 220.0f);
  EXPECT_FLOAT_EQ(rect.Max.y, 215.0f);

  // Frame 4: press Escape during active drag restores exact pre-drag rect.
  io.AddKeyEvent(ImGuiKey_Escape, true);
  NextFrame();
  EXPECT_FALSE(run_frame());
  EXPECT_FLOAT_EQ(rect.Min.x, 100.0f);
  EXPECT_FLOAT_EQ(rect.Min.y, 100.0f);
  EXPECT_FLOAT_EQ(rect.Max.x, 200.0f);
  EXPECT_FLOAT_EQ(rect.Max.y, 200.0f);

  // Frame 5: releasing mouse after Esc cancel does not commit.
  io.AddKeyEvent(ImGuiKey_Escape, false);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  NextFrame();
  EXPECT_FALSE(run_frame());
  EXPECT_FLOAT_EQ(rect.Max.x, 200.0f);
}

TEST_F(ResizeHandlesTest, PanelSplitterTouchHitSlopHysteresisAndEscCancel) {
  EXPECT_FLOAT_EQ(ResolveHitSlop(6.0f, -1.0f, false), 0.0f);
  EXPECT_FLOAT_EQ(ResolveHitSlop(6.0f, -1.0f, true), 7.0f);
  EXPECT_FLOAT_EQ(ResolveHitSlop(6.0f, 4.0f, false), 4.0f);

  ImGuiIO& io = ImGui::GetIO();
  float panel_width = 240.0f;
  VerticalPanelSplitterOptions opts;
  opts.width = 6.0f;
  opts.hit_slop = 6.0f;
  opts.drag_deadband = 4.0f;
  opts.show_width_tooltip = false;

  auto run_splitter = [&]() {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(600, 400));
    EXPECT_TRUE(ImGui::Begin(
        "SplitterHost", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar));
    const PanelSplitterResult res =
        DrawVerticalPanelSplitterAt("##TestSplit", ImVec2(240.0f, 40.0f),
                                    200.0f, &panel_width, 120.0f, 400.0f, opts);
    ImGui::End();
    return res;
  };

  // Warm up one frame so ImGui registers SplitterHost for hover hit-testing.
  io.AddMousePosEvent(250.0f, 100.0f);
  run_splitter();
  NextFrame();

  // Hover & press inside expanded hit slop (4px right of the 6px visual strip).
  auto res = run_splitter();
  EXPECT_TRUE(res.hovered);

  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  NextFrame();
  res = run_splitter();
  EXPECT_TRUE(res.active);
  EXPECT_FALSE(res.dragging);
  EXPECT_FLOAT_EQ(panel_width, 240.0f);

  // Sub-deadband movement (+2px) does not mutate panel_width.
  io.AddMousePosEvent(252.0f, 100.0f);
  NextFrame();
  res = run_splitter();
  EXPECT_FALSE(res.dragging);
  EXPECT_FLOAT_EQ(panel_width, 240.0f);

  // Dragging past deadband (+30px) updates panel_width smoothly.
  io.AddMousePosEvent(280.0f, 100.0f);
  NextFrame();
  res = run_splitter();
  EXPECT_TRUE(res.dragging);
  EXPECT_FLOAT_EQ(panel_width, 270.0f);

  // Pressing Escape cancels drag and restores original 240px width.
  io.AddKeyEvent(ImGuiKey_Escape, true);
  NextFrame();
  res = run_splitter();
  EXPECT_TRUE(res.cancelled);
  EXPECT_FLOAT_EQ(panel_width, 240.0f);

  io.AddKeyEvent(ImGuiKey_Escape, false);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  NextFrame();
  res = run_splitter();
  EXPECT_FLOAT_EQ(panel_width, 240.0f);
}

}  // namespace
}  // namespace gui
}  // namespace yaze
