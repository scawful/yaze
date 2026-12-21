#include "app/editor/layout/layout_presets.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/overworld/ui/tiles/tile16_editor_view.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

bool ContainsPanel(const std::vector<std::string>& panels,
                   const char* panel_id) {
  return std::find(panels.begin(), panels.end(), panel_id) != panels.end();
}

TEST(LayoutPresetsTest, OverworldDefaultUsesMinimalWorkbenchArrangement) {
  auto preset = LayoutPresets::GetDefaultPreset(EditorType::kOverworld);

  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kOverworldCanvas));
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kOverworldTile16Selector));
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kOverworldScratch));
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kOverworldAreaGraphics));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kOverworldTile16Editor));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kOverworldMapProperties));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kOverworldItemList));
  EXPECT_TRUE(preset.dock_only_default_visible_panels);

  auto canvas_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kOverworldCanvas);
  ASSERT_NE(canvas_pos, preset.panel_positions.end());
  EXPECT_EQ(canvas_pos->second, DockPosition::Center);

  auto selector_pos = preset.panel_positions.find(
      LayoutPresets::Panels::kOverworldTile16Selector);
  ASSERT_NE(selector_pos, preset.panel_positions.end());
  EXPECT_EQ(selector_pos->second, DockPosition::Right);

  auto scratch_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kOverworldScratch);
  ASSERT_NE(scratch_pos, preset.panel_positions.end());
  EXPECT_EQ(scratch_pos->second, DockPosition::Right);

  auto area_graphics_pos = preset.panel_positions.find(
      LayoutPresets::Panels::kOverworldAreaGraphics);
  ASSERT_NE(area_graphics_pos, preset.panel_positions.end());
  EXPECT_EQ(area_graphics_pos->second, DockPosition::Right);
  EXPECT_FALSE(ContainsPanel(preset.optional_panels,
                             LayoutPresets::Panels::kOverworldAreaGraphics));

  auto editor_pos = preset.panel_positions.find(
      LayoutPresets::Panels::kOverworldTile16Editor);
  ASSERT_NE(editor_pos, preset.panel_positions.end());
  EXPECT_EQ(editor_pos->second, DockPosition::Right);
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kOverworldTile16Editor));

  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kOverworldMapProperties));

  auto item_list_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kOverworldItemList);
  ASSERT_NE(item_list_pos, preset.panel_positions.end());
  EXPECT_EQ(item_list_pos->second, DockPosition::Right);

  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kOverworldDebug));

  // Agent proposals open on demand and dock right beside the canvas.
  auto proposals_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kOverworldProposals);
  ASSERT_NE(proposals_pos, preset.panel_positions.end());
  EXPECT_EQ(proposals_pos->second, DockPosition::Right);
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kOverworldProposals));
  EXPECT_STREQ(OverworldPanelIds::kLiveProposals,
               LayoutPresets::Panels::kOverworldProposals);

  for (const auto& panel_id : preset.default_visible_panels) {
    auto position = preset.panel_positions.find(panel_id);
    ASSERT_NE(position, preset.panel_positions.end()) << panel_id;
    EXPECT_NE(position->second, DockPosition::Bottom) << panel_id;
    EXPECT_NE(position->second, DockPosition::Top) << panel_id;
  }
}

TEST(LayoutPresetsTest, OverworldSpriteBrowserDocksOnDemandBesideTile16) {
  auto preset = LayoutPresets::GetDefaultPreset(EditorType::kOverworld);

  // Not a default window: the clean default keeps its four panels.
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kOverworldSpriteBrowser));
  EXPECT_EQ(preset.default_visible_panels.size(), 4u);
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kOverworldSpriteBrowser));

  // When opened it docks in the same node as Tile16.
  auto tile16_pos = preset.panel_positions.find(
      LayoutPresets::Panels::kOverworldTile16Selector);
  auto sprites_pos = preset.panel_positions.find(
      LayoutPresets::Panels::kOverworldSpriteBrowser);
  ASSERT_NE(tile16_pos, preset.panel_positions.end());
  ASSERT_NE(sprites_pos, preset.panel_positions.end());
  EXPECT_EQ(sprites_pos->second, tile16_pos->second);
  EXPECT_STREQ(LayoutPresets::Panels::kOverworldSpriteBrowser,
               "overworld.sprite_browser");
}

