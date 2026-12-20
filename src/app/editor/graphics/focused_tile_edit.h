#ifndef YAZE_APP_EDITOR_GRAPHICS_FOCUSED_TILE_EDIT_H_
#define YAZE_APP_EDITOR_GRAPHICS_FOCUSED_TILE_EDIT_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

namespace yaze::editor::focused_tile {

// Pure geometry/eligibility rules for the focused source-tile edit mode.
// Nothing here owns pixels: the pixel editor still writes the live sheet store
// through its normal stroke, and the undo history records those same strokes.

// A 3bpp ROM sheet is 128x32 pixels: 16 columns by 4 rows of 8x8 tiles.
inline constexpr int kTileSize = 8;
inline constexpr int kTilesPerRow = 16;
inline constexpr int kTileRows = 4;
inline constexpr int kTileCount = kTilesPerRow * kTileRows;

struct TileRect {
  int x = 0;
  int y = 0;
  int size = kTileSize;
};

inline std::optional<TileRect> RectForTile(uint16_t tile_index) {
  if (tile_index >= kTileCount) {
    return std::nullopt;
  }
  TileRect rect;
  rect.x = (tile_index % kTilesPerRow) * kTileSize;
  rect.y = (tile_index / kTilesPerRow) * kTileSize;
  return rect;
}

inline bool ContainsSheetPixel(const TileRect& rect, int sx, int sy) {
  return sx >= rect.x && sy >= rect.y && sx < rect.x + rect.size &&
         sy < rect.y + rect.size;
}

// Maps a screen position to a tile-local pixel. `cell` is the on-screen size of
// one pixel. Returns nullopt outside the 8x8 tile.
inline std::optional<std::pair<int, int>> LocalPixelFromScreen(
    float mx, float my, float origin_x, float origin_y, float cell) {
  if (!(cell > 0.0f) || !std::isfinite(mx) || !std::isfinite(my)) {
    return std::nullopt;
  }
  const float fx = std::floor((mx - origin_x) / cell);
  const float fy = std::floor((my - origin_y) / cell);
  if (fx < 0.0f || fy < 0.0f || fx >= kTileSize || fy >= kTileSize) {
    return std::nullopt;
  }
  return std::make_pair(static_cast<int>(fx), static_cast<int>(fy));
}

// Same as above but clamps to the nearest tile pixel. Used while a drag
// continues past the tile edge so the stroke never loses its endpoint.
inline std::pair<int, int> ClampedLocalPixelFromScreen(float mx, float my,
                                                       float origin_x,
                                                       float origin_y,
                                                       float cell) {
  const float safe = cell > 0.0f ? cell : 1.0f;
  const auto clamp_axis = [&](float value, float origin) {
    const float f =
        std::isfinite(value) ? std::floor((value - origin) / safe) : 0.0f;
    return std::clamp(static_cast<int>(f), 0, kTileSize - 1);
  };
  return {clamp_axis(mx, origin_x), clamp_axis(my, origin_y)};
}

// A pencil must never start on transparent index zero, and must never name an
// index the displayed palette does not have.
inline uint8_t PaintableColor(uint8_t current, int palette_count) {
  const int last = std::max(1, palette_count - 1);
  if (current == 0) {
    return 1;
  }
  return static_cast<uint8_t>(std::min<int>(current, last));
}

struct EligibilityInputs {
  bool has_context = false;
  bool owner_matches = false;
  bool has_target = false;
  bool is_4bpp_preview = false;
  bool has_render_preview = false;
  bool editing_scratch = false;
  // Only the overworld Tile16 handoff (surface overworld_map, 16x16 pattern)
  // is focused; sprite/room/screen handoffs keep the full-sheet editor.
  bool overworld_tile16 = false;
};

inline bool Eligible(const EligibilityInputs& in) {
  return in.has_context && in.owner_matches && in.has_target &&
         !in.is_4bpp_preview && in.has_render_preview && !in.editing_scratch &&
         in.overworld_tile16;
}

// The largest whole-pixel cell size that fits `avail` for an 8x8 tile, floored
// so the grid stays crisp, never below `min_cell`.
inline float CellSizeFor(float avail_w, float avail_h, float min_cell,
                         float max_cell) {
  const float fit = std::floor(std::min(avail_w, avail_h) / kTileSize);
  return std::clamp(std::isfinite(fit) ? fit : min_cell, min_cell,
                    std::max(min_cell, max_cell));
}

}  // namespace yaze::editor::focused_tile

#endif  // YAZE_APP_EDITOR_GRAPHICS_FOCUSED_TILE_EDIT_H_
