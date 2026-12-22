#include "app/editor/dungeon/dungeon_room_ownership.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "app/editor/dungeon/workspace/room_ownership_menu.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor::room_ownership {
namespace {

using Strings = std::vector<std::string>;

class RoomOwnershipTest : public ::testing::Test {
 protected:
  void AddDoor(int room, zelda3::DoorDirection direction, int along) {
    auto& facts = rooms_[room];
    facts.room_id = room;
    zelda3::RoomLinkFacts::Door door;
    door.direction = static_cast<int>(direction);
    door.along = along;
    door.outer = true;
    facts.doors.push_back(door);
  }
  zelda3::RoomLinkFactsLookup Lookup() {
    return [this](int id) -> const zelda3::RoomLinkFacts* {
      if (id < 0 || id >= zelda3::kNumberOfRooms)
        return nullptr;
      auto& facts = rooms_[id];
      facts.room_id = id;
      return &facts;
    };
  }
  void UseDungeons() {
    const auto base =
        std::filesystem::temp_directory_path() /
        ("yaze_room_ownership_" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto planning = base / "Docs" / "Dev" / "Planning";
    std::filesystem::create_directories(planning);
    std::ofstream(planning / "dungeons.json", std::ios::binary)
        << R"json({"dungeons": [
      {"id": "D1", "name": "Grotto", "vanilla_name": "", "rooms": [
        {"id": "0x24", "name": "Hall", "grid_row": 2, "grid_col": 4}],
       "stairs": [], "holewarps": [], "doors": []},
      {"id": "D2", "name": "Castle", "vanilla_name": "", "rooms": [
        {"id": "0x25", "name": "Gate", "grid_row": 2, "grid_col": 5}],
       "stairs": [], "holewarps": [], "doors": []}]})json";
    const auto status =
        project_.hack_manifest.LoadProjectRegistry(base.string());
    std::filesystem::remove_all(base);
    ASSERT_TRUE(status.ok()) << status;
    ASSERT_TRUE(project_.hack_manifest.HasProjectRegistry());
    project_.name = "Ownership";  // Labels read opened projects only.
    project_.filepath = "ownership.yaze";
    ASSERT_TRUE(project_.project_opened());
  }
  std::map<int, zelda3::RoomLinkFacts> rooms_;
  project::YazeProject project_;
};

TEST_F(RoomOwnershipTest, SwapNamesDoorsThatLoseTheirMatch) {
  AddDoor(0x24, zelda3::DoorDirection::East, 24);
  AddDoor(0x25, zelda3::DoorDirection::West, 24);
  // $024's door still faces $025, which now holds the empty room.
  EXPECT_EQ(DoorsLeftUnmatched(0x25, 0x80, Lookup(), 0x128),
            (Strings{"$024 east", "$080 west"}));
  // Rooms with no matched doors lose nothing.
  EXPECT_TRUE(DoorsLeftUnmatched(0x60, 0x80, Lookup(), 0x128).empty());
}

TEST_F(RoomOwnershipTest, SwapKeepsDoorsThatFindAnotherMatch) {
  AddDoor(0x24, zelda3::DoorDirection::East, 24);
  AddDoor(0x25, zelda3::DoorDirection::West, 24);
  AddDoor(0x44, zelda3::DoorDirection::East, 24);
  AddDoor(0x45, zelda3::DoorDirection::West, 24);
  EXPECT_TRUE(DoorsLeftUnmatched(0x25, 0x45, Lookup(), 0x128).empty());
}

TEST_F(RoomOwnershipTest, NamesRoomsReachedInOtherDungeons) {
  ASSERT_NO_FATAL_FAILURE(UseDungeons());
  AddDoor(0x24, zelda3::DoorDirection::East, 24);
  AddDoor(0x25, zelda3::DoorDirection::West, 24);
  const auto crossing =
      LinksAcrossDungeons(0x24, "D1", &project_, Lookup(), 0x128);
  ASSERT_EQ(crossing.size(), 1u);
  EXPECT_NE(crossing[0].find("$025"), std::string::npos);
  EXPECT_NE(crossing[0].find("Castle"), std::string::npos);
  EXPECT_TRUE(
      LinksAcrossDungeons(0x24, "D2", &project_, Lookup(), 0x128).empty());
}

TEST_F(RoomOwnershipTest, LongListsAreCutShort) {
  EXPECT_EQ(JoinLimited({"a", "b"}), "a, b");
  EXPECT_EQ(JoinLimited({"a", "b", "c", "d", "e", "f"}), "a, b, c, d, +2 more");
}

TEST_F(RoomOwnershipTest, MenuChecksTheOwnerAndSendsTheChoice) {
  RoomOwnershipMenu menu;
  std::string chosen = "unset";
  menu.SetCallback([&](int room, const std::string& id, const auto& create) {
    EXPECT_EQ(room, 0x24);
    EXPECT_FALSE(create.has_value());
    chosen = id;
    return absl::OkStatus();
  });
  std::vector<gui::MenuItemSpec> items;
  menu.Append(&project_, 0x24, items);
  EXPECT_TRUE(items.empty()) << "A project without a list has nothing to pick";
  ASSERT_NO_FATAL_FAILURE(UseDungeons());
  menu.Append(&project_, 0x24, items);
  ASSERT_EQ(items.size(), 1u);
  auto& choices = items[0].subitems;
  ASSERT_EQ(choices.size(), 4u);  // Two dungeons, none, new.
  EXPECT_TRUE(choices[0].checked_condition());
  EXPECT_FALSE(choices[0].enabled_condition());
  EXPECT_FALSE(choices[1].checked_condition());
  choices[1].callback();
  EXPECT_EQ(chosen, "D2");
  choices[2].callback();
  EXPECT_EQ(chosen, "");
}

}  // namespace
}  // namespace yaze::editor::room_ownership
