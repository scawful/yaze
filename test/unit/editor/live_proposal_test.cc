#include "app/editor/overworld/live_proposal.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "core/source_artifact_publisher.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "util/indexed_png.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace yaze::editor {
namespace {

using nlohmann::json;

json ValidPacket() {
  return {{"schema", "yaze.overworld_live_proposal.v1"},
          {"id", "woods-trail.a"},
          {"author", "Claude"},
          {"title", "Woods trail A"},
          {"why", "Connect the woods to the docks."},
          {"map_id", 0x28},
          {"cells",
           {{{"x", 0}, {"y", 0}, {"expected", 1}, {"proposed", 2}},
            {{"x", 31}, {"y", 31}, {"expected", 0x10}, {"proposed", 0xFFF}}}}};
}

absl::StatusOr<LiveProposal> Parse(const json& packet) {
  return ParseLiveProposal(packet.dump(), 0xA0, 0x1000);
}

constexpr int kMap = 0x28;

LiveProposalCell Cell(int x, int y, uint16_t expected, uint16_t proposed,
                      int map_id = kMap, int group = 0) {
  LiveProposalCell cell;
  cell.x = x;
  cell.y = y;
  cell.expected = expected;
  cell.proposed = proposed;
  cell.map_id = map_id;
  cell.group = group;
  return cell;
}

TEST(LiveProposalTest, ParsesAValidPacket) {
  auto proposal = Parse(ValidPacket());
  ASSERT_TRUE(proposal.ok()) << proposal.status();
  EXPECT_EQ(proposal->id, "woods-trail.a");
  EXPECT_EQ(proposal->title, "Woods trail A");
  EXPECT_EQ(proposal->author, "Claude");
  EXPECT_EQ(proposal->map_id, 0x28);
  ASSERT_EQ(proposal->cells.size(), 2u);
  EXPECT_EQ(proposal->cells[1].x, 31);
  EXPECT_EQ(proposal->cells[1].proposed, 0xFFF);
  EXPECT_EQ(proposal->decision, LiveProposalDecision::kPending);
}

TEST(LiveProposalTest, RejectsInvalidPackets) {
  const auto rejects = [](const std::function<void(json&)>& edit) {
    json packet = ValidPacket();
    edit(packet);
    return !Parse(packet).ok();
  };
  EXPECT_TRUE(rejects([](json& p) { p["schema"] = "other"; }));
  EXPECT_TRUE(rejects([](json& p) { p["id"] = "../escape"; }));
  EXPECT_TRUE(rejects([](json& p) { p["id"] = ""; }));
  EXPECT_TRUE(rejects([](json& p) { p["id"] = "."; }));
  EXPECT_TRUE(rejects([](json& p) { p["id"] = ".."; }));
  EXPECT_TRUE(rejects([](json& p) { p["id"] = std::string(65, 'a'); }));
  EXPECT_TRUE(rejects([](json& p) { p.erase("title"); }));
  EXPECT_TRUE(rejects([](json& p) { p["map_id"] = 0xA0; }));
  EXPECT_TRUE(rejects([](json& p) { p["map_id"] = "0x28"; }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"] = json::array(); }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][0]["x"] = 32; }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][0]["proposed"] = 0x1000; }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][0]["expected"] = -1; }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][1] = p["cells"][0]; }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][0].erase("expected"); }));
  EXPECT_TRUE(rejects([](json& p) {
    p["cells"] = json::array();
    for (int i = 0; i <= kLiveProposalMaxCells; ++i)
      p["cells"].push_back({{"x", i % 32},
                            {"y", i / 32 % 32},
                            {"expected", 0},
                            {"proposed", 1}});
  }));
  EXPECT_FALSE(ParseLiveProposal("{not json", 0xA0, 0x1000).ok());
}

TEST(LiveProposalTest, ClassifiesReadyConflictAndAlreadyApplied) {
  LiveProposal proposal;
  proposal.cells = {Cell(0, 0, 1, 2), Cell(1, 0, 1, 2), Cell(2, 0, 1, 2)};
  const auto result =
      ClassifyLiveProposal(proposal, [](int, int x, int) -> uint16_t {
        return x == 0 ? 1 : x == 1 ? 2 : 7;
      });
  EXPECT_EQ(result.ready, 1);
  EXPECT_EQ(result.already_applied, 1);
  EXPECT_EQ(result.conflicts, 1);
  EXPECT_EQ(result.states[0], LiveProposalCellState::kReady);
  EXPECT_EQ(result.states[1], LiveProposalCellState::kAlreadyApplied);
  EXPECT_EQ(result.states[2], LiveProposalCellState::kConflict);
  ASSERT_EQ(result.ready_cells.size(), 1u);
  EXPECT_EQ(result.ready_cells[0].x, 0);
  ASSERT_EQ(result.conflict_cells.size(), 1u);
  EXPECT_EQ(result.conflict_cells[0].found, 7);
}

TEST(LiveProposalTest, FeedbackKeepsHistoryAndRefusesForeignOrBrokenFiles) {
  LiveProposal proposal = *Parse(ValidPacket());
  proposal.packet_sha256 = std::string(64, 'a');
  LiveProposalFeedbackEntry comment{"commented", "move it one tile north"};
  auto first_text = BuildLiveProposalFeedback(proposal, comment, "");
  ASSERT_TRUE(first_text.ok()) << first_text.status();
  const auto first = json::parse(*first_text);
  EXPECT_EQ(first["schema"], "yaze.overworld_live_proposal_feedback.v1");
  EXPECT_EQ(first["status"], "pending");
  ASSERT_EQ(first["history"].size(), 1u);
  EXPECT_EQ(first["history"][0]["comment"], "move it one tile north");

  proposal.decision = LiveProposalDecision::kAccepted;
  LiveProposalFeedbackEntry accept{"accepted", "", 2, 0, {{1, 0, 1, 9}}};
  auto second_text = BuildLiveProposalFeedback(proposal, accept, first.dump());
  ASSERT_TRUE(second_text.ok()) << second_text.status();
  const auto second = json::parse(*second_text);
  EXPECT_EQ(second["status"], "accepted");
  ASSERT_EQ(second["history"].size(), 2u);
  EXPECT_EQ(second["history"][1]["cells_applied"], 2);
  EXPECT_EQ(second["history"][1]["conflicts"][0]["found"], 9);

  // History is never dropped: another id or a broken file is refused.
  json other = first;
  other["id"] = "someone-else";
  EXPECT_FALSE(BuildLiveProposalFeedback(proposal, accept, other.dump()).ok());
  json no_id = first;
  no_id.erase("id");
  EXPECT_FALSE(BuildLiveProposalFeedback(proposal, accept, no_id.dump()).ok());
  json no_history = first;
  no_history.erase("history");
  EXPECT_FALSE(
      BuildLiveProposalFeedback(proposal, accept, no_history.dump()).ok());
  EXPECT_FALSE(BuildLiveProposalFeedback(proposal, accept, "{broken").ok());
  EXPECT_FALSE(BuildLiveProposalFeedback(proposal, accept, "[1,2]").ok());
}

// A fresh empty folder under the system temp directory.
class TempDir {
 public:
  TempDir() {
    static int counter = 0;
    path_ = std::filesystem::temp_directory_path() /
            ("yaze_live_proposal_" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()) +
             "_" + std::to_string(counter++));
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }
  const std::filesystem::path& path() const { return path_; }
  std::vector<std::string> Names() const {
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(path_))
      names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());
    return names;
  }

 private:
  std::filesystem::path path_;
};

std::string ReadText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

json ReadJson(const std::filesystem::path& path) {
  return json::parse(ReadText(path));
}

TEST(LiveProposalTest, WritesFeedbackBesideThePacketNamedById) {
  TempDir dir;
  LiveProposal proposal = *Parse(ValidPacket());
  EXPECT_FALSE(WriteLiveProposalFeedback(proposal, {"rejected"}).ok());
  proposal.packet_path = (dir.path() / "proposal.json").string();
  EXPECT_EQ(LiveProposalFeedbackPath(proposal.packet_path, proposal.id),
            (dir.path() / "feedback-woods-trail.a.json").string());
  ASSERT_TRUE(WriteLiveProposalFeedback(proposal, {"commented", "a"}).ok());
  ASSERT_TRUE(WriteLiveProposalFeedback(proposal, {"commented", "b"}).ok());
  const auto feedback = ReadJson(dir.path() / "feedback-woods-trail.a.json");
  ASSERT_EQ(feedback["history"].size(), 2u);
  EXPECT_EQ(feedback["history"][1]["comment"], "b");
  // The unique temp file is renamed onto the target; nothing is left over.
  EXPECT_EQ(dir.Names(),
            std::vector<std::string>{"feedback-woods-trail.a.json"});
}

TEST(LiveProposalTest, TwoPacketsInOneFolderKeepSeparateFeedback) {
  TempDir dir;
  LiveProposal a = *Parse(ValidPacket());
  LiveProposal b = a;
  b.id = "woods-trail.b";
  a.packet_path = b.packet_path = (dir.path() / "proposal.json").string();
  ASSERT_TRUE(WriteLiveProposalFeedback(a, {"commented", "for a"}).ok());
  ASSERT_TRUE(WriteLiveProposalFeedback(b, {"rejected", "for b"}).ok());
  ASSERT_TRUE(WriteLiveProposalFeedback(a, {"commented", "a again"}).ok());
  const auto fa = ReadJson(dir.path() / "feedback-woods-trail.a.json");
  const auto fb = ReadJson(dir.path() / "feedback-woods-trail.b.json");
  EXPECT_EQ(fa["id"], "woods-trail.a");
  EXPECT_EQ(fb["id"], "woods-trail.b");
  EXPECT_EQ(fa["history"].size(), 2u);
  ASSERT_EQ(fb["history"].size(), 1u);
  EXPECT_EQ(fb["history"][0]["comment"], "for b");
}

