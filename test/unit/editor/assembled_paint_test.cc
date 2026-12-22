#include "app/editor/graphics/assembled_paint.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/editor/graphics/ui/usage/usage_preview_view.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_id_registry.h"
#include "gtest/gtest.h"
#include "imgui/imgui_internal.h"

namespace yaze::editor {

class AssembledPaintTestPeer {
 public:
  static bool Playing(const UsagePreviewView& view) {
    return view.pose_playing_;
  }
  static const std::string& Error(const UsagePreviewView& view) {
    return view.assembled_paint_error_;
  }
  static void ShowFrame(UsagePreviewView& view,
                        const core::CustomGfxPreviewPose& pose, size_t frame) {
    view.pose_playing_ = false;
    view.ApplyPoseFrame(pose, frame);
  }
  static void ShowPose(UsagePreviewView& view,
                       const UsagePreviewView::ActiveCustomAssetInfo& info,
                       int pose) {
    view.active_pose_index_ = pose;
    ShowFrame(view, info.asset.preview_poses[static_cast<size_t>(pose)], 0);
  }
  static usage_preview::PreviewImage Image(
      const UsagePreviewView& view, const GraphicsScratchAsset* scratch,
      const UsagePreviewView::ActiveCustomAssetInfo& info) {
    uint64_t hash = 0;
    return view.BuildAssembledPreviewImage(scratch, info, &hash);
  }
  static const std::string& Palette(const UsagePreviewView& view) {
    return view.assembled_palette_;
  }
};

namespace {

using assembled_paint::DescribeOtherUses;
using assembled_paint::Figure;
using assembled_paint::PickPixel;
using assembled_paint::PiecePixelAt;
using assembled_paint::SourcePixel;
using assembled_paint::SourcePixelAt;
using assembled_paint::SpotsUsingTile;
using assembled_paint::StrokePixel;

// 2x2 figure: plain, h-flipped, v-flipped on page 1, empty.
Figure TestFigure() {
  Figure figure;
  figure.cells = {
      {17, false, false, -1}, {2, true, false, -1}, {35, false, true, 1}, {}};
  figure.cols = 2;
  figure.rows = 2;
  figure.active_page = 0;
  figure.page_count = 2;
  return figure;
}

TEST(AssembledPaintMappingTest, MapsPlainAndFlippedCells) {
  const auto figure = TestFigure();
  auto pixel = SourcePixelAt(figure, 3, 1);
  ASSERT_TRUE(pixel);
  EXPECT_EQ(pixel->cell, 0u);
  EXPECT_EQ(pixel->page, 0);
  EXPECT_EQ(pixel->tile, 17);
  EXPECT_EQ(pixel->x, 11);
  EXPECT_EQ(pixel->y, 9);

  pixel = SourcePixelAt(figure, 8, 5);  // h-flip: left edge reads column 7
  ASSERT_TRUE(pixel);
  EXPECT_EQ(pixel->x, 2 * 8 + 7);
  EXPECT_EQ(pixel->y, 5);

  pixel = SourcePixelAt(figure, 2, 8);  // v-flip: top edge reads row 7
  ASSERT_TRUE(pixel);
  EXPECT_EQ(pixel->page, 1);
  EXPECT_EQ(pixel->x, 3 * 8 + 2);
  EXPECT_EQ(pixel->y, 2 * 8 + 7);
}

TEST(AssembledPaintMappingTest, MapsBothFlipsTogether) {
  Figure figure;
  figure.cells = {{0, true, true, -1}};
  figure.cols = figure.rows = 1;
  const auto pixel = SourcePixelAt(figure, 1, 2);
  ASSERT_TRUE(pixel);
  EXPECT_EQ(pixel->x, 6);
  EXPECT_EQ(pixel->y, 5);
}

TEST(AssembledPaintMappingTest, IgnoresEmptyOutsideAndMissingPages) {
  auto figure = TestFigure();
  EXPECT_FALSE(SourcePixelAt(figure, 12, 12));
  EXPECT_FALSE(SourcePixelAt(figure, -1, 0));
  EXPECT_FALSE(SourcePixelAt(figure, 0, -1));
  EXPECT_FALSE(SourcePixelAt(figure, 16, 0));
  EXPECT_FALSE(SourcePixelAt(figure, 0, 16));
  figure.cells[0].page = 2;
  EXPECT_FALSE(SourcePixelAt(figure, 0, 0));
  figure.cells[0] = {64, false, false, -1};
  EXPECT_FALSE(SourcePixelAt(figure, 0, 0));
  figure.cells.resize(1);
  EXPECT_FALSE(SourcePixelAt(figure, 8, 8));
}

TEST(AssembledPaintMappingTest, NamesEveryOtherPlaceATileIsDrawn) {
  core::CustomGfxPreviewPose postman;
  postman.name = "Postman";
  postman.width_tiles = 1;
  postman.height_tiles = 2;
  postman.frames = {{{{4, false, false, -1}, {36, false, false, -1}}, 180},
                    {{{6, false, false, -1}, {36, true, false, -1}}, 180}};
  core::CustomGfxPreviewPose other_page;
  other_page.name = "Other page";
  other_page.width_tiles = other_page.height_tiles = 1;
  other_page.frames = {{{{36, false, false, 1}}, 180}};
  const std::vector<core::CustomGfxPreviewPose> poses = {postman, other_page};

  Figure figure;
  figure.cells = postman.frames[0].tiles;
  figure.cols = 1;
  figure.rows = 2;
  figure.page_count = 2;
  const auto shared = SourcePixelAt(figure, 0, 8);
  ASSERT_TRUE(shared);
  EXPECT_EQ(DescribeOtherUses(poses, figure, *shared, 0, 0), "Postman frame 2");
  const auto own = SourcePixelAt(figure, 0, 0);
  ASSERT_TRUE(own);
  EXPECT_EQ(DescribeOtherUses(poses, figure, *own, 0, 0), "");

  figure.cells[0] = {36, false, false, -1};
  EXPECT_EQ(DescribeOtherUses({}, figure, *shared, -1, 0),
            "another spot in this grid");
}

TEST(AssembledPaintMappingTest, FlipsA16x16PieceAsAWhole) {
  Figure figure;
  figure.cols = figure.rows = 3;
  figure.pieces = {{2, 5, 3, 16, true, true}};
  // Top left of the flipped piece is the bottom right of tile 2+17.
  auto pixel = PiecePixelAt(figure, 0, 5, 3);
  ASSERT_TRUE(pixel);
  EXPECT_EQ(pixel->tile, 19);
  EXPECT_EQ(pixel->x, 2 * 8 + 15);
  EXPECT_EQ(pixel->y, 15);
  pixel = PiecePixelAt(figure, 0, 5 + 15, 3 + 1);
  ASSERT_TRUE(pixel);
  EXPECT_EQ(pixel->tile, 18);
  EXPECT_EQ(pixel->x, 2 * 8);
  EXPECT_EQ(pixel->y, 14);
  EXPECT_FALSE(PiecePixelAt(figure, 0, 4, 3));
  EXPECT_FALSE(PiecePixelAt(figure, 0, 21, 3));
  EXPECT_FALSE(PiecePixelAt(figure, 1, 5, 3));

  // Tile 3 is the right column of the source, so it shows at bottom left.
  const auto spots = SpotsUsingTile(figure, 0, 3);
  ASSERT_EQ(spots.size(), 1u);
  EXPECT_EQ(spots[0].x, 5);
  EXPECT_EQ(spots[0].y, 11);
}

TEST(AssembledPaintMappingTest, PicksTheFrontmostOpaquePiece) {
  Figure figure;
  figure.cols = figure.rows = 1;
  figure.pieces = {{1, 0, 0, 8}, {2, 0, 0, 8}, {3, 0, 0, 8}};
  figure.pieces[0].palette = "sp2";
  figure.pieces[1].palette = figure.pieces[2].palette = "primary";
  std::vector<int> colors = {0, 0, 0, 0};  // By tile
  const auto color_at = [&](const SourcePixel& pixel) {
    return colors[static_cast<size_t>(pixel.tile)];
  };
  const auto pick = [&] {
    return PickPixel(figure, 0, 0, color_at)->tile;
  };
  const auto stroke = [&](const char* palette) {
    const auto pixel = StrokePixel(figure, 0, 0, palette, color_at);
    return pixel ? pixel->tile : -1;
  };
  EXPECT_EQ(pick(), 1);  // Everything transparent: frontmost piece
  EXPECT_EQ(stroke("primary"), 2);
  colors = {0, 0, 0, 7};
  EXPECT_EQ(pick(), 3);
  EXPECT_EQ(stroke("primary"), 3);
  EXPECT_EQ(stroke("sp2"), 1);  // Grows the front piece over the body
  colors = {0, 5, 0, 7};
  EXPECT_EQ(pick(), 1);
  EXPECT_EQ(stroke("sp2"), 1);
  EXPECT_EQ(stroke("primary"), -1);  // Hidden behind the front piece
}

// Drives the real Assembled tab with mouse events over a two-page sheet.
class AssembledPaintTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gfx::Arena::Get().ClearTextureQueue();
    directory_ =
        std::filesystem::temp_directory_path() /
        ("yaze-assembled-paint-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(std::filesystem::create_directory(directory_));
    std::ofstream(directory_ / "npc.bin", std::ios::binary)
        << std::string(4096, '\0');

    info_.manifest.code_root = directory_.string();
    info_.manifest.default_sync_command = "exit 0";
    auto& asset = info_.asset;
    asset.id = "npc";
    asset.label = "NPC";
    asset.yaze_4bpp_bin = "npc.bin";
    asset.allowed_index_mask = 0x00FF;
    asset.pages.resize(2);
    asset.pages[0].hex = "00";
    asset.pages[1].hex = "01";
    asset.pages[1].offset = 2048;
    asset.pages[0].editable_tiles = UINT64_MAX & ~(uint64_t{1} << 5);
    // Frame 1: [17] [2 h-flip] / [35 v-flip, page 1] [empty].
    // Frame 2: [17] [5, locked] / [empty] [empty].
    core::CustomGfxPreviewPose pose;
    pose.name = "Peddler";
    pose.frames = {
        {{{17, false, false, -1},
          {2, true, false, -1},
          {35, false, true, 1},
          {}},
         180},
        {{{17, false, false, -1}, {5, false, false, -1}, {}, {}}, 180}};
    asset.preview_poses = {pose};
    info_.manifest.assets = {asset};

    previous_context_ = ImGui::GetCurrentContext();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1000, 1100);
    io.DeltaTime = 1.0f / 60.0f;
    io.ConfigInputTrickleEventQueue = false;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.AddMousePosEvent(-1000, -1000);

