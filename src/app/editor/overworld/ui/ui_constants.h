#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_CONSTANTS_H
#define YAZE_APP_EDITOR_OVERWORLD_UI_CONSTANTS_H

#include <array>

#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
#include "imgui.h"

namespace yaze {
namespace editor {

// Game State Labels
inline constexpr const char* kOracleSpritePhases[] = {"Early / peaceful", "Day",
                                                      "Night"};
inline constexpr const char* kGameStateNames[] = {"Rain & Rescue Zelda",
                                                  "Pendants", "Crystals"};

// World Labels
inline constexpr const char* kWorldNames[] = {"Light World", "Dark World",
                                              "Special World"};

// Area Size Names
inline constexpr const char* kAreaSizeNames[] = {"Small (1x1)", "Large (2x2)",
                                                 "Wide (2x1)", "Tall (1x2)"};

// UI Styling Constants
inline constexpr float kInputFieldSize = 30.f;
inline constexpr float kHexByteInputWidth = 50.f;
inline constexpr float kHexWordInputWidth = 70.f;
inline constexpr float kCompactButtonWidth = 60.f;
inline constexpr float kIconButtonWidth = 40.f;  // Comfortable touch target
inline constexpr float kPanelToggleButtonWidth = 40.f;  // Panel toggle buttons
inline constexpr float kSmallButtonWidth = 80.f;
inline constexpr float kMediumButtonWidth = 90.f;
inline constexpr float kLargeButtonWidth = 100.f;

// Table Column Width Constants
inline constexpr float kTableColumnWorld = 120.f;
inline constexpr float kTableColumnMap = 80.f;
inline constexpr float kTableColumnAreaSize = 120.f;
inline constexpr float kTableColumnLock = 50.f;
inline constexpr float kTableColumnGraphics = 80.f;
inline constexpr float kTableColumnPalettes = 80.f;
inline constexpr float kTableColumnProperties = 100.f;
inline constexpr float kTableColumnTools = 80.f;
inline constexpr float kTableColumnView = 80.f;
inline constexpr float kTableColumnQuick = 80.f;

// Combo Box Width Constants
inline constexpr float kComboWorldWidth = 115.f;
inline constexpr float kComboAreaSizeWidth = 115.f;
inline constexpr float kComboGameStateWidth = 100.f;

// Button Width Constants for Table
inline constexpr float kTableButtonGraphics = 75.f;
inline constexpr float kTableButtonPalettes = 75.f;
inline constexpr float kTableButtonProperties = 95.f;
inline constexpr float kTableButtonTools = 75.f;
inline constexpr float kTableButtonView = 75.f;
inline constexpr float kTableButtonQuick = 75.f;

// Spacing and Padding
inline constexpr float kCompactItemSpacing = 4.f;
inline constexpr float kCompactFramePadding = 2.f;

// Map Size Constants (shared across overworld subsystems)
inline constexpr unsigned int kOverworldMapSize = 0x200;

// Tile16 selector geometry. Shared by the selector widget config and the
// selector panel's preferred dock width so the two cannot drift apart.
inline constexpr int kTile16SelectorColumns = 8;
inline constexpr float kTile16SelectorScale = 2.0f;
inline constexpr float kTile16SelectorDrawOffsetX = 2.0f;

// Highlight colors shared by the map Tile16 placement overlay and the Tile16
// editor's Tile8 usage overlay, derived from active theme tokens.
inline ImU32 TileUsageHighlightFill() {
  ImVec4 color = gui::ConvertColorToImVec4(
      gui::ThemeManager::Get().GetCurrentTheme().selection_secondary);
  color.w = 80.0f / 255.0f;
  return ImGui::ColorConvertFloat4ToU32(color);
}

inline ImU32 TileUsageHighlightEdge() {
  ImVec4 color = gui::ConvertColorToImVec4(
      gui::ThemeManager::Get().GetCurrentTheme().accent);
  color.w = 180.0f / 255.0f;
  return ImGui::ColorConvertFloat4ToU32(color);
}

// Screen under the cursor. The selected map keeps the canvas's white
// outline; this uses the secondary selection token so the two stay distinct.
inline ImVec4 HoverMapHighlightColor() {
  ImVec4 color = gui::ConvertColorToImVec4(
      gui::ThemeManager::Get().GetCurrentTheme().selection_secondary);
  color.w = 0.95f;
  return color;
}

// Zoom/pan constants - centralized for consistency across all zoom controls.
// Interactive zoom steps move smoothly along a predictable ladder that always
// passes cleanly through 100% (1:1 true map size). Fit-to-view and direct
// SetZoomScale may still land outside the preset list within [min, max].
inline constexpr float kOverworldMinZoom = 0.1f;
inline constexpr float kOverworldMaxZoom = 5.0f;
inline constexpr float kOverworldDefaultZoom = 1.0f;
inline constexpr float kOverworldZoomSnapTolerance = 0.025f;
inline constexpr std::array<float, 15> kOverworldZoomStops = {
    0.25f, 0.33f, 0.5f, 0.67f, 0.75f, 0.85f, 1.0f, 1.25f,
    1.5f,  1.75f, 2.0f, 2.5f,  3.0f,  4.0f,  5.0f};
inline constexpr float kOverworldWheelZoomFactor = 1.10f;
inline constexpr float kOverworldButtonZoomFactor = 1.25f;

// Canvas navigation feel. Every scroll/pan tunable lives here.
//
// Wheel and trackpad pan move in whole "detents" of kOverworldPanSnapMapPx
// map pixels (8 = one tile8, scaled by zoom) instead of ImGui's default
// fractional 80px-vertical / 32px-horizontal steps. Sub-detent input is kept
// only while the wheel keeps moving, so trackpad momentum tails stop instead
// of creeping the view.
inline constexpr float kOverworldWheelPanPx = 64.0f;  // per wheel notch
inline constexpr float kOverworldPanSnapMapPx = 8.0f;
inline constexpr float kOverworldWheelDeadzone = 0.05f;  // wheel units/frame
inline constexpr float kOverworldWheelIdleResetSec = 0.08f;
// Cmd/Ctrl+wheel: wheel units accumulated before one zoom stop is applied,
// anchored at the cursor. Fractions carry across frames so a trackpad or
// browser wheel burst can take several small deltas per step without dropping.
inline constexpr float kOverworldWheelZoomIdleResetSec = 0.16f;
inline constexpr float kOverworldWheelZoomUnitsPerStep = 1.0f;

enum class EditingMode { MOUSE = 0, DRAW_TILE = 1, FILL_TILE = 2 };

enum class EntityEditMode {
  NONE = 0,
  ENTRANCES = 1,
  EXITS = 2,
  ITEMS = 3,
  SPRITES = 4,
  TRANSPORTS = 5,
  MUSIC = 6
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_CONSTANTS_H
