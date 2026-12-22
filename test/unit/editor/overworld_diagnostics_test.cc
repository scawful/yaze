#include "app/editor/overworld/canvas/overworld_diagnostics_overlay.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/editor/core/undo_manager.h"
#include "app/editor/overworld/entity/entity_mutation_service.h"
#include "app/editor/overworld/entity/entity_workbench.h"
#include "app/editor/overworld/entity/sprite_placement_flag_cache.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/overworld_diagnostics_panel.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "test_utils/overworld_model_test_peer.h"
#include "zelda3/common.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/sprite/sprite_requirements.h"

#include <gtest/gtest.h>

namespace yaze::editor {
namespace {

gfx::Tile16 MakeUniformTile16(uint16_t t0, uint16_t t1, uint16_t t2,
                              uint16_t t3) {
  gfx::TileInfo q0(t0, 0, false, false, false);
  gfx::TileInfo q1(t1, 0, false, false, false);
  gfx::TileInfo q2(t2, 0, false, false, false);
  gfx::TileInfo q3(t3, 0, false, false, false);
  return gfx::Tile16(q0, q1, q2, q3);
}

void PaintNonBackdropTile8(std::vector<uint8_t>* buf, size_t slot_offset,
                           int local_ch, uint8_t value = 0x03) {
  const int tile_col = local_ch % 16;
  const int tile_row = local_ch / 16;
  for (int py = 0; py < 8; ++py) {
    const size_t row =
        slot_offset +
        static_cast<size_t>((tile_row * 8 + py) * 128 + tile_col * 8);
    for (int px = 0; px < 8; ++px) {
      (*buf)[row + static_cast<size_t>(px)] = value;
    }
  }
}

void SetTile8CollisionType(zelda3::Overworld* ow, Rom* rom, uint16_t ch,
                           uint8_t tt) {
  (*ow->mutable_all_tiles_types())[ch] = tt;
  if (rom != nullptr && rom->is_loaded()) {
    const size_t offset = ow->version_constants().kOverworldTilesType + ch;
    if (offset < rom->size()) {
      (*rom)[static_cast<int>(offset)] = tt;
    }
  }
}

class OverworldDiagnosticsFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    std::vector<uint8_t> rom_bytes(0x200000, 0);
    rom_bytes[zelda3::OverworldCustomASMHasBeenApplied] = 3;
    for (int map = 0; map < zelda3::kExpandedMapCount; ++map) {
      rom_bytes[zelda3::kOverworldMapParentIdExpanded + map] =
          static_cast<uint8_t>(map);
    }
    ASSERT_TRUE(rom_.LoadFromData(rom_bytes).ok());

    game_data_.graphics_buffer.assign(zelda3::kGfxSheetCount * 0x1000u, 0x02);

    overworld_ = std::make_unique<zelda3::Overworld>(&rom_);
    InitSyntheticOverworld(overworld_.get());
  }

  void InitSyntheticOverworld(zelda3::Overworld* ow) {
    zelda3::OverworldModelTestPeer::InitializeMapSlots(
        *ow, zelda3::kExpandedMapCount);
    auto& maps =
        const_cast<std::vector<zelda3::OverworldMap>&>(ow->overworld_maps());
    maps.clear();
    maps.reserve(zelda3::kExpandedMapCount);
    for (int i = 0; i < zelda3::kExpandedMapCount; ++i) {
      maps.emplace_back(i, &rom_, &game_data_);
      maps.back().SetAsSmallMap(i);
      maps.back().set_animated_gfx(0x5B);
      auto* slots = maps.back().mutable_static_graphics(0);
      slots[0] = 0x20;
      slots[1] = 0x21;
      slots[2] = 0x22;
      slots[3] = 0x23;
      slots[4] = 0x24;
      slots[5] = 0x25;
      slots[6] = 0x26;
      slots[7] = 0x5B;
      maps.back().mutable_current_graphics()->assign(0x10000, 0x02);
    }

    for (int w = 0; w < 3; ++w) {
      ow->GetMapTiles(w).assign(256, std::vector<uint16_t>(256, 0));
    }

    auto* tts = ow->mutable_all_tiles_types();
    tts->fill(0x00);
    std::fill_n(
        rom_.mutable_data() + ow->version_constants().kOverworldTilesType,
        tts->size(), 0x00);

    auto* tiles16 = ow->mutable_tiles16();
    tiles16->assign(64, MakeUniformTile16(0x001, 0x001, 0x001, 0x001));

    // Tile16 0: pure walkable 0x00 (chars 0x001 -> non-backdrop)
    // Tile16 1: pure solid cliff 0x01
    SetTile8CollisionType(ow, &rom_, 0x010, 0x01);
    (*tiles16)[1] = MakeUniformTile16(0x010, 0x010, 0x010, 0x010);

    // Tile16 2: vertical half cliff [W, S, W, S] (left edge matches grass!)
    (*tiles16)[2] = MakeUniformTile16(0x001, 0x010, 0x001, 0x010);

    // Tile16 3: top-walkable horizontal half cliff [W, W, S, S]
    (*tiles16)[3] = MakeUniformTile16(0x001, 0x001, 0x010, 0x010);

    zelda3::OverworldModelTestPeer::SetLoaded(*ow, true);
    ow->set_has_tail_map_expansion(true);
  }

  Rom rom_;
  zelda3::GameData game_data_;
  std::unique_ptr<zelda3::Overworld> overworld_;
};