    scratch_ = std::make_unique<GraphicsScratchView>(
        &state_, &history_, (directory_ / "library.json").string());
    const auto opened = scratch_->OpenCustomSheetPage(info_.manifest, asset, 0);
    ASSERT_TRUE(opened.ok()) << opened;
    page0_ = scratch_->selected_id();
    state_.active_scratch_asset_id = page0_;
    state_.current_tool = PixelTool::kPencil;
    state_.current_color_index = 3;

    view_ = std::make_unique<UsagePreviewView>(&state_);
    view_->SetScratchAssetProvider(
        [this](uint64_t id) { return scratch_->AssetById(id); });
    view_->SetActiveCustomAssetProvider([this] {
      return std::optional<UsagePreviewView::ActiveCustomAssetInfo>(info_);
    });
    view_->SetScratchView(scratch_.get());
    view_->RequestAssembledTab();
    for (int i = 0; i < 4; ++i)
      Draw();
  }

  void TearDown() override {
    view_.reset();
    scratch_.reset();
    gfx::Arena::Get().ClearTextureQueue();
    gui::WidgetIdRegistry::Instance().Clear();
    if (ImGui::GetCurrentContext())
      ImGui::DestroyContext();
    ImGui::SetCurrentContext(previous_context_);
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
  }

  void Draw() {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(700, 1050), ImGuiCond_Always);
    ImGui::Begin("AssembledHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::LogToBuffer();
    view_->Draw();
    log_ = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
  }

