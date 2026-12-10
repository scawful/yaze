#include "zelda3/dungeon/dungeon_fun_metrics.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "zelda3/dungeon/room.h"
#include "zelda3/sprite/sprite.h"

namespace yaze {
namespace zelda3 {
namespace {

Room MakeSyntheticRoom(int room_id) {
  Room room(room_id, /*rom=*/nullptr);
  return room;
}

TEST(DungeonRoutePacingTest, KeepsRepeatedVisitsAndEncounterBreaks) {
  auto sequence = ParseDungeonRouteVisits("CC, 0x12F, $CC,DC", 0x150);
  ASSERT_TRUE(sequence.ok());
  EXPECT_EQ(*sequence, (std::vector<int>{0xCC, 0x12F, 0xCC, 0xDC}));
  EXPECT_FALSE(ParseDungeonRouteVisits("CC,,DC", 0x150).ok());
  EXPECT_FALSE(ParseDungeonRouteVisits("CC,150", 0x150).ok());
  RoomFunMetrics busy, quiet;
  busy.room_id = 0xCC;
  busy.enemy_count = 2;
  quiet.room_id = 0x12F;
  auto report = DescribeDungeonRoutePacing({busy, quiet, busy, busy});
  ASSERT_EQ(report.visits.size(), 4u);
  EXPECT_EQ(report.revisits, 2);
  EXPECT_EQ(report.longest_encounter_stretch, 2);
  EXPECT_EQ(report.visits[2].previous_visit, 0);
  EXPECT_EQ(report.visits[3].previous_visit, 2);
}

TEST(DungeonEntryProfileTest, MagicCostCanStayFlatAtHigherUpgrade) {
  const DungeonEntryProfile::Action spin{
      "spin", "greatblade", "handler", {16, 8, 8}, 4};
  EXPECT_EQ(spin.UsesAt(0, "normal"), 0);
  EXPECT_EQ(spin.UsesAt(24, "normal"), 1);
  EXPECT_EQ(spin.UsesAt(24, "half"), 3);
  EXPECT_EQ(spin.UsesAt(24, "quarter"), 3);
  EXPECT_EQ(spin.UsesAt(128, "quarter"), 4);
}

TEST(DungeonRoutePacingTest, ReadsAuthoredReferencesAndRejectsIncompletePlans) {
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  auto path = std::filesystem::temp_directory_path() /
              ("yaze-route-legs-" + std::to_string(stamp) + ".json");
  const std::string leg = R"({"id":"switch","from":"CC:door","to":"CC:stair",
    "design_references":[{"work":"Oracle of Secrets","example":"firing square",
    "player_action":"Face north","review_question":"Is the mark visible?",
    "source":"design review"}]})";
  auto load = [&](const std::string& rows) {
    std::ofstream(path) << R"({"schema_version":1,"legs":[)" << rows << "]}";
    return LoadDungeonRouteLegs(path, 0x150);
  };
  const auto result = load(leg);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& entry = result->at(0xCC).front();
  EXPECT_EQ(entry.capabilities, (std::vector<std::string>{"foot"}));
  ASSERT_EQ(entry.references.size(), 1);
  EXPECT_EQ(entry.references.front().example, "firing square");
  EXPECT_FALSE(load(leg + "," + leg).ok());
  EXPECT_FALSE(
      load(R"({"id":"x","from":"CC:a","to":"CC:b","design_references":[{}]})")
          .ok());
  std::filesystem::remove(path);
}

const char* kSampleCustomRegistryJson = R"json({
  "schema_version": 1,
  "hazard_exempt_ids": ["0x66", "0xEF"],
  "sprites": {
    "0x66": {
      "sprite_id": "0x66",
      "oracle_name": "Stretch-Mushroom",
      "vanilla_name": "WallCannon",
      "category": "object",
      "hijacked_vanilla": true,
      "harmless": true,
      "hazard_exempt": true,
      "damage_class": 2,
      "damage_hearts_green": 0.0,
      "damage_hearts_blue": 0.0,
      "damage_hearts_red": 0.0,
      "hp": 0
    },
    "0x88": {
      "sprite_id": "0x88",
      "oracle_name": "Manhandla (D1 Boss)",
      "vanilla_name": "Mothula",
      "category": "boss",
      "hijacked_vanilla": true,
      "harmless": false,
      "hazard_exempt": false,
      "damage_class": 1,
      "damage_hearts_green": 0.5,
      "damage_hearts_blue": 0.5,
      "damage_hearts_red": 0.5,
      "hp": 8
    },
    "0x92": {
      "sprite_id": "0x92",
      "oracle_name": "King Dodongo (D6 Boss)",
      "vanilla_name": "HelmasaurKing",
      "category": "boss",
      "hijacked_vanilla": true,
      "harmless": false,
      "hazard_exempt": false,
      "damage_class": 3,
      "damage_hearts_green": 1.0,
      "damage_hearts_blue": 0.5,
      "damage_hearts_red": 0.25,
      "hp": 40
    },
    "0xCE": {
      "sprite_id": "0xCE",
      "oracle_name": "Twinrova (Boss)",
      "vanilla_name": "Blind",
      "category": "boss",
      "hijacked_vanilla": true,
      "harmless": false,
      "hazard_exempt": false,
      "damage_class": 3,
      "damage_hearts_green": 1.0,
      "damage_hearts_blue": 0.5,
      "damage_hearts_red": 0.25,
      "hp": 64
    },
    "0xEF": {
      "sprite_id": "0xEF",
      "oracle_name": "Poltergeist (Manor Decor)",
      "vanilla_name": "Poltergeist",
      "category": "decor",
      "hijacked_vanilla": false,
      "harmless": false,
      "hazard_exempt": true,
      "damage_class": 0,
      "damage_hearts_green": 0.25,
      "damage_hearts_blue": 0.125,
      "damage_hearts_red": 0.125,
      "hp": 0
    }
  }
})json";

