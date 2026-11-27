#include "app/editor/oracle/oracle_atlas_bridge.h"
#include "app/editor/oracle/panels/apothecary_panel.h"
#include "app/editor/oracle/panels/item_progression_panel.h"
#include "app/editor/oracle/panels/world_atlas_panel.h"
#include "app/editor/oracle/planning_board_data.h"
#include "app/editor/system/workspace/panel_admission.h"
#include "app/editor/system/workspace/workspace_window_manager.h"

#include <gtest/gtest.h>
#include "zelda3/overworld/overworld_item.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/hack_manifest.h"
#include "core/project.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/indexed_png.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_sprite_io.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

TEST(OraclePlanningBoardTest, SameRomEditInvalidatesCachedPlacementScan) {
  Rom rom;
  auto bytes = std::vector<uint8_t>(0x8000, 0);
  ASSERT_TRUE(rom.LoadFromData(bytes, {.strip_header = false,
                                       .load_resource_labels = false})
                  .ok());
  PlanningRomChangeTracker changes;
  auto now = PlanningRomChangeTracker::Clock::now();
  EXPECT_TRUE(changes.Changed(&rom, now));
  EXPECT_FALSE(changes.Changed(&rom, now));
  rom.mutable_data()[42] = 3;
  now += std::chrono::seconds(1);
  EXPECT_TRUE(changes.Changed(&rom, now));
  EXPECT_FALSE(changes.Changed(&rom, now + std::chrono::seconds(1)));
  EXPECT_TRUE(changes.Changed(nullptr, now));
}

class ScopedEnvVar {
 public:
  ScopedEnvVar(const char* name, const std::string& val) : name_(name) {
    if (const char* cur = std::getenv(name)) {
      prev_ = std::string(cur);
    }
    Set(val);
  }
  ~ScopedEnvVar() {
    if (prev_.has_value()) {
      Set(*prev_);
    } else {
      Unset();
    }
  }

 private:
  void Set(const std::string& val) {
#ifdef _WIN32
    _putenv_s(name_.c_str(), val.c_str());
#else
    setenv(name_.c_str(), val.c_str(), 1);
#endif
  }
  void Unset() {
#ifdef _WIN32
    _putenv_s(name_.c_str(), "");
#else
    unsetenv(name_.c_str());
#endif
  }

  std::string name_;
  std::optional<std::string> prev_;
};

class TempDir {
 public:
  TempDir() {
    static int counter = 0;
    path_ = fs::temp_directory_path() /
            ("yaze_oracle_board_" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()) +
             "_" + std::to_string(counter++));
    fs::create_directories(path_);
    path_ = fs::canonical(path_);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

void WriteTextFile(const fs::path& p, const std::string& txt) {
  fs::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out << txt;
}

std::string ReadTextFile(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

std::string EncodeBase64ForTest(const std::vector<uint8_t>& bytes) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((bytes.size() + 2) / 3) * 4);
  for (size_t i = 0; i < bytes.size(); i += 3) {
    const uint32_t b0 = bytes[i];
    const uint32_t b1 = (i + 1 < bytes.size()) ? bytes[i + 1] : 0u;
    const uint32_t b2 = (i + 2 < bytes.size()) ? bytes[i + 2] : 0u;
    const uint32_t trip = (b0 << 16) | (b1 << 8) | b2;
    out.push_back(kAlphabet[(trip >> 18) & 0x3F]);
    out.push_back(kAlphabet[(trip >> 12) & 0x3F]);
    out.push_back((i + 1 < bytes.size()) ? kAlphabet[(trip >> 6) & 0x3F] : '=');
    out.push_back((i + 2 < bytes.size()) ? kAlphabet[trip & 0x3F] : '=');
  }
  return out;
}

