#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/palette_manager.h"
#include "cli/handlers/game/overworld_commands.h"
#include "cli/handlers/game/overworld_copy_writer_commands.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "cli/handlers/game/overworld_sprite_edit_commands.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "cli/handlers/game/overworld_tile_reference.h"
#include "cli/handlers/game/terrain_catalog_commands.h"
#include "cli/handlers/tools/overworld_validate_commands.h"
#include "core/features.h"
#include "core/source_artifact_publisher.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "framework/rom_save_fault.h"
#include "oracle_rom_fixture.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/expanded_tables_descriptor.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "rom/transaction.h"
#include "rom/write_fence.h"
#include "test_utils/scoped_env.h"
#include "unique_temp_path.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/expanded_overworld_terrain_source.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_allocation.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/overworld/terrain_graphics.h"

namespace yaze::cli {
namespace {

using overworld::AreaTileLocation;
using overworld::ResolveAreaTileLocation;
using ::testing::HasSubstr;

// ---------------------------------------------------------------------------
// Address math (no ROM)
// ---------------------------------------------------------------------------

TEST(OverworldTileAddressTest, SmallLightWorldScreenOffsetsIntoWorldGrid) {
  // LW $04 is column 4 of row 0: its 32x32 block starts at world x=128.
  auto location = ResolveAreaTileLocation(0x04, 0x04, 1, 1, 5, 6);
  ASSERT_TRUE(location.ok()) << location.status();
  EXPECT_EQ(location->world, 0);
  EXPECT_EQ(location->area_width, 32);
  EXPECT_EQ(location->area_height, 32);
  EXPECT_EQ(location->screen_id, 0x04);
  EXPECT_EQ(location->screen_x, 5);
  EXPECT_EQ(location->screen_y, 6);
  EXPECT_EQ(location->world_x, 133);
  EXPECT_EQ(location->world_y, 6);
}

TEST(OverworldTileAddressTest, NativeCapacityBoundsParentChildAndLastScreen) {
  const auto child = ResolveAreaTileLocation(0xB1, 0xB0, 2, 2, 40, 2, 192);
  ASSERT_TRUE(child.ok()) << child.status();
  EXPECT_EQ(child->parent_map, 0xB0);
  EXPECT_EQ(child->screen_id, 0xB1);
  EXPECT_EQ(child->screen_x, 8);
  EXPECT_EQ(child->world_x, 40);
  EXPECT_TRUE(ResolveAreaTileLocation(0xBF, 0xBF, 1, 1, 31, 31, 192).ok());
  EXPECT_FALSE(ResolveAreaTileLocation(0xB1, 0xB0, 2, 2, 40, 2).ok());
  EXPECT_FALSE(ResolveAreaTileLocation(0xA0, 0xA0, 1, 1, 0, 0, 160).ok());
  EXPECT_FALSE(ResolveAreaTileLocation(0xC0, 0xC0, 1, 1, 0, 0, 192).ok());
  EXPECT_FALSE(ResolveAreaTileLocation(0xB8, 0xB8, 1, 2, 0, 0, 192).ok());
  EXPECT_FALSE(ResolveAreaTileLocation(0xB1, 0xB0, 2, 2, 64, 2, 192).ok());
}

TEST(OverworldTileAddressTest, LargeDarkWorldAreaUsesParentRelativeCoords) {
  // DW $40 is a 2x2 area; (40,10) lands in child $41 at screen (8,10).
  auto location = ResolveAreaTileLocation(0x40, 0x40, 2, 2, 40, 10);
  ASSERT_TRUE(location.ok()) << location.status();
  EXPECT_EQ(location->world, 1);
  EXPECT_EQ(location->area_width, 64);
  EXPECT_EQ(location->screen_id, 0x41);
  EXPECT_EQ(location->screen_x, 8);
  EXPECT_EQ(location->screen_y, 10);
  EXPECT_EQ(location->world_x, 40);
  EXPECT_EQ(location->world_y, 10);

  // Naming the child screen resolves to the same tile.
  auto via_child = ResolveAreaTileLocation(0x49, 0x40, 2, 2, 40, 10);
  ASSERT_TRUE(via_child.ok()) << via_child.status();
  EXPECT_EQ(via_child->world_x, 40);
  EXPECT_EQ(via_child->world_y, 10);
  EXPECT_EQ(via_child->screen_id, 0x41);
}

TEST(OverworldTileAddressTest, LargeAreaAwayFromOriginAndSpecialWorld) {
  // DW $5B: local $1B = column 3, row 3.
  auto dark = ResolveAreaTileLocation(0x5B, 0x5B, 2, 2, 33, 40);
  ASSERT_TRUE(dark.ok()) << dark.status();
  EXPECT_EQ(dark->screen_id, 0x5B + 1 + 8);
  EXPECT_EQ(dark->world_x, 3 * 32 + 33);
  EXPECT_EQ(dark->world_y, 3 * 32 + 40);

  // SW $81 (Zora's Domain) spans $81,$82,$89,$8A.
  auto special = ResolveAreaTileLocation(0x8A, 0x81, 2, 2, 63, 63);
  ASSERT_TRUE(special.ok()) << special.status();
  EXPECT_EQ(special->world, 2);
  EXPECT_EQ(special->screen_id, 0x8A);
  EXPECT_EQ(special->world_x, 32 + 63);
  EXPECT_EQ(special->world_y, 63);
}

TEST(OverworldTileAddressTest, WideAndTallAreasBoundEachAxis) {
  auto wide = ResolveAreaTileLocation(0x10, 0x10, 2, 1, 63, 31);
  ASSERT_TRUE(wide.ok()) << wide.status();
  EXPECT_EQ(wide->screen_id, 0x11);
  EXPECT_TRUE(absl::IsOutOfRange(
      ResolveAreaTileLocation(0x10, 0x10, 2, 1, 10, 32).status()));

  auto tall = ResolveAreaTileLocation(0x10, 0x10, 1, 2, 31, 63);
  ASSERT_TRUE(tall.ok()) << tall.status();
  EXPECT_EQ(tall->screen_id, 0x18);
  EXPECT_TRUE(absl::IsOutOfRange(
      ResolveAreaTileLocation(0x10, 0x10, 1, 2, 32, 0).status()));
}

TEST(OverworldTileAddressTest, RejectsCoordinatesOutsideTheArea) {
  const auto small = ResolveAreaTileLocation(0x04, 0x04, 1, 1, 32, 0);
  EXPECT_TRUE(absl::IsOutOfRange(small.status()));
  EXPECT_THAT(std::string(small.status().message()),
              HasSubstr("x must be 0-31"));
  EXPECT_TRUE(absl::IsOutOfRange(
      ResolveAreaTileLocation(0x40, 0x40, 2, 2, 64, 0).status()));
  EXPECT_TRUE(absl::IsOutOfRange(
      ResolveAreaTileLocation(0x40, 0x40, 2, 2, 0, -1).status()));
  // 63 is valid on a large area: the old command's fixed bound hid this.
  EXPECT_TRUE(ResolveAreaTileLocation(0x40, 0x40, 2, 2, 63, 63).ok());
}

TEST(OverworldTileAddressTest, RejectsInconsistentParentData) {
  // Parent in another world.
  EXPECT_TRUE(absl::IsFailedPrecondition(
      ResolveAreaTileLocation(0x44, 0x04, 1, 1, 0, 0).status()));
  // Screen outside its parent's span.
  EXPECT_TRUE(absl::IsFailedPrecondition(
      ResolveAreaTileLocation(0x06, 0x04, 1, 1, 0, 0).status()));
  // Wide area in the last column would wrap into the next row.
  EXPECT_TRUE(absl::IsFailedPrecondition(
      ResolveAreaTileLocation(0x07, 0x07, 2, 1, 0, 0).status()));
  EXPECT_TRUE(absl::IsInvalidArgument(
      ResolveAreaTileLocation(0xA0, 0xA0, 1, 1, 0, 0).status()));
}

// ---------------------------------------------------------------------------
// Entrance lookup by entrance ID, not marker index
// ---------------------------------------------------------------------------

TEST(OverworldEntranceDetailsTest, FindsMarkersByEntranceIdNotListIndex) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  auto& markers = *overworld.mutable_entrances();
  // Marker index 2 leads to entrance 0x00; entrance 0x02 lives at index 0 and
  // index 3. The old lookup returned index 2 labelled as entrance 0x02.
  markers.emplace_back(0x0E00, 0x0280, 0x02, 0x75, 0x02A0, false);
  markers.emplace_back(0x0400, 0x0100, 0x01, 0x03, 0x098C, false);
  markers.emplace_back(0x0200, 0x0200, 0x00, 0x50, 0x019C, false);
  markers.emplace_back(0x0600, 0x0300, 0x02, 0x15, 0x031A, false);

  auto details = overworld::GetEntranceDetails(overworld, 0x02);
  ASSERT_TRUE(details.ok()) << details.status();
  EXPECT_EQ(details->entrance_id, 0x02);
  EXPECT_EQ(details->marker_index, 0);
  EXPECT_EQ(details->map_id, 0x75);
  EXPECT_EQ(details->map_pos, 0x02A0);
  EXPECT_EQ(details->marker_indices, (std::vector<int>{0, 3}));
}

TEST(OverworldEntranceDetailsTest, SkipsDeletedMarkersAndReportsMissingIds) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  auto& markers = *overworld.mutable_entrances();
  markers.emplace_back(0x0E00, 0x0280, 0x3D, 0x75, 0x02A0, false);
  markers.back().deleted = true;
  markers.emplace_back(0x0400, 0x0100, 0x3D, 0x03, 0x098C, false);

  auto details = overworld::GetEntranceDetails(overworld, 0x3D);
  ASSERT_TRUE(details.ok()) << details.status();
  EXPECT_EQ(details->marker_index, 1);
  EXPECT_EQ(details->marker_indices, (std::vector<int>{1}));

  auto missing = overworld::GetEntranceDetails(overworld, 0x84);
  EXPECT_TRUE(absl::IsNotFound(missing.status())) << missing.status();
}

// ---------------------------------------------------------------------------
// Blockset indexing on a synthetic overworld grid
// ---------------------------------------------------------------------------

void FillWorld(zelda3::OverworldBlockset& world) {
  world.assign(0x200, std::vector<uint16_t>(0x200, 0));
}

TEST(OverworldTileBlocksetTest, ReadsAndWritesTheSelectedWorldCell) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  auto* tiles = overworld.mutable_map_tiles();
  FillWorld(tiles->light_world);
  FillWorld(tiles->dark_world);
  FillWorld(tiles->special_world);
  tiles->light_world[5][6] = 0x0BAD;      // what the old command read for $04
  tiles->light_world[133][6] = 0x0123;    // LW $04 (5,6)
  tiles->dark_world[133][6] = 0x0DDD;     // same cell, wrong world
  tiles->dark_world[40][10] = 0x0255;     // DW $40 (40,10)
  tiles->special_world[95][63] = 0x0777;  // SW $81 area (63,63)

  auto lw = ResolveAreaTileLocation(0x04, 0x04, 1, 1, 5, 6);
  ASSERT_TRUE(lw.ok());
  auto lw_tile = overworld::ReadAreaTile(overworld, *lw);
  ASSERT_TRUE(lw_tile.ok()) << lw_tile.status();
  EXPECT_EQ(*lw_tile, 0x0123);

  auto dw = ResolveAreaTileLocation(0x40, 0x40, 2, 2, 40, 10);
  ASSERT_TRUE(dw.ok());
  EXPECT_EQ(*overworld::ReadAreaTile(overworld, *dw), 0x0255);

  auto sw = ResolveAreaTileLocation(0x81, 0x81, 2, 2, 63, 63);
  ASSERT_TRUE(sw.ok());
  EXPECT_EQ(*overworld::ReadAreaTile(overworld, *sw), 0x0777);

  ASSERT_TRUE(overworld::WriteAreaTile(overworld, *lw, 0x0456).ok());
  EXPECT_EQ(tiles->light_world[133][6], 0x0456);
  EXPECT_EQ(tiles->light_world[5][6], 0x0BAD);
  EXPECT_EQ(tiles->dark_world[133][6], 0x0DDD);
}

TEST(OverworldTileBlocksetTest, UnloadedGridFailsClosed) {
  Rom rom;
  zelda3::Overworld overworld(&rom);
  auto location = ResolveAreaTileLocation(0x00, 0x00, 1, 1, 0, 0);
  ASSERT_TRUE(location.ok());
  EXPECT_TRUE(absl::IsFailedPrecondition(
      overworld::ReadAreaTile(overworld, *location).status()));
  EXPECT_TRUE(absl::IsFailedPrecondition(
      overworld::WriteAreaTile(overworld, *location, 1)));
}

// ---------------------------------------------------------------------------
// Tile usage statistics on a synthetic overworld grid
// ---------------------------------------------------------------------------

class OverworldTileUsageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    overworld_ = std::make_unique<zelda3::Overworld>(&rom_);
    auto* tiles = overworld_->mutable_map_tiles();
    FillWorld(tiles->light_world);
    FillWorld(tiles->dark_world);
    FillWorld(tiles->special_world);
    // LW $04 (column 4): ten 0x0123 and three 0x0456.
    for (int i = 0; i < 10; ++i) {
      tiles->light_world[128 + i][0] = 0x0123;
    }
    for (int i = 0; i < 3; ++i) {
      tiles->light_world[128 + i][31] = 0x0456;
    }
    // DW $40: five 0x0123.
    for (int i = 0; i < 5; ++i) {
      tiles->dark_world[i][i] = 0x0123;
    }
    // SW $81 (column 1): two 0x0777.
    tiles->special_world[32][0] = 0x0777;
    tiles->special_world[63][31] = 0x0777;
    // Below the special world's four screen rows: not a screen, not counted.
    tiles->special_world[0][200] = 0x0999;
  }

  static const overworld::TileUsageCount* Find(
      const overworld::TileUsageSummary& summary, uint16_t tile_id) {
    for (const auto& usage : summary.tiles) {
      if (usage.tile_id == tile_id) {
        return &usage;
      }
    }
    return nullptr;
  }

  Rom rom_;
  std::unique_ptr<zelda3::Overworld> overworld_;
};

TEST_F(OverworldTileUsageTest, CountsEveryScreenOfEveryWorld) {
  auto summary = overworld::CollectTileUsage(*overworld_, {});
  ASSERT_TRUE(summary.ok()) << summary.status();
  EXPECT_EQ(summary->screens_scanned, 0xA0);
  EXPECT_EQ(summary->total_tiles, 0xA0 * 1024);
  ASSERT_EQ(summary->tiles.size(), 4u);

  // Most placed first.
  EXPECT_EQ(summary->tiles[0].tile_id, 0x0000);
  EXPECT_EQ(summary->tiles[0].count, 0xA0 * 1024 - 20);
  EXPECT_EQ(summary->tiles[0].screens, 0xA0);
  EXPECT_EQ(summary->tiles[1].tile_id, 0x0123);
  EXPECT_EQ(summary->tiles[1].count, 15);
  EXPECT_EQ(summary->tiles[1].screens, 2);
  const auto* bush = Find(*summary, 0x0456);
  ASSERT_NE(bush, nullptr);
  EXPECT_EQ(bush->count, 3);
  const auto* cloud = Find(*summary, 0x0777);
  ASSERT_NE(cloud, nullptr);
  EXPECT_EQ(cloud->count, 2);
  EXPECT_EQ(cloud->screens, 1);
  EXPECT_EQ(Find(*summary, 0x0999), nullptr);

  int total = 0;
  for (const auto& usage : summary->tiles) {
    total += usage.count;
  }
  EXPECT_EQ(total, summary->total_tiles);

  ASSERT_EQ(summary->worlds.size(), 3u);
  EXPECT_EQ(summary->worlds[0].screens, 0x40);
  EXPECT_EQ(summary->worlds[0].unique_tiles, 3);
  EXPECT_EQ(summary->worlds[1].unique_tiles, 2);
  EXPECT_EQ(summary->worlds[2].screens, 0x20);
  EXPECT_EQ(summary->worlds[2].total_tiles, 0x20 * 1024);
  EXPECT_EQ(summary->worlds[2].unique_tiles, 2);

  ASSERT_EQ(summary->screens.size(), 0xA0u);
  const auto& lw04 = summary->screens[0x04];
  EXPECT_EQ(lw04.map_id, 0x04);
  EXPECT_EQ(lw04.unique_tiles, 3);
  EXPECT_EQ(lw04.top_tile, 0x0000);
  EXPECT_EQ(lw04.top_tile_count, 1024 - 13);
  EXPECT_EQ(summary->screens[0x81].unique_tiles, 2);
  EXPECT_EQ(summary->screens[0x80].unique_tiles, 1);
}

TEST_F(OverworldTileUsageTest, ScopesToOneScreenOrWorld) {
  overworld::TileUsageQuery screen_query;
  screen_query.map_id = 0x04;
  auto screen = overworld::CollectTileUsage(*overworld_, screen_query);
  ASSERT_TRUE(screen.ok()) << screen.status();
  EXPECT_EQ(screen->screens_scanned, 1);
  EXPECT_EQ(screen->total_tiles, 1024);
  ASSERT_EQ(screen->tiles.size(), 3u);
  EXPECT_EQ(screen->tiles[1].tile_id, 0x0123);
  EXPECT_EQ(screen->tiles[1].count, 10);
  ASSERT_EQ(screen->worlds.size(), 1u);
  EXPECT_EQ(screen->worlds[0].world, 0);

  overworld::TileUsageQuery world_query;
  world_query.world = 1;
  world_query.tile_id = 0x0123;
  auto dark = overworld::CollectTileUsage(*overworld_, world_query);
  ASSERT_TRUE(dark.ok()) << dark.status();
  EXPECT_EQ(dark->screens_scanned, 0x40);
  ASSERT_FALSE(dark->screens.empty());
  EXPECT_EQ(dark->screens[0].map_id, 0x40);
  EXPECT_EQ(dark->screens[0].tile_count, 5);
  EXPECT_EQ(dark->screens[1].tile_count, 0);
  EXPECT_EQ(Find(*dark, 0x0456), nullptr);
}

TEST_F(OverworldTileUsageTest, RejectsInconsistentFiltersAndUnloadedGrids) {
  overworld::TileUsageQuery mismatch;
  mismatch.map_id = 0x04;
  mismatch.world = 1;
  EXPECT_TRUE(absl::IsInvalidArgument(
      overworld::CollectTileUsage(*overworld_, mismatch).status()));

  overworld::TileUsageQuery bad_map;
  bad_map.map_id = 0xA0;
  EXPECT_TRUE(absl::IsInvalidArgument(
      overworld::CollectTileUsage(*overworld_, bad_map).status()));

  Rom rom;
  zelda3::Overworld empty(&rom);
  EXPECT_TRUE(absl::IsFailedPrecondition(
      overworld::CollectTileUsage(empty, {}).status()));
}

// ---------------------------------------------------------------------------
// Argument parsing (fails before the overworld loads)
// ---------------------------------------------------------------------------

TEST(OverworldTileCommandArgsTest, TileStatsRejectsBadFilters) {
  handlers::OverworldTileStatsCommandHandler handler;
  std::string output;
  auto status = handler.Run({"--mock-rom", "--top=-1", "--format=json"},
                            nullptr, &output);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  status = handler.Run(
      {"--mock-rom", "--screen=0x04", "--map=0x05", "--format=json"}, nullptr,
      &output);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  status = handler.Run({"--mock-rom", "--map=0xA0", "--format=json"}, nullptr,
                       &output);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  status = handler.Run({"--mock-rom", "--details", "--format=json"}, nullptr,
                       &output);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
}

TEST(OverworldTileCommandArgsTest, RejectsNonNumericCoordinates) {
  handlers::OverworldGetTileCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--map=0x40", "--x=abc", "--y=1", "--format=json"},
      nullptr, &output);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("--x must be a decimal"));
}

TEST(OverworldTileCommandArgsTest, FindTileRejectsIdsPastSixteenBits) {
  // 0x10000 used to truncate to tile 0 and report its matches.
  handlers::OverworldFindTileCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--tile=0x10000", "--format=json"}, nullptr, &output);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("Tile ID out of range"));
}

// ---------------------------------------------------------------------------
// ROM-gated checks: set YAZE_TEST_ROM_OOS to a COPY of the Oracle ROM.
// Read-only tests load it in memory; write tests copy it again first.
// ---------------------------------------------------------------------------

class OverworldTileRomTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rom_path_ = test::FindOracleRomFixture();
    if (rom_path_.empty()) {
      GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a copy of an Oracle ROM";
    }
    ASSERT_TRUE(rom_.LoadFromFile(rom_path_).ok());
    overworld_ = std::make_unique<zelda3::Overworld>(&rom_);
    ASSERT_TRUE(overworld_->Load(&rom_).ok());
  }

  nlohmann::json RunJson(resources::CommandHandler& handler,
                         const std::vector<std::string>& args, Rom* rom,
                         absl::Status* status_out = nullptr) {
    std::string output;
    auto all_args = args;
    all_args.push_back("--format=json");
    const auto status = handler.Run(all_args, rom, &output);
    if (status_out != nullptr) {
      *status_out = status;
    } else {
      EXPECT_TRUE(status.ok()) << status << "\n" << output;
    }
    return nlohmann::json::parse(output, nullptr, /*allow_exceptions=*/false);
  }

  uint16_t RawWorldTile(int world, int world_x, int world_y) {
    return overworld_->GetMapTiles(world)[world_x][world_y];
  }

  static int HexField(const nlohmann::json& value) {
    return std::stoi(value.get<std::string>(), nullptr, 16);
  }

  void SeedValidationFixture(
      test::native_overworld::NativeDirectoryFixture* fixture) {
    // The shared seed helper takes a 2MiB source. A patched Oracle fixture can
    // append streams/graphics after that prefix. Retain that complete trailer
    // in the resulting model fixture, without copying it over the new tables.
    constexpr size_t kSeedPrefix = 0x200000;
    ASSERT_LE(rom_.size(), fixture->Entry(1).pc_address);
    if (rom_.size() <= kSeedPrefix) {
      ASSERT_NO_FATAL_FAILURE(
          fixture->SeedLoadedLegacyForModelTest(rom_, *overworld_));
    } else {
      const auto& layout = overworld_->resolved_layout();
      ASSERT_LE(layout.tile16_pc.value + 4096 * 8, kSeedPrefix);
      for (const auto& address : layout.tile32_pcs)
        ASSERT_LE(address.value + 4432 * 6, kSeedPrefix);
      ASSERT_LE(layout.terrain_high_table_pc.value + 160 * 3, kSeedPrefix);
      ASSERT_LE(layout.terrain_low_table_pc.value + 160 * 3, kSeedPrefix);
      const auto& original = rom_.vector();
      Rom prefix;
      ASSERT_TRUE(prefix
                      .LoadFromData(std::vector<uint8_t>(
                          original.begin(), original.begin() + kSeedPrefix))
                      .ok());
      ASSERT_NO_FATAL_FAILURE(
          fixture->SeedLoadedLegacyForModelTest(prefix, *overworld_));
      std::copy(original.begin() + kSeedPrefix, original.end(),
                fixture->bytes.begin() + kSeedPrefix);
      ASSERT_TRUE(std::equal(original.begin() + kSeedPrefix, original.end(),
                             fixture->bytes.begin() + kSeedPrefix));
    }
    // Vanilla has 128 item slots; its following code is not a special-world
    // item table. The complete native model needs explicit empty lists for
    // those newly materialized slots, just as the shared helper supplies tail
    // lists when starting from a v3 source.
    const auto version = zelda3::OverworldVersionHelper::GetVersion(rom_);
    if (!zelda3::OverworldVersionHelper::SupportsAreaEnum(version)) {
      const auto root = rom_.ReadLong(zelda3::overworldItemsAddress);
      const auto bank = rom_.ReadByte(zelda3::overworldItemsAddressBank);
      ASSERT_TRUE(root.ok()) << root.status();
      ASSERT_TRUE(bank.ok()) << bank.status();
      std::optional<uint16_t> empty;
      for (int map = 0; map < 128 && !empty; ++map) {
        const auto word = rom_.ReadWord(SnesToPc(*root) + map * 2);
        ASSERT_TRUE(word.ok()) << word.status();
        if (*word < 0x8000)
          continue;
        const auto end = rom_.ReadWord(SnesToPc((*bank << 16) | *word));
        if (end.ok() && *end == 0xFFFF)
          empty = *word;
      }
      ASSERT_TRUE(empty.has_value());
      for (int map = 128; map < fixture->Entry(23).count; ++map)
        fixture->Word(fixture->Entry(23).pc_address + map * 2, *empty);
    }
    // Native phases all have 160 prefix entries. Vanilla's phase-specific
    // 64/144/144 tables need explicit empty lists beyond their real extents.
    const auto sprites = zelda3::GetOverworldSpriteLayout(rom_);
    std::optional<uint16_t> empty_sprites;
    for (int phase = 0; phase < 3 && !empty_sprites; ++phase) {
      for (int map = 0; map < sprites.counts[phase]; ++map) {
        const auto word = rom_.ReadWord(sprites.tables[phase] + map * 2);
        ASSERT_TRUE(word.ok()) << word.status();
        if (*word < 0xC881)
          continue;
        const auto end = rom_.ReadByte(0x40000 + *word);
        if (end.ok() && *end == 0xFF) {
          empty_sprites = *word;
          break;
        }
      }
    }
    ASSERT_TRUE(empty_sprites.has_value());
    for (int phase = 0; phase < 3; ++phase)
      for (int map = sprites.counts[phase]; map < 160; ++map)
        fixture->Word(fixture->Entry(16 + phase).pc_address + map * 2,
                      *empty_sprites);
    fixture->Seal();
  }

  std::string rom_path_;
  Rom rom_;
  std::unique_ptr<zelda3::Overworld> overworld_;
};

TEST_F(OverworldTileRomTest,
       NativeValidationReadsCanonicalTablesAndSkipsUnmaterializedTail) {
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    test::native_overworld::NativeDirectoryFixture fixture(capacity);
    ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
    fixture.UpgradeToRevision4();
    Rom native;
    ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
    OverworldValidateCommandHandler handler;
    absl::Status status;
    const auto json = RunJson(handler, {"--include-tail"}, &native, &status);
    ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
    ASSERT_TRUE(json.is_object()) << json.dump();
    for (const auto* key :
         {"total_maps", "valid_maps", "invalid_maps", "skipped_maps", "maps"})
      ASSERT_TRUE(json.contains(key)) << key << "\n" << json.dump();
    ASSERT_TRUE(json["maps"].is_array());
    ASSERT_EQ(json["maps"].size(), 192);
    EXPECT_EQ(json["total_maps"], 192);
    EXPECT_EQ(json["valid_maps"], capacity);
    EXPECT_EQ(json["invalid_maps"], 0);
    EXPECT_EQ(json["skipped_maps"], 192 - capacity);
    for (int map : {0xA0, 0xBF}) {
      ASSERT_TRUE(json["maps"][map].is_string());
      const auto row =
          nlohmann::json::parse(json["maps"][map].get<std::string>());
      for (const auto* key : {"skipped", "error", "snes_low", "snes_high",
                              "decomp_low", "decomp_high"})
        ASSERT_TRUE(row.contains(key)) << key << "\n" << row.dump();
      if (capacity == 160) {
        EXPECT_EQ(row["skipped"], true);
        EXPECT_EQ(row["error"], "tail not materialized");
        EXPECT_EQ(row["snes_low"], "0x000000");
      } else {
        EXPECT_EQ(row["skipped"], false);
        EXPECT_EQ(row["decomp_low"], true);
        EXPECT_EQ(row["decomp_high"], true);
        const auto pointer =
            native.ReadLong(fixture.Entry(20).pc_address + map * 3);
        ASSERT_TRUE(pointer.ok());
        EXPECT_EQ(HexField(row["snes_high"]), *pointer);
      }
    }
  }
}

TEST_F(OverworldTileRomTest, NativePairKeepsExitPlacementAndHistory) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
  fixture.UpgradeToRevision4();
  Rom native;
  ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld world(&native);
  ASSERT_TRUE(world.Load(&native).ok());
  auto& rows = *world.mutable_exits();
  auto& exit = rows.emplace_back();
  exit.room_id_ = 0x59;
  exit.x_ = 512 + 48;
  exit.y_ = 4 * 512 + 128;
  exit.UpdateMapProperties(0xA1, &world);
  exit.is_automatic_ = false;
  const auto saved = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(saved.ok()) << saved.status();
  const auto expected = saved->exits.back();
  ASSERT_EQ(expected.game_x, 3);
  // Even a one-pixel manually adjusted camera must block the entire change.
  ++exit.x_camera_;
  const auto manual = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(manual.ok());
  const auto group = [&] {
    return world.ConfigureMultiAreaMap(0xA0, zelda3::AreaSizeEnum::WideArea);
  };
  EXPECT_FALSE(group().ok());
  EXPECT_EQ(*world.CaptureNativeAreaSnapshot(), *manual);
  --exit.x_camera_;
  const auto joined = group();
  ASSERT_TRUE(joined.ok()) << joined;
  EXPECT_EQ(exit.map_id_, 0xA0);
  EXPECT_EQ(exit.game_x_, 35);
  EXPECT_FALSE(exit.is_automatic_);
  EXPECT_EQ(exit.x_player_, expected.player_x);
  EXPECT_EQ(exit.y_player_, expected.player_y);
  const auto after = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(after.ok());
  // A different row of the same size must never receive an old camera.
  ++exit.room_id_;
  EXPECT_FALSE(world.RestoreNativeAreaSnapshot(*saved).ok());
  EXPECT_EQ(world.overworld_map(0xA1)->parent(), 0xA0);
  --exit.room_id_;
  ASSERT_TRUE(world.RestoreNativeAreaSnapshot(*saved).ok());
  EXPECT_EQ(world.CaptureNativeAreaSnapshot()->exits.back(), expected);
  EXPECT_FALSE(exit.is_automatic_);
  ASSERT_TRUE(world.RestoreNativeAreaSnapshot(*after).ok());
  EXPECT_EQ(world.CaptureNativeAreaSnapshot()->exits.back(),
            after->exits.back());
  EXPECT_FALSE(exit.is_automatic_);
  const auto split =
      world.ConfigureMultiAreaMap(0xA0, zelda3::AreaSizeEnum::SmallArea);
  ASSERT_TRUE(split.ok()) << split;
  EXPECT_EQ(world.CaptureNativeAreaSnapshot()->exits.back(), expected);
  ASSERT_TRUE(world.RestoreNativeAreaSnapshot(*after).ok());
  EXPECT_EQ(world.CaptureNativeAreaSnapshot()->exits.back(),
            after->exits.back());
}

TEST_F(OverworldTileRomTest, NativeAddSpriteReportsPlacementSlots) {
  for (const size_t spare : {size_t{100}, size_t{10}, size_t{0}}) {
    SCOPED_TRACE(spare);
    test::native_overworld::NativeDirectoryFixture fixture(192);
    ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
    fixture.UpgradeToRevision4();
    auto metadata = fixture.SeedCanonicalPlacementRows();
    while (metadata.placements.size() <
           rom::kNativeAuthoringMetadataSlots - spare) {
      metadata.placements.push_back(
          {metadata.next_placement_id++, rom::NativePlacementState::kPending,
           rom::NativeAuthoringDoorPlacement{0xB0, 0, 0, std::nullopt,
                                             std::nullopt}});
    }
    const auto encoded =
        rom::EncodeNativeOverworldAuthoringMetadata(metadata, 192);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    std::copy(encoded->begin(), encoded->end(),
              fixture.bytes.begin() + fixture.Entry(412).pc_address);
    fixture.Entry(100).count = 512;
    fixture.Seal();
    Rom native;
    ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
    handlers::OverworldAddSpriteCommandHandler handler;
    absl::Status status;
    const auto json =
        RunJson(handler,
                {"--screen=0xB0", "--phase=1", "--id=0x52", "--x=4", "--y=4",
                 "--allow-placement-at=0xB0,4,4"},
                &native, &status);
    ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
    EXPECT_EQ(json.value("placement_slots_total", 0), 255) << json.dump();
    EXPECT_EQ(json.value("placement_slots_available", -1),
              spare == 0 ? 0 : static_cast<int>(spare) - 1)
        << json.dump();
    EXPECT_EQ(json.contains("placement_slots_warning"), spare <= 10)
        << json.dump();
    // Map $B0 stores its lists elsewhere, so this add leaves them alone.
    const auto room = rom::MeasureNativeMainSpriteData(fixture.bytes, {});
    ASSERT_TRUE(room.ok()) << room.status();
    EXPECT_EQ(json.value("main_sprite_bytes_total", 0), room->total)
        << json.dump();
    EXPECT_EQ(json.value("main_sprite_bytes_available", -1),
              room->total - room->used)
        << json.dump();
    EXPECT_EQ(native.vector(), fixture.bytes);
  }
}

