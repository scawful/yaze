#include "zelda3/gfx_sheet_png.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <string>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/gfx/types/graphics_sheet_constants.h"
#include "app/gfx/types/snes_tile.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::zelda3 {
namespace {

constexpr int kSheetWidth = 128;
constexpr int kSheetHeight = 32;
constexpr int kBlockSize = 16;

std::pair<int, int> BlockOrigin(int block) {
  return {(block % 8) * kBlockSize, (block / 8) * kBlockSize};
}

SheetColor ToSheetColor(const SDL_Color& color) {
  return {color.r, color.g, color.b};
}

absl::StatusOr<Room> LoadRoomWithPalettes(Rom& rom, GameData& data, int room) {
  const int room_count =
      rom.is_loaded() ? ResolveRoomCount(rom.vector()) : kNumberOfRooms;
  if (room < 0 || room >= room_count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Room 0x%X is out of range", room));
  }
  if (data.palette_groups.dungeon_main.size() == 0) {
    return absl::FailedPreconditionError("Dungeon palettes are not loaded");
  }
  Room loaded = LoadRoomHeaderFromRom(&rom, room);
  loaded.SetGameData(&data);
  return loaded;
}

}  // namespace

SheetPalette GrayscaleSheetPalette() {
  SheetPalette palette;
  for (int i = 0; i < 8; ++i) {
    const auto level = static_cast<uint8_t>(i * 255 / 7);
    palette[i] = {level, level, level};
  }
  return palette;
}

absl::StatusOr<SheetPalette> RoomBackgroundSheetPalette(Rom& rom,
                                                        GameData& data,
                                                        int room, int row) {
  if (row < 0 || row > 7) {
    return absl::InvalidArgumentError("Background palette row must be 0-7");
  }
  ASSIGN_OR_RETURN(Room loaded, LoadRoomWithPalettes(rom, data, room));
  const int palette_id = loaded.ResolveDungeonPaletteId();
  const auto group = BuildDungeonRenderPaletteGroupFromGameData(
      data.palette_groups.dungeon_main.palette_ref(palette_id), &data);
  if (row >= static_cast<int>(group.size()) ||
      group.palette_ref(row).size() < 8) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room 0x%X has no background palette row %d", room, row));
  }
  SheetPalette palette;
  for (int i = 0; i < 8; ++i) {
    const auto rgb = group.palette_ref(row)[i].rgb();
    palette[i] = {static_cast<uint8_t>(rgb.x), static_cast<uint8_t>(rgb.y),
                  static_cast<uint8_t>(rgb.z)};
  }
  return palette;
}

bool IsHighHalfSpriteSheet(int sheet) {
  switch (sheet - kSpriteSheetBase) {
    case 0x52:
    case 0x53:
    case 0x5A:
    case 0x5B:
    case 0x5C:
    case 0x5E:
    case 0x5F:
      return true;
    default:
      return false;
  }
}

absl::StatusOr<SheetPalette> RoomSpriteSheetPalette(Rom& rom, GameData& data,
                                                    int room, int row,
                                                    bool high_half) {
  if (row < 0 || row > 7) {
    return absl::InvalidArgumentError("Sprite palette row must be 0-7");
  }
  ASSIGN_OR_RETURN(Room loaded, LoadRoomWithPalettes(rom, data, room));
  const auto cgram = BuildDungeonSpriteRenderPalette(loaded, &data);
  SheetPalette palette;
  for (int i = 0; i < 8; ++i) {
    palette[i] = ToSheetColor(cgram[(8 + row) * 16 + (high_half ? 8 : 0) + i]);
  }
  return palette;
}

absl::StatusOr<std::vector<uint8_t>> ExportSheetBlocksPng(
    const std::vector<uint8_t>& snes_3bpp, const SheetPalette& palette,
    int first_block, int block_count) {
  if (snes_3bpp.size() != kGfxSheet3bppBytes) {
    return absl::InvalidArgumentError("A 3bpp sheet is 0x600 bytes");
  }
  if (first_block < 0 || block_count <= 0 ||
      first_block + block_count > kGfxSheetBlockCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Blocks %d-%d are outside the sheet's 16 blocks",
                        first_block, first_block + block_count - 1));
  }
  const auto sheet = gfx::SnesTo8bppSheet(snes_3bpp, 3);
  const int columns = std::min(block_count, 8);
  const int rows = (block_count + 7) / 8;
  const int width = columns * kBlockSize;
  const int height = rows * kBlockSize;
  std::vector<uint8_t> indices(static_cast<size_t>(width) * height, 0);
  for (int k = 0; k < block_count; ++k) {
    const auto [sx, sy] = BlockOrigin(first_block + k);
    const int dx = (k % 8) * kBlockSize;
    const int dy = (k / 8) * kBlockSize;
    for (int y = 0; y < kBlockSize; ++y) {
      for (int x = 0; x < kBlockSize; ++x) {
        indices[(dy + y) * width + dx + x] =
            sheet[(sy + y) * kSheetWidth + sx + x] & 0x07;
      }
    }
  }
  std::vector<std::array<uint8_t, 4>> png_palette;
  for (int i = 0; i < 8; ++i) {
    png_palette.push_back({palette[i][0], palette[i][1], palette[i][2],
                           static_cast<uint8_t>(i == 0 ? 0 : 255)});
  }
  return util::EncodeIndexedPng(width, height, indices, png_palette);
}

