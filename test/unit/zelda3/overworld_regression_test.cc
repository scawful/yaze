#include "zelda3/overworld/overworld.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <vector>

#include "rom/rom.h"
#include "zelda3/overworld/diggable_tiles.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze {
namespace zelda3 {

TEST(OverworldAreaTransitionTest,
     LoadedRectangularHalvesPreserveNeighborTransitions) {
  Rom rom;
  std::vector<uint8_t> bytes(0x200000, 0);
  bytes[OverworldCustomASMHasBeenApplied] = 3;
  for (int i = 0; i < kNumOverworldMaps; ++i) {
    bytes[GetOverworldMapParentIdExpanded() + i] = i;
  }
  for (int world : {0, 0x40, 0x80}) {
    const int wide = world + (world == 0x80 ? 0x10 : 0x30);
    const int tall = world + 0x02;
    for (int map : {wide, wide + 1}) {
      bytes[kOverworldScreenSize + map] = 2;
      bytes[GetOverworldMapParentIdExpanded() + map] = wide;
    }
    for (int map : {tall, tall + 8}) {
      bytes[kOverworldScreenSize + map] = 3;
      bytes[GetOverworldMapParentIdExpanded() + map] = tall;
    }
  }
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  Overworld overworld(&rom);
  auto& maps =
      const_cast<std::vector<OverworldMap>&>(overworld.overworld_maps());
  maps.reserve(kNumOverworldMaps);
  for (int i = 0; i < kNumOverworldMaps; ++i) {
    maps.emplace_back(i, &rom);
  }
  overworld.AssignMapSizes(maps);
  ASSERT_TRUE(overworld.SaveLargeMapsExpanded().ok());

  const auto expect_word = [&rom](int address, uint16_t expected) {
    const auto word = rom.ReadWord(address);
    ASSERT_TRUE(word.ok()) << word.status();
    EXPECT_EQ(*word, expected) << address;
  };
  for (int world : {0, 0x40, 0x80}) {
    SCOPED_TRACE(world);
    const int wide = world + (world == 0x80 ? 0x10 : 0x30);
    const int tall = world + 0x02;
    EXPECT_EQ(maps[wide].large_index(), 0);
    EXPECT_EQ(maps[wide + 1].large_index(), 1);
    EXPECT_EQ(maps[wide + 1].parent(), wide);
    EXPECT_EQ(maps[wide + 1].area_size(), AreaSizeEnum::WideArea);
    EXPECT_FALSE(maps[wide + 1].is_large_map());
    EXPECT_EQ(maps[tall].large_index(), 0);
    EXPECT_EQ(maps[tall + 8].large_index(), 2);
    EXPECT_EQ(maps[tall + 8].parent(), tall);
    EXPECT_EQ(maps[tall + 8].area_size(), AreaSizeEnum::TallArea);
    EXPECT_FALSE(maps[tall + 8].is_large_map());
    // Both directions across the right/bottom halves need their offsets.
    expect_word(GetOverworldScreenChange4Expanded() + (wide - 7) * 2, 0x0FC0);
    expect_word(GetOverworldScreenChange3Expanded() + (wide + 9) * 2, 0x17C0);
    expect_word(GetOverworldScreenChange1Expanded() + (tall + 9) * 2, 0xF060);
    expect_word(GetOverworldScreenChange2Expanded() + (tall + 7) * 2, 0xF040);
  }
  // Kalyxo's reported corruption: area $29 above the wide $30/$31 pair.
  expect_word(GetOverworldScreenChange4Expanded() + 0x29 * 2, 0x0FC0);
}

TEST(OverworldAreaTransitionTest, StaggeredWideAreasKeepDownwardTilemapOrigin) {
  Rom rom;
  std::vector<uint8_t> bytes(0x200000, 0);
  bytes[OverworldCustomASMHasBeenApplied] = 3;
  for (int i = 0; i < kNumOverworldMaps; ++i) {
    bytes[GetOverworldMapParentIdExpanded() + i] = i;
  }
  // The right half of $20/$21 is directly above the left half of $29/$2A.
  for (int parent : {0x20, 0x29}) {
    for (int map : {parent, parent + 1}) {
      bytes[kOverworldScreenSize + map] = 2;
      bytes[GetOverworldMapParentIdExpanded() + map] = parent;
    }
  }
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  Overworld overworld(&rom);
  auto& maps =
      const_cast<std::vector<OverworldMap>&>(overworld.overworld_maps());
  maps.reserve(kNumOverworldMaps);
  for (int i = 0; i < kNumOverworldMaps; ++i) {
    maps.emplace_back(i, &rom);
  }
  overworld.AssignMapSizes(maps);
  ASSERT_EQ(maps[0x21].large_index(), 1);
  ASSERT_TRUE(overworld.SaveLargeMapsExpanded().ok());

  const auto adjustment =
      rom.ReadWord(GetOverworldScreenChange3Expanded() + 0x29 * 2);
  ASSERT_TRUE(adjustment.ok()) << adjustment.status();
  EXPECT_EQ(*adjustment, 0x17C0);
  // The down-transition consumer masks $84 with $007F before adding this
  // word. Remove the source's right-half $0040 offset without changing the
  // normal destination-left $1800 row; $07C0 would select $0800 instead.
  EXPECT_EQ((0x0040 & 0x007F) + *adjustment, 0x1800);
}

TEST(OverworldExitRegressionTest,
     DefaultRecordHasInitializedFieldsAndExitType) {
  OverworldExit exit;
  EXPECT_EQ(exit.entity_type_, GameEntity::kExit);
  EXPECT_EQ(exit.map_id_, 0);
  EXPECT_EQ(exit.entity_id_, 0);
  EXPECT_EQ(exit.x_, 0);
  EXPECT_EQ(exit.y_, 0);
  EXPECT_EQ(exit.game_x_, 0);
  EXPECT_EQ(exit.game_y_, 0);
  EXPECT_EQ(exit.room_id_, 0);
  EXPECT_EQ(exit.map_pos_, 0);
  EXPECT_EQ(exit.x_player_, 0);
  EXPECT_EQ(exit.y_player_, 0);
  EXPECT_EQ(exit.x_scroll_, 0);
  EXPECT_EQ(exit.y_scroll_, 0);
  EXPECT_EQ(exit.x_camera_, 0);
  EXPECT_EQ(exit.y_camera_, 0);
  EXPECT_EQ(exit.scroll_mod_x_, 0);
  EXPECT_EQ(exit.scroll_mod_y_, 0);
  EXPECT_EQ(exit.door_type_1_, 0);
  EXPECT_EQ(exit.door_type_2_, 0);
  EXPECT_FALSE(exit.deleted_);
  EXPECT_FALSE(exit.is_hole_);
  EXPECT_TRUE(exit.is_automatic_);
}

TEST(OverworldExitRegressionTest,
     AutomaticMoveNearOriginClampsBeforeNarrowing) {
  OverworldExit exit;
  exit.x_ = 32;
  exit.y_ = 32;

  exit.UpdateMapProperties(0, nullptr);

  EXPECT_EQ(exit.game_x_, 2);
  EXPECT_EQ(exit.game_y_, 2);
  EXPECT_EQ(exit.x_player_, 32);
  EXPECT_EQ(exit.y_player_, 32);
  EXPECT_EQ(exit.x_scroll_, 0);
  EXPECT_EQ(exit.y_scroll_, 0);
  EXPECT_EQ(exit.x_camera_, 127);
  EXPECT_EQ(exit.y_camera_, 111);
  EXPECT_EQ(exit.map_pos_, 0);
}

TEST(OverworldExitRegressionTest,
     B0MoveSaveReloadPreservesMapAndLandingFields) {
  // This is a serializer fixture, not an allocation or runtime admission.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  std::vector<OverworldExit> exits(kNumOverworldExits);
  auto& exit = exits[0x29];
  exit.room_id_ = 0x83;
  exit.x_ = 32;
  exit.y_ = 3104;
  exit.scroll_mod_x_ = 0x12;
  exit.scroll_mod_y_ = 0x34;
  exit.door_type_1_ = 0x5678;
  exit.door_type_2_ = 0x9ABC;
  exit.UpdateMapProperties(0xB0, nullptr);

  ASSERT_TRUE(SaveExits(&rom, exits).ok());
  const auto loaded = LoadExits(&rom);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  const auto& actual = (*loaded)[0x29];
  EXPECT_EQ(actual.map_id_, 0xB0);
  EXPECT_EQ(actual.room_id_, 0x83);
  EXPECT_EQ(actual.game_x_, 2);
  EXPECT_EQ(actual.game_y_, 2);
  EXPECT_EQ(actual.x_player_, 32);
  EXPECT_EQ(actual.y_player_, 3104);
  EXPECT_EQ(actual.x_scroll_, 0);
  EXPECT_EQ(actual.y_scroll_, 3072);
  EXPECT_EQ(actual.x_camera_, 127);
  EXPECT_EQ(actual.y_camera_, 3183);
  EXPECT_EQ(actual.map_pos_, 0);
  EXPECT_EQ(actual.scroll_mod_x_, 0x12);
  EXPECT_EQ(actual.scroll_mod_y_, 0x34);
  EXPECT_EQ(actual.door_type_1_, 0x5678);
  EXPECT_EQ(actual.door_type_2_, 0x9ABC);
  EXPECT_FALSE(actual.deleted_);
}

TEST(OverworldExitRegressionTest, ManualMoveKeepsAuthoredCameraAndScroll) {
  OverworldExit exit;
  exit.is_automatic_ = false;
  exit.x_scroll_ = 224;
  exit.y_scroll_ = 3168;
  exit.x_camera_ = 359;
  exit.y_camera_ = 3279;
  exit.x_ = 352;
  exit.y_ = 3248;

  exit.UpdateMapProperties(0xB0, nullptr);

  EXPECT_EQ(exit.x_player_, 352);
  EXPECT_EQ(exit.y_player_, 3248);
  EXPECT_EQ(exit.x_scroll_, 224);
  EXPECT_EQ(exit.y_scroll_, 3168);
  EXPECT_EQ(exit.x_camera_, 359);
  EXPECT_EQ(exit.y_camera_, 3279);
  EXPECT_EQ(exit.map_pos_, 0x031C);
}

TEST(OverworldExitRegressionTest, MissingContextMapUsesSmallAreaFallback) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  Overworld overworld(&rom);
  ASSERT_EQ(overworld.overworld_map(0xB0), nullptr);
  OverworldExit exit;
  exit.x_ = 32;
  exit.y_ = 3104;

