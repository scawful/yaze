#ifndef YAZE_CLI_SERVICE_RESOURCES_REVIEW_FILE_H_
#define YAZE_CLI_SERVICE_RESOURCES_REVIEW_FILE_H_

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <span>

#include "absl/status/status.h"

namespace yaze::cli::resources {

// Keep a review from clobbering another agent's output, a donor or a ROM
// alias. Exclusive creation matters even after a command has checked the path.
inline absl::Status WriteNewReviewFile(const std::filesystem::path& path,
                                       std::span<const uint8_t> bytes) {
  if (path.native().find(std::filesystem::path::value_type{}) !=
      std::filesystem::path::string_type::npos)
    return absl::InvalidArgumentError("Invalid review path");
#ifdef _WIN32
  auto* file = _wfopen(path.c_str(), L"wbx");
#else
  auto* file = std::fopen(path.c_str(), "wbx");
#endif
  if (!file)
    return absl::FailedPreconditionError("Cannot create a new review file at " +
                                         path.string());
  const auto written = std::fwrite(bytes.data(), 1, bytes.size(), file);
  if (std::fclose(file) != 0 || written != bytes.size()) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return absl::DataLossError("Incomplete review file write at " +
                               path.string());
  }
  return absl::OkStatus();
}
}  // namespace yaze::cli::resources

#endif
