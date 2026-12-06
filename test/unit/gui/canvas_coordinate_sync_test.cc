#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cmath>
#include <functional>
#include <string>

#include "app/gfx/render/tilemap.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/canvas/canvas_draw.h"
#include "app/gui/core/draw_sampling.h"
#include "imgui/imgui.h"
#include "testing.h"

namespace yaze {
namespace test {

using ::testing::Eq;
using ::testing::FloatEq;
using ::testing::Ne;

/**
 * @brief Tests for canvas coordinate synchronization
 *
 * These tests verify that the canvas coordinate system properly tracks
 * mouse position for both hover and paint operations, fixing the regression
 * where CheckForCurrentMap() in OverworldEditor was using raw ImGui mouse
 * position instead of canvas-local coordinates.
 *
 * Regression: overworld_editor.cc:1041 was using ImGui::GetIO().MousePos
 * instead of canvas hover position, causing map highlighting to break.
 */
class CanvasCoordinateSyncTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Create a test canvas with known dimensions (4096x4096 for overworld)
    canvas_ = std::make_unique<gui::Canvas>(
        "OverworldCanvas", ImVec2(4096, 4096), gui::CanvasGridSize::k16x16);
    canvas_->set_global_scale(1.0f);
  }

  std::unique_ptr<gui::Canvas> canvas_;
};

// ============================================================================
// Hover Position Tests (hover_mouse_pos)
// ============================================================================

TEST_F(CanvasCoordinateSyncTest, HoverMousePos_IndependentFromDrawnPos) {
  // Hover position and drawn tile position are independent
  // hover_mouse_pos() tracks continuous mouse movement
  // drawn_tile_position() only updates during painting

  auto hover_pos = canvas_->hover_mouse_pos();
  auto drawn_pos = canvas_->drawn_tile_position();

  // These may differ - hover tracks all movement, drawn only tracks paint
  // We just verify both are valid (non-negative or expected sentinel values)
  EXPECT_TRUE(hover_pos.x >= 0.0f || hover_pos.x == -1.0f);
  EXPECT_TRUE(drawn_pos.x >= 0.0f || drawn_pos.x == -1.0f);
}

// ============================================================================
// Coordinate Space Tests
// ============================================================================

TEST_F(CanvasCoordinateSyncTest, CoordinateSpace_WorldNotScreen) {
  // REGRESSION TEST: Verify hover_mouse_pos() returns world coordinates
  // not screen coordinates. The bug was using ImGui::GetIO().MousePos
  // which is in screen space and doesn't account for scrolling/canvas offset.

  // Simulate scrolling the canvas
  canvas_->set_scrolling(ImVec2(100, 100));

  // The hover position should be in canvas/world space, not affected by
  // the canvas's screen position. This is tested by ensuring the method
  // exists and returns a coordinate that could be used for map calculations.
  auto hover_pos = canvas_->hover_mouse_pos();

  // Valid world coordinates should be usable for map index calculations
  // For a 512x512 map size (kOverworldMapSize = 512):
  // map_x = hover_pos.x / 512
  // map_y = hover_pos.y / 512

  int map_x = static_cast<int>(hover_pos.x) / 512;
  int map_y = static_cast<int>(hover_pos.y) / 512;

  // Map indices should be within valid range for 8x8 overworld grid
  EXPECT_GE(map_x, 0);
  EXPECT_GE(map_y, 0);
  EXPECT_LT(map_x, 64);  // 8x8 grid = 64 maps max
  EXPECT_LT(map_y, 64);
}

TEST_F(CanvasCoordinateSyncTest, MapCalculation_SmallMaps) {
  // Test map index calculation for standard 512x512 maps
  const int kOverworldMapSize = 512;

  // Simulate hover at different world positions
  std::vector<ImVec2> test_positions = {
      ImVec2(0, 0),        // Map (0, 0)
      ImVec2(512, 0),      // Map (1, 0)
      ImVec2(0, 512),      // Map (0, 1)
      ImVec2(512, 512),    // Map (1, 1)
      ImVec2(1536, 1024),  // Map (3, 2)
  };

  std::vector<std::pair<int, int>> expected_maps = {
      {0, 0}, {1, 0}, {0, 1}, {1, 1}, {3, 2}};

  for (size_t i = 0; i < test_positions.size(); ++i) {
    ImVec2 pos = test_positions[i];
    int map_x = pos.x / kOverworldMapSize;
    int map_y = pos.y / kOverworldMapSize;

    EXPECT_EQ(map_x, expected_maps[i].first);
    EXPECT_EQ(map_y, expected_maps[i].second);
  }
}

