// Generic planning ops index: Markdown queue/locks parsing, review board
// JSON scanning & feedback watermark collection, unified proposals & landing
// requests, extended [planning] project settings, plan validation & snapshot.

#include "core/planning_ops_index.h"

#include <filesystem>
#include <fstream>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "core/project.h"
#include "core/project_editor_lock.h"
#include "core/project_plan.h"
#include "core/project_plan_agent.h"
#include "nlohmann/json.hpp"
#include "unique_temp_path.h"

namespace yaze::core {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

class ScopedDir {
 public:
  explicit ScopedDir(fs::path path) : path_(std::move(path)) {
    fs::create_directories(path_);
  }
  ~ScopedDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

void WriteFile(const fs::path& path, const std::string& content) {
  if (path.has_parent_path()) {
    fs::create_directories(path.parent_path());
  }
  std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
}

const std::string kShaA(64, 'a');
const std::string kShaB(64, 'b');

TEST(PlanningOpsIndexTest, ParsesStandardAndCompactMarkdownQueueTables) {
  constexpr char kQueueMd[] = R"md(
# Project Work Queue

## Primary Work
| # | Work | Source | Decision | Owner | Status |
|---|---|---|---|---|---|
| 1 | Inspect room:0x0C and map:0x4B cliffs ($4B, $0D9); ignore $7EF3C5 & $00:E772 | `specs/cliffs.md` | dec-1 | Alice | READY preview verified |
| 2 | Wire area:D1 switches \| doors | same | dec-2 | Bob | IN_PROGRESS working on switches |
| 3 | Fix bridge seam in $1E | `specs/seam.md` | dec-3 | — | BLOCKED waiting on art |
| 4 | Refactor menu table | `specs/menu.md` | dec-4 | Carol | HELD until release |
| 5 | Clean old logs | `specs/logs.md` | dec-5 | Dave | DONE landed 1234567 |
| 6 | Investigate cave entrance | `specs/cave.md` | dec-6 | — | QUEUED |
| 7 | Exploratory notes | `specs/notes.md` | dec-7 | Eve | custom-experimental-tag |

## Compact Table
| ID | Priority | Scope | Owner | Status |
|---|---|---|---|---|
| Q101 | P0 | Audit map:0x22 edges | Frank | open |
)md";

  const auto items = ParsePlanningQueueMarkdown(kQueueMd);
  ASSERT_EQ(items.size(), 8u);

  EXPECT_EQ(items[0].id, "1");
  EXPECT_EQ(items[0].owner, "Alice");
  EXPECT_EQ(items[0].normalized_status, "ready");
  EXPECT_EQ(items[0].source, "`specs/cliffs.md`");
  EXPECT_EQ(items[0].decision, "dec-1");
  EXPECT_THAT(items[0].targets,
              ElementsAre("room:0x0C", "map:0x4B", "$4B", "$0D9"));
  EXPECT_GT(items[0].line_number, 0);

  EXPECT_EQ(items[1].id, "2");
  EXPECT_EQ(items[1].title, "Wire area:D1 switches | doors");
  EXPECT_EQ(items[1].normalized_status, "in_progress");
  EXPECT_THAT(items[1].targets, ElementsAre("area:D1"));

  EXPECT_EQ(items[2].normalized_status, "blocked");
  EXPECT_THAT(items[2].targets, ElementsAre("$1E"));

  EXPECT_EQ(items[3].normalized_status, "held");
  EXPECT_EQ(items[4].normalized_status, "done");
  EXPECT_EQ(items[5].normalized_status, "open");
  EXPECT_EQ(items[6].normalized_status, "other");

