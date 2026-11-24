// CLI tests for plan-status, plan-queue, plan-decisions, plan-route,
// plan-validate, review-list, review-show, review-collect, proposal-list,
// and proposal-offer.

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "cli/handlers/rom/project_plan_commands.h"
#include "cli/handlers/rom/review_proposal_commands.h"
#include "cli/service/command_registry.h"
#include "core/planning_ops_index.h"
#include "core/proposal_merge_decision.h"
#include "core/proposal_queue.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "unique_temp_path.h"

namespace yaze::cli {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using ::testing::Contains;
using ::testing::HasSubstr;

void WriteFile(const fs::path& path, const std::string& content) {
  if (path.has_parent_path()) {
    fs::create_directories(path.parent_path());
  }
  std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
}

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

const std::string kShaA(64, 'a');
const std::string kShaB(64, 'b');

class PlanningReviewCommandsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = test::UniqueTempPath("planning_review_cli");
    fs::create_directories(dir_);

    plan_path_ = dir_ / "sample.plan.json";
    queue_path_ = dir_ / "QUEUE.md";
    locks_path_ = dir_ / "LOCKS.md";
    boards_dir_ = dir_ / "boards";
    proposals_dir_ = dir_ / "proposals";
    project_path_ = dir_ / "Sample.yaze";

