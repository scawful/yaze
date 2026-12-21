#ifndef YAZE_ZELDA3_SPRITE_SPRITE_PALETTE_ROWS_H_
#define YAZE_ZELDA3_SPRITE_SPRITE_PALETTE_ROWS_H_

#include <array>

#include "app/gfx/types/snes_palette.h"

namespace yaze::zelda3 {

// Outdoor OBJ palette loads at $1B:EC77, EC9E, ECC5, ECE4 and ED91.
// The two area selectors have already been resolved for the active phase.
// Equipment defaults to the first tier without a live save context.
inline std::array<gfx::SnesColor, 128> OutdoorSpriteColors(
    const gfx::PaletteGroupMap& groups, bool dark, const gfx::SnesPalette& sp5,
    const gfx::SnesPalette& sp6) {
  std::array<gfx::SnesColor, 128> out{};
  auto copy = [&](const gfx::SnesPalette& src, int dest, int count,
                  int start = 0) {
    for (int i = 0; i < count && start + i < src.size(); ++i) {
      out[dest + i] = src[start + i];
      out[dest + i].set_transparent(false);
    }
  };
  auto load = [&](const gfx::PaletteGroup& group, int index, int dest,
                  int count) {
    if (index < group.size())
      copy(group.palette_ref(index), dest, count);
  };
  load(groups.sprites_aux1, dark ? 3 : 1, 0x01, 7);
  load(groups.sprites_aux2, dark ? 9 : 7, 0x09, 7);
  if (!groups.global_sprites.empty()) {
    const int bank = dark && groups.global_sprites.size() > 1 ? 1 : 0;
    for (int r = 0; r < 4; ++r) {
      copy(groups.global_sprites.palette_ref(bank), 0x11 + r * 16, 15, r * 15);
    }
  }
  copy(sp5, 0x51, 7);
  load(groups.swords, 0, 0x59, 3);
  load(groups.shields, 0, 0x5C, 4);
  copy(sp6, 0x61, 7);
  load(groups.sprites_aux2, dark ? 8 : 6, 0x69, 7);
  load(groups.armors, 0, 0x71, 15);
  for (int r = 0; r < 8; ++r)
    out[r * 16].set_transparent(true);
  return out;
}

}  // namespace yaze::zelda3
#endif  // YAZE_ZELDA3_SPRITE_SPRITE_PALETTE_ROWS_H_
