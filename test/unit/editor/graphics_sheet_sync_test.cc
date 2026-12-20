#include "app/editor/graphics/graphics_sheet_sync.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_undo_actions.h"
#include "app/editor/graphics/palette_pixel_command.h"
#include "app/editor/graphics/pixel_editor_panel.h"
#include "app/editor/graphics/sheet_image_import.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/editor/graphics/usage_preview.h"
#include "app/editor/overworld/overworld_graphics_context.h"
#include "app/editor/registry/undo_manager.h"
#include "app/gfx/resource/arena.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/graphics_sheet_store.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {

class PixelEditorPanelTestPeer {
 public:
  static void BeginStroke(PixelEditorPanel& panel) { panel.BeginStroke(); }
  static void EndStroke(PixelEditorPanel& panel) { panel.EndStroke(); }
  static void Pencil(PixelEditorPanel& panel, int x, int y) {
    panel.ApplyPencil(x, y);
  }
  static void Fill(PixelEditorPanel& panel, int x, int y) {
    panel.ApplyFill(x, y);
  }
  static void ApplyNavigation(PixelEditorPanel& panel) {
    panel.ApplyPendingNavigation();
  }
};

class DonorStampTestPeer {
 public:
  static absl::Status Capture(PixelEditorPanel& panel, int left, int top,
                              int right, int bottom) {
    panel.donor_.x0 = left;
    panel.donor_.y0 = top;
    panel.donor_.x1 = right;
    panel.donor_.y1 = bottom;
    return panel.CaptureDonorStamp();
  }
  static void Paint(PixelEditorPanel& panel, int x, int y) {
    panel.PaintDonorStamp(x, y);
  }
};
namespace {

constexpr uint16_t kSheet = 0x21;
constexpr size_t kSheetBytes = zelda3::GraphicsSheetStore::kSheetBytes;

std::vector<uint8_t> Pattern() {
  std::vector<uint8_t> pixels(kSheetBytes);
  for (size_t i = 0; i < pixels.size(); ++i) {
    pixels[i] = static_cast<uint8_t>((i / 8) % 4);
  }
  return pixels;
}

// A loaded session: its store holds every sheet, the Arena shows kSheet and
// belongs to it. Restores the Arena afterwards.
class SheetSyncTest : public ::testing::Test {
 protected:
  void SetUp() override {
    data_ = std::make_unique<zelda3::GameData>();
    data_->graphics_buffer.assign(223 * kSheetBytes, 0);
    const auto pixels = Pattern();
    std::copy(pixels.begin(), pixels.end(),
              data_->graphics_buffer.begin() + kSheet * kSheetBytes);
    data_->sheet_store.MarkAllSheetsChanged();

    auto& arena = gfx::Arena::Get();
    saved_owner_ = arena.gfx_sheets_owner();
    bitmap_ = &arena.mutable_gfx_sheets()->at(kSheet);
    saved_bitmap_ = std::move(*bitmap_);
    bitmap_->Create(128, 32, 8, pixels);
    arena.set_gfx_sheets_owner(data_.get());
    AttachSheetStore(state_, data_.get());
  }
  void TearDown() override {
    *bitmap_ = std::move(saved_bitmap_);
    gfx::Arena::Get().set_gfx_sheets_owner(saved_owner_);
  }

  std::vector<uint8_t> StoreSheet() const {
    const auto span = data_->sheet_store.Sheet(kSheet);
    return std::vector<uint8_t>(span.begin(), span.end());
  }