  EXPECT_EQ(items[7].id, "Q101");
  EXPECT_EQ(items[7].priority, "P0");
  EXPECT_EQ(items[7].title, "Audit map:0x22 edges");
  EXPECT_EQ(items[7].owner, "Frank");
  EXPECT_EQ(items[7].normalized_status, "open");
  EXPECT_THAT(items[7].targets, ElementsAre("map:0x22"));
}

TEST(PlanningOpsIndexTest, ParsesActiveLocksMarkdownAndJsonAndEditorLock) {
  constexpr char kLocksMd[] = R"md(
# Active Locks & Host Anchors

## Pinned Anchors
- **Base ROM:** Do not modify shared build image directly.

## Active Locks — DO NOT EDIT CONCURRENTLY
- **Swarm Finale (`lane-1`):**
  - Live project: `bundle/project.yaze`
  - Locked paths: `src/menu/*`
- **UI Overhaul:** `gui/panels/*`

## Active Parallel Waves (Zero Overlap with Locks Above)
- **Wave A:** `tools/audit/*`

## Host Build & Heavy-Lock Rules
- **Build Host:** Offload heavy C++ builds to remote host.
)md";

  const auto locks = ParsePlanningLocksMarkdown(kLocksMd);
  ASSERT_EQ(locks.size(), 5u);

  EXPECT_EQ(locks[0].section, "Pinned Anchors");
  EXPECT_EQ(locks[0].owner, "Base ROM");
  EXPECT_FALSE(locks[0].is_blocking);

  EXPECT_EQ(locks[1].section, "Active Locks — DO NOT EDIT CONCURRENTLY");
  EXPECT_EQ(locks[1].owner, "Swarm Finale (`lane-1`)");
  EXPECT_TRUE(locks[1].is_blocking);
  EXPECT_THAT(locks[1].summary,
              HasSubstr("Live project: `bundle/project.yaze`"));
  EXPECT_THAT(locks[1].summary, HasSubstr("Locked paths: `src/menu/*`"));

  EXPECT_EQ(locks[2].owner, "UI Overhaul");
  EXPECT_EQ(locks[2].summary, "`gui/panels/*`");
  EXPECT_TRUE(locks[2].is_blocking);

  EXPECT_EQ(locks[3].section,
            "Active Parallel Waves (Zero Overlap with Locks Above)");
  EXPECT_FALSE(locks[3].is_blocking);

  EXPECT_EQ(locks[4].section, "Host Build & Heavy-Lock Rules");
  EXPECT_FALSE(locks[4].is_blocking);

  const auto json_locks = ParsePlanningLocksJson(R"({
    "locks": [
      {"section": "ROM", "owner": "editor", "summary": "rom.sfc", "is_blocking": true}
    ]
  })");
  ASSERT_EQ(json_locks.size(), 1u);
  EXPECT_EQ(json_locks[0].owner, "editor");
  EXPECT_TRUE(json_locks[0].is_blocking);

  // Inspect a project .rom-editor.lock file.
  ScopedDir dir(test::UniqueTempPath("planning_ops_editor_lock"));
  const fs::path lock_file = dir.path() / ".rom-editor.lock";
  EXPECT_FALSE(InspectEditorLockFile(lock_file).exists);

  EditorLockRecord record;
  record.owner = "tester";
  record.pid = 0;  // pid <= 0 counts as live across all platforms.
  record.since = "2026-11-18T12:34:00Z";
  WriteFile(lock_file, SerializeEditorLock(record));

  const EditorLockStatus inspected = InspectEditorLockFile(lock_file);
  EXPECT_TRUE(inspected.exists);
  EXPECT_TRUE(inspected.parse_ok);
  EXPECT_TRUE(inspected.is_live);
  EXPECT_EQ(inspected.owner, "tester");
  EXPECT_THAT(inspected.description, HasSubstr("tester"));
}

