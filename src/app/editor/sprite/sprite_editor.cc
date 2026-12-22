#include "sprite_editor.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/editor_manager.h"
#include "app/editor/graphics/gfx_group_workspace_state.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/message/message_editor.h"
#include "app/editor/sprite/actor_review.h"
#include "app/editor/sprite/sprite_authoring.h"
#include "app/editor/sprite/sprite_drawer.h"
#include "app/editor/sprite/sprite_editor_internal.h"
#include "app/editor/sprite/sprite_graphics_context.h"
#include "app/editor/sprite/sprite_graphics_source.h"
#include "app/editor/sprite/sprite_undo_actions.h"
#include "app/editor/sprite/zsprite.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/debug/performance/performance_profiler.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/input.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/themed_widgets.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/project.h"
#include "util/file_util.h"
#include "util/hex.h"
#include "util/macro.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_frame_ownership.h"

namespace yaze {
namespace editor {

using ImGui::BeginTable;
using ImGui::Button;
using ImGui::EndTable;
using ImGui::Selectable;
using ImGui::Separator;
using ImGui::TableHeadersRow;
using ImGui::TableNextColumn;
using ImGui::TableNextRow;
using ImGui::TableSetupColumn;
using ImGui::Text;

namespace {
void CopyStringToBuffer(const std::string& src, char* dest, size_t size) {
  if (!dest || size == 0) {
    return;
  }
  std::strncpy(dest, src.c_str(), size - 1);
  dest[size - 1] = '\0';
}

template <size_t N>
void CopyStringToBuffer(const std::string& src, char (&dest)[N]) {
  CopyStringToBuffer(src, dest, N);
}

int ParseIntOrDefault(const std::string& text, int fallback = 0) {
  if (text.empty()) {
    return fallback;
  }
  errno = 0;
  char* end = nullptr;
  long value = std::strtol(text.c_str(), &end, 0);
  if (end == text.c_str() || errno == ERANGE) {
    return fallback;
  }
  return static_cast<int>(value);
}
}  // namespace

void SpriteEditor::Initialize() {
  if (!dependencies_.window_manager)
    return;
  auto* window_manager = dependencies_.window_manager;

  // Register WindowContent implementations with callbacks
  // EditorPanels provide both metadata (icon, name, priority) and drawing logic
  window_manager->RegisterWindowContent(
      std::make_unique<VanillaSpriteEditorPanel>([this]() {
        NoteShortcutFocus(SpriteMode::kVanilla);
        if (rom_ && rom_->is_loaded()) {
          DrawVanillaSpriteEditor();
        } else {
          ImGui::TextDisabled(tr("Load a ROM to view vanilla sprites"));
        }
      }));

  window_manager->RegisterWindowContent(
      std::make_unique<CustomSpriteEditorPanel>([this]() {
        NoteShortcutFocus(SpriteMode::kCustom);
        DrawCustomSprites();
      }));
  window_manager->RegisterWindowContent(
      std::make_unique<SpriteCatalogPanel>([this]() { DrawSpriteCatalog(); }));
  window_manager->RegisterWindowContent(
      std::make_unique<SpriteDirectoryPanel>([this]() {
        std::optional<const MessageEditor*> messages;
        sprite_directory_.Draw(
            {rom_, game_data(), project(), dependencies_.session_id,
             dependencies_.toast_manager, [this, &messages](int id) {
               if (!messages) {
                 auto* manager =
                     static_cast<EditorManager*>(dependencies_.custom_data);
                 const EditorSet* editors = nullptr;
                 if (manager &&
                     manager->GetCurrentSessionId() ==
                         dependencies_.session_id &&
                     manager->EnsureEditorAssetsLoaded(EditorType::kMessage)
                         .ok()) {
                   editors = manager->GetCurrentEditorSet();
                 }
                 messages = editors ? editors->GetEditorAs<MessageEditor>(
                                          EditorType::kMessage)
                                    : nullptr;
               }
               return *messages ? (*messages)->ContentsForDisplayId(id)
                                : std::string_view{};
             }});
      }));
}

void SpriteEditor::InvalidateRomBackedState() {
  ++rom_reload_generation_;
  gameplay_review_.reset();
  sheets_loaded_ = rom_ && rom_->is_loaded() && game_data() != nullptr;
  gfx_buffer_loaded_ = false;
  vanilla_gfx_buffer_loaded_ = false;
  vanilla_sync_ = PreviewSyncState{};
  custom_sync_ = PreviewSyncState{};
  vanilla_preview_needs_update_ = true;
  preview_needs_update_ = true;
  graphics_binding_status_ = absl::OkStatus();
  palette_binding_status_ = absl::OkStatus();
  vanilla_graphics_binding_status_ = absl::OkStatus();
  vanilla_palette_binding_status_ = absl::OkStatus();
  asset_binding_status_ = absl::OkStatus();
  room_palette_cache_.reset();
  room_palette_cache_room_ = -1;
  actor_review_.reset();
  usage_areas_.reset();
  usage_rooms_.reset();
  usage_rom_ = nullptr;
  tile_check_key_.clear();
  tile_issues_.clear();
  tile_check_count_ = 0;
  for (auto& preview : external_sheet_previews_) {
    preview = gfx::Bitmap();
  }
  sprite_catalog_.reset();
  catalog_source_.reset();
  catalog_source_status_ = absl::OkStatus();
  catalog_project_ = nullptr;
  catalog_path_.clear();
  catalog_source_root_.clear();
  catalog_file_stamp_.clear();
  custom_gfx_manifest_.reset();
  custom_gfx_manifest_status_ = absl::OkStatus();
  custom_gfx_manifest_project_ = nullptr;
  custom_gfx_manifest_key_.clear();
  custom_gfx_manifest_stamp_.clear();
  onion_skin_bitmap_ = gfx::Bitmap();
  onion_skin_frame_ = -1;
  onion_skin_sprite_index_ = -1;
  dragging_oam_tile_ = false;
  drag_tile_index_ = -1;
  drag_moved_ = false;
  project_zsm_scanned_ = false;
  project_zsm_files_.clear();
  project_zsm_scan_key_.clear();
  sprite_directory_.Refresh({rom_,
                             game_data(),
                             project(),
                             std::numeric_limits<size_t>::max(),
                             dependencies_.toast_manager,
                             {}});
}

absl::Status SpriteEditor::RefreshRomBackedState() {
  const SpriteMode previous_mode = active_mode_;
  const int previous_custom_index = current_custom_sprite_index_;
  InvalidateRomBackedState();
  if (sheets_loaded_) {
    const auto slots = zelda3::SpriteSheetSlots(
        game_data()->spriteset_ids[preview_spriteset_],
        preview_direct_room_row_ ||
            zelda3::IsUnderworldSpriteset(preview_spriteset_));
    std::copy(slots.begin(), slots.end(), vanilla_sheets_);
    if (!current_custom_sprite())
      std::copy(slots.begin(), slots.end(), current_sheets_);
  }
  SelectVanillaSprite(current_sprite_id_);
  (void)ReloadSpriteCatalog();
  RefreshCustomGfxManifestIfChanged();
  asset_load_status_ = ReloadProjectSpriteAssets();
  if (previous_custom_index >= 0 &&
      previous_custom_index < static_cast<int>(custom_sprites_.size())) {
    current_custom_sprite_index_ = previous_custom_index;
    const auto& sprite = custom_sprites_[previous_custom_index];
    current_frame_ =
        sprite.editor.Frames.empty()
            ? -1
            : std::clamp(current_frame_, 0,
                         static_cast<int>(sprite.editor.Frames.size()) - 1);
    current_animation_index_ =
        sprite.animations.empty()
            ? -1
            : std::clamp(current_animation_index_, 0,
                         static_cast<int>(sprite.animations.size()) - 1);
    ApplyCurrentSpriteBinding();
  }
  active_mode_ = previous_mode;
  sprite_directory_.Refresh({rom_,
                             game_data(),
                             project(),
                             dependencies_.session_id,
                             dependencies_.toast_manager,
                             {}});
  status_ = absl::OkStatus();
  return absl::OkStatus();
}

absl::Status SpriteEditor::Load() {
  gfx::ScopedTimer timer("SpriteEditor::Load");
  const bool had_custom_sprite = current_custom_sprite() != nullptr;
  const SpriteMode previous_mode = active_mode_;
  InvalidateRomBackedState();
  if (sheets_loaded_) {
    const auto slots = zelda3::SpriteSheetSlots(
        game_data()->spriteset_ids[preview_spriteset_],
        preview_direct_room_row_ ||
            zelda3::IsUnderworldSpriteset(preview_spriteset_));
    std::copy(slots.begin(), slots.end(), vanilla_sheets_);
    if (!current_custom_sprite())
      std::copy(slots.begin(), slots.end(), current_sheets_);
  }
  SelectVanillaSprite(current_sprite_id_);
  (void)ReloadSpriteCatalog();
  RefreshCustomGfxManifestIfChanged();
  asset_load_status_ = ReloadProjectSpriteAssets();
  active_mode_ = had_custom_sprite ? previous_mode : SpriteMode::kVanilla;
  sprite_directory_.Refresh({rom_,
                             game_data(),
                             project(),
                             dependencies_.session_id,
                             dependencies_.toast_manager,
                             {}});
  return absl::OkStatus();
}

absl::Status SpriteEditor::Update() {
  sheets_loaded_ = rom() && rom()->is_loaded() && game_data() != nullptr;

  // Update animation playback for custom sprites
  float current_time = ImGui::GetTime();
  float delta_time = current_time - last_frame_time_;
  last_frame_time_ = current_time;
  UpdateAnimationPlayback(delta_time);

  // Handle editor-level shortcuts
  HandleEditorShortcuts();

  // Panel drawing is handled by WorkspaceWindowManager via registered EditorPanels
  // Each panel's Draw() callback invokes the appropriate draw method

  // Commit any pending undo transaction at the end of the frame
  CommitUndoTransaction();

  absl::Status frame_status = status_;
  status_ = absl::OkStatus();
  return frame_status;
}

EditorContextSnapshot SpriteEditor::BuildContextSnapshot() const {
  EditorContextSnapshot snapshot;
  snapshot.category = "Sprite";

  const bool is_custom = active_mode_ == SpriteMode::kCustom;
  const auto* custom = current_custom_sprite();
  const auto* vanilla_layout = CurrentPreviewLayout();

  if (is_custom && custom != nullptr) {
    snapshot.semantic_owner =
        absl::StrFormat("sprite.custom.%d", current_custom_sprite_index_);
    snapshot.title = custom->sprName.empty() ? "Unnamed ZSM" : custom->sprName;
    const std::string& path = GetCurrentZsmPath();
    snapshot.subtitle = path.empty() ? "Untitled ZSM" : path;
  } else {
    snapshot.semantic_owner =
        absl::StrFormat("sprite.vanilla.%02X", current_sprite_id_);
    snapshot.title = absl::StrFormat("Sprite $%02X", current_sprite_id_);
    if (vanilla_layout && vanilla_layout->name != nullptr) {
      snapshot.subtitle = vanilla_layout->name;
    } else if (current_sprite_id_ >= 0 &&
               current_sprite_id_ <
                   static_cast<int>(std::size(zelda3::kSpriteDefaultNames))) {
      snapshot.subtitle =
          std::string(zelda3::kSpriteDefaultNames[current_sprite_id_]);
    }
  }

  snapshot.has_pending_changes = HasPendingSpriteChanges();
  if (snapshot.has_pending_changes) {
    std::vector<std::string> pending_parts;
    if (!dirty_sprite_indices_.empty()) {
      pending_parts.push_back(
          absl::StrFormat("%zu dirty ZSM(s)", dirty_sprite_indices_.size()));
    }
    if (sprite_bindings_pending_) {
      pending_parts.push_back("pending project bindings");
    }
    snapshot.pending_label = absl::StrJoin(pending_parts, ", ");
  }

  const bool use_custom_slots = is_custom && custom != nullptr;
  const uint8_t* active_sheets =
      use_custom_slots ? current_sheets_ : vanilla_sheets_;
  const std::string sheet_slots = absl::StrFormat(
      "%02X %02X %02X %02X %02X %02X %02X %02X", active_sheets[0],
      active_sheets[1], active_sheets[2], active_sheets[3], active_sheets[4],
      active_sheets[5], active_sheets[6], active_sheets[7]);

  std::vector<std::string> custom_names;
  custom_names.reserve(custom_sprites_.size());
  for (size_t i = 0; i < custom_sprites_.size(); ++i) {
    const std::string name = custom_sprites_[i].sprName.empty()
                                 ? absl::StrFormat("ZSM #%zu", i)
                                 : custom_sprites_[i].sprName;
    const bool is_dirty = dirty_sprite_indices_.count(static_cast<int>(i)) > 0;
    const std::string zsm_path =
        i < custom_sprite_paths_.size() ? custom_sprite_paths_[i] : "";
    custom_names.push_back(absl::StrFormat(
        "%s%s%s", name, is_dirty ? "*" : "",
        zsm_path.empty() ? "" : absl::StrCat(" (", zsm_path, ")")));
  }

  const int dir_selected = selected_directory_sprite();
  const std::string& current_zsm_path = GetCurrentZsmPath();
  const bool current_dirty =
      current_custom_sprite_index_ >= 0 &&
      dirty_sprite_indices_.count(current_custom_sprite_index_) > 0;
  const int selected_sheet_tile = use_custom_slots
                                      ? selected_sheet_tile_id_
                                      : vanilla_selected_sheet_tile_id_;

  snapshot.metadata.push_back(
      {"sprite.active_mode", "Active mode", is_custom ? "custom" : "vanilla"});
  snapshot.metadata.push_back({"sprite.vanilla_id", "Vanilla sprite ID",
                               absl::StrFormat("0x%02X", current_sprite_id_)});
  snapshot.metadata.push_back(
      {"sprite.directory_selected", "Selected directory sprite",
       dir_selected >= 0 ? absl::StrFormat("0x%02X", dir_selected) : "none"});
  snapshot.metadata.push_back({"sprite.custom_index", "Custom ZSM index",
                               std::to_string(current_custom_sprite_index_)});
  snapshot.metadata.push_back(
      {"sprite.custom_zsm_path", "Custom ZSM path",
       current_zsm_path.empty() ? "(untitled)" : current_zsm_path});
  snapshot.metadata.push_back({"sprite.custom_dirty", "Current ZSM dirty",
                               current_dirty ? "true" : "false"});
  snapshot.metadata.push_back(
      {"sprite.custom_list", "Loaded custom ZSMs",
       custom_names.empty() ? "(none)" : absl::StrJoin(custom_names, "; ")});
  snapshot.metadata.push_back({"sprite.animation_index", "Animation index",
                               std::to_string(current_animation_index_)});
  snapshot.metadata.push_back({"sprite.animation_playing", "Animation playing",
                               animation_playing_ ? "true" : "false"});
  snapshot.metadata.push_back(
      {"sprite.frame_index", "Frame index", std::to_string(current_frame_)});
  snapshot.metadata.push_back(
      {"sprite.sheet_slots", "Sheet slots", sheet_slots});
  snapshot.metadata.push_back({"sprite.preview_spriteset", "Preview spriteset",
                               absl::StrFormat("0x%02X", preview_spriteset_)});
  snapshot.metadata.push_back({"sprite.preview_room", "Preview room",
                               absl::StrFormat("0x%03X", preview_room_)});
  snapshot.metadata.push_back({"sprite.preview_use_room_palette",
                               "Use room palette",
                               preview_use_room_palette_ ? "true" : "false"});
  snapshot.metadata.push_back({"sprite.selected_sheet_tile_id",
                               "Selected sheet tile ID",
                               std::to_string(selected_sheet_tile)});
  snapshot.metadata.push_back({"sprite.rom_reload_generation",
                               "ROM reload generation",
                               std::to_string(rom_reload_generation_)});

  size_t oam_tile_count = 0;
  if (use_custom_slots && custom != nullptr && current_frame_ >= 0 &&
      current_frame_ < static_cast<int>(custom->editor.Frames.size())) {
    oam_tile_count = custom->editor.Frames[current_frame_].Tiles.size();
  } else if (!use_custom_slots && vanilla_layout != nullptr) {
    oam_tile_count = vanilla_layout->tiles.size();
  }

  snapshot.counts.push_back({"sprite.custom_count", "Custom ZSM count",
                             std::to_string(custom_sprites_.size())});
  snapshot.counts.push_back({"sprite.dirty_custom_count", "Dirty ZSM count",
                             std::to_string(dirty_sprite_indices_.size())});
  snapshot.counts.push_back({"sprite.oam_tile_count", "OAM tile count",
                             std::to_string(oam_tile_count)});
  snapshot.counts.push_back(
      {"sprite.animation_count", "Animation count",
       std::to_string(custom ? custom->animations.size() : 0)});
  snapshot.counts.push_back(
      {"sprite.frame_count", "Frame count",
       std::to_string(custom ? custom->editor.Frames.size() : 0)});

  auto push_diag = [&snapshot](const char* id, const absl::Status& st) {
    if (!st.ok()) {
      snapshot.diagnostics.push_back(
          {id, EditorContextDiagnosticSeverity::kError, st.ToString(), ""});
    }
  };
  push_diag("sprite.status", status_);
  push_diag("sprite.asset_load", asset_load_status_);
  push_diag("sprite.asset_binding", asset_binding_status_);
  push_diag("sprite.graphics_binding", use_custom_slots
                                           ? graphics_binding_status_
                                           : vanilla_graphics_binding_status_);
  push_diag("sprite.palette_binding", use_custom_slots
                                          ? palette_binding_status_
                                          : vanilla_palette_binding_status_);

  snapshot.capabilities = {"vanilla_preview", "custom_zsm", "oam_tile_picking",
                           "live_reload"};
  return snapshot;
}

void SpriteEditor::HandleEditorShortcuts() {
  // These keys are editor-wide, so they act only while the matching sprite
  // panel has focus and no text field, active widget, or popup is taking input.
  const bool vanilla_focused = vanilla_shortcut_focus_;
  const bool custom_focused = custom_shortcut_focus_;
  vanilla_shortcut_focus_ = false;
  custom_shortcut_focus_ = false;

  if (!vanilla_focused && !custom_focused) {
    return;
  }
  if (!gui::EditorKeyGuard::CanProcessShortcuts(false) ||
      ImGui::IsAnyItemActive()) {
    return;
  }

  const ImGuiIO& io = ImGui::GetIO();
  const bool bare_keys = !gui::EditorKeyGuard::IsModifierHeld();

  if (custom_focused) {
    if (const auto* sprite = current_custom_sprite(); sprite && bare_keys) {
      // Animation playback (bare Space only; ignore modified combos).
      if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        animation_playing_ = !animation_playing_;
      }

      // Frame navigation ([ / ]) clamped to [0, frame_count - 1].
      const int frame_count = static_cast<int>(sprite->editor.Frames.size());
      int step = 0;
      if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket, false)) {
        step = -1;
      } else if (ImGui::IsKeyPressed(ImGuiKey_RightBracket, false)) {
        step = 1;
      }
      const int next =
          internal::StepFrameIndex(current_frame_, step, frame_count);
      if (step != 0 && next != current_frame_) {
        current_frame_ = next;
        preview_needs_update_ = true;
      }
    }

