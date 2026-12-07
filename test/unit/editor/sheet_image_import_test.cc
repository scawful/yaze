#include "app/editor/graphics/sheet_image_import.h"

#include <gtest/gtest.h>

#ifdef YAZE_WITH_LIBPNG
#include <png.h>
#endif

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "app/editor/graphics/sheet_png_transfer.h"
#include "app/editor/graphics/ui/image_import/image_import_view.h"
#include "app/editor/registry/undo_manager.h"
#include "app/gfx/types/snes_tile.h"
#include "util/indexed_png.h"
#include "zelda3/gfx_sheet_png.h"

namespace yaze::editor {
namespace {

using Rgba = std::array<uint8_t, 4>;

// Indices 0 and 1 are near-white, like Oracle sprite strips, so only an
// exact match separates them.
const std::vector<Rgba> kStripColors = {
    {255, 255, 255, 255}, {248, 248, 248, 255}, {176, 184, 48, 255},
    {176, 96, 40, 255},   {240, 160, 104, 255}, {40, 40, 40, 255},
    {240, 120, 128, 255}, {184, 64, 72, 255}};

void SetRgba(util::PngImage& png, int x, int y, const Rgba& color) {
  const size_t at = (static_cast<size_t>(y) * png.width + x) * 4;
  for (int c = 0; c < 4; ++c) {
    png.rgba[at + c] = color[c];
  }
}

// RGBA art of `width` x `art_height` with pixel index (x + y) % 8, and the
// strip under it repeating kStripColors across the width.
util::PngImage StripImage(int width, int art_height) {
  util::PngImage png;
  png.width = width;
  png.height = art_height + 8;
  png.rgba.assign(static_cast<size_t>(png.width) * png.height * 4, 0);
  for (int y = 0; y < art_height; ++y) {
    for (int x = 0; x < width; ++x) {
      SetRgba(png, x, y, kStripColors[(x + y) % 8]);
    }
  }
  for (int y = art_height; y < png.height; ++y) {
    for (int x = 0; x < width; ++x) {
      SetRgba(png, x, y, kStripColors[(x / 8) % 8]);
    }
  }
  return png;
}

TEST(SheetImageImport, StripMapsExactColorsAndDropsStrip) {
  auto image = ImportSheetImage(StripImage(128, 32));
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->source, ImportedImageSource::kPaletteStrip);
  EXPECT_TRUE(image->strip_removed);
  EXPECT_EQ(image->width, 128);
  EXPECT_EQ(image->height, 32);
  ASSERT_EQ(image->palette.size(), 8u);  // 16 swatches = 8 colors twice
  EXPECT_EQ(image->palette, kStripColors);
  for (int y = 0; y < 32; ++y) {
    for (int x = 0; x < 128; ++x) {
      ASSERT_EQ(image->indices[y * 128 + x], (x + y) % 8) << x << "," << y;
    }
  }
  EXPECT_EQ(image->max_index, 7);
}

TEST(SheetImageImport, StripColorMissingIsAnErrorNotNearest) {
  auto png = StripImage(64, 8);
  SetRgba(png, 3, 2, {250, 250, 250, 255});  // between colors 0 and 1
  auto image = ImportSheetImage(png);
  ASSERT_FALSE(image.ok());
  EXPECT_NE(std::string(image.status().message()).find("(3, 2)"),
            std::string::npos)
      << image.status();
}

TEST(SheetImageImport, TransparentPixelsAreIndexZeroPartialAlphaFails) {
  auto png = StripImage(64, 8);
  SetRgba(png, 1, 0, {12, 34, 56, 0});
  auto image = ImportSheetImage(png);
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->indices[1], 0);

  SetRgba(png, 2, 0, {176, 184, 48, 128});
  EXPECT_FALSE(ImportSheetImage(png).ok());
}

TEST(SheetImageImport, DuplicateStripColorsAreRejected) {
  auto png = StripImage(64, 8);
  for (int y = 8; y < 16; ++y) {
    for (int x = 16; x < 24; ++x) {
      SetRgba(png, x, y, kStripColors[1]);  // swatch 2 repeats color 1
    }
  }
  auto image = ImportSheetImage(png);
  ASSERT_FALSE(image.ok());
  EXPECT_NE(std::string(image.status().message()).find("colors 1 and 2"),
            std::string::npos)
      << image.status();
}

