// Pins the dashboard's recent-editors parsing rules.
//
// The dashboard (the editor chooser reached on ROM load and via Ctrl+E) had no
// tests at all, and its recents parser carried two sentinel/bound bugs plus a
// failure mode where one malformed line truncated the rest of the list. These
// rules are cheap to get wrong again, so they are pinned here rather than left
// to a visual check — the parser is deliberately pure and static so none of
// this touches the user's real config directory.

#include <string>
#include <vector>

#include "app/editor/editor.h"
#include "app/editor/shell/windows/dashboard_panel.h"
#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

constexpr size_t kMax = 5;

std::vector<EditorType> Parse(const std::string& body, size_t max = kMax) {
  return DashboardPanel::ParseRecentEditors(body, max);
}

std::string Line(EditorType type) {
  return std::to_string(static_cast<int>(type)) + "\n";
}

TEST(DashboardRecentEditorsTest, RoundTripsInFileOrder) {
  const auto parsed =
      Parse(Line(EditorType::kOverworld) + Line(EditorType::kDungeon) +
            Line(EditorType::kGraphics));
  ASSERT_EQ(parsed.size(), 3u);
  EXPECT_EQ(parsed[0], EditorType::kOverworld);
  EXPECT_EQ(parsed[1], EditorType::kDungeon);
  EXPECT_EQ(parsed[2], EditorType::kGraphics);
}

// kUnknown is the sentinel the layout system keys on, not a selectable editor.
// The old lower bound was `type_int >= 0`, which admitted it.
TEST(DashboardRecentEditorsTest, RejectsTheUnknownSentinel) {
  const auto parsed =
      Parse(Line(EditorType::kUnknown) + Line(EditorType::kDungeon));
  ASSERT_EQ(parsed.size(), 1u);
  EXPECT_EQ(parsed[0], EditorType::kDungeon);
}

// kSettings is a real editor. The old upper bound was `type_int < kSettings`,
// which excluded it: Settings could never become a recent no matter how often
// it was opened.
TEST(DashboardRecentEditorsTest, AcceptsTheLastEditorType) {
  for (EditorType type : {EditorType::kSettings, kLastEditorType}) {
    const auto parsed = Parse(Line(type));
    ASSERT_EQ(parsed.size(), 1u);
    EXPECT_EQ(parsed[0], type);
  }
}

TEST(DashboardRecentEditorsTest, RejectsOutOfRangeValues) {
  const std::string body =
      "-1\n999\n" + std::to_string(static_cast<int>(kLastEditorType) + 1) +
      "\n" + Line(EditorType::kMusic);
  const auto parsed = Parse(body);
  ASSERT_EQ(parsed.size(), 1u);
  EXPECT_EQ(parsed[0], EditorType::kMusic);
}

// One bad line used to abandon every entry after it: std::stoi threw and a
// single try/catch around the whole loop swallowed the rest of the file.
TEST(DashboardRecentEditorsTest, AMalformedLineDropsOnlyThatLine) {
  const auto parsed = Parse(Line(EditorType::kOverworld) + "not-a-number\n" +
                            "\n" + Line(EditorType::kSprite));
  ASSERT_EQ(parsed.size(), 2u);
  EXPECT_EQ(parsed[0], EditorType::kOverworld);
  EXPECT_EQ(parsed[1], EditorType::kSprite);
}

// Recents are a set. A duplicated line must not consume two of the five slots.
TEST(DashboardRecentEditorsTest, DeduplicatesRepeatedEntries) {
  const auto parsed =
      Parse(Line(EditorType::kDungeon) + Line(EditorType::kDungeon) +
            Line(EditorType::kPalette));
  ASSERT_EQ(parsed.size(), 2u);
  EXPECT_EQ(parsed[0], EditorType::kDungeon);
  EXPECT_EQ(parsed[1], EditorType::kPalette);
}

TEST(DashboardRecentEditorsTest, StopsAtTheEntryCap) {
  const std::string body =
      Line(EditorType::kAssembly) + Line(EditorType::kDungeon) +
      Line(EditorType::kEmulator) + Line(EditorType::kGraphics) +
      Line(EditorType::kMusic) + Line(EditorType::kOverworld);
  const auto parsed = Parse(body, /*max=*/kMax);
  EXPECT_EQ(parsed.size(), kMax);
  EXPECT_EQ(parsed.back(), EditorType::kMusic);
}

TEST(DashboardRecentEditorsTest, EmptyBodyYieldsNoRecents) {
  EXPECT_TRUE(Parse("").empty());
  EXPECT_TRUE(Parse("\n\n\n").empty());
}

