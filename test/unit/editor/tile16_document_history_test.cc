#include "app/editor/overworld/tile16/tile16_edit_session.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/graphics/usage_preview.h"
#include "app/editor/overworld/canvas/overworld_canvas_renderer.h"
#include "app/editor/overworld/focused_palette_target.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/gfx/resource/arena.h"
#include "core/features.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "gtest/gtest.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "test_utils/overworld_model_test_peer.h"
#include "unique_temp_path.h"
#include "zelda3/common.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {
namespace {
void ExpectDefinition(const gfx::Tile16& actual, const gfx::Tile16& expected) {
  for (int q = 0; q < 4; ++q) {
    EXPECT_EQ(gfx::TileInfoToShort(zelda3::Tile16QuadrantInfo(actual, q)),
              gfx::TileInfoToShort(zelda3::Tile16QuadrantInfo(expected, q)));
  }
}

gfx::Tile16 ReopenTile16(const std::filesystem::path& path, int id) {
  Rom reopened;
  Rom::LoadOptions options;
  options.load_resource_labels = false;
  EXPECT_TRUE(reopened.LoadFromFile(path.string(), options).ok());
  auto tile = reopened.ReadTile16(id, zelda3::kTile16Ptr);
  EXPECT_TRUE(tile.ok());
  return tile.ok() ? *tile : gfx::Tile16{};
}

class Tile16DocumentHistoryTest : public testing::Test {
 protected:
  void SetUp() override {
    rom_.Expand(0x300000);
    overworld_.GetMapTiles(0).assign(256, std::vector<uint16_t>(256, 0));
    auto* definitions = overworld_.mutable_tiles16();
    definitions->assign(zelda3::kNumTile16Individual, gfx::Tile16{});
    (*definitions)[0] = gfx::Tile16(gfx::TileInfo(1, 1, false, false, false),
                                    gfx::TileInfo(2, 1, false, false, false),
                                    gfx::TileInfo(3, 1, false, false, false),
                                    gfx::TileInfo(4, 1, false, false, false));
    initial_ = (*definitions)[0];
    ASSERT_TRUE(rom_.WriteTile16(0, zelda3::kTile16Ptr, initial_).ok());
    std::vector<gfx::SnesColor> colors(256);
    gfx::SnesPalette palette(colors);
    atlas_.Create(128, 8192, 8, std::vector<uint8_t>(128 * 8192, 0));
    atlas_.SetPalette(palette);
    tilemap_.atlas.Create(128, 8192, 8, atlas_.vector());
    tilemap_.atlas.SetPalette(palette);
    std::vector<uint8_t> source(128 * 512);
    for (size_t i = 0; i < source.size(); ++i)
      source[i] = (i / 8) % 16;
    graphics_.Create(128, 512, 8, source);
    graphics_.SetPalette(palette);
    session_.BindDocument(definitions, &history_, [&] { ++boundaries_; });
    ASSERT_TRUE(session_.InitializeBitmaps(atlas_, graphics_, types_).ok());
    session_.set_palette(palette);
    session_.set_on_document_changed(
        [&](const std::vector<Tile16Commit>& edits) {
          published_.push_back(edits.size());
        });
    rom_.set_dirty(false);
  }
  void TearDown() override { gfx::Arena::Get().ClearTextureQueue(); }

  Rom rom_;
  zelda3::Overworld overworld_{&rom_};
  UndoManager history_;
  gfx::Tilemap tilemap_;
  gfx::Bitmap atlas_, graphics_;
  std::array<uint8_t, 0x200> types_{};
  Tile16EditSession session_{&rom_, &tilemap_};
  gfx::Tile16 initial_;
  int boundaries_ = 0;
  std::vector<size_t> published_;
};

TEST_F(Tile16DocumentHistoryTest, ProtectedDestinationsRejectWholeBatch) {
  session_.SetWriteGuard([](int id, std::optional<int>) {
    return id == 1 ? absl::FailedPreconditionError("protected Tile16")
                   : absl::OkStatus();
  });
  ASSERT_TRUE(session_.CopyTile16RangeToClipboard(3, 2).ok());
  EXPECT_EQ(session_.PasteTile16RangeAt(0).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(session_.CloneTile16To(0, 1).code(),
            absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(session_.SetCurrentTile(1).ok());
  EXPECT_EQ(session_.ApplyPaletteToAll(6).code(),
            absl::StatusCode::kFailedPrecondition);
  ExpectDefinition(overworld_.tiles16()[0], initial_);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_FALSE(session_.CanUndo());
  EXPECT_TRUE(published_.empty());
  EXPECT_EQ(boundaries_, 0);
  ASSERT_TRUE(session_.CloneTile16To(0, 2).ok());
  ASSERT_TRUE(session_.Undo().ok());
}

TEST_F(Tile16DocumentHistoryTest, EditsApplyToDocumentWithoutWritingRomBytes) {
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  EXPECT_EQ(overworld_.tiles16()[0].tile0_.palette_, 6);
  EXPECT_EQ(history_.UndoStackSize(), 1u);
  const auto stored = rom_.ReadTile16(0, zelda3::kTile16Ptr);
  ASSERT_TRUE(stored.ok());
  ExpectDefinition(*stored, initial_);
  EXPECT_TRUE(rom_.dirty());
  EXPECT_EQ(published_, (std::vector<size_t>{1}));
  EXPECT_EQ(boundaries_, 1);
}

TEST_F(Tile16DocumentHistoryTest,
       GraphicsUsagePreviewFollowsUnsavedEditUndoRedo) {
  zelda3::GameData data;
  data.graphics_buffer.assign(223 * 4096, 1);
  zelda3::OverworldMap map(0, &rom_, &data);
  for (int slot = 0; slot < 8; ++slot)
    *map.mutable_static_graphics(slot) = slot + 1;
  std::vector<uint16_t> colors(256);
  for (int i = 0; i < 256; ++i)
    colors[i] = static_cast<uint16_t>((i / 16) * 31);
  *map.mutable_current_palette() = gfx::SnesPalette(colors);
  usage_preview::Tile16UsagePreview preview;
  const auto rom_before = rom_.vector();
  auto render = [&] {
    EXPECT_TRUE(
        preview.ConfigureFromLive(map, overworld_.tiles16(), &data).ok());
    return preview.Render({}, {0}, 1, 1);
  };
  const auto before = render();
  ASSERT_FALSE(before.empty());
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  const auto after = render();
  EXPECT_GT(after.CountDifferentPixels(before), 0);
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(render().CountDifferentPixels(before), 0);
  ASSERT_TRUE(history_.Redo().ok());
  EXPECT_EQ(render().CountDifferentPixels(after), 0);
  EXPECT_EQ(rom_.vector(), rom_before);
}

TEST_F(Tile16DocumentHistoryTest,
       SwitchingDefinitionsDoesNotRequireConfirmation) {
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  session_.RequestTileSwitch(1);
  EXPECT_EQ(session_.current_tile16(), 1);
  session_.RequestTileSwitch(0);
  EXPECT_EQ(session_.current_tile16_data().tile0_.palette_, 6);
}

TEST_F(Tile16DocumentHistoryTest,
       DefinitionAndMapPaintingShareChronologicalUndo) {
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  auto& map = overworld_.GetMapTiles(0);
  map[4][5] = 12;
  history_.Push(std::make_unique<OverworldTilePaintAction>(
      0, 0, std::vector<OverworldTileChange>{{4, 5, 0, 12}}, &overworld_,
      std::function<void()>{}));
  ASSERT_TRUE(session_.FlipTile16Horizontal().ok());
  ASSERT_EQ(history_.UndoStackSize(), 3u);
  ASSERT_TRUE(session_.Undo().ok());
  EXPECT_EQ(overworld_.tiles16()[0].tile0_.id_, initial_.tile0_.id_);
  EXPECT_EQ(map[4][5], 12);
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(map[4][5], 0);
  ASSERT_TRUE(session_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[0], initial_);
  ASSERT_TRUE(history_.Redo().ok());
  ASSERT_TRUE(session_.Redo().ok());
  ASSERT_TRUE(history_.Redo().ok());
  EXPECT_EQ(map[4][5], 12);
  EXPECT_EQ(overworld_.tiles16()[0].tile0_.palette_, 6);
  EXPECT_TRUE(overworld_.tiles16()[0].tile0_.horizontal_mirror_);
}

TEST_F(Tile16DocumentHistoryTest, UndoDescriptionsNameTheSharedHistoryStep) {
  session_.RequestTileSwitch(0x15);
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  EXPECT_EQ(session_.UndoDescription(), "Edit Tile16 0x015");
  history_.Push(std::make_unique<OverworldTilePaintAction>(
      0, 0, std::vector<OverworldTileChange>{{4, 5, 0, 12}}, &overworld_,
      std::function<void()>{}));
  EXPECT_EQ(session_.UndoDescription(), "Paint 1 tile on map 0");
  ASSERT_TRUE(session_.Undo().ok());
  EXPECT_EQ(session_.RedoDescription(), "Paint 1 tile on map 0");
  EXPECT_EQ(session_.UndoDescription(), "Edit Tile16 0x015");
}

TEST_F(Tile16DocumentHistoryTest, FourDefinitionStampIsOneCompleteUndoStep) {
  const auto before = overworld_.tiles16();
  session_.set_tile8_stamp_size(4);
  session_.set_current_tile8(16);
  ASSERT_TRUE(session_.DrawToCurrentTile16({0, 0}).ok());
  ASSERT_EQ(history_.UndoStackSize(), 1u);
  EXPECT_EQ(session_.UndoDescription(), "Edit 4 Tile16 definitions");
  ASSERT_EQ(published_, (std::vector<size_t>{4}));
  const auto after = overworld_.tiles16();
  ASSERT_TRUE(history_.Undo().ok());
  for (int id : {0, 1, 8, 9})
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
  ASSERT_TRUE(history_.Redo().ok());
  for (int id : {0, 1, 8, 9})
    ExpectDefinition(overworld_.tiles16()[id], after[id]);
}

TEST_F(Tile16DocumentHistoryTest, PaletteUndoFromAbyssRestoresOnlyLightWorld) {
  auto abyss = overworld_.tiles16();
  abyss[0] = gfx::Tile16{};
  zelda3::OverworldModelTestPeer::SetWorld1Definitions(overworld_,
                                                       std::move(abyss));
  ASSERT_TRUE(overworld_.HasDedicatedWorldTile16(1));
  const auto other = overworld_.tiles16_for_world(1)[0];
  int map = 0x21;
  session_.BindPageOverrides(&overworld_, [&] { return map; });
  session_.RequestTileSwitch(0);
  ASSERT_TRUE(session_.ApplyPaletteToQuadrant(0, 6).ok());
  const auto edited = overworld_.tiles16()[0];
  ASSERT_EQ(edited.tile0_.palette_, 6);
  map = 0x61;
  session_.BindDocument(overworld_.mutable_tiles16_for_world(1), &history_, {});
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[0], initial_);
  ExpectDefinition(overworld_.tiles16_for_world(1)[0], other);
  ASSERT_TRUE(history_.Redo().ok());
  ExpectDefinition(overworld_.tiles16()[0], edited);
  ExpectDefinition(overworld_.tiles16_for_world(1)[0], other);
  map = 0x21;
  session_.BindDocument(overworld_.mutable_tiles16(), &history_, {});
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[0], initial_);
  ExpectDefinition(overworld_.tiles16_for_world(1)[0], other);
}

TEST_F(Tile16DocumentHistoryTest, CloneHistoryKeepsBaseBankAfterRebinding) {
  session_.BindPageOverrides(&overworld_, [] { return 0; });
  const auto original = overworld_.tiles16()[7];
  ASSERT_TRUE(session_.CloneTile16To(0, 7).ok());
  auto other = overworld_.tiles16();
  session_.BindDocument(&other, &history_, {});
  session_.SetWriteGuard([](int id, std::optional<int> bank) {
    EXPECT_EQ(id, 7);
    EXPECT_EQ(bank, 0);
    return absl::OkStatus();
  });
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[7], original);
  ExpectDefinition(other[7], initial_);
  other[7] = original;
  session_.BindPageOverrides(nullptr, {});
  EXPECT_FALSE(history_.Redo().ok());
  ExpectDefinition(other[7], original);
  ExpectDefinition(overworld_.tiles16()[7], original);
  session_.BindPageOverrides(&overworld_, [] { return 0; });
  ASSERT_TRUE(history_.Redo().ok());
  ExpectDefinition(overworld_.tiles16()[7], initial_);
  ExpectDefinition(other[7], original);
  session_.BindDocument(overworld_.mutable_tiles16(), &history_, {});
}

