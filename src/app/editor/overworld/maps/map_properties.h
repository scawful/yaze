#ifndef YAZE_APP_EDITOR_OVERWORLD_MAP_PROPERTIES_H
#define YAZE_APP_EDITOR_OVERWORLD_MAP_PROPERTIES_H

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/overworld/canvas/overworld_context_target.h"
#include "app/editor/overworld/maps/overworld_property_edit.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/gui/canvas/canvas.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"

// Forward declaration
namespace yaze {
namespace project {
struct YazeProject;
}
namespace editor {
class OverworldEditor;
struct SharedClipboard;
}  // namespace editor
}  // namespace yaze

namespace yaze {
namespace editor {

class MapPropertiesSystem {
 public:
  // Callback types for refresh operations
  using RefreshMapCallback = std::function<void(int)>;
  using RefreshMapPaletteCallback = std::function<absl::Status(int)>;
  using RefreshCallback = std::function<void()>;
  using RefreshPaletteCallback = std::function<absl::Status()>;
  using ForceRefreshGraphicsCallback = std::function<void(int)>;
  using VisualEditCallback = std::function<void(int, OverworldPropertyField)>;
  using PropertyEditCallback =
      std::function<absl::Status(const OverworldPropertyEdit&)>;
  using PropertyEditBatchCallback = std::function<absl::Status(
      const std::vector<OverworldPropertyEdit>&, const std::string&)>;
  using ResourceLabelEditCallback =
      std::function<absl::Status(const std::string&, int, const std::string&)>;

  explicit MapPropertiesSystem(
      zelda3::Overworld* overworld, Rom* rom,
      std::array<gfx::Bitmap, zelda3::kExpandedMapCount>* maps_bmp = nullptr,
      gui::Canvas* canvas = nullptr, int* game_state = nullptr)
      : overworld_(overworld),
        rom_(rom),
        maps_bmp_(maps_bmp),
        canvas_(canvas),
        game_state_(game_state) {}

  // Set callbacks for refresh operations
  void SetRefreshCallbacks(
      RefreshMapCallback refresh_map_properties,
      RefreshCallback refresh_overworld_map,
      RefreshMapPaletteCallback refresh_map_palette,
      RefreshPaletteCallback refresh_tile16_blockset = nullptr,
      ForceRefreshGraphicsCallback force_refresh_graphics = nullptr) {
    refresh_map_properties_ = std::move(refresh_map_properties);
    refresh_overworld_map_ = std::move(refresh_overworld_map);
    refresh_map_palette_ = std::move(refresh_map_palette);
    refresh_tile16_blockset_ = std::move(refresh_tile16_blockset);
    force_refresh_graphics_ = std::move(force_refresh_graphics);
  }

  // Rebuilds the whole area (or every area sharing a table) after a palette
  // or graphics edit, including texture upload. When unset, edits fall back
  // to RefreshOverworldMap.
  void SetHistoryCallback(std::function<void(int)> callback) {
    history_callback_ = std::move(callback);
  }
  void SetVisualEditCallback(VisualEditCallback callback) {
    refresh_visual_edit_ = std::move(callback);
  }

  // Set callbacks for entity operations
  void SetEntityCallbacks(
      std::function<void(const std::string&, const OverworldContextTarget&)>
          insert_callback) {
    entity_insert_callback_ = std::move(insert_callback);
  }

  // Set callback for tile16 editing from context menu
  void SetTile16EditCallback(
      std::function<void(const OverworldContextTarget&)> callback) {
    edit_tile16_callback_ = std::move(callback);
  }

  void SetTile16SampleCallback(
      std::function<bool(const OverworldContextTarget&)> callback) {
    sample_tile16_callback_ = std::move(callback);
  }

  void SetTile16GraphicsCallback(
      std::function<void(const OverworldContextTarget&)> callback) {
    edit_graphics_callback_ = std::move(callback);
  }
  void SetTile16GraphicsLiveCallback(
      std::function<void(const OverworldContextTarget&)> callback) {
    edit_graphics_live_callback_ = std::move(callback);
  }
  void SetAreaPaletteEditCallback(
      std::function<void(const OverworldContextTarget&)> callback) {
    edit_area_palette_callback_ = std::move(callback);
  }
  void SetSelectionPresetCallbacks(std::function<bool()> has_selection_brush,
                                   std::function<void()> save_as_preset) {
    has_selection_brush_ = std::move(has_selection_brush);
    save_selection_preset_callback_ = std::move(save_as_preset);
  }

  void SetMapSelectionCallback(std::function<void(int, bool)> callback) {
    map_selection_callback_ = std::move(callback);
  }