TEST_F(OverworldDiagnosticsFixture,
       Seam001DetectsBorderWalkableSolidMismatchesAcrossAllEdges) {
  auto& lw = overworld_->GetMapTiles(0);
  // Map 0x00 east border at (31, 5) = walkable 0; Map 0x01 west border (0, 5)
  // = solid 1
  lw[32][5] = 1;
  // Map 0x00 south border at (7, 31) = walkable 0; Map 0x08 north border
  // (7, 0) = solid 1
  lw[7][32] = 1;

  // Map 0x00 east border at (31, 10) = Tile16 2 ([W, S, W, S]); Map 0x01
  // (0, 10) = solid 1 -> facing quadrants match (TR/BR=S meets TL/BL=S)!
  lw[31][10] = 2;
  lw[32][10] = 1;

  const auto report0 = AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x00);
  ASSERT_TRUE(report0.valid);
  EXPECT_EQ(report0.seam_count, 2);

  bool saw_east = false;
  bool saw_south = false;
  for (const auto& f : report0.findings) {
    if (f.rule != OverworldDiagnosticRule::kSeamMismatch) {
      continue;
    }
    EXPECT_EQ(f.code, "SEAM-001");
    EXPECT_EQ(f.severity, OverworldDiagnosticSeverity::kError);
    if (f.local_tile_x == 31 && f.local_tile_y == 5) {
      saw_east = true;
      EXPECT_EQ(f.sub_quad, OverworldDiagnosticSubQuad::kEastEdge);
      EXPECT_EQ(f.neighbor_map_id, 0x01);
      EXPECT_EQ(f.world_tile_x, 31);
      EXPECT_EQ(f.world_tile_y, 5);
    } else if (f.local_tile_x == 7 && f.local_tile_y == 31) {
      saw_south = true;
      EXPECT_EQ(f.sub_quad, OverworldDiagnosticSubQuad::kSouthEdge);
      EXPECT_EQ(f.neighbor_map_id, 0x08);
    }
  }
  EXPECT_TRUE(saw_east);
  EXPECT_TRUE(saw_south);

  // Verify symmetric West / North edges on neighbor maps 0x01 and 0x08.
  const auto report1 = AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x01);
  ASSERT_TRUE(report1.valid);
  ASSERT_EQ(report1.seam_count, 1);
  EXPECT_EQ(report1.findings[0].sub_quad,
            OverworldDiagnosticSubQuad::kWestEdge);
  EXPECT_EQ(report1.findings[0].local_tile_x, 0);
  EXPECT_EQ(report1.findings[0].local_tile_y, 5);
  EXPECT_EQ(report1.findings[0].world_tile_x, 32);

  const auto report8 = AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x08);
  ASSERT_TRUE(report8.valid);
  ASSERT_EQ(report8.seam_count, 1);
  EXPECT_EQ(report8.findings[0].sub_quad,
            OverworldDiagnosticSubQuad::kNorthEdge);
  EXPECT_EQ(report8.findings[0].local_tile_x, 7);
  EXPECT_EQ(report8.findings[0].local_tile_y, 0);
  EXPECT_EQ(report8.findings[0].world_tile_y, 32);

  // Special World disjoint vanilla slots ($80 vs $81 SmallArea) are ignored,
  // shared-parent Special areas ($88 <-> $89 LargeArea) and expanded slots
  // ($A0 <-> $A1) catch seam mismatches.
  auto& sw = overworld_->GetMapTiles(2);
  sw[32][4] = 1;  // $80(31,4) walkable vs $81(0,4) solid (SmallArea)
  overworld_->mutable_overworld_map(0x88)->SetAsLargeMap(0x88, 0);
  overworld_->mutable_overworld_map(0x89)->SetAsLargeMap(0x88, 1);
  sw[32][36] = 1;   // $88(31,4) walkable vs $89(0,4) solid (row 1 in SW)
  sw[32][132] = 1;  // $A0(31,4) walkable vs $A1(0,4) solid (row 4 in SW)
  const auto report80 =
      AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x80);
  EXPECT_EQ(report80.seam_count, 0);
  const auto report88 =
      AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x88);
  EXPECT_EQ(report88.seam_count, 1);
  const auto report_a0 =
      AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0xA0);
  EXPECT_EQ(report_a0.seam_count, 1);
}

TEST_F(OverworldDiagnosticsFixture,
       CliffTt001DetectsLeaksExemptsEntrancesAndCanopyAndLedges) {
  auto* tiles16 = overworld_->mutable_tiles16();

  // Tile16 10: unpinned 0x27 threshold mixed into solid cliff at TR (q=1)
  SetTile8CollisionType(overworld_.get(), &rom_, 0x018, 0x27);
  (*tiles16)[10] = MakeUniformTile16(0x010, 0x018, 0x010, 0x010);

  // Tile16 11: vanilla tree canopy [0x27, 0x27, S, S] with chars <= 0x005
  SetTile8CollisionType(overworld_.get(), &rom_, 0x002, 0x27);
  (*tiles16)[11] = MakeUniformTile16(0x002, 0x002, 0x010, 0x010);

  // Tile16 12: 3 solid + 1 walkable pinhole [S, S, 0x00, S] at BL (q=2)
  (*tiles16)[12] = MakeUniformTile16(0x010, 0x010, 0x001, 0x010);

  // Tile16 13: diagonal cliff/walk split [0x00, S, S, 0x00]
  (*tiles16)[13] = MakeUniformTile16(0x001, 0x010, 0x010, 0x001);

  // Tile16 14: stairs + solid [0x22, S, 0x00, S] (structural -> exempt)
  SetTile8CollisionType(overworld_.get(), &rom_, 0x022, 0x22);
  (*tiles16)[14] = MakeUniformTile16(0x022, 0x010, 0x001, 0x010);

  auto& lw = overworld_->GetMapTiles(0);
  lw[4][4] = 10;   // Unpinned 0x27 -> CLIFF-TT-001 Error
  lw[8][4] = 10;   // Will be pinned by an entrance -> exempt
  lw[12][4] = 10;  // Will be pinned by an exit below at (12, 5) -> exempt
  lw[16][4] = 11;  // Vanilla canopy -> exempt
  lw[5][8] = 12;   // Pinhole -> CLIFF-TT-001 Error
  lw[7][8] = 13;   // Diagonal -> CLIFF-TT-001 Error
  lw[9][8] = 14;   // Stairs -> exempt

  // Tile16 3 ([0x00, 0x00, S, S]) at (20, 4): row 3 above is grass 0x00 -> OK
  lw[20][4] = 3;
  // Tile16 3 ([0x00, 0x00, S, S]) at (22, 4): row 3 above is solid Tile16 1 ->
  // enclosed cliff $00 leak -> CLIFF-TT-001 Warning
  lw[22][3] = 1;
  lw[22][4] = 3;

  overworld_->mutable_entrances()->push_back(
      zelda3::OverworldEntrance(8 * 16, 4 * 16, 0x01, 0x00, 0, false));
  overworld_->mutable_exits()->push_back(zelda3::OverworldExit(
      0x10, 0x00, 0, 0, 0, 5 * 16, 12 * 16, 0, 0, 0, 0, 0, 0, false));

  OverworldDiagnosticOptions opts;
  opts.check_seams = false;
  opts.check_gfx_integrity = false;
  const auto report =
      AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x00, opts);
  ASSERT_TRUE(report.valid);
  EXPECT_EQ(report.cliff_count, 4);

  auto find_at = [&](int tx, int ty) -> const OverworldDiagnosticFinding* {
    for (const auto& f : report.findings) {
      if (f.local_tile_x == tx && f.local_tile_y == ty) {
        return &f;
      }
    }
    return nullptr;
  };

  ASSERT_NE(find_at(4, 4), nullptr);
  EXPECT_EQ(find_at(4, 4)->code, "CLIFF-TT-001");
  EXPECT_EQ(find_at(4, 4)->severity, OverworldDiagnosticSeverity::kError);
  EXPECT_EQ(find_at(4, 4)->sub_quad, OverworldDiagnosticSubQuad::kTopRight);
  EXPECT_EQ(find_at(4, 4)->tile_type, 0x27);

  EXPECT_EQ(find_at(8, 4), nullptr);
  EXPECT_EQ(find_at(12, 4), nullptr);
  EXPECT_EQ(find_at(16, 4), nullptr);
  EXPECT_EQ(find_at(9, 8), nullptr);
  EXPECT_EQ(find_at(20, 4), nullptr);

  ASSERT_NE(find_at(5, 8), nullptr);
  EXPECT_EQ(find_at(5, 8)->severity, OverworldDiagnosticSeverity::kError);
  EXPECT_EQ(find_at(5, 8)->sub_quad, OverworldDiagnosticSubQuad::kBottomLeft);

  ASSERT_NE(find_at(7, 8), nullptr);
  EXPECT_EQ(find_at(7, 8)->severity, OverworldDiagnosticSeverity::kError);

  ASSERT_NE(find_at(22, 4), nullptr);
  EXPECT_EQ(find_at(22, 4)->severity, OverworldDiagnosticSeverity::kWarning);
}