TEST_F(Tile16DocumentHistoryTest, CloneCopiesDefinitionAndUndoRestores) {
  auto* definitions = overworld_.mutable_tiles16();
  (*definitions)[7] = gfx::Tile16(gfx::TileInfo(9, 2, true, false, true),
                                  gfx::TileInfo(8, 2, false, true, false),
                                  gfx::TileInfo(7, 3, false, false, false),
                                  gfx::TileInfo(6, 1, true, true, false));
  const auto dest_before = (*definitions)[7];
  session_.RequestTileSwitch(0);
  ASSERT_TRUE(session_.ApplyPaletteToAll(4).ok());
  const auto source = overworld_.tiles16()[0];
  ASSERT_TRUE(session_.CloneTile16To(0, 7).ok());
  EXPECT_EQ(session_.current_tile16(), 7);
  ExpectDefinition(overworld_.tiles16()[7], source);
  ExpectDefinition(overworld_.tiles16()[0], source);
  EXPECT_EQ(history_.UndoStackSize(), 2u);
  EXPECT_EQ(history_.GetUndoDescription(), "Clone Tile16 0x000 to 0x007");
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[7], dest_before);
  EXPECT_EQ(overworld_.tiles16()[0].tile0_.palette_, 4);
  ASSERT_TRUE(history_.Redo().ok());
  ExpectDefinition(overworld_.tiles16()[7], source);
  EXPECT_FALSE(session_.CloneTile16To(7, 7).ok());
}

TEST_F(Tile16DocumentHistoryTest, RightPickAndCopyLeaveDocumentClean) {
  ASSERT_TRUE(session_.SetCurrentTile(0).ok());
  ASSERT_TRUE(session_.HandleTile16CanvasClick({12.f, 12.f}, false, true).ok());
  EXPECT_EQ(session_.current_tile8(), 4);
  EXPECT_EQ(session_.current_palette(), 1);
  ASSERT_TRUE(session_.CopyTile16ToClipboard(0).ok());
  ASSERT_TRUE(session_.CopyTile16RangeToClipboard(0, 1).ok());
  EXPECT_EQ(session_.range_clipboard().source_first, 0);
  EXPECT_EQ(session_.range_clipboard().count(), 1);
  ExpectDefinition(overworld_.tiles16()[0], initial_);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(history_.UndoStackSize(), 0u);
  EXPECT_TRUE(published_.empty());
}

TEST_F(Tile16DocumentHistoryTest, DisplayWordsFollowPhysicalPageWithoutEdits) {
  zelda3::OverworldModelTestPeer::InitializeMapSlots(overworld_, 3);
  int page = 1;
  session_.BindPageOverrides(&overworld_, [&] { return page; });
  for (int id : {1, 2}) {
    zelda3::AreaGraphicsDisplayOverride display;
    // The fixture's tile 13 contains only index 13. Resolve its high color
    // and the page-local row independently from the native collision words.
    display.display_words[0].fill(static_cast<uint16_t>(13 | ((id + 4) << 10)));
    overworld_.mutable_overworld_map(id)->SetGraphicsDisplayOverride(display);
  }
  for (int id : {1, 2, 0, 1}) {
    page = id;
    ASSERT_TRUE(session_.SetCurrentTile(0).ok());
    const auto& pixels = session_.current_tile16_bmp().vector();
    ASSERT_EQ(pixels.size(), 256u);
    EXPECT_EQ(pixels.front(), id ? (id + 4) * 16 + 13 : 17);
    ExpectDefinition(overworld_.tiles16()[0], initial_);
  }
  EXPECT_FALSE(rom_.dirty());
  EXPECT_EQ(history_.UndoStackSize(), 0u);
  EXPECT_TRUE(published_.empty());
}

