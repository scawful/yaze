/**
 * @file object_drawing_comprehensive_test.cc
 * @brief Comprehensive tests for object drawing, parsing, and routine mapping
 *
 * Tests the following areas:
 * 1. Object type detection (Type 1: 0x00-0xFF, Type 2: 0x100-0x13F, Type 3: 0xF80-0xFFF)
 * 2. Tile count lookup table (kSubtype1TileLengths)
 * 3. Draw routine mapping completeness
 * 4. Type 3 object index calculation
 * 5. Special size handling (size=0 cases)
 * 6. BothBG flag propagation
 */

#include <cstring>

#include "gtest/gtest.h"
#include "rom/rom.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_parser.h"
#include "zelda3/dungeon/room_layer_manager.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze {
namespace zelda3 {

// Expected tile counts from kSubtype1TileLengths table in object_parser.cc
// (kept in sync with the production table; 2026-04-25 audit corrected
// 0x47/0x48 from 0 (fallback 8) to the real Waterfall47/48 routine
// counts of 15/9; 0x3C/0x4C load the 8/9-word payloads consumed
// by their 4x2/4x3 registry routines; the moving-wall parity audit corrected
// 0xCD/0xCE from ZScream's over-fetched 28 words to the 24 words their
// routines consume).
// clang-format off
static constexpr uint8_t kExpectedTileCounts[0xF8] = {
     4,  8,  8,  8,  8,  8,  8,  4,  4,  5,  5,  5,  5,  5,  5,  5,  // 0x00-0x0F
     5,  5,  5,  5,  5,  5,  5,  5,  5,  5,  5,  5,  5,  5,  5,  5,  // 0x10-0x1F
     5,  9,  3,  3,  3,  3,  3,  3,  3,  3,  3,  3,  3,  3,  3,  6,  // 0x20-0x2F
     6,  1,  1, 16,  1,  1, 16, 16,  6,  8, 12, 12,  8,  8,  4,  3,  // 0x30-0x3F (0x3C=Doubled2x2:8)
     3,  3,  3,  3,  3,  3,  3, 15,  9,  8,  8,  4,  9, 16, 16, 16,  // 0x40-0x4F (0x47=Waterfall47:15, 0x48=Waterfall48:9, 0x4C=Bar4x3:9)
     1, 18, 18,  4,  1,  8,  8,  1,  1,  1,  1, 18, 18, 15,  4,  3,  // 0x50-0x5F
     4,  8,  8,  8,  8,  8,  8,  4,  4,  3,  1,  1,  6,  6,  1,  1,  // 0x60-0x6F
    16,  1,  1, 16, 16,  8, 12, 12,  4,  1,  1,  4,  1,  4,  1,  8,  // 0x70-0x7F (0x76/0x77=Decor3x4:12)
     8, 12, 12, 12, 12, 18, 18,  8, 12,  4,  3,  3,  3,  1,  1,  4,  // 0x80-0x8F (0x8F=Bar2x5:4)
     8,  8,  4,  4, 16,  4,  4,  1,  1,  1,  1,  1,  1,  1,  1,  1,  // 0x90-0x9F
     1,  1,  1,  1, 24,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  // 0xA0-0xAF
     1,  1, 16,  3,  3,  8,  8,  8,  4,  4, 16,  4,  4,  4,  1,  1,  // 0xB0-0xBF
     1, 68,  1,  1,  8,  8,  8,  8,  8,  8,  8,  1,  1, 24, 24,  1,  // 0xC0-0xCF
     1,  8,  8,  0,  0,  0,  0,  1,  8,  8,  8,  8, 21, 16,  4,  8,  // 0xD0-0xDF
     8,  8,  8,  8,  8,  8,  8,  8,  8,  1,  1,  1,  1,  1,  1,  1,  // 0xE0-0xEF
     1,  1,  1,  1,  1,  1,  1,  1                                   // 0xF0-0xF7
};
// clang-format on

namespace {
bool IsLogicOnlySubtype1Object(int id) {
  return id >= 0xD3 && id <= 0xD6;
}

int ExpectedSubtype2TileCount(int id) {
  if (id >= 0x100 && id <= 0x10F) {
    return 16;
  }
  if (id >= 0x110 && id <= 0x117) {
    return 12;
  }
  if (id == 0x11F || id == 0x120) {
    return 4;
  }
  if (id == 0x11C || id == 0x124 || id == 0x125 || id == 0x129 ||
      (id >= 0x12D && id <= 0x133)) {
    return 16;
  }
  if (id == 0x13C) {
    return 24;
  }
  if (id == 0x13F) {
    return 56;
  }
  if (id == 0x135 || id == 0x136) {
    return 8;
  }
  if (id == 0x137) {
    return 80;
  }
  if (id == 0x122 || id == 0x128) {
    return 20;
  }
  if (id == 0x123 || id == 0x13D) {
    return 12;
  }
  if (id == 0x12C || id == 0x13E) {
    return 18;
  }
  if (id >= 0x138 && id <= 0x13B) {
    return 12;
  }
  return 8;
}

int ExpectedSubtype3TileCount(int id) {
  // Large special objects at the start of the Type 3 range
  if (id == 0xF80)
    return 32;
  if (id == 0xF81)
    return 20;
  if (id == 0xF82)
    return 28;
  if (id == 0xF8D || id == 0xF97)
    return 6;
  if (id == 0xF92)
    return 2;
  if (id == 0xF96)
    return 4;
  if (id == 0xF98)
    return 4;
  if (id == 0xF99)
    return 8;
  if (id == 0xF9A)
    return 4;
  if (id == 0xFC7)
    return 32;
  if ((id >= 0xF83 && id <= 0xF8C) || id == 0xF8E || id == 0xF8F) {
    return 1;
  }
  if (id == 0xFB1) {
    return 24;
  }
  if (id == 0xFB2) {
    return 12;
  }
  if (id == 0xF94 || id == 0xFCE || (id >= 0xFE7 && id <= 0xFE8) ||
      (id >= 0xFEC && id <= 0xFED)) {
    return 12;
  }
  if (id == 0xFC8 || id == 0xFE6 || id == 0xFEB || id == 0xFFA) {
    return 16;
  }
  if (id == 0xF95 || id == 0xFF2) {
    return 16;
  }
  if (id == 0xFFB) {
    return 8;
  }
  if ((id >= 0xF9B && id <= 0xF9D) || id == 0xFB3) {
    return 16;
  }
  if ((id >= 0xF9E && id <= 0xFA1) || (id >= 0xFA6 && id <= 0xFA9)) {
    return 16;
  }
  // Big gray rock is four fixed 2x2 quadrants.
  if (id == 0xFAC) {
    return 16;
  }
  // Agahnim's altar consumes six 14-tile source columns.
  if (id == 0xFAD) {
    return 84;
  }
  // Fortune teller room consumes all 26 words from obj202E.
  if (id == 0xFD4) {
    return 26;
  }
  // Bar corners each consume one contiguous 4-word 2x2 block.
  if (id >= 0xFD6 && id <= 0xFD9) {
    return 4;
  }
  // Smithy furnace is a fixed 6x8 row-major payload.
  if (id == 0xFCC) {
    return 48;
  }
  // Unused waterfall-face placeholders: fixed 3x2 (6 tiles) / 6x3 (18 tiles).
  if (id == 0xFB4 || id == 0xFB5 || id == 0xFB8 || id == 0xFB9) {
    return 6;
  }
  if (id == 0xFB6 || id == 0xFB7) {
    return 18;
  }
  if (id == 0xFAA || id == 0xFAE || id == 0xFE2) {
    return 16;
  }
  // Big wall decor aliases consume one 8x3 column-major payload.
  if (id == 0xFCB || id == 0xFF6 || id == 0xFF7) {
    return 24;
  }
  // Turtle Rock pipes: 24 tiles (matches GetSubtype3TileCount; the vertical
  // and horizontal routine bodies read tiles[0..23]).
  if ((id >= 0xFBA && id <= 0xFBD) || id == 0xFDC) {
    return 24;
  }
  if (id == 0xFCD || id == 0xFDD) {
    return 18;
  }
  if (id == 0xFD5 || id == 0xFDB) {
    return 15;
  }
  if (id >= 0xFE0 && id <= 0xFE1) {
    return 18;
  }
  if (id == 0xFE9 || id == 0xFEA || id == 0xFEE || id == 0xFEF) {
    return 12;
  }
  if (id == 0xFF0) {
    return 32;
  }
  if (id == 0xFF1) {
    return 64;
  }
  if (id == 0xFF4) {
    return 64;
  }
  if (id == 0xFF8) {
    return 32;
  }
  if (id == 0xFF9) {
    return 12;
  }
  return 8;
}
}  // namespace

class ObjectDrawingComprehensiveTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rom_ = std::make_unique<Rom>();
    std::vector<uint8_t> mock_rom_data(1024 * 1024, 0);
    rom_->LoadFromData(mock_rom_data);
  }

  std::unique_ptr<Rom> rom_;
};

