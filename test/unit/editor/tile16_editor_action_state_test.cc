#include "app/editor/overworld/tile16/tile16_editor_action_state.h"

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/overworld/focused_quadrant_palette.h"
#include "app/editor/overworld/tile16_editor.h"
#include "app/editor/overworld/ui/tiles/tile16_selector_toolbar.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/render/tilemap.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/drag_drop.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {
class Tile16OverlayTestPeer {
 public:
  static absl::Status Clone(Tile16Editor& editor, int destination) {
    return editor.CloneCurrentToDestination(destination);
  }

  static void Set(Tile16Editor& editor, bool enabled) {
    *editor.session_.mutable_show_tile_grid() = enabled;
    *editor.session_.mutable_show_tile_collision_ids() = enabled;
  }

  static void Check(Tile16Editor& editor, bool enabled) {
    EXPECT_EQ(editor.session_.show_tile_grid(), enabled);
    EXPECT_EQ(editor.session_.show_tile_collision_ids(), enabled);
    const auto& source = editor.tile8_source_canvas_.GetConfig();
    const auto& tile = editor.tile16_edit_canvas_.GetConfig();
    EXPECT_EQ(source.enable_custom_labels, enabled);
    EXPECT_EQ(source.enable_grid, enabled);
    EXPECT_EQ(tile.enable_grid, enabled);
    EXPECT_FALSE(tile.enable_custom_labels);
    EXPECT_FALSE(tile.enable_hex_labels);
    EXPECT_FALSE(source.enable_hex_labels);
    EXPECT_FALSE(editor.blockset_canvas_.GetConfig().enable_hex_labels);
    EXPECT_FALSE(editor.blockset_canvas_.GetConfig().enable_custom_labels);
  }
};
namespace {

TEST(Tile16EditorActionStateTest, RestrictedCloneDefersBothChoicesToHost) {
  gfx::Tilemap blockset;
  Tile16Editor editor(nullptr, &blockset);
  Tile16UsageSnapshot usage;
  usage.allocation_gate.restricted = true;
  Tile16Editor::Services services;
  services.usage_snapshot = [&]() -> const Tile16UsageSnapshot& {
    return usage;
  };
  editor.SetServices(services);
  EXPECT_EQ(Tile16OverlayTestPeer::Clone(editor, 7).code(),
            absl::StatusCode::kFailedPrecondition);
  std::vector<int> requests;
  const int original = editor.current_tile16();
  services.clone_checked = [&](int source, int destination) {
    EXPECT_EQ(source, original);
    requests.push_back(destination);
    return absl::AbortedError("Destination changed since preview");
  };
  services.notify_cloned = [](int, int) {
    ADD_FAILURE() << "Unexpected clone";
  };
  editor.SetServices(services);
  for (int destination : {-1, 7}) {
    EXPECT_EQ(Tile16OverlayTestPeer::Clone(editor, destination).code(),
              absl::StatusCode::kAborted);
  }
  EXPECT_EQ(requests, (std::vector<int>{-1, 7}));
  EXPECT_EQ(editor.current_tile16(), original);
}

TEST(Tile16EditorActionStateTest, NoPendingNoUndoDisablesStagedActions) {
  const auto state = ComputeTile16ActionControlState(
      /*has_pending=*/false,
      /*current_tile_pending=*/false,
      /*can_undo=*/false,
      /*can_redo=*/false);

  EXPECT_FALSE(state.can_write_pending);
  EXPECT_FALSE(state.can_discard_all);
  EXPECT_FALSE(state.can_discard_current);
  EXPECT_FALSE(state.can_undo);
  EXPECT_FALSE(state.can_redo);
}

TEST(Tile16EditorActionStateTest,
     PendingQueueEnablesWriteAndDiscardAllButNotCurrent) {
  const auto state = ComputeTile16ActionControlState(
      /*has_pending=*/true,
      /*current_tile_pending=*/false,
      /*can_undo=*/true,
      /*can_redo=*/false);

  EXPECT_TRUE(state.can_write_pending);
  EXPECT_TRUE(state.can_discard_all);
  EXPECT_FALSE(state.can_discard_current);
  EXPECT_TRUE(state.can_undo);
  EXPECT_FALSE(state.can_redo);
}

TEST(Tile16EditorActionStateTest,
     CurrentTilePendingEnablesCurrentDiscardIndependently) {
  const auto state = ComputeTile16ActionControlState(
      /*has_pending=*/false,
      /*current_tile_pending=*/true,
      /*can_undo=*/true,
      /*can_redo=*/false);

  EXPECT_FALSE(state.can_write_pending);
  EXPECT_FALSE(state.can_discard_all);
  EXPECT_TRUE(state.can_discard_current);
  EXPECT_TRUE(state.can_undo);
  EXPECT_FALSE(state.can_redo);
}

TEST(Tile16EditorActionStateTest, FullPendingStateEnablesAllRelevantActions) {
  const auto state = ComputeTile16ActionControlState(
      /*has_pending=*/true,
      /*current_tile_pending=*/true,
      /*can_undo=*/false,
      /*can_redo=*/true);

  EXPECT_TRUE(state.can_write_pending);
  EXPECT_TRUE(state.can_discard_all);
  EXPECT_TRUE(state.can_discard_current);
  EXPECT_FALSE(state.can_undo);
  EXPECT_TRUE(state.can_redo);
}

TEST(Tile16EditorActionStateTest, CompactActionColumnsPreferReadableLabels) {
  EXPECT_EQ(ComputeTile16CompactActionColumnCount(920.0f), 7);
  EXPECT_EQ(ComputeTile16CompactActionColumnCount(760.0f), 5);
  EXPECT_EQ(ComputeTile16CompactActionColumnCount(460.0f), 3);
  EXPECT_EQ(ComputeTile16CompactActionColumnCount(320.0f), 2);
  EXPECT_EQ(ComputeTile16CompactActionColumnCount(220.0f), 1);
}

TEST(Tile16EditorActionStateTest, ActionRowCountHandlesNarrowLayouts) {
  EXPECT_EQ(ComputeTile16ActionRowCount(/*action_count=*/7,
                                        /*column_count=*/7),
            1);
  EXPECT_EQ(ComputeTile16ActionRowCount(/*action_count=*/7,
                                        /*column_count=*/5),
            2);
  EXPECT_EQ(ComputeTile16ActionRowCount(/*action_count=*/7,
                                        /*column_count=*/2),
            4);
  EXPECT_EQ(ComputeTile16ActionRowCount(/*action_count=*/0,
                                        /*column_count=*/2),
            0);
  EXPECT_EQ(ComputeTile16ActionRowCount(/*action_count=*/3,
                                        /*column_count=*/0),
            3);
}

TEST(Tile16EditorActionStateTest, LargeActionCountsRoundUpWithoutOverflow) {
  constexpr int kMax = std::numeric_limits<int>::max();
  EXPECT_EQ(ComputeTile16ActionRowCount(kMax, 2), kMax / 2 + 1);
  EXPECT_EQ(ComputeTile16ActionRowCount(kMax - 1, 2), kMax / 2);
  EXPECT_EQ(ComputeTile16ActionRowCount(kMax, kMax), 1);
  EXPECT_EQ(ComputeTile16ActionRowCount(kMax, 0), kMax);
}

TEST(Tile16EditorActionStateTest, PaletteButtonSizeStaysUsableWhenNarrow) {
  EXPECT_FLOAT_EQ(ComputeTile16PaletteButtonSize(260.0f), 32.0f);
  EXPECT_FLOAT_EQ(ComputeTile16PaletteButtonSize(144.0f), 32.0f);
  EXPECT_FLOAT_EQ(ComputeTile16PaletteButtonSize(80.0f), 24.0f);
  EXPECT_FLOAT_EQ(ComputeTile16PaletteButtonSize(0.0f), 24.0f);

  // Font-relative sizing scales up cleanly at larger UI font sizes.
  const float at_14px = ComputeTile16PaletteButtonSizeForFont(260.0f, 14.0f);
  const float at_22px = ComputeTile16PaletteButtonSizeForFont(260.0f, 22.0f);
  EXPECT_GT(at_22px, at_14px);
  EXPECT_GE(ComputeTile16PaletteButtonSizeForFont(0.0f, 20.0f), 32.0f);
}

TEST(Tile16EditorActionStateTest,
     SelectorToolbarRendersEmptyFilterClearButtonAndResetsToAll) {
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(640.0f, 480.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  // All 16 tiles used -> kUnused filter matches 0 tiles.
  Tile16UsageSnapshot usage;
  usage.tile_count = 16;
  usage.map_counts.assign(16, 2);
  usage.asm_hit.assign(16, 0);
  FinalizeTile16UsageSnapshot(&usage);
  ASSERT_TRUE(usage.ready());
  ASSERT_EQ(CountMatchingTile16Slots(usage, Tile16UsageFilter::kUnused), 0);

  auto draw_toolbar = [&]() {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(320.0f, 200.0f), ImGuiCond_Always);
    ImGui::Begin("Tile16ToolbarEmptyHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    const Tile16ToolbarAction action =
        DrawTile16SelectorToolbar(usage, Tile16UsageFilter::kUnused, 0);
    ImGui::End();
    ImGui::Render();
    return action;
  };

  (void)draw_toolbar();
  const auto clear_btn = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
      "button:tile16_clear_filter");
  ASSERT_TRUE(clear_btn.has_value());
  ASSERT_TRUE(clear_btn->visible);

  // Clicking the 1-click Clear filter button resets the filter to kAll.
  const float cx = (clear_btn->bounds.min_x + clear_btn->bounds.max_x) * 0.5f;
  const float cy = (clear_btn->bounds.min_y + clear_btn->bounds.max_y) * 0.5f;
  io.AddMousePosEvent(cx, cy);
  (void)draw_toolbar();
  io.AddMouseButtonEvent(0, true);
  (void)draw_toolbar();
  io.AddMouseButtonEvent(0, false);
  const Tile16ToolbarAction clicked = draw_toolbar();
  ASSERT_TRUE(clicked.filter.has_value());
  EXPECT_EQ(*clicked.filter, Tile16UsageFilter::kAll);

  ImGui::DestroyContext(ctx);
}

TEST(Tile16EditorActionStateTest,
     ResolveTile8DropMapsAllEightBlocksetSlotsAcrossRows) {
  const std::array<uint8_t, 8> blockset_sheets = {
      0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
  };

  uint16_t tile8_id = 0xFFFF;
  ASSERT_TRUE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                  0x10, 0, 0, blockset_sheets, &tile8_id)
                  .ok());
  EXPECT_EQ(tile8_id, 0);

  // Unaligned coordinates inside tile (col=1, row=0) of slot 0 still floor to
  // tile (1, 0).
  ASSERT_TRUE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                  0x10, 15, 7, blockset_sheets, &tile8_id)
                  .ok());
  EXPECT_EQ(tile8_id, 1);

  // Slot 0 row 2, col 3 -> 0 * 64 + 2 * 16 + 3 = 35.
  ASSERT_TRUE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                  0x10, 24, 16, blockset_sheets, &tile8_id)
                  .ok());
  EXPECT_EQ(tile8_id, 35);

  // Slot 0 bottom-right tile (col=15, row=3) -> 63.
  ASSERT_TRUE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                  0x10, 120, 24, blockset_sheets, &tile8_id)
                  .ok());
  EXPECT_EQ(tile8_id, 63);

  // Slot 1 row 1, col 1 -> 1 * 64 + 1 * 16 + 1 = 81.
  ASSERT_TRUE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                  0x11, 8, 8, blockset_sheets, &tile8_id)
                  .ok());
  EXPECT_EQ(tile8_id, 81);

  // Slot 3 row 3, col 5 -> 3 * 64 + 3 * 16 + 5 = 245.
  ASSERT_TRUE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                  0x13, 40, 24, blockset_sheets, &tile8_id)
                  .ok());
  EXPECT_EQ(tile8_id, 245);

  // Slot 7 top-left and bottom-right -> 448 and 511.
  ASSERT_TRUE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                  0x17, 0, 0, blockset_sheets, &tile8_id)
                  .ok());
  EXPECT_EQ(tile8_id, 448);

  ASSERT_TRUE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                  0x17, 127, 31, blockset_sheets, &tile8_id)
                  .ok());
  EXPECT_EQ(tile8_id, 511);
}

