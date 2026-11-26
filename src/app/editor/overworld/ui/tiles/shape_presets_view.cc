#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/maps/overworld_map_metadata.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/painting/tile_brush.h"
#include "app/editor/overworld/shape_presets.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/registry/undo_action.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/render/tilemap.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"
#include "util/macro.h"
#include "util/platform_paths.h"

namespace yaze::editor {
namespace {

constexpr const char* kSavePresetPopupId = "Save Shape Preset##OverworldModal";
constexpr const char* kQuickPresetTags[] = {"tree", "palm",  "rock", "cliff",
                                            "reef", "water", "fence"};

absl::StatusOr<std::filesystem::path> GetGlobalShapePresetsPath() {
  ASSIGN_OR_RETURN(auto config_dir, util::PlatformPaths::GetConfigDirectory());
  return config_dir / "overworld_shape_presets.json";
}

uint64_t ComputePresetBitmapRevision(const ShapePreset& preset,
                                     gfx::Tilemap& atlas, bool loaded) {
  uint64_t hash = 1469598103934665603ULL;
  const auto add = [&hash](uint64_t value) {
    hash = (hash ^ value) * 1099511628211ULL;
  };
  add(loaded ? 1ULL : 0ULL);
  add(static_cast<uint64_t>(preset.width));
  add(static_cast<uint64_t>(preset.height));
  add(static_cast<uint64_t>(atlas.atlas.width()));
  add(static_cast<uint64_t>(atlas.atlas.height()));
  for (const auto& color : atlas.atlas.palette()) {
    add(color.snes());
  }
  std::set<int> opaque_ids;
  for (int id : preset.tiles) {
    add(static_cast<uint64_t>(static_cast<int64_t>(id) + 1));
    if (!TileBrush::IsTransparent(id)) {
      opaque_ids.insert(id);
    }
  }
  if (loaded) {
    for (int id : opaque_ids) {
      add(static_cast<uint64_t>(id));
      for (uint8_t pixel : gfx::GetTilemapData(atlas, id)) {
        add(pixel);
      }
    }
  }
  return hash;
}

void DrawTransparentCellOverlay(ImDrawList* draw_list, ImVec2 min_pt,
                                ImVec2 max_pt) {
  if (!draw_list)
    return;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 fill_col = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.surface.WithAlpha(175.0f / 255.0f)));
  const ImU32 cross_col = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.text_secondary.WithAlpha(120.0f / 255.0f)));
  draw_list->AddRectFilled(min_pt, max_pt, fill_col);
  draw_list->AddLine(min_pt, max_pt, cross_col, 1.0f);
  draw_list->AddLine(ImVec2(max_pt.x, min_pt.y), ImVec2(min_pt.x, max_pt.y),
                     cross_col, 1.0f);
}

void DrawPresetThumbnailWithTransparency(ImDrawList* draw_list,
                                         const ShapePreset& preset,
                                         const gfx::Bitmap* bitmap,
                                         ImVec2 top_left, ImVec2 draw_size) {
  if (!draw_list || preset.width <= 0 || preset.height <= 0)
    return;
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec2 bottom_right(top_left.x + draw_size.x, top_left.y + draw_size.y);
  draw_list->AddRectFilled(top_left, bottom_right,
                           ImGui::GetColorU32(static_cast<ImVec4>(
                               theme.background.WithAlpha(220.0f / 255.0f))),
                           2.0f);
  if (bitmap && bitmap->is_active() && bitmap->texture()) {
    draw_list->AddImage((ImTextureID)(intptr_t)bitmap->texture(), top_left,
                        bottom_right);
  }
  const float cell_w = draw_size.x / static_cast<float>(preset.width);
  const float cell_h = draw_size.y / static_cast<float>(preset.height);
  for (int y = 0; y < preset.height; ++y) {
    for (int x = 0; x < preset.width; ++x) {
      if (!TileBrush::IsTransparent(preset.at(x, y)))
        continue;
      const ImVec2 c0(top_left.x + x * cell_w, top_left.y + y * cell_h);
      const ImVec2 c1(c0.x + cell_w, c0.y + cell_h);
      DrawTransparentCellOverlay(draw_list, c0, c1);
    }
  }
  draw_list->AddRect(top_left, bottom_right,
                     ImGui::GetColorU32(static_cast<ImVec4>(
                         theme.border.WithAlpha(55.0f / 255.0f))),
                     2.0f);
}

class ShapePresetUndoAction final : public UndoAction {
 public:
  using Apply = std::function<absl::Status(const ShapePresetLibraryState&)>;

  ShapePresetUndoAction(ShapePresetLibraryState before,
                        ShapePresetLibraryState after, Apply apply,
                        std::string description)
      : before_(std::move(before)),
        after_(std::move(after)),
        apply_(std::move(apply)),
        description_(std::move(description)) {}

  absl::Status Undo() override { return apply_(before_); }
  absl::Status Redo() override { return apply_(after_); }
  std::string Description() const override { return description_; }
  size_t MemoryUsage() const override {
    return sizeof(*this) +
           (before_.project_presets.size() + before_.global_presets.size() +
            after_.project_presets.size() + after_.global_presets.size()) *
               sizeof(ShapePreset);
  }

 private:
  ShapePresetLibraryState before_;
  ShapePresetLibraryState after_;
  Apply apply_;
  std::string description_;
};

std::string ScopeBadge(ShapePresetScope scope) {
  return scope == ShapePresetScope::kProject ? "Project" : "Global";
}

}  // namespace

void OverworldEditor::RetireShapePresetThumbnails() {
  for (auto& [key, entry] : shape_preset_thumbnails_) {
    if (entry.bitmap) {
      gfx::Arena::Get().RetireBitmap(*entry.bitmap);
    }
  }
  shape_preset_thumbnails_.clear();
  if (shape_preset_draft_bitmap_) {
    gfx::Arena::Get().RetireBitmap(*shape_preset_draft_bitmap_);
    shape_preset_draft_bitmap_.reset();
  }
  shape_preset_draft_revision_ = 0;
}

