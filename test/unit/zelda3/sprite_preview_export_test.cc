#include "zelda3/sprite/sprite_preview_export.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "util/indexed_png.h"
#include "yaze_test_paths.h"
#include "zelda3/game_data.h"
#include "zelda3/sprite/sprite.h"
#include "zelda3/sprite/sprite_oam_tables.h"
#include "zelda3/sprite/sprite_preview_layouts.h"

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

// Two overlapping 16x16 entries that read the room's own tiles. The golden PNG
// was drawn from this pose, so it stays fixed here instead of following the
// project's current Puffstool.
const SpriteOamLayout& OverlappingPuffstool() {
  static const SpriteOamLayout layout{
      .sprite_id = 0xB1,
      .name = "Puffstool",
      .tiles = {{0, 0, 0x1D0, 1, true, false, false},
                {0, -8, 0x1C0, 1, true, false, false}}};
  return layout;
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
  // Vanilla $39 is the locksmith, a different actor.
  const auto* vanilla = SpriteOamRegistry::GetLayout(0x39);
  ASSERT_NE(vanilla, nullptr);
  EXPECT_NE(vanilla,
            SpriteOamRegistry::GetDungeonPreviewOverride(0x39, kOracle));
  EXPECT_EQ(SpriteOamRegistry::GetDungeonPreviewOverride(0x39, ""), nullptr);
  EXPECT_EQ(SpriteOamRegistry::GetDungeonPreviewOverride(0x39, "Other Oracle"),
            nullptr);
  EXPECT_NE(
      SpriteOamRegistry::GetDungeonPreviewOverride(0x39, "oracle of secrets"),
      nullptr);
}

TEST(SpritePreviewExportTest, OracleArtFollowsSubtypeAndPlace) {
  constexpr auto kOracle = "Oracle of Secrets";
  const auto find = [&](uint8_t id, const SpritePreviewPlacement& placement) {
    return SpriteOamRegistry::GetProjectPreview(id, kOracle, placement);
  };
  constexpr auto kDungeon = SpritePreviewScope::kDungeon;
  const auto* plain = find(0xB1, {kDungeon, 0, 0x04A});
  const auto* spore = find(0xB1, {kDungeon, 1, 0x04A});
  ASSERT_NE(plain, nullptr);
  ASSERT_NE(spore, nullptr);
  EXPECT_STREQ(plain->name, "Puffstool");
  EXPECT_STREQ(spore->name, "Puffstool Spore");
  // A subtype nobody drew says so instead of borrowing another form.
  const auto* unknown = find(0xB1, {kDungeon, 0x1F, 0x04A});
  ASSERT_NE(unknown, nullptr);
  EXPECT_NE(unknown->unavailable_reason, nullptr);
  // The overworld stores no subtype, so it shows the first form.
  EXPECT_EQ(find(0xB1, SpritePreviewScope::kOverworld), plain);

  const auto* boss = find(0x88, {kDungeon, 0, 0x5A});
  const auto* elsewhere = find(0x88, {kDungeon, 0, 0x8C});
  ASSERT_NE(boss, nullptr);
  ASSERT_NE(elsewhere, nullptr);
  EXPECT_STREQ(boss->name, "Manhandla (D1 Boss)");
  EXPECT_STREQ(elsewhere->name, "Manhandla (Abyss)");
  EXPECT_EQ(SpriteOamRegistry::GetProjectPreview(0x88, "", {kDungeon, 0, 0x5A}),
            nullptr);
}

