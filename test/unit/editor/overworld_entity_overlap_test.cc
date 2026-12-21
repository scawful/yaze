#include "app/editor/overworld/entity/entity_overlap.h"

#include <memory>
#include <vector>

#include "app/editor/overworld/entity/overworld_entity_renderer.h"
#include "gtest/gtest.h"

namespace yaze::editor {
namespace {
TEST(EntityOverlapTest, SameIdUsesPlacementPhaseAndRow) {
  Rom rom;
  auto world = std::make_unique<zelda3::Overworld>(&rom);
  auto& actors = *world->mutable_sprites(0);
  const std::vector<uint8_t> graphics;
  for (int i = 0; i < 2; ++i) {
    actors.emplace_back(graphics, 0x2e, 0x41, 3, 5, 48, 80);
    actors.back().set_subtype(i);
    actors.back().set_placement_id(110 + i);
  }
  *world->mutable_sprites(1) = actors;
  auto first = EntityChoice::Find(*world, 0, &actors[0]);
  auto second = EntityChoice::Find(*world, 0, &actors[1]);
  ASSERT_TRUE(first && second);
  EXPECT_NE(*first, *second);
  EXPECT_EQ(second->detail, 1);
  EXPECT_EQ(second->Resolve(*world, 0), &actors[1]);
  EXPECT_EQ(second->Resolve(*world, 1), nullptr);
  EXPECT_EQ(second->Resolve(*world, -1), nullptr);
  actors[1].set_subtype(3);
  EXPECT_EQ(second->Resolve(*world, 0), nullptr);
  actors[1].set_subtype(1);
  actors[1].set_placement_id(113);
  EXPECT_EQ(second->Resolve(*world, 0), nullptr);
  actors.reserve(actors.capacity() + 10);
  EXPECT_EQ(first->Resolve(*world, 0), nullptr);
}

TEST(EntityOverlapTest, ItemsInvalidateOnDeletionAndIndexShift) {
  Rom rom;
  auto world = std::make_unique<zelda3::Overworld>(&rom);
  auto& items = *world->mutable_all_items();
  items.emplace_back(2, 0x2e, 48, 80, false);
  items.emplace_back(2, 0x2e, 48, 80, true);
  auto hit = EntityChoice::Find(*world, 0, &items[1]);
  ASSERT_TRUE(hit);
  EXPECT_EQ(hit->Resolve(*world, 0), &items[1]);
  items[1].deleted = true;
  EXPECT_EQ(hit->Resolve(*world, 0), nullptr);
  items.erase(items.begin());
  EXPECT_EQ(hit->Resolve(*world, 0), nullptr);
}

TEST(EntityOverlapTest, HoverAndSelectionRestoreFullGlyphAndMarkerOpacity) {
  EXPECT_EQ(ApplyEntityGlyphAlpha(255, false, false), 199);
  EXPECT_EQ(ApplyEntityGlyphAlpha(255, true, false), 255);
  EXPECT_EQ(ApplyEntityGlyphAlpha(255, false, true), 255);
  const ImVec4 marker(0.5f, 0.7f, 1.f, 0.8f);
  EXPECT_FLOAT_EQ(ApplyEntityMarkerOpacity(marker, false, false).w, 0.624f);
  EXPECT_FLOAT_EQ(ApplyEntityMarkerOpacity(marker, true, false).w, 0.8f);
  EXPECT_FLOAT_EQ(ApplyEntityMarkerOpacity(marker, false, true).w, 0.8f);
}
}  // namespace
}  // namespace yaze::editor
