#include "zelda3/dungeon/object_parser.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <vector>

#include "core/features.h"
#include "mocks/mock_rom.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze {
namespace test {

namespace {

struct ScopedCustomObjectsFlag {
  bool previous = false;

  explicit ScopedCustomObjectsFlag(bool enabled) {
    previous = core::FeatureFlags::get().kEnableCustomObjects;
    core::FeatureFlags::get().kEnableCustomObjects = enabled;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }

  ~ScopedCustomObjectsFlag() {
    core::FeatureFlags::get().kEnableCustomObjects = previous;
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }
};

}  // namespace

class ObjectParserTest : public ::testing::Test {
 protected:
  void SetUp() override {
    mock_rom_ = std::make_unique<MockRom>();
    SetupMockData();
    parser_ = std::make_unique<zelda3::ObjectParser>(mock_rom_.get());
  }

  void SetupMockData() {
    std::vector<uint8_t> mock_data(0x100000, 0x00);

    // Set up object subtype tables
    SetupSubtypeTable(mock_data, 0x8000, 0x100);  // Subtype 1 table
    SetupSubtypeTable(mock_data, 0x83F0, 0x80);   // Subtype 2 table
    SetupSubtypeTable(mock_data, 0x84F0, 0x100);  // Subtype 3 table

    // Set up tile data
    SetupTileData(mock_data, 0x1B52, 0x1000);

    static_cast<MockRom*>(mock_rom_.get())->SetTestData(mock_data);
  }

  void SetupSubtypeTable(std::vector<uint8_t>& data, int base_addr, int count) {
    for (int i = 0; i < count; i++) {
      int addr = base_addr + (i * 2);
      if (addr + 1 < (int)data.size()) {
        // Point to tile data at 0x1B52 + (i * 8)
        int tile_offset = (i * 8) & 0xFFFF;
        data[addr] = tile_offset & 0xFF;
        data[addr + 1] = (tile_offset >> 8) & 0xFF;
      }
    }
  }

  void SetupTileData(std::vector<uint8_t>& data, int base_addr, int size) {
    for (int i = 0; i < size; i += 8) {
      int addr = base_addr + i;
      if (addr + 7 < (int)data.size()) {
        // Create simple tile data (4 words per tile)
        for (int j = 0; j < 8; j++) {
          data[addr + j] = (i + j) & 0xFF;
        }
      }
    }
  }

  std::unique_ptr<MockRom> mock_rom_;
  std::unique_ptr<zelda3::ObjectParser> parser_;
};

TEST_F(ObjectParserTest, ParseSubtype1Object) {
  auto result = parser_->ParseObject(0x01);
  ASSERT_TRUE(result.ok());

  const auto& tiles = result.value();
  EXPECT_EQ(tiles.size(), 8);

  // Verify tile data was parsed correctly
  for (const auto& tile : tiles) {
    EXPECT_NE(tile.id_, 0);
  }
}

TEST_F(ObjectParserTest, ParseSubtype2Object) {
  auto result = parser_->ParseObject(0x101);
  ASSERT_TRUE(result.ok());

  const auto& tiles = result.value();
  EXPECT_EQ(tiles.size(), 16);
}

TEST_F(ObjectParserTest, ParseSubtype3Object) {
  // ASM objects 0x203-0x20C, 0x20E, and 0x20F each point to one tile word;
  // RoomDraw_SomariaLine writes that word once at the object anchor.
  constexpr int16_t kObjectIds[] = {0xF83, 0xF84, 0xF85, 0xF86, 0xF87, 0xF88,
                                    0xF89, 0xF8A, 0xF8B, 0xF8C, 0xF8E, 0xF8F};
  for (int16_t object_id : kObjectIds) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << object_id);
    auto result = parser_->ParseObject(object_id);
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result->size(), 1u);
  }
}

TEST_F(ObjectParserTest, RupeeFloorLoadsExactTwoWordPayload) {
  auto result = parser_->ParseObject(0xF92);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->size(), 2u);

  const auto draw_info = parser_->GetObjectDrawInfo(0xF92);
  EXPECT_EQ(draw_info.tile_count, 2);
}

TEST_F(ObjectParserTest, ResolveTileReadRangesPreservesSplitSources) {
  auto* data = mock_rom_->mutable_data();
  auto write_pointer = [&](int table_address, uint16_t offset) {
    data[table_address] = static_cast<uint8_t>(offset & 0xFF);
    data[table_address + 1] = static_cast<uint8_t>(offset >> 8);
  };

  constexpr uint16_t kFloodGateOffset = 0x0300;
  write_pointer(zelda3::kRoomObjectSubtype2 + (0x137 - 0x100) * 2,
                kFloodGateOffset);
  auto flood_gate_ranges = parser_->ResolveTileReadRanges(0x137);
  ASSERT_TRUE(flood_gate_ranges.ok()) << flood_gate_ranges.status();
  EXPECT_THAT(
      *flood_gate_ranges,
      ::testing::ElementsAre(
          zelda3::ObjectTileReadRange{
              zelda3::kRoomObjectTileAddress + kFloodGateOffset,
              zelda3::kRoomObjectTileAddress + kFloodGateOffset + 40 * 2},
          zelda3::ObjectTileReadRange{
              zelda3::kRoomObjectTileAddress + 0x13E8,
              zelda3::kRoomObjectTileAddress + 0x13E8 + 40 * 2}));

  constexpr uint16_t kBombableFloorOffset = 0x0400;
  write_pointer(zelda3::kRoomObjectSubtype3 + (0xFC7 - 0xF80) * 2,
                kBombableFloorOffset);
  auto bombable_floor_ranges = parser_->ResolveTileReadRanges(0xFC7);
  ASSERT_TRUE(bombable_floor_ranges.ok()) << bombable_floor_ranges.status();
  EXPECT_THAT(
      *bombable_floor_ranges,
      ::testing::ElementsAre(
          zelda3::ObjectTileReadRange{
              zelda3::kRoomObjectTileAddress + kBombableFloorOffset,
              zelda3::kRoomObjectTileAddress + kBombableFloorOffset + 16 * 2},
          zelda3::ObjectTileReadRange{
              zelda3::kRoomObjectTileAddress + 0x05BA,
              zelda3::kRoomObjectTileAddress + 0x05BA + 16 * 2}));
}

