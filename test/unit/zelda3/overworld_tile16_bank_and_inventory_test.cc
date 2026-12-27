#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "core/features.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "gtest/gtest.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/overworld_tile16_bank.h"
#include "zelda3/overworld/tile16_inventory.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::zelda3 {
namespace {

using test::native_overworld::NativeDirectoryFixture;

gfx::Tile16 MakeTile(uint16_t t0, uint16_t t1, uint16_t t2, uint16_t t3,
                     uint8_t pal = 2) {
  gfx::Tile16 tile(gfx::TileInfo(t0, pal, false, false, false),
                   gfx::TileInfo(t1, pal, false, false, false),
                   gfx::TileInfo(t2, pal, false, false, false),
                   gfx::TileInfo(t3, pal, false, false, false));
  SyncTile16TilesInfo(&tile);
  return tile;
}

bool SameTile16(const gfx::Tile16& a, const gfx::Tile16& b) {
  for (int q = 0; q < 4; ++q) {
    if (gfx::TileInfoToShort(Tile16QuadrantInfo(a, q)) !=
        gfx::TileInfoToShort(Tile16QuadrantInfo(b, q))) {
      return false;
    }
  }
  return true;
}

// Builds a 4 MiB NativeDirectoryFixture ROM ready for Overworld::Load,
// optionally staging an OOST v1 header and a distinct World-1 Tile16 bank at
// $5A:8000 (PC 0x2D0000).
Rom BuildTestOverworldRom(bool enable_oost_world1) {
  NativeDirectoryFixture fixture;
  if (fixture.bytes.size() < 0x400000) {
    fixture.bytes.resize(0x400000, 0x00);
  }
  // Mark expanded Tile16 flag != 0x0F so non-native paths also see expanded.
  fixture.bytes[kMap16ExpandedFlagPos] = 0x3D;

  // Populate Entry 400 (shared $3D:8000 / World 0 & 2) with recognizable defs.
  const uint32_t w0_pc = fixture.Entry(400).pc_address;
  auto write_tile_bytes = [&](uint32_t base_pc, uint16_t id,
                              const gfx::Tile16& t) {
    const uint32_t off = base_pc + static_cast<uint32_t>(id) * 8u;
    const std::array<uint16_t, 4> words = {
        gfx::TileInfoToShort(t.tile0_), gfx::TileInfoToShort(t.tile1_),
        gfx::TileInfoToShort(t.tile2_), gfx::TileInfoToShort(t.tile3_)};
    for (size_t q = 0; q < 4; ++q) {
      fixture.bytes[off + q * 2] = static_cast<uint8_t>(words[q] & 0xFFu);
      fixture.bytes[off + q * 2 + 1] =
          static_cast<uint8_t>((words[q] >> 8) & 0xFFu);
    }
  };

  // Shared World-0 defs
  write_tile_bytes(w0_pc, 0x010, MakeTile(0x001, 0x002, 0x003, 0x004, 2));
  write_tile_bytes(w0_pc, 0x020, MakeTile(0x010, 0x011, 0x012, 0x013, 3));

  // Collision types table at PC 0x071459:
  //   CHR 0x01D -> 0x64 (Minish Portal)
  //   CHR 0x081, 0x097, 0x0A6 -> 0x65 (Minish-Only)
  //   CHR 0x0A0, 0x083 -> 0x00 (Walkable)
  //   CHR 0x080, 0x090, 0x091 -> 0x01 (Solid)
  fixture.bytes[overworldTilesType + 0x01D] = 0x64;
  fixture.bytes[overworldTilesType + 0x081] = 0x65;
  fixture.bytes[overworldTilesType + 0x097] = 0x65;
  fixture.bytes[overworldTilesType + 0x0A6] = 0x65;
  fixture.bytes[overworldTilesType + 0x080] = 0x01;
  fixture.bytes[overworldTilesType + 0x090] = 0x01;
  fixture.bytes[overworldTilesType + 0x091] = 0x01;
  fixture.bytes[overworldTilesType + 0x180] = 0x50;  // Bush

  // Seed valid empty native sprite and item lists so Overworld::Load succeeds.
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[0x48000] = 0xFF;
  fixture.bytes[overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.Seal();

  if (enable_oost_world1) {
    OostTile16BankHeader hdr;
    hdr.present = true;
    hdr.version = kOostSupportedVersion;
    hdr.flags = kOostFlagWorld1Active | kOostFlagWorld1Split16K;
    hdr.tile16_count = kOostDefaultTile16Count;
    hdr.world_count = kOostDefaultWorldCount;
    hdr.world0_snes = kOostDefaultWorld0Snes;
    hdr.world1_snes = kOostDefaultWorld1Snes;
    hdr.world2_snes = kOostDefaultWorld2Snes;
    hdr.world1_hi_snes = kOostDefaultWorld1HiSnes;
    hdr.world0_pc = kOostDefaultWorld0Pc;
    hdr.world1_pc = kOostDefaultWorld1Pc;
    hdr.world2_pc = kOostDefaultWorld0Pc;
    hdr.world1_hi_pc = kOostDefaultWorld1HiPc;
    auto hdr_bytes = EncodeOostHeaderBytes(hdr);
    EXPECT_TRUE(hdr_bytes.ok()) << hdr_bytes.status();
    if (hdr_bytes.ok()) {
      std::copy(hdr_bytes->begin(), hdr_bytes->end(),
                fixture.bytes.begin() + kOostHeaderPc);
    }

    std::vector<gfx::Tile16> w1_defs(kNumTile16Individual);
    // Distinct World-1 defs across BOTH split half-banks:
    //   Low half ($64:C000 / PC 0x324000, 0x000..0x7FF):
    //     0x010: Meadow grass (distinct from World 0's 0x010!)
    //     0x142: Portal stump ($64 on TL CHR 0x01D)
    //     0x302: Walkable bridge (clean CHRs)
    //     0x330: Mixed-$65 corner trap (TR = 0x081 -> $65, others 0x01)
    //     0x695: Full-$65 Minish bridge (0x097/0x0A6)
    //   High half ($67:C000 / PC 0x33C000, 0x800..0xFFF):
    //     0x800: Cuttable bush (0x180 -> $50)
    //     0x900: Open headroom high-bank tile
    w1_defs[0x010] = MakeTile(0x0A0, 0x083, 0x083, 0x0A0, 2);
    w1_defs[0x142] = MakeTile(0x01D, 0x01E, 0x02D, 0x02E, 6);
    w1_defs[0x302] = MakeTile(0x0A2, 0x0A3, 0x0A2, 0x0A3, 6);
    w1_defs[0x330] = MakeTile(0x080, 0x081, 0x090, 0x091, 2);
    w1_defs[0x695] = MakeTile(0x097, 0x0A6, 0x097, 0x0A6, 6);
    w1_defs[0x800] = MakeTile(0x180, 0x181, 0x190, 0x191, 2);
    w1_defs[0x900] = MakeTile(0x101, 0x102, 0x103, 0x104, 4);
    EXPECT_TRUE(
        WriteOostWorld1TableToBuffer(&fixture.bytes, hdr, w1_defs).ok());
  }

  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  return rom;
}

TEST(OostTile16BankTest, InitializeDedicatedBanksInEitherOrder) {
  for (int first : {1, 2}) {
    auto base = BuildTestOverworldRom(false);
    const auto original = base.vector();
    auto copy = PlanOostBankCopy(base, first);
    ASSERT_TRUE(copy.ok()) << copy.status();
    EXPECT_EQ(base.vector(), original);
    Rom next;
    ASSERT_TRUE(next.LoadFromData(*copy).ok());
    EXPECT_FALSE(PlanOostBankCopy(next, first).ok());
    auto both = PlanOostBankCopy(next, 3 - first);
    ASSERT_TRUE(both.ok()) << both.status();
    auto header = InspectOostTile16Layout(*both);
    ASSERT_TRUE(header.ok() && header->has_value());
    for (auto spans :
         {(**header).World1PcSpans(), (**header).World2PcSpans()}) {
      size_t offset = (**header).world0_pc;
      for (auto [begin, end] : spans) {
        EXPECT_TRUE(std::equal(both->begin() + begin, both->begin() + end,
                               original.begin() + offset));
        offset += end - begin;
      }
    }
    auto occupied = original;
    occupied[first == 1 ? kOostDefaultWorld1HiPc : kOostDefaultWorld2LoPc] =
        0x42;
    ASSERT_TRUE(base.LoadFromData(occupied).ok());
    EXPECT_FALSE(PlanOostBankCopy(base, first).ok());
  }
}

TEST(OostTile16BankTest, AbsentOnLegacyRomReturnsNullopt) {
  Rom rom;
  std::vector<uint8_t> bytes(0x200000, 0xFF);
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto parsed = InspectOostHeader(rom);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_FALSE(parsed->has_value());
}

TEST(OostTile16BankTest, WriteAndInspectRoundTripMatchesExactBinaryLayout) {
  Rom rom;
  std::vector<uint8_t> bytes(0x400000, 0xFF);
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  OostTile16BankHeader hdr;
  hdr.present = true;
  hdr.version = 1;
  hdr.flags = kOostFlagWorld1Active | kOostFlagWorld1Split16K;
  hdr.tile16_count = 0x1000;
  hdr.world_count = 3;
  hdr.world0_snes = 0x003D8000;
  hdr.world1_snes = 0x0064C000;
  hdr.world2_snes = 0x003D8000;
  hdr.world1_hi_snes = 0x0067C000;

  ASSERT_TRUE(WriteOostHeader(&rom, hdr).ok());

  // Verify raw bytes at PC 0x07FF10 ($0F:FF10) match Oracle ASM byte-for-byte.
  const uint8_t* raw = rom.data() + kOostHeaderPc;
  EXPECT_EQ(raw[0x00], 'O');
  EXPECT_EQ(raw[0x01], 'O');
  EXPECT_EQ(raw[0x02], 'S');
  EXPECT_EQ(raw[0x03], 'T');
  EXPECT_EQ(raw[0x04], 0x01);
  EXPECT_EQ(raw[0x05], 0x00);
  EXPECT_EQ(raw[0x06], 0x05);  // WORLD1_ACTIVE | WORLD1_SPLIT_16K
  EXPECT_EQ(raw[0x07], 0x00);
  EXPECT_EQ(raw[0x08], 0x00);
  EXPECT_EQ(raw[0x09], 0x10);
  EXPECT_EQ(raw[0x0A], 0x03);
  EXPECT_EQ(raw[0x0B], 0x00);
  EXPECT_EQ(raw[0x0C], 0x00);
  EXPECT_EQ(raw[0x0D], 0x80);
  EXPECT_EQ(raw[0x0E], 0x3D);
  EXPECT_EQ(raw[0x0F], 0x00);
  EXPECT_EQ(raw[0x10], 0x00);
  EXPECT_EQ(raw[0x11], 0xC0);
  EXPECT_EQ(raw[0x12], 0x64);
  EXPECT_EQ(raw[0x13], 0x00);
  EXPECT_EQ(raw[0x14], 0x00);
  EXPECT_EQ(raw[0x15], 0x80);
  EXPECT_EQ(raw[0x16], 0x3D);
  EXPECT_EQ(raw[0x17], 0x00);
  EXPECT_EQ(raw[0x18], 0x00);
  EXPECT_EQ(raw[0x19], 0xC0);
  EXPECT_EQ(raw[0x1A], 0x67);
  EXPECT_EQ(raw[0x1B], 0x00);
  for (size_t i = 0x1C; i < 0x20; ++i) {
    EXPECT_EQ(raw[i], 0x00);
  }

  auto parsed_or = InspectOostHeader(rom);
  ASSERT_TRUE(parsed_or.ok()) << parsed_or.status();
  ASSERT_TRUE(parsed_or->has_value());
  const auto& parsed = **parsed_or;
  EXPECT_TRUE(parsed.world1_active());
  EXPECT_TRUE(parsed.world1_split_16k());
  EXPECT_FALSE(parsed.world2_active());
  EXPECT_EQ(parsed.world0_pc, 0x1E8000u);
  EXPECT_EQ(parsed.world1_pc, 0x324000u);
  EXPECT_EQ(parsed.world1_hi_pc, 0x33C000u);
  EXPECT_EQ(parsed.TablePcForWorld(0, 0x78000), 0x1E8000u);
  EXPECT_EQ(parsed.TablePcForWorld(1, 0x78000), 0x324000u);
  EXPECT_EQ(parsed.TablePcForWorld(2, 0x78000), 0x1E8000u);
  const auto spans = parsed.World1PcSpans();
  ASSERT_EQ(spans.size(), 2u);
  EXPECT_EQ(spans[0], std::make_pair(0x324000u, 0x328000u));
  EXPECT_EQ(spans[1], std::make_pair(0x33C000u, 0x340000u));
}

TEST(OostTile16BankTest, InactiveWorld1FlagFallsBackToSharedBank) {
  Rom rom;
  std::vector<uint8_t> bytes(0x400000, 0x00);
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  OostTile16BankHeader hdr;
  hdr.present = true;
  hdr.flags = 0x0000;  // WORLD1_ACTIVE cleared -> fallback to $3D:8000
  ASSERT_TRUE(WriteOostHeader(&rom, hdr).ok());

  auto parsed_or = InspectOostHeader(rom);
  ASSERT_TRUE(parsed_or.ok()) << parsed_or.status();
  ASSERT_TRUE(parsed_or->has_value());
  EXPECT_FALSE((*parsed_or)->world1_active());
  EXPECT_EQ((*parsed_or)->TablePcForWorld(1, 0x78000), 0x1E8000u);
}

TEST(OostTile16BankTest, RejectsMalformedVersionFlagsAndOutOfBoundsPointers) {
  Rom rom;
  std::vector<uint8_t> bytes(0x200000, 0x00);  // 2 MiB: too small for $5A:8000
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  OostTile16BankHeader hdr;
  hdr.present = true;
  hdr.flags = kOostFlagWorld1Active;
  ASSERT_TRUE(WriteOostHeader(&rom, hdr).ok());
  // $5A:8000 -> PC 0x2D0000 exceeds 2 MiB ROM!
  EXPECT_FALSE(InspectOostHeader(rom).ok());

  // Resize to 4 MiB, then corrupt version byte -> must fail closed.
  bytes.resize(0x400000, 0x00);
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  ASSERT_TRUE(WriteOostHeader(&rom, hdr).ok());
  ASSERT_TRUE(rom.WriteByte(kOostHeaderPc + 0x04, 0x02).ok());
  EXPECT_FALSE(InspectOostHeader(rom).ok());

  // Restore version 1, set unsupported flag bit (bit 4) -> must fail closed.
  ASSERT_TRUE(WriteOostHeader(&rom, hdr).ok());
  ASSERT_TRUE(rom.WriteByte(kOostHeaderPc + 0x06, 0x11).ok());
  EXPECT_FALSE(InspectOostHeader(rom).ok());
}

TEST(OostTile16BankTest,
     RejectsOverlappingDedicatedBanksBeforeEditingOrSaving) {
  const auto good = BuildTestOverworldRom(/*enable_oost_world1=*/true);
  const auto original = InspectOostHeader(good);
  ASSERT_TRUE(original.ok() && original->has_value());
  const auto native = good.InspectLyraLayout();
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(native));
  const auto entry_400 =
      std::find_if(native.entries.begin(), native.entries.end(),
                   [](const auto& row) { return row.id == 400; });
  ASSERT_NE(entry_400, native.entries.end());
  const auto check = [&](const OostTile16BankHeader& header) {
    const auto encoded = EncodeOostHeaderBytes(header);
    ASSERT_TRUE(encoded.ok());
    auto input = good.vector();
    std::copy(encoded->begin(), encoded->end(), input.begin() + kOostHeaderPc);
    Rom malformed;
    ASSERT_TRUE(malformed.LoadFromData(input).ok());
    EXPECT_FALSE(InspectOostHeader(malformed).ok());
    auto candidate = input;
    candidate[kOostDefaultWorld1Pc] ^= 1;
    EXPECT_FALSE(
        malformed.CommitNativeTerrainImage(input, std::move(candidate)).ok());
    EXPECT_EQ(malformed.vector(), input);
  };

  auto header = **original;
  header.world1_hi_snes = header.world1_snes + 8;
  check(header);
  header = **original;
  header.world1_hi_snes = header.world0_snes + 8;
  check(header);
  header = **original;
  header.world1_hi_snes = entry_400->snes_address + 8;
  check(header);
  header = **original;
  header.world1_hi_snes = kOostHeaderSnes - 8;
  check(header);
  header = **original;
  header.flags |= kOostFlagWorld2Active;
  header.world2_snes = header.world1_hi_snes + 8;
  check(header);
  header = **original;
  header.flags &= ~kOostFlagWorld1Split16K;
  header.world1_snes = header.world0_snes + 8;
  check(header);
}

TEST(OostTile16BankTest, OverworldLoadsAndIsolatesWorld1BankRoundTrip) {
  Rom rom = BuildTestOverworldRom(/*enable_oost_world1=*/true);

  Overworld ow(&rom);
  ASSERT_TRUE(ow.Load(&rom).ok());
  ASSERT_TRUE(ow.HasWorld1Tile16Bank());
  EXPECT_TRUE(ow.HasDedicatedWorldTile16(1));
  EXPECT_FALSE(ow.HasDedicatedWorldTile16(0));
  EXPECT_FALSE(ow.HasDedicatedWorldTile16(2));

  // Verify World 0 ($00), World 1 ($40), and World 2 ($80) read their own banks
  const auto lw_defs = ow.Tiles16ForMap(0x00);
  const auto dw_defs = ow.Tiles16ForMap(0x40);
  const auto sw_defs = ow.Tiles16ForMap(0x80);
  EXPECT_TRUE(
      SameTile16(lw_defs[0x010], MakeTile(0x001, 0x002, 0x003, 0x004, 2)));
  EXPECT_TRUE(
      SameTile16(dw_defs[0x010], MakeTile(0x0A0, 0x083, 0x083, 0x0A0, 2)));
  EXPECT_TRUE(
      SameTile16(sw_defs[0x010], MakeTile(0x001, 0x002, 0x003, 0x004, 2)));

  // Edit BOTH low-half (0x302 -> $64:C000) and high-half (0x900 -> $67:C000)
  // World-1 Tile16 entries and verify split 2x16 KiB round-trip isolation!
  const auto edited_w1_lo = MakeTile(0x0B0, 0x0B1, 0x0B2, 0x0B3, 5);
  const auto edited_w1_hi = MakeTile(0x1C0, 0x1C1, 0x1C2, 0x1C3, 6);
  (*ow.mutable_tiles16_for_world(1))[0x302] = edited_w1_lo;
  (*ow.mutable_tiles16_for_world(1))[0x900] = edited_w1_hi;

  ASSERT_TRUE(ow.oost_header().has_value());
  {
    auto& flags = core::FeatureFlags::get();
    const auto saved_flags = flags;
    absl::Cleanup restore([&]() { flags = saved_flags; });
    flags.overworld.kSaveOverworldMaps = true;
    flags.overworld.kSaveOverworldProperties = false;
    flags.overworld.kSaveOverworldSprites = false;
    flags.overworld.kSaveOverworldEntrances = false;
    flags.overworld.kSaveOverworldExits = false;
    flags.overworld.kSaveOverworldItems = false;
    flags.kSaveAllPalettes = false;
    flags.kSaveGfxGroups = false;
    const auto save_status = ow.SaveNativeTerrain();
    ASSERT_TRUE(save_status.ok()) << save_status;
  }

  // Reopen in fresh Overworld and confirm BOTH low & high split half-banks
  // persisted while World-0 ($3D:8000) was untouched.
  Overworld reopened(&rom);
  ASSERT_TRUE(reopened.Load(&rom).ok());
  EXPECT_TRUE(SameTile16(reopened.tiles16_for_world(1)[0x302], edited_w1_lo));
  EXPECT_TRUE(SameTile16(reopened.tiles16_for_world(1)[0x900], edited_w1_hi));
  EXPECT_TRUE(SameTile16(reopened.tiles16_for_world(0)[0x010],
                         MakeTile(0x001, 0x002, 0x003, 0x004, 2)));
}

TEST(Tile16InventoryTest, ParsesCanonicalAbyssCatalogJson) {
  const std::string json_text = R"json({
    "schema_version": 1,
    "world_scope": "abyss_world1",
    "oost_meta_snes": "$0FFF10",
    "tile16_bank_snes": "$64C000",
    "tile16_bank_pc": "0x324000",
    "categories": [
      {"id": "ground_paths", "label": "Ground & Paths", "range_start": "0x000", "range_end": "0x0FF", "hazard_policy": "clean"},
      {"id": "bridges_minish", "label": "Minish Bridges", "range_start": "0x380", "range_end": "0x3FF", "hazard_policy": "minish_65_only"}
    ],
    "tiles": [
      {
        "tile16_id": "0x302",
        "category": "bridges_walkable",
        "subcategory": "wood_plank_vertical",
        "name": "abyss_wood_bridge_v_walkable",
        "yaze_label": "Bridge: Wood V (Walkable)",
        "tile_types_4quads": ["0x00", "0x00", "0x00", "0x00"],
        "walkable_gbc_link": true,
        "walkable_minish_only": false,
        "portal_flag": false,
        "art_source": "oosg_w1_0xDF",
        "required_gfx_slots": [3, 4],
        "pinned": false
      },
      {
        "tile16_id": "$142",
        "category": "stumps_portal",
        "name": "abyss_minish_portal_stump",
        "yaze_label": "PORTAL: Minish Stump ($64)",
        "portal_flag": true,
        "pinned": true,
        "pin_sources": ["Bank1B", "ov58"]
      }
    ]
})json";

  auto cat_or = ParseTile16CatalogJson(json_text, "abyss_tile16_catalog.json");
  ASSERT_TRUE(cat_or.ok()) << cat_or.status();
  const auto& cat = *cat_or;
  EXPECT_EQ(cat.schema_version, 1);
  EXPECT_EQ(cat.world_scope, "abyss_world1");
  EXPECT_EQ(cat.oost_meta_snes, "$0FFF10");
  ASSERT_EQ(cat.categories.size(), 2u);
  EXPECT_EQ(cat.categories[1].range_start, 0x380);
  EXPECT_EQ(cat.categories[1].range_end, 0x3FF);

  const auto* bridge = cat.Find(0x302);
  ASSERT_NE(bridge, nullptr);
  EXPECT_EQ(bridge->yaze_label, "Bridge: Wood V (Walkable)");
  EXPECT_EQ(bridge->category, "bridges_walkable");
  EXPECT_EQ(bridge->art_source, "oosg_w1_0xDF");
  EXPECT_FALSE(bridge->portal_flag);
  ASSERT_EQ(bridge->required_gfx_slots.size(), 2u);
  EXPECT_EQ(bridge->required_gfx_slots[0], 3);
  EXPECT_EQ(bridge->required_gfx_slots[1], 4);

  const auto* portal = cat.Find(0x142);
  ASSERT_NE(portal, nullptr);
  EXPECT_TRUE(portal->portal_flag);
  EXPECT_TRUE(portal->pinned);
  ASSERT_EQ(portal->pin_sources.size(), 2u);
}