absl::Status OverworldEditor::RebuildShapePresetBitmap(
    const ShapePreset& preset, gfx::Bitmap& bitmap, uint64_t& revision) {
  if (preset.width <= 0 || preset.height <= 0 ||
      preset.tiles.size() !=
          static_cast<size_t>(preset.width) * preset.height) {
    return absl::InvalidArgumentError("Shape preset dimensions are invalid");
  }
  const uint64_t target_rev = ComputePresetBitmapRevision(
      preset, tile16_blockset_, map_blockset_loaded_);
  if (bitmap.is_active() && revision == target_rev) {
    return absl::OkStatus();
  }

  const int width_px = preset.width * 16;
  const int height_px = preset.height * 16;
  std::vector<uint8_t> pixels(static_cast<size_t>(width_px) * height_px, 0);
  if (map_blockset_loaded_) {
    for (int ty = 0; ty < preset.height; ++ty) {
      for (int tx = 0; tx < preset.width; ++tx) {
        const int tile_id = preset.at(tx, ty);
        if (TileBrush::IsTransparent(tile_id))
          continue;
        const auto tile = gfx::GetTilemapData(tile16_blockset_, tile_id);
        if (tile.size() != 16 * 16)
          continue;
        for (int py = 0; py < 16; ++py) {
          for (int px = 0; px < 16; ++px) {
            pixels[(ty * 16 + py) * width_px + tx * 16 + px] =
                tile[py * 16 + px];
          }
        }
      }
    }
  }

  const bool size_changed = !bitmap.is_active() || bitmap.width() != width_px ||
                            bitmap.height() != height_px || bitmap.depth() != 8;
  if (size_changed && bitmap.is_active()) {
    gfx::Arena::Get().RetireBitmap(bitmap);
  }
  bitmap.Create(width_px, height_px, 8, pixels);
  bitmap.SetPalette(tile16_blockset_.atlas.palette());
  if (all_gfx_loaded_) {
    gfx::Arena::Get().QueueTextureCommand(
        bitmap.texture() ? gfx::Arena::TextureCommandType::UPDATE
                         : gfx::Arena::TextureCommandType::CREATE,
        &bitmap);
  }
  revision = target_rev;
  return absl::OkStatus();
}

gfx::Bitmap* OverworldEditor::EnsureShapePresetThumbnail(
    const ShapePreset& preset, const std::string& cache_key) {
  auto& entry = shape_preset_thumbnails_[cache_key];
  if (!entry.bitmap) {
    entry.bitmap = std::make_unique<gfx::Bitmap>();
  }
  if (!RebuildShapePresetBitmap(preset, *entry.bitmap, entry.revision).ok()) {
    return nullptr;
  }
  return entry.bitmap.get();
}

absl::Status OverworldEditor::LoadShapePresets() {
  std::filesystem::path project_path;
  if (auto* project = TerrainProject()) {
    const std::string resolved = project->OverworldShapePresetsPath();
    if (!resolved.empty()) {
      project_path = std::filesystem::path(resolved);
    }
  }
  shape_presets_project_path_ = project_path;

  absl::Status combined = absl::OkStatus();
  if (!project_path.empty()) {
    const auto status =
        shape_presets_.LoadScope(ShapePresetScope::kProject, project_path);
    if (!status.ok()) {
      combined = status;
    }
  } else {
    shape_presets_.ClearScope(ShapePresetScope::kProject);
  }

  const auto global_path = GetGlobalShapePresetsPath();
  if (global_path.ok()) {
    const auto status =
        shape_presets_.LoadScope(ShapePresetScope::kGlobal, *global_path);
    if (!status.ok() && combined.ok()) {
      combined = status;
    }
  } else if (combined.ok()) {
    combined = global_path.status();
  }

  RetireShapePresetThumbnails();
  shape_presets_initialized_ = true;
  return combined;
}

absl::Status OverworldEditor::FlushShapePresetsIfDirty() {
  return shape_presets_.FlushDirty();
}

absl::Status OverworldEditor::SaveShapePresetAssets() {
  return FlushShapePresetsIfDirty();
}

absl::Status OverworldEditor::RestoreShapePresetState(
    const ShapePresetLibraryState& state) {
  shape_presets_.Restore(state);
  RetireShapePresetThumbnails();
  (void)FlushShapePresetsIfDirty();
  return absl::OkStatus();
}

absl::Status OverworldEditor::ApplyShapePresetMutation(
    const std::string& description, const std::function<absl::Status()>& fn) {
  const ShapePresetLibraryState before = shape_presets_.state();
  const absl::Status status = fn();
  if (!status.ok()) {
    return status;
  }
  const ShapePresetLibraryState after = shape_presets_.state();
  if (!(before == after)) {
    undo_manager_.Push(std::make_unique<ShapePresetUndoAction>(
        before, after,
        [this](const ShapePresetLibraryState& state) {
          return RestoreShapePresetState(state);
        },
        description));
    RetireShapePresetThumbnails();
    RETURN_IF_ERROR(FlushShapePresetsIfDirty());
  }
  return absl::OkStatus();
}

absl::Status OverworldEditor::ActivateShapePreset(ShapePresetScope scope,
                                                  absl::string_view id) {
  const ShapePreset* preset = shape_presets_.Find(scope, id);
  if (!preset) {
    return absl::NotFoundError("Shape preset not found");
  }
  const TileBrush brush = preset->AsBrush();
  if (!brush.valid()) {
    return absl::InvalidArgumentError("Shape preset has no opaque tiles");
  }
  if (overworld_.is_loaded() && !overworld_.tiles16().empty() &&
      std::any_of(brush.tile_ids.begin(), brush.tile_ids.end(), [this](int t) {
        return !TileBrush::IsTransparent(t) &&
               t >= static_cast<int>(overworld_.tiles16().size());
      })) {
    return absl::FailedPreconditionError(
        "Shape preset references Tile16 IDs absent from this ROM");
  }
  scratch_select_active_ = false;
  SetSelectionBrush(brush);
  active_shape_preset_ = std::make_pair(scope, preset->id);
  if (current_mode == EditingMode::MOUSE) {
    current_mode = EditingMode::DRAW_TILE;
    ow_map_canvas_.SetUsageMode(gui::CanvasUsage::kTilePainting);
  }
  return absl::OkStatus();
}

