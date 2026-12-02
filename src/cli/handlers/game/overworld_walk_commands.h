#ifndef YAZE_CLI_HANDLERS_GAME_OVERWORLD_WALK_COMMANDS_H_
#define YAZE_CLI_HANDLERS_GAME_OVERWORLD_WALK_COMMANDS_H_

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "cli/service/resources/command_handler.h"

namespace yaze {
namespace cli {

// A tile8-cell grid for one overworld area. Each cell holds a class:
// 0 = blocked, 1 = walkable, 2 = bush (walkable only when bushes count).
struct WalkGrid {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> cells;  // row-major [y * width + x]
};

inline constexpr uint8_t kWalkBlocked = 0;
inline constexpr uint8_t kWalkOpen = 1;
inline constexpr uint8_t kWalkBush = 2;

// One 4-connected walkable component. Edge ranges are in tile16 units along
// the area edge ({-1,-1} when the component does not touch that edge), and
// `edge_runs_tile8` preserves every disjoint inclusive contact run in
// parent-area-local tile8 units (x on N/S, y on W/E; corners count on both
// applicable sides).
struct WalkComponent {
  int id = 0;
  int cells = 0;
  int min_x = 0;
  int min_y = 0;
  int max_x = 0;
  int max_y = 0;
  // Order: north, south, west, east.
  std::array<std::array<int, 2>, 4> edge_tile16{
      {{-1, -1}, {-1, -1}, {-1, -1}, {-1, -1}}};
  std::array<std::vector<std::array<int, 2>>, 4> edge_runs_tile8{};
};

struct WalkFloodResult {
  // Component id per cell, -1 for blocked cells.
  std::vector<int> labels;
  // Every component, ids in row-major order of each component's first cell.
  std::vector<WalkComponent> components;
};

// Labels 4-connected components of open cells (and bush cells when
// `allow_bush`). Deterministic: ids follow the row-major first cell.
WalkFloodResult FloodWalkComponents(const WalkGrid& grid, bool allow_bush);

// Component ids touching a tile16 at (tile_x, tile_y): its own 4 cells first,
// then the 8 cells just outside it. Sorted, unique.
std::vector<int> WalkComponentsAtTile16(const WalkFloodResult& flood,
                                        const WalkGrid& grid, int tile_x,
                                        int tile_y);

namespace handlers {

/**
 * overworld-walk: flood the walkable tile8 cells of one overworld area
 * (small, large, wide or tall) and report which components reach the area
 * edges, its entrances/exits/holes, and caller-named points. Read only.
 */
class OverworldWalkCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-walk"; }
  std::string GetUsage() const override {
    return "overworld-walk --map=<hex> [--walkable=00,22,48,64,65] "
           "[--bushes] [--min-cells=40] [--points=<file.json|json>] "
           "[--from=<name,...>] [--png=<out.png>]";
  }
  Descriptor Describe() const override;
  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;
  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
  absl::Status ExecuteWithContext(
      Rom* rom, const resources::ArgumentParser& parser,
      resources::OutputFormatter& formatter,
      const resources::CommandInvocationContext& invocation_context) override;
  std::string GetDefaultFormat() const override { return "json"; }
  std::string GetOutputTitle() const override { return "Overworld Walk"; }
};

}  // namespace handlers
}  // namespace cli
}  // namespace yaze

#endif  // YAZE_CLI_HANDLERS_GAME_OVERWORLD_WALK_COMMANDS_H_