TEST(LiveProposalTest, WriteRefusesAndKeepsAForeignOrBrokenFile) {
  TempDir dir;
  LiveProposal proposal = *Parse(ValidPacket());
  proposal.packet_path = (dir.path() / "proposal.json").string();
  const auto target = dir.path() / "feedback-woods-trail.a.json";
  for (const std::string existing :
       {std::string("{broken"), std::string(""),
        json({{"schema", "yaze.overworld_live_proposal_feedback.v1"},
              {"id", "someone-else"},
              {"history", json::array()}})
            .dump()}) {
    SCOPED_TRACE(existing);
    std::ofstream(target, std::ios::binary) << existing;
    EXPECT_FALSE(WriteLiveProposalFeedback(proposal, {"commented", "x"}).ok());
    EXPECT_EQ(ReadText(target), existing);
    EXPECT_EQ(dir.Names(),
              std::vector<std::string>{"feedback-woods-trail.a.json"});
  }
}

TEST(LiveProposalTest, RejectsCellsThatChangeNothingAndOutOfRangeIntegers) {
  json same = ValidPacket();
  same["cells"][0]["proposed"] = same["cells"][0]["expected"];
  EXPECT_FALSE(Parse(same).ok());
  // 2^32 + 0x28 would wrap to 0x28 if narrowed without a range check.
  json wrapped = ValidPacket();
  wrapped["map_id"] = 4294967336ull;
  EXPECT_FALSE(Parse(wrapped).ok());
  json negative = ValidPacket();
  negative["cells"][0]["x"] = -4294967296ll;
  EXPECT_FALSE(Parse(negative).ok());
  json big = ValidPacket();
  big["cells"][0]["proposed"] = 18446744073709551615ull;
  EXPECT_FALSE(Parse(big).ok());
}

// A fake 32x32 map behind LiveProposalHooks, with the feedback history kept
// in memory. `apply` mirrors ApplyGuardedCells: it re-checks every cell and
// writes all or none.
struct FakeEditor {
  std::map<std::tuple<int, int, int>, uint16_t> tiles;  // (map, x, y)
  std::vector<LiveProposalFeedbackEntry> history;
  std::vector<LiveProposalAnnotationDraft> pins;
  int apply_calls = 0;
  std::vector<size_t> apply_sizes;
  absl::Status apply_error = absl::OkStatus();
  absl::Status write_error = absl::OkStatus();

  uint16_t At(int x, int y) const { return At(kMap, x, y); }
  uint16_t At(int map_id, int x, int y) const {
    auto it = tiles.find({map_id, x, y});
    return it == tiles.end() ? 0 : it->second;
  }

  LiveProposalHooks Hooks() {
    LiveProposalHooks hooks;
    hooks.read = [this](int map_id, int x, int y) -> absl::StatusOr<uint16_t> {
      return At(map_id, x, y);
    };
    hooks.apply =
        [this](
            const std::vector<LiveProposalCell>& cells) -> absl::StatusOr<int> {
      ++apply_calls;
      apply_sizes.push_back(cells.size());
      if (!apply_error.ok())
        return apply_error;
      for (const auto& cell : cells) {
        if (At(cell.map_id, cell.x, cell.y) != cell.expected)
          return absl::AbortedError("cell changed");
      }
      for (const auto& cell : cells)
        tiles[{cell.map_id, cell.x, cell.y}] = cell.proposed;
      return static_cast<int>(cells.size());
    };
    hooks.write_feedback = [this](const LiveProposal&,
                                  const LiveProposalFeedbackEntry& entry) {
      if (!write_error.ok())
        return write_error;
      history.push_back(entry);
      return absl::OkStatus();
    };
    hooks.pin_annotation = [this](const LiveProposalAnnotationDraft& draft) {
      pins.push_back(draft);
      return absl::OkStatus();
    };
    hooks.rom_path = "/private/test.sfc";
    hooks.at_utc = "2026-11-16T15:00:00Z";
    return hooks;
  }

  void Restore(const std::vector<LiveProposalCell>& cells) {
    for (const auto& cell : cells)
      tiles[{cell.map_id, cell.x, cell.y}] = cell.expected;
  }
  void Redo(const std::vector<LiveProposalCell>& cells) {
    for (const auto& cell : cells)
      tiles[{cell.map_id, cell.x, cell.y}] = cell.proposed;
  }
};

LiveProposal ThreeCellProposal() {
  LiveProposal proposal = *Parse(ValidPacket());
  proposal.cells = {Cell(0, 0, 1, 2), Cell(1, 0, 1, 2), Cell(2, 0, 1, 2)};
  return proposal;
}

TEST(LiveProposalTest, AcceptSkipsACellEditedAfterTheOffer) {
  FakeEditor editor;
  editor.tiles = {{{kMap, 0, 0}, 1}, {{kMap, 1, 0}, 1}, {{kMap, 2, 0}, 1}};
  LiveProposal proposal = ThreeCellProposal();
  // The person paints (1,0) between the offer and Accept; (2,0) already
  // holds the proposed tile.
  editor.tiles[{kMap, 1, 0}] = 7;
  editor.tiles[{kMap, 2, 0}] = 2;
  auto applied = AcceptLiveProposalWith(proposal, editor.Hooks());
  ASSERT_TRUE(applied.ok()) << applied.status();
  EXPECT_EQ(*applied, 1);
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kAccepted);
  EXPECT_EQ(editor.At(0, 0), 2);
  EXPECT_EQ(editor.At(1, 0), 7);  // the person's edit stays
  EXPECT_EQ(editor.At(2, 0), 2);
  ASSERT_EQ(editor.history.size(), 1u);
  EXPECT_EQ(editor.history[0].decision, "accepted");
  EXPECT_EQ(editor.history[0].cells_applied, 1);
  EXPECT_EQ(editor.history[0].already_applied, 1);
  ASSERT_EQ(editor.history[0].conflicts.size(), 1u);
  EXPECT_EQ(editor.history[0].conflicts[0].found, 7);
  ASSERT_EQ(proposal.groups[0].applied_cells.size(), 1u);
  EXPECT_EQ(proposal.groups[0].applied_cells[0].x, 0);
}

TEST(LiveProposalTest, AcceptWritesNoCellWhenFeedbackFailsAndCanRetry) {
  FakeEditor editor;
  editor.tiles = {{{kMap, 0, 0}, 1}, {{kMap, 1, 0}, 1}, {{kMap, 2, 0}, 1}};
  LiveProposal proposal = ThreeCellProposal();
  editor.write_error = absl::PermissionDeniedError("read-only folder");
  EXPECT_FALSE(AcceptLiveProposalWith(proposal, editor.Hooks()).ok());
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  EXPECT_EQ(editor.apply_calls, 0);
  EXPECT_EQ(editor.At(0, 0), 1);
  EXPECT_NE(proposal.last_result.find("read-only folder"), std::string::npos);

  editor.write_error = absl::OkStatus();
  auto retry = AcceptLiveProposalWith(proposal, editor.Hooks());
  ASSERT_TRUE(retry.ok()) << retry.status();
  EXPECT_EQ(*retry, 3);
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kAccepted);
  ASSERT_EQ(editor.history.size(), 1u);
  EXPECT_EQ(editor.history[0].decision, "accepted");
}

TEST(LiveProposalTest, AcceptThatFailsToWriteCellsStaysPending) {
  FakeEditor editor;
  editor.tiles = {{{kMap, 0, 0}, 1}, {{kMap, 1, 0}, 1}, {{kMap, 2, 0}, 1}};
  LiveProposal proposal = ThreeCellProposal();
  editor.apply_error = absl::FailedPreconditionError("Lyra preview");
  EXPECT_FALSE(AcceptLiveProposalWith(proposal, editor.Hooks()).ok());
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  EXPECT_TRUE(proposal.groups[0].applied_cells.empty());
  ASSERT_EQ(editor.history.size(), 2u);
  EXPECT_EQ(editor.history[0].decision, "accepted");
  EXPECT_EQ(editor.history[1].decision, "accept_failed");
  EXPECT_EQ(editor.history[1].comment, "Lyra preview");
}

TEST(LiveProposalTest, AcceptRefusesWhenEveryCellConflicts) {
  FakeEditor editor;
  editor.tiles = {{{kMap, 0, 0}, 5}, {{kMap, 1, 0}, 5}, {{kMap, 2, 0}, 5}};
  LiveProposal proposal = ThreeCellProposal();
  EXPECT_FALSE(AcceptLiveProposalWith(proposal, editor.Hooks()).ok());
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  EXPECT_TRUE(editor.history.empty());
  EXPECT_EQ(editor.apply_calls, 0);
}

