#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/graphics/resolved_graphics_context_view.h"

#include <filesystem>
#include <string>
#include <utility>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/interaction/interaction_mode.h"
#include "app/editor/editor_context_snapshot.h"
#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/menu/status_bar.h"
#include "core/project.h"
#include "zelda3/dungeon/dungeon_wall_kit_gallery.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor {

absl::StatusOr<zelda3::RoomsetUsageReport>
DungeonEditorV2::GetRoomGraphicsUsage(int roomset) const {
  if (rom_ == nullptr || !rom_->is_loaded() || game_data_ == nullptr) {
    return absl::FailedPreconditionError(
        "Load a ROM to inspect shared graphics.");
  }
  auto room_headers = zelda3::CollectRoomGfx(*rom_);
  // A materialized Room may still have default header values. Only loaded
  // rooms can replace the ROM census with unsaved editor selections.
  rooms_.ForEachLoaded([&](int id, const zelda3::Room& room) {
    room_headers[id] = {room.blockset(), room.spriteset()};
  });
  return zelda3::DescribeRoomsetUsage(*rom_, *game_data_, roomset, room_headers,
                                      room_graphics_overworld_provider_
                                          ? room_graphics_overworld_provider_()
                                          : nullptr);
}

const zelda3::GraphicsKitIndex* DungeonEditorV2::GetGraphicsKitIndex() {
  if (graphics_kit_index_.has_value()) {
    return &(*graphics_kit_index_);
  }
  cached_kit_style_manifest_.reset();
  cached_kit_wkpm_.reset();
  if (dependencies_.project && !dependencies_.project->code_folder.empty()) {
    const auto code_root =
        std::filesystem::path(dependencies_.project->GetAbsolutePath(
            dependencies_.project->code_folder));
    for (const auto& candidate :
         zelda3::DungeonStyleManifest::DiscoverForProject(code_root)) {
      auto loaded = zelda3::DungeonStyleManifest::LoadFromFile(candidate);
      if (loaded.ok() && loaded->loaded() &&
          loaded->kind() ==
              zelda3::DungeonStyleManifest::Kind::kWallProfileGroups) {
        cached_kit_style_manifest_ = std::move(*loaded);
        break;
      }
    }
  }
  if (rom_ != nullptr && rom_->is_loaded()) {
    auto meta = zelda3::LoadWallKitMetadata(*rom_);
    if (meta.ok() && meta->has_value()) {
      cached_kit_wkpm_ = std::move(**meta);
    }
  }
  zelda3::GraphicsKitIndex::Sources sources;
  if (const auto& resolver = project_wall_kits_.resolver();
      resolver.has_value()) {
    sources.wall_kits = &(*resolver);
  }
  if (cached_kit_wkpm_.has_value()) {
    sources.wkpm = &(*cached_kit_wkpm_);
  }
  if (const auto& cfg = abyss_gbc_.config(); cfg.has_value()) {
    sources.alternate_styles = &(*cfg);
  }
  if (const auto& cov = abyss_gbc_.coverage(); cov.has_value()) {
    sources.alternate_coverage = &(*cov);
  }
  if (cached_kit_style_manifest_.has_value()) {
    sources.style_manifest = &(*cached_kit_style_manifest_);
  }
  sources.rom = rom_;
  sources.game_data = game_data_;
  graphics_kit_index_ = zelda3::GraphicsKitIndex::Build(sources);
  return &(*graphics_kit_index_);
}

std::vector<std::string> DungeonEditorV2::ListGraphicsKits() {
  std::vector<std::string> ids;
  if (const auto* index = GetGraphicsKitIndex()) {
    ids.reserve(index->ListKits().size());
    for (const auto& kit : index->ListKits()) {
      ids.push_back(kit.id);
    }
  }
  return ids;
}

