#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_OPERATIONS_H
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_OPERATIONS_H

#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/sprite/sprite.h"

namespace yaze {
namespace editor {

// Build an existing table row's complete serialized value before mutating it.
// The row is explicit: entrance IDs and return rooms are not unique identities.
// Maps must already be present in the owning model; this does not admit or
// allocate a project terrain map, entrance slot, or return row.
absl::StatusOr<zelda3::OverworldEntrance> BuildOverworldEntranceEdit(
    const zelda3::Overworld& overworld,
    const std::vector<zelda3::OverworldEntrance>& records, size_t row,
    const zelda3::OverworldEntrance& draft, bool legacy_hole_table = false);
absl::StatusOr<zelda3::OverworldExit> BuildOverworldExitEdit(
    const zelda3::Overworld& overworld,
    const std::vector<zelda3::OverworldExit>& records, size_t row,
    const zelda3::OverworldExit& draft);

// Destination of one connection, in the planned placement's units: local tile
// coordinates on page `map`, which may be a child page of a large area.
struct OverworldEndpointPairMove {
  int map = 0;
  int door_tile_x = 0;
  int door_tile_y = 0;
  int return_tile_x = 0;
  int return_tile_y = 0;
};

struct OverworldEndpointPairEdit {
  zelda3::OverworldEntrance door;
  zelda3::OverworldExit back;
};

// Builds both rows of one connection before either is changed, so a refused
// row can never leave the other row moved. The return row is switched to
// automatic scroll: its old scroll and camera belong to the old area.
absl::StatusOr<OverworldEndpointPairEdit> BuildOverworldEndpointPairMove(
    const zelda3::Overworld& overworld,
    const std::vector<zelda3::OverworldEntrance>& entrances, size_t door_row,
    const std::vector<zelda3::OverworldExit>& exits, size_t return_row,
    const OverworldEndpointPairMove& move);

/**
 * @brief Flat helper functions for entity insertion/manipulation
 *
 * Following ZScream's entity management pattern (EntranceMode.cs, ExitMode.cs,
 * etc.) but implemented as free functions to minimize state management.
 *
 * Key concepts from ZScream:
 * - Find first deleted slot for insertion
 * - Calculate map position from mouse coordinates
 * - Use parent map ID for multi-area maps
 * - Call UpdateMapProperties to sync position data
 */

/**
 * @brief Insert a new entrance at the specified position
 *
 * Follows ZScream's EntranceMode.AddEntrance() logic (EntranceMode.cs:53-148):
 * - Finds first deleted entrance slot
 * - Snaps position to 16x16 grid
 * - Uses parent map ID for multi-area maps
 * - Calls UpdateMapProperties to calculate game coordinates
 *
 * @param overworld Overworld data containing entrance arrays
 * @param mouse_pos Mouse position in canvas coordinates (world space)
 * @param current_map Current map index being edited
 * @param is_hole True to insert a hole instead of entrance
 * @return Pointer to newly inserted entrance, or error if no slots available
 */
absl::StatusOr<zelda3::OverworldEntrance*> InsertEntrance(
    zelda3::Overworld* overworld, ImVec2 mouse_pos, int current_map,
    bool is_hole = false);

/**
 * @brief Insert a new exit at the specified position
 *
 * Follows ZScream's ExitMode.AddExit() logic (ExitMode.cs:59-124):
 * - Finds first deleted exit slot
 * - Snaps position to 16x16 grid
 * - Initializes exit with default scroll/camera values
 * - Sets room ID to 0 (needs to be configured by user)
 *
 * @param overworld Overworld data containing exit arrays
 * @param mouse_pos Mouse position in canvas coordinates
 * @param current_map Current map index being edited
 * @return Pointer to newly inserted exit, or error if no slots available
 */
absl::StatusOr<zelda3::OverworldExit*> InsertExit(zelda3::Overworld* overworld,
                                                  ImVec2 mouse_pos,
                                                  int current_map);

/**
 * @brief Insert a new sprite at the specified position
 *
 * Follows ZScream's SpriteMode sprite insertion (SpriteMode.cs:27-100):
 * - Adds new sprite to game state array
 * - Calculates map position and game coordinates
 * - Sets sprite ID (default 0, user configures in popup)
 *
 * @param overworld Overworld data containing sprite arrays
 * @param mouse_pos Mouse position in canvas coordinates
 * @param current_map Current map index being edited
 * @param game_state Current game state (0=beginning, 1=zelda, 2=agahnim)
 * @param sprite_id Sprite ID to insert (default 0)
 * @return Pointer to newly inserted sprite
 */
absl::StatusOr<zelda3::Sprite*> InsertSprite(zelda3::Overworld* overworld,
                                             ImVec2 mouse_pos, int current_map,
                                             int game_state,
                                             uint8_t sprite_id = 0,
                                             uint8_t x_flags = 0,
                                             uint8_t y_flags = 0);

/**
 * @brief Insert a new item at the specified position
 *
 * Follows ZScream's ItemMode item insertion (ItemMode.cs:54-113):
 * - Adds new item to all_items array
 * - Calculates map position and game coordinates
 * - Sets item ID (default 0, user configures in popup)
 *
 * @param overworld Overworld data containing item arrays
 * @param mouse_pos Mouse position in canvas coordinates
 * @param current_map Current map index being edited
 * @param item_id Item ID to insert (default 0x00 - Nothing)
 * @return Pointer to newly inserted item
 */
absl::StatusOr<zelda3::OverworldItem*> InsertItem(zelda3::Overworld* overworld,
                                                  ImVec2 mouse_pos,
                                                  int current_map,
                                                  uint8_t item_id = 0);

// Construct insertion values from the authored map domain without mutating it.
// current_map identifies the physical 512-pixel screen under world_position;
// the resulting entity belongs to that screen's parent and uses parent-relative
// game coordinates. InsertItem/InsertSprite additionally require a loaded model.
absl::StatusOr<zelda3::OverworldItem> BuildOverworldItemForInsertion(
    const std::vector<zelda3::OverworldMap>& maps, ImVec2 world_position,
    int current_map, uint8_t item_id);
absl::StatusOr<zelda3::Sprite> BuildOverworldSpriteForInsertion(
    const std::vector<zelda3::OverworldMap>& maps, ImVec2 world_position,
    int current_map, uint8_t sprite_id);

/**
 * @brief Remove an item from the overworld item list by pointer identity.
 *
 * Overworld item deletion should physically erase the item entry so it no
 * longer participates in in-memory workflows and save pipelines.
 *
 * @param overworld Overworld data containing the all_items array
 * @param item_ptr Pointer to the item to remove (must point into all_items)
 * @return OkStatus on success, NotFound if pointer is not in all_items
 */
absl::Status RemoveItem(zelda3::Overworld* overworld,
                        const zelda3::OverworldItem* item_ptr);

/**
 * @brief Remove an item by value identity instead of pointer identity.
 *
 * This is safer for UI flows where selected pointers may become stale after
 * vector erases/reallocation.
 *
 * @param overworld Overworld data containing the all_items array
 * @param item_identity Snapshot identity of the item to remove
 * @return OkStatus on success, NotFound if no matching identity is present
 */
absl::Status RemoveItemByIdentity(zelda3::Overworld* overworld,
                                  const zelda3::OverworldItem& item_identity);

/**
 * @brief Find a live item by value identity.
 *
 * @param overworld Overworld data containing the all_items array
 * @param item_identity Snapshot identity to resolve
 * @return Pointer to matching item in all_items or nullptr if not found
 */
zelda3::OverworldItem* FindItemByIdentity(
    zelda3::Overworld* overworld, const zelda3::OverworldItem& item_identity);

/**
 * @brief Duplicate an existing item by identity with a positional offset.
 *
 * @param overworld Overworld data containing the all_items array
 * @param item_identity Snapshot identity of source item
 * @param offset_x Signed world-space offset in pixels
 * @param offset_y Signed world-space offset in pixels
 * @return Pointer to new duplicated item on success
 */
absl::StatusOr<zelda3::OverworldItem*> DuplicateItemByIdentity(
    zelda3::Overworld* overworld, const zelda3::OverworldItem& item_identity,
    int offset_x = 16, int offset_y = 0);

/**
 * @brief Move an item by pixel deltas with overworld bounds clamping.
 *
 * When `overworld` is non-null, re-resolves the destination screen and parent
 * area so nudges across screen/area edges keep coordinates consistent.
 *
 * @param item Item pointer to mutate
 * @param delta_x Signed world-space X delta
 * @param delta_y Signed world-space Y delta
 * @param overworld Optional overworld context for parent-area resolution
 * @return OkStatus when applied
 */
absl::Status NudgeItem(zelda3::OverworldItem* item, int delta_x, int delta_y,
                       const zelda3::Overworld* overworld = nullptr);

/**
 * @brief Find the best next item to keep selection continuity after deletion.
 *
 * Selection preference:
 * 1) Remaining items on the same map as the deleted anchor item
 * 2) Smallest world-space distance to the anchor position
 * 3) Stable first-match order as tie-breaker
 *
 * @param overworld Overworld data containing the all_items array
 * @param anchor_identity Snapshot of the deleted item's identity/position
 * @return Pointer to the best candidate in `all_items`, or nullptr if none
 */
zelda3::OverworldItem* FindNearestItemForSelection(
    zelda3::Overworld* overworld, const zelda3::OverworldItem& anchor_identity);

/**
 * @brief Helper to get parent map ID for multi-area maps
 *
 * Returns the parent map ID, handling the case where a map is its own parent.
 * Matches ZScream logic where ParentID == 255 means use current map.
 */
inline uint8_t GetParentMapId(const zelda3::OverworldMap* map,
                              int current_map) {
  if (!map) {
    return static_cast<uint8_t>(current_map);
  }
  uint8_t parent = map->parent();
  return (parent == 0xFF) ? static_cast<uint8_t>(current_map) : parent;
}

/**
 * @brief Snap position to 16x16 grid (standard entity positioning)
 */
inline ImVec2 SnapToEntityGrid(ImVec2 pos) {
  return ImVec2(static_cast<float>(static_cast<int>(pos.x / 16) * 16),
                static_cast<float>(static_cast<int>(pos.y / 16) * 16));
}

/**
 * @brief Clamp position to valid overworld bounds
 */
inline ImVec2 ClampToOverworldBounds(ImVec2 pos) {
  return ImVec2(std::clamp(pos.x, 0.0f, 4080.0f),  // 4096 - 16
                std::clamp(pos.y, 0.0f, 4080.0f));
}

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_OPERATIONS_H