// ============================================================================
// Type Detection Tests
// ============================================================================

TEST_F(ObjectDrawingComprehensiveTest, DetectsType1Objects) {
  ObjectParser parser(rom_.get());

  // Type 1: 0x00-0xFF (first 248 objects 0x00-0xF7 per spec)
  for (int id = 0; id <= 0xF7; ++id) {
    auto info = parser.GetObjectSubtype(id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << id;
    EXPECT_EQ(info->subtype, 1)
        << "ID 0x" << std::hex << id << " should be Type 1";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, DetectsType2Objects) {
  ObjectParser parser(rom_.get());

  // Type 2: 0x100-0x13F (64 objects)
  for (int id = 0x100; id <= 0x13F; ++id) {
    auto info = parser.GetObjectSubtype(id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << id;
    EXPECT_EQ(info->subtype, 2)
        << "ID 0x" << std::hex << id << " should be Type 2";
    int expected = ExpectedSubtype2TileCount(id);
    EXPECT_EQ(info->max_tile_count, expected)
        << "Type 2 tile count mismatch for ID 0x" << std::hex << id;
  }
}

TEST_F(ObjectDrawingComprehensiveTest, DetectsType3Objects) {
  ObjectParser parser(rom_.get());

  // Type 3: 0xF80-0xFFF (128 special objects)
  for (int id = 0xF80; id <= 0xFFF; ++id) {
    auto info = parser.GetObjectSubtype(id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << id;
    EXPECT_EQ(info->subtype, 3)
        << "ID 0x" << std::hex << id << " should be Type 3";
    int expected = ExpectedSubtype3TileCount(id);
    EXPECT_EQ(info->max_tile_count, expected)
        << "Type 3 tile count mismatch for ID 0x" << std::hex << id;
  }
}

TEST_F(ObjectDrawingComprehensiveTest,
       LightBeamAndFloorLightTilePayloadsCoverAllUsdasmBlocks) {
  ObjectParser parser(rom_.get());

  struct TestCase {
    int16_t object_id;
    size_t expected_tiles;
  };

  for (const auto& test_case :
       {TestCase{0xFF0, 32}, TestCase{0xFF1, 64}, TestCase{0xFF4, 64}}) {
    SCOPED_TRACE(test_case.object_id);

    auto info = parser.GetObjectSubtype(test_case.object_id);
    ASSERT_TRUE(info.ok()) << info.status();
    EXPECT_EQ(info->max_tile_count, test_case.expected_tiles);

    auto tiles = parser.ParseObject(test_case.object_id);
    ASSERT_TRUE(tiles.ok()) << tiles.status();
    EXPECT_EQ(tiles->size(), test_case.expected_tiles);
  }
}

// ============================================================================
// Type 3 Index Calculation Tests (Critical Bug Fix Verification)
// ============================================================================

TEST_F(ObjectDrawingComprehensiveTest, Type3IndexCalculation_BoundaryValues) {
  ObjectParser parser(rom_.get());

  // Verify Type 3 index calculation: index = (object_id - 0xF80) & 0x7F
  // This maps 0xF80-0xFFF to table indices 0-127

  struct TestCase {
    int object_id;
    int expected_index;
  };

  std::vector<TestCase> test_cases = {
      {0xF80, 0},    // First Type 3 object -> index 0
      {0xF81, 1},    // Second Type 3 object -> index 1
      {0xF8F, 15},   // Index 15
      {0xF90, 16},   // Index 16
      {0xFA0, 32},   // Index 32
      {0xFBF, 63},   // Index 63
      {0xFC0, 64},   // Index 64
      {0xFFF, 127},  // Last Type 3 object -> index 127
  };

  for (const auto& tc : test_cases) {
    auto info = parser.GetObjectSubtype(tc.object_id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << tc.object_id;

    // Verify subtype_ptr points to correct table offset
    // kRoomObjectSubtype3 = 0x84F0 (from room_object.h)
    // Expected ptr = 0x84F0 + (index * 2)
    int expected_ptr = 0x84F0 + (tc.expected_index * 2);
    EXPECT_EQ(info->subtype_ptr, expected_ptr)
        << "ID 0x" << std::hex << tc.object_id << " expected ptr 0x"
        << expected_ptr << " got 0x" << info->subtype_ptr;
  }
}

TEST_F(ObjectDrawingComprehensiveTest,
       Type3IndexCalculation_AllIndicesInRange) {
  ObjectParser parser(rom_.get());

  // Verify all Type 3 objects produce indices in valid range (0-127)
  for (int id = 0xF80; id <= 0xFFF; ++id) {
    auto info = parser.GetObjectSubtype(id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << id;

    // Calculate what index was used
    // subtype_ptr = kRoomObjectSubtype3 + (index * 2)
    // index = (subtype_ptr - kRoomObjectSubtype3) / 2
    int index = (info->subtype_ptr - 0x84F0) / 2;

    EXPECT_GE(index, 0) << "Index for 0x" << std::hex << id << " is negative";
    EXPECT_LE(index, 127) << "Index for 0x" << std::hex << id << " exceeds 127";
  }
}

// ============================================================================
// Type 2 Index Calculation Tests
// ============================================================================

TEST_F(ObjectDrawingComprehensiveTest, Type2IndexCalculation_BoundaryValues) {
  ObjectParser parser(rom_.get());

  // Verify Type 2 index calculation: index = (object_id - 0x100) & 0x3F
  // This maps 0x100-0x13F to table indices 0-63 (64-entry table)

  struct TestCase {
    int object_id;
    int expected_index;
  };

  std::vector<TestCase> test_cases = {
      {0x100, 0},   // First Type 2 object -> index 0
      {0x101, 1},   // Second Type 2 object -> index 1
      {0x10F, 15},  // Index 15
      {0x13F, 63},  // Last Type 2 object -> index 63
  };

  for (const auto& tc : test_cases) {
    auto info = parser.GetObjectSubtype(tc.object_id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << tc.object_id;

    // Verify subtype_ptr points to correct table offset
    // kRoomObjectSubtype2 = 0x83F0 (from room_object.h)
    // Expected ptr = 0x83F0 + (index * 2)
    int expected_ptr = 0x83F0 + (tc.expected_index * 2);
    EXPECT_EQ(info->subtype_ptr, expected_ptr)
        << "ID 0x" << std::hex << tc.object_id << " expected ptr 0x"
        << expected_ptr << " got 0x" << info->subtype_ptr;
  }
}

// ============================================================================
// Tile Count Lookup Table Tests
// ============================================================================

TEST_F(ObjectDrawingComprehensiveTest, TileCountLookupTable_VerifyAllEntries) {
  ObjectParser parser(rom_.get());

  // Verify tile counts match the expected table for Type 1 objects
  for (int id = 0; id < 0xF8; ++id) {
    auto info = parser.GetObjectSubtype(id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << id;

    int expected_count = kExpectedTileCounts[id];
    // Note: Tile count 0 usually means "default to 8"; 0xD3..0xD6
    // are known DrawNothing logic objects and intentionally carry no tiles.
    if (expected_count == 0 && !IsLogicOnlySubtype1Object(id))
      expected_count = 8;

    EXPECT_EQ(info->max_tile_count, expected_count)
        << "ID 0x" << std::hex << id << " expected " << expected_count
        << " tiles, got " << info->max_tile_count;
  }
}

TEST_F(ObjectDrawingComprehensiveTest, TileCountLookupTable_SpecialCases) {
  ObjectParser parser(rom_.get());

  // Test objects with notable tile counts
  struct TestCase {
    int object_id;
    int expected_tiles;
    const char* description;
  };

  std::vector<TestCase> test_cases = {
      {0x00, 4, "Floor tile 2x2"},
      {0x01, 8, "Wall segment 2x4"},
      {0x33, 16, "Large block 4x4"},
      {0x3C, 8, "Doubled 2x2 decoration (4x2 payload)"},
      {0x4C, 9, "Rightwards bar (three 1x3 source columns)"},
      {0x8F, 4, "Downwards bar (top/body 2x1 source rows)"},
      {0xA4, 24, "Large special object"},
      {0xC1, 68, "Very large object"},
      {0xCD, 24, "Moving wall"},
      {0xCE, 24, "Moving wall variant"},
      {0xD3, 0, "Wall moved check"},
      {0xD4, 0, "Wall moved check variant"},
      {0xD5, 0, "Wall moved check variant"},
      {0xD6, 0, "Wall moved check variant"},
      {0x11F, 4, "Enabled star switch (fixed 2x2 payload)"},
      {0x120, 4, "Lit torch (fixed 2x2 payload)"},
      // Waterfall47 indexes tile slots 0..14 = 15 tiles
      // (`DrawWaterfall47` in special_routines.cc). The prior 8-tile
      // fallback caused the routine's `TileAtWrapped` lookup to wrap
      // — e.g. tile index 12 with size=8 returns tile 4 — substituting
      // wrong tiles for the middle/right columns rather than reading
      // past the end of the vector.
      {0x47, 15, "Waterfall47 (1x5 left + middle + right column)"},
      // Waterfall48 indexes tile slots 0..8 = 9 tiles
      // (`DrawWaterfall48`). Prior 8-tile fallback wrapped index 8
      // → tile 0, missing the final column's bottom tile.
      {0x48, 9, "Waterfall48 (1x3 left + middle + right column)"},
  };

  for (const auto& tc : test_cases) {
    auto info = parser.GetObjectSubtype(tc.object_id);
    ASSERT_TRUE(info.ok()) << "Failed for " << tc.description;
    EXPECT_EQ(info->max_tile_count, tc.expected_tiles)
        << tc.description << " (0x" << std::hex << tc.object_id << ")";
  }
}

TEST_F(ObjectDrawingComprehensiveTest,
       CanonicalDoubledAndBarPayloadsReachFullDrawerRoutines) {
  struct TestCase {
    int16_t object_id;
    int expected_tiles;
    int expected_routine;
    int expected_writes;
    int expected_max_y;
    int expected_last_x;
  };

  for (const auto& test_case : {
           // USDASM $0193B7 draws a 2x2 from words 0..3 and a second 2x2
           // from words 4..7 six rows lower (game tilemap captures agree),
           // so size zero ends at (x+1, y+7).
           TestCase{0x3C, 8, DrawRoutineIds::kRightwardsDoubled2x2spaced2_1to16,
                    8, 16, 9},
           // USDASM $0194BD repeats the middle 1x3 source column twice at
           // size zero: nine payload words produce twelve tile writes.
           TestCase{0x4C, 9, DrawRoutineIds::kRightwardsBar4x3_1to16, 12, 11,
                    11},
       }) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << test_case.object_id);

    ObjectParser parser(rom_.get());
    auto parsed = parser.ParseObject(test_case.object_id);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    ASSERT_EQ(parsed->size(), static_cast<size_t>(test_case.expected_tiles));

    ObjectDrawer drawer(rom_.get(), /*room_id=*/0);
    EXPECT_EQ(drawer.GetDrawRoutineId(test_case.object_id),
              test_case.expected_routine);

    RoomObject object(test_case.object_id, /*x=*/8, /*y=*/9, /*size=*/0,
                      /*layer=*/0);
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    gfx::PaletteGroup palette_group;
    std::vector<ObjectDrawer::TileTrace> trace;
    drawer.SetTraceCollector(&trace, /*trace_only=*/true);

    ASSERT_TRUE(drawer.DrawObject(object, bg1, bg2, palette_group).ok());
    ASSERT_EQ(trace.size(), static_cast<size_t>(test_case.expected_writes));
    EXPECT_EQ(trace.front().x_tile, 8);
    EXPECT_EQ(trace.front().y_tile, 9);
    EXPECT_EQ(trace.back().x_tile, test_case.expected_last_x);
    EXPECT_EQ(trace.back().y_tile, test_case.expected_max_y);
  }
}

TEST_F(ObjectDrawingComprehensiveTest,
       TileCountLookupTable_LogicOnlyObjectsUseZeroTiles) {
  ObjectParser parser(rom_.get());
  ObjectDrawer drawer(rom_.get(), 0);

  for (int id = 0xD3; id <= 0xD6; ++id) {
    auto info = parser.GetObjectSubtype(id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << id;
    EXPECT_EQ(info->max_tile_count, 0)
        << "ID 0x" << std::hex << id
        << " should not consume an unused tile payload";
    EXPECT_EQ(drawer.GetDrawRoutineId(id), DrawRoutineIds::kNothing)
        << "ID 0x" << std::hex << id << " should be DrawNothing";

    auto parsed = parser.ParseObject(static_cast<int16_t>(id));
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_TRUE(parsed->empty())
        << "ID 0x" << std::hex << id << " should load no tiles";
  }
}

// ============================================================================
// Draw Routine Mapping Tests
// ============================================================================

// TODO(Phase 4): Update routine ID range check
// Phase 4 added SuperSquare routines (IDs 56-64), so the upper bound should be 64.
// Remaining Phase 4 work will add more routines (simple variants, diagonal ceilings,
// special/logic-dependent) bringing the total higher.

TEST_F(ObjectDrawingComprehensiveTest,
       DrawRoutineMapping_AllSubtype1ObjectsHaveRoutines) {
  ObjectDrawer drawer(rom_.get(), 0);
  const int max_routine_id = drawer.GetDrawRoutineCount() - 1;

  // Verify all Type 1 objects (0x00-0xF7) have valid routine mappings
  for (int id = 0; id <= 0xF7; ++id) {
    int routine_id = drawer.GetDrawRoutineId(id);
    // Should return valid routine (0..max) or -1 for unmapped
    EXPECT_GE(routine_id, -1) << "ID 0x" << std::hex << id;
    EXPECT_LE(routine_id, max_routine_id) << "ID 0x" << std::hex << id;
  }
}

TEST_F(ObjectDrawingComprehensiveTest, DrawRoutineMapping_DiagonalWalls) {
  ObjectDrawer drawer(rom_.get(), 0);

  // Diagonal walls 0x09-0x20 have specific routine assignments
  // Based on bank_01.asm analysis

  // Non-BothBG Acute Diagonals (/)
  for (int id : {0x0C, 0x0D, 0x10, 0x11, 0x14}) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 5)
        << "ID 0x" << std::hex << id << " should use routine 5 (DiagonalAcute)";
  }

  // Non-BothBG Grave Diagonals (\)
  for (int id : {0x0E, 0x0F, 0x12, 0x13}) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 6)
        << "ID 0x" << std::hex << id << " should use routine 6 (DiagonalGrave)";
  }

  // BothBG Acute Diagonals (/)
  for (int id : {0x15, 0x18, 0x19, 0x1C, 0x1D, 0x20}) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 17)
        << "ID 0x" << std::hex << id
        << " should use routine 17 (DiagonalAcute_BothBG)";
  }

  // BothBG Grave Diagonals (\)
  for (int id : {0x16, 0x17, 0x1A, 0x1B, 0x1E, 0x1F}) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 18)
        << "ID 0x" << std::hex << id
        << " should use routine 18 (DiagonalGrave_BothBG)";
  }
}

