// z3ed dungeon-graph / dungeon-discover / dungeon-room-graph / entrance-info
// and the room census build their edges from zelda3::CollectRoomLinks.
// Review findings (PR #261): the graph commands disagreed with the census on
// ZScream entrance tables, header byte 0, out-of-range room IDs, teleport
// doors and the column-15 neighbor wrap.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/cleanup/cleanup.h"
#include "cli/handlers/game/dungeon_census_commands.h"
#include "cli/handlers/game/dungeon_commands.h"
#include "cli/handlers/game/dungeon_graph_commands.h"
#include "cli/handlers/game/dungeon_group_commands.h"
#include "cli/service/resources/resource_context_builder.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "test_utils/expanded_entrance_fixture.h"
#include "unique_temp_path.h"
#include "unit/zelda3/dungeon/room_census_test_rom.h"
#include "zelda3/dungeon/dungeon_design_audit.h"
#include "zelda3/dungeon/dungeon_path_audit.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room_census.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/resource_labels.h"

namespace yaze::cli {
namespace {

using zelda3::test::SetTestRoom;
using zelda3::test::TestDoorBytes;
using zelda3::test::TestObjectBytes;
using zelda3::test::TestRoomStream;

constexpr int kNorth = 0;
constexpr int kSouth = 1;
constexpr int kWest = 2;
constexpr int kEast = 3;
constexpr int kStreamPc = zelda3::test::kTestObjectDataPc + 0x400;

std::array<uint8_t, 14> Header(uint8_t holewarp,
                               std::array<uint8_t, 4> stairs = {}) {
  std::array<uint8_t, 14> header{};
  header[zelda3::test::kTestHeaderHolewarp] = holewarp;
  for (int i = 0; i < 4; ++i) {
    header[zelda3::test::kTestHeaderStair1 + i] = stairs[i];
  }
  return header;
}

// The census test ROM plus:
// - ZScream's entrance hook ($02:D99F JSL $0FF008) and bank $0F tables:
//   entrance 0x05 -> 0x020, 0x06 -> 0x02F, 0x07 -> 0x119. The vanilla table
//   says 0x021 for entrance 0x05.
// - 0x020: teleport doors (type 0x46) east (stair4 = 0x33) and west (stair3
//   = 0x34), and a type 0x46 door on the north wall, which is a plain door.
// - 0x02F (column 15) east door; 0x030 (next row, column 0) west door.
// - 0x006: warp tile, holewarp byte 0x00 -> 0x000.
// - 0x119: warp tile, holewarp byte 0xFF (0x1FF, not a room), stair1 byte
//   0x1D with no stair object.
std::vector<uint8_t> BuildGraphTestRom() {
  auto data = zelda3::test::BuildRoomCensusTestRom();
  yaze::test::InstallExpandedEntranceLoader(data);
  auto expanded = [&](int entrance, uint16_t room, uint8_t dungeon) {
    data[0x078000 + entrance * 2] = room & 0xFF;
    data[0x078000 + entrance * 2 + 1] = room >> 8;
    data[0x079800 + entrance] = dungeon;
  };
  expanded(0x05, 0x020, 0x04);
  expanded(0x06, 0x02F, 0x04);
  expanded(0x07, 0x119, 0xFF);
  data[zelda3::kEntranceRoom + 0x05 * 2] = 0x21;  // vanilla table: 0x021

  int pc = kStreamPc;
  uint16_t header = 0x9100;
  auto room = [&](int id, const std::vector<uint8_t>& stream,
                  const std::array<uint8_t, 14>& bytes) {
    SetTestRoom(data, id, pc, stream, header, bytes);
    pc += 0x40;
    header += 0x10;
  };
  room(0x020,
       TestRoomStream(
           {}, {TestDoorBytes(6, kEast, 0x46), TestDoorBytes(0, kWest, 0x46),
                TestDoorBytes(0, kNorth, 0x46)}),
       Header(0, {0, 0, 0x34, 0x33}));
  room(0x02F, TestRoomStream({}, {TestDoorBytes(6, kEast, 0x00)}), Header(0));
  room(0x030, TestRoomStream({}, {TestDoorBytes(0, kWest, 0x00)}), Header(0));
  room(0x006, TestRoomStream({TestObjectBytes(0xFCA, 10, 10)}), Header(0x00));
  room(0x119, TestRoomStream({TestObjectBytes(0xFCA, 10, 10)}),
       Header(0xFF, {0x1D, 0, 0, 0}));
  return data;
}

class DungeonGraphLinksTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(rom_.LoadFromData(BuildGraphTestRom()).ok());
  }

  nlohmann::json Run(resources::CommandHandler& handler,
                     const std::vector<std::string>& args, const char* root) {
    std::string output;
    std::vector<std::string> all = args;
    all.push_back("--format=json");
    const auto status = handler.Run(all, &rom_, &output);
    EXPECT_TRUE(status.ok()) << status;
    if (!status.ok()) {
      return nlohmann::json::object();
    }
    return nlohmann::json::parse(output).at(root);
  }

  Rom rom_;
};