TEST(SheetImageImport, RgbWithoutStripIsRejected) {
  auto png = StripImage(64, 8);
  SetRgba(png, 9, 12, kStripColors[5]);  // breaks swatch 1
  auto image = ImportSheetImage(png);
  ASSERT_FALSE(image.ok());
  EXPECT_NE(std::string(image.status().message()).find("palette strip"),
            std::string::npos)
      << image.status();
}

TEST(SheetImageImport, IndexedPngKeepsIndicesAndPaletteOrder) {
  util::PngImage png;
  png.indexed = true;
  png.width = 16;
  png.height = 8;
  for (int i = 0; i < 16 * 8; ++i) {
    png.indices.push_back(static_cast<uint8_t>((i * 5) % 16));
  }
  // A palette that a nearest-color pass would reorder.
  for (int i = 15; i >= 0; --i) {
    png.palette.push_back({static_cast<uint8_t>(i * 16), 0, 0, 255});
  }
  auto image = ImportSheetImage(png);
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->source, ImportedImageSource::kIndexedPng);
  EXPECT_FALSE(image->strip_removed);
  EXPECT_EQ(image->indices, png.indices);
  EXPECT_EQ(image->palette, png.palette);
  EXPECT_EQ(image->max_index, 15);
}

TEST(SheetImageImport, IndexedPngStripIsDropped) {
  util::PngImage png;
  png.indexed = true;
  png.width = 64;
  png.height = 16;
  png.palette = kStripColors;
  png.indices.assign(64 * 16, 3);
  for (int y = 8; y < 16; ++y) {
    for (int x = 0; x < 64; ++x) {
      png.indices[y * 64 + x] = static_cast<uint8_t>(x / 8);
    }
  }
  auto image = ImportSheetImage(png);
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_TRUE(image->strip_removed);
  EXPECT_EQ(image->height, 8);
  EXPECT_EQ(image->indices, std::vector<uint8_t>(64 * 8, 3));
}

TEST(SheetImageImport, EncodesPlanarTilesInRowMajorOrder) {
  ImportedSheetImage image;
  image.width = 16;
  image.height = 8;
  image.indices.assign(16 * 8, 0);
  image.indices[0] = 15;  // tile 0, pixel (0, 0): all four planes
  for (int y = 0; y < 8; ++y) {
    for (int x = 8; x < 16; ++x) {
      image.indices[y * 16 + x] = 2;  // tile 1: plane 1 only
    }
  }
  auto tiles = EncodeImportedSheetTiles(image, 4);
  ASSERT_TRUE(tiles.ok()) << tiles.status();
  ASSERT_EQ(tiles->size(), 64u);
  std::vector<uint8_t> expected(64, 0);
  expected[0] = expected[1] = expected[16] = expected[17] = 0x80;
  for (int row = 0; row < 8; ++row) {
    expected[32 + row * 2 + 1] = 0xFF;
  }
  EXPECT_EQ(*tiles, expected);

  EXPECT_FALSE(EncodeImportedSheetTiles(image, 3).ok());  // index 15 > 7
  image.indices[0] = 7;
  auto tiles3 = EncodeImportedSheetTiles(image, 3);
  ASSERT_TRUE(tiles3.ok()) << tiles3.status();
  EXPECT_EQ(tiles3->size(), 48u);
}

TEST(SheetImageImport, IndexedPngRoundTripAndSheetWrite) {
  auto image = ImportSheetImage(StripImage(128, 32));
  ASSERT_TRUE(image.ok()) << image.status();
  auto png = EncodeImportedSheetPng(*image);
  ASSERT_TRUE(png.ok()) << png.status();
  auto again = ImportSheetImagePng(*png);
  ASSERT_TRUE(again.ok()) << again.status();
  EXPECT_EQ(again->source, ImportedImageSource::kIndexedPng);
  EXPECT_EQ(again->indices, image->indices);
  EXPECT_EQ(again->palette, image->palette);

  // The panel's "Write into sheet" path keeps every index.
  const auto palette = zelda3::GrayscaleSheetPalette();
  const std::vector<uint8_t> blank(128 * 32, 0);
  auto preview = PreviewSheetPngImport(0x20, blank, *png, palette);
  ASSERT_TRUE(preview.ok()) << preview.status();
  EXPECT_EQ(preview->indexed_pixels, image->indices);
}

