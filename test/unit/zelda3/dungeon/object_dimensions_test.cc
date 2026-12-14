#include <algorithm>
#include <array>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/geometry/object_geometry.h"
#include "zelda3/dungeon/moving_wall_semantics.h"
#include "zelda3/dungeon/object_dimensions.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze {
namespace zelda3 {

// =============================================================================
// DrawRoutineRegistry Object Mapping Tests (Phase 1)
// =============================================================================

TEST(DrawRoutineRegistryTest, GetRoutineIdForRepresentativeObjects) {
  auto& reg = DrawRoutineRegistry::Get();
  // 0x00 -> routine 0 (Rightwards2x2_1to15or32)
  EXPECT_EQ(reg.GetRoutineIdForObject(0x00), 0);
  // 0x09 -> routine 5 (DiagonalAcute_1to16)
  EXPECT_EQ(reg.GetRoutineIdForObject(0x09), 5);
  // 0x60 -> routine 7 (Downwards2x2_1to15or32)
  EXPECT_EQ(reg.GetRoutineIdForObject(0x60), 7);
  // 0xF9 -> routine 39 (Chest)
  EXPECT_EQ(reg.GetRoutineIdForObject(0xF9), 39);
  // 0xC0 -> routine 56 (4x4BlocksIn4x4SuperSquare)
  EXPECT_EQ(reg.GetRoutineIdForObject(0xC0), 56);
  // 0x49 -> routine 40 (Rightwards4x2_1to16)
  EXPECT_EQ(reg.GetRoutineIdForObject(0x49), 40);
  // 0x55 -> routine 41 (RightwardsDecor4x2spaced8_1to16)
  EXPECT_EQ(reg.GetRoutineIdForObject(0x55), 41);
  // 0x51 -> routine 42 (RightwardsCannonHole4x3_1to16)
  EXPECT_EQ(reg.GetRoutineIdForObject(0x51), 42);
  // Type 2: 0x100 -> fixed RoomDraw_4x4, without subtype-1 repetition.
  EXPECT_EQ(reg.GetRoutineIdForObject(0x100), DrawRoutineIds::kActual4x4);
  // Type 3: 0xF80 -> routine 94 (EmptyWaterFace)
  EXPECT_EQ(reg.GetRoutineIdForObject(0xF80), 94);
}

TEST(DrawRoutineRegistryTest, UnmappedObjectReturnsNegativeOne) {
  auto& reg = DrawRoutineRegistry::Get();
  // 0xF8 is now mapped (routine 39), use truly unmapped IDs
  EXPECT_EQ(reg.GetRoutineIdForObject(0x7FFF), -1);
  EXPECT_EQ(reg.GetRoutineIdForObject(0xFFFF), -1);
}

TEST(DrawRoutineRegistryTest, RegistryMatchesObjectDrawer) {
  // Verify the registry returns the same IDs as ObjectDrawer for key objects
  Rom rom;
  std::vector<uint8_t> mock(1024 * 1024, 0);
  rom.LoadFromData(mock);
  ObjectDrawer drawer(&rom, 0);
  auto& reg = DrawRoutineRegistry::Get();

  for (int16_t obj_id : {0x00, 0x09, 0x22, 0x60, 0xA4, 0xC0, 0xF9}) {
    EXPECT_EQ(drawer.GetDrawRoutineId(obj_id),
              reg.GetRoutineIdForObject(obj_id))
        << "Mismatch for object 0x" << std::hex << obj_id;
  }
}

TEST(DrawRoutineRegistryTest, Subtype3SpecialMappingsHaveRegisteredRoutines) {
  auto& reg = DrawRoutineRegistry::Get();

  for (int16_t object_id :
       {0x0122, 0x012C, 0x013E, 0x0F90, 0x0F92, 0x0FB1, 0x0FD5,
        0x0FBA, 0x0FBC, 0x0FAC, 0x0FAD, 0x0FE0, 0x0FE6, 0x0FE9,
        0x0FEB, 0x0FF0, 0x0FF1, 0x0FF2, 0x0FF8, 0x0047, 0x0048}) {
    int routine_id = reg.GetRoutineIdForObject(object_id);
    ASSERT_GE(routine_id, 0) << "Object 0x" << std::hex << object_id;
    EXPECT_NE(reg.GetRoutineInfo(routine_id), nullptr)
        << "Object 0x" << std::hex << object_id
        << " maps to unregistered routine " << std::dec << routine_id;
  }
}

TEST(DrawRoutineRegistryTest, AllMappedSubtypeRangesHaveRegisteredRoutines) {
  auto& reg = DrawRoutineRegistry::Get();

  auto expect_registered = [&](int16_t object_id) {
    int routine_id = reg.GetRoutineIdForObject(object_id);
    ASSERT_GE(routine_id, 0) << "Unmapped object 0x" << std::hex << object_id;
    EXPECT_NE(reg.GetRoutineInfo(routine_id), nullptr)
        << "Object 0x" << std::hex << object_id
        << " maps to unregistered routine " << std::dec << routine_id;
  };

  // Complete subtype-1 coverage.
  for (int id = 0x00; id <= 0xFF; ++id) {
    expect_registered(static_cast<int16_t>(id));
  }

  // Complete subtype-2 coverage.
  for (int id = 0x100; id <= 0x13F; ++id) {
    expect_registered(static_cast<int16_t>(id));
  }

  // Complete subtype-3 coverage.
  for (int id = 0xF80; id <= 0xFFF; ++id) {
    expect_registered(static_cast<int16_t>(id));
  }
}

// =============================================================================
// ObjectDimensionTable Tests (Phase 3)
// =============================================================================

class ObjectDimensionTableTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rom_ = std::make_unique<Rom>();
    std::vector<uint8_t> mock_rom_data(1024 * 1024, 0);
    rom_->LoadFromData(mock_rom_data);
    // Reset singleton before each test
    ObjectDimensionTable::Get().Reset();
  }

  void TearDown() override {
    // Reset singleton after each test to avoid affecting other tests
    ObjectDimensionTable::Get().Reset();
  }

  std::unique_ptr<Rom> rom_;
};

TEST_F(ObjectDimensionTableTest, SingletonAccess) {
  auto& table1 = ObjectDimensionTable::Get();
  auto& table2 = ObjectDimensionTable::Get();
  EXPECT_EQ(&table1, &table2);
}

TEST_F(ObjectDimensionTableTest, LoadFromRomSucceeds) {
  auto& table = ObjectDimensionTable::Get();
  auto status = table.LoadFromRom(rom_.get());
  EXPECT_TRUE(status.ok());
  EXPECT_TRUE(table.IsLoaded());
}

TEST_F(ObjectDimensionTableTest, LoadFromNullRomFails) {
  auto& table = ObjectDimensionTable::Get();
  auto status = table.LoadFromRom(nullptr);
  EXPECT_FALSE(status.ok());
}

TEST_F(ObjectDimensionTableTest, GetBaseDimensionsReturnsDefaults) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  // Well-known object should have base dimensions
  auto [w, h] = table.GetBaseDimensions(0x07);
  EXPECT_GT(w, 0);
  EXPECT_GT(h, 0);

  // Unknown objects should fall back to 2x2 defaults
  auto [dw, dh] = table.GetBaseDimensions(0xFFFF);
  EXPECT_EQ(dw, 2);
  EXPECT_EQ(dh, 2);
}

