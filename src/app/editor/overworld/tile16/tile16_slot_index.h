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
  kAbyssCandidates,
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

// Protection sources a dedicated W1 bank allocation must prove before any ID
// is offered. The same numeric ID may be live in W0 only because W1 has
// distinct backing, so W0 placements are not counted for W1 (see
// `Tile16AllocationGate::restricted`).
enum class Tile16AllocationSource {
  kSpecialMapTerrain,
  kEventStreams,
  kPageOverrides,
  kUnifiedPins,
  kCustomRules,
  kUnplacedEdits,
  kCatalog,
  kReservations,
  kFormations,
};
inline constexpr int kTile16AllocationSourceCount = 9;

const char* Tile16AllocationSourceLabel(Tile16AllocationSource source);

// Lossless packed form of one Tile16: per quadrant, id in bits 0-15, palette in
// bits 16-23, and every flag (vertical/horizontal mirror, priority) in bits
// 24-26. Equality compares all fields, never a hash or a rendered result.
using Tile16Words = std::array<uint32_t, 4>;

bool IsBlankTile16Words(const Tile16Words& words);

// A dedicated W1 slot is an inherited, untouched duplicate only when ALL hold:
// it is nonblank; it equals the distinct W0 definition; the ORIGINAL W1 and W0
// input definitions matched each other; and neither current table moved off its
// original (an unsaved W1 change, or an edited W0, fails). Equality of the two
// current definitions alone is never enough.
bool IsInheritedUntouchedTile16(const Tile16Words& w1, const Tile16Words& w0,
                                const Tile16Words& original_w1,
                                const Tile16Words& original_w0);

// The Abyss candidate filter reads known exclusions. Ordinary browsing and
// counts ignore the gate. A gap stops allocation even for candidates. Every
// source starts unproven; the editor marks one proven only after it read the
// source successfully.
struct Tile16AllocationGate {
  // True only when the active bank is a dedicated W1 bank with its own
  // backing vector. Unrestricted snapshots keep the generic behavior.
  bool restricted = false;
  std::array<bool, kTile16AllocationSourceCount> proven{};
  std::array<std::string, kTile16AllocationSourceCount> gap;
  // IDs a proven source names, with the source that names them.
  std::unordered_map<int, Tile16AllocationSource> blocked;
  // The only IDs that may be offered: nonblank inherited untouched duplicates
  // (see IsInheritedUntouchedTile16). Empty means nothing is a candidate.
  std::unordered_set<int> inherited;

  void MarkInherited(int tile_id) {
    if (tile_id >= 0) {
      inherited.insert(tile_id);
    }
  }
  void MarkProven(Tile16AllocationSource source);
  // Conservative exclusions only. Does not certify either project source.
  void BlockKnownAbyssSlots();
  void MarkGap(Tile16AllocationSource source, std::string reason);
  void Block(Tile16AllocationSource source, int tile_id);
  bool AllProven() const;
  // "Source: reason; Source: reason" for every unproven source.
  std::string GapSummary() const;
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
  Tile16AllocationGate allocation_gate;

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

// Why `tile_id` may not be allocated, or nullopt when it may. Always nullopt
// for an unrestricted snapshot (generic behavior). For a restricted (dedicated
// W1) snapshot it refuses every ID while any protection source is unproven,
// and otherwise any ID that is placed, protected, referenced by an event
// stream/pin ledger/project ASM scan, named by a proven protection source, or
// not a nonblank inherited untouched duplicate. Blank slots are never offered.
std::optional<std::string> Tile16AllocationRefusal(
    const Tile16UsageSnapshot& snapshot, int tile_id);

// Non-empty only for a restricted snapshot with an unproven source: the exact
// gap that is gating W1 allocation.
std::string Tile16AllocationGateText(const Tile16UsageSnapshot& snapshot);

// Lowest allocatable unused ID, skipping `exclude` (the tile being cloned).
// This is the clone path; it also honors Tile16AllocationRefusal.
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

const std::array<Tile16UsageFilter, 12>& AllTile16UsageFilters();

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_TILE16_TILE16_SLOT_INDEX_H_
