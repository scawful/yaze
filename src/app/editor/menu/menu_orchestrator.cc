#include "menu_orchestrator.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/editor/core/content_registry.h"
#include "app/editor/editor.h"
#include "app/editor/editor_manager.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/menu/menu_builder.h"
#include "app/editor/menu/menu_shortcut_labels.h"
#include "app/editor/menu/published_beta_panel.h"
#include "app/editor/menu/recent_files_menu_model.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/shell/feedback/feature_hint_manager.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/commands/shortcut_configurator.h"
#include "app/editor/system/commands/shortcut_manager.h"
#include "app/editor/system/editor_registry.h"
#include "app/editor/system/session/project_manager.h"
#include "app/editor/system/session/rom_file_manager.h"
#include "app/editor/system/session/session_coordinator.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/platform_keys.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/platform/sdl_compat.h"
#include "core/features.h"
#include "core/project.h"
#include "rom/rom.h"
#include "util/bps.h"
#include "util/file_util.h"
#include "util/i18n/language_manager.h"
#include "util/i18n/tr.h"
#include "zelda3/overworld/overworld_map.h"

// Menu shortcut labels come from ShortcutManager's live bindings through
// MenuOrchestrator::GetShortcutForAction; never hard-code key hints here.

namespace yaze {
namespace editor {

namespace {

constexpr const char* kLayoutDesignerWindowId = "layout.designer";

// ImGui::MenuItem draws nothing for a null shortcut; avoid passing "".
const char* ShortcutOrNull(const std::string& label) {
  return label.empty() ? nullptr : label.c_str();
}

// Editor window categories that strictly require a loaded ROM to operate.
// Graphics, Sprite, Assembly, Emulator, Agent, Planning, and System can open
// or edit without a ROM loaded.
bool IsCategoryRomRequiredForMenu(const std::string& category) {
  return category == "Overworld" || category == "Dungeon" ||
         category == "Palette" || category == "Screen" ||
         category == "Message" || category == "Music" || category == "Memory";
}

// OS-window fullscreen. The ImGui SDL backends store the SDL window ID in the
// main viewport's PlatformHandle.
#if !defined(__EMSCRIPTEN__) && !(defined(__APPLE__) && TARGET_OS_IOS == 1)
constexpr bool kSupportsWindowFullscreen = true;

SDL_Window* GetMainSdlWindow() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return nullptr;
  }
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  if (viewport == nullptr || viewport->PlatformHandle == nullptr) {
    return nullptr;
  }
  const auto window_id =
      static_cast<Uint32>(reinterpret_cast<intptr_t>(viewport->PlatformHandle));
  return SDL_GetWindowFromID(window_id);
}

bool IsMainWindowFullscreen() {
  SDL_Window* window = GetMainSdlWindow();
  if (window == nullptr) {
    return false;
  }
#ifdef YAZE_USE_SDL3
  return (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
#else
  return (SDL_GetWindowFlags(window) &
          (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != 0;
#endif
}

bool SetMainWindowFullscreen(bool fullscreen) {
  SDL_Window* window = GetMainSdlWindow();
  if (window == nullptr) {
    return false;
  }
#ifdef YAZE_USE_SDL3
  return SDL_SetWindowFullscreen(window, fullscreen);
#else
  return SDL_SetWindowFullscreen(
             window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) == 0;
#endif
}
#else
constexpr bool kSupportsWindowFullscreen = false;
bool IsMainWindowFullscreen() {
  return false;
}
bool SetMainWindowFullscreen(bool) {
  return false;
}
#endif

}  // namespace

MenuOrchestrator::MenuOrchestrator(
    EditorManager* editor_manager, MenuBuilder& menu_builder,
    RomFileManager& rom_manager, ProjectManager& project_manager,
    EditorRegistry& editor_registry, SessionCoordinator& session_coordinator,
    ToastManager& toast_manager, PopupManager& popup_manager)
    : editor_manager_(editor_manager),
      menu_builder_(menu_builder),
      rom_manager_(rom_manager),
      project_manager_(project_manager),
      editor_registry_(editor_registry),
      session_coordinator_(session_coordinator),
      toast_manager_(toast_manager),
      popup_manager_(popup_manager) {}

void MenuOrchestrator::BuildMainMenu() {
  ClearMenu();

  // Build all menu sections in order
  // Traditional order: File, Edit, View, then app-specific menus
  BuildFileMenu();
  BuildEditMenu();
  BuildViewMenu();
  BuildEditorMenu();
  // Windows menu now owns what used to live in the legacy "Window" menu
  // (Sessions, Layout, Snapshots) in addition to the dynamic category
  // toggles from WorkspaceWindowManager.
  BuildPanelsMenu();
  BuildToolsMenu();  // Debug menu items merged into Tools
  BuildHelpMenu();

  // Draw the constructed menu
  menu_builder_.Draw();

  // Render any deferred modal popups owned by the menu layer. These run
  // after the menu stack unwinds so the popup has a clean ImGui stack.
  if (open_save_snapshot_modal_) {
    ImGui::OpenPopup("Save Layout Snapshot##menu_orch_save_snapshot");
    open_save_snapshot_modal_ = false;
  }
  if (ImGui::BeginPopupModal("Save Layout Snapshot##menu_orch_save_snapshot",
                             nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("Snapshot name:");
    ImGui::SetNextItemWidth(gui::ScaledPx(320.0f));
    const bool submitted =
        ImGui::InputText("##snapshot_name", save_snapshot_name_buffer_,
                         sizeof(save_snapshot_name_buffer_),
                         ImGuiInputTextFlags_EnterReturnsTrue);
    const bool has_name = save_snapshot_name_buffer_[0] != '\0';
    ImGui::Separator();
    const ImVec2 modal_btn_size(gui::ScaledPx(120.0f), 0.0f);
    if ((ImGui::Button("Save", modal_btn_size) || submitted) && has_name) {
      if (editor_manager_) {
        editor_manager_->SaveLayoutSnapshotAs(save_snapshot_name_buffer_);
      }
      save_snapshot_name_buffer_[0] = '\0';
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", modal_btn_size)) {
      save_snapshot_name_buffer_[0] = '\0';
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  menu_needs_refresh_ = false;
}

void MenuOrchestrator::BuildFileMenu() {
  menu_builder_.BeginMenu("File");
  AddFileMenuItems();
  menu_builder_.EndMenu();
}

void MenuOrchestrator::AddFileMenuItems() {
  // ROM Operations
  menu_builder_.Item(
      "Open ROM / Project...", ICON_MD_FILE_OPEN, [this]() { OnOpenRom(); },
      ShortcutOrNull(GetShortcutForAction("Open")));
  AddRecentFilesSubmenu();
  menu_builder_
      .Item(
          "Save", ICON_MD_SAVE, [this]() { OnSaveRom(); },
          ShortcutOrNull(GetShortcutForAction("Save")),
          [this]() { return CanSaveRom(); })
      .Item(
          "Save As...", ICON_MD_SAVE_AS, [this]() { OnSaveRomAs(); },
          ShortcutOrNull(GetShortcutForAction("Save As")),
          [this]() { return CanSaveRom(); })
      .Item(
          "Save Scope...", ICON_MD_TUNE,
          [this]() {
            popup_manager_.Show(PopupID::kSaveScope);
            if (editor_manager_) {
              editor_manager_->feature_hint_manager()->MaybeShow(
                  FeatureHintId::kZScreamSave);
            }
          },
          nullptr, [this]() { return CanSaveRom(); })
      .Item(
          "Revert to Saved", ICON_MD_RESTORE, [this]() { OnRevertRom(); },
          nullptr,
          [this]() {
            return editor_manager_ && editor_manager_->CanRevertRom();
          })
      .Item(
#if defined(__APPLE__)
          "Reveal in Finder",
#elif defined(_WIN32)
          "Show in Explorer",
#else
          "Show in File Manager",
#endif
          ICON_MD_FOLDER_OPEN,
          [this]() {
            std::string path;
            if (auto* proj = editor_manager_
                                 ? editor_manager_->GetCurrentProject()
                                 : nullptr;
                proj != nullptr && proj->project_opened() &&
                !proj->filepath.empty()) {
              path = proj->filepath;
            } else if (auto* rom = editor_manager_
                                       ? editor_manager_->GetCurrentRom()
                                       : nullptr;
                       rom != nullptr && rom->is_loaded() &&
                       !rom->filename().empty()) {
              path = rom->filename();
            }
            if (const auto status = util::RevealInFileManager(path);
                !status.ok()) {
              toast_manager_.Show(std::string(status.message()),
                                  ToastType::kWarning);
            }
          },
          nullptr,
          [this]() -> bool {
            if (!editor_manager_) {
              return false;
            }
            if (auto* proj = editor_manager_->GetCurrentProject();
                proj != nullptr && proj->project_opened() &&
                !proj->filepath.empty()) {
              return true;
            }
            auto* rom = editor_manager_->GetCurrentRom();
            return rom != nullptr && rom->is_loaded() &&
                   !rom->filename().empty();
          })
      .Item(
          "Close ROM", ICON_MD_CLOSE, [this]() { OnCloseRom(); },
          ShortcutOrNull(GetShortcutForAction("Close ROM")),
          [this]() {
            return editor_manager_ && editor_manager_->CanCloseRom();
          })
      .Separator();

  // Project Operations (aligned with native macOS File menu)
  menu_builder_
      .Item("New Project", ICON_MD_CREATE_NEW_FOLDER,
            [this]() { OnCreateProject(); })
      .Item("Open Project Only...", ICON_MD_FOLDER_OPEN,
            [this]() { OnOpenProject(); })
      .Item(
          "Save Project", ICON_MD_SAVE, [this]() { OnSaveProject(); }, nullptr,
          [this]() { return CanSaveProject(); })
      .Item(
          "Save Project As...", ICON_MD_SAVE_AS,
          [this]() { OnSaveProjectAs(); }, nullptr,
          [this]() { return CanSaveProject(); })
      .Item(
          "Project Management...", ICON_MD_FOLDER_SPECIAL,
          [this]() { OnShowProjectManagement(); }, nullptr,
          [this]() { return CanSaveProject(); });
  if (auto* beta = PublishedBetaPanel::ForLauncher()) {
    menu_builder_.Item(beta->summary().c_str(), ICON_MD_INFO,
                       [beta]() { beta->Open(); });
  }
  menu_builder_
      .Item(
          "Build Project", ICON_MD_BUILD,
          [this]() {
            if (editor_manager_) {
              editor_manager_->QueueBuildCurrentProject();
            }
          },
          nullptr, [this]() { return HasActiveProject(); })
      .Item(
          "Run Project Output", ICON_MD_PLAY_ARROW,
          [this]() {
            if (editor_manager_) {
              const auto status = editor_manager_->RunCurrentProject();
              if (!status.ok()) {
                toast_manager_.Show(
                    absl::StrFormat("Failed to run project output: %s",
                                    status.message()),
                    ToastType::kError);
              }
            }
          },
          nullptr, [this]() { return HasActiveProject(); })
      .Item(
          "Reload Project ROM", ICON_MD_REFRESH,
          [this]() {
            if (editor_manager_) {
              const auto status = editor_manager_->ReloadProjectRom();
              if (!status.ok()) {
                toast_manager_.Show(
                    absl::StrFormat("Failed to reload project ROM: %s",
                                    status.message()),
                    ToastType::kError);
              }
            }
          },
          nullptr, [this]() { return HasActiveProject() && HasActiveRom(); })
      .Item(
          "Close Project", ICON_MD_CLOSE,
          [this]() {
            if (!editor_manager_) {
              return;
            }
            if (editor_manager_->CanCloseRom()) {
              editor_manager_->CloseRom();
            } else if (HasMultipleSessions()) {
              editor_manager_->CloseCurrentSession();
            }
          },
          nullptr,
          [this]() {
            return HasActiveProject() && editor_manager_ != nullptr &&
                   (editor_manager_->CanCloseRom() || HasMultipleSessions());
          })
      .Separator();

  // Settings and Quit (ROM analysis / backup / BPS live under Tools).
  // Settings stays here when the ImGui menu bar is active so keyboard/mouse
  // access remains complete alongside View > Display Settings.
  menu_builder_
      .Item(
          "Settings", ICON_MD_SETTINGS, [this]() { OnShowSettings(); },
          ShortcutOrNull(GetShortcutForAction(absl::StrFormat(
              "switch.%d", static_cast<int>(EditorType::kSettings)))))
      .Separator()
      .Item(
          "Quit", ICON_MD_EXIT_TO_APP, [this]() { OnQuit(); },
          ShortcutOrNull(GetShortcutForAction("Quit")));
}

void MenuOrchestrator::AddRecentFilesSubmenu() {
  auto& recent = project::RecentFilesManager::GetInstance();
  const auto entries = BuildRecentFileMenuEntries(recent.GetRecentFiles());

  menu_builder_.BeginSubMenu("Open Recent", ICON_MD_HISTORY);
  if (entries.empty()) {
    menu_builder_.DisabledItem("No recent files");
  } else {
    std::set<std::string> used_labels;
    for (const auto& entry : entries) {
      const std::string path = entry.path;
      std::string label =
          entry.exists ? entry.label : entry.label + " (missing)";
      if (!used_labels.insert(label).second) {
        label = entry.exists ? path : path + " (missing)";
        used_labels.insert(label);
      }
      const bool exists = entry.exists;
      menu_builder_.Item(
          label.c_str(), nullptr, [this, path]() { OnOpenRecentFile(path); },
          nullptr, [exists]() { return exists; });
    }
  }
  menu_builder_.Separator().Item(
      "Clear Recent", ICON_MD_DELETE_SWEEP, [this]() { OnClearRecentFiles(); },
      nullptr, [has_entries = !entries.empty()]() { return has_entries; });
  menu_builder_.EndMenu();
}

void MenuOrchestrator::BuildEditMenu() {
  menu_builder_.BeginMenu("Edit");
  AddEditMenuItems();
  menu_builder_.EndMenu();
}

void MenuOrchestrator::AddEditMenuItems() {
  // Undo/Redo operations - delegate to current editor with dynamic action name.
  auto format_history_label = [this](bool is_undo) -> std::string {
    std::string label = is_undo ? "Undo" : "Redo";
    Editor* editor =
        editor_manager_ ? editor_manager_->GetCurrentEditor() : nullptr;
    if (editor != nullptr) {
      const bool available = is_undo ? editor->CanUndo() : editor->CanRedo();
      if (available) {
        std::string desc = is_undo ? editor->GetUndoDescription()
                                   : editor->GetRedoDescription();
        if (!desc.empty()) {
          if (desc.size() > 36) {
            desc.resize(35);
            desc += "…";
          }
          label += " ";
          label += desc;
        }
      }
    }
    return label;
  };
  const std::string undo_label = format_history_label(/*is_undo=*/true);
  const std::string redo_label = format_history_label(/*is_undo=*/false);
  menu_builder_
      .Item(
          undo_label.c_str(), ICON_MD_UNDO, [this]() { OnUndo(); },
          ShortcutOrNull(GetShortcutForAction("Undo")),
          [this]() { return CurrentEditorCanUndo(); })
      .Item(
          redo_label.c_str(), ICON_MD_REDO, [this]() { OnRedo(); },
          ShortcutOrNull(GetShortcutForAction("Redo")),
          [this]() { return CurrentEditorCanRedo(); })
      .Separator();

  // Clipboard operations - delegate to current editor
  menu_builder_
      .Item(
          "Cut", ICON_MD_CONTENT_CUT, [this]() { OnCut(); },
          ShortcutOrNull(GetShortcutForAction("Cut")),
          [this]() { return CurrentEditorCanCut(); })
      .Item(
          "Copy", ICON_MD_CONTENT_COPY, [this]() { OnCopy(); },
          ShortcutOrNull(GetShortcutForAction("Copy")),
          [this]() { return CurrentEditorCanCopy(); })
      .Item(
          "Paste", ICON_MD_CONTENT_PASTE, [this]() { OnPaste(); },
          ShortcutOrNull(GetShortcutForAction("Paste")),
          [this]() { return CurrentEditorCanPaste(); })
      .Separator();

  // Search operations (Find in Files moved to Tools > Global Search)
  menu_builder_.Item(
      "Find", ICON_MD_SEARCH, [this]() { OnFind(); },
      ShortcutOrNull(GetShortcutForAction("Find")),
      [this]() { return CurrentEditorCanFind(); });

  menu_builder_.CustomItems([this]() {
    if (Editor* editor =
            editor_manager_ ? editor_manager_->GetCurrentEditor() : nullptr) {
      editor->DrawEditMenuItems();
    }
  });
}

void MenuOrchestrator::BuildViewMenu() {
  menu_builder_.BeginMenu("View");
  AddViewMenuItems();
  menu_builder_.EndMenu();
}

void MenuOrchestrator::AddViewMenuItems() {
  menu_builder_.Item(
      "Proposals", ICON_MD_INBOX,
      [this] {
        if (editor_manager_)
          editor_manager_->OpenProposalInbox();
      },
      ShortcutOrNull(GetShortcutForAction("Proposal Drawer")),
      [this] { return HasActiveProject(); });
  menu_builder_.Separator();
  AddAppearanceMenuItems();
  menu_builder_.Separator();

  // Right drawers — shared catalog with menu-bar overflow / header switcher.
  AddDrawersMenuItems();
  menu_builder_.Separator();

  // Editor selection (Switch Editor)
  menu_builder_.Item(
      "Switch Editor...", ICON_MD_SWAP_HORIZ,
      [this]() { OnShowEditorSelection(); },
      ShortcutOrNull(GetShortcutForAction("Editor Selection")),
      [this]() { return HasActiveRom(); });
}

void MenuOrchestrator::AddThemeSubmenu() {
  auto& themes = gui::ThemeManager::Get();
  menu_builder_.BeginSubMenu("Theme", ICON_MD_PALETTE);
  const auto names = themes.GetAvailableThemes();
  if (names.empty()) {
    menu_builder_.DisabledItem("No themes available");
  }
  for (const std::string& name : names) {
    menu_builder_.Item(
        name.c_str(), nullptr,
        [name]() {
          auto& manager = gui::ThemeManager::Get();
          if (manager.IsPreviewActive()) {
            manager.EndPreview();
          }
          manager.ApplyTheme(name);
        },
        nullptr, nullptr,
        [name]() {
          return gui::ThemeManager::Get().GetCurrentThemeName() == name;
        });
  }
  menu_builder_.EndMenu();
}

void MenuOrchestrator::AddAppearanceMenuItems() {
  // Appearance/Layout controls
  menu_builder_
      .Item(
          "Show Sidebar", ICON_MD_VIEW_SIDEBAR,
          [this]() {
            if (window_manager_)
              window_manager_->ToggleSidebarVisibility();
          },
          ShortcutOrNull(GetShortcutForAction("view.toggle_activity_bar")),
          [this]() { return window_manager_ != nullptr; },
          [this]() {
            return window_manager_ && window_manager_->IsSidebarVisible();
          })
      .Item(
          "Show Status Bar", ICON_MD_HORIZONTAL_RULE,
          [this]() {
            if (user_settings_) {
              user_settings_->prefs().show_status_bar =
                  !user_settings_->prefs().show_status_bar;
              user_settings_->Save();
              if (status_bar_) {
                status_bar_->SetEnabled(
                    user_settings_->prefs().show_status_bar);
              }
            }
          },
          nullptr, [this]() { return user_settings_ != nullptr; },
          [this]() {
            return user_settings_ && user_settings_->prefs().show_status_bar;
          })
      .Separator();

  AddThemeSubmenu();
  menu_builder_
      .Item(
          "UI Scale: Larger", ICON_MD_ZOOM_IN, [this]() { OnZoomIn(); },
          ShortcutOrNull(GetShortcutForAction("ui.font_scale_increase")),
          [this]() { return editor_manager_ != nullptr; })
      .Item(
          "UI Scale: Smaller", ICON_MD_ZOOM_OUT, [this]() { OnZoomOut(); },
          ShortcutOrNull(GetShortcutForAction("ui.font_scale_decrease")),
          [this]() { return editor_manager_ != nullptr; })
      .Item(
          "UI Scale: Reset", ICON_MD_ZOOM_OUT_MAP, [this]() { OnZoomReset(); },
          ShortcutOrNull(GetShortcutForAction("ui.font_scale_reset")),
          [this]() { return editor_manager_ != nullptr; })
      .Item(
          "Fullscreen", ICON_MD_FULLSCREEN, [this]() { OnToggleFullscreen(); },
          nullptr, []() { return kSupportsWindowFullscreen; },
          []() { return IsMainWindowFullscreen(); })
      .Separator()
      .Item("Display Settings", ICON_MD_DISPLAY_SETTINGS,
            [this]() { OnShowDisplaySettings(); })
      .Item(
          "Welcome Screen", ICON_MD_HOME, [this]() { OnShowWelcomeScreen(); },
          nullptr, [this]() { return editor_manager_ != nullptr; });
}

void MenuOrchestrator::BuildEditorMenu() {
  if (!editor_manager_) {
    return;
  }
  auto* current_editor = editor_manager_->GetCurrentEditor();
  if (!current_editor) {
    return;
  }

  const char* menu_title = nullptr;
  switch (current_editor->type()) {
    case EditorType::kOverworld:
      menu_title = "Overworld";
      break;
    case EditorType::kDungeon:
      menu_title = "Dungeon";
      break;
    case EditorType::kGraphics:
      menu_title = "Graphics";
      break;
    case EditorType::kSprite:
      menu_title = "Sprite";
      break;
    case EditorType::kMusic:
      menu_title = "Music";
      break;
    case EditorType::kScreen:
      menu_title = "Screen";
      break;
    case EditorType::kMessage:
      menu_title = "Message";
      break;
    case EditorType::kPalette:
      menu_title = "Palette";
      break;
    case EditorType::kAssembly:
      menu_title = "Assembly";
      break;
    default:
      return;
  }

  if (menu_title != nullptr) {
    menu_builder_.CustomMenu(menu_title, [this, current_editor, menu_title]() {
      if (current_editor->type() == EditorType::kOverworld) {
        auto* editor_set = editor_manager_->GetCurrentEditorSet();
        if (auto* overworld_editor =
                editor_set ? editor_set->GetOverworldEditor() : nullptr) {
          OverworldEditor::MenuHostActions host_actions;
          host_actions.open_jump_to_map = [this]() {
            OnShowCommandPalette();
          };
          host_actions.jump_to_map_shortcut =
              GetShortcutForAction("Command Palette");
          host_actions.open_proposals_inbox = [this]() {
            if (editor_manager_) {
              editor_manager_->OpenProposalInbox();
            }
          };
          host_actions.proposals_inbox_shortcut =
              GetShortcutForAction("Proposal Drawer");
          host_actions.can_open_proposals_inbox = [this]() {
            return editor_manager_ != nullptr && HasActiveProject();
          };
          host_actions.reset_overworld_layout = [this]() {
            if (editor_manager_) {
              editor_manager_->ResetCurrentEditorLayout();
            }
          };
          host_actions.reset_layout_shortcut =
              GetShortcutForAction("Reset Layout");
          host_actions.can_reset_overworld_layout = [this]() {
            return editor_manager_ != nullptr;
          };
          overworld_editor->DrawOverworldMenu(host_actions);
          return;
        }
      }
      if (current_editor->HasEditorMenu()) {
        current_editor->DrawEditorMenu();
        return;
      }
      if (!window_manager_) {
        ImGui::TextDisabled("%s", tr("Window manager unavailable"));
        return;
      }
      const size_t session_id = window_manager_->GetActiveSessionId();
      const auto descriptors =
          window_manager_->GetWindowsInCategory(session_id, menu_title);
      const bool rom_ok =
          !IsCategoryRomRequiredForMenu(menu_title) || HasActiveRom();
      bool any_added = false;
      for (const auto& descriptor : descriptors) {
        if (!descriptor.IsAdmitted()) {
          continue;
        }
        any_added = true;
        const bool is_open =
            window_manager_->IsWindowOpen(session_id, descriptor.card_id);
        const bool enabled = rom_ok && (!descriptor.enabled_condition ||
                                        descriptor.enabled_condition());
        const char* display_name = tr(descriptor.display_name.c_str());
        const std::string label =
            descriptor.icon.empty()
                ? std::string(display_name)
                : absl::StrFormat("%s %s", descriptor.icon, display_name);
        const std::string shortcut =
            GetShortcutForPanel(descriptor.card_id, descriptor.shortcut_hint);
        if (ImGui::MenuItem(label.c_str(), ShortcutOrNull(shortcut), is_open,
                            enabled)) {
          window_manager_->ToggleWindow(session_id, descriptor.card_id);
        }
      }
      if (!any_added) {
        ImGui::TextDisabled("%s", tr("No windows available"));
      }
    });
  }
}

void MenuOrchestrator::AddDrawersMenuItems() {
  auto* drawers =
      editor_manager_ ? editor_manager_->right_drawer_manager() : nullptr;
  if (!drawers) {
    return;
  }

  menu_builder_.Item(
      "Right Sidebar", ICON_MD_VIEW_SIDEBAR,
      [drawers]() { drawers->ToggleLastDrawer(); }, nullptr, nullptr,
      [drawers]() { return drawers->IsDrawerExpanded(); });
}

// Layout presets remain under Windows > Layout (AddLayoutSubmenu).
// The former View > Layout duplicate was removed to keep one home for layout.

void MenuOrchestrator::BuildPanelsMenu() {
  // Use CustomMenu to integrate dynamic panel content with the menu builder
  menu_builder_.CustomMenu("Windows", [this]() { AddPanelsMenuItems(); });
}

void MenuOrchestrator::AddPanelsMenuItems() {
  if (!window_manager_) {
    ImGui::TextDisabled("%s", tr("Window manager unavailable"));
    return;
  }

  const size_t session_id = session_coordinator_.GetActiveSessionId();
  std::string active_category = window_manager_->GetActiveCategory();
  auto all_categories = window_manager_->GetAllCategories(session_id);

  // Pre-collect non-empty categories (matching Window Browser visibility) so
  // empty/unlisted categories do not create orphaned submenus and Show/Hide All
  // reflect whether any listed windows are available.
  struct PanelCategoryEntry {
    std::string category;
    std::vector<WindowDescriptor> cards;
    bool any_enabled = false;
    bool any_open = false;
  };
  std::vector<PanelCategoryEntry> visible_categories;
  bool has_any_listed_windows = false;
  bool has_any_enabled_window = false;
  bool has_any_open_window = false;
  for (const auto& category : all_categories) {
    auto cards = window_manager_->GetWindowsInCategory(session_id, category);
    std::erase_if(cards, [](const WindowDescriptor& descriptor) {
      return !descriptor.IsListedInWindowBrowser();
    });
    if (cards.empty()) {
      continue;
    }
    has_any_listed_windows = true;
    PanelCategoryEntry entry;
    entry.category = category;
    const bool rom_ok =
        !IsCategoryRomRequiredForMenu(category) || HasActiveRom();
    for (const auto& card : cards) {
      if (rom_ok && (!card.enabled_condition || card.enabled_condition())) {
        entry.any_enabled = true;
        has_any_enabled_window = true;
      }
      if (window_manager_->IsWindowOpen(session_id, card.card_id)) {
        entry.any_open = true;
        has_any_open_window = true;
      }
    }
    entry.cards = std::move(cards);
    visible_categories.push_back(std::move(entry));
  }

  // Window Browser action at top
  if (ImGui::MenuItem(
          absl::StrFormat("%s %s", ICON_MD_APPS, tr("Window Browser")).c_str(),
          ShortcutOrNull(GetShortcutForAction("Window Browser")), false,
          editor_manager_ != nullptr)) {
    OnShowPanelBrowser();
  }
  if (ImGui::MenuItem(
          absl::StrFormat("%s %s", ICON_MD_VISIBILITY, tr("Show All Windows"))
              .c_str(),
          nullptr, false, has_any_enabled_window)) {
    window_manager_->ShowAllWindowsInSession(session_id);
  }
  if (ImGui::MenuItem(absl::StrFormat("%s %s", ICON_MD_VISIBILITY_OFF,
                                      tr("Hide All Windows"))
                          .c_str(),
                      nullptr, false,
                      has_any_listed_windows &&
                          (has_any_enabled_window || has_any_open_window))) {
    window_manager_->HideAllWindowsInSession(session_id);
  }
  ImGui::Separator();

  // Sessions and Layout — folded in from the former "Window" top-level menu.
  // These draw directly against ImGui (not through MenuBuilder) because
  // CustomMenu's callback runs *inside* an already-open BeginMenu scope.
  AddSessionsSubmenu();
  AddLayoutSubmenu();
  AddSidebarSubmenu();
  ImGui::Separator();

  if (visible_categories.empty()) {
    ImGui::TextDisabled("%s", tr("No windows available"));
    return;
  }

  // Show all non-empty categories as direct submenus (no nested "All
  // Categories" wrapper).
  for (const auto& entry : visible_categories) {
    const std::string& category = entry.category;
    const bool rom_ok =
        !IsCategoryRomRequiredForMenu(category) || HasActiveRom();

    // Mark active category with icon
    std::string label =
        (category == active_category)
            ? absl::StrFormat("%s %s", ICON_MD_FOLDER_OPEN, category)
            : absl::StrFormat("%s %s", ICON_MD_FOLDER, category);

    if (ImGui::BeginMenu(label.c_str())) {
      if (ImGui::MenuItem(
              absl::StrFormat("%s %s", ICON_MD_VISIBILITY, tr("Show Category"))
                  .c_str(),
              nullptr, false, entry.any_enabled)) {
        window_manager_->ShowAllWindowsInCategory(session_id, category);
      }
      if (ImGui::MenuItem(absl::StrFormat("%s %s", ICON_MD_VISIBILITY_OFF,
                                          tr("Hide Category"))
                              .c_str(),
                          nullptr, false,
                          entry.any_enabled || entry.any_open)) {
        window_manager_->HideAllWindowsInCategory(session_id, category);
      }
      ImGui::Separator();

      for (const auto& card : entry.cards) {
        const bool is_visible =
            window_manager_->IsWindowOpen(session_id, card.card_id);
        const bool card_enabled =
            rom_ok && (!card.enabled_condition || card.enabled_condition());
        const std::string shortcut =
            GetShortcutForPanel(card.card_id, card.shortcut_hint);

        // Show icon for visible panels
        const char* display_name = tr(card.display_name.c_str());
        std::string item_label =
            is_visible
                ? absl::StrFormat("%s %s", ICON_MD_CHECK_BOX, display_name)
                : absl::StrFormat("%s %s", ICON_MD_CHECK_BOX_OUTLINE_BLANK,
                                  display_name);

        if (ImGui::MenuItem(item_label.c_str(), ShortcutOrNull(shortcut), false,
                            card_enabled)) {
          window_manager_->ToggleWindow(session_id, card.card_id);
        }
      }
      ImGui::EndMenu();
    }
  }
}

void MenuOrchestrator::BuildToolsMenu() {
  menu_builder_.BeginMenu("Tools");
  AddToolsMenuItems();
  menu_builder_.EndMenu();
}

void MenuOrchestrator::AddToolsMenuItems() {
  AddSearchMenuItems();
  if (editor_manager_) {
    menu_builder_
        .Item("UI Components", ICON_MD_DASHBOARD,
              [this]() {
                editor_manager_->ui_area_annotator()->OpenComponents();
              })
        .Item("Saved UI Feedback", ICON_MD_EDIT_NOTE, [this]() {
          editor_manager_->ui_area_annotator()->SetViewerOpen(true);
        });
  }
  AddHackWorkflowMenuItems();
  menu_builder_.Separator();

  AddRomAnalysisMenuItems();
  AddAsarIntegrationMenuItems();
  menu_builder_.Separator();

  AddDevelopmentMenuItems();
}

void MenuOrchestrator::AddSearchMenuItems() {
  // Search & Navigation
  menu_builder_
      .Item(
          "Global Search", ICON_MD_SEARCH, [this]() { OnShowGlobalSearch(); },
          ShortcutOrNull(GetShortcutForAction("Global Search")))
      .Item(
          "Command Palette", ICON_MD_SEARCH,
          [this]() { OnShowCommandPalette(); },
          ShortcutOrNull(GetShortcutForAction("Command Palette")))
      .Item(
          "Find Window…", ICON_MD_DASHBOARD, [this]() { OnShowPanelFinder(); },
          ShortcutOrNull(GetShortcutForAction("Window Finder")))
      .Item(
          "Resource Label Manager", ICON_MD_LABEL,
          [this]() { OnShowResourceLabelManager(); }, nullptr,
          [this]() { return HasActiveRom(); });
}

void MenuOrchestrator::AddHackWorkflowMenuItems() {
  using WorkflowItem = ContentRegistry::WorkflowActions::ActionDef;

  std::map<std::string, std::vector<WorkflowItem>> grouped_items;

  if (window_manager_) {
    const size_t session_id = session_coordinator_.GetActiveSessionId();
    const auto categories = window_manager_->GetAllCategories(session_id);
    for (const auto& category : categories) {
      const bool rom_required = IsCategoryRomRequiredForMenu(category);
      for (const auto& descriptor :
           window_manager_->GetWindowsInCategory(session_id, category)) {
        if (descriptor.workflow_group.empty()) {
          continue;
        }
        WorkflowItem item;
        item.id = absl::StrFormat("panel.%s", descriptor.card_id);
        item.group = descriptor.workflow_group;
        item.label = descriptor.workflow_label.empty()
                         ? descriptor.display_name
                         : descriptor.workflow_label;
        item.description =
            descriptor.workflow_description.empty()
                ? absl::StrFormat("Open %s", descriptor.display_name)
                : descriptor.workflow_description;
        item.shortcut =
            GetShortcutForPanel(descriptor.card_id, descriptor.shortcut_hint);
        item.priority = descriptor.workflow_priority;
        item.callback = [this, session_id, panel_id = descriptor.card_id]() {
          if (window_manager_) {
            window_manager_->OpenWindow(session_id, panel_id);
          }
        };
        auto inner_enabled = descriptor.enabled_condition;
        item.enabled = [this, rom_required, inner_enabled]() {
          return (!rom_required || HasActiveRom()) &&
                 (!inner_enabled || inner_enabled());
        };
        const std::string group = item.group.empty() ? "General" : item.group;
        grouped_items[group].push_back(std::move(item));
      }
    }
  }

  for (const auto& action : ContentRegistry::WorkflowActions::GetAll()) {
    WorkflowItem item = action;
    item.shortcut = FormatShortcutHint(action.shortcut);
    const std::string group = item.group.empty() ? "General" : item.group;
    grouped_items[group].push_back(std::move(item));
  }

  if (grouped_items.empty()) {
    return;
  }

  menu_builder_.BeginSubMenu("Hack Workflows", ICON_MD_ROUTE);
  for (auto& [group, items] : grouped_items) {
    std::sort(items.begin(), items.end(),
              [](const WorkflowItem& lhs, const WorkflowItem& rhs) {
                if (lhs.priority != rhs.priority) {
                  return lhs.priority < rhs.priority;
                }
                return lhs.label < rhs.label;
              });
    menu_builder_.BeginSubMenu(group.c_str(), ICON_MD_WORKSPACE_PREMIUM);
    for (const auto& item : items) {
      MenuBuilder::EnabledCheck enabled = item.enabled;
      menu_builder_.Item(item.label.c_str(), item.callback,
                         ShortcutOrNull(item.shortcut), enabled);
    }
    menu_builder_.EndMenu();
  }
  menu_builder_.EndMenu();
}

void MenuOrchestrator::AddRomAnalysisMenuItems() {
  // ROM Analysis (document tooling moved from File)
  menu_builder_.BeginSubMenu("ROM Analysis", ICON_MD_STORAGE)
      .Item(
          "ROM Information", ICON_MD_INFO, [this]() { OnShowRomInfo(); },
          nullptr, [this]() { return HasActiveRom(); })
      .Item(
          "Create Backup", ICON_MD_BACKUP, [this]() { OnCreateBackup(); },
          nullptr, [this]() { return HasActiveRom(); })
      .Item(
          "Restore Points...", ICON_MD_HISTORY,
          [this]() { popup_manager_.Show(PopupID::kRomBackups); }, nullptr,
          [this]() { return HasActiveRom(); })
      .Item(
          "Validate ROM", ICON_MD_CHECK_CIRCLE, [this]() { OnValidateRom(); },
          nullptr, [this]() { return HasActiveRom(); })
      .Separator()
      .Item(
          "Export BPS Patch...", ICON_MD_DIFFERENCE,
          [this]() { OnExportBpsPatch(); }, nullptr,
          [this]() { return HasActiveRom(); })
      .Item(
          "Apply BPS Patch...", ICON_MD_BUILD, [this]() { OnApplyBpsPatch(); },
          nullptr, [this]() { return HasActiveRom(); })
      .EndMenu();

  // ZSCustomOverworld (moved from Debug menu)
  menu_builder_.BeginSubMenu("ZSCustomOverworld", ICON_MD_CODE)
      .Item(
          "Check ROM Version", ICON_MD_INFO, [this]() { OnCheckRomVersion(); },
          nullptr, [this]() { return HasActiveRom(); })
      .Item(
          "Upgrade ROM (Overworld Editor)...", ICON_MD_UPGRADE,
          [this]() { OnOpenOverworldForUpgrade(); }, nullptr,
          [this]() { return HasActiveRom(); })
      .Item(
          "Toggle Custom Loading", ICON_MD_SETTINGS,
          [this]() { OnToggleCustomLoading(); }, nullptr, nullptr,
          []() {
            return core::FeatureFlags::get().overworld.kLoadCustomOverworld;
          })
      .EndMenu();
}

void MenuOrchestrator::AddAsarIntegrationMenuItems() {
  // Asar Integration (moved from Debug menu)
  menu_builder_.BeginSubMenu("Asar Integration", ICON_MD_BUILD)
      .Item("Asar Status", ICON_MD_INFO,
            [this]() { popup_manager_.Show(PopupID::kAsarIntegration); })
      .Item(
          "Toggle ASM Patch", ICON_MD_CODE, [this]() { OnToggleAsarPatch(); },
          nullptr, [this]() { return HasActiveRom(); },
          []() {
            return core::FeatureFlags::get()
                .overworld.kApplyZSCustomOverworldASM;
          })
      .EndMenu();
}

void MenuOrchestrator::AddDevelopmentMenuItems() {
  // Development Tools — right-sidebar content is toggled under View.
  menu_builder_.BeginSubMenu("Development", ICON_MD_DEVELOPER_MODE)
      .Item(
          "Memory Editor", ICON_MD_MEMORY, [this]() { OnShowMemoryEditor(); },
          nullptr, [this]() { return HasActiveRom(); })
      .Item("Assembly Editor", ICON_MD_CODE,
            [this]() { OnShowAssemblyEditor(); })
      .Item("Feature Flags", ICON_MD_FLAG,
            [this]() { popup_manager_.Show(PopupID::kFeatureFlags); })
      .Item(
          "Edit Project File...", ICON_MD_DESCRIPTION,
          [this]() { OnShowProjectFileEditor(); }, nullptr,
          [this]() { return CanSaveProject(); })
      .Item("Performance Dashboard", ICON_MD_SPEED,
            [this]() { OnShowPerformanceDashboard(); })
      .Separator()
#if defined(YAZE_ENABLE_TESTING) || \
    (defined(IMGUI_ENABLE_TEST_ENGINE) && IMGUI_ENABLE_TEST_ENGINE)
      .Item(
          "Test Dashboard", ICON_MD_DASHBOARD,
          [this]() { OnShowTestDashboard(); },
          ShortcutOrNull(GetShortcutForAction("Test Dashboard")))
#endif
      .Item("ImGui Demo", ICON_MD_BUG_REPORT, [this]() { OnShowImGuiDemo(); })
      .Item("ImGui Metrics", ICON_MD_ANALYTICS,
            [this]() { OnShowImGuiMetrics(); })
      .EndMenu();
}

void MenuOrchestrator::AddTestingMenuItems() {
  // Testing (moved from Debug menu)
  menu_builder_.BeginSubMenu("Testing", ICON_MD_SCIENCE);
#if defined(YAZE_ENABLE_TESTING) || \
    (defined(IMGUI_ENABLE_TEST_ENGINE) && IMGUI_ENABLE_TEST_ENGINE)
  menu_builder_
      // Test suites run from the dashboard; the former "Run All/Unit/
      // Integration/E2E" items only showed toasts and were removed.
      .Item(
          "Test Dashboard", ICON_MD_DASHBOARD,
          [this]() { OnShowTestDashboard(); },
          ShortcutOrNull(GetShortcutForAction("Test Dashboard")));
#else
  menu_builder_.DisabledItem(
      "Testing support disabled (YAZE_ENABLE_TESTING=OFF)", ICON_MD_INFO);
#endif
  menu_builder_.EndMenu();
}

// Sessions submenu (folded from the former top-level "Window" menu).
// Drawn inline inside the "Windows" CustomMenu callback using raw ImGui
// calls so the entries land in the same menu scope.
void MenuOrchestrator::AddSessionsSubmenu() {
  if (ImGui::BeginMenu(absl::StrFormat("%s Sessions", ICON_MD_TAB).c_str())) {
    if (ImGui::MenuItem(absl::StrFormat("%s New Session", ICON_MD_ADD).c_str(),
                        ShortcutOrNull(GetShortcutForAction("New Session")))) {
      OnCreateNewSession();
    }
    if (ImGui::MenuItem(
            absl::StrFormat("%s Duplicate Session", ICON_MD_CONTENT_COPY)
                .c_str(),
            ShortcutOrNull(GetShortcutForAction("Duplicate Session")), false,
            HasActiveRom())) {
      OnDuplicateCurrentSession();
    }
    if (ImGui::MenuItem(
            absl::StrFormat("%s Close Session", ICON_MD_CLOSE).c_str(),
            ShortcutOrNull(GetShortcutForAction("Close Session")), false,
            HasMultipleSessions())) {
      OnCloseCurrentSession();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(
            absl::StrFormat("%s Session Switcher", ICON_MD_SWITCH_ACCOUNT)
                .c_str(),
            ShortcutOrNull(GetShortcutForAction("Session Switcher")), false,
            HasMultipleSessions())) {
      OnShowSessionSwitcher();
    }
    if (ImGui::MenuItem(
            absl::StrFormat("%s Session Manager", ICON_MD_VIEW_LIST).c_str())) {
      OnShowSessionManager();
    }
    ImGui::EndMenu();
  }
}

// Layout submenu (folded from the former top-level "Window" menu).
// Contains Save/Load/Reset, session snapshots, and named presets.
void MenuOrchestrator::AddLayoutSubmenu() {
  const bool layout_enabled = HasCurrentEditor();
  auto apply_preset = [this](const char* name) {
    if (editor_manager_)
      editor_manager_->ApplyLayoutPreset(name);
  };
  auto apply_profile = [this](const char* name) {
    if (editor_manager_)
      editor_manager_->ApplyLayoutProfile(name);
  };

  if (ImGui::BeginMenu(
          absl::StrFormat("%s Layout", ICON_MD_VIEW_QUILT).c_str())) {
    if (ImGui::MenuItem(absl::StrFormat("%s Open Layout Designer",
                                        ICON_MD_DASHBOARD_CUSTOMIZE)
                            .c_str(),
                        nullptr, false, window_manager_ != nullptr)) {
      OnShowLayoutDesigner();
    }
    ImGui::Separator();

    if (ImGui::MenuItem(absl::StrFormat("%s Save Layout", ICON_MD_SAVE).c_str(),
                        ShortcutOrNull(GetShortcutForAction("Save Layout")),
                        false, editor_manager_ != nullptr)) {
      OnSaveWorkspaceLayout();
    }
    if (ImGui::MenuItem(
            absl::StrFormat("%s Load Layout", ICON_MD_FOLDER_OPEN).c_str(),
            ShortcutOrNull(GetShortcutForAction("Load Layout")), false,
            editor_manager_ != nullptr)) {
      OnLoadWorkspaceLayout();
    }
    if (ImGui::MenuItem(
            absl::StrFormat("%s Reset Layout", ICON_MD_RESET_TV).c_str(),
            ShortcutOrNull(GetShortcutForAction("Reset Layout")), false,
            editor_manager_ != nullptr)) {
      OnResetWorkspaceLayout();
    }
    if (ImGui::MenuItem(
            absl::StrFormat("%s Try Default Editor Layout", ICON_MD_REFRESH)
                .c_str(),
            nullptr, false, layout_enabled)) {
      if (editor_manager_)
        editor_manager_->ResetCurrentEditorLayout();
    }
    if (ImGui::MenuItem(
            "Restore Layout Before Default", nullptr, false,
            editor_manager_ && editor_manager_->HasPreviousEditorLayout())) {
      editor_manager_->RestorePreviousEditorLayout();
    }

    ImGui::Separator();
    if (ImGui::BeginMenu(
            absl::StrFormat("%s Snapshots", ICON_MD_BOOKMARKS).c_str(),
            layout_enabled)) {
      if (ImGui::MenuItem(
              absl::StrFormat("%s Save Snapshot As...", ICON_MD_BOOKMARK_ADD)
                  .c_str(),
              nullptr, false, layout_enabled)) {
        save_snapshot_name_buffer_[0] = '\0';
        open_save_snapshot_modal_ = true;
      }

      // Named snapshots (session-scoped, in-memory).
      std::vector<std::string> named =
          editor_manager_ ? editor_manager_->ListLayoutSnapshots()
                          : std::vector<std::string>{};
      if (!named.empty()) {
        ImGui::Separator();
        for (const auto& name : named) {
          gui::IdScope snapshot_id(name.c_str());
          if (ImGui::MenuItem(
                  absl::StrFormat("%s %s", ICON_MD_RESTORE, name).c_str(),
                  nullptr, false, layout_enabled)) {
            if (editor_manager_)
              editor_manager_->RestoreLayoutSnapshot(name);
          }
          ImGui::SameLine(ImGui::GetContentRegionAvail().x);
          if (ImGui::SmallButton(ICON_MD_DELETE)) {
            if (editor_manager_)
              editor_manager_->DeleteLayoutSnapshot(name);
          }
          ImGui::SetItemTooltip("%s", tr("Delete this layout snapshot"));
        }
      }

      ImGui::Separator();
      // Legacy unnamed temporary slot (backward-compatible Capture/Restore).
      if (ImGui::MenuItem(
              absl::StrFormat("%s Capture Unnamed", ICON_MD_BOOKMARK_ADD)
                  .c_str(),
              nullptr, false, layout_enabled)) {
        if (editor_manager_)
          editor_manager_->CaptureTemporaryLayoutSnapshot();
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Restore Unnamed", ICON_MD_RESTORE).c_str(),
              nullptr, false, layout_enabled)) {
        if (editor_manager_)
          editor_manager_->RestoreTemporaryLayoutSnapshot();
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Clear Unnamed", ICON_MD_BOOKMARK_REMOVE)
                  .c_str(),
              nullptr, false, layout_enabled)) {
        if (editor_manager_)
          editor_manager_->ClearTemporaryLayoutSnapshot();
      }
      ImGui::EndMenu();
    }

    ImGui::Separator();
    if (ImGui::BeginMenu(
            absl::StrFormat("%s Presets", ICON_MD_DASHBOARD).c_str())) {
      if (ImGui::MenuItem(absl::StrFormat("%s Code", ICON_MD_CODE).c_str(),
                          nullptr, false, layout_enabled)) {
        apply_profile("code");
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Debug", ICON_MD_BUG_REPORT).c_str(), nullptr,
              false, layout_enabled)) {
        apply_profile("debug");
      }
      if (ImGui::MenuItem(absl::StrFormat("%s Mapping", ICON_MD_MAP).c_str(),
                          nullptr, false, layout_enabled)) {
        apply_profile("mapping");
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Chat + Agent", ICON_MD_SMART_TOY).c_str(),
              nullptr, false, layout_enabled)) {
        apply_profile("chat");
      }
      ImGui::Separator();
      if (ImGui::MenuItem(
              absl::StrFormat("%s Desktop Studio", ICON_MD_DESKTOP_WINDOWS)
                  .c_str(),
              nullptr, false, layout_enabled)) {
        apply_preset("Desktop Studio");
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Laptop Compact", ICON_MD_LAPTOP_MAC).c_str(),
              nullptr, false, layout_enabled)) {
        apply_preset("Laptop Compact");
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Art & Pixel Focus", ICON_MD_BRUSH).c_str(),
              nullptr, false, layout_enabled)) {
        apply_preset("Art & Pixel Focus");
      }
      ImGui::Separator();
      if (ImGui::MenuItem(
              absl::StrFormat("%s Minimal", ICON_MD_VIEW_COMPACT).c_str(),
              nullptr, false, layout_enabled)) {
        apply_preset("Minimal");
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Developer", ICON_MD_DEVELOPER_MODE).c_str(),
              nullptr, false, layout_enabled)) {
        OnLoadDeveloperLayout();
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Designer", ICON_MD_DESIGN_SERVICES).c_str(),
              nullptr, false, layout_enabled)) {
        OnLoadDesignerLayout();
      }
      if (ImGui::MenuItem(absl::StrFormat("%s Writer", ICON_MD_CHAT).c_str(),
                          nullptr, false, layout_enabled)) {
        apply_preset("Writer");
      }
      if (ImGui::MenuItem(absl::StrFormat("%s Modder", ICON_MD_BUILD).c_str(),
                          nullptr, false, layout_enabled)) {
        OnLoadModderLayout();
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Overworld Expert", ICON_MD_MAP).c_str(),
              nullptr, false, layout_enabled)) {
        apply_preset("Overworld Expert");
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Dungeon Expert", ICON_MD_CASTLE).c_str(),
              nullptr, false, layout_enabled)) {
        apply_preset("Dungeon Expert");
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Testing", ICON_MD_SCIENCE).c_str(), nullptr,
              false, layout_enabled)) {
        apply_preset("Testing");
      }
      if (ImGui::MenuItem(
              absl::StrFormat("%s Audio", ICON_MD_MUSIC_NOTE).c_str(), nullptr,
              false, layout_enabled)) {
        apply_preset("Audio");
      }
      ImGui::Separator();
      if (ImGui::MenuItem(
              absl::StrFormat("%s Manage Presets...", ICON_MD_TUNE).c_str(),
              nullptr, false, editor_manager_ != nullptr)) {
        OnShowLayoutPresets();
      }
      ImGui::EndMenu();
    }
    ImGui::EndMenu();
  }
}

