#include "app/editor/overworld/entity/exit_door_draw.h"
#include "zelda3/overworld/overworld_door_catalog.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "app/editor/core/undo_manager.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/entity/entity.h"
#include "app/editor/overworld/entity/entity_mutation_service.h"
#include "app/editor/overworld/entity/overworld_entity_renderer.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gui/canvas/canvas.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unit/zelda3/overworld_allocation_test_rom.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {
namespace {

TEST(OverworldEntranceDoorTest,
     DrawNudgeOnlyChangesTheDoorAndFitsTheWholeFootprint) {
  OverworldExit row;
  row.map_id_ = 1;
  row.room_id_ = 73;
  row.x_camera_ = 88;
  row.y_camera_ = 134;
  row.x_player_ = 184;
  row.y_player_ = 272;
  row.deleted_ = false;
  for (const auto style :
       {ExitDoorOverlayStyle::kWooden, ExitDoorOverlayStyle::kBombable,
        ExitDoorOverlayStyle::kSanctuary, ExitDoorOverlayStyle::kPalace}) {
    EncodeExitDoorOverlay(style, 6, 7, &row.door_type_1_, &row.door_type_2_);
    const int last_y = DecodeExitDoorOverlay(row).height_px == 32 ? 30 : 31;
    auto next = editor::PlanExitDoorDraw(row, 30, last_y, 31, 31);
    ASSERT_TRUE(next.ok()) << next.status();
    EXPECT_EQ(DecodeExitDoorOverlay(*next).style, style);
    EXPECT_EQ(DecodeExitDoorOverlay(*next).local_tile_x, 30);
    EXPECT_EQ(DecodeExitDoorOverlay(*next).local_tile_y, last_y);
    EXPECT_EQ(next->room_id_, row.room_id_);
    EXPECT_EQ(next->x_camera_, row.x_camera_);
    EXPECT_EQ(next->y_camera_, row.y_camera_);
    EXPECT_EQ(next->x_player_, row.x_player_);
    EXPECT_EQ(next->y_player_, row.y_player_);
    EXPECT_FALSE(editor::PlanExitDoorDraw(row, 31, last_y, 31, 31).ok());
    EXPECT_FALSE(editor::PlanExitDoorDraw(row, 30, last_y + 1, 31, 31).ok());
    EXPECT_TRUE(editor::PlanExitDoorDraw(row, 62, 62, 63, 63).ok());
  }
  EncodeExitDoorOverlay(ExitDoorOverlayStyle::kWooden, 6, 7, &row.door_type_1_,
                        &row.door_type_2_);
  EXPECT_FALSE(editor::PlanExitDoorDraw(row, 0, 0, 31, 31).ok());
  row.door_type_2_ = 0x8002;
  EXPECT_FALSE(editor::PlanExitDoorDraw(row, 3, 8, 31, 31).ok());
  row.door_type_2_ = 0;
  row.authoring_placement_id = 42;
  EXPECT_FALSE(editor::PlanExitDoorDraw(row, 3, 8, 31, 31).ok());
  const std::vector<std::vector<int>> grid{{1, 2, 3}, {4, 5, 6}};
  EXPECT_EQ(editor::DoorGroundTile(grid, 1, 2), 6);
  EXPECT_EQ(editor::DoorGroundTile(grid, 2, 1), -1);
}

TEST(OverworldEntranceDoorTest, DoorArtUsesEachPhysicalPage) {
  ExitDoorOverlayGeometry door;
  door.parent_map_id = 0x40;
  door.style = ExitDoorOverlayStyle::kPalace;
  door.height_px = 32;
  door.world_x = door.world_y = 31 * 16;
  const std::array expected{0x40, 0x41, 0x48, 0x49};
  for (int cell = 0; cell < 4; ++cell)
    EXPECT_EQ(editor::DoorArtPage(door, cell), expected[cell]);
  door.style = ExitDoorOverlayStyle::kWooden;
  door.height_px = 16;
  EXPECT_EQ(editor::DoorArtPage(door, 2), -1);
  door.world_x = 255 * 16;
  EXPECT_EQ(editor::DoorArtPage(door, 1), -1);
  door.parent_map_id = 0xC0;
  EXPECT_EQ(editor::DoorArtPage(door, 0), -1);
}

TEST(OverworldEntranceDoorTest,
     DoorArtUsesPhysicalSheetsAndPaletteOrNoPreview) {
  struct Page {
    std::vector<uint8_t> graphics;
    gfx::SnesPalette palette;
    const auto& current_graphics() const { return graphics; }
    const auto& current_palette() const { return palette; }
  };
  struct World {
    std::array<Page, 2> pages;
    std::vector<gfx::Tile16> bank;
    int materialized_map_count() const { return 3; }
    const Page* overworld_map(int id) const {
      return id == 2 ? nullptr : &pages.at(id);
    }
    const auto& tiles16_for_map_base(int) const { return bank; }
    std::optional<gfx::Tile16> FindPageTile16Definition(int, uint16_t) const {
      return std::nullopt;
    }
  } world;
  const gfx::TileInfo part(0, 0, false, false, false);
  world.bank.emplace_back(part, part, part, part);
  for (int p : {0, 1}) {
    auto& page = world.pages[p];
    page.graphics.assign(1024, p + 1);
    std::vector<gfx::SnesColor> colors(16);
    colors[1] = gfx::SnesColor(static_cast<uint16_t>(1 + 2 * p));
    colors[2] = gfx::SnesColor(static_cast<uint16_t>(2 + 2 * p));
    page.palette = gfx::SnesPalette(colors);
  }
  ExitDoorOverlayGeometry door;
  door.parent_map_id = 0;
  door.style = ExitDoorOverlayStyle::kWooden;
  door.world_x = 31 * 16;
  auto cell = [&](int index) {
    return editor::DoorArtPixels(world, editor::DoorArtPage(door, index), 0);
  };
  const auto left = cell(0);
  const auto right = cell(1);
  ASSERT_TRUE(left && right);
  for (int i = 0; i < 256; ++i) {
    EXPECT_EQ((*left)[i], 1);
    EXPECT_EQ((*right)[i], 4);
  }
  world.pages[1].graphics.resize(903);
  EXPECT_FALSE(cell(1));
  world.pages[1].graphics.clear();
  EXPECT_FALSE(cell(1));
  EXPECT_TRUE(cell(0));
  world.pages[1].graphics.assign(1024, 2);
  world.pages[1].palette = gfx::SnesPalette();
  EXPECT_FALSE(cell(1));
  EXPECT_FALSE(editor::DoorArtPixels(world, 2, 0));
  EXPECT_FALSE(editor::DoorArtPixels(world, 3, 0));
  EXPECT_FALSE(editor::DoorArtPixels(world, 0, 1));
}

TEST(OverworldEntranceDoorTest, SnesAddressesMatchVanillaPcOffsets) {
  EXPECT_EQ(SnesToPc(kValidDoorTypesLowSnes), 0x0DB8BFu);
  EXPECT_EQ(SnesToPc(kValidDoorTypesHighSnes), 0x0DB917u);
  EXPECT_EQ(SnesToPc(kMap32UpdateTilesSnes), 0x012CDAu);
}

TEST(OverworldEntranceDoorTest, LoadAndSaveValidDoorTypesUsesTwoByteStride) {
  auto bytes = test::BuildOverworldAllocationTestRom(/*zs_v3=*/false);
  const uint32_t low_pc = SnesToPc(kValidDoorTypesLowSnes);
  const uint32_t high_pc = SnesToPc(kValidDoorTypesHighSnes);

  for (int i = 0; i < kValidDoorTypesCount; ++i) {
    test::TestWriteWord(bytes, low_pc + static_cast<uint32_t>(i * 2),
                        static_cast<uint16_t>(0x0100 + i));
    test::TestWriteWord(bytes, high_pc + static_cast<uint32_t>(i * 2),
                        static_cast<uint16_t>(0x0200 + i));
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto loaded_legacy = LoadEntranceTileTypes(&rom);
  ASSERT_TRUE(loaded_legacy.ok()) << loaded_legacy.status();
  auto loaded_catalog = LoadValidDoorTypes(&rom);
  ASSERT_TRUE(loaded_catalog.ok()) << loaded_catalog.status();

  for (int i = 0; i < kValidDoorTypesCount; ++i) {
    EXPECT_EQ(loaded_legacy->low[i], static_cast<uint16_t>(0x0100 + i));
    EXPECT_EQ(loaded_legacy->high[i], static_cast<uint16_t>(0x0200 + i));
    EXPECT_EQ(loaded_catalog->low[i], loaded_legacy->low[i]);
    EXPECT_EQ(loaded_catalog->high[i], loaded_legacy->high[i]);
  }

  OverworldEntranceTileTypes updated = *loaded_catalog;
  updated.low[5] = 0x017A;
  updated.high[5] = 0x017B;
  ASSERT_TRUE(SaveValidDoorTypes(&rom, updated).ok());

  auto reloaded = LoadValidDoorTypes(&rom);
  ASSERT_TRUE(reloaded.ok());
  EXPECT_EQ(reloaded->low[5], 0x017Au);
  EXPECT_EQ(reloaded->high[5], 0x017Bu);
}

TEST(OverworldEntranceDoorTest, DoorTablesRejectUnloadedOrSmallRom) {
  Rom empty_rom;
  EXPECT_FALSE(LoadValidDoorTypes(&empty_rom).ok());
  EXPECT_FALSE(LoadMap32UpdateTiles(&empty_rom).ok());

  Rom tiny_rom;
  std::vector<uint8_t> small_bytes(0x20000, 0);
  ASSERT_TRUE(tiny_rom.LoadFromData(small_bytes).ok());
  EXPECT_TRUE(LoadMap32UpdateTiles(&tiny_rom).ok());
  EXPECT_FALSE(LoadValidDoorTypes(&tiny_rom).ok());
}

TEST(OverworldEntranceDoorTest, Map32UpdateTilesLoadSaveAndSequences) {
  auto bytes = test::BuildOverworldAllocationTestRom(/*zs_v3=*/false);
  const uint32_t anim_pc = SnesToPc(kMap32UpdateTilesSnes);
  for (int e = 0; e < kNumMap32UpdateTilesEntries; ++e) {
    for (int w = 0; w < 4; ++w) {
      test::TestWriteWord(bytes, anim_pc + static_cast<uint32_t>(e * 8 + w * 2),
                          static_cast<uint16_t>(0x0DA8 + e * 4 + w));
    }
  }
  const uint32_t left_op_pc = SnesToPc(kWoodenDoorOpenLeftOpcodeSnes);
  const uint32_t right_op_pc = SnesToPc(kWoodenDoorOpenRightOpcodeSnes);
  bytes[left_op_pc] = 0xA9;
  test::TestWriteWord(bytes, left_op_pc + 1, 0x0DA4);
  bytes[right_op_pc] = 0xA9;
  test::TestWriteWord(bytes, right_op_pc + 1, 0x0DA6);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto catalog_or = LoadOverworldDoorCatalog(&rom);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();
  EXPECT_TRUE(catalog_or->wooden_door_rom_verified);
  EXPECT_EQ(catalog_or->wooden_door_open_tiles[0], 0x0DA4u);
  EXPECT_EQ(catalog_or->wooden_door_open_tiles[1], 0x0DA6u);
  EXPECT_EQ(catalog_or->animation_tiles.entries[0].snes_address,
            kMap32UpdateTilesSnes);
  EXPECT_EQ(catalog_or->animation_tiles.entries[11].pc_offset + 7,
            kMap32UpdateTilesEndPc);
  EXPECT_EQ(catalog_or->animation_tiles.entries[2].tile16_ids[3],
            static_cast<uint16_t>(0x0DA8 + 2 * 4 + 3));

  OverworldDoorCatalog edited = *catalog_or;
  edited.animation_tiles.entries[1].tile16_ids = {0x0111, 0x0112, 0x0113,
                                                  0x0114};
  ASSERT_TRUE(SaveOverworldDoorCatalog(&rom, edited).ok());

  auto reloaded = LoadMap32UpdateTiles(&rom);
  ASSERT_TRUE(reloaded.ok());
  EXPECT_EQ(reloaded->entries[1].tile16_ids[0], 0x0111u);
  EXPECT_EQ(reloaded->entries[1].tile16_ids[3], 0x0114u);

  const auto sequences = GetDoorAnimationSequences();
  EXPECT_GE(sequences.size(), 7u);
  EXPECT_EQ(sequences[0].frame_entry_indices, (std::vector<int>{0, 1, 2}));
  EXPECT_EQ(sequences[1].frame_entry_indices, (std::vector<int>{3, 4}));
}

TEST(OverworldEntranceDoorTest, ExitDoorOverlayEncodeDecodeRoundTrips) {
  OverworldExit exit;
  exit.map_id_ = 0x00;  // Parent area 0 (origin 0,0)
  exit.door_type_1_ = 0;
  exit.door_type_2_ = 0;
  EXPECT_FALSE(DecodeExitDoorOverlay(exit).has_door());

  exit.door_type_1_ = 0xFFFF;
  exit.door_type_2_ = 0xFFFF;
  EXPECT_FALSE(DecodeExitDoorOverlay(exit).has_door());

  // Wooden door on screen $02 (origin X = 1024, Y = 0), tile (12, 7).
  exit.map_id_ = 0x02;
  EncodeExitDoorOverlay(ExitDoorOverlayStyle::kWooden, 12, 7,
                        &exit.door_type_1_, &exit.door_type_2_);
  EXPECT_EQ(exit.door_type_2_, 0u);
  EXPECT_EQ(exit.door_type_1_, static_cast<uint16_t>((((7 << 6) | 12) << 1)));
  auto wooden = DecodeExitDoorOverlay(exit);
  EXPECT_EQ(wooden.style, ExitDoorOverlayStyle::kWooden);
  EXPECT_EQ(wooden.local_tile_x, 12);
  EXPECT_EQ(wooden.local_tile_y, 7);
  EXPECT_EQ(wooden.world_x, 1024 + 12 * 16);
  EXPECT_EQ(wooden.world_y, 7 * 16);
  EXPECT_EQ(wooden.width_px, 32);
  EXPECT_EQ(wooden.height_px, 16);

  // Bombable door sets bit 15 in door_type_1_.
  EncodeExitDoorOverlay(ExitDoorOverlayStyle::kBombable, 0, 0,
                        &exit.door_type_1_, &exit.door_type_2_);
  EXPECT_EQ(exit.door_type_1_, 0x8000u);
  EXPECT_EQ(DecodeExitDoorOverlay(exit).style, ExitDoorOverlayStyle::kBombable);

  // Sanctuary & Palace doors use door_type_2_ with large-area coords (> 31).
  EncodeExitDoorOverlay(ExitDoorOverlayStyle::kSanctuary, 45, 51,
                        &exit.door_type_1_, &exit.door_type_2_);
  EXPECT_EQ(exit.door_type_1_, 0u);
  auto sanc = DecodeExitDoorOverlay(exit);
  EXPECT_EQ(sanc.style, ExitDoorOverlayStyle::kSanctuary);
  EXPECT_EQ(sanc.local_tile_x, 45);
  EXPECT_EQ(sanc.local_tile_y, 51);
  EXPECT_EQ(sanc.height_px, 32);

  EncodeExitDoorOverlay(ExitDoorOverlayStyle::kPalace, 19, 40,
                        &exit.door_type_1_, &exit.door_type_2_);
  auto palace = DecodeExitDoorOverlay(exit);
  EXPECT_EQ(palace.style, ExitDoorOverlayStyle::kPalace);
  EXPECT_EQ(palace.local_tile_x, 19);
  EXPECT_EQ(palace.local_tile_y, 40);

  // Snap door to exit sets tile under (exit.x_, exit.y_) using kWooden default.
  exit.map_id_ = 0x01;
  exit.x_ = 512 + 16 * 5;
  exit.y_ = 16 * 9;
  exit.door_type_1_ = 0;
  exit.door_type_2_ = 0;
  SnapExitDoorOverlayToExit(&exit, ExitDoorOverlayStyle::kWooden, nullptr);
  auto snapped = DecodeExitDoorOverlay(exit, nullptr);
  EXPECT_EQ(snapped.style, ExitDoorOverlayStyle::kWooden);
  EXPECT_EQ(snapped.local_tile_x, 5);
  EXPECT_EQ(snapped.local_tile_y, 9);

  // SetExitDoorOverlayFromWorldPos updates door_type_1_/2_ without moving spawn.
  const uint16_t orig_x = exit.x_;
  const uint16_t orig_y = exit.y_;
  SetExitDoorOverlayFromWorldPos(&exit, ExitDoorOverlayStyle::kPalace,
                                 512 + 16 * 18 + 7, 16 * 22 + 3, nullptr);
  EXPECT_EQ(exit.x_, orig_x);
  EXPECT_EQ(exit.y_, orig_y);
  auto moved = DecodeExitDoorOverlay(exit, nullptr);
  EXPECT_EQ(moved.style, ExitDoorOverlayStyle::kPalace);
  EXPECT_EQ(moved.local_tile_x, 18);
  EXPECT_EQ(moved.local_tile_y, 22);
}

TEST(OverworldEntranceDoorTest, ScanAreaDoorTriggerTilesFindsStandardAndValid) {
  auto bytes = test::BuildOverworldAllocationTestRom(/*zs_v3=*/true);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  Overworld overworld(&rom);
  auto load_status = overworld.Load(&rom);
  ASSERT_TRUE(load_status.ok()) << load_status;

  auto* tiles16 = overworld.mutable_tiles16();
  ASSERT_GE(tiles16->size(), 20u);

  // Tile16 #10: Wooden door left half ($00E9 at top-right quadrant tile1_).
  (*tiles16)[10].tiles_info[1] = gfx::WordToTileInfo(0x00E9);
  // Tile16 #11: Sanctuary door right half ($4149 at top-left quadrant tile0_).
  (*tiles16)[11].tiles_info[0] = gfx::WordToTileInfo(0x4149);
  // Tile16 #12: Matches ValidDoorTypes[4] bottom-row Tile8 char pair.
  (*tiles16)[12].tiles_info[2] = gfx::WordToTileInfo(0x012A);
  (*tiles16)[12].tiles_info[3] = gfx::WordToTileInfo(0x412B);
  // Tile16 #13: Unplaced castle trigger ($0169 at tile1_).
  (*tiles16)[13].tiles_info[1] = gfx::WordToTileInfo(0x0169);

  OverworldEntranceTileTypes valid_doors{};
  valid_doors.low[4] = 0x012A;
  valid_doors.high[4] = 0x012B;  // High/bottom check strips H-flip via & 0x01FF

  // Map $00 in synthetic vanilla ROM is LargeArea ($00,$01,$08,$09).
  auto& lw = overworld.GetMapTiles(0);
  lw[5][6] = 10;       // screen 0x00, (5, 6)
  lw[32 + 3][4] = 11;  // screen 0x01, local (3, 4) -> world (35, 4)
  lw[8][32 + 9] = 12;  // screen 0x08, local (8, 9) -> world (8, 41)

  const auto scan_all =
      ScanAreaDoorTriggerTiles(overworld, 0x01, valid_doors, true);
  EXPECT_EQ(scan_all.parent_map_id, 0x00);
  EXPECT_EQ(scan_all.area_screen_ids,
            (std::vector<int>{0x00, 0x01, 0x08, 0x09}));

  ASSERT_EQ(scan_all.matches.size(), 4u);
  EXPECT_EQ(scan_all.matches[0].tile16_id, 10u);
  EXPECT_TRUE(scan_all.matches[0].matched_standard_left_half);
  ASSERT_EQ(scan_all.matches[0].placements.size(), 1u);
  EXPECT_EQ(scan_all.matches[0].placements[0].screen_id, 0x00);
  EXPECT_EQ(scan_all.matches[0].placements[0].local_x, 5);
  EXPECT_EQ(scan_all.matches[0].placements[0].local_y, 6);

  EXPECT_EQ(scan_all.matches[1].tile16_id, 11u);
  EXPECT_TRUE(scan_all.matches[1].matched_standard_right_half);
  ASSERT_EQ(scan_all.matches[1].placements.size(), 1u);
  EXPECT_EQ(scan_all.matches[1].placements[0].screen_id, 0x01);
  EXPECT_EQ(scan_all.matches[1].placements[0].world_x, 35);

  EXPECT_EQ(scan_all.matches[2].tile16_id, 12u);
  EXPECT_EQ(scan_all.matches[2].valid_door_type_index, 4);
  ASSERT_EQ(scan_all.matches[2].placements.size(), 1u);
  EXPECT_EQ(scan_all.matches[2].placements[0].screen_id, 0x08);

  const auto scan_placed =
      ScanAreaDoorTriggerTiles(overworld, 0x01, valid_doors, false);
  EXPECT_EQ(scan_placed.matches.size(), 3u);
}

TEST(OverworldEntranceDoorTest,
     InsertEntranceAllocatesSlotAndSupportsUndoRedo) {
  auto bytes = test::BuildOverworldAllocationTestRom(/*zs_v3=*/true);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  Overworld overworld(&rom);
  auto load_status = overworld.Load(&rom);
  ASSERT_TRUE(load_status.ok()) << load_status;

  // BuildOverworldAllocationTestRom marks slot 0 active and slots 1..128 deleted.
  ASSERT_EQ(overworld.entrances().size(), 129u);
  EXPECT_FALSE(overworld.entrances()[0].deleted);
  EXPECT_TRUE(overworld.entrances()[1].deleted);
  EXPECT_EQ(FindFirstAvailableEntranceSlot(overworld.entrances()),
            std::optional<size_t>(1));

  editor::UndoManager undo_manager;
  editor::EntityMutationService mutator(overworld, &undo_manager);

  auto res = mutator.InsertEntity("entrance", ImVec2(135.0f, 201.0f), 0x02, 0);
  ASSERT_TRUE(res.ok()) << res.error_message;
  ASSERT_NE(res.entity, nullptr);

  EXPECT_EQ(res.entity, &overworld.mutable_entrances()->at(1));
  EXPECT_FALSE(overworld.entrances()[1].deleted);
  // SnapToEntityGrid rounds to 16x16 grid (135 -> 128 or 144, 201 -> 192/208).
  EXPECT_EQ(overworld.entrances()[1].x_ % 16, 0);
  EXPECT_EQ(overworld.entrances()[1].y_ % 16, 0);
  EXPECT_EQ(overworld.entrances()[1].map_id_, 0x02u);
  EXPECT_TRUE(undo_manager.CanUndo());

  // Undo restores slot 1 to deleted=true.
  ASSERT_TRUE(undo_manager.Undo().ok());
  EXPECT_TRUE(overworld.entrances()[1].deleted);
  EXPECT_EQ(FindFirstAvailableEntranceSlot(overworld.entrances()),
            std::optional<size_t>(1));

  // Redo re-inserts at exact snapped coordinates.
  ASSERT_TRUE(undo_manager.Redo().ok());
  EXPECT_FALSE(overworld.entrances()[1].deleted);
  EXPECT_EQ(overworld.entrances()[1].map_id_, 0x02u);
  EXPECT_EQ(overworld.entrances()[1].x_ % 16, 0);
  EXPECT_EQ(overworld.entrances()[1].y_ % 16, 0);

  // Expanded entrance capacity: fill slots up to 256 and allocate last slot.
  auto* entrances = overworld.mutable_entrances();
  entrances->resize(256);
  for (size_t i = 0; i < 255; ++i) {
    entrances->at(i).deleted = false;
  }
  entrances->at(255).deleted = true;
  EXPECT_EQ(FindFirstAvailableEntranceSlot(*entrances),
            std::optional<size_t>(255));
  auto exp_res =
      mutator.InsertEntity("entrance", ImVec2(64.0f, 80.0f), 0x03, 0);
  ASSERT_TRUE(exp_res.ok());
  EXPECT_EQ(exp_res.entity, &entrances->at(255));
  EXPECT_FALSE(entrances->at(255).deleted);

  // Full table returns ResourceExhaustedError cleanly.
  auto full_res =
      mutator.InsertEntity("entrance", ImVec2(64.0f, 80.0f), 0x03, 0);
  EXPECT_FALSE(full_res.ok());
  EXPECT_EQ(full_res.status.code(), absl::StatusCode::kResourceExhausted);
}

TEST(OverworldEntranceDoorTest, CommitDoorCatalogEditUndoRedoSyncsRom) {
  auto bytes = test::BuildOverworldAllocationTestRom(/*zs_v3=*/true);
  const uint32_t low_pc = SnesToPc(kValidDoorTypesLowSnes);
  test::TestWriteWord(bytes, low_pc + 4, 0x00E9);
  const uint32_t anim_pc = SnesToPc(kMap32UpdateTilesSnes);
  test::TestWriteWord(bytes, anim_pc, 0x0DA8);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  Overworld overworld(&rom);
  auto load_status = overworld.Load(&rom);
  ASSERT_TRUE(load_status.ok()) << load_status;

  auto before_or = LoadOverworldDoorCatalog(&rom);
  ASSERT_TRUE(before_or.ok());
  OverworldDoorCatalog live = *before_or;
  OverworldDoorCatalog after = live;
  after.valid_door_types.low[2] = 0x01AA;
  after.animation_tiles.entries[0].tile16_ids[0] = 0x0BEE;

  editor::UndoManager undo_manager;
  editor::EntityMutationService mutator(overworld, &undo_manager);
  ASSERT_TRUE(
      mutator.CommitDoorCatalogEdit(*before_or, after, &live, "Edit door test")
          .ok());
  EXPECT_EQ(live.valid_door_types.low[2], 0x01AAu);
  EXPECT_EQ(*rom.ReadWord(static_cast<int>(low_pc + 4)), 0x01AAu);
  EXPECT_EQ(*rom.ReadWord(static_cast<int>(anim_pc)), 0x0BEEu);

  ASSERT_TRUE(undo_manager.Undo().ok());
  EXPECT_EQ(live.valid_door_types.low[2], 0x00E9u);
  EXPECT_EQ(*rom.ReadWord(static_cast<int>(low_pc + 4)), 0x00E9u);
  EXPECT_EQ(*rom.ReadWord(static_cast<int>(anim_pc)), 0x0DA8u);

  ASSERT_TRUE(undo_manager.Redo().ok());
  EXPECT_EQ(live.valid_door_types.low[2], 0x01AAu);
  EXPECT_EQ(*rom.ReadWord(static_cast<int>(low_pc + 4)), 0x01AAu);
  EXPECT_EQ(*rom.ReadWord(static_cast<int>(anim_pc)), 0x0BEEu);
}

TEST(OverworldEntranceDoorTest,
     RendererDetectsDoorOverlayAndExitSpawnSeparately) {
  ImGuiContext* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1280, 960);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  auto bytes = test::BuildOverworldAllocationTestRom(/*zs_v3=*/true);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  Overworld overworld(&rom);
  auto load_status = overworld.Load(&rom);
  ASSERT_TRUE(load_status.ok()) << load_status;

  auto* exits = overworld.mutable_exits();
  ASSERT_FALSE(exits->empty());
  exits->at(0).deleted_ = false;
  exits->at(0).map_id_ = 0x00;
  exits->at(0).x_ = 160;
  exits->at(0).y_ = 160;
  EncodeExitDoorOverlay(ExitDoorOverlayStyle::kWooden, 14, 10,
                        &exits->at(0).door_type_1_, &exits->at(0).door_type_2_);
  const auto geom = DecodeExitDoorOverlay(exits->at(0), &overworld);
  ASSERT_TRUE(geom.has_door());
  EXPECT_EQ(geom.world_x, 14 * 16);  // 224
  EXPECT_EQ(geom.world_y, 10 * 16);  // 160

  gui::Canvas canvas("DoorRendererTest", ImVec2(512, 512),
                     gui::CanvasGridSize::k16x16);
  editor::OverworldEntityRenderer renderer(&overworld, &canvas);
  const editor::OverworldCanvasLayout single(
      editor::OverworldCanvasLayoutMode::kSingleWorld);

  auto render_at = [&](ImVec2 mouse_pos) {
    io.AddMousePosEvent(mouse_pos.x, mouse_pos.y);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1280, 960), ImGuiCond_Always);
    ImGui::Begin("DoorRendererTestHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    gui::CanvasRuntime rt;
    rt.draw_list = ImGui::GetWindowDrawList();
    rt.canvas_p0 = ImVec2(0.0f, 0.0f);
    rt.scrolling = ImVec2(0.0f, 0.0f);
    rt.scale = 1.0f;
    rt.hovered = true;
    renderer.DrawAllEntities(rt, single, /*current_world=*/0, /*game_state=*/0);
    ImGui::End();
    ImGui::EndFrame();
  };