absl::StatusOr<std::vector<uint8_t>> ExportSheetDiffPng(
    const std::vector<uint8_t>& before_3bpp,
    const std::vector<uint8_t>& after_3bpp, const SheetPalette& palette,
    int scale) {
  if (scale < 1 || scale > 8)
    return absl::InvalidArgumentError("Choose a sheet diff scale from 1 to 8");
  if (before_3bpp.size() != kGfxSheet3bppBytes ||
      after_3bpp.size() != kGfxSheet3bppBytes) {
    return absl::InvalidArgumentError("A 3bpp sheet is 0x600 bytes");
  }
  constexpr int kPanel = kSheetWidth * kSheetHeight;
  constexpr uint8_t kHighlight = 8;
  const auto before = gfx::SnesTo8bppSheet(before_3bpp, 3);
  const auto after = gfx::SnesTo8bppSheet(after_3bpp, 3);
  std::vector<uint8_t> indices(static_cast<size_t>(kPanel) * 3, 0);
  for (int i = 0; i < kPanel; ++i) {
    indices[i] = before[i] & 0x07;
    indices[kPanel + i] = after[i] & 0x07;
    if (indices[i] != indices[kPanel + i])
      indices[2 * kPanel + i] = kHighlight;
  }
  std::vector<std::array<uint8_t, 4>> png_palette;
  for (int i = 0; i < 8; ++i) {
    png_palette.push_back({palette[i][0], palette[i][1], palette[i][2],
                           static_cast<uint8_t>(i == 0 ? 0 : 255)});
  }
  png_palette.push_back({255, 0, 255, 255});
  if (scale != 1) {
    const int width = kSheetWidth * scale, height = kSheetHeight * 3 * scale;
    std::vector<uint8_t> expanded(width * height);
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
        expanded[y * width + x] =
            indices[(y / scale) * kSheetWidth + x / scale];
    return util::EncodeIndexedPng(width, height, expanded, png_palette);
  }
  return util::EncodeIndexedPng(kSheetWidth, kSheetHeight * 3, indices,
                                png_palette);
}

