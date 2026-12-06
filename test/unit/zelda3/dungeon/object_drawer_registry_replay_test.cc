#include "unit/zelda3/dungeon/object_drawer_registry_replay_test_support.h"

namespace yaze::zelda3 {
namespace {

using namespace object_drawer_replay_support;

TEST(ObjectDrawerRegistryReplayTest,
     SomariaPathPiecesDrawOneTileAtTheObjectAnchor) {
  ScopedCustomObjectsFlag disable_custom(false);

  // USDASM RoomDraw_SomariaLine performs one load/store and returns. Objects
  // 0x203-0x20C, 0x20E, and 0x20F select distinct one-word tile data entries;
  // their size bits must not be interpreted as a repeated line length.
  constexpr int16_t kObjectIds[] = {0xF83, 0xF84, 0xF85, 0xF86, 0xF87, 0xF88,
                                    0xF89, 0xF8A, 0xF8B, 0xF8C, 0xF8E, 0xF8F};
  constexpr int kX = 20;
  constexpr int kY = 20;
  constexpr uint16_t kTileId = 0x0123;

  for (int16_t object_id : kObjectIds) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << object_id);
    auto trace = ReplayObjectTrace(object_id, kX, kY, /*size=*/0x0C,
                                   RoomObject::LayerType::BG1,
                                   MakeSequentialTiles(/*count=*/1, kTileId));
    const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
    ExpectTraceMatchesSnapshot(bg1, {{kX, kY, kTileId}});
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     EnabledStarSwitchAndLitTorchDrawAnchoredTwoByTwo) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 12;
  constexpr int kY = 18;
  constexpr uint16_t kTileId = 0x0240;
  const std::vector<SnapshotTileWrite> expected = {
      {kX, kY, kTileId},
      {kX, kY + 1, kTileId + 1},
      {kX + 1, kY, kTileId + 2},
      {kX + 1, kY + 1, kTileId + 3},
  };

  for (int16_t object_id : {int16_t{0x11F}, int16_t{0x120}}) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << object_id);
    const auto trace = ReplayObjectTrace(
        object_id, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
        MakeSequentialTiles(/*count=*/4, kTileId));
    const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

    ExpectTraceMatchesSnapshot(bg1, expected);
    EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG2).empty());
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     MarioPortraitDrawsAnchoredFourByTwoRowMajor) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 14;
  constexpr int kY = 20;
  constexpr uint16_t kTileId = 0x0260;
  const auto trace = ReplayObjectTrace(
      /*object_id=*/0x12A, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/8, kTileId));
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

  ExpectTraceMatchesSnapshot(
      bg1, MakeRowMajorSnapshot(kX, kY, /*width=*/4, /*height=*/2, kTileId));
  EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG2).empty());
}

TEST(ObjectDrawerRegistryReplayTest,
     MagicBatAltarDrawsFixedEightBySevenColumnMajorOnSelectedLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 10;
  constexpr int kY = 12;
  constexpr uint16_t kFirstTile = 0x0200;

  for (uint8_t size : {uint8_t{0}, uint8_t{0xFF}}) {
    for (const auto layer :
         {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
      SCOPED_TRACE(::testing::Message()
                   << "size=" << static_cast<int>(size)
                   << " layer=" << static_cast<int>(layer));

      const auto trace = ReplayObjectTrace(
          /*object_id=*/0x013F, kX, kY, size, layer,
          MakeSequentialTiles(/*count=*/56, /*start_tile_id=*/kFirstTile));
      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      const auto& selected = layer == RoomObject::LayerType::BG1 ? bg1 : bg2;
      const auto& other = layer == RoomObject::LayerType::BG1 ? bg2 : bg1;

      ExpectTraceMatchesSnapshot(
          selected, MakeColumnMajorSnapshot(kX, kY, /*width=*/8, /*height=*/7,
                                            /*start_tile_id=*/kFirstTile));
      EXPECT_TRUE(other.empty());
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     VitreousGooDamageDrawsFixedFiveByTwoStampGridOnSelectedLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 6;
  constexpr int kY = 8;
  constexpr uint16_t kFirstTile = 0x0300;
  FakeDungeonState inactive_state;

  const auto* routine = DrawRoutineRegistry::Get().GetRoutineInfo(
      DrawRoutineIds::kVitreousGooDamage);
  ASSERT_NE(routine, nullptr);
  EXPECT_EQ(routine->base_width, 20);
  EXPECT_EQ(routine->base_height, 8);
  EXPECT_EQ(routine->min_tiles, 8);
  EXPECT_FALSE(routine->draws_to_both_bgs);

  const auto expected = MakeMany32x32BlockGridSnapshot(
      kX, kY, /*block_columns=*/5, /*block_rows=*/2, kFirstTile);
  for (uint8_t size : {uint8_t{0}, uint8_t{0x0E}, uint8_t{0xFF}}) {
    for (const auto layer :
         {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
      for (const bool use_state : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << "size=" << static_cast<int>(size) << " layer="
                     << static_cast<int>(layer) << " use_state=" << use_state);

        const auto trace = ReplayObjectTrace(
            /*object_id=*/0x0FFB, kX, kY, size, layer,
            MakeSequentialTiles(/*count=*/8, /*start_tile_id=*/kFirstTile),
            use_state ? &inactive_state : nullptr);
        const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
        const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
        const auto& selected = layer == RoomObject::LayerType::BG1 ? bg1 : bg2;
        const auto& other = layer == RoomObject::LayerType::BG1 ? bg2 : bg1;

        ExpectTraceMatchesSnapshot(selected, expected);
        EXPECT_TRUE(other.empty());
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     FloorCopyObjectsUseRoomHeaderPatternsInsteadOfObjectPayloads) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr uint8_t kFloor1 = 6;
  constexpr uint8_t kFloor2 = 11;
  constexpr uint16_t kFloor1Tile = 0x120;
  constexpr uint16_t kFloor2Tile = 0x1A0;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  const auto write_floor_pattern = [&](uint8_t pattern,
                                       uint16_t first_tile_id) {
    const int offset = static_cast<int>(pattern) << 4;
    for (int index = 0; index < 4; ++index) {
      WriteWord(dummy_rom, kRoomObjectTileAddress + offset + index * 2,
                gfx::TileInfoToWord(
                    gfx::TileInfo(static_cast<uint16_t>(first_tile_id + index),
                                  2, false, false, false)));
      WriteWord(dummy_rom, kRoomObjectTileAddressFloor + offset + index * 2,
                gfx::TileInfoToWord(gfx::TileInfo(
                    static_cast<uint16_t>(first_tile_id + index + 4), 2, false,
                    false, false)));
    }
  };
  write_floor_pattern(kFloor1, kFloor1Tile);
  write_floor_pattern(kFloor2, kFloor2Tile);

  Rom rom;
  rom.LoadFromData(dummy_rom);
  ObjectDrawer drawer(&rom, /*room_id=*/0);
  drawer.SetRoomFloorGraphics(kFloor1, kFloor2);
  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  for (const auto [object_id, first_tile_id] :
       {std::pair<int16_t, uint16_t>{0x00C4, kFloor1Tile},
        std::pair<int16_t, uint16_t>{0x00DB, kFloor2Tile}}) {
    RoomObject object(object_id, /*x=*/8, /*y=*/12, /*size=*/0, /*layer=*/0);
    object.tiles_loaded_ = true;
    object.tiles_ = MakeSequentialTiles(8, /*start_tile_id=*/0x300);

    std::vector<ObjectDrawer::TileTrace> trace;
    drawer.SetTraceCollector(&trace, /*trace_only=*/true);
    ASSERT_TRUE(drawer.DrawObject(object, bg1, bg2, palette_group).ok());
    drawer.ClearTraceCollector();

    ASSERT_EQ(trace.size(), 16U);
    for (size_t index = 0; index < trace.size(); ++index) {
      EXPECT_EQ(trace[index].tile_id,
                first_tile_id + static_cast<uint16_t>(index % 8));
      EXPECT_LT(trace[index].tile_id, 0x300);
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest, SuperSquareRendersToBitmap) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  // Provide a simple 8BPP "room gfx" buffer: every pixel is non-zero so any
  // drawn tile must modify the destination bitmap.
  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(1);

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  ASSERT_TRUE(bg1.bitmap().is_active());
  ASSERT_TRUE(bg2.bitmap().is_active());
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);

  ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());

  // Object 0xC0 maps to routine 56 (Draw4x4BlocksIn4x4SuperSquare).
  RoomObject obj(0x00C0, /*x=*/1, /*y=*/1, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  obj.tiles_.push_back(gfx::TileInfo(/*id=*/0, /*pal=*/2, false, false, false));

  gfx::PaletteGroup palette_group;
  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());

  const int px = obj.x_ * 8;
  const int py = obj.y_ * 8;
  const int idx = py * bg1.bitmap().width() + px;
  ASSERT_GE(idx, 0);
  ASSERT_LT(idx, static_cast<int>(bg1.bitmap().size()));

  // If the routine wrote only to the tile buffer (SetTileAt) and not to the
  // bitmap-backed buffers, this would remain 255.
  EXPECT_NE(bg1.bitmap().data()[idx], 255);
}

TEST(ObjectDrawerRegistryReplayTest,
     ClosedExplodingWallDoesNotDrawGenericNorthDoorFootprint) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);
  bg1.ClearCoverageBuffer();
  bg2.ClearCoverageBuffer();

  FakeDungeonState state;
  ObjectDrawer::DoorDef door{
      .type = DoorType::ExplodingWall,
      .direction = DoorDirection::North,
      .position = 0,
  };

  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, &state);

  EXPECT_FALSE(TileHasCoverage(bg1, 14, 0));
  EXPECT_FALSE(TileHasCoverage(bg1, 17, 2));
  EXPECT_FALSE(TileHasCoverage(bg2, 14, 0));
}

TEST(ObjectDrawerRegistryReplayTest,
     ClosedNorthCurtainDoorUsesFourByFourFootprint) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/0x078A,
                           /*start_word=*/0x0400, /*word_count=*/16);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);
  bg1.ClearCoverageBuffer();
  bg2.ClearCoverageBuffer();

  FakeDungeonState state;
  ObjectDrawer::DoorDef door{
      .type = DoorType::CurtainDoor,
      .direction = DoorDirection::North,
      .position = 0,
  };

  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, &state);

  EXPECT_TRUE(TileHasCoverage(bg1, 14, 4));
  EXPECT_TRUE(TileHasCoverage(bg1, 17, 4));
  EXPECT_TRUE(TileHasCoverage(bg1, 14, 7));
  EXPECT_TRUE(TileHasCoverage(bg1, 17, 7));
  EXPECT_FALSE(TileHasCoverage(bg1, 18, 4));
  EXPECT_FALSE(TileHasCoverage(bg1, 14, 8));
  EXPECT_FALSE(TileHasCoverage(bg2, 14, 0));
}

