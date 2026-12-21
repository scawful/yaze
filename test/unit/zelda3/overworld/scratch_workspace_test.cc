#include "zelda3/overworld/scratch_workspace.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/project.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"

namespace yaze::zelda3 {
namespace {

class Zelda3ScratchWorkspaceV2Test : public ::testing::Test {
 protected:
  void SetUp() override {
    static std::atomic<int> seq{0};
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    dir_ = std::filesystem::temp_directory_path() /
           ("yaze_z3_scratch_v2_" + std::to_string(stamp) + "_" +
            std::to_string(seq++));
    ASSERT_TRUE(std::filesystem::create_directories(dir_));
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  std::filesystem::path dir_;
};

TEST_F(Zelda3ScratchWorkspaceV2Test, PatternBookV2RoundTripPreservesAllFields) {
  ScratchWorkspace ws;
  ASSERT_TRUE(ws.Rename("MC Hyrule Castle ($0B)").ok());
  ASSERT_TRUE(ws.SetPageCategory("Castle").ok());
  ASSERT_TRUE(ws.Resize(3, 2).ok());
  ws.Clear(/*transparent=*/true);
  ASSERT_TRUE(ws.SetPagePreviewContext(0x0B, /*lock_preview_map=*/true,
                                       /*palette_override=*/0x02,
                                       {{5, 0x58}, {6, 0x5A}})
                  .ok());
  ASSERT_TRUE(
      ws.SetPageMetadata({"minish_cap", "kalyxo"}, "Literal MC portal kit")
          .ok());

  // Mix opaque Tile16 $000, $765, and transparent -1 cells.
  TileBrush brush;
  brush.width = 3;
  brush.height = 2;
  brush.tile_ids = {0x000, 0x765, TileBrush::kTransparentTile,
                    0x771, 0x781, TileBrush::kTransparentTile};
  ASSERT_TRUE(ws.Stamp(brush, 0, 0).ok());

  ScratchPatternAnnotation pat;
  pat.name = "mc_grand_portal";
  pat.role = "landmark";
  pat.x = 0;
  pat.y = 0;
  pat.width = 2;
  pat.height = 2;
  ASSERT_TRUE(ws.AddPattern(pat).ok());

  ScratchTileLabel lbl;
  lbl.tile_id = 0x765;
  lbl.name = "mc_portal_nw";
  lbl.category = "structure";
  ASSERT_TRUE(ws.SetTileLabel(lbl).ok());

  const auto json_path = dir_ / "scratch_sets.json";
  ws.MarkLoadedAsNew();
  ASSERT_TRUE(ws.Save(json_path).ok());

  // Verify exact schema on disk.
  std::ifstream in(json_path);
  const auto doc = nlohmann::json::parse(in);
  EXPECT_EQ(doc["schema"], ScratchWorkspace::kPatternBookSchemaV2);
  ASSERT_EQ(doc["sets"].size(), 1u);
  const auto& s0 = doc["sets"][0];
  EXPECT_EQ(s0["name"], "MC Hyrule Castle ($0B)");
  EXPECT_EQ(s0["category"], "Castle");
  EXPECT_EQ(s0["preview_map"], "0x0B");
  EXPECT_EQ(s0["lock_preview_map"], true);
  EXPECT_EQ(s0["palette_override"], "0x02");
  EXPECT_EQ(s0["gfx_slot_overrides"]["5"], "0x58");
  EXPECT_EQ(s0["gfx_slot_overrides"]["6"], "0x5A");
  EXPECT_EQ(s0["tiles_hex"][0][0], "0x000");
  EXPECT_EQ(s0["tiles_hex"][0][1], "0x765");
  EXPECT_EQ(s0["tiles_hex"][0][2], "-1");

  // Reopen directly via Load() and verify lossless round-trip.
  ScratchWorkspace reopened;
  ASSERT_TRUE(reopened.Load(json_path).ok());
  const auto& page = reopened.current();
  EXPECT_EQ(page.name, "MC Hyrule Castle ($0B)");
  EXPECT_EQ(page.category, "Castle");
  EXPECT_EQ(page.source_map, 0x0B);
  EXPECT_TRUE(page.lock_preview_map);
  EXPECT_EQ(page.EffectivePreviewMap(0x23), 0x0B);
  ASSERT_TRUE(page.palette_override.has_value());
  EXPECT_EQ(*page.palette_override, 0x02);
  EXPECT_EQ(page.gfx_slot_overrides.at(5), 0x58);
  EXPECT_EQ(page.gfx_slot_overrides.at(6), 0x5A);
  EXPECT_EQ(page.tile_data[0][0], 0x000);
  EXPECT_EQ(page.tile_data[1][0], 0x765);
  EXPECT_EQ(page.tile_data[2][0], TileBrush::kTransparentTile);
  ASSERT_EQ(page.patterns.size(), 1u);
  EXPECT_EQ(page.patterns[0].name, "mc_grand_portal");
  ASSERT_NE(reopened.FindTileLabel(0x765), nullptr);
  EXPECT_EQ(reopened.FindTileLabel(0x765)->name, "mc_portal_nw");
}

TEST_F(Zelda3ScratchWorkspaceV2Test, ImportLegacyRectangleTwiceAndReopen) {
  const char* old = R"({"version":1,"name":"Coast","width":3,"height":2,
      "tiles":[[0,1,2],[3,4,5]]})";
  ScratchWorkspace ws;
  ASSERT_TRUE(ws.ImportPatternBookJson(old).ok());
  const auto* coast = ws.FindPageByName("Coast");
  ASSERT_NE(coast, nullptr);
  ASSERT_TRUE(ws.Select(coast->id));
  const auto before = ws.state();
  const char* label = R"({"schema":"yaze.overworld_pattern_book.v1",
    "patterns":[{"page":"Coast","name":"Bend",
                 "rect":{"x":0,"y":0,"width":2,"height":2}}]})";
  ASSERT_TRUE(ws.ImportPatternBookJson(label).ok());
  const auto after = ws.state();
  ASSERT_TRUE(ws.ImportPatternBookJson(label).ok());
  EXPECT_EQ(after, ws.state());
  ASSERT_EQ(ws.current().patterns.size(), 1u);
  EXPECT_EQ(ws.current().PatternAsBrush(ws.current().patterns[0]).tile_ids,
            (std::vector<int>{0, 1, 3, 4}));
  ws.Restore(before);
  EXPECT_TRUE(ws.current().patterns.empty());
  ws.Restore(after);
  EXPECT_EQ(ws.current().tile_data, before.pages.back().tile_data);
  ws.MarkLoadedAsNew();
  const auto file = dir_ / "reusable.json";
  ASSERT_TRUE(ws.Save(file).ok());
  ScratchWorkspace cold;
  ASSERT_TRUE(cold.Load(file).ok());
  EXPECT_EQ(cold.current().name, "Coast");
  ASSERT_EQ(cold.current().patterns.size(), 1u);
  EXPECT_EQ(cold.current().patterns.front().name, "Bend");
  EXPECT_EQ(cold.current().AsBrush().tile_ids, ws.current().AsBrush().tile_ids);
}

