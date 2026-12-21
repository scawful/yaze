#ifndef YAZE_ZELDA3_DUNGEON_MINECART_ROUTE_MODEL_H_
#define YAZE_ZELDA3_DUNGEON_MINECART_ROUTE_MODEL_H_

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/minecart_audit.h"
#include "zelda3/dungeon/minecart_object_semantics.h"

namespace yaze {
class Rom;
namespace zelda3 {

class Room;

inline constexpr int kMinecartTrackSlotCount = 32;
inline constexpr int kMinecartSpriteId = 0xA3;
inline constexpr int kMinecartLeverSpriteId = 0xAF;
inline constexpr int kMinecartSwitchTrackSpriteId = 0xB0;
inline constexpr int kMinecartTrackObjectId = 0x31;
inline constexpr int kMinecartTJunctionObjectId = 0x32;
inline constexpr int kMinecartLooseRubbleObjectId = 0x6E;
inline constexpr int kMinecartLooseRubbleSubtype = 2;
inline constexpr int kMaxRoomInteractiveSlots = 16;

struct MinecartTrackStart {
  int id = 0;
  int room_id = 0;
  int start_x = 0;
  int start_y = 0;

  bool operator==(const MinecartTrackStart&) const = default;
};

// Converts world-space start-table coordinates to room-local 8px tile coords.
std::optional<std::pair<int, int>> MinecartStartLocalTileCoords(
    const MinecartTrackStart& start);

// Parses the 32-entry `.TrackStartingRooms`, `.TrackStartingX`, and
// `.TrackStartingY` tables from an assembly source file. Supports both flat
// 32-word tables and the `if !ENABLE_MINECART_PLANNED_TRACK_TABLE == 1` branch.
absl::StatusOr<std::vector<MinecartTrackStart>> ParseMinecartStartTableFromAsm(
    std::string_view asm_bytes);

enum class MinecartDockRole : uint8_t {
  kHome = 0,
  kReturn = 1,
  kStandalone = 2,
  kUnassigned = 3,
};

const char* MinecartDockRoleName(MinecartDockRole role);

struct MinecartDockInfo {
  int room_id = 0;
  size_t sprite_index = 0;
  int route_id = 0;
  int tile_x = 0;
  int tile_y = 0;
  int layer = 0;
  uint8_t stop_tile = 0;
  uint8_t depart_dir = kMinecartDirNone;
  MinecartDockRole role = MinecartDockRole::kUnassigned;
  bool has_valid_stop = false;
};

struct MinecartSwitchLeverInfo {
  int room_id = 0;
  size_t sprite_index = 0;
  int channel = 0;
  int tile_x = 0;
  int tile_y = 0;
  int layer = 0;
};

struct MinecartSwitchTrackInfo {
  int room_id = 0;
  size_t sprite_index = 0;
  int channel = 0;
  int tile_x = 0;
  int tile_y = 0;
  int layer = 0;
  uint8_t switch_tile = 0;
  uint8_t state0_ports = kMinecartDirNone;
  uint8_t state1_ports = kMinecartDirNone;
  bool has_valid_switch_tile = false;
};

struct MinecartRoadblockInfo {
  int room_id = 0;
  size_t object_index = 0;
  int object_id = 0;
  int subtype = 0;
  int tile_x = 0;
  int tile_y = 0;
  int width = 2;
  int height = 2;
  int layer = 0;
  bool is_registered_rubble = false;
  int interactive_slot_index = -1;
};

struct MinecartRoomEdgeJoin {
  int from_room = 0;
  int to_room = -1;
  uint8_t dir = kMinecartDirNone;
  int tile_x = 0;
  int tile_y = 0;
  int neighbor_tile_x = 0;
  int neighbor_tile_y = 0;
  bool compatible = false;
};

struct MinecartRoomRouteView {
  int room_id = 0;
  bool has_custom_collision = false;
  // Derived runtime rail tile map per floor (0 = upper, 1 = lower), merging
  // custom collision overrides on top of visual rail semantics.
  std::array<uint8_t, 64 * 64> rail_tiles_floor0{};
  std::array<uint8_t, 64 * 64> rail_tiles_floor1{};
  // Floor-0 cells blocked by solid non-rubble decorative room objects.
  std::array<bool, 64 * 64> solid_decor_floor0{};
  // True when cell (x, y) is a custom collision override.
  CustomCollisionMap custom_collision;
  std::vector<MinecartDockInfo> docks;
  std::vector<MinecartSwitchLeverInfo> levers;
  std::vector<MinecartSwitchTrackInfo> switch_tracks;
  std::vector<MinecartRoadblockInfo> roadblocks;
  std::vector<MinecartRoomEdgeJoin> edge_joins;
  int interactive_slot_count = 0;

