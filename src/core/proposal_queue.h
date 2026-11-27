#ifndef YAZE_CORE_PROPOSAL_QUEUE_H_
#define YAZE_CORE_PROPOSAL_QUEUE_H_

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::core {

enum class ProposalQueueState {
  kQueued,
  kInReview,
  kLater,
  kApplied,
  kLanded,
  kDismissed
};
const char* ProposalQueueStateName(ProposalQueueState state);
absl::StatusOr<ProposalQueueState> ParseProposalQueueState(
    std::string_view name);

struct ProposalQueueMetadata {
  // A fallback for formats without a native packet ID.
  std::string id;
  std::string title;
  std::string summary;
  std::string author;
  std::string branch;
  // Serialized JSON object of extension metadata keys preserved in queue rows.
  std::string extra_json;
  // When true, copy the offered packet into <proposals_dir>/packets/<id>/r<N>/.
  bool copy_packet = false;
};

struct ProposalQueueEntry {
  std::string kind;
  std::string id;
  std::string title;
  std::string summary;
  std::string author;
  std::string branch;
  std::string target;
  std::string schema;
  // Canonical packet directory for Workbench, file for other formats.
  std::string packet_path;
  // Runtime anchor for verifying relative references after a project move.
  std::filesystem::path source_anchor;
  // Prior locations retain their own feedback sidecars.
  std::vector<std::string> previous_packet_paths;
  std::string baseline_rom_path;
  std::string candidate_rom_path;
  std::string baseline_sha256;
  std::string candidate_sha256;
  std::string revision_sha256;
  std::string offered_at;
  std::string updated_at;
  // Serialized JSON object of non-core extension fields (e.g. verification).
  std::string extra_json;
  int revision = 1;
  ProposalQueueState state = ProposalQueueState::kQueued;
};

struct ProposalQueueEntryHealth {
  bool missing_packet = false;
  bool stale = false;
  std::string detail;
};

ProposalQueueEntryHealth InspectProposalQueueEntryHealth(
    const ProposalQueueEntry& entry, std::string_view active_rom_sha256 = {});

std::filesystem::path ProposalQueueDirectory(
    const project::YazeProject& project);
std::filesystem::path ProposalQueueFile(
    const std::filesystem::path& proposals_dir);

// Reading a project without a queue returns an empty list and creates no files.
absl::StatusOr<std::vector<ProposalQueueEntry>> LoadProposalQueue(
    const std::filesystem::path& proposals_dir);
absl::StatusOr<ProposalQueueEntry> OfferProposalToQueue(
    const std::filesystem::path& proposals_dir,
    const std::filesystem::path& packet_path,
    const ProposalQueueMetadata& metadata = {});
absl::StatusOr<ProposalQueueEntry> OfferPrivateRomToQueue(
    const std::filesystem::path& proposals_dir,
    const std::filesystem::path& baseline_rom,
    const std::filesystem::path& candidate_rom,
    const ProposalQueueMetadata& metadata = {});
absl::Status VerifyProposalQueueEntry(const ProposalQueueEntry& entry);
absl::StatusOr<ProposalQueueEntry> SetProposalQueueState(
    const std::filesystem::path& proposals_dir, std::string_view kind,
    std::string_view id, ProposalQueueState state,
    std::string_view expected_revision_sha256 = {},
    std::string_view extra_merge_json = {});

}  // namespace yaze::core
#endif  // YAZE_CORE_PROPOSAL_QUEUE_H_