TEST_F(Zelda3ScratchWorkspaceV2Test, ImportFlatBookKeepsEveryStampAndHole) {
  const char* old = R"({"schema":"yaze.overworld_pattern_book.v1",
    "patterns":[{"name":"First","tiles":[[0,1]]},
                {"name":"Next","x":3,"y":1,"tiles_hex":[["$042","-1"]]}]})";
  ScratchWorkspace ws;
  for (bool load : {false, true}) {
    ASSERT_TRUE((load ? ws.Parse(old) : ws.ImportPatternBookJson(old)).ok());
    const auto* page = ws.FindPageByName("Imported Patterns");
    ASSERT_NE(page, nullptr);
    ASSERT_EQ(page->patterns.size(), 2u);
    EXPECT_EQ(page->tile_data[0][0], 0);
    EXPECT_EQ(page->tile_data[2][0], TileBrush::kTransparentTile);
    EXPECT_EQ(page->PatternAsBrush(page->patterns.back()).tile_ids,
              (std::vector<int>{0x42, -1}));
  }
}

TEST_F(Zelda3ScratchWorkspaceV2Test, ImportConflictKeepsAllLocalWork) {
  ScratchWorkspace ws;
  ASSERT_TRUE(ws.ImportPatternBookJson(R"({
    "schema":"yaze.overworld_pattern_book.v2",
    "sets":[{"name":"Reef","tiles":[[12,13]],"width":1,"height":1}],
    "tile16_labels":{"0x00C":{"name":"Justin"}}})")
                  .ok());
  const auto before = ws.state();
  for (
      const auto* entry :
      {R"("sets":[{"name":"Added","tiles":[[7]]},{"name":"Reef","tiles":[[5]]}])",
       R"("tile16_labels":{"12":{"name":"Other"}})",
       R"("patterns":[{"name":"Missing","page":"No grid"}])",
       R"("patterns":[{"name":"One","tiles":[[1]]},{"name":"Two","tiles":[[2]]}])",
       R"("sets":[{"name":"Bad","tiles":[[1,2],[3]]}])",
       R"("sets":[{"name":"Bad","tiles":[[1]],"tiles_hex":[["0x002"]]}])",
       R"("sets":[{"name":"Bad","tiles":[[65536]]}])",
       R"("patterns":[{"name":"Bad","x":31,"tiles":[[1,2]]}])"}) {
    const auto status = ws.ImportPatternBookJson(
        std::string(R"({"schema":"yaze.overworld_pattern_book.v2",)") + entry +
        "}");
    EXPECT_FALSE(status.ok()) << entry;
    EXPECT_EQ(before, ws.state()) << entry;
  }
  ScratchWorkspace restored;
  ASSERT_TRUE(restored.Parse(ws.ExportPatternBookJson()).ok());
  const auto* page = restored.FindPageByName("Reef");
  ASSERT_NE(page, nullptr);
  EXPECT_EQ(page->width, 1);
  EXPECT_EQ(page->tile_data[1][0], 13);
  ASSERT_NE(restored.FindTileLabel(12), nullptr);
  EXPECT_EQ(restored.FindTileLabel(12)->name, "Justin");
}

