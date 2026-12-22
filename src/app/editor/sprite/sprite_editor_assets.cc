#include "app/editor/sprite/sprite_editor.h"

#include <cstring>
#include <filesystem>

#include "app/editor/editor_manager.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/sprite/sprite_authoring.h"
#include "app/editor/sprite/sprite_graphics_context.h"
#include "app/editor/sprite/sprite_graphics_source.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/core/style_guard.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "core/sprite_asset_json.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {
const project::SpriteAssetBinding* SpriteEditor::current_sprite_binding()
    const {
  return current_custom_sprite_index_ >= 0 &&
                 current_custom_sprite_index_ <
                     static_cast<int>(custom_sprite_bindings_.size())
             ? &custom_sprite_bindings_[current_custom_sprite_index_]
             : nullptr;
}

void SpriteEditor::ApplyCurrentSpriteBinding() {
  behavior_candidate_.clear();
  behavior_status_ = absl::OkStatus();
  if (const auto* binding = current_sprite_binding()) {
    std::copy(binding->sheets.begin(), binding->sheets.end(), current_sheets_);
    custom_sync_.valid = false;
    gfx_buffer_loaded_ = false;
    preview_needs_update_ = true;
    source_checked_ = false;
    asset_binding_status_ = absl::OkStatus();
    palette_binding_status_ = absl::OkStatus();
    graphics_binding_status_ = absl::OkStatus();
    graphics_source_edit_status_ = absl::OkStatus();
    graphics_source_document_ = -1;
  }
}

absl::Status SpriteEditor::CreateSpriteAssetFromVanilla(int sprite_id) {
  if (sprite_id < 0 || sprite_id > 255)
    return absl::OutOfRangeError("Sprite ID must be 0..255");
  CommitUndoTransaction();
  const auto* layout = zelda3::SpriteOamRegistry::ResolvePreviewLayout(
      sprite_id, project() ? project()->hack_manifest.hack_name() : "",
      zelda3::SpritePreviewScope::kAny);
  if (layout && layout->unavailable_reason)
    layout = nullptr;
  CreateNewZSprite();
  std::copy_n(vanilla_sheets_, 8, current_sheets_);
  std::copy_n(vanilla_sheets_, 8,
              custom_sprite_bindings_.back().sheets.begin());
  auto& copy = custom_sprites_.back();
  copy.sprName = std::string(zelda3::kSpriteDefaultNames[sprite_id]) +
                 (layout ? " (static pose copy)" : " (empty template)");
  copy.property_sprid.Text = std::to_string(sprite_id);
  if (layout)
    copy.editor.Frames[0] = sprite_authoring::CopyVanillaLayout(*layout);
  custom_sprite_bindings_.back().catalog_key =
      "vanilla." + std::to_string(sprite_id);
  ApplyCurrentSpriteBinding();
  if (dependencies_.window_manager) {
    auto visible = dependencies_.window_manager->GetVisibleWindowIds(
        dependencies_.session_id);
    visible.push_back("sprite.custom_editor");
    dependencies_.window_manager->SetVisibleWindows(dependencies_.session_id,
                                                    visible);
  }
  return absl::OkStatus();
}

absl::Status SpriteEditor::SetSpriteGraphicsSource(
    int slot, const project::SpriteGraphicsSource& source) {
  if (!current_sprite_binding())
    return absl::FailedPreconditionError("Select a sprite asset");
  if (slot < 0 || slot >= 8)
    return absl::OutOfRangeError("Sprite graphics slot must be 0..7");
  auto resolved_source = source;
  if (resolved_source.kind == "bin" && project()) {
    resolved_source.path = project()->GetAbsolutePath(resolved_source.path);
  }
  auto candidate = *current_sprite_binding();
  candidate.graphics_sources[slot] = resolved_source;
  if (candidate.zsm_path.empty())
    candidate.zsm_path = "unsaved.zsm";
  auto validated =
      project::SpriteAssetFromJson(project::SpriteAssetToJson(candidate));
  if (!validated.ok())
    return validated.status();
  const auto directory =
      project() && !project()->filepath.empty()
          ? std::filesystem::path(project()->filepath).parent_path()
          : std::filesystem::path{};
  auto pixels = sprite_graphics_source::Resolve(
      resolved_source, current_sheets_[slot], game_data(), rom_, directory);
  // Sheet bindings can be authored before a ROM is loaded.
  if (!pixels.ok() && source.kind != "sheet")
    return pixels.status();
  const bool owns_transaction = !undo_snapshot_pending_;
  if (owns_transaction) {
    BeginUndoTransaction();
  }
  custom_sprite_bindings_[current_custom_sprite_index_].graphics_sources[slot] =
      std::move(resolved_source);
  ApplyCurrentSpriteBinding();
  MarkSpriteMutated();
  if (owns_transaction) {
    CommitUndoTransaction();
  }
  return absl::OkStatus();
}

