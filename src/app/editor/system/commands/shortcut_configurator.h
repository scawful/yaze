#ifndef YAZE_APP_EDITOR_SYSTEM_SHORTCUT_CONFIGURATOR_H_
#define YAZE_APP_EDITOR_SYSTEM_SHORTCUT_CONFIGURATOR_H_

#include <functional>

#include "app/editor/editor.h"
#include "app/editor/system/commands/shortcut_manager.h"

namespace yaze {
namespace editor {

class EditorManager;
class EditorRegistry;
class MenuOrchestrator;
class RomFileManager;
class ProjectManager;
class SessionCoordinator;
class UICoordinator;
class WorkspaceManager;
class PopupManager;
class ToastManager;
class WorkspaceWindowManager;

// Forward declaration
class UserSettings;

struct ShortcutDependencies {
  EditorManager* editor_manager = nullptr;
  EditorRegistry* editor_registry = nullptr;
  MenuOrchestrator* menu_orchestrator = nullptr;
  RomFileManager* rom_file_manager = nullptr;
  ProjectManager* project_manager = nullptr;
  SessionCoordinator* session_coordinator = nullptr;
  UICoordinator* ui_coordinator = nullptr;
  WorkspaceManager* workspace_manager = nullptr;
  PopupManager* popup_manager = nullptr;
  ToastManager* toast_manager = nullptr;
  WorkspaceWindowManager* window_manager = nullptr;
  UserSettings* user_settings = nullptr;
};

// Editor behind the focused workspace panel, or the selected editor for
// commands invoked outside an editor panel. File actions use the session.
Editor* ResolveEditorForEditCommand(EditorManager* manager);
inline Editor* ResolveEditTarget(EditorManager* manager) {
  return ResolveEditorForEditCommand(manager);
}

void ConfigureEditorShortcuts(const ShortcutDependencies& deps,
                              ShortcutManager* shortcut_manager);

void ConfigureMenuShortcuts(const ShortcutDependencies& deps,
                            ShortcutManager* shortcut_manager);

/**
 * @brief Apply persisted global/editor rebinds (UserSettings global_shortcuts
 * and editor_shortcuts) to already-registered shortcuts.
 *
 * An empty stored binding unbinds the shortcut; unknown names and
 * unparseable bindings are ignored.
 */
void ApplyUserShortcutOverrides(const UserSettings& user_settings,
                                ShortcutManager* shortcut_manager);

/**
 * @brief Final configuration pass: apply user rebinds, then register panel
 * toggle shortcuts.
 *
 * Calls ApplyUserShortcutOverrides() when deps.user_settings is set, then
 * registers "view.toggle.<card_id>" shortcuts (Scope::kPanel, owned by the
 * panel category's editor).
 * @param deps Shortcut dependencies
 * @param shortcut_manager The shortcut manager to register with
 *
 * User panel bindings win; otherwise WindowDescriptor.shortcut_hint is used,
 * but only when it does not collide with an existing binding.
 */
void ConfigurePanelShortcuts(const ShortcutDependencies& deps,
                             ShortcutManager* shortcut_manager);

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_SYSTEM_SHORTCUT_CONFIGURATOR_H_
