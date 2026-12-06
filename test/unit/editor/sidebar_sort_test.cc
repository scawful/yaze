#include "app/editor/menu/activity_bar.h"

#include <string>
#include <unordered_set>
#include <vector>

#include "app/editor/menu/status_bar.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/widgets/themed_widgets.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze::editor {
namespace {

// Alias for brevity.
using Vec = std::vector<std::string>;
using Set = std::unordered_set<std::string>;

TEST(SidebarSortTest, IdentityWhenNoPrefs) {
  Vec input = {"Overworld", "Dungeon", "Graphics"};
  auto out = ActivityBar::SortCategories(input, /*order=*/{}, /*pinned=*/{},
                                         /*hidden=*/{});
  EXPECT_EQ(out, input);
}

TEST(SidebarSortTest, HiddenCategoriesAreFilteredOut) {
  Vec input = {"Overworld", "Dungeon", "Graphics"};
  Set hidden = {"Dungeon"};
  auto out =
      ActivityBar::SortCategories(input, /*order=*/{}, /*pinned=*/{}, hidden);
  EXPECT_EQ(out, Vec({"Overworld", "Graphics"}));
}

TEST(SidebarSortTest, PinnedRendersFirstInInputOrder) {
  Vec input = {"Overworld", "Dungeon", "Graphics", "Palette"};
  Set pinned = {"Graphics", "Overworld"};
  auto out = ActivityBar::SortCategories(input, /*order=*/{}, pinned,
                                         /*hidden=*/{});
  // Pinned preserves input order (Overworld before Graphics because Overworld
  // appears first in the input), not the pinned-set's iteration order.
  ASSERT_EQ(out.size(), 4u);
  EXPECT_EQ(out[0], "Overworld");
  EXPECT_EQ(out[1], "Graphics");
}

TEST(SidebarSortTest, OrderedSubsetRespectsUserOrder) {
  Vec input = {"Overworld", "Dungeon", "Graphics", "Palette"};
  Vec order = {"Palette", "Dungeon", "Graphics", "Overworld"};
  auto out = ActivityBar::SortCategories(input, order, /*pinned=*/{},
                                         /*hidden=*/{});
  EXPECT_EQ(out, Vec({"Palette", "Dungeon", "Graphics", "Overworld"}));
}

TEST(SidebarSortTest, NewcomersSortAlphabeticallyAfterOrdered) {
  // "Sprite" and "Music" weren't in the saved order — they arrived after a
  // build upgrade added new categories.
  Vec input = {"Overworld", "Dungeon", "Sprite", "Music"};
  Vec order = {"Dungeon", "Overworld"};  // Only covers the old two.
  auto out = ActivityBar::SortCategories(input, order, /*pinned=*/{},
                                         /*hidden=*/{});
  EXPECT_EQ(out, Vec({"Dungeon", "Overworld", "Music", "Sprite"}));
}

TEST(SidebarSortTest, PinnedAndOrderedDontDoubleCount) {
  // Entries that appear in both `pinned` and `order` render as pinned,
  // never again later in the output.
  Vec input = {"Overworld", "Dungeon", "Graphics"};
  Vec order = {"Dungeon", "Graphics", "Overworld"};
  Set pinned = {"Graphics"};
  auto out = ActivityBar::SortCategories(input, order, pinned, /*hidden=*/{});
  // Pinned: Graphics. Ordered (pinned-excluded): Dungeon, Overworld.
  EXPECT_EQ(out, Vec({"Graphics", "Dungeon", "Overworld"}));
}

TEST(SidebarSortTest, HiddenWinsOverPinned) {
  // If the user both pinned and hid a category, hidden wins — pinning does
  // not re-show a hidden entry. This matches the menu's precedence.
  Vec input = {"Overworld", "Dungeon"};
  Set pinned = {"Dungeon"};
  Set hidden = {"Dungeon"};
  auto out = ActivityBar::SortCategories(input, /*order=*/{}, pinned, hidden);
  EXPECT_EQ(out, Vec({"Overworld"}));
}

TEST(SidebarSortTest, EmptyInputYieldsEmptyOutput) {
  Vec input;
  Set pinned = {"Graphics"};  // Pinned only matters if present in input.
  auto out = ActivityBar::SortCategories(input, /*order=*/{}, pinned,
                                         /*hidden=*/{});
  EXPECT_TRUE(out.empty());
}

TEST(SidebarSortTest, OrderEntriesNotInInputAreIgnored) {
  // Stale category names in `order` (e.g., removed in a later build) must
  // not appear in the output — `input` is authoritative.
  Vec input = {"Overworld", "Dungeon"};
  Vec order = {"DeletedCategory", "Dungeon", "Overworld"};
  auto out = ActivityBar::SortCategories(input, order, /*pinned=*/{},
                                         /*hidden=*/{});
  EXPECT_EQ(out, Vec({"Dungeon", "Overworld"}));
}

TEST(SidebarSortTest, OnlyRoomSelectorAndEntranceWindowsRequireWindowMode) {
  EXPECT_TRUE(
      WindowSidebar::IsDungeonWindowModeTarget("dungeon.room_selector"));
  EXPECT_FALSE(WindowSidebar::IsDungeonWindowModeTarget("dungeon.room_matrix"));
  EXPECT_FALSE(WindowSidebar::IsDungeonWindowModeTarget("dungeon.room_42"));

  EXPECT_FALSE(WindowSidebar::IsDungeonWindowModeTarget("dungeon.workbench"));
  EXPECT_FALSE(
      WindowSidebar::IsDungeonWindowModeTarget("dungeon.object_selector"));
  EXPECT_FALSE(WindowSidebar::IsDungeonWindowModeTarget("dungeon.door_editor"));
  EXPECT_FALSE(
      WindowSidebar::IsDungeonWindowModeTarget("dungeon.sprite_editor"));
  EXPECT_FALSE(WindowSidebar::IsDungeonWindowModeTarget("dungeon.item_editor"));
  EXPECT_FALSE(
      WindowSidebar::IsDungeonWindowModeTarget("dungeon.palette_editor"));
  EXPECT_FALSE(
      WindowSidebar::IsDungeonWindowModeTarget("dungeon.custom_collision"));
  EXPECT_FALSE(WindowSidebar::IsDungeonWindowModeTarget("dungeon.water_fill"));
  EXPECT_FALSE(
      WindowSidebar::IsDungeonWindowModeTarget("dungeon.minecart_tracks"));
  EXPECT_TRUE(
      WindowSidebar::IsDungeonWindowModeTarget("dungeon.entrance_list"));
  EXPECT_TRUE(
      WindowSidebar::IsDungeonWindowModeTarget("dungeon.entrance_properties"));
  EXPECT_FALSE(
      WindowSidebar::IsDungeonWindowModeTarget("dungeon.object_tile_editor"));
}

TEST(ActivityBarGeometryTest, BarWidthAndFooterStayClearAcrossScaleMatrix) {
  ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  auto& theme_mgr = gui::ThemeManager::Get();
  theme_mgr.SetInterfaceScale(1.0f);
  theme_mgr.ApplyTheme(gui::kCharcoalThemeName);

  WorkspaceWindowManager window_manager;
  window_manager.SetSidebarVisible(true);
  UserSettings user_settings;
  user_settings.prefs().show_status_bar = true;
  ActivityBar bar(window_manager, []() { return false; }, [](bool) {}, {});
  bar.SetUserSettings(&user_settings);

  const std::vector<std::string> categories = {
      "Overworld", "Dungeon", "Graphics", "Palette", "Sprite",
      "Music",     "Message", "Emulator", "Agent",   "Settings"};
  const std::unordered_set<std::string> active_categories = {"Overworld"};

  constexpr float kScales[] = {0.9f, 1.0f, 1.25f, 1.5f};
  float prev_bar_width = 0.0f;
  float prev_status_height = 0.0f;
  for (float scale : kScales) {
    ImGui::GetStyle().FontScaleMain = scale;
    theme_mgr.UpdateTransition();

    const float status_h = StatusBar::GetScaledHeight();
    EXPECT_GT(status_h, prev_status_height);
    prev_status_height = status_h;

    for (int i = 0; i < 2; ++i) {
      ImGui::NewFrame();
      bar.Render(0, "Overworld", categories, active_categories,
                 []() { return true; });
      ImGui::Render();
    }

    const ImGuiWindow* bar_win = ImGui::FindWindowByName("##ActivityBar");
    const ImGuiWindow* cat_win = nullptr;
    for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
      if (w->Active && std::string(w->Name).find("##ActivityBarCategories") !=
                           std::string::npos) {
        cat_win = w;
        break;
      }
    }
    ASSERT_NE(bar_win, nullptr);
    ASSERT_NE(cat_win, nullptr);

    EXPECT_GE(bar_win->Size.x, gui::IconSize::ActivityBar().x);
    EXPECT_GT(bar_win->Size.x, prev_bar_width);
    prev_bar_width = bar_win->Size.x;

    // Categories scroll region must not collide with bottom More Actions btn.
    EXPECT_LE(cat_win->Pos.y + cat_win->Size.y + gui::IconSize::Large().y,
              bar_win->Pos.y + bar_win->Size.y + 1.0f);
  }