absl::Status SpriteEditor::OpenBoundBinInScratch(int slot) {
  const auto* binding = current_sprite_binding();
  if (!binding || slot < 0 || slot >= 8 ||
      binding->graphics_sources[slot].kind != "bin")
    return absl::FailedPreconditionError("Select a bound BIN graphics slot");
  auto* manager = static_cast<EditorManager*>(dependencies_.custom_data);
  if (!manager)
    return absl::FailedPreconditionError("Editor manager unavailable");
  auto path = std::filesystem::path(binding->graphics_sources[slot].path);
  if (path.is_relative()) {
    if (!project() || project()->filepath.empty())
      return absl::FailedPreconditionError(
          "Save the project to resolve this BIN path");
    path = std::filesystem::path(project()->filepath).parent_path() / path;
  }
  RefreshSpritePreviewGraphics(true, true);
  RETURN_IF_ERROR(graphics_binding_status_);
  RETURN_IF_ERROR(palette_binding_status_);
  int palette = 0;
  std::optional<zsprite::Frame> captured_frame;
  std::string captured_label;
  if (const auto* sprite = current_custom_sprite();
      sprite && current_frame_ >= 0 &&
      current_frame_ < static_cast<int>(sprite->editor.Frames.size())) {
    const auto& frame = sprite->editor.Frames[current_frame_];
    captured_frame = frame;
    captured_label = sprite->sprName + " / frame " +
                     std::to_string(current_frame_) + " / slot " +
                     std::to_string(slot);
    if (selected_tile_index_ >= 0 &&
        selected_tile_index_ < static_cast<int>(frame.Tiles.size()))
      palette = frame.Tiles[selected_tile_index_].palette;
    else
      for (const auto& tile : frame.Tiles)
        if (zelda3::SpriteSlotForTile(tile.id) == slot) {
          palette = tile.palette;
          break;
        }
  }
  if (palette >= static_cast<int>(sprite_palettes_.size()))
    return absl::FailedPreconditionError("Selected OAM palette unavailable");
  RETURN_IF_ERROR(manager->EnsureEditorAssetsLoaded(EditorType::kGraphics));
  auto* editors = manager->GetCurrentEditorSet();
  if (!editors || !editors->GetGraphicsEditor())
    return absl::FailedPreconditionError("Graphics editor unavailable");
  const auto& source = binding->graphics_sources[slot];
  RETURN_IF_ERROR(editors->GetGraphicsEditor()->ImportScratchBin(
      path.lexically_normal().string(), source.bpp, source.offset,
      sprite_palettes_.palette_ref(palette)));
  if (captured_frame) {
    editors->GetGraphicsEditor()->SetScratchPreview(
        std::move(captured_label),
        [frame = std::move(*captured_frame), buffer = sprite_gfx_buffer_,
         palettes = sprite_palettes_, slot,
         palette](const GraphicsScratchAsset& asset)
            -> absl::StatusOr<usage_preview::PreviewImage> {
          if (asset.pixels.size() != 4096 || buffer.size() < 8 * 4096)
            return absl::InvalidArgumentError(
                "Sprite scratch slot has invalid dimensions");
          auto updated = buffer;
          std::copy(asset.pixels.begin(), asset.pixels.end(),
                    updated.begin() + slot * 4096);
          auto colors = palettes;
          gfx::SnesPalette row;
          for (const auto color : asset.palette)
            row.AddColor(gfx::SnesColor(color));
          colors.palette_ref(palette) = std::move(row);
          return sprite_graphics_context::RenderFrameBuffer(frame, updated,
                                                            colors);
        });
  } else {
    editors->GetGraphicsEditor()->SetScratchPreview({}, {});
  }
  manager->SwitchToEditor(EditorType::kGraphics, true);
  return absl::OkStatus();
}

