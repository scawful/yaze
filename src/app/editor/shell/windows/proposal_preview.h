#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_PREVIEW_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_PREVIEW_H_

#include <filesystem>
#include <memory>
#include <string>

struct ImVec2;
namespace yaze::core {
struct ProposalQueueEntry;
}
namespace yaze::editor {
struct ProposalPreviewPage;

// Call only for the visible selection. The content and image upload are cached.
class ProposalPreview {
 public:
  ProposalPreview();
  ~ProposalPreview();
  void Draw(const core::ProposalQueueEntry& entry,
            const std::filesystem::path& queue_directory);
  // Paints inside an existing visible row; returns false for a kind icon.
  bool DrawThumbnail(const core::ProposalQueueEntry& row,
                     const std::filesystem::path& directory, ImVec2 pos,
                     float size);
  void Clear();
  void DrawPage(const std::string& revision, const ProposalPreviewPage& page);

 private:
  void DrawLoadedPages();
  struct State;
  std::unique_ptr<State> state_;
  struct Thumbnails;
  std::unique_ptr<Thumbnails> thumbnails_;
};
}  // namespace yaze::editor
#endif