  exit.UpdateMapProperties(0xB0, &overworld);

  EXPECT_EQ(exit.map_id_, 0xB0);
  EXPECT_EQ(exit.x_scroll_, 0);
  EXPECT_EQ(exit.y_scroll_, 3072);
  EXPECT_EQ(exit.x_camera_, 127);
  EXPECT_EQ(exit.y_camera_, 3183);
}

TEST(OverworldExitRegressionTest,
     DeletedRecordSaveReloadChangesOnlyPlayerSentinel) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  std::vector<OverworldExit> exits(kNumOverworldExits);
  exits[0x29] = OverworldExit(0x83, 0xB0, 0x031C, 3168, 224, 3248, 352, 3279,
                              359, 0x12, 0x34, 0x5678, 0x9ABC);
  ASSERT_TRUE(SaveExits(&rom, exits).ok());
  const auto before = rom.vector();
  exits[0x29].deleted_ = true;

  ASSERT_TRUE(SaveExits(&rom, exits).ok());
  const auto loaded = LoadExits(&rom);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  const auto& actual = (*loaded)[0x29];
  EXPECT_TRUE(actual.deleted_);
  EXPECT_EQ(actual.x_player_, 0xFFFF);
  EXPECT_EQ(actual.y_player_, 0xFFFF);
  EXPECT_EQ(actual.room_id_, 0x83);
  EXPECT_EQ(actual.map_id_, 0xB0);
  EXPECT_EQ(actual.x_camera_, 359);
  EXPECT_EQ(actual.y_camera_, 3279);
  // Serialization retains the source coordinates for Undo.
  EXPECT_EQ(exits[0x29].x_player_, 352);
  EXPECT_EQ(exits[0x29].y_player_, 3248);
  auto expected = before;
  for (const int address : {OWExitXPlayer, OWExitYPlayer}) {
    expected[address + 0x29 * 2] = 0xFF;
    expected[address + 0x29 * 2 + 1] = 0xFF;
  }
  EXPECT_EQ(rom.vector(), expected);
}

