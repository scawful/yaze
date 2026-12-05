#ifndef YAZE_APP_EDITOR_OVERWORLD_TILE16_TILE16_SLOT_INDEX_H_
#define YAZE_APP_EDITOR_OVERWORLD_TILE16_TILE16_SLOT_INDEX_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace yaze::editor {

// All: every editable Tile16. Scoped modes restrict to tiles placed in the
// selected map, area, or world. Used: >= 1 map placement or overlay/ASM ref.
// Unused: neither (global 0-ref slot). UnusedInMap / UnusedInArea: zero
// placements in the current map or current area (useful for picking new tiles
// not yet used locally). Single-use: placed once with no overlay/ASM ref.
// ExpandedOnly: slot ID >= expanded_threshold (default $800). Duplicates:
// pixel-identical non-blank definitions sharing a visual hash.
enum class Tile16UsageFilter {
  kAll,
  kCurrentMap,
  kCurrentArea,
  kCurrentWorld,
  kUsed,
  kUnused,
  kUnusedInMap,
  kUnusedInArea,
  kSingleUse,
  kExpandedOnly,
  kDuplicates,
};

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
  static constexpr int kDefaultExpandedThreshold = 0x800;

  int tile_count = 0;
  uint64_t generation = 0;
  std::vector<int> map_counts;
  std::vector<uint8_t> asm_hit;
  bool asm_data_available = false;
  // Why overlay/ASM data is missing, or "overlay streams" when it loaded.
  std::string asm_note;
  std::unordered_map<int, std::string> asm_users;
  std::unordered_set<int> protected_ids;
  int unused_count = 0;

  // Optional scoped usage and duplicate metadata populated when an active
  // overworld map/graphics context is available. Leaving these empty keeps
  // ready() true for callers that only track map_counts + asm_hit.
  int current_map_id = -1;
  int current_parent_id = -1;
  int current_world = 0;
  std::vector<int> current_map_counts;
  std::vector<int> current_area_counts;
  std::vector<int> current_world_counts;
  std::vector<uint8_t> duplicate_hit;
  std::vector<int> duplicate_group_sizes;
  int expanded_threshold = kDefaultExpandedThreshold;
  int single_use_count = 0;
  int expanded_count = 0;
  int duplicate_count = 0;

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
  bool is_4bpp_preview = false;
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

bool Tile16MatchesUsageFilter(const Tile16UsageSnapshot& snapshot,
                              Tile16UsageFilter filter, int tile_id);

int CountMatchingTile16Slots(const Tile16UsageSnapshot& snapshot,
                             Tile16UsageFilter filter);

std::optional<int> FindNextMatchingTile16(const Tile16UsageSnapshot& snapshot,
                                          Tile16UsageFilter filter, int from,
                                          int step = 1);

const char* Tile16UsageFilterLabel(Tile16UsageFilter filter);

const std::array<Tile16UsageFilter, 11>& AllTile16UsageFilters();

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_TILE16_TILE16_SLOT_INDEX_H_
