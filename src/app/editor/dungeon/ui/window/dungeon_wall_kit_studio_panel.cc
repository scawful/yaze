#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/types/snes_color.h"
#include "app/gui/core/color.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

void CopyToBuffer(const std::string& src, char* dst, size_t dst_size) {
  if (dst_size == 0) {
    return;
  }
  const size_t n = std::min(src.size(), dst_size - 1);
  std::memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

bool IsSafeKitId(const std::string& id) {
  if (id.size() < 2 || id.size() > 48) {
    return false;
  }
  if (id.front() < 'a' || id.front() > 'z') {
    return false;
  }
  return std::all_of(id.begin(), id.end(), [](unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
  });
}

std::string ShellQuoteSingle(const std::string& text) {
  std::string out = "'";
  for (char c : text) {
    if (c == '\'') {
      out += "'\\''";
    } else if (c != '\0' && c != '\n' && c != '\r') {
      out.push_back(c);
    }
  }
  out.push_back('\'');
  return out;
}

// Resolves a 16-color ImU32 palette for SNES dungeon palette row `pal_row`
// (2..7) from the room's active dungeon main palette.
std::array<ImU32, 16> BuildRoomPaletteColors(const zelda3::Room& room,
                                             int pal_row) {
  std::array<ImU32, 16> out{};
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  out[0] = ImGui::GetColorU32(ImGuiCol_FrameBg);
  const ImU32 fallback =
      ImGui::GetColorU32(static_cast<ImVec4>(theme.text_secondary));
  for (int i = 1; i < 16; ++i) {
    out[static_cast<size_t>(i)] = fallback;
  }
  const auto* gd = room.game_data();
  if (gd == nullptr || gd->palette_groups.dungeon_main.empty()) {
    return out;
  }
  const int pal_id =
      std::clamp(room.ResolveDungeonPaletteId(), 0,
                 static_cast<int>(gd->palette_groups.dungeon_main.size()) - 1);
  const auto& full_pal = gd->palette_groups.dungeon_main.palette_ref(pal_id);
  const int row_idx = std::clamp(pal_row - 2, 0, 5);
  const size_t base = static_cast<size_t>(row_idx) * 15;
  for (int i = 1; i < 16; ++i) {
    const size_t src = base + static_cast<size_t>(i - 1);
    if (src < full_pal.size()) {
      out[static_cast<size_t>(i)] =
          ImGui::GetColorU32(gui::ConvertSnesColorToImVec4(full_pal[src]));
    }
  }
  return out;
}

// Draws one 8x8 tile from `room.get_gfx_buffer()` into `draw_list` at `pos`
// scaled to `tile_px x tile_px` with exact SNES H/V flip and palette row.
void DrawRoomTile8(ImDrawList* draw_list, const zelda3::Room& room,
                   uint16_t word, ImVec2 pos, float tile_px) {
  const uint16_t char_id = word & 0x03FF;
  const int pal_row = (word >> 10) & 0x07;
  const bool hflip = (word & 0x4000) != 0;
  const bool vflip = (word & 0x8000) != 0;
  const auto colors = BuildRoomPaletteColors(room, pal_row);

  const auto& gfx = room.get_gfx_buffer();
  const int block = char_id / 64;
  const int local = char_id % 64;
  const int tr = local / 16;
  const int tc = local % 16;
  const size_t block_base = static_cast<size_t>(block) * 4096;

  draw_list->AddRectFilled(pos, ImVec2(pos.x + tile_px, pos.y + tile_px),
                           colors[0]);
  if (block < 0 || block >= 16 || block_base + 4096 > gfx.size()) {
    return;
  }

  const float px_w = tile_px / 8.0f;
  for (int py = 0; py < 8; ++py) {
    const int sy = vflip ? (7 - py) : py;
    const size_t row_off = block_base + static_cast<size_t>(tr * 8 + sy) * 128 +
                           static_cast<size_t>(tc * 8);
    for (int px = 0; px < 8; ++px) {
      const int sx = hflip ? (7 - px) : px;
      const uint8_t idx = gfx[row_off + static_cast<size_t>(sx)] & 0x0F;
      if (idx == 0) {
        continue;
      }
      const ImVec2 p0(pos.x + px * px_w, pos.y + py * px_w);
      const ImVec2 p1(pos.x + (px + 1) * px_w, pos.y + (py + 1) * px_w);
      draw_list->AddRectFilled(p0, p1, colors[idx]);
    }
  }
}

}  // namespace

DungeonWallKitStudioPanel::DungeonWallKitStudioPanel()
    : kit_thumb_cache_(std::make_unique<CustomGfxPreviewCache>()) {}

DungeonWallKitStudioPanel::~DungeonWallKitStudioPanel() = default;

void DungeonWallKitStudioPanel::OnClose() {
  if (rooms_ != nullptr) {
    if (try_on_asset_.has_value()) {
      if (auto* room = rooms_->GetIfMaterialized(try_on_room_id_)) {
        StopKitTryOn(*room);
      }
    }
    if (!live_pattern_word_overrides_.empty() && live_pattern_room_id_ >= 0) {
      if (auto* room = rooms_->GetIfMaterialized(live_pattern_room_id_)) {
        ClearLiveTilePatternOverrides(*room);
      }
    }
  }
  try_on_asset_.reset();
  try_on_room_id_ = -1;
  live_pattern_room_id_ = -1;
}

void DungeonWallKitStudioPanel::SyncProjectManifests(bool force) {
  std::string code_folder;
  if (project_ != nullptr && project_->project_opened()) {
    code_folder = project_->GetAbsolutePath(project_->code_folder);
  }
  if (!force && manifest_scanned_ && bound_code_folder_ == code_folder) {
    return;
  }
  manifest_scanned_ = true;
  bound_code_folder_ = code_folder;
  ClearKitGallery();
  discovered_manifests_.clear();
  selected_manifest_index_ = -1;
  discovered_words_files_.clear();
  selected_words_index_ = -1;
  custom_gfx_manifest_.reset();
  dungeon_kit_asset_indices_.clear();

  if (!code_folder.empty()) {
    const std::filesystem::path root(code_folder);
    discovered_manifests_ =
        zelda3::DungeonStyleManifest::DiscoverForProject(root);
    if (!discovered_manifests_.empty()) {
      selected_manifest_index_ = 0;
      LoadManifestPath(discovered_manifests_.front());
    }

    discovered_words_files_ =
        zelda3::DungeonWallWordsFile::DiscoverForProject(root);
    if (!discovered_words_files_.empty()) {
      selected_words_index_ = 0;
      LoadWordsFilePath(discovered_words_files_.front());
    }

    if (project_ != nullptr) {
      auto gfx_mf = core::CustomGfxManifest::Load(*project_);
      if (gfx_mf.ok()) {
        custom_gfx_manifest_ = std::move(*gfx_mf);
        for (size_t i = 0; i < custom_gfx_manifest_->assets.size(); ++i) {
          if (custom_gfx_manifest_->assets[i].category == "dungeon_kits") {
            dungeon_kit_asset_indices_.push_back(i);
          }
        }
      }
      if (!project_->dungeon_tile_patterns.empty()) {
        CopyToBuffer(project_->GetAbsolutePath(project_->dungeon_tile_patterns),
                     staged_asm_path_buf_.data(), staged_asm_path_buf_.size());
      } else {
        CopyToBuffer((root / "Dungeons" / "staged_tile_patterns.asm").string(),
                     staged_asm_path_buf_.data(), staged_asm_path_buf_.size());
      }
    }
  } else if (project_ != nullptr && !project_->dungeon_tile_patterns.empty()) {
    CopyToBuffer(project_->GetAbsolutePath(project_->dungeon_tile_patterns),
                 staged_asm_path_buf_.data(), staged_asm_path_buf_.size());
  }
}

void DungeonWallKitStudioPanel::LoadManifestPath(
    const std::filesystem::path& path) {
  CopyToBuffer(path.string(), manifest_path_buf_.data(),
               manifest_path_buf_.size());
  auto loaded = zelda3::DungeonStyleManifest::LoadFromFile(path);
  if (!loaded.ok()) {
    manifest_status_ = std::string(loaded.status().message());
    manifest_status_is_error_ = true;
    return;
  }
  manifest_ = std::move(*loaded);
  manifest_status_ =
      absl::StrFormat("Loaded %zu entries from %s", manifest_.entries().size(),
                      path.filename().string());
  manifest_status_is_error_ = false;
}

void DungeonWallKitStudioPanel::LoadWordsFilePath(
    const std::filesystem::path& path) {
  CopyToBuffer(path.string(), words_path_buf_.data(), words_path_buf_.size());
  auto loaded = zelda3::DungeonWallWordsFile::LoadFromFile(path);
  if (!loaded.ok()) {
    pattern_status_ = std::string(loaded.status().message());
    pattern_status_is_error_ = true;
    return;
  }
  words_file_ = std::move(*loaded);
  if (!words_file_.classes().empty() &&
      words_file_.FindClass(selected_class_id_) == nullptr) {
    selected_class_id_ = words_file_.classes().begin()->first;
  }
  selected_word_index_ = 0;
  pattern_status_ =
      absl::StrFormat("Loaded %zu wall classes from %s",
                      words_file_.classes().size(), path.filename().string());
  pattern_status_is_error_ = false;
}

void DungeonWallKitStudioPanel::PollBackgroundTask() {
  if (!cli_task_active_) {
    return;
  }
  const auto snap = cli_task_.GetSnapshot();
  if (snap.finished) {
    cli_task_active_ = false;
    const bool ok = snap.status.ok() && snap.exit_code == 0;
    const std::string detail = !snap.output_tail.empty()
                                   ? snap.output_tail
                                   : std::string(snap.status.message());
    const std::string msg =
        ok ? absl::StrFormat("%s succeeded.", cli_task_label_.c_str())
           : absl::StrFormat("%s failed (rc=%d): %s", cli_task_label_.c_str(),
                             snap.exit_code, detail.c_str());
    stage_status_ = msg;
    stage_status_is_error_ = !ok;
    pattern_status_ = msg;
    pattern_status_is_error_ = !ok;
    const bool should_reload = ok && cli_task_reload_after_;
    cli_task_reload_after_ = false;
    InvalidateWallKitMetadataCache();
    if (should_reload) {
      SyncProjectManifests(/*force=*/true);
    }
  }
}

absl::Status DungeonWallKitStudioPanel::WaitForBackgroundTask() {
  const absl::Status wait_st = cli_task_.Wait();
  PollBackgroundTask();
  const auto snap = cli_task_.GetSnapshot();
  if (snap.finished && (!snap.status.ok() || snap.exit_code != 0)) {
    return snap.status.ok()
               ? absl::InternalError(pattern_status_.empty() ? stage_status_
                                                             : pattern_status_)
               : snap.status;
  }
  return wait_st;
}

absl::Status DungeonWallKitStudioPanel::SaveWordsFile() {
  if (!words_file_.loaded()) {
    const auto err =
        absl::FailedPreconditionError("Load a .words.json file before saving");
    pattern_status_ = std::string(err.message());
    pattern_status_is_error_ = true;
    return err;
  }
  const std::string path_str(words_path_buf_.data());
  if (path_str.empty()) {
    const auto err = absl::FailedPreconditionError(
        "Specify a .words.json path before saving");
    pattern_status_ = std::string(err.message());
    pattern_status_is_error_ = true;
    return err;
  }
  const absl::Status st =
      words_file_.SaveToFile(std::filesystem::path(path_str));
  if (!st.ok()) {
    pattern_status_ = std::string(st.message());
    pattern_status_is_error_ = true;
    return st;
  }
  words_file_.ClearDirty();
  pattern_status_ = "Saved .words.json cleanly.";
  pattern_status_is_error_ = false;
  return absl::OkStatus();
}

absl::Status DungeonWallKitStudioPanel::RebuildProfiles() {
  InvalidateWallKitMetadataCache();
  SyncProjectManifests();
  if (cli_task_active_) {
    return absl::FailedPreconditionError(
        "Another background script task is already running");
  }
  if (bound_code_folder_.empty()) {
    const auto err = absl::FailedPreconditionError(
        "Bind a project code_folder before rebuilding profiles");
    pattern_status_ = std::string(err.message());
    pattern_status_is_error_ = true;
    return err;
  }
  const std::filesystem::path gen_script =
      std::filesystem::path(bound_code_folder_) / "Scripts" / "Generate" /
      "gen_wall_profiles.py";
  std::error_code ec;
  if (!std::filesystem::is_regular_file(gen_script, ec) || ec) {
    const auto err = absl::NotFoundError(
        "Requires Scripts/Generate/gen_wall_profiles.py inside project "
        "code_folder");
    pattern_status_ = std::string(err.message());
    pattern_status_is_error_ = true;
    return err;
  }

  if (words_file_.dirty()) {
    const absl::Status save_st = SaveWordsFile();
    if (!save_st.ok()) {
      pattern_status_ = absl::StrFormat(
          "Cannot rebuild profiles: failed to save .words.json (%s)",
          save_st.message());
      pattern_status_is_error_ = true;
      return save_st;
    }
  }

  const absl::Status start_st =
      cli_task_.Start("python3 Scripts/Generate/gen_wall_profiles.py build",
                      bound_code_folder_);
  if (start_st.ok()) {
    cli_task_active_ = true;
    cli_task_reload_after_ = false;
    cli_task_label_ = "Wall profile rebuild";
    pattern_status_ = "Running gen_wall_profiles.py build...";
    pattern_status_is_error_ = false;
  } else {
    pattern_status_ = std::string(start_st.message());
    pattern_status_is_error_ = true;
  }
  return start_st;
}