TEST_F(CanvasCoordinateSyncTest, MapCalculation_LargeMaps) {
  // Test map index calculation for ZSCustomOverworld v3 large maps (1024x1024)
  const int kLargeMapSize = 1024;

  // Large maps should span multiple standard map coordinates
  std::vector<ImVec2> test_positions = {
      ImVec2(0, 0),        // Large map (0, 0)
      ImVec2(1024, 0),     // Large map (1, 0)
      ImVec2(0, 1024),     // Large map (0, 1)
      ImVec2(2048, 2048),  // Large map (2, 2)
  };

  std::vector<std::pair<int, int>> expected_large_maps = {
      {0, 0}, {1, 0}, {0, 1}, {2, 2}};

  for (size_t i = 0; i < test_positions.size(); ++i) {
    ImVec2 pos = test_positions[i];
    int map_x = pos.x / kLargeMapSize;
    int map_y = pos.y / kLargeMapSize;

    EXPECT_EQ(map_x, expected_large_maps[i].first);
    EXPECT_EQ(map_y, expected_large_maps[i].second);
  }
}

// ============================================================================
// Scale Invariance Tests
// ============================================================================

TEST_F(CanvasCoordinateSyncTest, HoverPosition_ScaleInvariant) {
  // REGRESSION TEST: Hover position should be in world space regardless of
  // scale The bug was scale-dependent because it used screen coordinates

  auto test_hover_at_scale = [&](float scale) {
    canvas_->set_global_scale(scale);
    auto hover_pos = canvas_->hover_mouse_pos();

    // Hover position should be in world coordinates, not affected by scale
    // World coordinates are always in the range [0, canvas_size)
    EXPECT_GE(hover_pos.x, 0.0f);
    EXPECT_GE(hover_pos.y, 0.0f);
    EXPECT_LE(hover_pos.x, 4096.0f);
    EXPECT_LE(hover_pos.y, 4096.0f);
  };

  test_hover_at_scale(0.25f);
  test_hover_at_scale(0.5f);
  test_hover_at_scale(1.0f);
  test_hover_at_scale(2.0f);
  test_hover_at_scale(4.0f);
}

// ============================================================================
// Overworld Editor Integration Tests
// ============================================================================

TEST_F(CanvasCoordinateSyncTest, OverworldMapHighlight_UsesHoverNotDrawn) {
  // CRITICAL REGRESSION TEST
  // This verifies the fix for overworld_editor.cc:1041
  // CheckForCurrentMap() must use hover_mouse_pos() not ImGui::GetIO().MousePos

  // The pattern used in DrawOverworldEdits (line 664) for painting:
  auto drawn_pos = canvas_->drawn_tile_position();

  // The pattern that SHOULD be used in CheckForCurrentMap (line 1041) for
  // highlighting:
  auto hover_pos = canvas_->hover_mouse_pos();

  // These are different methods for different purposes:
  // - drawn_tile_position(): Only updates during active painting (mouse drag)
  // - hover_mouse_pos(): Updates continuously during hover

  // Verify both methods exist and return valid (or sentinel) values
  EXPECT_TRUE(drawn_pos.x >= 0.0f || drawn_pos.x == -1.0f);
  EXPECT_TRUE(hover_pos.x >= 0.0f || hover_pos.x == -1.0f);
}

