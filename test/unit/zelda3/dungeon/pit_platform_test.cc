#include <tuple>
#include <vector>

#include "gtest/gtest.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/dungeon/room_pattern.h"

namespace yaze::zelda3 {
namespace {

using Obj = std::tuple<int, int, int, int, int>;  // id, x, y, size, list

std::vector<Obj> Keys(const std::vector<RoomObject>& objects) {
  std::vector<Obj> keys;
  for (const auto& o : objects)
    keys.emplace_back(o.id_, o.x(), o.y(), o.size(), o.GetLayerValue());
  return keys;
}

using Side = PitPlatformSpec::Side;

TEST(PitPlatform, MatchesTheHandWrittenSouthWestLedge) {
  // Oracle room $3A SW ledge: floor x13..20 y43..46, path gap below x15..17.
  PitPlatformSpec spec{.x = 13, .y = 43, .width = 8, .height = 4};
  spec.gaps[Side::kSouth] = {{15, 17}};
  auto objects = BuildPitPlatformObjects(spec);
  ASSERT_TRUE(objects.ok()) << objects.status();
  EXPECT_EQ(Keys(*objects), (std::vector<Obj>{
                                {0x0C4, 13, 43, 4, 0},  // 8x4 floor
                                {0x029, 12, 42, 7, 0},  // x12..21 top rim
                                {0x02A, 12, 47, 0, 0},  // x12..14
                                {0x02A, 18, 47, 1, 0},  // x18..21
                                {0x06B, 12, 43, 3, 0},  // y43..46 left
                                {0x06A, 21, 43, 3, 0},  // y43..46 right
                            }));
}

TEST(PitPlatform, TilesFloorAndSplitsLongRimsWithoutShortTails) {
  // East-west arm x9..56 y31..34, joining wall gaps at both ends, with the
  // north connector x30..33 left open.
  PitPlatformSpec spec{.x = 9, .y = 31, .width = 48, .height = 4};
  spec.open[Side::kWest] = spec.open[Side::kEast] = true;
  spec.gaps[Side::kNorth] = {{30, 33}};
  auto objects = BuildPitPlatformObjects(spec);
  ASSERT_TRUE(objects.ok()) << objects.status();
  EXPECT_EQ(Keys(*objects), (std::vector<Obj>{
                                {0x0C4, 9, 31, 12, 0},
                                {0x0C4, 25, 31, 12, 0},
                                {0x0C4, 41, 31, 12, 0},
                                // x9..29: 21 tiles = 18 + 3.
                                {0x029, 9, 30, 15, 0},
                                {0x029, 27, 30, 0, 0},
                                // x34..56: 23 tiles = 18 + 5.
                                {0x029, 34, 30, 15, 0},
                                {0x029, 52, 30, 2, 0},
                                // x9..56: 48 tiles = 18 + 18 + 12.
                                {0x02A, 9, 35, 15, 0},
                                {0x02A, 27, 35, 15, 0},
                                {0x02A, 45, 35, 9, 0},
                            }));

  // 20 tiles must not end in a 2-tile piece: 17 + 3.
  PitPlatformSpec twenty{.x = 10, .y = 10, .width = 20, .height = 4};
  twenty.open[Side::kWest] = twenty.open[Side::kEast] = true;
  objects = BuildPitPlatformObjects(twenty);
  ASSERT_TRUE(objects.ok()) << objects.status();
  auto keys = Keys(*objects);
  ASSERT_EQ(keys.size(), 6u);
  EXPECT_EQ(keys[0], (Obj{0x0C4, 10, 10, 12, 0}));  // 16x4
  EXPECT_EQ(keys[1], (Obj{0x0C4, 26, 10, 0, 0}));   // 4x4
  EXPECT_EQ(keys[2], (Obj{0x029, 10, 9, 14, 0}));   // x10..26
  EXPECT_EQ(keys[3], (Obj{0x029, 27, 9, 0, 0}));    // x27..29

  // Height 20: side rims split 16 + 4.
  objects =
      BuildPitPlatformObjects({.x = 10, .y = 10, .width = 4, .height = 20});
  ASSERT_TRUE(objects.ok()) << objects.status();
  keys = Keys(*objects);
  ASSERT_EQ(keys.size(), 8u);
  EXPECT_EQ(keys[0], (Obj{0x0C4, 10, 10, 3, 0}));  // 4x16
  EXPECT_EQ(keys[1], (Obj{0x0C4, 10, 26, 0, 0}));  // 4x4
  EXPECT_EQ(keys[2], (Obj{0x029, 9, 9, 3, 0}));    // x9..14
  EXPECT_EQ(keys[3], (Obj{0x02A, 9, 30, 3, 0}));
  EXPECT_EQ(keys[4], (Obj{0x06B, 9, 10, 15, 0}));
  EXPECT_EQ(keys[5], (Obj{0x06B, 9, 26, 3, 0}));
  EXPECT_EQ(keys[6], (Obj{0x06A, 14, 10, 15, 0}));
  EXPECT_EQ(keys[7], (Obj{0x06A, 14, 26, 3, 0}));
}

TEST(PitPlatform, RejectsBadShapes) {
  EXPECT_FALSE(
      BuildPitPlatformObjects({.x = 8, .y = 8, .width = 6, .height = 4}).ok());
  // A closed west side needs column x-1.
  EXPECT_FALSE(
      BuildPitPlatformObjects({.x = 0, .y = 8, .width = 4, .height = 4}).ok());
  PitPlatformSpec open_west{.x = 0, .y = 8, .width = 4, .height = 4};
  open_west.open[Side::kWest] = true;
  EXPECT_TRUE(BuildPitPlatformObjects(open_west).ok());
  // A gap leaving a 2-tile top rim run is below $029's 3-tile minimum.
  PitPlatformSpec short_run{.x = 8, .y = 8, .width = 8, .height = 4};
  short_run.gaps[Side::kNorth] = {{9, 16}};
  EXPECT_FALSE(BuildPitPlatformObjects(short_run).ok());
  PitPlatformSpec outside_gap{.x = 8, .y = 8, .width = 8, .height = 4};
  outside_gap.gaps[Side::kWest] = {{4, 9}};
  EXPECT_FALSE(BuildPitPlatformObjects(outside_gap).ok());
}

TEST(PitMaskOrder, ReportsOnlyNewlyErasedFloor) {
  const RoomObject floor(0x0C4, 8, 8, 15, 0);  // 16x16 at (8,8)
  const RoomObject far_mask(0x0C2, 40, 40, 0, 0);
  const RoomObject island_mask(0x0C2, 12, 12, 0, 0);  // 4x4 at (12,12)
  const std::vector<RoomObject> before = {floor, far_mask};

  // Appended mask over the earlier floor.
  auto added =
      FindNewPitMaskFloorErasures(before, {floor, far_mask, island_mask});
  ASSERT_TRUE(added.ok()) << added.status();
  ASSERT_EQ(added->size(), 1u);
  EXPECT_EQ((*added)[0].mask_index, 2);
  EXPECT_EQ((*added)[0].floor_index, 0);
  EXPECT_EQ((*added)[0].overlap.x, 12);
  EXPECT_EQ((*added)[0].overlap.y, 12);
  EXPECT_EQ((*added)[0].overlap.width, 4);
  EXPECT_EQ((*added)[0].overlap.height, 4);

  // A mask ahead of the floor, or in another list, erases nothing.
  added = FindNewPitMaskFloorErasures(before, {island_mask, floor, far_mask});
  ASSERT_TRUE(added.ok());
  EXPECT_TRUE(added->empty());
  added = FindNewPitMaskFloorErasures(
      before, {floor, far_mask, RoomObject(0x0C2, 12, 12, 0, 1)});
  ASSERT_TRUE(added.ok());
  EXPECT_TRUE(added->empty());

  // An erasure the room already had is not new; moving the floor ahead of
  // an existing mask is.
  const std::vector<RoomObject> erased = {floor, island_mask};
  added = FindNewPitMaskFloorErasures(erased, erased);
  ASSERT_TRUE(added.ok());
  EXPECT_TRUE(added->empty());
  added =
      FindNewPitMaskFloorErasures({island_mask, floor}, {floor, island_mask});
  ASSERT_TRUE(added.ok());
  EXPECT_EQ(added->size(), 1u);
}

}  // namespace
}  // namespace yaze::zelda3
