#include "rom/planned_writes.h"

#include <algorithm>
#include <utility>

#include "absl/strings/str_format.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "rom/transaction.h"
#include "rom/write_fence.h"
#include "util/macro.h"

namespace yaze::rom {

absl::Status ApplyPlannedWrites(Rom& rom,
                                std::span<const PlannedWrite> writes) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  // Validate every run, and that no two overlap, before touching the ROM.
  WriteFence fence;
  bool any_bytes = false;
  for (const PlannedWrite& write : writes) {
    if (write.bytes.empty()) {
      continue;
    }
    const uint64_t end =
        static_cast<uint64_t>(write.start) + write.bytes.size();
    if (end > static_cast<uint64_t>(rom.size())) {
      return absl::OutOfRangeError(absl::StrFormat(
          "%s write [0x%06X, 0x%06llX) is outside the ROM (size 0x%06X)",
          write.label.empty() ? "Planned" : write.label.c_str(), write.start,
          static_cast<unsigned long long>(end),
          static_cast<unsigned int>(rom.size())));
    }
    RETURN_IF_ERROR(
        fence.Allow(write.start, static_cast<uint32_t>(end),
                    write.label.empty() ? "PlannedWrite" : write.label));
    any_bytes = true;
  }
  if (!any_bytes) {
    return absl::OkStatus();
  }

  if (IsNativeSpecialOverworldLayout(rom.InspectLyraLayout())) {
    // The native commit checks each changed byte against `allowed` and each
    // changed run against the caller's fences, then swaps the image in one
    // step. The local fence is not installed here: a changed run that spans
    // two adjacent planned writes would not fit inside one fence range.
    const std::vector<uint8_t> baseline = rom.vector();
    std::vector<uint8_t> candidate = baseline;
    std::vector<std::pair<uint32_t, uint32_t>> allowed;
    allowed.reserve(writes.size());
    for (const PlannedWrite& write : writes) {
      if (write.bytes.empty()) {
        continue;
      }
      std::copy(write.bytes.begin(), write.bytes.end(),
                candidate.begin() + write.start);
      allowed.emplace_back(write.start, write.end());
    }
    return rom.CommitNativeNonOverworldImage(baseline, std::move(candidate),
                                             allowed);
  }

  ScopedRomTransaction transaction(rom);
  ScopedWriteFence fence_scope(&rom, &fence);
  for (const PlannedWrite& write : writes) {
    if (write.bytes.empty()) {
      continue;
    }
    RETURN_IF_ERROR(
        rom.WriteVector(static_cast<int>(write.start), write.bytes));
  }
  transaction.Commit();
  return absl::OkStatus();
}

}  // namespace yaze::rom