// Sidebar submenu — surfaces ActivityBar pin/hide/reorder operations so the
// feature is discoverable from the menubar without touching the rail.
void MenuOrchestrator::AddSidebarSubmenu() {
  if (!user_settings_) {
    return;
  }

  if (!ImGui::BeginMenu(
          absl::StrFormat("%s Sidebar", ICON_MD_VIEW_SIDEBAR).c_str())) {
    return;
  }

  auto persist = [this]() {
    (void)user_settings_->Save();
  };
  auto& prefs = user_settings_->prefs();

  if (ImGui::MenuItem(
          absl::StrFormat("%s Reset Order", ICON_MD_RESTART_ALT).c_str(),
          nullptr, false, !prefs.sidebar_order.empty())) {
    prefs.sidebar_order.clear();
    persist();
  }
  if (ImGui::MenuItem(
          absl::StrFormat("%s Show All Categories", ICON_MD_VISIBILITY).c_str(),
          nullptr, false, !prefs.sidebar_hidden.empty())) {
    prefs.sidebar_hidden.clear();
    persist();
  }

  ImGui::Separator();

  const size_t session_id = session_coordinator_.GetActiveSessionId();
  std::vector<std::string> categories;
  if (window_manager_) {
    categories = window_manager_->GetAllCategories(session_id);
  }

  // Build pinned list (in canonical category order).
  std::vector<std::string> pinned_list;
  std::vector<std::string> hidden_list;
  for (const auto& cat : categories) {
    if (cat == WorkspaceWindowManager::kDashboardCategory)
      continue;
    if (prefs.sidebar_pinned.count(cat))
      pinned_list.push_back(cat);
    if (prefs.sidebar_hidden.count(cat))
      hidden_list.push_back(cat);
  }

  if (ImGui::BeginMenu(
          absl::StrFormat("%s Pinned", ICON_MD_PUSH_PIN).c_str())) {
    if (pinned_list.empty()) {
      ImGui::TextDisabled("(none)");
    } else {
      for (const auto& cat : pinned_list) {
        gui::IdScope cat_id(cat.c_str());
        if (ImGui::MenuItem(
                absl::StrFormat("%s Unpin %s", ICON_MD_CLOSE, cat).c_str())) {
          prefs.sidebar_pinned.erase(cat);
          persist();
        }
      }
    }
    ImGui::EndMenu();
  }

  if (ImGui::BeginMenu(
          absl::StrFormat("%s Hidden", ICON_MD_VISIBILITY_OFF).c_str())) {
    if (hidden_list.empty()) {
      ImGui::TextDisabled("(none)");
    } else {
      for (const auto& cat : hidden_list) {
        gui::IdScope cat_id(cat.c_str());
        if (ImGui::MenuItem(
                absl::StrFormat("%s Show %s", ICON_MD_VISIBILITY, cat)
                    .c_str())) {
          prefs.sidebar_hidden.erase(cat);
          persist();
        }
      }
    }
    ImGui::EndMenu();
  }

  ImGui::Separator();

  // Per-category toggles (pin/hide) for all categories. Keeps the menu
  // discoverable even for users who haven't right-clicked the rail.
  std::vector<std::string> customizable_categories;
  customizable_categories.reserve(categories.size());
  for (const auto& cat : categories) {
    if (cat != WorkspaceWindowManager::kDashboardCategory) {
      customizable_categories.push_back(cat);
    }
  }

  if (ImGui::BeginMenu(absl::StrFormat("%s Customize", ICON_MD_TUNE).c_str())) {
    if (customizable_categories.empty()) {
      ImGui::TextDisabled("No categories available");
    } else {
      for (const auto& cat : customizable_categories) {
        gui::IdScope cat_id(cat.c_str());
        const bool pinned = prefs.sidebar_pinned.count(cat) > 0;
        const bool hidden = prefs.sidebar_hidden.count(cat) > 0;
        if (ImGui::BeginMenu(cat.c_str())) {
          if (ImGui::MenuItem(pinned ? "Unpin from Top" : "Pin to Top", nullptr,
                              pinned)) {
            if (pinned) {
              prefs.sidebar_pinned.erase(cat);
            } else {
              prefs.sidebar_pinned.insert(cat);
            }
            persist();
          }
          if (ImGui::MenuItem(hidden ? "Show on Sidebar" : "Hide from Sidebar",
                              nullptr, hidden)) {
            if (hidden) {
              prefs.sidebar_hidden.erase(cat);
            } else {
              prefs.sidebar_hidden.insert(cat);
            }
            persist();
          }
          ImGui::EndMenu();
        }
      }
    }
    ImGui::EndMenu();
  }

  ImGui::EndMenu();
}

