#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_scratch_storage.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/graphics_undo_actions.h"
#include "app/editor/graphics/palette_controls_panel_internal.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/draw_sampling.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/centered_icon_button.h"
#include "app/gui/widgets/empty_state.h"
#include "app/gui/widgets/panel_splitter.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "util/platform_paths.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/graphics_sheet_store.h"

namespace yaze::editor {
namespace {

absl::Status CheckReservedTiles(uint64_t editable_tiles,
                                const std::vector<uint8_t>& before,
                                const std::vector<uint8_t>& after) {
  if (editable_tiles == UINT64_MAX)
    return absl::OkStatus();
  for (size_t i = 0; i < after.size(); ++i) {
    const size_t tile = (i / 1024) * 16 + (i % 128) / 8;
    if (before[i] != after[i] && !(editable_tiles & (uint64_t{1} << tile)))
      return absl::FailedPreconditionError(absl::StrFormat(
          "Tile $%02X is reserved by the game. Keep its existing pixels.",
          tile));
  }
  return absl::OkStatus();
}

std::array<uint16_t, 16> DefaultPalette(int bpp) {
  std::array<uint16_t, 16> palette;
  for (int i = 0; i < 16; ++i) {
    const int level = i * 31 / ((1 << bpp) - 1);
    palette[i] = std::min(level, 31) * 0x421;
  }
  return palette;
}

uint64_t HashScratchAssetVisual(const GraphicsScratchAsset& asset,
                                const std::array<uint16_t, 16>& palette) {
  uint64_t hash = 1469598103934665603ULL;
  hash = (hash ^ static_cast<uint64_t>(asset.bpp)) * 1099511628211ULL;
  for (const auto pixel : asset.pixels)
    hash = (hash ^ pixel) * 1099511628211ULL;
  for (const auto color : palette)
    hash = (hash ^ color) * 1099511628211ULL;
  return hash;
}

struct ScratchPreviewGroupOption {
  const char* group;
  const char* label;
};

constexpr ScratchPreviewGroupOption kScratchPreviewGroups[] = {
    {"ow_main", "Overworld Main"},
    {"ow_aux", "Overworld Aux"},
    {"ow_animated", "Overworld Anim"},
    {"dungeon_main", "Dungeon"},
    {"sprites_aux1", "Sprites (Aux 1)"},
    {"sprites_aux2", "Sprites (Aux 2)"},
    {"sprites_aux3", "Sprites (Aux 3)"},
    {"global_sprites", "Global Sprites"},
    {"armors", "Link / Armor"},
    {"hud", "HUD"},
    {"swords", "Swords"},
    {"shields", "Shields"},
    {"3d_object", "3D Objects"},
    {"ow_mini_map", "Mini Map"},
};

const char* PreviewGroupLabel(const std::string& group_name) {
  for (const auto& entry : kScratchPreviewGroups) {
    if (group_name == entry.group) {
      return entry.label;
    }
  }
  return group_name.c_str();
}

std::string NamedPaletteEntryLabel(const std::string& group_name, int index) {
  if (group_name == "armors") {
    constexpr const char* kNames[] = {"Green", "Blue", "Red", "Bunny", "Shock"};
    if (index >= 0 && index < IM_ARRAYSIZE(kNames)) {
      return absl::StrFormat("%d: %s", index, kNames[index]);
    }
  } else if (group_name == "global_sprites" || group_name == "ow_mini_map") {
    constexpr const char* kNames[] = {"Light World", "Dark World"};
    if (index >= 0 && index < IM_ARRAYSIZE(kNames)) {
      return absl::StrFormat("%d: %s", index, kNames[index]);
    }
  } else if (group_name == "swords") {
    constexpr const char* kNames[] = {"Fighter", "Master", "Tempered",
                                      "Golden"};
    if (index >= 0 && index < IM_ARRAYSIZE(kNames)) {
      return absl::StrFormat("%d: %s", index, kNames[index]);
    }
  } else if (group_name == "shields") {
    constexpr const char* kNames[] = {"Fighter", "Fire", "Mirror"};
    if (index >= 0 && index < IM_ARRAYSIZE(kNames)) {
      return absl::StrFormat("%d: %s", index, kNames[index]);
    }
  } else if (group_name == "3d_object") {
    constexpr const char* kNames[] = {"Triforce", "Crystal"};
    if (index >= 0 && index < IM_ARRAYSIZE(kNames)) {
      return absl::StrFormat("%d: %s", index, kNames[index]);
    }
  }
  return absl::StrFormat("Pal %d", index);
}

inline ImU32 ThemeColorU32(const gui::Color& color) {
  return ImGui::ColorConvertFloat4ToU32(color);
}

float SmallButtonWidth(const char* label) {
  return ImGui::CalcTextSize(label, nullptr, true).x +
         ImGui::GetStyle().FramePadding.x * 2.0f;
}

bool CanFitSameLine(float next_width, float spacing = -1.0f) {
  const float sp = spacing >= 0.0f ? spacing : ImGui::GetStyle().ItemSpacing.x;
  const float line_right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  return ImGui::GetItemRectMax().x + sp + next_width <= line_right;
}

void SameLineIfFits(float next_width, float spacing = -1.0f) {
  if (!CanFitSameLine(next_width, spacing)) {
    return;
  }
  if (spacing >= 0.0f) {
    ImGui::SameLine(0.0f, spacing);
  } else {
    ImGui::SameLine();
  }
}

bool DrawCompactActiveButton(const char* label, bool active,
                             const char* tooltip = nullptr) {
  std::optional<gui::StyleColorGuard> btn_guard;
  std::optional<gui::StyleColorGuard> txt_guard;
  if (active) {
    const ImVec4 fill = gui::GetPrimaryVec4();
    btn_guard.emplace(ImGuiCol_Button, fill);
    txt_guard.emplace(ImGuiCol_Text,
                      gui::TextColorForFill(fill, gui::GetTextPrimaryVec4(),
                                            gui::GetOnPrimaryVec4()));
  }
  const bool pressed = ImGui::SmallButton(label);
  if (tooltip && *tooltip && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tooltip);
  }
  return pressed;
}

std::string MakeUniqueCopyName(const GraphicsScratchLibrary& library,
                               const std::string& base_name) {
  auto exists = [&](const std::string& candidate) {
    return std::any_of(
        library.assets.begin(), library.assets.end(),
        [&](const auto& entry) { return entry.name == candidate; });
  };
  auto clamp_name = [](std::string text) {
    if (text.size() > 256)
      text.resize(256);
    return text;
  };
  std::string candidate = clamp_name(base_name + " copy");
  if (!exists(candidate))
    return candidate;
  for (int suffix = 2; suffix < 999; ++suffix) {
    candidate = clamp_name(absl::StrFormat("%s copy %d", base_name, suffix));
    if (!exists(candidate))
      return candidate;
  }
  return clamp_name(base_name + " copy");
}

void DrawClippedEllipsisText(ImDrawList* draw, const ImVec2& pos, float max_w,
                             ImU32 color, const std::string& text) {
  if (max_w <= 2.0f || text.empty())
    return;
  const float line_h = ImGui::GetTextLineHeight();
  const bool clipped = ImGui::CalcTextSize(text.c_str()).x > max_w;
  const float ellipsis_w = clipped ? ImGui::CalcTextSize("...").x : 0.0f;
  const float text_right = pos.x + std::max(0.0f, max_w - ellipsis_w);
  draw->PushClipRect(pos, ImVec2(text_right, pos.y + line_h + 2.0f), true);
  draw->AddText(pos, color, text.c_str());
  draw->PopClipRect();
  if (clipped && max_w >= ellipsis_w) {
    draw->AddText(ImVec2(text_right, pos.y), color, "...");
  }
}

}  // namespace

class GraphicsScratchView::LibraryEdit : public UndoAction {
 public:
  LibraryEdit(GraphicsScratchView* owner, GraphicsScratchLibrary before,
              GraphicsScratchLibrary after, uint64_t modified_asset_id,
              std::vector<uint64_t> also_modified)
      : owner_(owner),
        before_(std::move(before)),
        after_(std::move(after)),
        modified_asset_id_(modified_asset_id),
        also_modified_(std::move(also_modified)) {}
  absl::Status Undo() override { return Restore(before_); }
  absl::Status Redo() override { return Restore(after_); }
  std::string Description() const override {
    return "Edit graphics scratch asset";
  }
  size_t MemoryUsage() const override {
    return (before_.assets.size() + after_.assets.size()) * 4096;
  }

 private:
  absl::Status Restore(const GraphicsScratchLibrary& library) {
    // A snapshot with repeated ids is malformed; never adopt it.
    {
      std::set<uint64_t> seen;
      for (const auto& asset : library.assets) {
        if (!seen.insert(asset.id).second) {
          return absl::FailedPreconditionError(
              "Scratch history snapshot has duplicate asset ids");
        }
      }
    }
    // IDs are never reused, including after undoing a creation.
    const uint64_t next_id = owner_->library_.next_id;
    const bool preview_edit =
        modified_asset_id_ != 0 &&
        owner_->preview_bridge_assets_.contains(modified_asset_id_);
    if (preview_edit) {
      // A transient 4bpp preview draft only touches its own asset. Other
      // assets (including previews opened after this edit) stay as they are.
      GraphicsScratchAsset* current = nullptr;
      for (auto& asset : owner_->library_.assets) {
        if (asset.id == modified_asset_id_)
          current = &asset;
      }
      if (!current)
        return absl::FailedPreconditionError("Preview draft is no longer open");
      const GraphicsScratchAsset* snapshot = nullptr;
      for (const auto& asset : library.assets) {
        if (asset.id == modified_asset_id_)
          snapshot = &asset;
      }
      if (snapshot == nullptr) {
        return absl::FailedPreconditionError(
            "Scratch history snapshot is missing the preview asset");
      }
      // A source can be reopened with a different display row. Undo only
      // changes the stroke. A refused source write must leave history intact.
      auto restored = *snapshot;
      restored.palette = current->palette;
      const auto binding = owner_->preview_bindings_.find(modified_asset_id_);
      if (binding != owner_->preview_bindings_.end() && binding->second.write) {
        RETURN_IF_ERROR(binding->second.write(restored));
      }
      *current = std::move(restored);
      owner_->library_.next_id = std::max(next_id, library.next_id);
      owner_->RefreshPublishedBaselines();
      // Transient drafts never make the saved library dirty.
      owner_->dirty_asset_ids_.insert(modified_asset_id_);
      ++owner_->revision_;
      owner_->rename_asset_id_ = 0;
      if (owner_->on_asset_mutated_) {
        owner_->on_asset_mutated_(modified_asset_id_);
      }
      return absl::OkStatus();
    }
    // Ordinary (or whole-library) edit: restore the snapshot, but keep the
    // live transient previews rather than the snapshot's stale copies.
    std::vector<GraphicsScratchAsset> live_previews;
    for (const auto& asset : owner_->library_.assets) {
      if (owner_->preview_bridge_assets_.contains(asset.id)) {
        live_previews.push_back(asset);
      }
    }
    owner_->library_ = library;
    auto& assets = owner_->library_.assets;
    assets.erase(std::remove_if(
                     assets.begin(), assets.end(),
                     [&](const GraphicsScratchAsset& asset) {
                       return owner_->preview_bridge_assets_.contains(asset.id);
                     }),
                 assets.end());
    for (auto& preview : live_previews) {
      assets.push_back(std::move(preview));
    }
    owner_->library_.next_id = std::max(next_id, library.next_id);
    owner_->RefreshPublishedBaselines();
    owner_->dirty_ = true;
    if (modified_asset_id_ != 0)
      owner_->dirty_asset_ids_.insert(modified_asset_id_);
    owner_->dirty_asset_ids_.insert(also_modified_.begin(),
                                    also_modified_.end());
    ++owner_->revision_;
    owner_->rename_asset_id_ = 0;
    if (modified_asset_id_ != 0 && owner_->on_asset_mutated_) {
      owner_->on_asset_mutated_(modified_asset_id_);
    }
    for (const uint64_t id : also_modified_) {
      if (owner_->on_asset_mutated_)
        owner_->on_asset_mutated_(id);
    }
    return absl::OkStatus();
  }
  GraphicsScratchView* owner_;
  GraphicsScratchLibrary before_;
  GraphicsScratchLibrary after_;
  uint64_t modified_asset_id_ = 0;
  std::vector<uint64_t> also_modified_;
};

GraphicsScratchView::GraphicsScratchView(GraphicsEditorState* state,
                                         UndoManager* history,
                                         std::string library_path)
    : state_(state), history_(history), path_(std::move(library_path)) {
  Load();
}

GraphicsScratchView::~GraphicsScratchView() {
  if (pending_sync_.has_value()) {
    const auto snap = sync_task_.GetSnapshot();
    if (snap.running || !snap.finished) {
      sync_task_.Cancel();
      (void)sync_task_.Wait();
      graphics_scratch_storage::RollbackStagedBinUpdate(
          pending_sync_->staged_bin)
          .IgnoreError();
    } else if (!snap.status.ok() || snap.exit_code != 0 ||
               snap.cancel_requested) {
      graphics_scratch_storage::RollbackStagedBinUpdate(
          pending_sync_->staged_bin)
          .IgnoreError();
    }
    pending_sync_.reset();
  }
  gfx::Arena::Get().RetireBitmap(preview_bitmap_);
  for (auto& [id, cached] : asset_bitmaps_) {
    gfx::Arena::Get().RetireBitmap(cached.bitmap);
  }
  asset_bitmaps_.clear();
}

void GraphicsScratchView::SetAssociatedPreview(
    std::string label, ScratchPreviewCallback callback) {
  const auto* asset = Selected();
  preview_asset_id_ = asset ? asset->id : 0;
  preview_label_ = std::move(label);
  preview_callback_ = std::move(callback);
  preview_hash_.reset();
  preview_error_.clear();
  gfx::Arena::Get().RetireBitmap(preview_bitmap_);
}

void GraphicsScratchView::Load() {
  if (path_.empty()) {
    auto config = util::PlatformPaths::GetConfigDirectory();
    if (!config.ok()) {
      SetStatus(config.status());
      return;
    }
    path_ = (*config / "GraphicsScratch.json").string();
  }
  auto loaded = graphics_scratch_storage::LoadLibrary(path_);
  if (!loaded.ok()) {
    SetStatus(loaded.status());
    return;
  }
  library_ = std::move(loaded->library);
  existed_ = loaded->bytes.has_value();
  loaded_bytes_ = loaded->bytes.value_or("");
  load_ok_ = true;
  if (!library_.assets.empty())
    selected_id_ = library_.assets.front().id;
}

void GraphicsScratchView::SetStatus(absl::Status status) {
  error_ = status.ok() ? "" : status.ToString();
  viewer_status_ = status.ok() ? "" : std::string(status.message());
  viewer_status_is_error_ = !status.ok();
}

void GraphicsScratchView::set_scratch_list_width(float width) {
  if (!std::isfinite(width)) {
    scratch_list_width_ = kDefaultScratchListWidth;
    return;
  }
  scratch_list_width_ =
      std::clamp(width, kMinScratchListWidth, kMaxScratchListWidth);
}

void GraphicsScratchView::set_viewer_zoom_mode(ScratchViewerZoomMode mode) {
  viewer_zoom_mode_ = mode;
  switch (mode) {
    case ScratchViewerZoomMode::k1x:
      zoom_ = 1.0f;
      expected_zoom_ = zoom_;
      break;
    case ScratchViewerZoomMode::k2x:
      zoom_ = 2.0f;
      expected_zoom_ = zoom_;
      break;
    case ScratchViewerZoomMode::k4x:
      zoom_ = 4.0f;
      expected_zoom_ = zoom_;
      break;
    case ScratchViewerZoomMode::k6x:
      zoom_ = 6.0f;
      expected_zoom_ = zoom_;
      break;
    case ScratchViewerZoomMode::k8x:
      zoom_ = 8.0f;
      expected_zoom_ = zoom_;
      break;
    case ScratchViewerZoomMode::kFit:
    case ScratchViewerZoomMode::kCustom:
      break;
  }
}

void GraphicsScratchView::SetPreviewPaletteChoice(
    uint64_t asset_id, ScratchPreviewPaletteChoice choice) {
  if (choice.source == ScratchPreviewPaletteSource::kAsset) {
    preview_palette_overrides_.erase(asset_id);
    return;
  }
  preview_palette_overrides_[asset_id] = std::move(choice);
}

const GraphicsScratchView::ScratchPreviewPaletteChoice*
GraphicsScratchView::PreviewPaletteChoice(uint64_t asset_id) const {
  const auto it = preview_palette_overrides_.find(asset_id);
  return it == preview_palette_overrides_.end() ? nullptr : &it->second;
}

