#include "app/editor/layout/layout_presets.h"

#include "core/features.h"

namespace yaze {
namespace editor {

PanelLayoutPreset LayoutPresets::GetDefaultPreset(EditorType type) {
  PanelLayoutPreset preset;
  preset.editor_type = type;

  switch (type) {
    case EditorType::kOverworld:
      preset.name = "Overworld Default";
      preset.description =
          "Map-first layout with Tile16, scratch space, and area graphics on "
          "the right";
      preset.default_visible_panels = {
          Panels::kOverworldCanvas,
          Panels::kOverworldTile16Selector,
          Panels::kOverworldScratch,
          Panels::kOverworldAreaGraphics,
      };
      preset.dock_only_default_visible_panels = true;
      preset.panel_positions = {
          {Panels::kOverworldCanvas, DockPosition::Center},
          {Panels::kOverworldTile16Selector, DockPosition::Right},
          {Panels::kOverworldScratch, DockPosition::Right},
          {Panels::kOverworldAreaGraphics, DockPosition::Right},
          {Panels::kOverworldSpriteBrowser, DockPosition::Right},
          {Panels::kOverworldTile16Editor, DockPosition::Right},
          {Panels::kOverworldTile8Selector, DockPosition::Left},
          {Panels::kOverworldMapProperties, DockPosition::Right},
          {Panels::kOverworldGfxGroups, DockPosition::Right},
          {Panels::kOverworldUsageStats, DockPosition::Right},
          {Panels::kOverworldItemList, DockPosition::Right},
          {Panels::kOverworldV3Settings, DockPosition::Right},
          {Panels::kOverworldDebug, DockPosition::Right},
          {Panels::kOverworldProposals, DockPosition::Right},
      };
      preset.optional_panels = {
          Panels::kOverworldTile16Editor,
          Panels::kOverworldTile8Selector,
          Panels::kOverworldMapProperties,
          Panels::kOverworldGfxGroups,
          Panels::kOverworldUsageStats,
          Panels::kOverworldItemList,
          Panels::kOverworldV3Settings,
          Panels::kOverworldDebug,
          Panels::kOverworldProposals,
          // Opened on demand (Sprites... menu); docks right beside Tile16.
          Panels::kOverworldSpriteBrowser,
      };
      break;

    case EditorType::kDungeon:
      preset.name = "Dungeon Default";
      preset.description =
          "Room-first workbench with embedded browser, inspector, and tools";

      if (core::FeatureFlags::get().dungeon.kUseWorkbench) {
        preset.default_visible_panels = {
            Panels::kDungeonWorkbench,
        };
        preset.dock_only_default_visible_panels = true;

        // Place optional panels around the workbench so they dock predictably
        // if/when the user opens them.
        preset.panel_positions = {
            {Panels::kDungeonWorkbench, DockPosition::Center},
            {Panels::kDungeonRoomSelector, DockPosition::LeftTop},
            {Panels::kDungeonObjectSelector, DockPosition::RightTop},
            {Panels::kDungeonRoomGraphics, DockPosition::RightTop},
            {Panels::kDungeonRoomMatrix, DockPosition::RightBottom},
            {Panels::kDungeonDoorEditor, DockPosition::RightBottom},
            {Panels::kDungeonPaletteEditor, DockPosition::RightBottom},
            {Panels::kDungeonEntrances, DockPosition::RightBottom},
        };

        preset.optional_panels = {
            Panels::kDungeonRoomSelector, Panels::kDungeonObjectSelector,
            Panels::kDungeonRoomGraphics, Panels::kDungeonRoomMatrix,
            Panels::kDungeonDoorEditor,   Panels::kDungeonPaletteEditor,
            Panels::kDungeonEntrances,
        };
      } else {
        preset.default_visible_panels = {
            Panels::kDungeonRoomMatrix,
            Panels::kDungeonEntrances,
        };
        preset.panel_positions = {
            {Panels::kDungeonRoomMatrix, DockPosition::Center},
            {Panels::kDungeonRoomSelector, DockPosition::LeftTop},
            {Panels::kDungeonObjectSelector, DockPosition::RightTop},
            {Panels::kDungeonRoomGraphics, DockPosition::RightTop},
            {Panels::kDungeonEntrances, DockPosition::RightBottom},
            {Panels::kDungeonDoorEditor, DockPosition::RightBottom},
            {Panels::kDungeonPaletteEditor, DockPosition::RightBottom},
        };
        preset.optional_panels = {
            Panels::kDungeonRoomSelector, Panels::kDungeonObjectSelector,
            Panels::kDungeonDoorEditor,   Panels::kDungeonPaletteEditor,
            Panels::kDungeonRoomGraphics,
        };
      }
      break;

    case EditorType::kGraphics:
      preset.name = "Graphics Default";
      preset.description =
          "Workbench: sheet browser, unified 2/3/4bpp pixel canvas, and "
          "scratch staging shelf";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {
          Panels::kGraphicsSheetBrowser,
          Panels::kGraphicsSheetEditor,
          Panels::kGraphicsScratch,
      };
      preset.panel_positions = {
          {Panels::kGraphicsSheetEditor, DockPosition::Center},
          {Panels::kGraphicsSheetBrowser, DockPosition::RightTop},
          {Panels::kGraphicsPaletteControls, DockPosition::RightBottom},
          {Panels::kGraphicsUsagePreview, DockPosition::RightBottom},
          {Panels::kGraphicsScratch, DockPosition::RightBottom},
          {Panels::kGraphicsPlayerAnimations, DockPosition::Bottom},
          {Panels::kGraphicsGfxGroupEditor, DockPosition::RightTop},
          {Panels::kGraphicsPalettesetEditor, DockPosition::RightBottom},
          {Panels::kGraphicsImageImport, DockPosition::RightBottom},
          {Panels::kGraphicsTradeChains, DockPosition::Bottom},
      };
      preset.optional_panels = {
          Panels::kGraphicsPaletteControls,  Panels::kGraphicsUsagePreview,
          Panels::kGraphicsPlayerAnimations, Panels::kGraphicsGfxGroupEditor,
          Panels::kGraphicsPalettesetEditor, Panels::kGraphicsImageImport,
          Panels::kGraphicsTradeChains,
      };
      break;

    case EditorType::kPalette:
      preset.name = "Palette Default";
      preset.description =
          "Palette selection and color editing in one workspace";
      preset.default_visible_panels = {
          Panels::kPaletteControlPanel,
      };
      preset.dock_only_default_visible_panels = true;
      preset.panel_positions = {
          {Panels::kPaletteControlPanel, DockPosition::Center},
          {Panels::kPaletteOwMain, DockPosition::Right},
          {Panels::kPaletteQuickAccess, DockPosition::RightTop},
          {Panels::kPaletteOwAnimated, DockPosition::Bottom},
      };
      preset.optional_panels = {
          Panels::kPaletteOwMain,      Panels::kPaletteQuickAccess,
          Panels::kPaletteOwAnimated,  Panels::kPaletteDungeonMain,
          Panels::kPaletteSprites,     Panels::kPaletteSpritesAux1,
          Panels::kPaletteSpritesAux2, Panels::kPaletteSpritesAux3,
          Panels::kPaletteEquipment,   Panels::kPaletteCustom,
      };
      break;

    case EditorType::kSprite:
      preset.name = "Sprite Default";
      preset.description = "Sprite browser with editor";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {
          Panels::kSpriteVanillaEditor,
      };
      preset.panel_positions = {
          {Panels::kSpriteVanillaEditor, DockPosition::Center},
          {Panels::kSpriteCustomEditor, DockPosition::Center},
          {Panels::kSpriteCatalog, DockPosition::Right},
          {Panels::kSpriteDirectory, DockPosition::Right},
      };
      preset.optional_panels = {
          Panels::kSpriteCustomEditor,
          Panels::kSpriteCatalog,
          Panels::kSpriteDirectory,
      };
      break;

    case EditorType::kScreen:
      preset.name = "Screen Default";
      preset.description = "Screen browser with tileset editor";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {
          Panels::kScreenDungeonMaps,
      };
      preset.panel_positions = {
          {Panels::kScreenDungeonMaps, DockPosition::Center},
          {Panels::kScreenTitleScreen, DockPosition::RightTop},
          {Panels::kScreenInventoryMenu, DockPosition::RightBottom},
          {Panels::kScreenNamingScreen, DockPosition::RightBottom},
      };
      preset.optional_panels = {
          Panels::kScreenTitleScreen,
          Panels::kScreenInventoryMenu,
          Panels::kScreenOverworldMap,
          Panels::kScreenNamingScreen,
      };
      break;

    case EditorType::kMusic:
      preset.name = "Music Default";
      preset.description = "Song browser with playback control and piano roll";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {
          Panels::kMusicSongBrowser,
          Panels::kMusicPlaybackControl,
          Panels::kMusicPianoRoll,
      };
      preset.panel_positions = {
          {Panels::kMusicSongBrowser, DockPosition::LeftTop},
          {Panels::kMusicPlaybackControl, DockPosition::Top},
          {Panels::kMusicPianoRoll, DockPosition::Center},
          {Panels::kMusicInstrumentEditor, DockPosition::RightTop},
          {Panels::kMusicSampleEditor, DockPosition::RightBottom},
          {Panels::kMusicAssembly, DockPosition::Bottom},
      };
      preset.optional_panels = {
          Panels::kMusicInstrumentEditor,
          Panels::kMusicSampleEditor,
          Panels::kMusicAssembly,
      };
      break;

    case EditorType::kMessage:
      preset.name = "Message Default";
      preset.description = "Message list with editor and preview";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {
          Panels::kMessageList,
          Panels::kMessageEditor,
      };
      preset.panel_positions = {
          {Panels::kMessageEditor, DockPosition::Center},
          {Panels::kMessageList, DockPosition::LeftTop},
          {Panels::kMessageFontAtlas, DockPosition::RightTop},
          {Panels::kMessageDictionary, DockPosition::RightBottom},
      };
      preset.optional_panels = {
          Panels::kMessageFontAtlas,
          Panels::kMessageDictionary,
          Panels::kMessageTools,
      };
      break;

    case EditorType::kAssembly:
      preset.name = "Assembly Default";
      preset.description =
          "Assembly editor with browser, symbols, and disassembly";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {
          Panels::kAssemblyEditor,
          Panels::kAssemblyFileBrowser,
          Panels::kAssemblyDisassembly,
      };
      preset.panel_positions = {
          {Panels::kAssemblyEditor, DockPosition::Center},
          {Panels::kAssemblyFileBrowser, DockPosition::LeftTop},
          {Panels::kAssemblySymbols, DockPosition::RightTop},
          {Panels::kAssemblyDisassembly, DockPosition::RightBottom},
          {Panels::kAssemblyBuildOutput, DockPosition::Bottom},
          {Panels::kAssemblyToolbar, DockPosition::Top},
      };
      preset.optional_panels = {
          Panels::kAssemblySymbols,
          Panels::kAssemblyDisassembly,
          Panels::kAssemblyBuildOutput,
          Panels::kAssemblyToolbar,
      };
      break;

    case EditorType::kEmulator:
      preset.name = "Emulator Default";
      preset.description = "Emulator with debugger tools";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {
          Panels::kEmulatorPpuViewer,
      };
      preset.panel_positions = {
          {Panels::kEmulatorPpuViewer, DockPosition::Center},
          {Panels::kEmulatorCpuDebugger, DockPosition::RightTop},
          {Panels::kEmulatorMemoryViewer, DockPosition::Bottom},
          {Panels::kEmulatorAiAgent, DockPosition::RightBottom},
          {Panels::kEmulatorVirtualController, DockPosition::LeftBottom},
          {Panels::kEmulatorBreakpoints, DockPosition::RightBottom},
          {Panels::kEmulatorAudioMixer, DockPosition::RightTop},
          {Panels::kEmulatorApuDebugger, DockPosition::RightBottom},
      };
      preset.optional_panels = {
          Panels::kEmulatorCpuDebugger,    Panels::kEmulatorMemoryViewer,
          Panels::kEmulatorBreakpoints,    Panels::kEmulatorPerformance,
          Panels::kEmulatorAiAgent,        Panels::kEmulatorSaveStates,
          Panels::kEmulatorKeyboardConfig, Panels::kEmulatorVirtualController,
          Panels::kEmulatorApuDebugger,    Panels::kEmulatorAudioMixer,
      };
      break;

    case EditorType::kHex:
      preset.name = "Memory Default";
      preset.description = "Hex editor and memory inspection";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {
          Panels::kMemoryHexEditor,
      };
      preset.panel_positions = {
          {Panels::kMemoryHexEditor, DockPosition::Center},
      };
      break;

    case EditorType::kAgent:
      preset.name = "Agent";
      preset.description = "Agent Review Desk and Runner";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {
          Panels::kAgentDesk,
          Panels::kAgentRunner,
      };
      preset.panel_positions = {
          {Panels::kAgentDesk, DockPosition::Center},
          {Panels::kAgentRunner, DockPosition::Right},
          {Panels::kAgentReviewBoards, DockPosition::Center},
      };
      preset.optional_panels = {
          Panels::kAgentReviewBoards,
      };
      break;

    case EditorType::kPlanning:
      preset.name = "Planning";
      preset.description =
          "Goal, milestones, decisions, play route, and operational queue";
      preset.dock_only_default_visible_panels = true;
      preset.default_visible_panels = {Panels::kPlanningOverview};
      preset.optional_panels = {Panels::kPlanningRoute, Panels::kPlanningOps};
      preset.panel_positions = {
          {Panels::kPlanningOverview, DockPosition::Center},
          {Panels::kPlanningRoute, DockPosition::Right},
          {Panels::kPlanningOps, DockPosition::Bottom},
      };
      break;

    default:
      preset.name = "Default";
      preset.description = "No specific layout";
      break;
  }

  return preset;
}

std::unordered_map<EditorType, PanelLayoutPreset>
LayoutPresets::GetAllPresets() {
  std::unordered_map<EditorType, PanelLayoutPreset> presets;

  presets[EditorType::kOverworld] = GetDefaultPreset(EditorType::kOverworld);
  presets[EditorType::kDungeon] = GetDefaultPreset(EditorType::kDungeon);
  presets[EditorType::kGraphics] = GetDefaultPreset(EditorType::kGraphics);
  presets[EditorType::kPalette] = GetDefaultPreset(EditorType::kPalette);
  presets[EditorType::kSprite] = GetDefaultPreset(EditorType::kSprite);
  presets[EditorType::kScreen] = GetDefaultPreset(EditorType::kScreen);
  presets[EditorType::kMusic] = GetDefaultPreset(EditorType::kMusic);
  presets[EditorType::kMessage] = GetDefaultPreset(EditorType::kMessage);
  presets[EditorType::kAssembly] = GetDefaultPreset(EditorType::kAssembly);
  presets[EditorType::kEmulator] = GetDefaultPreset(EditorType::kEmulator);
  presets[EditorType::kHex] = GetDefaultPreset(EditorType::kHex);
  presets[EditorType::kAgent] = GetDefaultPreset(EditorType::kAgent);
  presets[EditorType::kPlanning] = GetDefaultPreset(EditorType::kPlanning);

  return presets;
}

std::vector<std::string> LayoutPresets::GetDefaultPanels(EditorType type) {
  return GetDefaultPreset(type).default_visible_panels;
}

std::vector<std::string> LayoutPresets::GetAllPanelsForEditor(EditorType type) {
  auto preset = GetDefaultPreset(type);
  std::vector<std::string> all_panels = preset.default_visible_panels;
  all_panels.insert(all_panels.end(), preset.optional_panels.begin(),
                    preset.optional_panels.end());
  return all_panels;
}

bool LayoutPresets::IsDefaultPanel(EditorType type,
                                   const std::string& panel_id) {
  auto default_panels = GetDefaultPanels(type);
  return std::find(default_panels.begin(), default_panels.end(), panel_id) !=
         default_panels.end();
}

// ============================================================================
// Named Workspace Presets
// ============================================================================

PanelLayoutPreset LayoutPresets::GetMinimalPreset() {
  PanelLayoutPreset preset;
  preset.name = "Minimal";
  preset.description = "Essential cards only for focused editing";
  preset.editor_type = EditorType::kUnknown;  // Applies to all
  // Core editing cards across editors
  preset.default_visible_panels = {
      Panels::kOverworldCanvas,      Panels::kDungeonRoomSelector,
      Panels::kGraphicsSheetEditor,  Panels::kPaletteControlPanel,
      Panels::kSpriteVanillaEditor,  Panels::kMusicSongBrowser,
      Panels::kMusicPlaybackControl, Panels::kMessageEditor,
      Panels::kAssemblyEditor,       Panels::kEmulatorPpuViewer,
  };
  return preset;
}

PanelLayoutPreset LayoutPresets::GetDeveloperPreset() {
  PanelLayoutPreset preset;
  preset.name = "Developer";
  preset.description = "Debug and development focused layout";
  preset.editor_type = EditorType::kUnknown;  // Applies to all
  preset.default_visible_panels = {
      // Emulator/debug cards
      Panels::kEmulatorCpuDebugger,
      Panels::kEmulatorPpuViewer,
      Panels::kEmulatorMemoryViewer,
      Panels::kEmulatorBreakpoints,
      Panels::kEmulatorPerformance,
      Panels::kEmulatorApuDebugger,
      Panels::kMemoryHexEditor,
      // Assembly editing
      Panels::kAssemblyEditor,
      Panels::kAssemblyFileBrowser,
      // AI Agent for debugging assistance
      Panels::kEmulatorAiAgent,
  };
  return preset;
}

PanelLayoutPreset LayoutPresets::GetDesignerPreset() {
  PanelLayoutPreset preset;
  preset.name = "Designer";
  preset.description = "Visual and artistic focused layout";
  preset.editor_type = EditorType::kUnknown;  // Applies to all
  preset.default_visible_panels = {
      // Graphics cards
      Panels::kGraphicsSheetBrowser,
      Panels::kGraphicsSheetEditor,
      Panels::kGraphicsPaletteControls,
      Panels::kGraphicsPlayerAnimations,
      Panels::kGraphicsGfxGroupEditor,
      Panels::kGraphicsPalettesetEditor,
      // Palette cards
      Panels::kPaletteControlPanel,
      Panels::kPaletteOwMain,
      Panels::kPaletteOwAnimated,
      Panels::kPaletteDungeonMain,
      Panels::kPaletteSprites,
      Panels::kPaletteQuickAccess,
      // Sprite cards
      Panels::kSpriteVanillaEditor,
      Panels::kSpriteCustomEditor,
      // Screen editing for menus/title
      Panels::kScreenTitleScreen,
      Panels::kScreenInventoryMenu,
  };
  return preset;
}

PanelLayoutPreset LayoutPresets::GetWriterPreset() {
  PanelLayoutPreset preset;
  preset.name = "Writer";
  preset.description =
      "Dialogue list, text editor, preview, review notes, tools, and "
      "dictionary";
  preset.editor_type = EditorType::kMessage;
  preset.default_visible_panels = {
      Panels::kMessageList,    Panels::kMessageEditor,
      Panels::kMessagePreview, Panels::kMessageReview,
      Panels::kMessageTools,   Panels::kMessageDictionary};
  preset.dock_only_default_visible_panels = true;
  preset.panel_positions = {
      {Panels::kMessageList, DockPosition::Left},
      {Panels::kMessageEditor, DockPosition::Center},
      {Panels::kMessagePreview, DockPosition::RightTop},
      {Panels::kMessageReview, DockPosition::RightBottom},
      {Panels::kMessageTools, DockPosition::Bottom},
      {Panels::kMessageDictionary, DockPosition::RightBottom},
  };
  return preset;
}

PanelLayoutPreset LayoutPresets::GetModderPreset() {
  PanelLayoutPreset preset;
  preset.name = "Modder";
  preset.description = "Full-featured layout for comprehensive editing";
  preset.editor_type = EditorType::kUnknown;  // Applies to all
  preset.default_visible_panels = {
      // Overworld cards
      Panels::kOverworldCanvas,
      Panels::kOverworldTile16Selector,
      Panels::kOverworldTile8Selector,
      Panels::kOverworldAreaGraphics,
      Panels::kOverworldGfxGroups,
      // Dungeon cards
      Panels::kDungeonRoomSelector,
      Panels::kDungeonRoomMatrix,
      Panels::kDungeonDoorEditor,
      Panels::kDungeonPaletteEditor,
      Panels::kDungeonEntrances,
      // Graphics cards
      Panels::kGraphicsSheetBrowser,
      Panels::kGraphicsSheetEditor,
      // Palette cards
      Panels::kPaletteControlPanel,
      Panels::kPaletteOwMain,
      // Sprite cards
      Panels::kSpriteVanillaEditor,
      // Message editing
      Panels::kMessageList,
      Panels::kMessageEditor,
      // AI Agent for assistance
      Panels::kEmulatorAiAgent,
  };
  return preset;
}

bool LayoutPresets::TryGetNamedPreset(const std::string& name,
                                      PanelLayoutPreset* preset_out) {
  if (!preset_out) {
    return false;
  }
  if (name == "Minimal") {
    *preset_out = GetMinimalPreset();
  } else if (name == "Developer") {
    *preset_out = GetDeveloperPreset();
  } else if (name == "Designer") {
    *preset_out = GetDesignerPreset();
  } else if (name == "Writer") {
    *preset_out = GetWriterPreset();
  } else if (name == "Modder") {
    *preset_out = GetModderPreset();
  } else if (name == "Overworld Expert") {
    *preset_out = GetOverworldArtistPreset();
  } else if (name == "Dungeon Expert") {
    *preset_out = GetDungeonMasterPreset();
  } else if (name == "Testing") {
    *preset_out = GetLogicDebuggerPreset();
  } else if (name == "Audio") {
    *preset_out = GetAudioEngineerPreset();
  } else if (name == "Desktop Studio") {
    *preset_out = GetDesktopStudioPreset();
  } else if (name == "Laptop Compact") {
    *preset_out = GetLaptopCompactPreset();
  } else if (name == "Art & Pixel Focus") {
    *preset_out = GetArtPixelFocusPreset();
  } else {
    return false;
  }
  return true;
}

PanelLayoutPreset LayoutPresets::GetOverworldArtistPreset() {
  PanelLayoutPreset preset;
  preset.name = "Overworld Artist";
  preset.description = "Complete overworld editing toolkit";
  preset.editor_type = EditorType::kOverworld;
  preset.default_visible_panels = {
      // All overworld cards
      Panels::kOverworldCanvas,
      Panels::kOverworldTile16Selector,
      Panels::kOverworldTile16Editor,
      Panels::kOverworldMapProperties,
      Panels::kOverworldTile8Selector,
      Panels::kOverworldAreaGraphics,
      Panels::kOverworldScratch,
      Panels::kOverworldGfxGroups,
      Panels::kOverworldUsageStats,
      Panels::kOverworldItemList,
      Panels::kOverworldV3Settings,
      // Palette support
      Panels::kPaletteControlPanel,
      Panels::kPaletteOwMain,
      Panels::kPaletteOwAnimated,
      // Graphics for tile editing
      Panels::kGraphicsSheetEditor,
  };
  preset.panel_positions = {
      {Panels::kOverworldCanvas, DockPosition::Center},
      {Panels::kOverworldTile16Selector, DockPosition::LeftTop},
      {Panels::kOverworldTile16Editor, DockPosition::RightTop},
      {Panels::kOverworldMapProperties, DockPosition::RightBottom},
      {Panels::kOverworldTile8Selector, DockPosition::LeftBottom},
      {Panels::kOverworldAreaGraphics, DockPosition::Bottom},
      {Panels::kOverworldScratch, DockPosition::Bottom},
      {Panels::kOverworldGfxGroups, DockPosition::RightBottom},
      {Panels::kOverworldUsageStats, DockPosition::RightBottom},
      {Panels::kOverworldItemList, DockPosition::Bottom},
      {Panels::kOverworldV3Settings, DockPosition::RightBottom},
      {Panels::kOverworldDebug, DockPosition::RightBottom},
      {Panels::kOverworldProposals, DockPosition::Right},
      {Panels::kPaletteControlPanel, DockPosition::LeftTop},
      {Panels::kPaletteOwMain, DockPosition::Bottom},
      {Panels::kGraphicsSheetEditor, DockPosition::LeftBottom},
  };
  return preset;
}

PanelLayoutPreset LayoutPresets::GetDungeonMasterPreset() {
  PanelLayoutPreset preset;
  preset.name = "Dungeon Master";
  preset.description = "Complete dungeon editing toolkit";
  preset.editor_type = EditorType::kDungeon;
  preset.default_visible_panels = {
      // All dungeon cards
      Panels::kDungeonRoomSelector,
      Panels::kDungeonRoomMatrix,
      Panels::kDungeonEntrances,
      Panels::kDungeonRoomGraphics,
      Panels::kDungeonDoorEditor,
      Panels::kDungeonPaletteEditor,
      // Palette support
      Panels::kPaletteControlPanel,
      Panels::kPaletteDungeonMain,
      // Graphics for room editing
      Panels::kGraphicsSheetBrowser,
      Panels::kGraphicsSheetEditor,
      Panels::kScreenDungeonMaps,
  };
  preset.panel_positions = {
      {Panels::kDungeonRoomSelector, DockPosition::LeftTop},
      {Panels::kDungeonRoomMatrix, DockPosition::LeftBottom},
      {Panels::kDungeonEntrances, DockPosition::RightBottom},
      {Panels::kDungeonRoomGraphics, DockPosition::RightTop},
      {Panels::kDungeonDoorEditor, DockPosition::RightBottom},
      {Panels::kDungeonPaletteEditor, DockPosition::RightBottom},
      {Panels::kPaletteControlPanel, DockPosition::LeftTop},
      {Panels::kPaletteDungeonMain, DockPosition::Bottom},
      {Panels::kGraphicsSheetBrowser, DockPosition::RightBottom},
      {Panels::kGraphicsSheetEditor, DockPosition::Center},
      {Panels::kScreenDungeonMaps, DockPosition::Center},
  };
  return preset;
}

PanelLayoutPreset LayoutPresets::GetLogicDebuggerPreset() {
  PanelLayoutPreset preset;
  preset.name = "Logic Debugger";
  preset.description = "Quality assurance and ROM testing layout";
  preset.editor_type = EditorType::kEmulator;
  preset.default_visible_panels = {
      // Emulator core
      Panels::kEmulatorPpuViewer,
      Panels::kEmulatorSaveStates,
      Panels::kEmulatorKeyboardConfig,
      Panels::kEmulatorPerformance,
      // Debug tools
      Panels::kEmulatorCpuDebugger,
      Panels::kEmulatorBreakpoints,
      Panels::kEmulatorMemoryViewer,
      // Memory inspection
      Panels::kMemoryHexEditor,
      // AI Agent for test assistance
      Panels::kEmulatorAiAgent,
  };
  return preset;
}

PanelLayoutPreset LayoutPresets::GetAudioEngineerPreset() {
  PanelLayoutPreset preset;
  preset.name = "Audio Engineer";
  preset.description = "Music and sound editing layout";
  preset.editor_type = EditorType::kMusic;
  preset.default_visible_panels = {
      // Music editing
      Panels::kMusicSongBrowser,
      Panels::kMusicPlaybackControl,
      Panels::kMusicPianoRoll,
      Panels::kMusicInstrumentEditor,
      Panels::kMusicSampleEditor,
      Panels::kMusicAssembly,
      // Audio debugging
      Panels::kEmulatorApuDebugger,
      Panels::kEmulatorAudioMixer,
      // Assembly for custom sound code
      Panels::kAssemblyEditor,
      Panels::kAssemblyFileBrowser,
  };
  preset.panel_positions = {
      {Panels::kMusicSongBrowser, DockPosition::LeftTop},
      {Panels::kMusicPlaybackControl, DockPosition::Top},
      {Panels::kMusicPianoRoll, DockPosition::Center},
      {Panels::kMusicInstrumentEditor, DockPosition::RightTop},
      {Panels::kMusicSampleEditor, DockPosition::RightBottom},
      {Panels::kMusicAssembly, DockPosition::Bottom},
      {Panels::kEmulatorApuDebugger, DockPosition::LeftBottom},
      {Panels::kEmulatorAudioMixer, DockPosition::RightTop},
  };
  return preset;
}

PanelLayoutPreset LayoutPresets::GetDesktopStudioPreset() {
  PanelLayoutPreset preset;
  preset.name = "Desktop Studio";
  preset.description =
      "Spacious external-monitor studio with left selectors, central canvas, "
      "and right inspector/palette";
  preset.editor_type = EditorType::kUnknown;  // Applies across editors
  preset.dock_only_default_visible_panels = true;
  preset.default_visible_panels = {
      // Overworld studio
      Panels::kOverworldCanvas,
      Panels::kOverworldTile16Selector,
      Panels::kOverworldTile16Editor,
      Panels::kOverworldAreaGraphics,
      Panels::kOverworldMapProperties,
      // Dungeon workbench
      Panels::kDungeonWorkbench,
      // Graphics studio (browser left, pixel center, palette/usage right)
      Panels::kGraphicsSheetBrowser,
      Panels::kGraphicsSheetEditor,
      Panels::kGraphicsPaletteControls,
      Panels::kGraphicsUsagePreview,
      // Palette studio
      Panels::kPaletteControlPanel,
      Panels::kPaletteQuickAccess,
      // Sprite studio
      Panels::kSpriteVanillaEditor,
      // Screen studio
      Panels::kScreenDungeonMaps,
      // Music studio
      Panels::kMusicSongBrowser,
      Panels::kMusicPlaybackControl,
      Panels::kMusicPianoRoll,
      Panels::kMusicInstrumentEditor,
      // Message studio
      Panels::kMessageList,
      Panels::kMessageEditor,
      Panels::kMessagePreview,
      Panels::kMessageDictionary,
      // Assembly studio
      Panels::kAssemblyFileBrowser,
      Panels::kAssemblyEditor,
      Panels::kAssemblySymbols,
      Panels::kAssemblyDisassembly,
      // Emulator / Hex / Agent / Planning studios
      Panels::kEmulatorPpuViewer,
      Panels::kEmulatorCpuDebugger,
      Panels::kEmulatorMemoryViewer,
      Panels::kMemoryHexEditor,
      Panels::kAgentDesk,
      Panels::kAgentRunner,
      Panels::kPlanningOverview,
      Panels::kPlanningRoute,
      Panels::kPlanningOps,
  };
  preset.optional_panels = {
      Panels::kOverworldScratch,         Panels::kOverworldTile8Selector,
      Panels::kDungeonRoomSelector,      Panels::kDungeonObjectSelector,
      Panels::kGraphicsScratch,          Panels::kGraphicsImageImport,
      Panels::kGraphicsGfxGroupEditor,   Panels::kGraphicsPalettesetEditor,
      Panels::kGraphicsPlayerAnimations, Panels::kSpriteCatalog,
      Panels::kSpriteCustomEditor,       Panels::kSpriteDirectory,
  };
  preset.panel_positions = {
      // Overworld
      {Panels::kOverworldTile16Selector, DockPosition::Left},
      {Panels::kOverworldScratch, DockPosition::LeftBottom},
      {Panels::kOverworldTile8Selector, DockPosition::LeftBottom},
      {Panels::kOverworldCanvas, DockPosition::Center},
      {Panels::kOverworldTile16Editor, DockPosition::RightTop},
      {Panels::kOverworldAreaGraphics, DockPosition::RightBottom},
      {Panels::kOverworldMapProperties, DockPosition::RightBottom},
      // Dungeon
      {Panels::kDungeonWorkbench, DockPosition::Center},
      {Panels::kDungeonRoomSelector, DockPosition::LeftTop},
      {Panels::kDungeonObjectSelector, DockPosition::RightTop},
      // Graphics
      {Panels::kGraphicsSheetBrowser, DockPosition::Left},
      {Panels::kGraphicsSheetEditor, DockPosition::Center},
      {Panels::kGraphicsPaletteControls, DockPosition::RightTop},
      {Panels::kGraphicsUsagePreview, DockPosition::RightBottom},
      {Panels::kGraphicsScratch, DockPosition::RightBottom},
      {Panels::kGraphicsImageImport, DockPosition::RightBottom},
      {Panels::kGraphicsGfxGroupEditor, DockPosition::RightTop},
      {Panels::kGraphicsPalettesetEditor, DockPosition::RightBottom},
      {Panels::kGraphicsPlayerAnimations, DockPosition::Bottom},
      // Palette
      {Panels::kPaletteControlPanel, DockPosition::Center},
      {Panels::kPaletteQuickAccess, DockPosition::Right},
      // Sprite
      {Panels::kSpriteVanillaEditor, DockPosition::Center},
      {Panels::kSpriteCatalog, DockPosition::RightTop},
      {Panels::kSpriteCustomEditor, DockPosition::Center},
      {Panels::kSpriteDirectory, DockPosition::RightBottom},
      // Screen
      {Panels::kScreenDungeonMaps, DockPosition::Center},
      // Music
      {Panels::kMusicSongBrowser, DockPosition::Left},
      {Panels::kMusicPlaybackControl, DockPosition::Top},
      {Panels::kMusicPianoRoll, DockPosition::Center},
      {Panels::kMusicInstrumentEditor, DockPosition::Right},
      // Message
      {Panels::kMessageList, DockPosition::Left},
      {Panels::kMessageEditor, DockPosition::Center},
      {Panels::kMessagePreview, DockPosition::RightTop},
      {Panels::kMessageDictionary, DockPosition::RightBottom},
      // Assembly
      {Panels::kAssemblyFileBrowser, DockPosition::Left},
      {Panels::kAssemblyEditor, DockPosition::Center},
      {Panels::kAssemblySymbols, DockPosition::RightTop},
      {Panels::kAssemblyDisassembly, DockPosition::RightBottom},
      // Emulator / Hex / Agent / Planning
      {Panels::kEmulatorPpuViewer, DockPosition::Center},
      {Panels::kEmulatorCpuDebugger, DockPosition::RightTop},
      {Panels::kEmulatorMemoryViewer, DockPosition::RightBottom},
      {Panels::kMemoryHexEditor, DockPosition::Center},
      {Panels::kAgentDesk, DockPosition::Center},
      {Panels::kAgentRunner, DockPosition::Right},
      {Panels::kPlanningOverview, DockPosition::Center},
      {Panels::kPlanningOps, DockPosition::Center},
      {Panels::kPlanningRoute, DockPosition::Right},
  };
  return preset;
}

PanelLayoutPreset LayoutPresets::GetLaptopCompactPreset() {
  PanelLayoutPreset preset;
  preset.name = "Laptop Compact";
  preset.description =
      "Single-column tabbed workspace maximizing canvas space on compact "
      "screens";
  preset.editor_type = EditorType::kUnknown;  // Applies across editors
  preset.dock_only_default_visible_panels = true;
  preset.default_visible_panels = {
      Panels::kOverworldCanvas,     Panels::kOverworldTile16Selector,
      Panels::kDungeonWorkbench,    Panels::kGraphicsWorkbench,
      Panels::kPaletteControlPanel, Panels::kSpriteVanillaEditor,
      Panels::kScreenDungeonMaps,   Panels::kMusicPianoRoll,
      Panels::kMusicSongBrowser,    Panels::kMessageEditor,
      Panels::kMessageList,         Panels::kAssemblyEditor,
      Panels::kEmulatorPpuViewer,   Panels::kMemoryHexEditor,
      Panels::kAgentDesk,           Panels::kPlanningOverview,
  };
  preset.optional_panels = {
      Panels::kGraphicsSheetBrowser,
      Panels::kGraphicsSheetEditor,
      Panels::kGraphicsPaletteControls,
      Panels::kPlanningOps,
  };
  for (const auto& panel_id : preset.default_visible_panels) {
    preset.panel_positions[panel_id] = DockPosition::Center;
  }
  for (const auto& panel_id : preset.optional_panels) {
    preset.panel_positions[panel_id] = DockPosition::Center;
  }
  return preset;
}

PanelLayoutPreset LayoutPresets::GetArtPixelFocusPreset() {
  PanelLayoutPreset preset;
  preset.name = "Art & Pixel Focus";
  preset.description =
      "Graphics workbench with sheet browser, art catalog, pixel editor, "
      "palette, and usage preview";
  preset.editor_type = EditorType::kGraphics;
  preset.dock_only_default_visible_panels = true;
  preset.default_visible_panels = {
      Panels::kGraphicsWorkbench,
  };
  preset.optional_panels = {
      Panels::kGraphicsSheetBrowser,     Panels::kGraphicsSheetEditor,
      Panels::kGraphicsPaletteControls,  Panels::kGraphicsUsagePreview,
      Panels::kGraphicsScratch,          Panels::kGraphicsImageImport,
      Panels::kGraphicsGfxGroupEditor,   Panels::kGraphicsPalettesetEditor,
      Panels::kGraphicsPlayerAnimations, Panels::kGraphicsTradeChains,
  };
  preset.panel_positions = {
      {Panels::kGraphicsWorkbench, DockPosition::Center},
      {Panels::kGraphicsSheetBrowser, DockPosition::Left},
      {Panels::kGraphicsSheetEditor, DockPosition::Center},
      {Panels::kGraphicsPaletteControls, DockPosition::RightTop},
      {Panels::kGraphicsUsagePreview, DockPosition::RightBottom},
      {Panels::kGraphicsScratch, DockPosition::RightBottom},
      {Panels::kGraphicsImageImport, DockPosition::RightBottom},
      {Panels::kGraphicsGfxGroupEditor, DockPosition::RightTop},
      {Panels::kGraphicsPalettesetEditor, DockPosition::RightBottom},
      {Panels::kGraphicsPlayerAnimations, DockPosition::Bottom},
      {Panels::kGraphicsTradeChains, DockPosition::Bottom},
  };
  return preset;
}

}  // namespace editor
}  // namespace yaze
