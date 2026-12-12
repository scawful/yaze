#ifndef YAZE_ZELDA3_OVERWORLD_GRAPHICS_PREVIEW_H_
#define YAZE_ZELDA3_OVERWORLD_GRAPHICS_PREVIEW_H_

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze::zelda3 {

using PreviewTile8 = std::array<uint8_t, 64>;
using AreaGraphicsPreview = std::map<uint16_t, PreviewTile8>;
using OverworldGraphicsPreview = std::map<int, AreaGraphicsPreview>;

// Guards are effective semantic Tile16 words (TL, TR, BL, BR), never
// character numbers from a compiled resident pack.
struct PhysicalPageDisplayRule {
  uint16_t donor_tile16;
  std::array<uint16_t, 4> source_words;
  std::array<uint16_t, 4> donor_source_words;
  bool operator==(const PhysicalPageDisplayRule&) const = default;

  std::array<uint16_t, 4> MirroredWords() const {
    std::array<uint16_t, 4> result;
    for (int q = 0; q < 4; ++q)
      result[q] = donor_source_words[q ^ 1] ^ 0x4000;
    return result;
  }
};

struct AreaGraphicsDisplayOverride {
  std::optional<std::array<uint16_t, 128>> bg_palette_words;
  std::map<uint16_t, std::array<uint16_t, 4>> display_words;
  using PageRules = std::map<uint16_t, PhysicalPageDisplayRule>;
  std::map<int, PageRules> physical_pages;

  // Materialize only the requested page. A parent is itself a physical page,
  // so its own rules must never enter the inherited area-wide display words.
  AreaGraphicsDisplayOverride ForPage(int page) const {
    AreaGraphicsDisplayOverride result{bg_palette_words, display_words, {}};
    if (auto it = physical_pages.find(page); it != physical_pages.end()) {
      result.physical_pages.emplace(*it);
      for (const auto& [tile, rule] : it->second)
        result.display_words[tile] = rule.MirroredWords();
    }
    return result;
  }
  bool empty() const {
    return !bg_palette_words.has_value() && display_words.empty() &&
           physical_pages.empty();
  }
  bool operator==(const AreaGraphicsDisplayOverride&) const = default;
};
using OverworldGraphicsDisplayOverrides =
    std::map<int, AreaGraphicsDisplayOverride>;

// Decode raw SNES 4bpp DMA bytes into BG character IDs. VRAM addresses are
// words; character data is 32 bytes per tile. No ROM or shared sheet is changed.
inline absl::StatusOr<AreaGraphicsPreview> DecodeGraphicsPreviewTransfer(
    std::span<const uint8_t> bytes, int destination_word, int bg_base_word) {
  if (bg_base_word < 0 || bg_base_word > 0x4000 || destination_word < 0 ||
      destination_word > 0x7FFF) {
    return absl::InvalidArgumentError("Preview VRAM word address out of range");
  }
  const int offset = (destination_word - bg_base_word) * 2;
  if (offset < 0 || offset % 32 != 0 || bytes.empty() ||
      bytes.size() % 32 != 0 || bytes.size() > 0x8000 ||
      static_cast<size_t>(offset) + bytes.size() > 0x8000 ||
      destination_word * 2 + bytes.size() > 0x10000) {
    return absl::InvalidArgumentError(
        "Preview DMA must contain aligned 4bpp BG characters within VRAM");
  }
  AreaGraphicsPreview result;
  for (size_t tile = 0; tile < bytes.size() / 32; ++tile) {
    PreviewTile8 pixels{};
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        for (int plane = 0; plane < 4; ++plane) {
          const size_t source =
              tile * 32 + (plane / 2) * 16 + y * 2 + plane % 2;
          pixels[y * 8 + x] |= ((bytes[source] >> (7 - x)) & 1) << plane;
        }
      }
    }
    result.emplace(static_cast<uint16_t>(offset / 32 + tile), pixels);
  }
  return result;
}

inline void ApplyGraphicsPreview(const AreaGraphicsPreview& preview,
                                 std::vector<uint8_t>& graphics) {
  constexpr int kWidth = 128;
  for (const auto& [id, pixels] : preview) {
    const size_t origin = (id / 16 * 8) * kWidth + (id % 16) * 8;
    if (origin + 7 * kWidth + 8 > graphics.size())
      continue;
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x)
        graphics[origin + y * kWidth + x] = pixels[y * 8 + x];
    }
  }
}

}  // namespace yaze::zelda3
#endif