void PopulateSyntheticBoard(const fs::path& dir) {
  // Build a real 2x2 RGBA PNG and encode as base64 data URI.
  std::vector<uint8_t> rgba = {
      255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255,
  };
  auto png_or = util::EncodeRgbaPng(2, 2, rgba);
  ASSERT_TRUE(png_or.ok()) << png_or.status();
  const std::string data_uri =
      "data:image/png;base64," + EncodeBase64ForTest(*png_or);

  json atlas_json = {
      {"tracker",
       {{"schema_version", 1},
        {"updated", "2026-11-24"},
        {"description", "Test tracker"},
        {"beats",
         {{{"id", "B01_INTRO"},
           {"act", 1},
           {"label", "Part 0 Intro"},
           {"subtitle", "Loom Beach -> Origins"}},
          {{"id", "B02_D1"},
           {"act", 1},
           {"label", "D1 Mushroom Grotto"},
           {"subtitle", "Lamp + Slingshot"}},
          {{"id", "B06_HARBOR_S1"},
           {"act", 2},
           {"label", "Lyra Harbor & S1"},
           {"subtitle", "Boat -> Wisdom"}},
          {{"id", "B13_FORTRESS_FINALE"},
           {"act", 3},
           {"label", "Fortress of Secrets"},
           {"subtitle", "Finale"}}}},
        {"entries",
         {{{"id", "moon_pearl"},
           {"name", "Moon Pearl"},
           {"icon", "moon_pearl"},
           {"act", 1},
           {"beat", "B01_INTRO"},
           {"earliest", "B01_INTRO"},
           {"kind", "required"},
           {"location", "Shrine of Origins (0x005 sm)"},
           {"receipt", "$1F"},
           {"sram", "$7EF357"},
           {"note", "Stabilizes form"}},
          {{"id", "fighter_gear"},
           {"name", "Fighter Sword & Shield"},
           {"icon", "sword1"},
           {"act", 1},
           {"beat", "B01_INTRO"},
           {"earliest", "B01_INTRO"},
           {"kind", "required"},
           {"location", "Forest of Dreams (Abyss)"},
           {"receipt", "$00"},
           {"sram", "$7EF359/$35A"},
           {"note", "Starter gear"}},
          {{"id", "lamp"},
           {"name", "Lamp"},
           {"icon", "lamp"},
           {"act", 1},
           {"beat", "B02_D1"},
           {"earliest", "B02_D1"},
           {"kind", "required"},
           {"location", "D1 Mushroom Grotto (0x04B sm, LANDED c352ef94)"},
           {"receipt", "$12"},
           {"sram", "$7EF34A"},
           {"note", "LANDED"}},
          {{"id", "maple_t0"},
           {"name", "Maple Ambush #1"},
           {"icon", "maple_gbc"},
           {"act", 1},
           {"beat", "B02_D1"},
           {"earliest", "B02_D1"},
           {"kind", "maple"},
           {"location", "LW MC Broom (30 kills)"},
           {"receipt", "-"},
           {"sram", "$7EF458=0"},
           {"note", "Story event"}},
          {{"id", "meadow_blade"},
           {"name", "Meadow Blade (Sword 2)"},
           {"icon", "sword2"},
           {"act", 1},
           {"beat", "B02_D1"},
           {"earliest", "B01_INTRO"},
           {"kind", "required"},
           {"location", "D3 Kalyxo Castle (0x056 BIG)"},
           {"receipt", "$01"},
           {"sram", "$7EF359=2"},
           {"note", "Upgrade"}},
          {{"id", "portal_rod"},
           {"name", "Portal Rod"},
           {"icon", "portal_rod"},
           {"act", 3},
           {"beat", "B13_FORTRESS_FINALE"},
           {"earliest", "B13_FORTRESS_FINALE"},
           {"kind", "required"},
           {"location", "Fortress of Secrets (0x05C BIG — Awaits scawful OK)"},
           {"receipt", "$5C"},
           {"sram", "$7EF3A6=1"},
           {"note", "OPEN"}}}},
        {"flags",
         {{{"id", "story2_house_wake"},
           {"name", "Woke in Link's House"},
           {"sram", "$7EF3C6 $10"},
           {"beat", "B01_INTRO"},
           {"evidence", "test"}}}},
        {"early_allowed", {{{"entry", "korl"}, {"reason", "Beta 1 temp"}}}}}},
      {"icons", {{"moon_pearl", data_uri}, {"lamp", data_uri}}},
  };
  WriteTextFile(dir / "atlas.json", atlas_json.dump(2));

  json index_json = {
      {"built", "2026-11-24T06:42:20Z"},
      {"rom_sha256", std::string(64, 'a')},
      {"rom_sha1", std::string(40, 'b')},
      {"screen", 512},
      {"worlds",
       {{{"id", "kalyxo"}, {"label", "Kalyxo"}, {"first", "00"}},
        {{"id", "abyss"}, {"label", "Eon Abyss"}, {"first", "40"}},
        {{"id", "special"}, {"label", "Lyra Sea"}, {"first", "80"}}}},
      {"areas",
       {{{"id", "00"},
         {"world", "kalyxo"},
         {"size", "large"},
         {"col", 0},
         {"row", 0},
         {"w", 2},
         {"h", 2},
         {"img", "ow/00.png"},
         {"sprites", 12},
         {"entrances", 4},
         {"holes", 1}},
        {{"id", "80"},
         {"world", "special"},
         {"size", "small"},
         {"col", 0},
         {"row", 0},
         {"w", 1},
         {"h", 1},
         {"img", "ow/80.png"},
         {"sprites", 3},
         {"entrances", 1},
         {"holes", 0}}}},
      {"markers",
       {{{"layer", "entrance"},
         {"world", "kalyxo"},
         {"map", "00"},
         {"x", 192},
         {"y", 48},
         {"id", "0x82"},
         {"label", "Entrance 0x82"},
         {"detail", "Secret"},
         {"room", "003"}}}},
      {"rooms",
       {{{"id", "005"},
         {"label", "Shrine of Origins — Room $005"},
         {"dungeon", "Shrine of Origins"},
         {"img", "rooms/005.png"},
         {"gfx", "GBC"},
         {"chests", json::array()},
         {"sprites", json::array()},
         {"err", ""}},
        {{"id", "04B"},
         {"label", "Mushroom Grotto — Room $04B"},
         {"dungeon", "Mushroom Grotto"},
         {"img", "rooms/04B.png"},
         {"gfx", "Grotto"},
         {"chests",
          {{{"item", "0x12"}, {"big", false}, {"vanilla_name", "Lamp"}}}},
         {"sprites", json::array()},
         {"err", ""}},
        {{"id", "04C"},
         {"label", "Mushroom Grotto — Room $04C"},
         {"dungeon", "Mushroom Grotto"},
         {"img", "rooms/04C.png"},
         {"gfx", "Grotto"},
         {"chests", json::array()},
         {"sprites", json::array()},
         {"err", ""}}}},
  };
  WriteTextFile(dir / "atlas" / "index.json", index_json.dump(2));

  json pins_json = json::array({{
      {"id", "pin001"},
      {"world", "kalyxo"},
      {"x", 256},
      {"y", 384},
      {"kind", "idea"},
      {"text", "Test pin"},
      {"author", "scawful"},
      {"ts", "2026-11-24T00:00:00Z"},
      {"done", false},
      {"review_status", "approved"},
      {"custom_replies", json::array({{{"id", "r1"}, {"text", "Keep me"}}})},
  }});
  WriteTextFile(dir / "pins.json", pins_json.dump(2));

  json regions_json = json::array({{
      {"id", "toto-ranch"},
      {"name", "Toto Ranch"},
      {"type", "Ranch"},
      {"maps", {"00", "01", "08", "09"}},
      {"revision", 1},
  }});
  WriteTextFile(dir / "regions.json", regions_json.dump(2));

  json world_life_json = {
      {"quests",
       {{{"quest_id", "main_intro"},
         {"label", "Part 00 Arrival"},
         {"category", "main"},
         {"status", "shipped"},
         {"sram_address", "$7EF30F"},
         {"bitmask", "$0F"},
         {"sram_symbol", "Part00Flags"},
         {"map_keys", {"ow:33"}},
         {"has_schedule", false},
         {"notes", "Intro"}}}},
      {"trading_chain",
       {{{"step", 1},
         {"hex", "$01"},
         {"item_label", "Yoshi Doll"},
         {"const", "!TradeStep_YoshiDoll"},
         {"npc_id", "curio_peddler"},
         {"npc_label", "Curio Peddler"},
         {"is_dedicated_npc", true},
         {"map_key", "ow:10"},
         {"map_label", "Kalyxo Overworld $10"},
         {"status", "shipped"},
         {"stage_label", "Buy Yoshi Doll"}}}},
      {"npcs",
       {{{"npc_id", "milk_cart"},
         {"label", "Milk Cart"},
         {"schedule",
          {{{"area", "$00"},
            {"map_key", "ow:00"},
            {"map_label", "Toto Ranch"},
            {"start_hour", 6},
            {"end_hour", 9},
            {"flags_req", "$01"}}}}}}},
      {"scheduled_npcs", {"milk_cart"}},
      {"areas_with_day_night_diff", {"ow:00"}},
      {"maps",
       {{"ow:00",
         {{"key", "ow:00"},
          {"kind", "ow"},
          {"id", "$00"},
          {"label", "Kalyxo Overworld $00"},
          {"world", "kalyxo"},
          {"phases", {{"0", json::array()}, {"1", {1, 2}}, {"2", {1}}}},
          {"night_diff",
           {{"has_diff", true},
            {"added",
             {{{"id", "0x19"},
               {"name", "Poe"},
               {"category", "enemy"},
               {"delta", 1}}}},
            {"removed", json::array()}}}}}}},
  };
  WriteTextFile(dir / "world_life.json", world_life_json.dump(2));
}

