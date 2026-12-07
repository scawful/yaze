#include "app/editor/layout/layout_presets.h"

#include <algorithm>
#include <set>
#include <vector>

#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_selector.h"
#include "app/editor/dungeon/ui/window/item_editor_panel.h"
#include "app/editor/dungeon/ui/window/room_tag_editor_panel.h"
#include "app/editor/dungeon/ui/window/sprite_editor_panel.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
#include "core/features.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "rom/rom.h"

namespace yaze::editor {
namespace {

bool ContainsPanel(const std::vector<std::string>& panels,
                   const char* panel_id) {
  return std::find(panels.begin(), panels.end(), panel_id) != panels.end();
}

TEST(DungeonLayoutDefaultsTest, WorkbenchIsSoleDefaultSurface) {
  auto preset = LayoutPresets::GetDefaultPreset(EditorType::kDungeon);

  ASSERT_EQ(preset.default_visible_panels.size(), 1U);
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kDungeonWorkbench));
  EXPECT_TRUE(preset.dock_only_default_visible_panels);

  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonRoomSelector));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonObjectSelector));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonObjectEditor));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonRoomGraphics));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonRoomMatrix));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonDoorEditor));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonPaletteEditor));

  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonRoomSelector));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonObjectSelector));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonRoomGraphics));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonRoomMatrix));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonDoorEditor));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonPaletteEditor));

  auto selector_pos = preset.panel_positions.find(
      LayoutPresets::Panels::kDungeonObjectSelector);
  ASSERT_NE(selector_pos, preset.panel_positions.end());
  EXPECT_EQ(selector_pos->second, DockPosition::RightTop);

  EXPECT_EQ(
      preset.panel_positions.count(LayoutPresets::Panels::kDungeonObjectEditor),
      0U);

  auto graphics_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kDungeonRoomGraphics);
  ASSERT_NE(graphics_pos, preset.panel_positions.end());
  EXPECT_EQ(graphics_pos->second, DockPosition::RightTop);

  auto matrix_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kDungeonRoomMatrix);
  ASSERT_NE(matrix_pos, preset.panel_positions.end());
  EXPECT_EQ(matrix_pos->second, DockPosition::RightBottom);

  auto door_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kDungeonDoorEditor);
  ASSERT_NE(door_pos, preset.panel_positions.end());
  EXPECT_EQ(door_pos->second, DockPosition::RightBottom);

  auto palette_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kDungeonPaletteEditor);
  ASSERT_NE(palette_pos, preset.panel_positions.end());
  EXPECT_EQ(palette_pos->second, DockPosition::RightBottom);
}

TEST(DungeonLayoutDefaultsTest,
     StandaloneWorkflowDefaultsToNavigationWithoutToolClutter) {
  auto& use_workbench = core::FeatureFlags::get().dungeon.kUseWorkbench;
  const bool previous = use_workbench;
  use_workbench = false;
  const auto preset = LayoutPresets::GetDefaultPreset(EditorType::kDungeon);
  use_workbench = previous;

  ASSERT_EQ(preset.default_visible_panels.size(), 2U);
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kDungeonRoomMatrix));
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kDungeonEntrances));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonRoomSelector));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonObjectSelector));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonPaletteEditor));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonRoomGraphics));
}

TEST(DungeonLayoutDefaultsTest, ContextSnapshotExposesStableDungeonActions) {
  DungeonEditorV2 editor;
  const EditorContextSnapshot snapshot = editor.BuildContextSnapshot();
  EXPECT_EQ(snapshot.category, "Dungeon");
  EXPECT_NE(snapshot.title.find("Room 0x000"), std::string::npos);
  EXPECT_FALSE(snapshot.diagnostics.empty());
  EXPECT_TRUE(std::any_of(snapshot.actions.begin(), snapshot.actions.end(),
                          [](const EditorContextAction& action) {
                            return action.target == "dungeon.room_matrix";
                          }));
}