TEST(SpritePreviewExportTest, DarknutUsesTheArtUploadedForEachPlacement) {
  constexpr auto dungeon = SpritePreviewScope::kDungeon;
  constexpr auto overworld = SpritePreviewScope::kOverworld;
  const auto knight = [](const SpritePreviewPlacement& placement) {
    return SpriteOamRegistry::ResolvePreviewLayout(0x1D, "Oracle of Secrets",
                                                   placement);
  };
  const auto* field = knight({overworld, std::nullopt, 0x4B});
  ASSERT_NE(field, nullptr);
  EXPECT_EQ(knight({dungeon, 0, 0x00C}), field);
  EXPECT_EQ(knight({overworld, std::nullopt, 0x6D}), field);
  const auto* wings = knight({dungeon, 0, 0x07C});
  EXPECT_EQ(knight({dungeon, 0, 0x08C}), wings);
  const auto check = [](const SpriteOamLayout* pose, int slot, int offset,
                        const char* file) {
    ASSERT_NE(pose, nullptr);
    ASSERT_EQ(pose->tiles.size(), 1u);
    EXPECT_EQ(pose->tiles[0].tile_id, slot + offset);
    EXPECT_EQ(pose->tiles[0].palette, 1);
    ASSERT_EQ(pose->uploads.size(), 1u);
    EXPECT_EQ(pose->uploads[0].tile, slot);
    EXPECT_EQ(pose->uploads[0].count, 64);
    EXPECT_EQ(std::filesystem::path(pose->ArtName()).filename(), file);
  };
  check(field, 0x1C0, 0x26, "sheet_8e.lz2");
  check(knight({dungeon, 0, 0x06D}), 0x1C0, 0x0C, "fortress_pair.lz2");
  check(wings, 0x180, 0x0C, "fortress_pair.lz2");

  // The Shrine uses a light-world knight with a sword, even where the
  // general room classifier would have selected the one-tile Abyss pose.
  const auto* shrine = knight({dungeon, 0, 0x084});
  ASSERT_NE(shrine, nullptr);
  for (int room : {0x73, 0x75, 0x76, 0x83, 0x85, 0x86})
    EXPECT_EQ(knight({dungeon, 0, room}), shrine);
  ASSERT_EQ(shrine->tiles.size(), 3u);
  EXPECT_EQ(shrine->tiles[2].palette, 4);
  EXPECT_EQ(shrine->UploadBytes(), 22 * 32u);
  const auto* castle = knight({dungeon, 0, 0x057});
  ASSERT_NE(castle, nullptr);
  EXPECT_STREQ(castle->name, "Castle Darknut");
  const std::vector<uint8_t> stale(kGraphicsBufferSize, 1);
  for (const auto* pose : {field, wings, shrine}) {
    const auto image =
        RenderSpritePreview(Sprite(0x1D, 0, 0, 0, 0), stale, pose);
    EXPECT_EQ(image.status, SpritePreviewStatus::kMissingResource);
  }
}

TEST(SpritePreviewExportTest, OracleRoomsChangeSharedActors) {
  constexpr auto kDungeon = SpritePreviewScope::kDungeon;
  const auto name = [](uint8_t id, uint8_t subtype, uint16_t room) {
    const auto* layout = SpriteOamRegistry::ResolvePreviewLayout(
        id, "Oracle of Secrets", {kDungeon, subtype, room});
    return std::string(layout ? layout->name : "none");
  };
  const auto palette = [](uint8_t id, uint16_t room) {
    return int{SpriteOamRegistry::ResolvePreviewLayout(id, "Oracle of Secrets",
                                                       {kDungeon, 0, room})
                   ->tiles.front()
                   .palette};
  };
  EXPECT_EQ(name(0xB7, 0, 0xBB), "Blind's maiden");
  EXPECT_NE(name(0xB7, 0, 0xBC), "Blind's maiden");
  EXPECT_EQ(name(0x83, 0, 0x10C), "Green Mimic");
  EXPECT_EQ(name(0x84, 0, 0x10C), "Red Mimic");
  EXPECT_NE(name(0x83, 0, 0x4C), "Green Mimic");
  // Every goron in a D6 crew room is the plain one, whatever its subtype.
  EXPECT_EQ(name(0xF2, 6, 0xB9), name(0xF2, 0, 0xB9));
  EXPECT_NE(name(0xF2, 6, 0xBA), name(0xF2, 0, 0xB9));
  // The game colours pull switches by room.
  EXPECT_EQ(palette(0x04, 0xCE), 6);
  EXPECT_EQ(palette(0x04, 0x25), 0);
  EXPECT_EQ(palette(0x06, 0x3F), 6);
  EXPECT_EQ(name(0x61, 0, 0x91), "Beamos (Sky)");
  EXPECT_NE(name(0x61, 0, 0x90), "Beamos (Sky)");
}

