// AppDelegate.mm

// Must define before any ImGui includes (needed by imgui_test_engine via editor_manager.h)
#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif

#import "app/platform/app_delegate.h"
#import "app/controller.h"
#import "app/application.h"
#import "app/editor/shell/coordinator/ui_coordinator.h"
#import "app/editor/shell/feedback/popup_manager.h"
#import "app/editor/shell/feedback/toast_manager.h"
#import "app/editor/shell/windows/project_management_panel.h"
#import "app/editor/menu/right_drawer_manager.h"
#import "app/editor/session_types.h"
#include "app/editor/session_restore.h"
#include "app/editor/system/session/pending_rom_model_changes.h"
#include "app/editor/system/session/session_coordinator.h"
#include "absl/strings/str_format.h"
#import "app/editor/system/commands/shortcut_configurator.h"
#import "app/editor/system/commands/shortcut_manager.h"
#import "app/editor/system/workspace/workspace_window_manager.h"
#import "app/platform/native_menu_bridge.h"
#import "app/platform/mac_document_delegate.h"
#include "core/local_update_channel.h"
#import "core/project.h"
#include "core/project_workspace.h"
#import "util/file_util.h"
#include "util/log.h"
#import "app/editor/editor.h"
#import "rom/rom.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#if defined(YAZE_ENABLE_IMGUI_TEST_ENGINE) && YAZE_ENABLE_IMGUI_TEST_ENGINE
#include <fstream>
#endif
#include <string>
#include <vector>

#if defined(__APPLE__) && defined(__MACH__)
/* Apple OSX and iOS (Darwin). */
#include <TargetConditionals.h>

#import <CoreText/CoreText.h>

#if TARGET_IPHONE_SIMULATOR == 1 || TARGET_OS_IPHONE == 1
/* iOS in Xcode simulator */

#elif TARGET_OS_MAC == 1
/* macOS */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#if defined(YAZE_HTTP_API_ENABLED)
#include "app/service/editor_http_server.h"
#endif

#ifdef YAZE_USE_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

namespace nm = yaze::platform::native_menu;

namespace {

// This file builds without ARC; hand freshly allocated menu objects to the
// current autorelease pool so their owning NSMenu holds the only reference.
template <typename T>
T* Autoreleased(T* object) {
#if __has_feature(objc_arc)
  return object;
#else
  return [object autorelease];
#endif
}

yaze::editor::EditorManager* CurrentEditorManager() {
  auto& app = yaze::Application::Instance();
  if (!app.IsReady() || app.GetController() == nullptr) {
    return nullptr;
  }
  return app.GetController()->editor_manager();
}

// The key window may be a detached panel. Both SDL backends provide the actual
// main NSWindow through ImGui's main viewport. Never focus it across Spaces.
// A service-mode window stays hidden, so menu and palette actions that would
// bring it forward find no window.
NSWindow* MainWindowOnActiveSpace() {
  if (ImGui::GetCurrentContext() == nullptr ||
      yaze::Application::Instance().GetConfig().service_mode) {
    return nil;
  }
  NSWindow* window =
      (__bridge NSWindow*)ImGui::GetMainViewport()->PlatformHandleRaw;
  return [window isOnActiveSpace] ? window : nil;
}

void ShowNativeMainWindow() {
  [MainWindowOnActiveSpace() makeKeyAndOrderFront:nil];
}

void ConfigureMainWindowNoStretchResize() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return;
  }
  NSWindow* window =
      (__bridge NSWindow*)ImGui::GetMainViewport()->PlatformHandleRaw;
  if (window == nil) {
    return;
  }
  NSView* content_view = [window contentView];
  if (content_view == nil) {
    return;
  }
  content_view.layerContentsPlacement = NSViewLayerContentsPlacementTopLeft;
  if (content_view.layer != nil) {
    content_view.layer.contentsGravity = kCAGravityTopLeft;
  }
  for (NSView* subview in [content_view subviews]) {
    subview.layerContentsPlacement = NSViewLayerContentsPlacementTopLeft;
    if (subview.layer != nil) {
      subview.layer.contentsGravity = kCAGravityTopLeft;
    }
  }
}

uintptr_t FocusedDetachedWindowId();

std::chrono::steady_clock::time_point g_last_local_update_probe{};
bool g_cached_local_update_available = false;

bool HasUnsavedSessionEdits(yaze::editor::EditorManager* manager) {
  if (manager == nullptr) {
    return false;
  }
  if (manager->IsCurrentProjectDirty() ||
      manager->HasPendingUnsavedSessionAction() ||
      manager->IsRomWriteConfirmPending() ||
      manager->HasPendingPotItemSaveConfirmation() ||
      manager->has_pending_descriptor_save_conflict()) {
    return true;
  }
  if (auto* panel = manager->project_management_panel();
      panel != nullptr && panel->IsProjectDirty()) {
    return true;
  }
  if (auto* sc = manager->session_coordinator()) {
    const size_t count = sc->GetTotalSessionCount();
    for (size_t i = 0; i < count; ++i) {
      auto* session =
          static_cast<yaze::editor::RomSession*>(sc->GetSession(i));
      if (session == nullptr) {
        continue;
      }
      if ((session->rom.is_loaded() && session->rom.dirty()) ||
          session->project_dirty ||
          session->project_file_editor_state.modified ||
          yaze::editor::HasPendingRomModelChanges(*session)) {
        return true;
      }
    }
  }
  return false;
}

absl::Status SaveBeforeUpdateOrRollback(yaze::editor::EditorManager* manager) {
  if (manager == nullptr) {
    return absl::FailedPreconditionError("EditorManager unavailable");
  }
  const absl::Status status =
      manager->SaveCurrentSession(/*allow_dialogs=*/true);
  if (!status.ok()) {
    return status;
  }
  if (HasUnsavedSessionEdits(manager)) {
    return absl::FailedPreconditionError(
        "Other open tabs still have unsaved edits. Save or close them first.");
  }
  return absl::OkStatus();
}

std::string FormatUpdateBadge(const yaze::core::LocalUpdateStatus& status) {
  std::string badge;
  if (!status.version.empty()) {
    badge = "v" + status.version;
  }
  if (status.build_number > 0) {
    if (!badge.empty()) {
      badge += " ";
    }
    absl::StrAppendFormat(&badge, "(build #%d)", status.build_number);
  }
  if (badge.empty() && !status.staged_label.empty()) {
    badge = status.staged_label.size() > 9 ? status.staged_label.substr(0, 9)
                                           : status.staged_label;
  }
  if (!status.channel.empty()) {
    if (!badge.empty()) {
      badge += " · ";
    }
    badge += status.channel;
  }
  return badge.empty() ? std::string("latest") : badge;
}

