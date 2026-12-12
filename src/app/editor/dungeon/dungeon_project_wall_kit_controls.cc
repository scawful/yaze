#include "app/editor/dungeon/dungeon_project_wall_kit_controls.h"

#include <string>

#include "absl/strings/str_format.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/room.h"

namespace yaze::editor {

void DungeonProjectWallKitController::SetProject(
    const project::YazeProject* project) {
  project_ = project;
  loaded_ = false;
  resolver_.reset();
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
  auto& applied = applied_[room.id()];
  if (applied.generation != generation_ || applied.rom != room.rom()) {
    applied.profile.reset();
    applied.status = absl::OkStatus();
    if (enabled_ && resolver_ && resolver_->HasRoom(room.id()) &&
        room.rom() != nullptr && room.rom()->is_loaded()) {
      auto resolved = resolver_->ResolveForRoom(room.id(), *room.rom());
      if (resolved.ok()) {
        applied.profile = std::move(*resolved);
      } else {
        applied.status = resolved.status();
      }
    }
    applied.generation = generation_;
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
  if (!resolver_->HasRoom(room_id)) {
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

  const std::string profile_name = resolver_->ProfileNameForRoom(room_id);
  const std::string kit_name = resolver_->KitNameForRoom(room_id);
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