TEST(OverworldExitRegressionTest,
     SaveReloadPreservesExistingRecordsAndAuxiliaryBytes) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  std::vector<OverworldExit> exits(kNumOverworldExits);
  exits[5] = OverworldExit(0x180, 0x12, 0x1357, 1010, 1000, 1048, 1032, 1111,
                           1222, 0xE1, 0xF2, 0xABCD, 0x5678);
  exits[7] = OverworldExit(0xFFFF, 0xFF, 0x2468, 10, 20, 0xFFFF, 0xFFFF, 30, 40,
                           0x12, 0x34, 0x56, 0x78);
  ASSERT_TRUE(SaveExits(&rom, exits).ok());
  ASSERT_TRUE(rom.WriteByte(kSpecialOverworldReturnScreen, 0xA7).ok());
  ASSERT_TRUE(rom.WriteByte(kSpecialOverworldReturnScreen + 2, 0xB8).ok());
  ASSERT_TRUE(rom.WriteByte(kSpecialOverworldReturnScreen + 4, 0xC9).ok());
  for (int i = 0; i < 6; ++i)
    ASSERT_TRUE(rom.WriteByte(0x15724 + i, 0x5A).ok());
  const auto before = rom.vector();
  auto loaded = LoadExits(&rom);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_TRUE((*loaded)[7].deleted_);
  EXPECT_EQ((*loaded)[7].room_id_, 0xFFFF);
  EXPECT_EQ((*loaded)[7].map_id_, 0xFF);

  ASSERT_TRUE(SaveExits(&rom, *loaded).ok());
  EXPECT_EQ(rom.vector(), before);
  // Only an authored destination change may synchronize this auxiliary map.
  (*loaded)[5].map_id_ = 0x13;
  ASSERT_TRUE(SaveExits(&rom, *loaded).ok());
  EXPECT_EQ(rom.vector()[kSpecialOverworldReturnScreen], 0x13);
  EXPECT_EQ(rom.vector()[kSpecialOverworldReturnScreen + 2], 0xB8);
  EXPECT_EQ(rom.vector()[kSpecialOverworldReturnScreen + 4], 0xC9);
  for (int i = 0; i < 6; ++i)
    EXPECT_EQ(rom.vector()[0x15724 + i], 0x5A);
}

TEST(OverworldExitRegressionTest, SpecialRoomsWriteBank0EScreenIdsOnly) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0x5A)).ok());
  std::vector<OverworldExit> exits(kNumOverworldExits);
  exits[1] = OverworldExit(0x180, 0x11, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  exits[2] = OverworldExit(0x181, 0x22, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  exits[3] = OverworldExit(0x182, 0x33, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  ASSERT_TRUE(SaveExits(&rom, exits).ok());
  EXPECT_EQ(rom.vector()[kSpecialOverworldReturnScreen + 0], 0x11);
  EXPECT_EQ(rom.vector()[kSpecialOverworldReturnScreen + 2], 0x22);
  EXPECT_EQ(rom.vector()[kSpecialOverworldReturnScreen + 4], 0x33);
  for (int i = 0; i < 6; ++i)
    EXPECT_EQ(rom.vector()[0x15724 + i], 0x5A) << i;
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom.vector()).ok());
  const auto loaded = LoadExits(&reopened);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ((*loaded)[1].room_id_, 0x180);
  EXPECT_EQ((*loaded)[1].map_id_, 0x11);
  EXPECT_EQ((*loaded)[2].room_id_, 0x181);
  EXPECT_EQ((*loaded)[3].map_id_, 0x33);
}

