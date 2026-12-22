#include "cli/handlers/game/dungeon_sprite_audits.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "absl/status/status.h"
#include "absl/strings/string_view.h"

#include "cli/service/command_registry.h"
#include "core/project.h"
#include "oracle_rom_fixture.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_requirements.h"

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

constexpr const char* kTestSpriteRequirementsJson = R"json({
  "schema": "oracle.sprite_requirements.v1",
  "sprites": [
    {
      "id": "0x00",
      "name": "Raven",
      "kind": "static_sheet",
      "slot": 3,
      "allowed_sheets": ["0x84", "0x8C"],
      "alt_slot": { "slot": 2, "allowed_sheets": ["0xBD"] },
      "scope": "both",
      "overrides": [],
      "palette_row": 2,
      "oam_tiles_max": 4
    },
    {
      "id": "0x01",
      "name": "Vulture",
      "kind": "static_sheet",
      "slot": 3,
      "allowed_sheets": ["0x85"],
      "alt_slot": null,
      "scope": "ow",
      "overrides": []
    },
    {
      "id": "0x03",
      "name": "Portal",
      "kind": "page0",
      "slot": null,
      "allowed_sheets": [],
      "alt_slot": null,
      "scope": "both",
      "overrides": []
    },
    {
      "id": "0x0A",
      "name": "EonOwl",
      "kind": "static_sheet",
      "slot": 0,
      "allowed_sheets": ["0xB5"],
      "alt_slot": null,
      "scope": "ow",
      "overrides": []
    },
    {
      "id": "0x07",
      "name": "BeanVendor",
      "kind": "static_sheet",
      "slot": 2,
      "allowed_sheets": ["0xBD"],
      "alt_slot": null,
      "scope": "both",
      "overrides": [
        {
          "when": {
            "loaded_slot_not_in": { "slot": 2, "sheets": ["0xBD"] }
          },
          "exempt": true,
          "note": "Dynamic NMI outside ranch"
        }
      ]
    },
    {
      "id": "0x9E",
      "name": "GirlMaku",
      "kind": "static_sheet",
      "slot": 0,
      "allowed_sheets": ["0x88"],
      "alt_slot": null,
      "scope": "ow",
      "overrides": [
        {
          "when": { "scope": "ow", "contract_area": "girl_maku_area" },
          "exempt": true,
          "note": "GirlMaku custom VRAM hook"
        }
      ]
    },
    {
      "id": "0xB8",
      "name": "SeaZoraCast",
      "kind": "static_sheet",
      "slot": 2,
      "allowed_sheets": ["0x90"],
      "alt_slot": null,
      "scope": "ow",
      "overrides": [
        {
          "when": { "scope": "ow", "contract_area_set": "sea_zora_cast_ow_areas" },
          "name": "SeaZoraCast_Slot1",
          "slot": 1,
          "allowed_sheets": ["0x91"],
          "alt_slot": null
        }
      ]
    },
    {
      "id": "0xF1",
      "name": "Korok",
      "kind": "dynamic_vram",
      "slot": null,
      "allowed_sheets": [],
      "alt_slot": null,
      "scope": "both",
      "overrides": [],
      "palette_row": 3,
      "oam_tiles_max": 9
    }
  ]
})json";

TEST(DungeonSpriteAuditsTest, OverworldCommandIsRegistered) {
  auto& registry = CommandRegistry::Instance();
  EXPECT_TRUE(registry.HasCommand("dungeon-sprite-load-audit"));
  EXPECT_TRUE(registry.HasCommand("overworld-sprite-load-audit"));
}

TEST(DungeonSpriteAuditsTest, SpriteRequirementsParseAndEvaluate) {
  // Break-it: malformed JSON and wrong schema must fail closed.
  EXPECT_FALSE(zelda3::SpriteRequirementsCatalog::ParseJson("{bad json").ok());
  EXPECT_FALSE(zelda3::SpriteRequirementsCatalog::ParseJson(
                   R"({"schema":"wrong.v1","sprites":[]})")
                   .ok());

  auto catalog_or =
      zelda3::SpriteRequirementsCatalog::ParseJson(kTestSpriteRequirementsJson);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();
  const auto& catalog = *catalog_or;
  EXPECT_TRUE(catalog.is_project_catalog());
  EXPECT_EQ(catalog.size(), 8u);

  // Break-it: raw 0 must map to 0x00, never 0x73.
  const auto global =
      zelda3::RawSpritesetToGlobalSheets({0x00, 0x11, 0x00, 0x12});
  EXPECT_EQ(global, (std::array<uint8_t, 4>{0x00, 0x84, 0x00, 0x85}));

  // Dungeon effective spr_gfx special-case room 0x00C9 ss 0x22.
  EXPECT_EQ(zelda3::DungeonEffectiveSprGfx(0x00C9, 0x22), 0x22);
  EXPECT_EQ(zelda3::DungeonEffectiveSprGfx(0x0010, 0x22), 0x62);

  // Break-it: sheet present in wrong slot (slot 1 instead of slot 3) MUST fail.
  zelda3::SpriteLocationContext wrong_slot_ctx;
  wrong_slot_ctx.scope = zelda3::SpriteRequirementScope::kOverworld;
  wrong_slot_ctx.context_id = 0x00;
  wrong_slot_ctx.phase = 0;
  wrong_slot_ctx.effective_sheets = {0x00, 0x85, 0x00, 0x00};
  const auto wrong_slot =
      zelda3::EvaluateSpriteLocationLoad(0x01, wrong_slot_ctx, &catalog);
  EXPECT_FALSE(wrong_slot.ok());
  EXPECT_EQ(wrong_slot.status, zelda3::SpriteLoadStatus::kMissingSheet);
  EXPECT_EQ(wrong_slot.diagnostic_code, "SPR-GFX-001");
  ASSERT_TRUE(wrong_slot.expected_primary.has_value());
  EXPECT_EQ(wrong_slot.expected_primary->slot, 3);
  EXPECT_EQ(wrong_slot.actual_primary_sheet, 0x00);

  // Alt-slot match (Raven 0x00: primary slot 3, alt_slot slot 2 = 0xBD).
  zelda3::SpriteLocationContext alt_ctx;
  alt_ctx.scope = zelda3::SpriteRequirementScope::kOverworld;
  alt_ctx.effective_sheets = {0x00, 0x00, 0xBD, 0x00};
  const auto alt_eval =
      zelda3::EvaluateSpriteLocationLoad(0x00, alt_ctx, &catalog);
  EXPECT_TRUE(alt_eval.ok());
  EXPECT_EQ(alt_eval.status, zelda3::SpriteLoadStatus::kSatisfied);
  EXPECT_EQ(alt_eval.matched_slot, 2);

  // Page-0 and dynamic_vram exemptions.
  EXPECT_EQ(
      zelda3::EvaluateSpriteLocationLoad(0x03, wrong_slot_ctx, &catalog).status,
      zelda3::SpriteLoadStatus::kExemptPage0);
  EXPECT_EQ(
      zelda3::EvaluateSpriteLocationLoad(0xF1, wrong_slot_ctx, &catalog).status,
      zelda3::SpriteLoadStatus::kExemptDynamic);

  // Contextual overrides: loaded_slot_not_in, contract_area, contract_area_set.
  EXPECT_EQ(
      zelda3::EvaluateSpriteLocationLoad(0x07, wrong_slot_ctx, &catalog).status,
      zelda3::SpriteLoadStatus::kExemptOverride);

  zelda3::SpriteLocationContext maku_ctx = wrong_slot_ctx;
  maku_ctx.context_id = 0x5A;
  EXPECT_EQ(zelda3::EvaluateSpriteLocationLoad(0x9E, maku_ctx, &catalog).status,
            zelda3::SpriteLoadStatus::kExemptOverride);

  zelda3::SpriteLocationContext zora_ctx = wrong_slot_ctx;
  zora_ctx.context_id = 0xA6;
  zora_ctx.effective_sheets = {0x00, 0x91, 0x00, 0x00};
  const auto zora_eval =
      zelda3::EvaluateSpriteLocationLoad(0xB8, zora_ctx, &catalog);
  EXPECT_TRUE(zora_eval.ok());
  EXPECT_EQ(zora_eval.matched_slot, 1);
  EXPECT_EQ(zora_eval.resolved_name, "SeaZoraCast_Slot1");

  // Unmapped sprite returns kUnmapped / SPR-GFX-002.
  const auto unmapped =
      zelda3::EvaluateSpriteLocationLoad(0xEE, wrong_slot_ctx, &catalog);
  EXPECT_FALSE(unmapped.ok());
  EXPECT_EQ(unmapped.status, zelda3::SpriteLoadStatus::kUnmapped);
  EXPECT_EQ(unmapped.diagnostic_code, "SPR-GFX-002");

  // Load-time sheet overrides (OW 0x40 + 0x18 + 0x0A, Rooms 0x00A8/A9/131).
  const std::array<uint8_t, 1> eon_owl = {0x0A};
  const auto ow40_eff = zelda3::ApplyLoadTimeSheetOverrides(
      {0x89, 0x00, 0x00, 0x00}, zelda3::SpriteRequirementScope::kOverworld,
      0x40, 0x18, eon_owl, &catalog.contracts());
  EXPECT_EQ(ow40_eff[0], 0xB5);

  const auto rA8_eff = zelda3::ApplyLoadTimeSheetOverrides(
      {0xA2, 0x82, 0x90, 0xC5}, zelda3::SpriteRequirementScope::kDungeon,
      0x00A8, 0x4A, {}, &catalog.contracts());
  EXPECT_EQ(rA8_eff[3], 0xB2);

  const auto rA9_eff = zelda3::ApplyLoadTimeSheetOverrides(
      {0xA2, 0x82, 0x90, 0xC5}, zelda3::SpriteRequirementScope::kDungeon,
      0x00A9, 0x4A, {}, &catalog.contracts());
  EXPECT_EQ(rA9_eff[1], 0xB2);

  const auto r131_eff = zelda3::ApplyLoadTimeSheetOverrides(
      {0x92, 0x00, 0x95, 0xC6}, zelda3::SpriteRequirementScope::kDungeon,
      0x0131, 0x51, {}, &catalog.contracts());
  EXPECT_EQ(r131_eff[2], 0x8F);

  // SpriteOamRegistry override-aware GetRequiredSheets honors project catalog.
  const auto req_sheets =
      zelda3::SpriteOamRegistry::GetRequiredSheets(0x00, &catalog, &alt_ctx);
  ASSERT_TRUE(req_sheets.has_value());
  EXPECT_EQ((*req_sheets)[3], static_cast<uint8_t>(0x84 - 0x73));
  EXPECT_EQ((*req_sheets)[2], static_cast<uint8_t>(0xBD - 0x73));
}

