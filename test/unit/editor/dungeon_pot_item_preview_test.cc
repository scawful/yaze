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
      {1, 0xD9},  {2, 0x3E},  {5, 0xDC},  {6, 0xD8},  {7, 0xDA},  {8, 0xE4},
      {9, 0xE1},  {10, 0xDC}, {11, 0xD8}, {12, 0xDF}, {13, 0xE0}, {14, 0x0B},
      {16, 0xD3}, {19, 0xD9}, {20, 0xE3}, {21, 0xD8},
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
  // Nothing, bee, random drop, soldiers, landmine, nothing(22), mechanics,
  // out-of-table bytes and the key-drop sentinels.
  for (int item : {0, 3, 4, 15, 17, 18, 22, 23, 24, 25, 26, 27, 28, 0x40, 0xFD,
                   0xFE, 0xFF}) {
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
  // Oracle redraws only the actors it replaced. An unrelated or empty hack
  // name never changes the result.
  for (uint8_t item = 0; item < zelda3::kPotItemKnownCodeCount; ++item) {
    const auto* vanilla =
        DungeonRenderingHelpers::GetPotItemSpriteLayout(item, nullptr, {});
    const auto* oracle = DungeonRenderingHelpers::GetPotItemSpriteLayout(
        item, nullptr, "Oracle of Secrets");
    const auto id = zelda3::PotItemSpriteId(item);
    const auto* replaced =
        id ? zelda3::SpriteOamRegistry::GetProjectPreview(
                 *id, "Oracle of Secrets", zelda3::SpritePreviewScope::kDungeon)
           : nullptr;
    // Code 16 released a Stal; Oracle's $D3 is Ganondorf and it drops nothing.
    if (replaced && (item == 16 || replaced->unavailable_reason))
      EXPECT_EQ(oracle, nullptr) << "item " << int{item};
    else
      EXPECT_EQ(oracle, replaced ? replaced : vanilla) << "item " << int{item};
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
      3, room, pixels, bounds, "Oracle of Secrets", nullptr, nullptr));
  EXPECT_EQ(pixels, (std::vector<uint8_t>{1, 2, 3}));
  EXPECT_EQ(bounds.x, 7);
}

}  // namespace
}  // namespace yaze::editor