// Runs on a copy of a real expanded project when the fixture ROM is one: fill
// its placement table, then add, move and remove one more sprite on disk.
class OverworldFullProjectRomTest : public OverworldTileRomTest {
 protected:
  // The shared setup loads the maps before a current project's page Tile16 is
  // admitted, which fails. Each step here loads its own copy instead.
  void SetUp() override {
    rom_path_ = test::FindOracleRomFixture();
    if (rom_path_.empty())
      GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a copy of an Oracle ROM";
    ASSERT_TRUE(rom_.LoadFromFile(rom_path_).ok());
  }
};

TEST_F(OverworldFullProjectRomTest, FullTableStillAddsMovesAndRemoves) {
  Rom source;
  ASSERT_TRUE(source.LoadFromData(rom_.vector()).ok());
  source.EnableExperimentalPageTile16();
  const auto layout = source.InspectLyraLayout();
  if (!layout.has_authoring_metadata)
    GTEST_SKIP() << "Needs an expanded project ROM with a placement table";
  const auto table = std::find_if(layout.entries.begin(), layout.entries.end(),
                                  [](const auto& e) { return e.id == 412; });
  ASSERT_NE(table, layout.entries.end());
  const auto dir = test::UniqueTempPath("ow_full_project_table");
  std::filesystem::create_directories(dir);
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  });
  const auto path = dir / "edit.sfc";
  {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(source.vector().data()),
               source.size());
  }

  using Row = std::tuple<int, int, int, int, int>;
  struct State {
    std::vector<Row> rows;
    std::vector<uint8_t> table;
    int main_free = 0;
  };
  auto load = [&](Rom& rom) {
    ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
    rom.EnableExperimentalPageTile16();
  };
  auto read = [&] {
    State state;
    Rom rom;
    load(rom);
    zelda3::Overworld world(&rom);
    EXPECT_TRUE(world.Load(&rom).ok());
    for (int phase = 0; phase < 3; ++phase)
      for (const auto& s : *world.mutable_sprites(phase))
        if (!s.deleted())
          state.rows.emplace_back(phase, s.map_id(), s.x(), s.y(), s.id());
    std::sort(state.rows.begin(), state.rows.end());
    state.table.assign(rom.vector().begin() + table->pc_address,
                       rom.vector().begin() + table->pc_address +
                           rom::kNativeAuthoringMetadataSize);
    if (const auto room = world.native_main_sprite_data())
      state.main_free = room->total - room->used;
    return state;
  };
  auto run = [&](handlers::OverworldSpriteEditAction action,
                 std::vector<std::string> args) {
    Rom rom;
    load(rom);
    handlers::OverworldSpriteEditCommandHandler handler(action);
    args.insert(args.end(),
                {"--phase=1", "--experimental-page-tile16", "--write"});
    absl::Status status;
    auto json = RunJson(handler, args, &rom, &status);
    EXPECT_TRUE(status.ok()) << status << "\n" << json.dump();
    EXPECT_EQ(json.value("verified_reload", false), true) << json.dump();
    return json;
  };
  auto add = [&](int map, int x, int y) {
    return run(
        handlers::OverworldSpriteEditAction::kAdd,
        {absl::StrFormat("--screen=0x%02X", map), "--id=0x52",
         absl::StrFormat("--x=%d", x), absl::StrFormat("--y=%d", y),
         absl::StrFormat("--allow-placement-at=0x%02X,%d,%d", map, x, y)});
  };

  // Use up every slot, including the ones deleted sprites gave back.
  const auto first = read();
  int slots = -1;
  for (int n = 0; slots != 0; ++n) {
    ASSERT_LT(n, 24) << "Fixture has too many free slots for this check";
    const auto json = add(0xB0, n, 1);
    ASSERT_FALSE(HasFailure());
    slots = json.value("placement_slots_available", -1);
  }
  const auto full = read();
  RecordProperty("slots_filled",
                 static_cast<int>(full.rows.size() - first.rows.size()));
  RecordProperty("live_sprites", static_cast<int>(first.rows.size()));
  RecordProperty("main_bytes_free", first.main_free);

  // One sea map and one original map, which store their lists apart.
  for (const int map : {0xB0, 0x00}) {
    SCOPED_TRACE(map);
    const auto added = add(map, 30, 3);
    EXPECT_EQ(added.value("placement_slots_available", -1), 0);
    const auto with_added = read();
    EXPECT_EQ(with_added.table, full.table);
    EXPECT_EQ(with_added.rows.size(), full.rows.size() + 1);
    EXPECT_TRUE(std::includes(with_added.rows.begin(), with_added.rows.end(),
                              full.rows.begin(), full.rows.end()));
    if (map == 0x00) {
      EXPECT_LT(with_added.main_free, full.main_free);
      RecordProperty("main_bytes_for_one",
                     full.main_free - with_added.main_free);
    }

    const auto index = absl::StrFormat(
        "--index=%d", static_cast<int>(added["list_after"].size()) - 1);
    const auto screen = absl::StrFormat("--screen=0x%02X", map);
    run(handlers::OverworldSpriteEditAction::kMove,
        {screen, index, "--expect-id=0x52", "--x=29", "--y=5",
         absl::StrFormat("--allow-placement-at=0x%02X,29,5", map)});
    const auto moved = read();
    EXPECT_EQ(moved.table, full.table);
    EXPECT_EQ(moved.rows.size(), full.rows.size() + 1);
    EXPECT_NE(moved.rows, with_added.rows);
    EXPECT_TRUE(std::includes(moved.rows.begin(), moved.rows.end(),
                              full.rows.begin(), full.rows.end()));

    run(handlers::OverworldSpriteEditAction::kRemove,
        {screen, index, "--expect-id=0x52"});
    const auto removed = read();
    EXPECT_EQ(removed.table, full.table);
    EXPECT_EQ(removed.rows, full.rows);
    EXPECT_EQ(removed.main_free, full.main_free);
  }
}

TEST_F(OverworldTileRomTest, LegacyValidationDoesNotInventTailPointerRows) {
  if (overworld_->materialized_map_count() != 160) {
    GTEST_SKIP() << "This control requires a legacy160 fixture";
  }
  OverworldValidateCommandHandler handler;
  absl::Status status;
  const auto json = RunJson(handler, {"--include-tail"}, &rom_, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  ASSERT_TRUE(json.is_object()) << json.dump();
  for (const auto* key : {"total_maps", "skipped_maps", "maps"})
    ASSERT_TRUE(json.contains(key)) << key << "\n" << json.dump();
  ASSERT_TRUE(json["maps"].is_array());
  ASSERT_EQ(json["maps"].size(), 192);
  EXPECT_EQ(json["total_maps"], 192);
  EXPECT_EQ(json["skipped_maps"], 32);
  EXPECT_FALSE(json.contains("baseline_maps_checked"));
  for (int map = 0xA0; map < 0xC0; ++map) {
    ASSERT_TRUE(json["maps"][map].is_string());
    const auto row =
        nlohmann::json::parse(json["maps"][map].get<std::string>());
    for (const auto* key : {"skipped", "error", "snes_low", "snes_high"})
      ASSERT_TRUE(row.contains(key)) << key << "\n" << row.dump();
    EXPECT_EQ(row["skipped"], true);
    EXPECT_EQ(row["error"], "tail not materialized");
    EXPECT_EQ(row["snes_low"], "0x000000");
    EXPECT_EQ(row["snes_high"], "0x000000");
  }
}

TEST_F(OverworldTileRomTest,
       NativeValidationBaselineRejectsValidChangedOriginalTerrain) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
  fixture.UpgradeToRevision4();
  Rom native;
  ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
  OverworldValidateCommandHandler handler;
  const std::vector<std::string> args = {"--include-tail",
                                         "--baseline=" + rom_path_};
  absl::Status status;
  auto json = RunJson(handler, args, &native, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  ASSERT_TRUE(json.is_object()) << json.dump();
  for (const auto* key :
       {"valid_maps", "baseline_maps_checked", "baseline_mismatches"})
    ASSERT_TRUE(json.contains(key)) << key << "\n" << json.dump();
  EXPECT_EQ(json["valid_maps"], 192);
  EXPECT_EQ(json["baseline_maps_checked"], 160);
  EXPECT_EQ(json["baseline_mismatches"], 0);

  // A syntactically valid original-page pointer change leaves every tail page
  // untouched. All streams still decompress, so only the model comparison can
  // reject this semantic loss of saved terrain.
  zelda3::Overworld before(&native);
  ASSERT_TRUE(before.Load(&native).ok());
  fixture.Long(fixture.Entry(20).pc_address, fixture.Snes(0x240010));
  fixture.Long(fixture.Entry(21).pc_address, fixture.Snes(0x240010));
  fixture.Seal();
  ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld changed(&native);
  ASSERT_TRUE(changed.Load(&native).ok());
  const auto& old_special = before.GetMapTiles(2);
  const auto& new_special = changed.GetMapTiles(2);
  for (int map = 0xA0; map < 0xC0; ++map) {
    const int left = (map % 8) * 32;
    const int top = ((map % 64) / 8) * 32;
    for (int x = left; x < left + 32; ++x)
      for (int y = top; y < top + 32; ++y)
        EXPECT_EQ(old_special[x][y], new_special[x][y]);
  }
  json = RunJson(handler, args, &native, &status);
  ASSERT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("baseline terrain changed"));
  ASSERT_TRUE(json.is_object()) << json.dump();
  for (const auto* key :
       {"valid_maps", "baseline_maps_checked", "baseline_mismatches"})
    ASSERT_TRUE(json.contains(key)) << key << "\n" << json.dump();
  EXPECT_EQ(json["valid_maps"], 192);
  EXPECT_EQ(json["baseline_maps_checked"], 160);
  EXPECT_GT(json["baseline_mismatches"].get<int>(), 0);
}

TEST_F(OverworldTileRomTest, GetTileMatchesEditorGridForDarkAndLightWorld) {
  handlers::OverworldGetTileCommandHandler handler;

  // DW $40 sits at the Dark World origin: area (40,10) is canvas (40,10).
  // Decimal and 0x-hex coordinates are the same value.
  for (const std::string x_arg : {"--x=40", "--x=0x28"}) {
    auto json = RunJson(handler, {"--map=0x40", x_arg, "--y=10"}, &rom_);
    ASSERT_TRUE(json.is_object());
    auto& tile = json["Overworld Tile"];
    EXPECT_EQ(tile["x"], 40);
    EXPECT_EQ(tile["world"], "Dark");
    EXPECT_EQ(HexField(tile["tile_id"]), RawWorldTile(1, 40, 10));
  }

  // LW $04: column 4, so canvas x = 128 + area x.
  auto location = overworld::ResolveAreaTileForMap(*overworld_, 0x04, 10, 10);
  ASSERT_TRUE(location.ok()) << location.status();
  auto json = RunJson(handler, {"--map=0x04", "--x=10", "--y=10"}, &rom_);
  auto& tile = json["Overworld Tile"];
  EXPECT_EQ(tile["world_x"], location->world_x);
  EXPECT_EQ(HexField(tile["tile_id"]),
            RawWorldTile(0, location->world_x, location->world_y));
  if (location->parent_map == 0x04) {
    EXPECT_EQ(location->world_x, 138);
  }
}

TEST_F(OverworldTileRomTest, ChildScreenAndBoundsFollowAreaSize) {
  handlers::OverworldGetTileCommandHandler handler;
  const auto* dw40 = overworld_->overworld_map(0x40);
  ASSERT_NE(dw40, nullptr);
  const auto [columns, rows] = overworld::AreaScreenSpan(*dw40);
  const int width = columns * 32;
  const int height = rows * 32;

  // The last valid tile works; one past it fails with OutOfRange.
  auto edge = RunJson(handler,
                      {"--map=0x40", "--x=" + std::to_string(width - 1),
                       "--y=" + std::to_string(height - 1)},
                      &rom_);
  EXPECT_EQ(HexField(edge["Overworld Tile"]["tile_id"]),
            RawWorldTile(1, width - 1, height - 1));
  absl::Status status;
  RunJson(handler, {"--map=0x40", "--x=" + std::to_string(width), "--y=0"},
          &rom_, &status);
  EXPECT_TRUE(absl::IsOutOfRange(status)) << status;

  if (columns == 2) {
    // The child screen resolves to the parent: same tile, same address.
    auto parent = RunJson(handler, {"--map=0x40", "--x=40", "--y=10"}, &rom_);
    auto child = RunJson(handler, {"--map=0x41", "--x=40", "--y=10"}, &rom_);
    EXPECT_EQ(parent["Overworld Tile"]["tile_id"],
              child["Overworld Tile"]["tile_id"]);
    EXPECT_EQ(child["Overworld Tile"]["parent_area"], "0x40");
    EXPECT_EQ(child["Overworld Tile"]["screen"], "0x41");
    EXPECT_EQ(child["Overworld Tile"]["screen_x"], 8);
  }
}

TEST_F(OverworldTileRomTest, FindTileMatchesFeedBackIntoGetTile) {
  handlers::OverworldGetTileCommandHandler get_handler;
  handlers::OverworldFindTileCommandHandler find_handler;
  auto probe = RunJson(get_handler, {"--map=0x40", "--x=40", "--y=10"}, &rom_);
  const std::string tile_id =
      probe["Overworld Tile"]["tile_id"].get<std::string>();

  auto found =
      RunJson(find_handler, {"--tile=" + tile_id, "--map=0x41"}, &rom_);
  auto& matches = found["Overworld Tile Search"]["matches"];
  ASSERT_TRUE(matches.is_array());
  bool saw_probe = false;
  for (auto& match : matches) {
    const int x = match["x"].get<int>();
    const int y = match["y"].get<int>();
    auto again =
        RunJson(get_handler,
                {"--map=" + match["map_id"].get<std::string>(),
                 "--x=" + std::to_string(x), "--y=" + std::to_string(y)},
                &rom_);
    EXPECT_EQ(again["Overworld Tile"]["tile_id"], tile_id);
    saw_probe |= (match["map_id"] == "0x41" && x == 40 && y == 10);
  }
  const auto* dw40 = overworld_->overworld_map(0x40);
  if (overworld::AreaScreenSpan(*dw40).first == 2) {
    EXPECT_TRUE(saw_probe);
  }
}

TEST_F(OverworldTileRomTest, TileStatsCountsMatchTheWorldGrid) {
  handlers::OverworldTileStatsCommandHandler handler;
  auto json = RunJson(handler, {"--top=0"}, &rom_);
  auto& stats = json["Overworld Tile Statistics"];
  ASSERT_TRUE(stats.is_object()) << json.dump();
  const int screens = overworld_->materialized_map_count();
  EXPECT_EQ(stats["screens_scanned"], screens);
  EXPECT_EQ(stats["total_tiles"], screens * 1024);
  auto& counts = stats["tile_counts"];
  ASSERT_TRUE(counts.is_array());
  EXPECT_EQ(stats["unique_tiles"].get<int>(), static_cast<int>(counts.size()));
  EXPECT_GT(counts.size(), 1u) << "a real overworld uses many tile16s";
  int total = 0;
  int previous = counts[0]["count"].get<int>();
  for (auto& entry : counts) {
    const int count = entry["count"].get<int>();
    EXPECT_LE(count, previous);
    previous = count;
    total += count;
  }
  EXPECT_EQ(total, screens * 1024);

  // One screen: recount it straight from the grid.
  auto screen = RunJson(handler, {"--map=0x40", "--top=0"}, &rom_);
  auto& screen_stats = screen["Overworld Tile Statistics"];
  EXPECT_EQ(screen_stats["screens_scanned"], 1);
  std::map<uint16_t, int> expected;
  for (int x = 0; x < 32; ++x) {
    for (int y = 0; y < 32; ++y) {
      ++expected[RawWorldTile(1, x, y)];
    }
  }
  auto& screen_counts = screen_stats["tile_counts"];
  ASSERT_EQ(screen_counts.size(), expected.size());
  for (auto& entry : screen_counts) {
    const int tile_id = HexField(entry["tile_id"]);
    EXPECT_EQ(entry["count"].get<int>(), expected[tile_id]) << tile_id;
  }

  // --tile agrees with overworld-find-tile on the same screen.
  const std::string top_tile =
      screen_stats["screens"][0]["top_tile"].get<std::string>();
  auto tile = RunJson(handler, {"--map=0x40", "--tile=" + top_tile}, &rom_);
  handlers::OverworldFindTileCommandHandler find_handler;
  auto found =
      RunJson(find_handler, {"--tile=" + top_tile, "--map=0x40"}, &rom_);
  EXPECT_EQ(tile["Overworld Tile Statistics"]["tile"]["count"],
            found["Overworld Tile Search"]["matches_found"]);
  EXPECT_EQ(tile["Overworld Tile Statistics"]["screens"][0]["tile_count"],
            found["Overworld Tile Search"]["matches_found"]);
}

TEST_F(OverworldTileRomTest, TileStatsDetailsGroupScreensByGraphicsSource) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
  fixture.UpgradeToRevision4();
  fixture.Seal();
  Rom seeded;
  ASSERT_TRUE(seeded.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld world(&seeded);
  ASSERT_TRUE(world.Load(&seeded).ok());

  // A Tile16 placed in two special-world areas, with a quadrant in a slot
  // below the animated slot 7.
  overworld::TileUsageQuery special;
  special.world = 2;
  const auto usage_or = overworld::CollectTileUsage(world, special);
  ASSERT_TRUE(usage_or.ok()) << usage_or.status();
  const auto& usage = *usage_or;
  uint16_t tile_id = 0;
  int quadrant = -1, slot = -1, area_a = -1, area_b = -1, screen_a = -1,
      screen_b = -1;
  for (size_t i = 0; i < usage.tiles.size() && i < 32 && area_b < 0; ++i) {
    const auto& tile = world.tiles16()[usage.tiles[i].tile_id];
    const gfx::TileInfo infos[] = {tile.tile0_, tile.tile1_, tile.tile2_,
                                   tile.tile3_};
    int q = 0;
    while (q < 4 && infos[q].id_ / 64 >= 7)
      ++q;
    if (q == 4)
      continue;
    auto query = special;
    query.tile_id = usage.tiles[i].tile_id;
    const auto one = overworld::CollectTileUsage(world, query);
    ASSERT_TRUE(one.ok()) << one.status();
    for (const auto& screen : one->screens) {
      if (screen.tile_count == 0)
        continue;
      const int area = world.overworld_map(screen.map_id)->parent();
      if (area_a < 0) {
        area_a = area;
        screen_a = screen.map_id;
      } else if (area != area_a) {
        area_b = area;
        screen_b = screen.map_id;
        break;
      }
    }
    if (area_b >= 0) {
      tile_id = usage.tiles[i].tile_id;
      quadrant = q;
      slot = infos[q].id_ / 64;
    } else {
      area_a = screen_a = -1;
    }
  }
  ASSERT_GE(area_b, 0) << "no Tile16 placed in two areas";

  const auto& groups = fixture.Entry(6);
  auto details_with_sheets = [&](int sheet_a, int sheet_b) {
    std::copy_n(fixture.bytes.begin() + groups.pc_address + area_a * 8, 8,
                fixture.bytes.begin() + groups.pc_address + area_b * 8);
    fixture.bytes[groups.pc_address + area_a * 8 + slot] = sheet_a;
    fixture.bytes[groups.pc_address + area_b * 8 + slot] = sheet_b;
    fixture.Seal();
    Rom rom;
    EXPECT_TRUE(rom.LoadFromData(fixture.bytes).ok());
    handlers::OverworldTileStatsCommandHandler handler;
    return RunJson(
        handler, {"--tile=" + absl::StrFormat("0x%04X", tile_id), "--details"},
        &rom);
  };
  const std::string name_a = absl::StrFormat("0x%02X", screen_a);
  const std::string name_b = absl::StrFormat("0x%02X", screen_b);
  auto group_of = [](const nlohmann::json& tile, const std::string& screen) {
    for (const auto& group : tile["source_groups"]) {
      for (const auto& listed : group["screens"]) {
        if (listed == screen)
          return group;
      }
    }
    return nlohmann::json();
  };

  // Control: same sheets, so both areas resolve to one source group.
  auto same = details_with_sheets(0x10, 0x10);
  auto& same_tile = same["Overworld Tile Statistics"]["tile"];
  ASSERT_TRUE(same_tile.contains("source_groups")) << same.dump();
  int listed = 0;
  for (const auto& group : same_tile["source_groups"])
    listed += static_cast<int>(group["screens"].size());
  EXPECT_EQ(listed, same_tile["screens"].get<int>());
  ASSERT_FALSE(group_of(same_tile, name_a).is_null());
  EXPECT_EQ(group_of(same_tile, name_a), group_of(same_tile, name_b));

  const auto& tile = world.tiles16()[tile_id];
  const gfx::TileInfo infos[] = {tile.tile0_, tile.tile1_, tile.tile2_,
                                 tile.tile3_};
  const auto types = world.all_tiles_types();
  for (int q = 0; q < 4; ++q) {
    const auto& detail = same_tile["quadrants"][q];
    EXPECT_EQ(HexField(detail["word"]), gfx::TileInfoToWord(infos[q]));
    EXPECT_EQ(HexField(detail["tile8_id"]), infos[q].id_);
    EXPECT_EQ(detail["palette"], infos[q].palette_);
    EXPECT_EQ(detail["priority"], infos[q].over_);
    EXPECT_EQ(detail["flip_x"], infos[q].horizontal_mirror_);
    EXPECT_EQ(detail["flip_y"], infos[q].vertical_mirror_);
    if (infos[q].id_ < types.size())
      EXPECT_EQ(HexField(detail["tile_type"]), types[infos[q].id_]);
    else
      EXPECT_EQ(detail["tile_type"], "unresolved");
  }

  // Same words, different sheet in one area: the areas separate.
  auto split = details_with_sheets(0x10, 0x11);
  auto& split_tile = split["Overworld Tile Statistics"]["tile"];
  EXPECT_EQ(split_tile["quadrants"], same_tile["quadrants"]);
  const auto group_a = group_of(split_tile, name_a);
  const auto group_b = group_of(split_tile, name_b);
  ASSERT_FALSE(group_a.is_null());
  ASSERT_FALSE(group_b.is_null());
  EXPECT_NE(group_a, group_b);
  EXPECT_EQ(group_a["quadrants"][quadrant]["sheet"], 0x10);
  EXPECT_EQ(group_b["quadrants"][quadrant]["sheet"], 0x11);

  // Without --details the output is the existing count-only shape.
  fixture.Seal();
  Rom plain_rom;
  ASSERT_TRUE(plain_rom.LoadFromData(fixture.bytes).ok());
  handlers::OverworldTileStatsCommandHandler handler;
  auto plain = RunJson(
      handler, {"--tile=" + absl::StrFormat("0x%04X", tile_id)}, &plain_rom);
  auto expected = split;
  for (const char* key : {"quadrants", "graphics_preview", "source_group_count",
                          "source_groups"}) {
    expected["Overworld Tile Statistics"]["tile"].erase(key);
  }
  EXPECT_EQ(plain, expected);
}

TEST_F(OverworldTileRomTest, TileStatsAndFindTileCoverTheNativeTail) {
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    test::native_overworld::NativeDirectoryFixture fixture(capacity);
    ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
    fixture.UpgradeToRevision4();
    Rom native;
    ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
    zelda3::Overworld world(&native);
    ASSERT_TRUE(world.Load(&native).ok());
    ASSERT_EQ(world.materialized_map_count(), capacity);

    handlers::OverworldTileStatsCommandHandler stats_handler;
    auto all = RunJson(stats_handler, {"--top=0"}, &native);
    auto& stats = all["Overworld Tile Statistics"];
    ASSERT_TRUE(stats.is_object()) << all.dump();
    EXPECT_EQ(stats["screens_scanned"], capacity);
    EXPECT_EQ(stats["total_tiles"], capacity * 1024);
    ASSERT_EQ(stats["screens"].size(), capacity);
    EXPECT_EQ(stats["screens"].back()["map_id"],
              absl::StrFormat("0x%02X", capacity - 1));
    ASSERT_EQ(stats["worlds"].size(), 3u);
    EXPECT_EQ(stats["worlds"][2]["screens"], capacity - 0x80);

    // $BF is the last tail screen: local 0x3F at grid (224,224).
    const uint16_t tile_id = world.GetMapTiles(2)[224][224];
    const std::string tile = absl::StrFormat("0x%04X", tile_id);
    handlers::OverworldFindTileCommandHandler find_handler;
    absl::Status stats_status;
    absl::Status find_status;
    auto one = RunJson(stats_handler, {"--map=0xBF", "--tile=" + tile}, &native,
                       &stats_status);
    auto found = RunJson(find_handler, {"--map=0xBF", "--tile=" + tile},
                         &native, &find_status);
    if (capacity == 160) {
      EXPECT_FALSE(stats_status.ok());
      EXPECT_FALSE(find_status.ok());
      continue;
    }
    ASSERT_TRUE(stats_status.ok()) << stats_status;
    ASSERT_TRUE(find_status.ok()) << find_status;
    auto& screen = one["Overworld Tile Statistics"];
    EXPECT_EQ(screen["screens_scanned"], 1);
    const int count = screen["tile"]["count"].get<int>();
    EXPECT_GE(count, 1);
    EXPECT_EQ(found["Overworld Tile Search"]["matches_found"], count);
    for (auto& match : found["Overworld Tile Search"]["matches"]) {
      EXPECT_EQ(match["map_id"], "0xBF");
    }
  }
}

// Catalog one area into a fresh file; `out` receives the export on success.
absl::Status RunTerrainCatalog(Rom* rom, const std::string& map,
                               nlohmann::json* out = nullptr) {
  const auto path = test::UniqueTempPath("terrain_catalog", ".json");
  handlers::OverworldTerrainCatalogCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--map=" + map, "--out=" + path.string(), "--format=json"},
                  rom, &output);
  if (status.ok() && out != nullptr) {
    std::ifstream file(path);
    *out = nlohmann::json::parse(file);
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);
  return status;
}

TEST_F(OverworldTileRomTest, TerrainCatalogCoversTheNativeTail) {
  // A standard ROM's $A0-$BF slots are blank fill, not catalog data.
  ASSERT_FALSE(rom::IsNativeSpecialOverworldLayout(rom_.InspectLyraLayout()));
  auto status = RunTerrainCatalog(&rom_, "0xA0");
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("160-map overworld"));

  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    test::native_overworld::NativeDirectoryFixture fixture(capacity);
    ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
    fixture.UpgradeToRevision4();
    Rom native;
    ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
    nlohmann::json catalog;
    status = RunTerrainCatalog(&native, "0xBF", &catalog);
    if (capacity == 160) {
      EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
      continue;
    }
    ASSERT_TRUE(status.ok()) << status;
    zelda3::Overworld world(&native);
    ASSERT_TRUE(world.Load(&native).ok());
    EXPECT_EQ(catalog["parent_area"], 0xBF);
    EXPECT_EQ(catalog["profile"]["world"], 2);
    // $BF is local 0x3F of the special world: grid origin (224,224).
    const auto& grid = world.GetMapTiles(2);
    int cells = 0;
    for (const auto& record : catalog["records"]) {
      for (const auto& at : record["occurrences"]) {
        EXPECT_EQ(record["tile_id"],
                  grid[224 + at[0].get<int>()][224 + at[1].get<int>()]);
        ++cells;
      }
      for (const auto& quadrant : record["quadrants"]) {
        EXPECT_NE(quadrant["graphics_source"]["kind"], "none");
      }
    }
    EXPECT_EQ(cells, 32 * 32);
  }
}

TEST_F(OverworldTileRomTest, TerrainCatalogExportsAnExplicitNativeSheetZero) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
  fixture.UpgradeToRevision4();
  Rom native;
  ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld world(&native);
  ASSERT_TRUE(world.Load(&native).ok());
  const auto& tile = world.tiles16()[world.GetMapTiles(2)[224][224]];
  // A main slot below the animated slot 7 that $BF's first Tile16 reads.
  int slot = -1;
  for (const auto& quadrant :
       {tile.tile0_, tile.tile1_, tile.tile2_, tile.tile3_}) {
    if (quadrant.id_ / 64 < 7) {
      slot = quadrant.id_ / 64;
      break;
    }
  }
  ASSERT_GE(slot, 0);

  // Control: the seeded custom tile group names a nonzero sheet.
  nlohmann::json control;
  ASSERT_TRUE(RunTerrainCatalog(&native, "0xBF", &control).ok());
  ASSERT_NE(control["profile"]["sheets"][slot], 0);

  // Tile group ID $00 is an explicit sheet 0 ($FF would inherit).
  fixture.bytes[fixture.Entry(6).pc_address + 0xBF * 8 + slot] = 0;
  fixture.Seal();
  Rom zeroed;
  ASSERT_TRUE(zeroed.LoadFromData(fixture.bytes).ok());
  nlohmann::json catalog;
  const auto status = RunTerrainCatalog(&zeroed, "0xBF", &catalog);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(catalog["profile"]["sheets"][slot], 0);

  auto data = std::make_unique<zelda3::GameData>();
  zelda3::LoadOptions options;
  options.expand_rom = false;
  ASSERT_TRUE(zelda3::LoadGameData(zeroed, *data, options).ok());
  int checked = 0;
  for (const auto& record : catalog["records"]) {
    for (const auto& quadrant : record["quadrants"]) {
      const int id = quadrant["tile8_id"];
      if (id / 64 != slot)
        continue;
      EXPECT_EQ(quadrant["graphics_source"]["kind"], "sheet");
      EXPECT_EQ(quadrant["graphics_source"]["sheet"], 0);
      const auto mask = zelda3::Tile8SourceTransparency(
          data->graphics_buffer, 0, id, quadrant["flip_x"].get<bool>(),
          quadrant["flip_y"].get<bool>());
      ASSERT_TRUE(mask.ok()) << mask.status();
      EXPECT_EQ(quadrant["transparent_pixels"],
                std::count(mask->begin(), mask->end(), 1));
      ++checked;
    }
  }
  EXPECT_GT(checked, 0);
}

TEST_F(OverworldTileRomTest, TerrainCatalogRefusesACharacterWithoutASource) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
  fixture.UpgradeToRevision4();
  int slot = -1;
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
    zelda3::Overworld world(&rom);
    ASSERT_TRUE(world.Load(&rom).ok());
    const auto& tile = world.tiles16()[world.GetMapTiles(2)[224][224]];
    for (const auto& quadrant :
         {tile.tile0_, tile.tile1_, tile.tile2_, tile.tile3_}) {
      if (quadrant.id_ / 64 < 7) {
        slot = quadrant.id_ / 64;
        break;
      }
    }
  }
  ASSERT_GE(slot, 0);

  // Tile group ID $FE names a sheet past the decoded graphics store.
  fixture.bytes[fixture.Entry(6).pc_address + 0xBF * 8 + slot] = 0xFE;
  fixture.Seal();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  {
    auto data = std::make_unique<zelda3::GameData>();
    zelda3::LoadOptions options;
    options.expand_rom = false;
    ASSERT_TRUE(zelda3::LoadGameData(rom, *data, options).ok());
    ASSERT_LT(data->graphics_buffer.size(), 0xFFu * 0x1000);
    auto world = std::make_unique<zelda3::Overworld>(&rom);
    world->SetGameData(data.get());
    ASSERT_TRUE(world->Load(&rom).ok());
    ASSERT_TRUE(world->EnsureMapBuilt(0xBF).ok());
    const auto* map = world->overworld_map(0xBF);
    ASSERT_EQ(map->GraphicsSourceForCharacter(slot * 64).kind,
              zelda3::OverworldMap::GraphicsCharacterSource::Kind::kNone);
  }
  const auto status = RunTerrainCatalog(&rom, "0xBF");
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr(absl::StrFormat(
                  "from slot %d, which has no graphics source", slot)));
}