// TODO(Phase 4): Update NothingRoutines test
// Phase 4 corrected mappings for several objects that were incorrectly mapped to "Nothing":
// - 0xC4 now maps to routine 59 (Draw4x4FloorOneIn4x4SuperSquare)
// - 0xCB, 0xCC, 0xCF, 0xD0 need verification against assembly ground truth
// - 0xD3-0xD6 are logic-only (CheckIfWallIsMoved) and correctly remain as Nothing

TEST_F(ObjectDrawingComprehensiveTest, DrawRoutineMapping_NothingRoutines) {
  ObjectDrawer drawer(rom_.get(), 0);

  // Objects that map to "Nothing" (routine 38) are invisible/logic objects
  // NOTE: Phase 4 removed some objects from this list as they now have proper routines
  std::vector<int> nothing_objects = {
      0x31,
      0x32,  // Custom/logic
      0x54,
      0x57,
      0x58,
      0x59,
      0x5A,  // Logic objects
      0x6E,
      0x6F,  // End of vertical section
      0x72,
      0x7E,  // Logic objects
      0xBE,
      0xBF,  // Logic objects
      // 0xC4 removed - now maps to Draw4x4FloorOneIn4x4SuperSquare (routine 59)
      0xCB,
      0xCC,
      0xCF,
      0xD0,  // Logic objects (verify against ASM)
      0xD3,
      0xD4,
      0xD5,
      0xD6,  // Wall moved checks (logic-only, no tiles)
  };

  for (int id : nothing_objects) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 38)
        << "ID 0x" << std::hex << id << " should use routine 38 (Nothing)";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, DrawRoutineMapping_Type2Objects) {
  ObjectDrawer drawer(rom_.get(), 0);

  // Type 2 objects (0x100+) have specific routine assignments

  // 0x100-0x107: fixed 4x4 blocks (not subtype-1 repetition)
  for (int id = 0x100; id <= 0x107; ++id) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), DrawRoutineIds::kActual4x4)
        << "ID 0x" << std::hex << id << " should use fixed RoomDraw_4x4";
  }

  // 0x108-0x10F: 4x4 Corner BothBG
  for (int id = 0x108; id <= 0x10F; ++id) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 35)
        << "ID 0x" << std::hex << id
        << " should use routine 35 (4x4 Corner BothBG)";
  }

  // 0x110-0x113: Weird Corner Bottom
  for (int id = 0x110; id <= 0x113; ++id) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 36)
        << "ID 0x" << std::hex << id
        << " should use routine 36 (Weird Corner Bottom)";
  }

  // 0x114-0x117: Weird Corner Top
  for (int id = 0x114; id <= 0x117; ++id) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 37)
        << "ID 0x" << std::hex << id
        << " should use routine 37 (Weird Corner Top)";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, DrawRoutineMapping_Type3SpecialObjects) {
  ObjectDrawer drawer(rom_.get(), 0);

  // Type 3 objects (0xF80-0xFFF) - actual decoded IDs from ROM
  // Index = (object_id - 0xF80) & 0x7F

  // Water Face variants (indices 0-2)
  EXPECT_EQ(drawer.GetDrawRoutineId(0xF80), 94)
      << "ID 0xF80 should use routine 94 (Empty Water Face)";
  EXPECT_EQ(drawer.GetDrawRoutineId(0xF81), 95)
      << "ID 0xF81 should use routine 95 (Spitting Water Face)";
  EXPECT_EQ(drawer.GetDrawRoutineId(0xF82), 96)
      << "ID 0xF82 should use routine 96 (Drenching Water Face)";

  // Somaria Line (indices 3-9)
  for (int id : {0xF83, 0xF84, 0xF85, 0xF86, 0xF87, 0xF88, 0xF89}) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 33)
        << "ID 0x" << std::hex << id << " should use routine 33 (Somaria Line)";
  }

  // Prison Cell + Big Key Lock + Chests (indices 0x17-0x1A -> 0xF97-0xF9A)
  EXPECT_EQ(drawer.GetDrawRoutineId(0xF97), 97)
      << "ID 0xF97 should use routine 97 (Prison Cell)";
  EXPECT_EQ(drawer.GetDrawRoutineId(0xF98), 92)
      << "ID 0xF98 should use routine 92 (Big Key Lock)";
  for (int id : {0xF99, 0xF9A}) {
    EXPECT_EQ(drawer.GetDrawRoutineId(id), 39)
        << "ID 0x" << std::hex << id << " should use routine 39 (DrawChest)";
  }
}