TEST(DungeonSpriteAuditsTest, YazeProjectSpriteRequirementsRoundTrip) {
  namespace fs = std::filesystem;
  const fs::path tmp_dir =
      fs::temp_directory_path() / "yaze_l343_project_req_test";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir / "code" / "Data" / "qa", ec);

  const fs::path req_file =
      tmp_dir / "code" / "Data" / "qa" / "sprite_requirements.json";
  {
    std::ofstream out(req_file);
    out << kTestSpriteRequirementsJson;
  }

  project::YazeProject proj;
  proj.name = "TestProj";
  proj.filepath = (tmp_dir / "test.yaze").string();
  proj.code_folder = (tmp_dir / "code").string();
  // Auto-discovery when sprite_requirements_file is empty.
  EXPECT_EQ(fs::path(proj.SpriteRequirementsPath()).lexically_normal(),
            req_file.lexically_normal());

  // Explicit [files] sprite_requirements_file round-trip via .yaze INI.
  const fs::path custom_req = tmp_dir / "custom_req.json";
  proj.sprite_requirements_file = custom_req.string();
  ASSERT_TRUE(proj.Save().ok());

  project::YazeProject loaded;
  ASSERT_TRUE(loaded.Open(proj.filepath).ok());
  EXPECT_EQ(fs::path(loaded.SpriteRequirementsPath()).lexically_normal(),
            custom_req.lexically_normal());

  fs::remove_all(tmp_dir, ec);
}

constexpr char kWhirlpoolCatalog[] = R"json({
  "schema":"oracle.sprite_requirements.v1","sprites":[
    {"id":"0xBA","name":"Whirlpool","kind":"static_sheet","slot":3,
     "allowed_sheets":["0x84"],"scope":"both","overrides":[]},
    {"id":"0x37","name":"Waterfall","kind":"static_sheet","slot":3,
     "allowed_sheets":["0x84"],"scope":"both","overrides":[]}
  ]})json";

TEST(DungeonSpriteAuditsTest, FixedPageNeverExemptsAnUnverifiedWhirlpool) {
  using Status = zelda3::SpriteLoadStatus;
  const auto catalog =
      zelda3::SpriteRequirementsCatalog::ParseJson(kWhirlpoolCatalog);
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  Rom unknown;
  ASSERT_TRUE(unknown.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto ctx =
      zelda3::BuildOverworldSpriteLocationContext(unknown, 0x35, 0x35, 2, 0x39);
  ASSERT_TRUE(ctx.ok()) << ctx.status();
  ctx->effective_sheets[3] = 0xB7;
  auto check = [&](int id) {
    return zelda3::EvaluateSpriteLocationLoad(id, *ctx, &*catalog).status;
  };
  EXPECT_EQ(check(0xBA), Status::kMissingSheet);
  ctx->fixed_whirlpool_draw = true;
  EXPECT_EQ(check(0xBA), Status::kExemptPage0);
  EXPECT_EQ(check(0x37), Status::kMissingSheet);
  const auto fp = zelda3::DescribeSpriteSheetFootprint(0xBA, *ctx, *catalog);
  EXPECT_FALSE(fp.reads.any());
  EXPECT_FALSE(fp.writes.any());
  EXPECT_NE(fp.limitation.find("$7A"), std::string::npos);
  ctx->scope = zelda3::SpriteRequirementScope::kDungeon;
  EXPECT_EQ(check(0xBA), Status::kMissingSheet);
  ctx->effective_sheets[3] = 0x84;
  EXPECT_EQ(check(0xBA), Status::kSatisfied);
}

TEST(DungeonSpriteAuditsTest, WhirlpoolDrawDependsOnDispatchPageAndCharacter) {
  const char* file = std::getenv("YAZE_TEST_WHIRLPOOL_ROM");
  if (!file || !*file)
    GTEST_SKIP()
        << "Set YAZE_TEST_WHIRLPOOL_ROM to a measured Oracle cartridge";
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(file).ok());
  auto verified = [](const Rom& cart, int area, int phase, int group,
                     bool enabled = true) {
    auto ctx = zelda3::BuildOverworldSpriteLocationContext(
        cart, area, area, phase, group, {}, enabled);
    EXPECT_TRUE(ctx.ok()) << ctx.status();
    return ctx.ok() && ctx->fixed_whirlpool_draw;
  };
  EXPECT_TRUE(verified(rom, 0x0F, 1, 3));
  EXPECT_TRUE(verified(rom, 0x0F, 2, 3));
  EXPECT_TRUE(verified(rom, 0x35, 2, 0x0E));
  EXPECT_TRUE(verified(rom, 0x35, 2, 0x39));
  EXPECT_FALSE(verified(rom, 0x1B, 2, 0x39));
  EXPECT_FALSE(verified(rom, 0x35, 1, 0x39));
  EXPECT_FALSE(verified(rom, 0x35, 2, 0x39, false));
  EXPECT_FALSE(verified(rom, 0x0F, 2, 4));
  for (const auto address :
       {0x1E8BB5, 0x0DB85C, 0x0DB413, 0x1EEE56, 0x1EEE5A, 0x1EEED2, 0x06DBF0,
        0x06DC10, 0x06DBBE, 0x06DAE3}) {
    auto bytes = rom.vector();
    const size_t pc = SnesToPc(address);
    ASSERT_LT(pc, bytes.size());
    bytes[pc] ^= 1;
    Rom changed;
    ASSERT_TRUE(changed.LoadFromData(bytes).ok());
    EXPECT_FALSE(verified(changed, 0x35, 2, 0x39)) << std::hex << address;
  }
}