absl::StatusOr<SheetImportResult> ImportSheetBlocksPng(
    const std::vector<uint8_t>& snes_3bpp, const util::PngImage& png,
    int first_block, const SheetPalette& palette) {
  if (snes_3bpp.size() != kGfxSheet3bppBytes) {
    return absl::InvalidArgumentError("A 3bpp sheet is 0x600 bytes");
  }
  if (png.width % kBlockSize != 0 || png.height % kBlockSize != 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "PNG is %dx%d; width and height must be multiples of 16", png.width,
        png.height));
  }
  const int columns = png.width / kBlockSize;
  const int block_count = columns * (png.height / kBlockSize);
  if (first_block < 0 || first_block + block_count > kGfxSheetBlockCount) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "The PNG holds %d 16x16 blocks; starting at block %d it runs past "
        "block 15",
        block_count, first_block));
  }

  // Resolve every pixel to a 3bpp index before touching the sheet.
  std::vector<uint8_t> values(static_cast<size_t>(png.width) * png.height);
  std::vector<std::string> offenders;
  int bad_pixels = 0;
  for (int y = 0; y < png.height; ++y) {
    for (int x = 0; x < png.width; ++x) {
      const size_t i = static_cast<size_t>(y) * png.width + x;
      int value = -1;
      std::string seen;
      if (png.indexed) {
        value = png.indices[i];
        seen = absl::StrFormat("index %d", value);
        if (value > 7) {
          value = -1;
        }
      } else {
        const uint8_t* p = &png.rgba[i * 4];
        seen = absl::StrFormat("#%02X%02X%02X", p[0], p[1], p[2]);
        if (p[3] == 0) {
          value = 0;
        } else if (p[3] == 255) {
          for (int c = 0; c < 8; ++c) {
            if (palette[c][0] == p[0] && palette[c][1] == p[1] &&
                palette[c][2] == p[2]) {
              value = c;
              break;
            }
          }
        }
      }
      if (value < 0) {
        ++bad_pixels;
        if (offenders.size() < 8) {
          offenders.push_back(absl::StrFormat("(%d,%d) %s", x, y, seen));
        }
        continue;
      }
      values[i] = static_cast<uint8_t>(value);
    }
  }
  if (bad_pixels > 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%d pixel(s) are not 3bpp indices 0-7 of the sheet palette; nothing "
        "was imported. First: %s",
        bad_pixels, absl::StrJoin(offenders, ", ")));
  }

  const auto old_sheet = gfx::SnesTo8bppSheet(snes_3bpp, 3);
  std::vector<uint8_t> sheet = old_sheet;
  for (int k = 0; k < block_count; ++k) {
    const auto [dx, dy] = BlockOrigin(first_block + k);
    const int sx = (k % columns) * kBlockSize;
    const int sy = (k / columns) * kBlockSize;
    for (int y = 0; y < kBlockSize; ++y) {
      for (int x = 0; x < kBlockSize; ++x) {
        sheet[(dy + y) * kSheetWidth + dx + x] =
            values[(sy + y) * png.width + sx + x];
      }
    }
  }

  SheetImportResult result;
  result.snes_3bpp = gfx::IndexedToSnesSheet(sheet, 3);
  result.snes_3bpp.resize(kGfxSheet3bppBytes);
  for (int block = 0; block < kGfxSheetBlockCount; ++block) {
    const auto [bx, by] = BlockOrigin(block);
    bool changed = false;
    for (int y = 0; y < kBlockSize && !changed; ++y) {
      for (int x = 0; x < kBlockSize; ++x) {
        const size_t i = (by + y) * kSheetWidth + bx + x;
        if ((sheet[i] & 7) != (old_sheet[i] & 7)) {
          changed = true;
          break;
        }
      }
    }
    if (changed) {
      result.changed_blocks.push_back(block);
    }
  }
  for (int tile = 0; tile < 64; ++tile) {
    if (!std::equal(result.snes_3bpp.begin() + tile * 24,
                    result.snes_3bpp.begin() + tile * 24 + 24,
                    snes_3bpp.begin() + tile * 24)) {
      result.changed_tiles.push_back(tile);
    }
  }
  for (size_t i = 0; i < snes_3bpp.size();) {
    if (result.snes_3bpp[i] == snes_3bpp[i]) {
      ++i;
      continue;
    }
    size_t end = i;
    while (end < snes_3bpp.size() && result.snes_3bpp[end] != snes_3bpp[end]) {
      ++end;
    }
    result.changed_ranges.emplace_back(static_cast<int>(i),
                                       static_cast<int>(end));
    i = end;
  }
  return result;
}

absl::StatusOr<util::PngImage> CropPng(const util::PngImage& png,
                                       const PngRect& rect) {
  if (rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0 ||
      rect.x + rect.width > png.width || rect.y + rect.height > png.height) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Crop %d,%d %dx%d is outside the %dx%d PNG", rect.x, rect.y, rect.width,
        rect.height, png.width, png.height));
  }
  util::PngImage out;
  out.width = rect.width;
  out.height = rect.height;
  out.indexed = png.indexed;
  out.palette = png.palette;
  const size_t channels = png.indexed ? 1 : 4;
  const auto& src = png.indexed ? png.indices : png.rgba;
  auto& dst = png.indexed ? out.indices : out.rgba;
  dst.reserve(static_cast<size_t>(rect.width) * rect.height * channels);
  for (int y = rect.y; y < rect.y + rect.height; ++y) {
    const size_t begin =
        (static_cast<size_t>(y) * png.width + rect.x) * channels;
    dst.insert(dst.end(), src.begin() + begin,
               src.begin() + begin + rect.width * channels);
  }
  return out;
}

namespace {

constexpr int kRemapTile = 8;

// RGBA of pixel `i`, or an error for an index past the PNG palette.
absl::StatusOr<std::array<uint8_t, 4>> PixelRgba(const util::PngImage& png,
                                                 size_t i) {
  if (!png.indexed) {
    return std::array<uint8_t, 4>{png.rgba[i * 4], png.rgba[i * 4 + 1],
                                  png.rgba[i * 4 + 2], png.rgba[i * 4 + 3]};
  }
  const uint8_t index = png.indices[i];
  if (index >= png.palette.size()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Pixel %zu uses index %d past the PNG's %zu-color palette", i, index,
        png.palette.size()));
  }
  return png.palette[index];
}

bool IsRemapTransparent(const std::array<uint8_t, 4>& p,
                        const PaletteRemapOptions& options) {
  if (p[3] < 128) {
    return true;
  }
  const auto& key = options.transparent_color;
  return key.has_value() && (*key)[0] == p[0] && (*key)[1] == p[1] &&
         (*key)[2] == p[2];
}

int ColorDistanceSquared(const std::array<uint8_t, 4>& p, const SheetColor& c) {
  const int dr = p[0] - c[0];
  const int dg = p[1] - c[1];
  const int db = p[2] - c[2];
  return dr * dr + dg * dg + db * db;
}

