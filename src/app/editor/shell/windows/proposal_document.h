#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_DOCUMENT_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_PROPOSAL_DOCUMENT_H_

#include <filesystem>

#include "core/proposal_queue.h"

namespace yaze::editor {

struct ProposalDocument {
  std::string project;
  core::ProposalQueueEntry entry;
};

bool IsProposalDocumentPath(const std::filesystem::path& path);
absl::StatusOr<ProposalDocument> ResolveProposalDocument(
    const std::filesystem::path& path, const project::YazeProject* current);

}  // namespace yaze::editor
#endif
