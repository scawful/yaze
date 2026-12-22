// Related header
#include "dungeon_editor_v2.h"
#include "util/i18n/tr.h"

// C system headers
#include <cctype>
#include <cstdio>

// C++ standard library headers
#include <algorithm>
#include <array>
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

// Third-party library headers
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/types/span.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

// Project headers
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_entrance_edit_policy.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/dungeon_room_transfer.h"
#include "app/editor/dungeon/inspectors/door_editor_content.h"
#include "app/editor/dungeon/inspectors/palette_editor_content.h"
#include "app/editor/dungeon/selectors/object_selector_content.h"
#include "app/editor/dungeon/ui/window/custom_collision_panel.h"
#include "app/editor/dungeon/ui/window/dungeon_entrances_panel.h"
#include "app/editor/dungeon/ui/window/dungeon_fun_metrics_panel.h"
#include "app/editor/dungeon/ui/window/dungeon_room_properties_panel.h"
#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"
#include "app/editor/dungeon/ui/window/item_editor_panel.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "app/editor/dungeon/ui/window/object_coverage_panel.h"
#include "app/editor/dungeon/ui/window/object_tile_editor_panel.h"
#include "app/editor/dungeon/ui/window/overlay_manager_panel.h"
#include "app/editor/dungeon/ui/window/room_tag_editor_panel.h"
#include "app/editor/dungeon/ui/window/sprite_editor_panel.h"
#include "app/editor/dungeon/ui/window/water_fill_panel.h"
#include "app/editor/dungeon/widgets/dungeon_status_bar.h"
#include "app/editor/dungeon/workspace/dungeon_workbench_content.h"
#include "app/editor/dungeon/workspace/room_browser_content.h"
#include "app/editor/dungeon/workspace/room_graphics_content.h"
#include "app/editor/dungeon/workspace/room_matrix_content.h"
#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/commands/shortcut_manager.h"
#include "app/editor/system/session/hack_manifest_save_validation.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/emu/mesen/mesen_client_registry.h"
#include "app/emu/mesen/mesen_socket_client.h"
#include "app/emu/render/emulator_render_service.h"
#include "app/gfx/backend/irenderer.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "core/dungeon_stream_layout_adapter.h"
#include "core/features.h"
#include "core/project.h"
#include "rom/snes.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_editor_system.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_validator.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/object_dimensions.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/water_fill_zone.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {

namespace {

auto GraphicsObjectStamp(const zelda3::RoomObject& object) {
  return std::make_tuple(object.id_, object.x_, object.y_, object.size_,
                         object.GetLayerValue(), object.all_bgs_, object.lit_,
                         object.options(), object.block_behavior_layer(),
                         object.torch_reserved_bit());
}

bool SameGraphicsEntrance(const DungeonRenderContext& a,
                          const DungeonRenderContext& b) {
  return a.source == b.source && a.entrance_slot == b.entrance_slot &&
         a.effective_blockset() == b.effective_blockset() &&
         a.room_header_blockset == b.room_header_blockset &&
         a.owner_index == b.owner_index && a.owner_id == b.owner_id;
}

bool ProjectAdvertisesMinecartTracks(const project::YazeProject* project) {
  return project != nullptr && project->hack_manifest.loaded() &&
         project->hack_manifest.minecart_track_layout().source.has_value();
}

// Dungeon tools are hosted by the Workbench inspector's tool drawer. They also
// open standalone from shortcuts and canvas actions, and from the command
// palette.
WindowPresentationPolicy WorkbenchTool(std::string capability = std::string()) {
  return WindowPresentationPolicy::EmbeddedTool(std::move(capability))
      .WithHost("Dungeon Workbench inspector");
}

}  // namespace

void DungeonEditorV2::SetDependencies(const EditorDependencies& deps) {
  if (minecart_track_editor_panel_)
    minecart_track_editor_panel_->CancelNodePlacement();
  room_viewers_.ForEach([](int, std::unique_ptr<DungeonCanvasViewer>& viewer) {
    if (viewer)
      viewer->CancelMinecartGesture();
  });
  for (auto* viewer :
       {workbench_viewer_.get(), workbench_compare_viewer_.get()}) {
    if (viewer)
      viewer->CancelMinecartGesture();
  }
  minecart_collision_ownership_.clear();
  ++minecart_collision_generation_;
  const std::string path = deps.project ? deps.project->filepath : "";
  const bool project_changed =
      dependencies_.project != deps.project || preview_project_path_ != path;
  preview_project_path_ = path;
  Editor::SetDependencies(deps);
  room_selector_.SetProject(deps.project);
  abyss_gbc_.SetProject(deps.project);
  project_wall_kits_.SetProject(deps.project, &abyss_gbc_);
  InvalidateGraphicsKitIndex();
  if (entrance_navigator_panel_)
    entrance_navigator_panel_->SetProject(deps.project);
  if (room_matrix_panel_)
    room_matrix_panel_->SetProject(deps.project);
  if (workbench_matrix_)
    workbench_matrix_->SetProject(deps.project);
  // Dependency rebinding is the project-reload boundary even when the project
  // object is reused in place with a newly loaded manifest.
  InvalidateDungeonRenderContextCensus();
  if (project_changed) {
    pending_graphics_preview_entrance_.reset();
    automatic_entrance_preview_ = true;
    pinned_entrance_slot_ = -1;
    current_entrance_id_ = zelda3::kNumDungeonSpawnPoints;
    room_selector_.set_current_entrance_id(current_entrance_id_);
  }
  DropLocalEntranceContext();
  if (project_changed && is_loaded_) {
    ApplyEntranceRenderContextToLoadedRooms();
    RefreshEntranceCameraOverlays();
  }
  if (minecart_track_editor_panel_) {
    const absl::Status status =
        minecart_track_editor_panel_->RebindProjectContext(deps.project);
    if (!status.ok()) {
      LOG_WARN("DungeonEditorV2", "Minecart project rebind failed: %s",
               status.message());
    }
    ConfigureMinecartProjectCallbacks();
  }
  SyncDungeonEditorSystemStreamLayouts();
  if (expanded_catalog_attempted_) {
    ReloadExpandedEntityCatalog();
  }
}

void DungeonEditorV2::SyncDungeonEditorSystemStreamLayouts() {
  if (!dungeon_editor_system_) {
    return;
  }
  std::optional<zelda3::DungeonStreamLayout> object_layout;
  std::optional<zelda3::DungeonStreamLayout> sprite_layout;
  if (dependencies_.project && dependencies_.project->hack_manifest.loaded()) {
    const auto& manifest = dependencies_.project->hack_manifest;
    const auto load_cow = [&](core::DungeonStreamType type,
                              std::optional<zelda3::DungeonStreamLayout>* out) {
      const auto* manifest_layout = manifest.GetDungeonStreamLayout(type);
      if (manifest_layout == nullptr ||
          manifest_layout->strategy !=
              core::DungeonWriteStrategy::kCopyOnWrite) {
        return;
      }
      auto converted =
          core::ToDungeonStreamAllocatorLayout(type, *manifest_layout);
      if (converted.ok()) {
        *out = std::move(*converted);
      } else {
        LOG_WARN("DungeonEditorV2",
                 "Ignoring invalid COW dungeon stream layout: %s",
                 converted.status().message().data());
      }
    };
    load_cow(core::DungeonStreamType::kObjects, &object_layout);
    load_cow(core::DungeonStreamType::kSprites, &sprite_layout);
  }
  dungeon_editor_system_->SetDungeonStreamLayouts(std::move(object_layout),
                                                  std::move(sprite_layout));
}

void DungeonEditorV2::ConfigureMinecartProjectCallbacks() {
  if (minecart_track_editor_panel_ == nullptr) {
    return;
  }

  auto* editor_manager = static_cast<EditorManager*>(dependencies_.custom_data);
  const size_t session_id = dependencies_.session_id;
  minecart_track_editor_panel_->SetActiveRoom(current_room_id_);
  minecart_track_editor_panel_->SetTrackEditCallback(
      [this, editor_manager, session_id](const MinecartTrack& before,
                                         const MinecartTrack& after,
                                         bool move_cart) {
        if (editor_manager &&
            !editor_manager->IsCurrentProjectContextOwnedBySession(session_id))
          return absl::FailedPreconditionError(
              "Activate this dungeon project before editing tracks");
        return ApplyMinecartTrackEdit(before, after, move_cart);
      });
  minecart_track_editor_panel_->SetRailPaletteCallback([this]() {
    return object_selector_panel_ &&
           object_selector_panel_->DrawMinecartPalette();
  });
  minecart_track_editor_panel_->SetNodePlacementCallback(
      [this, editor_manager, session_id](
          int room, int x, int y,
          const MinecartNodeBrush& brush) -> absl::Status {
        if (editor_manager &&
            !editor_manager->IsCurrentProjectContextOwnedBySession(
                session_id)) {
          return absl::FailedPreconditionError(
              "Activate this dungeon project before placing track nodes");
        }
        return PlaceMinecartNode(room, x, y, brush);
      });
  minecart_track_editor_panel_->SetCollisionStampCallback(
      [this, editor_manager, session_id](
          int room, const zelda3::CustomCollisionMap& expected,
          const MinecartCollisionStamp& stamp) -> absl::Status {
        if (editor_manager &&
            !editor_manager->IsCurrentProjectContextOwnedBySession(
                session_id)) {
          return absl::FailedPreconditionError(
              "Activate this dungeon project before editing rails");
        }
        return ApplyMinecartCollisionStamp(room, expected, stamp);
      });
  minecart_track_editor_panel_->SetCollisionBatchApplyCallback(
      [this, editor_manager, session_id](
          const std::vector<zelda3::TrackCollisionResult>& preview,
          const zelda3::GeneratorOptions& options) -> absl::Status {
        if (editor_manager != nullptr &&
            !editor_manager->IsCurrentProjectContextOwnedBySession(
                session_id)) {
          return absl::FailedPreconditionError(
              "Minecart collision apply requires its project context to be "
              "active");
        }
        return ApplyMinecartCollisionBatch(preview, options);
      });
  minecart_track_editor_panel_->SetRailStrokeCallback(
      [this, editor_manager, session_id](
          int room, const zelda3::RailStrokePlan& plan) -> absl::Status {
        if (editor_manager != nullptr &&
            !editor_manager->IsCurrentProjectContextOwnedBySession(
                session_id)) {
          return absl::FailedPreconditionError(
              "Activate this dungeon project before drawing rails");
        }
        return ApplyMinecartRailStroke(room, plan);
      });
  minecart_track_editor_panel_->SetSwitchChannelCallback(
      [this, editor_manager, session_id](int room, size_t sprite_index,
                                         int new_channel) -> absl::Status {
        if (editor_manager != nullptr &&
            !editor_manager->IsCurrentProjectContextOwnedBySession(
                session_id)) {
          return absl::FailedPreconditionError(
              "Activate this dungeon project before linking switch channels");
        }
        return ApplyMinecartSwitchChannel(room, sprite_index, new_channel);
      });
  if (editor_manager == nullptr) {
    minecart_track_editor_panel_->SetProjectChangedCallback({});
    minecart_track_editor_panel_->SetProjectDraftChangedCallback({});
    minecart_track_editor_panel_->SetProjectSaveCallback({});
    return;
  }

  minecart_track_editor_panel_->SetProjectChangedCallback(
      [editor_manager, session_id](
          const project::DungeonOverlaySettings& overlay) -> absl::Status {
        if (!editor_manager->IsCurrentProjectContextOwnedBySession(
                session_id)) {
          return absl::FailedPreconditionError(
              "Minecart overlay edit requires its project context to be "
              "active");
        }
        editor_manager->GetCurrentProject()->dungeon_overlay = overlay;
        editor_manager->MarkCurrentProjectDirty();
        return absl::OkStatus();
      });
  minecart_track_editor_panel_->SetProjectDraftChangedCallback(
      [editor_manager, session_id]() -> absl::Status {
        if (!editor_manager->IsCurrentProjectContextOwnedBySession(
                session_id)) {
          return absl::FailedPreconditionError(
              "Minecart overlay draft requires its project context to be "
              "active");
        }
        editor_manager->MarkCurrentProjectDirty();
        return absl::OkStatus();
      });
  minecart_track_editor_panel_->SetProjectSaveCallback(
      [editor_manager, session_id]() -> absl::Status {
        if (!editor_manager->IsCurrentProjectContextOwnedBySession(
                session_id)) {
          return absl::FailedPreconditionError(
              "Minecart project save requires its project context to be "
              "active");
        }
        return editor_manager->SaveProject();
      });
}

absl::Status DungeonEditorV2::EnsureMinecartTrackEditorPanel() {
  if (minecart_track_editor_panel_ != nullptr) {
    return absl::OkStatus();
  }
  if (!ProjectAdvertisesMinecartTracks(dependencies_.project)) {
    return absl::FailedPreconditionError(
        "Minecart Tracks requires hack_manifest.minecart_tracks.source");
  }
  if (!core::FeatureFlags::get().kEnableCustomObjects &&
      dependencies_.toast_manager != nullptr) {
    dependencies_.toast_manager->Show(
        "Custom Objects is disabled. Minecart Tracks remains available, but "
        "custom-object ROM writes stay protected until the flag is enabled.",
        ToastType::kWarning);
  }
  if (dependencies_.window_manager != nullptr &&
      dependencies_.window_manager->GetActiveSessionId() !=
          dependencies_.session_id) {
    return absl::FailedPreconditionError(
        "Minecart Tracks can only be registered for the active project "
        "session");
  }

  auto minecart_panel = std::make_unique<MinecartTrackEditorPanel>();
  RETURN_IF_ERROR(minecart_panel->SetProject(dependencies_.project));
  minecart_panel->SetRooms(&rooms_);
  minecart_panel->SetRoomNavigationCallback(
      [this](int room_id) { OnRoomSelected(room_id); });

  minecart_track_editor_panel_ = minecart_panel.get();
  ConfigureMinecartProjectCallbacks();
  if (dependencies_.window_manager != nullptr) {
    dependencies_.window_manager->RegisterWindowContent(
        std::move(minecart_panel), WorkbenchTool("minecart_tracks"));
  } else {
    owned_minecart_track_editor_panel_ = std::move(minecart_panel);
  }

  room_viewers_.ForEach(
      [this](int, std::unique_ptr<DungeonCanvasViewer>& viewer) {
        if (viewer != nullptr) {
          viewer->SetMinecartTrackPanel(minecart_track_editor_panel_);
        }
      });
  if (workbench_viewer_ != nullptr) {
    workbench_viewer_->SetMinecartTrackPanel(minecart_track_editor_panel_);
  }
  if (workbench_compare_viewer_ != nullptr) {
    workbench_compare_viewer_->SetMinecartTrackPanel(
        minecart_track_editor_panel_);
  }
  if (workbench_panel_ != nullptr) {
    workbench_panel_->SetEmbeddedToolPanels(
        room_tag_editor_panel_, custom_collision_panel_, water_fill_panel_,
        minecart_track_editor_panel_, wall_kit_studio_panel_);
    workbench_panel_->SetObjectCoverageContent(object_coverage_panel_);
    workbench_panel_->SetFunMetricsContent(fun_metrics_panel_);
  }

  return absl::OkStatus();
}

void DungeonEditorV2::SynchronizeCustomObjectAssets() {
  const bool custom_objects_enabled =
      core::FeatureFlags::get().kEnableCustomObjects;
  const bool custom_objects_state_changed =
      custom_objects_enabled != observed_custom_objects_enabled_;
  const uint64_t generation =
      zelda3::CustomObjectManager::Get().asset_generation();
  if (generation == observed_custom_object_generation_ &&
      !custom_objects_state_changed) {
    return;
  }

  InvalidateDungeonRenderContextCensus();
  if (custom_objects_state_changed) {
    zelda3::DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }

  rooms_.ForEachMaterialized([](int, zelda3::Room& room) {
    room.MarkObjectsDirty();
    room.MarkLayoutDirty();
  });
  // Reload Assets also refreshes external sprite art in every session-owned
  // viewer, including hidden room windows and the comparison canvas.
  const auto invalidate_sprite_resources = [](DungeonCanvasViewer* viewer) {
    if (viewer != nullptr) {
      viewer->InvalidateExternalSpriteResources();
    }
  };
  room_viewers_.ForEach(
      [&](int, auto& viewer) { invalidate_sprite_resources(viewer.get()); });
  invalidate_sprite_resources(workbench_viewer_.get());
  invalidate_sprite_resources(workbench_compare_viewer_.get());
  if (object_selector_panel_ != nullptr) {
    object_selector_panel_->object_selector()
        .SynchronizeCustomObjectGeneration();
  }
  observed_custom_object_generation_ = generation;
  observed_custom_objects_enabled_ = custom_objects_enabled;
}

namespace {

bool IsWorkbenchNavigationWindowId(const std::string& card_id) {
  return card_id == DungeonEditorV2::kRoomSelectorId ||
         card_id == "dungeon.entrance_properties";
}

}  // namespace

namespace {

// Directory that holds the manifest-declared catalog JSON files, searched
// across code_folder, hack_manifest_file, and the project file directory.
// Empty when no directory contains every declared catalog.
std::filesystem::path FindExpandedCatalogProjectRoot(
    const project::YazeProject& project, const core::HackManifest& manifest) {
  std::vector<std::string> catalogs;
  if (manifest.expanded_objects().has_value()) {
    catalogs.push_back(manifest.expanded_objects()->catalog_path);
  }
  if (manifest.expanded_doors().has_value()) {
    catalogs.push_back(manifest.expanded_doors()->catalog_path);
  }
  if (catalogs.empty()) {
    return {};
  }
  auto has_all_catalogs = [&](const std::filesystem::path& dir) {
    if (dir.empty()) {
      return false;
    }
    return std::all_of(catalogs.begin(), catalogs.end(), [&](const auto& rel) {
      std::error_code ec;
      return std::filesystem::exists(dir / rel, ec);
    });
  };
  auto search_upward = [&](std::filesystem::path dir) -> std::filesystem::path {
    for (int depth = 0; depth < 4 && !dir.empty(); ++depth) {
      if (has_all_catalogs(dir)) {
        return dir;
      }
      const std::filesystem::path parent = dir.parent_path();
      if (parent == dir) {
        break;
      }
      dir = parent;
    }
    return {};
  };

  if (!project.code_folder.empty()) {
    const std::filesystem::path code_root(
        project.GetAbsolutePath(project.code_folder));
    if (has_all_catalogs(code_root)) {
      return code_root;
    }
  }
  if (!project.hack_manifest_file.empty()) {
    const auto found =
        search_upward(std::filesystem::path(
                          project.GetAbsolutePath(project.hack_manifest_file))
                          .parent_path());
    if (!found.empty()) {
      return found;
    }
  }
  if (!project.filepath.empty()) {
    const auto found =
        search_upward(std::filesystem::path(project.filepath).parent_path());
    if (!found.empty()) {
      return found;
    }
  }
  return {};
}

}  // namespace

DungeonEditorV2::DungeonEditorV2(Rom* rom)
    : rom_(rom), room_loader_(rom), room_selector_(rom), rooms_(rom) {
  type_ = EditorType::kDungeon;
  if (rom) {
    dungeon_editor_system_ = zelda3::CreateDungeonEditorSystem(rom);
  }
}

DungeonEditorV2::~DungeonEditorV2() {
  if (palette_listener_id_ >= 0) {
    gfx::Arena::Get().UnregisterPaletteListener(palette_listener_id_);
    palette_listener_id_ = -1;
  }

  PrepareForSessionTeardown();
}

void DungeonEditorV2::PrepareForSessionTeardown() {
  SetRoomReview({}, {});
  dungeon_render_context_census_shutdown_ = true;
  InvalidateDungeonRenderContextCensus();
  if (workbench_matrix_) {
    workbench_panel_->SetNavigationPanels(nullptr, nullptr);
    workbench_panel_->SetFocusedCallback({});
    workbench_panel_->SetEditObjectTilesCallback({});
    workbench_matrix_->DetachRuntimeContext();
    workbench_matrix_.reset();
  } else if (workbench_panel_) {
    workbench_panel_->SetEditObjectTilesCallback({});
  }
  if (room_matrix_panel_) {
    room_matrix_panel_->DetachRuntimeContext();
    room_matrix_panel_ = nullptr;
  }
  // Clear runtime references in panels BEFORE editor-owned rooms and viewers are
  // destroyed. WorkspaceWindowManager panels may outlive this editor session.
  DetachExpandedEntityCatalog();
  if (room_graphics_panel_) {
    room_graphics_panel_->DetachRuntimeContext();
    room_graphics_panel_ = nullptr;
  }
  if (object_tile_editor_panel_) {
    object_tile_editor_panel_->Close();
    object_tile_editor_panel_->SetStandardWritePreflightCallback({});
    object_tile_editor_panel_->SetTilesAppliedCallback({});
    object_tile_editor_panel_->SetGraphicsSaveOwner({});
    object_tile_editor_panel_ = nullptr;
  }
  if (object_selector_panel_) {
    object_selector_panel_->DetachRuntimeContext();
    object_selector_panel_ = nullptr;
  }
  if (door_editor_panel_) {
    door_editor_panel_->SetCanvasViewer(nullptr);
    door_editor_panel_ = nullptr;
  }
  if (sprite_editor_panel_) {
    sprite_editor_panel_->SetCanvasViewer(nullptr);
    sprite_editor_panel_ = nullptr;
  }
  if (item_editor_panel_) {
    item_editor_panel_->SetCanvasViewer(nullptr);
    item_editor_panel_ = nullptr;
  }
  if (custom_collision_panel_) {
    custom_collision_panel_->SetCanvasViewer(nullptr);
    custom_collision_panel_->SetInteraction(nullptr);
    custom_collision_panel_ = nullptr;
  }
  if (water_fill_panel_) {
    water_fill_panel_->SetCanvasViewer(nullptr);
    water_fill_panel_->SetInteraction(nullptr);
    water_fill_panel_ = nullptr;
  }
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->DetachRuntimeContext();
    minecart_track_editor_panel_ = nullptr;
  }
  if (wall_kit_studio_panel_) {
    wall_kit_studio_panel_->SetCanvasViewer(nullptr);
    wall_kit_studio_panel_->SetRom(nullptr);
    wall_kit_studio_panel_ = nullptr;
  }
  if (fun_metrics_panel_) {
    fun_metrics_panel_->SetRom(nullptr);
    fun_metrics_panel_->SetProject(nullptr);
    fun_metrics_panel_->SetRooms(nullptr);
    fun_metrics_panel_->SetJumpToRoomCallback({});
    fun_metrics_panel_ = nullptr;
  }
}

void DungeonEditorV2::ReloadExpandedEntityCatalog() {
  DetachExpandedEntityCatalog();
  expanded_catalog_attempted_ = true;
  if (rom_ == nullptr || !rom_->is_loaded()) {
    return;
  }

  const core::HackManifest* manifest =
      dependencies_.project != nullptr &&
              dependencies_.project->hack_manifest.loaded()
          ? &dependencies_.project->hack_manifest
          : nullptr;
  std::filesystem::path manifest_root;
  if (manifest != nullptr) {
    manifest_root =
        FindExpandedCatalogProjectRoot(*dependencies_.project, *manifest);
  }
  std::filesystem::path code_folder;
  if (dependencies_.project != nullptr &&
      !dependencies_.project->code_folder.empty()) {
    code_folder = dependencies_.project->GetAbsolutePath(
        dependencies_.project->code_folder);
  }
  auto loaded = zelda3::ExpandedEntityCatalog::LoadFromRomWithProjectFallback(
      *rom_, manifest, manifest_root, code_folder);
  if (!loaded.ok()) {
    LOG_WARN("DungeonEditorV2", "Failed to load expanded entity catalog: %s",
             std::string(loaded.status().message()).c_str());
    return;
  }
  expanded_catalog_.emplace(*std::move(loaded));
  ApplyExpandedEntityCatalog(&*expanded_catalog_);
}