void OverworldEditor::OpenShapePresetsWindow() {
  if (!dependencies_.window_manager)
    return;
  const size_t session_id = dependencies_.window_manager->GetActiveSessionId();
  dependencies_.window_manager->OpenWindow(session_id,
                                           OverworldPanelIds::kShapePresets);
  dependencies_.window_manager->MarkWindowRecentlyUsed(
      OverworldPanelIds::kShapePresets);
}

void OverworldEditor::BeginSavePresetDraft(const TileBrush& brush,
                                           std::string suggested_name,
                                           std::vector<std::string> tags,
                                           ShapePresetCompatibility compat,
                                           bool editing_existing,
                                           ShapePresetScope existing_scope,
                                           std::string existing_id) {
  ShapePresetDraft draft;
  draft.open_requested = true;
  draft.open = true;
  draft.editing_existing = editing_existing;
  draft.original_id = std::move(existing_id);
  draft.original_scope = existing_scope;
  const bool has_project = shape_presets_.has_path(ShapePresetScope::kProject);
  draft.target_scope = editing_existing
                           ? existing_scope
                           : (has_project ? ShapePresetScope::kProject
                                          : ShapePresetScope::kGlobal);
  draft.width = brush.width;
  draft.height = brush.height;
  draft.original_tiles = brush.tile_ids;
  draft.tiles = brush.tile_ids;

  draft.name_buf.fill('\0');
  std::memcpy(draft.name_buf.data(), suggested_name.data(),
              std::min(draft.name_buf.size() - 1, suggested_name.size()));

  const std::string joined_tags = ShapePresetLibrary::JoinTagsCsv(tags);
  draft.tags_buf.fill('\0');
  std::memcpy(draft.tags_buf.data(), joined_tags.data(),
              std::min(draft.tags_buf.size() - 1, joined_tags.size()));

  draft.restrict_world = compat.world.has_value();
  draft.compat_world = compat.world.value_or(std::clamp(current_world_, 0, 2));
  draft.restrict_area_gfx = compat.area_gfx.has_value();
  draft.compat_area_gfx = compat.area_gfx.value_or(0);
  draft.note_buf.fill('\0');
  std::memcpy(draft.note_buf.data(), compat.note.data(),
              std::min(draft.note_buf.size() - 1, compat.note.size()));
  shape_preset_draft_ = std::move(draft);
  shape_preset_draft_revision_ = 0;
}

void OverworldEditor::RequestSavePresetFromSelection() {
  const auto* brush = selection_brush();
  if (!brush || !brush->valid()) {
    shape_preset_action_status_ = absl::FailedPreconditionError(
        "Select an overworld region first (right-drag)");
    return;
  }
  if (brush->width > ShapePreset::kMaxDimension ||
      brush->height > ShapePreset::kMaxDimension) {
    shape_preset_action_status_ = absl::InvalidArgumentError(
        "Presets support selections up to 32 by 32 tiles");
    return;
  }
  if (!shape_presets_initialized_) {
    (void)LoadShapePresets();
  }

  ShapePresetCompatibility compat;
  compat.world = std::clamp(current_world_, 0, 2);
  if (const auto* map = overworld_.overworld_map(current_map_)) {
    compat.area_gfx = map->area_graphics();
    const auto meta = BuildOverworldMapMetadata(
        overworld_, rom_, TerrainProject(), current_map_, game_state_);
    compat.note = absl::StrFormat("%s / %s (gfx 0x%02X)", meta.world_label,
                                  meta.map_id_label, map->area_graphics());
  }
  BeginSavePresetDraft(*brush,
                       absl::StrFormat("Map %02X %dx%d", current_map_,
                                       brush->width, brush->height),
                       {}, std::move(compat));
}

void OverworldEditor::RequestSavePresetFromScratch() {
  if (!shape_presets_initialized_) {
    (void)LoadShapePresets();
  }
  const auto& page = scratch_workspace_.current();
  TileBrush brush;
  std::string suggested_name;
  if (scratch_select_active_) {
    const int min_x =
        std::clamp(static_cast<int>(scratch_select_min_.x), 0, page.width - 1);
    const int max_x =
        std::clamp(static_cast<int>(scratch_select_max_.x), 0, page.width - 1);
    const int min_y =
        std::clamp(static_cast<int>(scratch_select_min_.y), 0, page.height - 1);
    const int max_y =
        std::clamp(static_cast<int>(scratch_select_max_.y), 0, page.height - 1);
    if (min_x <= max_x && min_y <= max_y) {
      brush.width = max_x - min_x + 1;
      brush.height = max_y - min_y + 1;
      brush.tile_ids.reserve(static_cast<size_t>(brush.width) * brush.height);
      for (int y = min_y; y <= max_y; ++y) {
        for (int x = min_x; x <= max_x; ++x) {
          brush.tile_ids.push_back(page.tile_data[x][y]);
        }
      }
      suggested_name =
          absl::StrFormat("%s (%dx%d)", page.name, brush.width, brush.height);
    }
  } else if (page.in_use) {
    brush = page.AsBrush();
    suggested_name = page.name;
  }
  if (!brush.valid()) {
    shape_preset_action_status_ = absl::FailedPreconditionError(
        "Draw or select a non-empty scratch region first");
    return;
  }

  ShapePresetCompatibility compat;
  const int ref_map = page.source_map >= 0 ? page.source_map : current_map_;
  if (ref_map >= 0) {
    compat.world = OverworldCanvasLayout::ClampedWorldForMap(ref_map);
    if (const auto* map = overworld_.overworld_map(ref_map)) {
      compat.area_gfx = map->area_graphics();
      compat.note = absl::StrFormat("Map 0x%02X (gfx 0x%02X)", ref_map,
                                    map->area_graphics());
    }
  }
  BeginSavePresetDraft(brush, std::move(suggested_name), {}, std::move(compat));
}

