#include "app/gfx/util/zspr_loader.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "rom/rom.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"

namespace yaze::gfx {
namespace {

ZsprData MakeTestZspr() {
  ZsprData zspr;
  zspr.metadata.display_name = "Wolf Link ★";
  zspr.metadata.author = "Artist Ümlaut — Ω";
  zspr.metadata.author_rom_name = "ALTTP-Test";
  zspr.metadata.version = ZsprLoader::kCurrentVersion;
  zspr.metadata.sprite_type = ZsprLoader::kLinkSpriteType;

  zspr.sprite_data.resize(ZsprLoader::kExpectedSpriteDataSize);
  for (size_t i = 0; i < zspr.sprite_data.size(); ++i) {
    zspr.sprite_data[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
  }

  zspr.palette_data.resize(ZsprLoader::kExpectedPaletteDataSize);
  for (size_t i = 0; i < ZsprLoader::kExpectedPaletteDataSize; i += 2) {
    const uint16_t color = static_cast<uint16_t>((0x1234u + i * 17u) & 0x7FFFu);
    zspr.palette_data[i] = static_cast<uint8_t>(color & 0xFFu);
    zspr.palette_data[i + 1] = static_cast<uint8_t>((color >> 8) & 0xFFu);
  }

  zspr.glove_colors = {0x52F6u, 0x0376u};
  return zspr;
}

TEST(ZsprLoaderTest,
     SerializeAndLoadRoundTripsCanonicalV1HeaderAndUtf16Strings) {
  const ZsprData input = MakeTestZspr();
  auto bytes_or = ZsprLoader::Serialize(input);
  ASSERT_TRUE(bytes_or.ok()) << bytes_or.status();
  const auto& bytes = *bytes_or;

  ASSERT_GE(bytes.size(), ZsprLoader::kHeaderSize);
  EXPECT_EQ(bytes[0], 'Z');
  EXPECT_EQ(bytes[1], 'S');
  EXPECT_EQ(bytes[2], 'P');
  EXPECT_EQ(bytes[3], 'R');
  EXPECT_EQ(bytes[4], 1);
  EXPECT_TRUE(ZsprLoader::ValidateChecksum(bytes));

  // Verify 29-byte header field offsets match ALTTPR v1 spec.
  const uint32_t px_off = static_cast<uint32_t>(bytes[0x09]) |
                          (static_cast<uint32_t>(bytes[0x0A]) << 8) |
                          (static_cast<uint32_t>(bytes[0x0B]) << 16) |
                          (static_cast<uint32_t>(bytes[0x0C]) << 24);
  const uint16_t px_len = static_cast<uint16_t>(bytes[0x0D]) |
                          (static_cast<uint16_t>(bytes[0x0E]) << 8);
  const uint32_t pal_off = static_cast<uint32_t>(bytes[0x0F]) |
                           (static_cast<uint32_t>(bytes[0x10]) << 8) |
                           (static_cast<uint32_t>(bytes[0x11]) << 16) |
                           (static_cast<uint32_t>(bytes[0x12]) << 24);
  const uint16_t pal_len = static_cast<uint16_t>(bytes[0x13]) |
                           (static_cast<uint16_t>(bytes[0x14]) << 8);
  const uint16_t spr_type = static_cast<uint16_t>(bytes[0x15]) |
                            (static_cast<uint16_t>(bytes[0x16]) << 8);

  EXPECT_GT(px_off, ZsprLoader::kHeaderSize);
  EXPECT_EQ(px_len, ZsprLoader::kExpectedSpriteDataSize);
  EXPECT_EQ(pal_off, px_off + ZsprLoader::kExpectedSpriteDataSize);
  EXPECT_EQ(pal_len, ZsprLoader::kFullPaletteDataSize);
  EXPECT_EQ(spr_type, ZsprLoader::kLinkSpriteType);

  auto loaded_or = ZsprLoader::LoadFromData(bytes);
  ASSERT_TRUE(loaded_or.ok()) << loaded_or.status();
  const auto& loaded = *loaded_or;

  EXPECT_TRUE(loaded.is_link_sprite());
  EXPECT_EQ(loaded.metadata.version, 1);
  EXPECT_EQ(loaded.metadata.sprite_type, ZsprLoader::kLinkSpriteType);
  EXPECT_EQ(loaded.metadata.display_name, input.metadata.display_name);
  EXPECT_EQ(loaded.metadata.author, input.metadata.author);
  EXPECT_EQ(loaded.metadata.author_rom_name, input.metadata.author_rom_name);
  EXPECT_EQ(loaded.tile_count(), 896u);
  EXPECT_EQ(loaded.sprite_data, input.sprite_data);
  EXPECT_EQ(loaded.palette_data, input.palette_data);
  EXPECT_EQ(loaded.glove_colors, input.glove_colors);
}

TEST(ZsprLoaderTest, CalculateAndValidateChecksumDetectCorruption) {
  auto bytes_or = ZsprLoader::Serialize(MakeTestZspr());
  ASSERT_TRUE(bytes_or.ok());
  auto bytes = *bytes_or;

  const uint32_t checksum = ZsprLoader::CalculateChecksum(bytes);
  const uint16_t lo = static_cast<uint16_t>(checksum & 0xFFFFu);
  const uint16_t hi = static_cast<uint16_t>((checksum >> 16) & 0xFFFFu);
  EXPECT_EQ(hi, static_cast<uint16_t>(lo ^ 0xFFFFu));
  EXPECT_TRUE(ZsprLoader::ValidateChecksum(bytes));

  bytes[bytes.size() - 10] ^= 0x01u;
  EXPECT_FALSE(ZsprLoader::ValidateChecksum(bytes));
}

TEST(ZsprLoaderTest, ApplyToRomApplyPaletteToRomAndExtractFromRomRoundTrip) {
  auto fixture = test::BuildGfxSheetTestRom();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());

  const ZsprData input = MakeTestZspr();
  ASSERT_TRUE(ZsprLoader::ApplyToRom(rom, input).ok());
  ASSERT_TRUE(ZsprLoader::ApplyPaletteToRom(rom, input).ok());

  // Verify mail stride of 30 bytes ($0DD308, $0DD326, $0DD344, $0DD362) and
  // US glove address $0DEDF5.
  for (size_t mail = 0; mail < 4; ++mail) {
    const uint32_t rom_off =
        ZsprLoader::kLinkPaletteBaseUS + static_cast<uint32_t>(mail * 30u);
    EXPECT_EQ(rom.vector()[rom_off], input.palette_data[mail * 30u]);
    EXPECT_EQ(rom.vector()[rom_off + 29], input.palette_data[mail * 30u + 29]);
  }
  EXPECT_EQ(rom.vector()[ZsprLoader::kLinkGloveColorsOffsetUS],
            static_cast<uint8_t>(input.glove_colors[0] & 0xFFu));
  EXPECT_EQ(rom.vector()[ZsprLoader::kLinkGloveColorsOffsetUS + 1],
            static_cast<uint8_t>((input.glove_colors[0] >> 8) & 0xFFu));
  EXPECT_EQ(rom.vector()[ZsprLoader::kLinkGloveColorsOffsetUS + 2],
            static_cast<uint8_t>(input.glove_colors[1] & 0xFFu));
  EXPECT_EQ(rom.vector()[ZsprLoader::kLinkGloveColorsOffsetUS + 3],
            static_cast<uint8_t>((input.glove_colors[1] >> 8) & 0xFFu));

  ZsprMetadata export_meta;
  export_meta.display_name = "Extracted Link";
  export_meta.author = "Unit Test";
  export_meta.author_rom_name = "YAZE-TEST";
  auto extracted_or = ZsprLoader::ExtractFromRom(rom, export_meta);
  ASSERT_TRUE(extracted_or.ok()) << extracted_or.status();
  EXPECT_EQ(extracted_or->sprite_data, input.sprite_data);
  EXPECT_EQ(extracted_or->palette_data, input.palette_data);
  EXPECT_EQ(extracted_or->glove_colors, input.glove_colors);
  EXPECT_EQ(extracted_or->metadata.display_name, "Extracted Link");
  EXPECT_EQ(extracted_or->metadata.sprite_type, ZsprLoader::kLinkSpriteType);
}

TEST(ZsprLoaderTest, SaveToFileAndLoadFromFileRoundTrip) {
  const std::filesystem::path tmp_path =
      std::filesystem::temp_directory_path() / "yaze_zspr_roundtrip_test.zspr";
  std::error_code ec;
  std::filesystem::remove(tmp_path, ec);

  const ZsprData input = MakeTestZspr();
  ASSERT_TRUE(ZsprLoader::SaveToFile(tmp_path.string(), input).ok());
  auto loaded = ZsprLoader::LoadFromFile(tmp_path.string());
  std::filesystem::remove(tmp_path, ec);

  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->metadata.display_name, input.metadata.display_name);
  EXPECT_EQ(loaded->sprite_data, input.sprite_data);
  EXPECT_EQ(loaded->palette_data, input.palette_data);
  EXPECT_EQ(loaded->glove_colors, input.glove_colors);
}

TEST(ZsprLoaderTest, RejectsInvalidMagicAndTruncatedHeaderOrBounds) {
  EXPECT_FALSE(ZsprLoader::LoadFromData(std::vector<uint8_t>(10, 0)).ok());

  std::vector<uint8_t> bad_magic(ZsprLoader::kHeaderSize, 0);
  bad_magic[0] = 'N';
  bad_magic[1] = 'O';
  bad_magic[2] = 'P';
  bad_magic[3] = 'E';
  EXPECT_FALSE(ZsprLoader::LoadFromData(bad_magic).ok());

  auto valid = ZsprLoader::Serialize(MakeTestZspr());
  ASSERT_TRUE(valid.ok());
  // Overlapping header pixel offset (0x08 < 0x1D).
  auto overlap = *valid;
  overlap[0x09] = 0x08;
  overlap[0x0A] = 0x00;
  overlap[0x0B] = 0x00;
  overlap[0x0C] = 0x00;
  EXPECT_FALSE(ZsprLoader::LoadFromData(overlap).ok());

  // Truncated pixel payload.
  auto truncated = *valid;
  truncated.resize(valid->size() - 200);
  EXPECT_FALSE(ZsprLoader::LoadFromData(truncated).ok());
}

TEST(ZsprLoaderTest, OptionalDirectorySmokeTest) {
  const char* dir = std::getenv("YAZE_ZSPR_TEST_DIR");
  if (!dir || dir[0] == '\0') {
    GTEST_SKIP() << "Set YAZE_ZSPR_TEST_DIR to smoke-test local .zspr files";
  }
  std::error_code ec;
  size_t tested = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file(ec)) {
      continue;
    }
    if (entry.path().extension() != ".zspr" &&
        entry.path().extension() != ".ZSPR") {
      continue;
    }
    auto loaded = ZsprLoader::LoadFromFile(entry.path().string());
    ASSERT_TRUE(loaded.ok()) << entry.path() << ": " << loaded.status();
    EXPECT_EQ(loaded->sprite_data.size(), ZsprLoader::kExpectedSpriteDataSize)
        << entry.path();
    ++tested;
  }
  EXPECT_GT(tested, 0u);
}

}  // namespace
}  // namespace yaze::gfx