absl::Status TriggerChannelUpdateOrRollback(
    yaze::editor::EditorManager* manager,
    const yaze::core::LocalUpdateStatus& status, bool is_rollback) {
  if (manager == nullptr) {
    return absl::FailedPreconditionError("EditorManager unavailable");
  }
  if (HasUnsavedSessionEdits(manager)) {
    return absl::FailedPreconditionError(
        "Save or discard unsaved changes before updating Yaze");
  }
  if (!is_rollback && manager->CanTriggerUpdateAndRelaunch()) {
    return manager->TriggerUpdateAndRelaunch();
  }

  std::string target_path;
  const auto* project = manager->GetCurrentProject();
  if (project != nullptr && project->project_opened() &&
      manager->IsCurrentProjectContextOwnedBySession(
          manager->GetCurrentSessionId()) &&
      !project->filepath.empty()) {
    const std::string canonical_target =
        yaze::project::CanonicalProjectOpenTarget(project->filepath);
    std::error_code ec;
    const auto abs_path = std::filesystem::absolute(canonical_target, ec);
    target_path = (ec || abs_path.empty()) ? canonical_target : abs_path.string();
  } else if (auto* rom = manager->GetCurrentRom();
             rom != nullptr && rom->is_loaded() && !rom->filename().empty()) {
    std::error_code ec;
    const auto abs_path =
        std::filesystem::absolute(std::filesystem::path(rom->filename()), ec);
    target_path = (ec || abs_path.empty()) ? rom->filename() : abs_path.string();
  }

  auto restore_state = manager->CaptureSessionRestoreState();
  restore_state.relaunch_project_path = target_path;
  int dungeon_room_id = -1;
  if (auto* editor = manager->GetCurrentEditor();
      editor != nullptr &&
      editor->type() == yaze::editor::EditorType::kDungeon &&
      restore_state.dungeon_viewport.primary_room >= 0) {
    dungeon_room_id = restore_state.dungeon_viewport.primary_room;
    restore_state.relaunch_room = dungeon_room_id;
  }
  if (const absl::Status save_status = restore_state.Save(); !save_status.ok()) {
    LOG_WARN("App", "Failed to save session restore state before relaunch: %s",
             std::string(save_status.message()).c_str());
  }

  const absl::Status relaunch_status =
      yaze::core::RelaunchLocalUpdateChannelApp(status.app_path, target_path,
                                                dungeon_room_id);
  if (!relaunch_status.ok()) {
    (void)yaze::editor::SessionRestoreState::Delete();
    return relaunch_status;
  }
  manager->Quit();
  return absl::OkStatus();
}

void ConfigureUpdatePanelCallbacks(yaze::editor::EditorManager* manager) {
  if (manager == nullptr) {
    return;
  }
  auto* panel = manager->project_management_panel();
  if (panel == nullptr) {
    return;
  }
  panel->SetHasUnsavedEditsCallback(
      []() { return HasUnsavedSessionEdits(CurrentEditorManager()); });
  panel->SetUpdateSaveBeforeRelaunchCallback(
      []() { return SaveBeforeUpdateOrRollback(CurrentEditorManager()); });
  panel->SetUpdateRelaunchCallback(
      [](const yaze::core::LocalUpdateStatus& status, bool is_rollback) {
        return TriggerChannelUpdateOrRollback(CurrentEditorManager(), status,
                                              is_rollback);
      });
}

bool CachedLocalChannelUpdateAvailable(yaze::editor::EditorManager* manager) {
  if (manager == nullptr || manager->user_settings().prefs().test_mode) {
    return false;
  }
  const auto now = std::chrono::steady_clock::now();
  if (g_last_local_update_probe != std::chrono::steady_clock::time_point{} &&
      now - g_last_local_update_probe < std::chrono::seconds(10)) {
    return g_cached_local_update_available;
  }
  g_last_local_update_probe = now;
  const auto channel_dir = yaze::core::ResolveActiveLocalUpdateChannelDir();
  if (channel_dir.empty()) {
    g_cached_local_update_available = false;
    return false;
  }
  const auto status_or = yaze::core::CheckLocalUpdateChannel(channel_dir);
  g_cached_local_update_available =
      status_or.ok() && status_or->update_available;
  return g_cached_local_update_available;
}

void HandleCheckForUpdates(yaze::editor::EditorManager* manager) {
  if (manager == nullptr) {
    return;
  }
  const auto channel_dir = yaze::core::ResolveActiveLocalUpdateChannelDir();
  const auto status_or = yaze::core::CheckLocalUpdateChannel(channel_dir);
  g_last_local_update_probe = std::chrono::steady_clock::now();
  g_cached_local_update_available =
      status_or.ok() && status_or->update_available;

  if (auto* panel = manager->project_management_panel()) {
    panel->RefreshUpdateStatus(/*show_toast=*/false);
    panel->FocusSoftwareUpdateSection();
  }
  if (auto* drawers = manager->right_drawer_manager()) {
    if (!drawers->IsDrawerActive(
            yaze::editor::RightDrawerManager::DrawerType::kProject)) {
      if (manager->GetCurrentProject()->project_opened()) {
        manager->ShowProjectManagement();
      } else {
        drawers->OpenDrawer(
            yaze::editor::RightDrawerManager::DrawerType::kProject);
      }
    }
  }

  if (auto* toast = manager->toast_manager()) {
    if (!status_or.ok()) {
      // Non-local builds (e.g. GitHub Releases) have no local update channel;
      // the Software Update section we just focused hosts GitHub release checks.
      if (!channel_dir.empty()) {
        toast->Show(
            absl::StrFormat("Update check: %s", status_or.status().message()),
            yaze::editor::ToastType::kWarning);
      }
    } else if (status_or->update_available) {
      const yaze::core::LocalUpdateStatus staged = *status_or;
      toast->Show(
          absl::StrFormat("Update available: %s", FormatUpdateBadge(staged)),
          yaze::editor::ToastType::kInfo, 6.0f, "Update & Relaunch",
          [staged]() {
            if (auto* m = CurrentEditorManager()) {
              m->QueueDeferredAction([staged]() {
                auto* live = CurrentEditorManager();
                if (live == nullptr) {
                  return;
                }
                if (const auto st = TriggerChannelUpdateOrRollback(
                        live, staged, /*is_rollback=*/false);
                    !st.ok()) {
                  live->toast_manager()->Show(
                      std::string(st.message()),
                      yaze::editor::ToastType::kWarning);
                }
              });
            }
          });
    } else {
      toast->Show(absl::StrFormat("Yaze is up to date (%s)",
                                  FormatUpdateBadge(*status_or)),
                  yaze::editor::ToastType::kSuccess);
    }
  }
}

// NativeMenuHost over the live EditorManager. Every side effect is queued on
// EditorManager's deferred-action queue so it runs inside the next ImGui
// frame, exactly where ShortcutManager callbacks run for keyboard chords.
class EditorManagerMenuHost final : public nm::NativeMenuHost {
 public:
  yaze::editor::ShortcutManager* shortcut_manager() override {
    auto* manager = CurrentEditorManager();
    return manager ? manager->shortcut_manager() : nullptr;
  }

  bool HasLoadedRom() const override {
    auto* manager = CurrentEditorManager();
    if (manager == nullptr) {
      return false;
    }
    auto* rom = manager->GetCurrentRom();
    return rom != nullptr && rom->is_loaded();
  }

  bool CanCheckForUpdates() const override {
    return CurrentEditorManager() != nullptr;
  }

  bool CanUpdateAndRelaunch() const override {
    auto* manager = CurrentEditorManager();
    return manager && (manager->CanTriggerUpdateAndRelaunch() ||
                       CachedLocalChannelUpdateAvailable(manager));
  }

  bool HasActiveProject() const override {
    auto* manager = CurrentEditorManager();
    return manager && manager->GetCurrentProject()->project_opened() &&
           manager->IsCurrentProjectContextOwnedBySession(
               manager->GetCurrentSessionId());
  }

  bool HasCurrentEditor() const override {
    auto* manager = CurrentEditorManager();
    return yaze::editor::ResolveEditorForEditCommand(manager) != nullptr;
  }

  // Not every editor keeps its history in the shared UndoManager (palette and
  // assembly editors use their own stacks, others hold a pending action until
  // Undo() finalizes it), so an empty UndoManager is not proof that Undo would
  // do nothing. Enable whenever an editor is active; the title carries the
  // UndoManager description when there is one.
  bool CanUndo() const override { return HasCurrentEditor(); }
  bool CanRedo() const override { return HasCurrentEditor(); }

  bool CanFind() const override {
    auto* editor = yaze::editor::ResolveEditTarget(CurrentEditorManager());
    return editor && editor->CanFind();
  }

  bool CanShowMainWindow() const override {
    return MainWindowOnActiveSpace() != nil;
  }

  bool CanDockProjectView() const override {
    auto* manager = CurrentEditorManager();
    return MainWindowOnActiveSpace() && manager &&
           manager->CanDockProjectView(FocusedDetachedWindowId());
  }