TEST_F(Tile16DocumentHistoryTest, RangePasteIsOneCompleteUndoStep) {
  auto* definitions = overworld_.mutable_tiles16();
  for (int id = 1; id <= 4; ++id) {
    (*definitions)[id] = initial_;
    (*definitions)[id].tile0_.id_ = id + 16;
    (*definitions)[id].tile2_.palette_ = 3;
  }
  const auto before = overworld_.tiles16();
  ASSERT_TRUE(session_.CopyTile16RangeToClipboard(1, 4).ok());
  EXPECT_EQ(history_.UndoStackSize(), 0u);
  EXPECT_EQ(session_.range_clipboard().source_first, 1);
  ASSERT_EQ(session_.range_clipboard().count(), 4);

  ASSERT_TRUE(session_.PasteTile16RangeAt(0x100).ok());
  EXPECT_EQ(history_.UndoStackSize(), 1u);
  EXPECT_EQ(history_.GetUndoDescription(), "Paste 4 Tile16 definitions");
  for (int i = 0; i < 4; ++i)
    ExpectDefinition(overworld_.tiles16()[0x100 + i], before[1 + i]);
  ASSERT_TRUE(history_.Undo().ok());
  for (int i = 0; i < 4; ++i)
    ExpectDefinition(overworld_.tiles16()[0x100 + i], before[0x100 + i]);
  ASSERT_TRUE(history_.Redo().ok());
  for (int i = 0; i < 4; ++i)
    ExpectDefinition(overworld_.tiles16()[0x100 + i], before[1 + i]);
}

TEST_F(Tile16DocumentHistoryTest, RangePasteRejectsOverflowWithoutChanges) {
  EXPECT_FALSE(session_.PasteTile16RangeAt(0x100).ok());  // Nothing copied.
  ASSERT_TRUE(session_.CopyTile16RangeToClipboard(0, 4).ok());
  const auto before = overworld_.tiles16();
  const auto status =
      session_.PasteTile16RangeAt(zelda3::kNumTile16Individual - 2);
  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange);
  EXPECT_EQ(history_.UndoStackSize(), 0u);
  for (int id = zelda3::kNumTile16Individual - 2;
       id < zelda3::kNumTile16Individual; ++id)
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
  EXPECT_FALSE(
      session_.CopyTile16RangeToClipboard(zelda3::kNumTile16Individual - 1, 2)
          .ok());
}

TEST(Tile16RangePasteBlockerTest, NeedsTileIdOrderRomMapAndRoom) {
  EXPECT_EQ(Tile16RangePasteBlocker(4, 0x100, false, false), "");
  EXPECT_NE(Tile16RangePasteBlocker(4, 0x100, true, false), "");
  EXPECT_EQ(Tile16RangePasteBlocker(1, 0x100, true, false), "");
  EXPECT_NE(Tile16RangePasteBlocker(4, 0x100, false, true), "");
  EXPECT_NE(Tile16RangePasteBlocker(4, zelda3::kNumTile16Individual - 3, false,
                                    false),
            "");
  EXPECT_EQ(Tile16RangePasteBlocker(4, zelda3::kNumTile16Individual - 4, false,
                                    false),
            "");
  EXPECT_NE(Tile16RangePasteBlocker(4, -1, false, false), "");
}

TEST(AreaGraphicsSelectorTest, CellIndexIsTile8Id) {
  const auto config = AreaGraphicsSelectorConfig();
  EXPECT_EQ(config.tile_size, 8);
  EXPECT_EQ(config.tiles_per_row, 16);
  EXPECT_EQ(config.total_tiles, 1024);
  // Tile8 $123 is drawn from pixel (3 * 8, 0x12 * 8) of the 128px sheet.
  EXPECT_EQ(0x123 % config.tiles_per_row * config.tile_size, 24);
  EXPECT_EQ(0x123 / config.tiles_per_row * config.tile_size, 0x12 * 8);
}

TEST(AreaGraphicsSelectorTest, FitAndFixedZoomsUseWholePixelCells) {
  ImGuiContext* context = ImGui::CreateContext();
  const auto config = AreaGraphicsSelectorConfig();
  gui::TileSelectorWidget selector("AreaGraphicsSelectorTest", config);
  const float chrome = gui::TileSelectorWidget::CurrentScrollbarSize() +
                       2.0f * config.draw_offset.x;
  for (const float width : {150.0f, 233.0f, 344.0f, 517.0f, 700.0f}) {
    for (const auto mode :
         {gui::AdaptiveSheetScaleMode::kFit, gui::AdaptiveSheetScaleMode::k1x,
          gui::AdaptiveSheetScaleMode::k2x, gui::AdaptiveSheetScaleMode::k4x}) {
      selector.SetDisplayScale(
          gui::ResolveAdaptiveSheetLayout(width, 0x80, 0x200, mode, 0.25f, 4.0f,
                                          chrome)
              .display_scale);
      const float cell = selector.TileCellSize();
      EXPECT_FLOAT_EQ(cell, std::floor(cell)) << width;
      const ImVec2 grid = selector.GetGridContentSize();
      // Every one of the 64 rows is inside the scrollable content.
      EXPECT_GE(grid.y, 64.0f * cell) << width;
      if (mode == gui::AdaptiveSheetScaleMode::kFit) {
        EXPECT_LE(grid.x + gui::TileSelectorWidget::CurrentScrollbarSize(),
                  width)
            << width;
      }
    }
  }
  ImGui::DestroyContext(context);
}

TEST(AreaGraphicsSelectorTest, CollisionLabelNeverInventsNormal) {
  std::vector<uint8_t> types(zelda3::kNumTileTypes, 0);
  types[0x1F] = 0x20;
  EXPECT_EQ(Tile8CollisionLabel(0x1F, types), zelda3::TileTypeNames[0x20]);
  EXPECT_EQ(Tile8CollisionLabel(0, types), zelda3::TileTypeNames[0]);
  // No table (project terrain, unknown layout): no zero-filled "Normal".
  EXPECT_EQ(Tile8CollisionLabel(0x1F, {}), "unavailable for this map/layout");
  // Sprite-sheet rows ($200+) are outside the collision table.
  EXPECT_EQ(Tile8CollisionLabel(0x200, types),
            "unknown (Tile8 ID outside collision table)");
  EXPECT_EQ(Tile8CollisionLabel(-1, types),
            "unknown (Tile8 ID outside collision table)");
}

TEST_F(Tile16DocumentHistoryTest, LargeDefinitionImportIsOneCompleteUndoStep) {
  const auto before = overworld_.tiles16();
  const auto rom_bytes = rom_.vector();
  std::vector<Tile16Commit> imports;
  for (int id = 1; id <= 68; ++id) {
    auto definition = initial_;
    definition.tile0_.id_ = id + 16;
    definition.tile3_.palette_ = 5;
    imports.push_back({id, definition});
  }
  ASSERT_TRUE(
      session_.ImportDefinitions(imports, "Import boat definitions").ok());
  EXPECT_EQ(history_.UndoStackSize(), 1u);
  EXPECT_EQ(history_.GetUndoDescription(), "Import boat definitions");
  EXPECT_EQ(published_, (std::vector<size_t>{68}));
  EXPECT_EQ(boundaries_, 1);
  EXPECT_TRUE(rom_.dirty());
  for (const auto& edit : imports)
    ExpectDefinition(overworld_.tiles16()[edit.tile_id], edit.tile_data);
  ASSERT_TRUE(history_.Undo().ok());
  for (const auto& edit : imports)
    ExpectDefinition(overworld_.tiles16()[edit.tile_id], before[edit.tile_id]);
  ASSERT_TRUE(history_.Redo().ok());
  for (const auto& edit : imports)
    ExpectDefinition(overworld_.tiles16()[edit.tile_id], edit.tile_data);
  EXPECT_EQ(history_.UndoStackSize(), 1u);
  EXPECT_EQ(rom_.vector(), rom_bytes);
}