  /// Opens (and focuses) the Map Properties window for the selected map.
  void SetOpenMapPropertiesCallback(std::function<void()> callback) {
    open_map_properties_callback_ = std::move(callback);
  }

  void SetContextNavigationCallbacks(
      std::function<void()> reset_view, std::function<void()> zoom_in,
      std::function<void()> zoom_out, std::function<void()> zoom_fit = nullptr,
      std::function<void()> center_map = nullptr) {
    reset_view_callback_ = std::move(reset_view);
    zoom_in_callback_ = std::move(zoom_in);
    zoom_out_callback_ = std::move(zoom_out);
    zoom_fit_callback_ = std::move(zoom_fit);
    center_map_callback_ = std::move(center_map);
  }

  /// Maps a ShortcutManager name to its display string ("Cmd+L") so menu
  /// items show the live binding.
  void SetShortcutHintProvider(
      std::function<std::string(const char*)> provider) {
    shortcut_hint_ = std::move(provider);
  }

  /// A View-menu toggle that mirrors a toolbar toggle.
  struct ContextViewToggle {
    std::function<bool()> is_on;
    std::function<void()> toggle;
  };
  void SetContextViewToggles(ContextViewToggle grid, ContextViewToggle entities,
                             ContextViewToggle overlay_preview) {
    grid_toggle_ = std::move(grid);
    entities_toggle_ = std::move(entities);
    overlay_toggle_ = std::move(overlay_preview);
  }
  void SetSubscreenViewToggles(ContextViewToggle bg_subscreen,
                               ContextViewToggle fg_subscreen) {
    bg_subscreen_toggle_ = std::move(bg_subscreen);
    fg_subscreen_toggle_ = std::move(fg_subscreen);
  }
  struct PerScreenSubscreenControls {
    std::function<bool(int)> bg_is_on;
    std::function<void(int, bool)> set_bg;
    std::function<bool(int)> fg_is_on;
    std::function<void(int, bool)> set_fg;
  };
  void SetPerScreenSubscreenControls(PerScreenSubscreenControls controls) {
    per_screen_subscreen_ = std::move(controls);
  }
  void SetEventOverlayControls(
      ContextViewToggle preview_toggle, ContextViewToggle edit_toggle,
      std::function<bool(const OverworldContextTarget&)> has_tile_at,
      std::function<absl::Status(const OverworldContextTarget&)> erase_tile_at,
      std::function<void(int)> invalidate_overlay_cache = nullptr) {
    event_overlay_preview_toggle_ = std::move(preview_toggle);
    event_overlay_edit_toggle_ = std::move(edit_toggle);
    has_event_overlay_tile_callback_ = std::move(has_tile_at);
    erase_event_overlay_tile_callback_ = std::move(erase_tile_at);
    invalidate_overlay_cache_ = std::move(invalidate_overlay_cache);
  }
  void SetFlyLocationViewToggle(ContextViewToggle fly_locations) {
    fly_locations_toggle_ = std::move(fly_locations);
  }

  /// Current map id; hides "Select This Map" when its area is current.
  void SetCurrentMapProvider(std::function<int()> provider) {
    current_map_provider_ = std::move(provider);
  }

  /// Selects a map that may be off screen or in the other world, and brings
  /// it into view (Related Maps). Falls back to the map selection callback.
  void SetMapJumpCallback(std::function<void(int)> callback) {
    map_jump_callback_ = std::move(callback);
  }

  void SetPropertyEditCallback(PropertyEditCallback callback) {
    property_edit_callback_ = std::move(callback);
  }

  void SetPropertyEditBatchCallback(PropertyEditBatchCallback callback) {
    property_edit_batch_callback_ = std::move(callback);
  }

  void SetResourceLabelEditCallback(ResourceLabelEditCallback callback) {
    resource_label_edit_callback_ = std::move(callback);
  }

  // Main interface methods

  void DrawCustomBackgroundColorEditor(int current_map,
                                       bool& show_custom_bg_color_editor);

  void DrawOverlayEditor(int current_map, bool& show_overlay_editor);

  // Overlay preview functionality
  void DrawOverlayPreviewOnMap(int current_map, int current_world,
                               bool show_overlay_preview);

  // Context menu integration. Layout: header (map, tile), Tile, Map,
  // Related Maps, clipboard, Insert, View; see
  // docs/internal/gui/context-menus.md ("Overworld map canvas").
  void SetupCanvasContextMenu(gui::Canvas& canvas,
                              const OverworldContextTarget& target,
                              bool& current_map_lock, int current_mode = 0,
                              project::YazeProject* project = nullptr,
                              SharedClipboard* shared_clipboard = nullptr);

