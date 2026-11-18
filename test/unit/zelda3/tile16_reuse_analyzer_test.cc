#include "zelda3/overworld/tile16_reuse_analyzer.h"

#include <array>
#include <cstdint>
#include <vector>

#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "gtest/gtest.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {
namespace {

gfx::Tile16 MakeTile16(uint16_t w0, uint16_t w1, uint16_t w2, uint16_t w3) {
  return gfx::Tile16(gfx::WordToTileInfo(w0), gfx::WordToTileInfo(w1),
                     gfx::WordToTileInfo(w2), gfx::WordToTileInfo(w3));
}

void PaintChar8(std::vector<uint8_t>* current_gfx, int char_id,
                uint8_t value_left, uint8_t value_right) {
  const size_t base = static_cast<size_t>(char_id / 0x10) * 0x400 +
                      static_cast<size_t>(char_id % 0x10) * 0x08;
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      (*current_gfx)[base + static_cast<size_t>(y) * 0x80 + x] =
          (x < 4) ? value_left : value_right;
    }
  }
}

gfx::SnesPalette MakeTestPalette() {
  std::vector<uint16_t> words(128, 0);
  // Palette 2 colors
  words[2 * 16 + 1] = 0x1234;
  words[2 * 16 + 2] = 0x5678;
  words[2 * 16 + 3] = 0x2468;
  // Palette 6 grass colors
  words[6 * 16 + 1] = 0x194C;
  words[6 * 16 + 2] = 0x25AB;
  // Palette 7 water colors
  words[7 * 16 + 1] = 0x7E00;
  return gfx::SnesPalette(words);
}

TEST(Tile16ReuseAnalyzerTest, DetectsRenderedSlotAliasesAndHFlipMirrors) {
  std::vector<uint8_t> gfx(0x10000, 0);
  // Slot 3 char 5 (0xC5) and slot 5 char 5 (0x145) share identical pixels.
  PaintChar8(&gfx, 0x0C5, 1, 2);
  PaintChar8(&gfx, 0x145, 1, 2);
  // Asymmetric char for H-mirror detection (char 0x010).
  PaintChar8(&gfx, 0x010, 1, 3);

  Tile16ReuseMapInput input;
  input.map_id = 0x90;
  input.static_graphics = {94, 59, 252, 110, 94, 110, 62, 91};
  input.current_gfx = std::move(gfx);
  input.palette = MakeTestPalette();
  input.tile16_defs.resize(0x610);
  // Alias pair: <0x400 tile 0x200 uses s3:0xC5, bespoke 0x606 uses s5:0x145.
  input.tile16_defs[0x200] = MakeTile16(0x08C5, 0x08C5, 0x08C5, 0x08C5);
  input.tile16_defs[0x606] = MakeTile16(0x0945, 0x0945, 0x0945, 0x0945);
  // H-flip pair: 0x421 vs 0x424 (word H-flip on all quadrants).
  input.tile16_defs[0x421] = MakeTile16(0x0810, 0x0810, 0x0810, 0x0810);
  input.tile16_defs[0x424] = MakeTile16(0x4810, 0x4810, 0x4810, 0x4810);

  input.map_cells.assign(32 * 32, 0x200);
  input.map_cells[0] = 0x606;
  input.map_cells[1] = 0x421;
  input.map_cells[2] = 0x424;

  auto report = AnalyzeTile16Reuse(input, Tile16ReuseAuditOptions{});
  ASSERT_TRUE(report.ok()) << report.status();
  ASSERT_EQ(report->duplicate_groups.size(), 1u);
  EXPECT_EQ(report->duplicate_groups[0].canonical_id, 0x200);
  EXPECT_EQ(report->duplicate_groups[0].retireable_ids,
            (std::vector<uint16_t>{0x606}));
  ASSERT_EQ(report->mirror_pairs.size(), 1u);
  EXPECT_EQ(report->mirror_pairs[0].canonical_id, 0x421);
  EXPECT_EQ(report->mirror_pairs[0].mirror_id, 0x424);
  EXPECT_EQ(report->mirror_pairs[0].axis, "h");
}

TEST(Tile16ReuseAnalyzerTest, ProtectsPinnedIdsAndCountsBrokenRefSlots) {
  std::vector<uint8_t> gfx(0x10000, 0);
  PaintChar8(&gfx, 0x012, 1, 2);
  PaintChar8(&gfx, 0x0D2, 1, 2);  // slot 3 (broken vs ref)

  Tile16ReuseMapInput input;
  input.map_id = 0x90;
  input.static_graphics = {94, 59, 252, 110, 94, 110, 62, 91};
  input.reference_static_graphics =
      std::array<uint8_t, 8>{94, 59, 60, 61, 74, 73, 62, 91};
  input.current_gfx = std::move(gfx);
  input.palette = MakeTestPalette();
  input.tile16_defs.resize(0x700);
  input.tile16_defs[0x034] = MakeTile16(0x0812, 0x0812, 0x0812, 0x0812);
  input.tile16_defs[0x0C7] = MakeTile16(0x08D2, 0x08D2, 0x08D2, 0x08D2);
  input.tile16_defs[0x606] = MakeTile16(0x0812, 0x0812, 0x0812, 0x0812);
  input.tile16_defs[0x611] = MakeTile16(0x0812, 0x0812, 0x0812, 0x0812);

  input.map_cells.assign(32 * 32, 0x034);
  input.map_cells[0] = 0x606;  // unpinned duplicate + 1-use
  input.map_cells[1] = 0x611;  // pinned duplicate + 1-use -> never retire
  input.reference_map_cells = {0x034, 0x0C7};
  input.protected_ids = {0x611};

  auto report = AnalyzeTile16Reuse(input, Tile16ReuseAuditOptions{});
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_EQ(report->total_reference_scanned, 2);
  EXPECT_EQ(report->broken_reference_count, 1);
  ASSERT_EQ(report->broken_vanilla_refs.size(), 1u);
  EXPECT_EQ(report->broken_vanilla_refs[0].tile_id, 0x0C7);

  ASSERT_EQ(report->duplicate_groups.size(), 1u);
  EXPECT_EQ(report->duplicate_groups[0].retireable_ids,
            (std::vector<uint16_t>{0x606}));
  EXPECT_EQ(report->duplicate_groups[0].skipped_protected_ids,
            (std::vector<uint16_t>{0x611}));
  EXPECT_EQ(report->single_use_expanded_ids, (std::vector<uint16_t>{0x606}));
}

