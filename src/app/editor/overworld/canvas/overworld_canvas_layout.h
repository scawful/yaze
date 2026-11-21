#ifndef YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_CANVAS_LAYOUT_H_
#define YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_CANVAS_LAYOUT_H_

#include <algorithm>
#include <cmath>
#include <optional>

#include "app/editor/overworld/ui/ui_constants.h"
#include "imgui/imgui.h"
#include "zelda3/common.h"

namespace yaze::editor {

enum class OverworldCanvasLayoutMode {
  kSingleWorld = 0,
  kUnified = 1,
  kSplitView = 2,
};

inline constexpr int kOverworldWorldCount = 3;

/// Which worlds the unified canvas draws. Bits are LW=1, Dark/Abyss=2, SW=4.
/// An empty mask is not a valid view: callers normalize it back to all three.
/// Single-world mode ignores this set and keeps showing `current_world`.
class OverworldWorldVisibility {
 public:
  static constexpr int kLightBit = 1;
  static constexpr int kDarkBit = 2;
  static constexpr int kSpecialBit = 4;
  static constexpr int kAllMask = kLightBit | kDarkBit | kSpecialBit;

  static constexpr OverworldWorldVisibility All() { return {}; }

  static constexpr OverworldWorldVisibility FromMask(int mask) {
    OverworldWorldVisibility visibility;
    visibility.light_ = (mask & kLightBit) != 0;
    visibility.dark_ = (mask & kDarkBit) != 0;
    visibility.special_ = (mask & kSpecialBit) != 0;
    if (!visibility.light_ && !visibility.dark_ && !visibility.special_) {
      return {};
    }
    return visibility;
  }

  constexpr bool IsVisible(int world) const {
    switch (world) {
      case 0:
        return light_;
      case 1:
        return dark_;
      case 2:
        return special_;
      default:
        return false;
    }
  }

  constexpr int Count() const {
    return (light_ ? 1 : 0) + (dark_ ? 1 : 0) + (special_ ? 1 : 0);
  }

  constexpr int Mask() const {
    return (light_ ? kLightBit : 0) | (dark_ ? kDarkBit : 0) |
           (special_ ? kSpecialBit : 0);
  }

  /// Index among visible worlds in Light, Dark/Abyss, Special order.
  /// Hidden worlds return -1.
  constexpr int Slot(int world) const {
    if (!IsVisible(world)) {
      return -1;
    }
    int slot = 0;
    for (int candidate = 0; candidate < world; ++candidate) {
      if (IsVisible(candidate)) {
        ++slot;
      }
    }
    return slot;
  }

  constexpr int FirstVisible() const {
    if (light_) {
      return 0;
    }
    if (dark_) {
      return 1;
    }
    if (special_) {
      return 2;
    }
    return 0;
  }

  /// Turning off the last visible world is a no-op so the canvas is never empty.
  constexpr OverworldWorldVisibility WithWorld(int world, bool visible) const {
    if (!IsVisible(world) && !visible) {
      return *this;
    }
    if (world < 0 || world >= kOverworldWorldCount) {
      return *this;
    }
    if (!visible && IsVisible(world) && Count() <= 1) {
      return *this;
    }
    OverworldWorldVisibility next = *this;
    switch (world) {
      case 0:
        next.light_ = visible;
        break;
      case 1:
        next.dark_ = visible;
        break;
      case 2:
        next.special_ = visible;
        break;
      default:
        break;
    }
    return next;
  }

  constexpr bool operator==(const OverworldWorldVisibility&) const = default;

 private:
  bool light_ = true;
  bool dark_ = true;
  bool special_ = true;
};

// Geometry constants for Single vs Unified overworld canvas layouts.
inline constexpr int kOverworldMapsPerWorld = 0x40;
inline constexpr int kOverworldGridCols = 8;
inline constexpr int kOverworldGridRows = 8;
inline constexpr int kOverworldMapSizePx =
    static_cast<int>(kOverworldMapSize);  // 512 px
inline constexpr int kOverworldWorldBlockPx =
    kOverworldGridCols * kOverworldMapSizePx;         // 4096 px
inline constexpr int kUnifiedOverworldGutterPx = 32;  // Multiple of 16px Tile16
inline constexpr int kUnifiedCanvasExtentPx =
    kOverworldWorldBlockPx * 2 + kUnifiedOverworldGutterPx;  // 8224 px
inline constexpr float kUnifiedOverworldMinZoomFloor = 0.02f;

/// World-local coordinates resolved from a canvas pixel position.
struct OverworldCanvasWorldPoint {
  int world = -1;
  ImVec2 local_position{};
};

/// Single-source geometry helper mapping between map IDs, world-local coords,
/// and 1x canvas coordinates in either Single-world or Unified layout mode.
///
/// Unified packing follows `visibility`:
///   1 world  -> one 4096px block
///   2 worlds -> side by side, left to right in Light, Dark/Abyss, Special order
///   3 worlds -> Light at the north-west, Dark/Abyss south of it, Special east
/// Hidden worlds are off-canvas: they are not hit-tested and must not be drawn.
class OverworldCanvasLayout {
 public:
  explicit constexpr OverworldCanvasLayout(
      OverworldCanvasLayoutMode mode = OverworldCanvasLayoutMode::kSingleWorld,
      OverworldWorldVisibility visibility = OverworldWorldVisibility::All())
      : mode_(mode),
        visibility_(OverworldWorldVisibility::FromMask(visibility.Mask())) {}