  bool IsActivityBarVisible() const override {
    auto* manager = CurrentEditorManager();
    return manager && manager->window_manager().IsSidebarVisible();
  }

  bool IsSidePanelExpanded() const override {
    auto* manager = CurrentEditorManager();
    return manager && manager->window_manager().IsSidebarExpanded();
  }

  bool IsRightSidebarExpanded() const override {
    auto* manager = CurrentEditorManager();
    auto* drawers = manager ? manager->right_drawer_manager() : nullptr;
    return drawers && drawers->IsDrawerExpanded();
  }

  bool IsAgentChatOpen() const override {
    auto* manager = CurrentEditorManager();
    auto* drawers = manager ? manager->right_drawer_manager() : nullptr;
    return drawers &&
           drawers->IsDrawerActive(
               yaze::editor::RightDrawerManager::DrawerType::kAgentChat);
  }

  bool WantsTextInput() const override {
    return ImGui::GetCurrentContext() != nullptr &&
           ImGui::GetIO().WantTextInput;
  }

  void Defer(std::function<void()> action) override {
    if (auto* manager = CurrentEditorManager()) {
      manager->QueueDeferredAction(std::move(action));
    }
  }

  void InjectCommandChord(ImGuiKey key) override {
    if (ImGui::GetCurrentContext() == nullptr) {
      return;
    }
    ImGuiIO& io = ImGui::GetIO();
    // The SDL backend reports Cmd as Super; ImGui swaps it to Ctrl when
    // ConfigMacOSXBehaviors is on. Feed the same thing a real Cmd+key sends.
    const ImGuiKey mod = io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(mod, true);
    io.AddKeyEvent(key, true);
    io.AddKeyEvent(key, false);
    io.AddKeyEvent(mod, false);
  }

  void RunHostAction(nm::MenuAction action) override {
    auto* manager = CurrentEditorManager();
    if (manager == nullptr) {
      return;
    }
    const uintptr_t dock_view_id = action == nm::MenuAction::kDockProjectView
                                       ? FocusedDetachedWindowId()
                                       : 0;
    manager->QueueDeferredAction([action, dock_view_id]() {
      auto* m = CurrentEditorManager();
      if (m == nullptr) {
        return;
      }
      switch (action) {
        case nm::MenuAction::kAbout:
          if (auto* popups = m->popup_manager()) {
            popups->Show(yaze::editor::PopupID::kAbout);
          }
          break;
        case nm::MenuAction::kCheckForUpdates:
          ShowNativeMainWindow();
          HandleCheckForUpdates(m);
          break;
        case nm::MenuAction::kUpdateAndRelaunch: {
          if (m->CanTriggerUpdateAndRelaunch()) {
            if (const auto status = m->TriggerUpdateAndRelaunch();
                !status.ok()) {
              m->toast_manager()->Show(std::string(status.message()),
                                       yaze::editor::ToastType::kWarning);
            }
            break;
          }
          const auto channel_dir =
              yaze::core::ResolveActiveLocalUpdateChannelDir();
          const auto status_or =
              yaze::core::CheckLocalUpdateChannel(channel_dir);
          if (!status_or.ok() || !status_or->update_available) {
            ShowNativeMainWindow();
            HandleCheckForUpdates(m);
          } else if (const auto st = TriggerChannelUpdateOrRollback(
                         m, *status_or, /*is_rollback=*/false);
                     !st.ok()) {
            m->toast_manager()->Show(std::string(st.message()),
                                     yaze::editor::ToastType::kWarning);
          }
          break;
        }
        case nm::MenuAction::kSettings:
          m->SwitchToEditor(yaze::editor::EditorType::kSettings);
          break;
        case nm::MenuAction::kQuit:
          m->Quit();
          break;
        case nm::MenuAction::kOpenRom:
          (void)m->LoadRom();
          break;
        case nm::MenuAction::kOpenProject:
          (void)m->OpenProject();
          break;
        case nm::MenuAction::kSave: {
          const auto status = m->SaveCurrentSession();
          if (!status.ok() && !absl::IsCancelled(status)) {
            m->toast_manager()->Show(
                absl::StrFormat("Failed to save: %s", status.message()),
                yaze::editor::ToastType::kError);
          }
          break;
        }
        case nm::MenuAction::kSaveAs: {
          const auto status = m->SaveCurrentSessionAs();
          if (!status.ok() && !absl::IsCancelled(status)) {
            m->toast_manager()->Show(
                absl::StrFormat("Failed to save a copy: %s", status.message()),
                yaze::editor::ToastType::kError);
          }
          break;
        }
        case nm::MenuAction::kProjectManagement:
          ShowNativeMainWindow();
          m->ShowProjectManagement();
          break;
        case nm::MenuAction::kBuildProject:
          m->QueueBuildCurrentProject();
          break;
        case nm::MenuAction::kRunProject:
          (void)m->RunCurrentProject();
          break;
        case nm::MenuAction::kReloadProjectRom:
          if (const auto status = m->ReloadProjectRom(); !status.ok()) {
            m->toast_manager()->Show(std::string(status.message()),
                                     yaze::editor::ToastType::kError);
          }
          break;
        case nm::MenuAction::kRevealInFinder: {
          std::string path;
          if (auto* proj = m->GetCurrentProject();
              proj != nullptr && proj->project_opened() &&
              !proj->filepath.empty()) {
            path = proj->filepath;
          } else if (auto* rom = m->GetCurrentRom();
                     rom != nullptr && rom->is_loaded() &&
                     !rom->filename().empty()) {
            path = rom->filename();
          }
          if (const auto status = yaze::util::RevealInFileManager(path);
              !status.ok()) {
            m->toast_manager()->Show(std::string(status.message()),
                                     yaze::editor::ToastType::kWarning);
          }
          break;
        }
        case nm::MenuAction::kCloseRom:
          m->CloseCurrentSession();
          break;
        case nm::MenuAction::kUndo:
          if (auto* editor = yaze::editor::ResolveEditorForEditCommand(m)) {
            (void)editor->Undo();
          }
          break;
        case nm::MenuAction::kRedo:
          if (auto* editor = yaze::editor::ResolveEditorForEditCommand(m)) {
            (void)editor->Redo();
          }
          break;
        case nm::MenuAction::kFind:
          if (auto* editor = yaze::editor::ResolveEditTarget(m);
              editor && editor->CanFind()) {
            (void)editor->Find();
          }
          break;
        case nm::MenuAction::kToggleSidebar:
          m->window_manager().ToggleSidebarVisibility();
          break;
        case nm::MenuAction::kToggleSidePanel:
          m->window_manager().ToggleSidebarExpanded();
          break;
        case nm::MenuAction::kToggleRightSidebar:
          if (auto* drawers = m->right_drawer_manager()) {
            drawers->ToggleLastDrawer();
          }
          break;
        case nm::MenuAction::kToggleAgentChat:
          if (auto* drawers = m->right_drawer_manager()) {
            drawers->ToggleDrawer(
                yaze::editor::RightDrawerManager::DrawerType::kAgentChat);
          }
          break;
        case nm::MenuAction::kSwitchEditor:
          if (auto* ui = m->ui_coordinator()) {
            ui->ShowEditorSelection();
          }
          break;
        case nm::MenuAction::kShowMainWindow:
          ShowNativeMainWindow();
          break;
        case nm::MenuAction::kDockProjectView:
          if (NSWindow* main = MainWindowOnActiveSpace()) {
            const auto status = m->DockProjectView(dock_view_id);
            if (status.ok()) {
              [main makeKeyAndOrderFront:nil];
            } else {
              m->toast_manager()->Show(std::string(status.message()),
                                       yaze::editor::ToastType::kError);
            }
          }
          break;
        case nm::MenuAction::kFindWindow:
          if (auto* ui = m->ui_coordinator()) {
            ui->ShowPanelFinder();
          }
          break;
        case nm::MenuAction::kOpenMenuTilemap:
          m->OpenEditorAndPanelsFromFlags("Screen", "screen.menu_tilemap");
          break;
        case nm::MenuAction::kOpenProposalInbox:
          m->OpenProposalInbox();
          break;
        case nm::MenuAction::kOpenProposalWorkbench:
          m->OpenProposalWorkbench();
          break;
        case nm::MenuAction::kKeyboardShortcuts:
          if (auto* ui = m->ui_coordinator()) {
            ui->ShowShortcutsBrowser();
          }
          break;
        default:
          break;
      }
    });
  }

