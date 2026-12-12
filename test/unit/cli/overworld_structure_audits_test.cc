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
  EXPECT_TRUE(registry.HasCommand("overworld-placement-audit"));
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

TEST(OverworldStructureAuditTest, PlacementAuditFlagsGroundHazardsAndOob) {
  MapGrid map = Grid(0x2D, 0x010);
  Put(&map, 5, 5, 0x020);   // solid tree/cliff (4/4)
  Put(&map, 6, 5, 0x021);   // solid edge (2/4)
  Put(&map, 7, 5, 0x030);   // deep water
  Put(&map, 8, 5, 0x040);   // pit
  Put(&map, 9, 5, 0x050);   // jump ledge
  Put(&map, 10, 5, 0x060);  // interactive blocker (bush/sign)
  Put(&map, 11, 5, 0x070);  // doorway threshold (0x27)
  // Isolated 1x1 walkable pocket surrounded by solid tiles at (20, 20).
  Put(&map, 20, 19, 0x020);
  Put(&map, 20, 21, 0x020);
  Put(&map, 19, 20, 0x020);
  Put(&map, 21, 20, 0x020);

  Tile16CollisionCatalog catalog;
  catalog.base_quadrants.assign(0x080, {0x00, 0x00, 0x00, 0x00});
  catalog.base_quadrants[0x020] = {0x01, 0x01, 0x01, 0x01};
  catalog.base_quadrants[0x021] = {0x01, 0x01, 0x00, 0x00};
  catalog.base_quadrants[0x030] = {0x08, 0x08, 0x08, 0x08};
  catalog.base_quadrants[0x040] = {0x20, 0x20, 0x20, 0x20};
  catalog.base_quadrants[0x050] = {0x28, 0x28, 0x28, 0x28};
  catalog.base_quadrants[0x060] = {0x50, 0x50, 0x50, 0x50};
  catalog.base_quadrants[0x070] = {0x27, 0x27, 0x01, 0x01};

  const std::vector<SpritePlacementInput> sprites = {
      {0x2D, 32, 32, 1, 0, 2, 2, 0x52},    // open grass -> ok
      {0x2D, 32, 32, 1, 1, 5, 5, 0x52},    // solid_embedded -> error
      {0x2D, 32, 32, 1, 2, 6, 5, 0x52},    // solid_edge -> warning
      {0x2D, 32, 32, 1, 3, 7, 5, 0x52},    // deep_water -> error
      {0x2D, 32, 32, 1, 4, 8, 5, 0x52},    // pit -> error
      {0x2D, 32, 32, 1, 5, 9, 5, 0x52},    // ledge -> error
      {0x2D, 32, 32, 1, 6, 10, 5, 0x52},   // interactive_blocker -> warning
      {0x2D, 32, 32, 1, 7, 11, 5, 0x52},   // doorway -> ok
      {0x2D, 32, 32, 1, 8, 20, 20, 0x52},  // trapped pocket -> warning
      {0x2D, 32, 32, 2, 0, 40, 40, 0x52},  // oob -> error
  };

  const PlacementAuditReport report =
      AuditSpritePlacements({map}, catalog, sprites, {});
  EXPECT_EQ(report.maps_scanned, 1);
  EXPECT_EQ(report.placements_scanned, 10);
  EXPECT_EQ(report.ok_count, 2);
  EXPECT_EQ(report.error_count, 5);
  EXPECT_EQ(report.warning_count, 3);
  ASSERT_EQ(report.findings.size(), 8u);

  auto count_kind = [&](const std::string& kind) {
    int n = 0;
    for (const auto& f : report.findings) {
      if (f.kind == kind)
        ++n;
    }
    return n;
  };
  EXPECT_EQ(count_kind("solid_embedded"), 1);
  EXPECT_EQ(count_kind("solid_edge"), 1);
  EXPECT_EQ(count_kind("deep_water"), 1);
  EXPECT_EQ(count_kind("pit"), 1);
  EXPECT_EQ(count_kind("ledge"), 1);
  EXPECT_EQ(count_kind("interactive_blocker"), 1);
  EXPECT_EQ(count_kind("trapped"), 1);
  EXPECT_EQ(count_kind("oob"), 1);
}

