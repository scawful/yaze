#ifndef YAZE_APP_EDITOR_SYSTEM_EDITOR_ACTIVATOR_H_
#define YAZE_APP_EDITOR_SYSTEM_EDITOR_ACTIVATOR_H_

#include <cstddef>
#include <functional>
#include <optional>
#include <string>

#include "absl/status/status.h"
#include "app/editor/editor.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/registry/event_bus.h"

namespace yaze {
namespace editor {

// Forward declarations
class EditorSet;
class WorkspaceWindowManager;
class LayoutManager;
class UICoordinator;
class ToastManager;
struct CreateMessageRequestEvent;

/**
 * @class EditorActivator
 * @brief Handles editor switching, layout initialization, and jump-to navigation
 *
 * Extracted from EditorManager to reduce cognitive complexity.
 * Centralizes editor activation logic:
 * - SwitchToEditor: Toggle/activate editors with panel management
 * - InitializeEditorLayout: Set up DockBuilder layouts for editors
 * - JumpToDungeonRoom/JumpToOverworldMap: Cross-editor navigation
 */
class EditorActivator {
 public:
  struct Dependencies {
    WorkspaceWindowManager* window_manager = nullptr;
    LayoutManager* layout_manager = nullptr;
    UICoordinator* ui_coordinator = nullptr;
    RightDrawerManager* right_drawer_manager = nullptr;
    ToastManager* toast_manager = nullptr;
    EventBus* event_bus = nullptr;  // For navigation event subscriptions
    std::function<absl::Status(EditorType)> ensure_editor_assets_loaded;
    std::function<EditorSet*()> get_current_editor_set;
    std::function<size_t()> get_current_session_id;
    std::function<void(std::function<void()>)> queue_deferred_action;
  };

  EditorActivator() = default;
  ~EditorActivator() = default;

  void Initialize(const Dependencies& deps);

  /**
   * @brief Switch to an editor, optionally forcing visibility
   * @param type The editor type to switch to
   * @param force_visible If true, always make editor visible
   * @param from_dialog If true, keep editor selection dialog open
   */
  void SwitchToEditor(EditorType type, bool force_visible = false,
                      bool from_dialog = false);

  /**
   * @brief Initialize the DockBuilder layout for an editor
   * @param type The editor type to initialize layout for
   */
  void InitializeEditorLayout(EditorType type);

  /**
   * @brief Jump to a specific dungeon room
   * @param room_id The ID of the dungeon room to jump to
   */
  void JumpToDungeonRoom(int room_id);

  /**
   * @brief Jump to a specific overworld map
   * @param map_id The ID of the overworld map to jump to
   */
  void JumpToOverworldMap(int map_id);
  void JumpToOverworldTile(int map_id, int tile_x, int tile_y);

  /**
   * @brief Jump to a specific message ID in the Message editor.
   * @param message_id Vanilla or expanded message ID.
   */
  void JumpToMessage(int message_id);
  void OpenNewMessageForm(const CreateMessageRequestEvent& request);

  /**
   * @brief Jump to a sprite ID in the Sprite Editor's Sprite Directory panel.
   * @param sprite_id Sprite ID ($00-$FF).
   */
  void JumpToSpriteDirectory(int sprite_id);

  /**
   * @brief Open and focus the Story Event Graph panel on an event ID.
   * @param event_id Story event identifier (e.g., "EV-011").
   */
  void JumpToStoryEvent(const std::string& event_id);

  /**
   * @brief Jump to an assembly symbol definition in the Assembly editor.
   * @param symbol Label/routine name (e.g., "HouseTag_TelepathicPlea").
   */
  void JumpToAssemblySymbol(const std::string& symbol);

  /**
   * @brief Jump to a custom manifest asset in the Graphics editor.
   * @param asset_id CustomGfxManifest asset ID.
   * @param page_index Optional 0-based page index to open in Pixel Editor.
   * @param open_pixel_editor When true, opens page_index (default 0) in Pixel Editor.
   */
  void JumpToCustomSheet(const std::string& asset_id,
                         std::optional<size_t> page_index = std::nullopt,
                         bool open_pixel_editor = false);

 private:
  void ActivatePanelBasedEditor(EditorType type, Editor* editor);
  void DeactivatePanelBasedEditor(EditorType type, Editor* editor,
                                  EditorSet* editor_set);
  void QueueEditorLayoutInitialization(EditorType type);
  void HandleNonEditorClassSwitch(EditorType type, bool force_visible);

  Dependencies deps_;
  bool initialized_ = false;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_SYSTEM_EDITOR_ACTIVATOR_H_
