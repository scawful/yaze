#ifndef YAZE_APP_EDITOR_DUNGEON_INTERACTION_INTERACTION_COORDINATOR_H_
#define YAZE_APP_EDITOR_DUNGEON_INTERACTION_INTERACTION_COORDINATOR_H_

#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "app/editor/dungeon/dungeon_selection_edit.h"
#include "app/editor/dungeon/interaction/door_interaction_handler.h"
#include "app/editor/dungeon/interaction/interaction_context.h"
#include "app/editor/dungeon/interaction/item_interaction_handler.h"
#include "app/editor/dungeon/interaction/sprite_interaction_handler.h"
#include "app/editor/dungeon/interaction/tile_object_handler.h"

namespace yaze {
namespace editor {

struct DungeonSelectionEditRequest;
struct DungeonSelectionEditPlan;

/**
 * @brief Coordinates interaction mode switching and dispatches to handlers
 *
 * The coordinator manages the current interaction mode and ensures only
 * one handler is active at a time. It provides a unified interface for
 * the DungeonObjectInteraction facade to delegate to.
 */
class InteractionCoordinator {
 public:
  /**
   * @brief Available interaction modes
   */
  enum class Mode {
    Select,       // Normal selection mode (no placement)
    PlaceDoor,    // Door placement mode
    PlaceSprite,  // Sprite placement mode
    PlaceItem     // Item placement mode
  };

  InteractionCoordinator() : current_mode_(Mode::Select), ctx_(nullptr) {}

  /**
   * @brief Set the shared interaction context
   *
   * This propagates the context to all handlers.
   */
  void SetContext(InteractionContext* ctx);

  /**
   * @brief Get current interaction mode
   */
  Mode GetCurrentMode() const { return current_mode_; }

  /**
   * @brief Set interaction mode
   *
   * Cancels any active placement in the previous mode.
   */
  void SetMode(Mode mode);

  /**
   * @brief Cancel current mode and return to select mode
   */
  void CancelCurrentMode();

  /**
   * @brief Check if any placement mode is active
   */
  bool IsPlacementActive() const;

  // ========================================================================
  // Handler Access
  // ========================================================================

  DoorInteractionHandler& door_handler() { return door_handler_; }
  const DoorInteractionHandler& door_handler() const { return door_handler_; }

  SpriteInteractionHandler& sprite_handler() { return sprite_handler_; }
  const SpriteInteractionHandler& sprite_handler() const {
    return sprite_handler_;
  }

  ItemInteractionHandler& item_handler() { return item_handler_; }
  const ItemInteractionHandler& item_handler() const { return item_handler_; }

  TileObjectHandler& tile_handler() { return tile_handler_; }
  const TileObjectHandler& tile_handler() const { return tile_handler_; }

  // ========================================================================
  // Unified Interaction Methods
  // ========================================================================

  /**
   * @brief Handle click at canvas position
   *
   * Dispatches to appropriate handler based on current mode.
   * @return true if click was handled
   */
  bool HandleClick(int canvas_x, int canvas_y);
  bool HandleMouseWheel(float delta);

  void SelectEntity(EntityType type, size_t index);
  void SetSelectedEntities(std::vector<SelectedEntity> entities);
  void ClearEntitySelection();
  bool HasEntitySelection() const;
  bool NudgeSelected(int delta_x, int delta_y);
  absl::Status CommitSelectionEdit(const DungeonSelectionEditRequest& request,
                                   bool continuous = false);
  absl::Status CompleteDoorTrim(size_t door_index);

  // A delete that changes Castle guard jobs is planned, then held here until
  // the user confirms it. Every delete route (Delete key, canvas menu,
  // inspector, picker) reaches CommitSelectionEdit, so one hold covers all of
  // them. Nothing is written while held.
  struct GuardDeleteHold {
    DungeonSelectionEditPlan plan;
    std::vector<std::string>
        lines;  // one per surviving guard whose job changes
  };
  const std::optional<GuardDeleteHold>& guard_delete_hold() const {
    return guard_delete_hold_;
  }
  // Replays the held plan (preflight and one undo step run in the editor
  // callback). A stale hold is dropped and reported; nothing is applied.
  absl::Status ConfirmGuardDelete();
  void CancelGuardDelete();

