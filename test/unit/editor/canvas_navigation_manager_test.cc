#include "app/editor/overworld/canvas/canvas_navigation_manager.h"

#include <cmath>
#include <limits>
#include <memory>

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze::editor {
namespace {

// ---------------------------------------------------------------------------
// Test fixture for CanvasNavigationManager.
//
// Wires a real gui::Canvas for zoom/scale tests and lightweight stubs for
// callbacks. The Overworld pointer is left null in zoom-only tests since
// ZoomIn/ZoomOut/ResetOverworldView never dereference it.
// ---------------------------------------------------------------------------
class CanvasNavigationManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    canvas_.Init("test_nav_canvas", ImVec2(4096, 4096));
    // Set initial scale to 1.0
    canvas_.set_global_scale(1.0f);

    ctx_.ow_map_canvas = &canvas_;

    // Mode / lock state defaults
    current_mode_ = EditingMode::MOUSE;
    current_map_lock_ = false;
    is_dragging_entity_ = false;
    current_map_ = 0;
    current_world_ = 0;
    current_parent_ = 0;
    current_tile16_ = 0;

    ctx_.current_mode = &current_mode_;
    ctx_.current_map_lock = &current_map_lock_;
    ctx_.is_dragging_entity = &is_dragging_entity_;
    ctx_.current_map = &current_map_;
    ctx_.current_world = &current_world_;
    ctx_.current_parent = &current_parent_;
    ctx_.current_tile16 = &current_tile16_;
    ctx_.blockset_selector = &blockset_selector_;

    manager_.Initialize(ctx_, callbacks_);
  }

  gui::Canvas canvas_;
  CanvasNavigationContext ctx_{};
  CanvasNavigationCallbacks callbacks_{};  // All null by default.
  CanvasNavigationManager manager_;

  // Mutable state backing
  EditingMode current_mode_;
  bool current_map_lock_;
  bool is_dragging_entity_;
  int current_map_;
  int current_world_;
  int current_parent_;
  int current_tile16_;
  std::unique_ptr<gui::TileSelectorWidget> blockset_selector_;
};

class CanvasMapTrackingTest : public CanvasNavigationManagerTest {
 protected:
  void SetUp() override {
    CanvasNavigationManagerTest::SetUp();
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    overworld_ = std::make_unique<zelda3::Overworld>(&rom_);
    auto& maps = const_cast<std::vector<zelda3::OverworldMap>&>(
        overworld_->overworld_maps());
    maps.reserve(zelda3::kNumOverworldMaps);
    for (int i = 0; i < zelda3::kNumOverworldMaps; ++i) {
      maps.emplace_back(i, &rom_);
      maps.back().SetAsSmallMap(i);
    }
    ctx_.overworld = overworld_.get();
    ctx_.hovered_map = &hovered_map_;
    manager_.Initialize(ctx_, callbacks_);
  }
  Rom rom_;
  std::unique_ptr<zelda3::Overworld> overworld_;
  int hovered_map_ = -1;
};

TEST_F(CanvasMapTrackingTest, HoverTracksMapWithoutChangingEditedMap) {
  int screen = 1;
  for (auto mode :
       {EditingMode::MOUSE, EditingMode::DRAW_TILE, EditingMode::FILL_TILE}) {
    current_mode_ = mode;
    ASSERT_EQ(manager_.TrackMapAtCanvasPosition(ImVec2(screen * 512 + 8, 8)),
              screen);
    EXPECT_EQ(hovered_map_, screen);
    EXPECT_EQ(current_map_, 0);
    EXPECT_EQ(current_parent_, 0);
    ++screen;
  }
}

TEST_F(CanvasMapTrackingTest, PinDoesNotBlockHoverHighlight) {
  current_map_lock_ = true;
  manager_.TrackMapAtCanvasPosition(ImVec2(520, 8));
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(hovered_map_, 1);
  current_map_lock_ = false;
  manager_.TrackMapAtCanvasPosition(ImVec2(520, 8));
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(hovered_map_, 1);
}

TEST_F(CanvasMapTrackingTest, ExplicitClickSelectsHoveredMapThroughPin) {
  current_map_lock_ = true;
  manager_.TrackMapAtCanvasPosition(ImVec2(520, 8));
  ASSERT_EQ(current_map_, 0);
  ASSERT_EQ(hovered_map_, 1);
  bool respected_pin = true;
  callbacks_.select_map_for_editing = [&](int map, bool respect_pin) {
    respected_pin = respect_pin;
    current_map_ = map;
  };
  manager_.Initialize(ctx_, callbacks_);
  EXPECT_TRUE(manager_.SelectMapUnderCursor());
  EXPECT_EQ(current_map_, 1);
  EXPECT_FALSE(respected_pin);
  EXPECT_TRUE(current_map_lock_);  // The pin now holds the clicked map.
}

TEST_F(CanvasMapTrackingTest, EntityDragHoverDoesNotChangeEditedMap) {
  is_dragging_entity_ = true;
  manager_.TrackMapAtCanvasPosition(ImVec2(520, 8));
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(hovered_map_, 1);
  is_dragging_entity_ = false;
  manager_.TrackMapAtCanvasPosition(ImVec2(520, 8));
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(hovered_map_, 1);
}

TEST_F(CanvasMapTrackingTest, RepeatedHoverDoesNotSelect) {
  int selections = 0;
  callbacks_.select_map_for_editing = [&](int map, bool) {
    ++selections;
    current_map_ = map;
  };
  manager_.Initialize(ctx_, callbacks_);
  manager_.TrackMapAtCanvasPosition(ImVec2(520, 8));
  manager_.TrackMapAtCanvasPosition(ImVec2(530, 8));
  EXPECT_EQ(selections, 0);
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(hovered_map_, 1);
}

TEST_F(CanvasMapTrackingTest, ZoomedCoordinatesRespectWorldAndScreenEdges) {
  canvas_.set_global_scale(0.5f);
  current_world_ = 1;
  EXPECT_EQ(manager_.TrackMapAtCanvasPosition(ImVec2(255.5f, 1)), 0x40);
  EXPECT_EQ(hovered_map_, 0x40);
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(current_world_, 1);
  EXPECT_EQ(manager_.TrackMapAtCanvasPosition(ImVec2(256, 1)), 0x41);
  EXPECT_EQ(hovered_map_, 0x41);
  EXPECT_EQ(current_map_, 0);
  current_world_ = 2;
  EXPECT_EQ(manager_.TrackMapAtCanvasPosition(ImVec2(256, 256)), 0x89);
  EXPECT_EQ(hovered_map_, 0x89);
  EXPECT_EQ(current_map_, 0);
}

