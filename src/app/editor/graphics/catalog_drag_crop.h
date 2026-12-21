#ifndef YAZE_APP_EDITOR_GRAPHICS_CATALOG_DRAG_CROP_H_
#define YAZE_APP_EDITOR_GRAPHICS_CATALOG_DRAG_CROP_H_

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/graphics/catalog_tile_transfer.h"
#include "app/gui/core/drag_drop.h"

namespace yaze::editor {

// UI thread only. This never loads files from a payload or saved plan.
absl::StatusOr<CatalogAssetPreview> LoadedCatalogDragPreview(
    const gui::CatalogArtDragPayload& drag);

// Return only successful opens since this editor's last check. Each pair
// contains the path used for dragging and its target when the browser loaded.
std::vector<std::pair<std::string, std::string>> CatalogOpensSince(
    uint64_t& generation);

// A catalog drag identifies a saved logical crop. Page-local copy, by
// contrast, works on the exact set of selected 8x8 characters.
inline bool CatalogDragIdentityFits(std::string_view path,
                                    std::string_view key) {
  return !path.empty() && !key.empty() &&
         path.size() < sizeof(gui::CatalogArtDragPayload::catalog_path) &&
         key.size() < sizeof(gui::CatalogArtDragPayload::source_id) &&
         path.find('\0') == path.npos && key.find('\0') == key.npos;
}

inline bool MatchesCatalogDragSource(const CatalogSheetSource& source,
                                     const CatalogArtRect& bbox, bool mirror_h,
                                     bool mirror_v) {
  if (!source.is_mcgfx_entry)
    return !mirror_h && !mirror_v;
  return bbox == source.source_bbox &&
         mirror_h == (source.symmetry_mode == "mirror_h_half") &&
         mirror_v == (source.symmetry_mode == "mirror_v_half");
}

inline absl::StatusOr<CatalogArtRect> CatalogPageDragCrop(
    const CatalogSheetSource& page, const std::set<int>& tiles) {
  if (tiles.empty() || *tiles.begin() < 0 || *tiles.rbegin() >= 64 ||
      page.is_mcgfx_entry || page.indexed_pixels.size() != 4096 ||
      page.page < 0 || page.page >= page.page_count)
    return absl::InvalidArgumentError("Select tiles on a loaded source page.");
  int left = 15, right = 0;
  for (int i : tiles) {
    left = std::min(left, i % 16);
    right = std::max(right, i % 16);
  }
  const int top = *tiles.begin() / 16;
  const int w = right - left + 1;
  const int h = *tiles.rbegin() / 16 - top + 1;
  if (static_cast<int>(tiles.size()) != w * h)
    return absl::FailedPreconditionError(
        "Drag needs a solid rectangle. Preview tile copy keeps gaps.");

  if (page.assembly.empty() && page.page_count == 1 &&
      page.pixel_width == 128 && page.pixel_height == 32)
    return CatalogArtRect{left * 8, top * 8, w * 8, h * 8};

  // The same page character can appear more than once in a logical asset.
  // Accept a complete, unflipped occurrence with the same row order only.
  uint64_t wanted = 0;
  for (int tile : tiles)
    wanted |= uint64_t{1} << tile;
  std::map<std::pair<int, int>, uint64_t> occurrences;
  for (const auto& cell : page.assembly) {
    if (cell.page != page.page || cell.h || cell.v || cell.x < 0 ||
        cell.y < 0 || !tiles.contains(cell.page_tile))
      continue;
    const int x = cell.x - (cell.page_tile % 16 - left);
    const int y = cell.y - (cell.page_tile / 16 - top);
    if (x < 0 || y < 0 || x > page.pixel_width / 8 - w ||
        y > page.pixel_height / 8 - h)
      continue;
    auto& seen = occurrences[{x, y}];
    seen |= uint64_t{1} << cell.page_tile;
    if (seen == wanted)
      return CatalogArtRect{x * 8, y * 8, w * 8, h * 8};
  }
  return absl::FailedPreconditionError(
      "These tiles are rearranged in the asset. Drag from Complete asset "
      "or use Preview tile copy.");
}

}  // namespace yaze::editor
#endif
