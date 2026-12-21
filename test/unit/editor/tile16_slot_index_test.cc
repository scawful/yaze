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
  const auto target = popup->GetID("Unplaced (2)");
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

// Dedicated W1 bank view: IDs 0 and 4 are placed on W1 maps, 1/2/3/5 have no
// W1 placement. W0 may place the same numeric IDs; its counts are not part of
// this snapshot because the W1 bank has distinct backing.
// Slots 1/2/3/5 are also nonblank inherited untouched duplicates of W0; blank
// slots would never be offered.
Tile16UsageSnapshot W1Snapshot() {
  auto snapshot = Snapshot({3, 0, 0, 0, 1, 0}, {}, true);
  snapshot.allocation_gate.restricted = true;
  for (int i = 0; i < kTile16AllocationSourceCount; ++i) {
    snapshot.allocation_gate.MarkProven(static_cast<Tile16AllocationSource>(i));
  }
  for (int id : {1, 2, 3, 5}) {
    snapshot.allocation_gate.MarkInherited(id);
  }
  return snapshot;
}

// Synthetic repeated nonzero words: no project data, no hardcoded slot IDs.
Tile16Words Repeated(uint32_t word) {
  return {word, word, word, word};
}

TEST(Tile16AllocationGateTest, AbyssReservationsSurviveMissingCatalogRows) {
  auto snapshot = W1Snapshot();
  snapshot.tile_count = 0x1000;
  snapshot.map_counts.assign(snapshot.tile_count, 0);
  snapshot.asm_hit.assign(snapshot.tile_count, 0);
  auto& gate = snapshot.allocation_gate;
  using Source = Tile16AllocationSource;
  gate.MarkGap(Source::kReservations, "unknown");
  gate.MarkGap(Source::kCustomRules, "unknown");
  gate.BlockKnownAbyssSlots();
  EXPECT_FALSE(gate.AllProven());
  gate.MarkProven(Source::kReservations);
  EXPECT_FALSE(gate.AllProven());
  gate.MarkProven(Source::kCustomRules);
  for (int id : {0x300, 0x301, 0x480, 0x142, 0x695, 0x697, 0xAE8}) {
    gate.MarkInherited(id);
    EXPECT_TRUE(Tile16AllocationRefusal(snapshot, id).has_value()) << id;
  }
  EXPECT_EQ(gate.blocked.at(0x301), Source::kReservations);
  EXPECT_EQ(gate.blocked.at(0x142), Source::kCustomRules);
  for (int id : {0x302, 0x481}) {
    gate.MarkInherited(id);
    EXPECT_FALSE(Tile16AllocationRefusal(snapshot, id).has_value()) << id;
  }
  gate.restricted = false;
  EXPECT_FALSE(Tile16AllocationRefusal(snapshot, 0x301).has_value());
}

TEST(Tile16AllocationGateTest, InheritedUntouchedDuplicateNeedsEveryProof) {
  const Tile16Words dup = Repeated(0x00010123);  // id, palette, flags nonzero
  // Positive: nonblank, equals W0, original W1 == original W0, nothing moved.
  EXPECT_TRUE(IsInheritedUntouchedTile16(dup, dup, dup, dup));

  // Equality of the current W1 and W0 definitions alone is never enough.
  EXPECT_FALSE(IsInheritedUntouchedTile16(dup, dup, Repeated(0x44), dup));
  EXPECT_FALSE(IsInheritedUntouchedTile16(dup, dup, dup, Repeated(0x44)));
  EXPECT_FALSE(
      IsInheritedUntouchedTile16(dup, dup, Repeated(0x44), Repeated(0x44)));

  // Unsaved changed W1 (original W1 == W0 but the current W1 moved) is
  // negative, even when the edit happens to make it differ from W0.
  const Tile16Words edited = Repeated(0x00010124);
  EXPECT_FALSE(IsInheritedUntouchedTile16(edited, dup, dup, dup));
  // ...and an edit that converges on a changed W0 is still not untouched.
  EXPECT_FALSE(IsInheritedUntouchedTile16(edited, edited, dup, dup));
  // An edited W0 with an untouched W1 is not inherited either.
  EXPECT_FALSE(IsInheritedUntouchedTile16(dup, edited, dup, dup));
}