void DungeonEditorV2::EnsureExpandedEntityCatalog() {
  if (!expanded_catalog_attempted_ && rom_ != nullptr && rom_->is_loaded()) {
    ReloadExpandedEntityCatalog();
  }
}

void DungeonEditorV2::DetachExpandedEntityCatalog() {
  ApplyExpandedEntityCatalog(nullptr);
  expanded_catalog_.reset();
  expanded_catalog_attempted_ = false;
}

void DungeonEditorV2::ApplyExpandedEntityCatalog(
    const zelda3::ExpandedEntityCatalog* catalog) {
  if (object_selector_panel_) {
    object_selector_panel_->SetExpandedEntityCatalog(catalog);
  }
  if (door_editor_panel_) {
    door_editor_panel_->SetExpandedEntityCatalog(catalog);
  }
  rooms_.ForEachMaterialized([catalog](int, zelda3::Room& room) {
    room.SetExpandedEntityCatalog(catalog);
  });
  room_viewers_.ForEach(
      [this, catalog](int, std::unique_ptr<DungeonCanvasViewer>& viewer) {
        ApplyExpandedEntityCatalogToViewer(viewer.get(), catalog);
      });
  ApplyExpandedEntityCatalogToViewer(workbench_viewer_.get(), catalog);
  ApplyExpandedEntityCatalogToViewer(workbench_compare_viewer_.get(), catalog);
}

void DungeonEditorV2::ApplyExpandedEntityCatalogToRoom(int room_id) {
  const auto* catalog = ExpandedEntityCatalogForRoom(room_id);
  auto* room = rooms_.GetIfMaterialized(room_id);
  if (room != nullptr && room->expanded_catalog() != catalog) {
    room->SetExpandedEntityCatalog(catalog);
  }
}

const zelda3::ExpandedEntityCatalog*
DungeonEditorV2::ExpandedEntityCatalogForRoom(int room_id) {
  EnsureExpandedEntityCatalog();
  if (wall_kit_studio_panel_ &&
      wall_kit_studio_panel_->ExpandedPreviewForRoom(room_id))
    return wall_kit_studio_panel_->ExpandedPreviewForRoom(room_id);
  return expanded_entity_catalog();
}

void DungeonEditorV2::PrepareMatrixPreviewRoom(zelda3::Room& preview) {
  const auto* catalog = ExpandedEntityCatalogForRoom(preview.id());
  if (preview.expanded_catalog() != catalog) {
    preview.SetExpandedEntityCatalog(catalog);
    preview.MarkGraphicsDirty();
  }
  // Wall kit, then Abyss style: the canvas applies both, in this order.
  project_wall_kits_.ApplyToRoom(preview);
  abyss_gbc_.ApplyToRoom(preview);

  // An open room may be trying out another wall kit. Show the same one.
  using Mode = zelda3::Room::WallKitPreviewMode;
  const auto* source = rooms_.GetIfMaterialized(preview.id());
  if (source != nullptr &&
      source->wall_kit_preview_mode() == Mode::kCustomProfile &&
      source->custom_wall_profile_override().has_value()) {
    if (preview.custom_wall_profile_override() !=
        source->custom_wall_profile_override()) {
      preview.SetCustomWallProfilePreview(
          *source->custom_wall_profile_override());
    }
  } else {
    preview.SetWallKitPreviewMode(
        source ? source->wall_kit_preview_mode() : Mode::kAuto,
        source ? source->forced_wall_kit_profile_id() : 0);
  }
}

void DungeonEditorV2::ApplyExpandedEntityCatalogToViewer(
    DungeonCanvasViewer* viewer, const zelda3::ExpandedEntityCatalog* catalog) {
  if (viewer == nullptr) {
    return;
  }
  viewer->object_interaction()
      .entity_coordinator()
      .door_handler()
      .SetExpandedEntityCatalog(catalog);
}

absl::Status DungeonEditorV2::RefreshRomBackedState() {
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  DropRoomReviewCache();

  if (zelda3::Oosr2RoomInspection::HasDescriptor(rom_->vector())) {
    RETURN_IF_ERROR(zelda3::Oosr2RoomInspection::Open(rom_->vector()).status());
    // A split-room-only cartridge can still use the matrix when its entrance
    // tables are unavailable. Never carry preview data across a ROM reload.
    entrances_ = {};
    spawn_points_ = {};
    const auto status = room_loader_.LoadRoomEntrances(entrances_);
    if (!status.ok()) {
      LOG_WARN("DungeonEditorV2", "Entrance previews unavailable: %s",
               status.message().data());
    }
    RETURN_IF_ERROR(room_loader_.LoadDungeonSpawnPoints(spawn_points_));
    InvalidateDungeonRenderContextCensus();
    // The expanded matrix reads each row from the current ROM. Clear history
    // captured against the pre-reload image, even when the Rom address is stable.
    undo_manager_.Clear();
    if (room_matrix_panel_)
      room_matrix_panel_->InvalidatePreviewCache();
    if (workbench_matrix_)
      workbench_matrix_->InvalidatePreviewCache();
    // Compiled output is inspection-only. A staged authoring ROM keeps the
    // vanilla loaders, so its rooms reload through the normal path below.
    if (zelda3::IsCompiledSplitTableRom(rom_->vector()))
      return absl::OkStatus();
  }

  room_loader_.SetRom(rom_);
  room_loader_.SetGameData(game_data_);

  std::array<zelda3::RoomEntrance, zelda3::kNumDungeonEntranceSlots>
      refreshed_entrances;
  std::array<zelda3::DungeonSpawnPoint, zelda3::kNumDungeonSpawnPoints>
      refreshed_spawn_points;
  RETURN_IF_ERROR(room_loader_.LoadRoomEntrances(refreshed_entrances));
  RETURN_IF_ERROR(room_loader_.LoadDungeonSpawnPoints(refreshed_spawn_points));

  struct RefreshedRoom {
    int room_id;
    zelda3::Room room;
  };
  std::vector<std::pair<int, bool>> materialized_rooms;
  rooms_.ForEachMaterialized(
      [&materialized_rooms](int room_id, const zelda3::Room& room) {
        materialized_rooms.emplace_back(room_id, room.IsLoaded());
      });

  std::vector<RefreshedRoom> refreshed_rooms;
  refreshed_rooms.reserve(materialized_rooms.size());
  for (const auto& [room_id, was_loaded] : materialized_rooms) {
    zelda3::Room refreshed_room;
    if (was_loaded) {
      RETURN_IF_ERROR(room_loader_.LoadRoom(room_id, refreshed_room));
    } else {
      refreshed_room = zelda3::LoadRoomHeaderFromRom(rom_, room_id);
      refreshed_room.SetGameData(game_data_);
    }
    refreshed_rooms.push_back({room_id, std::move(refreshed_room)});
  }

  // All ROM reads succeeded. Clear every interaction that can retain indices
  // into Room vectors before replacing any Room contents.
  if (object_selector_panel_) {
    object_selector_panel_->CancelPlacement();
    object_selector_panel_->object_selector().InvalidatePreviewCache();
  }
  if (object_tile_editor_panel_) {
    object_tile_editor_panel_->Close();
  }
  if (workbench_matrix_) {
    workbench_matrix_->InvalidatePreviewCache();
  }
  if (room_matrix_panel_) {
    room_matrix_panel_->InvalidatePreviewCache();
  }
  auto prepare_viewer = [this](DungeonCanvasViewer* viewer, int room_id) {
    if (viewer) {
      viewer->RefreshRomBackedState(rom_, game_data_, &rooms_, room_id);
    }
  };
  room_viewers_.ForEach(
      [&prepare_viewer](int room_id,
                        std::unique_ptr<DungeonCanvasViewer>& viewer) {
        prepare_viewer(viewer.get(), room_id);
      });
  prepare_viewer(workbench_viewer_.get(), current_room_id_);
  const int compare_room_id =
      workbench_compare_viewer_ &&
              IsValidRoomId(workbench_compare_viewer_->current_room_id())
          ? workbench_compare_viewer_->current_room_id()
          : current_room_id_;
  prepare_viewer(workbench_compare_viewer_.get(), compare_room_id);

  if (dungeon_editor_system_) {
    dungeon_editor_system_->ClearHistory();
    if (auto object_editor = dungeon_editor_system_->GetObjectEditor()) {
      (void)object_editor->ClearSelection();
      object_editor->ClearHistory();
    }
  }
  undo_manager_.Clear();
  save_transaction_snapshot_.reset();
  pending_undo_ = {};
  minecart_collision_ownership_.clear();
  ++minecart_collision_generation_;
  has_pending_undo_ = false;
  pending_collision_undo_ = {};
  pending_water_fill_undo_ = {};
  pending_entity_undo_ = {};
  pending_selection_undo_ = {};
  pending_swap_ = {};
  exchange_pending_ = false;
  pending_room_swaps_.clear();
  pending_workflow_mode_ = {};
  pending_standalone_tool_window_ = {};
  undo_restore_triggered_ping_ = false;

  room_selector_.SetRom(rom_);
  rooms_.SetRom(rom_);
  rooms_.SetGameData(game_data_);
  for (auto& refreshed : refreshed_rooms) {
    auto* room = rooms_.GetIfMaterialized(refreshed.room_id);
    if (room) {
      *room = std::move(refreshed.room);
    }
  }
  entrances_ = std::move(refreshed_entrances);
  spawn_points_ = std::move(refreshed_spawn_points);
  InvalidateDungeonRenderContextCensus();
  // The entrance tables were just replaced; a local slot may now name another
  // room's entrance. The load-wide re-apply below resolves every room again.
  local_entrance_slot_ = -1;
  local_entrance_room_ = -1;
  ReloadWaterFillZones();
  // Refreshed rooms were move-assigned and lost their catalog pointer.
  ReloadExpandedEntityCatalog();

  room_selector_.set_rooms(&rooms_);
  room_selector_.set_entrances(&entrances_);
  room_selector_.set_spawn_points(&spawn_points_);
  room_selector_.set_current_entrance_id(current_entrance_id_);

  if (dungeon_editor_system_) {
    dungeon_editor_system_->SetGameData(game_data_);
    SyncDungeonEditorSystemStreamLayouts();
    auto* current_room = IsValidRoomId(current_room_id_)
                             ? rooms_.GetIfMaterialized(current_room_id_)
                             : nullptr;
    RETURN_IF_ERROR(dungeon_editor_system_->RefreshRomBackedState(
        current_room, current_room_id_));
  }

  current_palette_.clear();
  current_palette_group_ = gfx::PaletteGroup{};
  current_palette_id_ = 0;
  current_palette_group_id_ = 0;
  if (auto* current_room = rooms_.GetIfMaterialized(current_room_id_);
      current_room && game_data_ &&
      !game_data_->palette_groups.dungeon_main.empty()) {
    const int resolved_palette_id = current_room->ResolveDungeonPaletteId();
    current_palette_id_ =
        resolved_palette_id >= 0 &&
                resolved_palette_id <
                    static_cast<int>(
                        game_data_->palette_groups.dungeon_main.size())
            ? static_cast<uint64_t>(resolved_palette_id)
            : 0;
    current_palette_group_id_ = current_palette_id_;
    current_palette_ =
        game_data_->palette_groups.dungeon_main[current_palette_id_];
    current_palette_group_ = zelda3::BuildDungeonRenderPaletteGroupFromGameData(
        current_palette_, game_data_);
  }

  if (is_loaded_) {
    palette_editor_.Initialize(game_data_);
    palette_editor_.SetDungeonRenderPaletteMode(true);
    palette_editor_.SetCurrentPaletteId(current_palette_id_);
  }

  auto bind_viewer = [this](DungeonCanvasViewer* viewer, int room_id) {
    if (!viewer) {
      return;
    }
    RefreshViewerRuntimeContext(viewer, room_id, /*rebind_project=*/true);
    ApplyEntranceRenderContext(room_id);
  };
  room_viewers_.ForEach(
      [&bind_viewer](int room_id,
                     std::unique_ptr<DungeonCanvasViewer>& viewer) {
        bind_viewer(viewer.get(), room_id);
      });
  bind_viewer(workbench_viewer_.get(), current_room_id_);
  bind_viewer(workbench_compare_viewer_.get(), compare_room_id);
  // Move-assigned rooms lost their render-local context. Restore it for every
  // loaded room, not only the ones a viewer is bound to.
  ApplyEntranceRenderContextToLoadedRooms();

  if (object_selector_panel_) {
    object_selector_panel_->SetContext({rom_, game_data_});
    object_selector_panel_->SetRooms(&rooms_);
    object_selector_panel_->SetCurrentRoom(current_room_id_);
    object_selector_panel_->SetCurrentPaletteGroup(current_palette_group_);
  }
  if (room_graphics_panel_) {
    room_graphics_panel_->SetCurrentPaletteGroup(current_palette_group_);
  }
  if (object_tile_editor_panel_) {
    object_tile_editor_panel_->SetCurrentPaletteGroup(current_palette_group_);
  }
  if (room_tag_editor_panel_) {
    room_tag_editor_panel_->SetRooms(&rooms_);
  }
  if (wall_kit_studio_panel_) {
    wall_kit_studio_panel_->SetRom(rom_);
    wall_kit_studio_panel_->SetProject(dependencies_.project);
    wall_kit_studio_panel_->SetRooms(&rooms_);
  }
  if (object_coverage_panel_) {
    object_coverage_panel_->SetProject(dependencies_.project);
    object_coverage_panel_->SetRooms(&rooms_);
  }
  if (fun_metrics_panel_) {
    fun_metrics_panel_->SetRom(rom_);
    fun_metrics_panel_->SetProject(dependencies_.project);
    fun_metrics_panel_->SetRooms(&rooms_);
    fun_metrics_panel_->SetCurrentRoomId(current_room_id_);
  }
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->SetRooms(&rooms_);
  }
  if (workbench_panel_) {
    workbench_panel_->SetRom(rom_);
  }

  DungeonCanvasViewer* current_viewer = nullptr;
  if (IsWorkbenchWorkflowEnabled()) {
    current_viewer = workbench_viewer_.get();
  } else if (auto* viewer = room_viewers_.Get(current_room_id_)) {
    current_viewer = viewer->get();
  }
  if (current_viewer) {
    SyncPanelsToRoom(current_room_id_);
  }

  // This editor-level refresh is used for same-address ROM replacement and
  // revert. Ordinary room navigation refreshes only its canvas viewer.
  selection_clipboard_ = {};
  return absl::OkStatus();
}

void DungeonEditorV2::ReloadWaterFillZones() {
  rooms_.ForEachMaterialized([](int, zelda3::Room& room) {
    room.ClearWaterFillZone();
    room.ClearWaterFillDirty();
  });

  bool legacy_imported = false;
  const bool water_fill_save_enabled =
      core::FeatureFlags::get().dungeon.kSaveWaterFillZones;
  std::vector<zelda3::WaterFillZoneEntry> zones;

  auto zones_or = zelda3::LoadWaterFillTable(rom_);
  if (zones_or.ok()) {
    zones = std::move(zones_or.value());
  } else {
    LOG_WARN("DungeonEditorV2", "WaterFillTable parse failed: %s",
             zones_or.status().message().data());
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          absl::StrFormat("WaterFill table parse failed: %s",
                          zones_or.status().message()),
          ToastType::kWarning);
    }
  }

  if (zones.empty()) {
    std::string sym_path;
    if (dependencies_.project &&
        !dependencies_.project->symbols_filename.empty()) {
      sym_path = dependencies_.project->GetAbsolutePath(
          dependencies_.project->symbols_filename);
    }
    auto legacy_or = zelda3::LoadLegacyWaterGateZones(rom_, sym_path);
    if (legacy_or.ok()) {
      zones = std::move(legacy_or.value());
      legacy_imported = !zones.empty();
    } else {
      LOG_WARN("DungeonEditorV2", "Legacy water gate import failed: %s",
               legacy_or.status().message().data());
    }
  }

  for (const auto& z : zones) {
    if (z.room_id < 0 || z.room_id >= static_cast<int>(rooms_.size())) {
      continue;
    }
    auto& room = rooms_[z.room_id];
    room.set_water_fill_sram_bit_mask(z.sram_bit_mask);
    for (uint16_t off : z.fill_offsets) {
      const int x = static_cast<int>(off % 64);
      const int y = static_cast<int>(off / 64);
      room.SetWaterFillTile(x, y, true);
    }

    // A passive legacy import is pending migration only when this project is
    // allowed to write the WaterFill table. Otherwise retain the overlay as
    // read-only reference data without creating unsavable room dirtiness.
    if (!legacy_imported || !water_fill_save_enabled) {
      room.ClearWaterFillDirty();
    }
  }

  if (legacy_imported && dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(
        water_fill_save_enabled
            ? "Imported legacy water gate zones (save to write new table)"
            : "Loaded legacy water gate zones read-only (WaterFill saving is "
              "disabled)",
        ToastType::kInfo);
  }
}