TEST_F(Tile16DocumentHistoryTest,
       PriorityDefinitionImportSurvivesUndoRedoAndReopen) {
  const auto path =
      std::filesystem::temp_directory_path() /
      ("yaze_tile16_priority_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()) +
       ".sfc");
  Rom::SaveSettings settings;
  settings.filename = path.string();
  auto imported = initial_;
  imported.tile0_.over_ = true;
  imported.tile3_.over_ = true;
  ASSERT_TRUE(
      session_.ImportDefinitions({{0, imported}}, "Import priority art").ok());
  ExpectDefinition(overworld_.tiles16()[0], imported);
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[0], initial_);
  ASSERT_TRUE(history_.Redo().ok());
  ExpectDefinition(overworld_.tiles16()[0], imported);

  ASSERT_TRUE(overworld_.SaveMap16Tiles().ok());
  ASSERT_TRUE(rom_.SaveToFile(settings).ok());
  const auto reopened = ReopenTile16(path, 0);
  ExpectDefinition(reopened, imported);
  EXPECT_TRUE(reopened.tile0_.over_);
  EXPECT_FALSE(reopened.tile1_.over_);
  EXPECT_TRUE(reopened.tile3_.over_);
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

TEST_F(Tile16DocumentHistoryTest,
       InvalidDefinitionImportsPreserveDocumentHistoryAndPendingState) {
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  ASSERT_TRUE(history_.Undo().ok());
  rom_.set_dirty(false);
  const auto before = overworld_.tiles16();
  const auto atlas_pixels = atlas_.vector();
  const auto published = published_;
  const int boundaries = boundaries_;
  auto changed = initial_;
  changed.tile0_.palette_ = 4;

  EXPECT_FALSE(session_.ImportDefinitions({{1, changed}, {1, initial_}}).ok());
  EXPECT_FALSE(session_
                   .ImportDefinitions(
                       {{1, changed}, {zelda3::kNumTile16Individual, changed}})
                   .ok());
  EXPECT_FALSE(session_.ImportDefinitions({{-1, changed}}).ok());
  changed.tile0_.id_ = 1024;
  EXPECT_FALSE(session_.ImportDefinitions({{1, initial_}, {2, changed}}).ok());

  for (int id = 0; id < zelda3::kNumTile16Individual; ++id)
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
  EXPECT_EQ(history_.UndoStackSize(), 0u);
  EXPECT_EQ(history_.RedoStackSize(), 1u);
  EXPECT_EQ(published_, published);
  EXPECT_EQ(boundaries_, boundaries);
  EXPECT_EQ(atlas_.vector(), atlas_pixels);
  EXPECT_FALSE(rom_.dirty());
  ExpectDefinition(session_.current_tile16_data(), initial_);
}

TEST_F(Tile16DocumentHistoryTest,
       PreparedDefinitionImportLeavesApplicationAndHistoryToParticipant) {
  const auto before = overworld_.tiles16();
  const auto atlas_pixels = atlas_.vector();
  auto changed = initial_;
  changed.tile1_.palette_ = 4;
  const std::vector<Tile16Commit> imports{{1, changed}, {2, changed}};
  auto prepared = session_.PrepareDefinitionImport(imports, "Combined import");
  ASSERT_TRUE(prepared.ok());
  ASSERT_NE(*prepared, nullptr);
  EXPECT_EQ((*prepared)->Description(), "Combined import");
  for (int id : {0, 1, 2})
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
  EXPECT_EQ(atlas_.vector(), atlas_pixels);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_TRUE(published_.empty());
  EXPECT_EQ(boundaries_, 0);
  EXPECT_EQ(history_.UndoStackSize(), 0u);

  ASSERT_TRUE((*prepared)->Redo().ok());
  ExpectDefinition(overworld_.tiles16()[1], changed);
  ExpectDefinition(overworld_.tiles16()[2], changed);
  EXPECT_EQ(history_.UndoStackSize(), 0u);
  EXPECT_EQ(boundaries_, 0);
  ASSERT_TRUE((*prepared)->Undo().ok());
  ExpectDefinition(overworld_.tiles16()[1], before[1]);
  ExpectDefinition(overworld_.tiles16()[2], before[2]);
  EXPECT_EQ(history_.UndoStackSize(), 0u);
}

TEST_F(Tile16DocumentHistoryTest,
       PreparedDefinitionImportRefusesLostContextBeforeApplyingAnyTile) {
  const auto before = overworld_.tiles16();
  auto prepared =
      session_.PrepareDefinitionImport({{1, initial_}, {2, initial_}});
  ASSERT_TRUE(prepared.ok());
  ASSERT_NE(*prepared, nullptr);
  session_.SetRom(nullptr);
  EXPECT_FALSE((*prepared)->Redo().ok());
  session_.SetRom(&rom_);
  for (int id : {0, 1, 2})
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
  EXPECT_FALSE(rom_.dirty());
  EXPECT_TRUE(published_.empty());
  EXPECT_EQ(boundaries_, 0);
  EXPECT_EQ(history_.UndoStackSize(), 0u);
}

TEST_F(Tile16DocumentHistoryTest,
       EmptyAndNoOpDefinitionImportsDoNotPushHistoryOrFinalizePainting) {
  auto empty = session_.PrepareDefinitionImport({});
  ASSERT_TRUE(empty.ok());
  EXPECT_EQ(*empty, nullptr);
  auto unchanged = session_.PrepareDefinitionImport({{0, initial_}});
  ASSERT_TRUE(unchanged.ok());
  EXPECT_EQ(*unchanged, nullptr);
  ASSERT_TRUE(session_.ImportDefinitions({{0, initial_}}).ok());
  EXPECT_FALSE(rom_.dirty());
  EXPECT_TRUE(published_.empty());
  EXPECT_EQ(boundaries_, 0);
  EXPECT_EQ(history_.UndoStackSize(), 0u);
}

TEST_F(Tile16DocumentHistoryTest,
       NoOpAndInvalidEditsPreserveRedoAndCleanState) {
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  ASSERT_TRUE(history_.Undo().ok());
  rom_.set_dirty(false);
  ASSERT_TRUE(session_.ApplyPaletteToAll(1).ok());
  EXPECT_FALSE(session_.ApplyPaletteToQuadrant(4, 7).ok());
  EXPECT_FALSE(session_.FillTile16WithTile8(-1).ok());
  EXPECT_EQ(history_.UndoStackSize(), 0u);
  EXPECT_EQ(history_.RedoStackSize(), 1u);
  EXPECT_FALSE(rom_.dirty());
  ExpectDefinition(overworld_.tiles16()[0], initial_);
}

TEST_F(Tile16DocumentHistoryTest, NewDefinitionEditInvalidatesMapPaintRedo) {
  auto& map = overworld_.GetMapTiles(0);
  map[0][0] = 3;
  history_.Push(std::make_unique<OverworldTilePaintAction>(
      0, 0, std::vector<OverworldTileChange>{{0, 0, 0, 3}}, &overworld_,
      std::function<void()>{}));
  ASSERT_TRUE(history_.Undo().ok());
  ASSERT_TRUE(session_.ApplyPaletteToQuadrant(2, 7).ok());
  EXPECT_FALSE(history_.CanRedo());
  EXPECT_EQ(map[0][0], 0);
}

TEST_F(Tile16DocumentHistoryTest,
       NormalSaveSerializesDefinitionsAndKeepsHistory) {
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  ASSERT_TRUE(overworld_.SaveMap16Tiles().ok());
  auto saved = rom_.ReadTile16(0, zelda3::kTile16Ptr);
  ASSERT_TRUE(saved.ok());
  EXPECT_EQ(saved->tile0_.palette_, 6);
  ASSERT_TRUE(history_.Undo().ok());
  ASSERT_TRUE(overworld_.SaveMap16Tiles().ok());
  saved = rom_.ReadTile16(0, zelda3::kTile16Ptr);
  ASSERT_TRUE(saved.ok());
  ExpectDefinition(*saved, initial_);
  ASSERT_TRUE(history_.Redo().ok());
  EXPECT_EQ(overworld_.tiles16()[0].tile0_.palette_, 6);
}

