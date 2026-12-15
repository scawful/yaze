#include "app/gui/widgets/tile_selector_widget.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <limits>

#include "app/gfx/core/bitmap.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/layout/adaptive_sheet_layout.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "testing.h"

namespace yaze {
namespace test {

using ::testing::Eq;
using ::testing::NotNull;

/**
 * @brief Test fixture for TileSelectorWidget tests.
 *
 * Creates and destroys ImGui context for tests that need it.
 * Tests that call ImGui functions (like Render) require the context,
 * while pure logic tests (like TileOrigin calculations) do not.
 */
class TileSelectorWidgetTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Create ImGui context for tests that need it (e.g., Render tests)
    // This is required because Canvas and TileSelectorWidget use ImGui functions
    imgui_context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_context_);

    // Initialize minimal ImGui IO for testing
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.0f / 60.0f;

    // Create a test canvas
    canvas_ = std::make_unique<gui::Canvas>("TestCanvas", ImVec2(512, 512),
                                            gui::CanvasGridSize::k16x16);

    // Create a test config
    config_.tile_size = 16;
    config_.display_scale = 2.0f;
    config_.tiles_per_row = 8;
    config_.total_tiles = 64;  // 8x8 grid
    config_.draw_offset = {2.0f, 0.0f};
    config_.show_tile_ids = false;
    config_.highlight_color = {1.0f, 0.85f, 0.35f, 1.0f};
  }

  void TearDown() override {
    // Clean up canvas before destroying ImGui context
    canvas_.reset();

    // Destroy ImGui context
    if (imgui_context_) {
      ImGui::DestroyContext(imgui_context_);
      imgui_context_ = nullptr;
    }
  }

  ImGuiContext* imgui_context_ = nullptr;
  std::unique_ptr<gui::Canvas> canvas_;
  gui::TileSelectorWidget::Config config_;
};

