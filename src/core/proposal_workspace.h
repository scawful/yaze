#ifndef YAZE_CORE_PROPOSAL_WORKSPACE_H_
#define YAZE_CORE_PROPOSAL_WORKSPACE_H_

#include <filesystem>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::core {

struct ProposalWorkspace {
  std::filesystem::path root;
  std::filesystem::path project_file;
  std::filesystem::path rom_file;
  std::filesystem::path original_project;
  std::string proposal_id;
  std::string domain;
  std::string context_note;
  int target = -1;
  int graphics_entrance_slot = -1;
  int unbound_references = 0;
  std::string baseline_rom_sha256;
};

// Read a prepared packet and verify its preserved baseline. This does not
// import proposal pixels, load a ROM model, or manufacture a save receipt.
absl::StatusOr<ProposalWorkspace> LoadProposalWorkspace(
    const std::filesystem::path& packet_root);

absl::Status ValidateProposalProjectBindings(
    const project::YazeProject& project, const ProposalWorkspace& workspace);

// Export saved-file changes and the user's note. Call normal Save first in
// the UI; this operation never saves models or writes the project/base ROM.
absl::StatusOr<std::filesystem::path> ExportProposalFeedback(
    const ProposalWorkspace& workspace, const std::string& note);

// The unsent "What changed?" note lives beside proposal.json, outside the
// draft project, so it never appears as a changed draft file.
std::filesystem::path ProposalNoteDraftPath(const ProposalWorkspace& workspace);

// Returns an empty note when no draft exists. Refuses a symlinked draft.
absl::StatusOr<std::string> ReadProposalNoteDraft(
    const ProposalWorkspace& workspace);

// Atomically replaces the note draft. An empty note removes the draft file.
absl::Status WriteProposalNoteDraft(const ProposalWorkspace& workspace,
                                    const std::string& note);

// True when `project_path` is the draft project of a loadable proposal
// packet (the packet root is two folders above the descriptor).
bool IsProposalDraftProject(const std::string& project_path);

// True for transient runtime/lock files (lockfiles, native save receipts,
// bundle manifest metadata, and automatic backups) excluded from user-facing
// `changed_files` feedback diffs.
bool IsEphemeralProposalRuntimeFile(std::string_view relative_path);

}  // namespace yaze::core
#endif  // YAZE_CORE_PROPOSAL_WORKSPACE_H_
