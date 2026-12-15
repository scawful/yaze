#ifndef YAZE_CORE_CATALOG_PLACEMENT_H_
#define YAZE_CORE_CATALOG_PLACEMENT_H_

#include <cstdint>
#include <vector>

#include "app/editor/graphics/catalog_tile_transfer.h"

namespace yaze::core {

struct CatalogTileReuse {
  int destination;
  int source;
  bool hflip;
  bool vflip;
  // A reference to another proposed tile, rather than a pre-existing one.
  bool within_crop;
};

struct CatalogPlacement {
  editor::CatalogTileTransferPlan copy;
  int first;
  int changed_pixels = 0;
  int occupied_changes = 0;
  int new_patterns = 0;
  int unchanged = 0;
  uint16_t indices_used = 0;
  std::vector<CatalogTileReuse> reuse;
};

// Preview only. The copy is the complete literal layout. Reuse is a separate
// estimate for a tilemap capable of referencing flipped characters.
absl::StatusOr<CatalogPlacement> PreviewCatalogPlacement(
    uint16_t sheet, const std::vector<uint8_t>& pixels,
    const editor::CatalogAssetPreview& asset, editor::CatalogArtRect crop,
    int first);

// Find a low-impact layout. Blank characters can still have active users.
absl::StatusOr<CatalogPlacement> CompareCatalogPositions(
    uint16_t sheet, const std::vector<uint8_t>& pixels,
    const editor::CatalogAssetPreview& asset, editor::CatalogArtRect crop);

}  // namespace yaze::core
#endif  // YAZE_CORE_CATALOG_PLACEMENT_H_
