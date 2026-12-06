#ifndef YAZE_GUI_CANVAS_H
#define YAZE_GUI_CANVAS_H

#include "app/gfx/render/tilemap.h"
#define IMGUI_DEFINE_MATH_OPERATORS

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/types/span.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/util/bpp_format_manager.h"
#include "app/gui/canvas/bpp_format_ui.h"
#include "app/gui/canvas/canvas_context_menu.h"
#include "app/gui/canvas/canvas_draw.h"
#include "app/gui/canvas/canvas_geometry.h"
#include "app/gui/canvas/canvas_interaction_handler.h"
#include "app/gui/canvas/canvas_menu.h"
#include "app/gui/canvas/canvas_modals.h"
#include "app/gui/canvas/canvas_performance_integration.h"
#include "app/gui/canvas/canvas_pipelines.h"
#include "app/gui/canvas/canvas_popup.h"
#include "app/gui/canvas/canvas_rendering.h"
#include "app/gui/canvas/canvas_state.h"
#include "app/gui/canvas/canvas_types.h"
#include "app/gui/canvas/canvas_usage_tracker.h"
#include "app/gui/canvas/canvas_utils.h"
#include "app/gui/widgets/palette_editor_widget.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"

namespace yaze {

/**
 * @namespace yaze::gui
 * @brief Graphical User Interface (GUI) components for the application.
 */
namespace gui {

// Forward declarations (full includes would cause circular dependency or bloat)
class CanvasAutomationAPI;
struct CanvasExtensions;

using gfx::Bitmap;
using gfx::BitmapTable;

/**
 * @brief Input snapshot for desktop canvas wheel-zoom disambiguation
 */
struct CanvasWheelZoomInput {
  bool wheel_zoom_enabled = true;
  bool host_owns_wheel = false;
  bool canvas_hovered = false;
  bool want_text_input = false;
  bool any_popup_open = false;
  bool any_item_active_other = false;
  bool ctrl_or_super_down = false;
  float wheel_y = 0.0f;
};

/**
 * @brief Result of evaluating desktop canvas wheel zoom
 */
struct CanvasWheelZoomResult {
  bool consumed = false;
  float new_scale = 1.0f;
  ImVec2 new_scrolling = ImVec2(0, 0);
};

/**
 * @brief Pure gesture-disambiguation helper for desktop Ctrl/Cmd+Wheel zoom.
 *
 * Only consumes wheel input when the canvas owns hover/focus (not typing in a
 * text input, no popup open, no other widget active, and host did not claim
 * wheel navigation via ImGuiWindowFlags_NoScrollWithMouse).
 */
CanvasWheelZoomResult EvaluateDesktopWheelZoom(
    const CanvasWheelZoomInput& input, const CanvasGeometry& geometry,
    float current_scale, ImVec2 mouse_screen_pos, float min_scale = 0.25f,
    float max_scale = 8.0f);

/**
 * @class Canvas
 * @brief Modern, robust canvas for drawing and manipulating graphics.
 *
 * Following ImGui design patterns, this Canvas class provides:
 * - Modular configuration through CanvasConfig
 * - Separate selection state management
 * - Enhanced palette management integration
 * - Performance-optimized rendering
 * - Comprehensive context menu system
 */
class Canvas {
 public:
  // Default constructor
  Canvas();
  ~Canvas();

  /**
   * @brief Initialize canvas with configuration (post-construction)
   * Preferred over constructor parameters for new code.
   */
  void Init(const CanvasConfig& config);
  void Init(const std::string& id, ImVec2 canvas_size = ImVec2(0, 0));

  // Thin delegators (editor headers use these in member initializers).
  explicit Canvas(const std::string& id);
  explicit Canvas(const std::string& id, ImVec2 canvas_size);
  explicit Canvas(const std::string& id, ImVec2 canvas_size,
                  CanvasGridSize grid_size);
  explicit Canvas(const std::string& id, ImVec2 canvas_size,
                  CanvasGridSize grid_size, float global_scale);
  explicit Canvas(gfx::IRenderer* renderer);
  explicit Canvas(gfx::IRenderer* renderer, const std::string& id);
  explicit Canvas(gfx::IRenderer* renderer, const std::string& id,
                  ImVec2 canvas_size);
  explicit Canvas(gfx::IRenderer* renderer, const std::string& id,
                  ImVec2 canvas_size, CanvasGridSize grid_size);
  explicit Canvas(gfx::IRenderer* renderer, const std::string& id,
                  ImVec2 canvas_size, CanvasGridSize grid_size,
                  float global_scale);