TEST_F(ObjectDimensionTableTest, SomariaPathBaseDimensionsAreSingleTile) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  constexpr int16_t kObjectIds[] = {0xF83, 0xF84, 0xF85, 0xF86, 0xF87, 0xF88,
                                    0xF89, 0xF8A, 0xF8B, 0xF8C, 0xF8E, 0xF8F};
  for (int16_t object_id : kObjectIds) {
    SCOPED_TRACE(absl::StrFormat("object_id=0x%04X", object_id));
    auto [width, height] = table.GetBaseDimensions(object_id);
    EXPECT_EQ(width, 1);
    EXPECT_EQ(height, 1);
  }

  // The intervening prison-cell object and later table/rock object are not
  // RoomDraw_SomariaLine entries.
  EXPECT_EQ(table.GetBaseDimensions(0xF8D), std::make_pair(16, 4));
  EXPECT_EQ(table.GetBaseDimensions(0xF94), std::make_pair(4, 3));
}

TEST_F(ObjectDimensionTableTest, HorizontalBarUsesTwoTileGrowthAndThreeRows) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  // RoomDraw_RightwardsBar4x3_1to16 ($0194BD): two caps around
  // 2 * (size + 1) middle columns, not repeated four-column stamps.
  for (int size = 0; size < 16; ++size) {
    SCOPED_TRACE(size);
    const int width = 2 * size + 4;
    EXPECT_EQ(table.GetDimensions(0x4C, size), std::make_pair(width, 3));
    const auto bounds = table.GetSelectionBounds(0x4C, size);
    EXPECT_EQ(bounds.offset_x, 0);
    EXPECT_EQ(bounds.offset_y, 0);
    EXPECT_EQ(bounds.width, width);
    EXPECT_EQ(bounds.height, 3);

    const RoomObject object(0x4C, 4, 6, size, 0);
    const auto measured = DimensionService::Get().GetDimensions(object);
    EXPECT_EQ(measured.width_tiles, width);
    EXPECT_EQ(measured.height_tiles, 3);
  }
}

TEST_F(ObjectDimensionTableTest,
       EnabledStarSwitchAndLitTorchUseAnchoredTwoByTwoBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (int16_t object_id : {int16_t{0x11F}, int16_t{0x120}}) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << object_id);

    EXPECT_EQ(table.GetBaseDimensions(object_id), std::make_pair(2, 2));
    EXPECT_EQ(table.GetDimensions(object_id, 0), std::make_pair(2, 2));

    const auto selection = table.GetSelectionBounds(object_id, 0);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 2);
    EXPECT_EQ(selection.height, 2);

    const RoomObject object(object_id, 0, 0, 0, 0);
    EXPECT_EQ(ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object),
              std::make_pair(16, 16));
  }
}

TEST_F(ObjectDimensionTableTest, MarioPortraitUsesAnchoredFourByTwoBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  EXPECT_EQ(table.GetBaseDimensions(0x12A), std::make_pair(4, 2));
  EXPECT_EQ(table.GetDimensions(0x12A, 0), std::make_pair(4, 2));

  const auto selection = table.GetSelectionBounds(0x12A, 0);
  EXPECT_EQ(selection.offset_x, 0);
  EXPECT_EQ(selection.offset_y, 0);
  EXPECT_EQ(selection.width, 4);
  EXPECT_EQ(selection.height, 2);

  const RoomObject object(0x12A, 0, 0, 0, 0);
  const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
  ASSERT_TRUE(geometry.ok());
  EXPECT_EQ(geometry->min_x_tiles, 0);
  EXPECT_EQ(geometry->min_y_tiles, 0);
  EXPECT_EQ(geometry->width_tiles, 4);
  EXPECT_EQ(geometry->height_tiles, 2);

  EXPECT_EQ(ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object),
            std::make_pair(32, 16));
}

TEST_F(ObjectDimensionTableTest, GetDimensionsAccountsForSize) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  // Horizontal walls extend with size
  auto [w0, h0] = table.GetDimensions(0x00, 0);
  auto [w5, h5] = table.GetDimensions(0x00, 5);

  // Size 0 uses the 32-tile default, so width should be larger than size 5
  EXPECT_GT(w0, w5);
}

TEST_F(ObjectDimensionTableTest,
       Downwards4x2BothBgUsesUsdasmSizePlusOneDimensions) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (int object_id : {0x63, 0x64}) {
    for (uint8_t size : {uint8_t{0}, uint8_t{3}, uint8_t{15}}) {
      SCOPED_TRACE(::testing::Message()
                   << "object_id=0x" << std::hex << object_id
                   << " size=" << std::dec << static_cast<int>(size));

      const int expected_height = (static_cast<int>(size) + 1) * 2;
      auto [width, height] = table.GetDimensions(object_id, size);
      EXPECT_EQ(width, 4);
      EXPECT_EQ(height, expected_height);

      const auto selection = table.GetSelectionBounds(object_id, size);
      EXPECT_EQ(selection.offset_x, 0);
      EXPECT_EQ(selection.offset_y, 0);
      EXPECT_EQ(selection.width, 4);
      EXPECT_EQ(selection.height, expected_height);
    }
  }
}

TEST_F(ObjectDimensionTableTest, GetHitTestBoundsReturnsObjectPosition) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  RoomObject obj(0x00, 10, 20, 0, 0);
  auto [x, y, w, h] = table.GetHitTestBounds(obj);

  EXPECT_EQ(x, 10);
  EXPECT_EQ(y, 20);
  EXPECT_GT(w, 0);
  EXPECT_GT(h, 0);
}

TEST_F(ObjectDimensionTableTest, ChestObjectsHaveFixedSize) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  // Chests (0xF9, 0xFB) should be 4x4 tiles regardless of size
  auto [w1, h1] = table.GetDimensions(0xF9, 0);
  auto [w2, h2] = table.GetDimensions(0xF9, 5);

  EXPECT_EQ(w1, 4);
  EXPECT_EQ(h1, 4);
  EXPECT_EQ(w2, 4);
  EXPECT_EQ(h2, 4);
}

TEST_F(ObjectDimensionTableTest, HammerPegUsesFixedTwoByTwoBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (uint8_t size : {0, 9, 15}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    auto [width, height] = table.GetDimensions(0xF96, size);
    EXPECT_EQ(width, 2);
    EXPECT_EQ(height, 2);

    const auto selection = table.GetSelectionBounds(0xF96, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 2);
    EXPECT_EQ(selection.height, 2);

    const RoomObject object(0xF96, 0, 0, size, 0);
    auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 2);
    EXPECT_EQ(geometry->height_tiles, 2);
  }
}

TEST_F(ObjectDimensionTableTest, TableBowlUsesFixedFourByTwoBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (uint8_t size : {uint8_t{0x00}, uint8_t{0x0A}, uint8_t{0x0F},
                       uint8_t{0xF0}, uint8_t{0xFF}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    const auto [width, height] = table.GetDimensions(0xFDA, size);
    EXPECT_EQ(width, 4);
    EXPECT_EQ(height, 2);

    const auto selection = table.GetSelectionBounds(0xFDA, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 4);
    EXPECT_EQ(selection.height, 2);

    const RoomObject object(0xFDA, 0, 0, size, 0);
    const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 4);
    EXPECT_EQ(geometry->height_tiles, 2);

    const auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 32);
    EXPECT_EQ(legacy_height, 16);
  }
}

