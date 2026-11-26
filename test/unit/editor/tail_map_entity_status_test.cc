#include "app/editor/overworld/entity/entity_mutation_service.h"

#include "gtest/gtest.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {
namespace {

TEST(TailMapEntityStatusTest, LimitationMatchesTheWorkbenchCopy) {
  const std::string native = DescribeTailMapEntityLimitation(true);
  EXPECT_NE(native.find("existing table rows"), std::string::npos);
  EXPECT_NE(native.find("native Save workflow"), std::string::npos);
  const std::string other = DescribeTailMapEntityLimitation(false);
  EXPECT_NE(other.find("loaded ROM layout"), std::string::npos);
  EXPECT_EQ(native.find("loaded ROM layout"), std::string::npos);
}

TEST(TailMapEntityStatusTest, CensusCountsOnlyTheRequestedMap) {
  zelda3::Overworld overworld(nullptr);
  zelda3::Sprite on_tail(0x01, 1, 2, 0, 0, false);
  on_tail.SetOverworldArea(0xA0, 1, 2);
  zelda3::Sprite elsewhere(0x02, 1, 2, 0, 0, false);
  elsewhere.SetOverworldArea(0x01, 1, 2);
  zelda3::Sprite removed_sprite(0x05, 1, 2, 0, 0, false);
  removed_sprite.SetOverworldArea(0xA0, 1, 2);
  removed_sprite.set_deleted(true);
  overworld.mutable_sprites(0)->push_back(on_tail);
  overworld.mutable_sprites(0)->push_back(removed_sprite);
  overworld.mutable_sprites(1)->push_back(elsewhere);
  zelda3::Sprite crystal_phase(0x07, 1, 2, 0, 0, false);
  crystal_phase.SetOverworldArea(0xA0, 1, 2);
  overworld.mutable_sprites(2)->push_back(crystal_phase);

  zelda3::OverworldEntrance entrance(16, 16, 1, 0xA0, 0, false);
  zelda3::OverworldEntrance removed(16, 32, 2, 0xA0, 0, false);
  removed.deleted = true;
  zelda3::OverworldEntrance hole_entrance(8, 12, 9, 0xA0, 0, true);
  overworld.mutable_entrances()->push_back(entrance);
  overworld.mutable_entrances()->push_back(removed);
  overworld.mutable_entrances()->push_back(hole_entrance);
  zelda3::OverworldEntrance hole(40, 48, 3, 0xA0, 0, true);
  zelda3::OverworldEntrance removed_hole(40, 64, 4, 0xA0, 0, true);
  removed_hole.deleted = true;
  overworld.mutable_holes()->push_back(hole);
  overworld.mutable_holes()->push_back(removed_hole);
  zelda3::OverworldExit exit_on_tail;
  exit_on_tail.room_id_ = 0x12;
  exit_on_tail.map_id_ = 0xA0;
  exit_on_tail.x_ = 24;
  exit_on_tail.y_ = 32;
  zelda3::OverworldExit removed_exit;
  removed_exit.room_id_ = 0x99;
  removed_exit.map_id_ = 0xA0;
  removed_exit.deleted_ = true;
  zelda3::OverworldExit other_map;
  other_map.room_id_ = 0x20;
  other_map.map_id_ = 0xB0;
  zelda3::OverworldExit hole_exit;
  hole_exit.room_id_ = 0x34;
  hole_exit.map_id_ = 0xA0;
  hole_exit.x_ = 4;
  hole_exit.y_ = 6;
  hole_exit.is_hole_ = true;
  overworld.mutable_exits()->push_back(exit_on_tail);
  overworld.mutable_exits()->push_back(removed_exit);
  overworld.mutable_exits()->push_back(hole_exit);
  overworld.mutable_exits()->push_back(other_map);

  overworld.mutable_all_items()->push_back(
      zelda3::OverworldItem(0x03, 0xA0, 8, 8, false));
  zelda3::OverworldItem removed_item(0x06, 0xA0, 8, 8, false);
  removed_item.deleted = true;
  overworld.mutable_all_items()->push_back(removed_item);
  overworld.mutable_all_items()->push_back(
      zelda3::OverworldItem(0x04, 0xB0, 8, 8, false));

  const TailMapEntityCensus census = CensusTailMapEntities(overworld, 0xA0);
  EXPECT_EQ(census.entrances, 1);
  EXPECT_EQ(census.holes, 3);
  EXPECT_FALSE(census.holes_merged);
  EXPECT_EQ(census.exits, 1);
  EXPECT_EQ(census.sprites, 2);
  EXPECT_EQ(census.sprites_beginning, 1);
  EXPECT_EQ(census.sprites_pendants, 0);
  EXPECT_EQ(census.sprites_crystals, 1);
  EXPECT_EQ(census.items, 1);
  ASSERT_EQ(census.entrance_list.size(), 1u);
  EXPECT_EQ(census.entrance_list[0].id, 1);
  EXPECT_EQ(census.entrance_list[0].x, 16);
  EXPECT_EQ(census.entrance_list[0].y, 16);
  EXPECT_FALSE(census.entrance_list[0].hole);
  EXPECT_STREQ(census.entrance_list[0].source, "entrance");
  ASSERT_EQ(census.hole_list.size(), 3u);
  EXPECT_EQ(census.hole_list[0].id, 9);
  EXPECT_EQ(census.hole_list[0].x, 8);
  EXPECT_EQ(census.hole_list[0].y, 12);
  EXPECT_TRUE(census.hole_list[0].hole);
  EXPECT_STREQ(census.hole_list[0].source, "entrance");
  EXPECT_EQ(census.hole_list[1].id, 3);
  EXPECT_EQ(census.hole_list[1].x, 40);
  EXPECT_EQ(census.hole_list[1].y, 48);
  EXPECT_TRUE(census.hole_list[1].hole);
  EXPECT_STREQ(census.hole_list[1].source, "hole");
  EXPECT_EQ(census.hole_list[2].id, 0x34);
  EXPECT_EQ(census.hole_list[2].x, 4);
  EXPECT_EQ(census.hole_list[2].y, 6);
  EXPECT_TRUE(census.hole_list[2].hole);
  EXPECT_STREQ(census.hole_list[2].source, "exit");
  ASSERT_EQ(census.exit_list.size(), 1u);
  EXPECT_EQ(census.exit_list[0].id, 0x12);
  EXPECT_EQ(census.exit_list[0].x, 24);
  EXPECT_EQ(census.exit_list[0].y, 32);
  EXPECT_FALSE(census.exit_list[0].hole);
  EXPECT_STREQ(census.exit_list[0].source, "exit");
  ASSERT_EQ(census.sprite_list.size(), 2u);
  EXPECT_EQ(census.sprite_list[0].id, 0x01);
  EXPECT_EQ(census.sprite_list[0].x, 1);
  EXPECT_EQ(census.sprite_list[0].y, 2);
  EXPECT_EQ(census.sprite_list[0].phase, 0);
  EXPECT_STREQ(TailMapSpritePhaseName(census.sprite_list[0].phase),
               "beginning");
  EXPECT_EQ(census.sprite_list[1].id, 0x07);
  EXPECT_EQ(census.sprite_list[1].phase, 2);
  EXPECT_STREQ(TailMapSpritePhaseName(census.sprite_list[1].phase), "crystals");
  ASSERT_EQ(census.item_list.size(), 1u);
  EXPECT_EQ(census.item_list[0].id, 0x03);
  EXPECT_EQ(census.item_list[0].x, 8);
  EXPECT_EQ(census.item_list[0].y, 8);
  EXPECT_STREQ(census.item_list[0].source, "item");
  EXPECT_STREQ(census.sprite_list[0].source, "sprite");
}

}  // namespace
}  // namespace yaze::editor
