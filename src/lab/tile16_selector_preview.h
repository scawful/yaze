#pragma once

#include "app/editor/overworld/tile16/tile16_slot_index.h"
#include "app/gui/widgets/tile_selector_widget.h"

namespace yaze::lab {

class Tile16SelectorPreview {
 public:
  explicit Tile16SelectorPreview(gfx::IRenderer& renderer);
  ~Tile16SelectorPreview();
  void Draw();

 private:
  void CloneTile(int source, int dest);
  gfx::IRenderer& renderer_;
  gui::Canvas canvas_;
  gui::TileSelectorWidget grid_;
  gfx::Bitmap atlas_;
  editor::Tile16UsageSnapshot usage_;
  editor::Tile16UsageFilter filter_ = editor::Tile16UsageFilter::kAll;
};

}  // namespace yaze::lab
