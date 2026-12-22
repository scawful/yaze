#include "core/proposal_queue.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <string>
#include <vector>

#include "core/planning_ops_index.h"
#include "core/project.h"
#include "core/proposal_merge_decision.h"
#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "test_utils/scoped_env.h"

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
  template <typename Offer>
  void ExpectCopiedRetry(const Offer& offer, const ProposalQueueEntry& first) {
    auto later = SetProposalQueueState(dir, first.kind, first.id,
                                       ProposalQueueState::kLater,
                                       first.revision_sha256);
    ASSERT_TRUE(later.ok()) << later.status();
    const auto queue_bytes = Read(ProposalQueueFile(dir));
    auto retry = offer();
    ASSERT_TRUE(retry.ok()) << retry.status();
    EXPECT_EQ(retry->revision, 1);
    EXPECT_EQ(retry->state, ProposalQueueState::kLater);
    EXPECT_EQ(retry->revision_sha256, first.revision_sha256);
    EXPECT_EQ(retry->packet_path, first.packet_path);
    EXPECT_EQ(retry->baseline_rom_path, first.baseline_rom_path);
    EXPECT_EQ(retry->candidate_rom_path, first.candidate_rom_path);
    EXPECT_EQ(retry->previous_packet_paths, first.previous_packet_paths);
    EXPECT_EQ(Read(ProposalQueueFile(dir)), queue_bytes);
    auto rev = fs::path(first.packet_path);
    if (fs::is_regular_file(rev))
      rev = rev.parent_path();
    EXPECT_FALSE(fs::exists(rev.parent_path() / "r2"));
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

TEST_F(ProposalQueueTest, CopiedPrivatePairRetryKeepsExplicitAndImplicitIds) {
  const auto base = Write("sources/base.sfc", "baseline");
  for (const bool explicit_id : {false, true}) {
    SCOPED_TRACE(explicit_id);
    const std::string name = explicit_id ? "named" : "inferred";
    const auto source = "sources/" + name + ".sfc";
    const auto candidate = Write(source, "original");
    ProposalQueueMetadata metadata;
    metadata.copy_packet = true;
    if (explicit_id)
      metadata.id = name;
    auto offer = [&] {
      return OfferPrivateRomToQueue(dir, base, candidate, metadata);
    };
    auto first = offer();
    ASSERT_TRUE(first.ok()) << first.status();
    EXPECT_EQ(first->revision, 1);
    if (explicit_id)
      EXPECT_EQ(first->id, name);
    EXPECT_EQ(Read(first->baseline_rom_path), "baseline");
    EXPECT_EQ(Read(first->candidate_rom_path), "original");
    ExpectCopiedRetry(offer, *first);

    Write(source, "revised");
    auto second = offer();
    ASSERT_TRUE(second.ok()) << second.status();
    EXPECT_EQ(second->id, first->id);
    EXPECT_EQ(second->revision, 2);
    EXPECT_EQ(second->state, ProposalQueueState::kQueued);
    EXPECT_EQ(second->previous_packet_paths,
              std::vector<std::string>{first->packet_path});
    EXPECT_NE(second->candidate_rom_path, first->candidate_rom_path);
    EXPECT_EQ(Read(second->candidate_rom_path), "revised");
    EXPECT_EQ(Read(first->candidate_rom_path), "original");
    EXPECT_EQ(Read(first->baseline_rom_path), "baseline");
    EXPECT_TRUE(VerifyProposalQueueEntry(*first).ok());
    EXPECT_TRUE(VerifyProposalQueueEntry(*second).ok());
  }
}

TEST_F(ProposalQueueTest, CopiedOverlayRetryKeepsNamedAndUnnamedSources) {
  for (const bool explicit_id : {false, true}) {
    SCOPED_TRACE(explicit_id);
    const std::string name = explicit_id ? "named" : "inferred";
    auto contents = json{{"format", "yaze-dungeon-proposal-overlay"},
                         {"version", 1},
                         {"title", "Review"},
                         {"rooms", {258}},
                         {"layers", json::array()}};
    if (explicit_id)
      contents["id"] = name;
    const auto original = contents.dump();
    const auto source = "sources/" + name + "/overlay.json";
    const auto packet = Write(source, original);
    ProposalQueueMetadata metadata;
    metadata.copy_packet = true;
    auto offer = [&] {
      return OfferProposalToQueue(dir, packet, metadata);
    };
    auto first = offer();
    ASSERT_TRUE(first.ok()) << first.status();
    EXPECT_EQ(first->revision, 1);
    if (explicit_id)
      EXPECT_EQ(first->id, name);
    EXPECT_EQ(Read(first->packet_path), original);
    ExpectCopiedRetry(offer, *first);

    contents["title"] = "Revised";
    Write(source, contents.dump());
    auto second = offer();
    ASSERT_TRUE(second.ok()) << second.status();
    EXPECT_EQ(second->id, first->id);
    EXPECT_EQ(second->revision, 2);
    EXPECT_EQ(second->state, ProposalQueueState::kQueued);
    EXPECT_EQ(second->previous_packet_paths,
              std::vector<std::string>{first->packet_path});
    EXPECT_EQ(Read(first->packet_path), original);
    EXPECT_EQ(Read(second->packet_path), contents.dump());
    EXPECT_TRUE(VerifyProposalQueueEntry(*first).ok());
    EXPECT_TRUE(VerifyProposalQueueEntry(*second).ok());
  }
}

TEST_F(ProposalQueueTest, CorruptQueueRefusesCopiedPacketPublication) {
  const auto packet = Overlay("damaged");
  const auto baseline = Write("base.sfc", "baseline");
  const auto candidate = Write("candidate.sfc", "candidate");
  const auto queue_file = Write(ProposalQueueFile(dir), "corrupt queue");
  ProposalQueueMetadata metadata;
  metadata.copy_packet = true;
  EXPECT_FALSE(OfferProposalToQueue(dir, packet, metadata).ok());
  EXPECT_FALSE(OfferPrivateRomToQueue(dir, baseline, candidate, metadata).ok());
  EXPECT_EQ(Read(queue_file), "corrupt queue");
  EXPECT_FALSE(fs::exists(dir / "packets"));
}

TEST_F(ProposalQueueTest,
       CopiedPacketsWithSameIdAndFilenameStaySeparateByKind) {
  const auto overlay_source = Overlay("same");
  const auto overlay_bytes = Read(overlay_source);
  const auto overlay = Write("dungeon/packet.json", overlay_bytes);
  const std::string actor_bytes =
      R"({"schema":"yaze.actor_proposal.v1","id":"same","name":"Keeper","domain":"dungeon","target":287,"sprite_id":232,"instance":0,"expected":[[5,21,0,0,0]],"destination":[6,21]})";
  const auto actor = Write("actor/packet.json", actor_bytes);
  ProposalQueueMetadata metadata;
  metadata.copy_packet = true;
  auto dungeon = OfferProposalToQueue(dir, overlay, metadata);
  ASSERT_TRUE(dungeon.ok()) << dungeon.status();
  auto sprite = OfferProposalToQueue(dir, actor, metadata);
  ASSERT_TRUE(sprite.ok()) << sprite.status();
  EXPECT_EQ(dungeon->revision, 1);
  EXPECT_EQ(sprite->revision, 1);
  EXPECT_NE(dungeon->packet_path, sprite->packet_path);
  EXPECT_EQ(Read(dungeon->packet_path), overlay_bytes);
  EXPECT_EQ(Read(sprite->packet_path), actor_bytes);
  EXPECT_TRUE(VerifyProposalQueueEntry(*dungeon).ok());
  EXPECT_TRUE(VerifyProposalQueueEntry(*sprite).ok());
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
      {"domain", "overworld"},
      {"target", 18},
      {"draft_project", "Draft.yazeproj"},
      {"rom", "rom"},
      {"references", json::array()},
      {"baseline_rom_sha256", ComputeSourceArtifactSha256("base bytes")},
      {"baseline_inventory_sha256", ComputeSourceArtifactSha256("{}")},
      {"baseline_files_inventory_sha256", ComputeSourceArtifactSha256("{}")}};
  Write("ephemeral_scratch/pkt-1/proposal.json", manifest.dump());

  ProposalQueueMetadata metadata;
  metadata.copy_packet = true;
  auto offer = [&] {
    return OfferProposalToQueue(dir, src_dir, metadata);
  };
  auto offered = offer();
  ASSERT_TRUE(offered.ok()) << offered.status();
  EXPECT_EQ(fs::path(offered->packet_path).filename(), "r1");
  EXPECT_EQ(Read(fs::path(offered->packet_path) / "baseline.rom"),
            "base bytes");
  EXPECT_EQ(Read(fs::path(offered->packet_path) / "Draft.yazeproj/rom"),
            "draft bytes");
  ExpectCopiedRetry(offer, *offered);

  const auto receipt_path =
      src_dir / "Draft.yazeproj" / "project.yaze.native-save.json";
  const auto receipt = json{{"kind", "yaze.native_save.v1"},
                            {"receipt_path", receipt_path.generic_string()}}
                           .dump();
  Write(receipt_path, receipt);
  auto saved = OfferProposalToQueue(root / "by-reference", src_dir);
  ASSERT_TRUE(saved.ok()) << saved.status();
  EXPECT_TRUE(VerifyProposalQueueEntry(*saved).ok());
  const auto prior_queue = Read(ProposalQueueFile(dir));
  auto refused = offer();
  EXPECT_TRUE(absl::IsFailedPrecondition(refused.status()));
  EXPECT_NE(refused.status().message().find("private copy"), std::string::npos);
  EXPECT_EQ(Read(receipt_path), receipt);
  EXPECT_EQ(Read(ProposalQueueFile(dir)), prior_queue);
  EXPECT_FALSE(fs::exists(fs::path(offered->packet_path).parent_path() / "r2"));

  fs::create_directory(src_dir / "inherited-history");
  fs::rename(receipt_path, src_dir / "inherited-history" / "owner.json");
  EXPECT_FALSE(VerifyProposalQueueEntry(*saved).ok());
  Write("ephemeral_scratch/pkt-1/Draft.yazeproj/rom", "revised draft");
  auto second = offer();
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(second->revision, 2);
  EXPECT_EQ(second->state, ProposalQueueState::kQueued);
  EXPECT_EQ(second->previous_packet_paths,
            std::vector<std::string>{offered->packet_path});
  EXPECT_EQ(Read(fs::path(second->packet_path) / "Draft.yazeproj/rom"),
            "revised draft");
  EXPECT_EQ(
      Read(fs::path(second->packet_path) / "inherited-history/owner.json"),
      receipt);
  auto retry = offer();
  ASSERT_TRUE(retry.ok()) << retry.status();
  EXPECT_EQ(retry->revision_sha256, second->revision_sha256);
  EXPECT_EQ(retry->revision, 2);
  EXPECT_EQ(Read(fs::path(offered->packet_path) / "Draft.yazeproj/rom"),
            "draft bytes");

  std::error_code ec;
  fs::remove_all(src_dir, ec);
  ASSERT_FALSE(fs::exists(src_dir));
  EXPECT_TRUE(VerifyProposalQueueEntry(*offered).ok());
  EXPECT_TRUE(VerifyProposalQueueEntry(*second).ok());
}