TEST(Tile16EditorActionStateTest,
     ResolveTile8DropResolves2x2BlockOffsetsFor16x16Drop) {
  const std::array<uint8_t, 8> blockset_sheets = {
      0x00, 0x05, 0x2A, 0x07, 0x08, 0x09, 0x0A, 0x0B,
  };
  constexpr std::array<std::pair<int, int>, 4> kOffsets = {{
      {0, 0},
      {8, 0},
      {0, 8},
      {8, 8},
  }};
  std::array<uint16_t, 4> resolved{};
  for (int q = 0; q < 4; ++q) {
    ASSERT_TRUE(ResolveTile8DropForOverworldSheet(0x2A, 16 + kOffsets[q].first,
                                                  8 + kOffsets[q].second,
                                                  blockset_sheets, &resolved[q])
                    .ok());
  }
  EXPECT_EQ(resolved[0], 2 * 64 + 1 * 16 + 2);  // 146
  EXPECT_EQ(resolved[1], 2 * 64 + 1 * 16 + 3);  // 147
  EXPECT_EQ(resolved[2], 2 * 64 + 2 * 16 + 2);  // 162
  EXPECT_EQ(resolved[3], 2 * 64 + 2 * 16 + 3);  // 163
}

TEST(Tile16EditorActionStateTest,
     ResolveTile8DropRejectsOutOfBoundsAndUnloadedSheets) {
  const std::array<uint8_t, 8> blockset_sheets = {
      0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0xFF,
  };

  uint16_t out = 0xBEEF;
  EXPECT_FALSE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                   0x01, -1, 0, blockset_sheets, &out)
                   .ok());
  EXPECT_EQ(out, 0xBEEF);

  EXPECT_FALSE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                   0x01, 128, 0, blockset_sheets, &out)
                   .ok());
  EXPECT_EQ(out, 0xBEEF);

  EXPECT_FALSE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                   0x01, 0, -1, blockset_sheets, &out)
                   .ok());
  EXPECT_EQ(out, 0xBEEF);

  EXPECT_FALSE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                   0x01, 0, 32, blockset_sheets, &out)
                   .ok());
  EXPECT_EQ(out, 0xBEEF);

  // Sheet not present in the 8-slot blockset.
  EXPECT_FALSE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                   0x42, 0, 0, blockset_sheets, &out)
                   .ok());
  EXPECT_EQ(out, 0xBEEF);

  // Negative (scratch) or 0xFF sentinel must be rejected even if slot has 0xFF.
  EXPECT_FALSE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                   -1, 0, 0, blockset_sheets, &out)
                   .ok());
  EXPECT_EQ(out, 0xBEEF);

  EXPECT_FALSE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                   0xFF, 0, 0, blockset_sheets, &out)
                   .ok());
  EXPECT_EQ(out, 0xBEEF);

  EXPECT_FALSE(Tile16Editor::ResolveTile8DropForOverworldSheet(
                   0x01, 0, 0, blockset_sheets, nullptr)
                   .ok());
}

