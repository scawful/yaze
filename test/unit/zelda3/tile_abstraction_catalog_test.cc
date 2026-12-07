#include "zelda3/overworld/tile_abstraction_catalog.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "core/features.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "gtest/gtest.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {
namespace {

using test::native_overworld::NativeDirectoryFixture;

void SeedRev5FixtureWithTiles(
    NativeDirectoryFixture* fixture,
    const std::vector<gfx::Tile16>& global_tiles,
    const std::vector<rom::NativePageTile16Definition>& page_rows,
    const std::vector<gfx::Tile32>& tile32_defs, int target_map,
    uint16_t placed_tile32) {
  fixture->SeedNativeSpritePrefix();
  fixture->bytes[overworldItemsAddressBank] = 0x1B;
  fixture->Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture->Word(fixture->Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture->UpgradeToRevision4();
  fixture->AddAuthoringMetadata();
  fixture->AddPageTile16(16);

  // Entry 400: global Tile16 definitions (8 bytes each).
  const size_t t16_pc = fixture->Entry(400).pc_address;
  for (size_t i = 0; i < global_tiles.size() && i < 4096; ++i) {
    const auto& t = global_tiles[i];
    fixture->Word(t16_pc + i * 8 + 0, gfx::TileInfoToWord(t.tile0_));
    fixture->Word(t16_pc + i * 8 + 2, gfx::TileInfoToWord(t.tile1_));
    fixture->Word(t16_pc + i * 8 + 4, gfx::TileInfoToWord(t.tile2_));
    fixture->Word(t16_pc + i * 8 + 6, gfx::TileInfoToWord(t.tile3_));
  }

  // Entry 401..404: Tile32 quadrant tables (packed 4 defs per 6 bytes).
  for (size_t group = 0; group * 4 < tile32_defs.size(); ++group) {
    for (int q = 0; q < 4; ++q) {
      const size_t pc = fixture->Entry(401 + q).pc_address + group * 6;
      std::array<uint16_t, 4> vals{};
      for (int lane = 0; lane < 4; ++lane) {
        const size_t idx = group * 4 + lane;
        if (idx >= tile32_defs.size())
          continue;
        switch (q) {
          case 0:
            vals[lane] = tile32_defs[idx].tile0_;
            break;
          case 1:
            vals[lane] = tile32_defs[idx].tile1_;
            break;
          case 2:
            vals[lane] = tile32_defs[idx].tile2_;
            break;
          case 3:
            vals[lane] = tile32_defs[idx].tile3_;
            break;
        }
      }
      fixture->bytes[pc + 0] = static_cast<uint8_t>(vals[0] & 0xFF);
      fixture->bytes[pc + 1] = static_cast<uint8_t>(vals[1] & 0xFF);
      fixture->bytes[pc + 2] = static_cast<uint8_t>(vals[2] & 0xFF);
      fixture->bytes[pc + 3] = static_cast<uint8_t>(vals[3] & 0xFF);
      fixture->bytes[pc + 4] = static_cast<uint8_t>(((vals[0] >> 4) & 0xF0) |
                                                    ((vals[1] >> 8) & 0x0F));
      fixture->bytes[pc + 5] = static_cast<uint8_t>(((vals[2] >> 4) & 0xF0) |
                                                    ((vals[3] >> 8) & 0x0F));
    }
  }

  // Entry 413: page_tile16 rows.
  if (!page_rows.empty()) {
    const auto encoded = rom::EncodeNativePageTile16(
        page_rows, fixture->Entry(1).count,
        fixture->Entry(rom::kNativePageTile16TableId).count);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    std::copy(encoded->begin(), encoded->end(),
              fixture->bytes.begin() +
                  fixture->Entry(rom::kNativePageTile16TableId).pc_address);
  }

  // Point `target_map`'s terrain stream to a small single-value Tile32 stream at
  // free space in bank 0x240100.
  const size_t stream_pc = 0x240100;
  fixture->bytes[stream_pc + 0] =
      0xFF;  // 256 identical Tile32 entries via RLE?
  // Note: Overworld RLE / LyraMapTile32 format in NativeDirectoryFixture uses
  // LZ2: header 0xE0 | ... or standard uncompressed chunk `0xE4 0xFF` (fill
  // 256 bytes with next byte). Let's keep NativeDirectoryFixture's own 4-byte
  // high+low `0xE4 0xFF <val> 0xFF` streams at 0x240020/0x240024:
  fixture->bytes[stream_pc + 0] = 0xE4;
  fixture->bytes[stream_pc + 1] = 0xFF;
  fixture->bytes[stream_pc + 2] = static_cast<uint8_t>(placed_tile32 >> 8);
  fixture->bytes[stream_pc + 3] = 0xFF;
  fixture->bytes[stream_pc + 4] = 0xE4;
  fixture->bytes[stream_pc + 5] = 0xFF;
  fixture->bytes[stream_pc + 6] = static_cast<uint8_t>(placed_tile32 & 0xFF);
  fixture->bytes[stream_pc + 7] = 0xFF;
  fixture->Long(fixture->Entry(20).pc_address + target_map * 3,
                NativeDirectoryFixture::Snes(stream_pc));
  fixture->Long(fixture->Entry(21).pc_address + target_map * 3,
                NativeDirectoryFixture::Snes(stream_pc + 4));

  // Clear other maps' streams to Tile32 #0 (all Tile16 #0) so target_map owns
  // the non-zero placements cleanly.
  fixture->bytes[stream_pc + 8] = 0xE4;
  fixture->bytes[stream_pc + 9] = 0xFF;
  fixture->bytes[stream_pc + 10] = 0x00;
  fixture->bytes[stream_pc + 11] = 0xFF;
  for (int m = 0; m < 192; ++m) {
    if (m == target_map)
      continue;
    fixture->Long(fixture->Entry(20).pc_address + m * 3,
                  NativeDirectoryFixture::Snes(stream_pc + 8));
    fixture->Long(fixture->Entry(21).pc_address + m * 3,
                  NativeDirectoryFixture::Snes(stream_pc + 8));
  }

  fixture->Seal();
}

const SheetChrUsage* FindSheetChr(const TileAbstractionCatalog& catalog,
                                  int sheet_id, int local_chr) {
  for (const auto& entry : catalog.sheet_chrs) {
    if (entry.sheet_id == sheet_id && entry.local_chr == local_chr) {
      return &entry;
    }
  }
  return nullptr;
}

const LoadedSheetSummary* FindLoadedSheet(const TileAbstractionCatalog& catalog,
                                          int sheet_id) {
  for (const auto& entry : catalog.loaded_sheets) {
    if (entry.sheet_id == sheet_id) {
      return &entry;
    }
  }
  return nullptr;
}

const Tile16UsageEntry* FindTile16(
    const TileAbstractionCatalog& catalog, uint16_t tile_id,
    std::optional<int> page_map_id = std::nullopt) {
  for (const auto& entry : catalog.tile16_entries) {
    if (entry.tile_id == tile_id && entry.page_map_id == page_map_id) {
      return &entry;
    }
  }
  return nullptr;
}

TEST(TileAbstractionCatalogTest,
     TracksDoubleLoadedSheetChrsL1Tile8AndAllL2L3StatusesOnRev5Fixture) {
  NativeDirectoryFixture fixture;

  // Map 0x90 double-loads sheet 0x5E in VRAM slots 0 and 4.
  const std::array<uint8_t, 8> map90_sheets = {0x5E, 0x3B, 0x3C, 0x6E,
                                               0x5E, 0x6E, 0x3E, 0x5B};
  for (int slot = 0; slot < 8; ++slot) {
    fixture.bytes[fixture.Entry(6).pc_address + 0x90 * 8 + slot] =
        map90_sheets[slot];
  }

  std::vector<gfx::Tile16> global_tiles(64);
  // Tile16 0x001: uses slot 0 chr 5 (Tile8 5) and slot 4 chr 5 (Tile8 261),
  // both resolving to sheet 0x5E chr 5!
  global_tiles[1] = gfx::Tile16(gfx::TileInfo(5, 2, false, true, false),
                                gfx::TileInfo(261, 3, false, false, true),
                                gfx::TileInfo(5, 2, false, false, false),
                                gfx::TileInfo(261, 3, false, false, false));
  // Tile16 0x002: global tile unused on maps, referenced only by orphan Tile32.
  global_tiles[2] = gfx::Tile16(gfx::TileInfo(10, 1, false, false, false),
                                gfx::TileInfo(10, 1, false, false, false),
                                gfx::TileInfo(10, 1, false, false, false),
                                gfx::TileInfo(10, 1, false, false, false));
  // Tile16 0x004: preset-only tile (not placed, not in Tile32, not pinned).
  global_tiles[4] = gfx::Tile16(gfx::TileInfo(11, 1, false, false, false),
                                gfx::TileInfo(11, 1, false, false, false),
                                gfx::TileInfo(11, 1, false, false, false),
                                gfx::TileInfo(11, 1, false, false, false));
  // Tile16 0x005: overlay-pinned tile.
  global_tiles[5] = gfx::Tile16(gfx::TileInfo(12, 1, false, false, false),
                                gfx::TileInfo(12, 1, false, false, false),
                                gfx::TileInfo(12, 1, false, false, false),
                                gfx::TileInfo(12, 1, false, false, false));
  // Tile16 0x003: page-overridden on map 0x90 (global 0x003 unused elsewhere).
  global_tiles[3] = gfx::Tile16(gfx::TileInfo(13, 0, false, false, false),
                                gfx::TileInfo(13, 0, false, false, false),
                                gfx::TileInfo(13, 0, false, false, false),
                                gfx::TileInfo(13, 0, false, false, false));

  const gfx::Tile16 override_90_tile3(gfx::TileInfo(7, 4, false, false, false),
                                      gfx::TileInfo(7, 4, false, false, false),
                                      gfx::TileInfo(7, 4, false, false, false),
                                      gfx::TileInfo(7, 4, false, false, false));
  const std::vector<rom::NativePageTile16Definition> page_rows = {
      {0x0090,
       0x0003,
       {gfx::TileInfoToWord(override_90_tile3.tile0_),
        gfx::TileInfoToWord(override_90_tile3.tile1_),
        gfx::TileInfoToWord(override_90_tile3.tile2_),
        gfx::TileInfoToWord(override_90_tile3.tile3_)}}};

  // Tile32 definitions:
  // #0 = all Tile16 0 (placed across all other 191 maps)
  // #1 = [1, 3, 1, 1] (placed 256 times on map 0x90 -> uses global 1 + page 3!)
  // #2 = [2, 2, 2, 2] (orphan Tile32!)
  std::vector<gfx::Tile32> tile32_defs = {
      gfx::Tile32(0, 0, 0, 0),
      gfx::Tile32(1, 3, 1, 1),
      gfx::Tile32(2, 2, 2, 2),
  };
  SeedRev5FixtureWithTiles(&fixture, global_tiles, page_rows, tile32_defs,
                           /*target_map=*/0x90, /*placed_tile32=*/1);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  rom.EnableExperimentalPageTile16();

  auto game_data = std::make_unique<GameData>();
  LoadOptions gd_opts;
  gd_opts.expand_rom = false;
  ASSERT_TRUE(LoadGameData(rom, *game_data, gd_opts).ok());
  if (game_data->graphics_buffer.size() < 0x100 * 0x1000) {
    game_data->graphics_buffer.resize(0x100 * 0x1000, 0x11);
  }

  Overworld ow(&rom, game_data.get());
  ASSERT_TRUE(ow.Load(&rom).ok());
  (*ow.mutable_all_tiles_types())[5] = 0x22;
  (*ow.mutable_all_tiles_types())[261] = 0x08;

  TileAbstractionCatalogOptions cat_opts;
  cat_opts.overlay_users[5].insert("ov1B");
  cat_opts.asm_pinned_ids.insert(6);
  cat_opts.presets_json = R"({
    "version": 1,
    "presets": [
      { "id": "pair_1_3", "name": "Test Pair", "width": 2, "height": 1, "tiles": [1, 3] },
      { "id": "preset_only_4", "name": "Preset Only", "width": 1, "height": 1, "tiles": [4] }
    ]
  })";