void DungeonEditorV2::Initialize() {
  if (dependencies_.renderer) {
    renderer_ = dependencies_.renderer;
  }
  room_selector_.SetProject(dependencies_.project);
  const bool rom_changed = dependencies_.rom && dependencies_.rom != rom_;
  if (rom_changed) {
    SetRom(dependencies_.rom);
    // The system owns ROM-backed views; ensure it matches the current ROM.
    dungeon_editor_system_.reset();
  }
  if (rom_ && !dungeon_editor_system_) {
    dungeon_editor_system_ = zelda3::CreateDungeonEditorSystem(rom_);
    if (game_data_) {
      dungeon_editor_system_->SetGameData(game_data_);
    }
  }
  SyncDungeonEditorSystemStreamLayouts();

  // Setup docking class for room windows
  room_window_class_.DockingAllowUnclassed = true;
  room_window_class_.DockingAlwaysTabBar = true;

  if (!dependencies_.window_manager)
    return;
  auto* window_manager = dependencies_.window_manager;
  const auto shortcut_hint =
      [this](const char* id,
             std::vector<ImGuiKey> default_keys) -> std::string {
    if (dependencies_.shortcut_manager != nullptr) {
      const std::string live =
          dependencies_.shortcut_manager->GetDisplayString(id);
      if (!live.empty()) {
        return live;
      }
    }
    return PrintShortcut(default_keys);
  };

  // Legacy panel IDs persisted in older layouts/settings.
  window_manager->RegisterPanelAlias("dungeon.object_tools", kObjectSelectorId);
  window_manager->RegisterPanelAlias("dungeon.entrances",
                                     "dungeon.entrance_properties");
  window_manager->RegisterPanelAlias(kEntranceListId,
                                     "dungeon.entrance_properties");

  // Register panels with WorkspaceWindowManager (no boolean flags - visibility is
  // managed entirely by WorkspaceWindowManager::ShowPanel/HidePanel/IsPanelVisible)
  // No default chord: Ctrl+Shift+W is reserved for Close Session. Toggle via
  // View / Window Browser / command palette instead.
  window_manager->RegisterPanel(
      {.card_id = "dungeon.workbench",
       .display_name = "Dungeon Workbench",
       .window_title = " Dungeon Workbench",
       .icon = ICON_MD_WORKSPACES,
       .category = "Dungeon",
       .workflow_group = "Core",
       .presentation = WindowPresentationPolicy::CoreWorkspace(),
       .shortcut_hint = "",
       .visibility_flag = nullptr,
       .priority = 5,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM to edit dungeon rooms"});

  window_manager->RegisterPanel(
      {.card_id = kRoomSelectorId,
       .display_name = "Room List",
       .window_title = " Room List",
       .icon = ICON_MD_LIST,
       .category = "Dungeon",
       .workflow_group = "Core",
       .presentation = {.role = WindowPresentationRole::kOptionalPopOut,
                        .default_host = WindowDefaultHost::kWorkspace,
                        .list_in_window_browser = false,
                        .allow_popout = true,
                        .declared = true},
       .shortcut_hint = shortcut_hint(
           "dungeon.open_room_list", {ImGuiMod_Ctrl, ImGuiMod_Alt, ImGuiKey_L}),
       .shortcut_scope = WindowDescriptor::ShortcutScope::kEditor,
       .visibility_flag = nullptr,
       .priority = 20,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM to browse dungeon rooms"});

  window_manager->RegisterPanel(
      {.card_id = "dungeon.entrance_properties",
       .display_name = "Entrances",
       .window_title = " Entrances",
       .icon = ICON_MD_DOOR_FRONT,
       .category = "Dungeon",
       .workflow_group = "Core",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint =
           shortcut_hint("dungeon.open_entrances",
                         {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiKey_E}),
       .shortcut_scope = WindowDescriptor::ShortcutScope::kEditor,
       .visibility_flag = nullptr,
       .priority = 25,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM to browse and edit dungeon entrances"});

  window_manager->RegisterPanel(
      {.card_id = kRoomMatrixId,
       .display_name = "Room Matrix",
       .window_title = " Room Matrix",
       .icon = ICON_MD_GRID_VIEW,
       .category = "Dungeon",
       .workflow_group = "Core",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = shortcut_hint(
           "dungeon.open_matrix", {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiKey_M}),
       .shortcut_scope = WindowDescriptor::ShortcutScope::kEditor,
       .visibility_flag = nullptr,
       .priority = 30,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM to view the room matrix"});

  window_manager->RegisterPanel(
      {.card_id = kRoomGraphicsId,
       .display_name = "Room Graphics",
       .window_title = " Room Graphics",
       .icon = ICON_MD_IMAGE,
       .category = "Dungeon",
       .workflow_group = "Editors",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint =
           shortcut_hint("dungeon.open_room_graphics",
                         {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiKey_G}),
       .shortcut_scope = WindowDescriptor::ShortcutScope::kEditor,
       .visibility_flag = nullptr,
       .priority = 50,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM to view room graphics"});

  window_manager->RegisterPanel(
      {.card_id = kObjectSelectorId,
       .display_name = "Object Selector",
       .window_title = " Object Selector",
       .icon = ICON_MD_CATEGORY,
       .category = "Dungeon",
       .workflow_group = "Editors",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "",
       .visibility_flag = nullptr,
       .priority = 60,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM to browse dungeon objects"});

  window_manager->RegisterPanel(
      {.card_id = kDoorEditorId,
       .display_name = "Door Editor",
       .window_title = " Door Editor",
       .icon = ICON_MD_DOOR_FRONT,
       .category = "Dungeon",
       .workflow_group = "Editors",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       .shortcut_hint = "",
       .visibility_flag = nullptr,
       .priority = 69,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM to edit dungeon doors"});

  window_manager->RegisterPanel(
      {.card_id = kPaletteEditorId,
       .display_name = "Palette Editor",
       .window_title = " Palette Editor",
       .icon = ICON_MD_PALETTE,
       .category = "Dungeon",
       .workflow_group = "Editors",
       .presentation = WindowPresentationPolicy::OptionalPopOut(),
       // Avoid conflicting with the global Command Palette (Ctrl/Cmd+Shift+P).
       .shortcut_hint = shortcut_hint(
           "dungeon.open_palette",
           {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt, ImGuiKey_P}),
       .shortcut_scope = WindowDescriptor::ShortcutScope::kEditor,
       .visibility_flag = nullptr,
       .priority = 70,
       .enabled_condition = [this]() { return rom_ && rom_->is_loaded(); },
       .disabled_tooltip = "Load a ROM to edit dungeon palettes"});

  // Show default panels on startup.
  // Workbench mode intentionally suppresses parallel standalone defaults to
  // avoid two competing workflows being open at once.
  SetWorkbenchWorkflowMode(core::FeatureFlags::get().dungeon.kUseWorkbench,
                           /*show_toast=*/false);

  // Wire intent-aware callback for double-click / context menu and label/color edits
  room_selector_.SetRoomSelectedWithIntentCallback(
      [this](int room_id, RoomSelectionIntent intent) {
        OnRoomSelected(room_id, intent);
      });
  if (dependencies_.show_history) {
    room_selector_.SetHistoryCallback([this](int room_id) {
      dependencies_.show_history(EditorType::kDungeon, room_id);
    });
  }
  room_selector_.SetRoomLabelEditCallback(
      [this](int room_id, std::optional<std::string> label) {
        return ApplyRoomLabelEdit(room_id, std::move(label));
      });
  room_selector_.SetGroupLabelEditCallback(
      [this](const std::string& group_key, std::optional<std::string> label) {
        return ApplyDungeonGroupLabelEdit(group_key, std::move(label));
      });
  room_selector_.SetGroupColorEditCallback(
      [this](const std::string& group_key, std::optional<ImU32> color) {
        return ApplyDungeonGroupColorEdit(group_key, color);
      });
  // Menu picks close the menu, so failures need a toast. The New Dungeon
  // popup stays open and shows its own.
  const auto assign_room = [this](
                               int room_id, const std::string& dungeon_id,
                               const std::optional<core::NewDungeon>& create) {
    const auto status = AssignRoomToDungeon(room_id, dungeon_id, create);
    if (!status.ok() && !create && dependencies_.toast_manager)
      dependencies_.toast_manager->Show(std::string(status.message()),
                                        ToastType::kError);
    return status;
  };
  room_selector_.SetRoomAssignCallback(assign_room);

  // Register WindowContent instances
  window_manager->RegisterWindowContent(std::make_unique<RoomBrowserContent>(
      &room_selector_, [this](int room_id) { OnRoomSelected(room_id); }));
  window_manager->RegisterWindowContent(
      std::make_unique<DungeonRoomPropertiesPanel>(
          &current_room_id_, &rooms_,
          [this]() { return GetViewerForRoom(current_room_id_); },
          [this]() { return rom_ != nullptr && rom_->is_loaded(); }));

  auto make_matrix = [this, assign_room]() {
    auto matrix_panel = std::make_unique<RoomMatrixContent>(
        &current_room_id_, &active_rooms_,
        [this](int room_id) { OnRoomSelected(room_id); },
        [this](int old_room, int new_room) {
          SwapRoomInPanel(old_room, new_room);
        },
        &rooms_);
    matrix_panel->SetExchangeCallback(
        [this](int a, int b, std::string* review) {
          return PrepareRoomExchange(a, b, review);
        });
    matrix_panel->SetRoomAssignCallback(assign_room);
    matrix_panel->SetArrivalMenu([this](int id) {
      std::vector<gui::MenuItemSpec> items;
      for (int slot : RoomArrivalSlots(id)) {
        items.emplace_back(
            absl::StrFormat("Camera - %s", DungeonEntrancePreviewLabel(slot)),
            [this, slot, id]() {
              const auto current = RoomArrivalSlots(id);
              if (std::find(current.begin(), current.end(), slot) ==
                  current.end())
                return;
              OnEntranceSelected(slot);
              if (IsWorkbenchWorkflowEnabled() && workbench_panel_) {
                workbench_panel_->FocusEntranceBrowser();
                OpenWindow("dungeon.workbench");
              } else {
                OpenWindow("dungeon.entrance_properties");
              }
            });
      }
      return items;
    });
    matrix_panel->SetExpandedCreationCallback(
        [this](int id) { return CreateExpandedRoom(id); });
    matrix_panel->SetExpandedObjectCallback(
        [this](int id, zelda3::SplitRoomObjectPlacement object) {
          return PlaceExpandedRoomObject(id, object);
        });
    matrix_panel->SetRoomIntentCallback(
        [this](int room_id, RoomSelectionIntent intent) {
          OnRoomSelected(room_id, intent);
        });
    matrix_panel->SetCensusManifestProvider(
        [this]() -> const core::HackManifest* {
          return dependencies_.project ? &dependencies_.project->hack_manifest
                                       : nullptr;
        });
    matrix_panel->SetPreviewEntranceBlocksetResolver([this](int room_id) {
      return ResolveSelectedEntranceBlocksetForRoom(room_id);
    });
    matrix_panel->SetPreviewRoomPreparer(
        [this](zelda3::Room& preview) { PrepareMatrixPreviewRoom(preview); });
    matrix_panel->SetProject(dependencies_.project);
    return matrix_panel;
  };
  auto matrix_panel = make_matrix();
  room_matrix_panel_ = matrix_panel.get();
  window_manager->RegisterWindowContent(std::move(matrix_panel));
  workbench_matrix_ = make_matrix();

  {
    auto workbench = std::make_unique<DungeonWorkbenchContent>(
        &room_selector_, &current_room_id_,
        [this](int room_id) { OnRoomSelected(room_id); },
        [this](int room_id, RoomSelectionIntent intent) {
          OnRoomSelected(room_id, intent);
        },
        [this](int room_id) {
          auto status = SaveRoom(room_id);
          if (!status.ok()) {
            LOG_ERROR("DungeonEditorV2", "Apply Room failed: %s",
                      status.message().data());
            if (dependencies_.toast_manager) {
              dependencies_.toast_manager->Show(
                  absl::StrFormat("Apply Room failed: %s", status.message()),
                  ToastType::kError);
            }
            return;
          }
          if (dependencies_.toast_manager) {
            dependencies_.toast_manager->Show("Applied room to ROM buffer",
                                              ToastType::kSuccess);
          }
        },
        [this]() { SaveAllRooms(); }, [this]() { return GetWorkbenchViewer(); },
        [this](int room_id) { return GetWorkbenchCompareViewer(room_id); },
        [this]() -> const std::deque<int>& { return recent_rooms_; },
        [this](int room_id) {
          recent_rooms_.erase(
              std::remove(recent_rooms_.begin(), recent_rooms_.end(), room_id),
              recent_rooms_.end());
        },
        [this](bool enabled) { QueueWorkbenchWorkflowMode(enabled); }, rom_);
    workbench_panel_ = workbench.get();
    workbench_panel_->SetOpenModularWorkspaceCallback([this](int room_id) {
      QueueModularRoomWorkspace(room_id, /*lightweight=*/true);
    });
    workbench_panel_->SetUserSettings(dependencies_.user_settings);
    workbench_panel_->SetFocusedCallback([this] {
      if (focused_standalone_room_) {
        focused_standalone_room_.reset();
        SyncPanelsToRoom(current_room_id_);
      }
    });
    workbench_panel_->SetPrimaryCanvasDrawnCallback(
        [this](DungeonCanvasViewer& viewer) {
          ConsumeRoomCanvasDeleteShortcut(viewer);
        });
    workbench_panel_->SetUndoRedoProvider(
        [this]() { return undo_manager_.CanUndo(); },
        [this]() { return undo_manager_.CanRedo(); },
        [this]() { Undo().IgnoreError(); }, [this]() { Redo().IgnoreError(); },
        [this]() { return undo_manager_.GetUndoDescription(); },
        [this]() { return undo_manager_.GetRedoDescription(); },
        [this]() { return static_cast<int>(undo_manager_.UndoStackSize()); });
    workbench_panel_->SetStandaloneToolCallbacks(
        [window_manager](const std::string& window_id) {
          const size_t session_id = window_manager->GetActiveSessionId();
          return window_manager->IsWindowOpen(session_id, window_id);
        },
        [this, window_manager](const std::string& window_id) {
          if (window_id.empty()) {
            return false;
          }
          pending_standalone_tool_window_.session_id =
              window_manager->GetActiveSessionId();
          pending_standalone_tool_window_.window_id = window_id;
          pending_standalone_tool_window_.pending = true;
          return true;
        });
    workbench_panel_->SetOpenKeyboardShortcutsCallback(
        [window_manager]() { window_manager->TriggerShowShortcuts(); });
    workbench_panel_->SetPitDamageTableProvider(
        [this]() {
          return game_data_ ? &game_data_->pit_damage_table : nullptr;
        },
        [this]() { InvalidateConnectedRoomGraphs(); });
    workbench_panel_->SetRoomWindowActionCallbacks(
        [this](int room_id) { PopOutRoomPanel(room_id); },
        [this](int room_id) { DuplicateRoomView(room_id); });
    window_manager->RegisterWindowContent(std::move(workbench));
  }

  {
    auto entrances_panel = std::make_unique<DungeonEntrancesPanel>(
        &entrances_, &spawn_points_, &current_entrance_id_,
        [this](int entrance_id) { OnEntranceSelected(entrance_id); });
    entrances_panel->SetOnEntranceOpenRoom(
        [this](int entrance_id) { OnEntranceSelected(entrance_id); });
    entrances_panel->SetProject(dependencies_.project);
    entrances_panel->SetGraphicsPreview(
        [this]() {
          return ResolveDungeonRenderContextForRoom(current_room_id_);
        },
        [this]() { return automatic_entrance_preview_; },
        [this](int slot) { SetGraphicsPreviewEntrance(slot); });
    ConfigureEntrancePropertyEditCallbacks(entrances_panel.get());
    entrance_navigator_panel_ = entrances_panel.get();
    window_manager->RegisterWindowContent(std::move(entrances_panel));
  }
  if (workbench_panel_) {
    workbench_panel_->SetNavigationPanels(workbench_matrix_.get(),
                                          entrance_navigator_panel_);
    workbench_panel_->SetRoomRenderContextCallback(
        [this](int room_id) { ApplyEntranceRenderContext(room_id); });
    workbench_panel_->SetRoomLabelEditCallback(
        [this](int room_id, std::optional<std::string> label) {
          return ApplyRoomLabelEdit(room_id, std::move(label));
        });
    workbench_panel_->SetEditObjectTilesCallback(
        [this](int room_id, const zelda3::RoomObject& object) {
          return OpenObjectTileEditorForObject(room_id, object);
        });
  }

  // Note: RoomGraphicsContent and PaletteEditorContent are registered
  // in Load() after their dependencies (renderer_, palette_editor_) are initialized
}

absl::Status DungeonEditorV2::Load() {
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  if (zelda3::Oosr2RoomInspection::HasDescriptor(rom_->vector())) {
    RETURN_IF_ERROR(zelda3::Oosr2RoomInspection::Open(rom_->vector()).status());
    // Compiled output routes its loaders through JSL dispatchers that the
    // room-canvas model cannot address: Initialize() registered both matrix
    // surfaces for it. Load its ROM inspection state and the read-only
    // entrance contexts used by proposal previews. A staged authoring ROM
    // loads normally.
    if (zelda3::IsCompiledSplitTableRom(rom_->vector())) {
      RETURN_IF_ERROR(RefreshRomBackedState());
      pending_graphics_preview_entrance_.reset();
      is_loaded_ = true;
      return absl::OkStatus();
    }
  }

  // Initialize ObjectDimensionTable so DimensionService's fallback path works.
  // DimensionService::Get() queries this table internally but has no Load API.
  auto& dim_table = zelda3::ObjectDimensionTable::Get();
  if (!dim_table.IsLoaded()) {
    RETURN_IF_ERROR(dim_table.LoadFromRom(rom_));
  }

  RETURN_IF_ERROR(room_loader_.LoadRoomEntrances(entrances_));
  RETURN_IF_ERROR(room_loader_.LoadDungeonSpawnPoints(spawn_points_));
  ReloadExpandedEntityCatalog();
  if (pending_graphics_preview_entrance_.has_value()) {
    const int pending_entrance = *pending_graphics_preview_entrance_;
    pending_graphics_preview_entrance_.reset();
    if (pending_entrance >= -1 &&
        pending_entrance < static_cast<int>(entrances_.size())) {
      automatic_entrance_preview_ = (pending_entrance == -1);
      if (!automatic_entrance_preview_) {
        current_entrance_id_ = pending_entrance;
      }
      pinned_entrance_slot_ =
          automatic_entrance_preview_ ? -1 : pending_entrance;
    }
  }
  local_entrance_slot_ = -1;
  local_entrance_room_ = -1;
  InvalidateDungeonRenderContextCensus();
  InvalidateGraphicsKitIndex();

  if (!game_data()) {
    return absl::FailedPreconditionError("GameData not available");
  }
  auto dungeon_main_pal_group = game_data()->palette_groups.dungeon_main;
  current_palette_ = dungeon_main_pal_group[current_palette_group_id_];
  current_palette_group_ = zelda3::BuildDungeonRenderPaletteGroupFromGameData(
      current_palette_, game_data());

  room_selector_.set_rooms(&rooms_);
  room_selector_.set_entrances(&entrances_);
  room_selector_.set_spawn_points(&spawn_points_);
  room_selector_.set_current_entrance_id(current_entrance_id_);
  room_selector_.set_active_rooms(active_rooms_);
  room_selector_.SetRoomSelectedCallback(
      [this](int room_id) { OnRoomSelected(room_id); });
  room_selector_.SetRoomSelectedWithIntentCallback(
      [this](int room_id, RoomSelectionIntent intent) {
        OnRoomSelected(room_id, intent);
      });
  room_selector_.SetEntranceSelectedCallback(
      [this](int entrance_id) { OnEntranceSelected(entrance_id); });

  // Canvas viewers are lazily created in GetViewerForRoom

  if (game_data()) {
    gfx::PaletteManager::Get().Initialize(game_data());
  } else {
    gfx::PaletteManager::Get().Initialize(rom_);
  }

  palette_editor_.Initialize(game_data());
  palette_editor_.SetDungeonRenderPaletteMode(true);

  // Register panels that depend on initialized state (renderer, palette_editor_)
  if (dependencies_.window_manager) {
    auto graphics_panel = std::make_unique<RoomGraphicsContent>(
        &current_room_id_, &rooms_, renderer_);
    graphics_panel->SetAssignmentCallback(
        [this](int room, int slot, int sheet) {
          return EditRoomGraphicsSheet(room, slot, sheet);
        });
    graphics_panel->SetUsageCallback(
        [this](int roomset) { return GetRoomGraphicsUsage(roomset); });
    graphics_panel->SetGraphicsKitIndexProvider(
        [this]() { return GetGraphicsKitIndex(); });
    graphics_panel->SetKitPreviewCallbacks(
        [this]() { return ListGraphicsKits(); },
        [this](int room_id, std::string_view kit_id) {
          return ApplyGraphicsKitPreview(room_id, kit_id);
        },
        [this](int room_id) { ClearGraphicsKitPreview(room_id); });
    graphics_panel->SetSlotActionCallbacks(
        [this](int sheet_id) { OpenSheetInGraphicsEditor(sheet_id, false); },
        [this](int sheet_id) { OpenSheetInGraphicsEditor(sheet_id, true); });
    room_graphics_panel_ = graphics_panel.get();
    dependencies_.window_manager->RegisterWindowContent(
        std::move(graphics_panel), WindowPresentationPolicy::OptionalPopOut());
    auto palette_panel =
        std::make_unique<PaletteEditorContent>(&palette_editor_);
    palette_editor_panel_ = palette_panel.get();
    dependencies_.window_manager->RegisterWindowContent(
        std::move(palette_panel), WindowPresentationPolicy::OptionalPopOut());
  }

  dungeon_editor_system_ =
      std::make_unique<zelda3::DungeonEditorSystem>(rom_, game_data_);
  (void)dungeon_editor_system_->Initialize();
  SyncDungeonEditorSystemStreamLayouts();
  dungeon_editor_system_->SetCurrentRoom(current_room_id_);

  // Initialize browse-only object selector and the dedicated object editor.
  auto object_selector = std::make_unique<ObjectSelectorContent>(
      rom_, nullptr, dungeon_editor_system_->GetObjectEditor(),
      dependencies_.toast_manager);

  // Wire up object change callback to trigger room re-rendering
  dungeon_editor_system_->GetObjectEditor()->SetObjectChangedCallback(
      [this](size_t /*object_index*/, const zelda3::RoomObject& /*object*/) {
        if (current_room_id_ >= 0 && current_room_id_ < (int)rooms_.size()) {
          rooms_[current_room_id_].RenderRoomGraphics();
        }
      });

  // Set rooms and initial palette group for correct preview rendering
  object_selector->SetRooms(&rooms_);
  object_selector->SetCurrentPaletteGroup(current_palette_group_);

  auto open_workbench_selection_inspector = [this]() {
    if (workbench_panel_) {
      workbench_panel_->FocusSelectionInspector();
    }
    OpenWindow("dungeon.workbench");
  };

  object_selector->SetOpenObjectEditorCallback(
      open_workbench_selection_inspector);

  // Keep raw pointers for later access
  object_selector_panel_ = object_selector.get();

  auto jump_to_reciprocal_door = [this](int neighbor_room_id,
                                        size_t door_index) {
    if (neighbor_room_id < 0 ||
        neighbor_room_id >= static_cast<int>(rooms_.size())) {
      return;
    }
    OnRoomSelected(neighbor_room_id, true);
    if (auto* viewer = GetViewerForRoom(neighbor_room_id)) {
      // Bind before selecting; see NavigateToPlacedObject.
      viewer->object_interaction().SetCurrentRoom(&rooms_, neighbor_room_id);
      viewer->object_interaction()
          .entity_coordinator()
          .door_handler()
          .SelectDoor(door_index);
    }
  };
  auto door_editor = std::make_unique<DoorEditorContent>();
  door_editor->SetRooms(&rooms_);
  door_editor->SetOpenSelectionInspectorCallback(
      open_workbench_selection_inspector);
  door_editor->SetJumpToReciprocalDoorCallback(jump_to_reciprocal_door);
  door_editor_panel_ = door_editor.get();
  // Panels are created after the catalog was decoded above.
  ApplyExpandedEntityCatalog(expanded_entity_catalog());

  // Propagate game_data to the object editor panel if available
  if (game_data()) {
    object_selector_panel_->SetGameData(game_data());
  }

  // Room-scoped utility tools use the Workbench inspector by default, while the
  // same WindowContent instances remain available to users who prefer floating
  // windows. OpenTool keeps one presentation owner at a time so one content
  // instance is never drawn in both places during the same frame.
  auto custom_collision_panel =
      std::make_unique<CustomCollisionPanel>(nullptr, nullptr);
  custom_collision_panel_ = custom_collision_panel.get();

  auto water_fill_panel = std::make_unique<WaterFillPanel>(nullptr, nullptr);
  water_fill_panel->SetUndoManager(&undo_manager_);
  water_fill_panel_ = water_fill_panel.get();

  auto room_tag_panel = std::make_unique<RoomTagEditorPanel>();
  room_tag_panel->SetProject(dependencies_.project);
  room_tag_panel->SetRooms(&rooms_);
  room_tag_panel->SetCurrentRoomId(current_room_id_);
  room_tag_panel->SetMetadataEditCallback(
      [this](int room_id, const RoomMetadataEdit& edit) {
        return EditRoomMetadata(room_id, edit);
      });
  room_tag_editor_panel_ = room_tag_panel.get();

  auto wall_kit_studio_panel = std::make_unique<DungeonWallKitStudioPanel>();
  wall_kit_studio_panel->SetRom(rom_);
  wall_kit_studio_panel->SetProject(dependencies_.project);
  wall_kit_studio_panel->SetProjectWallKitController(&project_wall_kits_);
  wall_kit_studio_panel->SetRooms(&rooms_);
  wall_kit_studio_panel->SetUndoManager(&undo_manager_);
  wall_kit_studio_panel->SetBeforeSourcePublish([this]() -> absl::Status {
    return dependencies_.before_source_publish
               ? dependencies_.before_source_publish()
               : absl::OkStatus();
  });
  wall_kit_studio_panel->SetSourcePublishedCallback([this] {
    project_wall_kits_.Reload();
    ReloadExpandedEntityCatalog();
    rooms_.ForEachMaterialized([this](int, zelda3::Room& room) {
      if (!room.IsLoaded())
        return;
      project_wall_kits_.ApplyToRoom(room);
      room.MarkObjectsDirty();
      room.MarkGraphicsDirty();
    });
  });
  wall_kit_studio_panel->SetOpenCustomAsset(
      [this](int room_id, const zelda3::RoomObject& object) {
        return OpenObjectTileEditorForObject(room_id, object);
      });
  wall_kit_studio_panel->SetGraphicsEntranceCallbacks(
      [this] { return current_graphics_preview_entrance(); },
      [this](int entrance) { SetGraphicsPreviewRegularEntrance(entrance); });
  wall_kit_studio_panel->SetPreviewEntranceResolver([this](int room) {
    return ResolveSelectedEntranceBlocksetForRoom(room);
  });
  wall_kit_studio_panel->SetCurrentRoomId(current_room_id_);
  wall_kit_studio_panel->SetMetadataEditCallback(
      [this](int room_id, const RoomMetadataEdit& edit) {
        return EditRoomMetadata(room_id, edit);
      });
  wall_kit_studio_panel->SetJumpToRoomCallback(
      [this](int room_id) { OnRoomSelected(room_id, true); });
  wall_kit_studio_panel->SetPreviewChangedCallback(
      [this](int room_id) { RefreshRoomMetadataViews(room_id); });
  wall_kit_studio_panel_ = wall_kit_studio_panel.get();

  auto object_coverage_panel = CreateObjectCoveragePanel();
  object_coverage_panel_ = object_coverage_panel.get();

  auto fun_metrics_panel = std::make_unique<DungeonFunMetricsPanel>();
  fun_metrics_panel->SetRom(rom_);
  fun_metrics_panel->SetProject(dependencies_.project);
  fun_metrics_panel->SetRooms(&rooms_);
  fun_metrics_panel->SetCurrentRoomId(current_room_id_);
  fun_metrics_panel->SetJumpToRoomCallback(
      [this](int room_id) { OnRoomSelected(room_id, true); });
  fun_metrics_panel_ = fun_metrics_panel.get();

  // Register the ObjectSelectorContent directly (it inherits from WindowContent)
  // Panel manager takes ownership
  if (dependencies_.window_manager) {
    dependencies_.window_manager->RegisterWindowContent(
        std::move(object_selector), WindowPresentationPolicy::OptionalPopOut());
    dependencies_.window_manager->RegisterWindowContent(
        std::move(door_editor), WindowPresentationPolicy::OptionalPopOut());

    // Register sprite and item editor panels with canvas viewer = nullptr
    // They will get the viewer reference in OnRoomSelected when a room is selected
    auto sprite_panel = std::make_unique<SpriteEditorPanel>(&current_room_id_,
                                                            &rooms_, nullptr);
    sprite_panel->SetOpenSelectionInspectorCallback(
        open_workbench_selection_inspector);
    sprite_editor_panel_ = sprite_panel.get();
    dependencies_.window_manager->RegisterWindowContent(
        std::move(sprite_panel), WindowPresentationPolicy::OptionalPopOut());

    auto item_panel =
        std::make_unique<ItemEditorPanel>(&current_room_id_, &rooms_, nullptr);
    item_panel->SetOpenSelectionInspectorCallback(
        open_workbench_selection_inspector);
    item_editor_panel_ = item_panel.get();
    dependencies_.window_manager->RegisterWindowContent(
        std::move(item_panel), WindowPresentationPolicy::OptionalPopOut());

    dependencies_.window_manager->RegisterWindowContent(
        std::move(custom_collision_panel),
        WindowPresentationPolicy::OptionalPopOut());
    dependencies_.window_manager->RegisterWindowContent(
        std::move(water_fill_panel),
        WindowPresentationPolicy::OptionalPopOut());
    dependencies_.window_manager->RegisterWindowContent(
        std::move(room_tag_panel), WindowPresentationPolicy::OptionalPopOut());
    dependencies_.window_manager->RegisterWindowContent(
        std::move(wall_kit_studio_panel),
        WindowPresentationPolicy::OptionalPopOut());
    dependencies_.window_manager->RegisterWindowContent(
        std::move(object_coverage_panel),
        WindowPresentationPolicy::OptionalPopOut());
    dependencies_.window_manager->RegisterWindowContent(
        std::move(fun_metrics_panel),
        WindowPresentationPolicy::OptionalPopOut());
    // Object Tile Editor Panel
    {
      auto tile_editor_panel =
          std::make_unique<ObjectTileEditorPanel>(renderer_, rom_);
      tile_editor_panel->SetCurrentPaletteGroup(current_palette_group_);
      tile_editor_panel->SetGraphicsSaveOwner([this]() -> GraphicsEditorState* {
        auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
        auto* editors = manager ? manager->GetCurrentEditorSet() : nullptr;
        if (!editors || editors->session_id() != dependencies_.session_id)
          return nullptr;
        // Materialize the save owner without opening or switching workspaces.
        auto* graphics = editors->GetGraphicsEditor();
        return graphics ? &graphics->mutable_state() : nullptr;
      });
      tile_editor_panel->SetStandardWritePreflightCallback(
          [this](const std::vector<std::pair<uint32_t, uint32_t>>& ranges) {
            if (ranges.empty() || dependencies_.project == nullptr ||
                !dependencies_.project->hack_manifest.loaded()) {
              return absl::OkStatus();
            }
            return ValidateHackManifestSaveConflicts(
                dependencies_.project->hack_manifest,
                dependencies_.project->rom_metadata.write_policy, ranges,
                "dungeon object tile data", "ObjectTileEditorPanel",
                dependencies_.toast_manager);
          });
      tile_editor_panel->SetTilesAppliedCallback([this]() {
        if (object_selector_panel_) {
          object_selector_panel_->object_selector().InvalidatePreviewCache();
        }
        // Custom publishes refresh project asset identities; mark the owning
        // project dirty so Save persists the new digests.
        if (object_tile_editor_panel_ != nullptr &&
            object_tile_editor_panel_->IsEditingCustomObject()) {
          auto* editor_manager =
              static_cast<EditorManager*>(dependencies_.custom_data);
          if (editor_manager != nullptr) {
            editor_manager->MarkCurrentProjectDirty();
          }
        }
      });

      object_tile_editor_panel_ = tile_editor_panel.get();
      dependencies_.window_manager->RegisterWindowContent(
          std::move(tile_editor_panel),
          WindowPresentationPolicy::OptionalPopOut());
    }

    // Wire fixed-slot custom-object management actions to their workspace
    // windows.
    if (object_selector_panel_) {
      object_selector_panel_->object_selector().SetEditObjectTilesCallback(
          [this](int room_id, const zelda3::RoomObject& object) {
            return OpenObjectTileEditorForObject(room_id, object);
          });
      object_selector_panel_->object_selector().SetTileEditorPanel(
          object_tile_editor_panel_);
      object_selector_panel_->object_selector().SetOpenTileEditorWindowCallback(
          [this]() {
            return dependencies_.window_manager != nullptr &&
                   object_tile_editor_panel_ != nullptr &&
                   dependencies_.window_manager->OpenWindow(
                       object_tile_editor_panel_->GetId());
          });
      object_selector_panel_->object_selector()
          .SetOpenMinecartEditorWindowCallback([this]() {
            return dependencies_.window_manager != nullptr &&
                   minecart_track_editor_panel_ != nullptr &&
                   dependencies_.window_manager->OpenWindow(
                       minecart_track_editor_panel_->GetId());
          });
      // "New custom object": the dialog reaches the project only through
      // these calls, which re-read dependencies_ in case they change.
      CustomObjectAuthoringHost host;
      host.project_paths =
          [this]() -> absl::StatusOr<CustomObjectProjectPaths> {
        auto* editor_manager =
            static_cast<EditorManager*>(dependencies_.custom_data);
        if (editor_manager == nullptr ||
            editor_manager->GetCurrentProject() == nullptr) {
          return absl::FailedPreconditionError(
              "Open a project to create custom objects");
        }
        if (!editor_manager->IsCurrentProjectContextOwnedBySession(
                dependencies_.session_id)) {
          return absl::FailedPreconditionError(
              "Activate this dungeon project before creating custom objects");
        }
        const project::YazeProject& project =
            *editor_manager->GetCurrentProject();
        if (project.custom_objects_folder.empty()) {
          return absl::FailedPreconditionError(
              "The project has no custom objects folder");
        }
        CustomObjectProjectPaths paths;
        paths.custom_objects_folder =
            project.GetAbsolutePath(project.custom_objects_folder);
        if (!project.code_folder.empty()) {
          paths.code_folder = project.GetAbsolutePath(project.code_folder);
        }
        return paths;
      };
      host.commit_mapping = [this](int object_id,
                                   std::vector<std::string> files) {
        auto* editor_manager =
            static_cast<EditorManager*>(dependencies_.custom_data);
        if (editor_manager == nullptr) {
          return absl::FailedPreconditionError("No project is open");
        }
        return editor_manager->SetCurrentProjectCustomObjectFiles(
            dependencies_.session_id, object_id, std::move(files));
      };
      host.refresh_slots = [this]() {
        if (auto* editor_manager =
                static_cast<EditorManager*>(dependencies_.custom_data)) {
          editor_manager->RefreshCurrentProjectCustomObjectSlots();
        }
      };
      object_selector_panel_->object_selector().SetCustomObjectAuthoringHost(
          std::move(host));
    }

    // Overlay Manager Panel
    {
      auto overlay_panel = std::make_unique<OverlayManagerPanel>();
      overlay_manager_panel_ = overlay_panel.get();
      dependencies_.window_manager->RegisterWindowContent(
          std::move(overlay_panel),
          WorkbenchTool().WithHost("Command palette"));
    }

  } else {
    owned_object_selector_panel_ = std::move(object_selector);
    owned_door_editor_panel_ = std::move(door_editor);
    owned_custom_collision_panel_ = std::move(custom_collision_panel);
    owned_water_fill_panel_ = std::move(water_fill_panel);
    owned_room_tag_editor_panel_ = std::move(room_tag_panel);
    owned_wall_kit_studio_panel_ = std::move(wall_kit_studio_panel);
    owned_object_coverage_panel_ = std::move(object_coverage_panel);
    owned_fun_metrics_panel_ = std::move(fun_metrics_panel);
  }

  if (ProjectAdvertisesMinecartTracks(dependencies_.project)) {
    RETURN_IF_ERROR(EnsureMinecartTrackEditorPanel());
  }

  palette_editor_.SetOnDungeonPaletteChanged(
      [this](gui::DungeonPaletteChange change) {
        HandleDungeonPaletteChanged(change);
      });
  RegisterPaletteListener();

  // Oracle of Secrets: load editor-authored water fill zones (best-effort).
  ReloadWaterFillZones();

  if (workbench_panel_) {
    workbench_panel_->SetEmbeddedToolPanels(
        room_tag_editor_panel_, custom_collision_panel_, water_fill_panel_,
        minecart_track_editor_panel_, wall_kit_studio_panel_);
    workbench_panel_->SetObjectCoverageContent(object_coverage_panel_);
    workbench_panel_->SetFunMetricsContent(fun_metrics_panel_);
    workbench_panel_->SetEmbeddedEditorPanels(
        object_selector_panel_, door_editor_panel_, sprite_editor_panel_,
        item_editor_panel_, room_graphics_panel_, palette_editor_panel_);
  }

  is_loaded_ = true;
  RefreshEntranceCameraOverlays();
  if (!automatic_entrance_preview_ && IsValidRoomId(current_room_id_)) {
    ApplyCurrentRoomPalette(current_room_id_);
    if (auto& room = rooms_[current_room_id_]; room.IsLoaded()) {
      room.PrepareForRender();
    }
  }
  return absl::OkStatus();
}

void DungeonEditorV2::RegisterPaletteListener() {
  if (palette_listener_id_ >= 0) {
    return;
  }

  palette_listener_id_ = gfx::Arena::Get().RegisterPaletteListener(
      [this](const std::string& group_name, int palette_index) {
        HandleArenaPaletteChanged(group_name, palette_index);
      });
}

void DungeonEditorV2::HandleArenaPaletteChanged(const std::string& group_name,
                                                int palette_index) {
  if (!gfx::PaletteManager::Get().IsManaging(game_data_)) {
    return;
  }

  if (group_name == "hud") {
    HandleDungeonPaletteChanged({static_cast<int>(current_palette_id_),
                                 gui::DungeonRenderPaletteSource::kHud});
  } else if (group_name == "dungeon_main") {
    HandleDungeonPaletteChanged(
        {palette_index, gui::DungeonRenderPaletteSource::kDungeonMain});
  }
}

void DungeonEditorV2::HandleDungeonPaletteChanged(
    gui::DungeonPaletteChange change) {
  InvalidateDungeonPaletteUsers(change);

  std::array<bool, zelda3::kMaxExpandedDungeonRooms> rendered_rooms{};
  auto render_once = [this, &rendered_rooms](int room_id) {
    if (room_id < 0 || room_id >= static_cast<int>(rooms_.size()) ||
        room_id >= static_cast<int>(rendered_rooms.size()) ||
        rendered_rooms[room_id]) {
      return;
    }
    rooms_[room_id].RenderRoomGraphics();
    rendered_rooms[room_id] = true;
  };

  for (int i = 0; i < active_rooms_.Size; i++) {
    render_once(active_rooms_[i]);
  }

  render_once(current_room_id_);

  auto apply_palette = [](DungeonCanvasViewer* viewer, uint64_t palette_id,
                          const gfx::PaletteGroup& palette_group,
                          bool force_shared_palette_refresh) {
    if (!viewer) {
      return;
    }
    viewer->SetCurrentPaletteId(palette_id);
    viewer->SetCurrentPaletteGroup(
        palette_group,
        /*force_refresh=*/force_shared_palette_refresh &&
            viewer->object_interaction().IsObjectLoaded());
  };

  if (current_room_id_ >= 0 &&
      current_room_id_ < static_cast<int>(rooms_.size()) && game_data()) {
    const bool force_shared_palette_refresh =
        change.source == gui::DungeonRenderPaletteSource::kHud;
    auto& dungeon_main_pal_group = game_data()->palette_groups.dungeon_main;
    if (current_palette_id_ <
        static_cast<uint64_t>(dungeon_main_pal_group.size())) {
      current_palette_group_id_ = current_palette_id_;
      current_palette_ = rooms_[current_room_id_].ResolveActiveDungeonPalette();
      current_palette_group_ =
          zelda3::BuildDungeonRenderPaletteGroupFromGameData(current_palette_,
                                                             game_data());
      apply_palette(workbench_viewer_.get(), current_palette_id_,
                    current_palette_group_, force_shared_palette_refresh);
      apply_palette(workbench_compare_viewer_.get(), current_palette_id_,
                    current_palette_group_, force_shared_palette_refresh);
      room_viewers_.ForEach([this, change, &apply_palette,
                             &dungeon_main_pal_group, &render_once,
                             force_shared_palette_refresh](
                                int room_id,
                                std::unique_ptr<DungeonCanvasViewer>& viewer) {
        if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
          return;
        }
        const int palette_id = rooms_[room_id].ResolveDungeonPaletteId();
        if (palette_id < 0 ||
            palette_id >= static_cast<int>(dungeon_main_pal_group.size())) {
          return;
        }
        if (change.source == gui::DungeonRenderPaletteSource::kDungeonMain &&
            change.palette_id >= 0 && palette_id != change.palette_id) {
          return;
        }
        const auto room_palette_group =
            zelda3::BuildDungeonRenderPaletteGroupFromGameData(
                rooms_[room_id].ResolveActiveDungeonPalette(), game_data());
        if (viewer && viewer->object_interaction().IsObjectLoaded()) {
          render_once(room_id);
        }
        apply_palette(viewer.get(), palette_id, room_palette_group,
                      force_shared_palette_refresh);
      });
      if (object_selector_panel_) {
        object_selector_panel_->SetCurrentPaletteGroup(current_palette_group_);
      }
      if (room_graphics_panel_) {
        room_graphics_panel_->SetCurrentPaletteGroup(current_palette_group_);
      }
    }
  }

  // Tile edits remain bound to their original room even when the active room
  // changes or closes. Refresh that room's palette without reopening its session.
  if (!object_tile_editor_panel_ || !object_tile_editor_panel_->IsOpen() ||
      !game_data()) {
    return;
  }
  const int tile_room_id = object_tile_editor_panel_->current_room_id();
  const auto* tile_room = rooms_.GetIfLoaded(tile_room_id);
  if (!tile_room) {
    return;
  }
  const int tile_palette_id = tile_room->ResolveDungeonPaletteId();
  const auto& dungeon_palettes = game_data()->palette_groups.dungeon_main;
  if (tile_palette_id < 0 ||
      tile_palette_id >= static_cast<int>(dungeon_palettes.size()) ||
      (change.source == gui::DungeonRenderPaletteSource::kDungeonMain &&
       change.palette_id >= 0 && tile_palette_id != change.palette_id)) {
    return;
  }
  object_tile_editor_panel_->SetCurrentPaletteGroupForRoom(
      tile_room_id, zelda3::BuildDungeonRenderPaletteGroupFromGameData(
                        tile_room->ResolveActiveDungeonPalette(), game_data()));
}

void DungeonEditorV2::InvalidateDungeonPaletteUsers(
    gui::DungeonPaletteChange change) {
  if (change.source == gui::DungeonRenderPaletteSource::kHud ||
      change.palette_id < 0) {
    rooms_.ForEachMaterialized(
        [](int, zelda3::Room& room) { room.MarkGraphicsDirty(); });
    return;
  }

  // Editing palette bytes does not change a room header, so the room's normal
  // property cache cannot detect this dependency change. Mark every cached
  // room that resolves to the edited concrete palette; inactive rooms will
  // redraw lazily the next time they are shown.
  rooms_.ForEachMaterialized([change](int, zelda3::Room& room) {
    if (room.ResolveDungeonPaletteId() == change.palette_id) {
      room.MarkGraphicsDirty();
    }
  });
}

absl::Status DungeonEditorV2::Update() {
  if (is_loaded_ && rom_ && zelda3::IsCompiledSplitTableRom(rom_->vector()))
    return absl::OkStatus();  // The window manager draws the split matrix.
  SynchronizeCustomObjectAssets();
  ProcessPendingWorkflowMode();
  ProcessPendingStandaloneToolWindow();
  ExpireStaleRoomCanvasDeleteShortcut();
  if (ImGui::GetCurrentContext() == nullptr ||
      !ImGui::GetCurrentContext()->WithinFrameScope) {
    ProcessPendingSwap();
    return absl::OkStatus();
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  if (room_window_class_.ClassId == 0) {
    room_window_class_.ClassId = ImGui::GetID("DungeonRoomClass");
  }

  if (!is_loaded_) {
    gui::PanelWindow loading_card("Dungeon Editor Loading", ICON_MD_CASTLE);
    loading_card.SetDefaultSize(400, 200);
    if (loading_card.Begin()) {
      ImGui::TextColored(theme.text_secondary, tr("Loading dungeon data..."));
      ImGui::TextWrapped(
          tr("Independent editor cards will appear once ROM data is loaded."));
    }
    loading_card.End();
    return absl::OkStatus();
  }

  // Poll the async ownership census and propagate a newly resolved entrance
  // context before any room or graphics surface draws this frame.
  ApplyEntranceRenderContext(current_room_id_);
  if (dungeon_render_context_census_revision_ !=
      applied_dungeon_render_context_census_revision_) {
    // A census result arrived (possibly polled by another room's resolution).
    // Rooms no viewer shows would otherwise keep the header fallback they were
    // given while ownership was still unknown.
    applied_dungeon_render_context_census_revision_ =
        dungeon_render_context_census_revision_;
    ApplyEntranceRenderContextToLoadedRooms();
  }

  if (!IsWorkbenchWorkflowEnabled() || active_rooms_.Size > 0) {
    DrawRoomPanels();
  }

  // Process any pending room swaps after all drawing is complete
  // This prevents ImGui state corruption from modifying collections mid-frame
  ProcessPendingSwap();

  return absl::OkStatus();
}

bool DungeonEditorV2::CanHandleDungeonNavigationShortcut() const {
  if (ImGui::GetCurrentContext() == nullptr) {
    return false;
  }
  bool canvas_owns_focus = false;
  room_viewers_.ForEach(
      [&canvas_owns_focus](int,
                           const std::unique_ptr<DungeonCanvasViewer>& viewer) {
        canvas_owns_focus =
            canvas_owns_focus ||
            (viewer != nullptr && viewer->OwnsRoomNavigationShortcutFocus());
      });
  canvas_owns_focus =
      canvas_owns_focus ||
      (workbench_viewer_ != nullptr &&
       workbench_viewer_->OwnsRoomNavigationShortcutFocus()) ||
      (workbench_compare_viewer_ != nullptr &&
       workbench_compare_viewer_->OwnsRoomNavigationShortcutFocus());
  const bool navigator_owns_focus =
      (room_matrix_panel_ != nullptr &&
       room_matrix_panel_->OwnsNavigationShortcutFocus()) ||
      (workbench_matrix_ && workbench_matrix_->OwnsNavigationShortcutFocus()) ||
      (entrance_navigator_panel_ != nullptr &&
       entrance_navigator_panel_->OwnsNavigationShortcutFocus());
  return canvas_owns_focus || navigator_owns_focus;
}

bool DungeonEditorV2::NavigateToAdjacentRoom(
    DungeonRoomNavigationDirection direction) {
  constexpr int kColumns = 16;
  int next_room = -1;
  switch (direction) {
    case DungeonRoomNavigationDirection::kUp:
      if (current_room_id_ >= kColumns) {
        next_room = current_room_id_ - kColumns;
      }
      break;
    case DungeonRoomNavigationDirection::kDown:
      if (IsValidRoomId(current_room_id_ + kColumns)) {
        next_room = current_room_id_ + kColumns;
      }
      break;
    case DungeonRoomNavigationDirection::kLeft:
      if (current_room_id_ % kColumns > 0) {
        next_room = current_room_id_ - 1;
      }
      break;
    case DungeonRoomNavigationDirection::kRight:
      if (current_room_id_ % kColumns < kColumns - 1 &&
          IsValidRoomId(current_room_id_ + 1)) {
        next_room = current_room_id_ + 1;
      }
      break;
  }
  if (next_room < 0) {
    return false;
  }
  if (IsWorkbenchWorkflowEnabled() && !focused_standalone_room_) {
    OnRoomSelected(next_room, /*request_focus=*/false);
  } else {
    SwapRoomInPanel(current_room_id_, next_room);
  }
  return true;
}

bool DungeonEditorV2::CycleRoomSelection(int direction) {
  if (direction == 0) {
    return false;
  }
  if (IsWorkbenchWorkflowEnabled() && !focused_standalone_room_) {
    if (recent_rooms_.size() <= 1) {
      return false;
    }
    const auto current =
        std::find(recent_rooms_.begin(), recent_rooms_.end(), current_room_id_);
    if (current == recent_rooms_.end()) {
      return false;
    }
    const int current_index =
        static_cast<int>(std::distance(recent_rooms_.begin(), current));
    const int count = static_cast<int>(recent_rooms_.size());
    const int next_index =
        (current_index + (direction > 0 ? 1 : -1) + count) % count;
    OnRoomSelected(recent_rooms_[next_index]);
    return true;
  }

  if (active_rooms_.size() <= 1) {
    return false;
  }
  int current_index = -1;
  for (int index = 0; index < active_rooms_.size(); ++index) {
    if (active_rooms_[index] == current_room_id_) {
      current_index = index;
      break;
    }
  }
  if (current_index < 0) {
    return false;
  }
  const int count = active_rooms_.size();
  const int next_index =
      (current_index + (direction > 0 ? 1 : -1) + count) % count;
  OnRoomSelected(active_rooms_[next_index],
                 RoomSelectionIntent::kOpenStandalone);
  return true;
}

bool DungeonEditorV2::CycleObjectSelection(int direction) {
  if (direction == 0 || !IsValidRoomId(current_room_id_)) {
    return false;
  }
  const auto* room = rooms_.GetIfLoaded(current_room_id_);
  if (!room || room->GetTileObjects().empty()) {
    return false;
  }
  auto* viewer = GetViewerForRoom(current_room_id_);
  if (!viewer || viewer->rooms() != &rooms_ ||
      viewer->current_room_id() != current_room_id_ ||
      !viewer->IsObjectInteractionEnabled() || viewer->header_read_only()) {
    return false;
  }
  auto& interaction = viewer->object_interaction();
  const auto* context =
      interaction.entity_coordinator().tile_handler().context();
  if (!context || context->current_room_id != current_room_id_) {
    return false;
  }
  const auto selected = interaction.GetSelectedObjectIndices();
  const auto& objects = room->GetTileObjects();
  const size_t count = objects.size();
  const size_t current = selected.empty() ? 0 : selected.front();
  if (!context->selection)
    return false;
  size_t next = current < count ? current : 0;
  for (size_t scanned = 0; scanned < count; ++scanned) {
    next = (next + (direction > 0 ? 1 : count - 1)) % count;
    const auto& object = objects[next];
    if (!context->IsObjectVisibleForSelection(object) ||
        !context->selection->PassesLayerFilterForObject(object)) {
      continue;
    }
    interaction.SetSelectedObjects({next});
    viewer->ScrollToTile(object.x_, object.y_);
    return true;
  }
  return false;
}

int DungeonEditorV2::LoadedRoomCount() const {
  return rooms_.LoadedCount();
}

int DungeonEditorV2::PendingRoomCount() const {
  int count = 0;
  rooms_.ForEachMaterialized([&count](int, const zelda3::Room& room) {
    if (room.HasUnsavedChanges()) {
      ++count;
    }
  });
  return count;
}

bool DungeonEditorV2::HasPendingRoomChanges() const {
  return PendingRoomCount() > 0;
}

bool DungeonEditorV2::HasUnpublishedMinecartTrackChanges() const {
  return minecart_track_editor_panel_ != nullptr &&
         minecart_track_editor_panel_->HasUnpublishedChanges();
}

bool DungeonEditorV2::HasPendingDungeonChanges() const {
  return HasPendingRoomChanges() || HasPendingChangesOutsideRooms();
}

bool DungeonEditorV2::HasPendingChangesOutsideRooms() const {
  if (HasUnpublishedMinecartTrackChanges()) {
    return true;
  }
  if (object_tile_editor_panel_ != nullptr &&
      object_tile_editor_panel_->HasUnappliedChanges()) {
    return true;
  }
  if (std::any_of(entrances_.begin(), entrances_.end(),
                  [](const zelda3::RoomEntrance& entrance) {
                    return entrance.dirty();
                  })) {
    return true;
  }
  if (std::any_of(spawn_points_.begin(), spawn_points_.end(),
                  [](const zelda3::DungeonSpawnPoint& spawn) {
                    return spawn.dirty();
                  })) {
    return true;
  }
  return game_data_ != nullptr && game_data_->pit_damage_table.dirty();
}

bool DungeonEditorV2::HasPendingProjectDraftChanges() const {
  return (wall_kit_studio_panel_ &&
          wall_kit_studio_panel_->HasFrameChanges()) ||
         HasIndependentProjectDraftChanges();
}

bool DungeonEditorV2::HasIndependentProjectDraftChanges() const {
  return minecart_track_editor_panel_ &&
         minecart_track_editor_panel_->HasPendingProjectDraftChanges();
}

absl::StatusOr<std::vector<core::SourceArtifactUpdate>>
DungeonEditorV2::PrepareFrameChanges() const {
  if (wall_kit_studio_panel_)
    return wall_kit_studio_panel_->FrameChanges();
  return std::vector<core::SourceArtifactUpdate>{};
}

void DungeonEditorV2::AcceptFrameChanges(
    const std::vector<core::SourceArtifactUpdate>& updates) {
  if (wall_kit_studio_panel_)
    wall_kit_studio_panel_->AcceptFrameChanges(updates);
}

absl::Status DungeonEditorV2::PrepareProjectSave() {
  if (wall_kit_studio_panel_)
    RETURN_IF_ERROR(wall_kit_studio_panel_->SavePlacedFrame());
  return minecart_track_editor_panel_ != nullptr
             ? minecart_track_editor_panel_->PrepareProjectSave()
             : absl::OkStatus();
}

bool DungeonEditorV2::CurrentRoomHasPendingChanges() const {
  if (current_room_id_ < 0 ||
      current_room_id_ >= static_cast<int>(rooms_.size())) {
    return false;
  }
  if (const auto* room = rooms_.GetIfMaterialized(current_room_id_)) {
    return room->HasUnsavedChanges();
  }
  return false;
}

bool DungeonEditorV2::IsWorkbenchWorkflowEnabled() const {
  if (!core::FeatureFlags::get().dungeon.kUseWorkbench) {
    return false;
  }
  if (!dependencies_.window_manager) {
    return true;
  }
  return dependencies_.window_manager->IsWindowOpen("dungeon.workbench");
}

void DungeonEditorV2::SetWorkbenchWorkflowMode(bool enabled, bool show_toast) {
  auto* window_manager = dependencies_.window_manager;
  if (!window_manager) {
    return;
  }

  const size_t session_id = window_manager->GetActiveSessionId();
  const bool was_enabled = IsWorkbenchWorkflowEnabled();
  focused_standalone_room_.reset();

  if (enabled) {
    window_manager->OpenWindow(session_id, "dungeon.workbench");

    if (!was_enabled) {
      workbench_suspended_navigation_window_ids_.clear();

      // Retain independently opened room and matrix windows across this switch.
      for (const auto& descriptor :
           window_manager->GetWindowsInCategory(session_id, "Dungeon")) {
        const std::string& card_id = descriptor.card_id;
        if (!IsWorkbenchNavigationWindowId(card_id) ||
            !window_manager->IsWindowOpen(session_id, card_id) ||
            window_manager->IsWindowPinned(session_id, card_id)) {
          continue;
        }
        workbench_suspended_navigation_window_ids_.push_back(card_id);
        window_manager->CloseWindow(session_id, card_id);
      }
    }
  } else {
    window_manager->CloseWindow(session_id, "dungeon.workbench");
    if (!workbench_panel_) {
      window_manager->OpenWindow(session_id, kRoomMatrixId);
    }
    window_manager->OpenWindow(session_id, "dungeon.entrance_properties");
    if (current_room_id_ >= 0) {
      ShowRoomPanel(current_room_id_);
    }
    for (const std::string& card_id :
         workbench_suspended_navigation_window_ids_) {
      window_manager->OpenWindow(session_id, card_id);
    }
    workbench_suspended_navigation_window_ids_.clear();
  }

  const bool now_enabled = IsWorkbenchWorkflowEnabled();
  if (is_loaded_ && was_enabled != now_enabled &&
      IsValidRoomId(current_room_id_)) {
    // One room model and the same tools serve either canvas host. Rebind all
    // room-scoped panel pointers before closed standalone viewers are retired
    // by DrawRoomPanels on the next frame.
    SyncPanelsToRoom(current_room_id_);
  }

  if (show_toast && dependencies_.toast_manager && was_enabled != now_enabled) {
    dependencies_.toast_manager->Show(
        now_enabled ? "Dungeon workflow: Workbench"
                    : "Dungeon workflow: Standalone Panels",
        ToastType::kInfo);
  }
}

void DungeonEditorV2::OpenModularRoomWorkspace(int room_id, bool lightweight,
                                               bool open_selector) {
  OpenModularRoomWorkspaces({room_id}, lightweight, open_selector);
}

void DungeonEditorV2::OpenModularRoomWorkspaces(
    const std::vector<int>& room_ids, bool lightweight, bool open_selector) {
  std::vector<int> valid_rooms;
  valid_rooms.reserve(4);
  for (int room_id : room_ids) {
    if (!IsValidRoomId(room_id)) {
      continue;
    }
    if (std::find(valid_rooms.begin(), valid_rooms.end(), room_id) ==
        valid_rooms.end()) {
      valid_rooms.push_back(room_id);
      if (valid_rooms.size() >= 4) {
        break;
      }
    }
  }
  if (valid_rooms.empty()) {
    return;
  }

  const int primary_room_id = valid_rooms.front();
  focused_standalone_room_.reset();
  if (primary_room_id != current_room_id_ && workbench_panel_) {
    workbench_panel_->NotifyRoomChanged(current_room_id_);
  }
  current_room_id_ = primary_room_id;
  room_selector_.set_current_room_id(static_cast<uint16_t>(primary_room_id));

  for (auto it = valid_rooms.rbegin(); it != valid_rooms.rend(); ++it) {
    const int rid = *it;
    recent_rooms_.erase(
        std::remove(recent_rooms_.begin(), recent_rooms_.end(), rid),
        recent_rooms_.end());
    recent_rooms_.push_front(rid);
    if (recent_rooms_.size() > kMaxRecentRooms) {
      recent_rooms_.pop_back();
    }
  }

  if (dungeon_editor_system_) {
    dungeon_editor_system_->SetExternalRoom(&rooms_[primary_room_id]);
  }

  for (int rid : valid_rooms) {
    (void)EnsureRoomPreparedForCanvas(rid);
  }

  SetWorkbenchWorkflowMode(false, /*show_toast=*/false);
  focused_standalone_room_.reset();
  for (int rid : valid_rooms) {
    ShowRoomPanel(rid);
  }
  current_room_id_ = primary_room_id;
  room_selector_.set_current_room_id(static_cast<uint16_t>(primary_room_id));

  if (auto* window_manager = dependencies_.window_manager) {
    const size_t session_id = window_manager->GetActiveSessionId();
    if (open_selector) {
      window_manager->OpenWindow(session_id, kObjectSelectorId);
    } else if (lightweight) {
      window_manager->CloseWindow(session_id, kObjectSelectorId);
    }
    if (lightweight) {
      window_manager->CloseWindow(session_id, kRoomMatrixId);
      window_manager->CloseWindow(session_id, "dungeon.entrance_properties");
      window_manager->CloseWindow(session_id, kRoomSelectorId);
      window_manager->CloseWindow(session_id, kEntranceListId);
    }
  }

  for (int rid : valid_rooms) {
    ApplyCurrentRoomPalette(rid);
  }
  SyncPanelsToRoom(primary_room_id);
  if (ImGui::GetCurrentContext() != nullptr) {
    FocusRoom(primary_room_id);
  }
}

void DungeonEditorV2::QueueWorkbenchWorkflowMode(bool enabled,
                                                 bool show_toast) {
  pending_workflow_mode_.enabled = enabled;
  pending_workflow_mode_.show_toast = show_toast;
  pending_workflow_mode_.pending = true;
  pending_modular_workspace_.pending = false;
}

void DungeonEditorV2::QueueModularRoomWorkspace(int room_id, bool lightweight,
                                                bool open_selector) {
  pending_modular_workspace_.room_id = room_id;
  pending_modular_workspace_.lightweight = lightweight;
  pending_modular_workspace_.open_selector = open_selector;
  pending_modular_workspace_.pending = true;
  pending_workflow_mode_.pending = false;
}

DungeonEditorV2::RoomViewportZoomSnapshot
DungeonEditorV2::CaptureRoomViewportSnapshot() const {
  RoomViewportZoomSnapshot snapshot;
  snapshot.was_workbench = IsWorkbenchWorkflowEnabled();
  snapshot.has_focused_standalone = focused_standalone_room_.has_value();
  snapshot.primary_room = current_room_id_;
  snapshot.rooms.reserve(active_rooms_.Size);
  for (int i = 0; i < active_rooms_.Size; ++i) {
    snapshot.rooms.push_back(active_rooms_[i]);
  }
  room_viewers_.ForEach(
      [&snapshot](int room_id,
                  const std::unique_ptr<DungeonCanvasViewer>& viewer) {
        if (viewer != nullptr) {
          snapshot.zoom_scales.emplace_back(room_id,
                                            viewer->canvas().global_scale());
        }
      });
  return snapshot;
}

void DungeonEditorV2::RestoreRoomViewportSnapshot(
    const RoomViewportZoomSnapshot& snapshot) {
  if (!snapshot.was_workbench && !snapshot.rooms.empty()) {
    SetWorkbenchWorkflowMode(false, /*show_toast=*/false);
    for (int rid : snapshot.rooms) {
      if (IsValidRoomId(rid)) {
        (void)EnsureRoomPreparedForCanvas(rid);
        ShowRoomPanel(rid);
        ApplyCurrentRoomPalette(rid);
      }
    }
    if (IsValidRoomId(snapshot.primary_room)) {
      current_room_id_ = snapshot.primary_room;
      room_selector_.set_current_room_id(
          static_cast<uint16_t>(snapshot.primary_room));
    }
    if (snapshot.has_focused_standalone) {
      focused_standalone_room_ = current_room_id_;
    }
    SyncPanelsToRoom(current_room_id_);
  }
  for (const auto& [rid, scale] : snapshot.zoom_scales) {
    if (scale <= 0.0f) {
      continue;
    }
    if (auto* viewer = GetStandaloneViewerForRoom(rid)) {
      viewer->canvas().SetGlobalScale(scale);
    }
  }
}

void DungeonEditorV2::ToggleWorkbenchWorkflowMode(bool show_toast) {
  QueueWorkbenchWorkflowMode(!IsWorkbenchWorkflowEnabled(), show_toast);
}

void DungeonEditorV2::DrawRoomPanels() {
  for (int i = 0; i < active_rooms_.Size; i++) {
    int room_id = active_rooms_[i];
    std::string card_id = absl::StrFormat("dungeon.room_%d", room_id);
    bool panel_visible = true;
    if (dependencies_.window_manager) {
      panel_visible = dependencies_.window_manager->IsWindowOpen(card_id);
    }

    if (!panel_visible) {
      dependencies_.window_manager->UnregisterWindow(card_id);
      room_cards_.erase(room_id);
      active_rooms_.erase(active_rooms_.Data + i);
      ReleaseRoomPanelSlotId(room_id);
      const DungeonCanvasViewer* closing_viewer = nullptr;
      if (auto* existing = room_viewers_.Get(room_id)) {
        closing_viewer = existing->get();
      }
      // Clean up viewer
      if (focused_standalone_room_ == room_id) {
        focused_standalone_room_.reset();
        if (IsWorkbenchWorkflowEnabled())
          SyncPanelsToRoom(current_room_id_);
      }
      DetachViewerFromPanels(closing_viewer);
      room_viewers_.Erase(room_id);
      i--;
      continue;
    }

    bool is_pinned = dependencies_.window_manager &&
                     dependencies_.window_manager->IsWindowPinned(card_id);
    std::string active_category =
        dependencies_.window_manager
            ? dependencies_.window_manager->GetActiveCategory()
            : "";

    if (active_category != "Dungeon" && !is_pinned) {
      continue;
    }

    // Ensure room card exists (should have been created by ShowRoomPanel/ShowPanel)
    if (room_cards_.find(room_id) == room_cards_.end()) {
      ShowRoomPanel(room_id);
    }

    auto& room_card = room_cards_[room_id];
    bool open = true;

    ImGui::SetNextWindowClass(&room_window_class_);
    auto popout_it = std::find(pending_popout_room_ids_.begin(),
                               pending_popout_room_ids_.end(), room_id);
    if (popout_it != pending_popout_room_ids_.end()) {
      pending_popout_room_ids_.erase(popout_it);
      ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
    } else {
      if (room_dock_id_ == 0) {
        ImGuiID host_dock_id = 0;
        if (dependencies_.layout_manager) {
          host_dock_id = dependencies_.layout_manager->GetMainDockspaceId();
        }
        if (host_dock_id == 0 && ImGui::GetCurrentContext() != nullptr) {
          host_dock_id = ImGui::GetID("yaze.EditorDock/Dungeon");
        }
        if (host_dock_id != 0 && ImGui::GetCurrentContext() != nullptr) {
          if (ImGuiDockNode* central =
                  ImGui::DockBuilderGetCentralNode(host_dock_id)) {
            room_dock_id_ = central->ID;
          } else {
            room_dock_id_ = host_dock_id;
          }
        }
      }
      if (room_dock_id_ != 0) {
        ImGui::SetNextWindowDockID(room_dock_id_, ImGuiCond_FirstUseEver);
      }
    }

    if (room_card->Begin(&open)) {
      if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
          (current_room_id_ != room_id ||
           focused_standalone_room_ != room_id)) {
        focused_standalone_room_ = room_id;
        OnRoomSelected(room_id, /*request_focus=*/false);
      }
      DrawRoomTab(room_id);
    }
    room_card->End();

    if (!open) {
      if (dependencies_.window_manager) {
        dependencies_.window_manager->UnregisterWindow(card_id);
      }

      room_cards_.erase(room_id);
      active_rooms_.erase(active_rooms_.Data + i);
      const DungeonCanvasViewer* closing_viewer = nullptr;
      if (auto* existing = room_viewers_.Get(room_id)) {
        closing_viewer = existing->get();
      }
      if (focused_standalone_room_ == room_id) {
        focused_standalone_room_.reset();
        if (IsWorkbenchWorkflowEnabled())
          SyncPanelsToRoom(current_room_id_);
      }
      DetachViewerFromPanels(closing_viewer);
      room_viewers_.Erase(room_id);
      ReleaseRoomPanelSlotId(room_id);
      i--;
    }
  }
}

int DungeonEditorV2::GetOrCreateRoomPanelSlotId(int room_id) {
  if (auto it = room_panel_slot_ids_.find(room_id);
      it != room_panel_slot_ids_.end()) {
    return it->second;
  }
  const int slot_id = next_room_panel_slot_id_++;
  room_panel_slot_ids_[room_id] = slot_id;
  return slot_id;
}

void DungeonEditorV2::ReleaseRoomPanelSlotId(int room_id) {
  room_panel_slot_ids_.erase(room_id);
}

bool DungeonEditorV2::EnsureRoomPreparedForCanvas(int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    if (ImGui::GetCurrentContext() != nullptr) {
      ImGui::Text(tr("Invalid room ID: %d"), room_id);
    }
    return false;
  }

  auto& room = rooms_[room_id];
  if (!room.IsLoaded()) {
    ApplyExpandedEntityCatalogToRoom(room_id);
    auto status = room_loader_.LoadRoom(room_id, room);
    if (!status.ok()) {
      if (ImGui::GetCurrentContext() != nullptr) {
        const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
        ImGui::TextColored(theme.error, tr("Failed to load room: %s"),
                           status.message().data());
      } else {
        LOG_WARN("DungeonEditorV2", "Failed to load room %d: %s", room_id,
                 status.message().data());
      }
      return false;
    }

    if (dungeon_editor_system_) {
      auto sys_status = dungeon_editor_system_->ReloadRoom(room_id);
      if (!sys_status.ok()) {
        LOG_ERROR("DungeonEditorV2", "Failed to load system data: %s",
                  sys_status.message().data());
      }
    }
  }

  // LoadRoom() replaces the Room value, so bind after it.
  ApplyExpandedEntityCatalogToRoom(room_id);
  if (room.IsLoaded()) {
    ApplyEntranceRenderContext(room_id);
    room.PrepareForRender();
  }
  return true;
}

bool DungeonEditorV2::IsRoomWindowDocked(int room_id) const {
  if (auto* window_manager = dependencies_.window_manager) {
    const std::string card_id = absl::StrFormat("dungeon.room_%d", room_id);
    if (window_manager->IsWindowPoppedOut(window_manager->GetActiveSessionId(),
                                          card_id)) {
      return false;
    }
  }
  return ImGui::GetCurrentContext() != nullptr && ImGui::IsWindowDocked();
}

std::vector<int> DungeonEditorV2::BuildWingScrubberRooms(int room_id) const {
  std::vector<int> result;
  constexpr size_t kMaxWingPills = 4;
  auto append_unique = [&](int candidate) {
    if (candidate == room_id || !IsValidRoomId(candidate)) {
      return;
    }
    if (std::find(result.begin(), result.end(), candidate) == result.end()) {
      result.push_back(candidate);
    }
  };
  if (IsValidRoomId(room_id)) {
    const auto links =
        CollectDungeonConnectedRoomLinks(room_id, rooms_[room_id], nullptr);
    for (const auto& link : links) {
      append_unique(link.to_room_id);
      if (result.size() >= kMaxWingPills) {
        return result;
      }
    }
  }
  for (int recent_id : recent_rooms_) {
    append_unique(recent_id);
    if (result.size() >= kMaxWingPills) {
      break;
    }
  }
  return result;
}

void DungeonEditorV2::DrawStandaloneRoomActionStrip(
    int room_id, DungeonCanvasViewer* viewer, bool show_warp_button,
    bool is_docked, const std::function<void()>& open_workbench) {
  auto* window_manager = dependencies_.window_manager;
  const size_t session_id =
      window_manager ? window_manager->GetActiveSessionId() : 0;

  const float font_size = ImGui::GetFontSize();
  const ImVec2 pad(std::max(gui::ScaledPx(6.0f), font_size * 0.42f),
                   std::max(gui::ScaledPx(2.0f), font_size * 0.16f));
  const float spacing_x = std::max(gui::ScaledPx(4.0f), font_size * 0.25f);
  gui::StyleVarGuard frame_pad_guard(ImGuiStyleVar_FramePadding, pad);
  gui::StyleVarGuard item_spacing_guard(
      ImGuiStyleVar_ItemSpacing,
      ImVec2(spacing_x, std::max(gui::ScaledPx(3.0f), font_size * 0.2f)));

  const float line_start_x = ImGui::GetCursorScreenPos().x;
  const float max_right =
      line_start_x + std::max(ImGui::GetContentRegionAvail().x, 1.0f);
  float line_x = line_start_x;
  bool first_item = true;
  auto place_item = [&](const char* visible_label) {
    const float btn_w =
        ImGui::CalcTextSize(visible_label, nullptr, true).x + pad.x * 2.0f;
    if (!first_item && line_x + spacing_x + btn_w <= max_right) {
      ImGui::SameLine();
    } else if (!first_item) {
      line_x = line_start_x;
    }
    first_item = false;
  };
  auto track_item_edge = [&]() {
    line_x = ImGui::GetItemRectMax().x;
  };

  auto activate_room_context = [&]() {
    if (focused_standalone_room_ != room_id || current_room_id_ != room_id) {
      focused_standalone_room_ = room_id;
      OnRoomSelected(room_id, /*request_focus=*/false);
    }
  };

  // 1. Objects toggle button
  {
    const char* visible_label = ICON_MD_WIDGETS " Objects";
    const std::string btn_label =
        absl::StrFormat("%s##modular_objects_%03X", visible_label, room_id);
    const bool objects_open =
        window_manager &&
        window_manager->IsWindowOpen(session_id, kObjectSelectorId);
    place_item(visible_label);
    const ImVec4 active_col = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
    const ImVec4 idle_col = ImGui::GetStyleColorVec4(ImGuiCol_Button);
    gui::StyleColorGuard color_guard(ImGuiCol_Button,
                                     objects_open ? active_col : idle_col);
    gui::DisabledScope disabled(window_manager == nullptr);
    if (ImGui::Button(btn_label.c_str()) && window_manager != nullptr) {
      activate_room_context();
      window_manager->ToggleWindow(session_id, kObjectSelectorId);
      if (window_manager->IsWindowOpen(session_id, kObjectSelectorId) &&
          ImGui::GetCurrentContext() != nullptr) {
        const std::string selector_window =
            window_manager->GetWorkspaceWindowName(session_id,
                                                   kObjectSelectorId);
        if (!selector_window.empty()) {
          ImGui::SetWindowFocus(selector_window.c_str());
        }
      }
      SyncPanelsToRoom(room_id);
    }
    track_item_edge();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", tr("Toggle Object Selector window"));
    }
  }

  // 2. Tools popup button
  const std::string tools_popup_id =
      absl::StrFormat("##ModularRoomToolsPopup_%03X", room_id);
  {
    const char* visible_label = ICON_MD_CONSTRUCTION " Tools";
    const std::string btn_label =
        absl::StrFormat("%s##modular_tools_%03X", visible_label, room_id);
    place_item(visible_label);
    gui::DisabledScope disabled(window_manager == nullptr);
    if (ImGui::Button(btn_label.c_str()) && window_manager != nullptr) {
      ImGui::OpenPopup(tools_popup_id.c_str());
    }
    track_item_edge();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", tr("Toggle standalone dungeon tool windows"));
    }
  }
  if (window_manager != nullptr && ImGui::BeginPopup(tools_popup_id.c_str())) {
    struct ModularToolEntry {
      const char* icon;
      const char* label;
      const char* id;
    };
    constexpr ModularToolEntry kTools[] = {
        {ICON_MD_DOOR_FRONT, "Doors", kDoorEditorId},
        {ICON_MD_PEST_CONTROL, "Sprites", "dungeon.sprite_editor"},
        {ICON_MD_INVENTORY_2, "Items", "dungeon.item_editor"},
        {ICON_MD_TUNE, "Room Properties", "dungeon.room_properties"},
        {ICON_MD_EXIT_TO_APP, "Entrances", "dungeon.entrance_properties"},
        {ICON_MD_IMAGE, "Room Graphics", kRoomGraphicsId},
        {ICON_MD_PALETTE, "Palette Editor", kPaletteEditorId},
        {ICON_MD_GRID_ON, "Custom Collision", "dungeon.custom_collision"},
        {ICON_MD_WATER_DROP, "Water Fill", "dungeon.water_fill"},
        {ICON_MD_DIRECTIONS_RAILWAY, "Minecart Tracks", kMinecartTrackEditorId},
        {ICON_MD_LAYERS, "Overlay Manager", "dungeon.overlay_manager"},
    };
    for (const auto& entry : kTools) {
      const bool available =
          window_manager->GetWindowDescriptor(session_id, entry.id) != nullptr;
      const bool open =
          available && window_manager->IsWindowOpen(session_id, entry.id);
      const std::string item_label =
          absl::StrFormat("%s %s", entry.icon, tr(entry.label));
      if (ImGui::MenuItem(item_label.c_str(), nullptr, open, available)) {
        activate_room_context();
        window_manager->ToggleWindow(session_id, entry.id);
        SyncPanelsToRoom(room_id);
      }
    }
    ImGui::EndPopup();
  }

  // 3. Fit button
  {
    const char* visible_label = ICON_MD_FIT_SCREEN " Fit";
    const std::string btn_label =
        absl::StrFormat("%s##modular_fit_%03X", visible_label, room_id);
    place_item(visible_label);
    gui::DisabledScope disabled(viewer == nullptr);
    if (ImGui::Button(btn_label.c_str()) && viewer != nullptr) {
      viewer->FitRoomToViewport();
    }
    track_item_edge();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", tr("Zoom room to fit canvas"));
    }
  }

  // 4. Pop Out button (only when docked)
  if (is_docked) {
    const char* visible_label = ICON_MD_OPEN_IN_NEW " Pop Out";
    const std::string btn_label =
        absl::StrFormat("%s##modular_popout_%03X", visible_label, room_id);
    place_item(visible_label);
    if (ImGui::Button(btn_label.c_str())) {
      PopOutRoomPanel(room_id);
    }
    track_item_edge();
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Pop out room into a floating window"));
    }
  }

  // 5. Full Workbench button
  if (core::FeatureFlags::get().dungeon.kUseWorkbench) {
    const char* visible_label = ICON_MD_WORKSPACES " Full Workbench";
    const std::string btn_label =
        absl::StrFormat("%s##return_workbench_%03X", visible_label, room_id);
    place_item(visible_label);
    if (ImGui::Button(btn_label.c_str())) {
      SelectWorkspaceRoom(room_id);
      if (open_workbench) {
        open_workbench();
      } else {
        QueueWorkbenchWorkflowMode(true, /*show_toast=*/true);
      }
    }
    track_item_edge();
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", tr("Open Dungeon Workbench"));
    }
  }

  // 6. Warp to Room button — sends room ID to running Mesen2 emulator
  if (show_warp_button) {
    auto client = emu::mesen::MesenClientRegistry::GetClient();
    const bool connected = client && client->IsConnected();
    const char* visible_label = ICON_MD_ROCKET_LAUNCH " Warp";
    const std::string warp_label =
        absl::StrFormat("%s##warp_%03X", visible_label, room_id);
    place_item(visible_label);
    gui::DisabledScope disabled(!connected);
    if (ImGui::Button(warp_label.c_str()) && connected) {
      auto status = client->WriteWord(0x7E00A0, static_cast<uint16_t>(room_id));
      if (status.ok()) {
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(
              absl::StrFormat("Warped to room 0x%03X", room_id),
              ToastType::kSuccess);
        }
      } else {
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(
              absl::StrFormat("Warp failed: %s", status.message()),
              ToastType::kError);
        }
      }
    }
    track_item_edge();
    if (!connected) {
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(tr("Connect to Mesen2 first"));
      }
    } else {
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(tr("Warp to room 0x%03X in Mesen2"), room_id);
      }
    }
  }

  // 7. Wing Scrubber: [<] [>] + connected/recent room pills + [+ Room]
  {
    const char* prev_label = "<";
    const std::string prev_id = absl::StrFormat("<##wing_prev_%03X", room_id);
    place_item(prev_label);
    gui::DisabledScope prev_dis(room_id <= 0);
    if (ImGui::Button(prev_id.c_str()) && room_id > 0) {
      QueueModularRoomWorkspace(room_id - 1, /*lightweight=*/true,
                                /*open_selector=*/false);
    }
    track_item_edge();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) &&
        room_id > 0) {
      ImGui::SetTooltip(tr("Previous room ($%03X)"), room_id - 1);
    }
  }
  {
    const int max_rooms = static_cast<int>(rooms_.size());
    const bool can_next = room_id + 1 < max_rooms && IsValidRoomId(room_id + 1);
    const char* next_label = ">";
    const std::string next_id = absl::StrFormat(">##wing_next_%03X", room_id);
    place_item(next_label);
    gui::DisabledScope next_dis(!can_next);
    if (ImGui::Button(next_id.c_str()) && can_next) {
      QueueModularRoomWorkspace(room_id + 1, /*lightweight=*/true,
                                /*open_selector=*/false);
    }
    track_item_edge();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && can_next) {
      ImGui::SetTooltip(tr("Next room ($%03X)"), room_id + 1);
    }
  }

  const std::vector<int> wing_rooms = BuildWingScrubberRooms(room_id);
  for (int dest_room_id : wing_rooms) {
    const std::string visible_pill = absl::StrFormat("$%03X", dest_room_id);
    const std::string pill_id = absl::StrFormat(
        "%s##wing_pill_%03X_%03X", visible_pill, room_id, dest_room_id);
    place_item(visible_pill.c_str());
    if (ImGui::Button(pill_id.c_str())) {
      QueueModularRoomWorkspace(dest_room_id, /*lightweight=*/true,
                                /*open_selector=*/false);
    }
    track_item_edge();
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Open connected/recent room $%03X"), dest_room_id);
    }
  }

  const std::string add_popup_id =
      absl::StrFormat("##ModularWingAddRoom_%03X", room_id);
  {
    const char* add_label = "+ Room";
    const std::string add_id =
        absl::StrFormat("%s##wing_add_%03X", add_label, room_id);
    place_item(add_label);
    if (ImGui::Button(add_id.c_str())) {
      wing_picker_buf_[0] = '\0';
      ImGui::OpenPopup(add_popup_id.c_str());
    }
    track_item_edge();
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s",
                        tr("Open another room alongside in modular view"));
    }
  }
  if (ImGui::BeginPopup(add_popup_id.c_str())) {
    ImGui::TextUnformatted(tr("Open Room Alongside (hex 0x5F / dec 95)"));
    bool submit = ImGui::InputTextWithHint(
        "##WingRoomInput", "0x5F or 95", wing_picker_buf_,
        sizeof(wing_picker_buf_), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button(tr("Open##WingAddGo"))) {
      submit = true;
    }
    auto parse_wing_input = [&]() -> int {
      std::string raw(wing_picker_buf_);
      while (!raw.empty() &&
             std::isspace(static_cast<unsigned char>(raw.front()))) {
        raw.erase(raw.begin());
      }
      while (!raw.empty() &&
             std::isspace(static_cast<unsigned char>(raw.back()))) {
        raw.pop_back();
      }
      if (raw.empty()) {
        return -1;
      }
      int base = 10;
      if (raw.size() >= 2 && raw[0] == '0' &&
          (raw[1] == 'x' || raw[1] == 'X')) {
        raw = raw.substr(2);
        base = 16;
      } else if (raw[0] == '$') {
        raw = raw.substr(1);
        base = 16;
      } else {
        for (char c : raw) {
          if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
            base = 16;
            break;
          }
        }
      }
      if (raw.empty()) {
        return -1;
      }
      int value = 0;
      for (char c : raw) {
        int d = -1;
        if (c >= '0' && c <= '9') {
          d = c - '0';
        } else if (base == 16 && c >= 'a' && c <= 'f') {
          d = 10 + (c - 'a');
        } else if (base == 16 && c >= 'A' && c <= 'F') {
          d = 10 + (c - 'A');
        }
        if (d < 0 || d >= base) {
          return -1;
        }
        value = value * base + d;
        if (value >= 296) {
          return -1;
        }
      }
      return IsValidRoomId(value) ? value : -1;
    };
    const int parsed_room = parse_wing_input();
    if (wing_picker_buf_[0] != '\0') {
      if (parsed_room >= 0) {
        ImGui::TextDisabled(tr("Target: $%03X (%d)"), parsed_room, parsed_room);
      } else {
        ImGui::TextDisabled("%s",
                            tr("Enter a valid room ID (0..295 / $000..$127)"));
      }
    }
    if (submit && parsed_room >= 0) {
      QueueModularRoomWorkspace(parsed_room, /*lightweight=*/true,
                                /*open_selector=*/false);
      ImGui::CloseCurrentPopup();
    }
    if (!wing_rooms.empty()) {
      ImGui::Separator();
      for (int candidate : wing_rooms) {
        const std::string item_lbl = absl::StrFormat("Room $%03X", candidate);
        if (ImGui::Selectable(item_lbl.c_str())) {
          QueueModularRoomWorkspace(candidate, /*lightweight=*/true,
                                    /*open_selector=*/false);
          ImGui::CloseCurrentPopup();
        }
      }
    }
    ImGui::EndPopup();
  }
}