  std::unique_ptr<zelda3::GameData> data_;
  GraphicsEditorState state_;
  gfx::Bitmap* bitmap_ = nullptr;
  gfx::Bitmap saved_bitmap_;
  const void* saved_owner_ = nullptr;
};

TEST_F(SheetSyncTest, ExpandedSheetCommitRefreshesArenaRevision) {
  constexpr uint16_t expanded = 0xFE;
  data_->graphics_buffer.resize(255 * kSheetBytes, 0);
  data_->sheet_store.MarkAllSheetsChanged();
  auto& bitmap = gfx::Arena::Get().mutable_gfx_sheets()->at(expanded);
  auto previous = std::move(bitmap);
  auto restore = absl::MakeCleanup([&] { bitmap = std::move(previous); });
  bitmap.Create(128, 32, 8, std::vector<uint8_t>(kSheetBytes, 0));
  AttachSheetStore(state_, data_.get());
  ASSERT_EQ(state_.arena_revisions.size(), 255u);
  const auto before = data_->sheet_store.Revision(expanded);
  const auto legacy = data_->sheet_store.Revision(kSheet);
  auto edited = Pattern();
  edited[9] = 7;
  ASSERT_TRUE(CommitSheetPixels(state_, expanded, edited).ok());
  const auto pixels = data_->sheet_store.Sheet(expanded);
  ASSERT_EQ(pixels.size(), edited.size());
  EXPECT_TRUE(std::equal(pixels.begin(), pixels.end(), edited.begin()));
  EXPECT_EQ(bitmap.vector(), edited);
  EXPECT_NE(data_->sheet_store.Revision(expanded), before);
  EXPECT_EQ(state_.arena_revisions.at(expanded),
            data_->sheet_store.Revision(expanded));
  EXPECT_TRUE(state_.modified_sheets.contains(expanded));
  EXPECT_EQ(data_->sheet_store.Revision(kSheet), legacy);
  EXPECT_EQ(state_.arena_revisions.at(kSheet), legacy);
  EXPECT_EQ(StoreSheet(), Pattern());
  EXPECT_EQ(bitmap_->vector(), Pattern());
}

TEST_F(SheetSyncTest, CommitWritesTheStoreThenTheArena) {
  auto edited = Pattern();
  edited[5] = 7;
  const uint64_t before = data_->sheet_store.Revision(kSheet);
  ASSERT_TRUE(CommitSheetPixels(state_, kSheet, edited).ok());
  EXPECT_EQ(StoreSheet(), edited);
  EXPECT_EQ(bitmap_->vector(), edited);
  EXPECT_NE(data_->sheet_store.Revision(kSheet), before);
  EXPECT_TRUE(state_.modified_sheets.contains(kSheet));
}

TEST_F(SheetSyncTest, WritesAreRefusedWhileTheArenaShowsAnotherRom) {
  zelda3::GameData* other = nullptr;
  gfx::Arena::Get().set_gfx_sheets_owner(&other);
  auto edited = Pattern();
  edited[5] = 7;
  EXPECT_FALSE(CommitSheetPixels(state_, kSheet, edited).ok());
  EXPECT_EQ(StoreSheet(), Pattern());
  EXPECT_EQ(bitmap_->vector(), Pattern());
  EXPECT_FALSE(state_.HasUnsavedChanges());
}

TEST_F(SheetSyncTest, SyncShowsStoreChangesInTheArena) {
  EXPECT_EQ(SyncArenaFromStore(state_), 0);
  auto edited = Pattern();
  edited[100] = 6;
  // A writer that is not the Graphics editor (a later migration step).
  ASSERT_TRUE(data_->sheet_store.WriteSheet(kSheet, edited).ok());
  EXPECT_EQ(bitmap_->vector(), Pattern());
  EXPECT_EQ(SyncArenaFromStore(state_), 1);
  EXPECT_EQ(bitmap_->vector(), edited);
  EXPECT_EQ(SyncArenaFromStore(state_), 0);
}

TEST_F(SheetSyncTest, WorldUndoDoesNotPaintTheCurrentlyDisplayedWorld) {
  using World = zelda3::GfxSheetWindowWorld;
  const auto visible = StoreSheet();
  const std::vector<uint8_t> before(kSheetBytes, 3);
  auto after = before;
  after[9] = 6;
  data_->source_world_sheet_pixels[3][kSheet] = after;
  state_.oosg_edit_world = World::kLightWorld;
  auto diff = MakeSheetPixelDiff(kSheet, before, after);
  diff.world = World::kDungeon;
  ASSERT_TRUE(ApplySheetPixelDiff(state_, diff, false).ok());
  EXPECT_EQ(data_->source_world_sheet_pixels[3][kSheet], before);
  EXPECT_EQ(StoreSheet(), visible);
  EXPECT_EQ(bitmap_->vector(), visible);
  EXPECT_TRUE(state_.oosg_modified_worlds.at(kSheet).contains(World::kDungeon));
  ASSERT_TRUE(ApplySheetPixelDiff(state_, diff, true).ok());
  EXPECT_EQ(data_->source_world_sheet_pixels[3][kSheet], after);
  EXPECT_EQ(StoreSheet(), visible);
}

TEST_F(SheetSyncTest, UndoKeepsOnlyChangedPixelsAndReplaysThroughTheStore) {
  auto edited = Pattern();
  edited[1] = 7;
  edited[4000] = 5;
  const auto diff = MakeSheetPixelDiff(kSheet, Pattern(), edited);
  ASSERT_EQ(diff.offsets, (std::vector<uint16_t>{1, 4000}));
  GraphicsPixelEditAction action(&state_, diff, "edit");
  EXPECT_LT(action.MemoryUsage(), 16u);

  ASSERT_TRUE(CommitSheetPixels(state_, kSheet, edited).ok());
  state_.ClearModifiedSheets();
  ASSERT_TRUE(action.Undo().ok());
  EXPECT_EQ(StoreSheet(), Pattern());
  EXPECT_EQ(bitmap_->vector(), Pattern());
  EXPECT_TRUE(state_.modified_sheets.contains(kSheet));

  state_.ClearModifiedSheets();
  ASSERT_TRUE(action.Redo().ok());
  EXPECT_EQ(StoreSheet(), edited);
  EXPECT_EQ(bitmap_->vector(), edited);
  EXPECT_TRUE(state_.modified_sheets.contains(kSheet));
}

TEST_F(SheetSyncTest, ImportedDonorRectanglePaintsTwoStampsInOneUndo) {
  UndoManager undo;
  PixelEditorPanel panel(&state_, nullptr, &undo);
  state_.current_sheet_id = kSheet;
  ImportedSheetImage donor;
  donor.width = 144;
  donor.height = 64;
  donor.max_index = 7;
  donor.indices.assign(donor.width * donor.height, 0);
  std::fill_n(donor.indices.begin() + 39 * donor.width + 127, 8, 7);
  panel.UseImportedDonor(donor);
  ASSERT_TRUE(DonorStampTestPeer::Capture(panel, 134, 46, 127, 39).ok());
  const auto before = StoreSheet();
  auto expected = before;
  for (int x : {0, 16})
    std::fill_n(expected.begin() + 8 * 128 + x, 8, 7);
  PixelEditorPanelTestPeer::BeginStroke(panel);
  DonorStampTestPeer::Paint(panel, 3, 12);
  DonorStampTestPeer::Paint(panel, 17, 13);
  EXPECT_EQ(bitmap_->vector(), expected);
  PixelEditorPanelTestPeer::EndStroke(panel);
  EXPECT_EQ(StoreSheet(), expected);
  ASSERT_EQ(undo.UndoStackSize(), 1u);
  ASSERT_TRUE(undo.Undo().ok());
  EXPECT_EQ(StoreSheet(), before);
  ASSERT_TRUE(undo.Redo().ok());
  EXPECT_EQ(StoreSheet(), expected);
}

TEST_F(SheetSyncTest, ConvertedDonorStampSavesAndReopensNativePlanarSources) {
  const auto dir =
      std::filesystem::temp_directory_path() /
      ("yaze-raw-donor-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(std::filesystem::create_directory(dir));
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  });
  util::PngImage source;
  source.width = 8;
  source.height = 48;
  source.rgba.resize(8 * 48 * 4, 0);
  source.rgba[4 * (8 * 48 - 1)] = 255;
  source.rgba[4 * (8 * 48 - 1) + 3] = 255;
  for (int bpp : {2, 3, 4}) {
    SCOPED_TRACE(bpp);
    auto image =
        PrepareImportedSheetImage(source, SheetImageColorMode::kAutomatic, bpp);
    ASSERT_TRUE(image.ok()) << image.status();
    const uint8_t ink = (1 << bpp) - 1;
    ASSERT_TRUE(RemapImportedSheetColor(*image, source, 7, 47, ink).ok());
    std::vector<uint8_t> expected(8 * bpp, 0);
    const auto file = (dir / ("asset." + std::to_string(bpp) + "bpp")).string();
    const auto library = (dir / "library.json").string();
    ASSERT_TRUE(util::WriteBinaryFile(file, expected).ok());

    UndoManager history;
    GraphicsScratchView view(&state_, &history, library);
    ASSERT_TRUE(view.OpenProjectSourcePage(file, bpp, 0).ok());
    state_.OpenScratchAssetInPixelEditor(view.selected_id());
    PixelEditorPanel panel(&state_, nullptr, &history);
    panel.SetScratchView(&view);
    panel.UseImportedDonor(*image);
    ASSERT_TRUE(DonorStampTestPeer::Capture(panel, 0, 40, 7, 47).ok());
    PixelEditorPanelTestPeer::BeginStroke(panel);
    DonorStampTestPeer::Paint(panel, 0, 0);
    PixelEditorPanelTestPeer::EndStroke(panel);
    ASSERT_TRUE(view.SaveProjectPages().ok());
    expected[14] = expected[15] = 1;
    if (bpp == 3)
      expected[23] = 1;
    if (bpp == 4)
      expected[30] = expected[31] = 1;
    auto bytes = util::ReadBinaryFile(file);
    ASSERT_TRUE(bytes.ok());
    EXPECT_EQ(*bytes, expected);
    GraphicsScratchView fresh(&state_, &history, library);
    ASSERT_TRUE(fresh.OpenProjectSourcePage(file, bpp, 0).ok());
    EXPECT_EQ(fresh.AssetById(fresh.selected_id())->pixels[7 * 128 + 7], ink);
  }
}