TEST(ObjectDrawerRegistryReplayTest,
     OpenNorthCurtainDoorUsesReplacementFourByFourFootprint) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorwayReplacementDoorGfxBase = 0x1A02;
  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kCurtainDoorType = 0x32;
  constexpr int kOpenCurtainReplacementType = 0x56;
  constexpr int kOpenCurtainObjectOffset = 0x0800;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom, kDoorwayReplacementDoorGfxBase + kCurtainDoorType,
            kOpenCurtainReplacementType);
  WriteWord(dummy_rom, kDoorGfxNorthTableBase + kCurtainDoorType, 0xFFFF);
  WriteWord(dummy_rom, kDoorGfxNorthTableBase + kOpenCurtainReplacementType,
            kOpenCurtainObjectOffset);
  WriteDoorObjectDataWords(dummy_rom,
                           /*object_offset=*/kOpenCurtainObjectOffset,
                           /*start_word=*/0x0500, /*word_count=*/16);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);
  bg1.ClearCoverageBuffer();
  bg2.ClearCoverageBuffer();

  FakeDungeonState state;
  state.open_lock_room_id = 0x42;

  ObjectDrawer::DoorDef door{
      .type = DoorType::CurtainDoor,
      .direction = DoorDirection::North,
      .position = 0,
  };

  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, &state);

  EXPECT_TRUE(TileHasCoverage(bg1, 14, 4));
  EXPECT_TRUE(TileHasCoverage(bg1, 17, 4));
  EXPECT_TRUE(TileHasCoverage(bg1, 14, 7));
  EXPECT_TRUE(TileHasCoverage(bg1, 17, 7));
  EXPECT_FALSE(TileHasCoverage(bg1, 18, 4));
  EXPECT_FALSE(TileHasCoverage(bg1, 14, 8));
  EXPECT_FALSE(TileHasCoverage(bg2, 14, 0));
}

TEST(ObjectDrawerRegistryReplayTest,
     OpenGenericDoorUsesRomReplacementWithoutChangingWriterFamily) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorwayReplacementDoorGfxBase = 0x1A02;
  constexpr int kDoorGfxWestTableBase = 0x4E66;
  constexpr int kClosedObjectOffset = 0x0C00;
  constexpr int kOpenObjectOffset = 0x0C20;
  constexpr uint16_t kClosedFirstWord = 0x0800;
  constexpr uint16_t kOpenFirstWord = 0x0900;
  constexpr DoorType kOpenReplacementType = DoorType::UnusableBombedDoor;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(
      dummy_rom,
      kDoorwayReplacementDoorGfxBase + static_cast<int>(DoorType::BombableDoor),
      static_cast<int>(kOpenReplacementType));
  WriteWord(dummy_rom,
            kDoorGfxWestTableBase + static_cast<int>(DoorType::BombableDoor),
            kClosedObjectOffset);
  WriteWord(dummy_rom,
            kDoorGfxWestTableBase + static_cast<int>(kOpenReplacementType),
            kOpenObjectOffset);
  WriteDoorObjectDataWords(dummy_rom, kClosedObjectOffset, kClosedFirstWord,
                           /*word_count=*/12);
  WriteDoorObjectDataWords(dummy_rom, kOpenObjectOffset, kOpenFirstWord,
                           /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());
  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);
  FakeDungeonState open_state;
  open_state.open_lock_room_id = 0x42;

  ObjectDrawer::DoorDef door{
      .type = DoorType::BombableDoor,
      .direction = DoorDirection::West,
      .position = 0,
  };
  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, &open_state);

  const auto [tile_x, tile_y] = door.GetTileCoords();
  ExpectOnlyCoverageRect(bg1, tile_x, tile_y, /*width=*/3, /*height=*/4);
  ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
  EXPECT_EQ(bg1.GetTileAt(tile_x, tile_y), kOpenFirstWord);
  EXPECT_NE(bg1.GetTileAt(tile_x, tile_y), kClosedFirstWord);
}

TEST(ObjectDrawerRegistryReplayTest,
     GenericCurtainAndWaterfallFinalTypesSuppressRaster) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxSouthTableBase = 0x4E06;
  constexpr int kDoorGfxWestTableBase = 0x4E66;
  constexpr int kWaterfallObjectOffset = 0x0D00;
  constexpr int kCurtainObjectOffset = 0x0D20;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom,
            kDoorGfxSouthTableBase + static_cast<int>(DoorType::WaterfallDoor),
            kWaterfallObjectOffset);
  WriteWord(dummy_rom,
            kDoorGfxWestTableBase + static_cast<int>(DoorType::CurtainDoor),
            kCurtainObjectOffset);
  WriteDoorObjectDataWords(dummy_rom, kWaterfallObjectOffset,
                           /*start_word=*/0x0A00, /*word_count=*/12);
  WriteDoorObjectDataWords(dummy_rom, kCurtainObjectOffset,
                           /*start_word=*/0x0B00, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  for (const auto& [type, direction] :
       std::array<std::pair<DoorType, DoorDirection>, 2>{
           {{DoorType::WaterfallDoor, DoorDirection::South},
            {DoorType::CurtainDoor, DoorDirection::West}}}) {
    SCOPED_TRACE(::testing::Message()
                 << "type=" << static_cast<int>(type)
                 << " direction=" << static_cast<int>(direction));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    InitializeEmptyDoorBuffer(bg1);
    InitializeEmptyDoorBuffer(bg2);

    ObjectDrawer::DoorDef door{
        .type = type,
        .direction = direction,
        .position = 0,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr);

    ExpectOnlyCoverageRect(bg1, 0, 0, 0, 0);
    ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     ActiveShutterControllerKeepsOpenFlaggedShutterClosed) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorwayReplacementDoorGfxBase = 0x1A02;
  constexpr int kDoorGfxSouthTableBase = 0x4E06;
  constexpr int kClosedObjectOffset = 0x0D40;
  constexpr int kOpenObjectOffset = 0x0D60;
  constexpr uint16_t kClosedFirstWord = 0x0C00;
  constexpr uint16_t kOpenFirstWord = 0x0D00;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom,
            kDoorwayReplacementDoorGfxBase +
                static_cast<int>(DoorType::DoubleSidedShutter),
            static_cast<int>(DoorType::UnusableNormalDoor50));
  WriteWord(
      dummy_rom,
      kDoorGfxSouthTableBase + static_cast<int>(DoorType::DoubleSidedShutter),
      kClosedObjectOffset);
  WriteWord(
      dummy_rom,
      kDoorGfxSouthTableBase + static_cast<int>(DoorType::UnusableNormalDoor50),
      kOpenObjectOffset);
  WriteDoorObjectDataWords(dummy_rom, kClosedObjectOffset, kClosedFirstWord,
                           /*word_count=*/12);
  WriteDoorObjectDataWords(dummy_rom, kOpenObjectOffset, kOpenFirstWord,
                           /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());
  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);
  FakeDungeonState state;
  state.open_lock_room_id = 0x42;
  state.door_switch_active = true;

  ObjectDrawer::DoorDef door{
      .type = DoorType::DoubleSidedShutter,
      .direction = DoorDirection::South,
      .position = 0,
  };
  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, &state);

  const auto [tile_x, tile_y] = door.GetTileCoords();
  ExpectOnlyCoverageRect(bg1, tile_x, tile_y, /*width=*/4, /*height=*/3);
  ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
  EXPECT_EQ(bg1.GetTileAt(tile_x, tile_y), kClosedFirstWord);
  EXPECT_NE(bg1.GetTileAt(tile_x, tile_y), kOpenFirstWord);
}

TEST(ObjectDrawerRegistryReplayTest,
     OpenExplodingWallUsesUsdasmSpecialPlacement) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kExplodingWallTilemapPositionBase = 0x19DE;
  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kDoorGfxSouthTableBase = 0x4E06;
  constexpr int kExplodingWallReplacementType = 0x54;
  constexpr int kSouthSegmentObjectOffset = 0x0900;
  constexpr int kNorthSegmentObjectOffset = 0x0940;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom, kExplodingWallTilemapPositionBase, 0x0D8A);
  WriteWord(dummy_rom, kDoorGfxSouthTableBase + kExplodingWallReplacementType,
            kSouthSegmentObjectOffset);
  WriteWord(dummy_rom, kDoorGfxNorthTableBase + kExplodingWallReplacementType,
            kNorthSegmentObjectOffset);
  WriteDoorObjectDataWords(dummy_rom,
                           /*object_offset=*/kSouthSegmentObjectOffset,
                           /*start_word=*/0x0600, /*word_count=*/25);
  WriteDoorObjectDataWords(dummy_rom,
                           /*object_offset=*/kNorthSegmentObjectOffset,
                           /*start_word=*/0x0700, /*word_count=*/25);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);
  bg1.ClearCoverageBuffer();
  bg2.ClearCoverageBuffer();

  FakeDungeonState state;
  state.open_lock_room_id = 0x42;

  ObjectDrawer::DoorDef door{
      .type = DoorType::ExplodingWall,
      .direction = DoorDirection::North,
      .position = 0,
  };

  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, &state);

  // $0D8A is tile (5, 27); matches game tilemaps of rooms 0x058 and 0x07C.
  // Each segment: 2x6 column, 18x6 fill of word 12, 2x6 column at x+20.
  EXPECT_FALSE(TileHasCoverage(bg1, 5, 23));
  EXPECT_TRUE(TileHasCoverage(bg1, 5, 27));
  EXPECT_EQ(bg1.GetTileAt(7, 27), 0x060C);
  EXPECT_EQ(bg1.GetTileAt(24, 32), 0x060C);
  EXPECT_EQ(bg1.GetTileAt(25, 27), 0x060D);
  EXPECT_EQ(bg1.GetTileAt(26, 32), 0x0618);
  EXPECT_TRUE(TileHasCoverage(bg1, 5, 33));
  EXPECT_EQ(bg1.GetTileAt(22, 38), 0x070C);
  EXPECT_EQ(bg1.GetTileAt(26, 38), 0x0718);
  EXPECT_FALSE(TileHasCoverage(bg1, 14, 0));
  EXPECT_FALSE(TileHasCoverage(bg2, 5, 27));
}