TEST(DungeonFunMetricsTest, VanillaDamageTableAndMailScaling) {
  const auto table = SpritePropertyTable::FromVanillaDefaults();
  EXPECT_FALSE(table.loaded_from_rom);

  // Class 5 (Mothula / Helmasaur King): 2.0 / 1.0 / 0.5 hearts.
  EXPECT_DOUBLE_EQ(table.DamageClassToHearts(5, MailTier::kGreen), 2.0);
  EXPECT_DOUBLE_EQ(table.DamageClassToHearts(5, MailTier::kBlue), 1.0);
  EXPECT_DOUBLE_EQ(table.DamageClassToHearts(5, MailTier::kRed), 0.5);

  // Class 6 (Freezor / Wizzrobe): 4.0 / 2.0 / 1.0 hearts.
  EXPECT_DOUBLE_EQ(table.DamageClassToHearts(6, MailTier::kGreen), 4.0);
  EXPECT_DOUBLE_EQ(table.DamageClassToHearts(6, MailTier::kBlue), 2.0);
  EXPECT_DOUBLE_EQ(table.DamageClassToHearts(6, MailTier::kRed), 1.0);

  // Class 7 (Kholdstare / Trinexx): 4.0 / 3.0 / 2.0 hearts.
  EXPECT_DOUBLE_EQ(table.DamageClassToHearts(7, MailTier::kGreen), 4.0);
  EXPECT_DOUBLE_EQ(table.DamageClassToHearts(7, MailTier::kBlue), 3.0);
  EXPECT_DOUBLE_EQ(table.DamageClassToHearts(7, MailTier::kRed), 2.0);

  // Vanilla sprite table checks.
  EXPECT_EQ(table.DamageClassFor(0x08), 1);  // Octorok = 0.50H
  EXPECT_EQ(table.DamageClassFor(0x88), 5);  // Mothula = 2.00H green
  EXPECT_EQ(table.DamageClassFor(0x92), 5);  // Helmasaur King = 2.00H green
  EXPECT_EQ(table.HealthFor(0xEF), 0);       // Poltergeist = 0 HP trap
}

