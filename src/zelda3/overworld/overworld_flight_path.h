#ifndef YAZE_ZELDA3_OVERWORLD_OVERWORLD_FLIGHT_PATH_H_
#define YAZE_ZELDA3_OVERWORLD_OVERWORLD_FLIGHT_PATH_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/span.h"

namespace yaze::zelda3 {

class Overworld;

inline constexpr int kFlightPathSchemaVersion = 1;
inline constexpr int kDefaultFlightPathLegsPerSpot = 3;
inline constexpr int kMaxFlightPathSpots = 16;
inline constexpr int kMaxFlightPathCoord = 0x0FFF;
inline constexpr int kMaxFlightPathMapId = 0xBF;
inline constexpr uint16_t kDefaultFlightPathSramBank = 0x7EF3;
inline constexpr uint8_t kDefaultFlightPathAnchorSpriteId = 0x07;

// Directional drag bias codes used by overworld sprite-drag flight routines:
// 0 = up, 1 = down, 2 = left, 3 = right.
enum class FlightDragDirection : uint8_t {
  kUp = 0,
  kDown = 1,
  kLeft = 2,
  kRight = 3,
};

const char* FlightDragDirectionName(uint8_t drag_dir);

// One constant-velocity flight segment driven by 65816 Sprite_Move fixed-point
// kinematics (speed in 1/16 px per frame, duration in frames).
struct FlightPathLeg {
  int8_t x_speed = 0;    // Signed 8-bit [-128, 127], 1/16 px/frame
  int8_t y_speed = 0;    // Signed 8-bit [-128, 127], 1/16 px/frame
  uint8_t timer = 0;     // Unsigned 8-bit [0, 255] frames
  uint8_t drag_dir = 0;  // [0, 3]: 0=Up, 1=Down, 2=Left, 3=Right

  bool operator==(const FlightPathLeg& other) const = default;
};

// One authored overworld flight-path origin spot and its flight legs.
struct FlightPathSpot {
  int index = 0;
  std::string name;
  uint8_t parent_map = 0;  // Owning overworld area/parent map ID (0x00..0xBF)
  uint8_t sram_low = 0;    // Low byte of progress flag under sram_bank
  int home_x = 0;          // World-local pixel X [0, 4095]
  int home_y = 0;          // World-local pixel Y [0, 4095]
  std::vector<FlightPathLeg> legs;

  bool operator==(const FlightPathSpot& other) const = default;
};

// Full project-scoped overworld flight-path dataset.
struct OverworldFlightPathData {
  int schema_version = kFlightPathSchemaVersion;
  int legs_per_spot = kDefaultFlightPathLegsPerSpot;
  uint16_t sram_bank = kDefaultFlightPathSramBank;
  std::vector<FlightPathSpot> spots;

  bool operator==(const OverworldFlightPathData& other) const = default;
};

struct FlightPoint {
  int x = 0;
  int y = 0;

  bool operator==(const FlightPoint& other) const = default;
};

struct FlightLegTrace {
  int leg_index = 0;
  FlightPoint start;
  FlightPoint end;
  int dx = 0;
  int dy = 0;
  int frames = 0;
  uint8_t drag_dir = 0;
  uint8_t end_x_round = 0;
  uint8_t end_y_round = 0;
};

struct FlightTrajectory {
  FlightPoint home;
  FlightPoint landing;
  int total_dx = 0;
  int total_dy = 0;
  int total_frames = 0;
  // Waypoints along the simulated path:
  // waypoints[0] == home, waypoints[k + 1] == end of leg k.
  std::vector<FlightPoint> waypoints;
  std::vector<FlightLegTrace> leg_traces;
  // Set if any leg has timer == 0 with non-zero velocity: on 65816 hardware,
  // a post-move timer check still executes 1 velocity step when timer == 0.
  bool has_zero_timer_velocity_quirk = false;
};

enum class FlightLandingVerdict : uint8_t {
  kWalkable = 0,
  kShallowWater = 1,
  kBlockedSolid = 2,
  kBlockedDeepWater = 3,
  kBlockedPit = 4,
  kBlockedLedge = 5,
  kBlockedInteractive = 6,
  kOutOfBounds = 7,
  kUnavailable = 8,
};

const char* FlightLandingVerdictName(FlightLandingVerdict verdict);

struct FlightLandingReport {
  FlightLandingVerdict verdict = FlightLandingVerdict::kUnavailable;
  int world = 0;           // 0=Light, 1=Dark, 2=Special
  int target_map_id = -1;  // Physical map ID (0x00..0xBF)
  int local_tile_x = -1;   // 0..31 within physical map
  int local_tile_y = -1;   // 0..31 within physical map
  int world_tile_x = -1;   // 0..255 within world
  int world_tile_y = -1;   // 0..255 within world
  uint16_t tile16_id = 0xFFFF;
  std::array<uint8_t, 4> quadrant_tile_types = {0, 0, 0, 0};
  uint8_t primary_tile_type = 0;
  std::string summary;

