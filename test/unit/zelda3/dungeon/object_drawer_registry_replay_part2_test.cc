#include "unit/zelda3/dungeon/object_drawer_registry_replay_test_support.h"

namespace yaze::zelda3 {
namespace {

using namespace object_drawer_replay_support;

TEST(ObjectDrawerRegistryReplayTest,
     Corner4x4BothBGMatchesUsdasm4x4ColumnMajor) {
  ScopedCustomObjectsFlag disable_custom(false);

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0108, /*x=*/6, /*y=*/7, /*size=*/0,
      RoomObject::LayerType::BG1, MakeSequentialTiles(/*count=*/16));

  const auto bg1_trace = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2_trace = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);

  const auto expected =
      MakeColumnMajorSnapshot(/*x=*/6, /*y=*/7, /*width=*/4, /*height=*/4,
                              /*start_tile_id=*/0);

  ExpectTraceMatchesSnapshot(bg1_trace, expected);
  ExpectTraceMatchesSnapshot(bg2_trace, expected);
}

TEST(ObjectDrawerRegistryReplayTest,
     WallCornerUsesBuiltInRoutineWithoutCustomObjectContext) {
  ScopedCustomObjectsFlag custom_enabled(true);

  auto& manager = CustomObjectManager::Get();
  const auto previous_state = manager.SnapshotState();
  struct RestoreManagerState {
    CustomObjectManager& manager;
    CustomObjectManager::State previous_state;
    ~RestoreManagerState() { manager.RestoreState(previous_state); }
  } restore{manager, previous_state};

  // Simulate an editor/runtime context where custom-object mode is enabled
  // but no project custom-object folder/mapping has been configured.
  manager.ClearObjectFileMap();
  manager.Initialize("");

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0100, /*x=*/20, /*y=*/30, /*size=*/0,
      RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/16, /*start_tile_id=*/400));

  // USDASM parity guardrail: subtype-2 wall corners stay on the vanilla 4x4
  // column-major path.
  const auto bg1_trace = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto expected =
      MakeColumnMajorSnapshot(/*x=*/20, /*y=*/30, /*width=*/4, /*height=*/4,
                              /*start_tile_id=*/400);
  ExpectTraceMatchesSnapshot(bg1_trace, expected);
  EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG2).empty());
}

TEST(ObjectDrawerRegistryReplayTest,
     WallCornerUsesBuiltInRoutineWithCustomAssetFolder) {
  ScopedCustomObjectsFlag custom_enabled(true);

  auto& manager = CustomObjectManager::Get();
  const auto previous_state = manager.SnapshotState();
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto temp_dir = std::filesystem::temp_directory_path() /
                        ("yaze_wall_corner_folder_only_" +
                         std::to_string(static_cast<long long>(nonce)));

  struct RestoreManagerStateAndCleanup {
    CustomObjectManager& manager;
    CustomObjectManager::State previous_state;
    std::filesystem::path temp_dir;
    ~RestoreManagerStateAndCleanup() {
      manager.RestoreState(previous_state);
      std::filesystem::remove_all(temp_dir);
    }
  } restore{manager, previous_state, temp_dir};

  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  manager.Initialize(temp_dir.string());
  manager.ClearObjectFileMap();

  // A custom-object folder must not remap vanilla 0x100..0x103 wall corners.
  WriteBinaryFile(temp_dir / "track_corner_TL.bin",
                  MakeSingleTileCustomObjectBinary(
                      /*rel_x=*/0, /*rel_y=*/0, /*tile_word=*/0x0001));
  WriteBinaryFile(temp_dir / "track_corner_TR.bin",
                  MakeSingleTileCustomObjectBinary(
                      /*rel_x=*/1, /*rel_y=*/0, /*tile_word=*/0x0002));
  WriteBinaryFile(temp_dir / "track_corner_BL.bin",
                  MakeSingleTileCustomObjectBinary(
                      /*rel_x=*/0, /*rel_y=*/1, /*tile_word=*/0x0003));
  WriteBinaryFile(temp_dir / "track_corner_BR.bin",
                  MakeSingleTileCustomObjectBinary(
                      /*rel_x=*/1, /*rel_y=*/1, /*tile_word=*/0x0004));

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0100, /*x=*/20, /*y=*/30, /*size=*/0,
      RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/16, /*start_tile_id=*/500));
  const auto bg1_trace = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto expected =
      MakeColumnMajorSnapshot(/*x=*/20, /*y=*/30, /*width=*/4, /*height=*/4,
                              /*start_tile_id=*/500);
  ExpectTraceMatchesSnapshot(bg1_trace, expected);
}

TEST(ObjectDrawerRegistryReplayTest,
     WallCornersIgnoreConfiguredTrackCornerFiles) {
  ScopedCustomObjectsFlag custom_enabled(true);

  auto& manager = CustomObjectManager::Get();
  const auto previous_state = manager.SnapshotState();
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto temp_dir = std::filesystem::temp_directory_path() /
                        ("yaze_wall_corner_track_map_" +
                         std::to_string(static_cast<long long>(nonce)));

  struct RestoreManagerStateAndCleanup {
    CustomObjectManager& manager;
    CustomObjectManager::State previous_state;
    std::filesystem::path temp_dir;
    ~RestoreManagerStateAndCleanup() {
      manager.RestoreState(previous_state);
      std::filesystem::remove_all(temp_dir);
    }
  } restore{manager, previous_state, temp_dir};

  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));
  manager.Initialize(temp_dir.string());
  manager.ClearObjectFileMap();

  WriteBinaryFile(temp_dir / "track_corner_TL.bin",
                  MakeSingleTileCustomObjectBinary(
                      /*rel_x=*/0, /*rel_y=*/0, /*tile_word=*/0x0001));
  WriteBinaryFile(temp_dir / "track_corner_TR.bin",
                  MakeSingleTileCustomObjectBinary(
                      /*rel_x=*/1, /*rel_y=*/0, /*tile_word=*/0x0002));
  WriteBinaryFile(temp_dir / "track_corner_BL.bin",
                  MakeSingleTileCustomObjectBinary(
                      /*rel_x=*/0, /*rel_y=*/1, /*tile_word=*/0x0003));
  WriteBinaryFile(temp_dir / "track_corner_BR.bin",
                  MakeSingleTileCustomObjectBinary(
                      /*rel_x=*/1, /*rel_y=*/1, /*tile_word=*/0x0004));
  manager.SetObjectFileMap({{0x31,
                             {"track_LR.bin", "track_UD.bin",
                              "track_corner_TL.bin", "track_corner_TR.bin",
                              "track_corner_BL.bin", "track_corner_BR.bin"}}});

  struct WallCornerCase {
    int16_t object_id;
  };

  const std::vector<WallCornerCase> cases = {
      {0x0100},
      {0x0101},
      {0x0102},
      {0x0103},
  };

  std::unordered_map<int16_t, std::vector<ObjectDrawer::TileTrace>>
      vanilla_traces;

  {
    ScopedCustomObjectsFlag custom_disabled(false);
    for (const auto& tc : cases) {
      SCOPED_TRACE(tc.object_id);
      EXPECT_TRUE(manager.ResolveFilename(tc.object_id, /*subtype=*/0).empty());

      auto trace = ReplayObjectTrace(
          tc.object_id, /*x=*/20, /*y=*/30, /*size=*/0,
          RoomObject::LayerType::BG1,
          MakeSequentialTiles(/*count=*/16, /*start_tile_id=*/400));
      // Vanilla path for 0x100..0x103 is a routine-driven multi-tile draw,
      // while the custom override fixture draws a single tile.
      EXPECT_GT(trace.size(), 1u);
      vanilla_traces[tc.object_id] = trace;
    }
  }

  for (const auto& tc : cases) {
    SCOPED_TRACE(tc.object_id);
    EXPECT_TRUE(manager.ResolveFilename(tc.object_id, /*subtype=*/0).empty());
    auto trace = ReplayObjectTrace(
        tc.object_id, /*x=*/20, /*y=*/30, /*size=*/0,
        RoomObject::LayerType::BG1,
        MakeSequentialTiles(/*count=*/16, /*start_tile_id=*/400));
    const auto it = vanilla_traces.find(tc.object_id);
    ASSERT_NE(it, vanilla_traces.end());
    ASSERT_EQ(trace.size(), it->second.size());
    for (size_t index = 0; index < trace.size(); ++index) {
      EXPECT_EQ(trace[index].object_id, it->second[index].object_id);
      EXPECT_EQ(trace[index].size, it->second[index].size);
      EXPECT_EQ(trace[index].layer, it->second[index].layer);
      EXPECT_EQ(trace[index].x_tile, it->second[index].x_tile);
      EXPECT_EQ(trace[index].y_tile, it->second[index].y_tile);
      EXPECT_EQ(trace[index].tile_id, it->second[index].tile_id);
      EXPECT_EQ(trace[index].flags, it->second[index].flags);
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     RightwardsCornerVariantsMatchUsdasmTileOrientation) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 5;
  constexpr int kY = 7;
  constexpr uint8_t kSize = 0;  // count = size + 10
  constexpr int kCount = 10;

  auto top_trace = ReplayObjectTrace(
      /*object_id=*/0x002F, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/6));
  auto bottom_trace = ReplayObjectTrace(
      /*object_id=*/0x0030, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/6));

  const auto top_bg1 =
      FilterTraceByLayer(top_trace, RoomObject::LayerType::BG1);
  const auto bottom_bg1 =
      FilterTraceByLayer(bottom_trace, RoomObject::LayerType::BG1);

  std::vector<SnapshotTileWrite> expected_top;
  std::vector<SnapshotTileWrite> expected_bottom;
  expected_top.reserve((kCount * 2) + 8);
  expected_bottom.reserve((kCount * 2) + 8);

  // USDASM:
  // - $01:8FBD (top corners): body uses top=tile3, bottom=tile0.
  // - $01:9001 (bottom corners): mirrored body uses top=tile0, bottom=tile3.
  // Both variants draw a two-column opening cap, size+10 body columns, and a
  // two-column closing cap. The routine-name suffix describes that size+13
  // extent; it is not an X offset.
  expected_top.push_back({kX, kY, 1});
  expected_top.push_back({kX + 1, kY, 2});
  expected_top.push_back({kX, kY + 1, 0});
  expected_top.push_back({kX + 1, kY + 1, 0});

  expected_bottom.push_back({kX, kY + 1, 1});
  expected_bottom.push_back({kX + 1, kY + 1, 2});
  expected_bottom.push_back({kX, kY, 0});
  expected_bottom.push_back({kX + 1, kY, 0});

  for (int s = 0; s < kCount; ++s) {
    const int x = kX + 2 + s;

    expected_top.push_back({x, kY, 3});
    expected_top.push_back({x, kY + 1, 0});

    expected_bottom.push_back({x, kY + 1, 3});
    expected_bottom.push_back({x, kY, 0});
  }

  expected_top.push_back({kX + kCount + 2, kY, 4});
  expected_top.push_back({kX + kCount + 3, kY, 5});
  expected_top.push_back({kX + kCount + 2, kY + 1, 0});
  expected_top.push_back({kX + kCount + 3, kY + 1, 0});

  expected_bottom.push_back({kX + kCount + 2, kY + 1, 4});
  expected_bottom.push_back({kX + kCount + 3, kY + 1, 5});
  expected_bottom.push_back({kX + kCount + 2, kY, 0});
  expected_bottom.push_back({kX + kCount + 3, kY, 0});

  ExpectTraceMatchesSnapshot(top_bg1, expected_top);
  ExpectTraceMatchesSnapshot(bottom_bg1, expected_bottom);
}

