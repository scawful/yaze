#ifndef YAZE_APP_EDITOR_GRAPHICS_ASSEMBLED_PAINT_H_
#define YAZE_APP_EDITOR_GRAPHICS_ASSEMBLED_PAINT_H_

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "core/custom_gfx_manifest.h"

namespace yaze::editor::assembled_paint {

// The figure currently shown in the Assembled view: a row-major grid of 8x8
// cells that point into 128x32 source pages.
struct Figure {
  std::vector<core::CustomGfxPreviewCell> cells;
  int cols = 0;
  int rows = 0;
  // Page that a cell with page -1 reads.
  int active_page = 0;
  // Pages in the source asset. 0 means a single sheet without pages, so every
  // cell reads the active sheet.
  int page_count = 0;
};

// One source pixel behind an assembled pixel.
struct SourcePixel {
  size_t cell = 0;
  int page = 0;
  int tile = 0;
  int x = 0;  // 0..127 in the source page
  int y = 0;  // 0..31 in the source page
};

// Page a cell reads, or nullopt when the asset has no such page.
std::optional<int> ResolvePage(int cell_page, int active_page, int page_count);

// Maps an assembled pixel through its cell's tile, page and flips. Returns
// nullopt outside the grid, for empty cells and for pages that do not exist.
std::optional<SourcePixel> SourcePixelAt(const Figure& figure, int x, int y);

// Cells of the figure that draw the same source tile.
std::vector<size_t> CellsUsingTile(const Figure& figure, int page, int tile);

// Names the declared pose frames that draw a source tile, leaving out the
// frame on screen (`shown_pose` -1 when no pose is shown).
std::vector<std::string> PoseFramesUsingTile(
    const std::vector<core::CustomGfxPreviewPose>& poses, const Figure& figure,
    int page, int tile, int shown_pose, size_t shown_frame);

// Comma list of the other places a paint at `pixel` changes, for example
// "another spot in this pose, Postman frame 2". Empty when there are none.
std::string DescribeOtherUses(
    const std::vector<core::CustomGfxPreviewPose>& poses, const Figure& figure,
    const SourcePixel& pixel, int shown_pose, size_t shown_frame);

}  // namespace yaze::editor::assembled_paint

#endif  // YAZE_APP_EDITOR_GRAPHICS_ASSEMBLED_PAINT_H_
