#include "app/editor/editor_manager.h"
#include "app/editor/system/session/pending_rom_model_changes.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <pwd.h>
#include <unistd.h>
#endif

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/layout/layout_coordinator.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/message/message_editor.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/shell/feedback/popup_manager.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "core/features.h"
#include "core/project_workspace.h"
#include "core/rom_settings.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/custom_object_authoring.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"

#ifdef YAZE_ENABLE_TESTING
#include "app/testing/test_manager.h"
#endif

namespace yaze::editor {
namespace {

constexpr auto kViewPrefsSaveDebounce = std::chrono::milliseconds(500);

struct EditorManagerIdentity {
  const void* manager = nullptr;
  const void* session_coordinator = nullptr;
  const void* popup_manager = nullptr;
  const void* right_drawer_manager = nullptr;
  const void* window_host = nullptr;

  bool operator==(const EditorManagerIdentity&) const = default;
};

struct SessionViewPrefsState {
  const OverworldEditor* applied_overworld = nullptr;
  const DungeonEditorV2* applied_dungeon = nullptr;
  const GraphicsEditor* applied_graphics = nullptr;
  bool suppress_overworld_apply = false;
  bool suppress_dungeon_apply = false;
  std::set<const DungeonCanvasViewer*> seeded_dungeon_viewers;
  std::optional<float> observed_overworld_zoom;
  std::optional<float> observed_dungeon_zoom;
  bool observed_dungeon_manual_zoom = false;
  std::optional<float> observed_pixel_editor_zoom;
  std::optional<float> observed_scratch_list_width;
};

struct ViewPrefsRuntime {
  EditorManagerIdentity identity;
  std::filesystem::path resolved_path;
  bool enabled = false;
  bool loaded = false;
  bool dirty = false;
  std::chrono::steady_clock::time_point dirty_timestamp{};
  ViewPreferences prefs;
  std::map<size_t, SessionViewPrefsState> sessions;
  // Deferred one-shot session-restore panel state (applied as windows/editors
  // become active and preserved until consumed).
  std::map<std::string, float> pending_panel_scroll_y;
  std::map<std::string, std::string> pending_panel_filters;
};

constexpr const char* kOverworldTile16UsageFilterKey = "overworld.tile16_usage";

std::string RightDrawerTabId(RightDrawerManager::DrawerType type) {
  switch (type) {
    case RightDrawerManager::DrawerType::kAgentChat:
      return "agent_chat";
    case RightDrawerManager::DrawerType::kProposals:
      return "proposals";
    case RightDrawerManager::DrawerType::kSettings:
      return "settings";
    case RightDrawerManager::DrawerType::kHelp:
      return "help";
    case RightDrawerManager::DrawerType::kNotifications:
      return "notifications";
    case RightDrawerManager::DrawerType::kProperties:
      return "properties";
    case RightDrawerManager::DrawerType::kProject:
      return "project";
    case RightDrawerManager::DrawerType::kToolOutput:
      return "tool_output";
    case RightDrawerManager::DrawerType::kNone:
    default:
      return "";
  }
}

std::optional<RightDrawerManager::DrawerType> ParseRightDrawerTabId(
    const std::string& raw) {
  const std::string lower = absl::AsciiStrToLower(raw);
  if (lower.empty() || lower == "none") {
    return RightDrawerManager::DrawerType::kNone;
  }
  if (lower == "agent_chat" || lower == "ai agent" || lower == "agent") {
    return RightDrawerManager::DrawerType::kAgentChat;
  }
  if (lower == "proposals") {
    return RightDrawerManager::DrawerType::kProposals;
  }
  if (lower == "settings") {
    return RightDrawerManager::DrawerType::kSettings;
  }
  if (lower == "help") {
    return RightDrawerManager::DrawerType::kHelp;
  }
  if (lower == "notifications") {
    return RightDrawerManager::DrawerType::kNotifications;
  }
  if (lower == "properties") {
    return RightDrawerManager::DrawerType::kProperties;
  }
  if (lower == "project") {
    return RightDrawerManager::DrawerType::kProject;
  }
  if (lower == "tool_output" || lower == "tool output") {
    return RightDrawerManager::DrawerType::kToolOutput;
  }
  return std::nullopt;
}

std::string Tile16UsageFilterToString(Tile16UsageFilter filter) {
  switch (filter) {
    case Tile16UsageFilter::kAll:
      return "all";
    case Tile16UsageFilter::kCurrentMap:
      return "current_map";
    case Tile16UsageFilter::kCurrentArea:
      return "current_area";
    case Tile16UsageFilter::kCurrentWorld:
      return "current_world";
    case Tile16UsageFilter::kUsed:
      return "used";
    case Tile16UsageFilter::kUnused:
      return "unused";
    case Tile16UsageFilter::kUnusedInMap:
      return "unused_in_map";
    case Tile16UsageFilter::kUnusedInArea:
      return "unused_in_area";
    case Tile16UsageFilter::kSingleUse:
      return "single_use";
    case Tile16UsageFilter::kExpandedOnly:
      return "expanded_only";
  }
  return "all";
}

std::optional<Tile16UsageFilter> ParseTile16UsageFilter(
    const std::string& raw) {
  const std::string lower = absl::AsciiStrToLower(raw);
  if (lower == "all")
    return Tile16UsageFilter::kAll;
  if (lower == "current_map")
    return Tile16UsageFilter::kCurrentMap;
  if (lower == "current_area")
    return Tile16UsageFilter::kCurrentArea;
  if (lower == "current_world")
    return Tile16UsageFilter::kCurrentWorld;
  if (lower == "used")
    return Tile16UsageFilter::kUsed;
  if (lower == "unused")
    return Tile16UsageFilter::kUnused;
  if (lower == "unused_in_map")
    return Tile16UsageFilter::kUnusedInMap;
  if (lower == "unused_in_area")
    return Tile16UsageFilter::kUnusedInArea;
  if (lower == "single_use")
    return Tile16UsageFilter::kSingleUse;
  if (lower == "expanded_only")
    return Tile16UsageFilter::kExpandedOnly;
  return std::nullopt;
}

ImGuiWindow* FindPanelImGuiWindow(const WorkspaceWindowManager& window_manager,
                                  size_t session_id,
                                  const std::string& panel_id) {
  if (ImGui::GetCurrentContext() == nullptr || panel_id.empty()) {
    return nullptr;
  }
  const std::string workspace_name =
      window_manager.GetWorkspaceWindowName(session_id, panel_id);
  if (!workspace_name.empty()) {
    if (ImGuiWindow* win = ImGui::FindWindowByName(workspace_name.c_str())) {
      return win;
    }
  }
  return ImGui::FindWindowByName(panel_id.c_str());
}

void ApplyPendingPanelScrolls(EditorManager& manager, ViewPrefsRuntime& rt,
                              size_t session_id) {
  if (rt.pending_panel_scroll_y.empty() ||
      ImGui::GetCurrentContext() == nullptr) {
    return;
  }
  for (auto it = rt.pending_panel_scroll_y.begin();
       it != rt.pending_panel_scroll_y.end();) {
    if (!SessionRestoreState::IsValidScrollOffset(it->second)) {
      it = rt.pending_panel_scroll_y.erase(it);
      continue;
    }
    ImGuiWindow* win =
        FindPanelImGuiWindow(manager.window_manager(), session_id, it->first);
    const bool ready =
        win != nullptr &&
        ((it->second > 0.0f) ? (win->ScrollMax.y > 0.0f)
                             : (win->WasActive || win->ScrollMax.y > 0.0f));
    if (ready) {
      ImGui::SetScrollY(win, it->second);
      it = rt.pending_panel_scroll_y.erase(it);
    } else {
      ++it;
    }
  }
}

void ApplyPendingPanelFilters(ViewPrefsRuntime& rt, RomSession* session) {
  if (rt.pending_panel_filters.empty() || !session) {
    return;
  }
  auto it = rt.pending_panel_filters.find(kOverworldTile16UsageFilterKey);
  if (it == rt.pending_panel_filters.end()) {
    return;
  }
  const size_t ow_idx = EditorTypeIndex(EditorType::kOverworld);
  if (ow_idx >= session->editor_assets_loaded.size() ||
      !session->editor_assets_loaded[ow_idx]) {
    return;
  }
  if (auto* ow = static_cast<OverworldEditor*>(
          session->editors.GetExistingEditor(EditorType::kOverworld))) {
    if (const auto parsed = ParseTile16UsageFilter(it->second);
        parsed.has_value()) {
      ow->SetTile16UsageFilter(*parsed);
    }
    rt.pending_panel_filters.erase(it);
  }
}

std::map<const EditorManager*, ViewPrefsRuntime>& GetViewPrefsRuntimeMap() {
  static auto* map = new std::map<const EditorManager*, ViewPrefsRuntime>();
  return *map;
}

EditorManagerIdentity MakeIdentity(EditorManager* manager) {
  return EditorManagerIdentity{
      .manager = manager,
      .session_coordinator = manager ? manager->session_coordinator() : nullptr,
      .popup_manager = manager ? manager->popup_manager() : nullptr,
      .right_drawer_manager =
          manager ? manager->right_drawer_manager() : nullptr,
      .window_host = manager ? manager->window_host() : nullptr,
  };
}

bool ShouldSkipViewPrefsForTestRunner() {
  if (const char* env = std::getenv("YAZE_VIEW_PREFS_PATH");
      env != nullptr && *env != '\0') {
    return false;
  }
  const char* docs_env = std::getenv("YAZE_USER_DOCUMENTS_DIR");
  if (docs_env == nullptr || *docs_env == '\0') {
    return false;
  }
#ifndef _WIN32
  if (const struct passwd* pw = getpwuid(getuid());
      pw != nullptr && pw->pw_dir != nullptr) {
    const char* home = std::getenv("HOME");
    if (home == nullptr || *home == '\0' ||
        std::filesystem::path(home).lexically_normal() ==
            std::filesystem::path(pw->pw_dir).lexically_normal()) {
      return true;
    }
  }
  return false;
#else
  return true;
#endif
}

ViewPrefsRuntime& EnsureViewPrefsLoaded(EditorManager* manager) {
  auto& runtime_map = GetViewPrefsRuntimeMap();
  auto& rt = runtime_map[manager];
  const EditorManagerIdentity cur_id = MakeIdentity(manager);
  if (rt.identity != cur_id) {
    rt = ViewPrefsRuntime{};
    rt.identity = cur_id;
  }
  if (ShouldSkipViewPrefsForTestRunner()) {
    rt.enabled = false;
    rt.loaded = true;
    return rt;
  }
  const std::filesystem::path path = ViewPreferences::DefaultPath();
  if (path.empty()) {
    rt.enabled = false;
    rt.loaded = true;
    return rt;
  }
  if (!rt.loaded || rt.resolved_path != path) {
    rt.resolved_path = path;
    rt.enabled = true;
    rt.loaded = true;
    rt.dirty = false;
    rt.prefs = ViewPreferences{};
    if (ViewPreferences::Exists(path)) {
      auto loaded = ViewPreferences::Load(path);
      if (loaded.ok()) {
        rt.prefs = *loaded;
      } else {
        LOG_WARN("EditorManager", "Ignoring invalid view prefs file %s: %s",
                 path.string().c_str(),
                 std::string(loaded.status().message()).c_str());
      }
    }
  }
  return rt;
}

void MarkViewPrefsDirty(ViewPrefsRuntime& rt) {
  if (!rt.enabled) {
    return;
  }
  rt.dirty = true;
  rt.dirty_timestamp = std::chrono::steady_clock::now();
}

void SaveViewPrefsIfDirty(ViewPrefsRuntime& rt, bool force_flush) {
  if (!rt.enabled || !rt.dirty || rt.resolved_path.empty()) {
    return;
  }
  if (!force_flush) {
    const auto now = std::chrono::steady_clock::now();
    if (now - rt.dirty_timestamp < kViewPrefsSaveDebounce) {
      return;
    }
  }
  const absl::Status status = rt.prefs.Save(rt.resolved_path);
  if (!status.ok()) {
    LOG_WARN("EditorManager", "Failed to save view preferences %s: %s",
             rt.resolved_path.string().c_str(),
             std::string(status.message()).c_str());
  }
  rt.dirty = false;
}

bool ShouldRememberCanvasZoom(const EditorManager& manager) {
  return manager.user_settings().prefs().remember_canvas_zoom;
}

void ApplyViewPrefsToOverworld(const EditorManager& manager,
                               ViewPrefsRuntime& rt,
                               SessionViewPrefsState& sstate,
                               RomSession* session) {
  if (!session) {
    return;
  }
  const size_t ow_idx = EditorTypeIndex(EditorType::kOverworld);
  if (ow_idx >= session->editor_assets_loaded.size() ||
      !session->editor_assets_loaded[ow_idx]) {
    return;
  }
  auto* ow = static_cast<OverworldEditor*>(
      session->editors.GetExistingEditor(EditorType::kOverworld));
  if (!ow || sstate.applied_overworld == ow) {
    return;
  }
  sstate.applied_overworld = ow;
  if (ShouldRememberCanvasZoom(manager) && !sstate.suppress_overworld_apply &&
      rt.prefs.overworld_zoom.has_value()) {
    const float zoom =
        ViewPreferences::ClampOverworldZoom(*rt.prefs.overworld_zoom);
    ow->ow_map_canvas().set_global_scale(zoom);
    if (ow->IsSplitView()) {
      ow->split_pane_canvas(OverworldSplitPane::kLeft).set_global_scale(zoom);
      ow->split_pane_canvas(OverworldSplitPane::kRight).set_global_scale(zoom);
    }
  }
  const float current = ow->ActiveOverworldCanvas().global_scale();
  if (std::isfinite(current) && current > 0.0f) {
    sstate.observed_overworld_zoom =
        ViewPreferences::ClampOverworldZoom(current);
  }
}

void ApplyViewPrefsToDungeon(EditorManager& manager, ViewPrefsRuntime& rt,
                             SessionViewPrefsState& sstate, RomSession* session,
                             bool explicit_editor_load) {
  if (!session || !session->rom.is_loaded()) {
    return;
  }
  const size_t dungeon_idx = EditorTypeIndex(EditorType::kDungeon);
  if (dungeon_idx >= session->editor_assets_loaded.size() ||
      !session->editor_assets_loaded[dungeon_idx]) {
    return;
  }
  auto* dungeon = static_cast<DungeonEditorV2*>(
      session->editors.GetExistingEditor(EditorType::kDungeon));
  if (!dungeon || !dungeon->IsRomLoaded()) {
    return;
  }
  const bool is_active =
      (manager.GetCurrentEditor() == dungeon) ||
      (manager.window_manager().GetActiveCategory() == "Dungeon") ||
      manager.window_manager().IsWindowOpen(session->session_id(),
                                            "dungeon.workbench") ||
      !dungeon->active_rooms().empty();
  if (!explicit_editor_load && !is_active) {
    return;
  }

  const bool remember_zoom = ShouldRememberCanvasZoom(manager);
  auto seed_viewer = [&](DungeonCanvasViewer* viewer) {
    if (!viewer || sstate.seeded_dungeon_viewers.contains(viewer)) {
      return;
    }
    sstate.seeded_dungeon_viewers.insert(viewer);
    if (remember_zoom && !sstate.suppress_dungeon_apply &&
        rt.prefs.dungeon_zoom.has_value()) {
      const float zoom =
          ViewPreferences::ClampDungeonZoom(*rt.prefs.dungeon_zoom);
      viewer->canvas().set_global_scale(zoom);
      sstate.observed_dungeon_zoom =
          ViewPreferences::ClampDungeonZoom(viewer->canvas().global_scale());
      sstate.observed_dungeon_manual_zoom = true;
    }
  };

  if (dungeon->IsWorkbenchWorkflowEnabled() &&
      dungeon->current_room_id() >= 0) {
    seed_viewer(dungeon->GetViewerForRoom(dungeon->current_room_id()));
  }
  for (int i = 0; i < dungeon->active_rooms().Size; ++i) {
    seed_viewer(
        dungeon->GetStandaloneViewerForRoom(dungeon->active_rooms()[i]));
  }
  sstate.applied_dungeon = dungeon;
}

void ApplyViewPrefsToGraphics(const EditorManager& manager,
                              ViewPrefsRuntime& rt,
                              SessionViewPrefsState& sstate,
                              RomSession* session) {
  if (!session) {
    return;
  }
  const size_t gfx_idx = EditorTypeIndex(EditorType::kGraphics);
  if (gfx_idx >= session->editor_initialized.size() ||
      (!session->editor_initialized[gfx_idx] &&
       !session->editor_assets_loaded[gfx_idx])) {
    return;
  }
  auto* graphics = static_cast<GraphicsEditor*>(
      session->editors.GetExistingEditor(EditorType::kGraphics));
  if (!graphics || sstate.applied_graphics == graphics) {
    return;
  }
  sstate.applied_graphics = graphics;
  if (ShouldRememberCanvasZoom(manager) &&
      rt.prefs.pixel_editor_zoom.has_value()) {
    graphics->SetPixelEditorZoom(
        ViewPreferences::ClampPixelEditorZoom(*rt.prefs.pixel_editor_zoom));
  }
  if (rt.prefs.scratch_list_width.has_value()) {
    graphics->SetScratchListWidth(
        ViewPreferences::ClampScratchListWidth(*rt.prefs.scratch_list_width));
  }
  const float px_zoom = graphics->PixelEditorZoom();
  if (std::isfinite(px_zoom) && px_zoom > 0.0f) {
    sstate.observed_pixel_editor_zoom =
        ViewPreferences::ClampPixelEditorZoom(px_zoom);
  }
  const float sw = graphics->ScratchListWidth();
  if (std::isfinite(sw) && sw > 0.0f) {
    sstate.observed_scratch_list_width =
        ViewPreferences::ClampScratchListWidth(sw);
  }
}

void ApplyViewPrefsToSession(EditorManager& manager, ViewPrefsRuntime& rt,
                             RomSession* session) {
  if (!rt.enabled || !session) {
    return;
  }
  auto& sstate = rt.sessions[session->session_id()];
  ApplyViewPrefsToOverworld(manager, rt, sstate, session);
  ApplyViewPrefsToDungeon(manager, rt, sstate, session,
                          /*explicit_editor_load=*/false);
  ApplyViewPrefsToGraphics(manager, rt, sstate, session);
}

DungeonCanvasViewer* ResolveActiveObservableDungeonViewer(
    const SessionViewPrefsState& sstate, DungeonEditorV2* dungeon) {
  if (!dungeon || !dungeon->IsRomLoaded() ||
      sstate.applied_dungeon != dungeon) {
    return nullptr;
  }
  const int rid = dungeon->current_room_id();
  if (dungeon->IsWorkbenchWorkflowEnabled()) {
    return rid >= 0 ? dungeon->GetViewerForRoom(rid) : nullptr;
  }
  if (dungeon->active_rooms().empty()) {
    return nullptr;
  }
  bool current_open = false;
  for (int i = 0; i < dungeon->active_rooms().Size; ++i) {
    if (dungeon->active_rooms()[i] == rid) {
      current_open = true;
      break;
    }
  }
  const int target_rid = current_open ? rid : dungeon->active_rooms()[0];
  return dungeon->GetViewerForRoom(target_rid);
}

void ObserveSessionViewPrefs(const EditorManager& manager, ViewPrefsRuntime& rt,
                             RomSession* session, bool sync_baseline_only) {
  if (!rt.enabled || !session) {
    return;
  }
  auto& sstate = rt.sessions[session->session_id()];
  const bool remember_canvas_zoom = ShouldRememberCanvasZoom(manager);

  const size_t ow_idx = EditorTypeIndex(EditorType::kOverworld);
  if (ow_idx < session->editor_assets_loaded.size() &&
      session->editor_assets_loaded[ow_idx]) {
    if (auto* ow = static_cast<OverworldEditor*>(
            session->editors.GetExistingEditor(EditorType::kOverworld))) {
      const float current = ow->ActiveOverworldCanvas().global_scale();
      if (std::isfinite(current) && current > 0.0f) {
        const float clamped = ViewPreferences::ClampOverworldZoom(current);
        if (!remember_canvas_zoom || sync_baseline_only ||
            !sstate.observed_overworld_zoom.has_value()) {
          sstate.observed_overworld_zoom = clamped;
        } else if (std::abs(clamped - *sstate.observed_overworld_zoom) >
                   1e-4f) {
          sstate.observed_overworld_zoom = clamped;
          rt.prefs.overworld_zoom = clamped;
          MarkViewPrefsDirty(rt);
        }
      }
    }
  }

  const size_t dungeon_idx = EditorTypeIndex(EditorType::kDungeon);
  if (dungeon_idx < session->editor_assets_loaded.size() &&
      session->editor_assets_loaded[dungeon_idx]) {
    if (auto* dungeon = static_cast<DungeonEditorV2*>(
            session->editors.GetExistingEditor(EditorType::kDungeon))) {
      if (auto* viewer =
              ResolveActiveObservableDungeonViewer(sstate, dungeon)) {
        const float current = viewer->canvas().global_scale();
        if (std::isfinite(current) && current > 0.0f) {
          const float clamped = ViewPreferences::ClampDungeonZoom(current);
          const bool in_auto_fit = viewer->is_room_viewport_auto_fit();
          if (!remember_canvas_zoom || sync_baseline_only) {
            sstate.observed_dungeon_zoom = clamped;
            sstate.observed_dungeon_manual_zoom = !in_auto_fit;
          } else if (in_auto_fit) {
            sstate.observed_dungeon_zoom = clamped;
            if (sstate.observed_dungeon_manual_zoom &&
                rt.prefs.dungeon_zoom.has_value()) {
              rt.prefs.dungeon_zoom.reset();
              MarkViewPrefsDirty(rt);
            }
            sstate.observed_dungeon_manual_zoom = false;
          } else if (!sstate.observed_dungeon_zoom.has_value()) {
            sstate.observed_dungeon_zoom = clamped;
            sstate.observed_dungeon_manual_zoom = true;
          } else if (std::abs(clamped - *sstate.observed_dungeon_zoom) >
                         1e-4f ||
                     !sstate.observed_dungeon_manual_zoom) {
            sstate.observed_dungeon_zoom = clamped;
            sstate.observed_dungeon_manual_zoom = true;
            rt.prefs.dungeon_zoom = clamped;
            MarkViewPrefsDirty(rt);
          }
        }
      }
    }
  }

  const size_t gfx_idx = EditorTypeIndex(EditorType::kGraphics);
  if (gfx_idx < session->editor_initialized.size() &&
      (session->editor_initialized[gfx_idx] ||
       session->editor_assets_loaded[gfx_idx])) {
    if (auto* graphics = static_cast<GraphicsEditor*>(
            session->editors.GetExistingEditor(EditorType::kGraphics))) {
      const float px_zoom = graphics->PixelEditorZoom();
      if (std::isfinite(px_zoom) && px_zoom > 0.0f) {
        const float clamped = ViewPreferences::ClampPixelEditorZoom(px_zoom);
        if (!remember_canvas_zoom || sync_baseline_only ||
            !sstate.observed_pixel_editor_zoom.has_value()) {
          sstate.observed_pixel_editor_zoom = clamped;
        } else if (std::abs(clamped - *sstate.observed_pixel_editor_zoom) >
                   1e-4f) {
          sstate.observed_pixel_editor_zoom = clamped;
          rt.prefs.pixel_editor_zoom = clamped;
          MarkViewPrefsDirty(rt);
        }
      }
      const float sw = graphics->ScratchListWidth();
      if (std::isfinite(sw) && sw > 0.0f) {
        const float clamped = ViewPreferences::ClampScratchListWidth(sw);
        if (sync_baseline_only ||
            !sstate.observed_scratch_list_width.has_value()) {
          sstate.observed_scratch_list_width = clamped;
        } else if (std::abs(clamped - *sstate.observed_scratch_list_width) >
                   1e-4f) {
          sstate.observed_scratch_list_width = clamped;
          rt.prefs.scratch_list_width = clamped;
          MarkViewPrefsDirty(rt);
        }
      }
    }
  }
}

void FlushActiveViewPrefs(EditorManager& manager) {
  auto& rt = EnsureViewPrefsLoaded(&manager);
  if (!rt.enabled) {
    return;
  }
  if (auto* coords = manager.session_coordinator()) {
    if (auto* session = coords->GetActiveRomSession()) {
      ObserveSessionViewPrefs(manager, rt, session,
                              /*sync_baseline_only=*/false);
    }
  }
  SaveViewPrefsIfDirty(rt, /*force_flush=*/true);
}

zelda3::CustomObjectManager::State BuildCustomObjectRuntimeState(
    const project::YazeProject& project) {
  return {
      .base_path = project.custom_objects_folder.empty()
                       ? ""
                       : project.GetAbsolutePath(project.custom_objects_folder),
      .custom_file_map = project.custom_object_files,
      .dungeon_tile_patterns =
          project.dungeon_tile_patterns.empty()
              ? ""
              : project.GetAbsolutePath(project.dungeon_tile_patterns),
  };
}

void SyncObject32RuntimeSlots(zelda3::CustomObjectManager& manager,
                              const project::YazeProject& project,
                              const Rom* rom) {
  if (project.feature_flags.kEnableObject32PrisonSlots) {
    const auto admitted =
        manager.AdmitObject32PrisonSlots(project.custom_object_asset_sha256);
    if (!admitted.ok()) {
      manager.ClearObject32PrisonSlots();
      LOG_WARN("CustomObjectManager",
               "Object32 prison slot admission refused: %s",
               std::string(admitted.message()).c_str());
    }
    return;
  }
  manager.ClearObject32PrisonSlots();
  if (rom != nullptr && rom->is_loaded()) {
    if (manager.AdmitCompiledObject32Slots(*rom).ok()) {
      return;
    }
  }
  const std::string output_rom_path = project.ResolveConfiguredOutputRomPath();
  if (!output_rom_path.empty()) {
    bool same_as_active = false;
    if (rom != nullptr && !rom->filename().empty()) {
      std::error_code ec;
      same_as_active =
          std::filesystem::path(output_rom_path).lexically_normal() ==
              std::filesystem::path(rom->filename()).lexically_normal() ||
          (std::filesystem::equivalent(output_rom_path, rom->filename(), ec) &&
           !ec);
    }
    if (!same_as_active) {
      Rom output_rom;
      Rom::LoadOptions load_opts;
      load_opts.load_resource_labels = false;
      if (output_rom.LoadFromFile(output_rom_path, load_opts).ok() &&
          manager.AdmitCompiledObject32Slots(output_rom).ok()) {
        return;
      }
    }
  }
  if (project.feature_flags.kEnableCustomObjects &&
      !project.code_folder.empty()) {
    const auto tables = zelda3::LoadCustomObjectHandlerSource(
        project.GetAbsolutePath(project.code_folder));
    if (tables.ok()) {
      if (const auto* table = tables->Find(0x32)) {
        std::vector<std::string> source_filenames;
        source_filenames.reserve(table->entries.size());
        for (const auto& entry : table->entries) {
          source_filenames.push_back(entry.filename);
        }
        if (source_filenames.size() > 11) {
          (void)manager.AdmitSourceDeclaredObject32Slots(source_filenames);
        }
      }
    }
  }
}

bool MatchesProjectCustomObjectShape(
    const zelda3::CustomObjectManager::State& lhs,
    const zelda3::CustomObjectManager::State& rhs) {
  return lhs.base_path == rhs.base_path &&
         lhs.custom_file_map == rhs.custom_file_map &&
         lhs.dungeon_tile_patterns == rhs.dungeon_tile_patterns;
}

}  // namespace

absl::Status EditorManager::SetCurrentProjectCustomObjectFiles(
    size_t session_id, int object_id, std::vector<std::string> filenames) {
  if (!IsCurrentProjectContextOwnedBySession(session_id)) {
    return absl::FailedPreconditionError(
        "Activate this dungeon project before creating custom objects");
  }
  if (!current_project_.project_opened()) {
    return absl::FailedPreconditionError(
        "Open a project before creating custom objects");
  }
  current_project_.custom_object_files[object_id] = std::move(filenames);
  MarkCurrentProjectDirty();
  // The per-frame session switch rebuilds the runtime state from the session's
  // own project copy, so bind the edit there before re-admitting slots.
  CaptureActiveProjectContext();
  RefreshCurrentProjectCustomObjectSlots();
  return absl::OkStatus();
}

void EditorManager::RefreshCurrentProjectCustomObjectSlots() {
  auto& manager = zelda3::CustomObjectManager::Get();
  const auto state = BuildCustomObjectRuntimeState(current_project_);
  const Rom* active_rom = nullptr;
  if (session_coordinator_ != nullptr &&
      session_coordinator_->GetActiveRomSession() != nullptr) {
    auto* active_session = session_coordinator_->GetActiveRomSession();
    active_rom = &active_session->rom;
    manager.ActivateRuntimeContext(active_session->session_id(), state);
  } else {
    manager.RestoreState(state);
  }
  SyncObject32RuntimeSlots(manager, current_project_, active_rom);
  zelda3::SyncSourceDeclaredSlots(
      manager,
      current_project_.code_folder.empty()
          ? ""
          : current_project_.GetAbsolutePath(current_project_.code_folder));
}

void EditorManager::BindProjectContextToSession(
    RomSession* session, const project::YazeProject& project) {
  if (!session) {
    return;
  }
  const bool needs_version_manager =
      !session->project_context.has_value() || !session->version_manager;
  if (session->project_context.has_value()) {
    *session->project_context = project;
  } else {
    session->project_context.emplace(project);
  }
  if (needs_version_manager) {
    session->version_manager =
        std::make_unique<core::VersionManager>(&*session->project_context);
  }
  session->feature_flags = project.feature_flags;
  session->game_data.project_direct_c9_row = session->ProjectUsesDirectC9Row();
  // Configure after the stable context and VersionManager exist. EditorSet
  // instances are created before SessionCreatedEvent, so their first
  // dependency pass can legitimately have no project yet.
  ConfigureSession(session);
}

void EditorManager::ApplyCurrentProjectRuntimeContext() {
  core::FeatureFlags::get() = current_project_.feature_flags;
  zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();

  if (current_project_.project_opened()) {
    UserSettings::WorkspaceOverrides overrides;
    overrides.font_global_scale =
        current_project_.workspace_settings.font_global_scale;
    overrides.autosave_enabled =
        current_project_.workspace_settings.autosave_enabled;
    overrides.autosave_interval =
        current_project_.workspace_settings.autosave_interval_secs;
    overrides.backup_before_save =
        current_project_.workspace_settings.backup_on_save;
    user_settings_.ApplyWorkspaceOverrides(overrides);
  } else {
    // A raw ROM has no workspace settings of its own. Copying the default
    // project values here used to turn autosave on and save it globally.
    user_settings_.ClearWorkspaceOverrides();
  }
  if (ImGui::GetCurrentContext() != nullptr) {
    ImGui::GetStyle().FontScaleMain = user_settings_.prefs().font_global_scale;
  }

  core::RomSettings::Get().SetAddressOverrides(
      current_project_.rom_address_overrides);
  RefreshCurrentProjectCustomObjectSlots();

  if (current_project_.project_opened()) {
    rom_lifecycle_.ApplyDefaultBackupPolicy(
        current_project_.workspace_settings.backup_on_save,
        current_project_.GetAbsolutePath(current_project_.rom_backup_folder),
        current_project_.workspace_settings.backup_retention_count,
        current_project_.workspace_settings.backup_keep_daily,
        current_project_.workspace_settings.backup_keep_daily_days);
  } else {
    ApplyDefaultBackupPolicy();
  }

  rom_lifecycle_.SetProjectContext(&current_project_);
  ContentRegistry::Context::SetCurrentProject(&current_project_);
  SyncLayoutScopeFromCurrentProject();
  RefreshHackWorkflowBackend();
  project_asset_watcher_.BindProject(
      current_project_.project_opened() ? &current_project_ : nullptr);
  if (current_project_.project_opened() &&
      current_project_.rom_metadata.editor_control &&
      ensure_http_server_callback_) {
    ensure_http_server_callback_(true);
  }
  if (project_management_panel_) {
    const auto* session = session_coordinator_
                              ? session_coordinator_->GetActiveRomSession()
                              : nullptr;
    project_management_panel_->SetFeatureFlagsChangedCallback([this]() {
      core::FeatureFlags::get() = current_project_.feature_flags;
      zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
      if (session_coordinator_) {
        if (auto* active_session =
                session_coordinator_->GetActiveRomSession()) {
          active_session->feature_flags = current_project_.feature_flags;
          if (active_session->project_context.has_value()) {
            active_session->project_context->feature_flags =
                current_project_.feature_flags;
          }
        }
      }
      RefreshCurrentProjectCustomObjectSlots();
    });
    project_management_panel_->SetProject(
        &current_project_, session != nullptr && session->project_dirty);
    project_management_panel_->SetVersionManager(version_manager_);
    project_management_panel_->SetRom(GetCurrentRom());
  }
}

bool EditorManager::RestoreProjectContextForSession(RomSession* session) {
  if (!session || !session->project_context.has_value()) {
    if (!session) {
      current_project_ = project::YazeProject();
      // Closing the last ROM ends the project's workspace overlay. Left
      // active, Save() would keep writing the pre-project values over global
      // changes made with no ROM open.
      user_settings_.ClearWorkspaceOverrides();
      if (ImGui::GetCurrentContext() != nullptr) {
        ImGui::GetStyle().FontScaleMain =
            user_settings_.prefs().font_global_scale;
      }
      RestoreProjectEditingStateForSession(nullptr);
      project_asset_watcher_.BindProject(nullptr);
    }
    active_project_context_session_id_.reset();
    runtime_feature_flags_session_id_.reset();
    rom_lifecycle_.SetProjectContext(nullptr);
    version_manager_ = nullptr;
    if (project_management_panel_) {
      project_management_panel_->SetVersionManager(nullptr);
    }
    return false;
  }

  if (!session->version_manager) {
    session->version_manager =
        std::make_unique<core::VersionManager>(&*session->project_context);
    ConfigureSession(session);
  }
  current_project_ = *session->project_context;
  version_manager_ = session->version_manager.get();
  session->feature_flags = current_project_.feature_flags;
  active_project_context_session_id_ = session->session_id();
  runtime_feature_flags_session_id_ = session->session_id();
  ApplyCurrentProjectRuntimeContext();
  RestoreProjectEditingStateForSession(session);
  return true;
}

void EditorManager::RestoreProjectEditingStateForSession(RomSession* session) {
  if (!session) {
    if (project_management_panel_) {
      project_management_panel_->SetProject(nullptr);
    }
    project_file_editor_.ResetForProject(nullptr);
    return;
  }

  if (project_management_panel_) {
    project_management_panel_->SetProject(&current_project_,
                                          session->project_dirty);
  }
  if (session->project_file_editor_state.initialized) {
    project_file_editor_.RestoreState(session->project_file_editor_state,
                                      &current_project_);
  } else {
    project_file_editor_.ResetForProject(&current_project_);
  }
}

void EditorManager::HandleSessionSwitched(size_t new_index, RomSession* session,
                                          bool transient) {
  // Confirmation consent and Save As targets belong to the ROM that started
  // the request. Never carry them across a user session switch. Frame-level
  // context switches are temporary and must not consume the active request.
  if (!transient) {
    if (rom_load_options_owner_ &&
        (!session ||
         session->session_id() != rom_load_options_owner_->session_id)) {
      CloseRomLoadOptions("another session became active");
    }
    ++project_rom_selection_generation_;
    pending_project_rom_selection_.reset();
    pending_project_open_transition_ = false;
    pending_project_open_previous_session_id_.reset();
    CancelPendingRomSave(/*hide_popups=*/true);
    CaptureRuntimeFeatureFlags();
    CaptureActiveProjectContext();
    if (!RestoreProjectContextForSession(session) && session != nullptr) {
      LOG_ERROR("EditorManager",
                "Session %zu has no project context; saves are disabled",
                new_index);
    }
  } else {
    // Frame iteration must not copy full projects or reset project-wide caches.
    // Feature flags are cheap and directly affect per-editor draw/save paths.
    CaptureRuntimeFeatureFlags();
    if (session) {
      core::FeatureFlags::get() = session->feature_flags;
      runtime_feature_flags_session_id_ = session->session_id();
      auto custom_object_state =
          session->project_context.has_value()
              ? BuildCustomObjectRuntimeState(*session->project_context)
              : zelda3::CustomObjectManager::State{};
      auto& custom_object_manager = zelda3::CustomObjectManager::Get();
      const auto existing_state =
          custom_object_manager.RuntimeContextState(session->session_id());
      const bool prison_enabled =
          session->project_context.has_value() &&
          session->project_context->feature_flags.kEnableObject32PrisonSlots;
      const bool can_preserve_admitted_count =
          existing_state.has_value() &&
          MatchesProjectCustomObjectShape(*existing_state,
                                          custom_object_state) &&
          (prison_enabled ? existing_state->object32_runtime_count == 13
                          : existing_state->object32_runtime_count != 13);
      if (can_preserve_admitted_count) {
        custom_object_state.object32_runtime_count =
            existing_state->object32_runtime_count;
      }
      // Source admission depends only on the mapping/paths, so a matching
      // shape keeps it without re-reading object_handler.asm every frame.
      const bool can_preserve_source_counts =
          existing_state.has_value() &&
          MatchesProjectCustomObjectShape(*existing_state, custom_object_state);
      if (can_preserve_source_counts) {
        custom_object_state.source_declared_counts =
            existing_state->source_declared_counts;
        custom_object_state.glove_pot_words = existing_state->glove_pot_words;
        custom_object_state.inline_wall_hole = existing_state->inline_wall_hole;
      }
      custom_object_manager.ActivateRuntimeContext(session->session_id(),
                                                   custom_object_state);
      if (!can_preserve_admitted_count) {
        if (session->project_context.has_value()) {
          SyncObject32RuntimeSlots(custom_object_manager,
                                   *session->project_context, &session->rom);
        } else {
          custom_object_manager.ClearObject32PrisonSlots();
        }
      }
      if (!can_preserve_source_counts && session->project_context.has_value()) {
        zelda3::SyncSourceDeclaredSlots(
            custom_object_manager,
            session->project_context->code_folder.empty()
                ? ""
                : session->project_context->GetAbsolutePath(
                      session->project_context->code_folder));
      }
    } else {
      runtime_feature_flags_session_id_.reset();
      zelda3::CustomObjectManager::Get().ActivateStandaloneContext();
    }
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }

  // User switches and per-frame visits must select the same session's display
  // cache. Its stable bitmap addresses also keep queued uploads/draws valid.
  if (session) {
    session->ActivateGraphicsDisplay();
  } else {
    gfx::Arena::Get().BindGraphicsSheets(nullptr, nullptr);
  }

  // Explicit navigation completes the gesture. Per-frame visits to another
  // session must not split a held color-picker drag into separate undo steps.
  if (!transient) {
    gfx::PaletteManager::Get().CommitColorEdit();
  }
  // Palette edit history and dirty tracking are session-owned. Select the
  // matching state before any session-specific editor or save action runs.
  gfx::PaletteManager::Get().ActivateSession(session ? &session->game_data
                                                     : nullptr);

  // Update RightDrawerManager with the new session's settings editor
  if (right_drawer_manager_) {
    right_drawer_manager_->SetSettingsPanel(
        session ? session->editors.GetSettingsPanel() : nullptr);
  }

  // Update properties panel with new ROM
  if (session) {
    if (!transient) {
      selection_properties_panel_.ClearSelection();
    }
    selection_properties_panel_.SetRom(&session->rom);
  } else {
    selection_properties_panel_.ClearSelection();
    selection_properties_panel_.SetRom(nullptr);
  }

  // Update ContentRegistry context with current session's ROM and GameData
  ContentRegistry::Context::SetRom(session ? &session->rom : nullptr);
  ContentRegistry::Context::SetGameData(session ? &session->game_data
                                                : nullptr);

  // current_editor_ is also session-owned. Resolve it from the newly active
  // EditorSet, or clear it when the current category has no editor backing.
  const std::string active_category = window_manager_.GetActiveCategory();
  Editor* active_editor = ResolveEditorForCategory(active_category);
  SetCurrentEditor(active_editor);
  ContentRegistry::Context::SetEditorWindowContext(active_category,
                                                   active_editor);

  // Keep room/sprite labels in sync with active session context.
  RefreshResourceLabelProvider();

  const std::string category = window_manager_.GetActiveCategory();
  // Per-frame visits must keep the live visibility flags. Replaying saved
  // preferences here resurrects windows immediately after an ImGui close.
  if (!transient && session != nullptr && !category.empty() &&
      category != WorkspaceWindowManager::kDashboardCategory) {
    auto it = user_settings_.prefs().panel_visibility_state.find(category);
    if (it != user_settings_.prefs().panel_visibility_state.end()) {
      const size_t session_id = session ? session->session_id() : new_index;
      window_manager_.RestoreVisibilityState(session_id, it->second);
    }
  }

  // A user-facing ROM-session switch does not reactivate the editor through
  // EditorActivator::SwitchToEditor. Refresh an existing layout context so
  // optional panels opened afterward dock against this session's live tree.
  // First-time layout construction must remain on the normal activation path,
  // after EnsureEditorAssetsLoaded has initialized and registered the panels.
  // Transient switches are frame-iteration implementation details and must not
  // replace the user-facing session context.
  const EditorType active_editor_type =
      active_editor ? active_editor->type() : EditorType::kUnknown;
  const size_t active_editor_index = EditorTypeIndex(active_editor_type);
  const bool active_session_editor_initialized =
      session != nullptr &&
      active_editor_index < session->editor_initialized.size() &&
      session->editor_initialized[active_editor_index];
  if (!transient && active_editor != nullptr &&
      EditorRegistry::IsPanelBasedEditor(active_editor_type) &&
      active_session_editor_initialized &&
      layout_manager_->IsLayoutInitialized(active_editor_type)) {
    editor_activator_.InitializeEditorLayout(active_editor_type);
  }

#ifdef YAZE_ENABLE_TESTING
  test::TestManager::Get().SetCurrentRom(session ? &session->rom : nullptr);
#endif

  // Restore this session's loaded/committed identity, never its pending bytes,
  // before the next save-policy check (including transient activation).
  RestoreCurrentRomIdentity();

  if (!transient && session != nullptr) {
    auto& rt = EnsureViewPrefsLoaded(this);
    ApplyViewPrefsToSession(*this, rt, session);
    ObserveSessionViewPrefs(*this, rt, session, /*sync_baseline_only=*/true);
  }

  LOG_DEBUG("EditorManager", "Session switched to %zu via EventBus", new_index);
}

void EditorManager::HandleSessionCreated(size_t index, RomSession* session) {
  if (rom_lifecycle_.HasPendingRomSave() &&
      !PendingRomSaveMatchesActiveSession()) {
    CancelPendingRomSave(/*hide_popups=*/true);
  }
  CaptureActiveProjectContext();
  if (session && !session->project_context.has_value()) {
    // A parsed project deliberately detaches the prior owner before creating
    // its ROM session. Normal raw-ROM and empty-session opens must instead get
    // a neutral context, not a copy of whichever project happened to be active.
    if (!active_project_context_session_id_.has_value() &&
        current_project_.project_opened()) {
      BindProjectContextToSession(session, current_project_);
    } else {
      project::YazeProject neutral_project;
      BindProjectContextToSession(session, neutral_project);
    }
  }

  const size_t session_id = session ? session->session_id() : index;
  if (session != nullptr) {
    auto& rt = EnsureViewPrefsLoaded(this);
    rt.sessions.erase(session->session_id());
  }
  window_manager_.RegisterRegistryWindowContentsForSession(session_id);
  window_manager_.RestorePinnedState(user_settings_.prefs().pinned_panels);
  if (session_coordinator_ &&
      index == session_coordinator_->GetActiveSessionIndex()) {
    RestoreProjectContextForSession(session);
    gfx::PaletteManager::Get().ActivateSession(session ? &session->game_data
                                                       : nullptr);
    RestoreCurrentRomIdentity();
  }
  LOG_INFO("EditorManager", "Session %zu created via EventBus", index);
}

void EditorManager::HandleSessionClosed(size_t index) {
  FlushActiveViewPrefs(*this);
  CancelPendingRomSave(/*hide_popups=*/true);

  // SessionClosedEvent is emitted before the owning RomSession is erased and
  // before the active index is adjusted. Bind the surviving session now so the
  // closing session's destructor cannot leave PaletteManager unbound.
  RomSession* palette_session = nullptr;
  if (session_coordinator_) {
    const size_t session_count = session_coordinator_->GetTotalSessionCount();
    auto* active_session = session_coordinator_->GetActiveRomSession();
    auto* closing_session =
        session_coordinator_->IsValidSessionIndex(index)
            ? static_cast<RomSession*>(session_coordinator_->GetSession(index))
            : nullptr;
    if (closing_session && rom_load_options_owner_ &&
        closing_session->session_id() == rom_load_options_owner_->session_id) {
      CloseRomLoadOptions("its ROM was closed");
    }
    if (closing_session != nullptr) {
      pending_dungeon_viewport_restores_.erase(closing_session->session_id());
      pending_overworld_viewport_restores_.erase(closing_session->session_id());
      if (auto rt_it = GetViewPrefsRuntimeMap().find(this);
          rt_it != GetViewPrefsRuntimeMap().end()) {
        rt_it->second.sessions.erase(closing_session->session_id());
      }
      zelda3::CustomObjectManager::Get().RemoveRuntimeContext(
          closing_session->session_id());
    }
    if (closing_session != nullptr &&
        active_project_context_session_id_ == closing_session->session_id()) {
      CaptureActiveProjectContext();
      active_project_context_session_id_.reset();
      if (runtime_feature_flags_session_id_ == closing_session->session_id()) {
        runtime_feature_flags_session_id_.reset();
      }
      version_manager_ = nullptr;
      if (project_management_panel_) {
        project_management_panel_->SetVersionManager(nullptr);
      }
    }
    palette_session = active_session;
    if (closing_session != nullptr && active_session == closing_session &&
        session_count > 1) {
      const size_t replacement_index = index > 0 ? index - 1 : 1;
      palette_session = static_cast<RomSession*>(
          session_coordinator_->GetSession(replacement_index));
    }
  }
  gfx::PaletteManager::Get().ActivateSession(
      palette_session ? &palette_session->game_data : nullptr);

  // Update ContentRegistry - it will be set to new active ROM on next switch
  // If no sessions remain, clear the context
  if (session_coordinator_ &&
      session_coordinator_->GetTotalSessionCount() == 0) {
    ContentRegistry::Context::Clear();
  }

  // The closing session is still listed; release locks only it was using.
  ReleaseUnusedProjectEditorLocks(index);

  // Avoid dangling/stale label map pointers after session close.
  RefreshResourceLabelProvider();

#ifdef YAZE_ENABLE_TESTING
  // Update test manager - it will get the new current ROM on next switch
  test::TestManager::Get().SetCurrentRom(GetCurrentRom());
#endif

  LOG_INFO("EditorManager", "Session %zu closed via EventBus", index);
}

void EditorManager::HandleSessionRomLoaded(size_t index, Rom* rom) {
  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(index));
  if (session && rom_load_options_owner_ &&
      session->session_id() == rom_load_options_owner_->session_id) {
    CloseRomLoadOptions("the ROM was reloaded");
  }
  ResetAssetState(session);