absl::StatusOr<std::optional<zelda3::DungeonStyleManifest::RoomAssignment>>
DungeonWallKitStudioPanel::FindWallProfileRoomOwner(int room_id) const {
  const int room_count =
      rooms_ ? static_cast<int>(rooms_->size()) : zelda3::kMaxNumberOfRooms;
  if (room_id < 0 || room_id >= room_count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Room ID $%03X is out of range", room_id));
  }
  if (manifest_.loaded() &&
      manifest_.kind() ==
          zelda3::DungeonStyleManifest::Kind::kWallProfileGroups) {
    if (auto assigned = manifest_.FindRoomAssignment(room_id);
        assigned.has_value()) {
      return assigned;
    }
  }

  std::vector<std::filesystem::path> candidates = discovered_manifests_;
  if (!bound_code_folder_.empty()) {
    const std::filesystem::path root(bound_code_folder_);
    auto discovered = zelda3::DungeonStyleManifest::DiscoverForProject(root);
    candidates.insert(candidates.end(), discovered.begin(), discovered.end());
    candidates.push_back(root / "Dungeons" / "Data" / "wall_profiles" /
                         "wall_profiles.json");
  }

  std::set<std::filesystem::path> seen;
  for (const auto& candidate : candidates) {
    if (candidate.empty()) {
      continue;
    }
    std::error_code ec;
    const auto normalized = std::filesystem::weakly_canonical(candidate, ec);
    const std::filesystem::path& key = ec ? candidate : normalized;
    if (!seen.insert(key).second) {
      continue;
    }
    ec.clear();
    if (!std::filesystem::is_regular_file(candidate, ec) || ec) {
      continue;
    }
    auto loaded = zelda3::DungeonStyleManifest::LoadFromFile(candidate);
    if (!loaded.ok()) {
      if (candidate.filename() == "wall_profiles.json") {
        return absl::FailedPreconditionError(
            absl::StrFormat("Cannot verify room ownership in '%s': %s",
                            candidate.string(), loaded.status().message()));
      }
      continue;
    }
    if (loaded->kind() ==
        zelda3::DungeonStyleManifest::Kind::kWallProfileGroups) {
      if (auto assigned = loaded->FindRoomAssignment(room_id);
          assigned.has_value()) {
        return assigned;
      }
    }
  }
  return std::nullopt;
}

std::vector<std::string> DungeonWallKitStudioPanel::BuildStageTemplateIds()
    const {
  std::vector<std::string> template_ids;
  if (custom_gfx_manifest_.has_value()) {
    for (size_t idx : dungeon_kit_asset_indices_) {
      template_ids.push_back(custom_gfx_manifest_->assets[idx].id);
    }
  }
  template_ids.push_back("blank");
  return template_ids;
}

absl::Status DungeonWallKitStudioPanel::StageWallKit() {
  SyncProjectManifests();
  if (cli_task_active_) {
    return absl::FailedPreconditionError(
        "Another background script task is already running");
  }
  const std::string new_id(stage_new_id_buf_.data());
  if (!IsSafeKitId(new_id)) {
    const auto err =
        absl::InvalidArgumentError("Kit ID must match [a-z][a-z0-9_]{1,47}");
    stage_status_ = std::string(err.message());
    stage_status_is_error_ = true;
    return err;
  }
  if (bound_code_folder_.empty()) {
    const auto err = absl::FailedPreconditionError(
        "Bind a project code_folder before staging a wall kit");
    stage_status_ = std::string(err.message());
    stage_status_is_error_ = true;
    return err;
  }
  const std::filesystem::path stager_script =
      std::filesystem::path(bound_code_folder_) / "Scripts" / "Generate" /
      "stage_wall_kit.py";
  std::error_code ec;
  if (!std::filesystem::is_regular_file(stager_script, ec) || ec) {
    const auto err = absl::NotFoundError(
        "Requires Scripts/Generate/stage_wall_kit.py inside project "
        "code_folder");
    stage_status_ = std::string(err.message());
    stage_status_is_error_ = true;
    return err;
  }

  if (stage_register_profile_ && stage_assign_current_room_) {
    const int room_count =
        rooms_ ? static_cast<int>(rooms_->size()) : zelda3::kMaxNumberOfRooms;
    if (current_room_id_ < 0 || current_room_id_ >= room_count) {
      const auto err = absl::FailedPreconditionError(
          "Select a valid room before creating a wall-profile room group");
      stage_status_ = std::string(err.message());
      stage_status_is_error_ = true;
      return err;
    }
    auto owner_or = FindWallProfileRoomOwner(current_room_id_);
    if (!owner_or.ok()) {
      stage_status_ = std::string(owner_or.status().message());
      stage_status_is_error_ = true;
      return owner_or.status();
    }
    if (owner_or->has_value()) {
      const auto& owner = **owner_or;
      std::string msg = absl::StrFormat(
          "Cannot stage kit '%s' for Room $%03X: room is already owned by "
          "wall-profile group '%s'",
          new_id, current_room_id_, owner.group_or_style);
      if (!owner.profile_name.empty()) {
        absl::StrAppendFormat(&msg, " (profile '%s')", owner.profile_name);
      }
      absl::StrAppend(&msg,
                      ". Unassign or reassign that room first, or uncheck "
                      "room group creation.");
      stage_status_ = msg;
      stage_status_is_error_ = true;
      return absl::FailedPreconditionError(msg);
    }
  }

  const auto template_ids = BuildStageTemplateIds();
  const int safe_tpl_idx =
      std::clamp(stage_template_index_, 0,
                 std::max(0, static_cast<int>(template_ids.size()) - 1));
  const std::string& tpl_id = template_ids[static_cast<size_t>(safe_tpl_idx)];

  std::string cmd = absl::StrFormat(
      "python3 Scripts/Generate/stage_wall_kit.py stage --id %s --template %s",
      new_id.c_str(), tpl_id.c_str());
  const std::string label_str(stage_label_buf_.data());
  if (!label_str.empty()) {
    cmd += " --label " + ShellQuoteSingle(label_str);
  }
  if (stage_register_profile_) {
    cmd += " --register-profile";
    if (stage_assign_current_room_ && current_room_id_ >= 0) {
      cmd += absl::StrFormat(" --room %03X", current_room_id_);
    }
  }

  const absl::Status st = cli_task_.Start(cmd, bound_code_folder_);
  if (st.ok()) {
    cli_task_active_ = true;
    cli_task_reload_after_ = true;
    cli_task_label_ = "Stage wall kit '" + new_id + "'";
    stage_status_ = "Staging '" + new_id + "' from '" + tpl_id + "'...";
    stage_status_is_error_ = false;
  } else {
    stage_status_ = std::string(st.message());
    stage_status_is_error_ = true;
  }
  return st;
}

const zelda3::Room* DungeonWallKitStudioPanel::LookupRoomForAudit(int room_id) {
  const int room_count = rooms_
                             ? static_cast<int>(rooms_->size())
                             : (rom_ && rom_->is_loaded()
                                    ? zelda3::ResolveRoomCount(rom_->vector())
                                    : zelda3::kNumberOfRooms);
  if (room_id < 0 || room_id >= room_count) {
    return nullptr;
  }
  if (rooms_ != nullptr) {
    if (const auto* loaded = rooms_->GetIfLoaded(room_id); loaded != nullptr) {
      return loaded;
    }
  }
  if (rom_ == nullptr || !rom_->is_loaded()) {
    return nullptr;
  }
  if (static_cast<int>(header_fallback_cache_.size()) < room_count) {
    header_fallback_cache_.resize(room_count);
  }
  if (!header_fallback_cache_[static_cast<size_t>(room_id)]) {
    header_fallback_cache_[static_cast<size_t>(room_id)] =
        std::make_unique<zelda3::Room>(
            zelda3::LoadRoomHeaderFromRom(rom_, room_id));
  }
  return header_fallback_cache_[static_cast<size_t>(room_id)].get();
}

void DungeonWallKitStudioPanel::RefreshRoomAudits() {
  audit_dirty_ = false;
  stair_audit_ = {};
  pit_audit_ = {};
  custom_collision_count_ = 0;

  if (rooms_ == nullptr || current_room_id_ < 0 ||
      current_room_id_ >= static_cast<int>(rooms_->size())) {
    return;
  }
  const auto* room = rooms_->GetIfMaterialized(current_room_id_);
  if (room == nullptr) {
    return;
  }

  stair_audit_ = zelda3::AuditRoomStairs(
      current_room_id_, [this](int id) { return LookupRoomForAudit(id); });
  pit_audit_ = zelda3::AuditRoomPits(rom_, *room);
  custom_collision_count_ = zelda3::CountRoomCustomCollisionOverrides(*room);
}

void DungeonWallKitStudioPanel::ApplyWallKitPreview(
    zelda3::Room& room, zelda3::Room::WallKitPreviewMode mode,
    uint8_t forced_profile_id) {
  room.SetWallKitPreviewMode(mode, forced_profile_id);
  room.LoadRoomGraphics();
  room.RenderRoomGraphics();
  if (on_preview_changed_) {
    on_preview_changed_(room.id());
  }
}

void DungeonWallKitStudioPanel::ApplyLiveWordsPreview(zelda3::Room& room) {
  if (!words_file_.loaded()) {
    return;
  }
  zelda3::CompiledWallProfile preview;
  if (const auto& active = room.compiled_wall_profile(); active.has_value()) {
    preview = *active;
  }
  preview.class_words = words_file_.classes();
  room.SetCustomWallProfilePreview(std::move(preview));
  room.LoadRoomGraphics();
  room.RenderRoomGraphics();
  if (on_preview_changed_) {
    on_preview_changed_(room.id());
  }
}

void DungeonWallKitStudioPanel::ApplyLiveTilePatternOverrides(
    zelda3::Room& room) {
  live_pattern_room_id_ = room.id();
  room.SetTilePatternWordOverrides(live_pattern_word_overrides_);
  room.RenderRoomGraphics();
  if (on_preview_changed_) {
    on_preview_changed_(room.id());
  }
}

void DungeonWallKitStudioPanel::ClearLiveTilePatternOverrides(
    zelda3::Room& room) {
  live_pattern_word_overrides_.clear();
  live_pattern_room_id_ = -1;
  room.ClearTilePatternWordOverrides();
  room.RenderRoomGraphics();
  if (on_preview_changed_) {
    on_preview_changed_(room.id());
  }
}

bool DungeonWallKitStudioPanel::HasRebuildScript() const {
  if (bound_code_folder_.empty()) {
    return false;
  }
  const std::filesystem::path gen_script =
      std::filesystem::path(bound_code_folder_) / "Scripts" / "Generate" /
      "gen_wall_profiles.py";
  std::error_code ec;
  return std::filesystem::is_regular_file(gen_script, ec) && !ec;
}

std::string DungeonWallKitStudioPanel::WordsFileStemForAsset(
    size_t asset_index) const {
  auto it = kit_gallery_.find(asset_index);
  if (it == kit_gallery_.end() || !it->second.source.has_value() ||
      !it->second.source->words_file.has_value()) {
    return "";
  }
  std::string name = it->second.source->words_file->filename().string();
  if (name.size() > 11 && name.substr(name.size() - 11) == ".words.json") {
    name.resize(name.size() - 11);
  }
  return name;
}

absl::Status DungeonWallKitStudioPanel::AssignKitOrProfileToRoom(
    int room_id, std::string_view kit_id, std::string_view profile_name,
    std::string_view words_file_rel) {
  if (!manifest_.loaded() ||
      manifest_.kind() !=
          zelda3::DungeonStyleManifest::Kind::kWallProfileGroups) {
    return absl::FailedPreconditionError(
        "Load a wall_profiles.json manifest before assigning rooms");
  }
  std::optional<zelda3::DungeonStyleManifest::ProfileInfo> target_profile;
  if (!profile_name.empty()) {
    for (const auto& p : manifest_.profiles()) {
      if (p.name == profile_name) {
        target_profile = p;
        break;
      }
    }
  }
  if (!target_profile.has_value() && !kit_id.empty()) {
    const zelda3::WallKitUsage usage = zelda3::FindWallKitUsage(
        kit_id, manifest_,
        words_file_rel.empty() ? std::string_view{} : words_file_rel);
    target_profile = usage.profile;
  }
  if (!target_profile.has_value()) {
    if (!kit_id.empty() && !words_file_rel.empty()) {
      auto added =
          manifest_.AddProfile(kit_id, words_file_rel, kit_id, room_id);
      if (!added.ok()) {
        return added.status();
      }
      manifest_status_ = absl::StrFormat(
          "Registered profile '%s' (#%u) and bound Room $%03X (Save & Rebuild "
          "to compile).",
          kit_id, *added, room_id);
      manifest_status_is_error_ = false;
      edit_status_ = manifest_status_;
      edit_status_is_error_ = false;
      return absl::OkStatus();
    }
    return absl::NotFoundError(
        "No matching profile in wall_profiles.json (stage or register it in "
        "Stage Kit first)");
  }

  std::string target_group;
  for (const auto& entry : manifest_.entries()) {
    if (entry.profile_name == target_profile->name ||
        (entry.profile_name.empty() && entry.profile_id != 0 &&
         entry.profile_id == target_profile->id)) {
      target_group = entry.name;
      break;
    }
  }
  if (target_group.empty()) {
    RETURN_IF_ERROR(manifest_.CreateGroupForProfile(
        target_profile->name, target_profile->name, room_id));
    manifest_status_ = absl::StrFormat(
        "Created group '%s' for profile '%s' and bound Room $%03X (Save & "
        "Rebuild).",
        target_profile->name, target_profile->name, room_id);
  } else {
    RETURN_IF_ERROR(manifest_.AssignRoom(room_id, target_group));
    manifest_status_ = absl::StrFormat(
        "Assigned Room $%03X to group '%s' (profile '%s'). Save & Rebuild to "
        "compile.",
        room_id, target_group, target_profile->name);
  }
  manifest_status_is_error_ = false;
  edit_status_ = manifest_status_;
  edit_status_is_error_ = false;
  return absl::OkStatus();
}

