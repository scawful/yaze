#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_SPRITE_PLACEMENT_PICKER_H_
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_SPRITE_PLACEMENT_PICKER_H_

// Pure (ImGui-free, header-only) model for the overworld sprite picker's
// "Here / Placeable / Incompatible / Unknown" view. The service fills it from
// the real Oracle placement evaluation; the picker only draws it.

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_requirements.h"

namespace yaze::editor {

enum class SpritePlacementClass : uint8_t {
  kPlaceable,     // sheet satisfied or exempt on this map/phase
  kIncompatible,  // required sheet not loaded here
  kUnknown,       // no rule in the catalog, or not evaluable (e.g. overlords)
};

struct SpritePlacementAssessment {
  SpritePlacementClass cls = SpritePlacementClass::kUnknown;
  // Plain-language explanation; empty when placeable.
  std::string reason;
};

inline SpritePlacementClass ClassifySpritePlacement(
    const std::optional<zelda3::SpriteLoadEvaluation>& eval) {
  if (!eval.has_value() ||
      eval->status == zelda3::SpriteLoadStatus::kUnmapped) {
    return SpritePlacementClass::kUnknown;
  }
  return eval->status == zelda3::SpriteLoadStatus::kMissingSheet
             ? SpritePlacementClass::kIncompatible
             : SpritePlacementClass::kPlaceable;
}

// The existing SPR-GFX-001 text, shared by the insert toast and the picker.
inline std::string FormatSpriteLoadWarning(
    const zelda3::SpriteLoadEvaluation& eval, uint8_t sprite_id, int map_id) {
  const std::string name =
      eval.resolved_name.empty() ? "Sprite" : eval.resolved_name;
  if (eval.expected_primary.has_value()) {
    std::vector<std::string> allowed;
    allowed.reserve(eval.expected_primary->allowed_sheets.size());
    for (uint8_t s : eval.expected_primary->allowed_sheets) {
      allowed.push_back(absl::StrFormat("$%02X", s));
    }
    return absl::StrFormat(
        "[SPR-GFX-001] Sheet not loaded: Sprite $%02X (%s) needs slot %u in "
        "{%s}, map $%02X loads $%02X",
        sprite_id, name.c_str(), eval.expected_primary->slot,
        absl::StrJoin(allowed, "/").c_str(), map_id, eval.actual_primary_sheet);
  }
  return absl::StrFormat(
      "[SPR-GFX-001] Sheet not loaded: Sprite $%02X (%s) on map $%02X",
      sprite_id, name.c_str(), map_id);
}

inline SpritePlacementAssessment AssessSpritePlacement(
    const std::optional<zelda3::SpriteLoadEvaluation>& eval, uint8_t sprite_id,
    int map_id) {
  SpritePlacementAssessment out;
  out.cls = ClassifySpritePlacement(eval);
  switch (out.cls) {
    case SpritePlacementClass::kPlaceable:
      break;
    case SpritePlacementClass::kIncompatible:
      out.reason = FormatSpriteLoadWarning(*eval, sprite_id, map_id);
      break;
    case SpritePlacementClass::kUnknown:
      out.reason = eval.has_value()
                       ? "No sheet rule for this sprite; compatibility unknown."
                       : "Cannot be checked on this map (overlord or missing "
                         "graphics data).";
      break;
  }
  return out;
}

// Where "Locate" should send the view for a sprite at world pixel (x, y).
// Sprite x_/y_ are world-local pixels (0..4095, set by the loader as
// (coord & 0x3F) * 16 + (screen % 8) * 512), and the entity insertion contract
// derives screen = world * 64 + x / 512 + (y / 512) * 8. A sprite's map_id()
// is its PARENT area, which can differ from the screen it is drawn on in
// large/wide/tall areas, so the screen comes from the coordinates.
// CenterOnWorldTile takes tile16 units within the world (it scrolls to
// tile * 16 + 8 inside the world block), i.e. pixel / 16.
struct SpriteLocateTarget {
  int screen_map = 0;
  int tile_x = 0;
  int tile_y = 0;
  bool operator==(const SpriteLocateTarget&) const = default;
};

inline SpriteLocateTarget SpriteLocateTargetFor(int parent_map_id, int world_x,
                                                int world_y) {
  const int world = parent_map_id / 64;
  const int sx = std::clamp(world_x / 512, 0, 7);
  const int sy = std::clamp(world_y / 512, 0, 7);
  return {world * 64 + sx + sy * 8, world_x / 16, world_y / 16};
}

struct SpriteHereEntry {
  uint8_t id = 0;
  int count = 0;
  // One occurrence to jump to (world pixels), and whether it is the sprite
  // currently being replaced.
  int first_x = 0;
  int first_y = 0;
};

// Live sprites on `map_id` grouped by id (deleted ones ignored), ascending id.
inline std::vector<SpriteHereEntry> CountSpritesOnMap(
    const std::vector<zelda3::Sprite>& sprites, int map_id) {
  std::array<int, 256> counts{};
  std::array<int, 256> xs{};
  std::array<int, 256> ys{};
  for (const auto& sprite : sprites) {
    if (sprite.deleted() || sprite.map_id() != map_id) {
      continue;
    }
    const int id = sprite.id();
    if (counts[id]++ == 0) {
      xs[id] = sprite.x();
      ys[id] = sprite.y();
    }
  }
  std::vector<SpriteHereEntry> out;
  for (int id = 0; id < 256; ++id) {
    if (counts[id] > 0) {
      out.push_back({static_cast<uint8_t>(id), counts[id], xs[id], ys[id]});
    }
  }
  return out;
}

struct SpritePickerModel {
  int map_id = -1;
  int phase = -1;
  // True once built for a valid map/phase; false means "nothing to show".
  bool valid = false;
  std::vector<SpriteHereEntry> here;
  // Indexed by sprite id (0..255).
  std::vector<SpritePlacementAssessment> assessments;
  int placeable_count = 0;
  int incompatible_count = 0;
  int unknown_count = 0;

  const SpritePlacementAssessment* For(int id) const {
    return id >= 0 && id < static_cast<int>(assessments.size())
               ? &assessments[id]
               : nullptr;
  }
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_SPRITE_PLACEMENT_PICKER_H_
