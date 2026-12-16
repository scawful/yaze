#include "zelda3/sprite/sprite_preview_export.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

#include "gtest/gtest.h"
#include "util/indexed_png.h"
#include "yaze_test_paths.h"
#include "zelda3/game_data.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze::zelda3 {
namespace {

constexpr int kGraphicsBufferSize = 0x10000;

int GraphicsIndexForTilePixel(int tile_id, int px, int py) {
  return (tile_id / 16) * 1024 + py * 128 + (tile_id % 16) * 8 + px;
}

// Must match color() in the script that wrote the golden PNG.
SpriteCgram TestCgram() {
  SpriteCgram cgram{};
  for (int i = 0; i < 256; ++i) {
    cgram[i] =
        SDL_Color{static_cast<uint8_t>(i), static_cast<uint8_t>((i * 3) & 0xFF),
                  static_cast<uint8_t>(255 - i), 255};
  }
  return cgram;
}

// Oracle Puffstool frame 0 sheet: the same synthetic tiles the dungeon
// preview test uses, with one marker pixel per 8px row band.
std::vector<uint8_t> PuffstoolGraphics() {
  std::vector<uint8_t> graphics(kGraphicsBufferSize, 0);
  for (int tile : {0x3C0, 0x3C1, 0x3D0, 0x3D1, 0x3E0, 0x3E1}) {
    for (int py = 0; py < 8; ++py) {
      for (int px = 0; px < 8; ++px) {
        graphics[GraphicsIndexForTilePixel(tile, px, py)] = 1;
      }
    }
  }
  graphics[GraphicsIndexForTilePixel(0x3C0, 0, 0)] = 2;
  graphics[GraphicsIndexForTilePixel(0x3D0, 0, 0)] = 3;
  graphics[GraphicsIndexForTilePixel(0x3E0, 0, 0)] = 4;
  return graphics;
}

TEST(SpritePreviewExportTest, CropsToOpaquePixelsAndKeepsRoomAnchor) {
  std::vector<uint8_t> graphics(kGraphicsBufferSize, 0);
  // Sprite 0x00 draws its 16x16 from tile 512 + 4 + 28 * 16 at the anchor.
  const int tile_id = 512 + 4 + 28 * 16;
  graphics[GraphicsIndexForTilePixel(tile_id, 0, 0)] = 3;
  graphics[GraphicsIndexForTilePixel(tile_id + 1, 7, 0)] = 4;

  const Sprite sprite(0x00, 14, 20, 0, 0);
  const auto image = RenderSpritePreview(sprite, graphics);
  ASSERT_EQ(image.status, SpritePreviewStatus::kOk) << image.reason;
  EXPECT_EQ(image.source, "vanilla_draw");
  EXPECT_EQ(image.width, 16);
  EXPECT_EQ(image.height, 1);
  EXPECT_EQ(image.offset_x, 0);
  EXPECT_EQ(image.offset_y, 0);
  ASSERT_EQ(image.indices.size(), 16u);
  EXPECT_EQ(image.indices[0], 195);
  EXPECT_EQ(image.indices[15], 196);
  EXPECT_EQ(image.indices[1], 0);
  // The caller's sprite keeps its own (empty) preview and position.
  EXPECT_TRUE(sprite.preview_graphics()->empty());
  EXPECT_EQ(sprite.x(), 14);
}

TEST(SpritePreviewExportTest, ReportsSpritesWithoutAPreviewRoutine) {
  const std::vector<uint8_t> graphics(kGraphicsBufferSize, 1);
  // 0xFF has no entry in Sprite::Draw(); it falls back to the generic tile.
  const auto image = RenderSpritePreview(Sprite(0xFF, 0, 0, 0, 0), graphics);
  EXPECT_EQ(image.status, SpritePreviewStatus::kPlaceholder);
  EXPECT_STREQ(SpritePreviewStatusName(image.status), "placeholder");
  EXPECT_FALSE(image.reason.empty());
  EXPECT_TRUE(image.indices.empty());

  // A known routine must not inherit the flag from an earlier render.
  const auto known = RenderSpritePreview(Sprite(0x00, 0, 0, 0, 0), graphics);
  EXPECT_EQ(known.status, SpritePreviewStatus::kOk);
}

TEST(SpritePreviewExportTest, BlankSheetsAreEmptyNotSkipped) {
  const std::vector<uint8_t> graphics(kGraphicsBufferSize, 0);
  const auto image = RenderSpritePreview(Sprite(0x00, 0, 0, 0, 0), graphics);
  EXPECT_EQ(image.status, SpritePreviewStatus::kEmpty);
  EXPECT_STREQ(SpritePreviewStatusName(image.status), "empty");
  EXPECT_FALSE(image.reason.empty());
}

TEST(SpritePreviewExportTest, OverlordsAreReportedAsSpawners) {
  const std::vector<uint8_t> graphics(kGraphicsBufferSize, 1);
  const Sprite overlord(0x05, 0, 0, 0x07, 0);
  ASSERT_TRUE(overlord.IsOverlord());
  const auto image = RenderSpritePreview(overlord, graphics);
  EXPECT_EQ(image.status, SpritePreviewStatus::kOverlord);
  EXPECT_STREQ(SpritePreviewStatusName(image.status), "overlord");
}

TEST(SpritePreviewExportTest, OracleLayoutWithoutItsObjPageIsMissingResource) {
  const std::vector<uint8_t> graphics(kGraphicsBufferSize, 1);
  const auto* layout =
      SpriteOamRegistry::GetPreviewOverride(0x88, "Oracle of Secrets");
  ASSERT_NE(layout, nullptr);
  ASSERT_NE(layout->graphics_resource, nullptr);
  const auto image =
      RenderSpritePreview(Sprite(0x88, 0, 0, 0, 0), graphics, layout, {});
  EXPECT_EQ(image.status, SpritePreviewStatus::kMissingResource);
  EXPECT_NE(image.reason.find(layout->graphics_resource), std::string::npos);
}

TEST(SpritePreviewExportTest, ZoraBabyUsesLoadedFollowerBlocksInBothRooms) {
  constexpr auto kOracle = "Oracle of Secrets";
  const auto* layout =
      SpriteOamRegistry::GetDungeonPreviewOverride(0x39, kOracle);
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->graphics_sheet, 0xCC);
  auto data = std::make_unique<GameData>();
  data->graphics_buffer.resize(0xCD * GraphicsSheetStore::kSheetBytes);
  std::array<uint8_t, GraphicsSheetStore::kSheetBytes> sheet{};
  sheet[0] = 1;                   // top left of the head
  sheet[8 * 128] = 2;             // head in front of the body
  sheet[80] = sheet[81] = 3;      // body visible beside the overlap
  sheet[15 * 128 + 80 + 15] = 4;  // bottom right of the body
  ASSERT_TRUE(data->sheet_store.WriteSheet(0xCC, sheet).ok());
  SpritePreviewResourceCache resources;
  resources.SetContext("project.yaze", "", kOracle);
  const auto pixels = resources.GetGraphics(layout, data.get());
  ASSERT_EQ(pixels.size(), sheet.size());