TEST_F(OverworldTileRomTest, TerrainCatalogAdmitsOnlyPagesThatMatchTheArea) {
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = false;
  test::native_overworld::NativeDirectoryFixture fixture(192);
  ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
  fixture.UpgradeToRevision4();
  // Appearance flags are valid only from $80; find a multi-page special area.
  int parent = -1;
  int page = -1;
  for (int map = 0x80; map < 0xA0 && page < 0; ++map) {
    const auto* area = overworld_->overworld_map(map);
    if (area->parent() != map)
      continue;
    parent = map;
    if (area->area_size() == zelda3::AreaSizeEnum::LargeArea ||
        area->area_size() == zelda3::AreaSizeEnum::WideArea) {
      page = map + 1;
    } else if (area->area_size() == zelda3::AreaSizeEnum::TallArea) {
      page = map + 8;
    }
  }
  ASSERT_GE(page, 0);
  const std::string map = absl::StrFormat("0x%02X", page);
  auto catalog_of = [&](nlohmann::json* out) {
    fixture.Seal();
    Rom rom;
    EXPECT_TRUE(rom.LoadFromData(fixture.bytes).ok());
    return RunTerrainCatalog(&rom, map, out);
  };
  nlohmann::json control;
  ASSERT_TRUE(catalog_of(&control).ok());

  // The page takes its own rows, copied from the parent: same build, same
  // profile as the inherited control.
  for (uint16_t id : {1, 2, 3, 4, 5, 6, 26, 27, 31}) {
    const auto& entry = fixture.Entry(id);
    std::copy_n(
        fixture.bytes.begin() + entry.pc_address + parent * entry.stride,
        entry.stride,
        fixture.bytes.begin() + entry.pc_address + page * entry.stride);
  }
  fixture.bytes[fixture.Entry(410).pc_address + page] = 1;
  nlohmann::json same;
  const auto same_status = catalog_of(&same);
  ASSERT_TRUE(same_status.ok()) << same_status;
  EXPECT_EQ(same["profile_fingerprint"], control["profile_fingerprint"]);
  EXPECT_EQ(same["records"], control["records"]);

  const uint32_t slot0 = fixture.Entry(6).pc_address;
  fixture.bytes[slot0 + parent * 8] = 0x10;
  fixture.bytes[slot0 + page * 8] = 0x11;
  // By default the page draws with the parent's profile, so the area profile
  // describes it even with its own different main sheet stored.
  auto status = catalog_of(nullptr);
  EXPECT_TRUE(status.ok()) << status;

  // Preview mode draws the page with its own rows: a different main sheet on
  // that page is not described by the area profile.
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
  status = catalog_of(nullptr);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("differs from the parent's"));

  // Point sheet $11 at sheet $10's data: the page now builds pixel-identical
  // graphics, yet its characters still come from another sheet.
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
    auto data = std::make_unique<zelda3::GameData>();
    zelda3::LoadOptions options;
    options.expand_rom = false;
    ASSERT_TRUE(zelda3::LoadGameData(rom, *data, options).ok());
    const auto& table = data->gfx_sheet_table;
    ASSERT_GT(table.count, 0x11u);
    for (uint32_t pc : {table.bank_pc, table.high_pc, table.low_pc}) {
      fixture.bytes[pc + 0x11] = fixture.bytes[pc + 0x10];
    }
  }
  fixture.Seal();
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
    auto data = std::make_unique<zelda3::GameData>();
    zelda3::LoadOptions options;
    options.expand_rom = false;
    ASSERT_TRUE(zelda3::LoadGameData(rom, *data, options).ok());
    auto world_owner = std::make_unique<zelda3::Overworld>(&rom);
    auto& world = *world_owner;
    world.SetGameData(data.get());
    ASSERT_TRUE(world.Load(&rom).ok());
    ASSERT_TRUE(world.EnsureMapBuilt(parent).ok());
    ASSERT_TRUE(world.EnsureMapBuilt(page).ok());
    const auto* a = world.overworld_map(parent);
    const auto* b = world.overworld_map(page);
    ASSERT_EQ(a->static_graphics(0), 0x10);
    ASSERT_EQ(b->static_graphics(0), 0x11);
    ASSERT_EQ(a->current_graphics(), b->current_graphics());
    ASSERT_TRUE(a->current_palette() == b->current_palette());
  }
  status = catalog_of(nullptr);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("differs from the parent's"));
}

std::filesystem::path CopyRomTo(const std::string& source,
                                const std::filesystem::path& dir) {
  std::filesystem::create_directories(dir);
  const auto target = dir / "work.sfc";
  std::filesystem::copy_file(source, target,
                             std::filesystem::copy_options::overwrite_existing);
  return target;
}

std::vector<uint8_t> ReadBytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

TEST_F(OverworldTileRomTest, SetTileDryRunLeavesRomAndFileUnchanged) {
  const auto dir = test::UniqueTempPath("ow_tile_dry");
  const auto work = CopyRomTo(rom_path_, dir);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(work.string()).ok());
  const auto memory_before = rom.vector();
  const auto file_before = ReadBytes(work);

  const uint16_t current = RawWorldTile(1, 40, 10);
  const uint16_t replacement = current == 0x0001 ? 0x0002 : 0x0001;
  handlers::OverworldSetTileCommandHandler handler;
  auto json = RunJson(handler,
                      {"--map=0x40", "--x=40", "--y=10",
                       absl::StrFormat("--tile=0x%04X", replacement)},
                      &rom);
  auto& write = json["Overworld Tile Write"];
  EXPECT_EQ(write["mode"], "dry-run");
  EXPECT_EQ(write["write_status"], "dry-run");
  EXPECT_EQ(write["verified_grid"], true);
  EXPECT_EQ(write["bytes_outside_save_ranges"], 0);
  ASSERT_TRUE(write["changed_bytes"].is_number());
  EXPECT_GT(write["changed_bytes"].get<int>(), 0);
  EXPECT_EQ(rom.vector(), memory_before);
  EXPECT_EQ(ReadBytes(work), file_before);
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST_F(OverworldTileRomTest, SetTileWriteChangesOnlyTheRequestedTile) {
  const auto dir = test::UniqueTempPath("ow_tile_write");
  const auto work = CopyRomTo(rom_path_, dir);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(work.string()).ok());

  auto location = overworld::ResolveAreaTileForMap(*overworld_, 0x04, 10, 10);
  ASSERT_TRUE(location.ok()) << location.status();
  const uint16_t current =
      RawWorldTile(0, location->world_x, location->world_y);
  const uint16_t replacement = current == 0x0001 ? 0x0002 : 0x0001;

  handlers::OverworldSetTileCommandHandler handler;
  auto json =
      RunJson(handler,
              {"--map=0x04", "--x=10", "--y=10",
               absl::StrFormat("--tile=0x%04X", replacement), "--write"},
              &rom);
  auto& write = json["Overworld Tile Write"];
  ASSERT_EQ(write["save_status"], "saved") << json.dump();
  EXPECT_EQ(write["verified_reload"], true);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(work.string()).ok());
  zelda3::Overworld after(&reopened);
  ASSERT_TRUE(after.Load(&reopened).ok());
  const auto want = overworld_->map_tiles();
  const auto got = after.map_tiles();
  int differences = 0;
  for (int x = 0; x < 256; ++x) {
    for (int y = 0; y < 256; ++y) {
      differences += want.light_world[x][y] != got.light_world[x][y];
      differences += want.dark_world[x][y] != got.dark_world[x][y];
      differences += want.special_world[x][y] != got.special_world[x][y];
    }
  }
  EXPECT_EQ(differences, 1);
  EXPECT_EQ(got.light_world[location->world_x][location->world_y], replacement);
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST_F(OverworldTileRomTest, SetTileWriteRefusesOracleCheckoutRom) {
  const auto root = test::UniqueTempPath("ow_tile_guard");
  const auto work = CopyRomTo(rom_path_, root / "Roms");
  std::ofstream(root / "Oracle_main.asm") << "; main\n";
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(work.string()).ok());
  const auto file_before = ReadBytes(work);

  handlers::OverworldSetTileCommandHandler handler;
  absl::Status status;
  RunJson(handler, {"--map=0x40", "--x=1", "--y=1", "--tile=0x0001", "--write"},
          &rom, &status);
  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_EQ(ReadBytes(work), file_before);
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

namespace {

std::filesystem::path WriteChangesFile(const std::filesystem::path& dir,
                                       const nlohmann::json& changes) {
  std::filesystem::create_directories(dir);
  const auto path = dir / "changes.json";
  std::ofstream(path) << changes.dump();
  return path;
}

}  // namespace

TEST_F(OverworldTileRomTest, SetTilesWriteAppliesEveryChangeInOneSave) {
  const auto dir = test::UniqueTempPath("ow_tiles_write");
  const auto work = CopyRomTo(rom_path_, dir);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(work.string()).ok());

  struct Want {
    int map, x, y;
  };
  const std::vector<Want> wants = {
      {0x04, 10, 10}, {0x04, 11, 10}, {0x40, 40, 10}};
  nlohmann::json changes = nlohmann::json::array();
  std::vector<std::pair<overworld::AreaTileLocation, uint16_t>> expected;
  for (const auto& want : wants) {
    auto location =
        overworld::ResolveAreaTileForMap(*overworld_, want.map, want.x, want.y);
    ASSERT_TRUE(location.ok()) << location.status();
    const uint16_t current =
        RawWorldTile(location->world, location->world_x, location->world_y);
    const uint16_t replacement = current == 0x0001 ? 0x0002 : 0x0001;
    changes.push_back({{"map", absl::StrFormat("0x%02X", want.map)},
                       {"x", want.x},
                       {"y", want.y},
                       {"before", absl::StrFormat("%X", current)},
                       {"after", absl::StrFormat("%X", replacement)}});
    expected.emplace_back(*location, replacement);
  }
  const auto changes_path = WriteChangesFile(dir, changes);

  handlers::OverworldSetTilesCommandHandler handler;
  auto json =
      RunJson(handler, {"--changes=" + changes_path.string(), "--write"}, &rom);
  auto& write = json["Overworld Tiles Write"];
  ASSERT_EQ(write["save_status"], "saved") << json.dump();
  EXPECT_EQ(write["tiles_to_change"], 3);
  EXPECT_EQ(write["bytes_outside_save_ranges"], 0);
  EXPECT_EQ(write["readback_mismatches"], 0);
  ASSERT_EQ(write["changes"].size(), 3u);
  for (const auto& row : write["changes"]) {
    EXPECT_EQ(row["readback_ok"], true) << row.dump();
  }

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(work.string()).ok());
  zelda3::Overworld after(&reopened);
  ASSERT_TRUE(after.Load(&reopened).ok());
  int differences = 0;
  for (int world = 0; world < 3; ++world) {
    const auto& want_grid = overworld_->GetMapTiles(world);
    const auto& got_grid = after.GetMapTiles(world);
    for (int x = 0; x < 256; ++x)
      for (int y = 0; y < 256; ++y)
        differences += want_grid[x][y] != got_grid[x][y];
  }
  EXPECT_EQ(differences, 3);
  for (const auto& [location, tile] : expected) {
    EXPECT_EQ(
        after.GetMapTiles(location.world)[location.world_x][location.world_y],
        tile);
  }
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST_F(OverworldTileRomTest, SetTilesDryRunReportsReadbackAndWritesNothing) {
  const auto dir = test::UniqueTempPath("ow_tiles_dry");
  const auto work = CopyRomTo(rom_path_, dir);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(work.string()).ok());
  const auto memory_before = rom.vector();
  const auto file_before = ReadBytes(work);

  const uint16_t current = RawWorldTile(1, 40, 10);
  const uint16_t replacement = current == 0x0001 ? 0x0002 : 0x0001;
  const auto changes_path = WriteChangesFile(
      dir, nlohmann::json::array({{{"map", "40"},
                                   {"x", 40},
                                   {"y", "10"},
                                   {"after", static_cast<int>(replacement)}}}));
  handlers::OverworldSetTilesCommandHandler handler;
  auto json = RunJson(handler, {"--changes=" + changes_path.string()}, &rom);
  auto& write = json["Overworld Tiles Write"];
  EXPECT_EQ(write["mode"], "dry-run");
  EXPECT_EQ(write["write_status"], "dry-run");
  EXPECT_EQ(write["verified_grid"], true);
  ASSERT_EQ(write["changes"].size(), 1u);
  EXPECT_EQ(HexField(write["changes"][0]["readback"]), replacement);
  EXPECT_EQ(HexField(write["changes"][0]["tile_before"]), current);
  EXPECT_EQ(rom.vector(), memory_before);
  EXPECT_EQ(ReadBytes(work), file_before);
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST_F(OverworldTileRomTest, SetTilesBeforeMismatchRefusesWholeBatch) {
  const auto dir = test::UniqueTempPath("ow_tiles_guard");
  const auto work = CopyRomTo(rom_path_, dir);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(work.string()).ok());
  const auto memory_before = rom.vector();
  const auto file_before = ReadBytes(work);

  auto location = overworld::ResolveAreaTileForMap(*overworld_, 0x04, 10, 10);
  ASSERT_TRUE(location.ok()) << location.status();
  const uint16_t current =
      RawWorldTile(0, location->world_x, location->world_y);
  const uint16_t wrong = static_cast<uint16_t>(current ^ 0x0001);
  const auto changes_path = WriteChangesFile(
      dir, nlohmann::json::array(
               {{{"map", "0x04"}, {"x", 10}, {"y", 10}, {"after", "0001"}},
                {{"map", "0x04"},
                 {"x", 11},
                 {"y", 10},
                 {"before", absl::StrFormat("%X", wrong)},
                 {"after", "0002"}},
                // Same world tile as the first entry: refused as a duplicate.
                {{"map", "0x04"}, {"x", 10}, {"y", 10}, {"after", "0003"}}}));
  // Point the guard at the second entry's real tile.
  auto second = overworld::ResolveAreaTileForMap(*overworld_, 0x04, 11, 10);
  ASSERT_TRUE(second.ok());
  if (RawWorldTile(0, second->world_x, second->world_y) == wrong) {
    GTEST_SKIP() << "fixture tile happens to equal the wrong guard";
  }

  handlers::OverworldSetTilesCommandHandler handler;
  absl::Status status;
  auto json =
      RunJson(handler, {"--changes=" + changes_path.string(), "--write"}, &rom,
              &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  if (!json.is_discarded()) {
    auto& write = json["Overworld Tiles Write"];
    EXPECT_EQ(write["write_status"], "refused");
    EXPECT_EQ(write["problem_count"], 2);
  }
  EXPECT_EQ(rom.vector(), memory_before);
  EXPECT_EQ(ReadBytes(work), file_before);
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST_F(OverworldTileRomTest, SetTilesWriteRefusesOracleCheckoutRom) {
  const auto root = test::UniqueTempPath("ow_tiles_checkout");
  const auto work = CopyRomTo(rom_path_, root / "Roms");
  std::ofstream(root / "Oracle_main.asm") << "; main\n";
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(work.string()).ok());
  const auto file_before = ReadBytes(work);
  const auto changes_path = WriteChangesFile(
      root, nlohmann::json::array(
                {{{"map", "0x40"}, {"x", 1}, {"y", 1}, {"after", "0001"}}}));

  handlers::OverworldSetTilesCommandHandler handler;
  absl::Status status;
  RunJson(handler, {"--changes=" + changes_path.string(), "--write"}, &rom,
          &status);
  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_EQ(ReadBytes(work), file_before);
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

TEST_F(OverworldTileRomTest,
       SetTilesFillsStampsOverlapGuardOutputAndPlacementCheck) {
  const auto dir = test::UniqueTempPath("ow_tiles_stamps");
  const auto work = CopyRomTo(rom_path_, dir);
  const auto out_rom = dir / "staged.sfc";
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(work.string()).ok());
  const auto source_before = ReadBytes(work);

  // First test stamp overlap rejection cleanly refuses without mutating ROM.
  const nlohmann::json overlap_doc = {
      {"default_map", "0x40"},
      {"reject_stamp_overlap", true},
      {"stamps", nlohmann::json::array({
                     {{"name", "tree_a"},
                      {"x", 4},
                      {"y", 4},
                      {"rows", nlohmann::json::array({
                                   nlohmann::json::array({"0x0001", "0x0002"}),
                                   nlohmann::json::array({"0x0003", "0x0004"}),
                               })}},
                     {{"name", "stele_b"},
                      {"x", 5},
                      {"y", 5},
                      {"rows", nlohmann::json::array({
                                   nlohmann::json::array({"0x0005", "0x0006"}),
                               })}},
                 })},
  };
  const auto overlap_path = WriteChangesFile(dir, overlap_doc);
  handlers::OverworldSetTilesCommandHandler handler;
  absl::Status overlap_status;
  auto overlap_json = RunJson(handler, {"--changes=" + overlap_path.string()},
                              &rom, &overlap_status);
  EXPECT_TRUE(absl::IsFailedPrecondition(overlap_status)) << overlap_status;
  if (!overlap_json.is_discarded()) {
    EXPECT_EQ(overlap_json["Overworld Tiles Write"]["write_status"], "refused");
  }

  // Now test layered fill + stamp (with transparent cell) + --check-placements
  // + --output to a fresh ROM file (leaving source untouched).
  const nlohmann::json layered_doc = {
      {"default_map", "0x40"},
      {"reject_stamp_overlap", true},
      {"fills",
       nlohmann::json::array({
           {{"x", 4}, {"y", 4}, {"w", 3}, {"h", 2}, {"after", "0x0001"}},
       })},
      {"stamps", nlohmann::json::array({
                     {{"name", "mini_plaza"},
                      {"x", 4},
                      {"y", 4},
                      {"rows", nlohmann::json::array({
                                   nlohmann::json::array({"0x0002", nullptr}),
                                   nlohmann::json::array({".", "0x0003"}),
                               })}},
                 })},
  };
  const auto layered_path = WriteChangesFile(dir, layered_doc);
  auto write_json =
      RunJson(handler,
              {"--changes=" + layered_path.string(),
               "--output=" + out_rom.string(), "--check-placements", "--write"},
              &rom);
  const auto& write = write_json["Overworld Tiles Write"];
  ASSERT_EQ(write["save_status"], "saved") << write_json.dump();
  EXPECT_EQ(write["fills_count"], 1);
  EXPECT_EQ(write["stamps_count"], 1);
  EXPECT_EQ(write["readback_mismatches"], 0);
  EXPECT_TRUE(write.contains("placement_audit"));
  EXPECT_TRUE(std::filesystem::exists(out_rom));
  EXPECT_EQ(ReadBytes(work), source_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(out_rom.string()).ok());
  zelda3::Overworld after(&reopened);
  ASSERT_TRUE(after.Load(&reopened).ok());
  auto loc00 = overworld::ResolveAreaTileForMap(after, 0x40, 4, 4);
  auto loc10 = overworld::ResolveAreaTileForMap(after, 0x40, 5, 4);
  auto loc01 = overworld::ResolveAreaTileForMap(after, 0x40, 4, 5);
  auto loc11 = overworld::ResolveAreaTileForMap(after, 0x40, 5, 5);
  ASSERT_TRUE(loc00.ok() && loc10.ok() && loc01.ok() && loc11.ok());
  EXPECT_EQ(*overworld::ReadAreaTile(after, *loc00), 0x0002);
  EXPECT_EQ(*overworld::ReadAreaTile(after, *loc10), 0x0001);  // transparent
  EXPECT_EQ(*overworld::ReadAreaTile(after, *loc01), 0x0001);  // "." skip
  EXPECT_EQ(*overworld::ReadAreaTile(after, *loc11), 0x0003);

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

TEST_F(OverworldTileRomTest,
       NativeSetTileUsesNormalWriterAndPreservesDryRunFailureAndReopen) {
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kSaveOverworldMaps = true;
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    test::native_overworld::NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(rom_, *overworld_);
    fixture.UpgradeToRevision4();
    if (capacity == 192) {
      for (int map : {0xB0, 0xB1, 0xB8, 0xB9}) {
        fixture.bytes[fixture.Entry(7).pc_address + map] = 0xB0;
        fixture.bytes[fixture.Entry(30).pc_address + map] = 1;
      }
      fixture.Seal();
    }
    const auto dir = test::UniqueTempPath("ow_native_tile");
    std::filesystem::create_directories(dir);
    auto cleanup = absl::MakeCleanup([&] {
      std::error_code ec;
      std::filesystem::remove_all(dir, ec);
    });
    const auto path = dir / "edit.sfc";
    {
      std::ofstream file(path, std::ios::binary);
      file.write(reinterpret_cast<const char*>(fixture.bytes.data()),
                 fixture.bytes.size());
    }
    Rom rom;
    ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
    zelda3::Overworld before(&rom);
    ASSERT_TRUE(before.Load(&rom).ok());
    const int map = capacity == 192 ? 0xB1 : 0x00;
    const int x = capacity == 192 ? 40 : 1;
    const auto location = overworld::ResolveAreaTileForMap(before, map, x, 2);
    ASSERT_TRUE(location.ok()) << location.status();
    const auto old_tile = overworld::ReadAreaTile(before, *location);
    ASSERT_TRUE(old_tile.ok());
    const uint16_t replacement = *old_tile == 1 ? 2 : 1;
    std::vector<std::string> args = {
        absl::StrFormat("--map=%02X", map), absl::StrFormat("--x=%d", x),
        "--y=2", absl::StrFormat("--tile=%03X", replacement)};
    handlers::OverworldGetTileCommandHandler get;
    const auto read = RunJson(get, {args[0], args[1], "--y=2"}, &rom);
    ASSERT_TRUE(read.is_object()) << read.dump();
    EXPECT_EQ(HexField(read["Overworld Tile"]["tile_id"]), *old_tile);
    if (capacity == 192) {
      const auto last = RunJson(get, {"--map=BF", "--x=31", "--y=31"}, &rom);
      EXPECT_EQ(HexField(last["Overworld Tile"]["map_id"]), 0xBF);
    }
    handlers::OverworldSetTileCommandHandler set;
    const auto initial = rom.vector();
    const bool dirty = rom.dirty();
    absl::Status status;
    const auto dry = RunJson(set, args, &rom, &status);
    ASSERT_TRUE(status.ok()) << status << dry.dump();
    EXPECT_EQ(dry["Overworld Tile Write"]["write_status"], "dry-run");
    EXPECT_EQ(rom.vector(), initial);
    EXPECT_EQ(rom.dirty(), dirty);
    EXPECT_EQ(ReadBytes(path), initial);
    auto write_args = args;
    write_args.push_back("--write");
    {
      ScopedRomReadOnly read_only(rom);
      RunJson(set, write_args, &rom, &status);
      EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
      EXPECT_EQ(rom.vector(), initial);
      EXPECT_EQ(ReadBytes(path), initial);
    }
    {
      test::ScopedRomStagingFailure failure;
      RunJson(set, write_args, &rom, &status);
      EXPECT_FALSE(status.ok());
      EXPECT_EQ(rom.vector(), initial);
      EXPECT_EQ(rom.dirty(), dirty);
      EXPECT_EQ(ReadBytes(path), initial);
    }
    const auto saved = RunJson(set, write_args, &rom, &status);
    ASSERT_TRUE(status.ok()) << status << saved.dump();
    EXPECT_EQ(saved["Overworld Tile Write"]["verified_reload"], true);
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(path.string()).ok());
    zelda3::Overworld after(&reopened);
    ASSERT_TRUE(after.Load(&reopened).ok());
    size_t differences = 0;
    for (int world = 0; world < 3; ++world) {
      const auto& old_grid = before.GetMapTiles(world);
      const auto& new_grid = after.GetMapTiles(world);
      ASSERT_EQ(new_grid.size(), old_grid.size());
      for (size_t col = 0; col < old_grid.size(); ++col) {
        ASSERT_EQ(new_grid[col].size(), old_grid[col].size());
        for (size_t row = 0; row < old_grid[col].size(); ++row)
          differences += new_grid[col][row] != old_grid[col][row];
      }
    }
    EXPECT_EQ(differences, 1);
    EXPECT_EQ(*overworld::ReadAreaTile(after, *location), replacement);
    const auto saved_bytes = reopened.vector();
    RunJson(get, {capacity == 160 ? "--map=A0" : "--map=C0", "--x=0", "--y=0"},
            &reopened, &status);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
    EXPECT_EQ(reopened.vector(), saved_bytes);
    RunJson(set,
            {capacity == 160 ? "--map=A0" : "--map=C0", "--x=0", "--y=0",
             "--tile=001", "--write"},
            &reopened, &status);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
    EXPECT_EQ(reopened.vector(), saved_bytes);
    EXPECT_EQ(ReadBytes(path), saved_bytes);
  }
}

TEST_F(OverworldTileRomTest, NativeSpriteEditUsesNormalSaveAndReopens) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.SeedLoadedLegacyForModelTest(rom_, *overworld_);
  fixture.UpgradeToRevision4();
  const auto dir = test::UniqueTempPath("ow_native_sprite");
  std::filesystem::create_directories(dir);
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  });
  const auto path = dir / "edit.sfc";
  {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(fixture.bytes.data()),
               fixture.bytes.size());
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
  auto live_rows = [](zelda3::Overworld& world, int map) {
    std::vector<zelda3::Sprite> rows;
    for (const auto& sprite : *world.mutable_sprites(1))
      if (!sprite.deleted() && sprite.map_id() == map)
        rows.push_back(sprite);
    return rows;
  };
  zelda3::Overworld before(&rom);
  ASSERT_TRUE(before.Load(&rom).ok());
  const auto old_rows = live_rows(before, 0x00);
  ASSERT_FALSE(old_rows.empty());
  const auto& last = old_rows.back();
  ASSERT_EQ(last.overworld_x_flags() | last.overworld_y_flags(), 0);

  // The seeded original list region is full, so free a row before adding.
  handlers::OverworldSpriteEditCommandHandler remove(
      handlers::OverworldSpriteEditAction::kRemove);
  const std::vector<std::string> args = {
      "--screen=0x00", "--phase=1",
      absl::StrFormat("--index=%d", static_cast<int>(old_rows.size()) - 1),
      absl::StrFormat("--expect-id=0x%02X", last.id())};
  const auto initial = rom.vector();
  absl::Status status;
  const auto dry = RunJson(remove, args, &rom, &status);
  ASSERT_TRUE(status.ok()) << status << dry.dump();
  EXPECT_EQ(dry["strategy"], "native-save");
  EXPECT_EQ(dry["write_status"], "dry-run");
  EXPECT_EQ(rom.vector(), initial);
  EXPECT_EQ(ReadBytes(path), initial);

  auto write_args = args;
  write_args.push_back("--write");
  const auto saved = RunJson(remove, write_args, &rom, &status);
  ASSERT_TRUE(status.ok()) << status << saved.dump();
  EXPECT_EQ(saved["verified_reload"], true);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(path.string()).ok());
  ASSERT_TRUE(
      rom::IsNativeSpecialOverworldLayout(reopened.InspectLyraLayout()));
  zelda3::Overworld after(&reopened);
  ASSERT_TRUE(after.Load(&reopened).ok());
  EXPECT_EQ(live_rows(after, 0x00).size(), old_rows.size() - 1);

  handlers::OverworldSpriteEditCommandHandler add(
      handlers::OverworldSpriteEditAction::kAdd);
  RunJson(
      add,
      {"--screen=0x00", "--phase=1", absl::StrFormat("--id=0x%02X", last.id()),
       absl::StrFormat("--x=%d", last.x() / 16),
       absl::StrFormat("--y=%d", last.y() / 16), "--write"},
      &reopened, &status);
  ASSERT_TRUE(status.ok()) << status;
  Rom restored;
  ASSERT_TRUE(restored.LoadFromFile(path.string()).ok());
  zelda3::Overworld final_world(&restored);
  ASSERT_TRUE(final_world.Load(&restored).ok());
  const auto final_rows = live_rows(final_world, 0x00);
  ASSERT_EQ(final_rows.size(), old_rows.size());
  for (size_t i = 0; i < old_rows.size(); ++i) {
    EXPECT_EQ(final_rows[i].id(), old_rows[i].id());
    EXPECT_EQ(final_rows[i].x(), old_rows[i].x());
    EXPECT_EQ(final_rows[i].y(), old_rows[i].y());
  }
}

// Revision-5 page-tile16 ROMs admit only with an explicit flag/project opt-in.
// Dry-run stages a private LoadFromData copy; that copy must keep the same
// admission or native-save refuses before mutation (queue111).
TEST(OverworldSpriteAdmissionTest,
     NativeSpriteDryRunPropagatesRevision5PageTile16Admission) {
  test::ScopedEnvVar clear_rev5_env(rom::kExperimentalPageTile16EnvVar,
                                    std::nullopt);
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.SeedNativeSpritePrefix();
  // One phase-1 sprite on map $00 so remove/add have a real list to stage.
  fixture.bytes[0x4C881 + 0] = 0x14;  // y tile 20
  fixture.bytes[0x4C881 + 1] = 0x10;  // x tile 16
  fixture.bytes[0x4C881 + 2] = 0xEB;  // Heart Piece
  fixture.bytes[0x4C881 + 3] = 0xFF;
  // Empty item streams: bank $1B + every map pointer at $8000 → terminator.
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map)
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  fixture.UpgradeToRevision4();
  fixture.AddPageTile16();
  const auto dir = test::UniqueTempPath("ow_native_sprite_rev5_admit");
  std::filesystem::create_directories(dir);
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  });
  const auto path = dir / "edit.sfc";
  {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(fixture.bytes.data()),
               fixture.bytes.size());
  }

  auto run_json = [](resources::CommandHandler& handler,
                     const std::vector<std::string>& args, Rom* rom,
                     absl::Status* status_out) {
    std::string output;
    auto all_args = args;
    all_args.push_back("--format=json");
    const auto status = handler.Run(all_args, rom, &output);
    *status_out = status;
    return nlohmann::json::parse(output, nullptr, /*allow_exceptions=*/false);
  };

  handlers::OverworldSpriteEditCommandHandler remove(
      handlers::OverworldSpriteEditAction::kRemove);
  handlers::OverworldSpriteEditCommandHandler add(
      handlers::OverworldSpriteEditAction::kAdd);
  absl::Status status;

  // No flag and no prior admission: revision-5 stays refused.
  Rom bare;
  ASSERT_TRUE(bare.LoadFromFile(path.string()).ok());
  EXPECT_FALSE(bare.experimental_page_tile16());
  ASSERT_EQ(bare.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kInvalid);
  const auto refused = run_json(
      remove, {"--screen=0x00", "--phase=1", "--index=0"}, &bare, &status);
  EXPECT_FALSE(status.ok()) << refused.dump();
  EXPECT_THAT(std::string(status.message()), HasSubstr("Invalid Lyra"));
  EXPECT_EQ(bare.vector(), fixture.bytes);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
  const auto initial = rom.vector();
  const auto dry = run_json(remove,
                            {"--experimental-page-tile16", "--screen=0x00",
                             "--phase=1", "--index=0", "--expect-id=0xEB"},
                            &rom, &status);
  ASSERT_TRUE(status.ok()) << status << dry.dump();
  EXPECT_EQ(dry["strategy"], "native-save");
  EXPECT_EQ(dry["write_status"], "dry-run");
  EXPECT_EQ(rom.vector(), initial);
  EXPECT_TRUE(rom.experimental_page_tile16());

  const auto saved =
      run_json(remove,
               {"--experimental-page-tile16", "--screen=0x00", "--phase=1",
                "--index=0", "--expect-id=0xEB", "--write"},
               &rom, &status);
  ASSERT_TRUE(status.ok()) << status << saved.dump();
  EXPECT_EQ(saved["verified_reload"], true);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(path.string()).ok());
  ASSERT_EQ(reopened.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kInvalid);
  const auto add_dry = run_json(add,
                                {"--experimental-page-tile16", "--screen=0x00",
                                 "--phase=1", "--id=0xEB", "--x=16", "--y=20"},
                                &reopened, &status);
  ASSERT_TRUE(status.ok()) << status << add_dry.dump();
  EXPECT_EQ(add_dry["strategy"], "native-save");
  EXPECT_EQ(add_dry["write_status"], "dry-run");
  EXPECT_EQ(add_dry["list_after"][0]["bytes"], "14 10 EB");
}