TEST(OraclePlanningBoardTest, ResolvesEnvAndProjectBoardDirs) {
  TempDir tmp;
  const fs::path board_dir = tmp.path() / "planning_board";
  fs::create_directories(board_dir);
  WriteTextFile(board_dir / "pins.json", "[]");

  {
    ScopedEnvVar env("ORACLE_PLANNING_BOARD_DIR", board_dir.string());
    EXPECT_EQ(ResolvePlanningBoardDir(nullptr), fs::canonical(board_dir));
  }

  // Fallback via project->planning.review_boards_dir sibling
  project::YazeProject proj;
  const fs::path reviews_dir = tmp.path() / "reviews";
  fs::create_directories(reviews_dir);
  proj.filepath = (tmp.path() / "Oracle.yaze").string();
  proj.planning.review_boards_dir = "reviews";
  {
    ScopedEnvVar env("ORACLE_PLANNING_BOARD_DIR", "");
    EXPECT_EQ(ResolvePlanningBoardDir(&proj), fs::canonical(board_dir));
  }
}

TEST(OraclePlanningBoardTest, LoadsFullSnapshotAndToleratesMissingFiles) {
  TempDir tmp;
  PopulateSyntheticBoard(tmp.path());

  PlanningBoardSnapshot snap;
  ASSERT_TRUE(LoadPlanningBoardSnapshot(tmp.path(), &snap).ok());
  EXPECT_TRUE(snap.board_dir_exists);
  EXPECT_TRUE(snap.atlas_loaded);
  EXPECT_TRUE(snap.index_loaded);
  EXPECT_TRUE(snap.pins_loaded);
  EXPECT_TRUE(snap.regions_loaded);
  EXPECT_TRUE(snap.world_life_loaded);
  EXPECT_EQ(snap.beats.size(), 4u);
  EXPECT_EQ(snap.entries.size(), 6u);
  EXPECT_EQ(snap.rooms.size(), 3u);
  EXPECT_EQ(snap.areas.size(), 2u);
  EXPECT_EQ(snap.pins.size(), 1u);
  EXPECT_EQ(snap.quests.size(), 1u);
  EXPECT_EQ(snap.trading_chain.size(), 1u);

  const TrackerEntry* lamp = snap.FindEntry("lamp");
  ASSERT_NE(lamp, nullptr);
  EXPECT_TRUE(lamp->is_landed);
  EXPECT_FALSE(lamp->is_open);

  const TrackerEntry* rod = snap.FindEntry("portal_rod");
  ASSERT_NE(rod, nullptr);
  EXPECT_TRUE(rod->is_open);

  // Missing optional files still succeed cleanly
  TempDir partial;
  WriteTextFile(partial.path() / "pins.json", "[]");
  PlanningBoardSnapshot partial_snap;
  ASSERT_TRUE(LoadPlanningBoardSnapshot(partial.path(), &partial_snap).ok());
  EXPECT_TRUE(partial_snap.board_dir_exists);
  EXPECT_FALSE(partial_snap.atlas_loaded);
  EXPECT_TRUE(partial_snap.pins_loaded);
}