TEST_F(DungeonGraphLinksTest, ActiveCardinalDoorFollowsTheSelectedWallHalf) {
  auto data = BuildGraphTestRom();
  // A relocated west hook in bank $1E. Only the upper exit of $38 changes.
  auto write = [&](int pc, std::initializer_list<uint8_t> bytes) {
    std::copy(bytes.begin(), bytes.end(), data.begin() + pc);
  };
  write(0x1371f, {0xa9, 0x01, 0x22, 0x00, 0xb0, 0x1e});
  write(0xf3000, {0x08, 0x8b, 0x4b, 0xab});
  constexpr int scan = 0xf3010;
  write(scan, {0xbd, 0x00, 0xa0, 0xc9, 0xff, 0xff, 0xf0});
  write(scan + 12, {0xbd, 0x02, 0xa0});
  write(scan + 29, {0x69, 0x07, 0x00, 0xaa});
  write(scan + 42, {0xbd, 0x03, 0xa0});
  write(0xf2000, {0x38, 0, 1, 0x54, 0, 0, 0, 0xff, 0xff});
  SetTestRoom(data, 0x38, kStreamPc + 0x800,
              TestRoomStream(
                  {}, {TestDoorBytes(0, kWest, 0x16),
                       TestDoorBytes(0, kWest, 0), TestDoorBytes(2, kWest, 0)}),
              0x9400, Header(0));
  SetTestRoom(data, 0x54, kStreamPc + 0x880,
              TestRoomStream({}, {TestDoorBytes(6, kEast, 0)}), 0x9420,
              Header(0));
  Rom test_rom;
  ASSERT_TRUE(test_rom.LoadFromData(data).ok());
  zelda3::RoomLinkFactsCache cache(&test_rom);
  auto facts = cache.Get(0x38);
  ASSERT_NE(facts, nullptr);
  ASSERT_EQ(facts->doors.size(), 2u);
  EXPECT_EQ(facts->doors[0].source_index, 1);
  ASSERT_TRUE(facts->doors[0].cardinal.has_value());
  EXPECT_EQ(facts->doors[0].cardinal->destination, 0x54);
  EXPECT_FALSE(facts->doors[1].cardinal.has_value());
  bool found = false;
  for (const auto& edge : zelda3::CollectRoomLinks(0x38, cache.AsLookup(), {},
                                                   cache.room_count())) {
    if (edge.kind == zelda3::RoomReferenceKind::kDoor && edge.door == 0) {
      EXPECT_EQ(edge.to, 0x54);
      EXPECT_TRUE(edge.strong);
      found = true;
    }
  }
  EXPECT_TRUE(found);

  // Both audits must follow the same wall half as the graph, even with a
  // layer marker ahead of a doorway in the stream.
  auto audit_targets = [](Rom& rom) {
    std::vector<int> targets;
    const auto audit = zelda3::AuditDungeonPathsFromRom(&rom, {0x38});
    for (const auto& room : audit.rooms)
      for (const auto& portal : room.portals)
        if (portal.kind == "door")
          targets.push_back(portal.target_room_id);
    return targets;
  };
  EXPECT_EQ(audit_targets(test_rom), (std::vector<int>{0x54, 0x37}));
  const auto input = zelda3::LoadDungeonDesignRoomInput(&test_rom, 0x38);
  ASSERT_TRUE(input.ok()) << input.status();
  const auto context = zelda3::DungeonDesignContextRooms(*input, 0x128);
  EXPECT_TRUE(context.contains(0x54));
  EXPECT_TRUE(context.contains(0x37));

  // Both halves match the wildcard, but $149 is still empty in Bank $22.
  write(0xf2000, {0x38, 0, 0x81, 0x49, 1, 0, 0, 0xff, 0xff});
  Rom unstaged;
  ASSERT_TRUE(unstaged.LoadFromData(data).ok());
  zelda3::RoomLinkFactsCache second(&unstaged);
  auto fallback = second.Get(0x38);
  EXPECT_EQ(audit_targets(unstaged), (std::vector<int>{0x37, 0x37}));
  ASSERT_NE(fallback, nullptr);
  ASSERT_EQ(fallback->doors.size(), 2u);
  for (const auto& door : fallback->doors) {
    ASSERT_TRUE(door.cardinal.has_value());
    EXPECT_EQ(door.cardinal->method,
              zelda3::DungeonTransitionMethod::kOosrCardinalUnstaged);
    EXPECT_EQ(door.cardinal->destination, 0x37);
  }
}