TEST(Tile16AllocationGateTest, SavedUnplacedCopyIsNotInheritedOnReopen) {
  // Packed TileInfo tuples, in the editor's PackTileInfo format. The W2
  // copy of $CE3 changes its bottom right palette without losing X flip.
  const Tile16Words initial{0x000701ee, 0x000701ee, 0x000701ee, 0x000701fd};
  const Tile16Words copy{0x000400d1, 0x020400d1, 0x000400d2, 0x020200d2};
  EXPECT_TRUE(IsInheritedUntouchedTile16(initial, initial, initial, initial));
  EXPECT_FALSE(IsInheritedUntouchedTile16(copy, initial, initial, initial));
  EXPECT_FALSE(IsInheritedUntouchedTile16(copy, initial, copy, initial));
  EXPECT_FALSE(IsInheritedUntouchedTile16(initial, copy, initial, copy));
  // A single saved palette edit on an otherwise matching pair also counts.
  auto changed = copy;
  changed[3] = 0x020400d2;
  EXPECT_FALSE(IsInheritedUntouchedTile16(copy, changed, copy, changed));
}

TEST(Tile16AllocationGateTest, BlankIsNeverAPositiveCandidate) {
  const Tile16Words blank{};
  EXPECT_TRUE(IsBlankTile16Words(blank));
  EXPECT_FALSE(IsInheritedUntouchedTile16(blank, blank, blank, blank));
  // One nonzero word in one quadrant is nonblank.
  Tile16Words one = blank;
  one[3] = 1;
  EXPECT_FALSE(IsBlankTile16Words(one));
  EXPECT_TRUE(IsInheritedUntouchedTile16(one, one, one, one));
}

TEST(Tile16AllocationGateTest, EveryFieldParticipatesInTheComparison) {
  const Tile16Words base = Repeated(0x00000012);
  // id (bits 0-15), palette (16-23), vertical/horizontal mirror and priority
  // (24-26) each differing in a single quadrant breaks the match.
  for (uint32_t bit : {0u, 15u, 16u, 20u, 24u, 25u, 26u}) {
    Tile16Words other = base;
    other[2] ^= (1u << bit);
    EXPECT_FALSE(IsInheritedUntouchedTile16(other, base, base, base)) << bit;
    EXPECT_FALSE(IsInheritedUntouchedTile16(base, other, base, base)) << bit;
    EXPECT_FALSE(IsInheritedUntouchedTile16(base, base, other, base)) << bit;
    EXPECT_FALSE(IsInheritedUntouchedTile16(base, base, base, other)) << bit;
  }
}

TEST(Tile16AllocationGateTest, OnlyMarkedInheritedSlotsAreOffered) {
  auto snapshot = W1Snapshot();
  // Slots 1-3 lose their provenance (blank, or differ from W0): never offered,
  // even though they have no placement and no source names them.
  for (int id : {1, 2, 3}) {
    snapshot.allocation_gate.inherited.erase(id);
  }
  const auto refusal = Tile16AllocationRefusal(snapshot, 3);
  ASSERT_TRUE(refusal.has_value());
  EXPECT_NE(refusal->find("nonblank"), std::string::npos);
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, -1), 5);
  // Browsing still lists them as unused.
  EXPECT_EQ(FindNextUnusedTile16(snapshot, 2), 3);
  // With no provable candidate at all nothing is allocatable.
  snapshot.allocation_gate.inherited.clear();
  EXPECT_FALSE(FindFirstUnusedTile16(snapshot, -1).has_value());
  EXPECT_EQ(FindNextUnusedTile16(snapshot, -1), 1);
}

TEST(Tile16AllocationGateTest, AsmConstantScanIsLabelledAsHeuristic) {
  auto snapshot = W1Snapshot();
  snapshot.asm_hit[1] = 1;
  snapshot.asm_users[1] = "project ASM constant";
  snapshot.asm_hit[2] = 1;
  snapshot.asm_users[2] = "tile16_pins.json";
  const auto heuristic = Tile16AllocationRefusal(snapshot, 1);
  ASSERT_TRUE(heuristic.has_value());
  EXPECT_NE(heuristic->find("heuristic"), std::string::npos);
  const auto ledger = Tile16AllocationRefusal(snapshot, 2);
  ASSERT_TRUE(ledger.has_value());
  EXPECT_EQ(ledger->find("heuristic"), std::string::npos);
  EXPECT_NE(ledger->find("pin ledger"), std::string::npos);
}