uint16_t Bgr555(const std::array<uint8_t, 4>& p) {
  return static_cast<uint16_t>((p[0] >> 3) | ((p[1] >> 3) << 5) |
                               ((p[2] >> 3) << 10));
}

}  // namespace

absl::StatusOr<PaletteRemapResult> RemapPngToPalette(
    const util::PngImage& png, const std::vector<SheetColor>& palette,
    const PaletteRemapOptions& options) {
  if (palette.size() != 8 && palette.size() != 16) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "A palette row has 8 (3bpp) or 16 (4bpp) colors, not %zu",
        palette.size()));
  }
  if (png.width <= 0 || png.height <= 0 || png.width % kRemapTile != 0 ||
      png.height % kRemapTile != 0) {
    return absl::InvalidArgumentError(
        absl::StrFormat("PNG is %dx%d; width and height must be multiples of 8",
                        png.width, png.height));
  }
  PaletteRemapResult result;
  result.colors_available = static_cast<int>(palette.size()) - 1;
  const size_t pixel_count = static_cast<size_t>(png.width) * png.height;
  std::vector<uint8_t> indices(pixel_count, 0);
  std::vector<int> errors(pixel_count, 0);
  std::map<uint32_t, std::pair<uint8_t, int>> nearest;  // rgb -> index, d^2
  std::set<uint16_t> all_colors;
  double total_error = 0.0;

  const int tiles_wide = png.width / kRemapTile;
  const int tiles_high = png.height / kRemapTile;
  for (int ty = 0; ty < tiles_high; ++ty) {
    for (int tx = 0; tx < tiles_wide; ++tx) {
      PaletteRemapTile tile;
      tile.x = tx * kRemapTile;
      tile.y = ty * kRemapTile;
      std::set<uint16_t> colors;
      std::set<uint8_t> used;
      std::map<uint8_t, std::set<uint16_t>> colors_by_index;
      double tile_error = 0.0;
      for (int y = tile.y; y < tile.y + kRemapTile; ++y) {
        for (int x = tile.x; x < tile.x + kRemapTile; ++x) {
          const size_t i = static_cast<size_t>(y) * png.width + x;
          ASSIGN_OR_RETURN(const auto p, PixelRgba(png, i));
          if (IsRemapTransparent(p, options)) {
            continue;
          }
          const uint32_t rgb = (p[0] << 16) | (p[1] << 8) | p[2];
          auto it = nearest.find(rgb);
          if (it == nearest.end()) {
            uint8_t best = 1;
            int best_d = ColorDistanceSquared(p, palette[1]);
            for (size_t c = 2; c < palette.size(); ++c) {
              const int d = ColorDistanceSquared(p, palette[c]);
              if (d < best_d) {
                best = static_cast<uint8_t>(c);
                best_d = d;
              }
            }
            it = nearest.emplace(rgb, std::make_pair(best, best_d)).first;
          }
          const int error = static_cast<int>(
              std::lround(std::sqrt(static_cast<double>(it->second.second))));
          indices[i] = it->second.first;
          errors[i] = error;
          colors.insert(Bgr555(p));
          used.insert(it->second.first);
          colors_by_index[it->second.first].insert(Bgr555(p));
          tile_error += std::sqrt(static_cast<double>(it->second.second));
          tile.max_error = std::max(tile.max_error, error);
          ++tile.opaque_pixels;
        }
      }
      tile.source_colors = static_cast<int>(colors.size());
      tile.used_indices = static_cast<int>(used.size());
      tile.mean_error =
          tile.opaque_pixels > 0 ? tile_error / tile.opaque_pixels : 0.0;
      tile.over_budget = tile.source_colors > result.colors_available;
      if (tile.over_budget) {
        result.over_budget.push_back(static_cast<int>(result.tiles.size()));
      }
      // Distinct donor colors per index; any index holding two is a merge
      // the art did not ask for, even when the tile fits the row's budget.
      for (const auto& [index, donor_colors] : colors_by_index) {
        if (donor_colors.size() > 1) {
          tile.collapsed = true;
          tile.merged_colors += static_cast<int>(donor_colors.size()) - 1;
        }
      }
      if (tile.collapsed) {
        result.collapsed.push_back(static_cast<int>(result.tiles.size()));
      }
      all_colors.insert(colors.begin(), colors.end());
      total_error += tile_error;
      result.opaque_pixels += tile.opaque_pixels;
      result.max_error = std::max(result.max_error, tile.max_error);
      result.tiles.push_back(tile);
    }
  }
  result.source_colors = static_cast<int>(all_colors.size());
  result.mean_error =
      result.opaque_pixels > 0 ? total_error / result.opaque_pixels : 0.0;
  result.refused = (!result.over_budget.empty() || !result.collapsed.empty()) &&
                   !options.merge_over_budget;
  if (result.refused) {
    return result;
  }
  result.image.width = png.width;
  result.image.height = png.height;
  result.image.indexed = true;
  result.image.indices = std::move(indices);
  result.image.palette.reserve(palette.size());
  for (size_t c = 0; c < palette.size(); ++c) {
    result.image.palette.push_back({palette[c][0], palette[c][1], palette[c][2],
                                    static_cast<uint8_t>(c == 0 ? 0 : 255)});
  }
  return result;
}

