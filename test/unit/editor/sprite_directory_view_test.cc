#include "app/editor/sprite/sprite_directory_view.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

#include <gtest/gtest.h>

#include "app/gui/widgets/tile_selector_widget.h"
#include "core/project.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "test_utils/expanded_entrance_fixture.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::editor {
namespace {

TEST(SpriteDirectoryViewTest, SelectedNameUsesTheVanillaLabelBeforeRefresh) {
  SpriteDirectoryView view;
  view.Select(0);
  EXPECT_EQ(view.SelectedDisplayName(), "Raven");
  EXPECT_STREQ(view.SelectedNameSource(), "vanilla");
  view.Select(1);
  EXPECT_EQ(view.SelectedDisplayName(), "Vulture");
}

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

TEST(SpriteDirectoryViewTest, RendersComparedStagesAcrossDifferentNpcs) {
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
        }, {
          "npc_id": "barn_keeper", "label": "Barn Keeper", "sprite_id": "$31"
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
              "required_items": ["Magic Powder"],
              "required_flags": [{"symbol":"VillageFlags", "bitmask":"$04"}],
              "sets_flag": {"symbol":"SideQuestFlags","bit_const":"!Healed"},
              "message_ids": ["$01BE"]
            }, {
              "stage_id": "claim", "label": "Collect Song", "npc_id": "barn_keeper",
              "location_kind": "room", "location_id": "$104",
              "message_ids": ["$023A"], "grants_item": "Ocarina"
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

  ctx.dialogue_text = [](int id) -> std::string_view {
    return id == 0x23A ? "[W:02]Keep this[2]song.[K]The next page."
                       : "Bring the powder.";
  };
  view.Select(0x30);
  auto* previous = ImGui::GetCurrentContext();
  auto* imgui = ImGui::CreateContext();
  ImGui::SetCurrentContext(imgui);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  auto draw = [&](float width, int expand_depth) {
    io.DisplaySize = ImVec2(width, 2200);
    ImGui::NewFrame();
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("SpriteDirectoryPreview");
    ImGui::LogToBuffer(expand_depth);
    view.Draw(ctx);
    const std::string rendered = imgui->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
    return rendered;
  };

  draw(1600.0f, 0);
  const auto compact = draw(1600.0f, 0);
  EXPECT_NE(compact.find("Open $01BE"), std::string::npos);
  EXPECT_EQ(compact.find("Keep this song."), std::string::npos);
  for (float width : {1600.0f, 800.0f}) {
    const auto rendered = draw(width, 10);
    EXPECT_EQ(rendered.find("[W:02]"), std::string::npos);
    EXPECT_EQ(rendered.find("The next page."), std::string::npos);
    for (const char* expected :
         {"Stage A", "Stage B", "Ranch Girl", "Barn Keeper", "Map $23",
          "Room $104", "Magic Powder", "VillageFlags $04",
          "SideQuestFlags !Healed", "Open $01BE", "Bring the powder.",
          "Open $023A", "Keep this song.", "Ocarina"}) {
      EXPECT_NE(rendered.find(expected), std::string::npos)
          << expected << " at " << width;
    }
  }
  ImGui::DestroyContext(imgui);
  ImGui::SetCurrentContext(previous);
  fs::remove_all(root);
}

TEST(SpriteDirectoryViewTest,
     HoverDetailsDefaultOffAndQuestCompareShowsDiffAndSramBitAtDefaultWidth) {
  namespace fs = std::filesystem;
  const fs::path root =
      fs::temp_directory_path() /
      ("yaze_sprite_compare_ux_" +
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
          "npc_id": "npc_a",
          "label": "Alpha NPC",
          "sprite_id": "$30",
          "message_ids": ["$0001", "$0002", "$0003", "$0004", "$0005", "$0006", "$0007", "$0008"]
        },
        {
          "npc_id": "npc_b",
          "label": "Beta NPC",
          "sprite_id": "$31"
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
          "quest_id": "q_compare",
          "label": "Compare Quest",
          "stages": [
            {
              "stage_id": "s1",
              "label": "Start",
              "npc_id": "npc_a",
              "sets_flag": {"symbol": "OOSPROG", "bit_const": "Bit_Start"},
              "location_kind": "ow",
              "location_id": "$10",
              "message_ids": ["$0001"]
            },
            {
              "stage_id": "s2",
              "label": "Finish",
              "npc_id": "npc_b",
              "sets_flag": {"symbol": "OOSPROG", "bit_const": "Bit_Done"},
              "location_kind": "room",
              "location_id": "$020",
              "message_ids": ["$0002"],
              "grants_item": "Mirror"
            }
          ]
        }
      ]
    })json";
  }

  SpriteDirectoryView view;
  EXPECT_FALSE(view.show_hover_details());
  EXPECT_FALSE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      view.show_hover_details(), /*alt_held=*/false));
  EXPECT_TRUE(gui::TileSelectorWidget::ShouldShowHoverTooltip(
      view.show_hover_details(), /*alt_held=*/true));
  view.set_show_hover_details(true);
  EXPECT_TRUE(view.show_hover_details());

  // Null ROM and null project render cleanly without crashing.
  SpriteDirectoryContext empty_ctx;
  view.ScanPlacements(empty_ctx);
  EXPECT_TRUE(view.placements_scanned());

  project::YazeProject project;
  project.code_folder = root.string();
  SpriteDirectoryContext ctx;
  ctx.project = &project;
  view.Refresh(ctx);
  view.Select(0x30);

  auto* previous = ImGui::GetCurrentContext();
  auto* imgui = ImGui::CreateContext();
  ImGui::SetCurrentContext(imgui);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1000, 1200);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  ImGui::NewFrame();
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::Begin("SpriteDirectoryDefaultWidth");
  ImGui::LogToBuffer(10);
  view.Draw(ctx);
  const std::string rendered = imgui->LogBuffer.c_str();
  ImGui::LogFinish();
  ImGui::End();
  ImGui::Render();

  EXPECT_NE(rendered.find("Hover Details"), std::string::npos);
  EXPECT_NE(rendered.find("2 stages"), std::string::npos);
  EXPECT_NE(rendered.find("[diff]"), std::string::npos);
  EXPECT_NE(rendered.find("Bit_Start"), std::string::npos);
  EXPECT_NE(rendered.find("Bit_Done"), std::string::npos);
  EXPECT_NE(rendered.find("(this sprite)"), std::string::npos);
  EXPECT_NE(rendered.find("Sprite $31"), std::string::npos);

  ImGui::DestroyContext(imgui);
  ImGui::SetCurrentContext(previous);
  fs::remove_all(root);
}