// ============================================================================
// Object Decoding/Encoding Tests
// ============================================================================

TEST_F(ObjectDrawingComprehensiveTest, ObjectDecoding_Type1) {
  // Type 1: xxxxxxss yyyyyyss iiiiiiii
  // b1=0x28 (x=10), b2=0x14 (y=5), b3=0x01 (id=0x01)
  uint8_t b1 = 0x28;  // x=10 (0x28 >> 2 = 0x0A)
  uint8_t b2 = 0x14;  // y=5  (0x14 >> 2 = 0x05)
  uint8_t b3 = 0x01;  // id=1

  auto obj = RoomObject::DecodeObjectFromBytes(b1, b2, b3, 0);

  EXPECT_EQ(obj.id_, 0x01);
  EXPECT_EQ(obj.x_, 10);
  EXPECT_EQ(obj.y_, 5);
}

TEST_F(ObjectDrawingComprehensiveTest, ObjectDecoding_Type2) {
  // Type 2: 111111xx xxxxyyyy yyiiiiii
  // Discriminator: b1 >= 0xFC
  // Example: b1=0xFC, b2=0x50, b3=0x05 -> id=0x105
  uint8_t b1 = 0xFC;  // 111111 00
  uint8_t b2 = 0x50;  // xxxx=5, yyyy=0
  uint8_t b3 = 0x05;  // yy=0, iiiiii=5

  auto obj = RoomObject::DecodeObjectFromBytes(b1, b2, b3, 0);

  EXPECT_EQ(obj.id_, 0x105);  // 0x100 + 5
}