void SpriteEditor::DrawGraphicsSourceBindings() {
  const auto* binding = current_sprite_binding();
  if (!binding || !ImGui::CollapsingHeader("Graphics sources"))
    return;
  ImGui::TextWrapped(
      "Each slot holds 64 tiles (128 x 32 pixels). BIN and raw ROM ranges "
      "are preview sources. Edit a BIN through Graphics > Scratch, export it, "
      "then reload here. Raw ROM offsets are headerless PC byte offsets.");
  ImGui::SliderInt("Graphics slot", &graphics_source_slot_, 0, 7);
  if (graphics_source_document_ != current_custom_sprite_index_ ||
      graphics_source_loaded_slot_ != graphics_source_slot_) {
    const auto& source = binding->graphics_sources[graphics_source_slot_];
    graphics_source_kind_ = source.kind == "bin"       ? 1
                            : source.kind == "raw_rom" ? 2
                                                       : 0;
    graphics_source_bpp_ = source.bpp;
    graphics_source_offset_ = source.offset;
    std::strncpy(graphics_source_path_, source.path.c_str(),
                 sizeof(graphics_source_path_) - 1);
    graphics_source_path_[sizeof(graphics_source_path_) - 1] = '\0';
    graphics_source_document_ = current_custom_sprite_index_;
    graphics_source_loaded_slot_ = graphics_source_slot_;
  }
  constexpr const char* kinds[] = {"ROM sheet", "BIN file", "Raw ROM range"};
  ImGui::Combo("Source", &graphics_source_kind_, kinds, 3);
  if (graphics_source_kind_ != 0) {
    ImGui::SliderInt("Bits per pixel", &graphics_source_bpp_, 2, 4);
    ImGui::InputScalar("Byte offset (hex)", ImGuiDataType_U32,
                       &graphics_source_offset_, nullptr, nullptr, "%08X",
                       ImGuiInputTextFlags_CharsHexadecimal);
    if (graphics_source_kind_ == 1)
      ImGui::InputText("BIN path", graphics_source_path_,
                       sizeof(graphics_source_path_));
  }
  if (ImGui::Button("Apply graphics source")) {
    project::SpriteGraphicsSource source;
    if (graphics_source_kind_ != 0) {
      source.kind = graphics_source_kind_ == 1 ? "bin" : "raw_rom";
      source.path = graphics_source_kind_ == 1 ? graphics_source_path_ : "";
      source.offset = graphics_source_offset_;
      source.bpp = graphics_source_bpp_;
    }
    graphics_source_edit_status_ =
        SetSpriteGraphicsSource(graphics_source_slot_, source);
  }
  ImGui::SameLine();
  if (ImGui::Button("Reload graphics sources")) {
    gfx_buffer_loaded_ = false;
    custom_sync_.valid = false;
    preview_needs_update_ = true;
  }
  if (binding->graphics_sources[graphics_source_slot_].kind == "bin" &&
      ImGui::Button("Edit bound BIN in Graphics Scratch"))
    graphics_source_edit_status_ = OpenBoundBinInScratch(graphics_source_slot_);
  if (!graphics_source_edit_status_.ok())
    ImGui::TextWrapped("%s", graphics_source_edit_status_.ToString().c_str());
  for (int slot = 0; slot < 8; ++slot) {
    const auto& source = binding->graphics_sources[slot];
    if (source.kind != "sheet")
      ImGui::TextWrapped("Slot %d: %s, %dbpp, offset $%08X %s", slot,
                         source.kind.c_str(), source.bpp, source.offset,
                         source.path.c_str());
  }
}

absl::Status SpriteEditor::SetSpriteGraphics(
    const std::array<uint8_t, 8>& sheets,
    const std::array<project::SpritePaletteBinding, 8>& rows) {
  if (!current_sprite_binding())
    return absl::FailedPreconditionError("Select a sprite asset");
  auto updated = *current_sprite_binding();
  updated.sheets = sheets;
  updated.palette_rows = rows;
  auto validation = updated;
  if (validation.zsm_path.empty())
    validation.zsm_path = "unsaved.zsm";
  auto parsed =
      project::SpriteAssetFromJson(project::SpriteAssetToJson(validation));
  if (!parsed.ok())
    return parsed.status();
  const bool owns_transaction = !undo_snapshot_pending_;
  if (owns_transaction) {
    BeginUndoTransaction();
  }
  custom_sprite_bindings_[current_custom_sprite_index_] = std::move(updated);
  ApplyCurrentSpriteBinding();
  MarkSpriteMutated();
  if (owns_transaction) {
    CommitUndoTransaction();
  }
  return absl::OkStatus();
}

