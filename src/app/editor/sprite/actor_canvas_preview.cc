#include "app/editor/sprite/actor_review.h"
#include "app/editor/sprite/sprite_authoring.h"
#include "app/editor/sprite/sprite_drawer.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/core/theme_manager.h"

namespace yaze::editor {
usage_preview::PreviewImage RenderActorFrame(
    const core::ActorFrame& f, const GraphicsScratchAsset& a,
    const std::vector<core::ActorPixel>& edits) {
  usage_preview::PreviewImage img;
  if (f.width < 1 || f.width > 16 || f.tiles.empty() ||
      f.tiles.size() % f.width || f.tiles.size() / f.width > 18 ||
      a.pixels.size() != 4096)
    return img;
  const int tile_rows = static_cast<int>(f.tiles.size()) / f.width;
  img.width = f.width * 8;
  img.height = tile_rows * 8;
  img.index0_transparent = true;
  auto pixels = a.pixels;
  for (const auto& p : edits) {
    if (p.x < 0 || p.x >= 128 || p.y < 0 || p.y >= 32 || p.after < 0 ||
        p.after > 15) {
      continue;
    }
    auto& cell = pixels[p.y * 128 + p.x];
    if (cell == p.before)
      cell = static_cast<uint8_t>(p.after);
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
  SpriteDrawer drawer(pixels.data(), pixels.size());
  zsprite::Frame pose;
  for (const auto* layer : {&f.tiles, &f.underlay})
    for (size_t i = 0; i < layer->size(); ++i) {
      const int tile_id = (*layer)[i];
      const int row = static_cast<int>(i) / f.width;
      if (tile_id < 0 || tile_id >= 64 || row >= tile_rows)
        continue;
      const int col = static_cast<int>(i) % f.width;
      pose.Tiles.emplace_back(sprite_authoring::kOriginX + col * 8,
                              sprite_authoring::kOriginY + row * 8, false,
                              false, static_cast<uint16_t>(tile_id), 0, false,
                              3);
    }
  drawer.DrawFrame(canvas, pose, 0, 0);
  img.pixels = canvas.vector();
  gfx::Arena::Get().RetireBitmap(canvas);
  return img;
}

void ActorCanvasPreview::Draw(ImDrawList* draw, ImVec2 origin,
                              float scale) const {
  if (!draw || !position || scale <= 0.0f)
    return;
  const float x = origin.x + (position->x + anchor_x) * scale;
  const float y = origin.y + (position->y + anchor_y) * scale;
  DrawPixels(draw, x, y, scale);
  if (art.empty())
    draw->AddRect({x, y}, {x + 16 * scale, y + 16 * scale},
                  ImGui::ColorConvertFloat4ToU32(gui::GetWarningVec4()));
  if (!name.empty())
    draw->AddText({x, y - ImGui::GetTextLineHeight()}, IM_COL32_WHITE,
                  name.c_str());
}
void ActorCanvasPreview::DrawPixels(ImDrawList* draw, float x, float y,
                                    float scale) const {
  if (!draw || art.empty() || scale <= 0.0f ||
      art.pixels.size() < static_cast<size_t>(art.width) * art.height)
    return;
  for (int row = 0; row < art.height; ++row) {
    for (int col = 0; col < art.width;) {
      const auto color = art.pixels[row * art.width + col];
      int end = col + 1;
      while (end < art.width && art.pixels[row * art.width + end] == color)
        ++end;
      if (color != 0 || !art.index0_transparent) {
        const auto c = art.colors[color];
        const ImU32 pixel_col = (static_cast<ImU32>(255) << IM_COL32_A_SHIFT) |
                                (static_cast<ImU32>(c.b) << IM_COL32_B_SHIFT) |
                                (static_cast<ImU32>(c.g) << IM_COL32_G_SHIFT) |
                                (static_cast<ImU32>(c.r) << IM_COL32_R_SHIFT);
        draw->AddRectFilled({x + col * scale, y + row * scale},
                            {x + end * scale, y + (row + 1) * scale},
                            pixel_col);
      }
      col = end;
    }
  }
}

}  // namespace yaze::editor
