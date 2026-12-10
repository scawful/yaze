#include "zelda3/dungeon/wall_composer.h"

#include <algorithm>
#include "gtest/gtest.h"
#include "zelda3/dungeon/room_pattern.h"
#include "zelda3/dungeon/stair_contact.h"

namespace yaze::zelda3 {
namespace {
WallOutline Stairwell() {
  WallOutline wall{{{47, 16}, {55, 16}, {55, 24}, {47, 24}}};
  wall.stairs = {{{48, 12}, true}};
  return wall;
}

// All Hallows Eve $0DA. Values are the measured 14x4 wall on BG1 and
// BG2 and the 4x4 stair stamp on BG1. Retain a fixed digest independent
// of the code under test (Oracle dungeon_contact_library.json).
TEST(MeasuredStairContact, HallowsTranslatedLayersOrderOverwriteAndUnknown) {
  const StairContactFamily family{
      "hallows_0da_south_stair_wall_cut",
      "0x0DA",
      "8af62ddce03e0a50e6e2e7e9dfa7a04dc2e663d8ed2b9ececb9e6371e3eb63f4",
      {{4, 6, 0, -5, 0, false}, {0xF9D, 7, 0, 0, 0, true}}};
  StairContactTrace wall{56, 4, 6, 0, 33, 47, {}};
  StairContactTrace stair{57, 0xF9D, 7, 0, 38, 47, {}};
  auto write = [](StairContactTrace& t, int bg, int x, int y, int id,
                  int flags) {
    ObjectDrawer::TileTrace tile{};
    tile.layer = bg;
    tile.x_tile = t.x + x;
    tile.y_tile = t.y + y;
    tile.tile_id = id;
    tile.flags = flags;
    t.writes.push_back(tile);
  };
  for (int bg = 0; bg < 2; ++bg) {
    for (int x = 0; x < 14; ++x) {
      write(wall, bg, x, 0, 172, x % 2 ? 34 : 35);
      write(wall, bg, x, 1, 112, 18);
      write(wall, bg, x, 2, 96 + x % 2, 18);
      write(wall, bg, x, 3, 80 + x % 2, 18);
    }
  }
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 4; ++x)
      write(stair, 0, x, y, 125 - 16 * y + (x == 1 || x == 2), x < 2 ? 18 : 19);
  }
  std::array<StairContactFinalOwner, 2> owners{{{true, 57}, {true, 56}}};
  auto inspect = [&]() {
    return InspectStairContactCell({family}, {wall, stair}, 38, 47, owners);
  };
  auto result = inspect();
  ASSERT_EQ(result.size(), 2u);
  EXPECT_EQ(result[0].verdict, "satisfied");
  EXPECT_EQ(result[1].verdict, "satisfied");
  EXPECT_EQ(result[1].expected_index, 56);
  owners[1] = {true, 58};
  EXPECT_EQ(inspect()[1].reason, "cell_overwritten");
  owners[1] = {};
  EXPECT_EQ(inspect()[1].verdict, "unknown");
  wall.index = 58;
  EXPECT_EQ(inspect()[0].reason, "member_draw_order");
  ++wall.writes.front().tile_id;
  EXPECT_EQ(inspect()[0].reason, "member_writes_differ_from_donor");
  ++wall.x;
  EXPECT_EQ(inspect()[0].reason, "unmeasured_assembly");
}

TEST(WallComposer, DoorApproachNeedsTwoOpenTilesAcrossTheRoute) {
  FurnishingAccess access;
  access.walkable.fill(true);
  const auto anchor =
      DoorApproachAnchor(0, DoorDirection::North, DoorType::NormalDoor);
  access.start = {anchor.x, anchor.y + 4};
  const int barrier = anchor.y + 2;
  for (int x = 0; x < 64; ++x)
    access.walkable[barrier * 64 + x] = false;
  access.walkable[barrier * 64 + anchor.x] = true;
  const int cell = anchor.y * 64 + anchor.x;
  EXPECT_FALSE(ReachableFurnishingAnchors(access, {})[cell]);
  access.walkable[barrier * 64 + anchor.x + 1] = true;
  EXPECT_TRUE(ReachableFurnishingAnchors(access, {})[cell]);
}

TEST(WallComposer, RailheadCeilingTakesPrecedenceOverContinuousWestWall) {
  const FixedLayoutShape split{4,
                               {{0x61, 0, 0, {2, 6, 4, 52}},
                                {0x02, 0, 0, {6, 26, 52, 4}},
                                {0x01, 0, 0, {6, 36, 52, 4}},
                                {0, 0, 0, {0, 30, 64, 2}},
                                {0, 0, 0, {0, 32, 64, 2}},
                                {0, 0, 0, {0, 34, 64, 2}}}};
  EXPECT_FALSE(split.Check(0x98, {2, 31, 4, 4}, true).ok());
  EXPECT_TRUE(split.Check(0x98, {2, 15, 4, 4}, true).ok());
  EXPECT_FALSE(split.Check(0x98, {14, 29, 4, 8}, false).ok());
  EXPECT_TRUE(split.Check(0x98, {6, 22, 4, 4}, false).ok());
  const FixedLayoutShape full{7, {{0x62, 0, 0, {58, 6, 4, 52}}}};
  EXPECT_TRUE(full.Check(0x97, {58, 31, 4, 4}, true).ok());
}