std::array<uint16_t, 16> GraphicsScratchView::EffectivePaletteForAsset(
    const GraphicsScratchAsset& asset) const {
  const auto* choice = PreviewPaletteChoice(asset.id);
  if (!choice || choice->source == ScratchPreviewPaletteSource::kAsset) {
    return asset.palette;
  }
  if (choice->source == ScratchPreviewPaletteSource::kGrayscale) {
    auto gray = DefaultPalette(asset.bpp);
    gray[0] = 0;
    return gray;
  }
  if (choice->source == ScratchPreviewPaletteSource::kSourceContext) {
    if (state_) {
      if (const auto* target = state_->SourceTarget();
          target != nullptr && !target->palette.empty()) {
        std::array<uint16_t, 16> out{};
        for (size_t i = 1; i < target->palette.size() && i < 16; ++i) {
          out[i] = target->palette[i].snes();
        }
        return out;
      }
    }
    return asset.palette;
  }
  if (!state_ || !state_->game_data) {
    return asset.palette;
  }
  const auto* group =
      state_->game_data->palette_groups.get_group(choice->group);
  if (!group || group->empty()) {
    return asset.palette;
  }
  const int pal_idx =
      std::clamp(choice->palette_index, 0, static_cast<int>(group->size()) - 1);
  const auto& pal = group->palette_ref(pal_idx);
  if (pal.empty()) {
    return asset.palette;
  }
  const auto layout = internal::GetPaletteRowLayout(choice->group, pal.size());
  const int row_count =
      internal::GetPaletteRowCount(pal.size(), layout.colors_per_row);
  const int row = std::clamp(choice->row, 0, std::max(0, row_count - 1));
  const size_t row_start =
      static_cast<size_t>(row) * static_cast<size_t>(layout.colors_per_row) +
      (layout.has_explicit_transparent ? 1u : 0u);
  const int row_colors = std::max(
      1, layout.colors_per_row - (layout.has_explicit_transparent ? 1 : 0));

  std::array<uint16_t, 16> out{};
  out[0] = 0;
  if (layout.colors_per_row >= 15) {
    if (asset.bpp >= 4) {
      for (size_t i = 1; i < 16; ++i) {
        const size_t src = row_start + (i - 1);
        if (src >= pal.size())
          break;
        out[i] = pal[src].snes();
      }
    } else {
      const size_t half = choice->half_offset == 8 ? 8u : 0u;
      for (size_t i = 1; i < 8; ++i) {
        const size_t src = row_start + half + (i - 1);
        if (src >= pal.size())
          break;
        out[i] = pal[src].snes();
      }
    }
  } else {
    const size_t max_slots =
        std::min<size_t>(static_cast<size_t>(row_colors),
                         static_cast<size_t>((1 << asset.bpp) - 1));
    for (size_t i = 0; i < max_slots; ++i) {
      const size_t src = row_start + i;
      if (src >= pal.size())
        break;
      out[i + 1] = pal[src].snes();
    }
  }
  return out;
}

absl::Status GraphicsScratchView::ApplyPreviewPaletteToAsset(
    uint64_t asset_id) {
  RETURN_IF_ERROR(PrepareCommand());
  auto* asset = AssetById(asset_id);
  if (!asset) {
    return absl::FailedPreconditionError("Select a scratch asset first");
  }
  if (BindingFor(asset_id)) {
    return absl::FailedPreconditionError(
        "Custom manifest pages use their configured .pal palette");
  }
  const auto preview_pal = EffectivePaletteForAsset(*asset);
  if (asset->palette == preview_pal) {
    preview_palette_overrides_.erase(asset_id);
    return absl::OkStatus();
  }
  auto before = library_;
  asset->palette = preview_pal;
  preview_palette_overrides_.erase(asset_id);
  return Record(std::move(before), asset_id);
}

absl::Status GraphicsScratchView::Flush() {
  if (!dirty_)
    return absl::OkStatus();
  if (!load_ok_)
    return absl::FailedPreconditionError(
        "Existing scratch library was not loaded; it will not be replaced");
  if (stroke_)
    return absl::FailedPreconditionError(
        "Finish the graphics scratch stroke before saving");
  // Transient 4bpp preview drafts are session-only and never persisted.
  GraphicsScratchLibrary persisted = library_;
  persisted.assets.erase(
      std::remove_if(persisted.assets.begin(), persisted.assets.end(),
                     [&](const GraphicsScratchAsset& asset) {
                       return preview_bridge_assets_.contains(asset.id);
                     }),
      persisted.assets.end());
  {
    std::set<uint64_t> seen;
    for (const auto& asset : persisted.assets) {
      if (!seen.insert(asset.id).second) {
        return absl::FailedPreconditionError(
            "Scratch library has duplicate asset ids; it will not be saved");
      }
    }
  }
  const auto expected =
      existed_ ? std::optional<std::string>(loaded_bytes_) : std::nullopt;
  ASSIGN_OR_RETURN(loaded_bytes_, graphics_scratch_storage::SaveLibrary(
                                      path_, persisted, expected));
  existed_ = true;
  dirty_ = false;
  // Keep dirty marks for drafts that were not saved; clean previews stay clean.
  std::set<uint64_t> kept_dirty;
  for (const uint64_t id : dirty_asset_ids_) {
    if (preview_bridge_assets_.contains(id))
      kept_dirty.insert(id);
  }
  dirty_asset_ids_ = std::move(kept_dirty);
  return absl::OkStatus();
}

void GraphicsScratchView::DrawReservedTiles(uint64_t id, ImDrawList* draw,
                                            ImVec2 origin, float zoom) const {
  const auto* binding = BindingFor(id);
  if (binding && binding->editable_tiles != UINT64_MAX) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    const auto shade = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.surface.WithAlpha(0.6f)));
    const auto stroke = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.text_secondary.WithAlpha(0.5f)));
    for (int tile = 0; tile < 64; ++tile) {
      if (binding->editable_tiles & (uint64_t{1} << tile))
        continue;
      ImVec2 tl(origin.x + (tile % 16) * 8 * zoom,
                origin.y + (tile / 16) * 8 * zoom);
      ImVec2 br(tl.x + 8 * zoom, tl.y + 8 * zoom);
      draw->AddRectFilled(tl, br, shade);
      draw->AddLine(tl, br, stroke);
    }
  }
}

absl::StatusOr<uint64_t> GraphicsScratchView::CreateCharacterDraft(
    GraphicsScratchAsset asset) {
  return CreateDetachedDraft(std::move(asset), "Character proposal draft");
}

absl::StatusOr<uint64_t> GraphicsScratchView::CreateDetachedDraft(
    GraphicsScratchAsset asset, std::string source) {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  asset.source_path.clear();
  asset.source_offset = 0;
  asset.original_chunk.clear();
  asset.source = std::move(source);
  auto before = library_;
  RETURN_IF_ERROR(library_.Add(std::move(asset)));
  selected_id_ = library_.assets.back().id;
  SyncRenameBuffer();
  RETURN_IF_ERROR(Record(std::move(before), selected_id_));
  return selected_id_;
}

absl::Status GraphicsScratchView::ReplaceCharacterDraft(
    uint64_t id, std::vector<uint8_t> pixels) {
  auto* asset = AssetById(id);
  if (!asset || !asset->source_path.empty() || BindingFor(id) ||
      pixels.size() != asset->pixels.size() || stroke_)
    return absl::FailedPreconditionError(
        "Finish the character brush stroke before refreshing the offer");
  if (asset->pixels == pixels)
    return absl::OkStatus();
  auto before = library_;
  asset->pixels = std::move(pixels);
  return Record(std::move(before), id);
}

bool GraphicsScratchView::HasIndependentPendingChanges() const {
  if (dirty_ || stroke_ || pending_sync_)
    return true;
  for (const auto& [id, binding] : custom_bindings_)
    if (!character_pages_.contains(id) &&
        (failed_sync_asset_ids_.contains(id) || HasUnsyncedCustomChanges(id)))
      return true;
  return false;
}
absl::Status GraphicsScratchView::SaveProjectPages(
    const std::function<absl::Status()>& save_project) {
  if (pending_sync_ &&
      character_pages_.contains(pending_sync_->scratch_asset_id))
    RETURN_IF_ERROR(WaitForSync());
  // Check every original range before publishing the first page. A later
  // converter failure restores already-published pages through the same
  // source converter, preserving the accepted pixels for a retry.
  std::vector<std::pair<uint64_t, std::vector<uint8_t>>> originals;
  auto source_pages = character_pages_;
  source_pages.insert(project_source_pages_.begin(),
                      project_source_pages_.end());
  for (auto id : source_pages) {
    if (!HasUnsyncedCustomChanges(id))
      continue;
    const auto* a = AssetById(id);
    ASSIGN_OR_RETURN(auto disk, graphics_scratch_storage::ReadVerifiedBinRange(
                                    a->source_path, a->source_offset,
                                    a->original_chunk.size()));
    if (disk != a->original_chunk)
      return absl::FailedPreconditionError(
          "Source artwork changed on disk before Save: " + a->name);
    ASSIGN_OR_RETURN(auto original,
                     DecodeScratchBin(disk, a->bpp, a->name, a->source_path,
                                      a->source_offset));
    originals.emplace_back(id, std::move(original.pixels));
  }
  auto publish = [this](uint64_t id) -> absl::Status {
    if (IsProjectSourcePage(id))
      return ExportAssetBin(id, AssetById(id)->source_path);
    RETURN_IF_ERROR(SaveAndSyncAsset(id));
    return WaitForSync();
  };
  size_t published = 0;
  absl::Status status;
  while (published < originals.size()) {
    status = publish(originals[published].first);
    if (!status.ok()) {
      // The converter may have committed its BIN before a scratch-library
      // flush failed. Include that page when its new baseline is recorded.
      if (!HasUnsyncedCustomChanges(originals[published].first))
        ++published;
      break;
    }
    ++published;
  }
  if (status.ok())
    status = Flush();
  if (status.ok() && save_project)
    status = save_project();
  if (!status.ok()) {
    std::string rollback_error;
    while (published > 0) {
      auto& [id, old] = originals[--published];
      auto* a = AssetById(id);
      auto accepted = a->pixels;
      a->pixels = std::move(old);
      auto restored = publish(id);
      a = AssetById(id);
      a->pixels = std::move(accepted);
      dirty_ = true;
      dirty_asset_ids_.insert(id);
      if (!restored.ok())
        absl::StrAppend(&rollback_error, " ", restored.message());
    }
    auto flushed = Flush();
    if (!flushed.ok())
      absl::StrAppend(&rollback_error, " ", flushed.message());
    if (!rollback_error.empty())
      return absl::AbortedError(
          absl::StrCat(status.message(),
                       ". Could not finish restoring an earlier source page:",
                       rollback_error));
  }
  return status;
}

absl::Status GraphicsScratchView::ApplyCharacterPixels(
    uint64_t id, const std::vector<core::ActorPixel>& pixels) {
  auto* asset = AssetById(id);
  if (!asset || !BindingFor(id) || stroke_ || pending_sync_)
    return absl::FailedPreconditionError(
        "Finish editing the bound character page first");
  if (!character_pages_.contains(id) && HasUnsyncedCustomChanges(id))
    return absl::FailedPreconditionError(
        "Finish the existing edit to this source page before accepting the "
        "character artwork");
  for (const auto& p : pixels) {
    if (p.x < 0 || p.x >= 128 || p.y < 0 || p.y >= 32 ||
        !IsColorAllowedForAsset(id, p.after))
      return absl::InvalidArgumentError(
          "Pixel is outside this character's palette or page");
    if (asset->pixels[p.y * 128 + p.x] != p.before)
      return absl::FailedPreconditionError(
          "Artwork changed at an offered pixel");
  }
  auto before = library_;
  for (const auto& p : pixels)
    asset->pixels[p.y * 128 + p.x] = p.after;
  character_pages_.insert(id);
  return Record(std::move(before), id);
}

absl::Status GraphicsScratchView::CopyTileFrom(uint64_t source_id,
                                               int source_tile,
                                               int target_tile) {
  RETURN_IF_ERROR(PrepareCommand());
  auto* target = Selected();
  const auto* source = AssetById(source_id);
  if (!source || !target || source_tile < 0 || target_tile < 0 ||
      source_tile >= source->TileCount() || target_tile >= target->TileCount())
    return absl::InvalidArgumentError("Select a source and destination tile");
  if (IsAssetSyncing(target->id))
    return absl::FailedPreconditionError("Wait for the page sync to finish");
  const int sx = 8 * (source_tile % 16), sy = 8 * (source_tile / 16);
  const int tx = 8 * (target_tile % 16), ty = 8 * (target_tile / 16);
  std::array<uint8_t, 64> pixels;
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) {
      auto color = source->pixels[(sy + y) * 128 + sx + x];
      if (!CanEditPixel(target->id, tx + x, ty + y) ||
          color >= (1 << target->bpp) || !IsColorAllowedForSelected(color))
        return absl::FailedPreconditionError(
            "Destination tile or palette index is reserved");
      pixels[y * 8 + x] = color;
    }
  auto before = library_;
  bool changed = false;
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) {
      auto& dest = target->pixels[(ty + y) * 128 + tx + x];
      changed |= dest != pixels[y * 8 + x];
      dest = pixels[y * 8 + x];
    }
  return changed ? Record(std::move(before), target->id) : absl::OkStatus();
}

absl::Status GraphicsScratchView::PaintSelectedPixel(int x, int y,
                                                     int color_index) {
  auto* asset = Selected();
  if (!asset) {
    return absl::FailedPreconditionError("No scratch asset selected");
  }
  if (!CanEditPixel(asset->id, x, y)) {
    return absl::OutOfRangeError("Pixel is outside the editable source tiles");
  }
  if (color_index < 0 || color_index >= (1 << asset->bpp)) {
    return absl::InvalidArgumentError("Color index exceeds asset bit depth");
  }
  if (!IsColorAllowedForSelected(color_index)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Palette index %d is forbidden by this asset's "
                        "palette guardrail",
                        color_index));
  }
  auto& pixel = asset->pixels[static_cast<size_t>(y) * 128 + x];
  if (pixel == static_cast<uint8_t>(color_index)) {
    return absl::OkStatus();
  }
  auto before = library_;
  pixel = static_cast<uint8_t>(color_index);
  return Record(std::move(before), asset->id);
}

absl::Status GraphicsScratchView::BeginExternalStroke(uint64_t asset_id) {
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  auto* asset = AssetById(asset_id);
  if (!asset)
    return absl::NotFoundError("Scratch asset is no longer available");
  if (stroke_) {
    if (external_stroke_active_ && stroke_asset_id_ == asset_id)
      return absl::OkStatus();
    EndExternalStroke();
  }
  selected_id_ = asset_id;
  SyncRenameBuffer();
  stroke_ = library_;
  stroke_asset_id_ = asset_id;
  stroke_had_dirty_asset_ = dirty_asset_ids_.contains(asset_id);
  stroke_extra_assets_.clear();
  external_stroke_active_ = true;
  return absl::OkStatus();
}

absl::Status GraphicsScratchView::WriteExternalStrokePixel(uint64_t asset_id,
                                                           int x, int y,
                                                           int color_index) {
  if (!stroke_ || !external_stroke_active_)
    return absl::FailedPreconditionError("No scratch stroke is open");
  auto* asset = AssetById(asset_id);
  if (!asset)
    return absl::NotFoundError("Scratch asset is no longer available");
  if (!CanEditPixel(asset_id, x, y))
    return absl::OutOfRangeError("Pixel is outside the editable source tiles");
  if (color_index < 0 || color_index >= (1 << asset->bpp))
    return absl::InvalidArgumentError("Color index exceeds asset bit depth");
  if (!IsColorAllowedForAsset(asset_id, color_index)) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Palette index %d is forbidden by this asset's "
                        "palette guardrail",
                        color_index));
  }
  auto& pixel = asset->pixels[static_cast<size_t>(y) * 128 + x];
  if (pixel == static_cast<uint8_t>(color_index))
    return absl::OkStatus();
  if (asset_id != stroke_asset_id_) {
    stroke_extra_assets_.try_emplace(asset_id,
                                     dirty_asset_ids_.contains(asset_id));
  }
  pixel = static_cast<uint8_t>(color_index);
  NotifyAssetPixelsMutated(asset_id);
  return absl::OkStatus();
}

void GraphicsScratchView::NotifyAssetPixelsMutated(uint64_t asset_id) {
  dirty_asset_ids_.insert(asset_id);
  ++revision_;
  if (on_asset_mutated_) {
    on_asset_mutated_(asset_id);
  }
}

void GraphicsScratchView::EndExternalStroke() {
  if (!stroke_ || !external_stroke_active_)
    return;
  auto before = std::move(*stroke_);
  const uint64_t asset_id = stroke_asset_id_;
  stroke_.reset();
  stroke_asset_id_ = 0;
  external_stroke_active_ = false;
  stroke_had_dirty_asset_ = false;
  const auto extra_assets = std::move(stroke_extra_assets_);
  stroke_extra_assets_.clear();
  const auto unchanged = [&](uint64_t id) {
    const GraphicsScratchAsset* prev = nullptr;
    for (const auto& entry : before.assets)
      if (entry.id == id)
        prev = &entry;
    const auto* curr = AssetById(id);
    return prev && curr && prev->pixels == curr->pixels &&
           prev->palette == curr->palette;
  };
  std::vector<uint64_t> changed;
  if (!unchanged(asset_id))
    changed.push_back(asset_id);
  for (const auto& [id, was_dirty] : extra_assets) {
    if (!unchanged(id))
      changed.push_back(id);
  }
  if (changed.empty())
    return;
  const uint64_t first = changed.front();
  changed.erase(changed.begin());
  Record(std::move(before), first, std::move(changed)).IgnoreError();
}

