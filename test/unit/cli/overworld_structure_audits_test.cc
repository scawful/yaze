#include "cli/handlers/game/overworld_structure_audits.h"

#include <string>

#include <gtest/gtest.h>

#include "cli/service/command_registry.h"

namespace yaze::cli::handlers {
namespace {

MapGrid Grid(int map_id, uint16_t fill = 0x111) {
  MapGrid map;
  map.map_id = map_id;
  map.cells.assign(kOwMapCells, fill);
  return map;
}

void Put(MapGrid* map, int x, int y, uint16_t tile) {
  map->cells[static_cast<size_t>(y * kOwMapSide + x)] = tile;
}

int CountKind(const GrammarReport& report, const std::string& kind) {
  int count = 0;
  for (const GrammarFinding& finding : report.findings) {
    if (finding.kind == kind)
      ++count;
  }
  return count;
}

const GrammarFinding* FindKind(const GrammarReport& report,
                               const std::string& kind) {
  for (const GrammarFinding& finding : report.findings) {
    if (finding.kind == kind)
      return &finding;
  }
  return nullptr;
}

TEST(OverworldStructureAuditTest, CommandsAreRegistered) {
  auto& registry = CommandRegistry::Instance();
  EXPECT_TRUE(registry.HasCommand("overworld-sky-cliff-rim-grammar"));
  EXPECT_TRUE(registry.HasCommand("overworld-waterfall-anatomy"));
  EXPECT_TRUE(registry.HasCommand("overworld-water-edge-silhouette"));
  EXPECT_TRUE(registry.HasCommand("overworld-sheet-context-tile-leak"));
}

TEST(OverworldStructureAuditTest, SkyRimInterruptAndOrphanVanilla) {
  MapGrid map = Grid(0x8C);
  Put(&map, 5, 10, kSkyCap);
  Put(&map, 5, 11, kSkyFlatFillA);
  Put(&map, 5, 12, kSkyRimWest);
  Put(&map, 6, 10, 0x0C8);
  Put(&map, 6, 11, kSkyRimWest);
  Put(&map, 8, 10, 0x0C7);
  Put(&map, 8, 11, kSkyRimEast);

  std::set<uint32_t> pages;
  pages.insert(PageTileKey(0x8C, 0x0C7));

  const GrammarReport report = AuditSkyCliffRim({map}, pages, {});
  EXPECT_EQ(CountKind(report, "rim_interrupted"), 1);
  const GrammarFinding* rim = FindKind(report, "rim_interrupted");
  ASSERT_NE(rim, nullptr);
  EXPECT_EQ(rim->x, 5);
  EXPECT_EQ(rim->y, 11);
  EXPECT_EQ(rim->tile, kSkyFlatFillA);

  EXPECT_EQ(CountKind(report, "orphan_vanilla"), 1);
  const GrammarFinding* orphan = FindKind(report, "orphan_vanilla");
  ASSERT_NE(orphan, nullptr);
  EXPECT_EQ(orphan->x, 6);
  EXPECT_EQ(orphan->y, 10);
  EXPECT_EQ(orphan->tile, 0x0C8);
}

TEST(OverworldStructureAuditTest, WaterfallCrestStubAndDrySplash) {
  MapGrid map = Grid(0x98);
  Put(&map, 3, 24, kOpenWaterA);
  Put(&map, 3, 25, kFallBodyA);
  Put(&map, 3, 26, kOpenWaterB);
  Put(&map, 4, 10, kFallBodyB);
  Put(&map, 4, 11, 0x100);
  Put(&map, 5, 14, kDryCliffA);
  Put(&map, 5, 15, kFallSplashA);
  // A crested column that continues into water is quiet.
  Put(&map, 6, 8, kFallCrest);
  Put(&map, 6, 9, kFallBodyA);
  Put(&map, 6, 10, kOpenWaterB);

  const GrammarReport report = AuditWaterfallAnatomy({map}, {});
  EXPECT_EQ(CountKind(report, "crestless_top"), 1);
  EXPECT_EQ(FindKind(report, "crestless_top")->x, 3);
  EXPECT_EQ(FindKind(report, "crestless_top")->y, 25);
  EXPECT_EQ(CountKind(report, "orphan_stub"), 1);
  EXPECT_EQ(FindKind(report, "orphan_stub")->x, 4);
  EXPECT_EQ(FindKind(report, "orphan_stub")->y, 10);
  EXPECT_EQ(CountKind(report, "dry_cliff_splash"), 1);
  EXPECT_EQ(FindKind(report, "dry_cliff_splash")->y, 15);
}

TEST(OverworldStructureAuditTest, WaterEdgeWaveSpeckleAndSeam) {
  MapGrid north = Grid(0x99, kOpenWaterA);
  MapGrid south = Grid(0xA1, kOpenWaterA);
  Put(&north, 3, 22, kSouthWave);
  Put(&north, 3, 21, 0x111);
  Put(&north, 20, 10, kWaterSpeckleA);
  for (int x = 4; x <= 9; ++x) {
    Put(&north, x, 30, kWaveNorth);
    Put(&north, x, 31, kSouthWave);
    Put(&south, x, 0, kOpenWaterA);
  }
  // A real south wave stays quiet, and a matching seam stays quiet.
  Put(&north, 2, 4, kWaveNorth);
  Put(&north, 2, 5, kSouthWave);
  Put(&north, 2, 6, kWaveSouth);
  Put(&north, 12, 31, kOpenWaterB);
  Put(&south, 12, 0, kOpenWaterB);

  const GrammarReport report = AuditWaterEdgeSilhouette({north, south}, {});
  EXPECT_EQ(CountKind(report, "diagonal_staircase"), 1);
  EXPECT_EQ(FindKind(report, "diagonal_staircase")->x, 3);
  EXPECT_EQ(FindKind(report, "diagonal_staircase")->y, 22);
  EXPECT_EQ(CountKind(report, "speckle"), 1);
  const GrammarFinding* speckle = FindKind(report, "speckle");
  ASSERT_NE(speckle, nullptr);
  EXPECT_EQ(speckle->tile, kWaterSpeckleA);
  EXPECT_EQ(speckle->x, 20);
  EXPECT_EQ(speckle->y, 10);

  EXPECT_EQ(CountKind(report, "seam_mismatch"), 6);
  const GrammarFinding* seam = nullptr;
  for (const GrammarFinding& finding : report.findings) {
    if (finding.kind == "seam_mismatch" && finding.x == 4)
      seam = &finding;
  }
  ASSERT_NE(seam, nullptr);
  EXPECT_EQ(seam->map_id, 0x99);
  EXPECT_EQ(seam->neighbor_map, 0xA1);
  EXPECT_EQ(seam->edge, "south");
  EXPECT_EQ(seam->y, 31);
  EXPECT_EQ(seam->tile, kSouthWave);
  EXPECT_EQ(seam->neighbor_tile, kOpenWaterA);
}

TEST(OverworldStructureAuditTest, SheetLeakUsesTheMajorityContext) {
  MapGrid home = Grid(0xB0, 0);
  MapGrid leak = Grid(0xB2, 0);
  home.area_palette = 3;
  leak.area_palette = 1;
  home.static_graphics[5] = 0x32;
  leak.static_graphics[5] = 0x48;
  for (int i = 0; i < 20; ++i)
    Put(&home, i, 2, 0x3A6);
  Put(&leak, 1, 2, 0x3A6);
  Put(&leak, 2, 2, 0x3A6);

  SheetLeakCatalog catalog;
  catalog.base.assign(0x3A7, {});
  catalog.base[0x3A6].mask = static_cast<uint8_t>(1 << 5);

  GrammarOptions options;
  options.world = 2;
  const GrammarReport report =
      AuditSheetContextLeaks({home, leak}, catalog, options);
  ASSERT_EQ(report.findings.size(), 2u);
  for (const GrammarFinding& finding : report.findings) {
    EXPECT_EQ(finding.kind, "sheet_and_palette");
    EXPECT_EQ(finding.map_id, 0xB2);
    EXPECT_EQ(finding.tile, 0x3A6);
    EXPECT_EQ(finding.slot, 5);
    EXPECT_EQ(finding.home_sheet, 0x32);
    EXPECT_EQ(finding.here_sheet, 0x48);
    EXPECT_EQ(finding.home_palette, 3);
    EXPECT_EQ(finding.here_palette, 1);
  }
}

}  // namespace
}  // namespace yaze::cli::handlers
