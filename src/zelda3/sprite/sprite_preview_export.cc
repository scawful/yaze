#include "zelda3/sprite/sprite_preview_export.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_palette.h"
#include "util/indexed_png.h"
#include "zelda3/graphics_sheet_store.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze::zelda3 {

const char* SpritePreviewStatusName(SpritePreviewStatus status) {
  switch (status) {
    case SpritePreviewStatus::kOk:
      return "ok";
    case SpritePreviewStatus::kPlaceholder:
      return "placeholder";
    case SpritePreviewStatus::kEmpty:
      return "empty";
    case SpritePreviewStatus::kMissingResource:
      return "missing_resource";
    case SpritePreviewStatus::kOverlord:
      return "overlord";
  }
  return "unknown";
}

SpritePreviewImage RenderSpritePreview(
    const Sprite& sprite, std::span<const uint8_t> graphics,
    const SpriteOamLayout* layout, std::span<const uint8_t> layout_resource) {
  SpritePreviewImage image;
  const bool uses_layout =
      layout != nullptr && layout->sprite_id == sprite.id();
  image.source = uses_layout ? absl::StrFormat("oam_layout:%s", layout->name)
                             : std::string("vanilla_draw");

  if (sprite.IsOverlord()) {
    image.status = SpritePreviewStatus::kOverlord;
    image.reason = "Overlord: an invisible spawner with no sprite art";
    return image;
  }
  if (uses_layout && layout->unavailable_reason != nullptr) {
    image.status = SpritePreviewStatus::kPlaceholder;
    image.reason = layout->unavailable_reason;
    return image;
  }
  if (uses_layout && layout->graphics_sheet &&
      layout_resource.size() != GraphicsSheetStore::kSheetBytes) {
    image.status = SpritePreviewStatus::kMissingResource;
    image.reason =
        absl::StrFormat("OAM layout '%s' needs project graphics sheet $%02X",
                        layout->name, *layout->graphics_sheet);
    return image;
  }
  if (uses_layout && layout->graphics_resource != nullptr &&
      layout_resource.size() != 0x2000) {
    image.status = SpritePreviewStatus::kMissingResource;
    image.reason = absl::StrFormat(
        "OAM layout '%s' needs OBJ page '%s' under the project assets folder",
        layout->name, layout->graphics_resource);
    return image;
  }

  if (uses_layout && !layout->uploads.empty() &&
      layout_resource.size() != layout->UploadBytes()) {
    image.status = SpritePreviewStatus::kMissingResource;
    image.reason = absl::StrFormat(
        "OAM layout '%s' needs '%s' under the project code or assets folder",
        layout->name, layout->uploads.front().path);
    return image;
  }

  Sprite preview = sprite;
  preview.RenderPreviewGraphics(graphics, layout, layout_resource);
  if (!uses_layout && preview.preview_is_placeholder()) {
    image.status = SpritePreviewStatus::kPlaceholder;
    image.reason = absl::StrFormat(
        "No preview routine for sprite 0x%02X; the editor shows a generic "
        "placeholder tile",
        sprite.id());
    return image;
  }

  const SDL_Rect bounds = preview.preview_bounds();
  const auto* pixels = preview.preview_graphics();
  if (pixels == nullptr || bounds.w <= 0 || bounds.h <= 0 ||
      pixels->size() < static_cast<size_t>(bounds.w) * bounds.h) {
    image.status = SpritePreviewStatus::kEmpty;
    image.reason = "Preview produced no pixel buffer";
    return image;
  }

  int min_x = bounds.w;
  int min_y = bounds.h;
  int max_x = -1;
  int max_y = -1;
  for (int y = 0; y < bounds.h; ++y) {
    for (int x = 0; x < bounds.w; ++x) {
      if ((*pixels)[static_cast<size_t>(y) * bounds.w + x] == 0)
        continue;
      min_x = std::min(min_x, x);
      min_y = std::min(min_y, y);
      max_x = std::max(max_x, x);
      max_y = std::max(max_y, y);
    }
  }
  if (max_x < 0) {
    image.status = SpritePreviewStatus::kEmpty;
    image.reason =
        "Every preview pixel is transparent: the context's sprite sheets do "
        "not hold this sprite's tiles";
    return image;
  }

  image.status = SpritePreviewStatus::kOk;
  image.width = max_x - min_x + 1;
  image.height = max_y - min_y + 1;
  image.offset_x = bounds.x + min_x;
  image.offset_y = bounds.y + min_y;
  image.indices.resize(static_cast<size_t>(image.width) * image.height);
  for (int y = 0; y < image.height; ++y) {
    const auto row =
        pixels->begin() + static_cast<size_t>(min_y + y) * bounds.w + min_x;
    std::copy_n(row, image.width,
                image.indices.begin() + static_cast<size_t>(y) * image.width);
  }
  return image;
}

SpriteCgram SpriteCgramFromPalette(const gfx::SnesPalette& palette) {
  SpriteCgram cgram{};
  for (size_t i = 0; i < cgram.size(); ++i) {
    cgram[i] = SDL_Color{0, 0, 0, 255};
    if (i < palette.size()) {
      const auto rgb = palette[i].rgb();
      cgram[i] =
          SDL_Color{static_cast<uint8_t>(rgb.x), static_cast<uint8_t>(rgb.y),
                    static_cast<uint8_t>(rgb.z), 255};
    }
  }
  return cgram;
}

absl::StatusOr<std::vector<uint8_t>> EncodeSpritePreviewPng(
    const SpritePreviewImage& image, const SpriteCgram& cgram) {
  if (image.status != SpritePreviewStatus::kOk || image.width <= 0 ||
      image.height <= 0 ||
      image.indices.size() != static_cast<size_t>(image.width) * image.height) {
    return absl::FailedPreconditionError(
        "Only a rendered (status ok) sprite preview can be encoded");
  }
  std::vector<std::array<uint8_t, 4>> palette(cgram.size());
  for (size_t i = 0; i < cgram.size(); ++i) {
    palette[i] = {cgram[i].r, cgram[i].g, cgram[i].b,
                  static_cast<uint8_t>(i == 0 ? 0 : 255)};
  }
  return util::EncodeIndexedPng(image.width, image.height, image.indices,
                                palette);
}

std::string SpritePreviewDigest(const SpritePreviewImage& image,
                                const SpriteCgram& cgram) {
  // FNV-1a 64: stable across platforms and runs, no extra dependency.
  uint64_t hash = 0xcbf29ce484222325ULL;
  const auto mix = [&hash](uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
      hash ^= (value >> shift) & 0xFF;
      hash *= 0x100000001b3ULL;
    }
  };
  mix(static_cast<uint32_t>(image.width));
  mix(static_cast<uint32_t>(image.height));
  mix(static_cast<uint32_t>(image.offset_x));
  mix(static_cast<uint32_t>(image.offset_y));
  std::array<bool, 256> used{};
  for (const uint8_t index : image.indices) {
    mix(index);
    used[index] = true;
  }
  for (size_t i = 1; i < used.size(); ++i) {
    if (!used[i])
      continue;
    mix(static_cast<uint32_t>(i));
    mix(static_cast<uint32_t>(cgram[i].r) | (cgram[i].g << 8) |
        (cgram[i].b << 16));
  }
  return absl::StrFormat("%016x", hash);
}

}  // namespace yaze::zelda3