absl::Status SpriteEditor::OpenOrReloadSpriteAsset(const std::string& path,
                                                   bool force_reload) {
  if (path.empty())
    return absl::InvalidArgumentError("Sprite asset path is empty");
  CommitUndoTransaction();
  const auto absolute =
      std::filesystem::absolute(path).lexically_normal().string();
  auto found = std::find(custom_sprite_paths_.begin(),
                         custom_sprite_paths_.end(), absolute);
  if (found != custom_sprite_paths_.end()) {
    const int index =
        static_cast<int>(std::distance(custom_sprite_paths_.begin(), found));
    if (force_reload && !dirty_sprite_indices_.count(index) && index >= 0 &&
        index < static_cast<int>(custom_sprites_.size())) {
      zsprite::ZSprite reloaded;
      status_ = reloaded.Load(absolute);
      if (!status_.ok()) {
        return status_;
      }
      custom_sprites_[index] = std::move(reloaded);
      if (project() &&
          index < static_cast<int>(custom_sprite_bindings_.size())) {
        for (const auto& saved : project()->sprite_assets) {
          if (project()->GetAbsolutePath(saved.zsm_path) == absolute) {
            custom_sprite_bindings_[index] = saved;
            break;
          }
        }
      }
    }
    current_custom_sprite_index_ = index;
    active_mode_ = SpriteMode::kCustom;
    current_frame_ =
        custom_sprites_[current_custom_sprite_index_].editor.Frames.empty() ? -1
                                                                            : 0;
    current_animation_index_ =
        custom_sprites_[current_custom_sprite_index_].animations.empty() ? -1
                                                                         : 0;
    selected_tile_index_ = -1;
    selected_routine_index_ = -1;
    animation_playing_ = false;
    frame_timer_ = 0.0f;
    preview_needs_update_ = true;
    ApplyCurrentSpriteBinding();
    (void)CheckCurrentSpriteSource();
    return absl::OkStatus();
  }
  LoadZsmFile(absolute);
  return status_;
}

absl::Status SpriteEditor::OpenSpriteAsset(const std::string& path) {
  return OpenOrReloadSpriteAsset(path, /*force_reload=*/false);
}

absl::Status SpriteEditor::ReloadCleanOpenSpriteAssets() {
  absl::Status result;
  const int count = static_cast<int>(
      std::min(custom_sprites_.size(), custom_sprite_paths_.size()));
  for (int i = 0; i < count; ++i) {
    if (custom_sprite_paths_[i].empty() || dirty_sprite_indices_.count(i)) {
      continue;
    }
    zsprite::ZSprite reloaded;
    auto load_status = reloaded.Load(custom_sprite_paths_[i]);
    if (!load_status.ok()) {
      if (result.ok()) {
        result = load_status;
      }
      continue;
    }
    custom_sprites_[i] = std::move(reloaded);
    if (i == current_custom_sprite_index_) {
      current_frame_ =
          custom_sprites_[i].editor.Frames.empty()
              ? -1
              : std::clamp(
                    current_frame_, 0,
                    static_cast<int>(custom_sprites_[i].editor.Frames.size()) -
                        1);
      current_animation_index_ =
          custom_sprites_[i].animations.empty()
              ? -1
              : std::clamp(
                    current_animation_index_, 0,
                    static_cast<int>(custom_sprites_[i].animations.size()) - 1);
      selected_tile_index_ = -1;
      selected_routine_index_ = -1;
      ApplyCurrentSpriteBinding();
      (void)CheckCurrentSpriteSource();
    }
  }
  return result;
}

absl::Status SpriteEditor::SaveSpriteAsset(const std::string& path) {
  if (!current_custom_sprite())
    return absl::FailedPreconditionError("Select a sprite asset");
  const auto absolute =
      std::filesystem::absolute(path).lexically_normal().string();
  SaveZsmFile(absolute);
  return status_;
}