TEST_F(Zelda3ScratchWorkspaceV2Test, ImportsLegacyPatternBookV1Cleanly) {
  const std::string v1_json = R"({
    "schema": "yaze.overworld_pattern_book.v1",
    "tile16_labels": {
      "0x041": {"id": 65, "name": "sand_tl", "category": "sand"}
    },
    "layouts": [{
      "name": "Legacy Coast",
      "width": 2,
      "height": 2,
      "source_map": "0xA3",
      "tiles": [[65, 66], [67, 68]]
    }],
    "patterns": [{
      "name": "coast_corner",
      "role": "corner",
      "page": "Legacy Coast",
      "rect": {"x": 0, "y": 0, "width": 2, "height": 2}
    }]
  })";
  ScratchWorkspace ws;
  ASSERT_TRUE(ws.ImportPatternBookJson(v1_json).ok());
  const auto* page = ws.FindPageByName("Legacy Coast");
  ASSERT_NE(page, nullptr);
  EXPECT_EQ(page->source_map, 0xA3);
  EXPECT_EQ(page->tile_data[0][0], 65);
  EXPECT_EQ(page->tile_data[1][1], 68);
  ASSERT_EQ(page->patterns.size(), 1u);
  EXPECT_EQ(page->patterns[0].name, "coast_corner");
}

TEST_F(Zelda3ScratchWorkspaceV2Test, AutoPacksMultipleStampsIntoActivePage) {
  ScratchWorkspace ws;
  ASSERT_TRUE(ws.Resize(4, 4).ok());

  TileBrush b1{2, 2, {0x100, 0x101, 0x102, 0x103}};
  TileBrush b2{2, 2, {0x200, 0x201, 0x202, 0x203}};
  TileBrush b3{3, 2, {0x300, 0x301, 0x302, 0x303, 0x304, 0x305}};

  auto p1 = ws.CaptureIntoCurrentPage(b1, "stamp_a", "landmark");
  ASSERT_TRUE(p1.ok()) << p1.status();
  EXPECT_EQ(*p1, std::make_pair(0, 0));

  auto p2 = ws.CaptureIntoCurrentPage(b2, "stamp_b", "landmark");
  ASSERT_TRUE(p2.ok()) << p2.status();
  EXPECT_EQ(*p2, std::make_pair(2, 0));

  auto p3 = ws.CaptureIntoCurrentPage(b3, "stamp_c", "landmark");
  ASSERT_TRUE(p3.ok()) << p3.status();
  EXPECT_EQ(*p3, std::make_pair(0, 2));

  EXPECT_EQ(ws.current().patterns.size(), 3u);
  EXPECT_EQ(ws.current().tile_data[0][0], 0x100);
  EXPECT_EQ(ws.current().tile_data[2][0], 0x200);
  EXPECT_EQ(ws.current().tile_data[0][2], 0x300);
  EXPECT_EQ(ws.current().tile_data[3][2], TileBrush::kTransparentTile);
}