void DungeonWallKitStudioPanel::Draw(bool* p_open) {
  (void)p_open;
  SyncProjectManifests();
  PollBackgroundTask();

  if (rooms_ == nullptr || current_room_id_ < 0 ||
      current_room_id_ >= static_cast<int>(rooms_->size())) {
    ImGui::TextDisabled("Select a dungeon room to inspect wall-kits & stairs.");
    return;
  }

  auto* room = rooms_->TryEnsureRoom(current_room_id_);
  if (room == nullptr) {
    ImGui::TextDisabled("Room $%03X is not loaded.", current_room_id_);
    return;
  }

  if (audit_dirty_) {
    RefreshRoomAudits();
  }

  // A try-on belongs to the room it started on; end it when the room changes.
  if (try_on_asset_.has_value() && try_on_room_id_ != current_room_id_) {
    if (auto* old_room = rooms_->GetIfMaterialized(try_on_room_id_)) {
      StopKitTryOn(*old_room);
    } else {
      try_on_asset_.reset();
      try_on_room_id_ = -1;
    }
  }
  if (!live_pattern_word_overrides_.empty() &&
      live_pattern_room_id_ != current_room_id_) {
    if (live_pattern_room_id_ >= 0) {
      if (auto* old_room = rooms_->GetIfMaterialized(live_pattern_room_id_)) {
        old_room->ClearTilePatternWordOverrides();
        old_room->RenderRoomGraphics();
      }
    }
    if (auto_live_preview_) {
      ApplyLiveTilePatternOverrides(*room);
    } else {
      live_pattern_room_id_ = current_room_id_;
    }
  }

  gui::IdScope panel_scope("DungeonWallKitStudioPanel");
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  ImGui::Text("Room $%03X  |  Header Blockset $%02X  |  Palette $%02X",
              current_room_id_, room->blockset(), room->palette());
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Re-Audit")) {
    header_fallback_cache_.clear();
    audit_dirty_ = true;
    InvalidateWallKitMetadataCache();
    RefreshRoomAudits();
    SyncProjectManifests(/*force=*/true);
  }
  DrawOverlayBadge(*room);
  DrawKitTryOnBanner(*room);
  ImGui::Separator();

  if (ImGui::BeginTabBar("##WallKitStudioTabs")) {
    if (ImGui::BeginTabItem(ICON_MD_PALETTE " Wall-Kit & Styles")) {
      DrawWallKitTab(*room);
      ImGui::EndTabItem();
    }

    const std::string pat_label =
        (words_file_.dirty() || !live_pattern_word_overrides_.empty())
            ? std::string(ICON_MD_GRID_VIEW " Patterns*")
            : std::string(ICON_MD_GRID_VIEW " Patterns");
    if (ImGui::BeginTabItem(pat_label.c_str())) {
      DrawPatternEditorTab(*room);
      ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem(ICON_MD_ADD_BOX " Stage Kit")) {
      DrawStageKitTab(*room);
      ImGui::EndTabItem();
    }

    const std::string integrity_label =
        stair_audit_.warning_count > 0 ||
                pit_audit_.classification ==
                    zelda3::RoomPitClassification::kHolewarpRisk
            ? absl::StrFormat(
                  ICON_MD_WARNING " Integrity (%d)",
                  stair_audit_.warning_count +
                      (pit_audit_.classification ==
                               zelda3::RoomPitClassification::kHolewarpRisk
                           ? 1
                           : 0))
            : std::string(ICON_MD_VERIFIED " Integrity & Stairs");
    if (ImGui::BeginTabItem(integrity_label.c_str())) {
      DrawIntegrityTab(*room);
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }

  if (!edit_status_.empty()) {
    ImGui::Separator();
    ImGui::TextColored(edit_status_is_error_
                           ? static_cast<ImVec4>(theme.error)
                           : static_cast<ImVec4>(theme.success),
                       "%s", edit_status_.c_str());
  }
}

const absl::StatusOr<std::optional<zelda3::DungeonWallKitMetadata>>&
DungeonWallKitStudioPanel::GetOrLoadWallKitMetadata() {
  WallKitMetadataCacheKey key;
  if (rom_ != nullptr) {
    key.rom = rom_;
    key.is_loaded = rom_->is_loaded();
    key.size = rom_->size();
    key.object_tile_revision = rom_->object_tile_revision();
    const auto& bytes = rom_->vector();
    constexpr size_t kDispatchPc = zelda3::DungeonWallKitMetadata::kDispatchPc;
    if (bytes.size() >= kDispatchPc + key.dispatch_bytes.size()) {
      key.has_dispatch_bytes = true;
      std::copy_n(bytes.data() + kDispatchPc, key.dispatch_bytes.size(),
                  key.dispatch_bytes.data());
    }
  }

  if (!wall_kit_metadata_cache_valid_ || wall_kit_metadata_cache_key_ != key) {
    if (rom_ != nullptr && rom_->is_loaded()) {
      wall_kit_metadata_cache_ = zelda3::LoadWallKitMetadata(*rom_);
      ++wall_kit_metadata_load_count_;
    } else {
      wall_kit_metadata_cache_ =
          std::optional<zelda3::DungeonWallKitMetadata>(std::nullopt);
    }
    wall_kit_metadata_cache_key_ = key;
    wall_kit_metadata_cache_valid_ = true;
  }
  return wall_kit_metadata_cache_;
}

void DungeonWallKitStudioPanel::DrawWallKitTab(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  // --- Section 1: Compiled WKPM v1 / WSR1 Metadata & Live Audition ---
  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_MEMORY " Compiled Wall-Kit Metadata (WKPM)");
  std::optional<zelda3::DungeonWallKitMetadata> metadata;
  if (rom_ != nullptr && rom_->is_loaded()) {
    const auto& meta_or = GetOrLoadWallKitMetadata();
    if (!meta_or.ok()) {
      const std::string err(meta_or.status().message());
      ImGui::TextColored(static_cast<ImVec4>(theme.error),
                         "Malformed WKPM metadata: %s", err.c_str());
    } else if (!meta_or->has_value()) {
      ImGui::TextDisabled("Vanilla ROM (no WKPM v1 / WSR1 hook detected).");
    } else {
      metadata = *meta_or;
    }
  } else {
    ImGui::TextDisabled("No ROM loaded.");
  }

  if (metadata.has_value()) {
    const auto rom_profile_id =
        metadata->EffectiveProfileId(*rom_, current_room_id_);
    const uint8_t native_pid = rom_profile_id.ok() ? *rom_profile_id : 0;
    const auto native_name = manifest_.ProfileNameForId(native_pid);

    ImGui::Text("WKPM v%u: %u profiles, %u classes, routed kits $%02X..$%02X",
                metadata->version, metadata->profile_count,
                metadata->class_count, metadata->kit_row_base,
                metadata->routed_kits > 0
                    ? metadata->kit_row_base + metadata->routed_kits - 1
                    : metadata->kit_row_base);
    if (native_pid == 0) {
      ImGui::TextDisabled("ROM Binding: Profile 0 (Vanilla walls)");
    } else if (native_name.has_value()) {
      ImGui::TextColored(static_cast<ImVec4>(theme.success),
                         "ROM Binding: Profile #%u (%s)", native_pid,
                         native_name->c_str());
    } else {
      ImGui::TextColored(static_cast<ImVec4>(theme.success),
                         "ROM Binding: Profile #%u", native_pid);
    }

    if (const auto& active = room.compiled_wall_profile(); active.has_value()) {
      const int mask_bits = std::popcount(active->slot6_high_palette);
      ImGui::TextDisabled(
          "Active Render: Profile #%u | Eff Blockset $%02X | Pal Off %s | "
          "Slot6 HiMask %d tiles | %zu object overrides",
          active->profile_id, room.EffectiveBlockset(),
          active->palette == zelda3::DungeonWallKitMetadata::kNoOverride
              ? "Header"
              : absl::StrFormat("$%02X", active->palette).c_str(),
          mask_bits, active->class_words.size());
    } else {
      ImGui::TextDisabled("Active Render: Vanilla (no wall-kit override)");
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Live Canvas Preview (read-only, no ROM edits):");
    const auto mode = room.wall_kit_preview_mode();
    if (ImGui::RadioButton("Auto (ROM)",
                           mode == zelda3::Room::WallKitPreviewMode::kAuto)) {
      ApplyWallKitPreview(room, zelda3::Room::WallKitPreviewMode::kAuto, 0);
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(
            "Vanilla", mode == zelda3::Room::WallKitPreviewMode::kDisabled)) {
      ApplyWallKitPreview(room, zelda3::Room::WallKitPreviewMode::kDisabled, 0);
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(
            "Force Profile",
            mode == zelda3::Room::WallKitPreviewMode::kForcedProfile)) {
      const uint8_t initial = room.forced_wall_kit_profile_id() != 0
                                  ? room.forced_wall_kit_profile_id()
                                  : (native_pid != 0 ? native_pid : 1);
      ApplyWallKitPreview(
          room, zelda3::Room::WallKitPreviewMode::kForcedProfile, initial);
    }
    if (mode == zelda3::Room::WallKitPreviewMode::kCustomProfile) {
      ImGui::SameLine();
      ImGui::TextColored(static_cast<ImVec4>(theme.warning),
                         "[Pattern Editor Live]");
    }

    if (room.wall_kit_preview_mode() ==
        zelda3::Room::WallKitPreviewMode::kForcedProfile) {
      const uint8_t forced = room.forced_wall_kit_profile_id();
      const auto forced_name = manifest_.ProfileNameForId(forced);
      const std::string preview_label =
          forced_name.has_value()
              ? absl::StrFormat("#%u - %s", forced, forced_name->c_str())
              : absl::StrFormat("Profile #%u", forced);
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::BeginCombo("##ForcedWallProfile", preview_label.c_str())) {
        for (uint8_t pid = 1; pid <= metadata->profile_count; ++pid) {
          const auto pname = manifest_.ProfileNameForId(pid);
          const std::string item_label =
              pname.has_value()
                  ? absl::StrFormat("#%u - %s", pid, pname->c_str())
                  : absl::StrFormat("Profile #%u", pid);
          if (ImGui::Selectable(item_label.c_str(), pid == forced)) {
            ApplyWallKitPreview(
                room, zelda3::Room::WallKitPreviewMode::kForcedProfile, pid);
          }
        }
        ImGui::EndCombo();
      }
    }
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  // --- Section 2: Project Wall-Kit Gallery ---
  DrawKitGallery(room);

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  // --- Section 3: Generic Project Style / Wall-Profile Manifest ---
  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_DESCRIPTION " Project Style / Profile Manifest");

  if (!discovered_manifests_.empty()) {
    const std::string current_disc =
        (selected_manifest_index_ >= 0 &&
         selected_manifest_index_ <
             static_cast<int>(discovered_manifests_.size()))
            ? discovered_manifests_[static_cast<size_t>(
                                        selected_manifest_index_)]
                  .filename()
                  .string()
            : std::string("Select discovered manifest...");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##DiscoveredManifests", current_disc.c_str())) {
      for (size_t i = 0; i < discovered_manifests_.size(); ++i) {
        const std::string label =
            discovered_manifests_[i].parent_path().filename().string() + "/" +
            discovered_manifests_[i].filename().string();
        if (ImGui::Selectable(label.c_str(), static_cast<int>(i) ==
                                                 selected_manifest_index_)) {
          selected_manifest_index_ = static_cast<int>(i);
          LoadManifestPath(discovered_manifests_[i]);
        }
      }
      ImGui::EndCombo();
    }
  }

  ImGui::SetNextItemWidth(-120.0f);
  ImGui::InputTextWithHint(
      "##ManifestPath", "Path to wall_profiles.json or styles.json...",
      manifest_path_buf_.data(), manifest_path_buf_.size());
  ImGui::SameLine();
  if (ImGui::Button("Load")) {
    LoadManifestPath(std::filesystem::path(manifest_path_buf_.data()));
  }
  ImGui::SameLine();
  {
    gui::DisabledScope save_disabled(!manifest_.loaded() ||
                                     manifest_path_buf_[0] == '\0');
    if (ImGui::Button(manifest_.dirty() ? "Save*" : "Save")) {
      const auto st = manifest_.SaveToFile(
          std::filesystem::path(manifest_path_buf_.data()));
      if (st.ok()) {
        manifest_.ClearDirty();
        manifest_status_ = "Saved manifest JSON cleanly.";
        manifest_status_is_error_ = false;
      } else {
        manifest_status_ = std::string(st.message());
        manifest_status_is_error_ = true;
      }
    }
  }

  if (!manifest_status_.empty()) {
    ImGui::TextColored(manifest_status_is_error_
                           ? static_cast<ImVec4>(theme.error)
                           : static_cast<ImVec4>(theme.text_secondary),
                       "%s", manifest_status_.c_str());
  }

  if (manifest_.loaded()) {
    const auto assigned = manifest_.FindRoomAssignment(current_room_id_);
    const std::string current_label =
        assigned.has_value()
            ? (assigned->profile_id != 0
                   ? absl::StrFormat("%s (profile #%u: %s)",
                                     assigned->group_or_style.c_str(),
                                     assigned->profile_id,
                                     assigned->profile_name.c_str())
                   : assigned->group_or_style)
            : std::string("(Unassigned)");

    ImGui::TextUnformatted("Room Assignment:");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##RoomManifestAssign", current_label.c_str())) {
      if (ImGui::Selectable("(Unassigned)", !assigned.has_value())) {
        const auto st = manifest_.AssignRoom(current_room_id_, "");
        if (!st.ok()) {
          manifest_status_ = std::string(st.message());
          manifest_status_is_error_ = true;
        }
      }
      for (const auto& entry : manifest_.entries()) {
        const bool is_sel =
            assigned.has_value() && assigned->group_or_style == entry.name;
        const std::string label =
            entry.profile_id != 0 && entry.profile_name != entry.name
                ? absl::StrFormat("%s -> #%u %s (%zu rooms)",
                                  entry.name.c_str(), entry.profile_id,
                                  entry.profile_name.c_str(),
                                  entry.rooms.size())
                : absl::StrFormat("%s (%zu rooms)", entry.name.c_str(),
                                  entry.rooms.size());
        if (ImGui::Selectable(label.c_str(), is_sel)) {
          const auto st = manifest_.AssignRoom(current_room_id_, entry.name);
          if (!st.ok()) {
            manifest_status_ = std::string(st.message());
            manifest_status_is_error_ = true;
          }
        }
      }
      ImGui::EndCombo();
    }
    if (manifest_.dirty()) {
      ImGui::TextColored(
          static_cast<ImVec4>(theme.warning),
          "Unsaved manifest edits (click Save to write JSON, then rebuild "
          "project wall profiles to update compiled ROM).");
    }

    if (manifest_.kind() ==
            zelda3::DungeonStyleManifest::Kind::kWallProfileGroups &&
        !manifest_.profiles().empty()) {
      ImGui::Spacing();
      ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                         ICON_MD_LIST " Profiles & Words-Only Entries");
      if (ImGui::BeginTable("##WallProfilesTable", 5,
                            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, 34.0f);
        ImGui::TableSetupColumn("Profile");
        ImGui::TableSetupColumn("Words");
        ImGui::TableSetupColumn("Usage");
        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed,
                                155.0f);
        ImGui::TableHeadersRow();

        for (const auto& p : manifest_.profiles()) {
          gui::IdScope row_scope(p.name.c_str());
          ImGui::TableNextRow();

          ImGui::TableNextColumn();
          ImGui::Text("#%u", p.id);

          ImGui::TableNextColumn();
          ImGui::TextUnformatted(p.name.c_str());
          if (p.kit.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("[words-only]");
          }

          ImGui::TableNextColumn();
          if (p.words_file.empty()) {
            ImGui::TextDisabled("(none)");
          } else {
            ImGui::TextWrapped("%s", p.words_file.c_str());
          }

          std::string first_group;
          int room_count = 0;
          bool used_here = false;
          for (const auto& entry : manifest_.entries()) {
            const bool match =
                entry.profile_name == p.name ||
                (entry.profile_name.empty() && entry.profile_id != 0 &&
                 entry.profile_id == p.id);
            if (!match) {
              continue;
            }
            if (first_group.empty()) {
              first_group = entry.name;
            }
            room_count += static_cast<int>(entry.rooms.size());
            if (std::find(entry.rooms.begin(), entry.rooms.end(), room.id()) !=
                entry.rooms.end()) {
              used_here = true;
            }
          }

          ImGui::TableNextColumn();
          if (used_here) {
            ImGui::TextColored(gui::GetSuccessColor(), "%s (%d) *",
                               first_group.c_str(), room_count);
          } else if (!first_group.empty()) {
            ImGui::Text("%s (%d)", first_group.c_str(), room_count);
          } else {
            ImGui::TextDisabled("no group");
          }

          ImGui::TableNextColumn();
          if (metadata.has_value() && p.id > 0 &&
              p.id <= metadata->profile_count) {
            if (ImGui::SmallButton("Preview")) {
              ApplyWallKitPreview(
                  room, zelda3::Room::WallKitPreviewMode::kForcedProfile, p.id);
            }
            ImGui::SameLine();
          }
          if (!p.words_file.empty()) {
            std::filesystem::path words_candidate;
            for (const auto& wp : discovered_words_files_) {
              if (wp.filename().string() == p.words_file) {
                words_candidate = wp;
                break;
              }
            }
            if (words_candidate.empty() && !bound_code_folder_.empty()) {
              const auto fallback = std::filesystem::path(bound_code_folder_) /
                                    "Dungeons" / "Data" / "wall_profiles" /
                                    p.words_file;
              std::error_code ec;
              if (std::filesystem::is_regular_file(fallback, ec) && !ec) {
                words_candidate = fallback;
              }
            }
            if (!words_candidate.empty()) {
              if (ImGui::SmallButton("Words")) {
                LoadWordsFilePath(words_candidate);
              }
              ImGui::SameLine();
            }
          }
          const char* assign_lbl = first_group.empty() ? "Bind Room" : "Assign";
          if (ImGui::SmallButton(assign_lbl)) {
            const auto st = AssignKitOrProfileToRoom(room.id(), p.kit, p.name,
                                                     p.words_file);
            if (!st.ok()) {
              manifest_status_ = std::string(st.message());
              manifest_status_is_error_ = true;
            }
          }
        }
        ImGui::EndTable();
      }
    }
  }
}