TEST_F(DungeonGraphLinksTest, ApproachRequiresTheSelectedWaterObjects) {
  handlers::DungeonDiscoverCommandHandler discover;
  const std::vector<std::string> request{"--room=0x28", "--approach",
                                         "--water-state=00"};
  std::string output;
  // An editable ROM cannot answer a runtime question.
  EXPECT_FALSE(discover.Run(request, &rom_, &output).ok());

  auto data = BuildGraphTestRom();
  data.resize(0x400000);
  auto write = [&](int pc, const std::vector<uint8_t>& bytes) {
    std::copy(bytes.begin(), bytes.end(), data.begin() + pc);
  };
  // Four branches, relocated fallback table ($0E:8000), test streams in
  // bank $58 and a relocated one-row plug table in bank $62.
  write(0x8745,
        {0x22, 0, 0x80, 0x50, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA});
  write(0x280000, {0xAF, 0xA0, 0,    0x7E, 0xC9, 0x25, 0,    0xF0,
                   0x1C, 0xC9, 0x26, 0,    0xF0, 0x3F, 0xC9, 0x37,
                   0,    0xF0, 0x5E, 0xC9, 0x36, 0,    0xF0, 0x75});
  const std::vector<uint8_t> native{0xBF, 1,    0x80, 0x0E, 0x85, 0xB8, 0xBF,
                                    0,    0x80, 0x0E, 0x85, 0xB7, 0x6B};
  write(0x280018, native);
  write(0x280025,
        {0xE2, 0x20, 0x64, 0xAD, 0xAF, 0x11, 0xF4, 0x7E, 0x29, 4, 0xF0, 13});
  write(0x28003E, {0x64, 0xAD});
  write(0x28004D, {0xE2, 0x20, 0xAF, 0x11, 0xF4, 0x7E, 0x29, 4, 0xF0, 13});
  write(0x280071, {0xE2, 0x20, 0xAF, 0x11, 0xF4, 0x7E, 0x29, 0x10, 0xD0, 13});
  write(0x280088, {0xC2, 0x20, 0x4C, 0x18, 0x80, 0x5C, 9, 0x80, 0x62});
  write(0x310000,
        {0x36, 0,    0x20, 0x20, 0,    0x85, 0x58, 0xFF, 0xFF, 0xDA, 0x5A, 0xA2,
         0,    0,    0xBF, 0,    0x80, 0x62, 0xC9, 0xFF, 0xFF, 0xF0, 0x36, 0xCF,
         0xA0, 0,    0x7E, 0xD0, 0x16, 0xE2, 0x20, 0xBF, 3,    0x80, 0x62, 0x48,
         0xAF, 0x11, 0xF4, 0x7E, 0x3F, 2,    0x80, 0x62, 0xC3, 1,    0xF0, 0x0B,
         0x68, 0xC2, 0x20, 0x8A, 0x18, 0x69, 7,    0,    0xAA, 0x80, 0xD3, 0x68,
         0xC2, 0x20, 0xBF, 4,    0x80, 0x62, 0x85, 0xB7, 0xBF, 5,    0x80, 0x62,
         0x85, 0xB8, 0x7A, 0xFA, 0x6B, 0x7A, 0xFA});
  write(0x31004F, native);
  uint8_t page = 0x80;
  for (int pc : {0x280031, 0x280040, 0x280057, 0x280064, 0x28007B}) {
    write(pc, {0xC2, 0x20, 0xA9, page, 0x58, 0x85, 0xB8, 0xA9, 0, page, 0x85,
               0xB7, 0x6B});
    ++page;
  }
  for (int i = 0; i < 6; ++i)
    write(0x2C0000 + 256 * i, TestRoomStream({}));
  // Only low water has the stair out of $25. No default or high-water
  // path is allowed to inherit it.
  write(0x2C0100, TestRoomStream({TestObjectBytes(0x139, 8, 12)}));
  SetTestRoom(data, 0x25, 0x60600, TestRoomStream({}), 0x9300,
              Header(0, {0x28, 0, 0, 0}));
  ASSERT_TRUE(rom_.LoadFromData(data).ok());
  auto unbound = Run(discover, {"--room=0x28", "--approach"}, "approach");
  EXPECT_EQ(unbound.at("unresolved_rooms").size(), 4);
  auto low = Run(discover, request, "approach");
  auto high = Run(discover, {"--room=0x28", "--approach", "--water-state=34"},
                  "approach");
  ASSERT_TRUE(low.contains("water_rooms"));
  ASSERT_TRUE(high.contains("water_rooms"));
  EXPECT_TRUE(low.at("unresolved_rooms").empty());
  EXPECT_EQ(low.at("water_rooms").at(2).at("state"), "full");
  EXPECT_EQ(high.at("water_rooms").at(2).at("state"), "drained");
  EXPECT_EQ(low.at("water_rooms").at(3).at("state"), "closed");
  EXPECT_EQ(high.at("water_rooms").at(3).at("state"), "open");
  auto from_dam = [](const auto& result) {
    for (const auto& edge : result.at("toward_target"))
      if (edge.at("from") == "0x025" && edge.at("to") == "0x028")
        return true;
    return false;
  };
  EXPECT_FALSE(from_dam(unbound));
  EXPECT_TRUE(from_dam(low));
  EXPECT_FALSE(from_dam(high));
  EXPECT_EQ(rom_.vector(), data);
  EXPECT_FALSE(discover
                   .Run({"--room=0x28", "--approach", "--water-state=100"},
                        &rom_, &output)
                   .ok());
  EXPECT_FALSE(
      discover.Run({"--room=0x28", "--water-state=04"}, &rom_, &output).ok());
  data[0x310002] = 0x04;
  ASSERT_TRUE(rom_.LoadFromData(data).ok());
  EXPECT_FALSE(discover.Run(request, &rom_, &output).ok());
}

TEST_F(DungeonGraphLinksTest, ApproachIdentifiesTheCorrectDoorOnASharedWall) {
  auto data = BuildGraphTestRom();
  SetTestRoom(data, 0x053, kStreamPc + 0x1000,
              TestRoomStream({}, {TestDoorBytes(0, kNorth, 0x00),
                                  TestDoorBytes(2, kNorth, 0x00)}),
              0x9600, Header(0));
  SetTestRoom(data, 0x043, kStreamPc + 0x1040,
              TestRoomStream({}, {TestDoorBytes(8, kSouth, 0x00)}), 0x9610,
              Header(0));
  ASSERT_TRUE(rom_.LoadFromData(data).ok());
  handlers::DungeonDiscoverCommandHandler discover;
  auto result =
      Run(discover, {"--room=0x43", "--approach", "--depth=1"}, "approach");
  for (const auto& edge : result.at("toward_target")) {
    if (edge.at("from") != "0x053")
      continue;
    EXPECT_EQ(edge.at("type"), "door_north");
    EXPECT_EQ(edge.at("door_index"), 1);
    EXPECT_EQ(edge.at("door_side"), "right");
    EXPECT_GT(edge.at("door_tile_x").get<int>(), 32);
    return;
  }
  FAIL() << "Missing north doorway";
}