TEST(DungeonSpriteAuditsTest, OverworldSpriteLoadAuditSyntheticRom) {
  namespace fs = std::filesystem;
  const fs::path tmp_dir =
      fs::temp_directory_path() / "yaze_l343_ow_audit_test";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir, ec);
  const fs::path req_path = tmp_dir / "sprite_requirements.json";
  {
    std::ofstream out(req_path);
    out << kTestSpriteRequirementsJson;
  }

  // Build a minimal 2MB ZSv3 synthetic ROM.
  std::vector<uint8_t> data(0x200000, 0x00);
  data[0x140145] = 0x03;  // ZSCustomOverworld v3 marker
  // Identity parent table at kOverworldMapParentIdExpanded (0x140998) for 160 maps.
  for (int m = 0; m < 160; ++m) {
    data[zelda3::kOverworldMapParentIdExpanded + m] = static_cast<uint8_t>(m);
  }
  // Empty 0xFF sprite list at 0x4CB41 (SNES $09:CB41 -> ptr 0xCB41).
  data[0x4CB41] = 0xFF;
  constexpr uint16_t kEmptyPtr = 0xCB41;
  // Expanded pointer tables at 0x141438, 0x141578, 0x1416B8 (160 entries each).
  const int tables[3] = {0x141438, 0x141578, 0x1416B8};
  for (int st = 0; st < 3; ++st) {
    for (int m = 0; m < 160; ++m) {
      data[tables[st] + m * 2] = kEmptyPtr & 0xFF;
      data[tables[st] + m * 2 + 1] = (kEmptyPtr >> 8) & 0xFF;
    }
  }

  // Map 0x00 Phase 0: spr_gfx = 0x01 -> slot 3 = 0x84 (raw 0x11).
  // Sprite list at 0x4CB50 ($09:CB50): Raven (0x00) + OW Overlord (0xF4).
  data[zelda3::kOverworldSpriteset + 0x00] = 0x01;
  data[zelda3::kSpriteBlocksetTablePc + 0x01 * 4 + 3] = 0x11;  // 0x73+0x11=0x84
  data[0x4CB50] = 0x04;
  data[0x4CB51] = 0x08;
  data[0x4CB52] = 0x00;  // Raven
  data[0x4CB53] = 0x05;
  data[0x4CB54] = 0x09;
  data[0x4CB55] = 0xF4;  // OW Overlord (must be skipped)
  data[0x4CB56] = 0xFF;
  data[tables[0] + 0x00 * 2] = 0x50;
  data[tables[0] + 0x00 * 2 + 1] = 0xCB;

  // Map 0x00 Phase 1: spr_gfx = 0x02 -> slot 1 = 0x85 (wrong slot for Vulture 0x01!).
  // Sprite list at 0x4CB60 ($09:CB60): Vulture (0x01).
  data[zelda3::kOverworldSpriteset + 0x00 + 0x40] = 0x02;
  data[zelda3::kSpriteBlocksetTablePc + 0x02 * 4 + 1] =
      0x12;  // 0x73+0x12=0x85 in slot 1
  data[0x4CB60] = 0x06;
  data[0x4CB61] = 0x0A;
  data[0x4CB62] = 0x01;  // Vulture (requires slot 3 = 0x85)
  data[0x4CB63] = 0xFF;
  data[tables[1] + 0x00 * 2] = 0x60;
  data[tables[1] + 0x00 * 2 + 1] = 0xCB;

  // Map 0x40 Phase 0: spr_gfx = 0x18 -> slot 0 = 0x89 (raw 0x16), EonOwl (0x0A) present ->
  // load-time override maps slot 0 to 0xB5 so EonOwl passes!
  data[zelda3::kOverworldSpriteset + 0x40 + 0x80] = 0x18;
  data[zelda3::kSpriteBlocksetTablePc + 0x18 * 4 + 0] = 0x16;  // 0x73+0x16=0x89
  data[0x4CB70] = 0x02;
  data[0x4CB71] = 0x03;
  data[0x4CB72] = 0x0A;  // EonOwl
  data[0x4CB73] = 0xFF;
  data[tables[0] + 0x40 * 2] = 0x70;
  data[tables[0] + 0x40 * 2 + 1] = 0xCB;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  OverworldSpriteLoadAuditCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--requirements=" + req_path.string(), "--only-issues", "--format=json"},
      &rom, &out);
  ASSERT_TRUE(status.ok()) << status;

  const auto doc = nlohmann::json::parse(out, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << out;
  EXPECT_EQ(doc["requirements_source"].get<std::string>(), "project_json");
  EXPECT_EQ(doc["map_capacity"].get<int>(), 160);
  EXPECT_EQ(doc["missing_gfx_area_phases"].get<int>(), 1);
  EXPECT_EQ(doc["missing_gfx_placements"].get<int>(), 1);
  EXPECT_EQ(doc["unmapped_placements"].get<int>(), 0);
  ASSERT_EQ(doc["findings"].size(), 1u);
  EXPECT_EQ(doc["findings"][0]["id"].get<std::string>(),
            "overworld_sprite_missing_gfx");
  EXPECT_EQ(doc["findings"][0]["finding_key"].get<std::string>(),
            "overworld_sprite_load_audit.missing_gfx.m00.p1.i0.s01");
  EXPECT_EQ(doc["findings"][0]["jump_target"]["kind"].get<std::string>(),
            "overworld");
  EXPECT_EQ(doc["findings"][0]["jump_target"]["id"].get<int>(), 0);

  // Verify Map 0x00 Phase 0 skipped the overlord and passed cleanly.
  std::string p0_out;
  ASSERT_TRUE(handler
                  .Run({"--requirements=" + req_path.string(), "--map=0x00",
                        "--state=0", "--format=json"},
                       &rom, &p0_out)
                  .ok());
  const auto p0_doc = nlohmann::json::parse(p0_out, nullptr, false);
  ASSERT_FALSE(p0_doc.is_discarded());
  ASSERT_EQ(p0_doc["areas"].size(), 1u);
  EXPECT_EQ(p0_doc["areas"][0]["sprite_count"].get<int>(), 1);
  EXPECT_EQ(p0_doc["areas"][0]["overlord_count"].get<int>(), 1);
  EXPECT_TRUE(p0_doc["findings"].empty());

  // Verify Map 0x40 Phase 0 satisfied EonOwl via load-time override.
  std::string m40_out;
  ASSERT_TRUE(handler
                  .Run({"--requirements=" + req_path.string(), "--map=0x40",
                        "--state=0", "--format=json"},
                       &rom, &m40_out)
                  .ok());
  const auto m40_doc = nlohmann::json::parse(m40_out, nullptr, false);
  ASSERT_FALSE(m40_doc.is_discarded());
  EXPECT_TRUE(m40_doc["findings"].empty());
  EXPECT_EQ(m40_doc["areas"][0]["effective_sheets"][0].get<std::string>(),
            "0xB5");

  // A sparse uploader is neither a full-slot overwrite nor automatically
  // safe. Prove an exact intersection, a disjoint reader and unknown tiles.
  rom.mutable_vector().at(0x4CB55) = 0xA9;
  const auto run_mask = [&](std::string_view tile) {
    auto rules = nlohmann::json::parse(
        R"json({"schema":"oracle.sprite_requirements.v1","sprites":[
      {"id":"0x00","name":"Raven","kind":"static_sheet","slot":3,"allowed_sheets":["0x84"]},
      {"id":"0xA9","name":"Wolfos","kind":"dynamic_vram",
       "dynamic_vram":{"vram_slots":[3],"tiles":["0xC1","0xC2"],"full_slots":[]}}]})json");
    if (!tile.empty())
      rules["sprites"][0]["specific_tiles"] = nlohmann::json::array(
          {{{"slot", 3},
            {"tiles", nlohmann::json::array({std::string(tile)})}}});
    {
      std::ofstream os(req_path);
      os << rules;
    }
    std::string output;
    EXPECT_TRUE(
        handler
            .Run({"--requirements=" + req_path.string(), "--only-issues",
                  "--map=0", "--state=0", "--format=json"},
                 &rom, &output)
            .ok());
    return nlohmann::json::parse(output, nullptr, false);
  };
  auto hit = run_mask("0xC1");
  ASSERT_EQ(hit["areas"].size(), 1u);
  EXPECT_EQ(hit["slot_overwrite_count"], 0);
  EXPECT_EQ(hit["dynamic_vram_conflicts"], 1);
  EXPECT_EQ(hit["areas"][0]["dynamic_vram_conflicts"][0]["overlapping_tiles"],
            nlohmann::json::array({"0xC1"}));
  EXPECT_EQ(hit["findings"][0]["id"], "overworld_sprite_dynamic_vram_overlap");
  auto safe = run_mask("0xE4");
  EXPECT_EQ(safe["dynamic_vram_conflicts"], 0);
  EXPECT_TRUE(safe["areas"].empty());
  auto unknown = run_mask("");
  ASSERT_EQ(unknown["dynamic_vram_conflicts"], 1);
  EXPECT_EQ(unknown["areas"][0]["dynamic_vram_conflicts"][0]["basis"],
            "unknown_tiles");
  fs::remove_all(tmp_dir, ec);
}

TEST(DungeonSpriteAuditsTest, AuditSpriteLoadsHonorsProjectCatalogSlotRules) {
  auto catalog_or =
      zelda3::SpriteRequirementsCatalog::ParseJson(kTestSpriteRequirementsJson);
  ASSERT_TRUE(catalog_or.ok());

  RoomSpriteLoadInput room;
  room.room_id = 0x0010;
  room.spriteset = 0x05;
  room.effective_spr_gfx = 0x45;
  // Slot 1 has 0x85 (raw 0x12), Slot 3 is 0x00 -> Vulture (0x01) must fail!
  room.spriteset_values = {0x00, 0x12, 0x4A, 0x00};  // slot 2 = 0xBD
  room.sprite_placements = {
      EncounterSprite{0x00, 4, 5, false,
                      0},  // Raven: alt_slot slot 2 = 0xBD -> OK
      EncounterSprite{0x01, 6, 7, false, 0},  // Vulture: slot 3 != 0x85 -> FAIL
      EncounterSprite{0x03, 8, 9, false, 0},  // Portal: page0 -> OK
      EncounterSprite{0x0C, 1, 2, true, 0},   // Overlord -> skipped
  };

  const auto reports = AuditSpriteLoads({room}, nullptr, {}, &*catalog_or);
  ASSERT_EQ(reports.size(), 1u);
  EXPECT_TRUE(reports[0].missing_gfx);
  EXPECT_EQ(reports[0].sprite_count, 3);
  ASSERT_EQ(reports[0].placement_issues.size(), 1u);
  EXPECT_EQ(reports[0].placement_issues[0].sprite_id, 0x01);
  EXPECT_EQ(reports[0].placement_issues[0].required_slot, 3);
  EXPECT_EQ(reports[0].placement_issues[0].diagnostic_code, "SPR-GFX-001");
}

