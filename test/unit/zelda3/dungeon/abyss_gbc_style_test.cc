#include "zelda3/dungeon/abyss_gbc_style.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/compression.h"

namespace yaze::zelda3::abyss_gbc {
namespace {

// Two styles; "house" has no more_rooms key, to cover the insert path.
constexpr char kStyles[] = R"({
  "schema_version": 1,
  "description": "test",
  "styles": [
    {
      "name": "onox",
      "notes": "keep me",
      "rooms": ["0x00C", "0x01C"],
      "more_rooms": ["0x07B"]
    },
    {
      "name": "house",
      "rooms": ["0x104"]
    }
  ]
}
)";

// A unique directory per test case: ctest runs cases in parallel processes.
class AbyssGbcTempDir {
 public:
  AbyssGbcTempDir() {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    path_ =
        std::filesystem::temp_directory_path() /
        absl::StrFormat(
            "yaze_abyss_gbc_%s_%s_%d", info->test_suite_name(), info->name(),
            std::chrono::steady_clock::now().time_since_epoch().count());
    std::filesystem::create_directories(path_);
  }
  ~AbyssGbcTempDir() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

void WriteFile(const std::filesystem::path& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

TEST(AbyssGbcRoomIdTest, ParsesHexAndDecimalForms) {
  EXPECT_EQ(*ParseRoomId("0x01F"), 0x1F);
  EXPECT_EQ(*ParseRoomId("$1F"), 0x1F);
  EXPECT_EQ(*ParseRoomId("1f"), 0x1F);
  EXPECT_EQ(*ParseRoomId(" 0x012 "), 0x12);
  EXPECT_EQ(*ParseRoomId("#31"), 31);
  EXPECT_FALSE(ParseRoomId("").ok());
  EXPECT_FALSE(ParseRoomId("0xZZ").ok());
  EXPECT_FALSE(ParseRoomId("#3a").ok());
  EXPECT_EQ(FormatRoomId(0x1F), "0x01F");
  EXPECT_EQ(FormatRoomId(0x104), "0x104");
}

TEST(AbyssGbcStyleConfigTest, ParsesStylesAndAssignments) {
  auto config = StyleConfig::Parse(kStyles);
  ASSERT_TRUE(config.ok()) << config.status();
  ASSERT_EQ(config->styles().size(), 2u);
  EXPECT_EQ(config->styles()[0].style_id, 1);
  EXPECT_EQ(config->styles()[1].style_id, 2);

  auto voter = config->StyleForRoom(0x01C);
  ASSERT_NE(voter.style, nullptr);
  EXPECT_EQ(voter.style->name, "onox");
  EXPECT_TRUE(voter.voter);

  auto drawer = config->StyleForRoom(0x07B);
  ASSERT_NE(drawer.style, nullptr);
  EXPECT_FALSE(drawer.voter);

  EXPECT_EQ(config->StyleForRoom(0x012).style, nullptr);
  EXPECT_EQ(config->FindStyle("nope"), nullptr);
}

TEST(AbyssGbcStyleConfigTest, RejectsInvalidFiles) {
  EXPECT_FALSE(StyleConfig::Parse("not json").ok());
  EXPECT_FALSE(
      StyleConfig::Parse(R"({"schema_version": 2, "styles": []})").ok());
  // A room may belong to one style only.
  EXPECT_FALSE(StyleConfig::Parse(R"({"schema_version": 1, "styles": [
      {"name": "a", "rooms": ["0x001"]},
      {"name": "b", "rooms": ["0x002"], "more_rooms": ["0x001"]}]})")
                   .ok());
  EXPECT_FALSE(StyleConfig::Parse(R"({"schema_version": 1, "styles": [
      {"name": "a", "rooms": ["0x001"]},
      {"name": "a", "rooms": ["0x002"]}]})")
                   .ok());
  EXPECT_FALSE(StyleConfig::Parse(R"({"schema_version": 1, "styles": [
      {"name": "a", "rooms": ["0x200"]}]})")
                   .ok());
  EXPECT_FALSE(StyleConfig::Parse(R"({"schema_version": 1, "styles": [
      {"name": "a", "rooms": []}]})")
                   .ok());
}

