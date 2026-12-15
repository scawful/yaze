#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_project_wall_kit_controls.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/registry/content_registry.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_color.h"
#include "app/gui/core/color.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "util/file_util.h"
#include "util/hex.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/door_frame_word.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/game_tilemap_comparison.h"
#include "zelda3/dungeon/room_census.h"
#include "zelda3/dungeon/room_links.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

constexpr char kSavePatternPopupId[] =
    "Save pattern?##WallKitStudioSavePattern";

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
  const auto& palette = room.rendered_palette();
  for (int i = 1; i < 16; ++i) {
    const size_t index = pal_row * 16 + i;
    if (index < palette.size()) {
      const auto color = palette[index];
      out[i] = ImColor(color.r, color.g, color.b);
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

DungeonWallKitStudioPanel::~DungeonWallKitStudioPanel() {
  RetireGalleryBitmaps();
}

void DungeonWallKitStudioPanel::OnClose() {
  EndPlacedPreview();
  if (rooms_ != nullptr) {
    if (try_on_item_.has_value()) {
      if (auto* room = rooms_->GetIfMaterialized(try_on_room_id_)) {
        StopKitTryOn(*room);
      }
    }
    if (!live_pattern_word_overrides_.empty() && live_pattern_room_id_ >= 0) {
      if (auto* room = rooms_->GetIfMaterialized(live_pattern_room_id_)) {
        ClearLiveTilePatternOverrides(*room);
      }
    }
    if (kit_palette_live_preview_room_id_ >= 0 && kit_palette_dirty_) {
      ClearLiveKitPalettePreview(
          rooms_->GetIfMaterialized(kit_palette_live_preview_room_id_));
    }
  } else if (kit_palette_dirty_) {
    ClearLiveKitPalettePreview(nullptr);
  }
  try_on_item_.reset();
  try_on_room_id_ = -1;
  try_on_prior_custom_profile_.reset();
  try_on_prior_fallback_.reset();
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
  if (code_folder != bound_code_folder_) {
    EndPlacedPreview();
    placed_.reset();
    kit_palette_edit_.reset();
  }
  bound_code_folder_ = code_folder;
  ClearKitGallery();
  discovered_manifests_.clear();
  selected_manifest_index_ = -1;
  discovered_words_files_.clear();
  selected_words_index_ = -1;
  custom_gfx_manifest_.reset();
  project_wall_kit_resolver_.reset();
  dungeon_kit_asset_indices_.clear();
  gallery_items_.clear();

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

    auto resolver_or = zelda3::ProjectWallKitResolver::LoadFromCodeFolder(root);
    if (resolver_or.ok() && resolver_or->has_value()) {
      project_wall_kit_resolver_ = std::move(**resolver_or);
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

  BuildGalleryItems();
  kit_palette_room_id_ = -1;
  if (!kit_palette_dirty_ && !selected_palette_kit_id_.empty()) {
    (void)LoadKitPaletteById(selected_palette_kit_id_);
  }
}

void DungeonWallKitStudioPanel::BuildGalleryItems() {
  gallery_items_.clear();
  std::set<std::string> covered_kits;
  std::set<std::string> covered_profiles;

  auto match_resolver_kit = [&](std::string_view asset_id) -> std::string {
    if (!project_wall_kit_resolver_.has_value() || asset_id.empty()) {
      return {};
    }
    if (project_wall_kit_resolver_->HasKit(asset_id)) {
      return std::string(asset_id);
    }
    const auto kits = project_wall_kit_resolver_->ListKits();
    for (const auto& kit : kits) {
      if (asset_id.size() > kit.size() &&
          asset_id.compare(asset_id.size() - kit.size(), kit.size(), kit) ==
              0 &&
          asset_id[asset_id.size() - kit.size() - 1] == '_') {
        return kit;
      }
    }
    return {};
  };

  if (custom_gfx_manifest_.has_value()) {
    for (size_t idx : dungeon_kit_asset_indices_) {
      const auto& asset = custom_gfx_manifest_->assets[idx];
      GalleryKitItem item;
      item.id = asset.id;
      item.label = asset.label.empty() ? asset.id : asset.label;
      item.asset_index = idx;
      if (project_wall_kit_resolver_.has_value()) {
        item.kit_name = asset.wall_kit_name.empty()
                            ? match_resolver_kit(asset.id)
                            : asset.wall_kit_name;
        if (!item.kit_name.empty()) {
          item.profile_name =
              project_wall_kit_resolver_->ProfileNameForKit(item.kit_name);
          item.from_resolver = true;
          covered_kits.insert(item.kit_name);
        } else if (project_wall_kit_resolver_->HasProfile(asset.id)) {
          item.profile_name = asset.id;
          item.kit_name =
              project_wall_kit_resolver_->KitNameForProfile(asset.id);
          item.from_resolver = true;
        }
        if (!item.profile_name.empty()) {
          covered_profiles.insert(item.profile_name);
        }
      }
      gallery_items_.push_back(std::move(item));
    }
  }

  if (project_wall_kit_resolver_.has_value()) {
    for (const auto& kit_id : project_wall_kit_resolver_->ListKits()) {
      if (covered_kits.count(kit_id) != 0) {
        continue;
      }
      GalleryKitItem item;
      item.id = kit_id;
      item.label = kit_id;
      item.kit_name = kit_id;
      item.profile_name = project_wall_kit_resolver_->ProfileNameForKit(kit_id);
      item.from_resolver = true;
      covered_kits.insert(kit_id);
      if (!item.profile_name.empty()) {
        covered_profiles.insert(item.profile_name);
      }
      gallery_items_.push_back(std::move(item));
    }
    for (const auto& profile_name :
         project_wall_kit_resolver_->ListProfiles()) {
      if (covered_profiles.count(profile_name) != 0) {
        continue;
      }
      const std::string kit_name =
          project_wall_kit_resolver_->KitNameForProfile(profile_name);
      if (!kit_name.empty() && covered_kits.count(kit_name) != 0) {
        continue;
      }
      GalleryKitItem item;
      item.id = profile_name;
      item.label = profile_name;
      item.profile_name = profile_name;
      item.kit_name = kit_name;
      item.from_resolver = true;
      covered_profiles.insert(profile_name);
      if (!kit_name.empty()) {
        covered_kits.insert(kit_name);
      }
      gallery_items_.push_back(std::move(item));
    }
  }
}

void DungeonWallKitStudioPanel::RetireGalleryBitmaps() {
  for (auto& [_, entry] : kit_gallery_) {
    gfx::Arena::Get().RetireBitmap(entry.corner_bitmap);
    for (auto& bmp : entry.sheet_bitmaps) {
      gfx::Arena::Get().RetireBitmap(bmp);
    }
    entry.sheet_bitmaps.clear();
    entry.sheet_bitmaps_built = false;
  }
}

void DungeonWallKitStudioPanel::InvalidateKitProfileCache() {
  for (auto& [_, entry] : kit_gallery_) {
    entry.profile_attempted = false;
    entry.resolved_profile.reset();
    entry.profile_load_error.clear();
    entry.corner_room_id = -1;
    gfx::Arena::Get().RetireBitmap(entry.corner_bitmap);
    for (auto& bmp : entry.sheet_bitmaps) {
      gfx::Arena::Get().RetireBitmap(bmp);
    }
    entry.sheet_bitmaps.clear();
    entry.sheet_bitmaps_built = false;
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
    if (kit_palette_edit_ && kit_palette_edit_->publishing) {
      kit_palette_edit_->publishing = false;
      edit_status_ = msg;
      edit_status_is_error_ = !ok;
      if (ok) {
        kit_palette_edit_.reset();
        ClearKitGallery();
        if (auto resolver = zelda3::ProjectWallKitResolver::LoadFromCodeFolder(
                bound_code_folder_);
            resolver.ok()) {
          project_wall_kit_resolver_ = std::move(*resolver);
        }
      }
    }
    stage_status_ = msg;
    stage_status_is_error_ = !ok;
    pattern_status_ = msg;
    pattern_status_is_error_ = !ok;
    kit_palette_status_ = msg;
    kit_palette_status_is_error_ = !ok;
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

zelda3::RoomStairSlotUsesResolution
DungeonWallKitStudioPanel::LookupRoomStairSlotUsesForAudit(
    int room_id, const std::set<uint8_t>& warp_tags) {
  const int room_count = rooms_
                             ? static_cast<int>(rooms_->size())
                             : (rom_ && rom_->is_loaded()
                                    ? zelda3::ResolveRoomCount(rom_->vector())
                                    : zelda3::kNumberOfRooms);
  if (rom_ == nullptr || !rom_->is_loaded()) {
    return zelda3::RoomStairSlotUsesResolution::Unclassified("no ROM loaded");
  }
  if (room_id < 0 || room_id >= room_count) {
    return zelda3::RoomStairSlotUsesResolution::Unclassified(
        "room ID out of range");
  }
  if (rooms_ != nullptr) {
    if (const auto* loaded = rooms_->GetIfLoaded(room_id); loaded != nullptr) {
      if (!loaded->object_load_status().ok()) {
        return zelda3::RoomStairSlotUsesResolution::Unclassified(
            std::string(loaded->object_load_status().message()));
      }
      if (loaded->AreObjectsLoaded()) {
        const auto facts = zelda3::CollectRoomLinkFacts(rom_, *loaded, nullptr);
        if (!facts.ok()) {
          return zelda3::RoomStairSlotUsesResolution::Unclassified(
              std::string(facts.status().message()));
        }
        return zelda3::ClassifyRoomStairSlots(*facts, warp_tags, room_count);
      }
    }
  }
  if (stair_slot_uses_cache_warp_tags_ != warp_tags) {
    stair_slot_uses_cache_.clear();
    stair_slot_uses_cache_warp_tags_ = warp_tags;
  }
  if (static_cast<int>(stair_slot_uses_cache_.size()) < room_count) {
    stair_slot_uses_cache_.resize(static_cast<size_t>(room_count));
  }
  auto& entry = stair_slot_uses_cache_[static_cast<size_t>(room_id)];
  if (!entry.populated) {
    entry.populated = true;
    zelda3::Room loaded_room = zelda3::LoadRoomHeaderFromRom(rom_, room_id);
    loaded_room.LoadObjects();
    if (!loaded_room.object_load_status().ok()) {
      entry.result = zelda3::RoomStairSlotUsesResolution::Unclassified(
          std::string(loaded_room.object_load_status().message()));
    } else if (!loaded_room.AreObjectsLoaded()) {
      entry.result = zelda3::RoomStairSlotUsesResolution::Unclassified(
          "room objects not loaded");
    } else {
      const auto facts =
          zelda3::CollectRoomLinkFacts(rom_, loaded_room, nullptr);
      if (!facts.ok()) {
        entry.result = zelda3::RoomStairSlotUsesResolution::Unclassified(
            std::string(facts.status().message()));
      } else {
        entry.result =
            zelda3::ClassifyRoomStairSlots(*facts, warp_tags, room_count);
      }
    }
  }
  return entry.result;
}

void DungeonWallKitStudioPanel::RefreshRoomAudits() {
  audit_dirty_ = false;
  stair_audit_ = {};
  stair_slot_use_error_.clear();
  pit_audit_ = {};
  construction_findings_.clear();
  custom_collision_count_ = 0;

  if (rooms_ == nullptr || current_room_id_ < 0 ||
      current_room_id_ >= static_cast<int>(rooms_->size())) {
    return;
  }
  const auto* room = rooms_->GetIfMaterialized(current_room_id_);
  if (room == nullptr) {
    return;
  }

  // Which slots a stair, teleport door or warp tag reads, by the same rules
  // as the connected room graph. Without this, unused header bytes would be
  // reported as broken stairs and offered a Fix.
  const std::set<uint8_t> warp_tags =
      project_ ? zelda3::RoomCensusWarpTagsFromManifest(project_->hack_manifest)
               : std::set<uint8_t>{};
  std::optional<zelda3::RoomStairSlotUses> slot_uses;
  if (rom_ && rom_->is_loaded()) {
    if (!room->object_load_status().ok()) {
      stair_slot_use_error_ = std::string(room->object_load_status().message());
    } else {
      const auto facts = zelda3::CollectRoomLinkFacts(rom_, *room, nullptr);
      if (facts.ok()) {
        slot_uses = zelda3::ClassifyRoomStairSlots(
            *facts, warp_tags, static_cast<int>(rooms_->size()));
      } else {
        stair_slot_use_error_ = std::string(facts.status().message());
      }
    }
  } else {
    stair_slot_use_error_ = "no ROM loaded";
  }
  stair_audit_ = zelda3::AuditRoomStairs(
      current_room_id_, [this](int id) { return LookupRoomForAudit(id); },
      slot_uses ? &*slot_uses : nullptr,
      [this, &warp_tags,
       &slot_uses](int id) -> zelda3::RoomStairSlotUsesResolution {
        if (id == current_room_id_) {
          return slot_uses ? zelda3::RoomStairSlotUsesResolution(*slot_uses)
                           : zelda3::RoomStairSlotUsesResolution::Unclassified(
                                 stair_slot_use_error_);
        }
        return LookupRoomStairSlotUsesForAudit(id, warp_tags);
      });
  pit_audit_ = zelda3::AuditRoomPits(rom_, *room);
  if (rom_ && rom_->is_loaded())
    construction_findings_ = zelda3::ReviewRoomConstruction(*rom_, *room);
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

std::string DungeonWallKitStudioPanel::WordsFileStemForItem(
    size_t item_index) const {
  auto it = kit_gallery_.find(item_index);
  if (it != kit_gallery_.end() && it->second.source.has_value() &&
      it->second.source->words_file.has_value()) {
    std::string name = it->second.source->words_file->filename().string();
    if (name.size() > 11 && name.substr(name.size() - 11) == ".words.json") {
      name.resize(name.size() - 11);
    }
    return name;
  }
  if (item_index < gallery_items_.size()) {
    return gallery_items_[item_index].profile_name;
  }
  return "";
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

float DungeonWallKitStudioPanel::GetPreferredWidth() const {
  const auto* view =
      ImGui::GetCurrentContext() ? ImGui::GetMainViewport() : nullptr;
  return view && view->WorkSize.x > 0
             ? std::min(920.0f, view->WorkSize.x * 0.92f)
             : 920.0f;
}

float DungeonWallKitStudioPanel::GetPreferredHeight() const {
  const auto* view =
      ImGui::GetCurrentContext() ? ImGui::GetMainViewport() : nullptr;
  return view && view->WorkSize.y > 0
             ? std::min(680.0f, view->WorkSize.y * 0.67f)
             : 680.0f;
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
  if (try_on_item_.has_value() && try_on_room_id_ != current_room_id_) {
    if (auto* old_room = rooms_->GetIfMaterialized(try_on_room_id_)) {
      StopKitTryOn(*old_room);
    } else {
      try_on_item_.reset();
      try_on_room_id_ = -1;
      try_on_prior_custom_profile_.reset();
      try_on_prior_fallback_.reset();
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

  if (studio_page_ == StudioPage::Placement && !placed_)
    studio_page_ = StudioPage::Gallery;
  const auto page_label = [&](StudioPage page) -> const char* {
    switch (page) {
      case StudioPage::Gallery:
        return "Wall kits";
      case StudioPage::Placement:
        return HasFrameChanges() ? "Placed pattern *" : "Placed pattern";
      case StudioPage::Palette:
        return kit_palette_dirty_ ? "Kit palette *" : "Kit palette";
      case StudioPage::Patterns:
        return (words_file_.dirty() || !live_pattern_word_overrides_.empty())
                   ? "Pattern library *"
                   : "Pattern library";
      case StudioPage::Stage:
        return "Stage a kit";
      case StudioPage::Integrity:
        return !construction_findings_.empty() ||
                       stair_audit_.warning_count > 0 ||
                       pit_audit_.classification ==
                           zelda3::RoomPitClassification::kHolewarpRisk
                   ? "Integrity and stairs (!)"
                   : "Integrity and stairs";
      case StudioPage::JointInspector:
        return "Joint inspector";
    }
    return "";
  };
  const float toolbar_width = ImGui::GetContentRegionAvail().x;
  const float chooser_width =
      std::min(toolbar_width, ImGui::GetFontSize() * 12.5f);
  ImGui::SetNextItemWidth(chooser_width);
  if (ImGui::BeginCombo("##StudioPage", page_label(studio_page_))) {
    for (const auto page :
         {StudioPage::Gallery, StudioPage::Placement, StudioPage::Palette,
          StudioPage::Patterns, StudioPage::Stage, StudioPage::Integrity,
          StudioPage::JointInspector}) {
      if (page == StudioPage::Placement && !placed_)
        continue;
      if (page == StudioPage::Stage)
        ImGui::Separator();
      if (ImGui::Selectable(page_label(page), studio_page_ == page))
        studio_page_ = page;
      if (studio_page_ == page)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  if (toolbar_width >= chooser_width + ImGui::GetFontSize() * 5.2f)
    ImGui::SameLine();
  ImGui::TextDisabled("Room $%03X", current_room_id_);
  if (studio_page_ == StudioPage::Placement && HasFrameChanges()) {
    if (toolbar_width >= chooser_width + ImGui::GetFontSize() * 13.2f)
      ImGui::SameLine();
    if (ImGui::Button("Save pattern")) {
      auto changes = FrameChanges();
      if (!changes.ok()) {
        pattern_status_ = std::string(changes.status().message());
        pattern_status_is_error_ = true;
      } else if (changes->empty()) {
        pattern_status_ = "No pattern changes to save.";
        pattern_status_is_error_ = false;
      } else {
        pending_frame_save_message_ = DescribeFrameSave(*changes);
        pending_frame_save_ = std::move(*changes);
        ImGui::OpenPopup(kSavePatternPopupId);
      }
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "Writes the pattern into the project's code checkout. Every room "
          "that uses it changes.");
  }
  if (pending_frame_save_.has_value()) {
    if (gui::ConfirmationDialog(
            kSavePatternPopupId, "Save pattern to the code checkout?",
            pending_frame_save_message_.c_str(), "Save pattern", "Cancel")) {
      auto changes = std::move(*pending_frame_save_);
      pending_frame_save_.reset();
      const auto status = PublishConfirmedFrameSave(changes);
      pattern_status_ =
          status.ok() ? "Pattern saved." : std::string(status.message());
      pattern_status_is_error_ = !status.ok();
    } else if (!ImGui::IsPopupOpen(kSavePatternPopupId)) {
      pending_frame_save_.reset();
    }
  }
  DrawKitTryOnBanner(*room);
  ImGui::Separator();
  gui::IdScope page_scope(static_cast<int>(studio_page_));
  if (ImGui::BeginChild("##StudioPageBody", ImVec2(0, 0))) {
    switch (studio_page_) {
      case StudioPage::Gallery:
        DrawWallKitTab(*room);
        break;
      case StudioPage::Placement:
        DrawPlacedPattern(*room);
        break;
      case StudioPage::Palette:
        DrawKitPaletteTab(*room);
        break;
      case StudioPage::Patterns:
        DrawPatternEditorTab(*room);
        break;
      case StudioPage::Stage:
        DrawStageKitTab(*room);
        break;
      case StudioPage::Integrity:
        ImGui::Text("Header blockset $%02X   Palette $%02X", room->blockset(),
                    room->palette());
        if (ImGui::Button(ICON_MD_REFRESH " Re-Audit")) {
          header_fallback_cache_.clear();
          stair_slot_uses_cache_.clear();
          InvalidateWallKitMetadataCache();
          RefreshRoomAudits();
          SyncProjectManifests(true);
        }
        DrawOverlayBadge(*room);
        DrawIntegrityTab(*room);
        break;
      case StudioPage::JointInspector:
        DrawJointInspectorTab(*room);
        break;
    }
  }
  if (!edit_status_.empty()) {
    ImGui::Separator();
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(edit_status_is_error_
                           ? static_cast<ImVec4>(theme.error)
                           : static_cast<ImVec4>(theme.success),
                       "%s", edit_status_.c_str());
  }
  ImGui::EndChild();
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

void DungeonWallKitStudioPanel::SetSelectedPaletteWordIndex(int index) {
  constexpr int kMaxIdx =
      static_cast<int>(
          zelda3::DungeonWallKitMetadata::kExpandedPaletteWordCount) -
      1;
  selected_palette_word_index_ = std::clamp(index, 0, kMaxIdx);
  if (kit_palette_doc_.has_value()) {
    const uint16_t word =
        kit_palette_doc_
            ->words[static_cast<size_t>(selected_palette_word_index_)];
    CopyToBuffer(absl::StrFormat("%04X", word & 0x7FFFu),
                 kit_palette_hex_buf_.data(), kit_palette_hex_buf_.size());
  } else {
    kit_palette_hex_buf_[0] = '\0';
  }
}

absl::Status DungeonWallKitStudioPanel::LoadKitPaletteById(
    std::string_view kit_id) {
  if (!project_wall_kit_resolver_.has_value()) {
    const auto err =
        absl::FailedPreconditionError("Load a project with wall kits first");
    kit_palette_status_ = std::string(err.message());
    kit_palette_status_is_error_ = true;
    return err;
  }
  if (rom_ == nullptr || !rom_->is_loaded()) {
    const auto err =
        absl::FailedPreconditionError("Load a ROM before editing kit palettes");
    kit_palette_status_ = std::string(err.message());
    kit_palette_status_is_error_ = true;
    return err;
  }
  const std::filesystem::path kit_path =
      project_wall_kit_resolver_->KitJsonPath(kit_id);
  if (kit_path.empty()) {
    const auto err =
        absl::NotFoundError(absl::StrFormat("Unknown wall kit '%s'", kit_id));
    kit_palette_status_ = std::string(err.message());
    kit_palette_status_is_error_ = true;
    return err;
  }
  auto doc_or = zelda3::LoadKitPaletteDocument(kit_path, *rom_);
  if (!doc_or.ok()) {
    kit_palette_status_ = std::string(doc_or.status().message());
    kit_palette_status_is_error_ = true;
    return doc_or.status();
  }
  kit_palette_doc_ = std::move(*doc_or);
  selected_palette_kit_id_ = kit_palette_doc_->kit_id;
  kit_palette_dirty_ = false;
  SetSelectedPaletteWordIndex(selected_palette_word_index_);
  kit_palette_status_.clear();
  kit_palette_status_is_error_ = false;
  return absl::OkStatus();
}

absl::Status DungeonWallKitStudioPanel::SaveKitPalette() {
  if (!kit_palette_doc_.has_value()) {
    const auto err =
        absl::FailedPreconditionError("Select a wall kit before saving");
    kit_palette_status_ = std::string(err.message());
    kit_palette_status_is_error_ = true;
    return err;
  }
  const absl::Status save_st =
      zelda3::SaveKitPaletteDocument(*kit_palette_doc_);
  if (!save_st.ok()) {
    kit_palette_status_ = std::string(save_st.message());
    kit_palette_status_is_error_ = true;
    return save_st;
  }
  kit_palette_dirty_ = false;

  if (!bound_code_folder_.empty()) {
    auto reloaded = zelda3::ProjectWallKitResolver::LoadFromCodeFolder(
        std::filesystem::path(bound_code_folder_));
    if (reloaded.ok() && reloaded->has_value()) {
      project_wall_kit_resolver_ = std::move(**reloaded);
      InvalidateKitProfileCache();
    }
  }
  if (project_wall_kits_ != nullptr) {
    if (kit_palette_live_preview_room_id_ >= 0) {
      project_wall_kits_->SetLivePaletteOverride(
          kit_palette_live_preview_room_id_, std::nullopt);
    }
    project_wall_kits_->Reload();
    if (rooms_ != nullptr && current_room_id_ >= 0) {
      if (auto* room = rooms_->GetIfMaterialized(current_room_id_)) {
        project_wall_kits_->ApplyToRoom(*room);
        room->LoadRoomGraphics();
        room->RenderRoomGraphics();
        if (on_preview_changed_) {
          on_preview_changed_(room->id());
        }
      }
    }
  }
  kit_palette_live_preview_room_id_ = -1;
  kit_palette_status_ = absl::StrFormat(
      "Saved %s palette (%s).", kit_palette_doc_->kit_id.c_str(),
      kit_palette_doc_->kit_json_path.filename().string().c_str());
  kit_palette_status_is_error_ = false;
  return absl::OkStatus();
}

void DungeonWallKitStudioPanel::SyncKitPaletteForRoom(int room_id) {
  if (kit_palette_room_id_ == room_id) {
    return;
  }
  kit_palette_room_id_ = room_id;
  if (kit_palette_dirty_ || !project_wall_kit_resolver_.has_value()) {
    return;
  }
  std::string desired = project_wall_kit_resolver_->KitNameForRoom(room_id);
  if (desired.empty() && selected_palette_kit_id_.empty()) {
    const auto kits = project_wall_kit_resolver_->ListKits();
    if (!kits.empty()) {
      desired = kits.front();
    }
  }
  if (!desired.empty() && desired != selected_palette_kit_id_) {
    (void)LoadKitPaletteById(desired);
  }
}

void DungeonWallKitStudioPanel::ApplyLiveKitPalettePreview(zelda3::Room& room) {
  if (!kit_palette_doc_.has_value()) {
    return;
  }
  std::vector<uint16_t> words_vec(kit_palette_doc_->words.begin(),
                                  kit_palette_doc_->words.end());
  if (kit_palette_live_preview_room_id_ >= 0 &&
      kit_palette_live_preview_room_id_ != room.id() &&
      project_wall_kits_ != nullptr) {
    project_wall_kits_->SetLivePaletteOverride(
        kit_palette_live_preview_room_id_, std::nullopt);
  }
  kit_palette_live_preview_room_id_ = room.id();

  bool has_compiled_wkpm = false;
  if (rom_ != nullptr && rom_->is_loaded()) {
    const auto& meta_or = GetOrLoadWallKitMetadata();
    has_compiled_wkpm = meta_or.ok() && meta_or->has_value();
  }

  if (has_compiled_wkpm) {
    zelda3::CompiledWallProfile preview;
    if (const auto& active = room.compiled_wall_profile(); active.has_value()) {
      preview = *active;
    } else if (project_wall_kit_resolver_.has_value()) {
      auto resolved = project_wall_kit_resolver_->ResolveForKit(
          kit_palette_doc_->kit_id, *rom_);
      if (resolved.ok() && resolved->has_value()) {
        preview = **resolved;
      }
    }
    preview.expanded_palette_words = std::move(words_vec);
    room.SetCustomWallProfilePreview(std::move(preview));
  } else if (project_wall_kits_ != nullptr) {
    project_wall_kits_->SetLivePaletteOverride(room.id(), std::move(words_vec));
    project_wall_kits_->ApplyToRoom(room);
  } else {
    zelda3::WallKitRoomProfile profile;
    if (const auto& existing = room.project_wall_profile_fallback();
        existing.has_value()) {
      profile = *existing;
    } else if (project_wall_kit_resolver_.has_value()) {
      auto resolved = project_wall_kit_resolver_->ResolveForKit(
          kit_palette_doc_->kit_id, *rom_);
      if (resolved.ok() && resolved->has_value()) {
        profile = **resolved;
      }
    }
    profile.expanded_palette_words = std::move(words_vec);
    room.SetProjectWallProfileFallback(std::move(profile));
  }

  room.LoadRoomGraphics();
  room.RenderRoomGraphics();
  if (on_preview_changed_) {
    on_preview_changed_(room.id());
  }
}

void DungeonWallKitStudioPanel::ClearLiveKitPalettePreview(zelda3::Room* room) {
  if (project_wall_kits_ != nullptr && kit_palette_live_preview_room_id_ >= 0) {
    project_wall_kits_->SetLivePaletteOverride(
        kit_palette_live_preview_room_id_, std::nullopt);
  }
  if (room != nullptr) {
    if (room->wall_kit_preview_mode() ==
        zelda3::Room::WallKitPreviewMode::kCustomProfile) {
      room->SetWallKitPreviewMode(zelda3::Room::WallKitPreviewMode::kAuto, 0);
    }
    if (project_wall_kits_ != nullptr) {
      project_wall_kits_->ApplyToRoom(*room);
    } else {
      room->SetProjectWallProfileFallback(std::nullopt);
    }
    room->LoadRoomGraphics();
    room->RenderRoomGraphics();
    if (on_preview_changed_) {
      on_preview_changed_(room->id());
    }
  }
  kit_palette_live_preview_room_id_ = -1;
}

void DungeonWallKitStudioPanel::DrawKitPaletteTab(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  SyncKitPaletteForRoom(room.id());

  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_COLOR_LENS " Wall-Kit Palette Editor (.kit.json)");

  if (!project_wall_kit_resolver_.has_value() ||
      project_wall_kit_resolver_->ListKits().empty()) {
    ImGui::TextDisabled(
        "No project wall kits discovered under Dungeons/Data/kits/*.kit.json.");
    return;
  }

  const auto kits = project_wall_kit_resolver_->ListKits();
  const std::string room_kit =
      project_wall_kit_resolver_->KitNameForRoom(room.id());
  const std::string combo_label =
      selected_palette_kit_id_.empty()
          ? std::string("Select kit...")
          : (selected_palette_kit_id_ == room_kit
                 ? absl::StrFormat("%s (active room)",
                                   selected_palette_kit_id_.c_str())
                 : selected_palette_kit_id_);

  const float reload_w = 72.0f;
  ImGui::SetNextItemWidth(-(reload_w + ImGui::GetStyle().ItemSpacing.x));
  if (ImGui::BeginCombo("##KitPaletteSelect", combo_label.c_str())) {
    for (const auto& kit_id : kits) {
      const bool selected = (kit_id == selected_palette_kit_id_);
      const std::string item_lbl =
          kit_id == room_kit
              ? absl::StrFormat("%s (active room)", kit_id.c_str())
              : kit_id;
      if (ImGui::Selectable(item_lbl.c_str(), selected)) {
        if (kit_palette_dirty_) {
          ClearLiveKitPalettePreview(&room);
        }
        (void)LoadKitPaletteById(kit_id);
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::Button("Reload##KitPalReload", ImVec2(reload_w, 0))) {
    if (kit_palette_dirty_) {
      ClearLiveKitPalettePreview(&room);
    }
    SyncProjectManifests(/*force=*/true);
    if (!selected_palette_kit_id_.empty()) {
      (void)LoadKitPaletteById(selected_palette_kit_id_);
    } else {
      kit_palette_room_id_ = -1;
      SyncKitPaletteForRoom(room.id());
    }
  }

  if (!kit_palette_doc_.has_value()) {
    if (!kit_palette_status_.empty()) {
      ImGui::TextColored(kit_palette_status_is_error_
                             ? static_cast<ImVec4>(theme.error)
                             : static_cast<ImVec4>(theme.text_secondary),
                         "%s", kit_palette_status_.c_str());
    } else {
      ImGui::TextDisabled("Select a wall kit above to inspect or edit colors.");
    }
    return;
  }

  auto& doc = *kit_palette_doc_;
  const auto splices =
      zelda3::BuildMinimalPaletteSplices(doc.base_words, doc.words);
  size_t spliced_count = 0;
  for (size_t i = 0; i < doc.words.size(); ++i) {
    if (doc.words[i] != doc.base_words[i]) {
      ++spliced_count;
    }
  }

  const std::string pal_id_str =
      doc.palette_id.has_value() ? absl::StrFormat(" ($%02X)", *doc.palette_id)
                                 : std::string();
  ImGui::TextDisabled(
      "File: %s | Target: %s%s | Base: $%02X (@$%04X) | %zu modified (%zu "
      "splices)",
      doc.kit_json_path.filename().string().c_str(), doc.target_field.c_str(),
      pal_id_str.c_str(), doc.copy_of, doc.copy_offset, spliced_count,
      splices.size());

  ImGui::Spacing();

  // 6 rows (Dungeon BG Palettes 2..7) x 15 columns = 90 SNES colors.
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImU32 sel_col =
      ImGui::GetColorU32(static_cast<ImVec4>(theme.text_primary));
  const ImU32 splice_marker =
      ImGui::GetColorU32(static_cast<ImVec4>(theme.warning));
  constexpr float kSwatchPx = 20.0f;

  {
    gui::StyleVarGuard swatch_spacing(ImGuiStyleVar_ItemSpacing,
                                      ImVec2(2.0f, 3.0f));
    for (int row = 0; row < 6; ++row) {
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("P%d", 2 + row);
      for (int col = 0; col < 15; ++col) {
        ImGui::SameLine();
        const int idx = row * 15 + col;
        const uint16_t word = doc.words[static_cast<size_t>(idx)];
        const uint16_t base_word = doc.base_words[static_cast<size_t>(idx)];
        const bool is_spliced = (word != base_word);
        const bool is_selected = (idx == selected_palette_word_index_);
        const ImVec4 rgba = gfx::SnesTo8bppColor(word);

        gui::IdScope sw_id(idx);
        const ImVec2 p_min = ImGui::GetCursorScreenPos();
        if (ImGui::ColorButton(
                "##Swatch", rgba,
                ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoTooltip,
                ImVec2(kSwatchPx, kSwatchPx))) {
          SetSelectedPaletteWordIndex(idx);
        }
        const ImVec2 p_max(p_min.x + kSwatchPx, p_min.y + kSwatchPx);
        if (is_spliced) {
          dl->AddTriangleFilled(ImVec2(p_max.x - 6.0f, p_min.y), p_max,
                                ImVec2(p_max.x, p_min.y + 6.0f), splice_marker);
        }
        if (is_selected) {
          dl->AddRect(ImVec2(p_min.x - 1.0f, p_min.y - 1.0f),
                      ImVec2(p_max.x + 1.0f, p_max.y + 1.0f), sel_col, 0.0f,
                      2.0f, 0);
        }
        if (ImGui::IsItemHovered()) {
          ImGui::BeginTooltip();  // yaze-lint: allow-tooltip
          ImGui::Text("Pal %d, Col %d (word #%d)%s", 2 + row, 1 + col, idx,
                      is_spliced ? " [spliced]" : "");
          ImGui::Text("Current: $%04X | Base: $%04X", word, base_word);
          ImGui::EndTooltip();
        }
      }
    }
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  const int sel_idx = std::clamp(selected_palette_word_index_, 0, 89);
  const int sel_row = 2 + (sel_idx / 15);
  const int sel_col_num = 1 + (sel_idx % 15);
  const uint16_t cur_word = doc.words[static_cast<size_t>(sel_idx)];
  const uint16_t base_word = doc.base_words[static_cast<size_t>(sel_idx)];

  ImGui::Text("Word #%d (Pal %d, Col %d)  |  Current $%04X  |  Base $%04X",
              sel_idx, sel_row, sel_col_num, cur_word, base_word);

  const gfx::SnesColor cur_snes(cur_word);
  float rgb[3] = {cur_snes.rgb().x / 255.0f, cur_snes.rgb().y / 255.0f,
                  cur_snes.rgb().z / 255.0f};
  if (ImGui::ColorEdit3(
          "##KitPaletteColorEdit", rgb,
          ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_Uint8)) {
    const uint16_t snapped =
        gfx::ConvertRgbToSnes(ImVec4(rgb[0], rgb[1], rgb[2], 1.0f)) & 0x7FFFu;
    if (snapped != doc.words[static_cast<size_t>(sel_idx)]) {
      doc.words[static_cast<size_t>(sel_idx)] = snapped;
      CopyToBuffer(absl::StrFormat("%04X", snapped),
                   kit_palette_hex_buf_.data(), kit_palette_hex_buf_.size());
      kit_palette_dirty_ = true;
      ApplyLiveKitPalettePreview(room);
    }
  }

  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 6.0f));
  if (ImGui::InputText("SNES $", kit_palette_hex_buf_.data(),
                       kit_palette_hex_buf_.size(),
                       ImGuiInputTextFlags_CharsHexadecimal |
                           ImGuiInputTextFlags_EnterReturnsTrue)) {
    uint64_t parsed = 0;
    if (util::ParseHexString(kit_palette_hex_buf_.data(), &parsed)) {
      const uint16_t next_word = static_cast<uint16_t>(parsed & 0x7FFFu);
      doc.words[static_cast<size_t>(sel_idx)] = next_word;
      CopyToBuffer(absl::StrFormat("%04X", next_word),
                   kit_palette_hex_buf_.data(), kit_palette_hex_buf_.size());
      kit_palette_dirty_ = true;
      ApplyLiveKitPalettePreview(room);
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope reset_dis(cur_word == base_word);
    if (ImGui::Button(ICON_MD_UNDO " Reset Swatch")) {
      doc.words[static_cast<size_t>(sel_idx)] = base_word;
      CopyToBuffer(absl::StrFormat("%04X", base_word),
                   kit_palette_hex_buf_.data(), kit_palette_hex_buf_.size());
      kit_palette_dirty_ = true;
      ApplyLiveKitPalettePreview(room);
    }
  }

  ImGui::Spacing();
  {
    gui::DisabledScope rev_dis(!kit_palette_dirty_);
    if (ImGui::Button("Revert All")) {
      ClearLiveKitPalettePreview(&room);
      (void)LoadKitPaletteById(doc.kit_id);
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope save_dis(!kit_palette_dirty_);
    if (ImGui::Button(ICON_MD_SAVE " Save to .kit.json")) {
      (void)SaveKitPalette();
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope rebuild_dis(!HasRebuildScript() || cli_task_active_);
    if (ImGui::Button(ICON_MD_BUILD " Save & Rebuild ASM")) {
      absl::Status st = absl::OkStatus();
      if (kit_palette_dirty_) {
        st = SaveKitPalette();
      }
      if (st.ok()) {
        (void)RebuildProfiles();
      }
    }
  }

  if (!kit_palette_status_.empty()) {
    ImGui::Spacing();
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(kit_palette_status_is_error_
                           ? static_cast<ImVec4>(theme.error)
                           : static_cast<ImVec4>(theme.success),
                       "%s", kit_palette_status_.c_str());
  }
}

void DungeonWallKitStudioPanel::DrawWallKitTab(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  const bool show_runtime = ImGui::CollapsingHeader("Room binding and preview");

  std::optional<zelda3::DungeonWallKitMetadata> metadata;
  if (rom_ != nullptr && rom_->is_loaded()) {
    const auto& meta_or = GetOrLoadWallKitMetadata();
    if (!meta_or.ok()) {
      const std::string err(meta_or.status().message());
      ImGui::TextColored(static_cast<ImVec4>(theme.error),
                         "Malformed WKPM metadata: %s", err.c_str());
    } else if (!meta_or->has_value()) {
      if (show_runtime)
        ImGui::TextDisabled("Vanilla ROM (no WKPM v1 / WSR1 hook detected).");
    } else {
      metadata = *meta_or;
    }
  } else {
    if (show_runtime)
      ImGui::TextDisabled("No ROM loaded.");
  }

  if (show_runtime && metadata.has_value()) {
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

  const bool show_manifest =
      ImGui::CollapsingHeader("Project profiles and assignments");
  if (!show_manifest) {
    DrawKitGallery(room);
    return;
  }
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
                studio_page_ = StudioPage::Patterns;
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
  DrawKitGallery(room);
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
    const std::function<void(size_t cell_idx)>& on_revert_cell,
    bool reserve_floor) {
  if (cells.empty() || cols <= 0 || rows <= 0) {
    ImGui::TextDisabled("No tile cells resolved.");
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 sel_col = ImGui::GetColorU32(static_cast<ImVec4>(theme.accent));
  const ImU32 staged_col = ImGui::GetColorU32(gui::GetWarningColor());
  const ImU32 asm_col = ImGui::GetColorU32(gui::GetInfoColor());
  const ImU32 border_col = ImGui::GetColorU32(ImGuiCol_Border);

  ImGui::TextDisabled("%d × %d tiles", cols, rows);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(
        "%s", column_major ? "Column-major storage" : "Row-major storage");
  constexpr float kTilePx = 36.0f;
  constexpr float kGap = 4.0f;
  const float grid_w = cols * kTilePx + (cols - 1) * kGap + 4.0f;
  const float grid_h = rows * kTilePx + (rows - 1) * kGap + 4.0f;
  const auto& style = ImGui::GetStyle();
  const float box_w =
      std::min(ImGui::GetContentRegionAvail().x,
               grid_w + 2.0f * (style.WindowPadding.x + style.ChildBorderSize) +
                   (grid_h > 300.0f ? style.ScrollbarSize : 0.0f));
  const float box_h = std::min(
      340.0f,
      grid_h + 2.0f * (style.WindowPadding.y + style.ChildBorderSize) +
          (box_w < grid_w + 2.0f * style.WindowPadding.x ? style.ScrollbarSize
                                                         : 0.0f));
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

  ImGui::SetNextWindowContentSize(ImVec2(grid_w, grid_h));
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
    if (reserve_floor && zelda3::IsDoorFrameTerrainWord(word)) {
      dl->AddText(cell_pos, border_col,
                  word == zelda3::kDoorFrameKeepTile ? "keep" : "floor");
    } else {
      DrawRoomTile8(dl, room, word, cell_pos, kTilePx);
    }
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
      if (reserve_floor && zelda3::IsDoorFrameTerrainWord(word)) {
        ImGui::TextUnformatted(word == zelda3::kDoorFrameKeepTile
                                   ? "Keep the existing room tile"
                                   : "Sample the neighboring room floor");
      } else {
        ImGui::Text("Tile $%03X | Pal %u | %s%s%s", word & 0x3FF,
                    (word >> 10) & 7, (word & 0x4000) ? "H " : "",
                    (word & 0x8000) ? "V " : "",
                    (word & 0x2000) ? "PRI" : "bg");
      }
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

  if (reserve_floor && zelda3::IsDoorFrameTerrainWord(cur_word)) {
    ImGui::TextDisabled("%s",
                        cur_word == zelda3::kDoorFrameKeepTile
                            ? "This cell keeps the existing room tile."
                            : "This cell samples the neighboring room floor.");
    return;
  }
  int tile_id = cur_word & 0x03FF;
  int pal = (cur_word >> 10) & 0x07;
  bool pri = (cur_word & 0x2000) != 0;
  bool hflip = (cur_word & 0x4000) != 0;
  bool vflip = (cur_word & 0x8000) != 0;

  bool word_changed = false;
  ImGui::Text("Cell %d, %d   $%04X", sel_cell.col, sel_cell.row, cur_word);
  if (sel_cell.pc_address != 0 && ImGui::IsItemHovered())
    ImGui::SetTooltip("PC $%06X ($00:%04X)", sel_cell.pc_address,
                      sel_cell.pc_address + 0x8000u);
  if (ImGui::GetContentRegionAvail().x > 19.0f * ImGui::GetFontSize())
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

  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Tile");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(3.8f * ImGui::GetFontSize());
  if (ImGui::InputScalar("##TileId", ImGuiDataType_S32, &tile_id, nullptr,
                         nullptr, "%03X",
                         ImGuiInputTextFlags_CharsHexadecimal)) {
    tile_id = std::clamp(tile_id, 0, 0x3FF);
    word_changed = true;
  }
  ImGui::SameLine();
  ImGui::TextUnformatted("Palette");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(3.4f * ImGui::GetFontSize());
  if (ImGui::BeginCombo("##TilePalette", std::to_string(pal).c_str())) {
    for (int row = 0; row < 8; ++row) {
      if (ImGui::Selectable(std::to_string(row).c_str(), row == pal)) {
        pal = row;
        word_changed = true;
      }
      if (row == pal)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  const auto colors = BuildRoomPaletteColors(room, pal);
  const ImVec2 start = ImGui::GetCursorScreenPos();
  const float swatch =
      std::min(ImGui::GetFontSize(), ImGui::GetContentRegionAvail().x / 16.0f);
  for (int i = 0; i < 16; ++i) {
    const ImVec2 pos(start.x + swatch * i, start.y);
    ImGui::GetWindowDrawList()->AddRectFilled(
        pos, ImVec2(pos.x + swatch, pos.y + swatch), colors[i]);
  }
  ImGui::Dummy(ImVec2(swatch * 16, swatch));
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
    ImGui::TextUnformatted("Wall Kits Gallery");
    ImGui::TableNextColumn();
    ImGui::Text("%zu kit(s) (%zu custom, %zu project)", gallery_items_.size(),
                dungeon_kit_asset_indices_.size(),
                project_wall_kit_resolver_.has_value()
                    ? project_wall_kit_resolver_->ListKits().size()
                    : size_t{0});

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
void RestoreWallMode(
    zelda3::Room& room, zelda3::Room::WallKitPreviewMode mode,
    uint8_t forced_id,
    const std::optional<zelda3::WallKitRoomProfile>& prior_custom,
    const zelda3::DungeonWallWordsFile& live_words) {
  using Mode = zelda3::Room::WallKitPreviewMode;
  if (mode == Mode::kCustomProfile) {
    if (prior_custom.has_value()) {
      room.SetCustomWallProfilePreview(*prior_custom);
      return;
    }
    if (live_words.loaded()) {
      zelda3::CompiledWallProfile preview;
      if (const auto& active = room.compiled_wall_profile();
          active.has_value()) {
        preview = *active;
      }
      preview.class_words = live_words.classes();
      room.SetCustomWallProfilePreview(std::move(preview));
      return;
    }
  }
  room.SetWallKitPreviewMode(mode == Mode::kCustomProfile ? Mode::kAuto : mode,
                             forced_id);
}

std::vector<SDL_Color> BuildIndexedPalette128(
    const zelda3::Room& room,
    const std::optional<zelda3::WallKitRoomProfile>& profile,
    const std::optional<core::WallKitPreviewSource>& source,
    const std::optional<std::array<uint16_t, 16>>& variant) {
  std::vector<SDL_Color> colors(128, SDL_Color{0, 0, 0, 0});
  const gfx::SnesPalette active = room.ResolveActiveDungeonPalette();
  for (int row = 2; row <= 7; ++row) {
    for (int col = 1; col < 16; ++col) {
      const size_t src = static_cast<size_t>((row - 2) * 15 + (col - 1));
      if (src < active.size()) {
        const auto c = active[src].rgb();
        colors[static_cast<size_t>(row * 16 + col)] = {
            static_cast<Uint8>(c.x), static_cast<Uint8>(c.y),
            static_cast<Uint8>(c.z), 255};
      }
    }
  }
  if (profile.has_value() &&
      profile->expanded_palette_words.size() ==
          zelda3::DungeonWallKitMetadata::kExpandedPaletteWordCount) {
    for (int row = 2; row <= 7; ++row) {
      for (int col = 1; col < 16; ++col) {
        const size_t src = static_cast<size_t>((row - 2) * 15 + (col - 1));
        const uint16_t w = profile->expanded_palette_words[src];
        colors[static_cast<size_t>(row * 16 + col)] = {
            static_cast<Uint8>((w & 31) * 255 / 31),
            static_cast<Uint8>(((w >> 5) & 31) * 255 / 31),
            static_cast<Uint8>(((w >> 10) & 31) * 255 / 31), 255};
      }
    }
  }
  if (source.has_value()) {
    for (const auto& page : source->pages) {
      if (page.slot < 0 || page.slot > 7 || !page.palette_row.has_value()) {
        continue;
      }
      const bool use_variant = page.primary_palette && variant.has_value();
      if (!page.has_palette && !use_variant) {
        continue;
      }
      const int row = *page.palette_row;
      if (row < 2 || row > 7) {
        continue;
      }
      const int half = room.BackgroundPaletteOffset(page.slot) >= 8 ? 8 : 0;
      const auto& words = use_variant ? *variant : page.palette;
      for (int col = 1; col < 8; ++col) {
        const uint16_t w = words[static_cast<size_t>(col)];
        colors[static_cast<size_t>(row * 16 + half + col)] = {
            static_cast<Uint8>((w & 31) * 255 / 31),
            static_cast<Uint8>(((w >> 5) & 31) * 255 / 31),
            static_cast<Uint8>(((w >> 10) & 31) * 255 / 31), 255};
      }
    }
  }
  return colors;
}

void StampTileWord48(std::vector<uint8_t>& canvas, int dst_tx, int dst_ty,
                     uint16_t word, std::span<const uint8_t> gfx_buf,
                     uint64_t slot6_high_palette,
                     const std::function<int(int)>& half_for_slot) {
  if (dst_tx < 0 || dst_tx >= 6 || dst_ty < 0 || dst_ty >= 6) {
    return;
  }
  const uint16_t char_id = word & 0x03FFu;
  const int pal_row = (word >> 10) & 0x07;
  const bool hflip = (word & 0x4000u) != 0;
  const bool vflip = (word & 0x8000u) != 0;
  const int block = char_id / 64;
  const int local = char_id % 64;
  const int tr = local / 16;
  const int tc = local % 16;
  const size_t block_base = static_cast<size_t>(block) * 4096;
  if (block < 0 || block >= 16 || block_base + 4096 > gfx_buf.size()) {
    return;
  }
  int half = half_for_slot ? half_for_slot(block) : 0;
  if (block == 6 && char_id >= 0x180u &&
      char_id <
          0x180u + zelda3::DungeonWallKitMetadata::kStaticSlot6TileLimit &&
      (slot6_high_palette & (uint64_t{1} << (char_id - 0x180u))) != 0) {
    half = 8;
  }

  for (int py = 0; py < 8; ++py) {
    const int sy = vflip ? (7 - py) : py;
    const size_t src_row = block_base + static_cast<size_t>(tr * 8 + sy) * 128 +
                           static_cast<size_t>(tc * 8);
    const size_t dst_row = static_cast<size_t>(dst_ty * 8 + py) * 48 +
                           static_cast<size_t>(dst_tx * 8);
    for (int px = 0; px < 8; ++px) {
      const int sx = hflip ? (7 - px) : px;
      const uint8_t raw = gfx_buf[src_row + static_cast<size_t>(sx)] & 0x0F;
      if (raw == 0) {
        continue;
      }
      const uint8_t col =
          raw < 8 ? static_cast<uint8_t>((raw + half) & 0x0F) : raw;
      canvas[dst_row + static_cast<size_t>(px)] =
          static_cast<uint8_t>(pal_row * 16 + col);
    }
  }
}

void DrawIndexedBitmapOrFallback(ImDrawList* draw, const gfx::Bitmap& bmp,
                                 const gfx::SnesPalette& pal, ImVec2 min,
                                 ImVec2 max) {
  DrawCheckerboardBackdrop(draw, min, max, 4.0f);
  if (bmp.texture() != nullptr) {
    draw->AddImage((ImTextureID)(intptr_t)bmp.texture(), min, max, ImVec2(0, 0),
                   ImVec2(1, 1), IM_COL32_WHITE);
    return;
  }
  if (!bmp.is_active() || bmp.width() <= 0 || bmp.height() <= 0) {
    return;
  }
  const auto& pixels = bmp.vector();
  const int w = bmp.width();
  const int h = bmp.height();
  if (pixels.size() < static_cast<size_t>(w) * h) {
    return;
  }
  const float sx = (max.x - min.x) / static_cast<float>(w);
  const float sy = (max.y - min.y) / static_cast<float>(h);
  const int stride = w >= 64 ? 2 : 1;
  for (int y = 0; y < h; y += stride) {
    for (int x = 0; x < w; x += stride) {
      const uint8_t idx = pixels[static_cast<size_t>(y) * w + x];
      if ((idx & 0x0F) == 0 || idx >= pal.size()) {
        continue;
      }
      const auto c = pal[idx].rgb();
      draw->AddRectFilled(
          ImVec2(min.x + x * sx, min.y + y * sy),
          ImVec2(min.x + (x + stride) * sx, min.y + (y + stride) * sy),
          IM_COL32(static_cast<uint8_t>(c.x), static_cast<uint8_t>(c.y),
                   static_cast<uint8_t>(c.z), 255));  // yaze-lint: allow-color
    }
  }
}

}  // namespace

DungeonWallKitStudioPanel::KitGalleryEntry&
DungeonWallKitStudioPanel::GalleryEntry(size_t item_index) {
  auto [it, inserted] = kit_gallery_.try_emplace(item_index);
  if (item_index >= gallery_items_.size()) {
    return it->second;
  }
  const GalleryKitItem& item = gallery_items_[item_index];
  if (inserted && item.asset_index.has_value() &&
      custom_gfx_manifest_.has_value() &&
      *item.asset_index < custom_gfx_manifest_->assets.size()) {
    auto loaded = core::LoadWallKitPreviewSource(
        *custom_gfx_manifest_, custom_gfx_manifest_->assets[*item.asset_index]);
    if (loaded.ok()) {
      it->second.source = std::move(*loaded);
    } else {
      it->second.load_error = std::string(loaded.status().message());
    }
  }
  if (!it->second.profile_attempted && project_wall_kit_resolver_.has_value() &&
      rom_ != nullptr && rom_->is_loaded() &&
      (!item.kit_name.empty() || !item.profile_name.empty())) {
    it->second.profile_attempted = true;
    auto prof_or =
        !item.kit_name.empty()
            ? project_wall_kit_resolver_->ResolveForKit(item.kit_name, *rom_)
            : project_wall_kit_resolver_->ResolveForProfile(item.profile_name,
                                                            *rom_);
    if (prof_or.ok()) {
      it->second.resolved_profile = std::move(*prof_or);
    } else {
      it->second.profile_load_error = std::string(prof_or.status().message());
    }
  }
  return it->second;
}

void DungeonWallKitStudioPanel::EnsureCornerPreviewBitmap(
    const zelda3::Room& room, size_t item_index, KitGalleryEntry& entry) {
  const int variant_key = (try_on_item_ == item_index) ? try_on_variant_ : -1;
  if (entry.corner_room_id == room.id() &&
      entry.corner_gfx_rev == room.graphics_revision() &&
      entry.corner_variant == variant_key && entry.corner_bitmap.is_active()) {
    return;
  }
  entry.corner_room_id = room.id();
  entry.corner_gfx_rev = room.graphics_revision();
  entry.corner_variant = variant_key;
  entry.corner_has_words = false;

  const std::map<uint16_t, std::vector<uint16_t>>* class_words_ptr = nullptr;
  std::map<uint16_t, std::vector<uint16_t>> loaded_words_storage;
  if (entry.resolved_profile.has_value() &&
      !entry.resolved_profile->class_words.empty()) {
    class_words_ptr = &entry.resolved_profile->class_words;
  } else if (entry.source.has_value() && entry.source->words_file.has_value()) {
    auto wf =
        zelda3::DungeonWallWordsFile::LoadFromFile(*entry.source->words_file);
    if (wf.ok() && wf->loaded()) {
      loaded_words_storage = wf->classes();
      class_words_ptr = &loaded_words_storage;
    }
  } else if (const auto& active = room.compiled_wall_profile();
             active.has_value() && !active->class_words.empty()) {
    class_words_ptr = &active->class_words;
  }

  std::optional<std::array<uint16_t, 16>> variant_words;
  if (variant_key >= 0 && entry.source.has_value() &&
      static_cast<size_t>(variant_key) < entry.source->palette_files.size()) {
    variant_words =
        entry.source->palette_files[static_cast<size_t>(variant_key)].words;
  }
  std::vector<SDL_Color> pal128 = BuildIndexedPalette128(
      room, entry.resolved_profile, entry.source, variant_words);

  const auto& room_gfx = room.get_gfx_buffer();
  std::vector<uint8_t> gfx_buf(room_gfx.begin(), room_gfx.end());
  const auto blocks = room.blocks();
  if (entry.resolved_profile.has_value()) {
    for (int slot = 0; slot < 8; ++slot) {
      const uint16_t sheet_id = blocks[static_cast<size_t>(slot)];
      auto ov_it = entry.resolved_profile->sheet_overrides.find(sheet_id);
      if (ov_it != entry.resolved_profile->sheet_overrides.end() &&
          ov_it->second.size() >= zelda3::kWallKitRoomSheetBytes) {
        std::copy_n(ov_it->second.data(), zelda3::kWallKitRoomSheetBytes,
                    gfx_buf.data() + static_cast<size_t>(slot) * 4096);
      }
    }
  }
  if (entry.source.has_value()) {
    for (const auto& page : entry.source->pages) {
      if (page.slot < 0 || page.slot > 7 || page.pixels.empty()) {
        continue;
      }
      const auto converted = zelda3::WallKitPixelsToRoomSheet(page.pixels);
      std::copy_n(converted.data(), zelda3::kWallKitRoomSheetBytes,
                  gfx_buf.data() + static_cast<size_t>(page.slot) * 4096);
    }
  }

  std::vector<uint8_t> corner_pixels(48 * 48, 0);
  if (class_words_ptr != nullptr && !class_words_ptr->empty()) {
    const uint64_t high_mask = entry.resolved_profile.has_value()
                                   ? entry.resolved_profile->slot6_high_palette
                                   : 0;
    auto half_fn = [&room](int slot) {
      return room.BackgroundPaletteOffset(slot);
    };
    auto draw_class = [&](uint16_t cid, int origin_tx, int origin_ty,
                          int* out_w, int* out_h) {
      const auto cw_it = class_words_ptr->find(cid);
      if (cw_it == class_words_ptr->end() || cw_it->second.empty()) {
        return false;
      }
      const auto gl = zelda3::DescribeWallClassGrid(cid, cw_it->second.size());
      for (size_t i = 0; i < cw_it->second.size(); ++i) {
        const int c = gl.column_major ? static_cast<int>(i / gl.rows)
                                      : static_cast<int>(i % gl.cols);
        const int r = gl.column_major ? static_cast<int>(i % gl.rows)
                                      : static_cast<int>(i / gl.cols);
        StampTileWord48(corner_pixels, origin_tx + c, origin_ty + r,
                        cw_it->second[i], gfx_buf, high_mask, half_fn);
      }
      if (out_w != nullptr) {
        *out_w = std::max(1, gl.cols);
      }
      if (out_h != nullptr) {
        *out_h = std::max(1, gl.rows);
      }
      return true;
    };

    int cw = 4;
    int ch = 4;
    bool drew_any = false;
    for (uint16_t corner_cid :
         {uint16_t{0x100}, uint16_t{0x104}, uint16_t{0x108}, uint16_t{0x10C}}) {
      if (draw_class(corner_cid, 0, 0, &cw, &ch)) {
        drew_any = true;
        break;
      }
    }
    if (drew_any) {
      int nw_w = 2;
      int nw_h = 2;
      for (int x = cw; x < 6; x += nw_w) {
        if (!draw_class(0x001, x, 0, &nw_w, &nw_h)) {
          break;
        }
      }
      int ww_w = 2;
      int ww_h = 2;
      for (int y = ch; y < 6; y += ww_h) {
        if (!draw_class(0x061, 0, y, &ww_w, &ww_h)) {
          break;
        }
      }
    } else {
      const auto& first = *class_words_ptr->begin();
      draw_class(first.first, 0, 0, &cw, &ch);
    }
    entry.corner_has_words =
        std::any_of(corner_pixels.begin(), corner_pixels.end(),
                    [](uint8_t px) { return (px & 0x0F) != 0; });
  }

  gfx::Arena::Get().RetireBitmap(entry.corner_bitmap);
  entry.corner_bitmap.Create(48, 48, 8, corner_pixels);
  entry.corner_bitmap.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
  entry.corner_bitmap.SetPalette(pal128);
  if (entry.corner_bitmap.is_active() &&
      entry.corner_bitmap.surface() != nullptr) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &entry.corner_bitmap);
  }

  if (!entry.sheet_bitmaps_built && entry.resolved_profile.has_value() &&
      !entry.resolved_profile->sheet_overrides.empty()) {
    entry.sheet_bitmaps_built = true;
    entry.sheet_bitmaps.reserve(3);
    size_t count = 0;
    for (const auto& [sheet_id, sheet_pixels] :
         entry.resolved_profile->sheet_overrides) {
      (void)sheet_id;
      if (count >= 3 || sheet_pixels.size() < zelda3::kWallKitRoomSheetBytes) {
        break;
      }
      std::vector<uint8_t> indexed(zelda3::kWallKitRoomSheetBytes);
      for (size_t i = 0; i < zelda3::kWallKitRoomSheetBytes; ++i) {
        const uint8_t px = sheet_pixels[i] & 0x0F;
        indexed[i] = px == 0 ? 0 : static_cast<uint8_t>(5 * 16 + (px & 0x07));
      }
      auto& bmp = entry.sheet_bitmaps.emplace_back();
      bmp.Create(128, 32, 8, indexed);
      bmp.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
      bmp.SetPalette(pal128);
      if (bmp.is_active() && bmp.surface() != nullptr) {
        gfx::Arena::Get().QueueTextureCommand(
            gfx::Arena::TextureCommandType::CREATE, &bmp);
      }
      ++count;
    }
  }
}

void DungeonWallKitStudioPanel::ClearKitGallery() {
  if (try_on_item_.has_value() && rooms_ != nullptr) {
    if (auto* room = rooms_->GetIfMaterialized(try_on_room_id_)) {
      StopKitTryOn(*room);
    }
  }
  gallery_room_id_ = -1;
  gallery_selection_.clear();
  try_on_item_.reset();
  try_on_room_id_ = -1;
  try_on_prior_custom_profile_.reset();
  try_on_prior_fallback_.reset();
  RetireGalleryBitmaps();
  kit_gallery_.clear();
  if (kit_thumb_cache_) {
    kit_thumb_cache_->Clear();
  }
}

void DungeonWallKitStudioPanel::DrawKitGallery(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_LAYERS " Wall Kit Gallery");
  if (gallery_items_.empty()) {
    ImGui::TextDisabled(
        "No 'dungeon_kits' assets or project wall kits/profiles found.");
    return;
  }

  const float filter_width = ImGui::GetContentRegionAvail().x;
  ImGui::SetNextItemWidth(std::max(40.0f, filter_width -
                                              ImGui::GetFontSize() * 8.5f -
                                              ImGui::GetStyle().ItemSpacing.x));
  ImGui::InputTextWithHint("##KitFilter", "Filter kits...",
                           kit_filter_buf_.data(), kit_filter_buf_.size());
  ImGui::SameLine();
  int f_val = static_cast<int>(kit_gallery_filter_);
  static constexpr std::array<std::pair<KitGalleryFilter, const char*>, 4>
      kFilterLabels = {{{KitGalleryFilter::kAll, "All"},
                        {KitGalleryFilter::kInUse, "In Use"},
                        {KitGalleryFilter::kHasWords, "Has Words"},
                        {KitGalleryFilter::kUnassigned, "Unused"}}};
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::BeginCombo("##KitUsageFilter", kFilterLabels[f_val].second)) {
    for (const auto& [filter, label] : kFilterLabels) {
      if (ImGui::Selectable(label, filter == kit_gallery_filter_))
        kit_gallery_filter_ = filter;
    }
    ImGui::EndCombo();
  }

  const std::string filter_lower =
      absl::AsciiStrToLower(kit_filter_buf_.data());
  std::vector<size_t> visible_indices;
  visible_indices.reserve(gallery_items_.size());
  for (size_t idx = 0; idx < gallery_items_.size(); ++idx) {
    const auto& item = gallery_items_[idx];
    if (!filter_lower.empty()) {
      const bool match_id =
          absl::StrContains(absl::AsciiStrToLower(item.id), filter_lower);
      const bool match_label =
          absl::StrContains(absl::AsciiStrToLower(item.label), filter_lower);
      const bool match_profile = absl::StrContains(
          absl::AsciiStrToLower(item.profile_name), filter_lower);
      if (!match_id && !match_label && !match_profile) {
        continue;
      }
    }
    if (kit_gallery_filter_ == KitGalleryFilter::kAll) {
      visible_indices.push_back(idx);
      continue;
    }
    KitGalleryEntry& entry = GalleryEntry(idx);
    const zelda3::WallKitUsage usage = zelda3::FindWallKitUsage(
        item.kit_name.empty() ? item.id : item.kit_name, manifest_,
        WordsFileStemForItem(idx));
    const bool has_words =
        (entry.source.has_value() && entry.source->words_file.has_value()) ||
        (entry.resolved_profile.has_value() &&
         !entry.resolved_profile->class_words.empty());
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

  ImGui::TextWrapped("%zu of %zu kits", visible_indices.size(),
                     gallery_items_.size());

  if (visible_indices.empty()) {
    ImGui::TextDisabled("No wall kits match the current filter.");
    return;
  }

  kit_thumb_cache_->BeginFrame();
  const bool reveal_room_kit = gallery_room_id_ != room.id();
  if (reveal_room_kit) {
    gallery_room_id_ = room.id();
    const std::string kit =
        project_wall_kit_resolver_
            ? project_wall_kit_resolver_->KitNameForRoom(room.id())
            : "";
    gallery_selection_.clear();
    for (auto index : visible_indices) {
      if (!kit.empty() && gallery_items_[index].kit_name == kit) {
        gallery_selection_ = gallery_items_[index].id;
        break;
      }
    }
  }
  const auto selected = std::find_if(
      visible_indices.begin(), visible_indices.end(), [&](size_t index) {
        return gallery_items_[index].id == gallery_selection_;
      });
  size_t current =
      selected == visible_indices.end() ? visible_indices.front() : *selected;
  const bool wide =
      ImGui::GetContentRegionAvail().x >= 41.0f * ImGui::GetFontSize();
  const bool table =
      wide && ImGui::BeginTable("##KitBrowser", 2,
                                ImGuiTableFlags_Resizable |
                                    ImGuiTableFlags_BordersInnerV |
                                    ImGuiTableFlags_SizingStretchProp);
  if (table) {
    ImGui::TableSetupColumn("Kits", ImGuiTableColumnFlags_WidthStretch, 0.4f);
    ImGui::TableSetupColumn("Artwork", ImGuiTableColumnFlags_WidthStretch,
                            0.6f);
    ImGui::TableNextColumn();
  }
  ImGui::SetNextItemWidth(-1.0f);
  const bool list =
      table ? ImGui::BeginListBox(
                  "##KitList",
                  ImVec2(-1, std::max(ImGui::GetFrameHeight() * 4,
                                      ImGui::GetContentRegionAvail().y)))
            : ImGui::BeginCombo("##KitList",
                                gallery_items_[current].label.c_str());
  if (list) {
    for (auto index : visible_indices) {
      const auto& item = gallery_items_[index];
      gui::IdScope id(item.id.c_str());
      if (ImGui::Selectable(item.label.c_str(), current == index)) {
        current = index;
        gallery_selection_ = item.id;
      }
      if (ImGui::IsItemHovered() && ImGui::CalcTextSize(item.label.c_str()).x >
                                        ImGui::GetContentRegionAvail().x)
        ImGui::SetTooltip("%s", item.label.c_str());
      if (current == index) {
        if (!table)
          ImGui::SetItemDefaultFocus();
        else if (reveal_room_kit)
          ImGui::SetScrollHereY(0.5f);
      }
    }
    if (table)
      ImGui::EndListBox();
    else
      ImGui::EndCombo();
  }
  if (table)
    ImGui::TableNextColumn();
  DrawKitCard(
      room, current,
      std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 23.0f));
  if (table)
    ImGui::EndTable();
}

void DungeonWallKitStudioPanel::DrawKitCard(zelda3::Room& room,
                                            size_t item_index, float width) {
  if (item_index >= gallery_items_.size()) {
    return;
  }
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const GalleryKitItem& item = gallery_items_[item_index];
  KitGalleryEntry& entry = GalleryEntry(item_index);
  EnsureCornerPreviewBitmap(room, item_index, entry);
  const bool trying = try_on_item_ == item_index;
  gui::IdScope card_scope(item.id.c_str());

  const core::CustomGfxAsset* asset_ptr =
      (item.asset_index.has_value() && custom_gfx_manifest_.has_value() &&
       *item.asset_index < custom_gfx_manifest_->assets.size())
          ? &custom_gfx_manifest_->assets[*item.asset_index]
          : nullptr;

  std::string shared_owner;
  if (!asset_ptr && project_wall_kit_resolver_ && custom_gfx_manifest_ &&
      !item.kit_name.empty()) {
    const auto owner =
        project_wall_kit_resolver_->GraphicsSourceKitName(item.kit_name);
    if (owner.ok()) {
      for (const auto& candidate : custom_gfx_manifest_->assets) {
        if (candidate.wall_kit_name == *owner && !candidate.pages.empty()) {
          asset_ptr = &candidate;
          shared_owner = *owner;
          break;
        }
      }
    }
  }
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const float total_w = std::max(64.0f, width);
  const float corner_sz =
      entry.corner_has_words ? std::clamp(total_w * 0.36f, 44.0f, 68.0f) : 0.0f;
  const float gap = corner_sz > 0.0f ? 6.0f : 0.0f;
  const float thumb_w = std::max(48.0f, total_w - corner_sz - gap);
  const ImVec2 block_min = ImGui::GetCursorScreenPos();
  float block_max_y = block_min.y;

  if (corner_sz > 0.0f) {
    const ImVec2 c_min = block_min;
    const ImVec2 c_max(c_min.x + corner_sz, c_min.y + corner_sz);
    DrawIndexedBitmapOrFallback(draw, entry.corner_bitmap,
                                entry.corner_bitmap.palette(), c_min, c_max);
    draw->AddRect(c_min, c_max, ImGui::GetColorU32(ImGuiCol_Border));
    ImGui::SetCursorScreenPos(c_min);
    ImGui::Dummy(ImVec2(corner_sz, corner_sz));
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Composite wall-corner preview ($100/$001/$061)");
    }
    block_max_y = std::max(block_max_y, c_max.y);
  }

  ImVec2 page_cursor = corner_sz > 0.0f
                           ? ImVec2(block_min.x + corner_sz + gap, block_min.y)
                           : block_min;
  if (asset_ptr != nullptr && !asset_ptr->pages.empty()) {
    const size_t shown_pages = std::min<size_t>(asset_ptr->pages.size(), 3);
    for (size_t page = 0; page < shown_pages; ++page) {
      const CustomGfxPagePreview* preview =
          kit_thumb_cache_->GetOrLoad(*custom_gfx_manifest_, *asset_ptr, page);
      float aspect = 0.25f;
      if (preview != nullptr && preview->width > 0 && preview->height > 0) {
        aspect = static_cast<float>(preview->height) /
                 static_cast<float>(preview->width);
      }
      const ImVec2 min = page_cursor;
      const ImVec2 max(min.x + thumb_w, min.y + thumb_w * aspect);
      DrawCheckerboardBackdrop(draw, min, max);
      DrawCustomPageThumbnail(draw, preview, min, max);
      ImGui::SetCursorScreenPos(min);
      ImGui::Dummy(ImVec2(thumb_w, max.y - min.y));
      if (ImGui::IsItemHovered()) {
        const std::string label = page < asset_ptr->pages.size() &&
                                          !asset_ptr->pages[page].label.empty()
                                      ? asset_ptr->pages[page].label
                                      : absl::StrFormat("Page %zu", page + 1);
        if (preview != nullptr && preview->failed) {
          ImGui::SetTooltip("%s\n%s", label.c_str(), preview->error.c_str());
        } else {
          ImGui::SetTooltip("%s", label.c_str());
        }
      }
      page_cursor.y = max.y + 2.0f;
      block_max_y = std::max(block_max_y, max.y);
    }
  } else if (!entry.sheet_bitmaps.empty()) {
    for (size_t s = 0; s < entry.sheet_bitmaps.size(); ++s) {
      const auto& bmp = entry.sheet_bitmaps[s];
      const ImVec2 min = page_cursor;
      const ImVec2 max(min.x + thumb_w, min.y + thumb_w * 0.25f);
      DrawIndexedBitmapOrFallback(draw, bmp, bmp.palette(), min, max);
      ImGui::SetCursorScreenPos(min);
      ImGui::Dummy(ImVec2(thumb_w, max.y - min.y));
      page_cursor.y = max.y + 2.0f;
      block_max_y = std::max(block_max_y, max.y);
    }
  }

  ImGui::SetCursorScreenPos(ImVec2(block_min.x, block_max_y + 4.0f));
  if (trying && block_max_y > block_min.y) {
    draw->AddRect(block_min, ImVec2(block_min.x + total_w, block_max_y),
                  ImGui::GetColorU32(static_cast<ImVec4>(theme.accent)), 0.0f,
                  2.0f);
  }

  ImGui::TextWrapped("%s", item.label.c_str());
  if (!shared_owner.empty())
    ImGui::TextWrapped("Artwork shared with %s", shared_owner.c_str());
  const size_t page_count =
      asset_ptr != nullptr
          ? asset_ptr->pages.size()
          : (entry.resolved_profile.has_value()
                 ? entry.resolved_profile->sheet_overrides.size()
                 : 0);
  if (asset_ptr) {
    const size_t palettes =
        (!asset_ptr->yaze_pal.empty() ? 1u : 0u) +
        std::count_if(asset_ptr->companion_pals.begin(),
                      asset_ptr->companion_pals.end(),
                      [](const auto& pair) { return !pair.second.empty(); });
    ImGui::TextDisabled("%zu graphics pages · %zu palette sources", page_count,
                        palettes);
  } else {
    ImGui::TextDisabled("%zu graphics sheets", page_count);
  }

  const zelda3::WallKitUsage usage =
      zelda3::FindWallKitUsage(item.kit_name.empty() ? item.id : item.kit_name,
                               manifest_, WordsFileStemForItem(item_index));
  const bool used_here = std::find(usage.rooms.begin(), usage.rooms.end(),
                                   room.id()) != usage.rooms.end();
  if (used_here) {
    ImGui::TextColored(gui::GetSuccessColor(),
                       ICON_MD_CHECK_CIRCLE " Room $%03X uses this kit",
                       room.id());
  }
  const std::string usage_text = zelda3::FormatWallKitUsage(usage);
  if (ImGui::TreeNode("Rooms using this kit")) {
    ImGui::TextWrapped("%s", usage_text.c_str());
    ImGui::TreePop();
  }

  const bool has_words =
      (entry.source.has_value() && entry.source->words_file.has_value()) ||
      (entry.resolved_profile.has_value() &&
       !entry.resolved_profile->class_words.empty());
  if (!entry.load_error.empty() && !entry.resolved_profile.has_value()) {
    ImGui::TextColored(gui::GetErrorColor(), "Cannot preview: %s",
                       entry.load_error.c_str());
  } else if (!entry.profile_load_error.empty() && !entry.source.has_value()) {
    ImGui::TextColored(gui::GetErrorColor(), "Cannot preview: %s",
                       entry.profile_load_error.c_str());
  } else if (!has_words) {
    ImGui::TextColored(gui::GetWarningColor(), ICON_MD_INFO
                       " No words file: try-on keeps the room's "
                       "current wall words.");
  }

  const bool can_try =
      (entry.source.has_value() && !entry.source->pages.empty()) ||
      entry.resolved_profile.has_value();
  if (trying) {
    if (ImGui::SmallButton(ICON_MD_STOP " Stop preview")) {
      StopKitTryOn(room);
    }
  } else {
    {
      gui::DisabledScope try_dis(!can_try);
      if (ImGui::SmallButton(ICON_MD_VISIBILITY " Try on")) {
        StartKitTryOn(room, item_index);
      }
    }
    if (!can_try && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      const char* err_msg = !entry.load_error.empty() ? entry.load_error.c_str()
                            : !entry.profile_load_error.empty()
                                ? entry.profile_load_error.c_str()
                                : "This kit has no graphics pages or profile.";
      ImGui::SetTooltip("%s", err_msg);
    }
  }
  if (asset_ptr != nullptr) {
    ImGui::SameLine();
    if (ImGui::SmallButton("Open")) {
      if (auto* bus = ContentRegistry::Context::event_bus()) {
        bus->Publish(JumpToCustomSheetRequestEvent::Create(asset_ptr->id));
      }
    }
    if (!asset_ptr->pages.empty()) {
      ImGui::SameLine();
      if (ImGui::SmallButton("Edit graphics"))
        ImGui::OpenPopup("Source pages");
      if (ImGui::BeginPopup("Source pages")) {
        for (size_t i = 0; i < asset_ptr->pages.size(); ++i) {
          const auto& page = asset_ptr->pages[i];
          std::string label = page.label;
          if (!page.graphics_owner.empty() &&
              page.graphics_owner != asset_ptr->wall_kit_name)
            absl::StrAppend(&label, " (shared with ", page.graphics_owner, ")");
          if (ImGui::MenuItem(label.c_str())) {
            if (auto* bus = ContentRegistry::Context::event_bus())
              bus->Publish(JumpToCustomSheetRequestEvent::Create(asset_ptr->id,
                                                                 i, true));
          }
        }
        ImGui::EndPopup();
      }
    }
  }
  if (asset_ptr != nullptr && !asset_ptr->wall_kit_name.empty() &&
      asset_ptr->editable_palette) {
    DrawKitPaletteEditor(*asset_ptr);
  }

  if (manifest_.loaded() &&
      manifest_.kind() ==
          zelda3::DungeonStyleManifest::Kind::kWallProfileGroups &&
      !used_here) {
    const std::string words_rel =
        (entry.source.has_value() && entry.source->words_file.has_value())
            ? entry.source->words_file->filename().string()
            : std::string();
    const bool can_assign = usage.profile.has_value() ||
                            !item.profile_name.empty() || !words_rel.empty();
    gui::DisabledScope assign_dis(!can_assign);
    const char* btn_lbl = usage.groups.empty() && usage.profile.has_value()
                              ? ICON_MD_LINK " Bind Room"
                              : ICON_MD_ADD_LINK " Assign Room";
    if (ImGui::SmallButton(btn_lbl)) {
      const std::string_view assign_profile =
          usage.profile.has_value() ? std::string_view(usage.profile->name)
                                    : std::string_view(item.profile_name);
      const auto st = AssignKitOrProfileToRoom(
          room.id(), item.kit_name.empty() ? item.id : item.kit_name,
          assign_profile, words_rel);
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
      studio_page_ = StudioPage::Patterns;
      pattern_target_ = PatternStudioTarget::kWalls;
    }
  }
}

void DungeonWallKitStudioPanel::StartKitTryOn(zelda3::Room& room,
                                              size_t item_index) {
  if (try_on_item_.has_value() && try_on_room_id_ != room.id()) {
    if (auto* old_room = rooms_ != nullptr
                             ? rooms_->GetIfMaterialized(try_on_room_id_)
                             : nullptr) {
      StopKitTryOn(*old_room);
    }
    try_on_item_.reset();
  }
  if (!try_on_item_.has_value()) {
    try_on_prior_mode_ = room.wall_kit_preview_mode();
    try_on_prior_forced_id_ = room.forced_wall_kit_profile_id();
    try_on_prior_custom_profile_ =
        try_on_prior_mode_ == zelda3::Room::WallKitPreviewMode::kCustomProfile
            ? room.compiled_wall_profile()
            : std::nullopt;
    try_on_prior_fallback_ = room.project_wall_profile_fallback();
  }
  try_on_item_ = item_index;
  try_on_room_id_ = room.id();
  try_on_variant_ = -1;
  ApplyKitTryOn(room);
}

void DungeonWallKitStudioPanel::ApplyKitTryOn(zelda3::Room& room) {
  if (!try_on_item_.has_value() || *try_on_item_ >= gallery_items_.size()) {
    return;
  }
  const GalleryKitItem& item = gallery_items_[*try_on_item_];
  KitGalleryEntry& entry = GalleryEntry(*try_on_item_);

  // Always prefer freshly resolved WallKitRoomProfile when a project resolver
  // is bound and ROM is loaded so char_map, slot6_high_palette, sync_style,
  // expanded_palette_words, sheet_overrides, and sheet_window_remaps apply.
  std::optional<zelda3::WallKitRoomProfile> resolved_profile =
      entry.resolved_profile;
  if (!resolved_profile.has_value() && project_wall_kit_resolver_.has_value() &&
      rom_ != nullptr && rom_->is_loaded() &&
      (!item.kit_name.empty() || !item.profile_name.empty())) {
    auto prof_or =
        !item.kit_name.empty()
            ? project_wall_kit_resolver_->ResolveForKit(item.kit_name, *rom_)
            : project_wall_kit_resolver_->ResolveForProfile(item.profile_name,
                                                            *rom_);
    if (prof_or.ok() && prof_or->has_value()) {
      entry.resolved_profile = *prof_or;
      resolved_profile = *prof_or;
    } else if (!prof_or.ok()) {
      entry.profile_load_error = std::string(prof_or.status().message());
    }
  }

  if (!entry.source.has_value() && !resolved_profile.has_value()) {
    edit_status_ =
        absl::StrCat("Kit preview failed: ", !entry.load_error.empty()
                                                 ? entry.load_error
                                                 : entry.profile_load_error);
    edit_status_is_error_ = true;
    StopKitTryOn(room);
    return;
  }

  std::optional<std::array<uint16_t, 16>> variant;
  std::string variant_name;
  if (entry.source.has_value() && try_on_variant_ >= 0 &&
      static_cast<size_t>(try_on_variant_) <
          entry.source->palette_files.size()) {
    const auto& file =
        entry.source->palette_files[static_cast<size_t>(try_on_variant_)];
    variant = file.words;
    variant_name = file.name;
  }

  std::map<uint16_t, std::vector<uint16_t>> class_words_override;
  std::string words_warning;
  if (!resolved_profile.has_value() || resolved_profile->class_words.empty()) {
    if (entry.source.has_value() && entry.source->words_file.has_value()) {
      auto words =
          zelda3::DungeonWallWordsFile::LoadFromFile(*entry.source->words_file);
      if (words.ok() && words->loaded()) {
        class_words_override = words->classes();
      } else {
        words_warning = absl::StrCat(
            "Words file not used: ",
            entry.source->words_file->filename().string(),
            words.ok() ? " is empty"
                       : absl::StrCat(" (", words.status().message(), ")"));
      }
    }
  }

  if (!resolved_profile.has_value() && class_words_override.empty()) {
    RestoreWallMode(room, try_on_prior_mode_, try_on_prior_forced_id_,
                    try_on_prior_custom_profile_, words_file_);
  }

  const std::span<const zelda3::WallKitPageSheet> pages =
      entry.source.has_value()
          ? std::span<const zelda3::WallKitPageSheet>(entry.source->pages)
          : std::span<const zelda3::WallKitPageSheet>();

  zelda3::WallKitRoomPreviewResult preview_res =
      zelda3::ApplyWallKitPreviewToRoom(
          room, zelda3::WallKitRoomPreviewRequest{
                    .pages = pages,
                    .profile = resolved_profile.has_value() ? &resolved_profile
                                                            : nullptr,
                    .class_words_override = std::move(class_words_override),
                    .primary_palette_variant = variant,
                    .variant_name = variant_name,
                    .render = true,
                });

  try_on_notes_ = std::move(preview_res.notes);
  if (entry.source.has_value()) {
    try_on_notes_.insert(try_on_notes_.end(), entry.source->warnings.begin(),
                         entry.source->warnings.end());
  }
  if (!words_warning.empty()) {
    try_on_notes_.push_back(std::move(words_warning));
  }
  try_on_words_applied_ = preview_res.applied_words;
  if (!preview_res.graphics_status.ok()) {
    edit_status_ = std::string(preview_res.graphics_status.message());
    edit_status_is_error_ = true;
  }

  if (on_preview_changed_) {
    on_preview_changed_(room.id());
  }
}

void DungeonWallKitStudioPanel::StopKitTryOn(zelda3::Room& room) {
  room.SetProjectWallProfileFallback(try_on_prior_fallback_);
  zelda3::ClearWallKitPreviewFromRoom(
      room, static_cast<uint8_t>(try_on_prior_mode_), try_on_prior_forced_id_,
      try_on_prior_custom_profile_, /*render=*/true);
  if (try_on_prior_mode_ == zelda3::Room::WallKitPreviewMode::kCustomProfile &&
      !try_on_prior_custom_profile_.has_value()) {
    RestoreWallMode(room, try_on_prior_mode_, try_on_prior_forced_id_,
                    try_on_prior_custom_profile_, words_file_);
    room.LoadRoomGraphics();
    room.RenderRoomGraphics();
  }
  try_on_item_.reset();
  try_on_room_id_ = -1;
  try_on_variant_ = -1;
  try_on_words_applied_ = false;
  try_on_notes_.clear();
  try_on_prior_custom_profile_.reset();
  try_on_prior_fallback_.reset();
  if (on_preview_changed_) {
    on_preview_changed_(room.id());
  }
}

absl::Status DungeonWallKitStudioPanel::BeginKitPaletteEdit(
    const core::CustomGfxAsset& asset, const std::string& key) {
  if (!custom_gfx_manifest_ || asset.wall_kit_name.empty() ||
      !asset.editable_palette ||
      (asset.editable_palette_keys &&
       std::find(asset.editable_palette_keys->begin(),
                 asset.editable_palette_keys->end(),
                 key) == asset.editable_palette_keys->end())) {
    return absl::FailedPreconditionError(
        "This palette has no editable runtime row");
  }
  if (key != "primary" && !asset.companion_pals.contains(key)) {
    return absl::NotFoundError("Unknown kit palette " + key);
  }
  core::CustomGfxPage page;
  page.palette_key = key;
  auto path =
      core::ResolveCustomGfxPalettePath(*custom_gfx_manifest_, asset, page);
  if (!path.ok())
    return path.status();
  auto words = core::LoadBgr555PaletteFile(*path);
  if (!words.ok())
    return words.status();
  kit_palette_edit_ = KitPaletteEdit{asset.id, key, *words, *words};
  edit_status_.clear();
  return absl::OkStatus();
}

absl::Status DungeonWallKitStudioPanel::SaveKitPaletteEdit() {
  if (!kit_palette_edit_ || cli_task_active_ || bound_code_folder_.empty()) {
    return absl::FailedPreconditionError("No kit palette is ready to publish");
  }
  auto& edit = *kit_palette_edit_;
  auto encode = [](const std::array<uint16_t, 16>& words) {
    std::string value;
    for (uint16_t word : words) {
      if (!value.empty())
        value += ',';
      absl::StrAppendFormat(&value, "%04X", word);
    }
    return value;
  };
#ifdef _WIN32
  // cmd.exe does not interpret POSIX single quotes. Palette identifiers are
  // tokens, so reject characters that cmd.exe could interpret as shell syntax.
  constexpr std::string_view kIdentifierChars =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-";
  if (edit.asset_id.empty() || edit.key.empty() ||
      edit.asset_id.find_first_not_of(kIdentifierChars) != std::string::npos ||
      edit.key.find_first_not_of(kIdentifierChars) != std::string::npos) {
    return absl::InvalidArgumentError("Invalid kit palette identifier");
  }
  const auto& asset_arg = edit.asset_id;
  const auto& key_arg = edit.key;
#else
  const auto asset_arg = ShellQuoteSingle(edit.asset_id);
  const auto key_arg = ShellQuoteSingle(edit.key);
#endif
  const std::string cmd = absl::StrCat(
      "python3 Scripts/Generate/sync_yaze_editable_art.py --import ", asset_arg,
      " --palette-key ", key_arg, " --palette-words ", encode(edit.colors),
      " --expected-palette-words ", encode(edit.original));
  absl::Status status =
      cli_task_.Start(cmd, bound_code_folder_, {},
                      BackgroundCommandLifetime::kContainedChildTree,
                      BackgroundCommandShell::kNonLogin);
  if (status.ok()) {
    cli_task_active_ = true;
    cli_task_reload_after_ = false;
    cli_task_label_ = "Kit palette save";
    edit.publishing = true;
  }
  return status;
}

void DungeonWallKitStudioPanel::DrawKitPaletteEditor(
    const core::CustomGfxAsset& asset) {
  if (ImGui::SmallButton("Edit kit colors"))
    ImGui::OpenPopup("Kit palette rows");
  std::string selected_key;
  if (ImGui::BeginPopup("Kit palette rows")) {
    auto draw_key = [&](const std::string& key, const std::string& path) {
      if (path.empty())
        return;
      const bool writable =
          !asset.editable_palette_keys ||
          std::find(asset.editable_palette_keys->begin(),
                    asset.editable_palette_keys->end(),
                    key) != asset.editable_palette_keys->end();
      auto label =
          key + " (" + std::filesystem::path(path).filename().string() + ")";
      if (ImGui::MenuItem(label.c_str(), nullptr, false,
                          writable && !cli_task_active_))
        selected_key = key;
    };
    draw_key("primary", asset.yaze_pal);
    for (const auto& [key, path] : asset.companion_pals)
      draw_key(key, path);
    ImGui::EndPopup();
  }
  if (!selected_key.empty()) {
    const auto status = BeginKitPaletteEdit(asset, selected_key);
    if (status.ok())
      ImGui::OpenPopup("Edit kit palette");
    else {
      edit_status_ = std::string(status.message());
      edit_status_is_error_ = true;
    }
  }
  if (!ImGui::BeginPopupModal("Edit kit palette", nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize))
    return;
  if (!kit_palette_edit_ || kit_palette_edit_->asset_id != asset.id) {
    ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return;
  }
  auto& edit = *kit_palette_edit_;
  ImGui::TextWrapped("%s / %s", asset.label.c_str(), edit.key.c_str());
  if (!asset.wall_kit_palette_owner.empty())
    ImGui::TextDisabled("Palette source: %s",
                        asset.wall_kit_palette_owner.c_str());
  {
    gui::DisabledScope busy(edit.publishing);
    for (int i = 1; i < 16; ++i) {
      if (!core::IsCustomGfxIndexAllowed(asset, i))
        continue;
      gui::IdScope color_scope(i);
      ImVec4 color = gfx::SnesTo8bppColor(edit.colors[i]);
      if (ImGui::ColorEdit3(absl::StrFormat("Color %d", i).c_str(), &color.x))
        edit.colors[i] = gfx::SnesColor(color).snes();
    }
    if (ImGui::Button("Import .pal")) {
      const std::string path = util::FileDialogWrapper::ShowOpenFileDialog(
          {{{"SNES palette", "pal"}}});
      if (!path.empty()) {
        const auto words = core::LoadBgr555PaletteFile(path);
        if (words.ok()) {
          for (int i = 1; i < 16; ++i)
            if (core::IsCustomGfxIndexAllowed(asset, i))
              edit.colors[i] = (*words)[i];
        } else {
          edit_status_ = std::string(words.status().message());
          edit_status_is_error_ = true;
        }
      }
    }
    ImGui::SameLine();
    {
      gui::DisabledScope clean(edit.colors == edit.original ||
                               cli_task_active_);
      if (ImGui::Button("Save kit palette")) {
        const auto status = SaveKitPaletteEdit();
        edit_status_ = status.ok() ? "Saving kit palette..."
                                   : std::string(status.message());
        edit_status_is_error_ = !status.ok();
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
      kit_palette_edit_.reset();
      ImGui::CloseCurrentPopup();
    }
  }
  if (!edit_status_.empty())
    ImGui::TextWrapped("%s", edit_status_.c_str());
  ImGui::EndPopup();
}

void DungeonWallKitStudioPanel::DrawKitTryOnBanner(zelda3::Room& room) {
  if (!try_on_item_.has_value() || try_on_room_id_ != room.id() ||
      *try_on_item_ >= gallery_items_.size()) {
    return;
  }
  const GalleryKitItem& item = gallery_items_[*try_on_item_];
  KitGalleryEntry& entry = GalleryEntry(*try_on_item_);
  gui::IdScope banner_scope("##KitTryOnBanner");

  ImGui::Separator();
  {
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(gui::GetInfoColor(),
                       ICON_MD_VISIBILITY
                       " Trying kit '%s' on room $%03X. "
                       "Preview only; nothing is saved.",
                       item.label.c_str(), room.id());
  }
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
      const auto st = AssignKitOrProfileToRoom(
          room.id(), item.kit_name.empty() ? item.id : item.kit_name,
          item.profile_name, words_rel);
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
      studio_page_ = StudioPage::Patterns;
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
    if (entry.source.has_value() && entry.source->words_file.has_value()) {
      ImGui::TextDisabled(
          "Wall words: kit file %s",
          entry.source->words_file->filename().string().c_str());
    } else if (!item.profile_name.empty()) {
      ImGui::TextDisabled("Wall words: profile '%s'",
                          item.profile_name.c_str());
    } else {
      ImGui::TextDisabled("Wall words: kit profile");
    }
  } else {
    ImGui::TextDisabled(
        "Wall words: the room's current profile (kit has no words file)");
  }
  for (const auto& note : try_on_notes_) {
    gui::TextWrapScope wrap(0.0f);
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

  ImGui::TextColored(static_cast<ImVec4>(theme.accent), "Construction review");
  for (const auto& finding : construction_findings_)
    ImGui::TextWrapped("%s", finding.message.c_str());
  // Re-Audit sees only the open room, so say what a clean result leaves out.
  // The icon and color keep the note from reading as one more finding.
  {
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(static_cast<ImVec4>(theme.warning), "%s %s",
                       ICON_MD_INFO, zelda3::kPreviousVersionNotComparedNote);
  }
  ImGui::Separator();

  // --- Section 1: Staircase Destination & Reciprocity Audit ---
  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_STAIRS " Staircase Destinations & Reciprocity");
  ImGui::TextDisabled(
      "Stair objects in room: %d  |  Configured slots: %d/4 (%d unused)  |  "
      "Warnings: %d",
      stair_audit_.stair_object_count, stair_audit_.configured_count,
      stair_audit_.unused_count, stair_audit_.warning_count);
  if (!stair_slot_use_error_.empty()) {
    ImGui::TextColored(static_cast<ImVec4>(theme.warning),
                       ICON_MD_INFO
                       " Could not tell which slots a stair "
                       "uses (%s). Fix is off.",
                       stair_slot_use_error_.c_str());
  }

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
      if (!slot.is_configured ||
          slot.use == zelda3::RoomStairSlotUse::kUnused ||
          slot.use == zelda3::RoomStairSlotUse::kTeleportDoor ||
          slot.use == zelda3::RoomStairSlotUse::kWarpTag) {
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
      if (slot.suggested_return_room.has_value() && on_metadata_edit_ &&
          stair_slot_use_error_.empty()) {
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
  } else if (stair_audit_.incoming_unclassified_rooms.empty()) {
    ImGui::TextDisabled("No other rooms point a staircase into $%03X.",
                        current_room_id_);
  } else {
    ImGui::TextDisabled("No classified rooms point a staircase into $%03X.",
                        current_room_id_);
  }
  if (!stair_audit_.incoming_unclassified_rooms.empty()) {
    gui::IdScope unclass_scope("UnclassifiedIncoming");
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(static_cast<ImVec4>(theme.warning),
                       ICON_MD_INFO
                       " Unclassified rooms with a header byte targeting $%03X "
                       "(excluded from incoming stairs and Fix):",
                       current_room_id_);
    for (const auto& entry : stair_audit_.incoming_unclassified_rooms) {
      gui::IdScope unclass_id(entry.room_id);
      const std::string btn = absl::StrFormat("$%03X", entry.room_id);
      if (on_jump_to_room_) {
        if (ImGui::SmallButton(btn.c_str())) {
          on_jump_to_room_(entry.room_id);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", entry.reason.c_str());
      } else {
        ImGui::TextDisabled("$%03X: %s", entry.room_id, entry.reason.c_str());
      }
    }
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

void DungeonWallKitStudioPanel::SelectJointCell(int tile_x, int tile_y) {
  const int next_x = std::clamp(tile_x, 0, 63);
  const int next_y = std::clamp(tile_y, 0, 63);
  if (joint_tile_x_ != next_x || joint_tile_y_ != next_y) {
    joint_tile_x_ = next_x;
    joint_tile_y_ = next_y;
    joint_cache_valid_ = false;
  }
}

void DungeonWallKitStudioPanel::SetJointLayerFilter(
    zelda3::WallJointLayerFilter filter) {
  if (joint_layer_filter_ != filter) {
    joint_layer_filter_ = filter;
    joint_cache_valid_ = false;
  }
}

void DungeonWallKitStudioPanel::SetJointPreviewRadius(int radius) {
  const int clamped = std::clamp(radius, 0, 8);
  if (joint_preview_radius_ != clamped) {
    joint_preview_radius_ = clamped;
    joint_cache_valid_ = false;
  }
}

void DungeonWallKitStudioPanel::InspectCurrentJoint(zelda3::Room& room,
                                                    bool scan_usage) {
  if (rom_ == nullptr || !rom_->is_loaded()) {
    joint_result_.reset();
    joint_error_ = "Load a ROM to inspect wall joints.";
    joint_cache_valid_ = false;
    return;
  }

  JointInspectCacheKey key;
  key.rom = rom_;
  key.room_id = room.id();
  key.tile_x = joint_tile_x_;
  key.tile_y = joint_tile_y_;
  key.layer = static_cast<uint8_t>(joint_layer_filter_);
  key.radius = joint_preview_radius_;
  key.rom_revision = rom_->object_tile_revision();
  key.preview_mode = static_cast<uint8_t>(room.wall_kit_preview_mode());
  key.forced_profile_id = room.forced_wall_kit_profile_id();
  key.scan_usage = scan_usage;
  key.code_folder = bound_code_folder_;

  if (joint_cache_valid_ && joint_cache_key_ == key && !scan_usage) {
    return;
  }

  zelda3::WallJointInspectRequest req;
  req.rom = rom_;
  req.loaded_room = &room;
  req.room_id = room.id();
  req.tile_x = joint_tile_x_;
  req.tile_y = joint_tile_y_;
  req.layer = joint_layer_filter_;
  req.code_folder = bound_code_folder_;
  req.ignore_legacy_tile_patterns = room.ignore_tile_patterns_preview();
  if (!live_pattern_word_overrides_.empty()) {
    req.tile_pattern_word_overrides = &live_pattern_word_overrides_;
  }
  req.neighborhood_radius = joint_preview_radius_;
  req.scan_character_usage = scan_usage;

  auto res_or = zelda3::InspectWallJoint(req);
  if (!res_or.ok()) {
    joint_result_.reset();
    joint_error_ = std::string(res_or.status().message());
    joint_cache_valid_ = false;
    return;
  }
  joint_result_ = std::move(*res_or);
  joint_error_.clear();
  joint_cache_key_ = std::move(key);
  joint_cache_valid_ = true;
}

bool DungeonWallKitStudioPanel::NavigateJointToPatternEditor(
    zelda3::Room& room) {
  InspectCurrentJoint(room, /*scan_usage=*/false);
  if (!joint_result_.has_value()) {
    return false;
  }
  const auto& res = *joint_result_;
  if (!res.editable_words_file.empty() && res.editable_class_id.has_value()) {
    if (std::string(words_path_buf_.data()) != res.editable_words_file ||
        !words_file_.loaded()) {
      LoadWordsFilePath(std::filesystem::path(res.editable_words_file));
    }
    pattern_target_ = PatternStudioTarget::kWalls;
    selected_class_id_ = *res.editable_class_id;
    const int pat_idx = res.editable_pattern_index.value_or(0);
    selected_word_index_ = pat_idx;
    selected_pattern_cell_index_ = pat_idx;
    studio_page_ = StudioPage::Patterns;
    return true;
  }
  if (res.editable_door_direction.has_value() &&
      res.editable_door_type.has_value()) {
    pattern_target_ = PatternStudioTarget::kDoors;
    selected_door_dir_ = *res.editable_door_direction;
    selected_door_type_ = *res.editable_door_type;
    selected_pattern_cell_index_ = res.editable_pattern_index.value_or(0);
    studio_page_ = StudioPage::Patterns;
    return true;
  }
  if (res.editable_class_id.has_value()) {
    pattern_target_ = PatternStudioTarget::kObjects;
    selected_object_id_ = static_cast<int16_t>(*res.editable_class_id);
    selected_pattern_cell_index_ = res.editable_pattern_index.value_or(0);
    studio_page_ = StudioPage::Patterns;
    return true;
  }
  return false;
}

void DungeonWallKitStudioPanel::DrawActionReview(zelda3::Room& room) {
  auto& state = action_review_;
  if (state.room != room.id()) {
    state = {};
    state.room = room.id();
  }
  if (!ImGui::CollapsingHeader("Review player action##DungeonActionReview"))
    return;
  ImGui::PushID("DungeonActionReview");
  ImGui::TextWrapped(
      "Plan one action in this room. Select a tile in the inspector and assign "
      "it below, or enter Tile8 X and Y. Each sample extends two tiles across "
      "and down. Notes and snapshots last until you switch rooms.");
  ImGui::InputText("Player action", state.action.data(), state.action.size());
  ImGui::InputText("Cost of a wrong try", state.cost.data(), state.cost.size());
  bool changed =
      ImGui::Checkbox("Check lower collision plane", &state.plan.lower);
  for (size_t i = 0; i < state.plan.points.size(); ++i) {
    ImGui::PushID(static_cast<int>(i));
    auto& point = state.plan.points[i];
    int xy[] = {point.x, point.y};
    ImGui::SetNextItemWidth(8 * ImGui::GetFontSize());
    if (ImGui::InputInt2("##cell", xy)) {
      point = {xy[0], xy[1]};
      changed = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Use tile")) {
      point = {joint_tile_x_, joint_tile_y_};
      changed = true;
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(zelda3::kActionLabels[i]);
    ImGui::PopID();
  }
  if (changed) {
    state.latest.reset();
    state.before.reset();
    state.error.clear();
  }
  ImGui::TextWrapped(
      "Leave recovery or protected area at -1,-1 to omit. "
      "Changing coordinates clears snapshots.");
  const bool capture = ImGui::Button("Capture before");
  ImGui::SameLine();
  const bool inspect = ImGui::Button("Inspect now");
  if (capture || inspect) {
    zelda3::WallJointInspectRequest req;
    req.rom = rom_;
    req.loaded_room = &room;
    req.room_id = room.id();
    req.code_folder = bound_code_folder_;
    req.ignore_legacy_tile_patterns = room.ignore_tile_patterns_preview();
    if (!live_pattern_word_overrides_.empty())
      req.tile_pattern_word_overrides = &live_pattern_word_overrides_;
    auto result = zelda3::InspectDungeonAction(req, state.plan);
    state.latest.reset();
    if (capture)
      state.before.reset();
    if (result.ok()) {
      state.error.clear();
      if (capture)
        state.before = std::move(*result);
      else
        state.latest = std::move(*result);
    } else {
      state.error = std::string(result.status().message());
    }
  }
  if (state.before)
    ImGui::TextDisabled(
        "Before captured. Inspect again after changing the room.");
  if (!state.error.empty())
    ImGui::TextWrapped("%s", state.error.c_str());
  if (state.latest) {
    ImGui::TextWrapped(
        "Static snapshot. Inspect again after edits. Comparison "
        "covers sampled words, owners and collision only. "
        "Check movement and the return in play.");
    for (const auto& sample : state.latest->samples) {
      const size_t index = static_cast<size_t>(sample.stage);
      ImGui::PushID(static_cast<int>(index));
      if (ImGui::SmallButton("Locate"))
        SelectJointCell(sample.point.x, sample.point.y);
      ImGui::SameLine();
      const auto* comparison = "no baseline";
      std::vector<std::string> differences;
      if (state.before) {
        const auto delta = zelda3::CompareActionSample(
            *state.before, *state.latest, sample.stage, &differences);
        comparison = delta == zelda3::ActionComparison::TilePaletteOnly
                         ? "only tile palette bits changed"
                         : zelda3::ActionComparisonName(delta);
      }
      ImGui::TextWrapped("%s (%d,%d) · %s", zelda3::kActionLabels[index],
                         sample.point.x, sample.point.y, comparison);
      if (!differences.empty()) {
        std::string fields;
        for (const auto& field : differences) {
          if (!fields.empty())
            fields += ", ";
          fields += field;
        }
        ImGui::TextWrapped("Changed %s", fields.c_str());
      }
      ImGui::TextWrapped("%s · %s. %s", sample.owner.c_str(),
                         sample.attribute.c_str(), sample.assessment.c_str());
      if (ImGui::TreeNode("Footprint and collision")) {
        for (const auto& cell : sample.cells) {
          ImGui::Text("(%d,%d) BG1 $%04X P%d%s   BG2 $%04X P%d%s", cell.x,
                      cell.y, cell.bg1, (cell.bg1 >> 10) & 7,
                      cell.bg1 & 0x2000 ? " high" : "", cell.bg2,
                      (cell.bg2 >> 10) & 7, cell.bg2 & 0x2000 ? " high" : "");
          ImGui::Text("Upper $%02X   Lower $%02X%s", cell.upper, cell.lower,
                      cell.custom ? "   custom" : "");
        }
        ImGui::TreePop();
      }
      ImGui::PopID();
    }
  }
  ImGui::PopID();
}

void DungeonWallKitStudioPanel::DrawJointInspectorTab(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const float scale = std::max(0.8f, ImGui::GetFontSize() / 13.0f);

  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_SEARCH " Read-Only Wall Joint Inspector");
  ImGui::TextWrapped(
      "Select an 8x8 tile cell to trace draw-order writers, BG composition, "
      "sheet/palette bits, collision, and kit vs measured character uses.");

  bool trigger_scan = false;
  int x_val = joint_tile_x_;
  int y_val = joint_tile_y_;
  ImGui::SetNextItemWidth(90.0f * scale);
  if (ImGui::InputInt("X##JointX", &x_val)) {
    SelectJointCell(x_val, joint_tile_y_);
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(90.0f * scale);
  if (ImGui::InputInt("Y##JointY", &y_val)) {
    SelectJointCell(joint_tile_x_, y_val);
  }

  static constexpr std::array<
      std::pair<zelda3::WallJointLayerFilter, const char*>, 3>
      kLayers = {{{zelda3::WallJointLayerFilter::kAuto, "Auto"},
                  {zelda3::WallJointLayerFilter::kBg1, "BG1"},
                  {zelda3::WallJointLayerFilter::kBg2, "BG2"}}};
  const char* cur_layer_lbl =
      kLayers[static_cast<size_t>(joint_layer_filter_)].second;
  ImGui::SetNextItemWidth(90.0f * scale);
  if (ImGui::BeginCombo("Layer##JointLayer", cur_layer_lbl)) {
    for (const auto& [val, lbl] : kLayers) {
      if (ImGui::Selectable(lbl, val == joint_layer_filter_)) {
        SetJointLayerFilter(val);
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  int r_idx =
      joint_preview_radius_ == 2 ? 0 : (joint_preview_radius_ == 6 ? 2 : 1);
  static constexpr std::array<std::pair<int, const char*>, 3> kRadii = {
      {{2, "5x5 (r=2)"}, {4, "9x9 (r=4)"}, {6, "13x13 (r=6)"}}};
  ImGui::SetNextItemWidth(115.0f * scale);
  if (ImGui::BeginCombo("Courses##JointRad", kRadii[r_idx].second)) {
    for (const auto& [rad, lbl] : kRadii) {
      if (ImGui::Selectable(lbl, rad == joint_preview_radius_)) {
        SetJointPreviewRadius(rad);
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (ImGui::Button("Refresh##JointRefresh")) {
    joint_cache_valid_ = false;
  }
  ImGui::SameLine();
  if (ImGui::Button("Scan Character Uses##JointScan")) {
    trigger_scan = true;
  }

  DrawActionReview(room);
  InspectCurrentJoint(room, trigger_scan);

  if (!joint_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), "%s", joint_error_.c_str());
    return;
  }
  if (!joint_result_.has_value()) {
    ImGui::TextDisabled("No joint inspection data available.");
    return;
  }
  const auto& res = *joint_result_;

  // Surrounding-course clickable preview grid rendered via DrawRoomTile8.
  ImGui::Spacing();
  ImGui::TextDisabled(
      "Surrounding Courses (%dx%d around %d,%d) — click any cell to inspect:",
      std::min(63, joint_tile_x_ + joint_preview_radius_) -
          std::max(0, joint_tile_x_ - joint_preview_radius_) + 1,
      std::min(63, joint_tile_y_ + joint_preview_radius_) -
          std::max(0, joint_tile_y_ - joint_preview_radius_) + 1,
      joint_tile_x_, joint_tile_y_);

  const int min_x = std::max(0, joint_tile_x_ - joint_preview_radius_);
  const int max_x = std::min(63, joint_tile_x_ + joint_preview_radius_);
  const int min_y = std::max(0, joint_tile_y_ - joint_preview_radius_);
  const int max_y = std::min(63, joint_tile_y_ + joint_preview_radius_);
  const int cols = max_x - min_x + 1;
  const int rows = max_y - min_y + 1;
  const float tile_px = std::round(24.0f * scale);
  const float grid_w = cols * tile_px + 4.0f;
  const float grid_h = rows * tile_px + 4.0f;
  const float box_w =
      std::min(ImGui::GetContentRegionAvail().x, grid_w + 14.0f * scale);
  const float box_h = std::min(260.0f * scale, grid_h + 12.0f * scale);

  const zelda3::RoomTilemaps room_maps = zelda3::ComposeYazeRoomTilemaps(room);
  const ImU32 sel_col = ImGui::GetColorU32(static_cast<ImVec4>(theme.accent));
  const ImU32 sibling_col = ImGui::GetColorU32(gui::GetInfoColor());
  const ImU32 grid_col = ImGui::GetColorU32(ImGuiCol_Border);
  const int active_obj_id =
      res.effective_writer.has_value() ? res.effective_writer->object_id : -1;

  ImGui::BeginChild("##JointCourseGrid", ImVec2(box_w, box_h),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(grid_w, grid_h));
  for (int cy = min_y; cy <= max_y; ++cy) {
    for (int cx = min_x; cx <= max_x; ++cx) {
      const size_t pos = static_cast<size_t>(cy * 64 + cx);
      const uint16_t b1 = pos < room_maps.bg1.size() ? room_maps.bg1[pos] : 0;
      const uint16_t b2 = pos < room_maps.bg2.size() ? room_maps.bg2[pos] : 0;
      uint16_t word = 0;
      if (joint_layer_filter_ == zelda3::WallJointLayerFilter::kBg1) {
        word = b1;
      } else if (joint_layer_filter_ == zelda3::WallJointLayerFilter::kBg2) {
        word = b2;
      } else {
        word = b1 != 0 ? b1 : b2;
        if (b1 != 0 && b2 != 0 && res.layer2_visible && res.layer2_on_top &&
            !((b1 & 0x2000) && !(b2 & 0x2000))) {
          word = b2;
        }
      }

      const ImVec2 cell_pos(origin.x + 2.0f + (cx - min_x) * tile_px,
                            origin.y + 2.0f + (cy - min_y) * tile_px);
      DrawRoomTile8(dl, room, word, cell_pos, tile_px);
      const bool is_sel = (cx == joint_tile_x_ && cy == joint_tile_y_);
      bool same_obj = false;
      if (active_obj_id >= 0) {
        for (const auto& n : res.neighbors) {
          if (n.tile_x == cx && n.tile_y == cy &&
              n.final_object_id == active_obj_id) {
            same_obj = true;
            break;
          }
        }
      }
      dl->AddRect(cell_pos, ImVec2(cell_pos.x + tile_px, cell_pos.y + tile_px),
                  is_sel ? sel_col : (same_obj ? sibling_col : grid_col), 0.0f,
                  is_sel ? 2.5f : (same_obj ? 1.5f : 0.75f), 0);

      ImGui::SetCursorScreenPos(cell_pos);
      if (ImGui::InvisibleButton(
              absl::StrFormat("##JointCell_%d_%d", cx, cy).c_str(),
              ImVec2(tile_px, tile_px))) {
        SelectJointCell(cx, cy);
      }
    }
  }
  ImGui::EndChild();

  // Joint Summary Card
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Text("Kit / Profile: %s (id=%u, src=%s)",
              res.profile_name.empty() ? "(none)" : res.profile_name.c_str(),
              static_cast<unsigned>(res.profile_id),
              res.kit_source_kind.c_str());
  if (!res.kit_name.empty()) {
    ImGui::Text("Kit ID: %s", res.kit_name.c_str());
  }

  ImVec4 prov_col = static_cast<ImVec4>(theme.text_secondary);
  if (res.unmodeled) {
    prov_col = gui::GetWarningColor();
  } else if (res.inherited) {
    prov_col = gui::GetInfoColor();
  } else if (res.provenance ==
             zelda3::WallJointProvenance::kWallProfileClassOverride) {
    prov_col = gui::GetSuccessColor();
  }
  ImGui::TextColored(prov_col, "Provenance: %s%s%s",
                     zelda3::WallJointProvenanceName(res.provenance),
                     res.inherited ? " [inherited]" : "",
                     res.unmodeled ? " [unmodeled]" : "");
  if (!res.unmodeled_reason.empty()) {
    ImGui::TextWrapped("Note: %s", res.unmodeled_reason.c_str());
  }

  ImGui::Text(
      "Composition: %s | Effective: %s | Merge: %s",
      res.composition_mode.c_str(), res.effective_layer.c_str(),
      res.layer_merge_name.empty() ? "default" : res.layer_merge_name.c_str());

  const auto& ew = res.effective_tile;
  ImGui::Text("Word $%04X  |  Tile $%03X  |  Pal %u  |  %s%s%s", ew.word,
              ew.tile_id, static_cast<unsigned>(ew.palette),
              ew.priority ? "PRI " : "bg ", ew.h_flip ? "H " : "",
              ew.v_flip ? "V" : "");
  if (ew.in_bg_sheet_range) {
    ImGui::Text("Sheet: $%02X (VRAM slot %d, tile #%d)%s%s",
                res.source_sheet_id, ew.vram_slot, ew.tile_in_sheet,
                res.sheet_overridden ? " [kit sheet]" : "",
                res.sheet_remapped ? " [window remap]" : "");
  } else {
    ImGui::Text("VRAM slot %d (tile #%d, outside BG sheets 0..7)", ew.vram_slot,
                ew.tile_in_sheet);
  }
  ImGui::TextWrapped(
      "Collision: Upper $%02X (%s via %s) | Lower $%02X (%s via %s)%s",
      res.upper_attr, res.upper_name.c_str(), res.upper_source.c_str(),
      res.lower_attr, res.lower_name.c_str(), res.lower_source.c_str(),
      res.has_custom_collision_override
          ? absl::StrFormat(" | Custom $%02X", res.custom_collision_tile)
                .c_str()
          : "");

  const bool can_nav =
      (!res.editable_words_file.empty() && res.editable_class_id.has_value()) ||
      (res.editable_door_direction.has_value() &&
       res.editable_door_type.has_value()) ||
      res.editable_class_id.has_value();
  {
    gui::DisabledScope dis(!can_nav);
    if (ImGui::Button(ICON_MD_OPEN_IN_NEW
                      " Open in Pattern Editor##JointNav")) {
      NavigateJointToPatternEditor(room);
    }
  }

  for (const auto& contact : res.stair_contacts) {
    ImGui::TextWrapped("Stair contact from room %s: %s (%s)",
                       contact.source_room.c_str(), contact.verdict.c_str(),
                       contact.reason.c_str());
    if (contact.background >= 0)
      ImGui::TextDisabled("BG%d at (%d,%d), expected room object #%d",
                          contact.background + 1, res.tile_x, res.tile_y,
                          contact.expected_index);
  }

  // Draw-order writers table
  ImGui::Spacing();
  ImGui::TextUnformatted("Writers at Cell (Draw Order):");
  if (res.writers.empty()) {
    ImGui::TextDisabled("No writers hit (%d,%d).", res.tile_x, res.tile_y);
  } else if (ImGui::BeginTable("##JointWriters", 6,
                               ImGuiTableFlags_BordersInnerV |
                                   ImGuiTableFlags_RowBg |
                                   ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed,
                            28.0f * scale);
    ImGui::TableSetupColumn("Source");
    ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed,
                            56.0f * scale);
    ImGui::TableSetupColumn("BG", ImGuiTableColumnFlags_WidthFixed,
                            36.0f * scale);
    ImGui::TableSetupColumn("Word", ImGuiTableColumnFlags_WidthFixed,
                            54.0f * scale);
    ImGui::TableSetupColumn("Status");
    ImGui::TableHeadersRow();
    for (const auto& w : res.writers) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::Text("%d", w.draw_order);
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(w.source_kind.c_str());
      ImGui::TableSetColumnIndex(2);
      if (w.object_id >= 0) {
        ImGui::Text("$%03X", w.object_id);
      } else if (w.door_type >= 0) {
        ImGui::Text("D$%02X", w.door_type);
      } else {
        ImGui::TextUnformatted("-");
      }
      ImGui::TableSetColumnIndex(3);
      ImGui::TextUnformatted(w.target_layer.c_str());
      ImGui::TableSetColumnIndex(4);
      ImGui::Text("$%04X", w.tile.word);
      ImGui::TableSetColumnIndex(5);
      ImGui::TextUnformatted(w.is_final_bg_writer ? "Final" : "Overwritten");
    }
    ImGui::EndTable();
  }

  // Kit assignments vs Measured character uses (kept strictly separate).
  ImGui::Spacing();
  if (res.kit_assigned_rooms.empty()) {
    ImGui::TextDisabled("Other Kit-Assigned Rooms: none");
  } else {
    std::string assigned_str;
    for (size_t i = 0; i < res.kit_assigned_rooms.size(); ++i) {
      if (i > 0) {
        assigned_str += ", ";
      }
      assigned_str += absl::StrFormat("$%03X", res.kit_assigned_rooms[i]);
    }
    ImGui::TextWrapped("Other Kit-Assigned Rooms (%zu): %s",
                       res.kit_assigned_rooms.size(), assigned_str.c_str());
  }

  if (!res.usage_scan_performed) {
    ImGui::TextDisabled(
        "Measured Character Uses: click 'Scan Character Uses' above.");
  } else if (res.measured_character_uses.empty()) {
    ImGui::TextDisabled("Measured Character Uses (%d rooms scanned): none",
                        res.rooms_scanned);
  } else {
    std::string uses_str;
    for (size_t i = 0; i < res.measured_character_uses.size(); ++i) {
      if (i > 0) {
        uses_str += ", ";
      }
      const auto& u = res.measured_character_uses[i];
      uses_str +=
          absl::StrFormat("$%03X(%d/%d)", u.room_id, u.bg1_hits, u.bg2_hits);
    }
    ImGui::TextWrapped("Measured Character Uses (%zu rooms, %d scanned): %s",
                       res.measured_character_uses.size(), res.rooms_scanned,
                       uses_str.c_str());
  }
}

}  // namespace yaze::editor