TEST(Tile16EditorActionStateTest, CleanFirstDrawAndExplicitOverlayOptIn) {
  auto* old = ImGui::GetCurrentContext();
  auto* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  absl::Cleanup cleanup([&] {
    gfx::Arena::Get().ClearTextureQueue();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(old);
  });
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1512, 982);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  Rom rom;
  rom.Expand(0x300000);
  gfx::SnesPalette palette(std::vector<gfx::SnesColor>(256));
  std::vector<uint8_t> pixels(128 * 256, 1);
  auto blockset = gfx::CreateTilemap(nullptr, pixels, 128, 256, 16,
                                     zelda3::kNumTile16Individual, palette);
  gfx::Bitmap source, blocks;
  for (auto* bmp : {&source, &blocks}) {
    bmp->Create(128, 256, 8, pixels);
    bmp->SetPalette(palette);
  }
  std::array<uint8_t, 512> types{};
  Tile16Editor editor(&rom, &blockset);
  ASSERT_TRUE(editor.Initialize(blocks, source, types).ok());
  Tile16OverlayTestPeer::Check(editor, false);
  editor.set_palette(palette);
  for (float width : {410.f, 1180.f}) {
    for (bool enabled : {false, true, true, false}) {
      Tile16OverlayTestPeer::Set(editor, enabled);
      ImGui::NewFrame();
      ImGui::SetNextWindowSize(ImVec2(width, 760));
      ImGui::Begin("Tile16");
      const auto status = editor.UpdateAsPanel();
      ImGui::End();
      ImGui::Render();
      EXPECT_TRUE(status.ok()) << status;
      Tile16OverlayTestPeer::Check(editor, enabled);
    }
  }
}

