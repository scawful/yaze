#include "app/editor/sprite/actor_review.h"
#include "app/editor/sprite/sprite_authoring.h"
#include "app/editor/sprite/sprite_drawer.h"
#include "app/gfx/resource/arena.h"

namespace yaze::editor {
usage_preview::PreviewImage RenderActorFrame(
    const core::ActorFrame& f, const GraphicsScratchAsset& a,
    const std::vector<core::ActorPixel>& edits) {
  usage_preview::PreviewImage img;
  if (f.width < 1 || f.tiles.empty() || f.tiles.size() % f.width ||
      a.pixels.size() != 4096)
    return img;
  img.width = f.width * 8;
  img.height = static_cast<int>(f.tiles.size()) / f.width * 8;
  img.index0_transparent = true;
  auto pixels = a.pixels;
  for (const auto& p : edits) {
    auto& cell = pixels[p.y * 128 + p.x];
    if (cell == p.before)
      cell = p.after;
  }
  for (int i = 0; i < 16; ++i) {
    auto c = a.palette[i];
    img.colors[i] = {static_cast<uint8_t>((c & 31) * 255 / 31),
                     static_cast<uint8_t>(((c >> 5) & 31) * 255 / 31),
                     static_cast<uint8_t>(((c >> 10) & 31) * 255 / 31),
                     static_cast<uint8_t>(i ? 255 : 0)};
  }
  // SpriteDrawer handles transparency and the same tile layout as Pixel Editor.
  gfx::Bitmap canvas(img.width, img.height, 8,
                     std::vector<uint8_t>(img.width * img.height, 0));
  SpriteDrawer drawer(pixels.data());
  zsprite::Frame pose;
  for (const auto* layer : {&f.tiles, &f.underlay})
    for (int i = 0; i < layer->size(); ++i) {
      if ((*layer)[i] < 0)
        continue;
      pose.Tiles.emplace_back(sprite_authoring::kOriginX + (i % f.width) * 8,
                              sprite_authoring::kOriginY + (i / f.width) * 8,
                              false, false, (*layer)[i], 0, false, 3);
    }
  drawer.DrawFrame(canvas, pose, 0, 0);
  img.pixels = canvas.vector();
  gfx::Arena::Get().RetireBitmap(canvas);
  return img;
}

void ActorCanvasPreview::Draw(ImDrawList* draw, ImVec2 origin,
                              float scale) const {
  if (!draw || !position)
    return;
  const float x = origin.x + (position->x + anchor_x) * scale;
  const float y = origin.y + (position->y + anchor_y) * scale;
  DrawPixels(draw, x, y, scale);
  if (art.empty())
    draw->AddRect({x, y}, {x + 16 * scale, y + 16 * scale},
                  IM_COL32(255, 200, 80, 255));
  draw->AddText({x, y - ImGui::GetTextLineHeight()}, IM_COL32_WHITE,
                name.c_str());
}
void ActorCanvasPreview::DrawPixels(ImDrawList* draw, float x, float y,
                                    float scale) const {
  for (int row = 0; row < art.height; ++row) {
    for (int col = 0; col < art.width;) {
      const auto color = art.pixels[row * art.width + col];
      int end = col + 1;
      while (end < art.width && art.pixels[row * art.width + end] == color)
        ++end;
      if (color) {
        const auto c = art.colors[color];
        draw->AddRectFilled({x + col * scale, y + row * scale},
                            {x + end * scale, y + (row + 1) * scale},
                            IM_COL32(c.r, c.g, c.b, 255));
      }
      col = end;
    }
  }
}

}  // namespace yaze::editor
