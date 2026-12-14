#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "rom/expanded_tables_descriptor.h"
#include "rom/native_overworld_endpoint_io.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_layout.h"

namespace yaze::zelda3 {
namespace {

using test::native_overworld::NativeDirectoryFixture;

void Put16(std::vector<uint8_t>* rom, size_t pc, uint16_t val) {
  (*rom)[pc + 0] = static_cast<uint8_t>(val & 0xFFu);
  (*rom)[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
}

void Put24(std::vector<uint8_t>* rom, size_t pc, uint32_t val) {
  (*rom)[pc + 0] = static_cast<uint8_t>(val & 0xFFu);
  (*rom)[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
  (*rom)[pc + 2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
}

void Put32(std::vector<uint8_t>* rom, size_t pc, uint32_t val) {
  (*rom)[pc + 0] = static_cast<uint8_t>(val & 0xFFu);
  (*rom)[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
  (*rom)[pc + 2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
  (*rom)[pc + 3] = static_cast<uint8_t>((val >> 24) & 0xFFu);
}

uint16_t Get16(const std::vector<uint8_t>& rom, size_t pc) {
  return static_cast<uint16_t>(rom[pc]) |
         (static_cast<uint16_t>(rom[pc + 1]) << 8);
}

struct TestExpandedTablesConfig {
  uint16_t version = rom::kExpandedTablesSupportedVersion;
  uint16_t flags = rom::kExpandedTablesSupportedFlagsMask;
  uint16_t exit_capacity = rom::kExpandedExitCapacity;
  uint16_t ow_ent_capacity = rom::kExpandedOwEntranceCapacity;
  uint16_t hole_capacity = rom::kExpandedHoleCapacity;
  uint16_t chest_capacity = rom::kExpandedChestCapacity;
  uint8_t dungeon_id_capacity = rom::kExpandedDungeonIdCapacity;
  uint8_t ow_ent_base_count = rom::kExpandedOwEntranceBaseCount;
  uint16_t ow_ent_ext_plane_bytes = rom::kExpandedOwEntranceMinExtPlaneBytes;
  uint32_t exits_base_snes = rom::kExpandedTablesHeaderSnes + 0x0040u;
  uint32_t ow_ent_base_snes = 0x001BB96Fu;
  uint32_t ow_ent_ext_snes = 0x005E8000u;
  uint32_t holes_base_snes = rom::kExpandedTablesHeaderSnes + 0x1740u;
  uint32_t chests_snes = rom::kExpandedTablesHeaderSnes + 0x1880u;
  uint16_t stage_b_room_count = 0x0140u;
  uint16_t stage_b_sram_kb = 0x0008u;
};

void WriteExpandedTablesHeader(std::vector<uint8_t>* rom,
                               const TestExpandedTablesConfig& cfg = {}) {
  const size_t base = rom::kExpandedTablesHeaderPc;
  ASSERT_GE(rom->size(), base + rom::kExpandedTablesHeaderBytes);
  std::fill(rom->begin() + base,
            rom->begin() + base + rom::kExpandedTablesHeaderBytes, 0x00);
  (*rom)[base + 0x00] = 'O';
  (*rom)[base + 0x01] = 'O';
  (*rom)[base + 0x02] = 'S';
  (*rom)[base + 0x03] = 'X';
  Put16(rom, base + 0x04, cfg.version);
  Put16(rom, base + 0x06, cfg.flags);
  Put16(rom, base + 0x08, cfg.exit_capacity);
  Put16(rom, base + 0x0A, cfg.ow_ent_capacity);
  Put16(rom, base + 0x0C, cfg.hole_capacity);
  Put16(rom, base + 0x0E, cfg.chest_capacity);
  (*rom)[base + 0x10] = cfg.dungeon_id_capacity;
  (*rom)[base + 0x11] = cfg.ow_ent_base_count;
  Put16(rom, base + 0x12, cfg.ow_ent_ext_plane_bytes);
  Put32(rom, base + 0x14, cfg.exits_base_snes);
  Put32(rom, base + 0x18, cfg.ow_ent_base_snes);
  Put32(rom, base + 0x1C, cfg.ow_ent_ext_snes);
  Put32(rom, base + 0x20, cfg.holes_base_snes);
  Put32(rom, base + 0x24, cfg.chests_snes);
  Put16(rom, base + 0x30, cfg.stage_b_room_count);
  Put16(rom, base + 0x32, cfg.stage_b_sram_kb);
}

void SeedExpandedStageATables(std::vector<uint8_t>* rom,
                              const TestExpandedTablesConfig& cfg = {}) {
  WriteExpandedTablesHeader(rom, cfg);
  // Seed exits $00..$4E active (room 0x12, map 0x05) and $4F..$FF deleted.
  const uint32_t exits_pc = SnesToPc(cfg.exits_base_snes);
  for (int i = 0; i < cfg.exit_capacity; ++i) {
    const bool deleted = i >= kNumOverworldExits;
    Put16(rom, exits_pc + i * 2, deleted ? 0xFFFF : 0x0012);
    (*rom)[exits_pc + 2 * cfg.exit_capacity + i] = deleted ? 0xFF : 0x05;
    Put16(rom, exits_pc + 9 * cfg.exit_capacity + i * 2,
          deleted ? 0xFFFF : (512 + 0x40));
    Put16(rom, exits_pc + 11 * cfg.exit_capacity + i * 2,
          deleted ? 0xFFFF : (0x500 + 0x40));
  }

  // Seed OW base 0..128 and ext 129..255 + pad row 127 = 0xFFFF/0xFF.
  const uint32_t base_pc = SnesToPc(cfg.ow_ent_base_snes);
  for (int i = 0; i < cfg.ow_ent_base_count; ++i) {
    Put16(rom, base_pc + i * 2, 0x0002);
    Put16(rom, base_pc + 2 * cfg.ow_ent_base_count + i * 2, 0x0104);
    (*rom)[base_pc + 4 * cfg.ow_ent_base_count + i] = 0x03;
  }
  const uint32_t ext_pc = SnesToPc(cfg.ow_ent_ext_snes);
  const int ext_rows = cfg.ow_ent_capacity - cfg.ow_ent_base_count;
  for (int i = 0; i <= ext_rows; ++i) {
    Put16(rom, ext_pc + i * 2, 0xFFFF);
    Put16(rom, ext_pc + cfg.ow_ent_ext_plane_bytes + i * 2, 0xFFFF);
    (*rom)[ext_pc + 2 * cfg.ow_ent_ext_plane_bytes + i] = 0xFF;
  }

  // Seed holes $00..$12 active and $13..$3F deleted.
  const uint32_t holes_pc = SnesToPc(cfg.holes_base_snes);
  for (int i = 0; i < cfg.hole_capacity; ++i) {
    const bool deleted = i >= kNumOverworldHoles;
    Put16(rom, holes_pc + i * 2, deleted ? 0xFFFF : 0x0200);
    Put16(rom, holes_pc + 2 * cfg.hole_capacity + i * 2,
          deleted ? 0xFFFF : 0x0001);
    (*rom)[holes_pc + 4 * cfg.hole_capacity + i] = deleted ? 0xFF : 0x05;
  }

  // Seed chest pointers at $01:EBF6 / $01:EBFB (empty by default).
  Put16(rom, kChestsLengthPointer, 0x0000);
  Put24(rom, kChestsDataPointer1, cfg.chests_snes);
}

TEST(ExpandedTablesLayoutTest, AbsentMagicPreservesLegacyAndZscreamPaths) {
  std::vector<uint8_t> data(0x400000, 0);
  Put24(&data, kChestsDataPointer1, 0x01F672);
  Put16(&data, kChestsLengthPointer, 168 * 3);
  data[kOverworldEntranceExpandedFlagPos] = 0xB8;

  Rom legacy_rom;
  ASSERT_TRUE(legacy_rom.LoadFromData(data).ok());

  const auto desc = rom::InspectExpandedTables(legacy_rom);
  ASSERT_TRUE(desc.ok()) << desc.status();
  EXPECT_FALSE(desc->has_value());

  const auto exits = LoadExits(&legacy_rom);
  ASSERT_TRUE(exits.ok()) << exits.status();
  EXPECT_EQ(exits->size(), static_cast<size_t>(kNumOverworldExits));

  const auto entrances = LoadEntrances(&legacy_rom);
  ASSERT_TRUE(entrances.ok()) << entrances.status();
  EXPECT_EQ(entrances->size(), static_cast<size_t>(kNumOverworldEntrances));

  const auto holes = LoadHoles(&legacy_rom);
  ASSERT_TRUE(holes.ok()) << holes.status();
  EXPECT_EQ(holes->size(), static_cast<size_t>(kNumOverworldHoles));

  const auto chest_ranges = GetChestTableWriteRanges(&legacy_rom);
  ASSERT_TRUE(chest_ranges.ok()) << chest_ranges.status();
  EXPECT_EQ(chest_ranges->at(1).second - chest_ranges->at(1).first,
            static_cast<uint32_t>(kChestTableCapacityBytes));

  // Non-OOSX ZScream expanded entrances mode stays legacy-identical.
  data[OverworldCustomASMHasBeenApplied] = 0x03;
  data[kOverworldEntranceExpandedFlagPos] = 0x00;
  Rom zscream_rom;
  ASSERT_TRUE(zscream_rom.LoadFromData(data).ok());
  const auto zscream_profile = DetectOverworldRomProfile(zscream_rom);
  EXPECT_TRUE(zscream_profile.has_expanded_entrances);
  EXPECT_TRUE(zscream_profile.holes_merged_with_entrances);
  EXPECT_FALSE(zscream_profile.has_expanded_tables);
  const auto zscream_entrances = LoadEntrances(&zscream_rom);
  ASSERT_TRUE(zscream_entrances.ok()) << zscream_entrances.status();
  EXPECT_EQ(zscream_entrances->size(), 256u);
  EXPECT_EQ(SaveHoles(&zscream_rom, *holes).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(ExpandedTablesLayoutTest, DescriptorFailsClosedOnCorruptionOrOverlap) {
  std::vector<uint8_t> base(0x400000, 0);
  SeedExpandedStageATables(&base);
  ASSERT_TRUE(rom::InspectExpandedTables(base).ok());

  // 1. Truncated header.
  {
    std::vector<uint8_t> truncated(
        base.begin(), base.begin() + rom::kExpandedTablesHeaderPc + 16);
    EXPECT_EQ(rom::InspectExpandedTables(truncated).status().code(),
              absl::StatusCode::kFailedPrecondition);
  }

  // 2. Unsupported version.
  {
    auto bad = base;
    TestExpandedTablesConfig cfg;
    cfg.version = 2;
    WriteExpandedTablesHeader(&bad, cfg);
    EXPECT_EQ(rom::InspectExpandedTables(bad).status().code(),
              absl::StatusCode::kFailedPrecondition);
  }

  // 3. Unknown / reserved Stage B flag bits fail closed.
  {
    auto bad = base;
    TestExpandedTablesConfig cfg;
    cfg.flags = rom::kExpandedTablesSupportedFlagsMask | 0x0100u;
    WriteExpandedTablesHeader(&bad, cfg);
    EXPECT_EQ(rom::InspectExpandedTables(bad).status().code(),
              absl::StatusCode::kFailedPrecondition);
  }

  // 4. Overlapping spans fail closed (chests overlapping holes).
  {
    auto bad = base;
    TestExpandedTablesConfig cfg;
    cfg.chests_snes = cfg.holes_base_snes + 0x20;
    WriteExpandedTablesHeader(&bad, cfg);
    Put24(&bad, kChestsDataPointer1, cfg.chests_snes);
    EXPECT_EQ(rom::InspectExpandedTables(bad).status().code(),
              absl::StatusCode::kFailedPrecondition);
  }

  // 5. Invalid bank ($7E WRAM) fails closed.
  {
    auto bad = base;
    TestExpandedTablesConfig cfg;
    cfg.ow_ent_ext_snes = 0x007E8000u;
    WriteExpandedTablesHeader(&bad, cfg);
    EXPECT_EQ(rom::InspectExpandedTables(bad).status().code(),
              absl::StatusCode::kFailedPrecondition);
  }

  // 6. Bank-crossing span fails closed.
  {
    auto bad = base;
    TestExpandedTablesConfig cfg;
    cfg.exits_base_snes = (cfg.exits_base_snes & 0xFF0000u) | 0xF000u;
    WriteExpandedTablesHeader(&bad, cfg);
    EXPECT_EQ(rom::InspectExpandedTables(bad).status().code(),
              absl::StatusCode::kFailedPrecondition);
  }

  // 7. Disagreement between $01:EBFB chest pointer and OOSX fails closed.
  {
    auto bad = base;
    Put24(&bad, kChestsDataPointer1, 0x01F672);
    EXPECT_EQ(rom::InspectExpandedTables(bad).status().code(),
              absl::StatusCode::kFailedPrecondition);
  }

  // 8. Non-zero reserved tail byte fails closed.
  {
    auto bad = base;
    bad[rom::kExpandedTablesHeaderPc + 0x3F] = 0x01;
    EXPECT_EQ(rom::InspectExpandedTables(bad).status().code(),
              absl::StatusCode::kFailedPrecondition);
  }
}

TEST(ExpandedTablesLayoutTest, ExpandedExits256RoundTripAndDeletedSentinel) {
  std::vector<uint8_t> data(0x400000, 0);
  SeedExpandedStageATables(&data);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  auto desc = rom::InspectExpandedTables(rom);
  ASSERT_TRUE(desc.ok() && desc->has_value());

  auto exits_or = LoadExits(&rom);
  ASSERT_TRUE(exits_or.ok()) << exits_or.status();
  auto exits = *exits_or;
  ASSERT_EQ(exits.size(), 256u);
  EXPECT_FALSE(exits[0].deleted_);
  EXPECT_TRUE(exits[0x4F].deleted_);
  EXPECT_TRUE(exits[0xFF].deleted_);

  // Author expanded exit 0x55 (special return room 0x0181) and delete 0xAA.
  exits[0x55] = OverworldExit(/*room_id=*/0x0181, /*map_id=*/0x19,
                              /*vram_location=*/0x0412, /*y_scroll=*/0x0010,
                              /*x_scroll=*/0x0020, /*player_y=*/0x0640,
                              /*player_x=*/0x0240, /*camera_y=*/0x0680,
                              /*camera_x=*/0x0280, /*scroll_mod_y=*/2,
                              /*scroll_mod_x=*/4, /*door_type_1=*/0x1234,
                              /*door_type_2=*/0x5678, /*deleted=*/false);
  exits[0xAA].deleted_ = true;
  exits[0xAA].room_id_ = 0x0044;
  exits[0xAA].y_player_ = 0x0100;
  exits[0xAA].x_player_ = 0x0100;

  ASSERT_TRUE(SaveExits(&rom, exits).ok());

  // Verify raw OOSX ROM bytes match #167 contract including deleted sentinel.
  EXPECT_EQ(Get16(rom.vector(), (*desc)->exits_room_id_pc() + 0x55 * 2),
            0x0181);
  EXPECT_EQ(rom.vector()[kSpecialOverworldReturnScreen + 2], 0x19);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->exits_room_id_pc() + 0xAA * 2),
            0xFFFF);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->exits_y_player_pc() + 0xAA * 2),
            0xFFFF);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->exits_x_player_pc() + 0xAA * 2),
            0xFFFF);

  auto reloaded = LoadExits(&rom);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  ASSERT_EQ(reloaded->size(), 256u);
  EXPECT_FALSE((*reloaded)[0x55].deleted_);
  EXPECT_EQ((*reloaded)[0x55].room_id_, 0x0181);
  EXPECT_EQ((*reloaded)[0x55].map_id_, 0x19);
  EXPECT_EQ((*reloaded)[0x55].door_type_1_, 0x1234);
  EXPECT_EQ((*reloaded)[0x55].door_type_2_, 0x5678);
  EXPECT_TRUE((*reloaded)[0xAA].deleted_);
}

TEST(ExpandedTablesLayoutTest,
     ExpandedOwEntrances256SplitTablesIgnoreZscreamFlagAndHoleBit) {
  std::vector<uint8_t> data(0x400000, 0);
  data[kOverworldEntranceExpandedFlagPos] = 0xB8;  // Legacy flag untouched!
  SeedExpandedStageATables(&data);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  const auto profile = DetectOverworldRomProfile(rom);
  EXPECT_TRUE(profile.has_expanded_tables);
  EXPECT_TRUE(profile.has_expanded_entrances);
  EXPECT_FALSE(profile.holes_merged_with_entrances);

  auto entrances_or = LoadEntrances(&rom);
  ASSERT_TRUE(entrances_or.ok()) << entrances_or.status();
  auto entrances = *entrances_or;
  ASSERT_EQ(entrances.size(), 256u);
  EXPECT_FALSE(entrances[0].deleted);
  EXPECT_TRUE(entrances[129].deleted);
  EXPECT_TRUE(entrances[255].deleted);

  // Author row 130 (extended index 1) and keep row 135 deleted.
  entrances[130] = OverworldEntrance(/*x=*/512 * 2 + 16 * 8,
                                     /*y=*/512 * 1 + 16 * 6,
                                     /*entrance_id=*/0x88, /*map_id=*/0x0A,
                                     /*map_pos=*/0x0310, /*hole=*/false);
  entrances[130].deleted = false;

  ASSERT_TRUE(SaveEntrances(&rom, entrances, /*expanded_entrances=*/true).ok());

  const auto desc = rom::InspectExpandedTables(rom);
  ASSERT_TRUE(desc.ok() && desc->has_value());
  // Row 130 -> ext_idx 1: no 0x8000 hole bit, exact split table addresses.
  EXPECT_EQ(Get16(rom.vector(), (*desc)->ow_ent_ext_map_pc() + 2), 0x000A);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->ow_ent_ext_pos_pc() + 2), 0x0310);
  EXPECT_EQ(rom.vector()[(*desc)->ow_ent_ext_id_pc() + 1], 0x88);
  // Row 135 deleted -> ext_idx 6: Screens=$FFFF, TileIndex=$FFFF, Id=$FF.
  EXPECT_EQ(Get16(rom.vector(), (*desc)->ow_ent_ext_map_pc() + 12), 0xFFFF);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->ow_ent_ext_pos_pc() + 12), 0xFFFF);
  EXPECT_EQ(rom.vector()[(*desc)->ow_ent_ext_id_pc() + 6], 0xFF);
  // Pad row 127 in ext bank remains $FFFF/$FF untouched.
  EXPECT_EQ(Get16(rom.vector(), (*desc)->ow_ent_ext_map_pc() + 127 * 2),
            0xFFFF);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->ow_ent_ext_pos_pc() + 127 * 2),
            0xFFFF);

  auto reloaded = LoadEntrances(&rom);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_FALSE((*reloaded)[130].deleted);
  EXPECT_FALSE((*reloaded)[130].is_hole_);
  EXPECT_EQ((*reloaded)[130].map_id_, 0x0A);
  EXPECT_EQ((*reloaded)[130].map_pos_, 0x0310);
  EXPECT_EQ((*reloaded)[130].entrance_id_, 0x88);
  EXPECT_TRUE((*reloaded)[135].deleted);
}