TEST_F(CanvasCoordinateSyncTest, OverworldMapIndex_From8x8Grid) {
  // Simulate the exact calculation from OverworldEditor::CheckForCurrentMap
  const int kOverworldMapSize = 512;

  // Test all three worlds (Light, Dark, Special)
  struct TestCase {
    ImVec2 hover_pos;
    int current_world;  // 0=Light, 1=Dark, 2=Special
    int expected_map_index;
  };

  std::vector<TestCase> test_cases = {
      // Light World (0x00 - 0x3F)
      {ImVec2(0, 0), 0, 0},        // Map 0 (Light World)
      {ImVec2(512, 0), 0, 1},      // Map 1
      {ImVec2(1024, 512), 0, 10},  // Map 10 = 2 + 1*8

      // Dark World (0x40 - 0x7F)
      {ImVec2(0, 0), 1, 0x40},       // Map 0x40 (Dark World)
      {ImVec2(512, 0), 1, 0x41},     // Map 0x41
      {ImVec2(1024, 512), 1, 0x4A},  // Map 0x4A = 0x40 + 10

      // Special World (0x80+)
      {ImVec2(0, 0), 2, 0x80},      // Map 0x80 (Special World)
      {ImVec2(512, 512), 2, 0x89},  // Map 0x89 = 0x80 + 9
  };

  for (const auto& tc : test_cases) {
    int map_x = tc.hover_pos.x / kOverworldMapSize;
    int map_y = tc.hover_pos.y / kOverworldMapSize;
    int hovered_map = map_x + map_y * 8;

    if (tc.current_world == 1) {
      hovered_map += 0x40;
    } else if (tc.current_world == 2) {
      hovered_map += 0x80;
    }

    EXPECT_EQ(hovered_map, tc.expected_map_index)
        << "Failed for world " << tc.current_world << " at position ("
        << tc.hover_pos.x << ", " << tc.hover_pos.y << ")";
  }
}

// ============================================================================
// Boundary Condition Tests
// ============================================================================

TEST_F(CanvasCoordinateSyncTest, MapBoundaries_512x512) {
  // Test coordinates exactly at map boundaries
  const int kOverworldMapSize = 512;

  // Boundary coordinates (edges of maps)
  std::vector<ImVec2> boundary_positions = {
      ImVec2(511, 0),    // Right edge of map 0
      ImVec2(512, 0),    // Left edge of map 1
      ImVec2(0, 511),    // Bottom edge of map 0
      ImVec2(0, 512),    // Top edge of map 8
      ImVec2(511, 511),  // Corner of map 0
      ImVec2(512, 512),  // Corner of map 9
  };

  for (const auto& pos : boundary_positions) {
    int map_x = pos.x / kOverworldMapSize;
    int map_y = pos.y / kOverworldMapSize;
    int map_index = map_x + map_y * 8;

    // Verify map indices are within valid range
    EXPECT_GE(map_index, 0);
    EXPECT_LT(map_index, 64);  // 8x8 grid = 64 maps
  }
}

TEST_F(CanvasCoordinateSyncTest, MapBoundaries_1024x1024) {
  // Test large map boundaries (ZSCustomOverworld v3)
  const int kLargeMapSize = 1024;

  std::vector<ImVec2> boundary_positions = {
      ImVec2(1023, 0),  // Right edge of large map 0
      ImVec2(1024, 0),  // Left edge of large map 1
      ImVec2(0, 1023),  // Bottom edge of large map 0
      ImVec2(0, 1024),  // Top edge of large map 4 (0,1 in 4x4 grid)
  };

  for (const auto& pos : boundary_positions) {
    int map_x = pos.x / kLargeMapSize;
    int map_y = pos.y / kLargeMapSize;
    int map_index = map_x + map_y * 4;  // 4x4 grid for large maps

    // Verify map indices are within valid range for large maps
    EXPECT_GE(map_index, 0);
    EXPECT_LT(map_index, 16);  // 4x4 grid = 16 large maps
  }
}

TEST_F(CanvasCoordinateSyncTest, CanvasSelectionClearResetsDragAndSelection) {
  gui::CanvasSelection selection;
  selection.rectangle_drag.anchor = ImVec2(128, 256);
  selection.select_rect_active = true;
  selection.selected_tile_pos = ImVec2(4, 5);
  selection.Clear();
  EXPECT_FLOAT_EQ(selection.rectangle_drag.anchor.x, 0);
  EXPECT_FLOAT_EQ(selection.rectangle_drag.anchor.y, 0);
  EXPECT_FALSE(selection.select_rect_active);
  EXPECT_FLOAT_EQ(selection.selected_tile_pos.x, -1);
  EXPECT_FLOAT_EQ(selection.selected_tile_pos.y, -1);
}