TEST_F(OverworldDiagnosticsFixture,
       GfxInt001DetectsSlot7AnimClobbersAndBlankNonPitAndUnclaimedQuads) {
  auto* tiles16 = overworld_->mutable_tiles16();
  auto* map0 = overworld_->mutable_overworld_map(0);
  ASSERT_NE(map0, nullptr);

  // Use static sheet 0x42 in Slot 7 while animated_gfx = 0x5B -> clobber!
  *map0->mutable_static_graphics(7) = 0x42;
  // Also make Tile8 0x055 in slot 1 (sheet 0x21) all-backdrop (0x00)
  std::fill(game_data_.graphics_buffer.begin() + 0x21 * 0x1000,
            game_data_.graphics_buffer.begin() + 0x22 * 0x1000, 0x00);
  std::fill(map0->mutable_current_graphics()->begin() + 1 * 0x1000,
            map0->mutable_current_graphics()->begin() + 2 * 0x1000, 0x00);
  // Paint sheet 0x21 local char 0x015 as solid so blank only triggers on 0x016
  PaintNonBackdropTile8(&game_data_.graphics_buffer, 0x21 * 0x1000, 0x15, 0x03);
  PaintNonBackdropTile8(map0->mutable_current_graphics(), 1 * 0x1000, 0x15,
                        0x03);

  // Mark sheet 0x8F in Slot 2 as unclaimed for Light World
  zelda3::GfxSheetWindowLayout win_layout;
  win_layout.window_base = 0x80;
  win_layout.window_count = 0x20;
  win_layout.world_count = 4;
  game_data_.gfx_sheet_window = win_layout;
  game_data_.window_unclaimed_sheets[0].fill(false);
  game_data_.window_unclaimed_sheets[0][0x8F - 0x80] = true;
  *map0->mutable_static_graphics(2) = 0x8F;

  // Tile16 20: Slot 7 $1C2 (clobbered by anim=0x5B over static sheet 0x42)
  (*tiles16)[20] = MakeUniformTile16(0x001, 0x1C2, 0x001, 0x001);
  // Tile16 21: all 4 quads blank non-pit Tile8 $056 (local $16 on blank sheet
  // $21, TT 0x00)
  (*tiles16)[21] = MakeUniformTile16(0x056, 0x056, 0x056, 0x056);
  // Tile16 22: blank Tile8 $057 on a $20 Pit tile -> exempt!
  SetTile8CollisionType(overworld_.get(), &rom_, 0x057, 0x20);
  (*tiles16)[22] = MakeUniformTile16(0x057, 0x057, 0x057, 0x057);
  // Tile16 23: references slot 2 (sheet 0x8F, unclaimed for Light World)
  (*tiles16)[23] = MakeUniformTile16(0x080, 0x001, 0x001, 0x001);
  // Tile16 24: out-of-range Tile8 0x250
  (*tiles16)[24] = MakeUniformTile16(0x250, 0x001, 0x001, 0x001);

  auto& lw = overworld_->GetMapTiles(0);
  lw[2][2] = 20;
  lw[3][2] = 21;
  lw[4][2] = 22;
  lw[5][2] = 23;
  lw[6][2] = 24;

  OverworldDiagnosticOptions opts;
  opts.check_seams = false;
  opts.check_cliff_leaks = false;
  const auto report =
      AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x00, opts);
  ASSERT_TRUE(report.valid);
  EXPECT_EQ(report.gfx_count, 4);

  auto find_at = [&](int tx, int ty) -> const OverworldDiagnosticFinding* {
    for (const auto& f : report.findings) {
      if (f.local_tile_x == tx && f.local_tile_y == ty) {
        return &f;
      }
    }
    return nullptr;
  };

  ASSERT_NE(find_at(2, 2), nullptr);
  EXPECT_EQ(find_at(2, 2)->code, "GFX-INT-001");
  EXPECT_EQ(find_at(2, 2)->severity, OverworldDiagnosticSeverity::kError);
  EXPECT_EQ(find_at(2, 2)->tile8_id, 0x1C2);

  ASSERT_NE(find_at(3, 2), nullptr);
  EXPECT_EQ(find_at(3, 2)->severity, OverworldDiagnosticSeverity::kError);

  EXPECT_EQ(find_at(4, 2), nullptr);  // $20 pit exempt

  ASSERT_NE(find_at(5, 2), nullptr);
  EXPECT_EQ(find_at(5, 2)->severity, OverworldDiagnosticSeverity::kError);
  EXPECT_EQ(find_at(5, 2)->gfx_sheet, 0x8F);

  ASSERT_NE(find_at(6, 2), nullptr);
  EXPECT_EQ(find_at(6, 2)->tile8_id, 0x250);

  // Also check unused $1C6 hole when Slot 7 sheet == 0x5B matches anim=0x5B.
  *map0->mutable_static_graphics(7) = 0x5B;
  (*tiles16)[25] = MakeUniformTile16(0x1C6, 0x001, 0x001, 0x001);
  (*tiles16)[26] = MakeUniformTile16(0x1C0, 0x001, 0x001, 0x001);
  lw[7][2] = 25;
  lw[8][2] = 26;
  const auto report_5b =
      AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x00, opts);
  bool saw_1c6 = false;
  bool saw_1c0 = false;
  for (const auto& f : report_5b.findings) {
    if (f.local_tile_x == 7 && f.local_tile_y == 2) {
      saw_1c6 = true;
    }
    if (f.local_tile_x == 8 && f.local_tile_y == 2) {
      saw_1c0 = true;
    }
  }
  EXPECT_TRUE(saw_1c6);
  EXPECT_FALSE(saw_1c0);
}

TEST_F(OverworldDiagnosticsFixture,
       OverlayIsOptInInvalidatesNeighborsAndDrawsZoomScaledMarkers) {
  OverworldDiagnosticsOverlay overlay;
  EXPECT_FALSE(overlay.visible());

  auto& lw = overworld_->GetMapTiles(0);
  lw[32][3] = 1;  // Seam mismatch on map 0x00 <-> 0x01

  const auto& cached0 = overlay.GetOrComputeReport(*overworld_, &rom_, 0x00);
  const auto& cached1 = overlay.GetOrComputeReport(*overworld_, &rom_, 0x01);
  const auto& cached18 = overlay.GetOrComputeReport(*overworld_, &rom_, 0x18);
  ASSERT_EQ(cached0.seam_count, 1);
  ASSERT_EQ(cached1.seam_count, 1);
  EXPECT_EQ(cached18.seam_count, 0);

  const uint64_t rev_before = overlay.revision();
  // Change tile so seam vanishes, then invalidate only map 0 and neighbors.
  lw[32][3] = 0;
  overlay.InvalidateMapAndNeighbors(0x00);
  EXPECT_GT(overlay.revision(), rev_before);
  EXPECT_EQ(overlay.GetOrComputeReport(*overworld_, &rom_, 0x00).seam_count, 0);
  EXPECT_EQ(overlay.GetOrComputeReport(*overworld_, &rom_, 0x01).seam_count, 0);

  // Re-introduce seam + highlight target, then verify ImGui draw output.
  lw[32][3] = 1;
  overlay.InvalidateMapAndNeighbors(0x00);
  overlay.set_highlighted_target({0x00, 31, 3, -1});

  ImGuiContext* ctx = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  gui::ThemeManager::Get().ApplyClassicYazeTheme();

  const OverworldCanvasLayout layout(OverworldCanvasLayoutMode::kSingleWorld);

  auto render_frame = [&](float scale, bool hovered) -> int {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(800, 600));
    ImGui::Begin("DiagCanvasHost");
    gui::CanvasRuntime rt;
    rt.draw_list = ImGui::GetWindowDrawList();
    rt.canvas_p0 = ImVec2(0, 0);
    rt.canvas_sz = ImVec2(800, 600);
    rt.scrolling = ImVec2(-200.0f * scale, 0.0f);
    rt.scale = scale;
    rt.hovered = hovered;
    const int vtx_before = rt.draw_list->VtxBuffer.Size;
    overlay.Draw(rt, layout, /*current_world=*/0, /*current_map_id=*/0x00,
                 *overworld_, &rom_);
    const int vtx_delta = rt.draw_list->VtxBuffer.Size - vtx_before;
    ImGui::End();
    ImGui::Render();
    return vtx_delta;
  };

  // Opt-in disabled -> 0 vertices drawn
  io.MousePos = ImVec2(-200.0f + 31.5f * 16.0f, 3.5f * 16.0f);
  EXPECT_EQ(render_frame(1.0f, true), 0);

  // Enabled -> draws markers & zoom-scaled badges + hover tooltip
  overlay.set_visible(true);
  const int vtx_1x = render_frame(1.0f, false);
  const int vtx_2x = render_frame(2.0f, false);
  EXPECT_GT(vtx_1x, 0);
  EXPECT_GT(vtx_2x, vtx_1x);  // Zoom >= 22px tile adds badge glyph text

  // Hovering directly over marked tile renders tooltip without crashing
  io.MousePos =
      ImVec2(-200.0f * 2.0f + 31.5f * 16.0f * 2.0f, 3.5f * 16.0f * 2.0f);
  EXPECT_GT(render_frame(2.0f, true), 0);

  ImGui::DestroyContext(ctx);
}

