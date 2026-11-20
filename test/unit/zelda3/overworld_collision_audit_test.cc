#include "zelda3/overworld/overworld_collision_audit.h"

#include <array>
#include <filesystem>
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

TEST(OverworldCollisionAuditTest, CustomRuleSetOverridesSeamTogglesAndJson) {
  auto rules = OverworldCollisionRuleSet::Default();
  EXPECT_EQ(rules.CustomOverrideCount(), 0);
  EXPECT_EQ(rules.Classify(0x00), OverworldCollisionCategory::kWalkable);
  EXPECT_EQ(rules.Classify(0x6E), OverworldCollisionCategory::kRoughWater);

  // Override TileType $6E -> kWalkable and $01 -> kStairs, adjust a color, and
  // enable water<->solid seam warnings.
  rules.tile_type_table[0x6E] = OverworldCollisionCategory::kWalkable;
  rules.tile_type_table[0x01] = OverworldCollisionCategory::kStairs;
  rules.flag_water_vs_solid = true;
  rules.category_colors[static_cast<size_t>(
      OverworldCollisionCategory::kStairs)] = {0.2f, 0.9f, 0.4f, 0.85f};
  EXPECT_EQ(rules.CustomOverrideCount(), 2);

  // Round-trip through JSON text and disk file.
  const std::string json_text = rules.Serialize();
  auto parsed = OverworldCollisionRuleSet::Parse(json_text);
  ASSERT_TRUE(parsed.ok()) << parsed.status().message();
  EXPECT_EQ(parsed->CustomOverrideCount(), 2);
  EXPECT_EQ(parsed->Classify(0x6E), OverworldCollisionCategory::kWalkable);
  EXPECT_EQ(parsed->Classify(0x01), OverworldCollisionCategory::kStairs);
  EXPECT_TRUE(parsed->flag_water_vs_solid);
  EXPECT_TRUE(parsed->flag_walkable_vs_solid);
  EXPECT_FLOAT_EQ(parsed->category_colors[static_cast<size_t>(
                      OverworldCollisionCategory::kStairs)][1],
                  0.9f);

  const auto tmp_path = std::filesystem::temp_directory_path() /
                        "yaze_test_ow_collision_rules.json";
  ASSERT_TRUE(rules.SaveToFile(tmp_path).ok());
  auto loaded = OverworldCollisionRuleSet::LoadFromFile(tmp_path);
  std::error_code rm_ec;
  std::filesystem::remove(tmp_path, rm_ec);
  ASSERT_TRUE(loaded.ok()) << loaded.status().message();
  EXPECT_EQ(loaded->Classify(0x6E), OverworldCollisionCategory::kWalkable);
  EXPECT_TRUE(loaded->flag_water_vs_solid);

  // Verify AuditOverworldMapCollision honors custom TileType rules and seam
  // toggles on a Light World map ($00 <-> $08 north/south boundary).
  Rom rom;
  Overworld overworld(&rom);
  auto* tt = overworld.mutable_all_tiles_types();
  tt->fill(0x01);
  (*tt)[1] = 0x08;  // Deep water
  (*tt)[2] = 0x01;  // Solid (default)
  (*tt)[3] = 0x6E;  // Rough water (default), overridden to Walkable

  auto* t16 = overworld.mutable_tiles16();
  t16->resize(8);
  (*t16)[0] = MakeUniformTile16(1);  // Deep water
  (*t16)[1] = MakeUniformTile16(2);  // Solid
  (*t16)[2] = MakeUniformTile16(3);  // $6E

  auto* maps = overworld.mutable_map_tiles();
  maps->light_world.assign(256, std::vector<uint16_t>(256, 1));
  // Place deep water on map $00 south edge (5, 31) against solid on map $08
  // north edge (5, 0), plus a $6E tile inside map $00 at (3, 3).
  maps->light_world[5][31] = 0;
  maps->light_world[3][3] = 2;

  // By default flag_water_vs_solid is false so coastlines stay quiet.
  const auto default_audit =
      AuditOverworldMapCollision(overworld, nullptr, 0x00);
  ASSERT_TRUE(default_audit.valid);
  EXPECT_TRUE(default_audit.seam_mismatches.empty());
  EXPECT_EQ(default_audit.walkable_tiles, 0);

  auto custom = OverworldCollisionRuleSet::Default();
  custom.tile_type_table[0x6E] = OverworldCollisionCategory::kWalkable;
  custom.flag_water_vs_solid = true;
  const auto custom_audit =
      AuditOverworldMapCollision(overworld, nullptr, 0x00, custom);
  ASSERT_TRUE(custom_audit.valid);
  EXPECT_EQ(custom_audit.seam_mismatches.size(), 1u);
  EXPECT_EQ(custom_audit.walkable_tiles, 1);
}

}  // namespace
}  // namespace yaze::zelda3