  // Update ContentRegistry when ROM is loaded (if this is the active session)
  if (rom && session_coordinator_ &&
      index == session_coordinator_->GetActiveSessionIndex()) {
    proposal_drawer_.InvalidateRomContext();
    ContentRegistry::Context::SetRom(rom);
    // Also update GameData from the session
    if (session) {
      ContentRegistry::Context::SetGameData(&session->game_data);
    }
    RefreshResourceLabelProvider();
  }

#ifdef YAZE_ENABLE_TESTING
  if (rom) {
    test::TestManager::Get().SetCurrentRom(rom);
  }
#endif

  LOG_INFO("EditorManager", "ROM loaded in session %zu via EventBus", index);
}

void EditorManager::SwitchToSession(size_t index) {
  if (!session_coordinator_) {
    return;
  }

  const size_t current_index = GetCurrentSessionIndex();
  if (index == current_index ||
      !session_coordinator_->IsValidSessionIndex(index)) {
    return;
  }

  const size_t current_session_id = GetCurrentSessionId();
  const size_t target_session_id = session_coordinator_->GetSessionId(index);
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kSwitchSession,
           current_session_id, target_session_id})) {
    return;
  }

  session_coordinator_->SwitchToSession(index);
}

void EditorManager::RequestOpenProject() {
  auto status = OpenProject();
  if (!status.ok()) {
    toast_manager_.Show(
        absl::StrFormat("Failed to open project: %s", status.message()),
        ToastType::kError);
  }
}