absl::Status DungeonEditorV2::ApplyGraphicsKitPreview(int room_id,
                                                      std::string_view kit_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    return absl::OutOfRangeError("Invalid dungeon room ID");
  }
  auto& room = rooms_[room_id];
  if (kit_id.empty()) {
    ClearGraphicsKitPreview(room_id);
    return absl::OkStatus();
  }
  const auto* index = GetGraphicsKitIndex();
  const zelda3::GraphicsKitRecord* rec =
      index ? index->FindKit(kit_id) : nullptr;
  if (rec &&
      rec->source_kind == zelda3::GraphicsKitSourceKind::kAlternateStyle) {
    zelda3::ClearWallKitPreviewFromRoom(
        room, static_cast<uint8_t>(zelda3::Room::WallKitPreviewMode::kAuto), 0,
        std::nullopt, /*render=*/false);
    return abyss_gbc_.ApplyNamedStylePreview(room, rec->display_name);
  }
  if (const auto& resolver = project_wall_kits_.resolver();
      resolver.has_value() && rom_ != nullptr && rom_->is_loaded()) {
    absl::StatusOr<std::optional<zelda3::WallKitRoomProfile>> resolved =
        std::optional<zelda3::WallKitRoomProfile>(std::nullopt);
    if (resolver->HasKit(kit_id)) {
      resolved = resolver->ResolveForKit(kit_id, *rom_);
    } else if (rec && !rec->profile_name.empty() &&
               resolver->HasProfile(rec->profile_name)) {
      resolved = resolver->ResolveForProfile(rec->profile_name, *rom_);
    }
    if (!resolved.ok()) {
      return resolved.status();
    }
    if (resolved->has_value()) {
      room.SetAbyssStylePreview(nullptr);
      const auto res = zelda3::ApplyWallKitPreviewToRoom(
          room, zelda3::WallKitRoomPreviewRequest{
                    .profile = &(*resolved),
                    .render = true,
                });
      return res.graphics_status;
    }
  }
  if (rec && rec->compiled_profile_id.has_value()) {
    room.SetAbyssStylePreview(nullptr);
    room.SetGraphicsSheetOverrides({});
    room.SetBackgroundPaletteOverrides({});
    room.SetWallKitPreviewMode(zelda3::Room::WallKitPreviewMode::kForcedProfile,
                               *rec->compiled_profile_id);
    room.LoadRoomGraphics();
    room.RenderRoomGraphics();
    return room.compiled_wall_profile_status();
  }
  return absl::NotFoundError(
      absl::StrFormat("Graphics kit '%s' cannot be previewed", kit_id));
}

void DungeonEditorV2::ClearGraphicsKitPreview(int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size())) {
    return;
  }
  auto& room = rooms_[room_id];
  room.SetAbyssStylePreview(nullptr);
  zelda3::ClearWallKitPreviewFromRoom(
      room, static_cast<uint8_t>(zelda3::Room::WallKitPreviewMode::kAuto), 0,
      std::nullopt, /*render=*/true);
}

void DungeonEditorV2::OpenSheetInGraphicsEditor(int sheet_id,
                                                bool open_browser) {
  if (sheet_id < 0 || sheet_id >= static_cast<int>(zelda3::kNumGfxSheets)) {
    return;
  }
  auto* editor_manager = static_cast<EditorManager*>(dependencies_.custom_data);
  if (!editor_manager) {
    return;
  }
  auto* editor_set = editor_manager->GetCurrentEditorSet();
  if (!editor_set || !editor_set->GetGraphicsEditor()) {
    return;
  }
  if (!editor_manager->EnsureEditorAssetsLoaded(EditorType::kGraphics).ok()) {
    return;
  }
  editor_set->GetGraphicsEditor()->SelectSheet(static_cast<uint16_t>(sheet_id));
  editor_manager->SwitchToEditor(EditorType::kGraphics, true);
  if (dependencies_.window_manager) {
    dependencies_.window_manager->OpenWindow(
        dependencies_.session_id,
        open_browser ? "graphics.sheet_browser_v2" : "graphics.pixel_editor");
  }
}

