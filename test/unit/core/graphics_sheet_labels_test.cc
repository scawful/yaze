#include "core/graphics_sheet_labels.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "core/project.h"
#include "unique_temp_path.h"

namespace yaze::core {
namespace {

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path);
  return std::string((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
}

project::YazeProject LoadProject(const std::string& body,
                                 const std::filesystem::path& path) {
  project::YazeProject project;
  EXPECT_TRUE(
      project.LoadFromString("[project]\nname=Labels\n\n" + body, path.string())
          .ok());
  return project;
}

TEST(GraphicsSheetLabelsTest, SheetLabelsRoundTripThroughTheProjectFile) {
  const auto path = test::UniqueTempPath("sheet_labels", ".yaze");
  auto project = LoadProject("", path);
  SetGraphicsSheetLabel(project, 0xC8, "Farore");
  SetGraphicsSheetLabel(project, 0x92, "Stalfos, Miri");
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0xC8), "Farore");

  project.filepath = path.string();
  ASSERT_TRUE(project.Save().ok());
  const std::string saved = ReadFile(path);
  EXPECT_NE(saved.find("[labels_graphics]"), std::string::npos) << saved;
  EXPECT_NE(saved.find("200=Farore"), std::string::npos) << saved;

  project::YazeProject reopened;
  ASSERT_TRUE(reopened.LoadFromString(saved, path.string()).ok());
  EXPECT_EQ(GetGraphicsSheetLabel(reopened, 0xC8), "Farore");
  EXPECT_EQ(GetGraphicsSheetLabel(reopened, 0x92), "Stalfos, Miri");
  std::filesystem::remove(path);

  SetGraphicsSheetLabel(project, 0xC8, "");
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0xC8), "");
}

TEST(GraphicsSheetLabelsTest, ImportsSpritesetCsvWithoutOverwriting) {
  const auto path = test::UniqueTempPath("sheet_labels_import", ".yaze");
  auto project = LoadProject("", path);
  SetGraphicsSheetLabel(project, 0x1F + 0x73, "My Stalfos sheet");
  const std::string csv =
      "ID,Usage,Slot 1,Slot 2,Slot 3,Slot 4\n"
      "0x09,,\"0x1F Stalfos, Miri\",0x49 Soldiers,0x55 Farore,\n"
      "0x0C,,0x00,0x43 Kydrog Cutscene,0x55 Farore,\n";

  EXPECT_EQ(ImportSpritesetSheetLabels(project, csv), 3);  // 0x49,0x55,0x43
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0x1F + 0x73), "My Stalfos sheet");
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0x55 + 0x73), "Farore");
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0x49 + 0x73), "Soldiers");

  EXPECT_EQ(ImportSpritesetSheetLabels(project, csv, /*overwrite=*/true), 4);
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0x1F + 0x73), "Stalfos, Miri");
}

TEST(GraphicsSheetLabelsTest,
     ImportsAbsoluteSheetIdsWithoutReplacingCustomNames) {
  const auto path = test::UniqueTempPath("label_set", ".yaze");
  auto project = LoadProject(
      "[labels_graphics]\n0xE0=My gate\n"
      "[labels_graphics_sheet]\n246=My bell\n",
      path);
  std::string text =
      "\xef\xbb\xbf[labels_graphics]\r\n# inventory\r\n; note\r\n";
  for (int id = 0; id < 255; ++id) {
    text += std::to_string(id) + "=Sheet " + std::to_string(id) + "\r\n";
  }
  const auto labels = ParseGraphicsSheetLabels(text);
  ASSERT_TRUE(labels.ok()) << labels.status();
  EXPECT_EQ(labels->size(), 255u);
  EXPECT_EQ(ImportGraphicsSheetLabels(project, *labels), 253);
  EXPECT_EQ(ImportGraphicsSheetLabels(project, *labels), 0);
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0), "Sheet 0");
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0xE0), "My gate");
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0xF6), "My bell");
  EXPECT_EQ(GetGraphicsSheetLabel(project, 0xFE), "Sheet 254");
  EXPECT_TRUE(GetGraphicsSheetLabel(project, 0xFF).empty());
  project.filepath = path.string();
  ASSERT_TRUE(project.Save().ok());
  project::YazeProject reopened;
  ASSERT_TRUE(reopened.LoadFromString(ReadFile(path), path.string()).ok());
  for (int id = 0; id < 255; ++id) {
    EXPECT_EQ(GetGraphicsSheetLabel(reopened, id),
              GetGraphicsSheetLabel(project, id));
  }
  std::filesystem::remove(path);
  SetGraphicsSheetLabel(reopened, 246, "");
  EXPECT_TRUE(GetGraphicsSheetLabel(reopened, 246).empty());
}

TEST(GraphicsSheetLabelsTest, InvalidSetDoesNotReturnPartialNames) {
  for (const auto* bad : {"0=Other", "00=Also zero", "255=Default", "-1=A",
                          "2=", "11=  ", "1oops=A", "0x41=Hex", "[labels_room]",
                          "[labels_graphics]", "missing equals"}) {
    EXPECT_FALSE(ParseGraphicsSheetLabels(
                     std::string("[labels_graphics]\n0=Cave\n") + bad)
                     .ok())
        << bad;
  }
  EXPECT_FALSE(
      ParseGraphicsSheetLabels("[project]\nname=Game\n[labels_graphics]\n0=A")
          .ok());
  EXPECT_FALSE(ParseGraphicsSheetLabels("[labels_graphics]\n# none").ok());
  EXPECT_FALSE(ParseGraphicsSheetLabels("not a sheet table").ok());
  auto csv = ParseGraphicsSheetLabels(
      "ID,Usage,Slot 1,Slot 2,Slot 3,Slot 4\n"
      "0x09,,0x1F Stalfos,0x49 Soldiers,0x55 Farore,\n");
  ASSERT_TRUE(csv.ok()) << csv.status();
  EXPECT_EQ(csv->at(0xC8), "Farore");
  EXPECT_EQ(csv->count(0x55), 0u);
}