    WriteFile(plan_path_, R"({
      "schema": "yaze.plan/1",
      "title": "Sample Adventure",
      "goal": {"title": "Complete vertical slice", "due": "2026-12-25"},
      "milestones": [
        {"id": "m1", "title": "Milestone One", "status": "active",
         "start": "2026-11-01", "end": "2026-11-30"}
      ],
      "route": {
        "steps": [
          {"id": "intro", "title": "Village Opening", "group": "Act 1",
           "kind": "story", "targets": ["map:0x10"]},
          {"id": "D1", "code": "D1", "title": "First Dungeon", "group": "Act 1",
           "kind": "dungeon", "targets": ["room:0x0C", "area:D1"]},
          {"id": "D2", "code": "D2", "title": "Second Dungeon", "group": "Act 2",
           "kind": "dungeon", "targets": ["room:0x20"]}
        ],
        "items": [
          {"id": "bow", "name": "Bow", "step": "D1", "category": "gear",
           "required": true, "status": "implemented"}
        ]
      },
      "decisions": [
        {"id": "dec-low", "title": "Optional palette", "status": "open", "priority": 3},
        {"id": "dec-done", "title": "Starting sword", "status": "decided", "answer": "Keep"},
        {"id": "dec-hi", "title": "Boss key lock", "status": "open", "priority": 1},
        {"id": "dec-drop", "title": "Cut minigame", "status": "dropped"}
      ],
      "agent_status": {
        "schema": "yaze.plan.agent_status/1",
        "observations": {
          "step:D1": {"state": "VERIFIED", "summary": "Boss door tested"}
        }
      }
    })");

    WriteFile(queue_path_, R"md(
| # | Work | Source | Decision | Owner | Status |
|---|---|---|---|---|---|
| 10 | Polish map:0x10 village | `specs/a.md` | dec-hi | Alice | READY |
| 11 | Wire room:0x0C gate | `specs/b.md` | dec-hi | Bob | IN_PROGRESS |
| 12 | Investigate $20 seam | `specs/c.md` | dec-low | Alice | BLOCKED |
| 13 | Cleanup docs | `specs/d.md` | dec-done | Carol | DONE |
)md");

    WriteFile(locks_path_, R"md(
## Active Locks
- **Alice:** `map:0x10`
## Pinned Anchors
- **Base ROM:** Do not touch
)md");

    WriteFile(dir_ / "checkpoints.json",
              R"({"checkpoints":[{"id":"start"},{"id":"d1"}]})");
    WriteFile(dir_ / "expectations.json",
              R"({"rules":[{"id":"r1"}],"gates":[{"id":"g1"}]})");

    WriteFile(
        boards_dir_ / "rb-wait" / "board.json",
        json({{"schema", "yaze.review_board.v2"},
              {"id", "rb-wait"},
              {"title", "Village well placement"},
              {"ask", "Choose center or north"},
              {"priority", "high"},
              {"author", "worker-1"},
              {"group", "village"},
              {"status", "current"},
              {"created_at", "2026-11-18T11:00:00Z"},
              {"subject",
               {{"kind", "map"}, {"id", "$10"}, {"label", "Village"}}},
              {"questions",
               {{{"id", "pos"},
                 {"prompt", "Position?"},
                 {"kind", "single"},
                 {"required", true},
                 {"options",
                  {{{"id", "center"}, {"label", "Center"}},
                   {{"id", "north"}, {"label", "North"}}}}}}},
              {"media",
               {{{"path", "shot.png"}, {"sha256", kShaA}, {"kind", "image"}}}}})
            .dump(2));

    WriteFile(
        boards_dir_ / "rb-done" / "board.json",
        json({{"schema", "yaze.review_board.v1"},
              {"id", "rb-done"},
              {"title", "Dungeon entrance"},
              {"author", "worker-2"},
              {"status", "current"},
              {"created_at", "2026-11-17T09:00:00Z"},
              {"media",
               {{{"path", "ent.png"}, {"sha256", kShaB}, {"kind", "image"}}}}})
            .dump(2));
    WriteFile(boards_dir_ / "rb-done" / "feedback-rb-done.json",
              json({{"schema", "yaze.review_board_feedback.v2"},
                    {"id", "rb-done"},
                    {"status", "looks_good"},
                    {"answers", json::object()},
                    {"history",
                     {{{"at", "2026-11-18T09:30:00Z"},
                       {"decision", "looks_good"},
                       {"comment", "Approved for merge"}}}}})
                  .dump(2));

    WriteFile(proposals_dir_ / "ow-1" / "proposal.json",
              json({{"schema", "yaze.overworld_live_proposal.v1"},
                    {"id", "ow-1"},
                    {"title", "Village tree trim"},
                    {"author", "worker-3"},
                    {"why", "Align canopy with roof"},
                    {"map_id", 0x10},
                    {"created_at", "2026-11-18T13:00:00Z"},
                    {"cells",
                     {{{"x", 2}, {"y", 3}, {"expected", 5}, {"proposed", 8}}}}})
                  .dump(2));

    WriteFile(project_path_,
              "[project]\nname=Sample\n\n"
              "[planning]\n"
              "file=sample.plan.json\n"
              "queue_file=QUEUE.md\n"
              "locks_file=LOCKS.md\n"
              "review_boards_dir=boards\n"
              "proposals_dir=proposals\n"
              "checkpoints_file=checkpoints.json\n"
              "expectations_file=expectations.json\n");
  }

  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  fs::path dir_;
  fs::path plan_path_;
  fs::path queue_path_;
  fs::path locks_path_;
  fs::path boards_dir_;
  fs::path proposals_dir_;
  fs::path project_path_;
};