TEST(LiveProposalTest, UndoReturnsToPendingAndRedoAcceptsAgain) {
  FakeEditor editor;
  editor.tiles = {{{kMap, 0, 0}, 1}, {{kMap, 1, 0}, 1}, {{kMap, 2, 0}, 7}};
  LiveProposal proposal = ThreeCellProposal();
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks()).ok());
  const auto written = proposal.groups[0].applied_cells;
  ASSERT_EQ(written.size(), 2u);

  // Nothing changed on the map: no sync.
  EXPECT_FALSE(SyncLiveProposalWith(proposal, editor.Hooks()));

  editor.Restore(written);  // Undo
  ASSERT_TRUE(SyncLiveProposalWith(proposal, editor.Hooks()));
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  EXPECT_TRUE(proposal.groups[0].undone);
  EXPECT_EQ(editor.history.back().decision, "undone");

  editor.Redo(written);  // Redo
  ASSERT_TRUE(SyncLiveProposalWith(proposal, editor.Hooks()));
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kAccepted);
  EXPECT_FALSE(proposal.groups[0].undone);
  EXPECT_EQ(editor.history.back().decision, "redone");
  EXPECT_EQ(editor.history.back().cells_applied, 2);

  // Undo again, then Accept from the panel instead of Redo.
  editor.Restore(written);
  ASSERT_TRUE(SyncLiveProposalWith(proposal, editor.Hooks()));
  auto again = AcceptLiveProposalWith(proposal, editor.Hooks());
  ASSERT_TRUE(again.ok()) << again.status();
  EXPECT_EQ(*again, 2);
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kAccepted);
  EXPECT_FALSE(proposal.groups[0].undone);
  std::vector<std::string> decisions;
  for (const auto& entry : editor.history)
    decisions.push_back(entry.decision);
  EXPECT_EQ(decisions, (std::vector<std::string>{"accepted", "undone", "redone",
                                                 "undone", "accepted"}));
}

TEST(LiveProposalTest, UndoSyncFollowsTheMapEvenWhenFeedbackFails) {
  FakeEditor editor;
  editor.tiles = {{{kMap, 0, 0}, 1}, {{kMap, 1, 0}, 1}, {{kMap, 2, 0}, 1}};
  LiveProposal proposal = ThreeCellProposal();
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks()).ok());
  editor.Restore(proposal.groups[0].applied_cells);
  editor.write_error = absl::PermissionDeniedError("disk full");
  ASSERT_TRUE(SyncLiveProposalWith(proposal, editor.Hooks()));
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  EXPECT_NE(proposal.last_result.find("disk full"), std::string::npos);
}

TEST(LiveProposalTest, RejectAndCommentAddToTheHistory) {
  FakeEditor editor;
  LiveProposal proposal = ThreeCellProposal();
  ASSERT_TRUE(
      CommentLiveProposalWith(proposal, "one tile north", editor.Hooks()).ok());
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  EXPECT_FALSE(CommentLiveProposalWith(proposal, "", editor.Hooks()).ok());

  editor.write_error = absl::PermissionDeniedError("read-only folder");
  EXPECT_FALSE(
      RejectLiveProposalWith(proposal, "too wide", editor.Hooks()).ok());
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  EXPECT_FALSE(CommentLiveProposalWith(proposal, "lost", editor.Hooks()).ok());
  EXPECT_NE(proposal.last_result.find("NOT written"), std::string::npos);

  editor.write_error = absl::OkStatus();
  ASSERT_TRUE(
      RejectLiveProposalWith(proposal, "too wide", editor.Hooks()).ok());
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kRejected);
  EXPECT_FALSE(AcceptLiveProposalWith(proposal, editor.Hooks()).ok());
  ASSERT_EQ(editor.history.size(), 2u);
  EXPECT_EQ(editor.history[0].decision, "commented");
  EXPECT_EQ(editor.history[0].comment, "one tile north");
  EXPECT_EQ(editor.history[1].decision, "rejected");
  EXPECT_EQ(editor.history[1].comment, "too wide");
  EXPECT_EQ(editor.history[1].rom_path, "/private/test.sfc");
}

TEST(LiveProposalTest, DecisionsReachTheFeedbackFileOnDisk) {
  TempDir dir;
  FakeEditor editor;
  editor.tiles = {{{kMap, 0, 0}, 1}, {{kMap, 1, 0}, 1}, {{kMap, 2, 0}, 1}};
  LiveProposal proposal = ThreeCellProposal();
  proposal.packet_path = (dir.path() / "proposal.json").string();
  auto hooks = editor.Hooks();
  hooks.write_feedback = WriteLiveProposalFeedback;
  ASSERT_TRUE(CommentLiveProposalWith(proposal, "ok", hooks).ok());
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, hooks).ok());
  editor.Restore(proposal.groups[0].applied_cells);
  ASSERT_TRUE(SyncLiveProposalWith(proposal, hooks));
  const auto feedback = ReadJson(dir.path() / "feedback-woods-trail.a.json");
  EXPECT_EQ(feedback["status"], "pending");
  ASSERT_EQ(feedback["history"].size(), 3u);
  EXPECT_EQ(feedback["history"][0]["decision"], "commented");
  EXPECT_EQ(feedback["history"][1]["decision"], "accepted");
  EXPECT_EQ(feedback["history"][1]["cells_applied"], 3);
  EXPECT_EQ(feedback["history"][2]["decision"], "undone");
}

TEST(LiveProposalTest, LegacyReofferKeepsImplicitGroupDecision) {
  LiveProposalInbox inbox;
  LiveProposal a = *Parse(ValidPacket());
  LiveProposal b = a;
  b.id = "other";
  ASSERT_EQ(inbox.Offer(a).value(), 0);
  ASSERT_EQ(inbox.Offer(b).value(), 1);
  FakeEditor editor;
  ASSERT_TRUE(
      RejectLiveProposalWith(*inbox.Find(a.id), "keep this", editor.Hooks())
          .ok());
  EXPECT_EQ(inbox.PendingCount(), 1);
  a.title = "Woods trail A v2";
  ASSERT_EQ(inbox.Offer(a).value(), 0);
  EXPECT_EQ(inbox.proposals().size(), 2u);
  EXPECT_EQ(inbox.Selected()->title, "Woods trail A v2");
  EXPECT_EQ(inbox.PendingCount(), 1);
  EXPECT_EQ(inbox.Selected()->decision, LiveProposalDecision::kRejected);
  EXPECT_EQ(inbox.Find("missing"), nullptr);
}

TEST(LiveProposalTest, InboxReofferGetsANewSerialAndClearEmptiesIt) {
  LiveProposalInbox inbox;
  LiveProposal a = *Parse(ValidPacket());
  ASSERT_TRUE(inbox.Offer(a).ok());
  const int first = inbox.Find("woods-trail.a")->offer_serial;
  ASSERT_TRUE(inbox.Offer(a).ok());
  EXPECT_NE(inbox.Find("woods-trail.a")->offer_serial, first);
  inbox.Clear();
  EXPECT_TRUE(inbox.proposals().empty());
  EXPECT_EQ(inbox.Selected(), nullptr);
  EXPECT_EQ(inbox.selected_index(), -1);
}

TEST(LiveProposalTest, SelectedCellBelongsToOneOffer) {
  LiveProposalInbox inbox;
  LiveProposal original = *Parse(ValidPacket());
  LiveProposal other = original;
  other.id = "other";
  EXPECT_FALSE(inbox.SelectCell(0));

  ASSERT_TRUE(inbox.Offer(original).ok());
  ASSERT_TRUE(inbox.SelectCell(1));
  EXPECT_EQ(inbox.selected_cell(), 1u);
  EXPECT_FALSE(inbox.SelectCell(original.cells.size()));
  EXPECT_EQ(inbox.selected_cell(), 1u);
  inbox.Select(0);
  EXPECT_EQ(inbox.selected_cell(), 1u);

  ASSERT_TRUE(inbox.Offer(other).ok());
  EXPECT_FALSE(inbox.selected_cell());
  ASSERT_TRUE(inbox.SelectCell(0));
  inbox.Select(0);
  EXPECT_FALSE(inbox.selected_cell());
  ASSERT_TRUE(inbox.SelectCell(1));
  ASSERT_TRUE(inbox.Offer(original).ok());
  EXPECT_FALSE(inbox.selected_cell());
  ASSERT_TRUE(inbox.SelectCell(0));
  inbox.Clear();
  EXPECT_FALSE(inbox.selected_cell());
}

TEST(LiveProposalTest, CurrentAndDecidedSuppressPreviewCandidateMarks) {
  for (const auto decision :
       {LiveProposalDecision::kPending, LiveProposalDecision::kAccepted,
        LiveProposalDecision::kRejected}) {
    const auto current = ResolveLiveProposalCellPreview(
        LiveProposalView::kBefore, decision, LiveProposalCellState::kReady);
    EXPECT_FALSE(current.draw_candidate);
    EXPECT_FALSE(current.draw_status);
    EXPECT_FALSE(current.tint_status);
    if (decision != LiveProposalDecision::kPending) {
      const auto decided = ResolveLiveProposalCellPreview(
          LiveProposalView::kDiff, decision, LiveProposalCellState::kReady);
      EXPECT_FALSE(decided.draw_candidate);
      EXPECT_FALSE(decided.draw_status);
      EXPECT_FALSE(decided.tint_status);
    }
  }
}

TEST(LiveProposalTest, CandidateOutlinesConflictWithoutPaintingOverIt) {
  const auto conflict = ResolveLiveProposalCellPreview(
      LiveProposalView::kAfter, LiveProposalDecision::kPending,
      LiveProposalCellState::kConflict);
  EXPECT_FALSE(conflict.draw_candidate);
  EXPECT_TRUE(conflict.draw_status);
  EXPECT_FALSE(conflict.tint_status);

  const auto ready = ResolveLiveProposalCellPreview(
      LiveProposalView::kDiff, LiveProposalDecision::kPending,
      LiveProposalCellState::kReady);
  EXPECT_TRUE(ready.draw_candidate);
  EXPECT_TRUE(ready.draw_status);
  EXPECT_TRUE(ready.tint_status);
}

const std::string kZeroSha(64, '0');