absl::Status GraphicsScratchView::Record(GraphicsScratchLibrary before,
                                         uint64_t modified_asset_id,
                                         std::vector<uint64_t> also_modified) {
  const bool transient_preview =
      modified_asset_id != 0 &&
      preview_bridge_assets_.contains(modified_asset_id);
  if (!transient_preview) {
    dirty_ = true;
  }
  if (modified_asset_id != 0)
    dirty_asset_ids_.insert(modified_asset_id);
  dirty_asset_ids_.insert(also_modified.begin(), also_modified.end());
  ++revision_;
  history_->Push(std::make_unique<LibraryEdit>(
      this, std::move(before), library_, modified_asset_id, also_modified));
  if (modified_asset_id != 0 && on_asset_mutated_) {
    on_asset_mutated_(modified_asset_id);
  }
  for (const uint64_t id : also_modified) {
    if (on_asset_mutated_)
      on_asset_mutated_(id);
  }
  if (transient_preview) {
    return absl::OkStatus();
  }
  const auto status = Flush();
  SetStatus(status);
  return status;
}

void GraphicsScratchView::FinishGesture() {
  if (!stroke_ || external_stroke_active_ ||
      ImGui::IsMouseDown(ImGuiMouseButton_Left))
    return;
  auto before = std::move(*stroke_);
  const uint64_t asset_id = stroke_asset_id_;
  stroke_.reset();
  stroke_asset_id_ = 0;
  stroke_had_dirty_asset_ = false;
  Record(std::move(before), asset_id);
}

absl::Status GraphicsScratchView::PrepareCommand() {
  if (external_stroke_active_)
    EndExternalStroke();
  FinishGesture();
  if (stroke_)
    return absl::FailedPreconditionError(
        "Finish the scratch stroke before changing assets");
  return absl::OkStatus();
}

void GraphicsScratchView::RefreshPublishedBaselines() {
  for (auto& asset : library_.assets) {
    const auto found = published_chunks_.find(
        {asset.source_path, asset.source_offset, asset.bpp});
    if (found != published_chunks_.end())
      asset.original_chunk = found->second;
  }
}

bool GraphicsScratchView::HasUnsyncedCustomChanges(uint64_t asset_id) const {
  if (!IsProjectSourcePage(asset_id) && !BindingFor(asset_id)) {
    return false;
  }
  const auto* asset = AssetById(asset_id);
  if (!asset) {
    return false;
  }
  if (asset->original_chunk.empty()) {
    return true;
  }
  const auto encoded = EncodeScratchBin(*asset);
  return !encoded.ok() || *encoded != asset->original_chunk;
}

bool GraphicsScratchView::HasAnyUnsyncedCustomChanges() const {
  for (auto id : project_source_pages_)
    if (HasUnsyncedCustomChanges(id))
      return true;
  for (const auto& [asset_id, binding] : custom_bindings_) {
    (void)binding;
    if (HasUnsyncedCustomChanges(asset_id)) {
      return true;
    }
  }
  return false;
}

absl::Status GraphicsScratchView::CaptureSheet() {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  auto* store = ActiveSheetStore(*state_);
  if (!store)
    return absl::FailedPreconditionError(
        "Load graphics in this ROM session first");
  GraphicsScratchAsset asset;
  asset.name = (asset_name_.empty() || asset_name_ == "Untitled sheet")
                   ? absl::StrFormat("Sheet $%02X", state_->current_sheet_id)
                   : asset_name_;
  asset.bpp = bpp_;
  const auto pixels = store->Sheet(state_->current_sheet_id);
  asset.pixels.assign(pixels.begin(), pixels.end());
  asset.source = absl::StrFormat("Sheet $%02X (%d)", state_->current_sheet_id,
                                 state_->current_sheet_id);
  asset.palette = DefaultPalette(asset.bpp);
  const auto& bitmap = gfx::Arena::Get().gfx_sheets()[state_->current_sheet_id];
  bool palette_captured = false;
  if (const auto* target = state_->SourceTarget()) {
    for (size_t i = 0; i < target->palette.size() && i < 16; ++i)
      asset.palette[i] = target->palette[i].snes();
    palette_captured = !target->palette.empty();
  }
  if (!palette_captured && state_->game_data != nullptr) {
    const auto* preview_sel = state_->PreviewPalette(state_->current_sheet_id);
    if (!preview_sel && state_->browser_palette.has_value()) {
      preview_sel = &*state_->browser_palette;
    }
    if (preview_sel) {
      if (const auto resolved =
              ResolveGraphicsPreviewPalette(*state_->game_data, *preview_sel);
          resolved.ok()) {
        for (size_t i = 0; i < resolved->colors.size() && i < 16; ++i) {
          asset.palette[i] = resolved->colors[i].snes();
        }
        palette_captured = true;
      }
    }
  }
  if (!palette_captured) {
    if (const auto* colors = platform::GetSurfacePalette(bitmap.surface())) {
      for (int i = 0; i < colors->ncolors && i < 8; ++i) {
        const auto& c = colors->colors[i];
        asset.palette[i] = (c.r >> 3) | ((c.g >> 3) << 5) | ((c.b >> 3) << 10);
      }
    }
  }
  auto before = library_;
  auto status = library_.Add(std::move(asset));
  if (!status.ok())
    return status;
  selected_id_ = library_.assets.back().id;
  SyncRenameBuffer();
  return Record(std::move(before), selected_id_);
}

absl::Status GraphicsScratchView::CreateBlankAsset(
    const std::string& name, int bpp, const std::array<uint16_t, 16>& palette,
    const std::string& source) {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  GraphicsScratchAsset asset;
  asset.name = name.empty() ? "Untitled sheet" : name;
  asset.bpp = std::clamp(bpp, 2, 4);
  asset.source = source;
  asset.palette = palette;
  auto before = library_;
  RETURN_IF_ERROR(library_.Add(std::move(asset)));
  selected_id_ = library_.assets.back().id;
  SyncRenameBuffer();
  return Record(std::move(before), selected_id_);
}

absl::Status GraphicsScratchView::DuplicateSelected() {
  RETURN_IF_ERROR(PrepareCommand());
  const auto* asset = Selected();
  if (!asset)
    return absl::FailedPreconditionError("Select a scratch asset first");
  auto before = library_;
  auto copy = *asset;
  copy.name = MakeUniqueCopyName(library_, asset->name);
  copy.source_path.clear();
  copy.source_offset = 0;
  copy.original_chunk.clear();
  RETURN_IF_ERROR(library_.Add(std::move(copy)));
  selected_id_ = library_.assets.back().id;
  SyncRenameBuffer();
  return Record(std::move(before), selected_id_);
}

absl::Status GraphicsScratchView::RenameSelected(const std::string& new_name) {
  RETURN_IF_ERROR(PrepareCommand());
  auto* asset = Selected();
  if (!asset)
    return absl::FailedPreconditionError("Select a scratch asset first");
  auto candidate = *asset;
  candidate.name = new_name;
  RETURN_IF_ERROR(candidate.Validate());
  if (asset->name == new_name)
    return absl::OkStatus();
  auto before = library_;
  asset->name = new_name;
  rename_buffer_ = new_name;
  return Record(std::move(before), asset->id);
}

absl::Status GraphicsScratchView::PickReplacementPage(uint64_t id) {
  const auto path = util::FileDialogWrapper::ShowOpenFileDialog(
      {{{"Indexed PNG or planar BIN", "png,bin"}}});
  return path.empty() ? absl::OkStatus() : ReplaceCustomPage(id, path);
}

absl::Status GraphicsScratchView::ReplaceCustomPage(uint64_t id,
                                                    const std::string& path) {
  RETURN_IF_ERROR(PrepareCommand());
  auto* asset = AssetById(id);
  if (!asset || !BindingFor(asset->id) || pending_sync_)
    return absl::FailedPreconditionError(
        "Select a source-bound page and finish its sync first");
  ASSIGN_OR_RETURN(const auto bytes, util::ReadBinaryFile(path));
  std::vector<uint8_t> pixels;
  if (absl::EndsWithIgnoreCase(path, ".png")) {
    int width, height;
    if (!util::ReadPngHeaderSize(bytes, width, height) || width != 128 ||
        height != 32)
      return absl::InvalidArgumentError(
          "Use a 128 x 32 indexed PNG for one page");
    ASSIGN_OR_RETURN(auto image, util::DecodePng(bytes));
    if (!image.indexed)
      return absl::InvalidArgumentError(
          "Use an indexed PNG to retain the game's color numbers");
    pixels = std::move(image.indices);
  } else if (absl::EndsWithIgnoreCase(path, ".bin")) {
    ASSIGN_OR_RETURN(auto image,
                     DecodeScratchBin(bytes, asset->bpp, asset->name));
    pixels = std::move(image.pixels);
  } else {
    return absl::InvalidArgumentError("Choose a .png or .bin page");
  }
  for (auto color : pixels) {
    if (!IsColorAllowedForAsset(asset->id, color))
      return absl::InvalidArgumentError(absl::StrFormat(
          "Color index %d is outside this page's allowed palette", color));
  }
  RETURN_IF_ERROR(CheckReservedTiles(BindingFor(asset->id)->editable_tiles,
                                     asset->pixels, pixels));
  if (pixels == asset->pixels)
    return absl::OkStatus();
  auto before = library_;
  asset->pixels = std::move(pixels);
  return Record(std::move(before), asset->id);
}

absl::Status GraphicsScratchView::ImportBin(const std::string& path, int bpp,
                                            size_t offset,
                                            const gfx::SnesPalette& palette) {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  ASSIGN_OR_RETURN(auto imported, graphics_scratch_storage::ImportBin(
                                      path, bpp, offset, asset_name_));
  auto* asset = &imported;
  asset->palette = DefaultPalette(asset->bpp);
  for (size_t i = 0; i < palette.size() && i < 16; ++i)
    asset->palette[i] = palette[i].snes();
  auto before = library_;
  auto status = library_.Add(std::move(*asset));
  if (!status.ok())
    return status;
  selected_id_ = library_.assets.back().id;
  SyncRenameBuffer();
  return Record(std::move(before), selected_id_);
}

absl::Status GraphicsScratchView::OpenProjectSourcePage(
    const std::string& path, int bpp, size_t offset,
    const gfx::SnesPalette& palette) {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  ASSIGN_OR_RETURN(
      auto imported,
      graphics_scratch_storage::ImportBin(
          path, bpp, offset, std::filesystem::path(path).filename().string(),
          /*allow_short_page=*/true));
  imported.palette = DefaultPalette(bpp);
  for (size_t i = 0; i < std::min<size_t>(16, palette.size()); ++i)
    imported.palette[i] = palette[i].snes();
  // A second visit resumes the user's draft. A clean page can instead refresh
  // its source baseline after a concurrent edit or external rebuild.
  for (auto& existing : library_.assets) {
    if (existing.source_path != imported.source_path ||
        existing.source_offset != offset || existing.bpp != bpp ||
        BindingFor(existing.id))
      continue;
    const bool source_changed =
        existing.original_chunk != imported.original_chunk;
    if (source_changed) {
      ASSIGN_OR_RETURN(auto working, EncodeScratchBin(existing));
      if (working != existing.original_chunk)
        return absl::AbortedError(
            "The source changed while this page had edits. Export the draft or "
            "undo it before reopening.");
    }
    selected_id_ = existing.id;
    project_source_pages_.insert(selected_id_);
    SyncRenameBuffer();
    if (!source_changed && existing.palette == imported.palette)
      return absl::OkStatus();
    auto before = library_;
    if (source_changed) {
      imported.id = existing.id;
      existing = std::move(imported);
      published_chunks_[{existing.source_path, existing.source_offset,
                         existing.bpp}] = existing.original_chunk;
    } else {
      existing.palette = imported.palette;
    }
    return Record(std::move(before), selected_id_);
  }
  auto before = library_;
  RETURN_IF_ERROR(library_.Add(std::move(imported)));
  selected_id_ = library_.assets.back().id;
  project_source_pages_.insert(selected_id_);
  SyncRenameBuffer();
  return Record(std::move(before), selected_id_);
}

absl::Status GraphicsScratchView::OpenCustomSheetPage(
    const core::CustomGfxManifest& manifest, const core::CustomGfxAsset& asset,
    size_t page_index) {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  if (page_index >= asset.pages.size())
    return absl::OutOfRangeError("Custom sheet page index out of range");
  const auto& page = asset.pages[page_index];
  ASSIGN_OR_RETURN(
      const auto bin_path,
      core::ResolveCustomGfxAssetPath(std::filesystem::path(manifest.code_root),
                                      asset.yaze_4bpp_bin));
  ASSIGN_OR_RETURN(const std::string sync_cmd,
                   core::BuildCustomGfxSyncCommand(manifest, asset));

  std::optional<std::array<uint16_t, 16>> loaded_palette;
  const bool has_palette_config =
      !asset.yaze_pal.empty() ||
      (!page.palette_key.empty() && page.palette_key != "primary" &&
       asset.companion_pals.contains(page.palette_key));
  if (has_palette_config) {
    ASSIGN_OR_RETURN(const auto pal_path,
                     core::ResolveCustomGfxPalettePath(manifest, asset, page));
    ASSIGN_OR_RETURN(loaded_palette, core::LoadBgr555PaletteFile(pal_path));
  }

  std::string display_name = absl::StrFormat("%s [%s]", asset.label, page.hex);
  if (display_name.size() > 256) {
    display_name.resize(256);
  }
  ASSIGN_OR_RETURN(auto imported,
                   graphics_scratch_storage::ImportBin(
                       bin_path.string(), asset.bpp,
                       static_cast<size_t>(page.offset), display_name));
  imported.palette = DefaultPalette(imported.bpp);
  if (loaded_palette) {
    imported.palette = *loaded_palette;
  }

  CustomSheetBinding binding;
  binding.asset_id = asset.id;
  binding.asset_label = asset.label;
  binding.page_label = page.label;
  if (!page.graphics_owner.empty())
    absl::StrAppend(&binding.page_label,
                    " (graphics source: ", page.graphics_owner, ")");
  binding.editable_tiles = page.editable_tiles;
  binding.oosg_global_sheet = page.oosg_global_sheet;
  binding.page_hex = page.hex;
  binding.page_index = page_index;
  binding.page_count = asset.pages.size();
  binding.palette_label = asset.palette_label;
  binding.bin_path = imported.source_path;
  binding.page_offset = imported.source_offset;
  binding.allowed_index_mask = asset.allowed_index_mask;
  binding.sync_command = sync_cmd;
  binding.sync_working_dir = manifest.code_root;

  // Reuse an existing scratch entry when it already matches the same on-disk
  // chunk so browsing pages does not spam duplicate scratch entries.
  for (auto& existing : library_.assets) {
    if (existing.source_path == imported.source_path &&
        existing.source_offset == imported.source_offset &&
        existing.bpp == imported.bpp &&
        existing.original_chunk == imported.original_chunk) {
      selected_id_ = existing.id;
      SyncRenameBuffer();
      custom_bindings_[existing.id] = std::move(binding);
      if (loaded_palette && existing.palette != *loaded_palette) {
        auto before = library_;
        existing.palette = *loaded_palette;
        RETURN_IF_ERROR(Record(std::move(before), existing.id));
      }
      EnsureSelectedColorAllowed(existing);
      return absl::OkStatus();
    }
  }

  auto before = library_;
  RETURN_IF_ERROR(library_.Add(std::move(imported)));
  selected_id_ = library_.assets.back().id;
  SyncRenameBuffer();
  custom_bindings_[selected_id_] = std::move(binding);
  EnsureSelectedColorAllowed(library_.assets.back());
  return Record(std::move(before), selected_id_);
}

