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
  overworld.mutable_entrances()->push_back(entrance);
  overworld.mutable_entrances()->push_back(removed);

  overworld.mutable_all_items()->push_back(
      zelda3::OverworldItem(0x03, 0xA0, 8, 8, false));
  zelda3::OverworldItem removed_item(0x06, 0xA0, 8, 8, false);
  removed_item.deleted = true;
  overworld.mutable_all_items()->push_back(removed_item);
  overworld.mutable_all_items()->push_back(
      zelda3::OverworldItem(0x04, 0xB0, 8, 8, false));

  const TailMapEntityCensus census = CensusTailMapEntities(overworld, 0xA0);
  EXPECT_EQ(census.entrances, 1);
  EXPECT_EQ(census.sprites, 2);
  EXPECT_EQ(census.sprites_beginning, 1);
  EXPECT_EQ(census.sprites_pendants, 0);
  EXPECT_EQ(census.sprites_crystals, 1);
  EXPECT_EQ(census.items, 1);
}

}  // namespace
}  // namespace yaze::editor