  const auto catalog_or = BuildTileAbstractionCatalog(ow, cat_opts);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();
  const auto& cat = *catalog_or;

  EXPECT_EQ(cat.screens_scanned, 192);
  EXPECT_TRUE(cat.graphics_sources_resolved);

  // L0: Sheet 0x5E chr 5 merges slot 0 (Tile8 5) and slot 4 (Tile8 261).
  const auto* chr_5e_5 = FindSheetChr(cat, 0x5E, 5);
  ASSERT_NE(chr_5e_5, nullptr);
  EXPECT_EQ(chr_5e_5->vram_slots, (std::set<int>{0, 4}));
  EXPECT_TRUE(chr_5e_5->high_palette_half);
  // Tile16 1 placed 3 quadrants per Map32 * 256 Map32s = 768, where 1 quad is
  // Tile8 5 and 1 quad is Tile8 261 + 1 quad Tile8 5 = 256*3 = 768? Wait:
  // Tile16 1 has 2x Tile8 5 and 2x Tile8 261 -> 4 * 768 = 3072 placements on map 0x90!
  EXPECT_EQ(chr_5e_5->map_placements, 3072);
  EXPECT_GE(chr_5e_5->global_tile16_defs(), 1);

  const auto* sheet_5e = FindLoadedSheet(cat, 0x5E);
  ASSERT_NE(sheet_5e, nullptr);
  EXPECT_EQ(sheet_5e->vram_slots, (std::set<int>{0, 4}));
  EXPECT_TRUE(std::find(sheet_5e->unused_chrs_on_loaded_sheets.begin(),
                        sheet_5e->unused_chrs_on_loaded_sheets.end(),
                        9) != sheet_5e->unused_chrs_on_loaded_sheets.end());

