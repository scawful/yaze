#include "app/editor/editor_manager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string_view>

#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/overworld/overworld_editor.h"
#include "core/source_artifact_publisher.h"
#include "imgui/imgui_internal.h"
#include "util/macro.h"
#include "util/platform_paths.h"
#include "zelda3/game_data.h"

#ifdef YAZE_WITH_JSON
#include "nlohmann/json.hpp"
#endif

namespace yaze::editor {
namespace {

struct ViewKind {
  std::string_view name;
  EditorType editor;
  const char* panel;
  int slot;
};

constexpr std::array kViewKinds{
    ViewKind{"map", EditorType::kOverworld, "overworld.canvas", 0},
    ViewKind{"room", EditorType::kDungeon, "dungeon.workbench", 1},
    ViewKind{"sheet", EditorType::kGraphics, "graphics.pixel_editor", 2},
};

const ViewKind* FindViewKind(std::string_view name) {
  const auto it =
      std::find_if(kViewKinds.begin(), kViewKinds.end(),
                   [name](const auto& kind) { return kind.name == name; });
  return it == kViewKinds.end() ? nullptr : &*it;
}

bool HasNativeViewports() {
  return ImGui::GetCurrentContext() &&
         (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable);
}

#ifdef YAZE_WITH_JSON
absl::StatusOr<std::filesystem::path> WorkspaceViewPath(
    const project::YazeProject& project) {
  std::error_code error;
  const auto path = std::filesystem::weakly_canonical(project.filepath, error);
  if (error || path.empty())
    return absl::FailedPreconditionError("Project path is unavailable");
  ASSIGN_OR_RETURN(auto directory,
                   util::PlatformPaths::GetAppDataSubdirectory("workspaces"));
  return directory / (core::ComputeSourceArtifactSha256(path.generic_string()) +
                      ".views.json");
}
std::array<float, 4> ClampDetachedFrame(std::array<float, 4> frame) {
  const ImGuiPlatformMonitor* fallback = nullptr;
  auto& [x, y, width, height] = frame;
  for (const auto& monitor : ImGui::GetPlatformIO().Monitors) {
    if (monitor.WorkSize.x <= 0 || monitor.WorkSize.y <= 0)
      continue;
    if (!fallback)
      fallback = &monitor;
    const float right = monitor.WorkPos.x + monitor.WorkSize.x;
    const float bottom = monitor.WorkPos.y + monitor.WorkSize.y;
    if (x < right && x + width > monitor.WorkPos.x && y < bottom &&
        y + height > monitor.WorkPos.y) {
      fallback = &monitor;
      break;
    }
  }
  if (fallback) {
    const auto& [left, top] = fallback->WorkPos;
    width = std::min(width, fallback->WorkSize.x);
    height = std::min(height, fallback->WorkSize.y);
    x = std::clamp(x, left, left + fallback->WorkSize.x - width);
    y = std::clamp(y, top, top + fallback->WorkSize.y - height);
  }
  return frame;
}
#endif

bool IsDockInHost(ImGuiID dock, ImGuiID host) {
  for (auto* node = ImGui::DockBuilderGetNode(dock); node;
       node = node->ParentNode) {
    if (node->ID == host)
      return true;
  }
  return false;
}

}  // namespace

absl::Status EditorManager::OpenProjectView(
    const std::string& kind, int id, ProjectViewPlacement placement, bool focus,
    bool restore, std::optional<std::array<float, 4>> frame) {
  if (!HasNativeViewports()) {
    return absl::FailedPreconditionError("Native editor windows are disabled");
  }
  const auto* target = FindViewKind(kind);
  if (!target || id < 0 || id > 0xFFFF) {
    return absl::InvalidArgumentError("Invalid map, room, or sheet target");
  }
  const size_t session_id = GetCurrentSessionId();
  RETURN_IF_ERROR(EnsureEditorAssetsLoaded(target->editor));
  auto* editors = GetCurrentEditorSet();
  switch (target->editor) {
    case EditorType::kOverworld: {
      auto* overworld =
          editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld);
      if (!overworld || id >= overworld->DisplayedMapCount()) {
        return absl::NotFoundError("Map is unavailable in the active project");
      }
      overworld->JumpToMap(id);
      break;
    }
    case EditorType::kDungeon: {
      auto* dungeon =
          editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon);
      if (!dungeon || id >= static_cast<int>(dungeon->rooms().size())) {
        return absl::NotFoundError("Room is unavailable in the active project");
      }
      dungeon->SelectWorkspaceRoom(id);
      if (!dungeon->rooms()[id].IsLoaded()) {
        return absl::NotFoundError("Room data could not be loaded");
      }
      break;
    }
    case EditorType::kGraphics: {
      auto* graphics =
          editors->GetEditorAs<GraphicsEditor>(EditorType::kGraphics);
      if (!graphics || !graphics->state().game_data ||
          !graphics->state().game_data->sheet_store.HasSheet(id)) {
        return absl::NotFoundError(
            "Sheet is unavailable in the active project");
      }
      graphics->FinishPixelGesture();
      graphics->SelectSheet(id);
      break;
    }
    default:
      return absl::InvalidArgumentError("Unsupported workspace view");
  }

  RETURN_IF_ERROR(PlaceProjectView(session_id, target->panel, target->slot,
                                   placement, focus, restore, frame));
  project_views_[{session_id, current_project_.filepath}][kind] = id;
  return absl::OkStatus();
}

