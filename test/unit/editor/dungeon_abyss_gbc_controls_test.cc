#include "app/editor/dungeon/dungeon_abyss_gbc_controls.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/dungeon/dungeon_project_wall_kit_controls.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

TEST(DungeonAbyssGbcControllerTest, AutoUsesOnlyAssignedRooms) {
  const auto root = test::UniqueTempPath("abyss_preview_world");
  const auto dir = root / zelda3::abyss_gbc::kDataDirRelative;
  const absl::Cleanup cleanup = [&] {
    std::filesystem::remove_all(root);
  };
  std::filesystem::create_directories(dir);
  std::ofstream(dir / zelda3::abyss_gbc::kStylesFileName) << R"({
    "schema_version": 1,
    "styles": [{"name":"cave","rooms":["0x00C"],"more_rooms":["0x07B"]}]
  })";
  project::YazeProject project;
  project.code_folder = root.string();
  DungeonAbyssGbcController controller;
  controller.SetProject(&project);
  ASSERT_TRUE(controller.available());
  EXPECT_FALSE(controller.UsesAbyssWorld(0x37));
  EXPECT_TRUE(controller.UsesAbyssWorld(0x0C));
  EXPECT_TRUE(controller.UsesAbyssWorld(0x7B));
  EXPECT_FALSE(controller.UsesAbyssWorld(0x37));

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  auto room = std::make_unique<zelda3::Room>(0x37, &rom);
  zelda3::WallKitRoomProfile profile;
  profile.class_words[0x33] = {0x1CC6};
  auto& primary = profile.primary_world_override.emplace();
  primary.room_id = room->id();
  primary.class_words[0x33] = {0x18C6};
  room->SetProjectWallProfileFallback(profile);
  auto check_word = [&](uint16_t expected) {
    controller.ApplyToRoom(*room);
    auto active = room->ResolveActiveWallProfile();
    ASSERT_TRUE(active.ok()) << active.status();
    ASSERT_TRUE(active->has_value());
    EXPECT_EQ((*active)->class_words.at(0x33).at(0), expected);
  };
  check_word(0x18C6);

  // A manual world choice also covers rooms with no alternate sheets.
  controller.SetWorldOverride(true);
  EXPECT_TRUE(controller.UsesAbyssWorld(0x37));
  check_word(0x1CC6);
  controller.SetWorldOverride(false);
  check_word(0x18C6);
  EXPECT_FALSE(controller.UsesAbyssWorld(0x0C));
  controller.SetWorldOverride(true);
  controller.SetWorldOverride(std::nullopt);
  check_word(0x18C6);
  EXPECT_TRUE(controller.UsesAbyssWorld(0x0C));
  EXPECT_FALSE(controller.UsesAbyssWorld(0x37));

  controller.SetWorldOverride(true);
  controller.SetProject(nullptr);
  controller.SetProject(&project);
  EXPECT_FALSE(controller.UsesAbyssWorld(0x37));
}