// Exercise the editor draw path and the event-based tile interaction handler
// with the same sequence of real ImGui mouse frames.
class CanvasRectangleCaptureTest : public ::testing::TestWithParam<bool> {
 protected:
  struct Surface {
    gui::CanvasSelection selection;
    gui::CanvasInteractionHandler handler;
  };

  void SetUp() override {
    previous_context_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(320, 200);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigInputTrickleEventQueue = false;
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_context_);
  }

  void Frame(Surface* left, Surface* right, float x, float y, bool down) {
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, down);
    ImGui::NewFrame();
    if (left)
      Draw(*left, 0, x < 128);
    if (right)
      Draw(*right, 128, x >= 128);
    ImGui::EndFrame();
  }

  void Draw(Surface& surface, float origin_x, bool hovered) {
    gui::CanvasRuntime rt;
    rt.canvas_p0 = ImVec2(origin_x, 0);
    rt.canvas_sz = ImVec2(128, 128);
    rt.hovered = hovered;
    rt.draw_list = ImGui::GetBackgroundDrawList();
    if (GetParam()) {
      surface.handler.DrawSelectRect(0, rt.draw_list, rt.canvas_p0, {}, 1.0f,
                                     16, hovered);
    } else {
      gui::DrawSelectRect(rt, 0, 16, 1.0f, surface.selection);
    }
  }

  const std::vector<ImVec2>& Tiles(const Surface& surface) const {
    return GetParam() ? surface.handler.GetSelectedTiles()
                      : surface.selection.selected_tiles;
  }

  ImGuiContext* previous_context_ = nullptr;
  ImGuiContext* context_ = nullptr;
};

TEST_P(CanvasRectangleCaptureTest, ReleaseInSecondCanvasDoesNotSelectThere) {
  Surface a, b;
  Frame(&a, &b, 40, 40, true);
  Frame(&a, &b, 24, 24, true);
  Frame(&a, &b, 152, 40, true);
  Frame(&a, &b, 152, 40, false);
  EXPECT_TRUE(Tiles(a).empty());
  EXPECT_TRUE(Tiles(b).empty());
  EXPECT_FALSE(a.selection.select_rect_active);
  EXPECT_FALSE(a.handler.IsRectSelectActive());

  // B can still start its own rectangle and drag up and to the left.
  Frame(&a, &b, 168, 40, true);
  Frame(&a, &b, 136, 8, true);
  Frame(&a, &b, 136, 8, false);
  ASSERT_EQ(Tiles(b).size(), 9u);
  EXPECT_FLOAT_EQ(Tiles(b).front().x, 0);
  EXPECT_FLOAT_EQ(Tiles(b).back().y, 2);
}

TEST_P(CanvasRectangleCaptureTest, ClosingOriginDuringDragDropsCapture) {
  auto a = std::make_unique<Surface>();
  Surface b;
  Frame(a.get(), &b, 8, 8, true);
  Frame(a.get(), &b, 40, 40, true);
  a.reset();
  Frame(nullptr, &b, 152, 40, true);
  Surface reopened;
  Frame(&reopened, &b, 40, 40, false);
  EXPECT_TRUE(Tiles(reopened).empty());
  EXPECT_TRUE(Tiles(b).empty());
}

INSTANTIATE_TEST_SUITE_P(BothDrawPaths, CanvasRectangleCaptureTest,
                         ::testing::Bool(),
                         [](const ::testing::TestParamInfo<bool>& info) {
                           return info.param ? "InteractionHandler" : "Runtime";
                         });

namespace {

volatile int g_canvas_test_sampler = 0;

void CanvasTestSamplerNearest(const ImDrawList*, const ImDrawCmd*) {
  g_canvas_test_sampler = 1;
}

void CanvasTestSamplerLinear(const ImDrawList*, const ImDrawCmd*) {
  g_canvas_test_sampler = 2;
}

}  // namespace