TEST_F(ObjectDimensionTableTest, SmithyFurnaceUsesFixedSixByEightBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());
  EXPECT_EQ(table.GetBaseDimensions(0xFCC), std::make_pair(6, 8));

  for (uint8_t size : {uint8_t{0x00}, uint8_t{0x03}, uint8_t{0x0F},
                       uint8_t{0xF0}, uint8_t{0xFF}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    const auto [width, height] = table.GetDimensions(0xFCC, size);
    EXPECT_EQ(width, 6);
    EXPECT_EQ(height, 8);

    const auto selection = table.GetSelectionBounds(0xFCC, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 6);
    EXPECT_EQ(selection.height, 8);

    const RoomObject object(0xFCC, 0, 0, size, 0);
    const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 6);
    EXPECT_EQ(geometry->height_tiles, 8);

    const auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 48);
    EXPECT_EQ(legacy_height, 64);
  }
}

TEST_F(ObjectDimensionTableTest, BigGrayRockUsesFixedFourByFourBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());
  EXPECT_EQ(table.GetBaseDimensions(0xFAC), std::make_pair(4, 4));

  for (uint8_t size : {uint8_t{0x00}, uint8_t{0x03}, uint8_t{0x0F},
                       uint8_t{0xF0}, uint8_t{0xFF}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    const auto [width, height] = table.GetDimensions(0xFAC, size);
    EXPECT_EQ(width, 4);
    EXPECT_EQ(height, 4);

    const auto selection = table.GetSelectionBounds(0xFAC, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 4);
    EXPECT_EQ(selection.height, 4);

    const RoomObject object(0xFAC, 0, 0, size, 0);
    const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 4);
    EXPECT_EQ(geometry->height_tiles, 4);

    const auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 32);
    EXPECT_EQ(legacy_height, 32);
  }
}

TEST_F(ObjectDimensionTableTest,
       AgahnimsAltarUsesFixedFourteenByFourteenBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());
  EXPECT_EQ(table.GetBaseDimensions(0xFAD), std::make_pair(14, 14));

  for (uint8_t size : {uint8_t{0x00}, uint8_t{0x03}, uint8_t{0x0F},
                       uint8_t{0xF0}, uint8_t{0xFF}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    const auto [width, height] = table.GetDimensions(0xFAD, size);
    EXPECT_EQ(width, 14);
    EXPECT_EQ(height, 14);

    const auto selection = table.GetSelectionBounds(0xFAD, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 14);
    EXPECT_EQ(selection.height, 14);

    const RoomObject object(0xFAD, 0, 0, size, 0);
    const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 14);
    EXPECT_EQ(geometry->height_tiles, 14);

    const auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 112);
    EXPECT_EQ(legacy_height, 112);
  }
}

TEST_F(ObjectDimensionTableTest,
       FortuneTellerRoomUsesFixedFourteenByFourteenBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());
  EXPECT_EQ(table.GetBaseDimensions(0xFD4), std::make_pair(14, 14));

  for (uint8_t size : {uint8_t{0x00}, uint8_t{0x03}, uint8_t{0x0F},
                       uint8_t{0xF0}, uint8_t{0xFF}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    const auto [width, height] = table.GetDimensions(0xFD4, size);
    EXPECT_EQ(width, 14);
    EXPECT_EQ(height, 14);

    const auto selection = table.GetSelectionBounds(0xFD4, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 14);
    EXPECT_EQ(selection.height, 14);

    const RoomObject object(0xFD4, 0, 0, size, 0);
    const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 14);
    EXPECT_EQ(geometry->height_tiles, 14);

    const auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 112);
    EXPECT_EQ(legacy_height, 112);
  }
}

TEST_F(ObjectDimensionTableTest, MagicBatAltarUsesFixedEightBySevenBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());
  EXPECT_EQ(table.GetBaseDimensions(0x13F), std::make_pair(8, 7));

  for (uint8_t size : {uint8_t{0x00}, uint8_t{0x03}, uint8_t{0x0F},
                       uint8_t{0xF0}, uint8_t{0xFF}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    const auto [width, height] = table.GetDimensions(0x13F, size);
    EXPECT_EQ(width, 8);
    EXPECT_EQ(height, 7);

    const auto selection = table.GetSelectionBounds(0x13F, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 8);
    EXPECT_EQ(selection.height, 7);

    const RoomObject object(0x13F, 0, 0, size, 0);
    const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 8);
    EXPECT_EQ(geometry->height_tiles, 7);

    const auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 64);
    EXPECT_EQ(legacy_height, 56);
  }
}

TEST_F(ObjectDimensionTableTest,
       VitreousGooDamageUsesFixedTwentyByEightBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());
  EXPECT_EQ(table.GetBaseDimensions(0xFFB), std::make_pair(20, 8));

  for (uint8_t size : {uint8_t{0x00}, uint8_t{0x03}, uint8_t{0x0E},
                       uint8_t{0x0F}, uint8_t{0xF0}, uint8_t{0xFF}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    const auto [width, height] = table.GetDimensions(0xFFB, size);
    EXPECT_EQ(width, 20);
    EXPECT_EQ(height, 8);

    const auto selection = table.GetSelectionBounds(0xFFB, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 20);
    EXPECT_EQ(selection.height, 8);

    const RoomObject object(0xFFB, 0, 0, size, 0);
    const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 20);
    EXPECT_EQ(geometry->height_tiles, 8);

    const auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 160);
    EXPECT_EQ(legacy_height, 64);
  }
}

TEST_F(ObjectDimensionTableTest,
       BigWallDecorAliasesUseFixedEightByThreeBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  struct DecorCase {
    int object_id;
    uint8_t oos_size;
  };
  constexpr DecorCase kCases[] = {
      {0xFCB, 14},
      {0xFF6, 9},
      {0xFF7, 13},
  };

  for (const auto& test_case : kCases) {
    for (uint8_t size : {uint8_t{0}, test_case.oos_size, uint8_t{15}}) {
      SCOPED_TRACE(::testing::Message()
                   << "object_id=0x" << std::hex << test_case.object_id
                   << " size=" << std::dec << static_cast<int>(size));

      const auto [width, height] =
          table.GetDimensions(test_case.object_id, size);
      EXPECT_EQ(width, 8);
      EXPECT_EQ(height, 3);

      const auto selection =
          table.GetSelectionBounds(test_case.object_id, size);
      EXPECT_EQ(selection.offset_x, 0);
      EXPECT_EQ(selection.offset_y, 0);
      EXPECT_EQ(selection.width, 8);
      EXPECT_EQ(selection.height, 3);

      const RoomObject object(test_case.object_id, 0, 0, size, 0);
      const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
      ASSERT_TRUE(geometry.ok());
      EXPECT_EQ(geometry->min_x_tiles, 0);
      EXPECT_EQ(geometry->min_y_tiles, 0);
      EXPECT_EQ(geometry->width_tiles, 8);
      EXPECT_EQ(geometry->height_tiles, 3);

      const auto [legacy_width, legacy_height] =
          ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
      EXPECT_EQ(legacy_width, 64);
      EXPECT_EQ(legacy_height, 24);
    }
  }
}

