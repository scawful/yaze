#ifndef YAZE_CORE_SOURCE_ARTIFACT_PUBLISHER_H_
#define YAZE_CORE_SOURCE_ARTIFACT_PUBLISHER_H_

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::core {

// All source-artifact publishers share one persistent lock namespace so that
// different source domains cannot race while publishing into the same folder.
inline constexpr char kSourceArtifactPublicationLockBasename[] =
    ".yaze-message-source-sync.lock";

struct SourceArtifactUpdate {
  std::filesystem::path target;
  std::optional<std::string> before;
  std::string after;
};

// Labels only affect diagnostics. They let migrated callers retain their
// existing user-facing errors while the publication machinery stays generic.
struct SourceArtifactPublisherLabels {
  std::string subject = "source artifact";
  std::string published_file = "published source artifact";
};

using SourceArtifactReadbackValidator = std::function<absl::Status()>;

// Holds both the process-local semaphore and the durable per-directory locks
// for a set of absolute publication targets. Target paths are canonicalized
// and pinned while acquiring the lock. Callers should acquire this before
// reading their preflight bytes and keep it alive through publication. Only
// one publication may use a lock at a time; concurrent reuse fails before
// touching any target.
class SourceArtifactPublicationLock {
 public:
  ~SourceArtifactPublicationLock();

  SourceArtifactPublicationLock(const SourceArtifactPublicationLock&) = delete;
  SourceArtifactPublicationLock& operator=(
      const SourceArtifactPublicationLock&) = delete;

 private:
  struct Impl;

  explicit SourceArtifactPublicationLock(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;

  friend absl::StatusOr<std::unique_ptr<SourceArtifactPublicationLock>>
  AcquireSourceArtifactPublicationLock(
      const std::vector<std::filesystem::path>& targets,
      const SourceArtifactPublisherLabels& labels,
      const std::vector<std::filesystem::path>& read_only_targets);
  friend absl::Status PublishSourceArtifacts(
      const SourceArtifactPublicationLock& lock,
      std::vector<SourceArtifactUpdate> updates,
      std::string_view expected_primary_sha256,
      SourceArtifactReadbackValidator readback_validator);
};

// Serializes a read-modify-write with another application using the same
// persistent lock file. The callback must not acquire a publication lock.
absl::Status WithSourceFileLock(const std::filesystem::path& path,
                                const std::function<absl::Status()>& action);

// Validates the persistent lock paths without creating or acquiring them.
// Dry-run workflows use this to retain the same fail-closed path checks as a
// write without leaving lock files behind.
absl::Status ValidateSourceArtifactPublicationTargets(
    const std::vector<std::filesystem::path>& targets,
    const SourceArtifactPublisherLabels& labels = {});

absl::StatusOr<std::unique_ptr<SourceArtifactPublicationLock>>
AcquireSourceArtifactPublicationLock(
    const std::vector<std::filesystem::path>& targets,
    const SourceArtifactPublisherLabels& labels = {},
    // Protected inputs participate in alias/path checks without requiring a
    // writable source directory. If published, their before/after must match.
    // Their bytes remain CAS/readback guards; only output directories lock.
    const std::vector<std::filesystem::path>& read_only_targets = {});

std::string ComputeSourceArtifactSha256(std::string_view content);

// Hashes a regular file with bounded memory. Missing and unreadable inputs
// return an error instead of an empty identity.
absl::StatusOr<std::string> ComputeSourceArtifactFileSha256(
    const std::filesystem::path& path);

// Publishes all updates as one rollback-protected transaction using atomic
// replacement for each target. The first update is the primary CAS source and
// must contain its exact preflight bytes. Exact byte readback is always
// required; an optional domain validator runs before backups are removed so
// its failure can still roll the set back. Identical before/after entries are
// read-only CAS guards: no temporary file, backup or replacement is made, and
// rollback never overwrites an input changed by another writer. This is not crash-atomic across the
// complete multi-file set: a process or system crash can interrupt the set
// between target replacements.
// A missing secondary target is created without replacing a file that appears
// after preflight.
absl::Status PublishSourceArtifacts(
    const SourceArtifactPublicationLock& lock,
    std::vector<SourceArtifactUpdate> updates,
    std::string_view expected_primary_sha256,
    SourceArtifactReadbackValidator readback_validator = {});

}  // namespace yaze::core

#endif  // YAZE_CORE_SOURCE_ARTIFACT_PUBLISHER_H_