  // L1: Tile8 5 flip/pal/type tracking.
  const auto& t8_5 = cat.tile8_usages[5];
  EXPECT_EQ(t8_5.tile_type, 0x22);
  EXPECT_EQ(t8_5.map_placements, 1536);  // 2 quads * 768 placements
  EXPECT_GT(t8_5.palette_counts[2], 0);
  EXPECT_GT(t8_5.flip_counts[1], 0);  // horizontal_mirror_ == true on quad 0

  // L2: All 6 statuses verified.
  const auto* g1 = FindTile16(cat, 1);
  ASSERT_NE(g1, nullptr);
  EXPECT_EQ(g1->status, Tile16UsageStatus::kPlaced);
  EXPECT_EQ(g1->map_placements, 768);
  EXPECT_EQ(g1->world_counts[2], 768);

  const auto* p3 = FindTile16(cat, 3, 0x90);
  ASSERT_NE(p3, nullptr);
  EXPECT_EQ(p3->status, Tile16UsageStatus::kPageOverrideUsed);
  EXPECT_EQ(p3->map_placements, 256);

  const auto* g3 = FindTile16(cat, 3, std::nullopt);
  ASSERT_NE(g3, nullptr);
  EXPECT_EQ(g3->status, Tile16UsageStatus::kPageOverrideUsed);
  EXPECT_EQ(g3->map_placements, 0);