void DungeonEditorV2::DrawRoomTab(int room_id) {
  if (!EnsureRoomPreparedForCanvas(room_id)) {
    return;
  }

  auto* viewer = GetStandaloneViewerForRoom(room_id);
  const bool is_docked = IsRoomWindowDocked(room_id);
  DrawStandaloneRoomActionStrip(room_id, viewer, /*show_warp_button=*/true,
                                is_docked, {});

  ImGui::Separator();

  // Use per-room viewer; reserve a bottom strip for the shared dungeon
  // status bar so this Windows-mode standalone window mirrors the Workbench
  // canvas pane's affordances.
  if (viewer) {
    const float status_bar_reserved =
        std::max(ImGui::GetFontSize() + ImGui::GetStyle().FramePadding.y * 2.0f,
                 gui::UIConfig::kStatusBarHeight) +
        ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("##StandaloneRoomBody",
                          ImVec2(0.0f, -status_bar_reserved),
                          ImGuiChildFlags_None)) {
      viewer->DrawDungeonCanvas(room_id);
      ConsumeRoomCanvasDeleteShortcut(*viewer);
    }
    ImGui::EndChild();

    bool room_dirty = false;
    if (room_id >= 0 && room_id < static_cast<int>(rooms_.size())) {
      room_dirty = rooms_[room_id].HasUnsavedChanges();
    }
    const char* tool_mode =
        viewer->object_interaction().mode_manager().GetModeName();
    auto status = DungeonStatusBar::BuildState(*viewer, tool_mode, room_dirty);
    status.workflow_mode = workflow_mode_names::kStandalone;
    status.workflow_primary = false;
    status.can_undo = undo_manager_.CanUndo();
    status.can_redo = undo_manager_.CanRedo();
    status.undo_depth = static_cast<int>(undo_manager_.UndoStackSize());
    status.on_undo = [this]() {
      Undo().IgnoreError();
    };
    status.on_redo = [this]() {
      Redo().IgnoreError();
    };
    DungeonStatusBar::Draw(status);
  }
}