absl::StatusOr<uint64_t> GraphicsScratchView::OpenPreviewTargetAsset(
    const PreviewIdentity& identity, const std::string& name,
    uint16_t tile_index, const std::array<uint8_t, 64>& tile_pixels,
    const gfx::SnesPalette& palette, PreviewOpenState* open_state) {
  if (open_state != nullptr)
    *open_state = PreviewOpenState::kSeeded;
  RETURN_IF_ERROR(PrepareCommand());
  // A library that failed to load is never treated as valid, so previews are
  // refused too instead of silently replacing the unreadable file later.
  if (!load_ok_) {
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  }
  const uint16_t clamped_tile = static_cast<uint16_t>(tile_index % 64);
  const int tile_x = (clamped_tile % 16) * 8;
  const int tile_y = (clamped_tile / 16) * 8;

  std::array<uint16_t, 16> words = DefaultPalette(4);
  for (size_t i = 0; i < palette.size() && i < 16; ++i) {
    words[i] = palette[i].snes();
  }

  std::array<uint8_t, 64> source_tile{};
  for (size_t i = 0; i < source_tile.size(); ++i) {
    source_tile[i] = static_cast<uint8_t>(tile_pixels[i] & 0x0F);
  }

  auto ensure_surface = [&](GraphicsScratchAsset& asset) {
    asset.bpp = 4;
    if (asset.pixels.size() != 128 * 32) {
      asset.pixels.assign(128 * 32, 0);
    }
  };
  auto read_tile = [&](const GraphicsScratchAsset& asset) {
    std::array<uint8_t, 64> out{};
    if (asset.pixels.size() != 128 * 32)
      return out;
    for (int py = 0; py < 8; ++py) {
      for (int px = 0; px < 8; ++px) {
        out[static_cast<size_t>(py) * 8 + px] =
            asset.pixels[static_cast<size_t>(tile_y + py) * 128 + tile_x + px];
      }
    }
    return out;
  };
  auto write_tile = [&](GraphicsScratchAsset& asset,
                        const std::array<uint8_t, 64>& tile) {
    ensure_surface(asset);
    for (int py = 0; py < 8; ++py) {
      for (int px = 0; px < 8; ++px) {
        asset.pixels[static_cast<size_t>(tile_y + py) * 128 + tile_x + px] =
            tile[static_cast<size_t>(py) * 8 + px];
      }
    }
  };
  auto is_blank = [](const std::array<uint8_t, 64>& tile) {
    return std::all_of(tile.begin(), tile.end(),
                       [](uint8_t v) { return v == 0; });
  };

  // Reuse only an asset bound to the same numeric source identity.
  for (auto& existing : library_.assets) {
    if (!preview_bridge_assets_.contains(existing.id))
      continue;
    const auto binding_it = preview_bindings_.find(existing.id);
    if (binding_it == preview_bindings_.end() ||
        !(binding_it->second.identity == identity)) {
      continue;
    }
    auto& seeded = binding_it->second.seeded;
    ensure_surface(existing);
    // Same source: its palette may follow the source.
    existing.palette = words;
    const auto draft = read_tile(existing);
    const auto seed_it = seeded.find(clamped_tile);
    PreviewOpenState result = PreviewOpenState::kRefreshed;
    if (seed_it == seeded.end()) {
      if (draft == source_tile || is_blank(draft)) {
        write_tile(existing, source_tile);
        seeded[clamped_tile] = source_tile;
        result = draft == source_tile ? PreviewOpenState::kRefreshed
                                      : PreviewOpenState::kSeeded;
      } else {
        // Painted before this tile was ever synced with the source.
        result = PreviewOpenState::kConflict;
      }
    } else if (draft == seed_it->second && draft != source_tile &&
               dirty_asset_ids_.contains(existing.id)) {
      // A palette-only reopen can supply pixels from before the last stroke.
      // Preserve the draft and never publish over a conflicting source here.
      result = PreviewOpenState::kConflict;
    } else if (draft == seed_it->second) {
      write_tile(existing, source_tile);  // Clean draft follows the source.
      seed_it->second = source_tile;
    } else if (draft == source_tile) {
      seed_it->second = source_tile;  // Draft already reached the source.
    } else if (source_tile == seed_it->second) {
      result = PreviewOpenState::kDraftKept;  // Draft ahead; owner re-sends.
    } else {
      result = PreviewOpenState::kConflict;  // Both sides changed.
    }
    if (open_state != nullptr)
      *open_state = result;
    selected_id_ = existing.id;
    SyncRenameBuffer();
    ++revision_;
    return existing.id;
  }

  GraphicsScratchAsset asset;
  asset.name = name.empty() ? "4bpp Preview" : name;
  asset.bpp = 4;
  asset.palette = words;
  asset.source = "Project Graphics Preview";
  write_tile(asset, source_tile);
  RETURN_IF_ERROR(library_.Add(std::move(asset)));
  const uint64_t new_id = library_.assets.back().id;
  preview_bridge_assets_.insert(new_id);
  PreviewBinding binding;
  binding.identity = identity;
  binding.seeded[clamped_tile] = source_tile;
  preview_bindings_[new_id] = std::move(binding);
  selected_id_ = new_id;
  SyncRenameBuffer();
  ++revision_;
  return new_id;
}

absl::Status GraphicsScratchView::SaveAndSyncSelected() {
  return SaveAndSyncAsset(selected_id_);
}

absl::Status GraphicsScratchView::SaveAndSyncAsset(uint64_t asset_id) {
  PollSync().IgnoreError();
  RETURN_IF_ERROR(PrepareCommand());
  const auto* asset = AssetById(asset_id);
  if (!asset) {
    return absl::FailedPreconditionError("Select a scratch asset first");
  }
  const auto* binding = BindingFor(asset->id);
  if (!binding) {
    return absl::FailedPreconditionError(
        "Selected scratch asset is not linked to a custom graphics manifest "
        "entry");
  }
  if (sync_task_.GetSnapshot().running || pending_sync_.has_value()) {
    return absl::FailedPreconditionError(
        "A repository sync command is already running");
  }
  if (binding->editable_tiles != UINT64_MAX) {
    ASSIGN_OR_RETURN(
        const auto baseline,
        DecodeScratchBin(asset->original_chunk, asset->bpp, asset->name));
    RETURN_IF_ERROR(CheckReservedTiles(binding->editable_tiles, baseline.pixels,
                                       asset->pixels));
  }
  for (size_t i = 0; i < asset->pixels.size(); ++i) {
    if (!core::IsCustomGfxIndexAllowed(binding->allowed_index_mask,
                                       asset->pixels[i])) {
      const auto err = absl::FailedPreconditionError(absl::StrFormat(
          "Pixel (%zu, %zu) uses forbidden palette index %u; fix before "
          "syncing",
          i % 128, i / 128, static_cast<unsigned>(asset->pixels[i])));
      sync_error_ = std::string(err.message());
      failed_sync_asset_ids_.insert(asset_id);
      return err;
    }
  }

  SpecPublishCallback finish_spec_update;
  if (binding->oosg_global_sheet) {
    if (!spec_publish_guard_)
      return absl::FailedPreconditionError(
          "Open the owning project to update this global graphics sheet");
    ASSIGN_OR_RETURN(finish_spec_update,
                     spec_publish_guard_(*binding->oosg_global_sheet));
  }
  auto staged_or = graphics_scratch_storage::StageCustomBinUpdate(
      *asset, binding->bin_path, path_, export_validator_);
  if (!staged_or.ok()) {
    sync_error_ = std::string(staged_or.status().message());
    failed_sync_asset_ids_.insert(asset_id);
    return staged_or.status();
  }

  PendingSyncState pending;
  pending.finish_spec_update = std::move(finish_spec_update);
  pending.scratch_asset_id = asset->id;
  pending.asset_id = binding->asset_id;
  pending.page_index = binding->page_index;
  pending.asset_label = binding->asset_label;
  pending.synced_pixels = asset->pixels;
  pending.bpp = asset->bpp;
  pending.source_path = asset->source_path;
  pending.source_offset = asset->source_offset;
  pending.staged_bin = std::move(*staged_or);

  const std::string sync_cmd = binding->sync_command;
  const std::string sync_dir = binding->sync_working_dir;
  sync_asset_label_ = pending.asset_label;
  sync_error_.clear();
  failed_sync_asset_ids_.erase(asset_id);
  pending_sync_ = std::move(pending);

  // The project's toolchain is selected before launching the editor.
  const absl::Status start_status = sync_task_.Start(
      sync_cmd, sync_dir, {}, BackgroundCommandLifetime::kContainedChildTree,
      BackgroundCommandShell::kNonLogin);
  if (!start_status.ok()) {
    const absl::Status rollback_status =
        graphics_scratch_storage::RollbackStagedBinUpdate(
            pending_sync_->staged_bin);
    pending_sync_.reset();
    failed_sync_asset_ids_.insert(asset_id);
    dirty_asset_ids_.insert(asset_id);
    sync_error_ = std::string(start_status.message());
    if (!rollback_status.ok()) {
      absl::StrAppend(&sync_error_,
                      " (rollback failed: ", rollback_status.message(), ")");
      return absl::Status(start_status.code(), sync_error_);
    }
    return start_status;
  }
  return absl::OkStatus();
}

absl::Status GraphicsScratchView::PollSync() {
  if (!pending_sync_.has_value()) {
    return sync_error_.empty() ? absl::OkStatus()
                               : absl::InternalError(sync_error_);
  }
  const auto snap = sync_task_.GetSnapshot();
  if (!snap.started) {
    return FinalizeFailedSync(absl::InternalError("Sync task failed to start"),
                              snap);
  }
  if (snap.running || !snap.finished) {
    return absl::OkStatus();
  }
  if (!snap.status.ok() || snap.exit_code != 0 || snap.cancel_requested) {
    absl::Status failure = snap.status;
    if (failure.ok()) {
      failure = snap.cancel_requested
                    ? absl::CancelledError("Repository sync canceled")
                    : absl::InternalError(absl::StrFormat(
                          "Sync failed with exit code %d", snap.exit_code));
    }
    return FinalizeFailedSync(failure, snap);
  }
  return FinalizeSucceededSync();
}

absl::Status GraphicsScratchView::WaitForSync() {
  const absl::Status wait_status = sync_task_.Wait();
  if (!pending_sync_.has_value()) {
    if (!wait_status.ok()) {
      return wait_status;
    }
    return sync_error_.empty() ? absl::OkStatus()
                               : absl::InternalError(sync_error_);
  }
  const absl::Status poll_status = PollSync();
  if (!poll_status.ok()) {
    return poll_status;
  }
  return wait_status;
}

absl::Status GraphicsScratchView::FinalizeSucceededSync() {
  if (!pending_sync_.has_value()) {
    return absl::OkStatus();
  }
  const PendingSyncState pending = std::move(*pending_sync_);
  pending_sync_.reset();

  const auto verified_chunk = graphics_scratch_storage::ReadVerifiedBinRange(
      pending.staged_bin.target_path, pending.staged_bin.source_offset,
      pending.staged_bin.published_chunk.size());
  if (!verified_chunk.ok()) {
    const absl::Status rb =
        graphics_scratch_storage::RollbackStagedBinUpdate(pending.staged_bin);
    if (AssetById(pending.scratch_asset_id) != nullptr) {
      failed_sync_asset_ids_.insert(pending.scratch_asset_id);
      dirty_asset_ids_.insert(pending.scratch_asset_id);
    }
    sync_error_ = std::string(verified_chunk.status().message());
    if (!rb.ok()) {
      absl::StrAppend(&sync_error_, " (rollback failed: ", rb.message(), ")");
    }
    const absl::Status err(verified_chunk.status().code(), sync_error_);
    SetStatus(err);
    return err;
  }

  // The writer has already committed source files. A pin conflict must never
  // roll back a successfully published sheet or discard the artist's draft.
  absl::Status spec_status;
  if (pending.finish_spec_update) {
    spec_status =
        pending.finish_spec_update(sync_task_.GetSnapshot().output_tail);
  }
  if (pending.staged_bin.same_source && !pending.source_path.empty()) {
    published_chunks_[{pending.source_path, pending.source_offset,
                       pending.bpp}] = pending.staged_bin.published_chunk;
    RefreshPublishedBaselines();
    dirty_ = true;
    const auto saved = Flush();
    if (!saved.ok()) {
      if (AssetById(pending.scratch_asset_id) != nullptr) {
        failed_sync_asset_ids_.insert(pending.scratch_asset_id);
        dirty_asset_ids_.insert(pending.scratch_asset_id);
      }
      sync_error_ = absl::StrFormat(
          "BIN synced, but saving scratch library failed: %s", saved.message());
      const absl::Status err(saved.code(), sync_error_);
      SetStatus(err);
      if (on_custom_sheet_saved_) {
        on_custom_sheet_saved_(pending.asset_id, pending.page_index);
      }
      return err;
    }
  } else {
    dirty_asset_ids_.erase(pending.scratch_asset_id);
  }

  failed_sync_asset_ids_.erase(pending.scratch_asset_id);
  if (const auto* asset = AssetById(pending.scratch_asset_id)) {
    if (asset->pixels != pending.synced_pixels) {
      dirty_asset_ids_.insert(pending.scratch_asset_id);
    }
  }
  sync_error_.clear();
  SetStatus(absl::OkStatus());
  if (on_custom_sheet_saved_) {
    on_custom_sheet_saved_(pending.asset_id, pending.page_index);
  }
  if (!spec_status.ok()) {
    sync_error_ =
        absl::StrCat("Sheet published, project graphics pin needs attention: ",
                     spec_status.message());
    SetStatus(absl::FailedPreconditionError(sync_error_));
    return spec_status;
  }
  return absl::OkStatus();
}

absl::Status GraphicsScratchView::FinalizeFailedSync(
    const absl::Status& failure, const BackgroundCommandTask::Snapshot& snap) {
  if (!pending_sync_.has_value()) {
    return failure;
  }
  const PendingSyncState pending = std::move(*pending_sync_);
  pending_sync_.reset();

  const absl::Status rollback_status =
      graphics_scratch_storage::RollbackStagedBinUpdate(pending.staged_bin);
  if (AssetById(pending.scratch_asset_id) != nullptr) {
    failed_sync_asset_ids_.insert(pending.scratch_asset_id);
    dirty_asset_ids_.insert(pending.scratch_asset_id);
  }

  std::string message(failure.message());
  if (message.empty()) {
    message =
        snap.cancel_requested
            ? "Repository sync canceled"
            : absl::StrFormat("Sync failed with exit code %d", snap.exit_code);
  }
  if (!rollback_status.ok()) {
    absl::StrAppend(&message, " (rollback failed: ", rollback_status.message(),
                    ")");
  }
  sync_error_ = message;
  const absl::Status result(
      failure.ok() ? absl::StatusCode::kInternal : failure.code(), sync_error_);
  SetStatus(result);
  return result;
}

absl::Status GraphicsScratchView::ApplyToSheet() {
  return ApplyAssetToSheet(selected_id_);
}

absl::Status GraphicsScratchView::ApplyAssetToSheet(uint64_t asset_id) {
  RETURN_IF_ERROR(PrepareCommand());
  const auto* asset = AssetById(asset_id);
  auto* store = ActiveSheetStore(*state_);
  if (!asset || !store)
    return absl::FailedPreconditionError(
        "Select a scratch asset and load session graphics first");
  if (zelda3::GetGfxSheetStorageKind(state_->current_sheet_id) ==
          zelda3::GfxSheetStorageKind::kCompressed2bpp ||
      std::any_of(asset->pixels.begin(), asset->pixels.end(),
                  [](uint8_t pixel) { return pixel > 7; }))
    return absl::FailedPreconditionError(
        "This ROM writer supports writable 3bpp sheets and indices 0-7; keep "
        "other assets as BIN files");
  if (apply_validator_) {
    const auto status = apply_validator_(state_->current_sheet_id);
    if (!status.ok())
      return status;
  }
  const auto current = store->Sheet(state_->current_sheet_id);
  auto pixels = asset->pixels;
  if (asset->TileCount() < 64) {
    for (int y = 0; y < 32; ++y)
      for (int x = 0; x < 128; ++x)
        if (!asset->ContainsPixel(x, y))
          pixels[y * 128 + x] = current[y * 128 + x];
  }
  auto diff = MakeSheetPixelDiff(state_->current_sheet_id, current, pixels);
  if (diff.empty())
    return absl::OkStatus();
  auto status = CommitSheetPixels(*state_, state_->current_sheet_id, pixels);
  if (!status.ok())
    return status;
  history_->Push(std::make_unique<GraphicsPixelEditAction>(
      state_, std::move(diff), "Apply graphics scratch asset"));
  return absl::OkStatus();
}

absl::Status GraphicsScratchView::ExportBin(const std::string& path) {
  return ExportAssetBin(selected_id_, path);
}

absl::Status GraphicsScratchView::ExportAssetBin(uint64_t asset_id,
                                                 const std::string& path) {
  RETURN_IF_ERROR(PrepareCommand());
  auto* asset = AssetById(asset_id);
  if (!asset)
    return absl::FailedPreconditionError("Select a scratch asset");
  ASSIGN_OR_RETURN(auto result, graphics_scratch_storage::ExportBin(
                                    *asset, path, path_, export_validator_));
  if (result.same_source) {
    ++source_revision_;
    published_chunks_[{asset->source_path, asset->source_offset, asset->bpp}] =
        std::move(result.published_chunk);
    RefreshPublishedBaselines();
    dirty_ = true;
    const auto saved = Flush();
    if (!saved.ok())
      return absl::Status(
          saved.code(),
          "BIN exported; updated scratch baseline remains unsaved: " +
              std::string(saved.message()));
  }
  return absl::OkStatus();
}

absl::Status GraphicsScratchView::ExportPng(const std::string& path) {
  return ExportAssetPng(selected_id_, path);
}