TEST_F(ObjectParserTest, ResolveTileReadRangesPreservesRuntimeLiterals) {
  auto chest_ranges = parser_->ResolveTileReadRanges(0xF99);
  ASSERT_TRUE(chest_ranges.ok()) << chest_ranges.status();
  EXPECT_THAT(*chest_ranges,
              ::testing::ElementsAre(
                  zelda3::ObjectTileReadRange{
                      zelda3::kRoomObjectTileAddress + 0x149C,
                      zelda3::kRoomObjectTileAddress + 0x149C + 4 * 2},
                  zelda3::ObjectTileReadRange{
                      zelda3::kRoomObjectTileAddress + 0x14A4,
                      zelda3::kRoomObjectTileAddress + 0x14A4 + 4 * 2}));

  auto rupee_floor_ranges = parser_->ResolveTileReadRanges(0xF92);
  ASSERT_TRUE(rupee_floor_ranges.ok()) << rupee_floor_ranges.status();
  EXPECT_THAT(*rupee_floor_ranges,
              ::testing::ElementsAre(zelda3::ObjectTileReadRange{
                  zelda3::kRoomObjectTileAddress + 0x1DD6,
                  zelda3::kRoomObjectTileAddress + 0x1DD6 + 2 * 2}));
}

TEST_F(ObjectParserTest, ResolveTileReadRangesPropagatesMalformedSource) {
  auto* data = mock_rom_->mutable_data();
  data[zelda3::kRoomObjectSubtype1] = 0x00;
  data[zelda3::kRoomObjectSubtype1 + 1] = 0x80;

  auto malformed_ranges = parser_->ResolveTileReadRanges(0x000);
  EXPECT_TRUE(absl::IsOutOfRange(malformed_ranges.status()));

  // A failed trace must release the collector so later resolutions still run.
  EXPECT_TRUE(parser_->ResolveTileReadRanges(0x001).ok());
}

TEST_F(ObjectParserTest, BigKeyLockLoadsExactClosedTwoByTwoPayload) {
  auto result = parser_->ParseObject(0xF98);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->size(), 4u);

  const auto draw_info = parser_->GetObjectDrawInfo(0xF98);
  EXPECT_EQ(draw_info.tile_count, 4);
  EXPECT_EQ(draw_info.draw_routine_id, zelda3::DrawRoutineIds::kBigKeyLock);
}

TEST_F(ObjectParserTest, ChestVariantsLoadExactStatePayloads) {
  struct Case {
    int object_id;
    size_t expected_tiles;
  };
  for (const auto& test_case :
       {Case{0xF99, 8}, Case{0xF9A, 4}, Case{0xFB1, 24}, Case{0xFB2, 12}}) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << test_case.object_id);
    auto parsed = parser_->ParseObject(test_case.object_id);
    ASSERT_TRUE(parsed.ok());
    EXPECT_EQ(parsed->size(), test_case.expected_tiles);
    EXPECT_EQ(parser_->GetObjectDrawInfo(test_case.object_id).tile_count,
              test_case.expected_tiles);
  }
}

TEST_F(ObjectParserTest, RuntimeLiteralObjectsIgnoreRelocatedTablePointers) {
  auto* data = mock_rom_->mutable_data();
  auto write_pointer = [&](int object_id, uint16_t offset) {
    const int table_addr =
        zelda3::kRoomObjectSubtype3 + ((object_id - 0xF80) & 0x7F) * 2;
    data[table_addr] = static_cast<uint8_t>(offset & 0xFF);
    data[table_addr + 1] = static_cast<uint8_t>(offset >> 8);
  };
  auto write_word = [&](int address, uint16_t word) {
    data[address] = static_cast<uint8_t>(word & 0xFF);
    data[address + 1] = static_cast<uint8_t>(word >> 8);
  };

  auto write_words = [&](uint16_t offset, int count, uint16_t first_word) {
    for (int i = 0; i < count; ++i) {
      write_word(zelda3::kRoomObjectTileAddress + offset + i * 2,
                 static_cast<uint16_t>(first_word + i));
    }
  };

  // Move all nine pointer-table entries. F98/F99/FB1/FAC/FAD/FCC/FD4 must
  // ignore their moved entries because their routines load literal data
  // blocks; F9A/FB2 are direct-open routines and must continue following
  // their moved pointers.
  constexpr uint16_t kMovedBigKeyLockOffset = 0x0100;
  constexpr uint16_t kMovedChestOffset = 0x0180;
  constexpr uint16_t kMovedOpenChestOffset = 0x0200;
  constexpr uint16_t kMovedBigChestOffset = 0x0280;
  constexpr uint16_t kMovedOpenBigChestOffset = 0x0300;
  constexpr uint16_t kMovedSmithyFurnaceOffset = 0x0400;
  constexpr uint16_t kMovedBigGrayRockOffset = 0x0480;
  constexpr uint16_t kMovedAgahnimsAltarOffset = 0x0580;
  constexpr uint16_t kMovedFortuneTellerRoomOffset = 0x0680;
  write_pointer(0xF98, kMovedBigKeyLockOffset);
  write_pointer(0xF99, kMovedChestOffset);
  write_pointer(0xF9A, kMovedOpenChestOffset);
  write_pointer(0xFB1, kMovedBigChestOffset);
  write_pointer(0xFB2, kMovedOpenBigChestOffset);
  write_pointer(0xFCC, kMovedSmithyFurnaceOffset);
  write_pointer(0xFAC, kMovedBigGrayRockOffset);
  write_pointer(0xFAD, kMovedAgahnimsAltarOffset);
  write_pointer(0xFD4, kMovedFortuneTellerRoomOffset);

  write_words(0x1494, 4, 0x0040);   // BigKeyLock literal
  write_words(0x149C, 4, 0x0080);   // Chest closed literal
  write_words(0x14A4, 4, 0x0100);   // Chest opened literal
  write_words(0x14AC, 12, 0x0200);  // BigChest closed literal
  write_words(0x14C4, 12, 0x0300);  // BigChest opened literal
  write_words(0x1F92, 48, 0x0280);  // SmithyFurnace literal
  write_words(0x0E62, 16, 0x0440);  // BigGrayRock literal
  write_words(0x1B4A, 84, 0x0080);  // AgahnimsAltar literal
  write_words(0x202E, 26, 0x0120);  // FortuneTellerRoom literal

  write_words(kMovedBigKeyLockOffset, 4, 0x03C0);
  write_words(kMovedChestOffset, 4, 0x03A0);
  write_words(kMovedOpenChestOffset, 4, 0x0180);
  write_words(kMovedBigChestOffset, 12, 0x0360);
  write_words(kMovedOpenBigChestOffset, 12, 0x0140);
  write_words(kMovedSmithyFurnaceOffset, 48, 0x0340);
  write_words(kMovedBigGrayRockOffset, 16, 0x0640);
  write_words(kMovedAgahnimsAltarOffset, 84, 0x0200);
  write_words(kMovedFortuneTellerRoomOffset, 26, 0x0320);

  auto lock = parser_->ParseObject(0xF98);
  auto chest = parser_->ParseObject(0xF99);
  auto open_chest = parser_->ParseObject(0xF9A);
  auto big_chest = parser_->ParseObject(0xFB1);
  auto open_big_chest = parser_->ParseObject(0xFB2);
  auto smithy_furnace = parser_->ParseObject(0xFCC);
  auto big_gray_rock = parser_->ParseObject(0xFAC);
  auto agahnims_altar = parser_->ParseObject(0xFAD);
  auto fortune_teller_room = parser_->ParseObject(0xFD4);
  ASSERT_TRUE(lock.ok());
  ASSERT_TRUE(chest.ok());
  ASSERT_TRUE(open_chest.ok());
  ASSERT_TRUE(big_chest.ok());
  ASSERT_TRUE(open_big_chest.ok());
  ASSERT_TRUE(smithy_furnace.ok());
  ASSERT_TRUE(big_gray_rock.ok());
  ASSERT_TRUE(agahnims_altar.ok());
  ASSERT_TRUE(fortune_teller_room.ok());

  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE((*lock)[i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0040 + i)));
    EXPECT_TRUE((*chest)[i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0080 + i)));
    EXPECT_TRUE((*chest)[4 + i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0100 + i)));
    EXPECT_TRUE((*open_chest)[i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0180 + i)));
  }
  for (int i = 0; i < 12; ++i) {
    EXPECT_TRUE((*big_chest)[i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0200 + i)));
    EXPECT_TRUE((*big_chest)[12 + i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0300 + i)));
    EXPECT_TRUE((*open_big_chest)[i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0140 + i)));
  }
  ASSERT_EQ(smithy_furnace->size(), 48u);
  for (int i = 0; i < 48; ++i) {
    EXPECT_TRUE((*smithy_furnace)[i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0280 + i)));
    EXPECT_FALSE((*smithy_furnace)[i] ==
                 gfx::WordToTileInfo(static_cast<uint16_t>(0x0340 + i)));
  }
  ASSERT_EQ(big_gray_rock->size(), 16u);
  for (int i = 0; i < 16; ++i) {
    EXPECT_TRUE((*big_gray_rock)[i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0440 + i)));
    EXPECT_FALSE((*big_gray_rock)[i] ==
                 gfx::WordToTileInfo(static_cast<uint16_t>(0x0640 + i)));
  }
  ASSERT_EQ(agahnims_altar->size(), 84u);
  for (int i = 0; i < 84; ++i) {
    EXPECT_TRUE((*agahnims_altar)[i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0080 + i)));
    EXPECT_FALSE((*agahnims_altar)[i] ==
                 gfx::WordToTileInfo(static_cast<uint16_t>(0x0200 + i)));
  }
  ASSERT_EQ(fortune_teller_room->size(), 26u);
  for (int i = 0; i < 26; ++i) {
    EXPECT_TRUE((*fortune_teller_room)[i] ==
                gfx::WordToTileInfo(static_cast<uint16_t>(0x0120 + i)));
    EXPECT_FALSE((*fortune_teller_room)[i] ==
                 gfx::WordToTileInfo(static_cast<uint16_t>(0x0320 + i)));
  }
}

