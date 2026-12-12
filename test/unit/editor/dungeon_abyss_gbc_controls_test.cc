#include "app/editor/dungeon/dungeon_abyss_gbc_controls.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/room.h"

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