  // Set renderer after construction (for late initialization)
  void SetRenderer(gfx::IRenderer* renderer) { renderer_ = renderer; }
  gfx::IRenderer* renderer() const { return renderer_; }

  // COMPAT: prefer CanvasFrameOptions.grid_step for per-frame grid control
  void SetGridSize(CanvasGridSize grid_size) {
    switch (grid_size) {
      case CanvasGridSize::k8x8:
        config_.grid_step = 8.0f;
        break;
      case CanvasGridSize::k16x16:
        config_.grid_step = 16.0f;
        break;
      case CanvasGridSize::k32x32:
        config_.grid_step = 32.0f;
        break;
      case CanvasGridSize::k64x64:
        config_.grid_step = 64.0f;
        break;
    }
    custom_step_ = config_.grid_step;
  }

  // COMPAT: prefer CanvasFrameOptions.grid_step for per-frame grid control
  void SetCustomGridStep(float step) {
    config_.grid_step = step;
    custom_step_ = step;
  }

  // COMPAT: prefer CanvasFrameOptions.grid_step for per-frame grid control
  void SetCanvasGridSize(CanvasGridSize grid_size) { SetGridSize(grid_size); }

  CanvasGridSize grid_size() const {
    if (config_.grid_step == 8.0f)
      return CanvasGridSize::k8x8;
    if (config_.grid_step == 16.0f)
      return CanvasGridSize::k16x16;
    if (config_.grid_step == 32.0f)
      return CanvasGridSize::k32x32;
    if (config_.grid_step == 64.0f)
      return CanvasGridSize::k64x64;
    return CanvasGridSize::k16x16;  // Default
  }

  void UpdateColorPainter(gfx::IRenderer* renderer, gfx::Bitmap& bitmap,
                          const ImVec4& color,
                          const std::function<void()>& event, int tile_size,
                          float scale = 1.0f);

  void UpdateInfoGrid(ImVec2 bg_size, float grid_size = 64.0f,
                      int label_id = 0);

  // ==================== Modern ImGui-Style Interface ====================

  /**
   * @brief Begin canvas rendering (ImGui-style)
   *
   * Modern alternative to DrawBackground(). Handles:
   * - Background and border rendering
   * - Size calculation
   * - Scroll/drag setup
   * - Context menu
   *
   * Usage:
   * ```cpp
   * canvas.Begin();
   * canvas.DrawBitmap(bitmap);
   * if (canvas.DrawTilePainter(tile, 16)) { ... }
   * canvas.End();  // Draws grid and overlay
   * ```
   */
  void Begin(ImVec2 canvas_size = ImVec2(0, 0));
  void Begin(const CanvasFrameOptions& options);

  /**
   * @brief End canvas rendering (ImGui-style)
   *
   * Modern alternative to manual DrawGrid() + DrawOverlay().
   * Automatically draws grid and overlay if enabled.
   */
  void End();
  void End(const CanvasFrameOptions& options);

  // ==================== Legacy Interface (Backward Compatible)
  // ====================

  // Background for the Canvas represents region without any content drawn to
  // it, but can be controlled by the user. This is the low-level frame setup;
  // prefer gui::BeginCanvas(..., CanvasFrameOptions) when you need child
  // windows, optional grid step, and matching EndCanvas.
  void DrawBackground(ImVec2 canvas_size = ImVec2(0, 0),
                      std::optional<ImVec2> viewport_size = std::nullopt);

  // Context Menu refers to what happens when the right mouse button is pressed
  // This routine also handles the scrolling for the canvas.
  void DrawContextMenu();

  // Phase 4: Use unified menu item definition from canvas_menu.h
  using CanvasMenuItem = gui::CanvasMenuItem;

  // Enhanced canvas components (non-optional, used every frame)
  std::unique_ptr<CanvasContextMenu> context_menu_;
  std::shared_ptr<CanvasUsageTracker> usage_tracker_;
  std::shared_ptr<CanvasPerformanceIntegration> performance_integration_;
  CanvasInteractionHandler interaction_handler_;

