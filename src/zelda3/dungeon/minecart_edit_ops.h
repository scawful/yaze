#ifndef YAZE_ZELDA3_DUNGEON_MINECART_EDIT_OPS_H_
#define YAZE_ZELDA3_DUNGEON_MINECART_EDIT_OPS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/minecart_route_model.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::zelda3 {

class Room;

struct MinecartDockEditPlan {
  int room_id = 0;
  int route_id = 0;
  int tile_x = 0;
  int tile_y = 0;
  uint8_t stop_tile = 0;
  std::vector<Sprite> sprites_after;
  CustomCollisionMap collision_after;
  std::vector<std::string> warnings;
};

struct MinecartDockCandidate {
  int tile_x = 0;
  int tile_y = 0;
  uint8_t inferred_stop_tile = 0;
  bool current_dock = false;
};

// Attaches a return dock (`$A3` with `subtype == route_id` and stop `$B7..$BA`)
// to an already-active passenger route without altering the route's start table.
absl::StatusOr<MinecartDockEditPlan> PlanAttachReturnDock(
    const Room& room, int tile_x, int tile_y, int route_id, uint8_t stop_tile,
    std::span<const MinecartTrackStart> starts,
    const MinecartNetworkModel* network = nullptr);

// Require one valid start row and, in its room, a unique physical home.
bool HasConsistentDockStart(const Room& room,
                            std::span<const MinecartTrackStart> starts,
                            int route_id);

// Check the other room once at commit. A materialized shell alone does not
// establish that its sprite list has been read.
absl::Status ValidateRemoteDockHome(Rom& rom, const MinecartTrackStart& start,
                                    const Room* authored = nullptr);

// Moves an existing non-home return dock in `room` from `(source_tile_x,
// source_tile_y)` to `(dest_tile_x, dest_tile_y)` while keeping sprite list
// order intact, clearing the old stop override, and stamping `dest_stop_tile`.
absl::StatusOr<MinecartDockEditPlan> PlanMoveReturnDock(
    const Room& room, int source_tile_x, int source_tile_y, int dest_tile_x,
    int dest_tile_y, int route_id, uint8_t dest_stop_tile,
    std::span<const MinecartTrackStart> starts,
    const MinecartNetworkModel* network = nullptr);

// Enumerates valid 16px-aligned rail cells in `room` suitable for placing or
// moving a return dock, along with their inferred `$B7..$BA` stop tiles.
std::vector<MinecartDockCandidate> FindCandidateReturnDockCells(
    const Room& room, int route_id, int current_x = -1, int current_y = -1);

enum class RailStrokeStyle : uint8_t {
  kFloor = 0,
  kPit = 1,
};

enum class RailCrossingPolicy : uint8_t {
  kAskAmbiguous = 0,
  kJunction = 1,
  kSeparateFloor = 2,
};

struct RailStrokePlan {
  int room_id = 0;
  std::vector<RoomObject> objects_after;
  CustomCollisionMap collision_after;
  std::vector<std::pair<int, int>> touched_cells;
  std::vector<std::pair<int, int>> ambiguous_crossings;
  std::vector<std::string> warnings;
};

// Plans a single-gesture rail centerline stroke over 16px-aligned `(tile_x,
// tile_y)` points. Preserves all unrelated objects and manual collision outside
// the stroke footprint, and reports ambiguous crossings instead of silently
// flattening existing turnouts when `crossing_policy == kAskAmbiguous`.
absl::StatusOr<RailStrokePlan> PlanRailCenterlineStroke(
    const Room& room, std::span<const std::pair<int, int>> centerline_tiles,
    RailStrokeStyle style = RailStrokeStyle::kFloor,
    RailCrossingPolicy crossing_policy = RailCrossingPolicy::kAskAmbiguous,
    bool cap_endpoints = false);

struct SwitchChannelChangePreview {
  int old_channel = 0;
  int new_channel = 0;
  std::vector<int> affected_rooms;
  int levers_in_old_channel = 0;
  int tracks_in_old_channel = 0;
  int levers_in_new_channel = 0;
  int tracks_in_new_channel = 0;
  std::vector<std::string> warnings;
};

SwitchChannelChangePreview PreviewSwitchChannelChange(
    const MinecartNetworkModel& network, int room_id, int tile_x, int tile_y,
    int new_channel);

// Updates the switch channel (subtype `0..31`) on a `$AF` lever or `$B0` switch
// track sprite in place, validating against duplicate `$AF` levers per room.
absl::StatusOr<std::vector<Sprite>> PlanSetSpriteSwitchChannel(
    const Room& room, size_t sprite_index, int new_channel);

// One custom-collision rail cell rewritten to a new rail behavior, e.g. a
// curated corner promoted to a SwitchTrack junction ($D0-$D3).
struct TrackCellEditPlan {
  int room_id = 0;
  int tile_x = 0;
  int tile_y = 0;
  uint8_t old_value = 0;
  bool old_override = false;
  uint8_t new_value = 0;
  bool changed = false;
  // Ports of drawn track objects (0x31, 0x32 T-junctions, 0x57-0x5A) that
  // cover the cell; 0 when the cell is rail only through custom collision.
  uint8_t drawn_ports = 0;
  // Ports the new behavior exposes (both states for a switch).
  uint8_t required_ports = 0;
  // Required ports whose neighboring rail accepts the connection.
  uint8_t connected_ports = 0;
  // Switch tiles only: a $B0 SwitchTrack sprite sits on this 16px cell.
  bool switch_track_sprite = false;
  CustomCollisionMap collision_after;
  std::vector<std::string> warnings;
};

// Converts a requested corner to its switch ($B2->$D0, $B3->$D1, $B4->$D2,
// $B5->$D3); returns 0 for any other value.
uint8_t MinecartSwitchForCorner(uint8_t corner_tile);

// Plans a single-cell rail behavior edit against `room.custom_collision()`.
// Only `(tile_x, tile_y)` changes in `collision_after`; every other override
// (stops, corners, explicit floor) is carried over byte for byte. Refuses
// cells outside the 64x64 grid, cells that are neither drawn track nor a rail
// override, stop cells ($B7-$BA, owned by the dock tools) and targets outside
// $B0-$B6/$BB-$BE/$D0-$D3. Missing legs and a missing $B0 sprite are warnings:
// the behavior is still written so a later leg or sprite edit can complete it.
// Room objects, sprites and custom collision must already be loaded.
absl::StatusOr<TrackCellEditPlan> PlanSetTrackCell(const Room& room, int tile_x,
                                                   int tile_y,
                                                   uint8_t new_value);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_MINECART_EDIT_OPS_H_
