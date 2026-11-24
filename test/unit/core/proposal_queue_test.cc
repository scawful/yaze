#include "core/proposal_queue.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <vector>

#include "core/planning_ops_index.h"
#include "core/project.h"
#include "core/proposal_merge_decision.h"
#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"

namespace yaze::core {
namespace {
namespace fs = std::filesystem;
using nlohmann::json;

class ProposalQueueTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root = fs::temp_directory_path() /
           ("yaze-queue-" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    root = fs::canonical(root);
    dir = root / ".workspace" / "proposals";
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  fs::path Write(const fs::path& name, const std::string& bytes) {
    auto file = root / name;
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << bytes;
    return file;
  }
  std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
  }
  fs::path Overlay(const std::string& id,
                   const std::string& title = "Room review") {
    return Write(id + ".json", json{{"format", "yaze-dungeon-proposal-overlay"},
                                    {"version", 1},
                                    {"id", id},
                                    {"title", title},
                                    {"rooms", {258, "$012"}},
                                    {"layers", json::array()}}
                                   .dump());
  }
  fs::path root;
  fs::path dir;
};

TEST_F(ProposalQueueTest, MissingQueueIsReadOnlyAndUsesProjectResolver) {
  project::YazeProject project;
  EXPECT_TRUE(ProposalQueueDirectory(project).empty());
  project.filepath = (root / "project.yaze").string();
  EXPECT_EQ(ProposalQueueDirectory(project), dir);
  project.planning.proposals_dir = (root / "custom").string();
  EXPECT_EQ(ProposalQueueDirectory(project), root / "custom");
  auto rows = LoadProposalQueue(dir);
  ASSERT_TRUE(rows.ok()) << rows.status();
  EXPECT_TRUE(rows->empty());
  EXPECT_FALSE(fs::exists(dir));
}

TEST_F(ProposalQueueTest, RetryPreservesLaterAndNewRevisionRequiresReview) {
  const auto packet = Overlay("temple");
  const auto feedback = Write("temple.json.feedback.json", "artist note");
  ProposalQueueMetadata metadata;
  metadata.author = "Gemini";
  metadata.branch = "gemini/rooms";
  auto row = OfferProposalToQueue(dir, packet, metadata);
  ASSERT_TRUE(row.ok()) << row.status();
  EXPECT_EQ(row->target, "Room $102, Room $012");
  auto later =
      SetProposalQueueState(dir, "dungeon", "temple",
                            ProposalQueueState::kLater, row->revision_sha256);
  ASSERT_TRUE(later.ok()) << later.status();
  auto again = OfferProposalToQueue(dir, packet);
  ASSERT_TRUE(again.ok());
  EXPECT_EQ(again->updated_at, later->updated_at);
  EXPECT_EQ(again->revision, 1);
  EXPECT_EQ(again->state, ProposalQueueState::kLater);
  Overlay("temple", "Revised");
  EXPECT_FALSE(VerifyProposalQueueEntry(*again).ok());
  auto next = OfferProposalToQueue(dir, packet, metadata);
  ASSERT_TRUE(next.ok()) << next.status();
  EXPECT_EQ(next->revision, 2);
  EXPECT_EQ(next->state, ProposalQueueState::kQueued);
  EXPECT_TRUE(
      absl::IsAborted(SetProposalQueueState(dir, "dungeon", "temple",
                                            ProposalQueueState::kDismissed,
                                            row->revision_sha256)
                          .status()));
  auto done = SetProposalQueueState(dir, "dungeon", "temple",
                                    ProposalQueueState::kApplied,
                                    next->revision_sha256);
  ASSERT_TRUE(done.ok());
  EXPECT_EQ(done->state, ProposalQueueState::kApplied);
  EXPECT_EQ(Read(feedback), "artist note");
  fs::remove(packet);
  auto list = LoadProposalQueue(dir);
  ASSERT_TRUE(list.ok());
  ASSERT_EQ(list->size(), 1);
  EXPECT_FALSE(VerifyProposalQueueEntry(list->front()).ok());
}

TEST_F(ProposalQueueTest, ValidatesAllPacketTypesAndSeparatesSameIdByKind) {
  const auto dungeon = Overlay("keeper");
  Write(
      "actor.json",
      R"({"schema":"yaze.actor_proposal.v1","id":"keeper","name":"Keeper","domain":"dungeon","target":287,"sprite_id":232,"instance":0,"expected":[[5,21,0,0,0]],"destination":[6,21]})");
  auto cell = json{{"x", 0}, {"y", 0}, {"expected", 1}, {"proposed", 2}};
  auto live = json{{"schema", "yaze.overworld_live_proposal.v1"},
                   {"title", "Door"},
                   {"id", "keeper"},
                   {"map_id", 18},
                   {"cells", {cell}}};
  const auto ow = Write("ow.json", live.dump());
  ASSERT_TRUE(OfferProposalToQueue(dir, dungeon).ok());
  ASSERT_TRUE(OfferProposalToQueue(dir, root / "actor.json").ok());
  auto v1 = OfferProposalToQueue(dir, ow);
  ASSERT_TRUE(v1.ok()) << v1.status();
  live["schema"] = "yaze.overworld_live_proposal.v2";
  live["groups"] = {{{"id", "route"}, {"label", "Route"}}};
  live["cells"][0]["group"] = "route";
  live["cells"][0]["map_id"] = 18;
  Write("ow.json", live.dump());
  auto v2 = OfferProposalToQueue(dir, ow);
  ASSERT_TRUE(v2.ok()) << v2.status();
  EXPECT_EQ(v2->revision, 2);
  auto indexed = ValidateProposalPacket(live.dump());
  ASSERT_TRUE(indexed.ok()) << indexed.status();
  EXPECT_EQ(indexed->map_id, 18);
  Write(dir / "offered.json", live.dump());
  auto scan = ScanUnifiedProposals({}, dir);
  ASSERT_TRUE(scan.errors.empty());
  ASSERT_EQ(scan.proposals.size(), 1);
  EXPECT_EQ(scan.proposals.front().id, "keeper");
  live["cells"][0]["group"] = "absent";
  Write("ow.json", live.dump());
  EXPECT_FALSE(OfferProposalToQueue(dir, ow).ok());
  auto list = LoadProposalQueue(dir);
  ASSERT_TRUE(list.ok());
  EXPECT_EQ(list->size(), 3);
}

TEST_F(ProposalQueueTest,
       PrivatePairMovesWithProjectAndBoundFilesAreRechecked) {
  auto base = Write("ROMs/base.sfc", "baseline");
  auto candidate = Write("Private/test.sfc", "candidate");
  auto offered = OfferPrivateRomToQueue(dir, base, candidate);
  ASSERT_TRUE(offered.ok()) << offered.status();
  EXPECT_EQ(offered->candidate_sha256,
            ComputeSourceArtifactSha256("candidate"));
  const auto body = Read(ProposalQueueFile(dir));
  EXPECT_EQ(body.find(root.string()), std::string::npos);
  auto moved = root.string() + "-relocated";
  fs::rename(root, moved);
  root = moved;
  dir = root / ".workspace" / "proposals";
  auto rows = LoadProposalQueue(dir);
  ASSERT_TRUE(rows.ok());
  ASSERT_EQ(rows->size(), 1);
  const auto item = rows->front();
  EXPECT_EQ(fs::path(item.candidate_rom_path), root / "Private" / "test.sfc");
  EXPECT_TRUE(VerifyProposalQueueEntry(item).ok());
  Write("Private/test.sfc", "second version");
  EXPECT_FALSE(VerifyProposalQueueEntry(item).ok());
  auto second = OfferPrivateRomToQueue(dir, root / "ROMs/base.sfc",
                                       root / "Private/test.sfc");
  ASSERT_TRUE(second.ok());
  EXPECT_EQ(second->id, offered->id);
  EXPECT_EQ(second->revision, 2);
  EXPECT_EQ(Read(root / "ROMs/base.sfc"), "baseline");
}

TEST_F(ProposalQueueTest, UnnamedDungeonPacketsWithSameFilenameStaySeparate) {
  const std::string raw =
      R"({"format":"yaze-dungeon-proposal-overlay","version":1,"rooms":[37],"layers":[]})";
  auto first = OfferProposalToQueue(dir, Write("Agent A/proposal.json", raw));
  auto second = OfferProposalToQueue(dir, Write("Agent B/proposal.json", raw));
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(second.ok());
  EXPECT_NE(first->id, second->id);
  auto again =
      OfferProposalToQueue(dir, Write("Agent A/proposal.json", raw + "\n"));
  ASSERT_TRUE(again.ok());
  EXPECT_EQ(first->id, again->id);
  EXPECT_EQ(again->revision, 2);
}

TEST_F(ProposalQueueTest, ConcurrentOffersPreserveEveryDistinctEntry) {
  std::vector<std::future<absl::Status>> futures;
  for (int i = 0; i < 8; ++i) {
    auto packet = Overlay("proposal-" + std::to_string(i));
    futures.push_back(std::async(std::launch::async, [this, packet] {
      return OfferProposalToQueue(dir, packet).status();
    }));
  }
  for (auto& future : futures) {
    const auto status = future.get();
    EXPECT_TRUE(status.ok()) << status;
  }
  auto rows = LoadProposalQueue(dir);
  ASSERT_TRUE(rows.ok());
  EXPECT_EQ(rows->size(), 8);
}

TEST_F(ProposalQueueTest,
       MergeApprovalBindsReviewedRevisionAndSurvivesLegacyQueueWrites) {
  const auto file = Overlay("temple");
  auto offered = OfferProposalToQueue(dir, file);
  ASSERT_TRUE(offered.ok());
  EXPECT_FALSE(SetProposalMergeApproval(dir, *offered, true).ok());
  EXPECT_FALSE(fs::exists(ProposalMergeDecisionFile(dir)));
  auto review = SetProposalQueueState(dir, offered->kind, offered->id,
                                      ProposalQueueState::kInReview,
                                      offered->revision_sha256);
  ASSERT_TRUE(review.ok());
  const auto queue_bytes = Read(ProposalQueueFile(dir));
  Overlay("temple", "Unsubmitted change");
  EXPECT_FALSE(SetProposalMergeApproval(dir, *review, true).ok());
  Overlay("temple");
  ASSERT_TRUE(SetProposalMergeApproval(dir, *review, true).ok());
  auto ledger = LoadProposalMergeDecisions(dir);
  ASSERT_TRUE(ledger.ok());
  const auto* approved = FindProposalMergeDecision(*ledger, *review);
  ASSERT_NE(approved, nullptr);
  EXPECT_TRUE(approved->approved);
  EXPECT_FALSE(approved->decided_at.empty());
  EXPECT_EQ(Read(ProposalQueueFile(dir)), queue_bytes);
  Write(ProposalQueueFile(dir),
        queue_bytes);  // A v1 writer knows only the queue.
  ASSERT_TRUE(SetProposalMergeApproval(dir, *review, true).ok());
  EXPECT_EQ(
      json::parse(Read(ProposalMergeDecisionFile(dir))).at("decisions").size(),
      1u);
  ASSERT_TRUE(SetProposalMergeApproval(dir, *review, false).ok());
  ledger = LoadProposalMergeDecisions(dir);
  ASSERT_TRUE(ledger.ok());
  ASSERT_NE(FindProposalMergeDecision(*ledger, *review), nullptr);
  EXPECT_FALSE(FindProposalMergeDecision(*ledger, *review)->approved);
  ASSERT_TRUE(SetProposalMergeApproval(dir, *review, true).ok());

  Overlay("temple", "A new offer");
  ASSERT_TRUE(OfferProposalToQueue(dir, file).ok());
  Overlay("temple");  // A → B → A has the same digest and a new revision.
  auto reoffer = OfferProposalToQueue(dir, file);
  ASSERT_TRUE(reoffer.ok());
  EXPECT_EQ(reoffer->revision_sha256, review->revision_sha256);
  EXPECT_EQ(reoffer->revision, 3);
  EXPECT_TRUE(absl::IsAborted(SetProposalQueueStateForRevision(
                                  dir, *offered, ProposalQueueState::kInReview)
                                  .status()));
  EXPECT_EQ(
      FindProposalMergeDecision(*LoadProposalMergeDecisions(dir), *reoffer),
      nullptr);
  auto reopened = SetProposalQueueState(dir, reoffer->kind, reoffer->id,
                                        ProposalQueueState::kInReview,
                                        reoffer->revision_sha256);
  ASSERT_TRUE(reopened.ok());
  EXPECT_TRUE(absl::IsAborted(SetProposalMergeApproval(dir, *review, true)));
  EXPECT_TRUE(absl::IsAborted(SetProposalMergeApproval(dir, *review, false)));
  EXPECT_FALSE(SetProposalMergeApproval(dir, *reopened, false).ok());
  ASSERT_TRUE(SetProposalMergeApproval(dir, *reopened, true).ok());
  EXPECT_EQ(LoadProposalQueue(dir)->front().state,
            ProposalQueueState::kInReview);
}

TEST_F(ProposalQueueTest, MalformedMergeApprovalLedgerRefusesOverwrite) {
  auto offer = OfferProposalToQueue(dir, Overlay("temple"));
  ASSERT_TRUE(offer.ok());
  auto review = SetProposalQueueState(dir, offer->kind, offer->id,
                                      ProposalQueueState::kInReview,
                                      offer->revision_sha256);
  ASSERT_TRUE(review.ok());
  const auto file = ProposalMergeDecisionFile(dir);
  const std::string broken =
      R"({"schema":"yaze.proposal_merge_decisions.v1","decisions":[{}]})";
  Write(file, broken);
  EXPECT_TRUE(absl::IsDataLoss(LoadProposalMergeDecisions(dir).status()));
  EXPECT_TRUE(absl::IsDataLoss(SetProposalMergeApproval(dir, *review, true)));
  EXPECT_EQ(Read(file), broken);
}

TEST_F(ProposalQueueTest, InvalidQueueRefusesOverwrite) {
  auto file = Write(ProposalQueueFile(dir), "{bad");
  auto offered = OfferProposalToQueue(dir, Overlay("keep"));
  EXPECT_TRUE(absl::IsDataLoss(offered.status()));
  EXPECT_EQ(Read(file), "{bad");
}

TEST_F(ProposalQueueTest, WorkbenchIncludesSavedDraftAndPreservedBaseline) {
  const auto packet = root / "packet";
  Write("packet/Draft.yazeproj/project.yaze", "[files]\nrom_filename=rom\n");
  Write("packet/Draft.yazeproj/rom", "draft pixels");
  Write("packet/baseline.rom", "original pixels");
  Write("packet/baseline-files.json", "{}");
  Write("packet/baseline.json", "{}");
  json manifest = {
      {"schema", "yaze.proposal-workbench.v1"},
      {"proposal_id", "draft1"},
      {"domain", "overworld"},
      {"target", 18},
      {"draft_project", "Draft.yazeproj"},
      {"rom", "rom"},
      {"references", json::array()},
      {"baseline_rom_sha256", ComputeSourceArtifactSha256("original pixels")},
      {"baseline_inventory_sha256", ComputeSourceArtifactSha256("{}")},
      {"baseline_files_inventory_sha256", ComputeSourceArtifactSha256("{}")}};
  Write("packet/proposal.json", manifest.dump());
  Write("packet/Unrelated.yazeproj/project.yaze",
        "[files]\nrom_filename=rom\n");
  EXPECT_FALSE(OfferProposalToQueue(dir, packet / "Unrelated.yazeproj").ok());
  auto row = OfferProposalToQueue(dir, packet / "Draft.yazeproj");
  ASSERT_TRUE(row.ok()) << row.status();
  EXPECT_EQ(row->packet_path, packet.string());
  EXPECT_EQ(row->candidate_sha256, ComputeSourceArtifactSha256("draft pixels"));
  Write("packet/Draft.yazeproj/notes.txt", "source change");
  EXPECT_FALSE(VerifyProposalQueueEntry(*row).ok());
  auto revised = OfferProposalToQueue(dir, packet / "proposal.json");
  ASSERT_TRUE(revised.ok());
  EXPECT_EQ(revised->revision, 2);
}

TEST_F(ProposalQueueTest, StateUpdateEnforcesExpectedRevisionSha256) {
  auto packet = Overlay("state-guard");
  auto offered = OfferProposalToQueue(dir, packet);
  ASSERT_TRUE(offered.ok()) << offered.status();

  auto mismatch = SetProposalQueueState(dir, offered->kind, offered->id,
                                        ProposalQueueState::kInReview,
                                        std::string(64, '0'));
  EXPECT_TRUE(absl::IsAborted(mismatch.status()));

  auto updated = SetProposalQueueState(dir, offered->kind, offered->id,
                                       ProposalQueueState::kInReview,
                                       offered->revision_sha256);
  ASSERT_TRUE(updated.ok()) << updated.status();
  EXPECT_EQ(updated->state, ProposalQueueState::kInReview);

  auto reloaded = LoadProposalQueue(dir);
  ASSERT_TRUE(reloaded.ok());
  ASSERT_EQ(reloaded->size(), 1u);
  EXPECT_EQ((*reloaded)[0].state, ProposalQueueState::kInReview);
}

TEST_F(ProposalQueueTest,
       PreservesUnknownExtensionKeysAcrossStateChangeAndReoffer) {
  const auto packet = Overlay("ext-keys");
  ProposalQueueMetadata metadata;
  metadata.author = "Verifier";
  metadata.extra_json =
      json{
          {"viewer_kind", "room_diff"},
          {"live_base_sha256", "abc123"},
          {"review_board_id", "board-ext-1"},
          {"playtest", {{"rom", "/tmp/proto.sfc"}, {"target", "Room $036"}}},
          {"verification",
           {{{"kind", "unit"}, {"result", "pass"}, {"path", "tests.json"}}}},
      }
          .dump();
  auto offered = OfferProposalToQueue(dir, packet, metadata);
  ASSERT_TRUE(offered.ok()) << offered.status();

  auto in_review = SetProposalQueueState(dir, offered->kind, offered->id,
                                         ProposalQueueState::kInReview,
                                         offered->revision_sha256);
  ASSERT_TRUE(in_review.ok()) << in_review.status();

  const std::string landed_merge =
      json{{"landed", {{"commit", "deadbeef"}, {"note", "merged"}}}}.dump();
  auto landed = SetProposalQueueState(dir, in_review->kind, in_review->id,
                                      ProposalQueueState::kLanded,
                                      in_review->revision_sha256, landed_merge);
  ASSERT_TRUE(landed.ok()) << landed.status();
  EXPECT_EQ(landed->state, ProposalQueueState::kLanded);

  const auto raw = json::parse(Read(ProposalQueueFile(dir)));
  const auto& row = raw.at("entries").at(0);
  EXPECT_EQ(row.at("state"), "landed");
  EXPECT_EQ(row.at("viewer_kind"), "room_diff");
  EXPECT_EQ(row.at("live_base_sha256"), "abc123");
  EXPECT_EQ(row.at("review_board_id"), "board-ext-1");
  EXPECT_EQ(row.at("playtest").at("target"), "Room $036");
  EXPECT_EQ(row.at("verification").at(0).at("result"), "pass");
  EXPECT_EQ(row.at("landed").at("commit"), "deadbeef");

  // Re-offer updated packet content without passing extra_json again: prior
  // extension keys must still survive revision 2.
  Overlay("ext-keys", "Updated title");
  ProposalQueueMetadata reoffer_meta;
  reoffer_meta.author = "Verifier";
  auto rev2 = OfferProposalToQueue(dir, packet, reoffer_meta);
  ASSERT_TRUE(rev2.ok()) << rev2.status();
  EXPECT_EQ(rev2->revision, 2);
  const auto raw2 = json::parse(Read(ProposalQueueFile(dir)));
  const auto& row2 = raw2.at("entries").at(0);
  EXPECT_EQ(row2.at("live_base_sha256"), "abc123");
  EXPECT_EQ(row2.at("review_board_id"), "board-ext-1");
  EXPECT_EQ(row2.at("verification").at(0).at("result"), "pass");
}

TEST_F(ProposalQueueTest, CopyPacketStagesIntoWorkspacePacketsDir) {
  const auto src_dir = root / "ephemeral_scratch" / "pkt-1";
  Write("ephemeral_scratch/pkt-1/Draft.yazeproj/project.yaze",
        "[files]\nrom_filename=rom\n");
  Write("ephemeral_scratch/pkt-1/Draft.yazeproj/rom", "draft bytes");
  Write("ephemeral_scratch/pkt-1/baseline.rom", "base bytes");
  Write("ephemeral_scratch/pkt-1/baseline-files.json", "{}");
  Write("ephemeral_scratch/pkt-1/baseline.json", "{}");
  json manifest = {
      {"schema", "yaze.proposal-workbench.v1"},
      {"proposal_id", "copied-draft"},
      {"domain", "dungeon"},
      {"target", 54},
      {"graphics_entrance_slot", 0},
      {"draft_project", "Draft.yazeproj"},
      {"rom", "rom"},
      {"references", json::array()},
      {"baseline_rom_sha256", ComputeSourceArtifactSha256("base bytes")},
      {"baseline_inventory_sha256", ComputeSourceArtifactSha256("{}")},
      {"baseline_files_inventory_sha256", ComputeSourceArtifactSha256("{}")}};
  Write("ephemeral_scratch/pkt-1/proposal.json", manifest.dump());

  ProposalQueueMetadata metadata;
  metadata.copy_packet = true;
  auto offered = OfferProposalToQueue(dir, src_dir, metadata);
  ASSERT_TRUE(offered.ok()) << offered.status();
  EXPECT_EQ(offered->packet_path,
            (dir / "packets" / "copied-draft" / "r1").string());

  std::error_code ec;
  fs::remove_all(src_dir, ec);
  ASSERT_FALSE(fs::exists(src_dir));
  EXPECT_TRUE(VerifyProposalQueueEntry(*offered).ok());
}

}  // namespace
}  // namespace yaze::core