TEST(Tile16InventoryTest, ComputesCountsHazardsPinsFiltersAndSorts) {
  Rom rom = BuildTestOverworldRom(/*enable_oost_world1=*/true);
  Overworld ow(&rom);
  ASSERT_TRUE(ow.Load(&rom).ok());

  // Clear all world grids to 0x000, then stamp known frequencies.
  for (int w = 0; w < 3; ++w) {
    auto& grid = ow.GetMapTiles(w);
    for (auto& col : grid) {
      std::fill(col.begin(), col.end(), 0x0000);
    }
  }
  // Light World map 0x00: stamp 0x010 x 5
  auto& lw = ow.GetMapTiles(0);
  for (int i = 0; i < 5; ++i)
    lw[i][0] = 0x010;
  // Eon Abyss (DW) map 0x40 (local 0 -> x=0..31, y=0..31):
  //   0x695 (full $65 bridge) x 12
  //   0x330 (mixed $65 trap)  x 7
  //   0x142 ($64 portal)      x 3
  //   0x800 (cuttable bush)   x 1 (single-use)
  //   0x302 (walkable bridge) x 0 (unused)
  auto& dw = ow.GetMapTiles(1);
  for (int i = 0; i < 12; ++i)
    dw[i][0] = 0x695;
  for (int i = 0; i < 7; ++i)
    dw[i][1] = 0x330;
  for (int i = 0; i < 3; ++i)
    dw[i][2] = 0x142;
  dw[0][3] = 0x800;

  Tile16Catalog catalog;
  catalog.world_scope = "abyss_world1";
  catalog.tiles[0x302] = {.tile16_id = 0x302,
                          .category = "bridges_walkable",
                          .yaze_label = "Walkable Bridge"};
  catalog.tiles[0x800] = {.tile16_id = 0x800,
                          .category = "props_interactable",
                          .yaze_label = "Cuttable Bush",
                          .pinned = true,
                          .pin_sources = {"Bank1B"}};

  Tile16InventoryBuildOptions opts;
  opts.target_world = 1;
  opts.selected_map_id = 0x40;
  opts.catalog = &catalog;
  opts.external_pins[0x142] = {"ov58"};

  auto report_or = BuildTile16Inventory(ow, opts);
  ASSERT_TRUE(report_or.ok()) << report_or.status();
  const auto& r = *report_or;

  EXPECT_TRUE(r.oost_present);
  EXPECT_TRUE(r.oost_world1_active);
  EXPECT_EQ(r.entries[0x695].world_counts[1], 12);
  EXPECT_EQ(r.entries[0x695].selected_map_count, 12);
  EXPECT_TRUE(r.entries[0x695].hazard_minish_65);
  EXPECT_FALSE(r.entries[0x695].hazard_minish_mixed);

  EXPECT_EQ(r.entries[0x330].world_counts[1], 7);
  EXPECT_TRUE(r.entries[0x330].hazard_minish_65);
  EXPECT_TRUE(r.entries[0x330].hazard_minish_mixed);

  EXPECT_EQ(r.entries[0x142].world_counts[1], 3);
  EXPECT_TRUE(r.entries[0x142].hazard_portal_64);
  EXPECT_TRUE(r.entries[0x142].asm_pinned);

  EXPECT_EQ(r.entries[0x800].world_counts[1], 1);
  EXPECT_TRUE(r.entries[0x800].asm_pinned);
  EXPECT_EQ(r.entries[0x800].label, "Cuttable Bush");

  EXPECT_EQ(r.entries[0x302].world_counts[1], 0);
  EXPECT_EQ(r.entries[0x302].category, "bridges_walkable");

  // Filter: DW used sorted Freq High -> Low
  Tile16InventoryQuery q;
  q.scope = Tile16InventoryScope::kWorld1;
  q.sort = Tile16InventorySort::kFreqHighToLow;
  q.usage = Tile16InventoryUsageFilter::kUsedOnly;
  const auto used_desc = FilterAndSortTile16Inventory(r, q);
  // 0x000 has most (background fill), then 0x695(12), 0x330(7), 0x142(3), 0x800(1)
  ASSERT_GE(used_desc.size(), 5u);
  EXPECT_EQ(r.entries[used_desc[0]].tile_id, 0x000);
  EXPECT_EQ(r.entries[used_desc[1]].tile_id, 0x695);
  EXPECT_EQ(r.entries[used_desc[2]].tile_id, 0x330);
  EXPECT_EQ(r.entries[used_desc[3]].tile_id, 0x142);
  EXPECT_EQ(r.entries[used_desc[4]].tile_id, 0x800);

  // Filter: $64 Portal Only
  Tile16InventoryQuery q_portal;
  q_portal.hazard = Tile16HazardFilter::kPortal64Only;
  const auto portals = FilterAndSortTile16Inventory(r, q_portal);
  ASSERT_EQ(portals.size(), 1u);
  EXPECT_EQ(r.entries[portals[0]].tile_id, 0x142);

  // Filter: ASM-Pinned Only
  Tile16InventoryQuery q_pins;
  q_pins.pin = Tile16PinFilter::kPinnedOnly;
  const auto pinned = FilterAndSortTile16Inventory(r, q_pins);
  ASSERT_EQ(pinned.size(), 2u);
}