TEST_F(Tile16DocumentHistoryTest,
       SavedEditSurvivesReopenAndUndoAfterSaveRedirtiesDocument) {
  const auto path =
      std::filesystem::temp_directory_path() /
      ("yaze_tile16_reopen_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()) +
       ".sfc");
  Rom::SaveSettings settings;
  settings.filename = path.string();
  auto edited = initial_;
  edited.tile2_.palette_ = 5;
  edited.tile2_.horizontal_mirror_ = true;
  ASSERT_TRUE(session_.ReplaceCurrentTile(edited).ok());
  ASSERT_TRUE(rom_.dirty());

  ASSERT_TRUE(overworld_.SaveMap16Tiles().ok());
  ASSERT_TRUE(rom_.SaveToFile(settings).ok());
  EXPECT_FALSE(rom_.dirty());
  ExpectDefinition(ReopenTile16(path, 0), edited);

  // Undo after Save must re-dirty the document so close/save prompts again,
  // and must not touch the saved file until the next Save.
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_TRUE(rom_.dirty());
  ExpectDefinition(overworld_.tiles16()[0], initial_);
  ExpectDefinition(ReopenTile16(path, 0), edited);

  ASSERT_TRUE(overworld_.SaveMap16Tiles().ok());
  ASSERT_TRUE(rom_.SaveToFile(settings).ok());
  ExpectDefinition(ReopenTile16(path, 0), initial_);

  ASSERT_TRUE(history_.Redo().ok());
  EXPECT_TRUE(rom_.dirty());
  ExpectDefinition(overworld_.tiles16()[0], edited);
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

TEST_F(Tile16DocumentHistoryTest,
       SavedExpandedEditSurvivesReopenAndUndoAfterSaveRedirtiesDocument) {
  ASSERT_TRUE(
      rom_.WriteByte(zelda3::OverworldCustomASMHasBeenApplied, 0x03).ok());
  const auto options = zelda3::OverworldLayoutOptions::Defaults();
  overworld_.set_layout_inspect_options(options);
  const auto layout = zelda3::InspectOverworldLayout(rom_, options);
  ASSERT_TRUE(layout.has_expanded_tile16);
  ASSERT_EQ(layout.tile16_pc.value, zelda3::kMap16TilesExpanded);
  const auto path =
      std::filesystem::temp_directory_path() /
      ("yaze_tile16_exp_reopen_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()) +
       ".sfc");
  Rom::SaveSettings settings;
  settings.filename = path.string();
  auto edited = initial_;
  edited.tile2_.palette_ = 5;
  edited.tile2_.horizontal_mirror_ = true;
  ASSERT_TRUE(session_.ReplaceCurrentTile(edited).ok());
  ASSERT_TRUE(rom_.dirty());

  ASSERT_TRUE(overworld_.SaveMap16Expanded().ok());
  ASSERT_TRUE(rom_.SaveToFile(settings).ok());
  EXPECT_FALSE(rom_.dirty());

  const int map16_expanded = layout.tile16_pc.value;
  auto saved_word = rom_.ReadWord(map16_expanded + 4);
  ASSERT_TRUE(saved_word.ok());
  EXPECT_EQ(gfx::GetTilesInfo(*saved_word).palette_, 5);
  EXPECT_TRUE(gfx::GetTilesInfo(*saved_word).horizontal_mirror_);
  const auto read_expanded = [&]() {
    Rom reopened;
    EXPECT_TRUE(reopened.LoadFromFile(path.string()).ok());
    bool expanded = false;
    auto tiles = zelda3::ReadMap16Tiles(reopened, options, &expanded);
    EXPECT_TRUE(tiles.ok()) << tiles.status();
    EXPECT_TRUE(expanded);
    return tiles.ok() && !tiles->empty() ? (*tiles)[0] : gfx::Tile16{};
  };
  ExpectDefinition(read_expanded(), edited);

  // Undo after Save must re-dirty the document
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_TRUE(rom_.dirty());
  ExpectDefinition(overworld_.tiles16()[0], initial_);

  ASSERT_TRUE(overworld_.SaveMap16Expanded().ok());
  ASSERT_TRUE(rom_.SaveToFile(settings).ok());
  saved_word = rom_.ReadWord(map16_expanded + 4);
  ASSERT_TRUE(saved_word.ok());
  EXPECT_EQ(gfx::GetTilesInfo(*saved_word).palette_, initial_.tile2_.palette_);
  ExpectDefinition(read_expanded(), initial_);

  ASSERT_TRUE(history_.Redo().ok());
  EXPECT_TRUE(rom_.dirty());
  ExpectDefinition(overworld_.tiles16()[0], edited);
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

TEST_F(Tile16DocumentHistoryTest,
       ExpandedWriterRefusesUnmarkedVanillaBeforeWrites) {
  overworld_.set_layout_inspect_options(
      zelda3::OverworldLayoutOptions::Defaults());
  const auto before = rom_.vector();
  const auto definitions = overworld_.tiles16();
  EXPECT_EQ(overworld_.SaveMap16Expanded().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom_.vector(), before);
  EXPECT_FALSE(rom_.dirty());
  ASSERT_EQ(overworld_.tiles16().size(), definitions.size());
  ExpectDefinition(overworld_.tiles16()[0], definitions[0]);
}

TEST_F(Tile16DocumentHistoryTest, GroupedPropertyEditsAreOneSharedUndoStep) {
  const auto before = overworld_.tiles16();
  const auto rom_bytes = rom_.vector();
  const uint64_t group = session_.NewEditGroup();
  auto edited = initial_;
  for (int palette = 2; palette <= 7; ++palette) {
    edited.tile1_.palette_ = palette;
    ASSERT_TRUE(session_.ReplaceCurrentTile(edited, group).ok());
  }
  edited.tile3_.id_ = 9;
  ASSERT_TRUE(session_.ReplaceCurrentTile(edited, group).ok());
  EXPECT_EQ(history_.UndoStackSize(), 1u);
  EXPECT_EQ(boundaries_, 7);
  EXPECT_TRUE(rom_.dirty());
  ExpectDefinition(overworld_.tiles16()[0], edited);

  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_FALSE(history_.CanUndo());
  for (int id = 0; id < zelda3::kNumTile16Individual; ++id)
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
  ExpectDefinition(session_.current_tile16_data(), initial_);

  ASSERT_TRUE(history_.Redo().ok());
  ExpectDefinition(overworld_.tiles16()[0], edited);
  ExpectDefinition(session_.current_tile16_data(), edited);
  EXPECT_EQ(rom_.vector(), rom_bytes);
}

TEST_F(Tile16DocumentHistoryTest, EditGroupsMergeOnlyWhileNewestHistoryStep) {
  const uint64_t group = session_.NewEditGroup();
  auto edited = initial_;
  edited.tile0_.palette_ = 2;
  ASSERT_TRUE(session_.ReplaceCurrentTile(edited, group).ok());
  auto& map = overworld_.GetMapTiles(0);
  map[1][1] = 5;
  history_.Push(std::make_unique<OverworldTilePaintAction>(
      0, 0, std::vector<OverworldTileChange>{{1, 1, 0, 5}}, &overworld_,
      std::function<void()>{}));
  edited.tile0_.palette_ = 3;
  ASSERT_TRUE(session_.ReplaceCurrentTile(edited, group).ok());
  edited.tile0_.palette_ = 4;
  ASSERT_TRUE(session_.ReplaceCurrentTile(edited).ok());
  edited.tile0_.palette_ = 5;
  ASSERT_TRUE(session_.ReplaceCurrentTile(edited, group).ok());
  edited.tile0_.palette_ = 6;
  ASSERT_TRUE(
      session_.ReplaceCurrentTile(edited, session_.NewEditGroup()).ok());
  ASSERT_EQ(history_.UndoStackSize(), 6u);

  for (int expected : {5, 4, 3, 2}) {
    ASSERT_TRUE(history_.Undo().ok());
    EXPECT_EQ(overworld_.tiles16()[0].tile0_.palette_, expected);
  }
  EXPECT_EQ(map[1][1], 5);
  ASSERT_TRUE(history_.Undo().ok());
  EXPECT_EQ(map[1][1], 0);
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[0], initial_);

  // A grouped edit after Undo starts a new step instead of reviving Redo.
  edited.tile0_.palette_ = 7;
  ASSERT_TRUE(session_.ReplaceCurrentTile(edited, group).ok());
  EXPECT_FALSE(history_.CanRedo());
  EXPECT_EQ(history_.UndoStackSize(), 1u);
}

TEST_F(Tile16DocumentHistoryTest, EdgeClippedStampHasCompleteUndo) {
  const auto before = overworld_.tiles16();
  ASSERT_TRUE(session_.SetCurrentTile(zelda3::kNumTile16Individual - 1).ok());
  session_.set_tile8_stamp_size(4);
  ASSERT_TRUE(session_.DrawToCurrentTile16({0, 0}).ok());
  ASSERT_EQ(published_, (std::vector<size_t>{1}));
  ASSERT_EQ(history_.UndoStackSize(), 1u);
  ASSERT_TRUE(history_.Undo().ok());
  for (int id = 0; id < zelda3::kNumTile16Individual; ++id) {
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
  }
}

TEST_F(Tile16DocumentHistoryTest, VanillaCapacityRefusesUnsavedDefinitions) {
  EXPECT_EQ(zelda3::SavableTile16Count(false), zelda3::NumberOfMap16);
  EXPECT_EQ(zelda3::SavableTile16Count(true), zelda3::NumberOfMap16Ex);
  session_.set_editable_tile16_count(zelda3::SavableTile16Count(false));
  const int first_unsaved = zelda3::NumberOfMap16;
  const auto before = overworld_.tiles16();
  auto changed = initial_;
  changed.tile0_.palette_ = 4;

  EXPECT_EQ(session_.SetCurrentTile(first_unsaved).code(),
            absl::StatusCode::kOutOfRange);
  session_.RequestTileSwitch(first_unsaved);
  EXPECT_EQ(session_.current_tile16(), 0);
  EXPECT_FALSE(session_.IsTile16Valid(first_unsaved));
  EXPECT_TRUE(session_.IsTile16Valid(first_unsaved - 1));
  EXPECT_FALSE(session_.ImportDefinitions({{first_unsaved, changed}}).ok());
  EXPECT_FALSE(
      session_.ImportDefinitions({{1, changed}, {first_unsaved, changed}})
          .ok());
  EXPECT_FALSE(session_.CopyTile16ToClipboard(first_unsaved).ok());

  for (int id = 0; id < zelda3::kNumTile16Individual; ++id)
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
  EXPECT_EQ(history_.UndoStackSize(), 0u);
  EXPECT_TRUE(published_.empty());
}

TEST_F(Tile16DocumentHistoryTest, VanillaCapacityClipsStampAtLastSavedTile) {
  session_.set_editable_tile16_count(zelda3::NumberOfMap16);
  const auto before = overworld_.tiles16();
  ASSERT_TRUE(session_.SetCurrentTile(zelda3::NumberOfMap16 - 1).ok());
  session_.set_tile8_stamp_size(4);
  ASSERT_TRUE(session_.DrawToCurrentTile16({0, 0}).ok());
  ASSERT_EQ(published_, (std::vector<size_t>{1}));
  for (int id = zelda3::NumberOfMap16; id < zelda3::kNumTile16Individual;
       ++id) {
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
  }
  ASSERT_TRUE(history_.Undo().ok());
  for (int id = 0; id < zelda3::kNumTile16Individual; ++id)
    ExpectDefinition(overworld_.tiles16()[id], before[id]);
}

TEST_F(Tile16DocumentHistoryTest, LoweringCapacityMovesSelectionIntoRange) {
  ASSERT_TRUE(session_.SetCurrentTile(zelda3::kNumTile16Individual - 1).ok());
  session_.set_editable_tile16_count(zelda3::NumberOfMap16);
  EXPECT_EQ(session_.current_tile16(), zelda3::NumberOfMap16 - 1);
  EXPECT_LT(session_.jump_to_tile_id(), zelda3::NumberOfMap16);
  session_.set_editable_tile16_count(zelda3::NumberOfMap16Ex);
  EXPECT_TRUE(session_.SetCurrentTile(zelda3::kNumTile16Individual - 1).ok());
}

TEST_F(Tile16DocumentHistoryTest, UndoRendersUsingCurrentGraphicsSource) {
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  graphics_.set_data(std::vector<uint8_t>(128 * 512, 7));
  ASSERT_TRUE(session_.LoadTile8().ok());
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[0], initial_);
  ASSERT_EQ(session_.current_tile16_bmp().vector().size(), 256u);
  for (uint8_t pixel : session_.current_tile16_bmp().vector()) {
    EXPECT_EQ(pixel, 0x17);  // Current graphics, restored palette row 1.
  }
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 16; ++x)
      EXPECT_EQ(atlas_.vector()[y * 128 + x], 0x17);
  }
}

