#include "app/editor/overworld/tile16/tile16_slot_index.h"

#include <string>

#include "app/editor/overworld/ui/tiles/tile16_selector_toolbar.h"
#include "app/gui/automation/widget_id_registry.h"
#include "gtest/gtest.h"
#include "imgui/imgui_internal.h"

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

class Tile16SelectorToolbarTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.DisplaySize = ImVec2(640, 480);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    Frame();
    Frame();
  }

  void TearDown() override {
    registry_.Clear();
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_);
  }

  void Frame() {
    registry_.Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20, 20));
    ImGui::SetNextWindowSize(ImVec2(108, 180));
    ImGui::Begin("Tile16 toolbar", nullptr,
                 ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_HorizontalScrollbar);
    const auto action = DrawTile16SelectorToolbar(usage_, filter_, selected_);
    if (action.filter)
      filter_ = *action.filter;
    if (action.select_tile)
      selected_ = *action.select_tile;
    if (action.clone_selected)
      ++clones_;
    if (ImGui::GetItemID() == ImGui::GetID("Actions"))
      actions_ = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    ImGui::End();
    ImGui::Render();
  }

  void Click(ImVec2 point) {
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(point.x, point.y);
    Frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    Frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    Frame();
    Frame();
  }

  void ClickRegistered(const char* path) {
    const auto widget = registry_.GetWidgetInfo(path);
    ASSERT_TRUE(widget.has_value()) << path;
    ASSERT_TRUE(widget->visible && widget->enabled) << path;
    const auto& bounds = widget->bounds;
    Click(ImVec2((bounds.min_x + bounds.max_x) / 2,
                 (bounds.min_y + bounds.max_y) / 2));
  }

  void CloneShortcut() {
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiMod_Shift, true);
    io.AddKeyEvent(ImGuiKey_D, true);
    Frame();
    io.AddKeyEvent(ImGuiKey_D, false);
    io.AddKeyEvent(ImGuiMod_Shift, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    Frame();
  }

  gui::WidgetIdRegistry& registry_ = gui::WidgetIdRegistry::Instance();
  ImGuiContext* previous_ = nullptr;
  ImGuiContext* context_ = nullptr;
  Tile16UsageSnapshot usage_ = Sample(true);
  Tile16UsageFilter filter_ = Tile16UsageFilter::kAll;
  int selected_ = 1;
  int clones_ = 0;
  ImRect actions_;
};

TEST_F(Tile16SelectorToolbarTest,
       NarrowHostWrapsAndDispatchesFilterAndActions) {
  const auto combo = registry_.GetWidgetInfo("combo:tile16_usage_filter");
  ASSERT_TRUE(combo.has_value());
  auto* host = ImGui::FindWindowByName("Tile16 toolbar");
  ASSERT_NE(host, nullptr);
  EXPECT_GE(actions_.Min.y, combo->bounds.max_y);
  EXPECT_GT(actions_.GetWidth(), 0);
  EXPECT_LE(combo->bounds.max_x, host->InnerClipRect.Max.x);
  EXPECT_LE(actions_.Max.x, host->InnerClipRect.Max.x);
  EXPECT_FLOAT_EQ(host->ScrollMax.x, 0.0f);
  ASSERT_NO_FATAL_FAILURE(ClickRegistered("combo:tile16_usage_filter"));
  ASSERT_EQ(context_->OpenPopupStack.Size, 1);
  auto* popup = context_->OpenPopupStack.back().Window;
  ASSERT_NE(popup, nullptr);
  // The combo choices use real ImGui Selectables. Locate the desired item
  // by its rendered ID so spacing and font size can change independently.
  const auto target = popup->GetID("Unused (2)");
  const float x = popup->WorkRect.GetCenter().x;
  for (float y = popup->InnerClipRect.Min.y + 1;
       y < popup->InnerClipRect.Max.y && context_->HoveredId != target;
       y += 3) {
    ImGui::GetIO().AddMousePosEvent(x, y);
    Frame();
  }
  ASSERT_EQ(context_->HoveredId, target);
  Click(ImGui::GetIO().MousePos);
  EXPECT_EQ(filter_, Tile16UsageFilter::kUnused);

  Click(actions_.GetCenter());
  ASSERT_NO_FATAL_FAILURE(ClickRegistered("menu_item:tile16_next_unused"));
  EXPECT_EQ(selected_, 3);
  EXPECT_EQ(clones_, 0);
  Click(actions_.GetCenter());
  ASSERT_NO_FATAL_FAILURE(ClickRegistered("menu_item:tile16_clone_unused"));
  EXPECT_EQ(clones_, 1);
  CloneShortcut();
  EXPECT_EQ(clones_, 2);
}

