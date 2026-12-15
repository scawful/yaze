#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/gfx_sheet_consumers.h"
#include "zelda3/overworld/tile_abstraction_catalog.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "cli/handlers/graphics/gfx_sheet_inventory_commands.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::test {
namespace {

constexpr uint16_t kTestSheet = 0x90;  // sprite value 0x1D

// Fixture ROM whose sheet 0x90 is art except 16x16 blocks 5 and 9, and whose
// spritesets 5 and 0x45 use sprite value 0x1D (sheet 0x90).
Rom InventoryTestRom() {
  auto fixture = BuildGfxSheetTestRom(/*alias_2bpp=*/true);
  fixture.bytes[0x5B57 + 5 * 4 + 2] = 0x1D;
  fixture.bytes[0x5B57 + 0x45 * 4 + 0] = 0x1D;
  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  std::vector<uint8_t> sheet(zelda3::kGfxSheet3bppBytes, 0x11);
  for (int block : {5, 9}) {
    for (int tile : zelda3::GfxSheetBlockTiles(block)) {
      std::fill_n(sheet.begin() + tile * 24, 24, 0x00);
    }
  }
  zelda3::GfxSheetWritePolicy policy;
  policy.allocation_regions.push_back(
      {GfxSheetTestRom::kFreeStart, GfxSheetTestRom::kFreeEnd});
  EXPECT_TRUE(zelda3::WriteGfxSheet(rom, kTestSheet, sheet, policy).ok());
  return rom;
}

TEST(GfxSheetInventoryTest, BlockTilesFollowTheSnes16x16Layout) {
  using Tiles = std::array<int, 4>;
  EXPECT_EQ(zelda3::GfxSheetBlockTiles(0), (Tiles{0, 1, 16, 17}));
  EXPECT_EQ(zelda3::GfxSheetBlockTiles(7), (Tiles{14, 15, 30, 31}));
  EXPECT_EQ(zelda3::GfxSheetBlockTiles(8), (Tiles{32, 33, 48, 49}));
  EXPECT_EQ(zelda3::GfxSheetBlockTiles(15), (Tiles{46, 47, 62, 63}));
}

TEST(GfxSheetInventoryTest, A16x16BlockIsEmptyOnlyWhenAllFourTilesAreZero) {
  std::vector<uint8_t> data(zelda3::kGfxSheet3bppBytes, 0x00);
  EXPECT_TRUE(zelda3::IsGfxSheetBlockEmpty(data, 0));
  // One byte in the bottom-right tile (17) of block 0.
  data[17 * 24 + 23] = 0x01;
  EXPECT_FALSE(zelda3::IsGfxSheetBlockEmpty(data, 0));
  EXPECT_TRUE(zelda3::IsGfxSheetBlockEmpty(data, 1));
  // Tile 2 is the top-left of block 1 only.
  data[2 * 24] = 0x80;
  EXPECT_FALSE(zelda3::IsGfxSheetBlockEmpty(data, 1));
  // Short data is never empty.
  EXPECT_FALSE(zelda3::IsGfxSheetBlockEmpty(std::vector<uint8_t>(24, 0), 0));
}

TEST(GfxSheetInventoryTest, ReportsStorageEmptyBlocksAndUsage) {
  Rom rom = InventoryTestRom();
  std::map<int, zelda3::OverworldAreaGfxInfo> areas;
  areas[0x10].sprite_graphics = {5, 0, 0};
  areas[0x10].static_graphics[3] = kTestSheet;
  std::map<int, zelda3::RoomGfxInfo> rooms = {{7, {0, 5}}, {8, {0, 6}}};

  auto inventory = zelda3::BuildGfxSheetInventory(rom, areas, rooms);
  ASSERT_TRUE(inventory.ok()) << inventory.status();
  ASSERT_EQ(inventory->sheets.size(), zelda3::kGfxSheetCount);

  const auto& sheet = inventory->sheets[kTestSheet];
  ASSERT_TRUE(sheet.sprite_value.has_value());
  EXPECT_EQ(*sheet.sprite_value, 0x1D);
  EXPECT_TRUE(sheet.has_block_stats);
  EXPECT_EQ(sheet.empty_16x16_blocks, (std::vector<int>{5, 9}));
  EXPECT_EQ(sheet.empty_8x8, 8);
  EXPECT_FALSE(sheet.all_empty);
  EXPECT_EQ(sheet.FreeBlocks(), (std::vector<int>{5, 9}));
  EXPECT_EQ(sheet.usage.spritesets, (std::vector<int>{5, 0x45}));
  EXPECT_EQ(sheet.usage.ow_areas_sprite, (std::vector<int>{0x10}));
  EXPECT_EQ(sheet.usage.ow_areas_static, (std::vector<int>{0x10}));
  EXPECT_EQ(sheet.usage.rooms_sprite, (std::vector<int>{7}));
  EXPECT_FALSE(sheet.unreferenced);

  // Raw and 2bpp sheets are engine-loaded and never free.
  EXPECT_TRUE(inventory->sheets[116].engine_loaded);
  EXPECT_TRUE(inventory->sheets[116].FreeBlocks().empty());
  EXPECT_TRUE(inventory->sheets[113].engine_loaded);
  EXPECT_FALSE(inventory->sheets[113].has_block_stats);
  EXPECT_FALSE(inventory->sheets[113].stored_bytes.has_value());
  // Vanilla-style aliases.
  EXPECT_EQ(inventory->sheets[221].shares_pointer_with,
            (std::vector<uint16_t>{113}));
}

TEST(GfxSheetInventoryTest, ReservedFlaggedAndReservedBlocks) {
  Rom rom = InventoryTestRom();
  zelda3::GfxSheetInventoryOptions options;
  options.reserved_sheets = {0x7B, 0x91};
  options.flagged_sheets = {kTestSheet};
  options.reserved_blocks = {{kTestSheet, {9}}};
  auto inventory = zelda3::BuildGfxSheetInventory(rom, {}, {}, options);
  ASSERT_TRUE(inventory.ok());

  const auto& sheet = inventory->sheets[kTestSheet];
  EXPECT_TRUE(sheet.flagged);
  EXPECT_FALSE(sheet.reserved);
  EXPECT_EQ(sheet.FreeBlocks(), (std::vector<int>{5}));
  EXPECT_TRUE(inventory->sheets[0x7B].reserved);
  EXPECT_TRUE(inventory->sheets[0x91].reserved);
  EXPECT_TRUE(inventory->sheets[0x91].FreeBlocks().empty());

  const auto json = zelda3::GfxSheetInventoryToJson(*inventory);
  EXPECT_TRUE(json["sheets"][0x91].contains("reserved"));
  EXPECT_EQ(json["sheets"][kTestSheet]["free_16x16_blocks"],
            nlohmann::json::array({5}));
  EXPECT_TRUE(json["sheets"][113]["stored_bytes"].is_null());
}

TEST(GfxSheetInventoryTest, ParsesQuotedSpritesetLabelCells) {
  const std::string csv =
      "ID,Usage,Slot 1,Slot 2,Slot 3,Slot 4,,,x\n"
      "0x09,,\"0x1F Stalfos, Miri\",0x49 Soldiers,0x55 Farore,"
      "\"0x42 Squirrel, Bird\",,,0x77 Ignored\r\n"
      "0x3B,,0x00,0x1F Stalfos,bare,\n";
  const auto labels = zelda3::ParseSpritesetLabelCsv(csv);
  EXPECT_EQ(labels.at(0x1F),
            (std::set<std::string>{"Stalfos", "Stalfos, Miri"}));
  EXPECT_EQ(labels.at(0x55), (std::set<std::string>{"Farore"}));
  EXPECT_EQ(labels.at(0x42), (std::set<std::string>{"Squirrel, Bird"}));
  EXPECT_EQ(labels.count(0x77), 0u);  // column 8 is not a slot
  EXPECT_EQ(labels.count(0x00), 0u);  // "0x00" has no name
}

TEST(GfxSheetInventoryCommandTest, WritesReferenceShapedJson) {
  Rom rom = InventoryTestRom();
  rom.mutable_data()[0x7FD9] = 0x01;  // US pointer tables, as the fixture uses
  cli::GfxSheetInventoryCommandHandler handler;
  const auto out_path = UniqueTempPath("gfx_inventory", ".json");
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--reserved=0x7B,0x7C", "--flagged=0xD4",
                        "--out=" + out_path.string(), "--format=json"},
                       &rom, &out)
                  .ok())
      << out;
  const auto report = nlohmann::json::parse(out.substr(out.find('{')));
  ASSERT_EQ(report["sheets"].size(), zelda3::kGfxSheetCount);
  EXPECT_EQ(report["spritesets"].size(), 144u);
  EXPECT_EQ(report["main_blocksets"].size(), 37u);
  EXPECT_EQ(report["room_blocksets"].size(), 82u);
  EXPECT_EQ(report["overworld_areas"].size(), 160u);
  EXPECT_TRUE(report["rules"]["reserved"].contains("0x7C"));
  EXPECT_EQ(report["sheets"][kTestSheet]["kind"], "3bpp-lz2");
  EXPECT_EQ(report["sheets"][kTestSheet]["sprite_value"], "0x1D");
  EXPECT_TRUE(report["sheets"][0x7B].contains("reserved"));
  EXPECT_TRUE(report["sheets"][0xD4].contains("flagged"));

  std::ifstream file(out_path);
  ASSERT_TRUE(file.is_open());
  const auto written = nlohmann::json::parse(file);
  EXPECT_EQ(written["sheets"], report["sheets"]);
  file.close();
  std::filesystem::remove(out_path);

  EXPECT_FALSE(handler.Run({"--reserved=0x1FF"}, &rom, &out).ok());
}