TEST(SheetImageImport, AutomaticPreservesExactIndicesUntilReductionIsChosen) {
  const auto strip = StripImage(128, 32);
  auto exact = ImportSheetImage(strip);
  ASSERT_TRUE(exact.ok()) << exact.status();
  auto automatic =
      PrepareImportedSheetImage(strip, SheetImageColorMode::kAutomatic, 2);
  ASSERT_TRUE(automatic.ok()) << automatic.status();
  EXPECT_EQ(automatic->source, ImportedImageSource::kPaletteStrip);
  EXPECT_EQ(automatic->palette, exact->palette);
  EXPECT_EQ(automatic->indices, exact->indices);
  EXPECT_FALSE(EncodeImportedSheetTiles(*automatic, 2).ok());

  auto reduced =
      PrepareImportedSheetImage(strip, SheetImageColorMode::kReduce, 2);
  ASSERT_TRUE(reduced.ok()) << reduced.status();
  EXPECT_EQ(reduced->height, 32);
  EXPECT_TRUE(reduced->strip_removed);
  EXPECT_LE(reduced->max_index, 3);
  EXPECT_TRUE(EncodeImportedSheetTiles(*reduced, 2).ok());
}

TEST(SheetImageImport, OrdinaryArtworkConvertsToAllDepthsAndPlanarRoundTrips) {
  util::PngImage png;
  png.width = 13;
  png.height = 9;
  png.rgba.resize(13 * 9 * 4);
  for (int y = 0; y < png.height; ++y) {
    for (int x = 0; x < png.width; ++x) {
      SetRgba(png, x, y,
              {static_cast<uint8_t>(13 * x), static_cast<uint8_t>(25 * y),
               static_cast<uint8_t>(11 * x + 9 * y), 255});
    }
  }
  SetRgba(png, 1, 0, {23, 45, 67, 127});
  SetRgba(png, 2, 0, {0, 0, 0, 128});
  EXPECT_FALSE(
      PrepareImportedSheetImage(png, SheetImageColorMode::kExact, 3).ok());
  for (int bpp : {2, 3, 4}) {
    SCOPED_TRACE(bpp);
    auto image =
        PrepareImportedSheetImage(png, SheetImageColorMode::kAutomatic, bpp);
    ASSERT_TRUE(image.ok()) << image.status();
    EXPECT_EQ(image->source, ImportedImageSource::kReduced);
    EXPECT_EQ(image->palette.size(), 1u << bpp);
    EXPECT_EQ(image->palette[0], (Rgba{0, 0, 0, 0}));
    EXPECT_EQ(image->width, 16);
    EXPECT_EQ(image->height, 16);
    EXPECT_NE(image->indices[0], 0);  // opaque black stays visible
    EXPECT_EQ(image->indices[1], 0);
    EXPECT_NE(image->indices[2], 0);
    EXPECT_EQ(image->indices[13], 0);          // right padding
    EXPECT_EQ(image->indices[9 * 16 + 1], 0);  // bottom padding
    EXPECT_GT(image->max_index, 0);
    EXPECT_LT(image->max_index, 1 << bpp);
    const auto again =
        PrepareImportedSheetImage(png, SheetImageColorMode::kReduce, bpp);
    ASSERT_TRUE(again.ok());
    EXPECT_EQ(again->indices, image->indices);
    EXPECT_EQ(again->palette, image->palette);
    auto tiles = EncodeImportedSheetTiles(*image, bpp);
    ASSERT_TRUE(tiles.ok()) << tiles.status();
    ASSERT_EQ(tiles->size(), 32 * bpp);
    for (int t = 0; t < 4; ++t) {
      const auto pixels = gfx::UnpackBppTile(*tiles, t * bpp * 8, bpp);
      for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
          EXPECT_EQ(pixels.data[y * 8 + x],
                    image->indices[(t / 2 * 8 + y) * 16 + (t % 2 * 8 + x)]);
        }
      }
    }
  }
}