void DungeonWallKitStudioPanel::DrawPatternEditorTab(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_GRID_VIEW " Draw-Pattern Studio");
  int target = static_cast<int>(pattern_target_);
  if (ImGui::RadioButton("Walls (.words.json)", &target,
                         static_cast<int>(PatternStudioTarget::kWalls))) {
    pattern_target_ = PatternStudioTarget::kWalls;
    selected_pattern_cell_index_ = 0;
  }
  ImGui::SameLine();
  if (ImGui::RadioButton("Doors", &target,
                         static_cast<int>(PatternStudioTarget::kDoors))) {
    pattern_target_ = PatternStudioTarget::kDoors;
    selected_pattern_cell_index_ = 0;
  }
  ImGui::SameLine();
  if (ImGui::RadioButton("Objects", &target,
                         static_cast<int>(PatternStudioTarget::kObjects))) {
    pattern_target_ = PatternStudioTarget::kObjects;
    selected_pattern_cell_index_ = 0;
  }
  if (!live_pattern_word_overrides_.empty()) {
    ImGui::SameLine();
    ImGui::TextColored(static_cast<ImVec4>(theme.warning), "[%zu staged]",
                       live_pattern_word_overrides_.size());
  }
  ImGui::Separator();

  switch (pattern_target_) {
    case PatternStudioTarget::kWalls:
      DrawWallsPatternSubtab(room);
      break;
    case PatternStudioTarget::kDoors:
      DrawDoorsPatternSubtab(room);
      break;
    case PatternStudioTarget::kObjects:
      DrawObjectsPatternSubtab(room);
      break;
  }

  if (pattern_target_ != PatternStudioTarget::kWalls ||
      !live_pattern_word_overrides_.empty()) {
    ImGui::Spacing();
    ImGui::Separator();
    DrawStageAsmBar(room);
  }

  if (!pattern_status_.empty()) {
    ImGui::Spacing();
    ImGui::TextColored(pattern_status_is_error_
                           ? static_cast<ImVec4>(theme.error)
                           : static_cast<ImVec4>(theme.success),
                       "%s", pattern_status_.c_str());
  }
}

void DungeonWallKitStudioPanel::DrawPatternMatrixAndInspector(
    zelda3::Room& room,
    const std::vector<zelda3::ResolvedTilePatternCell>& cells, int cols,
    int rows, bool column_major,
    const std::function<void(size_t cell_idx, uint16_t next_word)>&
        on_word_changed,
    const std::function<void(size_t cell_idx)>& on_revert_cell) {
  if (cells.empty() || cols <= 0 || rows <= 0) {
    ImGui::TextDisabled("No tile cells resolved.");
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 sel_col = ImGui::GetColorU32(static_cast<ImVec4>(theme.accent));
  const ImU32 staged_col = ImGui::GetColorU32(gui::GetWarningColor());
  const ImU32 asm_col = ImGui::GetColorU32(gui::GetInfoColor());
  const ImU32 border_col = ImGui::GetColorU32(ImGuiCol_Border);

  ImGui::TextDisabled("Grid (%dx%d %s) — click any tile cell to edit:", cols,
                      rows, column_major ? "column-major" : "row-major");
  constexpr float kTilePx = 36.0f;
  constexpr float kGap = 4.0f;
  const float grid_w = cols * (kTilePx + kGap) + 4.0f;
  const float grid_h = rows * (kTilePx + kGap) + 4.0f;
  const float box_w =
      std::min(ImGui::GetContentRegionAvail().x, grid_w + 16.0f);
  const float box_h = std::min(340.0f, grid_h + 12.0f);

  selected_pattern_cell_index_ = std::clamp(selected_pattern_cell_index_, 0,
                                            static_cast<int>(cells.size()) - 1);

  auto effective_word = [&](const zelda3::ResolvedTilePatternCell& c,
                            bool* is_staged) -> uint16_t {
    if (c.pc_address != 0) {
      if (const auto it = live_pattern_word_overrides_.find(c.pc_address);
          it != live_pattern_word_overrides_.end()) {
        if (is_staged != nullptr) {
          *is_staged = true;
        }
        return it->second;
      }
    }
    if (is_staged != nullptr) {
      *is_staged = false;
    }
    return c.word;
  };

  ImGui::BeginChild("##PatternMatrixGrid", ImVec2(box_w, box_h),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(grid_w, grid_h));
  for (size_t idx = 0; idx < cells.size(); ++idx) {
    const auto& cell = cells[idx];
    bool is_staged = false;
    const uint16_t word = effective_word(cell, &is_staged);
    const ImVec2 cell_pos(origin.x + 2.0f + cell.col * (kTilePx + kGap),
                          origin.y + 2.0f + cell.row * (kTilePx + kGap));
    DrawRoomTile8(dl, room, word, cell_pos, kTilePx);
    const bool is_sel = static_cast<int>(idx) == selected_pattern_cell_index_;
    const ImU32 rect_col =
        is_sel      ? sel_col
        : is_staged ? staged_col
                    : (cell.overridden_by_patterns ? asm_col : border_col);
    const float thickness = is_sel ? 2.5f : (is_staged ? 2.0f : 1.0f);
    dl->AddRect(cell_pos, ImVec2(cell_pos.x + kTilePx, cell_pos.y + kTilePx),
                rect_col, 0.0f, thickness, 0);

    ImGui::SetCursorScreenPos(cell_pos);
    if (ImGui::InvisibleButton(absl::StrFormat("##PatCell_%zu", idx).c_str(),
                               ImVec2(kTilePx, kTilePx))) {
      selected_pattern_cell_index_ = static_cast<int>(idx);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();
      ImGui::Text("Cell (r=%d, c=%d) word[%zu] = $%04X", cell.row, cell.col,
                  idx, word);
      ImGui::Text("Tile $%03X | Pal %u | %s%s%s", word & 0x3FF,
                  (word >> 10) & 7, (word & 0x4000) ? "H " : "",
                  (word & 0x8000) ? "V " : "", (word & 0x2000) ? "PRI" : "bg");
      if (cell.pc_address != 0) {
        ImGui::Text("PC $%06X (SNES $00:%04X)%s%s", cell.pc_address,
                    cell.pc_address + 0x8000u, is_staged ? " [staged]" : "",
                    cell.overridden_by_patterns ? " [ASM]" : "");
      }
      ImGui::EndTooltip();
    }
  }
  ImGui::EndChild();

  // --- Selected Cell Inspector ---
  const size_t sel_idx = static_cast<size_t>(selected_pattern_cell_index_);
  const auto& sel_cell = cells[sel_idx];
  bool sel_staged = false;
  uint16_t cur_word = effective_word(sel_cell, &sel_staged);

  int tile_id = cur_word & 0x03FF;
  int pal = (cur_word >> 10) & 0x07;
  bool pri = (cur_word & 0x2000) != 0;
  bool hflip = (cur_word & 0x4000) != 0;
  bool vflip = (cur_word & 0x8000) != 0;

  bool word_changed = false;
  if (sel_cell.pc_address != 0) {
    ImGui::Text("Word[%zu] = $%04X  |  PC $%06X ($00:%04X)", sel_idx, cur_word,
                sel_cell.pc_address, sel_cell.pc_address + 0x8000u);
  } else {
    ImGui::Text("Word[%zu] = $%04X", sel_idx, cur_word);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_APPS " Pick Room Tile")) {
    tile_picker_slot_ = std::clamp(tile_id / 64, 0, 7);
    ImGui::OpenPopup("##RoomTilePickerPopup");
  }
  if (sel_staged && on_revert_cell) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_UNDO " Revert")) {
      on_revert_cell(sel_idx);
    }
  }
  DrawRoomTilePickerPopup(room, cur_word, [&](uint16_t next_word) {
    on_word_changed(sel_idx, next_word);
  });

  ImGui::SetNextItemWidth(115.0f);
  if (ImGui::InputInt("Tile ID (hex)", &tile_id, 1, 16,
                      ImGuiInputTextFlags_CharsHexadecimal)) {
    tile_id = std::clamp(tile_id, 0, 0x3FF);
    word_changed = true;
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(76.0f);
  if (ImGui::InputInt("Pal", &pal, 1, 1)) {
    pal = std::clamp(pal, 0, 7);
    word_changed = true;
  }
  if (ImGui::Checkbox("H-Flip", &hflip))
    word_changed = true;
  ImGui::SameLine();
  if (ImGui::Checkbox("V-Flip", &vflip))
    word_changed = true;
  ImGui::SameLine();
  if (ImGui::Checkbox("Priority", &pri))
    word_changed = true;

  if (word_changed) {
    const uint16_t next_word = static_cast<uint16_t>(
        (tile_id & 0x3FF) | ((pal & 7) << 10) | (pri ? 0x2000 : 0) |
        (hflip ? 0x4000 : 0) | (vflip ? 0x8000 : 0));
    on_word_changed(sel_idx, next_word);
  }
}