std::vector<std::string> RomTestPaths() {
  std::vector<std::string> paths;
  for (const char* env : {"YAZE_TEST_ROM_OOS", "YAZE_TEST_ROM_VANILLA"}) {
    if (const char* path = std::getenv(env);
        path != nullptr && std::filesystem::exists(path)) {
      paths.push_back(path);
    }
  }
  return paths;
}

Rom LoadRomFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(bytes).ok());
  return rom;
}

TEST(GfxSheetInventoryTest, RoomCollectorResolvesCompiledSplitHeaders) {
  using namespace zelda3;
  std::vector<uint8_t> bytes(0x200000, 0);
  const auto put = [&bytes](size_t pc, uint32_t value, int count) {
    for (int i = 0; i < count; ++i) {
      bytes[pc + i] = static_cast<uint8_t>(value >> (8 * i));
    }
  };
  const size_t d = kExpandedRoomMetadataPc;
  std::copy(kExpandedRoomMetadataMagic.begin(),
            kExpandedRoomMetadataMagic.end(), bytes.begin() + d);
  put(d + 0x04, 2, 2);
  put(d + 0x06, 336, 2);
  put(d + 0x08, kOosrV1SpritePointersSnes, 4);
  put(d + 0x0C, kOosrV1MessageIdsSnes, 4);
  put(d + 0x12, kOosrV2RoomBase, 2);
  put(d + 0x14, kOosrV2HeaderPointersSnes, 4);
  put(d + 0x18, kOosrV2SpritePointersSnes, 4);
  put(d + 0x1C, kOosrV2MessageIdsSnes, 4);
  // Real compiled loader: JSL $6CA8AC, not a vanilla header-table operand.
  put(0xB5DC, 0x6CA8AC22, 4);
  put(0x110000 + 0x00C * 2, 0x9000, 2);
  put(0x117E00, 0x9020, 2);
  bytes[0x111002] = 14;
  bytes[0x111003] = 23;
  bytes[0x111022] = 10;
  bytes[0x111023] = 41;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  const auto rooms = CollectRoomGfx(rom);
  ASSERT_EQ(rooms.size(), 2u);  // Null slots must not become fake consumers.
  ASSERT_TRUE(rooms.contains(0x00C));
  ASSERT_TRUE(rooms.contains(0x140));
  EXPECT_EQ(rooms.at(0x00C).blockset, 14);
  EXPECT_EQ(rooms.at(0x00C).spriteset, 23);
  EXPECT_EQ(rooms.at(0x140).blockset, 10);
  EXPECT_EQ(rooms.at(0x140).spriteset, 41);
  for (const auto& [id, info] : rooms) {
    const auto room = LoadRoomHeaderFromRom(&rom, id);
    EXPECT_EQ(info.blockset, room.blockset());
    EXPECT_EQ(info.spriteset, room.spriteset());
  }
}

