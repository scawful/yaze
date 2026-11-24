#ifndef YAZE_CORE_PROPOSAL_MERGE_DECISION_H_
#define YAZE_CORE_PROPOSAL_MERGE_DECISION_H_

#include <filesystem>
#include <map>
#include <string>
#include <tuple>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::core {
struct ProposalQueueEntry;
enum class ProposalQueueState;

// The reviewed state is granted only to the revision the editor actually opened.
absl::StatusOr<ProposalQueueEntry> SetProposalQueueStateForRevision(
    const std::filesystem::path& dir, const ProposalQueueEntry& expected,
    ProposalQueueState next);

struct ProposalMergeDecision {
  bool approved;
  std::string decided_at;
};

// Kind, ID, revision number and digest identify one reviewed offer.
// Keeping the ledger separate preserves decisions across older v1 queue writers.
using ProposalMergeDecisions =
    std::map<std::tuple<std::string, std::string, int, std::string>,
             ProposalMergeDecision>;

std::filesystem::path ProposalMergeDecisionFile(
    const std::filesystem::path& dir);
absl::StatusOr<ProposalMergeDecisions> LoadProposalMergeDecisions(
    const std::filesystem::path& dir);
const ProposalMergeDecision* FindProposalMergeDecision(
    const ProposalMergeDecisions& decisions, const ProposalQueueEntry& entry);
absl::Status SetProposalMergeApproval(const std::filesystem::path& dir,
                                      const ProposalQueueEntry& expected,
                                      bool approve);
}  // namespace yaze::core

#endif  // YAZE_CORE_PROPOSAL_MERGE_DECISION_H_
