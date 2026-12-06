#ifndef YAZE_CORE_LOCAL_UPDATE_CHANNEL_H_
#define YAZE_CORE_LOCAL_UPDATE_CHANNEL_H_

#include <filesystem>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::core {

struct LocalUpdateStatus {
  bool update_available = false;
  std::string running_sha256;
  std::string staged_sha256;
  std::string staged_label;
  std::string version;
  std::string channel;
  int build_number = 0;
  std::string changes_summary;
  bool has_previous_release = false;
  int previous_build_number = 0;
  std::string previous_label;
  std::filesystem::path previous_release_path;
  std::filesystem::path channel_dir;
  std::filesystem::path app_path;
  std::filesystem::path updater_script_path;
};

// Resolves the local update channel directory:
// Empty if YAZE_DISABLE_LOCAL_UPDATE is truthy or YAZE_UPDATE_CHANNEL_DIR is
// "none"/"off"/"disabled"; $YAZE_UPDATE_CHANNEL_DIR if set; else
// $HOME/.yaze/qualified/latest.
std::filesystem::path DefaultLocalUpdateChannelDir();

// Resolves ~/.local/yaze/<channel> (or $YAZE_CHANNEL_ROOT/<channel>) for
// `channel` (defaulting to the running binary's channel or "dev").
std::filesystem::path ResolveLocalChannelRoot(
    std::string_view channel = {},
    const std::filesystem::path& channel_root_override = {});

// Resolves the active local channel directory for UI checks:
// - Empty if local updates are explicitly disabled
// - $YAZE_UPDATE_CHANNEL_DIR if explicitly set
// - DefaultLocalUpdateChannelDir() when running a qualified binary
// - ResolveLocalChannelRoot() / "current" for local dev/daily/release channels.
std::filesystem::path ResolveActiveLocalUpdateChannelDir();

// Returns true when `exe_path` resides in the qualified channel installation
// (/Applications/yaze.app or <home>/.yaze/qualified/). Dev/Nightly/worktree
// binaries return false so they never compare against qualified/latest.
bool IsExecutableManagedByQualifiedChannel(
    const std::filesystem::path& exe_path,
    const std::filesystem::path& home_dir = {});

// Returns true when local update polling/relaunch is enabled for the running
// process (false if explicitly disabled via env or running a non-qualified binary
// without an explicit YAZE_UPDATE_CHANNEL_DIR override).
bool IsLocalUpdateChannelEnabledForCurrentProcess();

// Resolves the local updater CLI (`yaze-update`):
// $YAZE_UPDATE_SCRIPT if non-empty and existing, else first existing among
// $HOME/.yaze/bin/yaze-update, $HOME/.local/bin/yaze-update, and
// <channel_dir>/yaze-update.
std::filesystem::path DefaultLocalUpdaterScriptPath(
    const std::filesystem::path& channel_dir = {});

// Returns lowercase SHA-256 hex of the running yaze executable.
absl::StatusOr<std::string> GetRunningExecutableSha256();

// Inspects <channel_dir>/yaze.sha256 (or BUILD_INFO.txt binary_sha256) and
// <channel_dir>/yaze.app against the running binary SHA-256 (or
// `running_sha256_override` in tests). Also reads build_number, CHANGES.txt,
// and whether a sibling `previous` release symlink exists.
absl::StatusOr<LocalUpdateStatus> CheckLocalUpdateChannel(
    const std::filesystem::path& channel_dir = {},
    std::string_view running_sha256_override = {},
    const std::filesystem::path& updater_script_override = {});

// Atomically swaps <channel_root>/current back to <channel_root>/previous
// (and moves `previous` to the prior `current` target), returning the updated
// LocalUpdateStatus for `current`.
// `channel_or_dir` may be empty (uses ResolveActiveLocalUpdateChannelDir()),
// a channel name ("dev", "daily", "release"), <channel_root>, or
// <channel_root>/current.
absl::StatusOr<LocalUpdateStatus> RollbackLocalUpdateChannel(
    const std::filesystem::path& channel_or_dir = {},
    std::string_view running_sha256_override = {},
    const std::filesystem::path& updater_script_override = {});

// Spawns a detached helper process that waits for the current process to exit
// and relaunches `app_path` (or `launcher_script_override` /
// $YAZE_ORACLE_BETA_REFRESH when relaunching the matching project bundle).
// Callers are expected to quit the current process immediately afterwards.
absl::Status RelaunchLocalUpdateChannelApp(
    const std::filesystem::path& app_path,
    const std::string& project_or_rom_path = {}, int dungeon_room_id = -1,
    const std::string& launcher_script_override = {});

}  // namespace yaze::core

#endif  // YAZE_CORE_LOCAL_UPDATE_CHANNEL_H_