TEST(DungeonFunMetricsTest, SeverityThresholdsAndMailScalingInRoom) {
  Room room = MakeSyntheticRoom(0x5A);
  // $92 Helmasaur King (vanilla class 5: 2.0H green / 1.0H blue / 0.5H red).
  room.GetSprites().emplace_back(0x92, 16, 16, 0, 0);

  // 5 hearts + Green mail -> 2.0 / 5 = 0.40 -> FAIL (> 0.35).
  FunMetricsOptions opts;
  opts.expected_hearts = 5;
  opts.mail_tier = MailTier::kGreen;
  opts.vanilla_mode = true;
  auto green = EvaluateRoomFunMetrics(room, opts);
  EXPECT_DOUBLE_EQ(green.max_hit_hearts, 2.0);
  EXPECT_NEAR(green.damage_to_heart_ratio, 0.40, 1e-6);
  EXPECT_EQ(green.severity, FunMetricSeverity::kFail);
  EXPECT_TRUE(green.flagged);

  // 6 hearts + Green mail -> 2.0 / 6 = 0.333... -> WARN (0.30..0.35).
  opts.expected_hearts = 6;
  auto warn_case = EvaluateRoomFunMetrics(room, opts);
  EXPECT_NEAR(warn_case.damage_to_heart_ratio, 1.0 / 3.0, 1e-6);
  EXPECT_EQ(warn_case.severity, FunMetricSeverity::kWarn);

  // 5 hearts + Blue mail -> 1.0 / 5 = 0.20 -> OK (<= 0.30).
  opts.expected_hearts = 5;
  opts.mail_tier = MailTier::kBlue;
  auto blue = EvaluateRoomFunMetrics(room, opts);
  EXPECT_DOUBLE_EQ(blue.max_hit_hearts, 1.0);
  EXPECT_NEAR(blue.damage_to_heart_ratio, 0.20, 1e-6);
  EXPECT_EQ(blue.severity, FunMetricSeverity::kOk);

  // 5 hearts + Red mail -> 0.5 / 5 = 0.10 -> OK.
  opts.mail_tier = MailTier::kRed;
  auto red = EvaluateRoomFunMetrics(room, opts);
  EXPECT_DOUBLE_EQ(red.max_hit_hearts, 0.5);
  EXPECT_NEAR(red.damage_to_heart_ratio, 0.10, 1e-6);
  EXPECT_EQ(red.severity, FunMetricSeverity::kOk);
}

TEST(DungeonFunMetricsTest, CustomSpriteRegistryOverridesAndExemptions) {
  auto reg_or = SpriteMetricsRegistry::LoadFromJsonString(
      kSampleCustomRegistryJson, "in_memory_test.json");
  ASSERT_TRUE(reg_or.ok()) << reg_or.status();
  const SpriteMetricsRegistry& reg = *reg_or;

  EXPECT_EQ(reg.size(), 5u);
  EXPECT_TRUE(reg.IsHazardExempt(0x66));
  EXPECT_TRUE(reg.IsHazardExempt(0xEF));
  EXPECT_FALSE(reg.IsHazardExempt(0x88));

  // Room with Manhandla ($88), Stretch-Mushroom ($66 near North door), and
  // Poltergeist ($EF near South door).
  Room room = MakeSyntheticRoom(0x5A);
  room.GetSprites().emplace_back(0x88, 16, 16, 0, 0);  // Center boss
  room.GetSprites().emplace_back(0x66, 15, 3, 0, 0);   // At North door anchor
  room.GetSprites().emplace_back(0xEF, 15, 28, 0, 0);  // At South door anchor

  // In custom registry mode:
  // - $88 is Manhandla (0.50H), NOT Mothula (2.00H).
  // - $66 and $EF are hazard_exempt and excluded from enemy_count & doorway hazards.
  FunMetricsOptions custom_opts;
  custom_opts.expected_hearts = 3;
  custom_opts.mail_tier = MailTier::kGreen;
  custom_opts.registry = &reg;
  const auto custom_res = EvaluateRoomFunMetrics(room, custom_opts);

  EXPECT_EQ(custom_res.enemy_count, 1);
  EXPECT_EQ(custom_res.sprite_slot_count, 3);
  EXPECT_DOUBLE_EQ(custom_res.max_hit_hearts, 0.5);
  EXPECT_NEAR(custom_res.damage_to_heart_ratio, 0.5 / 3.0, 1e-6);
  EXPECT_EQ(custom_res.severity, FunMetricSeverity::kOk);
  EXPECT_TRUE(custom_res.doorway_hazards.empty());
  EXPECT_FALSE(custom_res.flagged);

  ASSERT_EQ(custom_res.per_sprite_breakdown.size(), 3u);
  EXPECT_EQ(custom_res.per_sprite_breakdown[0].name, "Manhandla (D1 Boss)");
  EXPECT_TRUE(custom_res.per_sprite_breakdown[0].from_registry);
  EXPECT_TRUE(custom_res.per_sprite_breakdown[1].hazard_exempt);
  EXPECT_TRUE(custom_res.per_sprite_breakdown[2].hazard_exempt);

  // In vanilla mode:
  // - Registry is ignored; $88 is Mothula (2.00H -> FAIL on 3H).
  // - $66 (WallCannon) and $EF (Poltergeist) both trigger doorway hazards!
  FunMetricsOptions vanilla_opts = custom_opts;
  vanilla_opts.vanilla_mode = true;
  const auto vanilla_res = EvaluateRoomFunMetrics(room, vanilla_opts);

  EXPECT_DOUBLE_EQ(vanilla_res.max_hit_hearts, 2.0);
  EXPECT_EQ(vanilla_res.severity, FunMetricSeverity::kFail);
  EXPECT_EQ(vanilla_res.doorway_hazards.size(), 2u);
  EXPECT_TRUE(vanilla_res.flagged);
}