TEST_F(OverworldDiagnosticsFixture,
       PanelPoliciesFilteringScalingAndJumpToFindingWorkCleanly) {
  OverworldDiagnosticsPanel panel;
  EXPECT_EQ(panel.GetId(), OverworldPanelIds::kDiagnostics);
  EXPECT_EQ(panel.GetPresentationPolicy().role,
            WindowPresentationRole::kDiagnostic);
  EXPECT_EQ(panel.GetPresentationPolicy().host,
            "Overworld toolbar & Windows menu");

  ImGuiContext* ctx = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280.0f, 800.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  gui::ThemeManager::Get().ApplyClassicYazeTheme();

  {
    OverworldEditor editor(&rom_);
    EditorDependencies deps;
    deps.rom = &rom_;
    deps.game_data = &game_data_;
    editor.SetDependencies(deps);
    editor.SetGameData(&game_data_);
    editor.Initialize();
    InitSyntheticOverworld(&editor.overworld());

    auto* tiles16 = editor.overworld().mutable_tiles16();
    SetTile8CollisionType(&editor.overworld(), &rom_, 0x018, 0x27);
    (*tiles16)[10] = MakeUniformTile16(0x010, 0x018, 0x010, 0x010);

    auto& lw = editor.overworld().GetMapTiles(0);
    lw[32][6] = 1;   // SEAM-001 on Map 0x00 and 0x01
    lw[5][5] = 10;   // CLIFF-TT-001 on Map 0x00
    lw[37][5] = 10;  // CLIFF-TT-001 on Map 0x01
    editor.InvalidateDiagnosticsCache(-1);

    panel.set_scope(OverworldDiagnosticsScope::kCurrentMap);
    auto map0_findings = panel.CollectFilteredFindings(&editor);
    ASSERT_EQ(map0_findings.size(), 2u);

    panel.set_scope(OverworldDiagnosticsScope::kCurrentWorld);
    auto world_findings = panel.CollectFilteredFindings(&editor);
    EXPECT_EQ(world_findings.size(), 4u);

    panel.set_show_seam_rule(false);
    auto cliff_only = panel.CollectFilteredFindings(&editor);
    EXPECT_EQ(cliff_only.size(), 2u);
    for (const auto& f : cliff_only) {
      EXPECT_EQ(f.rule, OverworldDiagnosticRule::kCliffTileTypeLeak);
    }
    panel.set_show_seam_rule(true);
    panel.set_search_text("00A");
    auto hex_filtered = panel.CollectFilteredFindings(&editor);
    EXPECT_EQ(hex_filtered.size(), 2u);
    panel.set_search_text("01");
    auto map1_filtered = panel.CollectFilteredFindings(&editor);
    EXPECT_FALSE(map1_filtered.empty());
    panel.set_search_text("");

    // Jump & center on finding inside Map 0x01 updates map, scroll, & highlight
    const OverworldDiagnosticFinding* map1_finding = nullptr;
    for (const auto& f : world_findings) {
      if (f.map_id == 0x01 &&
          f.rule == OverworldDiagnosticRule::kCliffTileTypeLeak) {
        map1_finding = &f;
        break;
      }
    }
    ASSERT_NE(map1_finding, nullptr);
    panel.JumpToFinding(&editor, *map1_finding);
    EXPECT_EQ(editor.current_map_id(), 0x01);
    ASSERT_NE(editor.diagnostics_overlay(), nullptr);
    EXPECT_TRUE(editor.diagnostics_overlay()->highlighted_target().valid());
    EXPECT_EQ(editor.diagnostics_overlay()->highlighted_target().map_id, 0x01);
    EXPECT_EQ(editor.diagnostics_overlay()->highlighted_target().local_tile_x,
              5);
    EXPECT_EQ(editor.diagnostics_overlay()->highlighted_target().local_tile_y,
              5);

    // Verify panel draws cleanly without horizontal overflow across UI scales.
    for (float scale : {0.9f, 1.0f, 1.25f, 1.5f}) {
      SCOPED_TRACE(scale);
      ImGui::GetStyle().FontScaleMain = scale;
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(0, 0));
      ImGui::SetNextWindowSize(ImVec2(390.0f, 520.0f));
      bool open = true;
      ASSERT_TRUE(ImGui::Begin("DiagnosticsInspectorTest", &open));
      panel.DrawForEditor(&editor, &open);
      EXPECT_LE(ImGui::GetScrollMaxX(), 2.0f);
      ImGui::End();
      ImGui::Render();
    }
  }

  ContentRegistry::Context::SetEditorWindowContext("Overworld", nullptr);
  ImGui::DestroyContext(ctx);
}