  const auto* g5 = FindTile16(cat, 5);
  ASSERT_NE(g5, nullptr);
  EXPECT_EQ(g5->status, Tile16UsageStatus::kOverlayOrAsmPinned);
  EXPECT_EQ(g5->overlay_users, (std::vector<std::string>{"ov1B"}));

  const auto* g6 = FindTile16(cat, 6);
  ASSERT_NE(g6, nullptr);
  EXPECT_EQ(g6->status, Tile16UsageStatus::kOverlayOrAsmPinned);
  EXPECT_TRUE(g6->asm_pinned);

  const auto* g4 = FindTile16(cat, 4);
  ASSERT_NE(g4, nullptr);
  EXPECT_EQ(g4->status, Tile16UsageStatus::kPresetOnly);

  const auto* g2 = FindTile16(cat, 2);
  ASSERT_NE(g2, nullptr);
  EXPECT_EQ(g2->status, Tile16UsageStatus::kTile32OrphanOnly);

  const auto* g20 = FindTile16(cat, 20);
  ASSERT_NE(g20, nullptr);
  EXPECT_EQ(g20->status, Tile16UsageStatus::kFree);

  // L3: Tile32 pool uses expanded capacity 17728 (NOT 26592).
  EXPECT_EQ(cat.tile32_pool.pool_capacity, 17728);
  EXPECT_EQ(cat.tile32_pool.placed_unique, 2);  // [0,0,0,0] and [1,3,1,1]
  EXPECT_EQ(cat.tile32_pool.free_capacity, 17726);
  EXPECT_TRUE(std::find(cat.tile32_pool.orphan_tile32_ids.begin(),
                        cat.tile32_pool.orphan_tile32_ids.end(),
                        2) != cat.tile32_pool.orphan_tile32_ids.end());