TEST(ObjectDrawerRegistryReplayTest,
     DownwardsCornerVariantsMatchUsdasmTileOrientation) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 6;
  constexpr int kY = 8;
  constexpr uint8_t kSize = 0;  // count = size + 10
  constexpr int kCount = 10;

  auto left_trace = ReplayObjectTrace(
      /*object_id=*/0x006C, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/6));
  auto right_trace = ReplayObjectTrace(
      /*object_id=*/0x006D, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/6));

  const auto left_bg1 =
      FilterTraceByLayer(left_trace, RoomObject::LayerType::BG1);
  const auto right_bg1 =
      FilterTraceByLayer(right_trace, RoomObject::LayerType::BG1);

  std::vector<SnapshotTileWrite> expected_left;
  std::vector<SnapshotTileWrite> expected_right;
  expected_left.reserve((kCount * 2) + 8);
  expected_right.reserve((kCount * 2) + 8);

  // USDASM:
  // - $01:9045 (left corners): optional top 2x2 cap, then body uses
  //   left=tile3/right=tile0, then a bottom 2x2 cap.
  // - $01:908F (right corners): mirrored variant with body using
  //   left=tile0/right=tile3 and matching 2x2 caps.
  //
  // On a blank destination the opening cap is emitted, so the body begins two
  // rows below the anchor. The routine-name suffix describes the size+12
  // extent; it is not an X offset.
  expected_left.push_back({kX, kY, 1});
  expected_left.push_back({kX, kY + 1, 2});
  expected_left.push_back({kX + 1, kY, 0});
  expected_left.push_back({kX + 1, kY + 1, 0});

  expected_right.push_back({kX + 1, kY, 1});
  expected_right.push_back({kX + 1, kY + 1, 2});
  expected_right.push_back({kX, kY, 0});
  expected_right.push_back({kX, kY + 1, 0});

  for (int s = 0; s < kCount; ++s) {
    const int y = kY + 2 + s;

    expected_left.push_back({kX, y, 3});
    expected_left.push_back({kX + 1, y, 0});

    expected_right.push_back({kX + 1, y, 3});
    expected_right.push_back({kX, y, 0});
  }

  expected_left.push_back({kX, kY + 2 + kCount, 4});
  expected_left.push_back({kX, kY + 3 + kCount, 5});
  expected_left.push_back({kX + 1, kY + 2 + kCount, 0});
  expected_left.push_back({kX + 1, kY + 3 + kCount, 0});

  expected_right.push_back({kX + 1, kY + 2 + kCount, 4});
  expected_right.push_back({kX + 1, kY + 3 + kCount, 5});
  expected_right.push_back({kX, kY + 2 + kCount, 0});
  expected_right.push_back({kX, kY + 3 + kCount, 0});

  ExpectTraceMatchesSnapshot(left_bg1, expected_left);
  ExpectTraceMatchesSnapshot(right_bg1, expected_right);
}