TEST(ExpandedTablesLayoutTest, ExpandedHoles64RoundTripAndMinus400Encoding) {
  std::vector<uint8_t> data(0x400000, 0);
  SeedExpandedStageATables(&data);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  auto holes_or = LoadHoles(&rom);
  ASSERT_TRUE(holes_or.ok()) << holes_or.status();
  auto holes = *holes_or;
  ASSERT_EQ(holes.size(), 64u);
  EXPECT_FALSE(holes[0].deleted);
  EXPECT_EQ(holes[0].map_pos_, 0x0600);
  EXPECT_TRUE(holes[19].deleted);
  EXPECT_TRUE(holes[63].deleted);

  holes[35] = OverworldEntrance(/*x=*/512 + 32, /*y=*/64, /*entrance_id=*/0x29,
                                /*map_id=*/0x01, /*map_pos=*/0x0520,
                                /*hole=*/true);
  holes[35].deleted = false;
  holes[40].deleted = true;

  ASSERT_TRUE(SaveHoles(&rom, holes).ok());

  const auto desc = rom::InspectExpandedTables(rom);
  ASSERT_TRUE(desc.ok() && desc->has_value());
  EXPECT_EQ(Get16(rom.vector(), (*desc)->holes_pos_pc() + 35 * 2),
            0x0520 - 0x0400);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->holes_area_pc() + 35 * 2), 0x0001);
  EXPECT_EQ(rom.vector()[(*desc)->holes_entrance_pc() + 35], 0x29);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->holes_pos_pc() + 40 * 2), 0xFFFF);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->holes_area_pc() + 40 * 2), 0xFFFF);
  EXPECT_EQ(rom.vector()[(*desc)->holes_entrance_pc() + 40], 0xFF);

  auto reloaded = LoadHoles(&rom);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_FALSE((*reloaded)[35].deleted);
  EXPECT_EQ((*reloaded)[35].map_id_, 0x01);
  EXPECT_EQ((*reloaded)[35].map_pos_, 0x0520);
  EXPECT_EQ((*reloaded)[35].entrance_id_, 0x29);
  EXPECT_TRUE((*reloaded)[40].deleted);
}