void EditorManager::RequestOpenRomOrProject(const std::string& filepath) {
  auto status = OpenRomOrProject(filepath);
  if (!status.ok()) {
    toast_manager_.Show(
        absl::StrFormat("Failed to open project: %s", status.message()),
        ToastType::kError);
  }
}

void EditorManager::ConfigureSession(RomSession* session) {
  if (!session)
    return;
  session->editors.set_user_settings(&user_settings_);
  ConfigureEditorDependencies(&session->editors, &session->rom,
                              session->editors.session_id());
}

// SessionScope implementation
EditorManager::SessionScope::SessionScope(EditorManager* manager,
                                          size_t session_index)
    : manager_(manager),
      prev_rom_(manager->GetCurrentRom()),
      prev_editor_set_(manager->GetCurrentEditorSet()),
      prev_session_index_(manager->GetCurrentSessionIndex()) {
  // Set new session context
  manager_->session_coordinator_->SwitchToSession(session_index);
}

EditorManager::SessionScope::~SessionScope() {
  // Restore previous context
  manager_->session_coordinator_->SwitchToSession(prev_session_index_);
}

std::string EditorManager::ResolveProjectEditorLockPath(
    const project::YazeProject& project) const {
  if (project.rom_metadata.editor_lock_file.empty() ||
      project.filepath.empty()) {
    return "";
  }
  return std::filesystem::path(
             project.GetAbsolutePath(project.rom_metadata.editor_lock_file))
      .lexically_normal()
      .string();
}