// overworld-move-sprite --id rewrites the sprite code in place: the row keeps
// its list position (no remove + append) and an out-of-range id is refused.
TEST(OverworldSpriteAdmissionTest, MoveSpriteIdChangesCodeInPlace) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.SeedNativeSpritePrefix();
  // Two phase-1 sprites on map $00 so an append would visibly reorder them.
  const uint8_t rows[] = {0x14, 0x10, 0xEB, 0x08, 0x06, 0xE3, 0xFF};
  std::copy(std::begin(rows), std::end(rows), fixture.bytes.begin() + 0x4C881);
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map)
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  fixture.UpgradeToRevision4();
  const auto dir = test::UniqueTempPath("ow_native_sprite_move_id");
  std::filesystem::create_directories(dir);
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  });
  const auto path = dir / "edit.sfc";
  {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(fixture.bytes.data()),
               fixture.bytes.size());
  }
  auto run_json = [](resources::CommandHandler& handler,
                     const std::vector<std::string>& args, Rom* rom,
                     absl::Status* status_out) {
    std::string output;
    auto all_args = args;
    all_args.push_back("--format=json");
    *status_out = handler.Run(all_args, rom, &output);
    return nlohmann::json::parse(output, nullptr, /*allow_exceptions=*/false);
  };
  handlers::OverworldSpriteEditCommandHandler move(
      handlers::OverworldSpriteEditAction::kMove);
  absl::Status status;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
  const auto initial = rom.vector();
  const auto bad = run_json(move,
                            {"--screen=0x00", "--phase=1", "--index=0",
                             "--x=16", "--y=20", "--id=0x100"},
                            &rom, &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status << bad.dump();
  EXPECT_EQ(rom.vector(), initial);

  const std::vector<std::string> args = {
      "--screen=0x00", "--phase=1", "--index=0",       "--x=16",
      "--y=20",        "--id=0x0F", "--expect-id=0xEB"};
  const auto dry = run_json(move, args, &rom, &status);
  ASSERT_TRUE(status.ok()) << status << dry.dump();
  EXPECT_EQ(dry["write_status"], "dry-run");
  EXPECT_EQ(dry["sprite_id"], "0x0F");
  EXPECT_EQ(dry["list_after"][0]["bytes"], "14 10 0F");
  EXPECT_EQ(dry["list_after"][1]["bytes"], "08 06 E3");
  EXPECT_EQ(rom.vector(), initial);

  auto write_args = args;
  write_args.push_back("--write");
  const auto saved = run_json(move, write_args, &rom, &status);
  ASSERT_TRUE(status.ok()) << status << saved.dump();
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(path.string()).ok());
  zelda3::Overworld world(&reopened);
  ASSERT_TRUE(world.Load(&reopened).ok());
  std::vector<zelda3::Sprite> live;
  for (const auto& sprite : *world.mutable_sprites(1))
    if (!sprite.deleted() && sprite.map_id() == 0x00)
      live.push_back(sprite);
  ASSERT_EQ(live.size(), 2u);
  EXPECT_EQ(live[0].id(), 0x0F);
  EXPECT_EQ(live[0].x() / 16, 16);
  EXPECT_EQ(live[0].y() / 16, 20);
  EXPECT_EQ(live[1].id(), 0xE3);
}

TEST(OverworldItemEditTest, ListUsesNativeDirectoryAndSecretNames) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.Word(fixture.Entry(23).pc_address + 2 * 0xAB, 0x8010);
  fixture.Word(0xD8010, 2 * (7 * 64 + 5));
  fixture.bytes[0xD8012] = 0x0C;
  fixture.Word(0xD8013, 2 * (7 * 64 + 6));
  fixture.bytes[0xD8015] = 0x86;
  fixture.Word(0xD8016, 2 * (7 * 64 + 7));
  fixture.bytes[0xD8018] = 0x04;
  fixture.Word(0xD8019, 0xFFFF);
  fixture.UpgradeToRevision4();

  // Compiled games replace the old table read with a call. The operand
  // is code, not an item directory. Leave a harmless empty decoy there.
  const size_t operand = zelda3::overworldItemsAddress;
  fixture.bytes[operand - 1] = 0x22;
  fixture.Word(operand, 0xC4DD);
  fixture.bytes[operand + 2] = 0x46;
  for (int map = 0; map < 192; ++map) {
    fixture.Word(0x2344DD + 2 * map, 0x8000);
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  handlers::OverworldListItemsCommandHandler list;
  std::string output;
  const auto status =
      list.Run({"--screen=0xAB", "--format=json"}, &rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output).at("Overworld Items");
  ASSERT_EQ(report.at("total_items"), 3);
  EXPECT_EQ(report.at("items").at(1).at("item_name"), "Bombable");
  EXPECT_EQ(report.at("items").at(2).at("item_id"), "0x04");
  EXPECT_EQ(report.at("items").at(2).at("item_name"), "Random drop");
  EXPECT_EQ(report.at("items").at(2).at("tile_pos"), "(7,7)");
  const auto& item = report.at("items").at(0);
  EXPECT_EQ(item.at("item_id"), "0x0C");
  EXPECT_EQ(item.at("item_name"), "Magic");
  EXPECT_EQ(item.at("tile_pos"), "(5,7)");
  EXPECT_EQ(rom.vector(), fixture.bytes);
}

TEST(OverworldItemEditTest, AddItemDryRunWriteAndReadback) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.UpgradeToRevision4();

  const auto dir = test::UniqueTempPath("ow_native_item_add");
  std::filesystem::create_directories(dir);
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  });
  const auto path = dir / "edit.sfc";
  {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(fixture.bytes.data()),
               fixture.bytes.size());
  }

  auto run_json = [](resources::CommandHandler& handler,
                     const std::vector<std::string>& args, Rom* rom,
                     absl::Status* status_out) {
    std::string output;
    auto all_args = args;
    all_args.push_back("--format=json");
    *status_out = handler.Run(all_args, rom, &output);
    return nlohmann::json::parse(output, nullptr, /*allow_exceptions=*/false);
  };

  handlers::OverworldAddItemCommandHandler add_item;
  absl::Status status;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path.string()).ok());
  const auto initial = rom.vector();

  // Dry-run leaves the session ROM untouched and reports the planned list.
  const std::vector<std::string> base_args = {"--screen=0x00", "--id=0x01",
                                              "--x=16", "--y=20"};
  const auto dry = run_json(add_item, base_args, &rom, &status);
  ASSERT_TRUE(status.ok()) << status << dry.dump();
  EXPECT_EQ(dry["mode"], "dry-run");
  EXPECT_EQ(dry["strategy"], "native-save");
  EXPECT_EQ(dry["write_status"], "dry-run");
  EXPECT_EQ(dry["item_id"], "0x01");
  EXPECT_EQ(dry["item_name"], "Green Rupee");
  EXPECT_EQ(dry["list_before"].size(), 0u);
  ASSERT_EQ(dry["list_after"].size(), 1u);
  EXPECT_EQ(dry["list_after"][0]["item_id"], "0x01");
  EXPECT_EQ(dry["list_after"][0]["tile"], "(16,20)");
  EXPECT_EQ(rom.vector(), initial);

  // --write persists, creates backup, and passes cold reload verification.
  auto write_args = base_args;
  write_args.push_back("--write");
  const auto saved = run_json(add_item, write_args, &rom, &status);
  ASSERT_TRUE(status.ok()) << status << saved.dump();
  EXPECT_EQ(saved["mode"], "write");
  EXPECT_EQ(saved["save_status"], "saved");
  EXPECT_EQ(saved["verified_reload"], true);

  // Also add a bombable secret item on a tail map ($AB).
  const auto tail_saved = run_json(
      add_item, {"--screen=0xAB", "--id=0x86", "--x=5", "--y=7", "--write"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << tail_saved.dump();
  EXPECT_EQ(tail_saved["item_name"], "Bombable");
  EXPECT_EQ(tail_saved["save_status"], "saved");
  EXPECT_EQ(tail_saved["verified_reload"], true);

  // Cold reopen from disk verifies both items read back identically.
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(path.string()).ok());
  zelda3::Overworld world(&reopened);
  ASSERT_TRUE(world.Load(&reopened).ok());
  std::vector<zelda3::OverworldItem> live;
  for (const auto& item : world.all_items()) {
    if (!item.deleted)
      live.push_back(item);
  }
  ASSERT_EQ(live.size(), 2u);
  EXPECT_EQ(live[0].room_map_id_, 0x00);
  EXPECT_EQ(live[0].id_, 0x01);
  EXPECT_EQ(live[0].game_x_, 16);
  EXPECT_EQ(live[0].game_y_, 20);
  EXPECT_EQ(live[1].room_map_id_, 0xAB);
  EXPECT_EQ(live[1].id_, 0x86);
  EXPECT_EQ(live[1].game_x_, 5);
  EXPECT_EQ(live[1].game_y_, 7);
}

TEST(OverworldItemEditTest, AddItemOutOfRangeGuards) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.UpgradeToRevision4();

  const auto dir = test::UniqueTempPath("ow_native_item_guards");
  std::filesystem::create_directories(dir / "Roms");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  });
  {
    std::ofstream marker(dir / "Oracle_main.asm");
    marker << "; marker\n";
  }
  const auto project_rom_path = dir / "Roms" / "edit.sfc";
  {
    std::ofstream file(project_rom_path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(fixture.bytes.data()),
               fixture.bytes.size());
  }

  auto run_status = [](resources::CommandHandler& handler,
                       const std::vector<std::string>& args, Rom* rom) {
    std::string output;
    auto all_args = args;
    all_args.push_back("--format=json");
    return handler.Run(all_args, rom, &output);
  };

  handlers::OverworldAddItemCommandHandler add_item;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(project_rom_path.string()).ok());
  const auto initial = rom.vector();

  // Out-of-range screen
  EXPECT_TRUE(absl::IsInvalidArgument(run_status(
      add_item, {"--screen=0xFF", "--id=0x01", "--x=4", "--y=4"}, &rom)));
  // Out-of-range item ID
  EXPECT_TRUE(absl::IsInvalidArgument(run_status(
      add_item, {"--screen=0x00", "--id=0x100", "--x=4", "--y=4"}, &rom)));
  // Negative coordinate
  EXPECT_TRUE(absl::IsOutOfRange(run_status(
      add_item, {"--screen=0x00", "--id=0x01", "--x=-1", "--y=4"}, &rom)));
  // Out-of-bounds X for 32x32 SmallArea
  EXPECT_TRUE(absl::IsOutOfRange(run_status(
      add_item, {"--screen=0x00", "--id=0x01", "--x=32", "--y=4"}, &rom)));
  // Out-of-bounds Y for 32x32 SmallArea
  EXPECT_TRUE(absl::IsOutOfRange(run_status(
      add_item, {"--screen=0x00", "--id=0x01", "--x=4", "--y=32"}, &rom)));
  // Refuses --write to project ROM without --allow-project-rom
  EXPECT_TRUE(absl::IsPermissionDenied(run_status(
      add_item, {"--screen=0x00", "--id=0x01", "--x=4", "--y=4", "--write"},
      &rom)));
  EXPECT_EQ(rom.vector(), initial);
}

TEST_F(OverworldTileRomTest,
       SelectedImportStagesNative192AndPublishesOnlyNewVerifiedOutput) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.SeedLoadedLegacyForModelTest(rom_, *overworld_);
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  const auto dir = test::UniqueTempPath("ow_selected_import");
  std::filesystem::create_directories(dir);
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  });
  const auto donor_path = dir / "donor.sfc";
  const auto target_path = dir / "native.sfc";
  const auto output_path = dir / "imported.sfc";
  auto write_bytes = [](const auto& path, const std::vector<uint8_t>& bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  };
  Rom native;
  ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld target(&native);
  ASSERT_TRUE(target.Load(&native).ok());
  // Choose an ordinary complete area with explicit palette selectors. The
  // fixture contributes actual legacy resources; tail pages and authoring
  // metadata come from the maintained native model fixture.
  int parent = -1;
  for (int map = 0; map < 128; ++map) {
    const auto* page = overworld_->overworld_map(map);
    const int pc = overworld_->version_constants().kOverworldMapPaletteGroup +
                   page->area_palette() * 4;
    if (page->parent() == map && page->main_palette() != 0xFF &&
        page->roomset_source() ==
            zelda3::OverworldRoomsetSource::kCustomTileGroups &&
        rom_.data()[pc] != 0xFF && rom_.data()[pc + 1] != 0xFF &&
        rom_.data()[pc + 2] != 0xFF) {
      parent = map;
      break;
    }
  }
  ASSERT_GE(parent, 0) << "Fixture must contain an explicit ordinary area";
  std::string maps;
  std::set<int> selected;
  for (int map = 0; map < 160; ++map) {
    if (overworld_->overworld_map(map)->parent() != parent)
      continue;
    selected.insert(map);
    if (!maps.empty())
      maps += ',';
    maps += absl::StrFormat("%02X", map);
  }
  const int physical = *selected.rbegin();  // exercise a child when available
  const auto location = overworld::LocateScreenTile(target, physical, 5, 6);
  ASSERT_TRUE(location.ok()) << location.status();
  const auto old_tile = overworld::ReadAreaTile(target, *location);
  ASSERT_TRUE(old_tile.ok());
  ASSERT_TRUE(
      overworld::WriteAreaTile(target, *location, *old_tile == 1 ? 2 : 1).ok());
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kSaveOverworldMaps = true;
  core::FeatureFlags::get().kSaveAllPalettes = true;
  Rom donor;
  ASSERT_TRUE(donor.LoadFromData(rom_.vector()).ok());
  auto donor_data_owner = std::make_unique<zelda3::GameData>(&donor);
  auto& donor_data = *donor_data_owner;
  zelda3::LoadOptions data_options;
  data_options.load_graphics = false;
  data_options.expand_rom = false;
  ASSERT_TRUE(zelda3::LoadGameData(donor, donor_data, data_options).ok());
  zelda3::Overworld donor_world(&donor, &donor_data);
  ASSERT_TRUE(donor_world.Load(&donor).ok());
  std::set<int> used_tiles, used_groups, used_aux, room_palette_sets;
  for (int map = 0; map < 192; ++map) {
    const auto* page = target.overworld_map(map);
    used_groups.insert(page->area_palette());
    const int pc = target.version_constants().kOverworldMapPaletteGroup +
                   page->area_palette() * 4;
    used_aux.insert(native.data()[pc]);
    used_aux.insert(native.data()[pc + 1]);
    for (int y = 0; y < 32; ++y)
      for (int x = 0; x < 32; ++x) {
        const auto cell = overworld::LocateScreenTile(target, map, x, y);
        ASSERT_TRUE(cell.ok());
        used_tiles.insert(*overworld::ReadAreaTile(target, *cell));
      }
  }
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room)
    room_palette_sets.insert(
        zelda3::LoadRoomHeaderFromRom(&donor, room).palette());
  int private_tile = 4095;
  while (private_tile >= 0 && used_tiles.count(private_tile))
    --private_tile;
  ASSERT_GE(private_tile, 0);
  int private_group = -1, private_aux = -1;
  const int palette_base =
      (target.version_constants().kOverworldMapPaletteGroup -
       target.version_constants().kDungeonPalettesGroups) /
      4;
  for (int group = 0; group < 31; ++group)
    if (!used_groups.count(group) &&
        !room_palette_sets.count(palette_base + group)) {
      private_group = group;
      break;
    }
  for (int aux = 0; aux < donor_data.palette_groups.overworld_aux.size(); ++aux)
    if (!used_aux.count(aux)) {
      private_aux = aux;
      break;
    }
  ASSERT_GE(private_group, 0) << "Fixture needs an unowned OW palette group";
  ASSERT_GE(private_aux, 0) << "Fixture needs an unowned auxiliary palette";
  auto definition = donor_world.tiles16()[*old_tile];
  definition.tile0_.horizontal_mirror_ = !definition.tile0_.horizontal_mirror_;
  if (definition == target.tiles16()[private_tile])
    definition.tile1_.vertical_mirror_ = !definition.tile1_.vertical_mirror_;
  (*donor_world.mutable_tiles16())[private_tile] = definition;
  ASSERT_TRUE(
      overworld::WriteAreaTile(donor_world, *location, private_tile).ok());
  const auto old_group =
      donor_data
          .paletteset_ids[palette_base +
                          donor_world.overworld_map(parent)->area_palette()];
  donor_data.paletteset_ids[palette_base + private_group] = old_group;
  donor_data.paletteset_ids[palette_base + private_group][0] = private_aux;
  auto* aux =
      donor_data.palette_groups.overworld_aux.mutable_palette(private_aux);
  *aux = donor_data.palette_groups.overworld_aux.palette_ref(old_group[0]);
  (*aux)[0].set_snes((*aux)[0].snes() ^ 1);
  for (int color = 0; color < aux->size(); ++color)
    (*aux)[color].set_modified(true);
  const uint8_t sheet =
      target.overworld_map(parent)->custom_tileset(0) == 0x3A ? 0x3B : 0x3A;
  for (int map : selected) {
    donor_world.mutable_overworld_map(map)->set_area_palette(private_group);
    donor_world.mutable_overworld_map(map)->set_custom_tileset(0, sheet);
  }
  ASSERT_TRUE(donor_world.SaveMapProperties().ok());
  ASSERT_TRUE(donor_world.SaveCustomOverworldData().ok());
  ASSERT_TRUE(donor_world.SaveMap16Expanded().ok());
  ASSERT_TRUE(donor_world.CreateTile32Tilemap().ok());
  ASSERT_TRUE(donor_world.SaveMap32Expanded().ok());
  ASSERT_TRUE(donor_world.SaveOverworldMaps().ok());
  ASSERT_TRUE(zelda3::SaveGfxGroups(donor, donor_data).ok());
  ASSERT_TRUE(zelda3::SaveGameData(donor, donor_data).ok());
  write_bytes(donor_path, donor.vector());
  const auto donor_before = donor.vector();
  ASSERT_TRUE(target.SaveNativeTerrain().ok());
  write_bytes(target_path, native.vector());
  ASSERT_TRUE(native.LoadFromFile(target_path.string()).ok());
  const auto original = native.vector();
  // This source contains unavailable dormant special-area sprite selectors
  // (map $90 is $C2). They are outside this BG import and remain byte-exact.
  const auto sprite_selector_pc = fixture.Entry(25).pc_address + 0x90;
  ASSERT_GE(original[sprite_selector_pc], 24);
  handlers::OverworldImportMapsCommandHandler handler;
  const std::vector<std::string> args = {"--donor=" + donor_path.string(),
                                         "--maps=" + maps,
                                         "--output=" + output_path.string()};
  absl::Status status;
  const auto dry = RunJson(handler, args, &native, &status);
  ASSERT_TRUE(status.ok()) << status << dry.dump();
  EXPECT_EQ(dry["Overworld Map Import"]["write_status"], "dry-run");
  EXPECT_EQ(dry["Overworld Map Import"]["changed_definitions"], 1);
  EXPECT_GE(dry["Overworld Map Import"]["changed_palette_records"].get<int>(),
            1);
  EXPECT_FALSE(std::filesystem::exists(output_path));
  EXPECT_EQ(native.vector(), original);
  EXPECT_EQ(ReadBytes(target_path), original);
  EXPECT_EQ(ReadBytes(donor_path), donor_before);

  for (const auto& alias : {target_path, donor_path}) {
    auto alias_args = args;
    alias_args[2] = "--output=" + alias.string();
    alias_args.push_back("--write");
    RunJson(handler, alias_args, &native, &status);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(native.vector(), original);
    EXPECT_EQ(ReadBytes(target_path), original);
  }
  auto write_args = args;
  write_args.push_back("--write");
  const auto written = RunJson(handler, write_args, &native, &status);
  ASSERT_TRUE(status.ok()) << status << written.dump();
  EXPECT_EQ(native.vector(), original);
  EXPECT_EQ(ReadBytes(target_path), original);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(output_path.string()).ok());
  zelda3::Overworld actual(&reopened);
  ASSERT_TRUE(actual.Load(&reopened).ok());
  EXPECT_EQ(actual.materialized_map_count(), 192);
  EXPECT_EQ(*overworld::ReadAreaTile(actual, *location), private_tile);
  EXPECT_EQ(actual.tiles16()[private_tile], definition);
  EXPECT_EQ(actual.overworld_map(parent)->custom_tileset(0), sheet);
  EXPECT_EQ(actual.overworld_map(parent)->area_palette(), private_group);
  auto actual_data_owner = std::make_unique<zelda3::GameData>(&reopened);
  auto& actual_data = *actual_data_owner;
  ASSERT_TRUE(zelda3::LoadGameData(reopened, actual_data, data_options).ok());
  EXPECT_EQ(actual_data.paletteset_ids[palette_base + private_group],
            donor_data.paletteset_ids[palette_base + private_group]);
  EXPECT_EQ(actual_data.palette_groups.overworld_aux.palette_ref(private_aux),
            *aux);
  for (int table : {25, 37, 38}) {
    const auto& entry = fixture.Entry(table);
    EXPECT_TRUE(std::equal(
        original.begin() + entry.pc_address,
        original.begin() + entry.pc_address + entry.count * entry.stride,
        reopened.vector().begin() + entry.pc_address));
  }
  EXPECT_EQ(reopened.vector()[sprite_selector_pc],
            original[sprite_selector_pc]);
  zelda3::Overworld control(&native);
  ASSERT_TRUE(control.Load(&native).ok());
  for (int map = 0; map < 192; ++map) {
    if (selected.count(map))
      continue;
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 32; ++x) {
        const auto cell = overworld::LocateScreenTile(control, map, x, y);
        ASSERT_TRUE(cell.ok()) << cell.status();
        EXPECT_EQ(*overworld::ReadAreaTile(actual, *cell),
                  *overworld::ReadAreaTile(control, *cell));
      }
    }
  }
  const auto output_bytes = ReadBytes(output_path);
  RunJson(handler, write_args, &native, &status);
  EXPECT_TRUE(absl::IsAlreadyExists(status)) << status;
  EXPECT_EQ(ReadBytes(output_path), output_bytes);
  EXPECT_EQ(native.vector(), original);

  // Shared palette-owner lifecycle: native commits remain staged until the
  // outer file save succeeds. Invalid batches and later publication failure
  // leave bytes and palette dirty/original tracking intact.
  auto palette_data_owner = std::make_unique<zelda3::GameData>(&native);
  auto& palette_data = *palette_data_owner;
  ASSERT_TRUE(zelda3::LoadGameData(native, palette_data, data_options).ok());
  auto& manager = gfx::PaletteManager::Get();
  manager.Initialize(&palette_data);
  auto release_palettes =
      absl::MakeCleanup([&] { manager.ReleaseSession(&palette_data); });
  const auto old_color = manager.GetColor("ow_aux", private_aux, 0);
  auto new_color = old_color;
  new_color.set_snes(new_color.snes() ^ 1);
  ASSERT_TRUE(manager.SetColor("ow_aux", private_aux, 0, new_color).ok());
  const auto planned = zelda3::PrepareNativeOverworldPaletteSave(
      native, palette_data, false, true);
  ASSERT_TRUE(planned.ok()) << planned.status();
  ASSERT_EQ(planned->colors.size(), 1);
  auto reject_batch = [&](const rom::NativeOverworldPaletteEdits& plan) {
    EXPECT_FALSE(native
                     .CommitNativeTerrainImage(original, original, {}, {},
                                               nullptr, nullptr, &plan)
                     .ok());
    EXPECT_EQ(native.vector(), original);
    EXPECT_TRUE(manager.HasUnsavedChanges());
    EXPECT_EQ(manager.GetOriginalColor("ow_aux", private_aux, 0).snes(),
              old_color.snes());
  };
  auto invalid = *planned;
  invalid.colors[0].value = 0x8000;
  reject_batch(invalid);
  invalid = *planned;
  invalid.colors[0].expected ^= 1;
  reject_batch(invalid);
  invalid = *planned;
  invalid.colors.push_back(invalid.colors.front());
  reject_batch(invalid);
  invalid = *planned;
  invalid.colors[0].palette_index = 20;  // unbound in the legacy session layout
  reject_batch(invalid);
  invalid = *planned;
  invalid.colors[0].kind = static_cast<rom::NativeOverworldPaletteKind>(255);
  reject_batch(invalid);
  palette_data.main_blockset_ids[0][0] ^= 1;
  EXPECT_FALSE(zelda3::PrepareNativeOverworldPaletteSave(native, palette_data,
                                                         true, true)
                   .ok());
  EXPECT_EQ(native.vector(), original);
  palette_data.main_blockset_ids[0][0] ^= 1;
  auto& foreign_color =
      (*palette_data.palette_groups.hud.mutable_palette(0))[0];
  const auto old_foreign_color = foreign_color;
  foreign_color.set_snes(foreign_color.snes() ^ 1);
  foreign_color.set_modified(true);
  EXPECT_FALSE(zelda3::PrepareNativeOverworldPaletteSave(native, palette_data,
                                                         false, true)
                   .ok());
  EXPECT_EQ(native.vector(), original);
  foreign_color = old_foreign_color;
  invalid = *planned;
  const int row_pc = 0x75504 + private_group * 4;
  rom::NativeOverworldPaletteSelectorEdit row;
  row.group_index = private_group;
  std::copy_n(original.begin() + row_pc, 4, row.expected.begin());
  row.value = row.expected;
  row.value[3] ^= 1;
  invalid.selectors.push_back(row);
  reject_batch(invalid);
  core::RomAddressOverrides overlap;
  overlap.addresses[core::RomAddressKey::kOverworldAuxPaletteExtensionPc] =
      fixture.Entry(411).pc_address;
  overlap.addresses[core::RomAddressKey::kOverworldAuxPaletteExtensionCount] =
      32;
  overlap.addresses[core::RomAddressKey::kOverworldAuxPaletteExtensionAbi] = 1;
  const auto overlapping =
      gfx::palette_group_internal::OverworldPaletteLayout::FromOverrides(
          overlap, native.size());
  ASSERT_TRUE(overlapping.ok()) << overlapping.status();
  invalid = *planned;
  invalid.layout = *overlapping;
  invalid.colors[0].palette_index = 20;
  invalid.colors[0].expected = *native.ReadWord(fixture.Entry(411).pc_address);
  reject_batch(invalid);
  {
    ScopedRomReadOnly policy(native);
    reject_batch(*planned);
  }
  {
    rom::WriteFence deny;
    rom::ScopedWriteFence fence(&native, &deny);
    reject_batch(*planned);
  }
  EXPECT_FALSE(
      native.WriteWord(0xDE86C + private_aux * 42, new_color.snes()).ok());
  ASSERT_TRUE(manager.BeginSaveTransaction().ok());
  {
    ScopedRomTransaction transaction(native);
    ASSERT_TRUE(manager.SaveAllToRom().ok());
    EXPECT_TRUE(manager.HasUnsavedChanges());
    EXPECT_EQ(manager.GetOriginalColor("ow_aux", private_aux, 0).snes(),
              old_color.snes());
    test::ScopedRomStagingFailure failure;
    EXPECT_FALSE(
        native
            .SaveToFile({.save_new = false,
                         .filename = (dir / "failed-palette.sfc").string()})
            .ok());
    manager.RollbackSaveTransaction();
  }
  EXPECT_EQ(native.vector(), original);
  EXPECT_TRUE(manager.HasUnsavedChanges());
  ASSERT_TRUE(manager.BeginSaveTransaction().ok());
  {
    ScopedRomTransaction transaction(native);
    ASSERT_TRUE(manager.SaveAllToRom().ok());
    ASSERT_TRUE(
        native
            .SaveToFile({.save_new = false,
                         .filename = (dir / "palette-reopen.sfc").string()})
            .ok());
    transaction.Commit();
    manager.CommitSaveTransaction();
  }
  EXPECT_FALSE(manager.HasUnsavedChanges());
  EXPECT_EQ(manager.GetOriginalColor("ow_aux", private_aux, 0).snes(),
            new_color.snes());
  Rom palette_reopened;
  ASSERT_TRUE(
      palette_reopened.LoadFromFile((dir / "palette-reopen.sfc").string())
          .ok());
  EXPECT_EQ(*palette_reopened.ReadWord(0xDE86C + private_aux * 42),
            new_color.snes());
  auto staged_color = new_color;
  staged_color.set_snes(staged_color.snes() ^ 2);
  auto later_color = staged_color;
  later_color.set_snes(later_color.snes() ^ 4);
  ASSERT_TRUE(manager.SetColor("ow_aux", private_aux, 0, staged_color).ok());
  ASSERT_TRUE(manager.BeginSaveTransaction().ok());
  {
    ScopedRomTransaction transaction(native);
    ASSERT_TRUE(manager.SaveAllToRom().ok());
    ASSERT_TRUE(manager.SetColor("ow_aux", private_aux, 0, later_color).ok());
    ASSERT_TRUE(
        native
            .SaveToFile({.save_new = false,
                         .filename = (dir / "palette-post-stage.sfc").string()})
            .ok());
    transaction.Commit();
    manager.CommitSaveTransaction();
  }
  EXPECT_TRUE(manager.HasUnsavedChanges());
  EXPECT_EQ(manager.GetOriginalColor("ow_aux", private_aux, 0).snes(),
            staged_color.snes());
  EXPECT_EQ(manager.GetColor("ow_aux", private_aux, 0).snes(),
            later_color.snes());
  EXPECT_EQ(*native.ReadWord(0xDE86C + private_aux * 42), staged_color.snes());
  manager.ReleaseSession(&palette_data);

  fixture.bytes = original;
  fixture.bytes[fixture.Entry(31).pc_address + 0xBF] = private_group;
  fixture.Seal();
  write_bytes(target_path, fixture.bytes);
  ASSERT_TRUE(native.LoadFromFile(target_path.string()).ok());
  auto palette_foreign_args = write_args;
  const auto palette_foreign_output = dir / "foreign-palette.sfc";
  palette_foreign_args[2] = "--output=" + palette_foreign_output.string();
  RunJson(handler, palette_foreign_args, &native, &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(status.message(), HasSubstr("unselected owner"));
  EXPECT_FALSE(std::filesystem::exists(palette_foreign_output));
  EXPECT_EQ(native.vector(), fixture.bytes);
  // Restore the original model before the independent shared-definition case.
  ASSERT_TRUE(native.LoadFromData(original).ok());

  // A changed definition used by both an imported and a preserved page must
  // reject the entire transaction before publishing even one selected cell.
  std::set<uint16_t> imported_tiles, foreign_tiles;
  for (int map = 0; map < 192; ++map) {
    auto& ids = selected.count(map) ? imported_tiles : foreign_tiles;
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 32; ++x) {
        const auto cell = overworld::LocateScreenTile(control, map, x, y);
        ASSERT_TRUE(cell.ok());
        ids.insert(*overworld::ReadAreaTile(
            selected.count(map) ? donor_world : control, *cell));
      }
    }
  }
  std::vector<uint16_t> shared;
  std::set_intersection(imported_tiles.begin(), imported_tiles.end(),
                        foreign_tiles.begin(), foreign_tiles.end(),
                        std::back_inserter(shared));
  ASSERT_FALSE(shared.empty());
  fixture.bytes = original;
  fixture.bytes[fixture.Entry(400).pc_address + shared.front() * 8 + 1] ^= 0x40;
  fixture.Seal();
  write_bytes(target_path, fixture.bytes);
  ASSERT_TRUE(native.LoadFromFile(target_path.string()).ok());
  const auto conflict_input = native.vector();
  auto conflict_args = write_args;
  const auto conflict_output = dir / "foreign-owner.sfc";
  conflict_args[2] = "--output=" + conflict_output.string();
  RunJson(handler, conflict_args, &native, &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(status.message(), HasSubstr("unselected owner"));
  EXPECT_FALSE(std::filesystem::exists(conflict_output));
  EXPECT_EQ(native.vector(), conflict_input);
  EXPECT_EQ(ReadBytes(target_path), conflict_input);
  EXPECT_EQ(ReadBytes(donor_path), donor_before);
}