TEST(SheetImageImport, EditedPaletteAndSourceRemapsSurviveIndexedExport) {
  util::PngImage source;
  source.width = 4;
  source.height = 1;
  // Two reds that initially share the same SNES RGB555 color. Reassigning
  // the first RGB must leave the other and the transparent pixel untouched.
  source.rgba = {248, 0, 0, 255, 249, 0, 0, 255, 248, 0, 0, 255, 248, 0, 0, 0};
  auto image =
      PrepareImportedSheetImage(source, SheetImageColorMode::kAutomatic, 2);
  ASSERT_TRUE(image.ok()) << image.status();
  ASSERT_EQ(image->indices[0], image->indices[1]);
  const auto old_indices = image->indices;
  ASSERT_TRUE(SetImportedSheetColor(*image, 3, {0, 255, 0}).ok());
  EXPECT_EQ(image->indices, old_indices);
  EXPECT_FALSE(SetImportedSheetColor(*image, 0, {255, 0, 0}).ok());
  EXPECT_FALSE(RemapImportedSheetColor(*image, source, 3, 0, 2).ok());
  ASSERT_TRUE(RemapImportedSheetColor(*image, source, 0, 0, 3).ok());
  EXPECT_EQ(image->indices[0], 3);
  EXPECT_EQ(image->indices[1], old_indices[1]);
  EXPECT_EQ(image->indices[2], 3);
  EXPECT_EQ(image->indices[3], 0);
  auto pal = EncodeImportedSheetPalette(*image, 2);
  ASSERT_TRUE(pal.ok());
  EXPECT_EQ(pal->size(), 8);
  EXPECT_EQ((*pal)[6], 0xe0);
  EXPECT_EQ((*pal)[7], 0x03);
  auto out = EncodeImportedSheetPng(*image);
  ASSERT_TRUE(out.ok()) << out.status();
  auto reopened = ImportSheetImagePng(*out);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_EQ(reopened->indices, image->indices);
  EXPECT_EQ(reopened->palette, image->palette);
}

TEST(SheetImageImport, IndexedRemapDistinguishesIdenticalPaletteEntries) {
  util::PngImage png;
  png.indexed = true;
  png.width = 4;
  png.height = 1;
  png.indices = {2, 1, 2, 0};
  png.palette = {
      {0, 0, 0, 0}, {0, 64, 0, 255}, {0, 64, 0, 255}, {128, 0, 0, 255}};
  auto result =
      PrepareImportedSheetImage(png, SheetImageColorMode::kAutomatic, 3);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(result->palette, png.palette);
  EXPECT_EQ(result->indices, png.indices);
  ASSERT_TRUE(RemapImportedSheetColor(*result, png, 0, 0, 3).ok());
  EXPECT_EQ(result->indices, (std::vector<uint8_t>{3, 1, 3, 0}));
}

TEST(SheetImageImport, AllTransparentAndMalformedSourcesAreHandled) {
  util::PngImage source;
  source.width = source.height = 1;
  source.rgba.resize(4);
  auto image =
      PrepareImportedSheetImage(source, SheetImageColorMode::kReduce, 2);
  ASSERT_TRUE(image.ok());
  EXPECT_EQ(image->indices, std::vector<uint8_t>(64, 0));
  EXPECT_EQ(image->max_index, 0);
  image->indices.pop_back();
  EXPECT_FALSE(EncodeImportedSheetTiles(*image, 2).ok());
  EXPECT_FALSE(RemapImportedSheetColor(*image, source, 0, 0, 2).ok());
  EXPECT_FALSE(
      PrepareImportedSheetImage(source, SheetImageColorMode::kAutomatic, 6)
          .ok());
  source.indexed = true;
  source.indices = {4};
  source.palette = {{255, 0, 0, 255}};
  EXPECT_FALSE(
      PrepareImportedSheetImage(source, SheetImageColorMode::kAutomatic, 4)
          .ok());
}

