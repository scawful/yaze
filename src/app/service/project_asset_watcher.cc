#include "app/service/project_asset_watcher.h"

#include <system_error>
#include <utility>

#include "absl/strings/match.h"
#include "core/project.h"
#include "core/project_workspace.h"
#include "core/proposal_queue.h"
#include "zelda3/dungeon/custom_object_authoring.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"

namespace yaze::app::service {
namespace {

namespace fs = std::filesystem;

void AppendUniquePath(std::vector<fs::path>* out, const fs::path& candidate) {
  if (!out || candidate.empty()) {
    return;
  }
  const fs::path normalized = candidate.lexically_normal();
  for (const auto& existing : *out) {
    if (existing == normalized) {
      return;
    }
  }
  out->push_back(normalized);
}

template <typename StampMapT>
void RecordFileStamp(const fs::path& path, StampMapT* out) {
  if (!out || path.empty()) {
    return;
  }
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) {
    return;
  }
  const auto mtime = fs::last_write_time(path, ec);
  if (ec) {
    return;
  }
  const auto size = fs::file_size(path, ec);
  if (ec) {
    return;
  }
  out->insert_or_assign(path.lexically_normal().string(),
                        typename StampMapT::mapped_type{mtime, size});
}

template <typename StampMapT>
void RecordMatchingFilesInDir(const fs::path& dir, const char* suffix,
                              StampMapT* out) {
  if (!out || dir.empty()) {
    return;
  }
  std::error_code ec;
  if (!fs::is_directory(dir, ec) || ec) {
    return;
  }
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (ec) {
      break;
    }
    if (!entry.is_regular_file(ec) || ec) {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (suffix != nullptr && !absl::EndsWithIgnoreCase(name, suffix)) {
      continue;
    }
    RecordFileStamp(entry.path(), out);
  }
}

template <typename StampMapT>
void RecordReviewDirectory(const fs::path& dir, StampMapT* out) {
  if (!out || dir.empty()) {
    return;
  }
  std::error_code ec;
  if (!fs::is_directory(dir, ec) || ec) {
    return;
  }
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (ec) {
      break;
    }
    if (entry.is_regular_file(ec) && !ec) {
      const std::string name = entry.path().filename().string();
      if (absl::EndsWithIgnoreCase(name, ".json")) {
        RecordFileStamp(entry.path(), out);
      }
      continue;
    }
    if (entry.is_directory(ec) && !ec) {
      RecordFileStamp(entry.path() / "board.json", out);
      for (const auto& child : fs::directory_iterator(entry.path(), ec)) {
        if (ec) {
          ec.clear();
          break;
        }
        if (!child.is_regular_file(ec) || ec) {
          continue;
        }
        const std::string fname = child.path().filename().string();
        if (absl::StartsWith(fname, "feedback-") &&
            absl::EndsWithIgnoreCase(fname, ".json")) {
          RecordFileStamp(child.path(), out);
        }
      }
    }
  }
}

}  // namespace

ProjectAssetWatcher::ProjectAssetWatcher(ProjectAssetWatcherConfig config)
    : config_(config) {}

