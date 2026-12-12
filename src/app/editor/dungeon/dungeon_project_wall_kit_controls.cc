#include "app/editor/dungeon/dungeon_project_wall_kit_controls.h"

#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_abyss_gbc_controls.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor {

void DungeonProjectWallKitController::SetProject(
    const project::YazeProject* project, DungeonAbyssGbcController* worlds) {
  if (project_ != project)
    live_palette_overrides_.clear();
  project_ = project;
  worlds_ = worlds;
  loaded_ = false;
  resolver_.reset();
  abyss_resolver_.reset();
  applied_.clear();
  code_folder_.clear();
  load_status_ = absl::OkStatus();
  ++generation_;
}

bool DungeonProjectWallKitController::available() {
  EnsureLoaded();
  return resolver_.has_value() && !resolver_->empty();
}

void DungeonProjectWallKitController::set_enabled(bool enabled) {
  if (enabled_ != enabled) {
    enabled_ = enabled;
    ++generation_;
  }
}

void DungeonProjectWallKitController::EnsureLoaded() {
  if (!loaded_) {
    Reload();
  }
}

void DungeonProjectWallKitController::Reload() {
  loaded_ = true;
  resolver_.reset();
  abyss_resolver_.reset();
  abyss_status_ = absl::OkStatus();
  applied_.clear();
  code_folder_.clear();
  ++generation_;
  if (project_ == nullptr || project_->code_folder.empty()) {
    load_status_ = absl::NotFoundError("No project code folder");
    return;
  }
  code_folder_ = project_->GetAbsolutePath(project_->code_folder);
  auto loaded =
      zelda3::ProjectWallKitResolver::LoadFromCodeFolder(code_folder_);
  if (!loaded.ok()) {
    load_status_ = loaded.status();
    return;
  }
  load_status_ = absl::OkStatus();
  resolver_ = std::move(*loaded);
}

void DungeonProjectWallKitController::ApplyToRoom(zelda3::Room& room) {
  if (enabled_) {
    EnsureLoaded();
  }
  const bool abyss = worlds_ && worlds_->UsesAbyssWorld(room.id());
  if (worlds_)
    room.SetAbyssWorldPreview(abyss);
  auto& applied = applied_[room.id()];
  if (applied.generation != generation_ || applied.rom != room.rom() ||
      applied.abyss != abyss) {
    applied.profile.reset();
    applied.status = absl::OkStatus();
    if (enabled_ && abyss && resolver_ && !abyss_resolver_ &&
        abyss_status_.ok()) {
      auto loaded = zelda3::ProjectWallKitResolver::LoadFromCodeFolder(
          code_folder_, /*abyss_world=*/true);
      if (loaded.ok())
        abyss_resolver_ = std::move(*loaded);
      else
        abyss_status_ = loaded.status();
    }
    if (abyss)
      applied.status = abyss_status_;
    // As in BindDungeonRenderProject, only wall words carry over. The
    // alternate world's generated sheets and palette supply the art.
    const auto& source = abyss ? abyss_resolver_ : resolver_;
    if (enabled_ && source && source->HasRoom(room.id()) &&
        (!abyss || source->KitNameForRoom(room.id()).empty()) &&
        room.rom() != nullptr && room.rom()->is_loaded()) {
      auto resolved = source->ResolveForRoom(room.id(), *room.rom());
      if (resolved.ok()) {
        applied.profile = std::move(*resolved);
      } else {
        applied.status = resolved.status();
      }
    }
    applied.generation = generation_;
    applied.abyss = abyss;
    applied.rom = room.rom();
  }

  std::optional<zelda3::WallKitRoomProfile> effective;
  if (enabled_) {
    if (applied.profile.has_value()) {
      effective = *applied.profile;
    }
    if (auto ov_it = live_palette_overrides_.find(room.id());
        ov_it != live_palette_overrides_.end() &&
        ov_it->second.size() ==
            zelda3::DungeonWallKitMetadata::kExpandedPaletteWordCount) {
      if (!effective.has_value()) {
        effective.emplace();
        effective->blockset = zelda3::DungeonWallKitMetadata::kNoOverride;
        effective->palette = zelda3::DungeonWallKitMetadata::kNoOverride;
      }
      effective->expanded_palette_words = ov_it->second;
      // Explicit palette edits take precedence over automatic preview colors.
      if (effective->primary_world_override)
        effective->primary_world_override->palette_words.clear();
    }
  }
  room.SetProjectWallProfileFallback(std::move(effective));
}

void DungeonProjectWallKitController::SetLivePaletteOverride(
    int room_id, std::optional<std::vector<uint16_t>> expanded_palette_words) {
  if (!expanded_palette_words.has_value()) {
    live_palette_overrides_.erase(room_id);
    return;
  }
  live_palette_overrides_[room_id] = std::move(*expanded_palette_words);
}

void DungeonProjectWallKitController::ClearAllLivePaletteOverrides() {
  live_palette_overrides_.clear();
}

void DungeonProjectWallKitController::DrawRoomControls(zelda3::Room& room) {
  EnsureLoaded();
  if (!resolver_.has_value()) {
    if (!load_status_.ok() && !absl::IsNotFound(load_status_)) {
      ImGui::TextColored(gui::GetWarningColor(), "Project wall kits: %s",
                         std::string(load_status_.message()).c_str());
    }
    return;
  }
  const int room_id = room.id();
  const bool abyss = worlds_ && worlds_->UsesAbyssWorld(room_id);
  if (!resolver_->HasRoom(room_id) &&
      !(abyss && abyss_resolver_ && abyss_resolver_->HasRoom(room_id))) {
    return;
  }

  if (!ImGui::CollapsingHeader(ICON_MD_WALLPAPER
                               " Project Wall Kits##ProjectWallKits")) {
    return;
  }

  bool enabled = enabled_;
  if (ImGui::Checkbox("Apply on base ROM##ProjectWallKitToggle", &enabled)) {
    set_enabled(enabled);
    ApplyToRoom(room);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Render this room using wall_profiles.json and kits/*.kit.json when "
        "the loaded ROM has no compiled WKPM metadata. Compiled ROMs always "
        "use their compiled metadata.");
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Reload##ProjectWallKitReload")) {
    Reload();
    ApplyToRoom(room);
  }

  const auto& source = abyss ? abyss_resolver_ : resolver_;
  if (abyss && !abyss_status_.ok()) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       std::string(abyss_status_.message()).c_str());
    return;
  }
  if (!source || !source->HasRoom(room_id) ||
      (abyss && !source->KitNameForRoom(room_id).empty())) {
    ImGui::TextDisabled("No project wall profile for this view");
    return;
  }
  const std::string profile_name = source->ProfileNameForRoom(room_id);
  const std::string kit_name = source->KitNameForRoom(room_id);
  std::string label =
      kit_name.empty() ? profile_name
                       : absl::StrFormat("%s (kit %s)", profile_name, kit_name);

  bool compiled = false;
  if (room.rom() != nullptr && room.rom()->is_loaded()) {
    auto meta = zelda3::LoadWallKitMetadata(*room.rom());
    compiled = meta.ok() && meta->has_value();
  }
  ImGui::Text("Profile: %s [%s]", label.c_str(),
              compiled ? "Compiled ROM" : "Project source");

  if (auto it = applied_.find(room_id);
      it != applied_.end() && !it->second.status.ok()) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       std::string(it->second.status.message()).c_str());
  }
}

}  // namespace yaze::editor