TEST_F(ObjectParserTest, BombableFloorLoadsBothFourByFourStates) {
  auto result = parser_->ParseObject(0xFC7);
  ASSERT_TRUE(result.ok());
  ASSERT_EQ(result->size(), 32u);

  // The second state comes from fixed obj05BA, not the 16 words following
  // the object's obj0220 pointer.
  const auto& data = mock_rom_->data();
  const int table_addr =
      zelda3::kRoomObjectSubtype3 + ((0xFC7 - 0xF80) & 0x7F) * 2;
  const int intact_addr = zelda3::kRoomObjectTileAddress + data[table_addr] +
                          (static_cast<int>(data[table_addr + 1]) << 8);
  auto decode_at = [&](int address) {
    const uint16_t word =
        data[address] | (static_cast<uint16_t>(data[address + 1]) << 8);
    return gfx::WordToTileInfo(word);
  };
  constexpr int kStateTileCount = 16;
  const int open_addr = zelda3::kRoomObjectTileAddress + 0x05BA;
  for (int i = 0; i < kStateTileCount; ++i) {
    SCOPED_TRACE(::testing::Message() << "tile=" << i);
    EXPECT_TRUE((*result)[i] == decode_at(intact_addr + i * 2));
    EXPECT_TRUE((*result)[kStateTileCount + i] == decode_at(open_addr + i * 2));
  }
  EXPECT_FALSE((*result)[kStateTileCount] ==
               decode_at(intact_addr + kStateTileCount * 2));

  const auto draw_info = parser_->GetObjectDrawInfo(0xFC7);
  EXPECT_EQ(draw_info.tile_count, 32);
  EXPECT_EQ(draw_info.draw_routine_id, zelda3::DrawRoutineIds::kBombableFloor);
}

TEST_F(ObjectParserTest, GetObjectSubtype) {
  // Subtype 1: Object IDs 0x00-0xFF
  auto result1 = parser_->GetObjectSubtype(0x01);
  ASSERT_TRUE(result1.ok());
  EXPECT_EQ(result1->subtype, 1);

  // Subtype 2: Object IDs 0x100-0x1FF
  auto result2 = parser_->GetObjectSubtype(0x101);
  ASSERT_TRUE(result2.ok());
  EXPECT_EQ(result2->subtype, 2);

  // Subtype 3: Object IDs 0xF80-0xFFF (decoded from b3 >= 0xF8)
  // These map to table indices 0-127 via (id - 0xF80) & 0x7F
  auto result3 = parser_->GetObjectSubtype(0xF81);
  ASSERT_TRUE(result3.ok());
  EXPECT_EQ(result3->subtype, 3);
}

TEST_F(ObjectParserTest, ParseObjectSize) {
  // size_byte 0x09 = 0b00001001: size_x = 1 (bits 0-1), size_y = 2 (bits 2-3)
  auto result = parser_->ParseObjectSize(0x01, 0x09);
  ASSERT_TRUE(result.ok());

  const auto& size_info = result.value();
  EXPECT_EQ(size_info.width_tiles, 4);   // (1 + 1) * 2
  EXPECT_EQ(size_info.height_tiles, 6);  // (2 + 1) * 2
  EXPECT_TRUE(size_info.is_horizontal);
  EXPECT_TRUE(size_info.is_repeatable);
  EXPECT_EQ(size_info.repeat_count, 0x09);
}