absl::StatusOr<std::vector<uint8_t>> ExportPaletteRemapPreviewPng(
    const util::PngImage& source, const std::vector<SheetColor>& palette,
    const PaletteRemapResult& result, const PaletteRemapOptions& options,
    int scale) {
  if (scale < 1 || scale > 16) {
    return absl::InvalidArgumentError("Preview scale must be 1-16");
  }
  const int w = source.width;
  const int h = source.height;
  if (result.tiles.size() != static_cast<size_t>(w / kRemapTile) *
                                 static_cast<size_t>(h / kRemapTile)) {
    return absl::InvalidArgumentError("Remap result does not match the PNG");
  }
  constexpr int kGap = 4;
  const int panel_w = w * scale;
  const int out_w = panel_w * 3 + kGap * 2;
  const int out_h = h * scale;
  std::vector<uint8_t> rgba(static_cast<size_t>(out_w) * out_h * 4, 0);
  auto put = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    uint8_t* p = &rgba[(static_cast<size_t>(y) * out_w + x) * 4];
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = 255;
  };
  for (int y = 0; y < out_h; ++y) {
    for (int x = 0; x < out_w; ++x) {
      put(x, y, 0x20, 0x20, 0x28);  // gaps
    }
  }
  auto fill = [&](int panel, int px, int py, uint8_t r, uint8_t g, uint8_t b) {
    const int ox = panel * (panel_w + kGap) + px * scale;
    for (int dy = 0; dy < scale; ++dy) {
      for (int dx = 0; dx < scale; ++dx) {
        put(ox + dx, py * scale + dy, r, g, b);
      }
    }
  };
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t i = static_cast<size_t>(y) * w + x;
      ASSIGN_OR_RETURN(const auto p, PixelRgba(source, i));
      const bool transparent = IsRemapTransparent(p, options);
      const uint8_t check = ((x / 4 + y / 4) % 2) ? 0xC0 : 0x90;
      if (transparent) {
        fill(0, x, y, check, check, check);
      } else {
        fill(0, x, y, p[0], p[1], p[2]);
      }
      if (result.refused || result.image.indices.size() <= i) {
        fill(1, x, y, 0x30, 0x30, 0x30);
      } else {
        const uint8_t index = result.image.indices[i];
        if (index == 0) {
          fill(1, x, y, check, check, check);
        } else {
          const auto& c = palette[index];
          fill(1, x, y, c[0], c[1], c[2]);
        }
      }
      if (transparent) {
        fill(2, x, y, check, check, check);
      } else {
        int nearest = ColorDistanceSquared(p, palette[1]);
        for (size_t c = 2; c < palette.size(); ++c) {
          nearest = std::min(nearest, ColorDistanceSquared(p, palette[c]));
        }
        const int error = static_cast<int>(
            std::lround(std::sqrt(static_cast<double>(nearest))));
        const auto level = static_cast<uint8_t>(std::min(255, error * 4));
        fill(2, x, y, level, level, level);
      }
    }
  }
  for (int t : result.collapsed) {
    const auto& tile = result.tiles[t];
    // Magenta: over budget; orange: collapsed within budget.
    const uint8_t g = tile.over_budget ? 0x00 : 0x80;
    const uint8_t b = tile.over_budget ? 0xFF : 0x00;
    for (int panel = 0; panel < 3; ++panel) {
      const int ox = panel * (panel_w + kGap) + tile.x * scale;
      const int oy = tile.y * scale;
      const int size = kRemapTile * scale;
      for (int k = 0; k < size; ++k) {
        put(ox + k, oy, 0xFF, g, b);
        put(ox + k, oy + size - 1, 0xFF, g, b);
        put(ox, oy + k, 0xFF, g, b);
        put(ox + size - 1, oy + k, 0xFF, g, b);
      }
    }
  }
  return util::EncodeRgbaPng(out_w, out_h, rgba);
}

namespace {

RoomBackgroundSet ResolveRoomBackgroundSetWithOverride(
    const GameData& data, int room, uint8_t header_blockset,
    uint8_t secondary_blockset) {
  RoomBackgroundSet set;
  set.room = room;
  set.header_blockset = header_blockset;
  set.main_blockset =
      ResolveRoomMainBlockset(room, header_blockset, 0xFF, data).main_blockset;
  for (int i = 0; i < 8; ++i) {
    set.sheets[i] = data.main_blockset_ids[set.main_blockset][i];
    if (i >= 3 && i <= 6 &&
        secondary_blockset < data.room_blockset_ids.size()) {
      const uint8_t room_sheet =
          data.room_blockset_ids[secondary_blockset][i - 3];
      if (room_sheet != 0) {
        set.sheets[i] = room_sheet;
        set.from_room_blockset[i] = true;
      }
    }
  }
  return set;
}

}  // namespace