TEST_F(TileSelectorWidgetTest, LookupButtonSharesScaleRowAtNarrowWidths) {
  ImGui::GetIO().IniFilename = nullptr;
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  gui::TileSelectorWidget widget("compact_lookup", config_);
  for (float dock_width : {240.0f, 320.0f, 460.0f}) {
    SCOPED_TRACE(dock_width);
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(ImVec2(dock_width, 400));
    ImGui::Begin("LookupLaptopHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    const auto start = ImGui::GetCursorScreenPos();
    const float right = start.x + ImGui::GetContentRegionAvail().x;
    ImGui::Button("Scale: Fit", ImVec2(110, 0));
    ImGui::SameLine();
    ImGui::TextUnformatted("3.37x");
    ImGui::SameLine();
    EXPECT_FALSE(widget.DrawFilterBar());
    EXPECT_LE(ImGui::GetItemRectMax().x, right);
    EXPECT_LE(ImGui::GetCurrentWindow()->DC.CursorMaxPos.y - start.y,
              ImGui::GetFrameHeight());
    ImGui::End();
    ImGui::Render();
  }
}

TEST_F(TileSelectorWidgetTest,
       PopupAcceptsDecimalKeyboardInputAndReturnsSelection) {
  ImGui::GetIO().IniFilename = nullptr;
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  gui::TileSelectorWidget widget("lookup_input", config_);
  bool jumped = false;
  const auto frame = [&]() {
    gui::WidgetIdRegistry::Instance().BeginFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(320, 400));
    ImGui::Begin("LookupInputHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    jumped |= widget.DrawFilterBar();
    ImGui::End();
    ImGui::Render();
    gui::WidgetIdRegistry::Instance().EndFrame();
  };
  const auto click = [&](const char* path) {
    const auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(path);
    ASSERT_TRUE(info.has_value()) << path;
    ASSERT_TRUE(info->bounds.valid);
    const auto& b = info->bounds;
    ImGui::GetIO().AddMousePosEvent((b.min_x + b.max_x) / 2,
                                    (b.min_y + b.max_y) / 2);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    frame();
    frame();
  };
  frame();
  frame();
  click("lookup_input/button:Lookup");
  click("lookup_input/input:TileID");
  ImGui::GetIO().AddInputCharactersUTF8("d:26");
  frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
  frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
  frame();
  EXPECT_TRUE(jumped);
  EXPECT_EQ(widget.GetSelectedTileID(), 26);
  EXPECT_TRUE(GImGui->OpenPopupStack.empty());
  gui::WidgetIdRegistry::Instance().Clear();
}

TEST_F(TileSelectorWidgetTest, AdaptiveSheetFitAndOverridesAreDeterministic) {
  const auto fit = gui::ResolveAdaptiveSheetLayout(
      344.0f, 128, 512, gui::AdaptiveSheetScaleMode::kFit);
  EXPECT_FLOAT_EQ(fit.display_scale, 2.5f);
  EXPECT_FLOAT_EQ(fit.displayed_width, 320.0f);

  EXPECT_FLOAT_EQ(gui::ResolveAdaptiveSheetLayout(
                      344.0f, 128, 512, gui::AdaptiveSheetScaleMode::k1x)
                      .display_scale,
                  1.0f);
  EXPECT_FLOAT_EQ(gui::ResolveAdaptiveSheetLayout(
                      344.0f, 128, 512, gui::AdaptiveSheetScaleMode::k4x)
                      .display_scale,
                  4.0f);
}

TEST(AdaptiveSheetGridLayoutTest, LargeItemCountsRoundUpWithoutOverflow) {
  constexpr int kMax = std::numeric_limits<int>::max();
  const auto layout = gui::ResolveAdaptiveSheetGridLayout(
      344.0f, 128, 32, kMax, 2, gui::AdaptiveSheetScaleMode::k1x);
  ASSERT_EQ(layout.columns, 2);
  EXPECT_EQ(layout.rows, kMax / 2 + 1);
}

TEST_F(TileSelectorWidgetTest, AdaptiveSheetGridPacksFixedScaleToWidth) {
  const auto layout = gui::ResolveAdaptiveSheetGridLayout(
      440.0f, 128, 32, 16, 2, gui::AdaptiveSheetScaleMode::k1x, 0.35f, 4.0f,
      4.0f, 8.0f);
  EXPECT_EQ(layout.columns, 3);
  EXPECT_EQ(layout.rows, 6);
  EXPECT_FLOAT_EQ(layout.display_scale, 1.0f);
  EXPECT_FLOAT_EQ(layout.item_width, 128.0f);
}

TEST_F(TileSelectorWidgetTest, AdaptiveSheetGridFitUsesPreferredColumns) {
  const auto layout = gui::ResolveAdaptiveSheetGridLayout(
      440.0f, 128, 32, 16, 2, gui::AdaptiveSheetScaleMode::kFit, 0.35f, 4.0f,
      4.0f, 8.0f);
  EXPECT_EQ(layout.columns, 2);
  EXPECT_EQ(layout.rows, 8);
  EXPECT_FLOAT_EQ(layout.display_scale, 428.0f / 256.0f);
  EXPECT_LE(layout.content_width, 432.0f);
}

TEST_F(TileSelectorWidgetTest,
       RuntimeLayoutChangesPreserveSelectionAndUpdateGeometry) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetSelectedTile(25);
  widget.SetDisplayScale(3.0f);
  widget.SetTilesPerRow(4);

  EXPECT_EQ(widget.GetSelectedTileID(), 25);
  EXPECT_FLOAT_EQ(widget.display_scale(), 3.0f);
  EXPECT_EQ(widget.tiles_per_row(), 4);
  EXPECT_EQ(widget.TileOrigin(25), ImVec2(50.0f, 288.0f));
}