TEST(ExpandedTablesLayoutTest, ExpandedChests512SavePlanApplyAndLoad) {
  std::vector<uint8_t> data(0x400000, 0);
  TestExpandedTablesConfig cfg;
  SeedExpandedStageATables(&data, cfg);

  const uint32_t chests_pc = SnesToPc(cfg.chests_snes);
  constexpr int kInitialChests = 170;  // Exceeds vanilla 168-chest limit.
  for (int i = 0; i < kInitialChests; ++i) {
    const uint16_t room_id = static_cast<uint16_t>(10 + (i % 100));
    Put16(&data, chests_pc + i * 3, room_id);
    data[chests_pc + i * 3 + 2] = static_cast<uint8_t>(0x20 + (i & 0x3F));
  }
  Put16(&data, kChestsLengthPointer, kInitialChests * 3);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  auto ranges = GetChestTableWriteRanges(&rom);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_EQ(ranges->at(1).first, chests_pc);
  EXPECT_EQ(ranges->at(1).second, chests_pc + 512u * 3u);

  std::vector<Room> rooms;
  rooms.reserve(kNumberOfRooms);
  for (int i = 0; i < kNumberOfRooms; ++i) {
    rooms.emplace_back(i, &rom);
  }
  rooms[5].LoadChests();
  EXPECT_TRUE(rooms[5].GetChests().empty());
  rooms[5].GetChests().push_back(chest_data{/*id=*/0x4A, /*size=*/true});
  rooms[5].MarkChestsDirty();

  auto plan = BuildChestSavePlan(
      &rom, static_cast<int>(rooms.size()),
      [&rooms](int id) -> const Room* { return &rooms[id]; });
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(ApplyChestSavePlan(&rom, *plan, [&rooms](int id) -> const Room* {
                return &rooms[id];
              }).ok());

  EXPECT_EQ(Get16(rom.vector(), kChestsLengthPointer),
            (kInitialChests + 1) * 3);

  Room verify_room(5, &rom);
  verify_room.LoadChests();
  ASSERT_EQ(verify_room.GetChests().size(), 1u);
  EXPECT_EQ(verify_room.GetChests()[0].id, 0x4A);
  EXPECT_TRUE(verify_room.GetChests()[0].size);

  // Exceeding 512 fails closed with ResourceExhaustedError.
  for (int i = 0; i < 342; ++i) {
    rooms[6].GetChests().push_back(chest_data{0x11, false});
  }
  rooms[6].MarkChestsDirty();
  const auto full_plan = BuildChestSavePlan(
      &rom, static_cast<int>(rooms.size()),
      [&rooms](int id) -> const Room* { return &rooms[id]; });
  EXPECT_EQ(full_plan.status().code(), absl::StatusCode::kResourceExhausted);
}