void DungeonEditorV2::QueueRoomCanvasDeleteShortcut() {
  if (ImGui::GetCurrentContext() == nullptr) {
    room_canvas_delete_shortcut_frame_.reset();
    return;
  }
  room_canvas_delete_shortcut_frame_ = ImGui::GetFrameCount();
}

void DungeonEditorV2::ExpireStaleRoomCanvasDeleteShortcut() {
  if (!room_canvas_delete_shortcut_frame_.has_value()) {
    return;
  }
  if (ImGui::GetCurrentContext() == nullptr ||
      *room_canvas_delete_shortcut_frame_ != ImGui::GetFrameCount()) {
    room_canvas_delete_shortcut_frame_.reset();
  }
}

bool DungeonEditorV2::ConsumeRoomCanvasDeleteShortcut(
    DungeonCanvasViewer& viewer) {
  ExpireStaleRoomCanvasDeleteShortcut();
  if (!room_canvas_delete_shortcut_frame_.has_value() ||
      ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive() ||
      !viewer.CanHandleRoomCanvasShortcut()) {
    return false;
  }

  room_canvas_delete_shortcut_frame_.reset();
  viewer.DeleteSelectedObjects();
  return true;
}

void DungeonEditorV2::OnRoomSelected(int room_id, RoomSelectionIntent intent) {
  switch (intent) {
    case RoomSelectionIntent::kFocusInWorkbench:
      OnRoomSelected(room_id, /*request_focus=*/true);
      break;
    case RoomSelectionIntent::kOpenStandalone: {
      if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
        return;
      }
      focused_standalone_room_ = room_id;
      OnRoomSelected(room_id, /*request_focus=*/false);
      ShowRoomPanel(room_id);
      if (ImGui::GetCurrentContext()) {
        FocusRoom(room_id);
      }
      break;
    }
    case RoomSelectionIntent::kPreview:
      OnRoomSelected(room_id, /*request_focus=*/false);
      break;
  }
}