#if defined(YAZE_WITH_LIBPNG) && defined(PNG_SIMPLIFIED_READ_SUPPORTED)
TEST(SheetImageImport, InterlacedIndexedDonorRetainsDuplicateEntriesAndAlpha) {
  // 2x2 Adam7 PLTE with identical red entries 1 and 2 and transparent zero.
  const std::vector<uint8_t> bytes = {
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
      0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
      0x08, 0x03, 0x00, 0x00, 0x01, 0x32, 0x6f, 0xcd, 0x80, 0x00, 0x00, 0x00,
      0x0c, 0x50, 0x4c, 0x54, 0x45, 0x01, 0x02, 0x03, 0xfa, 0x00, 0x00, 0xfa,
      0x00, 0x00, 0x00, 0x1e, 0x32, 0xb6, 0x50, 0x64, 0x1f, 0x00, 0x00, 0x00,
      0x04, 0x74, 0x52, 0x4e, 0x53, 0x00, 0xff, 0xff, 0xff, 0xb3, 0x2d, 0x40,
      0x88, 0x00, 0x00, 0x00, 0x0f, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63,
      0x60, 0x64, 0x60, 0x62, 0x60, 0x66, 0x00, 0x00, 0x00, 0x1b, 0x00, 0x07,
      0x56, 0x81, 0xf3, 0x06, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44,
      0xae, 0x42, 0x60, 0x82};
  auto image = ImportSheetImagePng(bytes);
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->indices, (std::vector<uint8_t>{1, 2, 3, 0}));
  EXPECT_EQ(
      image->palette,
      (std::vector<Rgba>{
          {1, 2, 3, 0}, {250, 0, 0, 255}, {250, 0, 0, 255}, {0, 30, 50, 255}}));
}

TEST(SheetImageImport, HighDepthRgbDonorCanBeReduced) {
  // 1x1 16-bit RGB, red sample 65535.
  const std::vector<uint8_t> bytes = {
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
      0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
      0x10, 0x02, 0x00, 0x00, 0x00, 0xc0, 0xe7, 0x8f, 0x9d, 0x00, 0x00, 0x00,
      0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xff, 0x9f, 0x01,
      0x08, 0x00, 0x0a, 0xfc, 0x01, 0xff, 0x13, 0xc9, 0x85, 0x09, 0x00, 0x00,
      0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
  auto png = DecodeSheetImagePng(bytes);
  ASSERT_TRUE(png.ok()) << png.status();
  EXPECT_EQ(png->rgba, (std::vector<uint8_t>{255, 0, 0, 255}));
  auto image =
      PrepareImportedSheetImage(*png, SheetImageColorMode::kAutomatic, 2);
  ASSERT_TRUE(image.ok());
  EXPECT_EQ(image->palette[image->indices[0]], (Rgba{255, 0, 0, 255}));
}
#endif

TEST(SheetImageImport, PreviewPaletteSlotsFollowRowLayout) {
  auto aux = PreviewPaletteSlots("sprites_aux1", 14, 1, 7);
  ASSERT_TRUE(aux.ok()) << aux.status();
  EXPECT_EQ(*aux, (std::vector<int>{7, 8, 9, 10, 11, 12, 13}));

  auto hud = PreviewPaletteSlots("hud", 32, 1, 3);
  ASSERT_TRUE(hud.ok()) << hud.status();
  EXPECT_EQ(*hud, (std::vector<int>{17, 18, 19}));

  EXPECT_FALSE(PreviewPaletteSlots("sprites_aux1", 14, 2, 7).ok());
  EXPECT_FALSE(PreviewPaletteSlots("sprites_aux1", 10, 1, 7).ok());
}

std::string FixturePath(const char* env, const char* relative) {
  if (const char* value = std::getenv(env); value != nullptr && *value) {
    return value;
  }
  const char* home = std::getenv("HOME");
  return home != nullptr ? std::string(home) + "/" + relative : relative;
}

// Oracle of Secrets art (not in this repository): octogfx.png is an RGB
// 128x40 sheet with a 16-swatch strip; octoboss.bin is its 4bpp encoding.
TEST(SheetImageImport, OctogfxFixtureMatchesOctobossBin) {
  const std::string png_path =
      FixturePath("YAZE_OCTOGFX_PNG",
                  "src/hobby/oracle-of-secrets/Sprites/Bosses/octogfx.png");
  const std::string bin_path =
      FixturePath("YAZE_OCTOBOSS_BIN",
                  "src/hobby/oos-octoboss/Sprites/Bosses/octoboss.bin");
  if (!std::filesystem::exists(png_path) ||
      !std::filesystem::exists(bin_path)) {
    GTEST_SKIP() << "Fixture not present: " << png_path << ", " << bin_path;
  }
  auto png = util::ReadBinaryFile(png_path);
  auto expected = util::ReadBinaryFile(bin_path);
  ASSERT_TRUE(png.ok()) << png.status();
  ASSERT_TRUE(expected.ok()) << expected.status();

  auto image = ImportSheetImagePng(*png);
  ASSERT_TRUE(image.ok()) << image.status();
  EXPECT_EQ(image->source, ImportedImageSource::kPaletteStrip);
  EXPECT_TRUE(image->strip_removed);
  EXPECT_EQ(image->width, 128);
  EXPECT_EQ(image->height, 32);
  EXPECT_EQ(image->palette, kStripColors);

  auto tiles = EncodeImportedSheetTiles(*image, 4);
  ASSERT_TRUE(tiles.ok()) << tiles.status();
  ASSERT_EQ(tiles->size(), 2048u);
  EXPECT_EQ(*tiles, *expected);
}

TEST(SheetImageImport, TargetPaletteColorKeyAndDitherRespectTargetSlots) {
  util::PngImage png;
  png.width = 8;
  png.height = 8;
  png.rgba.assign(8 * 8 * 4, 255);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      if (x == 0 && y == 0) {
        SetRgba(png, x, y, {255, 0, 255, 255});  // Color key -> index 0
      } else {
        const uint8_t shade = static_cast<uint8_t>(24 + x * 28);
        SetRgba(png, x, y, {shade, shade, 200, 255});
      }
    }
  }

  SheetImageReduceOptions opts;
  opts.dither = SheetImageDither::kBayer4x4;
  opts.transparent_color_key = std::array<uint8_t, 3>{255, 0, 255};
  opts.target_palette_bgr555 = {0x0000, 0x4C63, 0x618C, 0x7FFF};

  auto imported = PrepareImportedSheetImage(
      png, SheetImageColorMode::kTargetPalette, 3, opts);
  ASSERT_TRUE(imported.ok()) << imported.status();
  EXPECT_EQ(imported->indices[0], 0);
  EXPECT_EQ(imported->transparent_pixels, 1u);
  EXPECT_LE(imported->max_index, 3);
  EXPECT_EQ(imported->mapped_opaque_pixels, 63u);
}

