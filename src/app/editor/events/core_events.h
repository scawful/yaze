#ifndef YAZE_APP_EDITOR_EVENTS_CORE_EVENTS_H_
#define YAZE_APP_EDITOR_EVENTS_CORE_EVENTS_H_

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "app/editor/core/event_bus.h"

namespace yaze {
class Rom;

namespace editor {

class DungeonRoomStore;
class RomSession;

// =============================================================================
// ROM Lifecycle Events
// =============================================================================

/**
 * @brief Published when a ROM is successfully loaded into a session.
 *
 * Subscribers can use this to initialize ROM-dependent state, update UI,
 * or trigger data loading operations.
 */
struct RomLoadedEvent : public Event {
  Rom* rom = nullptr;
  std::string filename;
  size_t session_id = 0;

  static RomLoadedEvent Create(Rom* r, const std::string& file,
                               size_t session) {
    RomLoadedEvent e;
    e.rom = r;
    e.filename = file;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Published when a ROM is unloaded from a session.
 *
 * Subscribers should release any ROM-dependent resources and reset state.
 */
struct RomUnloadedEvent : public Event {
  size_t session_id = 0;

  static RomUnloadedEvent Create(size_t session) {
    RomUnloadedEvent e;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Published when ROM data is modified.
 *
 * Used for dirty flag tracking, cache invalidation, and WASM synchronization.
 * The address field is optional - set to 0 for bulk/unknown changes.
 */
struct RomModifiedEvent : public Event {
  Rom* rom = nullptr;
  uint32_t address = 0;
  size_t byte_count = 0;
  size_t session_id = 0;

  static RomModifiedEvent Create(Rom* r, size_t session, uint32_t addr = 0,
                                 size_t bytes = 0) {
    RomModifiedEvent e;
    e.rom = r;
    e.session_id = session;
    e.address = addr;
    e.byte_count = bytes;
    return e;
  }
};

// =============================================================================
// Session Lifecycle Events
// =============================================================================

/**
 * @brief Published when the active session changes.
 *
 * Use this to update cross-component state without tight coupling.
 */
struct SessionSwitchedEvent : public Event {
  size_t old_index = 0;
  size_t new_index = 0;
  RomSession* session = nullptr;
  bool transient = false;

  static SessionSwitchedEvent Create(size_t old_idx, size_t new_idx,
                                     RomSession* sess,
                                     bool is_transient = false) {
    SessionSwitchedEvent e;
    e.old_index = old_idx;
    e.new_index = new_idx;
    e.session = sess;
    e.transient = is_transient;
    return e;
  }
};

/**
 * @brief Published when a new session is created.
 */
struct SessionCreatedEvent : public Event {
  size_t index = 0;
  RomSession* session = nullptr;

  static SessionCreatedEvent Create(size_t idx, RomSession* sess) {
    SessionCreatedEvent e;
    e.index = idx;
    e.session = sess;
    return e;
  }
};

/**
 * @brief Published when a session is closed.
 */
struct SessionClosedEvent : public Event {
  size_t index = 0;

  static SessionClosedEvent Create(size_t idx) {
    SessionClosedEvent e;
    e.index = idx;
    return e;
  }
};

// =============================================================================
// Editor State Events
// =============================================================================

/**
 * @brief Published when the active editor changes.
 */
struct EditorSwitchedEvent : public Event {
  int editor_type = 0;  // EditorType enum value
  void* editor = nullptr;

  static EditorSwitchedEvent Create(int type, void* ed) {
    EditorSwitchedEvent e;
    e.editor_type = type;
    e.editor = ed;
    return e;
  }
};

// =============================================================================
// UI State Events
// =============================================================================

/**
 * @brief Published when selection changes in any editor.
 *
 * Subscribers can respond to selection changes for cross-component updates,
 * status bar updates, or property panel refreshes.
 */
struct SelectionChangedEvent : public Event {
  std::string
      source;  // Source editor: "overworld", "dungeon", "graphics", etc.
  std::vector<int>
      selected_ids;     // IDs of selected items (tiles, rooms, sprites, etc.)
  int primary_id = -1;  // Primary selection (first or focused item)
  size_t session_id = 0;

  static SelectionChangedEvent Create(const std::string& src,
                                      const std::vector<int>& ids,
                                      size_t session = 0) {
    SelectionChangedEvent e;
    e.source = src;
    e.selected_ids = ids;
    e.primary_id = ids.empty() ? -1 : ids.front();
    e.session_id = session;
    return e;
  }

  static SelectionChangedEvent CreateSingle(const std::string& src, int id,
                                            size_t session = 0) {
    SelectionChangedEvent e;
    e.source = src;
    e.selected_ids = {id};
    e.primary_id = id;
    e.session_id = session;
    return e;
  }

  static SelectionChangedEvent CreateEmpty(const std::string& src,
                                           size_t session = 0) {
    SelectionChangedEvent e;
    e.source = src;
    e.selected_ids = {};
    e.primary_id = -1;
    e.session_id = session;
    return e;
  }

  bool IsEmpty() const { return selected_ids.empty(); }
  size_t Count() const { return selected_ids.size(); }
};

/**
 * @brief Published when panel visibility changes.
 *
 * Use for layout persistence, analytics, or cross-panel coordination.
 * More granular than PanelToggleEvent - includes session context.
 */
struct PanelVisibilityChangedEvent : public Event {
  std::string panel_id;       // Panel identifier (may be session-prefixed)
  std::string base_panel_id;  // Base panel ID without session prefix
  std::string category;       // Panel category ("Dungeon", "Overworld", etc.)
  bool visible = false;       // New visibility state
  size_t session_id = 0;

  static PanelVisibilityChangedEvent Create(const std::string& id,
                                            const std::string& base_id,
                                            const std::string& cat, bool vis,
                                            size_t session = 0) {
    PanelVisibilityChangedEvent e;
    e.panel_id = id;
    e.base_panel_id = base_id;
    e.category = cat;
    e.visible = vis;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Published when zoom level changes in any canvas/editor.
 *
 * Use for synchronized zoom across linked views or status bar updates.
 */
struct ZoomChangedEvent : public Event {
  std::string
      source;  // Source canvas: "overworld_canvas", "dungeon_canvas", etc.
  float old_zoom = 1.0f;  // Previous zoom level
  float new_zoom = 1.0f;  // New zoom level
  size_t session_id = 0;

  static ZoomChangedEvent Create(const std::string& src, float old_z,
                                 float new_z, size_t session = 0) {
    ZoomChangedEvent e;
    e.source = src;
    e.old_zoom = old_z;
    e.new_zoom = new_z;
    e.session_id = session;
    return e;
  }

  float GetZoomDelta() const { return new_zoom - old_zoom; }
  float GetZoomRatio() const {
    return old_zoom > 0.0f ? new_zoom / old_zoom : 1.0f;
  }
  bool IsZoomIn() const { return new_zoom > old_zoom; }
  bool IsZoomOut() const { return new_zoom < old_zoom; }
};

// =============================================================================
// Navigation Request Events (cross-editor navigation)
// =============================================================================

/**
 * @brief Request to navigate to a specific dungeon room.
 *
 * Published by components that want to trigger room navigation without
 * direct coupling to the dungeon editor (e.g., entrance lists, room links).
 */
struct JumpToRoomRequestEvent : public Event {
  int room_id = -1;
  size_t session_id = 0;

  static JumpToRoomRequestEvent Create(int room, size_t session = 0) {
    JumpToRoomRequestEvent e;
    e.room_id = room;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Request to open the Object Tile Editor on a specific dungeon door.
 */
struct OpenDoorTileEditorRequestEvent : public Event {
  int room_id = -1;
  size_t door_index = 0;
  DungeonRoomStore* rooms = nullptr;
  size_t session_id = 0;

  static OpenDoorTileEditorRequestEvent Create(int room, size_t door,
                                               DungeonRoomStore* store,
                                               size_t session = 0) {
    OpenDoorTileEditorRequestEvent e;
    e.room_id = room;
    e.door_index = door;
    e.rooms = store;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Request to navigate to a specific overworld map.
 *
 * Published by components that want to trigger map navigation without
 * direct coupling to the overworld editor (e.g., entrance destinations).
 */
struct JumpToMapRequestEvent : public Event {
  int map_id = -1;
  int tile_x = -1;
  int tile_y = -1;
  size_t session_id = 0;

  static JumpToMapRequestEvent Create(int map, size_t session = 0) {
    JumpToMapRequestEvent e;
    e.map_id = map;
    e.session_id = session;
    return e;
  }

  static JumpToMapRequestEvent CreateAt(int map, int tile_x, int tile_y,
                                        size_t session = 0) {
    JumpToMapRequestEvent e;
    e.map_id = map;
    e.tile_x = tile_x;
    e.tile_y = tile_y;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Request to navigate to a specific message ID.
 *
 * Published by components that want to open the Message editor at a specific
 * text/message ID (vanilla or expanded).
 */
struct JumpToMessageRequestEvent : public Event {
  int message_id = -1;
  size_t session_id = 0;

  static JumpToMessageRequestEvent Create(int message, size_t session = 0) {
    JumpToMessageRequestEvent e;
    e.message_id = message;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Request to open the Message editor's New Message form, prefilled.
 *
 * Published by the Sprite Directory so a hint or quest NPC idea can become a
 * draft message with its speaker recorded. Nothing is created until the user
 * presses Create in the form; `on_created` then runs with the new message ID.
 */
struct CreateMessageRequestEvent : public Event {
  int sprite_id = -1;          // Speaker sprite; -1 = none.
  int subtype = -1;            // Speaker variant; -1 = any.
  int overworld_map_id = -1;   // Optional overworld map ($00-$BF); -1 = none.
  int dungeon_room_id = -1;    // Optional dungeon room ($000-$13F); -1 = none.
  std::string quest_or_event;  // Optional quest or story event label/ID.
  std::string purpose;         // "Hint NPC", "Small quest NPC", ...
  std::string where;           // Free text: area, room, or quest step.
  std::string text;            // Draft dialogue in message markup.
  std::string note;            // Shared note saved beside the message.
  std::string author;          // Who proposed it, e.g. a dialogue reviewer.
  size_t session_id = 0;
  std::function<void(int message_id)> on_created;
};

/**
 * @brief Request to open the Sprite Editor's Sprite Directory at a sprite ID.
 */
struct JumpToSpriteDirectoryRequestEvent : public Event {
  int sprite_id = -1;
  size_t session_id = 0;

  static JumpToSpriteDirectoryRequestEvent Create(int sprite,
                                                  size_t session = 0) {
    JumpToSpriteDirectoryRequestEvent e;
    e.sprite_id = sprite;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Request to open and center the Story Event Graph on an event ID.
 */
struct JumpToStoryEventRequestEvent : public Event {
  std::string event_id;
  size_t session_id = 0;

  static JumpToStoryEventRequestEvent Create(std::string id,
                                             size_t session = 0) {
    JumpToStoryEventRequestEvent e;
    e.event_id = std::move(id);
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Request to navigate to an assembly symbol definition.
 *
 * Published by components that want to open the Assembly editor at a specific
 * label/routine name (stable identifier). The editor resolves the current
 * file/line dynamically so the story graph does not need brittle file:line
 * references.
 */
struct JumpToAssemblySymbolRequestEvent : public Event {
  std::string symbol;
  size_t session_id = 0;

  static JumpToAssemblySymbolRequestEvent Create(std::string sym,
                                                 size_t session = 0) {
    JumpToAssemblySymbolRequestEvent e;
    e.symbol = std::move(sym);
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Request to navigate to a custom manifest graphics sheet asset.
 *
 * Published by editors (such as Sprite Editor or Dungeon Wall-Kit Studio) to
 * focus a CustomGfxManifest asset in Sheet Browser -> Custom Sheets and
 * optionally open a specific page in Pixel Editor.
 */
struct JumpToCustomSheetRequestEvent : public Event {
  std::string asset_id;
  std::optional<size_t> page_index;
  bool open_pixel_editor = false;
  size_t session_id = 0;

  static JumpToCustomSheetRequestEvent Create(
      std::string id, std::optional<size_t> page = std::nullopt,
      bool open_editor = false, size_t session = 0) {
    JumpToCustomSheetRequestEvent e;
    e.asset_id = std::move(id);
    e.page_index = page;
    e.open_pixel_editor = open_editor;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Request to jump directly to a graphics sheet (0x00-0xDF) in GraphicsEditor.
 */
struct JumpToGraphicsSheetRequestEvent : public Event {
  uint16_t sheet_id = 0;
  size_t session_id = 0;

  static JumpToGraphicsSheetRequestEvent Create(uint16_t sheet,
                                                size_t session = 0) {
    JumpToGraphicsSheetRequestEvent e;
    e.sheet_id = sheet;
    e.session_id = session;
    return e;
  }
};

/**
 * @brief Request to seed the Agent Runner with context and a prompt.
 *
 * Published by Planning Ops or Review Desk actions so panels can hand work
 * items off to the runner without direct controller coupling.
 */
struct AgentPromptSeedRequestEvent : public Event {
  std::string title;
  std::string context;
  std::string prompt;
  bool open_drawer = true;
  size_t session_id = 0;

  static AgentPromptSeedRequestEvent Create(std::string item_title,
                                            std::string item_context,
                                            std::string item_prompt,
                                            bool open = true,
                                            size_t session = 0) {
    AgentPromptSeedRequestEvent e;
    e.title = std::move(item_title);
    e.context = std::move(item_context);
    e.prompt = std::move(item_prompt);
    e.open_drawer = open;
    e.session_id = session;
    return e;
  }
};

// =============================================================================
// UI Action Request Events (activity bar, menus, shortcuts)
// =============================================================================

/**
 * @brief Activity bar or menu action request.
 *
 * Published when user clicks activity bar icons or triggers menu commands.
 * Allows decoupling between UI triggers and action handlers.
 */
struct UIActionRequestEvent : public Event {
  enum class Action {
    kShowEmulator,
    kShowSettings,
    kShowPanelBrowser,
    kShowSearch,
    kShowShortcuts,
    kShowCommandPalette,
    kShowHelp,
    kShowAgentChatSidebar,
    kShowAgentProposalsSidebar,
    kOpenRom,
    kSaveRom,
    kUndo,
    kRedo,
    kShowOracleRam,
    kResetLayout,
  };

  Action action;
  size_t session_id = 0;

  static UIActionRequestEvent Create(Action act, size_t session = 0) {
    UIActionRequestEvent e;
    e.action = act;
    e.session_id = session;
    return e;
  }

  // Convenience factory methods
  static UIActionRequestEvent ShowEmulator(size_t session = 0) {
    return Create(Action::kShowEmulator, session);
  }
  static UIActionRequestEvent ShowSettings(size_t session = 0) {
    return Create(Action::kShowSettings, session);
  }
  static UIActionRequestEvent ShowCommandPalette(size_t session = 0) {
    return Create(Action::kShowCommandPalette, session);
  }
  static UIActionRequestEvent ShowAgentChatSidebar(size_t session = 0) {
    return Create(Action::kShowAgentChatSidebar, session);
  }
  static UIActionRequestEvent ShowAgentProposalsSidebar(size_t session = 0) {
    return Create(Action::kShowAgentProposalsSidebar, session);
  }
  static UIActionRequestEvent OpenRom(size_t session = 0) {
    return Create(Action::kOpenRom, session);
  }
  static UIActionRequestEvent SaveRom(size_t session = 0) {
    return Create(Action::kSaveRom, session);
  }
  static UIActionRequestEvent Undo(size_t session = 0) {
    return Create(Action::kUndo, session);
  }
  static UIActionRequestEvent Redo(size_t session = 0) {
    return Create(Action::kRedo, session);
  }
};

/**
 * @brief Sidebar visibility state change notification.
 *
 * Published when sidebar or side panel visibility changes.
 */
struct SidebarStateChangedEvent : public Event {
  bool sidebar_visible = false;
  bool panel_expanded = false;

  static SidebarStateChangedEvent Create(bool visible, bool expanded) {
    SidebarStateChangedEvent e;
    e.sidebar_visible = visible;
    e.panel_expanded = expanded;
    return e;
  }
};

// =============================================================================
// Frame Lifecycle Events (for deferred action consolidation)
// =============================================================================

/**
 * @brief Published at the beginning of each frame (pre-ImGui).
 *
 * Use for operations that do not require a valid ImGui frame.
 */
struct FrameBeginEvent : public Event {
  float delta_time = 0.0f;

  static FrameBeginEvent Create(float dt) {
    FrameBeginEvent e;
    e.delta_time = dt;
    return e;
  }
};

/**
 * @brief Published after ImGui::NewFrame and dockspace creation.
 *
 * Use for operations that need a valid ImGui frame/window (e.g., DockBuilder).
 */
struct FrameGuiBeginEvent : public Event {
  float delta_time = 0.0f;

  static FrameGuiBeginEvent Create(float dt) {
    FrameGuiBeginEvent e;
    e.delta_time = dt;
    return e;
  }
};

/**
 * @brief Published at the end of each frame.
 *
 * Use for cleanup operations or state finalization.
 */
struct FrameEndEvent : public Event {
  float delta_time = 0.0f;

  static FrameEndEvent Create(float dt) {
    FrameEndEvent e;
    e.delta_time = dt;
    return e;
  }
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_EVENTS_CORE_EVENTS_H_