TEST(ExpandedTablesLayoutTest,
     NativeEndpointPlannerSupportsExpanded256ExitsEntrancesAnd64Holes) {
  NativeDirectoryFixture fixture;
  fixture.bytes.resize(0x400000, 0);
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[kOverworldEntranceExpandedFlagPos] = 0xB8;
  fixture.UpgradeToRevision4();
  SeedExpandedStageATables(&fixture.bytes);

  rom::NativeOverworldAuthoringMetadata metadata;
  metadata.next_placement_id = 3;
  metadata.placements = {
      {1, rom::NativePlacementState::kPending,
       rom::NativeAuthoringDoorPlacement{0xA0, 9, 9, 0x0B, std::nullopt}},
      {2, rom::NativePlacementState::kPending,
       rom::NativeAuthoringReturnPlacement{0xA0, 20, 24, 0x22, std::nullopt}},
  };
  fixture.AddAuthoringMetadata(metadata);

  const auto desc = rom::InspectExpandedTables(fixture.bytes);
  ASSERT_TRUE(desc.ok() && desc->has_value());

  rom::NativeOverworldEndpointEdits edits;
  edits.entrances.push_back(
      {132, {0xFFFF, 0xFFFF, 0xFF}, {0xA0, 0x0492, 0x0B}});
  rom::NativeOverworldReturnRow expected_ret;
  expected_ret.room = 0xFFFF;
  expected_ret.map = 0xFF;
  expected_ret.player_x = 0xFFFF;
  expected_ret.player_y = 0xFFFF;
  rom::NativeOverworldReturnRow new_ret;
  new_ret.room = 0x22;
  new_ret.map = 0xA0;
  new_ret.player_x = 0x140;
  new_ret.player_y = 0x980;
  edits.returns.push_back({0x52, expected_ret, new_ret});
  edits.holes.push_back({25, {0xFFFF, 0xFFFF, 0xFF}, {0xA0, 0x0200, 0x14}});

  auto writes = rom::PlanNativeOverworldEndpointSave(fixture.bytes, edits);
  ASSERT_TRUE(writes.ok()) << writes.status();
  ASSERT_FALSE(writes->empty());

  auto bound = metadata;
  bound.schema_version = 2;
  bound.placements[0].state = rom::NativePlacementState::kBound;
  std::get<rom::NativeAuthoringDoorPlacement>(bound.placements[0].value)
      .trigger_row = 132;
  bound.placements[1].state = rom::NativePlacementState::kBound;
  std::get<rom::NativeAuthoringReturnPlacement>(bound.placements[1].value)
      .return_row = 0x52;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  const auto commit_status = rom.CommitNativeTerrainImage(
      fixture.bytes, fixture.bytes, {}, {}, &metadata, &bound, nullptr, &edits);
  ASSERT_TRUE(commit_status.ok()) << commit_status;

  EXPECT_EQ(Get16(rom.vector(), (*desc)->ow_ent_ext_map_pc() + 3 * 2), 0x00A0);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->exits_room_id_pc() + 0x52 * 2),
            0x0022);
  EXPECT_EQ(Get16(rom.vector(), (*desc)->holes_area_pc() + 25 * 2), 0x00A0);
}

