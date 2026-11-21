#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "app/editor/system/session/background_command_task.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "unique_temp_path.h"

namespace yaze::editor {

struct DungeonWallKitStudioPanelTestPeer {
  static void SyncManifests(DungeonWallKitStudioPanel& panel,
                            bool force = false) {
    panel.SyncProjectManifests(force);
  }
  static void LoadManifest(DungeonWallKitStudioPanel& panel,
                           const std::filesystem::path& path) {
    panel.LoadManifestPath(path);
  }
  static void SetWordsPath(DungeonWallKitStudioPanel& panel,
                           const std::string& path) {
    std::fill(panel.words_path_buf_.begin(), panel.words_path_buf_.end(), '\0');
    const size_t n = std::min(path.size(), panel.words_path_buf_.size() - 1);
    std::memcpy(panel.words_path_buf_.data(), path.data(), n);
  }
  static absl::Status MutateWord(DungeonWallKitStudioPanel& panel,
                                 uint16_t class_id, size_t index,
                                 uint16_t word) {
    return panel.words_file_.SetWord(class_id, index, word);
  }
  static void ConfigureStage(DungeonWallKitStudioPanel& panel,
                             const std::string& kit_id,
                             const std::string& label, bool register_profile,
                             bool assign_current_room) {
    std::fill(panel.stage_new_id_buf_.begin(), panel.stage_new_id_buf_.end(),
              '\0');
    std::fill(panel.stage_label_buf_.begin(), panel.stage_label_buf_.end(),
              '\0');
    const size_t id_len =
        std::min(kit_id.size(), panel.stage_new_id_buf_.size() - 1);
    std::memcpy(panel.stage_new_id_buf_.data(), kit_id.data(), id_len);
    const size_t lbl_len =
        std::min(label.size(), panel.stage_label_buf_.size() - 1);
    std::memcpy(panel.stage_label_buf_.data(), label.data(), lbl_len);
    panel.stage_register_profile_ = register_profile;
    panel.stage_assign_current_room_ = assign_current_room;
  }
};

namespace {

namespace fs = std::filesystem;

void WriteTextFile(const fs::path& path, const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
  ASSERT_TRUE(out.good()) << path;
}

std::string ReadTextFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

bool CanExecutePython3InChildShell() {
  static const bool kAvailable = []() {
    BackgroundCommandTask probe;
    return probe.Start("python3 -c \"import sys\"", "").ok() &&
           probe.Wait().ok();
  }();
  return kAvailable;
}

class DungeonWallKitStudioPanelTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = test::UniqueTempPath("wall_kit_studio_panel");
    code_dir_ = root_ / "Core";
    fs::create_directories(code_dir_ / "Scripts" / "Generate");
    fs::create_directories(code_dir_ / "Dungeons" / "Data" / "wall_profiles");

    words_path_ = code_dir_ / "Dungeons" / "Data" / "wall_profiles" /
                  "stone_keep.words.json";
    WriteTextFile(
        words_path_,
        R"({"profile":"stone_keep","classes":{"100":["$1453","$1454"]}})");

    wall_profiles_path_ = code_dir_ / "Dungeons" / "Data" / "wall_profiles" /
                          "wall_profiles.json";
    WriteTextFile(wall_profiles_path_, R"({
  "profiles": [
    {"id": 1, "name": "stone_keep", "kit": "stone_keep", "words_file": "stone_keep.words.json"}
  ],
  "groups": [
    {"name": "north_bastion", "profile": "stone_keep", "rooms": ["0x0AE"]}
  ]
})");

    WriteTextFile(code_dir_ / "Scripts" / "Generate" / "gen_wall_profiles.py",
                  "import pathlib\n"
                  "pathlib.Path('rebuild_ran.txt').write_text('built')\n");

    WriteTextFile(
        code_dir_ / "Scripts" / "Generate" / "stage_wall_kit.py",
        "import pathlib, sys\n"
        "pathlib.Path('staged_ran.txt').write_text(' '.join(sys.argv[1:]))\n");

    project_.name = "WallKitTest";
    project_.filepath = (root_ / "WallKitTest.yaze").string();
    project_.code_folder = code_dir_.string();
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  fs::path root_;
  fs::path code_dir_;
  fs::path words_path_;
  fs::path wall_profiles_path_;
  project::YazeProject project_;
};