absl::Status GraphicsScratchView::ExportAssetPng(
    uint64_t asset_id, const std::string& path,
    std::optional<std::array<uint16_t, 16>> palette_override) {
  RETURN_IF_ERROR(PrepareCommand());
  const auto* asset = AssetById(asset_id);
  if (!asset) {
    return absl::FailedPreconditionError("Select a scratch asset");
  }
  const auto palette =
      palette_override ? *palette_override : EffectivePaletteForAsset(*asset);
  return graphics_scratch_storage::ExportPng(*asset, path, path_, palette,
                                             export_validator_);
}

absl::Status GraphicsScratchView::SwapColorIds(
    const std::vector<ScratchColorIdTarget>& targets,
    const ColorIdPermutation& permutation) {
  RETURN_IF_ERROR(PrepareCommand());
  if (!load_ok_)
    return absl::FailedPreconditionError("Scratch library could not be loaded");
  ASSIGN_OR_RETURN(const auto plan, PlanScratchColorIdPermutation(
                                        library_, targets, permutation));
  if (plan.edit.ranges.empty())
    return absl::OkStatus();
  auto next = library_;
  RETURN_IF_ERROR(ApplyScratchColorIdPlan(next, plan));
  for (const auto& candidate : next.assets) {
    const auto* binding = BindingFor(candidate.id);
    if (!binding) {
      continue;
    }
    RETURN_IF_ERROR(CheckReservedTiles(binding->editable_tiles,
                                       AssetById(candidate.id)->pixels,
                                       candidate.pixels));
    for (uint8_t pixel : candidate.pixels) {
      if (!core::IsCustomGfxIndexAllowed(binding->allowed_index_mask, pixel)) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Color ID swap would write forbidden palette index %u into %s",
            static_cast<unsigned>(pixel), binding->asset_id));
      }
    }
  }
  auto before = std::move(library_);
  library_ = std::move(next);
  return Record(std::move(before));
}

void GraphicsScratchView::DrawColorIdSwap(
    const GraphicsScratchAsset& selected) {
  gui::AutoWidgetScope scratch_scope("Graphics/Scratch");
  // SwapColorIds replaces the library that owns `selected`.
  const uint64_t asset_id = selected.id;
  const int bpp = selected.bpp;
  const int last_id = (1 << bpp) - 1;
  ImGui::TextUnformatted("Swap color IDs");
  ImGui::SetNextItemWidth(gui::ScaledPx(120));
  ImGui::InputInt("From ID##scratch_swap", &swap_from_id_, 0, 0);
  gui::AutoRegisterLastItem("input", "Scratch swap from color ID");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::ScaledPx(120));
  ImGui::InputInt("To ID##scratch_swap", &swap_to_id_, 0, 0);
  gui::AutoRegisterLastItem("input", "Scratch swap to color ID");
  swap_from_id_ = std::clamp(swap_from_id_, 1, last_id);
  swap_to_id_ = std::clamp(swap_to_id_, 1, last_id);
  ImGui::Checkbox("Every asset at this depth", &swap_all_at_depth_);
  gui::AutoRegisterLastItem("checkbox", "Scratch swap every asset at depth");
  ImGui::TextDisabled("ID 0 stays transparent; IDs 1-%d at %dbpp.", last_id,
                      bpp);
  {
    gui::DisabledScope disabled_swap(stroke_.has_value() ||
                                     swap_from_id_ == swap_to_id_);
    if (ImGui::Button("Swap color IDs##scratch")) {
      std::vector<ScratchColorIdTarget> targets;
      for (const auto& candidate : library_.assets) {
        if (candidate.id == asset_id ||
            (swap_all_at_depth_ && candidate.bpp == bpp)) {
          const auto whole =
              WholeScratchAssetSelection(candidate.id, candidate.TileCount());
          targets.insert(targets.end(), whole.begin(), whole.end());
        }
      }
      const auto permutation = MakeColorIdSwap(bpp, swap_from_id_, swap_to_id_);
      SetStatus(permutation.ok() ? SwapColorIds(targets, *permutation)
                                 : permutation.status());
    }
    gui::AutoRegisterLastItem("button", "Scratch swap color IDs");
  }
}

void GraphicsScratchView::DrawCustomSheetControls(
    const GraphicsScratchAsset& asset) {
  const auto* binding = BindingFor(asset.id);
  const auto snapshot = sync_task_.GetSnapshot();
  if (!binding && !snapshot.started && sync_error_.empty()) {
    return;
  }
  if (snapshot.started) {
    if (snapshot.running) {
      ImGui::TextColored(gui::GetPrimaryVec4(), ICON_MD_SYNC " Syncing %s...",
                         sync_asset_label_.c_str());
    } else if (snapshot.finished && snapshot.status.ok() &&
               snapshot.exit_code == 0 && sync_error_.empty()) {
      ImGui::TextColored(gui::GetSuccessColor(),
                         ICON_MD_CHECK_CIRCLE " Sync succeeded (%s, exit 0)",
                         sync_asset_label_.c_str());
    } else if (snapshot.finished || !sync_error_.empty()) {
      const std::string err_msg = sync_error_.empty()
                                      ? std::string(snapshot.status.message())
                                      : sync_error_;
      ImGui::TextColored(
          gui::GetErrorColor(), ICON_MD_ERROR " Sync failed (%s, exit %d): %s",
          sync_asset_label_.c_str(), snapshot.exit_code, err_msg.c_str());
    }
  } else if (!sync_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), ICON_MD_ERROR " Sync failed: %s",
                       sync_error_.c_str());
  }
}

void GraphicsScratchView::DrawViewerToolbar(GraphicsScratchAsset& asset) {
  struct ZoomButtonSpec {
    ScratchViewerZoomMode mode;
    const char* label;
    const char* tooltip;
  };
  constexpr ZoomButtonSpec kZoomButtons[] = {
      {ScratchViewerZoomMode::kFit, "Fit",
       "Fit sheet inside viewer keeping 4:1 aspect ratio"},
      {ScratchViewerZoomMode::k1x, "1x", "1x pixel scale (128x32)"},
      {ScratchViewerZoomMode::k2x, "2x", "2x integer scale (256x64)"},
      {ScratchViewerZoomMode::k4x, "4x", "4x integer scale (512x128)"},
      {ScratchViewerZoomMode::k6x, "6x", "6x integer scale (768x192)"},
      {ScratchViewerZoomMode::k8x, "8x", "8x integer scale (1024x256)"},
  };
  for (size_t i = 0; i < IM_ARRAYSIZE(kZoomButtons); ++i) {
    const auto& spec = kZoomButtons[i];
    if (i > 0) {
      SameLineIfFits(SmallButtonWidth(spec.label), 3.0f);
    }
    const bool active = viewer_zoom_mode_ == spec.mode;
    if (DrawCompactActiveButton(spec.label, active, spec.tooltip)) {
      set_viewer_zoom_mode(spec.mode);
    }
  }
  SameLineIfFits(SmallButtonWidth("8x8") + SmallButtonWidth("16x16") + 6.0f,
                 8.0f);
  if (DrawCompactActiveButton("8x8##ScratchGrid8", show_grid_8x8_,
                              "Toggle 8x8 tile grid overlay")) {
    show_grid_8x8_ = !show_grid_8x8_;
  }
  SameLineIfFits(SmallButtonWidth("16x16"), 3.0f);
  if (DrawCompactActiveButton("16x16##ScratchGrid16", show_grid_16x16_,
                              "Toggle 16x16 block boundary overlay")) {
    show_grid_16x16_ = !show_grid_16x16_;
  }
  DrawPalettePreviewSelector(asset);
}

