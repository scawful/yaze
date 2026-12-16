#include "app/editor/overworld/ui/tiles/scratch_space.h"

#include <algorithm>
#include <string>

#include "absl/strings/str_format.h"

namespace yaze::editor {

int CountPopulatedScratchSlots(const ScratchPage& page) {
  if (!page.in_use) {
    return 0;
  }
  const int w = std::clamp(page.width, 1, 32);
  const int h = std::clamp(page.height, 1, 32);
  int count = 0;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const int tid = page.tile_data[x][y];
      if (!TileBrush::IsTransparent(tid) && tid != 0) {
        ++count;
      }
    }
  }
  return count;
}

std::string FormatScratchPageSlotSummary(const ScratchPage& page) {
  const int w = std::clamp(page.width, 1, 32);
  const int h = std::clamp(page.height, 1, 32);
  const int total = w * h;
  const int populated = CountPopulatedScratchSlots(page);
  if (!page.in_use && populated == 0) {
    return absl::StrFormat("%dx%d · empty", w, h);
  }
  return absl::StrFormat("%dx%d · %d/%d", w, h, populated, total);
}

}  // namespace yaze::editor
