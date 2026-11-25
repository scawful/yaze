#include "app/editor/graphics/sheet_image_import.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <set>
#include <vector>

#ifdef YAZE_WITH_LIBPNG
#include <png.h>
#endif

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/graphics/palette_controls_panel_internal.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_tile.h"

namespace yaze::editor {

namespace {

constexpr int kSwatchSize = 8;
// Strips repeat the palette across the width, so the shortest period that
// fits is the palette size: 4 (2bpp), 8 (3bpp) or 16 (4bpp) colors.
constexpr std::array<int, 3> kStripPaletteSizes = {4, 8, 16};
constexpr int kListedOffenders = 5;

using Rgba = std::array<uint8_t, 4>;

Rgba PixelAt(const util::PngImage& png, int x, int y) {
  const size_t at = (static_cast<size_t>(y) * png.width + x) * 4;
  return {png.rgba[at], png.rgba[at + 1], png.rgba[at + 2], png.rgba[at + 3]};
}

// Value of an 8x8 swatch when every pixel in it is the same, else nullopt.
template <typename T, typename Get>
std::optional<T> UniformSwatch(int swatch, int strip_top, Get get) {
  const int x0 = swatch * kSwatchSize;
  const T first = get(x0, strip_top);
  for (int y = strip_top; y < strip_top + kSwatchSize; ++y) {
    for (int x = x0; x < x0 + kSwatchSize; ++x) {
      if (get(x, y) != first) {
        return std::nullopt;
      }
    }
  }
  return first;
}

// The palette size whose repeats explain every swatch, or 0. `same(a, b)`
// compares swatch a with swatch b.
template <typename Same>
int StripPeriod(int swatches, Same same) {
  for (int size : kStripPaletteSizes) {
    if (swatches < size || swatches % size != 0) {
      continue;
    }
    bool repeats = true;
    for (int k = size; repeats && k < swatches; ++k) {
      repeats = same(k, k % size);
    }
    if (repeats) {
      return size;
    }
  }
  return 0;
}

bool CanHoldStrip(int width, int height) {
  return width % kSwatchSize == 0 && height % kSwatchSize == 0 &&
         height >= 2 * kSwatchSize;
}

int MaxIndex(const std::vector<uint8_t>& indices) {
  return indices.empty() ? 0
                         : *std::max_element(indices.begin(), indices.end());
}

absl::StatusOr<ImportedSheetImage> ImportIndexed(const util::PngImage& png) {
  ImportedSheetImage image;
  image.source = ImportedImageSource::kIndexedPng;
  image.width = png.width;
  image.height = png.height;
  image.palette = png.palette;
  image.indices = png.indices;

  // A strip drawn with the file's own indices (swatch k = index k) is
  // dropped the same way as an RGB strip.
  if (CanHoldStrip(png.width, png.height)) {
    const int strip_top = png.height - kSwatchSize;
    const int swatches = png.width / kSwatchSize;
    auto index_at = [&](int x, int y) {
      return png.indices[static_cast<size_t>(y) * png.width + x];
    };
    std::vector<int> swatch_index(swatches, -1);
    bool uniform = true;
    for (int s = 0; uniform && s < swatches; ++s) {
      const auto value = UniformSwatch<uint8_t>(s, strip_top, index_at);
      uniform = value.has_value();
      if (uniform) {
        swatch_index[s] = *value;
      }
    }
    const int size =
        uniform ? StripPeriod(swatches,
                              [&](int a, int b) {
                                return swatch_index[a] == swatch_index[b];
                              })
                : 0;
    bool in_order = size > 0;
    for (int k = 0; in_order && k < size; ++k) {
      in_order = swatch_index[k] == k;
    }
    if (in_order) {
      image.height = strip_top;
      image.indices.resize(static_cast<size_t>(strip_top) * png.width);
      image.strip_removed = true;
    }
  }
  image.max_index = MaxIndex(image.indices);
  return image;
}

absl::StatusOr<ImportedSheetImage> ImportPaletteStrip(
    const util::PngImage& png) {
  const auto no_strip = [&](std::string_view why) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "This %dx%d image is RGB and has no usable palette strip (%s). Use "
        "an indexed PNG, or add an 8-pixel-tall strip under the art: 8x8 "
        "swatches, swatch k holding color k, left to right.",
        png.width, png.height, std::string(why)));
  };
  if (!CanHoldStrip(png.width, png.height)) {
    return no_strip("width and height must be multiples of 8, height 16+");
  }
  const int strip_top = png.height - kSwatchSize;
  const int swatches = png.width / kSwatchSize;
  auto pixel_at = [&](int x, int y) {
    return PixelAt(png, x, y);
  };

  std::vector<Rgba> swatch_color(swatches);
  for (int s = 0; s < swatches; ++s) {
    const auto value = UniformSwatch<Rgba>(s, strip_top, pixel_at);
    if (!value) {
      return no_strip(absl::StrFormat(
          "the 8x8 swatch at x=%d of the bottom 8 rows is not one color",
          s * kSwatchSize));
    }
    swatch_color[s] = *value;
  }
  const int size = StripPeriod(swatches, [&](int a, int b) {
    return swatch_color[a] == swatch_color[b];
  });
  if (size == 0) {
    return no_strip(absl::StrFormat(
        "%d swatches do not repeat a 4-, 8- or 16-color palette", swatches));
  }

  ImportedSheetImage image;
  image.source = ImportedImageSource::kPaletteStrip;
  image.width = png.width;
  image.height = strip_top;
  image.strip_removed = true;
  image.palette.assign(swatch_color.begin(), swatch_color.begin() + size);
  for (int k = 0; k < size; ++k) {
    const uint8_t alpha = image.palette[k][3];
    // Only index 0 may be a transparent swatch; it stands for transparency.
    if (alpha != 255 && !(k == 0 && alpha == 0)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Palette strip color %d has alpha %d; strip colors must be opaque "
          "(color 0 may be fully transparent)",
          k, alpha));
    }
    for (int j = 0; j < k; ++j) {
      if (image.palette[j][3] == 255 && alpha == 255 &&
          std::equal(image.palette[j].begin(), image.palette[j].begin() + 3,
                     image.palette[k].begin())) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Palette strip colors %d and %d are both #%02X%02X%02X, so "
            "pixels of that color cannot be mapped to one index",
            j, k, image.palette[k][0], image.palette[k][1],
            image.palette[k][2]));
      }
    }
  }

  image.indices.resize(static_cast<size_t>(image.width) * image.height);
  std::vector<std::string> offenders;
  size_t offender_count = 0;
  for (int y = 0; y < image.height; ++y) {
    for (int x = 0; x < image.width; ++x) {
      const Rgba pixel = PixelAt(png, x, y);
      int index = -1;
      if (pixel[3] == 0) {
        index = 0;
      } else if (pixel[3] == 255) {
        for (int k = 0; k < size; ++k) {
          if (image.palette[k][3] == 255 &&
              std::equal(pixel.begin(), pixel.begin() + 3,
                         image.palette[k].begin())) {
            index = k;
            break;
          }
        }
      }
      if (index < 0) {
        if (offenders.size() < kListedOffenders) {
          offenders.push_back(absl::StrFormat("(%d, %d) #%02X%02X%02X a=%d", x,
                                              y, pixel[0], pixel[1], pixel[2],
                                              pixel[3]));
        }
        ++offender_count;
        continue;
      }
      image.indices[static_cast<size_t>(y) * image.width + x] =
          static_cast<uint8_t>(index);
    }
  }
  if (offender_count > 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%zu pixel(s) are not a palette strip color (exact match required; "
        "partly transparent pixels are not allowed): %s%s",
        offender_count, absl::StrJoin(offenders, ", "),
        offender_count > offenders.size() ? ", ..." : ""));
  }
  image.max_index = MaxIndex(image.indices);
  return image;
}