absl::Status SpriteEditor::ReloadProjectSpriteAssets() {
  absl::Status result = ReloadCleanOpenSpriteAssets();
  if (project()) {
    for (const auto& asset : project()->sprite_assets) {
      auto loaded = OpenOrReloadSpriteAsset(
          project()->GetAbsolutePath(asset.zsm_path), /*force_reload=*/true);
      if (!loaded.ok() && result.ok())
        result = loaded;
    }
  }
  // An unavailable asset is a panel-local error, not a ROM/editor load failure.
  status_ = absl::OkStatus();
  return result;
}

absl::Status SpriteEditor::CheckCurrentSpriteSource() {
  source_checked_ = true;
  const auto* asset = current_sprite_binding();
  if (!asset || asset->source_path.empty()) {
    source_check_status_ = absl::NotFoundError("Asset has no imported source");
    return source_check_status_;
  }
  const auto root =
      project() ? project()->GetAbsolutePath(project()->sprite_source_root)
                : "";
  auto source = zelda3::ReadSpriteSource(
      root,
      {"draw", asset->source_path, asset->source_label, asset->draw_adapter});
  if (!source.ok())
    source_check_status_ = source.status();
  else if (core::ComputeSourceArtifactSha256(source->content) !=
           asset->source_sha256)
    source_check_status_ = absl::FailedPreconditionError(
        "Draw source changed since import. Edited asset preserved; review "
        "before export.");
  else
    source_check_status_ = absl::OkStatus();
  return source_check_status_;
}

absl::StatusOr<std::string> SpriteEditor::ExportCurrentSpriteDraw() {
  if (!current_custom_sprite() || !current_sprite_binding())
    return absl::FailedPreconditionError("Select a sprite asset");
  RETURN_IF_ERROR(sprite_authoring::ValidateDrawAdapter(
      *current_custom_sprite(), current_sprite_binding()->draw_adapter));
  if (!current_sprite_binding()->source_path.empty())
    RETURN_IF_ERROR(CheckCurrentSpriteSource());
  return sprite_authoring::ExportDrawTables(*current_custom_sprite());
}

absl::StatusOr<std::string> SpriteEditor::ExportCurrentSpriteZsmAsm() {
  if (!current_custom_sprite() || !current_sprite_binding()) {
    return absl::FailedPreconditionError("Select a sprite asset");
  }
  RETURN_IF_ERROR(sprite_authoring::ValidateDrawAdapter(
      *current_custom_sprite(), current_sprite_binding()->draw_adapter));
  if (!current_sprite_binding()->source_path.empty()) {
    RETURN_IF_ERROR(CheckCurrentSpriteSource());
  }
  return sprite_authoring::ExportZSpriteMakerAsm(*current_custom_sprite());
}

void SpriteEditor::RefreshProjectZsmFiles(bool force) {
  const auto* proj = project();
  const std::string key = proj ? (proj->filepath + "|" + proj->code_folder +
                                  "|" + proj->sprite_source_root)
                               : std::string();
  if (!force && project_zsm_scanned_ && key == project_zsm_scan_key_) {
    return;
  }
  project_zsm_scan_key_ = key;
  project_zsm_scanned_ = true;
  project_zsm_files_.clear();
  if (!proj) {
    return;
  }

  std::vector<std::filesystem::path> roots;
  if (!proj->sprite_source_root.empty()) {
    roots.push_back(proj->GetAbsolutePath(proj->sprite_source_root));
  }
  if (!proj->code_folder.empty()) {
    const std::filesystem::path code_root =
        proj->GetAbsolutePath(proj->code_folder);
    roots.push_back(code_root / "Sprites" / "Project Files");
    roots.push_back(code_root / "Sprites");
  }

  std::vector<std::string> collected;
  for (const auto& root : roots) {
    auto found = sprite_authoring::ScanDirectoryForZsmFiles(root, 500, 4);
    collected.insert(collected.end(), found.begin(), found.end());
  }
  std::sort(collected.begin(), collected.end());
  collected.erase(std::unique(collected.begin(), collected.end()),
                  collected.end());
  if (collected.size() > 500) {
    collected.resize(500);
  }
  project_zsm_files_ = std::move(collected);
}

