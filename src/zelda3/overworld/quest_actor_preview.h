#pragma once
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/quest_placements.h"
#include "zelda3/sprite/sprite_preview_export.h"

namespace yaze::zelda3 {
struct QuestActorPreview {
  std::vector<uint8_t> pixels;
  SpriteCgram colors;
};
inline QuestActorPreview PreviewQuestActor(const QuestPlacements::Point& p,
                                           const std::string& art,
                                           const OverworldMap& map) {
  if (art.size() != 2048 || p.chr < 64 || p.chr > 110 || p.chr % 16 == 15 ||
      p.row < 0 || p.row > 7)
    return {};
  auto colors = zelda3::SpriteCgramFromPalette(map.current_palette());
  // FrogChoir_PaletteTable, neutral lighting. The red actor uses global SP-1.
  constexpr uint16_t choir[] = {0,      0x14A5, 0x7FFF, 0x42DB, 0x150E, 0x29A5,
                                0x4ACA, 0x67B4, 0x40B0, 0x6CBB, 0x7D7F, 0x254B,
                                0x35CF, 0x4E95, 0x1639, 0x171E};
  for (int i = 1; i < 16; ++i) {
    auto component = [&](int shift) {
      return static_cast<uint8_t>(((choir[i] >> shift) & 31) * 255 / 31);
    };
    colors[0xe0 + i] = {component(0), component(5), component(10), 255};
  }
  std::vector<uint8_t> pixels(256);
  for (int v = 0; v < 16; ++v)
    for (int u = 0; u < 16; ++u) {
      const int at = (p.chr - 64 + u / 8 + 16 * (v / 8)) * 32 + 2 * (v % 8);
      int index = 0;
      for (int plane = 0; plane < 4; ++plane)
        index |=
            ((static_cast<uint8_t>(art[at + 16 * (plane / 2) + plane % 2]) >>
              (7 - u % 8)) &
             1)
            << plane;
      if (index)
        pixels[v * 16 + u] = 128 + p.row * 16 + index;
    }
  return {std::move(pixels), colors};
}
}  // namespace yaze::zelda3