TEST(DungeonSpriteAuditsTest, WorldGateAndDynamicVramSlotOverlap) {
  constexpr const char* kCatalogJson = R"json({
    "schema": "oracle.sprite_requirements.v1",
    "sprites": [
      {
        "id": "0x47",
        "name": "TorchFreezeSlug",
        "kind": "dynamic_vram",
        "world_gate": "0x40",
        "dynamic_vram": { "reads_slots": [], "vram_slots": [1] }
      },
      {
        "id": "0x49",
        "name": "Caromadillo",
        "kind": "dynamic_vram",
        "world_gate": "0x40",
        "dynamic_vram": { "reads_slots": [], "vram_slots": [1] }
      },
      {
        "id": "0x4C",
        "name": "Geldman",
        "kind": "static_sheet",
        "slot": 2,
        "allowed_sheets": ["0x85"]
      },
      {
        "id": "0x91",
        "name": "StalfosKnight",
        "kind": "static_sheet",
        "slot": 1,
        "allowed_sheets": ["0x93"]
      }
    ]
  })json";

  // Invalid world_gate must fail closed.
  EXPECT_FALSE(zelda3::SpriteRequirementsCatalog::ParseJson(R"json({
    "schema": "oracle.sprite_requirements.v1",
    "sprites": [
      { "id": "0x49", "kind": "dynamic_vram", "world_gate": "0x140" }
    ]
  })json")
                   .ok());

  auto catalog_or = zelda3::SpriteRequirementsCatalog::ParseJson(kCatalogJson);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();

  // Room 0x034 (LW 0x00) holding $49 -> world_gate_issue, no VRAM conflict.
  RoomSpriteLoadInput lw_room;
  lw_room.room_id = 0x034;
  lw_room.spriteset = 0x01;
  lw_room.effective_spr_gfx = 0x41;
  lw_room.spriteset_values = {0x00, 0x20, 0x12,
                              0x00};  // slot 1=0x93, slot 2=0x85
  lw_room.saved_world = 0x00;
  lw_room.reaching_worlds = {0x00};
  lw_room.sprite_placements = {EncounterSprite{0x49, 20, 5, false, 0}};

  // Room 0x014 (DW 0x40) holding $47 + $91 -> no world_gate issue, slot-1 overlap.
  RoomSpriteLoadInput dw_conflict;
  dw_conflict.room_id = 0x014;
  dw_conflict.spriteset = 0x26;
  dw_conflict.effective_spr_gfx = 0x66;
  dw_conflict.spriteset_values = {0x00, 0x20, 0x12, 0x00};
  dw_conflict.saved_world = 0x40;
  dw_conflict.reaching_worlds = {0x40};
  dw_conflict.sprite_placements = {
      EncounterSprite{0x47, 10, 10, false, 0},
      EncounterSprite{0x91, 14, 10, false, 0},
  };

  // Room 0x015 (DW 0x40) holding $47 + $4C (slot 2) -> clean control.
  RoomSpriteLoadInput dw_clean;
  dw_clean.room_id = 0x015;
  dw_clean.spriteset = 0x26;
  dw_clean.effective_spr_gfx = 0x66;
  dw_clean.spriteset_values = {0x00, 0x20, 0x12, 0x00};
  dw_clean.saved_world = 0x40;
  dw_clean.reaching_worlds = {0x40};
  dw_clean.sprite_placements = {
      EncounterSprite{0x47, 10, 10, false, 0},
      EncounterSprite{0x4C, 14, 10, false, 0},
  };

  const auto reports = AuditSpriteLoads({lw_room, dw_conflict, dw_clean},
                                        nullptr, {}, &*catalog_or);
  ASSERT_EQ(reports.size(), 3u);

  // 0x014
  EXPECT_EQ(reports[0].room_id, 0x014);
  EXPECT_TRUE(reports[0].world_gate_issues.empty());
  ASSERT_EQ(reports[0].dynamic_vram_conflicts.size(), 1u);
  EXPECT_EQ(reports[0].dynamic_vram_conflicts[0].slot, 1);
  EXPECT_EQ(reports[0].dynamic_vram_conflicts[0].dynamic_sprite_id, 0x47);
  EXPECT_EQ(reports[0].dynamic_vram_conflicts[0].static_sprite_id, 0x91);

  // 0x015
  EXPECT_EQ(reports[1].room_id, 0x015);
  EXPECT_TRUE(reports[1].world_gate_issues.empty());
  EXPECT_TRUE(reports[1].dynamic_vram_conflicts.empty());

  // 0x034
  EXPECT_EQ(reports[2].room_id, 0x034);
  EXPECT_TRUE(reports[2].dynamic_vram_conflicts.empty());
  ASSERT_EQ(reports[2].world_gate_issues.size(), 1u);
  EXPECT_EQ(reports[2].world_gate_issues[0].sprite_id, 0x49);
  EXPECT_EQ(reports[2].world_gate_issues[0].required_world, 0x40);
  EXPECT_EQ(reports[2].world_gate_issues[0].room_world, 0x00);
}

TEST(DungeonSpriteAuditsTest, OverrideDynamicVramExemptsAndChecksConflicts) {
  constexpr const char* kCatalogJson = R"json({
    "schema": "oracle.sprite_requirements.v1",
    "sprites": [
      {
        "id": "0xB4",
        "name": "NightPoe",
        "kind": "static_sheet",
        "slot": 3,
        "allowed_sheets": ["0xEA"],
        "scope": "both",
        "overrides": [
          {
            "when": { "scope": "dungeon" },
            "name": "NightPoe",
            "dynamic_vram": {
              "reads_slots": [],
              "vram_slots": [3],
              "tiles": ["0xEC", "0xED", "0xEE", "0xEF"]
            }
          }
        ]
      },
      {
        "id": "0x1E",
        "name": "CrystalSwitch",
        "kind": "static_sheet",
        "slot": 3,
        "allowed_sheets": ["0xC5"],
        "scope": "both"
      }
    ]
  })json";

  auto catalog_or = zelda3::SpriteRequirementsCatalog::ParseJson(kCatalogJson);
  ASSERT_TRUE(catalog_or.ok()) << catalog_or.status();

  // OW keeps the top-level static_sheet rule (requires 0xEA in slot 3).
  zelda3::SpriteLocationContext ow_ctx;
  ow_ctx.scope = zelda3::SpriteRequirementScope::kOverworld;
  ow_ctx.context_id = 0xA6;
  ow_ctx.effective_sheets = {0x00, 0x00, 0x00, 0x00};
  const auto ow_eval =
      zelda3::EvaluateSpriteLocationLoad(0xB4, ow_ctx, &*catalog_or);
  EXPECT_EQ(ow_eval.status, zelda3::SpriteLoadStatus::kMissingSheet);
  ASSERT_TRUE(ow_eval.expected_primary.has_value());
  EXPECT_EQ(ow_eval.expected_primary->allowed_sheets,
            (std::vector<uint8_t>{0xEA}));

  // Dungeon room with NightPoe + CrystalSwitch -> no missing 0xEA, but flags
  // slot-3 dynamic VRAM overlap against CrystalSwitch.
  RoomSpriteLoadInput conflict_room;
  conflict_room.room_id = 0x0BE;
  conflict_room.spriteset = 0x26;
  conflict_room.effective_spr_gfx = 0x66;
  conflict_room.spriteset_values = {0x00, 0x00, 0x00, 0x52};  // slot 3 = 0xC5
  conflict_room.sprite_placements = {
      EncounterSprite{0xB4, 8, 8, false, 0},
      EncounterSprite{0x1E, 12, 8, false, 0},
  };

  // Dungeon room with only NightPoe -> clean (0 missing, 0 conflict).
  RoomSpriteLoadInput clean_room;
  clean_room.room_id = 0x0D1;
  clean_room.spriteset = 0x1D;
  clean_room.effective_spr_gfx = 0x5D;
  clean_room.spriteset_values = {0x00, 0x00, 0x00, 0x52};
  clean_room.sprite_placements = {EncounterSprite{0xB4, 8, 8, false, 0}};

  const auto reports =
      AuditSpriteLoads({conflict_room, clean_room}, nullptr, {}, &*catalog_or);
  ASSERT_EQ(reports.size(), 2u);

  EXPECT_EQ(reports[0].room_id, 0x0BE);
  EXPECT_TRUE(reports[0].placement_issues.empty());
  ASSERT_EQ(reports[0].dynamic_vram_conflicts.size(), 1u);
  EXPECT_EQ(reports[0].dynamic_vram_conflicts[0].slot, 3);
  EXPECT_EQ(reports[0].dynamic_vram_conflicts[0].dynamic_sprite_id, 0xB4);
  EXPECT_EQ(reports[0].dynamic_vram_conflicts[0].static_sprite_id, 0x1E);

  EXPECT_EQ(reports[1].room_id, 0x0D1);
  EXPECT_TRUE(reports[1].placement_issues.empty());
  EXPECT_TRUE(reports[1].dynamic_vram_conflicts.empty());
}