TEST(ObjectDrawerRegistryReplayTest,
     UpperTilemapRowsPastSixtyThreeSpillOntoBg2) {
  ScopedCustomObjectsFlag disable_custom(false);

  // RoomDraw_Downwards2x2_1to15or32 with size 0 repeats 32 times: from row 4
  // it reaches row 67. $7E2000 row 64+ is $7E4000 (BG2) row 0+, as in the
  // game capture of room 0x10C.
  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);
  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x10C, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();

  RoomObject obj(0x0060, /*x=*/34, /*y=*/4, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_ = MakeSequentialTiles(4, /*start_tile_id=*/0x10);
  gfx::PaletteGroup palette_group;
  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());

  EXPECT_EQ(bg1.GetTileAt(34, 63) & 0x3FF, 0x11);  // column 0, odd row
  for (int row = 0; row < 4; ++row) {
    SCOPED_TRACE(::testing::Message() << "BG2 row " << row);
    EXPECT_EQ(bg2.GetTileAt(34, row) & 0x3FF, row % 2 == 0 ? 0x10 : 0x11);
    EXPECT_EQ(bg2.GetTileAt(35, row) & 0x3FF, row % 2 == 0 ? 0x12 : 0x13);
  }
  EXPECT_EQ(bg2.GetTileAt(34, 4), 0);  // Row 68 is past the object.

  // BG2 objects that pass row 63 leave the tilemaps: nothing wraps to row 0.
  gfx::BackgroundBuffer lower1(512, 512);
  gfx::BackgroundBuffer lower2(512, 512);
  lower1.EnsureBitmapInitialized();
  lower2.EnsureBitmapInitialized();
  RoomObject lower(0x0060, /*x=*/34, /*y=*/4, /*size=*/0, /*layer=*/1);
  lower.tiles_loaded_ = true;
  lower.tiles_ = MakeSequentialTiles(4, /*start_tile_id=*/0x10);
  ASSERT_TRUE(drawer.DrawObject(lower, lower1, lower2, palette_group).ok());
  EXPECT_EQ(lower1.GetTileAt(34, 0), 0);
  EXPECT_EQ(lower2.GetTileAt(34, 1), 0);
}

TEST(ObjectDrawerRegistryReplayTest, EyeWatchDoorDrawsItsOpenReplacement) {
  ScopedCustomObjectsFlag disable_custom(false);

  // RoomDraw_FlagDoorsAndGetFinalType ($01B152) flags an eye-watch door's
  // own $068C bit at room load, so it draws DoorwayReplacementDoorGFX[0x1A]
  // (type 0x00, a plain doorway) instead of its closed art. Confirmed in the
  // game capture of room 0x0D6.
  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kReplacementTableBase = 0x1A02;
  constexpr int kEyeWatchType = 0x1A;
  constexpr int kOpenObjectOffset = 0x0B00;
  constexpr int kClosedObjectOffset = 0x0B40;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom, kReplacementTableBase + kEyeWatchType, 0x0000);
  WriteWord(dummy_rom, kDoorGfxNorthTableBase + 0x00, kOpenObjectOffset);
  WriteWord(dummy_rom, kDoorGfxNorthTableBase + kEyeWatchType,
            kClosedObjectOffset);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kOpenObjectOffset,
                           /*start_word=*/0x0300, /*word_count=*/12);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kClosedObjectOffset,
                           /*start_word=*/0x0400, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x0D6, gfx.data());
  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();

  ObjectDrawer::DoorDef door{
      .type = DoorType::EyeWatchDoor,
      .direction = DoorDirection::North,
      .position = 0,
  };
  // No dungeon state at all: the door still draws its open replacement.
  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, /*state=*/nullptr);

  const auto [tile_x, tile_y] = door.GetTileCoords();
  bool drew_open = false;
  for (int x = 0; x < 4 && !drew_open; ++x) {
    for (int y = 0; y < 3 && !drew_open; ++y) {
      const uint16_t word = bg1.GetTileAt(tile_x + x, tile_y + y);
      if (word != 0) {
        EXPECT_GE(word & 0x3FF, 0x300);
        EXPECT_LT(word & 0x3FF, 0x30C) << "closed art at " << x << "," << y;
        drew_open = true;
      }
    }
  }
  EXPECT_TRUE(drew_open);
}

TEST(ObjectDrawerRegistryReplayTest, ChestHoleOverlayDrawsPitsOnceChestOpens) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kRoomDrawObjectDataBase = 0x1B52;
  constexpr int kOverlayDataPointers = 0x026CC0;  // $04:ECC0
  constexpr int kOverlay0 = 0x026CF9;             // $04:ECF9
  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  dummy_rom[kOverlayDataPointers + 0] = 0xF9;
  dummy_rom[kOverlayDataPointers + 1] = 0xEC;
  dummy_rom[kOverlayDataPointers + 2] = 0x04;
  const uint8_t overlay[] = {0xAC, 0x38, 0xA4,  // pit at (0x2B, 0x0E)
                             0x20, 0x20, 0xA5,  // not a pit: skipped
                             0xFF, 0xFF};
  std::copy(std::begin(overlay), std::end(overlay),
            dummy_rom.begin() + kOverlay0);
  WriteWord(dummy_rom, kRoomDrawObjectDataBase + 0x063C + 2, 0x0111);
  WriteWord(dummy_rom, kRoomDrawObjectDataBase + 0x05AA, 0x0222);
  WriteWord(dummy_rom, kRoomDrawObjectDataBase + 0x0642 + 2, 0x0333);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x67, gfx.data());
  gfx::BackgroundBuffer bg1(512, 512);
  bg1.EnsureBitmapInitialized();

  FakeDungeonState state;
  drawer.DrawChestHoleOverlay(/*tag1=*/0x00, /*tag2=*/0x22, &state, bg1);
  EXPECT_EQ(bg1.GetTileAt(0x2B, 0x0E), 0);  // Chest 0 still closed.

  state.open_chest_slots.insert({0x67, 0});
  drawer.DrawChestHoleOverlay(/*tag1=*/0x00, /*tag2=*/0x05, &state, bg1);
  EXPECT_EQ(bg1.GetTileAt(0x2B, 0x0E), 0);  // Not a chest-hole tag.

  drawer.DrawChestHoleOverlay(/*tag1=*/0x00, /*tag2=*/0x22, &state, bg1);
  EXPECT_EQ(bg1.GetTileAt(0x2B, 0x0E), 0x0111);
  EXPECT_EQ(bg1.GetTileAt(0x2E, 0x0F), 0x0222);
  EXPECT_EQ(bg1.GetTileAt(0x2E, 0x10), 0x0222);
  EXPECT_EQ(bg1.GetTileAt(0x2E, 0x11), 0x0333);
  EXPECT_EQ(bg1.GetTileAt(0x2B, 0x12), 0);
  EXPECT_EQ(bg1.GetTileAt(0x08, 0x08), 0);
}

TEST(ObjectDrawerRegistryReplayTest, NorthMiddleDoorsRenderBothSidesOfTheSeam) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kDoorGfxSouthTableBase = 0x4E06;
  constexpr int kNorthObjectOffset = 0x0A00;
  constexpr int kSouthObjectOffset = 0x0A20;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom, kDoorGfxNorthTableBase, kNorthObjectOffset);
  WriteWord(dummy_rom, kDoorGfxSouthTableBase, kSouthObjectOffset);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kNorthObjectOffset,
                           /*start_word=*/0x0800, /*word_count=*/12);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kSouthObjectOffset,
                           /*start_word=*/0x0900, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);
  bg1.ClearCoverageBuffer();
  bg2.ClearCoverageBuffer();

  ObjectDrawer::DoorDef door{
      .type = DoorType::NormalDoor,
      .direction = DoorDirection::North,
      .position = 6,
  };

  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr);

  ExpectOnlyCoverageRects(bg1, {{14, 27, 4, 3},    // South-facing counterpart.
                                {14, 36, 4, 3}});  // North-facing current half.
  ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
  EXPECT_EQ(bg1.GetTileAt(14, 27), 0x0900);
  EXPECT_EQ(bg1.GetTileAt(14, 36), 0x0800);
}

TEST(ObjectDrawerRegistryReplayTest,
     SouthDoorsRenderOneTileBelowUsdasmTableAnchor) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxSouthTableBase = 0x4E06;
  constexpr int kSouthObjectOffset = 0x0A30;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom, kDoorGfxSouthTableBase, kSouthObjectOffset);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kSouthObjectOffset,
                           /*start_word=*/0x0980, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);
  bg1.ClearCoverageBuffer();
  bg2.ClearCoverageBuffer();

  ObjectDrawer::DoorDef door{
      .type = DoorType::NormalDoor,
      .direction = DoorDirection::South,
      .position = 6,
  };

  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr);

  EXPECT_FALSE(TileHasCoverage(bg1, 14, 58));
  EXPECT_TRUE(TileHasCoverage(bg1, 14, 59));
  EXPECT_TRUE(TileHasCoverage(bg1, 17, 61));
  EXPECT_FALSE(TileHasCoverage(bg1, 14, 62));
}

TEST(ObjectDrawerRegistryReplayTest,
     EastDoorsRenderOneTileRightOfUsdasmTableAnchor) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxEastTableBase = 0x4EC6;
  constexpr int kEastObjectOffset = 0x0A30;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom, kDoorGfxEastTableBase, kEastObjectOffset);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kEastObjectOffset,
                           /*start_word=*/0x0980, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);
  bg1.ClearCoverageBuffer();
  bg2.ClearCoverageBuffer();

  ObjectDrawer::DoorDef door{
      .type = DoorType::NormalDoor,
      .direction = DoorDirection::East,
      .position = 9,
  };

  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr);

  EXPECT_FALSE(TileHasCoverage(bg1, 55, 15));
  EXPECT_TRUE(TileHasCoverage(bg1, 56, 15));
  EXPECT_TRUE(TileHasCoverage(bg1, 58, 18));
  EXPECT_FALSE(TileHasCoverage(bg1, 59, 15));
}

TEST(ObjectDrawerRegistryReplayTest,
     DoorControlMarkersDoNotOverwritePhysicalDoorArt) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kNormalLowerObjectOffset = 0x0A80;
  constexpr uint16_t kFirstNormalLowerWord = 0x0840;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(
      dummy_rom,
      kDoorGfxNorthTableBase + static_cast<int>(DoorType::NormalDoorLower),
      kNormalLowerObjectOffset);
  WriteDoorObjectDataWords(dummy_rom,
                           /*object_offset=*/kNormalLowerObjectOffset,
                           /*start_word=*/kFirstNormalLowerWord,
                           /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x76, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);
  bg1.ClearCoverageBuffer();
  bg2.ClearCoverageBuffer();

  ObjectDrawer::DoorDef physical_door{
      .type = DoorType::NormalDoorLower,
      .direction = DoorDirection::North,
      .position = 3,
  };
  drawer.DrawDoor(physical_door, /*door_index=*/0, bg1, bg2, nullptr);
  ASSERT_EQ(bg1.GetTileAt(14, 7), kFirstNormalLowerWord);

  ObjectDrawer::DoorDef marker{
      .type = DoorType::LayerSwapMarker,
      .direction = DoorDirection::North,
      .position = 3,
  };
  drawer.DrawDoor(marker, /*door_index=*/1, bg1, bg2, nullptr);

  EXPECT_EQ(bg1.GetTileAt(14, 7), kFirstNormalLowerWord);
}