TEST_F(DungeonGraphLinksTest, ApproachesFollowOnlyActiveIncomingLinks) {
  handlers::DungeonDiscoverCommandHandler discover;
  auto find = [&](std::string room) {
    return Run(discover, {"--room=" + room, "--approach", "--depth=1"},
               "approach");
  };
  // $05 points at $20 in the expanded table. Its east door teleports to $33.
  auto result = find("0x33");
  bool seen = false;
  for (const auto& row : result.at("starts")) {
    if (row.at("room_id") != "0x020")
      continue;
    EXPECT_EQ(row.at("changes"), 1);
    EXPECT_NE(row.at("entrances").dump().find("0x05"), std::string::npos);
    seen = true;
  }
  EXPECT_TRUE(seen);
  for (const auto& edge : result.at("toward_target")) {
    EXPECT_TRUE(edge.at("strong").get<bool>());
    EXPECT_EQ(edge.at("to"), "0x033");
  }
  // A room number crossing a row boundary and an unused stair byte are
  // both bad shortcuts.
  for (auto [target, wrong] :
       {std::pair{"0x30", "0x02F"}, std::pair{"0x11D", "0x119"}}) {
    auto other = find(target);
    for (const auto& row : other.at("starts"))
      EXPECT_NE(row.at("room_id"), wrong);
  }
}

TEST_F(DungeonGraphLinksTest, EntranceTablesMatchTheGame) {
  const auto target = zelda3::ReadDungeonEntranceTarget(rom_, 0x05);
  ASSERT_TRUE(target.has_value());
  EXPECT_TRUE(target->expanded);
  EXPECT_EQ(target->room_id, 0x020);
  EXPECT_EQ(target->dungeon_id, 0x04);

  handlers::EntranceInfoCommandHandler info;
  const auto entrance = Run(info, {"--entrance=0x05"}, "entrance");
  EXPECT_EQ(entrance.at("room_id"), "0x020");
  EXPECT_EQ(entrance.at("dungeon_id"), "0x04");
  EXPECT_EQ(entrance.at("entrance_table"), "zscream_bank_0f");
  EXPECT_EQ(entrance.at("vanilla_table_room_id"), "0x021");
  EXPECT_EQ(entrance.at("other_fields_table"), "zscream_bank_0f");

  handlers::DungeonDiscoverCommandHandler discover;
  EXPECT_EQ(Run(discover, {"--entrance=0x05"}, "discovery").at("start_room"),
            "0x020");
  handlers::DungeonRoomGraphCommandHandler room_graph;
  EXPECT_EQ(Run(room_graph, {"--entrance=0x05"}, "room_graph").at("start_room"),
            "0x020");

  // The census reads the same table.
  auto input = zelda3::CollectRoomCensusInput(&rom_);
  ASSERT_TRUE(input.ok()) << input.status();
  EXPECT_TRUE(input->expanded_entrance_tables);
  bool entrance_5 = false;
  for (const auto& fact : input->entrances) {
    if (fact.entrance_id == 0x05 &&
        fact.kind != zelda3::RoomReferenceKind::kSpawn) {
      entrance_5 = true;
      EXPECT_EQ(fact.room_id, 0x020);
    }
  }
  EXPECT_TRUE(entrance_5);
}

TEST_F(DungeonGraphLinksTest, GraphCommandsUseProjectRoomNames) {
  auto& labels = zelda3::GetResourceLabels();
  const auto previous = labels.SnapshotState();
  absl::Cleanup restore = [&] {
    labels.RestoreState(previous);
  };
  zelda3::ResourceLabelProvider::ProjectLabels project_labels = {
      {"room", {{"32", "Oracle Project Room"}}}};
  labels.SetHackManifest(nullptr);
  labels.SetProjectLabels(&project_labels);

  auto expect_name = [](const nlohmann::json& rooms) {
    for (const auto& room : rooms) {
      if (room.at("room_id") == "0x020") {
        EXPECT_EQ(room.at("name"), "Oracle Project Room");
        return;
      }
    }
    FAIL() << "Expected room 0x020 in graph";
  };

  handlers::DungeonGraphCommandHandler graph;
  expect_name(Run(graph, {"--room=0x20"}, "dungeon_graph").at("nodes"));
  handlers::DungeonDiscoverCommandHandler discover;
  expect_name(
      Run(discover, {"--entrance=0x05"}, "discovery").at("discovered_rooms"));
  handlers::DungeonRoomGraphCommandHandler room_graph;
  expect_name(Run(room_graph, {"--entrance=0x05"}, "room_graph").at("rooms"));

  handlers::DungeonDescribeRoomCommandHandler describe;
  std::string described;
  ASSERT_TRUE(
      describe.Run({"--room=0x20", "--format=json"}, &rom_, &described).ok());
  const auto description = nlohmann::json::parse(described);
  EXPECT_EQ(description.at("name"), "Oracle Project Room");
  EXPECT_EQ(description.at("room_name"), "Oracle Project Room");
}

TEST_F(DungeonGraphLinksTest, ResourceExportsResolveProjectRoomOverrides) {
  auto& labels = zelda3::GetResourceLabels();
  const auto previous = labels.SnapshotState();
  absl::Cleanup restore = [&] {
    labels.RestoreState(previous);
  };
  zelda3::ResourceLabelProvider::ProjectLabels project_labels = {
      {"room", {{"116", "Old Room"}, {"0x75", "Power Key Chamber"}}},
      {"room_override", {{"116", "Oracle \"Power\" Room"}}}};
  labels.SetHackManifest(nullptr);
  labels.SetProjectLabels(&project_labels);
  ASSERT_FALSE(rom_.resource_label()->labels_loaded_);

  ResourceContextBuilder builder(&rom_);
  const auto rooms = builder.GetLabels("room");
  ASSERT_TRUE(rooms.ok()) << rooms.status();
  EXPECT_EQ(rooms->at("116"), "Oracle \"Power\" Room");
  EXPECT_EQ(rooms->at("0x75"), "Power Key Chamber");
  const auto exported = builder.ExportToJson();
  ASSERT_TRUE(exported.ok()) << exported.status();
  const auto parsed = nlohmann::json::parse(*exported);
  EXPECT_EQ(parsed.at("room").at("116"), "Oracle \"Power\" Room");
  const auto context = builder.BuildResourceContext();
  ASSERT_TRUE(context.ok()) << context.status();
  EXPECT_NE(context->find("Oracle \"Power\" Room"), std::string::npos);
  EXPECT_FALSE(rom_.resource_label()->labels_loaded_);
}