TEST(Tile16AllocationGateTest, UnrestrictedSnapshotsKeepGenericBehavior) {
  auto snapshot = Sample(true);
  // Even a fully unproven gate changes nothing unless the bank is W1.
  EXPECT_FALSE(snapshot.allocation_gate.restricted);
  EXPECT_FALSE(snapshot.allocation_gate.AllProven());
  for (int id = 0; id < snapshot.tile_count; ++id) {
    EXPECT_FALSE(Tile16AllocationRefusal(snapshot, id).has_value()) << id;
  }
  EXPECT_TRUE(Tile16AllocationGateText(snapshot).empty());
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, -1), 1);
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, 1), 3);
}

TEST(Tile16AllocationGateTest, ProvenW1AllocatesOnlyFreeSlots) {
  auto snapshot = W1Snapshot();
  EXPECT_TRUE(Tile16AllocationGateText(snapshot).empty());
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, -1), 1);
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, 1), 2);
  // A W0 placement of the same numeric ID is independent backing: it is not in
  // this snapshot, so the ID stays allocatable. A W1 placement is not.
  EXPECT_FALSE(Tile16AllocationRefusal(snapshot, 2).has_value());
  const auto placed = Tile16AllocationRefusal(snapshot, 0);
  ASSERT_TRUE(placed.has_value());
  EXPECT_NE(placed->find("placed"), std::string::npos);
  EXPECT_TRUE(Tile16AllocationRefusal(snapshot, -1).has_value());
  EXPECT_TRUE(
      Tile16AllocationRefusal(snapshot, snapshot.tile_count).has_value());

  snapshot.protected_ids.insert(1);
  EXPECT_TRUE(Tile16AllocationRefusal(snapshot, 1).has_value());
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, -1), 2);
}

TEST(Tile16AllocationGateTest, EventStreamAndAsmHitsBlockEvenWhenPartial) {
  auto snapshot = W1Snapshot();
  // Partial overlay/ASM data (asm_data_available false) must still block.
  snapshot.asm_data_available = false;
  snapshot.asm_hit[1] = 1;
  FinalizeTile16UsageSnapshot(&snapshot);
  const auto refusal = Tile16AllocationRefusal(snapshot, 1);
  ASSERT_TRUE(refusal.has_value());
  EXPECT_NE(refusal->find("event stream"), std::string::npos);
  EXPECT_EQ(FindFirstUnusedTile16(snapshot, -1), 2);
}

TEST(Tile16AllocationGateTest, AbyssReviewDoesNotAuthorizeAllocation) {
  auto snapshot = W1Snapshot();
  auto& gate = snapshot.allocation_gate;
  gate.MarkGap(Tile16AllocationSource::kReservations, "unverified");
  gate.Block(Tile16AllocationSource::kFormations, 1);
  snapshot.asm_data_available = false;
  snapshot.asm_hit[3] = 1;
  const auto filter = Tile16UsageFilter::kAbyssCandidates;
  EXPECT_EQ(CountMatchingTile16Slots(snapshot, filter), 2);
  EXPECT_EQ(FilterTile16DisplayOrder(snapshot, filter, {}).order,
            (std::vector<int>{2, 5}));
  EXPECT_EQ(FindNextMatchingTile16(snapshot, filter, 2, 1), 5);
  EXPECT_EQ(FindNextMatchingTile16(snapshot, filter, 2, -1), 5);
  EXPECT_FALSE(FindFirstUnusedTile16(snapshot, -1).has_value());
  gate.inherited.erase(2);
  EXPECT_EQ(CountMatchingTile16Slots(snapshot, filter), 1);
  gate.restricted = false;
  EXPECT_EQ(CountMatchingTile16Slots(snapshot, filter), 0);
  EXPECT_FALSE(FindFirstUnusedTile16(snapshot, -1));
}

TEST(Tile16AllocationGateTest, EveryNamedSourceBlocksItsIds) {
  for (int i = 0; i < kTile16AllocationSourceCount; ++i) {
    const auto source = static_cast<Tile16AllocationSource>(i);
    auto snapshot = W1Snapshot();
    snapshot.allocation_gate.Block(source, 1);
    snapshot.allocation_gate.Block(source, 2);
    const auto refusal = Tile16AllocationRefusal(snapshot, 1);
    ASSERT_TRUE(refusal.has_value()) << Tile16AllocationSourceLabel(source);
    EXPECT_NE(refusal->find(Tile16AllocationSourceLabel(source)),
              std::string::npos);
    EXPECT_EQ(FindFirstUnusedTile16(snapshot, -1), 3)
        << Tile16AllocationSourceLabel(source);
    // Other free slots stay open.
    EXPECT_FALSE(Tile16AllocationRefusal(snapshot, 5).has_value());
  }
}