TEST(OverworldExitRegressionTest,
     MissingRomAndShortVectorAreRejectedBeforeWrites) {
  std::vector<OverworldExit> exits(kNumOverworldExits);
  EXPECT_EQ(SaveExits(nullptr, exits).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(LoadExits(nullptr).status().code(),
            absl::StatusCode::kInvalidArgument);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto before = rom.vector();
  exits[0].room_id_ = 0x83;
  exits.resize(kNumOverworldExits - 1);

  EXPECT_EQ(SaveExits(&rom, exits).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(rom.vector(), before);
}

TEST(OverworldExitRegressionTest, TruncatedLastTableIsRejectedBeforeAnyWrite) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  rom.mutable_vector().resize(OWExitDoorType2 + kNumOverworldExits * 2 - 1);
  const auto before = rom.vector();
  std::vector<OverworldExit> exits(kNumOverworldExits);
  exits[0].room_id_ = 0x83;
  exits[0].map_id_ = 0xB0;

  EXPECT_EQ(SaveExits(&rom, exits).code(), absl::StatusCode::kOutOfRange);
  EXPECT_EQ(rom.vector(), before);
}

class OverworldRegressionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Skip tests on Linux CI - these require SDL/graphics system initialization
#if defined(__linux__)
    GTEST_SKIP() << "Overworld tests require graphics context";
#endif
    rom_ = std::make_unique<Rom>();
    // 2MB ROM filled with 0x00
    std::vector<uint8_t> mock_rom_data(0x200000, 0x00);

    // Initialize minimal data to prevent crashes during Load
    // Message IDs
    for (int i = 0; i < 160; i++) {
      mock_rom_data[0x3F51D + (i * 2)] = 0x00;
      mock_rom_data[0x3F51D + (i * 2) + 1] = 0x00;
    }
    // Area graphics/palettes
    for (int i = 0; i < 160; i++) {
      mock_rom_data[0x7C9C + i] = 0x00;
      mock_rom_data[0x7D1C + i] = 0x00;
    }
    // Screen sizes - Set ALL to Small (0x01) initially
    for (int i = 0; i < 160; i++) {
      mock_rom_data[0x1788D + i] = 0x01;
    }
    // Parent table - identity for LW so DW mirrors correctly (+0x40)
    for (int i = 0; i < 64; i++) {
      mock_rom_data[0x125EC + i] = static_cast<uint8_t>(i);
    }
    // Sprite sets/palettes
    for (int i = 0; i < 160; i++) {
      mock_rom_data[0x7A41 + i] = 0x00;
      mock_rom_data[0x7B41 + i] = 0x00;
    }

    rom_->LoadFromData(mock_rom_data);
    overworld_ = std::make_unique<Overworld>(rom_.get());
  }

  void TearDown() override {
    overworld_.reset();
    rom_.reset();
  }

  std::unique_ptr<Rom> rom_;
  std::unique_ptr<Overworld> overworld_;

  void PopulateOverworldMaps() {
    auto& maps =
        const_cast<std::vector<OverworldMap>&>(overworld_->overworld_maps());
    maps.clear();
    maps.reserve(kNumOverworldMaps);
    for (int i = 0; i < kNumOverworldMaps; ++i) {
      maps.emplace_back(i, rom_.get());
    }
  }

  gfx::Tile16 SolidPaletteTile16(uint8_t palette) {
    gfx::TileInfo info(0, palette, false, false, false);
    return gfx::Tile16(info, info, info, info);
  }

  std::vector<gfx::Tile16> SolidPaletteTestTiles16() {
    return {SolidPaletteTile16(0), SolidPaletteTile16(1),
            SolidPaletteTile16(2)};
  }
};

TEST_F(OverworldRegressionTest, VersionHelperLogic) {
  // This test verifies the logic we WANT to implement.

  // Vanilla (0xFF)
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0xFF;
  uint8_t version = (*rom_)[OverworldCustomASMHasBeenApplied];

  // The BUG:
  // EXPECT_TRUE(version >= 3);

  // The FIX:
  // With OverworldVersionHelper, this should now be correctly identified as Vanilla
  auto ov_version = OverworldVersionHelper::GetVersion(*rom_);
  EXPECT_EQ(ov_version, OverworldVersion::kVanilla);
  EXPECT_FALSE(OverworldVersionHelper::SupportsAreaEnum(ov_version));

  // ZScream v3 (0x03)
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x03;
  ov_version = OverworldVersionHelper::GetVersion(*rom_);
  EXPECT_EQ(ov_version, OverworldVersion::kZSCustomV3);
  EXPECT_TRUE(OverworldVersionHelper::SupportsAreaEnum(ov_version));
}

TEST_F(OverworldRegressionTest, DeathMountainPaletteUsesExactParents) {
  // Treat ROM as vanilla so parent_ stays equal to index
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0xFF;

  // The Death Mountain rule picks the animated sheet shown in the top half
  // of slot 7; the bottom half keeps the world's sheet 7.
  OverworldMap dm_map_lw(0x03, rom_.get());
  dm_map_lw.LoadAreaGraphics();
  EXPECT_EQ(dm_map_lw.animated_sheet(), 0x59);

  OverworldMap dm_map_dw(0x45, rom_.get());
  dm_map_dw.LoadAreaGraphics();
  EXPECT_EQ(dm_map_dw.animated_sheet(), 0x59);

  OverworldMap non_dm_map(0x04, rom_.get());
  non_dm_map.LoadAreaGraphics();
  EXPECT_EQ(non_dm_map.animated_sheet(), 0x5B);
}

// =============================================================================
// Save Function Version Check Tests
// These tests verify that save functions check ROM version before writing
// to custom address space (0x140000+) to prevent vanilla ROM corruption.
// =============================================================================

TEST_F(OverworldRegressionTest,
       SaveAreaSpecificBGColors_VanillaRom_SkipsWrite) {
  // Set version to Vanilla (0xFF)
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0xFF;

  // Record original data at custom address
  uint8_t original_byte = (*rom_)[OverworldCustomAreaSpecificBGPalette];

  // Call save - should be a no-op for vanilla
  auto status = overworld_->SaveAreaSpecificBGColors();
  ASSERT_TRUE(status.ok());

  // Verify data was NOT modified
  EXPECT_EQ((*rom_)[OverworldCustomAreaSpecificBGPalette], original_byte);
}

TEST_F(OverworldRegressionTest, SaveAreaSpecificBGColors_V1Rom_SkipsWrite) {
  // Set version to v1
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x01;

  // Record original data at custom address
  uint8_t original_byte = (*rom_)[OverworldCustomAreaSpecificBGPalette];

  // Call save - should be a no-op for v1 (only v2+ supports custom BG colors)
  auto status = overworld_->SaveAreaSpecificBGColors();
  ASSERT_TRUE(status.ok());

  // Verify data was NOT modified
  EXPECT_EQ((*rom_)[OverworldCustomAreaSpecificBGPalette], original_byte);
}

TEST_F(OverworldRegressionTest, SaveAreaSpecificBGColors_V2Rom_Writes) {
  // Set version to v2 (supports custom BG colors)
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x02;

  // Create a standalone map and set its BG color
  OverworldMap test_map(0, rom_.get());
  test_map.set_area_specific_bg_color(0x7FFF);

  // We can't easily test full write without loading overworld.
  // Instead, verify that version check passes for v2
  auto version = OverworldVersionHelper::GetVersion(*rom_);
  EXPECT_TRUE(OverworldVersionHelper::SupportsCustomBGColors(version));
}

