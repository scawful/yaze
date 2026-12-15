#ifndef YAZE_CLI_SERVICE_RESOURCES_REVIEW_PNG_H_
#define YAZE_CLI_SERVICE_RESOURCES_REVIEW_PNG_H_

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <span>

#include "absl/status/status.h"

namespace yaze::cli::resources {

// Keep a review from clobbering another agent's output, a donor or a ROM
// alias. Exclusive creation matters even after a command has checked the path.
inline absl::Status WriteNewReviewPng(const std::filesystem::path& path,
                                      std::span<const uint8_t> png) {
  if (path.extension() != ".png" ||
      path.native().find(std::filesystem::path::value_type{}) !=
          std::filesystem::path::string_type::npos)
    return absl::InvalidArgumentError("Choose a new .png file");
#ifdef _WIN32
  auto* file = _wfopen(path.c_str(), L"wbx");
#else
  auto* file = std::fopen(path.c_str(), "wbx");
#endif
  if (!file)
    return absl::FailedPreconditionError("Cannot create a new PNG at " +
                                         path.string());
  const auto written = std::fwrite(png.data(), 1, png.size(), file);
  if (std::fclose(file) != 0 || written != png.size())
    return absl::DataLossError("Incomplete PNG write at " + path.string());
  return absl::OkStatus();
}
}  // namespace yaze::cli::resources

#endif