TEST_F(PlanningReviewCommandsTest,
       PlanStatusReportsSnapshotFromProjectAndStandalonePlan) {
  handlers::PlanStatusCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--project=" + project_path_.string(), "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const json doc = json::parse(out);
  EXPECT_TRUE(doc.at("has_plan").get<bool>());
  EXPECT_EQ(doc.at("title"), "Sample Adventure");
  EXPECT_EQ(doc.at("goal").at("title"), "Complete vertical slice");
  EXPECT_EQ(doc.at("active_milestone").at("id"), "m1");
  EXPECT_EQ(doc.at("counts").at("steps"), 3);
  EXPECT_EQ(doc.at("counts").at("decisions_open"), 2);
  EXPECT_EQ(doc.at("counts").at("queue_total"), 4);
  EXPECT_EQ(doc.at("counts").at("locks_blocking"), 1);
  EXPECT_EQ(doc.at("counts").at("review_boards_total"), 2);
  EXPECT_EQ(doc.at("counts").at("review_boards_waiting"), 1);
  EXPECT_EQ(doc.at("counts").at("proposals_total"), 3);
  EXPECT_EQ(doc.at("counts").at("proposals_waiting"), 2);
  EXPECT_EQ(doc.at("counts").at("checkpoints"), 2);
  EXPECT_EQ(doc.at("counts").at("expectations"), 2);
  EXPECT_TRUE(doc.at("validation").at("ok").get<bool>());

  // Standalone --plan mode (text output).
  out.clear();
  ASSERT_TRUE(handler
                  .Run({"--plan=" + plan_path_.string(), "--format=text"},
                       nullptr, &out)
                  .ok())
      << out;
  EXPECT_THAT(out, HasSubstr("Sample Adventure"));
}