TEST_F(ProposalQueueTest, HealthDetectsMissingPacketAndStaleBaseline) {
  const fs::path base = Write("base.sfc", "base rom bytes");
  const fs::path cand = Write("cand.sfc", "candidate rom bytes");
  const auto active_sha = ComputeSourceArtifactFileSha256(base);
  ASSERT_TRUE(active_sha.ok()) << active_sha.status();

  const auto private_offer =
      OfferPrivateRomToQueue(dir, base, cand, {.id = "private-1"});
  ASSERT_TRUE(private_offer.ok()) << private_offer.status();

  const auto matching =
      InspectProposalQueueEntryHealth(*private_offer, *active_sha);
  EXPECT_FALSE(matching.missing_packet);
  EXPECT_FALSE(matching.stale);
  EXPECT_TRUE(matching.detail.empty());

  const std::string other_sha(64, 'a');
  const auto stale_private =
      InspectProposalQueueEntryHealth(*private_offer, other_sha);
  EXPECT_FALSE(stale_private.missing_packet);
  EXPECT_TRUE(stale_private.stale);
  EXPECT_FALSE(stale_private.detail.empty());

  std::error_code ec;
  fs::remove(cand, ec);
  const auto missing_cand =
      InspectProposalQueueEntryHealth(*private_offer, *active_sha);
  EXPECT_TRUE(missing_cand.missing_packet);
  EXPECT_FALSE(missing_cand.stale);

  // Workbench packet missing its draft ROM is marked broken.
  const fs::path packet = root / "wb_health";
  Write("wb_health/Draft.yazeproj/project.yaze", "[files]\nrom_filename=rom\n");
  Write("wb_health/Draft.yazeproj/rom", "draft pixels");
  Write("wb_health/baseline.rom", "base rom bytes");
  Write("wb_health/baseline-files.json", "{}");
  Write("wb_health/baseline.json", "{}");
  json manifest = {
      {"schema", "yaze.proposal-workbench.v1"},
      {"proposal_id", "wb-health"},
      {"domain", "overworld"},
      {"target", 18},
      {"draft_project", "Draft.yazeproj"},
      {"rom", "rom"},
      {"references", json::array()},
      {"baseline_rom_sha256", *active_sha},
      {"baseline_inventory_sha256", ComputeSourceArtifactSha256("{}")},
      {"baseline_files_inventory_sha256", ComputeSourceArtifactSha256("{}")}};
  Write("wb_health/proposal.json", manifest.dump());
  const auto wb_offer = OfferProposalToQueue(dir, packet / "Draft.yazeproj");
  ASSERT_TRUE(wb_offer.ok()) << wb_offer.status();
  EXPECT_FALSE(
      InspectProposalQueueEntryHealth(*wb_offer, *active_sha).missing_packet);
  EXPECT_FALSE(InspectProposalQueueEntryHealth(*wb_offer, *active_sha).stale);
  EXPECT_TRUE(InspectProposalQueueEntryHealth(*wb_offer, other_sha).stale);

  fs::remove(packet / "Draft.yazeproj" / "rom", ec);
  EXPECT_TRUE(
      InspectProposalQueueEntryHealth(*wb_offer, *active_sha).missing_packet);

  // Overlay packet removed from disk is marked missing_packet.
  const fs::path overlay = Overlay("ov-health", "Health overlay");
  const auto ov_offer = OfferProposalToQueue(dir, overlay);
  ASSERT_TRUE(ov_offer.ok()) << ov_offer.status();
  EXPECT_FALSE(InspectProposalQueueEntryHealth(*ov_offer).missing_packet);
  fs::remove(overlay, ec);
  EXPECT_TRUE(InspectProposalQueueEntryHealth(*ov_offer).missing_packet);
}