    HandleSelectedTileKeyboardNudge();
  }

  // Vanilla sprite navigation (Cmd/Ctrl+Up/Down exclusively in Vanilla mode).
  if (vanilla_focused && (io.KeyCtrl || io.KeySuper) && !io.KeyAlt &&
      !io.KeyShift) {
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false) &&
        current_sprite_id_ > 0) {
      SelectVanillaSprite(current_sprite_id_ - 1);
    } else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false) &&
               current_sprite_id_ < 255) {
      SelectVanillaSprite(current_sprite_id_ + 1);
    }
  }
}

absl::Status SpriteEditor::SaveForAutosave() {
  RETURN_IF_ERROR(ValidateSaveDestinations());
  return Save();
}

absl::Status SpriteEditor::ValidateSaveDestinations() const {
  // Inspect every pending document before Save can write any named asset.
  for (const int index : dirty_sprite_indices_) {
    if (index < 0 || index >= static_cast<int>(custom_sprite_paths_.size()) ||
        custom_sprite_paths_[index].empty()) {
      return absl::FailedPreconditionError(
          "Autosave paused: untitled sprite assets are retained; use Sprite "
          "Save As to choose their destinations");
    }
  }
  return absl::OkStatus();
}

absl::Status SpriteEditor::Save() {
  if (!dirty_sprite_indices_.empty()) {
    CommitUndoTransaction();
    const int selected = current_custom_sprite_index_;
    const int frame = current_frame_;
    absl::Cleanup restore = [this, selected, frame] {
      current_custom_sprite_index_ = selected;
      current_frame_ = frame;
      ApplyCurrentSpriteBinding();
    };
    const auto pending = dirty_sprite_indices_;
    for (const int index : pending) {
      current_custom_sprite_index_ = index;
      current_frame_ = 0;
      const auto path = GetCurrentZsmPath();
      if (path.empty())
        SaveZsmFileAs();
      else
        SaveZsmFile(path);
      if (!status_.ok())
        return status_;
      if (dirty_sprite_indices_.count(index))
        return absl::CancelledError("Sprite Save As was cancelled");
    }
    return absl::OkStatus();
  }
  return absl::OkStatus();
}

void SpriteEditor::DrawToolset() {
  // Sidebar handled by EditorManager for card-based editors
}

// ============================================================
// Vanilla Sprite Editor
// ============================================================

void SpriteEditor::SelectVanillaSprite(int sprite_id) {
  if (sprite_id < 0 || sprite_id >= 256)
    return;
  current_sprite_id_ = sprite_id;
  active_mode_ = SpriteMode::kVanilla;
  vanilla_preview_needs_update_ = true;
  pending_sprite_tab_ = sprite_id;
  if (!active_sprites_.contains(sprite_id))
    active_sprites_.push_back(sprite_id);
}

void SpriteEditor::SelectDirectorySprite(int sprite_id) {
  if (sprite_id < 0 || sprite_id >= 256)
    return;
  sprite_directory_.Select(sprite_id);
  if (dependencies_.window_manager) {
    dependencies_.window_manager->OpenWindow(dependencies_.session_id,
                                             "sprite.directory");
  }
}

absl::Status SpriteEditor::Find() {
  sprite_directory_.RequestSearchFocus();
  if (dependencies_.window_manager) {
    dependencies_.window_manager->OpenWindow(dependencies_.session_id,
                                             "sprite.directory");
    if (ImGui::GetCurrentContext() != nullptr) {
      const std::string window_name =
          dependencies_.window_manager->GetWorkspaceWindowName(
              dependencies_.session_id, "sprite.directory");
      if (!window_name.empty()) {
        ImGui::SetWindowFocus(window_name.c_str());
      }
    }
  }
  return absl::OkStatus();
}

const zelda3::SpriteOamLayout* SpriteEditor::CurrentPreviewLayout() const {
  return zelda3::SpriteOamRegistry::ResolvePreviewLayout(
      static_cast<uint8_t>(current_sprite_id_),
      project() ? project()->hack_manifest.hack_name() : "",
      zelda3::SpritePreviewScope::kAny);
}

void SpriteEditor::DrawVanillaSpriteEditor() {
  NoteShortcutFocus(SpriteMode::kVanilla);
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
    active_mode_ = SpriteMode::kVanilla;
  }
  gui::AutoWidgetScope sprite_scope("Sprite/Vanilla");
  const float em = std::max(ImGui::GetFontSize(), 1.0f);
  if (ImGui::BeginTable("##SpriteCanvasTable", 3, ImGuiTableFlags_Resizable,
                        ImVec2(0, 0))) {
    TableSetupColumn("Sprites List", ImGuiTableColumnFlags_WidthFixed,
                     std::max(240.0f, em * 15.0f));
    TableSetupColumn("Canvas", ImGuiTableColumnFlags_WidthStretch,
                     ImGui::GetContentRegionAvail().x);
    TableSetupColumn("Tile Selector", ImGuiTableColumnFlags_WidthFixed,
                     std::max(340.0f, em * 22.0f));
    TableHeadersRow();
    TableNextRow();

    TableNextColumn();
    DrawSpritesList();

    TableNextColumn();
    if (active_sprites_.empty()) {
      ImGui::TextWrapped("Select a sprite from the list to open its preview.");
    }
    if (gui::BeginThemedTabBar("SpriteTabBar", kSpriteTabBarFlags)) {
      if (ImGui::TabItemButton(ICON_MD_ADD, kSpriteTabFlags)) {
        SelectVanillaSprite((current_sprite_id_ + 1) % 256);
      }

      for (int n = 0; n < active_sprites_.Size;) {
        bool open = true;

        const int sprite_id = active_sprites_[n];
        if (sprite_id < 0 || sprite_id >= 256) {
          active_sprites_.erase(active_sprites_.Data + n);
          continue;
        }

        const auto label =
            absl::StrFormat("%02X %s###SpriteTab%02X", sprite_id,
                            zelda3::kSpriteDefaultNames[sprite_id], sprite_id);
        const auto flags = pending_sprite_tab_ == sprite_id
                               ? ImGuiTabItemFlags_SetSelected
                               : ImGuiTabItemFlags_None;
        const bool selected = ImGui::BeginTabItem(label.c_str(), &open, flags);
        gui::AutoRegisterLastItem("tab",
                                  absl::StrFormat("SpriteTab%02X", sprite_id));
        if (selected) {
          if (current_sprite_id_ != sprite_id) {
            current_sprite_id_ = sprite_id;
            vanilla_preview_needs_update_ = true;
          }
          DrawSpriteCanvas();
          ImGui::EndTabItem();
        }

        if (!open)
          active_sprites_.erase(active_sprites_.Data + n);
        else
          n++;
      }

      gui::EndThemedTabBar();
      pending_sprite_tab_ = -1;
    }

    TableNextColumn();
    if (sheets_loaded_) {
      DrawCurrentSheets(false);
    }
    ImGui::EndTable();
  }
}

void SpriteEditor::DrawSpriteCanvas() {
  auto pipeline = Pipeline(false);
  if (ImGui::BeginChild(gui::GetID("##VanillaSpriteCanvas"),
                        ImGui::GetContentRegionAvail(),
                        ImGuiChildFlags_Borders)) {
    pipeline.sprite_canvas->DrawBackground();
    pipeline.sprite_canvas->DrawContextMenu();

    // Static layouts are preview references, not a complete game renderer.
    const auto* layout = CurrentPreviewLayout();
    if (vanilla_preview_resources_.SetContext(
            project() ? project()->filepath : std::string{},
            project() ? project()->GetAbsolutePath(project()->assets_folder)
                      : std::string{},
            project() ? project()->hack_manifest.hack_name() : std::string{},
            project() ? project()->GetAbsolutePath(project()->code_folder)
                      : std::string{})) {
      vanilla_preview_needs_update_ = true;
    }
    const auto art =
        vanilla_preview_resources_.GetGraphics(layout, game_data());
    ImGui::SetCursorPos(ImVec2(10, 10));
    ImGui::TextColored(gui::GetWarningColor(), "Experimental static preview");
    if (!layout) {
      ImGui::TextWrapped(
          "No static OAM layout for sprite $%02X. Open or import a ZSM in "
          "Custom Sprites to preview authored frames.",
          current_sprite_id_);
    } else if (layout->unavailable_reason) {
      ImGui::TextWrapped("%s ($%02X): %s", layout->name, layout->sprite_id,
                         layout->unavailable_reason);
    } else if (layout->NeedsArt() && art.empty()) {
      const std::string name(layout->ArtName());
      if (name.empty()) {
        ImGui::TextWrapped("%s ($%02X) requires graphics sheet $%02X.",
                           layout->name, layout->sprite_id,
                           *layout->graphics_sheet);
      } else {
        ImGui::TextWrapped(
            "%s ($%02X) requires external graphics (%s). That file isn't in "
            "the open project.",
            layout->name, layout->sprite_id, name.c_str());
        DrawCustomGfxAssetJumpList(
            FindMatchingCustomGfxAssetsForKeyOrName(name, layout->name));
      }
    } else {
      RenderVanillaSprite(*layout, art);
      if (!pipeline.graphics_status->ok() || !pipeline.palette_status->ok()) {
        const auto& error = !pipeline.graphics_status->ok()
                                ? *pipeline.graphics_status
                                : *pipeline.palette_status;
        ImGui::TextWrapped("Preview unavailable: %s",
                           std::string(error.message()).c_str());
      } else {
        if (vanilla_preview_bitmap_.is_active())
          pipeline.sprite_canvas->DrawBitmap(vanilla_preview_bitmap_, 64, 64,
                                             2.0f);
        Text(tr("Sprite: %s (0x%02X)"), layout->name, layout->sprite_id);
        Text(tr("Tiles: %zu"), layout->tiles.size());
        if (std::none_of(vanilla_preview_bitmap_.vector().begin(),
                         vanilla_preview_bitmap_.vector().end(),
                         [](uint8_t pixel) { return (pixel & 0x0F) != 0; })) {
          ImGui::TextWrapped(
              "The selected sheets contain no visible pixels for this layout. "
              "Choose the sprite's spriteset or graphics sheets.");
        }
      }
      ImGui::TextWrapped(
          "Uses the selected sheets and palette. Animation, behavior, and "
          "runtime graphics changes are not simulated.");
    }

    if (ImGui::Button(layout ? tr("Edit preview copy")
                             : tr("Create empty sprite template")))
      status_ = CreateSpriteAssetFromVanilla(current_sprite_id_);
    ImGui::TextWrapped(
        layout
            ? "Creates a detached static pose. Bind any external graphics "
              "in Custom Sprites > Graphics sources."
            : "This ID has no decoded static layout. The template starts "
              "with an empty frame for authoring; game OAM is not imported.");

    pipeline.sprite_canvas->DrawGrid();
    pipeline.sprite_canvas->DrawOverlay();
  }
  ImGui::EndChild();
}

bool SpriteEditor::ShouldShowHoverDetails() const {
  return gui::TileSelectorWidget::ShouldShowHoverTooltip(show_hover_details_,
                                                         ImGui::GetIO().KeyAlt);
}

void SpriteEditor::ShowHoverHint(const char* hint) const {
  if (ShouldShowHoverDetails() && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tr(hint));
  }
}

void SpriteEditor::DrawHoverDetailsToggle(const char* id_suffix) {
  const std::string label = absl::StrFormat("%s %s##%s", ICON_MD_INFO_OUTLINE,
                                            tr("Hover Details"), id_suffix);
  if (gui::ToggleButton(label.c_str(), show_hover_details_)) {
    show_hover_details_ = !show_hover_details_;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", show_hover_details_
                                ? tr("Hover details: ON (click to hide)")
                                : tr("Hover details: OFF (hold Alt to peek)"));
  }
}

void SpriteEditor::ApplySpritesetToSheets(int spriteset,
                                          bool use_asset_binding) {
  if (game_data() == nullptr || spriteset < 0 ||
      spriteset >= static_cast<int>(zelda3::kNumSpritesets)) {
    return;
  }
  const auto slots = zelda3::SpriteSheetSlots(
      game_data()->spriteset_ids[spriteset],
      preview_direct_room_row_ || zelda3::IsUnderworldSpriteset(spriteset));
  const bool owns_transaction =
      use_asset_binding && current_custom_sprite() && !undo_snapshot_pending_;
  if (owns_transaction)
    BeginUndoTransaction();
  auto pipeline = Pipeline(use_asset_binding);
  std::copy(slots.begin(), slots.end(), pipeline.sheets);
  *pipeline.gfx_buffer_loaded = false;
  pipeline.sync->valid = false;
  *pipeline.preview_needs_update = true;
  if (use_asset_binding && current_custom_sprite() &&
      current_sprite_binding() != nullptr) {
    auto& binding = custom_sprite_bindings_[current_custom_sprite_index_];
    std::copy(slots.begin(), slots.end(), binding.sheets.begin());
    MarkSpriteMutated();
  }
  if (owns_transaction)
    CommitUndoTransaction();
}