TEST(Tile16InventoryTest, JoinsTerrainMaterialTagsAndDuplicateFilter) {
  Rom rom = BuildTestOverworldRom(/*enable_oost_world1=*/true);
  Overworld ow(&rom);
  ASSERT_TRUE(ow.Load(&rom).ok());

  std::map<int, core::TerrainTileAnnotation> terrain;
  terrain[0x302] = {.entry_id = "bridge.wood",
                    .name = "Wood bridge",
                    .category = "ground",
                    .review_state = "reviewed",
                    .tags = {"bridge", "wood"}};
  terrain[0x800] = {.entry_id = "bush.cut",
                    .name = "Cuttable bush",
                    .category = "props",
                    .review_state = "suggested",
                    .tags = {"bush"}};

  Tile16InventoryBuildOptions opts;
  opts.target_world = 1;
  opts.selected_map_id = 0x40;
  opts.terrain_by_tile = &terrain;
  auto report_or = BuildTile16Inventory(ow, opts);
  ASSERT_TRUE(report_or.ok()) << report_or.status();
  auto report = std::move(*report_or);
  EXPECT_TRUE(report.terrain_catalog_loaded);
  EXPECT_EQ(report.terrain_matched_tiles, 2);
  EXPECT_TRUE(report.entries[0x302].has_terrain);
  EXPECT_EQ(report.entries[0x302].label, "Wood bridge");

  Tile16InventoryQuery q_tag;
  q_tag.material_tag = "bridge";
  const auto tagged = FilterAndSortTile16Inventory(report, q_tag);
  ASSERT_EQ(tagged.size(), 1u);
  EXPECT_EQ(report.entries[tagged[0]].tile_id, 0x302);

  std::vector<Tile16DuplicateGroupSummary> groups;
  groups.push_back({.canonical_id = 0x302,
                    .same_tile_types = true,
                    .member_ids = {0x302, 0x800},
                    .retireable_ids = {0x800}});
  AttachTile16DuplicateSummaries(&report, std::move(groups));
  EXPECT_TRUE(report.entries[0x800].is_retireable_duplicate);
  EXPECT_EQ(report.entries[0x800].duplicate_canonical_id, 0x302);

  Tile16InventoryQuery q_dupes;
  q_dupes.duplicates = Tile16DuplicateFilter::kRetireableOnly;
  const auto retireable = FilterAndSortTile16Inventory(report, q_dupes);
  ASSERT_EQ(retireable.size(), 1u);
  EXPECT_EQ(report.entries[retireable[0]].tile_id, 0x800);
}