TEST(LayoutPresetsTest, GraphicsDefaultWorkbenchOmitsCatalogDock) {
  auto preset = LayoutPresets::GetDefaultPreset(EditorType::kGraphics);

  EXPECT_EQ(preset.name, "Graphics Default");
  EXPECT_EQ(preset.default_visible_panels.size(), 3u);
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kGraphicsSheetBrowser));
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kGraphicsSheetEditor));
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kGraphicsScratch));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kGraphicsPaletteControls));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kGraphicsUsagePreview));
  EXPECT_FALSE(
      ContainsPanel(preset.default_visible_panels, "graphics.catalog"));
  EXPECT_FALSE(ContainsPanel(preset.optional_panels, "graphics.catalog"));
  EXPECT_EQ(preset.panel_positions.count("graphics.catalog"), 0u);

  auto browser_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kGraphicsSheetBrowser);
  ASSERT_NE(browser_pos, preset.panel_positions.end());
  EXPECT_EQ(browser_pos->second, DockPosition::RightTop);

  auto preview_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kGraphicsUsagePreview);
  ASSERT_NE(preview_pos, preset.panel_positions.end());
  EXPECT_EQ(preview_pos->second, DockPosition::RightBottom);

  auto editor_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kGraphicsSheetEditor);
  ASSERT_NE(editor_pos, preset.panel_positions.end());
  EXPECT_EQ(editor_pos->second, DockPosition::Center);

  auto scratch_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kGraphicsScratch);
  ASSERT_NE(scratch_pos, preset.panel_positions.end());
  EXPECT_EQ(scratch_pos->second, DockPosition::RightBottom);
}

TEST(LayoutPresetsTest, Tile16EditorHasUsableFirstUseSizeButIsOptional) {
  Tile16EditorView view;

  EXPECT_EQ(view.GetId(), LayoutPresets::Panels::kOverworldTile16Editor);
  EXPECT_GE(view.GetPreferredWidth(), 900.0f);
  EXPECT_GE(view.GetPreferredHeight(), 700.0f);
  EXPECT_FALSE(view.IsVisibleByDefault());
}

TEST(LayoutPresetsTest,
     OverworldArtistPositionsMapPropertiesAndGraphicsEditor) {
  auto preset = LayoutPresets::GetOverworldArtistPreset();

  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kOverworldMapProperties));

  auto properties_pos = preset.panel_positions.find(
      LayoutPresets::Panels::kOverworldMapProperties);
  ASSERT_NE(properties_pos, preset.panel_positions.end());
  EXPECT_EQ(properties_pos->second, DockPosition::RightBottom);

  auto gfx_editor_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kGraphicsSheetEditor);
  ASSERT_NE(gfx_editor_pos, preset.panel_positions.end());
  EXPECT_EQ(gfx_editor_pos->second, DockPosition::LeftBottom);

  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kOverworldItemList));
  auto debug_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kOverworldDebug);
  ASSERT_NE(debug_pos, preset.panel_positions.end());
  EXPECT_EQ(debug_pos->second, DockPosition::RightBottom);
}

TEST(LayoutPresetsTest, NamedPresetLookupPreservesMenuAndProfileNames) {
  const std::pair<const char*, const char*> names[] = {
      {"Minimal", "Minimal"},
      {"Developer", "Developer"},
      {"Designer", "Designer"},
      {"Modder", "Modder"},
      {"Overworld Expert", "Overworld Artist"},
      {"Dungeon Expert", "Dungeon Master"},
      {"Testing", "Logic Debugger"},
      {"Audio", "Audio Engineer"},
  };
  for (const auto& [input, expected] : names) {
    PanelLayoutPreset preset;
    ASSERT_TRUE(LayoutPresets::TryGetNamedPreset(input, &preset)) << input;
    EXPECT_EQ(preset.name, expected);
  }
  PanelLayoutPreset unchanged;
  unchanged.name = "sentinel";
  EXPECT_FALSE(LayoutPresets::TryGetNamedPreset("unknown", &unchanged));
  EXPECT_EQ(unchanged.name, "sentinel");
  EXPECT_FALSE(LayoutPresets::TryGetNamedPreset("Minimal", nullptr));
}