  constexpr OverworldCanvasLayoutMode mode() const { return mode_; }
  constexpr OverworldWorldVisibility visibility() const { return visibility_; }
  constexpr bool IsSingleWorld() const {
    return mode_ == OverworldCanvasLayoutMode::kSingleWorld;
  }
  constexpr bool IsUnified() const {
    return mode_ == OverworldCanvasLayoutMode::kUnified;
  }
  constexpr bool IsSplitView() const {
    return mode_ == OverworldCanvasLayoutMode::kSplitView;
  }
  constexpr bool IsWorldVisible(int world) const {
    if (world < 0 || world >= kOverworldWorldCount) {
      return false;
    }
    return !IsUnified() || visibility_.IsVisible(world);
  }
  constexpr int VisibleWorldCount() const {
    return IsUnified() ? visibility_.Count() : 1;
  }

  static constexpr int WorldForMap(int map_id) {
    return map_id / kOverworldMapsPerWorld;
  }

  static constexpr int ClampedWorldForMap(int map_id) {
    return std::clamp(WorldForMap(map_id), 0, kOverworldWorldCount - 1);
  }

  static constexpr int LocalIndex(int map_id) {
    return map_id % kOverworldMapsPerWorld;
  }

  static constexpr int GridX(int map_id) {
    return LocalIndex(map_id) % kOverworldGridCols;
  }

  static constexpr int GridY(int map_id) {
    return LocalIndex(map_id) / kOverworldGridCols;
  }

  static constexpr int WorldStartMap(int world) {
    return world * kOverworldMapsPerWorld;
  }

  static constexpr int MapIdFromLocal(int world, int map_x, int map_y) {
    return WorldStartMap(world) + map_x + map_y * kOverworldGridCols;
  }

  static constexpr int MapIdFromLocalIndex(int world, int local_index) {
    return WorldStartMap(world) + local_index;
  }

  static inline ImVec2 SingleMapOrigin(int map_id) {
    return ImVec2(static_cast<float>(GridX(map_id) * kOverworldMapSizePx),
                  static_cast<float>(GridY(map_id) * kOverworldMapSizePx));
  }

  // 1x canvas origin for an entire 4096x4096 world block.
  // In Single mode all worlds share (0, 0).
  // In Unified mode the origin follows the visible packing. A hidden world
  // returns an off-canvas point so a missed visibility check cannot paint
  // over a world that is on screen.
  ImVec2 BlockOrigin(int world) const;

  // 1x canvas origin for Lyra tail pages ($A0-$BF), which form rows 4-7 of the
  // Special Overworld block.
  ImVec2 LyraTailOrigin() const;

  // 1x canvas top-left pixel origin of `map_id`.
  ImVec2 MapOrigin(int map_id) const;

  // Total 1x canvas pixel dimensions. Unified size is the packed visible
  // worlds: 4096, 8224x4096, or 8224x8224.
  ImVec2 CanvasSize() const;

  // Extent (1x canvas px) used by ZoomToFit. Unified fits the visible packing.
  ImVec2 FitExtent(int current_world, int displayed_map_count) const;

  // Map a 1x canvas pixel coordinate to {world, world-local [0, 4096) point}.
  // Returns std::nullopt in gutters, the empty south-east of the 3-world
  // arrangement, outside the packed canvas, or over a hidden world.
  std::optional<OverworldCanvasWorldPoint> WorldLocalFromCanvas(
      ImVec2 canvas_point, int current_world) const;

  // Map a 1x canvas pixel coordinate to its physical map ID (< map_count).
  std::optional<int> MapAt(ImVec2 canvas_point, int current_world,
                           int map_count = zelda3::kExpandedMapCount) const;

  float MinZoom(ImVec2 viewport_size, int current_world,
                int displayed_map_count,
                float single_min_zoom = kOverworldMinZoom) const;

  float FitScale(ImVec2 viewport_size, int current_world,
                 int displayed_map_count,
                 float max_zoom = kOverworldMaxZoom) const;

 private:
  OverworldCanvasLayoutMode mode_ = OverworldCanvasLayoutMode::kSingleWorld;
  OverworldWorldVisibility visibility_{};
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_CANVAS_OVERWORLD_CANVAS_LAYOUT_H_