TEST_F(ObjectParserTest, ParseObjectRoutine) {
  auto result = parser_->ParseObjectRoutine(0x01);
  ASSERT_TRUE(result.ok());

  const auto& routine_info = result.value();
  EXPECT_NE(routine_info.routine_ptr, 0);
  EXPECT_NE(routine_info.tile_ptr, 0);
  EXPECT_EQ(routine_info.tile_count, 8);
  EXPECT_TRUE(routine_info.is_repeatable);
  EXPECT_TRUE(routine_info.is_orientation_dependent);
}

TEST_F(ObjectParserTest, DrawInfoUsesSubtypeTileCountLookup) {
  auto info_subtype1 = parser_->GetObjectDrawInfo(0x33);
  EXPECT_EQ(info_subtype1.tile_count, 16);

  auto info_subtype2 = parser_->GetObjectDrawInfo(0x122);
  EXPECT_EQ(info_subtype2.tile_count, 20);

  auto info_subtype3 = parser_->GetObjectDrawInfo(0xFB1);
  EXPECT_EQ(info_subtype3.tile_count, 24);

  // 2026-04-25 audit: kSubtype1TileLengths previously stored 0 for
  // 0x47/0x48 and the parser defaulted to 8. The actual `Waterfall47`
  // routine reads 15 tiles and `Waterfall48` reads 9; the table now
  // carries those explicit counts so the parser's tile vector matches
  // what the routine consumes.
  auto info_waterfall47 = parser_->GetObjectDrawInfo(0x47);
  EXPECT_EQ(info_waterfall47.tile_count, 15);
  auto info_waterfall48 = parser_->GetObjectDrawInfo(0x48);
  EXPECT_EQ(info_waterfall48.tile_count, 9);
}

TEST_F(ObjectParserTest,
       CanonicalDoubledAndBarPayloadCountsMatchDrawerContracts) {
  struct TestCase {
    int16_t object_id;
    int expected_tiles;
    int expected_routine;
  };

  for (const auto& test_case : {
           TestCase{0x3C, 8,
                    zelda3::DrawRoutineIds::kRightwardsDoubled2x2spaced2_1to16},
           TestCase{0x4C, 9, zelda3::DrawRoutineIds::kRightwardsBar4x3_1to16},
           TestCase{0x8F, 4, zelda3::DrawRoutineIds::kDownwardsBar2x5_1to16},
       }) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << test_case.object_id);

    auto parsed = parser_->ParseObject(test_case.object_id);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_EQ(parsed->size(), static_cast<size_t>(test_case.expected_tiles));

    auto subtype = parser_->GetObjectSubtype(test_case.object_id);
    ASSERT_TRUE(subtype.ok()) << subtype.status();
    EXPECT_EQ(subtype->max_tile_count, test_case.expected_tiles);

    const auto draw_info = parser_->GetObjectDrawInfo(test_case.object_id);
    EXPECT_EQ(draw_info.tile_count, test_case.expected_tiles);
    EXPECT_EQ(draw_info.draw_routine_id, test_case.expected_routine);

    const auto* routine = zelda3::DrawRoutineRegistry::Get().GetRoutineInfo(
        test_case.expected_routine);
    ASSERT_NE(routine, nullptr);
    EXPECT_EQ(routine->min_tiles, test_case.expected_tiles);
  }
}

// 2026-04-25 ZScream parity diff. ZScream's `subtype1Lengths` array
// (`ZScreamDungeon/ZeldaFullEditor/Data/DungeonObjectData.cs:184`) is the
// upstream provenance source for `kSubtype1TileLengths` in
// `src/zelda3/dungeon/object_parser.cc`. A full byte-for-byte audit
// confirmed the original table provenance. Yaze keeps a small allowlist of
// routine-body-proven corrections where ZScream under-fetches or over-fetches.
//
// This test pins the parity result so future drift on either side is
// caught: a change in the production yaze table that contradicts ZScream
// at a non-divergent ID will fail; a new yaze divergence not in
// `kKnownDivergences` will fail; if ZScream fixes an allowlisted count
// upstream, the corresponding divergence assertion will fail and the
// allowlist can be retired entry by entry.
TEST_F(ObjectParserTest,
       Subtype1TileLengthsMatchZScreamReferenceExceptKnownDivergences) {
  // ZScream `subtype1Lengths` reference, copied verbatim from
  // ZeldaFullEditor/Data/DungeonObjectData.cs:184-202.
  // clang-format off
  static constexpr uint8_t kZScreamSubtype1Lengths[0xF8] = {
       4, 8, 8, 8, 8, 8, 8, 4, 4, 5, 5, 5, 5, 5, 5, 5,  // 0x00-0x0F
       5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,  // 0x10-0x1F
       5, 9, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 6,  // 0x20-0x2F
       6, 1, 1,16, 1, 1,16,16, 6, 8,12,12, 4, 8, 4, 3,  // 0x30-0x3F
       3, 3, 3, 3, 3, 3, 3, 0, 0, 8, 8, 4, 9,16,16,16,  // 0x40-0x4F
       1,18,18, 4, 1, 8, 8, 1, 1, 1, 1,18,18,15, 4, 3,  // 0x50-0x5F
       4, 8, 8, 8, 8, 8, 8, 4, 4, 3, 1, 1, 6, 6, 1, 1,  // 0x60-0x6F
      16, 1, 1,16,16, 8,16,16, 4, 1, 1, 4, 1, 4, 1, 8,  // 0x70-0x7F
       8,12,12,12,12,18,18, 8,12, 4, 3, 3, 3, 1, 1, 6,  // 0x80-0x8F
       8, 8, 4, 4,16, 4, 4, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 0x90-0x9F
       1, 1, 1, 1,24, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,  // 0xA0-0xAF
       1, 1,16, 3, 3, 8, 8, 8, 4, 4,16, 4, 4, 4, 1, 1,  // 0xB0-0xBF
       1,68, 1, 1, 8, 8, 8, 8, 8, 8, 8, 1, 1,28,28, 1,  // 0xC0-0xCF
       1, 8, 8, 0, 0, 0, 0, 1, 8, 8, 8, 8,21,16, 4, 8,  // 0xD0-0xDF
       8, 8, 8, 8, 8, 8, 8, 8, 8, 1, 1, 1, 1, 1, 1, 1,  // 0xE0-0xEF
       1, 1, 1, 1, 1, 1, 1, 1                            // 0xF0-0xF7
  };
  // clang-format on

  struct Divergence {
    int object_id;
    int yaze_value;
    const char* justification;
  };
  // Allowlist of known intentional yaze corrections of upstream ZScream
  // payload counts. Add entries only when the underlying routine body
  // proves the count divergence; cite the routine source location.
  static const Divergence kKnownDivergences[] = {
      {0x3C, 8,
       "DrawRightwardsDoubled2x2spaced2_1to16 (rightwards_routines.cc) "
       "indexes tiles[0..7]; ZScream's 4 under-fetches the second 2x2 "
       "stamp."},
      {0x47, 15,
       "DrawWaterfall47 (special_routines.cc) reads tiles[0..14]; "
       "ZScream's 0->8 fallback under-fetched and TileAtWrapped "
       "substituted wrong tiles for index>=8 (commits e9938002/c12c3178)."},
      {0x48, 9, "DrawWaterfall48 reads tiles[0..8]; same pattern as 0x47."},
      {0x76, 12,
       "DrawDownwardsDecor3x4spaced4_1to16 (downwards_routines.cc) reads "
       "tiles[0..11] (3 columns x 4 rows); ZScream's 16 over-fetches."},
      {0x77, 12, "Same routine as 0x76."},
      {0x8F, 4,
       "RoomDraw_DownwardsBar2x5_1to16 ($0197B5) reads four words from "
       "obj09B0 ($00A502..$00A508); six crosses into obj09B8."},
      {0xCD, 24,
       "RoomDraw_MovingWallWest reads obj072A words 0..23; ZScream's 28 "
       "over-fetches four words from obj075A."},
      {0xCE, 24,
       "RoomDraw_MovingWallEast reads obj075A words 0..23; ZScream's 28 "
       "over-fetches four words from obj078A."},
      {0xD3, 0, "DrawNothing wall-moved check; no tile payload is consumed."},
      {0xD4, 0, "DrawNothing wall-moved check; no tile payload is consumed."},
      {0xD5, 0, "DrawNothing wall-moved check; no tile payload is consumed."},
      {0xD6, 0, "DrawNothing wall-moved check; no tile payload is consumed."},
  };

  auto find_divergence = [&](int id) -> const Divergence* {
    for (const auto& d : kKnownDivergences) {
      if (d.object_id == id)
        return &d;
    }
    return nullptr;
  };

  for (int id = 0x00; id <= 0xF7; ++id) {
    SCOPED_TRACE(::testing::Message() << "object_id=0x" << std::hex << id);

    auto subtype_info = parser_->GetObjectSubtype(id);
    ASSERT_TRUE(subtype_info.ok());

    if (const Divergence* d = find_divergence(id)) {
      EXPECT_EQ(subtype_info->max_tile_count, d->yaze_value)
          << "Known yaze divergence drift: " << d->justification;
      // Sanity: the divergence row must actually differ from the ZScream
      // reference, otherwise the entry is stale and should be removed.
      const int zs_raw = kZScreamSubtype1Lengths[id];
      const int zs_effective = (zs_raw > 0) ? zs_raw : 8;
      EXPECT_NE(d->yaze_value, zs_effective)
          << "Stale allowlist entry: ZScream now matches yaze at 0x" << std::hex
          << id << " — drop the divergence row.";
    } else {
      const int zs_raw = kZScreamSubtype1Lengths[id];
      const int zs_effective = (zs_raw > 0) ? zs_raw : 8;
      EXPECT_EQ(subtype_info->max_tile_count, zs_effective)
          << "Drift from ZScream parity. If intentional, add an entry "
             "to kKnownDivergences with routine-body justification.";
    }
  }
}

