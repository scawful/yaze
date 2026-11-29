#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"

#include <algorithm>
#include <filesystem>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/editor/graphics/graphics_scratch_storage.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/graphics_undo_actions.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/drag_drop.h"
#include "app/gui/core/style.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "util/file_util.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "util/platform_paths.h"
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

uint64_t HashScratchAssetVisual(const GraphicsScratchAsset& asset) {
  uint64_t hash = 1469598103934665603ULL;
  hash = (hash ^ static_cast<uint64_t>(asset.bpp)) * 1099511628211ULL;
  for (const auto pixel : asset.pixels)
    hash = (hash ^ pixel) * 1099511628211ULL;
  for (const auto color : asset.palette)
    hash = (hash ^ color) * 1099511628211ULL;
  return hash;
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
              GraphicsScratchLibrary after, uint64_t modified_asset_id)
      : owner_(owner),
        before_(std::move(before)),
        after_(std::move(after)),
        modified_asset_id_(modified_asset_id) {}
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
    // IDs are never reused, including after undoing a creation.
    const uint64_t next_id = owner_->library_.next_id;
    owner_->library_ = library;
    owner_->library_.next_id = std::max(next_id, library.next_id);
    owner_->RefreshPublishedBaselines();
    owner_->dirty_ = true;
    if (modified_asset_id_ != 0)
      owner_->dirty_asset_ids_.insert(modified_asset_id_);
    ++owner_->revision_;
    owner_->rename_asset_id_ = 0;
    if (modified_asset_id_ != 0 && owner_->on_asset_mutated_) {
      owner_->on_asset_mutated_(modified_asset_id_);
    }
    return absl::OkStatus();
  }
  GraphicsScratchView* owner_;
  GraphicsScratchLibrary before_;
  GraphicsScratchLibrary after_;
  uint64_t modified_asset_id_ = 0;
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
  const auto expected =
      existed_ ? std::optional<std::string>(loaded_bytes_) : std::nullopt;
  ASSIGN_OR_RETURN(loaded_bytes_, graphics_scratch_storage::SaveLibrary(
                                      path_, library_, expected));
  existed_ = true;
  dirty_ = false;
  dirty_asset_ids_.clear();
  return absl::OkStatus();
}

GraphicsScratchAsset* GraphicsScratchView::AssetById(uint64_t asset_id) {
  for (auto& asset : library_.assets)
    if (asset.id == asset_id)
      return &asset;
  return nullptr;
}

const GraphicsScratchAsset* GraphicsScratchView::AssetById(
    uint64_t asset_id) const {
  for (const auto& asset : library_.assets)
    if (asset.id == asset_id)
      return &asset;
  return nullptr;
}

bool GraphicsScratchView::SelectAsset(uint64_t asset_id) {
  auto* asset = AssetById(asset_id);
  if (!asset)
    return false;
  selected_id_ = asset_id;
  SyncRenameBuffer();
  return true;
}

void GraphicsScratchView::SyncRenameBuffer() {
  const auto* asset = Selected();
  if (!asset) {
    rename_asset_id_ = 0;
    rename_buffer_.clear();
    return;
  }
  if (rename_asset_id_ != asset->id) {
    rename_asset_id_ = asset->id;
    rename_buffer_ = asset->name;
  }
}

GraphicsScratchAsset* GraphicsScratchView::Selected() {
  return AssetById(selected_id_);
}

const GraphicsScratchAsset* GraphicsScratchView::Selected() const {
  return AssetById(selected_id_);
}

const GraphicsScratchView::CustomSheetBinding* GraphicsScratchView::BindingFor(
    uint64_t asset_id) const {
  const auto it = custom_bindings_.find(asset_id);
  return it == custom_bindings_.end() ? nullptr : &it->second;
}