TEST(SheetImageImport, TargetPaletteColorKeyToleranceAndAlphaThreshold) {
  util::PngImage png;
  png.width = 4;
  png.height = 1;
  // (0) near-magenta within tol=8, (1) magenta outside tol=8,
  // (2) low alpha below threshold=200, (3) alpha=220 opaque bright green.
  png.rgba = {
      249, 6,   250, 255,  // near key (255, 0, 255)
      220, 0,   255, 255,  // far from key
      0,   200, 0,   180,  // below alpha_threshold=200
      0,   248, 0,   220,  // opaque green
  };

  SheetImageReduceOptions opts;
  opts.transparent_color_key = std::array<uint8_t, 3>{255, 0, 255};
  opts.color_key_tolerance = 8;
  opts.alpha_threshold = 200;
  // Slot 1 = green, Slot 2 = dark purple
  opts.target_palette_bgr555 = {0x0000, 0x03E0, 0x7C10};

  auto imported = PrepareImportedSheetImage(
      png, SheetImageColorMode::kTargetPalette, 3, opts);
  ASSERT_TRUE(imported.ok()) << imported.status();
  EXPECT_EQ(imported->indices[0], 0);
  EXPECT_EQ(imported->indices[1], 2);
  EXPECT_EQ(imported->indices[2], 0);
  EXPECT_EQ(imported->indices[3], 1);
}