// The cheap room collector must read what LoadRoomHeaderFromRom reads.
TEST(GfxSheetInventoryRomTest, RoomCollectorMatchesRoomHeaderLoader) {
  const auto paths = RomTestPaths();
  if (paths.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS or YAZE_TEST_ROM_VANILLA";
  }
  for (const auto& path : paths) {
    SCOPED_TRACE(path);
    Rom rom = LoadRomFile(path);
    const auto rooms = zelda3::CollectRoomGfx(rom);
    const auto layout = zelda3::ResolveDungeonRoomLayout(rom.vector());
    ASSERT_TRUE(layout.ok()) << layout.status();
    // Expanded games can leave header slots unpopulated. Check every slot,
    // including absent headers, before comparing the loaded room properties.
    ASSERT_FALSE(rooms.empty());
    for (int id = 0; id < layout->room_count; ++id) {
      EXPECT_EQ(rooms.contains(id),
                zelda3::ResolveRoomHeaderPc(rom.vector(), id).ok())
          << "room " << id;
    }
    for (const auto& [id, info] : rooms) {
      ASSERT_TRUE(layout->contains_room(id));
      const auto room = zelda3::LoadRoomHeaderFromRom(&rom, id);
      ASSERT_EQ(info.blockset, room.blockset()) << "room " << id;
      ASSERT_EQ(info.spriteset, room.spriteset()) << "room " << id;
    }
  }
}