DungeonCanvasViewer* DungeonEditorV2::ActiveRoomViewer() {
  if (IsWorkbenchWorkflowEnabled()) {
    return workbench_viewer_.get();
  }
  const int room_id =
      (focused_standalone_room_.has_value() && *focused_standalone_room_ >= 0)
          ? *focused_standalone_room_
          : current_room_id();
  if (room_id >= 0) {
    if (auto* viewer = room_viewers_.Get(room_id)) {
      return viewer->get();
    }
  }
  return nullptr;
}

void DungeonEditorV2::ZoomIn() {
  if (auto* viewer = ActiveRoomViewer()) {
    viewer->ZoomInRoom();
  }
}

void DungeonEditorV2::ZoomOut() {
  if (auto* viewer = ActiveRoomViewer()) {
    viewer->ZoomOutRoom();
  }
}

void DungeonEditorV2::ResetZoom() {
  if (auto* viewer = ActiveRoomViewer()) {
    viewer->ResetRoomZoomTo100();
  }
}

void DungeonEditorV2::ZoomToFit() {
  if (auto* viewer = ActiveRoomViewer()) {
    viewer->FitRoomToViewport();
  }
}

void DungeonEditorV2::ContributeStatus(StatusBar* status_bar) {
  if (!status_bar)
    return;
  const int room_id = current_room_id();

  if (room_id >= 0) {
    StatusBarSegmentOptions room_opts;
    room_opts.tooltip =
        absl::StrFormat("Click to refocus this room\n%d of %d rooms loaded",
                        LoadedRoomCount(), TotalRoomCount());
    room_opts.on_click = [this, room_id]() {
      if (dependencies_.global_context) {
        dependencies_.global_context->GetEventBus().Publish(
            JumpToRoomRequestEvent::Create(room_id, dependencies_.session_id));
      }
    };
    status_bar->SetCustomSegment("Room", absl::StrFormat("0x%03X", room_id),
                                 std::move(room_opts));
  }

  if (room_id >= 0 && CurrentRoomHasPendingChanges()) {
    StatusBarSegmentOptions current_room_opts;
    current_room_opts.tooltip =
        "This room has pending editor changes that are not yet applied to the "
        "ROM buffer.";
    status_bar->SetCustomSegment("RoomState", "Pending",
                                 std::move(current_room_opts));
  }

  DungeonCanvasViewer* current_viewer = ActiveRoomViewer();
  if (current_viewer != nullptr) {
    const float scale = current_viewer->canvas().global_scale();
    const int zoom_pct = static_cast<int>(std::lround(scale * 100.0f));
    const bool auto_fit = current_viewer->is_room_viewport_auto_fit();
    StatusBarSegmentOptions zoom_opts;
    if (auto_fit) {
      zoom_opts.label_override = absl::StrFormat("Fit (%d%%)", zoom_pct);
      zoom_opts.tooltip = absl::StrFormat(
          "Room zoom: Auto-Fit (%d%%). Click or press 0 for 100%% (1:1); "
          "= / - / Cmd+Scroll to zoom.",
          zoom_pct);
      zoom_opts.on_click = [this]() {
        ResetZoom();
      };
    } else {
      zoom_opts.tooltip = absl::StrFormat(
          "Room zoom: %d%% (manual). Click or press Shift+0 to Fit room; "
          "0 for 100%%; = / - / Cmd+Scroll to zoom.",
          zoom_pct);
      zoom_opts.on_click = [this]() {
        ZoomToFit();
      };
    }
    status_bar->SetZoom(scale, std::move(zoom_opts));
  }

  StatusBarSegmentOptions mode_opts;
  mode_opts.tooltip = "Click to toggle Workbench / Standalone workflow";
  mode_opts.on_click = [this]() {
    ToggleWorkbenchWorkflowMode(true);
  };
  status_bar->SetEditorMode(IsWorkbenchWorkflowEnabled()
                                ? workflow_mode_names::kWorkbench
                                : workflow_mode_names::kStandalone,
                            std::move(mode_opts));
}

