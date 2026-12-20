// ROM-backed overworld build checks: per-phase build timing and parity
// between cached and uncached map builds. Skips unless YAZE_TEST_ROM_OOS or
// YAZE_TEST_ROM_VANILLA points at a ROM.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "rom/rom.h"
#include "util/rom_hash.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {
namespace {

std::vector<std::string> OverworldRomPaths() {
  std::vector<std::string> paths;
  for (const char* env : {"YAZE_TEST_ROM_OOS", "YAZE_TEST_ROM_VANILLA"}) {
    if (const char* path = std::getenv(env);
        path != nullptr && std::filesystem::exists(path)) {
      paths.push_back(path);
    }
  }
  return paths;
}

bool LoadOverworldTestRom(const std::string& path, Rom& rom) {
  std::ifstream file(path, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  if (!rom.LoadFromData(bytes).ok()) {
    return false;
  }
  if (rom.size() < 0x200000) {
    rom.Expand(0x200000);
  }
  return true;
}

using Clock = std::chrono::steady_clock;

double MsSince(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start)
      .count();
}

int WorldOf(int map_index) {
  if (map_index >= kSpecialWorldMapIdStart)
    return 2;
  if (map_index >= kDarkWorldMapIdStart)
    return 1;
  return 0;
}

TEST(OverworldRomBuildTest,
     SameObjectReloadAfterUnchangedSavePreservesDefinitionsAndGrids) {
  const auto paths = OverworldRomPaths();
  if (paths.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS or YAZE_TEST_ROM_VANILLA";
  }
  for (const auto& path : paths) {
    SCOPED_TRACE(path);
    Rom rom;
    ASSERT_TRUE(LoadOverworldTestRom(path, rom));
    GameData game_data;
    ASSERT_TRUE(LoadGameData(rom, game_data).ok());
    Overworld overworld(&rom, &game_data);
    OverworldGraphicsPreview preview;
    preview[0][0x3FF].fill(7);
    overworld.SetGraphicsPreview(preview);
    ASSERT_TRUE(overworld.Load(&rom).ok());
    const auto definitions = overworld.tiles16();
    const auto tile32_count = overworld.tiles32_unique().size();
    const auto map_count = overworld.overworld_maps().size();
    const auto light = overworld.GetMapTiles(0);
    const auto dark = overworld.GetMapTiles(1);
    const auto special = overworld.GetMapTiles(2);
    ASSERT_TRUE(overworld.overworld_map(0)->HasGraphicsPreview());

    // Normal Save prepares sorted unique Tile32 definitions even when the
    // unchanged-grid path retains the ROM's original definitions and indices.
    const auto packed = overworld.CreateTile32Tilemap();
    ASSERT_TRUE(packed.ok()) << packed;
    if (DetectOverworldRomProfile(rom).has_expanded_tile32) {
      ASSERT_TRUE(overworld.SaveMap32Expanded().ok());
    } else {
      ASSERT_TRUE(overworld.SaveMap32Tiles().ok());
    }
    ASSERT_TRUE(overworld.SaveOverworldMaps().ok());
    ASSERT_TRUE(overworld.Load(&rom).ok());
    EXPECT_EQ(overworld.overworld_maps().size(), map_count);
    EXPECT_EQ(overworld.tiles32_unique().size(), tile32_count);
    EXPECT_EQ(overworld.tiles16(), definitions);
    EXPECT_EQ(overworld.GetMapTiles(0), light);
    EXPECT_EQ(overworld.GetMapTiles(1), dark);
    EXPECT_EQ(overworld.GetMapTiles(2), special);
    EXPECT_TRUE(overworld.overworld_map(0)->HasGraphicsPreview());
    EXPECT_EQ(overworld.overworld_map(0)->game_data(), &game_data);
  }
}

TEST(OverworldRomBuildTest,
     RectangularAreaQuadrantsSurviveSizeChangeSaveReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to a ZSCustomOverworld v3 ROM";
  }
  Rom rom;
  ASSERT_TRUE(LoadOverworldTestRom(path, rom));
  ASSERT_TRUE(DetectOverworldRomProfile(rom).supports_area_enum);
  GameData game_data;
  ASSERT_TRUE(LoadGameData(rom, game_data).ok());
  Overworld overworld(&rom, &game_data);
  ASSERT_TRUE(overworld.Load(&rom).ok());
  // Detach the future tall child from any authored multi-screen area first.
  ASSERT_TRUE(
      overworld.ConfigureMultiAreaMap(0x38, AreaSizeEnum::SmallArea).ok());

