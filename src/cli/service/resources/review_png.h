#ifndef YAZE_CLI_SERVICE_RESOURCES_REVIEW_PNG_H_
#define YAZE_CLI_SERVICE_RESOURCES_REVIEW_PNG_H_

#include "cli/service/resources/review_file.h"

namespace yaze::cli::resources {

inline absl::Status WriteNewReviewPng(const std::filesystem::path& path,
                                      std::span<const uint8_t> png) {
  if (path.extension() != ".png")
    return absl::InvalidArgumentError("Choose a new .png file");
  return WriteNewReviewFile(path, png);
}
}  // namespace yaze::cli::resources

#endif
