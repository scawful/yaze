#ifndef YAZE_APP_EDITOR_MENU_MENU_SHORTCUT_LABELS_H_
#define YAZE_APP_EDITOR_MENU_MENU_SHORTCUT_LABELS_H_

#include <string>

#include "absl/strings/string_view.h"

namespace yaze {
namespace editor {

class ShortcutManager;

// Returns the display label ("Ctrl+Shift+Z", "Cmd+O", ...) for the live
// binding registered under `action` in `shortcut_manager`, or an empty string
// when the manager is null, the action is unknown, or the action has no keys.
//
// Menus must use this instead of hard-coded key hints so a label can never
// drift from the binding that actually fires. Menus should reference primary
// action names ("Redo", "Window Browser"), not palette-only aliases
// ("Redo (Alt)", legacy "Panel ..." names).
std::string ShortcutLabelForAction(const ShortcutManager* shortcut_manager,
                                   absl::string_view action);

// Normalizes a raw shortcut hint string (for example "Ctrl+Shift+P",
// "Ctrl+Alt+1", "Alt+1", or macOS symbols like "⌘+S" / "⇧⌘Z") into the active
// platform's display label ("Cmd+Shift+P", "Cmd+Opt+1", "Opt+1" on macOS;
// "Ctrl+..." / "Alt+..." elsewhere). Returns an empty string when the hint is
// empty or whitespace-only, and falls back to the trimmed input if the hint is
// not a parseable single chord.
std::string FormatShortcutHint(absl::string_view shortcut_hint);

// Resolves the menu shortcut label for a panel/window descriptor.
// Prefers the live "view.toggle.<card_id>" binding in `shortcut_manager`
// (honoring user rebinds and explicit unbinds); falls back to
// FormatShortcutHint(fallback_hint) when no panel toggle shortcut is present.
std::string ShortcutLabelForPanel(const ShortcutManager* shortcut_manager,
                                  absl::string_view card_id,
                                  absl::string_view fallback_hint = "");

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_MENU_MENU_SHORTCUT_LABELS_H_