TEST(WallComposer, FitsTheRailheadStairOnItsNorthFace) {
  auto result = ComposeDungeonWalls(Stairwell(), {});
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->size(), 9u);
  const auto& north = (*result)[4];
  EXPECT_EQ(north.id, 3);
  EXPECT_EQ(north.size, 3);
  EXPECT_EQ(north.bounds.x, 47);
  EXPECT_EQ(north.bounds.y, 12);
  EXPECT_EQ(result->back().id, 0x132);
}
TEST(WallComposer, UpperAndLowerRunsSplitUsingDifferentSizeEncoding) {
  WallOutline wall{{{2, 12}, {62, 12}}, false, false};
  auto upper = ComposeDungeonWalls(wall, {});
  ASSERT_TRUE(upper.ok()) << upper.status();
  ASSERT_EQ(upper->size(), 2u);
  EXPECT_EQ(upper->front().size, 15);
  EXPECT_EQ(upper->back().bounds.x, 32);
  wall.lower = true;
  auto lower = ComposeDungeonWalls(wall, {});
  ASSERT_TRUE(lower.ok()) << lower.status();
  ASSERT_EQ(lower->size(), 2u);
  EXPECT_EQ(lower->front().size, 15);
  EXPECT_EQ(lower->back().size, 13);
  EXPECT_EQ(lower->back().bounds.x, 34);
}
TEST(WallComposer, FitsAReturnAndASouthStair) {
  WallOutline wall{
      {{12, 12}, {40, 12}, {40, 24}, {28, 24}, {28, 40}, {12, 40}}};
  wall.stairs = {{{18, 40}, false}};
  auto result = ComposeDungeonWalls(wall, {});
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ((*result)[3].id, 0x10F);
  EXPECT_EQ(result->back().object_list, 2);
  EXPECT_EQ(result->back().size, 3);
}
TEST(WallComposer, ReportsTheObstructedApproachCell) {
  auto result =
      ComposeDungeonWalls(Stairwell(), {{{49, 10, 2, 2}, "filled pot"}});
  EXPECT_FALSE(result.ok());
  EXPECT_TRUE(result.status().message().find("(49,10): obstructs filled pot") !=
              std::string::npos);
}
TEST(WallComposer, DetectsCornerCutsAndOverlappingMouths) {
  auto wall = Stairwell();
  wall.stairs[0].anchor.x = 46;
  EXPECT_FALSE(ComposeDungeonWalls(wall, {}).ok());
  wall = Stairwell();
  wall.stairs.push_back({{49, 12}, true});
  EXPECT_FALSE(ComposeDungeonWalls(wall, {}).ok());
}
TEST(WallComposer, RejectsBadGeometry) {
  WallOutline narrow{{{10, 10},
                      {30, 10},
                      {30, 26},
                      {24, 26},
                      {24, 14},
                      {22, 14},
                      {22, 26},
                      {10, 26}}};
  EXPECT_FALSE(ComposeDungeonWalls(narrow, {}).ok());
  EXPECT_FALSE(ComposeDungeonWalls({{{2, 2}, {12, 2}}, false}, {}).ok());
  EXPECT_FALSE(ComposeDungeonWalls({{{8, 12}, {15, 12}}, false}, {}).ok());
  EXPECT_FALSE(ComposeDungeonWalls(
                   {{{8, 8}, {8, 18}, {12, 18}, {12, 14}, {6, 14}}, false}, {})
                   .ok());
}
TEST(WallComposer, ClosedFloorSupportsBothWindingDirections) {
  auto wall = Stairwell();
  auto clockwise = ComposeDungeonWalls(wall, {});
  std::reverse(wall.vertices.begin() + 1, wall.vertices.end());
  auto reversed = ComposeDungeonWalls(wall, {});
  ASSERT_TRUE(clockwise.ok());
  ASSERT_TRUE(reversed.ok());
  ASSERT_EQ(clockwise->size(), reversed->size());
  for (size_t i = 0; i < clockwise->size(); ++i) {
    EXPECT_EQ((*clockwise)[i].id, (*reversed)[i].id);
    EXPECT_EQ((*clockwise)[i].bounds.x, (*reversed)[i].bounds.x);
    EXPECT_EQ((*clockwise)[i].bounds.y, (*reversed)[i].bounds.y);
  }
}
}  // namespace
}  // namespace yaze::zelda3
