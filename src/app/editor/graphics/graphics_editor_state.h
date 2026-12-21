#ifndef YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_EDITOR_STATE_H
#define YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_EDITOR_STATE_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "app/editor/graphics/graphics_edit_context.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/graphics_sheet_constants.h"
#include "app/gfx/types/snes_palette.h"
#include "imgui/imgui.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze {
namespace zelda3 {
struct GameData;
}  // namespace zelda3

namespace editor {

/**
 * @brief Pixel editing tool types for the graphics editor
 */
enum class PixelTool {
  kSelect,      // Rectangle selection
  kLasso,       // Freeform selection
  kPencil,      // Single pixel drawing
  kBrush,       // Multi-pixel brush
  kEraser,      // Set pixels to transparent (index 0)
  kFill,        // Flood fill
  kLine,        // Line drawing
  kRectangle,   // Rectangle outline/fill
  kEyedropper,  // Color picker from canvas
  kHand,        // Pan the canvas
  kStamp,       // Paint a rectangle captured from a donor sheet
};

/**
 * @brief Symmetry mirroring mode for pixel-art drawing tools
 */
enum class PixelSymmetryMode {
  kNone = 0,
  kMirrorX,
  kMirrorY,
  kFourWay,
};

/**
 * @brief Axis bounds used when applying symmetry mirroring
 */
enum class PixelSymmetryScope {
  kTile8x8 = 0,
  kBlock16x16,
  kSelection,
};

/**
 * @brief Selection data for copy/paste operations
 */
struct PixelSelection {
  std::vector<uint8_t> pixel_data;  // Copied pixel indices
  gfx::SnesPalette palette;         // Associated palette
  int x = 0;                        // Selection origin X
  int y = 0;                        // Selection origin Y
  int width = 0;                    // Selection width
  int height = 0;                   // Selection height
  bool is_active = false;           // Whether selection exists
  bool is_floating = false;         // Floating vs committed

  void Clear() {
    pixel_data.clear();
    x = y = width = height = 0;
    is_active = false;
    is_floating = false;
  }
};

/**
 * @brief Transient highlight for focusing a tile in the pixel editor.
 */
struct TileHighlight {
  uint16_t sheet_id = 0;
  uint16_t tile_index = 0;
  double start_time = 0.0;
  double duration = 0.0;
  bool active = false;
  std::string label;

  void Clear() {
    active = false;
    label.clear();
    duration = 0.0;
    start_time = 0.0;
  }
};

// A display choice, never an authored palette or a graphics-save operation.
struct GraphicsPaletteSelection {
  std::string group;
  int palette = 0;
  int row = 0;
  // For 16-color CGRAM rows feeding 3bpp sheets: 0 = LOW (colors 0-7),
  // 8 = HIGH (colors 8-15). Ignored when the group layout is already <= 8.
  int half_offset = 0;
  // Optional resolved path to a custom BGR555 .pal file (used when group is
  // empty or as companion palette metadata).
  std::string pal_file;
  std::string label;
  std::optional<gfx::SnesPalette> custom_palette;
};

/**
 * @brief Shared state between GraphicsEditor panel components
 *
 * This class maintains the state that needs to be shared between the
 * Sheet Browser, Pixel Editor, and Palette Controls panels. It provides
 * a single source of truth for selection, current sheet, palette, and
 * editing state.
 */
struct CatalogTileBrowserState;

class GraphicsEditorState {
 public:
  // Navigation belongs to this editor session. Never carry write previews.
  std::function<void(CatalogTileBrowserState&)> open_plan_art;
  std::function<void()> back_to_overworld;

  // --- Current Selection ---
  uint16_t current_sheet_id = 0;
  std::set<uint16_t> open_sheets;
  std::set<uint16_t> selected_sheets;  // Multi-select support

  // Per-world OOSG ($DF–$FE) plane shown in the pixel editor. Defaults to the
  // dungeon window so room canvases match what you paint. Only meaningful when
  // GameData has a gfx_sheet_window (or source world sheets).
  zelda3::GfxSheetWindowWorld oosg_edit_world =
      zelda3::GfxSheetWindowWorld::kDungeon;
  // Track every edited plane. The displayed sheet store changes on navigation;
  // per-world pixels remain in GameData until their save commits.
  std::map<uint16_t, std::set<zelda3::GfxSheetWindowWorld>>
      oosg_modified_worlds;

  // --- Editing State ---
  PixelTool current_tool = PixelTool::kPencil;
  uint8_t current_color_index = 1;    // Palette index (0 = transparent)
  uint8_t secondary_color_index = 0;  // Secondary palette index (swap via 'X')
  uint8_t brush_size = 1;             // 1-8 pixel brush
  bool fill_contiguous = true;        // Fill tool: contiguous only
  bool rect_filled = false;           // Rectangle tool: filled vs outline
  PixelSymmetryMode symmetry_mode = PixelSymmetryMode::kNone;
  PixelSymmetryScope symmetry_scope = PixelSymmetryScope::kBlock16x16;

