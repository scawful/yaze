#ifndef YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_MAP_DIFF_COMMANDS_H_
#define YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_MAP_DIFF_COMMANDS_H_

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "cli/service/resources/command_handler.h"

namespace yaze::cli::handlers {

// One Tile16 cell that differs. x and y are 16px cells inside the 32x32
// screen (0-31).
struct MapDiffTileChange {
  int x = 0;
  int y = 0;
  int before = 0;
  int after = 0;
};

// Compares two row-major Tile16 grids of the same width. A cell missing from
// one grid is skipped. Results are sorted by y, then x.
std::vector<MapDiffTileChange> DiffTile16Grids(
    const std::vector<uint16_t>& before, const std::vector<uint16_t>& after,
    int width);

// One placed overworld entity: a sprite, entrance, hole, exit or item.
// x and y are 16px cells relative to the top-left of the map the entity is
// stored on.
struct MapDiffEntity {
  std::string kind;  // "sprite", "entrance", "hole", "exit" or "item"
  int id = 0;        // sprite ID, entrance ID, exit room ID or item ID
  int id_width = 2;  // hex digits printed for the ID
  int x = 0;
  int y = 0;
  // Other compared fields as one printable string (exit player position and
  // door types, item layer). Empty when the kind has none.
  std::string detail;
  std::string name;  // label for sprites and items; never compared
};

struct MapDiffEntityRef {
  int index = 0;  // position in the map's list
  MapDiffEntity entity;
};

struct MapDiffEntityChange {
  MapDiffEntityRef before;
  MapDiffEntityRef after;
};

struct MapDiffEntityResult {
  int before_count = 0;
  int after_count = 0;
  std::vector<MapDiffEntityRef> added;
  std::vector<MapDiffEntityRef> removed;
  // Same kind and ID; x or y differ.
  std::vector<MapDiffEntityChange> moved;
  // Same kind, ID, x and y; detail differs.
  std::vector<MapDiffEntityChange> changed;

  bool HasChanges() const;
};

// Pure diff of two entity lists. Ambiguous matches (two or more candidates on
// either side) are reported as removed and added, never as moved.
MapDiffEntityResult DiffMapEntities(const std::vector<MapDiffEntity>& before,
                                    const std::vector<MapDiffEntity>& after);

constexpr int kMapDiffSpriteStates = 3;
constexpr int kMapDiffScreenTiles = 32;

// Everything overworld-map-diff compares for one 32x32 screen.
struct MapDiffSnapshot {
  int map_id = 0;
  bool present = true;          // false: the ROM has no such map
  int parent = 0;               // the area this screen belongs to
  std::vector<uint16_t> tiles;  // 32*32, indexed y*32+x; empty when absent
  // Active Tile16 bank tag when a dedicated per-world bank (OOST v1) is active,
  // or empty on legacy/shared-bank ROMs.
  std::string tile16_bank;
  // Why the Tile16 cells could not be read; empty when they were.
  std::string tile_error;
  // Sprites stored on this map ID, per game state (0 beginning, 1 first
  // part, 2 second part). Sprites of a large area are stored on its parent.
  std::array<std::vector<MapDiffEntity>, kMapDiffSpriteStates> sprites;
  std::vector<MapDiffEntity> entrances;  // entrances, then holes
  std::vector<MapDiffEntity> exits;
  std::vector<MapDiffEntity> items;
};

struct MapDiffResult {
  int map_id = 0;
  bool before_present = true;
  bool after_present = true;
  int parent_before = 0;
  int parent_after = 0;
  std::string tile16_bank_before;
  std::string tile16_bank_after;
  std::vector<MapDiffTileChange> tiles;
  // Set when the Tile16 cells of either ROM could not be read. The cells are
  // then not compared, and the diff says so instead of reporting "no change".
  std::string tile_note;
  std::array<MapDiffEntityResult, kMapDiffSpriteStates> sprites;
  MapDiffEntityResult entrances;
  MapDiffEntityResult exits;
  MapDiffEntityResult items;

  bool HasSpriteChanges() const;
  bool HasChanges() const;
  // Changed categories in a fixed order: presence, area, tile16, sprites,
  // entrances, exits, items.
  std::vector<std::string> ChangedCategories() const;
};

MapDiffResult DiffMapSnapshots(const MapDiffSnapshot& before,
                               const MapDiffSnapshot& after);

// Every map of two loaded ROMs, compared the way overworld-map-diff --all
// compares them. Both ROMs must already share one page Tile16 setting.
struct OverworldComparison {
  std::vector<MapDiffResult> maps;  // index == map id
  // Cells per map whose Tile16 ID is the same in both ROMs while the Tile16
  // it names is built from different 8x8 tiles, palettes or flips. The map
  // comparison itself only reads IDs, so it calls such a map unchanged.
  std::map<int, int> redrawn_cells;
};
absl::StatusOr<OverworldComparison> CompareOverworlds(Rom* before, Rom* after);

// One plain sentence per change, in a fixed order.
std::vector<std::string> MapDiffSentences(const MapDiffResult& diff);

// Facts a reader needs to interpret the diff, not changes: Tile16 cells that
// could not be compared, and the parent map that holds this screen's sprites.
std::vector<std::string> MapDiffNotes(const MapDiffResult& diff);

// Stable JSON object for one map (keys in a fixed order, arrays sorted by
// position or list index).
std::string MapDiffJson(const MapDiffResult& diff);

// Name of a sprite game state as overworld-list-sprites prints it.
std::string MapDiffStateName(int state);

/**
 * @brief Compare overworld maps between two ROMs: Tile16 cells, sprites per
 * game state, entrances, holes, exits and items.
 */
class OverworldMapDiffCommandHandler : public resources::CommandHandler {
 public:
  std::string GetName() const override { return "overworld-map-diff"; }
  std::string GetDescription() const {
    return "Compare overworld maps between a ROM and a baseline ROM: Tile16 "
           "cells, sprites per game state, entrances, exits and items";
  }
  std::string GetUsage() const override {
    return "overworld-map-diff --baseline <before.sfc> [--map <hex id> "
           "[--include-children]] "
           "[--maps <hex id,...>] [--all] [--format <json|text>]";
  }
  std::string GetDefaultFormat() const override { return "text"; }
  // No title: text mode prints only the change sentences.
  std::string GetOutputTitle() const override { return ""; }

  absl::Status ValidateArgs(const resources::ArgumentParser& parser) override;

  absl::Status Execute(Rom* rom, const resources::ArgumentParser& parser,
                       resources::OutputFormatter& formatter) override;
};

}  // namespace yaze::cli::handlers

#endif  // YAZE_SRC_CLI_HANDLERS_GAME_OVERWORLD_MAP_DIFF_COMMANDS_H_
