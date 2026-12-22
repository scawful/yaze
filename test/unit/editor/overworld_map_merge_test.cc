#include "app/editor/overworld/overworld_map_merge.h"

#include <gtest/gtest.h>

namespace yaze::editor {
namespace {

OverworldMapDocument Map() {
  OverworldMapDocument map;
  map.map_id = 0x12;
  map.pages = {0x12};
  map.cells.assign(kOverworldMapCellsPerPage,
                   {.tile = 7, .words = {1, 2, 3, 4}});
  map.sprites = {{.phase = 0, .x = 3, .y = 4, .id = 8},
                 {.phase = 1, .x = 5, .y = 6, .id = 9}};
  map.items = {{.x = 2064, .y = 1040, .map = 0x12, .id = 1}};
  map.properties = {
      {.field = OverworldPropertyField::kAreaGraphics, .value = 0x20}};
  return map;
}

BringInPartState State(const OverworldMapPartStates& states,
                       OverworldMapPart part) {
  return states[static_cast<size_t>(part)];
}

TEST(OverworldMapMergeTest, PaintingDifferentCornersDoesNotConflict) {
  const auto base = Map();
  auto theirs = base, mine = base;
  theirs.cells[0].tile = 20;
  theirs.sprites[0].x = 9;
  mine.cells[1000].tile = 30;
  const auto states = CompareOverworldMaps(&base, theirs, mine);
  EXPECT_EQ(State(states, OverworldMapPart::kTiles), BringInPartState::kTheirs);
  EXPECT_EQ(State(states, OverworldMapPart::kSprites),
            BringInPartState::kTheirs);
  EXPECT_EQ(State(states, OverworldMapPart::kItems), BringInPartState::kSame);

  const auto merged = MergeOverworldMap(&base, theirs, mine);
  ASSERT_TRUE(merged.ok()) << merged.status();
  EXPECT_EQ(merged->cells[0].tile, 20);
  EXPECT_EQ(merged->cells[1000].tile, 30);
  EXPECT_TRUE(
      SameOverworldMapPart(OverworldMapPart::kSprites, *merged, theirs));
}

TEST(OverworldMapMergeTest, TheSameCellAsksAndEitherAnswerKeepsTheRest) {
  const auto base = Map();
  auto theirs = base, mine = base;
  theirs.cells[0].tile = 20;
  theirs.cells[1].tile = 21;
  mine.cells[0].tile = 30;
  mine.cells[2].tile = 32;
  EXPECT_EQ(State(CompareOverworldMaps(&base, theirs, mine),
                  OverworldMapPart::kTiles),
            BringInPartState::kConflict);
  EXPECT_FALSE(MergeOverworldMap(&base, theirs, mine).ok());

  OverworldMapPartChoices choices{};
  auto& tiles = choices[static_cast<size_t>(OverworldMapPart::kTiles)];
  tiles = BringInPartChoice::kTheirs;
  auto merged = MergeOverworldMap(&base, theirs, mine, choices);
  ASSERT_TRUE(merged.ok()) << merged.status();
  EXPECT_EQ(merged->cells[0].tile, 20);
  EXPECT_EQ(merged->cells[1].tile, 21);
  EXPECT_EQ(merged->cells[2].tile, 32);

  tiles = BringInPartChoice::kMine;
  merged = MergeOverworldMap(&base, theirs, mine, choices);
  ASSERT_TRUE(merged.ok()) << merged.status();
  EXPECT_TRUE(SameOverworldMapPart(OverworldMapPart::kTiles, *merged, mine));
}

TEST(OverworldMapMergeTest, WithoutACommonStartEveryDifferenceAsks) {
  const auto mine = Map();
  auto theirs = mine;
  theirs.items[0].id = 2;
  const auto states = CompareOverworldMaps(nullptr, theirs, mine);
  EXPECT_EQ(State(states, OverworldMapPart::kItems),
            BringInPartState::kConflict);
  EXPECT_EQ(State(states, OverworldMapPart::kTiles), BringInPartState::kSame);
  EXPECT_FALSE(MergeOverworldMap(nullptr, theirs, mine).ok());
}

TEST(OverworldMapMergeTest, TableOrderAndRowsAreNotChanges) {
  const auto base = Map();
  auto theirs = base;
  std::swap(theirs.sprites[0], theirs.sprites[1]);
  EXPECT_TRUE(SameOverworldMapPart(OverworldMapPart::kSprites, theirs, base));
}

TEST(OverworldMapMergeTest, ARedrawnTileIsAChange) {
  const auto base = Map();
  auto theirs = base;
  theirs.cells[5].words[2] = 99;
  EXPECT_EQ(State(CompareOverworldMaps(&base, theirs, base),
                  OverworldMapPart::kTiles),
            BringInPartState::kTheirs);
}

}  // namespace
}  // namespace yaze::editor