TEST_F(ObjectParserTest, TurtleRockPipesProvideTwentyFourTiles) {
  // Routine-body proof (Waterfall47/48-tier under-fetch):
  // - 0xFBA, 0xFBB -> kVerticalTurtleRockPipe (102):
  //     special_routines.cc:430-437 stacks two 4x3 sections, reading
  //     tiles[0..11] then tiles[12..23] -> 24 tiles.
  // - 0xFBC, 0xFBD, 0xFDC (ASM 0x25C) -> kHorizontalTurtleRockPipe (103):
  //     DrawHorizontalTurtleRockPipe calls DrawNx4(columns=6, start=0),
  //     which reads a 6x4 column-major block -> 24 tiles.
  // Before the GetSubtype3TileCount special case landed, the parser
  // defaulted to 8 and TileAtWrapped substituted tiles[0..7] for
  // indices 8..23, mis-tiling the pipe sections. Pin the count via
  // both the ParseObject and GetObjectDrawInfo paths so neither
  // surface can regress to the wrap-substitution failure mode.
  for (int id : {0xFBA, 0xFBB, 0xFBC, 0xFBD, 0xFDC}) {
    SCOPED_TRACE(::testing::Message() << "object_id=0x" << std::hex << id);

    auto parsed = parser_->ParseObject(id);
    ASSERT_TRUE(parsed.ok());
    EXPECT_EQ(parsed.value().size(), 24u);
    EXPECT_NE(parsed.value().size(), 8u);

    auto info = parser_->GetObjectDrawInfo(id);
    EXPECT_EQ(info.tile_count, 24);
    EXPECT_NE(info.tile_count, 8);
  }
}

TEST_F(ObjectParserTest, BigWallDecorAliasesProvideTwentyFourTiles) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();

  for (int id : {0xFCB, 0xFF6, 0xFF7}) {
    SCOPED_TRACE(::testing::Message() << "object_id=0x" << std::hex << id);

    EXPECT_EQ(registry.GetRoutineIdForObject(id),
              zelda3::DrawRoutineIds::kBigWallDecor);

    const auto subtype = parser_->GetObjectSubtype(id);
    ASSERT_TRUE(subtype.ok());
    EXPECT_EQ(subtype->max_tile_count, 24);

    const auto parsed = parser_->ParseObject(id);
    ASSERT_TRUE(parsed.ok());
    EXPECT_EQ(parsed->size(), 24u);

    const auto info = parser_->GetObjectDrawInfo(id);
    EXPECT_EQ(info.tile_count, 24);
    EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kBigWallDecor);
  }
}

TEST_F(ObjectParserTest, TableBowlUsesEightTilesAndDedicatedRoutine) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();
  EXPECT_EQ(registry.GetRoutineIdForObject(0xFDA),
            zelda3::DrawRoutineIds::kTableBowl);

  const auto subtype = parser_->GetObjectSubtype(0xFDA);
  ASSERT_TRUE(subtype.ok());
  EXPECT_EQ(subtype->max_tile_count, 8);

  const auto parsed = parser_->ParseObject(0xFDA);
  ASSERT_TRUE(parsed.ok());
  EXPECT_EQ(parsed->size(), 8u);

  const auto info = parser_->GetObjectDrawInfo(0xFDA);
  EXPECT_EQ(info.tile_count, 8);
  EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kTableBowl);
}