TEST(LiveProposalTest, ParsesOptionalAttachments) {
  json packet = ValidPacket();
  auto plain = Parse(packet);
  ASSERT_TRUE(plain.ok()) << plain.status();
  EXPECT_TRUE(plain->attachments.empty());
  packet["attachments"] = {{{"path", "attachments/before.png"},
                            {"sha256", kZeroSha},
                            {"caption", "Before"}},
                           {{"path", "after.PNG"}, {"sha256", kZeroSha}}};
  auto proposal = Parse(packet);
  ASSERT_TRUE(proposal.ok()) << proposal.status();
  ASSERT_EQ(proposal->attachments.size(), 2u);
  EXPECT_EQ(proposal->attachments[0].path, "attachments/before.png");
  EXPECT_EQ(proposal->attachments[0].caption, "Before");
  EXPECT_EQ(proposal->attachments[1].caption, "");
  EXPECT_EQ(proposal->attachments[1].rgba, nullptr);  // not loaded yet
}

TEST(LiveProposalTest, RejectsAttachmentsOutsideThePacketFolderOrMalformed) {
  const auto rejects = [](const std::function<void(json&)>& edit) {
    json packet = ValidPacket();
    packet["attachments"] = {{{"path", "a.png"}, {"sha256", kZeroSha}}};
    edit(packet["attachments"]);
    return !Parse(packet).ok();
  };
  EXPECT_FALSE(rejects([](json&) {}));
  EXPECT_TRUE(rejects([](json& a) { a[0]["path"] = "/tmp/a.png"; }));
  EXPECT_TRUE(rejects([](json& a) { a[0]["path"] = "../a.png"; }));
  EXPECT_TRUE(rejects([](json& a) { a[0]["path"] = "x/../../a.png"; }));
  EXPECT_TRUE(rejects([](json& a) { a[0]["path"] = "x\\a.png"; }));
  EXPECT_TRUE(rejects([](json& a) { a[0]["path"] = "a.jpg"; }));
  EXPECT_TRUE(rejects([](json& a) { a[0]["path"] = ""; }));
  EXPECT_TRUE(rejects([](json& a) { a[0]["path"] = 7; }));
  EXPECT_TRUE(rejects([](json& a) { a[0]["sha256"] = std::string(64, 'A'); }));
  EXPECT_TRUE(rejects([](json& a) { a[0]["sha256"] = std::string(63, '0'); }));
  EXPECT_TRUE(rejects([](json& a) { a[0].erase("sha256"); }));
  EXPECT_TRUE(
      rejects([](json& a) { a[0]["caption"] = std::string(201, 'c'); }));
  EXPECT_TRUE(rejects([](json& a) { a[0] = "a.png"; }));
  EXPECT_TRUE(rejects([](json& a) { a = "a.png"; }));
  EXPECT_TRUE(rejects([](json& a) {
    for (int i = 0; i < kLiveProposalMaxAttachments; ++i)
      a.push_back(a[0]);
  }));
}