TEST(GfxSheetInventoryTest, NativeSheetUsageIncludesTailAndInheritedPages) {
  native_overworld::NativeDirectoryFixture fixture;
  fixture.bytes[fixture.Entry(6).pc_address + 0xA5 * 8 + 5] = 0x48;
  fixture.bytes[fixture.Entry(6).pc_address + 0x99 * 8 + 5] = 0x47;
  fixture.bytes[fixture.Entry(7).pc_address + 0xA6] = 0xA5;
  fixture.bytes[fixture.Entry(30).pc_address + 0xA5] = 2;  // Wide area.
  fixture.bytes[fixture.Entry(30).pc_address + 0xA6] = 2;
  fixture.Seal();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto areas = zelda3::CollectOverworldAreaGfxChecked(rom);
  ASSERT_TRUE(areas.ok()) << areas.status();
  ASSERT_EQ(areas->size(), 192u);
  EXPECT_FALSE(zelda3::BuildGfxSheetInventory(rom, {}, {}, {}).ok());
  EXPECT_EQ(areas->at(0x99).static_graphics[5], 0x47);
  EXPECT_EQ(areas->at(0xA5).static_graphics[5], 0x48);
  EXPECT_EQ(areas->at(0xA6).parent, 0xA5);
  EXPECT_EQ(areas->at(0xA6).static_graphics[5], 0x48);
  EXPECT_EQ(areas->at(0xBF).world, 2);

  zelda3::GameData data;
  data.gfx_groups_loaded = true;
  const int roomset = areas->at(0xA5).area_graphics;
  auto room_usage = zelda3::DescribeRoomsetUsage(rom, data, roomset, {});
  ASSERT_TRUE(room_usage.ok()) << room_usage.status();
  EXPECT_EQ(room_usage->unscanned_ow_areas, 0);
  EXPECT_TRUE(std::ranges::contains(room_usage->overridden_ow_areas, 0xA5));
  auto main_usage = zelda3::DescribeMainGroupUsage(rom, data, 0x20, 5, {});
  ASSERT_TRUE(main_usage.ok()) << main_usage.status();
  EXPECT_EQ(main_usage->unscanned_ow_areas, 0);
  EXPECT_TRUE(std::ranges::contains(main_usage->overridden_ow_areas, 0xA6));
}

TEST(GfxSheetInventoryTest, CorruptNativeDirectoryCannotReportLegacyUsage) {
  native_overworld::NativeDirectoryFixture fixture;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  rom.mutable_data()[0x147008] = 0xFF;  // Unknown directory revision.
  EXPECT_FALSE(zelda3::CollectOverworldAreaGfxChecked(rom).ok());
  EXPECT_TRUE(zelda3::CollectOverworldAreaGfx(rom).empty());
  EXPECT_FALSE(zelda3::BuildGfxSheetInventory(rom, {}, {}, {}).ok());
}

