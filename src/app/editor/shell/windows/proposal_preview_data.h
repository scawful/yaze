#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_PREVIEW_DATA_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_PREVIEW_DATA_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "core/proposal_queue.h"
#include "util/indexed_png.h"

namespace yaze::editor {
struct ProposalPreviewPage {
  std::string label;
  std::filesystem::path image;
  std::string sha256;
  // A PNG made in memory. Used instead of the file when not empty.
  std::vector<uint8_t> image_png;
  // An offer without artwork can still expose the authored tile positions.
  struct Mark {
    enum Kind { kPoint, kPath, kRect } kind;
    uint32_t color_rgba;
    std::vector<std::array<float, 2>> points;  // normalized to map bounds
  };
  std::vector<Mark> marks;
  std::array<uint32_t, 128> changed_bytes{};
  bool byte_map = false;
};

// Reads only the revision-bound artwork index; never opens a packet or ROM.
std::vector<ProposalPreviewPage> LoadIndexedProposalPreviewPages(
    const std::filesystem::path& directory, const std::string& revision);
std::vector<ProposalPreviewPage> LoadProposalPreviewPages(
    const core::ProposalQueueEntry& entry,
    const std::filesystem::path& directory);
absl::StatusOr<util::PngImage> ReadProposalPreviewImage(
    const ProposalPreviewPage& page);
}  // namespace yaze::editor
#endif
