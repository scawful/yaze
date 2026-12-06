#ifndef YAZE_TEST_UNIT_ZELDA3_DUNGEON_OBJECT_DRAWER_REGISTRY_REPLAY_TEST_SUPPORT_H_
#define YAZE_TEST_UNIT_ZELDA3_DUNGEON_OBJECT_DRAWER_REGISTRY_REPLAY_TEST_SUPPORT_H_

// Synthetic replay tests for ObjectDrawer draw routines.
//
// IMPORTANT — test tier / what this file does NOT prove:
//   These tests inject sequential dummy tile IDs (0, 1, 2, …) and assert the
//   drawer emits tiles at the coordinates/index slots the *current* C++
//   implementation expects. They are regression guards against accidental drift
//   in our own code, NOT independent proof of 1:1 visual parity with ALTTP.
//
// Stronger parity evidence lives elsewhere:
//   - room_object_rom_parity_test.cc — parser bytes + drawer placement using
//     real ROM tile words (skips without YAZE_TEST_ROM_VANILLA).
//   - dungeon_room_regression_fixtures_test.cc — Mesen2 screenshot ROI
//     baselines for rooms 0x007, 0x012, 0x031, 0x065, and 0x076 (independent
//     emulator truth).
//   - z3ed dungeon-object-validate — bounds vs dimension table across all IDs.
//
// See docs/internal/plans/dungeon-object-rendering-parity-2026-04.md (Phase D/E).

#include "gtest/gtest.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/types/snes_tile.h"
#include "core/features.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/door_surround_policy.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_state.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/moving_wall_semantics.h"
#include "zelda3/dungeon/object_dimensions.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::zelda3 {
namespace object_drawer_replay_support {

struct ScopedCustomObjectsFlag {
  bool prev = false;
  explicit ScopedCustomObjectsFlag(bool enabled) {
    prev = core::FeatureFlags::get().kEnableCustomObjects;
    core::FeatureFlags::get().kEnableCustomObjects = enabled;
    DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }
  ~ScopedCustomObjectsFlag() {
    core::FeatureFlags::get().kEnableCustomObjects = prev;
    DrawRoutineRegistry::Get().RefreshFeatureFlagMappings();
  }
};

class FakeDungeonState : public DungeonState {
 public:
  int open_lock_room_id = -1;
  std::set<std::pair<int, int>> open_chest_slots;
  std::set<std::pair<int, int>> open_big_key_lock_slots;
  mutable std::vector<std::pair<int, int>> chest_queries;
  mutable std::vector<std::pair<int, int>> big_key_lock_queries;
  int water_face_active_room_id = -1;
  int bombed_floor_room_id = -1;
  int cleared_rupee_floor_room_id = -1;
  bool dam_floodgate_open = false;
  bool big_chest_open = false;
  bool wall_moved = false;
  bool door_switch_active = false;

  bool IsChestOpen(int room_id, int chest_index) const override {
    chest_queries.emplace_back(room_id, chest_index);
    return open_chest_slots.contains({room_id, chest_index});
  }
  bool IsBigChestOpen() const override { return big_chest_open; }

  bool IsDoorOpen(int room_id, int door_index) const override {
    if (door_index != 0) {
      return false;
    }
    return room_id == open_lock_room_id;
  }
  bool IsDoorSwitchActive(int /*room_id*/) const override {
    return door_switch_active;
  }
  bool IsBigKeyLockOpen(int room_id, int room_event_index) const override {
    big_key_lock_queries.emplace_back(room_id, room_event_index);
    return open_big_key_lock_slots.contains({room_id, room_event_index});
  }
  bool IsWaterFaceActive(int room_id) const override {
    return room_id == water_face_active_room_id;
  }
  bool IsDamFloodgateOpen(int /*room_id*/) const override {
    return dam_floodgate_open;
  }

  bool IsWallMoved(int /*room_id*/) const override { return wall_moved; }
  bool IsFloorBombable(int room_id) const override {
    return room_id == bombed_floor_room_id;
  }
  bool IsRupeeFloorCleared(int room_id) const override {
    return room_id == cleared_rupee_floor_room_id;
  }