void MenuOrchestrator::BuildHelpMenu() {
  menu_builder_.BeginMenu("Help");
  AddHelpMenuItems();
  menu_builder_.EndMenu();
}

void MenuOrchestrator::AddHelpMenuItems() {
  menu_builder_
      .Item(
          "Keyboard Shortcuts", ICON_MD_KEYBOARD,
          [this]() {
            if (window_manager_) {
              window_manager_->TriggerShowShortcuts();
            }
          },
          ShortcutOrNull(GetShortcutForAction("Keyboard Shortcuts")),
          [this]() { return window_manager_ != nullptr; })
      .Item("Getting Started", ICON_MD_PLAY_ARROW,
            [this]() { OnShowGettingStarted(); })
      .Item("What's New", ICON_MD_NEW_RELEASES, [this]() { OnShowWhatsNew(); })
      .Separator()
      .BeginSubMenu("Documentation", ICON_MD_MENU_BOOK)
      .Item("Coming from ZScream", ICON_MD_COMPARE_ARROWS,
            [this]() { OnShowComingFromZScream(); })
      .Item("Supported Features", ICON_MD_CHECK_CIRCLE,
            [this]() { OnShowSupportedFeatures(); })
      .Item("CLI Usage", ICON_MD_TERMINAL, [this]() { OnShowCLIUsage(); })
      .Item("Build Instructions", ICON_MD_BUILD,
            [this]() { OnShowBuildInstructions(); })
      .Item("Troubleshooting", ICON_MD_BUILD_CIRCLE,
            [this]() { OnShowTroubleshooting(); })
      .Item("Contributing", ICON_MD_VOLUNTEER_ACTIVISM,
            [this]() { OnShowContributing(); })
      .EndMenu()
      .Separator()
      .Item(
          "About", ICON_MD_INFO, [this]() { OnShowAbout(); },
          ShortcutOrNull(GetShortcutForAction("Show About")));

  menu_builder_.Separator();
  menu_builder_.BeginSubMenu("Language", ICON_MD_LANGUAGE);
  const auto locales = i18n::LanguageManager::Get().GetAvailableLocales();
  if (locales.empty()) {
    menu_builder_.DisabledItem("No languages available");
  }
  for (const std::string& locale : locales) {
    menu_builder_.Item(
        locale.c_str(), nullptr,
        [locale]() { i18n::LanguageManager::Get().SetLanguage(locale); },
        nullptr, nullptr,
        [locale]() {
          return i18n::LanguageManager::Get().GetCurrentLocale() == locale;
        });
  }
  menu_builder_.EndMenu();
}