TEST(Tile16AllocationGateTest, UnprovenSourceClosesW1AllocationOnly) {
  for (int i = 0; i < kTile16AllocationSourceCount; ++i) {
    const auto source = static_cast<Tile16AllocationSource>(i);
    auto snapshot = W1Snapshot();
    snapshot.allocation_gate.MarkGap(source, "cannot read it");
    const std::string text = Tile16AllocationGateText(snapshot);
    EXPECT_NE(text.find(Tile16AllocationSourceLabel(source)),
              std::string::npos);
    EXPECT_NE(text.find("cannot read it"), std::string::npos);
    // Exactly the named gap, not every source.
    for (int other = 0; other < kTile16AllocationSourceCount; ++other) {
      if (other != i) {
        EXPECT_EQ(text.find(Tile16AllocationSourceLabel(
                      static_cast<Tile16AllocationSource>(other))),
                  std::string::npos)
            << text;
      }
    }
    for (int id = 0; id < snapshot.tile_count; ++id) {
      EXPECT_TRUE(Tile16AllocationRefusal(snapshot, id).has_value()) << id;
    }
    EXPECT_FALSE(FindFirstUnusedTile16(snapshot, -1).has_value());

    // Browsing and generic navigation are untouched by the gap.
    EXPECT_EQ(FindNextUnusedTile16(snapshot, -1), 1);
    EXPECT_EQ(snapshot.unused_count, 4);
    EXPECT_EQ(CountMatchingTile16Slots(snapshot, Tile16UsageFilter::kUnused),
              4);
    EXPECT_EQ(FilterTile16DisplayOrder(snapshot, Tile16UsageFilter::kUnused, {})
                  .order,
              (std::vector<int>{1, 2, 3, 5}));
    EXPECT_TRUE(Tile16MatchesUsageFilter(snapshot, Tile16UsageFilter::kAll, 0));
  }
}

TEST(Tile16AllocationGateTest, FreshGateIsUnprovenUntilEverySourceIsRead) {
  auto snapshot = Snapshot({0, 0, 0}, {}, true);
  snapshot.allocation_gate.restricted = true;
  EXPECT_FALSE(FindFirstUnusedTile16(snapshot, -1).has_value());
  const std::string text = Tile16AllocationGateText(snapshot);
  for (int i = 0; i < kTile16AllocationSourceCount; ++i) {
    EXPECT_NE(text.find(Tile16AllocationSourceLabel(
                  static_cast<Tile16AllocationSource>(i))),
              std::string::npos)
        << text;
  }
}

TEST(Tile16AllocationGateTest, RevalidationFollowsSourceChanges) {
  auto snapshot = W1Snapshot();
  ASSERT_FALSE(Tile16AllocationRefusal(snapshot, 1).has_value());
  // A later source read (clone use, or redo after undo) names the slot.
  snapshot.allocation_gate.Block(Tile16AllocationSource::kPageOverrides, 1);
  EXPECT_TRUE(Tile16AllocationRefusal(snapshot, 1).has_value());
  // The same read failing closes every slot until it is proven again.
  snapshot.allocation_gate.MarkGap(Tile16AllocationSource::kCatalog, "gone");
  EXPECT_TRUE(Tile16AllocationRefusal(snapshot, 5).has_value());
  snapshot.allocation_gate.MarkProven(Tile16AllocationSource::kCatalog);
  EXPECT_FALSE(Tile16AllocationRefusal(snapshot, 5).has_value());
  EXPECT_TRUE(Tile16AllocationRefusal(snapshot, 1).has_value());
  snapshot.allocation_gate.blocked.clear();
  EXPECT_FALSE(Tile16AllocationRefusal(snapshot, 1).has_value());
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
  EXPECT_FALSE(FindNextUnusedTile16(maps_only, -1));
  EXPECT_FALSE(FindFirstUnusedTile16(maps_only, -1));
  EXPECT_TRUE(Tile16AllocationRefusal(maps_only, 1));
  EXPECT_NE(Tile16UnusedSourceText(maps_only).find("Unverified"),
            std::string::npos);
  EXPECT_EQ(FindNextMatchingTile16(maps_only, Tile16UsageFilter::kUnused, 1, 1),
            2);
  EXPECT_EQ(
      FindNextMatchingTile16(maps_only, Tile16UsageFilter::kUnused, 3, -1), 2);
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

  EXPECT_EQ(AllTile16UsageFilters().size(), 12u);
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
