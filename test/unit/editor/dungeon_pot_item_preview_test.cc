#include <cstdint>
#include <vector>

#include "app/editor/dungeon/dungeon_rendering_helpers.h"
#include "gtest/gtest.h"
#include "zelda3/dungeon/pot_item_icon.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze::editor {
namespace {

TEST(DungeonPotItemPreviewTest, LayoutFollowsActualItemCode) {
  struct Case {
    uint8_t item;
    uint8_t sprite_id;
  };
  const Case cases[] = {
      {1, 0xDA},  {4, 0xDE},  {6, 0xDE},  {7, 0xDB},  {8, 0xDF},
      {11, 0xDE}, {12, 0xE1}, {13, 0xE2}, {14, 0x0B}, {15, 0x0E},
      {16, 0xA7}, {17, 0x0F}, {19, 0xDE}, {21, 0xDE},
  };
  for (const auto& c : cases) {
    uint8_t sprite_id = 0xAA;
    const auto* layout =
        DungeonRenderingHelpers::GetPotItemSpriteLayout(c.item, &sprite_id);
    ASSERT_NE(layout, nullptr) << "item " << int{c.item};
    EXPECT_EQ(sprite_id, c.sprite_id) << "item " << int{c.item};
    EXPECT_EQ(layout->sprite_id, c.sprite_id) << "item " << int{c.item};
  }
}

TEST(DungeonPotItemPreviewTest,
     CodesWithoutVerifiedArtAndUnknownsDrawNoSprite) {
  // Nothing, rock, bee, bomb, arrow, landmine, fairy, nothing(22), mechanics,
  // out-of-table bytes and the key-drop sentinels.
  for (int item : {0, 2, 3, 5, 9, 10, 18, 20, 22, 23, 24, 25, 26, 27, 28, 0x40,
                   0xFD, 0xFE, 0xFF}) {
    uint8_t sprite_id = 0xAA;
    EXPECT_EQ(DungeonRenderingHelpers::GetPotItemSpriteLayout(
                  static_cast<uint8_t>(item), &sprite_id),
              nullptr)
        << "item " << item;
    EXPECT_EQ(sprite_id, 0) << "item " << item;
  }
}

TEST(DungeonPotItemPreviewTest,
     ProjectNameResolvesWithoutChangingVanillaIcons) {
  // No project override exists for any pot sprite today, so a loaded Oracle
  // project resolves to the same layouts as vanilla, and an unrelated or
  // empty hack name never changes the result.
  for (uint8_t item = 0; item < zelda3::kPotItemKnownCodeCount; ++item) {
    const auto* vanilla =
        DungeonRenderingHelpers::GetPotItemSpriteLayout(item, nullptr, {});
    EXPECT_EQ(DungeonRenderingHelpers::GetPotItemSpriteLayout(
                  item, nullptr, "Oracle of Secrets"),
              vanilla)
        << "item " << int{item};
    EXPECT_EQ(DungeonRenderingHelpers::GetPotItemSpriteLayout(
                  item, nullptr, "Some Other Hack"),
              vanilla)
        << "item " << int{item};
  }
}

TEST(DungeonPotItemPreviewTest, PreviewIsRejectedWhenThereIsNoIcon) {
  zelda3::Room room;
  std::vector<uint8_t> pixels{1, 2, 3};
  SDL_Rect bounds{7, 7, 7, 7};
  // Unknown / art-less codes must leave the outputs untouched so callers keep
  // their labelled fallback box instead of a wrong icon.
  EXPECT_FALSE(
      DungeonRenderingHelpers::BuildPotItemPreview(0xFE, room, pixels, bounds));
  EXPECT_FALSE(DungeonRenderingHelpers::BuildPotItemPreview(
      5, room, pixels, bounds, "Oracle of Secrets", nullptr, nullptr));
  EXPECT_EQ(pixels, (std::vector<uint8_t>{1, 2, 3}));
  EXPECT_EQ(bounds.x, 7);
}

}  // namespace
}  // namespace yaze::editor