absl::Status ValidateSource(const util::PngImage& png) {
  if (png.width <= 0 || png.height <= 0 ||
      png.width > std::numeric_limits<int>::max() - 7 ||
      png.height > std::numeric_limits<int>::max() - 7) {
    return absl::InvalidArgumentError("Invalid image dimensions");
  }
  const size_t pixels = static_cast<size_t>(png.width) * png.height;
  if (pixels > 64ull * 1024 * 1024) {
    return absl::InvalidArgumentError("Image is too large");
  }
  if (png.indexed) {
    if (png.indices.size() != pixels || png.palette.empty() ||
        png.palette.size() > 256 ||
        static_cast<size_t>(MaxIndex(png.indices)) >= png.palette.size()) {
      return absl::InvalidArgumentError(
          "Indexed pixels do not fit the image or palette");
    }
  } else if (png.rgba.size() != pixels * 4) {
    return absl::InvalidArgumentError("RGBA image data is truncated");
  }
  return absl::OkStatus();
}

uint16_t SnesWord(const Rgba& pixel) {
  return gfx::ConvertRgbToSnes(snes_color{pixel[0], pixel[1], pixel[2]});
}

Rgba OpaqueSnesColor(uint16_t word) {
  const auto c = gfx::ConvertSnesToRgb(word);
  return {static_cast<uint8_t>(c.red), static_cast<uint8_t>(c.green),
          static_cast<uint8_t>(c.blue), 255};
}

int Channel(uint16_t word, int channel) {
  return (word >> (channel * 5)) & 31;
}

int Distance(uint16_t a, uint16_t b) {
  const int r = Channel(a, 0) - Channel(b, 0);
  const int g = Channel(a, 1) - Channel(b, 1);
  const int bl = Channel(a, 2) - Channel(b, 2);
  return 2 * r * r + 4 * g * g + bl * bl;
}

struct ColorBin {
  uint16_t word;
  uint32_t count;
  int nearest_distance = std::numeric_limits<int>::max();
};

int NearestColor(uint16_t word, const std::vector<uint16_t>& centers) {
  int nearest = 0;
  for (int i = 1; i < static_cast<int>(centers.size()); ++i) {
    if (Distance(word, centers[i]) < Distance(word, centers[nearest])) {
      nearest = i;
    }
  }
  return nearest;
}