TEST_F(ObjectDrawingComprehensiveTest, ObjectDecoding_Type3) {
  // Type 3: xxxxxxii yyyyyyii 11111iii
  // Discriminator: b3 >= 0xF8
  // Example: b1=0x28, b2=0x14, b3=0xF8 -> Type 3
  uint8_t b1 = 0x28;
  uint8_t b2 = 0x14;
  uint8_t b3 = 0xF8;

  auto obj = RoomObject::DecodeObjectFromBytes(b1, b2, b3, 0);

  // Verify it's detected as Type 3 (ID >= 0xF80)
  EXPECT_GE(obj.id_, 0xF80);
  EXPECT_LE(obj.id_, 0xFFF);
}

TEST_F(ObjectDrawingComprehensiveTest, ObjectEncoding_Roundtrip) {
  // Test that encoding and decoding produces consistent results

  // Type 1 object
  RoomObject obj1(0x05, 10, 20, 3, 0);
  auto bytes1 = obj1.EncodeObjectToBytes();
  auto decoded1 =
      RoomObject::DecodeObjectFromBytes(bytes1.b1, bytes1.b2, bytes1.b3, 0);
  EXPECT_EQ(decoded1.id_, obj1.id_);
  EXPECT_EQ(decoded1.x_, obj1.x_);
  EXPECT_EQ(decoded1.y_, obj1.y_);

  // Type 2 object
  RoomObject obj2(0x105, 15, 25, 0, 0);
  auto bytes2 = obj2.EncodeObjectToBytes();
  auto decoded2 =
      RoomObject::DecodeObjectFromBytes(bytes2.b1, bytes2.b2, bytes2.b3, 0);
  EXPECT_EQ(decoded2.id_, obj2.id_);
}

// ============================================================================
// Built-in Layer Routing Tests
// ============================================================================

TEST_F(ObjectDrawingComprehensiveTest,
       BuiltInBothBgRoutingLivesInRoutineRegistry) {
  auto& registry = DrawRoutineRegistry::Get();
  for (const auto& [object_id, expected_both_bg] :
       std::vector<std::pair<int, bool>>{{0x03, true},
                                         {0x05, false},
                                         {0x0C, false},
                                         {0x14, false},
                                         {0x15, true},
                                         {0x20, true}}) {
    auto decoded = RoomObject::DecodeObjectFromBytes(0x00, 0x00, object_id, 0);
    EXPECT_FALSE(decoded.all_bgs_)
        << "built-in routing must not mutate the manual override field";
    const int routine_id = registry.GetRoutineIdForObject(object_id);
    EXPECT_EQ(registry.RoutineDrawsToBothBGs(routine_id), expected_both_bg)
        << "object 0x" << std::hex << object_id;
  }
}

// ============================================================================
// Dimension Calculation Tests
// ============================================================================

TEST_F(ObjectDrawingComprehensiveTest,
       DimensionCalculation_HorizontalPatterns) {
  ObjectDrawer drawer(rom_.get(), 0);

  // Test horizontal objects
  RoomObject obj00_size1(0x00, 0, 0, 1, 0);
  auto dims = drawer.CalculateObjectDimensions(obj00_size1);
  EXPECT_EQ(dims.first, 16);   // 1 * 16 = 16 pixels wide
  EXPECT_EQ(dims.second, 16);  // 2 tiles = 16 pixels tall

  RoomObject obj00_size5(0x00, 0, 0, 5, 0);
  dims = drawer.CalculateObjectDimensions(obj00_size5);
  EXPECT_EQ(dims.first, 80);  // 5 * 16 = 80 pixels wide
  EXPECT_EQ(dims.second, 16);
}

TEST_F(ObjectDrawingComprehensiveTest, DimensionCalculation_DiagonalPatterns) {
  ObjectDrawer drawer(rom_.get(), 0);

  // All diagonal walls render size + 6 columns. Routines 5/6 enter the
  // assembly loop after its initial decrement; routines 17/18 enter before it.
  RoomObject diagonal_size0(0x10, 0, 0, 0, 0);
  auto dims = drawer.CalculateObjectDimensions(diagonal_size0);
  EXPECT_EQ(dims.first, 48);   // 6 * 8 = 48
  EXPECT_EQ(dims.second, 80);  // (6 + 4) * 8 = 80

  RoomObject diagonal_size10(0x10, 0, 0, 10, 0);
  dims = drawer.CalculateObjectDimensions(diagonal_size10);
  EXPECT_EQ(dims.first, 128);   // 16 * 8 = 128
  EXPECT_EQ(dims.second, 160);  // (16 + 4) * 8 = 160
}

// ============================================================================
// Edge Case Tests
// ============================================================================