void DungeonWallKitStudioPanel::DrawWallsPatternSubtab(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  if (!discovered_words_files_.empty()) {
    const std::string curr_name =
        (selected_words_index_ >= 0 &&
         selected_words_index_ <
             static_cast<int>(discovered_words_files_.size()))
            ? discovered_words_files_[static_cast<size_t>(
                                          selected_words_index_)]
                  .filename()
                  .string()
            : std::string("Select .words.json...");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##WordsFileCombo", curr_name.c_str())) {
      for (size_t i = 0; i < discovered_words_files_.size(); ++i) {
        const auto& p = discovered_words_files_[i];
        const std::string lbl =
            p.parent_path().filename().string() + "/" + p.filename().string();
        if (ImGui::Selectable(lbl.c_str(),
                              static_cast<int>(i) == selected_words_index_)) {
          selected_words_index_ = static_cast<int>(i);
          LoadWordsFilePath(p);
        }
      }
      ImGui::EndCombo();
    }
  }

  ImGui::SetNextItemWidth(-125.0f);
  ImGui::InputTextWithHint("##WordsPath", "Path to *.words.json...",
                           words_path_buf_.data(), words_path_buf_.size());
  ImGui::SameLine();
  if (ImGui::Button("Load##Words")) {
    LoadWordsFilePath(std::filesystem::path(words_path_buf_.data()));
  }
  ImGui::SameLine();
  {
    gui::DisabledScope dis(!words_file_.loaded() || words_path_buf_[0] == '\0');
    if (ImGui::Button(words_file_.dirty() ? "Save*##Words" : "Save##Words")) {
      (void)SaveWordsFile();
    }
  }

  if (!words_file_.loaded() || words_file_.classes().empty()) {
    ImGui::TextDisabled(
        "Load a *.words.json file above (or stage a new wall kit in Stage "
        "Kit tab) to inspect and manipulate wall/corner tile patterns.");
    return;
  }

  std::vector<uint16_t> class_ids;
  class_ids.reserve(words_file_.classes().size());
  for (const auto& [cid, _] : words_file_.classes()) {
    class_ids.push_back(cid);
  }
  if (words_file_.FindClass(selected_class_id_) == nullptr) {
    selected_class_id_ = class_ids.front();
    selected_word_index_ = 0;
  }

  const auto* active_words = words_file_.FindClass(selected_class_id_);
  const auto layout =
      zelda3::DescribeWallClassGrid(selected_class_id_, active_words->size());

  ImGui::TextUnformatted("Wall Object Class:");
  ImGui::SetNextItemWidth(-1.0f);
  const std::string cur_cls_lbl =
      absl::StrFormat("[%s] %s (%zu words)", layout.role_group, layout.label,
                      active_words->size());
  if (ImGui::BeginCombo("##WallClassSelect", cur_cls_lbl.c_str())) {
    for (uint16_t cid : class_ids) {
      const auto* cw = words_file_.FindClass(cid);
      const auto gl = zelda3::DescribeWallClassGrid(cid, cw->size());
      const std::string item = absl::StrFormat("[%s] %s (%zu w)", gl.role_group,
                                               gl.label, cw->size());
      if (ImGui::Selectable(item.c_str(), cid == selected_class_id_)) {
        selected_class_id_ = cid;
        selected_word_index_ = 0;
        selected_pattern_cell_index_ = 0;
      }
    }
    ImGui::EndCombo();
  }

  std::vector<zelda3::ResolvedTilePatternCell> wall_cells;
  wall_cells.reserve(active_words->size());
  for (size_t idx = 0; idx < active_words->size(); ++idx) {
    const int col = layout.column_major ? static_cast<int>(idx / layout.rows)
                                        : static_cast<int>(idx % layout.cols);
    const int row = layout.column_major ? static_cast<int>(idx % layout.rows)
                                        : static_cast<int>(idx / layout.cols);
    wall_cells.push_back({col, row, 0, (*active_words)[idx], false});
  }

  ImGui::Spacing();
  DrawPatternMatrixAndInspector(
      room, wall_cells, layout.cols, layout.rows, layout.column_major,
      [&](size_t idx, uint16_t next_word) {
        selected_word_index_ = static_cast<int>(idx);
        (void)words_file_.SetWord(selected_class_id_, idx, next_word);
        if (auto_live_preview_) {
          ApplyLiveWordsPreview(room);
        }
      });

  // --- 1-Click Pattern Operations ---
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_SWAP_HORIZ " Pattern Operations");

  if (ImGui::Button("Swap Outer <-> Inner (Upper $100..$107)")) {
    const auto st = words_file_.SwapOuterAndInnerCorners(/*lower_tier=*/false);
    pattern_status_ =
        st.ok() ? "Swapped upper outer ($100-$103) <-> inner ($104-$107)."
                : std::string(st.message());
    pattern_status_is_error_ = !st.ok();
    if (st.ok() && auto_live_preview_)
      ApplyLiveWordsPreview(room);
  }
  if (ImGui::Button("Swap Outer <-> Inner (Lower $108..$10F)")) {
    const auto st = words_file_.SwapOuterAndInnerCorners(/*lower_tier=*/true);
    pattern_status_ =
        st.ok() ? "Swapped lower outer ($108-$10B) <-> inner ($10C-$10F)."
                : std::string(st.message());
    pattern_status_is_error_ = !st.ok();
    if (st.ok() && auto_live_preview_)
      ApplyLiveWordsPreview(room);
  }

  if (selected_class_id_ == 0x100 || selected_class_id_ == 0x104 ||
      selected_class_id_ == 0x108 || selected_class_id_ == 0x10C) {
    if (ImGui::Button(
            absl::StrFormat("Derive SW/NE/SE from $%03X", selected_class_id_)
                .c_str())) {
      const auto st = words_file_.DeriveCornerQuadFromNw(selected_class_id_);
      pattern_status_ =
          st.ok() ? absl::StrFormat("Derived flipped quad from $%03X.",
                                    selected_class_id_)
                  : std::string(st.message());
      pattern_status_is_error_ = !st.ok();
      if (st.ok() && auto_live_preview_)
        ApplyLiveWordsPreview(room);
    }
  } else if (selected_class_id_ == 0x061 || selected_class_id_ == 0x063) {
    if (ImGui::Button(absl::StrFormat("Derive East $%03X from West $%03X",
                                      selected_class_id_ + 1,
                                      selected_class_id_)
                          .c_str())) {
      const auto st = words_file_.DeriveEastFromWest(selected_class_id_);
      pattern_status_ = st.ok() ? "Derived H-flipped East wall from West wall."
                                : std::string(st.message());
      pattern_status_is_error_ = !st.ok();
      if (st.ok() && auto_live_preview_)
        ApplyLiveWordsPreview(room);
    }
  } else if (selected_class_id_ == 0x009 || selected_class_id_ == 0x00D ||
             selected_class_id_ == 0x011) {
    if (ImGui::Button(
            absl::StrFormat("Derive 4 Diags from $%03X", selected_class_id_)
                .c_str())) {
      const auto st = words_file_.DeriveDiagQuadFromNw(selected_class_id_);
      pattern_status_ = st.ok() ? "Derived SW/NE/SE diagonals from NW diagonal."
                                : std::string(st.message());
      pattern_status_is_error_ = !st.ok();
      if (st.ok() && auto_live_preview_)
        ApplyLiveWordsPreview(room);
    }
  }

  copy_source_class_index_ =
      std::clamp(copy_source_class_index_, 0,
                 std::max(0, static_cast<int>(class_ids.size()) - 1));
  ImGui::SetNextItemWidth(160.0f);
  const std::string copy_lbl = absl::StrFormat(
      "$%03X", class_ids[static_cast<size_t>(copy_source_class_index_)]);
  if (ImGui::BeginCombo("##CopySrcClass", copy_lbl.c_str())) {
    for (size_t i = 0; i < class_ids.size(); ++i) {
      const std::string lbl = absl::StrFormat("$%03X", class_ids[i]);
      if (ImGui::Selectable(lbl.c_str(),
                            static_cast<int>(i) == copy_source_class_index_)) {
        copy_source_class_index_ = static_cast<int>(i);
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::Button("Copy Into Active Class")) {
    const uint16_t src =
        class_ids[static_cast<size_t>(copy_source_class_index_)];
    const auto st = words_file_.CopyClass(src, selected_class_id_);
    pattern_status_ = st.ok() ? absl::StrFormat("Copied $%03X -> $%03X.", src,
                                                selected_class_id_)
                              : std::string(st.message());
    pattern_status_is_error_ = !st.ok();
    if (st.ok() && auto_live_preview_)
      ApplyLiveWordsPreview(room);
  }

  ImGui::Spacing();
  ImGui::Checkbox("Auto-Preview Edits on Room Canvas", &auto_live_preview_);
  if (ImGui::Button(ICON_MD_VISIBILITY " Preview on Room Now")) {
    ApplyLiveWordsPreview(room);
    pattern_status_ = "Applied read-only live pattern preview to room canvas.";
    pattern_status_is_error_ = false;
  }
  ImGui::SameLine();
  if (ImGui::Button("Reset to ROM")) {
    ApplyWallKitPreview(room, zelda3::Room::WallKitPreviewMode::kAuto, 0);
  }

  if (HasRebuildScript()) {
    gui::DisabledScope busy(cli_task_active_);
    if (ImGui::Button(ICON_MD_BUILD
                      " Rebuild Profiles (gen_wall_profiles.py)")) {
      (void)RebuildProfiles();
    }
  }
}

void DungeonWallKitStudioPanel::DrawDoorsPatternSubtab(zelda3::Room& room) {
  if (rom_ == nullptr || !rom_->is_loaded()) {
    ImGui::TextDisabled("Load a ROM to inspect and edit door tile patterns.");
    return;
  }

  if (!room.GetDoors().empty()) {
    ImGui::TextDisabled("Room doors:");
    std::set<std::pair<int, int>> seen_doors;
    for (size_t i = 0; i < room.GetDoors().size(); ++i) {
      const auto& d = room.GetDoors()[i];
      const std::pair<int, int> key{static_cast<int>(d.direction),
                                    static_cast<int>(d.type)};
      if (!seen_doors.insert(key).second) {
        continue;
      }
      ImGui::SameLine();
      const char* dir_short =
          d.direction == zelda3::DoorDirection::North   ? "N"
          : d.direction == zelda3::DoorDirection::South ? "S"
          : d.direction == zelda3::DoorDirection::West  ? "W"
                                                        : "E";
      const std::string chip = absl::StrFormat(
          "%s $%02X##RmDoor_%zu", dir_short, static_cast<uint8_t>(d.type), i);
      if (ImGui::SmallButton(chip.c_str())) {
        selected_door_dir_ = d.direction;
        selected_door_type_ = d.type;
        selected_pattern_cell_index_ = 0;
      }
    }
  }

  int dir_val = static_cast<int>(selected_door_dir_);
  static constexpr std::array<std::pair<zelda3::DoorDirection, const char*>, 4>
      kDirs = {{{zelda3::DoorDirection::North, "North"},
                {zelda3::DoorDirection::South, "South"},
                {zelda3::DoorDirection::West, "West"},
                {zelda3::DoorDirection::East, "East"}}};
  for (size_t i = 0; i < kDirs.size(); ++i) {
    if (i > 0) {
      ImGui::SameLine();
    }
    if (ImGui::RadioButton(kDirs[i].second, &dir_val,
                           static_cast<int>(kDirs[i].first))) {
      selected_door_dir_ = kDirs[i].first;
      selected_pattern_cell_index_ = 0;
    }
  }

  const std::string cur_door_lbl =
      absl::StrFormat("$%02X - %s", static_cast<uint8_t>(selected_door_type_),
                      zelda3::GetDoorTypeName(selected_door_type_));
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("Door Type", cur_door_lbl.c_str())) {
    for (int t = 0; t <= 0x66; t += 2) {
      const auto dt = static_cast<zelda3::DoorType>(t);
      const std::string_view name = zelda3::GetDoorTypeName(dt);
      const std::string lbl = absl::StrFormat("$%02X - %s", t, name);
      if (ImGui::Selectable(lbl.c_str(), dt == selected_door_type_)) {
        selected_door_type_ = dt;
        selected_pattern_cell_index_ = 0;
      }
    }
    ImGui::EndCombo();
  }

  auto patterns_or = zelda3::CustomObjectManager::Get().GetTilePatterns();
  const zelda3::DungeonTilePatterns* active_patterns =
      (!room.ignore_tile_patterns_preview() && patterns_or.ok() && *patterns_or)
          ? patterns_or->get()
          : nullptr;
  auto grid_or = zelda3::ResolveDoorTilePattern(
      rom_, selected_door_dir_, selected_door_type_, active_patterns);
  if (!grid_or.ok()) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       std::string(grid_or.status().message()).c_str());
    return;
  }

  if (!grid_or->note.empty()) {
    ImGui::TextDisabled("%s", grid_or->note.c_str());
  }
  const auto& cells = grid_or->cells;
  DrawPatternMatrixAndInspector(
      room, cells, grid_or->cols, grid_or->rows, grid_or->column_major,
      [&](size_t idx, uint16_t next_word) {
        if (idx < cells.size() && cells[idx].pc_address != 0) {
          live_pattern_word_overrides_[cells[idx].pc_address] = next_word;
          if (auto_live_preview_) {
            ApplyLiveTilePatternOverrides(room);
          }
        }
      },
      [&](size_t idx) {
        if (idx < cells.size() && cells[idx].pc_address != 0) {
          live_pattern_word_overrides_.erase(cells[idx].pc_address);
          if (live_pattern_word_overrides_.empty()) {
            ClearLiveTilePatternOverrides(room);
          } else if (auto_live_preview_) {
            ApplyLiveTilePatternOverrides(room);
          }
        }
      });
}