  void AddContextMenuItem(const gui::CanvasMenuItem& item);
  void ClearContextMenuItems();
  // Called once before opening/rendering a new context menu. Editors can build
  // actions from the click location; false rejects an invalid target.
  void SetContextMenuOpenCallback(std::function<bool(const ImVec2&)> callback) {
    context_menu_open_callback_ = std::move(callback);
  }
  bool PrepareContextMenu(const ImVec2& screen_position) {
    return !context_menu_open_callback_ ||
           context_menu_open_callback_(screen_position);
  }
  std::optional<ImVec2> context_menu_open_screen_position() const {
    return context_menu_ ? context_menu_->context_open_screen_position()
                         : std::nullopt;
  }

  // Phase 4: Access to editor-provided menu definition
  CanvasMenuDefinition& editor_menu() { return editor_menu_; }
  const CanvasMenuDefinition& editor_menu() const { return editor_menu_; }
  void SetContextMenuEnabled(bool enabled) { context_menu_enabled_ = enabled; }
  void SetShowBuiltinContextMenu(bool show) {
    config_.show_builtin_context_menu = show;
  }

  // Persistent popup management for context menu actions
  void OpenPersistentPopup(const std::string& popup_id,
                           std::function<void()> render_callback);
  void ClosePersistentPopup(const std::string& popup_id);
  void RenderPersistentPopups();

  // Popup registry access (Phase 3: for advanced users and testing)
  PopupRegistry& GetPopupRegistry() { return popup_registry_; }
  const PopupRegistry& GetPopupRegistry() const { return popup_registry_; }

  // Enhanced view and edit operations
  void ShowAdvancedCanvasProperties();
  void ShowScalingControls();
  void SetZoomToFit(const gfx::Bitmap& bitmap);
  void ResetView();
  void ApplyConfigSnapshot(const CanvasConfig& snapshot);
  void ApplyScaleSnapshot(const CanvasConfig& snapshot);

  // Modular component access
  CanvasConfig& GetConfig() { return config_; }
  const CanvasConfig& GetConfig() const { return config_; }
  CanvasSelection& GetSelection() { return selection_; }
  const CanvasSelection& GetSelection() const { return selection_; }
  // Clear modern, interaction-handler, and legacy selection state together.
  void ClearSelection();

  // Enhanced palette management
  void InitializePaletteEditor(Rom* rom);
  void ShowPaletteEditor();
  void ShowColorAnalysis();
  bool ApplyROMPalette(int group_index, int palette_index);

  // BPP format management
  void ShowBppFormatSelector();
  void ShowBppAnalysis();
  void ShowBppConversionDialog();
  bool ConvertBitmapFormat(gfx::BppFormat target_format);
  gfx::BppFormat GetCurrentBppFormat() const;

  // Enhanced canvas management
  void InitializeEnhancedComponents();
  void SetUsageMode(CanvasUsage usage);
  auto usage_mode() const { return config_.usage_mode; }

  void RecordCanvasOperation(const std::string& operation_name, double time_ms);
  void ShowPerformanceUI();
  void ShowUsageReport();

  // Interaction handler access
  CanvasInteractionHandler& GetInteractionHandler() {
    return interaction_handler_;
  }
  const CanvasInteractionHandler& GetInteractionHandler() const {
    return interaction_handler_;
  }

  // Automation API access (Phase 4A)
  CanvasAutomationAPI* GetAutomationAPI();

  // Initialization and cleanup
  void InitializeDefaults();
  void Cleanup();

  // Size reporting for ImGui table integration
  ImVec2 GetMinimumSize() const;
  ImVec2 GetPreferredSize() const;
  ImVec2 GetCurrentSize() const { return config_.canvas_size; }
  void SetAutoResize(bool auto_resize) { config_.auto_resize = auto_resize; }
  bool IsAutoResize() const { return config_.auto_resize; }

  // Table integration helpers
  void ReserveTableSpace(const std::string& label = "");
  bool BeginTableCanvas(const std::string& label = "");
  void EndTableCanvas();

  /**
   * @brief Begin canvas in table cell with frame options (modern API)
   * Returns CanvasRuntime for stateless helper usage.
   * Handles child sizing, scrollbars, and table integration.
   */
  CanvasRuntime BeginInTable(const std::string& label,
                             const CanvasFrameOptions& options);
  void EndInTable(CanvasRuntime& runtime, const CanvasFrameOptions& options);

  // Improved interaction detection
  bool HasValidSelection() const;
  bool WasClicked(ImGuiMouseButton button = ImGuiMouseButton_Left) const;
  bool WasDoubleClicked(ImGuiMouseButton button = ImGuiMouseButton_Left) const;
  ImVec2 GetLastClickPosition() const;