// ---------------------------------------------------------------------------
// Planning board review list
// ---------------------------------------------------------------------------

const char* kBoardList = R"json({
  "schema": "yaze.review_item_list.v2",
  "total": 4, "waiting": 2, "deferred": 1,
  "live_rom_sha256": "live",
  "items": [
    {"schema": "yaze.review_item.v2", "id": "lyra-v2", "board_id": "lyra-v2",
     "title": "Lyra Q245", "author": "agy", "state": "waiting", "waiting": true,
     "verdict_status": "", "tldr": "Adds the reef.", "ask": "Accept?",
     "changes": ["map $A0 reef", "map $A1 coast"],
     "proposal_ids": ["lyra-q245-20261124", "lyra-extra"],
     "primary_proposal_id": "lyra-q245-20261124",
     "rom_diff": {"baseline_sha256": "aa", "candidate_sha256": "bb",
                  "stale_vs_live": true}},
    {"id": "board-only", "board_id": "board-only", "title": "Board only",
     "state": "waiting", "waiting": true, "proposal_ids": []},
    {"id": "deferred", "state": "later", "waiting": false,
     "verdict_status": "later", "proposal_ids": []},
    {"id": "sent", "state": "dismissed", "waiting": false,
     "verdict_status": "needs_changes", "proposal_ids": []},
    {"id": "old", "state": "archived", "waiting": false, "proposal_ids": []},
    {"title": "no id is skipped"}
  ]})json";