// The cheap area collector must report what `overworld-describe-map` reports
// (Overworld::Load + EnsureMapBuilt).
TEST(GfxSheetInventoryRomTest, AreaCollectorMatchesTheBuiltOverworld) {
  const auto paths = RomTestPaths();
  if (paths.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS or YAZE_TEST_ROM_VANILLA";
  }
  for (const auto& path : paths) {
    SCOPED_TRACE(path);
    Rom rom = LoadRomFile(path);
    // The app and z3ed expand a 1 MiB vanilla image before loading the
    // overworld; expanded bytes are zero and do not change the tables read.
    if (rom.size() < 0x200000) {
      rom.Expand(0x200000);
    }
    rom.EnableExperimentalPageTile16();  // Explicitly admit revision-5 fixtures.
    const auto areas = zelda3::CollectOverworldAreaGfx(rom);
    zelda3::Overworld overworld(&rom);
    const absl::Status load = overworld.Load(&rom);
    ASSERT_TRUE(load.ok()) << load;
    ASSERT_EQ(areas.size(),
              static_cast<size_t>(overworld.materialized_map_count()));
    if (areas.contains(0xA5) && !overworld.is_lyra_preview()) {
      zelda3::GameData data;
      data.gfx_groups_loaded = true;
      const auto* map = overworld.overworld_map(0xA5);
      ASSERT_NE(map, nullptr);
      auto main = zelda3::DescribeMainGroupUsage(
          rom, data, map->MainSlotProvenance(5).main_group_id, 5, {}, {},
          &overworld);
      ASSERT_TRUE(main.ok()) << main.status();
      EXPECT_TRUE(main->uses_live_overworld);
      EXPECT_TRUE(std::ranges::contains(main->overridden_ow_areas, 0xA5));
    }
    for (const auto& [id, info] : areas) {
      ASSERT_TRUE(overworld.EnsureMapBuilt(id).ok());
      const auto* map = overworld.overworld_map(id);
      ASSERT_NE(map, nullptr);
      ASSERT_EQ(info.parent, map->parent()) << "area " << id;
      ASSERT_EQ(info.area_graphics, map->area_graphics()) << "area " << id;
      for (int i = 0; i < 3; ++i) {
        ASSERT_EQ(info.sprite_graphics[i], map->sprite_graphics(i))
            << "area " << id;
      }
      for (int i = 0; i < 16; ++i) {
        ASSERT_EQ(info.static_graphics[i], map->static_graphics(i))
            << "area " << id << " slot " << i;
      }
    }
  }
}

TEST(GfxSheetInventoryTest, WindowedRomInventoryReportsWorldSpecificSheets) {
  auto fixture = BuildWindowGfxSheetTestRom();
  const auto dw_art = MakeTestSheetContents(0x5F7, zelda3::kGfxSheet3bppBytes);
  const auto lw_art = MakeTestSheetContents(0x6F7, zelda3::kGfxSheet3bppBytes);
  uint32_t cursor = 0x2F0000u;
  cursor = StoreWindowCompressedSheet(fixture.bytes,
                                      zelda3::GfxSheetWindowWorld::kDarkWorld,
                                      0xF7, cursor, dw_art);
  StoreWindowCompressedSheet(fixture.bytes,
                             zelda3::GfxSheetWindowWorld::kLightWorld, 0xF7,
                             cursor, lw_art);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());

  zelda3::GfxSheetInventoryOptions dw_opts;
  dw_opts.window_world = zelda3::GfxSheetWindowWorld::kDarkWorld;
  dw_opts.reserved_sheets = {0xF7};
  auto inv = zelda3::BuildGfxSheetInventory(rom, {}, {}, dw_opts);
  ASSERT_TRUE(inv.ok()) << inv.status();
  EXPECT_TRUE(inv->has_window);
  EXPECT_EQ(inv->sheets.size(), 255u);
  EXPECT_TRUE(inv->sheets[0xF7].reserved);
  EXPECT_TRUE(inv->sheets[0xF7].has_block_stats);

  const auto json = zelda3::GfxSheetInventoryToJson(*inv);
  EXPECT_TRUE(json.value("window_present", false));
  EXPECT_EQ(json.value("window_world", ""), "dw");

  // Unclaimed DW slot (0xE0) reports unclaimed error, not crash.
  EXPECT_FALSE(inv->sheets[0xE0].has_block_stats);
  EXPECT_FALSE(inv->sheets[0xE0].error.empty());

  // CLI gfx-sheet-inventory --world=dw works end to end.
  cli::GfxSheetInventoryCommandHandler cmd;
  std::string out;
  ASSERT_TRUE(cmd.Run({"--world=dw", "--format=json"}, &rom, &out).ok());
  EXPECT_NE(out.find("\"window_world\": \"dw\""), std::string::npos) << out;
}