TEST_F(DungeonGraphLinksTest, EntranceCommandsRejectMalformedAndWrappedIds) {
  handlers::EntranceInfoCommandHandler info;
  handlers::DungeonGetEntranceCommandHandler get;
  std::string output;
  EXPECT_FALSE(get.Run({"--entrance=0x100"}, &rom_, &output).ok());
  rom_.mutable_data()[0x7F00F] ^= 1;
  EXPECT_EQ(info.Run({"--entrance=0x05"}, &rom_, &output).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(get.Run({"--entrance=0x05"}, &rom_, &output).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(zelda3::CollectRoomCensusInput(&rom_).ok());
}

TEST_F(DungeonGraphLinksTest, TeleportDoorsUseStairSlots) {
  zelda3::RoomLinkFactsCache cache(&rom_);
  const auto* facts = cache.Get(0x020);
  ASSERT_NE(facts, nullptr);
  ASSERT_EQ(facts->doors.size(), 3u);
  EXPECT_EQ(facts->doors[0].role, zelda3::RoomDoorRole::kTeleport);  // east
  EXPECT_EQ(facts->doors[1].role, zelda3::RoomDoorRole::kTeleport);  // west
  // Type 0x46 on a north wall gets attribute 0x88, not 0x89: a plain door.
  EXPECT_EQ(facts->doors[2].role, zelda3::RoomDoorRole::kNeighbor);

  handlers::DungeonRoomGraphCommandHandler room_graph;
  const auto graph = Run(room_graph, {"--entrance=0x05"}, "room_graph");
  std::set<std::string> rooms;
  for (const auto& room : graph.at("rooms")) {
    rooms.insert(room.at("room_id"));
  }
  EXPECT_EQ(rooms, (std::set<std::string>{"0x020", "0x033", "0x034"}));
  std::set<std::string> teleports;
  for (const auto& door : graph.at("door_edges")) {
    if (door.at("role") == "teleport") {
      EXPECT_TRUE(door.at("strong"));
      teleports.insert(door.at("type").get<std::string>() + "->" +
                       door.at("to").get<std::string>());
    } else {
      EXPECT_EQ(door.at("type"), "door_north");
      EXPECT_EQ(door.at("to"), "0x010");
      EXPECT_FALSE(door.at("strong"));  // No door back in 0x010.
    }
  }
  EXPECT_EQ(teleports,
            (std::set<std::string>{"door_east->0x033", "door_west->0x034"}));

  handlers::DungeonGraphCommandHandler graph_handler;
  const auto header_graph =
      Run(graph_handler, {"--room=0x020"}, "dungeon_graph");
  int teleport_edges = 0;
  for (const auto& edge : header_graph.at("edges")) {
    if (edge.at("type") == "teleport_door") {
      ++teleport_edges;
      EXPECT_TRUE(edge.at("strong"));
    }
  }
  EXPECT_EQ(teleport_edges, 2);

  // The census sees the same link.
  auto census = zelda3::ComputeRoomCensus(&rom_);
  ASSERT_TRUE(census.ok());
  bool teleport_ref = false;
  for (const auto& ref : census->rooms[0x033].references) {
    teleport_ref |= ref.kind == zelda3::RoomReferenceKind::kTeleportDoor &&
                    ref.from_room == 0x020;
  }
  EXPECT_TRUE(teleport_ref);
}

TEST_F(DungeonGraphLinksTest, ColumnFifteenDoorDoesNotWrap) {
  handlers::DungeonRoomGraphCommandHandler room_graph;
  const auto graph = Run(room_graph, {"--entrance=0x06"}, "room_graph");
  EXPECT_EQ(graph.at("rooms_discovered"), 1);
  ASSERT_EQ(graph.at("door_edges").size(), 1u);
  EXPECT_EQ(graph.at("door_edges").at(0).at("to"), "none");

  auto census = zelda3::ComputeRoomCensus(&rom_);
  ASSERT_TRUE(census.ok());
  for (const auto& ref : census->rooms[0x030].references) {
    EXPECT_NE(ref.from_room, 0x02F) << ref.detail;
  }
}

TEST_F(DungeonGraphLinksTest, HeaderByteZeroIsRoomZeroWhenUsed) {
  handlers::DungeonGraphCommandHandler handler;
  const auto used = Run(handler, {"--room=0x006"}, "dungeon_graph");
  ASSERT_EQ(used.at("edges").size(), 1u);
  EXPECT_EQ(used.at("edges").at(0).at("type"), "holewarp");
  EXPECT_EQ(used.at("edges").at(0).at("to"), "0x000");
  EXPECT_TRUE(used.at("edges").at(0).at("strong"));

  // Default header: byte 0 and nothing uses it.
  const auto unused = Run(handler, {"--room=0x007"}, "dungeon_graph");
  EXPECT_TRUE(unused.at("edges").empty());
}

class DungeonGraphWarpTagTest : public DungeonGraphLinksTest {
 protected:
  void SetUp() override {
    auto data = BuildGraphTestRom();
    data[0x078000 + 0x07 * 2] = 0x04;
    data[0x078000 + 0x07 * 2 + 1] = 0x01;
    auto header = Header(0x24, {0x09, 0x0A, 0x0B, 0x0C});
    header[zelda3::test::kTestHeaderTag1] = 0x3A;
    SetTestRoom(data, 0x104, kStreamPc + 0x200,
                TestRoomStream({TestObjectBytes(0xFCA, 10, 10)}), 0x9150,
                header);
    ASSERT_TRUE(rom_.LoadFromData(data).ok());
    project_ = yaze::test::UniqueTempPath("graph_warp_tag");
    std::filesystem::create_directories(project_ / "Docs/Dev/Planning");
    std::ofstream(project_ / "Docs/Dev/Planning/dungeons.json")
        << R"({"dungeons":[{"id":"D1","name":"Test dungeon",
                              "rooms":[{"id":"0x104"}]}]})";
  }

  void TearDown() override {
    if (!project_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(project_, ec);
    }
  }
  std::filesystem::path project_;
};