TEST(ObjectDrawerRoutineSnapshotHarnessTest,
     RepresentativeObjectsMatchRoutineSnapshots) {
  ScopedCustomObjectsFlag disable_custom(false);

  struct SnapshotReplayCase {
    const char* name = nullptr;
    int16_t object_id = 0;
    uint8_t size = 0;
    int x = 0;
    int y = 0;
    RoomObject::LayerType layer = RoomObject::LayerType::BG1;
    int tile_count = 0;
    std::vector<SnapshotTileWrite> expected_bg1;
    bool expect_bg2_mirror = false;
  };

  std::vector<SnapshotReplayCase> cases;
  cases.push_back(
      {.name = "Corner4x4BothBG",
       .object_id = 0x0108,
       .size = 0,
       .x = 4,
       .y = 5,
       .layer = RoomObject::LayerType::BG1,
       .tile_count = 16,
       .expected_bg1 = MakeColumnMajorSnapshot(
           /*x=*/4, /*y=*/5, /*width=*/4, /*height=*/4, /*start_tile_id=*/0),
       .expect_bg2_mirror = true});
  cases.push_back(
      {.name = "WeirdCornerBottomBothBG",
       .object_id = 0x0110,
       .size = 0,
       .x = 8,
       .y = 9,
       .layer = RoomObject::LayerType::BG1,
       .tile_count = 12,
       .expected_bg1 = MakeColumnMajorSnapshot(
           /*x=*/8, /*y=*/9, /*width=*/3, /*height=*/4, /*start_tile_id=*/0),
       .expect_bg2_mirror = true});
  cases.push_back(
      {.name = "WeirdCornerTopBothBG",
       .object_id = 0x0114,
       .size = 0,
       .x = 10,
       .y = 11,
       .layer = RoomObject::LayerType::BG1,
       .tile_count = 12,
       .expected_bg1 = MakeColumnMajorSnapshot(
           /*x=*/10, /*y=*/11, /*width=*/4, /*height=*/3, /*start_tile_id=*/0),
       .expect_bg2_mirror = true});
  cases.push_back(
      {.name = "Bed4x5",
       .object_id = 0x0122,
       .size = 0,
       .x = 6,
       .y = 7,
       .layer = RoomObject::LayerType::BG1,
       .tile_count = 20,
       .expected_bg1 = MakeRowMajorSnapshot(
           /*x=*/6, /*y=*/7, /*width=*/4, /*height=*/5, /*start_tile_id=*/0)});
  cases.push_back({.name = "Rightwards3x6",
                   .object_id = 0x012C,
                   .size = 0,
                   .x = 12,
                   .y = 13,
                   .layer = RoomObject::LayerType::BG1,
                   .tile_count = 18,
                   .expected_bg1 = MakeColumnMajorSnapshot(
                       /*x=*/12, /*y=*/13, /*width=*/6, /*height=*/3,
                       /*start_tile_id=*/0)});
  cases.push_back({.name = "Waterfall48",
                   .object_id = 0x0048,
                   .size = 0,
                   .x = 2,
                   .y = 3,
                   .layer = RoomObject::LayerType::BG1,
                   .tile_count = 9,
                   .expected_bg1 = std::vector<SnapshotTileWrite>{{2, 3, 0},
                                                                  {2, 4, 1},
                                                                  {2, 5, 2},
                                                                  {3, 3, 3},
                                                                  {3, 4, 4},
                                                                  {3, 5, 5},
                                                                  {4, 3, 3},
                                                                  {4, 4, 4},
                                                                  {4, 5, 5},
                                                                  {5, 3, 6},
                                                                  {5, 4, 7},
                                                                  {5, 5, 8}}});

  for (const auto& tc : cases) {
    SCOPED_TRACE(tc.name);
    auto trace = ReplayObjectTrace(tc.object_id, tc.x, tc.y, tc.size, tc.layer,
                                   MakeSequentialTiles(tc.tile_count));
    const auto bg1_trace =
        FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
    ExpectTraceMatchesSnapshot(bg1_trace, tc.expected_bg1);

    const auto bg2_trace =
        FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
    if (tc.expect_bg2_mirror) {
      ExpectTraceMatchesSnapshot(bg2_trace, tc.expected_bg1);
    } else {
      EXPECT_TRUE(bg2_trace.empty());
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest, Bed4x5UsesUsdasmRowMajorOrder) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  RoomObject obj(0x0122, /*x=*/10, /*y=*/20, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 20; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                       false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 20u);

  auto key = [](int x, int y) {
    return (y << 8) | x;
  };
  std::unordered_map<int, uint16_t> by_pos;
  by_pos.reserve(trace.size());
  for (const auto& t : trace) {
    by_pos[key(t.x_tile, t.y_tile)] = t.tile_id;
  }

  for (int y = 0; y < 5; ++y) {
    for (int x = 0; x < 4; ++x) {
      EXPECT_EQ(by_pos[key(10 + x, 20 + y)], static_cast<uint16_t>(y * 4 + x))
          << "x=" << x << " y=" << y;
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     Rightwards3x6UsesUsdasmSixByThreeColumnMajor) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  RoomObject obj(0x012C, /*x=*/8, /*y=*/9, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 18; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                       false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 18u);

  auto key = [](int x, int y) {
    return (y << 8) | x;
  };
  std::unordered_map<int, uint16_t> by_pos;
  by_pos.reserve(trace.size());
  for (const auto& t : trace) {
    by_pos[key(t.x_tile, t.y_tile)] = t.tile_id;
  }

  for (int x = 0; x < 6; ++x) {
    for (int y = 0; y < 3; ++y) {
      EXPECT_EQ(by_pos[key(8 + x, 9 + y)], static_cast<uint16_t>(x * 3 + y))
          << "x=" << x << " y=" << y;
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest, Waterfall47UsesStartMiddleEndTileBlocks) {
  // Mirrors the Waterfall48 test below. Vanilla `RoomDraw_Waterfall47`
  // ($01:9466) draws three vertical 1x5 columns: the left column
  // consumes tile slots 0..4, the middle column block (which repeats
  // by `(size+1)*2`) consumes tile slots 5..9, and the right column
  // consumes tile slots 10..14. With size=0 the middle block repeats
  // twice, producing a 4-column-by-5-row trace = 20 tiles.
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  RoomObject obj(0x0047, /*x=*/5, /*y=*/6, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 15; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(200 + i),
                                       /*pal=*/2, false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 20u);  // 4 columns x 5 rows

  auto key = [](int x, int y) {
    return (y << 8) | x;
  };
  std::unordered_map<int, uint16_t> by_pos;
  by_pos.reserve(trace.size());
  for (const auto& t : trace) {
    by_pos[key(t.x_tile, t.y_tile)] = t.tile_id;
  }

  // Left column (x=5): tiles 0..4
  for (int row = 0; row < 5; ++row) {
    EXPECT_EQ(by_pos[key(5, 6 + row)], 200 + row) << "left column row " << row;
  }
  // Middle columns (x=6, 7): tiles 5..9 each
  for (int x = 6; x <= 7; ++x) {
    for (int row = 0; row < 5; ++row) {
      EXPECT_EQ(by_pos[key(x, 6 + row)], 200 + 5 + row)
          << "middle column x=" << x << " row " << row;
    }
  }
  // Right column (x=8): tiles 10..14
  for (int row = 0; row < 5; ++row) {
    EXPECT_EQ(by_pos[key(8, 6 + row)], 200 + 10 + row)
        << "right column row " << row;
  }
}

TEST(ObjectDrawerRegistryReplayTest, Waterfall48UsesStartMiddleEndTileBlocks) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  RoomObject obj(0x0048, /*x=*/5, /*y=*/6, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 9; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(100 + i),
                                       /*pal=*/2, false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 12u);  // 4 columns x 3 rows

  auto key = [](int x, int y) {
    return (y << 8) | x;
  };
  std::unordered_map<int, uint16_t> by_pos;
  by_pos.reserve(trace.size());
  for (const auto& t : trace) {
    by_pos[key(t.x_tile, t.y_tile)] = t.tile_id;
  }

  EXPECT_EQ(by_pos[key(5, 6)], 100);
  EXPECT_EQ(by_pos[key(5, 7)], 101);
  EXPECT_EQ(by_pos[key(5, 8)], 102);

  for (int x = 6; x <= 7; ++x) {
    EXPECT_EQ(by_pos[key(x, 6)], 103);
    EXPECT_EQ(by_pos[key(x, 7)], 104);
    EXPECT_EQ(by_pos[key(x, 8)], 105);
  }

  EXPECT_EQ(by_pos[key(8, 6)], 106);
  EXPECT_EQ(by_pos[key(8, 7)], 107);
  EXPECT_EQ(by_pos[key(8, 8)], 108);
}

TEST(ObjectDrawerRegistryReplayTest,
     RupeeFloorMatchesUsdasmSparseFiveByEightPattern) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 7;
  constexpr int kY = 11;
  constexpr uint16_t kTopTile = 0x500;
  const auto tiles = MakeSequentialTiles(2, kTopTile);

  for (const auto layer :
       {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
    SCOPED_TRACE(static_cast<int>(layer));
    const auto trace = ReplayObjectTrace(
        /*object_id=*/0x0F92, kX, kY, /*size=*/0, layer, tiles);
    ASSERT_EQ(trace.size(), 18u);
    EXPECT_EQ(FilterTraceByLayer(trace, layer).size(), 18u);
    const auto other_layer = layer == RoomObject::LayerType::BG1
                                 ? RoomObject::LayerType::BG2
                                 : RoomObject::LayerType::BG1;
    EXPECT_TRUE(FilterTraceByLayer(trace, other_layer).empty());

    size_t index = 0;
    for (int col = 0; col < 3; ++col) {
      const int x = kX + col * 2;
      for (int row : {0, 3, 6}) {
        ASSERT_LT(index, trace.size());
        EXPECT_EQ(trace[index].x_tile, x);
        EXPECT_EQ(trace[index].y_tile, kY + row);
        EXPECT_EQ(trace[index].tile_id, kTopTile);
        ++index;
      }
      for (int row : {1, 4, 7}) {
        ASSERT_LT(index, trace.size());
        EXPECT_EQ(trace[index].x_tile, x);
        EXPECT_EQ(trace[index].y_tile, kY + row);
        EXPECT_EQ(trace[index].tile_id, kTopTile + 1);
        ++index;
      }
    }
    EXPECT_EQ(index, trace.size());
    ExpectTraceBounds(trace, kX, kY, kX + 4, kY + 7);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     RupeeFloorHidesOnlyWhenCurrentRoomIsCleared) {
  ScopedCustomObjectsFlag disable_custom(false);

  const auto tiles = MakeSequentialTiles(2);
  FakeDungeonState state;

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0F92, /*x=*/3, /*y=*/5, /*size=*/0,
      RoomObject::LayerType::BG1, tiles, &state);
  EXPECT_EQ(trace.size(), 18u) << "uncleared room keeps rupees visible";

  state.cleared_rupee_floor_room_id = 1;
  trace =
      ReplayObjectTrace(/*object_id=*/0x0F92, /*x=*/3, /*y=*/5,
                        /*size=*/0, RoomObject::LayerType::BG1, tiles, &state);
  EXPECT_EQ(trace.size(), 18u) << "another room's flag must not hide rupees";

  state.cleared_rupee_floor_room_id = 0;
  trace =
      ReplayObjectTrace(/*object_id=*/0x0F92, /*x=*/3, /*y=*/5,
                        /*size=*/0, RoomObject::LayerType::BG1, tiles, &state);
  EXPECT_TRUE(trace.empty()) << "current-room cleared state suppresses writes";
}

TEST(ObjectDrawerRegistryReplayTest,
     BombableFloorMatchesUsdasmFourByFourStateMatrices) {
  ScopedCustomObjectsFlag disable_custom(false);

  // RoomDraw_BombableFloor opens only in the room named by its
  // `CMP.w #$0065` operand at $01:B3E3. Oracle of Secrets patches it to 0xAD.
  constexpr int kVanillaRoomId = 0x65;
  constexpr int kPatchedRoomId = 0xAD;
  const std::vector<std::pair<int, uint16_t>> kOraclePatch = {
      {0xB3E3, 0xADC9}};  // C9 AD 00: CMP.w #$00AD
  constexpr int kX = 9;
  constexpr int kY = 11;
  constexpr std::array<int, 16> kPayloadIndexByPosition = {
      0, 2, 4, 6, 1, 3, 5, 7, 8, 10, 12, 14, 9, 11, 13, 15};
  const auto tiles = MakeSequentialTiles(32);
  FakeDungeonState state;

  auto assert_state = [&](const std::vector<ObjectDrawer::TileTrace>& trace,
                          int state_offset) {
    ASSERT_EQ(trace.size(), 16u);
    ExpectTraceBounds(trace, kX, kY, kX + 3, kY + 3);
    for (int y = 0; y < 4; ++y) {
      for (int x = 0; x < 4; ++x) {
        SCOPED_TRACE(::testing::Message() << "x=" << x << " y=" << y);
        EXPECT_EQ(LastTileIdAt(trace, kX + x, kY + y),
                  state_offset + kPayloadIndexByPosition[y * 4 + x]);
      }
    }
  };
  auto replay = [&](int room_id,
                    const std::vector<std::pair<int, uint16_t>>& rom_words) {
    return ReplayObjectTrace(/*object_id=*/0x0FC7, kX, kY, /*size=*/0,
                             RoomObject::LayerType::BG1, tiles, &state,
                             rom_words, room_id);
  };

  // Flag clear: intact floor.
  assert_state(replay(kPatchedRoomId, kOraclePatch), /*state_offset=*/0);

  // Patched ROM: the floor opens in 0xAD only.
  state.bombed_floor_room_id = kPatchedRoomId;
  assert_state(replay(kPatchedRoomId, kOraclePatch), /*state_offset=*/16);
  assert_state(replay(kPatchedRoomId - 1, kOraclePatch), /*state_offset=*/0);
  // Without the patch the same room keeps the intact floor.
  assert_state(replay(kPatchedRoomId, {}), /*state_offset=*/0);

  // No CMP at $01:B3E3 falls back to vanilla room 0x65.
  state.bombed_floor_room_id = kVanillaRoomId;
  assert_state(replay(kVanillaRoomId, {}), /*state_offset=*/16);
}

TEST(ObjectDrawerRegistryReplayTest,
     LightBeamOnFloorMatchesUsdasmStackedBlocks) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 20;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0FF0, kX, kY, /*size=*/0, RoomObject::LayerType::BG2,
      MakeSequentialTiles(32));
  ASSERT_EQ(trace.size(), 48u);

  for (int tile = 0; tile < 16; ++tile) {
    SCOPED_TRACE(tile);
    const int dx = tile / 4;
    const int dy = tile % 4;

    EXPECT_EQ(trace[tile].x_tile, kX + dx);
    EXPECT_EQ(trace[tile].y_tile, kY + dy);
    EXPECT_EQ(trace[tile].tile_id, tile);

    EXPECT_EQ(trace[16 + tile].x_tile, kX + dx);
    EXPECT_EQ(trace[16 + tile].y_tile, kY + 2 + dy);
    EXPECT_EQ(trace[16 + tile].tile_id, tile)
        << "middle block must reset to obj2376";

    EXPECT_EQ(trace[32 + tile].x_tile, kX + dx);
    EXPECT_EQ(trace[32 + tile].y_tile, kY + 6 + dy);
    EXPECT_EQ(trace[32 + tile].tile_id, 16 + tile)
        << "bottom block must use obj2396";

    EXPECT_EQ(trace[tile].layer,
              static_cast<uint8_t>(RoomObject::LayerType::BG2));
    EXPECT_EQ(trace[16 + tile].layer,
              static_cast<uint8_t>(RoomObject::LayerType::BG2));
    EXPECT_EQ(trace[32 + tile].layer,
              static_cast<uint8_t>(RoomObject::LayerType::BG2));
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     BigLightBeamOnFloorMatchesUsdasmFloorLightGrid) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 20;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0FF1, kX, kY, /*size=*/4, RoomObject::LayerType::BG2,
      MakeSequentialTiles(64));
  ASSERT_EQ(trace.size(), 64u);

  for (int block = 0; block < 4; ++block) {
    const int block_x = (block % 2) * 4;
    const int block_y = (block / 2) * 4;
    for (int tile = 0; tile < 16; ++tile) {
      SCOPED_TRACE(::testing::Message()
                   << "block=" << block << " tile=" << tile);
      const auto& write = trace[block * 16 + tile];
      EXPECT_EQ(write.x_tile, kX + block_x + tile / 4);
      EXPECT_EQ(write.y_tile, kY + block_y + tile % 4);
      EXPECT_EQ(write.tile_id, block * 16 + tile);
      EXPECT_EQ(write.layer, static_cast<uint8_t>(RoomObject::LayerType::BG2));
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     BigLightBeamUsesFixedEastAtticBombedFloorStateWhenAvailable) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kEastAtticRoomId = 0x65;
  constexpr int kX = 10;
  constexpr int kY = 20;
  const auto tiles = MakeSequentialTiles(64);
  FakeDungeonState state;

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0FF1, kX, kY, /*size=*/4, RoomObject::LayerType::BG1,
      tiles, &state);
  EXPECT_TRUE(trace.empty());

  state.bombed_floor_room_id = kEastAtticRoomId - 1;
  trace = ReplayObjectTrace(/*object_id=*/0x0FF1, kX, kY, /*size=*/4,
                            RoomObject::LayerType::BG1, tiles, &state);
  EXPECT_TRUE(trace.empty());

  state.bombed_floor_room_id = kEastAtticRoomId;
  trace = ReplayObjectTrace(/*object_id=*/0x0FF1, kX, kY, /*size=*/4,
                            RoomObject::LayerType::BG1, tiles, &state);
  ASSERT_EQ(trace.size(), 64u);
  for (const auto& write : trace) {
    EXPECT_EQ(write.layer, static_cast<uint8_t>(RoomObject::LayerType::BG1));
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     FloorLightDrawsUnconditionalSizeInvariantGridOnSelectedLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 20;
  for (const auto layer :
       {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
    for (uint8_t size : {uint8_t{0}, uint8_t{1}, uint8_t{13}, uint8_t{15}}) {
      SCOPED_TRACE(::testing::Message() << "layer=" << static_cast<int>(layer)
                                        << " size=" << static_cast<int>(size));
      auto trace = ReplayObjectTrace(/*object_id=*/0x0FF4, kX, kY, size, layer,
                                     MakeSequentialTiles(64));
      ASSERT_EQ(trace.size(), 64u);

      for (int block = 0; block < 4; ++block) {
        const int block_x = (block % 2) * 4;
        const int block_y = (block / 2) * 4;
        for (int tile = 0; tile < 16; ++tile) {
          SCOPED_TRACE(::testing::Message()
                       << "block=" << block << " tile=" << tile);
          const auto& write = trace[block * 16 + tile];
          EXPECT_EQ(write.x_tile, kX + block_x + tile / 4);
          EXPECT_EQ(write.y_tile, kY + block_y + tile % 4);
          EXPECT_EQ(write.tile_id, block * 16 + tile);
          EXPECT_EQ(write.layer, static_cast<uint8_t>(layer));
        }
      }
    }
  }
}

TEST(ObjectDrawerPillarStrideTest, RightwardsPillar2x4Spaced4Uses6TileStride) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  // Object 0x3D maps to RoomDraw_RightwardsPillar2x4spaced4_1to16.
  // With size=1 => count=2 pillars. Each pillar is 2x4 (8 writes).
  RoomObject obj(0x003D, /*x=*/10, /*y=*/20, /*size=*/1, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 8; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                       false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 16u);

  std::set<int> xs;
  for (const auto& t : trace) {
    xs.insert(t.x_tile);
  }

  // Stride is 6 tiles: columns at x=10,11 and x=16,17 (not x=14,15).
  EXPECT_EQ(xs.size(), 4u);
  EXPECT_NE(xs.count(10), 0u);
  EXPECT_NE(xs.count(11), 0u);
  EXPECT_NE(xs.count(16), 0u);
  EXPECT_NE(xs.count(17), 0u);
  EXPECT_EQ(xs.count(14), 0u);
  EXPECT_EQ(xs.count(15), 0u);
}

TEST(ObjectDrawerRegistryReplayTest,
     BuiltInWallRoutingAndDiagonalCountMatchUsdasm) {
  ScopedCustomObjectsFlag disable_custom(false);

  struct Case {
    int16_t object_id;
    size_t expected_bg1_writes;
    size_t expected_bg2_writes;
    bool diagonal;
  };
  const std::array<Case, 6> cases = {{{0x03, 8, 8, false},
                                      {0x05, 0, 8, false},
                                      {0x0C, 0, 30, true},
                                      {0x14, 0, 30, true},
                                      {0x15, 30, 30, true},
                                      {0x20, 30, 30, true}}};

  constexpr int kX = 20;
  constexpr int kY = 20;
  for (const auto& test_case : cases) {
    SCOPED_TRACE(::testing::Message()
                 << "object=0x" << std::hex << test_case.object_id);
    const auto trace = ReplayObjectTrace(test_case.object_id, kX, kY,
                                         /*size=*/0, RoomObject::LayerType::BG2,
                                         MakeSequentialTiles(/*count=*/8));
    const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
    const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
    EXPECT_EQ(bg1.size(), test_case.expected_bg1_writes);
    EXPECT_EQ(bg2.size(), test_case.expected_bg2_writes);

    if (test_case.diagonal) {
      for (const auto* layer_trace : {&bg1, &bg2}) {
        if (layer_trace->empty()) {
          continue;
        }
        const auto [min_it, max_it] =
            std::minmax_element(layer_trace->begin(), layer_trace->end(),
                                [](const auto& lhs, const auto& rhs) {
                                  return lhs.x_tile < rhs.x_tile;
                                });
        EXPECT_EQ(min_it->x_tile, kX);
        EXPECT_EQ(max_it->x_tile, kX + 5);
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     ConditionalEdgeCapsReadTheMatchingLayoutOwner) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(1024 * 1024, 0)).ok());
  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(1);

  struct Case {
    int16_t object_id;
    uint16_t matching_tile_id;
    int edge_dx;
    int edge_dy;
    std::array<uint16_t, 2> opening_tile_ids;
    int opening_tile_count;
  };
  const std::array<Case, 9> cases = {{{0x22, 0x00E2, 0, 0, {0x300, 0}, 1},
                                      {0x23, 0x01DB, 0, 0, {0x300, 0}, 1},
                                      {0x2F, 0x00E2, 0, 0, {0x301, 0x302}, 2},
                                      {0x30, 0x00E2, 0, 1, {0x301, 0x302}, 2},
                                      {0x5F, 0x00E2, 0, 0, {0x300, 0}, 1},
                                      {0x69, 0x00E3, 0, 0, {0x300, 0}, 1},
                                      {0x6C, 0x00E3, 0, 0, {0x301, 0x302}, 2},
                                      {0x6D, 0x00E3, 1, 0, {0x301, 0x302}, 2},
                                      {0x8A, 0x00E3, 0, 0, {0x300, 0}, 1}}};

  constexpr int kX = 20;
  constexpr int kY = 20;
  for (const auto layer :
       {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
    for (const auto& test_case : cases) {
      SCOPED_TRACE(::testing::Message()
                   << "object=0x" << std::hex << test_case.object_id
                   << " layer=" << std::dec << static_cast<int>(layer));

      gfx::BackgroundBuffer object_bg1(512, 512);
      gfx::BackgroundBuffer object_bg2(512, 512);
      gfx::BackgroundBuffer layout_bg1(512, 512);
      gfx::BackgroundBuffer layout_bg2(512, 512);
      for (auto* buffer :
           {&object_bg1, &object_bg2, &layout_bg1, &layout_bg2}) {
        buffer->EnsureBitmapInitialized();
        buffer->bitmap().Fill(255);
        buffer->ClearBuffer();
      }

      auto& matching_layout =
          layer == RoomObject::LayerType::BG2 ? layout_bg2 : layout_bg1;
      matching_layout.SetTileAt(kX + test_case.edge_dx, kY + test_case.edge_dy,
                                test_case.matching_tile_id);

      ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());
      std::vector<ObjectDrawer::TileTrace> trace;
      drawer.SetTraceCollector(&trace, /*trace_only=*/false);

      RoomObject object(test_case.object_id, kX, kY, /*size=*/0,
                        static_cast<uint8_t>(layer));
      object.tiles_loaded_ = true;
      object.tiles_ = MakeSequentialTiles(/*count=*/6,
                                          /*start_tile_id=*/0x300);
      gfx::PaletteGroup palette_group;
      ASSERT_TRUE(drawer
                      .DrawObject(object, object_bg1, object_bg2, palette_group,
                                  /*state=*/nullptr, &layout_bg1, &layout_bg2)
                      .ok());

      const auto layer_trace = FilterTraceByLayer(trace, layer);
      ASSERT_FALSE(layer_trace.empty());
      for (int index = 0; index < test_case.opening_tile_count; ++index) {
        const uint16_t opening_tile_id = test_case.opening_tile_ids[index];
        EXPECT_TRUE(std::none_of(layer_trace.begin(), layer_trace.end(),
                                 [&](const auto& write) {
                                   return write.tile_id == opening_tile_id;
                                 }));
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     ConditionalEdgeCapsPreferPriorObjectWritesOverLayout) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(1024 * 1024, 0)).ok());
  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(1);

  constexpr int kX = 20;
  constexpr int kY = 20;
  for (const bool prior_object_matches : {false, true}) {
    SCOPED_TRACE(::testing::Message()
                 << "prior_object_matches=" << prior_object_matches);

    gfx::BackgroundBuffer object_bg1(512, 512);
    gfx::BackgroundBuffer object_bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    for (auto* buffer : {&object_bg1, &object_bg2, &layout_bg1, &layout_bg2}) {
      buffer->EnsureBitmapInitialized();
      buffer->bitmap().Fill(255);
      buffer->ClearBuffer();
    }
    layout_bg1.SetTileAt(kX, kY, 0x00E2);

    ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());
    gfx::PaletteGroup palette_group;

    RoomObject prior(/*id=*/0x11F, kX, kY, /*size=*/0,
                     RoomObject::LayerType::BG1);
    prior.tiles_loaded_ = true;
    prior.tiles_ = MakeSequentialTiles(/*count=*/4,
                                       /*start_tile_id=*/0x320);
    prior.tiles_[0].id_ = prior_object_matches ? 0x00E2 : 0x0320;
    ASSERT_TRUE(drawer
                    .DrawObject(prior, object_bg1, object_bg2, palette_group,
                                /*state=*/nullptr, &layout_bg1, &layout_bg2)
                    .ok());

    std::vector<ObjectDrawer::TileTrace> trace;
    drawer.SetTraceCollector(&trace, /*trace_only=*/false);
    RoomObject edge(/*id=*/0x22, kX, kY, /*size=*/0,
                    RoomObject::LayerType::BG1);
    edge.tiles_loaded_ = true;
    edge.tiles_ = MakeSequentialTiles(/*count=*/3,
                                      /*start_tile_id=*/0x300);
    ASSERT_TRUE(drawer
                    .DrawObject(edge, object_bg1, object_bg2, palette_group,
                                /*state=*/nullptr, &layout_bg1, &layout_bg2)
                    .ok());

    const bool opening_cap_was_drawn =
        std::any_of(trace.begin(), trace.end(),
                    [](const auto& write) { return write.tile_id == 0x0300; });
    EXPECT_EQ(opening_cap_was_drawn, !prior_object_matches);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     Downwards4x2BothBgUsesUsdasmSizePlusOneRows) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 20;
  for (uint8_t size : {uint8_t{0}, uint8_t{3}, uint8_t{15}}) {
    SCOPED_TRACE(::testing::Message() << "size=" << static_cast<int>(size));

    const auto trace = ReplayObjectTrace(
        /*object_id=*/0x0063, kX, kY, size, RoomObject::LayerType::BG1,
        MakeSequentialTiles(/*count=*/8));
    const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
    const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);

    std::vector<SnapshotTileWrite> expected;
    const int count = static_cast<int>(size) + 1;
    expected.reserve(count * 8);
    for (int block = 0; block < count; ++block) {
      for (int row = 0; row < 2; ++row) {
        for (int column = 0; column < 4; ++column) {
          expected.push_back({kX + column, kY + block * 2 + row,
                              static_cast<uint16_t>(row * 4 + column)});
        }
      }
    }

    ExpectTraceMatchesSnapshot(bg1, expected);
    ExpectTraceMatchesSnapshot(bg2, expected);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     DownwardsDecor4x2Spaced4UsesRowMajorTileOrder) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  // Object 0x65 maps to routine 10.
  RoomObject obj(0x0065, /*x=*/10, /*y=*/20, /*size=*/1, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 8; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                       false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 16u);

  auto key = [](int x, int y) {
    return (y << 8) | x;
  };
  std::unordered_map<int, uint16_t> by_pos;
  by_pos.reserve(trace.size());
  for (const auto& t : trace) {
    by_pos[key(t.x_tile, t.y_tile)] = t.tile_id;
  }

  // Row-major 4x2 at y=20..21
  EXPECT_EQ(by_pos[key(10, 20)], 0);
  EXPECT_EQ(by_pos[key(11, 20)], 1);
  EXPECT_EQ(by_pos[key(12, 20)], 2);
  EXPECT_EQ(by_pos[key(13, 20)], 3);
  EXPECT_EQ(by_pos[key(10, 21)], 4);
  EXPECT_EQ(by_pos[key(11, 21)], 5);
  EXPECT_EQ(by_pos[key(12, 21)], 6);
  EXPECT_EQ(by_pos[key(13, 21)], 7);

  // Second slice uses +6 vertical stride.
  EXPECT_EQ(by_pos[key(10, 26)], 0);
  EXPECT_EQ(by_pos[key(13, 27)], 7);
}