TEST_F(ObjectParserTest, SmithyFurnaceUsesFortyEightTilesAndDedicatedRoutine) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();
  EXPECT_EQ(registry.GetRoutineIdForObject(0xFCC),
            zelda3::DrawRoutineIds::kSmithyFurnace);

  const auto subtype = parser_->GetObjectSubtype(0xFCC);
  ASSERT_TRUE(subtype.ok());
  EXPECT_EQ(subtype->max_tile_count, 48);

  const auto parsed = parser_->ParseObject(0xFCC);
  ASSERT_TRUE(parsed.ok());
  EXPECT_EQ(parsed->size(), 48u);

  const auto info = parser_->GetObjectDrawInfo(0xFCC);
  EXPECT_EQ(info.tile_count, 48);
  EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kSmithyFurnace);
}

TEST_F(ObjectParserTest, BigGrayRockUsesSixteenTilesAndDedicatedRoutine) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();
  EXPECT_EQ(registry.GetRoutineIdForObject(0xFAC),
            zelda3::DrawRoutineIds::kBigGrayRock);

  const auto subtype = parser_->GetObjectSubtype(0xFAC);
  ASSERT_TRUE(subtype.ok());
  EXPECT_EQ(subtype->max_tile_count, 16);

  const auto parsed = parser_->ParseObject(0xFAC);
  ASSERT_TRUE(parsed.ok());
  EXPECT_EQ(parsed->size(), 16u);

  const auto info = parser_->GetObjectDrawInfo(0xFAC);
  EXPECT_EQ(info.tile_count, 16);
  EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kBigGrayRock);
}

TEST_F(ObjectParserTest, AgahnimsAltarUsesEightyFourTilesAndDedicatedRoutine) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();
  EXPECT_EQ(registry.GetRoutineIdForObject(0xFAD),
            zelda3::DrawRoutineIds::kAgahnimsAltar);

  const auto subtype = parser_->GetObjectSubtype(0xFAD);
  ASSERT_TRUE(subtype.ok());
  EXPECT_EQ(subtype->max_tile_count, 84);

  const auto parsed = parser_->ParseObject(0xFAD);
  ASSERT_TRUE(parsed.ok());
  EXPECT_EQ(parsed->size(), 84u);

  const auto info = parser_->GetObjectDrawInfo(0xFAD);
  EXPECT_EQ(info.tile_count, 84);
  EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kAgahnimsAltar);
}

TEST_F(ObjectParserTest,
       FortuneTellerRoomUsesTwentySixTilesAndDedicatedRoutine) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();
  EXPECT_EQ(registry.GetRoutineIdForObject(0xFD4),
            zelda3::DrawRoutineIds::kFortuneTellerRoom);

  const auto subtype = parser_->GetObjectSubtype(0xFD4);
  ASSERT_TRUE(subtype.ok());
  EXPECT_EQ(subtype->max_tile_count, 26);

  const auto parsed = parser_->ParseObject(0xFD4);
  ASSERT_TRUE(parsed.ok());
  EXPECT_EQ(parsed->size(), 26u);

  const auto info = parser_->GetObjectDrawInfo(0xFD4);
  EXPECT_EQ(info.tile_count, 26);
  EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kFortuneTellerRoom);
}

TEST_F(ObjectParserTest, HammerPegUsesUsdasmSingle2x2RoutineAndFourTiles) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();
  EXPECT_EQ(registry.GetRoutineIdForObject(0xF96),
            zelda3::DrawRoutineIds::kSingle2x2);

  auto parsed = parser_->ParseObject(0xF96);
  ASSERT_TRUE(parsed.ok());
  EXPECT_EQ(parsed->size(), 4u);

  const auto info = parser_->GetObjectDrawInfo(0xF96);
  EXPECT_EQ(info.tile_count, 4);
  EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kSingle2x2);
}

TEST_F(ObjectParserTest, BarCornersLoadExactFourWordPayloadsAndRanges) {
  auto* data = mock_rom_->mutable_data();
  auto write_word = [&](int address, uint16_t word) {
    data[address] = static_cast<uint8_t>(word & 0xFF);
    data[address + 1] = static_cast<uint8_t>(word >> 8);
  };

  struct Case {
    int object_id;
    uint16_t offset;
    std::array<uint16_t, 4> words;
  };
  // USDASM bank_01 subtype-3 table entries 0x256-0x259 and their
  // RoomDrawObjectData payloads in bank_00. The blocks are contiguous, so any
  // over-read aliases the next corner.
  constexpr std::array<Case, 4> kCases = {{
      {0xFD6, 0x09B8, {0x0D46, 0x0DAB, 0x0D47, 0x4DAD}},
      {0xFD7, 0x09C0, {0x0DAB, 0x0D56, 0x4DAC, 0x0D57}},
      {0xFD8, 0x09C8, {0x0D47, 0x0DAD, 0x4D46, 0x4DAB}},
      {0xFD9, 0x09D0, {0x0DAC, 0x0D57, 0x4DAB, 0x4D56}},
  }};
  for (const auto& test_case : kCases) {
    write_word(zelda3::kRoomObjectSubtype3 + (test_case.object_id - 0xF80) * 2,
               test_case.offset);
    for (size_t i = 0; i < test_case.words.size(); ++i) {
      write_word(zelda3::kRoomObjectTileAddress + test_case.offset +
                     static_cast<int>(i) * 2,
                 test_case.words[i]);
    }
  }
  // First word of obj09D8, which follows the last corner block.
  write_word(zelda3::kRoomObjectTileAddress + 0x09D8, 0x0940);

  auto& registry = zelda3::DrawRoutineRegistry::Get();
  for (const auto& test_case : kCases) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << test_case.object_id);
    EXPECT_EQ(registry.GetRoutineIdForObject(test_case.object_id),
              zelda3::DrawRoutineIds::kSingle2x2);

    auto parsed = parser_->ParseObject(test_case.object_id);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    ASSERT_EQ(parsed->size(), 4u);
    for (size_t i = 0; i < test_case.words.size(); ++i) {
      EXPECT_EQ(gfx::TileInfoToWord((*parsed)[i]), test_case.words[i])
          << "word " << i;
    }

    const auto info = parser_->GetObjectDrawInfo(test_case.object_id);
    EXPECT_EQ(info.tile_count, 4);
    EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kSingle2x2);

    auto ranges = parser_->ResolveTileReadRanges(test_case.object_id);
    ASSERT_TRUE(ranges.ok()) << ranges.status();
    const int begin = zelda3::kRoomObjectTileAddress + test_case.offset;
    EXPECT_THAT(*ranges, ::testing::ElementsAre(zelda3::ObjectTileReadRange{
                             static_cast<uint32_t>(begin),
                             static_cast<uint32_t>(begin + 8)}));
  }
}