RoomBackgroundSet ResolveRoomBackgroundSet(const GameData& data, int room,
                                           uint8_t header_blockset) {
  return ResolveRoomBackgroundSetWithOverride(data, room, header_blockset,
                                              header_blockset);
}

absl::StatusOr<RoomSheetPaletteContext> ResolveRoomSheetPalette(
    Rom& rom, GameData& data, int room, int slot, int row) {
  if (slot < 0 || slot >= 8 || row < 0 || row >= 8) {
    return absl::InvalidArgumentError("Background slot and row must be 0-7");
  }
  ASSIGN_OR_RETURN(Room loaded, LoadRoomWithPalettes(rom, data, room));
  RoomSheetPaletteContext result;
  result.background = ResolveRoomBackgroundSetWithOverride(
      data, room, loaded.blockset(), loaded.EffectiveBlockset());
  result.main = ResolveRoomMainBlockset(room, loaded.blockset(), 0xFF, data);
  if (result.main.source == RoomMainBlocksetSource::kDirectDefault ||
      result.main.source == RoomMainBlocksetSource::kInferredDefault) {
    result.entrance = data.room_default_entrances[room];
  }
  result.slot = slot;
  result.row = row;
  result.palette_offset =
      DungeonBackgroundPaletteOffset(result.main.main_blockset, slot);
  const auto group = BuildDungeonRenderPaletteGroupFromGameData(
      data.palette_groups.dungeon_main.palette_ref(
          loaded.ResolveDungeonPaletteId()),
      &data);
  if (row >= static_cast<int>(group.size()) ||
      group.palette_ref(row).size() < 16) {
    return absl::FailedPreconditionError(
        "Room background palette is incomplete");
  }
  for (int index = 0; index < 8; ++index) {
    const int column = index == 0 ? 0 : index + result.palette_offset;
    result.cgram_indices[index] = row * 16 + column;
    const auto rgb = group.palette_ref(row)[column].rgb();
    result.colors[index] = {static_cast<uint8_t>(rgb.x),
                            static_cast<uint8_t>(rgb.y),
                            static_cast<uint8_t>(rgb.z)};
  }
  return result;
}

std::vector<RoomBackgroundSet> ResolveAllRoomBackgroundSets(
    const Rom& rom, const GameData& data) {
  std::vector<RoomBackgroundSet> sets;
  const auto wall_kit = LoadWallKitMetadata(rom);
  const bool has_wall_kit = wall_kit.ok() && wall_kit->has_value();
  for (const auto& [room, info] : CollectRoomGfx(rom)) {
    uint8_t secondary = info.blockset;
    if (has_wall_kit) {
      const auto profile_id = (*wall_kit)->EffectiveProfileId(rom, room);
      if (profile_id.ok() && *profile_id != 0) {
        const auto bs =
            (*wall_kit)->EffectiveBlocksetOverride(rom, *profile_id);
        if (bs.ok() && bs->has_value()) {
          secondary = **bs;
        }
      }
    }
    sets.push_back(ResolveRoomBackgroundSetWithOverride(
        data, room, info.blockset, secondary));
  }
  return sets;
}

absl::StatusOr<std::vector<uint8_t>> ExportRoomBackgroundPng(
    const Rom& rom, const RoomBackgroundSet& set, const SheetPalette& palette) {
  ASSIGN_OR_RETURN(const auto window, ResolveGfxSheetWindowLayout(rom));
  const size_t max_sheet = ResolveUsableGfxSheetCount(rom);
  constexpr int kHeight = kSheetHeight * 8;
  std::vector<uint8_t> indices(static_cast<size_t>(kSheetWidth) * kHeight, 0);
  for (int slot = 0; slot < 8; ++slot) {
    const uint16_t sheet = set.sheets[slot];
    if (sheet >= max_sheet ||
        GetGfxSheetStorageKind(sheet) == GfxSheetStorageKind::kCompressed2bpp) {
      continue;
    }
    std::vector<uint8_t> data;
    if (window.has_value()) {
      ASSIGN_OR_RETURN(data,
                       ReadGfxSheetDataForWorld(rom, sheet, *window,
                                                GfxSheetWindowWorld::kDungeon));
    } else {
      ASSIGN_OR_RETURN(
          data, ReadGfxSheetData(rom, sheet,
                                 ResolveActiveGfxSheetTables(rom, sheet)));
    }
    const auto pixels = gfx::SnesTo8bppSheet(data, 3);
    for (int y = 0; y < kSheetHeight; ++y) {
      for (int x = 0; x < kSheetWidth; ++x) {
        indices[(slot * kSheetHeight + y) * kSheetWidth + x] =
            pixels[y * kSheetWidth + x] & 0x07;
      }
    }
  }
  std::vector<std::array<uint8_t, 4>> png_palette;
  for (int i = 0; i < 8; ++i) {
    png_palette.push_back({palette[i][0], palette[i][1], palette[i][2],
                           static_cast<uint8_t>(i == 0 ? 0 : 255)});
  }
  return util::EncodeIndexedPng(kSheetWidth, kHeight, indices, png_palette);
}