TEST(SpriteDirectoryViewTest,
     ZeroMatchFilterRendersEmptyStateAndClearFiltersResetsState) {
  SpriteDirectoryView view;
  SpriteDirectoryContext ctx;
  view.Refresh(ctx);
  ASSERT_GT(view.MatchingEntryCount(), 0u);

  zelda3::SpriteDirectoryEntry dummy;
  dummy.id = 0x00;
  dummy.vanilla_name = "Raven";
  EXPECT_FALSE(view.MatchesEntryForTest(dummy, "zzz_unmatched_sprite_999"));
  EXPECT_TRUE(view.HasActiveFilters());
  EXPECT_EQ(view.MatchingEntryCount(), 0u);

  auto* previous = ImGui::GetCurrentContext();
  auto* imgui = ImGui::CreateContext();
  ImGui::SetCurrentContext(imgui);
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1000, 700);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  ImGui::NewFrame();
  ImGui::SetNextWindowSize(io.DisplaySize);
  ImGui::Begin("SpriteDirectoryEmptyHost");
  ImGui::LogToBuffer(10);
  view.Draw(ctx);
  const std::string rendered = imgui->LogBuffer.c_str();
  ImGui::LogFinish();
  ImGui::End();
  ImGui::Render();

  EXPECT_NE(rendered.find("Showing 0 /"), std::string::npos);
  EXPECT_NE(rendered.find("No matching sprites"), std::string::npos);
  EXPECT_NE(rendered.find("Clear filter"), std::string::npos);

  view.ClearFilters();
  EXPECT_FALSE(view.HasActiveFilters());
  EXPECT_GT(view.MatchingEntryCount(), 0u);

  ImGui::DestroyContext(imgui);
  ImGui::SetCurrentContext(previous);
}

}  // namespace
}  // namespace yaze::editor