TEST_F(Tile16DocumentHistoryTest, LegacySerializationCannotBypassDocumentSave) {
  ASSERT_TRUE(session_.ApplyPaletteToAll(6).ok());
  EXPECT_FALSE(session_.CommitAllChanges().ok());
  EXPECT_FALSE(session_.SaveTile16ToROM().ok());
  EXPECT_FALSE(session_.DiscardChanges().ok());
  EXPECT_EQ(overworld_.tiles16()[0].tile0_.palette_, 6);
  EXPECT_EQ(history_.UndoStackSize(), 1u);
  auto stored = rom_.ReadTile16(0, zelda3::kTile16Ptr);
  ASSERT_TRUE(stored.ok());
  ExpectDefinition(*stored, initial_);
}

TEST_F(Tile16DocumentHistoryTest, ManualPropertiesPasteAndScratchAreUndoable) {
  auto edited = initial_;
  edited.tile2_.over_ = true;
  edited.tile2_.vertical_mirror_ = true;
  ASSERT_TRUE(session_.ReplaceCurrentTile(edited).ok());
  ASSERT_TRUE(session_.SaveTile16ToScratchSpace(0).ok());
  ASSERT_TRUE(session_.CopyTile16ToClipboard(0).ok());
  ASSERT_TRUE(session_.SetCurrentTile(1).ok());
  ASSERT_TRUE(session_.PasteTile16FromClipboard().ok());
  ExpectDefinition(overworld_.tiles16()[1], edited);
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[1], gfx::Tile16{});
  ASSERT_TRUE(session_.LoadTile16FromScratchSpace(0).ok());
  ExpectDefinition(overworld_.tiles16()[1], edited);
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[1], gfx::Tile16{});
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_.tiles16()[0], initial_);
}
TEST_F(Tile16DocumentHistoryTest, StampHoverPreviewMatchesEveryPublishedTile) {
  for (int size : {1, 2, 3, 4}) {
    for (int flips = 0; flips < 4; ++flips) {
      SCOPED_TRACE(size);
      SCOPED_TRACE(flips);
      session_.set_tile8_stamp_size(size);
      session_.set_current_tile8(2);
      session_.set_current_palette(5);
      *session_.mutable_x_flip() = (flips & 1) != 0;
      *session_.mutable_y_flip() = (flips & 2) != 0;
      const auto before = overworld_.tiles16();
      const auto history_size = history_.UndoStackSize();
      const int boundaries = boundaries_;
      const bool dirty = rom_.dirty();
      gfx::Bitmap preview;
      ASSERT_TRUE(session_.BuildStampPreview({8, 8}, &preview).ok());
      const bool single_tile_stamp = size == 1 || size == 2;
      const int expected_extent = single_tile_stamp ? 16 : 32;
      EXPECT_EQ(preview.width(), expected_extent);
      EXPECT_EQ(preview.height(), expected_extent);
      if (size == 3) {
        ASSERT_EQ(preview.width(), 32);
        ASSERT_EQ(preview.height(), 32);
        ASSERT_EQ(preview.vector().size(), 1024u);
      }
      EXPECT_EQ(history_.UndoStackSize(), history_size);
      EXPECT_EQ(boundaries_, boundaries);
      EXPECT_EQ(rom_.dirty(), dirty);
      for (int id : {0, 1, 8, 9}) {
        ExpectDefinition(overworld_.tiles16()[id], before[id]);
      }
      ASSERT_TRUE(session_.DrawToCurrentTile16({8, 8}).ok());
      const int columns = single_tile_stamp ? 1 : 2;
      for (int y = 0; y < columns; ++y) {
        for (int x = 0; x < columns; ++x) {
          gfx::Bitmap committed;
          ASSERT_TRUE(session_
                          .BuildTile16BitmapFromData(
                              overworld_.tiles16()[x + y * 8], &committed)
                          .ok());
          for (int row = 0; row < 16; ++row) {
            for (int col = 0; col < 16; ++col) {
              EXPECT_EQ(preview.vector()[(y * 16 + row) * preview.width() +
                                         x * 16 + col],
                        committed.vector()[row * 16 + col]);
            }
          }
        }
      }
      ASSERT_TRUE(session_.Undo().ok());
    }
  }
}