TEST_F(OverworldTileRomTest, AllocationTakesNativeTailOccupancyFromTheModel) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
  fixture.UpgradeToRevision4();
  rom::NativeOverworldAuthoringMetadata metadata;
  metadata.next_placement_id = 2;
  metadata.placements = {
      {1, rom::NativePlacementState::kPending,
       rom::NativeAuthoringDoorPlacement{0xA5, 9, 9, 0x0B, std::nullopt}}};
  fixture.AddAuthoringMetadata(metadata);
  Rom native;
  ASSERT_TRUE(native.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld world(&native);
  ASSERT_TRUE(world.Load(&native).ok());
  ASSERT_TRUE(world.native_authoring_metadata().has_value());
  // Stage entities on blank tail pages the way the editor holds them.
  world.mutable_all_items()->emplace_back(0x01, 0xAC, 16, 16, false);
  world.mutable_sprites(1)->emplace_back(std::vector<uint8_t>{}, 0xB2, 0x08, 4,
                                         4, 64, 64);
  world.mutable_overworld_map(0xA3)->set_subscreen_overlay(0xB5);

  zelda3::OverworldAllocationOptions options;
  options.overworld = &world;
  const auto with_model =
      zelda3::BuildOverworldAllocationReport(&native, options);
  ASSERT_TRUE(with_model.ok()) << with_model.status();
  const auto without_model = zelda3::BuildOverworldAllocationReport(&native);
  ASSERT_TRUE(without_model.ok()) << without_model.status();
  const auto& areas = with_model->areas;
  EXPECT_EQ(areas[0xA5].authoring_placements, 1);
  EXPECT_EQ(areas[0xAC].items, 1);
  EXPECT_EQ(areas[0xB2].sprites, 1);
  EXPECT_THAT(areas[0xB5].overlay_users, ::testing::Contains(0xA3));
  for (int id : {0xA5, 0xAC, 0xB2, 0xB5}) {
    EXPECT_TRUE(areas[id].used) << id;
    EXPECT_FALSE(without_model->areas[id].used) << id;
    EXPECT_TRUE(without_model->areas[id].unverified) << id;
  }
  // No evidence, yet inbound transitions and code references are unscanned.
  EXPECT_FALSE(areas[0xB6].used);
  EXPECT_TRUE(areas[0xB6].unverified);
  EXPECT_EQ(
      areas[0xB6].unscanned,
      (std::vector<std::string>{"inbound_transitions", "code_references"}));
  for (const auto* report : {&*with_model, &*without_model}) {
    for (const auto& summary : report->summary) {
      if (summary.key == "special_tail") {
        EXPECT_EQ(summary.free, 0);
        EXPECT_EQ(summary.used + summary.unverified, 32);
      }
    }
  }
  // $00-$9F keep the legacy readers; the model adds nothing there.
  for (int id = 0; id <= 0x9F; ++id) {
    const auto& legacy = without_model->areas[id];
    EXPECT_EQ(areas[id].entrances, legacy.entrances) << id;
    EXPECT_EQ(areas[id].sprites, legacy.sprites) << id;
    EXPECT_EQ(areas[id].items, 0) << id;
    EXPECT_TRUE(areas[id].unscanned.empty()) << id;
  }
}

class OverworldNativeSourceImportTest : public ::testing::Test {
 protected:
  static constexpr int kSelectedMap = 0x8D;
  static constexpr int kKeptMap = 0x90;

  void SetUp() override {
    fixture_.SeedNativeSpritePrefix();
    fixture_.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
    fixture_.Word(0xD8000, 0xFFFF);
    for (int map = 0; map < 192; ++map) {
      fixture_.Word(fixture_.Entry(23).pc_address + map * 2, 0x8000);
      fixture_.bytes[fixture_.Entry(7).pc_address + map] = map;
    }
    for (int map : {kSelectedMap, kSelectedMap + 1}) {
      fixture_.bytes[fixture_.Entry(7).pc_address + map] = kSelectedMap;
      fixture_.bytes[fixture_.Entry(30).pc_address + map] =
          static_cast<uint8_t>(zelda3::AreaSizeEnum::WideArea);
    }
    fixture_.UpgradeToRevision4();
    fixture_.AddAuthoringMetadata();
    fixture_.AddPageTile16();
    const std::vector<rom::NativePageTile16Definition> kept = {
        {kKeptMap, 0x10, {9, 9, 9, 9}}};
    const auto encoded = rom::EncodeNativePageTile16(kept, 192, 16);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    std::copy(encoded->begin(), encoded->end(),
              fixture_.bytes.begin() + fixture_.Entry(413).pc_address);
    fixture_.Seal();

    dir_ = test::UniqueTempPath("ow_native_source_import");
    std::filesystem::create_directories(dir_);
    target_path_ = dir_ / "native.sfc";
    source_path_ = dir_ / "source.json";
    output_path_ = dir_ / "imported.sfc";
    WriteBytes(target_path_, fixture_.bytes);
    ASSERT_TRUE(target_.LoadFromFile(target_path_.string()).ok());
    original_ = target_.vector();

    model_rom_.LoadFromData(fixture_.bytes);
    model_rom_.EnableExperimentalPageTile16();
    model_ = std::make_unique<zelda3::Overworld>(&model_rom_);
    ASSERT_TRUE(model_->Load(&model_rom_).ok());
    grid_ = model_->map_tiles().special_world;
    const int parent = model_->overworld_map(kSelectedMap)->parent();
    for (int map = 0; map < 192; ++map) {
      if (model_->overworld_map(map)->parent() == parent) {
        area_.push_back(map);
      }
    }
    ASSERT_EQ(std::count(area_.begin(), area_.end(), kKeptMap), 0);
    source_ = BuildSource();
  }

  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(dir_, ignored);
  }

  static void WriteBytes(const std::filesystem::path& path,
                         const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }

  uint16_t Cell(const zelda3::OverworldBlockset& grid, int map, int x,
                int y) const {
    return grid[(map % 8) * 32 + x][((map % 64) / 8) * 32 + y];
  }

  std::string DictionarySha() const {
    std::string words;
    for (const auto& tile : model_->tiles16()) {
      for (const auto& quadrant : tile.tiles_info) {
        const uint16_t word = gfx::TileInfoToWord(quadrant);
        words.push_back(static_cast<char>(word & 0xFF));
        words.push_back(static_cast<char>(word >> 8));
      }
    }
    return core::ComputeSourceArtifactSha256(words);
  }

  nlohmann::json BuildSource() {
    const auto snapshot = model_->CaptureNativeAreaSnapshot();
    EXPECT_TRUE(snapshot.ok()) << snapshot.status();
    rows_ = {{kSelectedMap, 0x10, {1, 2, 3, 4}},
             {kSelectedMap, 0x11, {5, 6, 7, 8}},
             {kKeptMap, 0x10, {7, 7, 7, 7}}};
    const auto table = rom::EncodeNativePageTile16(rows_, 192, 16);
    EXPECT_TRUE(table.ok()) << table.status();
    auto rows = nlohmann::json::array();
    for (const auto& row : rows_) {
      rows.push_back({{"map_id", row.map_id},
                      {"tile_id", row.tile_id},
                      {"words", row.words}});
    }
    std::vector<int> maps = area_;
    maps.push_back(kKeptMap);
    auto pages = nlohmann::json::array();
    for (const int map : maps) {
      std::vector<uint16_t> tiles(1024);
      for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
          tiles[y * 32 + x] = Cell(grid_, map, x, y);
        }
      }
      tiles[4 * 32 + 3] = tiles[4 * 32 + 3] == 1 ? 2 : 1;
      pages.push_back({{"map_id", map},
                       {"parent_map_id", model_->overworld_map(map)->parent()},
                       {"tiles", tiles},
                       {"source_profile",
                        zelda3::NativeSourcePageProfile(*snapshot, 5, map)}});
    }
    return {{"schema", "yaze.special-overworld-native-source.experimental-v2"},
            {"directory_revision", 5},
            {"materialized_map_count", 192},
            {"runtime_supported", false},
            {"tile16_dictionary", {{"sha256", DictionarySha()}}},
            {"page_tile16_definitions",
             {{"table_id", rom::kNativePageTile16TableId},
              {"stride", 12},
              {"count", 16},
              {"sha256", core::ComputeSourceArtifactSha256(
                             std::string(table->begin(), table->end()))},
              {"rows", rows}}},
            {"pages", pages}};
  }

  // The six applied fields changed on every selected page; preimages equal the
  // target.
  nlohmann::json ProfileSource() const {
    auto source = source_;
    std::vector<int> words(128);
    for (int i = 0; i < 128; ++i)
      words[i] = (i * 0x0123) & 0x7FFF;
    for (auto& page : source["pages"]) {
      page["expected_source_profile"] = page["source_profile"];
      if (page["map_id"] == kKeptMap)
        continue;
      auto& profile = page["source_profile"];
      profile["background_color"] = 0x1234;
      profile["subscreen_overlay"] = 0x9C;
      profile["graphics_sheets"] = {0x10, 0x11, 0x12, 0x13,
                                    0x14, 0x15, 0x16, 0x17};
      profile["palette_set"] = 5;
      profile["appearance_flags"] = 3;
      profile["background_palette_words"] = words;
    }
    return source;
  }

  zelda3::OverworldAreaSnapshot ProfileSnapshot() const {
    auto snapshot = *model_->CaptureNativeAreaSnapshot();
    for (const int map : area_) {
      auto& page = snapshot.pages[map];
      page.background = 0x1234;
      page.overlay = 0x9C;
      page.graphics = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17};
      page.appearance_flags = 3;
      for (int i = 0; i < 128; ++i)
        page.appearance_bg_palette[i] = (i * 0x0123) & 0x7FFF;
      snapshot.profiles[map].palette = 5;
    }
    return snapshot;
  }

  std::string MapsArg(const std::vector<int>& maps) const {
    std::vector<std::string> parts;
    for (const int map : maps) {
      parts.push_back(absl::StrFormat("%02X", map));
    }
    return absl::StrJoin(parts, ",");
  }

  std::vector<std::string> Args(const std::string& text) const {
    return {"--native-source=" + source_path_.string(),
            "--native-source-sha256=" + core::ComputeSourceArtifactSha256(text),
            "--experimental-page-tile16",
            "--maps=" + MapsArg(area_),
            "--output=" + output_path_.string(),
            "--format=json"};
  }

  absl::Status Run(const nlohmann::json& source,
                   std::vector<std::string> args = {},
                   nlohmann::json* result = nullptr) {
    const std::string text = source.dump();
    WriteBytes(source_path_, std::vector<uint8_t>(text.begin(), text.end()));
    if (args.empty()) {
      args = Args(text);
    }
    handlers::OverworldImportMapsCommandHandler handler;
    std::string output;
    const auto status = handler.Run(args, &target_, &output);
    if (result != nullptr) {
      *result = nlohmann::json::parse(output, nullptr, false)
                    .value("Overworld Map Import", nlohmann::json::object());
    }
    return status;
  }

  void ExpectRefused(const absl::Status& status, absl::string_view message) {
    EXPECT_FALSE(status.ok());
    EXPECT_THAT(std::string(status.message()), HasSubstr(message)) << status;
    EXPECT_FALSE(std::filesystem::exists(output_path_));
    EXPECT_EQ(target_.vector(), original_);
    EXPECT_EQ(ReadBytes(target_path_), original_);
  }

  test::native_overworld::NativeDirectoryFixture fixture_;
  std::filesystem::path dir_;
  std::filesystem::path target_path_;
  std::filesystem::path source_path_;
  std::filesystem::path output_path_;
  Rom target_;
  std::vector<uint8_t> original_;
  Rom model_rom_;
  std::unique_ptr<zelda3::Overworld> model_;
  zelda3::OverworldBlockset grid_;
  std::vector<int> area_;
  std::vector<rom::NativePageTile16Definition> rows_;
  nlohmann::json source_;
};

TEST_F(OverworldNativeSourceImportTest, DryRunThenWriteImportsSelectedPages) {
  ASSERT_EQ(area_, (std::vector<int>{kSelectedMap, kSelectedMap + 1}));
  nlohmann::json dry;
  const auto dry_status = Run(source_, {}, &dry);
  ASSERT_TRUE(dry_status.ok()) << dry_status;
  EXPECT_EQ(dry["write_status"], "dry-run");
  EXPECT_EQ(dry["source"], "native-source");
  EXPECT_EQ(dry["selected_page_rows"], 2);
  EXPECT_EQ(dry["changed_cells"], static_cast<int>(area_.size()));
  EXPECT_EQ(dry["profile_writes"], false);
  EXPECT_EQ(dry["verified_reload"], true);
  EXPECT_FALSE(std::filesystem::exists(output_path_));
  EXPECT_EQ(target_.vector(), original_);

  auto args = Args(source_.dump());
  args.push_back("--write");
  nlohmann::json wrote;
  const auto write_status = Run(source_, args, &wrote);
  ASSERT_TRUE(write_status.ok()) << write_status;
  EXPECT_EQ(wrote["write_status"], "new-output");
  ASSERT_TRUE(std::filesystem::exists(output_path_));
  EXPECT_EQ(target_.vector(), original_);
  EXPECT_EQ(ReadBytes(target_path_), original_);

  Rom reopened;
  reopened.LoadFromData(ReadBytes(output_path_));
  reopened.EnableExperimentalPageTile16();
  zelda3::Overworld world(&reopened);
  ASSERT_TRUE(world.Load(&reopened).ok());
  EXPECT_EQ(world.page_tile16(),
            (std::vector<rom::NativePageTile16Definition>{
                rows_[0], rows_[1], {kKeptMap, 0x10, {9, 9, 9, 9}}}));
  const auto grid = world.map_tiles().special_world;
  for (int map = 0x80; map < 0xC0; ++map) {
    const bool selected = std::count(area_.begin(), area_.end(), map) != 0;
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 32; ++x) {
        const uint16_t before = Cell(grid_, map, x, y);
        const uint16_t expected =
            selected && x == 3 && y == 4 ? (before == 1 ? 2 : 1) : before;
        ASSERT_EQ(Cell(grid, map, x, y), expected)
            << absl::StrFormat("map $%02X (%d,%d)", map, x, y);
      }
    }
  }
  EXPECT_EQ(world.map_tiles().light_world, model_->map_tiles().light_world);
  EXPECT_EQ(world.map_tiles().dark_world, model_->map_tiles().dark_world);
  ASSERT_EQ(world.tiles16().size(), model_->tiles16().size());
  for (size_t i = 0; i < world.tiles16().size(); ++i) {
    ASSERT_EQ(world.tiles16()[i].tiles_info, model_->tiles16()[i].tiles_info)
        << i;
  }

  EXPECT_EQ(Run(source_).code(), absl::StatusCode::kAlreadyExists);
}

TEST_F(OverworldNativeSourceImportTest, RefusesBeforeProducingOutput) {
  const std::string text = source_.dump();
  auto args = Args(text);
  args[1] = "--native-source-sha256=" + std::string(64, '0');
  ExpectRefused(Run(source_, args), "sha256");

  args = Args(text);
  args.erase(args.begin() + 2);
  ExpectRefused(Run(source_, args), "--experimental-page-tile16");

  args = Args(text);
  args[4] = "--output=" + source_path_.string();
  EXPECT_FALSE(Run(source_, args).ok());
  args[4] = "--output=" + target_path_.string();
  ExpectRefused(Run(source_, args), "");

  auto source = source_;
  source["pages"][0]["source_profile"]["palette_set"] =
      source["pages"][0]["source_profile"]["palette_set"].get<int>() ^ 1;
  ExpectRefused(Run(source), "palette_set");

  source = source_;
  source["pages"].back()["tiles"].erase(0);
  ExpectRefused(Run(source), "tiles");

  source = source_;
  source["pages"][0]["tiles"][0] = model_->tiles16().size();
  ExpectRefused(Run(source), "Invalid native source");

  source = source_;
  source["pages"].push_back(source["pages"][0]);
  ExpectRefused(Run(source), "repeats page");

  source = source_;
  source["pages"].erase(0);
  ExpectRefused(Run(source), "");

  source = source_;
  source["directory_revision"] = 4;
  ExpectRefused(Run(source), "");

  source = source_;
  source["tile16_dictionary"]["sha256"] = std::string(64, '0');
  ExpectRefused(Run(source), "");

  source = source_;
  source["page_tile16_definitions"]["rows"][2]["words"][0] = 8;
  ExpectRefused(Run(source), "");

  args = Args(text);
  args[3] = "--maps=" + MapsArg({kSelectedMap});
  ExpectRefused(Run(source_, args), "every physical page");
}

TEST_F(OverworldNativeSourceImportTest, AppliesSelectedProfilesInOneSave) {
  const auto source = ProfileSource();
  auto args = Args(source.dump());
  args.push_back("--apply-native-profiles");
  nlohmann::json dry;
  const auto dry_status = Run(source, args, &dry);
  ASSERT_TRUE(dry_status.ok()) << dry_status;
  EXPECT_EQ(dry["write_status"], "dry-run");
  EXPECT_EQ(dry["profile_writes"], true);
  EXPECT_EQ(dry["applied_profile_pages"], 2);
  EXPECT_FALSE(std::filesystem::exists(output_path_));

  args.push_back("--write");
  const auto write_status = Run(source, args);
  ASSERT_TRUE(write_status.ok()) << write_status;
  EXPECT_EQ(target_.vector(), original_);
  EXPECT_EQ(ReadBytes(target_path_), original_);

  Rom reopened;
  reopened.LoadFromData(ReadBytes(output_path_));
  reopened.EnableExperimentalPageTile16();
  zelda3::Overworld world(&reopened);
  ASSERT_TRUE(world.Load(&reopened).ok());
  const auto areas = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(areas.ok()) << areas.status();
  EXPECT_TRUE(*areas == ProfileSnapshot());
  EXPECT_EQ(world.page_tile16(),
            (std::vector<rom::NativePageTile16Definition>{
                rows_[0], rows_[1], {kKeptMap, 0x10, {9, 9, 9, 9}}}));
  for (const int map : area_)
    EXPECT_NE(Cell(world.map_tiles().special_world, map, 3, 4),
              Cell(grid_, map, 3, 4));
  EXPECT_EQ(world.map_tiles().light_world, model_->map_tiles().light_world);
}

TEST_F(OverworldNativeSourceImportTest, ProfileApplyRefusesBeforeOutput) {
  const auto with_flag = [&](const nlohmann::json& source) {
    auto args = Args(source.dump());
    args.push_back("--apply-native-profiles");
    return Run(source, args);
  };
  const auto profile_source = ProfileSource();

  ExpectRefused(Run(profile_source), "profile differs from the target");

  auto source = profile_source;
  source["pages"][0]["expected_source_profile"]["palette_set"] =
      source["pages"][0]["expected_source_profile"]["palette_set"].get<int>() ^
      1;
  ExpectRefused(with_flag(source), "expected_source_profile differs");

  source = profile_source;
  source["pages"][0].erase("expected_source_profile");
  ExpectRefused(with_flag(source), "requires page $8D expected_source_profile");

  source = profile_source;
  source["pages"][0]["source_profile"]["main_palette"] =
      source["pages"][0]["source_profile"]["main_palette"].get<int>() ^ 1;
  ExpectRefused(with_flag(source), "does not apply (main_palette)");

  source = profile_source;
  source["pages"].back()["source_profile"]["background_color"] = 0x0042;
  ExpectRefused(with_flag(source), "unselected page $90");

  // The fixture's vanilla pointer arrays and its bank $23 arrays are both
  // zero, so it reads as a 255-sheet table and every byte names a sheet
  // ($FF means "world default"). Break bank $23 row $00 so the loader falls
  // back to 223 sheets and $F5 is unavailable.
  {
    auto bytes = fixture_.bytes;
    bytes[SnesToPc(zelda3::kOracleSheetBankArraySnes)] ^= 0x01;
    WriteBytes(target_path_, bytes);
    ASSERT_TRUE(target_.LoadFromFile(target_path_.string()).ok());
    original_ = target_.vector();
  }
  source = profile_source;
  source["pages"][0]["source_profile"]["graphics_sheets"][1] = 0xF5;
  ExpectRefused(with_flag(source), "neither the ROM table nor the bound");

  // Child page $8E draws with parent $8D's sheets, so only its stored row
  // names $F5; that row is still written and must be refused.
  ASSERT_EQ(source["pages"][1]["map_id"], kSelectedMap + 1);
  ASSERT_EQ(model_->overworld_map(kSelectedMap + 1)->parent(), kSelectedMap);
  source = profile_source;
  source["pages"][1]["source_profile"]["graphics_sheets"][1] = 0xF5;
  ExpectRefused(with_flag(source), "page $8E slot 1 sheet $F5");
  // $FF ("world default") in a child row is not a missing sheet.
  source = profile_source;
  source["pages"][1]["source_profile"]["graphics_sheets"][1] = 0xFF;
  EXPECT_TRUE(with_flag(source).ok());

  source = profile_source;
  source["pages"][0]["source_profile"]["background_palette_words"][0] = 0x8000;
  ExpectRefused(with_flag(source), "Invalid native screen appearance");
}