absl::Status SpriteEditor::OpenSelectedOamGraphics() {
  const auto* sprite = current_custom_sprite();
  if (!sprite || current_frame_ < 0 ||
      current_frame_ >= static_cast<int>(sprite->editor.Frames.size())) {
    return absl::FailedPreconditionError("Select a sprite frame");
  }
  if (!rom_ || !rom_->is_loaded() || !game_data()) {
    return absl::FailedPreconditionError(
        "Load a ROM before editing sprite pixels");
  }
  if (const auto* binding = current_sprite_binding();
      binding &&
      std::any_of(binding->graphics_sources.begin(),
                  binding->graphics_sources.end(),
                  [](const auto& source) { return source.kind != "sheet"; }))
    return absl::FailedPreconditionError(
        "This asset uses BIN or raw ROM graphics. Edit BIN pixels in Graphics "
        "Scratch, export the BIN, then Reload graphics sources here. Raw ROM "
        "bindings are read-only preview ranges.");
  RefreshSpritePreviewGraphics(true, true);
  if (!graphics_binding_status_.ok())
    return graphics_binding_status_;
  if (!palette_binding_status_.ok())
    return palette_binding_status_;
  std::array<uint8_t, 8> slots;
  std::copy_n(current_sheets_, 8, slots.begin());
  const auto frame = sprite->editor.Frames[current_frame_];
  const auto palettes = sprite_palettes_;
  const std::string source =
      preview_use_room_palette_
          ? absl::StrFormat("room %03X CGRAM rows 8-15; sprite slots %02X",
                            preview_room_, preview_spriteset_)
          : (current_sprite_binding()
                 ? absl::StrFormat(
                       "sprite asset binding; preview spriteset %02X",
                       preview_spriteset_)
                 : absl::StrFormat("preview spriteset %02X",
                                   preview_spriteset_));
  auto context = sprite_graphics_context::Make(
      frame, current_frame_, selected_tile_index_, slots, palettes, game_data(),
      sprite->sprName, source);
  if (!context.ok())
    return context.status();
  const auto* owner = game_data();
  context->render_preview = [frame, slots, palettes, owner]() {
    return sprite_graphics_context::RenderCapturedFrame(frame, slots, palettes,
                                                        owner);
  };
  auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
  if (!manager)
    return absl::FailedPreconditionError("Editor manager unavailable");
  const int sprite_index = current_custom_sprite_index_;
  const int frame_index = current_frame_;
  const int tile_index = selected_tile_index_;
  context->return_to_source = [this, manager, sprite_index, frame_index,
                               tile_index]() {
    if (sprite_index >= 0 &&
        sprite_index < static_cast<int>(custom_sprites_.size())) {
      current_custom_sprite_index_ = sprite_index;
      if (frame_index <
          static_cast<int>(
              custom_sprites_[sprite_index].editor.Frames.size())) {
        current_frame_ = frame_index;
        selected_tile_index_ = tile_index;
      }
      preview_needs_update_ = true;
      gfx_buffer_loaded_ = false;
    }
    manager->SwitchToEditor(EditorType::kSprite, true);
  };
  auto* editor_set = manager->GetCurrentEditorSet();
  if (!editor_set || !editor_set->GetGraphicsEditor()) {
    return absl::FailedPreconditionError("Graphics editor unavailable");
  }
  auto status = manager->EnsureEditorAssetsLoaded(EditorType::kGraphics);
  if (!status.ok())
    return status;
  status = editor_set->GetGraphicsEditor()->OpenInContext(std::move(*context));
  if (!status.ok())
    return status;
  manager->SwitchToEditor(EditorType::kGraphics, true);
  return absl::OkStatus();
}

void SpriteEditor::DrawSpritesetPicker(bool use_asset_binding) {
  if (!ImGui::CollapsingHeader(tr("Spriteset preview"),
                               ImGuiTreeNodeFlags_DefaultOpen)) {
    return;
  }
  if (game_data() == nullptr || rom_ == nullptr || !rom_->is_loaded()) {
    ImGui::TextDisabled(tr("Load a ROM to preview against spritesets."));
    return;
  }
  const auto* owner = dependencies_.project_context_provider
                          ? dependencies_.project_context_provider()
                          : project();
  const std::string root = owner && !owner->code_folder.empty()
                               ? owner->GetAbsolutePath(owner->code_folder)
                               : "";
  if (usage_rom_ != rom_ || !usage_areas_ || !usage_rooms_ ||
      root != preview_assignment_root_) {
    preview_assignment_root_ = root;
    preview_direct_room_row_ = false;
    usage_areas_ = zelda3::CollectOverworldAreaGfx(*rom_, game_data());
    usage_rooms_ = zelda3::CollectRoomGfx(
        *rom_, zelda3::ReadSpriteBuildAssignments(root).direct_c9_row);
    usage_rom_ = rom_;
  }

  uint8_t set = static_cast<uint8_t>(preview_spriteset_);
  if (gui::InputHexByte("Spriteset", &set,
                        static_cast<uint8_t>(zelda3::kNumSpritesets - 1))) {
    preview_spriteset_ = std::min<int>(set, zelda3::kNumSpritesets - 1);
    preview_direct_room_row_ = false;
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_DONE " Apply to sheets")) {
    ApplySpritesetToSheets(preview_spriteset_, use_asset_binding);
  }
  ShowHoverHint(
      "Slots 0-3 take the static sprite sheets, slots 4-7 this spriteset's "
      "values + 0x73 (OAM tiles 0x100-0x1FF).");
  DrawHoverDetailsToggle(use_asset_binding ? "CustomSheetsHover"
                                           : "VanillaSheetsHover");

  const auto& values = game_data()->spriteset_ids[preview_spriteset_];
  const auto slots = zelda3::SpriteSheetSlots(
      values, preview_direct_room_row_ ||
                  zelda3::IsUnderworldSpriteset(preview_spriteset_));
  ImGui::TextDisabled(
      "Values %02X %02X %02X %02X -> sheets %02X %02X %02X %02X", values[0],
      values[1], values[2], values[3], slots[4], slots[5], slots[6], slots[7]);

  const auto usage = zelda3::FindSpritesetUsage(preview_spriteset_,
                                                *usage_areas_, *usage_rooms_);
  auto hex_list = [](const std::vector<int>& ids) {
    if (ids.empty()) {
      return std::string("-");
    }
    std::string out;
    for (size_t i = 0; i < ids.size() && i < 24; ++i) {
      out += absl::StrFormat("%s%02X", i == 0 ? "" : " ", ids[i]);
    }
    if (ids.size() > 24) {
      out += absl::StrFormat(" (+%zu)", ids.size() - 24);
    }
    return out;
  };
  for (int state = 0; state < 3; ++state) {
    ImGui::TextWrapped("OW areas, state %d: %s", state,
                       hex_list(usage.ow_areas_by_state[state]).c_str());
  }
  ImGui::TextWrapped("Rooms: %s", hex_list(usage.rooms).c_str());

  // Room context: its header picks the spriteset and the CGRAM palette.
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetHexInputWidth() * 1.5f);
  if (ImGui::InputScalar("Room", ImGuiDataType_U16, &preview_room_, nullptr,
                         nullptr, "%03X",
                         ImGuiInputTextFlags_CharsHexadecimal)) {
    if (preview_use_room_palette_) {
      room_palette_cache_.reset();
      vanilla_preview_needs_update_ = true;
      preview_needs_update_ = true;
    }
  }
  ImGui::SameLine();
  const auto room = usage_rooms_->find(preview_room_);
  const bool available =
      room != usage_rooms_->end() &&
      room->second.SpriteRow() < static_cast<int>(zelda3::kNumSpritesets);
  ImGui::BeginDisabled(!available);
  if (ImGui::Button(ICON_MD_MEETING_ROOM " Use room")) {
    if (available) {
      preview_direct_room_row_ = room->second.direct_row;
      preview_spriteset_ = room->second.SpriteRow();
      ApplySpritesetToSheets(preview_spriteset_, use_asset_binding);
      preview_use_room_palette_ = true;
      room_palette_cache_.reset();
      gfx_buffer_loaded_ = false;
      vanilla_gfx_buffer_loaded_ = false;
      vanilla_preview_needs_update_ = true;
      preview_needs_update_ = true;
    }
  }
  ImGui::EndDisabled();
  ShowHoverHint("Use the room's resolved spriteset and sprite palette");
  if (!available)
    ImGui::TextDisabled("Room header or spriteset unavailable");
  if (ImGui::Checkbox(tr("Room palette (CGRAM rows 8-15)"),
                      &preview_use_room_palette_)) {
    room_palette_cache_.reset();
    gfx_buffer_loaded_ = false;
    vanilla_gfx_buffer_loaded_ = false;
    vanilla_preview_needs_update_ = true;
    preview_needs_update_ = true;
  }
  ShowHoverHint(
      "Off: palette rows from the sprite binding (Sprite Asset panel). On: "
      "the rows the game loads for the room above.");

  if (use_asset_binding)
    DrawFrameTileWarnings();
  DrawGameplayChecks();
  DrawFrameOwnership(use_asset_binding);
  ImGui::Separator();
}

void SpriteEditor::DrawFrameOwnership(bool custom) {
  const bool open = ImGui::TreeNode(tr("Frame ownership"));
  gui::AutoRegisterLastItem("tree", "sprite_frame_ownership");
  if (!open)
    return;
  ImGui::TextWrapped(
      "Inspect the room's ROM spriteset, independently of preview sheets. "
      "Slots 0-3 are numbered within each OBJ page.");
  if (ImGui::Button(tr("Use preview context"))) {
    ownership_room_ = preview_room_;
    ownership_snapshot_.clear();
    if (custom) {
      const auto* sprite = current_custom_sprite();
      int id = -1;
      if (sprite && absl::SimpleAtoi(sprite->property_sprid.Text, &id) &&
          id >= 0 && id <= 255)
        ownership_actor_ = static_cast<uint8_t>(id);
      else
        ownership_snapshot_ = "Actor ID unavailable. Enter it in hex.";
    } else {
      ownership_actor_ = static_cast<uint8_t>(current_sprite_id_);
    }
  }
  if (ImGui::InputScalar("Room (hex)", ImGuiDataType_U16, &ownership_room_,
                         nullptr, nullptr, "%03X",
                         ImGuiInputTextFlags_CharsHexadecimal))
    ownership_snapshot_.clear();
  if (gui::InputHexByte("Actor ID", &ownership_actor_))
    ownership_snapshot_.clear();
  if (ImGui::Combo("World of entry", &ownership_world_,
                   "Unknown (use frame if present)\0Light World ($00)\0"
                   "Dark World ($40)\0"))
    ownership_snapshot_.clear();
  gui::AutoRegisterLastItem("combo", "sprite_entry_world");
  if (ImGui::InputTextWithHint("OAM JSON", "Optional frame evidence path",
                               ownership_frame_path_.data(),
                               ownership_frame_path_.size()))
    ownership_snapshot_.clear();
  const bool supplied = ownership_frame_path_[0] != '\0';
  if (custom && !supplied)
    ImGui::TextWrapped(
        "Uses the current pose's OBJ indices against the room. "
        "Confirm the actor ID. External BIN art is not a ROM sheet.");
  if (ownership_generation_ != rom_reload_generation_)
    ownership_snapshot_.clear();
  if (custom && !supplied && dependencies_.gfx_group_workspace) {
    const auto* sprite = current_custom_sprite();
    if (sprite && current_frame_ >= 0 &&
        current_frame_ < static_cast<int>(sprite->editor.Frames.size())) {
      const auto label =
          absl::StrFormat("Snapshot poses for $%02X", ownership_actor_);
      if (ImGui::Button(label.c_str())) {
        auto& workspace = *dependencies_.gfx_group_workspace;
        GfxGroupWorkspaceState::PoseSnapshot capture;
        capture.name = sprite->sprName;
        capture.choice = current_frame_ + 2;
        bool valid = true;
        for (const auto& frame : sprite->editor.Frames) {
          auto& cells = capture.page_one.emplace_back();
          for (const auto& tile : frame.Tiles) {
            if (tile.id > 0x1FF) {
              valid = false;
              break;
            }
            if (tile.id < 0x100)
              continue;
            for (int n = 0; n < (tile.size ? 4 : 1); ++n)
              cells.set(zelda3::SpriteObjectCell(tile.id, n) & 0xFF);
          }
          if (!valid)
            break;
        }
        if (valid) {
          workspace.poses[ownership_actor_] = std::move(capture);
          auto& actors = workspace.compare_actors;
          if (std::find(actors.begin(), actors.end(), ownership_actor_) ==
              actors.end())
            actors.push_back(ownership_actor_);
          ownership_snapshot_ =
              "Captured for Gfx Groups > Spritesets > Compare enemies. Capture "
              "again after edits.";
        } else {
          ownership_snapshot_ =
              "Invalid OBJ tile above $1FF. Previous snapshots unchanged.";
        }
        ownership_generation_ = rom_reload_generation_;
      }
    }
  }
  const bool inspect = ImGui::Button(tr("Inspect frame"));
  gui::AutoRegisterLastItem("button", "sprite_inspect_frame");
  if (inspect) {
    zelda3::FrameOwnershipRequest request;
    request.room = ownership_room_;
    request.id = ownership_actor_;
    if (ownership_world_ != 0)
      request.saved_world = ownership_world_ == 2 ? 0x40 : 0x00;
    request.evidence_path = ownership_frame_path_.data();
    if (project())
      request.requirements_path = project()->SpriteRequirementsPath();
    const auto* sprite = current_custom_sprite();
    if (custom && !supplied && sprite && current_frame_ >= 0 &&
        current_frame_ < static_cast<int>(sprite->editor.Frames.size())) {
      request.pose_source = absl::StrFormat("editor frame %d", current_frame_);
      for (const auto& tile : sprite->editor.Frames[current_frame_].Tiles) {
        request.pose.push_back(
            {tile.id, tile.size, sprite_authoring::OffsetX(tile),
             sprite_authoring::OffsetY(tile), tile.palette, tile.priority});
      }
    }
    const auto report = zelda3::InspectSpriteFrame(*rom_, request);
    ownership_generation_ = rom_reload_generation_;
    ownership_snapshot_ =
        report.ok() ? report->text : std::string(report.status().message());
  }
  if (!ownership_snapshot_.empty()) {
    ImGui::TextDisabled(
        tr("Snapshot. Inspect again after edits or frame changes."));
    if (ImGui::SmallButton(tr("Copy report")))
      ImGui::SetClipboardText(ownership_snapshot_.c_str());
    gui::AutoRegisterLastItem("button", "sprite_frame_report",
                              ownership_snapshot_);
    ImGui::TextWrapped("%s", ownership_snapshot_.c_str());
  }
  ImGui::TreePop();
}