TEST_F(Tile16DocumentHistoryTest, StampPreviewUsesRefreshedGraphicsSource) {
  session_.set_tile8_stamp_size(2);
  session_.set_current_tile8(0);
  session_.set_current_palette(3);
  gfx::Bitmap first, second;
  ASSERT_TRUE(session_.BuildStampPreview({0, 0}, &first).ok());
  auto& tiles = session_.mutable_current_gfx_individual();
  tiles[0].fill(0x0D);
  ASSERT_TRUE(session_.BuildStampPreview({0, 0}, &second).ok());
  EXPECT_NE(first.vector(), second.vector());
  EXPECT_EQ(second.vector()[0], 0x3D);
  EXPECT_EQ(history_.UndoStackSize(), 0u);
}

TEST_F(Tile16DocumentHistoryTest, StampPreviewRejectsMissingOutput) {
  EXPECT_FALSE(session_.BuildStampPreview({0, 0}, nullptr).ok());
  EXPECT_EQ(history_.UndoStackSize(), 0u);
}

class Tile16PageOverrideTest : public testing::Test {
 protected:
  static gfx::Tile16 MakeWordTile(uint16_t w0, uint16_t w1, uint16_t w2,
                                  uint16_t w3) {
    return gfx::Tile16(gfx::WordToTileInfo(w0), gfx::WordToTileInfo(w1),
                       gfx::WordToTileInfo(w2), gfx::WordToTileInfo(w3));
  }

  void SetUp() override {
    saved_flags_ = core::FeatureFlags::get();
    auto& save = core::FeatureFlags::get().overworld;
    save.kSaveOverworldMaps = true;
    save.kSaveOverworldSprites = false;
    save.kSaveOverworldProperties = false;
    save.kSaveOverworldEntrances = false;
    save.kSaveOverworldExits = false;
    save.kSaveOverworldItems = false;

    test::native_overworld::NativeDirectoryFixture fixture;
    fixture.SeedNativeSpritePrefix();
    fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
    fixture.Word(0xD8000, 0xFFFF);
    for (int map = 0; map < 192; ++map) {
      fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
    }
    fixture.UpgradeToRevision4();
    fixture.AddAuthoringMetadata();
    fixture.AddPageTile16();

    // Global Tile16 $0003 and $0034 start distinct from map $87's override.
    const size_t t16_pc = fixture.Entry(400).pc_address;
    for (int q = 0; q < 4; ++q) {
      fixture.Word(t16_pc + 3 * 8 + q * 2, static_cast<uint16_t>(0x0001 + q));
      fixture.Word(t16_pc + 0x34 * 8 + q * 2,
                   static_cast<uint16_t>(0x0005 + q));
    }
    global_tile3_ = MakeWordTile(0x0001, 0x0002, 0x0003, 0x0004);
    global_tile34_ = MakeWordTile(0x0005, 0x0006, 0x0007, 0x0008);
    override_initial_ = MakeWordTile(0x0011, 0x0012, 0x0013, 0x0014);

    const std::vector<rom::NativePageTile16Definition> rows = {
        {0x0087, 0x0003, {0x0011, 0x0012, 0x0013, 0x0014}}};
    const auto encoded = rom::EncodeNativePageTile16(
        rows, fixture.Entry(1).count,
        fixture.Entry(rom::kNativePageTile16TableId).count);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    std::copy(encoded->begin(), encoded->end(),
              fixture.bytes.begin() +
                  fixture.Entry(rom::kNativePageTile16TableId).pc_address);
    fixture.Seal();
    baseline_bytes_ = fixture.bytes;

    ASSERT_TRUE(rom_.LoadFromData(fixture.bytes).ok());
    rom_.EnableExperimentalPageTile16();
    overworld_ = std::make_unique<zelda3::Overworld>(&rom_);
    ASSERT_TRUE(overworld_->Load(&rom_).ok());

    std::vector<gfx::SnesColor> colors(256);
    gfx::SnesPalette palette(colors);
    atlas_.Create(128, 8192, 8, std::vector<uint8_t>(128 * 8192, 0));
    atlas_.SetPalette(palette);
    tilemap_.atlas.Create(128, 8192, 8, atlas_.vector());
    tilemap_.atlas.SetPalette(palette);
    std::vector<uint8_t> source(128 * 512);
    for (size_t i = 0; i < source.size(); ++i) {
      source[i] = (i / 8) % 16;
    }
    graphics_.Create(128, 512, 8, source);
    graphics_.SetPalette(palette);

    session_ = std::make_unique<Tile16EditSession>(&rom_, &tilemap_);
    session_->BindDocument(overworld_->mutable_tiles16(), &history_, {});
    session_->BindPageOverrides(overworld_.get(),
                                [this]() { return active_map_; });
    ASSERT_TRUE(session_->InitializeBitmaps(atlas_, graphics_, types_).ok());
    session_->set_palette(palette);
    rom_.set_dirty(false);
  }

  void TearDown() override {
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get() = saved_flags_;
  }

  core::FeatureFlags::Flags saved_flags_;
  std::vector<uint8_t> baseline_bytes_;
  Rom rom_;
  std::unique_ptr<zelda3::Overworld> overworld_;
  UndoManager history_;
  gfx::Tilemap tilemap_;
  gfx::Bitmap atlas_, graphics_;
  std::array<uint8_t, 0x200> types_{};
  std::unique_ptr<Tile16EditSession> session_;
  int active_map_ = 0x87;
  gfx::Tile16 global_tile3_;
  gfx::Tile16 global_tile34_;
  gfx::Tile16 override_initial_;
};

TEST_F(Tile16PageOverrideTest, GraphicsApplyTargetsNavigatedPageAcrossHistory) {
  zelda3::OverworldModelTestPeer::SetPageTile16(
      *overworld_, {{0x87, 3, {0x11, 0x12, 0x13, 0x14}},
                    {0x88, 3, {0x15, 0x16, 0x17, 0x18}}});
  ASSERT_TRUE(session_->SetCurrentTile(3).ok());
  const auto target = PaletteTargetForMap(*overworld_, 0x88, 3);
  EXPECT_EQ(target.page, 0x88);
  const auto original = overworld_->Tiles16ForMap(0x88)[3];
  const auto edited = MakeWordTile(0x0415, 0x16, 0x17, 0x18);
  const auto commit = FocusedPaletteCommit(target, 3, original, 0, 1);
  auto prepared = session_->PrepareDefinitionImport(
      {commit}, "Edit Tile16", /*route_active_page_overrides=*/false);
  ASSERT_TRUE(prepared.ok()) << prepared.status();
  ASSERT_TRUE(*prepared);
  ASSERT_TRUE((*prepared)->Redo().ok());
  history_.Push(std::move(*prepared));
  ExpectDefinition(session_->current_tile16_data(), override_initial_);
  ExpectDefinition(overworld_->Tiles16ForMap(0x88)[3], edited);
  active_map_ = 0x80;
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_->Tiles16ForMap(0x88)[3], original);
  ASSERT_TRUE(history_.Redo().ok());
  ExpectDefinition(overworld_->Tiles16ForMap(0x88)[3], edited);
  ExpectDefinition(overworld_->Tiles16ForMap(0x87)[3], override_initial_);
  ExpectDefinition(overworld_->tiles16()[3], global_tile3_);
}

TEST_F(Tile16PageOverrideTest, GraphicsBaseEditBypassesSelectedPageOverride) {
  ASSERT_TRUE(session_->SetCurrentTile(3).ok());
  const auto target = PaletteTargetForMap(*overworld_, 0x80, 3);
  ASSERT_FALSE(target.page);
  const auto edit = FocusedPaletteCommit(target, 3, global_tile3_, 2, 6);
  ASSERT_TRUE(session_
                  ->ImportDefinitions({edit}, "Edit Tile16",
                                      /*route_active_page_overrides=*/false)
                  .ok());
  const auto expected = MakeWordTile(1, 2, 0x1803, 4);
  ExpectDefinition(overworld_->tiles16()[3], expected);
  ExpectDefinition(session_->current_tile16_data(), override_initial_);
  active_map_ = 0x80;
  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_->tiles16()[3], global_tile3_);
  active_map_ = 0x87;
  ASSERT_TRUE(history_.Redo().ok());
  ExpectDefinition(overworld_->tiles16()[3], expected);
  ExpectDefinition(overworld_->Tiles16ForMap(0x87)[3], override_initial_);
}