  bool IsCrystalSwitchBlue() const override { return true; }
};

struct SnapshotTileWrite {
  int x = 0;
  int y = 0;
  uint16_t tile_id = 0;
  int layer = -1;  // Checked when set.
};

// The game's tilemaps are contiguous: $7E2000 (BG1) rows 64+ are $7E4000
// (BG2) rows 0+, and BG2 rows past 63 leave the tilemaps. Adds the write the
// game makes for an object write at (x, row) on `layer`.
inline void AddGameWrite(std::vector<SnapshotTileWrite>& out, int x, int row,
                         uint16_t tile_id, RoomObject::LayerType layer) {
  if (x < 0 || x >= 64 || row < 0) {
    return;
  }
  if (row < 64) {
    out.push_back({x, row, tile_id, static_cast<int>(layer)});
  } else if (layer == RoomObject::LayerType::BG1 && row < 128) {
    out.push_back(
        {x, row - 64, tile_id, static_cast<int>(RoomObject::LayerType::BG2)});
  }
}

inline std::vector<gfx::TileInfo> MakeSequentialTiles(
    int count, uint16_t start_tile_id = 0, uint8_t palette = 2) {
  std::vector<gfx::TileInfo> tiles;
  tiles.reserve(count);
  for (int i = 0; i < count; ++i) {
    tiles.push_back(gfx::TileInfo(static_cast<uint16_t>(start_tile_id + i),
                                  palette, false, false, false));
  }
  return tiles;
}

inline std::vector<ObjectDrawer::TileTrace> ReplayObjectTrace(
    int16_t object_id, int x, int y, uint8_t size, RoomObject::LayerType layer,
    const std::vector<gfx::TileInfo>& tiles,
    const DungeonState* state = nullptr,
    const std::vector<std::pair<int, uint16_t>>& rom_words = {},
    int room_id = 0) {
  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  for (const auto& [address, word] : rom_words) {
    if (address < 0 || address + 1 >= static_cast<int>(dummy_rom.size())) {
      continue;
    }
    dummy_rom[address] = static_cast<uint8_t>(word & 0xFF);
    dummy_rom[address + 1] = static_cast<uint8_t>(word >> 8);
  }
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, room_id, /*room_gfx_buffer=*/nullptr);
  RoomObject obj(object_id, x, y, size, static_cast<int>(layer));
  obj.tiles_loaded_ = true;
  obj.tiles_ = tiles;

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  EXPECT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group, state).ok());
  return trace;
}

inline std::vector<ObjectDrawer::TileTrace> FilterTraceByLayer(
    const std::vector<ObjectDrawer::TileTrace>& trace,
    RoomObject::LayerType layer) {
  std::vector<ObjectDrawer::TileTrace> filtered;
  for (const auto& t : trace) {
    if (t.layer == static_cast<uint8_t>(layer)) {
      filtered.push_back(t);
    }
  }
  return filtered;
}

inline std::vector<SnapshotTileWrite> MakeColumnMajorSnapshot(
    int x, int y, int width, int height, uint16_t start_tile_id) {
  std::vector<SnapshotTileWrite> out;
  out.reserve(width * height);
  uint16_t tile_id = start_tile_id;
  for (int xx = 0; xx < width; ++xx) {
    for (int yy = 0; yy < height; ++yy) {
      out.push_back({x + xx, y + yy, tile_id++});
    }
  }
  return out;
}

inline std::vector<SnapshotTileWrite> MakeRowMajorSnapshot(
    int x, int y, int width, int height, uint16_t start_tile_id) {
  std::vector<SnapshotTileWrite> out;
  out.reserve(width * height);
  uint16_t tile_id = start_tile_id;
  for (int yy = 0; yy < height; ++yy) {
    for (int xx = 0; xx < width; ++xx) {
      out.push_back({x + xx, y + yy, tile_id++});
    }
  }
  return out;
}