// Menu state management
void MenuOrchestrator::ClearMenu() {
  menu_builder_.Clear();
}

void MenuOrchestrator::RefreshMenu() {
  menu_needs_refresh_ = true;
}

// Menu item callbacks - delegate to appropriate managers
void MenuOrchestrator::OnOpenRom() {
  // Delegate to EditorManager's LoadRom which handles session management
  if (editor_manager_) {
    auto status = editor_manager_->LoadRom();
    if (!status.ok()) {
      toast_manager_.Show(
          absl::StrFormat("Failed to load ROM: %s", status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnSaveRom() {
  // Normal Save includes the project's editor drafts as well as ROM work.
  if (editor_manager_) {
    auto status = editor_manager_->SaveCurrentSession();
    if (!status.ok()) {
      if (absl::IsCancelled(status)) {
        return;
      }
      toast_manager_.Show(
          absl::StrFormat("Failed to save: %s", status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnSaveRomAs() {
  if (editor_manager_) {
    auto status = editor_manager_->SaveCurrentSessionAs();
    if (!status.ok() && !absl::IsCancelled(status)) {
      toast_manager_.Show(
          absl::StrFormat("Failed to save a copy: %s", status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnCreateProject() {
  // Delegate to EditorManager which handles the full project creation flow
  if (editor_manager_) {
    auto status = editor_manager_->CreateNewProject();
    if (!status.ok()) {
      toast_manager_.Show(
          absl::StrFormat("Failed to create project: %s", status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnOpenProject() {
  // Delegate to EditorManager which handles ROM loading and session creation
  if (editor_manager_) {
    auto status = editor_manager_->OpenProject();
    if (!status.ok()) {
      toast_manager_.Show(
          absl::StrFormat("Failed to open project: %s", status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnCreateLyraTerrain() {
  if (editor_manager_) {
    auto status = editor_manager_->CreateLyraTerrain();
    if (!status.ok()) {
      toast_manager_.Show(
          absl::StrFormat("Failed to create Special World terrain: %s",
                          status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnOpenLyraTerrain() {
  if (editor_manager_) {
    auto status = editor_manager_->OpenLyraTerrain();
    if (!status.ok()) {
      toast_manager_.Show(
          absl::StrFormat("Failed to open Special World terrain: %s",
                          status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnSaveProject() {
  // Delegate to EditorManager which updates project with current state
  if (editor_manager_) {
    auto status = editor_manager_->SaveProject();
    if (!status.ok()) {
      if (!popup_manager_.IsVisible(PopupID::kProjectDescriptorChanged)) {
        toast_manager_.Show(
            absl::StrFormat("Failed to save project: %s", status.message()),
            ToastType::kError);
      }
    } else {
      toast_manager_.Show("Project saved successfully", ToastType::kSuccess);
    }
  }
}

void MenuOrchestrator::OnSaveProjectAs() {
  // Delegate to EditorManager
  if (editor_manager_) {
    auto status = editor_manager_->SaveProjectAs();
    if (!status.ok()) {
      toast_manager_.Show(
          absl::StrFormat("Failed to save project as: %s", status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnShowProjectManagement() {
  // Show project management panel in right sidebar
  if (editor_manager_) {
    editor_manager_->ShowProjectManagement();
  }
}

void MenuOrchestrator::OnShowProjectFileEditor() {
  // Open the project file editor with the current project file
  if (editor_manager_) {
    editor_manager_->ShowProjectFileEditor();
  }
}

void MenuOrchestrator::OnOpenRecentFile(const std::string& path) {
  if (!editor_manager_) {
    return;
  }
  // OpenRomOrProject routes through the unsaved-work confirmation itself.
  auto status = editor_manager_->OpenRomOrProject(path);
  if (!status.ok()) {
    toast_manager_.Show(
        absl::StrFormat("Failed to open %s: %s", path, status.message()),
        ToastType::kError);
  }
}

void MenuOrchestrator::OnClearRecentFiles() {
  auto& recent = project::RecentFilesManager::GetInstance();
  recent.Clear();
  recent.Save();
}

void MenuOrchestrator::OnCloseRom() {
  if (editor_manager_) {
    editor_manager_->CloseRom();
  }
}

void MenuOrchestrator::OnRevertRom() {
  if (!editor_manager_) {
    return;
  }
  auto status = editor_manager_->RevertRomToSaved();
  if (!status.ok()) {
    toast_manager_.Show(absl::StrFormat("Revert failed: %s", status.message()),
                        ToastType::kError, 6.0f);
  }
}

// Edit menu actions - delegate to current editor
void MenuOrchestrator::OnUndo() {
  if (editor_manager_) {
    auto* current_editor = ResolveEditorForEditCommand(editor_manager_);
    if (current_editor) {
      // Capture description before undo moves the action to the redo stack
      std::string desc = current_editor->GetUndoDescription();
      auto status = current_editor->Undo();
      if (status.ok()) {
        if (!desc.empty()) {
          toast_manager_.Show(absl::StrFormat("Undid: %s", desc),
                              ToastType::kInfo, 2.0f);
        }
      } else {
        toast_manager_.Show(
            absl::StrFormat("Undo failed: %s", status.message()),
            ToastType::kError);
      }
    }
  }
}

void MenuOrchestrator::OnRedo() {
  if (editor_manager_) {
    auto* current_editor = ResolveEditorForEditCommand(editor_manager_);
    if (current_editor) {
      // Capture description before redo moves the action to the undo stack
      std::string desc = current_editor->GetRedoDescription();
      auto status = current_editor->Redo();
      if (status.ok()) {
        if (!desc.empty()) {
          toast_manager_.Show(absl::StrFormat("Redid: %s", desc),
                              ToastType::kInfo, 2.0f);
        }
      } else {
        toast_manager_.Show(
            absl::StrFormat("Redo failed: %s", status.message()),
            ToastType::kError);
      }
    }
  }
}

void MenuOrchestrator::OnCut() {
  if (!editor_manager_) {
    return;
  }
  auto* current_editor = ResolveEditorForEditCommand(editor_manager_);
  if (!current_editor) {
    return;
  }
  auto status = current_editor->Cut();
  if (status.ok()) {
    return;
  }
  if (absl::IsUnimplemented(status)) {
    // Editors that have not implemented Cut should override CanCut();
    // until then report it plainly instead of as a failure.
    toast_manager_.Show("Cut is not available in this editor", ToastType::kInfo,
                        2.0f);
    return;
  }
  toast_manager_.Show(absl::StrFormat("Cut failed: %s", status.message()),
                      ToastType::kError);
}

void MenuOrchestrator::OnCopy() {
  if (!editor_manager_) {
    return;
  }
  auto* current_editor = ResolveEditorForEditCommand(editor_manager_);
  if (!current_editor) {
    return;
  }
  auto status = current_editor->Copy();
  if (status.ok()) {
    return;
  }
  if (absl::IsUnimplemented(status)) {
    // Editors that have not implemented Copy should override CanCopy();
    // until then report it plainly instead of as a failure.
    toast_manager_.Show("Copy is not available in this editor",
                        ToastType::kInfo, 2.0f);
    return;
  }
  toast_manager_.Show(absl::StrFormat("Copy failed: %s", status.message()),
                      ToastType::kError);
}

void MenuOrchestrator::OnPaste() {
  if (!editor_manager_) {
    return;
  }
  auto* current_editor = ResolveEditorForEditCommand(editor_manager_);
  if (!current_editor) {
    return;
  }
  auto status = current_editor->Paste();
  if (status.ok()) {
    return;
  }
  if (absl::IsUnimplemented(status)) {
    // Editors that have not implemented Paste should override CanPaste();
    // until then report it plainly instead of as a failure.
    toast_manager_.Show("Paste is not available in this editor",
                        ToastType::kInfo, 2.0f);
    return;
  }
  toast_manager_.Show(absl::StrFormat("Paste failed: %s", status.message()),
                      ToastType::kError);
}

void MenuOrchestrator::OnFind() {
  if (!editor_manager_) {
    return;
  }
  auto* current_editor = ResolveEditorForEditCommand(editor_manager_);
  if (!current_editor) {
    return;
  }
  auto status = current_editor->Find();
  if (status.ok()) {
    return;
  }
  if (absl::IsUnimplemented(status)) {
    // Editors that have not implemented Find should override CanFind();
    // until then report it plainly instead of as a failure.
    toast_manager_.Show("Find is not available in this editor",
                        ToastType::kInfo, 2.0f);
    return;
  }
  toast_manager_.Show(absl::StrFormat("Find failed: %s", status.message()),
                      ToastType::kError);
}

// Editor-specific menu actions
void MenuOrchestrator::OnSwitchToEditor(EditorType editor_type) {
  // Delegate to EditorManager which manages editor switching
  if (editor_manager_) {
    editor_manager_->SwitchToEditor(editor_type);
  }
}

void MenuOrchestrator::OnShowEditorSelection() {
  // Delegate to UICoordinator for editor selection dialog display
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->ShowEditorSelection();
    }
  }
}

void MenuOrchestrator::OnShowDisplaySettings() {
  popup_manager_.Show(PopupID::kDisplaySettings);
}

namespace {
// Runs the callback registered for `action` so menu items and keyboard
// shortcuts share one implementation (e.g. the ui.font_scale_* actions).
bool RunShortcutAction(const ShortcutManager* manager,
                       const std::string& action) {
  if (manager == nullptr) {
    return false;
  }
  const Shortcut* shortcut = manager->FindShortcut(action);
  if (shortcut == nullptr || !shortcut->callback) {
    return false;
  }
  shortcut->callback();
  return true;
}

void SyncThemeSizingAfterScaleChange() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return;
  }
  auto& theme_mgr = gui::ThemeManager::Get();
  if (theme_mgr.GetCurrentTheme().name == "Classic YAZE") {
    theme_mgr.ApplyClassicYazeTheme(theme_mgr.GetCurrentTheme().density_preset);
  } else {
    theme_mgr.GetCurrentTheme().ApplyDensitySizingToImGui();
  }
}
}  // namespace

void MenuOrchestrator::OnZoomIn() {
  if (!RunShortcutAction(shortcut_manager_, "ui.font_scale_increase")) {
    if (!editor_manager_) {
      return;
    }
    const float current =
        editor_manager_->user_settings().prefs().font_global_scale;
    editor_manager_->SetFontGlobalScale(gui::StepFontScalePreset(current, 1));
  }
  SyncThemeSizingAfterScaleChange();
}

void MenuOrchestrator::OnZoomOut() {
  if (!RunShortcutAction(shortcut_manager_, "ui.font_scale_decrease")) {
    if (!editor_manager_) {
      return;
    }
    const float current =
        editor_manager_->user_settings().prefs().font_global_scale;
    editor_manager_->SetFontGlobalScale(gui::StepFontScalePreset(current, -1));
  }
  SyncThemeSizingAfterScaleChange();
}

void MenuOrchestrator::OnZoomReset() {
  if (!RunShortcutAction(shortcut_manager_, "ui.font_scale_reset")) {
    if (!editor_manager_) {
      return;
    }
    editor_manager_->SetFontGlobalScale(1.0f);
  }
  SyncThemeSizingAfterScaleChange();
}

void MenuOrchestrator::OnToggleFullscreen() {
  if (!SetMainWindowFullscreen(!IsMainWindowFullscreen())) {
    toast_manager_.Show("Fullscreen is not available for this window",
                        ToastType::kWarning);
  }
}

void MenuOrchestrator::OnShowHexEditor() {
  // Show hex editor window via WorkspaceWindowManager
  if (editor_manager_) {
    editor_manager_->window_manager().OpenWindow(
        editor_manager_->GetCurrentSessionId(), "memory.hex_editor");
  }
}

void MenuOrchestrator::OnShowPanelBrowser() {
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->SetWindowBrowserVisible(true);
    }
  }
}

void MenuOrchestrator::OnShowPanelFinder() {
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->ShowPanelFinder();
    }
  }
}

void MenuOrchestrator::OnShowWelcomeScreen() {
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->SetWelcomeScreenVisible(true);
    }
  }
}

#ifdef YAZE_BUILD_AGENT_UI
void MenuOrchestrator::OnShowAIAgent() {
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->SetAIAgentVisible(true);
    }
  }
}

void MenuOrchestrator::OnShowProposalDrawer() {
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->SetProposalDrawerVisible(true);
    }
  }
}
#endif

// Session management menu actions
void MenuOrchestrator::OnCreateNewSession() {
  session_coordinator_.CreateNewSession();
}

void MenuOrchestrator::OnDuplicateCurrentSession() {
  session_coordinator_.DuplicateCurrentSession();
}

void MenuOrchestrator::OnCloseCurrentSession() {
  if (editor_manager_) {
    editor_manager_->CloseCurrentSession();
  } else {
    session_coordinator_.CloseCurrentSession();
  }
}

void MenuOrchestrator::OnShowSessionSwitcher() {
  // Delegate to UICoordinator for session switcher UI
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->ShowSessionSwitcher();
    }
  }
}

void MenuOrchestrator::OnShowSessionManager() {
  popup_manager_.Show(PopupID::kSessionManager);
}

// Window management menu actions
void MenuOrchestrator::OnShowAllWindows() {
  // Delegate to EditorManager
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->ShowAllWindows();
    }
  }
}

void MenuOrchestrator::OnHideAllWindows() {
  // Delegate to EditorManager
  if (editor_manager_) {
    editor_manager_->HideAllWindows();
  }
}

void MenuOrchestrator::OnResetWorkspaceLayout() {
  // Queue as deferred action to avoid modifying ImGui state during menu rendering
  if (editor_manager_) {
    editor_manager_->QueueDeferredAction([this]() {
      editor_manager_->ResetWorkspaceLayout();
      toast_manager_.Show("Layout reset to default", ToastType::kInfo);
    });
  }
}

void MenuOrchestrator::OnSaveWorkspaceLayout() {
  // Delegate to EditorManager
  if (editor_manager_) {
    editor_manager_->SaveWorkspaceLayout();
  }
}

void MenuOrchestrator::OnLoadWorkspaceLayout() {
  // Delegate to EditorManager
  if (editor_manager_) {
    editor_manager_->LoadWorkspaceLayout();
  }
}

void MenuOrchestrator::OnShowLayoutPresets() {
  popup_manager_.Show(PopupID::kLayoutPresets);
}

void MenuOrchestrator::OnShowLayoutDesigner() {
  WorkspaceWindowManager* manager = window_manager_;
  if (manager == nullptr && editor_manager_ != nullptr) {
    manager = &editor_manager_->window_manager();
  }
  if (manager == nullptr) {
    toast_manager_.Show("Layout Designer unavailable: no window manager",
                        ToastType::kError);
    return;
  }

  const size_t session_id = session_coordinator_.GetActiveSessionId();
  if (manager->GetActiveCategory().empty() ||
      manager->GetActiveCategory() ==
          WorkspaceWindowManager::kDashboardCategory) {
    manager->SetActiveCategory("Settings");
  }

  const bool already_open =
      manager->IsWindowOpen(session_id, kLayoutDesignerWindowId);
  if (!already_open &&
      !manager->OpenWindow(session_id, kLayoutDesignerWindowId)) {
    toast_manager_.Show(
        "Layout Designer is not registered in the active session",
        ToastType::kError);
    return;
  }

  // Cross-editor Settings-category panels are only drawn from another editor
  // when pinned. Opening the designer from the menubar should make it visible
  // immediately instead of merely flipping an off-category visibility flag.
  manager->SetWindowPinned(session_id, kLayoutDesignerWindowId, true);
}

void MenuOrchestrator::OnLoadDeveloperLayout() {
  if (editor_manager_) {
    editor_manager_->ApplyLayoutPreset("Developer");
  }
}

void MenuOrchestrator::OnLoadDesignerLayout() {
  if (editor_manager_) {
    editor_manager_->ApplyLayoutPreset("Designer");
  }
}

void MenuOrchestrator::OnLoadModderLayout() {
  if (editor_manager_) {
    editor_manager_->ApplyLayoutPreset("Modder");
  }
}

// Tool menu actions
void MenuOrchestrator::OnShowGlobalSearch() {
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->ShowGlobalSearch();
    }
  }
}

void MenuOrchestrator::OnShowCommandPalette() {
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->ShowCommandPalette();
    }
  }
}

void MenuOrchestrator::OnShowPerformanceDashboard() {
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->SetPerformanceDashboardVisible(true);
    }
  }
}

void MenuOrchestrator::OnShowImGuiDemo() {
  if (editor_manager_) {
    editor_manager_->ShowImGuiDemo();
  }
}

void MenuOrchestrator::OnShowImGuiMetrics() {
  if (editor_manager_) {
    editor_manager_->ShowImGuiMetrics();
  }
}

void MenuOrchestrator::OnShowMemoryEditor() {
  if (editor_manager_) {
    editor_manager_->window_manager().OpenWindow(
        editor_manager_->GetCurrentSessionId(), "memory.hex_editor");
  }
}

void MenuOrchestrator::OnShowResourceLabelManager() {
  if (editor_manager_) {
    if (auto* ui = editor_manager_->ui_coordinator()) {
      ui->SetResourceLabelManagerVisible(true);
    }
  }
}

#if defined(YAZE_ENABLE_TESTING) || \
    (defined(IMGUI_ENABLE_TEST_ENGINE) && IMGUI_ENABLE_TEST_ENGINE)
void MenuOrchestrator::OnShowTestDashboard() {
  if (editor_manager_) {
    editor_manager_->ShowTestDashboard();
  }
}

#endif

// Help menu actions
void MenuOrchestrator::OnShowAbout() {
  popup_manager_.Show(PopupID::kAbout);
}

void MenuOrchestrator::OnShowGettingStarted() {
  popup_manager_.Show(PopupID::kGettingStarted);
}

void MenuOrchestrator::OnShowComingFromZScream() {
  popup_manager_.Show(PopupID::kComingFromZScream);
}

void MenuOrchestrator::OnShowBuildInstructions() {
  popup_manager_.Show(PopupID::kBuildInstructions);
}

void MenuOrchestrator::OnShowCLIUsage() {
  popup_manager_.Show(PopupID::kCLIUsage);
}

void MenuOrchestrator::OnShowTroubleshooting() {
  popup_manager_.Show(PopupID::kTroubleshooting);
}

void MenuOrchestrator::OnShowContributing() {
  popup_manager_.Show(PopupID::kContributing);
}

void MenuOrchestrator::OnShowWhatsNew() {
  popup_manager_.Show(PopupID::kWhatsNew);
}

void MenuOrchestrator::OnShowSupportedFeatures() {
  popup_manager_.Show(PopupID::kSupportedFeatures);
}

// Additional File menu actions
void MenuOrchestrator::OnShowRomInfo() {
  popup_manager_.Show(PopupID::kRomInfo);
}

void MenuOrchestrator::OnCreateBackup() {
  if (editor_manager_) {
    auto status = rom_manager_.CreateBackup(editor_manager_->GetCurrentRom());
    if (status.ok()) {
      toast_manager_.Show("Backup created successfully", ToastType::kSuccess);
    } else {
      toast_manager_.Show(
          absl::StrFormat("Backup failed: %s", status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnValidateRom() {
  if (editor_manager_) {
    auto status = rom_manager_.ValidateRom(editor_manager_->GetCurrentRom());
    if (status.ok()) {
      toast_manager_.Show("ROM validation passed", ToastType::kSuccess);
    } else {
      toast_manager_.Show(
          absl::StrFormat("ROM validation failed: %s", status.message()),
          ToastType::kError);
    }
  }
}

void MenuOrchestrator::OnShowSettings() {
  // Activate settings editor
  if (editor_manager_) {
    editor_manager_->SwitchToEditor(EditorType::kSettings);
  }
}

void MenuOrchestrator::OnQuit() {
  if (editor_manager_) {
    editor_manager_->Quit();
  }
}

// Menu item validation helpers
bool MenuOrchestrator::CanSaveRom() const {
  auto* rom = editor_manager_ ? editor_manager_->GetCurrentRom() : nullptr;
  return rom ? rom_manager_.IsRomLoaded(rom) : false;
}

bool MenuOrchestrator::CanSaveProject() const {
  // A closed or pending session may leave a descriptor without owning it.
  return HasProjectFile() &&
         editor_manager_->IsCurrentProjectContextOwnedBySession(
             editor_manager_->GetCurrentSessionId());
}

bool MenuOrchestrator::HasActiveRom() const {
  auto* rom = editor_manager_ ? editor_manager_->GetCurrentRom() : nullptr;
  return rom ? rom_manager_.IsRomLoaded(rom) : false;
}

bool MenuOrchestrator::HasActiveProject() const {
  if (editor_manager_) {
    const auto* project = editor_manager_->GetCurrentProject();
    return project && project->project_opened() &&
           editor_manager_->IsCurrentProjectContextOwnedBySession(
               editor_manager_->GetCurrentSessionId());
  }
  return project_manager_.HasActiveProject();
}

bool MenuOrchestrator::HasProjectFile() const {
  // Check if EditorManager has a project with a valid filepath (regardless of
  // whether the current session owns the active project context).
  const auto* project =
      editor_manager_ ? editor_manager_->GetCurrentProject() : nullptr;
  return project && !project->filepath.empty();
}

bool MenuOrchestrator::HasCurrentEditor() const {
  return editor_manager_ && editor_manager_->GetCurrentEditor() != nullptr;
}

bool MenuOrchestrator::HasMultipleSessions() const {
  return session_coordinator_.HasMultipleSessions();
}

bool MenuOrchestrator::CurrentEditorCanUndo() const {
  const Editor* editor = ResolveEditorForEditCommand(editor_manager_);
  return editor != nullptr && editor->CanUndo();
}

bool MenuOrchestrator::CurrentEditorCanRedo() const {
  const Editor* editor = ResolveEditorForEditCommand(editor_manager_);
  return editor != nullptr && editor->CanRedo();
}

bool MenuOrchestrator::CurrentEditorCanCut() const {
  const Editor* editor = ResolveEditorForEditCommand(editor_manager_);
  return editor != nullptr && editor->CanCut();
}

bool MenuOrchestrator::CurrentEditorCanCopy() const {
  const Editor* editor = ResolveEditorForEditCommand(editor_manager_);
  return editor != nullptr && editor->CanCopy();
}

bool MenuOrchestrator::CurrentEditorCanPaste() const {
  const Editor* editor = ResolveEditorForEditCommand(editor_manager_);
  return editor != nullptr && editor->CanPaste();
}

bool MenuOrchestrator::CurrentEditorCanFind() const {
  const Editor* editor = ResolveEditorForEditCommand(editor_manager_);
  return editor != nullptr && editor->CanFind();
}

// Menu item text generation
std::string MenuOrchestrator::GetRomFilename() const {
  auto* rom = editor_manager_ ? editor_manager_->GetCurrentRom() : nullptr;
  return rom ? rom_manager_.GetRomFilename(rom) : "";
}

std::string MenuOrchestrator::GetProjectName() const {
  return project_manager_.GetProjectName();
}

std::string MenuOrchestrator::GetCurrentEditorName() const {
  Editor* current_editor =
      editor_manager_ ? editor_manager_->GetCurrentEditor() : nullptr;
  if (!current_editor) {
    return "Unknown Editor";
  }
  return EditorRegistry::GetEditorName(current_editor->type());
}

// Shortcut labels: read from the live ShortcutManager bindings.
std::string MenuOrchestrator::GetShortcutForAction(
    const std::string& action) const {
  return ShortcutLabelForAction(shortcut_manager_, action);
}

std::string MenuOrchestrator::GetShortcutForPanel(
    const std::string& card_id, const std::string& fallback_hint) const {
  return ShortcutLabelForPanel(shortcut_manager_, card_id, fallback_hint);
}

// ============================================================================
// Debug Menu Actions
// ============================================================================

void MenuOrchestrator::OnCheckRomVersion() {
  if (!editor_manager_)
    return;
  auto* rom = editor_manager_->GetCurrentRom();
  if (!rom || !rom->is_loaded())
    return;

  // Check ZSCustomOverworld version
  uint8_t version = (*rom)[zelda3::OverworldCustomASMHasBeenApplied];
  std::string version_str =
      (version == 0xFF) ? "Vanilla" : absl::StrFormat("v%d", version);

  toast_manager_.Show(
      absl::StrFormat("ROM: %s | ZSCustomOverworld: %s", rom->title().c_str(),
                      version_str.c_str()),
      ToastType::kInfo, 5.0f);
}

void MenuOrchestrator::OnOpenOverworldForUpgrade() {
  // The ZSCustomOverworld upgrade itself lives in the Overworld editor
  // toolbar ("Upgrade"); route there instead of pretending to upgrade here.
  if (!editor_manager_ || !HasActiveRom())
    return;
  editor_manager_->SwitchToEditor(EditorType::kOverworld);
  toast_manager_.Show(
      "Use the Upgrade button in the Overworld toolbar to apply "
      "ZSCustomOverworld",
      ToastType::kInfo, 4.0f);
}

void MenuOrchestrator::OnToggleCustomLoading() {
  auto& flags = core::FeatureFlags::get();
  flags.overworld.kLoadCustomOverworld = !flags.overworld.kLoadCustomOverworld;

  toast_manager_.Show(
      absl::StrFormat(
          "Custom Overworld Loading: %s",
          flags.overworld.kLoadCustomOverworld ? "Enabled" : "Disabled"),
      ToastType::kInfo);
}

void MenuOrchestrator::OnToggleAsarPatch() {
  if (!editor_manager_)
    return;
  auto* rom = editor_manager_->GetCurrentRom();
  if (!rom || !rom->is_loaded())
    return;

  auto& flags = core::FeatureFlags::get();
  flags.overworld.kApplyZSCustomOverworldASM =
      !flags.overworld.kApplyZSCustomOverworldASM;

  toast_manager_.Show(
      absl::StrFormat(
          "ZSCustomOverworld ASM Application: %s",
          flags.overworld.kApplyZSCustomOverworldASM ? "Enabled" : "Disabled"),
      ToastType::kInfo);
}

void MenuOrchestrator::OnShowAssemblyEditor() {
  if (editor_manager_) {
    editor_manager_->SwitchToEditor(EditorType::kAssembly);
  }
}

void MenuOrchestrator::OnExportBpsPatch() {
  if (!editor_manager_)
    return;
  auto* rom = editor_manager_->GetCurrentRom();
  if (!rom || !rom->is_loaded())
    return;

  // Ask user to select the original/clean ROM to diff against
  auto options = util::MakeRomFileDialogOptions();
  std::string original_path =
      util::FileDialogWrapper::ShowOpenFileDialog(options);
  if (original_path.empty()) {
    return;  // User cancelled
  }

  // Load the original ROM
  Rom original_rom;
  auto load_status = original_rom.LoadFromFile(original_path);
  if (!load_status.ok()) {
    toast_manager_.Show(absl::StrFormat("Failed to load original ROM: %s",
                                        load_status.message()),
                        ToastType::kError);
    return;
  }

  // Generate BPS patch
  std::vector<uint8_t> patch_data;
  auto create_status =
      util::CreateBpsPatch(original_rom.vector(), rom->vector(), patch_data);
  if (!create_status.ok()) {
    toast_manager_.Show(absl::StrFormat("Failed to create BPS patch: %s",
                                        create_status.message()),
                        ToastType::kError);
    return;
  }

  // Ask user where to save the patch
  std::string default_name = rom->short_name() + ".bps";
  std::string save_path =
      util::FileDialogWrapper::ShowSaveFileDialog(default_name, "bps");
  if (save_path.empty()) {
    return;  // User cancelled
  }

  // Ensure .bps extension
  if (save_path.size() < 4 ||
      save_path.substr(save_path.size() - 4) != ".bps") {
    save_path += ".bps";
  }

  // Write the patch file
  std::ofstream file(save_path, std::ios::binary);
  if (!file.is_open()) {
    toast_manager_.Show(
        absl::StrFormat("Failed to open file for writing: %s", save_path),
        ToastType::kError);
    return;
  }

  file.write(reinterpret_cast<const char*>(patch_data.data()),
             patch_data.size());
  file.close();

  if (file.fail()) {
    toast_manager_.Show(
        absl::StrFormat("Failed to write patch file: %s", save_path),
        ToastType::kError);
    return;
  }

  toast_manager_.Show(absl::StrFormat("BPS patch exported: %s (%zu bytes)",
                                      save_path, patch_data.size()),
                      ToastType::kSuccess);
}

void MenuOrchestrator::OnApplyBpsPatch() {
  if (!editor_manager_)
    return;
  auto* rom = editor_manager_->GetCurrentRom();
  if (!rom || !rom->is_loaded())
    return;
  // Patched bytes have no saved project identity to re-admit.
  if (rom->experimental_page_tile16()) {
    toast_manager_.Show(
        "BPS patching is unavailable for native page Tile16 project sessions",
        ToastType::kError);
    return;
  }

  // Ask user to select a .bps file
  util::FileDialogOptions options;
  options.filters.push_back({"BPS Patch", "bps"});
  std::string patch_path = util::FileDialogWrapper::ShowOpenFileDialog(options);
  if (patch_path.empty()) {
    return;  // User cancelled
  }

  // Read the patch file
  std::ifstream file(patch_path, std::ios::binary);
  if (!file.is_open()) {
    toast_manager_.Show(
        absl::StrFormat("Failed to open patch file: %s", patch_path),
        ToastType::kError);
    return;
  }

  std::vector<uint8_t> patch_data((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
  file.close();

  if (patch_data.empty()) {
    toast_manager_.Show("Patch file is empty", ToastType::kError);
    return;
  }

  // Apply the patch
  std::vector<uint8_t> patched_rom;
  auto apply_status =
      util::ApplyBpsPatch(rom->vector(), patch_data, patched_rom);
  if (!apply_status.ok()) {
    toast_manager_.Show(absl::StrFormat("Failed to apply BPS patch: %s",
                                        apply_status.message()),
                        ToastType::kError);
    return;
  }

  // Load the patched data into the active session and refresh dependent editors.
  const std::string target_filename = rom->filename();
  Rom replacement_rom;
  auto load_status = replacement_rom.LoadFromData(patched_rom);
  if (!load_status.ok()) {
    toast_manager_.Show(absl::StrFormat("Failed to load patched ROM data: %s",
                                        load_status.message()),
                        ToastType::kError);
    return;
  }

  auto replace_status = editor_manager_->ApplyPatchedRomToActiveSession(
      std::move(replacement_rom), target_filename);
  if (!replace_status.ok()) {
    toast_manager_.Show(absl::StrFormat("Failed to refresh patched ROM: %s",
                                        replace_status.message()),
                        ToastType::kError);
    return;
  }

  if (auto* refreshed = editor_manager_->GetCurrentRom()) {
    refreshed->set_dirty(true);
  }
  toast_manager_.Show("BPS patch applied and refreshed successfully",
                      ToastType::kSuccess);
}

}  // namespace editor
}  // namespace yaze