absl::Status EditorManager::AcquireProjectEditorLock(
    const project::YazeProject& project) {
  const std::string path = ResolveProjectEditorLockPath(project);
  if (path.empty() || project_editor_locks_.count(path) > 0) {
    return absl::OkStatus();
  }
  auto lock = std::make_unique<core::ProjectEditorLock>();
  if (auto status = lock->Acquire(path, /*owner=*/""); !status.ok()) {
    return status;
  }
  LOG_INFO("EditorManager", "Project editor lock %s: %s", path.c_str(),
           lock->owns_file() ? "taken" : "already held by this process");
  project_editor_locks_.emplace(path, std::move(lock));
  return absl::OkStatus();
}

void EditorManager::ReleaseUnusedProjectEditorLocks(
    std::optional<size_t> closing_index) {
  if (project_editor_locks_.empty()) {
    return;
  }
  std::set<std::string> in_use;
  if (session_coordinator_) {
    for (size_t i = 0; i < session_coordinator_->GetTotalSessionCount(); ++i) {
      if (closing_index.has_value() && *closing_index == i) {
        continue;
      }
      auto* session =
          static_cast<RomSession*>(session_coordinator_->GetSession(i));
      if (session != nullptr && session->project_context.has_value()) {
        const std::string path =
            ResolveProjectEditorLockPath(*session->project_context);
        if (!path.empty()) {
          in_use.insert(path);
        }
      }
    }
  }
  for (auto it = project_editor_locks_.begin();
       it != project_editor_locks_.end();) {
    if (in_use.count(it->first) == 0) {
      LOG_INFO("EditorManager", "Project editor lock released: %s",
               it->first.c_str());
      it = project_editor_locks_.erase(it);
    } else {
      ++it;
    }
  }
}

void EditorManager::MaybeAdoptRomHashOnOpen() {
  if (!current_project_.rom_metadata.adopt_hash_on_open) {
    return;
  }
  // Same result as Oracle's refresh_rom_hash.py --apply: project.yaze and the
  // bundle manifest both hold the ROM SHA-1 after open.
  const std::string previous = current_project_.rom_metadata.expected_hash;
  const bool rom_changed = IsRomIdentityMismatch();
  const std::string sha1 = rom_lifecycle_.current_rom_sha1();
  const std::string record = project::RomHashToRecordOnOpen(
      previous, sha1, rom_lifecycle_.current_rom_hash());
  if (!record.empty()) {
    if (auto status = RecordProjectRomHash(record, "gui: adopt_hash_on_open");
        !status.ok()) {
      LOG_WARN("EditorManager", "ROM hash adopt failed: %s",
               std::string(status.message()).c_str());
      toast_manager_.Show(
          absl::StrFormat("ROM changed; recording its hash failed: %s",
                          status.message()),
          ToastType::kWarning);
      return;
    }
    LOG_INFO("EditorManager", "ROM hash adopted on open: %s -> %s",
             previous.c_str(), record.c_str());
  }
  // A bundle manifest records the ROM sha1 too (z3ed project-bundle-verify).
  // UpdateBundleManifestRomChecksum leaves a matching manifest untouched.
  const std::filesystem::path bundle =
      std::filesystem::path(current_project_.filepath).parent_path();
  if (sha1.size() == 40 && bundle.extension() == ".yazeproj" &&
      std::filesystem::exists(bundle / "manifest.json")) {
    const std::string old_manifest_sha1 =
        project::ReadBundleManifestRomSha1(bundle);
    if (auto status = project::UpdateBundleManifestRomChecksum(bundle, sha1);
        !status.ok()) {
      LOG_WARN("EditorManager", "manifest romChecksum not updated: %s",
               std::string(status.message()).c_str());
    } else if (record.empty() && old_manifest_sha1 != sha1) {
      std::string rom_path;
      if (auto* rom = GetCurrentRom();
          rom != nullptr && !rom->filename().empty()) {
        rom_path = rom->filename();
      } else if (!current_project_.rom_filename.empty()) {
        rom_path =
            current_project_.GetAbsolutePath(current_project_.rom_filename);
      }
      RecordGuiRomAdoptionLedger(current_project_.filepath, rom_path, previous,
                                 previous, old_manifest_sha1, sha1,
                                 rom_lifecycle_.current_rom_hash(),
                                 "gui: adopt_hash_on_open");
    }
  }
  if (rom_changed && !record.empty()) {
    toast_manager_.Show(
        absl::StrFormat("ROM changed since last open: %s -> %s. Hash recorded.",
                        previous.substr(0, 8), record.substr(0, 8)),
        ToastType::kInfo);
  }
}

void EditorManager::CreateNewSession() {
  if (session_coordinator_) {
    session_coordinator_->CreateNewSession();
    // Toast messages are now shown by SessionCoordinator
  }
}

void EditorManager::DuplicateCurrentSession() {
  if (session_coordinator_) {
    session_coordinator_->DuplicateCurrentSession();
  }
}