TEST(Tile16ReuseAnalyzerTest, AuditsPageTile16LeaksAndRanksCompatibleRoles) {
  std::vector<uint8_t> gfx(0x10000, 0);
  // Grass (0x0A0), cliff edge (0x042), water (0x1DD), striped step (0x020).
  PaintChar8(&gfx, 0x0A0, 1, 1);
  PaintChar8(&gfx, 0x042, 2, 3);
  PaintChar8(&gfx, 0x1DD, 1, 1);
  for (int char_y = 0; char_y < 8; ++char_y) {
    const size_t base = static_cast<size_t>(0x020 / 0x10) * 0x400 +
                        static_cast<size_t>(0x020 % 0x10) * 0x08;
    const uint8_t v = static_cast<uint8_t>((char_y % 2) + 1);
    for (int x = 0; x < 8; ++x) {
      gfx[base + static_cast<size_t>(char_y) * 0x80 + x] = v;
    }
  }

  Tile16ReuseMapInput input;
  input.map_id = 0x91;
  input.static_graphics = {94, 59, 252, 110, 71, 110, 62, 91};
  input.reference_static_graphics =
      std::array<uint8_t, 8>{94, 59, 60, 61, 74, 73, 62, 91};
  input.current_gfx = std::move(gfx);
  input.palette = MakeTestPalette();
  input.tile16_defs.resize(0x800);
  input.tile16_defs[0x034] = MakeTile16(0x18A0, 0x18A0, 0x18A0, 0x18A0);
  input.tile16_defs[0x0C7] =
      MakeTile16(0x0842, 0x0842, 0x0842, 0x0842);  // slot 1 OK cliff
  input.tile16_defs[0x77A] =
      MakeTile16(0x0820, 0x0820, 0x0820, 0x0820);  // stone step
  input.tile16_defs[0x7F1] =
      MakeTile16(0x18A0, 0x0842, 0x18A0, 0xDDDD);  // water leak
  input.tile16_defs[0x7B0] = MakeTile16(0x0842, 0x18A0, 0x0842, 0x18A0);
  input.tile16_defs[0x7B1] = MakeTile16(0x18A0, 0x4842, 0x18A0, 0x4842);

  input.map_cells.assign(32 * 32, 0x034);
  input.map_cells[12 * 32 + 22] = 0x7F1;  // adjacent to dry 0x034
  input.map_cells[5 * 32 + 5] = 0x7B0;

  input.page_tile16_rows = {
      {0x91, 0x7B0, {0x0842, 0x18A0, 0x0842, 0x18A0}},  // 1-use
      {0x91, 0x7B1, {0x18A0, 0x4842, 0x18A0, 0x4842}},  // unused + H-mirror
  };

  Tile16ReuseAuditOptions opts;
  opts.map_id = 0x91;
  opts.find_for_map = true;
  opts.role = Tile16Role::kCliff;
  auto report = AnalyzeTile16Reuse(input, opts);
  ASSERT_TRUE(report.ok()) << report.status();
  ASSERT_EQ(report->context_leaks.size(), 1u);
  EXPECT_EQ(report->context_leaks[0].tile_id, 0x7F1);
  EXPECT_EQ(report->page_tile16.total_rows_for_map, 2);
  EXPECT_EQ(report->page_tile16.single_use_on_page,
            (std::vector<uint16_t>{0x7B0}));
  EXPECT_EQ(report->page_tile16.unused_on_page, (std::vector<uint16_t>{0x7B1}));
  ASSERT_EQ(report->page_tile16.mirror_pairs.size(), 1u);
  ASSERT_FALSE(report->role_candidates.empty());
  EXPECT_EQ(report->role_candidates[0].tile_id, 0x0C7);
  EXPECT_TRUE(report->role_candidates[0].sheet_compatible);

  auto stairs = FindTile16CandidatesForRole(input, Tile16Role::kStair, 8);
  ASSERT_TRUE(stairs.ok()) << stairs.status();
  ASSERT_FALSE(stairs->empty());
  EXPECT_EQ((*stairs)[0].tile_id, 0x77A);
}

}  // namespace
}  // namespace yaze::zelda3