TEST_F(CanvasMapTrackingTest, ChildScreenClickSelectsPhysicalMapAndParent) {
  overworld_->mutable_overworld_map(9)->SetAsLargeMap(0, 3);
  EXPECT_EQ(manager_.TrackMapAtCanvasPosition(ImVec2(520, 520)), 9);
  EXPECT_EQ(hovered_map_, 9);
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(current_parent_, 0);
  EXPECT_TRUE(manager_.SelectMapUnderCursor());
  EXPECT_EQ(current_map_, 9);
  EXPECT_EQ(current_parent_, 0);
}

TEST_F(CanvasMapTrackingTest, InvalidCoordinatesClearHoverWithoutRetargeting) {
  manager_.TrackMapAtCanvasPosition(ImVec2(520, 8));
  EXPECT_EQ(hovered_map_, 1);
  EXPECT_EQ(current_map_, 0);
  for (auto pos :
       {ImVec2(-0.5f, 8), ImVec2(8, -0.5f), ImVec2(4096, 8), ImVec2(8, 4096),
        ImVec2(std::numeric_limits<float>::quiet_NaN(), 8)}) {
    EXPECT_FALSE(manager_.TrackMapAtCanvasPosition(pos));
    EXPECT_EQ(hovered_map_, -1);
    EXPECT_EQ(current_map_, 0);
  }
}

TEST_F(CanvasMapTrackingTest, UnallocatedSpecialWorldRowsDoNotSelectAMap) {
  current_world_ = 2;
  EXPECT_EQ(manager_.TrackMapAtCanvasPosition(ImVec2(8, 8)), 0x80);
  EXPECT_EQ(hovered_map_, 0x80);
  EXPECT_EQ(current_map_, 0);
  EXPECT_FALSE(manager_.TrackMapAtCanvasPosition(ImVec2(8, 2048)));
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(hovered_map_, -1);
}

TEST_F(CanvasMapTrackingTest, ProjectTerrainTracksWithoutChangingRomSelection) {
  callbacks_.displayed_map_count = [] {
    return 192;
  };
  callbacks_.is_project_terrain_map = [](int id) {
    return id >= 0xA0 && id < 0xC0;
  };
  manager_.Initialize(ctx_, callbacks_);
  current_world_ = 2;
  overworld_->set_current_map(0x80);
  overworld_->set_current_world(2);
  canvas_.set_global_scale(0.5f);

  for (int map : {0xA0, 0xA1, 0xA8, 0xBF}) {
    const int local = map - 0x80;
    EXPECT_EQ(manager_.TrackMapAtCanvasPosition(
                  ImVec2((local % 8) * 256 + 4, (local / 8) * 256 + 4)),
              map);
    EXPECT_EQ(hovered_map_, map);
    EXPECT_EQ(current_map_, 0);
    EXPECT_EQ(current_parent_, 0);
    EXPECT_EQ(overworld_->current_map_id(), 0x80);
    EXPECT_EQ(overworld_->overworld_map(map), nullptr);
  }
  current_map_lock_ = true;
  manager_.TrackMapAtCanvasPosition(ImVec2(4, 1028));
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(hovered_map_, 0xA0);
  EXPECT_TRUE(manager_.SelectMapUnderCursor());
  EXPECT_EQ(current_map_, 0xA0);
  EXPECT_EQ(overworld_->current_map_id(), 0x80);

  current_map_lock_ = false;
  manager_.TrackMapAtCanvasPosition(ImVec2(260, 4));
  EXPECT_EQ(hovered_map_, 0x81);
  EXPECT_EQ(current_map_, 0xA0);
  EXPECT_EQ(overworld_->current_map_id(), 0x80);
  EXPECT_EQ(overworld_->inspected_map_count(), 160);
}

TEST_F(CanvasMapTrackingTest, DisplayCountAloneCannotSelectMissingRomMaps) {
  callbacks_.displayed_map_count = [] {
    return 192;
  };
  manager_.Initialize(ctx_, callbacks_);
  current_world_ = 2;
  EXPECT_FALSE(manager_.TrackMapAtCanvasPosition(ImVec2(8, 2048)));
  EXPECT_EQ(hovered_map_, -1);
  EXPECT_EQ(current_map_, 0);
}

TEST_F(CanvasMapTrackingTest, ProjectTerrainHoverSkipsRomBuildAndTextures) {
  ImGuiContext* context = ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800, 700);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  auto bitmaps =
      std::make_unique<std::array<gfx::Bitmap, zelda3::kExpandedMapCount>>();
  ctx_.maps_bmp = bitmaps.get();
  ctx_.rom = &rom_;
  callbacks_.displayed_map_count = [] {
    return 192;
  };
  callbacks_.is_project_terrain_map = [](int id) {
    return id >= 0xA0 && id < 0xC0;
  };
  int texture_requests = 0;
  int project_texture_requests = 0;
  callbacks_.ensure_map_texture = [&](int id) {
    ++texture_requests;
    if (id >= 0xA0 && id < 0xC0) {
      ++project_texture_requests;
    }
  };
  manager_.Initialize(ctx_, callbacks_);
  current_world_ = 2;
  overworld_->set_current_map(0x80);
  canvas_.set_global_scale(0.125f);
  // A0 is visible below the legacy four rows at this zoom. Exercise the
  // rendering path as well as tracking: it formerly dereferenced a null map.
  for (int frame = 0; frame < 3; ++frame) {
    io.MousePos = ImVec2(40, 300);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(700, 650));
    ImGui::Begin("Project terrain hover");
    canvas_.DrawBackground(ImVec2(4096, 4096));
    EXPECT_TRUE(manager_.CheckForCurrentMap().ok());
    if (frame == 2) {
      EXPECT_TRUE(canvas_.IsMouseHovering());
      EXPECT_EQ(hovered_map_, 0xA0);
      EXPECT_EQ(current_map_, 0);
      EXPECT_EQ(current_parent_, 0);
    }
    ImGui::End();
    ImGui::Render();
  }
  // The selected ROM map may refresh. The project screen under the cursor
  // must not, and hover must not build any ROM map.
  EXPECT_EQ(project_texture_requests, 0);
  EXPECT_GT(texture_requests, 0);
  EXPECT_EQ(overworld_->current_map_id(), 0x80);
  EXPECT_EQ(overworld_->overworld_maps().size(), 160u);
  for (const auto& map : overworld_->overworld_maps()) {
    EXPECT_FALSE(map.is_built());
  }
  ImGui::DestroyContext(context);
}