  std::optional<gui::WidgetIdRegistry::WidgetInfo> Canvas() {
    for (const auto& [path, widget] :
         gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
      if (widget.label ==
          gui::WidgetIdRegistry::NormalizeLabel("AssembledPixels"))
        return widget;
    }
    return std::nullopt;
  }

  // Moves the pointer to the middle of an assembled pixel (16x16 figure).
  void MoveTo(int x, int y) {
    const auto canvas = Canvas();
    ASSERT_TRUE(canvas);
    const float zoom = (canvas->bounds.max_x - canvas->bounds.min_x) / 16.0f;
    ImGui::GetIO().AddMousePosEvent(canvas->bounds.min_x + (x + 0.5f) * zoom,
                                    canvas->bounds.min_y + (y + 0.5f) * zoom);
    Draw();
  }
  void Button(int button, bool down) {
    ImGui::GetIO().AddMouseButtonEvent(button, down);
    Draw();
  }
  void ClickAt(int x, int y) {
    MoveTo(x, y);
    Button(0, true);
    Button(0, false);
  }

  const std::vector<uint8_t>& Pixels(uint64_t id) {
    return scratch_->AssetById(id)->pixels;
  }
  // Every changed pixel as y * 128 + x.
  static std::vector<size_t> Changed(const std::vector<uint8_t>& before,
                                     const std::vector<uint8_t>& after) {
    std::vector<size_t> changed;
    for (size_t i = 0; i < before.size(); ++i) {
      if (before[i] != after[i])
        changed.push_back(i);
    }
    return changed;
  }