  std::vector<SelectedEntity> SelectedEntitiesForEdit() const;
  int SelectionMoveStepPixels() const;
  void FinishSelectionGesture();
  const absl::Status& selection_edit_status() const {
    return selection_edit_status_;
  }
  absl::Status ReportSelectionEditStatus(absl::Status status);
  void CancelPlacement();
  const std::vector<SelectedEntity>& GetSelectedEntities() const {
    return selected_entities_;
  }
  void SelectEntitiesInRect(const std::tuple<int, int, int, int>& bounds,
                            bool additive, bool toggle);
  void BeginSelectionDrag(ImVec2 start_pos);

  // Doors/sprites/items only (tile objects are handled by ObjectSelection).
  std::optional<SelectedEntity> GetEntityAtPosition(int canvas_x,
                                                    int canvas_y) const;
  std::vector<SelectedEntity> GetEntitiesAtPosition(int canvas_x,
                                                    int canvas_y) const;

  // Current selection (doors/sprites/items only). Returns {None,0} if none.
  SelectedEntity GetSelectedEntity() const;

  /**
   * @brief Handle drag operation
   */
  void HandleDrag(ImVec2 current_pos, ImVec2 delta);

  /**
   * @brief Handle mouse release
   */
  void HandleRelease();

  /**
   * @brief Draw ghost previews for active placement mode
   */
  void DrawGhostPreviews();

  /**
   * @brief Draw selection highlights for all entity types
   */
  void DrawSelectionHighlights();

  /**
   * @brief Draw post-placement success toasts for all handlers (unconditional)
   *
   * Called every frame so toasts remain visible even after the user exits
   * placement mode immediately after a successful placement.
   */
  void DrawPostPlacementOverlays();

  // ========================================================================
  // Entity Selection
  // ========================================================================

  /**
   * @brief Try to select entity at cursor position
   *
   * Checks all entity types (doors, sprites, items) and selects if found.
   * @return true if entity was selected
   */
  bool TrySelectEntityAtCursor(int canvas_x, int canvas_y);

  /**
   * @brief Clear all entity selections
   */
  void ClearAllEntitySelections();

  /**
   * @brief Delete currently selected entity
   */
  absl::Status DeleteSelectedEntity();

  /**
   * @brief Get the type of currently selected entity
   * @return Selected entity type, or Mode::Select if no entity selected
   */
  Mode GetSelectedEntityType() const;

 private:
  absl::Status CommitPlannedSelectionEdit(const DungeonSelectionEditPlan& plan,
                                          bool continuous);
  absl::Status selection_edit_status_;
  std::optional<GuardDeleteHold> guard_delete_hold_;
  Mode current_mode_ = Mode::Select;
  InteractionContext* ctx_ = nullptr;

  DoorInteractionHandler door_handler_;
  SpriteInteractionHandler sprite_handler_;
  ItemInteractionHandler item_handler_;
  TileObjectHandler tile_handler_;
  std::vector<SelectedEntity> selected_entities_;
  int cycle_last_x_ = -1;
  int cycle_last_y_ = -1;
  size_t cycle_next_index_ = 0;
  size_t cycle_active_index_ = 0;
  ImVec2 cycle_hud_screen_pos_{0.0f, 0.0f};
  double cycle_hud_start_time_ = -1.0;
  std::vector<SelectedEntity> cycle_last_hits_;
  bool entity_group_drag_active_ = false;
  ImVec2 entity_group_drag_start_{0.0f, 0.0f};
  ImVec2 entity_group_drag_current_{0.0f, 0.0f};
  int entity_group_drag_last_dx_ = 0;
  int entity_group_drag_last_dy_ = 0;

  /**
   * @brief Get active handler based on current mode
   * @return Pointer to active handler, or nullptr if in Select mode
   */
  BaseEntityHandler* GetActiveHandler();
  bool ApplySelection(SelectedEntity entity);
  bool UpdateEntitySelection(SelectedEntity entity, bool additive, bool toggle);
  bool IsSelectionHitSelected(SelectedEntity entity) const;
  bool HasGroupDragSelection() const;
  void ResetEntityGroupDragState();
  void FinishEntityGroupDrag();
  void HandleEntityGroupDrag(ImVec2 current_pos);
  bool SameCycleTarget(int canvas_x, int canvas_y,
                       const std::vector<SelectedEntity>& hits) const;
  void UpdateSelectionCycleHudPreview();
  std::optional<size_t> FindSelectedCycleIndex(
      const std::vector<SelectedEntity>& hits) const;
  void DrawSelectionCycleHud();
  void DrawMultiEntitySelectionHighlights();
  std::string DescribeEntity(SelectedEntity entity) const;
  std::string DescribeCycleHudEntity(SelectedEntity entity) const;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_INTERACTION_INTERACTION_COORDINATOR_H_