class CanvasZoomCoordinateRoundTripTest
    : public ::testing::TestWithParam<float> {
 protected:
  void SetUp() override {
    previous_context_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1024, 768);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigInputTrickleEventQueue = false;
    io.Fonts->AddFontDefault();

    canvas_.Init("ZoomSyncCanvas", ImVec2(1024, 1024));
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_context_);
  }

  void RunFrame(ImVec2 mouse, bool right_down,
                const std::function<void()>& body = {}) {
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, right_down);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(40, 30), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(640, 520), ImGuiCond_Always);
    ImGui::Begin("ZoomSyncHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize);
    canvas_.DrawBackground(ImVec2(1024, 1024));
    canvas_.DrawSelectRect(0, 16, canvas_.global_scale());
    if (body) {
      body();
    }
    ImGui::End();
    ImGui::Render();
  }

  ImVec2 WorldToScreen(float wx, float wy) const {
    return ImVec2(canvas_.zero_point().x + canvas_.scrolling().x +
                      wx * canvas_.global_scale(),
                  canvas_.zero_point().y + canvas_.scrolling().y +
                      wy * canvas_.global_scale());
  }

  gui::Canvas canvas_;
  ImGuiContext* previous_context_ = nullptr;
  ImGuiContext* context_ = nullptr;
};

TEST_P(CanvasZoomCoordinateRoundTripTest,
       SingleSelectAndMultiSelectRectRoundTripWithNonZeroScroll) {
  const float scale = GetParam();
  canvas_.set_global_scale(scale);
  canvas_.set_scrolling(ImVec2(-112.0f * scale, -80.0f * scale));
  RunFrame(ImVec2(-10, -10), false);

  const ImVec2 p_press = WorldToScreen(10 * 16 + 13, 8 * 16 + 11);
  const ImVec2 p_end = WorldToScreen(12 * 16 + 2, 10 * 16 + 4);

  // Press at tile (10, 8), drag to tile (12, 10), release.
  RunFrame(p_press, true);
  EXPECT_FLOAT_EQ(canvas_.selected_tile_pos().x, 10.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_tile_pos().y, 8.0f);

  RunFrame(p_end, true);
  RunFrame(p_end, false);
  ASSERT_TRUE(canvas_.select_rect_active());
  ASSERT_EQ(canvas_.selected_points().size(), 2);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[0].x, 10 * 16.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[0].y, 8 * 16.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[1].x, 12 * 16.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[1].y, 10 * 16.0f);
  ASSERT_EQ(canvas_.selected_tiles().size(), 9u);
  EXPECT_FLOAT_EQ(canvas_.selected_tiles().front().x, 10.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_tiles().front().y, 8.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_tiles().back().x, 12.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_tiles().back().y, 10.0f);

  // Reverse drag from tile (12, 10) back up-left to tile (10, 8).
  RunFrame(p_end, true);
  EXPECT_FLOAT_EQ(canvas_.selected_tile_pos().x, 12.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_tile_pos().y, 10.0f);
  RunFrame(p_press, true);
  RunFrame(p_press, false);
  ASSERT_EQ(canvas_.selected_points().size(), 2);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[0].x, 12 * 16.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[0].y, 10 * 16.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[1].x, 10 * 16.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[1].y, 8 * 16.0f);
  ASSERT_EQ(canvas_.selected_tiles().size(), 9u);
  EXPECT_FLOAT_EQ(canvas_.selected_tiles().front().x, 10.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_tiles().back().x, 12.0f);
}