TEST(ObjectDrawerRegistryReplayTest,
     SuperSquare4x4FloorShortTilePayloadFallsBack) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  // Object 0xC8 uses routine 58. Some hacks provide abbreviated tile payloads.
  RoomObject obj(0x00C8, /*x=*/8, /*y=*/8, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  obj.tiles_.push_back(
      gfx::TileInfo(/*id=*/0x2A, /*pal=*/2, false, false, false));

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  EXPECT_FALSE(trace.empty());
}

TEST(ObjectDrawerRegistryReplayTest,
     BigKeyLockUsesObjectDrawerRoomIdAndColumnMajorTiles) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  // Use trace-only mode so we don't need real gfx data.
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, /*room_gfx_buffer=*/nullptr);

  FakeDungeonState state;

  RoomObject lock(0x0F98, /*x=*/10, /*y=*/10, /*size=*/0, /*layer=*/0);
  lock.tiles_loaded_ = true;
  lock.tiles_.clear();
  for (int i = 0; i < 4; ++i) {
    lock.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                        false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(lock, bg1, bg2, palette_group, &state).ok());
  ASSERT_EQ(trace.size(), 4u);
  EXPECT_EQ(state.big_key_lock_queries,
            (std::vector<std::pair<int, int>>{{0x42, 0}}));

  const auto expected = MakeColumnMajorSnapshot(/*x=*/10, /*y=*/10,
                                                /*width=*/2, /*height=*/2,
                                                /*start_tile_id=*/0);
  ExpectTraceMatchesSnapshot(trace, expected);

  state.open_big_key_lock_slots.insert({0x42, 0});
  state.big_key_lock_queries.clear();
  drawer.ResetChestIndex();
  trace.clear();
  ASSERT_TRUE(drawer.DrawObject(lock, bg1, bg2, palette_group, &state).ok());
  EXPECT_TRUE(trace.empty());
  EXPECT_EQ(state.big_key_lock_queries,
            (std::vector<std::pair<int, int>>{{0x42, 0}}));
}

