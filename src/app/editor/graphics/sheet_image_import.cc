#include "app/editor/graphics/sheet_image_import.h"

#include <algorithm>
#include <limits>
#include <optional>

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

ImportedSheetImage ReduceImage(const util::PngImage& png, int art_height,
                               int bpp) {
  ImportedSheetImage image;
  image.source = ImportedImageSource::kReduced;
  image.strip_removed = art_height != png.height;
  image.width = (png.width + 7) / 8 * 8;
  image.height = (art_height + 7) / 8 * 8;
  image.indices.assign(static_cast<size_t>(image.width) * image.height, 0);
  image.palette.push_back({0, 0, 0, 0});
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
      if (pixel[3] >= 128)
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
  for (const auto word : centers)
    image.palette.push_back(OpaqueSnesColor(word));
  // Include unused inks so a source swatch can be reassigned to any slot.
  image.palette.resize(1 << bpp, Rgba{0, 0, 0, 255});
  std::vector<uint8_t> lookup(histogram.size());
  for (const auto& bin : bins)
    lookup[bin.word] = 1 + NearestColor(bin.word, centers);
  for (int y = 0; y < art_height; ++y) {
    for (int x = 0; x < png.width; ++x) {
      const auto pixel = read(x, y);
      if (pixel[3] >= 128) {
        image.indices[static_cast<size_t>(y) * image.width + x] =
            lookup[SnesWord(pixel)];
      }
    }
  }
  image.max_index = MaxIndex(image.indices);
  return image;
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
  if (bpp < 2 || bpp > 4) {
    return absl::InvalidArgumentError("Choose 2, 3 or 4 bits per pixel");
  }
  const auto valid = ValidateSource(png);
  if (!valid.ok())
    return valid;
  auto exact = png.indexed ? ImportIndexed(png) : ImportPaletteStrip(png);
  if (mode == SheetImageColorMode::kExact ||
      (mode == SheetImageColorMode::kAutomatic && exact.ok())) {
    return exact;
  }
  return ReduceImage(png, exact.ok() ? exact->height : png.height, bpp);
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