TEST(GraphicsSheetLabelsTest, ResolvesBoundWorldAndKeepsUnstructuredNames) {
  const std::string names = "LW+SW:Docks / DW:Port / UW:Props / W4:Bell";
  EXPECT_EQ(GraphicsSheetLabelForWorld(names, 0), "Docks");
  EXPECT_EQ(GraphicsSheetLabelForWorld(names, 1), "Port");
  EXPECT_EQ(GraphicsSheetLabelForWorld(names, 2), "Docks");
  EXPECT_EQ(GraphicsSheetLabelForWorld(names, 3), "Props");
  EXPECT_EQ(GraphicsSheetLabelForWorld(names, 4), "Bell");
  EXPECT_EQ(GraphicsSheetLabelForWorld(names, -1), names);
  EXPECT_EQ(GraphicsSheetLabelForWorld("SW:Sky", 0), "");
  EXPECT_EQ(GraphicsSheetLabelForWorld("SW:Sky / Global:Goron", 1), "Goron");
  EXPECT_EQ(GraphicsSheetLabelForWorld("SW:Sky / Global:Goron", 2), "Sky");
  for (const auto* plain : {"Cliffs", "BG: walls / floors", "LW:Sky / custom",
                            "SW:First / SW:Second", "Unknown:Tiles", "UW:"}) {
    EXPECT_EQ(GraphicsSheetLabelForWorld(plain, 2), plain);
  }
}

TEST(GraphicsSheetLabelsTest, RomFallbackPrefersCanonicalOverLegacyType) {
  const auto path = test::UniqueTempPath("sheet_names", ".labels");
  {
    std::ofstream file(path);
    file << "[graphics]\n224=Gate\n[graphics_sheet]\n0xE0=Old\n0xF6=Wind\n";
  }
  project::ResourceLabelManager labels;
  ASSERT_TRUE(labels.LoadLabels(path.string()));
  std::filesystem::remove(path);
  EXPECT_EQ(GetGraphicsSheetLabel(labels, 0xE0), "Gate");
  EXPECT_EQ(GetGraphicsSheetLabel(labels, 0xF6), "Wind");
}

// yaze wrote spriteset 12 as "0x12"; those keys must come back as 12, not 18.
TEST(GraphicsSheetLabelsTest, MigratesOldGfxGroupLabelKeysInProjects) {
  const auto path = test::UniqueTempPath("label_migration", ".yaze");
  const auto project = LoadProject(
      "[labels_spriteset]\n"
      "0x12=Old twelve\n"
      "0x0C=Hex twelve\n"
      "18=Eighteen\n"
      "0x1F=Thirty-one\n"
      "0xZZ=Garbage kept\n\n"
      "[labels_blockset]\n"
      "0x3=Three\n\n"
      "[labels_room]\n"
      "0x12=Room hex key\n",
      path);
  const auto& spritesets = project.resource_labels.at("spriteset");
  EXPECT_EQ(spritesets.at("12"), "Old twelve");  // old format beats real hex
  EXPECT_EQ(spritesets.at("18"), "Eighteen");
  EXPECT_EQ(spritesets.at("31"), "Thirty-one");
  EXPECT_EQ(spritesets.at("0xZZ"), "Garbage kept");
  EXPECT_EQ(spritesets.count("0x12"), 0u);
  EXPECT_EQ(spritesets.size(), 4u);
  EXPECT_EQ(project.resource_labels.at("blockset").at("3"), "Three");
  // Other label types are not touched.
  EXPECT_EQ(project.resource_labels.at("room").at("0x12"), "Room hex key");
}

// The paletteset editor also wrote "0x" + decimal (paletteset 12 -> "0x12")
// and now uses decimal keys like the gfx group editor.
TEST(GraphicsSheetLabelsTest, MigratesOldPalettesetLabelKeys) {
  const auto path = test::UniqueTempPath("paletteset_labels", ".yaze");
  const auto project = LoadProject(
      "[labels_paletteset]\n"
      "0x12=Old twelve\n"
      "0x3=Three\n"
      "40=Forty\n",
      path);
  const auto& palettesets = project.resource_labels.at("paletteset");
  EXPECT_EQ(palettesets.at("12"), "Old twelve");
  EXPECT_EQ(palettesets.at("3"), "Three");
  EXPECT_EQ(palettesets.at("40"), "Forty");
  EXPECT_EQ(palettesets.size(), 3u);
}

TEST(GraphicsSheetLabelsTest, MigratesOldGfxGroupLabelKeysInRomLabelFiles) {
  const auto path = test::UniqueTempPath("rom_labels", ".labels");
  {
    std::ofstream file(path);
    file << "[spriteset]\n0x12=Old twelve\n[roomset]\n0x81=Roomset 81\n";
  }
  project::ResourceLabelManager labels;
  ASSERT_TRUE(labels.LoadLabels(path.string()));
  std::filesystem::remove(path);
  EXPECT_EQ(labels.GetLabel("spriteset", "12"), "Old twelve");
  EXPECT_EQ(labels.GetLabel("roomset", "81"), "Roomset 81");
}

}  // namespace
}  // namespace yaze::core
