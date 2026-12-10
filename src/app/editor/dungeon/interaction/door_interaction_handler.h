#ifndef YAZE_APP_EDITOR_DUNGEON_INTERACTION_DOOR_INTERACTION_HANDLER_H_
#define YAZE_APP_EDITOR_DUNGEON_INTERACTION_DOOR_INTERACTION_HANDLER_H_

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/dungeon/interaction/base_entity_handler.h"
#include "zelda3/dungeon/door_position.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_pattern.h"

namespace yaze {
namespace editor {

// Door label for UI surfaces: the catalog name or slug for an Expanded
// ($80..$FE) door type, the vanilla name for every other type.
std::string DoorTypeDisplayName(zelda3::DoorType type,
                                const zelda3::ExpandedEntityCatalog* catalog);
std::string ExpandedDoorDisplayName(const zelda3::ExpandedDoorDef& def);
// Vanilla door type this expanded door behaves as (the OOSD base behavior).
std::string ExpandedDoorBaseBehaviorLabel(const zelda3::ExpandedDoorDef& def);
// "6x4 Tile8", or an empty string when the door has no composition.
std::string FormatExpandedDoorComposition(const zelda3::ExpandedDoorDef& def);
// "N S" style face list; "Any face" when no composition limits the faces.
std::string FormatExpandedDoorFaces(const zelda3::ExpandedDoorDef& def);
// Door edits accept vanilla even types up to $66 and, when `catalog` knows
// them, expanded types $80..$FE.
bool IsEditableDoorTypeByte(uint8_t raw_type,
                            const zelda3::ExpandedEntityCatalog* catalog);

// Editor footprint of a door at a snapped wall position, in room pixels.
struct DoorGhostFootprint {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  // OOSD inset redraw rectangle in room pixels, when the composition has one.
  std::optional<zelda3::ExpandedTileRect> inset;
  // False when the vanilla 4x3 / 3x4 footprint was used.
  bool from_composition = false;
};
// Expanded ($80..$FE) doors whose OOSD entry has a `composition` use its
// origin (relative to the raw position anchor) and size_tiles for the
// supported faces. A composition authored for the other wall axis is
// transposed for the requested face. Every other door, and any face the
// composition does not support, keeps the vanilla footprint.
DoorGhostFootprint ResolveDoorGhostFootprint(
    uint8_t position, zelda3::DoorDirection direction, zelda3::DoorType type,
    const zelda3::ExpandedEntityCatalog* catalog);

/**
 * @brief Handles door placement and interaction in the dungeon editor
 *
 * Doors snap to valid wall positions and have automatic direction detection
 * based on which wall the cursor is near.
 */
class DoorInteractionHandler : public BaseEntityHandler {
 public:
  enum class PlacementBlockReason {
    kNone = 0,
    kInvalidRoom,
    kDoorLimit,
    kInvalidPosition,
    kStorageValidation,
    kUnsupportedFace,
    kSlotOccupied,
  };
  enum class GhostCapacityState {
    kNormal = 0,
    kNearLimit,
    kAtLimit,
  };

  // ========================================================================
  // BaseEntityHandler interface
  // ========================================================================

  void BeginPlacement() override;
  void CancelPlacement() override;
  bool IsPlacementActive() const override { return door_placement_mode_; }

  bool HandleClick(int canvas_x, int canvas_y) override;
  void HandleDrag(ImVec2 current_pos, ImVec2 delta) override;
  void HandleRelease() override;
  bool HandleOverlayClick(int canvas_x, int canvas_y);

  void DrawGhostPreview() override;
  void DrawSelectionHighlight() override;

  std::optional<size_t> GetEntityAtPosition(int canvas_x,
                                            int canvas_y) const override;

  // ========================================================================
  // Door-specific methods
  // ========================================================================

  /**
   * @brief Set door type for placement
   */
  void SetDoorType(zelda3::DoorType type) { preview_door_type_ = type; }

  /**
   * @brief Get current door type for placement
   */
  zelda3::DoorType GetDoorType() const { return preview_door_type_; }

  /**
   * @brief Catalog used to resolve Expanded ($80..$FE) door types.
   *
   * Falls back to the process-wide active catalog when none is injected.
   */
  void SetExpandedEntityCatalog(const zelda3::ExpandedEntityCatalog* catalog) {
    expanded_catalog_shared_.reset();
    expanded_catalog_ = catalog;
  }
  // Shares ownership so a ROM-decoded catalog outlives the editor panel.
  void SetExpandedEntityCatalogShared(
      std::shared_ptr<const zelda3::ExpandedEntityCatalog> catalog) {
    expanded_catalog_ = nullptr;
    expanded_catalog_shared_ = std::move(catalog);
  }
  const zelda3::ExpandedEntityCatalog* expanded_catalog() const {
    if (expanded_catalog_shared_ != nullptr) {
      return expanded_catalog_shared_.get();
    }
    return expanded_catalog_ != nullptr
               ? expanded_catalog_
               : zelda3::ExpandedEntityCatalog::ActiveCatalog();
  }

  /**
   * @brief Check that a door type can be placed on a wall face.
   *
   * Vanilla types always pass. Expanded types need an OOSD entry whose
   * composition supports the face.
   */
  absl::Status ValidateDoorTypeForFace(zelda3::DoorType type,
                                       zelda3::DoorDirection direction) const;

  /**
   * @brief Draw snap position indicators during door drag
   *
   * Shows valid snap positions along the detected wall.
   */
  void DrawSnapIndicators();