TEST(PlanningOpsIndexTest,
     ScansReviewBoardsV1AndV2AndCollectsFeedbackWithWatermark) {
  ScopedDir dir(test::UniqueTempPath("planning_ops_review_boards"));
  const fs::path boards_dir = dir.path() / "review_boards";

  // 1. V1 board with no feedback -> waiting_on_user = true.
  const json v1_board = {
      {"schema", "yaze.review_board.v1"},
      {"id", "board-v1"},
      {"title", "Harbor pier layout"},
      {"author", "worker-a"},
      {"group", "harbor"},
      {"status", "current"},
      {"created_at", "2026-11-17T08:00:00Z"},
      {"subject", {{"kind", "map"}, {"id", "$4B"}, {"label", "Harbor"}}},
      {"media", {{{"path", "1.png"}, {"sha256", kShaA}, {"kind", "image"}}}},
  };
  WriteFile(boards_dir / "board-v1" / "board.json", v1_board.dump(2));

  // 2. V2 board with required question answered -> waiting_on_user = false.
  const json v2_done = {
      {"schema", "yaze.review_board.v2"},
      {"id", "board-v2-done"},
      {"title", "Cliff trim style"},
      {"ask", "Pick option A or B"},
      {"priority", "high"},
      {"author", "worker-b"},
      {"group", "cliffs"},
      {"status", "current"},
      {"created_at", "2026-11-18T09:00:00Z"},
      {"subject", {{"kind", "map"}, {"id", "$8C"}}},
      {"questions",
       {{{"id", "style"},
         {"prompt", "Which style?"},
         {"kind", "single"},
         {"required", true},
         {"options", {{{"id", "opt_a"}, {"label", "Option A"}}}}}}},
      {"media",
       {{{"path", "a.png"}, {"sha256", kShaA}, {"kind", "image"}},
        {{"path", "b.png"}, {"sha256", kShaB}, {"kind", "image"}}}},
  };
  WriteFile(boards_dir / "board-v2-done" / "board.json", v2_done.dump(2));
  const json v2_done_fb = {
      {"schema", "yaze.review_board_feedback.v2"},
      {"id", "board-v2-done"},
      {"status", "looks_good"},
      {"answers", {{"style", {{"value", "opt_a"}}}}},
      {"history",
       {{{"at", "2026-11-18T10:00:00Z"},
         {"decision", "comment"},
         {"comment", "Comparing shadows"},
         {"answers", json::object()}},
        {{"at", "2026-11-18T11:30:00Z"},
         {"decision", "looks_good"},
         {"comment", "Go with option A"},
         {"answers", {{"style", {{"value", "opt_a"}}}}}}}},
  };
  WriteFile(boards_dir / "board-v2-done" / "feedback-board-v2-done.json",
            v2_done_fb.dump(2));

  // 3. V2 board with required question still unanswered -> waiting = true.
  const json v2_waiting = {
      {"schema", "yaze.review_board.v2"},
      {"id", "board-v2-wait"},
      {"title", "Bridge width"},
      {"ask", "Confirm 2-tile or 3-tile width"},
      {"priority", "high"},
      {"status", "current"},
      {"created_at", "2026-11-18T12:00:00Z"},
      {"questions",
       {{{"id", "width"},
         {"prompt", "Width?"},
         {"kind", "number"},
         {"required", true}}}},
      {"media", {{{"path", "m.png"}, {"sha256", kShaA}, {"kind", "image"}}}},
  };
  WriteFile(boards_dir / "board-v2-wait" / "board.json", v2_waiting.dump(2));
  const json v2_wait_fb = {
      {"schema", "yaze.review_board_feedback.v1"},
      {"id", "board-v2-wait"},
      {"status", "commented"},
      {"history",
       {{{"at", "2026-11-18T12:15:00Z"},
         {"decision", "comment"},
         {"comment", "Need to measure"}}}},
  };
  WriteFile(boards_dir / "board-v2-wait" / "feedback-board-v2-wait.json",
            v2_wait_fb.dump(2));

  // 4. Superseded board -> waiting_on_user = false.
  const json superseded = {
      {"schema", "yaze.review_board.v1"},
      {"id", "board-old"},
      {"title", "Old revision"},
      {"status", "superseded"},
      {"created_at", "2026-11-15T00:00:00Z"},
      {"media", {{{"path", "old.png"}, {"sha256", kShaA}, {"kind", "image"}}}},
  };
  WriteFile(boards_dir / "board-old" / "board.json", superseded.dump(2));

  const ReviewBoardSummaryScan scan = ScanReviewBoardSummaries(boards_dir);
  EXPECT_TRUE(scan.errors.empty());
  ASSERT_EQ(scan.boards.size(), 4u);
  // Waiting boards come first, newest first.
  EXPECT_EQ(scan.boards[0].id, "board-v2-wait");
  EXPECT_TRUE(scan.boards[0].waiting_on_user);
  EXPECT_EQ(scan.boards[0].question_count, 1);

  EXPECT_EQ(scan.boards[1].id, "board-v1");
  EXPECT_TRUE(scan.boards[1].waiting_on_user);
  EXPECT_EQ(scan.boards[1].subject_kind, "map");
  EXPECT_EQ(scan.boards[1].subject_id, "$4B");

  EXPECT_EQ(scan.boards[2].id, "board-v2-done");
  EXPECT_FALSE(scan.boards[2].waiting_on_user);
  EXPECT_EQ(scan.boards[2].latest_decision, "looks_good");
  EXPECT_EQ(scan.boards[2].media_count, 2);

  EXPECT_EQ(scan.boards[3].id, "board-old");
  EXPECT_FALSE(scan.boards[3].waiting_on_user);
  EXPECT_EQ(scan.boards[3].status, "superseded");

  // Feedback collection: all entries.
  auto all_fb = CollectReviewBoardFeedback(boards_dir);
  ASSERT_TRUE(all_fb.ok()) << all_fb.status();
  ASSERT_EQ(all_fb->records.size(), 2u);
  EXPECT_EQ(all_fb->newest_at, "2026-11-18T12:15:00Z");

  // Feedback collection strictly after 2026-11-18T11:30:00Z.
  auto newer_fb =
      CollectReviewBoardFeedback(boards_dir, "2026-11-18T11:30:00Z");
  ASSERT_TRUE(newer_fb.ok()) << newer_fb.status();
  ASSERT_EQ(newer_fb->records.size(), 1u);
  EXPECT_EQ(newer_fb->records[0].id, "board-v2-wait");
  EXPECT_EQ(newer_fb->records[0].latest_comment, "Need to measure");

  // Watermark round-trip.
  const fs::path watermark_file = dir.path() / "state" / "seen.json";
  auto missing_wm = ReadReviewFeedbackWatermark(watermark_file);
  ASSERT_TRUE(missing_wm.ok());
  EXPECT_TRUE(missing_wm->empty());

  ASSERT_TRUE(
      WriteReviewFeedbackWatermark(watermark_file, newer_fb->newest_at, 1)
          .ok());
  auto saved_wm = ReadReviewFeedbackWatermark(watermark_file);
  ASSERT_TRUE(saved_wm.ok());
  EXPECT_EQ(*saved_wm, "2026-11-18T12:15:00Z");
}