// Rooms $05C and $0B1 list sprite sets without the Leever and Slime sheets, so
// a pose read from the room's own sheets drew part of another sprite there.
TEST(SpritePreviewExportTest, OracleActorsKeepTheirSheetInEveryRoom) {
  constexpr auto kOverworld = SpritePreviewScope::kOverworld;
  constexpr auto kDungeon = SpritePreviewScope::kDungeon;
  const auto resolve = [](uint8_t id, const SpritePreviewPlacement& placement) {
    return SpriteOamRegistry::ResolvePreviewLayout(id, "Oracle of Secrets",
                                                   placement);
  };
  struct Case {
    uint8_t id;
    SpritePreviewPlacement placement;
    uint16_t sheet;
  };
  const Case cases[] = {
      {0x07, {kDungeon, 1, 0x119}, 0xBF},  {0x07, {kOverworld, 0, 0x17}, 0xBF},
      {0x0A, {kOverworld, 0, 0x40}, 0xB5}, {0x18, {kDungeon, 0, 0x06F}, 0x91},
      {0x1E, {kDungeon, 0, 0x08A}, 0xC5},  {0x41, {kOverworld, 0, 0x30}, 0xBC},
      {0x42, {kOverworld, 0, 0x30}, 0xBC}, {0x59, {kOverworld, 0, 0x2A}, 0xB5},
      {0x5A, {kOverworld, 0, 0x29}, 0xB5}, {0x5B, {kDungeon, 0, 0x00C}, 0x92},
      {0x5C, {kDungeon, 0, 0x00C}, 0x92},  {0x6D, {kDungeon, 0, 0x0AB}, 0x8F},
      {0x6F, {kDungeon, 0, 0x0E9}, 0x8F},  {0x71, {kDungeon, 0, 0x05C}, 0x8E},
      {0x8A, {kDungeon, 0, 0x13D}, 0xC5},  {0x8F, {kDungeon, 0, 0x0B1}, 0x93},
      {0xA4, {kDungeon, 0, 0x08A}, 0x82},  {0xAE, {kOverworld, 0, 0x35}, 0x84},
      {0xAE, {kOverworld, 0, 0x75}, 0x8C}, {0xAF, {kDungeon, 0, 0x095}, 0x82},
      {0xC9, {kOverworld, 0, 0x07}, 0x83},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(::testing::Message() << "sprite " << int{test.id} << " place "
                                      << *test.placement.location);
    const auto* layout = resolve(test.id, test.placement);
    ASSERT_NE(layout, nullptr);
    ASSERT_TRUE(layout->graphics_sheet.has_value());
    EXPECT_EQ(*layout->graphics_sheet, test.sheet);
    for (const auto& tile : layout->tiles) {
      EXPECT_LT(tile.tile_id, 0x40);
    }
  }

  // Dungeon ID $16 is the whole Zora Temple, not room $016.
  for (const uint16_t room : {0x016, 0x034, 0x035}) {
    const auto* urchin = resolve(0xAE, {kDungeon, 0, room});
    ASSERT_NE(urchin, nullptr);
    EXPECT_STREQ(urchin->name, "Sea Urchin (Zora Temple)");
    EXPECT_FALSE(urchin->uploads.empty());
  }
  // Bean soil and the vendor share an ID.
  EXPECT_STREQ(resolve(0x07, {kOverworld, 0, 0x2D})->name,
               "Magic Bean flower (grown)");
  EXPECT_STREQ(resolve(0x07, {kOverworld, 0, 0x17})->name, "Bean Vendor");

  // Actors with real room-by-room art still follow the room's sheets.
  EXPECT_FALSE(resolve(0x04, {kDungeon, 0, 0x04})->graphics_sheet.has_value());
  EXPECT_FALSE(
      resolve(0x41, {kOverworld, 0, 0x1B})->graphics_sheet.has_value());
  EXPECT_FALSE(
      resolve(0x5A, {kOverworld, 0, 0x40})->graphics_sheet.has_value());
}