TEST(AbyssGbcSetRoomStyleTest, AddsNewRoomToMoreRoomsAndKeepsOtherBytes) {
  bool changed = false;
  auto out =
      SetRoomStyleInText(kStyles, 0x01F, "house", /*voter=*/false, &changed);
  ASSERT_TRUE(out.ok()) << out.status();
  EXPECT_TRUE(changed);
  // more_rooms was missing for "house"; it is inserted after "rooms".
  EXPECT_NE(out->find(R"("rooms": ["0x104"],)"), std::string::npos) << *out;
  EXPECT_NE(out->find(R"("more_rooms": ["0x01F"])"), std::string::npos) << *out;
  // Untouched parts keep their exact text.
  EXPECT_NE(out->find(R"("notes": "keep me")"), std::string::npos);
  EXPECT_NE(out->find(R"("description": "test")"), std::string::npos);

  auto config = StyleConfig::Parse(*out);
  ASSERT_TRUE(config.ok());
  auto assignment = config->StyleForRoom(0x01F);
  ASSERT_NE(assignment.style, nullptr);
  EXPECT_EQ(assignment.style->name, "house");
  EXPECT_FALSE(assignment.voter);
}

TEST(AbyssGbcSetRoomStyleTest, MovesRoomBetweenStylesAndLists) {
  auto out = SetRoomStyleInText(kStyles, 0x07B, "house", /*voter=*/true);
  ASSERT_TRUE(out.ok()) << out.status();
  auto config = StyleConfig::Parse(*out);
  ASSERT_TRUE(config.ok());
  auto assignment = config->StyleForRoom(0x07B);
  ASSERT_NE(assignment.style, nullptr);
  EXPECT_EQ(assignment.style->name, "house");
  EXPECT_TRUE(assignment.voter);
  EXPECT_TRUE(config->FindStyle("onox")->more_rooms.empty());

  // Voter -> non-voter inside the same style.
  auto demoted = SetRoomStyleInText(kStyles, 0x00C, "onox", /*voter=*/false);
  ASSERT_TRUE(demoted.ok()) << demoted.status();
  auto after = StyleConfig::Parse(*demoted);
  ASSERT_TRUE(after.ok());
  EXPECT_FALSE(after->StyleForRoom(0x00C).voter);
  EXPECT_EQ(after->StyleForRoom(0x00C).style->name, "onox");
}

TEST(AbyssGbcSetRoomStyleTest, ClearsRoomWithEmptyStyle) {
  auto out = SetRoomStyleInText(kStyles, 0x07B, "", /*voter=*/false);
  ASSERT_TRUE(out.ok()) << out.status();
  auto config = StyleConfig::Parse(*out);
  ASSERT_TRUE(config.ok());
  EXPECT_EQ(config->StyleForRoom(0x07B).style, nullptr);
}

TEST(AbyssGbcSetRoomStyleTest, NoChangeReturnsSameText) {
  bool changed = true;
  auto out =
      SetRoomStyleInText(kStyles, 0x07B, "onox", /*voter=*/false, &changed);
  ASSERT_TRUE(out.ok());
  EXPECT_FALSE(changed);
  EXPECT_EQ(*out, kStyles);

  auto cleared = SetRoomStyleInText(kStyles, 0x012, "", false, &changed);
  ASSERT_TRUE(cleared.ok());
  EXPECT_FALSE(changed);
}

