#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_FLY_LOCATION_LAYER_H
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_FLY_LOCATION_LAYER_H

#include <string>

#include "absl/strings/str_format.h"
#include "absl/types/span.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/gui/canvas/canvas_state.h"
#include "imgui/imgui.h"
#include "zelda3/common.h"
#include "zelda3/overworld/fly_locations.h"

namespace yaze {
class Rom;
namespace project {
struct YazeProject;
}  // namespace project

namespace editor {

// Canvas point of a fly marker. Coordinates are 1x canvas pixels and already
// include the unified-layout block origin from MapOrigin, so the caller draws
// them with the unshifted canvas runtime.
struct FlyMarkerPoint {
  int x = 0;
  int y = 0;
  bool visible = false;
};

inline std::string FormatFlyLocationLabel(const zelda3::FlyLocation& location) {
  const int pin = location.pin_index + 1;
  if (location.label.empty()) {
    return absl::StrFormat("Fly %d", pin);
  }
  return absl::StrFormat("Fly %d: %s", pin, location.label);
}

// Map-local drop-off placed on MapOrigin. World pixels stay world pixels;
// MapOrigin supplies the block offset the unified canvas adds on top.
inline FlyMarkerPoint FlyMarkerCanvasPoint(const OverworldCanvasLayout& layout,
                                           const zelda3::FlyLocation& location,
                                           int current_world) {
  FlyMarkerPoint point;
  if (location.map_id < 0 || location.map_id >= zelda3::kExpandedMapCount) {
    return point;
  }
  const int world = OverworldCanvasLayout::WorldForMap(location.map_id);
  if (world < 0 || world >= kOverworldWorldCount) {
    return point;
  }
  if (!layout.IsUnified() && world != current_world) {
    return point;
  }
  if (layout.IsUnified() && !layout.IsWorldVisible(world)) {
    return point;
  }
  const int local_x =
      location.x -
      OverworldCanvasLayout::GridX(location.map_id) * kOverworldMapSizePx;
  const int local_y =
      location.y -
      OverworldCanvasLayout::GridY(location.map_id) * kOverworldMapSizePx;
  const ImVec2 origin = layout.MapOrigin(location.map_id);
  point.x = static_cast<int>(origin.x) + local_x;
  point.y = static_cast<int>(origin.y) + local_y;
  point.visible = true;
  return point;
}

// Draws read-only bird markers. Tooltips are suppressed when an editable
// entity is already under the cursor so that hover stays on the entity.
void DrawFlyLocations(const gui::CanvasRuntime& runtime,
                      const OverworldCanvasLayout& layout, int current_world,
                      absl::Span<const zelda3::FlyLocation> locations,
                      bool draw_labels, bool allow_tooltip);

// Project symbol lookup for the two expanded travel worlds. Empty when the
// project has no symbol file. Addresses are SNES, ready for LoadFlyLocations.
zelda3::FlySymbolLookup MakeFlySymbolLookup(
    const project::YazeProject* project);

// Symbol names of the expanded travel tables. Kept here, next to the editor,
// so the ROM parser does not grow hack-specific identifiers.
absl::Span<const zelda3::ExpandedFlyTable> EditorExpandedFlyTables();

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_FLY_LOCATION_LAYER_H