  const auto directory =
      std::filesystem::temp_directory_path() /
      ("yaze_rectangular_area_" +
       std::to_string(Clock::now().time_since_epoch().count()));
  ASSERT_TRUE(std::filesystem::create_directory(directory));
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } cleanup{directory};

  for (auto size : {AreaSizeEnum::WideArea, AreaSizeEnum::TallArea,
                    AreaSizeEnum::SmallArea}) {
    SCOPED_TRACE(static_cast<int>(size));
    ASSERT_TRUE(overworld.ConfigureMultiAreaMap(0x30, size).ok());
    const int child = size == AreaSizeEnum::WideArea ? 0x31 : 0x38;
    const int quadrant = size == AreaSizeEnum::WideArea   ? 1
                         : size == AreaSizeEnum::TallArea ? 2
                                                          : 0;
    EXPECT_EQ(overworld.overworld_map(child)->large_index(), quadrant);
    ASSERT_TRUE(overworld.SaveLargeMaps().ok());
    const auto saved =
        directory / (std::to_string(static_cast<int>(size)) + ".sfc");
    ASSERT_TRUE(rom.SaveToFile({.filename = saved.string()}).ok());
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(saved.string()).ok());
    Overworld reloaded(&reopened, &game_data);
    ASSERT_TRUE(reloaded.Load(&reopened).ok());
    EXPECT_EQ(reloaded.overworld_map(0x30)->area_size(), size);
    EXPECT_EQ(reloaded.overworld_map(0x30)->large_index(), 0);
    EXPECT_EQ(reloaded.overworld_map(child)->large_index(), quadrant);
    EXPECT_EQ(reloaded.overworld_map(child)->area_size(), size);
    EXPECT_EQ(reloaded.overworld_map(child)->parent(),
              size == AreaSizeEnum::SmallArea ? child : 0x30);
    // A second save after loading must retain every expanded transition byte.
    const auto before = reopened.vector();
    ASSERT_TRUE(reloaded.SaveLargeMaps().ok());
    EXPECT_EQ(reopened.vector(), before);
  }
}

TEST(OverworldRomBuildTest, RetailSingleTileSaveKeepsOneMiBAndAllOtherMaps) {
  const char* path = std::getenv("YAZE_TEST_ROM_VANILLA");
  if (!path || !std::filesystem::exists(path) ||
      std::filesystem::file_size(path) != 0x100000)
    GTEST_SKIP() << "Set YAZE_TEST_ROM_VANILLA to the US retail 1 MiB ROM";
  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(path).ok());
  LoadOptions options;
  options.expand_rom = false;
  GameData data;
  ASSERT_TRUE(LoadGameData(rom, data, options).ok());
  Overworld world(&rom, &data);
  ASSERT_TRUE(world.Load(&rom).ok());
  world.set_current_world(0);
  ASSERT_NE(world.GetTile(2, 2), 1);
  const auto original = rom.vector();
  world.SetTile(2, 2, 1);
  const auto packed = world.CreateTile32Tilemap();
  ASSERT_TRUE(packed.ok()) << packed;
  ASSERT_TRUE(world.SaveMap32Tiles().ok());
  auto saved = world.SaveOverworldMaps();
  ASSERT_TRUE(saved.ok()) << saved;
  EXPECT_EQ(rom.size(), 0x100000u);
  // The stock game's hand-authored transition and loading tables are
  // independent of the compressed terrain.
  EXPECT_TRUE(std::equal(original.begin() + 0x125EC, original.begin() + 0x128C4,
                         rom.data() + 0x125EC));
  EXPECT_TRUE(std::equal(original.begin() + 0x4C635,
                         original.begin() + 0x4C635 + 160,
                         rom.data() + 0x4C635));
  Rom cold;
  ASSERT_TRUE(cold.LoadFromData(rom.vector()).ok());
  GameData fresh;
  ASSERT_TRUE(LoadGameData(cold, fresh, options).ok());
  Overworld reopened(&cold, &fresh);
  ASSERT_TRUE(reopened.Load(&cold).ok());
  EXPECT_EQ(reopened.GetTile(2, 2), 1);
  for (int i = 0; i < 3; ++i)
    EXPECT_EQ(reopened.GetMapTiles(i), world.GetMapTiles(i));
}

