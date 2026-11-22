#include "app/editor/editor_manager.h"

#include <algorithm>
#include <array>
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
#endif

}  // namespace

absl::Status EditorManager::OpenProjectView(const std::string& kind, int id,
                                            ProjectViewPlacement placement,
                                            bool focus, bool restore) {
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
                                   placement, focus, restore));
  project_views_[{session_id, current_project_.filepath}][kind] = id;
  return absl::OkStatus();
}

absl::Status EditorManager::PlaceProjectView(size_t session_id,
                                             const char* panel_id, int slot,
                                             ProjectViewPlacement placement,
                                             bool focus, bool restore) {
  const auto name =
      window_manager_.GetWorkspaceWindowName(session_id, panel_id);
  const auto* window = ImGui::FindWindowByName(name.c_str());
  std::optional<ImGuiID> dock_id;
  if (placement == ProjectViewPlacement::kDetached) {
    // The existing ImGui settings own the detached geometry on relaunch.
    const auto* saved = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str()));
    if ((!restore && (!window || window->DockId != 0 ||
                      window->Viewport == ImGui::GetMainViewport())) ||
        (restore && (!saved || saved->DockId != 0))) {
      dock_id = 0;
    }
  } else if (!window || window->DockId == 0) {
    const auto* saved = ImGui::FindWindowSettingsByID(ImHashStr(name.c_str()));
    if (!restore || !saved || !ImGui::DockBuilderGetNode(saved->DockId)) {
      const ImGuiID root = layout_manager_->GetMainDockspaceId();
      const auto* center = ImGui::DockBuilderGetCentralNode(root);
      dock_id = center ? center->ID : root;
      if (*dock_id == 0)
        return absl::FailedPreconditionError("Main editor dock is not ready");
    }
  }
  if (!window_manager_.OpenProjectViewWindow(session_id, panel_id, dock_id,
                                             focus, slot)) {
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
    view.visible = window_manager_.IsWindowOpen(session_id, kind.panel);
    if (view.visible && window && window->Viewport) {
      view.dock_id = window->DockId;
      view.detached = window->Viewport != ImGui::GetMainViewport();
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
      !project_views_.contains(owner) || project_views_.at(owner).empty()) {
    return;
  }
  auto path = WorkspaceViewPath(current_project_);
  if (!path.ok())
    return;
  nlohmann::json views = nlohmann::json::array();
  for (const auto& view : GetProjectViews()) {
    if (!view.visible)
      continue;
    views.push_back(
        {{"kind", view.kind}, {"id", view.id}, {"detached", view.detached}});
  }
  const auto state =
      nlohmann::json{{"version", 1}, {"views", std::move(views)}};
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
  if (!project_views_.try_emplace(owner).second)
    return;
  auto path = WorkspaceViewPath(current_project_);
  if (!path.ok())
    return;
  std::ifstream file(*path);
  if (!file.is_open())
    return;
  try {
    const auto state = nlohmann::json::parse(file);
    if (state.at("version") != 1 || !state.at("views").is_array() ||
        state.at("views").size() > kViewKinds.size()) {
      return;
    }
    for (const auto& view : state.at("views")) {
      const std::string kind = view.at("kind").get<std::string>();
      const auto& id = view.at("id");
      if (!id.is_number_integer() || id < 0 || id > 0xFFFF)
        continue;
      const auto status = OpenProjectView(kind, id.get<int>(),
                                          view.at("detached").get<bool>()
                                              ? ProjectViewPlacement::kDetached
                                              : ProjectViewPlacement::kDocked,
                                          /*focus=*/false, /*restore=*/true);
      if (!status.ok()) {
        LOG_WARN("EditorManager", "Could not restore %s workspace view: %s",
                 kind.c_str(), status.ToString().c_str());
      }
    }
  } catch (const nlohmann::json::exception& error) {
    LOG_WARN("EditorManager", "Could not read workspace views: %s",
             error.what());
  }
#endif
}

}  // namespace yaze::editor
