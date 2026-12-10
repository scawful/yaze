#ifndef YAZE_ZELDA3_GFX_SHEET_CONSUMERS_H_
#define YAZE_ZELDA3_GFX_SHEET_CONSUMERS_H_

#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "rom/rom.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/overworld/tile_abstraction_catalog.h"

namespace yaze::zelda3 {

// One thing that draws from a graphics sheet.
// kind: overworld_tile16 | overworld_overlay | overworld_subscreen |
//       overworld_area | dungeon_object | dungeon_liftable | sprite | ui_engine
struct GfxSheetConsumer {
  std::string kind;
  std::string id;
  std::string label;
  int context_id = -1;
  uint16_t tile16_id = 0;
  bool has_tile16 = false;
  bool page_local = false;
};

struct GfxSheetObjectHit {
  int room_id = -1;
  int object_id = 0;
  std::string role;
};

struct GfxSheetConsumerReport {
  uint16_t sheet_id = 0;
  bool found = false;
  bool engine_loaded = false;
  bool reserved = false;
  int free_16x16_blocks = 0;
  int shared_sheet_domains = 0;
  std::vector<GfxSheetConsumer> consumers;
};

// Joins table usage, optional L0 Tile16 rollup (plus overlay pin users on those
// Tile16s), subscreen ids, and optional room object / liftable hits.
absl::StatusOr<GfxSheetConsumerReport> BuildGfxSheetConsumerReport(
    const GfxSheetInventory& inventory, uint16_t sheet_id,
    const TileAbstractionCatalog* tile16_catalog = nullptr,
    const std::vector<GfxSheetObjectHit>& object_hits = {});

// Known dungeon object ids that are liftables / special interactives.
bool IsLiftableDungeonObject(int object_id);

// Load rooms that use this sheet via room blockset and collect unique object
// ids (liftables get role tags). Caps the number of rooms scanned.
std::vector<GfxSheetObjectHit> CollectRoomObjectHitsForSheet(
    Rom* rom, const GfxSheetInventory& inventory, uint16_t sheet_id,
    int max_rooms = 48);

}  // namespace yaze::zelda3

#endif