void GraphicsScratchView::DrawPalettePreviewSelector(
    GraphicsScratchAsset& asset) {
  const auto* existing = PreviewPaletteChoice(asset.id);
  ScratchPreviewPaletteChoice choice =
      existing ? *existing : ScratchPreviewPaletteChoice{};
  bool changed = false;

  const bool has_rom_palettes =
      state_ && state_->game_data && !state_->game_data->palette_groups.empty();
  const auto* source_target = state_ ? state_->SourceTarget() : nullptr;
  const auto* binding = BindingFor(asset.id);

  std::string current_role_label;
  switch (choice.source) {
    case ScratchPreviewPaletteSource::kAsset:
      current_role_label =
          (binding && !binding->palette_label.empty())
              ? absl::StrFormat("Asset (%s)", binding->palette_label)
              : "Asset Palette";
      break;
    case ScratchPreviewPaletteSource::kSourceContext:
      current_role_label =
          (source_target && !source_target->label.empty())
              ? absl::StrFormat("Context: %s", source_target->label)
              : "Context Palette";
      break;
    case ScratchPreviewPaletteSource::kRomGroup:
      current_role_label = PreviewGroupLabel(choice.group);
      break;
    case ScratchPreviewPaletteSource::kGrayscale:
      current_role_label = "Grayscale";
      break;
  }

  const float avail_x = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float combo_w = std::min(avail_x, gui::ScaledPx(165.0f));
  ImGui::SetNextItemWidth(combo_w);
  if (ImGui::BeginCombo("##ScratchPreviewRole", current_role_label.c_str())) {
    if (ImGui::Selectable(
            "Asset Palette",
            choice.source == ScratchPreviewPaletteSource::kAsset)) {
      choice = {};
      changed = true;
    }
    if (source_target && !source_target->palette.empty()) {
      const std::string ctx_label =
          source_target->label.empty()
              ? "Active Context"
              : absl::StrFormat("Context: %s", source_target->label);
      if (ImGui::Selectable(
              ctx_label.c_str(),
              choice.source == ScratchPreviewPaletteSource::kSourceContext)) {
        choice.source = ScratchPreviewPaletteSource::kSourceContext;
        choice.group.clear();
        choice.palette_index = 0;
        choice.row = 0;
        choice.half_offset = 0;
        changed = true;
      }
    }
    ImGui::Separator();
    for (const auto& entry : kScratchPreviewGroups) {
      const auto* group =
          has_rom_palettes
              ? state_->game_data->palette_groups.get_group(entry.group)
              : nullptr;
      const bool available = group != nullptr && !group->empty();
      const bool selected =
          choice.source == ScratchPreviewPaletteSource::kRomGroup &&
          choice.group == entry.group;
      gui::DisabledScope disabled_group(!available);
      if (ImGui::Selectable(entry.label, selected)) {
        choice.source = ScratchPreviewPaletteSource::kRomGroup;
        choice.group = entry.group;
        choice.palette_index = 0;
        choice.row = 0;
        choice.half_offset = 0;
        changed = true;
      }
    }
    ImGui::Separator();
    if (ImGui::Selectable(
            "Grayscale",
            choice.source == ScratchPreviewPaletteSource::kGrayscale)) {
      choice.source = ScratchPreviewPaletteSource::kGrayscale;
      choice.group.clear();
      choice.palette_index = 0;
      choice.row = 0;
      choice.half_offset = 0;
      changed = true;
    }
    ImGui::EndCombo();
  }
  HOVER_HINT(
      "Choose a role, ROM palette group, or grayscale ramp to preview "
      "without altering saved pixels");

  if (choice.source == ScratchPreviewPaletteSource::kRomGroup &&
      has_rom_palettes) {
    if (const auto* group =
            state_->game_data->palette_groups.get_group(choice.group);
        group != nullptr && !group->empty()) {
      choice.palette_index = std::clamp(choice.palette_index, 0,
                                        static_cast<int>(group->size()) - 1);
      if (group->size() > 1) {
        const float pal_w = std::min(avail_x, gui::ScaledPx(105.0f));
        SameLineIfFits(pal_w);
        ImGui::SetNextItemWidth(pal_w);
        const std::string pal_label =
            NamedPaletteEntryLabel(choice.group, choice.palette_index);
        if (ImGui::BeginCombo("##ScratchPreviewPalIdx", pal_label.c_str())) {
          for (int p = 0; p < static_cast<int>(group->size()); ++p) {
            const std::string item_label =
                NamedPaletteEntryLabel(choice.group, p);
            if (ImGui::Selectable(item_label.c_str(),
                                  choice.palette_index == p)) {
              choice.palette_index = p;
              choice.row = 0;
              changed = true;
            }
          }
          ImGui::EndCombo();
        }
        HOVER_HINT("Palette entry inside the selected role group");
      }

      const auto& pal = group->palette_ref(choice.palette_index);
      const auto layout =
          internal::GetPaletteRowLayout(choice.group, pal.size());
      const int row_count =
          internal::GetPaletteRowCount(pal.size(), layout.colors_per_row);
      choice.row = std::clamp(choice.row, 0, std::max(0, row_count - 1));
      if (row_count > 1) {
        const std::string sub_label =
            absl::StrFormat("Sub %d/%d", choice.row + 1, row_count);
        const float sub_w =
            ImGui::CalcTextSize(sub_label.c_str()).x +
            2 * (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x);
        SameLineIfFits(sub_w);
        ImGui::BeginGroup();
        {
          gui::DisabledScope disabled_prev(choice.row <= 0);
          if (ImGui::ArrowButton("##ScratchSubPrev", ImGuiDir_Left)) {
            --choice.row;
            changed = true;
          }
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(sub_label.c_str());
        ImGui::SameLine();
        {
          gui::DisabledScope disabled_next(choice.row + 1 >= row_count);
          if (ImGui::ArrowButton("##ScratchSubNext", ImGuiDir_Right)) {
            ++choice.row;
            changed = true;
          }
        }
        ImGui::EndGroup();
        HOVER_HINT("Subpalette row inside the selected palette");
      }
      if (asset.bpp <= 3 && layout.colors_per_row >= 15) {
        const char* half_label = choice.half_offset == 8 ? "HIGH" : "LOW";
        SameLineIfFits(SmallButtonWidth(half_label));
        if (DrawCompactActiveButton(
                choice.half_offset == 8 ? "HIGH##ScratchPalHalf"
                                        : "LOW##ScratchPalHalf",
                choice.half_offset == 8,
                "Switch 3bpp preview between LOW (0-7) and HIGH (8-15) CGRAM "
                "halves")) {
          choice.half_offset = (choice.half_offset == 8) ? 0 : 8;
          changed = true;
        }
      }
    }
  }

  if (choice.source != ScratchPreviewPaletteSource::kAsset) {
    SameLineIfFits(SmallButtonWidth("Reset"));
    if (ImGui::SmallButton("Reset##ScratchPalReset")) {
      choice = {};
      changed = true;
    }
    HOVER_HINT("Restore the asset's stored palette");
    if (!binding && choice.source != ScratchPreviewPaletteSource::kGrayscale) {
      SameLineIfFits(SmallButtonWidth("Apply"));
      gui::DisabledScope disabled_apply(stroke_.has_value());
      if (ImGui::SmallButton("Apply##ScratchPalApply")) {
        SetStatus(ApplyPreviewPaletteToAsset(asset.id));
        return;
      }
      HOVER_HINT("Save the previewed colors onto this scratch asset");
    }
  }

  if (changed) {
    SetPreviewPaletteChoice(asset.id, std::move(choice));
  }
}

void GraphicsScratchView::DrawPixels(GraphicsScratchAsset& asset) {
  gui::AutoWidgetScope scratch_scope("Graphics/Scratch");
  EnsureSelectedColorAllowed(asset);
  const auto* binding = BindingFor(asset.id);
  const int color_count = 1 << asset.bpp;
  const uint16_t depth_mask = core::CustomGfxFullIndexMask(asset.bpp);

  if (std::fabs(zoom_ - expected_zoom_) > 0.001f) {
    viewer_zoom_mode_ = ScratchViewerZoomMode::kCustom;
    expected_zoom_ = zoom_;
  }

  DrawViewerToolbar(asset);

  const auto effective_palette = EffectivePaletteForAsset(asset);

  // Interactive SNES palette swatch strip with forbidden-index guardrail.
  if (binding && (binding->allowed_index_mask & depth_mask) != depth_mask) {
    const std::string summary =
        core::FormatAllowedIndexSummary(binding->allowed_index_mask, asset.bpp);
    ImGui::TextColored(gui::GetWarningColor(),
                       ICON_MD_LOCK
                       " Allowed indices: %s (other indices locked)",
                       summary.c_str());
  }
  const float swatch_size = 22.0f;
  for (int i = 0; i < color_count; ++i) {
    if (i > 0) {
      SameLineIfFits(swatch_size, 3.0f);
    }
    const bool allowed = !binding || core::IsCustomGfxIndexAllowed(
                                         binding->allowed_index_mask, i);
    const uint16_t c = effective_palette[i];
    const float r = static_cast<float>(c & 31) / 31.0f;
    const float g = static_cast<float>((c >> 5) & 31) / 31.0f;
    const float b = static_cast<float>((c >> 10) & 31) / 31.0f;
    const ImVec4 swatch_col(r, g, b, allowed ? 1.0f : 0.35f);

    gui::IdScope swatch_id(i);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked =
        ImGui::InvisibleButton("##Swatch", ImVec2(swatch_size, swatch_size));
    auto* dl = ImGui::GetWindowDrawList();
    const ImVec2 end(pos.x + swatch_size, pos.y + swatch_size);
    if (i == 0) {
      DrawCheckerboardBackdrop(dl, pos, end, 5.0f);
    } else {
      dl->AddRectFilled(pos, end, ImGui::ColorConvertFloat4ToU32(swatch_col),
                        2.0f);
    }
    const auto& st = gui::ThemeManager::Get().GetCurrentTheme();
    if (!allowed) {
      dl->AddLine(pos, end, ThemeColorU32(st.error.WithAlpha(0.90f)), 2.0f);
      dl->AddRect(pos, end, ThemeColorU32(st.error.WithAlpha(0.78f)), 2.0f);
    } else if (color_ == i) {
      dl->AddRect(pos, end, ImGui::GetColorU32(gui::GetSelectedColor()), 2.0f,
                  2.5f);
    } else {
      dl->AddRect(pos, end, ThemeColorU32(st.border.WithAlpha(0.78f)), 2.0f,
                  1.0f);
    }
    const std::string idx_text = absl::StrFormat("%X", i);
    const ImVec4 fill_ref =
        (i == 0) ? gui::ConvertColorToImVec4(st.child_bg) : swatch_col;
    dl->AddText(ImVec2(pos.x + 6.0f, pos.y + 4.0f),
                ImGui::ColorConvertFloat4ToU32(gui::TextColorForFill(
                    fill_ref, st.text_primary, st.background)),
                idx_text.c_str());
    if (clicked && allowed) {
      color_ = i;
    }
    if (ImGui::IsItemHovered() &&
        gui::TileSelectorWidget::ShouldShowHoverTooltip(
            state_ && state_->show_pixel_info_tooltip, ImGui::GetIO().KeyAlt)) {
      ImGui::BeginTooltip();
      ImGui::Text("Index %d (0x%X) | BGR555 $%04X", i, i, c);
      if (i == 0) {
        ImGui::TextDisabled("Transparent / backdrop");
      }
      if (!allowed) {
        ImGui::TextColored(gui::GetErrorColor(),
                           "Forbidden by palette guardrail (locked)");
      }
      ImGui::EndTooltip();
    }
  }

  const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float avail_y = ImGui::GetContentRegionAvail().y;
  const float max_child_h =
      avail_y > 160.0f ? std::max(140.0f, avail_y - 68.0f) : 260.0f;
  float child_h = 160.0f;
  if (viewer_zoom_mode_ == ScratchViewerZoomMode::kFit) {
    const float desired_fit_h =
        std::clamp(avail_w * 0.25f + 24.0f, 112.0f, 260.0f);
    child_h = std::min(desired_fit_h, max_child_h);
  } else {
    const float raw_h =
        std::max(96.0f, 32.0f * std::clamp(zoom_, 1.0f, 8.0f) + 24.0f);
    child_h = std::min(raw_h, max_child_h);
  }

  ImGui::BeginChild("ScratchPixels", ImVec2(0, child_h),
                    ImGuiChildFlags_Borders,
                    ImGuiWindowFlags_HorizontalScrollbar);
  const ImVec2 inner_avail = ImGui::GetContentRegionAvail();
  float effective_zoom = std::clamp(zoom_, 1.0f, 8.0f);
  if (viewer_zoom_mode_ == ScratchViewerZoomMode::kFit) {
    constexpr float kFitPad = 8.0f;
    const float fit_w = std::max(32.0f, inner_avail.x - kFitPad * 2.0f);
    const float fit_h = std::max(16.0f, inner_avail.y - kFitPad * 2.0f);
    effective_zoom =
        std::clamp(std::min(fit_w / 128.0f, fit_h / 32.0f), 1.0f, 8.0f);
  }

  const float draw_w = 128.0f * effective_zoom;
  const float draw_h = 32.0f * effective_zoom;
  const float pad_x = std::max(4.0f, (inner_avail.x - draw_w) * 0.5f);
  const float pad_y = std::max(4.0f, (inner_avail.y - draw_h) * 0.5f);
  ImGui::SetCursorPos(
      ImVec2(ImGui::GetCursorPosX() + pad_x, ImGui::GetCursorPosY() + pad_y));
  const auto origin = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton("Pixels", ImVec2(draw_w, draw_h),
                         ImGuiButtonFlags_MouseButtonLeft |
                             ImGuiButtonFlags_MouseButtonRight |
                             ImGuiButtonFlags_MouseButtonMiddle);
  gui::AutoRegisterLastItem("canvas", "ScratchPixels");

  const bool pixels_hovered = ImGui::IsItemHovered();
  const bool pixels_active = ImGui::IsItemActive();
  const auto& io = ImGui::GetIO();
  const bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
  const bool shortcuts_ok = !io.WantTextInput && !any_popup;
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    suppress_paint_until_release_ = false;
  }
  if (stroke_.has_value() && !external_stroke_active_ && shortcuts_ok &&
      ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    CancelActiveStroke();
    suppress_paint_until_release_ = true;
  }
  const bool space_pan = shortcuts_ok && ImGui::IsKeyDown(ImGuiKey_Space) &&
                         ImGui::IsMouseDown(ImGuiMouseButton_Left);
  if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
      (io.KeyCtrl || io.KeySuper) && std::fabs(io.MouseWheel) > 0.01f) {
    constexpr float kSteps[] = {1.0f, 2.0f, 4.0f, 6.0f, 8.0f};
    constexpr ScratchViewerZoomMode kStepModes[] = {
        ScratchViewerZoomMode::k1x, ScratchViewerZoomMode::k2x,
        ScratchViewerZoomMode::k4x, ScratchViewerZoomMode::k6x,
        ScratchViewerZoomMode::k8x};
    int nearest = 0;
    float best_diff = std::fabs(effective_zoom - kSteps[0]);
    for (int idx = 1; idx < IM_ARRAYSIZE(kSteps); ++idx) {
      const float diff = std::fabs(effective_zoom - kSteps[idx]);
      if (diff < best_diff) {
        best_diff = diff;
        nearest = idx;
      }
    }
    const int next = std::clamp(nearest + (io.MouseWheel > 0.0f ? 1 : -1), 0,
                                static_cast<int>(IM_ARRAYSIZE(kSteps)) - 1);
    set_viewer_zoom_mode(kStepModes[next]);
  }
  const bool middle_dragging =
      (pixels_active ||
       ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) &&
      ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f);
  const bool space_dragging =
      (pixels_active || pixels_hovered) && space_pan &&
      ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f);
  if (middle_dragging || space_dragging) {
    ImGui::SetScrollX(ImGui::GetScrollX() - io.MouseDelta.x);
    ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }

  auto* draw = ImGui::GetWindowDrawList();
  DrawCheckerboardBackdrop(
      draw, origin, ImVec2(origin.x + draw_w, origin.y + draw_h),
      std::max(4.0f, 4.0f * std::min(effective_zoom, 2.0f)));
  gfx::Bitmap* cached_bitmap = EnsureAssetBitmap(asset);
  if (cached_bitmap && cached_bitmap->texture()) {
    gui::ScopedNearestSampling nearest_sampling(draw);
    draw->AddImage((ImTextureID)(intptr_t)cached_bitmap->texture(), origin,
                   ImVec2(origin.x + draw_w, origin.y + draw_h), ImVec2(0, 0),
                   ImVec2(1, 1), IM_COL32_WHITE);
  } else {
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 128; ++x) {
        const uint8_t idx = asset.pixels[y * 128 + x];
        if (idx == 0) {
          continue;
        }
        const uint16_t c = effective_palette[idx];
        const ImU32 color = Bgr555ToImU32(c, 255);
        // Pixel cells must share hard edges at fractional zoom. ImGui 1.93
        // antialiases AddRectFilled when its bounds are fractional.
        draw->PrimReserve(6, 4);
        draw->PrimRect(ImVec2(origin.x + x * effective_zoom,
                              origin.y + y * effective_zoom),
                       ImVec2(origin.x + (x + 1) * effective_zoom,
                              origin.y + (y + 1) * effective_zoom),
                       color);
      }
    }
  }
  DrawReservedTiles(asset.id, draw, origin, effective_zoom);
  const auto& grid_theme = gui::ThemeManager::Get().GetCurrentTheme();
  if (show_grid_8x8_) {
    const ImU32 grid8_col =
        ThemeColorU32(grid_theme.editor_grid.WithAlpha(0.24f));
    for (int x = 8; x < 128; x += 8) {
      if (show_grid_16x16_ && (x % 16 == 0)) {
        continue;
      }
      const float px = origin.x + x * effective_zoom;
      draw->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + draw_h),
                    grid8_col, 1.0f);
    }
    for (int y = 8; y < 32; y += 8) {
      if (show_grid_16x16_ && (y % 16 == 0)) {
        continue;
      }
      const float py = origin.y + y * effective_zoom;
      draw->AddLine(ImVec2(origin.x, py), ImVec2(origin.x + draw_w, py),
                    grid8_col, 1.0f);
    }
  }
  if (show_grid_16x16_) {
    const ImU32 grid16_col =
        ThemeColorU32(grid_theme.editor_grid.WithAlpha(0.55f));
    for (int x = 16; x < 128; x += 16) {
      const float px = origin.x + x * effective_zoom;
      draw->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + draw_h),
                    grid16_col, 1.5f);
    }
    const float mid_y = origin.y + 16.0f * effective_zoom;
    draw->AddLine(ImVec2(origin.x, mid_y), ImVec2(origin.x + draw_w, mid_y),
                  grid16_col, 1.5f);
  }
  draw->AddRect(origin, ImVec2(origin.x + draw_w, origin.y + draw_h),
                ThemeColorU32(grid_theme.border.WithAlpha(0.75f)));

  int hovered_x = -1;
  int hovered_y = -1;
  int hovered_idx = -1;
  if (ImGui::IsItemHovered()) {
    const auto mouse = ImGui::GetMousePos();
    const int x = static_cast<int>((mouse.x - origin.x) / effective_zoom);
    const int y = static_cast<int>((mouse.y - origin.y) / effective_zoom);
    if (asset.ContainsPixel(x, y)) {
      hovered_x = x;
      hovered_y = y;
      auto& pixel = asset.pixels[y * 128 + x];
      hovered_idx = pixel;
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (!binding ||
            core::IsCustomGfxIndexAllowed(binding->allowed_index_mask, pixel)) {
          color_ = pixel;
        } else {
          SetStatus(absl::FailedPreconditionError(
              absl::StrFormat("Palette index %u is locked by guardrail",
                              static_cast<unsigned>(pixel))));
        }
      }
      if (!space_pan && !suppress_paint_until_release_ &&
          CanEditPixel(asset.id, x, y) &&
          ImGui::IsMouseDown(ImGuiMouseButton_Left) && pixel != color_) {
        if (!binding || core::IsCustomGfxIndexAllowed(
                            binding->allowed_index_mask, color_)) {
          if (!stroke_) {
            stroke_ = library_;
            stroke_asset_id_ = asset.id;
            stroke_had_dirty_asset_ = dirty_asset_ids_.contains(asset.id);
            external_stroke_active_ = false;
          }
          pixel = static_cast<uint8_t>(color_);
          dirty_asset_ids_.insert(asset.id);
          ++revision_;
        } else {
          SetStatus(absl::FailedPreconditionError(absl::StrFormat(
              "Palette index %d is forbidden by guardrail", color_)));
        }
      }
    }
  }
  ImGui::Dummy(ImVec2(4.0f, 4.0f));
  ImGui::EndChild();
  {
    gui::ScopedTabularFont tabular;
    if (hovered_x >= 0) {
      const int tile_idx = (hovered_y / 8) * 16 + (hovered_x / 8);
      ImGui::TextDisabled(
          stroke_.has_value()
              ? "Cursor: (%d, %d) | Tile 0x%02X | Index %d (0x%X) | Esc cancel"
              : "Cursor: (%d, %d) | Tile 0x%02X | Index %d (0x%X)",
          hovered_x, hovered_y, tile_idx, hovered_idx, hovered_idx);
    } else {
      ImGui::TextDisabled(
          "128x32 px | %d/64 tiles | %.1fx (Middle/Space-drag pan, Ctrl+Wheel "
          "zoom)",
          asset.TileCount(), effective_zoom);
    }
  }
}

void GraphicsScratchView::DrawAssociatedPreview() {
  const auto* asset = Selected();
  if (!asset || asset->id != preview_asset_id_ || !preview_callback_)
    return;
  uint64_t hash = 1469598103934665603ULL;
  for (const auto pixel : asset->pixels)
    hash = (hash ^ pixel) * 1099511628211ULL;
  for (const auto color : asset->palette)
    hash = (hash ^ color) * 1099511628211ULL;
  if (!preview_hash_ || *preview_hash_ != hash) {
    preview_hash_ = hash;
    auto image = preview_callback_(*asset);
    if (!image.ok()) {
      preview_error_ = std::string(image.status().message());
    } else {
      const bool indexed =
          image->format == usage_preview::PreviewImage::Format::kIndexed;
      const size_t bytes_per_pixel = indexed ? 1 : 4;
      if (image->width <= 0 || image->height <= 0 || image->width > 1024 ||
          image->height > 1024 ||
          image->pixels.size() != static_cast<size_t>(image->width) *
                                      image->height * bytes_per_pixel) {
        preview_error_ = "Associated preview returned invalid image dimensions";
      } else {
        preview_error_.clear();
        const int depth = indexed ? 8 : 32;
        const bool create = !preview_bitmap_.is_active() ||
                            preview_bitmap_.width() != image->width ||
                            preview_bitmap_.height() != image->height ||
                            preview_bitmap_.depth() != depth;
        if (create)
          preview_bitmap_.Create(image->width, image->height, depth,
                                 image->pixels);
        else
          preview_bitmap_.set_data(image->pixels);
        if (indexed) {
          std::vector<SDL_Color> colors(image->colors.begin(),
                                        image->colors.end());
          if (image->index0_transparent)
            colors[0].a = 0;
          preview_bitmap_.SetPalette(colors);
        }
        preview_bitmap_.metadata().purpose =
            gfx::Bitmap::BitmapPurpose::kPreview;
        gfx::Arena::Get().QueueTextureCommand(
            create ? gfx::Arena::TextureCommandType::CREATE
                   : gfx::Arena::TextureCommandType::UPDATE,
            &preview_bitmap_);
      }
    }
  }
  ImGui::Separator();
  ImGui::TextWrapped("Associated sprite preview: %s", preview_label_.c_str());
  ImGui::TextDisabled(
      "Captured pose; scratch pixels update before BIN export.");
  if (!preview_error_.empty()) {
    ImGui::TextWrapped("Preview unavailable: %s", preview_error_.c_str());
    return;
  }
  if (!preview_bitmap_.is_active())
    return;
  const float scale = std::clamp(
      ImGui::GetContentRegionAvail().x / preview_bitmap_.width(), 0.25f, 2.0f);
  gui::CanvasFrameOptions options;
  options.canvas_size = ImVec2(preview_bitmap_.width() * scale + 4,
                               preview_bitmap_.height() * scale + 4);
  options.draw_grid = false;
  options.draw_context_menu = false;
  options.draw_overlay = false;
  options.render_popups = false;
  options.use_child_window = false;
  gui::BeginChildWithScrollbar("ScratchAssociatedPreview", options.canvas_size);
  auto canvas = gui::BeginCanvas(preview_canvas_, options);
  preview_canvas_.DrawBitmap(preview_bitmap_, 2, 2, scale);
  gui::EndCanvas(preview_canvas_, canvas, options);
  ImGui::EndChild();
}

gfx::Bitmap* GraphicsScratchView::EnsureAssetBitmap(
    const GraphicsScratchAsset& asset) {
  const auto palette = EffectivePaletteForAsset(asset);
  const uint64_t hash = HashScratchAssetVisual(asset, palette);
  auto& entry = asset_bitmaps_[asset.id];
  if (entry.bitmap.is_active() && entry.hash == hash) {
    return &entry.bitmap;
  }
  const bool create = !entry.bitmap.is_active();
  if (create) {
    entry.bitmap.Create(128, 32, 8, asset.pixels);
  } else {
    entry.bitmap.set_data(asset.pixels);
  }
  std::vector<SDL_Color> colors(16);
  for (int i = 0; i < 16; ++i) {
    const uint16_t c = palette[i];
    colors[i] = {static_cast<Uint8>((c & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 5) & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 10) & 31) * 255 / 31),
                 static_cast<Uint8>(i == 0 ? 0 : 255)};
  }
  entry.bitmap.SetPalette(colors);
  entry.bitmap.metadata().purpose = gfx::Bitmap::BitmapPurpose::kPreview;
  entry.hash = hash;
  gfx::Arena::Get().QueueTextureCommand(
      create ? gfx::Arena::TextureCommandType::CREATE
             : gfx::Arena::TextureCommandType::UPDATE,
      &entry.bitmap);
  return &entry.bitmap;
}