inline std::vector<SnapshotTileWrite> MakeBigGrayRockSnapshot(
    int x, int y, uint16_t start_tile_id) {
  // USDASM draws four 2x2 quadrants, producing this coordinate layout:
  //   0  2  4  6
  //   1  3  5  7
  //   8 10 12 14
  //   9 11 13 15
  constexpr std::array<std::pair<int, int>, 16> kOffsets = {{
      {0, 0},
      {0, 1},
      {1, 0},
      {1, 1},
      {2, 0},
      {2, 1},
      {3, 0},
      {3, 1},
      {0, 2},
      {0, 3},
      {1, 2},
      {1, 3},
      {2, 2},
      {2, 3},
      {3, 2},
      {3, 3},
  }};

  std::vector<SnapshotTileWrite> out;
  out.reserve(kOffsets.size());
  for (size_t i = 0; i < kOffsets.size(); ++i) {
    out.push_back({x + kOffsets[i].first, y + kOffsets[i].second,
                   static_cast<uint16_t>(start_tile_id + i)});
  }
  return out;
}

inline std::vector<SnapshotTileWrite> MakeMany32x32BlockGridSnapshot(
    int x, int y, int block_columns, int block_rows, uint16_t start_tile_id) {
  std::vector<SnapshotTileWrite> out;
  out.reserve(block_columns * block_rows * 16);
  for (int block_y = 0; block_y < block_rows; ++block_y) {
    for (int block_x = 0; block_x < block_columns; ++block_x) {
      for (int repeated_rows = 0; repeated_rows < 2; ++repeated_rows) {
        for (int row = 0; row < 2; ++row) {
          for (int column = 0; column < 4; ++column) {
            out.push_back(
                {x + block_x * 4 + column,
                 y + block_y * 4 + repeated_rows * 2 + row,
                 static_cast<uint16_t>(start_tile_id + row * 4 + column)});
          }
        }
      }
    }
  }
  return out;
}

inline void ExpectTraceMatchesSnapshot(
    const std::vector<ObjectDrawer::TileTrace>& trace,
    const std::vector<SnapshotTileWrite>& expected) {
  ASSERT_EQ(trace.size(), expected.size());
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(trace[i].x_tile, expected[i].x) << "trace idx=" << i;
    EXPECT_EQ(trace[i].y_tile, expected[i].y) << "trace idx=" << i;
    EXPECT_EQ(trace[i].tile_id, expected[i].tile_id) << "trace idx=" << i;
    if (expected[i].layer >= 0) {
      EXPECT_EQ(trace[i].layer, expected[i].layer) << "trace idx=" << i;
    }
  }
}

inline void ExpectTraceBounds(const std::vector<ObjectDrawer::TileTrace>& trace,
                              int min_x, int min_y, int max_x, int max_y) {
  ASSERT_FALSE(trace.empty());
  int observed_min_x = trace.front().x_tile;
  int observed_min_y = trace.front().y_tile;
  int observed_max_x = trace.front().x_tile;
  int observed_max_y = trace.front().y_tile;
  for (const auto& tile : trace) {
    observed_min_x = std::min(observed_min_x, static_cast<int>(tile.x_tile));
    observed_min_y = std::min(observed_min_y, static_cast<int>(tile.y_tile));
    observed_max_x = std::max(observed_max_x, static_cast<int>(tile.x_tile));
    observed_max_y = std::max(observed_max_y, static_cast<int>(tile.y_tile));
  }
  EXPECT_EQ(observed_min_x, min_x);
  EXPECT_EQ(observed_min_y, min_y);
  EXPECT_EQ(observed_max_x, max_x);
  EXPECT_EQ(observed_max_y, max_y);
}

inline bool TraceHasWriteAt(const std::vector<ObjectDrawer::TileTrace>& trace,
                            int x, int y) {
  for (const auto& tile : trace) {
    if (tile.x_tile == x && tile.y_tile == y) {
      return true;
    }
  }
  return false;
}

inline uint16_t LastTileIdAt(const std::vector<ObjectDrawer::TileTrace>& trace,
                             int x, int y) {
  bool found = false;
  uint16_t tile_id = 0;
  for (const auto& tile : trace) {
    if (tile.x_tile == x && tile.y_tile == y) {
      tile_id = tile.tile_id;
      found = true;
    }
  }
  EXPECT_TRUE(found) << "No trace write at (" << x << ", " << y << ")";
  return tile_id;
}