TEST(DungeonSpriteAuditsTest, ExemptOverrideStillWritesOnlyItsDeclaredTiles) {
  const auto catalog = zelda3::SpriteRequirementsCatalog::ParseJson(R"json({
    "schema":"oracle.sprite_requirements.v1", "sprites":[
      {"id":"0xAE","name":"SeaUrchin","scope":"ow","kind":"static_sheet",
       "slot":3,"allowed_sheets":["0x8C"],"overrides":[
         {"when":{"scope":"dungeon","context_ids":["0x34","0x35"]},
          "name":"SeaUrchin_D4","exempt":true,
          "dynamic_vram":{"reads_slots":[],"vram_slots":[3],
                          "tiles":["0xCC","0xCD","0xCE","0xCF","0xDC","0xDD","0xDE","0xDF"]}}]},
      {"id":"0x1E","name":"Switch","scope":"both","kind":"static_sheet","slot":3,"allowed_sheets":["0xC6"]},
      {"id":"0xB1","name":"Puffstool","scope":"both","kind":"dynamic_vram",
       "dynamic_vram":{"full_slots":[3]},"overrides":[
         {"when":{"scope":"dungeon","context_ids":["0x91"]},"exempt":true,"name":"Pipe"}]}
    ]})json");
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  zelda3::SpriteLocationContext ctx;
  ctx.scope = zelda3::SpriteRequirementScope::kDungeon;
  ctx.context_id = 0x34;
  ctx.effective_sheets = {0, 0, 0, 0xC6};
  const auto footprint =
      zelda3::DescribeSpriteSheetFootprint(0xAE, ctx, *catalog);
  EXPECT_EQ(footprint.load.status, zelda3::SpriteLoadStatus::kExemptDynamic);
  EXPECT_EQ(footprint.load.resolved_name, "SeaUrchin_D4");
  EXPECT_EQ(footprint.writes.count(), 8u);
  EXPECT_TRUE(footprint.writes[0xCC] && footprint.writes[0xDF]);
  EXPECT_FALSE(footprint.writes[0xE4]);
  const std::array<uint8_t, 2> actors = {0xAE, 0x1E};
  auto conflicts = zelda3::FindDynamicVramSlotConflicts(actors, ctx, &*catalog);
  ASSERT_EQ(conflicts.size(), 1u);
  EXPECT_EQ(conflicts[0].dynamic_sprite_name, "SeaUrchin_D4");
  ctx.context_id = 0x36;
  EXPECT_TRUE(
      zelda3::FindDynamicVramSlotConflicts(actors, ctx, &*catalog).empty());
  EXPECT_FALSE(
      zelda3::DescribeSpriteSheetFootprint(0xAE, ctx, *catalog).writes.any());
  ctx.scope = zelda3::SpriteRequirementScope::kOverworld;
  ctx.context_id = 0x34;
  EXPECT_FALSE(zelda3::EvaluateSpriteLocationLoad(0xAE, ctx, &*catalog).ok());
  EXPECT_FALSE(
      zelda3::DescribeSpriteSheetFootprint(0xAE, ctx, *catalog).writes.any());
  ctx.scope = zelda3::SpriteRequirementScope::kDungeon;
  const std::array<uint8_t, 2> mushroom = {0xB1, 0x1E};
  EXPECT_EQ(
      zelda3::FindDynamicVramSlotConflicts(mushroom, ctx, &*catalog).size(),
      1u);
  ctx.context_id = 0x91;
  EXPECT_TRUE(
      zelda3::FindDynamicVramSlotConflicts(mushroom, ctx, &*catalog).empty());
  EXPECT_FALSE(
      zelda3::DescribeSpriteSheetFootprint(0xB1, ctx, *catalog).writes.any());
}

TEST(DungeonSpriteAuditsTest, InvalidUploadSlotsAreNeverAnExemption) {
  for (const std::string slots : {"[4]", "\"3\"", "[256]"}) {
    const auto catalog = zelda3::SpriteRequirementsCatalog::ParseJson(
        R"json({"schema":"oracle.sprite_requirements.v1","sprites":[
      {"id":"0xAE","name":"SeaUrchin","scope":"both","kind":"static_sheet",
       "slot":3,"allowed_sheets":["0x8C"],"overrides":[
          {"when":{"scope":"dungeon"},"exempt":true,"dynamic_vram":{"vram_slots":)json" +
        slots + "}}]}]}");
    EXPECT_FALSE(catalog.ok()) << slots;
  }
}

TEST(DungeonSpriteAuditsTest, DungeonWebDispatchKeepsRealGateChecks) {
  auto catalog = zelda3::SpriteRequirementsCatalog::ParseJson(R"json({
    "schema":"oracle.sprite_requirements.v1","sprites":[
    {"id":"0xB7","name":"DungeonWeb","kind":"page0","scope":"both",
     "overrides":[{"when":{"scope":"dungeon"},"name":"MinecartGate",
                   "slot":1,"allowed_sheets":["0x82"]}]}]})json");
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  RoomSpriteLoadInput room;
  room.room_id = 0xCE;
  room.spriteset_ok = true;
  room.spriteset_values = {0, 0x20, 0, 0};
  for (const int subtype : {0, 1, 2, 5, 6}) {
    room.sprite_placements.push_back(
        {0xB7, subtype, 5, false, 0, static_cast<uint8_t>(subtype)});
  }
  const auto result = AuditSpriteLoads({room}, nullptr, {}, &*catalog);
  ASSERT_EQ(result.size(), 1u);
  ASSERT_EQ(result[0].placement_issues.size(), 2u);
  EXPECT_EQ(result[0].placement_issues[0].x, 5);
  EXPECT_EQ(result[0].placement_issues[1].x, 6);
  room.spriteset_values[1] = 0x0F;
  EXPECT_FALSE(AuditSpriteLoads({room}, nullptr, {}, &*catalog)[0].missing_gfx);
  room.spriteset_values[1] = 0x20;
  room.room_id = 0xBB;
  EXPECT_FALSE(AuditSpriteLoads({room}, nullptr, {}, &*catalog)[0].missing_gfx);
}

TEST(DungeonSpriteAuditsTest, SubtypeRulesArePerPlacementIncludingSharedIds) {
  const auto parse = [](std::string_view values) {
    return zelda3::SpriteRequirementsCatalog::ParseJson(
        std::string(R"json({"schema":"oracle.sprite_requirements.v1","sprites":[
       {"id":"0xB7","name":"DungeonWeb","kind":"page0","scope":"both",
        "overrides":[{"when":{"scope":"dungeon","subtypes":)json") +
        std::string(values) +
        R"json(},"name":"MinecartGate","slot":1,"allowed_sheets":["0x82"]}]},
       {"id":"0x44","name":"Fixed","kind":"page0","scope":"both",
        "overrides":[{"when":{"scope":"dungeon","subtypes":[1]},"name":"Marker","slot":2,"allowed_sheets":["0x87"]}]},
       {"id":"0x45","name":"Upload","kind":"dynamic_vram","scope":"both",
        "dynamic_vram":{"vram_slots":[1,2],"full_slots":[1,2]}}]})json");
  };
  for (const auto* values : {"null", "[]", "32", "[-1]", "[32]", "[true]"}) {
    EXPECT_FALSE(parse(values).ok()) << values;
  }
  auto rules = parse(R"([5,"0x06"])");
  ASSERT_TRUE(rules.ok()) << rules.status();
  RoomSpriteLoadInput room;
  room.room_id = 0xCE;
  room.spriteset_ok = true;
  room.spriteset_values = {0, 0x20, 0x20, 0};
  room.sprite_placements = {
      {0xB7, 2, 5, false, 0, 0}, {0x44, 3, 5, false, 0, 1},
      {0x45, 4, 5, false, 0, 0}, {0xB7, 6, 5, false, 0, 6},
      {0xB7, 7, 5, false, 0, 5}, {0x44, 8, 5, false, 0, 0}};
  const auto audit = [&]() {
    return AuditSpriteLoads({room}, nullptr, {}, &*rules).at(0);
  };
  auto mixed = audit();
  ASSERT_EQ(mixed.placement_issues.size(), 3u);
  EXPECT_EQ(mixed.placement_issues[0].sprite_name, "Marker");
  EXPECT_EQ(mixed.placement_issues[1].x, 6);
  EXPECT_EQ(mixed.placement_issues[2].x, 7);
  room.spriteset_values = {0, 0x0F, 0x14, 0};
  auto loaded = audit();
  EXPECT_FALSE(loaded.missing_gfx);
  EXPECT_EQ(loaded.slot_overwrites.size(), 3u);
  EXPECT_EQ(loaded.dynamic_vram_conflicts.size(), 2u);
  room.room_id = 0xBB;
  EXPECT_EQ(audit().slot_overwrites.size(), 1u);
  room.room_id = 0xCE;
  room.sprite_placements.erase(room.sprite_placements.begin() + 1,
                               room.sprite_placements.end() - 1);
  room.spriteset_values = {0, 0x20, 0x20, 0};
  EXPECT_FALSE(audit().missing_gfx);
}

TEST(DungeonSpriteAuditsTest, BeamUsesAnotherSlotWhileAlternateDoesNot) {
  const auto rules = R"json({
    "schema":"oracle.sprite_requirements.v1","sprites":[
     {"id":"0xB4","name":"Transfer","kind":"dynamic_vram","scope":"both",
      "dynamic_vram":{"vram_slots":[3],"tiles":["0xC5"]}},
     {"id":"0x9B","name":"Wizard","kind":"static_sheet","scope":"both",
      "slot":2,"allowed_sheets":["0x98"],"specific_tiles":[
      {"slot":2,"tiles":["0x86"]},{"slot":3,"tiles":["0xC5","0xD2"],"additional_read":true}]},
     {"id":"0x2C","name":"Alternate","kind":"static_sheet","scope":"both",
      "slot":3,"allowed_sheets":["0xAB"],"alt_slot":{"slot":1,"allowed_sheets":["0xAB"]},
      "specific_tiles":[{"slot":1,"tiles":["0x45"]},{"slot":3,"tiles":["0xC5"]}]}]})json";
  const auto check = [&](const std::string& doc, size_t count) {
    auto catalog = zelda3::SpriteRequirementsCatalog::ParseJson(doc);
    ASSERT_TRUE(catalog.ok()) << catalog.status();
    zelda3::SpriteLocationContext ctx;
    ctx.effective_sheets = {0, 0xAB, 0x98, 0xC5};
    const std::array<uint8_t, 3> ids = {0xB4, 0x9B, 0x2C};
    const auto rows = zelda3::FindDynamicVramSlotConflicts(ids, ctx, &*catalog);
    ASSERT_EQ(rows.size(), count);
    if (!count)
      return;
    EXPECT_EQ(rows.front().static_sprite_id, 0x9B);
    EXPECT_EQ(rows.front().slot, 3);
    EXPECT_EQ(rows.front().overlapping_tiles, std::vector<uint8_t>{0xC5});
  };
  check(rules, 1);
  std::string other(rules);
  other.replace(other.find("0xC5"), 4, "0xF6");
  check(other, 0);
  other.replace(other.find("0xD2"), 4, "0x42");
  EXPECT_FALSE(zelda3::SpriteRequirementsCatalog::ParseJson(other).ok());
}

TEST(DungeonSpriteAuditsTest, SparseUploadSkipsOnlyProvenDisjointStaticReads) {
  auto catalog = zelda3::SpriteRequirementsCatalog::ParseJson(R"json({
    "schema":"oracle.sprite_requirements.v1","sprites":[
     {"id":"0xB4","name":"NightPoe","kind":"dynamic_vram","scope":"both",
      "dynamic_vram":{"vram_slots":[3],"tiles":["0xEC","0xED","0xFC","0xFD"]}},
     {"id":"0x1E","name":"Switch","kind":"static_sheet","scope":"both",
      "slot":3,"allowed_sheets":["0xC5"],"specific_tiles":[{"slot":3,"tiles":["0xE4","0xF4"]}]},
     {"id":"0x8A","name":"Control","kind":"static_sheet","scope":"both",
      "slot":3,"allowed_sheets":["0xC5"],"specific_tiles":[{"slot":3,"tiles":["0xE6","0xFD"]}]},
     {"id":"0x36","name":"Unknown","kind":"static_sheet","scope":"both",
      "slot":3,"allowed_sheets":["0xC5"]}]})json");
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  zelda3::SpriteLocationContext ctx;
  ctx.context_id = 0xBE;
  ctx.effective_sheets = {0, 0, 0, 0xC5};
  const std::array<uint8_t, 4> actors = {0xB4, 0x1E, 0x8A, 0x36};
  const auto rows =
      zelda3::FindDynamicVramSlotConflicts(actors, ctx, &*catalog);
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_EQ(rows[0].static_sprite_id, 0x36);
  EXPECT_EQ(rows[1].static_sprite_id, 0x8A);
  ctx.effective_sheets[3] = 0;
  EXPECT_EQ(zelda3::FindDynamicVramSlotConflicts(actors, ctx, &*catalog).size(),
            3u);
}

TEST(DungeonSpriteAuditsTest,
     NativeMushroomsFollowWorldAndPreservePipeOverride) {
  using World = zelda3::GfxSheetWindowWorld;
  zelda3::SpriteBuildAssignments source;
  source.mushrooms =
      zelda3::SpriteBuildAssignments::MushroomSheets::kWorldSplit;
  const std::array<uint8_t, 4> fd = {0x8A, 0, 0, 0x8A}, f9 = {0x86, 0, 0, 0x86};
  EXPECT_EQ(source.DuplicateMushroomSheet(fd, World::kLightWorld), 0xFD);
  EXPECT_EQ(source.DuplicateMushroomSheet(f9, World::kDungeon), 0xF9);
  EXPECT_FALSE(source.DuplicateMushroomSheet(f9, World::kLightWorld));
  EXPECT_FALSE(source.DuplicateMushroomSheet(fd, World::kDungeon));
  EXPECT_FALSE(source.DuplicateMushroomSheet(fd, World::kSpecialWorld));
  auto catalog = zelda3::SpriteRequirementsCatalog::ParseJson(R"json({
    "schema":"oracle.sprite_requirements.v1","sprites":[
    {"id":"0xB1","name":"Puffstool","kind":"static_sheet","scope":"both",
     "slot":3,"allowed_sheets":["0xF9"],"alt_slot":{"slot":1,"allowed_sheets":["0xF9"]},
     "specific_tiles":[{"slot":0,"tiles":["0x00"]},{"slot":1,"tiles":["0x40"]},{"slot":3,"tiles":["0xC0"]}],
     "overrides":[
       {"when":{"scope":"ow","context_ids":["0x22"]},"slot":0,"allowed_sheets":["0xFD"]},
       {"when":{"scope":"dungeon","context_ids":["0x123"]},"slot":0,"allowed_sheets":["0xF9"]},
       {"when":{"scope":"dungeon","context_ids":["0x91"]},"exempt":true,"name":"Pipe"}
     ]}]})json");
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  zelda3::SpriteLocationContext ctx;
  const auto inspect = [&](std::array<uint8_t, 4> sheets) {
    ctx.raw_sheets = ctx.effective_sheets = sheets;
    return zelda3::DescribeSpriteSheetFootprint(0xB1, ctx, *catalog);
  };
  ctx.context_id = 0x123;
  EXPECT_TRUE(inspect({0xF9, 0, 0, 0}).reads.test(0));
  EXPECT_FALSE(inspect({0xF9, 0, 0, 0xF9}).load.ok());
  ctx.context_id = 0x12;
  EXPECT_TRUE(inspect({0, 0xF9, 0, 0}).reads.test(0x40));
  EXPECT_TRUE(inspect({0, 0, 0, 0xF9}).reads.test(0xC0));
  ctx.context_id = 0x91;
  EXPECT_FALSE(inspect({0xF9, 0, 0, 0xF9}).reads.any());
  ctx.scope = zelda3::SpriteRequirementScope::kOverworld;
  ctx.context_id = 0x22;
  EXPECT_TRUE(inspect({0xFD, 0, 0, 0}).reads.test(0));
  EXPECT_FALSE(inspect({0xFD, 0xFD, 0, 0}).load.ok());
}