void EditorManager::CloseCurrentSession() {
  if (!session_coordinator_) {
    return;
  }

  if (!session_coordinator_->HasMultipleSessions()) {
    // Preserve the coordinator's existing warning without offering a
    // "Close Without Saving" action that cannot close the final session.
    session_coordinator_->CloseCurrentSession();
    return;
  }

  const size_t current_session_id = GetCurrentSessionId();
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kCloseSession, current_session_id,
           current_session_id})) {
    return;
  }

  session_coordinator_->CloseCurrentSession();
  RestoreCurrentRomIdentity();
}

void EditorManager::CloseRom() {
  if (!CanCloseRom()) {
    return;
  }
  const size_t session_id = GetCurrentSessionId();
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kCloseRom, session_id,
           session_id})) {
    return;
  }
  ExecutePendingUnsavedSessionAction(
      {PendingUnsavedSessionAction::Type::kCloseRom, session_id, session_id});
}

bool EditorManager::CanCloseRom() const {
  return session_coordinator_ != nullptr &&
         session_coordinator_->GetActiveRomSession() != nullptr;
}

bool EditorManager::CanRevertRom() const {
  if (!session_coordinator_) {
    return false;
  }
  const auto* session = session_coordinator_->GetActiveRomSession();
  return session != nullptr && session->rom.is_loaded() &&
         !session->rom.filename().empty();
}

absl::Status EditorManager::RevertRomToSaved() {
  if (!CanRevertRom()) {
    return absl::FailedPreconditionError("No ROM with a backing file is open");
  }
  const size_t session_id = GetCurrentSessionId();
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kRevertRom, session_id,
           session_id})) {
    return absl::OkStatus();  // Confirmation popup is now showing.
  }
  RETURN_IF_ERROR(RevertRomToSavedInternal());
  toast_manager_.Show("Reverted ROM to the saved file", ToastType::kSuccess);
  return absl::OkStatus();
}

absl::Status EditorManager::RevertRomToSavedInternal() {
  if (!CanRevertRom()) {
    return absl::FailedPreconditionError("No ROM with a backing file is open");
  }
  auto* session = session_coordinator_->GetActiveRomSession();
  // Graphics sheet drafts are held by the Graphics editor and are not rebuilt
  // by ReplaceActiveSessionRom. Refuse instead of leaving them stale.
  if (session->editors.HasPendingGraphicsChanges()) {
    return absl::FailedPreconditionError(
        "The Graphics editor has unsaved sheet edits; save or undo them "
        "before reverting");
  }

  const std::string backing_path = session->rom.filename();
  // Load into scratch storage first so a read failure leaves the live
  // session untouched. Resource labels are session work stored beside the
  // ROM, not ROM bytes, so keep the in-memory labels (as
  // DiscardPendingRomBackupRestore does).
  const project::ResourceLabelManager resource_labels =
      *session->rom.resource_label();
  Rom backing_rom;
  RETURN_IF_ERROR(rom_file_manager_.LoadRom(&backing_rom, backing_path));
  AdmitProjectSessionPageTile16(*session, &backing_rom);
  *backing_rom.resource_label() = resource_labels;
  RETURN_IF_ERROR(
      ReplaceActiveSessionRom(std::move(backing_rom), backing_path));

  // ReplaceActiveSessionRom may re-resolve the session pointer's contents but
  // not its identity; re-read it defensively.
  session = session_coordinator_->GetActiveRomSession();
  if (session != nullptr) {
    session->backup_restore_pending = false;
    session->rom.ClearDirty();
    if (SessionHasPendingRomWork(GetCurrentSessionIndex())) {
      return absl::DataLossError(absl::StrFormat(
          "ROM reloaded from disk, but the session still reports %s",
          DescribePendingUnsavedWork(GetCurrentSessionIndex())));
    }
  }
  return absl::OkStatus();
}

void EditorManager::RemoveSession(size_t index) {
  if (!session_coordinator_ ||
      !session_coordinator_->IsValidSessionIndex(index)) {
    return;
  }

  const size_t session_id = session_coordinator_->GetSessionId(index);
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kCloseSession, session_id,
           session_id})) {
    return;
  }

  session_coordinator_->RemoveSession(index);
  RestoreCurrentRomIdentity();
}

void EditorManager::Quit() {
  if (!MaybeGuardPendingSessionAction(
          {PendingUnsavedSessionAction::Type::kQuit, SIZE_MAX})) {
    return;
  }

  FlushActiveViewPrefs(*this);
  GetViewPrefsRuntimeMap().erase(this);
  quit_ = true;
}

bool EditorManager::HasPendingUnsavedSessionAction() const {
  return pending_unsaved_session_action_.has_value();
}

std::optional<size_t> EditorManager::ResolveSessionIndexById(
    size_t session_id) const {
  if (!session_coordinator_ || session_id == SIZE_MAX) {
    return std::nullopt;
  }

  for (size_t index = 0; index < session_coordinator_->GetTotalSessionCount();
       ++index) {
    if (session_coordinator_->GetSessionId(index) == session_id) {
      return index;
    }
  }
  return std::nullopt;
}

std::string EditorManager::GetPendingUnsavedSessionActionPrompt() const {
  if (!pending_unsaved_session_action_) {
    return "";
  }

  const auto& action = *pending_unsaved_session_action_;
  if (action.type == PendingUnsavedSessionAction::Type::kQuit) {
    return absl::StrFormat("%s\n\nQuitting now will discard them.",
                           DescribeAllPendingUnsavedWork());
  }

  const auto source_index = ResolveSessionIndexById(action.source_session_id);
  const std::string session_name =
      source_index.has_value()
          ? session_coordinator_->GetSessionDisplayName(*source_index)
          : "Closed Session";
  const std::string work = source_index.has_value()
                               ? DescribePendingUnsavedWork(*source_index)
                               : "unsaved work";

  switch (action.type) {
    case PendingUnsavedSessionAction::Type::kOpenRomDialog:
    case PendingUnsavedSessionAction::Type::kOpenRomOrProjectPath:
      return absl::StrFormat(
          "Session '%s' has %s. Opening another ROM or project will not save "
          "them automatically.",
          session_name, work);
    case PendingUnsavedSessionAction::Type::kOpenProjectDialog:
      return absl::StrFormat(
          "Session '%s' has %s. Opening another project will not save them "
          "automatically.",
          session_name, work);
    case PendingUnsavedSessionAction::Type::kSwitchSession:
      return absl::StrFormat(
          "Session '%s' has %s. Switching sessions will leave them behind in "
          "this session.",
          session_name, work);
    case PendingUnsavedSessionAction::Type::kCloseSession:
      return absl::StrFormat(
          "Session '%s' has %s. Closing it now will discard them.",
          session_name, work);
    case PendingUnsavedSessionAction::Type::kCloseRom:
      return absl::StrFormat(
          "Session '%s' has %s. Closing the ROM now will discard them.",
          session_name, work);
    case PendingUnsavedSessionAction::Type::kRevertRom:
      return absl::StrFormat(
          "Session '%s' has %s. Reverting reloads the ROM from disk and "
          "discards all unsaved ROM edits. This cannot be undone.",
          session_name, work);
    case PendingUnsavedSessionAction::Type::kQuit:
      break;
  }

  return "";
}

std::string EditorManager::GetPendingUnsavedSessionActionSaveLabel() const {
  if (!pending_unsaved_session_action_) {
    return "Save Work";
  }

  switch (pending_unsaved_session_action_->type) {
    case PendingUnsavedSessionAction::Type::kOpenRomDialog:
    case PendingUnsavedSessionAction::Type::kOpenRomOrProjectPath:
      return "Save Work & Open";
    case PendingUnsavedSessionAction::Type::kOpenProjectDialog:
      return "Save Work & Open Project";
    case PendingUnsavedSessionAction::Type::kSwitchSession:
      return "Save Work & Switch";
    case PendingUnsavedSessionAction::Type::kCloseSession:
      return "Save Work & Close";
    case PendingUnsavedSessionAction::Type::kCloseRom:
      return "Save Work & Close ROM";
    case PendingUnsavedSessionAction::Type::kRevertRom:
      // Saving and then reloading from disk is a no-op; the popup hides the
      // save button when this label is empty.
      return "";
    case PendingUnsavedSessionAction::Type::kQuit:
      return ModifiedSessionCount() == 1 ? "Save Work & Quit"
                                         : "Save Modified Work & Quit";
  }

  return "Save Work";
}

std::string EditorManager::GetPendingUnsavedSessionActionContinueLabel() const {
  if (!pending_unsaved_session_action_) {
    return "Continue";
  }

  switch (pending_unsaved_session_action_->type) {
    case PendingUnsavedSessionAction::Type::kOpenRomDialog:
    case PendingUnsavedSessionAction::Type::kOpenRomOrProjectPath:
      return "Open Without Saving";
    case PendingUnsavedSessionAction::Type::kOpenProjectDialog:
      return "Open Project Without Saving";
    case PendingUnsavedSessionAction::Type::kSwitchSession:
      return "Switch Without Saving";
    case PendingUnsavedSessionAction::Type::kCloseSession:
    case PendingUnsavedSessionAction::Type::kCloseRom:
      return "Close Without Saving";
    case PendingUnsavedSessionAction::Type::kRevertRom:
      return "Discard Edits & Revert";
    case PendingUnsavedSessionAction::Type::kQuit:
      return "Quit Without Saving";
  }

  return "Continue";
}

void EditorManager::ConfirmPendingUnsavedSessionActionSaveAndContinue() {
  if (!pending_unsaved_session_action_) {
    return;
  }

  const auto action = *pending_unsaved_session_action_;
  pending_unsaved_session_action_.reset();

  if (popup_manager_) {
    popup_manager_->Hide(PopupID::kUnsavedSessionChanges);
  }

  const size_t original_session_id = GetCurrentSessionId();
  auto save_modified_session = [this](size_t session_id) -> absl::Status {
    const auto session_index = ResolveSessionIndexById(session_id);
    if (!session_index.has_value()) {
      return absl::FailedPreconditionError(
          "The ROM session is no longer available");
    }
    if (!SessionHasPendingUnsavedWork(*session_index)) {
      return absl::OkStatus();
    }

    session_coordinator_->SwitchToSession(*session_index);
    if (GetCurrentSessionId() != session_id) {
      return absl::FailedPreconditionError(
          "The requested ROM session could not be activated before saving");
    }
    RETURN_IF_ERROR(SaveActiveProjectEditingWork());
    if (SessionHasPendingRomWork(*session_index)) {
      RETURN_IF_ERROR(SaveRom());
    }

    // A successful file write does not necessarily mean every pending editor
    // domain participated in the save. For example, dungeon palette saving is
    // user-configurable. Never execute a destructive follow-up while work that
    // the confirmation dialog promised to save is still pending.
    if (SessionHasPendingUnsavedWork(*session_index)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Save completed, but session still has %s",
                          DescribePendingUnsavedWork(*session_index)));
    }
    return absl::OkStatus();
  };

  absl::Status save_status = absl::OkStatus();
  if (action.type == PendingUnsavedSessionAction::Type::kQuit) {
    if (session_coordinator_) {
      std::vector<size_t> session_ids;
      session_ids.reserve(session_coordinator_->GetTotalSessionCount());
      for (size_t i = 0; i < session_coordinator_->GetTotalSessionCount();
           ++i) {
        session_ids.push_back(session_coordinator_->GetSessionId(i));
      }
      for (const size_t session_id : session_ids) {
        save_status = save_modified_session(session_id);
        if (!save_status.ok()) {
          break;
        }
      }
    }
  } else {
    save_status = save_modified_session(action.source_session_id);
  }

  if (!save_status.ok()) {
    const bool resumable_confirmation = absl::IsCancelled(save_status) &&
                                        HasPendingRomSaveConfirmation() &&
                                        PendingRomSaveMatchesActiveSession();
    const auto original_session_index =
        ResolveSessionIndexById(original_session_id);
    if (!resumable_confirmation && original_session_index.has_value()) {
      session_coordinator_->SwitchToSession(*original_session_index);
    }

    if (absl::IsCancelled(save_status)) {
      toast_manager_.Show("Save paused. Finish saving, then retry your action.",
                          ToastType::kInfo);
    } else {
      toast_manager_.Show(
          absl::StrFormat("Failed to save before continuing: %s",
                          save_status.message()),
          ToastType::kError);
    }
    return;
  }

  // Saving an inactive close target temporarily activates that session. Put
  // the original session back before compacting the target index so the same
  // stable session remains active after the close.
  if (action.type == PendingUnsavedSessionAction::Type::kCloseSession &&
      original_session_id != action.target_session_id) {
    const auto original_session_index =
        ResolveSessionIndexById(original_session_id);
    if (original_session_index.has_value()) {
      session_coordinator_->SwitchToSession(*original_session_index);
      if (GetCurrentSessionId() != original_session_id) {
        toast_manager_.Show(
            "Session saved, but the original ROM session could not be "
            "restored. Close was cancelled.",
            ToastType::kError);
        return;
      }
    }
  }

  ExecutePendingUnsavedSessionAction(action);
}

void EditorManager::ConfirmPendingUnsavedSessionActionDiscardAndContinue() {
  if (!pending_unsaved_session_action_) {
    return;
  }

  const auto action = *pending_unsaved_session_action_;
  pending_unsaved_session_action_.reset();
  if (popup_manager_) {
    popup_manager_->Hide(PopupID::kUnsavedSessionChanges);
  }
  ExecutePendingUnsavedSessionAction(action);
}

void EditorManager::CancelPendingUnsavedSessionAction() {
  pending_unsaved_session_action_.reset();
  if (popup_manager_) {
    popup_manager_->Hide(PopupID::kUnsavedSessionChanges);
  }
}