TEST(OverworldRomBuildTest,
     ChangedNativeTerrainNormalSaveFreshReopenPreservesAllMaps) {
  const auto paths = OverworldRomPaths();
  if (paths.empty())
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS or YAZE_TEST_ROM_VANILLA";
  for (const auto& path : paths) {
    SCOPED_TRACE(path);
    Rom rom;
    ASSERT_TRUE(rom.LoadFromFile(path).ok());
    LoadOptions options;
    options.expand_rom = false;
    GameData game_data;
    ASSERT_TRUE(LoadGameData(rom, game_data, options).ok());
    Overworld overworld(&rom, &game_data);
    ASSERT_TRUE(overworld.Load(&rom).ok());
    const auto original = rom.vector();
    std::vector<uint16_t> original_tiles;
    for (int map : {0x00, 0x40, 0x80, 0x9F}) {
      overworld.set_current_world(WorldOf(map));
      const int x = (map % 8) * 32 + 8;
      const int y = ((map % 64) / 8) * 32 + 8;
      original_tiles.push_back(overworld.GetTile(x, y));
      const auto replacement = static_cast<uint16_t>(
          (overworld.GetTile(x, y) + 1) % overworld.tiles16().size());
      overworld.SetTile(x, y, replacement);
    }
    // Retail starts with 8862 of 8864 slots used. These edits require 8865.
    // Verify the refusal before exercising four legal edits on the same image.
    if (rom.size() == 0x100000 &&
        util::CalculateCrc32(original.data(), original.size()) == 0x777aac2f) {
      const auto overflow = overworld.CreateTile32Tilemap();
      ASSERT_TRUE(absl::IsResourceExhausted(overflow)) << overflow;
      EXPECT_EQ(rom.vector(), original);
      size_t index = 0;
      for (int map : {0x00, 0x40, 0x80, 0x9F}) {
        overworld.set_current_world(WorldOf(map));
        const int x = (map % 8) * 32 + 8;
        const int y = ((map % 64) / 8) * 32 + 8;
        // Reuse a different complete 2x2 pattern from this map.
        const uint16_t original_tile = original_tiles.at(index++);
        int donor = 0;
        while (donor < 32 &&
               overworld.GetTile(x - 8 + donor, y - 8) == original_tile)
          donor += 2;
        ASSERT_LT(donor, 32);
        for (int dx = 0; dx < 2; ++dx)
          for (int dy = 0; dy < 2; ++dy)
            overworld.SetTile(
                x + dx, y + dy,
                overworld.GetTile(x - 8 + donor + dx, y - 8 + dy));
      }
    }
    const auto expected_light = overworld.GetMapTiles(0);
    const auto expected_dark = overworld.GetMapTiles(1);
    const auto expected_special = overworld.GetMapTiles(2);
    const auto packed = overworld.CreateTile32Tilemap();
    ASSERT_TRUE(packed.ok()) << packed;
    if (DetectOverworldRomProfile(rom).has_expanded_tile32)
      ASSERT_TRUE(overworld.SaveMap32Expanded().ok());
    else
      ASSERT_TRUE(overworld.SaveMap32Tiles().ok());
    const auto saved = overworld.SaveOverworldMaps();
    ASSERT_TRUE(saved.ok()) << saved;
    Rom cold;
    ASSERT_TRUE(cold.LoadFromData(rom.vector()).ok());
    GameData cold_game_data;
    ASSERT_TRUE(LoadGameData(cold, cold_game_data, options).ok());
    Overworld reopened(&cold, &cold_game_data);
    ASSERT_TRUE(reopened.Load(&cold).ok());
    EXPECT_EQ(reopened.overworld_maps().size(), 160u);
    EXPECT_EQ(reopened.GetMapTiles(0), expected_light);
    EXPECT_EQ(reopened.GetMapTiles(1), expected_dark);
    EXPECT_EQ(reopened.GetMapTiles(2), expected_special);
  }
}