TEST_F(CanvasNavigationManagerTest, ProjectTerrainCenterAndFitUseEightRows) {
  ImGuiContext* context = ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1400, 1000);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  callbacks_.displayed_map_count = [] {
    return 192;
  };
  manager_.Initialize(ctx_, callbacks_);
  current_world_ = 2;
  manager_.CenterOnMap(0xBF);
  for (int frame = 0; frame < 3; ++frame) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(1300, 900));
    ImGui::Begin("Project terrain navigation");
    manager_.BeginCanvasViewport();
    ImGui::BeginChild("Map viewport", ImVec2(1100, 700), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);
    manager_.EndCanvasViewport(false);
    ImGui::Dummy(ImVec2(4096, 4096));
    if (frame == 2) {
      const auto* window = ImGui::GetCurrentWindow();
      // BF reaches the bottom edge; centering clamps to the content bounds.
      EXPECT_NEAR(window->Scroll.y + window->InnerRect.GetHeight(), 4096.0f,
                  1.0f);
      manager_.ZoomToFit();
      EXPECT_NEAR(canvas_.global_scale(),
                  window->InnerRect.GetHeight() / 4096.0f, 0.001f);
    }
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
  }
  ImGui::DestroyContext(context);
}

// ===========================================================================
// ZoomIn / ZoomOut
// ===========================================================================

TEST_F(CanvasNavigationManagerTest, ZoomInStepsThroughPixelPerfectStops) {
  canvas_.set_global_scale(1.0f);
  manager_.ZoomIn();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.25f);
  manager_.ZoomIn();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.5f);
  manager_.ZoomIn();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.75f);
  manager_.ZoomIn();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 2.0f);
}

TEST_F(CanvasNavigationManagerTest, ZoomOutStepsThroughPixelPerfectStops) {
  // Start at 200% and step smoothly down through 100% (1:1) to 25%.
  canvas_.set_global_scale(2.0f);
  manager_.Initialize(ctx_, callbacks_);

  const std::array<float, 10> expected = {1.75f, 1.5f,  1.25f, 1.0f,  0.85f,
                                          0.75f, 0.67f, 0.5f,  0.33f, 0.25f};
  for (float stop : expected) {
    manager_.ZoomOut();
    EXPECT_FLOAT_EQ(canvas_.global_scale(), stop);
  }
  // Stepping out from the lowest stop holds at 25%.
  manager_.ZoomOut();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 0.25f);
}

TEST_F(CanvasNavigationManagerTest, ZoomInClampsToMax) {
  canvas_.set_global_scale(kOverworldMaxZoom);
  manager_.Initialize(ctx_, callbacks_);

  manager_.ZoomIn();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), kOverworldMaxZoom);
}

TEST_F(CanvasNavigationManagerTest, ZoomOutClampsToMin) {
  canvas_.set_global_scale(kOverworldMinZoom);
  manager_.Initialize(ctx_, callbacks_);

  manager_.ZoomOut();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), kOverworldMinZoom);
}

TEST_F(CanvasNavigationManagerTest, ZoomInFromBelowLowestStopSnapsTo25Percent) {
  canvas_.set_global_scale(kOverworldMinZoom);
  manager_.Initialize(ctx_, callbacks_);

  manager_.ZoomIn();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 0.25f);
}

TEST_F(CanvasNavigationManagerTest, ZoomInFromJustBelowMaxClampsExactly) {
  canvas_.set_global_scale(4.5f);
  manager_.Initialize(ctx_, callbacks_);

  manager_.ZoomIn();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), kOverworldMaxZoom);
}

TEST_F(CanvasNavigationManagerTest, ZoomOutFromFractionalScaleSnapsDown) {
  canvas_.set_global_scale(1.35f);
  manager_.Initialize(ctx_, callbacks_);

  manager_.ZoomOut();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.25f);
  manager_.ZoomOut();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);
}

TEST_F(CanvasNavigationManagerTest, MultipleZoomInStepsAccumulate) {
  canvas_.set_global_scale(kOverworldZoomStops.front());
  manager_.Initialize(ctx_, callbacks_);

  bool hit_true_size = false;
  for (size_t i = 1; i < kOverworldZoomStops.size(); ++i) {
    manager_.ZoomIn();
    EXPECT_FLOAT_EQ(canvas_.global_scale(), kOverworldZoomStops[i]);
    if (std::fabs(canvas_.global_scale() - 1.0f) < 1e-6f) {
      hit_true_size = true;
    }
  }
  EXPECT_TRUE(hit_true_size);
}

TEST(NextOverworldZoomStopTest, CoversFullPixelPerfectLadder) {
  EXPECT_FLOAT_EQ(NextOverworldZoomStop(0.25f, 1), 0.33f);
  EXPECT_FLOAT_EQ(NextOverworldZoomStop(0.85f, 1), 1.0f);
  EXPECT_FLOAT_EQ(NextOverworldZoomStop(1.0f, 1), 1.25f);
  EXPECT_FLOAT_EQ(NextOverworldZoomStop(1.25f, -1), 1.0f);
  EXPECT_FLOAT_EQ(NextOverworldZoomStop(2.0f, 4), 5.0f);
  EXPECT_FLOAT_EQ(NextOverworldZoomStop(
                      5.0f, -static_cast<int>(kOverworldZoomStops.size() - 1)),
                  0.25f);
  EXPECT_FLOAT_EQ(NextOverworldZoomStop(0.15f, 1), 0.25f);
  EXPECT_FLOAT_EQ(NextOverworldZoomStop(0.15f, -1), 0.15f);
}

// ===========================================================================
// Sticky wheel pan and zoom anchoring (pure math, no ImGui frame needed)
// ===========================================================================

TEST(StickyWheelPanTest, MouseNotchMovesOneConsistentStep) {
  StickyWheelPan pan;
  // One notch down at zoom 1: 64px in 8px detents.
  const ImVec2 first = pan.Consume(ImVec2(0, -1), 1 / 60.f, 64.f, 8.f);
  const ImVec2 second = pan.Consume(ImVec2(0, -1), 1 / 60.f, 64.f, 8.f);
  EXPECT_FLOAT_EQ(first.y, 64.f);
  EXPECT_FLOAT_EQ(second.y, 64.f);
  EXPECT_FLOAT_EQ(first.x, 0.f);
  // Wheel up scrolls back toward the origin.
  EXPECT_FLOAT_EQ(pan.Consume(ImVec2(0, 1), 1 / 60.f, 64.f, 8.f).y, -64.f);
}