TEST(SheetImageImport, TargetPaletteExcludedSlotMaskSkipsLockedSlots) {
  util::PngImage png;
  png.width = 2;
  png.height = 1;
  png.rgba = {248, 0, 0, 255, 0, 248, 0, 255};

  SheetImageReduceOptions opts;
  // Exact match would choose slot 1 (red) and slot 2 (green). Lock slot 1 so
  // everything falls back to slot 2 (or slot 3).
  opts.target_palette_bgr555 = {0x0000, 0x001F, 0x03E0};
  opts.excluded_slot_mask = (1u << 1);

  auto imported = PrepareImportedSheetImage(
      png, SheetImageColorMode::kTargetPalette, 3, opts);
  ASSERT_TRUE(imported.ok()) << imported.status();
  EXPECT_EQ(imported->indices[0], 2);
  EXPECT_EQ(imported->indices[1], 2);

  // Locking every opaque slot fails cleanly.
  opts.excluded_slot_mask = 0xFFFF;
  EXPECT_FALSE(PrepareImportedSheetImage(
                   png, SheetImageColorMode::kTargetPalette, 3, opts)
                   .ok());
}

TEST(SheetImageImport, DitherStrengthZeroMatchesNoDither) {
  util::PngImage png;
  png.width = 8;
  png.height = 8;
  png.rgba.assign(8 * 8 * 4, 255);
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) {
      SetRgba(png, x, y,
              {static_cast<uint8_t>(x * 32), static_cast<uint8_t>(y * 32), 96,
               255});
    }
  }
  SheetImageReduceOptions none_opts;
  none_opts.target_palette_bgr555 = {0x0000, 0x0008, 0x7FFF, 0x03E0};
  none_opts.dither = SheetImageDither::kNone;

  SheetImageReduceOptions zero_fs = none_opts;
  zero_fs.dither = SheetImageDither::kFloydSteinberg;
  zero_fs.dither_strength = 0.0f;

  auto a = PrepareImportedSheetImage(png, SheetImageColorMode::kTargetPalette,
                                     3, none_opts);
  auto b = PrepareImportedSheetImage(png, SheetImageColorMode::kTargetPalette,
                                     3, zero_fs);
  ASSERT_TRUE(a.ok());
  ASSERT_TRUE(b.ok());
  EXPECT_EQ(a->indices, b->indices);
}

TEST(SheetImageImport, ApplyImportedSheetRegionPartial3bppAndSkipTransparent) {
  std::vector<uint8_t> base(128 * 32, 5);
  ImportedSheetImage patch;
  patch.width = 16;
  patch.height = 16;
  patch.indices.assign(16 * 16, 0);
  // Paint index 2 inside 8..15, 8..15; leave 0 elsewhere.
  for (int y = 8; y < 16; ++y) {
    for (int x = 8; x < 16; ++x) {
      patch.indices[y * 16 + x] = 2;
    }
  }

  SheetPartialWriteOptions opts;
  opts.dst_x = 16;
  opts.dst_y = 8;
  opts.src_x = 8;
  opts.src_y = 0;
  opts.width = 8;
  opts.height = 16;
  opts.max_bpp = 3;
  opts.skip_transparent = true;

  auto res = ApplyImportedSheetRegion(base, patch, opts);
  ASSERT_TRUE(res.ok()) << res.status();
  // Source x=8..15, y=0..7 was 0 -> skipped -> dst (16..23, 8..15) stays 5.
  EXPECT_EQ(res->pixels[8 * 128 + 16], 5);
  // Source x=8..15, y=8..15 was 2 -> written to dst (16..23, 16..23).
  EXPECT_EQ(res->pixels[16 * 128 + 16], 2);
  EXPECT_EQ(res->written_pixels, 64);
  EXPECT_EQ(res->changed_pixels, 64);
  EXPECT_EQ(res->changed_tiles, (std::vector<int>{2 * 16 + 2}));
}

TEST(SheetImageImport, ApplyImportedSheetRegion4bppEnforcesDepthAndMask) {
  std::vector<uint8_t> base(128 * 32, 0);
  ImportedSheetImage patch;
  patch.width = 8;
  patch.height = 8;
  patch.indices.assign(64, 14);

  SheetPartialWriteOptions opts;
  opts.dst_x = 8;
  opts.dst_y = 0;
  opts.max_bpp = 4;
  auto ok4 = ApplyImportedSheetRegion(base, patch, opts);
  ASSERT_TRUE(ok4.ok()) << ok4.status();
  EXPECT_EQ(ok4->pixels[8], 14);
  EXPECT_EQ(ok4->changed_tiles, (std::vector<int>{1}));

  // 3bpp rejects index 14 without masking.
  opts.max_bpp = 3;
  EXPECT_FALSE(ApplyImportedSheetRegion(base, patch, opts).ok());

  // 4bpp with locked index 14 also fails cleanly.
  opts.max_bpp = 4;
  opts.allowed_index_mask = static_cast<uint16_t>(~(1u << 14));
  EXPECT_FALSE(ApplyImportedSheetRegion(base, patch, opts).ok());
}