ProposalQueueEntry LocalRow(std::string id, ProposalQueueState state,
                            std::string review_board_id = {}) {
  ProposalQueueEntry row;
  row.kind = "overworld";
  row.id = std::move(id);
  row.title = row.id;
  row.state = state;
  if (!review_board_id.empty())
    row.extra_json = json{{"review_board_id", review_board_id}}.dump();
  return row;
}

struct MockBoard {
  std::string list = kBoardList;
  std::string decide_response = R"({"ok": true})";
  absl::Status failure = absl::OkStatus();
  std::vector<std::string> calls, urls, bodies;
  ReviewHttpTransport Transport() {
    return [this](std::string_view method, const std::string& url,
                  const std::string& body) -> absl::StatusOr<std::string> {
      calls.emplace_back(method);
      urls.push_back(url);
      bodies.push_back(body);
      if (!failure.ok())
        return failure;
      return method == "GET" ? list : decide_response;
    };
  }
};

TEST(BoardReviewListTest, ParsesBoardSchemaAndSkipsItemsWithoutIds) {
  const auto list = ParseBoardReviewList(kBoardList);
  ASSERT_TRUE(list.ok()) << list.status();
  ASSERT_EQ(list->items.size(), 5u);
  EXPECT_EQ(list->waiting, 2);
  EXPECT_EQ(list->deferred, 1);
  EXPECT_EQ(list->live_rom_sha256, "live");
  const auto& item = list->items.front();
  EXPECT_EQ(item.id, "lyra-v2");
  EXPECT_TRUE(item.waiting);
  EXPECT_EQ(item.state, "waiting");
  EXPECT_EQ(item.tldr, "Adds the reef.");
  EXPECT_EQ(item.changes.size(), 2u);
  EXPECT_EQ(item.primary_proposal_id, "lyra-q245-20261124");
  EXPECT_EQ(item.proposal_ids.size(), 2u);
  EXPECT_EQ(item.baseline_sha256, "aa");
  EXPECT_TRUE(item.stale_vs_live);
  EXPECT_EQ(list->items[3].verdict_status, "needs_changes");

  EXPECT_FALSE(ParseBoardReviewList("not json").ok());
  EXPECT_FALSE(ParseBoardReviewList(R"({"items": 3})").ok());
}