TEST_F(OverworldDiagnosticsFixture,
       DetectsSpriteSheetMismatchAcrossPhasesAndReactsToLiveSpritesetEdit) {
  // SpriteBlockset 0x10 -> slot 3 raw 0x1C (global 0x8F, mismatch).
  // SpriteBlockset 0x11 -> slot 3 raw 0x52 (global 0xC5, match).
  rom_[zelda3::kSpriteBlocksetTablePc + 0x10 * 4 + 3] = 0x1C;
  rom_[zelda3::kSpriteBlocksetTablePc + 0x11 * 4 + 3] = 0x52;

  const char* kCatalogJson = R"json({
    "schema": "oracle.sprite_requirements.v1",
    "sprites": [
      {
        "id": "0x42",
        "name": "TestOverworldNpc",
        "kind": "static_sheet",
        "scope": "both",
        "slot": 3,
        "allowed_sheets": ["0xC5"]
      }
    ]
  })json";
  auto catalog_or = zelda3::SpriteRequirementsCatalog::ParseJson(kCatalogJson);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();

  overworld_->mutable_overworld_map(0x00)->set_sprite_graphics(1, 0x10);
  zelda3::Sprite sprite(0x42, 6, 8, 0, 0);
  sprite.SetOverworldArea(0x00, 6, 8);
  sprite.x_ = 6 * 16;
  sprite.y_ = 8 * 16;
  overworld_->mutable_sprites(1)->push_back(sprite);

  OverworldDiagnosticOptions opts;
  opts.check_seams = false;
  opts.check_cliff_leaks = false;
  opts.check_gfx_integrity = false;
  opts.check_sprite_gfx = true;
  opts.sprite_requirements = &(*catalog_or);

  const auto report =
      AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x00, opts);
  ASSERT_TRUE(report.valid);
  EXPECT_EQ(report.sprite_gfx_count, 1);
  EXPECT_EQ(report.warning_count, 1);
  ASSERT_EQ(report.findings.size(), 1u);
  const auto& f = report.findings[0];
  EXPECT_EQ(f.rule, OverworldDiagnosticRule::kSpriteSheetMismatch);
  EXPECT_EQ(f.severity, OverworldDiagnosticSeverity::kWarning);
  EXPECT_EQ(f.code, "SPR-GFX-001");
  EXPECT_EQ(f.sprite_id, 0x42);
  EXPECT_EQ(f.sprite_phase, 1);
  EXPECT_EQ(f.local_tile_x, 6);
  EXPECT_EQ(f.local_tile_y, 8);
  EXPECT_EQ(f.gfx_slot, 3);
  EXPECT_EQ(f.gfx_sheet, 0x8F);

  // Live in-memory spriteset change clears SPR-GFX-001 without saving to ROM.
  overworld_->mutable_overworld_map(0x00)->set_sprite_graphics(1, 0x11);
  const auto cleared =
      AnalyzeOverworldMapDiagnostics(*overworld_, &rom_, 0x00, opts);
  ASSERT_TRUE(cleared.valid);
  EXPECT_EQ(cleared.sprite_gfx_count, 0);
  EXPECT_TRUE(cleared.findings.empty());
}

TEST_F(OverworldDiagnosticsFixture, OverlayAndPanelFilterSpriteGfxRule) {
  OverworldDiagnosticFinding spr_finding;
  spr_finding.rule = OverworldDiagnosticRule::kSpriteSheetMismatch;
  spr_finding.severity = OverworldDiagnosticSeverity::kWarning;
  spr_finding.code = "SPR-GFX-001";
  spr_finding.map_id = 0x02;
  spr_finding.sprite_id = 0x42;
  spr_finding.sprite_phase = 1;
  spr_finding.summary = "Sprite $42 TestNpc missing sheet (Pendants)";

  OverworldDiagnosticFinding seam_finding;
  seam_finding.rule = OverworldDiagnosticRule::kSeamMismatch;
  seam_finding.severity = OverworldDiagnosticSeverity::kError;
  seam_finding.code = "SEAM-001";
  seam_finding.map_id = 0x02;

  OverworldDiagnosticsOverlay overlay;
  EXPECT_TRUE(overlay.MatchesOverlayFilter(spr_finding));
  overlay.set_show_sprite_gfx_rule(false);
  EXPECT_FALSE(overlay.MatchesOverlayFilter(spr_finding));
  EXPECT_TRUE(overlay.MatchesOverlayFilter(seam_finding));
  overlay.set_show_sprite_gfx_rule(true);
  overlay.set_errors_only(true);
  EXPECT_FALSE(overlay.MatchesOverlayFilter(spr_finding));
  EXPECT_TRUE(overlay.MatchesOverlayFilter(seam_finding));

  OverworldDiagnosticsPanel panel;
  EXPECT_TRUE(panel.MatchesFilter(spr_finding));
  panel.set_show_sprite_gfx_rule(false);
  EXPECT_FALSE(panel.MatchesFilter(spr_finding));
  EXPECT_TRUE(panel.MatchesFilter(seam_finding));
  panel.set_show_sprite_gfx_rule(true);

  // Search box matches sprite hex ID cleanly.
  panel.set_search_text("42");
  EXPECT_TRUE(panel.MatchesFilter(spr_finding));
  panel.set_search_text("99");
  EXPECT_FALSE(panel.MatchesFilter(spr_finding));
}

TEST_F(OverworldDiagnosticsFixture,
       InsertSpriteAtEmitsNonBlockingSprGfxWarningAndPreservesUndoRedo) {
  rom_[zelda3::kSpriteBlocksetTablePc + 0x10 * 4 + 3] = 0x1C;
  const char* kCatalogJson = R"json({
    "schema": "oracle.sprite_requirements.v1",
    "sprites": [
      {
        "id": "0x42",
        "name": "TestOverworldNpc",
        "kind": "static_sheet",
        "scope": "both",
        "slot": 3,
        "allowed_sheets": ["0xC5"]
      }
    ]
  })json";
  auto catalog_or = zelda3::SpriteRequirementsCatalog::ParseJson(kCatalogJson);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();

  overworld_->mutable_overworld_map(0x00)->set_sprite_graphics(1, 0x10);
  UndoManager history;
  EntityMutationService service(*overworld_, &history);
  service.set_sprite_requirements(&(*catalog_or));

  const auto res =
      service.InsertSpriteAt(ImVec2(96.0f, 128.0f), 0x00, /*phase=*/1, 0x42);
  ASSERT_TRUE(res.ok()) << res.status;
  ASSERT_NE(res.entity, nullptr);
  EXPECT_TRUE(res.has_warning());
  EXPECT_EQ(res.warning_code, "SPR-GFX-001");
  EXPECT_NE(res.warning_message.find("SPR-GFX-001"), std::string::npos);

  ASSERT_EQ(overworld_->sprites(1).size(), 1u);
  EXPECT_FALSE(overworld_->sprites(1)[0].deleted());

  // Undo marks the inserted sprite deleted; Redo restores it identically.
  ASSERT_TRUE(history.CanUndo());
  ASSERT_TRUE(history.Undo().ok());
  EXPECT_TRUE(overworld_->sprites(1)[0].deleted());

  ASSERT_TRUE(history.CanRedo());
  ASSERT_TRUE(history.Redo().ok());
  EXPECT_FALSE(overworld_->sprites(1)[0].deleted());
  EXPECT_EQ(overworld_->sprites(1)[0].id(), 0x42);
}

// Replacement roster regression: the outgoing occurrence (and only it) leaves
// the prospective roster before the candidate is evaluated. Oracle's EonOwl
// override (map $40, spriteset $18, owl present -> slot 0 = $B5) is the
// roster-dependent rule exercised here.
class OverworldSpriteReplacementFixture : public OverworldDiagnosticsFixture {
 protected:
  static constexpr int kMap = 0x40;
  static constexpr int kPhase = 1;
  static constexpr uint8_t kOwl = 0x0A;
  static constexpr uint8_t kNeedsOwlSheet = 0x43;
  static constexpr uint8_t kBystander = 0x44;
  // Needs the base slot-0 sheet, which the EonOwl override replaces.
  static constexpr uint8_t kNeedsBaseSheet = 0x45;

