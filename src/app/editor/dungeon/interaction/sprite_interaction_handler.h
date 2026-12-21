#ifndef YAZE_APP_EDITOR_DUNGEON_INTERACTION_SPRITE_INTERACTION_HANDLER_H_
#define YAZE_APP_EDITOR_DUNGEON_INTERACTION_SPRITE_INTERACTION_HANDLER_H_

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/dungeon/castle_guard_preview.h"
#include "app/editor/dungeon/interaction/base_entity_handler.h"
#include "app/editor/dungeon/interaction/ghost_preview_feedback.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_requirements.h"

namespace yaze {
namespace editor {

/**
 * @brief Handles sprite placement and interaction in the dungeon editor
 *
 * Sprites use a 16-pixel coordinate system (0-31 range for each axis).
 */
class SpriteInteractionHandler : public BaseEntityHandler {
 public:
  using GhostCapacityState = PlacementCapacityState;
  enum class PlacementBlockReason {
    kNone = 0,
    kInvalidRoom,
    kSpriteLimit,
    kStorageValidation,
  };

  // ========================================================================
  // BaseEntityHandler interface
  // ========================================================================

  void BeginPlacement() override;
  void CancelPlacement() override { sprite_placement_mode_ = false; }
  bool IsPlacementActive() const override { return sprite_placement_mode_; }

  bool HandleClick(int canvas_x, int canvas_y) override;
  void HandleDrag(ImVec2 current_pos, ImVec2 delta) override;
  void HandleRelease() override;

  void DrawGhostPreview() override;
  void DrawSelectionHighlight() override;

  std::optional<size_t> GetEntityAtPosition(int canvas_x,
                                            int canvas_y) const override;

  // ========================================================================
  // Sprite-specific methods
  // ========================================================================

  /**
   * @brief Set sprite ID for placement
   */
  void SetSpriteId(uint8_t id, int subtype = 0, int layer = 0) {
    preview_sprite_id_ = id;
    preview_subtype_ = subtype;
    preview_layer_ = layer;
  }
  int GetPlacementSubtype() const { return preview_subtype_; }
  int GetPlacementLayer() const { return preview_layer_; }

  /**
   * @brief Get current sprite ID for placement
   */
  uint8_t GetSpriteId() const { return preview_sprite_id_; }

  /**
   * @brief Select sprite at index
   */
  void SelectSprite(size_t index);

  /**
   * @brief Clear sprite selection
   */
  void ClearSelection();

  /**
   * @brief Check if a sprite is selected
   */
  bool HasSelection() const { return selected_sprite_index_.has_value(); }

  /**
   * @brief Get selected sprite index
   */
  std::optional<size_t> GetSelectedIndex() const {
    return selected_sprite_index_;
  }

  /**
   * @brief Delete selected sprite
   */
  void DeleteSelected();
  void DeleteAll();
  absl::Status AddSpriteAt(uint8_t id, int x, int y, int subtype = 0,
                           int layer = 0, int key_drop = 0);
  bool NudgeSelected(int delta_x, int delta_y);
  // ROM sprite fields: 5-bit coordinates/subtype, one-bit layer, key drop 0..2.
  // Rejects reserved stream terminators and hidden key-marker encodings too.
  static absl::Status ValidateSpriteProperties(uint8_t id, int x, int y,
                                               int subtype, int layer,
                                               int key_drop);
  bool UpdateSprite(size_t index, uint8_t id, int x, int y, int subtype,
                    int layer, int key_drop);

  // Raw field edits (Entity Inspector ID/subtype) that actually change a
  // Castle guard job are held for an inline Confirm/Cancel instead of applying.
  // Only tagged projects (guard_editing()) in rooms $64/$14A can hold; every
  // other edit, including position-only moves, applies immediately exactly as
  // UpdateSprite does.
  struct RawSpriteFields {
    int id = 0, x = 0, y = 0, subtype = 0, layer = 0, key_drop = 0;
    bool deleted = false;
    bool operator==(const RawSpriteFields&) const = default;
  };
  struct GuardEditHold {
    const DungeonRoomStore* rooms = nullptr;
    const Rom* rom = nullptr;
    int room = -1;
    size_t index = 0;
    std::optional<size_t> selected;      // selection when the hold was taken
    std::vector<RawSpriteFields> basis;  // whole roster incl. key drops
    RawSpriteFields next;                // proposed fields for `index`
    std::vector<std::string> lines;      // DescribeChange per job change
  };
  enum class RawEditResult {
    kRejected,  // invalid, no-op, preflight failure or no context; see
                // mutation_status()
    kApplied,   // one undoable mutation was made
    kHeld,      // job change; guard_edit_hold() awaits Confirm or Cancel
  };
  // Replaces UpdateSprite for raw property edits. Supersedes any prior hold.
  RawEditResult EditSpriteGuarded(size_t index, uint8_t id, int x, int y,
                                  int subtype, int layer, int key_drop);
  const std::optional<GuardEditHold>& guard_edit_hold() const {
    return guard_edit_hold_;
  }
  // True while the hold still matches the live project, room, selection and
  // roster (every field, key drops included).
  bool GuardEditHoldCurrent() const;
  // Consumes the hold. Revalidates first; a stale hold is dropped and nothing
  // is mutated. Otherwise applies through UpdateSprite (one undo step).
  bool ConfirmGuardEdit();
  void CancelGuardEdit() { guard_edit_hold_.reset(); }

