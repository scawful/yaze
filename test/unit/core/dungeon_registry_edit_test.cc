#include "core/dungeon_registry_edit.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "absl/strings/match.h"
#include "gtest/gtest.h"
#include "util/json.h"

#if defined(YAZE_WITH_JSON)

namespace yaze::core {
namespace {

using OrderedJson = nlohmann::ordered_json;

// Two small dungeons with the fields other tools own (_meta, features,
// crystal_bit, a custom key) that an edit has to carry through untouched.
std::string Fixture() {
  return OrderedJson::parse(R"json({
  "_meta": {"note": "Méta — kept"},
  "dungeons": [
    {"id": "D1", "name": "Mushroom Grotto", "vanilla_name": "Eastern Palace",
     "crystal_bit": "0x01",
     "rooms": [
       {"id": "0x09", "name": "Mushroom Grotto — Lobby", "grid_row": 0,
        "grid_col": 9, "type": "entrance", "palette": 1, "blockset": 2,
        "spriteset": 3, "tag1": 4, "tag2": 5, "floor": "1F"},
       {"id": "0x0A", "name": "Mushroom Grotto — Hall", "grid_row": 0,
        "grid_col": 10, "type": "normal", "palette": 1, "blockset": 2,
        "spriteset": 3, "tag1": 0, "tag2": 0, "designer": "keep me"},
       {"id": "0x4A", "name": "Mushroom Grotto — Cellar", "grid_row": 4,
        "grid_col": 10, "type": "normal", "palette": 1, "blockset": 2,
        "spriteset": 3, "tag1": 0, "tag2": 0}],
     "stairs": [{"from": "0x0A", "to": "0x4A", "label": "Hall to Cellar"}],
     "holewarps": [],
     "doors": [{"from": "0x09", "to": "0x0A", "direction": "east"}],
     "features": {"custom": {"rooms": ["0x0A"]}},
     "overworld_entrances": [
       {"entrance_id": "0x08", "room_id": "0x0A", "overworld_area": "0x10"}],
     "spatial_clusters": [{"name": "West", "rooms": ["0x09", "0x0A"]}]},
    {"id": "JABU", "name": "Jabu-Jabu", "vanilla_name": "",
     "crystal_bit": null,
     "rooms": [
       {"id": "0x130", "name": "Inside Lord Jabu — Mouth", "grid_row": 19,
        "grid_col": 0, "type": "entrance", "palette": 6, "blockset": 7,
        "spriteset": 8, "tag1": 0, "tag2": 0}],
     "stairs": [], "holewarps": [], "doors": [], "features": {},
     "overworld_entrances": []}]
})json")
             .dump(2) +
         "\n";
}

OrderedJson Room(const std::string& text, size_t dungeon, size_t room) {
  return OrderedJson::parse(text)["dungeons"][dungeon]["rooms"][room];
}

DungeonRegistryEdit Assign(const std::string& text, int room,
                           std::string_view dungeon,
                           DungeonRegistryRoomFacts facts = {}) {
  auto edit = PlanDungeonRoomAssignment(text, room, dungeon, facts);
  EXPECT_TRUE(edit.ok()) << edit.status();
  return edit.ok() ? *edit : DungeonRegistryEdit{};
}

TEST(DungeonRegistryEditTest, MoveCarriesTheRoomAndKeepsEverythingElse) {
  const auto edit = Assign(Fixture(), 0x0A, "JABU");
  EXPECT_EQ(edit.from_dungeon, "Mushroom Grotto");
  EXPECT_EQ(edit.to_dungeon, "Jabu-Jabu");
  const auto root = OrderedJson::parse(edit.after);
  EXPECT_EQ(root["_meta"], OrderedJson::parse(Fixture())["_meta"]);
  EXPECT_EQ(root["dungeons"][0]["crystal_bit"], "0x01");
  EXPECT_EQ(root["dungeons"][0]["features"],
            OrderedJson::parse(Fixture())["dungeons"][0]["features"]);
  EXPECT_EQ(root["dungeons"][0]["rooms"].size(), 2u);
  EXPECT_EQ(root["dungeons"][0]["spatial_clusters"][0]["rooms"],
            OrderedJson::array({"0x09"}));
  // Sorted by number, using the prefix the dungeon's other rooms use.
  const auto moved = Room(edit.after, 1, 0);
  EXPECT_EQ(moved["id"], "0x0A");
  EXPECT_EQ(moved["name"], "Inside Lord Jabu — Hall");
  EXPECT_EQ(moved["designer"], "keep me");
  // The game entrance leads to the room number, so it follows its owner.
  EXPECT_EQ(root["dungeons"][1]["overworld_entrances"].size(), 1u);
  EXPECT_TRUE(absl::StrContains(edit.after, "Méta — kept"));
}

TEST(DungeonRegistryEditTest, SplitLinksWaitUntilBothRoomsShareADungeon) {
  const auto first = Assign(Fixture(), 0x0A, "JABU");
  EXPECT_EQ(first.parked, 2);
  auto root = OrderedJson::parse(first.after);
  EXPECT_TRUE(root["dungeons"][0]["stairs"].empty());
  EXPECT_TRUE(root["dungeons"][0]["doors"].empty());
  EXPECT_EQ(root["_parked"]["links"].size(), 2u);

  const auto second = Assign(first.after, 0x4A, "JABU");
  EXPECT_EQ(second.restored, 1);
  EXPECT_EQ(second.parked, 0);
  root = OrderedJson::parse(second.after);
  EXPECT_EQ(root["dungeons"][1]["stairs"],
            OrderedJson::parse(Fixture())["dungeons"][0]["stairs"]);
  EXPECT_EQ(root["_parked"]["links"].size(), 1u);
}

TEST(DungeonRegistryEditTest, UnassignThenReturnRestoresTheRoomExactly) {
  const auto cleared = Assign(Fixture(), 0x4A, "");
  EXPECT_EQ(cleared.to_dungeon, "");
  EXPECT_EQ(OrderedJson::parse(cleared.after)["_parked"]["rooms"].size(), 1u);
  const auto back = Assign(cleared.after, 0x4A, "D1");
  EXPECT_EQ(back.after, Fixture());
}

TEST(DungeonRegistryEditTest, UnlistedRoomGetsItsHeaderFacts) {
  const auto edit = Assign(Fixture(), 0x127, "JABU",
                           {.name = "",
                            .palette = 9,
                            .blockset = 10,
                            .spriteset = 11,
                            .tag1 = 12,
                            .tag2 = 13});
  EXPECT_EQ(edit.from_dungeon, "");
  const auto room = Room(edit.after, 1, 0);
  EXPECT_EQ(room["id"], "0x127");
  EXPECT_EQ(room["name"], "Inside Lord Jabu — Room $127");
  EXPECT_EQ(room["grid_row"], 0x12);
  EXPECT_EQ(room["grid_col"], 7);
  EXPECT_EQ(room["palette"], 9);
  EXPECT_EQ(room["tag2"], 13);
}

TEST(DungeonRegistryEditTest, SameDungeonChangesNothing) {
  EXPECT_FALSE(Assign(Fixture(), 0x0A, "D1").changed());
  EXPECT_FALSE(Assign(Fixture(), 0x127, "").changed());
}

TEST(DungeonRegistryEditTest, NewDungeonTakesTheRoomAndRejectsDuplicates) {
  const auto edit = PlanDungeonRoomAssignment(Fixture(), 0x4A, "", {},
                                              NewDungeon{" crypt ", "Crypt"});
  ASSERT_TRUE(edit.ok()) << edit.status();
  const auto root = OrderedJson::parse(edit->after);
  ASSERT_EQ(root["dungeons"].size(), 3u);
  EXPECT_EQ(root["dungeons"][2]["id"], "CRYPT");
  EXPECT_EQ(root["dungeons"][2]["rooms"][0]["name"], "Crypt — Cellar");
  for (const auto& bad : {NewDungeon{"d1", "Other"}, NewDungeon{"X", ""},
                          NewDungeon{"A B", "Other"}, NewDungeon{"", "Other"},
                          NewDungeon{"X", "mushroom grotto"}}) {
    EXPECT_FALSE(PlanDungeonRoomAssignment(Fixture(), 0x4A, "", {}, bad).ok());
  }
}

TEST(DungeonRegistryEditTest, SwapMovesNamesAndDungeonsWithTheContents) {
  const auto swap = PlanDungeonRoomSwap(Fixture(), 0x0A, 0x130);
  ASSERT_TRUE(swap.ok()) << swap.status();
  const auto root = OrderedJson::parse(swap->after);
  const auto hall = Room(swap->after, 0, 2);
  EXPECT_EQ(hall["id"], "0x130");
  EXPECT_EQ(hall["name"], "Mushroom Grotto — Hall");
  EXPECT_EQ(hall["grid_row"], 0x13);
  EXPECT_EQ(hall["grid_col"], 0);
  EXPECT_EQ(Room(swap->after, 1, 0)["id"], "0x0A");
  // Outgoing stairs travel with the contents; doors stay with the number.
  EXPECT_EQ(root["dungeons"][0]["stairs"][0]["from"], "0x130");
  EXPECT_TRUE(root["dungeons"][0]["doors"].empty());
  EXPECT_EQ(root["dungeons"][0]["spatial_clusters"][0]["rooms"],
            OrderedJson::array({"0x09", "0x130"}));
}

TEST(DungeonRegistryEditTest, SwapTwiceIsTheOriginal) {
  for (const auto& [a, b] : {std::pair{0x0A, 0x130}, std::pair{0x0A, 0x4A},
                             std::pair{0x0A, 0x127}, std::pair{0x09, 0x0A}}) {
    const auto once = PlanDungeonRoomSwap(Fixture(), a, b);
    ASSERT_TRUE(once.ok()) << once.status();
    EXPECT_TRUE(once->changed());
    const auto twice = PlanDungeonRoomSwap(once->after, a, b);
    ASSERT_TRUE(twice.ok()) << twice.status();
    EXPECT_EQ(twice->after, Fixture()) << a << " " << b;
  }
}

TEST(DungeonRegistryEditTest, SwapWithAnUnlistedRoomFreesTheOldNumber) {
  const auto swap = PlanDungeonRoomSwap(Fixture(), 0x4A, 0x127);
  ASSERT_TRUE(swap.ok()) << swap.status();
  EXPECT_EQ(Room(swap->after, 0, 2)["id"], "0x127");
  EXPECT_FALSE(absl::StrContains(swap->after, "\"id\": \"0x4A\""));
  const auto neither = PlanDungeonRoomSwap(Fixture(), 0x127, 0x12D);
  ASSERT_TRUE(neither.ok());
  EXPECT_FALSE(neither->changed());
}

TEST(DungeonRegistryEditTest, RefusesAListItCannotTrust) {
  EXPECT_FALSE(PlanDungeonRoomAssignment("{", 1, "D1", {}).ok());
  EXPECT_FALSE(PlanDungeonRoomAssignment("{}", 1, "D1", {}).ok());
  EXPECT_FALSE(
      PlanDungeonRoomAssignment(
          R"({"dungeons":[{"id":"A","rooms":[{"id":"0x01"},{"id":"0x01"}]}]})",
          2, "A", {})
          .ok());
  EXPECT_FALSE(PlanDungeonRoomAssignment(Fixture(), 0x4A, "NOPE", {}).ok());
  EXPECT_FALSE(PlanDungeonRoomAssignment(Fixture(), -1, "D1", {}).ok());
}

TEST(DungeonRegistryEditTest, ListsFeaturesThatNameARoom) {
  EXPECT_EQ(DungeonFeaturesNamingRoom(Fixture(), 0x0A),
            std::vector<std::string>{"D1 custom"});
  EXPECT_TRUE(DungeonFeaturesNamingRoom(Fixture(), 0x09).empty());
  EXPECT_TRUE(DungeonFeaturesNamingRoom("not json", 0x0A).empty());
}

TEST(DungeonRegistryEditTest, PublishRefusesAFileThatChanged) {
  const auto dir =
      std::filesystem::temp_directory_path() /
      ("yaze_dungeon_registry_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  const auto path = dir / "dungeons.json";
  std::ofstream(path, std::ios::binary) << "one";
  EXPECT_FALSE(PublishDungeonRegistry(path, "stale", "two").ok());
  EXPECT_EQ(*ReadDungeonRegistry(path), "one");
  EXPECT_TRUE(PublishDungeonRegistry(path, "one", "two").ok());
  EXPECT_EQ(*ReadDungeonRegistry(path), "two");
  EXPECT_FALSE(ReadDungeonRegistry(dir / "missing.json").ok());
  std::filesystem::remove_all(dir);
}

}  // namespace
}  // namespace yaze::core

#endif
