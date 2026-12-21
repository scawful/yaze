#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <vector>
#include "absl/status/statusor.h"
#include "app/editor/graphics/catalog_tile_transfer.h"
#include "app/editor/graphics/graphics_edit_context.h"

namespace yaze::editor {
struct ObjectArtFit {
  CatalogAssetPreview indexed;
  std::vector<std::array<int, 3>> original;
  std::vector<std::array<int, 3>> mapped;
  bool has_colors = true;
  bool can_apply = true;
  bool shared_conflict = false;
  int matched_opaque_pixels = 0;
  int poorly_matched_pixels = 0;
  int max_color_error = 0;
  double mean_color_error = 0.0;

  bool NeedsPaletteReview() const {
    return !has_colors || !can_apply ||
           poorly_matched_pixels * 4 >= std::max(1, matched_opaque_pixels) ||
           max_color_error >= 90;
  }
};

// Fit a detached crop to the current tile composition. Index 0 always stays
// transparent. Each cell uses its own resolved half of the room palette.
inline absl::StatusOr<ObjectArtFit> FitObjectArt(
    const GraphicsEditContext& ctx, const CatalogAssetPreview& image,
    CatalogArtRect crop) {
  const int w = ctx.pattern_width, h = ctx.pattern_height;
  if (w <= 0 || h <= 0 || w > 256 || h > 256 || w % 8 || h % 8 ||
      image.width <= 0 || image.height <= 0 || crop.x < 0 || crop.y < 0 ||
      crop.width <= 0 || crop.height <= 0 || crop.width > image.width ||
      crop.height > image.height || crop.x > image.width - crop.width ||
      crop.y > image.height - crop.height)
    return absl::InvalidArgumentError("Choose a crop inside the source image.");
  const size_t count = static_cast<size_t>(image.width) * image.height;
  if (image.is_rgba
          ? !image.rgba_source_loaded || image.rgba_pixels.size() != count * 4
          : image.indexed_pixels.size() != count)
    return absl::FailedPreconditionError("Load the source pixels first.");
  ObjectArtFit result;
  auto& out = result.indexed;
  out.width = w;
  out.height = h;
  out.bpp = 3;
  out.indexed_pixels.resize(w * h);
  result.original.resize(w * h);
  result.mapped.resize(w * h);
  std::vector<size_t> targets(w * h / 64, ctx.targets.size());
  for (const auto& cell : ctx.pattern_cells) {
    if (cell.x < 0 || cell.y < 0 || cell.x >= w / 8 || cell.y >= h / 8 ||
        cell.target >= ctx.targets.size())
      return absl::InvalidArgumentError("Invalid object tile mapping.");
    auto& slot = targets[cell.y * (w / 8) + cell.x];
    if (slot != ctx.targets.size())
      return absl::InvalidArgumentError("Overlapping object tiles.");
    slot = cell.target;
    if (ctx.targets[slot].is_4bpp_preview)
      result.can_apply = false;
  }
  const double scale =
      std::min(double(w) / crop.width, double(h) / crop.height);
  const int fw = std::max(1, int(crop.width * scale + 0.5));
  const int fh = std::max(1, int(crop.height * scale + 0.5));
  bool visible = false;
  double total_color_error = 0.0;
  constexpr int kPoorMatchDistanceSq = 60 * 60;
  for (int y = 0; y < fh; ++y)
    for (int x = 0; x < fw; ++x) {
      int ox = x + (w - fw) / 2, oy = y + (h - fh) / 2, dst = oy * w + ox;
      size_t src = (crop.y + size_t(y) * crop.height / fh) * image.width +
                   crop.x + size_t(x) * crop.width / fw;
      auto& rgb = result.original[dst];
      if (image.is_rgba) {
        if (image.rgba_pixels[src * 4 + 3] < 128)
          continue;
        for (int k = 0; k < 3; ++k)
          rgb[k] = image.rgba_pixels[src * 4 + k];
      } else {
        const auto c = image.indexed_pixels[src];
        if (!c)
          continue;
        if (c >= image.palette.size()) {
          result.has_colors = false;
          rgb.fill(std::min(255, int(c) * 32));
        } else {
          for (int k = 0; k < 3; ++k)
            rgb[k] = ((image.palette[c] >> (k * 5)) & 31) * 255 / 31;
        }
      }
      visible = true;
      out.indexed_pixels[dst] = 1;
      auto target = targets[(oy / 8) * (w / 8) + ox / 8];
      if (target >= ctx.targets.size() ||
          ctx.targets[target].palette.size() < 8) {
        result.can_apply = false;
        result.mapped[dst] = rgb;
        continue;
      }
      int best = 3 * 256 * 256;
      for (int i = 1; i <= 7; ++i) {
        const auto p = ctx.targets[target].palette[i].rgb();
        const int r = rgb[0] - int(p.x), g = rgb[1] - int(p.y),
                  b = rgb[2] - int(p.z);
        const int score = r * r + g * g + b * b;
        if (score < best) {
          best = score;
          out.indexed_pixels[dst] = i;
          result.mapped[dst] = {int(p.x), int(p.y), int(p.z)};
        }
      }
      const double dist = std::sqrt(static_cast<double>(best));
      ++result.matched_opaque_pixels;
      total_color_error += dist;
      result.max_color_error =
          std::max(result.max_color_error, static_cast<int>(std::lround(dist)));
      if (best > kPoorMatchDistanceSq) {
        ++result.poorly_matched_pixels;
      }
    }
  if (!visible)
    return absl::FailedPreconditionError("The crop is empty.");
  if (result.matched_opaque_pixels > 0) {
    result.mean_color_error =
        total_color_error / static_cast<double>(result.matched_opaque_pixels);
  }
  // Compare physical pixels, including transparent padding and mirrored uses.
  std::map<std::pair<int, int>, std::array<uint8_t, 64>> tiles;
  for (const auto& cell : ctx.pattern_cells) {
    const auto& t = ctx.targets[cell.target];
    std::array<uint8_t, 64> pixels;
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x)
        pixels[y * 8 + x] =
            out.indexed_pixels[(cell.y * 8 + (cell.vflip ? 7 - y : y)) * w +
                               cell.x * 8 + (cell.hflip ? 7 - x : x)];
    auto [it, first] =
        tiles.emplace(std::make_pair(t.sheet_id, t.tile_index), pixels);
    if (!first && it->second != pixels)
      result.shared_conflict = true;
  }
  return result;
}
}  // namespace yaze::editor