  bool IsSafeLanding() const {
    return verdict == FlightLandingVerdict::kWalkable ||
           verdict == FlightLandingVerdict::kShallowWater;
  }
};

struct FlightPathAnchorSpriteMatch {
  bool present = false;
  bool exact_aligned = false;
  int sprite_index = -1;
  int sprite_x = 0;
  int sprite_y = 0;
  int delta_x = 0;
  int delta_y = 0;
};

struct FlightPathSpriteSyncReport {
  uint8_t sprite_id = kDefaultFlightPathAnchorSpriteId;
  int expected_parent_map = 0;
  int physical_map_id = 0;
  int target_x = 0;                    // 16px-aligned home_x
  int target_y = 0;                    // 16px-aligned home_y
  FlightPathAnchorSpriteMatch phase1;  // Story phase 1 (state 1)
  FlightPathAnchorSpriteMatch phase2;  // Story phase 2 (state 2)

  bool BothPresent() const { return phase1.present && phase2.present; }
  bool BothAligned() const {
    return phase1.exact_aligned && phase2.exact_aligned;
  }
};

// Validates all schema, range, indexing, and uniqueness constraints.
absl::Status ValidateFlightPathData(const OverworldFlightPathData& data);

// Parses and validates a flight-path JSON document.
absl::StatusOr<OverworldFlightPathData> ParseFlightPathsJson(
    std::string_view json_text);

// Validates and serializes a flight-path dataset as canonical 2-space JSON.
absl::StatusOr<std::string> SerializeFlightPathsJson(
    const OverworldFlightPathData& data);

// Reads and validates flight-path JSON from disk.
absl::StatusOr<OverworldFlightPathData> LoadFlightPathsFromFile(
    const std::filesystem::path& path);

// Validates and atomically writes flight-path JSON to disk.
absl::Status SaveFlightPathsToFile(const std::filesystem::path& path,
                                   const OverworldFlightPathData& data);

// Simulates exact 65816 Sprite_MoveHoriz/Sprite_MoveVert subpixel accumulation
// across all legs of a flight spot.
FlightTrajectory SimulateFlightTrajectory(const FlightPathSpot& spot);

// Derives the dominant 4-way drag direction (0=Up, 1=Down, 2=Left, 3=Right).
uint8_t ComputeFlightDragDir(int dx, int dy, uint8_t fallback = 0);

// Inverse-fits integer 65816 flight legs (x_speed, y_speed, timer, drag_dir)
// to a sequence of target waypoint coordinates starting from (home_x, home_y).
std::vector<FlightPathLeg> FitLegsToWaypoints(
    int home_x, int home_y, absl::Span<const FlightPoint> waypoints,
    int legs_per_spot = kDefaultFlightPathLegsPerSpot);

// Evaluates terrain walkability at world pixel coordinates (end_x, end_y) in
// `world` (0=Light, 1=Dark, 2=Special).
FlightLandingReport ValidateLandingTile(const Overworld& overworld, int end_x,
                                        int end_y, int world = 0);

// Simulates `spot` and validates its landing tile in the spot's world.
FlightLandingReport ValidateSpotLanding(const Overworld& overworld,
                                        const FlightPathSpot& spot);

// Inspects paired anchor sprites (default ID $07) on Phase 1 and Phase 2 for
// `spot`, matching sprites on the spot's parent map within 3 tiles (48px).
FlightPathSpriteSyncReport InspectFlightPathAnchorSprites(
    const Overworld& overworld, const FlightPathSpot& spot,
    uint8_t sprite_id = kDefaultFlightPathAnchorSpriteId);

// Returns an unused sram_low byte (starting from preferred_start) for a new spot.
uint8_t FindNextAvailableSramLow(const OverworldFlightPathData& data,
                                 uint8_t preferred_start = 0xC0);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_OVERWORLD_FLIGHT_PATH_H_