TEST_F(ObjectParserTest, DrawInfoOrientationFollowsRoutineCategory) {
  auto horizontal = parser_->GetObjectDrawInfo(0x33);
  EXPECT_TRUE(horizontal.is_horizontal);
  EXPECT_FALSE(horizontal.is_vertical);

  auto vertical = parser_->GetObjectDrawInfo(0x60);
  EXPECT_FALSE(vertical.is_horizontal);
  EXPECT_TRUE(vertical.is_vertical);

  auto diagonal = parser_->GetObjectDrawInfo(0x09);
  EXPECT_FALSE(diagonal.is_horizontal);
  EXPECT_FALSE(diagonal.is_vertical);
}

TEST_F(ObjectParserTest, DrawInfoMapsSubtype2CornerRoutinesToUsdasmParity) {
  auto corner_4x4_both = parser_->GetObjectDrawInfo(0x108);
  EXPECT_EQ(corner_4x4_both.draw_routine_id, 35);
  EXPECT_TRUE(corner_4x4_both.both_layers);
  EXPECT_EQ(corner_4x4_both.tile_count, 16);

  auto weird_bottom = parser_->GetObjectDrawInfo(0x110);
  EXPECT_EQ(weird_bottom.draw_routine_id, 36);
  EXPECT_TRUE(weird_bottom.both_layers);
  EXPECT_EQ(weird_bottom.tile_count, 12);

  auto weird_top = parser_->GetObjectDrawInfo(0x114);
  EXPECT_EQ(weird_top.draw_routine_id, 37);
  EXPECT_TRUE(weird_top.both_layers);
  EXPECT_EQ(weird_top.tile_count, 12);
}

TEST_F(ObjectParserTest,
       DrawInfoUsesRegistryRoutineMappingForSubtype1Midrange) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();

  for (int id : {0x40, 0x47, 0x48, 0x4C, 0x4D, 0x50, 0x5D, 0x5F}) {
    SCOPED_TRACE(id);
    auto info = parser_->GetObjectDrawInfo(id);
    EXPECT_EQ(info.draw_routine_id, registry.GetRoutineIdForObject(id));
  }
}

TEST_F(ObjectParserTest,
       DrawInfoMatchesRegistryForAllSubtype1Objects_CustomFlagOnOff) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();

  for (bool enabled : {false, true}) {
    ScopedCustomObjectsFlag scoped_flag(enabled);

    const int expected_custom_routine =
        enabled ? zelda3::DrawRoutineIds::kCustomObject
                : zelda3::DrawRoutineIds::kNothing;

    for (int id = 0x00; id <= 0xF7; ++id) {
      SCOPED_TRACE(::testing::Message() << "custom=" << enabled
                                        << " object_id=0x" << std::hex << id);

      const int expected_routine = registry.GetRoutineIdForObject(id);
      ASSERT_GE(expected_routine, 0);

      auto info = parser_->GetObjectDrawInfo(id);
      EXPECT_EQ(info.draw_routine_id, expected_routine);

      const zelda3::DrawRoutineInfo* routine =
          registry.GetRoutineInfo(expected_routine);
      if (routine != nullptr) {
        EXPECT_EQ(info.routine_name, routine->name);
        EXPECT_EQ(info.both_layers, routine->draws_to_both_bgs);
      } else {
        EXPECT_EQ(info.routine_name, "DefaultSolid");
        EXPECT_FALSE(info.both_layers);
      }

      auto subtype = parser_->GetObjectSubtype(id);
      ASSERT_TRUE(subtype.ok());
      EXPECT_EQ(info.tile_count, subtype->max_tile_count);
    }

    EXPECT_EQ(parser_->GetObjectDrawInfo(0x31).draw_routine_id,
              expected_custom_routine);
    EXPECT_EQ(parser_->GetObjectDrawInfo(0x32).draw_routine_id,
              expected_custom_routine);
  }
}

// 2026-04-25 audit follow-up: pin the registry mappings for the
// subtype-2 / subtype-3 over-fetch clusters identified by
// `zelda3-hacking-expert`. These IDs currently take the parser's
// 8-tile fallback even though their bound routines read fewer tiles
// (`Rightwards2x2_1to16` reads 4, `RightwardsStatue2x3spaced2_1to16`
// reads 6, `DrawSingle2x2` reads 4). The over-fetch is harmless — the
// routines reference fixed
// indices below their span and ignore the trailing slots — so this
// test does NOT mirror the parser's tile-count table; it pins the
// audit's id→routine mapping at the registry level so a future
// routing refactor can't silently invalidate the audit's premise.
//
// If/when the production tile-count fallback tightens, the parser's
// existing `DetectsType2Objects` / `DetectsType3Objects` tests will
// surface that change directly.
TEST_F(ObjectParserTest, OverFetchClusterIdsRouteToAuditedRoutines) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();

  // Subtype-2: routine 4 is `Rightwards2x2_1to16` (reads tiles[0..3]).
  for (int id : {0x118, 0x119, 0x11A, 0x11B, 0x11E, 0x127, 0x12B, 0x134}) {
    SCOPED_TRACE(::testing::Message()
                 << "id=0x" << std::hex << id << " expects routine 4");
    EXPECT_EQ(registry.GetRoutineIdForObject(id), 4);
  }
  // Subtype-2: routine 28 is `RightwardsStatue2x3spaced2_1to16`
  // (reads tiles[0..5]).
  for (int id : {0x11D, 0x121, 0x126}) {
    SCOPED_TRACE(::testing::Message()
                 << "id=0x" << std::hex << id << " expects routine 28");
    EXPECT_EQ(registry.GetRoutineIdForObject(id), 28);
  }
  // Subtype-3: routine 110 is `DrawSingle2x2` (reads tiles[0..3]).
  // Cluster scoped to IDs explicitly mapped in the registry; the
  // initial audit listed a broader set, but registry diff showed the
  // others fall through to a different default routine.
  for (int id : {0xF90, 0xF91, 0xF93, 0xFAB, 0xFAF, 0xFB0, 0xFC9, 0xFCA, 0xFDE,
                 0xFDF, 0xFF5}) {
    SCOPED_TRACE(::testing::Message()
                 << "id=0x" << std::hex << id << " expects routine 110");
    EXPECT_EQ(registry.GetRoutineIdForObject(id), 110);
  }
  // Subtype-3: routine 39 dispatches stateful F99 and fixed-open F9A by ID.
  for (int id : {0xF99, 0xF9A}) {
    SCOPED_TRACE(::testing::Message()
                 << "id=0x" << std::hex << id << " expects routine 39");
    EXPECT_EQ(registry.GetRoutineIdForObject(id), 39);
  }
}