TEST(ObjectDrawerRegistryReplayTest,
     BigKeyLockSharesOrderedRoomEventSlotsWithChests) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0x42, /*room_gfx_buffer=*/nullptr);

  RoomObject chest(0x0F99, /*x=*/2, /*y=*/2, /*size=*/0, /*layer=*/0);
  chest.tiles_loaded_ = true;
  chest.tiles_ = MakeSequentialTiles(/*count=*/4, /*start_tile_id=*/100);

  RoomObject first_lock(0x0F98, /*x=*/10, /*y=*/10, /*size=*/0, /*layer=*/0);
  first_lock.tiles_loaded_ = true;
  first_lock.tiles_ = MakeSequentialTiles(/*count=*/4, /*start_tile_id=*/200);

  RoomObject second_lock(0x0F98, /*x=*/20, /*y=*/20, /*size=*/0, /*layer=*/0);
  second_lock.tiles_loaded_ = true;
  second_lock.tiles_ = MakeSequentialTiles(/*count=*/4, /*start_tile_id=*/300);

  FakeDungeonState state;
  // Slot 0 is the chest, slot 1 is the first lock, and slot 2 is the second.
  state.open_big_key_lock_slots.insert({0x42, 1});

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;
  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(
      drawer.DrawObjectList({chest}, bg1, bg2, palette_group, &state).ok());
  ASSERT_TRUE(drawer
                  .DrawObjectList({first_lock, second_lock}, bg1, bg2,
                                  palette_group, &state,
                                  /*layout_bg1=*/nullptr,
                                  /*reset_room_event_indices=*/false)
                  .ok());

  EXPECT_EQ(state.big_key_lock_queries,
            (std::vector<std::pair<int, int>>{{0x42, 1}, {0x42, 2}}));
  ASSERT_EQ(trace.size(), 8u);
  for (size_t i = 0; i < 4; ++i) {
    EXPECT_EQ(trace[i].object_id, 0x0F99);
  }
  for (size_t i = 4; i < trace.size(); ++i) {
    EXPECT_EQ(trace[i].object_id, 0x0F98);
  }
  ExpectTraceMatchesSnapshot(
      std::vector<ObjectDrawer::TileTrace>(trace.begin() + 4, trace.end()),
      MakeColumnMajorSnapshot(/*x=*/20, /*y=*/20, /*width=*/2, /*height=*/2,
                              /*start_tile_id=*/300));

  // RoomDraw_Chest maintains a separate chest counter, then copies that next
  // value into the shared room-event counter. A chest after a lock therefore
  // resynchronizes (rather than simply incrementing) the next lock slot.
  state.chest_queries.clear();
  state.big_key_lock_queries.clear();
  trace.clear();
  ASSERT_TRUE(drawer
                  .DrawObjectList({first_lock, chest, second_lock}, bg1, bg2,
                                  palette_group, &state)
                  .ok());
  EXPECT_EQ(state.chest_queries, (std::vector<std::pair<int, int>>{{0x42, 0}}));
  EXPECT_EQ(state.big_key_lock_queries,
            (std::vector<std::pair<int, int>>{{0x42, 0}, {0x42, 1}}));
}

