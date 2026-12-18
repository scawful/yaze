#ifndef YAZE_ZELDA3_GAME_PRIMITIVE_CARD_H_
#define YAZE_ZELDA3_GAME_PRIMITIVE_CARD_H_

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "nlohmann/json_fwd.hpp"
#include "rom/rom.h"
#include "zelda3/gfx_sheet_consumers.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_inventory.h"
#include "zelda3/overworld/tile_abstraction_catalog.h"

namespace yaze::zelda3 {

// Grounded citation for agents (from docs/public/reference/primitives/examples.json).
struct GamePrimitiveExample {
  std::string kind;
  std::string id;
  std::string map_or_room;
  std::string rect_or_pos;
  std::string artifact_path;
  std::string note;
};

struct GamePrimitiveCollisionInfo {
  bool present = false;
  std::array<uint8_t, 4> tile_types{};
  std::array<std::string, 4> categories{};
  bool standable = false;
  int free_16x16_blocks = -1;
  std::vector<int> vram_slots;
  bool high_palette_half = false;
  int draw_routine_id = -1;
  std::string draw_routine_name;
  bool liftable = false;
  std::string role;
};

// Shared agent-facing card for tile16|sheet|chr|object|sprite|palette|overlay.
struct GamePrimitiveCard {
  std::string kind;
  std::string id;
  std::string label;
  bool safe_to_edit = true;
  std::vector<std::string> hard_stops;
  std::vector<GfxSheetConsumer> consumers;
  int consumer_count = 0;
  std::map<std::string, int> consumer_counts;
  bool consumers_truncated = false;
  std::vector<int> sheet_ids;
  std::vector<std::string> material_tags;
  std::string terrain_category;
  std::string terrain_review_state;
  int area_palette = -1;
  int main_palette = -1;
  GamePrimitiveCollisionInfo collision;
  GamePrimitiveCollisionInfo interaction;
  std::vector<GamePrimitiveExample> examples;
  std::vector<std::string> sources;
};

struct GamePrimitiveCardOptions {
  std::string kind;
  uint32_t id = 0;
  // For kind=chr: local_chr 0..63 (id is the sheet).
  int local_chr = -1;
  std::optional<int> map_id;
  std::optional<int> room_id;
  Rom* rom = nullptr;
  Overworld* overworld = nullptr;
  const GfxSheetInventory* inventory = nullptr;
  const TileAbstractionCatalog* tile16_catalog = nullptr;
  const Tile16InventoryReport* tile16_report = nullptr;
  const Tile16Catalog* abyss_catalog = nullptr;
  const std::map<uint16_t, std::set<std::string>>* overlay_users = nullptr;
  const std::vector<GamePrimitiveExample>* examples_index = nullptr;
  bool include_tile16_on_sheet = false;
  bool include_room_objects = false;
  bool full_consumers = false;
};

absl::StatusOr<std::string> NormalizePrimitiveKind(std::string_view kind);

// Machine-checkable refuse reasons shared across kinds.
std::vector<std::string> CollectPrimitiveHardStops(
    const GamePrimitiveCardOptions& options, const GamePrimitiveCard& partial);

absl::StatusOr<std::vector<GamePrimitiveExample>> LoadPrimitiveExamplesFromFile(
    const std::string& path);

absl::StatusOr<GamePrimitiveCard> BuildGamePrimitiveCard(
    const GamePrimitiveCardOptions& options);

nlohmann::json GamePrimitiveCardToJson(const GamePrimitiveCard& card);

}  // namespace yaze::zelda3

#endif