TEST(PlanningOpsIndexTest, FindsStagedCharacterInProposalInbox) {
  ScopedDir temp(test::UniqueTempPath("character-inbox"));
  const auto directory = temp.path() / "proposals";
  WriteFile(
      directory / "keeper" / "proposal.json",
      R"({"schema":"yaze.actor_proposal.v1","id":"keeper","name":"Keeper","domain":"dungeon","target":287,"sprite_id":232,"instance":0,"expected":[[5,21,0,0,0]],"destination":[6,21]})");
  auto inbox = ScanUnifiedProposals(temp.path() / "boards", directory);
  ASSERT_TRUE(inbox.errors.empty());
  ASSERT_EQ(inbox.proposals.size(), 1u);
  EXPECT_EQ(inbox.proposals[0].kind, UnifiedProposalKind::kActor);
  EXPECT_EQ(inbox.proposals[0].title, "Keeper");
}
TEST(PlanningOpsIndexTest, ScansUnifiedProposalsAndParsesLandingRequest) {
  ScopedDir dir(test::UniqueTempPath("planning_ops_unified_proposals"));
  const fs::path boards_dir = dir.path() / "review_boards";
  const fs::path proposals_dir = dir.path() / "proposals";

  // 1. Review board (waiting, 10:00Z).
  WriteFile(
      boards_dir / "rb-1" / "board.json",
      json({{"schema", "yaze.review_board.v2"},
            {"id", "rb-1"},
            {"title", "Village square"},
            {"ask", "Check fountain placement"},
            {"status", "current"},
            {"created_at", "2026-11-18T10:00:00Z"},
            {"media",
             {{{"path", "a.png"}, {"sha256", kShaA}, {"kind", "image"}}}}})
          .dump(2));

  // 2. Live overworld proposal (waiting, 14:00Z -> should sort first!).
  WriteFile(proposals_dir / "ow-seam" / "proposal.json",
            json({{"schema", "yaze.overworld_live_proposal.v1"},
                  {"id", "ow-seam"},
                  {"title", "Repair coast seam"},
                  {"author", "worker-ow"},
                  {"why", "Smooth transition at east edge"},
                  {"map_id", 0x4B},
                  {"created_at", "2026-11-18T14:00:00Z"},
                  {"cells",
                   {{{"x", 4}, {"y", 8}, {"expected", 12}, {"proposed", 15}}}}})
                .dump(2));

  // 3. Landing request (accepted via sibling feedback -> waiting = false).
  const json landing_json = {
      {"schema", "yaze.landing_request.v1"},
      {"id", "land-42"},
      {"queue_row", "Q42"},
      {"title", "Land dungeon door fix"},
      {"why", "Verified across 3 checkpoints"},
      {"candidate_rom", "out/candidate.sfc"},
      {"candidate_sha256", kShaA},
      {"base_sha256", kShaB},
      {"changed", {"room:0x0C", "asm/doors.asm"}},
      {"diff_png", "diff.png"},
      {"rollback_hint", "git revert HEAD"},
      {"author", "builder"},
      {"created_at", "2026-11-18T15:00:00Z"},
  };
  auto parsed_lr = ParseLandingRequest(landing_json.dump());
  ASSERT_TRUE(parsed_lr.ok()) << parsed_lr.status();
  EXPECT_EQ(parsed_lr->queue_row, "Q42");
  EXPECT_THAT(parsed_lr->changed, ElementsAre("room:0x0C", "asm/doors.asm"));

  WriteFile(proposals_dir / "land-42" / "landing_request.json",
            landing_json.dump(2));
  WriteFile(
      proposals_dir / "land-42" / "feedback-land-42.json",
      json({{"id", "land-42"},
            {"status", "accepted"},
            {"history",
             {{{"decision", "accepted"}, {"at", "2026-11-18T15:30:00Z"}}}}})
          .dump(2));

  // 4. Top-level plan agent update (waiting, 12:00Z).
  WriteFile(proposals_dir / "plan-sync-01.json",
            json({{"schema", "yaze.plan.agent_update/1"},
                  {"base_sha256", kShaA},
                  {"agent", "sync-bot"},
                  {"observed_utc", "2026-11-18T12:00:00Z"},
                  {"observations", {{"step:D1", {{"state", "VERIFIED"}}}}}})
                .dump(2));

  const UnifiedProposalScan unified =
      ScanUnifiedProposals(boards_dir, proposals_dir);
  EXPECT_TRUE(unified.errors.empty());
  ASSERT_EQ(unified.proposals.size(), 4u);

  // Waiting items first, newest first: ow-seam (14:00Z), plan-sync-01 (12:00Z),
  // rb-1 (10:00Z); then non-waiting land-42 (15:00Z).
  EXPECT_EQ(unified.proposals[0].id, "ow-seam");
  EXPECT_EQ(unified.proposals[0].kind, UnifiedProposalKind::kLiveOverworld);
  EXPECT_TRUE(unified.proposals[0].waiting_on_user);
  EXPECT_EQ(unified.proposals[0].target, "map:0x4B");

  EXPECT_EQ(unified.proposals[1].id, "plan-sync-01");
  EXPECT_EQ(unified.proposals[1].kind, UnifiedProposalKind::kPlanAgentUpdate);
  EXPECT_TRUE(unified.proposals[1].waiting_on_user);

  EXPECT_EQ(unified.proposals[2].id, "rb-1");
  EXPECT_EQ(unified.proposals[2].kind, UnifiedProposalKind::kReviewBoard);
  EXPECT_TRUE(unified.proposals[2].waiting_on_user);

  EXPECT_EQ(unified.proposals[3].id, "land-42");
  EXPECT_EQ(unified.proposals[3].kind, UnifiedProposalKind::kLandingRequest);
  EXPECT_FALSE(unified.proposals[3].waiting_on_user);
  EXPECT_EQ(unified.proposals[3].status, "accepted");

  // Reject malformed landing request.
  EXPECT_FALSE(
      ParseLandingRequest(R"({"schema":"yaze.landing_request.v1","id":"x"})")
          .ok());
}