// Times each build phase for every map and the Overworld::EnsureMapBuilt path
// used by the editor and render service. Prints a table; asserts only that
// every map builds.
TEST(OverworldRomBuildTest, PhaseTimingForAllMaps) {
  const auto paths = OverworldRomPaths();
  if (paths.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS or YAZE_TEST_ROM_VANILLA";
  }
  for (const auto& path : paths) {
    SCOPED_TRACE(path);
    Rom rom;
    ASSERT_TRUE(LoadOverworldTestRom(path, rom));
    GameData game_data;
    auto t0 = Clock::now();
    ASSERT_TRUE(LoadGameData(rom, game_data).ok());
    const double game_data_ms = MsSince(t0);

    Overworld overworld(&rom, &game_data);
    t0 = Clock::now();
    ASSERT_TRUE(overworld.Load(&rom).ok());
    const double load_ms = MsSince(t0);

    // Editor/render path: build every map through EnsureMapBuilt.
    t0 = Clock::now();
    for (int i = 0; i < kNumOverworldMaps; ++i) {
      ASSERT_TRUE(overworld.EnsureMapBuilt(i).ok()) << "map " << i;
    }
    const double ensure_all_ms = MsSince(t0);

    // Raw phases, no caches: run each phase directly on every map.
    double area_gfx = 0, tileset = 0, tiles16 = 0, palette = 0, overlay = 0,
           bitmap = 0;
    auto& tiles16_list = *overworld.mutable_tiles16();
    for (int i = 0; i < kNumOverworldMaps; ++i) {
      auto* map = overworld.mutable_overworld_map(i);
      map->set_game_state(0);
      auto t = Clock::now();
      map->LoadAreaGraphics();
      area_gfx += MsSince(t);
      t = Clock::now();
      ASSERT_TRUE(map->BuildTileset().ok());
      tileset += MsSince(t);
      t = Clock::now();
      ASSERT_TRUE(map->BuildTiles16Gfx(tiles16_list,
                                       static_cast<int>(tiles16_list.size()))
                      .ok());
      tiles16 += MsSince(t);
      t = Clock::now();
      ASSERT_TRUE(map->LoadPalette().ok());
      palette += MsSince(t);
      t = Clock::now();
      ASSERT_TRUE(map->LoadOverlay().ok());
      overlay += MsSince(t);
      t = Clock::now();
      ASSERT_TRUE(map->BuildBitmap(overworld.GetMapTiles(WorldOf(i))).ok());
      bitmap += MsSince(t);
    }

    std::printf(
        "[overworld-build-timing] %s\n"
        "  LoadGameData            %8.1f ms\n"
        "  Overworld::Load         %8.1f ms\n"
        "  EnsureMapBuilt x%d     %8.1f ms (%.2f ms/map)\n"
        "  raw phases x%d: area_gfx %.1f | tileset %.1f | tiles16 %.1f | "
        "palette %.1f | overlay %.1f | bitmap %.1f ms\n",
        path.c_str(), game_data_ms, load_ms, kNumOverworldMaps, ensure_all_ms,
        ensure_all_ms / kNumOverworldMaps, kNumOverworldMaps, area_gfx, tileset,
        tiles16, palette, overlay, bitmap);
  }
}