TEST_F(TileSelectorWidgetTest, FitScaleKeepsDeepRowsOnAtlasTileEdges) {
  config_.total_tiles = 4096;
  gui::TileSelectorWidget widget("fit_drift", config_);
  widget.SetDisplayScale(1.37f);

  EXPECT_FLOAT_EQ(widget.TileCellSize(), 21.0f);
  EXPECT_FLOAT_EQ(widget.display_scale(), 21.0f / 16.0f);

  // The atlas image is stretched by display_scale, so the last row's tiles
  // start at row * 16 * display_scale in the scrolled content.
  const float atlas_row_height = 16.0f * widget.display_scale();
  const int last_row_tile = 511 * config_.tiles_per_row + 3;
  EXPECT_FLOAT_EQ(widget.TileOrigin(last_row_tile).y, 511 * atlas_row_height);
  EXPECT_FLOAT_EQ(widget.TileOrigin(last_row_tile).x,
                  config_.draw_offset.x + 3 * atlas_row_height);
  EXPECT_FLOAT_EQ(widget.GetGridContentSize().y, 512 * atlas_row_height);

  // Panels size themselves from the unsnapped config before the widget exists.
  auto unsnapped = config_;
  unsnapped.display_scale = 1.37f;
  EXPECT_FLOAT_EQ(
      gui::TileSelectorWidget::PreferredViewportWidth(unsnapped, 0.0f),
      widget.GetGridContentSize().x);
}

TEST_F(TileSelectorWidgetTest, DisplayOrderMapsCellsToTiles) {
  gui::TileSelectorWidget widget("display_order", config_);
  const float cell = widget.TileCellSize();

  // Invalid and duplicate IDs are dropped; unlisted tiles are hidden.
  widget.SetDisplayOrder({42, 7, 99, 7, -1, 3});
  ASSERT_TRUE(widget.has_display_order());
  EXPECT_EQ(widget.display_order(), (std::vector<int>{42, 7, 3}));
  EXPECT_EQ(widget.TileAtCell(0), 42);
  EXPECT_EQ(widget.TileAtCell(2), 3);
  EXPECT_EQ(widget.TileAtCell(3), -1);
  EXPECT_EQ(widget.CellOfTile(7), 1);
  EXPECT_EQ(widget.CellOfTile(0), -1);

  // Geometry follows cells, so the highlight sits where the tile is drawn.
  EXPECT_FLOAT_EQ(widget.TileOrigin(42).x, config_.draw_offset.x);
  EXPECT_FLOAT_EQ(widget.TileOrigin(3).x, config_.draw_offset.x + 2 * cell);
  EXPECT_FLOAT_EQ(widget.TileOrigin(0).x, -1.0f);
  EXPECT_FLOAT_EQ(widget.GetGridContentSize().y, cell);

  // Shrinking the tile set re-filters the order.
  widget.SetTileCount(10);
  EXPECT_EQ(widget.display_order(), (std::vector<int>{7, 3}));

  widget.ClearDisplayOrder();
  EXPECT_FALSE(widget.has_display_order());
  EXPECT_EQ(widget.TileAtCell(5), 5);
  EXPECT_EQ(widget.CellOfTile(9), 9);
  EXPECT_FLOAT_EQ(widget.GetGridContentSize().y, 2 * cell);
}

// Test tile count setting
TEST_F(TileSelectorWidgetTest, SetTileCount) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(128);
  // Verify selection is clamped when tile count changes
  widget.SetSelectedTile(100);
  EXPECT_EQ(widget.GetSelectedTileID(), 100);

  // Setting tile count lower should clamp selection
  widget.SetTileCount(50);
  EXPECT_EQ(widget.GetSelectedTileID(), 0);  // Should reset to 0
}

TEST_F(TileSelectorWidgetTest, MaxTileIdReflectsTileCount) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);
  EXPECT_EQ(widget.GetMaxTileId(), 63);

  widget.SetTileCount(1);
  EXPECT_EQ(widget.GetMaxTileId(), 0);

  widget.SetTileCount(0);
  EXPECT_EQ(widget.GetMaxTileId(), 0);
}