TEST(DashboardSnapshotHelpersTest, FormatsRomSizes) {
  EXPECT_EQ(DashboardPanel::FormatRomSize(0), "0 B");
  EXPECT_EQ(DashboardPanel::FormatRomSize(512), "512 B");
  EXPECT_EQ(DashboardPanel::FormatRomSize(2048), "2 KB");
  EXPECT_EQ(DashboardPanel::FormatRomSize(2u * 1024u * 1024u), "2.00 MB");
  EXPECT_EQ(DashboardPanel::FormatRomSize(4u * 1024u * 1024u), "4.00 MB");
}

TEST(DashboardSnapshotHelpersTest, TruncatesHashesAndExtractsBasenames) {
  EXPECT_EQ(DashboardPanel::ShortHash(""), "");
  EXPECT_EQ(DashboardPanel::ShortHash("abcd", 8), "abcd");
  EXPECT_EQ(
      DashboardPanel::ShortHash("9150cc3dbffa08bdb11059fb68fe0879b262ece9", 8),
      "9150cc3d");
  EXPECT_EQ(DashboardPanel::BasenameForDisplay(""), "");
  EXPECT_EQ(DashboardPanel::BasenameForDisplay("oos168.sfc"), "oos168.sfc");
  EXPECT_EQ(DashboardPanel::BasenameForDisplay("/tmp/project/Roms/oos168.sfc"),
            "oos168.sfc");
}

TEST(DashboardSnapshotHelpersTest, CleanProjectReportsNoAttentionItems) {
  DashboardSnapshot snap;
  snap.has_project = true;
  snap.has_rom = true;
  snap.project_yaze_version = "0.7.0";
  snap.running_yaze_version = "0.7.0";
  snap.expected_hash = "9150cc3dbffa08bdb11059fb68fe0879b262ece9";
  snap.actual_rom_sha1 = "9150cc3dbffa08bdb11059fb68fe0879b262ece9";
  snap.editor_lock_configured = true;
  snap.editor_lock_held = true;
  EXPECT_TRUE(DashboardPanel::BuildAttentionSummary(snap).empty());
  EXPECT_EQ(DashboardPanel::CountAttentionItems(snap), 0);
}

TEST(DashboardSnapshotHelpersTest, AggregatesActionableAttentionItems) {
  DashboardSnapshot snap;
  snap.has_project = true;
  snap.has_rom = true;
  snap.has_external_rom_conflict = true;
  snap.has_pending_write_confirm = true;
  snap.rom_hash_mismatch = true;
  snap.expected_hash = "9150cc3dbffa08bd";
  snap.actual_rom_sha1 = "deadbeefcafebabe";
  snap.project_yaze_version = "0.6.0";
  snap.running_yaze_version = "0.7.0";
  snap.has_unopted_expansions = true;
  snap.missing_files = {"Roms/oos168x.sym", "Data/missing.json"};
  snap.editor_lock_configured = true;
  snap.editor_lock_held = false;
  snap.editor_lock_path = "/tmp/bundle/.editor.lock";

  const auto items = DashboardPanel::BuildAttentionSummary(snap);
  EXPECT_EQ(items.size(), 7u);
  EXPECT_EQ(DashboardPanel::CountAttentionItems(snap), 7);
  EXPECT_NE(items[2].find("9150cc3d"), std::string::npos);
  EXPECT_NE(items[2].find("deadbeef"), std::string::npos);
  EXPECT_NE(items[5].find("2 missing project files"), std::string::npos);
  EXPECT_NE(items[6].find(".editor.lock"), std::string::npos);
}

TEST(DashboardSnapshotHelpersTest, SingleMissingFileUsesSpecificMessage) {
  DashboardSnapshot snap;
  snap.missing_files = {"Roms/oos168x.sym"};
  const auto items = DashboardPanel::BuildAttentionSummary(snap);
  ASSERT_EQ(items.size(), 1u);
  EXPECT_EQ(items[0], "Missing project file: Roms/oos168x.sym");
}

TEST(DashboardSnapshotHelpersTest, ComputesCompactEditorColumns) {
  EXPECT_EQ(
      DashboardPanel::ComputeCompactColumnCount(0.0f, 118.0f, 6.0f, 6, 12), 1);
  EXPECT_EQ(
      DashboardPanel::ComputeCompactColumnCount(320.0f, 118.0f, 6.0f, 6, 12),
      2);
  EXPECT_EQ(
      DashboardPanel::ComputeCompactColumnCount(520.0f, 118.0f, 6.0f, 6, 12),
      4);
  EXPECT_EQ(
      DashboardPanel::ComputeCompactColumnCount(900.0f, 118.0f, 6.0f, 6, 12),
      6);
  EXPECT_EQ(
      DashboardPanel::ComputeCompactColumnCount(900.0f, 118.0f, 6.0f, 6, 3), 3);
}

}  // namespace
}  // namespace yaze::editor