TEST(StickyWheelPanTest, TrackpadDeltasMoveInWholeDetents) {
  StickyWheelPan pan;
  float moved = 0.f;
  // 0.05 units * 64px = 3.2px per frame: nothing moves until a full detent.
  moved += pan.Consume(ImVec2(0, -0.05f), 1 / 60.f, 64.f, 8.f).y;
  moved += pan.Consume(ImVec2(0, -0.05f), 1 / 60.f, 64.f, 8.f).y;
  EXPECT_FLOAT_EQ(moved, 0.f);
  moved += pan.Consume(ImVec2(0, -0.05f), 1 / 60.f, 64.f, 8.f).y;
  EXPECT_FLOAT_EQ(moved, 8.f);
  // Diagonal input moves both axes (ImGui's default picks only one).
  const ImVec2 both = pan.Consume(ImVec2(-1, -1), 1 / 60.f, 64.f, 8.f);
  EXPECT_GT(both.x, 0.f);
  EXPECT_GT(both.y, 0.f);
}

TEST(StickyWheelPanTest, MomentumTailAndIdleResidualAreDropped) {
  StickyWheelPan pan;
  // Below the deadzone: ignored entirely.
  EXPECT_FLOAT_EQ(pan.Consume(ImVec2(0, -0.01f), 1 / 60.f, 64.f, 8.f).y, 0.f);
  // Leave a 6.4px residual, then stop long enough for it to be discarded.
  EXPECT_FLOAT_EQ(pan.Consume(ImVec2(0, -0.1f), 1 / 60.f, 64.f, 8.f).y, 0.f);
  for (int i = 0; i < 10; ++i) {
    pan.Consume(ImVec2(0, 0), 1 / 60.f, 64.f, 8.f);
  }
  EXPECT_FLOAT_EQ(pan.residual.y, 0.f);
  // A reversal starts from zero instead of paying back leftover travel.
  pan.Consume(ImVec2(0, -0.1f), 1 / 60.f, 64.f, 8.f);
  EXPECT_FLOAT_EQ(pan.Consume(ImVec2(0, 0.2f), 1 / 60.f, 64.f, 8.f).y, -8.f);
}

TEST(ZoomScaleAfterStepsTest, WheelStepIsSmallerAndInverts) {
  EXPECT_LT(kOverworldWheelZoomFactor, kOverworldButtonZoomFactor);
  EXPECT_NEAR(kOverworldWheelZoomFactor, 1.10f, 1e-6f);
  const float up = ZoomScaleAfterSteps(1.5f, 4, kOverworldWheelZoomFactor);
  EXPECT_NEAR(ZoomScaleAfterSteps(up, -4, kOverworldWheelZoomFactor), 1.5f,
              1e-4f);
  // Button steps of 1.25 stay exact in binary floating point.
  EXPECT_FLOAT_EQ(ZoomScaleAfterSteps(1.0f, 3, kOverworldButtonZoomFactor),
                  1.953125f);
}

TEST(OverworldPanSnapTest, FractionalZoomStaysOnWholePixelDetents) {
  const float scale = ZoomScaleAfterSteps(1.0f, 3, kOverworldWheelZoomFactor);
  const float snap = OverworldPanSnapScreenPx(scale);
  const float step = OverworldWheelPanStepPx(scale);
  EXPECT_GE(snap, 1.0f);
  EXPECT_FLOAT_EQ(snap, std::round(snap));
  EXPECT_FLOAT_EQ(std::fmod(step, snap), 0.0f);
  // 1:1 is still one tile8, so existing notch tests keep their 8px detent.
  EXPECT_FLOAT_EQ(OverworldPanSnapScreenPx(1.0f), 8.0f);
  EXPECT_FLOAT_EQ(OverworldWheelPanStepPx(1.0f), 64.0f);
}

TEST(ScrollForZoomAtAnchorTest, KeepsPointUnderAnchorFixed) {
  const ImVec2 scroll(100.f, 50.f);
  const ImVec2 anchor(200.f, 150.f);
  const ImVec2 zoomed = ScrollForZoomAtAnchor(scroll, anchor, 1.f, 2.f);
  // Content point under the anchor: (scroll + anchor) / scale.
  EXPECT_FLOAT_EQ((zoomed.x + anchor.x) / 2.f, (scroll.x + anchor.x) / 1.f);
  EXPECT_FLOAT_EQ((zoomed.y + anchor.y) / 2.f, (scroll.y + anchor.y) / 1.f);
  const ImVec2 same = ScrollForZoomAtAnchor(scroll, anchor, 1.f, 0.f);
  EXPECT_FLOAT_EQ(same.x, scroll.x);
}

TEST_F(CanvasNavigationManagerTest, ResetAndFitRequestsDoNotNeedAFrame) {
  canvas_.set_global_scale(2.5f);
  manager_.ResetOverworldView();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);
  // Without a recorded viewport, fit leaves the scale alone.
  manager_.ZoomToFit();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);
  manager_.CenterOverworldView();
  manager_.CenterOnMap(-1);
}

// ===========================================================================
// ScrollBlocksetCanvasToCurrentTile - null-safety
// ===========================================================================

TEST_F(CanvasNavigationManagerTest, ScrollBlocksetCanvasToCurrentTileNoWidget) {
  // blockset_selector_ is nullptr (default) -- should not crash.
  ASSERT_EQ(blockset_selector_, nullptr);
  manager_.ScrollBlocksetCanvasToCurrentTile();
}

TEST_F(CanvasNavigationManagerTest, StartupCenterWaitsForMeasuredViewport) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800, 600);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  manager_.CenterOnMap(0x39);
  for (int frame = 0; frame < 3; ++frame) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(600, 500));
    ImGui::Begin("Startup map navigation");
    manager_.BeginCanvasViewport();
    ImGui::BeginChild("Map viewport", ImVec2(320, 240), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);
    manager_.EndCanvasViewport(false);
    ImGui::Dummy(ImVec2(4096, 4096));
    if (frame == 2) {
      const auto* window = ImGui::GetCurrentWindow();
      EXPECT_NEAR(window->Scroll.x + window->InnerRect.GetWidth() * 0.5f,
                  768.0f, 1.0f);
      EXPECT_NEAR(window->Scroll.y + window->InnerRect.GetHeight() * 0.5f,
                  3840.0f, 1.0f);
    }
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
  }
  ImGui::DestroyContext(context);
}