  /**
   * @brief Select door at index
   */
  void SelectDoor(size_t index);

  /**
   * @brief Clear door selection
   */
  void ClearSelection();

  /**
   * @brief Check if a door is selected
   */
  bool HasSelection() const { return selected_door_index_.has_value(); }

  /**
   * @brief Get selected door index
   */
  std::optional<size_t> GetSelectedIndex() const {
    return selected_door_index_;
  }

  /**
   * @brief Delete selected door
   */
  void DeleteSelected();
  void DeleteAll();
  bool NudgeSelected(int delta_x, int delta_y);

  /**
   * @brief Change the type of a door in place, re-encoding ROM bytes.
   *
   * Preserves the door's position and direction. Routes through
   * NotifyMutation(kDoors) so the editor captures an undo snapshot.
   *
   * @return true if the mutation was applied; false if the index is out of
   *         range or the context is invalid.
   */
  bool MutateDoorType(size_t index, zelda3::DoorType new_type);
  // Applies an encodable door edit atomically; invalid and unchanged values
  // leave both the room and undo history untouched.
  bool UpdateDoor(size_t index, zelda3::DoorType type,
                  zelda3::DoorDirection direction, uint8_t position);

  struct DoorTypeBulkResult {
    size_t changed = 0;
    size_t unchanged = 0;
    absl::Status status;
  };
  /// Set the type of every listed door in one mutation (one undo step).
  /// Position and direction are kept. Duplicate and out-of-range indices are
  /// ignored; doors that already have the type count as unchanged. Nothing is
  /// committed when no door changes or the preflight rejects the candidate.
  DoorTypeBulkResult SetDoorsType(const std::vector<size_t>& indices,
                                  zelda3::DoorType new_type);
  /// SetDoorsType over every door in the current room.
  DoorTypeBulkResult SetAllDoorsType(zelda3::DoorType new_type);

  // Preflight is read-only and runs before history or room data changes.
  using DoorMutationPreflight =
      std::function<absl::Status(int, const std::vector<zelda3::Room::Door>&)>;
  void SetDoorMutationPreflight(DoorMutationPreflight callback) {
    door_mutation_preflight_ = std::move(callback);
  }
  const absl::Status& mutation_status() const { return mutation_status_; }
  void SetMutationErrorCallback(
      std::function<void(const absl::Status&)> callback) {
    mutation_error_callback_ = std::move(callback);
  }

  /// True if the most recent PlaceDoorAtSnappedPosition was blocked.
  bool was_placement_blocked() const {
    return placement_block_reason_ != PlacementBlockReason::kNone;
  }
  PlacementBlockReason placement_block_reason() const {
    return placement_block_reason_;
  }
  void clear_placement_blocked() {
    placement_block_reason_ = PlacementBlockReason::kNone;
  }
  GhostCapacityState GetPlacementGhostCapacityState() const;

 private:
  struct PairBadgeOverlay {
    std::string label;
    ImVec2 screen_pos;
    ImVec2 screen_size;
    ImU32 color = 0;
    int target_room_id = -1;
    std::optional<size_t> target_door_index;
    int target_tile_x = -1;
    int target_tile_y = -1;
  };

  // Placement state
  bool door_placement_mode_ = false;
  PlacementBlockReason placement_block_reason_ = PlacementBlockReason::kNone;
  zelda3::DoorType preview_door_type_ = zelda3::DoorType::NormalDoor;
  Rom* layout_rom_ = nullptr;
  int preview_layout_id_ = -1;
  uint64_t layout_revision_ = 0;
  std::optional<absl::StatusOr<zelda3::FixedLayoutShape>> placement_layout_;
  const zelda3::ExpandedEntityCatalog* expanded_catalog_ = nullptr;
  std::shared_ptr<const zelda3::ExpandedEntityCatalog> expanded_catalog_shared_;
  zelda3::DoorDirection detected_door_direction_ = zelda3::DoorDirection::North;
  uint8_t snapped_door_position_ = 0;

  // Selection state
  std::optional<size_t> selected_door_index_;
  bool is_dragging_ = false;
  ImVec2 drag_start_pos_;
  ImVec2 drag_current_pos_;
  // Pointer position relative to the selected door's raw ROM anchor. Special
  // doors can extend several tiles above/left of that anchor, so preserving
  // this offset keeps the encoded position stable regardless of grab point.
  ImVec2 drag_grab_offset_from_anchor_ = ImVec2(0.0f, 0.0f);

  DoorMutationPreflight door_mutation_preflight_;
  std::function<void(const absl::Status&)> mutation_error_callback_;
  absl::Status mutation_status_ = absl::OkStatus();

  bool PreflightDoors(const std::vector<zelda3::Room::Door>& candidate);

  /**
   * @brief Place door at snapped position
   */
  void PlaceDoorAtSnappedPosition(int canvas_x, int canvas_y);

  /**
   * @brief Update snapped position based on cursor
   */
  bool UpdateSnappedPosition(int canvas_x, int canvas_y);

  std::pair<int, int> GetCurrentDragAnchorPosition() const;

  std::optional<PairBadgeOverlay> BuildPairBadgeOverlay(
      const zelda3::Room::Door& door, ImVec2 door_pos, ImVec2 door_size,
      float scale) const;
  void NavigateToPairBadge(const PairBadgeOverlay& badge) const;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_INTERACTION_DOOR_INTERACTION_HANDLER_H_