// Seed by frequency-weighted distance, then refine each cluster's RGB555
// centroid. Iteration and tie order are fixed for reproducible bitplanes.
std::vector<uint16_t> ReducePalette(std::vector<ColorBin>& bins, int capacity) {
  std::vector<uint16_t> centers;
  if (bins.size() <= static_cast<size_t>(capacity)) {
    for (const auto& bin : bins) {
      centers.push_back(bin.word);
    }
    return centers;
  }
  for (int i = 0; i < capacity; ++i) {
    uint64_t best_score = 0;
    uint16_t pick = 0;
    for (auto& bin : bins) {
      if (!centers.empty()) {
        bin.nearest_distance =
            std::min(bin.nearest_distance, Distance(bin.word, centers.back()));
      }
      const uint64_t score = static_cast<uint64_t>(bin.count) *
                             (centers.empty() ? 1 : bin.nearest_distance);
      if (score > best_score) {
        best_score = score;
        pick = bin.word;
      }
    }
    centers.push_back(pick);
  }
  for (int pass = 0; pass < 4; ++pass) {
    std::vector<std::array<uint64_t, 4>> sums(centers.size());
    for (const auto& bin : bins) {
      auto& sum = sums[NearestColor(bin.word, centers)];
      for (int c = 0; c < 3; ++c) {
        sum[c] += static_cast<uint64_t>(Channel(bin.word, c)) * bin.count;
      }
      sum[3] += bin.count;
    }
    bool changed = false;
    for (size_t i = 0; i < centers.size(); ++i) {
      const auto& sum = sums[i];
      if (sum[3] == 0)
        continue;
      uint16_t word = 0;
      for (int c = 0; c < 3; ++c) {
        word |= static_cast<uint16_t>((sum[c] + sum[3] / 2) / sum[3])
                << (c * 5);
      }
      changed |= centers[i] != word;
      centers[i] = word;
    }
    if (!changed)
      break;
  }
  return centers;
}

int Channel8(uint16_t word, int channel) {
  const int v = Channel(word, channel);
  return (v << 3) | (v >> 2);
}

int WeightedRgbDistance(int dr, int dg, int db) {
  return 2 * dr * dr + 4 * dg * dg + db * db;
}

bool IsTransparentPixel(const Rgba& pixel,
                        const SheetImageReduceOptions& options) {
  if (pixel[3] < options.alpha_threshold) {
    return true;
  }
  if (options.transparent_color_key.has_value()) {
    const auto& key = *options.transparent_color_key;
    const int tol = std::clamp(options.color_key_tolerance, 0, 64);
    return std::abs(static_cast<int>(pixel[0]) - key[0]) <= tol &&
           std::abs(static_cast<int>(pixel[1]) - key[1]) <= tol &&
           std::abs(static_cast<int>(pixel[2]) - key[2]) <= tol;
  }
  return false;
}

int NearestCandidateSlotRgb(int r8, int g8, int b8,
                            const std::vector<int>& candidate_slots,
                            const std::vector<std::array<int, 3>>& slots) {
  int best = candidate_slots[0];
  int best_dist = WeightedRgbDistance(r8 - slots[best][0], g8 - slots[best][1],
                                      b8 - slots[best][2]);
  for (size_t k = 1; k < candidate_slots.size(); ++k) {
    const int i = candidate_slots[k];
    const int d = WeightedRgbDistance(r8 - slots[i][0], g8 - slots[i][1],
                                      b8 - slots[i][2]);
    if (d < best_dist) {
      best_dist = d;
      best = i;
    }
  }
  return best;
}

void PopulateImageMetrics(ImportedSheetImage& image, int source_width,
                          int art_height,
                          const std::vector<uint16_t>& slot_words,
                          const util::PngImage& png,
                          const SheetImageReduceOptions& options) {
  auto read = [&](int x, int y) -> Rgba {
    if (png.indexed) {
      return png.palette[png.indices[static_cast<size_t>(y) * png.width + x]];
    }
    return PixelAt(png, x, y);
  };
  size_t mapped_opaque = 0;
  size_t clipped = 0;
  size_t transparent = 0;
  std::set<uint8_t> used_indices;
  for (int y = 0; y < art_height; ++y) {
    for (int x = 0; x < source_width; ++x) {
      const uint8_t idx =
          image.indices[static_cast<size_t>(y) * image.width + x];
      used_indices.insert(idx);
      const Rgba pixel = read(x, y);
      if (IsTransparentPixel(pixel, options) || idx == 0) {
        ++transparent;
      } else {
        ++mapped_opaque;
        if (idx < slot_words.size() &&
            SnesWord(pixel) != (slot_words[idx] & 0x7FFF)) {
          ++clipped;
        }
      }
    }
  }
  image.mapped_opaque_pixels = mapped_opaque;
  image.clipped_color_pixels = clipped;
  image.transparent_pixels = transparent;
  image.unique_target_indices_used = used_indices.size();
}