TEST(GfxSheetInventoryTest,
     Bank23OracleRomInventoryIncludesDfThroughFeWithoutWindow) {
  const auto fixture = BuildOracleGfxSheetTestRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());

  auto inv = zelda3::BuildGfxSheetInventory(rom, {}, {}, {});
  ASSERT_TRUE(inv.ok()) << inv.status();
  EXPECT_FALSE(inv->has_window);
  EXPECT_EQ(inv->sheets.size(), 255u);
  EXPECT_TRUE(inv->sheets[0xDF].has_block_stats);
  EXPECT_TRUE(inv->sheets[0xDF].error.empty());
  EXPECT_TRUE(inv->sheets[0xFE].has_block_stats);
  EXPECT_TRUE(inv->sheets[0xFE].error.empty());
}

TEST(GfxSheetConsumerTest, JoinsTablesTile16OverlaysAndLiftables) {
  zelda3::GfxSheetInventory inventory;
  inventory.sheets.resize(0x91);
  auto& sheet = inventory.sheets[0x90];
  sheet.gfx = 0x90;
  sheet.usage.ow_areas_static = {0x40};
  sheet.usage.spritesets = {5};
  sheet.usage.room_blocksets = {3};
  inventory.overworld_areas[0x40].subscreen_overlay = 0x0095;
  inventory.rooms[0x012].blockset = 3;

  zelda3::TileAbstractionCatalog catalog;
  zelda3::SheetChrUsage chr;
  chr.sheet_id = 0x90;
  chr.global_tile16_ids = {0x302};
  chr.screens = {0x40};
  catalog.sheet_chrs.push_back(chr);
  zelda3::Tile16UsageEntry tile_entry;
  tile_entry.tile_id = 0x302;
  tile_entry.overlay_users = {"ov40"};
  catalog.tile16_entries.push_back(tile_entry);

  zelda3::GfxSheetObjectHit pot;
  pot.room_id = 0x012;
  pot.object_id = 0xFAF;
  pot.role = "liftable-pot";
  zelda3::GfxSheetObjectHit wall;
  wall.room_id = 0x012;
  wall.object_id = 0x100;
  auto report = zelda3::BuildGfxSheetConsumerReport(inventory, 0x90, &catalog,
                                                    {pot, wall});
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_GE(report->shared_sheet_domains, 2);
  bool saw_tile = false;
  bool saw_sub = false;
  bool saw_overlay = false;
  bool saw_object = false;
  bool saw_pot = false;
  for (const auto& row : report->consumers) {
    if (row.kind == "overworld_tile16" && row.tile16_id == 0x302) {
      saw_tile = true;
    }
    if (row.kind == "overworld_subscreen") {
      saw_sub = true;
    }
    if (row.kind == "overworld_overlay" && row.id == "ov40") {
      saw_overlay = true;
    }
    if (row.kind == "dungeon_object" && row.id == "obj:0x100") {
      saw_object = true;
    }
    if (row.kind == "dungeon_liftable" && row.id == "obj:0xFAF") {
      saw_pot = true;
    }
  }
  EXPECT_TRUE(saw_tile);
  EXPECT_TRUE(saw_sub);
  EXPECT_TRUE(saw_overlay);
  EXPECT_TRUE(saw_object);
  EXPECT_TRUE(saw_pot);

  const auto rolled = zelda3::Tile16sForSheet(catalog, 0x90);
  ASSERT_EQ(rolled.size(), 1u);
  EXPECT_EQ(rolled[0].tile16_id, 0x302);
}

}  // namespace
}  // namespace yaze::test