absl::Status EditorManager::PlaceProjectView(
    size_t session_id, const char* panel_id, int slot,
    ProjectViewPlacement placement, bool focus, bool restore,
    std::optional<std::array<float, 4>> frame) {
  const auto name =
      window_manager_.GetWorkspaceWindowName(session_id, panel_id);
  const auto* window = ImGui::FindWindowByName(name.c_str());
  std::optional<ImGuiID> dock_id;
  const ImGuiID host = layout_manager_->GetMainDockspaceId();
  if (placement == ProjectViewPlacement::kDetached) {
    const auto* saved = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str()));
    if (frame ||
        (!restore && (!window || window->DockId != 0 ||
                      window->Viewport == ImGui::GetMainViewport())) ||
        (restore && (!saved || saved->DockId != 0))) {
      dock_id = 0;
    }
  } else if (!window || !IsDockInHost(window->DockId, host)) {
    const auto* saved = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str()));
    if (!restore || !saved || !IsDockInHost(saved->DockId, host)) {
      const ImGuiID root = layout_manager_->GetMainDockspaceId();
      const auto* center = ImGui::DockBuilderGetCentralNode(root);
      dock_id = center ? center->ID : root;
      if (*dock_id == 0)
        return absl::FailedPreconditionError("Main editor dock is not ready");
    }
  }
  if (!window_manager_.OpenProjectViewWindow(session_id, panel_id, dock_id,
                                             focus, slot, frame)) {
    return absl::FailedPreconditionError("Editor panel is unavailable");
  }
  return absl::OkStatus();
}

std::vector<EditorManager::ProjectView> EditorManager::GetProjectViews() {
  std::vector<ProjectView> views;
  const size_t session_id = GetCurrentSessionId();
  const auto project =
      project_views_.find({session_id, current_project_.filepath});
  if (project == project_views_.end() || !HasNativeViewports()) {
    return views;
  }
  auto* editors = GetCurrentEditorSet();
  for (const auto& kind : kViewKinds) {
    const auto selected = project->second.find(std::string(kind.name));
    if (selected == project->second.end())
      continue;
    auto view = ProjectView{.kind = std::string(kind.name),
                            .id = selected->second,
                            .panel = kind.panel};
    if (auto* editor = editors->GetExistingEditor(kind.editor)) {
      switch (kind.editor) {
        case EditorType::kOverworld:
          view.id = static_cast<OverworldEditor*>(editor)->current_map_id();
          break;
        case EditorType::kDungeon:
          view.id = static_cast<DungeonEditorV2*>(editor)->current_room_id();
          break;
        case EditorType::kGraphics:
          view.id =
              static_cast<GraphicsEditor*>(editor)->state().current_sheet_id;
          break;
        default:
          break;
      }
    }
    const auto name =
        window_manager_.GetWorkspaceWindowName(session_id, kind.panel);
    const auto* window = ImGui::FindWindowByName(name.c_str());
    view.title = name.substr(0, name.find("##"));
    if (window_manager_.IsWindowOpen(session_id, kind.panel) && window &&
        window->Viewport) {
      view.dock_id = window->DockId;
      view.detached = window->Viewport != ImGui::GetMainViewport();
      view.visible =
          (window->Active || window->WasActive) && !window->Hidden &&
          (view.detached ||
           IsDockInHost(view.dock_id, layout_manager_->GetMainDockspaceId()));
      view.platform_window_id =
          reinterpret_cast<uintptr_t>(window->Viewport->PlatformHandle);
    }
    views.push_back(std::move(view));
  }
  return views;
}