const GraphicsScratchView::CustomSheetBinding*
GraphicsScratchView::SelectedBinding() const {
  const auto* asset = Selected();
  return asset ? BindingFor(asset->id) : nullptr;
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

bool GraphicsScratchView::CanEditPixel(uint64_t asset_id, int x, int y) const {
  const auto* asset = AssetById(asset_id);
  if (!asset || !asset->ContainsPixel(x, y))
    return false;
  const auto* binding = BindingFor(asset_id);
  return !binding ||
         (binding->editable_tiles & (uint64_t{1} << ((y / 8) * 16 + x / 8)));
}

bool GraphicsScratchView::IsColorAllowedForAsset(uint64_t asset_id,
                                                 int index) const {
  const auto* asset = AssetById(asset_id);
  if (!asset) {
    return false;
  }
  if (index < 0 || index >= (1 << asset->bpp)) {
    return false;
  }
  const auto* binding = BindingFor(asset->id);
  if (!binding) {
    return true;
  }
  return core::IsCustomGfxIndexAllowed(binding->allowed_index_mask, index);
}

bool GraphicsScratchView::IsColorAllowedForSelected(int index) const {
  return IsColorAllowedForAsset(selected_id_, index);
}

void GraphicsScratchView::EnsureSelectedColorAllowed(
    const GraphicsScratchAsset& asset) {
  const int max_colors = 1 << asset.bpp;
  color_ = std::clamp(color_, 0, max_colors - 1);
  if (IsColorAllowedForSelected(color_)) {
    return;
  }
  for (int i = 1; i < max_colors; ++i) {
    if (IsColorAllowedForSelected(i)) {
      color_ = i;
      return;
    }
  }
  if (IsColorAllowedForSelected(0)) {
    color_ = 0;
  }
}

absl::StatusOr<uint64_t> GraphicsScratchView::CreateCharacterDraft(
    GraphicsScratchAsset asset) {
  RETURN_IF_ERROR(PrepareCommand());
  asset.source_path.clear();
  asset.source_offset = 0;
  asset.original_chunk.clear();
  asset.source = "Character proposal draft";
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
  external_stroke_active_ = true;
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
  const auto* prev = [&]() -> const GraphicsScratchAsset* {
    for (const auto& entry : before.assets)
      if (entry.id == asset_id)
        return &entry;
    return nullptr;
  }();
  const auto* curr = AssetById(asset_id);
  if (prev && curr && prev->pixels == curr->pixels &&
      prev->palette == curr->palette) {
    return;
  }
  Record(std::move(before), asset_id).IgnoreError();
}

absl::Status GraphicsScratchView::Record(GraphicsScratchLibrary before,
                                         uint64_t modified_asset_id) {
  const bool transient_preview =
      modified_asset_id != 0 &&
      preview_bridge_assets_.contains(modified_asset_id);
  if (!transient_preview) {
    dirty_ = true;
  }
  if (modified_asset_id != 0)
    dirty_asset_ids_.insert(modified_asset_id);
  ++revision_;
  history_->Push(std::make_unique<LibraryEdit>(this, std::move(before),
                                               library_, modified_asset_id));
  if (modified_asset_id != 0 && on_asset_mutated_) {
    on_asset_mutated_(modified_asset_id);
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
  asset.name = asset_name_;
  asset.bpp = bpp_;
  const auto pixels = store->Sheet(state_->current_sheet_id);
  asset.pixels.assign(pixels.begin(), pixels.end());
  asset.source = "Sheet " + std::to_string(state_->current_sheet_id);
  asset.palette = DefaultPalette(asset.bpp);
  const auto& bitmap = gfx::Arena::Get().gfx_sheets()[state_->current_sheet_id];
  if (const auto* target = state_->SourceTarget()) {
    for (size_t i = 0; i < target->palette.size() && i < 16; ++i)
      asset.palette[i] = target->palette[i].snes();
  } else if (const auto* colors =
                 platform::GetSurfacePalette(bitmap.surface())) {
    for (int i = 0; i < colors->ncolors && i < 8; ++i) {
      const auto& c = colors->colors[i];
      asset.palette[i] = (c.r >> 3) | ((c.g >> 3) << 5) | ((c.b >> 3) << 10);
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
    const std::string& name, uint16_t tile_index,
    const std::array<uint8_t, 64>& tile_pixels,
    const gfx::SnesPalette& palette) {
  if (!load_ok_) {
    PrepareCommand().IgnoreError();
  }
  // Preview bridge buffers operate in-memory even if no scratch JSON exists.
  load_ok_ = true;
  const uint16_t clamped_tile = static_cast<uint16_t>(tile_index % 64);
  const int tile_x = (clamped_tile % 16) * 8;
  const int tile_y = (clamped_tile / 16) * 8;

  std::array<uint16_t, 16> words = DefaultPalette(4);
  for (size_t i = 0; i < palette.size() && i < 16; ++i) {
    words[i] = palette[i].snes();
  }

  auto write_tile = [&](GraphicsScratchAsset& asset) {
    asset.bpp = 4;
    asset.palette = words;
    if (asset.pixels.size() != 128 * 32) {
      asset.pixels.assign(128 * 32, 0);
    }
    for (int py = 0; py < 8; ++py) {
      for (int px = 0; px < 8; ++px) {
        asset.pixels[static_cast<size_t>(tile_y + py) * 128 + tile_x + px] =
            static_cast<uint8_t>(tile_pixels[static_cast<size_t>(py) * 8 + px] &
                                 0x0F);
      }
    }
  };

  for (auto& existing : library_.assets) {
    if (preview_bridge_assets_.contains(existing.id) && existing.name == name) {
      write_tile(existing);
      selected_id_ = existing.id;
      SyncRenameBuffer();
      ++revision_;
      return existing.id;
    }
  }

  GraphicsScratchAsset asset;
  asset.name = name.empty() ? "4bpp Preview" : name;
  asset.bpp = 4;
  asset.source = "Project Graphics Preview";
  write_tile(asset);
  RETURN_IF_ERROR(library_.Add(std::move(asset)));
  const uint64_t new_id = library_.assets.back().id;
  preview_bridge_assets_.insert(new_id);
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
  if (!binding && !snapshot.started) {
    return;
  }
  ImGui::Separator();
  if (binding) {
    ImGui::TextColored(gui::GetInfoColor(), ICON_MD_PALETTE " Custom Sheet: %s",
                       binding->asset_label.c_str());
    if (!binding->page_label.empty()) {
      ImGui::TextDisabled("Page 0x%04llX: %s",
                          static_cast<unsigned long long>(binding->page_offset),
                          binding->page_label.c_str());
    }
    if (binding->editable_tiles != UINT64_MAX)
      ImGui::TextDisabled("Shaded tiles are reserved by the game.");
    if (!binding->palette_label.empty()) {
      ImGui::TextDisabled("Palette: %s", binding->palette_label.c_str());
    }
    {
      gui::DisabledScope disabled_sync(
          stroke_.has_value() || snapshot.running || pending_sync_.has_value());
      if (ImGui::Button("Replace page..."))
        SetStatus(PickReplacementPage(asset.id));
      ImGui::SameLine();
      if (ImGui::Button(ICON_MD_SYNC " Save & Sync to Repo")) {
        SetStatus(SaveAndSyncSelected());
      }
      HOVER_HINT(
          "Stage this page into its .bin file, run the configured repository "
          "sync command, and roll back the .bin cleanly if sync fails or is "
          "canceled");
    }
    if (ImGui::TreeNode("Copy tile from another page")) {
      auto* storage = ImGui::GetStateStorage();
      const auto source_key = ImGui::GetID("donorIndex");
      const auto from_key = ImGui::GetID("fromTile"),
                 to_key = ImGui::GetID("toTile");
      int donor_index = storage->GetInt(source_key, -1);
      int from = storage->GetInt(from_key), to = storage->GetInt(to_key);
      const auto* donor =
          donor_index >= 0 && donor_index < library_.assets.size()
              ? &library_.assets[donor_index]
              : nullptr;
      if (ImGui::BeginCombo("Source page", donor ? donor->name.c_str()
                                                 : "Choose an open page")) {
        for (const auto& item : library_.assets) {
          ImGui::PushID(static_cast<int>(item.id));
          if (ImGui::Selectable(item.name.c_str(),
                                donor && item.id == donor->id)) {
            donor = &item;
            storage->SetInt(source_key,
                            static_cast<int>(&item - library_.assets.data()));
          }
          ImGui::PopID();
        }
        ImGui::EndCombo();
      }
      if (ImGui::InputInt("Source tile (hex)", &from, 1, 16,
                          ImGuiInputTextFlags_CharsHexadecimal))
        storage->SetInt(from_key, from);
      if (ImGui::InputInt("Destination tile (hex)", &to, 1, 16,
                          ImGuiInputTextFlags_CharsHexadecimal))
        storage->SetInt(to_key, to);
      if (ImGui::Button("Copy 8x8 tile"))
        SetStatus(CopyTileFrom(donor ? donor->id : 0, from, to));
      ImGui::TreePop();
    }
    if (snapshot.running) {
      ImGui::SameLine();
      if (ImGui::Button(ICON_MD_STOP " Cancel Sync")) {
        CancelSync();
      }
    }
  }
  if (snapshot.started) {
    if (snapshot.running) {
      ImGui::TextColored(gui::GetInfoColor(), "Syncing %s...",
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
    if (!snapshot.output.empty()) {
      if (ImGui::TreeNode("Sync Log")) {
        ImGui::BeginChild("##ScratchSyncLog", ImVec2(0, 120),
                          ImGuiChildFlags_Borders);
        ImGui::TextUnformatted(snapshot.output.c_str());
        ImGui::EndChild();
        ImGui::TreePop();
      }
    }
  } else if (!sync_error_.empty()) {
    ImGui::TextColored(gui::GetErrorColor(), ICON_MD_ERROR " Sync failed: %s",
                       sync_error_.c_str());
  }
}

void GraphicsScratchView::DrawPixels(GraphicsScratchAsset& asset) {
  gui::AutoWidgetScope scratch_scope("Graphics/Scratch");
  EnsureSelectedColorAllowed(asset);
  const auto* binding = BindingFor(asset.id);
  const int color_count = 1 << asset.bpp;
  const uint16_t depth_mask = core::CustomGfxFullIndexMask(asset.bpp);

  ImGui::SetNextItemWidth(gui::ScaledPx(160.0f));
  ImGui::SliderFloat("Zoom", &zoom_, 2, 8, "%.0fx");
  ImGui::SameLine();
  ImGui::Checkbox("8x8 Grid", &show_grid_8x8_);
  ImGui::SameLine();
  ImGui::Checkbox("16x16 Grid", &show_grid_16x16_);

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
      ImGui::SameLine(0.0f, 3.0f);
    }
    const bool allowed = !binding || core::IsCustomGfxIndexAllowed(
                                         binding->allowed_index_mask, i);
    const uint16_t c = asset.palette[i];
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
    dl->AddRectFilled(pos, end, ImGui::ColorConvertFloat4ToU32(swatch_col),
                      2.0f);
    if (!allowed) {
      dl->AddLine(pos, end, IM_COL32(220, 50, 50, 230), 2.0f);
      dl->AddRect(pos, end, IM_COL32(180, 60, 60, 200), 2.0f);
    } else if (color_ == i) {
      dl->AddRect(pos, end, IM_COL32(255, 255, 255, 255), 2.0f, 2.5f);
    } else {
      dl->AddRect(pos, end, IM_COL32(90, 90, 90, 200), 2.0f, 1.0f);
    }
    const std::string idx_text = absl::StrFormat("%X", i);
    const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
    dl->AddText(
        ImVec2(pos.x + 6.0f, pos.y + 4.0f),
        luma > 0.55f ? IM_COL32(15, 15, 15, 235) : IM_COL32(245, 245, 245, 235),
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

  ImGui::BeginChild("ScratchPixels", ImVec2(0, 32 * zoom_ + 24),
                    ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
  const auto origin = ImGui::GetCursorScreenPos();
  ImGui::InvisibleButton(
      "Pixels", ImVec2(128 * zoom_, 32 * zoom_),
      ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
  gui::AutoRegisterLastItem("canvas", "ScratchPixels");
  auto* draw = ImGui::GetWindowDrawList();
  gfx::Bitmap* cached_bitmap = EnsureAssetBitmap(asset);
  if (cached_bitmap && cached_bitmap->texture()) {
    draw->AddImage((ImTextureID)(intptr_t)cached_bitmap->texture(), origin,
                   ImVec2(origin.x + 128 * zoom_, origin.y + 32 * zoom_),
                   ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);
  } else {
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 128; ++x) {
        const uint16_t c = asset.palette[asset.pixels[y * 128 + x]];
        const auto color =
            IM_COL32((c & 31) * 255 / 31, ((c >> 5) & 31) * 255 / 31,
                     ((c >> 10) & 31) * 255 / 31, 255);
        // Pixel cells must share hard edges at fractional zoom. ImGui 1.93
        // antialiases AddRectFilled when its bounds are fractional.
        draw->PrimReserve(6, 4);
        draw->PrimRect(
            ImVec2(origin.x + x * zoom_, origin.y + y * zoom_),
            ImVec2(origin.x + (x + 1) * zoom_, origin.y + (y + 1) * zoom_),
            color);
      }
    }
  }
  DrawReservedTiles(asset.id, draw, origin, zoom_);
  if (show_grid_8x8_) {
    const ImU32 grid8_col = IM_COL32(255, 255, 255, 45);
    for (int x = 8; x < 128; x += 8) {
      if (show_grid_16x16_ && (x % 16 == 0)) {
        continue;
      }
      const float px = origin.x + x * zoom_;
      draw->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + 32 * zoom_),
                    grid8_col, 1.0f);
    }
    for (int y = 8; y < 32; y += 8) {
      if (show_grid_16x16_ && (y % 16 == 0)) {
        continue;
      }
      const float py = origin.y + y * zoom_;
      draw->AddLine(ImVec2(origin.x, py), ImVec2(origin.x + 128 * zoom_, py),
                    grid8_col, 1.0f);
    }
  }
  if (show_grid_16x16_) {
    const ImU32 grid16_col = IM_COL32(255, 255, 255, 115);
    for (int x = 16; x < 128; x += 16) {
      const float px = origin.x + x * zoom_;
      draw->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + 32 * zoom_),
                    grid16_col, 1.5f);
    }
    const float mid_y = origin.y + 16 * zoom_;
    draw->AddLine(ImVec2(origin.x, mid_y),
                  ImVec2(origin.x + 128 * zoom_, mid_y), grid16_col, 1.5f);
  }
  int hovered_x = -1;
  int hovered_y = -1;
  int hovered_idx = -1;
  if (ImGui::IsItemHovered()) {
    const auto mouse = ImGui::GetMousePos();
    const int x = static_cast<int>((mouse.x - origin.x) / zoom_);
    const int y = static_cast<int>((mouse.y - origin.y) / zoom_);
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
      if (CanEditPixel(asset.id, x, y) &&
          ImGui::IsMouseDown(ImGuiMouseButton_Left) && pixel != color_) {
        if (!binding || core::IsCustomGfxIndexAllowed(
                            binding->allowed_index_mask, color_)) {
          if (!stroke_) {
            stroke_ = library_;
            stroke_asset_id_ = asset.id;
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
  ImGui::EndChild();
  if (hovered_x >= 0) {
    const int tile_idx = (hovered_y / 8) * 16 + (hovered_x / 8);
    ImGui::TextDisabled("Cursor: (%d, %d) | Tile 0x%02X | Index %d (0x%X)",
                        hovered_x, hovered_y, tile_idx, hovered_idx,
                        hovered_idx);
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
  const uint64_t hash = HashScratchAssetVisual(asset);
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
    const uint16_t c = asset.palette[i];
    colors[i] = {static_cast<Uint8>((c & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 5) & 31) * 255 / 31),
                 static_cast<Uint8>(((c >> 10) & 31) * 255 / 31),
                 static_cast<Uint8>(255)};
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
  gfx::Bitmap* bitmap = EnsureAssetBitmap(asset);
  if (bitmap && bitmap->texture()) {
    draw->AddImage((ImTextureID)(intptr_t)bitmap->texture(), origin,
                   ImVec2(origin.x + width, origin.y + height), ImVec2(0, 0),
                   ImVec2(1, 1), IM_COL32_WHITE);
    return;
  }
  const float sx = width / 128.0f;
  const float sy = height / 32.0f;
  for (int y = 0; y < 32; y += 2) {
    for (int x = 0; x < 128; x += 2) {
      const uint16_t c = asset.palette[asset.pixels[y * 128 + x]];
      const ImU32 color =
          IM_COL32((c & 31) * 255 / 31, ((c >> 5) & 31) * 255 / 31,
                   ((c >> 10) & 31) * 255 / 31, 255);
      draw->AddRectFilled(
          ImVec2(origin.x + x * sx, origin.y + y * sy),
          ImVec2(origin.x + (x + 2) * sx, origin.y + (y + 2) * sy), color);
    }
  }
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

void GraphicsScratchView::DrawAssetLibrary(bool compact_stacked) {
  const ImVec2 shelf_size =
      compact_stacked
          ? ImVec2(0,
                   std::min(220.0f, ImGui::GetContentRegionAvail().y * 0.48f))
          : ImVec2(220, 0);
  ImGui::BeginChild("##ScratchLibrary", shelf_size, ImGuiChildFlags_Borders);
  AcceptSheetDrops();
  ImGui::TextUnformatted("Scratch Library");
  ImGui::SameLine();
  const bool can_create = load_ok_ && !stroke_.has_value();
  bool new_sheet = false;
  {
    gui::DisabledScope disabled(!can_create);
    new_sheet = ImGui::SmallButton(ICON_MD_ADD " New");
  }
  if (!error_.empty())
    ImGui::TextColored(gui::GetWarningColor(), "%s", error_.c_str());
  ImGui::SetNextItemWidth(-1);
  const bool filter_changed = ImGui::InputTextWithHint(
      "##ScratchFilter", "Filter by name or source", &asset_filter_);
  ImGui::Separator();
  ImGui::BeginChild("##ScratchAssetList", ImVec2(0, 0), ImGuiChildFlags_None);
  AcceptSheetDrops();
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImU32 dirty_col =
      ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.warning));
  const ImU32 active_canvas_col =
      ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.accent));
  RefreshAssetFilter(filter_changed);
  const bool filtering = !asset_filter_.empty();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float row_height =
      2 * (ImGui::GetTextLineHeight() + style.FramePadding.y) +
      style.ItemInnerSpacing.y;
  const int count = static_cast<int>(filtering ? filtered_asset_indices_.size()
                                               : library_.assets.size());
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
        if (ImGui::MenuItem("Edit pixels", nullptr, false,
                            static_cast<bool>(open_in_pixel_editor_))) {
          selected_id_ = asset.id;
          SyncRenameBuffer();
          open_in_pixel_editor_(asset.id);
        }
        if (ImGui::MenuItem("New sheet...", nullptr, false, can_create))
          new_sheet = true;
        ImGui::EndPopup();
      }
      const float thumb_w = std::min(88.0f, (row_max.x - row_min.x) * 0.36f);
      const float thumb_h = std::min(row_height, thumb_w * 0.25f);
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
      const std::string meta =
          binding ? absl::StrFormat("%dbpp | Custom", asset.bpp)
                  : absl::StrFormat("%dbpp", asset.bpp);
      DrawClippedEllipsisText(
          draw, ImVec2(text_pos.x, text_pos.y + ImGui::GetTextLineHeight() + 1),
          max_text_w,
          in_pixel_editor ? active_canvas_col
                          : ImGui::GetColorU32(ImGuiCol_TextDisabled),
          in_pixel_editor ? (meta + " | Editing") : meta);
      if (IsAssetDirty(asset.id)) {
        draw->AddCircleFilled(ImVec2(row_max.x - 8, row_min.y + 12), 4.0f,
                              dirty_col);
      }
      if (hovered && gui::TileSelectorWidget::ShouldShowHoverTooltip(
                         state_ && state_->show_pixel_info_tooltip,
                         ImGui::GetIO().KeyAlt)) {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(asset.name.c_str());
        if (!asset.source.empty())
          ImGui::TextUnformatted(asset.source.c_str());
        ImGui::EndTooltip();
      }
    }
  }
  if (ImGui::BeginPopupContextWindow(
          "##ScratchLibraryActions",
          ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
    if (ImGui::MenuItem("New sheet...", nullptr, false, can_create))
      new_sheet = true;
    ImGui::EndPopup();
  }
  if (library_.assets.empty()) {
    ImGui::TextDisabled("Drop a sheet here or create one.");
  } else if (count == 0) {
    ImGui::TextDisabled("No matching sheets");
    if (ImGui::SmallButton("Clear filter"))
      asset_filter_.clear();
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
      const bool capture = ImGui::Button("Capture current sheet");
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

void GraphicsScratchView::DrawSelectedAsset() {
  auto* asset = Selected();
  ImGui::BeginChild("##ScratchSelected", ImVec2(0, 0), ImGuiChildFlags_None);
  if (!asset) {
    ImGui::TextDisabled("Select or create a scratch asset");
    ImGui::EndChild();
    return;
  }
  SyncRenameBuffer();
  const bool editing_in_canvas = state_->active_scratch_asset_id.has_value() &&
                                 *state_->active_scratch_asset_id == asset->id;
  if (open_in_pixel_editor_) {
    std::optional<gui::StyleColorGuard> active_guard;
    if (editing_in_canvas)
      active_guard.emplace(ImGuiCol_Button, gui::GetPrimaryVec4());
    if (ImGui::Button(editing_in_canvas
                          ? ICON_MD_BRUSH " Editing in Pixel Editor"
                          : ICON_MD_BRUSH " Edit in Pixel Editor")) {
      open_in_pixel_editor_(asset->id);
    }
    HOVER_HINT(
        "Open this 2/3/4bpp asset in the main Pixel Editor canvas with full "
        "tools, symmetry, selection transforms, and undo");
    ImGui::SameLine();
  }
  ImGui::TextDisabled("%d bpp", asset->bpp);
  if (!asset->source.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("| %s", asset->source.c_str());
  }

  {
    gui::DisabledScope disabled_asset(stroke_.has_value());
    // Inline selected-asset rename separated from New-asset creation input.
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

    if (ImGui::SmallButton("Apply to sheet"))
      SetStatus(ApplyToSheet());
    HOVER_HINT(
        "Copy 3bpp-compatible pixels (indices 0-7) into the active ROM sheet");
    ImGui::SameLine();
    if (ImGui::SmallButton("Export BIN")) {
      const auto path =
          util::FileDialogWrapper::ShowSaveFileDialog(asset->name, "bin");
      if (!path.empty())
        SetStatus(ExportBin(path));
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Save library"))
      SetStatus(Flush());
    ImGui::SameLine();
    if (ImGui::SmallButton("Duplicate")) {
      SetStatus(DuplicateSelected());
    }
    asset = Selected();
    ImGui::SameLine();
    {
      gui::DisabledScope disable_remove(!asset || IsAssetSyncing(asset->id));
      if (ImGui::SmallButton("Remove") && asset) {
        auto before = library_;
        const auto id = selected_id_;
        library_.assets.erase(
            std::remove_if(library_.assets.begin(), library_.assets.end(),
                           [id](const auto& entry) { return entry.id == id; }),
            library_.assets.end());
        custom_bindings_.erase(id);
        dirty_asset_ids_.erase(id);
        failed_sync_asset_ids_.erase(id);
        state_->CloseScratchAssetInPixelEditor(id);
        selected_id_ = library_.assets.empty() ? 0 : library_.assets.front().id;
        SyncRenameBuffer();
        Record(std::move(before), id);
        ImGui::EndChild();
        return;
      }
    }
  }
  DrawCustomSheetControls(*asset);
  asset = Selected();
  if (!asset) {
    ImGui::EndChild();
    return;
  }
  if (ImGui::CollapsingHeader("Quick Inline Preview & Paint",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    DrawPixels(*asset);
  }
  DrawAssociatedPreview();
  DrawAdvanced();
  ImGui::EndChild();
}

void GraphicsScratchView::DrawAdvanced() {
  if (!ImGui::CollapsingHeader("Advanced"))
    return;
  ImGui::TextWrapped("Library: %s", path_.c_str());
  {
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
  }
  if (auto* asset = Selected())
    DrawColorIdSwap(*asset);
}

void GraphicsScratchView::Draw(bool* p_open) {
  (void)p_open;
  PollSync().IgnoreError();
  FinishGesture();
  RetireUnusedAssetBitmaps();
  const bool compact_stacked = ImGui::GetContentRegionAvail().x < 500.0f;
  DrawAssetLibrary(compact_stacked);
  if (!compact_stacked)
    ImGui::SameLine();
  DrawSelectedAsset();
}

}  // namespace yaze::editor
