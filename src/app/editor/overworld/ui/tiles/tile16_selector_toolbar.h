#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_SELECTOR_TOOLBAR_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_SELECTOR_TOOLBAR_H_

#include "app/editor/overworld/tile16/tile16_slot_index.h"

namespace yaze::editor {

struct Tile16ToolbarAction {
  std::optional<Tile16UsageFilter> filter;
  std::optional<int> select_tile;
  bool clone_selected = false;
};

// Shares the nine usage filters between the painting palette and tile editor.
std::optional<Tile16UsageFilter> DrawTile16UsagePicker(
    const char* id, const char* automation_id, const Tile16UsageSnapshot* usage,
    Tile16UsageFilter filter);

// Uses the current window width. The owner applies actions to its document.
Tile16ToolbarAction DrawTile16SelectorToolbar(const Tile16UsageSnapshot& usage,
                                              Tile16UsageFilter filter,
                                              int selected_tile);

}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_SELECTOR_TOOLBAR_H_
