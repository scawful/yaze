#include "app/editor/overworld/tile16/tile16_slot_index.h"

#include <algorithm>

namespace yaze::editor {
namespace {

bool IsCountedUnused(const Tile16SlotClassification& classification) {
  return classification.slot_class == Tile16SlotClass::kUnused;
}

}  // namespace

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
  if (!snapshot->ready()) {
    return;
  }
  for (int id = 0; id < snapshot->tile_count; ++id) {
    if (IsCountedUnused(ClassifyTile16Slot(*snapshot, id))) {
      ++snapshot->unused_count;
    }
  }
}

std::string Tile16UnusedSourceText(const Tile16UsageSnapshot& snapshot) {
  if (!snapshot.ready()) {
    return "Usage index is not ready.";
  }
  if (!snapshot.asm_data_available) {
    std::string text =
        "Unused: no map placements in the usage index. Overlay/ASM "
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
    if (IsCountedUnused(ClassifyTile16Slot(snapshot, id))) {
      return id;
    }
  }
  return std::nullopt;
}

std::optional<int> FindFirstUnusedTile16(const Tile16UsageSnapshot& snapshot,
                                         int exclude) {
  if (!snapshot.ready()) {
    return std::nullopt;
  }
  for (int id = 0; id < snapshot.tile_count; ++id) {
    if (id == exclude) {
      continue;
    }
    if (IsCountedUnused(ClassifyTile16Slot(snapshot, id))) {
      return id;
    }
  }
  return std::nullopt;
}

Tile16DisplayFilterResult FilterTile16DisplayOrder(
    const Tile16UsageSnapshot& snapshot, Tile16UsageFilter filter,
    const std::vector<int>& preferred_order) {
  Tile16DisplayFilterResult result;
  if (filter == Tile16UsageFilter::kAll || !snapshot.ready()) {
    return result;
  }
  const auto keep = [&](int id) {
    const bool unused = IsCountedUnused(ClassifyTile16Slot(snapshot, id));
    return filter == Tile16UsageFilter::kUnused ? unused : !unused;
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
  for (int id = 0; id < snapshot.tile_count; ++id) {
    push(id);
  }
  return result;
}

}  // namespace yaze::editor