TEST(ExpandedTablesLayoutTest, ExpandedChests512WorksOnNativeLayout) {
  NativeDirectoryFixture fixture;
  fixture.bytes.resize(0x400000, 0);
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  TestExpandedTablesConfig cfg;
  SeedExpandedStageATables(&fixture.bytes, cfg);

  const uint32_t chests_pc = SnesToPc(cfg.chests_snes);
  constexpr int kInitialChests = 170;
  for (int i = 0; i < kInitialChests; ++i) {
    const uint16_t room_id = static_cast<uint16_t>(10 + (i % 100));
    Put16(&fixture.bytes, chests_pc + i * 3, room_id);
    fixture.bytes[chests_pc + i * 3 + 2] =
        static_cast<uint8_t>(0x20 + (i & 0x3F));
  }
  Put16(&fixture.bytes, kChestsLengthPointer, kInitialChests * 3);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));

  std::vector<Room> rooms;
  rooms.reserve(kNumberOfRooms);
  for (int i = 0; i < kNumberOfRooms; ++i) {
    rooms.emplace_back(i, &rom);
  }
  rooms[5].LoadChests();
  ASSERT_TRUE(rooms[5].GetChests().empty());
  rooms[5].GetChests().push_back(chest_data{/*id=*/0x55, /*size=*/false});
  rooms[5].MarkChestsDirty();

  auto plan = BuildChestSavePlan(
      &rom, static_cast<int>(rooms.size()),
      [&rooms](int id) -> const Room* { return &rooms[id]; });
  ASSERT_TRUE(plan.ok()) << plan.status();
  const auto apply_status = ApplyChestSavePlan(
      &rom, *plan, [&rooms](int id) -> const Room* { return &rooms[id]; });
  ASSERT_TRUE(apply_status.ok()) << apply_status;

  EXPECT_EQ(Get16(rom.vector(), kChestsLengthPointer),
            (kInitialChests + 1) * 3);
  Room verify_room(5, &rom);
  verify_room.LoadChests();
  ASSERT_EQ(verify_room.GetChests().size(), 1u);
  EXPECT_EQ(verify_room.GetChests()[0].id, 0x55);
  EXPECT_FALSE(verify_room.GetChests()[0].size);
}