TEST_F(CanvasNavigationManagerTest, ExactTileCenterSupersedesQueuedMapCenter) {
  ImGuiContext* context = ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800, 600);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  callbacks_.displayed_map_count = [] {
    return 192;
  };
  manager_.Initialize(ctx_, callbacks_);
  current_world_ = 2;
  canvas_.set_global_scale(1.5f);

  // Map $A9 cell (10,15) uses world Tile16 coordinates (42,175).
  manager_.CenterOnMap(0xA9);
  manager_.CenterOnWorldTile(42, 175);
  for (int frame = 0; frame < 3; ++frame) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(600, 500));
    ImGui::Begin("Proposal cell navigation");
    manager_.BeginCanvasViewport();
    ImGui::BeginChild("Map viewport", ImVec2(320, 240), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);
    manager_.EndCanvasViewport(false);
    ImGui::Dummy(ImVec2(6144, 6144));
    if (frame == 2) {
      const auto* window = ImGui::GetCurrentWindow();
      EXPECT_NEAR(window->Scroll.x + window->InnerRect.GetWidth() * 0.5f,
                  1020.0f, 1.0f);
      EXPECT_NEAR(window->Scroll.y + window->InnerRect.GetHeight() * 0.5f,
                  4212.0f, 1.0f);
      EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.5f);
    }
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
  }
  ImGui::DestroyContext(context);
}

// ===========================================================================
// UpdateBlocksetSelectorState - null-safety
// ===========================================================================

TEST_F(CanvasNavigationManagerTest, UpdateBlocksetSelectorStateNoWidget) {
  // blockset_selector_ is nullptr -- should not crash.
  ASSERT_EQ(blockset_selector_, nullptr);
  manager_.UpdateBlocksetSelectorState();
}

// ===========================================================================
// Initialize
// ===========================================================================

TEST_F(CanvasNavigationManagerTest, InitializeSetsContext) {
  // After Initialize, zoom operations should work correctly -- we already
  // verified this above. This test explicitly checks a second Initialize
  // re-wires context (e.g. different canvas).
  gui::Canvas other_canvas;
  other_canvas.Init("other_canvas", ImVec2(128, 128));
  other_canvas.set_global_scale(2.5f);

  CanvasNavigationContext other_ctx = ctx_;
  other_ctx.ow_map_canvas = &other_canvas;

  manager_.Initialize(other_ctx, callbacks_);
  manager_.ZoomIn();
  EXPECT_FLOAT_EQ(other_canvas.global_scale(), 3.0f);
  // Original canvas unchanged.
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);
}

// Cmd/Ctrl+wheel uses the smaller multiplicative step, keeps sub-notch
// trackpad input, and stays anchored on the cursor. The following pan uses
// whole-pixel tile detents at the new scale.
TEST_F(CanvasNavigationManagerTest,
       WheelZoomIsFinerCursorAnchoredAndTileSnapped) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800, 600);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  struct FrameView {
    ImVec2 scroll{0.0f, 0.0f};
    ImVec2 inner_min{0.0f, 0.0f};
  };
  const auto frame = [&](float wheel, bool zoom_key, ImVec2 mouse) {
    io.AddMousePosEvent(mouse.x, mouse.y);
    if (wheel != 0.0f) {
      io.AddMouseWheelEvent(0.0f, wheel);
    }
    ImGui::NewFrame();
    io.KeyCtrl = zoom_key;
    io.MousePos = mouse;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(600, 500));
    ImGui::Begin("Zoom viewport");
    manager_.BeginCanvasViewport();
    ImGui::BeginChild("Map viewport", ImVec2(320, 240), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    manager_.EndCanvasViewport(true);
    ImGui::Dummy(ImVec2(4096, 4096));
    const ImGuiWindow* window = ImGui::GetCurrentWindow();
    FrameView view;
    view.scroll = window->Scroll;
    view.inner_min = window->InnerRect.Min;
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
    return view;
  };

  const FrameView probed = frame(0.0f, false, ImVec2(200, 200));
  const ImVec2 mouse(probed.inner_min.x + 40.0f, probed.inner_min.y + 30.0f);
  frame(0.0f, false, mouse);  // Records hover for the next frame.
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);

  frame(0.4f, true, mouse);
  const FrameView before_step = frame(0.4f, true, mouse);
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);

  const FrameView anchored = frame(0.4f, true, mouse);
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.25f);
  const ImVec2 anchor(mouse.x - before_step.inner_min.x,
                      mouse.y - before_step.inner_min.y);
  const ImVec2 expected_scroll = ScrollForZoomAtAnchor(
      before_step.scroll, anchor, 1.0f, canvas_.global_scale());
  EXPECT_NEAR(anchored.scroll.x, std::round(expected_scroll.x), 1.0f);
  EXPECT_NEAR(anchored.scroll.y, std::round(expected_scroll.y), 1.0f);

  const float snap = OverworldPanSnapScreenPx(canvas_.global_scale());
  const float step = OverworldWheelPanStepPx(canvas_.global_scale());
  const FrameView panned = frame(-1.0f, false, mouse);
  EXPECT_NEAR(panned.scroll.y - anchored.scroll.y, step, 0.51f);
  EXPECT_FLOAT_EQ(std::fmod(step, snap), 0.0f);

  // SetZoomScale(1.0f) resets back to 100% anchored at viewport center
  // without jumping scroll to (0, 0).
  for (int i = 0; i < 4; ++i) {
    frame(-1.0f, false, mouse);
  }
  const FrameView before_reset = frame(0.0f, false, mouse);
  ASSERT_GT(before_reset.scroll.y, 200.0f);
  manager_.SetZoomScale(1.0f);
  const FrameView after_reset = frame(0.0f, false, mouse);
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);
  EXPECT_GT(after_reset.scroll.y, 0.0f);

  ImGui::DestroyContext(context);
}

// ---------------------------------------------------------------------------
// IsMapSelectClick: which clicks make the map under the cursor current.
// ---------------------------------------------------------------------------

TEST(MapSelectClickTest, PaintToolsSelectOnPlainRightClick) {
  for (EditingMode mode : {EditingMode::DRAW_TILE, EditingMode::FILL_TILE}) {
    MapClickInput input;
    input.mode = mode;
    input.right_clicked = true;
    EXPECT_TRUE(IsMapSelectClick(input));
    input.entity_hovered = true;  // Entities do not intercept paint tools.
    EXPECT_TRUE(IsMapSelectClick(input));
    input.shift = true;  // Shift+right-click opens the map menu instead.
    EXPECT_FALSE(IsMapSelectClick(input));

    MapClickInput left;
    left.mode = mode;
    left.left_released = true;  // Left-click paints; it never selects.
    EXPECT_FALSE(IsMapSelectClick(left));
  }
}

