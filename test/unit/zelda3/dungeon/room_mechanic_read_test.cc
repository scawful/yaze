#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/track_collision_generator.h"
#include "zelda3/dungeon/water_fill_zone.h"

#include "gtest/gtest.h"

namespace yaze::zelda3 {
namespace {

TEST(RoomMechanicReadTest, ListsOnlyMinecartCollisionTiles) {
  EXPECT_TRUE(IsMinecartStopTile(0xB7));
  EXPECT_TRUE(IsMinecartStopTile(0xBA));
  EXPECT_FALSE(IsMinecartStopTile(0xB6));
  EXPECT_FALSE(IsMinecartStopTile(0xBB));
  EXPECT_TRUE(IsMinecartSwitchTile(0xD0));
  EXPECT_TRUE(IsMinecartSwitchTile(0xD3));
  EXPECT_FALSE(IsMinecartSwitchTile(0xBE));
  EXPECT_FALSE(IsMinecartSwitchTile(0xCF));
  EXPECT_TRUE(IsMinecartTrackCollisionTile(0xB0));
  EXPECT_TRUE(IsMinecartTrackCollisionTile(0xBE));
  EXPECT_TRUE(IsMinecartTrackCollisionTile(0xD0));
  EXPECT_TRUE(IsMinecartTrackCollisionTile(0xD3));
  EXPECT_FALSE(IsMinecartTrackCollisionTile(0x00));
  EXPECT_FALSE(IsMinecartTrackCollisionTile(0xAF));
  EXPECT_FALSE(IsMinecartTrackCollisionTile(0xBF));
  EXPECT_FALSE(IsMinecartTrackCollisionTile(0xCF));
  EXPECT_STREQ(MinecartTrackTileKind(0xB0), "straight");
  EXPECT_STREQ(MinecartTrackTileKind(0xB1), "straight");
  EXPECT_STREQ(MinecartTrackTileKind(0xB2), "corner");
  EXPECT_STREQ(MinecartTrackTileKind(0xB5), "corner");
  EXPECT_STREQ(MinecartTrackTileKind(0xB6), "intersection");
  EXPECT_STREQ(MinecartTrackTileKind(0xB7), "stop");
  EXPECT_STREQ(MinecartTrackTileKind(0xBA), "stop");
  EXPECT_STREQ(MinecartTrackTileKind(0xBB), "t_junction");
  EXPECT_STREQ(MinecartTrackTileKind(0xBE), "t_junction");
  EXPECT_STREQ(MinecartTrackTileKind(0xD0), "switch");
  EXPECT_STREQ(MinecartTrackTileKind(0xD3), "switch");
  EXPECT_STREQ(MinecartTrackTileKind(0x00), "other");

  CustomCollisionMap map;
  map.has_data = true;
  map.tiles[2 * 64 + 3] = 0xB0;
  map.tiles[4 * 64 + 5] = 0x01;
  const auto tiles = ListMinecartTrackTiles(map);
  ASSERT_EQ(tiles.size(), 1u);
  EXPECT_EQ(tiles[0].x, 3);
  EXPECT_EQ(tiles[0].y, 2);
  EXPECT_EQ(tiles[0].value, 0xB0);
}

TEST(RoomMechanicReadTest, FindsTheWaterZoneForOneRoom) {
  const std::vector<WaterFillZoneEntry> zones = {
      {0x10, 0x01, {1, 2}},
      {0x20, 0x02, {3}},
  };
  const auto* found = FindWaterFillZoneForRoom(zones, 0x20);
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->sram_bit_mask, 0x02);
  EXPECT_EQ(found->fill_offsets.size(), 1u);
  EXPECT_EQ(FindWaterFillZoneForRoom(zones, 0x30), nullptr);
}

TEST(RoomMechanicReadTest, RejectsAWaterHeaderWithMoreThanEightZones) {
  EXPECT_FALSE(WaterFillHeaderDeclaresTooManyZones(0));
  EXPECT_FALSE(WaterFillHeaderDeclaresTooManyZones(8));
  EXPECT_TRUE(WaterFillHeaderDeclaresTooManyZones(9));
  EXPECT_FALSE(WaterFillHeaderDeclaresTooManyZones(kWaterFillVersion2Bit | 2));
  EXPECT_TRUE(WaterFillHeaderDeclaresTooManyZones(kWaterFillVersion2Bit | 9));
}

TEST(RoomMechanicReadTest, DecodesWaterFillOffsetsOntoTheRoomGrid) {
  const auto origin = WaterFillOffsetToPoint(0);
  EXPECT_EQ(origin.x, 0);
  EXPECT_EQ(origin.y, 0);
  const auto tile = WaterFillOffsetToPoint(2 * 64 + 3);
  EXPECT_EQ(tile.x, 3);
  EXPECT_EQ(tile.y, 2);
  const auto corner = WaterFillOffsetToPoint(63 * 64 + 63);
  EXPECT_EQ(corner.x, 63);
  EXPECT_EQ(corner.y, 63);
}

}  // namespace
}  // namespace yaze::zelda3
