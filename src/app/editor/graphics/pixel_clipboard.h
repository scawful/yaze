#ifndef YAZE_APP_EDITOR_GRAPHICS_PIXEL_CLIPBOARD_H
#define YAZE_APP_EDITOR_GRAPHICS_PIXEL_CLIPBOARD_H

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::editor {

/// The destination palette, including transparent index zero.
using SheetColors = std::vector<std::array<uint8_t, 3>>;

/// Pixels as an indexed PNG in the sheet's colors, index 0 transparent, for
/// the system clipboard. Indices must fit the source depth.
absl::StatusOr<std::vector<uint8_t>> EncodeClipboardPng(
    const std::vector<uint8_t>& indices, int width, int height,
    const SheetColors& colors);

/// A clipboard PNG mapped onto a sheet's colors.
struct ClipboardPaste {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> indices;  // destination indices, row-major
  int highest_color = 7;
  int kept =
      0;  // indexed pixels kept as they were (indices within the destination depth)
  int exact = 0;        // pixels whose color matched a sheet color exactly
  int remapped = 0;     // pixels given the nearest sheet color
  int transparent = 0;  // pixels with alpha below 128, mapped to 0
  int above_depth =
      0;  // indexed pixels that used an index above the destination depth
};

/// Keeps indexed pixels within the destination depth. Other pixels map to
/// the nearest opaque ink; alpha below 128 selects transparent zero. Reports
/// out-of-depth indices and nearest matches so the editor can offer a review.
/// Refuses images larger than max_width by max_height.
absl::StatusOr<ClipboardPaste> MapClipboardPng(
    const std::vector<uint8_t>& png_bytes, const SheetColors& colors,
    int max_width = 128, int max_height = 32);

/// Returns true when the paste required lossy color remapping or had source
/// indices above the destination bit-depth and should be reviewed by the user.
bool ClipboardPasteRequiresReview(const ClipboardPaste& paste);

/// "16x16: 200 kept" / "16x8: 90 exact, 38 remapped, 4 above color 7".
std::string DescribeClipboardPaste(const ClipboardPaste& paste);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_PIXEL_CLIPBOARD_H