// Builds the shared editor-context snapshot for the current dungeon room:
// identity (owner id, title, workflow mode), room metadata and object counts,
// diagnostics, and the capabilities/actions the right sidebar can offer.
// Graphics fields include the loader's default entrance when census ownership
// cannot resolve an entrance. Rooms that
// are not materialized yet only get a "room_not_loaded" diagnostic.
EditorContextSnapshot DungeonEditorV2::BuildContextSnapshot() const {
  // Identity: stable owner id, room label title, workflow mode subtitle.
  EditorContextSnapshot snapshot;
  snapshot.category = "Dungeon";
  snapshot.semantic_owner =
      absl::StrFormat("dungeon.room.%03X", current_room_id_);
  snapshot.title =
      absl::StrFormat("Room 0x%03X · %s", current_room_id_,
                      dungeon_project_labels::GetRoomLabel(
                          dependencies_.project, current_room_id_));
  snapshot.subtitle = IsWorkbenchWorkflowEnabled()
                          ? workflow_mode_names::kWorkbench
                          : workflow_mode_names::kStandalone;

  const zelda3::Room* room = IsValidRoomId(current_room_id_)
                                 ? rooms_.GetIfMaterialized(current_room_id_)
                                 : nullptr;
  if (room == nullptr) {
    snapshot.diagnostics.push_back({
        .id = "room_not_loaded",
        .severity = EditorContextDiagnosticSeverity::kInfo,
        .message = "Room data has not been materialized yet.",
    });
  } else {
    // The room header selects secondary sheets, not necessarily the main set.
    const DungeonRenderContext render_context =
        ResolveDungeonRenderContextForRoom(current_room_id_);
    const auto& fallback = render_context.default_entrance;
    snapshot.metadata = {
        {.id = "graphics_entrance",
         .label = "Graphics entrance",
         .value =
             render_context.uses_entrance()
                 ? DungeonEntrancePreviewLabel(render_context.entrance_slot)
             : fallback.entrance_id >= 0
                 ? DungeonEntrancePreviewLabel(fallback.entrance_id +
                                               zelda3::kNumDungeonSpawnPoints) +
                       " (default)"
                 : "None"},
        {.id = "graphics_source",
         .label = "Graphics source",
         .value = DungeonRenderContextSourceName(render_context)},
        {.id = "dungeon_owner",
         .label = "Dungeon owner",
         .value = render_context.owner_name.empty()
                      ? "Unresolved"
                      : render_context.owner_name},
        {.id = "blockset",
         .label = "Blockset",
         .value = absl::StrFormat("main 0x%02X / room 0x%02X",
                                  render_context.effective_blockset(),
                                  room->blockset())},
        {.id = "spriteset",
         .label = "Spriteset",
         .value = absl::StrFormat("0x%02X", room->spriteset())},
        {.id = "palette",
         .label = "Palette",
         .value = absl::StrFormat("0x%02X", room->palette())},
    };
    zelda3::GraphicsContextIdentity identity;
    if (dependencies_.project != nullptr) {
      identity.project_name = dependencies_.project->name;
    }
    AppendResolvedGraphicsContext(
        snapshot, zelda3::DescribeDungeonGraphicsContext(*room, identity));
    snapshot.counts = {
        {.id = "objects",
         .label = "Objects",
         .value = std::to_string(room->GetTileObjectCount())},
        {.id = "sprites",
         .label = "Sprites",
         .value = std::to_string(room->GetSprites().size())},
        {.id = "doors",
         .label = "Doors",
         .value = std::to_string(room->GetDoors().size())},
        {.id = "stairs",
         .label = "Stairs",
         .value = std::to_string(room->GetStairs().size())},
        {.id = "chests",
         .label = "Chests",
         .value = std::to_string(room->GetChests().size())},
        {.id = "pot_items",
         .label = "Pot items",
         .value = std::to_string(room->GetPotItems().size())},
    };
    // A default entrance is a preview inference, not proof of a gameplay route.
    snapshot.has_pending_changes = room->HasUnsavedChanges();
    snapshot.pending_label =
        snapshot.has_pending_changes ? "Room has unapplied changes" : "";
    if (render_context.source == DungeonRenderContextSource::kAmbiguous) {
      snapshot.diagnostics.push_back({
          .id = "ambiguous_dungeon_graphics_owner",
          .severity = EditorContextDiagnosticSeverity::kWarning,
          .message = absl::StrFormat(
              "Owner entrances disagree on main GFX. Preview: %s (0x%02X). "
              "Select the entrance used in game to verify the walls.",
              DungeonRenderContextSourceName(render_context),
              render_context.effective_blockset()),
          .action_id = "open_entrance",
      });
    } else if (!dungeon_render_context_census_error_.empty()) {
      snapshot.diagnostics.push_back({
          .id = "dungeon_owner_unavailable",
          .severity = EditorContextDiagnosticSeverity::kInfo,
          .message = absl::StrFormat("Dungeon ownership is unavailable: %s",
                                     dungeon_render_context_census_error_),
      });
    }
    // Entrance camera: unsafe geometry is an error; a safe camera that differs
    // from the derived values is a warning (repair stays an explicit action).
    // The camera belongs to the resolved graphics entrance, the same slot the
    // viewer overlay uses. current_entrance_id_ is not cleared when automatic
    // mode lands on a room without an entrance, so it can still name the
    // previous room's entrance here.
    if (const auto camera =
            GetEntranceCameraState(render_context.entrance_slot);
        camera.has_value()) {
      const auto validation = ValidateDungeonEntranceCamera(*camera);
      snapshot.metadata.push_back({
          .id = "entrance_camera",
          .label = "Entrance camera",
          .value = !validation.geometry_valid() ? "Unsafe geometry"
                   : validation.matches_derived()
                       ? "Matches player position"
                       : absl::StrFormat("%zu derived difference(s)",
                                         validation.differences.size()),
      });
      if (!validation.geometry_valid()) {
        snapshot.diagnostics.push_back({
            .id = "entrance_camera_invalid",
            .severity = EditorContextDiagnosticSeverity::kError,
            .message = validation.errors.front(),
            .action_id = "open_entrance",
        });
      } else if (!validation.matches_derived()) {
        snapshot.diagnostics.push_back({
            .id = "entrance_camera_custom",
            .severity = EditorContextDiagnosticSeverity::kWarning,
            .message =
                "Entrance camera is safe but differs from derived values.",
            .action_id = "open_entrance",
        });
      }
    }
  }

  // Capabilities and sidebar actions; minecart tracks only when the project's
  // hack manifest declares a track layout.
  snapshot.capabilities = {
      "dungeon.room_matrix",
      "dungeon.entrances",
      "dungeon.room_graphics",
  };
  if (dependencies_.project != nullptr &&
      dependencies_.project->hack_manifest.loaded() &&
      dependencies_.project->hack_manifest.minecart_track_layout()
          .source.has_value()) {
    snapshot.capabilities.push_back("minecart_tracks");
  }
  snapshot.actions = {
      {.id = "open_matrix",
       .label = "Room Matrix",
       .target = "dungeon.room_matrix"},
      {.id = "open_entrance",
       .label = "Entrances",
       .target = "dungeon.entrance_properties"},
      {.id = "open_graphics",
       .label = "Room Graphics",
       .target = "dungeon.room_graphics"},
  };
  if (snapshot.HasCapability("minecart_tracks")) {
    snapshot.actions.push_back({
        .id = "open_minecart",
        .label = "Minecart Tracks",
        .target = kMinecartTrackEditorId,
    });
  }
  return snapshot;
}

DungeonCanvasViewer* DungeonEditorV2::ActiveRoomViewer() {
  if (IsWorkbenchWorkflowEnabled()) {
    return workbench_viewer_.get();
  }
  const int room_id =
      (focused_standalone_room_.has_value() && *focused_standalone_room_ >= 0)
          ? *focused_standalone_room_
          : current_room_id();
  if (room_id >= 0) {
    if (auto* viewer = room_viewers_.Get(room_id)) {
      return viewer->get();
    }
  }
  return nullptr;
}

}  // namespace yaze::editor