TEST_F(DungeonGraphWarpTagTest, ActiveOverrideMatchesCensusAndDiscovery) {
  for (bool enabled : {true, false}) {
    SCOPED_TRACE(enabled);
    {
      std::ofstream file(project_ / "hack_manifest.json");
      ASSERT_TRUE(file.is_open());
      file << nlohmann::json({{"room_tags",
                               {{"tags",
                                 {{{"tag_id", "0x3A"},
                                   {"name", "WarpTag"},
                                   {"enabled", enabled}}}}}}})
                  .dump();
      ASSERT_TRUE(file.good());
    }
    const std::string project = "--project=" + project_.string();
    handlers::DungeonGraphCommandHandler graph_handler;
    const auto graph =
        Run(graph_handler, {"--room=0x104", project}, "dungeon_graph");
    ASSERT_EQ(graph.at("edges").size(), 5u);
    int quadrant_links = 0;
    bool found_raw = false;
    for (const auto& edge : graph.at("edges")) {
      quadrant_links += edge.at("kind") == "warp_tag";
      if (edge.at("to") == "0x124") {
        found_raw = true;
        EXPECT_EQ(edge.at("strong"), !enabled);
        EXPECT_EQ(edge.at("kind"), enabled ? "header_only" : "holewarp");
        if (enabled) {
          EXPECT_NE(edge.at("detail").get<std::string>().find("overridden"),
                    std::string::npos);
        }
      }
    }
    EXPECT_TRUE(found_raw);
    EXPECT_EQ(quadrant_links, enabled ? 4 : 0);

    handlers::DungeonDiscoverCommandHandler discover;
    const auto discovery =
        Run(discover, {"--entrance=0x07", "--depth=1", project}, "discovery");
    EXPECT_EQ(discovery.at("rooms_discovered"), enabled ? 5 : 2);
    bool raw_discovered = false;
    for (const auto& room : discovery.at("discovered_rooms")) {
      raw_discovered |= room.at("room_id") == "0x124";
    }
    EXPECT_EQ(raw_discovered, !enabled);

    handlers::DungeonRoomCensusCommandHandler census_handler;
    std::string output;
    ASSERT_TRUE(
        census_handler
            .Run({"--room=0x124", "--format=json", project}, &rom_, &output)
            .ok());
    auto census = nlohmann::json::parse(output);
    if (!census.contains("rooms")) {
      ASSERT_EQ(census.size(), 1u);
      census = census.begin().value();
    }
    ASSERT_EQ(census.at("rooms").size(), 1u);
    const auto& raw_room = census.at("rooms").at(0);
    EXPECT_EQ(raw_room.at("reached"), !enabled);
    EXPECT_EQ(raw_room.at("status"), enabled ? "free" : "in_use");
  }
}

TEST_F(DungeonGraphLinksTest, OutOfRangeDestinationsAreNotRooms) {
  handlers::DungeonGraphCommandHandler handler;
  const auto graph = Run(handler, {"--room=0x119"}, "dungeon_graph");
  ASSERT_EQ(graph.at("edges").size(), 1u);
  EXPECT_EQ(graph.at("edges").at(0).at("to"), "0x11D");
  EXPECT_FALSE(graph.at("edges").at(0).at("strong"));  // No stair object.
  ASSERT_EQ(graph.at("out_of_range").size(), 1u);
  EXPECT_EQ(graph.at("out_of_range").at(0).at("to"), "0x1FF");
  EXPECT_EQ(graph.at("stats").at("out_of_range_edges"), 1);

  std::string output;
  EXPECT_FALSE(handler.Run({"--room=0x128"}, &rom_, &output).ok());

  // Discovery neither walks into 0x1FF nor follows the unused stair byte.
  handlers::DungeonDiscoverCommandHandler discover;
  const auto discovery = Run(discover, {"--entrance=0x07"}, "discovery");
  EXPECT_EQ(discovery.at("rooms_discovered"), 1);
  EXPECT_EQ(discovery.at("out_of_range").size(), 1u);

  // The census drops it too.
  auto census = zelda3::ComputeRoomCensus(&rom_);
  ASSERT_TRUE(census.ok());
  EXPECT_EQ(static_cast<int>(census->rooms.size()),
            zelda3::kRoomCensusRoomCount);
}

TEST_F(DungeonGraphLinksTest, AllGraphCommandsRejectMalformedLayouts) {
  auto data = rom_.mutable_data();
  std::fill(data + SnesToPc(zelda3::kRoomLayoutPointers[0]),
            data + SnesToPc(zelda3::kRoomLayoutPointers[1]), 0);
  handlers::DungeonGraphCommandHandler graph;
  handlers::DungeonDiscoverCommandHandler discover;
  handlers::DungeonRoomGraphCommandHandler room_graph;
  std::string output;
  EXPECT_TRUE(absl::IsDataLoss(graph.Run({"--room=0x020"}, &rom_, &output)));
  EXPECT_TRUE(
      absl::IsDataLoss(discover.Run({"--entrance=0x05"}, &rom_, &output)));
  EXPECT_TRUE(
      absl::IsDataLoss(room_graph.Run({"--entrance=0x05"}, &rom_, &output)));
}

