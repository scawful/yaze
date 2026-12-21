#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_ENTITY_RENDERER_H
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_ENTITY_RENDERER_H

#include <cstddef>
#include <memory>
#include <vector>
#include "app/editor/sprite/actor_canvas_preview.h"

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "zelda3/common.h"
#include "zelda3/overworld/fly_locations.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/sprite/sprite_preview_export.h"

namespace yaze {
class Rom;
namespace project {
struct YazeProject;
}  // namespace project

namespace editor {

class OverworldEditor;  // Forward declaration

/**
 * @brief Box color for an overworld entity marker.
 *
 * Each entity type reads its own theme token (entrance_color, hole_color,
 * exit_color, item_color, sprite_color); holes are entrances with
 * `is_hole` set. Types without a marker token return the sprite color.
 */
ImVec4 EntityMarkerColor(const gui::Theme& theme,
                         zelda3::GameEntity::EntityType type,
                         bool is_hole = false);

/// Minimum canvas zoom scale at which on-canvas entity text labels are drawn.
/// Below this threshold marker boxes and sprite previews stay visible, while
/// text labels are hidden so fit-zoom overviews do not overlap unreadable text
/// or spill across block gutters and the SE quadrant.
inline constexpr float kOverworldEntityLabelMinScale = 0.5f;

/// Pure predicate returning whether entity text labels should render at @p scale.
bool ShouldRenderEntityLabels(float scale);

/**
 * @class OverworldEntityRenderer
 * @brief Handles visualization of all overworld entities (entrances, exits,
 * items, sprites)
 *
 * This class separates entity rendering logic from the main OverworldEditor,
 * making it easier to maintain and test entity visualization independently.
 */
class OverworldEntityRenderer {
 public:
  std::weak_ptr<ActorCanvasPreview> character_preview;
  OverworldEntityRenderer(zelda3::Overworld* overworld, gui::Canvas* canvas)
      : overworld_(overworld), canvas_(canvas) {}

  struct PlacementPreview {
    zelda3::SpritePreviewImage image;
    zelda3::SpriteCgram colors;
  };
  static PlacementPreview PreviewForMap(const zelda3::OverworldMap& map,
                                        int phase, uint8_t sprite_id,
                                        uint8_t tile_x = 0);

  // ==========================================================================
  // Modern CanvasRuntime-based rendering methods (Phase 2)
  // ==========================================================================
  // These methods accept a CanvasRuntime reference and use stateless helpers.

  void DrawEntrances(const gui::CanvasRuntime& rt, int current_world);
  void DrawExits(const gui::CanvasRuntime& rt, int current_world);
  void DrawItems(const gui::CanvasRuntime& rt, int current_world);
  void DrawSprites(const gui::CanvasRuntime& rt, int current_world,
                   int game_state);
  void DrawAllEntities(const gui::CanvasRuntime& rt,
                       const OverworldCanvasLayout& layout, int current_world,
                       int game_state);

  // ==========================================================================
  // Legacy rendering methods (kept for backward compatibility)
  // ==========================================================================
  void DrawEntrances(ImVec2 canvas_p0, ImVec2 scrolling, int current_world,
                     int current_mode);
  void DrawExits(ImVec2 canvas_p0, ImVec2 scrolling, int current_world,
                 int current_mode);
  void DrawItems(int current_world, int current_mode);
  void DrawSprites(int current_world, int game_state, int current_mode);

  /**
   * @brief Draw highlights for all diggable tiles on the current map.
   *
   * Renders a semi-transparent overlay on each tile position that has a
   * Map16 tile marked as diggable in the DiggableTiles bitfield.
   *
   * @param current_world Current world (0=Light, 1=Dark, 2=Special)
   * @param current_map Current map index within the world
   */
  void DrawDiggableTileHighlights(int current_world, int current_map);

  auto hovered_entity() const { return hovered_entity_; }
  void ResetHoveredEntity() { hovered_entity_ = nullptr; }
  void SetHoveredEntity(zelda3::GameEntity* entity) {
    hovered_entity_ = entity;
  }
  void SetCanvas(gui::Canvas* canvas) {
    if (canvas) {
      canvas_ = canvas;
    }
  }
  bool show_diggable_tiles() const { return show_diggable_tiles_; }
  void set_show_diggable_tiles(bool show) { show_diggable_tiles_ = show; }

  // Read-only bird / flute markers. Loaded from the ROM plus project symbols.
  void ReloadFlyLocations(const Rom& rom, const project::YazeProject* project);
  bool show_fly_locations() const { return show_fly_locations_; }
  void set_show_fly_locations(bool show) { show_fly_locations_ = show; }

  // Door Overlay canvas hover/drag proxy for Exit door_type_1_ / door_type_2_.
  zelda3::OverworldExit* door_overlay_proxy() { return &door_overlay_proxy_; }
  const zelda3::OverworldExit* door_overlay_proxy() const {
    return &door_overlay_proxy_;
  }
  size_t door_overlay_exit_index() const { return door_overlay_exit_index_; }
  void ClearDoorOverlayDrag() { door_overlay_drag_candidate_ = false; }

 private:
  void DrawExitsForWorld(const gui::CanvasRuntime& rt, int world);
  void DrawEntrancesForWorld(const gui::CanvasRuntime& rt, int world);
  void DrawItemsForWorld(const gui::CanvasRuntime& rt, int world);
  void DrawSpritesForWorld(const gui::CanvasRuntime& rt, int world,
                           int game_state);
  void DrawFlyOverlay(const gui::CanvasRuntime& rt,
                      const OverworldCanvasLayout& layout, int current_world);

  zelda3::GameEntity* hovered_entity_ = nullptr;
  zelda3::Overworld* overworld_;
  gui::Canvas* canvas_;
  bool show_diggable_tiles_ = false;
  bool show_fly_locations_ = true;
  bool logged_missing_expanded_fly_symbols_ = false;
  bool logged_fly_load_error_ = false;
  std::vector<zelda3::FlyLocation> fly_locations_;
  zelda3::OverworldExit door_overlay_proxy_{};
  size_t door_overlay_exit_index_ = 0;
  ImVec2 door_overlay_start_pos_{0.0f, 0.0f};
  bool door_overlay_drag_candidate_ = false;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_ENTITY_RENDERER_H