  std::filesystem::path directory_;
  UsagePreviewView::ActiveCustomAssetInfo info_;
  GraphicsEditorState state_;
  UndoManager history_;
  std::unique_ptr<GraphicsScratchView> scratch_;
  std::unique_ptr<UsagePreviewView> view_;
  uint64_t page0_ = 0;
  std::string log_;
  ImGuiContext* previous_context_ = nullptr;
};

TEST_F(AssembledPaintTest, ClickChangesExactlyTheMappedSourcePixel) {
  const auto before = Pixels(page0_);
  ClickAt(8, 5);  // h-flipped tile 2, left edge
  EXPECT_EQ(Changed(before, Pixels(page0_)),
            std::vector<size_t>{5 * 128 + 2 * 8 + 7});
  EXPECT_EQ(Pixels(page0_)[5 * 128 + 23], 3);
  EXPECT_FALSE(scratch_->HasActiveStroke());
}

TEST_F(AssembledPaintTest, DragIsOneUndoStepAndLeavesNoGaps) {
  const auto before = Pixels(page0_);
  MoveTo(0, 0);
  Button(0, true);
  MoveTo(7, 0);
  MoveTo(7, 6);
  Button(0, false);
  const auto painted = Pixels(page0_);
  EXPECT_EQ(Changed(before, painted).size(), 14u);
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(Pixels(page0_), before);
  ASSERT_TRUE(history_.Redo().ok());
  EXPECT_EQ(Pixels(page0_), painted);
}

