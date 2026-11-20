#include "app/editor/agent/play_session.h"

#include <filesystem>
#include <fstream>

#include "gtest/gtest.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

void WriteFile(const fs::path& path, std::string_view text) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path);
  out << text;
}

TEST(PlaySession, FeatureSavestatesResolveBothEntryShapes) {
  const fs::path root = fs::temp_directory_path() / "yaze-play-session-states";
  fs::remove_all(root);
  WriteFile(root / "Data/debug/checkpoints.json", "{\"checkpoints\":[]}");
  WriteFile(root / "Data/debug/save_state_library.json", R"({
    "library_root": "Roms/SaveStates/library",
    "entries": [
      {"id": "pre_d6", "state_path": "Roms/SaveStates/library/pre_d6.mss",
       "meta": {"label": "D6 gate", "location": "desert"}, "status": "canon"},
      {"id": "named", "path": "named.mss", "label": "Named"},
      {"id": "escape", "path": "../secret.mss", "label": "nope"}
    ]
  })");
  const FeatureSavestateCatalog catalog = LoadFeatureSavestates(root);
  ASSERT_EQ(catalog.states.size(), 3u);
  EXPECT_EQ(catalog.states[0].label, "D6 gate");
  EXPECT_EQ(catalog.states[0].location, "desert");
  EXPECT_EQ(ResolveFeatureSavestatePath(root, catalog.states[0]),
            (root / "Roms/SaveStates/library/pre_d6.mss").lexically_normal());
  EXPECT_EQ(catalog.states[1].state_path, "Roms/SaveStates/library/named.mss");
  EXPECT_EQ(catalog.states[1].status, "draft");
  EXPECT_TRUE(catalog.states[2].state_path.empty());
  fs::remove_all(root);
}

TEST(PlaySession, InPlayFeedbackUsesReviewBoardPlayObject) {
  const fs::path boards =
      fs::temp_directory_path() / "yaze-play-session-feedback";
  fs::remove_all(boards);
  PlayContext play;
  play.source = std::string(kPlaySourceYaze);
  play.kind = "checkpoint";
  play.id = "intro-bed";
  play.label = "Link's house";
  ASSERT_TRUE(AppendPlayFeedback(boards, "needs_changes", "bug",
                                 "clipped the door", play,
                                 "2026-11-18T23:00:00Z")
                  .ok());
  PlayContext state;
  state.source = std::string(kPlaySourceDesktop);
  state.kind = "savestate";
  state.id = "pre_d6";
  state.label = "D6 gate";
  state.savestate = "Roms/SaveStates/library/pre_d6.mss";
  ASSERT_TRUE(AppendPlayFeedback(boards, "comment", "review",
                                 "the landing reads", state,
                                 "2026-11-18T23:05:00Z")
                  .ok());

  {
    std::ifstream in(PlayFeedbackFile(boards));
    const auto parsed = nlohmann::json::parse(in);
    // Compare as std::string — MSVC/clang-cl rejects json == string_view as
    // ambiguous under C++23.
    EXPECT_EQ(parsed.at("schema").get<std::string>(),
              "yaze.review_board_feedback.v2");
    EXPECT_EQ(parsed.at("play_schema").get<std::string>(),
              std::string(kPlayFeedbackSchema));
    EXPECT_EQ(parsed.at("id").get<std::string>(),
              std::string(kPlayFeedbackBoardId));
    EXPECT_EQ(parsed.at("status").get<std::string>(), "needs_changes");
    ASSERT_EQ(parsed.at("history").size(), 2);
    EXPECT_EQ(parsed.at("history")[0]
                  .at("play")
                  .at("jump")
                  .at("id")
                  .get<std::string>(),
              "intro-bed");
    EXPECT_EQ(
        parsed.at("history")[1].at("play").at("source").get<std::string>(),
        std::string(kPlaySourceDesktop));
    EXPECT_EQ(
        parsed.at("history")[1].at("play").at("savestate").get<std::string>(),
        "Roms/SaveStates/library/pre_d6.mss");
  }
  // Close the ifstream before remove — Windows refuses delete while open.
  fs::remove(PlayFeedbackFile(boards));
  WriteFile(boards / "other.json", "{}");
  std::error_code symlink_ec;
  fs::create_symlink(boards / "other.json", PlayFeedbackFile(boards),
                     symlink_ec);
  // Symlink creation needs privilege on some Windows runners; skip that
  // assertion when the host cannot create the link.
  if (!symlink_ec) {
    EXPECT_FALSE(
        AppendPlayFeedback(boards, "needs_changes", "bug", "again", play).ok());
  }
  fs::remove_all(boards);
}

TEST(PlaySession, FeedbackRejectsEmptyBugNoteAndForeignId) {
  const fs::path boards =
      fs::temp_directory_path() / "yaze-play-session-reject";
  fs::remove_all(boards);
  PlayContext play;
  play.source = std::string(kPlaySourceAndroid);
  EXPECT_FALSE(
      AppendPlayFeedback(boards, "needs_changes", "bug", "", play).ok());
  WriteFile(PlayFeedbackFile(boards), R"({
    "schema": "yaze.review_board_feedback.v2",
    "id": "other-board",
    "history": []
  })");
  EXPECT_FALSE(
      AppendPlayFeedback(boards, "looks_good", "review", "", play).ok());
  fs::remove_all(boards);
}

}  // namespace
}  // namespace yaze::editor