TEST(PlanningOpsIndexTest,
     ProjectPlanningSettingsRoundTripAndWorkspaceFallbacks) {
  ScopedDir dir(test::UniqueTempPath("planning_settings_extended"));
  const fs::path proj_file = dir.path() / "Sample.yaze";

  // Case 1: Workspace fallbacks when review_boards_dir / proposals_dir omitted.
  WriteFile(proj_file,
            "[project]\nname=Sample\n\n"
            "[workspace]\n"
            "app_data_folder=workspace/app_data\n"
            "proposal_folder=workspace/proposals\n\n"
            "[planning]\n"
            "file=docs/sample.plan.json\n"
            "queue_file=docs/QUEUE.md\n"
            "locks_file=docs/LOCKS.md\n"
            "checkpoints_file=data/checkpoints.json\n"
            "expectations_file=tests/expectations.json\n");

  project::YazeProject proj;
  ASSERT_TRUE(proj.Open(proj_file.string()).ok());
  EXPECT_FALSE(proj.planning.IsDefault());
  EXPECT_EQ(fs::path(proj.PlanningFilePath()),
            (dir.path() / "docs" / "sample.plan.json").lexically_normal());
  EXPECT_EQ(fs::path(proj.PlanningQueueFilePath()),
            (dir.path() / "docs" / "QUEUE.md").lexically_normal());
  EXPECT_EQ(fs::path(proj.PlanningLocksFilePath()),
            (dir.path() / "docs" / "LOCKS.md").lexically_normal());
  EXPECT_EQ(fs::path(proj.ReviewBoardsDirectoryPath()),
            (dir.path() / "workspace" / "app_data" / "review_boards")
                .lexically_normal());
  EXPECT_EQ(fs::path(proj.ProposalsDirectoryPath()),
            (dir.path() / "workspace" / "proposals").lexically_normal());
  EXPECT_EQ(fs::path(proj.PlanningCheckpointsFilePath()),
            (dir.path() / "data" / "checkpoints.json").lexically_normal());
  EXPECT_EQ(fs::path(proj.PlanningExpectationsFilePath()),
            (dir.path() / "tests" / "expectations.json").lexically_normal());

  // Case 2: Explicit overrides round-trip through Save & Open.
  proj.planning.review_boards_dir = "custom/boards";
  proj.planning.proposals_dir = "custom/proposals";
  ASSERT_TRUE(proj.Save().ok());

  project::YazeProject reopened;
  ASSERT_TRUE(reopened.Open(proj_file.string()).ok());
  EXPECT_EQ(reopened.planning, proj.planning);
  EXPECT_EQ(fs::path(reopened.ReviewBoardsDirectoryPath()),
            (dir.path() / "custom" / "boards").lexically_normal());
  EXPECT_EQ(fs::path(reopened.ProposalsDirectoryPath()),
            (dir.path() / "custom" / "proposals").lexically_normal());
}