TEST(OverworldNativeSourceImportArgsTest, RequiresExactlyOneSource) {
  handlers::OverworldImportMapsCommandHandler handler;
  Rom rom;
  std::string output;
  EXPECT_EQ(
      handler
          .Run({"--donor=a.sfc", "--native-source=b.json",
                "--native-source-sha256=00", "--maps=8D", "--output=c.sfc"},
               &rom, &output)
          .code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(handler.Run({"--maps=8D", "--output=c.sfc"}, &rom, &output).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(handler
                .Run({"--donor=a.sfc", "--apply-native-profiles", "--maps=8D",
                      "--output=c.sfc"},
                     &rom, &output)
                .code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(handler
                .Run({"--native-source=b.json", "--maps=8D", "--output=c.sfc"},
                     &rom, &output)
                .code(),
            absl::StatusCode::kInvalidArgument);
}

// Synthetic current-layout fixtures: the endpoint preimages below are the
// retained normal62/42 route shape. No external game ROM is required.
class OverworldEndpointPlanTest
    : public ::testing::TestWithParam<std::pair<int, int>> {
 protected:
  void SetUp() override {
    fixture_ = std::make_unique<test::native_overworld::NativeDirectoryFixture>(
        GetParam().first);
    auto& f = *fixture_;
    f.SeedNativeSpritePrefix();
    f.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
    f.Word(0xD8000, 0xFFFF);
    for (int map = 0; map < GetParam().first; ++map) {
      f.Word(f.Entry(23).pc_address + map * 2, 0x8000);
      f.bytes[f.Entry(7).pc_address + map] = map;
      f.bytes[f.Entry(30).pc_address + map] = 0;
    }
    f.UpgradeToRevision4();
    rom::NativeOverworldAuthoringMetadata metadata;
    metadata.next_placement_id = 0x6002;
    metadata.placements = {
        {0x6001, rom::NativePlacementState::kPending,
         rom::NativeAuthoringDoorPlacement{0x90, 4, 5, 0x29, std::nullopt}}};
    f.AddAuthoringMetadata(metadata);
    if (GetParam().second == 5) {
      f.AddPageTile16();
      const std::vector<rom::NativePageTile16Definition> rows = {
          {0x90, 0x10, {1, 2, 3, 4}}};
      const auto encoded =
          rom::EncodeNativePageTile16(rows, GetParam().first, 16);
      ASSERT_TRUE(encoded.ok()) << encoded.status();
      std::copy(encoded->begin(), encoded->end(),
                f.bytes.begin() + f.Entry(413).pc_address);
    }
    f.bytes[0xDB895] = 0xB8;
    f.Word(0xDBA33, 0x7A);
    f.Word(0xDBB35, 0x0626);
    f.bytes[0xDBBD5] = 0x29;
    const std::vector<uint16_t> values = {0x90,  0x7A,  0x318, 0xE68, 0x4C0,
                                          0xEB8, 0x538, 0xED7, 0x53F, 4,
                                          3,     0,     0};
    for (size_t i = 0; i < kReturnPcs.size(); ++i) {
      if (kReturnWidths[i] == 2)
        f.Word(kReturnPcs[i], values[i]);
      else
        f.bytes[kReturnPcs[i]] = values[i];
    }
    f.Seal();
    dir_ = test::UniqueTempPath("ow_endpoint_plan");
    std::filesystem::create_directories(dir_);
    input_ = dir_ / "input.sfc";
    output_ = dir_ / "output.sfc";
    plan_path_ = dir_ / "plan.json";
    test::native_overworld::WriteBytes(input_, f.bytes);
    ASSERT_TRUE(rom_.LoadFromFile(input_.string()).ok());
    original_ = rom_.vector();
    plan_ = Plan();
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  static constexpr std::array<uint32_t, 13> kReturnPcs = {
      0x15E0E, 0x15E6A, 0x15EFB, 0x15F99, 0x16037, 0x160D5, 0x16173,
      0x16211, 0x162AF, 0x1630B, 0x1635A, 0x163EB, 0x16489};
  static constexpr std::array<int, 13> kReturnWidths = {2, 1, 2, 2, 2, 2, 2,
                                                        2, 2, 1, 1, 2, 2};
  static constexpr std::array<const char*, 13> kReturnNames = {
      "room",         "map",         "vram",       "scroll_y", "scroll_x",
      "player_y",     "player_x",    "camera_y",   "camera_x", "scroll_mod_y",
      "scroll_mod_x", "door_type_1", "door_type_2"};
  nlohmann::json Plan() const {
    std::vector<uint8_t> entrance_bytes;
    for (const auto& [pc, width] : std::vector<std::pair<int, int>>{
             {0xDBA33, 2}, {0xDBB35, 2}, {0xDBBD5, 1}})
      entrance_bytes.insert(entrance_bytes.end(), original_.begin() + pc,
                            original_.begin() + pc + width);
    nlohmann::json expected;
    std::vector<uint8_t> return_bytes;
    for (size_t i = 0; i < kReturnPcs.size(); ++i) {
      int value = 0;
      for (int b = 0; b < kReturnWidths[i]; ++b) {
        const uint8_t byte = original_[kReturnPcs[i] + b];
        value |= int(byte) << (b * 8);
        return_bytes.push_back(byte);
      }
      expected[kReturnNames[i]] = value;
    }
    return {
        {"schema", "yaze.overworld-endpoint-plan.v1"},
        {"source_rom_sha256", core::ComputeSourceArtifactSha256(std::string(
                                  original_.begin(), original_.end()))},
        {"entrance_layout", "legacy129"},
        {"entrances",
         nlohmann::json::array({{{"row", 0x62},
                                 {"expected",
                                  {{"map_word", 0x7A},
                                   {"position", 0x626},
                                   {"entrance_id", 0x29}}},
                                 {"expected_crc32", yaze::util::ComputeRomHash(
                                                        entrance_bytes.data(),
                                                        entrance_bytes.size())},
                                 {"value",
                                  {{"map_id", 0x87},
                                   {"x", 0xEF0},
                                   {"y", 0xE0},
                                   {"entrance_id", 0x29}}}}})},
        {"returns",
         nlohmann::json::array({{{"row", 0x42},
                                 {"expected", expected},
                                 {"expected_crc32", yaze::util::ComputeRomHash(
                                                        return_bytes.data(),
                                                        return_bytes.size())},
                                 {"value",
                                  {{"map_id", 0x87},
                                   {"x", 0xEF8},
                                   {"y", 0x108},
                                   {"scroll_mod_y", 0},
                                   {"scroll_mod_x", 0},
                                   {"door_type_1", 0},
                                   {"door_type_2", 0}}}}})}};
  }
  absl::Status Run(const nlohmann::json& plan, bool write = false,
                   std::vector<std::string> extra = {}, bool opt_in = true,
                   std::string* result = nullptr) {
    const auto text = plan.dump();
    test::native_overworld::WriteBytes(
        plan_path_, std::vector<uint8_t>(text.begin(), text.end()));
    std::vector<std::string> args = {
        "--plan=" + plan_path_.string(),
        "--plan-sha256=" + core::ComputeSourceArtifactSha256(text),
        "--output=" + output_.string(), "--format=json"};
    if (opt_in)
      args.push_back("--experimental-page-tile16");
    if (write)
      args.push_back("--write");
    args.insert(args.end(), extra.begin(), extra.end());
    handlers::OverworldApplyEndpointPlanCommandHandler handler;
    std::string out;
    const auto status = handler.Run(args, &rom_, &out);
    if (result)
      *result = out;
    return status;
  }
  void Preserved() {
    EXPECT_EQ(rom_.vector(), original_);
    EXPECT_EQ(ReadBytes(input_), original_);
  }
  std::unique_ptr<test::native_overworld::NativeDirectoryFixture> fixture_;
  Rom rom_;
  std::filesystem::path dir_, input_, output_, plan_path_;
  std::vector<uint8_t> original_;
  nlohmann::json plan_;
};

TEST_P(OverworldEndpointPlanTest,
       NormalDryWriteColdReopenAndExactTwentyByteFence) {
  std::string result;
  const auto dry = Run(plan_, false, {}, true, &result);
  ASSERT_TRUE(dry.ok()) << dry;
  EXPECT_EQ(
      nlohmann::json::parse(result)["Overworld Endpoint Plan"]["changed_bytes"],
      20);
  EXPECT_FALSE(std::filesystem::exists(output_));
  Preserved();
  const auto write = Run(plan_, true);
  ASSERT_TRUE(write.ok()) << write;
  Preserved();
  const auto bytes = ReadBytes(output_);
  auto expected = original_;
  expected[0xDBA33] = 0x87;
  expected[0xDBB35] = 0x1E;
  expected[0xDBB36] = 0x07;
  const std::vector<uint16_t> values = {
      0x90, 0x87, 0x590, 0xB8, 0xE80, 0x108, 0xEF8, 0x127, 0xEFF, 0, 0, 0, 0};
  for (size_t i = 0; i < values.size(); ++i)
    for (int b = 0; b < kReturnWidths[i]; ++b)
      expected[kReturnPcs[i] + b] = values[i] >> (b * 8);
  EXPECT_EQ(bytes,
            expected);  // Includes every192/160 map,400/412/413 and actors.
  Rom cold;
  ASSERT_TRUE(cold.LoadFromData(bytes).ok());
  cold.EnableExperimentalPageTile16();
  zelda3::Overworld world(&cold);
  ASSERT_TRUE(world.Load(&cold).ok());
  EXPECT_EQ(world.mutable_entrances()->at(0x62).map_pos_, 0x71E);
  EXPECT_EQ(world.mutable_exits()->at(0x42).x_player_, 0xEF8);
  EXPECT_EQ(world.mutable_exits()->at(0x42).y_player_, 0x108);
  EXPECT_FALSE(Run(plan_, true).ok());
  EXPECT_EQ(ReadBytes(output_), bytes);
  Preserved();
}

TEST_P(OverworldEndpointPlanTest,
       DiagnosticReturnOnlyPreservesEntranceAndMetadata) {
  plan_["entrances"] = nlohmann::json::array();
  plan_["returns"][0]["value"]["x"] = 0xEB0;
  plan_["returns"][0]["value"]["y"] = 0x1A8;
  std::string result;
  const auto status = Run(plan_, true, {}, true, &result);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(
      nlohmann::json::parse(result)["Overworld Endpoint Plan"]["changed_bytes"],
      17);
  auto expected = original_;
  const std::vector<uint16_t> values = {
      0x90, 0x87, 0x906, 0x120, 0xE38, 0x1A8, 0xEB0, 0x18F, 0xEB7, 0, 0, 0, 0};
  for (size_t i = 0; i < values.size(); ++i)
    for (int b = 0; b < kReturnWidths[i]; ++b)
      expected[kReturnPcs[i] + b] = values[i] >> (b * 8);
  EXPECT_EQ(ReadBytes(output_), expected);
  Preserved();
}

TEST_P(OverworldEndpointPlanTest, TailMapEntranceMoveDryWriteAndColdReopen) {
  // $B0 is only valid on expanded 192-map native layouts.
  auto plan = plan_;
  plan["returns"] = nlohmann::json::array();
  // Local (4,5) on map $B0: origin (0, 6*512), tile-aligned pixels.
  plan["entrances"][0]["value"] = {
      {"map_id", 0xB0}, {"x", 64}, {"y", 3152}, {"entrance_id", 0x29}};
  if (GetParam().first != 192) {
    EXPECT_FALSE(Run(plan, false).ok());
    EXPECT_FALSE(std::filesystem::exists(output_));
    Preserved();
    return;
  }
  std::string result;
  const auto dry = Run(plan, false, {}, true, &result);
  ASSERT_TRUE(dry.ok()) << dry;
  // map_word 0x007A→0x00B0 (1 byte) + map_pos 0x0626→0x0288 (2 bytes).
  EXPECT_EQ(
      nlohmann::json::parse(result)["Overworld Endpoint Plan"]["changed_bytes"],
      3);
  EXPECT_FALSE(std::filesystem::exists(output_));
  Preserved();
  const auto write = Run(plan, true);
  ASSERT_TRUE(write.ok()) << write;
  Preserved();
  const auto bytes = ReadBytes(output_);
  auto expected = original_;
  expected[0xDBA33] = 0xB0;
  expected[0xDBB35] = 0x88;  // map_pos ((5<<6)|4)<<1 = 0x288
  expected[0xDBB36] = 0x02;
  EXPECT_EQ(bytes, expected);
  Rom cold;
  ASSERT_TRUE(cold.LoadFromData(bytes).ok());
  cold.EnableExperimentalPageTile16();
  zelda3::Overworld world(&cold);
  ASSERT_TRUE(world.Load(&cold).ok());
  const auto& entrance = world.mutable_entrances()->at(0x62);
  EXPECT_EQ(entrance.map_id_, 0xB0);
  EXPECT_EQ(entrance.map_pos_, 0x288);
  EXPECT_EQ(entrance.x_, 64);
  EXPECT_EQ(entrance.y_, 3152);
  EXPECT_EQ(entrance.entrance_id_, 0x29);
}

TEST_P(OverworldEndpointPlanTest,
       RefusesWrongHashesRowsFieldsAndGeometryWithoutMutation) {
  const auto refuse = [&](const nlohmann::json& plan) {
    EXPECT_FALSE(Run(plan, true).ok());
    EXPECT_FALSE(std::filesystem::exists(output_));
    Preserved();
  };
  auto plan = plan_;
  plan["source_rom_sha256"] = std::string(64, '0');
  refuse(plan);
  plan = plan_;
  plan["returns"][0]["expected"]["room"] = 0x91;
  refuse(plan);
  plan = plan_;
  plan["returns"][0]["expected_crc32"] = "00000000";
  refuse(plan);
  plan = plan_;
  plan["returns"][0]["expected"].erase("door_type_2");
  refuse(plan);
  plan = plan_;
  plan["returns"].push_back(plan["returns"][0]);
  refuse(plan);
  plan = plan_;
  plan["returns"][0]["value"]["room"] = 0x91;
  refuse(plan);
  plan = plan_;
  plan["returns"][0]["value"]["x"] = -1;
  refuse(plan);
  plan = plan_;
  plan["returns"][0]["value"]["y"] = 512;
  refuse(plan);
  plan = plan_;
  plan["entrances"][0]["value"]["x"] = 0xDF0;
  refuse(plan);
  plan = plan_;
  plan["entrances"][0]["value"]["x"] = 0xEF1;
  refuse(plan);
  plan = plan_;
  plan["entrances"][0]["expected"]["position"] = 1574.0;
  refuse(plan);
  plan = plan_;
  plan["returns"][0]["pc"] = 0x2C0000;
  refuse(plan);
  plan = plan_;
  plan["schema"] = "unknown";
  refuse(plan);
  plan = plan_;
  plan["entrance_layout"] = "expanded256";
  refuse(plan);
  plan = plan_;
  // Beyond native capacity (192 → $C0, 160 → $A0) must refuse without writes.
  plan["entrances"][0]["value"]["map_id"] = GetParam().first;
  plan["entrances"][0]["value"]["x"] = 0;
  plan["entrances"][0]["value"]["y"] = 0;
  refuse(plan);
  plan = plan_;
  plan["entrances"] = nlohmann::json::array();
  plan["returns"] = nlohmann::json::array();
  refuse(plan);
}

TEST_P(OverworldEndpointPlanTest,
       RevisionGateAliasStaleInputAndPublicationFailure) {
  if (GetParam().second == 5)
    EXPECT_FALSE(Run(plan_, false, {}, false).ok());
  else
    EXPECT_TRUE(Run(plan_, false, {}, false).ok());
  const auto wanted_output = output_;
  output_ = input_;
  EXPECT_FALSE(Run(plan_, true).ok());
  Preserved();
  output_ = plan_path_;
  EXPECT_FALSE(Run(plan_, true).ok());
  Preserved();
  output_ = wanted_output;
  auto stale = original_;
  stale[0] ^= 1;
  test::native_overworld::WriteBytes(input_, stale);
  EXPECT_FALSE(Run(plan_, true).ok());
  EXPECT_EQ(ReadBytes(input_), stale);
  EXPECT_EQ(rom_.vector(), original_);
  EXPECT_FALSE(std::filesystem::exists(output_));
  test::native_overworld::WriteBytes(input_, original_);
  const auto blocker = dir_ / "not-a-directory";
  test::native_overworld::WriteBytes(blocker, {1, 2, 3});
  output_ = blocker / "output.sfc";
  EXPECT_FALSE(Run(plan_, true).ok());
  EXPECT_EQ(ReadBytes(blocker), (std::vector<uint8_t>{1, 2, 3}));
  Preserved();
}

TEST_P(OverworldEndpointPlanTest, CorruptNativeRecordAndUnknownRevisionRefuse) {
  auto broken = original_;
  const auto entry = fixture_->Entry(GetParam().second == 5 ? 413 : 412);
  broken[entry.pc_address] ^= 1;
  test::native_overworld::WriteBytes(input_, broken);
  Rom::LoadOptions options;
  options.load_resource_labels = false;
  ASSERT_TRUE(rom_.LoadFromData(broken, options).ok());
  auto plan = plan_;
  plan["source_rom_sha256"] = core::ComputeSourceArtifactSha256(
      std::string(broken.begin(), broken.end()));
  EXPECT_FALSE(Run(plan, true).ok());
  EXPECT_FALSE(std::filesystem::exists(output_));
  EXPECT_EQ(rom_.vector(), broken);
  EXPECT_EQ(ReadBytes(input_), broken);
  broken = original_;
  broken[0x147008] = 99;
  test::native_overworld::WriteBytes(input_, broken);
  ASSERT_TRUE(rom_.LoadFromData(broken, options).ok());
  plan["source_rom_sha256"] = core::ComputeSourceArtifactSha256(
      std::string(broken.begin(), broken.end()));
  EXPECT_FALSE(Run(plan, true).ok());
  EXPECT_FALSE(std::filesystem::exists(output_));
  EXPECT_EQ(rom_.vector(), broken);
  EXPECT_EQ(ReadBytes(input_), broken);
}

TEST_P(OverworldEndpointPlanTest, ReadOnlyScopeRefusesWithoutStagingOutput) {
  ScopedRomReadOnly read_only(rom_);
  EXPECT_TRUE(absl::IsPermissionDenied(Run(plan_, true)));
  EXPECT_FALSE(std::filesystem::exists(output_));
  Preserved();
}

TEST_P(OverworldEndpointPlanTest, GetEntranceAdmitsRevision5OnlyWhenExplicit) {
  test::ScopedEnvVar clear_rev5_env(rom::kExperimentalPageTile16EnvVar,
                                    std::nullopt);
  const auto inspect = [&](bool opt_in, std::string* out) {
    Rom rom;
    EXPECT_TRUE(rom.LoadFromFile(input_.string()).ok());
    // Row 0x62 stores entrance id 0x29. Lookup is by entrance id.
    std::vector<std::string> args = {"--entrance=0x29", "--format=json"};
    if (opt_in)
      args.push_back("--experimental-page-tile16");
    handlers::OverworldGetEntranceCommandHandler handler;
    const auto status = handler.Run(args, &rom, out);
    EXPECT_EQ(rom.vector(), original_);
    EXPECT_FALSE(rom.dirty());
    return status;
  };
  std::string plain, admitted;
  const auto plain_status = inspect(false, &plain);
  const auto admitted_status = inspect(true, &admitted);
  ASSERT_TRUE(admitted_status.ok()) << admitted_status;
  const auto entrance = nlohmann::json::parse(admitted)["Overworld Entrance"];
  EXPECT_EQ(entrance["map_id"], "0x7A");
  EXPECT_EQ(entrance["map_pos"], "0x0626");
  if (GetParam().second == 5) {
    EXPECT_FALSE(plain_status.ok());
  } else {
    ASSERT_TRUE(plain_status.ok()) << plain_status;
    EXPECT_EQ(plain, admitted);
  }
  EXPECT_EQ(ReadBytes(input_), original_);
}

TEST_P(OverworldEndpointPlanTest, PreOosxOverflowGetSetAndPlanEntrances) {
  const bool is_rev5 = GetParam().second == 5;
  auto with_admission = [&](std::vector<std::string> args) {
    if (is_rev5) {
      args.push_back("--experimental-page-tile16");
    }
    return args;
  };

  // Control: unchanged native ROM with no $5E:8000 overflow stays at 129 rows.
  {
    Rom control;
    ASSERT_TRUE(control.LoadFromFile(input_.string()).ok());
    if (is_rev5) {
      control.EnableExperimentalPageTile16();
    }
    handlers::OverworldSetEntranceCommandHandler set_handler;
    std::string out;
    const auto status = set_handler.Run(
        with_admission({"--index=138", "--map=0x6F", "--tile-x=15",
                        "--tile-y=5", "--entrance-id=0x85", "--deleted=false",
                        "--dry-run", "--format=json"}),
        &control, &out);
    EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange) << status;

    handlers::OverworldGetEntranceCommandHandler get_handler;
    out.clear();
    EXPECT_EQ(get_handler
                  .Run(with_admission({"--entrance=0x87", "--format=json"}),
                       &control, &out)
                  .code(),
              absl::StatusCode::kNotFound);
  }

  // Editable pre-OOSX ROM: populate $5E:8000 slots 0..5 (no OOSX header).
  auto& f = *fixture_;
  const size_t ext_pc = rom::kPreOosxOwEntranceExtPc;
  std::fill(
      f.bytes.begin() + ext_pc,
      f.bytes.begin() + ext_pc + 3u * rom::kExpandedOwEntranceMinExtPlaneBytes,
      0xFF);
  const uint16_t slot5_map = GetParam().first > 0xA0 ? 0x00A0 : 0x0090;
  struct SeedRow {
    uint16_t screen;
    uint16_t pos;
    uint8_t ent_id;
  };
  const std::array<SeedRow, 6> kRows = {{
      {0x0063, 0x035C, 0x33},
      {0x0063, 0x0360, 0x33},
      {0x0063, 0x0362, 0x33},
      {0x0018, 0x10BC, 0x87},
      {0x0090, 0x031E, 0x88},
      {slot5_map, 0x08CE, 0x47},
  }};
  for (size_t s = 0; s < kRows.size(); ++s) {
    f.Word(ext_pc + s * 2u, kRows[s].screen);
    f.Word(ext_pc + rom::kExpandedOwEntranceMinExtPlaneBytes + s * 2u,
           kRows[s].pos);
    f.bytes[ext_pc + 2u * rom::kExpandedOwEntranceMinExtPlaneBytes + s] =
        kRows[s].ent_id;
  }
  const auto overflow_in = dir_ / "pre_oosx_input.sfc";
  const auto overflow_out = dir_ / "pre_oosx_output.sfc";
  test::native_overworld::WriteBytes(overflow_in, f.bytes);

  // 1. overworld-get-entrance resolves overflow slot 3 -> index 132 (Ent 0x87).
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromFile(overflow_in.string()).ok());
    handlers::OverworldGetEntranceCommandHandler get_handler;
    std::string out;
    ASSERT_TRUE(get_handler
                    .Run(with_admission({"--entrance=0x87", "--format=json"}),
                         &rom, &out)
                    .ok())
        << out;
    const auto parsed = nlohmann::json::parse(out)["Overworld Entrance"];
    EXPECT_EQ(parsed["marker_index"], 132);
    EXPECT_EQ(parsed["map_id"], "0x18");
    EXPECT_EQ(parsed["map_pos"], "0x10BC");
  }

  // 2. overworld-set-entrance dry-runs and writes Maple's Home at index 138.
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromFile(overflow_in.string()).ok());
    if (is_rev5) {
      rom.EnableExperimentalPageTile16();
    }
    handlers::OverworldSetEntranceCommandHandler set_handler;
    std::string dry_out;
    ASSERT_TRUE(set_handler
                    .Run(with_admission(
                             {"--index=138", "--map=0x6F", "--tile-x=15",
                              "--tile-y=5", "--entrance-id=0x85",
                              "--deleted=false", "--dry-run", "--format=json"}),
                         &rom, &dry_out)
                    .ok())
        << dry_out;
    const auto dry_json =
        nlohmann::json::parse(dry_out)["Overworld Set Entrance"];
    EXPECT_EQ(dry_json["index"], 138);
    EXPECT_EQ(dry_json["after"]["map_id"], "0x6F");
    EXPECT_EQ(dry_json["after"]["map_pos"], "0x029E");
    EXPECT_EQ(dry_json["after"]["entrance_id"], "0x85");
    EXPECT_EQ(dry_json["after"]["deleted"], false);
    EXPECT_EQ(dry_json["changed_bytes"], 5);
    EXPECT_EQ(dry_json["verified_reload"], true);
    EXPECT_EQ(rom.vector(), f.bytes);

    std::string write_out;
    ASSERT_TRUE(
        set_handler
            .Run(with_admission(
                     {"--index=138", "--map=0x6F", "--tile-x=15", "--tile-y=5",
                      "--entrance-id=0x85", "--deleted=false", "--write",
                      "--output=" + overflow_out.string(), "--format=json"}),
                 &rom, &write_out)
            .ok())
        << write_out;
    const auto saved = ReadBytes(overflow_out);
    EXPECT_EQ(saved[ext_pc + 9 * 2], 0x6F);
    EXPECT_EQ(saved[ext_pc + 9 * 2 + 1], 0x00);
    EXPECT_EQ(saved[ext_pc + 0x100 + 9 * 2], 0x9E);
    EXPECT_EQ(saved[ext_pc + 0x100 + 9 * 2 + 1], 0x02);
    EXPECT_EQ(saved[ext_pc + 0x200 + 9], 0x85);
    EXPECT_EQ(saved[ext_pc + 127 * 2], 0xFF);
    EXPECT_EQ(saved[ext_pc + 127 * 2 + 1], 0xFF);

    // Refuse out-of-range index 256 and pre-OOSX slot 0 (index 129) wipe.
    std::string err_out;
    EXPECT_EQ(
        set_handler
            .Run(with_admission({"--index=256", "--map=0x6F", "--tile-x=15",
                                 "--tile-y=5", "--entrance-id=0x85",
                                 "--deleted=false", "--dry-run"}),
                 &rom, &err_out)
            .code(),
        absl::StatusCode::kOutOfRange);
    EXPECT_EQ(
        set_handler
            .Run(with_admission({"--index=129", "--deleted=true", "--dry-run"}),
                 &rom, &err_out)
            .code(),
        absl::StatusCode::kFailedPrecondition);
  }

  // 3. overworld-apply-endpoint-plan edits live overflow row 132 cleanly.
  {
    // The plan handler re-reads input_ and refuses a stale in-memory copy,
    // so publish the pre-OOSX overflow bytes to that path first.
    test::native_overworld::WriteBytes(input_, f.bytes);
    ASSERT_TRUE(rom_.LoadFromFile(input_.string()).ok());
    original_ = rom_.vector();
    const std::vector<uint8_t> row132_bytes = {0x18, 0x00, 0xBC, 0x10, 0x87};
    nlohmann::json plan = {
        {"schema", "yaze.overworld-endpoint-plan.v1"},
        {"source_rom_sha256", core::ComputeSourceArtifactSha256(
                                  std::string(f.bytes.begin(), f.bytes.end()))},
        {"entrance_layout", "expanded256"},
        {"entrances",
         nlohmann::json::array({{{"row", 132},
                                 {"expected",
                                  {{"map_word", 0x0018},
                                   {"position", 0x10BC},
                                   {"entrance_id", 0x87}}},
                                 {"expected_crc32", yaze::util::ComputeRomHash(
                                                        row132_bytes.data(),
                                                        row132_bytes.size())},
                                 {"value",
                                  {{"map_id", 0x6F},
                                   {"x", 512 * 7 + 16 * 14},
                                   {"y", 512 * 5 + 16 * 5},
                                   {"entrance_id", 0x87}}}}})},
        {"returns", nlohmann::json::array()}};
    std::string plan_out;
    const absl::Status plan_status = Run(plan, true, {}, true, &plan_out);
    ASSERT_TRUE(plan_status.ok()) << plan_status << " " << plan_out;
    EXPECT_EQ(nlohmann::json::parse(
                  plan_out)["Overworld Endpoint Plan"]["changed_bytes"],
              3);
  }
}

TEST_P(OverworldEndpointPlanTest, EnvOptInAdmitsRevision5ReadsOnlyWhenOne) {
  auto env = test::ScopedEnvVar::Preserve(rom::kExperimentalPageTile16EnvVar);
  const auto read = [&](const char* env_value) {
    if (env_value != nullptr) {
      env.Set(env_value);
    } else {
      env.Unset();
    }
    Rom rom;
    EXPECT_TRUE(rom.LoadFromFile(input_.string()).ok());
    std::string output;
    handlers::OverworldGetTileCommandHandler get;
    const auto status = get.Run(
        {"--map=0D", "--x=13", "--y=5", "--format=json"}, &rom, &output);
    EXPECT_EQ(rom.vector(), original_);
    EXPECT_FALSE(rom.dirty());
    return status;
  };
  const bool revision5 = GetParam().second == 5;
  EXPECT_EQ(read(nullptr).ok(), !revision5);
  EXPECT_EQ(read("0").ok(), !revision5);
  EXPECT_EQ(read("true").ok(), !revision5);
  const auto admitted = read("1");
  EXPECT_TRUE(admitted.ok()) << admitted;
  EXPECT_EQ(ReadBytes(input_), original_);
}

TEST_P(OverworldEndpointPlanTest,
       TileCommandsRequireExplicitRevision5AndReopen) {
  test::ScopedEnvVar clear_rev5_env(rom::kExperimentalPageTile16EnvVar,
                                    std::nullopt);
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kSaveOverworldMaps = true;
  handlers::OverworldGetTileCommandHandler get;
  handlers::OverworldSetTileCommandHandler set;
  const std::vector<std::string> read_args = {"--map=0D", "--x=13", "--y=5",
                                              "--format=json"};
  auto write_args = read_args;
  write_args.push_back("--tile=001");
  std::string output;
  Rom plain;
  ASSERT_TRUE(plain.LoadFromFile(input_.string()).ok());
  const auto plain_get = get.Run(read_args, &plain, &output);
  const auto plain_set = set.Run(write_args, &plain, &output);
  EXPECT_EQ(plain.vector(), original_);
  EXPECT_EQ(ReadBytes(input_), original_);
  if (GetParam().second == 5) {
    EXPECT_FALSE(plain_get.ok());
    EXPECT_FALSE(plain_set.ok());
  } else {
    EXPECT_TRUE(plain_get.ok()) << plain_get;
    EXPECT_TRUE(plain_set.ok()) << plain_set;
  }

  if (GetParam().first == 192) {
    Rom tail;
    ASSERT_TRUE(tail.LoadFromFile(input_.string()).ok());
    const auto tail_status =
        get.Run({"--map=BF", "--x=31", "--y=31", "--experimental-page-tile16",
                 "--format=json"},
                &tail, &output);
    ASSERT_TRUE(tail_status.ok()) << tail_status;
    EXPECT_EQ(tail.vector(), original_);
  }
  auto admitted_read = read_args;
  admitted_read.push_back("--experimental-page-tile16");
  write_args.push_back("--experimental-page-tile16");
  Rom admitted;
  ASSERT_TRUE(admitted.LoadFromFile(input_.string()).ok());
  ASSERT_TRUE(get.Run(admitted_read, &admitted, &output).ok());
  const auto dry = set.Run(write_args, &admitted, &output);
  ASSERT_TRUE(dry.ok()) << dry;
  EXPECT_EQ(admitted.vector(), original_);
  EXPECT_EQ(ReadBytes(input_), original_);
  write_args.push_back("--write");
  const auto saved = set.Run(write_args, &admitted, &output);
  ASSERT_TRUE(saved.ok()) << saved;
  EXPECT_TRUE(
      nlohmann::json::parse(output)["Overworld Tile Write"]["verified_reload"]);
  Rom cold;
  ASSERT_TRUE(cold.LoadFromFile(input_.string()).ok());
  ASSERT_TRUE(get.Run(admitted_read, &cold, &output).ok());
  EXPECT_EQ(nlohmann::json::parse(output)["Overworld Tile"]["tile_id"],
            "0x0001");
}

INSTANTIATE_TEST_SUITE_P(NativeLayouts, OverworldEndpointPlanTest,
                         ::testing::Values(std::make_pair(160, 4),
                                           std::make_pair(192, 4),
                                           std::make_pair(192, 5)));

// ---------------------------------------------------------------------------
// Tile16 source-reference inspector (policy + occurrence status)
// ---------------------------------------------------------------------------

constexpr char kKalyxoCapPairPolicy[] = R"json({
  "rules": [{
    "id": "kalyxo-0d-cap-straight-pair-20261114",
    "classification": "confirmed_error",
    "map": "0D",
    "before": [[13, 5, "0CE"], [13, 6, "0D3"]],
    "after": [[13, 5, "0D3"], [13, 6, "0CE"]],
    "definitions": {
      "0CE": ["0845", "8880", "0855", "0880"],
      "0D3": ["0876", "8880", "0855", "0880"]
    },
    "user_ruling": "0D3 at 13,6 should be swapped with 13,5",
    "reason": "Place the cap at the horizontal mass's lower edge; straight face below.",
    "preserve": [[13, 7, "0D3"]]
  }]
})json";

TEST(OverworldTileReferencePolicyTest, LoadsKalyxoCapPairRule) {
  const auto path = test::UniqueTempPath("tile16_reference_policy", ".json");
  {
    std::ofstream out(path);
    ASSERT_TRUE(out) << path;
    out << kKalyxoCapPairPolicy;
  }
  auto policy = overworld::LoadTileReferencePolicy(path.string());
  ASSERT_TRUE(policy.ok()) << policy.status();
  ASSERT_EQ(policy->rules.size(), 1u);
  EXPECT_EQ(policy->rules[0].id, "kalyxo-0d-cap-straight-pair-20261114");
  EXPECT_EQ(policy->rules[0].map, 0x0D);
  EXPECT_EQ(policy->rules[0].classification,
            overworld::TileReferenceStatus::kConfirmedError);
  ASSERT_EQ(policy->rules[0].before.size(), 2u);
  EXPECT_EQ(policy->rules[0].before[0].x, 13);
  EXPECT_EQ(policy->rules[0].before[0].y, 5);
  EXPECT_EQ(policy->rules[0].before[0].tile16, 0x0CE);
  EXPECT_EQ(policy->rules[0].before[1].tile16, 0x0D3);
  ASSERT_EQ(policy->rules[0].definitions.size(), 2u);
  ASSERT_EQ(policy->rules[0].preserve.size(), 1u);
  EXPECT_EQ(policy->rules[0].preserve[0].y, 7);
}

TEST(OverworldTileReferencePolicyTest, ClassifiesBeforeAfterAndPreserve) {
  const auto path =
      test::UniqueTempPath("tile16_reference_policy_classify", ".json");
  {
    std::ofstream out(path);
    ASSERT_TRUE(out) << path;
    out << kKalyxoCapPairPolicy;
  }
  auto policy = overworld::LoadTileReferencePolicy(path.string());
  ASSERT_TRUE(policy.ok()) << policy.status();

  std::map<std::pair<int, int>, uint16_t> grid{
      {{13, 5}, 0x0CE},
      {{13, 6}, 0x0D3},
      {{13, 7}, 0x0D3},
  };
  std::map<uint16_t, std::array<uint16_t, 4>> defs{
      {0x0CE, {0x0845, 0x8880, 0x0855, 0x0880}},
      {0x0D3, {0x0876, 0x8880, 0x0855, 0x0880}},
  };
  auto read_cell = [&](int x, int y) -> absl::StatusOr<uint16_t> {
    const auto it = grid.find({x, y});
    if (it == grid.end())
      return absl::NotFoundError("missing cell");
    return it->second;
  };
  auto read_def = [&](uint16_t id) -> absl::StatusOr<std::array<uint16_t, 4>> {
    const auto it = defs.find(id);
    if (it == defs.end())
      return absl::NotFoundError("missing def");
    return it->second;
  };

  auto before = overworld::ClassifyTileReferenceOccurrence(*policy, 0x0D, 13, 5,
                                                           read_cell, read_def);
  ASSERT_TRUE(before.ok()) << before.status();
  EXPECT_EQ(before->status, overworld::TileReferenceStatus::kConfirmedError);
  EXPECT_EQ(before->rule_id, "kalyxo-0d-cap-straight-pair-20261114");
  EXPECT_THAT(before->user_ruling, HasSubstr("swapped"));

  auto sibling = overworld::ClassifyTileReferenceOccurrence(
      *policy, 0x0D, 13, 6, read_cell, read_def);
  ASSERT_TRUE(sibling.ok()) << sibling.status();
  EXPECT_EQ(sibling->status, overworld::TileReferenceStatus::kConfirmedError);

  // (13,7) is preserve-only: not covered by before/after cells.
  auto preserve = overworld::ClassifyTileReferenceOccurrence(
      *policy, 0x0D, 13, 7, read_cell, read_def);
  ASSERT_TRUE(preserve.ok()) << preserve.status();
  EXPECT_EQ(preserve->status, overworld::TileReferenceStatus::kObserved);
  EXPECT_TRUE(preserve->rule_id.empty());

  grid[{13, 5}] = 0x0D3;
  grid[{13, 6}] = 0x0CE;
  auto after = overworld::ClassifyTileReferenceOccurrence(*policy, 0x0D, 13, 5,
                                                          read_cell, read_def);
  ASSERT_TRUE(after.ok()) << after.status();
  EXPECT_EQ(after->status, overworld::TileReferenceStatus::kVerifiedValid);

  defs[0x0CE] = {0x0001, 0x0002, 0x0003, 0x0004};
  auto drifted = overworld::ClassifyTileReferenceOccurrence(
      *policy, 0x0D, 13, 5, read_cell, read_def);
  ASSERT_TRUE(drifted.ok()) << drifted.status();
  EXPECT_EQ(drifted->status, overworld::TileReferenceStatus::kUnresolved);
}

TEST(OverworldTileReferencePolicyTest, RejectsOutOfRangeAndNonIntegerFields) {
  const auto write = [](const std::string& body) {
    const auto path =
        test::UniqueTempPath("tile16_reference_policy_bad", ".json");
    std::ofstream out(path);
    EXPECT_TRUE(out) << path;
    out << body;
    return path;
  };

  auto neg_tile = overworld::LoadTileReferencePolicy(write(R"json({
    "rules":[{"id":"bad","classification":"confirmed_error","map":"0D",
      "before":[[13,5,-1]]}]
  })json")
                                                         .string());
  EXPECT_TRUE(absl::IsInvalidArgument(neg_tile.status())) << neg_tile.status();
  EXPECT_THAT(std::string(neg_tile.status().message()), HasSubstr("0..65535"));

  auto big_word = overworld::LoadTileReferencePolicy(write(R"json({
    "rules":[{"id":"bad","classification":"confirmed_error","map":13,
      "before":[[0,0,1]],
      "definitions":{"1":[65536,0,0,0]} }]
  })json")
                                                         .string());
  EXPECT_TRUE(absl::IsInvalidArgument(big_word.status())) << big_word.status();
  EXPECT_THAT(std::string(big_word.status().message()), HasSubstr("0..65535"));

  auto float_tile = overworld::LoadTileReferencePolicy(write(R"json({
    "rules":[{"id":"bad","classification":"confirmed_error","map":"0D",
      "before":[[13,5,1.5]]}]
  })json")
                                                           .string());
  EXPECT_TRUE(absl::IsInvalidArgument(float_tile.status()))
      << float_tile.status();

  auto bad_map = overworld::LoadTileReferencePolicy(write(R"json({
    "rules":[{"id":"bad","classification":"confirmed_error","map":-3,
      "before":[[0,0,1]]}]
  })json")
                                                        .string());
  EXPECT_TRUE(absl::IsInvalidArgument(bad_map.status())) << bad_map.status();

  auto object_neg = overworld::LoadTileReferencePolicy(write(R"json({
    "rules":[{"id":"bad","classification":"confirmed_error","map":"0D",
      "before":[{"x":13,"y":5,"tile16":70000}]}]
  })json")
                                                           .string());
  EXPECT_TRUE(absl::IsInvalidArgument(object_neg.status()))
      << object_neg.status();
}

TEST(OverworldTileReferenceTest, InspectsEffectiveQuadrantsOnPhysicalScreen) {
  constexpr uint16_t kParent = 0x90;
  constexpr uint16_t kBottomRight = kParent + 9;
  constexpr uint16_t kTile = 0;  // The fixture's Tile32s all place Tile16 zero.
  constexpr std::array<uint16_t, 4> kGlobal = {1, 0x8902, 3, 4};
  constexpr std::array<uint16_t, 4> kPage = {1, 0x8802, 0x6202, 4};
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map)
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  fixture.AddPageTile16();
  for (int page : {0x90, 0x91, 0x98, 0x99}) {
    fixture.bytes[fixture.Entry(7).pc_address + page] = kParent;
    fixture.bytes[fixture.Entry(30).pc_address + page] =
        static_cast<uint8_t>(zelda3::AreaSizeEnum::LargeArea);
  }
  for (size_t i = 0; i < kGlobal.size(); ++i)
    fixture.Word(fixture.Entry(400).pc_address + 2 * i, kGlobal[i]);
  const rom::NativePageTile16Definition record[] = {
      {kBottomRight, kTile, kPage}};
  const auto rows = rom::EncodeNativePageTile16(record, 192, 16);
  ASSERT_TRUE(rows.ok()) << rows.status();
  std::copy(rows->begin(), rows->end(),
            fixture.bytes.begin() + fixture.Entry(413).pc_address);
  fixture.bytes[zelda3::overworldTilesType + 0x102] = 0x42;
  fixture.bytes[zelda3::overworldTilesType + 0x002] = 0x27;
  fixture.Seal();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld model(&rom);
  EXPECT_TRUE(absl::IsFailedPrecondition(model.Load(&rom)));
  rom.EnableExperimentalPageTile16();
  const auto load_status = model.Load(&rom);
  ASSERT_TRUE(load_status.ok()) << load_status;

  overworld::TileReferenceRule rule;
  rule.map = kParent;
  rule.after = {{37, 38, kTile}};
  rule.definitions = {{kTile, kGlobal}};
  const overworld::TileReferencePolicy policy{{rule}};
  const auto page =
      overworld::InspectTile16Reference(model, kParent, 37, 38, &policy);
  ASSERT_TRUE(page.ok()) << page.status();
  EXPECT_EQ(page->location.screen_id, kBottomRight);
  EXPECT_EQ(page->location.screen_x, 5);
  EXPECT_EQ(page->location.screen_y, 6);
  EXPECT_TRUE(page->page_override);
  for (size_t i = 0; i < kPage.size(); ++i)
    EXPECT_EQ(page->quadrants[i].word, kPage[i]);
  EXPECT_EQ(page->quadrants[1].tile_type, 0x27);
  EXPECT_EQ(page->quadrants[2].tile8_id, 0x202);
  EXPECT_EQ(page->quadrants[2].tile_type, 0x27);
  EXPECT_TRUE(page->quadrants[2].priority);
  EXPECT_TRUE(page->quadrants[2].flip_x);
  EXPECT_EQ(page->status, overworld::TileReferenceStatus::kVerifiedValid);

  // Naming a child still takes parent-relative coordinates. This occurrence
  // is in the parent, which inherits the global definition of the same ID.
  const auto parent =
      overworld::InspectTile16Reference(model, kBottomRight, 5, 6, nullptr);
  ASSERT_TRUE(parent.ok()) << parent.status();
  EXPECT_EQ(parent->location.screen_id, kParent);
  EXPECT_FALSE(parent->page_override);
  for (size_t i = 0; i < kGlobal.size(); ++i)
    EXPECT_EQ(parent->quadrants[i].word, kGlobal[i]);
  EXPECT_EQ(parent->quadrants[1].tile_type, 0x42);
}