TEST(DungeonSpriteAuditsTest, CompilerRowsOnlyPreviewBlankSourceTables) {
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() / "yaze-test-native-sea-rows";
  ASSERT_TRUE(fs::create_directory(root));
  fs::create_directories(root / "Overworld");
  fs::create_directories(root / "Config");
  std::ofstream(root / "Config/module_flags.asm") << "!DISABLE_SPRITES = 0\n";
  std::ofstream(root / "Overworld/custom_gfx.asm")
      << "org $00DC23 ; set 33\n db $74, $75, $76, $44 ; Cove\n"
         "org $00DC27\n db $4B,$2A,$38,$77\n db $48,$49,$0C,$77\n db "
         "$3D,$49,$12,$77\n";
  auto catalog = zelda3::SpriteRequirementsCatalog::ParseJson(
      R"json({"schema":"oracle.sprite_requirements.v1","sprites":[]})json",
      root);
  ASSERT_TRUE(catalog.ok()) << catalog.status();
  auto& contract = catalog->contracts();
  EXPECT_EQ(contract.assignments.RawByte(0x33, 0), 0x74);
  EXPECT_EQ(contract.assignments.RawByte(0x36, 3), 0x77);
  EXPECT_FALSE(contract.assignments.RawByte(0x37, 0));
  auto preview = [&](uint8_t row, std::array<uint8_t, 4> input) {
    return zelda3::ApplyLoadTimeSheetOverrides(
        input, zelda3::SpriteRequirementScope::kOverworld, 0x81, row, {},
        &contract);
  };
  EXPECT_EQ(preview(0x33, {}),
            (std::array<uint8_t, 4>{0xE7, 0xE8, 0xE9, 0xB7}));
  EXPECT_EQ(preview(0x34, {})[3], 0xEA);
  EXPECT_EQ(preview(0x35, {})[3], 0xEA);
  EXPECT_EQ(preview(0x36, {})[3], 0xEA);
  EXPECT_EQ(preview(0x33, {1, 0, 0, 0})[3], 0);
  std::ofstream(root / "Config/module_flags.asm") << "!DISABLE_SPRITES = 1\n";
  EXPECT_FALSE(zelda3::ReadSpriteBuildAssignments(root).RawByte(0x33, 0));
  fs::remove_all(root);
}