TEST(OraclePlanningBoardTest, DecodesBase64PngDataUriToRgba) {
  TempDir tmp;
  PopulateSyntheticBoard(tmp.path());
  PlanningBoardSnapshot snap;
  ASSERT_TRUE(LoadPlanningBoardSnapshot(tmp.path(), &snap).ok());
  ASSERT_TRUE(snap.icon_data_uris.contains("moon_pearl"));

  auto img_or = DecodeBase64PngDataUri(snap.icon_data_uris.at("moon_pearl"));
  ASSERT_TRUE(img_or.ok()) << img_or.status();
  EXPECT_EQ(img_or->width, 2);
  EXPECT_EQ(img_or->height, 2);
  ASSERT_EQ(img_or->rgba.size(), 16u);
  EXPECT_EQ(img_or->rgba[0], 255);
  EXPECT_EQ(img_or->rgba[1], 0);
  EXPECT_EQ(img_or->rgba[2], 0);
  EXPECT_EQ(img_or->rgba[3], 255);
}

TEST(OraclePlanningBoardTest,
     ExtractsNavigationTargetsWithoutSramFalsePositives) {
  auto has_target = [](const std::vector<NavigationTarget>& list,
                       const std::string& target) {
    return std::any_of(
        list.begin(), list.end(),
        [&](const NavigationTarget& t) { return t.target == target; });
  };

  const auto origins = ExtractNavigationTargets("Shrine of Origins (0x005 sm)");
  EXPECT_TRUE(has_target(origins, "room:0x005"));

  const auto d1 = ExtractNavigationTargets(
      "D1 Mushroom Grotto (0x04B sm, LANDED c352ef94)");
  EXPECT_TRUE(has_target(d1, "room:0x04B"));
  EXPECT_TRUE(has_target(d1, "dungeon:D1"));

  const auto beach = ExtractNavigationTargets("Loom Beach Catfish (OW $3A)");
  EXPECT_TRUE(has_target(beach, "ow:0x3A"));

  const auto docks =
      ExtractNavigationTargets("Intro Docks Grotto (0x13E, OOSD $1E)");
  EXPECT_TRUE(has_target(docks, "room:0x13E"));
  EXPECT_FALSE(has_target(docks, "ow:0x1E"));

  const auto cave =
      ExtractNavigationTargets("Tail Pond Cave ($E6, Twinrova Curse)");
  EXPECT_TRUE(has_target(cave, "room:0x0E6"));
  EXPECT_TRUE(has_target(cave, "ow:0x2D"));

  const auto wind =
      ExtractNavigationTargets("Wind Tribe Temple ($00F7/$0065, OOSD $28)");
  EXPECT_TRUE(has_target(wind, "room:0x0F7"));
  EXPECT_TRUE(has_target(wind, "room:0x065"));

  const auto sram_check = ExtractNavigationTargets("$7EF357 $7EF359");
  EXPECT_TRUE(sram_check.empty());
}