ProjectAssetWatchPaths ProjectAssetWatcher::ResolvePathsForProject(
    const project::YazeProject& project) {
  ProjectAssetWatchPaths out;

  fs::path project_dir;
  if (!project.filepath.empty()) {
    const fs::path descriptor = project::ProjectFileForPath(project.filepath);
    out.descriptor_file = descriptor.lexically_normal();
    std::error_code ec;
    project_dir = fs::is_directory(project.filepath, ec)
                      ? fs::path(project.filepath).lexically_normal()
                      : descriptor.parent_path().lexically_normal();
  }

  if (!project.rom_filename.empty()) {
    out.rom_file = fs::path(project.GetAbsolutePath(project.rom_filename))
                       .lexically_normal();
  }

  fs::path code_root;
  if (!project.code_folder.empty()) {
    code_root = fs::path(project.GetAbsolutePath(project.code_folder))
                    .lexically_normal();
  }

  // Sheets (`source_sprite_sheets.json` and `custom_gfx_manifest.json`).
  if (!project.graphics_sheets.source_spec.empty()) {
    AppendUniquePath(
        &out.sheet_files,
        project.GetAbsolutePath(project.graphics_sheets.source_spec));
  }
  if (!project.graphics_sheets.custom_gfx_manifest.empty()) {
    AppendUniquePath(
        &out.sheet_files,
        project.GetAbsolutePath(project.graphics_sheets.custom_gfx_manifest));
  }
  if (!code_root.empty()) {
    AppendUniquePath(&out.sheet_files, code_root / "Data" / "graphics" /
                                           "source_sprite_sheets.json");
    AppendUniquePath(&out.sheet_files, code_root / "Data" / "graphics" /
                                           "custom_gfx_manifest.json");
  }
  if (!project_dir.empty()) {
    AppendUniquePath(&out.sheet_files, project_dir / "Data" / "graphics" /
                                           "source_sprite_sheets.json");
    AppendUniquePath(&out.sheet_files, project_dir / "Data" / "graphics" /
                                           "custom_gfx_manifest.json");
    AppendUniquePath(&out.sheet_files,
                     project_dir / "custom_gfx_manifest.json");
  }

  // Wall kits (`wall_profiles.json` and `kits/*.kit.json`).
  if (!code_root.empty()) {
    for (const auto& discovered :
         zelda3::DungeonStyleManifest::DiscoverForProject(code_root)) {
      AppendUniquePath(&out.wall_kit_files, discovered);
    }
    AppendUniquePath(&out.wall_kit_files, code_root / "Dungeons" / "Data" /
                                              "wall_profiles" /
                                              "wall_profiles.json");
    AppendUniquePath(&out.wall_kit_files, code_root / "wall_profiles.json");
    AppendUniquePath(&out.wall_kit_dirs, code_root / "Dungeons" / "Data" /
                                             "wall_profiles" / "kits");
    AppendUniquePath(&out.wall_kit_dirs, code_root / "kits");
  }
  if (!project_dir.empty()) {
    AppendUniquePath(&out.wall_kit_files, project_dir / "Dungeons" / "Data" /
                                              "wall_profiles" /
                                              "wall_profiles.json");
    AppendUniquePath(&out.wall_kit_files, project_dir / "wall_profiles.json");
    AppendUniquePath(&out.wall_kit_dirs, project_dir / "Dungeons" / "Data" /
                                             "wall_profiles" / "kits");
    AppendUniquePath(&out.wall_kit_dirs, project_dir / "kits");
  }

  // Custom object `.bin` folder.
  if (!project.custom_objects_folder.empty()) {
    AppendUniquePath(&out.custom_object_dirs,
                     project.GetAbsolutePath(project.custom_objects_folder));
  }
  if (!code_root.empty()) {
    AppendUniquePath(&out.custom_object_dirs,
                     zelda3::CustomObjectSourceDataFolder(code_root));
  }

  // Project plan (`project_plan.json`).
  if (const std::string plan_path = project.PlanningFilePath();
      !plan_path.empty()) {
    AppendUniquePath(&out.plan_files, plan_path);
  }
  if (!project_dir.empty()) {
    AppendUniquePath(&out.plan_files, project_dir / "project_plan.json");
  }

  // Proposal queue (`proposal-queue.json`).
  if (const fs::path queue_dir = core::ProposalQueueDirectory(project);
      !queue_dir.empty()) {
    AppendUniquePath(&out.proposal_files, core::ProposalQueueFile(queue_dir));
  }
  if (!project_dir.empty()) {
    AppendUniquePath(&out.proposal_files, project_dir / "proposal-queue.json");
  }

  // Review boards & showcase review cards (`review_boards/` / `.workspace/reviews/`).
  if (const std::string boards_dir = project.ReviewBoardsDirectoryPath();
      !boards_dir.empty()) {
    AppendUniquePath(&out.review_board_dirs, boards_dir);
  }
  if (!project_dir.empty()) {
    AppendUniquePath(&out.review_board_dirs, project_dir / "review_boards");
    AppendUniquePath(&out.review_board_dirs,
                     project_dir / ".workspace" / "reviews");
  }
  if (!project.workspace_folders.app_data_folder.empty()) {
    const fs::path app_data(
        project.GetAbsolutePath(project.workspace_folders.app_data_folder));
    AppendUniquePath(&out.review_board_dirs, app_data / "review_boards");
    AppendUniquePath(&out.review_board_dirs, app_data / "reviews");
  }

  return out;
}