absl::StatusOr<std::vector<RoomSheetImport>> ImportRoomBackgroundPng(
    const Rom& rom, const RoomBackgroundSet& set, const util::PngImage& png,
    const SheetPalette& palette) {
  if (png.width != kSheetWidth || png.height != kSheetHeight * 8) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "A room background PNG is 128x256 (8 stacked sheets); got %dx%d",
        png.width, png.height));
  }
  ASSIGN_OR_RETURN(const auto window, ResolveGfxSheetWindowLayout(rom));
  const size_t max_sheet = ResolveUsableGfxSheetCount(rom);
  std::vector<RoomSheetImport> imports;
  std::map<uint16_t, std::pair<int, std::vector<uint8_t>>> seen;
  for (int slot = 0; slot < 8; ++slot) {
    const uint16_t sheet = set.sheets[slot];
    // Crop this slot's 128x32 band.
    util::PngImage band;
    band.width = kSheetWidth;
    band.height = kSheetHeight;
    band.indexed = png.indexed;
    band.palette = png.palette;
    const size_t begin = static_cast<size_t>(slot) * kSheetHeight * kSheetWidth;
    const size_t count = static_cast<size_t>(kSheetHeight) * kSheetWidth;
    if (png.indexed) {
      band.indices.assign(png.indices.begin() + begin,
                          png.indices.begin() + begin + count);
    } else {
      band.rgba.assign(png.rgba.begin() + begin * 4,
                       png.rgba.begin() + (begin + count) * 4);
    }

    const bool writable =
        sheet < max_sheet &&
        GetGfxSheetStorageKind(sheet) != GfxSheetStorageKind::kCompressed2bpp;
    std::vector<uint8_t> current(kGfxSheet3bppBytes, 0);
    if (writable) {
      if (window.has_value()) {
        ASSIGN_OR_RETURN(
            current, ReadGfxSheetDataForWorld(rom, sheet, *window,
                                              GfxSheetWindowWorld::kDungeon));
      } else {
        auto data_or = ReadGfxSheetData(
            rom, sheet, ResolveActiveGfxSheetTables(rom, sheet));
        if (data_or.status().code() == absl::StatusCode::kNotFound &&
            sheet >= kGfxSheetCount) {
          // Unclaimed bank-$23 slots start zeroed before importing tiles.
        } else if (!data_or.ok()) {
          return data_or.status();
        } else {
          current = std::move(*data_or);
        }
      }
    }
    auto result = ImportSheetBlocksPng(current, band, 0, palette);
    if (!result.ok()) {
      return absl::Status(result.status().code(),
                          absl::StrFormat("Slot %d (sheet 0x%02X): %s", slot,
                                          sheet, result.status().message()));
    }
    if (!writable) {
      if (!result->changed_blocks.empty()) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Slot %d shows 2bpp sheet 0x%02X, which cannot be edited here",
            slot, sheet));
      }
      continue;
    }
    // Every slot showing the same sheet must end up with the same pixels,
    // including slots left unedited.
    auto first = seen.find(sheet);
    if (first != seen.end()) {
      if (first->second.second != result->snes_3bpp) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Sheet 0x%02X appears in slots %d and %d with different pixels",
            sheet, first->second.first, slot));
      }
    } else {
      seen.emplace(sheet, std::make_pair(slot, result->snes_3bpp));
    }
    if (result->changed_blocks.empty()) {
      continue;
    }
    auto existing = std::find_if(
        imports.begin(), imports.end(),
        [sheet](const RoomSheetImport& other) { return other.sheet == sheet; });
    if (existing != imports.end()) {
      existing->slots.push_back(slot);
      continue;
    }
    imports.push_back({sheet, {slot}, std::move(*result)});
  }
  return imports;
}

