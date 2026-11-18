#ifndef YAZE_APP_EDITOR_OVERWORLD_USAGE_STATISTICS_CARD_H_
#define YAZE_APP_EDITOR_OVERWORLD_USAGE_STATISTICS_CARD_H_

#include <functional>
#include <optional>
#include <string>

#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile_abstraction_catalog.h"
#include "zelda3/overworld/tile_connection_graph.h"

namespace yaze::editor {

// Optional editor integration supplied by UsageStatisticsPanel so this card
// can reflect and select the active Tile16 without coupling to OverworldEditor.
struct UsageStatisticsActions {
  int current_map_id = 0;
  int current_tile16_id = 0;
  std::function<void(int)> select_tile16;
};

class UsageStatisticsCard {
 public:
  explicit UsageStatisticsCard(zelda3::Overworld* overworld);
  ~UsageStatisticsCard() = default;

  void Draw(bool* p_open = nullptr,
            const UsageStatisticsActions* actions = nullptr);

 private:
  void DrawUsageGrid();
  void DrawUsageStates();
  void DrawAbstractionCatalogTab(const UsageStatisticsActions* actions);
  void DrawTileConnectionsTab(const UsageStatisticsActions* actions);
  void RefreshCatalog();
  void RefreshConnections(int map_id, uint16_t tile_id,
                          zelda3::CardinalDir dir);

  zelda3::Overworld* overworld_;

  // Cached L0-L4 catalog state (rebuilt on demand / map-inventory change).
  std::optional<zelda3::TileAbstractionCatalog> catalog_;
  std::string catalog_error_;
  const zelda3::Overworld* catalog_overworld_ = nullptr;
  int catalog_map_count_ = -1;
  int catalog_level_ = 2;           // 0=L0, 1=L1, 2=L2, 3=L3, 4=L4
  int catalog_status_filter_ = -1;  // -1 = all
  bool catalog_current_map_only_ = false;
  char catalog_search_buf_[64] = {};
  char presets_path_buf_[256] = {};

  // Cached Tile8 directional connection state.
  std::optional<zelda3::TileConnectionQueryResult> connections_;
  std::string connections_error_;
  const zelda3::Overworld* connections_overworld_ = nullptr;
  int connections_map_id_ = -1;
  int connections_tile_id_ = -1;
  zelda3::CardinalDir connections_dir_ = zelda3::CardinalDir::kSouth;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_USAGE_STATISTICS_CARD_H_