void GraphicsScratchView::RetireUnusedAssetBitmaps() {
  for (auto it = asset_bitmaps_.begin(); it != asset_bitmaps_.end();) {
    if (AssetById(it->first) == nullptr) {
      gfx::Arena::Get().RetireBitmap(it->second.bitmap);
      it = asset_bitmaps_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = preview_palette_overrides_.begin();
       it != preview_palette_overrides_.end();) {
    if (AssetById(it->first) == nullptr) {
      it = preview_palette_overrides_.erase(it);
    } else {
      ++it;
    }
  }
}

void GraphicsScratchView::AcceptSheetDrops() {
  gui::GfxSheetDragPayload sheet_drop{};
  if (gui::AcceptGfxSheetDrop(&sheet_drop) &&
      sheet_drop.owner == state_->game_data) {
    state_->SelectSheet(sheet_drop.sheet_id);
    SetStatus(CaptureSheet());
  }
  gui::GfxTileDragPayload tile_drop{};
  if (gui::AcceptGfxTileDrop(&tile_drop)) {
    state_->SelectSheet(tile_drop.sheet_id);
    SetStatus(CaptureSheet());
  }
}

void GraphicsScratchView::DrawAssetThumb(const GraphicsScratchAsset& asset,
                                         ImVec2 origin, float width,
                                         float height) {
  auto* draw = ImGui::GetWindowDrawList();
  DrawCheckerboardBackdrop(draw, origin,
                           ImVec2(origin.x + width, origin.y + height), 4.0f);
  gfx::Bitmap* bitmap = EnsureAssetBitmap(asset);
  if (bitmap && bitmap->texture()) {
    gui::ScopedNearestSampling nearest_sampling(draw);
    draw->AddImage((ImTextureID)(intptr_t)bitmap->texture(), origin,
                   ImVec2(origin.x + width, origin.y + height), ImVec2(0, 0),
                   ImVec2(1, 1), IM_COL32_WHITE);
    draw->AddRect(origin, ImVec2(origin.x + width, origin.y + height),
                  ThemeColorU32(gui::GetOutline().WithAlpha(0.68f)));
    return;
  }
  const auto palette = EffectivePaletteForAsset(asset);
  const float sx = width / 128.0f;
  const float sy = height / 32.0f;
  for (int y = 0; y < 32; y += 2) {
    for (int x = 0; x < 128; x += 2) {
      const uint8_t idx = asset.pixels[y * 128 + x];
      if (idx == 0) {
        continue;
      }
      const uint16_t c = palette[idx];
      const ImU32 color = Bgr555ToImU32(c, 255);
      draw->AddRectFilled(
          ImVec2(origin.x + x * sx, origin.y + y * sy),
          ImVec2(origin.x + (x + 2) * sx, origin.y + (y + 2) * sy), color);
    }
  }
  draw->AddRect(origin, ImVec2(origin.x + width, origin.y + height),
                ThemeColorU32(gui::GetOutline().WithAlpha(0.68f)));
}

void GraphicsScratchView::RefreshAssetFilter(bool query_changed) {
  if (asset_filter_.empty() ||
      (!query_changed && filter_revision_ == revision_))
    return;
  filtered_asset_indices_.clear();
  for (size_t i = 0; i < library_.assets.size(); ++i) {
    const auto& asset = library_.assets[i];
    if (absl::StrContainsIgnoreCase(asset.name, asset_filter_) ||
        absl::StrContainsIgnoreCase(asset.source, asset_filter_) ||
        absl::StrContainsIgnoreCase(asset.source_path, asset_filter_)) {
      filtered_asset_indices_.push_back(i);
    }
  }
  filter_revision_ = revision_;
}

void GraphicsScratchView::DrawAssetLibrary(bool compact_stacked, float width) {
  const ImVec2 shelf_size =
      compact_stacked
          ? ImVec2(0, std::clamp(ImGui::GetContentRegionAvail().y * 0.36f,
                                 132.0f, 220.0f))
          : ImVec2(width, 0);
  ImGui::BeginChild("##ScratchLibrary", shelf_size, ImGuiChildFlags_Borders);
  AcceptSheetDrops();
  ImGui::TextUnformatted("Scratch");
  const bool can_create = load_ok_ && !stroke_.has_value();
  const bool has_rom_store =
      state_ != nullptr && ActiveSheetStore(*state_) != nullptr;
  bool new_sheet = false;
  SameLineIfFits(SmallButtonWidth(ICON_MD_ADD " New"));
  {
    gui::DisabledScope disabled(!can_create);
    new_sheet = ImGui::SmallButton(ICON_MD_ADD " New");
  }
  HOVER_HINT("Create a blank scratch sheet or capture the active ROM sheet");
  SameLineIfFits(SmallButtonWidth(ICON_MD_CAMERA_ALT " Capture"));
  {
    gui::DisabledScope disabled(!can_create || !has_rom_store);
    if (ImGui::SmallButton(ICON_MD_CAMERA_ALT " Capture")) {
      SetStatus(CaptureSheet());
    }
  }
  if (state_ && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip(
        "%s", has_rom_store
                  ? "Capture active ROM sheet into Scratch"
                  : "Load graphics in a ROM session to capture a sheet");
  }
  if (!error_.empty())
    ImGui::TextColored(gui::GetWarningColor(), "%s", error_.c_str());

  const float clear_btn_w =
      asset_filter_.empty()
          ? 0.0f
          : (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x);
  ImGui::SetNextItemWidth(
      std::max(ImGui::GetFontSize() * 4.0f,
               ImGui::GetContentRegionAvail().x - clear_btn_w));
  const bool filter_changed = ImGui::InputTextWithHint(
      "##ScratchFilter", "Filter name or source...", &asset_filter_);
  if ((ImGui::IsItemActive() || ImGui::IsItemDeactivated()) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape) && !asset_filter_.empty()) {
    asset_filter_.clear();
  }
  if (!asset_filter_.empty()) {
    ImGui::SameLine();
    if (gui::SmallIconButton(ICON_MD_CLOSE "##ClearScratchFilter")) {
      asset_filter_.clear();
    }
    HOVER_HINT("Clear filter (Esc)");
  }
  RefreshAssetFilter(filter_changed);
  const bool filtering = !asset_filter_.empty();
  const int count = static_cast<int>(filtering ? filtered_asset_indices_.size()
                                               : library_.assets.size());
  {
    gui::ScopedTabularFont tabular;
    if (filtering) {
      ImGui::TextDisabled("%d / %zu sheets", count, library_.assets.size());
    } else {
      ImGui::TextDisabled("%zu sheets", library_.assets.size());
    }
  }
  ImGui::Separator();
  ImGui::BeginChild("##ScratchAssetList", ImVec2(0, 0), ImGuiChildFlags_None);
  AcceptSheetDrops();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 dirty_col =
      ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.warning));
  const ImU32 sync_err_col =
      ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.error));
  const ImU32 active_canvas_col = ImGui::GetColorU32(gui::GetPrimaryVec4());
  const ImGuiStyle& style = ImGui::GetStyle();
  const float row_height =
      2 * (ImGui::GetTextLineHeight() + style.FramePadding.y) +
      style.ItemInnerSpacing.y;
  if (count > 0 && CanHandleScratchShortcuts(
                       ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows),
                       ImGui::GetIO().WantTextInput,
                       ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId))) {
    int current_pos = -1;
    for (int idx = 0; idx < count; ++idx) {
      const auto& candidate =
          library_.assets[filtering ? filtered_asset_indices_[idx] : idx];
      if (candidate.id == selected_id_) {
        current_pos = idx;
        break;
      }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
      const int next_pos =
          current_pos < 0 ? 0 : std::min(count - 1, current_pos + 1);
      SelectAsset(
          library_
              .assets[filtering ? filtered_asset_indices_[next_pos] : next_pos]
              .id);
    } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
      const int prev_pos = current_pos < 0 ? 0 : std::max(0, current_pos - 1);
      SelectAsset(
          library_
              .assets[filtering ? filtered_asset_indices_[prev_pos] : prev_pos]
              .id);
    }
  }
  ImGuiListClipper clipper;
  clipper.Begin(count, row_height + style.ItemSpacing.y);
  while (clipper.Step()) {
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
      const auto& asset =
          library_.assets[filtering ? filtered_asset_indices_[i] : i];
      gui::IdScope asset_scope(static_cast<int>(asset.id));
      const bool selected = asset.id == selected_id_;
      const bool in_pixel_editor =
          state_->active_scratch_asset_id.has_value() &&
          *state_->active_scratch_asset_id == asset.id;
      const ImVec2 row_min = ImGui::GetCursorScreenPos();
      if (ImGui::Selectable("##ScratchAssetRow", selected,
                            ImGuiSelectableFlags_AllowDoubleClick,
                            ImVec2(0, row_height))) {
        selected_id_ = asset.id;
        SyncRenameBuffer();
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
            open_in_pixel_editor_) {
          open_in_pixel_editor_(asset.id);
        }
      }
      const ImVec2 row_max = ImGui::GetItemRectMax();
      const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal);
      if (ImGui::BeginPopupContextItem("##ScratchAssetActions")) {
        if (ImGui::MenuItem("Edit in Pixel Editor", nullptr, false,
                            static_cast<bool>(open_in_pixel_editor_))) {
          selected_id_ = asset.id;
          SyncRenameBuffer();
          open_in_pixel_editor_(asset.id);
        }
        if (ImGui::MenuItem("Duplicate", nullptr, false, can_create)) {
          selected_id_ = asset.id;
          SyncRenameBuffer();
          SetStatus(DuplicateSelected());
        }
        if (ImGui::MenuItem("New sheet...", nullptr, false, can_create))
          new_sheet = true;
        ImGui::EndPopup();
      }
      const float row_w = std::max(1.0f, row_max.x - row_min.x);
      const float max_thumb_w = std::min(88.0f, std::max(32.0f, row_w * 0.34f));
      const float thumb_h =
          std::max(8.0f, std::min(row_height - 6.0f, max_thumb_w * 0.25f));
      const float thumb_w = thumb_h * 4.0f;
      const ImVec2 thumb_pos(row_min.x + style.FramePadding.x,
                             row_min.y + (row_height - thumb_h) * 0.5f);
      DrawAssetThumb(asset, thumb_pos, thumb_w, thumb_h);
      auto* draw = ImGui::GetWindowDrawList();
      const float text_x = thumb_pos.x + thumb_w + style.ItemSpacing.x;
      const float max_text_w = std::max(0.0f, row_max.x - text_x - 16.0f);
      const ImVec2 text_pos(text_x, row_min.y + style.FramePadding.y);
      DrawClippedEllipsisText(draw, text_pos, max_text_w,
                              ImGui::GetColorU32(ImGuiCol_Text), asset.name);
      const auto* binding = BindingFor(asset.id);
      const std::string kind =
          binding ? "Custom"
                  : (IsProjectSourcePage(asset.id)
                         ? "Source"
                         : (IsPreviewBridgeAsset(asset.id) ? "Preview" : ""));
      const std::string meta =
          kind.empty() ? absl::StrFormat("%dbpp", asset.bpp)
                       : absl::StrFormat("%dbpp | %s", asset.bpp, kind);
      DrawClippedEllipsisText(
          draw, ImVec2(text_pos.x, text_pos.y + ImGui::GetTextLineHeight() + 1),
          max_text_w,
          in_pixel_editor ? active_canvas_col
                          : ImGui::GetColorU32(ImGuiCol_TextDisabled),
          in_pixel_editor ? (meta + " | Editing") : meta);
      if (failed_sync_asset_ids_.contains(asset.id)) {
        draw->AddCircleFilled(ImVec2(row_max.x - 8, row_min.y + 12), 4.0f,
                              sync_err_col);
      } else if (IsAssetDirty(asset.id)) {
        draw->AddCircleFilled(ImVec2(row_max.x - 8, row_min.y + 12), 4.0f,
                              dirty_col);
      }
      const bool name_clipped =
          ImGui::CalcTextSize(asset.name.c_str()).x > max_text_w;
      if (hovered &&
          (name_clipped || gui::TileSelectorWidget::ShouldShowHoverTooltip(
                               state_ && state_->show_pixel_info_tooltip,
                               ImGui::GetIO().KeyAlt))) {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(asset.name.c_str());
        if (!asset.source.empty())
          ImGui::TextDisabled("%s", asset.source.c_str());
        ImGui::TextDisabled("%dbpp | %d/64 tiles", asset.bpp,
                            asset.TileCount());
        ImGui::EndTooltip();
      }
    }
  }
  if (ImGui::BeginPopupContextWindow(
          "##ScratchLibraryActions",
          ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
    if (ImGui::MenuItem("New sheet...", nullptr, false, can_create))
      new_sheet = true;
    if (ImGui::MenuItem("Capture active sheet", nullptr, false,
                        can_create && has_rom_store)) {
      SetStatus(CaptureSheet());
    }
    ImGui::EndPopup();
  }
  if (library_.assets.empty()) {
    gui::DrawEmptyState({ICON_MD_LAYERS, "No scratch sheets",
                         "Drop a sheet here or create one.", nullptr, nullptr,
                         true});
  } else if (count == 0) {
    gui::DrawEmptyState({ICON_MD_FILTER_ALT_OFF, "No matching sheets",
                         "No scratch assets match the current filter.",
                         "Clear filter", [this]() { asset_filter_.clear(); },
                         true});
  }
  ImGui::EndChild();

  if (new_sheet)
    ImGui::OpenPopup("New scratch sheet");
  if (ImGui::BeginPopup("New scratch sheet")) {
    if (ImGui::IsWindowAppearing())
      ImGui::SetKeyboardFocusHere();
    const bool enter = ImGui::InputText("Name", &asset_name_,
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SliderInt("Color depth", &bpp_, 2, 4, "%d bpp");
    {
      gui::DisabledScope disabled(!can_create);
      const bool create = ImGui::Button("Create blank sheet");
      ImGui::SameLine();
      const bool capture =
          has_rom_store && ImGui::Button("Capture current sheet");
      if (can_create && (enter || create || capture)) {
        const auto status =
            capture
                ? CaptureSheet()
                : CreateBlankAsset(asset_name_, bpp_, DefaultPalette(bpp_), "");
        SetStatus(status);
        if (status.ok()) {
          asset_filter_.clear();
          ImGui::CloseCurrentPopup();
          if (open_in_pixel_editor_)
            open_in_pixel_editor_(selected_id_);
        }
      }
    }
    ImGui::EndPopup();
  }
  ImGui::EndChild();
}

void GraphicsScratchView::DrawPrimaryActions(GraphicsScratchAsset& asset) {
  const auto* binding = BindingFor(asset.id);
  const auto snapshot = sync_task_.GetSnapshot();
  const bool editing_in_canvas = state_->active_scratch_asset_id.has_value() &&
                                 *state_->active_scratch_asset_id == asset.id;

  bool first_btn = true;
  auto place_action = [&](const char* label) {
    if (!first_btn) {
      SameLineIfFits(SmallButtonWidth(label) + 4.0f);
    }
    first_btn = false;
  };

  if (open_in_pixel_editor_) {
    const char* edit_label = editing_in_canvas
                                 ? ICON_MD_BRUSH " Editing in Pixel Editor"
                                 : ICON_MD_BRUSH " Edit in Pixel Editor";
    place_action(edit_label);
    std::optional<gui::StyleColorGuard> active_guard;
    std::optional<gui::StyleColorGuard> txt_guard;
    if (editing_in_canvas) {
      const ImVec4 fill = gui::GetPrimaryVec4();
      active_guard.emplace(ImGuiCol_Button, fill);
      txt_guard.emplace(ImGuiCol_Text,
                        gui::TextColorForFill(fill, gui::GetTextPrimaryVec4(),
                                              gui::GetOnPrimaryVec4()));
    }
    if (ImGui::Button(edit_label)) {
      open_in_pixel_editor_(asset.id);
    }
    HOVER_HINT(
        "Open this 2/3/4bpp asset in the main Pixel Editor canvas with full "
        "tools, symmetry, selection transforms, and undo");
  }

  {
    const auto* store = ActiveSheetStore(*state_);
    const bool has_store = store != nullptr;
    const bool is_2bpp_rom =
        zelda3::GetGfxSheetStorageKind(state_->current_sheet_id) ==
        zelda3::GfxSheetStorageKind::kCompressed2bpp;
    const bool has_high_indices =
        std::any_of(asset.pixels.begin(), asset.pixels.end(),
                    [](uint8_t pixel) { return pixel > 7; });
    const bool can_stamp =
        !stroke_.has_value() && has_store && !is_2bpp_rom && !has_high_indices;

    const char* capture_label = ICON_MD_CAMERA_ALT " Capture Sheet";
    place_action(capture_label);
    {
      gui::DisabledScope disabled_capture(!load_ok_ || stroke_.has_value() ||
                                          !has_store);
      if (ImGui::Button(capture_label)) {
        const auto status = CaptureSheet();
        SetStatus(status);
        if (status.ok()) {
          viewer_status_ =
              absl::StrFormat("Captured Sheet $%02X", state_->current_sheet_id);
          viewer_status_is_error_ = false;
        }
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s", has_store ? "Capture active ROM sheet into a new scratch asset"
                          : "Load graphics in a ROM session to capture");
    }

    const char* stamp_label = ICON_MD_LAYERS " Stamp to Sheet";
    place_action(stamp_label);
    {
      gui::DisabledScope disabled_stamp(!can_stamp);
      if (ImGui::Button(stamp_label)) {
        const auto status = ApplyToSheet();
        SetStatus(status);
        if (status.ok()) {
          viewer_status_ = absl::StrFormat("Stamped onto Sheet $%02X",
                                           state_->current_sheet_id);
          viewer_status_is_error_ = false;
        }
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (!has_store) {
        ImGui::SetTooltip("Load a ROM session to stamp onto a sheet");
      } else if (is_2bpp_rom) {
        ImGui::SetTooltip(
            "Active Sheet $%02X is compressed 2bpp and cannot receive 3bpp "
            "stamps",
            state_->current_sheet_id);
      } else if (has_high_indices) {
        ImGui::SetTooltip(
            "This asset uses 4bpp color indices (8-15); only 3bpp indices 0-7 "
            "can stamp onto ROM sheets");
      } else {
        ImGui::SetTooltip(
            "Stamp this asset's pixels into active ROM Sheet $%02X (undoable)",
            state_->current_sheet_id);
      }
    }
  }

  {
    const char* export_label = ICON_MD_IMAGE " Export PNG";
    place_action(export_label);
    gui::DisabledScope disabled_export(stroke_.has_value());
    if (ImGui::Button(export_label)) {
      const auto path =
          util::FileDialogWrapper::ShowSaveFileDialog(asset.name, "png");
      if (!path.empty()) {
        const auto status = ExportAssetPng(asset.id, path);
        SetStatus(status);
        if (status.ok()) {
          viewer_status_ =
              "Exported " + std::filesystem::path(path).filename().string();
          viewer_status_is_error_ = false;
        }
      }
    }
    HOVER_HINT("Export a 128x32 indexed PNG using the active preview palette");
  }

  if (binding) {
    const char* sync_label = ICON_MD_SYNC " Save & Sync";
    place_action(sync_label);
    const bool sync_disabled =
        stroke_.has_value() || snapshot.running || pending_sync_.has_value();
    {
      gui::DisabledScope disabled_sync(sync_disabled);
      if (ImGui::Button(sync_label)) {
        SetStatus(SaveAndSyncSelected());
      }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "%s",
          stroke_.has_value()
              ? "Finish or cancel the active stroke before syncing"
          : (snapshot.running || pending_sync_.has_value())
              ? "A sync operation is already in progress"
              : "Stage this page into its .bin file, run the configured "
                "repository sync command, and roll back cleanly on failure");
    }

    if (snapshot.running) {
      const char* cancel_label = ICON_MD_STOP " Cancel";
      place_action(cancel_label);
      if (ImGui::Button(cancel_label)) {
        CancelSync();
      }
    }
  }

  DrawCustomSheetControls(asset);
  if (!viewer_status_.empty()) {
    ImGui::TextColored(
        viewer_status_is_error_ ? gui::GetErrorColor() : gui::GetSuccessColor(),
        "%s", viewer_status_.c_str());
  }
}

void GraphicsScratchView::DrawToolsAndActions(GraphicsScratchAsset& asset) {
  if (!ImGui::CollapsingHeader("Tools & Sheet Actions")) {
    return;
  }
  const uint64_t current_id = asset.id;
  const auto* binding = BindingFor(current_id);
  const auto snapshot = sync_task_.GetSnapshot();

  {
    gui::DisabledScope disabled_asset(stroke_.has_value());
    const float rename_btn_w = ImGui::CalcTextSize("Rename").x + 16.0f;
    ImGui::SetNextItemWidth(
        std::max(80.0f, ImGui::GetContentRegionAvail().x - rename_btn_w -
                            ImGui::GetStyle().ItemSpacing.x));
    const bool enter_rename =
        ImGui::InputText("##SelectedAssetRename", &rename_buffer_,
                         ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (enter_rename || ImGui::Button("Rename")) {
      SetStatus(RenameSelected(rename_buffer_));
    }

    if (ImGui::SmallButton("Duplicate")) {
      SetStatus(DuplicateSelected());
    }
    SameLineIfFits(SmallButtonWidth("Save library"));
    if (ImGui::SmallButton("Save library")) {
      const auto status = Flush();
      SetStatus(status);
      if (status.ok()) {
        viewer_status_ = "Saved scratch library";
        viewer_status_is_error_ = false;
      }
    }
    SameLineIfFits(SmallButtonWidth("Export BIN"));
    if (ImGui::SmallButton("Export BIN")) {
      if (const auto* active = AssetById(current_id)) {
        const auto path =
            util::FileDialogWrapper::ShowSaveFileDialog(active->name, "bin");
        if (!path.empty()) {
          SetStatus(ExportAssetBin(active->id, path));
        }
      }
    }
    SameLineIfFits(SmallButtonWidth("Remove"));
    {
      auto* active = AssetById(current_id);
      const bool remove_disabled = !active || IsAssetSyncing(current_id);
      if (confirm_remove_asset_id_ == current_id && !remove_disabled) {
        if (!ImGui::GetIO().WantTextInput &&
            !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
            ImGui::IsKeyPressed(ImGuiKey_Escape)) {
          confirm_remove_asset_id_ = 0;
        }
        bool confirmed = false;
        {
          const ImVec4 fill = gui::GetErrorVec4();
          gui::StyleColorGuard danger_btn(ImGuiCol_Button, fill);
          gui::StyleColorGuard danger_txt(
              ImGuiCol_Text,
              gui::TextColorForFill(fill, gui::GetTextPrimaryVec4(),
                                    gui::GetOnPrimaryVec4()));
          confirmed = ImGui::SmallButton("Confirm Remove");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Cancel##CancelRemove")) {
          confirm_remove_asset_id_ = 0;
        }
        if (confirmed && active) {
          confirm_remove_asset_id_ = 0;
          auto before = library_;
          library_.assets.erase(
              std::remove_if(library_.assets.begin(), library_.assets.end(),
                             [current_id](const auto& entry) {
                               return entry.id == current_id;
                             }),
              library_.assets.end());
          custom_bindings_.erase(current_id);
          preview_palette_overrides_.erase(current_id);
          dirty_asset_ids_.erase(current_id);
          failed_sync_asset_ids_.erase(current_id);
          state_->CloseScratchAssetInPixelEditor(current_id);
          selected_id_ =
              library_.assets.empty() ? 0 : library_.assets.front().id;
          SyncRenameBuffer();
          SetStatus(Record(std::move(before), current_id));
          return;
        }
      } else {
        {
          gui::DisabledScope disable_remove(remove_disabled);
          if (ImGui::SmallButton("Remove") && active) {
            confirm_remove_asset_id_ = current_id;
          }
        }
        if (remove_disabled &&
            ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          ImGui::SetTooltip("Wait for active sync to finish before removing.");
        }
      }
    }
  }

  if (binding) {
    ImGui::Separator();
    {
      const bool replace_disabled =
          stroke_.has_value() || snapshot.running || pending_sync_.has_value();
      {
        gui::DisabledScope disabled_sync(replace_disabled);
        if (ImGui::SmallButton("Replace page...")) {
          SetStatus(PickReplacementPage(current_id));
        }
      }
      if (replace_disabled &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            "%s", stroke_.has_value()
                      ? "Finish or cancel the active stroke first."
                      : "Wait for active sync to finish before replacing.");
      }
    }
    if (ImGui::TreeNode("Copy tile from another page")) {
      auto* storage = ImGui::GetStateStorage();
      const auto source_key = ImGui::GetID("donorIndex");
      const auto from_key = ImGui::GetID("fromTile");
      const auto to_key = ImGui::GetID("toTile");
      int donor_index = storage->GetInt(source_key, -1);
      int from = storage->GetInt(from_key);
      int to = storage->GetInt(to_key);
      const auto* donor =
          (donor_index >= 0 &&
           donor_index < static_cast<int>(library_.assets.size()))
              ? &library_.assets[donor_index]
              : nullptr;
      if (ImGui::BeginCombo("Source page", donor ? donor->name.c_str()
                                                 : "Choose an open page")) {
        for (const auto& item : library_.assets) {
          gui::IdScope item_scope(static_cast<int>(item.id));
          if (ImGui::Selectable(item.name.c_str(),
                                donor && item.id == donor->id)) {
            donor = &item;
            storage->SetInt(source_key,
                            static_cast<int>(&item - library_.assets.data()));
          }
        }
        ImGui::EndCombo();
      }
      if (ImGui::InputInt("Source tile (hex)", &from, 1, 16,
                          ImGuiInputTextFlags_CharsHexadecimal)) {
        storage->SetInt(from_key, from);
      }
      if (ImGui::InputInt("Destination tile (hex)", &to, 1, 16,
                          ImGuiInputTextFlags_CharsHexadecimal)) {
        storage->SetInt(to_key, to);
      }
      if (ImGui::Button("Copy 8x8 tile")) {
        SetStatus(CopyTileFrom(donor ? donor->id : 0, from, to));
      }
      ImGui::TreePop();
    }
  }

  if (const auto* current = Selected()) {
    ImGui::Separator();
    DrawColorIdSwap(*current);
  }
}

void GraphicsScratchView::DrawMetadataAndStorage(
    const GraphicsScratchAsset& asset) {
  if (!ImGui::CollapsingHeader("Metadata & Storage")) {
    return;
  }
  const auto* binding = BindingFor(asset.id);
  const auto snapshot = sync_task_.GetSnapshot();

  {
    gui::ScopedTabularFont tabular;
    ImGui::TextDisabled("Asset ID: %llu  |  %dbpp  |  %d/64 tiles (128x32 px)",
                        static_cast<unsigned long long>(asset.id), asset.bpp,
                        asset.TileCount());
  }
  if (!asset.source.empty()) {
    ImGui::TextWrapped("Source: %s", asset.source.c_str());
  }
  if (!asset.source_path.empty()) {
    ImGui::TextWrapped("BIN Path: %s", asset.source_path.c_str());
    gui::ScopedTabularFont tabular;
    ImGui::TextDisabled("Offset: 0x%llX  |  Chunk: %zu B",
                        static_cast<unsigned long long>(asset.source_offset),
                        asset.original_chunk.size());
  }
  if (binding) {
    ImGui::Separator();
    ImGui::TextColored(gui::GetPrimaryVec4(),
                       ICON_MD_PALETTE " Custom Manifest: %s",
                       binding->asset_label.c_str());
    if (!binding->page_label.empty()) {
      gui::ScopedTabularFont tabular;
      ImGui::TextDisabled("Page 0x%04llX (%zu/%zu): %s",
                          static_cast<unsigned long long>(binding->page_offset),
                          binding->page_index + 1, binding->page_count,
                          binding->page_label.c_str());
    }
    if (binding->oosg_global_sheet) {
      gui::ScopedTabularFont tabular;
      ImGui::TextDisabled("Global Sheet: $%02X", *binding->oosg_global_sheet);
    }
    if (!binding->palette_label.empty()) {
      ImGui::TextDisabled("Palette: %s", binding->palette_label.c_str());
    }
    if (binding->editable_tiles != UINT64_MAX) {
      ImGui::TextDisabled("Shaded tiles are reserved by the game.");
    }
    if (!snapshot.output.empty() && ImGui::TreeNode("Sync Log")) {
      ImGui::BeginChild("##ScratchSyncLog", ImVec2(0, 120),
                        ImGuiChildFlags_Borders);
      ImGui::TextUnformatted(snapshot.output.c_str());
      ImGui::EndChild();
      ImGui::TreePop();
    }
  }
  ImGui::Separator();
  ImGui::TextWrapped("Library: %s", path_.c_str());
  if (ImGui::TreeNode("Import from raw BIN")) {
    gui::DisabledScope disabled_library(!load_ok_ || stroke_.has_value());
    ImGui::InputText("Import name", &asset_name_);
    ImGui::SliderInt("Import color depth", &bpp_, 2, 4, "%d bpp");
    ImGui::InputText("BIN path", &bin_path_);
    ImGui::InputInt("BIN byte offset", &bin_offset_);
    bin_offset_ = std::max(0, bin_offset_);
    if (ImGui::Button("Import 64 tiles from BIN")) {
      auto path = bin_path_;
      if (path.empty())
        path = util::FileDialogWrapper::ShowOpenFileDialog();
      if (!path.empty())
        SetStatus(ImportBin(path, bpp_, bin_offset_));
    }
    ImGui::TreePop();
  }
}

void GraphicsScratchView::DrawSelectedAsset() {
  auto* asset = Selected();
  ImGui::BeginChild("##ScratchSelected", ImVec2(0, 0), ImGuiChildFlags_None);
  if (!asset) {
    ImGui::TextDisabled("Select or create a scratch asset");
    const bool has_rom_store =
        state_ != nullptr && ActiveSheetStore(*state_) != nullptr;
    if (load_ok_ && has_rom_store &&
        ImGui::Button(ICON_MD_CAMERA_ALT " Capture Active Sheet")) {
      SetStatus(CaptureSheet());
    }
    ImGui::EndChild();
    return;
  }
  SyncRenameBuffer();

  const auto* binding = BindingFor(asset->id);
  {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextUnformatted(asset->name.c_str());
  }
  const std::string role_badge =
      binding ? absl::StrFormat("%dbpp · Custom", asset->bpp)
              : (IsProjectSourcePage(asset->id)
                     ? absl::StrFormat("%dbpp · Source", asset->bpp)
                     : (IsPreviewBridgeAsset(asset->id)
                            ? absl::StrFormat("%dbpp · Preview", asset->bpp)
                            : absl::StrFormat("%dbpp", asset->bpp)));
  SameLineIfFits(ImGui::CalcTextSize(role_badge.c_str()).x);
  ImGui::TextColored(gui::GetPrimaryVec4(), "%s", role_badge.c_str());
  if (IsAssetDirty(asset->id)) {
    SameLineIfFits(ImGui::CalcTextSize("· Unsaved").x);
    ImGui::TextColored(gui::GetWarningColor(), "· Unsaved");
  }
  if (!asset->source.empty()) {
    gui::TextWrapScope wrap_scope(0.0f);
    ImGui::TextDisabled("%s", asset->source.c_str());
  }

  DrawPrimaryActions(*asset);
  asset = Selected();
  if (!asset) {
    ImGui::EndChild();
    return;
  }

  ImGui::Separator();
  DrawPixels(*asset);
  DrawAssociatedPreview();
  DrawToolsAndActions(*asset);
  asset = Selected();
  if (asset) {
    DrawMetadataAndStorage(*asset);
  }
  ImGui::EndChild();
}

void GraphicsScratchView::Draw(bool* p_open) {
  (void)p_open;
  PollSync().IgnoreError();
  FinishGesture();
  RetireUnusedAssetBitmaps();
  const float avail_x = ImGui::GetContentRegionAvail().x;
  const float avail_y = ImGui::GetContentRegionAvail().y;
  const bool compact_stacked = avail_x < gui::ScaledPx(460.0f);

  float draw_list_w = scratch_list_width_;
  const float splitter_w = gui::ScaledPx(gui::UIConfig::kSplitterWidth);
  const float min_viewer_w = gui::ScaledPx(220.0f);
  const float effective_max_w = std::max(
      kMinScratchListWidth,
      std::min(kMaxScratchListWidth, avail_x - splitter_w - min_viewer_w));
  if (!compact_stacked) {
    draw_list_w =
        std::clamp(scratch_list_width_, kMinScratchListWidth, effective_max_w);
  }

  DrawAssetLibrary(compact_stacked, draw_list_w);
  if (!compact_stacked) {
    ImGui::SameLine(0.0f, 0.0f);
    float splitter_size = draw_list_w;
    gui::VerticalPanelSplitterOptions splitter_opts;
    splitter_opts.width = splitter_w;
    splitter_opts.reset_value = kDefaultScratchListWidth;
    splitter_opts.show_width_tooltip = true;
    const ImVec2 splitter_pos = ImGui::GetCursorScreenPos();
    const float splitter_h = std::max(1.0f, avail_y);
    const gui::PanelSplitterResult split_res = gui::DrawVerticalPanelSplitter(
        "##ScratchListSplitter", splitter_h, &splitter_size,
        kMinScratchListWidth, effective_max_w, splitter_opts);
    gui::AutoRegisterLastItem("splitter", "ScratchListSplitter");
    if (split_res.hovered || split_res.active) {
      ImVec4 hi = gui::GetPrimaryVec4();
      hi.w = split_res.active ? 0.95f : 0.78f;
      const float mid_x = splitter_pos.x + splitter_w * 0.5f;
      ImGui::GetWindowDrawList()->AddLine(
          ImVec2(mid_x, splitter_pos.y + 4.0f),
          ImVec2(mid_x, splitter_pos.y + std::max(5.0f, splitter_h - 4.0f)),
          ImGui::GetColorU32(hi), split_res.active ? 3.0f : 2.0f);
    }
    if (split_res.reset_requested) {
      set_scratch_list_width(kDefaultScratchListWidth);
    } else if (split_res.dragging) {
      set_scratch_list_width(splitter_size);
    }
    ImGui::SameLine(0.0f, 0.0f);
  }
  DrawSelectedAsset();
}

}  // namespace yaze::editor