// Test selected tile setting
TEST_F(TileSelectorWidgetTest, SetSelectedTile) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  widget.SetSelectedTile(10);
  EXPECT_EQ(widget.GetSelectedTileID(), 10);

  widget.SetSelectedTile(63);
  EXPECT_EQ(widget.GetSelectedTileID(), 63);

  // Out of bounds should be ignored
  widget.SetSelectedTile(64);
  EXPECT_EQ(widget.GetSelectedTileID(), 63);  // Should remain unchanged

  widget.SetSelectedTile(-1);
  EXPECT_EQ(widget.GetSelectedTileID(), 63);  // Should remain unchanged
}

TEST_F(TileSelectorWidgetTest, JumpToTileFromInputSucceeds) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.AttachCanvas(canvas_.get());
  widget.SetTileCount(64);
  widget.SetSelectedTile(0);

  auto result = widget.JumpToTileFromInput("1A");
  EXPECT_EQ(result, gui::TileSelectorWidget::JumpToTileResult::kSuccess);
  EXPECT_EQ(widget.GetSelectedTileID(), 0x1A);
}

TEST_F(TileSelectorWidgetTest, JumpToTileFromInputRejectsInvalidFormat) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.AttachCanvas(canvas_.get());
  widget.SetTileCount(64);
  widget.SetSelectedTile(7);

  auto result = widget.JumpToTileFromInput("GG");
  EXPECT_EQ(result, gui::TileSelectorWidget::JumpToTileResult::kInvalidFormat);
  EXPECT_EQ(widget.GetSelectedTileID(), 7);
}

TEST_F(TileSelectorWidgetTest, JumpToTileFromInputRejectsOutOfRange) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.AttachCanvas(canvas_.get());
  widget.SetTileCount(64);
  widget.SetSelectedTile(9);

  auto result = widget.JumpToTileFromInput("FF");
  EXPECT_EQ(result, gui::TileSelectorWidget::JumpToTileResult::kOutOfRange);
  EXPECT_EQ(widget.GetSelectedTileID(), 9);
}

TEST_F(TileSelectorWidgetTest, JumpToTileFromInputRejectsEmptyString) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.AttachCanvas(canvas_.get());
  widget.SetTileCount(64);
  widget.SetSelectedTile(12);

  auto result = widget.JumpToTileFromInput("");
  EXPECT_EQ(result, gui::TileSelectorWidget::JumpToTileResult::kInvalidFormat);
  EXPECT_EQ(widget.GetSelectedTileID(), 12);
}

TEST_F(TileSelectorWidgetTest, JumpToTileFromInputSupportsDecimalPrefix) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.AttachCanvas(canvas_.get());
  widget.SetTileCount(128);
  widget.SetSelectedTile(0);

  auto result = widget.JumpToTileFromInput("d:26");
  EXPECT_EQ(result, gui::TileSelectorWidget::JumpToTileResult::kSuccess);
  EXPECT_EQ(widget.GetSelectedTileID(), 26);
}

TEST_F(TileSelectorWidgetTest,
       JumpToTileFromInputDefaultNumericRemainsHexForCompatibility) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.AttachCanvas(canvas_.get());
  widget.SetTileCount(128);
  widget.SetSelectedTile(0);

  auto result = widget.JumpToTileFromInput("10");
  EXPECT_EQ(result, gui::TileSelectorWidget::JumpToTileResult::kSuccess);
  EXPECT_EQ(widget.GetSelectedTileID(), 0x10);
}

TEST_F(TileSelectorWidgetTest, JumpToTileFromInputDecimalOutOfRange) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.AttachCanvas(canvas_.get());
  widget.SetTileCount(64);
  widget.SetSelectedTile(3);

  auto result = widget.JumpToTileFromInput("d:999");
  EXPECT_EQ(result, gui::TileSelectorWidget::JumpToTileResult::kOutOfRange);
  EXPECT_EQ(widget.GetSelectedTileID(), 3);
}

