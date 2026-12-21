#include "editor_activator.h"

#include "app/editor/code/assembly_editor.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/message/message_editor.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/session_types.h"
#include "app/editor/shell/coordinator/ui_coordinator.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/sprite/sprite_editor.h"
#include "app/editor/system/workspace/editor_registry.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/animation/animator.h"
#include "app/gui/core/icons.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/log.h"
#include "zelda3/common.h"

namespace yaze {
namespace editor {

void EditorActivator::Initialize(const Dependencies& deps) {
  deps_ = deps;
  initialized_ = true;

  // Subscribe to navigation events via EventBus
  if (deps_.event_bus) {
    deps_.event_bus->Subscribe<JumpToRoomRequestEvent>(
        [this](const JumpToRoomRequestEvent& event) {
          JumpToDungeonRoom(event.room_id);
        });

    deps_.event_bus->Subscribe<OpenDoorTileEditorRequestEvent>(
        [this](const OpenDoorTileEditorRequestEvent&) {
          if (deps_.window_manager) {
            const size_t session_id = deps_.get_current_session_id
                                          ? deps_.get_current_session_id()
                                          : 0;
            deps_.window_manager->OpenWindow(session_id,
                                             "dungeon.object_tile_editor");
          }
        });

    deps_.event_bus->Subscribe<JumpToMapRequestEvent>(
        [this](const JumpToMapRequestEvent& event) {
          if (event.tile_x >= 0 && event.tile_y >= 0) {
            JumpToOverworldTile(event.map_id, event.tile_x, event.tile_y);
          } else {
            JumpToOverworldMap(event.map_id);
          }
        });

    deps_.event_bus->Subscribe<JumpToMessageRequestEvent>(
        [this](const JumpToMessageRequestEvent& event) {
          JumpToMessage(event.message_id);
        });

    deps_.event_bus->Subscribe<CreateMessageRequestEvent>(
        [this](const CreateMessageRequestEvent& event) {
          OpenNewMessageForm(event);
        });

    deps_.event_bus->Subscribe<JumpToAssemblySymbolRequestEvent>(
        [this](const JumpToAssemblySymbolRequestEvent& event) {
          JumpToAssemblySymbol(event.symbol);
        });

    deps_.event_bus->Subscribe<JumpToCustomSheetRequestEvent>(
        [this](const JumpToCustomSheetRequestEvent& event) {
          JumpToCustomSheet(event.asset_id, event.page_index,
                            event.open_pixel_editor);
        });

    deps_.event_bus->Subscribe<JumpToGraphicsSheetRequestEvent>(
        [this](const JumpToGraphicsSheetRequestEvent& event) {
          auto* editor_set = deps_.get_current_editor_set
                                 ? deps_.get_current_editor_set()
                                 : nullptr;
          if (!editor_set) {
            return;
          }
          if (deps_.ensure_editor_assets_loaded) {
            (void)deps_.ensure_editor_assets_loaded(EditorType::kGraphics);
          }
          SwitchToEditor(EditorType::kGraphics, /*force_visible=*/true);
          if (auto* graphics = editor_set->GetGraphicsEditor()) {
            graphics->SelectSheet(event.sheet_id);
          }
        });

    deps_.event_bus->Subscribe<JumpToSpriteDirectoryRequestEvent>(
        [this](const JumpToSpriteDirectoryRequestEvent& event) {
          JumpToSpriteDirectory(event.sprite_id);
        });

    deps_.event_bus->Subscribe<JumpToStoryEventRequestEvent>(
        [this](const JumpToStoryEventRequestEvent& event) {
          JumpToStoryEvent(event.event_id);
        });

    LOG_INFO("EditorActivator", "Subscribed to navigation events");
  }
}

void EditorActivator::SwitchToEditor(EditorType editor_type, bool force_visible,
                                     bool from_dialog) {
  if (!initialized_) {
    LOG_WARN("EditorActivator", "Not initialized, cannot switch editor");
    return;
  }

  // Avoid touching ImGui docking state when outside a frame
  ImGuiContext* imgui_ctx = ImGui::GetCurrentContext();
  const bool frame_active = imgui_ctx != nullptr && imgui_ctx->WithinFrameScope;
  if (!frame_active && deps_.queue_deferred_action) {
    const bool validate_session =
        static_cast<bool>(deps_.get_current_session_id);
    const size_t expected_session_id =
        validate_session ? deps_.get_current_session_id() : 0;
    deps_.queue_deferred_action([this, editor_type, force_visible, from_dialog,
                                 validate_session, expected_session_id]() {
      if (validate_session &&
          (!deps_.get_current_session_id ||
           deps_.get_current_session_id() != expected_session_id)) {
        return;
      }
      SwitchToEditor(editor_type, force_visible, from_dialog);
    });
    return;
  }

  // If NOT coming from dialog, close editor selection UI
  if (!from_dialog && deps_.ui_coordinator) {
    deps_.ui_coordinator->SetEditorSelectionVisible(false);
  }

  auto* editor_set =
      deps_.get_current_editor_set ? deps_.get_current_editor_set() : nullptr;
  if (!editor_set) {
    return;
  }

  if (deps_.ensure_editor_assets_loaded) {
    switch (editor_type) {
      case EditorType::kAssembly:
      case EditorType::kDungeon:
      case EditorType::kGraphics:
      case EditorType::kMessage:
      case EditorType::kMusic:
      case EditorType::kOverworld:
      case EditorType::kPalette:
      case EditorType::kPlanning:
      case EditorType::kScreen:
      case EditorType::kSprite: {
        const auto status = deps_.ensure_editor_assets_loaded(editor_type);
        if (!status.ok()) {
          if (deps_.toast_manager) {
            deps_.toast_manager->Show(
                "Failed to prepare editor: " + std::string(status.message()),
                ToastType::kError);
          }
          return;
        }
        break;
      }
      default:
        break;
    }
  }

  // Toggle the editor in the active editors list
  for (auto* editor : editor_set->active_editors_) {
    if (editor->type() == editor_type) {
      if (force_visible) {
        editor->set_active(true);
      } else {
        editor->toggle_active();
      }

      if (EditorRegistry::IsPanelBasedEditor(editor_type)) {
        if (*editor->active()) {
          // Smooth transition: fade out old, then fade in new
          // Panel refresh handled by OnEditorSwitch below
          ActivatePanelBasedEditor(editor_type, editor);
        } else {
          DeactivatePanelBasedEditor(editor_type, editor, editor_set);
        }
      }
      return;
    }
  }

  // Handle non-editor-class cases (Assembly, Emulator, Hex, Settings, Agent)
  HandleNonEditorClassSwitch(editor_type, force_visible);
}

void EditorActivator::ActivatePanelBasedEditor(EditorType type,
                                               Editor* editor) {
  if (!deps_.window_manager)
    return;

  std::string old_category = deps_.window_manager->GetActiveCategory();
  std::string new_category = EditorRegistry::GetEditorCategory(type);

  // Only trigger OnEditorSwitch if category actually changes
  if (old_category != new_category) {
    // Kill any in-flight panel transitions from the previous editor so the
    // new editor's windows start their fade from a clean state. Without this,
    // stale alpha values leave old bitmap surfaces ghosted during the switch.
    gui::GetAnimator().ClearWorkspaceTransitionState();
    deps_.window_manager->OnEditorSwitch(old_category, new_category);
  }

  // Activate the layout context on every editor activation. LayoutManager
  // builds the default tree only once, but repeated calls refresh the live
  // editor/session context used by lazy first-open panel docking.
  if (deps_.layout_manager) {
    QueueEditorLayoutInitialization(type);
  }
}

void EditorActivator::DeactivatePanelBasedEditor(EditorType type,
                                                 Editor* editor,
                                                 EditorSet* editor_set) {
  if (!deps_.window_manager || !editor_set)
    return;

  // Switch to another active panel-based editor
  for (auto* other : editor_set->active_editors_) {
    if (*other->active() && EditorRegistry::IsPanelBasedEditor(other->type()) &&
        other != editor) {
      std::string old_category = deps_.window_manager->GetActiveCategory();
      std::string new_category =
          EditorRegistry::GetEditorCategory(other->type());
      if (old_category != new_category) {
        gui::GetAnimator().ClearWorkspaceTransitionState();
        deps_.window_manager->OnEditorSwitch(old_category, new_category);
      }

      // The fallback editor was already active, so it does not pass through
      // ActivatePanelBasedEditor again. Refresh its live docking context here
      // before any of its hidden-by-default panels are opened.
      const EditorType fallback_type = other->type();
      if (deps_.layout_manager) {
        QueueEditorLayoutInitialization(fallback_type);
      }
      break;
    }
  }
}

void EditorActivator::QueueEditorLayoutInitialization(EditorType type) {
  if (!deps_.layout_manager) {
    return;
  }
  if (!deps_.queue_deferred_action) {
    InitializeEditorLayout(type);
    return;
  }

  const bool validate_session = static_cast<bool>(deps_.get_current_session_id);
  const size_t expected_session_id =
      validate_session ? deps_.get_current_session_id() : 0;
  // Visibility restoration precedes the deferred dock build. Do not let a
  // first Begin without a dock register as a deliberate pop-out.
  const bool first_overworld = type == EditorType::kOverworld &&
                               validate_session && deps_.window_manager &&
                               !deps_.layout_manager->IsLayoutInitialized(type);
  if (first_overworld) {
    deps_.window_manager->SetPendingOverworldLayout(expected_session_id, true);
  }
  deps_.queue_deferred_action(
      [this, type, validate_session, expected_session_id, first_overworld]() {
        if (first_overworld && deps_.window_manager) {
          deps_.window_manager->SetPendingOverworldLayout(expected_session_id,
                                                          false);
        }
        if (validate_session &&
            (!deps_.get_current_session_id ||
             deps_.get_current_session_id() != expected_session_id)) {
          return;
        }
        InitializeEditorLayout(type);
      });
}

void EditorActivator::HandleNonEditorClassSwitch(EditorType type,
                                                 bool force_visible) {
  switch (type) {
    case EditorType::kAssembly:
      if (deps_.ui_coordinator) {
        bool is_visible = !deps_.ui_coordinator->IsAsmEditorVisible();
        if (force_visible) {
          is_visible = true;
        }

        deps_.ui_coordinator->SetAsmEditorVisible(is_visible);

        if (is_visible && deps_.window_manager) {
          deps_.window_manager->SetActiveCategory("Assembly");
          InitializeEditorLayout(EditorType::kAssembly);
        }
      }
      break;

    case EditorType::kEmulator:
      if (deps_.ui_coordinator) {
        bool is_visible = !deps_.ui_coordinator->IsEmulatorVisible();
        if (force_visible)
          is_visible = true;

        deps_.ui_coordinator->SetEmulatorVisible(is_visible);

        if (is_visible && deps_.window_manager) {
          deps_.window_manager->SetActiveCategory("Emulator");

          if (deps_.queue_deferred_action) {
            deps_.queue_deferred_action([this]() {
              ImGuiContext* ctx = ImGui::GetCurrentContext();
              if (deps_.layout_manager && ctx && ctx->WithinFrameScope) {
                deps_.layout_manager->SetActiveEditorType(
                    EditorType::kEmulator);
                if (!deps_.layout_manager->IsLayoutInitialized(
                        EditorType::kEmulator)) {
                  deps_.layout_manager->InitializeEditorLayout(
                      EditorType::kEmulator,
                      LayoutManager::EditorDockspaceId(EditorType::kEmulator));
                  LOG_INFO("EditorActivator", "Initialized emulator layout");
                }
              }
            });
          }
        }
      }
      break;

    case EditorType::kHex:
      if (deps_.window_manager && deps_.get_current_session_id) {
        deps_.window_manager->OpenWindow(deps_.get_current_session_id(),
                                         "Hex Editor");
      }
      break;

    case EditorType::kSettings:
      if (deps_.right_drawer_manager) {
        if (deps_.right_drawer_manager->GetActiveDrawer() ==
                RightDrawerManager::DrawerType::kSettings &&
            !force_visible) {
          deps_.right_drawer_manager->CloseDrawer();
        } else {
          deps_.right_drawer_manager->OpenDrawer(
              RightDrawerManager::DrawerType::kSettings);
        }
      }
      break;

    default:
      // Other editor types not handled here
      break;
  }
}

void EditorActivator::InitializeEditorLayout(EditorType type) {
  if (!initialized_ || !deps_.layout_manager)
    return;

  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (!ctx || !ctx->WithinFrameScope) {
    if (deps_.queue_deferred_action) {
      QueueEditorLayoutInitialization(type);
    }
    return;
  }

  const bool was_initialized = deps_.layout_manager->IsLayoutInitialized(type);
  deps_.layout_manager->InitializeEditorLayout(
      type, LayoutManager::EditorDockspaceId(type));
  if (!was_initialized && deps_.layout_manager->IsLayoutInitialized(type)) {
    LOG_INFO("EditorActivator", "Initialized layout for editor type %d",
             static_cast<int>(type));
  }
}

void EditorActivator::JumpToDungeonRoom(int room_id) {
  auto* editor_set =
      deps_.get_current_editor_set ? deps_.get_current_editor_set() : nullptr;
  if (!editor_set)
    return;

  if (deps_.ensure_editor_assets_loaded) {
    const auto status = deps_.ensure_editor_assets_loaded(EditorType::kDungeon);
    if (!status.ok()) {
      if (deps_.toast_manager) {
        deps_.toast_manager->Show("Failed to prepare Dungeon editor: " +
                                      std::string(status.message()),
                                  ToastType::kError);
      }
      return;
    }
  }

  // Navigation activates its destination even when that editor is already open.
  SwitchToEditor(EditorType::kDungeon, /*force_visible=*/true);

  // Open the room in the dungeon editor
  editor_set->GetDungeonEditor()->add_room(room_id);
}

void EditorActivator::JumpToOverworldMap(int map_id) {

  auto* editor_set =
      deps_.get_current_editor_set ? deps_.get_current_editor_set() : nullptr;
  if (!editor_set)
    return;

  if (deps_.ensure_editor_assets_loaded) {
    const auto status =
        deps_.ensure_editor_assets_loaded(EditorType::kOverworld);
    if (!status.ok()) {
      if (deps_.toast_manager) {
        deps_.toast_manager->Show("Failed to prepare Overworld editor: " +
                                      std::string(status.message()),
                                  ToastType::kError);
      }
      return;
    }
  }

  auto* overworld = editor_set->GetOverworldEditor();
  if (!overworld || map_id < 0 || map_id >= overworld->DisplayedMapCount()) {
    LOG_WARN("EditorActivator", "Rejected invalid overworld map jump target %d",
             map_id);
    if (deps_.toast_manager) {
      deps_.toast_manager->Show(
          "Invalid overworld map ID: " + std::to_string(map_id),
          ToastType::kWarning);
    }
    return;
  }

  // Navigation activates its destination even when that editor is already open.
  SwitchToEditor(EditorType::kOverworld, /*force_visible=*/true);

  // Use the editor's navigation path so graphics, viewport and hover-follow
  // state agree with the requested map, including startup --map requests.
  overworld->JumpToMap(map_id);
}

void EditorActivator::JumpToOverworldTile(int map_id, int tile_x, int tile_y) {
  JumpToOverworldMap(map_id);
  auto* editor_set =
      deps_.get_current_editor_set ? deps_.get_current_editor_set() : nullptr;
  if (editor_set == nullptr) {
    return;
  }
  if (auto* overworld = editor_set->GetOverworldEditor()) {
    overworld->LocateOverworldTile(map_id, tile_x, tile_y);
  }
}

void EditorActivator::OpenNewMessageForm(
    const CreateMessageRequestEvent& request) {
  auto* editor_set =
      deps_.get_current_editor_set ? deps_.get_current_editor_set() : nullptr;
  if (!editor_set)
    return;

  if (deps_.ensure_editor_assets_loaded) {
    const auto status = deps_.ensure_editor_assets_loaded(EditorType::kMessage);
    if (!status.ok()) {
      if (deps_.toast_manager) {
        deps_.toast_manager->Show("Failed to prepare Message editor: " +
                                      std::string(status.message()),
                                  ToastType::kError);
      }
      return;
    }
  }

  SwitchToEditor(EditorType::kMessage, /*force_visible=*/true);
  if (auto* message_editor = editor_set->GetMessageEditor()) {
    MessageEditor::NewMessageRequest form;
    form.sprite_id = request.sprite_id;
    form.subtype = request.subtype;
    form.overworld_map_id = request.overworld_map_id;
    form.dungeon_room_id = request.dungeon_room_id;
    form.quest_or_event = request.quest_or_event;
    form.purpose = request.purpose;
    form.where = request.where;
    form.text = request.text;
    form.note = request.note;
    form.author = request.author;
    form.on_created = request.on_created;
    message_editor->OpenNewMessageForm(std::move(form));
  }
}

void EditorActivator::JumpToSpriteDirectory(int sprite_id) {
  if (sprite_id < 0 || sprite_id > 0xFF) {
    LOG_WARN("EditorActivator", "Rejected invalid sprite directory target %d",
             sprite_id);
    if (deps_.toast_manager) {
      deps_.toast_manager->Show(
          "Invalid sprite ID: " + std::to_string(sprite_id),
          ToastType::kWarning);
    }
    return;
  }

  auto* editor_set =
      deps_.get_current_editor_set ? deps_.get_current_editor_set() : nullptr;
  if (!editor_set)
    return;

  if (deps_.ensure_editor_assets_loaded) {
    const auto status = deps_.ensure_editor_assets_loaded(EditorType::kSprite);
    if (!status.ok()) {
      if (deps_.toast_manager) {
        deps_.toast_manager->Show(
            "Failed to prepare Sprite editor: " + std::string(status.message()),
            ToastType::kError);
      }
      return;
    }
  }

  SwitchToEditor(EditorType::kSprite, /*force_visible=*/true);

  if (deps_.window_manager) {
    const size_t session_id =
        deps_.get_current_session_id ? deps_.get_current_session_id() : 0;
    deps_.window_manager->OpenWindow(session_id, "sprite.directory");
  }

  if (auto* sprite_editor = editor_set->GetSpriteEditor()) {
    sprite_editor->SelectDirectorySprite(sprite_id);
  }
}

void EditorActivator::JumpToStoryEvent(const std::string& event_id) {
  if (event_id.empty()) {
    return;
  }
  if (!deps_.window_manager) {
    return;
  }
  const size_t session_id =
      deps_.get_current_session_id ? deps_.get_current_session_id() : 0;
  if (!deps_.window_manager->OpenWindow(session_id,
                                        "oracle.story_event_graph")) {
    if (deps_.toast_manager) {
      deps_.toast_manager->Show(
          "Story Event Graph panel is unavailable for the active project",
          ToastType::kWarning);
    }
  }
}

void EditorActivator::JumpToMessage(int message_id) {
  if (message_id < 0)
    return;

  auto* editor_set =
      deps_.get_current_editor_set ? deps_.get_current_editor_set() : nullptr;
  if (!editor_set)
    return;

  if (deps_.ensure_editor_assets_loaded) {
    const auto status = deps_.ensure_editor_assets_loaded(EditorType::kMessage);
    if (!status.ok()) {
      if (deps_.toast_manager) {
        deps_.toast_manager->Show("Failed to prepare Message editor: " +
                                      std::string(status.message()),
                                  ToastType::kError);
      }
      return;
    }
  }

  // Switch to message editor (force visible so this behaves like navigation).
  SwitchToEditor(EditorType::kMessage, /*force_visible=*/true);

  if (auto* message_editor = editor_set->GetMessageEditor()) {
    if (!message_editor->OpenMessageById(message_id)) {
      if (deps_.toast_manager) {
        deps_.toast_manager->Show(
            "Message ID not found: " + std::to_string(message_id),
            ToastType::kWarning);
      }
    }
  }
}

void EditorActivator::JumpToAssemblySymbol(const std::string& symbol) {
  if (symbol.empty())
    return;

  auto* editor_set =
      deps_.get_current_editor_set ? deps_.get_current_editor_set() : nullptr;
  if (!editor_set)
    return;

  if (deps_.ensure_editor_assets_loaded) {
    const auto status =
        deps_.ensure_editor_assets_loaded(EditorType::kAssembly);
    if (!status.ok()) {
      if (deps_.toast_manager) {
        deps_.toast_manager->Show("Failed to prepare Assembly editor: " +
                                      std::string(status.message()),
                                  ToastType::kError);
      }
      return;
    }
  }

  // Switch to assembly editor (force visible so this behaves like navigation).
  SwitchToEditor(EditorType::kAssembly, /*force_visible=*/true);

  if (auto* asm_editor = editor_set->GetAssemblyEditor()) {
    const auto status = asm_editor->JumpToReference(symbol);
    if (!status.ok()) {
      if (deps_.toast_manager) {
        deps_.toast_manager->Show(
            "Assembly jump failed: " + std::string(status.message()),
            ToastType::kWarning);
      }
      return;
    }
  }
}

void EditorActivator::JumpToCustomSheet(const std::string& asset_id,
                                        std::optional<size_t> page_index,
                                        bool open_pixel_editor) {
  if (asset_id.empty()) {
    return;
  }

  auto* editor_set =
      deps_.get_current_editor_set ? deps_.get_current_editor_set() : nullptr;
  if (!editor_set) {
    return;
  }

  if (deps_.ensure_editor_assets_loaded) {
    const auto status =
        deps_.ensure_editor_assets_loaded(EditorType::kGraphics);
    if (!status.ok()) {
      if (deps_.toast_manager) {
        deps_.toast_manager->Show("Failed to prepare Graphics editor: " +
                                      std::string(status.message()),
                                  ToastType::kError);
      }
      return;
    }
  }

  SwitchToEditor(EditorType::kGraphics, /*force_visible=*/true);

  if (auto* graphics_editor = editor_set->GetGraphicsEditor()) {
    const auto status = graphics_editor->OpenCustomAssetById(
        asset_id, page_index, open_pixel_editor);
    if (!status.ok() && deps_.toast_manager) {
      deps_.toast_manager->Show(
          "Custom sheet jump failed: " + std::string(status.message()),
          ToastType::kWarning);
    }
  }
}

}  // namespace editor
}  // namespace yaze