TEST_F(DungeonGraphLinksTest, IndirectMalformedRoomDoesNotBecomeAWeakLink) {
  auto data = rom_.mutable_data();
  constexpr int stream = zelda3::test::kTestObjectDataPc + 0x2000;
  auto bytes = TestRoomStream({});
  bytes[1] = 1 << 2;  // Room 0x033 uses layout 1, reached by 0x020's teleport.
  SetTestRoom(rom_.mutable_vector(), 0x033, stream, bytes, 0x9800, {});
  std::fill(data + SnesToPc(zelda3::kRoomLayoutPointers[1]),
            data + SnesToPc(zelda3::kRoomLayoutPointers[2]), 0);
  zelda3::RoomLinkFactsCache cache(&rom_);
  ASSERT_NE(cache.Get(0x020), nullptr);
  EXPECT_TRUE(cache.status().ok());
  (void)zelda3::CollectRoomLinks(0x020, cache.AsLookup(), {});
  EXPECT_TRUE(absl::IsDataLoss(cache.status()));
  handlers::DungeonGraphCommandHandler graph;
  handlers::DungeonDiscoverCommandHandler discover;
  handlers::DungeonRoomGraphCommandHandler room_graph;
  std::string output;
  EXPECT_TRUE(absl::IsDataLoss(graph.Run({"--room=0x020"}, &rom_, &output)));
  EXPECT_TRUE(
      absl::IsDataLoss(discover.Run({"--entrance=0x05"}, &rom_, &output)));
  EXPECT_TRUE(
      absl::IsDataLoss(room_graph.Run({"--entrance=0x05"}, &rom_, &output)));
}