TEST(LayoutPresetsTest, DungeonWorkbenchDefaultKeepsStandaloneToolsOptional) {
  auto preset = LayoutPresets::GetDefaultPreset(EditorType::kDungeon);

  ASSERT_EQ(preset.default_visible_panels.size(), 1U);
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kDungeonWorkbench));
  EXPECT_TRUE(preset.dock_only_default_visible_panels);
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonRoomSelector));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonRoomSelector));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonRoomMatrix));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonRoomMatrix));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonObjectSelector));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonObjectSelector));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonObjectEditor));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonDoorEditor));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonDoorEditor));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonRoomGraphics));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonRoomGraphics));
  EXPECT_FALSE(ContainsPanel(preset.default_visible_panels,
                             LayoutPresets::Panels::kDungeonPaletteEditor));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kDungeonPaletteEditor));
}

TEST(LayoutPresetsTest, WorkspaceAliasesMirrorWindowTerminology) {
  WorkspaceLayoutPreset preset =
      LayoutPresets::GetDefaultWorkspacePreset(EditorType::kOverworld);

  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Windows::kOverworldCanvas));
  EXPECT_TRUE(LayoutPresets::IsDefaultWindow(
      EditorType::kOverworld, LayoutPresets::Windows::kOverworldCanvas));

  const auto all_windows =
      LayoutPresets::GetAllWindowsForEditor(EditorType::kOverworld);
  EXPECT_TRUE(ContainsPanel(all_windows,
                            LayoutPresets::Windows::kOverworldMapProperties));
}

TEST(LayoutPresetsTest, AssemblyDefaultIncludesSupportingToolWindows) {
  auto preset = LayoutPresets::GetDefaultPreset(EditorType::kAssembly);

  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kAssemblyEditor));
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kAssemblyFileBrowser));
  EXPECT_TRUE(ContainsPanel(preset.default_visible_panels,
                            LayoutPresets::Panels::kAssemblyDisassembly));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kAssemblySymbols));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kAssemblyBuildOutput));
  EXPECT_TRUE(ContainsPanel(preset.optional_panels,
                            LayoutPresets::Panels::kAssemblyToolbar));

  auto browser_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kAssemblyFileBrowser);
  ASSERT_NE(browser_pos, preset.panel_positions.end());
  EXPECT_EQ(browser_pos->second, DockPosition::LeftTop);

  auto symbols_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kAssemblySymbols);
  ASSERT_NE(symbols_pos, preset.panel_positions.end());
  EXPECT_EQ(symbols_pos->second, DockPosition::RightTop);

  auto disassembly_pos =
      preset.panel_positions.find(LayoutPresets::Panels::kAssemblyDisassembly);
  ASSERT_NE(disassembly_pos, preset.panel_positions.end());
  EXPECT_EQ(disassembly_pos->second, DockPosition::RightBottom);
}

TEST(LayoutPresetsTest, AllDefaultEditorPresetsDockOnlyDefaultVisiblePanels) {
  const auto presets = LayoutPresets::GetAllPresets();
  ASSERT_FALSE(presets.empty());
  for (const auto& [type, preset] : presets) {
    EXPECT_TRUE(preset.dock_only_default_visible_panels)
        << "EditorType " << static_cast<int>(type) << " (" << preset.name
        << ") should not allocate empty dock splits for hidden optional panels";
  }
}

TEST(LayoutPresetsTest, WriterContainsPositionedMessageWindows) {
  const auto preset = LayoutPresets::GetWriterPreset();
  EXPECT_EQ(preset.name, "Writer");
  EXPECT_EQ(preset.editor_type, EditorType::kMessage);
  const std::vector<std::string> expected = {
      LayoutPresets::Panels::kMessageList,
      LayoutPresets::Panels::kMessageEditor,
      LayoutPresets::Panels::kMessagePreview,
      LayoutPresets::Panels::kMessageReview,
      LayoutPresets::Panels::kMessageTools,
      LayoutPresets::Panels::kMessageDictionary,
  };
  EXPECT_EQ(preset.default_visible_panels, expected);
  EXPECT_TRUE(preset.optional_panels.empty());
  EXPECT_TRUE(preset.dock_only_default_visible_panels);
  ASSERT_EQ(preset.panel_positions.size(), expected.size());
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kMessageList),
            DockPosition::Left);
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kMessageEditor),
            DockPosition::Center);
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kMessagePreview),
            DockPosition::RightTop);
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kMessageReview),
            DockPosition::RightBottom);
  EXPECT_EQ(preset.panel_positions.at(LayoutPresets::Panels::kMessageTools),
            DockPosition::Bottom);
  EXPECT_EQ(
      preset.panel_positions.at(LayoutPresets::Panels::kMessageDictionary),
      DockPosition::RightBottom);
}

