#ifndef YAZE_ROM_PRIVATE_ROM_DIFF_H
#define YAZE_ROM_PRIVATE_ROM_DIFF_H

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::rom {

enum class PrivateRomRangeState { kApplicable, kAlreadyApplied, kConflict };

struct PrivateRomRange {
  size_t begin;
  size_t end;  // Exclusive PC offset.
  PrivateRomRangeState state;
  bool resizes_rom = false;
};

struct PrivateRomDiff {
  std::filesystem::path baseline_path, candidate_path, current_path;
  std::string baseline_sha256, candidate_sha256;
  std::vector<uint8_t> baseline, candidate, current, current_header;
  std::vector<PrivateRomRange> ranges;
};

// All three payloads use headerless PC offsets. The current ROM's optional
// copier header is preserved verbatim in exported files.
absl::StatusOr<PrivateRomDiff> LoadPrivateRomDiff(
    const std::filesystem::path& baseline, const std::string& baseline_sha256,
    const std::filesystem::path& candidate, const std::string& candidate_sha256,
    const std::vector<uint8_t>& current,
    const std::vector<uint8_t>& current_header,
    const std::filesystem::path& current_path = {});

absl::Status ExportPrivateRomMerge(const PrivateRomDiff& diff,
                                   const std::vector<size_t>& selected,
                                   const std::vector<uint8_t>& current,
                                   const std::vector<uint8_t>& current_header,
                                   const std::filesystem::path& new_file,
                                   std::string* exported_sha256 = nullptr);

}  // namespace yaze::rom
#endif