TEST(Tile16SwapTest, CatalogPackingRejectsOverflowAndKeepsPinnedIDs) {
  Rom rom = BuildTestOverworldRom(true);
  Overworld ow(&rom);
  ASSERT_TRUE(ow.Load(&rom).ok());
  auto& grid = ow.GetMapTiles(1);
  for (auto& col : grid)
    std::fill(col.begin(), col.end(), 0x695);
  grid[0][0] = 0x302;
  grid[0][1] = 0x303;
  grid[256][0] = 0x789;
  const auto tile_before = ow.tiles16_for_world(1)[0x695];
  const auto before = grid;
  Tile16Catalog catalog;
  catalog.world_scope = "abyss_world1";
  catalog.categories.push_back(
      {.id = "bridge", .range_start = 0x302, .range_end = 0x303});
  std::map<uint16_t, std::set<std::string>> pins = {{0x302, {"ASM"}}};
  EXPECT_FALSE(PackWorld1Tile16Catalog(ow, catalog, pins).ok());
  catalog.tiles[0x695].category = "bridge";
  catalog.tiles[0x303].category = "bridge";
  EXPECT_FALSE(PackWorld1Tile16Catalog(ow, catalog, pins).ok());
  EXPECT_EQ(grid, before);
  catalog.categories[0].range_end = 0x304;
  auto packed = PackWorld1Tile16Catalog(ow, catalog, pins);
  ASSERT_TRUE(packed.ok()) << packed.status();
  EXPECT_EQ(grid[0][0], 0x302);
  EXPECT_EQ(grid[0][1], 0x303);
  EXPECT_EQ(grid[0][2], 0x304);
  EXPECT_EQ(grid[255][255], 0x304);
  EXPECT_EQ(grid[256][0], 0x789);
  {
    auto& flags = core::FeatureFlags::get();
    const auto saved_flags = flags;
    absl::Cleanup restore([&]() { flags = saved_flags; });
    flags.overworld.kSaveOverworldMaps = true;
    flags.overworld.kSaveOverworldProperties = false;
    flags.overworld.kSaveOverworldSprites = false;
    flags.overworld.kSaveOverworldEntrances = false;
    flags.overworld.kSaveOverworldExits = false;
    flags.overworld.kSaveOverworldItems = false;
    flags.kSaveAllPalettes = false;
    flags.kSaveGfxGroups = false;
    const auto save_status = ow.SaveNativeTerrain();
    ASSERT_TRUE(save_status.ok()) << save_status;
  }

  Overworld reopened(&rom);
  ASSERT_TRUE(reopened.Load(&rom).ok());
  EXPECT_EQ(reopened.GetMapTiles(1)[0][2], 0x304);
  EXPECT_TRUE(SameTile16(tile_before, reopened.tiles16_for_world(1)[0x304]));
}