  void SetUp() override {
    OverworldDiagnosticsFixture::SetUp();
    const char* kCatalogJson = R"json({
      "schema": "oracle.sprite_requirements.v1",
      "sprites": [
        {
          "id": "0x43",
          "name": "NeedsOwlSheet",
          "kind": "static_sheet",
          "scope": "both",
          "slot": 0,
          "allowed_sheets": ["0xB5"]
        },
        {
          "id": "0x45",
          "name": "NeedsBaseSheet",
          "kind": "static_sheet",
          "scope": "both",
          "slot": 0,
          "allowed_sheets": ["0x00"]
        }
      ]
    })json";
    auto catalog_or =
        zelda3::SpriteRequirementsCatalog::ParseJson(kCatalogJson);
    ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();
    catalog_ = std::make_unique<zelda3::SpriteRequirementsCatalog>(
        std::move(*catalog_or));
    overworld_->mutable_overworld_map(kMap)->set_sprite_graphics(kPhase, 0x18);
    service_ = std::make_unique<EntityMutationService>(*overworld_, &history_);
    service_->set_sprite_requirements(catalog_.get());
  }

  void AddSprite(int phase, int map_id, uint8_t id, int x, int y) {
    overworld_->mutable_sprites(phase)->emplace_back(
        std::vector<uint8_t>{}, static_cast<uint8_t>(map_id), id,
        static_cast<uint8_t>(x / 16), static_cast<uint8_t>(y / 16), x, y);
  }

  const zelda3::Sprite* Live(int phase, size_t index) {
    return &(*overworld_->mutable_sprites(phase))[index];
  }

  std::optional<zelda3::SpriteLoadStatus> Status(
      uint8_t candidate, const zelda3::Sprite* outgoing = nullptr) {
    const auto eval =
        service_->EvaluateSpritePlacement(kMap, kPhase, candidate, outgoing);
    if (!eval.has_value()) {
      return std::nullopt;
    }
    return eval->status;
  }

  UndoManager history_;
  std::unique_ptr<zelda3::SpriteRequirementsCatalog> catalog_;
  std::unique_ptr<EntityMutationService> service_;
};

TEST_F(OverworldSpriteReplacementFixture,
       ReplacingSoleOverrideProviderRemovesItsContribution) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kBystander, 96, 96);

  // Append: the owl is present, so the Oracle override loads $B5 in slot 0.
  EXPECT_EQ(Status(kNeedsOwlSheet), zelda3::SpriteLoadStatus::kSatisfied);
  // Replace the only owl: the override is gone with it, so the candidate that
  // relied on it is now blocked. The old code kept the owl in the roster.
  EXPECT_EQ(Status(kNeedsOwlSheet, Live(kPhase, 0)),
            zelda3::SpriteLoadStatus::kMissingSheet);
  const auto warning = service_->FormatSpritePlacementWarning(
      kMap, kPhase, kNeedsOwlSheet, Live(kPhase, 0));
  EXPECT_NE(warning.find("SPR-GFX-001"), std::string::npos);
  EXPECT_TRUE(
      service_->FormatSpritePlacementWarning(kMap, kPhase, kNeedsOwlSheet)
          .empty());
}

TEST_F(OverworldSpriteReplacementFixture,
       ReplacementKeepsDuplicateOccurrencesElsewhere) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kOwl, 64, 16);
  AddSprite(kPhase, kMap, kBystander, 96, 96);

  // Either owl can be replaced; the other still supplies the override.
  EXPECT_EQ(Status(kNeedsOwlSheet, Live(kPhase, 0)),
            zelda3::SpriteLoadStatus::kSatisfied);
  EXPECT_EQ(Status(kNeedsOwlSheet, Live(kPhase, 1)),
            zelda3::SpriteLoadStatus::kSatisfied);
}

TEST_F(OverworldSpriteReplacementFixture,
       ReplacingOtherActorOrDeletedOwlRespectsRoster) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kBystander, 96, 96);

  // Removing a bystander never touches the owl's override.
  EXPECT_EQ(Status(kNeedsOwlSheet, Live(kPhase, 1)),
            zelda3::SpriteLoadStatus::kSatisfied);
  // A deleted owl never counts, whether or not it is the outgoing sprite.
  (*overworld_->mutable_sprites(kPhase))[0].set_deleted(true);
  EXPECT_EQ(Status(kNeedsOwlSheet), zelda3::SpriteLoadStatus::kMissingSheet);
}

TEST_F(OverworldSpriteReplacementFixture,
       AppendStaysBlockedAndOtherPhaseOwlsDoNotCount) {
  AddSprite(kPhase, kMap, kBystander, 96, 96);
  // An owl in another phase or on another map is not on this roster.
  AddSprite(0, kMap, kOwl, 16, 16);
  AddSprite(kPhase, 0x41, kOwl, 16, 16);

  EXPECT_EQ(Status(kNeedsOwlSheet), zelda3::SpriteLoadStatus::kMissingSheet);
  EXPECT_FALSE(
      service_->FormatSpritePlacementWarning(kMap, kPhase, kNeedsOwlSheet)
          .empty());
}

// The conflict direction: the owl is the actor that breaks 0x45 (it swaps
// slot 0 to $B5). Replacing the SOLE owl clears the conflict; replacing one of
// two owls does not; appending never removes anything.
TEST_F(OverworldSpriteReplacementFixture,
       ConflictClearedByReplacingSoleConflictingActor) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kNeedsBaseSheet, 96, 96);

  // Append (and the sprite's own occurrence as seen by the canvas flag): the
  // owl is on the roster, so the base sheet is gone.
  EXPECT_EQ(Status(kNeedsBaseSheet), zelda3::SpriteLoadStatus::kMissingSheet);
  EXPECT_EQ(Status(kNeedsBaseSheet, Live(kPhase, 1)),
            zelda3::SpriteLoadStatus::kMissingSheet);
  // Replace the only owl with the same actor type: no owl remains.
  EXPECT_EQ(Status(kNeedsBaseSheet, Live(kPhase, 0)),
            zelda3::SpriteLoadStatus::kSatisfied);
  EXPECT_TRUE(service_
                  ->FormatSpritePlacementWarning(kMap, kPhase, kNeedsBaseSheet,
                                                 Live(kPhase, 0))
                  .empty());
  const auto replace =
      service_->BuildSpritePickerModel(kMap, kPhase, Live(kPhase, 0));
  EXPECT_EQ(replace.assessments[kNeedsBaseSheet].cls,
            SpritePlacementClass::kPlaceable);
  const auto append = service_->BuildSpritePickerModel(kMap, kPhase);
  EXPECT_EQ(append.assessments[kNeedsBaseSheet].cls,
            SpritePlacementClass::kIncompatible);
}

TEST_F(OverworldSpriteReplacementFixture,
       ConflictRetainedWhenDuplicateConflictingActorRemains) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kOwl, 64, 16);
  AddSprite(kPhase, kMap, kNeedsBaseSheet, 96, 96);

  // Removing either owl leaves the other, so the conflict stays.
  EXPECT_EQ(Status(kNeedsBaseSheet, Live(kPhase, 0)),
            zelda3::SpriteLoadStatus::kMissingSheet);
  EXPECT_EQ(Status(kNeedsBaseSheet, Live(kPhase, 1)),
            zelda3::SpriteLoadStatus::kMissingSheet);
  EXPECT_FALSE(service_
                   ->FormatSpritePlacementWarning(kMap, kPhase, kNeedsBaseSheet,
                                                  Live(kPhase, 0))
                   .empty());
  EXPECT_EQ(service_->BuildSpritePickerModel(kMap, kPhase, Live(kPhase, 0))
                .assessments[kNeedsBaseSheet]
                .cls,
            SpritePlacementClass::kIncompatible);
  // Once the second owl is deleted too, replacing the last one clears it.
  (*overworld_->mutable_sprites(kPhase))[1].set_deleted(true);
  EXPECT_EQ(Status(kNeedsBaseSheet, Live(kPhase, 0)),
            zelda3::SpriteLoadStatus::kSatisfied);
}

