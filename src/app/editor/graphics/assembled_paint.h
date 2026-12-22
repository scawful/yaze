#ifndef YAZE_APP_EDITOR_GRAPHICS_ASSEMBLED_PAINT_H_
#define YAZE_APP_EDITOR_GRAPHICS_ASSEMBLED_PAINT_H_

#include <cstddef>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/custom_gfx_manifest.h"

namespace yaze::editor::assembled_paint {

// The figure currently shown in the Assembled view: a row-major grid of 8x8
// cells, or overlapping pieces, that point into 128x32 source pages.
struct Figure {
  std::vector<core::CustomGfxPreviewCell> cells;
  // Frontmost first. Replaces `cells` when not empty.
  std::vector<core::CustomGfxPreviewPiece> pieces;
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
  size_t cell = 0;  // Index in `cells`, or in `pieces` when it has any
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

// The same mapping through one piece. Returns nullopt where it does not reach.
std::optional<SourcePixel> PiecePixelAt(const Figure& figure, size_t piece,
                                        int x, int y);

// Color index stored at a source pixel. 0 is transparent.
using ColorIndexAt = std::function<int(const SourcePixel&)>;

// The source pixel a click edits: the frontmost opaque piece, or the frontmost
// piece covering the pixel when all of them are transparent there.
std::optional<SourcePixel> PickPixel(const Figure& figure, int x, int y,
                                     const ColorIndexAt& color_at);

// The source pixel a drag edits after it started on a piece using `palette`.
// A color index means another color in another palette, so the drag stays on
// pieces with that palette and skips pixels hidden by an opaque piece of
// another one.
std::optional<SourcePixel> StrokePixel(const Figure& figure, int x, int y,
                                       const std::string& palette,
                                       const ColorIndexAt& color_at);

// Source pages the figure reads.
std::set<int> PagesUsed(const Figure& figure);

// One 8x8 place in the figure, in assembled pixels.
struct Spot {
  size_t cell = 0;
  int x = 0;
  int y = 0;
};

// Every place in the figure that draws a source tile.
std::vector<Spot> SpotsUsingTile(const Figure& figure, int page, int tile);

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
