#ifndef YAZE_APP_EDITOR_GRAPHICS_PLANAR_ITEM_FRAME_H_
#define YAZE_APP_EDITOR_GRAPHICS_PLANAR_ITEM_FRAME_H_

#include <string_view>

namespace yaze::editor {

// A project source page stores consecutive 8x8 tiles in a 16-column sheet.
// DMA copies two whole rows of two tiles for a 16x16 item. Keep the source
// page and its undo history in place, mapping only the editor coordinates.
struct PlanarItemFrame {
  int columns;
  int rows;
  int index;

  constexpr int Pixel(int x, int y, int tiles) const {
    if (columns < 1 || columns > 2 || rows < 1 || rows > 2 || index < 0 ||
        index >= tiles / (columns * rows) || x < 0 || y < 0 ||
        x >= columns * 8 || y >= rows * 8)
      return -1;
    const int tile = index * columns * rows + (y / 8) * columns + x / 8;
    return ((tile / 16) * 8 + y % 8) * 128 + (tile % 16) * 8 + x % 8;
  }

  static constexpr std::string_view Label(std::string_view file, int index) {
    constexpr std::string_view jar[] = {"Side",
                                        "Side charged",
                                        "Down",
                                        "Up",
                                        "Inhale particles",
                                        "Horizontal blast 1",
                                        "Horizontal blast 2",
                                        "Vertical blast 1",
                                        "Vertical blast 2",
                                        "Down charged"};
    if ((file == "gust_jar_world.4bpp" || file == "gust_jar_gbc.4bpp") &&
        index >= 0 && index < 10)
      return jar[index];
    return {};
  }
};
}  // namespace yaze::editor
#endif
