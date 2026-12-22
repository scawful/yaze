#include "app/editor/dungeon/dungeon_room_merge.h"

#include <utility>

#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

using Part = DungeonRoomPart;
using State = BringInPartState;

DungeonRoomDocument Base() {
  DungeonRoomDocument document;
  document.source_room_id = 0x12;
  document.contents.objects = {zelda3::RoomObject(0x21, 8, 8, 2, 0)};
  document.contents.doors = {zelda3::Room::Door::FromRomBytes(0x63, 2)};
  document.contents.sprites = {{8, 3, 4, 2, 1, 2, false}};
  document.metadata.palette = 3;
  document.metadata.staircase_rooms = {1, 2, 3, 4};
  return document;
}

DungeonRoomPartChoices Choose(Part part, BringInPartChoice choice) {
  DungeonRoomPartChoices choices{};
  choices[static_cast<size_t>(part)] = choice;
  return choices;
}

TEST(DungeonRoomMergeTest, SeparatesTheirsMineAndConflictsByPart) {
  const auto base = Base();
  auto theirs = base;
  auto mine = base;
  theirs.contents.objects[0].x_ = 20;
  mine.contents.sprites[0].x = 9;
  theirs.metadata.staircase_rooms[2] = 0x44;
  mine.metadata.palette = 7;
  theirs.contents.doors.clear();
  mine.contents.doors.push_back(zelda3::Room::Door::FromRomBytes(0x61, 2));
  theirs.collision.has_data = mine.collision.has_data = true;
  theirs.collision.tiles[9] = mine.collision.tiles[9] = 0xFE;

  const auto status = CompareDungeonRooms(&base, theirs, mine);
  EXPECT_EQ(status.at(Part::kObjects), State::kTheirs);
  EXPECT_EQ(status.at(Part::kSprites), State::kMine);
  EXPECT_EQ(status.at(Part::kSettings), State::kMine);
  EXPECT_EQ(status.at(Part::kDestinations), State::kTheirs);
  EXPECT_EQ(status.at(Part::kDoors), State::kConflict);
  EXPECT_EQ(status.at(Part::kCollision), State::kBroughtIn);
  EXPECT_EQ(status.at(Part::kItems), State::kSame);

  // A conflict is never resolved without a choice.
  const auto undecided = MergeDungeonRoom(status, theirs, mine);
  ASSERT_EQ(undecided.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(undecided.status().message().find("Doors"), std::string::npos);

  const auto merged = MergeDungeonRoom(
      status, theirs, mine, Choose(Part::kDoors, BringInPartChoice::kMine));
  ASSERT_TRUE(merged.ok()) << merged.status();
  EXPECT_EQ(merged->domains, kTransferObjects | kTransferMetadata);
  EXPECT_EQ(merged->document.contents.objects[0].x_, 20);
  EXPECT_EQ(merged->document.contents.sprites[0].x, 9);
  EXPECT_EQ(merged->document.metadata.palette, 7);
  EXPECT_EQ(merged->document.metadata.staircase_rooms[2], 0x44);
  EXPECT_EQ(merged->document.contents.doors.size(), 2u);

  const auto after = CompareDungeonRooms(&base, theirs, merged->document);
  EXPECT_EQ(after.at(Part::kObjects), State::kBroughtIn);
  EXPECT_EQ(after.at(Part::kDoors), State::kConflict);
}

TEST(DungeonRoomMergeTest, RejectedPartKeepsMine) {
  const auto base = Base();
  auto theirs = base;
  theirs.contents.objects.clear();
  theirs.contents.sprites.clear();
  const auto status = CompareDungeonRooms(&base, theirs, base);
  const auto merged = MergeDungeonRoom(
      status, theirs, base, Choose(Part::kObjects, BringInPartChoice::kMine));
  ASSERT_TRUE(merged.ok()) << merged.status();
  EXPECT_EQ(merged->domains, kTransferSprites);
  EXPECT_EQ(merged->document.contents.objects.size(), 1u);
  EXPECT_TRUE(merged->document.contents.sprites.empty());
}

TEST(DungeonRoomMergeTest, UnknownBaseMakesEveryDifferenceAChoice) {
  const auto mine = Base();
  auto theirs = mine;
  theirs.contents.items = {{0x0408, 0xFE}};
  const auto status = CompareDungeonRooms(nullptr, theirs, mine);
  EXPECT_EQ(status.at(Part::kItems), State::kConflict);
  EXPECT_EQ(status.at(Part::kObjects), State::kSame);
  EXPECT_FALSE(MergeDungeonRoom(status, theirs, mine).ok());
}

TEST(DungeonRoomMergeTest, BlockTableOrderIsNotAChange) {
  auto base = Base();
  zelda3::RoomObject block(0xE00, 4, 6, 0, 0);
  block.set_options(zelda3::ObjectOption::Block);
  block.set_block_load_order(17);
  base.contents.objects.push_back(block);
  auto theirs = base;
  theirs.contents.objects[1].set_block_load_order(40);
  const auto status = CompareDungeonRooms(&base, theirs, base);
  EXPECT_FALSE(status.pending());
}

TEST(DungeonRoomMergeTest, OnlySavedDrawOrderIsAChange) {
  zelda3::RoomObject torch(0x150, 20, 20, 0, 1);
  torch.set_options(zelda3::ObjectOption::Torch);
  const zelda3::RoomObject added(0x07, 5, 5, 0, 0);
  const zelda3::RoomObject upper(0x07, 9, 5, 0, 1);
  auto edited = Base();
  // Added after the torch and the upper list; a reload puts it before both.
  edited.contents.objects.insert(edited.contents.objects.end(),
                                 {torch, upper, added});
  auto reloaded = Base();
  reloaded.contents.objects.insert(reloaded.contents.objects.end(),
                                   {added, upper, torch});
  EXPECT_TRUE(SameDungeonRoomObjects(edited, reloaded));

  // Inside one list the later object draws on top, so order still counts.
  auto restacked = reloaded;
  std::swap(restacked.contents.objects[0], restacked.contents.objects[1]);
  EXPECT_FALSE(SameDungeonRoomObjects(reloaded, restacked));
}

TEST(DungeonRoomMergeTest, DescribesChangesForHoverHelp) {
  const auto base = Base();
  auto theirs = base;
  theirs.contents.sprites.clear();
  theirs.metadata.palette = 5;
  EXPECT_EQ(DescribeDungeonRoomPartChange(Part::kSprites, base, theirs),
            "1 -> 0 sprites");
  EXPECT_EQ(DescribeDungeonRoomPartChange(Part::kSettings, base, theirs),
            "palette 03 -> 05");
  EXPECT_EQ(DescribeDungeonRoomPartChange(Part::kDoors, base, theirs),
            "no change");
}

}  // namespace
}  // namespace yaze::editor