TEST_F(SheetSyncTest, StampPreflightsEveryIndexAndEveryCornerBeforePainting) {
  UndoManager undo;
  PixelEditorPanel panel(&state_, nullptr, &undo);
  state_.current_sheet_id = kSheet;
  ImportedSheetImage donor;
  donor.width = 16;
  donor.height = 8;
  donor.max_index = 15;
  donor.indices.assign(16 * 8, 6);
  donor.indices.back() = 15;
  panel.UseImportedDonor(donor);
  ASSERT_TRUE(DonorStampTestPeer::Capture(panel, 0, 0, 15, 7).ok());
  const auto before = StoreSheet();
  PixelEditorPanelTestPeer::BeginStroke(panel);
  DonorStampTestPeer::Paint(panel, 8, 8);
  DonorStampTestPeer::Paint(panel, 120, 16);
  PixelEditorPanelTestPeer::EndStroke(panel);
  EXPECT_EQ(before, StoreSheet());
  EXPECT_EQ(undo.UndoStackSize(), 0u);
  EXPECT_FALSE(DonorStampTestPeer::Capture(panel, 0, 0, 16, 7).ok());
  ASSERT_TRUE(DonorStampTestPeer::Capture(panel, 0, 0, 7, 7).ok());
  PixelEditorPanelTestPeer::BeginStroke(panel);
  DonorStampTestPeer::Paint(panel, 120, 24);
  PixelEditorPanelTestPeer::EndStroke(panel);
  EXPECT_EQ(StoreSheet().back(), 6);
}

// A repeated bridge pattern on a synthetic map. The sheet is already dirty
// when the editor opens. No save, panel toggle or selection change is needed.
TEST_F(SheetSyncTest, FocusedStrokeRefreshesFourFlippedCellsAndMapBeforeSave) {
  Rom rom;
  std::vector<uint8_t> bytes(0x200000, 0);
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  zelda3::OverworldMap map(0x61, &rom, data_.get());
  map.LoadAreaGraphics();
  map.SetParent(0x58);
  for (int i = 0; i < 8; ++i)
    *map.mutable_static_graphics(i) = i == 2 ? kSheet : 0x10 + i;
  *map.mutable_current_palette() =
      gfx::SnesPalette(std::vector<gfx::SnesColor>(256));
  const gfx::TileInfo top(0x87, 5, false, true, false);
  const gfx::TileInfo bottom(0x87, 5, true, true, false);
  std::vector<gfx::Tile16> tiles(0x698);
  tiles.back() = gfx::Tile16(top, top, bottom, bottom);
  zelda3::OverworldBlockset world(256, std::vector<uint16_t>(256));
  for (int x = 5; x <= 10; ++x)
    world[32 + x][129] = 0x697;
  for (int x = 0; x < 10; ++x)
    world[32 + x][140] = 0x697;
  auto context = MakeOverworldGraphicsEditContext(map, tiles.back(), 0x697, 0,
                                                  data_.get());
  ASSERT_TRUE(context.ok()) << context.status();
  ASSERT_EQ(context->pattern_cells.size(), 4u);
  context->render_preview =
      [&]() -> absl::StatusOr<usage_preview::PreviewImage> {
    map.SetGraphicsSheetOverrides(
        usage_preview::SnapshotSessionSheets({kSheet}, data_.get()));
    RETURN_IF_ERROR(map.BuildTileset());
    RETURN_IF_ERROR(map.BuildTiles16Gfx(tiles, tiles.size()));
    RETURN_IF_ERROR(map.BuildBitmap(world));
    usage_preview::PreviewImage image;
    image.width = image.height = 512;
    image.pixels = map.bitmap_data();
    return image;
  };
  state_.source_context = std::move(*context);
  state_.current_sheet_id = kSheet;
  state_.current_color_index = 0;
  state_.modified_sheets.insert(kSheet);
  UndoManager history;
  PixelEditorPanel panel(&state_, nullptr, &history);
  panel.EnterFocusedTileEdit();
  ASSERT_TRUE(panel.FocusedTileEditActive());
  EXPECT_NE(state_.current_color_index, 0);
  auto render = [&] {
    return state_.source_context->render_preview();
  };
  auto before = render();
  ASSERT_TRUE(before.ok()) << before.status();
  auto expected = before->pixels;
  // Raw index 3 in Pattern() at x=57. Change it to 6 in row 5.
  state_.current_color_index = 6;
  for (int y : {1, 12}) {
    for (int x = y == 1 ? 5 : 0; x <= (y == 1 ? 10 : 9); ++x) {
      for (int dy : {2, 13}) {
        for (int dx : {6, 14}) {
          auto& pixel = expected[(16 * y + dy) * 512 + x * 16 + dx];
          ASSERT_EQ(pixel, 0x53);
          pixel = 0x56;
        }
      }
    }
  }
  const auto revision = data_->sheet_store.Revision(kSheet);
  EXPECT_FALSE(panel.FocusedPaintLocalPixel(8, 2));
  ASSERT_TRUE(panel.FocusedPaintLocalPixel(1, 2));
  EXPECT_NE(data_->sheet_store.Revision(kSheet), revision);
  const auto check = [&](const auto& pixels) {
    auto frame = render();
    ASSERT_TRUE(frame.ok()) << frame.status();
    EXPECT_EQ(frame->pixels, pixels);
  };
  check(expected);
  panel.FinishGesture();
  ASSERT_EQ(history.UndoStackSize(), 1u);
  ASSERT_TRUE(history.Undo().ok());
  check(before->pixels);
  EXPECT_TRUE(state_.modified_sheets.contains(kSheet));
  ASSERT_TRUE(history.Redo().ok());
  check(expected);
  panel.RequestFullSheet();
  EXPECT_FALSE(panel.FocusedTileEditActive());
  EXPECT_EQ(history.UndoStackSize(), 1u);
}