// Test tile origin calculation
TEST_F(TileSelectorWidgetTest, TileOrigin) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  // Test first tile (0,0)
  auto origin = widget.TileOrigin(0);
  EXPECT_FLOAT_EQ(origin.x, config_.draw_offset.x);
  EXPECT_FLOAT_EQ(origin.y, config_.draw_offset.y);

  // Test tile at (1,0)
  origin = widget.TileOrigin(1);
  float expected_x =
      config_.draw_offset.x + (config_.tile_size * config_.display_scale);
  EXPECT_FLOAT_EQ(origin.x, expected_x);
  EXPECT_FLOAT_EQ(origin.y, config_.draw_offset.y);

  // Test tile at (0,1) - first tile of second row
  origin = widget.TileOrigin(8);
  expected_x = config_.draw_offset.x;
  float expected_y =
      config_.draw_offset.y + (config_.tile_size * config_.display_scale);
  EXPECT_FLOAT_EQ(origin.x, expected_x);
  EXPECT_FLOAT_EQ(origin.y, expected_y);

  // Test invalid tile ID
  origin = widget.TileOrigin(64);
  EXPECT_FLOAT_EQ(origin.x, -1.0f);
  EXPECT_FLOAT_EQ(origin.y, -1.0f);
}

TEST_F(TileSelectorWidgetTest, GridContentSizeMatchesConfigGeometry) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  const ImVec2 content_size = widget.GetGridContentSize();
  EXPECT_FLOAT_EQ(content_size.x, 260.0f);
  EXPECT_FLOAT_EQ(content_size.y, 256.0f);
}

TEST_F(TileSelectorWidgetTest, PreferredViewportWidthIsGridPlusStyleScrollbar) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  // 8 columns * 32px + 2 * 2px offset = 260, plus the live style scrollbar.
  ImGui::GetStyle().ScrollbarSize = 14.0f;
  EXPECT_FLOAT_EQ(widget.GetPreferredViewportWidth(), 274.0f);

  // Follows the style (theme density / UI scale), not a hard-coded gutter.
  ImGui::GetStyle().ScrollbarSize = 18.0f;
  EXPECT_FLOAT_EQ(widget.GetPreferredViewportWidth(), 278.0f);
  EXPECT_FLOAT_EQ(widget.GetPreferredViewportWidth(),
                  widget.GetGridContentSize().x +
                      gui::TileSelectorWidget::CurrentScrollbarSize());
}

TEST_F(TileSelectorWidgetTest, StaticPreferredWidthMatchesInstanceWidth) {
  gui::TileSelectorWidget widget("test_widget", config_);
  EXPECT_FLOAT_EQ(gui::TileSelectorWidget::PreferredViewportWidth(
                      config_, gui::TileSelectorWidget::CurrentScrollbarSize()),
                  widget.GetPreferredViewportWidth());
  EXPECT_FLOAT_EQ(
      gui::TileSelectorWidget::PreferredViewportWidth(config_, 10.0f), 270.0f);
}

// Test render without atlas (should not crash)
// NOTE: This test requires a full ImGui frame context which is complex to set up
// in a unit test without SDL/renderer backends. We test the early return path
// where canvas_ is nullptr instead.
TEST_F(TileSelectorWidgetTest, RenderWithoutCanvas) {
  gui::TileSelectorWidget widget("test_widget", config_);
  // Do NOT attach canvas - this tests the early return path

  gfx::Bitmap atlas;
  auto result = widget.Render(atlas, false);

  // With no canvas attached, Render should return early with default result
  EXPECT_FALSE(result.tile_clicked);
  EXPECT_FALSE(result.tile_double_clicked);
  EXPECT_FALSE(result.tile_right_clicked);
  EXPECT_FALSE(result.selection_changed);
  EXPECT_EQ(result.selected_tile, -1);
}

