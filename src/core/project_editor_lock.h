#ifndef YAZE_CORE_PROJECT_EDITOR_LOCK_H_
#define YAZE_CORE_PROJECT_EDITOR_LOCK_H_

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::core {

// A project editor lock file tells other tools (agents, scripts) that a person
// has this project open in yaze and its ROM must not be written underneath
// them. The JSON format matches Oracle of Secrets'
// Scripts/Agents/project_rom_lock.py so its `check` command reads yaze's lock:
//   {"owner": ..., "pid": N, "start": "<ps -o lstart=>", "command": [...],
//    "since": "<UTC ISO-8601>"}
// A lock whose pid is gone, or whose pid now belongs to a process with a
// different start time, is stale and is removed.
struct EditorLockRecord {
  std::string owner;
  long pid = 0;
  std::string start;
  std::vector<std::string> command;
  std::string since;
};

// The process start time formatted like `/bin/ps -o lstart=` in the C locale
// ("Mon Nov 16 12:40:50 2026"). NotFound when the pid does not exist.
absl::StatusOr<std::string> ProcessStartString(long pid);

std::string SerializeEditorLock(const EditorLockRecord& record);
absl::StatusOr<EditorLockRecord> ParseEditorLock(const std::string& text);

// "owner (pid N, since HH:MMZ)", as project_rom_lock.py describes a holder.
std::string DescribeEditorLock(const EditorLockRecord& record);

// Metadata persisted in `<lock_path>.lease` when the editor temporarily yields
// project ROM write access to an external writer with a bounded TTL.
struct EditorLockLease {
  std::string token;
  std::string owner;
  long pid = 0;
  int ttl_seconds = 0;
  std::string granted_at;
  std::string expires_at;
  int64_t expires_epoch_ms = 0;
};

// "owner (pid N, expires HH:MMZ, Ts left)" for an active cooperative lease.
std::string DescribeEditorLockLease(const EditorLockLease& lease);

class ProjectEditorLock {
 public:
  ProjectEditorLock() = default;
  ~ProjectEditorLock();
  ProjectEditorLock(const ProjectEditorLock&) = delete;
  ProjectEditorLock& operator=(const ProjectEditorLock&) = delete;

  // Take the lock at `path` for this process. A stale lock is removed first.
  // A live lock held by this same process (a launcher that took the lock and
  // exec'd yaze) is accepted without taking ownership. A live lock held by any
  // other process, or an unreadable lock file, returns FailedPrecondition
  // naming the holder.
  absl::Status Acquire(const std::filesystem::path& path,
                       const std::string& owner);

  // Temporarily yield ROM write access to an external writer for up to
  // `ttl_seconds`. Writes `<lock_path>.lease` and blocks editor saves until
  // `ReacquireLease(token)` is called or the lease expires.
  absl::Status YieldLease(int ttl_seconds, std::string* out_token);

  // Reclaim exclusive ROM write access after an external writer finishes,
  // validating `token` and removing `<lock_path>.lease`.
  absl::Status ReacquireLease(std::string_view token);

  // True when an unexpired cooperative lease is currently yielded.
  bool IsLeaseActive() const;

  // Returns active unexpired lease metadata if present.
  std::optional<EditorLockLease> ActiveLease() const;

  // Returns OkStatus unless a cooperative lease is active (in which case saves
  // must block until ReacquireLease or expiry, unless `bypass_lock_lease` is
  // explicitly confirmed by a human GUI save).
  absl::Status CheckSaveAllowed(bool bypass_lock_lease = false) const;

  static std::filesystem::path LeaseSidecarPath(
      const std::filesystem::path& lock_path);
  static std::optional<EditorLockLease> ReadActiveLease(
      const std::filesystem::path& lock_path);

  // Remove the lock file if this object created it and it still names this
  // process. Safe to call more than once.
  void Release();

  bool owns_file() const { return owns_file_; }
  const std::filesystem::path& path() const { return path_; }

 private:
  void ClearExpiredOrStaleLease() const;

  std::filesystem::path path_;
  std::string owner_;
  long pid_ = 0;
  bool owns_file_ = false;
  mutable std::string active_lease_token_;
  mutable std::chrono::steady_clock::time_point active_lease_deadline_{};
};

}  // namespace yaze::core

#endif  // YAZE_CORE_PROJECT_EDITOR_LOCK_H_