absl::StatusOr<ImportedSheetImage> QuantizeWithPalette(
    const util::PngImage& png, int art_height, int bpp,
    const std::vector<uint16_t>& palette_words,
    const SheetImageReduceOptions& options, bool strip_removed) {
  const size_t max_slots = size_t{1} << bpp;
  const size_t active_slots = std::min(palette_words.size(), max_slots);
  if (active_slots < 2) {
    return absl::InvalidArgumentError(
        "Target palette requires transparent index 0 and at least one opaque "
        "color");
  }

  ImportedSheetImage image;
  image.source = ImportedImageSource::kReduced;
  image.strip_removed = strip_removed;
  image.width = (png.width + 7) / 8 * 8;
  image.height = (art_height + 7) / 8 * 8;
  image.indices.assign(static_cast<size_t>(image.width) * image.height, 0);
  image.palette.push_back({0, 0, 0, 0});

  std::vector<uint16_t> active_words(active_slots, 0);
  std::vector<std::array<int, 3>> slot_rgb(active_slots);
  std::vector<int> candidate_slots;
  std::vector<uint16_t> candidate_words;
  candidate_slots.reserve(active_slots - 1);
  candidate_words.reserve(active_slots - 1);
  for (size_t i = 1; i < active_slots; ++i) {
    const uint16_t word = static_cast<uint16_t>(palette_words[i] & 0x7FFF);
    active_words[i] = word;
    const auto rgba = OpaqueSnesColor(word);
    image.palette.push_back(rgba);
    slot_rgb[i] = {Channel8(word, 0), Channel8(word, 1), Channel8(word, 2)};
    if ((options.excluded_slot_mask & (1u << i)) == 0) {
      candidate_slots.push_back(static_cast<int>(i));
      candidate_words.push_back(word);
    }
  }
  if (candidate_slots.empty()) {
    return absl::InvalidArgumentError(
        "At least one opaque target palette slot must remain unlocked");
  }
  // Include unused inks so a source swatch can be reassigned to any slot.
  image.palette.resize(max_slots, Rgba{0, 0, 0, 255});

  auto read = [&](int x, int y) -> Rgba {
    if (png.indexed) {
      return png.palette[png.indices[static_cast<size_t>(y) * png.width + x]];
    }
    return PixelAt(png, x, y);
  };

  const float dither_strength = std::clamp(options.dither_strength, 0.0f, 1.0f);
  if (options.dither == SheetImageDither::kNone || dither_strength <= 1e-4f) {
    for (int y = 0; y < art_height; ++y) {
      for (int x = 0; x < png.width; ++x) {
        const Rgba pixel = read(x, y);
        if (IsTransparentPixel(pixel, options)) {
          continue;
        }
        const uint8_t idx = static_cast<uint8_t>(
            candidate_slots[NearestColor(SnesWord(pixel), candidate_words)]);
        image.indices[static_cast<size_t>(y) * image.width + x] = idx;
      }
    }
  } else if (options.dither == SheetImageDither::kBayer4x4) {
    static constexpr int kBayer4[4][4] = {
        {0, 8, 2, 10},
        {12, 4, 14, 6},
        {3, 11, 1, 9},
        {15, 7, 13, 5},
    };
    const float bias_scale = 40.0f * dither_strength;
    for (int y = 0; y < art_height; ++y) {
      for (int x = 0; x < png.width; ++x) {
        const Rgba pixel = read(x, y);
        if (IsTransparentPixel(pixel, options)) {
          continue;
        }
        const float bias =
            ((static_cast<float>(kBayer4[y & 3][x & 3]) + 0.5f) / 16.0f -
             0.5f) *
            bias_scale;
        const int r8 =
            std::clamp(static_cast<int>(std::lround(pixel[0] + bias)), 0, 255);
        const int g8 =
            std::clamp(static_cast<int>(std::lround(pixel[1] + bias)), 0, 255);
        const int b8 =
            std::clamp(static_cast<int>(std::lround(pixel[2] + bias)), 0, 255);
        const int idx =
            NearestCandidateSlotRgb(r8, g8, b8, candidate_slots, slot_rgb);
        image.indices[static_cast<size_t>(y) * image.width + x] =
            static_cast<uint8_t>(idx);
      }
    }
  } else {
    // Floyd-Steinberg error diffusion restricted to opaque pixels so transparent
    // background areas never absorb or leak quantization error.
    const size_t src_count = static_cast<size_t>(png.width) * art_height;
    std::vector<float> work_r(src_count, 0.0f);
    std::vector<float> work_g(src_count, 0.0f);
    std::vector<float> work_b(src_count, 0.0f);
    std::vector<uint8_t> opaque_mask(src_count, 0);
    for (int y = 0; y < art_height; ++y) {
      for (int x = 0; x < png.width; ++x) {
        const size_t pos = static_cast<size_t>(y) * png.width + x;
        const Rgba pixel = read(x, y);
        if (!IsTransparentPixel(pixel, options)) {
          opaque_mask[pos] = 1;
          work_r[pos] = static_cast<float>(pixel[0]);
          work_g[pos] = static_cast<float>(pixel[1]);
          work_b[pos] = static_cast<float>(pixel[2]);
        }
      }
    }
    auto distribute = [&](int nx, int ny, float er, float eg, float eb,
                          float weight) {
      if (nx < 0 || nx >= png.width || ny < 0 || ny >= art_height) {
        return;
      }
      const size_t npos = static_cast<size_t>(ny) * png.width + nx;
      if (!opaque_mask[npos]) {
        return;
      }
      work_r[npos] = std::clamp(work_r[npos] + er * weight, 0.0f, 255.0f);
      work_g[npos] = std::clamp(work_g[npos] + eg * weight, 0.0f, 255.0f);
      work_b[npos] = std::clamp(work_b[npos] + eb * weight, 0.0f, 255.0f);
    };
    for (int y = 0; y < art_height; ++y) {
      for (int x = 0; x < png.width; ++x) {
        const size_t pos = static_cast<size_t>(y) * png.width + x;
        if (!opaque_mask[pos]) {
          continue;
        }
        const int r8 =
            std::clamp(static_cast<int>(std::lround(work_r[pos])), 0, 255);
        const int g8 =
            std::clamp(static_cast<int>(std::lround(work_g[pos])), 0, 255);
        const int b8 =
            std::clamp(static_cast<int>(std::lround(work_b[pos])), 0, 255);
        const int idx =
            NearestCandidateSlotRgb(r8, g8, b8, candidate_slots, slot_rgb);
        image.indices[static_cast<size_t>(y) * image.width + x] =
            static_cast<uint8_t>(idx);
        const float er = std::clamp(static_cast<float>(r8 - slot_rgb[idx][0]),
                                    -64.0f, 64.0f) *
                         dither_strength;
        const float eg = std::clamp(static_cast<float>(g8 - slot_rgb[idx][1]),
                                    -64.0f, 64.0f) *
                         dither_strength;
        const float eb = std::clamp(static_cast<float>(b8 - slot_rgb[idx][2]),
                                    -64.0f, 64.0f) *
                         dither_strength;
        distribute(x + 1, y, er, eg, eb, 7.0f / 16.0f);
        distribute(x - 1, y + 1, er, eg, eb, 3.0f / 16.0f);
        distribute(x, y + 1, er, eg, eb, 5.0f / 16.0f);
        distribute(x + 1, y + 1, er, eg, eb, 1.0f / 16.0f);
      }
    }
  }

  image.max_index = MaxIndex(image.indices);
  PopulateImageMetrics(image, png.width, art_height, active_words, png,
                       options);
  return image;
}