  std::vector<std::string> RecentFiles() const override {
    return yaze::project::RecentFilesManager::GetInstance().GetRecentFiles();
  }

  void OpenRecentFile(const std::string& path) override {
    Defer([path]() {
      if (auto* m = CurrentEditorManager()) {
        (void)m->OpenRomOrProject(path);
      }
    });
  }

  void ClearRecentFiles() override {
    auto& recent = yaze::project::RecentFilesManager::GetInstance();
    recent.Clear();
    recent.Save();
  }
};

EditorManagerMenuHost& MenuHost() {
  static EditorManagerMenuHost host;
  return host;
}

NSEventModifierFlags ModifierFlagsForChord(const nm::KeyChord& chord) {
  NSEventModifierFlags flags = 0;
  if (chord.command) flags |= NSEventModifierFlagCommand;
  if (chord.shift) flags |= NSEventModifierFlagShift;
  if (chord.option) flags |= NSEventModifierFlagOption;
  if (chord.control) flags |= NSEventModifierFlagControl;
  return flags;
}

nm::KeyChord ChordFromNSEvent(NSEvent* event) {
  nm::KeyChord chord;
  if (event.type != NSEventTypeKeyDown) {
    return chord;
  }
  NSString* chars = nil;
  if (@available(macOS 10.15, *)) {
    chars = [event charactersByApplyingModifiers:0];
  }
  if (chars.length == 0) {
    chars = event.charactersIgnoringModifiers;
  }
  if (chars.length != 1) {
    return chord;
  }
  const unichar c = [chars.lowercaseString characterAtIndex:0];
  if (c < 0x20 || c > 0x7e) {
    return chord;
  }
  const NSEventModifierFlags flags = event.modifierFlags;
  chord.key = static_cast<char>(c);
  chord.command = (flags & NSEventModifierFlagCommand) != 0;
  chord.shift = (flags & NSEventModifierFlagShift) != 0;
  chord.option = (flags & NSEventModifierFlagOption) != 0;
  chord.control = (flags & NSEventModifierFlagControl) != 0;
  return chord;
}

void ApplyChordToItem(NSMenuItem* item, const nm::ResolvedItem& resolved) {
  if (!resolved.chord.valid()) {
    item.keyEquivalent = @"";
    item.keyEquivalentModifierMask = 0;
    return;
  }
  item.keyEquivalent = [NSString stringWithFormat:@"%c", resolved.chord.key];
  item.keyEquivalentModifierMask = ModifierFlagsForChord(resolved.chord);
}

SDL_EventFilter g_prev_sdl_filter = nullptr;
void* g_prev_sdl_filter_userdata = nullptr;

NSWindow* DetachedWindowForId(Uint32 window_id) {
#ifdef YAZE_USE_SDL3_GPU
  if (window_id != 0 && ImGui::GetCurrentContext()) {
    const auto* viewport = ImGui::FindViewportByPlatformHandle(
        reinterpret_cast<void*>(static_cast<uintptr_t>(window_id)));
    if (viewport && viewport != ImGui::GetMainViewport()) {
      if (SDL_Window* window = SDL_GetWindowFromID(window_id)) {
        return (__bridge NSWindow*)SDL_GetPointerProperty(
            SDL_GetWindowProperties(window),
            SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
      }
    }
  }
#else
  (void)window_id;
#endif
  return nil;
}

NSWindow* FocusedDetachedWindow() {
#ifdef YAZE_USE_SDL3_GPU
  if (SDL_Window* focused = SDL_GetKeyboardFocus()) {
    NSWindow* window = DetachedWindowForId(SDL_GetWindowID(focused));
    if (window == [NSApp keyWindow]) {
      return window;
    }
  }
#endif
  return nil;
}

uintptr_t FocusedDetachedWindowId() {
#ifdef YAZE_USE_SDL3_GPU
  if (FocusedDetachedWindow()) {
    return SDL_GetWindowID(SDL_GetKeyboardFocus());
  }
#endif
  return 0;
}

nm::KeyChord ChordFromSdlKey(const SDL_KeyboardEvent& key) {
  nm::KeyChord chord;
#ifdef YAZE_USE_SDL3
  const SDL_Keycode sym = key.key;
  const SDL_Keymod mod = key.mod;
  chord.command = (mod & SDL_KMOD_GUI) != 0;
  chord.shift = (mod & SDL_KMOD_SHIFT) != 0;
  chord.option = (mod & SDL_KMOD_ALT) != 0;
  chord.control = (mod & SDL_KMOD_CTRL) != 0;
#else
  const SDL_Keycode sym = key.keysym.sym;
  const Uint16 mod = key.keysym.mod;
  chord.command = (mod & KMOD_GUI) != 0;
  chord.shift = (mod & KMOD_SHIFT) != 0;
  chord.option = (mod & KMOD_ALT) != 0;
  chord.control = (mod & KMOD_CTRL) != 0;
#endif
  if (sym < 0x20 || sym > 0x7e) {
    return chord;
  }
  chord.key = static_cast<char>(sym >= 'A' && sym <= 'Z' ? sym - 'A' + 'a' : sym);
  return chord;
}

#ifdef YAZE_USE_SDL3
using SdlFilterResult = bool;
#else
using SdlFilterResult = int;
#endif

// SDL's Cocoa pump turns every NSEvent into an SDL key event *before*
// [NSApp sendEvent:] lets NSMenu perform key equivalents. For chords the
// native menu owns, drop the SDL copy so ImGui/ShortcutManager never sees it
// (ShortcutManager matches modifiers loosely: Ctrl+Cmd+F would also fire Find).
SdlFilterResult YazeNativeMenuSdlFilter(void* userdata, SDL_Event* event) {
  (void)userdata;
  if (event != nullptr &&
      (event->type == yaze::platform::kEventKeyDown ||
       event->type == yaze::platform::kEventKeyUp) &&
      [NSThread isMainThread]) {
    const nm::KeyChord chord = ChordFromSdlKey(event->key);
    if (chord.valid() &&
        nm::IsNativeOwnedChord(
            MenuHost().shortcut_manager(), chord,
            DetachedWindowForId(event->key.windowID) != nil)) {
      return false;
    }
  }
  if (g_prev_sdl_filter != nullptr) {
    return g_prev_sdl_filter(g_prev_sdl_filter_userdata, event);
  }
  return true;
}

}  // namespace

// Root menu: never performs a key equivalent ImGui owns. ImGui-owned chords (⌘S, ⌘Z, ⌘W, ...) are displayed on their items for
// discoverability but fall through so SDL/ImGui runs them exactly once.
@interface YazeMainMenu : NSMenu
@end

@implementation YazeMainMenu
- (BOOL)performKeyEquivalent:(NSEvent*)event {
  const nm::KeyChord chord = ChordFromNSEvent(event);
  NSWindow* detached_window = FocusedDetachedWindow();
  const auto close = nm::ResolveItem(MenuHost().shortcut_manager(),
                                     nm::MenuAction::kCloseRom,
                                     detached_window != nil);
  if (detached_window && close.chord == chord) {
    // AppKit routes this through the same close request as the red button.
    [detached_window performClose:self];
    return YES;
  }
  if (!nm::ShouldMenuPerformKeyEquivalent(MenuHost().shortcut_manager(),
                                          chord, detached_window != nil)) {
    return NO;
  }
  return [super performKeyEquivalent:event];
}
@end