// Writes `bytes` as `name` under `dir` and returns its sha256.
std::string WriteBytes(const std::filesystem::path& dir,
                       const std::string& name,
                       const std::vector<uint8_t>& bytes) {
  std::filesystem::create_directories((dir / name).parent_path());
  EXPECT_TRUE(util::WriteBinaryFile((dir / name).string(), bytes).ok());
  return core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

LiveProposal ProposalWithImage(const std::filesystem::path& dir,
                               const std::string& name,
                               const std::string& sha256) {
  LiveProposal proposal = *Parse(ValidPacket());
  proposal.packet_path = (dir / "proposal.json").string();
  proposal.attachments.push_back({name, sha256, "caption"});
  return proposal;
}

TEST(LiveProposalTest, LoadsAttachmentPixelsAfterCheckingTheHash) {
  TempDir dir;
  // 2x1 indexed PNG: a red pixel, then a half-transparent blue one.
  auto png = util::EncodeIndexedPng(2, 1, {0, 1},
                                    {{255, 0, 0, 255}, {0, 0, 255, 128}});
  ASSERT_TRUE(png.ok()) << png.status();
  const std::string sha = WriteBytes(dir.path(), "attachments/mock.png", *png);
  LiveProposal proposal =
      ProposalWithImage(dir.path(), "attachments/mock.png", sha);
  ASSERT_TRUE(LoadLiveProposalAttachments(proposal).ok());
  const auto& image = proposal.attachments[0];
  EXPECT_EQ(image.width, 2);
  EXPECT_EQ(image.height, 1);
  ASSERT_NE(image.rgba, nullptr);
  EXPECT_EQ(*image.rgba,
            (std::vector<uint8_t>{255, 0, 0, 255, 0, 0, 255, 128}));
  // Copies share the decoded pixels.
  LiveProposal copy = proposal;
  EXPECT_EQ(copy.attachments[0].rgba.get(), image.rgba.get());
}

TEST(LiveProposalTest, RefusesMissingChangedOrUnreadableAttachments) {
  TempDir dir;
  auto png = util::EncodeIndexedPng(1, 1, {0}, {{1, 2, 3, 255}});
  ASSERT_TRUE(png.ok());
  const std::string sha = WriteBytes(dir.path(), "a.png", *png);

  LiveProposal missing = ProposalWithImage(dir.path(), "b.png", sha);
  EXPECT_TRUE(absl::IsNotFound(LoadLiveProposalAttachments(missing)));

  LiveProposal changed = ProposalWithImage(dir.path(), "a.png", kZeroSha);
  EXPECT_TRUE(absl::IsFailedPrecondition(LoadLiveProposalAttachments(changed)));

  const std::string text_sha =
      WriteBytes(dir.path(), "text.png", {'n', 'o', 't', ' ', 'p', 'n', 'g'});
  LiveProposal text = ProposalWithImage(dir.path(), "text.png", text_sha);
  EXPECT_TRUE(absl::IsInvalidArgument(LoadLiveProposalAttachments(text)));

  const int wide = kLiveProposalMaxAttachmentSide + 1;
  auto big = util::EncodeIndexedPng(wide, 1, std::vector<uint8_t>(wide, 0),
                                    {{0, 0, 0, 255}});
  ASSERT_TRUE(big.ok());
  const std::string big_sha = WriteBytes(dir.path(), "big.png", *big);
  LiveProposal oversize = ProposalWithImage(dir.path(), "big.png", big_sha);
  EXPECT_TRUE(absl::IsInvalidArgument(LoadLiveProposalAttachments(oversize)));
}

TEST(LiveProposalTest, RefusesAttachmentsThatResolveOutsideThePacketFolder) {
  TempDir dir;
  TempDir outside;
  auto png = util::EncodeIndexedPng(1, 1, {0}, {{1, 2, 3, 255}});
  ASSERT_TRUE(png.ok());
  const std::string sha = WriteBytes(outside.path(), "secret.png", *png);
  std::error_code error;

  // A symlinked file that points outside, with the right hash.
  std::filesystem::create_symlink(outside.path() / "secret.png",
                                  dir.path() / "link.png", error);
  if (error)
    GTEST_SKIP() << "symlinks unavailable: " << error.message();
  LiveProposal file_link = ProposalWithImage(dir.path(), "link.png", sha);
  const auto file_status = LoadLiveProposalAttachments(file_link);
  EXPECT_TRUE(absl::IsInvalidArgument(file_status)) << file_status;
  EXPECT_EQ(file_link.attachments[0].rgba, nullptr);

  // A symlinked folder above the file.
  std::filesystem::create_directory_symlink(outside.path(),
                                            dir.path() / "attachments", error);
  ASSERT_FALSE(error) << error.message();
  LiveProposal dir_link =
      ProposalWithImage(dir.path(), "attachments/secret.png", sha);
  EXPECT_TRUE(absl::IsInvalidArgument(LoadLiveProposalAttachments(dir_link)));

  // A link that stays inside the folder is fine.
  const std::string inside_sha = WriteBytes(dir.path(), "real.png", *png);
  std::filesystem::create_symlink(dir.path() / "real.png",
                                  dir.path() / "alias.png", error);
  ASSERT_FALSE(error) << error.message();
  LiveProposal alias = ProposalWithImage(dir.path(), "alias.png", inside_sha);
  EXPECT_TRUE(LoadLiveProposalAttachments(alias).ok());
}

TEST(LiveProposalTest, RefusesNonRegularAttachmentsAndRelativePackets) {
  TempDir dir;
  std::filesystem::create_directories(dir.path() / "folder.png");
  LiveProposal folder = ProposalWithImage(dir.path(), "folder.png", kZeroSha);
  EXPECT_TRUE(absl::IsInvalidArgument(LoadLiveProposalAttachments(folder)));
#if !defined(_WIN32)
  ASSERT_EQ(::mkfifo((dir.path() / "pipe.png").c_str(), 0600), 0);
  LiveProposal pipe = ProposalWithImage(dir.path(), "pipe.png", kZeroSha);
  EXPECT_TRUE(absl::IsInvalidArgument(LoadLiveProposalAttachments(pipe)));
#endif
  LiveProposal relative = ProposalWithImage(dir.path(), "a.png", kZeroSha);
  relative.packet_path = "proposal.json";
  EXPECT_TRUE(
      absl::IsFailedPrecondition(LoadLiveProposalAttachments(relative)));
}

TEST(LiveProposalTest, RefusesHugePngHeaderBeforeDecoding) {
  TempDir dir;
  // Signature + an IHDR claiming 60000x60000 and nothing else. DecodePng
  // would call this "Incomplete PNG"; the header check must answer first.
  std::vector<uint8_t> bytes = {0x89, 'P',  'N', 'G', '\r', '\n', 0x1A, '\n', 0,
                                0,    0,    13,  'I', 'H',  'D',  'R',  0,    0,
                                0xEA, 0x60, 0,   0,   0xEA, 0x60, 8,    6,    0,
                                0,    0,    0,   0,   0,    0};
  const std::string sha = WriteBytes(dir.path(), "huge.png", bytes);
  LiveProposal huge = ProposalWithImage(dir.path(), "huge.png", sha);
  const auto status = LoadLiveProposalAttachments(huge);
  EXPECT_TRUE(absl::IsInvalidArgument(status));
  EXPECT_NE(std::string(status.message()).find("60000x60000"),
            std::string::npos)
      << status;
}

// --- Schema v2: groups, multi-map cells, notes -----------------------------

// Two cell groups (trail on 0x58; pond on 0x58 and 0x59), one notes-only
// group, and a proposal-wide note.
json V2Packet() {
  return {
      {"schema", "yaze.overworld_live_proposal.v2"},
      {"id", "dream-stream.p1"},
      {"author", "Claude"},
      {"title", "Dream Stream"},
      {"groups",
       {{{"id", "trail"},
         {"label", "Trail"},
         {"why", "Walkable bank"},
         {"color", "#FF8800"}},
        {{"id", "pond"}, {"label", "Pond"}},
        {{"id", "sprites"}, {"label", "Sprite moves"}}}},
      {"cells",
       {{{"map_id", 0x58},
         {"group", "trail"},
         {"x", 4},
         {"y", 4},
         {"expected", 1},
         {"proposed", 2}},
        {{"map_id", 0x58},
         {"group", "trail"},
         {"x", 6},
         {"y", 5},
         {"expected", 1},
         {"proposed", 2}},
        {{"map_id", 0x58},
         {"group", "pond"},
         {"x", 20},
         {"y", 20},
         {"expected", 1},
         {"proposed", 3}},
        // Same x/y on another map is a different cell.
        {{"map_id", 0x59},
         {"group", "pond"},
         {"x", 20},
         {"y", 20},
         {"expected", 1},
         {"proposed", 3}}}},
      {"notes",
       {{{"group", "sprites"},
         {"map_id", 0x58},
         {"type", "actor"},
         {"points", {{64, 80}}},
         {"label", "Octorok"}},
        {{"group", "sprites"},
         {"map_id", 0x58},
         {"type", "path"},
         {"points", {{64, 80}, {128, 80}}},
         {"label", "moves east"}},
        {{"map_id", 0x59}, {"type", "rect"}, {"points", {{0, 0}, {32, 32}}}}}}};
}

FakeEditor V2Editor() {
  FakeEditor editor;
  for (const auto& [map_id, x, y] : std::vector<std::tuple<int, int, int>>{
           {0x58, 4, 4}, {0x58, 6, 5}, {0x58, 20, 20}, {0x59, 20, 20}}) {
    editor.tiles[{map_id, x, y}] = 1;
  }
  return editor;
}

TEST(LiveProposalV2Test, ParsesGroupsMultiMapCellsAndNotes) {
  auto proposal = Parse(V2Packet());
  ASSERT_TRUE(proposal.ok()) << proposal.status();
  EXPECT_EQ(proposal->schema_version, 2);
  ASSERT_EQ(proposal->groups.size(), 3u);
  EXPECT_EQ(proposal->groups[0].id, "trail");
  EXPECT_EQ(proposal->groups[0].why, "Walkable bank");
  EXPECT_EQ(proposal->groups[0].color_rgba, 0xFF8800FFu);
  EXPECT_EQ(proposal->groups[1].label, "Pond");
  ASSERT_EQ(proposal->cells.size(), 4u);
  EXPECT_EQ(proposal->cells[3].map_id, 0x59);
  EXPECT_EQ(proposal->cells[3].group, 1);
  EXPECT_EQ(proposal->map_id, 0x58);  // first cell's map without a top-level
  EXPECT_EQ(LiveProposalMaps(*proposal), (std::vector<int>{0x58, 0x59}));
  EXPECT_EQ(LiveProposalGroupCellCount(*proposal, 0), 2);
  EXPECT_EQ(LiveProposalGroupCellCount(*proposal, 2), 0);
  ASSERT_EQ(proposal->notes.size(), 3u);
  EXPECT_EQ(proposal->notes[0].type, ProposalShapeType::kActor);
  EXPECT_EQ(proposal->notes[0].group, 2);
  EXPECT_EQ(proposal->notes[1].points.size(), 2u);
  EXPECT_EQ(proposal->notes[2].group, -1);
  EXPECT_EQ(proposal->notes[2].map_id, 0x59);
  const auto bounds = LiveProposalGroupBounds(*proposal, 0, 0x58);
  ASSERT_TRUE(bounds.has_value());
  EXPECT_EQ(bounds->x0, 4);
  EXPECT_EQ(bounds->y0, 4);
  EXPECT_EQ(bounds->x1, 6);
  EXPECT_EQ(bounds->y1, 5);
  EXPECT_FALSE(LiveProposalGroupBounds(*proposal, 0, 0x59).has_value());
}

TEST(LiveProposalV2Test, ShortNoteLabelCutsLongLabelsForTheCanvas) {
  EXPECT_EQ(ShortNoteLabel("Octorok"), "Octorok");
  EXPECT_EQ(ShortNoteLabel(std::string(48, 'a')), std::string(48, 'a'));
  // Cut at the last space in the last third, then "...".
  EXPECT_EQ(ShortNoteLabel("Girl Maku stands in the nook above the spring", 24),
            "Girl Maku stands in...");
  // No space near the end: hard cut.
  EXPECT_EQ(ShortNoteLabel(std::string(60, 'b'), 10), "bbbbbbb...");
  EXPECT_LE(ShortNoteLabel(std::string(169, 'c')).size(),
            static_cast<size_t>(kLiveProposalCanvasNoteLabel));
}

TEST(LiveProposalV2Test, RejectsInvalidV2Packets) {
  const auto rejects = [](const std::function<void(json&)>& edit) {
    json packet = V2Packet();
    edit(packet);
    return !Parse(packet).ok();
  };
  EXPECT_FALSE(rejects([](json&) {}));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][0]["group"] = "nope"; }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][0].erase("group"); }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][0].erase("map_id"); }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][0]["map_id"] = 0xA0; }));
  EXPECT_TRUE(rejects([](json& p) { p["groups"][1]["id"] = "trail"; }));
  EXPECT_TRUE(rejects([](json& p) { p["groups"][0]["id"] = "../x"; }));
  EXPECT_TRUE(rejects([](json& p) { p["groups"][0]["color"] = "orange"; }));
  EXPECT_TRUE(rejects([](json& p) { p["groups"] = json::array(); }));
  EXPECT_TRUE(rejects([](json& p) { p["cells"][3]["map_id"] = 0x58; }));
  // One group is one undo step, so it stays in one world.
  EXPECT_TRUE(rejects([](json& p) { p["cells"][3]["map_id"] = 0x19; }));
  EXPECT_TRUE(rejects([](json& p) { p["notes"][0]["type"] = "arrow"; }));
  EXPECT_TRUE(rejects([](json& p) { p["notes"][0]["group"] = "nope"; }));
  // An actor is one spot, or a move [from, to]; three points is neither.
  EXPECT_FALSE(
      rejects([](json& p) { p["notes"][0]["points"] = {{1, 2}, {3, 4}}; }));
  EXPECT_TRUE(rejects(
      [](json& p) { p["notes"][0]["points"] = {{1, 2}, {3, 4}, {5, 6}}; }));
  EXPECT_TRUE(rejects([](json& p) { p["notes"][1]["points"] = {{1, 2}}; }));
  EXPECT_TRUE(rejects([](json& p) { p["notes"][2]["points"] = {{1, 2}}; }));
  EXPECT_TRUE(rejects([](json& p) { p["notes"][0]["points"] = {{1024, 0}}; }));
  EXPECT_TRUE(rejects([](json& p) { p["notes"][0]["points"] = {{1}}; }));
  // Note labels are review sentences: the spring-terrace packet uses 169.
  EXPECT_FALSE(
      rejects([](json& p) { p["notes"][0]["label"] = std::string(169, 'a'); }));
  EXPECT_FALSE(rejects([](json& p) {
    p["notes"][0]["label"] = std::string(kLiveProposalMaxNoteLabel, 'a');
  }));
  EXPECT_TRUE(rejects([](json& p) {
    p["notes"][0]["label"] = std::string(kLiveProposalMaxNoteLabel + 1, 'a');
  }));
  EXPECT_TRUE(rejects([](json& p) {
    p["cells"] = json::array();
    for (int i = 0; i <= kLiveProposalMaxCells; ++i) {
      p["cells"].push_back({{"map_id", 0x40 + i / 1024},
                            {"group", "trail"},
                            {"x", i % 32},
                            {"y", i / 32 % 32},
                            {"expected", 0},
                            {"proposed", 1}});
    }
  }));
  // Exactly the cap parses: four full maps.
  json full = V2Packet();
  full["cells"] = json::array();
  for (int i = 0; i < kLiveProposalMaxCells; ++i) {
    full["cells"].push_back({{"map_id", 0x40 + i / 1024},
                             {"group", "trail"},
                             {"x", i % 32},
                             {"y", i / 32 % 32},
                             {"expected", 0},
                             {"proposed", 1}});
  }
  auto parsed = Parse(full);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->cells.size(), static_cast<size_t>(kLiveProposalMaxCells));

  // v1 refuses v2 fields instead of ignoring them.
  json v1 = ValidPacket();
  v1["groups"] = V2Packet()["groups"];
  EXPECT_FALSE(Parse(v1).ok());
  json v1_notes = ValidPacket();
  v1_notes["notes"] = json::array();
  EXPECT_FALSE(Parse(v1_notes).ok());
}

