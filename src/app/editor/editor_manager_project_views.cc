#include "app/editor/editor_manager.h"
#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
#include "app/editor/overworld/page_job.h"
#include "app/gfx/backend/irenderer.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"
#include "core/proposal_workspace.h"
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

#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
struct FocusedBuildView {
  std::unique_ptr<PageJob> job;
  SavedBuildPreview page;
  std::shared_ptr<void> texture;
  uint64_t attempt = 0;
  int last_frame = -1;
  float zoom = 1;
  std::string message;

  absl::Status Upload(gfx::IRenderer* renderer, SavedBuildPreview preview,
                      uint64_t build_id) {
    if (!renderer)
      return absl::FailedPreconditionError("No renderer for comparison");
    auto handle = renderer->CreateTextureWithFormat(
        512, 512, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING);
    if (!handle)
      return absl::UnavailableError("Cannot create comparison texture");
    std::shared_ptr<void> next(
        handle, [renderer](void* p) { renderer->DestroyTexture(p); });
    void* pixels = nullptr;
    int pitch = 0;
    if (!renderer->LockTexture(handle, nullptr, &pixels, &pitch))
      return absl::UnavailableError("Cannot write comparison texture");
    if (!pixels || pitch < 2048) {
      renderer->UnlockTexture(handle);
      return absl::InternalError("Invalid comparison texture size");
    }
    for (int row = 0; row < 512; ++row)
      std::copy_n(preview.rgba.data() + row * 2048, 2048,
                  static_cast<uint8_t*>(pixels) + row * pitch);
    renderer->UnlockTexture(handle);
    std::vector<uint8_t>().swap(preview.rgba);
    page = std::move(preview);
    attempt = build_id;
    texture = std::move(next);
    return absl::OkStatus();
  }
};
#endif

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

class FocusedProjectViewContent final : public WindowContent {
 public:
  FocusedProjectViewContent(std::string panel_id, std::string display_name,
                            std::string icon, std::string editor_category,
                            std::function<void()> draw_callback)
      : panel_id_(std::move(panel_id)),
        display_name_(std::move(display_name)),
        icon_(std::move(icon)),
        editor_category_(std::move(editor_category)),
        draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return panel_id_; }
  std::string GetDisplayName() const override { return display_name_; }
  std::string GetIcon() const override { return icon_; }
  std::string GetEditorCategory() const override { return editor_category_; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  float GetPreferredWidth() const override { return 640.0f; }
  float GetPreferredHeight() const override { return 520.0f; }

  void Draw(bool* /*p_open*/) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  std::string panel_id_;
  std::string display_name_;
  std::string icon_;
  std::string editor_category_;
  std::function<void()> draw_callback_;
};

}  // namespace

std::string EditorManager::ProjectViewKey(std::string_view kind, int id,
                                          ProjectViewMode mode) {
  if (mode == ProjectViewMode::kFocused) {
    if (kind == "room") {
      return absl::StrFormat("dungeon.room.%d", id);
    }
    if (kind == "map") {
      return absl::StrFormat("overworld.map.%d", id);
    }
    if (kind == "sheet") {
      return absl::StrFormat("graphics.sheet.%d", id);
    }
  }
  return std::string(kind);
}