void OverworldEditor::RequestEditShapePreset(ShapePresetScope scope,
                                             absl::string_view id) {
  const ShapePreset* preset = shape_presets_.Find(scope, id);
  if (!preset)
    return;
  BeginSavePresetDraft(preset->AsBrush(), preset->name, preset->tags,
                       preset->compatibility, /*editing_existing=*/true, scope,
                       preset->id);
}

void OverworldEditor::DrawSaveShapePresetModal() {
  if (shape_preset_draft_.open_requested) {
    ImGui::OpenPopup(kSavePresetPopupId);
    shape_preset_draft_.open_requested = false;
  }
  if (!ImGui::BeginPopupModal(kSavePresetPopupId, &shape_preset_draft_.open,
                              ImGuiWindowFlags_AlwaysAutoResize)) {
    return;
  }

  auto& draft = shape_preset_draft_;
  ImGui::Text(ICON_MD_WIDGETS " %s (%dx%d)",
              draft.editing_existing ? tr("Edit Shape Preset")
                                     : tr("Save Shape Preset"),
              draft.width, draft.height);
  ImGui::Separator();

  const ImGuiStyle& style = ImGui::GetStyle();
  const float modal_field_w =
      std::min(gui::ScaledPx(260.0f),
               std::max(gui::ScaledPx(140.0f),
                        ImGui::GetContentRegionAvail().x * 0.60f));
  ImGui::SetNextItemWidth(modal_field_w);
  ImGui::InputText(tr("Name##PresetName"), draft.name_buf.data(),
                   draft.name_buf.size());

  ImGui::SetNextItemWidth(modal_field_w);
  ImGui::InputText(tr("Tags##PresetTags"), draft.tags_buf.data(),
                   draft.tags_buf.size());
  ImGui::SameLine();
  ImGui::TextDisabled("(comma-separated)");

  const float tag_gap = gui::ScaledPx(4.0f);
  for (size_t i = 0; i < std::size(kQuickPresetTags); ++i) {
    if (i > 0) {
      const float btn_w = ImGui::CalcTextSize(kQuickPresetTags[i]).x +
                          style.FramePadding.x * 2.0f;
      ImGui::SameLine(0.0f, tag_gap);
      if (ImGui::GetContentRegionAvail().x < btn_w) {
        ImGui::NewLine();
      }
    }
    if (ImGui::SmallButton(kQuickPresetTags[i])) {
      auto tags = ShapePresetLibrary::ParseTagsCsv(draft.tags_buf.data());
      tags.emplace_back(kQuickPresetTags[i]);
      const std::string updated =
          ShapePresetLibrary::JoinTagsCsv(ShapePresetLibrary::ParseTagsCsv(
              ShapePresetLibrary::JoinTagsCsv(tags)));
      draft.tags_buf.fill('\0');
      std::memcpy(draft.tags_buf.data(), updated.data(),
                  std::min(draft.tags_buf.size() - 1, updated.size()));
    }
  }

  const bool has_project = shape_presets_.has_path(ShapePresetScope::kProject);
  ImGui::Separator();
  ImGui::TextUnformatted(tr("Storage Scope:"));
  ImGui::SameLine();
  int scope_int = static_cast<int>(draft.target_scope);
  {
    gui::DisabledScope disabled(!has_project);
    ImGui::RadioButton(tr("Project"), &scope_int,
                       static_cast<int>(ShapePresetScope::kProject));
  }
  if (!has_project &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("Open a .yaze project to save project-scoped presets");
  }
  ImGui::SameLine();
  ImGui::RadioButton(tr("User Global"), &scope_int,
                     static_cast<int>(ShapePresetScope::kGlobal));
  draft.target_scope = static_cast<ShapePresetScope>(scope_int);

  // Compatibility hints (advisory only)
  ImGui::Checkbox(tr("Pin World"), &draft.restrict_world);
  if (draft.restrict_world) {
    ImGui::SameLine();
    static constexpr const char* kWorlds[] = {"Light World", "Dark World",
                                              "Special World"};
    float world_combo_w = gui::ScaledPx(130.0f);
    for (const char* w : kWorlds) {
      world_combo_w = std::max(world_combo_w, ImGui::CalcTextSize(w).x +
                                                  style.FramePadding.x * 2.0f +
                                                  ImGui::GetFrameHeight());
    }
    ImGui::SetNextItemWidth(world_combo_w);
    ImGui::Combo("##PresetCompatWorld", &draft.compat_world, kWorlds, 3);
  }
  ImGui::SameLine();
  if (ImGui::GetContentRegionAvail().x < gui::ScaledPx(120.0f)) {
    ImGui::NewLine();
  }
  ImGui::Checkbox(tr("Pin Area GFX"), &draft.restrict_area_gfx);
  if (draft.restrict_area_gfx) {
    ImGui::SameLine();
    const float gfx_w =
        std::max(gui::ScaledPx(72.0f), ImGui::CalcTextSize("FF").x +
                                           style.FramePadding.x * 2.0f +
                                           gui::ScaledPx(16.0f));
    ImGui::SetNextItemWidth(gfx_w);
    ImGui::InputInt("##PresetCompatGfx", &draft.compat_area_gfx, 0, 0,
                    ImGuiInputTextFlags_CharsHexadecimal);
    draft.compat_area_gfx = std::clamp(draft.compat_area_gfx, 0, 0xFF);
  }
  ImGui::SetNextItemWidth(modal_field_w);
  ImGui::InputText(tr("Note##PresetNote"), draft.note_buf.data(),
                   draft.note_buf.size());

  // Mask helper + interactive transparent cell toggle preview
  ImGui::Separator();
  ShapePreset preview_preset;
  preview_preset.id = "draft";
  preview_preset.name = "draft";
  preview_preset.width = draft.width;
  preview_preset.height = draft.height;
  preview_preset.tiles = draft.tiles;

  std::vector<int> mask_candidates;
  {
    std::set<int> uniq;
    for (int id : draft.tiles) {
      if (!TileBrush::IsTransparent(id))
        uniq.insert(id);
    }
    mask_candidates.assign(uniq.begin(), uniq.end());
  }
  if (!mask_candidates.empty()) {
    draft.mask_tile_idx = std::clamp(
        draft.mask_tile_idx, 0, static_cast<int>(mask_candidates.size()) - 1);
    const std::string preview_lbl =
        absl::StrFormat("0x%03X", mask_candidates[draft.mask_tile_idx]);
    const float mask_combo_w =
        std::max(gui::ScaledPx(100.0f), ImGui::CalcTextSize("0x3FF").x +
                                            style.FramePadding.x * 2.0f +
                                            ImGui::GetFrameHeight());
    ImGui::SetNextItemWidth(mask_combo_w);
    if (ImGui::BeginCombo("##MaskTileCombo", preview_lbl.c_str())) {
      for (size_t i = 0; i < mask_candidates.size(); ++i) {
        const std::string lbl = absl::StrFormat("0x%03X", mask_candidates[i]);
        if (ImGui::Selectable(lbl.c_str(),
                              static_cast<int>(i) == draft.mask_tile_idx)) {
          draft.mask_tile_idx = static_cast<int>(i);
        }
      }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Mask as Transparent"))) {
      const int target_tile = mask_candidates[draft.mask_tile_idx];
      std::vector<int> next_tiles = draft.tiles;
      for (int& cell : next_tiles) {
        if (cell == target_tile)
          cell = TileBrush::kTransparentTile;
      }
      if (std::any_of(next_tiles.begin(), next_tiles.end(),
                      [](int id) { return !TileBrush::IsTransparent(id); })) {
        draft.tiles = std::move(next_tiles);
        draft.error_message.clear();
      } else {
        draft.error_message =
            "At least one non-transparent tile must remain in the preset";
      }
    }
    ImGui::SameLine();
  }
  if (ImGui::Button(tr("Reset Cells"))) {
    draft.tiles = draft.original_tiles;
    draft.error_message.clear();
  }
  ImGui::TextDisabled(
      tr("Click any cell below to toggle Transparent (leaves map untouched)."));

  // Preview grid
  if (!shape_preset_draft_bitmap_) {
    shape_preset_draft_bitmap_ = std::make_unique<gfx::Bitmap>();
  }
  preview_preset.tiles = draft.tiles;
  if (preview_preset.AsBrush().HasOpaqueTile()) {
    (void)RebuildShapePresetBitmap(preview_preset, *shape_preset_draft_bitmap_,
                                   shape_preset_draft_revision_);
  }

  const float max_preview_dim = std::min(
      gui::ScaledPx(224.0f),
      std::max(gui::ScaledPx(96.0f), ImGui::GetContentRegionAvail().x));
  const float cell_px =
      std::clamp(std::min(max_preview_dim / std::max(1, draft.width),
                          max_preview_dim / std::max(1, draft.height)),
                 gui::ScaledPx(16.0f), gui::ScaledPx(36.0f));
  const ImVec2 canvas_sz(draft.width * cell_px, draft.height * cell_px);
  const ImVec2 top_left = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("##PresetCellToggleGrid", canvas_sz);
  DrawPresetThumbnailWithTransparency(
      ImGui::GetWindowDrawList(), preview_preset,
      shape_preset_draft_bitmap_.get(), top_left, canvas_sz);

  // Grid lines and click-to-toggle cell transparency
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 grid_col = ImGui::GetColorU32(
      static_cast<ImVec4>(theme.editor_grid.WithAlpha(50.0f / 255.0f)));
  auto* dl = ImGui::GetWindowDrawList();
  for (int x = 1; x < draft.width; ++x) {
    const float px = top_left.x + x * cell_px;
    dl->AddLineV(px, top_left.y, top_left.y + canvas_sz.y, grid_col);
  }
  for (int y = 1; y < draft.height; ++y) {
    const float py = top_left.y + y * cell_px;
    dl->AddLineH(top_left.x, top_left.x + canvas_sz.x, py, grid_col);
  }
  if (ImGui::IsItemHovered()) {
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const int cx = std::clamp(
        static_cast<int>((mouse.x - top_left.x) / cell_px), 0, draft.width - 1);
    const int cy =
        std::clamp(static_cast<int>((mouse.y - top_left.y) / cell_px), 0,
                   draft.height - 1);
    const int idx = cy * draft.width + cx;
    const ImVec2 h0(top_left.x + cx * cell_px, top_left.y + cy * cell_px);
    dl->AddRect(h0, ImVec2(h0.x + cell_px, h0.y + cell_px),
                ImGui::GetColorU32(static_cast<ImVec4>(
                    theme.selection_primary.WithAlpha(220.0f / 255.0f))),
                0.0f, std::max(1.0f, gui::ScaledPx(2.0f)));
    if (TileBrush::IsTransparent(draft.tiles[idx])) {
      ImGui::SetTooltip("(%d, %d): Transparent (click to restore 0x%03X)", cx,
                        cy, draft.original_tiles[idx]);
    } else {
      ImGui::SetTooltip("(%d, %d): Tile16 0x%03X (click to make Transparent)",
                        cx, cy, draft.tiles[idx]);
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
      if (TileBrush::IsTransparent(draft.tiles[idx])) {
        if (!TileBrush::IsTransparent(draft.original_tiles[idx])) {
          draft.tiles[idx] = draft.original_tiles[idx];
          draft.error_message.clear();
        }
      } else {
        const int prev = draft.tiles[idx];
        draft.tiles[idx] = TileBrush::kTransparentTile;
        const bool has_opaque =
            std::any_of(draft.tiles.begin(), draft.tiles.end(),
                        [](int id) { return !TileBrush::IsTransparent(id); });
        if (!has_opaque) {
          draft.tiles[idx] = prev;
          draft.error_message =
              "Preset must retain at least one non-transparent tile";
        } else {
          draft.error_message.clear();
        }
      }
    }
  }

  if (!draft.error_message.empty()) {
    ImGui::TextColored(gui::GetErrorVec4(), "%s", draft.error_message.c_str());
  }

  ImGui::Separator();
  const char* save_label = ICON_MD_CHECK " Save Preset";
  const float save_btn_w =
      std::max(gui::ScaledPx(130.0f),
               ImGui::CalcTextSize(save_label).x + style.FramePadding.x * 2.0f);
  if (ImGui::Button(save_label, ImVec2(save_btn_w, 0.0f))) {
    TileBrush edited_brush{draft.width, draft.height, draft.tiles};
    ShapePresetCompatibility compat;
    if (draft.restrict_world)
      compat.world = draft.compat_world;
    if (draft.restrict_area_gfx)
      compat.area_gfx = draft.compat_area_gfx;
    compat.note = draft.note_buf.data();

    auto preset_or = ShapePresetLibrary::MakeFromBrush(
        edited_brush, draft.name_buf.data(),
        ShapePresetLibrary::ParseTagsCsv(draft.tags_buf.data()),
        std::move(compat), std::nullopt,
        draft.editing_existing ? draft.original_id : "");
    if (!preset_or.ok()) {
      draft.error_message = std::string(preset_or.status().message());
    } else {
      const ShapePresetScope dest_scope = draft.target_scope;
      const bool move_scope =
          draft.editing_existing && dest_scope != draft.original_scope;
      const std::string action_label = draft.editing_existing
                                           ? "Update shape preset"
                                           : "Create shape preset";
      const auto status = ApplyShapePresetMutation(action_label, [&]() {
        if (move_scope) {
          RETURN_IF_ERROR(
              shape_presets_.Remove(draft.original_scope, draft.original_id));
        }
        auto upserted = shape_presets_.Upsert(dest_scope, *preset_or);
        if (!upserted.ok())
          return upserted.status();
        active_shape_preset_ = std::make_pair(dest_scope, *upserted);
        return absl::OkStatus();
      });
      if (!status.ok()) {
        draft.error_message = std::string(status.message());
      } else {
        shape_preset_action_status_ = absl::OkStatus();
        draft.open = false;
        ImGui::CloseCurrentPopup();
      }
    }
  }
  ImGui::SameLine();
  const char* cancel_label = ICON_MD_CLOSE " Cancel";
  const float cancel_btn_w =
      std::max(gui::ScaledPx(110.0f), ImGui::CalcTextSize(cancel_label).x +
                                          style.FramePadding.x * 2.0f);
  if (ImGui::Button(cancel_label, ImVec2(cancel_btn_w, 0.0f))) {
    draft.open = false;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

absl::Status OverworldEditor::DrawShapePresetsPanel() {
  using namespace ImGui;
  if (is_lyra_preview()) {
    TextDisabled("Lyra preview: shape presets unavailable");
    return absl::OkStatus();
  }

  std::filesystem::path current_project_path;
  if (auto* project = TerrainProject()) {
    const std::string resolved = project->OverworldShapePresetsPath();
    if (!resolved.empty())
      current_project_path = std::filesystem::path(resolved);
  }
  if (!shape_presets_initialized_ ||
      current_project_path != shape_presets_project_path_) {
    (void)LoadShapePresets();
  }
  if (!selection_brush()) {
    active_shape_preset_.reset();
  }

  const auto* active_brush = selection_brush();
  const bool can_save_selection = active_brush && active_brush->valid();
  const auto& scratch_page = scratch_workspace_.current();
  const bool can_save_scratch = scratch_select_active_ || scratch_page.in_use;

  const ImGuiStyle& style = GetStyle();
  const char* sel_btn = ICON_MD_BOOKMARK_ADD " Selection##PresetFromSel";
  const char* scratch_btn = ICON_MD_ADD " Scratch##PresetFromScratch";
  const char* reload_btn = ICON_MD_REFRESH "##ReloadPresets";
  const float scratch_btn_w =
      CalcTextSize(ICON_MD_ADD " Scratch").x + style.FramePadding.x * 2.0f;
  const float reload_btn_w =
      CalcTextSize(ICON_MD_REFRESH).x + style.FramePadding.x * 2.0f;

  {
    gui::DisabledScope disabled(!can_save_selection);
    if (Button(sel_btn)) {
      RequestSavePresetFromSelection();
    }
  }
  if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    SetTooltip(can_save_selection
                   ? "Save current map selection as a shape preset"
                   : "Right-drag on the map to select a region first");
  }

  SameLine();
  if (GetContentRegionAvail().x < scratch_btn_w) {
    NewLine();
  }
  {
    gui::DisabledScope disabled(!can_save_scratch);
    if (Button(scratch_btn)) {
      RequestSavePresetFromScratch();
    }
  }
  if (IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    SetTooltip(can_save_scratch
                   ? "Save current scratch region/page as a shape preset"
                   : "Draw or select tiles in Scratch Workspace first");
  }

  SameLine();
  if (GetContentRegionAvail().x < reload_btn_w) {
    NewLine();
  }
  if (Button(reload_btn)) {
    shape_preset_action_status_ = LoadShapePresets();
  }
  if (IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
    SetTooltip("Reload presets from disk");
  }

  // Scope + search filter
  static constexpr const char* kScopeItems[] = {"All Scopes", "Project",
                                                "Global"};
  float scope_w = gui::ScaledPx(96.0f);
  for (const char* item : kScopeItems) {
    scope_w =
        std::max(scope_w, CalcTextSize(item).x + style.FramePadding.x * 2.0f +
                              GetFrameHeight());
  }
  SetNextItemWidth(scope_w);
  Combo("##PresetScopeFilter", &shape_preset_scope_filter_, kScopeItems, 3);
  SameLine();
  if (GetContentRegionAvail().x < gui::ScaledPx(96.0f)) {
    NewLine();
  }
  SetNextItemWidth(std::max(gui::ScaledPx(80.0f), GetContentRegionAvail().x));
  InputTextWithHint("##PresetSearch", "Search name or tag...",
                    shape_preset_search_buf_.data(),
                    shape_preset_search_buf_.size());

  std::optional<ShapePresetScope> scope_filter;
  if (shape_preset_scope_filter_ == 1)
    scope_filter = ShapePresetScope::kProject;
  else if (shape_preset_scope_filter_ == 2)
    scope_filter = ShapePresetScope::kGlobal;

  // Tag filter chips
  const auto tags = shape_presets_.CollectTags(scope_filter);
  if (!tags.empty()) {
    const float chip_gap = gui::ScaledPx(4.0f);
    auto chip = [&](const char* label, const std::string& tag_value) {
      const bool selected = (shape_preset_tag_filter_ == tag_value);
      std::optional<gui::StyleColorGuard> selected_guard;
      if (selected) {
        selected_guard.emplace(ImGuiCol_Button,
                               GetStyleColorVec4(ImGuiCol_ButtonActive));
      }
      if (SmallButton(label)) {
        shape_preset_tag_filter_ = selected ? std::string() : tag_value;
      }
    };
    chip("All", "");
    for (const auto& tag : tags) {
      const float chip_w =
          CalcTextSize(tag.c_str()).x + style.FramePadding.x * 2.0f;
      SameLine(0.0f, chip_gap);
      if (GetContentRegionAvail().x < chip_w) {
        NewLine();
      }
      chip(tag.c_str(), tag);
    }
  }

  // Surface any disk load/save errors without silently dropping files.
  for (ShapePresetScope scope :
       {ShapePresetScope::kProject, ShapePresetScope::kGlobal}) {
    if (!shape_presets_.load_status(scope).ok()) {
      TextColored(
          gui::GetErrorVec4(), "%s load error: %s", ScopeBadge(scope).c_str(),
          std::string(shape_presets_.load_status(scope).message()).c_str());
    }
    if (!shape_presets_.save_status(scope).ok()) {
      TextColored(
          gui::GetWarningVec4(), "%s save error: %s", ScopeBadge(scope).c_str(),
          std::string(shape_presets_.save_status(scope).message()).c_str());
      SameLine();
      if (SmallButton(scope == ShapePresetScope::kProject
                          ? "Retry##SaveProjPresets"
                          : "Retry##SaveGlobPresets")) {
        shape_preset_action_status_ = shape_presets_.SaveScope(scope);
      }
    }
  }
  if (!shape_preset_action_status_.ok()) {
    TextWrapped("Presets: %s",
                std::string(shape_preset_action_status_.message()).c_str());
  }

  Separator();

  const auto filtered = shape_presets_.Filtered(
      scope_filter, shape_preset_tag_filter_, shape_preset_search_buf_.data());
  if (filtered.empty()) {
    gui::StyleColorGuard disabled_text_guard(
        ImGuiCol_Text, GetStyleColorVec4(ImGuiCol_TextDisabled));
    TextWrapped(
        "No matching shape presets.\nRight-drag on the map (or select in "
        "Scratch) and click '+ Selection' / '+ Scratch'.");
    return absl::OkStatus();
  }

  const int current_area_gfx =
      overworld_.is_loaded() && overworld_.overworld_map(current_map_)
          ? overworld_.overworld_map(current_map_)->area_graphics()
          : -1;

  BeginChild("##ShapePresetsList", ImVec2(0, 0), ImGuiChildFlags_None);
  std::optional<std::function<void()>> deferred_action;
  for (size_t i = 0; i < filtered.size(); ++i) {
    const ShapePresetScope scope = filtered[i].scope;
    const ShapePreset& preset = *filtered[i].preset;
    const std::string cache_key = absl::StrCat(
        scope == ShapePresetScope::kProject ? "p:" : "g:", preset.id);
    gui::IdScope preset_scope(cache_key.c_str());

    const bool is_active = active_shape_preset_.has_value() &&
                           active_shape_preset_->first == scope &&
                           active_shape_preset_->second == preset.id;
    const bool compat_matches =
        current_area_gfx < 0 ||
        preset.compatibility.Matches(current_world_, current_area_gfx);

    const float thumb_max = gui::ScaledPx(56.0f);
    const float thumb_min = gui::ScaledPx(16.0f);
    const float scale = std::min(thumb_max / (preset.width * 16.0f),
                                 thumb_max / (preset.height * 16.0f));
    const ImVec2 thumb_sz(
        std::max(thumb_min, std::round(preset.width * 16.0f * scale)),
        std::max(thumb_min, std::round(preset.height * 16.0f * scale)));

    const float pad_y = gui::ScaledPx(4.0f);
    const float line_h = GetTextLineHeight();
    const float line_gap =
        std::max(gui::ScaledPx(2.0f), style.ItemSpacing.y * 0.5f);
    const float min_text_row_h = pad_y * 2.0f + line_h * 2.0f + line_gap;
    const float row_h = std::max(
        {thumb_sz.y + pad_y * 2.0f, gui::ScaledPx(48.0f), min_text_row_h});
    const ImVec2 row_pos = GetCursorScreenPos();
    const float avail_w =
        std::max(gui::ScaledPx(120.0f), GetContentRegionAvail().x);
    if (Selectable("##PresetCard", is_active, ImGuiSelectableFlags_AllowOverlap,
                   ImVec2(avail_w, row_h))) {
      deferred_action = [this, scope, id = preset.id]() {
        shape_preset_action_status_ = ActivateShapePreset(scope, id);
      };
    }

    if (BeginPopupContextItem("##PresetCardMenu")) {
      if (MenuItem("Use as Multi-Tile Brush")) {
        deferred_action = [this, scope, id = preset.id]() {
          shape_preset_action_status_ = ActivateShapePreset(scope, id);
        };
      }
      if (MenuItem("Stamp to Scratch Workspace")) {
        deferred_action = [this, brush = preset.AsBrush()]() {
          BeginScratchEdit();
          const auto st = scratch_workspace_.Stamp(brush, 0, 0);
          FinishScratchEdit("Stamp preset to scratch");
          shape_preset_action_status_ =
              st.ok() ? RebuildScratchBitmapFromTileData() : st;
        };
      }
      if (MenuItem("Edit / Toggle Transparency...")) {
        deferred_action = [this, scope, id = preset.id]() {
          RequestEditShapePreset(scope, id);
        };
      }
      if (MenuItem("Duplicate")) {
        deferred_action = [this, scope, id = preset.id]() {
          shape_preset_action_status_ = ApplyShapePresetMutation(
              "Duplicate shape preset",
              [&]() { return shape_presets_.Duplicate(scope, id).status(); });
        };
      }
      const ShapePresetScope other_scope = scope == ShapePresetScope::kProject
                                               ? ShapePresetScope::kGlobal
                                               : ShapePresetScope::kProject;
      const bool can_other = shape_presets_.has_path(other_scope);
      const char* move_label = scope == ShapePresetScope::kProject
                                   ? "Move to Global"
                                   : "Move to Project";
      const char* copy_label = scope == ShapePresetScope::kProject
                                   ? "Copy to Global"
                                   : "Copy to Project";
      if (MenuItem(copy_label, nullptr, false, can_other)) {
        deferred_action = [this, scope, other_scope, id = preset.id]() {
          shape_preset_action_status_ =
              ApplyShapePresetMutation("Copy shape preset scope", [&]() {
                return shape_presets_
                    .TransferScope(scope, id, other_scope, false)
                    .status();
              });
        };
      }
      if (MenuItem(move_label, nullptr, false, can_other)) {
        deferred_action = [this, scope, other_scope, id = preset.id]() {
          shape_preset_action_status_ =
              ApplyShapePresetMutation("Move shape preset scope", [&]() {
                return shape_presets_
                    .TransferScope(scope, id, other_scope, true)
                    .status();
              });
        };
      }
      Separator();
      if (MenuItem("Delete")) {
        deferred_action = [this, scope, id = preset.id]() {
          shape_preset_action_status_ =
              ApplyShapePresetMutation("Delete shape preset", [&]() {
                if (active_shape_preset_ &&
                    active_shape_preset_->first == scope &&
                    active_shape_preset_->second == id) {
                  active_shape_preset_.reset();
                }
                return shape_presets_.Remove(scope, id);
              });
        };
      }
      EndPopup();
    }

    if (IsItemHovered()) {
      BeginTooltip();
      Text("%s (%dx%d)", preset.name.c_str(), preset.width, preset.height);
      TextDisabled("Scope: %s", ScopeBadge(scope).c_str());
      if (!preset.tags.empty()) {
        Text("Tags: %s", ShapePresetLibrary::JoinTagsCsv(preset.tags).c_str());
      }
      const int trans = preset.TransparentCount();
      if (trans > 0) {
        TextDisabled("%d transparent cell(s) keep map tiles intact", trans);
      }
      if (!preset.compatibility.empty()) {
        const std::string summary = preset.compatibility.Summary();
        if (compat_matches) {
          TextDisabled("Compat: %s", summary.c_str());
        } else {
          TextColored(gui::GetWarningVec4(),
                      ICON_MD_WARNING_AMBER " Expected: %s", summary.c_str());
        }
      }
      EndTooltip();
    }

    // Draw thumbnail + text on top of the selectable row
    const float pad_x = gui::ScaledPx(4.0f);
    const ImVec2 thumb_pos(row_pos.x + pad_x,
                           row_pos.y + (row_h - thumb_sz.y) * 0.5f);
    gfx::Bitmap* thumb_bmp = EnsureShapePresetThumbnail(preset, cache_key);
    DrawPresetThumbnailWithTransparency(GetWindowDrawList(), preset, thumb_bmp,
                                        thumb_pos, thumb_sz);

    const float text_x = row_pos.x + thumb_max + gui::ScaledPx(12.0f);
    const float warn_w =
        compat_matches
            ? pad_x
            : CalcTextSize(ICON_MD_WARNING_AMBER).x + gui::ScaledPx(8.0f);
    const float line1_y = row_pos.y + pad_y;
    const float line2_y = line1_y + line_h + line_gap;
    ImDrawList* dl = GetWindowDrawList();
    dl->PushClipRect(
        ImVec2(text_x, row_pos.y),
        ImVec2(std::max(text_x + 1.0f, row_pos.x + avail_w - warn_w),
               row_pos.y + row_h),
        true);
    dl->AddText(ImVec2(text_x, line1_y), GetColorU32(ImGuiCol_Text),
                preset.name.c_str());

    std::string meta =
        absl::StrFormat("%dx%d  %s", preset.width, preset.height,
                        scope == ShapePresetScope::kProject ? "Proj" : "Glob");
    if (!preset.tags.empty()) {
      absl::StrAppend(&meta, "  #",
                      ShapePresetLibrary::JoinTagsCsv(preset.tags));
    }
    dl->AddText(ImVec2(text_x, line2_y), GetColorU32(ImGuiCol_TextDisabled),
                meta.c_str());
    dl->PopClipRect();
    if (!compat_matches) {
      dl->AddText(ImVec2(row_pos.x + avail_w - warn_w + pad_x,
                         row_pos.y + gui::ScaledPx(5.0f)),
                  GetColorU32(gui::GetWarningVec4()), ICON_MD_WARNING_AMBER);
    }
  }
  if (deferred_action) {
    (*deferred_action)();
  }
  EndChild();

  return absl::OkStatus();
}

}  // namespace yaze::editor
