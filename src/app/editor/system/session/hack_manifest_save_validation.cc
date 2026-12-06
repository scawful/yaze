#include "app/editor/system/session/hack_manifest_save_validation.h"

#include <algorithm>
#include <string>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "core/manifest_write_policy.h"
#include "util/log.h"

namespace yaze::editor {

namespace {

thread_local ScopedHackManifestWriteConflictCollector*
    g_active_conflict_collector = nullptr;

bool ConflictEquals(const core::WriteConflict& lhs,
                    const core::WriteConflict& rhs) {
  return lhs.address == rhs.address && lhs.ownership == rhs.ownership &&
         lhs.module == rhs.module;
}

}  // namespace

std::string FormatHackManifestConflictSummary(
    const std::vector<core::WriteConflict>& conflicts, size_t max_items) {
  return core::FormatWriteConflictSummary(conflicts, max_items);
}

ScopedHackManifestWriteConflictCollector::
    ScopedHackManifestWriteConflictCollector(bool defer_block_policy)
    : defer_block_policy_(defer_block_policy),
      previous_(g_active_conflict_collector) {
  g_active_conflict_collector = this;
}

ScopedHackManifestWriteConflictCollector::
    ~ScopedHackManifestWriteConflictCollector() {
  g_active_conflict_collector = previous_;
}

void ScopedHackManifestWriteConflictCollector::RecordConflicts(
    const std::vector<core::WriteConflict>& conflicts) {
  for (const auto& conflict : conflicts) {
    const bool already_recorded =
        std::any_of(conflicts_.begin(), conflicts_.end(),
                    [&conflict](const core::WriteConflict& existing) {
                      return ConflictEquals(existing, conflict);
                    });
    if (!already_recorded) {
      conflicts_.push_back(conflict);
    }
  }
}

ScopedHackManifestWriteConflictCollector*
ScopedHackManifestWriteConflictCollector::Current() {
  return g_active_conflict_collector;
}

absl::Status ValidateHackManifestSaveConflicts(
    const core::HackManifest& manifest, project::RomWritePolicy write_policy,
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges,
    absl::string_view save_scope, const char* log_tag,
    ToastManager* toast_manager) {
  const core::ManifestWriteDecision decision =
      core::EvaluateManifestWrites(manifest, write_policy, ranges);
  if (!decision.has_conflicts()) {
    return absl::OkStatus();
  }
  const auto& conflicts = decision.conflicts;

  std::string error_msg = absl::StrFormat(
      "Hack manifest write conflicts while saving %s:\n\n", save_scope);
  for (const auto& conflict : conflicts) {
    absl::StrAppend(
        &error_msg,
        absl::StrFormat("- Address $%06X is %s", conflict.address,
                        core::AddressOwnershipToString(conflict.ownership)));
    if (!conflict.module.empty()) {
      absl::StrAppend(&error_msg, " (Module: ", conflict.module, ")");
    }
    absl::StrAppend(&error_msg, "\n");
  }

  if (write_policy == project::RomWritePolicy::kAllow) {
    LOG_DEBUG(log_tag, "%s", error_msg.c_str());
  } else {
    LOG_WARN(log_tag, "%s", error_msg.c_str());
  }

  if (auto* collector = ScopedHackManifestWriteConflictCollector::Current();
      collector != nullptr && collector->defer_block_policy() &&
      write_policy == project::RomWritePolicy::kBlock) {
    // Coordinated GUI saves present all conflicts in the unified Write Conflict
    // confirmation popup (`PopupID::kWriteConflictWarning`) with [Save Anyway]
    // instead of failing inside an individual editor serializer.
    collector->RecordConflicts(conflicts);
    return absl::OkStatus();
  }

  const std::string summary = FormatHackManifestConflictSummary(conflicts);

  if (toast_manager && decision.warns()) {
    toast_manager->Show(
        absl::StrFormat("Save warning (%s): %s", save_scope, summary),
        ToastType::kWarning, 5.0f);
  }

  if (decision.blocked()) {
    if (toast_manager) {
      toast_manager->Show(
          absl::StrFormat("Save blocked (%s): %s", save_scope, summary),
          ToastType::kError, 6.0f);
    }
    return absl::PermissionDeniedError(
        absl::StrFormat("Write conflict with Hack Manifest while saving %s: %s",
                        save_scope, summary));
  }

  return absl::OkStatus();
}

}  // namespace yaze::editor