void SeedPreOosxOverflowEntrances(std::vector<uint8_t>* rom) {
  ASSERT_GE(rom->size(), rom::kPreOosxOwEntranceExtPc +
                             3u * rom::kExpandedOwEntranceMinExtPlaneBytes);
  (*rom)[kOverworldEntranceExpandedFlagPos] = 0xB8;
  for (int i = 0; i < kNumOverworldEntrances; ++i) {
    Put16(rom, kOverworldEntranceMap + i * 2, 0x0000);
    Put16(rom, kOverworldEntrancePos + i * 2, 0x0100);
    (*rom)[kOverworldEntranceEntranceId + i] = static_cast<uint8_t>(i & 0x7F);
  }
  const size_t ext_pc = rom::kPreOosxOwEntranceExtPc;
  std::fill(
      rom->begin() + ext_pc,
      rom->begin() + ext_pc + 3u * rom::kExpandedOwEntranceMinExtPlaneBytes,
      0xFF);
  struct SeedRow {
    uint16_t screen;
    uint16_t pos;
    uint8_t ent_id;
  };
  constexpr std::array<SeedRow, 6> kRows = {{
      {0x0063, 0x035C, 0x33},
      {0x0063, 0x0360, 0x33},
      {0x0063, 0x0362, 0x33},
      {0x0018, 0x10BC, 0x87},
      {0x0090, 0x031E, 0x88},
      {0x00A0, 0x08CE, 0x47},
  }};
  for (size_t s = 0; s < kRows.size(); ++s) {
    Put16(rom, ext_pc + s * 2u, kRows[s].screen);
    Put16(rom, ext_pc + rom::kExpandedOwEntranceMinExtPlaneBytes + s * 2u,
          kRows[s].pos);
    (*rom)[ext_pc + 2u * rom::kExpandedOwEntranceMinExtPlaneBytes + s] =
        kRows[s].ent_id;
  }
}