TEST(DungeonSpriteAuditsTest, SpriteSlotRequiresAnUnusedRowForExplicitWorld) {
  const char* file = std::getenv("YAZE_TEST_UNUSED_SPRITE_PROJECT");
  if (!file || !*file)
    GTEST_SKIP() << "Set YAZE_TEST_UNUSED_SPRITE_PROJECT to a disposable "
                    "Oracle project with row $37 free";
  project::YazeProject project;
  ASSERT_TRUE(project.Open(file).ok());
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromFile(project.GetAbsolutePath(project.rom_filename)).ok());
  rom.EnableExperimentalPageTile16();
  const auto before = rom.vector();
  auto inspect = [&](std::string row, std::string expected, std::string world,
                     std::string& report) {
    SpritesetSlotCommandHandler handler;
    std::vector<std::string> args = {"--format=json",
                                     "--project-context",
                                     file,
                                     "--row",
                                     row,
                                     "--slot",
                                     "0",
                                     "--expect-raw",
                                     expected,
                                     "--sheet",
                                     "0xB0"};
    if (!world.empty())
      args.push_back("--world=" + world);
    report.clear();
    return handler.Run(args, &rom, &report);
  };
  std::string report;
  EXPECT_FALSE(inspect("0x37", "0x00", "", report).ok());
  EXPECT_FALSE(inspect("0x37", "0x00", "9", report).ok());
  EXPECT_FALSE(inspect("0x37", "0x01", "0", report).ok());
  // $40 has two room consumers, even though neither appears in the audit roster.
  EXPECT_FALSE(inspect("0x40", "0x47", "0", report).ok());
  const auto ready = inspect("0x37", "0x00", "0", report);
  ASSERT_TRUE(ready.ok()) << ready;
  const auto parsed = nlohmann::json::parse(report);
  EXPECT_EQ(parsed.at("unused_row_world"), 0);
  EXPECT_TRUE(parsed.at("shared_users").empty());
  EXPECT_FALSE(parsed.contains("review_plan"));
  EXPECT_EQ(parsed.at("changed_bytes"), 1);
  EXPECT_EQ(parsed.at("dry_run"), true);
  EXPECT_TRUE(before == rom.vector());

  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() / "yaze-sprite-plan-verify";
  ASSERT_TRUE(fs::create_directory(root));
  const auto plan = root / "plan.json", output = root / "private.sfc";
  {
    SpritesetSlotCommandHandler handler;
    auto review = [&](std::vector<std::string> extra) {
      std::vector<std::string> args = {"--format=json", "--inspect",
                                       "--project-context", file};
      args.insert(args.end(), extra.begin(), extra.end());
      report.clear();
      return handler.Run(args, &rom, &report);
    };
    ASSERT_TRUE(review({"--row", "0x78"}).ok()) << report;
    const auto rows = nlohmann::json::parse(report).at("rows");
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(rows[0].at("saved_row"), "0E0F1850");
    EXPECT_EQ(rows[0].at("build_row"), rows[0].at("saved_row"));
    EXPECT_TRUE(rows[0].at("source_slots").empty());
    ASSERT_EQ(rows[0].at("shared_users").size(), 1);
    EXPECT_EQ(rows[0].at("shared_users")[0].at("room"), "0x123");
    ASSERT_TRUE(review({}).ok()) << report;
    const auto assigned = nlohmann::json::parse(report);
    EXPECT_EQ(assigned.at("changed_bytes"), 0);
    const auto& overrides = assigned.at("rows");
    const auto it =
        std::find_if(overrides.begin(), overrides.end(),
                     [](const auto& row) { return row.at("row") == "0x6B"; });
    ASSERT_NE(it, overrides.end());
    EXPECT_EQ(it->at("source_slots"), nlohmann::json::array({1}));
    EXPECT_FALSE(it->at("shared_users").empty());
    EXPECT_EQ(it->at("build_row").get<std::string>().substr(2, 2), "3D");
    ASSERT_TRUE(review({"--row=all"}).ok()) << report;
    const auto full = nlohmann::json::parse(report);
    const auto& all_rows = full.at("rows");
    ASSERT_EQ(all_rows.size(), zelda3::kNumSpritesets);
    EXPECT_EQ(all_rows.front().at("row"), "0x00");
    EXPECT_EQ(all_rows.back().at("row"), "0x8F");
    EXPECT_EQ(all_rows[0x78], rows.front());
    EXPECT_EQ(all_rows[0x6B], *it);
    EXPECT_TRUE(all_rows[0x37].at("shared_users").empty());
    EXPECT_EQ(all_rows[0x40].at("shared_users").size(), 2);
    const auto layout = zelda3::ResolveDungeonRoomLayout(rom.vector());
    ASSERT_TRUE(layout.ok());
    EXPECT_EQ(full.at("room_count"), layout->room_count);
    size_t room_count = full.at("unresolved_rooms").size();
    size_t phase_count = full.at("unresolved_phases").size();
    for (const auto& row : all_rows) {
      for (const auto& user : row.at("shared_users")) {
        if (user.contains("room"))
          ++room_count;
        else
          ++phase_count;
      }
    }
    EXPECT_EQ(room_count, static_cast<size_t>(layout->room_count));
    EXPECT_EQ(phase_count, 192u * 3u);
    EXPECT_EQ(full.at("changed_bytes"), 0);
    EXPECT_EQ(full.at("dry_run"), true);
    EXPECT_FALSE(
        review({"--row", "all", "--write", "--out", output.string()}).ok());
    EXPECT_FALSE(review({"--row", "all", "--row", "73"}).ok());
    EXPECT_FALSE(inspect("all", "0x00", "0", report).ok());
    EXPECT_FALSE(review({"--write", "--out", output.string()}).ok());
    EXPECT_FALSE(review({"--row", "6B", "--slot", "1"}).ok());
    EXPECT_FALSE(review({"--row", "6B", "--row", "73"}).ok());
    EXPECT_FALSE(review({"--row", "FFFF"}).ok());
    EXPECT_FALSE(fs::exists(output));
    EXPECT_TRUE(rom.vector() == before);
  }
  auto edits = nlohmann::json::parse(R"json([
    {"row":"37","before":"00000000","slot":0,"sheet":"B0","world":0,
     "clone_from":"0F","source_before":"33494E3B"},
    {"row":"78","before":"0E0F1850","slot":0,"sheet":"B0","users":["room:123"]}
  ])json");
  auto check_plan = [&](const nlohmann::json& changes) {
    std::ofstream(plan) << changes.dump();
    SpritesetSlotCommandHandler handler;
    report.clear();
    return handler.Run({"--format=json", "--project-context", file, "--plan",
                        plan.string(), "--write", "--out", output.string()},
                       &rom, &report);
  };
  auto reject = [&](const nlohmann::json& changes) {
    EXPECT_FALSE(check_plan(changes).ok());
    EXPECT_FALSE(fs::exists(output));
    EXPECT_TRUE(rom.vector() == before);
  };
  ASSERT_TRUE(inspect("0x78", "0x0E", "", report).ok());
  const auto pinned = nlohmann::json::parse(report).at("review_plan");
  ASSERT_EQ(pinned, nlohmann::json::array({edits[1]}));
  ASSERT_TRUE(check_plan(pinned).ok());
  EXPECT_EQ(nlohmann::json::parse(report).at("changed_bytes"), 1);
  ASSERT_TRUE(fs::remove(output));
  auto stale = pinned;
  stale[0]["users"] = {"room:124"};
  reject(stale);
  auto invalid = edits;
  invalid[1]["users"] = {"room:124"};
  reject(invalid);
  invalid = edits;
  invalid[1]["before"] = "0E0F1851";
  reject(invalid);
  invalid = edits;
  invalid[0]["source_before"] = "33494E3C";
  reject(invalid);
  invalid = edits;
  invalid[0]["row"] = "40";
  invalid[0]["before"] = "47492B2D";
  reject(invalid);
  invalid = edits;
  invalid[0]["world"] = 3;
  reject(invalid);
  invalid = edits;
  invalid.push_back(edits[0]);
  reject(invalid);
  auto full = edits;
  full[1] = {{"row", "78"},
             {"before", "0E0F1850"},
             {"sheets", {"B0", "82", "95", "C3"}},
             {"users", {"room:123"}}};
  invalid = full;
  invalid[1]["sheets"][3] = "73";
  reject(invalid);
  invalid = full;
  invalid[1]["sheets"][2] = nullptr;
  reject(invalid);
  invalid = full;
  invalid[1]["sheets"].erase(2);
  reject(invalid);
  invalid = full;
  invalid[1]["slot"] = 0;
  reject(invalid);
  invalid = full;
  invalid[1]["users"] = {"room:123", "room:124"};
  reject(invalid);
  invalid = full;
  invalid[1]["before"] = "0E0F1851";
  reject(invalid);
  invalid = full;
  invalid[0].erase("slot");
  invalid[0].erase("sheet");
  invalid[0]["sheets"] = full[1]["sheets"];
  reject(invalid);
  const auto wrote = check_plan(edits);
  ASSERT_TRUE(wrote.ok()) << wrote;
  EXPECT_TRUE(before == rom.vector());
  const auto result = nlohmann::json::parse(report);
  EXPECT_EQ(result.at("changed_bytes"), 5);
  EXPECT_EQ(result.at("edits")[0].at("after"), "3D494E3B");
  auto expected = before;
  const std::array<uint8_t, 4> cloned = {0x3D, 0x49, 0x4E, 0x3B};
  std::copy(cloned.begin(), cloned.end(),
            expected.begin() + zelda3::kSpriteBlocksetTablePc + 0x37 * 4);
  expected[zelda3::kSpriteBlocksetTablePc + 0x78 * 4] = 0x3D;
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(output.string()).ok());
  EXPECT_TRUE(reopened.vector() == expected);
  EXPECT_FALSE(check_plan(edits).ok());
  EXPECT_TRUE(rom.vector() == before);
  ASSERT_TRUE(fs::remove(output));
  const auto wrote_full = check_plan(full);
  ASSERT_TRUE(wrote_full.ok()) << wrote_full;
  const auto changed = nlohmann::json::parse(report);
  EXPECT_EQ(changed.at("changed_bytes"), 6);
  EXPECT_EQ(changed.at("edits")[1].at("after"), "3D0F2250");
  expected[zelda3::kSpriteBlocksetTablePc + 0x78 * 4 + 2] = 0x22;
  Rom full_reopened;
  ASSERT_TRUE(full_reopened.LoadFromFile(output.string()).ok());
  EXPECT_TRUE(full_reopened.vector() == expected);
  EXPECT_TRUE(rom.vector() == before);
  fs::remove_all(root);
}