TEST(SheetImageImport,
     SummarizeImageImportDiagnosticsReportsDimensionsBppAndFit) {
  const auto strip = StripImage(128, 32);
  auto exact =
      PrepareImportedSheetImage(strip, SheetImageColorMode::kAutomatic, 3);
  ASSERT_TRUE(exact.ok()) << exact.status();

  const auto diag3 = SummarizeImageImportDiagnostics(strip, *exact, 3);
  EXPECT_EQ(diag3.source_width, 128);
  EXPECT_EQ(diag3.source_height, 32);
  EXPECT_EQ(diag3.result_width, 128);
  EXPECT_EQ(diag3.result_height, 32);
  EXPECT_EQ(diag3.target_bpp, 3);
  EXPECT_EQ(diag3.max_colors_for_bpp, 8);
  EXPECT_TRUE(diag3.strip_removed);
  EXPECT_FALSE(diag3.padded_to_tile8);
  EXPECT_FALSE(diag3.exceeds_bpp);
  EXPECT_TRUE(diag3.fits_sheet_dimensions);
  EXPECT_TRUE(diag3.tile8_aligned);
  EXPECT_EQ(diag3.max_index, 7);
  EXPECT_EQ(diag3.unique_indices_used, 8u);

  const auto diag2 = SummarizeImageImportDiagnostics(strip, *exact, 2);
  EXPECT_TRUE(diag2.exceeds_bpp);
  EXPECT_EQ(diag2.max_colors_for_bpp, 4);

  // Non-8x8 oversized source pads to Tile8 and flags sheet-dimension overflow.
  util::PngImage wide;
  wide.width = 130;
  wide.height = 10;
  wide.rgba.assign(static_cast<size_t>(wide.width) * wide.height * 4, 255);
  auto reduced =
      PrepareImportedSheetImage(wide, SheetImageColorMode::kReduce, 3);
  ASSERT_TRUE(reduced.ok()) << reduced.status();
  const auto diag_wide = SummarizeImageImportDiagnostics(wide, *reduced, 3);
  EXPECT_TRUE(diag_wide.padded_to_tile8);
  EXPECT_EQ(diag_wide.result_width, 136);
  EXPECT_EQ(diag_wide.result_height, 16);
  EXPECT_FALSE(diag_wide.fits_sheet_dimensions);
  EXPECT_TRUE(diag_wide.tile8_aligned);
}

TEST(SheetImageImport,
     ImageImportViewCancelPendingImportClearsStageWithoutMutatingSheet) {
  GraphicsEditorState state;
  UndoManager undo;
  ImageImportView view(&state, &undo);

  const auto strip = StripImage(64, 16);
  view.LoadFromPngImage(strip, "test_strip.png", 3);
  ASSERT_TRUE(view.has_loaded_image());
  const auto diag = view.CurrentDiagnostics();
  ASSERT_TRUE(diag.has_value());
  EXPECT_EQ(diag->result_width, 64);
  EXPECT_EQ(diag->result_height, 16);
  EXPECT_TRUE(diag->fits_sheet_dimensions);
  EXPECT_TRUE(state.modified_sheets.empty());

  view.CancelPendingImport(true);
  EXPECT_FALSE(view.has_loaded_image());
  EXPECT_FALSE(view.CurrentDiagnostics().has_value());
  EXPECT_FALSE(view.status_is_error());
  EXPECT_NE(view.status().find("cancelled"), std::string::npos);
  EXPECT_TRUE(state.modified_sheets.empty());
  EXPECT_FALSE(undo.CanUndo());
}

}  // namespace
}  // namespace yaze::editor