TEST(OverworldStructureAuditTest, PlacementUsesPhysicalWorldAndNeighborBanks) {
  Tile16CollisionCatalog catalog;
  catalog.base_quadrants.assign(2, {0x01, 0x01, 0x01, 0x01});
  catalog.base_tile8_ids.assign(2, {1, 1, 1, 1});
  auto& dark = catalog.world_banks[1];
  dark.base_quadrants.assign(2, {0, 0, 0, 0});
  dark.base_tile8_ids.assign(2, {7, 7, 7, 7});
  auto& special = catalog.world_banks[2];
  special.base_quadrants.assign(2, {0x20, 0x20, 0x20, 0x20});
  special.base_tile8_ids.assign(2, {8, 8, 8, 8});
  const std::vector<MapGrid> maps = {Grid(0, 1), Grid(0x40, 1), Grid(0x41, 1),
                                     Grid(0x80, 1)};
  const std::vector<SpritePlacementInput> sprites = {
      {0x00, 32, 32, 1, 0, 1, 1, 0x52},
      {0x40, 64, 32, 1, 0, 31, 5, 0x52},
      {0x80, 32, 32, 1, 0, 1, 1, 0x52}};
  PlacementAuditOptions opts;
  opts.include_ok = true;
  const auto all = AuditSpritePlacements(maps, catalog, sprites, opts);
  ASSERT_EQ(all.findings.size(), 3u);
  EXPECT_EQ(all.findings[0].quadrant_tile8_ids[0], 1);
  EXPECT_EQ(all.findings[1].quadrant_tile8_ids[0], 7);
  EXPECT_EQ(all.findings[1].walkable_neighbors, 4);
  EXPECT_EQ(all.findings[2].quadrant_tile8_ids[0], 8);
  EXPECT_EQ(all.findings[2].quadrant_types[0], 0x20);

  // East neighbor uses its own sheet collision table, then its page override.
  opts.world = 1;
  catalog.map_tile_types[0x41][7] = 0x01;
  auto dark_only = AuditSpritePlacements(maps, catalog, sprites, opts);
  ASSERT_EQ(dark_only.findings.size(), 1u);
  EXPECT_EQ(dark_only.findings[0].walkable_neighbors, 3);
  catalog.page_overrides.push_back({0x41, 1, {}, {9, 9, 9, 9}, true});
  dark_only = AuditSpritePlacements(maps, catalog, sprites, opts);
  ASSERT_EQ(dark_only.findings.size(), 1u);
  EXPECT_EQ(dark_only.findings[0].walkable_neighbors, 4);
  EXPECT_EQ(dark_only.findings[0].quadrant_tile8_ids[0], 7);
}

TEST(OverworldStructureAuditTest,
     PlacementAuditHonorsHabitatsLargeAreasAndPageOverrides) {
  MapGrid nw = Grid(0xB0, 0x010);
  MapGrid se = Grid(0xB9, 0x010);
  Put(&nw, 3, 3, 0x030);  // deep water
  Put(&nw, 4, 4, 0x020);  // solid tree
  Put(&se, 8, 3, 0x015);  // tile overridden as solid ONLY on screen 0xB9

  Tile16CollisionCatalog catalog;
  catalog.base_quadrants.assign(0x040, {0x00, 0x00, 0x00, 0x00});
  catalog.base_quadrants[0x020] = {0x01, 0x01, 0x01, 0x01};
  catalog.base_quadrants[0x030] = {0x08, 0x08, 0x08, 0x08};
  catalog.page_overrides.push_back({0xB9, 0x015, {0x01, 0x01, 0x01, 0x01}});

  const std::vector<SpritePlacementInput> sprites = {
      {0xB0, 64, 64, 1, 0, 3, 3, 0x55},    // water-only Zora on water -> ok
      {0xB0, 64, 64, 1, 1, 2, 2, 0x55},    // water-only Zora on grass -> error
      {0xB0, 64, 64, 1, 2, 4, 4, 0x00},    // aerial Raven on solid -> ok
      {0xB0, 64, 64, 2, 0, 40, 35, 0x52},  // SE quadrant 0xB9 (8,3) -> solid
  };

  PlacementAuditOptions opts;
  opts.world = 2;
  const PlacementAuditReport report =
      AuditSpritePlacements({nw, se}, catalog, sprites, opts);
  EXPECT_EQ(report.placements_scanned, 4);
  EXPECT_EQ(report.ok_count, 2);
  EXPECT_EQ(report.error_count, 2);
  ASSERT_EQ(report.findings.size(), 2u);

  EXPECT_EQ(report.findings[0].map_id, 0xB0);
  EXPECT_EQ(report.findings[0].kind, "water_required");
  EXPECT_EQ(report.findings[1].map_id, 0xB9);
  EXPECT_EQ(report.findings[1].local_x, 8);
  EXPECT_EQ(report.findings[1].local_y, 3);
  EXPECT_EQ(report.findings[1].kind, "solid_embedded");

  // Verify phase & include_ok filtering.
  opts.phase = 1;
  opts.include_ok = true;
  const PlacementAuditReport p1 =
      AuditSpritePlacements({nw, se}, catalog, sprites, opts);
  EXPECT_EQ(p1.placements_scanned, 3);
  EXPECT_EQ(p1.findings.size(), 3u);
}