absl::StatusOr<SheetCharCopyResult> CopySheetChars(
    const std::vector<uint8_t>& src_3bpp, const std::vector<uint8_t>& dst_3bpp,
    const std::vector<int>& from_chars, const std::vector<int>& to_chars,
    const std::vector<std::pair<int, int>>& index_map) {
  constexpr int kTileCount = 64;
  constexpr size_t kTileBytes = 24;
  if (src_3bpp.size() != kGfxSheet3bppBytes ||
      dst_3bpp.size() != kGfxSheet3bppBytes) {
    return absl::InvalidArgumentError(
        absl::StrFormat("3bpp sheets must be 0x%zX bytes (got src=%zu dst=%zu)",
                        kGfxSheet3bppBytes, src_3bpp.size(), dst_3bpp.size()));
  }
  if (from_chars.empty() || to_chars.empty()) {
    return absl::InvalidArgumentError(
        "Both --from-chars and --to-chars must contain at least one char");
  }
  if (from_chars.size() != to_chars.size() && from_chars.size() != 1) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--from-chars count (%zu) must be 1 or match --to-chars count (%zu)",
        from_chars.size(), to_chars.size()));
  }
  for (int ch : from_chars) {
    if (ch < 0 || ch >= kTileCount) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Source char 0x%02X is out of range (0x00-0x3F)", ch));
    }
  }
  std::set<int> dst_set;
  for (int ch : to_chars) {
    if (ch < 0 || ch >= kTileCount) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Destination char 0x%02X is out of range (0x00-0x3F)", ch));
    }
    if (!dst_set.insert(ch).second) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Duplicate destination char 0x%02X in --to-chars", ch));
    }
  }
  std::array<uint8_t, 8> remap = {0, 1, 2, 3, 4, 5, 6, 7};
  std::array<bool, 8> seen_src{};
  for (const auto& [src_idx, dst_idx] : index_map) {
    if (src_idx < 0 || src_idx > 7 || dst_idx < 0 || dst_idx > 7) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "3bpp index remap %d:%d is out of range (indices must be 0-7)",
          src_idx, dst_idx));
    }
    if (seen_src[static_cast<size_t>(src_idx)]) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Duplicate source index %d in --index-map", src_idx));
    }
    seen_src[static_cast<size_t>(src_idx)] = true;
    remap[static_cast<size_t>(src_idx)] = static_cast<uint8_t>(dst_idx);
  }

  SheetCharCopyResult result;
  result.snes_3bpp = dst_3bpp;
  result.copied_to_chars = to_chars;
  result.copied_from_chars.reserve(to_chars.size());
  for (size_t i = 0; i < to_chars.size(); ++i) {
    const int src_ch = from_chars[from_chars.size() == 1 ? 0 : i];
    const int dst_ch = to_chars[i];
    result.copied_from_chars.push_back(src_ch);
    const uint32_t src_off = static_cast<uint32_t>(src_ch) * kTileBytes;
    const uint32_t dst_off = static_cast<uint32_t>(dst_ch) * kTileBytes;
    if (index_map.empty()) {
      std::copy_n(src_3bpp.begin() + src_off, kTileBytes,
                  result.snes_3bpp.begin() + dst_off);
    } else {
      snes_tile8 tile = gfx::UnpackBppTile(src_3bpp, src_off, 3);
      for (uint8_t& px : tile.data) {
        px = remap[px & 0x07u];
      }
      const std::vector<uint8_t> packed = gfx::PackBppTile(tile, 3);
      if (packed.size() != kTileBytes) {
        return absl::InternalError("Packed 3bpp Tile8 size mismatch");
      }
      std::copy_n(packed.begin(), kTileBytes,
                  result.snes_3bpp.begin() + dst_off);
    }
  }

  for (int tile = 0; tile < kTileCount; ++tile) {
    const size_t begin = static_cast<size_t>(tile) * kTileBytes;
    const bool differs =
        !std::equal(result.snes_3bpp.begin() + begin,
                    result.snes_3bpp.begin() + begin + kTileBytes,
                    dst_3bpp.begin() + begin);
    if (dst_set.count(tile) == 0 && differs) {
      result.untouched_bytes_preserved = false;
    }
    if (differs) {
      result.changed_chars.push_back(tile);
    }
  }
  if (!result.untouched_bytes_preserved) {
    return absl::InternalError(
        "Untouched bytes outside target chars were modified");
  }
  for (int block = 0; block < kGfxSheetBlockCount; ++block) {
    for (int tile : GfxSheetBlockTiles(block)) {
      if (std::binary_search(result.changed_chars.begin(),
                             result.changed_chars.end(), tile)) {
        result.changed_blocks.push_back(block);
        break;
      }
    }
  }
  for (size_t i = 0; i < dst_3bpp.size();) {
    if (result.snes_3bpp[i] == dst_3bpp[i]) {
      ++i;
      continue;
    }
    size_t end = i;
    while (end < dst_3bpp.size() && result.snes_3bpp[end] != dst_3bpp[end]) {
      ++end;
    }
    result.changed_ranges.emplace_back(static_cast<int>(i),
                                       static_cast<int>(end));
    i = end;
  }
  return result;
}

}  // namespace yaze::zelda3