TEST(LayoutPresetsTest, TryGetNamedPresetResolvesDesktopLaptopAndArtFocus) {
  PanelLayoutPreset desktop;
  ASSERT_TRUE(LayoutPresets::TryGetNamedPreset("Desktop Studio", &desktop));
  EXPECT_EQ(desktop.name, "Desktop Studio");
  EXPECT_EQ(desktop.editor_type, EditorType::kUnknown);
  EXPECT_TRUE(desktop.dock_only_default_visible_panels);
  EXPECT_TRUE(ContainsPanel(desktop.default_visible_panels,
                            LayoutPresets::Panels::kOverworldCanvas));
  EXPECT_TRUE(ContainsPanel(desktop.default_visible_panels,
                            LayoutPresets::Panels::kOverworldTile16Selector));
  EXPECT_TRUE(ContainsPanel(desktop.default_visible_panels,
                            LayoutPresets::Panels::kDungeonWorkbench));
  EXPECT_TRUE(ContainsPanel(desktop.default_visible_panels,
                            LayoutPresets::Panels::kGraphicsSheetBrowser));
  EXPECT_TRUE(ContainsPanel(desktop.default_visible_panels,
                            LayoutPresets::Panels::kGraphicsSheetEditor));
  EXPECT_TRUE(ContainsPanel(desktop.default_visible_panels,
                            LayoutPresets::Panels::kGraphicsPaletteControls));
  EXPECT_TRUE(ContainsPanel(desktop.default_visible_panels,
                            LayoutPresets::Panels::kGraphicsUsagePreview));
  EXPECT_TRUE(ContainsPanel(desktop.default_visible_panels,
                            LayoutPresets::Panels::kPlanningOps));
  EXPECT_EQ(desktop.panel_positions.at(
                LayoutPresets::Panels::kOverworldTile16Selector),
            DockPosition::Left);
  EXPECT_EQ(
      desktop.panel_positions.at(LayoutPresets::Panels::kGraphicsSheetBrowser),
      DockPosition::Left);
  EXPECT_EQ(desktop.panel_positions.at(
                LayoutPresets::Panels::kGraphicsPaletteControls),
            DockPosition::RightTop);
  EXPECT_EQ(
      desktop.panel_positions.at(LayoutPresets::Panels::kGraphicsUsagePreview),
      DockPosition::RightBottom);

  PanelLayoutPreset laptop;
  ASSERT_TRUE(LayoutPresets::TryGetNamedPreset("Laptop Compact", &laptop));
  EXPECT_EQ(laptop.name, "Laptop Compact");
  EXPECT_EQ(laptop.editor_type, EditorType::kUnknown);
  EXPECT_TRUE(laptop.dock_only_default_visible_panels);
  EXPECT_FALSE(laptop.default_visible_panels.empty());
  for (const auto& [panel_id, pos] : laptop.panel_positions) {
    EXPECT_EQ(pos, DockPosition::Center)
        << "Expected single-column Center dock for " << panel_id;
  }

  PanelLayoutPreset art;
  ASSERT_TRUE(LayoutPresets::TryGetNamedPreset("Art & Pixel Focus", &art));
  EXPECT_EQ(art.name, "Art & Pixel Focus");
  EXPECT_EQ(art.editor_type, EditorType::kGraphics);
  EXPECT_TRUE(art.dock_only_default_visible_panels);
  EXPECT_EQ(
      art.default_visible_panels,
      (std::vector<std::string>{LayoutPresets::Panels::kGraphicsWorkbench}));
  EXPECT_EQ(art.panel_positions.at(LayoutPresets::Panels::kGraphicsWorkbench),
            DockPosition::Center);
  EXPECT_TRUE(ContainsPanel(art.optional_panels,
                            LayoutPresets::Panels::kGraphicsSheetBrowser));
  EXPECT_TRUE(ContainsPanel(art.optional_panels,
                            LayoutPresets::Panels::kGraphicsSheetEditor));
  EXPECT_TRUE(ContainsPanel(art.optional_panels,
                            LayoutPresets::Panels::kGraphicsPaletteControls));
  EXPECT_TRUE(ContainsPanel(art.optional_panels,
                            LayoutPresets::Panels::kGraphicsUsagePreview));
}

}  // namespace
}  // namespace yaze::editor