  // Tile painter methods
  bool DrawTilePainter(const Bitmap& bitmap, int size, float scale = 1.0f);
  bool DrawSolidTilePainter(const ImVec4& color, int size);
  void DrawTileOnBitmap(int tile_size, gfx::Bitmap* bitmap, ImVec4 color);

  void DrawOutline(int x, int y, int w, int h);
  void DrawOutlineWithColor(int x, int y, int w, int h, ImVec4 color);
  void DrawOutlineWithColor(int x, int y, int w, int h, uint32_t color);

  void DrawRect(int x, int y, int w, int h, ImVec4 color);

  void DrawText(const std::string& text, int x, int y);
  void DrawGridLines(float grid_step);

  void DrawInfoGrid(float grid_step = 64.0f, int tile_id_offset = 8,
                    int label_id = 0);

  void DrawLayeredElements();

  int GetTileIdFromMousePos() {
    float x = mouse_pos_in_canvas_.x;
    float y = mouse_pos_in_canvas_.y;
    float step = custom_step_ != 0.0f ? custom_step_ : config_.grid_step;
    float scale = config_.global_scale != 0.0f ? config_.global_scale : 1.0f;
    if (step <= 0.0f) {
      return -1;
    }
    int num_columns = (canvas_sz_.x / scale) / step;
    int num_rows = (canvas_sz_.y / scale) / step;
    if (num_columns <= 0 || num_rows <= 0) {
      return -1;
    }
    int tile_id = static_cast<int>(
        (x / step) + (y / step) * static_cast<float>(num_columns));
    if (tile_id >= num_columns * num_rows) {
      tile_id = -1;  // Invalid tile ID
    }
    return tile_id;
  }
  void DrawCustomHighlight(float grid_step);
  bool IsMouseHovering() const { return is_hovered_; }
  void ZoomIn();
  void ZoomOut();

  // Points accessors - points_ is maintained separately for custom overlay
  // drawing
  const ImVector<ImVec2>& points() const { return points_; }
  ImVector<ImVec2>* mutable_points() { return &points_; }
  auto push_back(ImVec2 pos) { points_.push_back(pos); }
  auto draw_list() const { return draw_list_; }
  auto zero_point() const { return canvas_p0_; }
  ImVec2 ToCanvasPos(ImVec2 local) const;
  auto scrolling() const { return scrolling_; }
  void set_scrolling(ImVec2 scroll) {
    state_.geometry.scrolling = scroll;
    scrolling_ = scroll;
    config_.scrolling = scroll;  // Sync to config for persistence
  }
  auto drawn_tile_position() const { return drawn_tile_pos_; }
  auto canvas_size() const { return canvas_sz_; }
  // COMPAT: prefer CanvasRuntime.scale for per-frame scale control
  void set_global_scale(float scale);
  void set_draggable(bool draggable) { draggable_ = draggable; }
  void SetWheelZoomEnabled(bool enabled) {
    wheel_zoom_enabled_ = enabled;
    wheel_zoom_explicit_ = true;
  }
  bool IsWheelZoomEnabled() const { return wheel_zoom_enabled_; }

  // Modern accessors using modular structure
  bool IsSelectRectActive() const { return select_rect_active_; }
  const std::vector<ImVec2>& GetSelectedTiles() const {
    return selected_tiles_;
  }
  ImVec2 GetSelectedTilePos() const { return selected_tile_pos_; }
  void SetSelectedTilePos(ImVec2 pos) { selected_tile_pos_ = pos; }

  // Configuration accessors
  // COMPAT: prefer CanvasFrameOptions.canvas_size for per-frame size control
  void SetCanvasSize(ImVec2 canvas_size) {
    config_.canvas_size = canvas_size;
    config_.custom_canvas_size = true;
  }
  float GetGlobalScale() const { return config_.global_scale; }
  void SetGridEnabled(bool enabled) {
    config_.enable_grid = enabled;
    enable_grid_ = enabled;
  }
  // COMPAT: prefer CanvasRuntime.scale for per-frame scale control
  void SetGlobalScale(float scale) { config_.global_scale = scale; }
  bool* GetCustomLabelsEnabled() { return &config_.enable_custom_labels; }
  float GetGridStep() const { return config_.grid_step; }