TEST_F(Tile16PageOverrideTest, StaticCountsRespectSharedBanksAndLocalRows) {
  for (int world = 0; world < 3; ++world) {
    auto& cells = overworld_->GetMapTiles(world);
    cells.assign(256, std::vector<uint16_t>(256));
    cells[0][0] = 3;
  }
  overworld_->GetMapTiles(2)[224][0] = 3;  // $87 override
  overworld_->GetMapTiles(2)[0][160] = 3;  // $A8 shared
  zelda3::OverworldModelTestPeer::SetWorld1Definitions(*overworld_,
                                                       overworld_->tiles16());
  const auto count = [&](int map) {
    return CountPalettePlacements(*overworld_, map, 3,
                                  PaletteTargetForMap(*overworld_, map, 3));
  };
  EXPECT_EQ(count(0).total, 3);
  EXPECT_EQ(count(0).maps, 3);
  EXPECT_EQ(count(0xA8).local, 1);
  EXPECT_EQ(count(0x40).total, 1);
  EXPECT_EQ(count(0x87).total, 1);
  EXPECT_EQ(count(0x87).local, 1);
}

TEST_F(Tile16PageOverrideTest,
       OverriddenTile16RoutesEditsToPageTableAndPersistsAcrossSaveReopen) {
  ASSERT_EQ(session_->ActivePageOverrideMapIdFor(3), std::optional<int>(0x87));
  ASSERT_TRUE(session_->SetCurrentTile(3).ok());
  EXPECT_EQ(session_->ActivePageOverrideMapId(), std::optional<int>(0x87));
  ExpectDefinition(session_->current_tile16_data(), override_initial_);

  const auto edited = MakeWordTile(0x0415, 0x0416, 0x0417, 0x0418);
  ASSERT_TRUE(session_->ReplaceCurrentTile(edited).ok());
  EXPECT_FALSE(session_->has_pending_changes());
  EXPECT_TRUE(rom_.dirty());

  const auto page_def = overworld_->FindPageTile16Definition(0x87, 3);
  ASSERT_TRUE(page_def.has_value());
  ExpectDefinition(*page_def, edited);
  ExpectDefinition(overworld_->Tiles16ForMap(0x87)[3], edited);
  ExpectDefinition(overworld_->tiles16()[3], global_tile3_);
  ExpectDefinition(overworld_->Tiles16ForMap(0x00)[3], global_tile3_);

  const auto root = test::UniqueTempPath("tile16_page_override_persist");
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  std::filesystem::create_directories(root);
  const auto target = root / "source.sfc";
  test::native_overworld::WriteBytes(target, baseline_bytes_);

  ASSERT_TRUE(overworld_->SaveNativeTerrain().ok());
  ASSERT_TRUE(rom_.SaveToFile({.filename = target.string()}).ok());
  overworld_->CommitSavedMapTiles();

  Rom reopened_rom;
  ASSERT_TRUE(reopened_rom.LoadFromFile(target.string()).ok());
  reopened_rom.EnableExperimentalPageTile16();
  zelda3::Overworld reopened(&reopened_rom);
  ASSERT_TRUE(reopened.Load(&reopened_rom).ok());

  const auto reopened_override = reopened.FindPageTile16Definition(0x87, 3);
  ASSERT_TRUE(reopened_override.has_value());
  ExpectDefinition(*reopened_override, edited);
  ExpectDefinition(reopened.Tiles16ForMap(0x87)[3], edited);
  ExpectDefinition(reopened.tiles16()[3], global_tile3_);
  ExpectDefinition(reopened.Tiles16ForMap(0x00)[3], global_tile3_);
}

TEST_F(Tile16PageOverrideTest, NonOverriddenTile16OnPageStillEditsGlobalTable) {
  ASSERT_EQ(session_->ActivePageOverrideMapIdFor(0x34), std::nullopt);
  ASSERT_TRUE(session_->SetCurrentTile(0x34).ok());
  EXPECT_EQ(session_->ActivePageOverrideMapId(), std::nullopt);
  ExpectDefinition(session_->current_tile16_data(), global_tile34_);

  const auto edited = MakeWordTile(0x0421, 0x0422, 0x0423, 0x0424);
  ASSERT_TRUE(session_->ReplaceCurrentTile(edited).ok());

  ExpectDefinition(overworld_->tiles16()[0x34], edited);
  ExpectDefinition(overworld_->Tiles16ForMap(0x00)[0x34], edited);
  ExpectDefinition(overworld_->Tiles16ForMap(0x87)[0x34], edited);
  ASSERT_EQ(overworld_->page_tile16().size(), 1u);
  ExpectDefinition(*overworld_->FindPageTile16Definition(0x87, 3),
                   override_initial_);
}

TEST_F(Tile16PageOverrideTest,
       UndoRedoRoutesToCapturedOwnerAfterMapSwitchAndClipboardReadsActiveMap) {
  ASSERT_TRUE(session_->SetCurrentTile(3).ok());
  const auto edited = MakeWordTile(0x0431, 0x0432, 0x0433, 0x0434);
  ASSERT_TRUE(session_->ReplaceCurrentTile(edited).ok());
  ExpectDefinition(*overworld_->FindPageTile16Definition(0x87, 3), edited);

  active_map_ = 0x00;
  ASSERT_TRUE(session_->SetCurrentTile(3).ok());
  EXPECT_EQ(session_->ActivePageOverrideMapId(), std::nullopt);
  ExpectDefinition(session_->current_tile16_data(), global_tile3_);

  ASSERT_TRUE(session_->CopyTile16ToClipboard(3).ok());
  EXPECT_TRUE(session_->clipboard().has_data);
  ExpectDefinition(session_->clipboard().tile_data, global_tile3_);

  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(*overworld_->FindPageTile16Definition(0x87, 3),
                   override_initial_);
  ExpectDefinition(overworld_->tiles16()[3], global_tile3_);
  ExpectDefinition(session_->current_tile16_data(), global_tile3_);

  ASSERT_TRUE(history_.Redo().ok());
  ExpectDefinition(*overworld_->FindPageTile16Definition(0x87, 3), edited);
  ExpectDefinition(overworld_->tiles16()[3], global_tile3_);
  ExpectDefinition(session_->current_tile16_data(), global_tile3_);
}

TEST_F(Tile16PageOverrideTest,
       PasteTile16RangeAndDefaultGlobalImportPreservePageOwnership) {
  ASSERT_TRUE(session_->SetCurrentTile(2).ok());
  const auto pasted_global = MakeWordTile(0x0021, 0x0022, 0x0023, 0x0024);
  const auto pasted_page = MakeWordTile(0x0025, 0x0026, 0x0027, 0x0028);
  (*overworld_->mutable_tiles16())[0x40] = pasted_global;
  (*overworld_->mutable_tiles16())[0x41] = pasted_page;

  ASSERT_TRUE(session_->CopyTile16RangeToClipboard(0x40, 2).ok());
  ASSERT_TRUE(session_->PasteTile16RangeAt(2).ok());

  ExpectDefinition(overworld_->tiles16()[2], pasted_global);
  ExpectDefinition(*overworld_->FindPageTile16Definition(0x87, 3), pasted_page);
  ExpectDefinition(overworld_->tiles16()[3], global_tile3_);

  ASSERT_TRUE(history_.Undo().ok());
  ExpectDefinition(overworld_->tiles16()[2], gfx::Tile16{});
  ExpectDefinition(*overworld_->FindPageTile16Definition(0x87, 3),
                   override_initial_);
  ExpectDefinition(overworld_->tiles16()[3], global_tile3_);

  // Explicit global definition imports (route_active_page_overrides = false)
  // still target global tiles16_ even when map $87 overrides ID 3.
  const auto global_import = MakeWordTile(0x0031, 0x0032, 0x0033, 0x0034);
  ASSERT_TRUE(session_->ImportDefinitions({{3, global_import}}).ok());
  ExpectDefinition(overworld_->tiles16()[3], global_import);
  ExpectDefinition(*overworld_->FindPageTile16Definition(0x87, 3),
                   override_initial_);

  EXPECT_EQ(
      overworld_->SetPageTile16Definition(0x87, 0x34, global_import).code(),
      absl::StatusCode::kNotFound);
  EXPECT_EQ(overworld_->SetPageTile16Definition(-1, 3, global_import).code(),
            absl::StatusCode::kOutOfRange);
}

}  // namespace
}  // namespace yaze::editor
