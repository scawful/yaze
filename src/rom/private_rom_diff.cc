#include "rom/private_rom_diff.h"

#include <algorithm>
#include <fstream>
#include "absl/strings/ascii.h"

#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "rom/rom_diff.h"
#include "util/macro.h"

namespace yaze::rom {
namespace {
using State = PrivateRomRangeState;
using Bytes = std::vector<uint8_t>;

absl::StatusOr<std::string> ReadPinned(const std::filesystem::path& path,
                                       const std::string& hash) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || !std::filesystem::is_regular_file(path, ec))
    return absl::NotFoundError("Cannot read ROM: " + path.string());
  if (!size || size > 16 * 1024 * 1024 + kCopierHeaderSize)
    return absl::InvalidArgumentError("Invalid ROM size: " + path.string());
  std::string data(size, '\0');
  std::ifstream file(path, std::ios::binary);
  if (!file.read(data.data(), data.size()) || file.peek() != EOF ||
      core::ComputeSourceArtifactSha256(data) != hash)
    return absl::FailedPreconditionError("ROM changed since it was offered: " +
                                         path.string());
  return data;
}

Bytes Payload(const std::string& raw) {
  const auto* p = reinterpret_cast<const uint8_t*>(raw.data());
  const auto skip =
      DetectCopierHeader(p, raw.size()) == CopierHeaderReason::kNone
          ? 0
          : kCopierHeaderSize;
  return Bytes(p + skip, p + raw.size());
}

bool SameTail(const Bytes& lhs, const Bytes& rhs, size_t from) {
  return lhs.size() == rhs.size() && lhs.size() >= from &&
         std::equal(lhs.begin() + from, lhs.end(), rhs.begin() + from);
}

std::vector<PrivateRomRange> Classify(const Bytes& base, const Bytes& candidate,
                                      const Bytes& current) {
  std::vector<PrivateRomRange> result;
  const size_t common = std::min(base.size(), candidate.size());
  for (const auto& [start, end] : ComputeDiffRanges(base, candidate).ranges) {
    const size_t limit = std::min<size_t>(end, common);
    for (size_t i = start; i < limit; ++i) {
      State state = State::kConflict;
      if (i < current.size()) {
        if (current[i] == base[i])
          state = State::kApplicable;
        if (current[i] == candidate[i])
          state = State::kAlreadyApplied;
      }
      if (!result.empty() && result.back().end == i &&
          result.back().state == state) {
        ++result.back().end;
      } else {
        result.push_back({i, i + 1, state});
      }
    }
  }
  if (base.size() != candidate.size()) {
    State state = State::kConflict;
    if (SameTail(current, base, common))
      state = State::kApplicable;
    if (SameTail(current, candidate, common))
      state = State::kAlreadyApplied;
    result.push_back({common,
                      std::max({base.size(), candidate.size(), current.size()}),
                      state, true});
  }
  return result;
}
}  // namespace

absl::StatusOr<PrivateRomDiff> LoadPrivateRomDiff(
    const std::filesystem::path& baseline, const std::string& baseline_sha256,
    const std::filesystem::path& candidate, const std::string& candidate_sha256,
    const Bytes& current, const Bytes& current_header,
    const std::filesystem::path& current_path) {
  if (current.empty())
    return absl::FailedPreconditionError("Open a ROM to compare.");
  ASSIGN_OR_RETURN(auto raw_base, ReadPinned(baseline, baseline_sha256));
  ASSIGN_OR_RETURN(auto raw_candidate, ReadPinned(candidate, candidate_sha256));
  PrivateRomDiff diff;
  diff.current_path = current_path;
  diff.baseline_path = baseline;
  diff.candidate_path = candidate;
  diff.baseline_sha256 = baseline_sha256;
  diff.candidate_sha256 = candidate_sha256;
  diff.baseline = Payload(raw_base);
  diff.candidate = Payload(raw_candidate);
  diff.current = current;
  diff.current_header = current_header;
  diff.ranges = Classify(diff.baseline, diff.candidate, diff.current);
  return diff;
}

absl::Status ExportPrivateRomMerge(const PrivateRomDiff& diff,
                                   const std::vector<size_t>& selected,
                                   const Bytes& current,
                                   const Bytes& current_header,
                                   const std::filesystem::path& new_file,
                                   std::string* exported_sha256) {
  if (!diff.current_path.empty()) {
    std::error_code ec;
    const auto source =
        std::filesystem::weakly_canonical(diff.current_path, ec);
    if (ec)
      return absl::FailedPreconditionError(
          "Cannot resolve the current ROM path.");
    const auto output = std::filesystem::weakly_canonical(new_file, ec);
    if (ec || output == source)
      return absl::FailedPreconditionError(
          "Choose a separate file for the merged copy.");
  }
  const auto ext = absl::AsciiStrToLower(new_file.extension().string());
  if (ext != ".sfc" && ext != ".smc")
    return absl::InvalidArgumentError("Choose a new .sfc or .smc file.");
  if (selected.empty())
    return absl::InvalidArgumentError("Select at least one change.");
  if (current != diff.current || current_header != diff.current_header)
    return absl::FailedPreconditionError(
        "The current ROM changed. Reopen the comparison.");
  ASSIGN_OR_RETURN(auto raw_base,
                   ReadPinned(diff.baseline_path, diff.baseline_sha256));
  ASSIGN_OR_RETURN(auto raw_private,
                   ReadPinned(diff.candidate_path, diff.candidate_sha256));
  Bytes merged = current;
  for (size_t index : selected) {
    if (index >= diff.ranges.size() ||
        diff.ranges[index].state != State::kApplicable)
      return absl::FailedPreconditionError(
          "Only applicable changes can be merged.");
    const auto& range = diff.ranges[index];
    if (range.resizes_rom)
      merged.resize(diff.candidate.size());
    const size_t end = std::min(range.end, diff.candidate.size());
    std::copy(diff.candidate.begin() + range.begin,
              diff.candidate.begin() + end, merged.begin() + range.begin);
  }
  std::string bytes(current_header.begin(), current_header.end());
  bytes.append(merged.begin(), merged.end());
  // The publication lock guards both pinned inputs and creates the output
  // atomically with no replacement if the path already exists.
  ASSIGN_OR_RETURN(auto lock, core::AcquireSourceArtifactPublicationLock(
                                  {new_file}, {},
                                  {diff.baseline_path, diff.candidate_path}));
  const auto digest =
      exported_sha256 ? core::ComputeSourceArtifactSha256(bytes) : "";
  RETURN_IF_ERROR(core::PublishSourceArtifacts(
      *lock,
      {{diff.baseline_path, raw_base, raw_base},
       {diff.candidate_path, raw_private, raw_private},
       {new_file, std::nullopt, std::move(bytes)}},
      diff.baseline_sha256));
  if (exported_sha256)
    *exported_sha256 = digest;
  return absl::OkStatus();
}
}  // namespace yaze::rom
