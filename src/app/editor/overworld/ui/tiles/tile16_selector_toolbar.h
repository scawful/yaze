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

// Pure gate for the Tile16 selector's Ctrl/Cmd+Shift+D clone shortcut.
inline bool ShouldTriggerTile16CloneShortcut(
    bool window_focused, bool primary_held, bool shift_held, bool alt_held,
    bool want_text_input, bool any_popup_open, bool key_d_pressed) {
  return window_focused && primary_held && shift_held && !alt_held &&
         !want_text_input && !any_popup_open && key_d_pressed;
}

// Uses the current window width. The owner applies actions to its document.
Tile16ToolbarAction DrawTile16SelectorToolbar(const Tile16UsageSnapshot& usage,
                                              Tile16UsageFilter filter,
                                              int selected_tile);

}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_TILES_TILE16_SELECTOR_TOOLBAR_H_