TEST(Tile16EditorActionStateTest,
     ApplyGfxSubsetDropUpdatesQuadrantsAndRecordsUndoSafely) {
  absl::Cleanup clear_arena([] { gfx::Arena::Get().ClearTextureQueue(); });

  auto rom = std::make_unique<Rom>();
  rom->Expand(0x300000);
  const gfx::Tile16 initial_tile(gfx::TileInfo(1, 2, false, false, false),
                                 gfx::TileInfo(2, 3, false, true, false),
                                 gfx::TileInfo(3, 4, true, false, false),
                                 gfx::TileInfo(4, 5, false, false, true));
  ASSERT_TRUE(rom->WriteTile16(0, zelda3::kTile16Ptr, initial_tile).ok());

  std::vector<gfx::SnesColor> colors;
  colors.reserve(256);
  for (int i = 0; i < 256; ++i) {
    colors.emplace_back(static_cast<uint8_t>(i), static_cast<uint8_t>(i),
                        static_cast<uint8_t>(i));
  }
  colors[0].set_transparent(true);
  gfx::SnesPalette palette(colors);

  std::vector<uint8_t> tile16_data(128 * 32, 0);
  auto tile16_blockset = std::make_unique<gfx::Tilemap>(
      gfx::CreateTilemap(nullptr, tile16_data, 128, 32, 16,
                         zelda3::kNumTile16Individual, palette));

  // 128x256 holds 8 sheets x 64 Tile8s = 512 Tile8 entries.
  gfx::Bitmap current_gfx_bmp;
  current_gfx_bmp.Create(128, 256, 8, std::vector<uint8_t>(128 * 256, 1));
  current_gfx_bmp.SetPalette(palette);

  gfx::Bitmap tile16_blockset_bmp;
  tile16_blockset_bmp.Create(128, 32, 8, tile16_data);
  tile16_blockset_bmp.SetPalette(palette);

  std::array<uint8_t, 0x200> collision_types{};
  Tile16Editor editor(rom.get(), tile16_blockset.get());
  ASSERT_TRUE(
      editor.Initialize(tile16_blockset_bmp, current_gfx_bmp, collision_types)
          .ok());
  editor.set_palette(palette);
  editor.SetSlotSheetIds({0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17});

  // 1. Non-blockset / negative sheet drops fail cleanly without mutation.
  gui::GfxSubsetDragPayload invalid_drop;
  invalid_drop.source_sheet_id = 0x55;
  invalid_drop.x = 0;
  invalid_drop.y = 0;
  invalid_drop.width = 8;
  invalid_drop.height = 8;
  EXPECT_FALSE(editor.ApplyGfxSubsetDrop(1, invalid_drop).ok());
  EXPECT_TRUE(editor.drop_feedback_is_error());
  EXPECT_FALSE(editor.drop_feedback().empty());
  EXPECT_EQ(editor.current_tile16_data().tile1_.id_, 2);
  EXPECT_FALSE(editor.has_pending_changes());

  gui::GfxSubsetDragPayload scratch_drop = invalid_drop;
  scratch_drop.source_sheet_id = -1;
  EXPECT_FALSE(editor.ApplyGfxSubsetDrop(0, scratch_drop).ok());
  EXPECT_TRUE(editor.drop_feedback_is_error());
  EXPECT_EQ(editor.current_tile16_data().tile0_.id_, 1);

  // 2. 8x8 drop updates the targeted quadrant id_ while keeping metadata and
  //    pushes an undo step.
  gui::GfxSubsetDragPayload tile8_drop;
  tile8_drop.source_sheet_id = 0x11;  // slot 1
  tile8_drop.x = 16;                  // col 2
  tile8_drop.y = 8;                   // row 1 -> 1*64 + 1*16 + 2 = 82
  tile8_drop.width = 8;
  tile8_drop.height = 8;
  ASSERT_TRUE(editor.ApplyGfxSubsetDrop(1, tile8_drop).ok());
  EXPECT_FALSE(editor.drop_feedback_is_error());
  EXPECT_EQ(editor.current_tile16_data().tile1_.id_, 82);
  EXPECT_EQ(editor.current_tile16_data().tile1_.palette_, 3);
  EXPECT_TRUE(editor.current_tile16_data().tile1_.horizontal_mirror_);
  EXPECT_TRUE(editor.has_pending_changes());

  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(editor.current_tile16_data().tile1_.id_, 2);

  // 3. 16x16 drop that extends past 128px width fails before mutating.
  gui::GfxSubsetDragPayload oob_block16;
  oob_block16.source_sheet_id = 0x12;
  oob_block16.x = 120;
  oob_block16.y = 0;
  oob_block16.width = 16;
  oob_block16.height = 16;
  EXPECT_FALSE(editor.ApplyGfxSubsetDrop(0, oob_block16).ok());
  EXPECT_TRUE(editor.drop_feedback_is_error());
  EXPECT_EQ(editor.current_tile16_data().tile0_.id_, 1);

  // 4. 16x16 drop updates all 4 quadrants (TL, TR, BL, BR) and is undoable.
  gui::GfxSubsetDragPayload block16_drop;
  block16_drop.source_sheet_id = 0x12;  // slot 2
  block16_drop.x = 16;                  // col 2..3
  block16_drop.y = 16;                  // row 2..3 -> 2*64 + 2*16 + 2 = 162
  block16_drop.width = 16;
  block16_drop.height = 16;
  ASSERT_TRUE(editor.ApplyGfxSubsetDrop(0, block16_drop).ok());
  EXPECT_FALSE(editor.drop_feedback_is_error());
  EXPECT_EQ(editor.current_tile16_data().tile0_.id_, 162);
  EXPECT_EQ(editor.current_tile16_data().tile1_.id_, 163);
  EXPECT_EQ(editor.current_tile16_data().tile2_.id_, 178);
  EXPECT_EQ(editor.current_tile16_data().tile3_.id_, 179);

  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_EQ(editor.current_tile16_data().tile0_.id_, 1);
  EXPECT_EQ(editor.current_tile16_data().tile1_.id_, 2);
  EXPECT_EQ(editor.current_tile16_data().tile2_.id_, 3);
  EXPECT_EQ(editor.current_tile16_data().tile3_.id_, 4);

  ASSERT_TRUE(editor.Redo().ok());
  EXPECT_EQ(editor.current_tile16_data().tile0_.id_, 162);
  EXPECT_EQ(editor.current_tile16_data().tile1_.id_, 163);
  EXPECT_EQ(editor.current_tile16_data().tile2_.id_, 178);
  EXPECT_EQ(editor.current_tile16_data().tile3_.id_, 179);
}