void SpriteEditor::DrawFrameTileWarnings() {
  if (!rom_ || !rom_->is_loaded()) {
    return;
  }
  const auto* sprite = current_custom_sprite();
  if (sprite == nullptr || current_frame_ < 0 ||
      current_frame_ >= static_cast<int>(sprite->editor.Frames.size())) {
    return;
  }
  auto tiles = internal::FrameTiles8x8(sprite->editor.Frames[current_frame_]);
  if (const auto* binding = current_sprite_binding()) {
    const auto before = tiles.size();
    tiles.erase(
        std::remove_if(tiles.begin(), tiles.end(),
                       [&](int tile) {
                         const int slot = zelda3::SpriteSlotForTile(tile);
                         return slot >= 0 && slot < 8 &&
                                binding->graphics_sources[slot].kind != "sheet";
                       }),
        tiles.end());
    if (tiles.size() != before)
      ImGui::TextWrapped(
          "%zu tiles use BIN/raw ROM sources; ROM sheet usage checks apply "
          "only to the remaining tiles.",
          before - tiles.size());
  }
  if (tiles.empty())
    return;
  std::array<uint8_t, 8> slots;
  std::copy_n(current_sheets_, 8, slots.begin());
  const auto options = core::BuildGfxSheetInventoryOptions(project());
  std::string key =
      absl::StrFormat("%d:%d:", current_custom_sprite_index_, current_frame_);
  for (uint8_t sheet : slots) {
    key += absl::StrFormat("%02X", sheet);
  }
  for (int tile : tiles) {
    key += absl::StrFormat(",%X", tile);
  }
  for (uint16_t sheet : options.reserved_sheets) {
    key += absl::StrFormat("r%X", sheet);
  }
  if (key != tile_check_key_) {
    tile_check_key_ = key;
    tile_issues_ =
        zelda3::CheckSpriteTiles(*rom_, tiles, slots, options.reserved_sheets);
    tile_check_count_ = tiles.size();
  }

  if (tile_issues_.empty()) {
    ImGui::TextColored(gui::GetSuccessColor(),
                       ICON_MD_CHECK " Frame %d: all %zu 8x8 tiles have art",
                       current_frame_, tile_check_count_);
    return;
  }
  ImGui::TextColored(gui::GetWarningColor(),
                     ICON_MD_WARNING
                     " Frame %d: %zu of %zu 8x8 tiles need "
                     "attention",
                     current_frame_, tile_issues_.size(), tile_check_count_);
  for (size_t i = 0; i < tile_issues_.size() && i < 8; ++i) {
    const auto& issue = tile_issues_[i];
    const char* what =
        issue.kind == zelda3::SpriteTileIssue::Kind::kBlank
            ? "blank"
            : (issue.kind == zelda3::SpriteTileIssue::Kind::kReservedSheet
                   ? "reserved sheet"
                   : "sheet unreadable");
    ImGui::BulletText("tile 0x%03X, slot %d (sheet 0x%02X): %s", issue.tile,
                      issue.slot, issue.sheet, what);
  }
  if (tile_issues_.size() > 8) {
    ImGui::TextDisabled("... %zu more", tile_issues_.size() - 8);
  }
}

void SpriteEditor::SelectSheetTileFromPicker(int tile_id,
                                             bool use_asset_binding) {
  if (tile_id < 0 || tile_id >= 512) {
    return;
  }
  auto pipeline = Pipeline(use_asset_binding);
  *pipeline.selected_sheet_tile_id = tile_id;
  if (!use_asset_binding) {
    return;
  }
  if (current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >=
          static_cast<int>(custom_sprites_.size())) {
    return;
  }
  auto& sprite = custom_sprites_[current_custom_sprite_index_];
  if (current_frame_ < 0 ||
      current_frame_ >= static_cast<int>(sprite.editor.Frames.size())) {
    return;
  }
  auto& frame = sprite.editor.Frames[current_frame_];
  if (selected_tile_index_ < 0 ||
      selected_tile_index_ >= static_cast<int>(frame.Tiles.size())) {
    return;
  }
  const bool owns_transaction = !undo_snapshot_pending_;
  if (owns_transaction) {
    BeginUndoTransaction();
  }
  frame.Tiles[selected_tile_index_].id = static_cast<uint16_t>(tile_id);
  MarkSpriteMutated();
  preview_needs_update_ = true;
  if (owns_transaction) {
    CommitUndoTransaction();
  }
}

void SpriteEditor::DrawCurrentSheets(bool use_asset_binding) {
  auto pipeline = Pipeline(use_asset_binding);
  if (ImGui::BeginChild(gui::GetID(use_asset_binding ? "custom_sheet_label"
                                                     : "vanilla_sheet_label"),
                        ImVec2(ImGui::GetContentRegionAvail().x, 0),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_NoDecoration)) {
    DrawSpritesetPicker(use_asset_binding);
    auto* sheets = pipeline.sheets;
    // Track previous sheet values for change detection
    bool sheets_changed = false;
    const bool owns_transaction =
        use_asset_binding && current_custom_sprite() && !undo_snapshot_pending_;
    if (owns_transaction)
      BeginUndoTransaction();

    for (int i = 0; i < 8; i++) {
      std::string sheet_label = absl::StrFormat("Sheet %d", i);
      if (gui::InputHexByte(sheet_label.c_str(), &sheets[i])) {
        sheets_changed = true;
      }
      if (i % 2 == 0)
        ImGui::SameLine();
    }

    // Reload graphics buffer if sheets changed
    if (sheets_changed) {
      *pipeline.gfx_buffer_loaded = false;
      pipeline.sync->valid = false;
      *pipeline.preview_needs_update = true;
      if (use_asset_binding && current_custom_sprite() &&
          current_sprite_binding() != nullptr) {
        auto& binding = custom_sprite_bindings_[current_custom_sprite_index_];
        std::copy_n(current_sheets_, 8, binding.sheets.begin());
        MarkSpriteMutated();
      }
    }
    if (owns_transaction)
      CommitUndoTransaction();

    if (*pipeline.selected_sheet_tile_id >= 0) {
      ImGui::TextDisabled("Picked tile: $%03X (%d)",
                          *pipeline.selected_sheet_tile_id,
                          *pipeline.selected_sheet_tile_id);
    }

    auto& sheet_canvas = *pipeline.sheet_canvas;
    sheet_canvas.GetConfig().role = gui::CanvasRole::kSelectionSource;
    sheet_canvas.DrawBackground();
    sheet_canvas.DrawContextMenu();
    sheet_canvas.DrawTileSelector(16);
    if (sheet_canvas.IsMouseHovering() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      const ImVec2 origin(
          sheet_canvas.zero_point().x + sheet_canvas.scrolling().x + 1.0f,
          sheet_canvas.zero_point().y + sheet_canvas.scrolling().y + 1.0f);
      const ImVec2 mouse_pos = ImGui::GetIO().MousePos;
      const int col = std::clamp(
          static_cast<int>(std::floor((mouse_pos.x - origin.x) / 16.0f)), 0,
          15);
      const int row = std::clamp(
          static_cast<int>(std::floor((mouse_pos.y - origin.y) / 16.0f)), 0,
          31);
      SelectSheetTileFromPicker(row * 16 + col, use_asset_binding);
    }
    for (int i = 0; i < 8; i++) {
      const auto* binding =
          use_asset_binding ? current_sprite_binding() : nullptr;
      if (binding && binding->graphics_sources[i].kind != "sheet") {
        RefreshSpritePreviewGraphics(true, true);
        if (pipeline.gfx_buffer->size() < static_cast<size_t>(i + 1) * 4096)
          continue;
        auto& sheet = external_sheet_previews_[i];
        const std::vector<uint8_t> pixels(
            pipeline.gfx_buffer->begin() + i * 4096,
            pipeline.gfx_buffer->begin() + (i + 1) * 4096);
        const bool create = !sheet.is_active();
        bool palette_changed = false;
        if (!pipeline.palettes->empty()) {
          const auto& palette = pipeline.palettes->palette_ref(0);
          palette_changed = sheet.palette().size() != palette.size();
          if (!palette_changed)
            for (size_t color = 0; color < palette.size(); ++color)
              palette_changed |=
                  sheet.palette()[color].snes() != palette[color].snes();
        }
        if (create || sheet.vector() != pixels || palette_changed) {
          if (create)
            sheet.Create(128, 32, 8, pixels);
          else
            sheet.set_data(pixels);
          if (!pipeline.palettes->empty())
            sheet.SetPalette(pipeline.palettes->palette_ref(0));
          gfx::Arena::Get().QueueTextureCommand(
              create ? gfx::Arena::TextureCommandType::CREATE
                     : gfx::Arena::TextureCommandType::UPDATE,
              &sheet);
        }
        sheet_canvas.DrawBitmap(sheet, 1, (i * 0x40) + 1, 2);
        continue;
      }
      if (sheets[i] >= gfx::Arena::Get().gfx_sheets().size())
        continue;
      auto& sheet = gfx::Arena::Get().gfx_sheets().at(sheets[i]);
      if (sheet.is_active() && !sheet.texture())
        sheet.CreateTexture();
      sheet_canvas.DrawBitmap(sheet, 1, (i * 0x40) + 1, 2);
    }
    if (*pipeline.selected_sheet_tile_id >= 0 &&
        *pipeline.selected_sheet_tile_id < 512) {
      const int sel_col = *pipeline.selected_sheet_tile_id % 16;
      const int sel_row = *pipeline.selected_sheet_tile_id / 16;
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      sheet_canvas.DrawRect(
          1 + sel_col * 16, 1 + sel_row * 16, 16, 16,
          gui::ConvertColorToImVec4(theme.success.WithAlpha(0.85f)));
    }
    sheet_canvas.DrawGrid();
    sheet_canvas.DrawOverlay();
  }
  ImGui::EndChild();
}

void SpriteEditor::DrawSpritesList() {
  if (ImGui::BeginChild(gui::GetID("##SpritesList"),
                        ImVec2(ImGui::GetContentRegionAvail().x, 0),
                        ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_NoDecoration)) {
    auto* labels = rom() ? rom()->resource_label() : nullptr;
    int i = 0;
    for (const auto each_sprite_name : zelda3::kSpriteDefaultNames) {
      gui::IdScope sprite_scope(i);
      if (labels) {
        labels->SelectableLabelWithNameEdit(
            current_sprite_id_ == i, "Sprite Names", util::HexByte(i),
            zelda3::kSpriteDefaultNames[i].data());
      } else {
        ImGui::Selectable(each_sprite_name.c_str(), current_sprite_id_ == i);
      }
      if (ImGui::IsItemClicked()) {
        SelectVanillaSprite(i);
      }
      i++;
    }
  }
  ImGui::EndChild();
}

// ============================================================
// Custom ZSM Sprite Editor
// ============================================================

void SpriteEditor::DrawCustomSprites() {
  NoteShortcutFocus(SpriteMode::kCustom);
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
    active_mode_ = SpriteMode::kCustom;
  }
  if (BeginTable("##CustomSpritesTable", 3,
                 ImGuiTableFlags_Resizable | ImGuiTableFlags_Borders,
                 ImVec2(0, 0))) {
    TableSetupColumn("Sprite Data", ImGuiTableColumnFlags_WidthFixed,
                     gui::ScaledPx(300));
    TableSetupColumn("Canvas", ImGuiTableColumnFlags_WidthStretch);
    TableSetupColumn("Tilesheets", ImGuiTableColumnFlags_WidthFixed,
                     gui::ScaledPx(280));

    TableHeadersRow();
    TableNextRow();
    TableNextColumn();

    // Keep the canvas visible while scrolling the longer authoring controls.
    if (ImGui::BeginChild("##SpriteMetadata", ImVec2(0, 0)))
      DrawCustomSpritesMetadata();
    ImGui::EndChild();

    TableNextColumn();
    DrawZSpriteOnCanvas();

    TableNextColumn();
    DrawCurrentSheets(true);

    EndTable();
  }
}

void SpriteEditor::DrawCustomSpritesMetadata() {
  if (!asset_load_status_.ok())
    ImGui::TextWrapped("%s", asset_load_status_.ToString().c_str());
  // File operations toolbar
  if (ImGui::Button(ICON_MD_ADD " New")) {
    CreateNewZSprite();
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_FOLDER_OPEN " Open")) {
    std::string file_path = util::FileDialogWrapper::ShowOpenFileDialog();
    if (!file_path.empty()) {
      status_ = OpenSpriteAsset(file_path);
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_SAVE " Save")) {
    if (current_custom_sprite_index_ >= 0 &&
        current_custom_sprite_index_ <
            static_cast<int>(custom_sprites_.size())) {
      const std::string& zsm_path = GetCurrentZsmPath();
      if (zsm_path.empty()) {
        SaveZsmFileAs();
      } else {
        SaveZsmFile(zsm_path);
      }
    }
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_SAVE_AS " Save As")) {
    SaveZsmFileAs();
  }
  DrawHoverDetailsToggle("CustomMetaHover");

  Separator();

  // Sprite list
  Text(tr("Loaded Sprites:"));
  const float avail_y = std::max(0.0f, ImGui::GetContentRegionAvail().y);
  const float metadata_reserve = std::min(160.0f, avail_y * 0.45f);
  const float list_budget = std::max(0.0f, avail_y - metadata_reserve);
  const float preferred_list = std::clamp(avail_y * 0.35f, 180.0f, 280.0f);
  const float list_height = std::min(preferred_list, list_budget);
  if (ImGui::BeginChild("SpriteList", ImVec2(0, list_height),
                        ImGuiChildFlags_Borders)) {
    for (size_t i = 0; i < custom_sprites_.size(); i++) {
      std::string label = custom_sprites_[i].sprName.empty()
                              ? "Unnamed Sprite"
                              : custom_sprites_[i].sprName;
      gui::IdScope sprite_scope(static_cast<int>(i));
      if (Selectable(label.c_str(), current_custom_sprite_index_ == (int)i)) {
        current_custom_sprite_index_ = static_cast<int>(i);
        current_frame_ = custom_sprites_[i].editor.Frames.empty() ? -1 : 0;
        current_animation_index_ =
            custom_sprites_[i].animations.empty() ? -1 : 0;
        selected_tile_index_ = -1;
        selected_routine_index_ = -1;
        animation_playing_ = false;
        frame_timer_ = 0.0f;
        preview_needs_update_ = true;
        ApplyCurrentSpriteBinding();
        (void)CheckCurrentSpriteSource();
      }
    }
  }
  ImGui::EndChild();

  DrawProjectZsmBrowser();

  Separator();

  // Show properties for selected sprite
  if (current_custom_sprite_index_ >= 0 &&
      current_custom_sprite_index_ < (int)custom_sprites_.size()) {
    BeginUndoTransaction();
    DrawSpriteAssetBindings();
    if (gui::BeginThemedTabBar("SpriteDataTabs")) {
      if (ImGui::BeginTabItem(tr("Properties"))) {
        DrawSpritePropertiesPanel();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem(tr("Animations"))) {
        DrawAnimationPanel();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem(tr("Behavior"))) {
        DrawSpriteBehaviorPanel();
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem(tr("Routines"))) {
        DrawUserRoutinesPanel();
        ImGui::EndTabItem();
      }
      gui::EndThemedTabBar();
    }
  } else {
    Text(tr("No sprite selected"));
  }
  CommitUndoTransaction();
}

absl::Status SpriteEditor::Copy() {
  if (current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >= static_cast<int>(custom_sprites_.size()))
    return absl::FailedPreconditionError(
        "Select a custom sprite frame to copy");
  const auto& frames =
      custom_sprites_[current_custom_sprite_index_].editor.Frames;
  if (current_frame_ < 0 || current_frame_ >= static_cast<int>(frames.size()))
    return absl::FailedPreconditionError("Select a frame to copy");
  frame_clipboard_ = frames[current_frame_];
  return absl::OkStatus();
}

absl::Status SpriteEditor::Cut() {
  RETURN_IF_ERROR(Copy());
  auto& sprite = custom_sprites_[current_custom_sprite_index_];
  if (sprite.editor.Frames.size() <= 1)
    return absl::FailedPreconditionError(
        "Cannot cut the last frame; copied it instead");
  BeginUndoTransaction();
  sprite_authoring::DeleteFrame(sprite, current_frame_);
  current_frame_ = std::min(current_frame_,
                            static_cast<int>(sprite.editor.Frames.size()) - 1);
  selected_tile_index_ = -1;
  MarkSpriteMutated();
  CommitUndoTransaction();
  return absl::OkStatus();
}

absl::Status SpriteEditor::Paste() {
  if (!frame_clipboard_ || current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >= static_cast<int>(custom_sprites_.size()))
    return absl::FailedPreconditionError(
        "Copy a frame and select a destination sprite");
  auto& sprite = custom_sprites_[current_custom_sprite_index_];
  if (sprite.editor.Frames.size() >= sprite_authoring::kMaxFrames)
    return absl::OutOfRangeError("ZSM animations address at most 256 frames");
  BeginUndoTransaction();
  sprite.editor.Frames.push_back(*frame_clipboard_);
  current_frame_ = static_cast<int>(sprite.editor.Frames.size()) - 1;
  selected_tile_index_ = -1;
  MarkSpriteMutated();
  CommitUndoTransaction();
  return absl::OkStatus();
}