TEST_F(OverworldRegressionTest, SaveCustomOverworldASM_VanillaRom_SkipsWrite) {
  // Set version to Vanilla
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0xFF;

  // Record original data at custom enable flag address
  uint8_t original_byte = (*rom_)[OverworldCustomAreaSpecificBGEnabled];

  // Call save - should be a no-op for vanilla
  auto status =
      overworld_->SaveCustomOverworldASM(true, true, true, true, true, true);
  ASSERT_TRUE(status.ok());

  // Verify enable flags were NOT modified
  EXPECT_EQ((*rom_)[OverworldCustomAreaSpecificBGEnabled], original_byte);
}

TEST_F(OverworldRegressionTest,
       SaveCustomOverworldDataPreservesDisabledTables) {
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x03;
  (*rom_)[OverworldCustomAreaSpecificBGEnabled] = 0x00;
  (*rom_)[OverworldCustomMainPaletteEnabled] = 0x00;
  (*rom_)[OverworldCustomMosaicEnabled] = 0x00;
  (*rom_)[OverworldCustomAnimatedGFXEnabled] = 0x00;
  (*rom_)[OverworldCustomSubscreenOverlayEnabled] = 0x00;
  (*rom_)[OverworldCustomTileGFXGroupEnabled] = 0x00;
  PopulateOverworldMaps();

  (*rom_)[OverworldCustomAreaSpecificBGPalette] = 0xA1;
  (*rom_)[OverworldCustomMainPaletteArray] = 0xA2;
  (*rom_)[OverworldCustomMosaicArray] = 0xA3;
  (*rom_)[OverworldCustomAnimatedGFXArray] = 0xA4;
  (*rom_)[OverworldCustomSubscreenOverlayArray] = 0xA5;
  (*rom_)[OverworldCustomTileGFXGroupArray] = 0xA6;

  ASSERT_TRUE(overworld_->SaveCustomOverworldData().ok());

  EXPECT_EQ((*rom_)[OverworldCustomAreaSpecificBGPalette], 0xA1);
  EXPECT_EQ((*rom_)[OverworldCustomMainPaletteArray], 0xA2);
  EXPECT_EQ((*rom_)[OverworldCustomMosaicArray], 0xA3);
  EXPECT_EQ((*rom_)[OverworldCustomAnimatedGFXArray], 0xA4);
  EXPECT_EQ((*rom_)[OverworldCustomSubscreenOverlayArray], 0xA5);
  EXPECT_EQ((*rom_)[OverworldCustomTileGFXGroupArray], 0xA6);
}

TEST_F(OverworldRegressionTest,
       SaveCustomOverworldDataPreservesEnabledFlagEncoding) {
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x03;
  (*rom_)[OverworldCustomMosaicEnabled] = 0x01;
  PopulateOverworldMaps();

  ASSERT_TRUE(overworld_->SaveCustomOverworldData().ok());

  EXPECT_EQ((*rom_)[OverworldCustomMosaicEnabled], 0x01);
}

TEST_F(OverworldRegressionTest, SaveDiggableTiles_VanillaRom_SkipsWrite) {
  // Set version to Vanilla
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0xFF;

  // Record original data at diggable tiles enable address
  uint8_t original_byte = (*rom_)[kOverworldCustomDiggableTilesEnabled];

  // Call save - should be a no-op for vanilla
  auto status = overworld_->SaveDiggableTiles();
  ASSERT_TRUE(status.ok());

  // Verify enable flag was NOT modified
  EXPECT_EQ((*rom_)[kOverworldCustomDiggableTilesEnabled], original_byte);
}

TEST_F(OverworldRegressionTest, SaveDiggableTiles_V2Rom_SkipsWrite) {
  // Set version to v2 (diggable tiles require v3+)
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x02;

  // Record original data at diggable tiles enable address
  uint8_t original_byte = (*rom_)[kOverworldCustomDiggableTilesEnabled];

  // Call save - should be a no-op for v2
  auto status = overworld_->SaveDiggableTiles();
  ASSERT_TRUE(status.ok());

  // Verify enable flag was NOT modified
  EXPECT_EQ((*rom_)[kOverworldCustomDiggableTilesEnabled], original_byte);
}

// On v3 ROMs the diggable addresses hold ZSCustomOverworld data: a settings
// byte at 0x140149 (Oracle of Secrets keeps its bridge color there) and the
// default GFX groups + expanded parent table at 0x140980-0x1409BF.
TEST_F(OverworldRegressionTest, SaveDiggableTiles_V3Rom_KeepsZsTables) {
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x03;
  (*rom_)[kOverworldCustomDiggableTilesEnabled] = 0x69;
  for (int i = 0; i < kDiggableTilesBitfieldSize; ++i) {
    (*rom_)[kOverworldCustomDiggableTilesArray + i] =
        static_cast<uint8_t>(0x3A + i);
  }
  overworld_->mutable_diggable_tiles()->SetDiggable(0x034, true);

  // Twice: the old code wrote 0xFF on the first save, then read 0xFF back as
  // "disabled" and wrote vanilla bits over the GFX groups on the second.
  ASSERT_TRUE(overworld_->SaveDiggableTiles().ok());
  ASSERT_TRUE(overworld_->LoadDiggableTiles().ok());
  ASSERT_TRUE(overworld_->SaveDiggableTiles().ok());

  EXPECT_EQ((*rom_)[kOverworldCustomDiggableTilesEnabled], 0x69);
  for (int i = 0; i < kDiggableTilesBitfieldSize; ++i) {
    EXPECT_EQ((*rom_)[kOverworldCustomDiggableTilesArray + i],
              static_cast<uint8_t>(0x3A + i))
        << "byte " << i;
  }
}