TEST(OraclePlanningBoardTest, SaveAndToggleAtlasPinPreservesUnknownFields) {
  TempDir tmp;
  PopulateSyntheticBoard(tmp.path());

  AtlasPin updated;
  updated.id = "pin001";
  updated.world = "kalyxo";
  updated.x = 512.0f;
  updated.y = 768.0f;
  updated.kind = "todo";
  updated.text = "Updated pin text";
  updated.author = "scawful";
  updated.ts = "2026-11-24T01:00:00Z";
  updated.done = false;
  updated.review_status = "approved";

  ASSERT_TRUE(SaveAtlasPin(tmp.path(), updated).ok());
  bool new_done = false;
  ASSERT_TRUE(ToggleAtlasPinDone(tmp.path(), "pin001", &new_done).ok());
  EXPECT_TRUE(new_done);

  // Add a fresh pin
  AtlasPin fresh;
  fresh.world = "dungeons";
  fresh.x = 1024.0f;
  fresh.y = 512.0f;
  fresh.kind = "note";
  fresh.text = "New dungeon pin";
  AtlasPin saved_fresh;
  ASSERT_TRUE(SaveAtlasPin(tmp.path(), fresh, &saved_fresh).ok());
  EXPECT_FALSE(saved_fresh.id.empty());

  const json disk = json::parse(ReadTextFile(tmp.path() / "pins.json"));
  ASSERT_EQ(disk.size(), 2u);
  EXPECT_EQ(disk[0].at("text"), "Updated pin text");
  EXPECT_TRUE(disk[0].at("done").get<bool>());
  ASSERT_TRUE(disk[0].contains("custom_replies"));
  EXPECT_EQ(disk[0].at("custom_replies")[0].at("text"), "Keep me");
  EXPECT_EQ(disk[1].at("text"), "New dungeon pin");
}

TEST(OraclePlanningBoardTest, ComputesBeatPhaseAndUpgradeLadderLayouts) {
  TempDir tmp;
  PopulateSyntheticBoard(tmp.path());
  PlanningBoardSnapshot snap;
  ASSERT_TRUE(LoadPlanningBoardSnapshot(tmp.path(), &snap).ok());

  const BeatPhaseGraphLayout phase = ComputeBeatPhaseGraphLayout(snap);
  ASSERT_EQ(phase.beats.size(), 4u);
  EXPECT_EQ(phase.acts.size(), 3u);
  EXPECT_GT(phase.edges.size(), 0u);
  EXPECT_GT(phase.event_band_h, 0.0f);  // maple_t0 creates Maple event band
  EXPECT_EQ(phase.beats[0].items.size(), 2u);
  EXPECT_EQ(phase.beats[1].events.size(), 1u);

  const UpgradeLadderLayout ladders = ComputeUpgradeLadderLayout(snap);
  EXPECT_FALSE(ladders.tracks.empty());
  EXPECT_GT(ladders.total_width, 200.0f);
  EXPECT_GT(ladders.total_height, 100.0f);
  bool found_sword = false;
  for (const auto& t : ladders.tracks) {
    if (t.group_id == "sword") {
      found_sword = true;
      EXPECT_GE(t.nodes.size(), 2u);
      EXPECT_GE(t.links.size(), 1u);
    }
  }
  EXPECT_TRUE(found_sword);
}

