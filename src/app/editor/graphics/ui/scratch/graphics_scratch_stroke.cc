// Strokes that another view paints into a scratch document. They share this
// view's document, Undo history, dirty state and color guardrails.

#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"

namespace yaze::editor {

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

}  // namespace yaze::editor
