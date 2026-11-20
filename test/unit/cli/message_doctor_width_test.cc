#include "cli/handlers/tools/message_doctor_commands.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "app/editor/message/message_data.h"

namespace yaze::cli {
namespace {

std::vector<uint8_t> Letters(int count) {
  return std::vector<uint8_t>(static_cast<size_t>(count), 0x00);
}

TEST(MessageDoctorWidthTest, TwentyOneCharactersPassAndTwentyTwoFail) {
  const std::vector<editor::DictionaryEntry> dictionary;
  MessageWidthLimits limits;
  EXPECT_TRUE(MeasureMessageBox(Letters(21), dictionary, limits).empty());
  const auto wide = MeasureMessageBox(Letters(22), dictionary, limits);
  ASSERT_EQ(wide.size(), 1u);
  EXPECT_FALSE(wide[0].page_overflow);
  EXPECT_EQ(wide[0].visible_chars, 22);
}

TEST(MessageDoctorWidthTest, LineCommandsOverflowAThreeLineBox) {
  std::vector<uint8_t> bytes = Letters(4);
  bytes.push_back(0x75);  // [2]
  bytes.insert(bytes.end(), 4, 0x00);
  bytes.push_back(0x76);  // [3]
  bytes.insert(bytes.end(), 4, 0x00);
  bytes.push_back(0x75);  // another [2] without [V] or [K]
  const auto issues = MeasureMessageBox(bytes, {}, MessageWidthLimits{});
  ASSERT_FALSE(issues.empty());
  EXPECT_TRUE(issues.back().page_overflow);
  EXPECT_GT(issues.back().page_lines, 3);
}

TEST(MessageDoctorWidthTest, DictionaryByteCountsExpandedText) {
  editor::DictionaryEntry entry;
  entry.Data = Letters(8);
  std::vector<uint8_t> bytes = {editor::DICTOFF};
  bytes.insert(bytes.end(), 14, 0x00);
  const auto issues = MeasureMessageBox(bytes, {entry}, MessageWidthLimits{});
  ASSERT_EQ(issues.size(), 1u);
  EXPECT_EQ(issues[0].visible_chars, 22);
}

TEST(MessageDoctorWidthTest, AsmRefsFlagOutOfRangeAndEmptyIds) {
  const auto dir =
      std::filesystem::temp_directory_path() / "yaze-message-doctor-asm";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  {
    std::ofstream file(dir / "story.asm");
    file << "LDA #$00FF\nSTA $1CF0\n\nLDA #$0002\nJSL ShowMessage\n";
  }
  const auto findings = ScanAsmMessageReferences(dir, 16, {2});
  std::filesystem::remove_all(dir);
  ASSERT_EQ(findings.size(), 2u);
  EXPECT_EQ(findings[0].id, "asm_message_out_of_range");
  EXPECT_EQ(findings[1].id, "asm_message_empty");
  EXPECT_EQ(findings[0].jump_target->kind, "message");
  EXPECT_EQ(findings[1].jump_target->id, 2);
}

}  // namespace
}  // namespace yaze::cli
