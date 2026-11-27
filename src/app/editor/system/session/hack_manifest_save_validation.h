#ifndef YAZE_APP_EDITOR_SYSTEM_HACK_MANIFEST_SAVE_VALIDATION_H
#define YAZE_APP_EDITOR_SYSTEM_HACK_MANIFEST_SAVE_VALIDATION_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/string_view.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "core/hack_manifest.h"
#include "core/project.h"

namespace yaze::editor {

// Formats up to `max_items` manifest write conflicts with address, ownership,
// and module details for inline warning/error messages.
std::string FormatHackManifestConflictSummary(
    const std::vector<core::WriteConflict>& conflicts, size_t max_items = 3);

// Thread-local RAII collector used by coordinated GUI ROM saves
// (`EditorManager::PrepareRomSave`) so editor preflight checks defer
// `write_policy=block` manifest conflicts to the interactive Save Anyway popup
// instead of dead-ending inside the first serializer.
class ScopedHackManifestWriteConflictCollector {
 public:
  explicit ScopedHackManifestWriteConflictCollector(
      bool defer_block_policy = true);
  ~ScopedHackManifestWriteConflictCollector();

  ScopedHackManifestWriteConflictCollector(
      const ScopedHackManifestWriteConflictCollector&) = delete;
  ScopedHackManifestWriteConflictCollector& operator=(
      const ScopedHackManifestWriteConflictCollector&) = delete;

  bool defer_block_policy() const { return defer_block_policy_; }
  const std::vector<core::WriteConflict>& conflicts() const {
    return conflicts_;
  }
  void RecordConflicts(const std::vector<core::WriteConflict>& conflicts);

  static ScopedHackManifestWriteConflictCollector* Current();

 private:
  bool defer_block_policy_ = true;
  ScopedHackManifestWriteConflictCollector* previous_ = nullptr;
  std::vector<core::WriteConflict> conflicts_;
};

absl::Status ValidateHackManifestSaveConflicts(
    const core::HackManifest& manifest, project::RomWritePolicy write_policy,
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges,
    absl::string_view save_scope, const char* log_tag,
    ToastManager* toast_manager);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SYSTEM_HACK_MANIFEST_SAVE_VALIDATION_H