void SpriteEditor::DrawProjectZsmBrowser() {
  RefreshProjectZsmFiles(false);
  if (!ImGui::CollapsingHeader("Project ZSM Files")) {
    return;
  }
  const float em = ImGui::GetFontSize();
  ImGui::SetNextItemWidth(
      std::min(ImGui::GetContentRegionAvail().x, em * 12.0f));
  project_zsm_filter_.Draw("##ProjectZsmSearch");
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_REFRESH " Rescan")) {
    RefreshProjectZsmFiles(true);
  }

  if (project_zsm_files_.empty()) {
    ImGui::TextDisabled("No .zsm files found in project sprite folders.");
    return;
  }

  const auto* proj = project();
  const std::filesystem::path base_dir =
      proj && !proj->code_folder.empty()
          ? std::filesystem::path(proj->GetAbsolutePath(proj->code_folder))
          : std::filesystem::path();
  const std::string& active_path = GetCurrentZsmPath();

  const float box_h = std::clamp(ImGui::GetContentRegionAvail().y * 0.35f,
                                 em * 5.0f, em * 10.0f);
  if (ImGui::BeginChild("##ProjectZsmList", ImVec2(0, box_h),
                        ImGuiChildFlags_Borders)) {
    for (size_t i = 0; i < project_zsm_files_.size(); ++i) {
      const std::string& full_path = project_zsm_files_[i];
      std::string label = full_path;
      if (!base_dir.empty()) {
        std::error_code ec;
        auto rel =
            std::filesystem::path(full_path).lexically_relative(base_dir);
        if (!rel.empty() && rel.string().find("..") != 0) {
          label = rel.string();
        }
      }
      if (!project_zsm_filter_.PassFilter(label.c_str())) {
        continue;
      }
      gui::IdScope zsm_scope(static_cast<int>(i));
      const bool selected = (!active_path.empty() && active_path == full_path);
      if (ImGui::Selectable(label.c_str(), selected)) {
        status_ = OpenSpriteAsset(full_path);
      }
    }
  }
  ImGui::EndChild();
}

void SpriteEditor::DrawSpriteAssetBindings() {
  DrawGraphicsSourceBindings();
  if (!asset_binding_status_.ok())
    ImGui::TextWrapped("%s", asset_binding_status_.ToString().c_str());
  if (!palette_binding_status_.ok())
    ImGui::TextWrapped("%s", palette_binding_status_.ToString().c_str());
  if (!graphics_binding_status_.ok())
    ImGui::TextWrapped("%s", graphics_binding_status_.ToString().c_str());
  const auto* current = current_sprite_binding();
  if (!current || !ImGui::CollapsingHeader("Asset bindings"))
    return;
  ImGui::TextWrapped(
      "Save the ZSM, then save the project to retain these bindings.");
  if (!current->catalog_key.empty())
    ImGui::TextWrapped("Catalog: %s", current->catalog_key.c_str());
  DrawCustomGfxAssetJumpList(FindMatchingCustomGfxAssetsForKeyOrName(
      current->catalog_key, current->source_label));
  if (!current->source_path.empty()) {
    ImGui::TextWrapped("Source: %s : %s", current->source_path.c_str(),
                       current->source_label.c_str());
    ImGui::TextWrapped("Adapter: %s", current->draw_adapter.c_str());
    if (ImGui::Button("Check source hash"))
      (void)CheckCurrentSpriteSource();
    if (source_checked_)
      ImGui::TextWrapped("%s", source_check_status_.ok()
                                   ? "Source matched at last check"
                                   : source_check_status_.ToString().c_str());
  }
  constexpr const char* groups[] = {"auto", "global_sprites", "sprites_aux1",
                                    "sprites_aux2", "sprites_aux3"};
  auto rows = current->palette_rows;
  bool changed = false;
  for (int i = 0; i < 8; ++i) {
    gui::IdScope row_scope(i);
    ImGui::Text("OAM palette %d", i);
    int group = 0;
    for (int j = 0; j < 5; ++j)
      if (rows[i].group == groups[j])
        group = j;
    if (ImGui::Combo("Group", &group, groups, 5)) {
      rows[i].group = groups[group];
      changed = true;
    }
    if (rows[i].group != "auto" &&
        ImGui::InputInt("Palette index", &rows[i].index)) {
      rows[i].index = std::clamp(rows[i].index, 0, 255);
      changed = true;
    }
  }
  if (changed) {
    asset_binding_status_ = SetSpriteGraphics(current->sheets, rows);
  }
}
}  // namespace yaze::editor