std::string EditorManager::EnsureFocusedProjectViewPanel(size_t session_id,
                                                         std::string_view kind,
                                                         int id) {
  const std::string panel_id =
      ProjectViewKey(kind, id, ProjectViewMode::kFocused);
  if (window_manager_.GetWindowContent(session_id, panel_id) != nullptr) {
    return panel_id;
  }

  std::string display_name;
  std::string icon;
  std::string category;
  std::function<void()> draw_fn;

  if (kind == "room") {
    display_name = absl::StrFormat("Room %03X", id);
    icon = ICON_MD_GRID_ON;
    category = EditorRegistry::GetEditorCategory(EditorType::kDungeon);
    draw_fn = [this, id]() {
      auto* editors = GetCurrentEditorSet();
      auto* dungeon =
          editors ? editors->GetEditorAs<DungeonEditorV2>(EditorType::kDungeon)
                  : nullptr;
      if (!dungeon) {
        ImGui::TextDisabled("Dungeon editor unavailable.");
        return;
      }
      dungeon->DrawFocusedRoomTab(id, [this, id]() {
        SwitchToEditor(EditorType::kDungeon, /*force_visible=*/true);
        if (auto* ed = GetCurrentEditorSet();
            ed && ed->GetDungeonEditor() != nullptr) {
          ed->GetDungeonEditor()->ToggleWorkbenchWorkflowMode(true);
          ed->GetDungeonEditor()->SelectWorkspaceRoom(id);
        }
      });
    };
  } else if (kind == "map") {
    display_name = absl::StrFormat("Map %02X", id);
    icon = ICON_MD_MAP;
    category = EditorRegistry::GetEditorCategory(EditorType::kOverworld);
#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
    draw_fn = [this, id, session_id,
               comparison = std::make_shared<FocusedBuildView>()]() {
#else
    draw_fn = [this, id]() {
#endif
      auto* editors = GetCurrentEditorSet();
      auto* overworld =
          editors
              ? editors->GetEditorAs<OverworldEditor>(EditorType::kOverworld)
              : nullptr;
#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
      if (!overworld || current_project_.build_target.empty()) {
        comparison->job.reset();
        comparison->texture.reset();
      }
#endif
      if (!overworld) {
        ImGui::TextDisabled("Overworld editor unavailable.");
        return;
      }
#if defined(MACOS) && defined(YAZE_WITH_JSON) && defined(YAZE_HTTP_API_ENABLED)
      if (id >= 0x80 && id < 0xC0 && !current_project_.build_target.empty()) {
        auto& view = *comparison;
        const bool pending =
            session_id == GetCurrentSessionId() &&
            SessionHasPendingUnsavedWork(GetCurrentSessionIndex());
        if (view.texture || view.job) {
          const auto latest = project_manager_.GetBuildStatusForOwner(
              session_id, current_project_.filepath);
          if (view.last_frame + 1 != ImGui::GetFrameCount() ||
              session_id != GetCurrentSessionId() ||
              current_project_.filepath != view.page.descriptor ||
              HasPendingUnsavedSessionAction() || pending ||
              !editors->ValidateBuildRunEditorReadiness().ok() ||
              (latest ? latest->attempt_id : 0) != view.attempt ||
              (latest && !latest->run_eligible) || !view.page.Unchanged()) {
            view.texture.reset();
            view.job.reset();
            view.message = "Comparison closed. Check the saved Build again.";
          }
        }
        if (view.job) {
          view.last_frame = ImGui::GetFrameCount();
          if (ImGui::SmallButton("Cancel comparison")) {
            view.job.reset();
            view.message.clear();
          } else if (view.job->Ready()) {
            auto finish = [&]() -> absl::Status {
              ASSIGN_OR_RETURN(auto live,
                               project_manager_.CaptureComparisonRequest(
                                   MakeProjectRunPrepareInputs(), id));
              ASSIGN_OR_RETURN(auto page, view.job->Take(live));
              return view.Upload(renderer_, std::move(page), live.attempt);
            };
            view.message = std::string(finish().message());
            view.job.reset();
          } else {
            ImGui::SameLine();
            ImGui::TextDisabled("Rendering saved Build...");
          }
        } else if (!view.texture) {
          if (pending) {
            view.message.clear();
            ImGui::BeginDisabled();
            ImGui::SmallButton("Compare last Build");
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextWrapped(
                "The editor has unsaved changes. Save, then Build to compare "
                "this map.");
          } else if (ImGui::SmallButton("Compare last Build")) {
            auto open = [&]() -> absl::Status {
              if (session_id != GetCurrentSessionId() ||
                  HasPendingUnsavedSessionAction())
                return absl::FailedPreconditionError(
                    "Finish the session action first");
              ASSIGN_OR_RETURN(auto selected,
                               project_manager_.CaptureComparisonRequest(
                                   MakeProjectRunPrepareInputs(), id));
              view.page = {};
              view.page.descriptor = current_project_.filepath;
              view.attempt = selected.attempt;
              view.last_frame = ImGui::GetFrameCount();
              view.job = std::make_unique<PageJob>(std::move(selected));
              return absl::OkStatus();
            };
            view.message = std::string(open().message());
          }
          if (!view.message.empty())
            ImGui::TextWrapped("%s", view.message.c_str());
        } else if (ImGui::SmallButton("Back to editable map")) {
          view.texture.reset();
        }
        if (view.texture) {
          view.last_frame = ImGui::GetFrameCount();
          ImGui::SameLine();
          ImGui::Text("Map %02X   Build %.8s   Frame 0", id,
                      view.page.output_sha.c_str());
          ImGui::SameLine();
          if (ImGui::SmallButton(view.zoom == 1 ? "2x" : "1x"))
            view.zoom = view.zoom == 1 ? 2 : 1;
          ImGui::Separator();
          if (ImGui::BeginChild("##BuildPage", ImVec2(0, 0), 0,
                                ImGuiWindowFlags_HorizontalScrollbar))
            ImGui::Image(reinterpret_cast<ImTextureID>(view.texture.get()),
                         ImVec2(512 * view.zoom, 512 * view.zoom));
          ImGui::EndChild();
          return;
        }
      }
#endif
      overworld->DrawFocusedMapCanvas(id, [this, id]() {
        SwitchToEditor(EditorType::kOverworld, /*force_visible=*/true);
        if (auto* ed = GetCurrentEditorSet();
            ed && ed->GetOverworldEditor() != nullptr) {
          ed->GetOverworldEditor()->JumpToMap(id);
        }
      });
    };
  } else if (kind == "sheet") {
    display_name = absl::StrFormat("Sheet %02X", id);
    icon = ICON_MD_IMAGE;
    category = EditorRegistry::GetEditorCategory(EditorType::kGraphics);
    draw_fn = [this, id]() {
      auto* editors = GetCurrentEditorSet();
      auto* graphics =
          editors ? editors->GetEditorAs<GraphicsEditor>(EditorType::kGraphics)
                  : nullptr;
      if (!graphics) {
        ImGui::TextDisabled("Graphics editor unavailable.");
        return;
      }
      graphics->DrawFocusedSheetCanvas(static_cast<uint16_t>(id), [this, id]() {
        SwitchToEditor(EditorType::kGraphics, /*force_visible=*/true);
        if (auto* ed = GetCurrentEditorSet();
            ed && ed->GetGraphicsEditor() != nullptr) {
          ed->GetGraphicsEditor()
              ->OpenSheetPreservingContext(id, /*open_pixel_editor=*/true)
              .IgnoreError();
        }
      });
    };
  }

  window_manager_.RegisterWindowContent(
      std::make_unique<FocusedProjectViewContent>(
          panel_id, std::move(display_name), std::move(icon),
          std::move(category), std::move(draw_fn)));
  return panel_id;
}

absl::Status EditorManager::OpenProjectView(
    const std::string& kind, int id, ProjectViewPlacement placement, bool focus,
    bool restore, std::optional<std::array<float, 4>> frame,
    ProjectViewMode mode) {
  if (placement == ProjectViewPlacement::kDetached && !HasNativeViewports()) {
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
      RETURN_IF_ERROR(graphics->OpenSheetPreservingContext(
          id, /*open_pixel_editor=*/mode == ProjectViewMode::kWorkbench));
      break;
    }
    default:
      return absl::InvalidArgumentError("Unsupported workspace view");
  }

  const std::string panel_id =
      (mode == ProjectViewMode::kFocused)
          ? EnsureFocusedProjectViewPanel(session_id, kind, id)
          : std::string(target->panel);
  RETURN_IF_ERROR(PlaceProjectView(session_id, panel_id.c_str(), target->slot,
                                   placement, focus, restore, frame));
  const std::string key = ProjectViewKey(kind, id, mode);
  project_views_[{session_id, current_project_.filepath}][key] =
      ProjectViewRecord{
          .kind = kind, .id = id, .panel = panel_id, .mode = mode};
  return absl::OkStatus();
}

