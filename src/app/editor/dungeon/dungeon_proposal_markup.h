#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROPOSAL_MARKUP_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROPOSAL_MARKUP_H_

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/status.h"

namespace yaze::editor {

inline constexpr int kProposalMarkupRoomPixels = 512;
inline constexpr int kProposalMarkupMaxPoints = 512;
inline constexpr int kProposalMarkupMaxCommentBytes = 1024;

struct ProposalMarkupPoint {
  int x = 0;
  int y = 0;
  bool operator==(const ProposalMarkupPoint&) const = default;
};

enum class ProposalMarkupKind { kStroke, kArrow, kComment };

struct ProposalMarkupEntry {
  int room_id = 0;
  ProposalMarkupKind kind = ProposalMarkupKind::kStroke;
  std::vector<ProposalMarkupPoint> points;
  std::string text;
  uint32_t id = 0;
  std::string proposal_sha256;
  bool operator==(const ProposalMarkupEntry&) const = default;
};

// Coordinates in saved feedback are unscaled room pixels. The sidecar is
// scoped to the proposal path. Each entry records the revision it reviewed.
// Existing annotations remain visible when that proposal is revised.
class DungeonProposalMarkup {
 public:
  void Open(const std::filesystem::path& proposal_path);
  bool Add(const ProposalMarkupEntry& draft);
  // Checks `<proposal>.feedback.json` for on-disk changes and reloads entries
  // without disturbing `generation_` (so an in-progress stroke is preserved).
  bool ReloadIfChanged();

  [[nodiscard]] bool ready() const { return ready_; }
  [[nodiscard]] uint64_t generation() const { return generation_; }
  [[nodiscard]] const std::string& error() const { return error_; }
  [[nodiscard]] const std::vector<ProposalMarkupEntry>& entries() const {
    return entries_;
  }

 private:
  absl::Status AddInternal(const ProposalMarkupEntry& draft);
  void RememberSidecarState();

  std::filesystem::path proposal_path_;
  std::filesystem::path sidecar_path_;
  std::string proposal_sha256_;
  std::string error_;
  std::vector<ProposalMarkupEntry> entries_;
  uint64_t generation_ = 0;
  bool ready_ = false;
  bool sidecar_known_ = false;
  bool sidecar_exists_ = false;
  uintmax_t sidecar_size_ = 0;
  std::filesystem::file_time_type sidecar_time_{};
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROPOSAL_MARKUP_H_