void SpriteEditor::CreateNewZSprite() {
  CommitUndoTransaction();
  zsprite::ZSprite new_sprite;
  new_sprite.Reset();
  new_sprite.sprName = "New Sprite";

  // Add default frame
  new_sprite.editor.Frames.emplace_back();

  // Add default animation
  new_sprite.animations.emplace_back(0, 0, 1, "Idle");

  custom_sprites_.push_back(std::move(new_sprite));
  custom_sprite_paths_.push_back(std::string());
  project::SpriteAssetBinding binding;
  std::copy_n(current_sheets_, 8, binding.sheets.begin());
  custom_sprite_bindings_.push_back(std::move(binding));
  source_checked_ = false;
  current_custom_sprite_index_ = static_cast<int>(custom_sprites_.size()) - 1;
  active_mode_ = SpriteMode::kCustom;
  current_frame_ = 0;
  current_animation_index_ = 0;
  selected_tile_index_ = -1;
  selected_routine_index_ = -1;
  animation_playing_ = false;
  frame_timer_ = 0.0f;
  zsm_dirty_ = true;
  dirty_sprite_indices_.insert(current_custom_sprite_index_);
  preview_needs_update_ = true;
  ApplyCurrentSpriteBinding();
}

void SpriteEditor::LoadZsmFile(const std::string& path) {
  zsprite::ZSprite sprite;
  status_ = sprite.Load(path);
  if (status_.ok()) {
    custom_sprites_.push_back(std::move(sprite));
    custom_sprite_paths_.push_back(path);
    project::SpriteAssetBinding binding;
    binding.zsm_path = path;
    std::copy_n(current_sheets_, 8, binding.sheets.begin());
    if (project()) {
      for (const auto& saved : project()->sprite_assets) {
        if (project()->GetAbsolutePath(saved.zsm_path) == path) {
          binding = saved;
          break;
        }
      }
    }
    custom_sprite_bindings_.push_back(std::move(binding));
    current_custom_sprite_index_ = static_cast<int>(custom_sprites_.size()) - 1;
    active_mode_ = SpriteMode::kCustom;
    current_frame_ = custom_sprites_.back().editor.Frames.empty() ? -1 : 0;
    current_animation_index_ =
        custom_sprites_.back().animations.empty() ? -1 : 0;
    selected_tile_index_ = -1;
    selected_routine_index_ = -1;
    animation_playing_ = false;
    frame_timer_ = 0.0f;
    zsm_dirty_ = !dirty_sprite_indices_.empty();
    preview_needs_update_ = true;
    ApplyCurrentSpriteBinding();
    (void)CheckCurrentSpriteSource();
  }
}

void SpriteEditor::SaveZsmFile(const std::string& path) {
  CommitUndoTransaction();
  if (current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >=
          static_cast<int>(custom_sprites_.size())) {
    status_ = absl::FailedPreconditionError("Select a sprite asset");
    return;
  }
  status_ = custom_sprites_[current_custom_sprite_index_].Save(path);
  if (status_.ok()) {
    SetCurrentZsmPath(path);
    auto& binding = custom_sprite_bindings_[current_custom_sprite_index_];
    binding.zsm_path = path;
    if (project()) {
      const auto normalized =
          std::filesystem::absolute(path).lexically_normal().string();
      auto& assets = project()->sprite_assets;
      auto found =
          std::find_if(assets.begin(), assets.end(), [&](const auto& asset) {
            return project()->GetAbsolutePath(asset.zsm_path) == normalized;
          });
      if (found == assets.end())
        assets.push_back(binding);
      else
        *found = binding;
      sprite_bindings_pending_ = true;
    }
    dirty_sprite_indices_.erase(current_custom_sprite_index_);
    zsm_dirty_ = !dirty_sprite_indices_.empty();
  }
}

void SpriteEditor::SaveZsmFileAs() {
  if (current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >=
          static_cast<int>(custom_sprites_.size())) {
    status_ = absl::FailedPreconditionError("Select a sprite asset");
    return;
  }
  status_ = absl::OkStatus();
  std::string path =
      util::FileDialogWrapper::ShowSaveFileDialog("sprite.zsm", "zsm");
  if (path.empty()) {
    status_ = absl::CancelledError("Sprite Save As was cancelled");
    return;
  }
  SaveZsmFile(path);
}

// ============================================================
// Properties Panel
// ============================================================

void SpriteEditor::DrawSpritePropertiesPanel() {
  auto& sprite = custom_sprites_[current_custom_sprite_index_];

  // Basic info
  Text(tr("Sprite Info"));
  Separator();

  char name_buf[256];
  CopyStringToBuffer(sprite.sprName, name_buf);
  if (ImGui::InputText(tr("Name"), name_buf, sizeof(name_buf))) {
    sprite.sprName = name_buf;
    sprite.property_sprname.Text = name_buf;
    MarkSpriteMutated();
  }

  char id_buf[32];
  CopyStringToBuffer(sprite.property_sprid.Text, id_buf);
  if (ImGui::InputText(tr("Sprite ID"), id_buf, sizeof(id_buf))) {
    sprite.property_sprid.Text = id_buf;
    MarkSpriteMutated();
  }

  Separator();
  DrawStatProperties();

  Separator();
  DrawBooleanProperties();
}

void SpriteEditor::DrawStatProperties() {
  auto& sprite = custom_sprites_[current_custom_sprite_index_];

  Text(tr("Stats"));

  // Use InputInt for numeric values
  int prize = ParseIntOrDefault(sprite.property_prize.Text);
  if (ImGui::InputInt(tr("Prize"), &prize)) {
    sprite.property_prize.Text = std::to_string(std::clamp(prize, 0, 255));
    MarkSpriteMutated();
  }

  int palette = ParseIntOrDefault(sprite.property_palette.Text);
  if (ImGui::InputInt(tr("Palette"), &palette)) {
    sprite.property_palette.Text = std::to_string(std::clamp(palette, 0, 7));
    MarkSpriteMutated();
  }

  int oamnbr = ParseIntOrDefault(sprite.property_oamnbr.Text);
  if (ImGui::InputInt(tr("OAM Count"), &oamnbr)) {
    sprite.property_oamnbr.Text = std::to_string(std::clamp(oamnbr, 0, 255));
    MarkSpriteMutated();
  }

  int hitbox = ParseIntOrDefault(sprite.property_hitbox.Text);
  if (ImGui::InputInt(tr("Hitbox"), &hitbox)) {
    sprite.property_hitbox.Text = std::to_string(std::clamp(hitbox, 0, 255));
    MarkSpriteMutated();
  }

  int health = ParseIntOrDefault(sprite.property_health.Text);
  if (ImGui::InputInt(tr("Health"), &health)) {
    sprite.property_health.Text = std::to_string(std::clamp(health, 0, 255));
    MarkSpriteMutated();
  }

  int damage = ParseIntOrDefault(sprite.property_damage.Text);
  if (ImGui::InputInt(tr("Damage"), &damage)) {
    sprite.property_damage.Text = std::to_string(std::clamp(damage, 0, 255));
    MarkSpriteMutated();
  }
}

void SpriteEditor::DrawBooleanProperties() {
  auto& sprite = custom_sprites_[current_custom_sprite_index_];

  Text(tr("Behavior Flags"));

  // Two columns for boolean properties
  if (ImGui::BeginTable("BoolProps", 2, ImGuiTableFlags_None)) {
    // Column 1
    ImGui::TableNextColumn();
    if (ImGui::Checkbox(tr("Blockable"), &sprite.property_blockable.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Can Fall"), &sprite.property_canfall.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Collision Layer"),
                        &sprite.property_collisionlayer.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Custom Death"),
                        &sprite.property_customdeath.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Damage Sound"),
                        &sprite.property_damagesound.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Deflect Arrows"),
                        &sprite.property_deflectarrows.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Deflect Projectiles"),
                        &sprite.property_deflectprojectiles.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Fast"), &sprite.property_fast.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Harmless"), &sprite.property_harmless.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Impervious"),
                        &sprite.property_impervious.IsChecked))
      MarkSpriteMutated();

    // Column 2
    ImGui::TableNextColumn();
    if (ImGui::Checkbox(tr("Impervious Arrow"),
                        &sprite.property_imperviousarrow.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Impervious Melee"),
                        &sprite.property_imperviousmelee.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Interaction"),
                        &sprite.property_interaction.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Is Boss"), &sprite.property_isboss.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Persist"), &sprite.property_persist.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Shadow"), &sprite.property_shadow.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Small Shadow"),
                        &sprite.property_smallshadow.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Stasis"), &sprite.property_statis.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Statue"), &sprite.property_statue.IsChecked))
      MarkSpriteMutated();
    if (ImGui::Checkbox(tr("Water Sprite"),
                        &sprite.property_watersprite.IsChecked))
      MarkSpriteMutated();

    ImGui::EndTable();
  }
}

// ============================================================
// Animation Panel
// ============================================================

void SpriteEditor::DrawAnimationPanel() {
  auto& sprite = custom_sprites_[current_custom_sprite_index_];

  if (ImGui::Button(tr("Copy draw tables (ASM)"))) {
    auto tables = ExportCurrentSpriteDraw();
    draw_export_status_ = tables.status();
    if (tables.ok())
      ImGui::SetClipboardText(tables->c_str());
  }
  ShowHoverHint(
      "Copy a draw-table candidate. Does not register or patch a sprite.");
  ImGui::SameLine();
  if (ImGui::Button(tr("Export Full ZSM ASM"))) {
    auto full_asm = ExportCurrentSpriteZsmAsm();
    draw_export_status_ = full_asm.status();
    if (full_asm.ok())
      ImGui::SetClipboardText(full_asm->c_str());
  }
  ShowHoverHint(
      "Copy full Zarby ZSpriteMaker ASM (!SPRID, defines, Main/Draw, and user "
      "routines).");
  if (!draw_export_status_.ok())
    ImGui::TextWrapped("%s", draw_export_status_.ToString().c_str());

  // Playback controls
  const bool has_frames = !sprite.editor.Frames.empty();
  {
    gui::DisabledScope no_frames_guard(!has_frames);
    if (animation_playing_) {
      if (ImGui::Button(ICON_MD_STOP " Stop")) {
        animation_playing_ = false;
      }
    } else {
      if (ImGui::Button(ICON_MD_PLAY_ARROW " Play")) {
        animation_playing_ = true;
        frame_timer_ = 0.0f;
      }
    }
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_SKIP_PREVIOUS "##PrevFrame",
                                ImGui::GetFrameHeight())) {
      if (current_frame_ > 0) {
        current_frame_--;
        selected_tile_index_ = -1;
        preview_needs_update_ = true;
      }
    }
    ShowHoverHint("Previous Frame");
    ImGui::SameLine();
    if (gui::CenteredIconButton(ICON_MD_SKIP_NEXT "##NextFrame",
                                ImGui::GetFrameHeight())) {
      if (current_frame_ < static_cast<int>(sprite.editor.Frames.size()) - 1) {
        current_frame_++;
        selected_tile_index_ = -1;
        preview_needs_update_ = true;
      }
    }
    ShowHoverHint("Next Frame");
  }
  ImGui::SameLine();
  if (has_frames) {
    Text(tr("Frame: %d / %d"), current_frame_,
         static_cast<int>(sprite.editor.Frames.size()) - 1);
  } else {
    Text("%s", tr("Frame: none"));
  }

  Separator();

  // Animation list
  Text(tr("Animations"));
  if (ImGui::Button(ICON_MD_ADD " Add Animation")) {
    int frame_count = static_cast<int>(sprite.editor.Frames.size());
    sprite.animations.emplace_back(0, std::clamp(frame_count - 1, 0, 255), 1,
                                   "New Animation");
    MarkSpriteMutated();
  }
  ShowHoverHint("Add a new animation sequence");

  if (ImGui::BeginChild("AnimList", ImVec2(0, 120), ImGuiChildFlags_Borders)) {
    for (size_t i = 0; i < sprite.animations.size(); i++) {
      auto& anim = sprite.animations[i];
      std::string label = anim.frame_name.empty() ? "Unnamed" : anim.frame_name;
      gui::IdScope anim_scope(static_cast<int>(i));
      if (Selectable(label.c_str(), current_animation_index_ == (int)i)) {
        current_animation_index_ = static_cast<int>(i);
        current_frame_ =
            sprite.editor.Frames.empty()
                ? -1
                : std::clamp<int>(
                      anim.frame_start, 0,
                      static_cast<int>(sprite.editor.Frames.size()) - 1);
        selected_tile_index_ = -1;
        frame_timer_ = 0;
        preview_needs_update_ = true;
      }
    }
  }
  ImGui::EndChild();

  // Edit selected animation
  if (current_animation_index_ >= 0 &&
      current_animation_index_ < (int)sprite.animations.size()) {
    auto& anim = sprite.animations[current_animation_index_];

    Separator();
    Text(tr("Animation Properties"));

    char anim_name[128];
    CopyStringToBuffer(anim.frame_name, anim_name);
    if (ImGui::InputText(tr("Name##Anim"), anim_name, sizeof(anim_name))) {
      anim.frame_name = anim_name;
      MarkSpriteMutated();
    }

    int start = anim.frame_start;
    int end = anim.frame_end;
    int speed = anim.frame_speed;

    if (ImGui::SliderInt(
            tr("Start Frame"), &start, 0,
            std::clamp((int)sprite.editor.Frames.size() - 1, 0, 255))) {
      anim.frame_start = static_cast<uint8_t>(start);
      anim.frame_end = std::max(anim.frame_start, anim.frame_end);
      end = anim.frame_end;
      MarkSpriteMutated();
    }
    if (ImGui::SliderInt(
            tr("End Frame"), &end, 0,
            std::clamp((int)sprite.editor.Frames.size() - 1, 0, 255))) {
      anim.frame_end = static_cast<uint8_t>(end);
      anim.frame_start = std::min(anim.frame_start, anim.frame_end);
      MarkSpriteMutated();
    }
    if (ImGui::SliderInt(tr("Ticks per frame (60 Hz)"), &speed, 1, 255)) {
      anim.frame_speed = static_cast<uint8_t>(speed);
      MarkSpriteMutated();
    }

    bool used_by_action = false;
    if (current_custom_sprite_index_ >= 0 &&
        current_custom_sprite_index_ <
            static_cast<int>(custom_sprite_bindings_.size())) {
      auto& actions = custom_sprite_bindings_[current_custom_sprite_index_]
                          .behavior.actions;
      used_by_action =
          std::any_of(actions.begin(), actions.end(), [&](const auto& action) {
            return action.animation == current_animation_index_;
          });
      gui::DisabledScope disabled_delete(used_by_action ||
                                         sprite.animations.size() <= 1);
      if (ImGui::Button(tr("Delete Animation")) &&
          sprite.animations.size() > 1) {
        for (auto& action : actions)
          if (action.animation > current_animation_index_)
            --action.animation;
        sprite.animations.erase(sprite.animations.begin() +
                                current_animation_index_);
        current_animation_index_ = std::min(current_animation_index_,
                                            (int)sprite.animations.size() - 1);
        MarkSpriteMutated();
      }
    }
    if (used_by_action)
      ImGui::TextDisabled(
          "Assign another animation to referencing actions before deleting.");
    ShowHoverHint("Delete the selected animation");
  }

  Separator();
  DrawFrameEditor();
}