bool EditorManager::MaybeGuardPendingSessionAction(
    PendingUnsavedSessionAction action) {
  CaptureActiveProjectEditingState();
  const auto source_index = ResolveSessionIndexById(action.source_session_id);
  bool has_pending_work = false;
  if (action.type == PendingUnsavedSessionAction::Type::kQuit) {
    has_pending_work = HasAnySessionPendingUnsavedWork();
  } else if (action.type == PendingUnsavedSessionAction::Type::kRevertRom) {
    // Revert only discards ROM-side work; project drafts survive it.
    has_pending_work =
        source_index.has_value() && SessionHasPendingRomWork(*source_index);
  } else {
    has_pending_work =
        source_index.has_value() && SessionHasPendingUnsavedWork(*source_index);
  }
  if (!has_pending_work) {
    return true;
  }

  pending_unsaved_session_action_ = std::move(action);
  if (popup_manager_) {
    popup_manager_->Show(PopupID::kUnsavedSessionChanges);
  }
  return false;
}

void EditorManager::ExecutePendingUnsavedSessionAction(
    const PendingUnsavedSessionAction& action) {
  switch (action.type) {
    case PendingUnsavedSessionAction::Type::kOpenRomDialog: {
      auto status = LoadRomInternal();
      if (!status.ok()) {
        toast_manager_.Show(
            absl::StrFormat("Failed to load ROM: %s", status.message()),
            ToastType::kError);
      }
      break;
    }
    case PendingUnsavedSessionAction::Type::kOpenRomOrProjectPath: {
      auto status = OpenRomOrProjectInternal(
          action.path, /*allow_dialogs=*/true, action.load_options_prompt);
      if (!status.ok()) {
        toast_manager_.Show(absl::StrFormat("Failed to open ROM / project: %s",
                                            status.message()),
                            ToastType::kError);
      }
      break;
    }
    case PendingUnsavedSessionAction::Type::kOpenProjectDialog: {
      auto status = OpenProjectInternal();
      if (!status.ok()) {
        toast_manager_.Show(
            absl::StrFormat("Failed to open project: %s", status.message()),
            ToastType::kError);
      }
      break;
    }
    case PendingUnsavedSessionAction::Type::kSwitchSession:
      if (session_coordinator_) {
        const auto target_index =
            ResolveSessionIndexById(action.target_session_id);
        if (target_index.has_value()) {
          session_coordinator_->SwitchToSession(*target_index);
        }
      }
      break;
    case PendingUnsavedSessionAction::Type::kCloseSession:
      if (session_coordinator_) {
        const auto target_index =
            ResolveSessionIndexById(action.target_session_id);
        if (target_index.has_value()) {
          session_coordinator_->RemoveSession(*target_index);
          RestoreCurrentRomIdentity();
        }
      }
      break;
    case PendingUnsavedSessionAction::Type::kCloseRom:
      if (session_coordinator_) {
        const auto target_index =
            ResolveSessionIndexById(action.target_session_id);
        if (target_index.has_value()) {
          session_coordinator_->CloseSessionAllowingEmpty(*target_index);
          RestoreCurrentRomIdentity();
        }
      }
      break;
    case PendingUnsavedSessionAction::Type::kRevertRom: {
      const auto target_index =
          ResolveSessionIndexById(action.target_session_id);
      if (!target_index.has_value()) {
        break;
      }
      if (session_coordinator_ &&
          *target_index != session_coordinator_->GetActiveSessionIndex()) {
        session_coordinator_->SwitchToSession(*target_index);
      }
      if (GetCurrentSessionId() != action.target_session_id) {
        toast_manager_.Show(
            "Revert cancelled: the requested ROM session could not be "
            "activated",
            ToastType::kError);
        break;
      }
      auto status = RevertRomToSavedInternal();
      if (status.ok()) {
        toast_manager_.Show("Reverted ROM to the saved file",
                            ToastType::kSuccess);
      } else {
        toast_manager_.Show(
            absl::StrFormat("Revert failed: %s", status.message()),
            ToastType::kError, 6.0f);
      }
      break;
    }
    case PendingUnsavedSessionAction::Type::kQuit:
      quit_ = true;
      break;
  }
}

bool EditorManager::SessionHasPendingUnsavedWork(size_t session_index) const {
  if (!session_coordinator_ ||
      !session_coordinator_->IsValidSessionIndex(session_index)) {
    return false;
  }

  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(session_index));
  return session != nullptr &&
         (SessionHasPendingRomWork(session_index) ||
          session->editors.HasPendingSpriteChanges() ||
          session->editors.HasPendingScreenFileChanges() ||
          session->project_dirty ||
          session->editors.HasPendingProjectDraftChanges() ||
          (session->project_file_editor_state.initialized &&
           session->project_file_editor_state.modified));
}

bool HasPendingRomModelChanges(const RomSession& session) {
  const auto* dungeon = static_cast<const DungeonEditorV2*>(
      session.editors.GetExistingEditor(EditorType::kDungeon));
  return (dungeon && dungeon->HasPendingDungeonChanges()) ||
         HasPendingRomModelChangesOutsideDungeon(session);
}

bool HasPendingRomModelChangesOutsideDungeon(const RomSession& session) {
  const auto* graphics = static_cast<const GraphicsEditor*>(
      session.editors.GetExistingEditor(EditorType::kGraphics));
  const auto* message = static_cast<const MessageEditor*>(
      session.editors.GetExistingEditor(EditorType::kMessage));
  const auto* overworld = static_cast<const OverworldEditor*>(
      session.editors.GetExistingEditor(EditorType::kOverworld));
  return (graphics && graphics->HasPendingRomGraphicsChanges()) ||
         (message && message->HasPendingMessageChanges()) ||
         session.HasPendingGfxGroupChanges() ||
         session.editors.HasPendingScreenChanges() ||
         (overworld && (overworld->HasPendingNativeSpriteChanges() ||
                        overworld->HasPendingNativeEndpointChanges() ||
                        overworld->HasPendingNativeItemChanges())) ||
         gfx::PaletteManager::Get().HasUnsavedChanges(&session.game_data);
}

bool EditorManager::SessionHasPendingRomWork(size_t session_index) const {
  const auto* session =
      session_coordinator_
          ? static_cast<const RomSession*>(
                session_coordinator_->GetSession(session_index))
          : nullptr;
  return session && ((session->rom.is_loaded() && session->rom.dirty()) ||
                     HasPendingRomModelChanges(*session));
}

bool EditorManager::HasAnySessionPendingUnsavedWork() const {
  return ModifiedSessionCount() > 0;
}

bool EditorManager::HasPendingDungeonChangesForSession(
    size_t session_index) const {
  if (!session_coordinator_ ||
      !session_coordinator_->IsValidSessionIndex(session_index)) {
    return false;
  }

  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(session_index));
  if (!session) {
    return false;
  }

  if (auto* dungeon_editor =
          session->editors.GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)) {
    return dungeon_editor->HasPendingDungeonChanges();
  }
  return false;
}

int EditorManager::PendingDungeonRoomCountForSession(
    size_t session_index) const {
  if (!session_coordinator_ ||
      !session_coordinator_->IsValidSessionIndex(session_index)) {
    return 0;
  }

  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(session_index));
  if (!session) {
    return 0;
  }

  if (auto* dungeon_editor =
          session->editors.GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)) {
    return dungeon_editor->PendingRoomCount();
  }
  return 0;
}

size_t EditorManager::PendingPaletteColorCountForSession(
    size_t session_index) const {
  if (!session_coordinator_ ||
      !session_coordinator_->IsValidSessionIndex(session_index)) {
    return 0;
  }

  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(session_index));
  return session != nullptr ? gfx::PaletteManager::Get().GetModifiedColorCount(
                                  &session->game_data)
                            : 0;
}

int EditorManager::ModifiedSessionCount() const {
  if (!session_coordinator_) {
    return 0;
  }

  int count = 0;
  for (size_t i = 0; i < session_coordinator_->GetTotalSessionCount(); ++i) {
    if (SessionHasPendingUnsavedWork(i)) {
      ++count;
    }
  }
  return count;
}

std::string EditorManager::DescribePendingUnsavedWork(
    size_t session_index) const {
  if (!session_coordinator_ ||
      !session_coordinator_->IsValidSessionIndex(session_index)) {
    return "unsaved work";
  }

  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(session_index));
  const bool rom_dirty =
      session != nullptr && session->rom.is_loaded() && session->rom.dirty();
  const bool pending_dungeon_changes =
      HasPendingDungeonChangesForSession(session_index);
  const bool pending_sprite_changes =
      session != nullptr && session->editors.HasPendingSpriteChanges();
  const bool pending_graphics_changes =
      session != nullptr && session->editors.HasPendingGraphicsChanges();
  const bool pending_gfx_group_changes =
      session != nullptr && session->HasPendingGfxGroupChanges();
  const bool pending_screen_changes =
      session != nullptr && session->editors.HasPendingScreenChanges();
  const bool pending_screen_file_changes =
      session != nullptr && session->editors.HasPendingScreenFileChanges();
  const int pending_rooms = PendingDungeonRoomCountForSession(session_index);
  const size_t pending_palette_colors =
      PendingPaletteColorCountForSession(session_index);
  const bool project_dirty = session != nullptr && session->project_dirty;
  const bool project_editor_draft =
      session != nullptr && session->editors.HasPendingProjectDraftChanges();
  const bool project_file_dirty =
      session != nullptr && session->project_file_editor_state.initialized &&
      session->project_file_editor_state.modified;

  std::vector<std::string> work;
  if (pending_rooms > 0) {
    work.push_back(absl::StrFormat("%d unapplied dungeon room%s", pending_rooms,
                                   pending_rooms == 1 ? "" : "s"));
  } else if (pending_dungeon_changes) {
    work.emplace_back("unapplied dungeon metadata");
  }
  if (pending_palette_colors > 0) {
    work.push_back(absl::StrFormat("%zu unapplied palette color%s",
                                   pending_palette_colors,
                                   pending_palette_colors == 1 ? "" : "s"));
  }
  if (pending_sprite_changes)
    work.emplace_back("unsaved sprite assets");
  if (pending_graphics_changes) {
    work.emplace_back("unapplied graphics sheet edits");
  }
  if (pending_gfx_group_changes) {
    work.emplace_back("unsaved blockset/spriteset (gfx group) edits");
  }
  if (pending_screen_changes) {
    work.emplace_back("unapplied Screen Editor edits");
  }
  if (pending_screen_file_changes) {
    work.emplace_back("an unsaved dungeon map GFX BIN");
  }
  if (rom_dirty) {
    work.emplace_back("unsaved ROM-buffer changes");
  }
  if (project_dirty) {
    work.emplace_back("unsaved project settings");
  }
  if (project_editor_draft) {
    work.emplace_back("an uncommitted project editor draft");
  }
  if (project_file_dirty) {
    work.emplace_back("an unsaved project-file draft");
  }
  return work.empty() ? "unsaved work" : absl::StrJoin(work, " and ");
}

std::string EditorManager::CompactPendingUnsavedWorkLabel(
    size_t session_index) const {
  if (!session_coordinator_ ||
      !session_coordinator_->IsValidSessionIndex(session_index)) {
    return {};
  }

  auto* session =
      static_cast<RomSession*>(session_coordinator_->GetSession(session_index));
  const bool rom_dirty =
      session != nullptr && session->rom.is_loaded() && session->rom.dirty();
  const bool pending_dungeon_changes =
      HasPendingDungeonChangesForSession(session_index);
  const bool pending_sprite_changes =
      session != nullptr && session->editors.HasPendingSpriteChanges();
  const bool pending_graphics_changes =
      session != nullptr && session->editors.HasPendingGraphicsChanges();
  const bool pending_gfx_group_changes =
      session != nullptr && session->HasPendingGfxGroupChanges();
  const bool pending_screen_changes =
      session != nullptr && session->editors.HasPendingScreenChanges();
  const bool pending_screen_file_changes =
      session != nullptr && session->editors.HasPendingScreenFileChanges();
  const int pending_rooms = PendingDungeonRoomCountForSession(session_index);
  const size_t pending_palette_colors =
      PendingPaletteColorCountForSession(session_index);
  const bool project_dirty = session != nullptr && session->project_dirty;
  const bool project_editor_draft =
      session != nullptr && session->editors.HasPendingProjectDraftChanges();
  const bool project_file_dirty =
      session != nullptr && session->project_file_editor_state.initialized &&
      session->project_file_editor_state.modified;

  std::vector<std::string> tags;
  if (pending_rooms > 0) {
    tags.push_back("Rooms");
  } else if (pending_dungeon_changes) {
    tags.push_back("Dungeon");
  }
  if (pending_palette_colors > 0) {
    tags.push_back("Palette");
  }
  if (pending_sprite_changes)
    tags.emplace_back("Sprites");
  if (pending_graphics_changes) {
    tags.push_back("Gfx");
  }
  if (pending_gfx_group_changes) {
    tags.push_back("GfxGroups");
  }
  if (pending_screen_changes || pending_screen_file_changes) {
    tags.push_back("Screen");
  }
  if (rom_dirty) {
    tags.push_back("ROM");
  }
  if (project_dirty || project_editor_draft || project_file_dirty) {
    tags.push_back("Project");
  }
  return absl::StrJoin(tags, "+");
}

std::string EditorManager::DescribeAllPendingUnsavedWork() const {
  const int modified_sessions = ModifiedSessionCount();
  if (modified_sessions <= 0) {
    return "No sessions have unsaved work.";
  }

  if (modified_sessions == 1 && session_coordinator_) {
    for (size_t i = 0; i < session_coordinator_->GetTotalSessionCount(); ++i) {
      if (SessionHasPendingUnsavedWork(i)) {
        return absl::StrFormat("Session '%s' has %s.",
                               session_coordinator_->GetSessionDisplayName(i),
                               DescribePendingUnsavedWork(i));
      }
    }
  }

  return absl::StrFormat(
      "%d sessions have unsaved ROM, graphics, screen, dungeon, palette, or "
      "project work.",
      modified_sessions);
}

size_t EditorManager::GetCurrentSessionIndex() const {
  return session_coordinator_ ? session_coordinator_->GetActiveSessionIndex()
                              : 0;
}