TEST(ObjectDrawerRegistryReplayTest,
     DoorControlMarkersHaveDirectionAwareZeroRasterSemantics) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  auto marker_writes_pixels = [&](DoorType type, DoorDirection direction) {
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    bg1.EnsureBitmapInitialized();
    bg2.EnsureBitmapInitialized();
    bg1.bitmap().Fill(255);
    bg2.bitmap().Fill(255);
    bg1.ClearCoverageBuffer();
    bg2.ClearCoverageBuffer();

    ObjectDrawer::DoorDef marker{
        .type = type,
        .direction = direction,
        .position = 0,
    };
    drawer.DrawDoor(marker, /*door_index=*/0, bg1, bg2, nullptr);
    const auto [x, y] = marker.GetTileCoords();
    return TileHasCoverage(bg1, x, y) || TileHasCoverage(bg2, x, y);
  };

  for (DoorDirection direction : {DoorDirection::North, DoorDirection::South,
                                  DoorDirection::West, DoorDirection::East}) {
    EXPECT_FALSE(marker_writes_pixels(DoorType::DungeonSwapMarker, direction));
    EXPECT_FALSE(marker_writes_pixels(DoorType::LayerSwapMarker, direction));
  }
  EXPECT_FALSE(
      marker_writes_pixels(DoorType::ExitMarker, DoorDirection::North));
  EXPECT_FALSE(
      marker_writes_pixels(DoorType::ExitMarker, DoorDirection::South));
  EXPECT_TRUE(marker_writes_pixels(DoorType::ExitMarker, DoorDirection::West));
  EXPECT_TRUE(marker_writes_pixels(DoorType::ExitMarker, DoorDirection::East));
}

TEST(ObjectDrawerRegistryReplayTest,
     HighRangeDoorsSplitTilesBetweenUpperAndLowerBackgrounds) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kDoorGfxSouthTableBase = 0x4E06;
  constexpr int kDoorGfxWestTableBase = 0x4E66;
  constexpr int kDoorGfxEastTableBase = 0x4EC6;
  constexpr int kHighRangeType = 0x40;
  constexpr int kObjectOffset = 0x0AC0;
  constexpr uint16_t kFirstWord = 0x0880;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  for (int table_base : {kDoorGfxNorthTableBase, kDoorGfxSouthTableBase,
                         kDoorGfxWestTableBase, kDoorGfxEastTableBase}) {
    WriteWord(dummy_rom, table_base + kHighRangeType, kObjectOffset);
  }
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kObjectOffset,
                           /*start_word=*/kFirstWord, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  auto verify_direction = [&](DoorDirection direction, int start_x,
                              int start_y) {
    SCOPED_TRACE(static_cast<int>(direction));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    bg1.EnsureBitmapInitialized();
    bg2.EnsureBitmapInitialized();
    bg1.bitmap().Fill(255);
    bg2.bitmap().Fill(255);
    bg1.ClearCoverageBuffer();
    bg2.ClearCoverageBuffer();

    ObjectDrawer::DoorDef door{
        .type = DoorType::NormalDoorOneSidedShutter,
        .direction = direction,
        .position = 0,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr);

    const auto dims = door.GetDimensions();
    int tile_idx = 0;
    for (int dx = 0; dx < dims.width_tiles; ++dx) {
      for (int dy = 0; dy < dims.height_tiles; ++dy) {
        bool upper = false;
        switch (direction) {
          case DoorDirection::North:
            upper = dy == 0;
            break;
          case DoorDirection::South:
            upper = dy == dims.height_tiles - 1;
            break;
          case DoorDirection::West:
            upper = dx == 0;
            break;
          case DoorDirection::East:
            upper = dx == dims.width_tiles - 1;
            break;
        }
        const int x = start_x + dx;
        const int y = start_y + dy;
        EXPECT_EQ(TileHasCoverage(bg1, x, y), upper);
        EXPECT_EQ(TileHasCoverage(bg2, x, y), !upper);
        const auto& owner = upper ? bg1 : bg2;
        EXPECT_EQ(owner.GetTileAt(x, y),
                  static_cast<uint16_t>(kFirstWord + tile_idx));
        ++tile_idx;
      }
    }
  };

  verify_direction(DoorDirection::North, /*start_x=*/14, /*start_y=*/4);
  verify_direction(DoorDirection::South, /*start_x=*/14, /*start_y=*/27);
  verify_direction(DoorDirection::West, /*start_x=*/2, /*start_y=*/15);
  verify_direction(DoorDirection::East, /*start_x=*/27, /*start_y=*/15);
}

TEST(ObjectDrawerRegistryReplayTest,
     NormalLowerDoorsPromoteFixedUsdasmRegionsAndStillRaster) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kDoorGfxSouthTableBase = 0x4E06;
  constexpr int kDoorGfxWestTableBase = 0x4E66;
  constexpr int kDoorGfxEastTableBase = 0x4EC6;
  constexpr int kObjectOffset = 0x0AE0;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  for (int table_base : {kDoorGfxNorthTableBase, kDoorGfxSouthTableBase,
                         kDoorGfxWestTableBase, kDoorGfxEastTableBase}) {
    WriteWord(dummy_rom,
              table_base + static_cast<int>(DoorType::NormalDoorLower),
              kObjectOffset);
  }
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kObjectOffset,
                           /*start_word=*/0x0840, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  struct PriorityCase {
    DoorDirection direction;
    uint8_t position;
    int render_x;
    int render_y;
    int priority_x;
    int priority_y;
    int priority_width;
    int priority_height;
  };
  const std::array<PriorityCase, 4> cases = {{
      {DoorDirection::North, 3, 14, 7, 14, 0, 4, 7},
      {DoorDirection::South, 3, 14, 24, 14, 27, 4, 7},
      {DoorDirection::West, 3, 5, 15, 0, 15, 5, 4},
      {DoorDirection::East, 3, 24, 15, 27, 15, 5, 4},
  }};

  for (const auto& test_case : cases) {
    SCOPED_TRACE(static_cast<int>(test_case.direction));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    for (auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
      InitializeEmptyDoorBuffer(*buffer);
    }

    ObjectDrawer::DoorDef door{
        .type = DoorType::NormalDoorLower,
        .direction = test_case.direction,
        .position = test_case.position,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr, &layout_bg1,
                    &layout_bg2);

    const auto dims = door.GetDimensions();
    ExpectOnlyCoverageRect(bg1, test_case.render_x, test_case.render_y,
                           dims.width_tiles, dims.height_tiles);
    ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
    ExpectOnlyPriorityRect(layout_bg1, test_case.priority_x,
                           test_case.priority_y, test_case.priority_width,
                           test_case.priority_height);
    ExpectOnlyPriorityRect(layout_bg2, 0, 0, 0, 0);
    ExpectPriorityRectSet(bg1, test_case.priority_x, test_case.priority_y,
                          test_case.priority_width, test_case.priority_height);
    ExpectOnlyCoverageRect(layout_bg1, 0, 0, 0, 0);
    ExpectBitmapFilledWith(layout_bg1, 255);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     NormalLowerMiddleDoorsUseSeparatedCounterpartsAndPromoteBothWalls) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr std::array<int, 4> kDoorTableBases = {
      0x4D9E,  // North
      0x4E06,  // South
      0x4E66,  // West
      0x4EC6,  // East
  };
  constexpr int kObjectOffset = 0x0B80;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  for (int table_base : kDoorTableBases) {
    WriteWord(dummy_rom,
              table_base + static_cast<int>(DoorType::NormalDoorLower),
              kObjectOffset);
  }
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kObjectOffset,
                           /*start_word=*/0x0940, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  auto verify = [&](DoorDirection direction) {
    SCOPED_TRACE(static_cast<int>(direction));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    for (auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
      InitializeEmptyDoorBuffer(*buffer);
    }

    ObjectDrawer::DoorDef door{
        .type = DoorType::NormalDoorLower,
        .direction = direction,
        .position = 6,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr, &layout_bg1,
                    &layout_bg2);

    if (direction == DoorDirection::North) {
      ExpectOnlyCoverageRects(bg1, {{14, 27, 4, 3}, {14, 36, 4, 3}});
      ExpectOnlyPriorityRect(layout_bg1, 14, 30, 4, 9);
    } else {
      ExpectOnlyCoverageRects(bg1, {{27, 15, 3, 4}, {34, 15, 3, 4}});
      ExpectOnlyPriorityRect(layout_bg1, 30, 15, 7, 4);
    }
    ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
    ExpectOnlyPriorityRect(layout_bg2, 0, 0, 0, 0);
  };

  verify(DoorDirection::North);
  verify(DoorDirection::West);
}

