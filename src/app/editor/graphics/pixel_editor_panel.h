#ifndef YAZE_APP_EDITOR_GRAPHICS_PIXEL_EDITOR_PANEL_H
#define YAZE_APP_EDITOR_GRAPHICS_PIXEL_EDITOR_PANEL_H

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/annotation/annotation_canvas_tool.h"
#include "app/editor/core/undo_manager.h"
#include "app/editor/graphics/focused_tile_edit.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_scratch_asset.h"
#include "app/editor/graphics/palette_reorder_control.h"
#include "app/editor/graphics/pixel_clipboard.h"
#include "app/editor/graphics/pixel_editor_ux_helpers.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/icons.h"
#include "core/palette_catalog.h"
#include "core/sheet_associations.h"
#include "rom/rom.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze::gui {
struct CatalogArtDragPayload;
struct GfxSubsetDragPayload;
}  // namespace yaze::gui

namespace yaze {
namespace editor {

class GraphicsScratchView;
struct CatalogAssetPreview;
struct ImportedSheetImage;

/// Transforms a pixel selection/stamp in place: optional horizontal and
/// vertical flips followed by `rotate_90_cw_steps` 90-degree clockwise
/// rotations. Odd rotation steps swap `width` and `height`.
void TransformPixelSelection(PixelSelection& stamp, bool flip_h, bool flip_v,
                             int rotate_90_cw_steps);

/// Remaps any non-zero pixel index >= `target_max_colors` inside `drop` to the
/// closest opaque index in `1..target_max_colors-1` using weighted RGB555
/// distance between `src_palette` and `dst_palette`, falling back to
/// `1 + (idx % (target_max_colors - 1))` when palettes are empty or missing.
/// Returns the number of remapped pixels.
int RemapSubsetDropToTargetPalette(gui::GfxSubsetDragPayload& drop,
                                   int target_max_colors,
                                   const gfx::SnesPalette& src_palette,
                                   const gfx::SnesPalette& dst_palette);

/// Tracks pixel hover dwell so inspector tooltips wait for deliberate hover
/// intent (~250ms on the same pixel) instead of flickering during cursor
/// sweeps.
struct PixelHoverIntentTracker {
  static constexpr double kDefaultDwellSeconds = 0.25;

  int hovered_x = -1;
  int hovered_y = -1;
  double dwell_start_time = -1.0;
  double dwell_seconds = kDefaultDwellSeconds;
  bool active = false;

  void Reset() {
    hovered_x = -1;
    hovered_y = -1;
    dwell_start_time = -1.0;
    active = false;
  }