@interface YazeMenuController : NSObject <NSMenuDelegate, NSMenuItemValidation>
@property(nonatomic, assign) NSMenu* openRecentMenu;
- (void)performMenuAction:(NSMenuItem*)sender;
- (void)openRecentFile:(NSMenuItem*)sender;
- (void)clearRecentFiles:(NSMenuItem*)sender;
@end

@implementation YazeMenuController

- (void)performMenuAction:(NSMenuItem*)sender {
  const auto action = static_cast<nm::MenuAction>(sender.tag);
  if (action == nm::MenuAction::kCloseRom) {
    if (NSWindow* detached_window = FocusedDetachedWindow()) {
      [detached_window performClose:sender];
      return;
    }
  }
  nm::PerformAction(MenuHost(), action);
}

- (void)openRecentFile:(NSMenuItem*)sender {
  NSString* path = sender.representedObject;
  if (path.length > 0) {
    MenuHost().OpenRecentFile(path.UTF8String);
  }
}

- (void)clearRecentFiles:(NSMenuItem*)sender {
  (void)sender;
  MenuHost().ClearRecentFiles();
}

- (BOOL)validateMenuItem:(NSMenuItem*)item {
  if (item.action == @selector(performMenuAction:)) {
    const auto action = static_cast<nm::MenuAction>(item.tag);
    if (action == nm::MenuAction::kCloseRom && FocusedDetachedWindow()) {
      return YES;
    }
    if (action == nm::MenuAction::kUndo || action == nm::MenuAction::kRedo) {
      std::string title = action == nm::MenuAction::kUndo ? "Undo" : "Redo";
      if (auto* manager = CurrentEditorManager()) {
        if (auto* editor = yaze::editor::ResolveEditorForEditCommand(manager)) {
          const std::string desc = action == nm::MenuAction::kUndo
                                       ? editor->GetUndoDescription()
                                       : editor->GetRedoDescription();
          if (!desc.empty()) {
            title += " " + desc;
          }
        }
      }
      item.title = [NSString stringWithUTF8String:title.c_str()];
    }
    item.state = nm::IsActionChecked(MenuHost(), action)
                     ? NSControlStateValueOn
                     : NSControlStateValueOff;
    return nm::IsActionEnabled(MenuHost(), action) ? YES : NO;
  }
  if (item.action == @selector(openRecentFile:)) {
    return CurrentEditorManager() != nullptr;
  }
  if (item.action == @selector(clearRecentFiles:)) {
    return !MenuHost().RecentFiles().empty();
  }
  return YES;
}

- (void)rebuildOpenRecent:(NSMenu*)menu {
  [menu removeAllItems];
  const std::vector<std::string> files = MenuHost().RecentFiles();
  for (const std::string& path : files) {
    NSString* nsPath = [NSString stringWithUTF8String:path.c_str()];
    NSString* label = [NSString
        stringWithUTF8String:nm::RecentFileLabel(path).c_str()];
    if (nsPath == nil || label == nil) {
      continue;
    }
    NSMenuItem* item = Autoreleased([[NSMenuItem alloc] initWithTitle:label
                                                  action:@selector(openRecentFile:)
                                           keyEquivalent:@""]);
    item.target = self;
    item.representedObject = nsPath;
    item.toolTip = nsPath;
    [menu addItem:item];
  }
  if (!files.empty()) {
    [menu addItem:[NSMenuItem separatorItem]];
  }
  NSMenuItem* clear = Autoreleased([[NSMenuItem alloc] initWithTitle:@"Clear Menu"
                                                 action:@selector(clearRecentFiles:)
                                          keyEquivalent:@""]);
  clear.target = self;
  [menu addItem:clear];
}

// Refresh chords every time a menu opens so rebinding in ShortcutManager (or a
// compiled-out shortcut) is reflected, and repopulate Open Recent.
- (void)menuNeedsUpdate:(NSMenu*)menu {
  if (menu == self.openRecentMenu) {
    [self rebuildOpenRecent:menu];
    return;
  }
  auto* shortcuts = MenuHost().shortcut_manager();
  const bool detached_window = FocusedDetachedWindow() != nil;
  for (NSMenuItem* item in menu.itemArray) {
    if (item.isSeparatorItem || item.hasSubmenu || item.tag < 0 ||
        item.tag >= static_cast<NSInteger>(nm::MenuAction::kCount)) {
      continue;
    }
    const auto action = static_cast<nm::MenuAction>(item.tag);
    if (action == nm::MenuAction::kCloseRom) {
      item.title = detached_window ? @"Close Window" : @"Close ROM";
    }
    ApplyChordToItem(item, nm::ResolveItem(shortcuts, action, detached_window));
  }
}

@end