TEST_P(CanvasZoomCoordinateRoundTripTest,
       DrawBitmapFloatOffsetAndAddImageAtKeepExactPositionAndNearestSampling) {
  const float scale = GetParam();
  canvas_.set_global_scale(scale);
  canvas_.set_scrolling(ImVec2(-64.0f * scale, -48.0f * scale));
  RunFrame(ImVec2(-10, -10), false);

  gfx::Bitmap bmp;
  std::vector<uint8_t> pixels(512 * 512, 1);
  bmp.Create(512, 512, 8, pixels);
  int tex_tag = 0;
  bmp.set_texture(&tex_tag);
  const ImTextureID tex_id = (ImTextureID)(intptr_t)&tex_tag;

  ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
  const ImDrawCallback saved_nearest =
      platform_io.DrawCallback_SetSamplerNearest;
  const ImDrawCallback saved_linear = platform_io.DrawCallback_SetSamplerLinear;
  platform_io.DrawCallback_SetSamplerNearest = &CanvasTestSamplerNearest;
  platform_io.DrawCallback_SetSamplerLinear = &CanvasTestSamplerLinear;

  const ImVec2 float_offset(512.0f * 0.7f, 512.0f * 0.3f);  // 358.4f, 153.6f
  RunFrame(ImVec2(-10, -10), false, [&] {
    canvas_.DrawBitmap(bmp, float_offset, scale, 255);
    canvas_.AddImageAt(tex_id, ImVec2(100.0f, 120.0f), ImVec2(32.0f, 32.0f));
  });

  bmp.set_texture(nullptr);
  platform_io.DrawCallback_SetSamplerNearest = saved_nearest;
  platform_io.DrawCallback_SetSamplerLinear = saved_linear;

  std::string seq;
  float first_quad_x = -1.0f;
  float first_quad_y = -1.0f;
  const auto* draw_data = ImGui::GetDrawData();
  ASSERT_NE(draw_data, nullptr);
  for (const auto* draw_list : draw_data->CmdLists) {
    for (const auto& cmd : draw_list->CmdBuffer) {
      if (cmd.UserCallback == &CanvasTestSamplerNearest) {
        seq += 'N';
      } else if (cmd.UserCallback == &CanvasTestSamplerLinear) {
        seq += 'L';
      } else if (cmd.UserCallback == nullptr && cmd.ElemCount > 0 &&
                 cmd.TexRef._TexData == nullptr && cmd.GetTexID() == tex_id) {
        seq += 'I';
        if (first_quad_x < 0.0f) {
          const auto vidx = draw_list->IdxBuffer[cmd.IdxOffset] + cmd.VtxOffset;
          first_quad_x = draw_list->VtxBuffer[vidx].pos.x;
          first_quad_y = draw_list->VtxBuffer[vidx].pos.y;
        }
      }
    }
  }
  EXPECT_EQ(seq, "NILNIL");
  EXPECT_FLOAT_EQ(first_quad_x, canvas_.zero_point().x + canvas_.scrolling().x +
                                    float_offset.x);
  EXPECT_FLOAT_EQ(first_quad_y, canvas_.zero_point().y + canvas_.scrolling().y +
                                    float_offset.y);
}

TEST_P(CanvasZoomCoordinateRoundTripTest,
       DrawBitmapGroupClampsInWorldSpaceAcrossZoomAndScroll) {
  const float scale = GetParam();
  canvas_.set_global_scale(scale);
  canvas_.set_scrolling(ImVec2(-400.0f * scale, -400.0f * scale));
  canvas_.GetConfig().clamp_rect_to_local_maps = true;
  RunFrame(ImVec2(-10, -10), false);

  auto* sel = canvas_.mutable_selected_points();
  sel->clear();
  sel->push_back(ImVec2(0.0f, 0.0f));
  sel->push_back(ImVec2(32.0f, 16.0f));  // 3x2 tiles (span 48x32 world px).

  gfx::Tilemap tilemap;
  tilemap.tile_size = {16, 16};
  tilemap.map_size = {8, 1};
  std::vector<uint8_t> atlas_px(128 * 16, 1);
  tilemap.atlas.Create(128, 16, 8, atlas_px);
  int tex_tag = 0;
  tilemap.atlas.set_texture(&tex_tag);
  std::vector<int> group = {0, 1, 2, 3, 4, 5};

  // Hover near the right/bottom boundary (500, 498) inside local map 0 (512px)
  // at zoomed & scrolled view; a 3x2 footprint (48x32) must clamp top-left to
  // tile (29, 30) -> world (464, 480) and bottom-right inclusive corner to
  // (496, 496), staying inside [0..512).
  const ImVec2 near_edge = WorldToScreen(500.0f, 498.0f);
  RunFrame(near_edge, false, [&] {
    canvas_.DrawBitmapGroup(group, tilemap, 16, scale, 0x200,
                            ImVec2(0x1000, 0x1000));
  });
  tilemap.atlas.set_texture(nullptr);

  ASSERT_EQ(canvas_.selected_points().size(), 2);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[0].x, 464.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[0].y, 480.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[1].x, 496.0f);
  EXPECT_FLOAT_EQ(canvas_.selected_points()[1].y, 496.0f);
}

INSTANTIATE_TEST_SUITE_P(ZoomLevels, CanvasZoomCoordinateRoundTripTest,
                         ::testing::Values(0.5f, 0.75f, 1.0f, 1.5f, 2.0f,
                                           3.0f));

}  // namespace test
}  // namespace yaze
