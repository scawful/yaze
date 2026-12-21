#include "app/editor/dungeon/dungeon_movable_block_overlay.h"

#include <array>
#include <vector>

#include <gtest/gtest.h>

namespace yaze::editor {
namespace {

zelda3::RoomObject MakePushableBlock(uint8_t x, uint8_t y,
                                     uint8_t draw_layer = 0,
                                     uint8_t behavior_layer = 0,
                                     int load_order = 0) {
  zelda3::RoomObject obj(0x0E00, x, y, 0, draw_layer);
  obj.set_options(zelda3::ObjectOption::Block);
  obj.set_block_behavior_layer(behavior_layer);
  obj.set_block_load_order(load_order);
  return obj;
}

TEST(DungeonMovableBlockOverlayTest, CollectsActualPushableBlocksOnly) {
  zelda3::Room room(0x2C, nullptr);

  zelda3::RoomObject static_block(0x138, 10, 12, 0, 0);
  zelda3::RoomObject unflagged_synthetic_block(0x0E00, 14, 12, 0, 0);
  zelda3::RoomObject torch(0x150, 18, 12, 0, 0);
  torch.set_options(zelda3::ObjectOption::Torch);
  zelda3::RoomObject corrupted_torch_block(0x0E00, 20, 12, 0, 0);
  corrupted_torch_block.set_options(zelda3::ObjectOption::Block |
                                    zelda3::ObjectOption::Torch);
  zelda3::RoomObject chest(0xF99, 24, 12, 0, 0);
  zelda3::RoomObject pushable_upper = MakePushableBlock(16, 20, 0, 0, 5);
  zelda3::RoomObject pushable_lower =
      MakePushableBlock(28, 30, 1, 1, zelda3::RoomObject::kBlockLoadOrderNew);

  room.SetTileObjects({static_block, unflagged_synthetic_block, torch,
                       corrupted_torch_block, chest, pushable_upper,
                       pushable_lower});

  const auto entries = CollectActualPushableBlocks(room);
  ASSERT_EQ(entries.size(), 2u);

  EXPECT_EQ(entries[0].object_index, 5u);
  EXPECT_EQ(entries[0].tile_x, 16);
  EXPECT_EQ(entries[0].tile_y, 20);
  EXPECT_FLOAT_EQ(entries[0].pixel_x, 128.0f);
  EXPECT_FLOAT_EQ(entries[0].pixel_y, 160.0f);
  EXPECT_FLOAT_EQ(entries[0].width_px, 16.0f);
  EXPECT_FLOAT_EQ(entries[0].height_px, 16.0f);
  EXPECT_EQ(entries[0].draw_layer, 0);
  EXPECT_EQ(entries[0].behavior_layer, 0);
  EXPECT_EQ(entries[0].table_slot, 5);

  EXPECT_EQ(entries[1].object_index, 6u);
  EXPECT_EQ(entries[1].tile_x, 28);
  EXPECT_EQ(entries[1].tile_y, 30);
  EXPECT_FLOAT_EQ(entries[1].pixel_x, 224.0f);
  EXPECT_FLOAT_EQ(entries[1].pixel_y, 240.0f);
  EXPECT_EQ(entries[1].draw_layer, 1);
  EXPECT_EQ(entries[1].behavior_layer, 1);
  EXPECT_EQ(entries[1].table_slot, zelda3::RoomObject::kBlockLoadOrderNew);
}

TEST(DungeonMovableBlockOverlayTest,
     SubtleBadgeStaysStrictlyInsideBlockBoundsAcrossScales) {
  constexpr std::array<float, 4> kScales = {0.5f, 1.0f, 2.0f, 4.0f};
  for (const float scale : kScales) {
    const float side = kMovableBlockFootprintPixels * scale;
    const ImVec2 block_min(100.0f, 150.0f);
    const ImVec2 block_max(block_min.x + side, block_min.y + side);

    const MovableBlockBadgeRect badge =
        ComputeMovableBlockBadgeRect(block_min, block_max);
    ASSERT_TRUE(badge.visible) << "scale=" << scale;
    EXPECT_GE(badge.min.x, block_min.x) << "scale=" << scale;
    EXPECT_GE(badge.min.y, block_min.y) << "scale=" << scale;
    EXPECT_LE(badge.max.x, block_max.x) << "scale=" << scale;
    EXPECT_LE(badge.max.y, block_max.y) << "scale=" << scale;

    const float badge_w = badge.max.x - badge.min.x;
    const float badge_h = badge.max.y - badge.min.y;
    EXPECT_GT(badge_w, 0.0f);
    // Screen-coordinate subtraction can differ by one float ULP at y=150.
    EXPECT_NEAR(badge_w, badge_h, 0.00002f);

    if (scale >= 1.0f) {
      const float block_area = side * side;
      const float badge_area = badge_w * badge_h;
      EXPECT_LT(badge_area, block_area * 0.30f) << "scale=" << scale;
    }
  }

  // Extreme zoom-out hides the micro-badge rather than overflowing the block.
  const MovableBlockBadgeRect tiny =
      ComputeMovableBlockBadgeRect(ImVec2(0.0f, 0.0f), ImVec2(4.0f, 4.0f));
  EXPECT_FALSE(tiny.visible);
}

TEST(DungeonMovableBlockOverlayTest,
     HoverHitTestUsesExactFootprintRespectsClipAndPrefersTopmost) {
  const std::vector<zelda3::RoomObject> objects = {
      MakePushableBlock(10, 10, 0, 0, 1),
      MakePushableBlock(10, 10, 1, 1, 2),  // Stacked on top of first block
      MakePushableBlock(30, 10, 0, 0, 3),  // Outside clipped canvas viewport
  };
  const auto entries = CollectActualPushableBlocks(objects);
  ASSERT_EQ(entries.size(), 3u);

  const DungeonCanvasTransform transform(ImVec2(50.0f, 40.0f),
                                         ImVec2(10.0f, -8.0f), 2.0f);
  const ImVec2 canvas_min(50.0f, 40.0f);
  const ImVec2 canvas_max(300.0f, 300.0f);

  // Tile (10,10) -> room pixels [80,96) x [80,96) -> screen [220,252) x [192,224)
  const auto hit = FindHoveredMovableBlock(
      entries, transform, ImVec2(230.0f, 200.0f), canvas_min, canvas_max);
  ASSERT_TRUE(hit.has_value());
  EXPECT_EQ(*hit, 1u);  // Topmost stacked pushable block

  // Immediately outside the 16x16 footprint: no hitbox expansion.
  EXPECT_FALSE(FindHoveredMovableBlock(entries, transform,
                                       ImVec2(219.5f, 200.0f), canvas_min,
                                       canvas_max)
                   .has_value());
  EXPECT_FALSE(FindHoveredMovableBlock(entries, transform,
                                       ImVec2(252.0f, 200.0f), canvas_min,
                                       canvas_max)
                   .has_value());

  // Third block is outside canvas_max.x (room x=240 -> screen x=540).
  EXPECT_FALSE(FindHoveredMovableBlock(entries, transform,
                                       ImVec2(545.0f, 200.0f), canvas_min,
                                       canvas_max)
                   .has_value());
}

TEST(DungeonMovableBlockOverlayTest,
     HoverDescriptionReflectsCommittedAndUnsavedPushableState) {
  const auto committed_entries =
      CollectActualPushableBlocks({MakePushableBlock(14, 22, 0, 0, 3)});
  ASSERT_EQ(committed_entries.size(), 1u);
  const MovableBlockHoverDescription committed =
      BuildMovableBlockHoverDescription(committed_entries[0]);
  EXPECT_EQ(committed.title, "Pushable Block");
  EXPECT_NE(committed.summary.find("push-block table"), std::string::npos);
  EXPECT_EQ(committed.details,
            "Tile (14, 22)  |  Draw: Upper (BG1)  |  Pit/Collision: Upper  |  "
            "Table Slot: #3");

  const auto unsaved_entries = CollectActualPushableBlocks(
      {MakePushableBlock(8, 9, 1, 1, zelda3::RoomObject::kBlockLoadOrderNew)});
  ASSERT_EQ(unsaved_entries.size(), 1u);
  const MovableBlockHoverDescription unsaved =
      BuildMovableBlockHoverDescription(unsaved_entries[0]);
  EXPECT_EQ(unsaved.title, "Pushable Block");
  EXPECT_EQ(unsaved.details,
            "Tile (8, 9)  |  Draw: Lower (BG2)  |  Pit/Collision: Lower  |  "
            "Table Slot: Unsaved (new)");

  MovableBlockOverlayEntry invalid_layer = unsaved_entries[0];
  invalid_layer.draw_layer = 2;
  const MovableBlockHoverDescription invalid =
      BuildMovableBlockHoverDescription(invalid_layer);
  EXPECT_NE(invalid.details.find("Draw: Invalid"), std::string::npos);
}

}  // namespace
}  // namespace yaze::editor