inline std::vector<uint8_t> MakeSingleTileCustomObjectBinary(
    int rel_x, int rel_y, uint16_t tile_word) {
  std::vector<uint8_t> data;
  // Advance full rows first (stride 0x80 bytes per row in custom object
  // buffer space), then advance columns (2 bytes per tile), then emit one tile.
  for (int row = 0; row < rel_y; ++row) {
    data.push_back(0x01);
    data.push_back(0x80);
    data.push_back(0x00);
    data.push_back(0x00);
  }
  if (rel_x > 0) {
    data.push_back(0x01);
    data.push_back(static_cast<uint8_t>(rel_x * 2));
    data.push_back(0x00);
    data.push_back(0x00);
  }
  data.push_back(0x01);
  data.push_back(0x00);
  data.push_back(static_cast<uint8_t>(tile_word & 0xFF));
  data.push_back(static_cast<uint8_t>((tile_word >> 8) & 0xFF));
  data.push_back(0x00);
  data.push_back(0x00);
  return data;
}

inline void WriteBinaryFile(const std::filesystem::path& path,
                            const std::vector<uint8_t>& data) {
  std::ofstream out(path, std::ios::binary);
  ASSERT_TRUE(out.good());
  out.write(reinterpret_cast<const char*>(data.data()), data.size());
  ASSERT_TRUE(out.good());
}

inline std::array<uint8_t, 0x10000> MakeOpaqueDoorGfx() {
  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(1);
  return gfx;
}

inline void InitializeEmptyDoorBuffer(gfx::BackgroundBuffer& bg) {
  bg.EnsureBitmapInitialized();
  bg.bitmap().Fill(255);
  bg.ClearPriorityBuffer();
  bg.ClearCoverageBuffer();
}

inline void WriteDoorObjectDataWords(std::vector<uint8_t>& rom_data,
                                     int object_offset, uint16_t start_word,
                                     int word_count) {
  constexpr int kRoomDrawObjectDataBase = 0x1B52;
  const int base = kRoomDrawObjectDataBase + object_offset;
  for (int i = 0; i < word_count; ++i) {
    const uint16_t word = static_cast<uint16_t>(start_word + i);
    rom_data[base + i * 2] = static_cast<uint8_t>(word & 0xFF);
    rom_data[base + i * 2 + 1] = static_cast<uint8_t>(word >> 8);
  }
}

inline bool TileHasCoverage(const gfx::BackgroundBuffer& bg, int tile_x,
                            int tile_y) {
  const auto& coverage = bg.coverage_data();
  if (coverage.empty()) {
    return false;
  }
  const int pixel_x = tile_x * 8;
  const int pixel_y = tile_y * 8;
  const int width = bg.bitmap().width();
  const int index = pixel_y * width + pixel_x;
  return index >= 0 && index < static_cast<int>(coverage.size()) &&
         coverage[index] != 0;
}

struct TileRect {
  int x;
  int y;
  int width;
  int height;
};

inline bool PixelIsInAnyTileRect(int pixel_x, int pixel_y,
                                 std::initializer_list<TileRect> rects) {
  for (const auto& rect : rects) {
    if (pixel_x >= rect.x * 8 && pixel_x < (rect.x + rect.width) * 8 &&
        pixel_y >= rect.y * 8 && pixel_y < (rect.y + rect.height) * 8) {
      return true;
    }
  }
  return false;
}

inline void ExpectOnlyCoverageRects(const gfx::BackgroundBuffer& bg,
                                    std::initializer_list<TileRect> rects) {
  const auto& coverage = bg.coverage_data();
  ASSERT_EQ(coverage.size(),
            static_cast<size_t>(bg.bitmap().width() * bg.bitmap().height()));
  for (int y = 0; y < bg.bitmap().height(); ++y) {
    for (int x = 0; x < bg.bitmap().width(); ++x) {
      const bool expected = PixelIsInAnyTileRect(x, y, rects);
      const bool actual = coverage[y * bg.bitmap().width() + x] != 0;
      if (actual != expected) {
        ADD_FAILURE() << "coverage mismatch at pixel (" << x << "," << y
                      << ") expected=" << expected << " actual=" << actual;
        return;
      }
    }
  }
}