  // This state belongs to one viewer. Only a project with the matching
  // compiler contract may convert legacy positions to portable roles.
  void SetGuardEditing(bool enabled, bool native_jobs = false);
  absl::Status CheckGuardChange(int room, int id, int subtype, int x, int y,
                                int next_id, int next_subtype, int next_x,
                                int next_y) const;
  bool guard_editing() const { return guard_editing_; }
  bool show_guard_sight = false;
  castle_guard::Phase guard_phase = castle_guard::Phase::kStart;
  bool HandleGuardEndpoint(int canvas_x, int canvas_y);
  castle_guard::Guard PreviewGuard(int room, size_t index,
                                   const zelda3::Sprite& sprite) const;

  // Preflight is read-only and runs before history or room data changes.
  using SpriteMutationPreflight =
      std::function<absl::Status(int, const std::vector<zelda3::Sprite>&)>;
  void SetSpriteMutationPreflight(SpriteMutationPreflight callback) {
    sprite_mutation_preflight_ = std::move(callback);
  }
  const absl::Status& mutation_status() const { return mutation_status_; }
  void SetMutationErrorCallback(
      std::function<void(const absl::Status&)> callback) {
    mutation_error_callback_ = std::move(callback);
  }

  /// True if the most recent PlaceSpriteAtPosition was blocked.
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

  // Evaluates whether a sprite's required graphics sheet is loaded by the
  // current room's spriteset (and any load-time overrides). Returns nullopt
  // when ROM/room context is unavailable or the sprite is an overlord (>=0xF3).
  std::optional<zelda3::SpriteLoadEvaluation> EvaluateRoomSpriteLoad(
      uint8_t sprite_id, bool include_sprite_in_present = true) const;

  // Draws non-blocking "SHEET NOT LOADED" warning badges and hover tooltips
  // for placed sprites in the current room whose required sheet is missing.
  void DrawPlacedSpriteWarnings();

  const zelda3::SpriteRequirementsCatalog* ResolveSpriteRequirementsCatalog()
      const;

 private:
  // Placement state
  bool sprite_placement_mode_ = false;
  uint8_t preview_sprite_id_ = 0;
  int preview_subtype_ = 0;
  int preview_layer_ = 0;
  PlacementBlockReason placement_block_reason_ = PlacementBlockReason::kNone;

  // Selection state
  std::optional<size_t> selected_sprite_index_;
  bool is_dragging_ = false;
  ImVec2 drag_start_pos_;
  ImVec2 drag_current_pos_;
  bool guard_editing_ = false;
  bool position_bound_jobs_ = false;
  struct EndpointDrag {
    int room, id, x, y, subtype, click_x, endpoint;
    bool east;
    std::optional<bool> short_span;
  };
  std::optional<EndpointDrag> endpoint_drag_;
  std::optional<GuardEditHold> guard_edit_hold_;

  SpriteMutationPreflight sprite_mutation_preflight_;
  std::function<void(const absl::Status&)> mutation_error_callback_;
  absl::Status mutation_status_ = absl::OkStatus();

  bool PreflightSprites(const std::vector<zelda3::Sprite>& candidate);

  /**
   * @brief Place sprite at position
   */
  void PlaceSpriteAtPosition(int canvas_x, int canvas_y,
                             std::optional<uint8_t> id = {}, int subtype = 0,
                             int layer = 0, int key_drop = 0);

  /**
   * @brief Convert canvas to sprite coordinates (16-pixel grid)
   */
  std::pair<int, int> CanvasToSpriteCoords(int canvas_x, int canvas_y) const;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_INTERACTION_SPRITE_INTERACTION_HANDLER_H_
