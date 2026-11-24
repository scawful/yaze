#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_PREVIEW_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_PREVIEW_H_

#include <filesystem>
#include <memory>

namespace yaze::core {
struct ProposalQueueEntry;
}
namespace yaze::editor {

// Call only for the visible selection. The content and image upload are cached.
class ProposalPreview {
 public:
  ProposalPreview();
  ~ProposalPreview();
  void Draw(const core::ProposalQueueEntry& entry,
            const std::filesystem::path& queue_directory);
  void Clear();

 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace yaze::editor
#endif