inline void ExpectOnlyCoverageRect(const gfx::BackgroundBuffer& bg,
                                   int start_tile_x, int start_tile_y,
                                   int width_tiles, int height_tiles) {
  const auto& coverage = bg.coverage_data();
  ASSERT_EQ(coverage.size(),
            static_cast<size_t>(bg.bitmap().width() * bg.bitmap().height()));
  const int start_x = start_tile_x * 8;
  const int start_y = start_tile_y * 8;
  const int end_x = (start_tile_x + width_tiles) * 8;
  const int end_y = (start_tile_y + height_tiles) * 8;
  for (int y = 0; y < bg.bitmap().height(); ++y) {
    for (int x = 0; x < bg.bitmap().width(); ++x) {
      const bool expected =
          x >= start_x && x < end_x && y >= start_y && y < end_y;
      const bool actual = coverage[y * bg.bitmap().width() + x] != 0;
      if (actual != expected) {
        ADD_FAILURE() << "coverage mismatch at pixel (" << x << "," << y
                      << ") expected=" << expected << " actual=" << actual;
        return;
      }
    }
  }
}

inline void ExpectOnlyPriorityValueRect(const gfx::BackgroundBuffer& bg,
                                        int start_tile_x, int start_tile_y,
                                        int width_tiles, int height_tiles,
                                        uint8_t priority_value) {
  const auto& priority = bg.priority_data();
  ASSERT_EQ(priority.size(),
            static_cast<size_t>(bg.bitmap().width() * bg.bitmap().height()));
  const int start_x = start_tile_x * 8;
  const int start_y = start_tile_y * 8;
  const int end_x = (start_tile_x + width_tiles) * 8;
  const int end_y = (start_tile_y + height_tiles) * 8;
  for (int y = 0; y < bg.bitmap().height(); ++y) {
    for (int x = 0; x < bg.bitmap().width(); ++x) {
      const bool promoted =
          x >= start_x && x < end_x && y >= start_y && y < end_y;
      const uint8_t expected = promoted ? priority_value : 0xFF;
      const uint8_t actual = priority[y * bg.bitmap().width() + x];
      if (actual != expected) {
        ADD_FAILURE() << "priority mismatch at pixel (" << x << "," << y
                      << ") expected=" << static_cast<int>(expected)
                      << " actual=" << static_cast<int>(actual);
        return;
      }
    }
  }
}

inline void ExpectOnlyPriorityRect(const gfx::BackgroundBuffer& bg,
                                   int start_tile_x, int start_tile_y,
                                   int width_tiles, int height_tiles) {
  ExpectOnlyPriorityValueRect(bg, start_tile_x, start_tile_y, width_tiles,
                              height_tiles, /*priority_value=*/1);
}

inline void ExpectPriorityRectSet(const gfx::BackgroundBuffer& bg,
                                  int start_tile_x, int start_tile_y,
                                  int width_tiles, int height_tiles) {
  for (int y = start_tile_y * 8; y < (start_tile_y + height_tiles) * 8; ++y) {
    for (int x = start_tile_x * 8; x < (start_tile_x + width_tiles) * 8; ++x) {
      ASSERT_EQ(bg.GetPriorityAt(x, y), 1)
          << "priority not promoted at pixel (" << x << "," << y << ")";
    }
  }
}

inline void ExpectBitmapFilledWith(const gfx::BackgroundBuffer& bg,
                                   uint8_t value) {
  const auto& pixels = bg.bitmap().vector();
  for (size_t i = 0; i < pixels.size(); ++i) {
    if (pixels[i] != value) {
      ADD_FAILURE() << "bitmap mismatch at pixel index " << i
                    << " expected=" << static_cast<int>(value)
                    << " actual=" << static_cast<int>(pixels[i]);
      return;
    }
  }
}

inline void WriteWord(std::vector<uint8_t>& rom_data, int addr,
                      uint16_t value) {
  rom_data[addr] = static_cast<uint8_t>(value & 0xFF);
  rom_data[addr + 1] = static_cast<uint8_t>(value >> 8);
}

}  // namespace object_drawer_replay_support
}  // namespace yaze::zelda3

#endif  // YAZE_TEST_UNIT_ZELDA3_DUNGEON_OBJECT_DRAWER_REGISTRY_REPLAY_TEST_SUPPORT_H_
