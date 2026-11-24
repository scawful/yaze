#ifndef YAZE_CORE_PLANNING_OPS_INDEX_H_
#define YAZE_CORE_PLANNING_OPS_INDEX_H_

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/project_plan.h"
#include "nlohmann/json.hpp"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::core {

inline constexpr std::string_view kOpsReviewBoardSchemaV1 =
    "yaze.review_board.v1";
inline constexpr std::string_view kOpsReviewBoardSchemaV2 =
    "yaze.review_board.v2";
inline constexpr std::string_view kOpsReviewBoardFeedbackSchemaV1 =
    "yaze.review_board_feedback.v1";
inline constexpr std::string_view kOpsReviewBoardFeedbackSchemaV2 =
    "yaze.review_board_feedback.v2";
inline constexpr std::string_view kOpsLiveOverworldProposalSchema =
    "yaze.overworld_live_proposal.v1";
inline constexpr std::string_view kOpsLiveOverworldProposalSchemaV2 =
    "yaze.overworld_live_proposal.v2";
inline constexpr std::string_view kOpsLiveOverworldProposalFeedbackSchema =
    "yaze.overworld_live_proposal_feedback.v1";
inline constexpr std::string_view kLandingRequestSchema =
    "yaze.landing_request.v1";

// ============================================================================
// Markdown Work Queue
// ============================================================================

struct PlanningQueueItem {
  std::string id;
  std::string title;
  std::string owner;
  std::string status;
  // Normalized bucket: "open" | "in_progress" | "ready" | "held" | "blocked" |
  // "done" | "other".
  std::string normalized_status;
  std::string source;
  std::string decision;
  std::string priority;
  std::vector<std::string> targets;
  int line_number = 0;  // 1-based line number in the markdown source.
};

std::string NormalizePlanningQueueStatus(std::string_view status);

// Parses standard Markdown pipe tables dynamically by header columns, including
// both `| # | Work | Source | Decision | Owner | Status |` and compact
// `| ID | Priority | Scope | Owner | Status |` variants.
std::vector<PlanningQueueItem> ParsePlanningQueueMarkdown(
    std::string_view markdown);

// ============================================================================
// Active Locks & Editor Lock Inspection
// ============================================================================

struct PlanningLockEntry {
  std::string section;
  std::string owner;
  std::string summary;
  bool is_blocking = false;
};

struct EditorLockStatus {
  std::string lock_path;
  bool exists = false;
  bool parse_ok = false;
  bool is_live = false;
  std::string owner;
  long pid = 0;
  std::string since;
  std::string description;
  std::string error;
};

// Parses section headings and bullet items from a locks/anchors Markdown file.
std::vector<PlanningLockEntry> ParsePlanningLocksMarkdown(
    std::string_view markdown);

// Parses JSON locks array or object ({"locks": [...]}) if a project stores its
// locks ledger as JSON.
std::vector<PlanningLockEntry> ParsePlanningLocksJson(
    std::string_view json_text);

// Inspects a project `.rom-editor.lock` file without acquiring or modifying it.
EditorLockStatus InspectEditorLockFile(const std::filesystem::path& lock_path);

// ============================================================================
// Core Review Board JSON Scanner & Feedback Collector (No PNG/SDL Deps)
// ============================================================================

struct ReviewBoardSummary {
  std::string id;
  std::string title;
  std::string ask;
  std::string priority = "normal";
  std::string author;
  std::string group;
  std::string status;  // current | superseded | stale_landed | stale_decided
  std::string created_at;
  std::string subject_kind;
  std::string subject_id;
  int question_count = 0;
  int media_count = 0;
  std::string latest_decision;
  std::string latest_feedback_at;
  bool waiting_on_user = false;
  std::string folder;
  std::string feedback_path;
};

struct ReviewBoardSummaryScan {
  std::vector<ReviewBoardSummary> boards;
  std::vector<std::string> errors;
};

struct ReviewBoardDetail {
  ReviewBoardSummary summary;
  std::string schema;
  std::string why;
  std::string subject_label;
  std::string status_reason;
  nlohmann::json board_json = nlohmann::json::object();
  nlohmann::json feedback_json = nlohmann::json::object();
  bool has_feedback = false;
  std::string feedback_error;
};

ReviewBoardSummaryScan ScanReviewBoardSummaries(
    const std::filesystem::path& dir);

absl::StatusOr<ReviewBoardDetail> LoadReviewBoardDetail(
    const std::filesystem::path& dir, std::string_view id);

struct ReviewBoardFeedbackRecord {
  std::string id;
  std::string status;
  std::string latest_decision;
  std::string latest_answers_json;  // compact JSON object string
  std::string latest_comment;
  std::string latest_at;
  int new_entry_count = 0;
  std::string feedback_path;
};

struct ReviewBoardFeedbackCollection {
  std::vector<ReviewBoardFeedbackRecord> records;
  std::string newest_at;
  std::vector<std::string> warnings;
};

