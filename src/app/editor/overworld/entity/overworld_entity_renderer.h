#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_ENTITY_RENDERER_H
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_ENTITY_RENDERER_H

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "app/editor/sprite/actor_canvas_preview.h"

#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/entity/entity_visibility.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "zelda3/common.h"
#include "zelda3/overworld/fly_locations.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_export.h"

namespace yaze {
class Rom;
namespace zelda3 {
struct QuestPlacements;
}  // namespace zelda3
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

/// Idle opacity multiplier applied to overworld entity marker fills and sprite
/// preview glyphs so underlying terrain remains visible. Hovered and selected
/// entities render at their existing alpha (normal contrast).
inline constexpr float kOverworldEntityIdleOpacity = 0.78f;

/// Multiplies @p color's alpha by kOverworldEntityIdleOpacity when an entity is
/// idle (neither hovered nor selected), preserving existing alpha on hover or
/// selection and respecting pre-existing translucent/disabled alpha values.
ImVec4 ApplyEntityMarkerOpacity(ImVec4 color, bool hovered, bool selected);

/// Multiplies an 8-bit glyph/bitmap alpha in [0, 255] by
/// kOverworldEntityIdleOpacity when idle, preserving @p base_alpha when hovered
/// or selected.
int ApplyEntityGlyphAlpha(int base_alpha, bool hovered, bool selected);

/// The open project's own sprite art. An empty hack name means vanilla.
struct OverworldSpriteArt {
  std::string hack_name;
  zelda3::SpritePreviewResourceCache* resources = nullptr;
  const zelda3::GameData* game_data = nullptr;
};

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
  /// Optional: true when a sprite occurrence in @p phase cannot load its
  /// sheets on its own parent map. Drawn as a warning outline on the canvas.
  std::function<bool(const zelda3::Sprite&, int phase)> sprite_invalid_fn;
  OverworldEntityRenderer(zelda3::Overworld* overworld, gui::Canvas* canvas);
  ~OverworldEntityRenderer();

  struct PlacementPreview {
    zelda3::SpritePreviewImage image;
    zelda3::SpriteCgram colors;
  };
  // `tile` is the placement inside `map`, which owns the area. Some actors
  // look different depending on where they stand.
  static PlacementPreview PreviewForMap(
      const zelda3::OverworldMap& map, int phase, uint8_t sprite_id,
      std::optional<zelda3::SpritePreviewPlacement::Tile> tile = std::nullopt,
      const OverworldSpriteArt& art = {});

  /// Optional: the open project's sprite art, read once per sprite pass.
  std::function<OverworldSpriteArt()> sprite_art_fn;
  /// Decoded art files for sprite_art_fn to point at.
  zelda3::SpritePreviewResourceCache sprite_resources;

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
  // Transient, in draw order. Convert to checked record identities on click.
  const auto& hover_hits() const { return hover_hits_; }
  void ResetHoveredEntity() {
    hover_hits_.clear();
    hovered_entity_ = nullptr;
  }
  void SetHoveredEntity(zelda3::GameEntity* entity) {
    hovered_entity_ = entity;
  }
  void RestoreHits(std::vector<zelda3::GameEntity*> hits) {
    hover_hits_ = std::move(hits);
    hovered_entity_ = hover_hits_.empty() ? nullptr : hover_hits_.back();
  }
  void FilterHits(zelda3::GameEntity::EntityType type) {
    std::erase_if(hover_hits_,
                  [type](auto* e) { return e->entity_type_ != type; });
    if (!hovered_entity_ || hovered_entity_->entity_type_ != type)
      hovered_entity_ = hover_hits_.empty() ? nullptr : hover_hits_.back();
  }
  void FilterHitsByVisibility() {
    std::erase_if(hover_hits_, [this](const zelda3::GameEntity* e) {
      return !entity_visibility_.IsEntityVisible(e);
    });
    if (hovered_entity_ &&
        !entity_visibility_.IsEntityVisible(hovered_entity_)) {
      hovered_entity_ = hover_hits_.empty() ? nullptr : hover_hits_.back();
    }
  }
  const OverworldEntityVisibility& entity_visibility() const {
    return entity_visibility_;
  }
  void set_entity_visibility(const OverworldEntityVisibility& visibility) {
    entity_visibility_ = visibility;
    show_fly_locations_ = visibility.warps;
    if (!visibility.exits) {
      ClearDoorOverlayDrag();
    }
    if (selected_entity_ && !visibility.IsEntityVisible(selected_entity_)) {
      selected_entity_ = nullptr;
    }
    FilterHitsByVisibility();
  }
  const zelda3::GameEntity* selected_entity() const { return selected_entity_; }
  void SetSelectedEntity(const zelda3::GameEntity* entity) {
    selected_entity_ = entity;
  }
  void SetCanvas(gui::Canvas* canvas) {
    if (canvas) {
      canvas_ = canvas;
    }
  }
  bool show_diggable_tiles() const { return show_diggable_tiles_; }
  void set_show_diggable_tiles(bool show) { show_diggable_tiles_ = show; }

  // Read-only bird / flute markers. Loaded from the ROM plus project symbols.
  void LoadQuests(const project::YazeProject* project);
  void DrawQuestControls(int map_id, const project::YazeProject* project);
  std::unique_ptr<zelda3::QuestPlacements> quests_;
  std::filesystem::path quest_path;
  std::string quest_art, quest_message;
  void ReloadFlyLocations(const Rom& rom, const project::YazeProject* project);
  bool show_fly_locations() const { return entity_visibility_.warps; }
  void set_show_fly_locations(bool show) {
    show_fly_locations_ = show;
    entity_visibility_.warps = show;
  }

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

  bool IsEntitySelected(const zelda3::GameEntity* entity) const {
    return entity != nullptr && entity == selected_entity_;
  }

  void RecordHit(zelda3::GameEntity* hit) {
    hovered_entity_ = hit;
    hover_hits_.push_back(hit);
  }
  std::vector<zelda3::GameEntity*> hover_hits_;
  zelda3::GameEntity* hovered_entity_ = nullptr;

  const zelda3::GameEntity* selected_entity_ = nullptr;
  zelda3::Overworld* overworld_;
  gui::Canvas* canvas_;
  bool show_diggable_tiles_ = false;
  bool show_fly_locations_ = true;
  OverworldEntityVisibility entity_visibility_;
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