TEST_F(Tile16SelectorToolbarTest, UnindexedActionsAndShortcutCannotAllocate) {
  usage_ = {};
  Frame();
  Click(actions_.GetCenter());
  for (const char* path :
       {"menu_item:tile16_next_unused", "menu_item:tile16_clone_unused"}) {
    const auto widget = registry_.GetWidgetInfo(path);
    ASSERT_TRUE(widget.has_value()) << path;
    EXPECT_FALSE(widget->enabled);
  }
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  Frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  Frame();
  ASSERT_EQ(context_->OpenPopupStack.Size, 0);
  CloneShortcut();
  EXPECT_EQ(clones_, 0);
  EXPECT_EQ(selected_, 1);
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

TEST(Tile16SlotIndexTest, BrowseUnverifiedButNeverAllocate) {
  const auto snapshot = Sample(false);
  EXPECT_EQ(FindNextUnusedTile16(snapshot, -1), 1);
  EXPECT_FALSE(FindFirstUnusedTile16(snapshot, -1).has_value());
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

  EXPECT_EQ(AllTile16UsageFilters().size(), 11u);
  EXPECT_STREQ(Tile16UsageFilterLabel(Tile16UsageFilter::kUnusedInMap),
               "Unused in Map");
  EXPECT_STREQ(Tile16UsageFilterLabel(Tile16UsageFilter::kUnusedInArea),
               "Unused in Area");
  EXPECT_STREQ(Tile16UsageFilterLabel(Tile16UsageFilter::kExpandedOnly),
               "Expanded ($800+)");
  EXPECT_STREQ(Tile16UsageFilterLabel(Tile16UsageFilter::kDuplicates),
               "Duplicates");

  // Unused in Map / Unused in Area preserve preferred_order (so common terrain
  // tiles from other maps sort ahead of globally blank slots).
  EXPECT_EQ(CountMatchingTile16Slots(snapshot, Tile16UsageFilter::kUnusedInMap),
            snapshot.tile_count - 2);
  EXPECT_EQ(
      CountMatchingTile16Slots(snapshot, Tile16UsageFilter::kUnusedInArea),
      snapshot.tile_count - 2);
  const auto unused_in_area = FilterTile16DisplayOrder(
      snapshot, Tile16UsageFilter::kUnusedInArea, {4, 3, 2, 1, 0x802});
  ASSERT_TRUE(unused_in_area.replace_order);
  ASSERT_GE(unused_in_area.order.size(), 3u);
  EXPECT_EQ(unused_in_area.order[0], 4);
  EXPECT_EQ(unused_in_area.order[1], 3);
  EXPECT_EQ(unused_in_area.order[2], 0x802);
  EXPECT_FALSE(
      Tile16MatchesUsageFilter(snapshot, Tile16UsageFilter::kUnusedInArea, 1));
  EXPECT_FALSE(
      Tile16MatchesUsageFilter(snapshot, Tile16UsageFilter::kUnusedInArea, 2));
  EXPECT_TRUE(
      Tile16MatchesUsageFilter(snapshot, Tile16UsageFilter::kUnusedInMap, 2));
  EXPECT_FALSE(Tile16MatchesUsageFilter(
      snapshot, Tile16UsageFilter::kUnusedInMap, 0x802));

  // Unpopulated scope vectors match nothing rather than claiming every slot.
  const auto unscoped = Sample(true);
  EXPECT_EQ(CountMatchingTile16Slots(unscoped, Tile16UsageFilter::kUnusedInMap),
            0);
  EXPECT_EQ(
      CountMatchingTile16Slots(unscoped, Tile16UsageFilter::kUnusedInArea), 0);
}

}  // namespace
}  // namespace yaze::editor
