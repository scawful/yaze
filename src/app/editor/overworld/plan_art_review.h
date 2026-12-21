#ifndef YAZE_APP_EDITOR_OVERWORLD_PLAN_ART_REVIEW_H_
#define YAZE_APP_EDITOR_OVERWORLD_PLAN_ART_REVIEW_H_

#include "app/editor/overworld/catalog_drop_session.h"
#include "app/editor/overworld/plan_art_store.h"

namespace yaze::editor::plan_art {

// Keep the v1 identity identical for drawing, review and the final stencil.
inline absl::StatusOr<std::string> CropDigest(const CatalogAssetPreview& art) {
  if (art.width <= 0 || art.height <= 0 || art.width > 512 ||
      art.height > 512 || (art.is_rgba && !art.rgba_source_loaded))
    return absl::FailedPreconditionError("Source image unavailable");
  const auto& pixels = art.is_rgba ? art.rgba_pixels : art.indexed_pixels;
  if (pixels.size() !=
      static_cast<size_t>(art.width) * art.height * (art.is_rgba ? 4u : 1u))
    return absl::InvalidArgumentError("Catalog pixel count changed");
  std::string bytes;
  const auto append = [&](uint32_t v) {
    for (int i = 0; i < 4; ++i)
      bytes.push_back(static_cast<char>(v >> (8 * i)));
  };
  append(art.width);
  append(art.height);
  append(art.bpp);
  append(art.is_rgba);
  append(art.palette.size());
  for (uint16_t color : art.palette)
    append(color);
  bytes.append(reinterpret_cast<const char*>(pixels.data()), pixels.size());
  return core::ComputeSourceArtifactSha256(bytes);
}

struct Review {
  Placement placement;
  uint64_t revision;

  absl::Status CheckCrop(const CatalogAssetPreview& art) const {
    auto digest = CropDigest(art);
    if (!digest.ok())
      return digest.status();
    if (art.width != placement.src_w || art.height != placement.src_h ||
        (art.is_rgba ? 32 : art.bpp) != placement.bpp ||
        *digest != placement.asset_sha256)
      return absl::AbortedError("Source changed. Original plan retained.");
    return absl::OkStatus();
  }

  absl::Status Check(const Store& store,
                     const std::vector<CatalogDropCell>& cells) const {
    const auto& p = placement;
    if (p.surface)
      return absl::FailedPreconditionError(
          "Surface drawings cannot be placed on playable terrain.");
    if (!detail::Valid(p) ||
        std::find(store.placements().begin(), store.placements().end(), p) ==
            store.placements().end())
      return absl::AbortedError("Sketch changed. Compare the plan again.");
    if (p.state != "pending")
      return absl::FailedPreconditionError(
          "Only pending sketches can be placed. Review this entry first.");
    auto remaining = p.mask;
    for (const auto& entry : cells) {
      const auto& c = entry.cell;
      if (entry.map_id != p.map_id || c.x < p.x || c.x >= p.x + p.width ||
          c.y < p.y || c.y >= p.y + p.height)
        return absl::AbortedError("Placement extends outside the sketch.");
      const auto i = (c.y - p.y) * p.width + c.x - p.x;
      if (!remaining[i] || c.expected != p.before[i])
        return absl::AbortedError("Placement differs from the planned cells.");
      remaining[i] = 0;
    }
    if (std::find(remaining.begin(), remaining.end(), 1) != remaining.end())
      return absl::AbortedError("Placement omits part of the sketch.");
    return store.CheckSaved(revision);
  }
};

}  // namespace yaze::editor::plan_art
#endif  // YAZE_APP_EDITOR_OVERWORLD_PLAN_ART_REVIEW_H_