TEST(ExpandedTablesLayoutTest,
     PreOosxOverflowEntrancesLoadSaveAndRefuseInvalidSlots) {
  std::vector<uint8_t> data(0x400000, 0);
  SeedPreOosxOverflowEntrances(&data);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  const auto oosx = rom::InspectExpandedTables(rom);
  ASSERT_TRUE(oosx.ok());
  EXPECT_FALSE(oosx->has_value());

  const auto split = rom::InspectSplitOverworldEntrances(rom);
  ASSERT_TRUE(split.ok() && split->has_value());
  EXPECT_TRUE((*split)->is_pre_oosx());
  EXPECT_EQ((*split)->capacity, 256u);
  EXPECT_EQ((*split)->base_count, 129u);
  EXPECT_EQ((*split)->ext_map_pc(), rom::kPreOosxOwEntranceExtPc);

  const auto profile = DetectOverworldRomProfile(rom);
  EXPECT_FALSE(profile.has_expanded_tables);
  EXPECT_TRUE(profile.has_expanded_entrances);
  EXPECT_FALSE(profile.holes_merged_with_entrances);

  auto entrances_or = LoadEntrances(&rom);
  ASSERT_TRUE(entrances_or.ok()) << entrances_or.status();
  auto entrances = *entrances_or;
  ASSERT_EQ(entrances.size(), 256u);
  EXPECT_FALSE(entrances[132].deleted);
  EXPECT_EQ(entrances[132].map_id_, 0x0018);
  EXPECT_EQ(entrances[132].map_pos_, 0x10BC);
  EXPECT_EQ(entrances[132].entrance_id_, 0x87);
  EXPECT_TRUE(entrances[138].deleted);

  // Author Maple's Home door on OW $6F (15,5) -> map_pos $029E, Ent $85.
  entrances[138] = OverworldEntrance(/*x=*/512 * 7 + 16 * 15,
                                     /*y=*/512 * 5 + 16 * 5,
                                     /*entrance_id=*/0x85, /*map_id=*/0x6F,
                                     /*map_pos=*/0x029E, /*hole=*/false);
  entrances[138].deleted = false;
  ASSERT_TRUE(SaveEntrances(&rom, entrances, /*expanded_entrances=*/true).ok());

  EXPECT_EQ(Get16(rom.vector(), (*split)->ext_map_pc() + 9 * 2), 0x006F);
  EXPECT_EQ(Get16(rom.vector(), (*split)->ext_pos_pc() + 9 * 2), 0x029E);
  EXPECT_EQ(rom.vector()[(*split)->ext_id_pc() + 9], 0x85);
  EXPECT_EQ(Get16(rom.vector(), (*split)->ext_map_pc() + 127 * 2), 0xFFFF);
  EXPECT_EQ(Get16(rom.vector(), (*split)->ext_pos_pc() + 127 * 2), 0xFFFF);
  EXPECT_EQ(rom.vector()[(*split)->ext_id_pc() + 127], 0xFF);

  auto reloaded = LoadEntrances(&rom);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_FALSE((*reloaded)[138].deleted);
  EXPECT_EQ((*reloaded)[138].map_id_, 0x006F);
  EXPECT_EQ((*reloaded)[138].map_pos_, 0x029E);
  EXPECT_EQ((*reloaded)[138].entrance_id_, 0x85);

  // Refuse slots beyond game capacity (256) and refuse wiping slot 0 (row 129).
  auto oversized = entrances;
  oversized.push_back(OverworldEntrance());
  EXPECT_EQ(SaveEntrances(&rom, oversized, true).code(),
            absl::StatusCode::kInvalidArgument);

  auto wipe_slot0 = entrances;
  wipe_slot0[129].deleted = true;
  EXPECT_EQ(SaveEntrances(&rom, wipe_slot0, true).code(),
            absl::StatusCode::kFailedPrecondition);

  // Control: vanilla 2MB ROM with no overflow table stays at 129 rows.
  std::vector<uint8_t> vanilla_bytes(0x200000, 0);
  vanilla_bytes[kOverworldEntranceExpandedFlagPos] = 0xB8;
  Rom vanilla;
  ASSERT_TRUE(vanilla.LoadFromData(vanilla_bytes).ok());
  const auto vanilla_split = rom::InspectSplitOverworldEntrances(vanilla);
  ASSERT_TRUE(vanilla_split.ok());
  EXPECT_FALSE(vanilla_split->has_value());
  auto vanilla_entrances = LoadEntrances(&vanilla);
  ASSERT_TRUE(vanilla_entrances.ok());
  EXPECT_EQ(vanilla_entrances->size(), 129u);
  EXPECT_EQ(SaveEntrances(&vanilla, entrances, false).code(),
            absl::StatusCode::kInvalidArgument);

  // Control: 4MB ROM with populated pad slot 127 is not admitted as pre-OOSX.
  auto bad_pad = data;
  Put16(&bad_pad, rom::kPreOosxOwEntranceExtPc + 127 * 2, 0x0010);
  Put16(&bad_pad,
        rom::kPreOosxOwEntranceExtPc +
            rom::kExpandedOwEntranceMinExtPlaneBytes + 127 * 2,
        0x0100);
  bad_pad[rom::kPreOosxOwEntranceExtPc +
          2u * rom::kExpandedOwEntranceMinExtPlaneBytes + 127] = 0x10;
  const auto bad_pad_split = rom::InspectSplitOverworldEntrances(bad_pad);
  ASSERT_TRUE(bad_pad_split.ok());
  EXPECT_FALSE(bad_pad_split->has_value());
}