// Background overlays (sky/lava) only cover backdrop pixels; front overlays
// (fog, rain, canopy) may cover anything. Every area whose parent has an
// overlay id produces a non-empty layer.
TEST(OverworldRomBuildTest, SubscreenOverlayLayersFollowGameLayering) {
  const auto paths = OverworldRomPaths();
  if (paths.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS or YAZE_TEST_ROM_VANILLA";
  }
  for (const auto& path : paths) {
    SCOPED_TRACE(path);
    Rom rom;
    ASSERT_TRUE(LoadOverworldTestRom(path, rom));
    GameData game_data;
    ASSERT_TRUE(LoadGameData(rom, game_data).ok());
    Overworld overworld(&rom, &game_data);
    ASSERT_TRUE(overworld.Load(&rom).ok());
    int areas_with_overlay = 0;
    for (int i = 0; i < 0x80; ++i) {
      SCOPED_TRACE(i);
      auto layer = overworld.BuildSubscreenOverlayLayer(i);
      ASSERT_TRUE(layer.ok()) << layer.status();
      const auto* map = overworld.overworld_map(i);
      const auto* parent = overworld.overworld_map(map->parent());
      // Children follow the parent's overlay id.
      EXPECT_EQ(layer->overlay_id, parent->render_subscreen_overlay());
      if (layer->overlay_screen < 0) {
        continue;
      }
      ++areas_with_overlay;
      const auto& base = map->bitmap_data();
      ASSERT_EQ(layer->pixels.size(), base.size());
      int covered = 0;
      for (size_t p = 0; p < base.size(); ++p) {
        if (layer->pixels[p] == 0)
          continue;
        ++covered;
        EXPECT_FALSE(IsOverworldBackdropPixel(layer->pixels[p]));
        if (layer->background) {
          ASSERT_TRUE(IsOverworldBackdropPixel(base[p])) << "pixel " << p;
        }
      }
      if (!layer->background) {
        EXPECT_GT(covered, 0);
      }
    }
    EXPECT_GT(areas_with_overlay, 0);
  }
}

// Maps built through the shared tileset cache (EnsureMapBuilt) must match a
// from-scratch build pixel for pixel, and the cache must actually share.
TEST(OverworldRomBuildTest, CachedBuildsMatchUncachedBuilds) {
  const auto paths = OverworldRomPaths();
  if (paths.empty()) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS or YAZE_TEST_ROM_VANILLA";
  }
  for (const auto& path : paths) {
    SCOPED_TRACE(path);
    Rom rom;
    ASSERT_TRUE(LoadOverworldTestRom(path, rom));
    GameData game_data;
    ASSERT_TRUE(LoadGameData(rom, game_data).ok());
    Overworld overworld(&rom, &game_data);
    ASSERT_TRUE(overworld.Load(&rom).ok());
    auto& tiles16 = *overworld.mutable_tiles16();
    for (int i = 0; i < kNumOverworldMaps; ++i) {
      SCOPED_TRACE(i);
      ASSERT_TRUE(overworld.EnsureMapBuilt(i).ok());
      auto* map = overworld.mutable_overworld_map(i);
      const std::vector<uint8_t> cached_pixels = map->bitmap_data();
      const std::vector<uint8_t> cached_blockset =
          map->current_tile16_blockset();
      ASSERT_TRUE(map->BuildTileset().ok());
      ASSERT_TRUE(
          map->BuildTiles16Gfx(tiles16, static_cast<int>(tiles16.size())).ok());
      ASSERT_TRUE(map->BuildBitmap(overworld.GetMapTiles(WorldOf(i))).ok());
      ASSERT_EQ(cached_blockset, map->current_tile16_blockset());
      ASSERT_EQ(cached_pixels, map->bitmap_data());
    }
    const size_t entries = overworld.tileset_cache_size();
    EXPECT_GT(entries, 0u);
    std::printf("[overworld-build-timing] %s: %zu shared tileset entries\n",
                path.c_str(), entries);

    // Sheet invalidation drops only entries that load the sheet.
    const auto key = overworld.overworld_map(0)->tileset_key();
    overworld.InvalidateTilesetCacheForSheet(key[0]);
    EXPECT_LT(overworld.tileset_cache_size(), entries);
    overworld.ClearGraphicsConfigCache();
    EXPECT_EQ(overworld.tileset_cache_size(), 0u);
  }
}

}  // namespace
}  // namespace yaze::zelda3
