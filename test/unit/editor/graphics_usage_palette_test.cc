#include "app/editor/graphics/graphics_usage_palette.h"

#include "app/gfx/types/sheet_role_palette_table.h"
#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

TEST(GraphicsUsagePaletteTest, RoleFallbackUsesSheetIdPartition) {
  // Without inventory or palette groups, resolution returns nullopt.
  EXPECT_FALSE(
      ResolveUsageDefaultPalette(0, nullptr, std::nullopt).has_value());
}

TEST(GraphicsUsagePaletteTest, RoleForSheetIdMatchesTable) {
  EXPECT_EQ(gfx::RoleForSheetId(0), gfx::SheetRole::kDungeonMain);
  EXPECT_EQ(gfx::RoleForSheetId(120), gfx::SheetRole::kSpriteAux1);
  EXPECT_EQ(gfx::RoleForSheetId(200), gfx::SheetRole::kHud);
  const auto dungeon = gfx::DefaultBindingFor(gfx::SheetRole::kDungeonMain);
  EXPECT_EQ(dungeon.palette_group_name, "dungeon_main");
}

TEST(GraphicsUsagePaletteTest, PaletteSelectionTracksHalfOffset) {
  GraphicsPaletteSelection low{"dungeon_main", 0, 3, 0};
  GraphicsPaletteSelection high{"dungeon_main", 0, 3, 8};
  EXPECT_EQ(low.half_offset, 0);
  EXPECT_EQ(high.half_offset, 8);
}

}  // namespace
}  // namespace yaze::editor