  ImGui::GetStyle().FontScaleMain = 1.0f;
  theme_mgr.SetInterfaceScale(1.0f);
  theme_mgr.ApplyClassicYazeTheme(gui::DensityPreset::kNormal);
  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(prev_ctx);
}

TEST(SidebarSortTest, ReorderFromEmptyOrderKeepsUntouchedIconsInPlace) {
  const std::vector<std::string> visible = {"Dungeon", "Overworld", "Message",
                                            "Sprite"};
  const std::unordered_set<std::string> pinned = {"Dungeon"};

  const auto before_reordered = ActivityBar::ReorderCategories(
      visible, {}, pinned, "Sprite", "Overworld", /*insert_after=*/false);
  EXPECT_EQ(before_reordered,
            (std::vector<std::string>{"Sprite", "Overworld", "Message"}));

  // Sorting all visible categories with the new order keeps "Overworld" ahead
  // of "Message" instead of re-sorting untouched entries alphabetically.
  EXPECT_EQ(
      ActivityBar::SortCategories(visible, before_reordered, pinned, {}),
      (std::vector<std::string>{"Dungeon", "Sprite", "Overworld", "Message"}));

  const auto after_reordered = ActivityBar::ReorderCategories(
      visible, {}, pinned, "Overworld", "Sprite", /*insert_after=*/true);
  EXPECT_EQ(after_reordered,
            (std::vector<std::string>{"Message", "Sprite", "Overworld"}));
}