TEST_F(DungeonWallKitStudioPanelTest,
       RebuildProfilesRetainsDirtyFlagAndSurfacesErrorOnSaveFailure) {
  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  DungeonWallKitStudioPanelTestPeer::SyncManifests(panel);

  ASSERT_TRUE(panel.words_file().loaded());
  ASSERT_FALSE(panel.words_file().dirty());

  // Mutate a pattern word in memory so saving is required before rebuilding.
  ASSERT_TRUE(
      DungeonWallKitStudioPanelTestPeer::MutateWord(panel, 0x100, 0, 0x2468)
          .ok());
  EXPECT_TRUE(panel.words_file().dirty());

  // First test empty words path: SaveWordsFile fails, dirty stays true,
  // gen_wall_profiles.py must NOT run.
  DungeonWallKitStudioPanelTestPeer::SetWordsPath(panel, "");
  EXPECT_FALSE(panel.RebuildProfiles().ok());
  EXPECT_TRUE(panel.words_file().dirty());
  EXPECT_TRUE(panel.pattern_status_is_error());
  EXPECT_FALSE(panel.pattern_status().empty());
  EXPECT_FALSE(panel.cli_task_active());
  EXPECT_FALSE(fs::exists(code_dir_ / "rebuild_ran.txt"));

  // Next test SaveToFile failure when the parent path is an existing regular
  // file: error must propagate, dirty must stay true, and disk must not be
  // rebuilt stale.
  const fs::path bad_path = words_path_ / "blocked.words.json";
  DungeonWallKitStudioPanelTestPeer::SetWordsPath(panel, bad_path.string());
  const auto bad_status = panel.RebuildProfiles();
  EXPECT_FALSE(bad_status.ok());
  EXPECT_TRUE(panel.words_file().dirty());
  EXPECT_TRUE(panel.pattern_status_is_error());
  EXPECT_NE(panel.pattern_status().find("Cannot rebuild profiles"),
            std::string::npos);
  EXPECT_FALSE(panel.cli_task_active());
  EXPECT_FALSE(fs::exists(code_dir_ / "rebuild_ran.txt"));

  // Restoring a valid path allows save + rebuild to succeed cleanly.
  DungeonWallKitStudioPanelTestPeer::SetWordsPath(panel, words_path_.string());
  if (!CanExecutePython3InChildShell()) {
    GTEST_SKIP() << "Working python3 executable unavailable in child shell "
                    "PATH (e.g. Windows Store alias stub)";
  }
  ASSERT_TRUE(panel.RebuildProfiles().ok());
  ASSERT_TRUE(panel.WaitForBackgroundTask().ok());
  EXPECT_FALSE(panel.words_file().dirty());
  EXPECT_FALSE(panel.pattern_status_is_error());
  EXPECT_TRUE(fs::exists(code_dir_ / "rebuild_ran.txt"));
  EXPECT_NE(ReadTextFile(words_path_).find("$2468"), std::string::npos);
}

TEST_F(DungeonWallKitStudioPanelTest,
       StageKitRejectsDuplicateRoomOwnershipPreWriteEvenWhenStylesSelected) {
  // Also create a secondary room-styles manifest and select it in Tab 1 so we
  // prove Stage Kit still checks wall_profiles.json group ownership pre-write.
  const fs::path styles_path = code_dir_ / "Dungeons" / "Data" / "styles.json";
  WriteTextFile(styles_path,
                R"({"styles":[{"name":"generic_style","rooms":["0x001"]}]})");

  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  DungeonWallKitStudioPanelTestPeer::SyncManifests(panel);
  DungeonWallKitStudioPanelTestPeer::LoadManifest(panel, styles_path);

  panel.SetCurrentRoomId(0x0AE);
  DungeonWallKitStudioPanelTestPeer::ConfigureStage(
      panel, "brick_sanctum", "Brick Sanctum",
      /*register_profile=*/true, /*assign_current_room=*/true);

  const auto dup_status = panel.StageWallKit();
  EXPECT_FALSE(dup_status.ok());
  EXPECT_TRUE(panel.stage_status_is_error());
  EXPECT_NE(panel.stage_status().find("$0AE"), std::string::npos);
  EXPECT_NE(panel.stage_status().find("north_bastion"), std::string::npos);
  EXPECT_NE(panel.stage_status().find("stone_keep"), std::string::npos);
  EXPECT_FALSE(panel.cli_task_active());
  EXPECT_FALSE(fs::exists(code_dir_ / "staged_ran.txt"));

  // Unowned room ($0AF) stages cleanly when requested.
  if (!CanExecutePython3InChildShell()) {
    GTEST_SKIP() << "Working python3 executable unavailable in child shell "
                    "PATH (e.g. Windows Store alias stub)";
  }
  panel.SetCurrentRoomId(0x0AF);
  ASSERT_TRUE(panel.StageWallKit().ok());
  ASSERT_TRUE(panel.WaitForBackgroundTask().ok());
  EXPECT_FALSE(panel.stage_status_is_error());
  EXPECT_TRUE(fs::exists(code_dir_ / "staged_ran.txt"));
  EXPECT_NE(ReadTextFile(code_dir_ / "staged_ran.txt").find("--room 0AF"),
            std::string::npos);
}

TEST_F(DungeonWallKitStudioPanelTest,
       StageKitFailsClosedOnUnreadableWallProfilesManifest) {
  WriteTextFile(wall_profiles_path_, "{malformed");

  DungeonWallKitStudioPanel panel;
  panel.SetProject(&project_);
  DungeonWallKitStudioPanelTestPeer::SyncManifests(panel);
  panel.SetCurrentRoomId(0x0AF);
  DungeonWallKitStudioPanelTestPeer::ConfigureStage(
      panel, "brick_sanctum", "Brick Sanctum",
      /*register_profile=*/true, /*assign_current_room=*/true);

  EXPECT_FALSE(panel.StageWallKit().ok());
  EXPECT_TRUE(panel.stage_status_is_error());
  EXPECT_FALSE(panel.cli_task_active());
  EXPECT_FALSE(fs::exists(code_dir_ / "staged_ran.txt"));
}

}  // namespace
}  // namespace yaze::editor