TEST_F(SheetSyncTest, PencilStrokeIsOneRevisionAndOneUndoStep) {
  UndoManager undo;
  PixelEditorPanel panel(&state_, nullptr, &undo);
  state_.current_sheet_id = kSheet;
  state_.current_color_index = 7;
  const uint64_t start = data_->sheet_store.Revision(kSheet);

  PixelEditorPanelTestPeer::BeginStroke(panel);
  PixelEditorPanelTestPeer::Pencil(panel, 1, 1);
  PixelEditorPanelTestPeer::Pencil(panel, 2, 1);
  PixelEditorPanelTestPeer::Pencil(panel, 3, 1);
  // Visible while drawing; one revision only when the stroke ends.
  EXPECT_EQ(bitmap_->vector()[128 + 2], 7);
  EXPECT_EQ(data_->sheet_store.Revision(kSheet), start);
  PixelEditorPanelTestPeer::EndStroke(panel);

  EXPECT_NE(data_->sheet_store.Revision(kSheet), start);
  ASSERT_EQ(undo.UndoStackSize(), 1u);
  EXPECT_TRUE(state_.modified_sheets.contains(kSheet));
  ASSERT_TRUE(undo.Undo().ok());
  EXPECT_EQ(StoreSheet(), Pattern());
  EXPECT_EQ(bitmap_->vector(), Pattern());
}

TEST_F(SheetSyncTest, FillReadsAndWritesTheStore) {
  UndoManager undo;
  PixelEditorPanel panel(&state_, nullptr, &undo);
  state_.current_sheet_id = kSheet;
  state_.current_color_index = 6;
  // Row 0 runs of 8: pixels 0-7 are color 0, 8-15 color 1, ...
  PixelEditorPanelTestPeer::BeginStroke(panel);
  PixelEditorPanelTestPeer::Fill(panel, 9, 0);
  PixelEditorPanelTestPeer::EndStroke(panel);

  const auto sheet = StoreSheet();
  auto expected = Pattern();
  for (size_t i = 0; i < expected.size(); ++i) {
    if (expected[i] == 1 && (i % 128) < 16 && (i % 128) >= 8) {
      expected[i] = 6;
    }
  }
  // Color 1 at x 8-15 connects down every row (the pattern repeats per row).
  EXPECT_EQ(sheet, expected);
  EXPECT_EQ(bitmap_->vector(), expected);
  EXPECT_EQ(undo.UndoStackSize(), 1u);
}

TEST_F(SheetSyncTest, StrokesAreRefusedWhileTheArenaShowsAnotherRom) {
  int other = 0;
  gfx::Arena::Get().set_gfx_sheets_owner(&other);
  UndoManager undo;
  PixelEditorPanel panel(&state_, nullptr, &undo);
  state_.current_sheet_id = kSheet;
  state_.current_color_index = 7;
  PixelEditorPanelTestPeer::BeginStroke(panel);
  PixelEditorPanelTestPeer::Pencil(panel, 1, 1);
  PixelEditorPanelTestPeer::EndStroke(panel);
  EXPECT_EQ(StoreSheet(), Pattern());
  EXPECT_EQ(bitmap_->vector(), Pattern());
  EXPECT_EQ(undo.UndoStackSize(), 0u);
}

class PalettePixelCommandTest : public SheetSyncTest {
 protected:
  void SetUp() override {
    SheetSyncTest::SetUp();
    auto pixels = StoreSheet();
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x)
        pixels[y * 128 + x] = (x + y) % 8;
    ASSERT_TRUE(CommitSheetPixels(state_, kSheet, pixels).ok());
    state_.modified_sheets.clear();
    data_->palette_groups.dungeon_main.AddPalette(gfx::SnesPalette(
        std::vector<uint16_t>{31, 992, 31744, 1023, 31775, 32736, 32767}));
    gfx::PaletteManager::Get().Initialize(data_.get());
    GraphicsEditTarget target;
    target.sheet_id = kSheet;
    GraphicsPaletteAddressing binding;
    binding.owner = data_.get();
    binding.row = 2;
    std::vector<gfx::SnesColor> colors{gfx::SnesColor(uint16_t{0})};
    for (int raw = 1; raw < 8; ++raw) {
      binding.colors[raw] = zelda3::PaletteColorAddress{
          zelda3::PaletteAddressGroup::kDungeonMain, 0, raw - 1};
      colors.push_back(
          data_->palette_groups.dungeon_main.palette_ref(0)[raw - 1]);
    }
    target.palette = gfx::SnesPalette(colors);
    target.writable_palette = binding;
    context_.owner = data_.get();
    context_.targets = {target, target};
    context_.resolve_live_source = [this](GraphicsEditContext& fresh) {
      fresh = context_;
      for (auto& t : fresh.targets)
        for (int raw = 1; raw < 8; ++raw) {
          auto color = zelda3::ReadPaletteColor(
              *data_, *t.writable_palette->colors[raw]);
          if (!color.ok())
            return color.status();
          t.palette[raw] = *color;
        }
      return absl::OkStatus();
    };
    state_.source_context = context_;
  }
  void TearDown() override {
    gfx::PaletteManager::Get().ReleaseSession(data_.get());
    SheetSyncTest::TearDown();
  }
  GraphicsEditContext context_;
  PalettePermutation swap_{0, 2, 1, 3, 4, 5, 6, 7};
};