TEST(Tile16SwapTest, SafeSwapRemapRelocateGuardsAndUndoRedo) {
  Rom rom = BuildTestOverworldRom(/*enable_oost_world1=*/true);
  Overworld ow(&rom);
  ASSERT_TRUE(ow.Load(&rom).ok());

  for (int w = 0; w < 3; ++w) {
    for (auto& col : ow.GetMapTiles(w)) {
      std::fill(col.begin(), col.end(), 0x0000);
    }
  }
  // Place 0x695 (4 cells) and 0x302 (2 cells) on DW map 0x40; place 0x695 on
  // LW map 0x00 (3 cells) to verify World-1 isolation.
  auto& lw = ow.GetMapTiles(0);
  lw[0][0] = 0x695;
  lw[1][0] = 0x695;
  lw[2][0] = 0x695;

  auto& dw = ow.GetMapTiles(1);
  dw[0][0] = 0x695;
  dw[1][0] = 0x695;
  dw[2][0] = 0x695;
  dw[3][0] = 0x695;
  dw[4][0] = 0x302;
  dw[5][0] = 0x302;

  const auto orig_w0_695 = ow.tiles16_for_world(0)[0x695];
  const auto orig_w1_695 = ow.tiles16_for_world(1)[0x695];
  const auto orig_w1_302 = ow.tiles16_for_world(1)[0x302];

  // 1. Cross-bank kAllWorlds definition swap MUST be rejected when OOST W1 active
  Tile16SwapRequest bad_all;
  bad_all.tile_a = 0x695;
  bad_all.tile_b = 0x302;
  bad_all.mode = Tile16SwapMode::kSwapBoth;
  bad_all.scope = Tile16SwapScope::kAllWorlds;
  EXPECT_FALSE(PreviewTile16Swap(ow, bad_all).ok());

  // 2. ASM-pin guard blocks definition mutation unless allow_pinned=true
  Tile16SwapRequest pinned_req;
  pinned_req.tile_a = 0x695;
  pinned_req.tile_b = 0x302;
  pinned_req.mode = Tile16SwapMode::kSwapBoth;
  pinned_req.scope = Tile16SwapScope::kWorld;
  pinned_req.target_world = 1;
  pinned_req.external_pins[0x695] = {"Bank1B"};
  auto pin_preview = PreviewTile16Swap(ow, pinned_req);
  ASSERT_TRUE(pin_preview.ok());
  EXPECT_TRUE(pin_preview->has_pin_warning);
  EXPECT_TRUE(pin_preview->has_hazard_warning);  // 0x695 is $65 Minish!
  EXPECT_TRUE(pin_preview->requires_force);
  EXPECT_EQ(pin_preview->affected_a_cells, 4);
  EXPECT_EQ(pin_preview->affected_b_cells, 2);
  EXPECT_EQ(pin_preview->total_affected_cells, 6);
  EXPECT_FALSE(ApplyTile16Swap(&ow, pinned_req).ok());

  Tile16SwapRequest refs = pinned_req;
  refs.mode = Tile16SwapMode::kSwapReferencesOnly;
  refs.external_pins.clear();
  refs.external_pins[0x302] = {"target"};
  EXPECT_FALSE(ApplyTile16Swap(&ow, refs).ok());
  refs.external_pins.clear();
  auto subset = refs;
  subset.selected_maps = std::set<int>{};
  EXPECT_FALSE(PreviewTile16Swap(ow, subset).ok());
  subset.selected_maps = std::set<int>{0x40, 0x01};
  EXPECT_FALSE(PreviewTile16Swap(ow, subset).ok());
  subset.selected_maps = std::set<int>{0x41, 0x42};
  const auto outside = PreviewTile16Swap(ow, subset);
  ASSERT_TRUE(outside.ok()) << outside.status();
  EXPECT_EQ(outside->total_affected_cells, 0);
  subset.selected_maps->insert(0x40);
  subset.mode = Tile16SwapMode::kSwapBoth;
  EXPECT_FALSE(PreviewTile16Swap(ow, subset).ok());
  subset.mode = Tile16SwapMode::kRemapReferences;
  std::swap(subset.tile_a, subset.tile_b);
  const auto selected = PreviewTile16Swap(ow, subset);
  ASSERT_TRUE(selected.ok()) << selected.status();
  EXPECT_EQ(selected->total_affected_cells, 2);
  subset.reject_hazard_target = true;
  EXPECT_FALSE(ApplyTile16Swap(&ow, subset).ok());
  const auto preview = PreviewTile16Swap(ow, refs);
  ASSERT_TRUE(preview.ok()) << preview.status();
  EXPECT_FALSE(preview->modifies_definitions);
  EXPECT_EQ(preview->total_affected_cells, 6);
  const auto exchanged = ApplyTile16Swap(&ow, refs);
  ASSERT_TRUE(exchanged.ok()) << exchanged.status();
  EXPECT_EQ(ow.GetMapTiles(1)[0][0], 0x302);
  EXPECT_EQ(ow.GetMapTiles(1)[4][0], 0x695);
  EXPECT_EQ(ow.GetMapTiles(0)[0][0], 0x695);
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x695], orig_w1_695));
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x302], orig_w1_302));
  ASSERT_TRUE(UndoTile16Swap(&ow, *exchanged).ok());
  EXPECT_EQ(ow.GetMapTiles(1)[0][0], 0x695);
  EXPECT_EQ(ow.GetMapTiles(1)[4][0], 0x302);

  // 3. Swap Both (Defs + Refs) on World 1 with allow_pinned=true
  pinned_req.allow_pinned = true;
  auto undo_or = ApplyTile16Swap(&ow, pinned_req);
  ASSERT_TRUE(undo_or.ok()) << undo_or.status();
  const auto& undo_rec = *undo_or;

  // World-1 defs traded, World-1 cells traded, World-0 100% untouched!
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x695], orig_w1_302));
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x302], orig_w1_695));
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(0)[0x695], orig_w0_695));
  EXPECT_EQ(ow.GetMapTiles(1)[0][0], 0x302);
  EXPECT_EQ(ow.GetMapTiles(1)[4][0], 0x695);
  EXPECT_EQ(ow.GetMapTiles(0)[0][0], 0x695);

  // 4. Undo restores defs + map cells identically; Redo re-applies cleanly
  ASSERT_TRUE(UndoTile16Swap(&ow, undo_rec).ok());
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x695], orig_w1_695));
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x302], orig_w1_302));
  EXPECT_EQ(ow.GetMapTiles(1)[0][0], 0x695);
  EXPECT_EQ(ow.GetMapTiles(1)[4][0], 0x302);

  ASSERT_TRUE(RedoTile16Swap(&ow, undo_rec).ok());
  EXPECT_EQ(ow.GetMapTiles(1)[0][0], 0x302);
  EXPECT_EQ(ow.GetMapTiles(1)[4][0], 0x695);
  ASSERT_TRUE(UndoTile16Swap(&ow, undo_rec).ok());

  // 5. Remap References Only (0x695 -> 0x302) leaves definitions intact
  Tile16SwapRequest remap_req;
  remap_req.tile_a = 0x695;
  remap_req.tile_b = 0x302;
  remap_req.mode = Tile16SwapMode::kRemapReferences;
  remap_req.scope = Tile16SwapScope::kSingleMap;
  remap_req.target_map_id = 0x40;
  auto remap_undo = ApplyTile16Swap(&ow, remap_req);
  ASSERT_TRUE(remap_undo.ok()) << remap_undo.status();
  EXPECT_FALSE(remap_undo->definitions_changed);
  EXPECT_EQ(remap_undo->cell_changes.size(), 4u);
  EXPECT_EQ(ow.GetMapTiles(1)[0][0], 0x302);
  EXPECT_EQ(ow.GetMapTiles(1)[4][0], 0x302);
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x695], orig_w1_695));
  ASSERT_TRUE(UndoTile16Swap(&ow, *remap_undo).ok());
  EXPECT_EQ(ow.GetMapTiles(1)[0][0], 0x695);

  // 6. Relocate (0x695 -> unused 0x305 with clear_source_on_relocate)
  Tile16SwapRequest reloc_req;
  reloc_req.tile_a = 0x695;
  reloc_req.tile_b = 0x305;
  reloc_req.mode = Tile16SwapMode::kRelocate;
  reloc_req.scope = Tile16SwapScope::kWorld;
  reloc_req.target_world = 1;
  reloc_req.clear_source_on_relocate = true;
  auto reloc_undo = ApplyTile16Swap(&ow, reloc_req);
  ASSERT_TRUE(reloc_undo.ok()) << reloc_undo.status();
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x305], orig_w1_695));
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x695], gfx::Tile16()));
  EXPECT_EQ(ow.GetMapTiles(1)[0][0], 0x305);
  ASSERT_TRUE(UndoTile16Swap(&ow, *reloc_undo).ok());
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(1)[0x695], orig_w1_695));
  EXPECT_EQ(ow.GetMapTiles(1)[0][0], 0x695);
}