TEST_F(ObjectDimensionTableTest, BigKeyLockUsesFixedTwoByTwoBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (uint8_t size : {uint8_t{0}, uint8_t{7}, uint8_t{15}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    auto [width, height] = table.GetDimensions(0xF98, size);
    EXPECT_EQ(width, 2);
    EXPECT_EQ(height, 2);

    const auto selection = table.GetSelectionBounds(0xF98, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 2);
    EXPECT_EQ(selection.height, 2);

    const RoomObject object(0xF98, 0, 0, size, 0);
    auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 2);
    EXPECT_EQ(geometry->height_tiles, 2);

    auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 16);
    EXPECT_EQ(legacy_height, 16);
  }
}

TEST_F(ObjectDimensionTableTest, PrisonCellUsesFixedSixteenByFourBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (int object_id : {0xF8D, 0xF97}) {
    SCOPED_TRACE(::testing::Message() << "object=0x" << std::hex << object_id);
    for (uint8_t size : {uint8_t{0}, uint8_t{7}, uint8_t{15}}) {
      auto [width, height] = table.GetDimensions(object_id, size);
      EXPECT_EQ(width, 16);
      EXPECT_EQ(height, 4);

      const auto selection = table.GetSelectionBounds(object_id, size);
      EXPECT_EQ(selection.offset_x, 0);
      EXPECT_EQ(selection.offset_y, 0);
      EXPECT_EQ(selection.width, 16);
      EXPECT_EQ(selection.height, 4);

      const RoomObject object(object_id, 0, 0, size, 0);
      auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
      ASSERT_TRUE(geometry.ok());
      EXPECT_EQ(geometry->min_x_tiles, 0);
      EXPECT_EQ(geometry->min_y_tiles, 0);
      EXPECT_EQ(geometry->width_tiles, 16);
      EXPECT_EQ(geometry->height_tiles, 4);

      auto [legacy_width, legacy_height] =
          ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
      EXPECT_EQ(legacy_width, 128);
      EXPECT_EQ(legacy_height, 32);
    }
  }
}

TEST_F(ObjectDimensionTableTest, RupeeFloorUsesFixedFiveByEightBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (uint8_t size : {uint8_t{0}, uint8_t{7}, uint8_t{15}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    auto [width, height] = table.GetDimensions(0xF92, size);
    EXPECT_EQ(width, 5);
    EXPECT_EQ(height, 8);

    const auto selection = table.GetSelectionBounds(0xF92, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 5);
    EXPECT_EQ(selection.height, 8);

    const RoomObject object(0xF92, 0, 0, size, 0);
    auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 5);
    EXPECT_EQ(geometry->height_tiles, 8);

    auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 40);
    EXPECT_EQ(legacy_height, 64);
  }
}

TEST_F(ObjectDimensionTableTest, BombableFloorUsesFixedFourByFourBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (uint8_t size : {uint8_t{0}, uint8_t{7}, uint8_t{15}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    auto [width, height] = table.GetDimensions(0xFC7, size);
    EXPECT_EQ(width, 4);
    EXPECT_EQ(height, 4);

    const auto selection = table.GetSelectionBounds(0xFC7, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 4);
    EXPECT_EQ(selection.height, 4);

    const RoomObject object(0xFC7, 0, 0, size, 0);
    auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 4);
    EXPECT_EQ(geometry->height_tiles, 4);

    auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 32);
    EXPECT_EQ(legacy_height, 32);
  }
}

TEST_F(ObjectDimensionTableTest, VerticalRailVariantsUseUsdasmLengths) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (uint8_t size : {0, 5, 15}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    auto [long_width, long_height] = table.GetDimensions(0x8A, size);
    EXPECT_EQ(long_width, 1);
    EXPECT_EQ(long_height, static_cast<int>(size) + 23);

    for (int object_id : {0x8B, 0x8C}) {
      SCOPED_TRACE(::testing::Message()
                   << " object_id=0x" << std::hex << object_id);
      const int expected_height = static_cast<int>(size) + 8;
      auto [width, height] = table.GetDimensions(object_id, size);
      EXPECT_EQ(width, 1);
      EXPECT_EQ(height, expected_height);

      const auto selection = table.GetSelectionBounds(object_id, size);
      EXPECT_EQ(selection.offset_x, 0);
      EXPECT_EQ(selection.offset_y, 0);
      EXPECT_EQ(selection.width, 1);
      EXPECT_EQ(selection.height, expected_height);

      const RoomObject object(object_id, 0, 0, size, 0);
      auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
      ASSERT_TRUE(geometry.ok());
      EXPECT_EQ(geometry->min_x_tiles, 0);
      EXPECT_EQ(geometry->min_y_tiles, 0);
      EXPECT_EQ(geometry->width_tiles, 1);
      EXPECT_EQ(geometry->height_tiles, expected_height);

      auto [legacy_width, legacy_height] =
          ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
      EXPECT_EQ(legacy_width, 8);
      EXPECT_EQ(legacy_height, expected_height * 8);
    }
  }
}

TEST_F(ObjectDimensionTableTest, FloorLightUsesFixedEightByEightBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (uint8_t size : {uint8_t{0}, uint8_t{1}, uint8_t{13}, uint8_t{15}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    auto [width, height] = table.GetDimensions(0xFF4, size);
    EXPECT_EQ(width, 8);
    EXPECT_EQ(height, 8);

    const auto selection = table.GetSelectionBounds(0xFF4, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, 8);
    EXPECT_EQ(selection.height, 8);

    const RoomObject object(0xFF4, 0, 0, size, 0);
    auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, 8);
    EXPECT_EQ(geometry->height_tiles, 8);

    auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, 64);
    EXPECT_EQ(legacy_height, 64);
  }
}

TEST_F(ObjectDimensionTableTest,
       ArcheryCurtainsUseHorizontalSizePlusOneBounds) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());

  for (uint8_t size : {uint8_t{0}, uint8_t{5}, uint8_t{15}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));
    const int expected_width = (static_cast<int>(size) + 1) * 2;

    auto [width, height] = table.GetDimensions(0xB5, size);
    EXPECT_EQ(width, expected_width);
    EXPECT_EQ(height, 4);

    const auto selection = table.GetSelectionBounds(0xB5, size);
    EXPECT_EQ(selection.offset_x, 0);
    EXPECT_EQ(selection.offset_y, 0);
    EXPECT_EQ(selection.width, expected_width);
    EXPECT_EQ(selection.height, 4);

    const RoomObject object(0xB5, 0, 0, size, 0);
    auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
    ASSERT_TRUE(geometry.ok());
    EXPECT_EQ(geometry->min_x_tiles, 0);
    EXPECT_EQ(geometry->min_y_tiles, 0);
    EXPECT_EQ(geometry->width_tiles, expected_width);
    EXPECT_EQ(geometry->height_tiles, 4);

    auto [legacy_width, legacy_height] =
        ObjectDrawer(rom_.get(), 0).CalculateObjectDimensions(object);
    EXPECT_EQ(legacy_width, expected_width * 8);
    EXPECT_EQ(legacy_height, 32);
  }
}