  render_at(
      ImVec2(232.0f, 168.0f));  // Inside Door Overlay box (224..256, 160..176)
  EXPECT_EQ(renderer.hovered_entity(), renderer.door_overlay_proxy());
  EXPECT_EQ(renderer.door_overlay_exit_index(), 0u);

  render_at(
      ImVec2(168.0f, 168.0f));  // Inside Exit spawn box (160..176, 160..176)
  EXPECT_EQ(renderer.hovered_entity(), &exits->at(0));

  // Release the first overlay over a different return. The renderer runs
  // before ApplyExitEdit, which consumes the proxy and its source row.
  ASSERT_GE(exits->size(), 2u);
  auto& other = exits->at(1);
  other.deleted_ = false;
  other.map_id_ = 0;
  other.x_ = other.y_ = 96;
  EncodeExitDoorOverlay(ExitDoorOverlayStyle::kWooden, 20, 10,
                        &other.door_type_1_, &other.door_type_2_);
  canvas.SetUsageMode(gui::CanvasUsage::kEntityManipulation);
  io.ConfigInputTrickleEventQueue = false;
  const ImVec2 first(232, 168);
  const ImVec2 second(328, 168);
  render_at(first);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  render_at(first);
  ASSERT_EQ(renderer.hovered_entity(), renderer.door_overlay_proxy());
  ASSERT_EQ(renderer.door_overlay_exit_index(), 0u);
  renderer.door_overlay_proxy()->x_ = 304;
  render_at(second);
  EXPECT_EQ(renderer.door_overlay_exit_index(), 0u);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  render_at(second);
  EXPECT_EQ(renderer.door_overlay_exit_index(), 0u);
  EXPECT_EQ(renderer.door_overlay_proxy()->entity_id_, 0);
  EXPECT_EQ(renderer.door_overlay_proxy()->x_, 304);
  render_at(second);
  EXPECT_EQ(renderer.hovered_entity(), renderer.door_overlay_proxy());
  EXPECT_EQ(renderer.door_overlay_exit_index(), 1u);
  EXPECT_EQ(renderer.door_overlay_proxy()->x_, 320);

  ImGui::DestroyContext(context);
}

}  // namespace
}  // namespace yaze::zelda3