TEST(OverworldTile16BankTest, OostWorld2Split16KHeaderRoundTripAndGuards) {
  auto stage = [](const OostTile16BankHeader& hdr) -> Rom {
    Rom base = BuildTestOverworldRom(/*enable_oost_world1=*/true);
    std::vector<uint8_t> bytes = base.vector();
    auto hdr_bytes = EncodeOostHeaderBytes(hdr);
    EXPECT_TRUE(hdr_bytes.ok()) << hdr_bytes.status();
    if (hdr_bytes.ok()) {
      std::copy(hdr_bytes->begin(), hdr_bytes->end(),
                bytes.begin() + kOostHeaderPc);
    }
    Rom out;
    EXPECT_TRUE(out.LoadFromData(bytes).ok());
    return out;
  };

  OostTile16BankHeader hdr;
  hdr.present = true;
  hdr.version = kOostSupportedVersion;
  hdr.flags = kOostFlagWorld1Active | kOostFlagWorld2Active |
              kOostFlagWorld1Split16K | kOostFlagWorld2Split16K;
  hdr.tile16_count = kOostDefaultTile16Count;
  hdr.world_count = kOostDefaultWorldCount;
  hdr.world0_snes = kOostDefaultWorld0Snes;
  hdr.world1_snes = kOostDefaultWorld1Snes;
  hdr.world2_snes = kOostDefaultWorld2LoSnes;
  hdr.world1_hi_snes = kOostDefaultWorld1HiSnes;
  hdr.world2_hi_snes = kOostDefaultWorld2HiSnes;
  Rom rom = stage(hdr);

  auto parsed_or = InspectOostHeader(rom);
  ASSERT_TRUE(parsed_or.ok()) << parsed_or.status();
  ASSERT_TRUE(parsed_or->has_value());
  const auto& parsed = **parsed_or;
  EXPECT_TRUE(parsed.world1_active());
  EXPECT_TRUE(parsed.world1_split_16k());
  EXPECT_TRUE(parsed.world2_active());
  EXPECT_TRUE(parsed.world2_split_16k());
  EXPECT_EQ(parsed.world2_snes, kOostDefaultWorld2LoSnes);
  EXPECT_EQ(parsed.world2_hi_snes, kOostDefaultWorld2HiSnes);
  EXPECT_EQ(parsed.world2_pc, kOostDefaultWorld2LoPc);
  EXPECT_EQ(parsed.world2_hi_pc, kOostDefaultWorld2HiPc);
  const auto w2_spans = parsed.World2PcSpans();
  ASSERT_EQ(w2_spans.size(), 2u);
  EXPECT_EQ(w2_spans[0], std::make_pair(0x10C000u, 0x110000u));
  EXPECT_EQ(w2_spans[1], std::make_pair(0x124000u, 0x128000u));
  EXPECT_EQ(FormatTile16BankLabel(*parsed_or, 2, true),
            "World 2 OOST ($21:C000/$24:C000)");

  // Missing world2_hi_snes while WORLD2_SPLIT_16K is set must fail closed.
  OostTile16BankHeader bad_missing_hi = hdr;
  bad_missing_hi.world2_hi_snes = 0u;
  EXPECT_FALSE(InspectOostHeader(stage(bad_missing_hi)).ok());

  // Overlapping World-2 hi against World-1 lo must fail closed.
  OostTile16BankHeader bad_overlap = hdr;
  bad_overlap.world2_hi_snes = kOostDefaultWorld1Snes;
  EXPECT_FALSE(InspectOostHeader(stage(bad_overlap)).ok());
}

