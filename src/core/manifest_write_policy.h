#ifndef YAZE_CORE_MANIFEST_WRITE_POLICY_H
#define YAZE_CORE_MANIFEST_WRITE_POLICY_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "core/hack_manifest.h"
#include "core/project.h"

namespace yaze::core {

// Planned ROM writes checked against a hack manifest's ownership map and the
// project's write policy. yaze editors and z3ed commands make the same
// decision from the same inputs; each caller only chooses how to report it
// (toast, popup, JSON field, error).
struct ManifestWriteDecision {
  project::RomWritePolicy policy = project::RomWritePolicy::kAllow;
  std::vector<WriteConflict> conflicts;

  bool has_conflicts() const { return !conflicts.empty(); }
  // The policy refuses these writes.
  bool blocked() const {
    return policy == project::RomWritePolicy::kBlock && has_conflicts();
  }
  // The writes may proceed, but the conflicts should be reported.
  bool warns() const {
    return policy == project::RomWritePolicy::kWarn && has_conflicts();
  }
};

// Checks half-open PC ranges. A manifest that is not loaded reports no
// conflicts.
ManifestWriteDecision EvaluateManifestWrites(
    const HackManifest& manifest, project::RomWritePolicy policy,
    const std::vector<std::pair<uint32_t, uint32_t>>& pc_ranges);

// "address 0x0E8000 is protected (Module: Menu)".
std::string FormatWriteConflict(const WriteConflict& conflict);

// "$0E8000 (protected, Menu), $0E8001 (protected) (+3 more)" for at most
// `max_items` conflicts; empty when there are none.
std::string FormatWriteConflictSummary(
    const std::vector<WriteConflict>& conflicts, size_t max_items = 3);

// Oracle of Secrets builds its expanded message bank from source. Under a
// block write policy, saving that bank into the ROM is refused; edits go
// through message source sync instead. The hack name is compared without
// case.
bool RefusesExpandedMessageRomWrite(const project::YazeProject& yaze_project);

}  // namespace yaze::core

#endif  // YAZE_CORE_MANIFEST_WRITE_POLICY_H
