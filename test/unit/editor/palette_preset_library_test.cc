#include "core/palette_preset_library.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "app/editor/palette/palette_editor.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/util/palette_manager.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

class PalettePresetLibraryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gfx::PaletteManager::Get().ResetForTesting();
    temp_dir_ =
        std::filesystem::temp_directory_path() /
        ("yaze_palette_preset_lib_" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(temp_dir_);
  }

  void TearDown() override {
    gfx::PaletteManager::Get().ResetForTesting();
    std::error_code ec;
    std::filesystem::remove_all(temp_dir_, ec);
  }

  std::filesystem::path temp_dir_;
};

TEST_F(PalettePresetLibraryTest, PalBinaryAndJsonRoundTripAndFilter) {
  const auto preset_dir =
      core::PalettePresetLibrary::DefaultDirectoryForProject(temp_dir_);
  core::PalettePresetLibrary lib;
  core::PalettePresetEntry keep;
  keep.name = "Torchlit Cold Bastion";
  keep.zone = "Keep";
  keep.group = "dungeon_main";
  keep.notes = "Stone wall slate";
  keep.bgr555_colors = {0x0421, 0x14A5, 0x294A, 0x4631, 0x7FFF};
  ASSERT_TRUE(lib.SavePreset(preset_dir, keep).ok());

  core::PalettePresetEntry prison;
  prison.name = "Cell Shadows";
  prison.zone = "Prison";
  prison.group = "dungeon_main";
  prison.bgr555_colors = {0x0000, 0x0842, 0x1CE7};
  ASSERT_TRUE(lib.SavePreset(preset_dir, prison).ok());

  auto reloaded = core::PalettePresetLibrary::LoadFromDirectory(preset_dir);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_EQ(reloaded->entries().size(), 2u);
  EXPECT_EQ(reloaded->Filter("Keep", "").size(), 1u);
  EXPECT_EQ(reloaded->Filter("", "torchlit").size(), 1u);

  const auto pal_path = preset_dir / "keep" / "keep_torchlit_cold_bastion.pal";
  auto words = core::ReadBgr555PalFile(pal_path);
  ASSERT_TRUE(words.ok()) << words.status();
  EXPECT_EQ(*words, keep.bgr555_colors);

  ASSERT_TRUE(
      reloaded->RemovePreset(preset_dir, "keep_torchlit_cold_bastion").ok());
  EXPECT_EQ(reloaded->entries().size(), 1u);
}

TEST_F(PalettePresetLibraryTest,
       AuditionRestoresBaselineWithoutDirtyingManager) {
  zelda3::GameData game_data;
  std::vector<gfx::SnesColor> orig_colors(15, gfx::SnesColor(0x1111));
  gfx::SnesPalette pal(orig_colors);
  game_data.palette_groups.dungeon_main.AddPalette(pal);

  gfx::PaletteManager::Get().Initialize(&game_data);

  PaletteEditor editor;
  editor.SetGameData(&game_data);
  editor.SetSelectedGroup("dungeon_main");

  core::PalettePresetEntry preset;
  preset.id = "test_audition";
  preset.name = "Audition Slate";
  preset.zone = "Keep";
  preset.bgr555_colors = {0x001F, 0x03E0, 0x7C00};

  ASSERT_TRUE(editor.BeginOrUpdatePresetAudition(preset).ok());
  EXPECT_TRUE(editor.audition_state().active);
  EXPECT_EQ(game_data.palette_groups.dungeon_main.palette_ref(0)[0].snes(),
            0x001F);
  EXPECT_FALSE(gfx::PaletteManager::Get().HasUnsavedChanges());

  editor.EndPresetAudition();
  EXPECT_FALSE(editor.audition_state().active);
  EXPECT_EQ(game_data.palette_groups.dungeon_main.palette_ref(0)[0].snes(),
            0x1111);
  EXPECT_FALSE(gfx::PaletteManager::Get().HasUnsavedChanges());

  ASSERT_TRUE(editor.ApplyPresetToActiveRow(preset).ok());
  EXPECT_EQ(game_data.palette_groups.dungeon_main.palette_ref(0)[0].snes(),
            0x001F);
  EXPECT_TRUE(gfx::PaletteManager::Get().HasUnsavedChanges());
  EXPECT_TRUE(editor.CanUndo());
}

}  // namespace
}  // namespace yaze::editor