TEST(MapSelectClickTest, SelectToolSelectsOnLeftReleaseWithoutPan) {
  MapClickInput input;
  input.mode = EditingMode::MOUSE;
  input.left_released = true;
  input.left_press_owned = true;
  EXPECT_TRUE(IsMapSelectClick(input));
  input.left_dragged = true;  // A drag pans the view; keep the selection.
  EXPECT_FALSE(IsMapSelectClick(input));
  input.left_dragged = false;
  input.entity_hovered = true;  // Clicks on entities select the entity.
  EXPECT_FALSE(IsMapSelectClick(input));

  MapClickInput right;
  right.mode = EditingMode::MOUSE;
  right.right_clicked = true;  // Right-click opens the menu in Select mode.
  EXPECT_FALSE(IsMapSelectClick(right));
}

// A release selects only when its press also landed on the canvas, on the
// same map: not after a press that dismissed a popup or menu, or that began on
// another window or map, even without passing the drag threshold.
TEST(MapSelectClickTest, SelectToolReleaseNeedsCanvasOwnedPress) {
  MapClickInput input;
  input.mode = EditingMode::MOUSE;
  input.left_released = true;
  input.left_press_owned = false;
  EXPECT_FALSE(IsMapSelectClick(input));
  input.left_press_owned = true;
  EXPECT_TRUE(IsMapSelectClick(input));

  // Paint tools select on the right press itself; press ownership is moot.
  MapClickInput paint;
  paint.mode = EditingMode::DRAW_TILE;
  paint.right_clicked = true;
  EXPECT_TRUE(IsMapSelectClick(paint));
}

TEST_F(CanvasMapTrackingTest, UnifiedModeHoverIdentifiesMapWithoutSelecting) {
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);
  callbacks_.canvas_layout = [&]() {
    return unified;
  };
  manager_.Initialize(ctx_, callbacks_);

  const ImVec2 dw_pos = unified.MapOrigin(0x45);
  ASSERT_EQ(
      manager_.TrackMapAtCanvasPosition(ImVec2(dw_pos.x + 16, dw_pos.y + 16)),
      0x45);
  EXPECT_EQ(hovered_map_, 0x45);
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(current_world_, 0);

  const ImVec2 sp_pos = unified.MapOrigin(0x82);
  ASSERT_EQ(
      manager_.TrackMapAtCanvasPosition(ImVec2(sp_pos.x + 16, sp_pos.y + 16)),
      0x82);
  EXPECT_EQ(hovered_map_, 0x82);
  EXPECT_EQ(current_map_, 0);
  EXPECT_EQ(current_world_, 0);

  // Gutter and south-east quadrant yield nullopt without changing current_map_.
  EXPECT_FALSE(
      manager_.TrackMapAtCanvasPosition(ImVec2(4100, 100)).has_value());
  EXPECT_EQ(hovered_map_, -1);
  EXPECT_EQ(current_map_, 0);
  EXPECT_FALSE(
      manager_.TrackMapAtCanvasPosition(ImVec2(5000, 5000)).has_value());
}

TEST(MapHoverPolicyTest, HoverNeverReplacesTheEditedMap) {
  EXPECT_FALSE(HoverMayReplaceEditedMap(false));
  EXPECT_FALSE(HoverMayReplaceEditedMap(true));
}

TEST(MapHoverPolicyTest, PropertiesFocusIncludesPanelPopupAndText) {
  EXPECT_TRUE(PropertiesSurfaceIsFocused(true, false, ""));
  EXPECT_TRUE(PropertiesSurfaceIsFocused(false, true, "Overworld Canvas"));
  EXPECT_TRUE(PropertiesSurfaceIsFocused(
      false, false, "OverworldSidebar\nTune Map Properties"));
  EXPECT_FALSE(PropertiesSurfaceIsFocused(false, false, "Overworld Canvas"));
}

TEST(CanvasNavigationSetZoomScaleTest,
     UpdatesAndClampsScaleWithoutMeasuredViewport) {
  gui::Canvas canvas("SplitPaneTest", ImVec2(4096.0f, 4096.0f),
                     gui::CanvasGridSize::k64x64);
  int current_map = 0;
  int current_world = 0;
  int current_parent = 0;
  int current_tile16 = 0;
  int hovered_map = -1;
  EditingMode mode = EditingMode::MOUSE;
  bool map_lock = false;
  bool dragging_entity = false;

  CanvasNavigationContext ctx;
  ctx.ow_map_canvas = &canvas;
  ctx.current_map = &current_map;
  ctx.current_world = &current_world;
  ctx.current_parent = &current_parent;
  ctx.current_tile16 = &current_tile16;
  ctx.hovered_map = &hovered_map;
  ctx.current_mode = &mode;
  ctx.current_map_lock = &map_lock;
  ctx.is_dragging_entity = &dragging_entity;

  CanvasNavigationCallbacks callbacks;
  callbacks.displayed_map_count = []() {
    return zelda3::kExpandedMapCount;
  };
  callbacks.canvas_layout = []() {
    return OverworldCanvasLayout(OverworldCanvasLayoutMode::kSplitView);
  };

  CanvasNavigationManager nav;
  nav.Initialize(ctx, callbacks);
  EXPECT_FALSE(nav.viewport_known());

  nav.SetZoomScale(1.75f);
  EXPECT_FLOAT_EQ(canvas.global_scale(), 1.75f);

  nav.SetZoomScale(100.0f);
  EXPECT_FLOAT_EQ(canvas.global_scale(), kOverworldMaxZoom);

  nav.SetZoomScale(0.01f);
  EXPECT_GE(canvas.global_scale(), kUnifiedOverworldMinZoomFloor);
  EXPECT_LE(canvas.global_scale(), kOverworldMinZoom);
}