TEST(ObjectDrawerRegistryReplayTest,
     Type06PromotesBothUpperOwnersWithoutRasterizing) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  struct PriorityCase {
    DoorDirection direction;
    uint8_t position;
    int priority_x;
    int priority_y;
    int priority_width;
    int priority_height;
  };
  const std::array<PriorityCase, 4> cases = {{
      {DoorDirection::North, 3, 14, 0, 4, 8},
      {DoorDirection::South, 3, 14, 25, 4, 7},
      {DoorDirection::West, 3, 0, 15, 6, 4},
      {DoorDirection::East, 3, 25, 15, 7, 4},
  }};

  for (const auto& test_case : cases) {
    SCOPED_TRACE(static_cast<int>(test_case.direction));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    for (auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
      InitializeEmptyDoorBuffer(*buffer);
    }

    ObjectDrawer::DoorDef door{
        .type = DoorType::UnusedCaveExit,
        .direction = test_case.direction,
        .position = test_case.position,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr, &layout_bg1,
                    &layout_bg2);

    ExpectOnlyCoverageRect(bg1, 0, 0, 0, 0);
    ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
    ExpectOnlyPriorityRect(bg1, test_case.priority_x, test_case.priority_y,
                           test_case.priority_width, test_case.priority_height);
    ExpectOnlyPriorityRect(layout_bg1, test_case.priority_x,
                           test_case.priority_y, test_case.priority_width,
                           test_case.priority_height);
    ExpectOnlyPriorityRect(bg2, 0, 0, 0, 0);
    ExpectOnlyPriorityRect(layout_bg2, 0, 0, 0, 0);
    for (const auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
      ExpectBitmapFilledWith(*buffer, 255);
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     HighRangeDoorsPromoteDirectionalUsdasmRegions) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kDoorGfxSouthTableBase = 0x4E06;
  constexpr int kDoorGfxWestTableBase = 0x4E66;
  constexpr int kDoorGfxEastTableBase = 0x4EC6;
  constexpr int kObjectOffset = 0x0B00;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  for (int table_base : {kDoorGfxNorthTableBase, kDoorGfxSouthTableBase,
                         kDoorGfxWestTableBase, kDoorGfxEastTableBase}) {
    for (int type : {0x40, 0x46, 0x66}) {
      WriteWord(dummy_rom, table_base + type, kObjectOffset);
    }
  }
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kObjectOffset,
                           /*start_word=*/0x0880, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  struct PriorityCase {
    DoorType type;
    DoorDirection direction;
    int priority_x;
    int priority_y;
    int priority_width;
    int priority_height;
  };
  const std::array<PriorityCase, 6> cases = {{
      {DoorType::NormalDoorOneSidedShutter, DoorDirection::North, 14, 0, 4, 4},
      {DoorType::NormalDoorOneSidedShutter, DoorDirection::South, 14, 30, 4, 2},
      {DoorType::NormalDoorOneSidedShutter, DoorDirection::West, 0, 15, 2, 4},
      {DoorType::NormalDoorOneSidedShutter, DoorDirection::East, 30, 15, 2, 4},
      // North explicit-room doors raster across BG1/BG2 but skip priority.
      {DoorType::ExplicitRoomDoor, DoorDirection::North, 0, 0, 0, 0},
      // Verify the upper inclusive endpoint of the supported high range.
      {static_cast<DoorType>(0x66), DoorDirection::North, 14, 0, 4, 4},
  }};

  for (const auto& test_case : cases) {
    SCOPED_TRACE(::testing::Message()
                 << "type=" << static_cast<int>(test_case.type)
                 << " direction=" << static_cast<int>(test_case.direction));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    for (auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
      InitializeEmptyDoorBuffer(*buffer);
    }

    ObjectDrawer::DoorDef door{
        .type = test_case.type,
        .direction = test_case.direction,
        .position = 0,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr, &layout_bg1,
                    &layout_bg2);

    ExpectOnlyPriorityRect(layout_bg1, test_case.priority_x,
                           test_case.priority_y, test_case.priority_width,
                           test_case.priority_height);
    ExpectOnlyPriorityRect(layout_bg2, 0, 0, 0, 0);
    EXPECT_TRUE(TileHasCoverage(bg1, door.GetTileCoords().first,
                                door.GetTileCoords().second) ||
                TileHasCoverage(bg2, door.GetTileCoords().first,
                                door.GetTileCoords().second));
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     HighRangeMiddleDoorsSeparateCounterpartRasterAndPriority) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr std::array<int, 4> kDoorTableBases = {
      0x4D9E,  // North
      0x4E06,  // South
      0x4E66,  // West
      0x4EC6,  // East
  };
  constexpr int kObjectOffset = 0x0BA0;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  for (int table_base : kDoorTableBases) {
    WriteWord(
        dummy_rom,
        table_base + static_cast<int>(DoorType::NormalDoorOneSidedShutter),
        kObjectOffset);
  }
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kObjectOffset,
                           /*start_word=*/0x0980, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  auto verify = [&](DoorDirection direction) {
    SCOPED_TRACE(static_cast<int>(direction));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    for (auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
      InitializeEmptyDoorBuffer(*buffer);
    }

    ObjectDrawer::DoorDef door{
        .type = DoorType::NormalDoorOneSidedShutter,
        .direction = direction,
        .position = 6,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr, &layout_bg1,
                    &layout_bg2);

    if (direction == DoorDirection::North) {
      ExpectOnlyCoverageRects(bg1, {{14, 29, 4, 1}, {14, 36, 4, 1}});
      ExpectOnlyCoverageRects(bg2, {{14, 27, 4, 2}, {14, 37, 4, 2}});
      ExpectOnlyPriorityRect(layout_bg1, 14, 30, 4, 6);
    } else {
      ExpectOnlyCoverageRects(bg1, {{29, 15, 1, 4}, {34, 15, 1, 4}});
      ExpectOnlyCoverageRects(bg2, {{27, 15, 2, 4}, {35, 15, 2, 4}});
      ExpectOnlyPriorityRect(layout_bg1, 30, 15, 4, 4);
    }
    ExpectOnlyPriorityRect(layout_bg2, 0, 0, 0, 0);
  };

  verify(DoorDirection::North);
  verify(DoorDirection::West);
}

TEST(ObjectDrawerRegistryReplayTest,
     NorthLowerKeyStairsRasterOnlyToLowerBackground) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kObjectOffset = 0x0B20;
  constexpr uint16_t kFirstWord = 0x08C0;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  for (DoorType type :
       {DoorType::SmallKeyStairsUpLower, DoorType::SmallKeyStairsDownLower}) {
    WriteWord(dummy_rom, kDoorGfxNorthTableBase + static_cast<int>(type),
              kObjectOffset);
  }
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kObjectOffset,
                           /*start_word=*/kFirstWord, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  for (DoorType type :
       {DoorType::SmallKeyStairsUpLower, DoorType::SmallKeyStairsDownLower}) {
    SCOPED_TRACE(static_cast<int>(type));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    for (auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
      InitializeEmptyDoorBuffer(*buffer);
    }

    ObjectDrawer::DoorDef door{
        .type = type,
        .direction = DoorDirection::North,
        .position = 6,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr, &layout_bg1,
                    &layout_bg2);

    ExpectOnlyCoverageRect(bg1, 0, 0, 0, 0);
    ExpectOnlyCoverageRect(bg2, 14, 36, 4, 3);
    EXPECT_EQ(bg2.GetTileAt(14, 36), kFirstWord);
    ExpectOnlyPriorityRect(layout_bg1, 0, 0, 0, 0);
    ExpectOnlyPriorityRect(layout_bg2, 0, 0, 0, 0);

    gfx::BackgroundBuffer open_bg1(512, 512);
    gfx::BackgroundBuffer open_bg2(512, 512);
    InitializeEmptyDoorBuffer(open_bg1);
    InitializeEmptyDoorBuffer(open_bg2);
    FakeDungeonState open_state;
    open_state.open_lock_room_id = 0x42;
    drawer.DrawDoor(door, /*door_index=*/0, open_bg1, open_bg2, &open_state);
    ExpectOnlyCoverageRect(open_bg1, 0, 0, 0, 0);
    ExpectOnlyCoverageRect(open_bg2, 0, 0, 0, 0);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     OpenNorthUpperKeyStairsSuppressValidReplacementArt) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorwayReplacementDoorGfxBase = 0x1A02;
  constexpr int kDoorGfxNorthTableBase = 0x4D9E;
  constexpr int kReplacementObjectOffset = 0x0B30;
  constexpr uint16_t kReplacementType =
      static_cast<uint16_t>(DoorType::NormalDoor);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  for (DoorType type :
       {DoorType::SmallKeyStairsUp, DoorType::SmallKeyStairsDown}) {
    WriteWord(dummy_rom,
              kDoorwayReplacementDoorGfxBase + static_cast<int>(type),
              kReplacementType);
  }
  WriteWord(dummy_rom, kDoorGfxNorthTableBase + kReplacementType,
            kReplacementObjectOffset);
  WriteDoorObjectDataWords(dummy_rom,
                           /*object_offset=*/kReplacementObjectOffset,
                           /*start_word=*/0x08E0, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());
  FakeDungeonState open_state;
  open_state.open_lock_room_id = 0x42;

  for (DoorType type :
       {DoorType::SmallKeyStairsUp, DoorType::SmallKeyStairsDown}) {
    SCOPED_TRACE(static_cast<int>(type));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    InitializeEmptyDoorBuffer(bg1);
    InitializeEmptyDoorBuffer(bg2);

    ObjectDrawer::DoorDef door{
        .type = type,
        .direction = DoorDirection::North,
        .position = 0,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, &open_state);

    ExpectOnlyCoverageRect(bg1, 0, 0, 0, 0);
    ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     SouthBigKeyDoorUsesNormalDoorTableEntryWhenClosed) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxSouthTableBase = 0x4E06;
  constexpr int kNormalObjectOffset = 0x0B40;
  constexpr int kBigKeyObjectOffset = 0x0B60;
  constexpr uint16_t kNormalFirstWord = 0x0900;
  constexpr uint16_t kBigKeyFirstWord = 0x0A00;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom,
            kDoorGfxSouthTableBase + static_cast<int>(DoorType::NormalDoor),
            kNormalObjectOffset);
  WriteWord(dummy_rom,
            kDoorGfxSouthTableBase + static_cast<int>(DoorType::BigKeyDoor),
            kBigKeyObjectOffset);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kNormalObjectOffset,
                           /*start_word=*/kNormalFirstWord,
                           /*word_count=*/12);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kBigKeyObjectOffset,
                           /*start_word=*/kBigKeyFirstWord,
                           /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());
  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);

  ObjectDrawer::DoorDef door{
      .type = DoorType::BigKeyDoor,
      .direction = DoorDirection::South,
      .position = 0,
  };
  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr);

  ExpectOnlyCoverageRect(bg1, 14, 27, 4, 3);
  ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
  EXPECT_EQ(bg1.GetTileAt(14, 27), kNormalFirstWord);
  EXPECT_NE(bg1.GetTileAt(14, 27), kBigKeyFirstWord);
}

