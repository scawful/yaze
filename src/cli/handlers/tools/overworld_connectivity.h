#ifndef YAZE_CLI_HANDLERS_TOOLS_OVERWORLD_CONNECTIVITY_H
#define YAZE_CLI_HANDLERS_TOOLS_OVERWORLD_CONNECTIVITY_H

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "cli/handlers/tools/diagnostic_types.h"
#include "rom/rom.h"

namespace yaze::cli {

struct AreaBounds {
  int parent = 0;
  int width = 32;
  int height = 32;
};

struct EndpointSample {
  std::string kind;
  int index = 0;
  int id = 0;
  int map_id = 0;
  int tile_x = 0;
  int tile_y = 0;
  int room_id = -1;
  bool deleted = false;
  bool empty = false;
};

struct TileSample {
  bool present = false;
  uint8_t type = 0;
};

using AreaBoundsLookup = std::function<AreaBounds(int map_id)>;
using TileTypeLookup =
    std::function<TileSample(int map_id, int tile_x, int tile_y)>;

bool EndpointOutOfBounds(const EndpointSample& endpoint,
                         const AreaBounds& area);
bool Tile8QuadrantLeaks(const std::array<uint8_t, 4>& quadrant_types);
bool DoorwayApproachBlocked(uint8_t doorway, uint8_t approach);

// Geometry, parent, round-trip, and optional tile checks. `tiles` and
// `quadrants` may be empty; those checks are skipped when they are.
void AppendConnectivityFindings(
    const std::vector<EndpointSample>& exits,
    const std::vector<EndpointSample>& entrances, const AreaBoundsLookup& areas,
    const TileTypeLookup* tiles,
    const std::vector<std::array<uint8_t, 4>>* tile16_quadrants,
    const std::function<bool(int map_a, int map_b, int edge)>* edge_blocked,
    DiagnosticReport& report);

// Read exit and entrance tables. Empty all-zero rows are marked empty.
absl::Status LoadEndpointSamples(Rom* rom, std::vector<EndpointSample>* exits,
                                 std::vector<EndpointSample>* entrances,
                                 AreaBoundsLookup* areas);

}  // namespace yaze::cli

#endif  // YAZE_CLI_HANDLERS_TOOLS_OVERWORLD_CONNECTIVITY_H