std::optional<EditorManager::ProjectView>
EditorManager::FindDetachedProjectView(uintptr_t platform_window_id) {
  if (platform_window_id == 0) {
    return std::nullopt;
  }
  for (const auto& view : GetProjectViews()) {
    if (view.visible && view.detached && view.dock_id == 0 &&
        view.platform_window_id == platform_window_id) {
      return view;
    }
  }
  return std::nullopt;
}

bool EditorManager::CanDockProjectView(uintptr_t platform_window_id) {
  return FindDetachedProjectView(platform_window_id).has_value();
}

absl::Status EditorManager::DockProjectView(uintptr_t platform_window_id) {
  const auto view = FindDetachedProjectView(platform_window_id);
  if (!view) {
    return absl::NotFoundError("The detached project view is no longer open");
  }
  const auto* target = FindViewKind(view->kind);
  return PlaceProjectView(GetCurrentSessionId(), target->panel, target->slot,
                          ProjectViewPlacement::kDocked, /*focus=*/true);
}

void EditorManager::SaveProjectViewsOnExit() {
#ifdef YAZE_WITH_JSON
  const auto owner =
      std::make_pair(GetCurrentSessionId(), current_project_.filepath);
  if (!HasNativeViewports() || !current_project_.project_opened() ||
      !user_settings_.prefs().restore_last_session ||
      !project_views_.contains(owner)) {
    return;
  }
  auto path = WorkspaceViewPath(current_project_);
  if (!path.ok())
    return;
  // Ordinary workbench navigation does not go through OpenProjectView.
  // Include its current room in the same layout used by detached room views.
  const auto* active = GetCurrentEditor();
  if (active && active->type() == EditorType::kDungeon &&
      window_manager_.IsWindowOpen(owner.first, "dungeon.workbench")) {
    const auto* dungeon = static_cast<const DungeonEditorV2*>(active);
    const int room = dungeon->current_room_id();
    if (dungeon->rooms().GetIfLoaded(room)) {
      project_views_.at(owner)["room"] = room;
    }
  }
  nlohmann::json views = nlohmann::json::array();
  for (const auto& view : GetProjectViews()) {
    if (!window_manager_.IsWindowOpen(owner.first, view.panel))
      continue;
    nlohmann::json entry{{"kind", view.kind},
                         {"id", view.id},
                         {"detached", view.detached},
                         {"dock", view.dock_id}};
    const auto name =
        window_manager_.GetWorkspaceWindowName(owner.first, view.panel);
    if (const auto* window = ImGui::FindWindowByName(name.c_str())) {
      if (view.detached) {
        entry["frame"] = {window->Pos.x, window->Pos.y, window->SizeFull.x,
                          window->SizeFull.y};
      } else {
        entry["selected"] = view.visible && window->DockTabIsVisible;
      }
    }
    views.push_back(std::move(entry));
  }
  const auto state = nlohmann::json{
      {"version", 2},
      {"editor", window_manager_.GetActiveCategory()},
      {"left_sidebar_visible", window_manager_.IsSidebarVisible()},
      {"left_sidebar_expanded", window_manager_.IsSidebarExpanded()},
      {"left_sidebar_width", window_manager_.GetStoredSidePanelWidth()},
      {"views", std::move(views)}};
  const auto status = project::WriteProjectFileAtomically(
      path->string(), state.dump(2), /*replace_existing=*/true);
  if (!status.ok()) {
    LOG_WARN("EditorManager", "Could not save workspace views: %s",
             status.ToString().c_str());
  }
#endif
}

