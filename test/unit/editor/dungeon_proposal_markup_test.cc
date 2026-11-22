#include "app/editor/dungeon/dungeon_proposal_markup.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <string_view>

#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

class DungeonProposalMarkupTest : public ::testing::Test {
 protected:
  void SetUp() override {
    folder_ = fs::temp_directory_path() /
              ("yaze-dungeon-markup-" + std::to_string(std::random_device{}()));
    owned_folder_ = fs::create_directory(folder_);
    ASSERT_TRUE(owned_folder_);
    source_ = folder_ / "gallery.json";
    sidecar_ = folder_ / "gallery.json.feedback.json";
    Write(source_, kProposal);
  }

  void TearDown() override {
    std::error_code error;
    if (owned_folder_) {
      fs::remove_all(folder_, error);
    }
  }

  static void Write(const fs::path& path, std::string_view text) {
    std::ofstream output(path, std::ios::binary);
    output << text;
    output.close();
    ASSERT_TRUE(output);
  }

  static std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{});
  }

  static ProposalMarkupEntry Pin() {
    ProposalMarkupEntry entry;
    entry.room_id = 0x88;
    entry.kind = ProposalMarkupKind::kComment;
    entry.points = {{127, 384}};
    entry.text = "Shift the shaft west.\nKeep the doorway clear.";
    return entry;
  }

  static constexpr std::string_view kProposal =
      R"({"format":"yaze-dungeon-proposal-overlay","version":1,"rooms":[{"room":136}],"layers":[]})";
  fs::path folder_;
  fs::path source_;
  fs::path sidecar_;
  bool owned_folder_ = false;
};

TEST_F(DungeonProposalMarkupTest, ReopensRoomLocalInkAndComment) {
  DungeonProposalMarkup markup;
  markup.Open(source_);
  ASSERT_TRUE(markup.ready()) << markup.error();
  ASSERT_FALSE(fs::exists(sidecar_));

  ProposalMarkupEntry stroke;
  stroke.room_id = 0x88;
  stroke.points = {{127, 384}, {131, 389}, {135, 385}};
  ASSERT_TRUE(markup.Add(stroke)) << markup.error();
  ASSERT_TRUE(markup.Add(Pin())) << markup.error();
  EXPECT_EQ(Read(source_), kProposal);

  DungeonProposalMarkup reloaded;
  reloaded.Open(source_);
  ASSERT_TRUE(reloaded.ready()) << reloaded.error();
  ASSERT_EQ(reloaded.entries().size(), 2u);
  EXPECT_EQ(reloaded.entries(), markup.entries());
  EXPECT_EQ(reloaded.entries()[0].points, stroke.points);
  EXPECT_EQ(reloaded.entries()[1].points, Pin().points);
  EXPECT_EQ(reloaded.entries()[1].text, Pin().text);
  EXPECT_LT(reloaded.entries()[0].id, reloaded.entries()[1].id);
}

TEST_F(DungeonProposalMarkupTest, ReloadKeepsFeedbackAcrossProposalRevisions) {
  DungeonProposalMarkup markup;
  markup.Open(source_);
  ASSERT_TRUE(markup.Add(Pin())) << markup.error();
  const std::string old_feedback = Read(sidecar_);
  Write(source_, std::string(kProposal) + "\n");

  EXPECT_FALSE(markup.Add(Pin()));
  EXPECT_EQ(Read(sidecar_), old_feedback);
  markup.Open(source_);
  ASSERT_TRUE(markup.Add(Pin())) << markup.error();
  ASSERT_EQ(markup.entries().size(), 2u);
  EXPECT_NE(markup.entries()[0].proposal_sha256,
            markup.entries()[1].proposal_sha256);
}

TEST_F(DungeonProposalMarkupTest, TwoSessionsAppendToTheSameReview) {
  DungeonProposalMarkup author;
  DungeonProposalMarkup reviewer;
  author.Open(source_);
  reviewer.Open(source_);
  ASSERT_TRUE(author.Add(Pin())) << author.error();
  auto comment = Pin();
  comment.text = "Change only the lower wall.";
  ASSERT_TRUE(reviewer.Add(comment)) << reviewer.error();
  ASSERT_EQ(reviewer.entries().size(), 2u);
  EXPECT_EQ(reviewer.entries()[0].text, Pin().text);
  EXPECT_EQ(reviewer.entries()[1].text, comment.text);
}

TEST_F(DungeonProposalMarkupTest, PreservesUnrecognizedFeedbackFile) {
  constexpr char kWrongReview[] =
      R"({"schema":"yaze.dungeon_proposal_markup.v1","proposal_file":"other.json","annotations":[]})";
  DungeonProposalMarkup markup;
  markup.Open(source_);
  Write(sidecar_, kWrongReview);
  EXPECT_FALSE(markup.Add(Pin()));
  EXPECT_EQ(Read(sidecar_), kWrongReview);
  markup.Open(source_);
  EXPECT_FALSE(markup.ready());
}

TEST_F(DungeonProposalMarkupTest, RejectsOffCanvasAndEmptyAnnotations) {
  DungeonProposalMarkup markup;
  markup.Open(source_);
  auto pin = Pin();
  pin.points[0].x = kProposalMarkupRoomPixels;
  EXPECT_FALSE(markup.Add(pin));
  pin = Pin();
  pin.text = "  \n";
  EXPECT_FALSE(markup.Add(pin));
  EXPECT_FALSE(fs::exists(sidecar_));
}

}  // namespace
}  // namespace yaze::editor