TEST(SpritePreviewExportTest, OraclePicksCrowdLooksFromWhereTheyStand) {
  constexpr auto kOverworld = SpritePreviewScope::kOverworld;
  constexpr auto kDungeon = SpritePreviewScope::kDungeon;
  EXPECT_EQ(OracleLookAt(0x2F, kOverworld, 0x86, 9, 11), 7);
  EXPECT_EQ(OracleLookAt(0x2F, kOverworld, 0x8D, 3, 3), 4);
  EXPECT_EQ(OracleLookAt(0x2F, kOverworld, 0x86, 33, 34), 3);
  EXPECT_EQ(OracleLookAt(0x2F, kDungeon, 0x129, 9, 11), std::nullopt);
  EXPECT_EQ(OracleLookAt(0x3E, kDungeon, 0xF7, 5, 18), 1);
  EXPECT_EQ(OracleLookAt(0x3E, kOverworld, 0x84, 1, 1), 2);
  EXPECT_EQ(OracleLookAt(0xF2, kOverworld, 0x36, 13, 39), 3);
  EXPECT_EQ(OracleLookAt(0xF2, kOverworld, 0xB0, 46, 39), 0);
  EXPECT_EQ(OracleLookAt(0xF2, kOverworld, 0xB2, 13, 39), std::nullopt);
  EXPECT_EQ(OracleLookAt(0xF1, kOverworld, 0x40, 2, 0), 1);
  EXPECT_EQ(OracleLookAt(0xF1, kOverworld, 0x40, 6, 0), 1);
  EXPECT_EQ(OracleLookAt(0xF1, kOverworld, 0x40, 8, 8), 0);
  EXPECT_EQ(OracleLookAt(0xB8, kOverworld, 0xA0, 45, 19), 0x09);
  EXPECT_EQ(OracleLookAt(0xB8, kOverworld, 0xA0, 1, 1), std::nullopt);
  EXPECT_EQ(OracleLookAt(0x08, kOverworld, 0x36, 13, 39), std::nullopt);

  const auto find = [](const SpritePreviewPlacement& placement, uint8_t id) {
    return SpriteOamRegistry::GetProjectPreview(id, "Oracle of Secrets",
                                                placement);
  };
  const auto* chief =
      find({kOverworld, std::nullopt, 0xB3, std::pair{31, 49}}, 0xBB);
  const auto* trader =
      find({kOverworld, std::nullopt, 0xB3, std::pair{36, 48}}, 0xBB);
  ASSERT_NE(chief, nullptr);
  ASSERT_NE(trader, nullptr);
  EXPECT_STREQ(chief->name, "Crescent thief chief");
  EXPECT_STREQ(trader->name, "Crescent shield trader");
  // A subtype the room sets wins over the spot.
  EXPECT_EQ(find({kDungeon, 2, 0xF7, std::pair{5, 18}}, 0x3E),
            find({kDungeon, 2, 0xF7}, 0x3E));
  EXPECT_EQ(find({kDungeon, 0, 0xF7, std::pair{5, 18}}, 0x3E),
            find({kDungeon, 1, 0xF7}, 0x3E));
}

TEST(SpritePreviewExportTest, PreviewPosesNameUsableTilesAndFiles) {
  const auto check = [](const SpriteOamLayout& layout) {
    if (layout.unavailable_reason) {
      EXPECT_TRUE(layout.tiles.empty()) << layout.name;
      return;
    }
    EXPECT_FALSE(layout.tiles.empty()) << layout.name;
    for (const auto& tile : layout.tiles) {
      EXPECT_LT(tile.tile_id, 0x200) << layout.name;
      EXPECT_LT(tile.palette, 8) << layout.name;
    }
    for (const auto& upload : layout.uploads) {
      EXPECT_STRNE(upload.path, "") << layout.name;
      EXPECT_GT(upload.count, 0) << layout.name;
      EXPECT_LE(upload.tile + upload.count, 0x200) << layout.name;
    }
  };
  for (const auto& layout : VanillaPreviewLayouts())
    check(layout);
  for (const auto& preview : OraclePreviewLayouts())
    check(preview.layout);
}

TEST(SpritePreviewExportTest, UnavailablePosesSayWhyAndAreNotRealLayouts) {
  const std::vector<uint8_t> graphics(kGraphicsBufferSize, 1);
  int unavailable = 0;
  for (int id = 0; id < 256; ++id) {
    const auto* layout = SpriteOamRegistry::ResolvePreviewLayout(
        id, "", SpritePreviewScope::kAny);
    if (!layout || !layout->unavailable_reason)
      continue;
    ++unavailable;
    EXPECT_TRUE(layout->tiles.empty()) << id;
    EXPECT_EQ(SpriteOamRegistry::GetLayout(id), nullptr) << id;
    const auto image =
        RenderSpritePreview(Sprite(id, 0, 0, 0, 0), graphics, layout);
    EXPECT_EQ(image.status, SpritePreviewStatus::kPlaceholder) << id;
    EXPECT_EQ(image.reason, layout->unavailable_reason) << id;
  }
  EXPECT_GT(unavailable, 0);
  for (const auto* layout : SpriteOamRegistry::GetAllLayouts()) {
    EXPECT_EQ(layout->unavailable_reason, nullptr) << layout->name;
    EXPECT_FALSE(layout->tiles.empty()) << layout->name;
  }
}

TEST(SpritePreviewExportTest, EncodeRefusesUnrenderedPreviews) {
  SpritePreviewImage image;
  image.status = SpritePreviewStatus::kPlaceholder;
  EXPECT_FALSE(EncodeSpritePreviewPng(image, TestCgram()).ok());
}

TEST(SpritePreviewExportTest, DigestTracksPixelsAnchorAndUsedColorsOnly) {
  const auto graphics = PuffstoolGraphics();
  const auto* layout = &OverlappingPuffstool();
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
  const auto* layout = &OverlappingPuffstool();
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