void DungeonEditorV2::DetachViewerFromPanels(
    const DungeonCanvasViewer* viewer) {
  if (!viewer) {
    return;
  }
  if (object_selector_panel_ &&
      object_selector_panel_->ResolveCanvasViewer() == viewer) {
    object_selector_panel_->SetCanvasViewer(nullptr);
  }
  if (door_editor_panel_) {
    door_editor_panel_->SetCanvasViewer(nullptr);
  }
  if (sprite_editor_panel_) {
    sprite_editor_panel_->SetCanvasViewer(nullptr);
  }
  if (item_editor_panel_) {
    item_editor_panel_->SetCanvasViewer(nullptr);
  }
  if (custom_collision_panel_) {
    custom_collision_panel_->SetCanvasViewer(nullptr);
    custom_collision_panel_->SetInteraction(nullptr);
  }
  if (water_fill_panel_) {
    water_fill_panel_->SetCanvasViewer(nullptr);
    water_fill_panel_->SetInteraction(nullptr);
  }
  if (wall_kit_studio_panel_) {
    wall_kit_studio_panel_->SetCanvasViewer(nullptr);
  }
  if (overlay_manager_panel_) {
    overlay_manager_panel_->SetState({});
  }
}

void DungeonEditorV2::ApplyCurrentRoomPalette(int room_id) {
  if (!IsValidRoomId(room_id)) {
    return;
  }
  auto& room = rooms_[room_id];
  if (!room.IsLoaded()) {
    return;
  }
  ApplyEntranceRenderContext(room_id);
  project_wall_kits_.ApplyToRoom(room);
  current_palette_id_ = room.ResolveRenderPaletteId();
  current_palette_group_id_ = current_palette_id_;
  palette_editor_.SetCurrentPaletteId(current_palette_id_);
  if (!game_data()) {
    return;
  }
  auto active_palette = room.ResolveActiveDungeonPalette();
  if (active_palette.empty()) {
    return;
  }
  current_palette_ = std::move(active_palette);
  current_palette_group_ = zelda3::BuildDungeonRenderPaletteGroupFromGameData(
      current_palette_, game_data());

  if (auto* viewer = GetViewerForRoom(room_id)) {
    ConfigureViewerRenderContext(viewer, room_id);
    viewer->SetCurrentPaletteId(current_palette_id_);
    viewer->SetCurrentPaletteGroup(current_palette_group_);
  }
  if (object_selector_panel_) {
    object_selector_panel_->SetCurrentPaletteGroup(current_palette_group_);
  }
  if (room_graphics_panel_) {
    room_graphics_panel_->SetCurrentPaletteGroup(current_palette_group_);
  }
  if (object_tile_editor_panel_) {
    object_tile_editor_panel_->SetCurrentPaletteGroupForRoom(
        room_id, current_palette_group_);
  }
}

void DungeonEditorV2::OnRoomSelected(int room_id, bool request_focus) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    LOG_WARN("DungeonEditorV2", "Ignoring invalid room selection: %d", room_id);
    return;
  }
  if (request_focus || focused_standalone_room_ != room_id) {
    focused_standalone_room_.reset();
  }
  if (room_id != current_room_id_ && workbench_panel_) {
    workbench_panel_->NotifyRoomChanged(current_room_id_);
  }
  // An entrance opened by navigation covers only its own target room. Any
  // other room is an ordinary selection and goes back to automatic context.
  if (local_entrance_room_ >= 0 && room_id != local_entrance_room_) {
    DropLocalEntranceContext();
  }
  current_room_id_ = room_id;
  if (automatic_entrance_preview_) {
    const auto context = ResolveDungeonRenderContextForRoom(room_id);
    if (context.uses_entrance()) {
      current_entrance_id_ = context.entrance_slot;
      room_selector_.set_current_entrance_id(current_entrance_id_);
    }
  }
  room_selector_.set_current_room_id(static_cast<uint16_t>(room_id));

  // Track recent rooms (remove if already present, add to front)
  recent_rooms_.erase(
      std::remove(recent_rooms_.begin(), recent_rooms_.end(), room_id),
      recent_rooms_.end());
  recent_rooms_.push_front(room_id);
  if (recent_rooms_.size() > kMaxRecentRooms) {
    recent_rooms_.pop_back();
  }

  if (dungeon_editor_system_) {
    dungeon_editor_system_->SetExternalRoom(&rooms_[room_id]);
  }

  // Update all sub-panels (Object Editor, Sprite Editor, etc.)
  SyncPanelsToRoom(room_id);

  // Sync palette with current room (must happen before early return for focus changes)
  if (room_id >= 0 && room_id < (int)rooms_.size()) {
    auto& room = rooms_[room_id];
    if (!room.IsLoaded()) {
      ApplyExpandedEntityCatalogToRoom(room_id);
      room_loader_.LoadRoom(room_id, room);
    }
    ApplyExpandedEntityCatalogToRoom(room_id);

    ApplyCurrentRoomPalette(room_id);
  }

  // Workbench mode uses a single stable window and does not spawn per-room
  // panels. Keep selection + panels in sync and return.
  if (IsWorkbenchWorkflowEnabled()) {
    if (dependencies_.window_manager && request_focus) {
      // Only force-show if it's already visible or if it's the first initialization
      // This avoids obtrusive behavior when the user explicitly closed it.
      if (dependencies_.window_manager->IsWindowOpen("dungeon.workbench")) {
        dependencies_.window_manager->OpenWindow("dungeon.workbench");
      }
    }
    return;
  }

  // Check if room is already open
  for (int i = 0; i < active_rooms_.Size; i++) {
    if (active_rooms_[i] == room_id) {
      // Always ensure panel is visible, even if already in active_rooms_
      if (dependencies_.window_manager) {
        std::string card_id = absl::StrFormat("dungeon.room_%d", room_id);
        dependencies_.window_manager->OpenWindow(card_id);
      }
      if (request_focus) {
        FocusRoom(room_id);
      }
      return;
    }
  }

  active_rooms_.push_back(room_id);
  room_selector_.set_active_rooms(active_rooms_);

  if (dependencies_.window_manager) {
    // Use unified project/resource labels for room names
    const std::string room_label =
        dungeon_project_labels::GetRoomLabel(dependencies_.project, room_id);
    const std::string room_title =
        MakePanelTitle(absl::StrFormat("[%03X] %s", room_id, room_label));

    std::string base_card_id = absl::StrFormat("dungeon.room_%d", room_id);

    dependencies_.window_manager->RegisterWindow(
        {.card_id = base_card_id,
         .display_name = room_title,
         .window_title = ICON_MD_GRID_ON " " + room_title,
         .icon = ICON_MD_GRID_ON,
         .category = "Dungeon",
         .workflow_group = "Rooms",
         .presentation = WindowPresentationPolicy::OptionalPopOut(),
         .shortcut_hint = "",
         .visibility_flag = nullptr,
         .priority = 200 + room_id});

    dependencies_.window_manager->OpenWindow(base_card_id);
  }
}

void DungeonEditorV2::OnEntranceSelected(int entrance_id) {
  if (entrance_id < 0 || entrance_id >= static_cast<int>(entrances_.size())) {
    return;
  }
  // Navigation only: the entrance decides graphics for its own target room,
  // including a room with several entrances. It is not a global pin, so
  // automatic_entrance_preview_ and any pin from SetGraphicsPreviewEntrance
  // are left alone.
  current_entrance_id_ = entrance_id;
  room_selector_.set_current_entrance_id(entrance_id);
  const int room_id = ResolveEntranceRoomId(entrance_id);
  const bool target_valid =
      room_id >= 0 && room_id < static_cast<int>(rooms_.size());
  const int previous_local_room = local_entrance_room_;
  local_entrance_slot_ = target_valid ? entrance_id : -1;
  local_entrance_room_ = target_valid ? room_id : -1;
  if (previous_local_room >= 0 && previous_local_room != local_entrance_room_) {
    ApplyEntranceRenderContext(previous_local_room);
  }
  RefreshEntranceCameraOverlays();
  if (target_valid) {
    OnRoomSelected(room_id);
  }
  // Rooms that were showing the previous local entrance (or are otherwise
  // open) re-resolve; none of them inherits this entrance.
  RefreshOpenRoomGraphicsContexts();
}

void DungeonEditorV2::SetGraphicsPreviewRegularEntrance(
    int regular_entrance_id) {
  if (regular_entrance_id == -1) {
    SetGraphicsPreviewEntrance(-1);
    return;
  }
  if (regular_entrance_id < 0 ||
      regular_entrance_id >= zelda3::kMaxRegularDungeonEntrances) {
    return;
  }
  SetGraphicsPreviewEntrance(zelda3::kNumDungeonSpawnPoints +
                             regular_entrance_id);
}

void DungeonEditorV2::SetGraphicsPreviewSpawnPoint(int spawn_point) {
  if (spawn_point < 0 || spawn_point >= zelda3::kNumDungeonSpawnPoints) {
    return;
  }
  SetGraphicsPreviewEntrance(spawn_point);
}

void DungeonEditorV2::SetGraphicsPreviewEntrance(int entrance_id) {
  if (entrance_id < -1 || entrance_id >= static_cast<int>(entrances_.size()))
    return;
  if (!is_loaded_) {
    pending_graphics_preview_entrance_ = entrance_id;
    automatic_entrance_preview_ = (entrance_id == -1);
    if (!automatic_entrance_preview_) {
      current_entrance_id_ = entrance_id;
    }
    pinned_entrance_slot_ = automatic_entrance_preview_ ? -1 : entrance_id;
    DropLocalEntranceContext();
    room_selector_.set_current_entrance_id(current_entrance_id_);
    return;
  }
  pending_graphics_preview_entrance_.reset();
  automatic_entrance_preview_ = (entrance_id == -1);
  if (!automatic_entrance_preview_)
    current_entrance_id_ = entrance_id;
  // The only global pin. A deliberate choice (or reset to Auto) replaces any
  // entrance that navigation had scoped to a single room.
  pinned_entrance_slot_ = automatic_entrance_preview_ ? -1 : entrance_id;
  DropLocalEntranceContext();
  room_selector_.set_current_entrance_id(current_entrance_id_);
  RefreshEntranceCameraOverlays();
  OnRoomSelected(current_room_id_, /*request_focus=*/false);
  RefreshOpenRoomGraphicsContexts();
}

void DungeonEditorV2::RefreshOpenRoomGraphicsContexts() {
  std::vector<int> other_room_ids;
  const auto add_other_room = [this, &other_room_ids](int room_id) {
    if (room_id == current_room_id_ || !IsValidRoomId(room_id) ||
        std::find(other_room_ids.begin(), other_room_ids.end(), room_id) !=
            other_room_ids.end()) {
      return;
    }
    other_room_ids.push_back(room_id);
  };
  for (int i = 0; i < active_rooms_.Size; ++i) {
    add_other_room(active_rooms_[i]);
  }
  // Workbench workflows open standalone rooms without listing them in
  // active_rooms_, so also cover every room that owns a viewer.
  room_viewers_.ForEach(
      [&add_other_room](int room_id, std::unique_ptr<DungeonCanvasViewer>&) {
        add_other_room(room_id);
      });
  for (const int room_id : other_room_ids) {
    ApplyCurrentRoomPalette(room_id);
    if (rooms_[room_id].IsLoaded()) {
      rooms_[room_id].PrepareForRender();
    }
  }
  // ApplyCurrentRoomPalette writes editor-wide palette state and, in the
  // workbench, reconfigures the shared viewer. Apply the current room last so
  // that state is never left describing a different room.
  if (IsValidRoomId(current_room_id_)) {
    ApplyCurrentRoomPalette(current_room_id_);
    if (rooms_[current_room_id_].IsLoaded()) {
      rooms_[current_room_id_].PrepareForRender();
    }
  }
}

std::vector<int> DungeonEditorV2::RoomArrivalSlots(int room_id) const {
  std::vector<int> slots;
  if (!rom() || !rom()->is_loaded() || room_id < 0 ||
      room_id >= static_cast<int>(rooms_.size()))
    return slots;
  constexpr int first = zelda3::kNumDungeonSpawnPoints;
  for (int slot = 0; slot < first; ++slot) {
    if (CanEditDungeonSpawnPoint(slot, spawn_points_[slot]) &&
        ResolveEntranceRoomId(slot) == room_id)
      slots.push_back(slot);
  }
  auto layout = zelda3::ResolveEntranceLayout(
      rom()->vector(), zelda3::EntranceLayoutAccess::kInspect);
  if (!layout.ok())
    return slots;
  const int end = first + zelda3::ActiveRegularEntranceCount(*layout);
  for (int slot = first;
       slot < end && slot < static_cast<int>(entrances_.size()); ++slot) {
    const auto& record = entrances_[slot];
    if (record.loaded_layout_kind() == layout->kind &&
        record.loaded_regular_entrance_count() == end - first &&
        record.entrance_id_ == slot - first && record.load_status().ok() &&
        CanEditDungeonEntrance(slot, record) &&
        ResolveEntranceRoomId(slot) == room_id)
      slots.push_back(slot);
  }
  return slots;
}