absl::StatusOr<ImportedSheetImage> ReduceImage(
    const util::PngImage& png, int art_height, int bpp,
    const SheetImageReduceOptions& options, bool strip_removed) {
  auto read = [&](int x, int y) -> Rgba {
    if (png.indexed) {
      return png.palette[png.indices[static_cast<size_t>(y) * png.width + x]];
    }
    return PixelAt(png, x, y);
  };

  std::vector<uint32_t> histogram(1 << 15);
  for (int y = 0; y < art_height; ++y) {
    for (int x = 0; x < png.width; ++x) {
      const auto pixel = read(x, y);
      if (!IsTransparentPixel(pixel, options))
        ++histogram[SnesWord(pixel)];
    }
  }
  std::vector<ColorBin> bins;
  for (size_t i = 0; i < histogram.size(); ++i) {
    if (histogram[i])
      bins.push_back({static_cast<uint16_t>(i), histogram[i]});
  }
  auto centers = ReducePalette(bins, (1 << bpp) - 1);
  std::sort(centers.begin(), centers.end());
  centers.erase(std::unique(centers.begin(), centers.end()), centers.end());
  std::vector<uint16_t> palette_words;
  palette_words.reserve(1 + centers.size());
  palette_words.push_back(0);
  palette_words.insert(palette_words.end(), centers.begin(), centers.end());
  if (palette_words.size() < 2) {
    // Fully transparent input: still return a valid transparent reduced image.
    ImportedSheetImage empty;
    empty.source = ImportedImageSource::kReduced;
    empty.strip_removed = strip_removed;
    empty.width = (png.width + 7) / 8 * 8;
    empty.height = (art_height + 7) / 8 * 8;
    empty.indices.assign(static_cast<size_t>(empty.width) * empty.height, 0);
    empty.palette.assign(size_t{1} << bpp, Rgba{0, 0, 0, 255});
    empty.palette[0] = {0, 0, 0, 0};
    empty.transparent_pixels = static_cast<size_t>(png.width) * art_height;
    empty.unique_target_indices_used = 1;
    return empty;
  }
  return QuantizeWithPalette(png, art_height, bpp, palette_words, options,
                             strip_removed);
}

}  // namespace

absl::StatusOr<ImportedSheetImage> ImportSheetImage(const util::PngImage& png) {
  const auto valid = ValidateSource(png);
  if (!valid.ok())
    return valid;
  return png.indexed ? ImportIndexed(png) : ImportPaletteStrip(png);
}

absl::StatusOr<ImportedSheetImage> PrepareImportedSheetImage(
    const util::PngImage& png, SheetImageColorMode mode, int bpp) {
  return PrepareImportedSheetImage(png, mode, bpp, SheetImageReduceOptions{});
}