  // Rectangle selection boundary control (prevents wrapping in large maps)
  void SetClampRectToLocalMaps(bool clamp) {
    config_.clamp_rect_to_local_maps = clamp;
  }
  bool GetClampRectToLocalMaps() const {
    return config_.clamp_rect_to_local_maps;
  }
  float GetCanvasWidth() const { return config_.canvas_size.x; }
  float GetCanvasHeight() const { return config_.canvas_size.y; }

  // Legacy compatibility accessors
  auto select_rect_active() const { return select_rect_active_; }
  auto selected_tiles() const { return selected_tiles_; }
  auto selected_tile_pos() const { return selected_tile_pos_; }
  void set_selected_tile_pos(ImVec2 pos) { selected_tile_pos_ = pos; }
  auto global_scale() const { return config_.global_scale; }
  auto custom_labels_enabled() { return &config_.enable_custom_labels; }
  auto custom_step() const { return config_.grid_step; }
  auto width() const { return config_.canvas_size.x; }
  auto height() const { return config_.canvas_size.y; }

  // Public accessors for methods that need to be accessed externally
  auto canvas_id() const { return canvas_id_; }

  // Public methods for drawing operations
  void DrawBitmap(Bitmap& bitmap, int border_offset, float scale);
  void DrawBitmap(Bitmap& bitmap, int x_offset, int y_offset,
                  float scale = 1.0f, int alpha = 255);
  void DrawBitmap(Bitmap& bitmap, ImVec2 offset, float scale, int alpha = 255);
  void DrawBitmap(Bitmap& bitmap, ImVec2 dest_pos, ImVec2 dest_size,
                  ImVec2 src_pos, ImVec2 src_size);
  void DrawBitmapTable(const BitmapTable& gfx_bin);
  /**
   * @brief Draw group of bitmaps for multi-tile selection preview
   * @param group Vector of tile IDs to draw
   * @param tilemap Tilemap containing the tiles
   * @param tile_size Size of each tile (default 16)
   * @param scale Rendering scale (default 1.0)
   * @param local_map_size Size of local map in pixels (default 512 for standard
   * maps)
   * @param total_map_size Total map size for boundary clamping (default
   * 4096x4096)
   */
  void DrawBitmapGroup(std::vector<int>& group, gfx::Tilemap& tilemap,
                       int tile_size, float scale = 1.0f,
                       int local_map_size = 0x200,
                       ImVec2 total_map_size = ImVec2(0x1000, 0x1000));
  void DrawBitmapPreview(Bitmap& bitmap, const BitmapPreviewOptions& options);
  bool DrawTilemapPainter(gfx::Tilemap& tilemap, int current_tile);
  void DrawSelectRect(int current_map, int tile_size = 0x10,
                      float scale = 1.0f);
  bool DrawTileSelector(int size, int size_y = 0);
  void DrawGrid(float grid_step = 64.0f, int tile_id_offset = 8);
  void DrawOverlay();
  auto labels(int i) {
    if (i >= labels_.size()) {
      labels_.push_back(ImVector<std::string>());
    }
    return labels_[i];
  }
  auto mutable_labels(int i) {
    if (i >= labels_.size()) {
      int x = i;
      while (x >= labels_.size()) {
        labels_.push_back(ImVector<std::string>());
        x--;
      }
      labels_.push_back(ImVector<std::string>());
    }
    return &labels_[i];
  }

  auto set_current_labels(int i) { current_labels_ = i; }
  auto set_highlight_tile_id(int i) { highlight_tile_id = i; }

  auto mutable_selected_tiles() { return &selected_tiles_; }
  auto mutable_selected_points() { return &selected_points_; }
  auto selected_points() const { return selected_points_; }

  auto hover_mouse_pos() const { return mouse_pos_in_canvas_; }

  void set_rom(Rom* rom) { rom_ = rom; }
  Rom* rom() const { return rom_; }
  void SetGameData(zelda3::GameData* game_data);
  zelda3::GameData* game_data() const { return game_data_; }

  void AddImageAt(ImTextureID texture, ImVec2 local_top_left, ImVec2 size);
  void AddRectFilledAt(ImVec2 local_top_left, ImVec2 size, uint32_t color);
  void AddTextAt(ImVec2 local_pos, const std::string& text, uint32_t color);

 private:
  void DrawContextMenuItem(const gui::CanvasMenuItem& item);
  void SyncLegacyGeometryFromState();
  void EnsurePerformanceIntegration();