void SpriteEditor::DrawFrameEditor() {
  auto& sprite = custom_sprites_[current_custom_sprite_index_];

  Text(tr("Frames"));
  {
    gui::DisabledScope max_frames_guard(sprite.editor.Frames.size() >=
                                        sprite_authoring::kMaxFrames);
    if (ImGui::Button(ICON_MD_ADD " Add Frame")) {
      if (sprite_authoring::AppendFrame(sprite)) {
        current_frame_ = static_cast<int>(sprite.editor.Frames.size()) - 1;
        selected_tile_index_ = -1;
        MarkSpriteMutated();
      }
    }
    ShowHoverHint("Add a new animation frame");
  }
  ImGui::SameLine();
  if (ImGui::Button(ICON_MD_DELETE " Delete Frame") &&
      sprite.editor.Frames.size() > 1 && current_frame_ >= 0) {
    if (sprite_authoring::DeleteFrame(sprite, current_frame_)) {
      current_frame_ =
          std::min(current_frame_, (int)sprite.editor.Frames.size() - 1);
      selected_tile_index_ = -1;
      frame_timer_ = 0;
      MarkSpriteMutated();
    }
  }
  ShowHoverHint("Delete the current frame and repair animation ranges");
  {
    gui::DisabledScope dup_guard(current_frame_ < 0 ||
                                 sprite.editor.Frames.size() >=
                                     sprite_authoring::kMaxFrames);
    if (ImGui::Button(tr("Duplicate Frame")) && current_frame_ >= 0 &&
        sprite_authoring::AppendFrame(sprite, current_frame_)) {
      current_frame_ = static_cast<int>(sprite.editor.Frames.size()) - 1;
      selected_tile_index_ = -1;
      MarkSpriteMutated();
    }
  }
  ImGui::TextDisabled("Up to 256 frames; duplicate appends a frame.");

  // Frame selector
  if (ImGui::BeginChild("FrameList", ImVec2(0, 80), ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    for (size_t i = 0; i < sprite.editor.Frames.size(); i++) {
      gui::IdScope frame_scope(static_cast<int>(i));
      std::string label = absl::StrFormat("F%d", i);
      if (Selectable(label.c_str(), current_frame_ == (int)i,
                     ImGuiSelectableFlags_None, ImVec2(40, 40))) {
        if (current_frame_ != static_cast<int>(i)) {
          current_frame_ = static_cast<int>(i);
          selected_tile_index_ = -1;
          preview_needs_update_ = true;
        }
      }
      ImGui::SameLine();
    }
  }
  ImGui::EndChild();

  // Edit tiles in current frame
  if (current_frame_ >= 0 &&
      current_frame_ < (int)sprite.editor.Frames.size()) {
    auto& frame = sprite.editor.Frames[current_frame_];

    Separator();
    Text(tr("Tiles in Frame %d"), current_frame_);

    {
      gui::DisabledScope tile_limit_guard(frame.Tiles.size() >= 128);
      if (ImGui::Button(ICON_MD_ADD " Add Tile") && frame.Tiles.size() < 128) {
        frame.Tiles.emplace_back();
        if (selected_sheet_tile_id_ >= 0 && selected_sheet_tile_id_ < 512) {
          frame.Tiles.back().id =
              static_cast<uint16_t>(selected_sheet_tile_id_);
        }
        frame.Tiles.back().x = sprite_authoring::kOriginX;
        frame.Tiles.back().y = sprite_authoring::kOriginY;
        selected_tile_index_ = static_cast<int>(frame.Tiles.size()) - 1;
        MarkSpriteMutated();
        preview_needs_update_ = true;
      }
      ShowHoverHint("Add a new tile to this frame (max 128)");
    }

    if (ImGui::BeginChild("TileList", ImVec2(0, 100),
                          ImGuiChildFlags_Borders)) {
      for (size_t i = 0; i < frame.Tiles.size(); i++) {
        gui::IdScope tile_scope(static_cast<int>(i));
        auto& tile = frame.Tiles[i];
        std::string label = absl::StrFormat("Tile %d (ID: %d)", i, tile.id);
        if (Selectable(label.c_str(), selected_tile_index_ == (int)i)) {
          selected_tile_index_ = static_cast<int>(i);
        }
      }
    }
    ImGui::EndChild();

    // Edit selected tile
    if (selected_tile_index_ >= 0 &&
        selected_tile_index_ < (int)frame.Tiles.size()) {
      {
        gui::DisabledScope up_guard(selected_tile_index_ <= 0);
        if (gui::CenteredIconButton(ICON_MD_ARROW_UPWARD "##TilePriorityUp",
                                    ImGui::GetFrameHeight()) &&
            selected_tile_index_ > 0) {
          std::swap(frame.Tiles[selected_tile_index_],
                    frame.Tiles[selected_tile_index_ - 1]);
          --selected_tile_index_;
          MarkSpriteMutated();
          preview_needs_update_ = true;
        }
        ShowHoverHint("Bring OAM tile forward in draw priority");
      }
      ImGui::SameLine();
      {
        gui::DisabledScope down_guard(selected_tile_index_ + 1 >=
                                      static_cast<int>(frame.Tiles.size()));
        if (gui::CenteredIconButton(ICON_MD_ARROW_DOWNWARD "##TilePriorityDown",
                                    ImGui::GetFrameHeight()) &&
            selected_tile_index_ + 1 < static_cast<int>(frame.Tiles.size())) {
          std::swap(frame.Tiles[selected_tile_index_],
                    frame.Tiles[selected_tile_index_ + 1]);
          ++selected_tile_index_;
          MarkSpriteMutated();
          preview_needs_update_ = true;
        }
        ShowHoverHint("Send OAM tile backward in draw priority");
      }

      auto& tile = frame.Tiles[selected_tile_index_];

      int tile_id = tile.id;
      if (ImGui::InputInt(tr("Tile ID"), &tile_id)) {
        tile.id = static_cast<uint16_t>(std::clamp(tile_id, 0, 511));
        MarkSpriteMutated();
        preview_needs_update_ = true;
      }

      int x = sprite_authoring::OffsetX(tile),
          y = sprite_authoring::OffsetY(tile);
      if (ImGui::InputInt(tr("X offset"), &x)) {
        tile.x = static_cast<uint8_t>(std::clamp(x, -128, 127) +
                                      sprite_authoring::kOriginX);
        MarkSpriteMutated();
        preview_needs_update_ = true;
      }
      if (ImGui::InputInt(tr("Y offset"), &y)) {
        tile.y = static_cast<uint8_t>(std::clamp(y, -112, 143) +
                                      sprite_authoring::kOriginY);
        MarkSpriteMutated();
        preview_needs_update_ = true;
      }

      int pal = std::clamp<int>(tile.palette, 0, 7);
      if (ImGui::SliderInt(tr("Palette##Tile"), &pal, 0, 7)) {
        tile.palette = static_cast<uint8_t>(pal);
        MarkSpriteMutated();
        preview_needs_update_ = true;
      }

      int priority = std::clamp<int>(tile.priority, 0, 3);
      if (ImGui::SliderInt(tr("BG priority"), &priority, 0, 3)) {
        tile.priority = static_cast<uint8_t>(priority);
        MarkSpriteMutated();
      }
      ImGui::TextDisabled(
          "BG priority is stored; preview has no background layers.");
      if (ImGui::Checkbox(tr("16x16"), &tile.size)) {
        MarkSpriteMutated();
        preview_needs_update_ = true;
      }
      ImGui::SameLine();
      if (ImGui::Checkbox(tr("Flip X"), &tile.mirror_x)) {
        MarkSpriteMutated();
        preview_needs_update_ = true;
      }
      ImGui::SameLine();
      if (ImGui::Checkbox(tr("Flip Y"), &tile.mirror_y)) {
        MarkSpriteMutated();
        preview_needs_update_ = true;
      }

      if (ImGui::Button(tr("Edit selected OAM pixels"))) {
        graphics_context_status_ = OpenSelectedOamGraphics();
      }
      if (!graphics_context_status_.ok()) {
        ImGui::TextWrapped(
            "%s", std::string(graphics_context_status_.message()).c_str());
      }

      {
        gui::DisabledScope dup_tile_guard(frame.Tiles.size() >= 128);
        if (ImGui::Button(tr("Duplicate Tile")) && frame.Tiles.size() < 128) {
          const auto copy = tile;
          frame.Tiles.push_back(copy);
          selected_tile_index_ = static_cast<int>(frame.Tiles.size()) - 1;
          MarkSpriteMutated();
          preview_needs_update_ = true;
        }
      }
      if (ImGui::Button(tr("Delete Tile"))) {
        frame.Tiles.erase(frame.Tiles.begin() + selected_tile_index_);
        selected_tile_index_ = -1;
        MarkSpriteMutated();
        preview_needs_update_ = true;
      }
      ShowHoverHint("Delete the selected tile");
    }
  }
}

void SpriteEditor::UpdateAnimationPlayback(float delta_time) {
  if (!animation_playing_ || current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >= (int)custom_sprites_.size()) {
    return;
  }

  auto& sprite = custom_sprites_[current_custom_sprite_index_];
  if (current_animation_index_ < 0 ||
      current_animation_index_ >= (int)sprite.animations.size()) {
    return;
  }

  auto& anim = sprite.animations[current_animation_index_];

  if (sprite_authoring::Advance(anim, sprite.editor.Frames.size(), delta_time,
                                current_frame_, frame_timer_)) {
    preview_needs_update_ = true;
  }
}

// ============================================================
// User Routines Panel
// ============================================================

void SpriteEditor::DrawUserRoutinesPanel() {
  auto& sprite = custom_sprites_[current_custom_sprite_index_];

  if (ImGui::Button(ICON_MD_ADD " Add Routine")) {
    sprite.userRoutines.emplace_back("New Routine", "; ASM code here\n");
    MarkSpriteMutated();
  }
  ShowHoverHint("Add a new ASM routine");

  // Routine list
  if (ImGui::BeginChild("RoutineList", ImVec2(0, 100),
                        ImGuiChildFlags_Borders)) {
    for (size_t i = 0; i < sprite.userRoutines.size(); i++) {
      gui::IdScope routine_scope(static_cast<int>(i));
      auto& routine = sprite.userRoutines[i];
      if (Selectable(routine.name.c_str(), selected_routine_index_ == (int)i)) {
        selected_routine_index_ = static_cast<int>(i);
      }
    }
  }
  ImGui::EndChild();

  // Edit selected routine
  if (selected_routine_index_ >= 0 &&
      selected_routine_index_ < (int)sprite.userRoutines.size()) {
    auto& routine = sprite.userRoutines[selected_routine_index_];

    Separator();

    char routine_name[128];
    CopyStringToBuffer(routine.name, routine_name);
    if (ImGui::InputText(tr("Routine Name"), routine_name,
                         sizeof(routine_name))) {
      routine.name = routine_name;
      MarkSpriteMutated();
    }

    Text(tr("ASM Code:"));

    // Multiline text input for code
    CopyStringToBuffer(routine.code, routine_code_buffer_.data(),
                       routine_code_buffer_.size());
    if (ImGui::InputTextMultiline("##RoutineCode", routine_code_buffer_.data(),
                                  routine_code_buffer_.size(),
                                  ImVec2(-1, 200))) {
      routine.code = routine_code_buffer_.data();
      MarkSpriteMutated();
    }

    if (ImGui::Button(tr("Delete Routine"))) {
      sprite.userRoutines.erase(sprite.userRoutines.begin() +
                                selected_routine_index_);
      selected_routine_index_ = -1;
      MarkSpriteMutated();
    }
    ShowHoverHint("Delete the selected routine");
  }
}

// ============================================================
// Graphics Pipeline
// ============================================================

SpriteEditor::PreviewPipeline SpriteEditor::Pipeline(bool use_asset_binding) {
  if (use_asset_binding) {
    return {&custom_sync_,
            &sprite_drawer_,
            &sprite_gfx_buffer_,
            &sprite_palettes_,
            &sprite_canvas_,
            &graphics_sheet_canvas_,
            current_sheets_,
            &gfx_buffer_loaded_,
            &preview_needs_update_,
            &graphics_binding_status_,
            &palette_binding_status_,
            &selected_sheet_tile_id_};
  }
  return {&vanilla_sync_,
          &vanilla_sprite_drawer_,
          &vanilla_gfx_buffer_,
          &vanilla_palettes_,
          &vanilla_sprite_canvas_,
          &vanilla_sheet_canvas_,
          vanilla_sheets_,
          &vanilla_gfx_buffer_loaded_,
          &vanilla_preview_needs_update_,
          &vanilla_graphics_binding_status_,
          &vanilla_palette_binding_status_,
          &vanilla_selected_sheet_tile_id_};
}

void SpriteEditor::RefreshSpritePreviewGraphics(bool use_asset_binding,
                                                bool force_active_buffer) {
  auto pipeline = Pipeline(use_asset_binding);
  auto& sync = *pipeline.sync;
  bool& needs_update = *pipeline.preview_needs_update;
  const bool owner_changed = !sync.valid || sync.owner != game_data();
  const auto palette_revision =
      gfx::PaletteManager::Get().ColorRevision(game_data());
  const bool palette_changed =
      owner_changed || sync.palette_revision != palette_revision ||
      sync.use_room_palette != preview_use_room_palette_ ||
      (preview_use_room_palette_ && sync.room != preview_room_);
  if (palette_changed) {
    room_palette_cache_.reset();
  }
  bool sheets_changed = owner_changed;
  const auto* sheets = pipeline.sheets;
  for (int slot = 0; slot < 8; ++slot) {
    const auto revision =
        game_data() ? game_data()->sheet_store.Revision(sheets[slot]) : 0;
    sheets_changed |=
        sync.sheets[slot] != sheets[slot] || sync.revisions[slot] != revision;
  }
  if (palette_changed || sheets_changed) {
    needs_update = true;
  }
  const bool buffer_missing = !(*pipeline.gfx_buffer_loaded);
  if (!needs_update && !force_active_buffer && !sheets_changed &&
      !palette_changed && !buffer_missing) {
    *pipeline.graphics_status = sync.graphics_status;
    *pipeline.palette_status = sync.palette_status;
    return;
  }
  if (sheets_changed || buffer_missing) {
    LoadSpriteGraphicsBuffer(use_asset_binding);
  } else {
    *pipeline.graphics_status = sync.graphics_status;
  }
  LoadSpritePalettes(use_asset_binding);
  sync.owner = game_data();
  sync.palette_revision = palette_revision;
  sync.use_room_palette = preview_use_room_palette_;
  sync.room = preview_room_;
  for (int slot = 0; slot < 8; ++slot) {
    sync.sheets[slot] = sheets[slot];
    sync.revisions[slot] =
        game_data() ? game_data()->sheet_store.Revision(sheets[slot]) : 0;
  }
  sync.graphics_status = *pipeline.graphics_status;
  sync.palette_status = *pipeline.palette_status;
  sync.valid = true;
}

void SpriteEditor::LoadSpriteGraphicsBuffer(bool use_asset_binding) {
  // Combine selected sheets (slots 0-7) into single 8BPP buffer.
  // Layout: 16 tiles per row, 8 rows per sheet, 8 sheets total = 64 tile rows.
  // Buffer size: 0x10000 bytes (65536).
  auto pipeline = Pipeline(use_asset_binding);
  pipeline.gfx_buffer->assign(0x10000, 0);
  *pipeline.graphics_status = absl::OkStatus();

  // Each sheet is 128x32 pixels (128 bytes per row, 32 rows) = 4096 bytes
  // We combine 8 sheets vertically: 128x256 pixels total
  const auto* binding = use_asset_binding ? current_sprite_binding() : nullptr;
  const auto* sheets = pipeline.sheets;
  const auto directory =
      project() && !project()->filepath.empty()
          ? std::filesystem::path(project()->filepath).parent_path()
          : std::filesystem::path{};
  for (int sheet_idx = 0; sheet_idx < 8; sheet_idx++) {
    const auto source = binding ? binding->graphics_sources[sheet_idx]
                                : project::SpriteGraphicsSource{};
    auto pixels = sprite_graphics_source::Resolve(source, sheets[sheet_idx],
                                                  game_data(), rom_, directory);
    if (!pixels.ok()) {
      if (pipeline.graphics_status->ok())
        *pipeline.graphics_status =
            absl::Status(pixels.status().code(),
                         absl::StrFormat("Graphics sheet/source in slot %d: %s",
                                         sheet_idx, pixels.status().message()));
      continue;
    }
    std::copy(pixels->begin(), pixels->end(),
              pipeline.gfx_buffer->begin() + sheet_idx * 4096);
  }

  // Update drawer with the eight-sheet 8BPP span (0x8000 bytes).
  pipeline.drawer->SetGraphicsBuffer(pipeline.gfx_buffer->data(), 8 * 4096);
  *pipeline.gfx_buffer_loaded = true;
}

void SpriteEditor::LoadSpritePalettes(bool use_asset_binding) {
  auto pipeline = Pipeline(use_asset_binding);

  if (!rom_ || !rom_->is_loaded() || !game_data()) {
    pipeline.palettes->clear();
    *pipeline.palette_status = absl::FailedPreconditionError(
        "Load ROM graphics and palettes before previewing sprites");
    return;
  }

  // Build combined sprite palette from global + aux groups
  pipeline.palettes->clear();

  // Add global sprite palettes (typically 2 palettes, 16 colors each)
  const auto& global = game_data()->palette_groups.global_sprites;
  const auto& aux1 = game_data()->palette_groups.sprites_aux1;
  const auto& aux2 = game_data()->palette_groups.sprites_aux2;
  const auto& aux3 = game_data()->palette_groups.sprites_aux3;
  *pipeline.palettes =
      internal::DefaultSpritePreviewPalettes(game_data()->palette_groups);

  *pipeline.palette_status = absl::OkStatus();
  if (global.empty() && aux1.empty() && aux2.empty() && aux3.empty() &&
      !preview_use_room_palette_) {
    *pipeline.palette_status = absl::FailedPreconditionError(
        "Sprite palette colors are unavailable in this ROM session");
  }
  if (const auto* binding =
          use_asset_binding ? current_sprite_binding() : nullptr) {
    auto palettes = sprite_authoring::BindPaletteRows(
        *binding, *pipeline.palettes, global, aux1, aux2, aux3);
    *pipeline.palette_status = palettes.status();
    if (palettes.ok())
      *pipeline.palettes = std::move(*palettes);
    else
      pipeline.palettes->clear();
  }
  if (preview_use_room_palette_ && game_data() != nullptr &&
      (!usage_rooms_ || usage_rooms_->contains(preview_room_))) {
    if (!room_palette_cache_.has_value() ||
        room_palette_cache_room_ != preview_room_) {
      const auto room = zelda3::LoadRoomHeaderFromRom(rom_, preview_room_);
      room_palette_cache_ = internal::SpritePalettesFromCgram(
          zelda3::BuildDungeonSpriteRenderPalette(room, game_data()));
      room_palette_cache_room_ = preview_room_;
      vanilla_preview_needs_update_ = true;
      preview_needs_update_ = true;
    }
    *pipeline.palettes = *room_palette_cache_;
    *pipeline.palette_status = absl::OkStatus();
  }
  pipeline.drawer->SetPalettes(pipeline.palettes);
}

void SpriteEditor::RenderVanillaSprite(const zelda3::SpriteOamLayout& layout,
                                       std::span<const uint8_t> art) {
  auto pipeline = Pipeline(false);
  // Ensure graphics buffer is loaded
  RefreshSpritePreviewGraphics(false);

  // Initialize vanilla preview bitmap if needed. The helper also queues a
  // CREATE texture command so canvas_rendering doesn't silently skip the
  // draw, and stamps the bitmap as kCompositeOutput.
  internal::EnsureSpritePreviewBitmapReady(vanilla_preview_bitmap_, 128, 128, 8,
                                           *pipeline.gfx_buffer);

  if (!pipeline.drawer->IsReady() || !vanilla_preview_needs_update_) {
    return;
  }

  // Clear and render
  pipeline.drawer->ClearBitmap(vanilla_preview_bitmap_);

  // Origin is center of bitmap
  int origin_x = 64;
  int origin_y = 64;

  if (pipeline.graphics_status->ok() && pipeline.palette_status->ok()) {
    // The sheet pickers keep showing the selected sheets, so the sprite's own
    // art goes over a copy.
    if (layout.NeedsArt()) {
      vanilla_preview_gfx_ = *pipeline.gfx_buffer;
      if (zelda3::ApplyPreviewArt(layout, art, vanilla_preview_gfx_)) {
        pipeline.drawer->SetGraphicsBuffer(vanilla_preview_gfx_.data(),
                                           8 * 4096);
      }
    }
    pipeline.drawer->DrawFrame(vanilla_preview_bitmap_,
                               sprite_authoring::CopyVanillaLayout(layout),
                               origin_x, origin_y);
    pipeline.drawer->SetGraphicsBuffer(pipeline.gfx_buffer->data(), 8 * 4096);
  }

  // Build combined 128-color palette (8 sub-palettes × 16 colors)
  // and apply to bitmap for proper color rendering
  if (pipeline.palettes->size() > 0) {
    gfx::SnesPalette combined_palette;
    for (size_t pal_idx = 0; pal_idx < 8 && pal_idx < pipeline.palettes->size();
         pal_idx++) {
      const auto& sub_pal = pipeline.palettes->palette(pal_idx);
      for (size_t col_idx = 0; col_idx < 16 && col_idx < sub_pal.size();
           col_idx++) {
        combined_palette.AddColor(sub_pal[col_idx]);
      }
      // Pad to 16 if sub-palette is smaller
      while (combined_palette.size() < (pal_idx + 1) * 16) {
        combined_palette.AddColor(gfx::SnesColor(0));
      }
    }
    vanilla_preview_bitmap_.SetPalette(combined_palette);
  }

  // Surface pixels and palette were just mutated above; queue an UPDATE so
  // the GPU texture reflects the new state on the next frame. Without this,
  // the texture stays frozen at first-CREATE state forever.
  internal::PublishSpritePreviewPixels(vanilla_preview_bitmap_);

  vanilla_preview_needs_update_ = false;
}

// ============================================================
// Canvas Rendering
// ============================================================

namespace {

void ApplyCombinedSpritePalette(const gfx::PaletteGroup& sprite_palettes,
                                gfx::Bitmap& bitmap) {
  if (sprite_palettes.size() == 0) {
    return;
  }
  gfx::SnesPalette combined_palette;
  for (size_t pal_idx = 0; pal_idx < 8 && pal_idx < sprite_palettes.size();
       pal_idx++) {
    const auto& sub_pal = sprite_palettes.palette(pal_idx);
    for (size_t col_idx = 0; col_idx < 16 && col_idx < sub_pal.size();
         col_idx++) {
      combined_palette.AddColor(sub_pal[col_idx]);
    }
    while (combined_palette.size() < (pal_idx + 1) * 16) {
      combined_palette.AddColor(gfx::SnesColor(0));
    }
  }
  bitmap.SetPalette(combined_palette);
}

}  // namespace

void SpriteEditor::RenderOnionSkinFrame(int frame_index) {
  if (!show_onion_skin_ || frame_index <= 0 ||
      current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >=
          static_cast<int>(custom_sprites_.size())) {
    return;
  }
  const int prev_frame_idx = frame_index - 1;
  const auto& sprite = custom_sprites_[current_custom_sprite_index_];
  if (prev_frame_idx < 0 ||
      prev_frame_idx >= static_cast<int>(sprite.editor.Frames.size())) {
    return;
  }

  internal::EnsureSpritePreviewBitmapReady(onion_skin_bitmap_, 256, 256, 8,
                                           sprite_gfx_buffer_);

  if (sprite_drawer_.IsReady() &&
      (onion_skin_frame_ != prev_frame_idx ||
       onion_skin_sprite_index_ != current_custom_sprite_index_ ||
       preview_needs_update_)) {
    sprite_drawer_.ClearBitmap(onion_skin_bitmap_);
    if (palette_binding_status_.ok() && graphics_binding_status_.ok()) {
      sprite_drawer_.DrawFrame(onion_skin_bitmap_,
                               sprite.editor.Frames[prev_frame_idx], 128, 128);
    }
    ApplyCombinedSpritePalette(sprite_palettes_, onion_skin_bitmap_);
    internal::PublishSpritePreviewPixels(onion_skin_bitmap_);
    onion_skin_frame_ = prev_frame_idx;
    onion_skin_sprite_index_ = current_custom_sprite_index_;
  }

  if (onion_skin_bitmap_.is_active()) {
    sprite_canvas_.DrawBitmap(onion_skin_bitmap_, 0, 0, 2.0f, 90);
  }
}

void SpriteEditor::RenderZSpriteFrame(int frame_index) {
  if (current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >= (int)custom_sprites_.size()) {
    return;
  }

  auto& sprite = custom_sprites_[current_custom_sprite_index_];
  if (frame_index < 0 || frame_index >= (int)sprite.editor.Frames.size()) {
    return;
  }

  auto& frame = sprite.editor.Frames[frame_index];

  // Ensure graphics buffer is loaded
  RefreshSpritePreviewGraphics(true);

  // The sprite_canvas_ displays a post-render composite (pixels come from
  // SpriteDrawer, not direct user paint). Declaring the role lets future
  // canvas surfaces (cursor hints, context-menu items) default appropriately.
  sprite_canvas_.GetConfig().role = gui::CanvasRole::kCompositeOutput;

  // Render onion-skin ghost of previous frame underneath active frame.
  RenderOnionSkinFrame(frame_index);

  // Initialize preview bitmap if needed. The helper also queues a CREATE
  // texture command so canvas_rendering doesn't silently skip the draw, and
  // stamps the bitmap as kCompositeOutput.
  internal::EnsureSpritePreviewBitmapReady(sprite_preview_bitmap_, 256, 256, 8,
                                           sprite_gfx_buffer_);

  // Only render if drawer is ready
  if (sprite_drawer_.IsReady() && preview_needs_update_) {
    // Clear and render to preview bitmap
    sprite_drawer_.ClearBitmap(sprite_preview_bitmap_);

    // Origin is center of canvas (128, 128 for 256x256 bitmap).
    if (palette_binding_status_.ok() && graphics_binding_status_.ok())
      sprite_drawer_.DrawFrame(sprite_preview_bitmap_, frame, 128, 128);

    // Build combined 128-color palette and apply to bitmap
    ApplyCombinedSpritePalette(sprite_palettes_, sprite_preview_bitmap_);

    // Surface pixels and palette were just mutated above; queue an UPDATE so
    // the GPU texture reflects the new frame on the next paint.
    internal::PublishSpritePreviewPixels(sprite_preview_bitmap_);

    // Mark as updated
    preview_needs_update_ = false;
  }

  // Draw the preview bitmap on canvas
  if (sprite_preview_bitmap_.is_active()) {
    sprite_canvas_.DrawBitmap(sprite_preview_bitmap_, 0, 0, 2.0f);
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  // Draw crisp OAM tile outlines (unselected first, selected on top).
  if (show_tile_grid_) {
    auto draw_tile_box = [&](size_t idx, const ImVec4& color,
                             bool double_line) {
      const auto& tile = frame.Tiles[idx];
      const int tile_size = tile.size ? 16 : 8;
      const int canvas_x = 128 + sprite_authoring::OffsetX(tile);
      const int canvas_y = 128 + sprite_authoring::OffsetY(tile);
      sprite_canvas_.DrawOutlineWithColor(canvas_x * 2, canvas_y * 2,
                                          tile_size * 2, tile_size * 2, color);
      if (double_line && tile_size * 2 > 4) {
        sprite_canvas_.DrawOutlineWithColor(canvas_x * 2 + 1, canvas_y * 2 + 1,
                                            tile_size * 2 - 2,
                                            tile_size * 2 - 2, color);
      }
    };
    const ImVec4 idle_color =
        gui::ConvertColorToImVec4(theme.warning.WithAlpha(0.40f));
    for (size_t i = 0; i < frame.Tiles.size(); i++) {
      if (static_cast<int>(i) == selected_tile_index_) {
        continue;
      }
      draw_tile_box(i, idle_color, false);
    }
    if (selected_tile_index_ >= 0 &&
        selected_tile_index_ < static_cast<int>(frame.Tiles.size())) {
      draw_tile_box(static_cast<size_t>(selected_tile_index_),
                    gui::ConvertColorToImVec4(theme.success.WithAlpha(0.95f)),
                    true);
    }
  }

  // Optional vanilla ALTTP hitbox overlay ($06:F72F) relative to origin.
  if (show_hitbox_overlay_) {
    const int hitbox_idx =
        std::clamp(ParseIntOrDefault(sprite.property_hitbox.Text, 0), 0, 31);
    const auto& hb = sprite_authoring::VanillaSpriteHitboxes()[hitbox_idx];
    const int hb_x = 128 + static_cast<int>(hb.offset_x);
    const int hb_y = 128 + static_cast<int>(hb.offset_y);
    const int hb_w = static_cast<int>(hb.width);
    const int hb_h = static_cast<int>(hb.height);
    sprite_canvas_.DrawRect(
        hb_x * 2, hb_y * 2, hb_w * 2, hb_h * 2,
        gui::ConvertColorToImVec4(theme.error.WithAlpha(0.20f)));
    sprite_canvas_.DrawOutlineWithColor(
        hb_x * 2, hb_y * 2, hb_w * 2, hb_h * 2,
        gui::ConvertColorToImVec4(theme.error.WithAlpha(0.90f)));
  }
}

void SpriteEditor::DrawCustomCanvasToolbar() {
  const bool has_sprite =
      current_custom_sprite_index_ >= 0 &&
      current_custom_sprite_index_ < static_cast<int>(custom_sprites_.size());
  zsprite::ZSprite* sprite =
      has_sprite ? &custom_sprites_[current_custom_sprite_index_] : nullptr;
  zsprite::Frame* frame =
      (sprite != nullptr && current_frame_ >= 0 &&
       current_frame_ < static_cast<int>(sprite->editor.Frames.size()))
          ? &sprite->editor.Frames[current_frame_]
          : nullptr;
  const bool has_selected_tile =
      frame != nullptr && selected_tile_index_ >= 0 &&
      selected_tile_index_ < static_cast<int>(frame->Tiles.size());

  // Row 1: Selected OAM tile quick actions.
  {
    gui::DisabledScope tile_guard(!has_selected_tile);
    const bool is_16 =
        has_selected_tile && frame->Tiles[selected_tile_index_].size;
    if (ImGui::Button(is_16 ? "16x16##CanvasTileSz" : "8x8##CanvasTileSz") &&
        has_selected_tile) {
      BeginUndoTransaction();
      frame->Tiles[selected_tile_index_].size = !is_16;
      MarkSpriteMutated();
      CommitUndoTransaction();
    }
    ShowHoverHint("Toggle selected OAM tile size (8x8 / 16x16)");
    ImGui::SameLine();
    if (ImGui::Button("Flip H##CanvasFlipH") && has_selected_tile) {
      BeginUndoTransaction();
      frame->Tiles[selected_tile_index_].mirror_x =
          !frame->Tiles[selected_tile_index_].mirror_x;
      MarkSpriteMutated();
      CommitUndoTransaction();
    }
    ImGui::SameLine();
    if (ImGui::Button("Flip V##CanvasFlipV") && has_selected_tile) {
      BeginUndoTransaction();
      frame->Tiles[selected_tile_index_].mirror_y =
          !frame->Tiles[selected_tile_index_].mirror_y;
      MarkSpriteMutated();
      CommitUndoTransaction();
    }
    ImGui::SameLine();
    {
      gui::DisabledScope dup_guard(!has_selected_tile ||
                                   frame->Tiles.size() >= 128);
      if (ImGui::Button(ICON_MD_CONTENT_COPY " Dup##CanvasDup") &&
          has_selected_tile && frame->Tiles.size() < 128) {
        BeginUndoTransaction();
        const auto copy = frame->Tiles[selected_tile_index_];
        frame->Tiles.push_back(copy);
        selected_tile_index_ = static_cast<int>(frame->Tiles.size()) - 1;
        MarkSpriteMutated();
        CommitUndoTransaction();
      }
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_DELETE " Del##CanvasDel") && has_selected_tile) {
      BeginUndoTransaction();
      frame->Tiles.erase(frame->Tiles.begin() + selected_tile_index_);
      selected_tile_index_ = -1;
      MarkSpriteMutated();
      CommitUndoTransaction();
    }
  }

  // Row 2: Canvas overlays & snap toggles.
  ImGui::Checkbox("Snap 8px", &snap_to_8px_grid_);
  ImGui::SameLine();
  ImGui::Checkbox("Grid", &show_tile_grid_);
  ImGui::SameLine();
  ImGui::Checkbox("Onion", &show_onion_skin_);
  ImGui::SameLine();
  ImGui::Checkbox("Hitbox", &show_hitbox_overlay_);

  // Row 3: Quick multi-tile footprint stamps into the active frame.
  {
    gui::DisabledScope frame_guard(frame == nullptr || animation_playing_);
    ImGui::TextDisabled("Stamp:");
    const uint16_t base_tile =
        selected_sheet_tile_id_ >= 0
            ? static_cast<uint16_t>(selected_sheet_tile_id_ & 0x1FF)
            : 0;
    auto stamp_btn = [&](const char* label,
                         sprite_authoring::FootprintPreset preset) {
      ImGui::SameLine();
      const bool fits =
          frame != nullptr &&
          frame->Tiles.size() + sprite_authoring::FootprintTileCount(preset) <=
              128;
      gui::DisabledScope fit_guard(!fits);
      if (ImGui::Button(label) && frame != nullptr && fits) {
        BeginUndoTransaction();
        const size_t first_added = frame->Tiles.size();
        const auto st =
            sprite_authoring::StampFootprint(*frame, preset, base_tile, 0);
        if (st.ok() && first_added < frame->Tiles.size()) {
          selected_tile_index_ = static_cast<int>(first_added);
          MarkSpriteMutated();
        } else if (!st.ok()) {
          status_ = st.status();
        }
        CommitUndoTransaction();
      }
    };
    stamp_btn("16x16##Stamp16x16", sprite_authoring::FootprintPreset::k16x16);
    stamp_btn("16x24##Stamp16x24",
              sprite_authoring::FootprintPreset::k16x24Npc);
    stamp_btn("16x32##Stamp16x32",
              sprite_authoring::FootprintPreset::k16x32Tall);
    stamp_btn("32x32##Stamp32x32",
              sprite_authoring::FootprintPreset::k32x32Boss);
  }
}

void SpriteEditor::HandleCanvasOamInteraction(const ImVec2& canvas_origin) {
  if (current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >=
          static_cast<int>(custom_sprites_.size()) ||
      animation_playing_) {
    dragging_oam_tile_ = false;
    drag_tile_index_ = -1;
    drag_moved_ = false;
    return;
  }

  auto& sprite = custom_sprites_[current_custom_sprite_index_];
  if (current_frame_ < 0 ||
      current_frame_ >= static_cast<int>(sprite.editor.Frames.size())) {
    dragging_oam_tile_ = false;
    drag_tile_index_ = -1;
    drag_moved_ = false;
    return;
  }

  auto& frame = sprite.editor.Frames[current_frame_];
  const ImGuiIO& io = ImGui::GetIO();

  if (sprite_canvas_.IsMouseHovering() &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    const int bx =
        static_cast<int>(std::floor((io.MousePos.x - canvas_origin.x) / 2.0f));
    const int by =
        static_cast<int>(std::floor((io.MousePos.y - canvas_origin.y) / 2.0f));
    const int hit = sprite_authoring::HitTestOamTile(frame, bx, by, 128, 128);
    selected_tile_index_ = hit;
    if (hit >= 0) {
      dragging_oam_tile_ = true;
      drag_tile_index_ = hit;
      drag_moved_ = false;
      drag_start_mouse_ = io.MousePos;
      drag_tile_start_x_ = frame.Tiles[hit].x;
      drag_tile_start_y_ = frame.Tiles[hit].y;
      drag_before_snapshot_ = CaptureCurrentSpriteSnapshot();
    } else {
      dragging_oam_tile_ = false;
      drag_tile_index_ = -1;
    }
  }

  if (!dragging_oam_tile_) {
    return;
  }

  if (drag_tile_index_ < 0 ||
      drag_tile_index_ >= static_cast<int>(frame.Tiles.size())) {
    dragging_oam_tile_ = false;
    drag_tile_index_ = -1;
    drag_moved_ = false;
    return;
  }

  auto& tile = frame.Tiles[drag_tile_index_];
  if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    const int delta_x = static_cast<int>(
        std::lround((io.MousePos.x - drag_start_mouse_.x) / 2.0f));
    const int delta_y = static_cast<int>(
        std::lround((io.MousePos.y - drag_start_mouse_.y) / 2.0f));
    if (drag_moved_ || std::abs(delta_x) >= 1 || std::abs(delta_y) >= 1) {
      const auto [nx, ny] = sprite_authoring::MoveOamTileWithSnap(
          drag_tile_start_x_, drag_tile_start_y_, delta_x, delta_y,
          snap_to_8px_grid_);
      if (nx != tile.x || ny != tile.y) {
        tile.x = nx;
        tile.y = ny;
        drag_moved_ = true;
        preview_needs_update_ = true;
        onion_skin_frame_ = -1;
        zsm_dirty_ = true;
        dirty_sprite_indices_.insert(current_custom_sprite_index_);
        behavior_candidate_.clear();
      }
    }
  } else {
    if (drag_moved_ &&
        (tile.x != drag_tile_start_x_ || tile.y != drag_tile_start_y_)) {
      auto after = CaptureCurrentSpriteSnapshot();
      auto restore_fn = [this](const SpriteSnapshot& snapshot) {
        RestoreFromSnapshot(snapshot);
      };
      undo_manager_.Push(std::make_unique<SpriteEditAction>(
          std::move(drag_before_snapshot_), std::move(after),
          std::move(restore_fn)));
    }
    dragging_oam_tile_ = false;
    drag_tile_index_ = -1;
    drag_moved_ = false;
  }
}