namespace {

YazeMenuController* g_menu_controller = nil;

SEL CocoaSelectorFor(nm::MenuAction action) {
  switch (action) {
    case nm::MenuAction::kHide:
      return @selector(hide:);
    case nm::MenuAction::kHideOthers:
      return @selector(hideOtherApplications:);
    case nm::MenuAction::kShowAll:
      return @selector(unhideAllApplications:);
    case nm::MenuAction::kToggleFullScreen:
      return @selector(toggleFullScreen:);
    case nm::MenuAction::kMinimize:
      return @selector(performMiniaturize:);
    case nm::MenuAction::kZoom:
      return @selector(performZoom:);
    case nm::MenuAction::kBringAllToFront:
      return @selector(arrangeInFront:);
    default:
      return nullptr;
  }
}

NSMenuItem* AddActionItem(NSMenu* menu, nm::MenuAction action) {
  const nm::ActionSpec* spec = nm::FindSpec(action);
  NSString* title = [NSString stringWithUTF8String:spec ? spec->title : "?"];
  const nm::ResolvedItem resolved =
      nm::ResolveItem(MenuHost().shortcut_manager(), action);
  NSMenuItem* item = nil;
  if (spec != nullptr && spec->dispatch == nm::Dispatch::kCocoa) {
    // nil target: the responder chain routes these to NSApp or the SDL
    // NSWindow, which also validates them (e.g. Minimize with no window).
    item = Autoreleased([[NSMenuItem alloc] initWithTitle:title
                                      action:CocoaSelectorFor(action)
                               keyEquivalent:@""]);
  } else {
    item = Autoreleased([[NSMenuItem alloc] initWithTitle:title
                                      action:@selector(performMenuAction:)
                               keyEquivalent:@""]);
    item.target = g_menu_controller;
  }
  item.tag = static_cast<NSInteger>(action);
  ApplyChordToItem(item, resolved);
  [menu addItem:item];
  return item;
}

NSMenu* AddTopLevelMenu(NSMenu* mainMenu, NSString* title) {
  NSMenu* menu = Autoreleased([[NSMenu alloc] initWithTitle:title]);
  menu.delegate = g_menu_controller;
  NSMenuItem* holder = Autoreleased([[NSMenuItem alloc] initWithTitle:title
                                                  action:nil
                                           keyEquivalent:@""]);
  holder.submenu = menu;
  [mainMenu addItem:holder];
  return menu;
}

// Build and install the main menu. Called after Application::Initialize, so
// the SDL window exists and EditorManager has configured ShortcutManager.
// SDL does not create its own menu here (NSApp already existed when SDL
// registered), so this replaces whatever mainMenu there is.
void InstallNativeMainMenu() {
  if (g_menu_controller == nil) {
    g_menu_controller = [[YazeMenuController alloc] init];
  }
  YazeMainMenu* mainMenu = Autoreleased([[YazeMainMenu alloc] initWithTitle:@"MainMenu"]);

  // App menu (title is replaced by the process name in the menu bar).
  NSMenu* appMenu = AddTopLevelMenu(mainMenu, @"yaze");
  AddActionItem(appMenu, nm::MenuAction::kAbout);
  AddActionItem(appMenu, nm::MenuAction::kCheckForUpdates);
  AddActionItem(appMenu, nm::MenuAction::kUpdateAndRelaunch);
  [appMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(appMenu, nm::MenuAction::kSettings);
  [appMenu addItem:[NSMenuItem separatorItem]];
  NSMenu* servicesMenu = Autoreleased([[NSMenu alloc] initWithTitle:@"Services"]);
  NSMenuItem* servicesItem = Autoreleased([[NSMenuItem alloc] initWithTitle:@"Services"
                                                        action:nil
                                                 keyEquivalent:@""]);
  servicesItem.submenu = servicesMenu;
  servicesItem.tag = -1;
  [appMenu addItem:servicesItem];
  [NSApp setServicesMenu:servicesMenu];
  [appMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(appMenu, nm::MenuAction::kHide);
  AddActionItem(appMenu, nm::MenuAction::kHideOthers);
  AddActionItem(appMenu, nm::MenuAction::kShowAll);
  [appMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(appMenu, nm::MenuAction::kQuit);

  NSMenu* fileMenu = AddTopLevelMenu(mainMenu, @"File");
  AddActionItem(fileMenu, nm::MenuAction::kOpenRom);
  AddActionItem(fileMenu, nm::MenuAction::kOpenProject);
  NSMenu* recentMenu = Autoreleased([[NSMenu alloc] initWithTitle:@"Open Recent"]);
  recentMenu.delegate = g_menu_controller;
  g_menu_controller.openRecentMenu = recentMenu;
  NSMenuItem* recentItem = Autoreleased([[NSMenuItem alloc] initWithTitle:@"Open Recent"
                                                      action:nil
                                               keyEquivalent:@""]);
  recentItem.submenu = recentMenu;
  recentItem.tag = -1;
  [fileMenu addItem:recentItem];
  [g_menu_controller rebuildOpenRecent:recentMenu];
  [fileMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(fileMenu, nm::MenuAction::kSave);
  AddActionItem(fileMenu, nm::MenuAction::kSaveAs);
  [fileMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(fileMenu, nm::MenuAction::kProjectManagement);
  AddActionItem(fileMenu, nm::MenuAction::kBuildProject);
  AddActionItem(fileMenu, nm::MenuAction::kRunProject);
  AddActionItem(fileMenu, nm::MenuAction::kReloadProjectRom);
  AddActionItem(fileMenu, nm::MenuAction::kRevealInFinder);
  [fileMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(fileMenu, nm::MenuAction::kCloseRom);

  NSMenu* editMenu = AddTopLevelMenu(mainMenu, @"Edit");
  AddActionItem(editMenu, nm::MenuAction::kUndo);
  AddActionItem(editMenu, nm::MenuAction::kRedo);
  [editMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(editMenu, nm::MenuAction::kCut);
  AddActionItem(editMenu, nm::MenuAction::kCopy);
  AddActionItem(editMenu, nm::MenuAction::kPaste);
  AddActionItem(editMenu, nm::MenuAction::kSelectAll);
  [editMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(editMenu, nm::MenuAction::kFind);
  AddActionItem(editMenu, nm::MenuAction::kOpenMenuTilemap);

  NSMenu* viewMenu = AddTopLevelMenu(mainMenu, @"View");
  AddActionItem(viewMenu, nm::MenuAction::kToggleSidebar);
  AddActionItem(viewMenu, nm::MenuAction::kToggleSidePanel);
  AddActionItem(viewMenu, nm::MenuAction::kToggleRightSidebar);
  AddActionItem(viewMenu, nm::MenuAction::kToggleAgentChat);
  [viewMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(viewMenu, nm::MenuAction::kSwitchEditor);
  AddActionItem(viewMenu, nm::MenuAction::kOpenProposalInbox);
  AddActionItem(viewMenu, nm::MenuAction::kOpenProposalWorkbench);
  [viewMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(viewMenu, nm::MenuAction::kToggleFullScreen);

  NSMenu* windowMenu = AddTopLevelMenu(mainMenu, @"Window");
  AddActionItem(windowMenu, nm::MenuAction::kMinimize);
  AddActionItem(windowMenu, nm::MenuAction::kZoom);
  [windowMenu addItem:[NSMenuItem separatorItem]];
  AddActionItem(windowMenu, nm::MenuAction::kShowMainWindow);
  AddActionItem(windowMenu, nm::MenuAction::kDockProjectView);
  AddActionItem(windowMenu, nm::MenuAction::kFindWindow);
  AddActionItem(windowMenu, nm::MenuAction::kBringAllToFront);

  NSMenu* helpMenu = AddTopLevelMenu(mainMenu, @"Help");
  AddActionItem(helpMenu, nm::MenuAction::kKeyboardShortcuts);

  [NSApp setMainMenu:mainMenu];
  // setAppleMenu: is not public API on recent SDKs; the first item of the
  // main menu is the application menu by convention.
  [NSApp setWindowsMenu:windowMenu];
  [NSApp setHelpMenu:helpMenu];

  SDL_EventFilter existing = nullptr;
  void* existing_userdata = nullptr;
  if (SDL_GetEventFilter(&existing, &existing_userdata) &&
      existing != YazeNativeMenuSdlFilter) {
    g_prev_sdl_filter = existing;
    g_prev_sdl_filter_userdata = existing_userdata;
  }
  SDL_SetEventFilter(YazeNativeMenuSdlFilter, nullptr);
}

void RemoveNativeMenuEventFilter() {
  SDL_EventFilter existing = nullptr;
  if (SDL_GetEventFilter(&existing, nullptr) &&
      existing == YazeNativeMenuSdlFilter) {
    SDL_SetEventFilter(g_prev_sdl_filter, g_prev_sdl_filter_userdata);
  }
  g_prev_sdl_filter = nullptr;
  g_prev_sdl_filter_userdata = nullptr;
}

std::string DescribeChord(const nm::KeyChord& chord) {
  if (!chord.valid()) {
    return "-";
  }
  std::string out;
  if (chord.control) out += "Ctrl+";
  if (chord.option) out += "Opt+";
  if (chord.shift) out += "Shift+";
  if (chord.command) out += "Cmd+";
  out += chord.key;
  return out;
}

const char* OwnerName(nm::ChordOwner owner) {
  switch (owner) {
    case nm::ChordOwner::kImGui:
      return "imgui";
    case nm::ChordOwner::kNative:
      return "native";
    default:
      return "none";
  }
}

// Diagnostics for hidden runs: YAZE_NATIVE_MENU_DUMP=<path> appends the live
// menu tree, chord ownership, validation state, and dispatch self-checks.
// Read-only: the self-checks never perform an ImGui-owned chord, and they
// only ask whether a native chord is claimed (never perform ⌘M etc).
void DumpNativeMenu(const char* phase) {
  const char* path = std::getenv("YAZE_NATIVE_MENU_DUMP");
  if (path == nullptr || path[0] == '\0') {
    return;
  }
  FILE* out = std::fopen(path, "a");
  if (out == nullptr) {
    return;
  }
  auto* shortcuts = MenuHost().shortcut_manager();
  const bool detached_window = FocusedDetachedWindow() != nil;
  std::fprintf(out, "== phase=%s shortcut_manager=%s rom_loaded=%d\n", phase,
               shortcuts ? "yes" : "no", MenuHost().HasLoadedRom() ? 1 : 0);
  NSMenu* mainMenu = [NSApp mainMenu];
  std::fprintf(out, "mainMenu class=%s items=%ld\n",
               mainMenu ? NSStringFromClass([mainMenu class]).UTF8String : "nil",
               static_cast<long>(mainMenu.numberOfItems));
  for (NSMenuItem* top in mainMenu.itemArray) {
    NSMenu* sub = top.submenu;
    // Mirror what AppKit does before display so chords/titles are current.
    if (sub.delegate != nil &&
        [sub.delegate respondsToSelector:@selector(menuNeedsUpdate:)]) {
      [sub.delegate menuNeedsUpdate:sub];
    }
    std::fprintf(out, "[%s]\n", top.title.UTF8String);
    for (NSMenuItem* item in sub.itemArray) {
      if (item.isSeparatorItem) {
        std::fprintf(out, "  ---\n");
        continue;
      }
      std::string owner = "n/a";
      std::string resolved_chord = "-";
      if (item.tag >= 0 &&
          item.tag < static_cast<NSInteger>(nm::MenuAction::kCount)) {
        const auto r = nm::ResolveItem(
            shortcuts, static_cast<nm::MenuAction>(item.tag), detached_window);
        owner = OwnerName(r.owner);
        resolved_chord = DescribeChord(r.chord);
      }
      BOOL enabled = YES;
      id target = item.target;
      if (target != nil &&
          [target respondsToSelector:@selector(validateMenuItem:)]) {
        enabled = [target validateMenuItem:item];
      }
      std::fprintf(out,
                   "  %-24s key='%s' mods=0x%lx chord=%s owner=%s "
                   "action=%s enabled=%d%s%s\n",
                   item.title.UTF8String, item.keyEquivalent.UTF8String,
                   static_cast<unsigned long>(item.keyEquivalentModifierMask),
                   resolved_chord.c_str(), owner.c_str(),
                   item.action ? NSStringFromSelector(item.action).UTF8String
                               : "(none)",
                   enabled ? 1 : 0, item.hasSubmenu ? " [submenu]" : "",
                   item.isHidden ? " [hidden]" : "");
      if (item.hasSubmenu) {
        for (NSMenuItem* child in item.submenu.itemArray) {
          std::fprintf(out, "      - %s\n",
                       child.isSeparatorItem ? "---" : child.title.UTF8String);
        }
      }
    }
  }

  // Self-check 1: the real NSMenu must decline ImGui-owned chords, so ⌘S
  // reaches only SDL/ImGui. Safe to call: a NO result performs nothing.
  struct Probe {
    const char* label;
    NSString* chars;
    unsigned short key_code;
    NSEventModifierFlags flags;
  };
  const Probe probes[] = {
      {"Cmd+S", @"s", 1, NSEventModifierFlagCommand},
      {"Cmd+Z", @"z", 6, NSEventModifierFlagCommand},
      {"Cmd+W", @"w", 13, NSEventModifierFlagCommand},
      {"Cmd+Q", @"q", 12, NSEventModifierFlagCommand},
  };
  for (const Probe& probe : probes) {
    NSEvent* ev = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                   location:NSZeroPoint
                              modifierFlags:probe.flags
                                  timestamp:0
                               windowNumber:0
                                    context:nil
                                 characters:probe.chars
                charactersIgnoringModifiers:probe.chars
                                  isARepeat:NO
                                    keyCode:probe.key_code];
    const nm::KeyChord chord = ChordFromNSEvent(ev);
    // Only call into AppKit for chords the gate declines; a declined chord
    // performs nothing, so the probe has no side effects.
    if (nm::ShouldMenuPerformKeyEquivalent(shortcuts, chord, detached_window)) {
      std::fprintf(out, "selfcheck nsmenu %s gate=native (not probed)\n",
                   probe.label);
      continue;
    }
    const BOOL performed = [mainMenu performKeyEquivalent:ev];
    std::fprintf(out, "selfcheck nsmenu %s gate=imgui performed=%d\n",
                 probe.label, performed ? 1 : 0);
  }

  // Self-check 2: the SDL filter keeps ImGui-owned chords and drops the SDL
  // copy of native-owned ones (evaluated directly, no events are posted).
  struct SdlProbe {
    const char* label;
    SDL_Keycode sym;
    Uint16 mod;
  };
#ifdef YAZE_USE_SDL3
  constexpr Uint16 kGui = SDL_KMOD_LGUI;
  constexpr Uint16 kCtrl = SDL_KMOD_LCTRL;
  constexpr Uint16 kAlt = SDL_KMOD_LALT;
#else
  constexpr Uint16 kGui = KMOD_LGUI;
  constexpr Uint16 kCtrl = KMOD_LCTRL;
  constexpr Uint16 kAlt = KMOD_LALT;
#endif
  const SdlProbe sdl_probes[] = {
      {"Cmd+S", 's', kGui},
      {"Cmd+Q", 'q', kGui},
      {"Cmd+W", 'w', kGui},
      {"Cmd+,", ',', kGui},
      {"Cmd+M", 'm', kGui},
      {"Ctrl+Cmd+F", 'f', static_cast<Uint16>(kGui | kCtrl)},
      {"Opt+Cmd+H", 'h', static_cast<Uint16>(kGui | kAlt)},
      {"Cmd+H", 'h', kGui},
  };
  for (const SdlProbe& probe : sdl_probes) {
    SDL_Event ev{};
    ev.type = yaze::platform::kEventKeyDown;
#ifdef YAZE_USE_SDL3
    ev.key.key = probe.sym;
    ev.key.mod = probe.mod;
    if (detached_window) {
      ev.key.windowID = SDL_GetWindowID(SDL_GetKeyboardFocus());
    }
#else
    ev.key.keysym.sym = probe.sym;
    ev.key.keysym.mod = probe.mod;
#endif
    const int keep = YazeNativeMenuSdlFilter(nullptr, &ev);
    std::fprintf(out, "selfcheck sdlfilter %s keep=%d\n", probe.label, keep);
  }
  std::fclose(out);
}

#if defined(YAZE_ENABLE_IMGUI_TEST_ENGINE) && YAZE_ENABLE_IMGUI_TEST_ENGINE
// The private acceptance driver can exercise these real NSMenu items from
// its own Space. No keyboard events are injected into the user's active app.
void PollNativeMenuTestActions() {
  const char* path = std::getenv("YAZE_NATIVE_MENU_TEST_DIR");
  if (path == nullptr || path[0] == '\0') {
    return;
  }
  struct Probe {
    const char* stem;
    NSString* menu;
    NSString* item;
  };
  const Probe probes[] = {
      {"native-menu-view", @"View", @"Proposal Workbench"},
      {"native-menu-edit", @"Edit", @"Zelda Menu Editor"},
      {"native-menu-undo", @"Edit", nil},
      {"native-menu-file", @"File", @"Close ROM"},
  };
  for (const auto& probe : probes) {
    const auto base = std::filesystem::path(path) / probe.stem;
    auto trigger = base;
    auto result = base;
    trigger += ".trigger";
    result += ".result";
    std::error_code error;
    if (!std::filesystem::is_regular_file(trigger, error) || error ||
        std::filesystem::exists(result, error) || error) {
      continue;
    }
    NSMenu* menu = [[[NSApp mainMenu] itemWithTitle:probe.menu] submenu];
    NSMenuItem* item = probe.item ? [menu itemWithTitle:probe.item] : nil;
    if (!probe.item) {
      for (NSMenuItem* candidate in menu.itemArray) {
        if (candidate.tag == static_cast<NSInteger>(nm::MenuAction::kUndo)) {
          item = candidate;
          break;
        }
      }
    }
    const bool dispatched = item && [g_menu_controller validateMenuItem:item] &&
                            [NSApp sendAction:item.action
                                           to:item.target
                                         from:item];
    auto temp = base;
    temp += ".tmp";
    std::ofstream out(temp);
    out << "dispatched=" << dispatched << '\n';
    out.close();
    if (out) {
      std::filesystem::rename(temp, result, error);
    }
  }
}
#endif

}  // namespace

@interface AppDelegate : YazeDocumentDelegate
@end

@implementation AppDelegate

- (void)applicationDidFinishLaunching:(NSNotification *)aNotification {
  // The main menu is installed after SDL initializes (InstallNativeMainMenu);
  // [NSApp mainMenu] is still nil here because there is no nib.

  // Disable automatic UI state persistence to prevent crashes
  // macOS NSPersistentUIManager can crash if state gets corrupted
  [[NSUserDefaults standardUserDefaults] setBool:NO forKey:@"NSQuitAlwaysKeepsWindows"];

  // The native menu adds its own View > Enter Full Screen (⌃⌘F); stop AppKit
  // from inserting a second copy.
  [[NSUserDefaults standardUserDefaults] setBool:NO
                                          forKey:@"NSFullScreenMenuItemEverywhere"];
}

- (NSApplicationTerminateReply)applicationShouldTerminate:
    (NSApplication *)sender {
  (void)sender;
  auto& app = yaze::Application::Instance();
  if (!app.IsReady() || app.GetController() == nullptr ||
      app.GetController()->editor_manager() == nullptr) {
    return NSTerminateNow;
  }

  // Cocoa's default terminate path calls exit() immediately. Because yaze
  // drives its own SDL/ImGui loop instead of NSApplication::run, that bypasses
  // Application::Shutdown and leaves the ImGui test engine bound to a live
  // ImGui context. Route native Quit through EditorManager so unsaved-work
  // guarding runs and the main loop can unwind resources in ownership order.
  app.GetController()->editor_manager()->Quit();
  return NSTerminateCancel;
}

@end

static void InitializeCocoa(bool background) {
  if ([NSApp delegate] != nil) {
    return;
  }
  @autoreleasepool {
    AppDelegate *delegate = [[AppDelegate alloc] init];
    [NSApplication sharedApplication];
    // Service mode runs with a hidden window for agents and tests. A
    // prohibited app has no Dock icon or menu bar and macOS never activates
    // it, so it cannot take focus from the user's apps. Set before
    // finishLaunching. SDL skips its own policy because NSApp already exists.
    if (background) {
      [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    }
    [NSApp setDelegate:delegate];
    [NSApp finishLaunching];
  }
}

namespace yaze::platform {

std::string TakeCocoaStartupPath() {
  @autoreleasepool {
    if (auto* delegate = (AppDelegate*)[NSApp delegate]) {
      return [delegate takeStartupPath];
    }
  }
  return {};
}

}  // namespace yaze::platform

extern "C" void yaze_initialize_cocoa() { InitializeCocoa(false); }
extern "C" void yaze_set_macos_document_edited(bool edited) {
  @autoreleasepool {
    if (ImGui::GetCurrentContext() == nullptr ||
        yaze::Application::Instance().GetConfig().service_mode) {
      return;
    }
    NSWindow* window =
        (__bridge NSWindow*)ImGui::GetMainViewport()->PlatformHandleRaw;
    if (window != nil) {
      [window setDocumentEdited:(edited ? YES : NO)];
    }
  }
}

extern "C" void yaze_set_macos_represented_path(const char* path) {
  @autoreleasepool {
    if (ImGui::GetCurrentContext() == nullptr ||
        yaze::Application::Instance().GetConfig().service_mode) {
      return;
    }
    NSWindow* window =
        (__bridge NSWindow*)ImGui::GetMainViewport()->PlatformHandleRaw;
    if (window == nil) {
      return;
    }
    if (path == nullptr || path[0] == '\0') {
      [window setRepresentedURL:nil];
      return;
    }
    NSString* ns_path = [NSString stringWithUTF8String:path];
    if (ns_path != nil) {
      [window setRepresentedURL:[NSURL fileURLWithPath:ns_path]];
    }
  }
}

extern "C" int yaze_run_cocoa_app_delegate(const yaze::AppConfig& config) {
  InitializeCocoa(config.service_mode);

  yaze::AppConfig effective_config = config;
  auto* delegate = (AppDelegate*)[NSApp delegate];
  if (effective_config.rom_file.empty()) {
    const std::string startup_path = [delegate takeStartupPath];
    if (!startup_path.empty()) {
      effective_config.rom_file = startup_path;
      // Finder/Dock opens can arrive during Cocoa launch after main() ran
      // project workspace & editor_control resolution. Apply both before
      // Application::Initialize and SetupEditorHttpServer inspect them.
      for (const auto& [name, value] :
           yaze::project::ApplyProjectWorkspaceEnvironment(
               effective_config.rom_file)) {
        LOG_INFO("App", "Project workspace: %s=%s", name.c_str(),
                 value.c_str());
      }
      if (!effective_config.editor_control &&
          yaze::project::ReadProjectEditorControl(
              yaze::project::ProjectFileForPath(effective_config.rom_file))) {
        effective_config.editor_control = true;
        effective_config.enable_api = true;
        LOG_INFO("App", "Editor control on (project setting)");
      }
    }
  }

  // Initialize the Application singleton with the provided config
  // This will create the Controller and the SDL Window
  yaze::Application::Instance().Initialize(effective_config);

  // Main loop
  // We continue to run our own loop rather than [NSApp run]
  // because we're driving SDL/ImGui manually.
  // SDL's event polling works fine with Cocoa in this setup.

  auto& app = yaze::Application::Instance();
#if defined(YAZE_HTTP_API_ENABLED)
  // Native macOS returns through this loop before main's desktop setup.
  auto api_server = yaze::app::SetupEditorHttpServer(effective_config);
#else
  if (effective_config.enable_api) {
    LOG_WARN("App", "HTTP API requested but unavailable in this build");
  }
#endif

  if (app.IsReady()) {
    @autoreleasepool {
      if (auto* manager = CurrentEditorManager()) {
#if defined(YAZE_HTTP_API_ENABLED)
        manager->SetEnsureHttpServerCallback(
            [&api_server, &effective_config](bool editor_control) {
              if (api_server || !editor_control) {
                return;
              }
              yaze::AppConfig dynamic_config = effective_config;
              dynamic_config.enable_api = true;
              dynamic_config.editor_control = true;
              api_server = yaze::app::SetupEditorHttpServer(dynamic_config);
            });
#endif
        [delegate startOpening:[manager](const std::string& path) {
          manager->QueueDeferredAction([manager, path]() {
            const auto status = manager->OpenRomOrProject(path);
            if (!status.ok()) {
              manager->toast_manager()->Show(std::string(status.message()),
                                            yaze::editor::ToastType::kError);
            }
          });
        }];
        if (auto* ui = manager->ui_coordinator()) {
          ui->SetMainWorkspaceActions(
              []() { return MainWindowOnActiveSpace() != nil; },
              ShowNativeMainWindow);
        }
        ConfigureUpdatePanelCallbacks(manager);
        ConfigureMainWindowNoStretchResize();
      }
      InstallNativeMainMenu();
      DumpNativeMenu("install");
    }
  }

  const auto started = std::chrono::steady_clock::now();
  bool late_dump_done = false;
  while (app.IsReady() && app.GetController()->IsActive()) {
    @autoreleasepool {
#if defined(YAZE_ENABLE_IMGUI_TEST_ENGINE) && YAZE_ENABLE_IMGUI_TEST_ENGINE
      PollNativeMenuTestActions();
#endif
      app.Tick();
      if (!late_dump_done &&
          std::chrono::steady_clock::now() - started > std::chrono::seconds(10)) {
        late_dump_done = true;
        DumpNativeMenu("late");
      }
    }
  }

#if defined(YAZE_HTTP_API_ENABLED)
  if (api_server) api_server->Stop();
#endif
  if (app.IsReady()) {
    RemoveNativeMenuEventFilter();
  }
  app.Shutdown();
  return EXIT_SUCCESS;
}

#endif

#endif