// Owns a real Tile16Editor on tile 0 whose quadrant palettes are 2,3,4,5.
class FocusedPaletteFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    rom_ = std::make_unique<Rom>();
    rom_->Expand(0x300000);
    const gfx::Tile16 initial_tile(gfx::TileInfo(1, 2, false, false, false),
                                   gfx::TileInfo(2, 3, false, true, false),
                                   gfx::TileInfo(3, 4, true, false, false),
                                   gfx::TileInfo(4, 5, false, false, true));
    ASSERT_TRUE(rom_->WriteTile16(0, zelda3::kTile16Ptr, initial_tile).ok());
    std::vector<gfx::SnesColor> colors;
    for (int i = 0; i < 256; ++i) {
      colors.emplace_back(static_cast<uint8_t>(i), static_cast<uint8_t>(i),
                          static_cast<uint8_t>(i));
    }
    colors[0].set_transparent(true);
    palette_ = gfx::SnesPalette(colors);
    std::vector<uint8_t> tile16_data(128 * 32, 0);
    blockset_ = std::make_unique<gfx::Tilemap>(
        gfx::CreateTilemap(nullptr, tile16_data, 128, 32, 16,
                           zelda3::kNumTile16Individual, palette_));
    current_gfx_.Create(128, 256, 8, std::vector<uint8_t>(128 * 256, 1));
    current_gfx_.SetPalette(palette_);
    blockset_bmp_.Create(128, 32, 8, tile16_data);
    blockset_bmp_.SetPalette(palette_);
    editor_ = std::make_unique<Tile16Editor>(rom_.get(), blockset_.get());
    ASSERT_TRUE(editor_->Initialize(blockset_bmp_, current_gfx_, types_).ok());
    editor_->set_palette(palette_);
  }
  void TearDown() override { gfx::Arena::Get().ClearTextureQueue(); }

  std::array<int, 4> Palettes() const {
    const auto& t = editor_->current_tile16_data();
    return {t.tile0_.palette_, t.tile1_.palette_, t.tile2_.palette_,
            t.tile3_.palette_};
  }

  std::unique_ptr<Rom> rom_;
  gfx::SnesPalette palette_;
  std::unique_ptr<gfx::Tilemap> blockset_;
  gfx::Bitmap current_gfx_;
  gfx::Bitmap blockset_bmp_;
  std::array<uint8_t, 0x200> types_{};
  std::unique_ptr<Tile16Editor> editor_;
};