TEST(OraclePlanningBoardTest, ComputesDungeonClusterAndGridLayouts) {
  std::vector<AtlasRoom> rooms = {
      {"005", 0x005, "Shrine — Room $005", "Shrine", "", "", "", {}, {}, ""},
      {"04B",
       0x04B,
       "Mushroom Grotto — Room $04B",
       "Mushroom Grotto",
       "",
       "",
       "",
       {},
       {},
       ""},
      {"04C",
       0x04C,
       "Mushroom Grotto — Room $04C",
       "Mushroom Grotto",
       "",
       "",
       "",
       {},
       {},
       ""},
      {"05B",
       0x05B,
       "Mushroom Grotto — Room $05B",
       "Mushroom Grotto",
       "",
       "",
       "",
       {},
       {},
       ""},
  };

  core::DungeonEntry d1;
  d1.id = "D1";
  d1.name = "Mushroom Grotto";
  d1.rooms.push_back({0x04B, "Mushroom Grotto — 04B", "F1", 4, 11, true,
                      "normal", 0, 0, 0, 0, 0});
  d1.rooms.push_back({0x04C, "Mushroom Grotto — 04C", "F1", 4, 12, true,
                      "normal", 0, 0, 0, 0, 0});
  d1.rooms.push_back({0x05B, "Mushroom Grotto — 05B", "F1", 5, 11, true,
                      "normal", 0, 0, 0, 0, 0});

  const DungeonClusterLayout clustered =
      ComputeDungeonClusterLayout(rooms, {d1}, "", false);
  ASSERT_TRUE(clustered.room_positions.contains("04B"));
  ASSERT_TRUE(clustered.room_positions.contains("04C"));
  ASSERT_TRUE(clustered.room_positions.contains("05B"));
  const ImVec2 p4b = clustered.room_positions.at("04B");
  const ImVec2 p4c = clustered.room_positions.at("04C");
  const ImVec2 p5b = clustered.room_positions.at("05B");
  // Contiguous rooms (04B -> 04C is +1 col = +512, 04B -> 05B is +1 row = +512)
  EXPECT_FLOAT_EQ(p4c.x - p4b.x, 512.0f);
  EXPECT_FLOAT_EQ(p4c.y, p4b.y);
  EXPECT_FLOAT_EQ(p5b.x, p4b.x);
  EXPECT_FLOAT_EQ(p5b.y - p4b.y, 512.0f);

  const DungeonClusterLayout grid =
      ComputeDungeonClusterLayout(rooms, {d1}, "", true);
  EXPECT_TRUE(grid.grid_mode);
  const ImVec2 g4b = grid.room_positions.at("04B");
  EXPECT_FLOAT_EQ(g4b.x, 11.0f * 512.0f);
  EXPECT_FLOAT_EQ(g4b.y, 4.0f * 512.0f);
}

TEST(OraclePlanningBoardTest, ZoomToCursorMaintainsWorldAnchorInvariant) {
  const ImVec2 cur_pan(120.0f, -45.0f);
  const float cur_zoom = 0.5f;
  const ImVec2 cursor_rel(410.0f, 260.0f);
  const float next_zoom = 1.25f;

  const ImVec2 next_pan =
      ComputeZoomToCursorPan(cur_zoom, cur_pan, cursor_rel, next_zoom);
  const float world_before_x = (cursor_rel.x - cur_pan.x) / cur_zoom;
  const float world_before_y = (cursor_rel.y - cur_pan.y) / cur_zoom;
  const float world_after_x = (cursor_rel.x - next_pan.x) / next_zoom;
  const float world_after_y = (cursor_rel.y - next_pan.y) / next_zoom;

  EXPECT_NEAR(world_before_x, world_after_x, 1e-3f);
  EXPECT_NEAR(world_before_y, world_after_y, 1e-3f);
}