TEST_F(ObjectParserTest, MarioPortraitUsesFullFourByTwoPayload) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();
  EXPECT_EQ(registry.GetRoutineIdForObject(0x12A),
            zelda3::DrawRoutineIds::kWaterHopStairsA);

  const auto subtype = parser_->GetObjectSubtype(0x12A);
  ASSERT_TRUE(subtype.ok());
  EXPECT_EQ(subtype->max_tile_count, 8);

  const auto tiles = parser_->ParseObject(0x12A);
  ASSERT_TRUE(tiles.ok());
  EXPECT_EQ(tiles->size(), 8u);
}

TEST_F(ObjectParserTest, MagicBatAltarUsesFiftySixTilesAndDedicatedRoutine) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();
  EXPECT_EQ(registry.GetRoutineIdForObject(0x13F),
            zelda3::DrawRoutineIds::kMagicBatAltar);

  const auto subtype = parser_->GetObjectSubtype(0x13F);
  ASSERT_TRUE(subtype.ok());
  EXPECT_EQ(subtype->max_tile_count, 56);

  const auto parsed = parser_->ParseObject(0x13F);
  ASSERT_TRUE(parsed.ok());
  EXPECT_EQ(parsed->size(), 56u);

  const auto info = parser_->GetObjectDrawInfo(0x13F);
  EXPECT_EQ(info.tile_count, 56);
  EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kMagicBatAltar);
}

TEST_F(ObjectParserTest, VitreousGooDamageUsesEightTilesAndDedicatedRoutine) {
  constexpr uint16_t kVitreousGooOffset = 0x1060;
  auto* data = mock_rom_->mutable_data();
  const int table_address = zelda3::kRoomObjectSubtype3 + (0xFFB - 0xF80) * 2;
  data[table_address] = static_cast<uint8_t>(kVitreousGooOffset & 0xFF);
  data[table_address + 1] = static_cast<uint8_t>(kVitreousGooOffset >> 8);

  auto& registry = zelda3::DrawRoutineRegistry::Get();
  EXPECT_EQ(registry.GetRoutineIdForObject(0xFFB),
            zelda3::DrawRoutineIds::kVitreousGooDamage);

  const auto subtype = parser_->GetObjectSubtype(0xFFB);
  ASSERT_TRUE(subtype.ok());
  EXPECT_EQ(subtype->max_tile_count, 8);

  const auto parsed = parser_->ParseObject(0xFFB);
  ASSERT_TRUE(parsed.ok());
  EXPECT_EQ(parsed->size(), 8u);

  const auto ranges = parser_->ResolveTileReadRanges(0xFFB);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_THAT(*ranges, ::testing::ElementsAre(zelda3::ObjectTileReadRange{
                           zelda3::kRoomObjectTileAddress + kVitreousGooOffset,
                           zelda3::kRoomObjectTileAddress + kVitreousGooOffset +
                               8 * 2}));

  const auto info = parser_->GetObjectDrawInfo(0xFFB);
  EXPECT_EQ(info.tile_count, 8);
  EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kVitreousGooDamage);
}

TEST_F(ObjectParserTest, EnabledStarSwitchAndLitTorchUseFixedTwoByTwoPayload) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();

  for (int id : {0x11F, 0x120}) {
    SCOPED_TRACE(::testing::Message() << "id=0x" << std::hex << id);
    EXPECT_EQ(registry.GetRoutineIdForObject(id),
              zelda3::DrawRoutineIds::kSingle2x2);

    const auto subtype = parser_->GetObjectSubtype(id);
    ASSERT_TRUE(subtype.ok());
    EXPECT_EQ(subtype->max_tile_count, 4);

    const auto tiles = parser_->ParseObject(id);
    ASSERT_TRUE(tiles.ok());
    EXPECT_EQ(tiles->size(), 4u);
  }
}

TEST_F(ObjectParserTest,
       UnusedSubtype3WaterfallPlaceholdersUseSixAndEighteenTilePayloads) {
  auto& registry = zelda3::DrawRoutineRegistry::Get();

  for (int id : {0xFB4, 0xFB5, 0xFB8, 0xFB9}) {
    SCOPED_TRACE(::testing::Message() << "id=0x" << std::hex << id);
    EXPECT_EQ(registry.GetRoutineIdForObject(id),
              zelda3::DrawRoutineIds::kSingle3x2);

    const auto subtype = parser_->GetObjectSubtype(id);
    ASSERT_TRUE(subtype.ok());
    EXPECT_EQ(subtype->max_tile_count, 6);

    const auto tiles = parser_->ParseObject(id);
    ASSERT_TRUE(tiles.ok());
    EXPECT_EQ(tiles->size(), 6u);

    const auto info = parser_->GetObjectDrawInfo(id);
    EXPECT_EQ(info.tile_count, 6);
    EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kSingle3x2);
  }

  for (int id : {0xFB6, 0xFB7}) {
    SCOPED_TRACE(::testing::Message() << "id=0x" << std::hex << id);
    EXPECT_EQ(registry.GetRoutineIdForObject(id),
              zelda3::DrawRoutineIds::kRightwards3x6);

    const auto subtype = parser_->GetObjectSubtype(id);
    ASSERT_TRUE(subtype.ok());
    EXPECT_EQ(subtype->max_tile_count, 18);

    const auto tiles = parser_->ParseObject(id);
    ASSERT_TRUE(tiles.ok());
    EXPECT_EQ(tiles->size(), 18u);

    const auto info = parser_->GetObjectDrawInfo(id);
    EXPECT_EQ(info.tile_count, 18);
    EXPECT_EQ(info.draw_routine_id, zelda3::DrawRoutineIds::kRightwards3x6);
  }

  // Controls: straight interroom stairs (0xF9E, 16 tiles) and glove pot
  // (0xFAB, default 8-tile subtype-3 span on Single2x2) stay unchanged.
  const auto f9e_info = parser_->GetObjectDrawInfo(0xF9E);
  EXPECT_EQ(f9e_info.tile_count, 16);
  EXPECT_EQ(f9e_info.draw_routine_id,
            zelda3::DrawRoutineIds::kStraightInterRoomStairs);

  const auto fab_info = parser_->GetObjectDrawInfo(0xFAB);
  EXPECT_EQ(fab_info.tile_count, 8);
  EXPECT_EQ(fab_info.draw_routine_id, zelda3::DrawRoutineIds::kSingle2x2);
}

TEST_F(ObjectParserTest, InvalidObjectId) {
  auto result = parser_->ParseObject(-1);
  EXPECT_FALSE(result.ok());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(ObjectParserTest, NullRom) {
  zelda3::ObjectParser null_parser(nullptr);
  auto result = null_parser.ParseObject(0x01);
  EXPECT_FALSE(result.ok());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
}

}  // namespace test
}  // namespace yaze