// Test programmatic selection for AI/automation
TEST_F(TileSelectorWidgetTest, ProgrammaticSelection) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.AttachCanvas(canvas_.get());
  widget.SetTileCount(64);

  // Simulate AI/automation selecting tiles programmatically
  for (int i = 0; i < 64; ++i) {
    widget.SetSelectedTile(i);
    EXPECT_EQ(widget.GetSelectedTileID(), i);

    auto origin = widget.TileOrigin(i);
    int expected_col = i % config_.tiles_per_row;
    int expected_row = i / config_.tiles_per_row;
    float expected_x = config_.draw_offset.x +
                       expected_col * config_.tile_size * config_.display_scale;
    float expected_y = config_.draw_offset.y +
                       expected_row * config_.tile_size * config_.display_scale;

    EXPECT_FLOAT_EQ(origin.x, expected_x);
    EXPECT_FLOAT_EQ(origin.y, expected_y);
  }
}

// Test different configs
TEST_F(TileSelectorWidgetTest, DifferentConfigs) {
  // Test with 16x16 grid
  gui::TileSelectorWidget::Config large_config;
  large_config.tile_size = 8;
  large_config.display_scale = 1.0f;
  large_config.tiles_per_row = 16;
  large_config.total_tiles = 256;
  large_config.draw_offset = {0.0f, 0.0f};

  gui::TileSelectorWidget large_widget("large_widget", large_config);
  large_widget.SetTileCount(256);

  for (int i = 0; i < 256; ++i) {
    large_widget.SetSelectedTile(i);
    EXPECT_EQ(large_widget.GetSelectedTileID(), i);
  }
}

// ============================================================================
// Range Filter Tests
// ============================================================================

TEST_F(TileSelectorWidgetTest, SetRangeFilterActivatesFilter) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  widget.SetRangeFilter(10, 30);
  EXPECT_TRUE(widget.has_active_range_filter());
  EXPECT_EQ(widget.filter_range_min(), 10);
  EXPECT_EQ(widget.filter_range_max(), 30);
}

TEST_F(TileSelectorWidgetTest, ClearRangeFilterDeactivates) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  widget.SetRangeFilter(10, 30);
  EXPECT_TRUE(widget.has_active_range_filter());

  widget.ClearRangeFilter();
  EXPECT_FALSE(widget.has_active_range_filter());
}

TEST_F(TileSelectorWidgetTest, RangeFilterClampsToTileCount) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  widget.SetRangeFilter(0, 100);  // Max exceeds total
  EXPECT_TRUE(widget.has_active_range_filter());
  EXPECT_EQ(widget.filter_range_min(), 0);
  EXPECT_EQ(widget.filter_range_max(), 63);  // Clamped to total_tiles - 1
}

TEST_F(TileSelectorWidgetTest, RangeFilterRejectsInvertedRange) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  widget.SetRangeFilter(30, 10);  // min > max
  EXPECT_FALSE(widget.has_active_range_filter());
}

TEST_F(TileSelectorWidgetTest, RangeFilterNegativeMinClampedToZero) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  widget.SetRangeFilter(-5, 20);
  EXPECT_TRUE(widget.has_active_range_filter());
  EXPECT_EQ(widget.filter_range_min(), 0);
  EXPECT_EQ(widget.filter_range_max(), 20);
}

TEST_F(TileSelectorWidgetTest, RangeFilterSingleTile) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);

  widget.SetRangeFilter(32, 32);
  EXPECT_TRUE(widget.has_active_range_filter());
  EXPECT_EQ(widget.filter_range_min(), 32);
  EXPECT_EQ(widget.filter_range_max(), 32);
}

// SetRangeFilter with both values > total_tiles_ should not activate the
// filter (both clamp, then min > max, so early return).
TEST_F(TileSelectorWidgetTest, RangeFilterBothOutOfBoundsDoesNotActivate) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);  // tiles 0..63

  widget.SetRangeFilter(100, 200);
  EXPECT_FALSE(widget.has_active_range_filter());
}