TEST(ExpandedTablesLayoutTest, PreOosxOverflowNativeEndpointSaveAndGuards) {
  NativeDirectoryFixture fixture(192);
  fixture.bytes.resize(0x400000, 0);
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  for (int map = 0; map < 192; ++map) {
    fixture.bytes[fixture.Entry(7).pc_address + map] =
        static_cast<uint8_t>(map);
    fixture.bytes[fixture.Entry(30).pc_address + map] = 0;
  }
  fixture.Seal();
  SeedPreOosxOverflowEntrances(&fixture.bytes);

  rom::NativeOverworldEndpointEdits edits;
  edits.entrances.push_back(
      {138, {0xFFFF, 0xFFFF, 0xFF}, {0x006F, 0x029E, 0x85}});
  auto writes = rom::PlanNativeOverworldEndpointSave(fixture.bytes, edits);
  ASSERT_TRUE(writes.ok()) << writes.status();
  ASSERT_EQ(writes->size(), 3u);

  rom::NativeOverworldEndpointEdits out_of_range;
  out_of_range.entrances.push_back(
      {256, {0xFFFF, 0xFFFF, 0xFF}, {0x006F, 0x029E, 0x85}});
  EXPECT_EQ(rom::PlanNativeOverworldEndpointSave(fixture.bytes, out_of_range)
                .status()
                .code(),
            absl::StatusCode::kOutOfRange);

  rom::NativeOverworldEndpointEdits wipe_slot0;
  wipe_slot0.entrances.push_back(
      {129, {0x0063, 0x035C, 0x33}, {0xFFFF, 0xFFFF, 0xFF}});
  EXPECT_EQ(rom::PlanNativeOverworldEndpointSave(fixture.bytes, wipe_slot0)
                .status()
                .code(),
            absl::StatusCode::kFailedPrecondition);
}

}  // namespace
}  // namespace yaze::zelda3
