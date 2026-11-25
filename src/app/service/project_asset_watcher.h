#ifndef YAZE_APP_SERVICE_PROJECT_ASSET_WATCHER_H_
#define YAZE_APP_SERVICE_PROJECT_ASSET_WATCHER_H_

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace yaze::project {
struct YazeProject;
}  // namespace yaze::project

namespace yaze::app::service {

struct ProjectAssetWatchChanges {
  bool rom_dirty = false;
  bool sheets_changed = false;
  bool wall_kits_changed = false;
  bool custom_objects_changed = false;
  bool descriptor_changed = false;
  bool proposals_changed = false;
  bool review_boards_changed = false;
  bool plan_changed = false;

  bool any() const {
    return rom_dirty || sheets_changed || wall_kits_changed ||
           custom_objects_changed || descriptor_changed || proposals_changed ||
           review_boards_changed || plan_changed;
  }

  void MergeFrom(const ProjectAssetWatchChanges& other) {
    rom_dirty = rom_dirty || other.rom_dirty;
    sheets_changed = sheets_changed || other.sheets_changed;
    wall_kits_changed = wall_kits_changed || other.wall_kits_changed;
    custom_objects_changed =
        custom_objects_changed || other.custom_objects_changed;
    descriptor_changed = descriptor_changed || other.descriptor_changed;
    proposals_changed = proposals_changed || other.proposals_changed;
    review_boards_changed =
        review_boards_changed || other.review_boards_changed;
    plan_changed = plan_changed || other.plan_changed;
  }
};

struct ProjectAssetWatchPaths {
  std::filesystem::path rom_file;
  std::filesystem::path descriptor_file;
  std::vector<std::filesystem::path> sheet_files;
  std::vector<std::filesystem::path> wall_kit_files;
  std::vector<std::filesystem::path> wall_kit_dirs;
  std::vector<std::filesystem::path> custom_object_dirs;
  std::vector<std::filesystem::path> plan_files;
  std::vector<std::filesystem::path> proposal_files;
  std::vector<std::filesystem::path> review_board_dirs;
};

struct ProjectAssetWatcherConfig {
  std::chrono::milliseconds debounce_window{150};
  std::chrono::milliseconds max_coalesce_window{1000};
};

// Lightweight debounced mtime+size watcher for project ROM and external asset
// files (sheets, wall kits, custom objects, project.yaze, plan, proposals, and
// review boards). Designed for main-loop polling without background threads.
class ProjectAssetWatcher {
 public:
  using Clock = std::chrono::steady_clock;

  explicit ProjectAssetWatcher(ProjectAssetWatcherConfig config = {});

  void SetConfig(ProjectAssetWatcherConfig config) { config_ = config; }
  const ProjectAssetWatcherConfig& config() const { return config_; }

  // Binds the watcher to a project's resolved paths and captures an initial
  // baseline snapshot without emitting changes. Passing nullptr clears paths.
  void BindProject(const project::YazeProject* project);

  // Directly binds resolved paths (useful for headless tests) and snapshots the
  // baseline.
  void BindPaths(ProjectAssetWatchPaths paths);

  // Re-captures the current filesystem state as clean (call after Yaze writes
  // assets/ROM itself so self-writes do not trigger reload notifications).
  void RefreshBaseline();

  // Polls tracked files by stat (mtime + size). Returns accumulated flags once
  // any pending change burst has quieted for `debounce_window` (or reached
  // `max_coalesce_window`).
  ProjectAssetWatchChanges Poll(Clock::time_point now = Clock::now());

  // Immediately emits any debounced pending flags.
  ProjectAssetWatchChanges FlushPending();

  bool has_pending_changes() const { return has_pending_changes_; }
  const ProjectAssetWatchPaths& paths() const { return paths_; }

  static ProjectAssetWatchPaths ResolvePathsForProject(
      const project::YazeProject& project);

 private:
  struct FileStamp {
    std::filesystem::file_time_type mtime{};
    std::uintmax_t size = 0;
    bool operator==(const FileStamp& rhs) const = default;
  };

  using StampMap = std::map<std::string, FileStamp>;

  struct Snapshots {
    StampMap rom;
    StampMap sheets;
    StampMap wall_kits;
    StampMap custom_objects;
    StampMap descriptor;
    StampMap proposals;
    StampMap review_boards;
    StampMap plan;
  };

  Snapshots CaptureSnapshots() const;

  ProjectAssetWatcherConfig config_;
  ProjectAssetWatchPaths paths_;
  Snapshots snapshots_;
  ProjectAssetWatchChanges pending_changes_;
  bool has_pending_changes_ = false;
  Clock::time_point first_pending_change_at_{};
  Clock::time_point last_raw_change_at_{};
};

}  // namespace yaze::app::service

#endif  // YAZE_APP_SERVICE_PROJECT_ASSET_WATCHER_H_