TEST_F(ObjectDrawingComprehensiveTest, EdgeCase_NegativeObjectId) {
  ObjectParser parser(rom_.get());

  auto result = parser.ParseObject(-1);
  EXPECT_FALSE(result.ok());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(ObjectDrawingComprehensiveTest, EdgeCase_NullRom) {
  ObjectParser parser(nullptr);

  auto result = parser.ParseObject(0x01);
  EXPECT_FALSE(result.ok());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(ObjectDrawingComprehensiveTest, EdgeCase_Size0HandledCorrectly) {
  // Size 0 has special meaning for certain objects
  // 0x00: size 0 -> 32 repetitions (routine 0 is handled in CalculateObjectDimensions)
  // 0x01: size 0 -> 26 repetitions (routine 1 NOT handled - falls through to default)

  RoomObject obj00_size0(0x00, 0, 0, 0, 0);

  // Object 0x00 (routine 0) should use special size=32 when input is 0
  ObjectDrawer drawer(rom_.get(), 0);

  auto dims00 = drawer.CalculateObjectDimensions(obj00_size0);
  EXPECT_EQ(dims00.first, 512);  // 32 * 16 = 512

  // Object 0x01 (routine 1) size=0 uses GetSize_1to15or26 -> 26 repetitions.
  RoomObject obj01_size0(0x01, 0, 0, 0, 0);
  auto dims01 = drawer.CalculateObjectDimensions(obj01_size0);
  EXPECT_EQ(dims01.first, 416);  // 26 * 16
}

// ============================================================================
// Transparency and Pixel Rendering Tests
// ============================================================================

TEST_F(ObjectDrawingComprehensiveTest, TransparencyHandling_Pixel0IsSkipped) {
  // Verify that pixel value 0 is treated as transparent
  // According to SNES/ALTTP conventions, palette index 0 is transparent

  // This test verifies the design principle from DrawTileToBitmap:
  // "if (pixel != 0) { ... }" means pixel 0 is skipped

  // Create a mock graphics buffer with known values
  std::vector<uint8_t> test_gfx(0x10000, 0);  // All transparent initially

  // Set up a test tile at ID 0 (row 0, col 0)
  // Tile spans bytes 0-7 in first row of the tile, then 128-135 for second row, etc.
  // Put some non-zero pixels to verify they get drawn
  test_gfx[0] = 0;    // pixel (0,0) = transparent
  test_gfx[1] = 1;    // pixel (1,0) = color index 0 (1-1=0)
  test_gfx[2] = 2;    // pixel (2,0) = color index 1 (2-1=1)
  test_gfx[128] = 3;  // pixel (0,1) = color index 2 (3-1=2)

  ObjectDrawer drawer(rom_.get(), 0, test_gfx.data());

  gfx::BackgroundBuffer bg(64, 64);
  std::vector<uint8_t> bg_data(64 * 64, 0xFF);  // Fill with sentinel value
  bg.bitmap().Create(64, 64, 8, bg_data);

  gfx::TileInfo tile;
  tile.id_ = 0;
  tile.palette_ = 0;
  tile.horizontal_mirror_ = false;
  tile.vertical_mirror_ = false;

  // Draw tile at position (0,0)
  drawer.DrawTileToBitmap(bg.bitmap(), tile, 0, 0, test_gfx.data());

  // Verify pixel (0,0) was NOT written (should still be 0xFF sentinel)
  const auto& data = bg.bitmap().vector();
  EXPECT_EQ(data[0], 0xFF)
      << "Transparent pixel (0) should not overwrite bitmap";

  // Verify pixel (1,0) WAS written with value pixel + palette_offset = 1
  EXPECT_EQ(data[1], 1) << "Non-transparent pixel should be written";

  // Verify pixel (2,0) WAS written with value pixel + palette_offset = 2
  EXPECT_EQ(data[2], 2) << "Non-transparent pixel should be written";

  // Verify pixel (0,1) WAS written with value pixel + palette_offset = 3
  EXPECT_EQ(data[64], 3) << "Non-transparent pixel at row 1 should be written";
}

TEST_F(ObjectDrawingComprehensiveTest, TileInfo_PaletteIndexMappingVerify) {
  // Verify palette index calculation:
  // final_color = pixel + (palette_bank * 16)

  // TileInfo with palette 0
  gfx::TileInfo tile0;
  tile0.palette_ = 0;

  // TileInfo with palette 1
  gfx::TileInfo tile1;
  tile1.palette_ = 1;

  // Palette 0 should use offsets 0-15
  // Palette 1 should use offsets 16-31
  // etc.

  // This is design verification - the actual color lookup happens in DrawTileToBitmap
  EXPECT_EQ(tile0.palette_ * 16, 0);
  EXPECT_EQ(tile1.palette_ * 16, 16);

  // Dungeon object drawing uses the raw 3-bit SNES palette row. High rows 6/7
  // map directly to SDL palette banks 6/7; they do not wrap.
  gfx::TileInfo tile6;
  tile6.palette_ = 6;
  EXPECT_EQ(tile6.palette_ * 16, 96);

  gfx::TileInfo tile7;
  tile7.palette_ = 7;
  EXPECT_EQ(tile7.palette_ * 16, 112);
}

TEST_F(ObjectDrawingComprehensiveTest, TileInfo_MirroringFlags) {
  // Verify mirroring flag interpretation

  gfx::TileInfo tile;
  tile.horizontal_mirror_ = true;
  tile.vertical_mirror_ = false;

  // For horizontal mirror: src_col = 7 - px
  // For vertical mirror: src_row = 7 - py

  // These are design verification tests
  EXPECT_TRUE(tile.horizontal_mirror_);
  EXPECT_FALSE(tile.vertical_mirror_);

  gfx::TileInfo tile_both;
  tile_both.horizontal_mirror_ = true;
  tile_both.vertical_mirror_ = true;

  EXPECT_TRUE(tile_both.horizontal_mirror_);
  EXPECT_TRUE(tile_both.vertical_mirror_);
}

// ============================================================================
// Parity Validation Tests
// ============================================================================
// These tests validate that all vanilla objects have complete draw parity
// with the in-game SNES rendering. Every object ID must have a valid routine,
// correct layer semantics, and proper palette handling.

TEST_F(ObjectDrawingComprehensiveTest, ParityFullSubtype1RoutineCoverage) {
  // All 256 subtype 1 objects (0x00-0xFF) must have valid routines
  auto& reg = DrawRoutineRegistry::Get();

  for (int id = 0x00; id <= 0xFF; ++id) {
    int routine_id = reg.GetRoutineIdForObject(id);
    EXPECT_GE(routine_id, 0)
        << "Subtype 1 object 0x" << std::hex << id
        << " has no routine mapping (returned " << routine_id << ")";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParityFullSubtype2RoutineCoverage) {
  // All 64 subtype 2 objects (0x100-0x13F) must have valid routines
  auto& reg = DrawRoutineRegistry::Get();

  for (int id = 0x100; id <= 0x13F; ++id) {
    int routine_id = reg.GetRoutineIdForObject(id);
    EXPECT_GE(routine_id, 0)
        << "Subtype 2 object 0x" << std::hex << id
        << " has no routine mapping (returned " << routine_id << ")";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParityFullSubtype3RoutineCoverage) {
  // All 128 subtype 3 objects (0xF80-0xFFF) must have valid routines
  auto& reg = DrawRoutineRegistry::Get();

  for (int id = 0xF80; id <= 0xFFF; ++id) {
    int routine_id = reg.GetRoutineIdForObject(id);
    EXPECT_GE(routine_id, 0)
        << "Subtype 3 object 0x" << std::hex << id
        << " has no routine mapping (returned " << routine_id << ")";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParityAllRoutineIdsInBounds) {
  // Every mapped routine ID must be within the draw_routines_ array bounds
  auto& reg = DrawRoutineRegistry::Get();
  ObjectDrawer drawer(rom_.get(), 0);
  const int max_routine = drawer.GetDrawRoutineCount() - 1;

  for (int id = 0x00; id <= 0xFF; ++id) {
    int rid = reg.GetRoutineIdForObject(id);
    if (rid >= 0) {
      EXPECT_LE(rid, max_routine)
          << "Subtype 1 object 0x" << std::hex << id << " routine " << rid
          << " exceeds max " << max_routine;
    }
  }
  for (int id = 0x100; id <= 0x13F; ++id) {
    int rid = reg.GetRoutineIdForObject(id);
    if (rid >= 0) {
      EXPECT_LE(rid, max_routine)
          << "Subtype 2 object 0x" << std::hex << id << " routine " << rid
          << " exceeds max " << max_routine;
    }
  }
  for (int id = 0xF80; id <= 0xFFF; ++id) {
    int rid = reg.GetRoutineIdForObject(id);
    if (rid >= 0) {
      EXPECT_LE(rid, max_routine)
          << "Subtype 3 object 0x" << std::hex << id << " routine " << rid
          << " exceeds max " << max_routine;
    }
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParityPaletteOffsetBanks) {
  // Verify palette offset calculation mirrors SDL bank rows 1:1 with CGRAM.
  // Room::RenderRoomGraphics loads dungeon colors into SDL rows 2-7 and leaves
  // rows 0-1 as transparent placeholders, so object drawing should use the tile
  // palette bits directly as the bank selector.

  struct PaletteCase {
    uint8_t pal;
    uint8_t expected_offset;
  };

  std::vector<PaletteCase> cases = {
      {0, 0},    // HUD placeholder row 0
      {1, 16},   // HUD placeholder row 1
      {2, 32},   // First dungeon bank
      {3, 48},   // Second dungeon bank
      {4, 64},   // Third dungeon bank
      {5, 80},   // Fourth dungeon bank
      {6, 96},   // Fifth dungeon bank
      {7, 112},  // Sixth dungeon bank
  };

  for (const auto& tc : cases) {
    uint8_t pal = tc.pal & 0x07;
    const uint8_t offset = static_cast<uint8_t>(pal * 16);
    EXPECT_EQ(offset, tc.expected_offset)
        << "Palette " << static_cast<int>(tc.pal) << " should map to offset "
        << static_cast<int>(tc.expected_offset);
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParityPitMaskObjectsIdentified) {
  // Verify all known pit/mask objects are correctly identified.
  // These objects mark BG1 as transparent to reveal BG2 underneath.
  std::vector<int> expected_pit_mask_ids = {
      0xA4,                                            // Pit
      0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC,  // Diagonal masks
      0xC0,                                            // Large ceiling overlay
      0xC2,  // Layer 2 pit mask (large)
      0xC3,  // Layer 2 pit mask (medium)
      0xC6,  // Layer 2 mask (large)
      0xC8,  // Water floor overlay
      0xD7,  // Layer 2 mask (medium)
      0xD8,  // Flood water overlay
      0xD9,  // Layer 2 swim mask
      0xDA,  // Flood water overlay B
  };

  // All pit/mask objects should have valid routine assignments
  auto& reg = DrawRoutineRegistry::Get();
  for (int id : expected_pit_mask_ids) {
    int rid = reg.GetRoutineIdForObject(id);
    EXPECT_GE(rid, 0) << "Pit/mask object 0x" << std::hex << id
                      << " must have a valid routine assignment";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParityBothBGRoutinesCorrect) {
  // Verify BothBG routines are correctly flagged in the registry.
  // These routines draw to both BG1 and BG2 simultaneously.
  auto& reg = DrawRoutineRegistry::Get();

  // Routine IDs that should have draws_to_both_bgs flag.
  // Note: routine 2 (kRightwards2x4_1to16) has the flag because the ASM
  // explicitly writes to both $7E2000 and $7E4000 tilemaps.
  // Routine 3 (kRightwards2x4_1to16_BothBG) is single-layer despite its legacy
  // name; USDASM writes it through the active stream pointer only.
  std::vector<int> bothbg_routines = {
      2,   // kRightwards2x4_1to16 (explicitly writes both tilemaps)
      9,   // kDownwards4x2_1to16_BothBG
      17,  // kDiagonalAcute_1to16_BothBG
      18,  // kDiagonalGrave_1to16_BothBG
      19,  // kCorner4x4 (structural, writes both)
      35,  // k4x4Corner_BothBG
      36,  // kWeirdCornerBottom_BothBG
      37,  // kWeirdCornerTop_BothBG
  };

  for (int rid : bothbg_routines) {
    EXPECT_TRUE(reg.RoutineDrawsToBothBGs(rid))
        << "Routine " << rid << " should have draws_to_both_bgs flag set";
  }

  // Verify some non-BothBG routines are NOT flagged
  std::vector<int> non_bothbg = {0, 1, 3, 4, 5, 6, 16, 38, 39, 97};
  for (int rid : non_bothbg) {
    EXPECT_FALSE(reg.RoutineDrawsToBothBGs(rid))
        << "Routine " << rid << " should NOT have draws_to_both_bgs flag";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParityWaterObjectsLayerCorrect) {
  // Water overlay objects should be routable to BG2 via layer assignment.
  // Objects 0xC8 (water floor), 0xD8, 0xD9, 0xDA (flood water) are water overlays.
  // They are in the pit/mask list which requires BG2 layer for transparency.

  auto& reg = DrawRoutineRegistry::Get();

  // Water objects should have valid routines
  for (int id : {0xC8, 0xD8, 0xD9, 0xDA}) {
    int rid = reg.GetRoutineIdForObject(id);
    EXPECT_GE(rid, 0) << "Water object 0x" << std::hex << id
                      << " must have routine";

    // Water objects should NOT be BothBG (they only draw to their assigned layer)
    if (rid >= 0) {
      EXPECT_FALSE(reg.RoutineDrawsToBothBGs(rid))
          << "Water object 0x" << std::hex << id << " (routine " << rid
          << ") should not be BothBG";
    }
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParityType3WaterFaceRoutines) {
  // Type 3 water face objects have specific routines
  auto& reg = DrawRoutineRegistry::Get();

  EXPECT_EQ(reg.GetRoutineIdForObject(0xF80), 94);  // EmptyWaterFace
  EXPECT_EQ(reg.GetRoutineIdForObject(0xF81), 95);  // SpittingWaterFace
  EXPECT_EQ(reg.GetRoutineIdForObject(0xF82), 96);  // DrenchingWaterFace
}

TEST_F(ObjectDrawingComprehensiveTest, ParitySubtype1TileCountsComplete) {
  // Every drawable subtype 1 object must have a non-zero tile count. The
  // DrawNothing wall-moved checks intentionally have no tile payload.
  ObjectParser parser(rom_.get());

  for (int id = 0x00; id <= 0xF7; ++id) {
    auto info = parser.GetObjectSubtype(id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << id;
    if (IsLogicOnlySubtype1Object(id)) {
      EXPECT_EQ(info->max_tile_count, 0)
          << "Logic-only subtype 1 object 0x" << std::hex << id
          << " should have zero tile count";
    } else {
      EXPECT_GT(info->max_tile_count, 0)
          << "Subtype 1 object 0x" << std::hex << id << " has zero tile count";
    }
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParitySubtype2TileCountsComplete) {
  ObjectParser parser(rom_.get());

  for (int id = 0x100; id <= 0x13F; ++id) {
    auto info = parser.GetObjectSubtype(id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << id;
    EXPECT_GT(info->max_tile_count, 0)
        << "Subtype 2 object 0x" << std::hex << id << " has zero tile count";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParitySubtype3TileCountsComplete) {
  ObjectParser parser(rom_.get());

  for (int id = 0xF80; id <= 0xFFF; ++id) {
    auto info = parser.GetObjectSubtype(id);
    ASSERT_TRUE(info.ok()) << "Failed for ID 0x" << std::hex << id;
    EXPECT_GT(info->max_tile_count, 0)
        << "Subtype 3 object 0x" << std::hex << id << " has zero tile count";
  }
}

TEST_F(ObjectDrawingComprehensiveTest, ParityRoomEffectMovingWater) {
  // Moving_Water effect should set BG2 to translucent blend
  RoomLayerManager manager;
  manager.ApplyRoomEffect(EffectKey::Moving_Water);

  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG2_Layout),
            LayerBlendMode::Translucent);
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG2_Objects),
            LayerBlendMode::Translucent);
  // BG1 should remain normal
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG1_Layout),
            LayerBlendMode::Normal);
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG1_Objects),
            LayerBlendMode::Normal);
}

TEST_F(ObjectDrawingComprehensiveTest, ParityRoomEffectTorchShowFloor) {
  // Torch_Show_Floor should darken BG1
  RoomLayerManager manager;
  manager.ApplyRoomEffect(EffectKey::Torch_Show_Floor);

  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG1_Layout),
            LayerBlendMode::Dark);
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG1_Objects),
            LayerBlendMode::Dark);
  // BG2 should remain normal (it's the revealed floor)
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG2_Layout),
            LayerBlendMode::Normal);
}