void SpriteEditor::HandleSelectedTileKeyboardNudge() {
  if (active_mode_ != SpriteMode::kCustom || animation_playing_ ||
      current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >=
          static_cast<int>(custom_sprites_.size())) {
    return;
  }
  const ImGuiIO& io = ImGui::GetIO();
  if (io.KeyCtrl || io.KeyAlt || io.KeySuper) {
    return;
  }
  auto& sprite = custom_sprites_[current_custom_sprite_index_];
  if (current_frame_ < 0 ||
      current_frame_ >= static_cast<int>(sprite.editor.Frames.size())) {
    return;
  }
  auto& frame = sprite.editor.Frames[current_frame_];
  if (selected_tile_index_ < 0 ||
      selected_tile_index_ >= static_cast<int>(frame.Tiles.size())) {
    return;
  }

  const int step = io.KeyShift ? 8 : 1;
  int dx = 0;
  int dy = 0;
  if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true)) {
    dx -= step;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, true)) {
    dx += step;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
    dy -= step;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
    dy += step;
  }
  if (dx == 0 && dy == 0) {
    return;
  }

  auto& tile = frame.Tiles[selected_tile_index_];
  const auto [nx, ny] =
      sprite_authoring::MoveOamTileWithSnap(tile.x, tile.y, dx, dy, false);
  if (nx == tile.x && ny == tile.y) {
    return;
  }
  BeginUndoTransaction();
  tile.x = nx;
  tile.y = ny;
  MarkSpriteMutated();
  CommitUndoTransaction();
}