TEST(DungeonAbyssGbcControllerTest,
     SameRoomSwitchesWallWordsAndPreservesLivePalette) {
  const auto root = test::UniqueTempPath("abyss_wall_preview");
  const absl::Cleanup cleanup = [&] {
    std::filesystem::remove_all(root);
  };
  const auto styles = root / zelda3::abyss_gbc::kDataDirRelative;
  const auto walls = root / "Dungeons/Data/wall_profiles";
  std::filesystem::create_directories(styles);
  std::filesystem::create_directories(walls);
  std::ofstream(styles / zelda3::abyss_gbc::kStylesFileName) << R"({
    "schema_version":1,"styles":[{"name":"cave","rooms":["0x107"]}]})";
  std::ofstream(walls / "wall_profiles.json") << R"({
    "profiles":[{"id":1,"name":"normal","words":"normal.json"},
                {"id":6,"name":"other","words":"other.json"}],
    "groups":[{"profile":"normal","rooms":["107","102"]},
              {"profile":"other","world":"abyss","rooms":["107","102"]}]})";
  std::ofstream(walls / "normal.json")
      << R"({"profile":"normal","classes":{"001":["$1242"]}})";
  std::ofstream(walls / "other.json")
      << R"({"profile":"other","classes":{"001":["$1443"]}})";
  project::YazeProject project;
  project.code_folder = root.string();
  DungeonAbyssGbcController worlds;
  DungeonProjectWallKitController kits;
  worlds.SetProject(&project);
  kits.SetProject(&project, &worlds);
  ASSERT_TRUE(kits.available());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto room = std::make_unique<zelda3::Room>(0x107, &rom);
  auto neighbor = std::make_unique<zelda3::Room>(0x102, &rom);
  const std::vector<uint16_t> manual(90, 0x1357);
  kits.SetLivePaletteOverride(room->id(), manual);
  auto check = [&](zelda3::Room& target, bool alternate) {
    kits.ApplyToRoom(target);
    worlds.ApplyToRoom(target);
    auto profile = target.ResolveActiveWallProfile();
    ASSERT_TRUE(profile.ok() && profile->has_value()) << profile.status();
    EXPECT_EQ((*profile)->profile_id, alternate ? 6 : 1);
    EXPECT_EQ((*profile)->class_words.at(1).front(),
              alternate ? 0x1443 : 0x1242);
    if (target.id() == room->id()) {
      EXPECT_EQ((*profile)->expanded_palette_words, manual);
    } else {
      EXPECT_TRUE((*profile)->expanded_palette_words.empty());
    }
  };
  check(*room, true);
  check(*neighbor, false);
  worlds.SetWorldOverride(false);
  check(*room, false);
  worlds.SetWorldOverride(true);
  check(*room, true);
  check(*neighbor, true);
  worlds.SetWorldOverride(std::nullopt);
  check(*neighbor, false);
  check(*room, true);
  kits.SetProject(&project, &worlds);
  check(*room, true);
  project::YazeProject other;
  other.code_folder = root.string();
  worlds.SetProject(&other);
  kits.SetProject(&other, &worlds);
  kits.ApplyToRoom(*room);
  ASSERT_TRUE(room->project_wall_profile_fallback().has_value());
  EXPECT_TRUE(
      room->project_wall_profile_fallback()->expanded_palette_words.empty());
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonAbyssGbcControllerTest,
     AlternateRowsAreRenderOnlyAndRestoreOnExit) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  zelda3::GameData data;
  data.main_blockset_ids[0x0D][0] = 0x34;
  data.main_blockset_ids[0x0B][0] = 0x31;
  data.room_blockset_ids[0x0D][0] = 0x45;
  data.paletteset_ids[0x18][0] = 0x2A;
  auto room = std::make_unique<zelda3::Room>(0xAC, &rom, &data);
  const auto blockset = room->blockset();
  const auto palette = room->palette();
  room->SetRenderEntranceBlockset(0x0B);
  zelda3::WallKitRoomProfile profile;
  profile.profile_id = 4;
  room->SetProjectWallProfileFallback(profile);
  auto style = std::make_shared<zelda3::abyss_gbc::StyleView>();
  style->header = zelda3::abyss_gbc::StyleView::Header{0x0D, 0x0D, 0x18};
  style->palette.AddColor(gfx::SnesColor(uint16_t{0x1111}));
  gfx::SnesPalette manual;
  manual.AddColor(gfx::SnesColor(uint16_t{0x2222}));
  room->SetDungeonPaletteOverride(manual);
  for (bool abyss : {true, false, true, false}) {
    room->SetAbyssWorldPreview(abyss);
    room->SetAbyssStylePreview(abyss ? style : nullptr);
    room->LoadRoomGraphics();
    EXPECT_EQ(room->resolved_main_blockset(), abyss ? 0x0D : 0x0B);
    EXPECT_EQ(room->blocks()[0], abyss ? 0x34 : 0x31);
    if (abyss) {
      EXPECT_EQ(room->blocks()[3], 0x45);
      ASSERT_TRUE(room->compiled_wall_profile().has_value());
      EXPECT_EQ(room->compiled_wall_profile()->palette, 0x2A);
    }
    EXPECT_EQ(room->render_entrance_blockset(), 0x0B);
    EXPECT_EQ(room->blockset(), blockset);
    EXPECT_EQ(room->palette(), palette);
    auto colors = room->ResolveActiveDungeonPalette();
    ASSERT_EQ(colors.size(), 1);
    EXPECT_EQ(colors[0].snes(), 0x2222);
    EXPECT_FALSE(room->HasUnsavedChanges());
  }
  room->SetDungeonPaletteOverride(std::nullopt);
  room->SetAbyssWorldPreview(true);
  room->SetAbyssStylePreview(style);
  room->SetPalettePreview(0x12);
  room->LoadRoomGraphics();
  EXPECT_EQ(room->palette_preview(), 0x12);
  EXPECT_FALSE(room->HasWallKitPaletteOverride());
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonAbyssGbcControllerTest, MissingStyleConfigKeepsPrimaryWorld) {
  project::YazeProject project;
  DungeonAbyssGbcController controller;
  controller.SetProject(&project);
  EXPECT_FALSE(controller.available());
  controller.SetWorldOverride(true);
  EXPECT_FALSE(controller.UsesAbyssWorld(0x37));
}

}  // namespace
}  // namespace yaze::editor