TEST(BoardReviewListTest, TwinIdsAreOneRowAndOneWaitingCount) {
  MockBoard board;
  const auto list =
      FetchBoardReviewList(board.Transport(), "http://127.0.0.1:55260/");
  ASSERT_TRUE(list.ok()) << list.status();
  ASSERT_EQ(board.urls.size(), 1u);
  EXPECT_EQ(board.urls[0], "http://127.0.0.1:55260/api/review-items");

  const std::vector<ProposalQueueEntry> local = {
      // Same id as a board proposal id.
      LocalRow("lyra-q245-20261124", ProposalQueueState::kQueued),
      // Different id; linked through review_board_id.
      LocalRow("agy-lyra-20261124", ProposalQueueState::kQueued, "lyra-v2"),
      // Unknown to the board.
      LocalRow("local-only", ProposalQueueState::kQueued),
      LocalRow("local-later", ProposalQueueState::kLater),
      LocalRow("local-in-review", ProposalQueueState::kInReview)};
  const auto merged = ReconcileReviewList(local, &*list);
  EXPECT_TRUE(merged.board_connected);
  // 5 board items + 3 local-only rows; the two twins fold into the board row.
  ASSERT_EQ(merged.rows.size(), 8u);
  const auto& twin = merged.rows.front();
  ASSERT_TRUE(twin.board.has_value());
  ASSERT_TRUE(twin.local.has_value());
  EXPECT_EQ(twin.board->id, "lyra-v2");
  EXPECT_EQ(twin.local->id, "lyra-q245-20261124");  // The board's primary.
  EXPECT_EQ(twin.linked_local, 2);
  // Board waiting (lyra-v2, board-only) + local-only queued and later rows.
  EXPECT_EQ(merged.waiting, 4);
  // The board's own `waiting` is never added on top of the rows.
  int waiting_rows = 0;
  for (const auto& row : merged.rows)
    waiting_rows += row.waiting ? 1 : 0;
  EXPECT_EQ(waiting_rows, merged.waiting);

  std::map<ReviewGroup, int> groups;
  for (const auto& row : merged.rows)
    ++groups[row.group];
  EXPECT_EQ(groups[ReviewGroup::kWaiting], 4);  // 2 board + 2 local-only.
  EXPECT_EQ(groups[ReviewGroup::kLater], 2);    // board later + local later.
  EXPECT_EQ(groups[ReviewGroup::kSentBack], 1);
  EXPECT_EQ(groups[ReviewGroup::kArchived], 1);
}