void DungeonWallKitStudioPanel::DrawObjectsPatternSubtab(zelda3::Room& room) {
  if (rom_ == nullptr || !rom_->is_loaded()) {
    ImGui::TextDisabled(
        "Load a ROM to inspect and edit dungeon object tile patterns.");
    return;
  }

  if (!room.GetTileObjects().empty()) {
    std::vector<int16_t> unique_ids;
    std::set<int16_t> seen;
    for (const auto& obj : room.GetTileObjects()) {
      if (seen.insert(obj.id_).second) {
        unique_ids.push_back(obj.id_);
      }
    }
    const std::string rm_lbl =
        absl::StrFormat("Select from room (%zu objects)...", unique_ids.size());
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##RoomObjectShortcut", rm_lbl.c_str())) {
      for (int16_t id : unique_ids) {
        const std::string item = absl::StrFormat(
            "$%03X - %s", static_cast<uint16_t>(id), zelda3::GetObjectName(id));
        if (ImGui::Selectable(item.c_str(), id == selected_object_id_)) {
          selected_object_id_ = id;
          selected_pattern_cell_index_ = 0;
        }
      }
      ImGui::EndCombo();
    }
  }

  ImGui::SetNextItemWidth(-130.0f);
  ImGui::InputTextWithHint("##ObjPatFilter", "Filter objects ($hex or name)...",
                           object_filter_buf_.data(),
                           object_filter_buf_.size());
  ImGui::SameLine();
  int obj_hex = static_cast<int>(static_cast<uint16_t>(selected_object_id_));
  ImGui::SetNextItemWidth(120.0f);
  if (ImGui::InputInt("ID##ObjHex", &obj_hex, 1, 16,
                      ImGuiInputTextFlags_CharsHexadecimal)) {
    obj_hex = std::clamp(obj_hex, 0, 0xFFF);
    selected_object_id_ = static_cast<int16_t>(obj_hex);
    selected_pattern_cell_index_ = 0;
  }

  const std::string cur_obj_lbl =
      absl::StrFormat("$%03X - %s", static_cast<uint16_t>(selected_object_id_),
                      zelda3::GetObjectName(selected_object_id_));
  const std::string filter_lower =
      absl::AsciiStrToLower(object_filter_buf_.data());
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##MappedObjectCombo", cur_obj_lbl.c_str())) {
    for (int16_t id : zelda3::DrawRoutineRegistry::Get().GetMappedObjectIds()) {
      const std::string name = zelda3::GetObjectName(id);
      const std::string label =
          absl::StrFormat("$%03X - %s", static_cast<uint16_t>(id), name);
      if (!filter_lower.empty() &&
          !absl::StrContains(absl::AsciiStrToLower(label), filter_lower)) {
        continue;
      }
      if (ImGui::Selectable(label.c_str(), id == selected_object_id_)) {
        selected_object_id_ = id;
        selected_pattern_cell_index_ = 0;
      }
    }
    ImGui::EndCombo();
  }

  auto patterns_or = zelda3::CustomObjectManager::Get().GetTilePatterns();
  const zelda3::DungeonTilePatterns* active_patterns =
      (!room.ignore_tile_patterns_preview() && patterns_or.ok() && *patterns_or)
          ? patterns_or->get()
          : nullptr;
  auto grid_or = zelda3::ResolveObjectTilePattern(rom_, selected_object_id_,
                                                  active_patterns);
  if (!grid_or.ok()) {
    ImGui::TextColored(gui::GetWarningColor(), "%s",
                       std::string(grid_or.status().message()).c_str());
    return;
  }

  if (!grid_or->note.empty()) {
    ImGui::TextDisabled("%s", grid_or->note.c_str());
  }
  if (grid_or->read_only_non_bank00) {
    ImGui::TextColored(gui::GetWarningColor(),
                       "Some tiles lie outside bank-00 RoomDrawObjectData.");
  }

  const auto& cells = grid_or->cells;
  DrawPatternMatrixAndInspector(
      room, cells, grid_or->cols, grid_or->rows, grid_or->column_major,
      [&](size_t idx, uint16_t next_word) {
        if (idx < cells.size() && cells[idx].pc_address != 0) {
          live_pattern_word_overrides_[cells[idx].pc_address] = next_word;
          if (auto_live_preview_) {
            ApplyLiveTilePatternOverrides(room);
          }
        }
      },
      [&](size_t idx) {
        if (idx < cells.size() && cells[idx].pc_address != 0) {
          live_pattern_word_overrides_.erase(cells[idx].pc_address);
          if (live_pattern_word_overrides_.empty()) {
            ClearLiveTilePatternOverrides(room);
          } else if (auto_live_preview_) {
            ApplyLiveTilePatternOverrides(room);
          }
        }
      });
}

void DungeonWallKitStudioPanel::DrawStageAsmBar(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_CODE " Stage Tile-Pattern ASM");
  ImGui::Checkbox("Auto-Preview on Room Canvas##StageAsmAuto",
                  &auto_live_preview_);
  {
    gui::DisabledScope no_overrides(live_pattern_word_overrides_.empty());
    if (ImGui::SmallButton(ICON_MD_VISIBILITY " Preview Now##StageAsm")) {
      ApplyLiveTilePatternOverrides(room);
      pattern_status_ = absl::StrFormat(
          "Applied %zu live tile-pattern override(s) to Room $%03X.",
          live_pattern_word_overrides_.size(), room.id());
      pattern_status_is_error_ = false;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CLEAR " Clear Live Preview")) {
      ClearLiveTilePatternOverrides(room);
      pattern_status_ = "Cleared live tile-pattern overrides.";
      pattern_status_is_error_ = false;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy ASM")) {
      const std::string asm_text = zelda3::SerializeDungeonTilePatternsAsm(
          live_pattern_word_overrides_, "Staged from Yaze Draw-Pattern Studio");
      ImGui::SetClipboardText(asm_text.c_str());
      pattern_status_ =
          absl::StrFormat("Copied %zu override(s) as LoROM ASM to clipboard.",
                          live_pattern_word_overrides_.size());
      pattern_status_is_error_ = false;
    }
  }
  ImGui::SameLine();
  ImGui::Checkbox("ASM Preview", &show_staged_asm_preview_);

  if (show_staged_asm_preview_) {
    std::string preview_text =
        live_pattern_word_overrides_.empty()
            ? std::string(
                  "; Edit any Door or Object cell above to stage "
                  "bank-00 ASM overrides.")
            : zelda3::SerializeDungeonTilePatternsAsm(
                  live_pattern_word_overrides_,
                  "Staged from Yaze Draw-Pattern Studio");
    ImGui::InputTextMultiline("##StagedAsmPreviewText", preview_text.data(),
                              preview_text.size() + 1, ImVec2(-1.0f, 110.0f),
                              ImGuiInputTextFlags_ReadOnly);
  }

  ImGui::SetNextItemWidth(-130.0f);
  ImGui::InputTextWithHint(
      "##StagedAsmPath", "Target .asm path (e.g. house_walls.asm)...",
      staged_asm_path_buf_.data(), staged_asm_path_buf_.size());
  ImGui::SameLine();
  {
    gui::DisabledScope save_dis(live_pattern_word_overrides_.empty() ||
                                staged_asm_path_buf_[0] == '\0');
    if (ImGui::Button(ICON_MD_SAVE " Save / Merge ASM")) {
      const std::filesystem::path target_path(staged_asm_path_buf_.data());
      const absl::Status st = zelda3::SaveStagedDungeonTilePatterns(
          target_path, live_pattern_word_overrides_,
          "Staged from Yaze Draw-Pattern Studio");
      if (st.ok()) {
        zelda3::CustomObjectManager::Get().ReloadAll();
        overlay_room_id_ = -1;
        bool matches_project = false;
        if (project_ != nullptr && !project_->dungeon_tile_patterns.empty()) {
          std::error_code ec;
          const auto p_canon = std::filesystem::weakly_canonical(
              project_->GetAbsolutePath(project_->dungeon_tile_patterns), ec);
          const auto t_canon =
              std::filesystem::weakly_canonical(target_path, ec);
          matches_project = !ec && p_canon == t_canon;
        }
        if (matches_project) {
          ClearLiveTilePatternOverrides(room);
        } else {
          room.RenderRoomGraphics();
          if (on_preview_changed_) {
            on_preview_changed_(room.id());
          }
        }
        pattern_status_ = absl::StrFormat("Saved pattern overrides to %s.",
                                          target_path.filename().string());
        pattern_status_is_error_ = false;
      } else {
        pattern_status_ = std::string(st.message());
        pattern_status_is_error_ = true;
      }
    }
  }
}

void DungeonWallKitStudioPanel::DrawRoomTilePickerPopup(
    zelda3::Room& room, uint16_t cur_word,
    const std::function<void(uint16_t next_word)>& on_pick) {
  if (!ImGui::BeginPopup("##RoomTilePickerPopup")) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const int pal = (cur_word >> 10) & 7;

  ImGui::Text("Pick Room Tile (Slot %d, $%03X..$%03X):", tile_picker_slot_,
              tile_picker_slot_ * 64, tile_picker_slot_ * 64 + 63);
  for (int s = 0; s < 8; ++s) {
    if (s > 0)
      ImGui::SameLine();
    if (ImGui::SmallButton(absl::StrFormat("S%d", s).c_str())) {
      tile_picker_slot_ = s;
    }
  }
  ImGui::Separator();

  constexpr float kPickPx = 22.0f;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 base = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(16 * (kPickPx + 2), 4 * (kPickPx + 2)));
  const ImU32 sel_col = ImGui::GetColorU32(static_cast<ImVec4>(theme.accent));
  for (int tr = 0; tr < 4; ++tr) {
    for (int tc = 0; tc < 16; ++tc) {
      const uint16_t cid =
          static_cast<uint16_t>(tile_picker_slot_ * 64 + tr * 16 + tc);
      const ImVec2 p(base.x + tc * (kPickPx + 2), base.y + tr * (kPickPx + 2));
      const uint16_t sample_word =
          static_cast<uint16_t>(cid | ((pal & 7) << 10));
      DrawRoomTile8(dl, room, sample_word, p, kPickPx);
      if ((cur_word & 0x3FF) == cid) {
        dl->AddRect(p, ImVec2(p.x + kPickPx, p.y + kPickPx), sel_col, 0.0f,
                    2.0f, 0);
      }
      ImGui::SetCursorScreenPos(p);
      if (ImGui::InvisibleButton(absl::StrFormat("##PickT_%u", cid).c_str(),
                                 ImVec2(kPickPx, kPickPx))) {
        const uint16_t updated =
            static_cast<uint16_t>((cur_word & 0xFC00) | (cid & 0x3FF));
        if (on_pick) {
          on_pick(updated);
        }
        ImGui::CloseCurrentPopup();
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Tile $%03X", cid);
      }
    }
  }
  ImGui::EndPopup();
}

void DungeonWallKitStudioPanel::DrawStageKitTab(zelda3::Room& room) {
  (void)room;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_INVENTORY " Project Wall-Kit Inventory");
  if (ImGui::BeginTable("##StageInventorySummary", 2,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Category");
    ImGui::TableSetupColumn("Count / Binding");
    ImGui::TableHeadersRow();

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("Custom GFX Kits");
    ImGui::TableNextColumn();
    ImGui::Text("%zu kit(s)", dungeon_kit_asset_indices_.size());

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("Manifest Profiles");
    ImGui::TableNextColumn();
    ImGui::Text("%zu profile(s) · %zu group(s)", manifest_.profiles().size(),
                manifest_.entries().size());

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(".words.json Files");
    ImGui::TableNextColumn();
    ImGui::Text("%zu file(s)", discovered_words_files_.size());

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("Tile-Pattern ASM");
    ImGui::TableNextColumn();
    ImGui::TextDisabled(
        "%s", (project_ != nullptr && !project_->dungeon_tile_patterns.empty())
                  ? project_->dungeon_tile_patterns.c_str()
                  : "(none)");
    ImGui::EndTable();
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_ADD_BOX " Stage New Wall GFX Type");
  ImGui::TextWrapped(
      "Clones a template wall kit's 3BPP editable sheets + .words.json "
      "patterns and registers it in yaze_editable_manifest.json so you can "
      "manipulate tile patterns here and paint pixels in Graphics Editor.");

  ImGui::InputTextWithHint("New Kit ID", "e.g. goron_mines_timber",
                           stage_new_id_buf_.data(), stage_new_id_buf_.size());
  ImGui::InputTextWithHint("Display Label", "Optional human-readable name",
                           stage_label_buf_.data(), stage_label_buf_.size());

  const std::vector<std::string> template_ids = BuildStageTemplateIds();
  stage_template_index_ =
      std::clamp(stage_template_index_, 0,
                 std::max(0, static_cast<int>(template_ids.size()) - 1));

  if (ImGui::BeginCombo(
          "Base Template",
          template_ids[static_cast<size_t>(stage_template_index_)].c_str())) {
    for (size_t i = 0; i < template_ids.size(); ++i) {
      if (ImGui::Selectable(template_ids[i].c_str(),
                            static_cast<int>(i) == stage_template_index_)) {
        stage_template_index_ = static_cast<int>(i);
      }
    }
    ImGui::EndCombo();
  }

  ImGui::Checkbox("Register profile in wall_profiles.json",
                  &stage_register_profile_);
  if (stage_register_profile_) {
    ImGui::Checkbox(absl::StrFormat("Create room group for current Room $%03X",
                                    current_room_id_)
                        .c_str(),
                    &stage_assign_current_room_);
    if (stage_assign_current_room_ && current_room_id_ >= 0 &&
        manifest_.loaded() &&
        manifest_.kind() ==
            zelda3::DungeonStyleManifest::Kind::kWallProfileGroups) {
      if (const auto owned = manifest_.FindRoomAssignment(current_room_id_);
          owned.has_value()) {
        ImGui::TextColored(
            static_cast<ImVec4>(theme.warning),
            "Warning: Room $%03X is currently assigned to group '%s'.",
            current_room_id_, owned->group_or_style.c_str());
      }
    }
  }

  const std::string new_id(stage_new_id_buf_.data());
  const bool id_valid = IsSafeKitId(new_id);
  if (!new_id.empty() && !id_valid) {
    ImGui::TextColored(static_cast<ImVec4>(theme.error),
                       "ID must match [a-z][a-z0-9_]{1,47}");
  }

  const std::filesystem::path stager_script =
      bound_code_folder_.empty()
          ? std::filesystem::path()
          : (std::filesystem::path(bound_code_folder_) / "Scripts" /
             "Generate" / "stage_wall_kit.py");
  std::error_code ec;
  const bool has_stager = !stager_script.empty() &&
                          std::filesystem::is_regular_file(stager_script, ec) &&
                          !ec;

  {
    gui::DisabledScope dis(!id_valid || !has_stager || cli_task_active_);
    if (ImGui::Button(ICON_MD_ADD_CIRCLE " Stage New Wall GFX Type")) {
      (void)StageWallKit();
    }
  }
  if (!has_stager) {
    ImGui::TextDisabled(
        "Requires Scripts/Generate/stage_wall_kit.py inside project "
        "code_folder.");
  }

  if (!stage_status_.empty()) {
    ImGui::Spacing();
    ImGui::TextColored(stage_status_is_error_
                           ? static_cast<ImVec4>(theme.error)
                           : static_cast<ImVec4>(theme.success),
                       "%s", stage_status_.c_str());
  }
}

// ---------------------------------------------------------------------------
// Kit gallery and try-on. Everything here is preview-only: it sets render
// overrides on the Room and never writes the ROM, the project or save state.
// ---------------------------------------------------------------------------

