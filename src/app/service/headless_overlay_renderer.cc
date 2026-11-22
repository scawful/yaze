#include "app/service/headless_overlay_renderer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace yaze {
namespace app {
namespace service {

namespace {

// 3x5 glyphs for overlay labels; each row is 3 bits, MSB = left column.
const uint8_t* GlyphFor(char c) {
  static const uint8_t kDigits[16][5] = {
      {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7},
      {5, 5, 7, 1, 1}, {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 2, 2},
      {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7}, {2, 5, 7, 5, 5}, {6, 5, 6, 5, 6},
      {3, 4, 4, 4, 3}, {6, 5, 5, 5, 6}, {7, 4, 6, 4, 7}, {7, 4, 6, 4, 4}};
  // A-Z beyond hex A-F (hex digits above cover A-F already).
  static const uint8_t kLetters[26][5] = {
      {2, 5, 7, 5, 5}, {6, 5, 6, 5, 6}, {3, 4, 4, 4, 3}, {6, 5, 5, 5, 6},
      {7, 4, 6, 4, 7}, {7, 4, 6, 4, 4}, {3, 4, 5, 5, 3}, {5, 5, 7, 5, 5},
      {7, 2, 2, 2, 7}, {1, 1, 1, 5, 7}, {5, 6, 4, 6, 5}, {4, 4, 4, 4, 7},
      {5, 7, 5, 5, 5}, {5, 7, 7, 5, 5}, {2, 5, 5, 5, 2}, {6, 5, 6, 4, 4},
      {2, 5, 5, 7, 3}, {6, 5, 6, 6, 5}, {3, 4, 2, 1, 6}, {7, 2, 2, 2, 2},
      {5, 5, 5, 5, 7}, {5, 5, 5, 5, 2}, {5, 5, 5, 7, 5}, {5, 5, 2, 5, 5},
      {5, 5, 2, 2, 2}, {7, 1, 2, 4, 7},
  };
  static const uint8_t kSpace[5] = {0, 0, 0, 0, 0};
  static const uint8_t kColon[5] = {0, 2, 0, 2, 0};
  if (c >= 'a' && c <= 'z')
    c = static_cast<char>(c - 'a' + 'A');
  if (c >= '0' && c <= '9')
    return kDigits[c - '0'];
  if (c >= 'A' && c <= 'Z')
    return kLetters[c - 'A'];
  if (c == ' ')
    return kSpace;
  if (c == ':')
    return kColon;
  return nullptr;
}

}  // namespace

void HeadlessOverlayRenderer::DrawLabel(float x, float y,
                                        const std::string& text, uint8_t r,
                                        uint8_t g, uint8_t b) {
  constexpr float kPx = 2.0f;
  const float w = static_cast<float>(text.size()) * 4 * kPx + kPx;
  const float h = 7 * kPx;
  DrawFilledRect(x, y, w, h, 0, 0, 0, 200);
  for (size_t i = 0; i < text.size(); ++i) {
    const uint8_t* glyph = GlyphFor(text[i]);
    if (!glyph)
      continue;
    const float gx = x + kPx + static_cast<float>(i) * 4 * kPx;
    for (int row = 0; row < 5; ++row) {
      for (int col = 0; col < 3; ++col) {
        if (glyph[row] & (4 >> col)) {
          DrawFilledRect(gx + col * kPx, y + kPx + row * kPx, kPx, kPx, r, g, b,
                         255);
        }
      }
    }
  }
}

HeadlessOverlayRenderer::HeadlessOverlayRenderer(std::vector<uint8_t>& rgba,
                                                 int width, int height,
                                                 float scale)
    : rgba_(rgba), width_(width), height_(height), scale_(scale) {}

void HeadlessOverlayRenderer::BlendPixel(int px, int py, uint8_t r, uint8_t g,
                                         uint8_t b, uint8_t a) {
  if (px < 0 || px >= width_ || py < 0 || py >= height_)
    return;
  const size_t base = static_cast<size_t>((py * width_ + px) * 4);
  if (base + 3 >= rgba_.size())
    return;

  if (a == 255) {
    rgba_[base + 0] = r;
    rgba_[base + 1] = g;
    rgba_[base + 2] = b;
    rgba_[base + 3] = 255;
    return;
  }

  // Porter-Duff src-over alpha blend.
  const float fa = a / 255.0f;
  const float fb = 1.0f - fa;
  rgba_[base + 0] = static_cast<uint8_t>(r * fa + rgba_[base + 0] * fb);
  rgba_[base + 1] = static_cast<uint8_t>(g * fa + rgba_[base + 1] * fb);
  rgba_[base + 2] = static_cast<uint8_t>(b * fa + rgba_[base + 2] * fb);
  rgba_[base + 3] = static_cast<uint8_t>(255 * fa + rgba_[base + 3] * fb);
}

void HeadlessOverlayRenderer::DrawFilledRect(float x, float y, float w, float h,
                                             uint8_t r, uint8_t g, uint8_t b,
                                             uint8_t a) {
  const int x0 = static_cast<int>(std::floor(x * scale_));
  const int y0 = static_cast<int>(std::floor(y * scale_));
  const int x1 = static_cast<int>(std::ceil((x + w) * scale_));
  const int y1 = static_cast<int>(std::ceil((y + h) * scale_));
  for (int py = y0; py < y1; ++py) {
    for (int px = x0; px < x1; ++px) {
      BlendPixel(px, py, r, g, b, a);
    }
  }
}

void HeadlessOverlayRenderer::DrawRect(float x, float y, float w, float h,
                                       uint8_t r, uint8_t g, uint8_t b,
                                       uint8_t a) {
  const int x0 = static_cast<int>(std::floor(x * scale_));
  const int y0 = static_cast<int>(std::floor(y * scale_));
  const int x1 = static_cast<int>(std::ceil((x + w) * scale_)) - 1;
  const int y1 = static_cast<int>(std::ceil((y + h) * scale_)) - 1;

  // Top and bottom edges.
  for (int px = x0; px <= x1; ++px) {
    BlendPixel(px, y0, r, g, b, a);
    BlendPixel(px, y1, r, g, b, a);
  }
  // Left and right edges.
  for (int py = y0 + 1; py < y1; ++py) {
    BlendPixel(x0, py, r, g, b, a);
    BlendPixel(x1, py, r, g, b, a);
  }
}

void HeadlessOverlayRenderer::DrawLine(float x0, float y0, float x1, float y1,
                                       uint8_t r, uint8_t g, uint8_t b,
                                       uint8_t a) {
  int px0 = static_cast<int>(x0 * scale_);
  int py0 = static_cast<int>(y0 * scale_);
  int px1 = static_cast<int>(x1 * scale_);
  int py1 = static_cast<int>(y1 * scale_);

  // Bresenham's line algorithm.
  const int dx = std::abs(px1 - px0);
  const int dy = std::abs(py1 - py0);
  const int sx = (px0 < px1) ? 1 : -1;
  const int sy = (py0 < py1) ? 1 : -1;
  int err = dx - dy;

  while (true) {
    BlendPixel(px0, py0, r, g, b, a);
    if (px0 == px1 && py0 == py1)
      break;
    const int e2 = 2 * err;
    if (e2 > -dy) {
      err -= dy;
      px0 += sx;
    }
    if (e2 < dx) {
      err += dx;
      py0 += sy;
    }
  }
}

}  // namespace service
}  // namespace app
}  // namespace yaze