  // Helper to build CanvasRuntime from current state (for delegation to
  // stateless helpers)
  CanvasRuntime BuildCurrentRuntime() const {
    CanvasRuntime rt;
    rt.draw_list = draw_list_;
    rt.canvas_p0 = canvas_p0_;
    rt.canvas_sz = canvas_sz_;
    rt.scrolling = scrolling_;
    rt.mouse_pos_local = mouse_pos_in_canvas_;
    rt.hovered = is_hovered_;
    rt.grid_step = custom_step_;
    rt.scale = global_scale_;
    rt.content_size = config_.content_size;
    return rt;
  }

  // Modular configuration and state
  gfx::IRenderer* renderer_ = nullptr;
  CanvasConfig config_;
  CanvasSelection selection_;

  // Phase 4: Optional extensions (lazy-initialized on first use)
  // Contains: bpp_format_ui, bpp_conversion_dialog, bpp_comparison_tool,
  //           modals, palette_editor, automation_api
  std::unique_ptr<CanvasExtensions> extensions_;
  CanvasExtensions& EnsureExtensions();

  // Phase 1: Consolidated state (gradually replacing scattered members)
  CanvasState state_;

  // Core canvas state
  bool is_hovered_ = false;
  bool refresh_graphics_ = false;

  // Phase 4: Context menu system (declarative menu definition)
  CanvasMenuDefinition editor_menu_;
  bool context_menu_enabled_ = true;
  std::function<bool(const ImVec2&)> context_menu_open_callback_;

  // Phase 4: Persistent popup state for context menu actions (unified registry)
  PopupRegistry popup_registry_;

  // Legacy members (to be gradually replaced)
  int current_labels_ = 0;
  int highlight_tile_id = -1;
  uint16_t edit_palette_index_ = 0;
  uint64_t edit_palette_group_name_index_ = 0;
  uint64_t edit_palette_sub_index_ = 0;

  // Core canvas state
  Bitmap* bitmap_ = nullptr;
  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  ImDrawList* draw_list_ = nullptr;

  // Canvas geometry and interaction state
  ImVec2 scrolling_;
  ImVec2 canvas_sz_;
  ImVec2 canvas_p0_;
  ImVec2 canvas_p1_;
  ImVec2 drawn_tile_pos_;
  ImVec2 mouse_pos_in_canvas_;
  bool is_dragging_tile_ = false;
  ImVec2 start_drag_pos_ = ImVec2(0, 0);

  // Drawing and labeling
  // NOTE: points_ synchronized from interaction_handler_ for backward
  // compatibility
  ImVector<ImVec2> points_;
  ImVector<ImVector<std::string>> labels_;

  // Identification
  std::string canvas_id_ = "Canvas";
  std::string context_id_ = "CanvasContext";

  // Legacy compatibility (gradually being replaced by selection_)
  std::vector<ImVec2> selected_tiles_;
  ImVector<ImVec2> selected_points_;
  ImVec2 selected_tile_pos_ = ImVec2(-1, -1);
  bool select_rect_active_ = false;
  float custom_step_ = 32.0f;
  float global_scale_ = 1.0f;
  bool enable_grid_ = true;
  bool enable_hex_tile_labels_ = false;
  bool enable_custom_labels_ = false;
  bool enable_context_menu_ = true;
  bool custom_canvas_size_ = false;
  bool draggable_ = false;
  bool wheel_zoom_enabled_ = true;
  bool wheel_zoom_explicit_ = false;
  bool rect_drag_in_progress_ = false;
};

struct CanvasMenuAction {
  std::string id;
  std::string label;
  std::string shortcut;
  std::function<bool()> enabled;
  std::function<void()> on_click;
};

class CanvasMenuActionHost {
 public:
  void Clear() { items_.clear(); }
  void AddItem(CanvasMenuAction item) { items_.push_back(std::move(item)); }
  absl::Span<const CanvasMenuAction> items() const { return items_; }
  const std::string& popup_id() const { return popup_id_; }
  void set_popup_id(std::string id) { popup_id_ = std::move(id); }