TEST(ObjectDrawerRegistryReplayTest,
     ChestOpcodesConsumeOnlyTheirAuthoritativeRoomEventSlots) {
  ScopedCustomObjectsFlag disable_custom(false);

  struct Case {
    int16_t object_id;
    int tile_count;
    int width;
    int height;
    int expected_lock_slot;
    bool queries_chest;
  };
  const std::array cases = {
      Case{0x0F99, 8, 2, 2, 1, true},
      Case{0x0F9A, 4, 2, 2, 0, false},
      Case{0x0FB1, 24, 4, 3, 1, true},
      Case{0x0FB2, 12, 4, 3, 0, false},
  };

  for (const auto& test_case : cases) {
    SCOPED_TRACE(::testing::Message()
                 << "prefix_id=0x" << std::hex << test_case.object_id);

    Rom rom;
    std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
    rom.LoadFromData(dummy_rom);
    ObjectDrawer drawer(&rom, /*room_id=*/0x42,
                        /*room_gfx_buffer=*/nullptr);

    RoomObject prefix(test_case.object_id, /*x=*/2, /*y=*/2, /*size=*/0,
                      /*layer=*/0);
    prefix.tiles_loaded_ = true;
    prefix.tiles_ =
        MakeSequentialTiles(test_case.tile_count, /*start_tile_id=*/100);

    RoomObject lock(0x0F98, /*x=*/20, /*y=*/20, /*size=*/0, /*layer=*/0);
    lock.tiles_loaded_ = true;
    lock.tiles_ = MakeSequentialTiles(/*count=*/4, /*start_tile_id=*/900);

    FakeDungeonState state;
    state.open_big_key_lock_slots.insert({0x42, test_case.expected_lock_slot});

    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    gfx::PaletteGroup palette_group;
    std::vector<ObjectDrawer::TileTrace> trace;
    drawer.SetTraceCollector(&trace, /*trace_only=*/true);

    ASSERT_TRUE(
        drawer.DrawObjectList({prefix, lock}, bg1, bg2, palette_group, &state)
            .ok());
    EXPECT_EQ(state.chest_queries,
              test_case.queries_chest
                  ? (std::vector<std::pair<int, int>>{{0x42, 0}})
                  : (std::vector<std::pair<int, int>>{}));
    EXPECT_EQ(state.big_key_lock_queries,
              (std::vector<std::pair<int, int>>{
                  {0x42, test_case.expected_lock_slot}}));
    ExpectTraceMatchesSnapshot(
        trace, MakeColumnMajorSnapshot(/*x=*/2, /*y=*/2, test_case.width,
                                       test_case.height,
                                       /*start_tile_id=*/100));
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     StatefulBigChestUsesOpenedTilesAndResynchronizesRoomEventSlot) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, /*room_gfx_buffer=*/nullptr);

  RoomObject big_chest(0x0FB1, /*x=*/2, /*y=*/2, /*size=*/0, /*layer=*/0);
  big_chest.tiles_loaded_ = true;
  big_chest.tiles_ = MakeSequentialTiles(/*count=*/24, /*start_tile_id=*/100);

  RoomObject first_lock(0x0F98, /*x=*/20, /*y=*/20, /*size=*/0, /*layer=*/0);
  first_lock.tiles_loaded_ = true;
  first_lock.tiles_ = MakeSequentialTiles(/*count=*/4, /*start_tile_id=*/900);
  RoomObject second_lock(0x0F98, /*x=*/24, /*y=*/24, /*size=*/0, /*layer=*/0);
  second_lock.tiles_loaded_ = true;
  second_lock.tiles_ = MakeSequentialTiles(/*count=*/4, /*start_tile_id=*/904);

  FakeDungeonState state;
  state.open_chest_slots.insert({0x42, 0});
  state.open_big_key_lock_slots.insert({0x42, 0});
  state.open_big_key_lock_slots.insert({0x42, 1});

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;
  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer
                  .DrawObjectList({first_lock, big_chest, second_lock}, bg1,
                                  bg2, palette_group, &state)
                  .ok());
  EXPECT_EQ(state.chest_queries, (std::vector<std::pair<int, int>>{{0x42, 0}}));
  EXPECT_EQ(state.big_key_lock_queries,
            (std::vector<std::pair<int, int>>{{0x42, 0}, {0x42, 1}}));
  ExpectTraceMatchesSnapshot(
      trace, MakeColumnMajorSnapshot(/*x=*/2, /*y=*/2, /*width=*/4,
                                     /*height=*/3, /*start_tile_id=*/112));
}

TEST(ObjectDrawerRegistryReplayTest,
     LegacyBigChestOverrideDoesNotOpenSmallChests) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, /*room_gfx_buffer=*/nullptr);

  RoomObject small_chest(0x0F99, /*x=*/2, /*y=*/2, /*size=*/0, /*layer=*/0);
  small_chest.tiles_loaded_ = true;
  small_chest.tiles_ = MakeSequentialTiles(/*count=*/8, /*start_tile_id=*/100);
  RoomObject big_chest(0x0FB1, /*x=*/10, /*y=*/10, /*size=*/0, /*layer=*/0);
  big_chest.tiles_loaded_ = true;
  big_chest.tiles_ = MakeSequentialTiles(/*count=*/24, /*start_tile_id=*/200);

  FakeDungeonState state;
  state.big_chest_open = true;

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;
  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer
                  .DrawObjectList({small_chest, big_chest}, bg1, bg2,
                                  palette_group, &state)
                  .ok());
  EXPECT_EQ(state.chest_queries,
            (std::vector<std::pair<int, int>>{{0x42, 0}, {0x42, 1}}));
  ASSERT_EQ(trace.size(), 16u);
  ExpectTraceMatchesSnapshot(
      std::vector<ObjectDrawer::TileTrace>(trace.begin(), trace.begin() + 4),
      MakeColumnMajorSnapshot(/*x=*/2, /*y=*/2, /*width=*/2, /*height=*/2,
                              /*start_tile_id=*/100));
  ExpectTraceMatchesSnapshot(
      std::vector<ObjectDrawer::TileTrace>(trace.begin() + 4, trace.end()),
      MakeColumnMajorSnapshot(/*x=*/10, /*y=*/10, /*width=*/4, /*height=*/3,
                              /*start_tile_id=*/212));
}

TEST(ObjectDrawerRegistryReplayTest,
     EmptyWaterFaceUsesStateSensitiveRowsAndTileBlock) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0x42, /*room_gfx_buffer=*/nullptr);

  RoomObject water_face(0x0F80, /*x=*/10, /*y=*/20, /*size=*/0, /*layer=*/0);
  water_face.tiles_loaded_ = true;
  water_face.tiles_.clear();
  for (int i = 0; i < 32; ++i) {
    water_face.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i),
                                              /*pal=*/2, false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  // Default branch: 4x3 using tiles[0..11].
  ASSERT_TRUE(drawer.DrawObject(water_face, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 12u);
  EXPECT_EQ(trace[0].x_tile, 10);
  EXPECT_EQ(trace[0].y_tile, 20);
  EXPECT_EQ(trace[0].tile_id, 0);
  EXPECT_EQ(trace[3].x_tile, 13);
  EXPECT_EQ(trace[3].y_tile, 20);
  EXPECT_EQ(trace[3].tile_id, 3);
  EXPECT_EQ(trace[11].x_tile, 13);
  EXPECT_EQ(trace[11].y_tile, 22);
  EXPECT_EQ(trace[11].tile_id, 11);

  // Door-open state must NOT affect water-face rendering.
  FakeDungeonState unrelated_door_state;
  unrelated_door_state.open_lock_room_id = 0x42;
  trace.clear();
  ASSERT_TRUE(drawer
                  .DrawObject(water_face, bg1, bg2, palette_group,
                              &unrelated_door_state)
                  .ok());
  ASSERT_EQ(trace.size(), 12u);
  EXPECT_EQ(trace[0].tile_id, 0);
  EXPECT_EQ(trace[11].tile_id, 11);

  // Active-water branch: 4x5 using shifted block tiles[12..31].
  FakeDungeonState state;
  state.water_face_active_room_id = 0x42;
  trace.clear();
  ASSERT_TRUE(
      drawer.DrawObject(water_face, bg1, bg2, palette_group, &state).ok());
  ASSERT_EQ(trace.size(), 20u);
  EXPECT_EQ(trace[0].x_tile, 10);
  EXPECT_EQ(trace[0].y_tile, 20);
  EXPECT_EQ(trace[0].tile_id, 12);
  EXPECT_EQ(trace[19].x_tile, 13);
  EXPECT_EQ(trace[19].y_tile, 24);
  EXPECT_EQ(trace[19].tile_id, 31);

  // In a room, only tag2 0x1B or 0x19 lets the face spit (room 0x066 has
  // tag2 0 and stays empty with its flags set).
  for (const auto& [tag2, spits] :
       {std::pair{0x00, false}, std::pair{0x1B, true}, std::pair{0x19, true},
        std::pair{0x1A, false}}) {
    SCOPED_TRACE(::testing::Message() << "tag2=" << tag2);
    drawer.SetRoomTag2(tag2);
    trace.clear();
    ASSERT_TRUE(
        drawer.DrawObject(water_face, bg1, bg2, palette_group, &state).ok());
    EXPECT_EQ(trace.size(), spits ? 20u : 12u);
  }
}

