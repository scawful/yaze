#ifndef YAZE_TEST_UNIT_ZELDA3_GAME_PRIMITIVE_FIXTURE_ROM_H_
#define YAZE_TEST_UNIT_ZELDA3_GAME_PRIMITIVE_FIXTURE_ROM_H_

#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/overworld/tile16_inventory.h"
#include "zelda3/overworld/tile_abstraction_catalog.h"

namespace yaze::test {

// Synthetic indexes for GamePrimitiveCard tests (no full ROM overworld load).
// Models: one cliff-like Tile16 with $00 walkable quads, one shared
// overworld+dungeon sheet 0x90, and liftable object 0xFAF.
inline zelda3::Tile16InventoryReport MakeCliffTile16Report() {
  zelda3::Tile16InventoryReport report;
  report.oost_present = true;
  report.oost_world2_active = false;
  zelda3::Tile16InventoryEntry cliff;
  cliff.tile_id = 0x10D;
  cliff.label = "cliff_face";
  cliff.tile_types = {0x00, 0x00, 0x00, 0x00};
  cliff.top_maps = {{0x91, 12}};
  cliff.has_terrain = true;
  report.entries.push_back(cliff);

  zelda3::Tile16InventoryEntry portal;
  portal.tile_id = 0x064;
  portal.label = "portal_hazard";
  portal.tile_types = {0x64, 0x64, 0x00, 0x00};
  portal.hazard_portal_64 = true;
  report.entries.push_back(portal);
  return report;
}

inline zelda3::GfxSheetInventory MakeSharedSheetInventory() {
  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(0x91);
  auto& sheet = inventory.sheets[0x90];
  sheet.gfx = 0x90;
  sheet.empty_16x16_blocks = {5, 9};
  sheet.has_block_stats = true;
  sheet.usage.ow_areas_static = {0x40};
  sheet.usage.spritesets = {5};
  sheet.usage.room_blocksets = {3};
  sheet.usage.rooms_sprite = {0x012};
  sheet.labels = {"fixture-sprite"};
  inventory.overworld_areas[0x40].subscreen_overlay = 0x0095;
  inventory.rooms[0x012].blockset = 3;
  inventory.room_blocksets.resize(4);
  inventory.room_blocksets[3] = {0x90, 0x90, 0x90, 0x90};
  inventory.sheets[0x90].usage.main_blocksets = {1};
  return inventory;
}

inline zelda3::GfxSheetInventory MakePrivateRoomSheetInventory() {
  auto inventory = MakeSharedSheetInventory();
  inventory.sheets[0x90].usage.ow_areas_static.clear();
  inventory.sheets[0x90].usage.ow_areas_sprite.clear();
  inventory.sheets[0x90].usage.spritesets.clear();
  inventory.sheets.resize(0x92);
  inventory.sheets[0x91].gfx = 0x91;
  inventory.sheets[0x91].usage.ow_areas_static = {0x40};
  inventory.sheets[0x91].usage.room_blocksets = {1};
  inventory.room_blocksets[3] = {0x90, 0x90, 0x90, 0x90};
  return inventory;
}

inline zelda3::TileAbstractionCatalog MakeChrCatalogForSheet90() {
  zelda3::TileAbstractionCatalog catalog;
  zelda3::SheetChrUsage chr;
  chr.sheet_id = 0x90;
  chr.local_chr = 7;
  chr.vram_slots = {2};
  chr.high_palette_half = true;
  chr.global_tile16_ids = {0x10D, 0x302};
  chr.screens = {0x40, 0x91};
  catalog.sheet_chrs.push_back(chr);
  return catalog;
}

}  // namespace yaze::test

#endif  // YAZE_TEST_UNIT_ZELDA3_GAME_PRIMITIVE_FIXTURE_ROM_H_