absl::StatusOr<ImportedSheetImage> PrepareImportedSheetImage(
    const util::PngImage& png, SheetImageColorMode mode, int bpp,
    const SheetImageReduceOptions& options) {
  if (bpp < 2 || bpp > 4) {
    return absl::InvalidArgumentError("Choose 2, 3 or 4 bits per pixel");
  }
  const auto valid = ValidateSource(png);
  if (!valid.ok())
    return valid;
  auto exact = png.indexed ? ImportIndexed(png) : ImportPaletteStrip(png);
  const bool strip_removed = exact.ok() && exact->strip_removed;
  const int art_height = strip_removed ? png.height - kSwatchSize : png.height;

  if (mode == SheetImageColorMode::kExact ||
      (mode == SheetImageColorMode::kAutomatic && exact.ok())) {
    if (!exact.ok()) {
      return exact.status();
    }
    auto image = std::move(*exact);
    auto read = [&](int x, int y) -> Rgba {
      if (png.indexed) {
        return png.palette[png.indices[static_cast<size_t>(y) * png.width + x]];
      }
      return PixelAt(png, x, y);
    };
    if (options.transparent_color_key.has_value()) {
      for (int y = 0; y < art_height; ++y) {
        for (int x = 0; x < png.width; ++x) {
          if (IsTransparentPixel(read(x, y), options)) {
            image.indices[static_cast<size_t>(y) * image.width + x] = 0;
          }
        }
      }
      image.max_index = MaxIndex(image.indices);
    }
    std::vector<uint16_t> words;
    words.reserve(image.palette.size());
    for (const auto& c : image.palette) {
      words.push_back(SnesWord(c));
    }
    PopulateImageMetrics(image, png.width, art_height, words, png, options);
    return image;
  }

  if (mode == SheetImageColorMode::kTargetPalette) {
    return QuantizeWithPalette(png, art_height, bpp,
                               options.target_palette_bgr555, options,
                               strip_removed);
  }

  return ReduceImage(png, art_height, bpp, options, strip_removed);
}

absl::StatusOr<SheetPartialWriteResult> ApplyImportedSheetRegion(
    absl::Span<const uint8_t> base_sheet_pixels,
    const ImportedSheetImage& image, const SheetPartialWriteOptions& options) {
  constexpr int kSheetWidth = 128;
  constexpr int kSheetHeight = 32;
  if (base_sheet_pixels.size() !=
      static_cast<size_t>(kSheetWidth * kSheetHeight)) {
    return absl::InvalidArgumentError(
        "Destination sheet must be 128x32 pixels");
  }
  if (options.max_bpp < 2 || options.max_bpp > 4) {
    return absl::InvalidArgumentError(
        "Destination bit depth must be 2, 3, or 4 bpp");
  }
  if (options.max_tile_count < 1 || options.max_tile_count > 64) {
    return absl::InvalidArgumentError(
        "Destination tile capacity must be 1..64");
  }
  if (image.width <= 0 || image.height <= 0 ||
      image.indices.size() != static_cast<size_t>(image.width) * image.height) {
    return absl::InvalidArgumentError("Invalid imported image buffer");
  }
  if (options.src_x < 0 || options.src_y < 0 || options.dst_x < 0 ||
      options.dst_y < 0 || options.width < 0 || options.height < 0) {
    return absl::InvalidArgumentError(
        "Region offsets and size must be non-negative");
  }
  const int w = options.width > 0 ? options.width
                                  : std::min(image.width - options.src_x,
                                             kSheetWidth - options.dst_x);
  const int h = options.height > 0 ? options.height
                                   : std::min(image.height - options.src_y,
                                              kSheetHeight - options.dst_y);
  if (w <= 0 || h <= 0 || options.src_x + w > image.width ||
      options.src_y + h > image.height || options.dst_x + w > kSheetWidth ||
      options.dst_y + h > kSheetHeight) {
    return absl::OutOfRangeError(
        "Selected region extends outside the source image or 128x32 sheet");
  }

  SheetPartialWriteResult result;
  result.pixels.assign(base_sheet_pixels.begin(), base_sheet_pixels.end());
  std::array<bool, 64> tile_changed{};
  const int max_color = (1 << options.max_bpp) - 1;
  for (int dy = 0; dy < h; ++dy) {
    for (int dx = 0; dx < w; ++dx) {
      const uint8_t idx =
          image.indices[static_cast<size_t>(options.src_y + dy) * image.width +
                        (options.src_x + dx)];
      if (options.skip_transparent && idx == 0) {
        continue;
      }
      if (idx > max_color) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Color index %d exceeds %dbpp destination limit (0-%d)", idx,
            options.max_bpp, max_color));
      }
      if (((options.allowed_index_mask >> idx) & 1u) == 0) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Color index %d is locked/disallowed by the destination sheet",
            idx));
      }
      const int tx = (options.dst_x + dx) / 8;
      const int ty = (options.dst_y + dy) / 8;
      const int tile_id = ty * 16 + tx;
      if (tile_id >= options.max_tile_count) {
        return absl::OutOfRangeError(absl::StrFormat(
            "Destination pixel (%d, %d) exceeds asset capacity (%d tiles)",
            options.dst_x + dx, options.dst_y + dy, options.max_tile_count));
      }
      const size_t dst_idx =
          static_cast<size_t>(options.dst_y + dy) * kSheetWidth +
          (options.dst_x + dx);
      ++result.written_pixels;
      if (result.pixels[dst_idx] != idx) {
        result.pixels[dst_idx] = idx;
        ++result.changed_pixels;
        tile_changed[tile_id] = true;
      }
    }
  }
  for (int t = 0; t < 64; ++t) {
    if (tile_changed[t]) {
      result.changed_tiles.push_back(t);
    }
  }
  return result;
}

