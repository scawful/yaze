#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <filesystem>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"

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

}  // namespace

void DungeonWallKitStudioPanel::SyncProjectManifests() {
  std::string code_folder;
  if (project_ != nullptr && project_->project_opened()) {
    code_folder = project_->code_folder;
  }
  if (manifest_scanned_ && bound_code_folder_ == code_folder) {
    return;
  }
  manifest_scanned_ = true;
  bound_code_folder_ = code_folder;
  discovered_manifests_.clear();
  selected_manifest_index_ = -1;

  if (!code_folder.empty()) {
    discovered_manifests_ = zelda3::DungeonStyleManifest::DiscoverForProject(
        std::filesystem::path(code_folder));
    if (!discovered_manifests_.empty()) {
      selected_manifest_index_ = 0;
      LoadManifestPath(discovered_manifests_.front());
    }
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

const zelda3::Room* DungeonWallKitStudioPanel::LookupRoomForAudit(int room_id) {
  if (room_id < 0 || room_id >= zelda3::kNumberOfRooms) {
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
  if (header_fallback_cache_.empty()) {
    header_fallback_cache_.resize(zelda3::kNumberOfRooms);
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
      current_room_id_ >= zelda3::kNumberOfRooms) {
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
}

void DungeonWallKitStudioPanel::Draw(bool* p_open) {
  (void)p_open;
  SyncProjectManifests();

  if (rooms_ == nullptr || current_room_id_ < 0 ||
      current_room_id_ >= zelda3::kNumberOfRooms) {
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

  gui::IdScope panel_scope("DungeonWallKitStudioPanel");
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  ImGui::Text("Room $%03X  |  Header Blockset $%02X  |  Palette $%02X",
              current_room_id_, room->blockset(), room->palette());
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Re-Audit")) {
    header_fallback_cache_.clear();
    audit_dirty_ = true;
    RefreshRoomAudits();
  }
  ImGui::Separator();

  if (ImGui::BeginTabBar("##WallKitStudioTabs")) {
    if (ImGui::BeginTabItem(ICON_MD_PALETTE " Wall-Kit & Styles")) {
      DrawWallKitTab(*room);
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

void DungeonWallKitStudioPanel::DrawWallKitTab(zelda3::Room& room) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  // --- Section 1: Compiled WKPM v1 / WSR1 Metadata & Live Audition ---
  ImGui::TextColored(static_cast<ImVec4>(theme.accent),
                     ICON_MD_MEMORY " Compiled Wall-Kit Metadata (WKPM)");
  std::optional<zelda3::DungeonWallKitMetadata> metadata;
  if (rom_ != nullptr && rom_->is_loaded()) {
    auto meta_or = zelda3::LoadWallKitMetadata(*rom_);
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

    // Active resolved profile details.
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

  // --- Section 2: Generic Project Style / Wall-Profile Manifest ---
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

  // Incoming stairs from other rooms.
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

  // --- Section 2: Pit & Holewarp Safety ---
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

  // --- Section 3: Custom Collision Summary & Quick Overlay Toggle ---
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