TEST(ObjectDrawerRegistryReplayTest,
     SouthFancyExitUsesUsdasmTenByEightRowMajorStamp) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kFancyDungeonExitObjectOffset = 0x2656;
  constexpr uint16_t kFirstWord = 0x0800;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteDoorObjectDataWords(dummy_rom, kFancyDungeonExitObjectOffset, kFirstWord,
                           /*word_count=*/80);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x05, gfx.data());
  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);

  ObjectDrawer::DoorDef fancy_exit{
      .type = DoorType::FancyDungeonExit,
      .direction = DoorDirection::South,
      .position = 8,
  };
  drawer.DrawDoor(fancy_exit, /*door_index=*/0, bg1, bg2, nullptr);

  // Room $005 uses raw South anchor (46,58). RoomDraw_SomeBigDecors subtracts
  // three columns/four rows and consumes ten words per destination row.
  ExpectOnlyCoverageRect(bg1, 43, 54, 10, 8);
  ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
  ExpectOnlyPriorityValueRect(bg1, 43, 54, 10, 8,
                              /*priority_value=*/0);
  for (int dy = 0; dy < 8; ++dy) {
    for (int dx = 0; dx < 10; ++dx) {
      EXPECT_EQ(bg1.GetTileAt(43 + dx, 54 + dy),
                static_cast<uint16_t>(kFirstWord + dy * 10 + dx));
    }
  }

  ObjectDrawer::DoorDef exit_marker{
      .type = DoorType::ExitMarker,
      .direction = DoorDirection::South,
      .position = 8,
  };
  drawer.DrawDoor(exit_marker, /*door_index=*/1, bg1, bg2, nullptr);

  // The paired marker must preserve both the outer frame and center bottom
  // row of the physical exit.
  ExpectOnlyCoverageRect(bg1, 43, 54, 10, 8);
  EXPECT_EQ(bg1.GetTileAt(43, 54), kFirstWord);
  for (int dx = 3; dx < 7; ++dx) {
    EXPECT_EQ(bg1.GetTileAt(43 + dx, 61), kFirstWord + 70 + dx);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     SouthLowerFancyExitCopiesOnlyPriorityBottomRowToUpperBackground) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kFancyDungeonExitObjectOffset = 0x2656;
  constexpr uint16_t kFirstWord = 0x0900;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteDoorObjectDataWords(dummy_rom, kFancyDungeonExitObjectOffset, kFirstWord,
                           /*word_count=*/80);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());
  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);

  ObjectDrawer::DoorDef door{
      .type = DoorType::FancyDungeonExitLower,
      .direction = DoorDirection::South,
      .position = 8,
  };
  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr);

  ExpectOnlyCoverageRect(bg2, 43, 54, 10, 8);
  ExpectOnlyCoverageRect(bg1, 43, 61, 10, 1);
  ExpectOnlyPriorityValueRect(bg2, 43, 54, 10, 8,
                              /*priority_value=*/0);
  ExpectOnlyPriorityRect(bg1, 43, 61, 10, 1);
  for (int dy = 0; dy < 8; ++dy) {
    for (int dx = 0; dx < 10; ++dx) {
      EXPECT_EQ(bg2.GetTileAt(43 + dx, 54 + dy),
                static_cast<uint16_t>(kFirstWord + dy * 10 + dx));
    }
  }
  for (int dx = 0; dx < 10; ++dx) {
    EXPECT_EQ(bg1.GetTileAt(43 + dx, 61),
              static_cast<uint16_t>((kFirstWord + 70 + dx) | 0x2000));
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     SouthExitLowerUsesRawAnchorLowerLayerAndPriorityUpperRowCopy) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kCaveExitLightObjectOffset = 0x26F6;
  constexpr uint16_t kFirstWord = 0x0800;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteDoorObjectDataWords(dummy_rom, kCaveExitLightObjectOffset, kFirstWord,
                           /*word_count=*/16);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());
  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::BackgroundBuffer layout_bg1(512, 512);
  gfx::BackgroundBuffer layout_bg2(512, 512);
  for (auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
    InitializeEmptyDoorBuffer(*buffer);
  }

  ObjectDrawer::DoorDef door{
      .type = DoorType::ExitLower,
      .direction = DoorDirection::South,
      .position = 0,
  };
  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr, &layout_bg1,
                  &layout_bg2);

  ExpectOnlyCoverageRect(bg2, 14, 26, 4, 4);
  ExpectOnlyCoverageRect(bg1, 14, 29, 4, 1);
  for (int dx = 0; dx < 4; ++dx) {
    for (int dy = 0; dy < 4; ++dy) {
      EXPECT_EQ(bg2.GetTileAt(14 + dx, 26 + dy),
                static_cast<uint16_t>(kFirstWord + dx * 4 + dy));
    }
    EXPECT_EQ(bg1.GetTileAt(14 + dx, 29),
              static_cast<uint16_t>((kFirstWord + dx * 4 + 3) | 0x2000));
  }
  ExpectOnlyPriorityRect(bg1, 14, 29, 4, 1);
  ExpectOnlyPriorityRect(layout_bg1, 0, 0, 0, 0);
  ExpectOnlyPriorityRect(layout_bg2, 14, 30, 4, 7);
  ExpectPriorityRectSet(bg2, 14, 30, 4, 7);
}

TEST(ObjectDrawerRegistryReplayTest,
     SouthCaveExitAndLitLowerExitUseRawFourByFourAnchor) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kCaveExitLightObjectOffset = 0x26F6;
  constexpr uint16_t kFirstWord = 0x0880;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteDoorObjectDataWords(dummy_rom, kCaveExitLightObjectOffset, kFirstWord,
                           /*word_count=*/16);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  for (DoorType type : {DoorType::CaveExit, DoorType::LitCaveExitLower}) {
    SCOPED_TRACE(static_cast<int>(type));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    for (auto* buffer : {&bg1, &bg2, &layout_bg1, &layout_bg2}) {
      InitializeEmptyDoorBuffer(*buffer);
    }

    ObjectDrawer::DoorDef door{
        .type = type,
        .direction = DoorDirection::South,
        .position = 0,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr, &layout_bg1,
                    &layout_bg2);

    ExpectOnlyCoverageRect(bg1, 14, 26, 4, 4);
    ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
    for (int dx = 0; dx < 4; ++dx) {
      for (int dy = 0; dy < 4; ++dy) {
        EXPECT_EQ(bg1.GetTileAt(14 + dx, 26 + dy),
                  static_cast<uint16_t>(kFirstWord + dx * 4 + dy));
      }
    }
    if (type == DoorType::LitCaveExitLower) {
      ExpectOnlyPriorityRect(layout_bg1, 14, 30, 4, 7);
      ExpectPriorityRectSet(bg1, 14, 30, 4, 7);
    } else {
      ExpectOnlyPriorityRect(layout_bg1, 0, 0, 0, 0);
    }
    ExpectOnlyPriorityRect(layout_bg2, 0, 0, 0, 0);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     SouthSpecialExitStampsAreInvariantWhenDoorStateIsOpen) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kFancyDungeonExitObjectOffset = 0x2656;
  constexpr int kCaveExitLightObjectOffset = 0x26F6;
  constexpr uint16_t kFirstWord = 0x0800;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteDoorObjectDataWords(dummy_rom, kFancyDungeonExitObjectOffset, kFirstWord,
                           /*word_count=*/80);
  WriteDoorObjectDataWords(dummy_rom, kCaveExitLightObjectOffset, kFirstWord,
                           /*word_count=*/16);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());
  FakeDungeonState open_state;
  open_state.open_lock_room_id = 0x42;

  for (DoorType type : {
           DoorType::FancyDungeonExit,
           DoorType::FancyDungeonExitLower,
           DoorType::ExitLower,
           DoorType::CaveExit,
           DoorType::LitCaveExitLower,
       }) {
    SCOPED_TRACE(static_cast<int>(type));
    gfx::BackgroundBuffer bg1(512, 512);
    gfx::BackgroundBuffer bg2(512, 512);
    InitializeEmptyDoorBuffer(bg1);
    InitializeEmptyDoorBuffer(bg2);

    ObjectDrawer::DoorDef door{
        .type = type,
        .direction = DoorDirection::South,
        .position = 8,
    };
    drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, &open_state);

    if (type == DoorType::FancyDungeonExit) {
      ExpectOnlyCoverageRect(bg1, 43, 54, 10, 8);
      ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
    } else if (type == DoorType::FancyDungeonExitLower) {
      ExpectOnlyCoverageRect(bg1, 43, 61, 10, 1);
      ExpectOnlyCoverageRect(bg2, 43, 54, 10, 8);
    } else if (type == DoorType::ExitLower) {
      ExpectOnlyCoverageRect(bg1, 46, 61, 4, 1);
      ExpectOnlyCoverageRect(bg2, 46, 58, 4, 4);
    } else {
      ExpectOnlyCoverageRect(bg1, 46, 58, 4, 4);
      ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest, WestMiddleDoorsRenderBothSidesOfTheSeam) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDoorGfxWestTableBase = 0x4E66;
  constexpr int kDoorGfxEastTableBase = 0x4EC6;
  constexpr int kWestObjectOffset = 0x0A40;
  constexpr int kEastObjectOffset = 0x0A60;

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  WriteWord(dummy_rom, kDoorGfxWestTableBase, kWestObjectOffset);
  WriteWord(dummy_rom, kDoorGfxEastTableBase, kEastObjectOffset);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kWestObjectOffset,
                           /*start_word=*/0x0A00, /*word_count=*/12);
  WriteDoorObjectDataWords(dummy_rom, /*object_offset=*/kEastObjectOffset,
                           /*start_word=*/0x0B00, /*word_count=*/12);
  rom.LoadFromData(dummy_rom);

  auto gfx = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, /*room_id=*/0x42, gfx.data());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);
  bg1.ClearCoverageBuffer();
  bg2.ClearCoverageBuffer();

  ObjectDrawer::DoorDef door{
      .type = DoorType::NormalDoor,
      .direction = DoorDirection::West,
      .position = 6,
  };

  drawer.DrawDoor(door, /*door_index=*/0, bg1, bg2, nullptr);

  ExpectOnlyCoverageRects(bg1, {{27, 15, 3, 4},    // East-facing counterpart.
                                {34, 15, 3, 4}});  // West-facing current half.
  ExpectOnlyCoverageRect(bg2, 0, 0, 0, 0);
  EXPECT_EQ(bg1.GetTileAt(27, 15), 0x0B00);
  EXPECT_EQ(bg1.GetTileAt(34, 15), 0x0A00);
}

TEST(ObjectDrawerRegistryReplayTest,
     WallTorchesUseUsdasmFourByTwoStampAndTwelveTileStride) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  // Object 0x55 maps to RoomDraw_RightwardsDecor4x2spaced8_1to16.
  RoomObject obj(0x0055, /*x=*/10, /*y=*/20, /*size=*/1, /*layer=*/0);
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
  ExpectTraceMatchesSnapshot(trace, {
                                        {10, 20, 0},
                                        {11, 20, 1},
                                        {12, 20, 2},
                                        {13, 20, 3},
                                        {10, 21, 4},
                                        {11, 21, 5},
                                        {12, 21, 6},
                                        {13, 21, 7},
                                        {22, 20, 0},
                                        {23, 20, 1},
                                        {24, 20, 2},
                                        {25, 20, 3},
                                        {22, 21, 4},
                                        {23, 21, 5},
                                        {24, 21, 6},
                                        {25, 21, 7},
                                    });
}

TEST(ObjectDrawerRegistryReplayTest,
     CustomObjectPreservesRelativeOffsetsFromBinary) {
  ScopedCustomObjectsFlag enable_custom(true);

  auto& manager = CustomObjectManager::Get();
  const std::string previous_base = manager.GetBasePath();
  std::filesystem::path temp_dir =
      ::yaze::test::UniqueTempPath("yaze_custom_draw_offset_test");
  struct RestoreCustomObjectManagerState {
    CustomObjectManager& manager;
    std::string previous_base;
    std::filesystem::path temp_dir;
    ~RestoreCustomObjectManagerState() {
      manager.Initialize(previous_base);
      manager.ClearObjectFileMap();
      std::filesystem::remove_all(temp_dir);
    }
  } restore{manager, previous_base, temp_dir};

  manager.ClearObjectFileMap();
  std::filesystem::remove_all(temp_dir);
  ASSERT_TRUE(std::filesystem::create_directories(temp_dir));

  // First segment advances by 0x82 bytes through one no-op word (x+1, y+1),
  // then the second segment emits one tile. Oracle treats count=0 as 32, so a
  // one-word zero segment is the canonical transparent bridge.
  const std::vector<uint8_t> binary = {
      0x01, 0x82,  // Header 1: count=1, jump=0x82
      0x00, 0x00,  // No-op word: advance without writing
      0x01, 0x00,  // Header 2: count=1, jump=0
      0x42, 0x00,  // Tile word (id=0x42)
      0x00, 0x00,  // Terminator
  };
  {
    std::ofstream out(temp_dir / "track_LR.bin", std::ios::binary);
    ASSERT_TRUE(out.good());
    out.write(reinterpret_cast<const char*>(binary.data()), binary.size());
    ASSERT_TRUE(out.good());
  }
  manager.Initialize(temp_dir.string());

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);
  RoomObject obj(0x0031, /*x=*/10, /*y=*/20, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  obj.tiles_.push_back(gfx::TileInfo(/*id=*/0, /*pal=*/2, false, false, false));

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 1u);
  EXPECT_EQ(trace[0].x_tile, 11);
  EXPECT_EQ(trace[0].y_tile, 21);
}

