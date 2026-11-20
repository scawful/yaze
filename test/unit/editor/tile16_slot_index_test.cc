#include "app/editor/overworld/tile16/tile16_slot_index.h"

#include <string>

#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

Tile16UsageSnapshot Snapshot(std::vector<int> counts, std::vector<int> asm_ids,
                             bool asm_available) {
  Tile16UsageSnapshot snapshot;
  snapshot.tile_count = static_cast<int>(counts.size());
  snapshot.map_counts = std::move(counts);
  snapshot.asm_hit.assign(snapshot.tile_count, 0);
  snapshot.asm_data_available = asm_available;
  snapshot.asm_note = asm_available ? "overlay streams" : "not loaded";
  if (asm_available) {
    for (int id : asm_ids) {
      snapshot.asm_hit[id] = 1;
    }
  }
  FinalizeTile16UsageSnapshot(&snapshot);
  return snapshot;
}

// IDs: 0 used on maps, 1 unused, 2 overlay-only, 3 unused, 4 used on maps.
Tile16UsageSnapshot Sample(bool asm_available) {
  return Snapshot({3, 0, 0, 0, 1}, {2}, asm_available);
}

TEST(Tile16SlotIndexTest, ClassifiesUsedUnusedAndAsmReferences) {
  const auto loaded = Sample(true);
  EXPECT_EQ(ClassifyTile16Slot(loaded, 0).slot_class, Tile16SlotClass::kUsed);
  EXPECT_EQ(ClassifyTile16Slot(loaded, 0).map_uses, 3);
  EXPECT_FALSE(ClassifyTile16Slot(loaded, 0).asm_referenced);

  EXPECT_EQ(ClassifyTile16Slot(loaded, 1).slot_class, Tile16SlotClass::kUnused);
  EXPECT_EQ(ClassifyTile16Slot(loaded, 3).slot_class, Tile16SlotClass::kUnused);

  const auto overlay = ClassifyTile16Slot(loaded, 2);
  EXPECT_EQ(overlay.slot_class, Tile16SlotClass::kAsmReferenced);
  EXPECT_TRUE(overlay.asm_referenced);
  EXPECT_EQ(overlay.map_uses, 0);
  EXPECT_EQ(loaded.unused_count, 2);

  const auto maps_only = Sample(false);
  EXPECT_EQ(ClassifyTile16Slot(maps_only, 2).slot_class,
            Tile16SlotClass::kUnused);
  EXPECT_FALSE(ClassifyTile16Slot(maps_only, 2).asm_referenced);
  EXPECT_EQ(maps_only.unused_count, 3);
  EXPECT_NE(Tile16UnusedSourceText(loaded).find("no overlay/ASM"),
            std::string::npos);
  EXPECT_NE(Tile16UnusedSourceText(maps_only).find("not loaded"),
            std::string::npos);
}

TEST(Tile16SlotIndexTest, NextUnusedWalksForwardThenWraps) {
  const auto snapshot = Sample(true);
  EXPECT_EQ(FindNextUnusedTile16(snapshot, -1), 1);
  EXPECT_EQ(FindNextUnusedTile16(snapshot, 0), 1);
  EXPECT_EQ(FindNextUnusedTile16(snapshot, 1), 3);
  EXPECT_EQ(FindNextUnusedTile16(snapshot, 3), 1);
  EXPECT_EQ(FindNextUnusedTile16(snapshot, 4), 1);
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, -1), 1);
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, 1), 3);
  EXPECT_FALSE(
      FindFirstUnusedTile16(Snapshot({2, 4}, {}, true), 0).has_value());

  const auto filtered = FilterTile16DisplayOrder(
      snapshot, Tile16UsageFilter::kUnused, {4, 3, 2, 1, 0});
  ASSERT_TRUE(filtered.replace_order);
  EXPECT_EQ(filtered.order, (std::vector<int>{1, 3}));

  const auto used =
      FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kUsed, {4, 0, 1});
  ASSERT_TRUE(used.replace_order);
  EXPECT_EQ(used.order, (std::vector<int>{4, 0, 2}));

  const auto all =
      FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kAll, {0, 1});
  EXPECT_FALSE(all.replace_order);
}

}  // namespace
}  // namespace yaze::editor