TEST_F(PlanningReviewCommandsTest, PlanQueueFiltersByStatusOwnerAndLimit) {
  handlers::PlanQueueCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--project=" + project_path_.string(), "--owner=alice",
                        "--limit=1", "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const json doc = json::parse(out);
  EXPECT_EQ(doc.at("total_count"), 4);
  EXPECT_EQ(doc.at("matched_count"), 2);
  EXPECT_EQ(doc.at("returned_count"), 1);
  ASSERT_EQ(doc.at("items").size(), 1u);
  EXPECT_EQ(doc.at("items")[0].at("id"), "10");

  out.clear();
  ASSERT_TRUE(handler
                  .Run({"--queue=" + queue_path_.string(), "--status=blocked",
                        "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const json blocked = json::parse(out);
  ASSERT_EQ(blocked.at("items").size(), 1u);
  EXPECT_EQ(blocked.at("items")[0].at("id"), "12");
}

TEST_F(PlanningReviewCommandsTest, PlanDecisionsFiltersAndSortsOpenByPriority) {
  handlers::PlanDecisionsCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--plan=" + plan_path_.string(), "--status=open",
                        "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const json doc = json::parse(out);
  EXPECT_EQ(doc.at("total_count"), 4);
  EXPECT_EQ(doc.at("returned_count"), 2);
  ASSERT_EQ(doc.at("decisions").size(), 2u);
  EXPECT_EQ(doc.at("decisions")[0].at("id"), "dec-hi");
  EXPECT_EQ(doc.at("decisions")[1].at("id"), "dec-low");

  EXPECT_FALSE(handler
                   .Run({"--plan=" + plan_path_.string(), "--status=bogus"},
                        nullptr, &out)
                   .ok());
}

TEST_F(PlanningReviewCommandsTest,
       PlanRouteFiltersByGroupKindAndAttachesAgentStatus) {
  handlers::PlanRouteCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--project=" + project_path_.string(), "--group=act 1",
                        "--kind=dungeon", "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const json doc = json::parse(out);
  EXPECT_EQ(doc.at("total_steps"), 3);
  EXPECT_EQ(doc.at("returned_steps"), 1);
  ASSERT_EQ(doc.at("steps").size(), 1u);
  const auto& step = doc.at("steps")[0];
  EXPECT_EQ(step.at("id"), "D1");
  ASSERT_EQ(step.at("items").size(), 1u);
  EXPECT_EQ(step.at("items")[0].at("id"), "bow");
  ASSERT_TRUE(step.at("agent_status").is_object());
  EXPECT_EQ(step.at("agent_status").at("state"), "VERIFIED");
}

TEST_F(PlanningReviewCommandsTest,
       PlanValidatePassesCleanAndFailsErrorsAndStrictWarnings) {
  handlers::PlanValidateCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--project=" + project_path_.string(), "--strict",
                        "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  json doc = json::parse(out);
  EXPECT_TRUE(doc.at("ok").get<bool>());
  EXPECT_EQ(doc.at("error_count"), 0);
  EXPECT_EQ(doc.at("warning_count"), 0);

  // Plan with a warning only (empty step title): passes normally, fails --strict.
  const fs::path warn_plan = dir_ / "warn.plan.json";
  WriteFile(warn_plan, R"({
    "schema": "yaze.plan/1",
    "title": "Warn",
    "route": {"steps": [{"id": "s1", "title": ""}]}
  })");
  out.clear();
  ASSERT_TRUE(
      handler
          .Run({"--plan=" + warn_plan.string(), "--format=json"}, nullptr, &out)
          .ok());
  out.clear();
  EXPECT_FALSE(
      handler
          .Run({"--plan=" + warn_plan.string(), "--strict", "--format=json"},
               nullptr, &out)
          .ok());
  doc = json::parse(out);
  EXPECT_FALSE(doc.at("ok").get<bool>());
  EXPECT_EQ(doc.at("warning_count"), 1);
}

TEST_F(PlanningReviewCommandsTest,
       ReviewListAndShowReturnSummariesAndFullDetail) {
  handlers::ReviewListCommandHandler list_handler;
  std::string out;
  ASSERT_TRUE(list_handler
                  .Run({"--project=" + project_path_.string(),
                        "--status=waiting", "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const json list_doc = json::parse(out);
  EXPECT_EQ(list_doc.at("total_count"), 2);
  EXPECT_EQ(list_doc.at("waiting_count"), 1);
  ASSERT_EQ(list_doc.at("boards").size(), 1u);
  EXPECT_EQ(list_doc.at("boards")[0].at("id"), "rb-wait");

  handlers::ReviewShowCommandHandler show_handler;
  out.clear();
  ASSERT_TRUE(show_handler
                  .Run({"--dir=" + boards_dir_.string(), "--id=rb-wait",
                        "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const json show_doc = json::parse(out);
  EXPECT_EQ(show_doc.at("id"), "rb-wait");
  EXPECT_EQ(show_doc.at("schema"), "yaze.review_board.v2");
  EXPECT_TRUE(show_doc.at("waiting_on_user").get<bool>());
  ASSERT_EQ(show_doc.at("questions").size(), 1u);
  EXPECT_EQ(show_doc.at("questions")[0].at("id"), "pos");
}

TEST_F(PlanningReviewCommandsTest,
       ReviewCollectFiltersBySinceAndAdvancesWatermark) {
  handlers::ReviewCollectCommandHandler handler;
  const fs::path state_file = dir_ / "seen.json";
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--project=" + project_path_.string(),
                        "--state-file=" + state_file.string(), "--mark-seen",
                        "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  json doc = json::parse(out);
  EXPECT_EQ(doc.at("count"), 1);
  EXPECT_EQ(doc.at("newest_at"), "2026-11-18T09:30:00Z");
  EXPECT_TRUE(doc.at("marked_seen").get<bool>());
  ASSERT_EQ(doc.at("records").size(), 1u);
  EXPECT_EQ(doc.at("records")[0].at("id"), "rb-done");
  EXPECT_EQ(doc.at("records")[0].at("decision"), "looks_good");

  // Re-running with the saved watermark should now yield 0 new records.
  out.clear();
  ASSERT_TRUE(handler
                  .Run({"--dir=" + boards_dir_.string(),
                        "--state-file=" + state_file.string(), "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  doc = json::parse(out);
  EXPECT_EQ(doc.at("count"), 0);
}

TEST_F(PlanningReviewCommandsTest,
       ProposalListUnifiesBoardsAndPacketsWithWaitingFilter) {
  handlers::ProposalListCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--project=" + project_path_.string(), "--waiting-only",
                        "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const json doc = json::parse(out);
  EXPECT_EQ(doc.at("total_count"), 3);
  EXPECT_EQ(doc.at("waiting_count"), 2);
  ASSERT_EQ(doc.at("proposals").size(), 2u);
  // ow-1 (13:00Z) sorts before rb-wait (11:00Z).
  EXPECT_EQ(doc.at("proposals")[0].at("id"), "ow-1");
  EXPECT_EQ(doc.at("proposals")[0].at("kind"), "live_overworld");
  EXPECT_EQ(doc.at("proposals")[1].at("id"), "rb-wait");
  EXPECT_EQ(doc.at("proposals")[1].at("kind"), "review_board");
}

TEST_F(PlanningReviewCommandsTest,
       ProposalOfferValidatesAndStagesAtomicallyAllThreeSchemas) {
  handlers::ProposalOfferCommandHandler handler;
  const fs::path staging_dir = dir_ / "staged_proposals";

  // 1. Live overworld proposal with an attachment PNG.
  const fs::path src_ow_dir = dir_ / "incoming_ow";
  const std::string fake_png = "PNG_BYTES";
  const std::string png_sha = core::ComputeSourceArtifactSha256(fake_png);
  WriteFile(src_ow_dir / "preview.png", fake_png);
  const fs::path ow_packet = src_ow_dir / "draft.json";
  WriteFile(
      ow_packet,
      json({{"schema", "yaze.overworld_live_proposal.v1"},
            {"id", "ow-stage-1"},
            {"title", "Stage test"},
            {"map_id", 0x10},
            {"cells", {{{"x", 1}, {"y", 2}, {"expected", 3}, {"proposed", 4}}}},
            {"attachments", {{{"path", "preview.png"}, {"sha256", png_sha}}}}})
          .dump(2));

  std::string out;
  ASSERT_TRUE(handler
                  .Run({"--packet=" + ow_packet.string(),
                        "--proposals-dir=" + staging_dir.string(),
                        "--stage-only", "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  json doc = json::parse(out);
  EXPECT_EQ(doc.at("kind"), "live_overworld");
  EXPECT_TRUE(doc.at("staged").get<bool>());
  EXPECT_FALSE(doc.at("live_offered").get<bool>());
  EXPECT_TRUE(
      fs::is_regular_file(staging_dir / "ow-stage-1" / "proposal.json"));
  EXPECT_EQ(ReadFile(staging_dir / "ow-stage-1" / "preview.png"), fake_png);

  // 2. Landing request staged via --project.
  const fs::path lr_packet = dir_ / "incoming_lr.json";
  WriteFile(lr_packet, json({{"schema", "yaze.landing_request.v1"},
                             {"id", "land-99"},
                             {"queue_row", "Q99"},
                             {"title", "Land fix"}})
                           .dump(2));
  out.clear();
  ASSERT_TRUE(handler
                  .Run({"--packet=" + lr_packet.string(),
                        "--project=" + project_path_.string(), "--stage-only",
                        "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  doc = json::parse(out);
  EXPECT_EQ(doc.at("kind"), "landing_request");
  EXPECT_TRUE(
      fs::is_regular_file(proposals_dir_ / "land-99" / "landing_request.json"));

  // 3. Plan agent update staged into proposals_dir.
  const fs::path upd_packet = dir_ / "sync-step.json";
  WriteFile(upd_packet,
            json({{"schema", "yaze.plan.agent_update/1"},
                  {"base_sha256", kShaA},
                  {"agent", "tester"},
                  {"observations", {{"step:D1", {{"state", "READY"}}}}}})
                .dump(2));
  out.clear();
  ASSERT_TRUE(handler
                  .Run({"--packet=" + upd_packet.string(),
                        "--proposals-dir=" + staging_dir.string(),
                        "--stage-only", "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  doc = json::parse(out);
  EXPECT_EQ(doc.at("kind"), "plan_agent_update");
  EXPECT_TRUE(
      fs::is_regular_file(staging_dir / "sync-step" / "plan_update.json"));

  // 4. Reject unknown schema.
  const fs::path bad_packet = dir_ / "bad.json";
  WriteFile(bad_packet, R"({"schema":"unknown.v1","id":"x"})");
  EXPECT_FALSE(
      handler
          .Run({"--packet=" + bad_packet.string(),
                "--proposals-dir=" + staging_dir.string(), "--stage-only"},
               nullptr, &out)
          .ok());
}

TEST_F(PlanningReviewCommandsTest, QueueOfferPersistsWithoutAnEditor) {
  handlers::ProposalOfferCommandHandler offer;
  const fs::path packet = proposals_dir_ / "ow-1" / "proposal.json";
  const std::string original = ReadFile(packet);
  const std::vector<std::string> args{"--project=" + project_path_.string(),
                                      "--queue", "--packet=" + packet.string(),
                                      "--branch=swarm/tree-trim",
                                      "--format=json"};
  std::string out;
  for (int retry = 0; retry < 2; ++retry) {
    out.clear();
    const auto status = offer.Run(args, nullptr, &out);
    ASSERT_TRUE(status.ok()) << status;
    const json receipt = json::parse(out);
    EXPECT_TRUE(receipt.at("queued"));
    EXPECT_FALSE(receipt.at("live_offered"));
    EXPECT_EQ(receipt.at("id"), "ow-1");
    EXPECT_EQ(receipt.at("revision"), 1);
  }
  EXPECT_EQ(ReadFile(packet), original);

  handlers::ProposalListCommandHandler list;
  out.clear();
  ASSERT_TRUE(
      list.Run({"--dir=" + proposals_dir_.string(), "--queue", "--format=json"},
               nullptr, &out)
          .ok())
      << out;
  const auto inbox = json::parse(out);
  ASSERT_EQ(inbox.at("proposals").size(), 1u);
  EXPECT_EQ(inbox.at("waiting_count"), 1);
  EXPECT_EQ(inbox.at("proposals")[0].at("branch"), "swarm/tree-trim");
  EXPECT_EQ(inbox.at("proposals")[0].at("status"), "queued");

  EXPECT_TRUE(inbox.at("proposals")[0].at("merge_decision").is_null());
  const auto reviewed = core::SetProposalQueueState(
      proposals_dir_, "overworld", "ow-1", core::ProposalQueueState::kInReview);
  ASSERT_TRUE(reviewed.ok());
  for (const bool approve : {true, false}) {
    ASSERT_TRUE(
        core::SetProposalMergeApproval(proposals_dir_, *reviewed, approve)
            .ok());
    out.clear();
    ASSERT_TRUE(list.Run({"--dir=" + proposals_dir_.string(), "--queue",
                          "--format=json"},
                         nullptr, &out)
                    .ok());
    const auto entry = json::parse(out).at("proposals").at(0);
    EXPECT_EQ(entry.at("status"), "in_review");
    const auto& decision = entry.at("merge_decision");
    EXPECT_EQ(decision.at("status"),
              approve ? "approved_for_merge" : "withdrawn");
    EXPECT_EQ(decision.at("revision"), reviewed->revision);
    EXPECT_EQ(decision.at("sha256"), reviewed->revision_sha256);
    EXPECT_FALSE(decision.at("decided_at").get<std::string>().empty());
  }

  auto live_args = args;
  live_args.push_back("--port=8080");
  EXPECT_FALSE(offer.Run(live_args, nullptr, &out).ok());
}

TEST_F(PlanningReviewCommandsTest, QueuePrivateRomRequiresBothSidesOfTheDiff) {
  handlers::ProposalOfferCommandHandler offer;
  const fs::path base = dir_ / "base.sfc";
  const fs::path candidate = dir_ / "candidate.sfc";
  std::string bytes(0x10000, '\0');
  WriteFile(base, bytes);
  bytes[0x8080] = 0x15;
  WriteFile(candidate, bytes);

  std::vector<std::string> args{
      "--project=" + project_path_.string(), "--queue",
      "--private-rom=" + candidate.string(), "--id=mines-test",
      "--title=Goron Mines draft",           "--format=json"};
  std::string out;
  EXPECT_FALSE(offer.Run(args, nullptr, &out).ok());
  out.clear();
  args.push_back("--base-rom=" + base.string());
  const auto status = offer.Run(args, nullptr, &out);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(json::parse(out).at("kind"), "private_rom");
  EXPECT_EQ(ReadFile(candidate), bytes);
}

TEST_F(PlanningReviewCommandsTest,
       ProposalStateCommandMarksLandedAndPersistsCommit) {
  const fs::path packet = dir_ / "overlay_landed.json";
  WriteFile(packet, json{{"format", "yaze-dungeon-proposal-overlay"},
                         {"version", 1},
                         {"id", "room-36-fix"},
                         {"title", "Room 36 Layout"},
                         {"rooms", {"$036"}},
                         {"layers", json::array()}}
                        .dump());
  const std::string meta = json{{"review_board_id", "rb-36"}}.dump();

  handlers::ProposalOfferCommandHandler offer;
  std::string out;
  ASSERT_TRUE(offer
                  .Run({"--project=" + project_path_.string(), "--queue",
                        "--packet=" + packet.string(), "--copy-packet",
                        "--meta-json=" + meta, "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const auto offered_json = json::parse(out);
  const std::string rev_sha = offered_json.at("sha256").get<std::string>();

  handlers::ProposalStateCommandHandler state_cmd;
  out.clear();
  ASSERT_TRUE(state_cmd
                  .Run({"--project=" + project_path_.string(), "--kind=dungeon",
                        "--id=room-36-fix", "--state=landed",
                        "--expected-sha256=" + rev_sha, "--commit=abc1234",
                        "--note=Merged on trunk", "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const auto state_json = json::parse(out);
  EXPECT_EQ(state_json.at("status"), "landed");
  EXPECT_EQ(state_json.at("landed").at("commit"), "abc1234");
  EXPECT_EQ(state_json.at("landed").at("note"), "Merged on trunk");

  handlers::ProposalListCommandHandler list;
  out.clear();
  ASSERT_TRUE(list.Run({"--dir=" + proposals_dir_.string(), "--queue",
                        "--waiting-only", "--format=json"},
                       nullptr, &out)
                  .ok())
      << out;
  const auto waiting_json = json::parse(out);
  EXPECT_EQ(waiting_json.at("waiting_count"), 0);
  EXPECT_EQ(waiting_json.at("returned_count"), 0);

  out.clear();
  ASSERT_TRUE(
      list.Run({"--dir=" + proposals_dir_.string(), "--queue", "--format=json"},
               nullptr, &out)
          .ok())
      << out;
  const auto all_json = json::parse(out);
  ASSERT_EQ(all_json.at("proposals").size(), 1u);
  EXPECT_EQ(all_json.at("proposals")[0].at("status"), "landed");
  EXPECT_EQ(all_json.at("proposals")[0].at("review_board_id"), "rb-36");
  EXPECT_EQ(all_json.at("proposals")[0].at("landed").at("commit"), "abc1234");
}

TEST_F(PlanningReviewCommandsTest,
       CommandsRegisteredInCommandRegistryUnderProjectCategory) {
  auto& registry = CommandRegistry::Instance();
  const auto project_cmds = registry.GetCommandsInCategory("project");
  for (const char* cmd :
       {"plan-read", "plan-agent-apply", "plan-status", "plan-queue",
        "plan-decisions", "plan-route", "plan-validate", "review-list",
        "review-show", "review-collect", "proposal-list", "proposal-offer",
        "proposal-state"}) {
    EXPECT_THAT(project_cmds, Contains(std::string(cmd)));
  }
}

}  // namespace
}  // namespace yaze::cli