TEST(ObjectDrawerRegistryReplayTest,
     CustomRegistryRoutineAppliesSpriteBodyMaskAfterZeroPayload) {
  ScopedCustomObjectsFlag enable_custom(true);

  auto& manager = CustomObjectManager::Get();
  const auto previous_state = manager.SnapshotState();
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto temp_dir = std::filesystem::temp_directory_path() /
                        ("yaze_custom_registry_noop_" +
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
  manager.SetObjectFileMap({{0x54, {"kydreeok_body.bin"}}});

  // Draw two adjacent positions: the zero word preserves the anchor while the
  // second word receives Oracle's sprite-body tile-page mask.
  WriteBinaryFile(temp_dir / "kydreeok_body.bin",
                  {
                      0x02,
                      0x00,  // count=2, jump=0
                      0x00,
                      0x00,  // runtime no-op
                      0x32,
                      0x1D,  // raw source word 0x1D32
                      0x00,
                      0x00,  // terminator
                  });

  constexpr int kX = 10;
  constexpr int kY = 20;
  const uint16_t underlying_word =
      gfx::TileInfoToWord(gfx::TileInfo(/*id=*/0x123, /*palette=*/5,
                                        /*priority=*/true, /*hflip=*/false,
                                        /*vflip=*/false));

  gfx::BackgroundBuffer bg(512, 512);
  bg.SetTileAt(kX, kY, underlying_word);
  const RoomObject object(0x0054, kX, kY, /*size=*/0, /*layer=*/0);
  const std::vector<gfx::TileInfo> fallback_tiles = {
      gfx::TileInfo(/*id=*/0x7F, /*palette=*/1, false, false, false)};
  DrawContext ctx{bg,
                  object,
                  std::span<const gfx::TileInfo>(fallback_tiles),
                  /*state=*/nullptr,
                  /*rom=*/nullptr,
                  /*room_id=*/0,
                  /*room_gfx_buffer=*/nullptr,
                  /*secondary_bg=*/nullptr};

  const auto* routine =
      DrawRoutineRegistry::Get().GetRoutineInfo(DrawRoutineIds::kCustomObject);
  ASSERT_NE(routine, nullptr);
  routine->function(ctx);

  EXPECT_EQ(bg.GetTileAt(kX, kY), underlying_word);
  EXPECT_EQ(bg.GetTileAt(kX + 1, kY), 0x1F32);
}

TEST(ObjectDrawerRegistryReplayTest,
     TransparentTileClearsExistingPixelsAndMarksCoverage) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  // Fully transparent tile graphics.
  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(0);

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();

  // Seed destination with non-transparent data to ensure transparent source
  // pixels actively clear.
  bg1.bitmap().Fill(42);
  bg1.ClearCoverageBuffer();

  ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());

  RoomObject obj(0x00C0, /*x=*/2, /*y=*/2, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  obj.tiles_.push_back(gfx::TileInfo(/*id=*/0, /*pal=*/7, false, false, true));

  gfx::PaletteGroup palette_group;
  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());

  const int x = obj.x_ * 8;
  const int y = obj.y_ * 8;
  const int idx = y * bg1.bitmap().width() + x;
  ASSERT_GE(idx, 0);
  ASSERT_LT(idx, static_cast<int>(bg1.bitmap().size()));

  // Transparent tile writes must clear the destination footprint.
  EXPECT_EQ(bg1.bitmap().data()[idx], 255);

  // Coverage must mark the write so compositor can distinguish "clear" from
  // "no write".
  ASSERT_LT(idx, static_cast<int>(bg1.coverage_data().size()));
  EXPECT_EQ(bg1.coverage_data()[idx], 1);

  // Priority for transparent pixels should be cleared.
  ASSERT_LT(idx, static_cast<int>(bg1.priority_data().size()));
  EXPECT_EQ(bg1.priority_data()[idx], 0xFF);

  // Outside the written tile footprint should remain untouched.
  EXPECT_EQ(bg1.bitmap().data()[0], 42);
}