TEST(PlanningOpsIndexTest, ValidatesProjectPlanAndLoadsUnifiedSnapshot) {
  ScopedDir dir(test::UniqueTempPath("planning_ops_validate_and_snapshot"));

  // Build a plan with several validation issues.
  auto bad_plan = ProjectPlan::Parse(R"({
    "schema": "yaze.plan/1",
    "title": "Sample Hack",
    "milestones": [{"id": "m1", "title": ""}],
    "route": {
      "steps": [
        {"id": "D1", "title": "First Dungeon", "targets": ["room:0x200", "map:0xC0"]},
        {"id": "S1", "title": ""}
      ],
      "items": [{"id": "bow", "name": "Bow", "step": "missing-step"}]
    },
    "decisions": [
      {"id": "dec1", "title": "Door choice", "status": "open", "targets": ["room:nope"]}
    ],
    "agent_status": {
      "schema": "yaze.plan.agent_status/1",
      "observations": {"step:deleted": {"state": "OLD"}}
    }
  })");
  ASSERT_TRUE(bad_plan.ok()) << bad_plan.status();

  PlanningValidationContext ctx;
  ctx.queue_file = (dir.path() / "missing_queue.md").string();
  const PlanningValidationResult val = ValidateProjectPlan(*bad_plan, ctx);
  EXPECT_FALSE(val.ok());
  EXPECT_EQ(val.error_count, 3);  // room:0x200, map:0xC0, room:nope
  EXPECT_GE(val.warning_count,
            5);  // empty milestone title, empty step title, unknown_step_ref,
                 // orphaned observation, missing_file

  // Now create a complete clean project and load its PlanningOpsSnapshot.
  const fs::path proj_path = dir.path() / "Clean.yaze";
  WriteFile(dir.path() / "plan.json", R"({
    "schema": "yaze.plan/1",
    "title": "Clean Project",
    "goal": {"title": "Ship v1", "due": "2026-12-25"},
    "milestones": [{"id": "m1", "title": "Alpha", "status": "active"}],
    "route": {"steps": [{"id": "D1", "title": "Intro", "targets": ["room:0x0C", "map:0x10"]}]}
  })");
  WriteFile(dir.path() / "QUEUE.md",
            "| # | Work | Owner | Status |\n|---|---|---|---|\n"
            "| 1 | Polish map:0x10 | Alice | READY |\n");
  WriteFile(dir.path() / "LOCKS.md",
            "## Active Locks\n- **Alice:** `map:0x10`\n");
  WriteFile(dir.path() / "checkpoints.json",
            R"({"checkpoints":[{"id":"c1"},{"id":"c2"}]})");
  WriteFile(dir.path() / "expectations.json",
            R"({"rules":[{"id":"r1"}],"gates":[{"id":"g1"},{"id":"g2"}]})");
  WriteFile(
      dir.path() / "boards" / "b1" / "board.json",
      json({{"schema", "yaze.review_board.v2"},
            {"id", "b1"},
            {"title", "Intro mockup"},
            {"status", "current"},
            {"media",
             {{{"path", "x.png"}, {"sha256", kShaA}, {"kind", "image"}}}}})
          .dump(2));
  WriteFile(proj_path,
            "[project]\nname=Clean\n\n"
            "[planning]\n"
            "file=plan.json\n"
            "queue_file=QUEUE.md\n"
            "locks_file=LOCKS.md\n"
            "review_boards_dir=boards\n"
            "proposals_dir=proposals\n"
            "checkpoints_file=checkpoints.json\n"
            "expectations_file=expectations.json\n");

  project::YazeProject proj;
  ASSERT_TRUE(proj.Open(proj_path.string()).ok());
  auto snap = LoadPlanningOpsSnapshot(proj);
  ASSERT_TRUE(snap.ok()) << snap.status();
  EXPECT_TRUE(snap->has_plan);
  EXPECT_TRUE(snap->validation.ok());
  EXPECT_EQ(snap->validation.warning_count, 0);
  EXPECT_EQ(snap->queue_items.size(), 1u);
  EXPECT_EQ(snap->locks.size(), 1u);
  EXPECT_EQ(snap->review_boards.size(), 1u);
  EXPECT_EQ(snap->proposals.size(), 1u);
  EXPECT_EQ(snap->checkpoints_count, 2);
  EXPECT_EQ(snap->expectations_count, 3);
}

}  // namespace
}  // namespace yaze::core