  bool Update(bool cursor_in_canvas, int x, int y, double now_seconds,
              bool bypass_dwell = false) {
    if (!cursor_in_canvas || x < 0 || y < 0) {
      Reset();
      return false;
    }
    if (bypass_dwell) {
      hovered_x = x;
      hovered_y = y;
      dwell_start_time = now_seconds;
      active = true;
      return true;
    }
    if (x != hovered_x || y != hovered_y || dwell_start_time < 0.0) {
      hovered_x = x;
      hovered_y = y;
      dwell_start_time = now_seconds;
      active = false;
      return false;
    }
    active = (now_seconds - dwell_start_time) >= dwell_seconds;
    return active;
  }
};

/**
 * @brief Main pixel editing panel for graphics sheets
 *
 * Provides a full-featured pixel editor with tools for drawing,
 * selecting, and manipulating graphics data.
 */
class PixelEditorPanel : public WindowContent {
 public:
  explicit PixelEditorPanel(GraphicsEditorState* state, Rom* rom,
                            UndoManager* undo_manager = nullptr)
      : state_(state), rom_(rom), undo_manager_(undo_manager) {
    canvas_.SetWheelZoomEnabled(false);
  }
  ~PixelEditorPanel() override;

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "graphics.pixel_editor"; }
  std::string GetDisplayName() const override { return "Pixel Editor"; }
  std::string GetIcon() const override { return ICON_MD_BRUSH; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  int GetPriority() const override { return 20; }

  // ==========================================================================
  // WindowContent Lifecycle
  // ==========================================================================

  /**
   * @brief Initialize the panel
   */
  void Initialize();

  void SetRom(Rom* rom);
  void UseImportedDonor(const ImportedSheetImage& image);
  // The Graphics owner supplies its existing Usage Preview; no second renderer.
  void SetSourcePreviewCallback(std::function<void()> draw) {
    draw_source_preview_ = std::move(draw);
  }
  void ShowSourcePreview() { show_source_preview_ = true; }
  // Focused mode draws the map/source context with this callback; the Graphics
  // owner binds it to the same Usage Preview, forced live. Falls back to the
  // regular source preview callback when unset.
  void SetFocusedSourcePreviewCallback(std::function<void()> draw) {
    focused_source_preview_ = std::move(draw);
  }
  // Where that preview drew its image this frame, for hover/click navigation.
  void SetFocusedSourceSurfaceCallback(
      std::function<focused_tile::ImageRect()> surface) {
    focused_source_surface_ = std::move(surface);
  }
  // Focused navigation (map / Tile16 / quadrant). The request is queued and
  // applied at the top of the next focused draw, never mid-stroke. Returns
  // false when the source offers no navigation or a stroke is active.
  bool QueueFocusedNavigation(const GraphicsNavRequest& request);
  const std::string& focused_navigation_status() const { return nav_status_; }
  // Visibility belongs to the workspace manager, including saved layouts.
  void SetSheetBrowserCallbacks(std::function<bool()> visible,
                                std::function<void(bool)> set_visible) {
    sheet_browser_visible_ = std::move(visible);
    set_sheet_browser_visible_ = std::move(set_visible);
  }
  using PanelToggle = std::function<void(const char* id)>;
  using PanelVisible = std::function<bool(const char* id)>;
  void SetWorkbenchPanelCallbacks(PanelVisible visible, PanelToggle toggle) {
    panel_visible_ = std::move(visible);
    toggle_panel_ = std::move(toggle);
  }
  // Enables full 2/3/4bpp editing of Scratch and Custom Manifest assets in
  // the main Pixel Editor canvas, sharing UndoManager and Repo Sync controls.
  void SetScratchView(GraphicsScratchView* scratch_view) {
    scratch_view_ = scratch_view;
  }
  using CustomPageStepper = std::function<absl::Status(
      const std::string& asset_id, size_t page_index)>;
  using CustomPageQuickPickerDrawer = std::function<bool(
      const std::string& asset_id, size_t current_page_index)>;
  void SetCustomPageNavigationCallbacks(
      CustomPageStepper stepper, CustomPageQuickPickerDrawer quick_picker) {
    custom_page_stepper_ = std::move(stepper);
    custom_page_quick_picker_ = std::move(quick_picker);
  }
  using InventoryGetter =
      std::function<const std::optional<zelda3::GfxSheetInventory>&()>;
  void SetInventoryGetter(InventoryGetter getter) {
    inventory_getter_ = std::move(getter);
  }
  void SetPreviewAssembledCallback(std::function<void()> callback) {
    preview_assembled_cb_ = std::move(callback);
  }
  void PopOutActiveCanvas();
  void ClosePoppedOutCanvas(uint16_t sheet_id);
  void ClosePoppedOutScratchCanvas(uint64_t asset_id);
  bool IsActiveCanvasPoppedOut() const;
  size_t popped_out_count() const {
    return popped_out_sheets_.size() + popped_out_scratch_assets_.size();
  }
  void OpenNewGraphicModal() { open_new_graphic_modal_ = true; }
  bool show_hover_details() const { return show_pixel_tooltip_; }
  void set_show_hover_details(bool show) {
    show_pixel_tooltip_ = show;
    if (!show) {
      pixel_hover_intent_.Reset();
    }
    if (state_) {
      state_->show_pixel_info_tooltip = show;
    }
  }
  double hover_intent_dwell_seconds() const {
    return pixel_hover_intent_.dwell_seconds;
  }
  void set_hover_intent_dwell_seconds(double seconds) {
    pixel_hover_intent_.dwell_seconds = seconds > 0.0 ? seconds : 0.0;
  }
  bool auto_remap_out_of_depth() const { return auto_remap_out_of_depth_; }
  void set_auto_remap_out_of_depth(bool enable) {
    auto_remap_out_of_depth_ = enable;
  }
  float zoom_level() const {
    return state_ ? state_->zoom_level : GraphicsEditorState::kInitialSheetZoom;
  }
  void set_zoom_level(float zoom);
  void RequestActiveFit();
  bool IsAtFitZoom() const;
  bool live_preview_enabled() const { return live_preview_enabled_; }
  void set_live_preview_enabled(bool enabled);
  void SetLivePreviewChangedCallback(std::function<void(bool)> callback) {
    on_live_preview_changed_ = std::move(callback);
  }
  void SetSaveCallback(std::function<absl::Status()> callback) {
    save_callback_ = std::move(callback);
  }
  void SetPaletteCatalogProvider(
      std::function<const core::PaletteCatalog*()> provider) {
    palette_catalog_provider_ = std::move(provider);
  }
  void SetSheetAssociationsProvider(
      std::function<const core::SheetAssociations*()> provider) {
    sheet_associations_provider_ = std::move(provider);
  }
  // Compact canvas + tools for EmbeddedTool hosts (no sheet tabs / source split).
  void DrawEmbeddedSurface();
  void DrawTabletSurface();
  gfx::SnesPalette TabletColors() const { return DisplayPalette(); }
  bool CanPickTabletColor(int index) const {
    return IsColorAllowed(index) &&
           index < static_cast<int>(DisplayPalette().size());
  }
  std::string TabletSourceLabel() const;

  // Active target transforms (selection, floating paste, or active 8x8 tile).
  void TransformFlipHorizontal();
  void TransformFlipVertical();
  void TransformRotate90CW();
  void TransformNudge(int dx, int dy);

  /**
   * @brief Draw the pixel editor UI (WindowContent interface)
   */
  void Draw(bool* p_open) override;

  /**
   * @brief Legacy Update method for backward compatibility
   * @return Status of the render operation
   */
  absl::Status Update();

  // System clipboard (PNG); Cut/Copy/Paste shortcuts route here through
  // GraphicsEditor. Copy takes the selection, or the whole sheet.
  void CopyToSystemClipboard();
  void CutToSystemClipboard();
  void PasteFromSystemClipboard();
  void ClearSelectedPixels();
  void SelectAllCanvas();
  void SwapForegroundSecondaryColor();
  void SetReviewPastedImage(
      std::function<void(const std::vector<uint8_t>&, int)> callback) {
    review_pasted_image_ = std::move(callback);
  }

  bool HasActiveStroke() const;
  // Explicit navigation commits the current gesture before its target changes.
  void FinishGesture();
  // A hidden panel may miss the release frame; button-up still finishes it.
  void FinishReleasedGesture();

  // Focused source-tile edit mode. When the Graphics editor was opened from a
  // source (Tile16 quadrant, dungeon object, ...) the panel shows the one
  // source 8x8 tile large plus the live assembled preview instead of the full
  // sheet. Pixels still go through the normal stroke into the live sheet store
  // and the shared undo history; this is a view and input mapping only.
  bool FocusedTileEditActive() const;
  std::optional<focused_tile::TileRect> FocusedTileRect() const;
  // Writes `current_color_index` at a tile-local pixel through the real stroke.
  // The stroke stays open until FinishGesture(). False outside the tile.
  bool FocusedPaintLocalPixel(int local_x, int local_y);
  // Zero-setup entry used by GraphicsEditor::OpenInContext. Idempotent.
  void EnterFocusedTileEdit();
  void RequestFullSheet();
  void RequestFocusedTile();
  bool full_sheet_requested() const { return full_sheet_requested_; }
  void SetHistoryCallbacks(std::function<absl::Status()> undo,
                           std::function<absl::Status()> redo) {
    undo_ = std::move(undo);
    redo_ = std::move(redo);
  }
  void SetPaletteReorderCallback(PaletteReorderControl::Apply apply) {
    apply_palette_reorder_ = std::move(apply);
  }
  // The project whose annotations.json holds the marks drawn on sheets.
  void SetProjectProvider(std::function<const project::YazeProject*()> get) {
    project_provider_ = std::move(get);
  }
  // Annotate tool of the sheet canvas. Marks are stored in sheet pixels and
  // never change sheet data.
  AnnotationCanvasTool& annotation_tool() { return annotation_tool_; }
  const AnnotationCanvasTool& annotation_tool() const {
    return annotation_tool_;
  }

 private:
  std::function<absl::Status()> undo_;
  std::function<absl::Status()> redo_;
  std::string history_error_;
  PixelTool gesture_tool_ = PixelTool::kPencil;
  PaletteReorderControl palette_reorder_;
  PaletteReorderControl::Apply apply_palette_reorder_;
  void DrawSourceContext();
  // Focused source-tile layout (see FocusedTileEditActive()).
  void DrawFocusedTileEdit();
  void DrawFocusedToolStrip();
  void DrawFocusedHeader();
  void DrawFocusedAssembled(float max_w, float max_h);
  void HandleFocusedShortcuts();
  // Focused navigation internals.
  void ApplyPendingNavigation();
  void DrawFocusedNavigation();
  void DrawFocusedPalette();
  bool CanNavigateNow() const;
  // While `hovered`, the wheel steps `kind` and is consumed (no bleed into
  // scrolling or other panels). Modifier wheel (zoom) is left alone.
  void HandleNavigationWheel(GraphicsNavRequest::Kind kind,
                             focused_tile::WheelStepper& stepper, bool hovered);
  void HandleMapNavigation();
  uint8_t FocusedReadPixel(uint16_t sheet, int x, int y) const;
  void DrawFocusedTileCanvas(float cell);
  void HandleFocusedTileInput(const focused_tile::TileRect& rect,
                              const ImVec2& origin, float cell);
  void ApplyFocusedTool(const focused_tile::TileRect& rect, int local_x,
                        int local_y, bool first_point);
  bool FocusedFill(const focused_tile::TileRect& rect, int local_x,
                   int local_y);
  bool FocusedEntryNeeded() const;
  bool EffectiveLivePreview() const {
    return live_preview_enabled_ || FocusedTileEditActive();
  }
  void DrawActiveContextBar();
  void DrawPrimaryToolStrip();
  void DrawQuickPaletteSelector();
  void DrawZoomCluster();
  void DrawDonorControls();
  void DrawDonorDrawer();
  void DrawDonorPicker();
  void DrawAdvancedToolsPopup();
  void DrawPixelDiagnosticsSection();
  void DrawPngBinTransferSection();
  void StepZoom(int direction);
  void ApplyCenteredZoom(float new_zoom, ImVec2 anchor_screen,
                         bool anchor_in_canvas);
  const core::PaletteCatalog* ResolvePaletteCatalog() const;
  const core::SheetAssociations* ResolveSheetAssociations() const;
  void AcceptDonorStamp();
  void AcceptCanvasExternalDrops();
  bool AcceptExternalDropPayloads();
  void ApplyCatalogArtDropAtCursor(const CatalogAssetPreview& asset,
                                   const gui::CatalogArtDragPayload& drop);
  absl::Status StampIndexedRectangle(const PixelSelection& stamp, int x, int y,
                                     bool skip_zero,
                                     const std::string& description = {});
  absl::Status ApplyGfxSubsetDropAt(const gui::GfxSubsetDragPayload& drop,
                                    int x, int y);
  void ApplyGfxSubsetDropAtCursor(const gui::GfxSubsetDragPayload& drop);
  bool CaptureSelectionSubsetPayload(int source_sheet_id, int bpp,
                                     gui::GfxSubsetDragPayload* out) const;
  void DrawPopoutSubsetControls(int source_sheet_id, int bpp,
                                const char* id_suffix);
  gfx::SnesPalette SourcePaletteForDonor() const;
  gfx::SnesPalette SubsetSourcePalette(int source_sheet_id) const;
  bool ApplyPopoutTarget(const std::string& popout_key);
  void PaintDonorStamp(int x, int y);
  absl::Status CaptureDonorStamp();
  absl::Status CheckStampPlacement(const PixelSelection& stamp, int x, int y,
                                   bool skip_zero) const;
  struct DonorSheet {
    int sheet = -1;
    std::optional<uint64_t> scratch;
    int x0 = 0, y0 = 0, x1 = 7, y1 = 7;
    bool tile_grid = true;
    bool skip_zero = true;
    bool use_dest_palette = true;
    bool flip_h = false;
    bool flip_v = false;
    int rotate_90_cw = 0;
    bool open = false;
    bool use_image = false;
    std::shared_ptr<const ImportedSheetImage> image;
    PixelSelection stamp;
    std::string feedback;
  } donor_;
  void DrawInspectorPopupContent();
  void DrawLeftToolbox();
  void DrawIndexSwapBody();
  void DrawSwapColorsPopup();
  void DrawCanvasContextMenu();
  void DrawSymmetryPopup();
  void DrawTransformPopup();
  void DrawPoppedOutCanvases();
  float ActiveZoom() const;
  void SetActiveZoom(float zoom);
  gui::Canvas& ActiveCanvas() {
    return active_canvas_ ? *active_canvas_ : canvas_;
  }
  const gui::Canvas& ActiveCanvas() const {
    return active_canvas_ ? *active_canvas_ : canvas_;
  }
  // A palette-only display copy. Pixel tools still write the session store.
  gfx::Bitmap& DisplaySheet();
  gfx::SnesPalette DisplayPalette() const;
  gfx::Bitmap context_sheet_;
  gfx::Bitmap scratch_display_bitmap_;
  uint64_t scratch_display_id_ = 0;
  uint64_t scratch_display_revision_ = 0;
  bool fit_canvas_requested_ = false;
  bool fit_to_pane_ = false;
  bool show_source_preview_ = true;
  bool show_pixel_tooltip_ = false;
  bool ShouldShowHoverDetails() const;
  float last_footer_height_ = 0.0f;
  float last_footer_frame_height_ = 0.0f;
  float last_footer_avail_w_ = 0.0f;
  std::function<void()> draw_source_preview_;
  std::function<void()> preview_assembled_cb_;
  std::function<bool()> sheet_browser_visible_;
  std::function<void(bool)> set_sheet_browser_visible_;
  PanelVisible panel_visible_;
  PanelToggle toggle_panel_;
  GraphicsScratchView* scratch_view_ = nullptr;
  CustomPageStepper custom_page_stepper_;
  CustomPageQuickPickerDrawer custom_page_quick_picker_;
  InventoryGetter inventory_getter_;
  bool open_new_graphic_modal_ = false;
  std::string new_graphic_name_ = "New custom sheet";
  int new_graphic_bpp_ = 4;
  int new_graphic_palette_preset_ = 0;
  std::string new_graphic_status_;
  bool new_graphic_status_is_error_ = false;
  std::string scratch_action_status_;
  bool scratch_action_is_error_ = false;
  void DrawWorkbenchToggles();
  void DrawNewGraphicModal();
  void DrawScratchContextBar();
  void DrawReplacePageButton(uint64_t id);
  void DrawSymmetryGuide(int sheet_w, int sheet_h);
  void HandleCanvasShortcuts(bool skip_zoom_step_hotkeys = false);
  bool IsEditingScratch() const;
  GraphicsScratchAsset* ActiveScratchAsset();
  const GraphicsScratchAsset* ActiveScratchAsset() const;
  int ActiveCanvasWidth() const;
  int ActiveCanvasHeight() const;
  int ActiveMaxColors() const;
  bool IsColorAllowed(int index) const;
  uint8_t ReadActivePixel(int x, int y) const;
  bool WriteActivePixel(int x, int y, uint8_t color);
  bool WriteSymmetryPixel(int x, int y, uint8_t color);
  void ComputeSymmetryBounds(int x, int y, int* min_x, int* min_y, int* max_x,
                             int* max_y) const;
  std::array<uint16_t, 16> BuildPresetPalette(int preset_index, int bpp) const;
  void DrawActiveCanvasSurface(gfx::Bitmap& sheet);
  /**
   * @brief Draw the toolbar with tool selection
   */
  void DrawToolbar();

  /**
   * @brief Draw zoom and view controls
   */
  void DrawViewControls();

  /**
   * @brief Draw the main editing canvas
   */
  void DrawCanvas();

  /**
   * @brief Draw the color palette picker
   */
  void DrawColorPicker();

  void DrawIndexSwapControls();
  int swap_from_id_ = 1;
  int swap_to_id_ = 2;
  int swap_scope_ = 0;
  std::string index_swap_status_;

  /**
   * @brief Draw the status bar with cursor position
   */
  void DrawStatusBar();

  /**
   * @brief Draw the mini navigation map
   */
  void DrawMiniMap();

  /**
   * @brief Handle canvas mouse input for current tool
   */
  void HandleCanvasInput();

  /**
   * @brief Apply pencil tool at position
   */
  void ApplyPencil(int x, int y);

  /**
   * @brief Apply brush tool at position
   */
  void ApplyBrush(int x, int y);

  /**
   * @brief Apply eraser tool at position
   */
  void ApplyEraser(int x, int y);

  /**
   * @brief Apply flood fill starting at position
   */
  void ApplyFill(int x, int y);

  /**
   * @brief Apply eyedropper tool at position
   */
  void ApplyEyedropper(int x, int y);

  /**
   * @brief Draw line from start to end
   */
  void DrawLine(int x1, int y1, int x2, int y2);

  /**
   * @brief Draw rectangle from start to end
   */
  void DrawRectangle(int x1, int y1, int x2, int y2, bool filled);

  /**
   * @brief Start a new selection
   */
  void BeginSelection(int x, int y);

  /**
   * @brief Update selection during drag
   */
  void UpdateSelection(int x, int y);

  /**
   * @brief Finalize the selection
   */
  void EndSelection();

  /**
   * @brief Copy selection to clipboard
   */
  void CopySelection();

  /**
   * @brief Paste clipboard at position
   */
  void PasteSelection(int x, int y);

  /**
   * @brief Flip selection horizontally
   */
  void FlipSelectionHorizontal();

  /**
   * @brief Flip selection vertically
   */
  void FlipSelectionVertical();

  /**
   * @brief Starts a stroke on the current sheet. Pixel writes go to the
   *        session's GraphicsSheetStore until EndStroke().
   */
  void BeginStroke();

  /**
   * @brief Ends the stroke: the sheet's store revision changes once and one
   *        GraphicsPixelEditAction (the changed pixels) is pushed for undo.
   */
  void EndStroke();

  /**
   * @brief Aborts an in-progress stroke/shape/selection gesture and restores
   *        the pre-stroke pixels cleanly without polluting Undo.
   */
  void CancelActiveStroke();

  /// Executes an Undo or Redo step and triggers the dirty-bounds change-ping.
  void ExecuteHistoryStep(bool is_redo);

  /// Tracks undo/redo depth transitions for keyboard-triggered Undo/Redo pings.
  void SyncHistoryPingObserver(const gfx::Bitmap& sheet);

  /// The stroke's edit on the current sheet (starting one if needed), or
  /// null when the sheet cannot be edited: graphics are not loaded, or the
  /// Arena shows another open ROM's sheets.
  zelda3::GraphicsSheetStore::Edit* StrokeEdit();

  /// After pixel writes: refresh the Arena copy and mark the sheet modified.
  void ShowStrokeChanges(bool changed);

  /**
   * @brief Convert screen coordinates to pixel coordinates
   */
  ImVec2 ScreenToPixel(ImVec2 screen_pos);

  /**
   * @brief Convert pixel coordinates to screen coordinates
   */
  ImVec2 PixelToScreen(int x, int y);

  // ==========================================================================
  // Overlay Drawing
  // ==========================================================================

  /**
   * @brief Draw checkerboard pattern for transparent pixels
   */
  void DrawTransparencyGrid(float canvas_width, float canvas_height);

  /**
   * @brief Draw crosshair at cursor position
   */
  void DrawCursorCrosshair();

  /**
   * @brief Draw brush size preview circle
   */
  void DrawBrushPreview();

  /**
   * @brief Draw tooltip with pixel information
   */
  void DrawPixelInfoTooltip(const gfx::Bitmap& sheet);

  /**
   * @brief Draw a transient highlight for a target tile
   */
  void DrawTileHighlight(const gfx::Bitmap& sheet);

  // Points the Annotate tool at the current sheet.
  void SyncAnnotationTarget();
  // Draws the tool's controls on their own toolbar row.
  void DrawAnnotationControls();
  // Draws the marks over the sheet. Returns true while the Annotate tool has
  // the pointer, which means no pixel tool may run this frame.
  bool DrawAnnotationLayer(float canvas_width, float canvas_height,
                           bool canvas_hovered);

  friend class PixelEditorPanelTestPeer;
  friend class PaletteStripTestPeer;
  friend class DonorStampTestPeer;
  friend class AuthoringSaveWorkflowTestPeer;
  friend class GfxSubsetDropTestPeer;

  GraphicsEditorState* state_;
  Rom* rom_;
  UndoManager* undo_manager_ = nullptr;
  gui::Canvas canvas_{"PixelEditorCanvas", ImVec2(128, 32),
                      gui::CanvasGridSize::k8x8};
  gui::Canvas* active_canvas_ = &canvas_;
  struct PopoutViewState {
    float zoom = GraphicsEditorState::kInitialSheetZoom;
    bool fit_requested = false;
    bool subset_flip_h = false;
    bool subset_flip_v = false;
    int subset_rotate_90_cw = 0;
  };
  struct ScratchDisplayBitmap {
    gfx::Bitmap bitmap;
    uint64_t revision = 0;
  };
  std::vector<uint16_t> popped_out_sheets_;
  std::vector<uint64_t> popped_out_scratch_assets_;
  std::map<std::string, std::unique_ptr<gui::Canvas>> popout_canvases_;
  std::map<std::string, PopoutViewState> popout_view_states_;
  std::map<uint64_t, ScratchDisplayBitmap> popout_scratch_bitmaps_;
  PopoutViewState fallback_popout_view_state_;
  std::string active_stroke_popout_key_;
  std::string rendering_popout_key_;
  std::string focus_popout_key_;
  bool auto_remap_out_of_depth_ = false;
  gfx::SnesPalette last_subset_source_palette_;
  bool request_swap_colors_popup_ = false;
  AnnotationCanvasTool annotation_tool_;
  std::function<const project::YazeProject*()> project_provider_;

  // The stroke in progress (mouse-down to mouse-up, or one paste or cut).
  std::optional<zelda3::GraphicsSheetStore::Edit> stroke_;
  std::string pending_stroke_description_;
  bool stroke_sheet_was_modified_ = false;
  std::optional<uint64_t> scratch_cancel_asset_id_;
  std::vector<uint8_t> scratch_cancel_snapshot_;
  PixelChangePingState change_ping_;
  PixelHistoryPingObserver history_ping_observer_;

  // Mouse tracking for tools
  bool is_drawing_ = false;
  bool full_sheet_requested_ = false;
  size_t focused_entry_target_ = 0;
  std::function<void()> focused_source_preview_;
  std::function<focused_tile::ImageRect()> focused_source_surface_;
  std::optional<GraphicsNavRequest> pending_nav_;
  std::string nav_status_;
  focused_tile::WheelStepper map_wheel_;
  focused_tile::WheelStepper tile16_wheel_;
  focused_tile::WheelStepper quadrant_wheel_;
  focused_tile::WheelStepper palette_wheel_;
  uint64_t focused_entry_revision_ = 0;
  bool focused_entry_seen_ = false;
  int focused_last_x_ = -1;
  int focused_last_y_ = -1;
  ImVec2 last_mouse_pixel_ = {-1, -1};
  ImVec2 tool_start_pixel_ = {-1, -1};

  // Line/rectangle preview
  bool show_tool_preview_ = false;
  ImVec2 preview_end_ = {0, 0};

  // Current cursor position in pixel coords
  int cursor_x_ = 0;
  int cursor_y_ = 0;
  bool cursor_in_canvas_ = false;
  PixelHoverIntentTracker pixel_hover_intent_;

  // System clipboard (PNG). Copy takes the selection, or the whole sheet
  // when nothing is selected. Paste maps the image onto the sheet's colors
  // and floats it as the selection until committed (Enter, or a click
  // outside it) or cancelled (Esc); a commit is one undo step.
  void HandleFloatingPasteKeys();
  void DrawClipboardControls();
  void DrawFloatingPaste();
  bool HandleFloatingPasteInput();  // true while the float takes the mouse
  void CommitFloatingPaste();
  void CancelFloatingPaste();
  void ClampFloatingPaste();
  SheetColors CurrentSheetColors() const;
  std::function<void(const std::vector<uint8_t>&, int)> review_pasted_image_;
  std::string clipboard_status_;
  bool clipboard_status_is_error_ = false;
  bool paste_skip_color0_ = false;
  bool dragging_paste_ = false;
  int paste_drag_dx_ = 0;
  int paste_drag_dy_ = 0;

  // Live preview + save + optional project metadata providers/cache.
  bool live_preview_enabled_ = true;
  std::function<void(bool)> on_live_preview_changed_;
  std::function<absl::Status()> save_callback_;
  std::function<const core::PaletteCatalog*()> palette_catalog_provider_;
  std::function<const core::SheetAssociations*()> sheet_associations_provider_;
  mutable std::string cached_metadata_project_path_;
  mutable std::string cached_palette_catalog_file_;
  mutable std::string cached_sheet_associations_file_;
  mutable std::optional<core::PaletteCatalog> cached_palette_catalog_;
  mutable std::optional<core::SheetAssociations> cached_sheet_associations_;

  // Centered zoom tracking for main canvas.
  float last_seen_state_zoom_ = GraphicsEditorState::kInitialSheetZoom;
  float last_rendered_zoom_ = GraphicsEditorState::kInitialSheetZoom;
  uint16_t last_rendered_sheet_ = 0xFFFF;
  std::optional<uint64_t> last_rendered_scratch_id_;
  ImVec2 last_canvas_inner_min_{0.0f, 0.0f};
  ImVec2 last_canvas_inner_size_{0.0f, 0.0f};
  ImVec2 last_canvas_origin_{0.0f, 0.0f};
  bool last_canvas_geometry_valid_ = false;
  std::optional<ImVec2> pending_canvas_scroll_;

  std::string advanced_tools_status_;
  bool advanced_tools_status_is_error_ = false;

  // Canvas panning (Hand tool, or the middle mouse button with any tool).
  bool HandlePanInput();
  void DrawPaletteRowPicker();
  void DrawPixelGrids(float canvas_width, float canvas_height);
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_GRAPHICS_PIXEL_EDITOR_PANEL_H