namespace {

constexpr char kKitPalettesLabel[] = "Kit palettes (as authored)";

// Puts the room back on the wall words it showed before a try-on.
void RestoreWallMode(zelda3::Room& room, zelda3::Room::WallKitPreviewMode mode,
                     uint8_t forced_id,
                     const zelda3::DungeonWallWordsFile& live_words) {
  using Mode = zelda3::Room::WallKitPreviewMode;
  if (mode == Mode::kCustomProfile && live_words.loaded()) {
    zelda3::CompiledWallProfile preview;
    if (const auto& active = room.compiled_wall_profile(); active.has_value()) {
      preview = *active;
    }
    preview.class_words = live_words.classes();
    room.SetCustomWallProfilePreview(std::move(preview));
    return;
  }
  room.SetWallKitPreviewMode(mode == Mode::kCustomProfile ? Mode::kAuto : mode,
                             forced_id);
}

}  // namespace

DungeonWallKitStudioPanel::KitGalleryEntry&
DungeonWallKitStudioPanel::GalleryEntry(size_t asset_index) {
  auto [it, inserted] = kit_gallery_.try_emplace(asset_index);
  if (inserted && custom_gfx_manifest_.has_value() &&
      asset_index < custom_gfx_manifest_->assets.size()) {
    auto loaded = core::LoadWallKitPreviewSource(
        *custom_gfx_manifest_, custom_gfx_manifest_->assets[asset_index]);
    if (loaded.ok()) {
      it->second.source = std::move(*loaded);
    } else {
      it->second.load_error = std::string(loaded.status().message());
    }
  }
  return it->second;
}

void DungeonWallKitStudioPanel::ClearKitGallery() {
  if (try_on_asset_.has_value() && rooms_ != nullptr) {
    if (auto* room = rooms_->GetIfMaterialized(try_on_room_id_)) {
      StopKitTryOn(*room);
    }
  }
  try_on_asset_.reset();
  try_on_room_id_ = -1;
  kit_gallery_.clear();
  if (kit_thumb_cache_) {
    kit_thumb_cache_->Clear();
  }
}

void DungeonWallKitStudioPanel::DrawKitGallery(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_LAYERS " Wall Kit Gallery");
  if (!custom_gfx_manifest_.has_value() || dungeon_kit_asset_indices_.empty()) {
    ImGui::TextDisabled(
        "No 'dungeon_kits' assets in "
        "Data/graphics/yaze_editable_manifest.json.");
    return;
  }

  ImGui::SetNextItemWidth(180.0f);
  ImGui::InputTextWithHint("##KitFilter", "Filter kits...",
                           kit_filter_buf_.data(), kit_filter_buf_.size());
  ImGui::SameLine();
  int f_val = static_cast<int>(kit_gallery_filter_);
  static constexpr std::array<std::pair<KitGalleryFilter, const char*>, 4>
      kFilterLabels = {{{KitGalleryFilter::kAll, "All"},
                        {KitGalleryFilter::kInUse, "In Use"},
                        {KitGalleryFilter::kHasWords, "Has Words"},
                        {KitGalleryFilter::kUnassigned, "Unused"}}};
  for (size_t i = 0; i < kFilterLabels.size(); ++i) {
    if (i > 0) {
      ImGui::SameLine();
    }
    if (ImGui::RadioButton(kFilterLabels[i].second, &f_val,
                           static_cast<int>(kFilterLabels[i].first))) {
      kit_gallery_filter_ = kFilterLabels[i].first;
    }
  }

  const std::string filter_lower =
      absl::AsciiStrToLower(kit_filter_buf_.data());
  std::vector<size_t> visible_indices;
  visible_indices.reserve(dungeon_kit_asset_indices_.size());
  for (size_t idx : dungeon_kit_asset_indices_) {
    const auto& asset = custom_gfx_manifest_->assets[idx];
    if (!filter_lower.empty()) {
      const bool match_id =
          absl::StrContains(absl::AsciiStrToLower(asset.id), filter_lower);
      const bool match_label =
          absl::StrContains(absl::AsciiStrToLower(asset.label), filter_lower);
      if (!match_id && !match_label) {
        continue;
      }
    }
    KitGalleryEntry& entry = GalleryEntry(idx);
    const zelda3::WallKitUsage usage = zelda3::FindWallKitUsage(
        asset.id, manifest_, WordsFileStemForAsset(idx));
    const bool has_words =
        entry.source.has_value() && entry.source->words_file.has_value();
    if (kit_gallery_filter_ == KitGalleryFilter::kInUse && !usage.used()) {
      continue;
    }
    if (kit_gallery_filter_ == KitGalleryFilter::kHasWords && !has_words) {
      continue;
    }
    if (kit_gallery_filter_ == KitGalleryFilter::kUnassigned && usage.used()) {
      continue;
    }
    visible_indices.push_back(idx);
  }

  ImGui::TextDisabled(
      "%zu / %zu kit(s) shown. Try on previews on room $%03X without saving.",
      visible_indices.size(), dungeon_kit_asset_indices_.size(), room.id());

  if (visible_indices.empty()) {
    ImGui::TextDisabled("No wall kits match the current filter.");
    return;
  }

  kit_thumb_cache_->BeginFrame();
  const float avail = ImGui::GetContentRegionAvail().x;
  const int columns = std::clamp(static_cast<int>(avail / 210.0f), 1, 4);
  if (ImGui::BeginTable("##KitGallery", columns,
                        ImGuiTableFlags_Borders |
                            ImGuiTableFlags_SizingStretchSame |
                            ImGuiTableFlags_PadOuterX)) {
    for (size_t idx : visible_indices) {
      ImGui::TableNextColumn();
      DrawKitCard(room, idx, ImGui::GetContentRegionAvail().x);
    }
    ImGui::EndTable();
  }
}

void DungeonWallKitStudioPanel::DrawKitCard(zelda3::Room& room,
                                            size_t asset_index, float width) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const auto& asset = custom_gfx_manifest_->assets[asset_index];
  KitGalleryEntry& entry = GalleryEntry(asset_index);
  const bool trying = try_on_asset_ == asset_index;
  gui::IdScope card_scope(asset.id.c_str());

  // Thumbnails: up to three pages stacked, each with its own palette file.
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const float thumb_w = std::max(64.0f, width);
  const size_t shown_pages = std::min<size_t>(asset.pages.size(), 3);
  const ImVec2 thumbs_min = ImGui::GetCursorScreenPos();
  for (size_t page = 0; page < shown_pages; ++page) {
    const CustomGfxPagePreview* preview =
        kit_thumb_cache_->GetOrLoad(*custom_gfx_manifest_, asset, page);
    float aspect = 0.25f;  // one 128x32 room sheet
    if (preview != nullptr && preview->width > 0 && preview->height > 0) {
      aspect = static_cast<float>(preview->height) /
               static_cast<float>(preview->width);
    }
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 max(min.x + thumb_w, min.y + thumb_w * aspect);
    DrawCheckerboardBackdrop(draw, min, max);
    DrawCustomPageThumbnail(draw, preview, min, max);
    ImGui::Dummy(ImVec2(thumb_w, max.y - min.y));
    if (ImGui::IsItemHovered()) {
      const std::string label =
          page < asset.pages.size() && !asset.pages[page].label.empty()
              ? asset.pages[page].label
              : absl::StrFormat("Page %zu", page + 1);
      if (preview != nullptr && preview->failed) {
        ImGui::SetTooltip("%s\n%s", label.c_str(), preview->error.c_str());
      } else {
        ImGui::SetTooltip("%s", label.c_str());
      }
    }
  }
  if (trying && shown_pages > 0) {
    draw->AddRect(
        thumbs_min, ImVec2(thumbs_min.x + thumb_w, ImGui::GetItemRectMax().y),
        ImGui::GetColorU32(static_cast<ImVec4>(theme.accent)), 0.0f, 2.0f);
  }

  ImGui::TextWrapped(
      "%s", asset.label.empty() ? asset.id.c_str() : asset.label.c_str());
  const size_t palette_count =
      entry.source.has_value() ? entry.source->palette_files.size() : 0;
  ImGui::TextDisabled("%s  |  %zu page(s)  |  %zu palette(s)", asset.id.c_str(),
                      asset.pages.size(), palette_count);

  const zelda3::WallKitUsage usage = zelda3::FindWallKitUsage(
      asset.id, manifest_, WordsFileStemForAsset(asset_index));
  const bool used_here = std::find(usage.rooms.begin(), usage.rooms.end(),
                                   room.id()) != usage.rooms.end();
  if (used_here) {
    ImGui::TextColored(gui::GetSuccessColor(),
                       ICON_MD_CHECK_CIRCLE " Room $%03X uses this kit",
                       room.id());
  }
  const std::string usage_text = zelda3::FormatWallKitUsage(usage);
  if (usage.used()) {
    ImGui::TextWrapped(ICON_MD_PLACE " %s", usage_text.c_str());
  } else {
    ImGui::TextDisabled(ICON_MD_PLACE " %s", usage_text.c_str());
  }

  if (!entry.load_error.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "Cannot preview: %s",
                       entry.load_error.c_str());
  } else if (entry.source.has_value() && !entry.source->words_file) {
    ImGui::TextColored(gui::GetWarningColor(), ICON_MD_INFO
                       " No words file: try-on keeps the room's "
                       "current wall words.");
  }

  const bool can_try = entry.source.has_value() && !entry.source->pages.empty();
  if (trying) {
    if (ImGui::SmallButton(ICON_MD_STOP " Stop preview")) {
      StopKitTryOn(room);
    }
  } else {
    {
      gui::DisabledScope try_dis(!can_try);
      if (ImGui::SmallButton(ICON_MD_VISIBILITY " Try on")) {
        StartKitTryOn(room, asset_index);
      }
    }
    if (!can_try && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", entry.load_error.empty()
                                  ? "This kit has no graphics pages."
                                  : entry.load_error.c_str());
    }
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("Open")) {
    if (auto* bus = ContentRegistry::Context::event_bus()) {
      bus->Publish(JumpToCustomSheetRequestEvent::Create(asset.id));
    }
  }
  if (!asset.pages.empty()) {
    ImGui::SameLine();
    if (ImGui::SmallButton("Edit Pg 1")) {
      if (auto* bus = ContentRegistry::Context::event_bus()) {
        bus->Publish(
            JumpToCustomSheetRequestEvent::Create(asset.id, size_t{0}, true));
      }
    }
  }
  if (manifest_.loaded() &&
      manifest_.kind() ==
          zelda3::DungeonStyleManifest::Kind::kWallProfileGroups &&
      !used_here) {
    const std::string words_rel =
        (entry.source.has_value() && entry.source->words_file.has_value())
            ? entry.source->words_file->filename().string()
            : std::string();
    const bool can_assign = usage.profile.has_value() || !words_rel.empty();
    gui::DisabledScope assign_dis(!can_assign);
    const char* btn_lbl = usage.groups.empty() && usage.profile.has_value()
                              ? ICON_MD_LINK " Bind Room"
                              : ICON_MD_ADD_LINK " Assign Room";
    if (ImGui::SmallButton(btn_lbl)) {
      const auto st = AssignKitOrProfileToRoom(
          room.id(), asset.id,
          usage.profile.has_value() ? usage.profile->name : std::string_view{},
          words_rel);
      if (!st.ok()) {
        manifest_status_ = std::string(st.message());
        manifest_status_is_error_ = true;
      }
    }
  }
  if (entry.source.has_value() && entry.source->words_file.has_value()) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_GRID_VIEW " Edit Words")) {
      LoadWordsFilePath(*entry.source->words_file);
      pattern_target_ = PatternStudioTarget::kWalls;
    }
  }
}

void DungeonWallKitStudioPanel::StartKitTryOn(zelda3::Room& room,
                                              size_t asset_index) {
  if (try_on_asset_.has_value() && try_on_room_id_ != room.id()) {
    if (auto* old_room = rooms_ != nullptr
                             ? rooms_->GetIfMaterialized(try_on_room_id_)
                             : nullptr) {
      StopKitTryOn(*old_room);
    }
    try_on_asset_.reset();
  }
  if (!try_on_asset_.has_value()) {
    try_on_prior_mode_ = room.wall_kit_preview_mode();
    try_on_prior_forced_id_ = room.forced_wall_kit_profile_id();
  }
  try_on_asset_ = asset_index;
  try_on_room_id_ = room.id();
  try_on_variant_ = -1;
  ApplyKitTryOn(room);
}

void DungeonWallKitStudioPanel::ApplyKitTryOn(zelda3::Room& room) {
  if (!try_on_asset_.has_value()) {
    return;
  }
  KitGalleryEntry& entry = GalleryEntry(*try_on_asset_);
  if (!entry.source.has_value()) {
    edit_status_ = absl::StrCat("Kit preview failed: ", entry.load_error);
    edit_status_is_error_ = true;
    StopKitTryOn(room);
    return;
  }
  const core::WallKitPreviewSource& source = *entry.source;

  std::optional<std::array<uint16_t, 16>> variant;
  std::string variant_name;
  if (try_on_variant_ >= 0 &&
      static_cast<size_t>(try_on_variant_) < source.palette_files.size()) {
    const auto& file = source.palette_files[try_on_variant_];
    variant = file.words;
    variant_name = file.name;
  }

  const auto blocks = room.blocks();
  zelda3::WallKitRoomPreview preview = zelda3::BuildWallKitRoomPreview(
      source.pages, std::span<const uint8_t>(blocks.data(), blocks.size()),
      [&room](int slot) { return room.BackgroundPaletteOffset(slot); }, variant,
      variant_name);

  try_on_notes_ = std::move(preview.notes);
  try_on_notes_.insert(try_on_notes_.end(), source.warnings.begin(),
                       source.warnings.end());
  room.SetGraphicsSheetOverrides(std::move(preview.sheet_overrides));
  room.SetBackgroundPaletteOverrides(std::move(preview.palette_overrides));

  try_on_words_applied_ = false;
  if (source.words_file.has_value()) {
    auto words = zelda3::DungeonWallWordsFile::LoadFromFile(*source.words_file);
    if (words.ok() && words->loaded()) {
      zelda3::CompiledWallProfile profile;
      if (const auto& active = room.compiled_wall_profile();
          active.has_value()) {
        profile = *active;
      }
      profile.class_words = words->classes();
      room.SetCustomWallProfilePreview(std::move(profile));
      try_on_words_applied_ = true;
    } else {
      try_on_notes_.push_back(absl::StrCat(
          "Words file not used: ", source.words_file->filename().string(),
          words.ok() ? " is empty"
                     : absl::StrCat(" (", words.status().message(), ")")));
    }
  }
  if (!try_on_words_applied_) {
    RestoreWallMode(room, try_on_prior_mode_, try_on_prior_forced_id_,
                    words_file_);
  }

  room.LoadRoomGraphics();
  room.RenderRoomGraphics();
  if (on_preview_changed_) {
    on_preview_changed_(room.id());
  }
}