TEST(LiveProposalV2Test, V1PacketHasOneImplicitGroupAndV1ShapedFeedback) {
  LiveProposal proposal = *Parse(ValidPacket());
  ASSERT_EQ(proposal.groups.size(), 1u);
  EXPECT_EQ(proposal.groups[0].id, kLiveProposalImplicitGroup);
  EXPECT_EQ(proposal.groups[0].label, "Woods trail A");
  for (const auto& cell : proposal.cells) {
    EXPECT_EQ(cell.map_id, 0x28);
    EXPECT_EQ(cell.group, 0);
  }
  FakeEditor editor;
  editor.tiles = {{{kMap, 0, 0}, 1}, {{kMap, 31, 31}, 0x10}};
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks()).ok());
  ASSERT_EQ(editor.history.size(), 1u);
  EXPECT_TRUE(editor.history[0].group.empty());
  auto text = BuildLiveProposalFeedback(proposal, editor.history[0], "");
  ASSERT_TRUE(text.ok()) << text.status();
  const auto feedback = json::parse(*text);
  EXPECT_FALSE(feedback.contains("groups"));
  EXPECT_FALSE(feedback.contains("maps"));
  EXPECT_FALSE(feedback["history"][0].contains("group"));
  EXPECT_EQ(feedback["history"][0]["cells_total"], 2);
}

TEST(LiveProposalV2Test, ConflictLeavesWholeGroupPendingAndOtherGroupsUsable) {
  for (int first : {1, 3}) {
    FakeEditor editor = V2Editor();
    auto proposal = *Parse(V2Packet());
    editor.tiles[{0x58, 20, 20}] = first;
    editor.tiles[{0x59, 20, 20}] = 7;
    const auto before = editor.tiles;
    auto result = AcceptLiveProposalWith(proposal, editor.Hooks(), 1);
    EXPECT_TRUE(absl::IsFailedPrecondition(result.status()));
    EXPECT_EQ(editor.tiles, before);
    EXPECT_EQ(editor.apply_calls, 0);
    EXPECT_TRUE(editor.history.empty());
    EXPECT_EQ(proposal.groups[1].decision, LiveProposalDecision::kPending);
    EXPECT_TRUE(proposal.groups[1].applied_cells.empty());
    EXPECT_NE(proposal.last_result.find("$59 (20,20)"), std::string::npos);
    ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks(), 0).ok());
    EXPECT_EQ(editor.At(0x59, 20, 20), 7);
    EXPECT_EQ(editor.At(0x58, 20, 20), first);
    EXPECT_EQ(editor.apply_calls, 1);
  }
}

TEST(LiveProposalV2Test,
     ChangedMatchingCellDuringFeedbackPreventsPartialWrite) {
  for (int first : {1, 3}) {
    FakeEditor editor = V2Editor();
    auto proposal = *Parse(V2Packet());
    editor.tiles[{0x58, 20, 20}] = first;
    editor.tiles[{0x59, 20, 20}] = 3;
    auto hooks = editor.Hooks();
    const auto feedback = hooks.write_feedback;
    hooks.write_feedback = [&](const LiveProposal& p,
                               const LiveProposalFeedbackEntry& entry) {
      if (entry.decision == "accepted")
        editor.tiles[{0x59, 20, 20}] = 7;
      return feedback(p, entry);
    };
    auto result = AcceptLiveProposalWith(proposal, hooks, 1);
    EXPECT_TRUE(absl::IsAborted(result.status()));
    EXPECT_EQ(editor.apply_calls, 0);
    EXPECT_EQ(editor.At(0x58, 20, 20), first);
    EXPECT_EQ(editor.At(0x59, 20, 20), 7);
    EXPECT_EQ(proposal.groups[1].decision, LiveProposalDecision::kPending);
    ASSERT_EQ(editor.history.size(), 2u);
    EXPECT_EQ(editor.history.back().decision, "accept_failed");
  }
}

TEST(LiveProposalV2Test, MatchingCellStaysOutsideUndoAndUnrelatedEditSurvives) {
  FakeEditor editor = V2Editor();
  auto proposal = *Parse(V2Packet());
  editor.tiles[{0x59, 20, 20}] = 3;
  auto hooks = editor.Hooks();
  const auto feedback = hooks.write_feedback;
  hooks.write_feedback = [&](const LiveProposal& p,
                             const LiveProposalFeedbackEntry& entry) {
    editor.tiles[{0x58, 4, 4}] = 9;
    return feedback(p, entry);
  };
  auto result = AcceptLiveProposalWith(proposal, hooks, 1);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(*result, 1);
  ASSERT_EQ(proposal.groups[1].applied_cells.size(), 1u);
  editor.Restore(proposal.groups[1].applied_cells);
  EXPECT_EQ(editor.At(0x58, 20, 20), 1);
  EXPECT_EQ(editor.At(0x59, 20, 20), 3);
  EXPECT_EQ(editor.At(0x58, 4, 4), 9);
}

TEST(LiveProposalV2Test, AcceptWritesOneGroupAcrossMapsInOneStep) {
  FakeEditor editor = V2Editor();
  LiveProposal proposal = *Parse(V2Packet());
  auto applied = AcceptLiveProposalWith(proposal, editor.Hooks(), 1);
  ASSERT_TRUE(applied.ok()) << applied.status();
  EXPECT_EQ(*applied, 2);
  // Both pond cells, on two maps, went through one apply (one undo step).
  EXPECT_EQ(editor.apply_calls, 1);
  EXPECT_EQ(editor.apply_sizes, (std::vector<size_t>{2}));
  EXPECT_EQ(editor.At(0x58, 20, 20), 3);
  EXPECT_EQ(editor.At(0x59, 20, 20), 3);
  EXPECT_EQ(editor.At(0x58, 4, 4), 1);  // trail untouched
  EXPECT_EQ(proposal.groups[1].decision, LiveProposalDecision::kAccepted);
  EXPECT_EQ(proposal.groups[0].decision, LiveProposalDecision::kPending);
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);
  ASSERT_EQ(editor.history.size(), 1u);
  EXPECT_EQ(editor.history[0].group, "pond");
  EXPECT_NE(proposal.last_result.find("Pond: Accepted"), std::string::npos)
      << proposal.last_result;

  // A group is decided once; a notes-only group never takes a decision.
  EXPECT_FALSE(AcceptLiveProposalWith(proposal, editor.Hooks(), 1).ok());
  EXPECT_FALSE(AcceptLiveProposalWith(proposal, editor.Hooks(), 2).ok());
  EXPECT_FALSE(AcceptLiveProposalWith(proposal, editor.Hooks(), 3).ok());

  ASSERT_TRUE(
      RejectLiveProposalWith(proposal, "keep the bank", editor.Hooks(), 0)
          .ok());
  EXPECT_EQ(editor.history.back().group, "trail");
  // Every cell group is decided; one was accepted.
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kAccepted);
  EXPECT_EQ(editor.apply_calls, 1);
}

TEST(LiveProposalV2Test, ParsesRequiresAndRejectsBadEntries) {
  json packet = V2Packet();
  packet["requires"] = {{{"kind", "tile16_define"},
                         {"ids", {"0xF2B", "0xf5c", 0xFF9}},
                         {"defs", "defs.json"}}};
  auto parsed = Parse(packet);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->prerequisites.size(), 1u);
  EXPECT_EQ(parsed->prerequisites[0].tile16_ids,
            (std::vector<int>{0xF2B, 0xF5C, 0xFF9}));
  EXPECT_EQ(parsed->prerequisites[0].defs, "defs.json");

  const auto rejects = [](const std::function<void(json&)>& edit) {
    json p = V2Packet();
    p["requires"] = {{{"kind", "tile16_define"}, {"ids", {"0xF2B"}}}};
    edit(p);
    return !Parse(p).ok();
  };
  EXPECT_FALSE(rejects([](json&) {}));
  EXPECT_TRUE(rejects([](json& p) { p["requires"][0]["kind"] = "sprite"; }));
  EXPECT_TRUE(
      rejects([](json& p) { p["requires"][0]["ids"] = json::array(); }));
  EXPECT_TRUE(rejects([](json& p) { p["requires"][0]["ids"] = {"F2B"}; }));
  EXPECT_TRUE(rejects([](json& p) { p["requires"][0]["ids"] = {"0xZZ"}; }));
  EXPECT_TRUE(rejects([](json& p) { p["requires"][0]["ids"] = {0x1000}; }));
  EXPECT_TRUE(rejects([](json& p) { p["requires"][0]["ids"] = {-1}; }));
  EXPECT_TRUE(rejects([](json& p) { p["requires"] = "defs.json"; }));
  json v1 = ValidPacket();
  v1["requires"] = packet["requires"];
  EXPECT_FALSE(Parse(v1).ok());
}