TEST(ObjectDrawerRegistryReplayTest, SpittingWaterFaceDraws4x5RowMajor) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  RoomObject water_face(0x0F81, /*x=*/6, /*y=*/7, /*size=*/0, /*layer=*/0);
  water_face.tiles_loaded_ = true;
  water_face.tiles_.clear();
  for (int i = 0; i < 20; ++i) {
    water_face.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(100 + i),
                                              /*pal=*/2, false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(water_face, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 20u);
  EXPECT_EQ(trace[0].x_tile, 6);
  EXPECT_EQ(trace[0].y_tile, 7);
  EXPECT_EQ(trace[0].tile_id, 100);
  EXPECT_EQ(trace[3].x_tile, 9);
  EXPECT_EQ(trace[3].y_tile, 7);
  EXPECT_EQ(trace[3].tile_id, 103);
  EXPECT_EQ(trace[4].x_tile, 6);
  EXPECT_EQ(trace[4].y_tile, 8);
  EXPECT_EQ(trace[4].tile_id, 104);
  EXPECT_EQ(trace[19].x_tile, 9);
  EXPECT_EQ(trace[19].y_tile, 11);
  EXPECT_EQ(trace[19].tile_id, 119);
}

TEST(ObjectDrawerRegistryReplayTest, DrenchingWaterFaceDraws4x7RowMajor) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  RoomObject water_face(0x0F82, /*x=*/3, /*y=*/5, /*size=*/0, /*layer=*/0);
  water_face.tiles_loaded_ = true;
  water_face.tiles_.clear();
  for (int i = 0; i < 28; ++i) {
    water_face.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(200 + i),
                                              /*pal=*/2, false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(water_face, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 28u);
  EXPECT_EQ(trace[0].x_tile, 3);
  EXPECT_EQ(trace[0].y_tile, 5);
  EXPECT_EQ(trace[0].tile_id, 200);
  EXPECT_EQ(trace[3].x_tile, 6);
  EXPECT_EQ(trace[3].y_tile, 5);
  EXPECT_EQ(trace[3].tile_id, 203);
  EXPECT_EQ(trace[4].x_tile, 3);
  EXPECT_EQ(trace[4].y_tile, 6);
  EXPECT_EQ(trace[4].tile_id, 204);
  EXPECT_EQ(trace[27].x_tile, 6);
  EXPECT_EQ(trace[27].y_tile, 11);
  EXPECT_EQ(trace[27].tile_id, 227);
}

TEST(ObjectDrawerRegistryReplayTest, HammerPegDrawsSingleTwoByTwoAtAnchor) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0F96, kX, kY,
      /*size=*/9, RoomObject::LayerType::BG1, MakeSequentialTiles(/*count=*/4));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  ExpectTraceMatchesSnapshot(bg1, MakeColumnMajorSnapshot(kX, kY, 2, 2, 0));
  EXPECT_TRUE(bg2.empty());
}

