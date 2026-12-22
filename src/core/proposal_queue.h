#ifndef YAZE_CORE_PROPOSAL_QUEUE_H_
#define YAZE_CORE_PROPOSAL_QUEUE_H_

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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
// IDs are unique within a kind. An empty kind matches any, and an ID that is
// used by several kinds then asks for one.
absl::StatusOr<ProposalQueueEntry> FindQueuedProposal(
    const std::vector<ProposalQueueEntry>& entries, const std::string& id,
    const std::string& kind = "");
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

// ---------------------------------------------------------------------------
// Planning board review list (single review list)
//
// The planning board serves `GET <base>/api/review-items`
// (schema `yaze.review_item_list.v2`) and accepts
// `POST <base>/api/review-items/<id>/decide`. HTTP is injected by the caller so
// yaze_core carries no network dependency; tests pass a mock transport.
// ---------------------------------------------------------------------------

struct BoardReviewItem {
  std::string id;
  std::string board_id;
  std::string title;
  std::string author;
  std::string group;
  std::string priority;
  // waiting | later | decided | applied | dismissed | archived | draft
  std::string state;
  // Last verdict recorded on the board (approve, needs_changes, later, ...).
  std::string verdict_status;
  std::string tldr;
  std::string ask;
  std::string updated_at;
  std::string primary_proposal_id;
  std::string baseline_sha256;
  std::string candidate_sha256;
  // `tech_notes` revision data: the digest of the board file the reviewer saw.
  std::string board_sha256;
  int board_revision = 0;
  int proposal_revision = 0;
  // Design choices the reviewer must answer on the board itself.
  int question_count = 0;
  int story_beat_count = 0;
  std::vector<std::string> changes;
  std::vector<std::string> proposal_ids;
  bool waiting = false;
  bool stale_vs_live = false;
  bool needs_re_review = false;

  // An item with design choices is never accepted in one click: the board's
  // decision form records each choice explicitly.
  bool RequiresBoardDecisionForm() const {
    return question_count > 0 || story_beat_count > 0;
  }
};

struct BoardReviewList {
  std::vector<BoardReviewItem> items;
  // The board's own waiting total; kept for display, never added to local rows.
  int waiting = 0;
  int deferred = 0;
  std::string live_rom_sha256;
};

// Returns the response body. kUnavailable means the board cannot be reached;
// any other error is a refusal that should be shown to the reviewer.
using ReviewHttpTransport = std::function<absl::StatusOr<std::string>(
    std::string_view method, const std::string& url, const std::string& body)>;

// YAZE_PLANNING_BOARD_URL overrides http://127.0.0.1:55260. The values `off`,
// `none` and `0` disable the board and return an empty string.
std::string PlanningBoardBaseUrl();
absl::StatusOr<BoardReviewList> ParseBoardReviewList(std::string_view json);
absl::StatusOr<BoardReviewList> FetchBoardReviewList(
    const ReviewHttpTransport& http, std::string_view base_url);

enum class BoardDecision { kApprove, kNeedsChanges, kLater, kReopen };
// The board's wire names: approve, needs_changes, later, reopen.
const char* BoardDecisionName(BoardDecision decision);
// What the reviewer saw. Non-empty fields become `expected_*` guards the board
// checks before recording anything (HTTP 409 when the item moved on).
struct BoardDecisionPrecondition {
  std::string expected_updated_at;
  std::string expected_board_sha256;
  std::string expected_candidate_sha256;
  bool require_explicit_answers = false;
};
std::string BuildBoardDecisionBody(
    BoardDecision decision, std::string_view comment,
    const BoardDecisionPrecondition& precondition = {});
// `<base>/reviews#item=<id>`: the board's decision form for one item.
std::string BoardReviewUrl(std::string_view base_url, std::string_view item_id);
std::string BoardDecisionUrl(std::string_view base_url,
                             std::string_view item_id);
// Sending changes back requires a note, matching the board.
absl::Status SubmitBoardDecision(
    const ReviewHttpTransport& http, std::string_view base_url,
    std::string_view item_id, BoardDecision decision,
    std::string_view comment = {},
    const BoardDecisionPrecondition& precondition = {});

enum class ReviewGroup { kWaiting, kLater, kLanded, kSentBack, kArchived };
const char* ReviewGroupName(ReviewGroup group);

// One reviewable thing. A board item and the queue rows that belong to it are
// one row; twin ids (queue id vs board id) are linked through the board's
// proposal ids and the queue's `review_board_id`.
struct ReviewRow {
  std::optional<ProposalQueueEntry> local;  // Primary linked queue row.
  std::optional<BoardReviewItem> board;
  int linked_local = 0;
  // (kind, id) of every linked queue row, so any twin selects this row.
  std::vector<std::pair<std::string, std::string>> local_keys;
  ReviewGroup group = ReviewGroup::kWaiting;
  bool waiting = false;
};

struct ReviewList {
  std::vector<ReviewRow> rows;
  // The one authoritative waiting count: board `waiting` items plus queue rows
  // that the board does not know (queued or kept for later).
  int waiting = 0;
  bool board_connected = false;
};

// `board` is null when the board is unreachable; the result is then the local
// queue alone.
ReviewList ReconcileReviewList(const std::vector<ProposalQueueEntry>& local,
                               const BoardReviewList* board);

}  // namespace yaze::core
#endif  // YAZE_CORE_PROPOSAL_QUEUE_H_