TEST_F(DungeonGraphLinksTest,
       ExpandedRoomsAndEntrance255LimitWorkThroughCliCommands) {
  std::vector<uint8_t> data = BuildGraphTestRom();
  yaze::test::InstallExpandedRoomMetadata(data, /*room_count=*/320,
                                          /*ext_spr_ptr_snes=*/0x0009EABC,
                                          /*ext_msg_tbl_snes=*/0x000FFEA0,
                                          /*ext_ent_count=*/255);
  auto write_word = [&](int pc, uint16_t value) {
    data[pc] = static_cast<uint8_t>(value & 0xFFu);
    data[pc + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  };
  auto write_long = [&](int pc, uint32_t value) {
    data[pc] = static_cast<uint8_t>(value & 0xFFu);
    data[pc + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    data[pc + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
  };

  const uint32_t header_table_pc = SnesToPc(zelda3::test::kTestHeaderTableSnes);
  for (int room = zelda3::kLegacyDungeonRoomCount; room < 320; ++room) {
    write_long(zelda3::test::kTestObjectPointerTablePc + room * 3,
               PcToSnes(zelda3::test::kTestObjectDataPc));
    write_word(header_table_pc + room * 2, zelda3::test::kTestDefaultHeader);
    write_word(0x04EABC + (room - zelda3::kLegacyDungeonRoomCount) * 2,
               static_cast<uint16_t>(PcToSnes(zelda3::kSpritesData)));
  }

  // Dedicated header and message ID for room 0x128; stair1 -> 0x29 (0x129).
  SetTestRoom(data, 0x128, kStreamPc + 0x200,
              TestRoomStream({TestObjectBytes(0x001, 8, 8)}), 0x9500,
              Header(0x00, {0x29, 0, 0, 0}));
  write_word(0x07FEA0 + (0x128 - 296) * 2, 0x0246);

  // Ent $85 -> Rm $0128 (dungeon 0x03); Ent $FE valid -> Rm $013F.
  write_word(0x078000 + 0x85 * 2, 0x0128);
  data[0x079800 + 0x85] = 0x03;
  write_word(0x078000 + 0xFE * 2, 0x013F);
  data[0x079800 + 0xFE] = 0x03;

  ASSERT_TRUE(rom_.LoadFromData(data).ok());

  const auto run_json = [&](resources::CommandHandler& handler,
                            const std::vector<std::string>& args) {
    std::string output;
    std::vector<std::string> all = args;
    all.push_back("--format=json");
    const auto status = handler.Run(all, &rom_, &output);
    EXPECT_TRUE(status.ok()) << status << "\n" << output;
    if (!status.ok()) {
      return nlohmann::json::object();
    }
    return nlohmann::json::parse(output);
  };

  handlers::DungeonGetEntranceCommandHandler get_entrance;
  const auto ent85 = run_json(get_entrance, {"--entrance=0x85"});
  EXPECT_EQ(ent85.at("room_id"), "0x0128");
  const auto ent_fe = run_json(get_entrance, {"--entrance=0xFE"});
  EXPECT_EQ(ent_fe.at("room_id"), "0x013F");
  std::string out_ff;
  EXPECT_TRUE(absl::IsOutOfRange(
      get_entrance.Run({"--entrance=0xFF"}, &rom_, &out_ff)));

  handlers::DungeonSetRoomPropertyCommandHandler set_prop;
  const auto set_res =
      Run(set_prop,
          {"--room=0x128", "--property=palette", "--value=0x05", "--mock-rom"},
          "Dungeon Room Property Set");
  EXPECT_EQ(set_res.at("status"), "success");

  handlers::DungeonDescribeRoomCommandHandler describe;
  const auto desc = run_json(describe, {"--room=0x128"});
  EXPECT_EQ(desc.at("room_id"), 0x128);
  EXPECT_EQ(desc.at("properties").at("palette"), 5);

  handlers::DungeonGraphCommandHandler graph_cmd;
  const auto g128 = Run(graph_cmd, {"--room=0x128"}, "dungeon_graph");
  EXPECT_EQ(g128.at("stats").at("total_rooms_scanned"), 1);
  ASSERT_EQ(g128.at("edges").size(), 1u);
  EXPECT_EQ(g128.at("edges").at(0).at("to"), "0x129");
  const auto gall = Run(graph_cmd, {}, "dungeon_graph");
  EXPECT_EQ(gall.at("stats").at("total_rooms_scanned"), 320);

  handlers::DungeonRoomCensusCommandHandler census_cmd;
  auto cen = run_json(census_cmd, {"--room=0x128"});
  if (!cen.contains("rooms")) {
    ASSERT_EQ(cen.size(), 1u);
    cen = cen.begin().value();
  }
  ASSERT_EQ(cen.at("rooms").size(), 1u);
  EXPECT_EQ(cen.at("rooms").at(0).at("room"), "0x128");

  handlers::DungeonGroupCommandHandler groups_cmd;
  const auto grp = Run(groups_cmd, {"--dungeon=0x03"}, "dungeon_groups");
  ASSERT_EQ(grp.at("dungeons").size(), 1u);
  const auto& rooms_json = grp.at("dungeons").at(0).at("rooms");
  auto has_room_id = [&](const std::string& target_id) {
    return std::any_of(
        rooms_json.begin(), rooms_json.end(), [&](const nlohmann::json& entry) {
          return entry.contains("id") && entry.at("id") == target_id;
        });
  };
  EXPECT_TRUE(has_room_id("0x128"));
  EXPECT_TRUE(has_room_id("0x13F"));
}

TEST_F(DungeonGraphLinksTest,
       DiscoverFollowsMutualNorthDoorAndKeepsWeakDoorsAndStairs) {
  std::vector<uint8_t> data = BuildGraphTestRom();
  // Expanded entrance 0x0C -> room 0x053 (dungeon 0x02).
  data[0x078000 + 0x0C * 2] = 0x53;
  data[0x078000 + 0x0C * 2 + 1] = 0x00;
  data[0x079800 + 0x0C] = 0x02;

  // Room 0x053: north door -> 0x043 (mutual), east outer door -> 0x054
  // (one-sided).
  SetTestRoom(data, 0x053, kStreamPc + 0x1000,
              TestRoomStream({}, {TestDoorBytes(1, kNorth, 0x00),
                                  TestDoorBytes(6, kEast, 0x00)}),
              0x9600, Header(0));
  // Room 0x043: south door -> 0x053, plus stair1 (object 0x138) -> 0x042.
  SetTestRoom(data, 0x043, kStreamPc + 0x1040,
              TestRoomStream({TestObjectBytes(0x138, 8, 8)},
                             {TestDoorBytes(7, kSouth, 0x00)}),
              0x9610, Header(0, {0x42, 0, 0, 0}));
  ASSERT_TRUE(rom_.LoadFromData(data).ok());

  handlers::DungeonDiscoverCommandHandler discover;
  for (const auto& start_arg :
       {std::string("--entrance=0x0C"), std::string("--room=0x53")}) {
    SCOPED_TRACE(start_arg);
    const auto discovery = Run(discover, {start_arg}, "discovery");
    EXPECT_EQ(discovery.at("start_room"), "0x053");
    EXPECT_EQ(discovery.at("rooms_discovered"), 3);

    std::set<std::string> rooms;
    for (const auto& room : discovery.at("discovered_rooms")) {
      rooms.insert(room.at("room_id"));
    }
    EXPECT_EQ(rooms, (std::set<std::string>{"0x042", "0x043", "0x053"}));

    bool saw_north_53_43 = false;
    bool saw_south_43_53 = false;
    bool saw_weak_east_53_54 = false;
    bool saw_stair_43_42 = false;
    for (const auto& edge : discovery.at("connections")) {
      const std::string from = edge.at("from");
      const std::string to = edge.at("to");
      const std::string type = edge.at("type");
      const std::string kind = edge.at("kind");
      const bool strong = edge.at("strong");
      if (from == "0x053" && to == "0x043") {
        saw_north_53_43 = true;
        EXPECT_EQ(type, "door_north");
        EXPECT_EQ(kind, "door");
        EXPECT_TRUE(strong);
      } else if (from == "0x043" && to == "0x053") {
        saw_south_43_53 = true;
        EXPECT_EQ(type, "door_south");
        EXPECT_EQ(kind, "door");
        EXPECT_TRUE(strong);
      } else if (from == "0x053" && to == "0x054") {
        saw_weak_east_53_54 = true;
        EXPECT_EQ(type, "door_east");
        EXPECT_EQ(kind, "door");
        EXPECT_FALSE(strong);
      } else if (from == "0x043" && to == "0x042") {
        saw_stair_43_42 = true;
        EXPECT_EQ(type, "stair1");
        EXPECT_EQ(kind, "stair");
        EXPECT_TRUE(strong);
      }
    }
    EXPECT_TRUE(saw_north_53_43);
    EXPECT_TRUE(saw_south_43_53);
    EXPECT_TRUE(saw_weak_east_53_54);
    EXPECT_TRUE(saw_stair_43_42);
  }

  std::string output;
  EXPECT_TRUE(absl::IsInvalidArgument(discover.Run({}, &rom_, &output)));
  EXPECT_TRUE(absl::IsInvalidArgument(
      discover.Run({"--entrance=0x0C", "--room=0x53"}, &rom_, &output)));
}

}  // namespace
}  // namespace yaze::cli