 private:
  std::vector<CanvasMenuAction> items_;
  std::string popup_id_ = "CanvasMenuHost";
};

void RegisterDefaultCanvasMenu(CanvasMenuActionHost& host,
                               const CanvasRuntime& rt, CanvasConfig& cfg);
void RenderContextMenu(CanvasMenuActionHost& host, const CanvasRuntime& rt,
                       CanvasConfig& cfg);

/**
 * @class ScopedCanvas
 * @brief RAII wrapper for Canvas (ImGui-style)
 *
 * Automatically calls Begin() on construction and End() on destruction,
 * preventing forgotten End() calls and ensuring proper cleanup.
 *
 * Usage:
 * ```cpp
 * {
 *   gui::ScopedCanvas canvas("MyCanvas", ImVec2(512, 512));
 *   canvas->DrawBitmap(bitmap);
 *   if (canvas->DrawTilePainter(tile, 16)) {
 *     HandlePaint(canvas->drawn_tile_position());
 *   }
 * } // Automatic End() and cleanup
 * ```
 *
 * Or wrap existing canvas:
 * ```cpp
 * Canvas my_canvas("Editor");
 * {
 *   ScopedCanvas scoped(my_canvas);
 *   scoped->DrawBitmap(bitmap);
 * } // Automatic End()
 * ```
 */
class ScopedCanvas {
 public:
  /**
   * @brief Construct and begin a new canvas (legacy constructor without
   * renderer)
   */
  explicit ScopedCanvas(const std::string& id,
                        ImVec2 canvas_size = ImVec2(0, 0))
      : canvas_(new Canvas()), owned_(true), active_(true) {
    canvas_->Init(id, canvas_size);
    canvas_->Begin();
  }

  /**
   * @brief Construct and begin a new canvas (with optional renderer)
   */
  explicit ScopedCanvas(gfx::IRenderer* renderer, const std::string& id,
                        ImVec2 canvas_size = ImVec2(0, 0))
      : canvas_(new Canvas()), owned_(true), active_(true) {
    canvas_->SetRenderer(renderer);
    canvas_->Init(id, canvas_size);
    canvas_->Begin();
  }

  /**
   * @brief Wrap existing canvas with RAII
   */
  explicit ScopedCanvas(Canvas& canvas)
      : canvas_(&canvas), owned_(false), active_(true) {
    canvas_->Begin();
  }

  /**
   * @brief Destructor automatically calls End()
   */
  ~ScopedCanvas() {
    if (active_ && canvas_) {
      canvas_->End();
    }
    if (owned_) {
      delete canvas_;
    }
  }

  // No copy, move only
  ScopedCanvas(const ScopedCanvas&) = delete;
  ScopedCanvas& operator=(const ScopedCanvas&) = delete;

  ScopedCanvas(ScopedCanvas&& other) noexcept
      : canvas_(other.canvas_), owned_(other.owned_), active_(other.active_) {
    other.active_ = false;
    other.canvas_ = nullptr;
  }

  /**
   * @brief Arrow operator for clean syntax: scoped->DrawBitmap(...)
   */
  Canvas* operator->() { return canvas_; }
  const Canvas* operator->() const { return canvas_; }

  /**
   * @brief Dereference operator for direct access: (*scoped).DrawBitmap(...)
   */
  Canvas& operator*() { return *canvas_; }
  const Canvas& operator*() const { return *canvas_; }

  /**
   * @brief Get underlying canvas
   */
  Canvas* get() { return canvas_; }
  const Canvas* get() const { return canvas_; }

 private:
  Canvas* canvas_;
  bool owned_;
  bool active_;
};

/**
 * @class CanvasFrame
 * @brief Lightweight RAII guard for existing Canvas instances.
 *
 * Usage:
 * ```cpp
 * CanvasFrameOptions opts;
 * opts.grid_step = 32.0f;
 * gui::CanvasFrame frame(canvas, opts);
 * canvas.DrawBitmap(bitmap, 2, 2, 1.0f);
 * // Grid/overlay/persistent popups auto-render on destruction.
 * ```
 */
class CanvasFrame {
 public:
  CanvasFrame(Canvas& canvas,
              CanvasFrameOptions options = CanvasFrameOptions());
  ~CanvasFrame();

  CanvasFrame(const CanvasFrame&) = delete;
  CanvasFrame& operator=(const CanvasFrame&) = delete;

  CanvasFrame(CanvasFrame&& other) noexcept;
  CanvasFrame& operator=(CanvasFrame&& other) noexcept;

  Canvas* operator->() { return canvas_; }
  const Canvas* operator->() const { return canvas_; }

 private:
  Canvas* canvas_;
  CanvasFrameOptions options_;
  bool active_;
};

}  // namespace gui
}  // namespace yaze

#endif