TEST(BoardReviewListTest, UnreachableBoardFallsBackToTheLocalQueue) {
  MockBoard board;
  board.failure = absl::UnavailableError("connection refused");
  const auto list = FetchBoardReviewList(board.Transport(), "http://x");
  ASSERT_FALSE(list.ok());
  EXPECT_TRUE(absl::IsUnavailable(list.status()));
  EXPECT_FALSE(FetchBoardReviewList({}, "http://x").ok());
  EXPECT_TRUE(absl::IsUnavailable(
      FetchBoardReviewList(board.Transport(), "").status()));

  const std::vector<ProposalQueueEntry> local = {
      LocalRow("a", ProposalQueueState::kQueued),
      LocalRow("b", ProposalQueueState::kLater),
      LocalRow("c", ProposalQueueState::kInReview),
      LocalRow("d", ProposalQueueState::kApplied),
      LocalRow("e", ProposalQueueState::kDismissed)};
  const auto offline = ReconcileReviewList(local, nullptr);
  EXPECT_FALSE(offline.board_connected);
  ASSERT_EQ(offline.rows.size(), 5u);
  EXPECT_EQ(offline.waiting, 2);  // Queued and kept-for-later rows.
  for (const auto& row : offline.rows)
    EXPECT_FALSE(row.board.has_value());
  EXPECT_EQ(offline.rows[3].group, ReviewGroup::kLanded);
  EXPECT_EQ(offline.rows[4].group, ReviewGroup::kSentBack);
}

TEST(BoardReviewListTest, DecisionPostsJsonToTheBoardDecideEndpoint) {
  MockBoard board;
  const std::string base = "http://127.0.0.1:55260";
  ASSERT_TRUE(SubmitBoardDecision(board.Transport(), base, "lyra-v2",
                                  BoardDecision::kApprove)
                  .ok());
  ASSERT_EQ(board.calls.size(), 1u);
  EXPECT_EQ(board.calls[0], "POST");
  EXPECT_EQ(board.urls[0],
            "http://127.0.0.1:55260/api/review-items/lyra-v2/decide");
  EXPECT_EQ(json::parse(board.bodies[0]),
            json::parse(R"({"decision": "approve"})"));

  ASSERT_TRUE(SubmitBoardDecision(board.Transport(), base, "lyra v2/x",
                                  BoardDecision::kNeedsChanges,
                                  "  Move the reef.  ")
                  .ok());
  EXPECT_EQ(board.urls[1],
            "http://127.0.0.1:55260/api/review-items/lyra%20v2%2Fx/decide");
  EXPECT_EQ(json::parse(board.bodies[1]),
            json::parse(R"({"decision": "needs_changes",
                            "comment": "Move the reef."})"));
  EXPECT_EQ(std::string(BoardDecisionName(BoardDecision::kLater)), "later");
  EXPECT_EQ(std::string(BoardDecisionName(BoardDecision::kReopen)), "reopen");

  // The board refuses empty change requests; so do we, without a request.
  const size_t calls = board.calls.size();
  const auto missing_note = SubmitBoardDecision(
      board.Transport(), base, "lyra-v2", BoardDecision::kNeedsChanges, " ");
  EXPECT_TRUE(absl::IsInvalidArgument(missing_note));
  EXPECT_EQ(board.calls.size(), calls);

  // Board refusals surface their message; an unreachable board stays
  // kUnavailable so the caller can fall back to the local queue.
  board.decide_response = R"({"error": "Submit review decisions locally."})";
  const auto refused = SubmitBoardDecision(board.Transport(), base, "lyra-v2",
                                           BoardDecision::kApprove);
  EXPECT_TRUE(absl::IsFailedPrecondition(refused));
  EXPECT_EQ(std::string(refused.message()), "Submit review decisions locally.");
  board.failure = absl::UnavailableError("connection refused");
  EXPECT_TRUE(absl::IsUnavailable(SubmitBoardDecision(
      board.Transport(), base, "lyra-v2", BoardDecision::kApprove)));
}

TEST(BoardReviewListTest, ParsesChoiceCountsAndRevisionDigests) {
  const auto list = ParseBoardReviewList(R"json({"items": [
    {"id": "multi", "updated_at": "t1",
     "questions": [{"id": "q1"}, {"id": "q2"}],
     "story_beats": [{"proposal_id": "p"}],
     "tech_notes": {"board_sha256": "bb", "board_revision": 4,
                    "proposal_revision": null}},
    {"id": "plain", "questions": [], "story_beats": []}]})json");
  ASSERT_TRUE(list.ok()) << list.status();
  const auto& multi = list->items[0];
  EXPECT_EQ(multi.question_count, 2);
  EXPECT_EQ(multi.story_beat_count, 1);
  EXPECT_EQ(multi.board_sha256, "bb");
  EXPECT_EQ(multi.board_revision, 4);
  EXPECT_EQ(multi.proposal_revision, 0);
  EXPECT_TRUE(multi.RequiresBoardDecisionForm());
  EXPECT_FALSE(list->items[1].RequiresBoardDecisionForm());

  BoardReviewItem story_only;
  story_only.story_beat_count = 1;
  EXPECT_TRUE(story_only.RequiresBoardDecisionForm());
}