TEST_F(OverworldRegressionTest, LoadDiggableTiles_V3Rom_UsesVanillaDefaults) {
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x03;
  (*rom_)[kOverworldCustomDiggableTilesEnabled] = 0x69;
  for (int i = 0; i < kDiggableTilesBitfieldSize; ++i) {
    (*rom_)[kOverworldCustomDiggableTilesArray + i] = 0xFF;
  }

  ASSERT_TRUE(overworld_->LoadDiggableTiles().ok());

  EXPECT_EQ(overworld_->diggable_tiles().GetDiggableCount(),
            kNumVanillaDiggableTiles);
}

TEST_F(OverworldRegressionTest, SupportsCustomBGColors_VersionMatrix) {
  // Test the feature support matrix for custom BG colors

  // Vanilla - should NOT support
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0xFF;
  EXPECT_FALSE(OverworldVersionHelper::SupportsCustomBGColors(
      OverworldVersionHelper::GetVersion(*rom_)));

  // v1 - should NOT support
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x01;
  EXPECT_FALSE(OverworldVersionHelper::SupportsCustomBGColors(
      OverworldVersionHelper::GetVersion(*rom_)));

  // v2 - should support
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x02;
  EXPECT_TRUE(OverworldVersionHelper::SupportsCustomBGColors(
      OverworldVersionHelper::GetVersion(*rom_)));

  // v3 - should support
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x03;
  EXPECT_TRUE(OverworldVersionHelper::SupportsCustomBGColors(
      OverworldVersionHelper::GetVersion(*rom_)));
}

TEST_F(OverworldRegressionTest, SupportsAreaEnum_VersionMatrix) {
  // Test the feature support matrix for area enum (v3+ features)

  // Vanilla - should NOT support
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0xFF;
  EXPECT_FALSE(OverworldVersionHelper::SupportsAreaEnum(
      OverworldVersionHelper::GetVersion(*rom_)));

  // v1 - should NOT support
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x01;
  EXPECT_FALSE(OverworldVersionHelper::SupportsAreaEnum(
      OverworldVersionHelper::GetVersion(*rom_)));

  // v2 - should NOT support
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x02;
  EXPECT_FALSE(OverworldVersionHelper::SupportsAreaEnum(
      OverworldVersionHelper::GetVersion(*rom_)));

  // v3 - should support
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x03;
  EXPECT_TRUE(OverworldVersionHelper::SupportsAreaEnum(
      OverworldVersionHelper::GetVersion(*rom_)));
}

TEST_F(OverworldRegressionTest,
       SaveMapProperties_DarkWorldDoesNotOverwriteLightWorldSpriteTables) {
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0xFF;
  PopulateOverworldMaps();

  auto* light_map = overworld_->mutable_overworld_map(0x04);
  auto* dark_map = overworld_->mutable_overworld_map(0x44);
  ASSERT_NE(light_map, nullptr);
  ASSERT_NE(dark_map, nullptr);

  light_map->set_sprite_graphics(1, 0x21);
  light_map->set_sprite_graphics(2, 0x22);
  light_map->set_sprite_palette(2, 0x07);
  dark_map->set_sprite_graphics(0, 0x5A);
  dark_map->set_sprite_palette(0, 0x0A);
  (*rom_)[kOverworldSpritePaletteIds + 192 + 0x44] = 0xEE;

  ASSERT_TRUE(overworld_->SaveMapProperties().ok());

  EXPECT_EQ((*rom_)[kOverworldSpriteset + 0x40 + 0x04], 0x21);
  EXPECT_EQ((*rom_)[kOverworldSpriteset + 0x80 + 0x04], 0x22);
  EXPECT_EQ((*rom_)[kOverworldSpriteset + 0x80 + 0x44], 0x5A);
  EXPECT_EQ((*rom_)[kOverworldSpritePaletteIds + 0x80 + 0x04], 0x07);
  EXPECT_EQ((*rom_)[kOverworldSpritePaletteIds + 0x80 + 0x44], 0x0A);
  EXPECT_EQ((*rom_)[kOverworldSpritePaletteIds + 192 + 0x44], 0xEE);
}

TEST_F(OverworldRegressionTest,
       SaveMapProperties_V3PersistsSpecialWorldToExpandedTables) {
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x03;
  PopulateOverworldMaps();

  auto* special_map = overworld_->mutable_overworld_map(0x81);
  ASSERT_NE(special_map, nullptr);
  special_map->set_area_graphics(0x66);
  special_map->set_area_palette(0x77);
  special_map->set_sprite_graphics(0, 0x12);
  special_map->set_sprite_palette(0, 0x05);
  (*rom_)[kOverworldSpecialSpriteGFXGroup + 0x01] = 0xE1;
  (*rom_)[kOverworldSpecialSpritePalette + 0x01] = 0xE2;

  ASSERT_TRUE(overworld_->SaveMapProperties().ok());

  EXPECT_EQ((*rom_)[kAreaGfxIdPtr + 0x81], 0x66);
  EXPECT_EQ((*rom_)[kOverworldPalettesScreenToSetNew + 0x81], 0x77);
  EXPECT_EQ((*rom_)[kOverworldSpecialSpriteGfxGroupExpandedTemp + 0x01], 0x12);
  EXPECT_EQ((*rom_)[kOverworldSpecialSpritePaletteExpandedTemp + 0x01], 0x05);
  EXPECT_EQ((*rom_)[kOverworldSpecialSpriteGFXGroup + 0x01], 0xE1);
  EXPECT_EQ((*rom_)[kOverworldSpecialSpritePalette + 0x01], 0xE2);
}

TEST_F(OverworldRegressionTest,
       BuildBitmapDerivesDarkWorldCoordinatesFromMapId) {
  OverworldMap map(kDarkWorldMapIdStart, rom_.get());
  auto tiles16 = SolidPaletteTestTiles16();
  OverworldBlockset dark_world(0x200, std::vector<uint16_t>(0x200, 0));
  dark_world[0][0] = 1;

  ASSERT_TRUE(map.BuildTileset().ok());
  ASSERT_TRUE(
      map.BuildTiles16Gfx(tiles16, static_cast<int>(tiles16.size())).ok());
  ASSERT_TRUE(map.BuildBitmap(dark_world).ok());

  ASSERT_FALSE(map.bitmap_data().empty());
  EXPECT_EQ(map.bitmap_data()[0], 0x10);
}