TEST(OraclePlanningBoardTest, PanelsAndBridgeMeetAdmissionAndHandoffContracts) {
  WorkspaceWindowManager wm;
  wm.RegisterSession(0);
  wm.SetActiveSession(0);

  auto prog = std::make_unique<ItemProgressionPanel>();
  auto atlas = std::make_unique<WorldAtlasPanel>();
  auto apothecary = std::make_unique<ApothecaryPanel>();
  EXPECT_EQ(prog->GetId(), "oracle.item_progression");
  EXPECT_EQ(prog->GetEditorCategory(), "Agent");
  EXPECT_EQ(prog->GetWindowLifecycle(), WindowLifecycle::CrossEditor);
  EXPECT_EQ(atlas->GetId(), "oracle.world_atlas");
  EXPECT_EQ(atlas->GetEditorCategory(), "Agent");
  EXPECT_EQ(atlas->GetWindowLifecycle(), WindowLifecycle::CrossEditor);
  EXPECT_EQ(apothecary->GetId(), "oracle.apothecary");
  EXPECT_EQ(apothecary->GetEditorCategory(), "Agent");
  EXPECT_EQ(apothecary->GetWindowLifecycle(), WindowLifecycle::CrossEditor);

  wm.RegisterWindowContent(std::move(prog));
  wm.RegisterWindowContent(std::move(atlas));
  wm.RegisterWindowContent(std::move(apothecary));
  EXPECT_TRUE(AuditPanelAdmission(wm, 0).empty());

  OracleAtlasBridge::Get().ClearForTest();
  OracleAtlasBridge::Get().FocusDungeonRoom(0x04B, "Lamp", "B02_D1");
  uint64_t serial = 0;
  auto req = OracleAtlasBridge::Get().ConsumeAtlasFocus(&serial);
  ASSERT_TRUE(req.has_value());
  EXPECT_EQ(req->kind, AtlasFocusRequest::Kind::kDungeonRoom);
  EXPECT_EQ(req->numeric_id, 0x04B);
  EXPECT_EQ(req->beat_id, "B02_D1");
  EXPECT_FALSE(OracleAtlasBridge::Get().ConsumeAtlasFocus(&serial).has_value());
}

