#include "app/editor/overworld/tile16/tile16_slot_index.h"

#include <algorithm>

namespace yaze::editor {
namespace {

bool IsCountedUnused(const Tile16SlotClassification& classification) {
  return classification.slot_class == Tile16SlotClass::kUnused;
}

bool IsSingleUseSlot(const Tile16SlotClassification& classification) {
  return classification.slot_class == Tile16SlotClass::kUsed &&
         classification.map_uses == 1 && !classification.asm_referenced;
}

bool HasPositiveCount(const std::vector<int>& counts, int tile_id) {
  return tile_id >= 0 && tile_id < static_cast<int>(counts.size()) &&
         counts[tile_id] > 0;
}

bool HasZeroCountInScope(const std::vector<int>& counts, int tile_count,
                         int tile_id) {
  return static_cast<int>(counts.size()) == tile_count && tile_id >= 0 &&
         tile_id < tile_count && counts[tile_id] == 0;
}

int SourceIndex(Tile16AllocationSource source) {
  return static_cast<int>(source);
}

}  // namespace

const char* Tile16AllocationSourceLabel(Tile16AllocationSource source) {
  switch (source) {
    case Tile16AllocationSource::kSpecialMapTerrain:
      return "special-map terrain";
    case Tile16AllocationSource::kEventStreams:
      return "event streams";
    case Tile16AllocationSource::kPageOverrides:
      return "table 413 page overrides";
    case Tile16AllocationSource::kUnifiedPins:
      return "unified pins";
    case Tile16AllocationSource::kCustomRules:
      return "custom rules";
    case Tile16AllocationSource::kUnplacedEdits:
      return "unplaced edits";
    case Tile16AllocationSource::kCatalog:
      return "catalog";
    case Tile16AllocationSource::kReservations:
      return "reservations";
    case Tile16AllocationSource::kFormations:
      return "saved formations and drafts";
  }
  return "unknown source";
}

bool IsBlankTile16Words(const Tile16Words& words) {
  return std::all_of(words.begin(), words.end(),
                     [](uint32_t word) { return word == 0; });
}

bool IsInheritedUntouchedTile16(const Tile16Words& w1, const Tile16Words& w0,
                                const Tile16Words& original_w1,
                                const Tile16Words& original_w0) {
  return !IsBlankTile16Words(w1) && w1 == w0 && original_w1 == original_w0 &&
         w1 == original_w1 && w0 == original_w0;
}

void Tile16AllocationGate::BlockKnownAbyssSlots() {
  if (!restricted) {
    return;
  }
  // Oracle Scripts/Overworld/abyss_tile16_manager.py skips two walkable
  // bridges and a plain stump before assigning proposed_clean_id values.
  for (int id : {0x300, 0x301, 0x480}) {
    Block(Tile16AllocationSource::kReservations, id);
  }
  // INTERACTIVE_NAMES remains authoritative even when a row drops out of
  // the generated catalog because it has no current map placement.
  for (int id : {0x036, 0x142, 0x172, 0x17D, 0x20F, 0x211, 0x239, 0x251, 0x695,
                 0x697, 0x75D, 0x75E, 0xAE8}) {
    Block(Tile16AllocationSource::kCustomRules, id);
  }
}

void Tile16AllocationGate::MarkProven(Tile16AllocationSource source) {
  proven[SourceIndex(source)] = true;
  gap[SourceIndex(source)].clear();
}

void Tile16AllocationGate::MarkGap(Tile16AllocationSource source,
                                   std::string reason) {
  proven[SourceIndex(source)] = false;
  gap[SourceIndex(source)] =
      reason.empty() ? std::string("not provable") : std::move(reason);
}

void Tile16AllocationGate::Block(Tile16AllocationSource source, int tile_id) {
  if (tile_id >= 0) {
    blocked.emplace(tile_id, source);
  }
}

bool Tile16AllocationGate::AllProven() const {
  return std::all_of(proven.begin(), proven.end(), [](bool ok) { return ok; });
}

std::string Tile16AllocationGate::GapSummary() const {
  std::string text;
  for (int i = 0; i < kTile16AllocationSourceCount; ++i) {
    if (proven[i]) {
      continue;
    }
    if (!text.empty()) {
      text += "; ";
    }
    text += Tile16AllocationSourceLabel(static_cast<Tile16AllocationSource>(i));
    text += ": ";
    text += gap[i].empty() ? std::string("not read") : gap[i];
  }
  return text;
}

std::string Tile16AllocationGateText(const Tile16UsageSnapshot& snapshot) {
  const auto& gate = snapshot.allocation_gate;
  if (!gate.restricted || gate.AllProven()) {
    return {};
  }
  return gate.GapSummary();
}

std::optional<std::string> Tile16AllocationRefusal(
    const Tile16UsageSnapshot& snapshot, int tile_id) {
  const auto& gate = snapshot.allocation_gate;
  if (!gate.restricted) {
    if (!snapshot.asm_data_available) {
      return std::string("Unverified. Overlay/ASM references are missing.");
    }
    return std::nullopt;
  }
  if (!snapshot.ready()) {
    return std::string("W1 Tile16 usage index is not ready");
  }
  if (!gate.AllProven()) {
    return "W1 Tile16 allocation is gated: " + gate.GapSummary();
  }
  if (tile_id < 0 || tile_id >= snapshot.tile_count) {
    return std::string("Tile16 slot is outside the W1 bank");
  }
  if (snapshot.protected_ids.contains(tile_id)) {
    return std::string("pinned");
  }
  if (snapshot.map_counts[tile_id] > 0) {
    return std::string("placed on a map that uses the W1 bank");
  }
  // Read the hit table directly: ClassifyTile16Slot ignores it when overlay /
  // ASM data is partial, but a partial hit is still a reference.
  if (snapshot.asm_hit[tile_id] != 0) {
    // The project ASM constant scan is a heuristic exclusion, not a custom-rule
    // or ledger proof; say which kind of hit this is.
    const auto user = snapshot.asm_users.find(tile_id);
    if (user != snapshot.asm_users.end() &&
        user->second == "project ASM constant") {
      return std::string(
          "named by the project ASM constant scan (heuristic exclusion)");
    }
    return std::string("referenced by an event stream or pin ledger");
  }
  const auto blocked = gate.blocked.find(tile_id);
  if (blocked != gate.blocked.end()) {
    return std::string("named by ") +
           Tile16AllocationSourceLabel(blocked->second);
  }
  if (!gate.inherited.contains(tile_id)) {
    return std::string(
        "not a nonblank untouched duplicate of the distinct W0 definition");
  }
  return std::nullopt;
}

Tile16SlotClassification ClassifyTile16Slot(const Tile16UsageSnapshot& snapshot,
                                            int tile_id) {
  Tile16SlotClassification classification;
  classification.asm_data_available = snapshot.asm_data_available;
  if (!snapshot.ready() || tile_id < 0 || tile_id >= snapshot.tile_count) {
    classification.slot_class = Tile16SlotClass::kUsed;
    return classification;
  }
  classification.map_uses = std::max(0, snapshot.map_counts[tile_id]);
  classification.asm_referenced =
      snapshot.asm_data_available && snapshot.asm_hit[tile_id] != 0;
  if (classification.map_uses > 0) {
    classification.slot_class = Tile16SlotClass::kUsed;
  } else if (classification.asm_referenced) {
    classification.slot_class = Tile16SlotClass::kAsmReferenced;
  } else {
    classification.slot_class = Tile16SlotClass::kUnused;
  }
  return classification;
}

void FinalizeTile16UsageSnapshot(Tile16UsageSnapshot* snapshot) {
  if (snapshot == nullptr) {
    return;
  }
  snapshot->unused_count = 0;
  snapshot->single_use_count = 0;
  snapshot->expanded_count = 0;
  snapshot->duplicate_count = 0;
  if (!snapshot->ready()) {
    return;
  }
  const int expanded_threshold = std::max(0, snapshot->expanded_threshold);
  for (int id = 0; id < snapshot->tile_count; ++id) {
    if (snapshot->protected_ids.contains(id)) {
      continue;
    }
    const Tile16SlotClassification classification =
        ClassifyTile16Slot(*snapshot, id);
    if (IsCountedUnused(classification)) {
      ++snapshot->unused_count;
    }
    if (IsSingleUseSlot(classification)) {
      ++snapshot->single_use_count;
    }
    if (id >= expanded_threshold) {
      ++snapshot->expanded_count;
    }
    if (id < static_cast<int>(snapshot->duplicate_hit.size()) &&
        snapshot->duplicate_hit[id] != 0) {
      ++snapshot->duplicate_count;
    }
  }
}

std::string Tile16UnusedSourceText(const Tile16UsageSnapshot& snapshot) {
  if (!snapshot.ready()) {
    return "Usage index is not ready.";
  }
  if (!snapshot.asm_data_available) {
    std::string text =
        "Unverified. No map placements found. Overlay/ASM "
        "references are not loaded";
    if (!snapshot.asm_note.empty()) {
      text += " (";
      text += snapshot.asm_note;
      text += ")";
    }
    text += ".";
    return text;
  }
  return "Unused: no map placements in the usage index and no overlay/ASM "
         "references.";
}

std::optional<int> FindNextUnusedTile16(const Tile16UsageSnapshot& snapshot,
                                        int from) {
  if (!snapshot.asm_data_available && !snapshot.allocation_gate.restricted) {
    return std::nullopt;
  }
  if (!snapshot.ready() || snapshot.tile_count <= 0) {
    return std::nullopt;
  }
  if (from < -1) {
    from = -1;
  }
  if (from >= snapshot.tile_count) {
    from = snapshot.tile_count - 1;
  }
  for (int step = 1; step <= snapshot.tile_count; ++step) {
    const int id = (from + step) % snapshot.tile_count;
    if (!snapshot.protected_ids.contains(id) &&
        IsCountedUnused(ClassifyTile16Slot(snapshot, id))) {
      return id;
    }
  }
  return std::nullopt;
}

std::optional<int> FindFirstUnusedTile16(const Tile16UsageSnapshot& snapshot,
                                         int exclude) {
  // A missing source closes the entire bank. Avoid constructing the same
  // refusal string for every unplaced tile on every selector frame.
  if (!snapshot.ready() || (snapshot.allocation_gate.restricted &&
                            !snapshot.allocation_gate.AllProven())) {
    return std::nullopt;
  }
  for (int id = 0; id < snapshot.tile_count; ++id) {
    if (id == exclude) {
      continue;
    }
    if (!snapshot.protected_ids.contains(id) &&
        IsCountedUnused(ClassifyTile16Slot(snapshot, id)) &&
        !Tile16AllocationRefusal(snapshot, id).has_value()) {
      return id;
    }
  }
  return std::nullopt;
}

bool Tile16MatchesUsageFilter(const Tile16UsageSnapshot& snapshot,
                              Tile16UsageFilter filter, int tile_id) {
  if (!snapshot.ready() || tile_id < 0 || tile_id >= snapshot.tile_count ||
      snapshot.protected_ids.contains(tile_id)) {
    return false;
  }
  switch (filter) {
    case Tile16UsageFilter::kAll:
      return true;
    case Tile16UsageFilter::kCurrentMap:
      return HasPositiveCount(snapshot.current_map_counts, tile_id);
    case Tile16UsageFilter::kCurrentArea:
      return HasPositiveCount(snapshot.current_area_counts, tile_id);
    case Tile16UsageFilter::kCurrentWorld:
      return HasPositiveCount(snapshot.current_world_counts, tile_id);
    case Tile16UsageFilter::kUsed:
      return !IsCountedUnused(ClassifyTile16Slot(snapshot, tile_id));
    case Tile16UsageFilter::kUnused:
      return IsCountedUnused(ClassifyTile16Slot(snapshot, tile_id));
    case Tile16UsageFilter::kAbyssCandidates:
      return snapshot.allocation_gate.restricted &&
             snapshot.map_counts[tile_id] == 0 && !snapshot.asm_hit[tile_id] &&
             snapshot.allocation_gate.inherited.contains(tile_id) &&
             !snapshot.allocation_gate.blocked.contains(tile_id);
    case Tile16UsageFilter::kUnusedInMap:
      return HasZeroCountInScope(snapshot.current_map_counts,
                                 snapshot.tile_count, tile_id);
    case Tile16UsageFilter::kUnusedInArea:
      return HasZeroCountInScope(snapshot.current_area_counts,
                                 snapshot.tile_count, tile_id);
    case Tile16UsageFilter::kSingleUse:
      return IsSingleUseSlot(ClassifyTile16Slot(snapshot, tile_id));
    case Tile16UsageFilter::kExpandedOnly:
      return tile_id >= std::max(0, snapshot.expanded_threshold);
    case Tile16UsageFilter::kDuplicates:
      return tile_id < static_cast<int>(snapshot.duplicate_hit.size()) &&
             snapshot.duplicate_hit[tile_id] != 0;
  }
  return false;
}

int CountMatchingTile16Slots(const Tile16UsageSnapshot& snapshot,
                             Tile16UsageFilter filter) {
  if (!snapshot.ready()) {
    return 0;
  }
  switch (filter) {
    case Tile16UsageFilter::kAll:
      return snapshot.tile_count -
             static_cast<int>(snapshot.protected_ids.size());
    case Tile16UsageFilter::kUsed:
      return CountMatchingTile16Slots(snapshot, Tile16UsageFilter::kAll) -
             snapshot.unused_count;
    case Tile16UsageFilter::kUnused:
      return snapshot.unused_count;
    case Tile16UsageFilter::kSingleUse:
      return snapshot.single_use_count;
    case Tile16UsageFilter::kExpandedOnly:
      return snapshot.expanded_count;
    case Tile16UsageFilter::kDuplicates:
      return snapshot.duplicate_count;
    case Tile16UsageFilter::kAbyssCandidates:
    case Tile16UsageFilter::kCurrentMap:
    case Tile16UsageFilter::kCurrentArea:
    case Tile16UsageFilter::kCurrentWorld:
    case Tile16UsageFilter::kUnusedInMap:
    case Tile16UsageFilter::kUnusedInArea:
      break;
  }
  int count = 0;
  for (int id = 0; id < snapshot.tile_count; ++id) {
    if (Tile16MatchesUsageFilter(snapshot, filter, id)) {
      ++count;
    }
  }
  return count;
}

std::optional<int> FindNextMatchingTile16(const Tile16UsageSnapshot& snapshot,
                                          Tile16UsageFilter filter, int from,
                                          int step) {
  if (!snapshot.ready() || snapshot.tile_count <= 0) {
    return std::nullopt;
  }
  // Browsing unplaced definitions never implies allocation permission.
  const int dir = step < 0 ? -1 : 1;
  int anchor = from;
  if (anchor < 0 || anchor >= snapshot.tile_count) {
    anchor = dir > 0 ? -1 : 0;
  }
  for (int offset = 1; offset <= snapshot.tile_count; ++offset) {
    const int id =
        ((anchor + dir * offset) % snapshot.tile_count + snapshot.tile_count) %
        snapshot.tile_count;
    if (Tile16MatchesUsageFilter(snapshot, filter, id)) {
      return id;
    }
  }
  return std::nullopt;
}

const char* Tile16UsageFilterLabel(Tile16UsageFilter filter) {
  switch (filter) {
    case Tile16UsageFilter::kAll:
      return "All";
    case Tile16UsageFilter::kCurrentMap:
      return "Current Map";
    case Tile16UsageFilter::kCurrentArea:
      return "Current Area";
    case Tile16UsageFilter::kCurrentWorld:
      return "Current World";
    case Tile16UsageFilter::kUsed:
      return "Used";
    case Tile16UsageFilter::kUnused:
      return "Unplaced";
    case Tile16UsageFilter::kUnusedInMap:
      return "Unused in Map";
    case Tile16UsageFilter::kUnusedInArea:
      return "Unused in Area";
    case Tile16UsageFilter::kSingleUse:
      return "Single-use";
    case Tile16UsageFilter::kExpandedOnly:
      return "Expanded ($800+)";
    case Tile16UsageFilter::kDuplicates:
      return "Duplicates";
    case Tile16UsageFilter::kAbyssCandidates:
      return "Abyss candidates";
  }
  return "All";
}

const std::array<Tile16UsageFilter, 12>& AllTile16UsageFilters() {
  static constexpr std::array<Tile16UsageFilter, 12> kFilters = {
      Tile16UsageFilter::kAll,
      Tile16UsageFilter::kCurrentMap,
      Tile16UsageFilter::kCurrentArea,
      Tile16UsageFilter::kCurrentWorld,
      Tile16UsageFilter::kAbyssCandidates,
      Tile16UsageFilter::kUsed,
      Tile16UsageFilter::kUnused,
      Tile16UsageFilter::kUnusedInMap,
      Tile16UsageFilter::kUnusedInArea,
      Tile16UsageFilter::kSingleUse,
      Tile16UsageFilter::kExpandedOnly,
      Tile16UsageFilter::kDuplicates,
  };
  return kFilters;
}

Tile16DisplayFilterResult FilterTile16DisplayOrder(
    const Tile16UsageSnapshot& snapshot, Tile16UsageFilter filter,
    const std::vector<int>& preferred_order) {
  Tile16DisplayFilterResult result;
  if (!snapshot.ready() ||
      (filter == Tile16UsageFilter::kAll && snapshot.protected_ids.empty())) {
    return result;
  }
  const auto keep = [&](int id) {
    return Tile16MatchesUsageFilter(snapshot, filter, id);
  };
  result.replace_order = true;
  if (filter == Tile16UsageFilter::kUnused) {
    result.order.reserve(snapshot.unused_count);
    for (int id = 0; id < snapshot.tile_count; ++id) {
      if (keep(id)) {
        result.order.push_back(id);
      }
    }
    return result;
  }
  std::vector<char> seen(snapshot.tile_count, 0);
  const auto push = [&](int id) {
    if (id < 0 || id >= snapshot.tile_count || seen[id] != 0 || !keep(id)) {
      return;
    }
    seen[id] = 1;
    result.order.push_back(id);
  };
  for (int id : preferred_order) {
    push(id);
  }
  if (filter != Tile16UsageFilter::kAll || preferred_order.empty()) {
    for (int id = 0; id < snapshot.tile_count; ++id) {
      push(id);
    }
  }
  return result;
}

}  // namespace yaze::editor