TEST(LiveProposalV2Test, AcceptRefusesWhileARequiredTile16IsBlank) {
  FakeEditor editor = V2Editor();
  json packet = V2Packet();
  packet["requires"] = {{{"kind", "tile16_define"},
                         {"ids", {"0xF2B", "0xF5C"}},
                         {"defs", "defs.json"}}};
  LiveProposal proposal = *Parse(packet);
  std::set<int> defined = {0xF2B};
  LiveProposalHooks hooks = editor.Hooks();
  hooks.tile16_defined = [&defined](int id) -> absl::StatusOr<bool> {
    return defined.count(id) > 0;
  };

  auto refused = AcceptLiveProposalWith(proposal, hooks, 0);
  ASSERT_FALSE(refused.ok());
  EXPECT_EQ(refused.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(refused.status().message().find(
                "Missing prerequisite tile16 defs: 0xF5C"),
            std::string::npos)
      << refused.status();
  EXPECT_NE(refused.status().message().find("defs.json"), std::string::npos);
  // Nothing written; the group stays pending; the agent hears why.
  EXPECT_EQ(editor.apply_calls, 0);
  EXPECT_EQ(editor.At(0x58, 4, 4), 1);
  EXPECT_EQ(proposal.groups[0].decision, LiveProposalDecision::kPending);
  ASSERT_EQ(editor.history.size(), 1u);
  EXPECT_EQ(editor.history[0].decision, "accept_failed");
  EXPECT_NE(proposal.last_result.find("0xF5C"), std::string::npos);

  // An editor that cannot check definitions refuses too.
  LiveProposalHooks blind = editor.Hooks();
  EXPECT_FALSE(AcceptLiveProposalWith(proposal, blind, 0).ok());
  EXPECT_EQ(editor.apply_calls, 0);

  // Once every required Tile16 is defined, Accept goes through.
  defined.insert(0xF5C);
  auto applied = AcceptLiveProposalWith(proposal, hooks, 0);
  ASSERT_TRUE(applied.ok()) << applied.status();
  EXPECT_EQ(*applied, 2);
  EXPECT_EQ(editor.At(0x58, 4, 4), 2);

  // Without requires the hook is never needed.
  FakeEditor plain = V2Editor();
  LiveProposal no_requires = *Parse(V2Packet());
  EXPECT_TRUE(AcceptLiveProposalWith(no_requires, plain.Hooks(), 0).ok());
}

TEST(LiveProposalV2Test, NotesAreNeverApplied) {
  FakeEditor editor = V2Editor();
  LiveProposal proposal = *Parse(V2Packet());
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks(), 0).ok());
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks(), 1).ok());
  // Only the four cells were written; the note points (e.g. 64,80 ->
  // cell 4,5) are untouched and no apply carried more than the cells.
  EXPECT_EQ(editor.apply_sizes, (std::vector<size_t>{2, 2}));
  EXPECT_EQ(editor.tiles.size(), 4u);
}

TEST(LiveProposalV2Test, RedoRequiresTheWholeReviewedFootprint) {
  FakeEditor editor = V2Editor();
  auto proposal = *Parse(V2Packet());
  editor.tiles[{0x59, 20, 20}] = 3;
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks(), 0).ok());
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks(), 1).ok());
  auto& pond = proposal.groups[1];
  ASSERT_EQ(pond.applied_cells.size(), 1u);
  editor.Restore(pond.applied_cells);
  ASSERT_TRUE(SyncLiveProposalWith(proposal, editor.Hooks()));
  const auto events = editor.history.size();
  editor.Redo(pond.applied_cells);
  for (int tile : {9, 1}) {
    editor.tiles[{0x59, 20, 20}] = tile;
    EXPECT_FALSE(SyncLiveProposalWith(proposal, editor.Hooks()));
    EXPECT_EQ(editor.At(0x59, 20, 20), tile);
    EXPECT_EQ(pond.decision, LiveProposalDecision::kPending);
    EXPECT_TRUE(pond.undone);
    EXPECT_TRUE(pond.adjust_baseline.empty());
    EXPECT_EQ(proposal.groups[0].decision, LiveProposalDecision::kAccepted);
  }
  editor.tiles[{0x59, 20, 20}] = 3;
  auto hooks = editor.Hooks();
  const auto read = hooks.read;
  hooks.read = [&](int map, int x, int y) -> absl::StatusOr<uint16_t> {
    if (map == 0x59)
      return absl::UnavailableError("map closed");
    return read(map, x, y);
  };
  EXPECT_FALSE(SyncLiveProposalWith(proposal, hooks));
  EXPECT_EQ(editor.history.size(), events);
  EXPECT_TRUE(SyncLiveProposalWith(proposal, editor.Hooks()));
  ASSERT_EQ(editor.history.size(), events + 1);
  EXPECT_EQ(editor.history.back().decision, "redone");
  EXPECT_EQ(editor.history.back().cells_applied, 1);
  EXPECT_EQ(editor.apply_calls, 2);
}

TEST(LiveProposalV2Test, MatchingGroupCreatesNoUndoStep) {
  FakeEditor editor = V2Editor();
  auto proposal = *Parse(V2Packet());
  for (int map : {0x58, 0x59})
    editor.tiles[{map, 20, 20}] = 3;
  auto result = AcceptLiveProposalWith(proposal, editor.Hooks(), 1);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(*result, 0);
  EXPECT_EQ(editor.apply_calls, 0);
  EXPECT_TRUE(proposal.groups[1].applied_cells.empty());
  EXPECT_EQ(proposal.groups[1].last_result.find("one undo step"),
            std::string::npos);
  editor.tiles[{0x59, 20, 20}] = 1;
  EXPECT_FALSE(SyncLiveProposalWith(proposal, editor.Hooks()));
}

TEST(LiveProposalV2Test, UndoAndRedoSyncPerGroup) {
  FakeEditor editor = V2Editor();
  LiveProposal proposal = *Parse(V2Packet());
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks(), 0).ok());
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, editor.Hooks(), 1).ok());
  editor.Restore(proposal.groups[1].applied_cells);  // Undo the pond step
  ASSERT_TRUE(SyncLiveProposalWith(proposal, editor.Hooks()));
  EXPECT_EQ(proposal.groups[0].decision, LiveProposalDecision::kAccepted);
  EXPECT_EQ(proposal.groups[1].decision, LiveProposalDecision::kPending);
  EXPECT_TRUE(proposal.groups[1].undone);
  EXPECT_EQ(editor.history.back().decision, "undone");
  EXPECT_EQ(editor.history.back().group, "pond");
  editor.Redo(proposal.groups[1].applied_cells);
  ASSERT_TRUE(SyncLiveProposalWith(proposal, editor.Hooks()));
  EXPECT_EQ(proposal.groups[1].decision, LiveProposalDecision::kAccepted);
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kAccepted);
}

TEST(LiveProposalV2Test, CommentCarriesAnAnnotationDraftAndChangesNothing) {
  FakeEditor editor = V2Editor();
  LiveProposal proposal = *Parse(V2Packet());
  const auto before = editor.tiles;
  ASSERT_TRUE(
      CommentLiveProposalWith(proposal, "widen the trail", editor.Hooks(), 0)
          .ok());
  ASSERT_EQ(editor.history.size(), 1u);
  // A copy: later comments grow `history` and would invalidate a reference.
  const LiveProposalFeedbackEntry group_entry = editor.history[0];
  EXPECT_EQ(group_entry.decision, "commented");
  EXPECT_EQ(group_entry.group, "trail");
  EXPECT_FALSE(group_entry.cell.has_value());
  ASSERT_TRUE(group_entry.annotation.has_value());
  EXPECT_EQ(group_entry.annotation->target, "map:0x58");
  EXPECT_EQ(group_entry.annotation->link, "proposal:dream-stream.p1#trail");
  // Group bounds (4,4)-(6,5) in map pixels, inclusive of the last cell.
  EXPECT_EQ(group_entry.annotation->x0, 64);
  EXPECT_EQ(group_entry.annotation->y0, 64);
  EXPECT_EQ(group_entry.annotation->x1, 112);
  EXPECT_EQ(group_entry.annotation->y1, 96);
  EXPECT_EQ(group_entry.annotation->note, "widen the trail");

  // A comment on one cell of the pond, on the second map.
  ASSERT_TRUE(CommentLiveProposalWith(proposal, "deeper here", editor.Hooks(),
                                      1, LiveProposalCellRef{0x59, 20, 20})
                  .ok());
  const auto& cell_entry = editor.history.back();
  ASSERT_TRUE(cell_entry.cell.has_value());
  EXPECT_EQ(cell_entry.cell->map_id, 0x59);
  EXPECT_EQ(cell_entry.annotation->target, "map:0x59");
  EXPECT_EQ(cell_entry.annotation->x0, 320);
  EXPECT_EQ(cell_entry.annotation->x1, 336);

  // A cell outside the group is refused; a notes-only group frames its notes.
  EXPECT_FALSE(CommentLiveProposalWith(proposal, "x", editor.Hooks(), 0,
                                       LiveProposalCellRef{0x59, 20, 20})
                   .ok());
  ASSERT_TRUE(
      CommentLiveProposalWith(proposal, "move less", editor.Hooks(), 2).ok());
  EXPECT_EQ(editor.history.back().annotation->target, "map:0x58");
  EXPECT_EQ(editor.history.back().annotation->x0, 64);
  EXPECT_EQ(editor.history.back().annotation->x1, 128);

  // The pin hook got every draft; no tile changed and nothing was applied.
  EXPECT_EQ(editor.pins.size(), 3u);
  EXPECT_EQ(editor.apply_calls, 0);
  EXPECT_EQ(editor.tiles, before);
  EXPECT_EQ(proposal.decision, LiveProposalDecision::kPending);

  auto text = BuildLiveProposalFeedback(proposal, group_entry, "");
  ASSERT_TRUE(text.ok()) << text.status();
  const auto item = json::parse(*text)["history"][0];
  EXPECT_EQ(item["group"], "trail");
  EXPECT_EQ(item["annotation"]["target"], "map:0x58");
  EXPECT_EQ(item["annotation"]["shapes"][0]["type"], "rect");
  EXPECT_EQ(item["cells_total"], 2);
}