void SpriteEditor::DrawZSpriteOnCanvas() {
  auto pipeline = Pipeline(true);
  DrawCustomCanvasToolbar();
  if (ImGui::BeginChild(gui::GetID("##ZSpriteCanvas"),
                        ImGui::GetContentRegionAvail(),
                        ImGuiChildFlags_Borders)) {
    pipeline.sprite_canvas->DrawBackground();
    pipeline.sprite_canvas->DrawContextMenu();

    // Render current frame if we have a sprite selected
    if (current_custom_sprite_index_ >= 0 &&
        current_custom_sprite_index_ < (int)custom_sprites_.size()) {
      RenderZSpriteFrame(current_frame_);
      const ImVec2 canvas_origin(pipeline.sprite_canvas->zero_point().x +
                                     pipeline.sprite_canvas->scrolling().x,
                                 pipeline.sprite_canvas->zero_point().y +
                                     pipeline.sprite_canvas->scrolling().y);
      HandleCanvasOamInteraction(canvas_origin);
      if (!pipeline.graphics_status->ok() || !pipeline.palette_status->ok()) {
        ImGui::SetCursorPos(ImVec2(10, 34));
        const auto& error = !pipeline.graphics_status->ok()
                                ? *pipeline.graphics_status
                                : *pipeline.palette_status;
        ImGui::TextWrapped("Preview unavailable: %s",
                           std::string(error.message()).c_str());
      }
    } else {
      ImGui::SetCursorPos(ImVec2(10, 10));
      ImGui::TextWrapped(
          "Open a ZSM or import a draw copy to preview its frames.");
    }

    pipeline.sprite_canvas->DrawGrid();
    pipeline.sprite_canvas->DrawOverlay();

    // Display current frame info & live bounding box readout
    if (current_custom_sprite_index_ >= 0 &&
        current_custom_sprite_index_ <
            static_cast<int>(custom_sprites_.size())) {
      auto& sprite = custom_sprites_[current_custom_sprite_index_];
      ImGui::SetCursorPos(ImVec2(10, 10));
      char label[256];
      if (sprite.editor.Frames.empty()) {
        std::snprintf(label, sizeof(label), "%s", tr("No frames"));
      } else if (current_frame_ >= 0 &&
                 current_frame_ <
                     static_cast<int>(sprite.editor.Frames.size())) {
        const auto& frame = sprite.editor.Frames[current_frame_];
        const auto bounds = sprite_authoring::ComputeFrameBounds(frame);
        if (selected_tile_index_ >= 0 &&
            selected_tile_index_ < static_cast<int>(frame.Tiles.size())) {
          const auto& sel = frame.Tiles[selected_tile_index_];
          std::snprintf(
              label, sizeof(label),
              "Frame: %d | Tiles: %zu | BBox: %dx%d px | Sel #%d (%d, %d)",
              current_frame_, frame.Tiles.size(), bounds.width(),
              bounds.height(), selected_tile_index_,
              sprite_authoring::OffsetX(sel), sprite_authoring::OffsetY(sel));
        } else {
          std::snprintf(label, sizeof(label),
                        "Frame: %d | Tiles: %zu | BBox: %dx%d px",
                        current_frame_, frame.Tiles.size(), bounds.width(),
                        bounds.height());
        }
      } else {
        std::snprintf(label, sizeof(label), tr("Frame: %d | Tiles: 0"),
                      current_frame_);
      }
      const ImVec2 position = ImGui::GetCursorScreenPos();
      const ImVec2 size = ImGui::CalcTextSize(label);
      // Preview colors come from the ROM; keep status legible on any palette.
      const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
      ImGui::GetWindowDrawList()->AddRectFilled(
          ImVec2(position.x - 3, position.y - 2),
          ImVec2(position.x + size.x + 3, position.y + size.y + 2),
          ImGui::GetColorU32(
              gui::ConvertColorToImVec4(theme.popup_bg.WithAlpha(0.95f))),
          3.0f);
      ImGui::TextColored(gui::ConvertColorToImVec4(theme.text_primary), "%s",
                         label);
    }
  }
  ImGui::EndChild();
}

// ============================================================
// Undo/Redo Helpers
// ============================================================

SpriteSnapshot SpriteEditor::CaptureCurrentSpriteSnapshot() const {
  SpriteSnapshot snapshot;
  snapshot.sprite_index = current_custom_sprite_index_;
  snapshot.current_frame = current_frame_;
  snapshot.current_animation_index = current_animation_index_;
  if (current_custom_sprite_index_ >= 0 &&
      current_custom_sprite_index_ < static_cast<int>(custom_sprites_.size())) {
    snapshot.sprite_data = custom_sprites_[current_custom_sprite_index_];
    snapshot.binding = custom_sprite_bindings_[current_custom_sprite_index_];
  }
  return snapshot;
}

void SpriteEditor::RestoreFromSnapshot(const SpriteSnapshot& snapshot) {
  if (snapshot.sprite_index < 0 ||
      snapshot.sprite_index >= static_cast<int>(custom_sprites_.size()) ||
      snapshot.sprite_index >=
          static_cast<int>(custom_sprite_bindings_.size())) {
    return;
  }
  current_custom_sprite_index_ = snapshot.sprite_index;
  custom_sprites_[snapshot.sprite_index] = snapshot.sprite_data;
  custom_sprite_bindings_[snapshot.sprite_index] = snapshot.binding;
  const auto& restored_sprite = custom_sprites_[snapshot.sprite_index];
  current_frame_ =
      restored_sprite.editor.Frames.empty()
          ? -1
          : std::clamp(
                snapshot.current_frame, 0,
                static_cast<int>(restored_sprite.editor.Frames.size()) - 1);
  current_animation_index_ =
      restored_sprite.animations.empty()
          ? -1
          : std::clamp(snapshot.current_animation_index, 0,
                       static_cast<int>(restored_sprite.animations.size()) - 1);
  selected_tile_index_ = -1;
  dragging_oam_tile_ = false;
  drag_tile_index_ = -1;
  drag_moved_ = false;
  ApplyCurrentSpriteBinding();
  preview_needs_update_ = true;
  onion_skin_frame_ = -1;
  zsm_dirty_ = true;
  dirty_sprite_indices_.insert(current_custom_sprite_index_);
}

void SpriteEditor::BeginUndoTransaction() {
  if (undo_snapshot_pending_) {
    return;  // Already in a transaction
  }
  undo_before_snapshot_ = CaptureCurrentSpriteSnapshot();
  undo_snapshot_pending_ = true;
}

void SpriteEditor::CommitUndoTransaction() {
  if (!undo_snapshot_pending_) {
    return;
  }

  if (!sprite_mutated_this_frame_) {
    // No mutation happened; discard the pending snapshot so we can
    // capture a fresh one next frame.
    undo_snapshot_pending_ = false;
    return;
  }

  undo_snapshot_pending_ = false;
  sprite_mutated_this_frame_ = false;

  auto after = CaptureCurrentSpriteSnapshot();
  auto restore_fn = [this](const SpriteSnapshot& snapshot) {
    RestoreFromSnapshot(snapshot);
  };
  undo_manager_.Push(std::make_unique<SpriteEditAction>(
      std::move(undo_before_snapshot_), std::move(after),
      std::move(restore_fn)));
}

void SpriteEditor::MarkSpriteMutated() {
  behavior_candidate_.clear();
  preview_needs_update_ = true;
  onion_skin_frame_ = -1;
  zsm_dirty_ = true;
  if (current_custom_sprite_index_ >= 0) {
    dirty_sprite_indices_.insert(current_custom_sprite_index_);
  }
  sprite_mutated_this_frame_ = true;
}

void SpriteEditor::EnsureCustomSpritePaths() {
  if (custom_sprite_paths_.size() < custom_sprites_.size()) {
    custom_sprite_paths_.resize(custom_sprites_.size());
  }
}

const std::string& SpriteEditor::GetCurrentZsmPath() const {
  static const std::string kEmptyPath;
  if (current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >=
          static_cast<int>(custom_sprite_paths_.size())) {
    return kEmptyPath;
  }
  return custom_sprite_paths_[current_custom_sprite_index_];
}

void SpriteEditor::SetCurrentZsmPath(const std::string& path) {
  EnsureCustomSpritePaths();
  if (current_custom_sprite_index_ < 0 ||
      current_custom_sprite_index_ >=
          static_cast<int>(custom_sprite_paths_.size())) {
    return;
  }
  custom_sprite_paths_[current_custom_sprite_index_] = path;
}

}  // namespace editor
}  // namespace yaze