TEST(AbyssGbcSetRoomStyleTest, RefusesUnknownStyleAndLastVoter) {
  auto unknown = SetRoomStyleInText(kStyles, 0x01F, "glacia", false);
  EXPECT_EQ(unknown.status().code(), absl::StatusCode::kNotFound);

  // 0x104 is the only voter of "house"; the palette would have no source.
  auto last = SetRoomStyleInText(kStyles, 0x104, "", false);
  EXPECT_EQ(last.status().code(), absl::StatusCode::kFailedPrecondition);

  auto range = SetRoomStyleInText(kStyles, kRoomCount, "house", false);
  EXPECT_EQ(range.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST(AbyssGbcSetRoomStyleTest, LastExpandedRoomRoundTrips) {
  auto text = SetRoomStyleInText(kStyles, 0x13f, "house", false);
  ASSERT_TRUE(text.ok()) << text.status();
  auto parsed = StyleConfig::Parse(*text);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_NE(parsed->StyleForRoom(0x13f).style, nullptr);
  EXPECT_EQ(parsed->StyleForRoom(0x13f).style->name, "house");
  EXPECT_FALSE(ParseRoomId("#9999999999999999999999999").ok());
}

TEST(AbyssGbcSetRoomStyleTest, FileEditWritesOnlyOnChange) {
  AbyssGbcTempDir dir;
  const auto path = dir.path() / kStylesFileName;
  WriteFile(path, kStyles);

  auto wrote = SetRoomStyleInFile(path, 0x01F, "house", false);
  ASSERT_TRUE(wrote.ok()) << wrote.status();
  EXPECT_TRUE(*wrote);
  auto config = StyleConfig::LoadFile(path);
  ASSERT_TRUE(config.ok());
  EXPECT_EQ(config->StyleForRoom(0x01F).style->name, "house");
  EXPECT_FALSE(std::filesystem::exists(path.string() + ".yaze-tmp"));

  auto again = SetRoomStyleInFile(path, 0x01F, "house", false);
  ASSERT_TRUE(again.ok());
  EXPECT_FALSE(*again);
}

std::string PaletteWordsJson(int count) {
  std::string out = "[";
  for (int i = 0; i < count; ++i) {
    out +=
        absl::StrFormat("%s\"%04X\"", i == 0 ? "" : ", ", (i * 0x111) & 0x7FFF);
  }
  return out + "]";
}

TEST(AbyssGbcCoverageTest, ReportsDriftAgainstStylesJson) {
  auto config = StyleConfig::Parse(kStyles);
  ASSERT_TRUE(config.ok());
  auto coverage = Coverage::Parse(absl::StrFormat(R"({"styles": {
      "onox": {"rooms": ["0C", "1C", "7B"], "palette_words": %s},
      "house": {"rooms": ["104", "1F"], "palette_words": %s}}})",
                                                  PaletteWordsJson(90),
                                                  PaletteWordsJson(90)));
  ASSERT_TRUE(coverage.ok()) << coverage.status();
  ASSERT_NE(coverage->FindStyle("house"), nullptr);
  EXPECT_EQ(coverage->FindStyle("house")->palette_words.size(), 90u);

  const auto drift = CoverageDrift(*config, *coverage);
  ASSERT_EQ(drift.size(), 1u);
  EXPECT_EQ(drift[0], "0x01F: styles.json=none, coverage.json=house");
}

TEST(AbyssGbcStyleViewTest, BuildsSheetsAndPaletteFromGeneratedData) {
  AbyssGbcTempDir dir;
  std::vector<uint8_t> sheet(kSheet3bppBytes);
  for (size_t i = 0; i < sheet.size(); ++i) {
    sheet[i] = static_cast<uint8_t>((i * 37) ^ (i >> 3));
  }
  int packed_size = 0;
  auto packed = gfx::HyruleMagicCompress(
      sheet.data(), static_cast<int>(sheet.size()), &packed_size, /*flag=*/0);
  packed.resize(packed_size);
  WriteFile(dir.path() / "house.0E.lz2",
            std::string(packed.begin(), packed.end()));

  auto coverage = Coverage::Parse(absl::StrFormat(R"({"styles": {
      "house": {"rooms": ["104"], "palette_words": %s, "sheets": {
        "0E": {"slot": 3, "remapped": true, "stream": "house.0E"},
        "0F": {"slot": 4, "remapped": false}}}}})",
                                                  PaletteWordsJson(90)));
  ASSERT_TRUE(coverage.ok()) << coverage.status();

  auto view = BuildStyleView(dir.path(), *coverage->FindStyle("house"));
  ASSERT_TRUE(view.ok()) << view.status();
  EXPECT_EQ(view->style_name, "house");
  ASSERT_EQ(view->palette.size(), static_cast<size_t>(kPaletteWordCount));
  EXPECT_EQ(view->palette[1].snes(), 0x111);
  EXPECT_EQ(view->palette[89].snes(), (89 * 0x111) & 0x7FFF);

  // Only the remapped sheet is substituted, decoded to 8bpp.
  ASSERT_EQ(view->sheet_overrides.size(), 1u);
  ASSERT_EQ(view->sheet_overrides.count(0x0E), 1u);
  auto expected = gfx::SnesTo8bppSheet(std::span<const uint8_t>(sheet), 3);
  expected.resize(kSheet8bppBytes, 0);
  EXPECT_EQ(view->sheet_overrides.at(0x0E), expected);
}

TEST(AbyssGbcStyleViewTest, ReportsMissingStreamAndBadPalette) {
  AbyssGbcTempDir dir;
  CoverageStyle style;
  style.name = "house";
  style.palette_words.assign(kPaletteWordCount, 0);
  style.sheets.push_back({0x0E, 3, true, "house.0E"});
  EXPECT_EQ(BuildStyleView(dir.path(), style).status().code(),
            absl::StatusCode::kNotFound);

  style.palette_words.resize(12);
  EXPECT_EQ(BuildStyleView(dir.path(), style).status().code(),
            absl::StatusCode::kFailedPrecondition);
}

}  // namespace
}  // namespace yaze::zelda3::abyss_gbc