  // --- Unified Scratch / Custom 2/3/4BPP Asset Editing State ---
  // When active_scratch_asset_id is set, PixelEditorPanel paints into the
  // corresponding scratch or custom manifest asset (full 2/3/4bpp support)
  // rather than a 3bpp ROM sheet.
  std::optional<uint64_t> active_scratch_asset_id;
  std::set<uint64_t> open_scratch_assets;
  std::optional<uint64_t> requested_scratch_tab;

  void OpenScratchAssetInPixelEditor(uint64_t asset_id) {
    if (on_before_sheet_selected)
      on_before_sheet_selected();
    open_scratch_assets.insert(asset_id);
    active_scratch_asset_id = asset_id;
    requested_scratch_tab = asset_id;
    requested_sheet_tab.reset();
  }

  void CloseScratchAssetInPixelEditor(uint64_t asset_id) {
    open_scratch_assets.erase(asset_id);
    if (active_scratch_asset_id == asset_id) {
      active_scratch_asset_id.reset();
    }
    if (requested_scratch_tab == asset_id) {
      requested_scratch_tab.reset();
    }
  }

  // --- View State ---
  static constexpr float kInitialSheetZoom = 2.0f;
  bool use_initial_sheet_zoom = true;
  float zoom_level = kInitialSheetZoom;  // 1x to 16x
  bool show_grid = true;                 // 8x8 tile grid
  bool show_pixel_grid = false;          // 1-pixel grid (drawn at 6x and up)
  bool show_tile_boundaries = true;      // 16x16 tile boundaries
  ImVec2 pan_offset = {0, 0};            // Canvas pan offset

  // --- Overlay State (for enhanced UX) ---
  bool show_cursor_crosshair = true;     // Crosshair at cursor position
  bool show_brush_preview = true;        // Preview footprint for brush/eraser
  bool show_transparency_grid = true;    // Checkerboard for transparent pixels
  bool show_pixel_info_tooltip = false;  // Tooltip with pixel info on hover
  bool show_actual_size_preview = true;  // Floating 1x/2x 16x16 SNES preview
  int actual_size_preview_scale = 0;     // 0 = 1x+2x, 1 = 1x, 2 = 2x

  // No entry means the sheet's loaded colors. This editor state belongs to one
  // session; choices survive sheet/session navigation, not a ROM replacement.
  std::map<uint16_t, GraphicsPaletteSelection> preview_palettes;

  const GraphicsPaletteSelection* PreviewPalette(uint16_t sheet) const {
    const auto found = preview_palettes.find(sheet);
    return found == preview_palettes.end() ? nullptr : &found->second;
  }

  // The Sheet Browser's palette for every sheet, also a display choice. Unset
  // means loaded colors; a later per-sheet choice overrides that one sheet.
  std::optional<GraphicsPaletteSelection> browser_palette;

  void ClearPreviewPalettes() {
    preview_palettes.clear();
    browser_palette.reset();
  }

  // --- Selection State ---
  PixelSelection selection;
  ImVec2 selection_start;        // Drag start point
  bool is_selecting = false;     // Currently drawing selection
  TileHighlight tile_highlight;  // Active tile focus hint

  // --- Modified Sheets Tracking ---
  std::set<uint16_t> modified_sheets;

  // --- Sheet store (graphics_sheet_sync.h) ---
  // The session whose GraphicsSheetStore holds the pixels; pixel writes go
  // there, and the Arena's bitmaps are display copies.
  zelda3::GameData* game_data = nullptr;
  std::optional<GraphicsEditContext> source_context;
  uint64_t source_context_revision = 0;
  // Set once when navigating to an existing pixel-editor tab.
  std::optional<uint16_t> requested_sheet_tab;
  // Set once when requesting a floating pop-out canvas window for a sheet.
  std::optional<uint16_t> requested_popout_sheet;

  const GraphicsEditTarget* SourceTarget() const {
    if (!source_context || source_context->owner != game_data ||
        source_context->selected_target >= source_context->targets.size()) {
      return nullptr;
    }
    const auto& target =
        source_context->targets[source_context->selected_target];
    return target.sheet_id == current_sheet_id ? &target : nullptr;
  }

  void SelectSourceTarget(size_t index) {
    if (!source_context || index >= source_context->targets.size()) {
      return;
    }
    if (on_before_sheet_selected)
      on_before_sheet_selected();
    source_context->selected_target = index;
    const auto& target = source_context->targets[index];
    current_color_index = 0;
    if (target.is_4bpp_preview) {
      if (on_preview_target_selected) {
        on_preview_target_selected(index);
      }
      return;
    }
    active_scratch_asset_id.reset();
    requested_scratch_tab.reset();
    SelectSheet(target.sheet_id);
    requested_sheet_tab = target.sheet_id;
    HighlightTile(target.sheet_id, target.tile_index, target.label, 8.0);
  }