  // L4: `pair_1_3` matches 16 * 16 = 256 placements on map 0x90.
  ASSERT_EQ(cat.formations.size(), 2u);
  EXPECT_EQ(cat.formations[0].id, "pair_1_3");
  EXPECT_EQ(cat.formations[0].placement_count, 256);
  EXPECT_EQ(cat.formations[0].screens, (std::vector<int>{0x90}));
  EXPECT_TRUE(std::find(cat.formations[0].compatible_maps.begin(),
                        cat.formations[0].compatible_maps.end(),
                        0x90) != cat.formations[0].compatible_maps.end());
}

TEST(TileAbstractionCatalogTest,
     ParsesWildcardFormationPresetsAndRejectsMalformedJson) {
  NativeDirectoryFixture fixture;
  SeedRev5FixtureWithTiles(&fixture, {}, {}, {gfx::Tile32(0, 0, 0, 0)}, 0, 0);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  rom.EnableExperimentalPageTile16();

  Overworld ow(&rom, nullptr);
  ASSERT_TRUE(ow.Load(&rom).ok());

  // Place a 2x2 L-corner on map 0x05 matching [-1, 9, 9, 9].
  auto& grid = ow.GetMapTiles(0);
  const int sx = (5 % 8) * 32;
  const int sy = (5 / 8) * 32;
  grid[sx + 4][sy + 4] = 0;
  grid[sx + 5][sy + 4] = 9;
  grid[sx + 4][sy + 5] = 9;
  grid[sx + 5][sy + 5] = 9;

  TileAbstractionCatalogOptions opts;
  opts.resolve_graphics_sources = false;
  opts.presets_json = R"({
    "version": 1,
    "presets": [
      { "id": "l_corner", "name": "L Corner", "width": 2, "height": 2, "tiles": [-1, 9, 9, 9] },
      { "id": "l_corner_2d", "name": "L Corner 2D", "width": 2, "height": 2, "tiles": [[-1, 9], [9, 9]] }
    ]
  })";
  const auto ok_cat = BuildTileAbstractionCatalog(ow, opts);
  ASSERT_TRUE(ok_cat.ok()) << ok_cat.status();
  ASSERT_EQ(ok_cat->formations.size(), 2u);
  EXPECT_EQ(ok_cat->formations[0].placement_count, 1);
  EXPECT_EQ(ok_cat->formations[0].screens, (std::vector<int>{5}));
  EXPECT_EQ(ok_cat->formations[1].placement_count, 1);
  EXPECT_EQ(ok_cat->formations[1].screens, (std::vector<int>{5}));

  opts.presets_json = R"({"version": 99, "presets": []})";
  EXPECT_FALSE(BuildTileAbstractionCatalog(ow, opts).ok());
}

}  // namespace
}  // namespace yaze::zelda3
