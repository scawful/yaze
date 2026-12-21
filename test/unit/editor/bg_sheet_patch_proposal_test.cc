#include "app/editor/dungeon/ui/window/bg_sheet_patch_proposal.h"

#include <array>
#include <cstdint>
#include <vector>

#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

TEST(BgSheetPatchProposalTest,
     ExportsOnlyChangedTilesAndDetectsMirrorConflicts) {
  std::vector<uint8_t> room_gfx(8 * 4096, 1);
  const std::array<uint8_t, 8> blocks{0x0E, 0x0F, 0x10, 0x11,
                                      0x12, 0x13, 0x14, 0x15};
  // Set source pixel (sx=0, sy=0) of sheet $0E tile $02 to 2 so H-flip is
  // distinguishable from un-flipped coordinates.
  const int tile_x = 2 * 8;
  room_gfx[tile_x] = 2;

  GraphicsEditContext ctx;
  ctx.pattern_width = 16;
  ctx.pattern_height = 8;
  GraphicsEditTarget target;
  target.sheet_id = 0x0E;
  target.tile_index = 2;
  ctx.targets.push_back(target);

  GraphicsSourceCell left;
  left.x = 0;
  left.y = 0;
  left.target = 0;
  GraphicsSourceCell right;
  right.x = 1;
  right.y = 0;
  right.target = 0;
  right.hflip = true;
  ctx.pattern_cells = {left, right};

  // Start with matching rendered pixels (right cell is H-flipped).
  std::vector<uint8_t> proposed(16 * 8, 1);
  proposed[0] = 2;   // left (0,0) -> source (0,0)
  proposed[15] = 2;  // right (7,0) H-flipped -> source (0,0)

  const auto unchanged = BuildBgSheetPatchProposal(
      ctx, proposed, room_gfx.data(), blocks, 0x04A, 0x11C);
  EXPECT_EQ(unchanged.changed_tile_count, 0);
  EXPECT_TRUE(unchanged.conflicts.empty());
  EXPECT_FALSE(unchanged.ok_to_install());
  EXPECT_TRUE(unchanged.json_text.empty());

  // Symmetrical edit on both mirrored sides maps cleanly to one tile_8x8 entry.
  proposed[0] = 5;
  proposed[15] = 5;
  const auto clean = BuildBgSheetPatchProposal(ctx, proposed, room_gfx.data(),
                                               blocks, 0x04A, 0x11C);
  EXPECT_EQ(clean.changed_tile_count, 1);
  EXPECT_TRUE(clean.conflicts.empty());
  EXPECT_TRUE(clean.ok_to_install());
  ASSERT_EQ(clean.affected_sheets.size(), 1u);
  EXPECT_EQ(clean.affected_sheets[0], 0x0E);
  EXPECT_NE(clean.json_text.find("\"kind\": \"tile_8x8\""), std::string::npos);
  EXPECT_NE(clean.json_text.find("\"sheet\": \"0x0E\""), std::string::npos);
  EXPECT_NE(clean.json_text.find("\"tile\": \"0x02\""), std::string::npos);
  EXPECT_NE(clean.json_text.find("\"21111111\""), std::string::npos);
  EXPECT_NE(clean.json_text.find("\"51111111\""), std::string::npos);

  // Asymmetrical edit on mirrored cells reports an explicit conflict.
  proposed[15] = 6;
  const auto conflict = BuildBgSheetPatchProposal(
      ctx, proposed, room_gfx.data(), blocks, 0x04A, 0x11C);
  EXPECT_EQ(conflict.changed_tile_count, 1);
  EXPECT_FALSE(conflict.ok_to_install());
  ASSERT_EQ(conflict.conflicts.size(), 1u);
  EXPECT_NE(conflict.conflicts[0].find("sheet $0E tile $02 (0,0)"),
            std::string::npos);
}

}  // namespace
}  // namespace yaze::editor
