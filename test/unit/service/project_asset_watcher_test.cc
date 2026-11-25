#include "app/service/project_asset_watcher.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "core/project.h"
#include "unique_temp_path.h"

namespace yaze::app::service {
namespace {

namespace fs = std::filesystem;

class ScopedTempDir {
 public:
  explicit ScopedTempDir(fs::path path) : path_(std::move(path)) {
    fs::create_directories(path_);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

void WriteBytes(const fs::path& file, const std::string& content) {
  fs::create_directories(file.parent_path());
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << file;
  out << content;
  ASSERT_TRUE(out.good()) << file;
}

// Bump both content size and mtime by +2 seconds so coarse filesystems never
// miss a rapid test write.
void TouchWithContent(const fs::path& file, const std::string& content,
                      int step_seconds = 2) {
  WriteBytes(file, content);
  std::error_code ec;
  const auto now = fs::file_time_type::clock::now();
  fs::last_write_time(file, now + std::chrono::seconds(step_seconds), ec);
}

TEST(ProjectAssetWatcherTest, BaselineIsQuietAndDebouncesGranularFlags) {
  ScopedTempDir dir(yaze::test::UniqueTempPath("asset_watcher_debounce"));
  const fs::path proj_file = dir.path() / "project.yaze";
  const fs::path rom_file = dir.path() / "game.sfc";
  const fs::path code_dir = dir.path() / "code";
  const fs::path sheets_file =
      code_dir / "Data" / "graphics" / "source_sprite_sheets.json";
  const fs::path manifest_file =
      code_dir / "Data" / "graphics" / "custom_gfx_manifest.json";
  const fs::path wall_profiles =
      code_dir / "Dungeons" / "Data" / "wall_profiles" / "wall_profiles.json";
  const fs::path kit_file = code_dir / "Dungeons" / "Data" / "wall_profiles" /
                            "kits" / "base.kit.json";
  const fs::path obj_bin =
      code_dir / "Dungeons" / "Objects" / "Data" / "custom.bin";
  const fs::path plan_file = dir.path() / "project_plan.json";
  const fs::path queue_file = dir.path() / "proposals" / "proposal-queue.json";
  const fs::path board_file =
      dir.path() / "review_boards" / "b1" / "board.json";
  const fs::path showcase_file =
      dir.path() / ".workspace" / "reviews" / "card1.json";

  WriteBytes(proj_file, "[project]\nname=Test\n");
  WriteBytes(rom_file, "ROMDATA0");
  WriteBytes(sheets_file, "{}");
  WriteBytes(manifest_file, "{}");
  WriteBytes(wall_profiles, "{}");
  WriteBytes(kit_file, "{}");
  WriteBytes(obj_bin, "BIN");
  WriteBytes(plan_file, "{}");
  WriteBytes(queue_file, "[]");
  WriteBytes(board_file, "{}");
  WriteBytes(showcase_file, "{}");

  project::YazeProject project;
  project.name = "Test";
  project.filepath = proj_file.string();
  project.rom_filename = "game.sfc";
  project.code_folder = "code";
  project.planning.file = "project_plan.json";
  project.planning.proposals_dir = "proposals";
  project.planning.review_boards_dir = "review_boards";

  ProjectAssetWatcher watcher(
      {.debounce_window = std::chrono::milliseconds(150),
       .max_coalesce_window = std::chrono::milliseconds(1000)});
  watcher.BindProject(&project);

  const auto t0 =
      ProjectAssetWatcher::Clock::time_point(std::chrono::milliseconds(1000));
  EXPECT_FALSE(watcher.Poll(t0).any());

  // Modify sheets and wall kits in a burst: must stay pending until quiet for
  // 150ms, then coalesce both flags into one emission.
  TouchWithContent(sheets_file, "{\"v\":1}", 2);
  auto c1 = watcher.Poll(t0 + std::chrono::milliseconds(10));
  EXPECT_FALSE(c1.any());
  EXPECT_TRUE(watcher.has_pending_changes());

  TouchWithContent(kit_file, "{\"kit\":1}", 4);
  auto c2 = watcher.Poll(t0 + std::chrono::milliseconds(60));
  EXPECT_FALSE(c2.any());

  // Before debounce_window after last change at t0 + 60ms -> still buffered.
  EXPECT_FALSE(watcher.Poll(t0 + std::chrono::milliseconds(180)).any());

  // At t0 + 210ms (150ms after t0 + 60ms) -> emits coalesced flags!
  const auto emitted = watcher.Poll(t0 + std::chrono::milliseconds(210));
  EXPECT_FALSE(watcher.has_pending_changes());
  EXPECT_TRUE(emitted.sheets_changed);
  EXPECT_TRUE(emitted.wall_kits_changed);
  EXPECT_FALSE(emitted.rom_dirty);
  EXPECT_FALSE(emitted.custom_objects_changed);
  EXPECT_FALSE(emitted.descriptor_changed);
  EXPECT_FALSE(emitted.proposals_changed);
  EXPECT_FALSE(emitted.review_boards_changed);
  EXPECT_FALSE(emitted.plan_changed);

  // Subsequent poll without edits produces nothing.
  EXPECT_FALSE(watcher.Poll(t0 + std::chrono::milliseconds(500)).any());
}

TEST(ProjectAssetWatcherTest, DetectsEveryTrackedCategoryIndependently) {
  ScopedTempDir dir(yaze::test::UniqueTempPath("asset_watcher_categories"));
  const fs::path proj_file = dir.path() / "project.yaze";
  const fs::path rom_file = dir.path() / "game.sfc";
  const fs::path code_dir = dir.path() / "code";
  const fs::path custom_manifest =
      code_dir / "Data" / "graphics" / "custom_gfx_manifest.json";
  const fs::path wall_profiles =
      code_dir / "Dungeons" / "Data" / "wall_profiles" / "wall_profiles.json";
  const fs::path custom_obj_dir = dir.path() / "custom_objects";
  const fs::path plan_file = dir.path() / "project_plan.json";
  const fs::path queue_file = dir.path() / "proposals" / "proposal-queue.json";
  const fs::path review_dir = dir.path() / ".workspace" / "reviews";

  WriteBytes(proj_file, "[project]\nname=Cats\n");
  WriteBytes(rom_file, "ROM");
  WriteBytes(custom_manifest, "{}");
  WriteBytes(wall_profiles, "{}");
  fs::create_directories(custom_obj_dir);
  WriteBytes(plan_file, "{}");
  WriteBytes(queue_file, "[]");
  fs::create_directories(review_dir);

  project::YazeProject project;
  project.name = "Cats";
  project.filepath = proj_file.string();
  project.rom_filename = "game.sfc";
  project.code_folder = "code";
  project.custom_objects_folder = "custom_objects";
  project.planning.file = "project_plan.json";
  project.planning.proposals_dir = "proposals";

  ProjectAssetWatcher watcher(
      {.debounce_window = std::chrono::milliseconds(0),
       .max_coalesce_window = std::chrono::milliseconds(0)});
  watcher.BindProject(&project);

  auto t = ProjectAssetWatcher::Clock::now();
  const auto poll_next = [&](auto fn) {
    fn();
    t += std::chrono::milliseconds(10);
    return watcher.Poll(t);
  };

  auto c = poll_next([&] { TouchWithContent(rom_file, "ROM_V2", 2); });
  EXPECT_TRUE(c.rom_dirty);
  EXPECT_FALSE(c.sheets_changed);

  c = poll_next([&] { TouchWithContent(custom_manifest, "{\"a\":1}", 3); });
  EXPECT_TRUE(c.sheets_changed);

  c = poll_next([&] { TouchWithContent(wall_profiles, "{\"w\":1}", 4); });
  EXPECT_TRUE(c.wall_kits_changed);

  c = poll_next(
      [&] { TouchWithContent(custom_obj_dir / "track.bin", "OBJDATA", 5); });
  EXPECT_TRUE(c.custom_objects_changed);

  c = poll_next(
      [&] { TouchWithContent(proj_file, "[project]\nname=Cats2\n", 6); });
  EXPECT_TRUE(c.descriptor_changed);

  c = poll_next([&] { TouchWithContent(queue_file, "[{\"id\":\"1\"}]", 7); });
  EXPECT_TRUE(c.proposals_changed);

  c = poll_next(
      [&] { TouchWithContent(review_dir / "showcase.json", "{\"s\":1}", 8); });
  EXPECT_TRUE(c.review_boards_changed);

  c = poll_next([&] { TouchWithContent(plan_file, "{\"beats\":[]}", 9); });
  EXPECT_TRUE(c.plan_changed);

  // RefreshBaseline suppresses self-writes cleanly.
  TouchWithContent(rom_file, "ROM_SELF_SAVE", 10);
  watcher.RefreshBaseline();
  EXPECT_FALSE(watcher.Poll(t + std::chrono::milliseconds(50)).any());
}

}  // namespace
}  // namespace yaze::app::service
