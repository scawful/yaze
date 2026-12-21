#include "app/editor/dungeon/oracle_mechanic_previews.h"

#include <array>

#include "gtest/gtest.h"

namespace yaze::editor::oracle_mechanics {
namespace {

TEST(OracleMechanicPreviewsTest, ShipC3ChecksPlateCellsAndZeroTags) {
  std::array<uint8_t, 4096> map{};
  map[16 * 64 + 15] = 0x24;
  map[16 * 64 + 16] = 0x24;
  map[17 * 64 + 15] = 0x24;
  map[17 * 64 + 16] = 0x24;

  const auto ok = InspectShipC3Plate(map, 0, 0);
  EXPECT_TRUE(ok.plate_cells_ok);
  EXPECT_TRUE(ok.tags_ok);
  EXPECT_TRUE(ok.warnings.empty());

  const auto markers = ShipC3Markers(ok.plate_cells_ok, ok.tags_ok);
  ASSERT_EQ(markers.size(), 3u);
  EXPECT_EQ(markers[1].rect.left, 0x74);
  EXPECT_EQ(markers[1].rect.top, 0x7C);
  EXPECT_EQ(markers[1].rect.right, 0x8C);
  EXPECT_EQ(markers[1].rect.bottom, 0x94);
  EXPECT_FALSE(markers[0].is_warning);

  // Forbidden $24 room tag and missing plate cell both warn.
  map[17 * 64 + 16] = 0x00;
  const auto bad = InspectShipC3Plate(map, 0x24, 0);
  EXPECT_FALSE(bad.plate_cells_ok);
  EXPECT_FALSE(bad.tags_ok);
  EXPECT_EQ(bad.warnings.size(), 2u);
}

TEST(OracleMechanicPreviewsTest, GlaciaGateMarkersMatchAsmGeometryAndTags) {
  EXPECT_TRUE(SupportsRoomOverlay(0x00BB));
  EXPECT_TRUE(SupportsRoomOverlay(0x00CC));
  EXPECT_TRUE(SupportsRoomOverlay(0x00DC));
  EXPECT_TRUE(SupportsRoomOverlay(0x012F));
  EXPECT_TRUE(SupportsRoomOverlay(0x00C3));
  EXPECT_FALSE(SupportsRoomOverlay(0x0024));

  const auto bb_no_tag = GlaciaGateMarkers(0x00BB, 0, 0);
  ASSERT_EQ(bb_no_tag.size(), 2u);
  EXPECT_TRUE(bb_no_tag[0].is_warning);
  EXPECT_EQ(bb_no_tag[0].rect.left, 14 * 8);
  EXPECT_EQ(bb_no_tag[0].rect.right, 18 * 8);

  const auto bb_ok = GlaciaGateMarkers(0x00BB, 0x39, 0);
  EXPECT_FALSE(bb_ok[0].is_warning);
  EXPECT_FALSE(bb_ok[1].is_warning);

  const auto cc = GlaciaGateMarkers(0x00CC, 0, 0x39);
  ASSERT_EQ(cc.size(), 2u);
  EXPECT_EQ(cc[0].rect.top, 36 * 8);
  EXPECT_EQ(cc[0].rect.bottom, 44 * 8);
  EXPECT_FALSE(cc[1].is_warning);

  const auto dc = GlaciaGateMarkers(0x00DC, 0, 0);
  ASSERT_EQ(dc.size(), 2u);
  EXPECT_EQ(dc[1].rect.left, 52 * 8);
  EXPECT_EQ(dc[1].rect.right, 56 * 8);
}

TEST(OracleMechanicPreviewsTest, IceSlideStopsAtWallAndBounds) {
  std::array<uint8_t, 4096> map{};
  // Place solid wall at tile x=20 (blocks sliding east from x=12 after 3 steps:
  // 12->14->16->18, next 20 blocked).
  map[10 * 64 + 20] = 0x01;
  const auto east = TraceIceSlide(map, 12, 10, 1, 0);
  EXPECT_EQ(east.stop_tx, 18);
  EXPECT_EQ(east.stop_ty, 10);
  EXPECT_EQ(east.steps, 3);
  EXPECT_FALSE(east.blocked_immediately);
  EXPECT_FALSE(east.hit_bounds);

  // Immediately adjacent solid cell stops at origin.
  const auto blocked = TraceIceSlide(map, 18, 10, 1, 0);
  EXPECT_EQ(blocked.steps, 0);
  EXPECT_TRUE(blocked.blocked_immediately);

  // Open lane stops cleanly at room boundary.
  const auto west = TraceIceSlide(map, 4, 10, -1, 0);
  EXPECT_EQ(west.stop_tx, 0);
  EXPECT_EQ(west.steps, 2);
  EXPECT_TRUE(west.hit_bounds);
}

TEST(OracleMechanicPreviewsTest, GustJarTiersAndCapeConstantsMatchAsm) {
  EXPECT_EQ(GustJarReachPx(1), 40);
  EXPECT_EQ(GustJarReachPx(2), 60);
  EXPECT_EQ(GustJarReachPx(3), 80);

  const auto north = GustJarReachRect(100, 100, 1, 0);
  EXPECT_EQ(north.bottom - north.top, 40);
  const auto south = GustJarReachRect(100, 100, 2, 1);
  EXPECT_EQ(south.bottom - south.top, 60);
  const auto west = GustJarReachRect(100, 100, 3, 2);
  EXPECT_EQ(west.right - west.left, 80);
  const auto east = GustJarReachRect(100, 100, 3, 3);
  EXPECT_EQ(east.right - east.left, 80);

  EXPECT_EQ(kRocsCapeFlipFrames, 29);
  EXPECT_EQ(kRocsCapeBaseFrames, 34);
  EXPECT_EQ(kRocsCapeBoostFrames, 52);
}

}  // namespace
}  // namespace yaze::editor::oracle_mechanics