TEST(LiveProposalV2Test, AdjustmentsRecordChangesNearAnAcceptedGroup) {
  FakeEditor editor = V2Editor();
  LiveProposal proposal = *Parse(V2Packet());
  auto hooks = editor.Hooks();
  // Not accepted yet: nothing to compare against.
  EXPECT_FALSE(
      RecordLiveProposalAdjustmentsWith(proposal, 0, hooks, "done_adjusting")
          .ok());
  ASSERT_TRUE(AcceptLiveProposalWith(proposal, hooks, 0).ok());
  // Bounds (4,4)-(6,5) plus one cell: x 3..7, y 3..6.
  EXPECT_EQ(proposal.groups[0].adjust_baseline.size(), 5u * 4u);

  // Nothing changed: Save writes nothing, Done adjusting writes an empty entry.
  EXPECT_EQ(*RecordLiveProposalAdjustmentsWith(proposal, 0, hooks, "save"), -1);
  EXPECT_EQ(
      *RecordLiveProposalAdjustmentsWith(proposal, 0, hooks, "done_adjusting"),
      0);
  EXPECT_EQ(editor.history.back().decision, "adjusted");
  EXPECT_TRUE(editor.history.back().adjusted.empty());

  // scawful nudges one accepted cell and paints a neighbour; a far cell
  // and the other map are outside the margin.
  editor.tiles[{0x58, 4, 4}] = 9;
  editor.tiles[{0x58, 7, 6}] = 5;
  editor.tiles[{0x58, 8, 6}] = 5;
  editor.tiles[{0x59, 4, 4}] = 5;
  auto count =
      RecordLiveProposalAdjustmentsWith(proposal, 0, hooks, "done_adjusting");
  ASSERT_TRUE(count.ok()) << count.status();
  EXPECT_EQ(*count, 2);
  const auto& entry = editor.history.back();
  EXPECT_EQ(entry.group, "trail");
  EXPECT_EQ(entry.adjusted_trigger, "done_adjusting");
  ASSERT_EQ(entry.adjusted.size(), 2u);
  EXPECT_EQ(entry.adjusted[0].x, 4);
  EXPECT_EQ(entry.adjusted[0].before, 2);
  EXPECT_EQ(entry.adjusted[0].after, 9);
  EXPECT_TRUE(entry.adjusted[0].in_proposal);
  EXPECT_EQ(entry.adjusted[0].proposed, 2);
  EXPECT_EQ(entry.adjusted[1].x, 7);
  EXPECT_EQ(entry.adjusted[1].before, 0);
  EXPECT_EQ(entry.adjusted[1].after, 5);
  EXPECT_FALSE(entry.adjusted[1].in_proposal);

  // Save with the same state adds nothing; a new change is recorded once.
  const size_t entries = editor.history.size();
  EXPECT_EQ(*RecordLiveProposalAdjustmentsWith(proposal, 0, hooks, "save"), -1);
  EXPECT_EQ(editor.history.size(), entries);
  editor.tiles[{0x58, 3, 3}] = 6;
  EXPECT_EQ(*RecordLiveProposalAdjustmentsWith(proposal, 0, hooks, "save"), 3);
  EXPECT_EQ(editor.history.back().adjusted_trigger, "save");
  EXPECT_EQ(*RecordLiveProposalAdjustmentsWith(proposal, 0, hooks, "save"), -1);

  auto text = BuildLiveProposalFeedback(proposal, editor.history.back(), "");
  ASSERT_TRUE(text.ok()) << text.status();
  const auto item = json::parse(*text)["history"][0];
  EXPECT_EQ(item["decision"], "adjusted");
  EXPECT_EQ(item["trigger"], "save");
  ASSERT_EQ(item["adjusted"].size(), 3u);
  EXPECT_EQ(item["adjusted"][0]["before"], 0);
  EXPECT_EQ(item["adjusted"][0]["after"], 6);
  EXPECT_FALSE(item["adjusted"][0].contains("proposed"));
  // An undo drops the baseline, so adjustments need a fresh Accept.
  editor.Restore(proposal.groups[0].applied_cells);
  editor.tiles[{0x58, 4, 4}] = 1;
  ASSERT_TRUE(SyncLiveProposalWith(proposal, hooks));
  EXPECT_FALSE(
      RecordLiveProposalAdjustmentsWith(proposal, 0, hooks, "save").ok());
}

TEST(LiveProposalV2Test, RevisionKeepsCorrectedGroupAndReopensChangedGroup) {
  FakeEditor editor = V2Editor();
  auto hooks = editor.Hooks();
  hooks.write_feedback = WriteLiveProposalFeedback;
  TempDir dir;
  auto first = *Parse(V2Packet());
  first.packet_path = (dir.path() / "proposal.json").string();
  LiveProposalInbox inbox;
  ASSERT_TRUE(inbox.Offer(first).ok());
  auto* offered = inbox.Selected();
  ASSERT_TRUE(AcceptLiveProposalWith(*offered, hooks, 0).ok());
  editor.tiles[{0x58, 4, 4}] = 9;  // hand-correct an accepted tile
  ASSERT_TRUE(CommentLiveProposalWith(*offered, "keep the bank", hooks, 0,
                                      LiveProposalCellRef{0x58, 4, 4})
                  .ok());
  ASSERT_EQ(*RecordLiveProposalAdjustmentsWith(*offered, 0, hooks, "save"), 1);
  ASSERT_TRUE(RejectLiveProposalWith(*offered, "try again", hooks, 1).ok());

  json packet = V2Packet();
  std::swap(packet["groups"][0], packet["groups"][1]);
  packet["cells"][3]["proposed"] = 8;  // revise the pond on the second map
  std::reverse(packet["cells"].begin(), packet["cells"].end());
  auto revision = *Parse(packet);
  revision.packet_path = (dir.path() / "new-folder" / "proposal.json").string();
  ASSERT_TRUE(inbox.Offer(revision).ok());
  offered = inbox.Selected();
  EXPECT_EQ(inbox.proposals().size(), 1u);
  EXPECT_EQ(offered->groups[1].decision, LiveProposalDecision::kAccepted);
  ASSERT_EQ(offered->groups[1].applied_cells.size(), 2u);
  EXPECT_EQ(offered->groups[1].applied_cells[0].group, 1);
  EXPECT_EQ(offered->groups[0].decision, LiveProposalDecision::kPending);
  EXPECT_EQ(offered->decision, LiveProposalDecision::kPending);
  EXPECT_EQ(inbox.selected_group(), 0);
  EXPECT_NE(offered->last_result.find("Review: Pond"), std::string::npos);
  EXPECT_FALSE(AcceptLiveProposalWith(*offered, hooks, 1).ok());
  EXPECT_EQ(*RecordLiveProposalAdjustmentsWith(*offered, 1, hooks, "save"), -1);
  auto adjusted = DiffLiveProposalAdjustments(*offered, 1, hooks);
  ASSERT_TRUE(adjusted.ok());
  ASSERT_EQ(adjusted->size(), 1u);
  EXPECT_EQ(adjusted->front().before, 2);
  EXPECT_EQ(adjusted->front().after, 9);
  ASSERT_TRUE(AcceptLiveProposalWith(*offered, hooks, 0).ok());
  EXPECT_EQ(editor.At(0x58, 4, 4), 9);
  EXPECT_EQ(editor.At(0x59, 20, 20), 8);
  auto feedback = ReadJson(dir.path() / "feedback-dream-stream.p1.json");
  EXPECT_EQ(feedback["history"][1]["comment"], "keep the bank");
  EXPECT_EQ(feedback["history"][1]["annotation"]["link"],
            "proposal:dream-stream.p1#trail");
  EXPECT_EQ(feedback["history"][2]["adjusted"][0]["after"], 9);
  EXPECT_EQ(feedback["history"].back()["group"], "pond");
}

TEST(LiveProposalV2Test, RawReofferCannotRebaseAConflictingTile) {
  FakeEditor editor = V2Editor();
  editor.tiles[{0x59, 20, 20}] = 7;
  auto packet = V2Packet();
  LiveProposalInbox inbox;
  ASSERT_TRUE(inbox.Offer(*Parse(packet)).ok());
  const int serial = inbox.Selected()->offer_serial;
  packet["cells"][3]["expected"] = 7;
  EXPECT_FALSE(inbox.Offer(*Parse(packet)).ok());
  EXPECT_EQ(inbox.Selected()->offer_serial, serial);
  EXPECT_EQ(
      ClassifyLiveProposalWith(*inbox.Selected(), editor.Hooks())->conflicts,
      1);
  // Withdrawing a cell for one revision does not let a later packet
  // present the user's correction as the original.
  auto withdrawn = V2Packet();
  withdrawn["cells"].erase(3);
  ASSERT_TRUE(inbox.Offer(*Parse(withdrawn)).ok());
  EXPECT_FALSE(inbox.Offer(*Parse(packet)).ok());
  ASSERT_TRUE(inbox.Offer(*Parse(V2Packet())).ok());
  editor.tiles[{0x59, 20, 20}] = 1;  // user restores the expected tile
  EXPECT_EQ(
      ClassifyLiveProposalWith(*inbox.Selected(), editor.Hooks())->conflicts,
      0);
}

TEST(LiveProposalV2Test, ClassifyCountsOneGroupButKeepsEveryState) {
  FakeEditor editor = V2Editor();
  editor.tiles[{0x59, 20, 20}] = 7;  // conflict in the pond
  LiveProposal proposal = *Parse(V2Packet());
  auto pond = ClassifyLiveProposalWith(proposal, editor.Hooks(), 1);
  ASSERT_TRUE(pond.ok());
  EXPECT_EQ(pond->ready, 1);
  EXPECT_EQ(pond->conflicts, 1);
  ASSERT_EQ(pond->conflict_cells.size(), 1u);
  EXPECT_EQ(pond->conflict_cells[0].map_id, 0x59);
  EXPECT_EQ(pond->states.size(), 4u);
  auto all = ClassifyLiveProposalWith(proposal, editor.Hooks());
  ASSERT_TRUE(all.ok());
  EXPECT_EQ(all->ready, 3);
}

TEST(LiveProposalTest, CountLabelUsesSingularOnlyForOne) {
  EXPECT_EQ(CountLabel(0, "conflict", "conflicts"), "0 conflicts");
  EXPECT_EQ(CountLabel(1, "conflict", "conflicts"), "1 conflict");
  EXPECT_EQ(CountLabel(2, "cell", "cells"), "2 cells");
}

}  // namespace
}  // namespace yaze::editor