int DungeonEditorV2::ResolveEntranceRoomId(int entrance_id) const {
  if (entrance_id < 0 || entrance_id >= static_cast<int>(entrances_.size())) {
    return -1;
  }
  if (entrance_id < zelda3::kNumDungeonSpawnPoints) {
    const auto& spawn = spawn_points_[entrance_id];
    return spawn.spawn_id() == entrance_id ? spawn.room_id : -1;
  }
  return entrances_[entrance_id].room_;
}

uint8_t DungeonEditorV2::ResolveSelectedEntranceBlocksetForRoom(
    int room_id) const {
  const DungeonRenderContext context =
      ResolveDungeonRenderContextForRoom(room_id);
  return context.effective_blockset();
}

void DungeonEditorV2::ApplyEntranceRenderContext(int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    return;
  }
  auto& room = rooms_[room_id];
  if (!room.IsLoaded()) {
    return;
  }
  room.SetRenderEntranceBlockset(
      ResolveSelectedEntranceBlocksetForRoom(room_id));
}

void DungeonEditorV2::ConfigureViewerRenderContext(DungeonCanvasViewer* viewer,
                                                   int room_id) {
  if (viewer == nullptr) {
    return;
  }
  const DungeonRenderContext context =
      ResolveDungeonRenderContextForRoom(room_id);
  viewer->SetEntranceRenderContext(context.entrance_slot,
                                   context.effective_blockset());
  viewer->SetEntranceBlocksetResolver([this](int target_room) {
    return ResolveSelectedEntranceBlocksetForRoom(target_room);
  });
  viewer->SetAbyssGbcController(&abyss_gbc_);
  viewer->SetProjectWallKitController(&project_wall_kits_);
  const auto camera = GetEntranceCameraState(context.entrance_slot);
  if (camera.has_value() && camera->room_id == room_id) {
    viewer->SetEntranceCameraOverlay(context.entrance_slot, *camera);
  } else {
    viewer->ClearEntranceCameraOverlay();
  }
}

void DungeonEditorV2::add_room(int room_id) {
  OnRoomSelected(room_id);
}

void DungeonEditorV2::SelectWorkspaceRoom(int room_id) {
  OnRoomSelected(room_id, /*request_focus=*/false);
}

void DungeonEditorV2::OpenRegularEntrance(int entrance_id) {
  int active_count = zelda3::kNumRegularDungeonEntrances;
  if (rom() && rom()->is_loaded()) {
    if (auto layout = zelda3::ResolveEntranceLayout(
            rom()->vector(), zelda3::EntranceLayoutAccess::kInspect);
        layout.ok()) {
      active_count = zelda3::ActiveRegularEntranceCount(*layout);
    }
  }
  if (entrance_id < 0 || entrance_id >= active_count)
    return;
  const int slot = zelda3::kNumDungeonSpawnPoints + entrance_id;
  if (is_loaded_ || dependencies_.window_manager) {
    const auto slots = RoomArrivalSlots(ResolveEntranceRoomId(slot));
    if (std::find(slots.begin(), slots.end(), slot) == slots.end()) {
      if (dependencies_.toast_manager)
        dependencies_.toast_manager->Show(
            "Entrance unavailable. Check the door target.",
            ToastType::kWarning);
      return;
    }
  }
  OnEntranceSelected(slot);
  if (IsWorkbenchWorkflowEnabled() && workbench_panel_) {
    workbench_panel_->FocusEntranceBrowser();
    OpenWindow("dungeon.workbench");
  } else {
    OpenWindow("dungeon.entrance_properties");
  }
}

void DungeonEditorV2::FocusRoom(int room_id) {
  auto it = room_cards_.find(room_id);
  if (it != room_cards_.end()) {
    it->second->Focus();
  }
}

std::string DungeonEditorV2::proposal_review_path() const {
  return workbench_panel_ ? workbench_panel_->loaded_proposal_path() : "";
}

void DungeonEditorV2::RevealLoadedProposal() {
  if (workbench_panel_ && workbench_panel_->proposal_overlay()) {
    workbench_panel_->RequestProposalPreview();
  }
}

absl::Status DungeonEditorV2::Find() {
  room_selector_.RequestSearchFocus();
  if (IsWorkbenchWorkflowEnabled() && workbench_panel_) {
    workbench_panel_->FocusRoomBrowser();
    OpenWindow("dungeon.workbench");
  } else {
    OpenWindow(kRoomSelectorId);
  }
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::LoadProposalForReview(const std::string& path) {
  if (!workbench_panel_) {
    return absl::FailedPreconditionError("Dungeon Workbench is not loaded");
  }
  if (!workbench_panel_->LoadProposalOverlay(path)) {
    return absl::InvalidArgumentError(workbench_panel_->proposal_error());
  }
  OpenWindow("dungeon.workbench");
  workbench_panel_->RequestProposalPreview();
  return absl::OkStatus();
}

void DungeonEditorV2::SelectObject(int obj_id) {
  if (object_selector_panel_) {
    object_selector_panel_->SelectObject(obj_id);
    if (IsWorkbenchWorkflowEnabled() && workbench_panel_) {
      workbench_panel_->OpenObjectSelectorTool();
      OpenWindow("dungeon.workbench");
    } else {
      OpenWindow(kObjectSelectorId);
    }
  }
}

void DungeonEditorV2::SetAgentMode(bool enabled) {
  if (enabled && dependencies_.window_manager) {
    if (IsWorkbenchWorkflowEnabled()) {
      OpenWindow("dungeon.workbench");
      if (workbench_panel_) {
        workbench_panel_->OpenObjectSelectorTool();
      }
    } else {
      OpenWindow(kRoomSelectorId);
      OpenWindow(kObjectSelectorId);
      OpenWindow(kRoomGraphicsId);
    }
    if (object_selector_panel_) {
      object_selector_panel_->SetAgentOptimizedLayout(true);
    }
  }
}

void DungeonEditorV2::ProcessDeferredTextures() {
  gfx::Arena::Get().ProcessTextureQueue(renderer_);
}

void DungeonEditorV2::HandleObjectPlaced(const zelda3::RoomObject& obj) {
  if (!IsValidRoomId(current_room_id_)) {
    LOG_ERROR("DungeonEditorV2", "Cannot place object: Invalid room ID %d",
              current_room_id_);
    const std::string message = absl::StrFormat(
        "Cannot place 0x%02X: invalid room %d", obj.id_, current_room_id_);
    if (object_selector_panel_) {
      object_selector_panel_->SetPlacementError(message);
    } else if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(message, ToastType::kError);
    }
    return;
  }

  auto& room = rooms_[current_room_id_];

  LOG_INFO("DungeonEditorV2",
           "Placing object ID=0x%02X at position (%d,%d) in room %03X", obj.id_,
           obj.x_, obj.y_, current_room_id_);

  room.RenderRoomGraphics();
  LOG_DEBUG("DungeonEditorV2",
            "Object placed and room re-rendered successfully");
  // Brief success feedback so the user knows the placement was accepted.
  // Kept minimal (no inline panel update) — success is non-spammy by design.
  if (dependencies_.toast_manager) {
    dependencies_.toast_manager->Show(
        absl::StrFormat("Placed 0x%02X in room %03X", obj.id_,
                        current_room_id_),
        ToastType::kSuccess);
  }
}

void DungeonEditorV2::VisitGraphicsUsageRooms(
    const std::function<void(int, zelda3::Room&, const std::string&, bool,
                             int)>& visitor) {
  rooms_.ForEachLoaded([&](int id, zelda3::Room& room) {
    ApplyEntranceRenderContext(id);
    const auto previous_blocks = room.blocks();
    const auto previous_main = room.resolved_main_blockset();
    room.LoadRoomGraphics();
    if (room.blocks() != previous_blocks ||
        room.resolved_main_blockset() != previous_main) {
      // Membership resolution must not consume a group change without leaving
      // the room dirty for its eventual on-demand render.
      room.MarkGraphicsDirty();
    }
    const auto context = ResolveDungeonRenderContextForRoom(id);
    visitor(id, room, DungeonRenderContextSourceName(context),
            id == current_room_id_, context.entrance_slot);
  });
}

void DungeonEditorV2::OpenGraphicsEditorForObject(
    int room_id, const zelda3::RoomObject& object, bool stay_in_room) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    LOG_WARN("DungeonEditorV2", "Edit Graphics ignored (invalid room id %d)",
             room_id);
    return;
  }

  auto* editor_manager = static_cast<EditorManager*>(dependencies_.custom_data);
  if (!editor_manager) {
    LOG_WARN("DungeonEditorV2",
             "Edit Graphics ignored (editor manager unavailable)");
    return;
  }

  auto& room = rooms_[room_id];
  ApplyEntranceRenderContext(room_id);
  room.PrepareForRender();
  const auto object_stamp = GraphicsObjectStamp(object);
  std::optional<size_t> placed_index;
  bool ambiguous_placement = false;
  // The canvas callback supplies an object copy, without its room index.
  // Infer a placement only when its scalar identity has one match. An
  // unmatched copy is a catalog pattern; duplicates may be previewed, but
  // their mutation source is ambiguous until the callback carries an index.
  const auto& placed_objects = room.GetTileObjects();
  for (size_t i = 0; i < placed_objects.size(); ++i) {
    if (GraphicsObjectStamp(placed_objects[i]) != object_stamp)
      continue;
    if (placed_index) {
      ambiguous_placement = true;
      break;
    }
    placed_index = i;
  }
  auto context = MakeDungeonGraphicsEditContext(room, object, game_data_);
  if (!context.ok()) {
    LOG_WARN("DungeonEditorV2", "Edit Graphics: %s",
             std::string(context.status().message()).c_str());
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(std::string(context.status().message()),
                                        ToastType::kWarning);
    }
    return;
  }
  const auto entrance = ResolveDungeonRenderContextForRoom(room_id);
  context->label +=
      absl::StrFormat(" / %s", DungeonRenderContextSourceName(entrance));
  auto resolve_live_source =
      [this, room_id, object, object_stamp, placed_index, ambiguous_placement,
       entrance, owner = game_data_,
       source_rom = rom_](GraphicsEditContext& fresh) -> absl::Status {
    if (game_data_ != owner || rom_ != source_rom || !rom_ ||
        !rom_->is_loaded()) {
      return absl::FailedPreconditionError("Dungeon source session changed");
    }
    if (ambiguous_placement) {
      return absl::FailedPreconditionError(
          "Dungeon object placement is ambiguous; reopen Graphics");
    }
    auto* live_room = rooms_.GetIfMaterialized(room_id);
    if (!live_room || !live_room->IsLoaded()) {
      return absl::FailedPreconditionError("Dungeon source room changed");
    }
    if (!SameGraphicsEntrance(entrance,
                              ResolveDungeonRenderContextForRoom(room_id))) {
      return absl::FailedPreconditionError(
          "Dungeon entrance or blockset source changed; reopen Graphics");
    }
    const zelda3::RoomObject* live_object = &object;
    if (placed_index) {
      const auto& objects = live_room->GetTileObjects();
      if (*placed_index >= objects.size() ||
          GraphicsObjectStamp(objects[*placed_index]) != object_stamp) {
        return absl::FailedPreconditionError(
            "Dungeon object placement changed; reopen Graphics");
      }
      live_object = &objects[*placed_index];
    }
    ApplyEntranceRenderContext(room_id);
    // Prepare resolves changed assignments and committed sheet revisions. A
    // read-only source check must not invalidate an unchanged staged preview.
    live_room->PrepareForRender();
    auto refreshed =
        MakeDungeonGraphicsEditContext(*live_room, *live_object, owner);
    if (!refreshed.ok())
      return refreshed.status();
    fresh = std::move(*refreshed);
    return absl::OkStatus();
  };
  context->resolve_live_source = resolve_live_source;
  ConfigureStagedGraphicsPreview(*context, room_id, resolve_live_source);
  // Display refresh retains its earlier captured-source behavior. The strict
  // live resolver runs only at the palette/pixel mutation boundary.
  context->refresh_palettes = [this, room_id, object, owner = game_data_](
                                  GraphicsEditContext& source) -> absl::Status {
    if (game_data_ != owner) {
      return absl::FailedPreconditionError("Dungeon source session changed");
    }
    auto& live_room = rooms_[room_id];
    ApplyEntranceRenderContext(room_id);
    live_room.MarkGraphicsDirty();
    live_room.PrepareForRender();
    auto refreshed = MakeDungeonGraphicsEditContext(live_room, object, owner);
    if (!refreshed.ok())
      return refreshed.status();
    return UpdateGraphicsContextPalettes(source, std::move(*refreshed));
  };
  context->render_preview =
      [this, room_id]() -> absl::StatusOr<usage_preview::PreviewImage> {
    auto& source = rooms_[room_id];
    ApplyEntranceRenderContext(room_id);
    // A stroke updates store pixels before committing its revision. Usage
    // Preview already throttles on pixel changes; render those live pixels too.
    source.MarkGraphicsDirty();
    source.PrepareForRender();
    zelda3::RoomLayerManager layers;
    layers.ApplyLayerMerging(source.layer_merging());
    layers.ApplyRoomEffect(source.effect());
    layers.ApplyGameLayerRegisters(source.GameLayerRegisters());
    gfx::Bitmap composite;
    source.RenderComposite(layers, composite);
    return usage_preview::SnapshotBitmap(composite);
  };
  context->return_to_source = [this, editor_manager, room_id]() {
    editor_manager->SwitchToEditor(EditorType::kDungeon, true);
    OnRoomSelected(room_id);
  };

  if (auto* editor_set = editor_manager->GetCurrentEditorSet()) {
    if (auto* graphics = editor_set->GetGraphicsEditor()) {
      const auto loaded =
          editor_manager->EnsureEditorAssetsLoaded(EditorType::kGraphics);
      if (!loaded.ok()) {
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(std::string(loaded.message()),
                                            ToastType::kWarning);
        }
        return;
      }
      auto* workspace = dependencies_.window_manager;
      const auto session = dependencies_.session_id;
      const bool was_open = workspace && workspace->IsWindowOpen(
                                             session, "graphics.pixel_editor");
      const auto status = graphics->OpenInContext(std::move(*context));
      if (!status.ok()) {
        LOG_WARN("DungeonEditorV2", "Edit Graphics: %s",
                 std::string(status.message()).c_str());
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(std::string(status.message()),
                                            ToastType::kWarning);
        }
        return;
      }
      if (stay_in_room && workspace) {
        workspace->SetWindowPinned(session, "graphics.pixel_editor", true);
        if (!was_open)
          workspace->OpenWindowFloating(session, "graphics.pixel_editor");
        workspace->OpenWindow(session, "graphics.pixel_editor");
      } else {
        editor_manager->SwitchToEditor(EditorType::kGraphics, true);
      }
    }
  }
}

void DungeonEditorV2::OpenPlacedPattern(int room_id, bool door, size_t index) {
  if (!wall_kit_studio_panel_)
    return;
  OnRoomSelected(room_id);
  auto* viewer = GetViewerForRoom(room_id);
  wall_kit_studio_panel_->SetCanvasViewer(viewer);
  wall_kit_studio_panel_->OpenPlacedPattern(room_id, door, index);
  if (viewer)
    viewer->ShowWallKitStudio();
  else
    OpenWindow("dungeon.wall_kit_studio");
}

absl::Status DungeonEditorV2::OpenObjectTileEditorForObject(
    int room_id, const zelda3::RoomObject& object) {
  if (object_tile_editor_panel_ == nullptr) {
    return absl::FailedPreconditionError(
        "Object Tile Editor panel is unavailable");
  }
  if (dependencies_.window_manager == nullptr) {
    return absl::FailedPreconditionError(
        "Workspace window manager is unavailable");
  }
  if (rom_ == nullptr || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    return absl::OutOfRangeError("Dungeon room id is outside the room store");
  }
  const bool custom = zelda3::HasActiveCustomObjectOverride(object);
  if (!custom &&
      !zelda3::ObjectTileEditor::IsEditableStandardObject(object.id_)) {
    return absl::UnimplementedError(
        "Tile editing is not yet supported for this object layout");
  }
  if (game_data_ == nullptr ||
      game_data_->palette_groups.dungeon_main.empty()) {
    return absl::FailedPreconditionError("Dungeon palette data is unavailable");
  }

  auto& room = rooms_[room_id];
  if (!room.IsLoaded()) {
    RETURN_IF_ERROR(room_loader_.LoadRoom(room_id, room));
  }
  ApplyExpandedEntityCatalogToRoom(room_id);
  ApplyEntranceRenderContext(room_id);
  project_wall_kits_.ApplyToRoom(room);
  room.PrepareForRender();

  const auto room_palette = room.ResolveActiveDungeonPalette();
  if (room_palette.empty()) {
    return absl::OutOfRangeError(
        "Room resolves to an unavailable dungeon palette");
  }
  const auto palette_group = zelda3::BuildDungeonRenderPaletteGroupFromGameData(
      room_palette, game_data_);

  const absl::Status open_status =
      custom ? object_tile_editor_panel_->OpenForCustomObject(
                   object.id_, object.size_ & 0x1F, room_id, &rooms_,
                   palette_group)
             : object_tile_editor_panel_->OpenForObject(object.id_, room_id,
                                                        &rooms_, palette_group);
  if (!open_status.ok()) {
    // A modified hidden session rejects replacement to prevent data loss.
    // Surface that existing session so the user can apply, revert, or use the
    // explicit discard action described by the returned status.
    if (object_tile_editor_panel_->IsOpen()) {
      (void)dependencies_.window_manager->OpenWindow(
          object_tile_editor_panel_->GetId());
    }
    return open_status;
  }
  if (!dependencies_.window_manager->OpenWindow(
          object_tile_editor_panel_->GetId())) {
    object_tile_editor_panel_->Close();
    return absl::NotFoundError(
        "Object Tile Editor window is not registered in this session");
  }
  return absl::OkStatus();
}

void DungeonEditorV2::SwapRoomInPanel(int old_room_id, int new_room_id) {
  // Defer the swap until after the current frame's draw phase completes
  // This prevents modifying data structures while ImGui is still using them
  if (new_room_id < 0 || new_room_id >= static_cast<int>(rooms_.size())) {
    return;
  }
  pending_swap_.old_room_id = old_room_id;
  pending_swap_.new_room_id = new_room_id;
  pending_swap_.pending = true;
}

void DungeonEditorV2::ProcessPendingSwap() {
  if (!pending_swap_.pending) {
    return;
  }

  int old_room_id = pending_swap_.old_room_id;
  int new_room_id = pending_swap_.new_room_id;
  pending_swap_.pending = false;

  // Find the position of old_room in active_rooms_
  int swap_index = -1;
  for (int i = 0; i < active_rooms_.Size; i++) {
    if (active_rooms_[i] == old_room_id) {
      swap_index = i;
      break;
    }
  }

  if (swap_index < 0) {
    // Old room not found in active rooms, just select the new one
    OnRoomSelected(new_room_id);
    return;
  }

  // Avoid swapping into an already-open room panel (the per-room maps assume
  // room IDs are unique). In this case, just focus/select the existing room.
  for (int i = 0; i < active_rooms_.Size; i++) {
    if (i != swap_index && active_rooms_[i] == new_room_id) {
      OnRoomSelected(new_room_id);
      return;
    }
  }

  // Preserve the old panel's stable ImGui window identity by transferring its
  // slot id to the new room id.
  int slot_id = -1;
  if (auto it = room_panel_slot_ids_.find(old_room_id);
      it != room_panel_slot_ids_.end()) {
    slot_id = it->second;
    room_panel_slot_ids_.erase(it);
  } else {
    slot_id = next_room_panel_slot_id_++;
  }
  room_panel_slot_ids_[new_room_id] = slot_id;

  // Preserve the viewer instance so canvas pan/zoom and UI state don't reset
  // when navigating with arrows (swap-in-panel).
  room_viewers_.Rename(old_room_id, new_room_id);

  // Replace old room with new room in active_rooms_
  active_rooms_[swap_index] = new_room_id;
  room_selector_.set_active_rooms(active_rooms_);

  // Unregister old panel
  if (dependencies_.window_manager) {
    std::string old_card_id = absl::StrFormat("dungeon.room_%d", old_room_id);
    const bool old_pinned =
        dependencies_.window_manager->IsWindowPinned(old_card_id);
    dependencies_.window_manager->UnregisterWindow(old_card_id);

    // Register new panel using unified project/resource labels
    const std::string room_label = dungeon_project_labels::GetRoomLabel(
        dependencies_.project, new_room_id);
    std::string new_room_title =
        MakePanelTitle(absl::StrFormat("[%03X] %s", new_room_id, room_label));

    std::string new_card_id = absl::StrFormat("dungeon.room_%d", new_room_id);

    dependencies_.window_manager->RegisterWindow(
        {.card_id = new_card_id,
         .display_name = new_room_title,
         .window_title = ICON_MD_GRID_ON " " + new_room_title,
         .icon = ICON_MD_GRID_ON,
         .category = "Dungeon",
         .workflow_group = "Rooms",
         .presentation = WindowPresentationPolicy::OptionalPopOut(),
         .shortcut_hint = "",
         .visibility_flag = nullptr,
         .priority = 200 + new_room_id});

    if (old_pinned) {
      dependencies_.window_manager->SetWindowPinned(new_card_id, true);
    }
    dependencies_.window_manager->OpenWindow(new_card_id);
  }

  // Clean up old room's card and viewer; ShowRoomPanel creates aligned PanelWindow
  room_cards_.erase(old_room_id);
  ShowRoomPanel(new_room_id);

  // The panel keeps its focus and viewer when it changes rooms.
  if (focused_standalone_room_ == old_room_id) {
    focused_standalone_room_ = new_room_id;
  }
  OnRoomSelected(new_room_id, /*request_focus=*/false);
}

void DungeonEditorV2::ProcessPendingWorkflowMode() {
  if (pending_modular_workspace_.pending) {
    const int room_id = pending_modular_workspace_.room_id;
    const bool lightweight = pending_modular_workspace_.lightweight;
    const bool open_selector = pending_modular_workspace_.open_selector;
    pending_modular_workspace_.pending = false;
    OpenModularRoomWorkspace(room_id, lightweight, open_selector);
    return;
  }
  if (!pending_workflow_mode_.pending) {
    return;
  }

  const bool enabled = pending_workflow_mode_.enabled;
  const bool show_toast = pending_workflow_mode_.show_toast;
  pending_workflow_mode_.pending = false;
  SetWorkbenchWorkflowMode(enabled, show_toast);
}

void DungeonEditorV2::ProcessPendingStandaloneToolWindow() {
  if (!pending_standalone_tool_window_.pending) {
    return;
  }

  PendingStandaloneToolWindow request =
      std::move(pending_standalone_tool_window_);
  pending_standalone_tool_window_ = {};

  auto* window_manager = dependencies_.window_manager;
  if (!window_manager) {
    return;
  }

  if (!window_manager->OpenWindow(request.session_id, request.window_id)) {
    return;
  }

  if (ImGui::GetCurrentContext() != nullptr) {
    const std::string window_name = window_manager->GetWorkspaceWindowName(
        request.session_id, request.window_id);
    if (!window_name.empty()) {
      ImGui::SetWindowFocus(window_name.c_str());
    }
  }
}

void DungeonEditorV2::TouchViewerLru(int room_id) {
  room_viewers_.Touch(room_id);
}

void DungeonEditorV2::RemoveViewerFromLru(int room_id) {
  // No-op: LruCache handles removal internally via Erase()
  (void)room_id;
}

