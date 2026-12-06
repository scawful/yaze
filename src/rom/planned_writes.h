#ifndef YAZE_ROM_PLANNED_WRITES_H
#define YAZE_ROM_PLANNED_WRITES_H

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"

namespace yaze {
class Rom;
}  // namespace yaze

namespace yaze::rom {

// One exact run of bytes that a domain writer has planned for the ROM.
// `start` is a PC offset; the run covers the half-open range [start, end()).
struct PlannedWrite {
  uint32_t start = 0;
  std::vector<uint8_t> bytes;
  // Names the run in fence and refusal messages, e.g. "ExpandedMessageBank".
  std::string label;

  uint32_t end() const { return start + static_cast<uint32_t>(bytes.size()); }
};

// Applies `writes` to `rom` as one all-or-nothing change.
//
// This is the one place a domain writer chooses between the two ROM commit
// paths, so a yaze editor and a z3ed command that save the same data behave
// the same on every supported ROM layout:
//
//   - Native special-overworld layouts (Oracle of Secrets / Lyra) refuse
//     Rom::Write*. The runs are committed through
//     Rom::CommitNativeNonOverworldImage, which refuses native overworld
//     storage and any byte outside the planned runs.
//   - Every other layout writes each run through Rom::WriteVector under a
//     WriteFence that admits only the planned runs.
//
// Fences the caller installed still apply on both paths. Runs must not
// overlap; empty runs are ignored. On any failure the ROM is unchanged.
//
// Callers stay responsible for project and hack-manifest policy checks; this
// function only guarantees how the bytes reach the ROM.
absl::Status ApplyPlannedWrites(Rom& rom, std::span<const PlannedWrite> writes);

}  // namespace yaze::rom

#endif  // YAZE_ROM_PLANNED_WRITES_H