TEST(DungeonFunMetricsTest, RestBeatDoorwayHazardsAndTagWarnings) {
  // 0-enemy rest beat with a kill-gated tag -> warns kill_tag_zero_enemies.
  Room rest_room = MakeSyntheticRoom(0x10);
  rest_room.SetTag1Direct(TagKey::Clear_Room_to_Open);
  rest_room.SetTag2Direct(TagKey::Crash1);

  FunMetricsOptions opts;
  opts.expected_hearts = 5;
  opts.vanilla_mode = true;
  const auto rest_res = EvaluateRoomFunMetrics(rest_room, opts);

  EXPECT_EQ(rest_res.enemy_count, 0);
  EXPECT_TRUE(rest_res.is_zero_enemy_rest_beat);
  EXPECT_TRUE(rest_res.is_low_threat_breather);
  ASSERT_EQ(rest_res.tag_warnings.size(), 2u);
  EXPECT_EQ(rest_res.tag_warnings[0].code, "kill_tag_zero_enemies");
  EXPECT_EQ(rest_res.tag_warnings[1].code, "invalid_crash_tag");
  EXPECT_TRUE(rest_res.flagged);

  // Room with an explicit North center door and a SpikeBlock ($8A) right in
  // front of it.
  Room haz_room = MakeSyntheticRoom(0x11);
  Room::Door north_door{};
  north_door.position = 1;  // North center
  north_door.direction = DoorDirection::North;
  north_door.type = DoorType::NormalDoor;
  haz_room.GetDoors().push_back(north_door);
  const auto [dx8, dy8] = north_door.GetTileCoords();
  haz_room.GetSprites().emplace_back(0x8A, dx8 / 2, (dy8 / 2) + 2, 0, 0);

  const auto haz_res = EvaluateRoomFunMetrics(haz_room, opts);
  ASSERT_EQ(haz_res.doorway_hazards.size(), 1u);
  EXPECT_EQ(haz_res.doorway_hazards[0].sprite_id, 0x8A);
  EXPECT_EQ(haz_res.doorway_hazards[0].reason, "hazard_sprite_near_doorway");
  EXPECT_LE(haz_res.doorway_hazards[0].distance, 4);
  EXPECT_TRUE(haz_res.flagged);
}

TEST(DungeonFunMetricsTest, SpriteSlotLimitThresholds) {
  EXPECT_EQ(ClassifySpriteSlotCount(13), FunMetricSeverity::kOk);
  EXPECT_EQ(ClassifySpriteSlotCount(14), FunMetricSeverity::kWarn);
  EXPECT_EQ(ClassifySpriteSlotCount(15), FunMetricSeverity::kWarn);
  EXPECT_EQ(ClassifySpriteSlotCount(16), FunMetricSeverity::kFail);

  Room crowded = MakeSyntheticRoom(0x20);
  for (int i = 0; i < 16; ++i) {
    crowded.GetSprites().emplace_back(0x08, 16, 16, 0, 0);  // Octoroks
  }
  FunMetricsOptions opts;
  opts.expected_hearts = 6;
  opts.vanilla_mode = true;
  const auto res = EvaluateRoomFunMetrics(crowded, opts);
  EXPECT_EQ(res.sprite_slot_count, 16);
  EXPECT_EQ(res.sprite_slot_severity, FunMetricSeverity::kFail);
  EXPECT_TRUE(res.flagged);
}

