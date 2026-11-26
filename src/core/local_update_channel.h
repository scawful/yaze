#ifndef YAZE_CORE_LOCAL_UPDATE_CHANNEL_H_
#define YAZE_CORE_LOCAL_UPDATE_CHANNEL_H_

#include <filesystem>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace yaze::core {

struct LocalUpdateStatus {
  bool update_available = false;
  std::string running_sha256;
  std::string staged_sha256;
  std::string staged_label;
  std::filesystem::path channel_dir;
  std::filesystem::path app_path;
  std::filesystem::path updater_script_path;
};

// Resolves the local update channel directory:
// Empty if YAZE_DISABLE_LOCAL_UPDATE is truthy or YAZE_UPDATE_CHANNEL_DIR is
// "none"/"off"/"disabled"; $YAZE_UPDATE_CHANNEL_DIR if set; else
// $HOME/.yaze/qualified/latest.
std::filesystem::path DefaultLocalUpdateChannelDir();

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

// Inspects <channel_dir>/yaze.sha256 and <channel_dir>/yaze.app against the
// running binary SHA-256 (or `running_sha256_override` in tests).
absl::StatusOr<LocalUpdateStatus> CheckLocalUpdateChannel(
    const std::filesystem::path& channel_dir = {},
    std::string_view running_sha256_override = {},
    const std::filesystem::path& updater_script_override = {});

}  // namespace yaze::core

#endif  // YAZE_CORE_LOCAL_UPDATE_CHANNEL_H_