void DungeonEditorV2::WireViewerPanelCallbacks(DungeonCanvasViewer* viewer) {
  if (!viewer) {
    return;
  }

  viewer->SetShowObjectPanelCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->OpenObjectSelectorTool();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow(kObjectSelectorId);
  });
  viewer->SetShowSpritePanelCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->OpenSpriteTool();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow("dungeon.sprite_editor");
  });
  viewer->SetShowItemPanelCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->OpenItemTool();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow("dungeon.item_editor");
  });
  viewer->SetShowRoomListCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->FocusRoomMatrix();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow(DungeonEditorV2::kRoomSelectorId);
  });
  viewer->SetShowRoomMatrixCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->FocusRoomMatrix();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow(kRoomMatrixId);
  });
  viewer->SetShowEntranceListCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->FocusEntranceBrowser();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow("dungeon.entrance_properties");
  });
  viewer->SetPopOutRoomCallback(
      [this](int target_room_id) { PopOutRoomPanel(target_room_id); });
  viewer->SetDuplicateRoomViewCallback(
      [this](int target_room_id) { DuplicateRoomView(target_room_id); });
  viewer->SetShowRoomGraphicsCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->OpenRoomGraphicsTool();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow(kRoomGraphicsId);
  });
  viewer->SetCheckObjectCoverageCallback(
      [this](int room_id, const zelda3::RoomObject& object) {
        FocusObjectCoverage(room_id, object);
      });
  viewer->SetShowDoorEditorCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->OpenDoorTool();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow("dungeon.door_editor");
  });
  viewer->SetShowDungeonSettingsCallback([this]() {
    if (workbench_panel_) {
      workbench_panel_->FocusRoomInspector();
    }
    OpenWindow("dungeon.workbench");
  });
  viewer->SetShowPaletteEditorCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->OpenPaletteTool();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow(kPaletteEditorId);
  });
  viewer->SetPlacedPatternCallback(
      [this](int room_id, bool door, size_t index) {
        OpenPlacedPattern(room_id, door, index);
      });
  viewer->SetShowWallKitStudioCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->OpenWallKitStudioTool();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow("dungeon.wall_kit_studio");
  });
  viewer->SetShowCustomCollisionCallback([this, viewer]() {
    if (viewer == workbench_viewer_.get() && workbench_panel_) {
      workbench_panel_->OpenCustomCollisionTool();
      OpenWindow("dungeon.workbench");
      return;
    }
    OpenWindow("dungeon.custom_collision");
  });
  viewer->SetGraphicsKitCallbacks(
      [this]() { return ListGraphicsKits(); },
      [this](int target_room_id, std::string_view kit_id) {
        return ApplyGraphicsKitPreview(target_room_id, kit_id);
      },
      [this](int target_room_id) { ClearGraphicsKitPreview(target_room_id); });
  viewer->SetEditGraphicsCallback(
      [this](int target_room_id, const zelda3::RoomObject& object) {
        OpenGraphicsEditorForObject(target_room_id, object, true);
      });
  viewer->SetEditObjectTilesCallback(
      [this](int target_room_id, const zelda3::RoomObject& object) {
        const absl::Status status =
            OpenObjectTileEditorForObject(target_room_id, object);
        if (status.ok()) {
          return;
        }
        LOG_ERROR("DungeonEditorV2", "Edit Object Tiles failed: %s",
                  status.message().data());
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(
              absl::StrFormat("Edit Object Tiles failed: %s", status.message()),
              ToastType::kError);
        }
      });
  viewer->SetSaveRoomCallback([this](int target_room_id) {
    auto status = SaveRoom(target_room_id);
    if (!status.ok()) {
      LOG_ERROR("DungeonEditorV2", "Apply Room failed: %s",
                status.message().data());
      if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(
            absl::StrFormat("Apply Room failed: %s", status.message()),
            ToastType::kError);
      }
      return;
    }
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show("Applied room to ROM buffer",
                                        ToastType::kSuccess);
    }
  });
}

void DungeonEditorV2::ShowActorPreview(
    int room_id, const std::shared_ptr<ActorCanvasPreview>& ghost) {
  if (room_id == current_room_id_) {
    if (auto* viewer = GetViewerForRoom(room_id)) {
      viewer->SetSpritesVisible(true);
      viewer->character_preview = ghost;
    }
  }
}
SpriteInteractionHandler* DungeonEditorV2::ActorProposalHandler(int room_id) {
  if (room_id != current_room_id_ || room_id < 0 || room_id >= rooms_.size())
    return nullptr;
  auto* viewer = GetViewerForRoom(room_id);
  if (!viewer || viewer->header_read_only() ||
      !viewer->IsObjectInteractionEnabled())
    return nullptr;
  // Navigation can select this room before its first canvas frame.
  viewer->object_interaction().SetCurrentRoom(&rooms_, room_id);
  return &viewer->object_interaction().entity_coordinator().sprite_handler();
}

DungeonCanvasViewer* DungeonEditorV2::GetViewerForRoom(int room_id) {
  if (IsWorkbenchWorkflowEnabled() && focused_standalone_room_ != room_id) {
    return GetWorkbenchViewer();
  }

  return GetStandaloneViewerForRoom(room_id);
}

DungeonCanvasViewer* DungeonEditorV2::GetStandaloneViewerForRoom(int room_id) {
  // Set eviction predicate to protect active rooms from eviction
  room_viewers_.SetEvictionPredicate([this](const int& candidate) {
    for (int i = 0; i < active_rooms_.size(); ++i) {
      if (active_rooms_[i] == candidate)
        return false;
    }
    return true;
  });

  if (auto* existing = room_viewers_.Get(room_id)) {
    // Viewer already exists - Get() already touched LRU
    auto* viewer_ptr = existing->get();
    RefreshViewerRuntimeContext(viewer_ptr, room_id);
    ApplyEntranceRenderContext(room_id);

    // Update pinned state from manager
    if (dependencies_.window_manager) {
      std::string card_id = absl::StrFormat("dungeon.room_%d", room_id);
      viewer_ptr->SetPinned(
          dependencies_.window_manager->IsWindowPinned(card_id));
      viewer_ptr->SetPinCallback([this, card_id, room_id](bool pinned) {
        if (dependencies_.window_manager) {
          dependencies_.window_manager->SetWindowPinned(card_id, pinned);
          if (auto* existing_viewer = room_viewers_.Get(room_id)) {
            (*existing_viewer)->SetPinned(pinned);
          }
        }
      });
    }

    return viewer_ptr;
  }

  // Creating a new viewer - Insert will handle LRU and eviction
  {
    auto viewer = std::make_unique<DungeonCanvasViewer>(rom_);
    viewer->SetCompactHeaderMode(true);
    viewer->SetRoomDetailsExpanded(false);
    DungeonCanvasViewer* viewer_ptr = viewer.get();
    ConfigureEditableViewer(viewer_ptr);
    viewer->SetRoomNavigationCallback([this](int target_room) {
      if (target_room >= 0 && target_room < static_cast<int>(rooms_.size())) {
        OnRoomSelected(target_room, RoomSelectionIntent::kOpenStandalone);
      }
    });
    // Swap callback swaps the room in the current panel instead of opening new
    viewer->SetRoomSwapCallback([this](int old_room, int new_room) {
      SwapRoomInPanel(old_room, new_room);
    });
    // Wire up pinning for room panels.
    if (dependencies_.window_manager) {
      std::string card_id = absl::StrFormat("dungeon.room_%d", room_id);
      viewer->SetPinned(dependencies_.window_manager->IsWindowPinned(card_id));
      viewer->SetPinCallback([this, card_id, room_id](bool pinned) {
        if (dependencies_.window_manager) {
          dependencies_.window_manager->SetWindowPinned(card_id, pinned);
          // Sync state back to viewer in all panels showing this room
          if (auto* existing_viewer = room_viewers_.Get(room_id)) {
            (*existing_viewer)->SetPinned(pinned);
          }
        }
      });
    }

    auto* stored = room_viewers_.Insert(room_id, std::move(viewer));
    RefreshViewerRuntimeContext(stored->get(), room_id);
    ApplyEntranceRenderContext(room_id);
    return stored->get();
  }
}

void DungeonEditorV2::ConfigureEditableViewer(DungeonCanvasViewer* viewer) {
  ConfigureViewerUndoHooks(viewer);
  viewer->object_interaction().SetObjectPlacedCallback(
      [this](const zelda3::RoomObject& obj) { HandleObjectPlaced(obj); });
  WireViewerPanelCallbacks(viewer);
}

void DungeonEditorV2::RefreshViewerRuntimeContext(DungeonCanvasViewer* viewer,
                                                  int room_id,
                                                  bool rebind_project,
                                                  DungeonRoomStore* rooms) {
  if (!viewer) {
    return;
  }

  if (viewer->rom() != rom_) {
    viewer->SetRom(rom_);
  }
  if (!rooms)
    rooms = &rooms_;
  if (viewer->rooms() != rooms) {
    viewer->SetRooms(rooms);
  }
  EnsureExpandedEntityCatalog();
  ApplyExpandedEntityCatalogToViewer(viewer, expanded_entity_catalog());
  ApplyExpandedEntityCatalogToRoom(room_id);
  // Bind only a viewer that has no room yet (or on a project rebind). Viewer
  // lookups such as Undo's must not rebind a viewer that is showing another
  // room: SetCurrentRoom clears selections and finishes gestures on a change.
  if (IsValidRoomId(room_id) &&
      (rebind_project || !viewer->object_interaction().IsBoundTo(rooms))) {
    viewer->object_interaction().SetCurrentRoom(rooms, room_id);
  }
  if (viewer->game_data() != game_data_) {
    viewer->SetGameData(game_data_);
  }
  viewer->SetRenderer(renderer_);
  viewer->SetCurrentPaletteGroup(current_palette_group_);
  viewer->SetCurrentPaletteId(current_palette_id_);
  ConfigureViewerRenderContext(viewer, room_id);
  viewer->SetEditorSystem(dungeon_editor_system_.get());
  viewer->SetMinecartTrackPanel(minecart_track_editor_panel_);
  if (rebind_project || viewer->project() != dependencies_.project) {
    viewer->SetProject(dependencies_.project);
  }
}

DungeonCanvasViewer* DungeonEditorV2::GetWorkbenchViewer() {
  if (!workbench_viewer_) {
    workbench_viewer_ = std::make_unique<DungeonCanvasViewer>(rom_);
    auto* viewer = workbench_viewer_.get();
    viewer->SetCompactHeaderMode(true);
    viewer->SetRoomDetailsExpanded(false);
    viewer->SetHeaderVisible(false);
    viewer->SetHeaderHiddenMetadataHudVisible(false);
    ConfigureEditableViewer(viewer);

    // In workbench mode, arrow navigation swaps the current room without
    // changing window identities.
    viewer->SetRoomSwapCallback([this](int /*old_room*/, int new_room) {
      OnRoomSelected(new_room, /*request_focus=*/false);
    });
    viewer->SetRoomNavigationCallback([this](int target_room) {
      OnRoomSelected(target_room, /*request_focus=*/false);
    });
  }

  auto* viewer = workbench_viewer_.get();
  RefreshViewerRuntimeContext(viewer, current_room_id_);
  return viewer;
}

DungeonCanvasViewer* DungeonEditorV2::GetWorkbenchCompareViewer(int room_id) {
  if (!workbench_compare_viewer_) {
    workbench_compare_viewer_ = std::make_unique<DungeonCanvasViewer>(rom_);
    auto* viewer = workbench_compare_viewer_.get();
    viewer->SetCompactHeaderMode(true);
    viewer->SetRoomDetailsExpanded(false);
    viewer->SetHeaderHiddenMetadataHudVisible(false);
    // Compare viewer is read-only by default: no object selection/mutation, but
    // still allows canvas pan/zoom.
    viewer->SetObjectInteractionEnabled(false);
    viewer->SetHeaderReadOnly(true);
    viewer->SetHeaderVisible(false);
  }

  auto* viewer = workbench_compare_viewer_.get();
  RefreshViewerRuntimeContext(viewer, room_id);
  viewer->SetObjectInteractionEnabled(false);
  viewer->SetHeaderReadOnly(true);
  viewer->SetHeaderVisible(false);
  return viewer;
}

void DungeonEditorV2::SyncPanelsToRoom(int room_id) {
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->SetActiveRoom(room_id);
  }
  // Update object editor card with current viewer
  if (object_selector_panel_) {
    object_selector_panel_->SetCanvasViewerProvider(
        [this]() { return GetViewerForRoom(current_room_id_); });
    object_selector_panel_->SetCurrentRoom(room_id);
    object_selector_panel_->SetCanvasViewer(GetViewerForRoom(room_id));
  }
  if (door_editor_panel_) {
    door_editor_panel_->SetCanvasViewerProvider(
        [this]() { return GetViewerForRoom(current_room_id_); });
    door_editor_panel_->SetCurrentRoom(room_id);
    door_editor_panel_->SetCanvasViewer(GetViewerForRoom(room_id));
  }

  // Update sprite and item editor panels with current viewer
  if (sprite_editor_panel_) {
    sprite_editor_panel_->SetCanvasViewer(GetViewerForRoom(room_id));
  }
  if (item_editor_panel_) {
    item_editor_panel_->SetCanvasViewer(GetViewerForRoom(room_id));
  }
  if (custom_collision_panel_) {
    auto* viewer = GetViewerForRoom(room_id);
    custom_collision_panel_->SetCanvasViewer(viewer);
    if (viewer) {
      custom_collision_panel_->SetInteraction(&viewer->object_interaction());
    }
  }
  if (water_fill_panel_) {
    auto* viewer = GetViewerForRoom(room_id);
    water_fill_panel_->SetCanvasViewer(viewer);
    if (viewer) {
      water_fill_panel_->SetInteraction(&viewer->object_interaction());
    }
  }

  if (room_tag_editor_panel_) {
    room_tag_editor_panel_->SetCurrentRoomId(room_id);
  }
  if (fun_metrics_panel_) {
    fun_metrics_panel_->SetCurrentRoomId(room_id);
  }
  if (wall_kit_studio_panel_) {
    wall_kit_studio_panel_->SetCurrentRoomId(room_id);
    wall_kit_studio_panel_->SetCanvasViewer(GetViewerForRoom(room_id));
  }

  if (overlay_manager_panel_) {
    auto* viewer = GetViewerForRoom(room_id);
    if (viewer) {
      OverlayManagerPanel::OverlayState overlay_state;
      overlay_state.show_grid = viewer->mutable_show_grid();
      overlay_state.show_object_bounds = viewer->mutable_show_object_bounds();
      overlay_state.show_coordinate_overlay =
          viewer->mutable_show_coordinate_overlay();
      overlay_state.show_room_debug_info =
          viewer->mutable_show_room_debug_info();
      overlay_state.show_texture_debug = viewer->mutable_show_texture_debug();
      overlay_state.show_layer_info = viewer->mutable_show_layer_info();
      overlay_state.show_minecart_tracks =
          viewer->mutable_show_minecart_tracks();
      overlay_state.show_custom_collision =
          viewer->mutable_show_custom_collision_overlay();
      overlay_state.show_track_collision =
          viewer->mutable_show_track_collision_overlay();
      overlay_state.show_camera_quadrants =
          viewer->mutable_show_camera_quadrant_overlay();
      overlay_state.show_minecart_sprites =
          viewer->mutable_show_minecart_sprite_overlay();
      overlay_state.show_collision_legend =
          viewer->mutable_show_track_collision_legend();
      overlay_manager_panel_->SetState(overlay_state);
    }
  }
}

void DungeonEditorV2::ShowRoomPanel(int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    return;
  }

  bool already_active = false;
  for (int i = 0; i < active_rooms_.Size; ++i) {
    if (active_rooms_[i] == room_id) {
      already_active = true;
      break;
    }
  }
  if (!already_active) {
    active_rooms_.push_back(room_id);
    room_selector_.set_active_rooms(active_rooms_);
  }

  std::string card_id = absl::StrFormat("dungeon.room_%d", room_id);
  const std::string room_label =
      dungeon_project_labels::GetRoomLabel(dependencies_.project, room_id);
  const std::string room_title =
      MakePanelTitle(absl::StrFormat("[%03X] %s", room_id, room_label));
  std::string stable_id = MakeWindowId(card_id);

  if (dependencies_.window_manager) {
    if (!dependencies_.window_manager->GetWindowDescriptor(
            dependencies_.window_manager->GetActiveSessionId(), card_id)) {
      dependencies_.window_manager->RegisterWindow(
          {.card_id = card_id,
           .display_name = room_title,
           .window_title = ICON_MD_GRID_ON " " + room_title,
           .icon = ICON_MD_GRID_ON,
           .category = "Dungeon",
           .workflow_group = "Rooms",
           .presentation = WindowPresentationPolicy::OptionalPopOut(),
           .shortcut_hint = "",
           .visibility_flag = nullptr,
           .priority = 200 + room_id});
    }
    if (const auto* descriptor =
            dependencies_.window_manager->GetWindowDescriptor(
                dependencies_.window_manager->GetActiveSessionId(), card_id)) {
      stable_id = descriptor->card_id;
    }
    dependencies_.window_manager->OpenWindow(card_id);
  }

  // Create or update the PanelWindow for this room with matching
  // WindowDescriptor identity so DockBuilder, Undo/Redo, and Focus align.
  if (room_cards_.find(room_id) == room_cards_.end()) {
    (void)GetOrCreateRoomPanelSlotId(room_id);
    auto card =
        std::make_shared<gui::PanelWindow>(room_title.c_str(), ICON_MD_GRID_ON);
    card->SetStableId(stable_id);
    card->SetDefaultSize(620, 700);
    room_cards_[room_id] = card;
  }
}

void DungeonEditorV2::PopOutRoomPanel(int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    return;
  }
  ShowRoomPanel(room_id);
  if (std::find(pending_popout_room_ids_.begin(),
                pending_popout_room_ids_.end(),
                room_id) == pending_popout_room_ids_.end()) {
    pending_popout_room_ids_.push_back(room_id);
  }
  if (auto it = room_cards_.find(room_id);
      it != room_cards_.end() && it->second) {
    it->second->RequestForceUndock();
    it->second->Focus();
  }
  if (dependencies_.window_manager) {
    dependencies_.window_manager->OpenWindowFloating(
        dependencies_.window_manager->GetActiveSessionId(),
        absl::StrFormat("dungeon.room_%d", room_id));
  }
}

void DungeonEditorV2::DuplicateRoomView(int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    return;
  }
  ShowRoomPanel(room_id);
  FocusRoom(room_id);
}

void DungeonEditorV2::DrawTabletRoom() {
  if (!is_loaded_ || !rom_ || zelda3::IsCompiledSplitTableRom(rom_->vector())) {
    ImGui::TextWrapped("Open an editable dungeon in the full workspace.");
    return;
  }
  const int room = current_room_id();
  if (!EnsureRoomPreparedForCanvas(room))
    return;
  ApplyEntranceRenderContext(room);
  // Match the object selector's target, including workbench and detached rooms.
  if (auto* viewer = GetViewerForRoom(room)) {
    const bool header = viewer->header_visible();
    const bool hud = viewer->show_header_hidden_metadata_hud();
    viewer->SetHeaderHiddenMetadataHudVisible(false);
    viewer->SetHeaderVisible(false);
    viewer->DrawDungeonCanvas(room);
    viewer->SetHeaderVisible(header);
    viewer->SetHeaderHiddenMetadataHudVisible(hud);
    ConsumeRoomCanvasDeleteShortcut(*viewer);
  }
}

void DungeonEditorV2::DrawFocusedRoomTab(
    int room_id, const std::function<void()>& open_workbench) {
  if (!EnsureRoomPreparedForCanvas(room_id)) {
    return;
  }
  auto* viewer = GetStandaloneViewerForRoom(room_id);
  if (!viewer) {
    ImGui::TextDisabled(tr("Room %03X viewer unavailable."), room_id);
    return;
  }

  if (ImGui::GetCurrentContext() != nullptr &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
      (current_room_id_ != room_id || focused_standalone_room_ != room_id)) {
    focused_standalone_room_ = room_id;
    OnRoomSelected(room_id, /*request_focus=*/false);
  }

  const std::string room_label =
      dungeon_project_labels::GetRoomLabel(dependencies_.project, room_id);
  ImGui::AlignTextToFramePadding();
  ImGui::TextWrapped(ICON_MD_GRID_ON " [%03X] %s", room_id, room_label.c_str());

  const bool is_docked =
      ImGui::GetCurrentContext() != nullptr && ImGui::IsWindowDocked();
  DrawStandaloneRoomActionStrip(room_id, viewer, /*show_warp_button=*/false,
                                is_docked, open_workbench);
  ImGui::Separator();

  if (ImGui::BeginChild("##FocusedRoomCanvas", ImVec2(0.0f, 0.0f),
                        ImGuiChildFlags_None)) {
    viewer->DrawDungeonCanvas(room_id);
    ConsumeRoomCanvasDeleteShortcut(*viewer);
  }
  ImGui::EndChild();
}

void DungeonEditorV2::DrawEditorMenu() {
  auto* window_manager = dependencies_.window_manager;
  const size_t session_id =
      window_manager ? window_manager->GetActiveSessionId() : 0;

  if (ImGui::MenuItem(ICON_MD_WORKSPACES " Dungeon Workbench", nullptr,
                      IsWorkbenchWorkflowEnabled(),
                      rom_ && rom_->is_loaded())) {
    ToggleWorkbenchWorkflowMode(true);
  }

  auto toggle_panel = [&](const char* label, const char* panel_id) {
    const bool open =
        window_manager && window_manager->IsWindowOpen(session_id, panel_id);
    if (ImGui::MenuItem(
            label, nullptr, open,
            window_manager != nullptr && rom_ && rom_->is_loaded())) {
      window_manager->ToggleWindow(session_id, panel_id);
    }
  };
  toggle_panel(ICON_MD_LIST " Room List", kRoomSelectorId);
  toggle_panel(ICON_MD_GRID_VIEW " Room Matrix", kRoomMatrixId);
  toggle_panel(ICON_MD_DOOR_FRONT " Entrances", "dungeon.entrance_properties");
  toggle_panel(ICON_MD_WIDGETS " Object Selector", kObjectSelectorId);
  toggle_panel(ICON_MD_IMAGE " Room Graphics", kRoomGraphicsId);
  toggle_panel(ICON_MD_PALETTE " Palette Editor", kPaletteEditorId);

  ImGui::Separator();
  const bool valid_room = current_room_id_ >= 0 &&
                          current_room_id_ < static_cast<int>(rooms_.size());
  if (ImGui::MenuItem(ICON_MD_OPEN_IN_NEW " Pop Out Current Room", nullptr,
                      false, valid_room)) {
    PopOutRoomPanel(current_room_id_);
  }
  if (ImGui::MenuItem(ICON_MD_FILTER_NONE " Duplicate Room View", nullptr,
                      false, valid_room)) {
    DuplicateRoomView(current_room_id_);
  }

  ImGui::Separator();
  if (exchange_pending_) {
    ImGui::MenuItem(ICON_MD_SAVE " File > Save keeps both rooms together",
                    nullptr, false, false);
  } else if (ImGui::MenuItem(ICON_MD_SAVE " Apply Room", nullptr, false,
                             valid_room && rom_ && rom_->is_loaded())) {
    const auto status = SaveRoom(current_room_id_);
    if (!status.ok()) {
      LOG_ERROR("DungeonEditorV2", "Apply Room failed: %s",
                status.message().data());
      if (dependencies_.toast_manager) {
        dependencies_.toast_manager->Show(
            absl::StrFormat("Apply Room failed: %s", status.message()),
            ToastType::kError);
      }
    }
  }
  if (ImGui::MenuItem(ICON_MD_SAVE_ALT " Apply All Loaded Rooms", nullptr,
                      false, rom_ && rom_->is_loaded())) {
    SaveAllRooms();
  }
}

}  // namespace yaze::editor