TEST(ObjectDrawerRegistryReplayTest,
     SuperSquare4x4FloorUsesUsdasmRowMajorRows) {
  ScopedCustomObjectsFlag disable_custom(false);

  // The nineteen entries at $01838A-$0183D0 select $018FA5, which keeps
  // the two size fields independent. $018A44 stamps the eight words as
  // 4x2 row-major tiles twice per block without changing their attributes.
  constexpr std::array<int16_t, 19> kObjectIds = {
      0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD1, 0xD2, 0xD9, 0xDF,
      0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8};
  std::vector<gfx::TileInfo> tiles;
  for (int i = 0; i < 8; ++i) {
    // Trace flags use H/V/priority bits 0/1/2; TileInfo takes V before H.
    tiles.emplace_back(0x200 + i, 2 + i % 6, /*v=*/(i & 2) != 0,
                       /*h=*/(i & 1) != 0, /*o=*/(i & 4) != 0);
  }

  auto& registry = DrawRoutineRegistry::Get();
  constexpr int kX = 10;
  constexpr int kY = 20;
  for (const int16_t object_id : kObjectIds) {
    ASSERT_EQ(registry.GetRoutineIdForObject(object_id), 58);
    for (uint8_t size = 0; size < 16; ++size) {
      const int blocks_x = (size >> 2) + 1;
      const int blocks_y = (size & 3) + 1;
      for (const auto layer :
           {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2,
            RoomObject::LayerType::BG3}) {
        SCOPED_TRACE(::testing::Message()
                     << "object=" << object_id << " size=" << int(size)
                     << " stream=" << int(layer));
        const auto trace =
            ReplayObjectTrace(object_id, kX, kY, size, layer, tiles);
        std::vector<SnapshotTileWrite> expected;
        for (int block_y = 0; block_y < blocks_y; ++block_y) {
          for (int block_x = 0; block_x < blocks_x; ++block_x) {
            for (int row = 0; row < 4; ++row) {
              for (int column = 0; column < 4; ++column) {
                expected.push_back(
                    {kX + block_x * 4 + column, kY + block_y * 4 + row,
                     static_cast<uint16_t>(0x200 + (row % 2) * 4 + column)});
              }
            }
          }
        }
        ExpectTraceMatchesSnapshot(trace, expected);
        const auto expected_layer = layer == RoomObject::LayerType::BG2
                                        ? RoomObject::LayerType::BG2
                                        : RoomObject::LayerType::BG1;
        for (const auto& write : trace) {
          const int slot = write.tile_id - 0x200;
          ASSERT_GE(slot, 0);
          ASSERT_LT(slot, 8);
          EXPECT_EQ(write.flags, slot | ((2 + slot % 6) << 3));
          EXPECT_EQ(write.layer, static_cast<uint8_t>(expected_layer));
        }
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     SuperSquare4x4FloorKeepsMotifPhaseAtQuadrantAndRoomBoundaries) {
  ScopedCustomObjectsFlag disable_custom(false);

  const auto tiles = MakeSequentialTiles(8, 0x200);
  // This pins the editor's clipping policy, not out-of-room SNES wraparound.
  for (uint8_t size : {uint8_t{0}, uint8_t{1}, uint8_t{4}, uint8_t{15}}) {
    const int width = ((size >> 2) + 1) * 4;
    const int height = ((size & 3) + 1) * 4;
    for (const auto [x, y] :
         {std::pair{31, 31}, std::pair{64 - width, 64 - height},
          std::pair{62, 61}, std::pair{63, 63}}) {
      SCOPED_TRACE(::testing::Message() << "size=" << int(size) << " origin=("
                                        << x << "," << y << ")");
      const auto trace = ReplayObjectTrace(0xC8, x, y, size,
                                           RoomObject::LayerType::BG2, tiles);
      ASSERT_EQ(trace.size(), static_cast<size_t>(std::min(width, 64 - x) *
                                                  std::min(height, 64 - y)));
      for (int row = 0; row < std::min(height, 64 - y); ++row) {
        for (int column = 0; column < std::min(width, 64 - x); ++column) {
          EXPECT_EQ(LastTileIdAt(trace, x + column, y + row),
                    0x200 + (row % 2) * 4 + column % 4);
        }
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     SuperSquareWaterIceAndMovingFloorsIgnoreUnrelatedGameState) {
  ScopedCustomObjectsFlag disable_custom(false);

  FakeDungeonState active_state;
  active_state.wall_moved = true;
  active_state.dam_floodgate_open = true;
  active_state.door_switch_active = true;
  active_state.water_face_active_room_id = 0;
  active_state.bombed_floor_room_id = 0;
  active_state.cleared_rupee_floor_room_id = 0;
  const auto tiles = MakeSequentialTiles(8);
  for (const int16_t object_id :
       {0xC8, 0xC9, 0xCA, 0xD1, 0xD2, 0xD9, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7}) {
    SCOPED_TRACE(::testing::Message() << "object=" << object_id);
    const auto trace =
        ReplayObjectTrace(object_id, 10, 20, 0x06, RoomObject::LayerType::BG2,
                          tiles, &active_state);
    // $018FA5 is unconditional: two blocks wide, three blocks tall.
    ASSERT_EQ(trace.size(), 8 * 12);
    for (int y = 0; y < 12; ++y) {
      for (int x = 0; x < 8; ++x) {
        EXPECT_EQ(LastTileIdAt(trace, 10 + x, 20 + y), (y % 2) * 4 + x % 4);
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     SanctuaryWallUsesUsdasmFacadeAndActiveLayerCenter) {
  ScopedCustomObjectsFlag disable_custom(false);
  // bank_00 obj1458 ($00AFAA): two six-word facade columns followed by
  // four three-word center columns. This is not a repeated 4x4 stamp.
  constexpr std::array<uint16_t, 24> kWords = {
      0x1D48, 0x1D58, 0x1568, 0x1542, 0x1562, 0x1552, 0x1D49, 0x1D59,
      0x1D69, 0x1D43, 0x1D63, 0x1D53, 0x1D60, 0x1D70, 0x1D78, 0x1D61,
      0x1D71, 0x1D79, 0x5D61, 0x5D71, 0x5D79, 0x5D60, 0x5D70, 0x5D78,
  };
  for (bool stress_attributes : {false, true}) {
    auto words = kWords;
    // OR $4000 must keep an already-set H bit, V, priority, and palette.
    if (stress_attributes) {
      words[0] |= 0xE000;
      words[6] |= 0xA000;
    }
    std::vector<gfx::TileInfo> tiles;
    for (uint16_t word : words) {
      tiles.push_back(gfx::WordToTileInfo(word));
    }
    for (auto layer : {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2,
                       RoomObject::LayerType::BG3}) {
      for (int size : {0, 1, 15}) {
        for (const auto position : {std::pair{6, 8}, std::pair{31, 31},
                                    std::pair{50, 60}, std::pair{60, 62}}) {
          const int x = position.first;
          const int y = position.second;
          SCOPED_TRACE(::testing::Message()
                       << "layer=" << static_cast<int>(layer)
                       << " size=" << size << " at=" << x << ',' << y
                       << " attributes=" << stress_attributes);
          const auto trace = ReplayObjectTrace(0x13C, x, y, size, layer, tiles);
          size_t expected_count = 0;
          for (int column = 0; column < 24; ++column) {
            const bool center = column >= 10 && column < 14;
            for (int row = 0; row < (center ? 3 : 6); ++row) {
              if (x + column >= 64) {
                continue;
              }
              // The right facade restarts its four-column motif at x+14.
              const int facade_source =
                  row +
                  (((column < 14 ? column : column - 14) % 4 < 2) ? 0 : 6);
              uint16_t word =
                  words[center ? 12 + (column - 10) * 3 + row : facade_source];
              if (!center && column % 2 != 0) {
                word |= 0x4000;
              }
              const auto draw_layer =
                  center && layer == RoomObject::LayerType::BG2
                      ? RoomObject::LayerType::BG2
                      : RoomObject::LayerType::BG1;
              std::vector<SnapshotTileWrite> game_write;
              AddGameWrite(game_write, x + column, y + row, 0, draw_layer);
              if (game_write.empty()) {
                continue;  // BG2 rows past 63 leave the tilemaps.
              }
              ++expected_count;
              const auto found = std::find_if(
                  trace.begin(), trace.end(), [&](const auto& write) {
                    return write.x_tile == game_write[0].x &&
                           write.y_tile == game_write[0].y &&
                           write.layer == game_write[0].layer;
                  });
              ASSERT_NE(found, trace.end());
              EXPECT_EQ(found->tile_id, word & 0x03FF);
              const uint8_t flags = static_cast<uint8_t>(
                  ((word >> 14) & 1) | ((word >> 14) & 2) | ((word >> 11) & 4) |
                  (((word >> 10) & 7) << 3));
              EXPECT_EQ(found->flags, flags);
            }
          }
          EXPECT_EQ(trace.size(), expected_count);
        }
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     FixedCornerFamiliesKeepUsdasmShapesAttributesAndLayers) {
  ScopedCustomObjectsFlag disable_custom(false);
  // $018470-$01849E: fixed 4x4, dual-BG 4x4, dual-BG 3x4, dual-BG 4x3.
  // Each routine reads down one column before advancing right; none reads size.
  for (int id = 0x100; id <= 0x117; ++id) {
    const int width = id >= 0x110 && id <= 0x113 ? 3 : 4;
    const int height = id >= 0x114 ? 3 : 4;
    const bool both = id >= 0x108;
    std::vector<gfx::TileInfo> tiles;
    for (int i = 0; i < width * height; ++i) {
      // TileInfo constructor uses V,H; decode packed words to pin SNES attrs.
      const uint16_t word = 0x100 + i | ((i % 8) << 10) |
                            ((i & 1) ? 0x4000 : 0) | ((i & 2) ? 0x8000 : 0) |
                            ((i & 4) ? 0x2000 : 0);
      tiles.push_back(gfx::WordToTileInfo(word));
    }
    for (auto layer : {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2,
                       RoomObject::LayerType::BG3}) {
      for (int size : {0, 1, 15}) {
        for (const auto [x, y] :
             {std::pair{0, 0}, std::pair{31, 31}, std::pair{62, 62}}) {
          SCOPED_TRACE(::testing::Message()
                       << "id=" << id << " layer=" << static_cast<int>(layer)
                       << " size=" << size << " at=" << x << ',' << y);
          const auto trace = ReplayObjectTrace(id, x, y, size, layer, tiles);
          const auto snapshot =
              MakeColumnMajorSnapshot(x, y, width, height, 0x100);
          const bool selected_bg2 = layer == RoomObject::LayerType::BG2;
          // Both-BG routines draw the BG1 pass first; BG1 writes past row 63
          // land on BG2 during that pass.
          std::vector<SnapshotTileWrite> expected_by_bg[2];
          auto add_pass = [&](RoomObject::LayerType pass) {
            std::vector<SnapshotTileWrite> writes;
            for (const auto& w : snapshot) {
              AddGameWrite(writes, w.x, w.y, w.tile_id, pass);
            }
            for (auto& w : writes) {
              expected_by_bg[w.layer == static_cast<int>(
                                            RoomObject::LayerType::BG2)
                                 ? 1
                                 : 0]
                  .push_back(w);
            }
          };
          if (both || !selected_bg2) {
            add_pass(RoomObject::LayerType::BG1);
          }
          if (both || selected_bg2) {
            add_pass(RoomObject::LayerType::BG2);
          }
          size_t expected_count = 0;
          for (int i = 0; i < 2; ++i) {
            const auto bg = i == 0 ? RoomObject::LayerType::BG1
                                   : RoomObject::LayerType::BG2;
            const auto bg_trace = FilterTraceByLayer(trace, bg);
            ExpectTraceMatchesSnapshot(bg_trace, expected_by_bg[i]);
            expected_count += expected_by_bg[i].size();
            for (const auto& write : bg_trace) {
              const int source = write.tile_id - 0x100;
              EXPECT_EQ(write.flags, (source & 7) | ((source % 8) << 3));
            }
          }
          EXPECT_EQ(trace.size(), expected_count);
        }
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     Fixed4x4AliasesDoNotResizeButSubtype1BlocksStillRepeat) {
  ScopedCustomObjectsFlag disable_custom(false);
  const absl::Cleanup reset_dimensions = [] {
    ObjectDimensionTable::Get().Reset();
  };
  Rom rom;
  const std::vector<uint8_t> data(1024 * 1024, 0);
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  ASSERT_TRUE(ObjectDimensionTable::Get().LoadFromRom(&rom).ok());
  const auto tiles = MakeSequentialTiles(16, 0x100);
  // Additional subtype-2 RoomDraw_4x4 aliases at $0184A8/B8/BA/C2.
  for (int id : {0x11C, 0x124, 0x125, 0x129, 0x33, 0xB2, 0xBA}) {
    for (int size : {0, 1, 15}) {
      SCOPED_TRACE(::testing::Message() << "id=" << id << " size=" << size);
      const auto trace =
          ReplayObjectTrace(id, 0, 0, size, RoomObject::LayerType::BG1, tiles);
      const int repeats = id < 0x100 ? size + 1 : 1;
      ASSERT_EQ(trace.size(), repeats * 16u);
      for (const auto& write : trace) {
        EXPECT_EQ(write.tile_id, 0x100 + (write.x_tile % 4) * 4 + write.y_tile);
      }
      EXPECT_EQ(ObjectDimensionTable::Get().GetDimensions(id, size),
                std::make_pair(4 * repeats, 4));
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     WeirdCornerBottomBothBGMatchesUsdasm3x4ColumnMajor) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  // USDASM: RoomDraw_WeirdCornerBottom_BothBG at $01:9854
  // Shape is 3 columns x 4 rows, column-major, written to both BGs.
  RoomObject obj(0x0110, /*x=*/10, /*y=*/20, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 12; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                       false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 24u);  // 12 tiles × BG1+BG2

  std::vector<ObjectDrawer::TileTrace> bg1_trace;
  for (const auto& t : trace) {
    if (t.layer == static_cast<uint8_t>(RoomObject::LayerType::BG1)) {
      bg1_trace.push_back(t);
    }
  }
  ASSERT_EQ(bg1_trace.size(), 12u);

  struct Expected {
    int x;
    int y;
    uint16_t tile_id;
  };
  const std::vector<Expected> expected = {
      {10, 20, 0}, {10, 21, 1}, {10, 22, 2},  {10, 23, 3},
      {11, 20, 4}, {11, 21, 5}, {11, 22, 6},  {11, 23, 7},
      {12, 20, 8}, {12, 21, 9}, {12, 22, 10}, {12, 23, 11},
  };
  ASSERT_EQ(bg1_trace.size(), expected.size());
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(bg1_trace[i].x_tile, expected[i].x) << "idx=" << i;
    EXPECT_EQ(bg1_trace[i].y_tile, expected[i].y) << "idx=" << i;
    EXPECT_EQ(bg1_trace[i].tile_id, expected[i].tile_id) << "idx=" << i;
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     WeirdCornerTopBothBGMatchesUsdasm4x3ColumnMajor) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  // USDASM: RoomDraw_WeirdCornerTop_BothBG at $01:985C
  // Shape is 4 columns x 3 rows, column-major, written to both BGs.
  RoomObject obj(0x0114, /*x=*/8, /*y=*/9, /*size=*/0, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 12; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                       false, false, false));
  }

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 24u);  // 12 tiles × BG1+BG2

  std::vector<ObjectDrawer::TileTrace> bg1_trace;
  for (const auto& t : trace) {
    if (t.layer == static_cast<uint8_t>(RoomObject::LayerType::BG1)) {
      bg1_trace.push_back(t);
    }
  }
  ASSERT_EQ(bg1_trace.size(), 12u);

  struct Expected {
    int x;
    int y;
    uint16_t tile_id;
  };
  const std::vector<Expected> expected = {
      {8, 9, 0},   {8, 10, 1}, {8, 11, 2},   {9, 9, 3},
      {9, 10, 4},  {9, 11, 5}, {10, 9, 6},   {10, 10, 7},
      {10, 11, 8}, {11, 9, 9}, {11, 10, 10}, {11, 11, 11},
  };
  ASSERT_EQ(bg1_trace.size(), expected.size());
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(bg1_trace[i].x_tile, expected[i].x) << "idx=" << i;
    EXPECT_EQ(bg1_trace[i].y_tile, expected[i].y) << "idx=" << i;
    EXPECT_EQ(bg1_trace[i].tile_id, expected[i].tile_id) << "idx=" << i;
  }
}

}  // namespace
}  // namespace yaze::zelda3