TEST(OverworldStructureAuditTest,
     PlacementAuditWaterCoastalAmphibiousAndTile8Mismatches) {
  MapGrid map = Grid(0xA4, 0x010);  // walkable grass/sand
  Put(&map, 5, 5, 0x2C3);           // deep water (0x08)
  Put(&map, 6, 5, 0x2C4);           // rough water / sea current (0x6C)
  Put(&map, 7, 5, 0xC80);           // 3 solid + 1 stray walkable Tile8 0x1F7

  Tile16CollisionCatalog catalog;
  catalog.base_quadrants.assign(0xD00, {0x00, 0x00, 0x00, 0x00});
  catalog.base_tile8_ids.assign(0xD00, {0x040, 0x041, 0x042, 0x043});
  catalog.base_quadrants[0x2C3] = {0x08, 0x08, 0x08, 0x08};
  catalog.base_tile8_ids[0x2C3] = {0x090, 0x091, 0x092, 0x093};
  catalog.base_quadrants[0x2C4] = {0x6C, 0x6C, 0x6C, 0x6C};
  catalog.base_tile8_ids[0x2C4] = {0x094, 0x095, 0x096, 0x097};
  catalog.base_quadrants[0xC80] = {0x00, 0x01, 0x01, 0x01};
  catalog.base_tile8_ids[0xC80] = {0x1F7, 0x1F8, 0x1F9, 0x1FA};

  const std::vector<SpritePlacementInput> sprites = {
      {0xA4, 32, 32, 1, 0, 5, 5, 0xAB},  // Cheep-Cheep on deep water -> ok
      {0xA4, 32, 32, 1, 1, 6, 5, 0xAB},  // Cheep-Cheep on rough water -> ok
      {0xA4, 32, 32, 1, 2, 2, 2, 0xAB},  // Cheep-Cheep on dry -> error
      {0xA4, 32, 32, 2, 0, 5, 5, 0xAE},  // Sea Urchin on deep water -> ok
      {0xA4, 32, 32, 2, 1, 2, 2, 0xAE},  // Sea Urchin on beach -> ok
      {0xA4, 32, 32, 1, 3, 2, 2, 0xB8},  // Coastal NPC on beach -> ok
      {0xA4, 32, 32, 1, 4, 5, 5, 0x77},  // Amphibious flower/pad on water -> ok
      {0xA4, 32, 32, 2, 2, 7, 5, 0xB4},  // Ground sprite on 0xC80 -> error
  };

  const PlacementAuditReport report =
      AuditSpritePlacements({map}, catalog, sprites, {});
  EXPECT_EQ(report.placements_scanned, 8);
  EXPECT_EQ(report.ok_count, 6);
  EXPECT_EQ(report.error_count, 2);
  EXPECT_EQ(report.warning_count, 0);
  ASSERT_EQ(report.findings.size(), 2u);

  // Finding 0: 0xAB on dry tile (2,2) reports exact Tile8 IDs.
  const auto& dry_ab = report.findings[0];
  EXPECT_EQ(dry_ab.sprite_id, 0xAB);
  EXPECT_EQ(dry_ab.habitat, "water_only");
  EXPECT_EQ(dry_ab.kind, "water_required");
  EXPECT_TRUE(dry_ab.has_quadrant_tile8_ids);
  EXPECT_EQ(dry_ab.mismatched_quadrants.size(), 4u);
  EXPECT_EQ(dry_ab.mismatched_quadrants[0].tile8_id, 0x040);
  EXPECT_NE(dry_ab.detail.find("TL=0x040[0x00:walkable]"), std::string::npos);

  // Finding 1: 0xB4 on 0xC80 reports exact 3 solid Tile8s + 0x1F7 anomaly.
  const auto& c80 = report.findings[1];
  EXPECT_EQ(c80.sprite_id, 0xB4);
  EXPECT_EQ(c80.kind, "solid_embedded");
  EXPECT_EQ(c80.mismatched_quadrants.size(), 3u);
  EXPECT_EQ(c80.mismatched_quadrants[0].corner, "TR");
  EXPECT_EQ(c80.mismatched_quadrants[0].tile8_id, 0x1F8);
  EXPECT_NE(c80.tile_type_anomaly.find("TL=0x1F7[0x00:walkable]"),
            std::string::npos);
  EXPECT_NE(c80.detail.find("tile-type anomaly"), std::string::npos);
}

}  // namespace
}  // namespace yaze::cli::handlers