void ProjectAssetWatcher::BindProject(const project::YazeProject* project) {
  if (project == nullptr) {
    BindPaths(ProjectAssetWatchPaths{});
    return;
  }
  BindPaths(ResolvePathsForProject(*project));
}

void ProjectAssetWatcher::BindPaths(ProjectAssetWatchPaths paths) {
  paths_ = std::move(paths);
  RefreshBaseline();
}

void ProjectAssetWatcher::RefreshBaseline() {
  snapshots_ = CaptureSnapshots();
  pending_changes_ = {};
  has_pending_changes_ = false;
  first_pending_change_at_ = {};
  last_raw_change_at_ = {};
}

ProjectAssetWatcher::Snapshots ProjectAssetWatcher::CaptureSnapshots() const {
  Snapshots s;
  RecordFileStamp(paths_.rom_file, &s.rom);
  RecordFileStamp(paths_.descriptor_file, &s.descriptor);

  for (const auto& f : paths_.sheet_files) {
    RecordFileStamp(f, &s.sheets);
  }
  for (const auto& f : paths_.wall_kit_files) {
    RecordFileStamp(f, &s.wall_kits);
  }
  for (const auto& dir : paths_.wall_kit_dirs) {
    RecordMatchingFilesInDir(dir, ".kit.json", &s.wall_kits);
    RecordFileStamp(dir / "wall_profiles.json", &s.wall_kits);
  }
  for (const auto& dir : paths_.custom_object_dirs) {
    RecordMatchingFilesInDir(dir, ".bin", &s.custom_objects);
  }
  for (const auto& f : paths_.plan_files) {
    RecordFileStamp(f, &s.plan);
  }
  for (const auto& f : paths_.proposal_files) {
    RecordFileStamp(f, &s.proposals);
  }
  for (const auto& dir : paths_.review_board_dirs) {
    RecordReviewDirectory(dir, &s.review_boards);
  }
  return s;
}

ProjectAssetWatchChanges ProjectAssetWatcher::Poll(Clock::time_point now) {
  Snapshots current = CaptureSnapshots();
  ProjectAssetWatchChanges delta;
  if (current.rom != snapshots_.rom) {
    delta.rom_dirty = true;
  }
  if (current.sheets != snapshots_.sheets) {
    delta.sheets_changed = true;
  }
  if (current.wall_kits != snapshots_.wall_kits) {
    delta.wall_kits_changed = true;
  }
  if (current.custom_objects != snapshots_.custom_objects) {
    delta.custom_objects_changed = true;
  }
  if (current.descriptor != snapshots_.descriptor) {
    delta.descriptor_changed = true;
  }
  if (current.proposals != snapshots_.proposals) {
    delta.proposals_changed = true;
  }
  if (current.review_boards != snapshots_.review_boards) {
    delta.review_boards_changed = true;
  }
  if (current.plan != snapshots_.plan) {
    delta.plan_changed = true;
  }

  snapshots_ = std::move(current);
  if (delta.any()) {
    pending_changes_.MergeFrom(delta);
    if (!has_pending_changes_) {
      first_pending_change_at_ = now;
      has_pending_changes_ = true;
    }
    last_raw_change_at_ = now;
  }

  if (!has_pending_changes_) {
    return {};
  }

  const bool quiet_elapsed =
      (now - last_raw_change_at_) >= config_.debounce_window;
  const bool coalesce_capped =
      (now - first_pending_change_at_) >= config_.max_coalesce_window;
  if (quiet_elapsed || coalesce_capped) {
    return FlushPending();
  }
  return {};
}

ProjectAssetWatchChanges ProjectAssetWatcher::FlushPending() {
  ProjectAssetWatchChanges out = pending_changes_;
  pending_changes_ = {};
  has_pending_changes_ = false;
  first_pending_change_at_ = {};
  last_raw_change_at_ = {};
  return out;
}

}  // namespace yaze::app::service