TEST_F(AssembledPaintTest, DragAcrossPagesIsOneUndoStep) {
  const auto before = Pixels(page0_);
  MoveTo(0, 7);
  Button(0, true);
  const auto* page1 = scratch_->FindCustomSheetPage("npc", 1);
  ASSERT_NE(page1, nullptr);
  const uint64_t page1_id = page1->id;
  EXPECT_EQ(scratch_->selected_id(), page0_);
  EXPECT_EQ(state_.active_scratch_asset_id, page0_);
  const auto page1_before = Pixels(page1_id);
  MoveTo(0, 8);
  Button(0, false);

  // Assembled (0,8) is the top of tile 35 on page 1, flipped vertically.
  EXPECT_EQ(Changed(before, Pixels(page0_)), std::vector<size_t>{15 * 128 + 8});
  EXPECT_EQ(Changed(page1_before, Pixels(page1_id)),
            std::vector<size_t>{23 * 128 + 24});
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(Pixels(page0_), before);
  EXPECT_EQ(Pixels(page1_id), page1_before);
}

TEST_F(AssembledPaintTest, EmptyCellIgnoresInput) {
  const auto before = Pixels(page0_);
  const size_t assets = scratch_->library().assets.size();
  ClickAt(12, 12);
  EXPECT_EQ(Pixels(page0_), before);
  EXPECT_FALSE(scratch_->HasActiveStroke());
  EXPECT_EQ(scratch_->library().assets.size(), assets);
}

TEST_F(AssembledPaintTest, ForbiddenColorIsRejectedWithAReason) {
  const auto before = Pixels(page0_);
  state_.current_color_index = 9;
  ClickAt(1, 1);
  EXPECT_EQ(Pixels(page0_), before);
  Draw();
  EXPECT_NE(log_.find("Palette index 9 is forbidden"), std::string::npos)
      << log_;
}

TEST_F(AssembledPaintTest, LockedTileStaysUnchanged) {
  // Frame 2's second cell is the locked tile 5.
  AssembledPaintTestPeer::ShowFrame(*view_, info_.asset.preview_poses[0], 1);
  Draw();
  const auto before = Pixels(page0_);
  MoveTo(9, 1);
  EXPECT_NE(log_.find("This tile is locked"), std::string::npos) << log_;
  ClickAt(9, 1);
  EXPECT_EQ(Pixels(page0_), before);
  EXPECT_FALSE(AssembledPaintTestPeer::Error(*view_).empty());
}

TEST_F(AssembledPaintTest, SharedTileIsNamedAndPlaybackPauses) {
  ASSERT_TRUE(AssembledPaintTestPeer::Playing(*view_));
  ClickAt(1, 1);
  EXPECT_FALSE(AssembledPaintTestPeer::Playing(*view_));
  Draw();
  EXPECT_NE(log_.find("Also used by: Peddler frame 2"), std::string::npos)
      << log_;
  MoveTo(9, 1);
  EXPECT_EQ(log_.find("Also used by"), std::string::npos) << log_;
}

TEST_F(AssembledPaintTest, RightClickAndEyedropperPickTheSourceColor) {
  state_.current_color_index = 6;
  ClickAt(2, 2);
  state_.current_color_index = 1;
  MoveTo(2, 2);
  Button(1, true);
  Button(1, false);
  EXPECT_EQ(state_.current_color_index, 6);

  state_.current_color_index = 1;
  state_.current_tool = PixelTool::kEyedropper;
  const auto before = Pixels(page0_);
  ClickAt(2, 2);
  EXPECT_EQ(state_.current_color_index, 6);
  EXPECT_EQ(Pixels(page0_), before);
}

TEST_F(AssembledPaintTest, EscapeCancelsTheStroke) {
  const auto before = Pixels(page0_);
  MoveTo(0, 0);
  Button(0, true);
  MoveTo(4, 0);
  EXPECT_NE(Pixels(page0_), before);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  Draw();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  MoveTo(6, 0);
  EXPECT_EQ(Pixels(page0_), before);
  EXPECT_FALSE(scratch_->HasActiveStroke());
  Button(0, false);
  EXPECT_EQ(Pixels(page0_), before);
}