TEST_F(ObjectDrawingComprehensiveTest, ParityRoomEffectGanonRoom) {
  // Ganon_Room should set BG2 layout to translucent
  RoomLayerManager manager;
  manager.ApplyRoomEffect(EffectKey::Ganon_Room);

  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG2_Layout),
            LayerBlendMode::Translucent);
}

TEST_F(ObjectDrawingComprehensiveTest, ParityRoomEffectNothingIsNoOp) {
  // Nothing/One effects should not change any blend modes
  RoomLayerManager manager;
  manager.ApplyRoomEffect(EffectKey::Effect_Nothing);

  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG1_Layout),
            LayerBlendMode::Normal);
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG1_Objects),
            LayerBlendMode::Normal);
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG2_Layout),
            LayerBlendMode::Normal);
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG2_Objects),
            LayerBlendMode::Normal);
}

TEST_F(ObjectDrawingComprehensiveTest, ParityLayerMergeTranslucent) {
  // LayerMergeType with Layer2Translucent=true should set BG2 blend
  RoomLayerManager manager;
  LayerMergeType merge;
  merge.ID = 4;  // Translucent
  merge.Layer2Translucent = true;
  merge.Layer2OnTop = false;
  merge.Layer2Visible = true;
  manager.ApplyLayerMerging(merge);

  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG2_Layout),
            LayerBlendMode::Translucent);
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG2_Objects),
            LayerBlendMode::Translucent);
}