absl::Status SetImportedSheetColor(ImportedSheetImage& image, int index,
                                   const std::array<uint8_t, 3>& rgb) {
  if (index <= 0 || static_cast<size_t>(index) >= image.palette.size()) {
    return absl::InvalidArgumentError(
        "Choose an existing opaque palette index");
  }
  auto& color = image.palette[index];
  const uint8_t alpha = color[3];
  color = OpaqueSnesColor(SnesWord({rgb[0], rgb[1], rgb[2], 255}));
  color[3] = alpha;
  return absl::OkStatus();
}

absl::Status RemapImportedSheetColor(ImportedSheetImage& image,
                                     const util::PngImage& source, int x, int y,
                                     int result_index) {
  const auto valid = ValidateSource(source);
  if (!valid.ok())
    return valid;
  const int art_height =
      source.height - (image.strip_removed ? kSwatchSize : 0);
  if (x < 0 || x >= source.width || y < 0 || y >= art_height ||
      image.width < source.width || image.height < art_height ||
      image.indices.size() != static_cast<size_t>(image.width) * image.height ||
      result_index < 0 ||
      static_cast<size_t>(result_index) >= image.palette.size()) {
    return absl::InvalidArgumentError(
        "Choose a source pixel and an existing result index");
  }
  const size_t pick = static_cast<size_t>(y) * source.width + x;
  const auto sample = source.indexed ? source.palette[source.indices[pick]]
                                     : PixelAt(source, x, y);
  if (sample[3] < 128) {
    return absl::InvalidArgumentError("Choose an opaque source pixel to remap");
  }
  for (int sy = 0; sy < art_height; ++sy) {
    for (int sx = 0; sx < source.width; ++sx) {
      const size_t at = static_cast<size_t>(sy) * source.width + sx;
      bool match;
      if (source.indexed) {
        match = source.indices[at] == source.indices[pick];
      } else {
        const auto color = PixelAt(source, sx, sy);
        match = color[3] >= 128 &&
                std::equal(color.begin(), color.begin() + 3, sample.begin());
      }
      if (match) {
        image.indices[static_cast<size_t>(sy) * image.width + sx] =
            result_index;
      }
    }
  }
  image.max_index = MaxIndex(image.indices);
  return absl::OkStatus();
}

absl::StatusOr<std::vector<uint8_t>> EncodeImportedSheetPalette(
    const ImportedSheetImage& image, int bpp) {
  if (bpp < 2 || bpp > 4 || image.palette.empty() ||
      image.max_index >= (1 << bpp) ||
      image.max_index >= static_cast<int>(image.palette.size())) {
    return absl::InvalidArgumentError(
        "The image palette does not fit the selected depth");
  }
  std::vector<uint8_t> out((1 << bpp) * 2, 0);
  for (size_t i = 0; i < std::min(image.palette.size(), out.size() / 2); ++i) {
    const auto word = SnesWord(image.palette[i]);
    out[i * 2] = word & 0xff;
    out[i * 2 + 1] = word >> 8;
  }
  return out;
}

absl::StatusOr<util::PngImage> DecodeSheetImagePng(
    const std::vector<uint8_t>& png_bytes) {
  auto decoded = util::DecodePng(png_bytes);
#if defined(YAZE_WITH_LIBPNG) && defined(PNG_SIMPLIFIED_READ_SUPPORTED)
  if (decoded.status().code() != absl::StatusCode::kUnimplemented)
    return decoded;

  // Only use the wider codec for formats the exact codec does not support.
  // A corrupt PNG must still surface its original decode error.
  int width, height;
  if (!util::ReadPngHeaderSize(png_bytes, width, height) || width <= 0 ||
      height <= 0 ||
      static_cast<uint64_t>(width) * height > 64ull * 1024 * 1024) {
    return absl::InvalidArgumentError("Invalid PNG dimensions");
  }
  png_image reader{};
  reader.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_memory(&reader, png_bytes.data(),
                                        png_bytes.size())) {
    const auto status = absl::InvalidArgumentError(reader.message);
    png_image_free(&reader);
    return status;
  }
  util::PngImage out;
  out.width = width;
  out.height = height;
  out.indexed = (reader.format & PNG_FORMAT_FLAG_COLORMAP) != 0;
  reader.format = out.indexed ? PNG_FORMAT_RGBA_COLORMAP : PNG_FORMAT_RGBA;
  if (out.indexed)
    out.palette.resize(reader.colormap_entries);
  auto& pixels = out.indexed ? out.indices : out.rgba;
  pixels.resize(PNG_IMAGE_SIZE(reader));
  const bool ok =
      png_image_finish_read(&reader, nullptr, pixels.data(), 0,
                            out.indexed ? out.palette.data() : nullptr);
  const auto status =
      ok ? absl::OkStatus() : absl::InvalidArgumentError(reader.message);
  if (ok && out.indexed)
    out.palette.resize(reader.colormap_entries);
  png_image_free(&reader);
  if (!status.ok())
    return status;
  return out;
