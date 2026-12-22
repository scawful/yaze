#ifndef YAZE_APP_SERVICE_DUNGEON_RENDER_PROJECT_H_
#define YAZE_APP_SERVICE_DUNGEON_RENDER_PROJECT_H_

#include "app/service/render_service.h"
#include "core/features.h"
#include "core/project.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/custom_object_authoring.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"

namespace yaze::app::service {

// Temporarily binds a project's CustomObjectManager state (file maps, folder,
// legacy tile patterns, source slots, and object 0x32 slot verification) for a
// single render and restores the previous singleton state on scope exit.
class ScopedCustomObjectProjectBinding {
 public:
  ScopedCustomObjectProjectBinding() = default;
  ~ScopedCustomObjectProjectBinding() { Restore(); }
  ScopedCustomObjectProjectBinding(const ScopedCustomObjectProjectBinding&) =
      delete;
  ScopedCustomObjectProjectBinding& operator=(
      const ScopedCustomObjectProjectBinding&) = delete;

  absl::Status Bind(const project::YazeProject& project, const Rom* rom,
                    bool ignore_legacy_tile_patterns = false) {
    Restore();
    auto& manager = zelda3::CustomObjectManager::Get();
    saved_state_ = manager.SnapshotState();
    saved_prison_flag_ = core::FeatureFlags::get().kEnableObject32PrisonSlots;
    active_ = true;

    core::FeatureFlags::get().kEnableObject32PrisonSlots =
        project.feature_flags.kEnableObject32PrisonSlots;
    if (!project.custom_object_files.empty()) {
      manager.SetObjectFileMap(project.custom_object_files);
    } else {
      manager.ClearObjectFileMap();
    }
    if (!project.custom_objects_folder.empty()) {
      manager.Initialize(
          project.GetAbsolutePath(project.custom_objects_folder));
    } else {
      manager.Initialize("");
    }
    manager.SetTilePatternsSource(
        (ignore_legacy_tile_patterns || project.dungeon_tile_patterns.empty())
            ? ""
            : project.GetAbsolutePath(project.dungeon_tile_patterns));
    zelda3::SyncCustomObjectSourceSlots(
        manager, project.code_folder.empty()
                     ? std::string{}
                     : project.GetAbsolutePath(project.code_folder));
    if (project.feature_flags.kEnableObject32PrisonSlots) {
      const auto admitted =
          manager.AdmitObject32PrisonSlots(project.custom_object_asset_sha256);
      if (!admitted.ok()) {
        manager.ClearObject32PrisonSlots();
        Restore();
        return admitted;
      }
    } else {
      manager.ClearObject32PrisonSlots();
      if (rom != nullptr && rom->is_loaded()) {
        (void)manager.AdmitCompiledObject32Slots(*rom);
      }
    }
    const auto patterns = manager.GetTilePatterns();
    if (!patterns.ok()) {
      Restore();
      return patterns.status();
    }
    return absl::OkStatus();
  }

  void Restore() {
    if (!active_) {
      return;
    }
    zelda3::CustomObjectManager::Get().RestoreState(saved_state_);
    core::FeatureFlags::get().kEnableObject32PrisonSlots = saved_prison_flag_;
    active_ = false;
  }

 private:
  bool active_ = false;
  bool saved_prison_flag_ = false;
  zelda3::CustomObjectManager::State saved_state_{};
};

inline absl::Status BindDungeonRenderProject(
    Rom& active_rom, const project::YazeProject* project,
    const core::HackManifest* active_manifest, bool allow_wall_fallback,
    RenderRequest& req,
    std::optional<zelda3::ExpandedEntityCatalog>& expanded_catalog,
    std::string& project_wall_profile_name,
    std::string& project_wall_kit_name) {
  const int room_id = req.room_id;
  if ((req.overlay_flags & RenderOverlay::kSpriteArt) != 0) {
    req.sprite_art = {};
    if (project != nullptr) {
      req.sprite_art.project_path = project->filepath;
      req.sprite_art.assets_path =
          project->GetAbsolutePath(project->assets_folder);
      req.sprite_art.code_path = project->GetAbsolutePath(project->code_folder);
    }
    if (active_manifest != nullptr && active_manifest->loaded()) {
      req.sprite_art.hack_name = active_manifest->hack_name();
    }
  }
  {
    std::filesystem::path code_folder;
    if (project != nullptr && !project->code_folder.empty()) {
      code_folder = project->GetAbsolutePath(project->code_folder);
    }
    std::filesystem::path manifest_root;
    if (active_manifest != nullptr &&
        active_manifest->expanded_objects().has_value() &&
        !code_folder.empty()) {
      std::error_code ec;
      if (std::filesystem::exists(
              code_folder / active_manifest->expanded_objects()->catalog_path,
              ec)) {
        manifest_root = code_folder;
      }
    }
    if (!code_folder.empty() || active_manifest != nullptr) {
      auto cat_or =
          zelda3::ExpandedEntityCatalog::LoadFromRomWithProjectFallback(
              active_rom, active_manifest, manifest_root, code_folder);
      if (!cat_or.ok() && !absl::IsNotFound(cat_or.status())) {
        return cat_or.status();
      }
      if (cat_or.ok() &&
          (!cat_or->objects().empty() || !cat_or->doors().empty())) {
        expanded_catalog.emplace(std::move(*cat_or));
        req.expanded_catalog = &*expanded_catalog;
      }
    }
    zelda3::ExpandedObjectBuildSources build_sources;
    build_sources.manifest = active_manifest;
    build_sources.code_folder = code_folder;
    if (project != nullptr) {
      if (!project->symbols_filename.empty()) {
        build_sources.symbols_path =
            project->GetAbsolutePath(project->symbols_filename);
      }
      if (!project->build_target.empty()) {
        build_sources.output_rom_path =
            project->GetAbsolutePath(project->build_target);
      }
      if (!project->asm_entry_point.empty()) {
        build_sources.asm_entry_point =
            project->GetAbsolutePath(project->asm_entry_point);
      }
    }
    req.expanded_object_records =
        zelda3::ProjectBuildDeclaresExpandedObjectTable(build_sources) ||
        (req.expanded_catalog != nullptr &&
         !req.expanded_catalog->objects().empty());
  }
  if (allow_wall_fallback && project && !project->code_folder.empty()) {
    ASSIGN_OR_RETURN(auto compiled_meta,
                     zelda3::LoadWallKitMetadata(active_rom));
    if (!compiled_meta.has_value()) {
      const auto code_folder = project->GetAbsolutePath(project->code_folder);
      ASSIGN_OR_RETURN(auto resolver,
                       zelda3::ProjectWallKitResolver::LoadFromCodeFolder(
                           code_folder, req.abyss_world_preview));
      if (resolver.has_value() && resolver->HasRoom(room_id)) {
        // A profile without a kit supplies only wall words. Keep those in
        // the Abyss, just like compiled WallSel. Decide before resolution:
        // the resolver adds shared base sheets even to words-only profiles.
        if (req.abyss_world_preview &&
            !resolver->KitNameForRoom(room_id).empty()) {
          return absl::OkStatus();
        }
        ASSIGN_OR_RETURN(req.project_wall_profile_fallback,
                         resolver->ResolveForRoom(room_id, active_rom));
        project_wall_profile_name = resolver->ProfileNameForRoom(room_id);
        project_wall_kit_name = resolver->KitNameForRoom(room_id);
      }
    }
  }

  return absl::OkStatus();
}

}  // namespace yaze::app::service
#endif  // YAZE_APP_SERVICE_DUNGEON_RENDER_PROJECT_H_