TEST(SidebarSortTest, ReorderPreservesHiddenItemsInCurrentOrder) {
  const std::vector<std::string> visible = {"Overworld", "Message", "Sprite"};
  const std::vector<std::string> current_order = {"Overworld", "Music",
                                                  "Sprite", "Message"};

  const auto reordered = ActivityBar::ReorderCategories(
      visible, current_order, /*pinned=*/{}, "Sprite", "Overworld",
      /*insert_after=*/false);
  EXPECT_EQ(reordered, (std::vector<std::string>{"Sprite", "Overworld",
                                                 "Message", "Music"}));
}

TEST(SidebarSortTest, ReorderRejectsPinnedAndSelfDrops) {
  const std::vector<std::string> visible = {"Dungeon", "Overworld", "Message",
                                            "Sprite"};
  const std::vector<std::string> current_order = {"Overworld", "Message",
                                                  "Sprite"};
  const std::unordered_set<std::string> pinned = {"Dungeon"};

  EXPECT_EQ(ActivityBar::ReorderCategories(visible, current_order, pinned,
                                           "Sprite", "Sprite", false),
            current_order);
  EXPECT_EQ(ActivityBar::ReorderCategories(visible, current_order, pinned,
                                           "Sprite", "Dungeon", false),
            current_order);
  EXPECT_EQ(ActivityBar::ReorderCategories(visible, current_order, pinned,
                                           "Dungeon", "Sprite", true),
            current_order);
  EXPECT_EQ(ActivityBar::ReorderCategories(visible, current_order, pinned,
                                           "Unknown", "Sprite", false),
            current_order);
}

}  // namespace
}  // namespace yaze::editor
