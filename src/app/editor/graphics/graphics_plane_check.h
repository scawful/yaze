#pragma once

#include <algorithm>
#include <optional>

#include "absl/status/status.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "zelda3/game_data.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze::editor {

// GraphicsSheetPixels can fall back to the currently displayed sheet.
// A write must address an actual plane, even if both worlds look identical.
inline absl::Status CheckGraphicsPlane(
    const GraphicsEditorState& state, uint16_t sheet,
    std::optional<zelda3::GfxSheetWindowWorld> plane, bool require_visible) {
  if (plane.has_value() != CanEditOosgWorldSheet(state, sheet))
    return absl::FailedPreconditionError("The sheet's world binding changed.");
  if (!plane)
    return absl::OkStatus();
  const auto world = *plane;
  if (require_visible && state.oosg_edit_world != world)
    return absl::FailedPreconditionError("World changed. Preview again.");
  const auto& data = *state.game_data;
  const size_t w = static_cast<size_t>(world);
  bool present = false;
  if (const auto& window = data.gfx_sheet_window; window) {
    present = window->ContainsSheet(sheet) && w < window->world_count &&
              w < data.window_graphics_buffers.size() &&
              data.window_graphics_buffers[w].size() >=
                  (sheet - window->window_base + 1u) *
                      zelda3::GraphicsSheetStore::kSheetBytes;
  } else if (w < data.source_world_sheet_pixels.size()) {
    const auto& rows = data.source_world_sheet_pixels[w];
    const auto row = rows.find(sheet);
    present = row != rows.end() &&
              row->second.size() == zelda3::GraphicsSheetStore::kSheetBytes;
    if (row == rows.end() &&
        world == zelda3::GfxSheetWindowWorld::kSpecialWorld) {
      const auto legacy = data.special_world_sheet_pixels.find(sheet);
      present =
          legacy != data.special_world_sheet_pixels.end() &&
          legacy->second.size() == zelda3::GraphicsSheetStore::kSheetBytes;
    }
  }
  if (!present)
    return absl::FailedPreconditionError(
        "Select a loaded world for this sheet.");

  if (state.oosg_edit_world == world) {
    const auto* store = ActiveSheetStore(state);
    if (!store || !store->HasSheet(sheet))
      return absl::FailedPreconditionError("Sheet is no longer loaded.");
    const auto visible = store->Sheet(sheet);
    const auto physical = data.GraphicsSheetPixels(sheet, world);
    if (physical.size() != visible.size() ||
        !std::equal(visible.begin(), visible.end(), physical.begin()))
      return absl::FailedPreconditionError(
          "Reload this world's sheet and preview again.");
  }
  return absl::OkStatus();
}

}  // namespace yaze::editor