  const std::vector<uint8_t> room(kGraphicsBufferSize, 7);
  for (const auto& sprite :
       {Sprite(0x39, 14, 24, 0, 0), Sprite(0x39, 19, 5, 0, 0)}) {
    const auto image = RenderSpritePreview(sprite, room, layout, pixels);
    ASSERT_EQ(image.status, SpritePreviewStatus::kOk) << image.reason;
    EXPECT_EQ(image.source, "oam_layout:Zora Baby");
    EXPECT_EQ(image.offset_x, 0);
    EXPECT_EQ(image.offset_y, -8);
    ASSERT_EQ(image.width, 16);
    ASSERT_EQ(image.height, 24);
    EXPECT_EQ(image.indices.front(), 0xA1);
    EXPECT_EQ(image.indices[8 * 16], 0xA2);
    EXPECT_EQ(image.indices[8 * 16 + 1], 0xA3);
    EXPECT_EQ(image.indices[8 * 16 + 2], 0);
    EXPECT_EQ(image.indices.back(), 0xA4);
  }
  EXPECT_EQ(data->graphics_buffer[0xCC * GraphicsSheetStore::kSheetBytes], 1);
  EXPECT_EQ(room, std::vector<uint8_t>(kGraphicsBufferSize, 7));
}

TEST(SpritePreviewExportTest, ZoraBabyMissingSheetNeverUsesTheRoomNpc) {
  constexpr auto kOracle = "Oracle of Secrets";
  const auto* layout =
      SpriteOamRegistry::GetDungeonPreviewOverride(0x39, kOracle);
  ASSERT_NE(layout, nullptr);
  SpritePreviewResourceCache resources;
  resources.SetContext("project.yaze", "", kOracle);
  auto data = std::make_unique<GameData>();
  data->graphics_buffer.resize(0xCD * GraphicsSheetStore::kSheetBytes - 1, 3);
  EXPECT_TRUE(resources.GetGraphics(layout, data.get()).empty());
  data->graphics_buffer.push_back(3);
  data->unclaimed_gfx_sheets.insert(0xCC);
  EXPECT_TRUE(resources.GetGraphics(layout, data.get()).empty());
  data->unclaimed_gfx_sheets.clear();
  resources.SetContext("other.yaze", "", "Other Hack");
  EXPECT_TRUE(resources.GetGraphics(layout, data.get()).empty());

  const std::vector<uint8_t> room(kGraphicsBufferSize, 1);
  Sprite sprite(0x39, 14, 24, 0, 0);
  sprite.RenderPreviewGraphics(room);
  ASSERT_FALSE(sprite.preview_graphics()->empty());
  sprite.RenderPreviewGraphics(room, layout, {});
  EXPECT_TRUE(sprite.preview_graphics()->empty());
  for (const auto bytes : {0, 4095, 4097}) {
    const auto image = RenderSpritePreview(sprite, room, layout,
                                           std::vector<uint8_t>(bytes, 1));
    EXPECT_EQ(image.status, SpritePreviewStatus::kMissingResource);
    EXPECT_NE(image.reason.find("$CC"), std::string::npos);
    EXPECT_TRUE(image.indices.empty());
  }
}