TEST_F(ObjectDimensionTableTest,
       ReportedPlatformAndDecorObjectsUseUsdasmFootprints) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  // RoomDraw_RightwardsDecor4x3spaced4_1to16 (type-1 0x03A/0x03B) advances
  // to the next 4x3 stamp every eight tile columns.
  auto [decor_w, decor_h] = table.GetDimensions(0x03A, 2);
  EXPECT_EQ(decor_w, 20);
  EXPECT_EQ(decor_h, 3);

  // 0xFF9, which appeared in an editor issue report, is RoomDraw_TableRock4x3
  // and draws one 4x3 block whatever its size bits (game tilemap captures).
  auto [rock_w, rock_h] = table.GetDimensions(0xFF9, 2);
  EXPECT_EQ(rock_w, 4);
  EXPECT_EQ(rock_h, 3);

  // Chest platforms use subtype-1's packed 2-bit size fields:
  // size_x=(size>>2)&3, size_y=size&3.
  auto [closed_w, closed_h] = table.GetDimensions(0xC1, 0x03);
  EXPECT_EQ(closed_w, 14);
  EXPECT_EQ(closed_h, 14);

  auto [open_w, open_h] = table.GetDimensions(0xDC, 0x05);
  EXPECT_EQ(open_w, 12);
  EXPECT_EQ(open_h, 9);
}

TEST_F(ObjectDimensionTableTest,
       FocusedScopeSelectionBoundsMatchObjectGeometry) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  struct ObjectCase {
    int16_t object_id;
    uint8_t size;
    const char* label;
  };

  // Focused validation scope from Oracle workflow:
  // - SuperSquare family (0xC0-0xEF)
  // - Chest family (0xF9-0xFD)
  // - Subtype 2 stairs/furniture representatives
  const ObjectCase cases[] = {
      {0xC0, 0x00, "SuperSquare_4x4_size0"},
      {0xC3, 0x09, "SuperSquare_3x3_size0x09"},
      {0xDE, 0x00, "SuperSquare_spike2x2_size0"},
      {0xF80, 0x00, "Subtype3_empty_water_face"},
      {0xF81, 0x00, "Subtype3_spitting_water_face"},
      {0xF82, 0x00, "Subtype3_drenching_water_face"},
      {0xF9, 0x00, "Chest_small_size0"},
      {0xFD, 0x0F, "Chest_big_size0x0F"},
      {0x122, 0x00, "Subtype2_bed_size0"},
      {0x123, 0x03, "Subtype2_table_size3"},
      {0x12D, 0x00, "Subtype2_interroom_stairs_size0"},
      {0x135, 0x00, "Subtype2_waterhop_stairs_a_size0"},
      {0x136, 0x00, "Subtype2_waterhop_stairs_b_size0"},
      {0x137, 0x00, "Subtype2_dam_floodgate_size0"},
      {0x138, 0x00, "Subtype2_spiral_stairs_size0"},
      {0x13D, 0x04, "Subtype2_table_4x3_size4"},
  };

  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.label);
    RoomObject obj(test_case.object_id, 0, 0, test_case.size, 0);

    auto geo_result = ObjectGeometry::Get().MeasureByObjectId(obj);
    auto selection =
        table.GetSelectionBounds(test_case.object_id, test_case.size);

    if (!geo_result.ok()) {
      // Some subtype-2 furniture objects are not yet replay-backed by ObjectGeometry.
      // In those cases, keep fallback semantics sane and non-zero.
      EXPECT_GE(selection.width, 1);
      EXPECT_GE(selection.height, 1);
      continue;
    }

    EXPECT_EQ(selection.offset_x, geo_result->min_x_tiles);
    EXPECT_EQ(selection.offset_y, geo_result->min_y_tiles);
    EXPECT_EQ(selection.width, geo_result->width_tiles);
    EXPECT_EQ(selection.height, geo_result->height_tiles);
  }
}

TEST_F(ObjectDimensionTableTest,
       Subtype3RepeatersSelectionBoundsMatchObjectGeometry) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  struct ObjectCase {
    int16_t object_id;
    uint8_t size;
    const char* label;
  };

  // Subtype-3 repeater sweep (table-rock and related patterned objects).
  const ObjectCase cases[] = {
      {0xF94, 0x03, "Subtype3_table_4x3_size3"},
      {0xFF9, 0x03, "Subtype3_table_rock_4x3_size3"},
      {0xFCE, 0x02, "Subtype3_table_variant_size2"},
      {0xFE7, 0x02, "Subtype3_table_variant_fe7_size2"},
      {0xFE8, 0x02, "Subtype3_table_variant_fe8_size2"},
      {0xFEC, 0x02, "Subtype3_table_variant_fec_size2"},
      {0xFED, 0x02, "Subtype3_table_variant_fed_size2"},
      {0xFB4, 0x04, "Subtype3_pattern_fb4_size4"},
      {0xFC8, 0x04, "Subtype3_pattern_fc8_size4"},
      {0xFD4, 0x04, "Subtype3_pattern_fd4_size4"},
  };

  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.label);
    RoomObject obj(test_case.object_id, 0, 0, test_case.size, 0);

    auto geo_result = ObjectGeometry::Get().MeasureByObjectId(obj);
    auto selection =
        table.GetSelectionBounds(test_case.object_id, test_case.size);

    if (!geo_result.ok()) {
      EXPECT_GE(selection.width, 1);
      EXPECT_GE(selection.height, 1);
      continue;
    }

    EXPECT_EQ(selection.offset_x, geo_result->min_x_tiles);
    EXPECT_EQ(selection.offset_y, geo_result->min_y_tiles);
    EXPECT_EQ(selection.width, geo_result->width_tiles);
    EXPECT_EQ(selection.height, geo_result->height_tiles);
  }
}

