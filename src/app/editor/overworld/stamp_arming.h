#ifndef YAZE_APP_EDITOR_OVERWORLD_STAMP_ARMING_H
#define YAZE_APP_EDITOR_OVERWORLD_STAMP_ARMING_H

// Pure planning for a named Pattern Book stamp click (Scratch quick-stamp
// chips). One plan gives the exact rectangle that is both highlighted and
// loaded as the brush, an honest source line, what is missing, and the rule
// that stops a brush loaded from one page staying armed on another page
// (Sea Zora $99 -> Creek bank bend $A0 -> Plank pier head $A1).

#include <algorithm>
#include <cstdint>
#include <string>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "zelda3/overworld/scratch_workspace.h"

namespace yaze::editor {

struct StampArmPlan {
  bool ok = false;
  std::string error;  // Set when !ok. The caller must disarm, not keep old.
  int x = 0, y = 0, width = 0, height = 0;  // Clamped, identical to brush.
  int opaque = 0;
  int transparent = 0;             // Cells that paste nothing (-1 in the book).
  std::string source;              // Where the donor colors/graphics come from.
  std::string missing;             // Empty when nothing is missing.
  bool preview_overrides = false;  // Donor shown with palette/sheet override.
  zelda3::TileBrush brush;
};

inline StampArmPlan PlanStampArm(const zelda3::ScratchPage& page,
                                 const zelda3::ScratchPatternAnnotation& pat,
                                 int active_map) {
  StampArmPlan plan;
  // Same clamp as ScratchPage::PatternAsBrush so highlight == brush.
  plan.x = std::clamp(pat.x, 0, 31);
  plan.y = std::clamp(pat.y, 0, 31);
  plan.width = std::clamp(pat.width, 1, 32 - plan.x);
  plan.height = std::clamp(pat.height, 1, 32 - plan.y);
  plan.brush = page.PatternAsBrush(pat);
  for (int id : plan.brush.tile_ids) {
    if (id < 0) {
      ++plan.transparent;
    } else {
      ++plan.opaque;
    }
  }
  plan.preview_overrides = page.HasPreviewOverrides();

  if (page.lock_preview_map && page.source_map >= 0) {
    plan.source = absl::StrFormat("source map $%02X (locked)", page.source_map);
  } else {
    plan.source = absl::StrFormat(
        "source not recorded: follows active map $%02X", active_map);
  }
  if (page.palette_override.has_value()) {
    plan.source +=
        absl::StrFormat(", palette $%02X override", *page.palette_override);
  }
  if (!page.gfx_slot_overrides.empty()) {
    plan.source +=
        absl::StrFormat(", %d sheet override(s)",
                        static_cast<int>(page.gfx_slot_overrides.size()));
  }

  if (plan.opaque == 0) {
    plan.error = "Stamp has no tiles in its rectangle";
    plan.missing = "all tiles";
    return plan;
  }
  if (plan.transparent > 0) {
    plan.missing = absl::StrFormat("%d empty cell(s) will paste nothing",
                                   plan.transparent);
  }
  if (!(page.lock_preview_map && page.source_map >= 0)) {
    absl::StrAppend(&plan.missing, plan.missing.empty() ? "" : "; ",
                    "donor map unknown, palette not verifiable");
  }
  plan.ok = true;
  return plan;
}

// Tracks which page/pattern the active brush came from, so a page change (or
// a failed arm) cannot leave the previous page's rectangle or brush active.
struct StampArmOwner {
  uint64_t page_id = 0;
  uint64_t pattern_id = 0;
  int checked_source = -1;
  enum class Action { kKeep, kForgetOwner, kDisarm };
  bool armed() const { return page_id != 0; }
  void Arm(uint64_t page, uint64_t pattern, int checked_map = -1) {
    page_id = page;
    pattern_id = pattern;
    checked_source = checked_map;
  }
  // Called on workspace changes, including Undo while Scratch is closed.
  // A manual selection can have the same Tile16 IDs as a checked stamp.
  Action Review(const zelda3::ScratchPage* page,
                const zelda3::TileBrush& armed_brush,
                const zelda3::TileBrush* active, bool checked) const {
    if (!armed())
      return Action::kKeep;
    const auto matches = [&](const zelda3::TileBrush& other) {
      return other.width == armed_brush.width &&
             other.height == armed_brush.height &&
             other.tile_ids == armed_brush.tile_ids;
    };
    if (!active || checked != (checked_source >= 0) || !matches(*active))
      return Action::kForgetOwner;
    if (!page || StaleFor(page->id))
      return Action::kDisarm;
    if (checked && (!page->lock_preview_map || page->HasPreviewOverrides() ||
                    page->source_map != checked_source))
      return Action::kDisarm;
    for (const auto& pattern : page->patterns) {
      if (pattern.id == pattern_id)
        return matches(page->PatternAsBrush(pattern)) ? Action::kKeep
                                                      : Action::kDisarm;
    }
    return Action::kDisarm;
  }
  void Clear() { *this = {}; }
  // True when the armed stamp belongs to a different page than the one shown.
  bool StaleFor(uint64_t current_page_id) const {
    return armed() && page_id != current_page_id;
  }
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_STAMP_ARMING_H