void EditorManager::RestoreProjectViews() {
#ifdef YAZE_WITH_JSON
  const auto* rom = GetCurrentRom();
  if (!HasNativeViewports() || !current_project_.project_opened() ||
      !user_settings_.prefs().restore_last_session || !rom ||
      !rom->is_loaded() || window_manager_.GetActiveCategory().empty() ||
      window_manager_.GetActiveCategory() ==
          WorkspaceWindowManager::kDashboardCategory) {
    return;
  }
  const auto owner =
      std::make_pair(GetCurrentSessionId(), current_project_.filepath);
  if (project_views_.contains(owner))
    return;
  auto path = WorkspaceViewPath(current_project_);
  if (!path.ok())
    return;
  std::ifstream file(*path);
  if (!file.is_open()) {
    project_views_.try_emplace(owner);
    return;
  }
  try {
    const auto state = nlohmann::json::parse(file);
    const int version = state.at("version").get<int>();
    if ((version != 1 && version != 2) || !state.at("views").is_array() ||
        state.at("views").size() > kViewKinds.size()) {
      project_views_.try_emplace(owner);
      return;
    }
    if (version == 2) {
      const auto category = state.value("editor", std::string{});
      const auto editor = EditorRegistry::GetEditorTypeFromCategory(category);
      if (startup_editor_hint_.empty() &&
          dashboard_mode_override_ != StartupVisibility::kShow &&
          EditorRegistry::GetEditorCategory(editor) == category &&
          window_manager_.GetActiveCategory() != category) {
        SwitchToEditor(editor, /*force_visible=*/true);
        if (window_manager_.GetActiveCategory() == category)
          return;  // Draw the owning editor dockspace before restoring its tabs.
      }
      if (sidebar_mode_override_ == StartupVisibility::kAuto) {
        window_manager_.SetSidebarVisible(
            state.value("left_sidebar_visible",
                        window_manager_.IsSidebarVisible()),
            /*notify=*/false);
      }
      window_manager_.SetSidebarExpanded(
          state.value("left_sidebar_expanded",
                      window_manager_.IsSidebarExpanded()),
          /*notify=*/false);
      const float width = state.value(
          "left_sidebar_width", window_manager_.GetStoredSidePanelWidth());
      if (std::isfinite(width))
        window_manager_.SetStoredSidePanelWidth(width, /*notify=*/false);
    }
    std::optional<int> startup_room;
    if (startup_room_target_ && startup_room_target_->owner == owner) {
      startup_room = startup_room_target_->room;
      startup_room_target_.reset();
    }
    project_views_.try_emplace(owner);
    for (const auto& view : state.at("views")) {
      const std::string kind = view.at("kind").get<std::string>();
      const auto& id = view.at("id");
      if (!id.is_number_integer() || id < 0 || id > 0xFFFF)
        continue;
      std::optional<ImGuiID> dock;
      std::optional<std::array<float, 4>> frame;
      if (version == 2) {
        dock = view.value("dock", ImGuiID{0});
        if (auto bounds = view.find("frame");
            bounds != view.end() && bounds->is_array() && bounds->size() == 4 &&
            std::all_of(bounds->begin(), bounds->end(), [](const auto& number) {
              return number.is_number();
            })) {
          const auto v = bounds->get<std::array<float, 4>>();
          if (std::all_of(v.begin(), v.end(),
                          [](float n) { return std::isfinite(n); }) &&
              v[2] > 0 && v[3] > 0) {
            frame = ClampDetachedFrame(v);
          }
        }
      }
      const bool detached = view.at("detached").get<bool>();
      const auto* target = FindViewKind(kind);
      if (target && version == 2 && !detached) {
        const auto name =
            window_manager_.GetWorkspaceWindowName(owner.first, target->panel);
        const ImGuiID host = layout_manager_->GetMainDockspaceId();
        const auto* center = ImGui::DockBuilderGetCentralNode(host);
        const ImGuiID saved_dock = dock.value_or(0);
        ImGui::DockBuilderDockWindow(name.c_str(),
                                     IsDockInHost(saved_dock, host)
                                         ? saved_dock
                                         : (center ? center->ID : host));
      }
      const auto status = OpenProjectView(
          kind, kind == "room" && startup_room ? *startup_room : id.get<int>(),
          detached ? ProjectViewPlacement::kDetached
                   : ProjectViewPlacement::kDocked,
          /*focus=*/!detached && version == 2 && view.value("selected", false),
          /*restore=*/true, detached ? frame : std::nullopt);
      if (!status.ok()) {
        LOG_WARN("EditorManager", "Could not restore %s workspace view: %s",
                 kind.c_str(), status.ToString().c_str());
      }
    }
  } catch (const nlohmann::json::exception& error) {
    project_views_.try_emplace(owner);
    LOG_WARN("EditorManager", "Could not read workspace views: %s",
             error.what());
  }
#endif
}

}  // namespace yaze::editor