TEST_F(ObjectDimensionTableTest,
       BroadSelectionBoundsParitySweepAgainstObjectGeometry) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());
  auto& registry = DrawRoutineRegistry::Get();

  const std::array<uint8_t, 6> sizes = {0x00, 0x01, 0x02, 0x03, 0x07, 0x0F};
  std::vector<std::string> mismatches;
  std::vector<int> mismatched_object_ids;
  int compared_cases = 0;
  int geometry_skips = 0;
  int deterministic_skips = 0;
  int clipped_skips = 0;

  auto sweep_object = [&](int object_id) {
    const int routine =
        registry.GetRoutineIdForObject(static_cast<int16_t>(object_id));
    if (routine < 0 || routine == DrawRoutineIds::kNothing) {
      return;
    }

    // Chest bounds depend on tile payload size (dummy payload forces 4x4 path),
    // so they are not deterministic under ObjectGeometry replay.
    if (routine == DrawRoutineIds::kChest) {
      deterministic_skips += static_cast<int>(sizes.size());
      return;
    }

    for (uint8_t size : sizes) {
      RoomObject obj(static_cast<int16_t>(object_id), 0, 0, size, 0);
      auto geo_result = ObjectGeometry::Get().MeasureByObjectId(obj);
      if (!geo_result.ok()) {
        geometry_skips++;
        continue;
      }

      // Replay uses a fixed 64x64 draw canvas; skip cases clipped at right/bottom
      // edges so we compare only un-clipped geometry against table formulas.
      const bool hits_right_edge =
          (geo_result->min_x_tiles + geo_result->width_tiles) >=
          DrawContext::kMaxTilesX;
      const bool hits_bottom_edge =
          (geo_result->min_y_tiles + geo_result->height_tiles) >=
          DrawContext::kMaxTilesY;
      if (hits_right_edge || hits_bottom_edge) {
        clipped_skips++;
        continue;
      }

      auto selection = table.GetSelectionBounds(object_id, size);
      // Replay anchor is fixed at (0,0). Objects with negative selection
      // offsets extend beyond the top/left edge and are clipped in geometry
      // replay, so parity at this anchor is not meaningful.
      if (selection.offset_x < 0 || selection.offset_y < 0) {
        clipped_skips++;
        continue;
      }
      if (selection.width > DrawContext::kMaxTilesX ||
          selection.height > DrawContext::kMaxTilesY) {
        clipped_skips++;
        continue;
      }

      compared_cases++;

      if (selection.offset_x != geo_result->min_x_tiles ||
          selection.offset_y != geo_result->min_y_tiles ||
          selection.width != geo_result->width_tiles ||
          selection.height != geo_result->height_tiles) {
        mismatched_object_ids.push_back(object_id);
        std::ostringstream oss;
        oss << "0x" << std::hex << object_id << " size 0x"
            << static_cast<int>(size) << std::dec << " sel=("
            << selection.offset_x << "," << selection.offset_y << ","
            << selection.width << "x" << selection.height << ") geo=("
            << geo_result->min_x_tiles << "," << geo_result->min_y_tiles << ","
            << geo_result->width_tiles << "x" << geo_result->height_tiles
            << ")";
        mismatches.push_back(oss.str());
      }
    }
  };

  for (int object_id = 0x000; object_id <= 0x13F; ++object_id) {
    sweep_object(object_id);
  }
  for (int object_id = 0xF80; object_id <= 0xFFF; ++object_id) {
    sweep_object(object_id);
  }

  EXPECT_GT(compared_cases, 300)
      << "Parity sweep should compare a broad object/sample space";

  if (!mismatches.empty()) {
    std::ostringstream summary;
    summary << "Found " << mismatches.size() << " selection-bound mismatches.";
    const size_t limit = std::min<size_t>(25, mismatches.size());
    for (size_t i = 0; i < limit; ++i) {
      summary << "\n  - " << mismatches[i];
    }
    if (mismatches.size() > limit) {
      summary << "\n  ... (" << (mismatches.size() - limit)
              << " more mismatches omitted)";
    }
    if (!mismatched_object_ids.empty()) {
      std::set<int> unique_ids(mismatched_object_ids.begin(),
                               mismatched_object_ids.end());
      summary << "\nMismatched object IDs (" << unique_ids.size() << "):";
      for (int id : unique_ids) {
        summary << " 0x" << std::hex << id << std::dec;
      }
    }
    summary << "\nCompared cases: " << compared_cases
            << ", geometry skips: " << geometry_skips
            << ", deterministic skips: " << deterministic_skips
            << ", clipped skips: " << clipped_skips;
    FAIL() << summary.str();
  }
}

// =============================================================================
// ObjectDrawer Dimension Tests (Legacy compatibility)
// =============================================================================

class ObjectDimensionsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Create a mock ROM for testing
    rom_ = std::make_unique<Rom>();
    // Initialize with minimal ROM data for testing
    std::vector<uint8_t> mock_rom_data(1024 * 1024, 0);  // 1MB mock ROM
    rom_->LoadFromData(mock_rom_data);
    // Reset dimension table singleton
    ObjectDimensionTable::Get().Reset();
  }

  void TearDown() override {
    rom_.reset();
    ObjectDimensionTable::Get().Reset();
  }

  std::unique_ptr<Rom> rom_;
};

TEST_F(ObjectDimensionsTest, CalculatesDimensionsForType1Objects) {
  ObjectDrawer drawer(rom_.get(), 0);

  // Test object 0x00 (horizontal floor tile)
  // Routine 0: DrawRightwards2x2_1to15or32
  // Logic: width = size * 16 (where size 0 -> 32)

  RoomObject obj00(0x00, 10, 10, 0, 0);  // Size 0 -> 32
  // width = 32 * 16 = 512
  auto dims = drawer.CalculateObjectDimensions(obj00);
  EXPECT_EQ(dims.first, 512);
  EXPECT_EQ(dims.second, 16);

  RoomObject obj00_size1(0x00, 10, 10, 1, 0);  // Size 1
  // width = 1 * 16 = 16
  dims = drawer.CalculateObjectDimensions(obj00_size1);
  EXPECT_EQ(dims.first, 16);
  EXPECT_EQ(dims.second, 16);
}

TEST_F(ObjectDimensionsTest, CalculatesDimensionsForDiagonalWalls) {
  ObjectDrawer drawer(rom_.get(), 0);

  // Test object 0x10 (Diagonal Wall /)
  // Routine 5: DrawDiagonalAcute_1to16
  // Logic: width = (size + 6) * 8

  RoomObject obj10(0x10, 10, 10, 0, 0);  // Size 0
  // width = (0 + 6) * 8 = 48
  auto dims = drawer.CalculateObjectDimensions(obj10);
  EXPECT_EQ(dims.first, 48);
  EXPECT_EQ(dims.second, 80);

  RoomObject obj10_size10(0x10, 10, 10, 10, 0);  // Size 10
  // width = (10 + 6) * 8 = 128
  dims = drawer.CalculateObjectDimensions(obj10_size10);
  EXPECT_EQ(dims.first, 128);
  EXPECT_EQ(dims.second, 160);
}

TEST_F(ObjectDimensionsTest, CalculatesDimensionsForType2Corners) {
  ObjectDrawer drawer(rom_.get(), 0);

  // Test object 0x40 (Type 2 Corner)
  // Routine 22: Edge 1x1
  // Width 24, Height 8 (corner + middle + end)
  RoomObject obj40(0x40, 10, 10, 0, 0);
  auto dims = drawer.CalculateObjectDimensions(obj40);
  EXPECT_EQ(dims.first, 24);
  EXPECT_EQ(dims.second, 8);
}

TEST_F(ObjectDimensionsTest, CalculatesDimensionsForType3Objects) {
  ObjectDrawer drawer(rom_.get(), 0);

  // Test object 0x200 (Water Face)
  // Routine 34: Water Face (2x2 tiles = 16x16 pixels)
  // Currently falls back to default logic or specific if added.
  // If not added to switch, default is 8 + size*4.
  // Water Face size usually 0?

  RoomObject obj200(0x200, 10, 10, 0, 0);
  auto dims = drawer.CalculateObjectDimensions(obj200);
  // If unhandled, check fallback behavior or add case.
  // For now, just ensure it returns something reasonable > 0
  EXPECT_GT(dims.first, 0);
  EXPECT_GT(dims.second, 0);
}

TEST_F(ObjectDimensionsTest, CalculatesDimensionsForSomariaLine) {
  ObjectDrawer drawer(rom_.get(), 0);

  constexpr int16_t kObjectIds[] = {0xF83, 0xF84, 0xF85, 0xF86, 0xF87, 0xF88,
                                    0xF89, 0xF8A, 0xF8B, 0xF8C, 0xF8E, 0xF8F};
  for (int16_t object_id : kObjectIds) {
    SCOPED_TRACE(object_id);
    RoomObject object(object_id, 10, 10, /*size=*/0x0F, 0);
    auto dims = drawer.CalculateObjectDimensions(object);
    EXPECT_EQ(dims.first, 8);
    EXPECT_EQ(dims.second, 8);
  }
}