TEST(OverworldTile16BankTest, OverworldLoadSaveAndInventoryIsolateWorld2Split) {
  Rom base = BuildTestOverworldRom(/*enable_oost_world1=*/true);
  std::vector<uint8_t> bytes = base.vector();

  OostTile16BankHeader hdr;
  hdr.present = true;
  hdr.version = kOostSupportedVersion;
  hdr.flags = kOostFlagWorld1Active | kOostFlagWorld2Active |
              kOostFlagWorld1Split16K | kOostFlagWorld2Split16K;
  hdr.tile16_count = kOostDefaultTile16Count;
  hdr.world_count = kOostDefaultWorldCount;
  hdr.world0_snes = kOostDefaultWorld0Snes;
  hdr.world1_snes = kOostDefaultWorld1Snes;
  hdr.world2_snes = kOostDefaultWorld2LoSnes;
  hdr.world1_hi_snes = kOostDefaultWorld1HiSnes;
  hdr.world2_hi_snes = kOostDefaultWorld2HiSnes;
  hdr.world0_pc = kOostDefaultWorld0Pc;
  hdr.world1_pc = kOostDefaultWorld1Pc;
  hdr.world2_pc = kOostDefaultWorld2LoPc;
  hdr.world1_hi_pc = kOostDefaultWorld1HiPc;
  hdr.world2_hi_pc = kOostDefaultWorld2HiPc;
  auto hdr_bytes = EncodeOostHeaderBytes(hdr);
  ASSERT_TRUE(hdr_bytes.ok()) << hdr_bytes.status();
  std::copy(hdr_bytes->begin(), hdr_bytes->end(),
            bytes.begin() + kOostHeaderPc);

  std::vector<gfx::Tile16> w2_seed(kOostDefaultTile16Count);
  const gfx::Tile16 w2_lo_tile = MakeTile(0x111, 0x112, 0x113, 0x114, 4);
  const gfx::Tile16 w2_hi_tile = MakeTile(0x121, 0x122, 0x123, 0x124, 5);
  w2_seed[0x010] = w2_lo_tile;
  w2_seed[0x900] = w2_hi_tile;
  ASSERT_TRUE(WriteOostWorld2TableToBuffer(&bytes, hdr, w2_seed).ok());

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  Overworld ow(&rom);
  ASSERT_TRUE(ow.Load(&rom).ok());
  EXPECT_TRUE(ow.HasWorld1Tile16Bank());
  EXPECT_TRUE(ow.HasWorld2Tile16Bank());
  EXPECT_TRUE(ow.HasDedicatedWorldTile16(2));
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(2)[0x010], w2_lo_tile));
  EXPECT_TRUE(SameTile16(ow.tiles16_for_world(2)[0x900], w2_hi_tile));
  EXPECT_FALSE(SameTile16(ow.tiles16_for_world(0)[0x010],
                          ow.tiles16_for_world(2)[0x010]));

  // Mutate both low and high halves of World-2 and round-trip through Save.
  const gfx::Tile16 w2_lo_updated = MakeTile(0x131, 0x132, 0x133, 0x134, 6);
  const gfx::Tile16 w2_hi_updated = MakeTile(0x141, 0x142, 0x143, 0x144, 7);
  (*ow.mutable_tiles16_for_world(2))[0x010] = w2_lo_updated;
  (*ow.mutable_tiles16_for_world(2))[0x900] = w2_hi_updated;
  {
    auto& flags = core::FeatureFlags::get();
    const auto saved_flags = flags;
    absl::Cleanup restore([&]() { flags = saved_flags; });
    flags.overworld.kSaveOverworldMaps = true;
    flags.overworld.kSaveOverworldProperties = false;
    flags.overworld.kSaveOverworldSprites = false;
    flags.overworld.kSaveOverworldEntrances = false;
    flags.overworld.kSaveOverworldExits = false;
    flags.overworld.kSaveOverworldItems = false;
    flags.kSaveAllPalettes = false;
    flags.kSaveGfxGroups = false;
    const auto save_status = ow.SaveNativeTerrain();
    ASSERT_TRUE(save_status.ok()) << save_status;
  }

  Overworld reloaded(&rom);
  ASSERT_TRUE(reloaded.Load(&rom).ok());
  EXPECT_TRUE(SameTile16(reloaded.tiles16_for_world(2)[0x010], w2_lo_updated));
  EXPECT_TRUE(SameTile16(reloaded.tiles16_for_world(2)[0x900], w2_hi_updated));
  // World-0 remained completely untouched.
  EXPECT_FALSE(SameTile16(reloaded.tiles16_for_world(0)[0x010], w2_lo_updated));

  // Verify inventory counts World 0 and World 2 independently.
  auto& lw = reloaded.GetMapTiles(0);
  auto& sw = reloaded.GetMapTiles(2);
  lw[0][0] = 0x010;
  sw[0][0] = 0x900;
  Tile16InventoryBuildOptions w0_opts;
  w0_opts.target_world = 0;
  auto w0_inv = BuildTile16Inventory(reloaded, w0_opts);
  ASSERT_TRUE(w0_inv.ok()) << w0_inv.status();
  EXPECT_TRUE(w0_inv->oost_world2_active);
  EXPECT_EQ(w0_inv->entries[0x010].world_counts[0], 1);
  EXPECT_EQ(w0_inv->entries[0x900].world_counts[0], 0);

  Tile16InventoryBuildOptions w2_opts;
  w2_opts.target_world = 2;
  auto w2_inv = BuildTile16Inventory(reloaded, w2_opts);
  ASSERT_TRUE(w2_inv.ok()) << w2_inv.status();
  EXPECT_TRUE(w2_inv->oost_world2_active);
  EXPECT_EQ(w2_inv->active_bank_label, "World 2 OOST ($21:C000/$24:C000)");
  EXPECT_EQ(w2_inv->entries[0x900].world_counts[2], 1);
  EXPECT_EQ(w2_inv->entries[0x010].world_counts[2], 0);
}

}  // namespace
}  // namespace yaze::zelda3
