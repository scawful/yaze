#include "core/catalog_placement.h"

#include <algorithm>
#include <array>
#include <map>
#include <tuple>
#include <utility>

#include "util/macro.h"

namespace yaze::core {
namespace {

using Pattern = std::array<uint8_t, 64>;

Pattern ReadPattern(const std::vector<uint8_t>& page, int tile, int flip = 0) {
  Pattern out;
  const int base = (tile / 16) * 8 * 128 + (tile % 16) * 8;
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      out[y * 8 + x] =
          page[base + (flip & 2 ? 7 - y : y) * 128 + (flip & 1 ? 7 - x : x)];
    }
  }
  return out;
}

}  // namespace

absl::StatusOr<CatalogPlacement> PreviewCatalogPlacement(
    uint16_t sheet, const std::vector<uint8_t>& pixels,
    const editor::CatalogAssetPreview& asset, editor::CatalogArtRect crop,
    int first) {
  if (asset.is_rgba && !asset.rgba_source_loaded)
    return absl::FailedPreconditionError(
        "Catalog artwork unavailable. Load a source or rebuilt image before "
        "placement.");
  if (asset.bpp != 3)
    return absl::FailedPreconditionError(
        "The destination needs 3bpp art. No implicit color reduction.");
  if (asset.width <= 0 || asset.height <= 0 || asset.width > 2048 ||
      asset.height > 2048 ||
      asset.indexed_pixels.size() !=
          static_cast<size_t>(asset.width) * asset.height ||
      crop.x < 0 || crop.y < 0 || crop.width < 8 || crop.height < 8 ||
      crop.width > 128 || crop.height > 32 ||
      crop.x > asset.width - crop.width ||
      crop.y > asset.height - crop.height ||
      (crop.x | crop.y | crop.width | crop.height) % 8 != 0) {
    return absl::InvalidArgumentError(
        "Select an aligned 8x8 crop inside the asset, at most 128x32 pixels");
  }

  std::vector<uint8_t> page(128 * 32);
  std::vector<int> tiles;
  for (int y = 0; y < crop.height; ++y) {
    const auto start =
        asset.indexed_pixels.begin() + (crop.y + y) * asset.width + crop.x;
    std::copy_n(start, crop.width, page.begin() + y * 128);
    if (y % 8 == 0)
      for (int x = 0; x < crop.width; x += 8)
        tiles.push_back(y / 8 * 16 + x / 8);
  }
  ASSIGN_OR_RETURN(auto copy, editor::PreviewCatalogTileTransfer(
                                  sheet, pixels, page, tiles, first,
                                  /*preserve_layout=*/true));
  CatalogPlacement plan{std::move(copy), first};
  plan.unchanged =
      static_cast<int>(tiles.size() - plan.copy.changed_tiles.size());

  // Only suggest existing references that still survive in the destination.
  // Prefer exact matches, then H, V, HV. Never treat an empty cell as free.
  std::map<Pattern, CatalogTileReuse> patterns;
  for (int flip = 0; flip < 4; ++flip) {
    for (int tile = 0; tile < 64; ++tile) {
      if (std::find(plan.copy.changed_tiles.begin(),
                    plan.copy.changed_tiles.end(),
                    tile) != plan.copy.changed_tiles.end())
        continue;
      patterns.try_emplace(
          ReadPattern(pixels, tile, flip),
          CatalogTileReuse{0, tile, bool(flip & 1), bool(flip & 2), false});
    }
  }
  for (int tile : tiles) {
    const int dst = first + tile;
    const auto old = ReadPattern(pixels, dst);
    const auto desired = ReadPattern(plan.copy.after_pixels, dst);
    for (size_t i = 0; i < desired.size(); ++i) {
      plan.indices_used |= 1u << desired[i];
      plan.changed_pixels += desired[i] != old[i];
    }
    if (old == desired)
      continue;
    if (old != Pattern{})
      ++plan.occupied_changes;
    const auto found = patterns.find(desired);
    if (found != patterns.end()) {
      auto ref = found->second;
      ref.destination = dst;
      plan.reuse.push_back(ref);
    } else {
      ++plan.new_patterns;
      for (int flip = 0; flip < 4; ++flip)
        patterns.try_emplace(
            ReadPattern(plan.copy.after_pixels, dst, flip),
            CatalogTileReuse{0, dst, bool(flip & 1), bool(flip & 2), true});
    }
  }
  return plan;
}

absl::StatusOr<CatalogPlacement> CompareCatalogPositions(
    uint16_t sheet, const std::vector<uint8_t>& pixels,
    const editor::CatalogAssetPreview& asset, editor::CatalogArtRect crop) {
  // Tile 0 can hold any valid crop. Validate it before using its dimensions.
  ASSIGN_OR_RETURN(auto best,
                   PreviewCatalogPlacement(sheet, pixels, asset, crop, 0));
  auto cost = [](const CatalogPlacement& plan) {
    return std::tuple(plan.occupied_changes, plan.copy.changed_tiles.size(),
                      plan.new_patterns, plan.changed_pixels, plan.first);
  };
  for (int first = 1; first < 64; ++first) {
    if (first % 16 + crop.width / 8 > 16 || first / 16 + crop.height / 8 > 4)
      continue;
    ASSIGN_OR_RETURN(auto candidate, PreviewCatalogPlacement(
                                         sheet, pixels, asset, crop, first));
    if (cost(candidate) < cost(best))
      best = std::move(candidate);
  }
  return best;
}

}  // namespace yaze::core