TEST_F(ObjectDimensionsTest,
       CalculatesDimensionsForSuperSquareObjectsUse2BitSizes) {
  ObjectDrawer drawer(rom_.get(), 0);

  // SuperSquare objects (e.g. 0xC2) use 2-bit X/Y sizes packed as:
  // size = (x_size << 2) | y_size, where each component is 0..3 (meaning 1..4).
  //
  // This test ensures CalculateObjectDimensions matches that encoding.
  RoomObject obj_c2_x1_y2(0xC2, 0, 0, /*size=*/(0 << 2) | 1, /*layer=*/1);
  auto dims = drawer.CalculateObjectDimensions(obj_c2_x1_y2);
  EXPECT_EQ(dims.first, 32);   // 1 super square * 32px
  EXPECT_EQ(dims.second, 64);  // 2 super squares * 32px

  RoomObject obj_c2_x4_y3(0xC2, 0, 0, /*size=*/(3 << 2) | 2, /*layer=*/1);
  dims = drawer.CalculateObjectDimensions(obj_c2_x4_y3);
  EXPECT_EQ(dims.first, 128);  // 4 super squares * 32px
  EXPECT_EQ(dims.second, 96);  // 3 super squares * 32px
}

TEST_F(ObjectDimensionsTest,
       CalculatesDimensionsForDownwardsCornerObjectsWithOpeningAndClosingCaps) {
  ObjectDrawer drawer(rom_.get(), 0);

  RoomObject left_corner(0x6C, 0, 0, 0, 0);
  auto dims = drawer.CalculateObjectDimensions(left_corner);
  EXPECT_EQ(dims.first, 16);
  EXPECT_EQ(dims.second, 112);  // (size 0 + 14 rows) * 8 px

  RoomObject right_corner(0x6D, 0, 0, 3, 0);
  dims = drawer.CalculateObjectDimensions(right_corner);
  EXPECT_EQ(dims.first, 16);
  EXPECT_EQ(dims.second, 136);  // (size 3 + 14 rows) * 8 px
}

TEST_F(ObjectDimensionsTest,
       CalculatesMaxDimensionsForStateSensitiveEmptyWaterFace) {
  ObjectDrawer drawer(rom_.get(), 0);

  RoomObject water_face(0xF80, 0, 0, 0, 0);
  auto dims = drawer.CalculateObjectDimensions(water_face);
  EXPECT_EQ(dims.first, 32);
  EXPECT_EQ(dims.second, 40);  // Max 4x5 branch.
}

TEST_F(ObjectDimensionsTest,
       CalculatesDimensionsForWaterHopStairsAndDamFloodGate) {
  ObjectDrawer drawer(rom_.get(), 0);

  RoomObject water_hop_a(0x135, 0, 0, 0, 0);
  auto dims = drawer.CalculateObjectDimensions(water_hop_a);
  EXPECT_EQ(dims.first, 32);
  EXPECT_EQ(dims.second, 16);

  RoomObject water_hop_b(0x136, 0, 0, 0, 0);
  dims = drawer.CalculateObjectDimensions(water_hop_b);
  EXPECT_EQ(dims.first, 32);
  EXPECT_EQ(dims.second, 16);

  RoomObject floodgate(0x137, 0, 0, 0, 0);
  dims = drawer.CalculateObjectDimensions(floodgate);
  EXPECT_EQ(dims.first, 80);
  EXPECT_EQ(dims.second, 32);
}

TEST_F(ObjectDimensionsTest,
       CalculatesSelectorDependentDimensionsForMovingWalls) {
  ObjectDrawer drawer(rom_.get(), 0);

  for (const int object_id : {0xCD, 0xCE}) {
    RoomObject count_selector(object_id, 0, 0, /*size=*/0x01, 0);
    EXPECT_EQ(drawer.CalculateObjectDimensions(count_selector),
              std::make_pair(152, 128));

    RoomObject direction_selector(object_id, 0, 0, /*size=*/0x04, 0);
    EXPECT_EQ(drawer.CalculateObjectDimensions(direction_selector),
              std::make_pair(88, 160));
  }
}

TEST_F(ObjectDimensionTableTest,
       MovingWallBoundsMatchUsdasmSplitSelectorsAndDirection) {
  auto& table = ObjectDimensionTable::Get();
  ASSERT_TRUE(table.LoadFromRom(rom_.get()).ok());
  ObjectGeometry::Get().ClearCache();

  for (size_t direction_index = 0;
       direction_index < moving_wall::kDirections.size(); ++direction_index) {
    for (size_t count_index = 0;
         count_index < moving_wall::kObjectCounts.size(); ++count_index) {
      const uint8_t size =
          static_cast<uint8_t>((direction_index << 2) | count_index);
      const int expected_width = moving_wall::kObjectCounts[count_index] + 3;
      const int expected_height =
          moving_wall::kDirections[direction_index] * 2 + 6;

      for (const int16_t object_id : {int16_t{0x00CD}, int16_t{0x00CE}}) {
        SCOPED_TRACE(::testing::Message()
                     << "object_id=0x" << std::hex << object_id << " size=0x"
                     << static_cast<int>(size));
        const int expected_offset_x =
            object_id == 0x00CD ? -moving_wall::kObjectCounts[count_index] : 0;

        const auto selection = table.GetSelectionBounds(object_id, size);
        EXPECT_EQ(selection.offset_x, expected_offset_x);
        EXPECT_EQ(selection.offset_y, 0);
        EXPECT_EQ(selection.width, expected_width);
        EXPECT_EQ(selection.height, expected_height);

        RoomObject object(object_id, /*x=*/40, /*y=*/10, size, /*layer=*/0);
        const auto geometry = ObjectGeometry::Get().MeasureByObjectId(object);
        ASSERT_TRUE(geometry.ok()) << geometry.status();
        EXPECT_EQ(geometry->min_x_tiles, expected_offset_x);
        EXPECT_EQ(geometry->min_y_tiles, 0);
        EXPECT_EQ(geometry->width_tiles, expected_width);
        EXPECT_EQ(geometry->height_tiles, expected_height);

        const auto service = DimensionService::Get().GetDimensions(object);
        EXPECT_EQ(service.offset_x_tiles, expected_offset_x);
        EXPECT_EQ(service.offset_y_tiles, 0);
        EXPECT_EQ(service.width_tiles, expected_width);
        EXPECT_EQ(service.height_tiles, expected_height);

        const auto [hit_x, hit_y, hit_width, hit_height] =
            DimensionService::Get().GetHitTestBounds(object);
        EXPECT_EQ(hit_x, object.x_ + expected_offset_x);
        EXPECT_EQ(hit_y, object.y_);
        EXPECT_EQ(hit_width, expected_width);
        EXPECT_EQ(hit_height, expected_height);
      }
    }
  }
}

TEST_F(ObjectDimensionTableTest,
       WaterHopAndFloodGateSelectionBoundsMatchObjectGeometry) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  for (const auto object_id : {0x135, 0x136, 0x137}) {
    SCOPED_TRACE(absl::StrFormat("object 0x%03X", object_id));

    RoomObject obj(object_id, 0, 0, 0, 0);
    auto geo_result = ObjectGeometry::Get().MeasureByObjectId(obj);
    ASSERT_TRUE(geo_result.ok()) << geo_result.status();

    auto selection = table.GetSelectionBounds(object_id, 0);
    EXPECT_EQ(selection.offset_x, geo_result->min_x_tiles);
    EXPECT_EQ(selection.offset_y, geo_result->min_y_tiles);
    EXPECT_EQ(selection.width, geo_result->width_tiles);
    EXPECT_EQ(selection.height, geo_result->height_tiles);
  }
}

