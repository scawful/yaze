#include "zelda3/overworld/overworld_collision_audit.h"

#include <array>
#include <vector>

#include "gtest/gtest.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {
namespace {

gfx::Tile16 MakeUniformTile16(uint16_t tile8_id) {
  gfx::Tile16 t;
  t.tile0_.id_ = tile8_id;
  t.tile1_.id_ = tile8_id;
  t.tile2_.id_ = tile8_id;
  t.tile3_.id_ = tile8_id;
  return t;
}

TEST(OverworldCollisionAuditTest, ClassifiesTileTypeCategories) {
  EXPECT_EQ(ClassifyOverworldTileType(0x00),
            OverworldCollisionCategory::kWalkable);
  EXPECT_EQ(ClassifyOverworldTileType(0x22),
            OverworldCollisionCategory::kStairs);
  EXPECT_EQ(ClassifyOverworldTileType(0x09),
            OverworldCollisionCategory::kShallowWater);
  EXPECT_EQ(ClassifyOverworldTileType(0x08),
            OverworldCollisionCategory::kDeepWater);
  EXPECT_EQ(ClassifyOverworldTileType(0x6C),
            OverworldCollisionCategory::kRoughWater);
  EXPECT_EQ(ClassifyOverworldTileType(0x6F),
            OverworldCollisionCategory::kRoughWater);
  EXPECT_EQ(ClassifyOverworldTileType(0x20), OverworldCollisionCategory::kPit);
  EXPECT_EQ(ClassifyOverworldTileType(0x29),
            OverworldCollisionCategory::kLedge);
  EXPECT_EQ(ClassifyOverworldTileType(0x52),
            OverworldCollisionCategory::kInteractive);
  EXPECT_EQ(ClassifyOverworldTileType(0x01),
            OverworldCollisionCategory::kSolid);
}

TEST(OverworldCollisionAuditTest, DetectsSeamsStairsAndBlockedEndpoints) {
  Rom rom;
  Overworld overworld(&rom);

  // Populate tile8 collision table:
  //   chr 1 -> $00 (Walkable)
  //   chr 2 -> $01 (Solid)
  //   chr 3 -> $22 (Stairs)
  //   chr 4 -> $08 (Deep Water)
  auto* tt = overworld.mutable_all_tiles_types();
  tt->fill(0x01);
  (*tt)[1] = 0x00;
  (*tt)[2] = 0x01;
  (*tt)[3] = 0x22;
  (*tt)[4] = 0x08;

  // Tile16 IDs: 0 = Walkable, 1 = Solid, 2 = Stairs ($22), 3 = Deep Water.
  auto* t16 = overworld.mutable_tiles16();
  t16->resize(8);
  (*t16)[0] = MakeUniformTile16(1);
  (*t16)[1] = MakeUniformTile16(2);
  (*t16)[2] = MakeUniformTile16(3);
  (*t16)[3] = MakeUniformTile16(4);

  // Fill Special World (maps $80-$BF) with Solid (Tile16 = 1).
  auto* maps = overworld.mutable_map_tiles();
  maps->special_world.assign(256, std::vector<uint16_t>(256, 1));

  // Map $87 is col=7, row=0 (wx: 224..255, wy: 0..31).
  // Map $8F is col=7, row=1 (wx: 224..255, wy: 32..63).
  // Put Walkable at $87 south edge (17, 31) and leave $8F north edge (17, 0)
  // Solid -> exact Sky Islands $87 <-> $8F @ x=17 seam mismatch!
  maps->special_world[7 * 32 + 17][0 * 32 + 31] = 0;  // $87 (17,31) walkable
  maps->special_world[7 * 32 + 17][1 * 32 + 0] = 1;   // $8F (17,0) solid

  // Place a $22 stairs tile on $8F at (5, 5), walkable at (6, 6), water at (7,
  // 7).
  maps->special_world[7 * 32 + 5][1 * 32 + 5] = 2;
  maps->special_world[7 * 32 + 6][1 * 32 + 6] = 0;
  maps->special_world[7 * 32 + 7][1 * 32 + 7] = 3;

  // Place one walkable entrance at $8F (6, 6) and one blocked entrance at (10,
  // 10).
  OverworldEntrance good_ent(7 * 512 + 6 * 16 + 8, 1 * 512 + 6 * 16 + 8, 0x29,
                             0x8F, 0, false);
  OverworldEntrance bad_ent(7 * 512 + 10 * 16 + 8, 1 * 512 + 10 * 16 + 8, 0x2A,
                            0x8F, 0, false);
  overworld.entrances().push_back(good_ent);
  overworld.entrances().push_back(bad_ent);

  const auto audit = AuditOverworldMapCollision(overworld, nullptr, 0x8F);
  ASSERT_TRUE(audit.valid) << audit.error;
  EXPECT_EQ(audit.stairs_tiles, 1);
  EXPECT_EQ(audit.water_tiles, 1);
  EXPECT_EQ(audit.walkable_tiles, 1);
  EXPECT_EQ(audit.record413_entries_on_map, 0);
  EXPECT_EQ(audit.semantic_override_tiles, 0);
  EXPECT_EQ(audit.Cell(5, 5).quad_categories[0],
            OverworldCollisionCategory::kStairs);

  ASSERT_EQ(audit.seam_mismatches.size(), 1u);
  EXPECT_EQ(audit.seam_mismatches[0].direction, OverworldSeamDirection::kNorth);
  EXPECT_EQ(audit.seam_mismatches[0].neighbor_map_id, 0x87);
  EXPECT_EQ(audit.seam_mismatches[0].local_tx, 17);
  EXPECT_EQ(audit.seam_mismatches[0].local_ty, 0);

  ASSERT_EQ(audit.endpoint_audits.size(), 2u);
  EXPECT_EQ(audit.blocked_endpoints, 1);
  EXPECT_FALSE(audit.endpoint_audits[0].blocked);
  EXPECT_TRUE(audit.endpoint_audits[1].blocked);

  // Repairing the seam at $8F (17, 0) clears the seam mismatch to 0.
  maps->special_world[7 * 32 + 17][1 * 32 + 0] = 0;
  const auto repaired = AuditOverworldMapCollision(overworld, nullptr, 0x8F);
  EXPECT_TRUE(repaired.seam_mismatches.empty());
}

}  // namespace
}  // namespace yaze::zelda3
