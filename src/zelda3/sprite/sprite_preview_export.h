#ifndef YAZE_ZELDA3_SPRITE_SPRITE_PREVIEW_EXPORT_H
#define YAZE_ZELDA3_SPRITE_SPRITE_PREVIEW_EXPORT_H

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "app/platform/sdl_compat.h"

namespace yaze {
namespace gfx {
class SnesPalette;
}  // namespace gfx
namespace zelda3 {

class Sprite;
struct SpriteOamLayout;

/**
 * @file sprite_preview_export.h
 * @brief Headless sprite previews: the editor's preview pixels as PNGs.
 *
 * Wraps Sprite::RenderPreviewGraphics, the routine the dungeon canvas,
 * sprite panel and usage previews already draw with, so CLI exports match
 * the GUI. Input is a room-style 0x10000-byte graphics buffer (sprite sheets
 * in slots 8-15; Room::get_gfx_buffer() or OverworldMap::current_graphics())
 * and a 256-color CGRAM. Output pixels are CGRAM indices; index 0 is
 * transparent. No ImGui and no textures.
 */

/// Why a preview has (or lacks) art.
enum class SpritePreviewStatus {
  kOk,               // drawn by a known routine or OAM layout
  kPlaceholder,      // no draw routine: Draw() used its generic tile
  kEmpty,            // known routine, but every pixel came out transparent
  kMissingResource,  // OAM layout needs an absent OBJ page or project sheet
  kOverlord,         // overlords are invisible spawners; nothing to draw
};

/// Stable lowercase name used in JSON ("ok", "placeholder", ...).
const char* SpritePreviewStatusName(SpritePreviewStatus status);

struct SpritePreviewImage {
  SpritePreviewStatus status = SpritePreviewStatus::kEmpty;
  // "vanilla_draw" or "oam_layout:<layout name>".
  std::string source;
  // Empty for kOk; otherwise a one-line explanation.
  std::string reason;
  // Cropped to the opaque pixels. Zero for every status except kOk.
  int width = 0;
  int height = 0;
  // Add to the sprite's top-left pixel position (dungeon: tile * 16;
  // overworld: the placement's pixel position) to place the PNG's top-left.
  int offset_x = 0;
  int offset_y = 0;
  std::vector<uint8_t> indices;  // width * height CGRAM indices, 0 = clear
};

/**
 * @brief Renders `sprite` the way the dungeon canvas does, then crops it.
 *
 * `layout` and `layout_resource` are the values the GUI passes:
 * SpriteOamRegistry::GetDungeonPreviewOverride() for rooms and
 * SpritePreviewResourceCache::GetGraphics(). The sprite is copied; the
 * caller's preview buffer is untouched.
 */
SpritePreviewImage RenderSpritePreview(
    const Sprite& sprite, std::span<const uint8_t> graphics,
    const SpriteOamLayout* layout = nullptr,
    std::span<const uint8_t> layout_resource = {});

using SpriteCgram = std::array<SDL_Color, 256>;

/// CGRAM built from a resolved 256-color palette (OverworldMap palettes).
/// Missing entries stay black; every color is opaque.
SpriteCgram SpriteCgramFromPalette(const gfx::SnesPalette& palette);

/// 8-bit indexed PNG of a kOk preview with all 256 CGRAM entries as PLTE;
/// entry 0 is fully transparent so the CGRAM indices survive in the file.
absl::StatusOr<std::vector<uint8_t>> EncodeSpritePreviewPng(
    const SpritePreviewImage& image, const SpriteCgram& cgram);

/// 16 hex digits identifying the pixels, anchor and the colors they use.
/// Two contexts that produce the same digest produce the same PNG.
std::string SpritePreviewDigest(const SpritePreviewImage& image,
                                const SpriteCgram& cgram);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_SPRITE_SPRITE_PREVIEW_EXPORT_H