TEST_F(OverworldTileRomTest, ReferenceInspectReportsNeighborsAndQuadrants) {
  handlers::OverworldTileReferenceInspectCommandHandler handler;
  auto json = RunJson(handler, {"--map=0x0D", "--x=13", "--y=5"}, &rom_);
  ASSERT_TRUE(json.is_object()) << json.dump();
  auto& body = json["Overworld Tile Reference"];
  ASSERT_TRUE(body.is_object()) << json.dump();
  EXPECT_EQ(body["map"], "0x0D");
  EXPECT_EQ(body["x"], 13);
  EXPECT_EQ(body["y"], 5);
  EXPECT_TRUE(body.contains("screen"));
  EXPECT_TRUE(body.contains("screen_x"));
  EXPECT_TRUE(body.contains("screen_y"));
  EXPECT_TRUE(body["page_override"].is_boolean());
  EXPECT_TRUE(body.contains("tile16"));
  ASSERT_TRUE(body["quadrants"].is_array());
  ASSERT_EQ(body["quadrants"].size(), 4u);
  EXPECT_EQ(body["quadrants"][0]["corner"], "TL");
  for (const auto& q : body["quadrants"]) {
    EXPECT_TRUE(q.contains("word"));
    EXPECT_TRUE(q.contains("tile8_id"));
    EXPECT_TRUE(q.contains("palette"));
    EXPECT_TRUE(q.contains("flip_x"));
    EXPECT_TRUE(q.contains("flip_y"));
    EXPECT_TRUE(q.contains("tile_type"));
  }
  ASSERT_TRUE(body["neighbors"].is_array());
  ASSERT_EQ(body["neighbors"].size(), 9u);
  bool saw_center = false;
  for (const auto& n : body["neighbors"]) {
    if (n["dx"] == 0 && n["dy"] == 0) {
      saw_center = true;
      EXPECT_TRUE(n["in_bounds"].get<bool>());
      EXPECT_EQ(n["tile16"], body["tile16"]);
    }
  }
  EXPECT_TRUE(saw_center);
  EXPECT_EQ(body["reference"]["status"], "observed");
}

TEST_F(OverworldTileRomTest, ReferenceInspectAppliesKalyxoPolicyToOccurrence) {
  const auto path =
      test::UniqueTempPath("tile16_reference_policy_rom", ".json");
  {
    std::ofstream out(path);
    ASSERT_TRUE(out) << path;
    out << kKalyxoCapPairPolicy;
  }
  handlers::OverworldTileReferenceInspectCommandHandler handler;
  auto json = RunJson(
      handler,
      {"--map=0x0D", "--x=13", "--y=5", "--reference-policy=" + path.string()},
      &rom_);
  ASSERT_TRUE(json.is_object()) << json.dump();
  auto& body = json["Overworld Tile Reference"];
  ASSERT_TRUE(body.is_object()) << json.dump();
  ASSERT_TRUE(body["reference"].is_object());
  const std::string status = body["reference"]["status"].get<std::string>();
  // Shared fixtures may already carry the selected correction, the bad
  // preimage, or an unrelated drift. All three are honest outcomes.
  EXPECT_TRUE(status == "confirmed_error" || status == "verified_valid" ||
              status == "unresolved")
      << body["reference"].dump();
  EXPECT_EQ(body["reference"]["rule_id"],
            "kalyxo-0d-cap-straight-pair-20261114");
  if (status == "confirmed_error" || status == "verified_valid") {
    EXPECT_THAT(body["reference"]["user_ruling"].get<std::string>(),
                HasSubstr("swapped"));
  }

  auto preserve = RunJson(
      handler,
      {"--map=0x0D", "--x=13", "--y=7", "--reference-policy=" + path.string()},
      &rom_);
  EXPECT_EQ(preserve["Overworld Tile Reference"]["reference"]["status"],
            "observed");
}

nlohmann::json RunMosaicJson(const std::vector<std::string>& args, Rom* rom,
                             absl::Status* status) {
  handlers::OverworldSetMosaicCommandHandler handler;
  std::string output;
  auto all = args;
  all.push_back("--format=json");
  *status = handler.Run(all, rom, &output);
  auto json = nlohmann::json::parse(output, nullptr, false);
  EXPECT_TRUE(json.is_object()) << output;
  return json;
}

Rom LoadRevision5MosaicRom(
    test::native_overworld::NativeDirectoryFixture* fixture) {
  fixture->UpgradeToRevision4();
  fixture->AddPageTile16();
  fixture->bytes[fixture->Entry(3).pc_address + 0xB0] = 0x01;
  fixture->Seal();
  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(fixture->bytes).ok());
  return rom;
}

TEST(OverworldSetMosaicCommandTest, DryRunReportsTailByteAndWritesNothing) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto before = rom.vector();
  const size_t dir_at = fixture.Entry(3).pc_address + 0xB0;
  const auto expected_pc = absl::StrFormat("0x%06X", dir_at);
  const auto out = test::UniqueTempPath("mosaic_dry", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });
  absl::Status status;
  const auto json =
      RunMosaicJson({"--map=B0", "--value=09", "--output=" + out.string(),
                     "--allow-lyra-layout-writes"},
                    &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Mosaic Write"];
  EXPECT_EQ(body["status"], "dry-run");
  EXPECT_EQ(body["map"], "0xB0");
  EXPECT_EQ(body["value"], "0x09");
  EXPECT_EQ(body["before"], "0x01");
  EXPECT_EQ(body["entry_pc"], expected_pc);
  EXPECT_EQ(body["game_reads_pc"], expected_pc);
  EXPECT_EQ(body["pool_slot"], false);
  EXPECT_FALSE(body.contains("pool_pc"));
  EXPECT_FALSE(body.contains("pool_before"));
  EXPECT_FALSE(body.contains("warning"));
  EXPECT_EQ(body["write"], false);
  EXPECT_FALSE(body.contains("after"));
  EXPECT_FALSE(body.contains("pool_after"));
  EXPECT_EQ(rom.vector(), before);
  std::error_code ec;
  EXPECT_FALSE(std::filesystem::exists(out, ec));
}

// Native Lyra_ReadMosaic ($46:C70C) reads directory entry id=3 directly for
// tail maps $A0-$BF and never touches $288200+X (AnimatedTable[map-$A0]).
TEST(OverworldSetMosaicCommandTest, WriteTailWritesDirectoryOnly) {
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.bytes[0x1402A0 + 0x10] = 0x5B;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto before = rom.vector();
  const size_t dir_at = fixture.Entry(3).pc_address + 0xB0;
  const size_t pool_at = 0x140200 + 0xB0;
  const auto expected_pc = absl::StrFormat("0x%06X", dir_at);
  ASSERT_EQ(before[pool_at], 0x5B);
  const auto out = test::UniqueTempPath("mosaic_tail_dir_only", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });
  absl::Status status;
  const auto json =
      RunMosaicJson({"--map=B0", "--value=09", "--output=" + out.string(),
                     "--allow-lyra-layout-writes", "--write"},
                    &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Mosaic Write"];
  EXPECT_EQ(body["status"], "written");
  EXPECT_EQ(body["before"], "0x01");
  EXPECT_EQ(body["after"], "0x09");
  EXPECT_EQ(body["entry_pc"], expected_pc);
  EXPECT_EQ(body["game_reads_pc"], expected_pc);
  EXPECT_EQ(body["pool_slot"], false);
  EXPECT_FALSE(body.contains("pool_pc"));
  EXPECT_FALSE(body.contains("pool_before"));
  EXPECT_FALSE(body.contains("pool_after"));
  EXPECT_FALSE(body.contains("warning"));
  EXPECT_EQ(rom.vector(), before);
  std::ifstream in(out, std::ios::binary);
  ASSERT_TRUE(in);
  std::vector<uint8_t> written((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
  ASSERT_EQ(written.size(), before.size());
  EXPECT_EQ(written[dir_at], 0x09);
  EXPECT_EQ(written[pool_at], 0x5B);
  for (size_t pc = 0x140200; pc < 0x140340; ++pc) {
    EXPECT_EQ(written[pc], before[pc])
        << "legacy pool/animated altered at " << pc;
  }
}

TEST(OverworldSetMosaicCommandTest, WriteGoronVillageTailGatesDirectoryOnly) {
  test::native_overworld::NativeDirectoryFixture fixture;
  for (size_t i = 0; i < 0x20; ++i) {
    fixture.bytes[0x1402A0 + i] = 0x5B;
  }
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto initial = rom.vector();
  auto current = initial;
  const std::pair<const char*, uint8_t> gates[] = {
      {"B0", 0x09}, {"A8", 0x04}, {"A9", 0x04}, {"BA", 0x02}};
  for (const auto& [map_hex, want] : gates) {
    ASSERT_TRUE(rom.LoadFromData(current).ok());
    const auto step_out =
        test::UniqueTempPath(std::string("mosaic_gate_") + map_hex, ".sfc");
    auto cleanup = absl::MakeCleanup([&] {
      std::error_code ec;
      std::filesystem::remove(step_out, ec);
    });
    absl::Status status;
    const auto json = RunMosaicJson(
        {std::string("--map=") + map_hex, absl::StrFormat("--value=%02X", want),
         "--output=" + step_out.string(), "--allow-lyra-layout-writes",
         "--write"},
        &rom, &status);
    ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
    std::ifstream in(step_out, std::ios::binary);
    ASSERT_TRUE(in);
    current.assign((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
  }
  ASSERT_TRUE(rom.LoadFromData(current).ok());
  const auto dry_out = test::UniqueTempPath("mosaic_dry_check", ".sfc");
  absl::Status dry_status;
  RunMosaicJson({"--map=B0", "--value=09", "--output=" + dry_out.string(),
                 "--allow-lyra-layout-writes"},
                &rom, &dry_status);
  ASSERT_TRUE(dry_status.ok()) << dry_status;
  EXPECT_EQ(rom.InspectLyraLayout().presence, rom::LyraLayoutPresence::kValid);
  const size_t base = fixture.Entry(3).pc_address;
  EXPECT_EQ(current[base + 0xB0], 0x09);
  EXPECT_EQ(current[base + 0xA8], 0x04);
  EXPECT_EQ(current[base + 0xA9], 0x04);
  EXPECT_EQ(current[base + 0xBA], 0x02);
  for (size_t pc = 0x140200; pc < 0x140340; ++pc) {
    EXPECT_EQ(current[pc], initial[pc]) << "pool altered at " << pc;
  }
}

// Maps $00-$9F have a real pool slot; the seal mirrors the directory byte.
TEST(OverworldSetMosaicCommandTest, WriteMainMapMirrorsZsPool) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const size_t pool_at = 0x140200 + 0x10;
  const auto out = test::UniqueTempPath("mosaic_main_pool", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });
  absl::Status status;
  const auto json =
      RunMosaicJson({"--map=10", "--value=03", "--output=" + out.string(),
                     "--allow-lyra-layout-writes", "--write"},
                    &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Mosaic Write"];
  EXPECT_EQ(body["pool_slot"], true);
  EXPECT_EQ(body["pool_pc"], "0x140200");
  EXPECT_EQ(body["game_reads_pc"], "0x140210");
  EXPECT_FALSE(body.contains("warning"));
  EXPECT_EQ(body["pool_after"], "0x03");
  std::ifstream in(out, std::ios::binary);
  ASSERT_TRUE(in);
  std::vector<uint8_t> written((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
  ASSERT_GT(written.size(), pool_at);
  EXPECT_EQ(written[pool_at], 0x03);
}

TEST(OverworldSetMosaicCommandTest, MissingAdmissionFlagNamesTheFlag) {
  test::ScopedEnvVar clear_rev5_env(rom::kExperimentalPageTile16EnvVar,
                                    std::nullopt);
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto before = rom.vector();
  const auto out = test::UniqueTempPath("mosaic_noflag", ".sfc");
  absl::Status status;
  RunMosaicJson({"--map=B0", "--value=09", "--output=" + out.string()}, &rom,
                &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("--allow-lyra-layout-writes"));
  EXPECT_EQ(rom.vector(), before);
  std::error_code ec;
  EXPECT_FALSE(std::filesystem::exists(out, ec));
}

TEST(OverworldSetMosaicCommandTest, WriteRefusesExistingOutput) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto before = rom.vector();
  const auto out = test::UniqueTempPath("mosaic_overwrite", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });
  {
    std::ofstream existing(out, std::ios::binary);
    existing << "keep";
  }
  absl::Status status;
  RunMosaicJson({"--map=B0", "--value=09", "--output=" + out.string(),
                 "--allow-lyra-layout-writes", "--write"},
                &rom, &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("refusing overwrite"));
  EXPECT_EQ(rom.vector(), before);
  std::ifstream kept(out);
  std::string text;
  kept >> text;
  EXPECT_EQ(text, "keep");
}

TEST(OverworldSetMosaicCommandTest,
     InspectReadsMosaicFlagsWithoutValueOrOutput) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto before = rom.vector();
  absl::Status status;
  const auto json =
      RunMosaicJson({"--map=B0", "--allow-lyra-layout-writes"}, &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Mosaic Write"];
  EXPECT_EQ(body["status"], "inspect");
  EXPECT_EQ(body["storage_mode"], "lyra_native");
  EXPECT_EQ(body["map"], "0xB0");
  EXPECT_EQ(body["before"], "0x01");
  EXPECT_FALSE(body.contains("value"));
  EXPECT_FALSE(body.contains("after"));
  EXPECT_EQ(body["write"], false);
  EXPECT_EQ(body["directions"]["up"], false);
  EXPECT_EQ(body["directions"]["down"], false);
  EXPECT_EQ(body["directions"]["left"], false);
  EXPECT_EQ(body["directions"]["right"], true);
  EXPECT_EQ(rom.vector(), before);

  // --write without --value must fail cleanly without touching the ROM.
  absl::Status write_no_val;
  RunMosaicJson({"--map=B0", "--write", "--allow-lyra-layout-writes"}, &rom,
                &write_no_val);
  EXPECT_TRUE(absl::IsInvalidArgument(write_no_val)) << write_no_val;
  EXPECT_EQ(rom.vector(), before);
}

TEST(OverworldSetMosaicCommandTest,
     WriteInPlaceCreatesBackupAndVerifiesColdReadback) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto rom_path = test::UniqueTempPath("mosaic_inplace", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    const auto dir = rom_path.parent_path();
    const auto stem = rom_path.filename().string();
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (entry.path().filename().string().rfind(stem, 0) == 0) {
        std::filesystem::remove(entry.path(), ec);
      }
    }
  });
  test::native_overworld::WriteBytes(rom_path, rom.vector());
  ASSERT_TRUE(rom.LoadFromFile(rom_path.string()).ok());
  rom.EnableExperimentalPageTile16();

  absl::Status status;
  const auto json = RunMosaicJson(
      {"--map=10", "--value=0A", "--allow-lyra-layout-writes", "--write"}, &rom,
      &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Mosaic Write"];
  EXPECT_EQ(body["status"], "written");
  EXPECT_EQ(body["verified_reload"], true);
  EXPECT_EQ(body["backup_required"], true);
  EXPECT_EQ(body["after"], "0x0A");
  EXPECT_EQ(body["pool_after"], "0x0A");
  EXPECT_EQ(body["directions"]["up"], true);
  EXPECT_EQ(body["directions"]["down"], false);
  EXPECT_EQ(body["directions"]["left"], true);
  EXPECT_EQ(body["directions"]["right"], false);

  // Verify at least one timestamped backup file was created alongside the ROM.
  int backup_count = 0;
  std::error_code ec;
  const auto stem = rom_path.filename().string();
  for (const auto& entry :
       std::filesystem::directory_iterator(rom_path.parent_path(), ec)) {
    const auto name = entry.path().filename().string();
    if (name.rfind(stem + "_backup_", 0) == 0) {
      ++backup_count;
    }
  }
  EXPECT_GE(backup_count, 1);

  Rom cold;
  ASSERT_TRUE(cold.LoadFromFile(rom_path.string()).ok());
  cold.EnableExperimentalPageTile16();
  EXPECT_EQ(cold.InspectLyraLayout().presence, rom::LyraLayoutPresence::kValid);
  EXPECT_EQ(cold.data()[fixture.Entry(3).pc_address + 0x10], 0x0A);
  EXPECT_EQ(cold.data()[0x140200 + 0x10], 0x0A);
}

TEST(OverworldSetMosaicCommandTest,
     InspectAndWriteZSCustomV3WithoutLyraDescriptor) {
  std::vector<uint8_t> bytes(0x200000, 0x00);
  bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
  bytes[zelda3::OverworldCustomMosaicEnabled] = 0x00;
  bytes[zelda3::OverworldCustomMosaicArray + 0x10] = 0x05;
  const auto rom_path = test::UniqueTempPath("mosaic_zsv3", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    const auto dir = rom_path.parent_path();
    const auto stem = rom_path.filename().string();
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (entry.path().filename().string().rfind(stem, 0) == 0) {
        std::filesystem::remove(entry.path(), ec);
      }
    }
  });
  test::native_overworld::WriteBytes(rom_path, bytes);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path.string()).ok());

  absl::Status inspect_status;
  const auto inspect_json = RunMosaicJson({"--map=10"}, &rom, &inspect_status);
  ASSERT_TRUE(inspect_status.ok()) << inspect_status << "\n"
                                   << inspect_json.dump();
  const auto& ibody = inspect_json["Overworld Mosaic Write"];
  EXPECT_EQ(ibody["status"], "inspect");
  EXPECT_EQ(ibody["storage_mode"], "zscustom_v3");
  EXPECT_EQ(ibody["before"], "0x05");
  EXPECT_EQ(ibody["mosaic_enabled_before"], "0x00");
  EXPECT_EQ(ibody["directions"]["down"], true);
  EXPECT_EQ(ibody["directions"]["right"], true);

  absl::Status write_status;
  const auto write_json =
      RunMosaicJson({"--map=10", "--value=0C", "--write"}, &rom, &write_status);
  ASSERT_TRUE(write_status.ok()) << write_status << "\n" << write_json.dump();
  const auto& wbody = write_json["Overworld Mosaic Write"];
  EXPECT_EQ(wbody["status"], "written");
  EXPECT_EQ(wbody["storage_mode"], "zscustom_v3");
  EXPECT_EQ(wbody["after"], "0x0C");
  EXPECT_EQ(wbody["mosaic_enabled_after"], "0x01");
  EXPECT_EQ(wbody["verified_reload"], true);
  EXPECT_EQ(wbody["backup_required"], true);

  Rom cold;
  ASSERT_TRUE(cold.LoadFromFile(rom_path.string()).ok());
  EXPECT_EQ(cold.data()[zelda3::OverworldCustomMosaicArray + 0x10], 0x0C);
  EXPECT_EQ(cold.data()[zelda3::OverworldCustomMosaicEnabled], 0x01);
}

TEST(OverworldSetMosaicCommandTest,
     InvalidOutputOptionRefusesWithoutTouchingInput) {
  std::vector<uint8_t> bytes(0x200000, 0x00);
  bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
  bytes[zelda3::OverworldCustomMosaicEnabled] = 0x00;
  bytes[zelda3::OverworldCustomMosaicArray + 0x10] = 0x05;
  const auto rom_path = test::UniqueTempPath("mosaic_bad_out", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    const auto dir = rom_path.parent_path();
    const auto stem = rom_path.filename().string();
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (entry.path().filename().string().rfind(stem, 0) == 0) {
        std::filesystem::remove(entry.path(), ec);
      }
    }
  });
  test::native_overworld::WriteBytes(rom_path, bytes);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path.string()).ok());

  const std::vector<std::vector<std::string>> bad_invocations = {
      {"--map=10", "--value=0C", "--output=", "--write"},
      {"--map=10", "--value=0C", "--output=   ", "--write"},
      {"--map=10", "--value=0C", "--output", "--write"},
  };
  for (const auto& args : bad_invocations) {
    absl::Status status;
    RunMosaicJson(args, &rom, &status);
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("--output"));
  }
  // Invoke the handler directly so --output is genuinely the final argument
  // (RunMosaicJson appends --format=json after the caller's args).
  {
    handlers::OverworldSetMosaicCommandHandler handler;
    std::string raw_out;
    const absl::Status status = handler.Run(
        {"--format=json", "--map=10", "--value=0C", "--write", "--output"},
        &rom, &raw_out);
    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("--output"));
  }

  std::ifstream disk_in(rom_path, std::ios::binary);
  const std::vector<uint8_t> disk_bytes(
      (std::istreambuf_iterator<char>(disk_in)),
      std::istreambuf_iterator<char>());
  EXPECT_EQ(disk_bytes, bytes);
}

TEST(OverworldSetMosaicCommandTest,
     WriteOutputPreservesCopierHeaderAndNeighborMaps) {
  std::vector<uint8_t> header(512, 0x00);
  header[0] = 0x5A;
  header[1] = 0x33;
  header[511] = 0xA5;

  std::vector<uint8_t> body(0x200000, 0x00);
  body[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
  body[zelda3::OverworldCustomMosaicEnabled] = 0x00;
  body[zelda3::OverworldCustomMosaicArray + 0x10] = 0x05;
  body[zelda3::OverworldCustomMosaicArray + 0x11] = 0x07;

  std::vector<uint8_t> headered_input;
  headered_input.reserve(header.size() + body.size());
  headered_input.insert(headered_input.end(), header.begin(), header.end());
  headered_input.insert(headered_input.end(), body.begin(), body.end());

  const auto in_path = test::UniqueTempPath("mosaic_hdr_in", ".smc");
  const auto out_path = test::UniqueTempPath("mosaic_hdr_out", ".smc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(in_path, ec);
    std::filesystem::remove(out_path, ec);
  });
  test::native_overworld::WriteBytes(in_path, headered_input);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(in_path.string()).ok());
  ASSERT_TRUE(rom.has_copier_header());
  ASSERT_EQ(rom.copier_header(), header);

  absl::Status write_status;
  const auto write_json = RunMosaicJson(
      {"--map=10", "--value=0C", "--output=" + out_path.string(), "--write"},
      &rom, &write_status);
  ASSERT_TRUE(write_status.ok()) << write_status << "\n" << write_json.dump();
  EXPECT_EQ(write_json["Overworld Mosaic Write"]["verified_reload"], true);

  std::ifstream out_in(out_path, std::ios::binary);
  const std::vector<uint8_t> out_bytes((std::istreambuf_iterator<char>(out_in)),
                                       std::istreambuf_iterator<char>());
  ASSERT_EQ(out_bytes.size(), header.size() + body.size());
  EXPECT_TRUE(std::equal(header.begin(), header.end(), out_bytes.begin()));

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(out_path.string()).ok());
  EXPECT_TRUE(reopened.has_copier_header());
  EXPECT_EQ(reopened.copier_header(), header);
  EXPECT_EQ(reopened.data()[zelda3::OverworldCustomMosaicArray + 0x10], 0x0C);
  EXPECT_EQ(reopened.data()[zelda3::OverworldCustomMosaicArray + 0x11], 0x07);
  EXPECT_EQ(reopened.data()[zelda3::OverworldCustomMosaicEnabled], 0x01);

  // Original input file must remain untouched.
  std::ifstream orig_in(in_path, std::ios::binary);
  const std::vector<uint8_t> orig_bytes(
      (std::istreambuf_iterator<char>(orig_in)),
      std::istreambuf_iterator<char>());
  EXPECT_EQ(orig_bytes, headered_input);
}

nlohmann::json RunGfxSlotJson(const std::vector<std::string>& args, Rom* rom,
                              absl::Status* status) {
  handlers::OverworldSetGfxSlotCommandHandler handler;
  std::string output;
  auto all = args;
  all.push_back("--format=json");
  *status = handler.Run(all, rom, &output);
  auto json = nlohmann::json::parse(output, nullptr, false);
  return json;
}

std::vector<uint8_t> ReadAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
}

constexpr size_t kGfxPoolPc = 0x140480;
constexpr size_t kDescriptorBegin = 0x147000;
constexpr size_t kDescriptorEnd = 0x147000 + 1024;

// Map $22 slot 5: directory entry 6 and the legacy pool row both get the
// sheet; the pool's other bytes (slot 4 differs on purpose) stay; only the two
// slot bytes and descriptor CRC fields change; CRCs stay valid.
TEST(OverworldSetGfxSlotCommandTest, WriteMainMapSetsBothTablesOnlySlot) {
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  fixture.AddPageTile16();
  const size_t dir_row = fixture.Entry(6).pc_address + 0x22 * 8;
  const size_t pool_row = kGfxPoolPc + 0x22 * 8;
  fixture.bytes[dir_row + 4] = 0x64;
  fixture.bytes[dir_row + 5] = 0x2E;
  fixture.Seal();
  fixture.bytes[pool_row + 4] = 0xF6;
  fixture.bytes[pool_row + 5] = 0x2E;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto before = rom.vector();
  const auto out = test::UniqueTempPath("gfx_slot_main", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });
  absl::Status status;
  const auto json = RunGfxSlotJson(
      {"--map=22", "--slot=5", "--sheet=54", "--output=" + out.string(),
       "--allow-lyra-layout-writes", "--write"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Gfx Slot Write"];
  EXPECT_EQ(body["status"], "written");
  EXPECT_EQ(body["before"], "0x2E");
  EXPECT_EQ(body["after"], "0x54");
  EXPECT_EQ(body["pool_slot"], true);
  EXPECT_EQ(body["pool_before"], "0x2E");
  EXPECT_EQ(body["pool_after"], "0x54");
  EXPECT_EQ(body["game_reads_pc"], absl::StrFormat("0x%06X", pool_row + 5));
  EXPECT_EQ(rom.vector(), before);

  const auto written = ReadAll(out);
  ASSERT_EQ(written.size(), before.size());
  EXPECT_EQ(written[dir_row + 5], 0x54);
  EXPECT_EQ(written[pool_row + 5], 0x54);
  EXPECT_EQ(written[dir_row + 4], 0x64);
  EXPECT_EQ(written[pool_row + 4], 0xF6);
  int outside_descriptor = 0;
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (written[pc] == before[pc])
      continue;
    if (pc >= kDescriptorBegin && pc < kDescriptorEnd)
      continue;
    ++outside_descriptor;
    EXPECT_TRUE(pc == dir_row + 5 || pc == pool_row + 5)
        << absl::StrFormat("unexpected change at 0x%06X", pc);
  }
  EXPECT_EQ(outside_descriptor, 2);
  const auto sealed = rom::InspectLyraLayout(written.data(), written.size());
  ASSERT_EQ(sealed.presence, rom::LyraLayoutPresence::kValid) << sealed.error;
  EXPECT_FALSE(sealed.has_stale_crcs());
}

// Tail maps $A0-$BF have no legacy pool row; the pool range stays untouched.
TEST(OverworldSetGfxSlotCommandTest, WriteTailMapTouchesDirectoryOnly) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto before = rom.vector();
  const size_t dir_at = fixture.Entry(6).pc_address + 0xB0 * 8 + 2;
  const auto out = test::UniqueTempPath("gfx_slot_tail", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });
  absl::Status status;
  const auto json = RunGfxSlotJson(
      {"--map=B0", "--slot=2", "--sheet=0x41", "--output=" + out.string(),
       "--allow-lyra-layout-writes", "--write"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Gfx Slot Write"];
  EXPECT_EQ(body["pool_slot"], false);
  EXPECT_FALSE(body.contains("pool_pc"));
  const auto written = ReadAll(out);
  ASSERT_EQ(written.size(), before.size());
  EXPECT_EQ(written[dir_at], 0x41);
  for (size_t pc = kGfxPoolPc; pc < kGfxPoolPc + 160 * 8; ++pc) {
    EXPECT_EQ(written[pc], before[pc]) << "pool altered at " << pc;
  }
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (written[pc] == before[pc] || pc == dir_at ||
        (pc >= kDescriptorBegin && pc < kDescriptorEnd))
      continue;
    ADD_FAILURE() << absl::StrFormat("unexpected change at 0x%06X", pc);
  }
  EXPECT_FALSE(
      rom::InspectLyraLayout(written.data(), written.size()).has_stale_crcs());
}

TEST(OverworldSetGfxSlotCommandTest, DryRunReportsAndWritesNothing) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto before = rom.vector();
  const auto out = test::UniqueTempPath("gfx_slot_dry", ".sfc");
  absl::Status status;
  const auto json =
      RunGfxSlotJson({"--map=22", "--slot=5", "--sheet=54",
                      "--output=" + out.string(), "--allow-lyra-layout-writes"},
                     &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Gfx Slot Write"];
  EXPECT_EQ(body["status"], "dry-run");
  EXPECT_EQ(body["write"], false);
  EXPECT_EQ(body["after"], "0x54");
  EXPECT_EQ(rom.vector(), before);
  std::error_code ec;
  EXPECT_FALSE(std::filesystem::exists(out, ec));
}

TEST(OverworldSetGfxSlotCommandTest, RefusesOutOfRangeInput) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto before = rom.vector();
  const auto out = test::UniqueTempPath("gfx_slot_bad", ".sfc");
  const std::vector<std::vector<std::string>> bad = {
      {"--map=22", "--slot=8", "--sheet=54"},
      {"--map=22", "--slot=-1", "--sheet=54"},
      {"--map=22", "--slot=x", "--sheet=54"},
      {"--map=C0", "--slot=5", "--sheet=54"},
      {"--map=22", "--slot=5", "--sheet=100"},
  };
  for (auto args : bad) {
    args.push_back("--output=" + out.string());
    args.push_back("--allow-lyra-layout-writes");
    args.push_back("--write");
    absl::Status status;
    RunGfxSlotJson(args, &rom, &status);
    EXPECT_TRUE(absl::IsInvalidArgument(status))
        << absl::StrJoin(args, " ") << " -> " << status;
  }
  EXPECT_EQ(rom.vector(), before);
  std::error_code ec;
  EXPECT_FALSE(std::filesystem::exists(out, ec));
}

TEST_F(OverworldTileRomTest, DefineAutoAllocatesTheIdsRefsFreeReports) {
  handlers::OverworldTile16RefsCommandHandler refs;
  auto free_json = RunJson(refs, {"--free"}, &rom_);
  auto& free_report = free_json.contains("Overworld Tile16 References")
                          ? free_json["Overworld Tile16 References"]
                          : free_json;
  ASSERT_GE(free_report["free"].size(), 3u) << free_report.dump();
  const int first = HexField(free_report["free"][0]);
  const int second = HexField(free_report["free"][1]);
  const int third = HexField(free_report["free"][2]);

  // An explicit id equal to the lowest free id is skipped by allocation.
  const std::string defs =
      absl::StrFormat(R"([{"id":"auto","quads":["0001","0002","0003","0004"]},)"
                      R"({"id":"%03X","quads":["0005","0006","0007","0008"]},)"
                      R"({"id":"auto","quads":["0009","000A","000B","000C"]}])",
                      first);
  handlers::OverworldTile16DefineCommandHandler define;
  const auto memory_before = rom_.vector();
  auto json = RunJson(define, {"--defs=" + defs}, &rom_);
  auto& report = json.contains("Tile16 Define") ? json["Tile16 Define"] : json;
  EXPECT_EQ(report["mode"], "dry-run");
  EXPECT_EQ(report["auto_count"], 2);
  ASSERT_EQ(report["tiles"].size(), 3u) << report.dump();
  EXPECT_EQ(HexField(report["tiles"][0]["tile16"]), second);
  EXPECT_EQ(report["tiles"][0]["allocated"], true);
  EXPECT_EQ(HexField(report["tiles"][1]["tile16"]), first);
  EXPECT_EQ(HexField(report["tiles"][2]["tile16"]), third);
  EXPECT_EQ(rom_.vector(), memory_before);
}