absl::Status EditorManager::PlaceProjectView(
    size_t session_id, const char* panel_id, int slot,
    ProjectViewPlacement placement, bool focus, bool restore,
    std::optional<std::array<float, 4>> frame) {
  std::optional<ImGuiID> dock_id;
  if (ImGui::GetCurrentContext() != nullptr) {
    const auto name =
        window_manager_.GetWorkspaceWindowName(session_id, panel_id);
    const auto* window = ImGui::FindWindowByName(name.c_str());
    const ImGuiID host =
        layout_manager_ ? layout_manager_->GetMainDockspaceId() : 0;
    if (placement == ProjectViewPlacement::kDetached) {
      const auto* saved =
          ImGui::FindWindowSettingsByID(ImHashStr(name.c_str()));
      if (frame ||
          (!restore && (!window || window->DockId != 0 ||
                        window->Viewport == ImGui::GetMainViewport())) ||
          (restore && (!saved || saved->DockId != 0))) {
        dock_id = 0;
      }
    } else if (host != 0 && (!window || !IsDockInHost(window->DockId, host))) {
      const auto* saved =
          ImGui::FindWindowSettingsByID(ImHashStr(name.c_str()));
      if (!restore || !saved || !IsDockInHost(saved->DockId, host)) {
        const auto* center = ImGui::DockBuilderGetCentralNode(host);
        const ImGuiID target_dock = center ? center->ID : host;
        if (target_dock != 0) {
          dock_id = target_dock;
        }
      }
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
  if (project == project_views_.end()) {
    return views;
  }
  auto* editors = GetCurrentEditorSet();
  const ImGuiID host =
      layout_manager_ ? layout_manager_->GetMainDockspaceId() : 0;
  for (const auto& [key, record] : project->second) {
    const auto* kind = FindViewKind(record.kind);
    if (!kind) {
      continue;
    }
    auto view = ProjectView{.kind = record.kind,
                            .id = record.id,
                            .key = key,
                            .panel = record.panel,
                            .mode = record.mode};
    if (record.mode == ProjectViewMode::kWorkbench && editors) {
      if (auto* editor = editors->GetExistingEditor(kind->editor)) {
        switch (kind->editor) {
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
    }
    const auto name =
        window_manager_.GetWorkspaceWindowName(session_id, record.panel);
    const auto* window = ImGui::GetCurrentContext()
                             ? ImGui::FindWindowByName(name.c_str())
                             : nullptr;
    view.title = name.substr(0, name.find("##"));
    if (window_manager_.IsWindowOpen(session_id, record.panel) && window) {
      view.dock_id = window->DockId;
      view.detached = HasNativeViewports() && window->Viewport &&
                      window->Viewport != ImGui::GetMainViewport();
      view.visible = (window->Active || window->WasActive) && !window->Hidden &&
                     (view.detached || host == 0 || view.dock_id == 0 ||
                      IsDockInHost(view.dock_id, host));
      if (window->Viewport) {
        view.platform_window_id =
            reinterpret_cast<uintptr_t>(window->Viewport->PlatformHandle);
      }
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
  return PlaceProjectView(GetCurrentSessionId(), view->panel.c_str(),
                          target ? target->slot : 0,
                          ProjectViewPlacement::kDocked, /*focus=*/true);
}

void EditorManager::SaveProjectViewsOnExit() {
#ifdef YAZE_WITH_JSON
  const auto owner =
      std::make_pair(GetCurrentSessionId(), current_project_.filepath);
  if (!current_project_.project_opened() ||
      core::IsProposalDraftProject(current_project_.filepath) ||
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
      project_views_.at(owner)["room"] =
          ProjectViewRecord{.kind = "room",
                            .id = room,
                            .panel = "dungeon.workbench",
                            .mode = ProjectViewMode::kWorkbench};
    }
  }
  nlohmann::json views = nlohmann::json::array();
  for (const auto& view : GetProjectViews()) {
    if (!window_manager_.IsWindowOpen(owner.first, view.panel))
      continue;
    nlohmann::json entry{
        {"kind", view.kind},
        {"id", view.id},
        {"mode",
         view.mode == ProjectViewMode::kFocused ? "focused" : "workbench"},
        {"detached", view.detached},
        {"dock", view.dock_id}};
    const auto name =
        window_manager_.GetWorkspaceWindowName(owner.first, view.panel);
    if (const auto* window = ImGui::GetCurrentContext()
                                 ? ImGui::FindWindowByName(name.c_str())
                                 : nullptr) {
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

std::optional<EditorType> EditorManager::ReadSavedProjectEditor() const {
#ifdef YAZE_WITH_JSON
  if (!current_project_.project_opened() ||
      !user_settings_.prefs().restore_last_session ||
      core::IsProposalDraftProject(current_project_.filepath)) {
    return std::nullopt;
  }
  auto path = WorkspaceViewPath(current_project_);
  if (!path.ok()) {
    return std::nullopt;
  }
  std::ifstream file(*path);
  if (!file.is_open()) {
    return std::nullopt;
  }
  try {
    const auto state = nlohmann::json::parse(file);
    if (state.value("version", 0) != 2) {
      return std::nullopt;
    }
    const auto category = state.value("editor", std::string{});
    if (category.empty()) {
      return std::nullopt;
    }
    const auto editor = EditorRegistry::GetEditorTypeFromCategory(category);
    if (editor != EditorType::kUnknown &&
        EditorRegistry::GetEditorCategory(editor) == category) {
      return editor;
    }
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
#endif
  return std::nullopt;
}

void EditorManager::RestoreProjectViews() {
#ifdef YAZE_WITH_JSON
  const auto* rom = GetCurrentRom();
  if (!current_project_.project_opened() ||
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
  if (core::IsProposalDraftProject(current_project_.filepath)) {
    project_views_.try_emplace(owner);
    return;
  }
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
    constexpr size_t kMaxRestoredViews = 64;
    if ((version != 1 && version != 2) || !state.at("views").is_array() ||
        state.at("views").size() > kMaxRestoredViews) {
      project_views_.try_emplace(owner);
      return;
    }
    if (version == 2) {
      const auto category = state.value("editor", std::string{});
      const auto editor = EditorRegistry::GetEditorTypeFromCategory(category);
      // Only switch editor category from .views.json when the user configured
      // Default Editor = Last Active (5). Never hijack an explicit Default
      // Editor or an editor the user just chose in the picker.
      if (user_settings_.prefs().default_editor == 5 &&
          startup_editor_hint_.empty() &&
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
    const std::string active_category = window_manager_.GetActiveCategory();
    for (const auto& view : state.at("views")) {
      const std::string kind = view.at("kind").get<std::string>();
      const auto& id = view.at("id");
      if (!id.is_number_integer() || id < 0 || id > 0xFFFF)
        continue;
      const std::string mode_str = view.value("mode", std::string("workbench"));
      const ProjectViewMode mode = (mode_str == "focused")
                                       ? ProjectViewMode::kFocused
                                       : ProjectViewMode::kWorkbench;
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
      const bool detached =
          HasNativeViewports() && view.at("detached").get<bool>();
      const auto* target = FindViewKind(kind);
      // Do not eagerly load and focus another editor's docked workbench tab
      // when the user explicitly opened a different editor.
      if (target && !detached && mode == ProjectViewMode::kWorkbench &&
          EditorRegistry::GetEditorCategory(target->editor) !=
              active_category) {
        continue;
      }
      const int target_id =
          (kind == "room" && mode == ProjectViewMode::kWorkbench &&
           startup_room)
              ? *startup_room
              : id.get<int>();
      if (target && version == 2 && !detached && layout_manager_ &&
          ImGui::GetCurrentContext() != nullptr) {
        const std::string panel_id = ProjectViewKey(kind, target_id, mode);
        const std::string resolved_panel =
            (mode == ProjectViewMode::kFocused) ? panel_id : target->panel;
        const auto name =
            window_manager_.GetWorkspaceWindowName(owner.first, resolved_panel);
        const ImGuiID host = layout_manager_->GetMainDockspaceId();
        const auto* center =
            host != 0 ? ImGui::DockBuilderGetCentralNode(host) : nullptr;
        const ImGuiID saved_dock = dock.value_or(0);
        if (host != 0) {
          ImGui::DockBuilderDockWindow(name.c_str(),
                                       IsDockInHost(saved_dock, host)
                                           ? saved_dock
                                           : (center ? center->ID : host));
        }
      }
      const auto status = OpenProjectView(
          kind, target_id,
          detached ? ProjectViewPlacement::kDetached
                   : ProjectViewPlacement::kDocked,
          /*focus=*/!detached && version == 2 && view.value("selected", false),
          /*restore=*/true, detached ? frame : std::nullopt, mode);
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