TEST(ObjectDrawerRegistryReplayTest, BarCornersDrawSingleTwoByTwoAtAnchor) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  for (int object_id = 0x0FD6; object_id <= 0x0FD9; ++object_id) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << object_id);
    // Size must not stretch the fixed RoomDraw_Rightwards2x2 stamp.
    auto trace = ReplayObjectTrace(object_id, kX, kY,
                                   /*size=*/9, RoomObject::LayerType::BG1,
                                   MakeSequentialTiles(/*count=*/4));

    const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
    const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
    ExpectTraceMatchesSnapshot(bg1, MakeColumnMajorSnapshot(kX, kY, 2, 2, 0));
    EXPECT_TRUE(bg2.empty());
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     TableBowlDrawsFixedFourByTwoRowMajorOnSelectedLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kFirstTile = 0x0240;

  for (uint8_t size : {uint8_t{0}, uint8_t{10}}) {
    for (const auto layer :
         {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
      SCOPED_TRACE(::testing::Message()
                   << "size=" << static_cast<int>(size)
                   << " layer=" << static_cast<int>(layer));

      const auto trace = ReplayObjectTrace(
          /*object_id=*/0x0FDA, kX, kY, size, layer,
          MakeSequentialTiles(/*count=*/8, /*start_tile_id=*/kFirstTile));
      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      const auto& selected = layer == RoomObject::LayerType::BG1 ? bg1 : bg2;
      const auto& other = layer == RoomObject::LayerType::BG1 ? bg2 : bg1;

      ExpectTraceMatchesSnapshot(
          selected, MakeRowMajorSnapshot(kX, kY, /*width=*/4, /*height=*/2,
                                         /*start_tile_id=*/kFirstTile));
      EXPECT_TRUE(other.empty());
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     SmithyFurnaceDrawsFixedSixByEightRowMajorOnSelectedLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kFirstTile = 0x0200;

  for (uint8_t size : {uint8_t{0}, uint8_t{3}}) {
    for (const auto layer :
         {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
      SCOPED_TRACE(::testing::Message()
                   << "size=" << static_cast<int>(size)
                   << " layer=" << static_cast<int>(layer));

      const auto trace = ReplayObjectTrace(
          /*object_id=*/0x0FCC, kX, kY, size, layer,
          MakeSequentialTiles(/*count=*/48, /*start_tile_id=*/kFirstTile));
      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      const auto& selected = layer == RoomObject::LayerType::BG1 ? bg1 : bg2;
      const auto& other = layer == RoomObject::LayerType::BG1 ? bg2 : bg1;

      ExpectTraceMatchesSnapshot(
          selected, MakeRowMajorSnapshot(kX, kY, /*width=*/6, /*height=*/8,
                                         /*start_tile_id=*/kFirstTile));
      EXPECT_TRUE(other.empty());
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     BigGrayRockDrawsFixedFourByFourQuadrantsOnSelectedLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kFirstTile = 0x0200;

  for (uint8_t size : {uint8_t{0}, uint8_t{3}}) {
    for (const auto layer :
         {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
      SCOPED_TRACE(::testing::Message()
                   << "size=" << static_cast<int>(size)
                   << " layer=" << static_cast<int>(layer));

      const auto trace = ReplayObjectTrace(
          /*object_id=*/0x0FAC, kX, kY, size, layer,
          MakeSequentialTiles(/*count=*/16, /*start_tile_id=*/kFirstTile));
      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      const auto& selected = layer == RoomObject::LayerType::BG1 ? bg1 : bg2;
      const auto& other = layer == RoomObject::LayerType::BG1 ? bg2 : bg1;

      ExpectTraceMatchesSnapshot(selected,
                                 MakeBigGrayRockSnapshot(kX, kY, kFirstTile));
      EXPECT_TRUE(other.empty());
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     AgahnimsAltarDrawsMirroredFourteenByFourteenOnFixedBg1) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kFirstTile = 0x0100;
  constexpr std::array<int, 14> kSourceColumns = {
      0, 1, 1, 2, 3, 4, 5, 5, 4, 3, 2, 1, 1, 0,
  };

  auto tiles = MakeSequentialTiles(/*count=*/84, /*start_tile_id=*/kFirstTile);
  for (size_t i = 0; i < tiles.size(); ++i) {
    tiles[i].horizontal_mirror_ = (i % 3) == 0;
  }

  for (uint8_t size : {uint8_t{0}, uint8_t{3}}) {
    for (const auto layer :
         {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
      SCOPED_TRACE(::testing::Message()
                   << "size=" << static_cast<int>(size)
                   << " layer=" << static_cast<int>(layer));

      const auto trace =
          ReplayObjectTrace(/*object_id=*/0x0FAD, kX, kY, size, layer, tiles);
      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      ASSERT_EQ(bg1.size(), 196u);
      EXPECT_TRUE(bg2.empty());

      size_t write_index = 0;
      for (int y = 0; y < 14; ++y) {
        for (int x = 0; x < 14; ++x, ++write_index) {
          const size_t source_index = kSourceColumns[x] * 14 + y;
          EXPECT_EQ(bg1[write_index].x_tile, kX + x);
          EXPECT_EQ(bg1[write_index].y_tile, kY + y);
          EXPECT_EQ(bg1[write_index].tile_id,
                    static_cast<uint16_t>(kFirstTile + source_index));

          bool expected_h_flip = tiles[source_index].horizontal_mirror_;
          if (x >= 7 && x <= 12) {
            expected_h_flip = !expected_h_flip;
          } else if (x == 13) {
            expected_h_flip = true;
          }
          EXPECT_EQ((bg1[write_index].flags & 0x1) != 0, expected_h_flip)
              << "x=" << x << " y=" << y;
        }
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     FortuneTellerRoomDrawsSparseFourteenByFourteenOnFixedBg1) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kFirstTile = 0x0100;

  auto tiles = MakeSequentialTiles(/*count=*/26, /*start_tile_id=*/kFirstTile);
  for (size_t i = 0; i < tiles.size(); ++i) {
    tiles[i].horizontal_mirror_ = (i % 3) == 0;
  }

  for (uint8_t size : {uint8_t{0}, uint8_t{3}}) {
    for (const auto layer :
         {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
      SCOPED_TRACE(::testing::Message()
                   << "size=" << static_cast<int>(size)
                   << " layer=" << static_cast<int>(layer));

      const auto trace =
          ReplayObjectTrace(/*object_id=*/0x0FD4, kX, kY, size, layer, tiles);
      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      ASSERT_EQ(bg1.size(), 116u);
      EXPECT_TRUE(bg2.empty());
      ExpectTraceBounds(bg1, kX, kY, kX + 13, kY + 13);

      size_t write_index = 0;
      auto expect_write = [&](int dx, int dy, size_t source_index,
                              bool force_horizontal_mirror = false,
                              bool toggle_horizontal_mirror = false) {
        ASSERT_LT(write_index, bg1.size());
        const auto& actual = bg1[write_index++];
        EXPECT_EQ(actual.x_tile, kX + dx);
        EXPECT_EQ(actual.y_tile, kY + dy);
        EXPECT_EQ(actual.tile_id,
                  static_cast<uint16_t>(kFirstTile + source_index));

        bool expected_h_flip = tiles[source_index].horizontal_mirror_;
        if (force_horizontal_mirror) {
          expected_h_flip = true;
        } else if (toggle_horizontal_mirror) {
          expected_h_flip = !expected_h_flip;
        }
        EXPECT_EQ((actual.flags & 0x1) != 0, expected_h_flip)
            << "source_index=" << source_index << " dx=" << dx << " dy=" << dy;
      };

      for (int section = 0; section < 6; ++section) {
        const int x = section * 2;
        expect_write(x + 1, 0, 0);
        expect_write(x + 2, 0, 0);
        expect_write(x + 1, 1, 0);
        expect_write(x + 2, 1, 0);
        expect_write(x + 1, 2, 1);
        expect_write(x + 2, 2, 1, /*force_horizontal_mirror=*/true);
      }

      for (int row = 0; row < 3; ++row) {
        const size_t wall_tile = static_cast<size_t>(2 + row);
        const size_t center_tile = static_cast<size_t>(5 + row);
        const int y = 3 + row;
        for (int x : {0, 2, 10, 12}) {
          expect_write(x, y, wall_tile);
        }
        for (int x : {1, 3, 11, 13}) {
          expect_write(x, y, wall_tile,
                       /*force_horizontal_mirror=*/true);
        }
        for (int x : {4, 6, 8}) {
          expect_write(x, y, center_tile);
        }
        for (int x : {5, 7, 9}) {
          expect_write(x, y, center_tile,
                       /*force_horizontal_mirror=*/true);
        }
      }

      expect_write(0, 0, 8);
      expect_write(0, 1, 8);
      expect_write(13, 0, 8, /*force_horizontal_mirror=*/true);
      expect_write(13, 1, 8, /*force_horizontal_mirror=*/true);
      expect_write(0, 2, 9);
      expect_write(13, 2, 9, /*force_horizontal_mirror=*/true);

      for (int row = 0; row < 4; ++row) {
        const int y = 10 + row;
        expect_write(3, y, static_cast<size_t>(10 + row));
        expect_write(10, y, static_cast<size_t>(10 + row),
                     /*force_horizontal_mirror=*/false,
                     /*toggle_horizontal_mirror=*/true);
        expect_write(4, y, static_cast<size_t>(14 + row));
        expect_write(9, y, static_cast<size_t>(14 + row),
                     /*force_horizontal_mirror=*/false,
                     /*toggle_horizontal_mirror=*/true);
        expect_write(5, y, static_cast<size_t>(18 + row));
        expect_write(8, y, static_cast<size_t>(18 + row),
                     /*force_horizontal_mirror=*/false,
                     /*toggle_horizontal_mirror=*/true);
        expect_write(6, y, static_cast<size_t>(22 + row));
        expect_write(7, y, static_cast<size_t>(22 + row),
                     /*force_horizontal_mirror=*/false,
                     /*toggle_horizontal_mirror=*/true);
      }
      EXPECT_EQ(write_index, bg1.size());
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     BigWallDecorAliasesDrawFixedEightByThreeOnSelectedLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kFirstTile = 0x0240;
  struct DecorCase {
    int16_t object_id;
    uint8_t oos_size;
  };
  constexpr DecorCase kCases[] = {
      {0x0FCB, 14},
      {0x0FF6, 9},
      {0x0FF7, 13},
  };

  for (const auto& test_case : kCases) {
    for (uint8_t size : {uint8_t{0}, test_case.oos_size}) {
      for (const auto layer :
           {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
        SCOPED_TRACE(::testing::Message()
                     << "object_id=0x" << std::hex << test_case.object_id
                     << " size=" << std::dec << static_cast<int>(size)
                     << " layer=" << static_cast<int>(layer));

        const auto trace = ReplayObjectTrace(
            test_case.object_id, kX, kY, size, layer,
            MakeSequentialTiles(/*count=*/24,
                                /*start_tile_id=*/kFirstTile));
        const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
        const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
        const auto& selected = layer == RoomObject::LayerType::BG1 ? bg1 : bg2;
        const auto& other = layer == RoomObject::LayerType::BG1 ? bg2 : bg1;

        ExpectTraceMatchesSnapshot(
            selected, MakeColumnMajorSnapshot(kX, kY, /*width=*/8, /*height=*/3,
                                              /*start_tile_id=*/kFirstTile));
        EXPECT_TRUE(other.empty());
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     TurtleRockPipe25CDrawsAllTwentyFourTilesWithoutWrapping) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kFirstTile = 0x0240;
  const auto trace = ReplayObjectTrace(
      /*object_id=*/0x0FDC, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/24, /*start_tile_id=*/kFirstTile));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  ExpectTraceMatchesSnapshot(
      bg1, MakeColumnMajorSnapshot(kX, kY, /*width=*/6, /*height=*/4,
                                   /*start_tile_id=*/kFirstTile));
  EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG2).empty());
}

TEST(ObjectDrawerRegistryReplayTest,
     VerticalJumpLedgesDrawOneTileForSizePlusEightRows) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kTile = 0x0240;
  for (int object_id : {0x008B, 0x008C}) {
    for (uint8_t size : {uint8_t{0}, uint8_t{5}, uint8_t{15}}) {
      SCOPED_TRACE(::testing::Message()
                   << "object_id=0x" << std::hex << object_id
                   << " size=" << std::dec << static_cast<int>(size));
      auto trace = ReplayObjectTrace(
          object_id, kX, kY, size, RoomObject::LayerType::BG1,
          MakeSequentialTiles(/*count=*/3, /*start_tile_id=*/kTile));

      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      const int expected_rows = static_cast<int>(size) + 8;
      ASSERT_EQ(static_cast<int>(bg1.size()), expected_rows);
      EXPECT_TRUE(bg2.empty());
      for (int row = 0; row < expected_rows; ++row) {
        EXPECT_EQ(bg1[row].x_tile, kX);
        EXPECT_EQ(bg1[row].y_tile, kY + row);
        EXPECT_EQ(bg1[row].tile_id, kTile);
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     ArcheryCurtainsRepeatTwoByFourStampOnSelectedLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kFirstTile = 0x0240;
  for (const auto layer :
       {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
    for (uint8_t size : {uint8_t{0}, uint8_t{5}, uint8_t{15}}) {
      SCOPED_TRACE(::testing::Message() << "layer=" << static_cast<int>(layer)
                                        << " size=" << static_cast<int>(size));
      auto trace = ReplayObjectTrace(
          /*object_id=*/0x00B5, kX, kY, size, layer,
          MakeSequentialTiles(/*count=*/8, /*start_tile_id=*/kFirstTile));

      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      const auto& selected = layer == RoomObject::LayerType::BG1 ? bg1 : bg2;
      const auto& other = layer == RoomObject::LayerType::BG1 ? bg2 : bg1;
      const int block_count = static_cast<int>(size) + 1;
      ASSERT_EQ(static_cast<int>(selected.size()), block_count * 8);
      EXPECT_TRUE(other.empty());

      for (int block = 0; block < block_count; ++block) {
        for (int column = 0; column < 2; ++column) {
          for (int row = 0; row < 4; ++row) {
            const int trace_index = block * 8 + column * 4 + row;
            EXPECT_EQ(selected[trace_index].x_tile, kX + block * 2 + column);
            EXPECT_EQ(selected[trace_index].y_tile, kY + row);
            EXPECT_EQ(selected[trace_index].tile_id,
                      kFirstTile + column * 4 + row);
          }
        }
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     ArcheryGameTargetDoorDrawsTwoStacked3x3Sections) {
  ScopedCustomObjectsFlag disable_custom(false);

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0FE0, /*x=*/8, /*y=*/9, /*size=*/0,
      RoomObject::LayerType::BG1, MakeSequentialTiles(/*count=*/18));

  const auto bg1_trace = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto expected_top =
      MakeColumnMajorSnapshot(/*x=*/8, /*y=*/9, /*width=*/3, /*height=*/3,
                              /*start_tile_id=*/0);
  const auto expected_bottom =
      MakeColumnMajorSnapshot(/*x=*/8, /*y=*/12, /*width=*/3, /*height=*/3,
                              /*start_tile_id=*/9);

  ASSERT_EQ(bg1_trace.size(), expected_top.size() + expected_bottom.size());
  for (size_t i = 0; i < expected_top.size(); ++i) {
    EXPECT_EQ(bg1_trace[i].x_tile, expected_top[i].x) << "top idx=" << i;
    EXPECT_EQ(bg1_trace[i].y_tile, expected_top[i].y) << "top idx=" << i;
    EXPECT_EQ(bg1_trace[i].tile_id, expected_top[i].tile_id) << "top idx=" << i;
  }
  for (size_t i = 0; i < expected_bottom.size(); ++i) {
    const size_t trace_index = expected_top.size() + i;
    EXPECT_EQ(bg1_trace[trace_index].x_tile, expected_bottom[i].x)
        << "bottom idx=" << i;
    EXPECT_EQ(bg1_trace[trace_index].y_tile, expected_bottom[i].y)
        << "bottom idx=" << i;
    EXPECT_EQ(bg1_trace[trace_index].tile_id, expected_bottom[i].tile_id)
        << "bottom idx=" << i;
  }
}

}  // namespace
}  // namespace yaze::zelda3