TEST_F(Zelda3ScratchWorkspaceV2Test, SupportsUpTo128Pages) {
  EXPECT_EQ(ScratchWorkspace::kMaxPages, 128u);
  ScratchWorkspace ws;
  for (size_t i = 1; i < 40; ++i) {
    ASSERT_TRUE(ws.AddPage().ok());
  }
  EXPECT_EQ(ws.state().pages.size(), 40u);
}

TEST_F(Zelda3ScratchWorkspaceV2Test,
       EmptyPageRoundTripsAsTransparentAndUnused) {
  ScratchWorkspace ws;
  ASSERT_TRUE(ws.Rename("Fresh Empty Set").ok());
  EXPECT_FALSE(ws.current().in_use);

  const auto json_path = dir_ / "empty_sets.json";
  ws.MarkLoadedAsNew();
  ASSERT_TRUE(ws.Save(json_path).ok());

  std::ifstream in(json_path);
  const auto doc = nlohmann::json::parse(in);
  ASSERT_EQ(doc["sets"].size(), 1u);
  EXPECT_EQ(doc["sets"][0]["in_use"], false);
  EXPECT_EQ(doc["sets"][0]["tiles_hex"][0][0], "-1");

  ScratchWorkspace reopened;
  ASSERT_TRUE(reopened.Load(json_path).ok());
  EXPECT_FALSE(reopened.current().in_use);
  EXPECT_EQ(reopened.current().tile_data[0][0], TileBrush::kTransparentTile);
}

TEST_F(Zelda3ScratchWorkspaceV2Test,
       PatternOnlyV2SetStampsNestedPatternTilesHex) {
  const std::string json_str = R"({
    "schema": "yaze.overworld_pattern_book.v2",
    "sets": [{
      "name": "Pattern-Only Set",
      "category": "Castle",
      "preview_map": "0x0B",
      "width": 4,
      "height": 4,
      "patterns": [
        {
          "name": "p1",
          "role": "landmark",
          "rect": {"x": 0, "y": 0, "width": 2, "height": 1},
          "tiles_hex": [["0x765", "0x771"]]
        },
        {
          "name": "p2",
          "role": "landmark",
          "rect": {"x": 0, "y": 2, "width": 2, "height": 1},
          "tiles_hex": [["0x786", "-1"]]
        }
      ]
    }]
  })";
  ScratchWorkspace ws;
  ASSERT_TRUE(ws.Parse(json_str).ok());
  const auto* page = ws.FindPageByName("Pattern-Only Set");
  ASSERT_NE(page, nullptr);
  EXPECT_TRUE(page->in_use);
  EXPECT_EQ(page->tile_data[0][0], 0x765);
  EXPECT_EQ(page->tile_data[1][0], 0x771);
  EXPECT_EQ(page->tile_data[0][2], 0x786);
  EXPECT_EQ(page->tile_data[1][2], TileBrush::kTransparentTile);
}

TEST_F(Zelda3ScratchWorkspaceV2Test,
       ProjectOverworldScratchPathResolvesAndSaves) {
  project::YazeProject proj;
  proj.name = "TestProj";
  proj.filepath = (dir_ / "project.yaze").string();
  proj.code_folder = "source-native";

  // Default under code_folder/Overworld/scratch_sets.json
  EXPECT_EQ(std::filesystem::path(proj.OverworldScratchPath()).filename(),
            "scratch_sets.json");

  // Explicit [files] overworld_scratch override
  proj.overworld_scratch = "custom/my_scratch.json";
  EXPECT_EQ(std::filesystem::path(proj.OverworldScratchPath()).filename(),
            "my_scratch.json");
}

}  // namespace
}  // namespace yaze::zelda3