TEST_F(CanvasMapTrackingTest,
       CheckForCurrentMapKeepsOutlineWhenUnhoveredOrOnUnifiedGutter) {
  ImGuiContext* context = ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(900, 700);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  auto bitmaps =
      std::make_unique<std::array<gfx::Bitmap, zelda3::kExpandedMapCount>>();
  ctx_.maps_bmp = bitmaps.get();
  ctx_.rom = &rom_;
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);
  callbacks_.canvas_layout = [&]() {
    return unified;
  };
  manager_.Initialize(ctx_, callbacks_);
  canvas_.SetCanvasSize(unified.CanvasSize());
  canvas_.set_global_scale(1.0f);

  // Move pointer off the canvas window -> !IsMouseHovering().
  hovered_map_ = 1;
  io.MousePos = ImVec2(850, 650);
  for (int i = 0; i < 2; ++i) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(400, 400));
    ImGui::Begin("UnifiedOutlineHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    canvas_.DrawBackground(unified.CanvasSize());
    const int vtx_before = canvas_.draw_list()->VtxBuffer.Size;
    EXPECT_TRUE(manager_.CheckForCurrentMap().ok());
    EXPECT_GT(canvas_.draw_list()->VtxBuffer.Size, vtx_before);
    EXPECT_EQ(hovered_map_, -1);
    ImGui::End();
    ImGui::Render();
  }

  // Now hover the 32px gutter between Light World and Special World at x=4100.
  canvas_.set_scrolling(ImVec2(-4000.0f, 0.0f));
  hovered_map_ = 1;
  io.MousePos = ImVec2(100.0f + 16.0f, 50.0f);  // -> canvas x ~ 4100
  for (int i = 0; i < 2; ++i) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(400, 400));
    ImGui::Begin("UnifiedOutlineHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    canvas_.DrawBackground(unified.CanvasSize());
    if (i == 1) {
      ASSERT_TRUE(canvas_.IsMouseHovering());
      const int vtx_before = canvas_.draw_list()->VtxBuffer.Size;
      EXPECT_TRUE(manager_.CheckForCurrentMap().ok());
      EXPECT_GT(canvas_.draw_list()->VtxBuffer.Size, vtx_before);
      EXPECT_EQ(hovered_map_, -1);
    }
    ImGui::End();
    ImGui::Render();
  }

  ImGui::DestroyContext(context);
}

TEST(CanvasNavigationZoomToFitTest,
     QueuesPendingFitUntilViewportMeasuredThenFits) {
  ImGuiContext* context = ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(900, 700);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  gui::Canvas canvas("QueuedFitCanvas", ImVec2(8224.0f, 8224.0f),
                     gui::CanvasGridSize::k64x64);
  canvas.set_global_scale(1.0f);
  int current_map = 0;
  int current_world = 0;
  int current_parent = 0;
  int current_tile16 = 0;
  int hovered_map = -1;
  EditingMode mode = EditingMode::MOUSE;
  bool map_lock = false;
  bool dragging_entity = false;

  CanvasNavigationContext ctx;
  ctx.ow_map_canvas = &canvas;
  ctx.current_map = &current_map;
  ctx.current_world = &current_world;
  ctx.current_parent = &current_parent;
  ctx.current_tile16 = &current_tile16;
  ctx.hovered_map = &hovered_map;
  ctx.current_mode = &mode;
  ctx.current_map_lock = &map_lock;
  ctx.is_dragging_entity = &dragging_entity;

  CanvasNavigationCallbacks callbacks;
  callbacks.displayed_map_count = []() {
    return zelda3::kExpandedMapCount;
  };
  callbacks.canvas_layout = []() {
    return OverworldCanvasLayout(OverworldCanvasLayoutMode::kUnified);
  };

  CanvasNavigationManager nav;
  nav.Initialize(ctx, callbacks);
  ASSERT_FALSE(nav.viewport_known());
  nav.ZoomToFit();
  EXPECT_FLOAT_EQ(canvas.global_scale(), 1.0f);

  for (int f = 0; f < 3; ++f) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(900, 700), ImGuiCond_Always);
    ImGui::Begin("QueuedFitHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    nav.BeginCanvasViewport();
    ImGui::BeginChild("QueuedFitChild", ImGui::GetContentRegionAvail(),
                      ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar |
                          ImGuiWindowFlags_AlwaysHorizontalScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    canvas.set_scrolling(ImVec2(0, 0));
    auto rt =
        gui::BeginCanvas(canvas, gui::CanvasFrameOptions{
                                     .canvas_size = ImVec2(8224.0f, 8224.0f),
                                     .draw_context_menu = false,
                                     .draw_grid = false,
                                     .draw_overlay = false,
                                     .render_popups = false,
                                     .use_child_window = false,
                                 });
    nav.EndCanvasViewport(rt.hovered);
    gui::EndCanvas(canvas, rt, gui::CanvasFrameOptions{});
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
  }

  EXPECT_TRUE(nav.viewport_known());
  EXPECT_LT(canvas.global_scale(), kOverworldMinZoom);
  EXPECT_GE(canvas.global_scale(), kUnifiedOverworldMinZoomFloor);
  ImGui::DestroyContext(context);
}

TEST_F(CanvasNavigationManagerTest, InitializeDisablesBuiltInCanvasWheelZoom) {
  EXPECT_FALSE(canvas_.IsWheelZoomEnabled());
}

TEST(SnapOverworldZoomStopTest, SnapsNearStopsAndPreservesIntermediateScales) {
  EXPECT_FLOAT_EQ(SnapOverworldZoomStop(0.98f), 1.0f);
  EXPECT_FLOAT_EQ(SnapOverworldZoomStop(1.02f), 1.0f);
  EXPECT_FLOAT_EQ(SnapOverworldZoomStop(1.98f), 2.0f);
  EXPECT_FLOAT_EQ(SnapOverworldZoomStop(0.51f), 0.5f);
  EXPECT_FLOAT_EQ(SnapOverworldZoomStop(1.75f), 1.75f);
  // Mid-gap scales outside snap tolerance are preserved without fighting stops.
  EXPECT_FLOAT_EQ(SnapOverworldZoomStop(1.37f), 1.37f);
  EXPECT_FLOAT_EQ(SnapOverworldZoomStop(0.80f), 0.80f);
  EXPECT_FLOAT_EQ(SnapOverworldZoomStop(99.0f), kOverworldMaxZoom);
  EXPECT_FLOAT_EQ(SnapOverworldZoomStop(0.01f), kOverworldMinZoom);
}