TEST_F(OverworldRegressionTest,
       BuildBitmapDerivesSpecialWorldCoordinatesFromMapId) {
  OverworldMap map(kSpecialWorldMapIdStart, rom_.get());
  auto tiles16 = SolidPaletteTestTiles16();
  OverworldBlockset special_world(0x200, std::vector<uint16_t>(0x200, 0));
  special_world[0][0] = 2;

  ASSERT_TRUE(map.BuildTileset().ok());
  ASSERT_TRUE(
      map.BuildTiles16Gfx(tiles16, static_cast<int>(tiles16.size())).ok());
  ASSERT_TRUE(map.BuildBitmap(special_world).ok());

  ASSERT_FALSE(map.bitmap_data().empty());
  EXPECT_EQ(map.bitmap_data()[0], 0x20);
}

// =============================================================================
// Wide/tall child quadrants. The transition savers read large_index() to tell
// the right half of a wide area (1) and the bottom half of a tall area (2)
// from the parent (0). Oracle of Secrets' docks are wide area $30/$31.
// =============================================================================

// The fixture fills the screen size table with 0x01, which v3 reads as large.
// v3 stores 0 small, 1 large, 2 wide, 3 tall; start every map small.
namespace {
void UseV3SmallScreenSizes(Rom& rom) {
  rom[OverworldCustomASMHasBeenApplied] = 0x03;
  for (int i = 0; i < kSpecialWorldMapIdStart + 0x20; i++) {
    rom[kOverworldScreenSize + i] = 0x00;
    rom[GetOverworldMapParentIdExpanded() + i] = static_cast<uint8_t>(i);
  }
}
}  // namespace

TEST_F(OverworldRegressionTest, AssignMapSizes_WideAndTallChildrenGetQuadrant) {
  UseV3SmallScreenSizes(*rom_);
  (*rom_)[kOverworldScreenSize + 0x30] =
      static_cast<uint8_t>(AreaSizeEnum::WideArea);
  (*rom_)[kOverworldScreenSize + 0x31] =
      static_cast<uint8_t>(AreaSizeEnum::WideArea);
  (*rom_)[kOverworldScreenSize + 0x05] =
      static_cast<uint8_t>(AreaSizeEnum::TallArea);
  (*rom_)[kOverworldScreenSize + 0x0D] =
      static_cast<uint8_t>(AreaSizeEnum::TallArea);
  PopulateOverworldMaps();
  auto& maps =
      const_cast<std::vector<OverworldMap>&>(overworld_->overworld_maps());

  overworld_->AssignMapSizes(maps);

  EXPECT_EQ(maps[0x30].area_size(), AreaSizeEnum::WideArea);
  EXPECT_EQ(maps[0x30].parent(), 0x30);
  EXPECT_EQ(maps[0x30].large_index(), 0);
  EXPECT_EQ(maps[0x31].area_size(), AreaSizeEnum::WideArea);
  EXPECT_EQ(maps[0x31].parent(), 0x30);
  EXPECT_EQ(maps[0x31].large_index(), 1);
  EXPECT_FALSE(maps[0x31].is_large_map());

  EXPECT_EQ(maps[0x05].area_size(), AreaSizeEnum::TallArea);
  EXPECT_EQ(maps[0x05].large_index(), 0);
  EXPECT_EQ(maps[0x0D].area_size(), AreaSizeEnum::TallArea);
  EXPECT_EQ(maps[0x0D].parent(), 0x05);
  EXPECT_EQ(maps[0x0D].large_index(), 2);
  EXPECT_FALSE(maps[0x0D].is_large_map());
}

TEST_F(OverworldRegressionTest,
       SaveLargeMapsExpanded_SmallMapsBesideWideRightHalfKeepOffsets) {
  UseV3SmallScreenSizes(*rom_);
  (*rom_)[kOverworldScreenSize + 0x30] =
      static_cast<uint8_t>(AreaSizeEnum::WideArea);
  (*rom_)[kOverworldScreenSize + 0x31] =
      static_cast<uint8_t>(AreaSizeEnum::WideArea);
  PopulateOverworldMaps();
  overworld_->AssignMapSizes(
      const_cast<std::vector<OverworldMap>&>(overworld_->overworld_maps()));

  const auto status = overworld_->SaveLargeMapsExpanded();
  ASSERT_TRUE(status.ok()) << status;

  auto read_word = [&](int address) {
    return static_cast<uint16_t>((*rom_)[address] |
                                 ((*rom_)[address + 1] << 8));
  };
  // ByScreen4 (transitioning up): $29 sits above the right half $31.
  const int by_screen4 = GetOverworldScreenChange4Expanded();
  EXPECT_EQ(read_word(by_screen4 + 0x29 * 2), 0x0FC0);
  EXPECT_EQ(read_word(by_screen4 + 0x28 * 2), 0x1000);
  // ByScreen3 (transitioning down): $39 sits below the right half $31.
  const int by_screen3 = GetOverworldScreenChange3Expanded();
  EXPECT_EQ(read_word(by_screen3 + 0x39 * 2), 0x17C0);
  EXPECT_EQ(read_word(by_screen3 + 0x38 * 2), 0x1800);
}

