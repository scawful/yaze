#include "cli/handlers/game/dungeon_sprite_audits.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "absl/status/status.h"
#include "absl/strings/string_view.h"

#include "cli/service/command_registry.h"
#include "oracle_rom_fixture.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room_links.h"

namespace yaze::cli::handlers {
namespace {

SpriteProperty Prop(uint8_t hp, uint8_t bump, uint8_t prize) {
  return SpriteProperty{hp, bump, prize};
}

TEST(DungeonSpriteAuditTest, CommandsAreRegistered) {
  auto& registry = CommandRegistry::Instance();
  EXPECT_TRUE(registry.HasCommand("dungeon-encounter-census"));
  EXPECT_TRUE(registry.HasCommand("dungeon-sprite-load-audit"));
}

// Regression: the census walks every room in the ROM's layout. On an expanded
// (OOSR v1, 320-room) ROM it wrote rooms 0x128-0x13F past a 296-entry buffer,
// corrupted the heap and never returned. The buffer and the --room range now
// follow the layout. A blank ROM cannot finish a census (no room data), so
// this checks the range; the overflow itself is covered by running the census
// on a real expanded ROM.
TEST(DungeonSpriteAuditTest, EncounterCensusRoomRangeFollowsRomLayout) {
  constexpr absl::string_view kRangeError = "--room must be a hex room ID";
  DungeonEncounterCensusCommandHandler handler;
  std::string out;

  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto legacy_status = handler.Run(
      {"--room=0x128", "--no-overworld", "--format=json"}, &legacy, &out);
  EXPECT_TRUE(absl::IsInvalidArgument(legacy_status)) << legacy_status;
  EXPECT_NE(legacy_status.message().find(kRangeError), absl::string_view::npos);

  std::vector<uint8_t> data(0x200000, 0);
  // OOSR v1, 320 rooms, split tables at $09:8000/$0A:8000.
  const uint8_t metadata[] = {'O', 'O',  'S', 'R', 1, 0,    0x40, 1,
                              0,   0x80, 9,   0,   0, 0x80, 10,   0};
  std::copy(std::begin(metadata), std::end(metadata), data.begin() + 0x7FE80);
  Rom expanded;
  ASSERT_TRUE(expanded.LoadFromData(data).ok());
  const auto expanded_status = handler.Run(
      {"--room=0x13F", "--no-overworld", "--format=json"}, &expanded, &out);
  EXPECT_EQ(expanded_status.message().find(kRangeError),
            absl::string_view::npos)
      << expanded_status;
  const auto past_end = handler.Run(
      {"--room=0x140", "--no-overworld", "--format=json"}, &expanded, &out);
  EXPECT_TRUE(absl::IsInvalidArgument(past_end)) << past_end;

  DungeonSpriteLoadAuditCommandHandler load_handler;
  const auto load_legacy =
      load_handler.Run({"--room=0x128", "--format=json"}, &legacy, &out);
  EXPECT_TRUE(absl::IsInvalidArgument(load_legacy)) << load_legacy;
  EXPECT_NE(load_legacy.message().find(kRangeError), absl::string_view::npos);

  const auto load_expanded =
      load_handler.Run({"--room=0x13F", "--format=json"}, &expanded, &out);
  EXPECT_EQ(load_expanded.message().find(kRangeError), absl::string_view::npos)
      << load_expanded;
  const auto load_past_end =
      load_handler.Run({"--room=0x140", "--format=json"}, &expanded, &out);
  EXPECT_TRUE(absl::IsInvalidArgument(load_past_end)) << load_past_end;
}

// Regression for the 2026-12-01 crash (SIGBUS/SIGSEGV, also infinite spin)
// on the Oracle edit ROM: the full census must finish on an expanded ROM and
// report rooms past the vanilla 296-room table. Skips without a fixture; set
// YAZE_TEST_ROM_OOS (mm-test.sh --oos-rom does this on the build box).
TEST(DungeonSpriteAuditTest, EncounterCensusFinishesOnOracleRom) {
  const std::string rom_path = test::FindOracleRomFixture();
  if (rom_path.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a copy of an Oracle ROM";
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path).ok());
  auto layout = zelda3::ResolveDungeonRoomLayout(rom.vector());
  ASSERT_TRUE(layout.ok()) << layout.status();
  if (layout->room_count <= zelda3::kDungeonRoomCount) {
    GTEST_SKIP() << "Fixture is not an expanded-room ROM";
  }

  DungeonEncounterCensusCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--no-overworld", "--format=json"}, &rom, &out);
  ASSERT_TRUE(status.ok()) << status;
  const auto json = nlohmann::json::parse(out, nullptr, false);
  ASSERT_FALSE(json.is_discarded()) << out.substr(0, 400);
  ASSERT_TRUE(json.contains("rooms"));
  int max_room = -1;
  for (const auto& room : json["rooms"]) {
    max_room = std::max(
        max_room, std::stoi(room["room"].get<std::string>(), nullptr, 16));
  }
  EXPECT_LT(max_room, layout->room_count);
  EXPECT_GT(json["room_count"].get<int>(), 0);
}

TEST(DungeonSpriteAuditTest, EncounterSpikesByCountAndDungeonHp) {
  std::array<SpriteProperty, 256> properties{};
  properties[0x0B] = Prop(20, 0x13, 0x82);
  properties[0x01] = Prop(4, 0x01, 0x06);
  properties[0x08] = Prop(0, 0x01, 0x02);
  properties[0x0C] = Prop(255, 0x01, 0x80);

  EncounterRoom heavy;
  heavy.room_id = 0x09;
  heavy.owner_id = "D1";
  heavy.owner_name = "Eastern";
  for (int i = 0; i < 5; ++i) {
    heavy.sprites.push_back(EncounterSprite{0x0B, i, 3, false, i == 0 ? 1 : 0});
  }
  heavy.sprites.push_back(EncounterSprite{0x08, 1, 1, false, 0});
  heavy.sprites.push_back(EncounterSprite{0x0C, 2, 2, true, 0});

  EncounterRoom light;
  light.room_id = 0x0A;
  light.owner_id = "D1";
  light.owner_name = "Eastern";
  light.sprites.push_back(EncounterSprite{0x01, 4, 4, false, 0});

  EncounterRoom other;
  other.room_id = 0x0B;
  other.owner_id = "D1";
  other.owner_name = "Eastern";
  other.sprites.push_back(EncounterSprite{0x01, 1, 1, false, 0});

  EncounterRoom unowned;
  unowned.room_id = 0x20;
  unowned.sprites.push_back(EncounterSprite{0x01, 0, 0, false, 0});

  EncounterArea crowded;
  crowded.map_id = 0xB2;
  crowded.game_state = 1;
  for (int i = 0; i < 5; ++i) {
    crowded.sprites.push_back(EncounterSprite{0x0B, i, 0, false, 0});
  }
  EncounterArea quiet;
  quiet.map_id = 0xB2;
  quiet.game_state = 0;
  quiet.sprites.push_back(EncounterSprite{0x01, 2, 2, false, 0});

  const EncounterCensus census = BuildEncounterCensus(
      {heavy, light, other, unowned}, {crowded, quiet}, properties, {});

  ASSERT_EQ(census.rooms.size(), 4u);
  const RoomEncounterReport& room = census.rooms[0];
  EXPECT_EQ(room.room_id, 0x09);
  EXPECT_EQ(room.enemy_count, 5);
  EXPECT_EQ(room.hp_sum, 100);
  EXPECT_EQ(room.damage_sum, 15);
  EXPECT_EQ(room.max_hp, 20);
  EXPECT_EQ(room.max_damage, 3);
  EXPECT_TRUE(room.spike);
  ASSERT_EQ(room.enemies.size(), 1u);
  EXPECT_EQ(room.enemies[0].sprite_id, 0x0B);
  EXPECT_EQ(room.enemies[0].prize_pack, 2);
  EXPECT_EQ(room.enemies[0].key_drop_count, 1);
  EXPECT_EQ(room.enemies[0].placements.size(), 5u);

  ASSERT_EQ(census.dungeons.size(), 1u);
  EXPECT_EQ(census.dungeons[0].owner_id, "D1");
  EXPECT_EQ(census.dungeons[0].enemy_count, 7);
  EXPECT_EQ(census.dungeons[0].hp_sum, 108);
  EXPECT_EQ(census.dungeons[0].max_room_id, 0x09);
  EXPECT_EQ(census.dungeons[0].spike_rooms.size(), 1u);
  EXPECT_TRUE(census.rooms[0].spike);
  bool hp_spike = false;
  for (const std::string& reason : census.rooms[0].spike_reasons) {
    if (reason == "hp_sum>=2x_dungeon_mean")
      hp_spike = true;
  }
  EXPECT_TRUE(hp_spike);

  ASSERT_EQ(census.areas.size(), 2u);
  EXPECT_EQ(census.areas[0].game_state, 0);
  EXPECT_FALSE(census.areas[0].spike);
  EXPECT_EQ(census.areas[1].game_state, 1);
  EXPECT_TRUE(census.areas[1].spike);
  EXPECT_EQ(census.areas[1].enemy_count, 5);
  EXPECT_EQ(census.areas[1].hp_sum, 100);
}

TEST(DungeonSpriteAuditTest, SpriteLoadFlagsMissingSheetsAndSlowRooms) {
  RoomSpriteLoadInput slow;
  slow.room_id = 0x09;
  slow.spriteset = 0x12;
  slow.spriteset_values = {0x52, 0x53, 0x00, 0x00};
  slow.sheets = {0x73, 0x7D, 0x79, 0x7A, 0xC5, 0xC6, 0x73, 0x73};
  slow.sprite_ids.assign(8, 0x0B);

  RoomSpriteLoadInput quiet;
  quiet.room_id = 0x0A;
  quiet.spriteset = 0x01;
  quiet.spriteset_values = {0x52, 0x00, 0x00, 0x00};
  quiet.sprite_ids = {0x01};

  RoomSpriteLoadInput unread;
  unread.room_id = 0x0B;
  unread.spriteset_ok = false;
  unread.sprite_ids = {0x02};

  const auto lookup = [](int sprite_id) {
    SpriteDrawCost cost;
    if (sprite_id == 0x0B) {
      cost.oam = 2;
      cost.cost = 4;
      cost.required_sheets = {0x56};
    } else if (sprite_id == 0x01) {
      cost.oam = 1;
      cost.cost = 1;
      cost.required_sheets = {0x52};
    } else {
      cost.oam = 1;
      cost.cost = 1;
      cost.required_sheets = {0x58};
    }
    return cost;
  };

  const auto reports = AuditSpriteLoads({slow, quiet, unread}, lookup, {});
  ASSERT_EQ(reports.size(), 3u);

  EXPECT_EQ(reports[0].sprite_count, 8);
  EXPECT_EQ(reports[0].oam_estimate, 16);
  EXPECT_EQ(reports[0].cost_weight, 32);
  EXPECT_TRUE(reports[0].missing_gfx);
  EXPECT_TRUE(reports[0].slow_risk);
  ASSERT_EQ(reports[0].missing_sheets.size(), 1u);
  EXPECT_EQ(reports[0].missing_sheets[0], 0x56);
  EXPECT_EQ(reports[0].types[0].oam_each, 2);
  EXPECT_EQ(reports[0].types[0].cost_each, 4);

  EXPECT_FALSE(reports[1].missing_gfx);
  EXPECT_FALSE(reports[1].slow_risk);
  EXPECT_TRUE(reports[1].missing_sheets.empty());

  EXPECT_FALSE(reports[2].spriteset_ok);
  EXPECT_TRUE(reports[2].missing_gfx);
  EXPECT_FALSE(reports[2].slow_risk);
  ASSERT_EQ(reports[2].missing_sheets.size(), 1u);
  EXPECT_EQ(reports[2].missing_sheets[0], 0x58);
}

}  // namespace
}  // namespace yaze::cli::handlers