TEST_F(OverworldSpriteReplacementFixture,
       PickerModelClassifiesHereIncompatibleAndUnknown) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kBystander, 96, 96);
  AddSprite(kPhase, kMap, kBystander, 112, 96);

  const auto append = service_->BuildSpritePickerModel(kMap, kPhase);
  ASSERT_TRUE(append.valid);
  ASSERT_EQ(append.assessments.size(), 256u);
  EXPECT_EQ(append.assessments[kNeedsOwlSheet].cls,
            SpritePlacementClass::kPlaceable);
  // Only the project catalog entry has a rule; everything else is unknown.
  EXPECT_EQ(append.assessments[0x01].cls, SpritePlacementClass::kUnknown);
  EXPECT_FALSE(append.assessments[0x01].reason.empty());
  EXPECT_EQ(
      append.placeable_count + append.incompatible_count + append.unknown_count,
      256);
  ASSERT_EQ(append.here.size(), 2u);
  EXPECT_EQ(append.here[0].id, kOwl);
  EXPECT_EQ(append.here[0].count, 1);
  EXPECT_EQ(append.here[1].id, kBystander);
  EXPECT_EQ(append.here[1].count, 2);
  EXPECT_EQ(append.here[1].first_x, 96);

  // Replacing the owl flips the candidate to incompatible with a reason.
  const auto replace =
      service_->BuildSpritePickerModel(kMap, kPhase, Live(kPhase, 0));
  EXPECT_EQ(replace.assessments[kNeedsOwlSheet].cls,
            SpritePlacementClass::kIncompatible);
  EXPECT_NE(replace.assessments[kNeedsOwlSheet].reason.find("$B5"),
            std::string::npos);
  // Removing the owl is a simultaneous loss and gain: $43 (needs the owl's
  // $B5) becomes incompatible while $45 (needs base $00, which the owl
  // override replaced) becomes placeable. The totals therefore stay equal;
  // the per-id flips are the real contract.
  EXPECT_EQ(append.assessments[kNeedsBaseSheet].cls,
            SpritePlacementClass::kIncompatible);
  EXPECT_EQ(replace.assessments[kNeedsBaseSheet].cls,
            SpritePlacementClass::kPlaceable);
  EXPECT_EQ(append.incompatible_count, 1);
  EXPECT_EQ(replace.incompatible_count, 1);
  EXPECT_EQ(append.placeable_count, 1);
  EXPECT_EQ(replace.placeable_count, 1);
  EXPECT_EQ(append.unknown_count, 254);
  EXPECT_EQ(replace.unknown_count, 254);

  // Out-of-range phase yields an empty, invalid model instead of garbage.
  EXPECT_FALSE(service_->BuildSpritePickerModel(kMap, 3).valid);
}

// Canvas-outline cache (OverworldEditor::IsSpritePlacementInvalid): the same
// invalidation rules, driven through the service the editor uses.
class OverworldSpriteFlagCacheFixture
    : public OverworldSpriteReplacementFixture {
 protected:
  bool Flag(size_t index, int phase = kPhase) {
    auto* roster = overworld_->mutable_sprites(phase);
    cache_.Refresh(phase, *roster, epoch_);
    return cache_.Flag(
        phase, (*roster)[index],
        [this](int map_id, int p) {
          return service_->ResolveSpriteParent(map_id, p);
        },
        [this, phase](const zelda3::Sprite& s) {
          return ClassifySpritePlacement(service_->EvaluateSpritePlacement(
                     s.map_id(), phase, s.id(), &s)) ==
                 SpritePlacementClass::kIncompatible;
        });
  }

  SpritePlacementFlagCache cache_;
  uint64_t epoch_ = 1;
};

TEST_F(OverworldSpriteFlagCacheFixture, RosterEditsInvalidateFlag) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kNeedsBaseSheet, 96, 96);
  EXPECT_TRUE(Flag(1));  // Owl override replaces the sheet it needs.
  EXPECT_TRUE(Flag(1));
  EXPECT_EQ(cache_.evaluation_count(), 1u);  // Second call was a hit.

  (*overworld_->mutable_sprites(kPhase))[0].set_deleted(true);
  ++epoch_;
  EXPECT_FALSE(Flag(1));  // Sole provider gone -> flag clears.

  (*overworld_->mutable_sprites(kPhase))[0].set_deleted(false);
  ++epoch_;
  EXPECT_TRUE(Flag(1));  // Restored -> flag returns.

  // A replacement of the owl by a bystander (same size, new epoch).
  (*overworld_->mutable_sprites(kPhase))[0].set_id(kBystander);
  ++epoch_;
  EXPECT_FALSE(Flag(1));
}

TEST_F(OverworldSpriteFlagCacheFixture,
       ParentGraphicsChangeInvalidatesWithoutNewEpoch) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kNeedsBaseSheet, 96, 96);
  ASSERT_TRUE(Flag(1));
  // Parent's sprite graphics leave the EonOwl spriteset ($18): override off.
  overworld_->mutable_overworld_map(kMap)->set_sprite_graphics(kPhase, 0x10);
  EXPECT_FALSE(Flag(1));  // Same epoch, same storage: still re-evaluated.
  overworld_->mutable_overworld_map(kMap)->set_sprite_graphics(kPhase, 0x18);
  EXPECT_TRUE(Flag(1));
}

TEST_F(OverworldSpriteFlagCacheFixture, PhasesAreIndependent) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kNeedsBaseSheet, 96, 96);
  AddSprite(2, kMap, kNeedsBaseSheet, 96, 96);  // No owl in phase 2.
  overworld_->mutable_overworld_map(kMap)->set_sprite_graphics(2, 0x18);
  EXPECT_TRUE(Flag(1, kPhase));
  EXPECT_FALSE(Flag(0, 2));
  EXPECT_TRUE(Flag(1, kPhase));
}

TEST_F(OverworldSpriteFlagCacheFixture, ReusedAddressDoesNotInheritOldFlag) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kNeedsBaseSheet, 96, 96);
  ASSERT_TRUE(Flag(1));
  ASSERT_FALSE(Flag(0));  // Owl itself, cached at &roster[0].
  // Erase the owl: the base-sheet sprite shifts into the old owl slot, and
  // capacity is unchanged so the storage pointer is reused.
  auto* roster = overworld_->mutable_sprites(kPhase);
  const zelda3::Sprite* old_slot0 = &(*roster)[0];
  roster->erase(roster->begin());
  ASSERT_EQ(&(*roster)[0], old_slot0);
  EXPECT_FALSE(Flag(0));  // No owl any more; must not reuse stale entries.
  // Put an owl back at the same address via insert at front.
  roster->insert(roster->begin(), zelda3::Sprite(std::vector<uint8_t>{}, kMap,
                                                 kOwl, 1, 1, 16, 16));
  EXPECT_TRUE(Flag(1));
}

TEST_F(OverworldSpriteFlagCacheFixture,
       RosterIsHashedOncePerFrameNotPerSprite) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  for (int i = 0; i < 200; ++i) {
    AddSprite(kPhase, kMap, kNeedsBaseSheet, 16 + (i % 40) * 16, 96);
  }
  const size_t n = overworld_->mutable_sprites(kPhase)->size();
  for (size_t pass = 0; pass < 2; ++pass) {
    for (size_t i = 0; i < n; ++i) {
      Flag(i);
    }
  }
  // Flag() refreshes only when needed: one hash, one evaluation per sprite.
  EXPECT_EQ(cache_.refresh_count(), 1u);
  EXPECT_EQ(cache_.evaluation_count(), n);
}

