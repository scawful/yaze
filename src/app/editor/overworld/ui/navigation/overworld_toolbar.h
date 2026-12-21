#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_TOOLBAR_H
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_TOOLBAR_H

#include <functional>
#include <string>
#include <string_view>

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/entity/entity_visibility.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/gui/core/icons.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::project {
struct YazeProject;
}  // namespace yaze::project

namespace yaze::editor {

class ShortcutManager;
class WorkspaceWindowManager;

/// @brief Panel IDs for overworld editor panels
struct OverworldPanelIds {
  static constexpr const char* kCanvas = "overworld.canvas";
  static constexpr const char* kTile16Editor = "overworld.tile16_editor";
  static constexpr const char* kTile16Selector = "overworld.tile16_selector";
  static constexpr const char* kTile16Inventory = "overworld.tile16_inventory";
  static constexpr const char* kTile8Selector = "overworld.tile8_selector";
  static constexpr const char* kAreaGraphics = "overworld.area_graphics";
  static constexpr const char* kGfxGroups = "overworld.gfx_groups";
  static constexpr const char* kUsageStats = "overworld.usage_stats";
  static constexpr const char* kItemList = "overworld.item_list";
  static constexpr const char* kScratchSpace = "overworld.scratch";
  static constexpr const char* kPlanArt = "overworld.plan_art";
  static constexpr const char* kShapePresets = "overworld.shape_presets";
  static constexpr const char* kFlightPaths = "overworld.flight_paths";
  static constexpr const char* kMapProperties = "overworld.properties";
  static constexpr const char* kV3Settings = "overworld.v3_settings";
  static constexpr const char* kDebugWindow = "overworld.debug";
  static constexpr const char* kLiveProposals = "overworld.proposals";
  static constexpr const char* kDiagnostics = "overworld.diagnostics";
};

/// Primary canvas navigation, core drawing tools, zoom readout and overflow.
/// One calm row at every dock width; secondary layout, entity, view,
/// diagnostics and window controls live in the trailing `...` overflow menu
/// (mirrored in the top `Overworld` menu bar).
class OverworldToolbar {
 public:
  OverworldToolbar() = default;

  void Draw(int& current_world, int& current_map, bool& current_map_lock,
            EditingMode& current_mode, EntityEditMode& entity_edit_mode,
            WorkspaceWindowManager* window_manager, Rom* rom,
            zelda3::Overworld* overworld, project::YazeProject* project,
            int game_state, const std::function<void()>& draw_appearance = {});

  /// Used for shortcut hints in tooltips (GetDisplayString).
  ShortcutManager* shortcuts = nullptr;

  std::function<void(int)> on_world_changed;
  std::function<bool()> can_open_bg, bg_active;
  std::function<void()> on_open_bg;
  std::function<bool()> can_open_minish;
  std::function<bool()> minish_active;
  std::function<void()> on_open_minish;
  std::function<void(int)> on_story_changed;
  std::function<void(EditingMode)> on_set_mode;
  std::function<void(EntityEditMode)> on_set_entity_mode;
  std::function<void()> on_insert_item;
  std::function<void()> on_open_map_properties;
  std::function<bool()> can_annotate;
  std::function<bool()> is_annotating;
  std::function<void()> on_toggle_annotate;
  std::function<int()> get_open_annotation_count;
  std::function<bool()> are_annotation_notes_visible;
  std::function<void()> on_toggle_annotation_notes;

  // View
  std::function<void()> on_toggle_bg_subscreen;
  std::function<bool()> is_bg_subscreen_enabled;
  std::function<void()> on_toggle_fg_subscreen;
  std::function<bool()> is_fg_subscreen_enabled;
  std::function<void()> on_toggle_event_overlay_preview;
  std::function<bool()> is_event_overlay_preview_enabled;
  std::function<void()> on_toggle_event_overlay_edit;
  std::function<bool()> is_event_overlay_edit_mode;
  std::function<void()> on_toggle_grid;
  std::function<bool()> is_grid_visible;
  std::function<void()> on_toggle_entities;
  std::function<bool()> are_entities_visible;
  std::function<OverworldEntityVisibility()> get_entity_visibility;
  std::function<void(OverworldEntityVisibility)> on_set_entity_visibility;
  std::function<void()> on_show_all_entities;
  std::function<void()> on_toggle_flight_paths;
  std::function<bool()> is_flight_paths_visible;
  std::function<void()> on_toggle_fly_locations;
  std::function<bool()> are_fly_locations_visible;
  std::function<void()> on_toggle_diagnostics_overlay;
  std::function<bool()> is_diagnostics_overlay_visible;
  std::function<void()> on_open_diagnostics_panel;
  std::function<void()> on_toggle_player_overlap;
  std::function<bool()> is_player_overlap_enabled;
  std::function<bool()> can_toggle_player_overlap;
  std::function<void()> on_zoom_in;
  std::function<void()> on_zoom_out;
  std::function<void()> on_zoom_fit;
  std::function<void(float)> on_set_zoom;
  std::function<void()> on_center_map;
  std::function<float()> get_zoom;

  // Multi-tile brush drag mode (default Free; Shift+drag or toggle = Stride)
  std::function<bool()> is_stride_repeat_mode;
  std::function<void()> on_toggle_stride_repeat;

  // Canvas layout mode (Single world, Unified overview, or Split View)
  std::function<OverworldCanvasLayoutMode()> get_layout_mode;
  std::function<void(OverworldCanvasLayoutMode)> on_set_layout_mode;
  // Unified-mode world visibility toggles. The set is a user preference, not
  // project data.
  std::function<OverworldWorldVisibility()> get_unified_worlds;
  std::function<void(OverworldWorldVisibility)> on_set_unified_worlds;
  // Split View presets & zoom linking (inline in Split View & in View menu).
  std::function<void()> on_split_preset_lw_sw;
  std::function<void()> on_split_preset_dw_sw;
  std::function<bool()> is_split_lw_sw;
  std::function<bool()> is_split_dw_sw;
  std::function<bool()> is_split_link_zoom;
  std::function<void()> on_toggle_split_link_zoom;

  // ROM version upgrade callback (vanilla ROMs only)
  std::function<void(int)> on_upgrade_rom_version;

  /// Returns an explicit reason tooltip explaining why a disabled toolbar
  /// control is unavailable, or empty string when enabled.
  static std::string DisabledControlReason(std::string_view control_id,
                                           bool project_terrain,
                                           bool can_annotate_flag,
                                           bool is_tail_map);

 private:
  /// "Label (Shortcut)" when the shortcut is bound, else "Label".
  std::string WithHint(const char* text, const char* shortcut_name) const;

  void DrawViewControls(bool in_menu);
  void DrawEntityVisibilityControls(bool in_menu);
  void DrawLayoutMenuItems(OverworldCanvasLayoutMode layout_mode);
  void DrawEntityModeMenuItems(int current_map, bool project_terrain,
                               EntityEditMode& entity_edit_mode);
  void DrawWindowsMenuItems(WorkspaceWindowManager* window_manager, Rom* rom);
  void DrawZoomReadoutButton();
  void DrawUnifiedWorldVisibility(bool in_menu);
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_TOOLBAR_H