TEST_F(FocusedPaletteFixture, PreviewNeverTouchesModelOrHistory) {
  FocusedQuadrantPalette focus;
  ASSERT_TRUE(focus.Focus(*editor_, 1));
  EXPECT_EQ(focus.saved_palette(), 3);
  ASSERT_TRUE(focus.SetPreview(6));
  EXPECT_TRUE(focus.dirty());
  EXPECT_EQ(focus.shown_palette(), 6);
  // Shared scope: every use of this Tile16 sees the override; nothing else.
  EXPECT_EQ(focus.OverrideFor(0, 1), std::optional<uint8_t>(6));
  EXPECT_FALSE(focus.OverrideFor(0, 0).has_value());
  EXPECT_FALSE(focus.OverrideFor(1, 1).has_value());
  EXPECT_EQ(Palettes(), (std::array<int, 4>{2, 3, 4, 5}));
  EXPECT_FALSE(editor_->has_pending_changes());
  focus.Revert();
  EXPECT_FALSE(focus.dirty());
  EXPECT_FALSE(focus.OverrideFor(0, 1).has_value());
  EXPECT_EQ(focus.shown_palette(), 3);
}

TEST_F(FocusedPaletteFixture, ApplyIsOneUndoStepAndKeepsBrushPalette) {
  editor_->set_current_palette(5);
  FocusedQuadrantPalette focus;
  ASSERT_TRUE(focus.Focus(*editor_, 2));
  ASSERT_TRUE(focus.SetPreview(7));
  ASSERT_TRUE(focus.Apply(*editor_).ok());
  EXPECT_EQ(Palettes(), (std::array<int, 4>{2, 3, 7, 5}));
  EXPECT_EQ(editor_->current_palette(), 5);  // selected color survives
  EXPECT_FALSE(focus.preview().has_value());
  EXPECT_EQ(focus.saved_palette(), 7);
  ASSERT_TRUE(editor_->Undo().ok());  // exactly one step restores it
  EXPECT_EQ(Palettes(), (std::array<int, 4>{2, 3, 4, 5}));
  focus.Sync(*editor_);  // follows the model after undo
  EXPECT_EQ(focus.saved_palette(), 4);
  EXPECT_FALSE(focus.dirty());
}