// SetRangeFilter with min in range and max out of range should activate with
// clamped max (not the same as both-out-of-bounds case).
TEST_F(TileSelectorWidgetTest, RangeFilterMinInRangeMaxOutClamps) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);  // tiles 0..63

  widget.SetRangeFilter(10, 200);
  EXPECT_TRUE(widget.has_active_range_filter());
  EXPECT_EQ(widget.filter_range_min(), 10);
  EXPECT_EQ(widget.filter_range_max(), 63);  // clamped to total_tiles - 1
}

// Copy Tile ID copies the selected (right-clicked) tile as 0x-prefixed hex.
TEST_F(TileSelectorWidgetTest, CopyTileIdMenuItemCopiesSelectedTile) {
  gui::TileSelectorWidget widget("test_widget", config_);
  widget.SetTileCount(64);
  widget.SetSelectedTile(0x1A);

  const auto item = widget.CopyTileIdMenuItem();
  EXPECT_EQ(item.label, "Copy Tile ID");
  ASSERT_TRUE(item.enabled_condition);
  EXPECT_TRUE(item.enabled_condition());
  ASSERT_TRUE(item.callback);
  item.callback();
  ASSERT_THAT(ImGui::GetClipboardText(), NotNull());
  EXPECT_STREQ(ImGui::GetClipboardText(), "0x01A");
}

TEST_F(TileSelectorWidgetTest, HoverTooltipToggleAndAltPeek) {
  gui::TileSelectorWidget default_widget("default_hover_widget", config_);
  EXPECT_FALSE(default_widget.show_hover_tooltip());
  EXPECT_FALSE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      default_widget.show_hover_tooltip(), /*alt_held=*/false));
  EXPECT_TRUE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      default_widget.show_hover_tooltip(), /*alt_held=*/true));

  config_.show_hover_tooltip = true;
  gui::TileSelectorWidget widget("hover_toggle_widget", config_);
  EXPECT_TRUE(widget.show_hover_tooltip());
  EXPECT_TRUE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      widget.show_hover_tooltip(), /*alt_held=*/false));

  widget.SetShowHoverTooltip(false);
  EXPECT_FALSE(widget.show_hover_tooltip());
  EXPECT_FALSE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      widget.show_hover_tooltip(), /*alt_held=*/false));
  EXPECT_TRUE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      widget.show_hover_tooltip(), /*alt_held=*/true));
}

TEST_F(TileSelectorWidgetTest,
       VisibleTileCountAndEmptyDisplayOrderRenderClearFilterState) {
  ImGui::GetIO().IniFilename = nullptr;
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  gui::TileSelectorWidget widget("empty_filter_widget", config_);
  widget.AttachCanvas(canvas_.get());
  EXPECT_EQ(widget.VisibleTileCount(), 64);

  widget.SetRangeFilter(0x10, 0x1F);
  EXPECT_EQ(widget.VisibleTileCount(), 16);

  widget.SetDisplayOrder({0x02, 0x12, 0x14, 0x30});
  EXPECT_EQ(widget.VisibleTileCount(), 2);

  // Empty display order reports 0 visible tiles and renders an empty state
  // with a 1-click Clear filter action without crashing.
  widget.ClearRangeFilter();
  widget.SetDisplayOrder({});
  EXPECT_EQ(widget.VisibleTileCount(), 0);

  gfx::Bitmap atlas;
  ImGui::NewFrame();
  ImGui::SetNextWindowSize(ImVec2(320.0f, 240.0f));
  ImGui::Begin("EmptyTileHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  ImGui::LogToBuffer();
  const auto res = widget.Render(atlas, /*atlas_ready=*/false);
  const std::string log_text = GImGui->LogBuffer.c_str();
  ImGui::LogFinish();
  ImGui::End();
  ImGui::Render();

  EXPECT_FALSE(res.tile_clicked);
  EXPECT_NE(log_text.find("No matching tiles"), std::string::npos);
  EXPECT_NE(log_text.find("Clear filter"), std::string::npos);
}

}  // namespace test
}  // namespace yaze
