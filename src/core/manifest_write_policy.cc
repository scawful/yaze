#include "core/manifest_write_policy.h"

#include <algorithm>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"

namespace yaze::core {

ManifestWriteDecision EvaluateManifestWrites(
    const HackManifest& manifest, project::RomWritePolicy policy,
    const std::vector<std::pair<uint32_t, uint32_t>>& pc_ranges) {
  ManifestWriteDecision decision;
  decision.policy = policy;
  decision.conflicts = manifest.AnalyzePcWriteRanges(pc_ranges);
  return decision;
}

std::string FormatWriteConflict(const WriteConflict& conflict) {
  std::string result =
      absl::StrFormat("address 0x%06X is %s", conflict.address,
                      AddressOwnershipToString(conflict.ownership));
  if (!conflict.module.empty()) {
    absl::StrAppend(&result, " (Module: ", conflict.module, ")");
  }
  return result;
}

std::string FormatWriteConflictSummary(
    const std::vector<WriteConflict>& conflicts, size_t max_items) {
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
                        AddressOwnershipToString(conflict.ownership)));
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

bool RefusesExpandedMessageRomWrite(const project::YazeProject& yaze_project) {
  return yaze_project.hack_manifest.loaded() &&
         yaze_project.rom_metadata.write_policy ==
             project::RomWritePolicy::kBlock &&
         absl::StrContains(
             absl::AsciiStrToLower(yaze_project.hack_manifest.hack_name()),
             "oracle of secrets");
}

}  // namespace yaze::core