TEST_F(ObjectDimensionTableTest,
       DownwardsCornerSelectionBoundsMatchObjectGeometry) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  for (const auto object_id : {0x6C, 0x6D}) {
    for (const auto size : {0x00, 0x03, 0x0F}) {
      SCOPED_TRACE(
          absl::StrFormat("object 0x%02X size=0x%02X", object_id, size));

      RoomObject obj(object_id, 0, 0, static_cast<uint8_t>(size), 0);
      auto geo_result = ObjectGeometry::Get().MeasureByObjectId(obj);
      ASSERT_TRUE(geo_result.ok()) << geo_result.status();

      auto selection = table.GetSelectionBounds(object_id, size);
      EXPECT_EQ(selection.offset_x, geo_result->min_x_tiles);
      EXPECT_EQ(selection.offset_y, geo_result->min_y_tiles);
      EXPECT_EQ(selection.width, geo_result->width_tiles);
      EXPECT_EQ(selection.height, geo_result->height_tiles);
    }
  }
}

TEST_F(ObjectDimensionTableTest, DiagonalCeilingBaseBoundsAreCorrect) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  // All 12 diagonal ceiling IDs (0xA0-0xAC, excluding 0xA4 which is BigHole)
  const std::vector<int> diagonal_ids = {0xA0, 0xA1, 0xA2, 0xA3, 0xA5, 0xA6,
                                         0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC};

  for (int id : diagonal_ids) {
    SCOPED_TRACE(absl::StrFormat("object 0x%02X size=0", id));
    auto [w, h] = table.GetDimensions(id, 0);
    // At size=0: side = 4
    EXPECT_EQ(w, 4);
    EXPECT_EQ(h, 4);
  }

  for (int id : diagonal_ids) {
    SCOPED_TRACE(absl::StrFormat("object 0x%02X size=3", id));
    auto [w, h] = table.GetDimensions(id, 3);
    // At size=3: side = 7
    EXPECT_EQ(w, 7);
    EXPECT_EQ(h, 7);
  }
}

TEST_F(ObjectDimensionTableTest, DiagonalCeilingSelectionOffsetsCorrect) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  // TopLeft (extends down-right): no offsets
  for (int id : {0xA0, 0xA5, 0xA9}) {
    SCOPED_TRACE(absl::StrFormat("TopLeft 0x%02X", id));
    auto bounds = table.GetSelectionBounds(id, 0);
    EXPECT_EQ(bounds.offset_x, 0);
    EXPECT_EQ(bounds.offset_y, 0);
    EXPECT_EQ(bounds.width, 4);
    EXPECT_EQ(bounds.height, 4);
  }

  // BottomLeft grows down-right from the encoded origin.
  for (int id : {0xA1, 0xA6, 0xAA}) {
    SCOPED_TRACE(absl::StrFormat("BottomLeft 0x%02X", id));
    auto bounds = table.GetSelectionBounds(id, 0);
    EXPECT_EQ(bounds.offset_x, 0);
    EXPECT_EQ(bounds.offset_y, 0);
    EXPECT_EQ(bounds.width, 4);
    EXPECT_EQ(bounds.height, 4);
  }

  // TopRight also grows down-right; its rows contract from the left.
  for (int id : {0xA2, 0xA7, 0xAB}) {
    SCOPED_TRACE(absl::StrFormat("TopRight 0x%02X", id));
    auto bounds = table.GetSelectionBounds(id, 0);
    EXPECT_EQ(bounds.offset_x, 0);
    EXPECT_EQ(bounds.offset_y, 0);
    EXPECT_EQ(bounds.width, 4);
    EXPECT_EQ(bounds.height, 4);
  }

  // BottomRight grows upward, but still begins at the encoded X coordinate.
  for (int id : {0xA3, 0xA8, 0xAC}) {
    SCOPED_TRACE(absl::StrFormat("BottomRight 0x%02X", id));
    auto bounds = table.GetSelectionBounds(id, 0);
    EXPECT_EQ(bounds.offset_x, 0);
    EXPECT_EQ(bounds.offset_y, -(bounds.width - 1));
    EXPECT_EQ(bounds.width, 4);
    EXPECT_EQ(bounds.height, 4);
  }
}

TEST_F(ObjectDimensionTableTest,
       UnusedSubtype3WaterfallPlaceholdersHaveFixed3x2And6x3Bounds) {
  auto& table = ObjectDimensionTable::Get();
  table.LoadFromRom(rom_.get());

  for (int object_id : {0xFB4, 0xFB5, 0xFB8, 0xFB9}) {
    for (uint8_t size : {uint8_t{0x00}, uint8_t{0x04}, uint8_t{0x0F}}) {
      SCOPED_TRACE(
          absl::StrFormat("object 0x%03X size=0x%02X", object_id, size));
      EXPECT_EQ(table.GetDimensions(object_id, size), std::make_pair(3, 2));
      const auto bounds = table.GetSelectionBounds(object_id, size);
      EXPECT_EQ(bounds.offset_x, 0);
      EXPECT_EQ(bounds.offset_y, 0);
      EXPECT_EQ(bounds.width, 3);
      EXPECT_EQ(bounds.height, 2);

      RoomObject obj(static_cast<int16_t>(object_id), 0, 0, size, 0);
      auto geo = ObjectGeometry::Get().MeasureByObjectId(obj);
      ASSERT_TRUE(geo.ok()) << geo.status();
      EXPECT_EQ(geo->width_tiles, 3);
      EXPECT_EQ(geo->height_tiles, 2);
    }
  }

  for (int object_id : {0xFB6, 0xFB7}) {
    for (uint8_t size : {uint8_t{0x00}, uint8_t{0x04}, uint8_t{0x0F}}) {
      SCOPED_TRACE(
          absl::StrFormat("object 0x%03X size=0x%02X", object_id, size));
      EXPECT_EQ(table.GetDimensions(object_id, size), std::make_pair(6, 3));
      const auto bounds = table.GetSelectionBounds(object_id, size);
      EXPECT_EQ(bounds.offset_x, 0);
      EXPECT_EQ(bounds.offset_y, 0);
      EXPECT_EQ(bounds.width, 6);
      EXPECT_EQ(bounds.height, 3);

      RoomObject obj(static_cast<int16_t>(object_id), 0, 0, size, 0);
      auto geo = ObjectGeometry::Get().MeasureByObjectId(obj);
      ASSERT_TRUE(geo.ok()) << geo.status();
      EXPECT_EQ(geo->width_tiles, 6);
      EXPECT_EQ(geo->height_tiles, 3);
    }
  }

  // Controls: straight interroom stairs (0xF9E) and glove pot (0xFAB).
  EXPECT_EQ(table.GetDimensions(0xF9E, 0), std::make_pair(4, 4));
  EXPECT_EQ(table.GetDimensions(0xFAB, 0), std::make_pair(2, 2));
}

}  // namespace zelda3
}  // namespace yaze