void DungeonWallKitStudioPanel::StopKitTryOn(zelda3::Room& room) {
  room.SetGraphicsSheetOverrides({});
  room.SetBackgroundPaletteOverrides({});
  RestoreWallMode(room, try_on_prior_mode_, try_on_prior_forced_id_,
                  words_file_);
  try_on_asset_.reset();
  try_on_room_id_ = -1;
  try_on_variant_ = -1;
  try_on_words_applied_ = false;
  try_on_notes_.clear();
  room.LoadRoomGraphics();
  room.RenderRoomGraphics();
  if (on_preview_changed_) {
    on_preview_changed_(room.id());
  }
}

void DungeonWallKitStudioPanel::DrawKitTryOnBanner(zelda3::Room& room) {
  if (!try_on_asset_.has_value() || try_on_room_id_ != room.id() ||
      !custom_gfx_manifest_.has_value() ||
      *try_on_asset_ >= custom_gfx_manifest_->assets.size()) {
    return;
  }
  const auto& asset = custom_gfx_manifest_->assets[*try_on_asset_];
  KitGalleryEntry& entry = GalleryEntry(*try_on_asset_);
  gui::IdScope banner_scope("##KitTryOnBanner");

  ImGui::Separator();
  ImGui::TextColored(
      gui::GetInfoColor(),
      ICON_MD_VISIBILITY
      " Trying kit '%s' on room $%03X. "
      "Preview only; nothing is saved.",
      asset.label.empty() ? asset.id.c_str() : asset.label.c_str(), room.id());
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_CLOSE " Stop preview")) {
    StopKitTryOn(room);
    return;
  }
  if (manifest_.loaded() &&
      manifest_.kind() ==
          zelda3::DungeonStyleManifest::Kind::kWallProfileGroups) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_ADD_LINK " Assign to Room")) {
      const std::string words_rel =
          (entry.source.has_value() && entry.source->words_file.has_value())
              ? entry.source->words_file->filename().string()
              : std::string();
      const auto st = AssignKitOrProfileToRoom(room.id(), asset.id,
                                               std::string_view{}, words_rel);
      if (!st.ok()) {
        edit_status_ = std::string(st.message());
        edit_status_is_error_ = true;
      }
    }
  }
  if (entry.source.has_value() && entry.source->words_file.has_value()) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_GRID_VIEW " Edit Words##Banner")) {
      LoadWordsFilePath(*entry.source->words_file);
      pattern_target_ = PatternStudioTarget::kWalls;
    }
  }
  if (manifest_.dirty() && manifest_path_buf_[0] != '\0') {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_SAVE " Save Manifest*")) {
      const auto st = manifest_.SaveToFile(
          std::filesystem::path(manifest_path_buf_.data()));
      if (st.ok()) {
        manifest_.ClearDirty();
        manifest_status_ = "Saved manifest JSON cleanly.";
        manifest_status_is_error_ = false;
      } else {
        manifest_status_ = std::string(st.message());
        manifest_status_is_error_ = true;
      }
    }
  }
  if (HasRebuildScript()) {
    ImGui::SameLine();
    gui::DisabledScope busy(cli_task_active_);
    if (ImGui::SmallButton(ICON_MD_BUILD " Rebuild##Banner")) {
      (void)RebuildProfiles();
    }
  }

  if (entry.source.has_value() && !entry.source->palette_files.empty()) {
    const auto& files = entry.source->palette_files;
    const bool kit_default =
        try_on_variant_ < 0 ||
        static_cast<size_t>(try_on_variant_) >= files.size();
    const std::string current = kit_default ? std::string(kKitPalettesLabel)
                                            : files[try_on_variant_].name;
    bool changed = false;
    ImGui::SetNextItemWidth(240.0f);
    if (ImGui::BeginCombo("Wall palette", current.c_str())) {
      if (ImGui::Selectable(kKitPalettesLabel, kit_default)) {
        changed = try_on_variant_ != -1;
        try_on_variant_ = -1;
      }
      for (size_t i = 0; i < files.size(); ++i) {
        const std::string label =
            files[i].row.has_value()
                ? absl::StrFormat("%s  (row %d)", files[i].name, *files[i].row)
                : files[i].name;
        if (ImGui::Selectable(label.c_str(),
                              static_cast<int>(i) == try_on_variant_)) {
          changed = try_on_variant_ != static_cast<int>(i);
          try_on_variant_ = static_cast<int>(i);
        }
      }
      ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Recolours the kit's wall pages with another .pal file from the "
          "kit folder.");
    }
    if (changed) {
      ApplyKitTryOn(room);
    }
  }

  if (try_on_words_applied_) {
    ImGui::TextDisabled("Wall words: kit file %s",
                        entry.source->words_file->filename().string().c_str());
  } else {
    ImGui::TextDisabled(
        "Wall words: the room's current profile (kit has no words file)");
  }
  for (const auto& note : try_on_notes_) {
    ImGui::TextDisabled("- %s", note.c_str());
  }
}

void DungeonWallKitStudioPanel::RefreshOverlayInfo(const zelda3::Room& room) {
  auto patterns = zelda3::CustomObjectManager::Get().GetTilePatterns();
  const void* source =
      patterns.ok() ? static_cast<const void*>(patterns->get()) : nullptr;
  const size_t object_count = room.GetTileObjects().size();
  if (room.id() == overlay_room_id_ && source == overlay_source_ &&
      object_count == overlay_object_count_) {
    return;
  }
  overlay_room_id_ = room.id();
  overlay_source_ = source;
  overlay_object_count_ = object_count;
  overlay_changed_objects_.clear();
  overlay_file_name_.clear();
  overlay_error_.clear();
  if (!patterns.ok()) {
    overlay_error_ = std::string(patterns.status().message());
    return;
  }
  if (*patterns == nullptr || rom_ == nullptr) {
    return;
  }
  const zelda3::DungeonTilePatterns& overlay = **patterns;
  overlay_file_name_ =
      std::filesystem::path(overlay.source_path).filename().string();
  std::vector<int> ids;
  ids.reserve(object_count);
  for (const auto& object : room.GetTileObjects()) {
    ids.push_back(object.id_);
  }
  overlay_changed_objects_ =
      zelda3::FindTilePatternChangedObjects(rom_, overlay, ids);
}

void DungeonWallKitStudioPanel::DrawOverlayBadge(zelda3::Room& room) {
  RefreshOverlayInfo(room);
  if (!overlay_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(),
                       ICON_MD_LAYERS " Tile-pattern overlay unreadable: %s",
                       overlay_error_.c_str());
    return;
  }
  if (overlay_changed_objects_.empty()) {
    return;
  }
  ImGui::TextColored(gui::GetWarningColor(),
                     ICON_MD_LAYERS " wall tiles overridden by %s",
                     overlay_file_name_.c_str());
  if (ImGui::IsItemHovered()) {
    std::string ids;
    for (int id : overlay_changed_objects_) {
      absl::StrAppend(&ids, ids.empty() ? "" : " ",
                      absl::StrFormat("$%03X", id));
    }
    ImGui::SetTooltip(
        "The project's dungeon_tile_patterns file changes the tiles of %zu "
        "object type(s) in this room:\n%s",
        overlay_changed_objects_.size(), ids.c_str());
  }
  ImGui::SameLine();
  bool ignore = room.ignore_tile_patterns_preview();
  if (ImGui::Checkbox("Preview without overlay", &ignore)) {
    room.SetIgnoreTilePatternsPreview(ignore);
    room.RenderRoomGraphics();
    if (on_preview_changed_) {
      on_preview_changed_(room.id());
    }
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Preview only. Draws this room from ROM tile data alone; the overlay "
        "file and the ROM are unchanged.");
  }
}

void DungeonWallKitStudioPanel::DrawIntegrityTab(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  // --- Section 1: Staircase Destination & Reciprocity Audit ---
  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_STAIRS " Staircase Destinations & Reciprocity");
  ImGui::TextDisabled(
      "Stair objects in room: %d  |  Configured slots: %d/4  |  "
      "Warnings: %d",
      stair_audit_.stair_object_count, stair_audit_.configured_count,
      stair_audit_.warning_count);

  if (ImGui::BeginTable("##StairAuditTable", 4,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed, 44.0f);
    ImGui::TableSetupColumn("Dest", ImGuiTableColumnFlags_WidthFixed, 56.0f);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 118.0f);
    ImGui::TableHeadersRow();

    for (const auto& slot : stair_audit_.slots) {
      gui::IdScope row_id(slot.slot_index);
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::Text("S%d (P%u)", slot.slot_index + 1, slot.plane);

      ImGui::TableSetColumnIndex(1);
      if (slot.is_configured) {
        ImGui::Text("$%03X", slot.destination_room);
      } else {
        ImGui::TextDisabled("--");
      }

      ImGui::TableSetColumnIndex(2);
      if (!slot.is_configured) {
        ImGui::TextDisabled("%s", slot.note.c_str());
      } else if (slot.is_reciprocal) {
        ImGui::TextColored(static_cast<ImVec4>(theme.success),
                           ICON_MD_CHECK_CIRCLE " %s", slot.note.c_str());
      } else {
        ImGui::TextColored(static_cast<ImVec4>(theme.error),
                           ICON_MD_WARNING " %s", slot.note.c_str());
      }

      ImGui::TableSetColumnIndex(3);
      if (slot.is_configured && slot.destination_valid && on_jump_to_room_) {
        if (ImGui::SmallButton("Jump")) {
          on_jump_to_room_(slot.destination_room);
        }
      }
      if (slot.suggested_return_room.has_value() && on_metadata_edit_) {
        if (slot.is_configured && slot.destination_valid && on_jump_to_room_) {
          ImGui::SameLine();
        }
        const std::string fix_label =
            absl::StrFormat("Fix->$%03X", *slot.suggested_return_room);
        if (ImGui::SmallButton(fix_label.c_str())) {
          const int raw_byte = (*slot.suggested_return_room) & 0xFF;
          const auto st = on_metadata_edit_(
              current_room_id_, {.field = RoomMetadataField::kStaircaseRoom,
                                 .value = raw_byte,
                                 .index = slot.slot_index});
          if (st.ok()) {
            edit_status_ = absl::StrFormat(
                "Updated Stair %d on Room $%03X -> $%03X (Undo available).",
                slot.slot_index + 1, current_room_id_,
                *slot.suggested_return_room);
            edit_status_is_error_ = false;
            audit_dirty_ = true;
          } else {
            edit_status_ = std::string(st.message());
            edit_status_is_error_ = true;
          }
        }
      }
    }
    ImGui::EndTable();
  }

  if (!stair_audit_.incoming_stair_rooms.empty()) {
    ImGui::TextUnformatted("Incoming stairs from:");
    for (size_t i = 0; i < stair_audit_.incoming_stair_rooms.size(); ++i) {
      if (i > 0) {
        ImGui::SameLine();
      }
      const int src_room = stair_audit_.incoming_stair_rooms[i];
      const std::string btn = absl::StrFormat("$%03X", src_room);
      if (ImGui::SmallButton(btn.c_str()) && on_jump_to_room_) {
        on_jump_to_room_(src_room);
      }
    }
  } else {
    ImGui::TextDisabled("No other rooms point a staircase into $%03X.",
                        current_room_id_);
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_REPORT_PROBLEM " Pit & Holewarp Audit");
  ImVec4 pit_color = static_cast<ImVec4>(theme.text_secondary);
  const char* pit_icon = ICON_MD_INFO;
  switch (pit_audit_.classification) {
    case zelda3::RoomPitClassification::kNoPits:
      pit_color = static_cast<ImVec4>(theme.text_secondary);
      pit_icon = ICON_MD_CHECK;
      break;
    case zelda3::RoomPitClassification::kDamageReset:
    case zelda3::RoomPitClassification::kHolewarpValid:
      pit_color = static_cast<ImVec4>(theme.success);
      pit_icon = ICON_MD_CHECK_CIRCLE;
      break;
    case zelda3::RoomPitClassification::kHolewarpRisk:
      pit_color = static_cast<ImVec4>(theme.error);
      pit_icon = ICON_MD_ERROR;
      break;
  }
  ImGui::TextColored(pit_color, "%s %s", pit_icon, pit_audit_.summary.c_str());
  if (pit_audit_.classification ==
          zelda3::RoomPitClassification::kHolewarpValid &&
      on_jump_to_room_) {
    ImGui::SameLine();
    if (ImGui::SmallButton("Jump Holewarp")) {
      on_jump_to_room_(pit_audit_.holewarp_destination_room);
    }
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_GRID_ON " Custom Collision");
  ImGui::Text("Custom collision overrides in room: %d tile(s)",
              custom_collision_count_);
  if (canvas_viewer_ != nullptr) {
    bool show_col = canvas_viewer_->show_custom_collision_overlay();
    if (ImGui::Checkbox("Show Custom Collision Overlay on Canvas", &show_col)) {
      canvas_viewer_->set_show_custom_collision_overlay(show_col);
    }
  } else {
    ImGui::TextDisabled("Open room canvas to toggle custom collision overlay.");
  }
  (void)room;
}

}  // namespace yaze::editor