TEST_F(PalettePixelCommandTest,
       PurePlanDeduplicatesAndPreservesAppearanceWithOneHistoryAction) {
  auto& palettes = gfx::PaletteManager::Get();
  const auto before = StoreSheet();
  const auto old_palette = context_.targets[0].palette;
  auto plan = PlanPalettePixelPermutation(context_, {0, 0, 1}, swap_);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->physical_tiles, 1u);
  EXPECT_EQ(plan->colors.size(), 2u);
  ASSERT_EQ(plan->sheets.size(), 1u);
  EXPECT_EQ(StoreSheet(), before);  // Planning is pure.
  EXPECT_FALSE(palettes.HasUnsavedChanges());
  UndoManager history;
  int observations = 0;
  const int listener = palettes.RegisterChangeListener([&](const auto&) {
    GraphicsEditContext visible;
    EXPECT_TRUE(context_.resolve_live_source(visible).ok());
    const auto pixels = StoreSheet();
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x) {
        const int at = y * 128 + x;
        EXPECT_EQ(old_palette[before[at]].snes(),
                  visible.targets[0].palette[pixels[at]].snes());
      }
    ++observations;
  });
  const absl::Cleanup remove_listener = [&] {
    palettes.UnregisterChangeListener(listener);
  };
  ASSERT_TRUE(
      ApplyPalettePixelPermutation(state_, history, {0, 0, 1}, swap_).ok());
  EXPECT_EQ(history.UndoStackSize(), 1u);
  EXPECT_EQ(palettes.GetUndoStackSize(), 0u);
  EXPECT_TRUE(palettes.HasUnsavedChanges());
  const auto after = StoreSheet();
  EXPECT_NE(before, after);
  GraphicsEditContext fresh;
  ASSERT_TRUE(context_.resolve_live_source(fresh).ok());
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) {
      const int at = y * 128 + x;
      EXPECT_EQ(old_palette[before[at]].snes(),
                fresh.targets[0].palette[after[at]].snes());
      if (before[at] == 0)
        EXPECT_EQ(after[at], 0);
    }
  // Another physical tile is outside the explicit remap selection.
  EXPECT_TRUE(
      std::equal(before.begin() + 8, before.begin() + 128, after.begin() + 8));
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_EQ(StoreSheet(), before);
  EXPECT_FALSE(palettes.HasUnsavedChanges());
  EXPECT_EQ(history.RedoStackSize(), 1u);
  ASSERT_TRUE(history.Redo().ok());
  EXPECT_EQ(StoreSheet(), after);
  EXPECT_EQ(history.UndoStackSize(), 1u);
  EXPECT_EQ(palettes.GetUndoStackSize(), 0u);
  EXPECT_GT(observations, 0);
}