nlohmann::json RunAreaPaletteJson(const std::vector<std::string>& args,
                                  Rom* rom, absl::Status* status) {
  handlers::OverworldSetAreaPaletteCommandHandler handler;
  std::string output;
  auto all = args;
  all.push_back("--format=json");
  *status = handler.Run(all, rom, &output);
  return nlohmann::json::parse(output, nullptr, false);
}

nlohmann::json RunPaletteGroupJson(const std::vector<std::string>& args,
                                   Rom* rom, absl::Status* status) {
  handlers::OverworldSetPaletteGroupCommandHandler handler;
  std::string output;
  auto all = args;
  all.push_back("--format=json");
  *status = handler.Run(all, rom, &output);
  return nlohmann::json::parse(output, nullptr, false);
}

void SeedEmptyDungeonPaletteOwnership(std::vector<uint8_t>* bytes) {
  // Put 296 room header pointers at SNES $04:8000 (PC 0x20000), all pointing
  // to a 14-byte header at SNES $04:8400 (PC 0x20400) with pal_set = 0x00.
  (*bytes)[0xB5DD] = 0x00;
  (*bytes)[0xB5DE] = 0x80;
  (*bytes)[0xB5DF] = 0x04;
  (*bytes)[0xB5E7] = 0x04;
  for (int room = 0; room < 296; ++room) {
    (*bytes)[0x20000 + room * 2] = 0x00;
    (*bytes)[0x20000 + room * 2 + 1] = 0x84;
  }
  std::fill(bytes->begin() + 0x20400, bytes->begin() + 0x2040E, 0x00);
}

TEST(OverworldSetAreaPaletteCommandTest, WriteLyraMainMapSetsDirAndMirror) {
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  fixture.AddPageTile16();
  const size_t dir_at = fixture.Entry(31).pc_address + 0x52;
  const size_t legacy_at = zelda3::kOverworldPalettesScreenToSetNew + 0x52;
  fixture.bytes[dir_at] = 0x10;
  fixture.Seal();
  fixture.bytes[legacy_at] = 0x10;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto before = rom.vector();
  const auto out = test::UniqueTempPath("ow_area_pal_main", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });

  absl::Status status;
  const auto json = RunAreaPaletteJson(
      {"--map=52", "--palette=1E", "--output=" + out.string(),
       "--allow-lyra-layout-writes", "--write"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Area Palette Write"];
  EXPECT_EQ(body["status"], "written");
  EXPECT_EQ(body["storage_mode"], "lyra_native");
  EXPECT_EQ(body["before"], "0x10");
  EXPECT_EQ(body["after"], "0x1E");
  EXPECT_EQ(body["legacy_mirror"], true);
  EXPECT_EQ(body["legacy_after"], "0x1E");
  EXPECT_EQ(rom.vector(), before);

  const auto written = ReadAll(out);
  ASSERT_EQ(written.size(), before.size());
  EXPECT_EQ(written[dir_at], 0x1E);
  EXPECT_EQ(written[legacy_at], 0x1E);
  const auto sealed = rom::InspectLyraLayout(written.data(), written.size());
  ASSERT_EQ(sealed.presence, rom::LyraLayoutPresence::kValid) << sealed.error;
  EXPECT_FALSE(sealed.has_stale_crcs());
}

TEST(OverworldSetAreaPaletteCommandTest, WriteLyraTailMapTouchesDirOnly) {
  test::native_overworld::NativeDirectoryFixture fixture;
  Rom rom = LoadRevision5MosaicRom(&fixture);
  const auto before = rom.vector();
  const size_t dir_at = fixture.Entry(31).pc_address + 0xB0;
  const auto out = test::UniqueTempPath("ow_area_pal_tail", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });

  absl::Status status;
  const auto json = RunAreaPaletteJson(
      {"--map=B0", "--palette=0x15", "--output=" + out.string(),
       "--allow-lyra-layout-writes", "--write"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Area Palette Write"];
  EXPECT_EQ(body["legacy_mirror"], false);
  const auto written = ReadAll(out);
  ASSERT_EQ(written.size(), before.size());
  EXPECT_EQ(written[dir_at], 0x15);
  EXPECT_FALSE(
      rom::InspectLyraLayout(written.data(), written.size()).has_stale_crcs());
}

TEST(OverworldSetAreaPaletteCommandTest, WriteZSCustomV3AndVanillaPaths) {
  // ZSCustomOverworld v3 (non-Lyra): writes 0x4C635 + map and 0x140160 + map.
  std::vector<uint8_t> v3_bytes(0x200000, 0x00);
  v3_bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
  v3_bytes[zelda3::OverworldCustomMainPaletteEnabled] = 0x01;
  v3_bytes[zelda3::kOverworldPalettesScreenToSetNew + 0x52] = 0x10;
  v3_bytes[zelda3::OverworldCustomMainPaletteArray + 0x52] = 0x01;
  Rom v3_rom;
  ASSERT_TRUE(v3_rom.LoadFromData(v3_bytes).ok());
  const auto v3_out = test::UniqueTempPath("ow_area_pal_v3", ".sfc");
  auto v3_cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(v3_out, ec);
  });
  absl::Status status;
  const auto v3_json =
      RunAreaPaletteJson({"--map=0x52", "--palette=0x1E", "--main=0x02",
                          "--output=" + v3_out.string(), "--write"},
                         &v3_rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << v3_json.dump();
  const auto& v3_body = v3_json["Overworld Area Palette Write"];
  EXPECT_EQ(v3_body["storage_mode"], "zscustom_v3");
  EXPECT_EQ(v3_body["changed_byte_count"], 2);
  const auto v3_written = ReadAll(v3_out);
  ASSERT_EQ(v3_written.size(), v3_bytes.size());
  EXPECT_EQ(v3_written[zelda3::kOverworldPalettesScreenToSetNew + 0x52], 0x1E);
  EXPECT_EQ(v3_written[zelda3::OverworldCustomMainPaletteArray + 0x52], 0x02);

  // Vanilla (non-Lyra): writes 0x7D1C + map; refuses maps >= 0x80. The stock
  // 1 MiB ROM ends before the ZSCustomOverworld version byte; an expanded but
  // unpatched ROM holds 0xFF there.
  for (const size_t rom_size : {size_t{0x100000}, size_t{0x200000}}) {
    SCOPED_TRACE(rom_size);
    std::vector<uint8_t> vanilla_bytes(rom_size, 0x00);
    if (zelda3::OverworldCustomASMHasBeenApplied < vanilla_bytes.size()) {
      vanilla_bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0xFF;
    }
    vanilla_bytes[zelda3::kOverworldMapPaletteIds + 0x12] = 0x04;
    Rom vanilla_rom;
    ASSERT_TRUE(vanilla_rom.LoadFromData(vanilla_bytes).ok());
    const auto van_out = test::UniqueTempPath("ow_area_pal_van", ".sfc");
    auto van_cleanup = absl::MakeCleanup([&] {
      std::error_code ec;
      std::filesystem::remove(van_out, ec);
    });
    const auto van_json =
        RunAreaPaletteJson({"--map=0x12", "--palette=0x07",
                            "--output=" + van_out.string(), "--write"},
                           &vanilla_rom, &status);
    ASSERT_TRUE(status.ok()) << status << "\n" << van_json.dump();
    EXPECT_EQ(van_json["Overworld Area Palette Write"]["storage_mode"],
              "vanilla");
    // Exactly one byte of the written ROM differs.
    const auto van_written = ReadAll(van_out);
    ASSERT_EQ(van_written.size(), vanilla_bytes.size());
    EXPECT_EQ(van_written[zelda3::kOverworldMapPaletteIds + 0x12], 0x07);
    auto expected = vanilla_bytes;
    expected[zelda3::kOverworldMapPaletteIds + 0x12] = 0x07;
    EXPECT_TRUE(van_written == expected);

    RunAreaPaletteJson({"--map=0x80", "--palette=0x07", "--dry-run"},
                       &vanilla_rom, &status);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  }
}

TEST(OverworldSetPaletteGroupCommandTest, WriteLyraLegacyGroupFixesAux2) {
  test::native_overworld::NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  fixture.AddPageTile16();
  SeedEmptyDungeonPaletteOwnership(&fixture.bytes);
  constexpr size_t kRowPc = 0x75504 + 0x10 * 4;
  fixture.bytes[kRowPc + 0] = 0x10;
  fixture.bytes[kRowPc + 1] = 0xFF;
  fixture.bytes[kRowPc + 2] = 0x06;
  fixture.bytes[kRowPc + 3] = 0xFF;
  fixture.Seal();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto before = rom.vector();
  const auto out = test::UniqueTempPath("ow_pal_group_lyra", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });

  // Dry-run first (no --output needed)
  absl::Status status;
  const auto dry =
      RunPaletteGroupJson({"--group=0x10", "--aux2=0x0F",
                           "--allow-lyra-layout-writes", "--dry-run"},
                          &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << dry.dump();
  EXPECT_EQ(dry["Overworld Palette Group Write"]["status"], "dry-run");
  EXPECT_EQ(dry["Overworld Palette Group Write"]["aux2_before"], "0xFF");
  EXPECT_EQ(dry["Overworld Palette Group Write"]["aux2_after"], "0x0F");
  EXPECT_EQ(rom.vector(), before);

  // Write
  const auto json = RunPaletteGroupJson(
      {"--group=0x10", "--aux2=0x0F", "--output=" + out.string(),
       "--allow-lyra-layout-writes", "--write"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Palette Group Write"];
  EXPECT_EQ(body["status"], "written");
  EXPECT_EQ(body["storage_mode"], "lyra_native");
  EXPECT_EQ(body["changed_byte_count"], 1);
  EXPECT_EQ(body["row_before"], "10 FF 06 FF");
  EXPECT_EQ(body["row_after"], "10 0F 06 FF");

  const auto written = ReadAll(out);
  ASSERT_EQ(written.size(), before.size());
  EXPECT_EQ(written[kRowPc + 0], 0x10);
  EXPECT_EQ(written[kRowPc + 1], 0x0F);
  EXPECT_EQ(written[kRowPc + 2], 0x06);
  EXPECT_EQ(written[kRowPc + 3], 0xFF);
  int diffs = 0;
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (written[pc] != before[pc]) {
      ++diffs;
      EXPECT_EQ(pc, kRowPc + 1);
    }
  }
  EXPECT_EQ(diffs, 1);
}

TEST(OverworldSetPaletteGroupCommandTest, ExtendedLayoutBoundsAndRejections) {
  std::vector<uint8_t> bytes(0x400000, 0x00);
  bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  const auto saved = core::RomSettings::Get().address_overrides();
  auto restore = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(saved); });

  core::RomAddressOverrides overrides;
  overrides.addresses[core::RomAddressKey::kOverworldAuxPaletteExtensionPc] =
      0x22F900;
  overrides.addresses[core::RomAddressKey::kOverworldAuxPaletteExtensionCount] =
      0x20;
  overrides.addresses[core::RomAddressKey::kOverworldAuxPaletteExtensionAbi] =
      1;
  overrides.addresses[core::RomAddressKey::kOverworldPaletteSetExtensionPc] =
      0x22FF20;
  overrides.addresses[core::RomAddressKey::kOverworldPaletteSetExtensionCount] =
      0x38;
  overrides.addresses[core::RomAddressKey::kOverworldPaletteSetExtensionAbi] =
      1;
  core::RomSettings::Get().SetAddressOverrides(overrides);

  const auto out = test::UniqueTempPath("ow_pal_group_ext", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });

  // Group 0x20 (extended), aux1=0x25 (extended aux), anim=0x06
  absl::Status status;
  const auto json = RunPaletteGroupJson(
      {"--group=0x20", "--aux1=0x25", "--aux2=0x0F", "--anim=0x06",
       "--output=" + out.string(), "--write"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Palette Group Write"];
  EXPECT_EQ(body["extended_group"], true);
  EXPECT_EQ(body["row_pc"], "0x22FF24");
  const auto written = ReadAll(out);
  EXPECT_EQ(written[0x22FF24 + 0], 0x25);
  EXPECT_EQ(written[0x22FF24 + 1], 0x0F);
  EXPECT_EQ(written[0x22FF24 + 2], 0x06);

  // Reject --main on palette-group, out-of-range aux, out-of-range group
  RunPaletteGroupJson({"--group=0x10", "--main=0x01", "--dry-run"}, &rom,
                      &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  RunPaletteGroupJson({"--group=0x10", "--aux2=0x34", "--dry-run"}, &rom,
                      &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  RunPaletteGroupJson({"--group=0x57", "--aux2=0x0F", "--dry-run"}, &rom,
                      &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
}

nlohmann::json RunPaletteColorJson(const std::vector<std::string>& args,
                                   Rom* rom, absl::Status* status) {
  handlers::OverworldSetPaletteColorCommandHandler handler;
  std::string output;
  auto all = args;
  all.push_back("--format=json");
  *status = handler.Run(all, rom, &output);
  return nlohmann::json::parse(output, nullptr, false);
}

TEST(OverworldSetPaletteColorCommandTest, CopyExtendedAuxRecordAndOverride) {
  const auto HexField = [](const nlohmann::json& value) {
    return static_cast<uint32_t>(
        std::stoul(value.get<std::string>(), nullptr, 16));
  };
  std::vector<uint8_t> bytes(0x400000, 0x00);
  bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;

  const auto saved = core::RomSettings::Get().address_overrides();
  auto restore = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(saved); });
  core::RomAddressOverrides overrides;
  overrides.addresses[core::RomAddressKey::kOverworldAuxPaletteExtensionPc] =
      0x22F900;
  overrides.addresses[core::RomAddressKey::kOverworldAuxPaletteExtensionCount] =
      0x20;
  overrides.addresses[core::RomAddressKey::kOverworldAuxPaletteExtensionAbi] =
      1;
  overrides.addresses[core::RomAddressKey::kOverworldPaletteSetExtensionPc] =
      0x22FF20;
  overrides.addresses[core::RomAddressKey::kOverworldPaletteSetExtensionCount] =
      0x38;
  overrides.addresses[core::RomAddressKey::kOverworldPaletteSetExtensionAbi] =
      1;
  core::RomSettings::Get().SetAddressOverrides(overrides);

  // Locate the extended source (0x25) and target (0x31) aux records.
  absl::Status status;
  {
    Rom probe;
    ASSERT_TRUE(probe.LoadFromData(bytes).ok());
    const auto src = RunPaletteColorJson(
        {"--family=aux", "--palette=0x25", "--index=0", "--color=000000"},
        &probe, &status);
    ASSERT_TRUE(status.ok()) << status << "\n" << src.dump();
    const uint32_t src_pc =
        HexField(src["Overworld Palette Color Write"]["record_pc"]);
    ASSERT_EQ(src["Overworld Palette Color Write"]["color_count"], 21);
    for (int i = 0; i < 21; ++i) {
      bytes[src_pc + i * 2] = static_cast<uint8_t>(i + 1);
      bytes[src_pc + i * 2 + 1] = 0x01;
    }
  }
  // Extended palette-set row 0x20 selects aux 0x31 in its aux2 slot.
  bytes[0x22FF24 + 1] = 0x31;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  const auto out = test::UniqueTempPath("ow_pal_color_ext", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });
  const auto json = RunPaletteColorJson(
      {"--family=aux", "--palette=0x31", "--copy-from=0x25",
       "--colors=7=9C6339", "--output=" + out.string(), "--write"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& body = json["Overworld Palette Color Write"];
  EXPECT_EQ(body["status"], "written");
  EXPECT_EQ(body["changed_byte_count"], 42);
  ASSERT_EQ(body["selecting_palette_sets"].size(), 1u);
  EXPECT_EQ(body["selecting_palette_sets"][0], "0x20");
  const uint32_t dst_pc = HexField(body["record_pc"]);
  EXPECT_GE(dst_pc, 0x22F900u);

  const auto written = ReadAll(out);
  ASSERT_EQ(written.size(), bytes.size());
  for (int i = 0; i < 21; ++i) {
    const uint16_t value = static_cast<uint16_t>(
        written[dst_pc + i * 2] | (written[dst_pc + i * 2 + 1] << 8));
    // 9C6339 -> BGR555 (7 << 10) | (12 << 5) | 19.
    EXPECT_EQ(value, i == 7 ? 0x1D93 : 0x0100 + i + 1) << "color " << i;
  }
  EXPECT_EQ(body["consumer_scan"], "palette_set_rows");
  EXPECT_EQ(body["readback_ok"], true);
  ASSERT_EQ(body["readback_colors"].size(), 21u);
  EXPECT_EQ(body["readback_colors"], body["colors_after"]);
  EXPECT_EQ(body["input_sha256"],
            core::ComputeSourceArtifactSha256(std::string_view(
                reinterpret_cast<const char*>(bytes.data()), bytes.size())));
  EXPECT_EQ(
      body["output_sha256"],
      core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(written.data()), written.size())));
  EXPECT_NE(body["input_sha256"], body["output_sha256"]);
  for (size_t pc = 0; pc < bytes.size(); ++pc) {
    if (pc < dst_pc || pc >= dst_pc + 42) {
      ASSERT_EQ(written[pc], bytes[pc]) << "unowned byte at " << pc;
    }
  }

  // Guards: stale expectation, bad index, bad record, bad family.
  RunPaletteColorJson({"--family=aux", "--palette=0x25", "--index=0",
                       "--color=FFFFFF", "--expect-color=FFFFFF"},
                      &rom, &status);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  RunPaletteColorJson(
      {"--family=aux", "--palette=0x31", "--index=21", "--color=FFFFFF"}, &rom,
      &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  RunPaletteColorJson(
      {"--family=aux", "--palette=0x34", "--index=0", "--color=FFFFFF"}, &rom,
      &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  RunPaletteColorJson(
      {"--family=sky", "--palette=0x01", "--index=0", "--color=FFFFFF"}, &rom,
      &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
  RunPaletteColorJson({"--family=aux", "--palette=0x31"}, &rom, &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
}

TEST(OverworldSetPaletteColorCommandTest,
     MainFamilyDryRunReportsUncomputedConsumersAndShaGuardRefuses) {
  std::vector<uint8_t> bytes(0x200000, 0x00);
  bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  const std::string input_sha256 =
      core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(bytes.data()), bytes.size()));
  const auto out = test::UniqueTempPath("ow_pal_color_main", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });

  // Dry run: reports the plan and both hashes, writes no file, keeps memory.
  absl::Status status;
  const auto dry = RunPaletteColorJson(
      {"--family=main", "--palette=0x01", "--colors=3=FF0000",
       "--output=" + out.string(), "--expect-sha256=" + input_sha256},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << dry.dump();
  const auto& body = dry["Overworld Palette Color Write"];
  EXPECT_EQ(body["status"], "dry-run");
  // Color 3 goes 0x0000 -> 0x001F: only the low byte changes.
  EXPECT_EQ(body["changed_byte_count"], 1);
  EXPECT_EQ(body["consumer_scan"], "not_computed");
  EXPECT_FALSE(body.contains("selecting_palette_sets"));
  EXPECT_FALSE(body.contains("readback_colors"));
  EXPECT_EQ(body["input_sha256"], input_sha256);
  EXPECT_NE(body["output_sha256"], input_sha256);
  EXPECT_FALSE(std::filesystem::exists(out));
  EXPECT_EQ(rom.vector(), bytes);

  // Stale input: a mismatched --expect-sha256 refuses in every mode and
  // leaves no output behind, even with --write.
  const std::string stale(64, '0');
  for (const std::vector<std::string>& mode :
       {std::vector<std::string>{"--colors=3=FF0000"},
        std::vector<std::string>{"--copy-from=0x02"},
        std::vector<std::string>{"--index=3", "--color=FF0000"}}) {
    auto args = mode;
    args.insert(args.begin(), {"--family=main", "--palette=0x01"});
    args.push_back("--output=" + out.string());
    args.push_back("--write");
    args.push_back("--expect-sha256=" + stale);
    RunPaletteColorJson(args, &rom, &status);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_FALSE(std::filesystem::exists(out));
  }

  // Matching (upper-case) hash writes and reads back the main record.
  const auto json = RunPaletteColorJson(
      {"--family=main", "--palette=0x01", "--index=3", "--color=FF0000",
       "--output=" + out.string(), "--write",
       "--expect-sha256=" + absl::AsciiStrToUpper(input_sha256)},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << json.dump();
  const auto& written_body = json["Overworld Palette Color Write"];
  EXPECT_EQ(written_body["status"], "written");
  EXPECT_EQ(written_body["readback_ok"], true);
  EXPECT_EQ(written_body["readback_colors"][3], "#FF0000");
  EXPECT_EQ(written_body["consumer_scan"], "not_computed");
  const auto written = ReadAll(out);
  ASSERT_EQ(written.size(), bytes.size());
  EXPECT_EQ(
      written_body["output_sha256"],
      core::ComputeSourceArtifactSha256(std::string_view(
          reinterpret_cast<const char*>(written.data()), written.size())));
}

nlohmann::json RunAreaPropertiesJson(const std::vector<std::string>& args,
                                     Rom* rom, absl::Status* status) {
  handlers::OverworldSetAreaPropertiesCommandHandler handler;
  std::string output;
  auto all = args;
  all.push_back("--format=json");
  *status = handler.Run(all, rom, &output);
  return nlohmann::json::parse(output, nullptr, false);
}

TEST(OverworldSetAreaPropertiesCommandTest, ValidationErrors) {
  std::vector<uint8_t> bytes(0x200000, 0x00);
  bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  absl::Status status;
  // Missing --map/--screen
  RunAreaPropertiesJson({"--area-palette=0x1B"}, &rom, &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;

  // Missing any property flag
  RunAreaPropertiesJson({"--map=0x04"}, &rom, &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;

  // Conflicting --map and --screen
  RunAreaPropertiesJson({"--map=0x04", "--screen=0x05", "--area-palette=0x1B"},
                        &rom, &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;

  // BGR555 overflow (> 0x7FFF)
  RunAreaPropertiesJson({"--map=0x04", "--area-specific-bg-color=0x8000"}, &rom,
                        &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;

  // Conflicting --write and --dry-run
  RunAreaPropertiesJson(
      {"--map=0x04", "--area-palette=0x1B", "--write", "--dry-run"}, &rom,
      &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;

  // --phase without --sprite-graphics / --sprite-palette
  RunAreaPropertiesJson({"--map=0x04", "--area-palette=0x1B", "--phase=1"},
                        &rom, &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;

  // Invalid --phase value
  RunAreaPropertiesJson({"--map=0x04", "--sprite-graphics=0x2F", "--phase=9"},
                        &rom, &status);
  EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
}

TEST(OverworldSetAreaPropertiesCommandTest,
     DryRunAndWriteRoundTripOnOracleRom) {
  const std::string rom_path = test::FindOracleRomFixture();
  if (rom_path.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a copy of an Oracle ROM";
  }
  Rom rom;
  const auto load_status = rom.LoadFromFile(rom_path);
  ASSERT_TRUE(load_status.ok()) << load_status;
  if (rom.InspectLyraLayout().presence == rom::LyraLayoutPresence::kInvalid &&
      rom.InspectLyraLayout().error.find(
          "explicit source-only prototype admission") != std::string::npos) {
    rom.EnableExperimentalPageTile16();
  }
  {
    zelda3::Overworld probe(&rom);
    const auto ow_status = probe.Load(&rom);
    ASSERT_TRUE(ow_status.ok()) << ow_status;
  }

  const auto memory_before = rom.vector();
  absl::Status status;

  // Dry-run preview via --screen alias must not mutate the ROM in memory or on
  // disk, yet still runs serializer + in-memory reload verification.
  const auto dry_json = RunAreaPropertiesJson(
      {"--screen=0x04", "--area-palette=0x1B", "--subscreen-overlay=0x0095",
       "--area-specific-bg-color=0x0000"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << dry_json.dump();
  const auto& dry_body = dry_json["Overworld Area Properties"];
  EXPECT_EQ(dry_body["screen_id"], "0x04");
  EXPECT_EQ(dry_body["write"], false);
  EXPECT_EQ(dry_body["write_status"], "dry-run");
  EXPECT_EQ(dry_body["verified_reload"], true);
  EXPECT_EQ(dry_body["changes"]["area_palette"]["after"], "0x1B");
  EXPECT_EQ(dry_body["changes"]["subscreen_overlay"]["after"], "0x0095");
  EXPECT_EQ(dry_body["changes"]["area_specific_bg_color"]["after"], "0x0000");
  EXPECT_EQ(rom.vector(), memory_before);

  // --write with --output persists to a new ROM and verifies cold reload.
  const auto out = test::UniqueTempPath("ow_set_area_props", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(out, ec);
  });
  const auto write_json = RunAreaPropertiesJson(
      {"--map=0x04", "--area-palette=0x1B", "--subscreen-overlay=0x0095",
       "--area-specific-bg-color=0x0000", "--output=" + out.string(),
       "--write"},
      &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << write_json.dump();
  const auto& write_body = write_json["Overworld Area Properties"];
  EXPECT_EQ(write_body["write"], true);
  EXPECT_EQ(write_body["write_status"], "saved");
  EXPECT_EQ(write_body["save_status"], "saved");
  EXPECT_EQ(write_body["verified_reload"], true);
  EXPECT_EQ(write_body["output_file"], out.string());

  // Reopen written ROM and confirm overworld-describe-map reports the new
  // values.
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(out.string()).ok());
  if (rom.experimental_page_tile16()) {
    reopened.EnableExperimentalPageTile16();
  }
  handlers::OverworldDescribeMapCommandHandler describe;
  std::string describe_out;
  ASSERT_TRUE(
      describe.Run({"--screen=0x04", "--format=json"}, &reopened, &describe_out)
          .ok());
  const auto described = nlohmann::json::parse(describe_out, nullptr, false);
  ASSERT_FALSE(described.is_discarded()) << describe_out;
  EXPECT_EQ(described["area_palette"], "0x1B");
  EXPECT_EQ(described["subscreen_overlay"], "0x0095");
  EXPECT_EQ(described["area_specific_bg_color"], "0x0000");
}

TEST_F(OverworldTileRomTest, SyncChildrenPropagatesPropertiesAndRawProfile) {
  // A legacy test ROM can have four quadrants at $30 and no $BA at all.
  // Supply the two different shapes and known divergent records explicitly.
  test::native_overworld::NativeDirectoryFixture fixture(192);
  ASSERT_NO_FATAL_FAILURE(SeedValidationFixture(&fixture));
  fixture.UpgradeToRevision4();
  const auto pair = [&](int parent, int child, zelda3::AreaSizeEnum size) {
    for (int page : {parent, child}) {
      fixture.bytes[fixture.Entry(7).pc_address + page] = parent;
      fixture.bytes[fixture.Entry(30).pc_address + page] =
          static_cast<uint8_t>(size);
      fixture.bytes[fixture.Entry(31).pc_address + page] = 1;
      fixture.Word(fixture.Entry(5).pc_address + page * 2, 0x0095);
    }
  };
  pair(0xA0, 0xA1, zelda3::AreaSizeEnum::WideArea);
  pair(0xB2, 0xBA, zelda3::AreaSizeEnum::TallArea);
  fixture.Seal();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());

  const auto step1_path = test::UniqueTempPath("ow_sync_step1", ".sfc");
  const auto step2_path = test::UniqueTempPath("ow_sync_step2", ".sfc");
  const auto step3_path = test::UniqueTempPath("ow_sync_step3", ".sfc");
  auto cleanup = absl::MakeCleanup([&] {
    std::error_code ec;
    std::filesystem::remove(step1_path, ec);
    std::filesystem::remove(step2_path, ec);
    std::filesystem::remove(step3_path, ec);
  });

  // Step 1: Set parent 0xA0 subscreen_overlay to a distinct test value (0x009E)
  // WITHOUT --sync-children so child 0xA1 is guaranteed to diverge from 0xA0.
  absl::Status status;
  const auto step1_json =
      RunAreaPropertiesJson({"--screen=0xA0", "--subscreen-overlay=0x009E",
                             "--output=" + step1_path.string(), "--write"},
                            &rom, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << step1_json.dump();

  Rom diverged;
  ASSERT_TRUE(diverged.LoadFromFile(step1_path.string()).ok());
  if (rom.experimental_page_tile16()) {
    diverged.EnableExperimentalPageTile16();
  }

  // Step 2: Without --sync-children, targeting child 0xA1 redirects to parent
  // 0xA0 (already 0x009E) and leaves child 0xA1 untouched (0 changed bytes).
  const auto no_sync_json = RunAreaPropertiesJson(
      {"--screen=0xA1", "--subscreen-overlay=0x009E"}, &diverged, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << no_sync_json.dump();
  const auto& no_sync = no_sync_json["Overworld Area Properties"];
  EXPECT_EQ(no_sync["parent_map"], "0xA0");
  EXPECT_EQ(no_sync["sync_children"], false);
  EXPECT_EQ(no_sync["changed_bytes"], 0);

  // Step 3: With --sync-children, child 0xA1 is synced to 0x009E and verified
  // on cold reload.
  const auto sync_json = RunAreaPropertiesJson(
      {"--screen=0xA1", "--subscreen-overlay=0x009E", "--sync-children",
       "--output=" + step2_path.string(), "--write"},
      &diverged, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << sync_json.dump();
  const auto& sync_body = sync_json["Overworld Area Properties"];
  EXPECT_EQ(sync_body["parent_map"], "0xA0");
  EXPECT_EQ(sync_body["sync_children"], true);
  ASSERT_TRUE(sync_body["synced_children"].is_array());
  ASSERT_EQ(sync_body["synced_children"].size(), 1u);
  EXPECT_EQ(sync_body["synced_children"][0], "0xA1");
  EXPECT_GT(sync_body["changed_bytes"].get<int>(), 0);
  EXPECT_EQ(sync_body["verified_reload"], true);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(step2_path.string()).ok());
  if (rom.experimental_page_tile16()) {
    reopened.EnableExperimentalPageTile16();
  }
  handlers::OverworldDescribeMapCommandHandler describe;
  std::string describe_out;
  ASSERT_TRUE(
      describe.Run({"--screen=0xA1", "--format=json"}, &reopened, &describe_out)
          .ok());
  const auto described = nlohmann::json::parse(describe_out, nullptr, false);
  ASSERT_FALSE(described.is_discarded()) << describe_out;
  EXPECT_EQ(described["subscreen_overlay"], "0x009E");

  // Step 4: Verify --sync-children also updates raw Lyra palette_set (table 31)
  // on a Tall Special World child (0xB2/0xBA).
  const auto tall_json = RunAreaPropertiesJson(
      {"--screen=0xBA", "--area-palette=0x02", "--sync-children",
       "--output=" + step3_path.string(), "--write"},
      &reopened, &status);
  ASSERT_TRUE(status.ok()) << status << "\n" << tall_json.dump();
  const auto& tall_body = tall_json["Overworld Area Properties"];
  EXPECT_EQ(tall_body["parent_map"], "0xB2");
  EXPECT_EQ(tall_body["sync_children"], true);
  ASSERT_TRUE(tall_body["synced_children"].is_array());
  ASSERT_EQ(tall_body["synced_children"].size(), 1u);
  EXPECT_EQ(tall_body["synced_children"][0], "0xBA");
  EXPECT_GT(tall_body["changed_bytes"].get<int>(), 0);
  EXPECT_EQ(tall_body["verified_reload"], true);

  Rom reopened_tall;
  ASSERT_TRUE(reopened_tall.LoadFromFile(step3_path.string()).ok());
  if (rom.experimental_page_tile16()) {
    reopened_tall.EnableExperimentalPageTile16();
  }
  const auto tall_layout = reopened_tall.InspectLyraLayout();
  if (rom::IsNativeSpecialOverworldLayout(tall_layout)) {
    const auto child_pal = rom::LyraLayoutRecord(
        tall_layout, reopened_tall.data(), reopened_tall.size(), 31, 0xBA);
    ASSERT_TRUE(child_pal.has_value());
    ASSERT_EQ(child_pal->size(), 1u);
    EXPECT_EQ((*child_pal)[0], 0x02);
  }
}

}  // namespace
}  // namespace yaze::cli