TEST_F(AssembledPaintTest, ReleaseWhileHiddenStillEndsTheStroke) {
  MoveTo(0, 0);
  Button(0, true);
  ASSERT_TRUE(scratch_->HasActiveStroke());
  ImGui::GetIO().AddMouseButtonEvent(0, false);
  ImGui::NewFrame();
  view_->FinishReleasedPaint();
  EXPECT_FALSE(scratch_->HasActiveStroke());
  ImGui::Render();
  ASSERT_TRUE(history_.CanUndo());
}

TEST_F(AssembledPaintTest, SaveAndSyncWritesThePaintedPixel) {
  ClickAt(0, 0);  // tile 17, color 3: planes 0 and 1 of its first pixel
  ASSERT_TRUE(scratch_->SaveAndSyncAsset(page0_).ok());
  ASSERT_TRUE(scratch_->WaitForSync().ok());
  std::ifstream input(directory_ / "npc.bin", std::ios::binary);
  const std::string saved(std::istreambuf_iterator<char>(input), {});
  std::string expected(4096, '\0');
  expected[17 * 32] = '\x80';
  expected[17 * 32 + 1] = '\x80';
  EXPECT_EQ(saved, expected);
}

TEST_F(AssembledPaintTest, WithoutADocumentTheViewIsReadOnly) {
  view_->SetScratchView(nullptr);
  Draw();
  EXPECT_FALSE(Canvas());
}

// A 16x16 pose with two palettes, front to back: a hat (tile 40, "sp2") at
// (4,2), then a body drawn from one 8x16 half and its mirror ("primary").
class AssembledPiecesTest : public AssembledPaintTest {
 protected:
  void SetUp() override {
    AssembledPaintTest::SetUp();
    std::string sp2(32, '\0');
    sp2[2 * 3] = '\x1F';  // Color 3 is red.
    std::ofstream(directory_ / "sp2.pal", std::ios::binary) << sp2;
    auto& asset = info_.asset;
    asset.companion_pals["sp2"] = "sp2.pal";
    core::CustomGfxPreviewPose pose;
    pose.name = "Pieces";
    pose.frames.resize(1);
    pose.frames[0].pieces = {{40, 4, 2, 8, false, false, -1, "sp2"},
                             {17, 0, 0, 8},
                             {33, 0, 8, 8},
                             {17, 8, 0, 8, true},
                             {33, 8, 8, 8, true}};
    asset.preview_poses.push_back(pose);
    info_.manifest.assets = {asset};
    view_->SetCustomPreviewCache(&cache_);
    ShowPose(1);
  }
  void TearDown() override {
    AssembledPaintTest::TearDown();
    cache_.Clear();
  }
  void ShowPose(int index) {
    AssembledPaintTestPeer::ShowPose(*view_, info_, index);
    Draw();
  }
  std::array<uint8_t, 4> Shown(int x, int y) {
    const auto image = AssembledPaintTestPeer::Image(
        *view_, scratch_->AssetById(page0_), info_);
    std::array<uint8_t, 4> color{};
    std::copy_n(image.pixels.begin() + (y * image.width + x) * 4, 4,
                color.begin());
    return color;
  }
  static std::array<uint8_t, 4> Rgba(uint16_t c) {
    const auto channel = [&](int shift) {
      return static_cast<uint8_t>((c >> shift & 31) * 255 / 31);
    };
    return {channel(0), channel(5), channel(10), 255};
  }

  CustomGfxPreviewCache cache_;
};