TEST_F(OverworldSpriteFlagCacheFixture, OutlineAgreesWithPickerModel) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kNeedsBaseSheet, 96, 96);
  AddSprite(kPhase, kMap, kBystander, 112, 96);
  for (const bool owl_alive : {true, false}) {
    (*overworld_->mutable_sprites(kPhase))[0].set_deleted(!owl_alive);
    ++epoch_;
    for (size_t i = 0; i < 3; ++i) {
      const auto* sprite = Live(kPhase, i);
      if (sprite->deleted()) {
        EXPECT_FALSE(Flag(i));
        continue;
      }
      const auto model = service_->BuildSpritePickerModel(kMap, kPhase, sprite);
      ASSERT_TRUE(model.valid);
      EXPECT_EQ(Flag(i), model.assessments[sprite->id()].cls ==
                             SpritePlacementClass::kIncompatible)
          << "sprite index " << i << " owl_alive=" << owl_alive;
    }
  }
}

TEST_F(OverworldSpriteFlagCacheFixture,
       BlocksetRowEditInvalidatesWithoutIndexChange) {
  // No owl: $45 needs the base slot-0 sheet, which a zero row provides.
  AddSprite(kPhase, kMap, kNeedsBaseSheet, 96, 96);
  ASSERT_FALSE(Flag(0));
  const size_t row = zelda3::kSpriteBlocksetTablePc + 0x18 * 4;
  const uint8_t original = rom_.mutable_data()[row];
  // Same spr_gfx index ($18), same epoch, same roster: only the graphics set
  // behind the index changes (slot 0 now loads a non-base sheet).
  rom_.mutable_data()[row] = 0x01;
  EXPECT_TRUE(Flag(0));
  rom_.mutable_data()[row] = original;
  EXPECT_FALSE(Flag(0));
}

TEST_F(OverworldSpriteFlagCacheFixture,
       ClickReplaceUndoRedoKeepOutlineAndPickerInAgreement) {
  AddSprite(kPhase, kMap, kOwl, 16, 16);
  AddSprite(kPhase, kMap, kNeedsBaseSheet, 96, 96);
  auto* roster = overworld_->mutable_sprites(kPhase);
  const zelda3::Sprite before = (*roster)[1];
  const auto agree = [&](size_t i) {
    const auto* sprite = Live(kPhase, i);
    const auto model = service_->BuildSpritePickerModel(kMap, kPhase, sprite);
    EXPECT_EQ(Flag(i), model.assessments[sprite->id()].cls ==
                           SpritePlacementClass::kIncompatible);
    return Flag(i);
  };
  EXPECT_TRUE(agree(1));
  // What the picker click commits (id swap on a copy, then the record is
  // replaced); Undo/Redo restore the whole record the same way.
  zelda3::Sprite draft = before;
  draft.set_id(kBystander);
  draft.UpdateMapProperties(draft.map_id(), nullptr);
  ++epoch_;
  (*roster)[1] = draft;  // click replace
  EXPECT_FALSE(agree(1));
  (*roster)[1] = before;  // undo
  ++epoch_;
  EXPECT_TRUE(agree(1));
  (*roster)[1] = draft;  // redo
  ++epoch_;
  EXPECT_FALSE(agree(1));
  // Same-frame undo (no epoch bump): per-entry id check still catches it.
  (*roster)[1] = before;
  EXPECT_TRUE(agree(1));
}

TEST(SpriteThumbnailKeysTest, StaleOnMapGraphicsPaletteChangeOnly) {
  SpriteThumbnailKeys keys;
  std::vector<uint8_t> gfx(64, 3);
  std::vector<uint16_t> pal(4, 7);
  int palette_calls = 0;
  const auto words = [&] {
    ++palette_calls;
    return pal;
  };
  const uint64_t a = keys.ContextKey(0x40, 1, gfx, words);
  keys.Mark(5, a);
  EXPECT_TRUE(keys.IsCurrent(5, a));
  // Same frame and map: memoized, palette not re-read.
  EXPECT_EQ(keys.ContextKey(0x40, 1, gfx, words), a);
  EXPECT_EQ(palette_calls, 1);
  // Map change.
  const uint64_t b = keys.ContextKey(0x41, 1, gfx, words);
  EXPECT_NE(a, b);
  EXPECT_FALSE(keys.IsCurrent(5, b));
  // Graphics change on the same map in a later frame.
  gfx[10] = 9;
  const uint64_t c = keys.ContextKey(0x40, 2, gfx, words);
  EXPECT_NE(a, c);
  EXPECT_FALSE(keys.IsCurrent(5, c));
  // Palette change.
  pal[0] = 8;
  const uint64_t d = keys.ContextKey(0x40, 3, gfx, words);
  EXPECT_NE(c, d);
  // Unchanged inputs in a later frame stay current.
  keys.Mark(5, d);
  EXPECT_EQ(keys.ContextKey(0x40, 4, gfx, words), d);
  EXPECT_TRUE(keys.IsCurrent(5, d));
}

TEST(SpriteThumbnailLayoutTest, VanillaProjectsKeepNullLayoutForEveryId) {
  for (int id : {0x2C, 0x39, 0x88, 0xB1}) {
    const auto c = ChooseSpriteThumbLayout(id, false, "Oracle of Secrets");
    EXPECT_EQ(c.source, SpriteThumbSource::kVanilla);
    EXPECT_EQ(c.layout, nullptr);
  }
}

TEST(SpriteThumbnailLayoutTest, OracleOverridesUseExistingRegistryLayouts) {
  for (int id : {0x88, 0xB1}) {
    const auto c = ChooseSpriteThumbLayout(id, true, "Oracle of Secrets");
    EXPECT_EQ(c.source, SpriteThumbSource::kOverride);
    ASSERT_NE(c.layout, nullptr);
    EXPECT_EQ(c.layout, zelda3::SpriteOamRegistry::GetPreviewOverride(
                            static_cast<uint8_t>(id), "Oracle of Secrets"));
  }
}

TEST(SpriteThumbnailLayoutTest, ZoraBabyIsDungeonOnlyInOverworld) {
  const auto c = ChooseSpriteThumbLayout(0x39, true, "Oracle of Secrets");
  EXPECT_EQ(c.source, SpriteThumbSource::kVanilla);
  EXPECT_EQ(c.layout, nullptr);
}

TEST(SpriteThumbnailLayoutTest, OracleGoriyaIsNotLumberjack) {
  const auto c = ChooseSpriteThumbLayout(0x2C, true, "Oracle of Secrets");
  EXPECT_EQ(c.source, SpriteThumbSource::kOverride);
  ASSERT_NE(c.layout, nullptr);
  EXPECT_NE(std::string_view(c.layout->name).find("Goriya"),
            std::string_view::npos);
}

TEST(SpriteThumbnailLayoutTest, OverrideWithoutArtIsNotOkPreview) {
  const auto c = ChooseSpriteThumbLayout(0x88, true, "Oracle of Secrets");
  ASSERT_NE(c.layout, nullptr);
  zelda3::Sprite sprite;
  sprite.set_id(0x88);
  std::vector<uint8_t> gfx(0x10000, 1);
  const auto image = zelda3::RenderSpritePreview(sprite, gfx, c.layout, {});
  EXPECT_NE(image.status, zelda3::SpritePreviewStatus::kOk);
}

}  // namespace
}  // namespace yaze::editor