TEST_F(PalettePixelCommandTest,
       RejectsInvalidPermutationsBindingsAndUnsupportedSource) {
  auto invalid = swap_;
  invalid[0] = 1;
  EXPECT_FALSE(PlanPalettePixelPermutation(context_, {0}, invalid).ok());
  invalid = swap_;
  invalid[3] = 2;
  EXPECT_FALSE(PlanPalettePixelPermutation(context_, {0}, invalid).ok());
  EXPECT_FALSE(PlanPalettePixelPermutation(context_, {}, swap_).ok());
  EXPECT_FALSE(PlanPalettePixelPermutation(context_, {99}, swap_).ok());
  auto conflict = context_;
  std::swap(conflict.targets[1].writable_palette->colors[2],
            conflict.targets[1].writable_palette->colors[3]);
  std::swap(conflict.targets[1].palette[2], conflict.targets[1].palette[3]);
  const auto refused = PlanPalettePixelPermutation(conflict, {0, 1}, swap_);
  EXPECT_FALSE(refused.ok());
  EXPECT_NE(refused.status().message().find("conflicting"),
            absl::string_view::npos);
  state_.source_context->resolve_live_source = {};
  UndoManager history;
  EXPECT_EQ(ApplyPalettePixelPermutation(state_, history, {0}, swap_).code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_FALSE(history.CanUndo());
}

TEST_F(PalettePixelCommandTest,
       StaleLiveAssignmentsForeignSessionAndPixelsRefuseWithoutChanges) {
  auto plan = PlanPalettePixelPermutation(context_, {0}, swap_);
  ASSERT_TRUE(plan.ok());
  const auto before = StoreSheet();
  context_.targets[0].tile_index = 1;
  EXPECT_FALSE(ExecutePalettePixelPlan(state_, *plan, true).ok());
  EXPECT_EQ(StoreSheet(), before);
  context_.targets[0].tile_index = 0;
  zelda3::GameData foreign;
  gfx::Arena::Get().set_gfx_sheets_owner(&foreign);
  EXPECT_FALSE(ExecutePalettePixelPlan(state_, *plan, true).ok());
  gfx::Arena::Get().set_gfx_sheets_owner(data_.get());
  gfx::PaletteManager::Get().Initialize(&foreign);
  EXPECT_FALSE(ExecutePalettePixelPlan(state_, *plan, true).ok());
  gfx::PaletteManager::Get().ReleaseSession(&foreign);
  gfx::PaletteManager::Get().ActivateSession(data_.get());
  auto pixels = before;
  pixels[1] = 6;
  ASSERT_TRUE(CommitSheetPixels(state_, kSheet, pixels).ok());
  EXPECT_FALSE(ExecutePalettePixelPlan(state_, *plan, true).ok());
  EXPECT_EQ(StoreSheet(), pixels);
  EXPECT_FALSE(gfx::PaletteManager::Get().HasUnsavedChanges());
}

TEST_F(PalettePixelCommandTest,
       MidCommitFailureRestoresModelsRevisionsDirtyStateAndHistory) {
  auto& palettes = gfx::PaletteManager::Get();
  auto plan = PlanPalettePixelPermutation(context_, {0}, swap_);
  ASSERT_TRUE(plan.ok());
  const auto before = StoreSheet();
  const auto pixels_revision = data_->sheet_store.Revision(kSheet);
  const auto color_revision = palettes.ColorRevision(data_.get());
  state_.modified_sheets.insert(1);
  int notifications = 0;
  const int listener =
      palettes.RegisterChangeListener([&](const auto&) { ++notifications; });
  const auto failure =
      ExecutePalettePixelPlan(state_, *plan, true, [](size_t written) {
        EXPECT_EQ(written, 1u);
        return absl::InternalError("injected after first sheet write");
      });
  palettes.UnregisterChangeListener(listener);
  EXPECT_FALSE(failure.ok());
  EXPECT_EQ(StoreSheet(), before);
  EXPECT_EQ(bitmap_->vector(), before);
  EXPECT_EQ(data_->sheet_store.Revision(kSheet), pixels_revision);
  EXPECT_EQ(palettes.ColorRevision(data_.get()), color_revision);
  EXPECT_EQ(state_.modified_sheets, std::set<uint16_t>{1});
  EXPECT_FALSE(palettes.HasUnsavedChanges());
  EXPECT_EQ(palettes.GetUndoStackSize(), 0u);
  EXPECT_EQ(notifications, 0);
  EXPECT_TRUE(
      ValidateGraphicsPaletteAddressing(context_.targets[0], data_.get()).ok());
}

TEST_F(PalettePixelCommandTest,
       OverlappingPaletteRedoCannotSplitPairedCommand) {
  auto& palettes = gfx::PaletteManager::Get();
  const auto original = palettes.GetColor("dungeon_main", 0, 0);
  ASSERT_TRUE(
      palettes.SetColor("dungeon_main", 0, 0, gfx::SnesColor(uint16_t{12}))
          .ok());
  palettes.Undo();
  ASSERT_TRUE(palettes.CanRedo());
  UndoManager history;
  ASSERT_TRUE(ApplyPalettePixelPermutation(state_, history, {0}, swap_).ok());
  const auto pixels = StoreSheet();
  const auto colors = data_->palette_groups.dungeon_main.palette_ref(0);
  const auto revision = palettes.ColorRevision(data_.get());
  const auto dirty_count = palettes.GetModifiedColorCount();
  EXPECT_FALSE(palettes.CanRedo());
  EXPECT_EQ(palettes.GetRedoStackSize(), 1u);
  palettes.Redo();
  EXPECT_EQ(palettes.ColorRevision(data_.get()), revision);
  EXPECT_EQ(palettes.GetModifiedColorCount(), dirty_count);
  EXPECT_EQ(palettes.GetRedoStackSize(), 1u);
  EXPECT_EQ(palettes.GetUndoStackSize(), 0u);
  EXPECT_EQ(StoreSheet(), pixels);
  for (int i = 0; i < 7; ++i)
    EXPECT_EQ(palettes.GetColor("dungeon_main", 0, i).snes(), colors[i].snes());
  // Regression: blind palette replay would make this Graphics Undo refuse.
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_EQ(palettes.GetColor("dungeon_main", 0, 0).snes(), original.snes());
  ASSERT_TRUE(palettes.CanRedo());
  palettes.Redo();
  EXPECT_EQ(palettes.GetColor("dungeon_main", 0, 0).snes(), 12);
}

TEST_F(PalettePixelCommandTest,
       OverlappingPaletteUndoCannotSplitPairedCommand) {
  auto& palettes = gfx::PaletteManager::Get();
  const auto original = palettes.GetColor("dungeon_main", 0, 0);
  ASSERT_TRUE(
      palettes.SetColor("dungeon_main", 0, 0, gfx::SnesColor(uint16_t{12}))
          .ok());
  ASSERT_TRUE(palettes.CanUndo());
  GraphicsEditContext refreshed;
  ASSERT_TRUE(context_.resolve_live_source(refreshed).ok());
  state_.source_context = std::move(refreshed);
  UndoManager history;
  ASSERT_TRUE(ApplyPalettePixelPermutation(state_, history, {0}, swap_).ok());
  const auto pixels = StoreSheet();
  const auto colors = data_->palette_groups.dungeon_main.palette_ref(0);
  const auto revision = palettes.ColorRevision(data_.get());
  const auto dirty_count = palettes.GetModifiedColorCount();
  EXPECT_FALSE(palettes.CanUndo());
  EXPECT_EQ(palettes.GetUndoStackSize(), 1u);
  palettes.Undo();
  EXPECT_EQ(palettes.ColorRevision(data_.get()), revision);
  EXPECT_EQ(palettes.GetModifiedColorCount(), dirty_count);
  EXPECT_EQ(palettes.GetUndoStackSize(), 1u);
  EXPECT_EQ(palettes.GetRedoStackSize(), 0u);
  EXPECT_EQ(StoreSheet(), pixels);
  for (int i = 0; i < 7; ++i)
    EXPECT_EQ(palettes.GetColor("dungeon_main", 0, i).snes(), colors[i].snes());
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_EQ(palettes.GetColor("dungeon_main", 0, 0).snes(), 12);
  ASSERT_TRUE(palettes.CanUndo());
  palettes.Undo();
  EXPECT_EQ(palettes.GetColor("dungeon_main", 0, 0).snes(), original.snes());
}

TEST_F(PalettePixelCommandTest,
       FailedUndoRetainsSingleActionAndOtherPaletteHistory) {
  auto& palettes = gfx::PaletteManager::Get();
  ASSERT_TRUE(
      palettes.SetColor("dungeon_main", 0, 6, gfx::SnesColor(uint16_t{12}))
          .ok());
  palettes.Undo();  // A separate palette redo entry must survive the command.
  UndoManager history;
  ASSERT_TRUE(ApplyPalettePixelPermutation(state_, history, {0}, swap_).ok());
  EXPECT_EQ(palettes.GetRedoStackSize(), 1u);
  const auto after = StoreSheet();
  context_.targets[0].tile_index = 1;
  EXPECT_FALSE(history.Undo().ok());
  EXPECT_EQ(history.UndoStackSize(), 1u);
  EXPECT_EQ(history.RedoStackSize(), 0u);
  EXPECT_EQ(StoreSheet(), after);
  context_.targets[0].tile_index = 0;
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_EQ(palettes.GetRedoStackSize(), 1u);
}

TEST_F(SheetSyncTest, FocusedNavigationKeepsBrushEditsHistoryAndStrokes) {
  Rom rom;
  std::vector<uint8_t> bytes(0x200000, 0);
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  zelda3::OverworldMap map(0x61, &rom, data_.get());
  map.LoadAreaGraphics();
  map.SetParent(0x58);
  for (int i = 0; i < 8; ++i)
    *map.mutable_static_graphics(i) = i == 2 ? kSheet : 0x10 + i;
  *map.mutable_current_palette() =
      gfx::SnesPalette(std::vector<gfx::SnesColor>(256));
  const gfx::TileInfo top(0x87, 5, false, true, false);
  const gfx::TileInfo bottom(0x87, 5, true, true, false);
  std::vector<gfx::Tile16> tiles(0x698);
  tiles.back() = gfx::Tile16(top, top, bottom, bottom);
  // The source tile is the same for every navigated context; only the label
  // differs, so the sheet bytes must be identical before and after a step.
  const auto make_context = [&](uint16_t /*tile_index*/,
                                const std::string& summary) {
    auto built = MakeOverworldGraphicsEditContext(map, tiles.back(), 0x697, 0,
                                                  data_.get());
    EXPECT_TRUE(built.ok()) << built.status();
    GraphicsEditContext context = std::move(*built);
    context.render_preview =
        []() -> absl::StatusOr<usage_preview::PreviewImage> {
      return usage_preview::PreviewImage{};
    };
    context.nav_summary = summary;
    return context;
  };
  UndoManager history;
  PixelEditorPanel panel(&state_, nullptr, &history);
  std::vector<GraphicsNavRequest> seen;
  bool fail = false;
  uint16_t next_tile = 1;
  // Like the real source, every re-opened context carries the history hooks
  // again; a fresh context that lost them would never hand out a marker.
  std::function<std::unique_ptr<UndoAction>()> take_hook;
  std::function<uint64_t()> epoch_hook;
  std::function<void(GraphicsEditContext&)> attach;
  attach = [&](GraphicsEditContext& context) {
    context.navigate = [&](const GraphicsNavRequest& request) -> absl::Status {
      seen.push_back(request);
      if (fail) {
        return absl::NotFoundError("No Tile16s are used on this map");
      }
      // Like OpenInContext: the running callback is destroyed with the old
      // context, the color is zeroed and the tool is reset to pencil.
      auto next = make_context(next_tile, "next");
      attach(next);
      next.take_applied_history_step = take_hook;
      next.history_epoch = epoch_hook;
      next.history_epoch_at_open = epoch_hook ? epoch_hook() : 0;
      state_.source_context = std::move(next);
      ++state_.source_context_revision;
      state_.current_color_index = 0;
      state_.current_tool = PixelTool::kPencil;
      panel.EnterFocusedTileEdit();
      return absl::OkStatus();
    };
  };
  auto first = make_context(0, "first");
  attach(first);
  state_.source_context = std::move(first);
  state_.current_sheet_id = kSheet;
  panel.EnterFocusedTileEdit();
  ASSERT_TRUE(panel.FocusedTileEditActive());

  GraphicsNavRequest forward;
  forward.kind = GraphicsNavRequest::Kind::kStepMap;
  forward.delta = +1;
  GraphicsNavRequest backward = forward;
  backward.delta = -1;

  // An open stroke owns the current target: no request is accepted.
  state_.current_color_index = 5;
  ASSERT_TRUE(panel.FocusedPaintLocalPixel(1, 2));
  EXPECT_FALSE(panel.QueueFocusedNavigation(forward));
  panel.FinishGesture();
  ASSERT_EQ(history.UndoStackSize(), 1u);
  const auto edited_sheet = StoreSheet();

  // Opposite steps in one frame cancel; nothing reaches the source.
  ASSERT_TRUE(panel.QueueFocusedNavigation(forward));
  ASSERT_TRUE(panel.QueueFocusedNavigation(backward));
  PixelEditorPanelTestPeer::ApplyNavigation(panel);
  EXPECT_TRUE(seen.empty());
  EXPECT_FALSE(panel.QueueFocusedNavigation(
      GraphicsNavRequest{GraphicsNavRequest::Kind::kStepMap, 0, 0, 0}));

  // A queued request is dropped when a stroke begins before it is applied.
  ASSERT_TRUE(panel.QueueFocusedNavigation(forward));
  ASSERT_TRUE(panel.FocusedPaintLocalPixel(2, 2));
  PixelEditorPanelTestPeer::ApplyNavigation(panel);
  EXPECT_TRUE(seen.empty());
  panel.FinishGesture();
  ASSERT_EQ(history.UndoStackSize(), 2u);
  const auto both_edits = StoreSheet();
  EXPECT_NE(both_edits, edited_sheet);

  // A real step keeps the brush, the unsaved pixels and the undo stack.
  state_.current_tool = PixelTool::kEraser;
  state_.current_color_index = 5;
  state_.secondary_color_index = 3;
  ASSERT_TRUE(panel.QueueFocusedNavigation(forward));
  PixelEditorPanelTestPeer::ApplyNavigation(panel);
  ASSERT_EQ(seen.size(), 1u);
  EXPECT_EQ(seen[0].kind, GraphicsNavRequest::Kind::kStepMap);
  EXPECT_EQ(seen[0].delta, +1);
  EXPECT_EQ(state_.source_context->nav_summary, "next");
  EXPECT_TRUE(panel.FocusedTileEditActive());
  EXPECT_EQ(state_.current_tool, PixelTool::kEraser);
  EXPECT_EQ(state_.current_color_index, 5);
  EXPECT_EQ(state_.secondary_color_index, 3);
  EXPECT_EQ(StoreSheet(), both_edits);
  EXPECT_EQ(history.UndoStackSize(), 2u);
  EXPECT_TRUE(panel.focused_navigation_status().empty());

  // A pick is never coalesced; the latest click wins and carries its pixel.
  GraphicsNavRequest pick;
  pick.kind = GraphicsNavRequest::Kind::kPickPreviewPixel;
  pick.x = 10;
  pick.y = 20;
  ASSERT_TRUE(panel.QueueFocusedNavigation(pick));
  pick.x = 300;
  pick.y = 400;
  ASSERT_TRUE(panel.QueueFocusedNavigation(pick));
  PixelEditorPanelTestPeer::ApplyNavigation(panel);
  ASSERT_EQ(seen.size(), 2u);
  EXPECT_EQ(seen[1].kind, GraphicsNavRequest::Kind::kPickPreviewPixel);
  EXPECT_EQ(seen[1].x, 300);
  EXPECT_EQ(seen[1].y, 400);

  // A refused step leaves the target, brush and edits alone and says why.
  fail = true;
  state_.current_color_index = 4;
  GraphicsNavRequest tile;
  tile.kind = GraphicsNavRequest::Kind::kStepTile16;
  tile.delta = +1;
  ASSERT_TRUE(panel.QueueFocusedNavigation(tile));
  PixelEditorPanelTestPeer::ApplyNavigation(panel);
  EXPECT_EQ(seen.size(), 3u);
  EXPECT_EQ(panel.focused_navigation_status(),
            "No Tile16s are used on this map");
  EXPECT_EQ(state_.source_context->nav_summary, "next");
  EXPECT_EQ(state_.current_tool, PixelTool::kEraser);
  EXPECT_EQ(state_.current_color_index, 4);
  EXPECT_EQ(StoreSheet(), both_edits);

  // Palette-row requests: steps coalesce and cancel, a swatch click is never
  // merged (the latest wins), and Apply is never swallowed by a pending step.
  fail = false;
  GraphicsNavRequest palette_step;
  palette_step.kind = GraphicsNavRequest::Kind::kStepPalette;
  palette_step.delta = +1;
  GraphicsNavRequest palette_back = palette_step;
  palette_back.delta = -1;
  ASSERT_TRUE(panel.QueueFocusedNavigation(palette_step));
  ASSERT_TRUE(panel.QueueFocusedNavigation(palette_back));
  PixelEditorPanelTestPeer::ApplyNavigation(panel);
  EXPECT_EQ(seen.size(), 3u);
  GraphicsNavRequest swatch;
  swatch.kind = GraphicsNavRequest::Kind::kSetPalette;
  swatch.x = 2;
  ASSERT_TRUE(panel.QueueFocusedNavigation(swatch));
  swatch.x = 6;
  ASSERT_TRUE(panel.QueueFocusedNavigation(swatch));
  PixelEditorPanelTestPeer::ApplyNavigation(panel);
  ASSERT_EQ(seen.size(), 4u);
  EXPECT_EQ(seen[3].kind, GraphicsNavRequest::Kind::kSetPalette);
  EXPECT_EQ(seen[3].x, 6);
  state_.source_context->palette_nav.available = true;
  state_.source_context->palette_nav.dirty = true;
  ASSERT_TRUE(panel.QueueFocusedNavigation(palette_step));
  GraphicsNavRequest apply;
  apply.kind = GraphicsNavRequest::Kind::kApplyPalette;
  ASSERT_TRUE(panel.QueueFocusedNavigation(apply));
  PixelEditorPanelTestPeer::ApplyNavigation(panel);
  ASSERT_EQ(seen.size(), 5u);
  EXPECT_EQ(seen[4].kind, GraphicsNavRequest::Kind::kApplyPalette);
  // Apply says where its undo step lives; pixel history is untouched.
  EXPECT_NE(panel.focused_navigation_status().find("Overworld history"),
            std::string::npos);
  EXPECT_EQ(history.UndoStackSize(), 2u);
  EXPECT_EQ(StoreSheet(), both_edits);
  // An Apply with no preview shows no "Applied" notice.
  ASSERT_TRUE(panel.QueueFocusedNavigation(apply));
  PixelEditorPanelTestPeer::ApplyNavigation(panel);
  ASSERT_EQ(seen.size(), 6u);
  EXPECT_TRUE(panel.focused_navigation_status().empty());

  // Apply while focused: one source step plus one chronological marker.
  {
    struct FakeTile16Step final : UndoAction {
      explicit FakeTile16Step(int* applied) : applied_(applied) {}
      absl::Status Undo() override {
        --*applied_;
        return absl::OkStatus();
      }
      absl::Status Redo() override {
        ++*applied_;
        return absl::OkStatus();
      }
      std::string Description() const override { return "Tile16 palette"; }
      int* applied_;
    };
    UndoManager source;  // stands in for the Overworld history
    int applied = 0;
    source.Push(std::make_unique<FakeTile16Step>(&applied));
    applied = 1;
    auto link = std::make_shared<PaletteHistoryLink>();
    link->history = &source;
    link->pending = link->RecordApply(1, "Tile16 palette");
    const std::weak_ptr<PaletteHistoryLink> weak = link;
    epoch_hook = [weak]() -> uint64_t {
      const auto locked = weak.lock();
      return locked ? locked->epoch : 0;
    };
    take_hook = [weak]() -> std::unique_ptr<UndoAction> {
      const auto locked = weak.lock();
      if (!locked || !locked->pending)
        return nullptr;
      auto record = *locked->pending;
      locked->pending.reset();
      return MakeAppliedPaletteStep(weak, record, "Tile16 palette");
    };
    state_.source_context->palette_nav.available = true;
    state_.source_context->palette_nav.dirty = true;
    ASSERT_TRUE(panel.QueueFocusedNavigation(apply));
    PixelEditorPanelTestPeer::ApplyNavigation(panel);
    ASSERT_EQ(seen.size(), 7u);
    EXPECT_EQ(seen[6].kind, GraphicsNavRequest::Kind::kApplyPalette);
    EXPECT_EQ(history.UndoStackSize(), 3u);  // 2 pixel strokes + the marker
    EXPECT_NE(panel.focused_navigation_status().find("in order"),
              std::string::npos);
    // The marker sits above the old strokes: a newer stroke goes on top.
    ASSERT_TRUE(panel.FocusedPaintLocalPixel(3, 3));
    panel.FinishGesture();
    ASSERT_EQ(history.UndoStackSize(), 4u);
    ASSERT_TRUE(history.Undo().ok());  // the newer stroke, not the palette
    EXPECT_EQ(applied, 1);
    EXPECT_EQ(source.UndoStackSize(), 1u);
    ASSERT_TRUE(history.Undo().ok());  // the palette step, via the source
    EXPECT_EQ(applied, 0);
    EXPECT_EQ(source.UndoStackSize(), 0u);
    EXPECT_EQ(source.RedoStackSize(), 1u);
    EXPECT_EQ(history.UndoStackSize(), 2u);  // older strokes untouched
    // The panel notices the source moved and asks for a same-target refresh.
    PixelEditorPanelTestPeer::ApplyNavigation(panel);
    ASSERT_EQ(seen.size(), 8u);
    EXPECT_EQ(seen[7].kind, GraphicsNavRequest::Kind::kRefresh);
    ASSERT_TRUE(history.Redo().ok());  // palette first, then the stroke
    EXPECT_EQ(applied, 1);
    ASSERT_TRUE(history.Redo().ok());
    EXPECT_EQ(history.UndoStackSize(), 4u);
    // Newer source edits above the step block it without popping anything.
    ASSERT_TRUE(history.Undo().ok());
    source.Push(std::make_unique<FakeTile16Step>(&applied));
    const size_t graphics_depth = history.UndoStackSize();
    EXPECT_FALSE(history.Undo().ok());
    EXPECT_EQ(history.UndoStackSize(), graphics_depth);
    EXPECT_EQ(source.UndoStackSize(), 2u);
    // A cleared source can never match: the marker passes without popping.
    source.Clear();
    EXPECT_TRUE(history.Undo().ok());
    EXPECT_EQ(source.UndoStackSize(), 0u);
    EXPECT_EQ(source.RedoStackSize(), 0u);
    // A destroyed source session is inert too.
    link.reset();
    ASSERT_TRUE(history.Redo().ok());
  }
  // A stroke blocks palette requests exactly like map navigation.
  ASSERT_TRUE(panel.FocusedPaintLocalPixel(3, 3));
  EXPECT_FALSE(panel.QueueFocusedNavigation(swatch));
  EXPECT_FALSE(panel.QueueFocusedNavigation(apply));
  panel.FinishGesture();

  // Without a source navigator the panel offers nothing to queue.
  state_.source_context->navigate = nullptr;
  EXPECT_FALSE(panel.QueueFocusedNavigation(forward));
}

}  // namespace
}  // namespace yaze::editor