#else
  return decoded;
#endif
}

absl::StatusOr<ImportedSheetImage> ImportSheetImagePng(
    const std::vector<uint8_t>& png_bytes) {
  auto png = DecodeSheetImagePng(png_bytes);
  if (!png.ok()) {
    return png.status();
  }
  return ImportSheetImage(*png);
}

absl::StatusOr<std::vector<uint8_t>> EncodeImportedSheetTiles(
    const ImportedSheetImage& image, int bpp) {
  if (bpp != 2 && bpp != 3 && bpp != 4) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Unsupported tile depth %dbpp", bpp));
  }
  if (image.width % 8 != 0 || image.height % 8 != 0 || image.width <= 0 ||
      image.height <= 0) {
    return absl::InvalidArgumentError(
        absl::StrFormat("A %dx%d image does not split into 8x8 tiles",
                        image.width, image.height));
  }
  if (image.indices.size() != static_cast<size_t>(image.width) * image.height) {
    return absl::InvalidArgumentError(
        "Pixel count does not match the tile rectangle");
  }
  const int limit = 1 << bpp;
  const auto high =
      std::find_if(image.indices.begin(), image.indices.end(),
                   [limit](uint8_t index) { return index >= limit; });
  if (high != image.indices.end()) {
    const size_t at = static_cast<size_t>(high - image.indices.begin());
    return absl::InvalidArgumentError(absl::StrFormat(
        "Index %d at (%zu, %zu) does not fit %dbpp (indices 0-%d)", *high,
        at % image.width, at / image.width, bpp, limit - 1));
  }

  const int tiles_wide = image.width / 8;
  const int tiles_high = image.height / 8;
  std::vector<uint8_t> out;
  out.reserve(static_cast<size_t>(tiles_wide) * tiles_high * bpp * 8);
  for (int ty = 0; ty < tiles_high; ++ty) {
    for (int tx = 0; tx < tiles_wide; ++tx) {
      snes_tile8 tile{};
      for (int row = 0; row < 8; ++row) {
        for (int col = 0; col < 8; ++col) {
          tile.data[row * 8 + col] =
              image.indices[static_cast<size_t>(ty * 8 + row) * image.width +
                            tx * 8 + col];
        }
      }
      const auto packed = gfx::PackBppTile(tile, bpp);
      out.insert(out.end(), packed.begin(), packed.end());
    }
  }
  return out;
}

absl::StatusOr<std::vector<uint8_t>> EncodeImportedSheetPng(
    const ImportedSheetImage& image) {
  if (image.palette.empty() ||
      image.max_index >= static_cast<int>(image.palette.size())) {
    return absl::FailedPreconditionError(
        absl::StrFormat("Image uses index %d but its palette has %zu colors",
                        image.max_index, image.palette.size()));
  }
  return util::EncodeIndexedPng(image.width, image.height, image.indices,
                                image.palette);
}

std::string DescribeImportedSheetImage(const ImportedSheetImage& image) {
  const char* source = "SNES palette reduction";
  if (image.source == ImportedImageSource::kIndexedPng)
    source = "indexed PNG";
  if (image.source == ImportedImageSource::kPaletteStrip)
    source = "RGB PNG + strip";
  return absl::StrFormat(
      "%dx%d %s, %zu colors%s, highest index %d", image.width, image.height,
      source, image.palette.size(),
      image.strip_removed ? " (strip removed)" : "", image.max_index);
}

absl::StatusOr<std::vector<int>> PreviewPaletteSlots(
    std::string_view group_name, size_t palette_size, int row, int count) {
  const auto layout = internal::GetPaletteRowLayout(group_name, palette_size);
  const int rows =
      internal::GetPaletteRowCount(palette_size, layout.colors_per_row);
  if (row < 0 || row >= rows) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Palette row %d is out of range (0-%d)", row, rows - 1));
  }
  const size_t skip = layout.has_explicit_transparent ? 1 : 0;
  const size_t offset = static_cast<size_t>(row) * layout.colors_per_row + skip;
  const size_t available =
      offset >= palette_size
          ? 0
          : std::min<size_t>(7, std::min<size_t>(layout.colors_per_row - skip,
                                                 palette_size - offset));
  if (count < 0 || static_cast<size_t>(count) > available) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Palette row %d holds %zu colors after transparency; the image needs "
        "%d",
        row, available, count));
  }
  std::vector<int> slots;
  for (int i = 0; i < count; ++i) {
    slots.push_back(static_cast<int>(offset) + i);
  }
  return slots;
}

}  // namespace yaze::editor