TEST(BoardReviewListTest, DecisionBodyCarriesPreconditions) {
  BoardDecisionPrecondition guard;
  guard.expected_updated_at = "2026-11-27T01:00:00Z";
  guard.expected_board_sha256 = "abc";
  guard.expected_candidate_sha256 = "def";
  guard.require_explicit_answers = true;
  EXPECT_EQ(
      json::parse(BuildBoardDecisionBody(BoardDecision::kApprove, "", guard)),
      json::parse(R"({"decision": "approve",
                            "expected_updated_at": "2026-11-27T01:00:00Z",
                            "expected_board_sha256": "abc",
                            "expected_candidate_sha256": "def",
                            "require_explicit_answers": true})"));
  // Empty fields are omitted rather than sent as empty guards.
  BoardDecisionPrecondition partial;
  partial.require_explicit_answers = true;
  EXPECT_EQ(
      json::parse(BuildBoardDecisionBody(BoardDecision::kApprove, "", partial)),
      json::parse(R"({"decision": "approve",
                            "require_explicit_answers": true})"));

  MockBoard board;
  ASSERT_TRUE(SubmitBoardDecision(board.Transport(), "http://x/", "lyra-v2",
                                  BoardDecision::kApprove, {}, guard)
                  .ok());
  ASSERT_EQ(board.bodies.size(), 1u);
  EXPECT_EQ(json::parse(board.bodies[0])["expected_board_sha256"], "abc");

  // A 409 from the board arrives as an error message and is not swallowed.
  board.decide_response =
      R"({"ok": false, "error": "This review changed since you opened it."})";
  const auto refused =
      SubmitBoardDecision(board.Transport(), "http://x", "lyra-v2",
                          BoardDecision::kApprove, {}, guard);
  EXPECT_TRUE(absl::IsFailedPrecondition(refused));
}

TEST(FindQueuedProposalTest, AsksForAKindOnlyWhenAnIdIsShared) {
  std::vector<ProposalQueueEntry> entries(3);
  entries[0].id = "shared";
  entries[0].kind = "dungeon";
  entries[1].id = "shared";
  entries[1].kind = "private_rom";
  entries[2].id = "only";
  entries[2].kind = "overworld";

  const auto only = FindQueuedProposal(entries, "only");
  ASSERT_TRUE(only.ok()) << only.status();
  EXPECT_EQ(only->kind, "overworld");
  const auto rom = FindQueuedProposal(entries, "shared", "private_rom");
  ASSERT_TRUE(rom.ok()) << rom.status();
  EXPECT_EQ(rom->kind, "private_rom");

  const auto unclear = FindQueuedProposal(entries, "shared").status();
  EXPECT_TRUE(absl::IsInvalidArgument(unclear)) << unclear;
  EXPECT_NE(unclear.message().find("dungeon or private_rom"),
            std::string_view::npos)
      << unclear;
  EXPECT_TRUE(absl::IsNotFound(FindQueuedProposal(entries, "gone").status()));
  EXPECT_TRUE(
      absl::IsNotFound(FindQueuedProposal(entries, "only", "actor").status()));
}

TEST(BoardReviewListTest, ReviewUrlPointsAtTheItemDecisionForm) {
  EXPECT_EQ(BoardReviewUrl("http://127.0.0.1:55260/", "shore-board"),
            "http://127.0.0.1:55260/reviews#item=shore-board");
  EXPECT_EQ(BoardReviewUrl("http://b", "a b/c"),
            "http://b/reviews#item=a%20b%2Fc");
}

TEST(BoardReviewListTest, BaseUrlHonorsEnvironmentOverride) {
  test::ScopedEnvVar env("YAZE_PLANNING_BOARD_URL", "");
  EXPECT_EQ(PlanningBoardBaseUrl(), "http://127.0.0.1:55260");
  env.Set("http://board.local:9000/");
  EXPECT_EQ(PlanningBoardBaseUrl(), "http://board.local:9000");
  env.Set("off");
  EXPECT_EQ(PlanningBoardBaseUrl(), "");
}

}  // namespace
}  // namespace yaze::core