  void ClearSourceContext() {
    source_context.reset();
    ++source_context_revision;
  }
  // Store revision each Arena sheet was last refreshed from.
  std::array<uint64_t, gfx::kGraphicsSheetCapacity> arena_revisions{};

  // --- Callbacks for cross-panel communication ---
  std::function<void()> on_before_sheet_selected;
  std::function<void(uint16_t)> on_sheet_selected;
  std::function<void(size_t)> on_preview_target_selected;
  std::function<void()> on_tool_changed;
  std::function<void(uint16_t)> on_sheet_modified;

  // --- Methods ---

  /**
   * @brief Mark a sheet as modified for save tracking
   */
  void MarkSheetModified(uint16_t sheet_id) {
    modified_sheets.insert(sheet_id);
    if (on_sheet_modified) {
      on_sheet_modified(sheet_id);
    }
  }

  /**
   * @brief Clear modification tracking (after save)
   */
  void ClearModifiedSheets() {
    modified_sheets.clear();
    oosg_modified_worlds.clear();
  }

  /**
   * @brief Clear specific sheets from modification tracking
   */
  void ClearModifiedSheets(const std::set<uint16_t>& sheet_ids) {
    for (auto sheet_id : sheet_ids) {
      modified_sheets.erase(sheet_id);
      oosg_modified_worlds.erase(sheet_id);
    }
  }

  /**
   * @brief Check if any sheets have unsaved changes
   */
  bool HasUnsavedChanges() const { return !modified_sheets.empty(); }

  /**
   * @brief Select a sheet for editing
   */
  void SelectSheet(uint16_t sheet_id) {
    if ((sheet_id != current_sheet_id || active_scratch_asset_id.has_value()) &&
        on_before_sheet_selected)
      on_before_sheet_selected();
    active_scratch_asset_id.reset();
    requested_scratch_tab.reset();
    current_sheet_id = sheet_id;
    requested_sheet_tab = sheet_id;
    open_sheets.insert(sheet_id);
    if (on_sheet_selected) {
      on_sheet_selected(sheet_id);
    }
  }

  /**
   * @brief Highlight a tile in the current sheet for quick visual focus
   */
  void HighlightTile(uint16_t sheet_id, uint16_t tile_index,
                     const std::string& label = "",
                     double duration_secs = 3.0) {
    tile_highlight.sheet_id = sheet_id;
    tile_highlight.tile_index = tile_index;
    tile_highlight.label = label;
    tile_highlight.start_time = ImGui::GetTime();
    tile_highlight.duration = duration_secs;
    tile_highlight.active = true;
  }

  /**
   * @brief Close a sheet tab
   */
  void CloseSheet(uint16_t sheet_id) { open_sheets.erase(sheet_id); }

  /**
   * @brief Set the current editing tool
   */
  void SetTool(PixelTool tool) {
    current_tool = tool;
    if (on_tool_changed) {
      on_tool_changed();
    }
  }

  /**
   * @brief Set zoom level with clamping
   */
  void SetZoom(float zoom) {
    use_initial_sheet_zoom = false;
    zoom_level = std::clamp(zoom, 1.0f, 16.0f);
  }

  // Keep the complete sheet visible until a deliberate Zoom or Fit.
  void SizeInitialSheet(float width, float height, int pixels_x, int pixels_y) {
    if (!use_initial_sheet_zoom || pixels_x <= 0 || pixels_y <= 0 ||
        width <= 0 || height <= 0)
      return;
    zoom_level = width >= pixels_x * kInitialSheetZoom &&
                         height >= pixels_y * kInitialSheetZoom
                     ? kInitialSheetZoom
                     : 1.0f;
  }

  void ZoomIn() { SetZoom(zoom_level + 1.0f); }
  void ZoomOut() { SetZoom(zoom_level - 1.0f); }

  /**
   * @brief Get tool name for status display
   */
  const char* GetToolName() const {
    switch (current_tool) {
      case PixelTool::kSelect:
        return "Select";
      case PixelTool::kLasso:
        return "Lasso";
      case PixelTool::kPencil:
        return "Pencil";
      case PixelTool::kBrush:
        return "Brush";
      case PixelTool::kEraser:
        return "Eraser";
      case PixelTool::kFill:
        return "Fill";
      case PixelTool::kLine:
        return "Line";
      case PixelTool::kRectangle:
        return "Rectangle";
      case PixelTool::kEyedropper:
        return "Eyedropper";
      case PixelTool::kHand:
        return "Hand";
      default:
        return "Unknown";
    }
  }
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_EDITOR_STATE_H
