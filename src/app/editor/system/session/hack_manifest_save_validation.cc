#include "app/editor/system/session/hack_manifest_save_validation.h"

#include <algorithm>
#include <string>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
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
  if (conflicts.empty() || max_items == 0) {
    return "";
  }
  std::string summary;
  const size_t limit = std::min(conflicts.size(), max_items);
  for (size_t i = 0; i < limit; ++i) {
    if (i > 0) {
      absl::StrAppend(&summary, ", ");
    }
    const auto& conflict = conflicts[i];
    absl::StrAppend(
        &summary,
        absl::StrFormat("$%06X (%s", conflict.address,
                        core::AddressOwnershipToString(conflict.ownership)));
    if (!conflict.module.empty()) {
      absl::StrAppend(&summary, ", ", conflict.module);
    }
    absl::StrAppend(&summary, ")");
  }
  if (conflicts.size() > limit) {
    absl::StrAppend(&summary,
                    absl::StrFormat(" (+%zu more)", conflicts.size() - limit));
  }
  return summary;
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
  auto conflicts = manifest.AnalyzePcWriteRanges(ranges);
  if (conflicts.empty()) {
    return absl::OkStatus();
  }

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

  if (toast_manager && write_policy == project::RomWritePolicy::kWarn) {
    toast_manager->Show(
        absl::StrFormat("Save warning (%s): %s", save_scope, summary),
        ToastType::kWarning, 5.0f);
  }

  if (write_policy == project::RomWritePolicy::kBlock) {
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