  absl::Status ApplyPropertyEdit(const OverworldPropertyEdit& edit);
  absl::Status ApplyPropertyEdits(
      const std::vector<OverworldPropertyEdit>& edits,
      const std::string& description = {});
  absl::Status ApplyPropertyEditDirect(const OverworldPropertyEdit& edit);
  absl::Status CheckPropertyEditSupported(
      const OverworldPropertyEdit& edit) const;
  absl::StatusOr<int> ReadPropertyValue(
      const OverworldPropertyEdit& edit) const;

  /// Revision-4 native special: one batch that clears screen BG override and
  /// reapplies the first 128 SNES palette words from the area resolver (same
  /// path as `OverworldMap::LoadPalette` without the appearance custom row).
  absl::StatusOr<std::vector<OverworldPropertyEdit>>
  BuildNativeScreenColorsResetFromSource(int map_id) const;

  // Utility methods - now call the callbacks
  void RefreshMapProperties(int map_id);
  void RefreshOverworldMap();
  absl::Status RefreshMapPalette(int map_id);
  absl::Status RefreshPaletteOrGraphics(int map_id,
                                        OverworldPropertyField field);
  absl::Status RefreshTile16Blockset();
  void ForceRefreshGraphics(int map_index);

  // Helper to refresh sibling map graphics for multi-area maps
  void RefreshSiblingMapGraphics(int map_index, bool include_self = false);

 private:
  // Property category drawers

  // Overlay and mosaic functionality
  std::string GetOverlayDescription(uint16_t overlay_id);

  // Integrated toolset popup functions

  // Tab content drawers

  int CurrentGameState() const;
  int CurrentGameState(int fallback) const;
  void SetCurrentGameState(int game_state);
  void PrepareMapForGraphicsRefresh(int map_index);

  zelda3::Overworld* overworld_;
  Rom* rom_;
  std::array<gfx::Bitmap, zelda3::kExpandedMapCount>* maps_bmp_;
  gui::Canvas* canvas_;
  int* game_state_;
  int local_game_state_ = 0;

  // Callbacks for refresh operations
  RefreshMapCallback refresh_map_properties_;
  RefreshCallback refresh_overworld_map_;
  RefreshMapPaletteCallback refresh_map_palette_;
  RefreshPaletteCallback refresh_tile16_blockset_;
  ForceRefreshGraphicsCallback force_refresh_graphics_;
  VisualEditCallback refresh_visual_edit_;

  // Callback for entity insertion (generic, editor handles entity types)
  std::function<void(const std::string&, const OverworldContextTarget&)>
      entity_insert_callback_;

  // Callback for tile16 editing from context menu
  std::function<void(int)> history_callback_;
  std::function<void(const OverworldContextTarget&)> edit_tile16_callback_;
  std::function<bool(const OverworldContextTarget&)> sample_tile16_callback_;
  std::function<void(const OverworldContextTarget&)> edit_graphics_callback_;
  std::function<void(const OverworldContextTarget&)>
      edit_graphics_live_callback_;
  std::function<void(const OverworldContextTarget&)>
      edit_area_palette_callback_;
  std::function<bool()> has_selection_brush_;
  std::function<void()> save_selection_preset_callback_;

  std::function<void()> open_map_properties_callback_;
  std::function<void()> zoom_fit_callback_;
  std::function<void()> center_map_callback_;
  std::function<std::string(const char*)> shortcut_hint_;

  std::function<void()> reset_view_callback_;
  std::function<void()> zoom_in_callback_;
  std::function<void()> zoom_out_callback_;

  // Callback for explicit map selection/pinning from the context menu.
  std::function<void(int, bool)> map_selection_callback_;
  std::function<void(int)> map_jump_callback_;
  std::function<int()> current_map_provider_;
  ContextViewToggle grid_toggle_;
  ContextViewToggle entities_toggle_;
  ContextViewToggle fly_locations_toggle_;
  ContextViewToggle overlay_toggle_;
  ContextViewToggle bg_subscreen_toggle_;
  ContextViewToggle fg_subscreen_toggle_;
  PerScreenSubscreenControls per_screen_subscreen_;
  ContextViewToggle event_overlay_preview_toggle_;
  ContextViewToggle event_overlay_edit_toggle_;
  std::function<bool(const OverworldContextTarget&)>
      has_event_overlay_tile_callback_;
  std::function<absl::Status(const OverworldContextTarget&)>
      erase_event_overlay_tile_callback_;
  std::function<void(int)> invalidate_overlay_cache_;
  PropertyEditCallback property_edit_callback_;
  PropertyEditBatchCallback property_edit_batch_callback_;
  ResourceLabelEditCallback resource_label_edit_callback_;

  // Using centralized UI constants from ui_constants.h
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_MAP_PROPERTIES_H