EditorManager::UiSyncState EditorManager::GetUiSyncStateSnapshot() const {
  UiSyncState state;
  state.frame_id = ui_sync_frame_id_.load(std::memory_order_relaxed);

  int pending_editor =
      pending_editor_deferred_actions_.load(std::memory_order_relaxed);
  if (pending_editor < 0) {
    pending_editor = 0;
  }
  state.pending_editor_actions = pending_editor;

  int pending_layout = layout_coordinator_.PendingDeferredActionCount();
  if (pending_layout < 0) {
    pending_layout = 0;
  }
  state.pending_layout_actions = pending_layout;
  state.layout_rebuild_pending =
      layout_manager_ ? layout_manager_->IsRebuildRequested() : false;
  return state;
}

size_t EditorManager::GetActiveSessionCount() const {
  return session_coordinator_ ? session_coordinator_->GetActiveSessionCount()
                              : 0;
}

std::string EditorManager::GenerateUniqueEditorTitle(
    EditorType type, size_t session_index) const {
  const char* base_name = kEditorNames[static_cast<int>(type)];
  return session_coordinator_ ? session_coordinator_->GenerateUniqueEditorTitle(
                                    base_name, session_index)
                              : std::string(base_name);
}

bool EditorManager::HasDuplicateSession(const std::string& filepath) {
  return session_coordinator_ &&
         session_coordinator_->HasDuplicateSession(filepath);
}

namespace {

bool ShouldSkipSessionRestoreForTestRunner(
    const std::filesystem::path& override_path) {
  if (!override_path.empty()) {
    return false;
  }
  if (const char* env = std::getenv("YAZE_SESSION_RESTORE_PATH");
      env != nullptr && *env != '\0') {
    return false;
  }
  const char* docs_env = std::getenv("YAZE_USER_DOCUMENTS_DIR");
  if (docs_env == nullptr || *docs_env == '\0') {
    return false;
  }
#ifndef _WIN32
  if (const struct passwd* pw = getpwuid(getuid());
      pw != nullptr && pw->pw_dir != nullptr) {
    const char* home = std::getenv("HOME");
    if (home == nullptr || *home == '\0' ||
        std::filesystem::path(home).lexically_normal() ==
            std::filesystem::path(pw->pw_dir).lexically_normal()) {
      return true;
    }
  }
  return false;
#else
  return true;
#endif
}

bool TargetsMatchSession(const std::string& lhs, const std::string& rhs) {
  if (lhs.empty() || rhs.empty()) {
    return false;
  }
  if (SessionCoordinator::PathsReferToSameBackingFile(lhs, rhs)) {
    return true;
  }
  const std::string lhs_proj =
      project::ProjectFileForPath(lhs).lexically_normal().string();
  const std::string rhs_proj =
      project::ProjectFileForPath(rhs).lexically_normal().string();
  return SessionCoordinator::PathsReferToSameBackingFile(lhs_proj, rhs_proj);
}

bool SessionMatchesTargetList(
    const std::string& target,
    const std::vector<SessionRestoreState::SessionEntry>& entries) {
  for (const auto& entry : entries) {
    if (TargetsMatchSession(target, entry.project_path) ||
        TargetsMatchSession(target, entry.rom_path)) {
      return true;
    }
  }
  return false;
}

bool WasSessionRestoreOverriddenByCliFlags(
    const std::string& rom_file, const std::string& startup_editor,
    const std::vector<std::string>& open_panels, int jump_to_room,
    const std::vector<int>& jump_to_rooms, int jump_to_map, bool headless,
    bool service_mode, const SessionRestoreState& state) {
  if (headless || service_mode) {
    return true;
  }
  if (!open_panels.empty() || !jump_to_rooms.empty() || jump_to_map >= 0) {
    return true;
  }
  if (jump_to_room >= 0) {
    if (state.relaunch_room < 0 || jump_to_room != state.relaunch_room) {
      return true;
    }
  }
  if (!startup_editor.empty()) {
    const std::string lower_cli = absl::AsciiStrToLower(startup_editor);
    const std::string lower_saved =
        absl::AsciiStrToLower(state.active_editor_type);
    const std::optional<EditorType> cli_type =
        ParseEditorTypeFromString(startup_editor);
    const std::optional<EditorType> saved_type =
        ParseEditorTypeFromString(state.active_editor_type);
    const bool same_resolved_type =
        cli_type.has_value() && saved_type.has_value() &&
        *cli_type != EditorType::kUnknown && *cli_type == *saved_type;
    const bool matches_saved = same_resolved_type || (!lower_saved.empty() &&
                                                      lower_cli == lower_saved);
    const bool is_relaunch_dungeon =
        (lower_cli == "dungeon" || cli_type == EditorType::kDungeon) &&
        (state.relaunch_room >= 0 ||
         (!state.relaunch_project_path.empty() &&
          TargetsMatchSession(rom_file, state.relaunch_project_path)));
    if (!matches_saved && !is_relaunch_dungeon) {
      return true;
    }
  }
  if (!rom_file.empty() &&
      !TargetsMatchSession(rom_file, state.relaunch_project_path) &&
      !SessionMatchesTargetList(rom_file, state.sessions)) {
    if (!state.relaunch_project_path.empty()) {
      return true;
    }
    const std::string global_last = project::ReadGlobalLastProjectPath();
    if (global_last.empty() || !TargetsMatchSession(rom_file, global_last)) {
      return true;
    }
  }
  return false;
}

}  // namespace

std::filesystem::path EditorManager::ResolveSessionRestorePath() const {
  if (!session_restore_path_override_.empty()) {
    return session_restore_path_override_;
  }
  return SessionRestoreState::DefaultPath();
}

SessionRestoreState EditorManager::CaptureSessionRestoreState() {
  FlushActiveViewPrefs(*this);

  SessionRestoreState state;
  state.auto_reload_clean_on_external_change =
      auto_reload_clean_on_external_change_;
  state.has_auto_reload_clean_on_external_change = true;

  CaptureActiveProjectContext();

  if (session_coordinator_) {
    const size_t total = session_coordinator_->GetTotalSessionCount();
    const size_t active_idx = GetCurrentSessionIndex();
    for (size_t i = 0; i < total; ++i) {
      auto* session =
          static_cast<RomSession*>(session_coordinator_->GetSession(i));
      if (!session) {
        continue;
      }
      const auto* project =
          IsCurrentProjectContextOwnedBySession(session->session_id())
              ? &current_project_
              : (session->project_context.has_value()
                     ? &*session->project_context
                     : nullptr);
      SessionRestoreState::SessionEntry entry;
      if (project != nullptr && project->project_opened() &&
          !project->filepath.empty()) {
        std::error_code ec;
        const std::string target =
            project::CanonicalProjectOpenTarget(project->filepath);
        const auto abs = std::filesystem::absolute(target, ec);
        entry.project_path = ec ? target : abs.lexically_normal().string();
      }
      if (session->rom.is_loaded() && !session->rom.filename().empty()) {
        std::error_code ec;
        const auto abs = std::filesystem::absolute(session->rom.filename(), ec);
        entry.rom_path =
            ec ? session->rom.filename() : abs.lexically_normal().string();
      }
      if (entry.project_path.empty() && entry.rom_path.empty()) {
        continue;
      }
      if (i == active_idx) {
        state.active_session_index = state.sessions.size();
      }
      state.sessions.push_back(std::move(entry));
    }
  }

  if (state.active_session_index >= state.sessions.size()) {
    state.active_session_index = 0;
  }

  if (current_editor_ != nullptr &&
      current_editor_->type() != EditorType::kUnknown) {
    state.active_editor_type =
        EditorRegistry::GetEditorName(current_editor_->type());
  } else {
    const std::string active_cat = window_manager_.GetActiveCategory();
    if (!active_cat.empty() &&
        active_cat != WorkspaceWindowManager::kDashboardCategory) {
      const EditorType cat_type =
          EditorRegistry::GetEditorTypeFromCategory(active_cat);
      if (cat_type != EditorType::kUnknown) {
        state.active_editor_type = EditorRegistry::GetEditorName(cat_type);
      }
    }
  }

  const auto* active_session = session_coordinator_
                                   ? session_coordinator_->GetActiveRomSession()
                                   : nullptr;
  auto& rt = EnsureViewPrefsLoaded(this);

  if (right_drawer_manager_ != nullptr) {
    const auto active_drawer = right_drawer_manager_->GetActiveDrawer();
    if (active_drawer != RightDrawerManager::DrawerType::kNone) {
      state.active_right_drawer_tab = RightDrawerTabId(active_drawer);
    }
  }

  for (const auto& [panel_id, scroll_y] : rt.pending_panel_scroll_y) {
    if (!panel_id.empty() &&
        SessionRestoreState::IsValidScrollOffset(scroll_y)) {
      state.panel_scroll_y[panel_id] = scroll_y;
    }
  }
  for (const auto& [panel_id, filter_text] : rt.pending_panel_filters) {
    if (!panel_id.empty()) {
      state.panel_filters[panel_id] = filter_text;
    }
  }

  if (active_session != nullptr && ImGui::GetCurrentContext() != nullptr) {
    const size_t active_sid = active_session->session_id();
    for (const std::string& panel_id :
         window_manager_.GetWindowsInSession(active_sid)) {
      if (ImGuiWindow* win =
              FindPanelImGuiWindow(window_manager_, active_sid, panel_id)) {
        if (SessionRestoreState::IsValidScrollOffset(win->Scroll.y) &&
            win->Scroll.y > 0.0f) {
          state.panel_scroll_y[panel_id] = win->Scroll.y;
        } else {
          state.panel_scroll_y.erase(panel_id);
        }
      }
    }
  }

  if (auto* editors = GetCurrentEditorSet();
      editors != nullptr && active_session != nullptr) {
    const size_t dungeon_idx = EditorTypeIndex(EditorType::kDungeon);
    if (dungeon_idx < active_session->editor_assets_loaded.size() &&
        active_session->editor_assets_loaded[dungeon_idx]) {
      if (auto* dungeon = static_cast<DungeonEditorV2*>(
              editors->GetExistingEditor(EditorType::kDungeon))) {
        const auto snap = dungeon->CaptureRoomViewportSnapshot();
        state.dungeon_viewport.rooms = snap.rooms;
        state.dungeon_viewport.primary_room = snap.primary_room;
        state.dungeon_viewport.was_workbench = snap.was_workbench;
        state.dungeon_viewport.has_focused_standalone =
            snap.has_focused_standalone;
        state.dungeon_viewport.zoom_scales = snap.zoom_scales;
        state.dungeon_viewport.has_snapshot = true;
      }
    }
    const size_t ow_idx = EditorTypeIndex(EditorType::kOverworld);
    if (ow_idx < active_session->editor_assets_loaded.size() &&
        active_session->editor_assets_loaded[ow_idx]) {
      if (auto* overworld = static_cast<OverworldEditor*>(
              editors->GetExistingEditor(EditorType::kOverworld))) {
        const auto snap = overworld->CaptureViewportSnapshot();
        state.overworld_viewport.current_map = snap.current_map;
        state.overworld_viewport.current_world = snap.current_world;
        state.overworld_viewport.map_pinned = snap.map_pinned;
        state.overworld_viewport.scrolling_x = snap.scrolling.x;
        state.overworld_viewport.scrolling_y = snap.scrolling.y;
        state.overworld_viewport.global_scale = snap.global_scale;
        state.overworld_viewport.has_snapshot = true;

        const Tile16UsageFilter usage_filter = overworld->tile16_usage_filter();
        if (usage_filter != Tile16UsageFilter::kAll) {
          state.panel_filters[kOverworldTile16UsageFilterKey] =
              Tile16UsageFilterToString(usage_filter);
        } else {
          state.panel_filters.erase(kOverworldTile16UsageFilterKey);
        }
      }
    }
  }

  return state;
}

void EditorManager::ApplyDungeonViewportSnapshot(
    const SessionRestoreState::DungeonViewport& snapshot) {
  if (!snapshot.has_snapshot) {
    return;
  }
  auto* editors = GetCurrentEditorSet();
  auto* dungeon = editors
                      ? static_cast<DungeonEditorV2*>(
                            editors->GetExistingEditor(EditorType::kDungeon))
                      : nullptr;
  if (!dungeon) {
    return;
  }
  DungeonEditorV2::RoomViewportZoomSnapshot native_snap;
  native_snap.rooms = snapshot.rooms;
  native_snap.primary_room = snapshot.primary_room;
  native_snap.was_workbench = snapshot.was_workbench;
  native_snap.has_focused_standalone = snapshot.has_focused_standalone;
  native_snap.zoom_scales = snapshot.zoom_scales;
  dungeon->RestoreRoomViewportSnapshot(native_snap);
  if (snapshot.was_workbench && snapshot.primary_room >= 0) {
    dungeon->SetWorkbenchWorkflowMode(true, /*show_toast=*/false);
    dungeon->SelectWorkspaceRoom(snapshot.primary_room);
  } else if (!snapshot.was_workbench && snapshot.rooms.empty() &&
             snapshot.primary_room >= 0) {
    dungeon->SelectWorkspaceRoom(snapshot.primary_room);
  }
}

void EditorManager::ApplyOverworldViewportSnapshot(
    const SessionRestoreState::OverworldViewport& snapshot) {
  if (!snapshot.has_snapshot) {
    return;
  }
  auto* editors = GetCurrentEditorSet();
  auto* overworld =
      editors ? static_cast<OverworldEditor*>(
                    editors->GetExistingEditor(EditorType::kOverworld))
              : nullptr;
  if (!overworld) {
    return;
  }
  OverworldEditor::ViewportSnapshot native_snap;
  native_snap.current_map = snapshot.current_map;
  native_snap.current_world = snapshot.current_world;
  native_snap.map_pinned = snapshot.map_pinned;
  native_snap.scrolling = ImVec2(snapshot.scrolling_x, snapshot.scrolling_y);
  native_snap.global_scale = snapshot.global_scale;
  overworld->RestoreViewportSnapshot(native_snap);
}