TEST(DungeonProjectLabelsPaletteTest,
     MatrixGroupPaletteAdaptsAcrossThemesAndRoundTripsHex) {
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  auto& tm = gui::ThemeManager::Get();
  const gui::Theme saved_theme = tm.GetCurrentTheme();

  // Dark surface theme
  gui::Theme dark_theme = saved_theme;
  dark_theme.name = "TestDark";
  dark_theme.surface = gui::Color{0.10f, 0.11f, 0.13f, 1.0f};
  tm.ApplyTheme(dark_theme);
  const auto dark_palette = dungeon_project_labels::DungeonMatrixGroupPalette();

  // Light surface theme
  gui::Theme light_theme = saved_theme;
  light_theme.name = "TestLight";
  light_theme.surface = gui::Color{0.94f, 0.94f, 0.96f, 1.0f};
  tm.ApplyTheme(light_theme);
  const auto light_palette =
      dungeon_project_labels::DungeonMatrixGroupPalette();

  std::set<ImU32> unique_dark(dark_palette.begin(), dark_palette.end());
  std::set<ImU32> unique_light(light_palette.begin(), light_palette.end());
  EXPECT_EQ(unique_dark.size(), 16U);
  EXPECT_EQ(unique_light.size(), 16U);

  double dark_lum_sum = 0.0;
  double light_lum_sum = 0.0;
  for (size_t i = 0; i < dark_palette.size(); ++i) {
    EXPECT_EQ((dark_palette[i] >> IM_COL32_A_SHIFT) & 0xFF, 255U);
    EXPECT_EQ((light_palette[i] >> IM_COL32_A_SHIFT) & 0xFF, 255U);
    dark_lum_sum +=
        gui::RelativeLuminance(ImGui::ColorConvertU32ToFloat4(dark_palette[i]));
    light_lum_sum += gui::RelativeLuminance(
        ImGui::ColorConvertU32ToFloat4(light_palette[i]));
  }
  // Light surfaces use richer (darker) categorical accents than dark surfaces.
  EXPECT_LT(light_lum_sum, dark_lum_sum);

  // Hex parsing and formatting round-trip cleanly.
  const auto parsed = dungeon_project_labels::ParseGroupColorHex("#40A8A1");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(dungeon_project_labels::FormatGroupColorHex(*parsed), "#40A8A1");
  const auto parsed_no_hash =
      dungeon_project_labels::ParseGroupColorHex("e0873b");
  ASSERT_TRUE(parsed_no_hash.has_value());
  EXPECT_EQ(dungeon_project_labels::FormatGroupColorHex(*parsed_no_hash),
            "#E0873B");
  EXPECT_FALSE(dungeon_project_labels::ParseGroupColorHex("#123").has_value());
  EXPECT_FALSE(
      dungeon_project_labels::ParseGroupColorHex("#GGGGGG").has_value());

  tm.ApplyTheme(saved_theme);
  ImGui::DestroyContext(ctx);
}

TEST(DungeonChooserEmptyStatesTest,
     RoomSelectorSpriteItemAndTagPanelsRenderClearFilterAndScrollAnchor) {
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(900.0f, 700.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  DungeonRoomStore rooms;
  int room_id = 0;

  DungeonRoomSelector selector(&rom);
  selector.set_rooms(&rooms);
  selector.SetFlatListViewForTesting(true);
  selector.set_current_room_id(0x04);
  EXPECT_TRUE(selector.has_pending_room_scroll_for_testing());

  // Flat list view resolves pending_scroll_room_id_ cleanly on render.
  gui::WidgetIdRegistry::Instance().Clear();
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(320.0f, 400.0f), ImGuiCond_Always);
  ImGui::Begin("FlatScrollHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  selector.DrawRoomBrowser();
  ImGui::End();
  ImGui::Render();
  EXPECT_FALSE(selector.has_pending_room_scroll_for_testing());

  // Unmatched room filter surfaces a 1-click Clear filter button.
  selector.SetRoomFilterForTesting("zzz_no_room_match_xyz");
  gui::WidgetIdRegistry::Instance().Clear();
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(320.0f, 400.0f), ImGuiCond_Always);
  ImGui::Begin("RoomEmptyHost", nullptr, ImGuiWindowFlags_NoSavedSettings);
  selector.DrawRoomBrowser();
  ImGui::End();
  ImGui::Render();
  EXPECT_TRUE(gui::WidgetIdRegistry::Instance()
                  .GetWidgetInfo("button:clear_room_filter")
                  .has_value());

  // Sprite, Item, and RoomTag panels surface Clear filter buttons on empty
  // search results and handle scaled font sizes cleanly.
  SpriteEditorPanel sprite_panel(&room_id, &rooms, nullptr);
  sprite_panel.SetSearchFilterForTesting("zzz_no_sprite_match_xyz");

  ItemEditorPanel item_panel(&room_id, &rooms, nullptr);
  item_panel.SetSearchFilterForTesting("zzz_no_item_match_xyz");

  RoomTagEditorPanel tag_panel;
  tag_panel.SetRooms(&rooms);
  tag_panel.SetCurrentRoomId(0);
  tag_panel.SetFilterTextForTesting("zzz_no_tag_match_xyz");

  for (float font_scale : {1.0f, 1.5f}) {
    ImGui::GetStyle().FontScaleMain = font_scale;
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(520.0f, 460.0f), ImGuiCond_Always);
    ImGui::Begin("DungeonPanelsEmptyHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    sprite_panel.DrawInWorkbench();
    ImGui::End();

    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(520.0f, 460.0f), ImGuiCond_Always);
    ImGui::Begin("DungeonItemsEmptyHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    item_panel.DrawInWorkbench();
    ImGui::End();

    ImGui::SetNextWindowPos(ImVec2(30.0f, 30.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(640.0f, 460.0f), ImGuiCond_Always);
    ImGui::Begin("DungeonTagsEmptyHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
    bool open = true;
    tag_panel.Draw(&open);
    ImGui::End();
    ImGui::Render();

    EXPECT_TRUE(
        gui::WidgetIdRegistry::Instance()
            .GetWidgetInfo("Dungeon/SpriteEditor/button:clear_sprite_filter")
            .has_value());
    EXPECT_TRUE(
        gui::WidgetIdRegistry::Instance()
            .GetWidgetInfo("Dungeon/ItemEditor/button:clear_item_filter")
            .has_value());
    EXPECT_TRUE(gui::WidgetIdRegistry::Instance()
                    .GetWidgetInfo("button:clear_room_tag_filter")
                    .has_value());
  }

  ImGui::DestroyContext(ctx);
}

}  // namespace
}  // namespace yaze::editor
