#ifndef YAZE_APP_EDITOR_OVERWORLD_TILE16_TILE16_SLOT_INDEX_H_
#define YAZE_APP_EDITOR_OVERWORLD_TILE16_TILE16_SLOT_INDEX_H_

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace yaze::editor {

// All: every editable Tile16. Used: at least one map placement, or an
// overlay/ASM reference when that data is loaded. Unused: neither.
enum class Tile16UsageFilter { kAll, kUsed, kUnused };

enum class Tile16SlotClass {
  kUnused,
  kUsed,
  // No map placements, but an overlay stream or ASM source names the ID.
  kAsmReferenced,
};

struct Tile16SlotClassification {
  Tile16SlotClass slot_class = Tile16SlotClass::kUnused;
  int map_uses = 0;
  bool asm_data_available = false;
  bool asm_referenced = false;
};

// One rebuilt view of map placements plus optional overlay/ASM references.
// `ready()` is false until both vectors cover `tile_count`.
struct Tile16UsageSnapshot {
  int tile_count = 0;
  uint64_t generation = 0;
  std::vector<int> map_counts;
  std::vector<uint8_t> asm_hit;
  bool asm_data_available = false;
  // Why overlay/ASM data is missing, or "overlay streams" when it loaded.
  std::string asm_note;
  std::unordered_map<int, std::string> asm_users;
  int unused_count = 0;

  bool ready() const {
    return tile_count > 0 &&
           static_cast<int>(map_counts.size()) == tile_count &&
           static_cast<int>(asm_hit.size()) == tile_count;
  }
};

struct Tile16DisplayFilterResult {
  bool replace_order = false;
  std::vector<int> order;
};

struct Tile8SheetSource {
  int slot = -1;
  int sheet_id = -1;
  int index_in_sheet = -1;
  bool animated_sheet = false;
  bool available = false;
};

// Map placements and overlay hits. An overlay hit counts only when
// `asm_data_available` is set; otherwise a zero-placement slot is unused and
// the tooltip says the overlay source was not loaded.
Tile16SlotClassification ClassifyTile16Slot(const Tile16UsageSnapshot& snapshot,
                                            int tile_id);

// Recomputes `unused_count` from the current vectors. Does not bump
// `generation`.
void FinalizeTile16UsageSnapshot(Tile16UsageSnapshot* snapshot);

// English sentence naming which sources the unused check used.
std::string Tile16UnusedSourceText(const Tile16UsageSnapshot& snapshot);

// Next unused ID after `from`, wrapping to 0. `from == -1` starts at 0.
// Returns `from` only when that ID is the only unused slot.
std::optional<int> FindNextUnusedTile16(const Tile16UsageSnapshot& snapshot,
                                        int from);

// Lowest unused ID, skipping `exclude` (the tile being cloned).
std::optional<int> FindFirstUnusedTile16(const Tile16UsageSnapshot& snapshot,
                                         int exclude);

// kAll leaves the selector order alone. kUnused is ascending ID. kUsed keeps
// `preferred_order` and appends any used ID that order hid.
Tile16DisplayFilterResult FilterTile16DisplayOrder(
    const Tile16UsageSnapshot& snapshot, Tile16UsageFilter filter,
    const std::vector<int>& preferred_order);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_TILE16_TILE16_SLOT_INDEX_H_