TEST(OverworldWheelDisambiguationTest,
     IgnoresWheelDuringTextInputPopupOrOtherActiveItem) {
  OverworldWheelNavInput base;
  base.canvas_window_hovered = true;
  base.zoom_modifier = true;
  base.wheel_y = 1.0f;

  EXPECT_EQ(ResolveOverworldWheelAction(base), OverworldWheelAction::kZoom);

  {
    auto input = base;
    input.want_text_input = true;
    EXPECT_EQ(ResolveOverworldWheelAction(input),
              OverworldWheelAction::kIgnore);
  }
  {
    auto input = base;
    input.any_popup_open = true;
    EXPECT_EQ(ResolveOverworldWheelAction(input),
              OverworldWheelAction::kIgnore);
  }
  {
    auto input = base;
    input.other_item_active = true;
    EXPECT_EQ(ResolveOverworldWheelAction(input),
              OverworldWheelAction::kIgnore);
  }
  {
    auto input = base;
    input.pan_active = true;
    EXPECT_EQ(ResolveOverworldWheelAction(input),
              OverworldWheelAction::kIgnore);
  }
  {
    auto input = base;
    input.canvas_window_hovered = false;
    EXPECT_EQ(ResolveOverworldWheelAction(input),
              OverworldWheelAction::kIgnore);
  }
  {
    auto input = base;
    input.zoom_modifier = false;
    EXPECT_EQ(ResolveOverworldWheelAction(input), OverworldWheelAction::kPan);
  }
}

TEST_F(CanvasNavigationManagerTest,
       WheelZoomCoexistsWithCanvasDrawBackgroundAndRespectsWantTextInput) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800, 600);
  io.DeltaTime = 1.0f / 60.0f;
  io.ConfigInputTrickleEventQueue = false;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  auto run_frame = [&](float wheel, bool ctrl, bool want_text_input,
                       ImVec2 mouse) {
    io.AddMousePosEvent(mouse.x, mouse.y);
    if (wheel != 0.0f) {
      io.AddMouseWheelEvent(0.0f, wheel);
    }
    ImGui::NewFrame();
    io.KeyCtrl = ctrl;
    io.WantTextInput = want_text_input;
    io.MousePos = mouse;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(600, 500));
    ImGui::Begin("OverworldCoopHost");
    manager_.BeginCanvasViewport();
    ImGui::BeginChild("OverworldCoopChild", ImVec2(320, 240),
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    canvas_.DrawBackground(ImVec2(4096, 4096));
    manager_.EndCanvasViewport(canvas_.IsMouseHovering());
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
  };

  const ImVec2 mouse(100.0f, 100.0f);
  run_frame(0.0f, false, false, mouse);
  run_frame(0.0f, false, false, mouse);
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);

  // Typing in a text input must block Overworld wheel zoom cleanly.
  run_frame(1.0f, true, true, mouse);
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);

  // One full Ctrl+wheel notch zooms ONCE to the next smooth stop (1.25x),
  // never double-zooming with Canvas::DrawBackground.
  run_frame(1.0f, true, false, mouse);
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.25f);

  ImGui::DestroyContext(context);
}

TEST_F(CanvasNavigationManagerTest,
       ResetZoomToTrueSizeSnapsFromUnifiedOverviewAndCentersActiveMap) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(900, 700);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  callbacks_.canvas_layout = []() {
    return OverworldCanvasLayout(OverworldCanvasLayoutMode::kUnified);
  };
  callbacks_.displayed_map_count = []() {
    return zelda3::kExpandedMapCount;
  };
  current_map_ = 0x12;  // Light World row 2, col 2 (center = 1280, 1280).
  manager_.Initialize(ctx_, callbacks_);

  auto run_frame = [&]() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(900, 700), ImGuiCond_Always);
    ImGui::Begin("UnifiedResetHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    manager_.BeginCanvasViewport();
    ImGui::BeginChild("UnifiedResetChild", ImVec2(640, 480),
                      ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar |
                          ImGuiWindowFlags_AlwaysHorizontalScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    manager_.EndCanvasViewport(true);
    ImGui::Dummy(ImVec2(8224.0f * canvas_.global_scale(),
                        8224.0f * canvas_.global_scale()));
    const ImVec2 scroll = ImGui::GetCurrentWindow()->Scroll;
    const ImVec2 inner_size = ImGui::GetCurrentWindow()->InnerRect.GetSize();
    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
    return std::pair<ImVec2, ImVec2>{scroll, inner_size};
  };

  // Measure viewport at default 100% (1:1) with cursor inside the child so
  // canvas_window_hovered_ is established for subsequent wheel zoom checks.
  io.ConfigInputTrickleEventQueue = false;
  io.AddMousePosEvent(200.0f, 200.0f);
  run_frame();
  run_frame();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);

  // Explicit ZoomToFit shrinks Unified canvas below 0.25x.
  manager_.ZoomToFit();
  run_frame();
  EXPECT_LT(canvas_.global_scale(), 0.25f);

  // ResetZoomToTrueSize (and SetZoomScale(1.0f)) snaps cleanly back to exact
  // 1.0f centered on active map $12 instead of jumping into empty bottom-right.
  manager_.SetZoomScale(1.0f);
  const auto [scroll, inner_size] = run_frame();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.0f);
  EXPECT_NEAR(scroll.x + inner_size.x * 0.5f, 1280.0f, 2.0f);
  EXPECT_NEAR(scroll.y + inner_size.y * 0.5f, 1280.0f, 2.0f);

  // Establish hover inside UnifiedResetChild before sending Super+wheel.
  io.AddMousePosEvent(200.0f, 200.0f);
  run_frame();

  // Super+wheel (Cmd+wheel on macOS/WASM) also zooms smoothly without Ctrl.
  io.AddMousePosEvent(200.0f, 200.0f);
  io.AddKeyEvent(ImGuiMod_Super, true);
  io.AddMouseWheelEvent(0.0f, 1.0f);
  ImGui::NewFrame();
  io.KeyCtrl = false;
  io.KeySuper = true;
  io.MousePos = ImVec2(200.0f, 200.0f);
  ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(900, 700), ImGuiCond_Always);
  ImGui::Begin("UnifiedResetHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  manager_.BeginCanvasViewport();
  ImGui::BeginChild("UnifiedResetChild", ImVec2(640, 480),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_AlwaysVerticalScrollbar |
                        ImGuiWindowFlags_AlwaysHorizontalScrollbar |
                        ImGuiWindowFlags_NoScrollWithMouse);
  manager_.EndCanvasViewport(true);
  ImGui::Dummy(ImVec2(8224.0f * canvas_.global_scale(),
                      8224.0f * canvas_.global_scale()));
  ImGui::EndChild();
  ImGui::End();
  ImGui::Render();
  EXPECT_FLOAT_EQ(canvas_.global_scale(), 1.25f);

  ImGui::DestroyContext(context);
}

}  // namespace
}  // namespace yaze::editor