void EditorManager::ApplyPendingSessionRestoreViewport(RomSession* session,
                                                       EditorType type) {
  if (!session) {
    return;
  }
  const size_t sid = session->session_id();
  auto& rt = EnsureViewPrefsLoaded(this);
  if (type == EditorType::kDungeon) {
    auto it = pending_dungeon_viewport_restores_.find(sid);
    if (it != pending_dungeon_viewport_restores_.end()) {
      const auto snapshot = std::move(it->second);
      pending_dungeon_viewport_restores_.erase(it);
      if (GetCurrentSessionId() == sid) {
        ApplyDungeonViewportSnapshot(snapshot);
        if (!snapshot.zoom_scales.empty()) {
          rt.sessions[sid].suppress_dungeon_apply = true;
        }
      }
    }
    if (rt.enabled) {
      ApplyViewPrefsToDungeon(*this, rt, rt.sessions[sid], session,
                              /*explicit_editor_load=*/true);
      ObserveSessionViewPrefs(*this, rt, session, /*sync_baseline_only=*/true);
    }
  } else if (type == EditorType::kOverworld) {
    auto it = pending_overworld_viewport_restores_.find(sid);
    if (it != pending_overworld_viewport_restores_.end()) {
      const auto snapshot = std::move(it->second);
      pending_overworld_viewport_restores_.erase(it);
      if (GetCurrentSessionId() == sid) {
        ApplyOverworldViewportSnapshot(snapshot);
        if (snapshot.has_snapshot) {
          rt.sessions[sid].suppress_overworld_apply = true;
        }
      }
    }
    if (rt.enabled) {
      ApplyViewPrefsToOverworld(*this, rt, rt.sessions[sid], session);
      ObserveSessionViewPrefs(*this, rt, session, /*sync_baseline_only=*/true);
    }
    ApplyPendingPanelFilters(rt, session);
  } else if (type == EditorType::kGraphics) {
    if (rt.enabled) {
      ApplyViewPrefsToGraphics(*this, rt, rt.sessions[sid], session);
      ObserveSessionViewPrefs(*this, rt, session, /*sync_baseline_only=*/true);
    }
  }
}

void EditorManager::RestoreSessionStateOnStartup(
    const StartupRestoreContext& context) {
  auto& rt = EnsureViewPrefsLoaded(this);
  absl::Cleanup apply_view_prefs_on_return = [this, &context, &rt]() {
    if (!rt.enabled || context.headless || context.service_mode) {
      return;
    }
    if (session_coordinator_) {
      if (auto* session = session_coordinator_->GetActiveRomSession()) {
        ApplyViewPrefsToSession(*this, rt, session);
        ObserveSessionViewPrefs(*this, rt, session,
                                /*sync_baseline_only=*/true);
      }
    }
  };

  if (ShouldSkipSessionRestoreForTestRunner(session_restore_path_override_)) {
    return;
  }
  const std::filesystem::path restore_path = ResolveSessionRestorePath();
  if (!SessionRestoreState::Exists(restore_path)) {
    return;
  }
  auto state_or = SessionRestoreState::Load(restore_path);
  if (!state_or.ok()) {
    LOG_WARN("EditorManager", "Ignoring malformed session restore file %s: %s",
             restore_path.string().c_str(),
             std::string(state_or.status().message()).c_str());
    (void)SessionRestoreState::Delete(restore_path);
    return;
  }
  const SessionRestoreState state = std::move(*state_or);
  if (WasSessionRestoreOverriddenByCliFlags(
          context.rom_file, context.startup_editor, context.open_panels,
          context.jump_to_room, context.jump_to_rooms, context.jump_to_map,
          context.headless, context.service_mode, state)) {
    LOG_INFO("EditorManager",
             "Skipping session restore from %s due to CLI flags",
             restore_path.string().c_str());
    return;
  }

  // Delete the one-shot restore file once committed so any failure during
  // session open cannot loop on subsequent launches.
  absl::Cleanup delete_restore_file = [&restore_path]() {
    if (const auto del = SessionRestoreState::Delete(restore_path); !del.ok()) {
      LOG_WARN("EditorManager", "Failed to delete session restore file %s: %s",
               restore_path.string().c_str(),
               std::string(del.message()).c_str());
    }
  };

  auto find_matching_session_id =
      [this](const SessionRestoreState::SessionEntry& entry)
      -> std::optional<size_t> {
    if (!session_coordinator_) {
      return std::nullopt;
    }
    const size_t total = session_coordinator_->GetTotalSessionCount();
    for (size_t i = 0; i < total; ++i) {
      auto* session =
          static_cast<RomSession*>(session_coordinator_->GetSession(i));
      if (!session || !session->rom.is_loaded()) {
        continue;
      }
      const auto* project =
          IsCurrentProjectContextOwnedBySession(session->session_id())
              ? &current_project_
              : (session->project_context.has_value()
                     ? &*session->project_context
                     : nullptr);
      const bool proj_match =
          project != nullptr && project->project_opened() &&
          TargetsMatchSession(entry.project_path, project->filepath);
      const bool rom_match =
          TargetsMatchSession(entry.rom_path, session->rom.filename()) ||
          TargetsMatchSession(entry.rom_path, session->filepath);
      if (proj_match || rom_match) {
        return session->session_id();
      }
    }
    return std::nullopt;
  };

  std::optional<size_t> auto_opened_initial_session_id;
  if (session_coordinator_ &&
      session_coordinator_->GetTotalSessionCount() == 1 &&
      state.relaunch_project_path.empty() && !state.sessions.empty() &&
      !context.rom_file.empty() &&
      !SessionMatchesTargetList(context.rom_file, state.sessions) &&
      !SessionHasPendingUnsavedWork(0)) {
    auto_opened_initial_session_id = session_coordinator_->GetSessionId(0);
  }

  std::vector<std::optional<size_t>> restored_session_ids(
      state.sessions.size());
  bool any_restored = false;
  for (size_t i = 0; i < state.sessions.size(); ++i) {
    const auto& entry = state.sessions[i];
    if (auto existing_id = find_matching_session_id(entry);
        existing_id.has_value()) {
      restored_session_ids[i] = *existing_id;
      any_restored = true;
      continue;
    }
    std::string open_target =
        !entry.project_path.empty() ? entry.project_path : entry.rom_path;
    if (open_target.empty()) {
      continue;
    }
    std::error_code ec;
    if (!std::filesystem::exists(open_target, ec) || ec) {
      LOG_WARN("EditorManager", "Session restore target no longer exists: %s",
               open_target.c_str());
      continue;
    }
    const absl::Status open_status = OpenRomOrProjectInternal(
        open_target, /*allow_dialogs=*/false, LoadOptionsPrompt::kNoPrompt);
    if (!open_status.ok()) {
      LOG_WARN("EditorManager", "Failed to restore session '%s': %s",
               open_target.c_str(), std::string(open_status.message()).c_str());
      continue;
    }
    if (has_pending_project_open_attention()) {
      pending_project_open_attention_.reset();
      staged_project_open_attention_.reset();
      continue;
    }
    if (auto matched_id = find_matching_session_id(entry);
        matched_id.has_value()) {
      restored_session_ids[i] = *matched_id;
      any_restored = true;
    } else if (session_coordinator_ &&
               session_coordinator_->GetActiveRomSession() != nullptr) {
      restored_session_ids[i] = GetCurrentSessionId();
      any_restored = true;
    }
  }

  if (any_restored && auto_opened_initial_session_id.has_value() &&
      session_coordinator_ &&
      session_coordinator_->GetTotalSessionCount() > 1) {
    if (const auto idx =
            ResolveSessionIndexById(*auto_opened_initial_session_id);
        idx.has_value() && !SessionHasPendingUnsavedWork(*idx)) {
      session_coordinator_->RemoveSession(*idx);
    }
  }

  std::optional<size_t> target_session_id;
  if (state.active_session_index < restored_session_ids.size() &&
      restored_session_ids[state.active_session_index].has_value()) {
    target_session_id = restored_session_ids[state.active_session_index];
  } else {
    for (const auto& sid : restored_session_ids) {
      if (sid.has_value()) {
        target_session_id = sid;
        break;
      }
    }
  }
  if (target_session_id.has_value() && session_coordinator_) {
    if (const auto target_idx = ResolveSessionIndexById(*target_session_id);
        target_idx.has_value() &&
        *target_idx != session_coordinator_->GetActiveSessionIndex()) {
      session_coordinator_->SwitchToSession(*target_idx);
    }
  }

  if (state.has_auto_reload_clean_on_external_change) {
    SetAutoReloadCleanOnExternalChange(
        state.auto_reload_clean_on_external_change);
  }

  std::optional<EditorType> restored_editor;
  if (!state.active_editor_type.empty()) {
    restored_editor = ParseEditorTypeFromString(state.active_editor_type);
  }
  if (restored_editor.has_value() && *restored_editor != EditorType::kUnknown) {
    startup_editor_hint_ = state.active_editor_type;
    if (ui_coordinator_) {
      ui_coordinator_->SetWelcomeScreenVisible(false);
      ui_coordinator_->SetEditorSelectionVisible(false);
      ui_coordinator_->SetStartupSurface(StartupSurface::kEditor);
    }
    SwitchToEditor(*restored_editor, /*force_visible=*/true,
                   /*from_dialog=*/true);
  }

  const size_t active_sid = GetCurrentSessionId();
  if (state.overworld_viewport.has_snapshot) {
    rt.sessions[active_sid].suppress_overworld_apply = true;
  }
  if (state.dungeon_viewport.has_snapshot &&
      !state.dungeon_viewport.zoom_scales.empty()) {
    rt.sessions[active_sid].suppress_dungeon_apply = true;
  }
  const bool frame_deferred = ImGui::GetCurrentContext() != nullptr &&
                              !ImGui::GetCurrentContext()->WithinFrameScope;

  if (state.dungeon_viewport.has_snapshot) {
    if (state.dungeon_viewport.primary_room >= 0 &&
        current_project_.project_opened() &&
        IsCurrentProjectContextOwnedBySession(active_sid)) {
      startup_room_target_ =
          StartupRoomTarget{{active_sid, current_project_.filepath},
                            state.dungeon_viewport.primary_room};
    }
    if (!state.dungeon_viewport.was_workbench &&
        !state.dungeon_viewport.rooms.empty() &&
        current_project_.project_opened()) {
      project_views_.try_emplace({active_sid, current_project_.filepath});
    }
    if (restored_editor == EditorType::kDungeon ||
        asset_load_mode_ != AssetLoadMode::kLazy) {
      if (EnsureEditorAssetsLoaded(EditorType::kDungeon).ok()) {
        ApplyDungeonViewportSnapshot(state.dungeon_viewport);
        if (frame_deferred) {
          QueueDeferredAction(
              [this, active_sid, dv = state.dungeon_viewport]() {
                if (GetCurrentSessionId() == active_sid) {
                  ApplyDungeonViewportSnapshot(dv);
                }
              });
        }
      }
    } else {
      pending_dungeon_viewport_restores_[active_sid] = state.dungeon_viewport;
    }
  }

  if (state.overworld_viewport.has_snapshot) {
    if (restored_editor == EditorType::kOverworld ||
        asset_load_mode_ != AssetLoadMode::kLazy) {
      if (EnsureEditorAssetsLoaded(EditorType::kOverworld).ok()) {
        ApplyOverworldViewportSnapshot(state.overworld_viewport);
        if (frame_deferred) {
          QueueDeferredAction(
              [this, active_sid, ow = state.overworld_viewport]() {
                if (GetCurrentSessionId() == active_sid) {
                  ApplyOverworldViewportSnapshot(ow);
                }
              });
        }
      }
    } else {
      pending_overworld_viewport_restores_[active_sid] =
          state.overworld_viewport;
    }
  }

  if (right_drawer_manager_ != nullptr &&
      !state.active_right_drawer_tab.empty()) {
    if (const auto drawer =
            ParseRightDrawerTabId(state.active_right_drawer_tab);
        drawer.has_value() &&
        *drawer != RightDrawerManager::DrawerType::kNone) {
      right_drawer_manager_->OpenDrawer(*drawer);
    }
  }

  rt.pending_panel_scroll_y.clear();
  for (const auto& [panel_id, scroll_y] : state.panel_scroll_y) {
    if (!panel_id.empty() &&
        SessionRestoreState::IsValidScrollOffset(scroll_y)) {
      rt.pending_panel_scroll_y[panel_id] = scroll_y;
    }
  }
  ApplyPendingPanelScrolls(*this, rt, active_sid);

  rt.pending_panel_filters.clear();
  for (const auto& [panel_id, filter_text] : state.panel_filters) {
    if (!panel_id.empty()) {
      rt.pending_panel_filters[panel_id] = filter_text;
    }
  }
  if (session_coordinator_) {
    if (auto* active_session = session_coordinator_->GetActiveRomSession()) {
      ApplyPendingPanelFilters(rt, active_session);
    }
  }
}

namespace detail {

void SyncViewPreferencesForFrame(EditorManager* manager) {
  if (!manager) {
    return;
  }
  auto& rt = EnsureViewPrefsLoaded(manager);
  if (auto* coords = manager->session_coordinator()) {
    if (auto* session = coords->GetActiveRomSession()) {
      ApplyPendingPanelScrolls(*manager, rt, session->session_id());
      ApplyPendingPanelFilters(rt, session);
    }
  }
  if (!rt.enabled) {
    return;
  }
  if (auto* coords = manager->session_coordinator()) {
    if (auto* session = coords->GetActiveRomSession()) {
      ApplyViewPrefsToSession(*manager, rt, session);
      ObserveSessionViewPrefs(*manager, rt, session,
                              /*sync_baseline_only=*/false);
    }
  }
  SaveViewPrefsIfDirty(rt, /*force_flush=*/false);
}

}  // namespace detail

}  // namespace yaze::editor