TEST(SpritePreviewExportTest, ZoraBabyOverrideIsOracleDungeonOnly) {
  constexpr auto kOracle = "Oracle of Secrets";
  EXPECT_EQ(SpriteOamRegistry::GetPreviewOverride(0x39, kOracle), nullptr);
  EXPECT_EQ(SpriteOamRegistry::GetLayout(0x39), nullptr);
  EXPECT_EQ(SpriteOamRegistry::GetDungeonPreviewOverride(0x39, ""), nullptr);
  EXPECT_EQ(SpriteOamRegistry::GetDungeonPreviewOverride(0x39, "Other Oracle"),
            nullptr);
  EXPECT_NE(
      SpriteOamRegistry::GetDungeonPreviewOverride(0x39, "oracle of secrets"),
      nullptr);
  for (int id = 0; id < 256; ++id) {
    if (id != 0x39) {
      EXPECT_EQ(SpriteOamRegistry::GetDungeonPreviewOverride(id, kOracle),
                SpriteOamRegistry::GetPreviewOverride(id, kOracle));
    }
  }
}

TEST(SpritePreviewExportTest, EncodeRefusesUnrenderedPreviews) {
  SpritePreviewImage image;
  image.status = SpritePreviewStatus::kPlaceholder;
  EXPECT_FALSE(EncodeSpritePreviewPng(image, TestCgram()).ok());
}

TEST(SpritePreviewExportTest, DigestTracksPixelsAnchorAndUsedColorsOnly) {
  const auto graphics = PuffstoolGraphics();
  const auto* layout =
      SpriteOamRegistry::GetPreviewOverride(0xB1, "Oracle of Secrets");
  const auto image =
      RenderSpritePreview(Sprite(0xB1, 11, 18, 0, 0), graphics, layout);
  ASSERT_EQ(image.status, SpritePreviewStatus::kOk);
  auto cgram = TestCgram();
  const std::string digest = SpritePreviewDigest(image, cgram);
  EXPECT_EQ(digest.size(), 16u);

  cgram[0x20] = SDL_Color{1, 2, 3, 255};  // unused by the image
  EXPECT_EQ(SpritePreviewDigest(image, cgram), digest);
  cgram[0x91] = SDL_Color{1, 2, 3, 255};  // used by the image
  EXPECT_NE(SpritePreviewDigest(image, cgram), digest);

  auto moved = image;
  moved.offset_y += 1;
  EXPECT_NE(SpritePreviewDigest(moved, TestCgram()), digest);
}

// Golden: the Oracle Puffstool OAM-layout preview as the exported PNG. The
// golden file was written by an independent script from the expected pixels,
// so this checks the renderer, crop/anchor and encoder together.
TEST(SpritePreviewExportTest, PuffstoolMatchesGoldenPng) {
  const auto graphics = PuffstoolGraphics();
  const auto* layout =
      SpriteOamRegistry::GetPreviewOverride(0xB1, "Oracle of Secrets");
  ASSERT_NE(layout, nullptr);
  const auto image =
      RenderSpritePreview(Sprite(0xB1, 11, 18, 0, 0), graphics, layout);
  ASSERT_EQ(image.status, SpritePreviewStatus::kOk) << image.reason;
  EXPECT_EQ(image.source, std::string("oam_layout:") + layout->name);
  EXPECT_EQ(image.offset_x, 0);
  EXPECT_EQ(image.offset_y, -8);

  const auto encoded = EncodeSpritePreviewPng(image, TestCgram());
  ASSERT_TRUE(encoded.ok()) << encoded.status();
  const auto actual = util::DecodePng(*encoded);
  ASSERT_TRUE(actual.ok()) << actual.status();

  const auto golden_path = std::filesystem::path(YAZE_TEST_FIXTURE_DIR) /
                           "sprite_render" / "puffstool_oracle_layout.png";
  const auto golden_bytes = util::ReadBinaryFile(golden_path.string());
  ASSERT_TRUE(golden_bytes.ok()) << golden_bytes.status();
  const auto golden = util::DecodePng(*golden_bytes);
  ASSERT_TRUE(golden.ok()) << golden.status();

  ASSERT_TRUE(actual->indexed);
  ASSERT_TRUE(golden->indexed);
  EXPECT_EQ(actual->width, golden->width);
  EXPECT_EQ(actual->height, golden->height);
  EXPECT_EQ(actual->indices, golden->indices);
  EXPECT_EQ(actual->palette, golden->palette);
}

}  // namespace
}  // namespace yaze::zelda3