TEST(OraclePlanningBoardTest, ReconcilesBoardCountsAndChestsDirectlyFromRom) {
  std::vector<uint8_t> data(0x200000, 0x00);
  data[0x7FDC] = 0xFF;
  data[0x7FDD] = 0xFF;
  // Each vanilla light-world screen owns its sprite list. Dark-world screens
  // share this parent table and add their own world offset.
  std::fill_n(data.begin() + zelda3::kOverworldScreenSize, 128, 1);
  for (int map = 0; map < 64; ++map)
    data[zelda3::kOverworldMapParentId + map] = map;

  auto write_word = [&](int pc, uint16_t val) {
    data[pc] = static_cast<uint8_t>(val & 0xFF);
    data[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFF);
  };
  data[0x4CB41] = 0xFF;
  data[0x4CB50] = 0x00;
  data[0x4CB51] = 0xFF;
  for (int i = 0; i < 64; ++i)
    write_word(0x4C881 + i * 2, 0xCB41);
  for (int i = 0; i < 144; ++i)
    write_word(0x4C901 + i * 2, 0xCB41);
  for (int i = 0; i < 144; ++i)
    write_word(0x4CA21 + i * 2, 0xCB41);

  // Add OW sprite on area 0x05 phase 1 (absent in phase 2 -> day/night diff)
  write_word(0x4C901 + 0x05 * 2, 0xCC00);
  data[0x4CC00] = 0x04;
  data[0x4CC01] = 0x06;
  data[0x4CC02] = 0x2D;
  data[0x4CC03] = 0xFF;

  // Room sprite table pointer & room 0x001 sprite
  write_word(zelda3::kRoomsSpritePointer, 0xD62E);
  for (int r = 0; r < zelda3::kNumberOfRooms; ++r) {
    write_word(0x4D62E + r * 2, 0xCB50);
  }
  write_word(0x4D62E + 1 * 2, 0xCE00);
  data[0x4CE00] = 0x00;
  data[0x4CE01] = 0x05;
  data[0x4CE02] = 0x07;
  data[0x4CE03] = 0x2D;
  data[0x4CE04] = 0xFF;

  // Each map has a valid empty item list; $05 owns a single loose item.
  data[zelda3::overworldItemsAddress + 0] = 0;
  data[zelda3::overworldItemsAddress + 1] = 0x80;
  data[zelda3::overworldItemsAddress + 2] = 0x1B;
  data[zelda3::overworldItemsAddressBank] = 0x1B;
  for (int m = 0; m < 128; ++m)
    write_word(0xD8000 + 2 * m, 0x8200);
  write_word(0xD8200, 0xFFFF);
  write_word(0xD8000 + 2 * 5, 0x8210);
  write_word(0xD8210, 0x0102);
  data[0xD8212] = 0x07;
  write_word(0xD8213, 0xFFFF);

  // Chest table at $0A:8000 (PC 0x50000): Room 0x001 has item 0x07
  write_word(zelda3::kChestsLengthPointer, 3);
  data[zelda3::kChestsDataPointer1 + 0] = 0x00;
  data[zelda3::kChestsDataPointer1 + 1] = 0x80;
  data[zelda3::kChestsDataPointer1 + 2] = 0x0A;
  write_word(0x50000, 0x0001);
  data[0x50002] = 0x07;

  Rom rom;
  Rom::LoadOptions opts;
  opts.load_resource_labels = false;
  ASSERT_TRUE(rom.LoadFromData(data, opts).ok());

  PlanningBoardSnapshot snap;
  TrackerEntry fire_rod;
  fire_rod.id = "fire_rod";
  fire_rod.name = "Fire Rod";
  fire_rod.receipt = "0x07";
  snap.entries.push_back(fire_rod);

  auto summary_or = ReconcilePlanningBoardWithRom(&snap, &rom);
  ASSERT_TRUE(summary_or.ok()) << summary_or.status();
  EXPECT_TRUE(snap.rom_reconciled);
  EXPECT_TRUE(summary_or->rom_loaded);
  EXPECT_EQ(summary_or->ow_sprites_found, 1);
  EXPECT_EQ(summary_or->uw_sprites_found, 1);
  EXPECT_EQ(summary_or->uw_chests_found, 1);
  EXPECT_EQ(summary_or->tracker_items_reconciled, 1);
  EXPECT_EQ(summary_or->day_night_diff_areas, 1);

  const AtlasArea* area_05 = snap.FindArea("05");
  ASSERT_NE(area_05, nullptr);
  EXPECT_EQ(area_05->sprites, 1);
  EXPECT_EQ(area_05->items, 1);
  EXPECT_EQ(summary_or->ow_items_found, 1);
  EXPECT_TRUE(area_05->live_rom_reconciled);

  const AtlasRoom* room_001 = snap.FindRoom("001");
  ASSERT_NE(room_001, nullptr);
  EXPECT_EQ(room_001->sprites.size(), 1u);
  EXPECT_EQ(room_001->chests.size(), 1u);
  EXPECT_TRUE(room_001->live_rom_reconciled);

  EXPECT_TRUE(snap.entries[0].rom_reconciled);
  EXPECT_EQ(snap.entries[0].rom_chest_room, 0x001);

  // The board may carry a previous night override that the ROM now removes.
  // Keep its descriptive row while clearing obsolete differences and counts.
  ASSERT_EQ(snap.world_life_maps.size(), 1u);
  ASSERT_TRUE(snap.world_life_maps[0].has_diff);
  snap.world_life_maps[0].id = "$05";  // world_life.json spelling
  snap.world_life_maps[0].label = "Village";
  ASSERT_TRUE(rom.WriteShort(0x4CA21 + 0x05 * 2, 0xCC00).ok());
  auto refreshed = ReconcilePlanningBoardWithRom(&snap, &rom);
  ASSERT_TRUE(refreshed.ok()) << refreshed.status();
  EXPECT_EQ(refreshed->day_night_diff_areas, 0);
  ASSERT_EQ(snap.world_life_maps.size(), 1u);
  const auto& village = snap.world_life_maps[0];
  EXPECT_EQ(village.label, "Village");
  EXPECT_FALSE(village.has_diff);
  EXPECT_EQ(village.day_count, 1);
  EXPECT_EQ(village.night_count, 1);
  EXPECT_TRUE(village.added.empty());
  EXPECT_TRUE(village.removed.empty());

  // A failed refresh must preserve the last complete snapshot.
  ASSERT_TRUE(rom.WriteShort(0x4D62E + 2, 0x0001).ok());
  EXPECT_FALSE(ReconcilePlanningBoardWithRom(&snap, &rom).ok());
  EXPECT_EQ(snap.FindRoom("001")->sprites.size(), 1u);
  EXPECT_EQ(snap.FindArea("05")->items, 1);
}

}  // namespace
}  // namespace yaze::editor
