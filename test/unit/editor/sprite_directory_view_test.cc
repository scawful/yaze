#include "app/editor/sprite/sprite_directory_view.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

#include <gtest/gtest.h>

#include "core/project.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "test_utils/expanded_entrance_fixture.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::editor {
namespace {

TEST(SpriteDirectoryViewTest, ScanPlacementsIncludesExpandedDungeonRooms) {
  std::vector<uint8_t> data(0x200000, 0x00);
  yaze::test::InstallExpandedEntranceLoader(data);
  yaze::test::InstallExpandedRoomMetadata(data, /*room_count=*/320,
                                          /*ext_spr_ptr_snes=*/0x0009EABC,
                                          /*ext_msg_tbl_snes=*/0x000FFEA0,
                                          /*ext_ent_count=*/255);

  auto write_word = [&](int pc, uint16_t val) {
    data[pc] = static_cast<uint8_t>(val & 0xFFu);
    data[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
  };

  // Bank $09 primary sprite table ($09:D2B2 = PC 0x04D2B2), shared empty list
  // at $09:EAEC (PC 0x04EAEC), extended table at $09:EABC (PC 0x04EABC).
  write_word(zelda3::kRoomsSpritePointer, 0xD2B2);
  constexpr int kEmptySprPc = 0x04EAEC;
  data[kEmptySprPc] = 0x00;
  data[kEmptySprPc + 1] = 0xFF;
  for (int room_id = 0; room_id < zelda3::kLegacyDungeonRoomCount; ++room_id) {
    write_word(0x04D2B2 + room_id * 2,
               static_cast<uint16_t>(PcToSnes(kEmptySprPc)));
  }

  constexpr int kRoom128SprPc = 0x04EB00;
  data[kRoom128SprPc] = 0x00;
  data[kRoom128SprPc + 1] = 5;
  data[kRoom128SprPc + 2] = 6;
  data[kRoom128SprPc + 3] = 0x73;
  data[kRoom128SprPc + 4] = 0xFF;
  write_word(0x04EABC + (0x128 - zelda3::kLegacyDungeonRoomCount) * 2,
             static_cast<uint16_t>(PcToSnes(kRoom128SprPc)));

  constexpr int kRoom13FSprPc = 0x04EB10;
  data[kRoom13FSprPc] = 0x00;
  data[kRoom13FSprPc + 1] = 7;
  data[kRoom13FSprPc + 2] = 8;
  data[kRoom13FSprPc + 3] = 0xF5;
  data[kRoom13FSprPc + 4] = 0xFF;
  write_word(0x04EABC + (0x13F - zelda3::kLegacyDungeonRoomCount) * 2,
             static_cast<uint16_t>(PcToSnes(kRoom13FSprPc)));

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  SpriteDirectoryView view;
  SpriteDirectoryContext ctx;
  ctx.rom = &rom;
  view.ScanPlacements(ctx);
  EXPECT_TRUE(view.placements_scanned());

  auto has_room_placement = [&](int sprite_id, int room_id) {
    const auto it = view.placements().find(sprite_id);
    if (it == view.placements().end()) {
      return false;
    }
    return std::any_of(it->second.begin(), it->second.end(),
                       [&](const SpritePlacement& placement) {
                         return placement.kind ==
                                    SpritePlacement::Kind::kRoom &&
                                placement.location == room_id;
                       });
  };
  EXPECT_TRUE(has_room_placement(0x73, 0x128));
  EXPECT_TRUE(has_room_placement(0xF5, 0x13F));
}

TEST(SpriteDirectoryViewTest, RefreshLoadsProjectNpcRosterAndMatchesRoles) {
  namespace fs = std::filesystem;
  const fs::path root =
      fs::temp_directory_path() /
      ("yaze_sprite_roster_view_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "Data" / "npcs");
  {
    std::ofstream out(root / zelda3::kProjectNpcRosterPath, std::ios::binary);
    out << R"json({
      "format": "oracle_npc_roster_v1",
      "schema_version": 1,
      "trade_steps": [
        {"step": 2, "hex": "$02", "key": "milk", "label": "Warm Milk"}
      ],
      "npcs": [
        {
          "npc_id": "donor_merchant",
          "label": "Traveling Merchant",
          "sprite_id": "$30",
          "subtype": 1,
          "active": true,
          "npc_role": "merchant",
          "trade_step": 2
        }
      ]
    })json";
  }

  project::YazeProject project;
  project.code_folder = root.string();

  SpriteDirectoryView view;
  SpriteDirectoryContext ctx;
  ctx.project = &project;
  view.Refresh(ctx);
  EXPECT_TRUE(view.roster_problem().empty()) << view.roster_problem();
  ASSERT_EQ(view.npc_roster().NpcsForSprite(0x30).size(), 1u);
  EXPECT_EQ(view.npc_roster().TradeStepLabel(2), "Warm Milk");

  zelda3::SpriteDirectoryEntry entry30;
  entry30.id = 0x30;
  entry30.vanilla_name = "Villager";
  EXPECT_TRUE(view.MatchesEntryForTest(entry30, "Traveling Merchant"));
  EXPECT_TRUE(view.MatchesEntryForTest(entry30, "Warm Milk"));
  EXPECT_FALSE(view.MatchesEntryForTest(entry30, "unmatched_filter"));

  fs::remove_all(root);
}

TEST(SpriteDirectoryViewTest, RefreshLoadsLinkedQuestsAndMatchesQuestTitle) {
  namespace fs = std::filesystem;
  const fs::path root =
      fs::temp_directory_path() /
      ("yaze_sprite_quests_view_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "Data" / "npcs");
  {
    std::ofstream out(root / zelda3::kProjectNpcRosterPath, std::ios::binary);
    out << R"json({
      "format": "oracle_npc_roster_v1",
      "schema_version": 1,
      "npcs": [
        {
          "npc_id": "ranch_girl",
          "label": "Ranch Girl",
          "sprite_id": "$30",
          "subtype": 1,
          "active": true,
          "npc_role": "quest_giver",
          "message_ids": ["$01BE"]
        }
      ]
    })json";
  }
  {
    std::ofstream out(root / "Data" / "npcs" / "quest_tracker.json",
                      std::ios::binary);
    out << R"json({
      "quests": [
        {
          "quest_id": "side_ranch_song",
          "label": "Song of Time Delivery",
          "category": "side",
          "status": "shipped",
          "sram_symbol": "SideQuestFlags",
          "sram_address": "$7EF3D0",
          "stages": [
            {
              "stage_id": "stage_1",
              "label": "Deliver Powder",
              "npc_id": "ranch_girl",
              "location_kind": "ow",
              "location_id": "$23",
              "message_ids": ["$01BE"]
            }
          ]
        }
      ]
    })json";
  }

  project::YazeProject project;
  project.code_folder = root.string();

  SpriteDirectoryView view;
  SpriteDirectoryContext ctx;
  ctx.project = &project;
  view.Refresh(ctx);

  const auto quests = view.LinkedQuestsFor(0x30);
  ASSERT_EQ(quests.size(), 1u);
  EXPECT_EQ(quests[0]->quest_id, "side_ranch_song");
  EXPECT_EQ(quests[0]->label, "Song of Time Delivery");

  zelda3::SpriteDirectoryEntry entry30;
  entry30.id = 0x30;
  entry30.vanilla_name = "Villager";
  EXPECT_TRUE(view.MatchesEntryForTest(entry30, "Song of Time"));

  fs::remove_all(root);
}

}  // namespace
}  // namespace yaze::editor