TEST_F(OverworldRegressionTest,
       ConfigureMultiAreaMap_WideAndTallChildrenGetQuadrant) {
  (*rom_)[OverworldCustomASMHasBeenApplied] = 0x03;
  PopulateOverworldMaps();
  // SaveDiggableTiles() caches the ROM version that ConfigureMultiAreaMap
  // checks; on v3 it writes nothing.
  ASSERT_TRUE(overworld_->SaveDiggableTiles().ok());

  ASSERT_TRUE(
      overworld_->ConfigureMultiAreaMap(0x30, AreaSizeEnum::WideArea).ok());
  EXPECT_EQ(overworld_->overworld_map(0x30)->large_index(), 0);
  EXPECT_EQ(overworld_->overworld_map(0x31)->large_index(), 1);
  EXPECT_EQ(overworld_->overworld_map(0x31)->parent(), 0x30);

  ASSERT_TRUE(
      overworld_->ConfigureMultiAreaMap(0x30, AreaSizeEnum::TallArea).ok());
  EXPECT_EQ(overworld_->overworld_map(0x30)->large_index(), 0);
  EXPECT_EQ(overworld_->overworld_map(0x38)->large_index(), 2);
  EXPECT_EQ(overworld_->overworld_map(0x38)->parent(), 0x30);
  EXPECT_EQ(overworld_->overworld_map(0x31)->area_size(),
            AreaSizeEnum::SmallArea);
  EXPECT_EQ(overworld_->overworld_map(0x31)->large_index(), 0);
}

// =============================================================================
// P1-02: Deleted OverworldItem must not persist after save
// =============================================================================

TEST_F(OverworldRegressionTest, SaveItems_DeletedItemsExcludedFromRom) {
  // Create three items on map 0, then mark the middle one deleted.
  // After SaveItems + LoadItems round-trip only two items should remain.

  std::vector<OverworldItem> items;
  // Item A: id=1, map 0, game coords (2, 3)
  OverworldItem item_a(/*id=*/1, /*room_map_id=*/0, /*x=*/32, /*y=*/48,
                       /*bg2=*/false);
  // Item B: id=2, map 0, game coords (4, 5) -- will be deleted
  OverworldItem item_b(/*id=*/2, /*room_map_id=*/0, /*x=*/64, /*y=*/80,
                       /*bg2=*/false);
  item_b.deleted = true;
  // Item C: id=3, map 0, game coords (6, 7)
  OverworldItem item_c(/*id=*/3, /*room_map_id=*/0, /*x=*/96, /*y=*/112,
                       /*bg2=*/false);

  items.push_back(item_a);
  items.push_back(item_b);
  items.push_back(item_c);

  // Save items to ROM (the free function already skips deleted items).
  auto save_status = SaveItems(rom_.get(), items);
  ASSERT_TRUE(save_status.ok()) << save_status.message();

  // Reload items from ROM. We need OverworldMaps for LoadItems.
  // Construct minimal maps (small area, parent == index).
  std::vector<OverworldMap> maps;
  maps.reserve(kNumOverworldMaps);
  for (int i = 0; i < kNumOverworldMaps; ++i) {
    maps.emplace_back(i, rom_.get());
  }

  auto loaded_or = LoadItems(rom_.get(), maps);
  ASSERT_TRUE(loaded_or.ok()) << loaded_or.status().message();
  const auto& loaded = loaded_or.value();

  // Only the two non-deleted items should have been saved and reloaded.
  EXPECT_EQ(loaded.size(), 2u);

  // Verify the deleted item (id=2) is absent.
  bool found_deleted =
      std::any_of(loaded.begin(), loaded.end(),
                  [](const OverworldItem& it) { return it.id_ == 2; });
  EXPECT_FALSE(found_deleted)
      << "Deleted item (id=2) should not appear after save/load round-trip";

  // Verify the surviving items are present.
  bool found_a =
      std::any_of(loaded.begin(), loaded.end(),
                  [](const OverworldItem& it) { return it.id_ == 1; });
  bool found_c =
      std::any_of(loaded.begin(), loaded.end(),
                  [](const OverworldItem& it) { return it.id_ == 3; });
  EXPECT_TRUE(found_a) << "Item A (id=1) should survive save/load";
  EXPECT_TRUE(found_c) << "Item C (id=3) should survive save/load";
}

TEST_F(OverworldRegressionTest, SaveItems_AllDeletedProducesEmptyRoundTrip) {
  // If every item is deleted, the round-trip should yield zero items.
  std::vector<OverworldItem> items;
  OverworldItem item(/*id=*/5, /*room_map_id=*/0, /*x=*/16, /*y=*/16,
                     /*bg2=*/false);
  item.deleted = true;
  items.push_back(item);

  auto save_status = SaveItems(rom_.get(), items);
  ASSERT_TRUE(save_status.ok()) << save_status.message();

  std::vector<OverworldMap> maps;
  maps.reserve(kNumOverworldMaps);
  for (int i = 0; i < kNumOverworldMaps; ++i) {
    maps.emplace_back(i, rom_.get());
  }

  auto loaded_or = LoadItems(rom_.get(), maps);
  ASSERT_TRUE(loaded_or.ok()) << loaded_or.status().message();
  EXPECT_EQ(loaded_or.value().size(), 0u);
}

TEST_F(OverworldRegressionTest, CompactDeletedItemsFromVector) {
  // Verify that the erase-remove idiom used in Overworld::SaveItems()
  // correctly compacts the vector, removing deleted items in-place.
  std::vector<OverworldItem> items;
  items.emplace_back(/*id=*/1, /*room_map_id=*/0, /*x=*/0, /*y=*/0,
                     /*bg2=*/false);
  items.emplace_back(/*id=*/2, /*room_map_id=*/0, /*x=*/16, /*y=*/0,
                     /*bg2=*/false);
  items.emplace_back(/*id=*/3, /*room_map_id=*/0, /*x=*/32, /*y=*/0,
                     /*bg2=*/false);

  items[0].deleted = true;
  items[2].deleted = true;

  // Apply the same erase-remove idiom used in Overworld::SaveItems()
  items.erase(
      std::remove_if(items.begin(), items.end(),
                     [](const OverworldItem& it) { return it.deleted; }),
      items.end());

  ASSERT_EQ(items.size(), 1u);
  EXPECT_EQ(items[0].id_, 2);
  EXPECT_FALSE(items[0].deleted);
}

}  // namespace zelda3
}  // namespace yaze
