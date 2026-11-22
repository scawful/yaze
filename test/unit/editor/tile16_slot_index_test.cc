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

TEST(Tile16SlotIndexTest, ProtectedSlotsAreHiddenAndNeverAllocated) {
  auto snapshot = Sample(true);
  snapshot.protected_ids = {0, 1, 2};
  FinalizeTile16UsageSnapshot(&snapshot);
  auto all = FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kAll, {});
  EXPECT_TRUE(all.replace_order);
  EXPECT_EQ(all.order, (std::vector<int>{3, 4}));
  auto used = FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kUsed, {});
  EXPECT_EQ(used.order, (std::vector<int>{4}));
  EXPECT_EQ(FindNextUnusedTile16(snapshot, 0), 3);
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, 3), std::nullopt);
  EXPECT_EQ(CountMatchingTile16Slots(snapshot, Tile16UsageFilter::kAll), 2);
  EXPECT_EQ(CountMatchingTile16Slots(snapshot, Tile16UsageFilter::kUsed), 1);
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

TEST(Tile16SlotIndexTest, SupportsScopedSingleUseExpandedAndDuplicateFilters) {
  Tile16UsageSnapshot snapshot;
  snapshot.tile_count = 0x804;
  snapshot.map_counts.assign(snapshot.tile_count, 0);
  snapshot.asm_hit.assign(snapshot.tile_count, 0);
  snapshot.asm_data_available = true;
  snapshot.current_map_counts.assign(snapshot.tile_count, 0);
  snapshot.current_area_counts.assign(snapshot.tile_count, 0);
  snapshot.current_world_counts.assign(snapshot.tile_count, 0);
  snapshot.duplicate_hit.assign(snapshot.tile_count, 0);
  snapshot.duplicate_group_sizes.assign(snapshot.tile_count, 0);

  // Tile 1: multi-use global, in current map/area/world.
  snapshot.map_counts[1] = 4;
  snapshot.current_map_counts[1] = 1;
  snapshot.current_area_counts[1] = 2;
  snapshot.current_world_counts[1] = 4;

  // Tile 2: single-use global (not ASM), in current area & world only.
  snapshot.map_counts[2] = 1;
  snapshot.current_area_counts[2] = 1;
  snapshot.current_world_counts[2] = 1;

  // Tile 3: single map count PLUS ASM reference -> NOT single-use!
  snapshot.map_counts[3] = 1;
  snapshot.asm_hit[3] = 1;
  snapshot.current_world_counts[3] = 1;

  // Tile 4 & 0x802: visual duplicate pair; 0x802 is also expanded ($800+) &
  // used on current map.
  snapshot.map_counts[4] = 2;
  snapshot.duplicate_hit[4] = 1;
  snapshot.duplicate_group_sizes[4] = 2;

  snapshot.map_counts[0x802] = 3;
  snapshot.current_map_counts[0x802] = 2;
  snapshot.duplicate_hit[0x802] = 1;
  snapshot.duplicate_group_sizes[0x802] = 2;

  FinalizeTile16UsageSnapshot(&snapshot);
  EXPECT_EQ(snapshot.single_use_count, 1);
  EXPECT_EQ(snapshot.expanded_count, 4);
  EXPECT_EQ(snapshot.duplicate_count, 2);

  EXPECT_EQ(
      FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kCurrentMap, {})
          .order,
      (std::vector<int>{1, 0x802}));
  EXPECT_EQ(
      FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kCurrentArea, {})
          .order,
      (std::vector<int>{1, 2}));
  EXPECT_EQ(
      FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kCurrentWorld, {})
          .order,
      (std::vector<int>{1, 2, 3}));
  EXPECT_EQ(
      FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kSingleUse, {})
          .order,
      (std::vector<int>{2}));
  EXPECT_EQ(
      FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kExpandedOnly, {})
          .order,
      (std::vector<int>{0x800, 0x801, 0x802, 0x803}));
  EXPECT_EQ(
      FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kDuplicates, {})
          .order,
      (std::vector<int>{4, 0x802}));

  // Navigation wraps forward and backward across matching entries.
  EXPECT_EQ(
      FindNextMatchingTile16(snapshot, Tile16UsageFilter::kDuplicates, 4, 1),
      0x802);
  EXPECT_EQ(FindNextMatchingTile16(snapshot, Tile16UsageFilter::kDuplicates,
                                   0x802, 1),
            4);
  EXPECT_EQ(
      FindNextMatchingTile16(snapshot, Tile16UsageFilter::kDuplicates, 4, -1),
      0x802);

  EXPECT_EQ(AllTile16UsageFilters().size(), 9u);
  EXPECT_STREQ(Tile16UsageFilterLabel(Tile16UsageFilter::kExpandedOnly),
               "Expanded ($800+)");
  EXPECT_STREQ(Tile16UsageFilterLabel(Tile16UsageFilter::kDuplicates),
               "Duplicates");
}

}  // namespace
}  // namespace yaze::editor