TEST_F(FocusedPaletteFixture, ApplyWithoutPreviewWritesNothing) {
  FocusedQuadrantPalette focus;
  EXPECT_FALSE(focus.Apply(*editor_).ok());  // not focused
  ASSERT_TRUE(focus.Focus(*editor_, 0));
  ASSERT_TRUE(focus.SetPreview(2));  // same as saved: no change
  EXPECT_FALSE(focus.dirty());
  EXPECT_TRUE(focus.Apply(*editor_).ok());
  EXPECT_FALSE(editor_->has_pending_changes());
}

TEST_F(FocusedPaletteFixture, NavigationDropsPreviewAndApplyRefuses) {
  FocusedQuadrantPalette focus;
  ASSERT_TRUE(focus.Focus(*editor_, 3));
  ASSERT_TRUE(focus.SetPreview(1));
  ASSERT_TRUE(editor_->SetCurrentTile(1).ok());
  // Apply must not write to the tile that happens to be current now.
  EXPECT_FALSE(focus.Apply(*editor_).ok());
  EXPECT_TRUE(focus.preview().has_value());
  focus.Sync(*editor_);  // the next frame clears it: no leaked preview
  EXPECT_FALSE(focus.active());
  EXPECT_FALSE(focus.OverrideFor(0, 3).has_value());
  EXPECT_FALSE(editor_->has_pending_changes());
}

TEST_F(FocusedPaletteFixture, StepWrapsAndRejectsOutOfRange) {
  FocusedQuadrantPalette focus;
  ASSERT_TRUE(focus.Focus(*editor_, 0));  // saved 2
  ASSERT_TRUE(focus.Step(-3));
  EXPECT_EQ(focus.shown_palette(), 7);  // 2-3 wraps to 7
  ASSERT_TRUE(focus.Step(1));
  EXPECT_EQ(focus.shown_palette(), 0);
  EXPECT_FALSE(focus.SetPreview(8));
  EXPECT_FALSE(focus.SetPreview(-1));
  EXPECT_FALSE(focus.Focus(*editor_, 4));  // bad quadrant clears
  EXPECT_FALSE(focus.active());
}

TEST(FocusedQuadrantPaletteTest, InactiveStateRejectsInput) {
  FocusedQuadrantPalette focus;
  EXPECT_FALSE(focus.Step(1));  // inactive
  EXPECT_FALSE(focus.SetPreview(1));
  EXPECT_EQ(FocusedQuadrantPalette::CountMapUses(
                std::vector<uint16_t>{5, 7, 5, 9, 5}, 5),
            3);
}

}  // namespace
}  // namespace yaze::editor