  uint8_t RailTileAt(int tile_x, int tile_y, int floor = 0) const;
};

struct MinecartRouteSummary {
  int route_id = 0;
  std::optional<MinecartDockInfo> home_dock;
  std::vector<MinecartDockInfo> return_docks;
  std::vector<int> connected_rooms;
  std::vector<int> competing_route_ids;
  std::vector<int> missing_restoration_rooms;
  // (room, object index) for wheel contacts with no same-route placement.
  std::set<std::pair<int, size_t>> missing_restoration_rubble;
};

struct MinecartChannelSummary {
  int channel = 0;
  std::vector<MinecartSwitchLeverInfo> levers;
  std::vector<MinecartSwitchTrackInfo> tracks;
  std::vector<int> affected_rooms;
};

struct MinecartNetworkModel {
  std::vector<MinecartTrackStart> starts;
  std::map<int, MinecartRoomRouteView> rooms;
  std::map<int, MinecartRouteSummary> routes;
  std::map<int, MinecartChannelSummary> channels;
  std::vector<MinecartAuditFinding> network_findings;

  const MinecartRoomRouteView* FindRoom(int room_id) const;
  const MinecartRouteSummary* FindRoute(int route_id) const;
  const MinecartChannelSummary* FindChannel(int channel) const;
};

MinecartRoomInput BuildMinecartRoomInputFromRoom(const Room& room);

std::vector<MinecartRoomInput> BuildMinecartRoomInputsFromRom(
    Rom* rom, const std::vector<int>& room_ids);

MinecartNetworkModel BuildMinecartNetworkModel(
    const std::vector<MinecartRoomInput>& room_inputs,
    std::span<const MinecartTrackStart> starts = {},
    const MinecartAuditOptions& options = {});

// Returns the two port masks for a switch tile (state0=Off, state1=On).
std::pair<uint8_t, uint8_t> MinecartSwitchTileStatePorts(uint8_t switch_tile);

// Resolves outgoing direction when a cart moving `travel_dir` hits a switch
// tile in state `switch_on`. Returns `travel_dir` when passing straight.
uint8_t ResolveMinecartSwitchExitDir(uint8_t switch_tile, uint8_t travel_dir,
                                     bool switch_on);

// Resolves outgoing direction when a cart moving `travel_dir` hits corner
// `tile` ($B2-$B5). Returns `kMinecartDirNone` if the corner cannot be entered
// from that heading.
uint8_t ResolveMinecartCornerExitDir(uint8_t corner_tile, uint8_t travel_dir);

enum class RubbleSimState : uint8_t {
  kIntact = 0,
  kCracked = 1,
  kCleared = 2,
};

struct MinecartRideTraceOptions {
  int start_room_id = 0;
  int start_tile_x = 0;
  int start_tile_y = 0;
  uint8_t start_dir = kMinecartDirNone;
  int start_floor = 0;
  int route_id = -1;
  uint32_t switch_channel_mask = 0;
  // Map of (room_id, object_index) -> simulated rubble state.
  std::map<std::pair<int, size_t>, RubbleSimState> rubble_states;
  int max_steps = 512;
  // Optional D-pad choice on a manual junction, never serialized.
  int turn_room = -1;
  int turn_x = -1;
  int turn_y = -1;
  uint8_t turn_dir = kMinecartDirNone;
};

struct MinecartRideStep {
  int room_id = 0;
  int tile_x = 0;
  int tile_y = 0;
  uint8_t dir = kMinecartDirNone;
  int floor = 0;
  uint8_t rail_tile = 0;
};

enum class MinecartRideOutcome : uint8_t {
  kReachedDock = 0,
  kBlockedByRubble = 1,
  kBlockedByCart = 2,
  kBlockedByDecorativeArt = 3,
  kWrongFacingStop = 4,
  kDerailOrDeadEnd = 5,
  kLoop = 6,
  kStepLimit = 7,
};

const char* MinecartRideOutcomeName(MinecartRideOutcome outcome);

struct MinecartRideIssue {
  std::string code;
  MinecartAuditSeverity severity = MinecartAuditSeverity::kError;
  int room_id = -1;
  int tile_x = -1;
  int tile_y = -1;
  std::string message;
};

struct MinecartRideTraceResult {
  std::vector<MinecartRideStep> steps;
  MinecartRideOutcome outcome = MinecartRideOutcome::kDerailOrDeadEnd;
  int end_room_id = 0;
  int end_tile_x = 0;
  int end_tile_y = 0;
  uint8_t end_dir = kMinecartDirNone;
  int end_floor = 0;
  std::optional<MinecartRoadblockInfo> blocking_rubble;
  std::vector<MinecartRideIssue> issues;
};

MinecartRideTraceResult TraceMinecartRide(const MinecartNetworkModel& model,
                                          const MinecartRideTraceOptions& opts);

// Traces both switch states (Off and On) for a switch track at (tile_x,
// tile_y) when approached moving `travel_dir`.
std::pair<MinecartRideTraceResult, MinecartRideTraceResult>
TraceSwitchTrackBranches(const MinecartNetworkModel& model, int room_id,
                         int tile_x, int tile_y, uint8_t travel_dir,
                         int route_id = -1);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_DUNGEON_MINECART_ROUTE_MODEL_H_