// Returns all boards with feedback history entries strictly newer than
// `since_iso` (or all submitted boards when `since_iso` is empty).
absl::StatusOr<ReviewBoardFeedbackCollection> CollectReviewBoardFeedback(
    const std::filesystem::path& dir, std::string_view since_iso = {});

// Reads the `last_seen_at` ISO-8601 watermark from a JSON state file.
// Returns an empty string when the file does not exist yet.
absl::StatusOr<std::string> ReadReviewFeedbackWatermark(
    const std::filesystem::path& state_file);

// Atomically writes the JSON watermark state file.
absl::Status WriteReviewFeedbackWatermark(
    const std::filesystem::path& state_file, std::string_view last_seen_at,
    int boards_count = 0);

// ============================================================================
// Unified Proposals & Landing Requests
// ============================================================================

struct LandingRequest {
  std::string id;
  std::string queue_row;
  std::string title;
  std::string why;
  std::string candidate_rom;
  std::string candidate_sha256;
  std::string base_sha256;
  std::vector<std::string> changed;
  std::string diff_png;
  std::string rollback_hint;
  std::string author;
  std::string created_at;
  std::string priority = "normal";
  std::string status = "pending";
};

absl::StatusOr<LandingRequest> ParseLandingRequest(std::string_view json_text);

enum class UnifiedProposalKind {
  kReviewBoard,
  kLiveOverworld,
  kActor,
  kLandingRequest,
  kPlanAgentUpdate,
};

const char* UnifiedProposalKindName(UnifiedProposalKind kind);

struct UnifiedProposalEntry {
  UnifiedProposalKind kind = UnifiedProposalKind::kReviewBoard;
  std::string id;
  std::string title;
  std::string author;
  std::string summary;
  std::string status;
  std::string priority = "normal";
  std::string created_at;
  std::string target;
  std::string packet_path;
  std::string feedback_path;
  bool waiting_on_user = false;
};

struct UnifiedProposalScan {
  std::vector<UnifiedProposalEntry> proposals;
  std::vector<std::string> errors;
};

// Scans `review_boards_dir` and `proposals_dir` (top-level and 1-level nested
// packet folders) into one sorted list (waiting first, newest first).
UnifiedProposalScan ScanUnifiedProposals(
    const std::filesystem::path& review_boards_dir,
    const std::filesystem::path& proposals_dir);

struct ValidatedProposalPacket {
  UnifiedProposalKind kind = UnifiedProposalKind::kLiveOverworld;
  std::string schema;
  std::string id;
  std::string title;
  std::string default_filename;
  std::string sha256;
  int map_id = -1;
  std::vector<std::string> attachment_paths;
};

// Validates a packet against one of the supported proposal schemas:
// `yaze.overworld_live_proposal.v1/v2`, `yaze.landing_request.v1`, or
// `yaze.plan.agent_update/1`.
absl::StatusOr<ValidatedProposalPacket> ValidateProposalPacket(
    std::string_view json_text, std::string_view fallback_id = {});

// ============================================================================
// Project Plan Validation & Unified Ops Snapshot
// ============================================================================

struct PlanningValidationContext {
  std::string queue_file;
  std::string locks_file;
  std::string checkpoints_file;
  std::string expectations_file;
};

struct PlanningValidationIssue {
  std::string severity;  // "error" | "warning"
  std::string code;
  std::string target;
  std::string message;
};

struct PlanningValidationResult {
  std::vector<PlanningValidationIssue> issues;
  int error_count = 0;
  int warning_count = 0;

  bool ok() const { return error_count == 0; }
};

PlanningValidationResult ValidateProjectPlan(
    const ProjectPlan& plan, const PlanningValidationContext& context = {});

struct PlanningOpsSnapshot {
  std::string project_path;
  std::string plan_path;
  std::string queue_path;
  std::string locks_path;
  std::string review_boards_dir;
  std::string proposals_dir;
  std::string checkpoints_path;
  std::string expectations_path;

  bool has_plan = false;
  ProjectPlan plan;
  std::string plan_sha256;

  std::vector<PlanningQueueItem> queue_items;
  std::vector<PlanningLockEntry> locks;
  std::optional<EditorLockStatus> editor_lock;
  std::vector<ReviewBoardSummary> review_boards;
  std::vector<UnifiedProposalEntry> proposals;

  int checkpoints_count = 0;
  int expectations_count = 0;

  PlanningValidationResult validation;
  std::vector<std::string> load_warnings;
};

absl::StatusOr<PlanningOpsSnapshot> LoadPlanningOpsSnapshot(
    const project::YazeProject& project);

// Returns current UTC time formatted as YYYY-MM-DDTHH:MM:SSZ.
std::string CurrentUtcTimestampIso();

}  // namespace yaze::core

#endif  // YAZE_CORE_PLANNING_OPS_INDEX_H_