TEST(DungeonFunMetricsTest, DungeonRollupAndVanillaReferences) {
  Room r1 = MakeSyntheticRoom(0x01);  // Rest room (0 enemies)
  Room r2 = MakeSyntheticRoom(0x02);  // Low threat (1 Octorok = 0.5H)
  r2.GetSprites().emplace_back(0x08, 16, 16, 0, 0);
  Room r3 =
      MakeSyntheticRoom(0x03);  // High threat (Mothula = 2.0H -> FAIL on 5H)
  r3.GetSprites().emplace_back(0x88, 16, 16, 0, 0);
  Room r4 = MakeSyntheticRoom(0x04);  // Low threat (1 Octorok = 0.5H)
  r4.GetSprites().emplace_back(0x08, 16, 16, 0, 0);

  FunMetricsOptions opts;
  opts.expected_hearts = 5;
  opts.mail_tier = MailTier::kGreen;
  opts.vanilla_mode = true;

  const auto rollup = EvaluateDungeonFunRollup({&r1, &r2, &r3, &r4}, opts);
  EXPECT_EQ(rollup.room_count, 4);
  EXPECT_EQ(rollup.zero_enemy_rooms, 1);
  EXPECT_EQ(rollup.low_threat_rooms, 3);  // r1, r2, r4
  EXPECT_EQ(rollup.flagged_rooms, 1);     // r3
  EXPECT_DOUBLE_EQ(rollup.peak_hit_hearts, 2.0);
  EXPECT_NEAR(rollup.peak_damage_to_heart, 0.40, 1e-6);
  EXPECT_EQ(rollup.peak_severity, FunMetricSeverity::kFail);
  EXPECT_NEAR(rollup.combat_rest_rhythm, 0.25, 1e-6);
  EXPECT_NEAR(rollup.breather_ratio, 0.75, 1e-6);
  EXPECT_EQ(rollup.max_pressure_streak, 3);  // r2, r3, r4

  // Vanilla reference table checks (all 12 main dungeons present).
  const auto& refs = GetVanillaDungeonReferences();
  EXPECT_EQ(refs.size(), 12u);
  const auto ep = FindVanillaDungeonReference("ep");
  ASSERT_TRUE(ep.has_value());
  EXPECT_EQ(ep->name, "Eastern Palace");
  EXPECT_EQ(ep->room_count, 13);
  EXPECT_EQ(ep->expected_hearts, 3);
  EXPECT_NEAR(ep->damage_to_heart_ratio, 0.333, 1e-3);

  const auto gt = FindVanillaDungeonReference("GT");
  ASSERT_TRUE(gt.has_value());
  EXPECT_EQ(gt->name, "Ganon's Tower");
  EXPECT_EQ(gt->expected_mail, MailTier::kBlue);
  EXPECT_EQ(gt->max_pressure_streak, 11);

  EXPECT_FALSE(FindVanillaDungeonReference("UNKNOWN").has_value());
}

TEST(DungeonFunMetricsTest, AutoDiscoversSpriteRegistryFromParentPath) {
  const auto temp_root = std::filesystem::temp_directory_path() /
                         "yaze_fun_metrics_registry_discovery_test";
  std::error_code ec;
  std::filesystem::remove_all(temp_root, ec);

  const auto qa_dir = temp_root / "Data" / "qa";
  const auto roms_dir = temp_root / "Roms";
  std::filesystem::create_directories(qa_dir, ec);
  std::filesystem::create_directories(roms_dir, ec);

  const auto reg_path = qa_dir / "oracle_sprite_registry.json";
  {
    std::ofstream out(reg_path);
    out << kSampleCustomRegistryJson;
  }
  const auto fake_rom = roms_dir / "test.sfc";
  {
    std::ofstream out(fake_rom);
    out << "stub";
  }

  const auto found = SpriteMetricsRegistry::FindDefaultRegistryPath(fake_rom);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(std::filesystem::weakly_canonical(*found),
            std::filesystem::weakly_canonical(reg_path));

  const auto loaded = SpriteMetricsRegistry::LoadFromFile(*found);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->size(), 5u);

  std::filesystem::remove_all(temp_root, ec);
}

}  // namespace
}  // namespace zelda3
}  // namespace yaze
