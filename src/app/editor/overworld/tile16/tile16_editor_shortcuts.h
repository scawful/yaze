#ifndef YAZE_APP_EDITOR_OVERWORLD_TILE16_EDITOR_SHORTCUTS_H
#define YAZE_APP_EDITOR_OVERWORLD_TILE16_EDITOR_SHORTCUTS_H

#include <cstdint>
#include <optional>

namespace yaze {
namespace editor {

struct Tile16NumericShortcutResult {
  std::optional<int> quadrant_focus;
  std::optional<uint8_t> palette_id;
};

/// Input snapshot for gating Tile16 editor keyboard shortcuts against text
/// inputs, active widgets, and open popups/modals.
struct Tile16ShortcutGateInput {
  bool window_focused = false;
  bool any_item_active = false;
  bool want_text_input = false;
  bool any_popup_open = false;
};

/// Returns true only when the Tile16 editor owns keyboard focus and neither a
/// text field, an active widget, nor a popup/menu is capturing input.
inline bool ShouldHandleTile16EditorShortcuts(
    const Tile16ShortcutGateInput& input) {
  return input.window_focused && !input.any_item_active &&
         !input.want_text_input && !input.any_popup_open;
}

/// Returns true only for unmodified bare-key editor actions (no Ctrl/Cmd/Alt).
inline bool CanFireBareTile16Key(bool ctrl_held, bool alt_held,
                                 bool super_held = false) {
  return !ctrl_held && !alt_held && !super_held;
}

inline Tile16NumericShortcutResult ResolveTile16NumericShortcut(
    bool ctrl_held, int number_index) {
  Tile16NumericShortcutResult result;
  if (number_index < 0 || number_index > 7) {
    return result;
  }

  if (ctrl_held) {
    result.palette_id = static_cast<uint8_t>(number_index);
    return result;
  }

  if (number_index <= 3) {
    result.quadrant_focus = number_index;
  }
  return result;
}

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_OVERWORLD_TILE16_EDITOR_SHORTCUTS_H