TEST(DungeonSpriteAuditTest,
     OverrideSpecificTilesClearDisjointOverlapAndKeepRealOverlap) {
  auto make_catalog = [](const std::string& ov_specific_json) {
    const std::string doc =
        R"json({"schema":"oracle.sprite_requirements.v1","sprites":[
          {"id":"0x77","name":"DekuLeaf","kind":"dynamic_vram","scope":"both",
           "dynamic_vram":{"reads_slots":[],"vram_slots":[2],
             "tiles":["0x80","0x81","0x82","0x83","0x90","0x91","0x92","0x93"]}},
          {"id":"0xA0","name":"DekuScrubNPC","kind":"static_sheet","slot":0,
           "allowed_sheets":["0xA6"],"scope":"both",
           "overrides":[{"when":{"scope":"ow","context_ids":["0xA8"]},
             "name":"DekuVillageCast","slot":2,"allowed_sheets":["0xB8"],
             "note":"OW A8 cast")json" +
        ov_specific_json + R"json(}]}]})json";
    return zelda3::LoadSpriteRequirementsFromJson(doc);
  };

  zelda3::SpriteLocationContext ctx;
  ctx.scope = zelda3::SpriteRequirementScope::kOverworld;
  ctx.context_id = 0xA8;
  ctx.parent_id = 0xA8;
  ctx.phase = 1;
  ctx.raw_sheets = {0x96, 0x97, 0xB8, 0x98};
  ctx.effective_sheets = ctx.raw_sheets;
  const std::vector<uint8_t> actors = {0x77, 0xA0};

  // Disjoint override tiles clear the false conflict.
  auto disjoint = make_catalog(
      R"json(,"specific_tiles":[{"slot":2,"tiles":["0x84","0x85","0xB4","0xB5"]}])json");
  ASSERT_TRUE(disjoint.ok()) << disjoint.status();
  EXPECT_TRUE(
      zelda3::FindDynamicVramSlotConflicts(actors, ctx, &*disjoint).empty());

  // A real overlapping tile still raises SPR-VRAM-001.
  auto overlap = make_catalog(
      R"json(,"specific_tiles":[{"slot":2,"tiles":["0x80","0x84"]}])json");
  ASSERT_TRUE(overlap.ok()) << overlap.status();
  const auto real_conflicts =
      zelda3::FindDynamicVramSlotConflicts(actors, ctx, &*overlap);
  ASSERT_EQ(real_conflicts.size(), 1u);
  EXPECT_EQ(real_conflicts[0].slot, 2);

  // Without override specific_tiles, the warning stays conservatively active.
  auto unknown = make_catalog("");
  ASSERT_TRUE(unknown.ok()) << unknown.status();
  EXPECT_EQ(zelda3::FindDynamicVramSlotConflicts(actors, ctx, &*unknown).size(),
            1u);
  for (const auto* invalid :
       {"null", "[]", R"([{"slot":2,"tiles":["0x44"]}])",
        R"([{"slot":1,"tiles":["0x44"]}])",
        R"([{"slot":1,"tiles":["0x44"],"additional_read":true}])",
        R"([{"slot":2,"tiles":["0x84"]},{"slot":2,"tiles":["0x88"]}])"}) {
    EXPECT_FALSE(
        make_catalog(std::string(",\"specific_tiles\":") + invalid).ok())
        << invalid;
  }
}

TEST(DungeonSpriteAuditTest,
     SkyGateSetSwapsOw87Spriteset10To09OnlyWhenDeclared) {
  std::vector<uint8_t> data(0x200000, 0);
  // ss=0x10 lacks 0xC8; ss=0x09 puts raw 0x55 (global 0xC8) in Slot 2.
  const size_t ss10 = zelda3::kSpriteBlocksetTablePc + 0x10 * 4;
  data[ss10 + 0] = 0x3D;
  data[ss10 + 1] = 0x0D;
  data[ss10 + 2] = 0x0C;
  data[ss10 + 3] = 0x10;
  const size_t ss09 = zelda3::kSpriteBlocksetTablePc + 0x09 * 4;
  data[ss09 + 0] = 0x1F;
  data[ss09 + 1] = 0x49;
  data[ss09 + 2] = 0x55;
  data[ss09 + 3] = 0x42;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  zelda3::SpriteRuntimeContracts active;
  active.assignments.sky_gate_swaps_87_to_09 = true;
  const std::vector<uint8_t> actors = {0x73};

  auto swapped = zelda3::BuildOverworldSpriteLocationContext(
      rom, 0x87, 0x87, 1, 0x10, actors, true, &active);
  ASSERT_TRUE(swapped.ok()) << swapped.status();
  EXPECT_EQ(swapped->effective_sheets[2], 0xC8);

  // Disabled contract or any other map/spriteset preserves raw ss=0x10.
  zelda3::SpriteRuntimeContracts inactive;
  auto raw_87 = zelda3::BuildOverworldSpriteLocationContext(
      rom, 0x87, 0x87, 1, 0x10, actors, true, &inactive);
  ASSERT_TRUE(raw_87.ok()) << raw_87.status();
  EXPECT_EQ(raw_87->effective_sheets[2], 0x7F);

  auto other_map = zelda3::BuildOverworldSpriteLocationContext(
      rom, 0x88, 0x88, 1, 0x10, actors, true, &active);
  ASSERT_TRUE(other_map.ok()) << other_map.status();
  EXPECT_EQ(other_map->effective_sheets[2], 0x7F);
}

TEST(DungeonSpriteAuditTest,
     RequirementsPathCanonicalizesAndCompareReportsDeltas) {
  namespace fs = std::filesystem;
  const auto root =
      fs::temp_directory_path() /
      ("yaze-audit-compare-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(fs::create_directories(root));
  const auto baseline = root / "baseline.json";
  std::ofstream(baseline) << R"json({"findings":[
    {"id":"old_issue","location":"room 0x001","message":"stale warning"}
  ]})json";

  std::vector<uint8_t> data(0x200000, 0);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  DungeonSpriteLoadAuditCommandHandler handler;
  std::string out;
  const auto missing_req = handler.Run(
      {"--room=0x000", "--requirements=" + (root / "missing.json").string(),
       "--format=json"},
      &rom, &out);
  EXPECT_TRUE(absl::IsNotFound(missing_req)) << missing_req;

  const auto bad_cmp = handler.Run(
      {"--room=0x000", "--compare=" + (root / "no_cmp.json").string(),
       "--format=json"},
      &rom, &out);
  EXPECT_TRUE(absl::IsNotFound(bad_cmp)) << bad_cmp;

  out.clear();
  const auto compared = handler.Run(
      {"--room=0x000", "--compare=" + baseline.string(), "--format=json"}, &rom,
      &out);
  ASSERT_TRUE(compared.ok()) << compared;
  const auto parsed = nlohmann::json::parse(out, nullptr, false);
  ASSERT_FALSE(parsed.is_discarded()) << out;
  ASSERT_TRUE(parsed.contains("comparison"));
  EXPECT_EQ(parsed["comparison"]["baseline_count"], 1);
  EXPECT_EQ(parsed["comparison"]["removed_count"], 1);
  EXPECT_EQ(parsed["comparison"]["removed"][0]["id"], "old_issue");

  const auto compare = [&]() {
    out.clear();
    return handler.Run(
        {"--room=0x000", "--compare=" + baseline.string(), "--format=json"},
        &rom, &out);
  };
  for (const auto* invalid :
       {R"({"findings":[17]})", R"({"findings":[{"id":42}]})",
        R"({"findings":[{"id":"foo","location":[],"message":"bar"}]})",
        R"({"command":"overworld-sprite-load-audit","findings":[]})"}) {
    std::ofstream(baseline) << invalid;
    EXPECT_TRUE(absl::IsInvalidArgument(compare())) << invalid;
  }
  auto two = parsed;
  for (int n = 0; n < 2; ++n)
    two["findings"].push_back(parsed["comparison"]["removed"][0]);
  std::ofstream(baseline) << two.dump();
  ASSERT_TRUE(compare().ok());
  const auto delta = nlohmann::json::parse(out).at("comparison");
  EXPECT_EQ(delta.at("removed_count"), 2);
  EXPECT_EQ(delta.at("removed").size(), 2);
  EXPECT_EQ(delta.at("added_count"), 0);

  ASSERT_TRUE(fs::create_directories(root / "Overworld"));
  const auto gate = root / "Overworld/special_overworld_quality.asm";
  const std::string start =
      "CPX.b #$87 : BEQ SpecialOverworld_SkyGateSet\n"
      "SpecialOverworld_SkyGateSet:\n"
      "CMP.b #$10 : BNE SpecialOverworld_CheckSet\n";
  const auto declared = [&](const std::string& body) {
    std::ofstream(gate) << start << body;
    return zelda3::ReadSpriteBuildAssignments(root).sky_gate_swaps_87_to_09;
  };
  EXPECT_TRUE(declared("  ; comment\n  LDA.b #$09 ; outdoor\n RTL\n"));
  EXPECT_FALSE(declared("; LDA.b #$09\nRTL\n"));
  EXPECT_FALSE(declared("LDA.b #$08\nRTL\nLater:\nLDA.b #$09\nRTL\n"));
  EXPECT_FALSE(declared("Later:\nLDA.b #$09\nRTL\n"));
  fs::remove_all(root);
}

}  // namespace
}  // namespace yaze::cli::handlers