TEST_F(AssembledPiecesTest, PaintsAndShowsEachPieceInItsOwnPalette) {
  const auto before = Pixels(page0_);
  ClickAt(5, 3);  // Everything transparent: the hat is in front.
  const size_t hat = (2 * 8 + 1) * 128 + 8 * 8 + 1;
  EXPECT_EQ(Changed(before, Pixels(page0_)), std::vector<size_t>{hat});
  EXPECT_EQ(Pixels(page0_)[hat], 3);
  EXPECT_EQ(AssembledPaintTestPeer::Palette(*view_), "sp2");
  EXPECT_EQ(Shown(5, 3), (std::array<uint8_t, 4>{255, 0, 0, 255}));
  Draw();
  EXPECT_NE(log_.find("Colors: sp2 palette"), std::string::npos) << log_;

  const auto with_hat = Pixels(page0_);
  ClickAt(0, 0);  // Only the body is here.
  EXPECT_EQ(Changed(with_hat, Pixels(page0_)),
            std::vector<size_t>{8 * 128 + 8});
  EXPECT_EQ(AssembledPaintTestPeer::Palette(*view_), "primary");
  const auto body = Rgba(scratch_->AssetById(page0_)->palette[3]);
  EXPECT_EQ(Shown(0, 0), body);
  EXPECT_EQ(Shown(15, 0), body);  // Mirrored half
  EXPECT_NE(Shown(0, 0), Shown(5, 3));
  EXPECT_EQ(Shown(1, 1)[3], 0);
  Draw();
  EXPECT_NE(log_.find("another spot in this pose"), std::string::npos) << log_;
}

TEST_F(AssembledPiecesTest, ClickReachesTheBodyThroughATransparentHat) {
  MoveTo(1, 3);
  Button(0, true);
  MoveTo(5, 3);  // The drag began on the body, so it stays on the body.
  Button(0, false);
  const auto painted = Pixels(page0_);
  EXPECT_EQ(painted[(8 + 3) * 128 + 8 + 5], 3);
  EXPECT_EQ(painted[(16 + 1) * 128 + 64 + 1], 0);
  state_.current_color_index = 6;
  ClickAt(5, 3);  // The hat is transparent here and the body is not.
  EXPECT_EQ(Pixels(page0_)[(8 + 3) * 128 + 8 + 5], 6);
  EXPECT_EQ(Pixels(page0_)[(16 + 1) * 128 + 64 + 1], 0);
}

TEST_F(AssembledPiecesTest, EraserDoesNotReachThePieceBehind) {
  MoveTo(0, 3);
  Button(0, true);
  MoveTo(7, 3);
  Button(0, false);
  const auto body = Pixels(page0_);
  // A drag that begins on the hat grows it over the body.
  MoveTo(5, 4);
  Button(0, true);
  MoveTo(5, 3);
  Button(0, false);
  const size_t hat = (16 + 1) * 128 + 64 + 1;
  ASSERT_EQ(Pixels(page0_)[hat], 3);
  state_.current_tool = PixelTool::kEraser;
  MoveTo(5, 3);
  Button(0, true);
  MoveTo(6, 3);
  MoveTo(5, 3);
  Button(0, false);
  EXPECT_EQ(Pixels(page0_)[hat], 0);
  EXPECT_EQ(Pixels(page0_)[(8 + 3) * 128 + 8 + 5], 3);
  EXPECT_EQ(Pixels(page0_)[(8 + 3) * 128 + 8 + 6], 3);
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(Pixels(page0_)[hat], 3);
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(Pixels(page0_), body);
}

TEST_F(AssembledPiecesTest, GridPoseStillUsesThePagePalette) {
  ShowPose(0);
  ClickAt(8, 5);
  EXPECT_EQ(Pixels(page0_)[5 * 128 + 23], 3);
  EXPECT_EQ(Shown(8, 5), Rgba(scratch_->AssetById(page0_)->palette[3]));
  Draw();
  EXPECT_EQ(log_.find("Colors:"), std::string::npos) << log_;
}

}  // namespace
}  // namespace yaze::editor