TEST_F(ObjectDrawingComprehensiveTest, ParityLayerMergeDarkRoom) {
  // DarkRoom merge (ID 0x08) should darken BG1
  RoomLayerManager manager;
  LayerMergeType merge;
  merge.ID = 0x08;  // DarkRoom
  merge.Layer2Translucent = false;
  merge.Layer2OnTop = false;
  merge.Layer2Visible = false;
  manager.ApplyLayerMerging(merge);

  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG1_Layout),
            LayerBlendMode::Dark);
  EXPECT_EQ(manager.GetLayerBlendMode(LayerType::BG1_Objects),
            LayerBlendMode::Dark);
}

TEST_F(ObjectDrawingComprehensiveTest, ParityObjectDrawerFallback) {
  // Objects with empty tile payloads should not crash
  std::vector<uint8_t> test_gfx(0x10000, 0);
  ObjectDrawer drawer(rom_.get(), 0, test_gfx.data());
  drawer.InitializeDrawRoutines();

  gfx::BackgroundBuffer bg1(64, 64);
  gfx::BackgroundBuffer bg2(64, 64);
  std::vector<uint8_t> bg_data(64 * 64, 0xFF);
  bg1.bitmap().Create(64, 64, 8, bg_data);
  bg2.bitmap().Create(64, 64, 8, bg_data);

  gfx::PaletteGroup dummy_palette;

  // Object with no tiles loaded should return OK (skip gracefully)
  RoomObject obj(0x00, 0, 0, 0, 0);
  auto status = drawer.DrawObject(obj, bg1, bg2, dummy_palette, nullptr);
  EXPECT_TRUE(status.ok()) << "DrawObject should not fail with empty tiles";
}

TEST_F(ObjectDrawingComprehensiveTest,
       ObjectListSurfaceSyncHonorsPaddedRowPitch) {
  constexpr int kWidth = 17;
  constexpr int kHeight = 3;

  gfx::BackgroundBuffer bg1(kWidth, kHeight);
  gfx::BackgroundBuffer bg2(kWidth, kHeight);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  ASSERT_NE(bg1.bitmap().surface(), nullptr);
  ASSERT_NE(bg2.bitmap().surface(), nullptr);
  ASSERT_GE(bg1.bitmap().surface()->pitch, bg1.bitmap().width());
  ASSERT_GE(bg2.bitmap().surface()->pitch, bg2.bitmap().width());
  if (bg1.bitmap().surface()->pitch == bg1.bitmap().width() ||
      bg2.bitmap().surface()->pitch == bg2.bitmap().width()) {
    GTEST_SKIP() << "SDL backend did not pad the indexed surface rows";
  }

  auto prepare_bitmap = [](gfx::Bitmap& bitmap, uint8_t seed) {
    auto& data = bitmap.mutable_data();
    ASSERT_EQ(data.size(), static_cast<size_t>(bitmap.width()) *
                               static_cast<size_t>(bitmap.height()));
    for (int y = 0; y < bitmap.height(); ++y) {
      for (int x = 0; x < bitmap.width(); ++x) {
        data[static_cast<size_t>(y * bitmap.width() + x)] =
            static_cast<uint8_t>(seed + y * 32 + x);
      }
    }

    SDL_LockSurface(bitmap.surface());
    std::memset(bitmap.surface()->pixels, 0xEE,
                static_cast<size_t>(bitmap.surface()->pitch) *
                    static_cast<size_t>(bitmap.surface()->h));
    SDL_UnlockSurface(bitmap.surface());
    bitmap.set_modified(true);
  };

  prepare_bitmap(bg1.bitmap(), 0x10);
  prepare_bitmap(bg2.bitmap(), 0x80);

  ObjectDrawer drawer(rom_.get(), /*room_id=*/0);
  gfx::PaletteGroup palette_group;
  ASSERT_TRUE(drawer.DrawObjectList({}, bg1, bg2, palette_group).ok());

  auto expect_surface_matches = [](const gfx::Bitmap& bitmap) {
    SDL_LockSurface(bitmap.surface());
    const auto* pixels = static_cast<const uint8_t*>(bitmap.surface()->pixels);
    for (int y = 0; y < bitmap.height(); ++y) {
      for (int x = 0; x < bitmap.width(); ++x) {
        EXPECT_EQ(pixels[y * bitmap.surface()->pitch + x],
                  bitmap.at(y * bitmap.width() + x))
            << "mismatch at (" << x << ", " << y << ")";
      }
      for (int x = bitmap.width(); x < bitmap.surface()->pitch; ++x) {
        EXPECT_EQ(pixels[y * bitmap.surface()->pitch + x], 0xEE)
            << "surface padding was overwritten at row " << y;
      }
    }
    SDL_UnlockSurface(bitmap.surface());
  };

  expect_surface_matches(bg1.bitmap());
  expect_surface_matches(bg2.bitmap());
}

}  // namespace zelda3
}  // namespace yaze
