#include "unit/zelda3/dungeon/object_drawer_registry_replay_test_support.h"

namespace yaze::zelda3 {
namespace {

using namespace object_drawer_replay_support;

constexpr uint8_t kBG2ObjectRevealMask =
    static_cast<uint8_t>(gfx::BG1RevealMaskSource::kBG2Objects);

TEST(ObjectDrawerMaskPropagationTest, Layer2PitMaskRecordsBG1Reveal) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  // Provide non-zero gfx so any draw calls can write pixels if needed.
  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(1);

  gfx::BackgroundBuffer obj_bg1(512, 512);
  gfx::BackgroundBuffer obj_bg2(512, 512);
  gfx::BackgroundBuffer layout_bg1(512, 512);
  obj_bg1.EnsureBitmapInitialized();
  obj_bg2.EnsureBitmapInitialized();
  layout_bg1.EnsureBitmapInitialized();

  // Fill BG1 buffers with a non-transparent value so we can observe the mask.
  obj_bg1.bitmap().Fill(10);
  layout_bg1.bitmap().Fill(11);
  obj_bg2.bitmap().Fill(255);
  obj_bg1.ClearPriorityBuffer();
  obj_bg2.ClearPriorityBuffer();
  layout_bg1.ClearPriorityBuffer();

  ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());

  // 0xC2 is "Layer 2 pit mask (large)" and should clear BG1 to transparent
  // in the object's covered area when drawn on BG2.
  RoomObject obj(0x00C2, /*x=*/2, /*y=*/3, /*size=*/0, /*layer=*/1);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  obj.tiles_.push_back(gfx::TileInfo(/*id=*/0, /*pal=*/2, false, false, false));

  gfx::PaletteGroup palette_group;

  const int px = obj.x_ * 8;
  const int py = obj.y_ * 8;
  const int idx = py * obj_bg1.bitmap().width() + px;
  ASSERT_GE(idx, 0);
  ASSERT_LT(idx, static_cast<int>(obj_bg1.bitmap().size()));
  ASSERT_NE(obj_bg1.bitmap().data()[idx], 255);
  ASSERT_NE(layout_bg1.bitmap().data()[idx], 255);

  ASSERT_TRUE(drawer
                  .DrawObject(obj, obj_bg1, obj_bg2, palette_group,
                              /*state=*/nullptr, /*layout_bg1=*/&layout_bg1)
                  .ok());

  EXPECT_EQ(obj_bg1.bitmap().data()[idx], 10);
  EXPECT_EQ(layout_bg1.bitmap().data()[idx], 11);
  EXPECT_NE(obj_bg1.bg1_reveal_mask_data()[idx] & kBG2ObjectRevealMask, 0);
  EXPECT_NE(layout_bg1.bg1_reveal_mask_data()[idx] & kBG2ObjectRevealMask, 0);
}

TEST(ObjectDrawerMaskPropagationTest, Layer2LargeCeilingMasksBG1Transparent) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(1);

  gfx::BackgroundBuffer obj_bg1(512, 512);
  gfx::BackgroundBuffer obj_bg2(512, 512);
  gfx::BackgroundBuffer layout_bg1(512, 512);
  obj_bg1.EnsureBitmapInitialized();
  obj_bg2.EnsureBitmapInitialized();
  layout_bg1.EnsureBitmapInitialized();

  obj_bg1.bitmap().Fill(10);
  layout_bg1.bitmap().Fill(11);
  obj_bg2.bitmap().Fill(255);
  obj_bg1.ClearPriorityBuffer();
  obj_bg2.ClearPriorityBuffer();
  layout_bg1.ClearPriorityBuffer();

  ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());

  RoomObject obj(0x00C0, /*x=*/2, /*y=*/3, /*size=*/0, /*layer=*/1);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  obj.tiles_.push_back(gfx::TileInfo(/*id=*/0, /*pal=*/2, false, false, false));

  gfx::PaletteGroup palette_group;

  const int px = obj.x_ * 8;
  const int py = obj.y_ * 8;
  const int idx = py * obj_bg1.bitmap().width() + px;
  ASSERT_GE(idx, 0);
  ASSERT_LT(idx, static_cast<int>(obj_bg1.bitmap().size()));

  ASSERT_TRUE(drawer
                  .DrawObject(obj, obj_bg1, obj_bg2, palette_group,
                              /*state=*/nullptr, /*layout_bg1=*/&layout_bg1)
                  .ok());

  EXPECT_EQ(obj_bg1.bitmap().data()[idx], 10);
  EXPECT_EQ(layout_bg1.bitmap().data()[idx], 11);
  EXPECT_NE(obj_bg1.bg1_reveal_mask_data()[idx] & kBG2ObjectRevealMask, 0);
  EXPECT_NE(layout_bg1.bg1_reveal_mask_data()[idx] & kBG2ObjectRevealMask, 0);
}

TEST(ObjectDrawerMaskPropagationTest, Layer2WaterFloorMasksBG1Transparent) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(1);

  gfx::BackgroundBuffer obj_bg1(512, 512);
  gfx::BackgroundBuffer obj_bg2(512, 512);
  gfx::BackgroundBuffer layout_bg1(512, 512);
  obj_bg1.EnsureBitmapInitialized();
  obj_bg2.EnsureBitmapInitialized();
  layout_bg1.EnsureBitmapInitialized();

  obj_bg1.bitmap().Fill(10);
  layout_bg1.bitmap().Fill(11);
  obj_bg2.bitmap().Fill(255);
  obj_bg1.ClearPriorityBuffer();
  obj_bg2.ClearPriorityBuffer();
  layout_bg1.ClearPriorityBuffer();

  ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());

  RoomObject obj(0x00C8, /*x=*/2, /*y=*/3, /*size=*/0, /*layer=*/1);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 8; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                       false, false, false));
  }

  gfx::PaletteGroup palette_group;

  const int px = obj.x_ * 8;
  const int py = obj.y_ * 8;
  const int idx = py * obj_bg1.bitmap().width() + px;
  ASSERT_GE(idx, 0);
  ASSERT_LT(idx, static_cast<int>(obj_bg1.bitmap().size()));

  ASSERT_TRUE(drawer
                  .DrawObject(obj, obj_bg1, obj_bg2, palette_group,
                              /*state=*/nullptr, /*layout_bg1=*/&layout_bg1)
                  .ok());

  EXPECT_EQ(obj_bg1.bitmap().data()[idx], 10);
  EXPECT_EQ(layout_bg1.bitmap().data()[idx], 11);
  EXPECT_NE(obj_bg1.bg1_reveal_mask_data()[idx] & kBG2ObjectRevealMask, 0);
  EXPECT_NE(layout_bg1.bg1_reveal_mask_data()[idx] & kBG2ObjectRevealMask, 0);
}

TEST(ObjectDrawerMaskPropagationTest, Layer2FloodWaterMasksBG1Transparent) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(1);

  gfx::PaletteGroup palette_group;

  for (const int object_id : {0x00D8, 0x00DA}) {
    gfx::BackgroundBuffer obj_bg1(512, 512);
    gfx::BackgroundBuffer obj_bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    obj_bg1.EnsureBitmapInitialized();
    obj_bg2.EnsureBitmapInitialized();
    layout_bg1.EnsureBitmapInitialized();

    obj_bg1.bitmap().Fill(10);
    layout_bg1.bitmap().Fill(11);
    obj_bg2.bitmap().Fill(255);
    obj_bg1.ClearPriorityBuffer();
    obj_bg2.ClearPriorityBuffer();
    layout_bg1.ClearPriorityBuffer();

    ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());

    RoomObject obj(object_id, /*x=*/2, /*y=*/3, /*size=*/0, /*layer=*/1);
    obj.tiles_loaded_ = true;
    obj.tiles_.clear();
    for (int i = 0; i < 8; ++i) {
      obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                         false, false, false));
    }

    const int px = obj.x_ * 8;
    const int py = obj.y_ * 8;
    const int idx = py * obj_bg1.bitmap().width() + px;
    ASSERT_GE(idx, 0);
    ASSERT_LT(idx, static_cast<int>(obj_bg1.bitmap().size()));

    ASSERT_TRUE(drawer
                    .DrawObject(obj, obj_bg1, obj_bg2, palette_group,
                                /*state=*/nullptr,
                                /*layout_bg1=*/&layout_bg1)
                    .ok());

    EXPECT_EQ(obj_bg1.bitmap().data()[idx], 10) << object_id;
    EXPECT_EQ(layout_bg1.bitmap().data()[idx], 11) << object_id;
    EXPECT_NE(obj_bg1.bg1_reveal_mask_data()[idx] & kBG2ObjectRevealMask, 0)
        << object_id;
    EXPECT_NE(layout_bg1.bg1_reveal_mask_data()[idx] & kBG2ObjectRevealMask, 0)
        << object_id;
  }
}

TEST(ObjectDrawerMaskPropagationTest,
     Layer2OverlayUsesPerPixelMaskInsteadOfRectangularClear) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(0);
  gfx[0] = 1;  // Only the tile's top-left pixel is opaque.

  gfx::BackgroundBuffer obj_bg1(512, 512);
  gfx::BackgroundBuffer obj_bg2(512, 512);
  gfx::BackgroundBuffer layout_bg1(512, 512);
  obj_bg1.EnsureBitmapInitialized();
  obj_bg2.EnsureBitmapInitialized();
  layout_bg1.EnsureBitmapInitialized();

  obj_bg1.bitmap().Fill(10);
  layout_bg1.bitmap().Fill(11);
  obj_bg2.bitmap().Fill(255);
  obj_bg1.ClearPriorityBuffer();
  obj_bg2.ClearPriorityBuffer();
  layout_bg1.ClearPriorityBuffer();

  ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());

  RoomObject obj(0x0034, /*x=*/2, /*y=*/3, /*size=*/0, /*layer=*/1);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  obj.tiles_.push_back(gfx::TileInfo(/*id=*/0, /*pal=*/2, false, false, false));

  gfx::PaletteGroup palette_group;

  const int base_x = (obj.x_ + 3) * 8;
  const int base_y = obj.y_ * 8;
  const int opaque_idx = base_y * obj_bg1.bitmap().width() + base_x;
  const int transparent_idx = opaque_idx + 1;
  ASSERT_LT(transparent_idx, static_cast<int>(obj_bg1.bitmap().size()));
  const auto obj_bg1_before = obj_bg1.bitmap().vector();
  const auto layout_bg1_before = layout_bg1.bitmap().vector();

  ASSERT_TRUE(drawer
                  .DrawObject(obj, obj_bg1, obj_bg2, palette_group,
                              /*state=*/nullptr, /*layout_bg1=*/&layout_bg1)
                  .ok());

  EXPECT_EQ(obj_bg1.bitmap().vector(), obj_bg1_before);
  EXPECT_EQ(layout_bg1.bitmap().vector(), layout_bg1_before);
  EXPECT_NE(obj_bg1.bg1_reveal_mask_data()[opaque_idx] & kBG2ObjectRevealMask,
            0);
  EXPECT_NE(
      layout_bg1.bg1_reveal_mask_data()[opaque_idx] & kBG2ObjectRevealMask, 0);
  EXPECT_EQ(
      obj_bg1.bg1_reveal_mask_data()[transparent_idx] & kBG2ObjectRevealMask,
      0);
  EXPECT_EQ(
      layout_bg1.bg1_reveal_mask_data()[transparent_idx] & kBG2ObjectRevealMask,
      0);
}

TEST(ObjectDrawerMaskPropagationTest,
     LaterBG1WriteClearsOnlyItsStreamRevealBit) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(1024 * 1024, 0)).ok());

  std::array<uint8_t, 0x10000> gfx{};
  gfx[0] = 1;

  gfx::BackgroundBuffer obj_bg1(512, 512);
  gfx::BackgroundBuffer obj_bg2(512, 512);
  gfx::BackgroundBuffer layout_bg1(512, 512);
  for (auto* buffer : {&obj_bg1, &obj_bg2, &layout_bg1}) {
    buffer->EnsureBitmapInitialized();
    buffer->bitmap().Fill(255);
  }

  ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());
  RoomObject lower(0x0034, /*x=*/2, /*y=*/3, /*size=*/0, /*layer=*/1);
  lower.tiles_loaded_ = true;
  lower.tiles_ = {gfx::TileInfo(/*id=*/0, /*pal=*/2, false, false, false)};
  gfx::PaletteGroup palette_group;

  const int pixel_x = (lower.x_ + 3) * 8;
  const int pixel_y = lower.y_ * 8;
  const int bitmap_width = obj_bg1.bitmap().width();
  const int opaque_index = pixel_y * bitmap_width + pixel_x;
  const int transparent_index = opaque_index + 1;
  const int outside_index = opaque_index + 8;
  ASSERT_TRUE(drawer
                  .DrawObject(lower, obj_bg1, obj_bg2, palette_group,
                              /*state=*/nullptr, /*layout_bg1=*/&layout_bg1)
                  .ok());
  ASSERT_NE(obj_bg1.bg1_reveal_mask_data()[opaque_index] & kBG2ObjectRevealMask,
            0);

  obj_bg1.SetBG1RevealMaskRect(gfx::BG1RevealMaskSource::kBG2Objects, pixel_x,
                               pixel_y, 8, 8);
  obj_bg1.SetBG1RevealMaskRect(gfx::BG1RevealMaskSource::kBG2Objects,
                               pixel_x + 8, pixel_y, 1, 1);
  obj_bg1.SetBG1RevealMaskRect(gfx::BG1RevealMaskSource::kBG2Layout, pixel_x,
                               pixel_y, 8, 8);
  ASSERT_NE(
      obj_bg1.bg1_reveal_mask_data()[transparent_index] & kBG2ObjectRevealMask,
      0);
  ASSERT_NE(
      obj_bg1.bg1_reveal_mask_data()[outside_index] & kBG2ObjectRevealMask, 0);

  RoomObject later_upper = lower;
  later_upper.layer_ = RoomObject::LayerType::BG1;
  ASSERT_TRUE(
      drawer.DrawObject(later_upper, obj_bg1, obj_bg2, palette_group).ok());

  const uint8_t layout_reveal_mask =
      static_cast<uint8_t>(gfx::BG1RevealMaskSource::kBG2Layout);
  for (int dy = 0; dy < 8; ++dy) {
    for (int dx = 0; dx < 8; ++dx) {
      const int inside_index = (pixel_y + dy) * bitmap_width + pixel_x + dx;
      const uint8_t remaining = obj_bg1.bg1_reveal_mask_data()[inside_index];
      EXPECT_EQ(remaining & kBG2ObjectRevealMask, 0)
          << "pixel=(" << dx << "," << dy << ")";
      EXPECT_NE(remaining & layout_reveal_mask, 0)
          << "pixel=(" << dx << "," << dy << ")";
    }
  }
  EXPECT_NE(
      obj_bg1.bg1_reveal_mask_data()[outside_index] & kBG2ObjectRevealMask, 0);
  EXPECT_NE(obj_bg1.bitmap().data()[opaque_index], 255);
  EXPECT_EQ(obj_bg1.bitmap().data()[transparent_index], 255);
  EXPECT_NE(
      layout_bg1.bg1_reveal_mask_data()[opaque_index] & kBG2ObjectRevealMask,
      0);
}

TEST(ObjectDrawerMaskPropagationTest, StoredBg2SpiralStairsUsePerPixelMasking) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(0);
  gfx[0] = 1;  // Only the tile's top-left pixel is opaque.

  gfx::BackgroundBuffer obj_bg1(512, 512);
  gfx::BackgroundBuffer obj_bg2(512, 512);
  gfx::BackgroundBuffer layout_bg1(512, 512);
  obj_bg1.EnsureBitmapInitialized();
  obj_bg2.EnsureBitmapInitialized();
  layout_bg1.EnsureBitmapInitialized();

  obj_bg1.bitmap().Fill(10);
  layout_bg1.bitmap().Fill(11);
  obj_bg2.bitmap().Fill(255);
  obj_bg1.ClearPriorityBuffer();
  obj_bg2.ClearPriorityBuffer();
  layout_bg1.ClearPriorityBuffer();

  ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());

  RoomObject obj(0x013B, /*x=*/2, /*y=*/3, /*size=*/0, /*layer=*/1);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 12; ++i) {
    obj.tiles_.push_back(
        gfx::TileInfo(/*id=*/0, /*pal=*/2, false, false, false));
  }

  gfx::PaletteGroup palette_group;

  const int base_x = obj.x_ * 8;
  const int base_y = obj.y_ * 8;
  const int opaque_idx = base_y * obj_bg1.bitmap().width() + base_x;
  const int transparent_idx = opaque_idx + 1;
  ASSERT_LT(transparent_idx, static_cast<int>(obj_bg1.bitmap().size()));
  ASSERT_TRUE(drawer
                  .DrawObject(obj, obj_bg1, obj_bg2, palette_group,
                              /*state=*/nullptr, /*layout_bg1=*/&layout_bg1)
                  .ok());

  EXPECT_EQ(obj_bg1.bitmap().data()[opaque_idx], 10);
  EXPECT_EQ(layout_bg1.bitmap().data()[opaque_idx], 11);
  EXPECT_NE(obj_bg1.bg1_reveal_mask_data()[opaque_idx] & kBG2ObjectRevealMask,
            0);
  EXPECT_NE(
      layout_bg1.bg1_reveal_mask_data()[opaque_idx] & kBG2ObjectRevealMask, 0);
  EXPECT_EQ(
      obj_bg1.bg1_reveal_mask_data()[transparent_idx] & kBG2ObjectRevealMask,
      0);
  EXPECT_EQ(
      layout_bg1.bg1_reveal_mask_data()[transparent_idx] & kBG2ObjectRevealMask,
      0);
}

TEST(ObjectDrawerRegistryReplayTest,
     AutoStairsNorthMultiLayerDrawsToBothLayersColumnMajor) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 4;
  constexpr int kY = 6;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0130, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/16));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  const auto expected = MakeColumnMajorSnapshot(kX, kY, 4, 4, 0);

  ExpectTraceMatchesSnapshot(bg1, expected);
  ExpectTraceMatchesSnapshot(bg2, expected);
}

TEST(ObjectDrawerRegistryReplayTest,
     AutoStairsMergedLayerKeepsTargetLayerAndColumnMajorOrder) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 5;
  constexpr int kY = 7;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0132, kX, kY, /*size=*/0, RoomObject::LayerType::BG2,
      MakeSequentialTiles(/*count=*/16));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  const auto expected = MakeColumnMajorSnapshot(kX, kY, 4, 4, 0);

  EXPECT_TRUE(bg1.empty());
  ExpectTraceMatchesSnapshot(bg2, expected);
}

TEST(ObjectDrawerRegistryReplayTest,
     SpiralStairsRastersFollowStoredLayerInColumnMajorOrder) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 3;
  constexpr int kY = 5;
  const auto expected = MakeColumnMajorSnapshot(kX, kY, 4, 3, 0);

  for (const int object_id : {0x0138, 0x0139, 0x013A, 0x013B}) {
    for (const auto stored_layer :
         {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
      SCOPED_TRACE(::testing::Message()
                   << "object=0x" << std::hex << object_id
                   << " layer=" << static_cast<int>(stored_layer));
      const auto trace =
          ReplayObjectTrace(object_id, kX, kY, /*size=*/0, stored_layer,
                            MakeSequentialTiles(/*count=*/12));
      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);

      if (stored_layer == RoomObject::LayerType::BG1) {
        ExpectTraceMatchesSnapshot(bg1, expected);
        EXPECT_TRUE(bg2.empty());
      } else {
        EXPECT_TRUE(bg1.empty());
        ExpectTraceMatchesSnapshot(bg2, expected);
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     SpiralStairsPromoteFixedMapFlanksWithoutRasterOrCoverage) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  std::array<uint8_t, 0x10000> room_gfx{};
  room_gfx.fill(1);
  ObjectDrawer drawer(&rom, /*room_id=*/0x77, room_gfx.data());
  gfx::PaletteGroup palette_group;

  struct SpiralCase {
    int object_id;
    RoomObject::LayerType stored_layer;
    bool priority_on_upper;
  };
  const std::array<SpiralCase, 4> cases = {{
      {0x0138, RoomObject::LayerType::BG2, true},
      {0x0139, RoomObject::LayerType::BG2, true},
      {0x013A, RoomObject::LayerType::BG1, false},
      {0x013B, RoomObject::LayerType::BG1, false},
  }};

  constexpr int kX = 3;
  constexpr int kY = 5;
  for (const auto& test_case : cases) {
    SCOPED_TRACE(::testing::Message()
                 << "object=0x" << std::hex << test_case.object_id);
    gfx::BackgroundBuffer object_upper(512, 512);
    gfx::BackgroundBuffer object_lower(512, 512);
    gfx::BackgroundBuffer layout_upper(512, 512);
    gfx::BackgroundBuffer layout_lower(512, 512);
    for (auto* buffer :
         {&object_upper, &object_lower, &layout_upper, &layout_lower}) {
      InitializeEmptyDoorBuffer(*buffer);
    }

    RoomObject object(test_case.object_id, kX, kY, /*size=*/0,
                      static_cast<int>(test_case.stored_layer));
    object.tiles_loaded_ = true;
    object.tiles_ = MakeSequentialTiles(/*count=*/12);

    ASSERT_TRUE(drawer
                    .DrawObject(object, object_upper, object_lower,
                                palette_group, /*state=*/nullptr, &layout_upper,
                                &layout_lower)
                    .ok());

    const auto& raster = test_case.stored_layer == RoomObject::LayerType::BG1
                             ? object_upper
                             : object_lower;
    const auto& other_object =
        test_case.stored_layer == RoomObject::LayerType::BG1 ? object_lower
                                                             : object_upper;
    ExpectOnlyCoverageRect(raster, kX, kY, /*width_tiles=*/4,
                           /*height_tiles=*/3);
    ExpectOnlyCoverageRect(other_object, 0, 0, 0, 0);

    const auto& fixed_object =
        test_case.priority_on_upper ? object_upper : object_lower;
    const auto& fixed_layout =
        test_case.priority_on_upper ? layout_upper : layout_lower;
    const auto& opposite_layout =
        test_case.priority_on_upper ? layout_lower : layout_upper;
    for (const int flank_x : {kX - 1, kX + 4}) {
      ExpectPriorityRectSet(fixed_object, flank_x, kY, 1, 1);
      ExpectPriorityRectSet(fixed_layout, flank_x, kY, 1, 1);
    }
    ExpectOnlyCoverageRect(fixed_layout, 0, 0, 0, 0);
    ExpectOnlyCoverageRect(opposite_layout, 0, 0, 0, 0);
    ExpectOnlyPriorityRect(opposite_layout, 0, 0, 0, 0);
    ExpectBitmapFilledWith(fixed_layout, 255);
    ExpectBitmapFilledWith(opposite_layout, 255);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     StraightInterroomUpperAlwaysRendersOnBg1InColumnMajorOrder) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 6;
  constexpr int kY = 4;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0F9E, kX, kY, /*size=*/0, RoomObject::LayerType::BG2,
      MakeSequentialTiles(/*count=*/16));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  const auto expected = MakeColumnMajorSnapshot(kX, kY, 4, 4, 0);

  ExpectTraceMatchesSnapshot(bg1, expected);
  EXPECT_TRUE(bg2.empty());
}

TEST(ObjectDrawerRegistryReplayTest,
     StraightInterroomNorthLowerRendersBodyOnBg2AndFrontEdgeOnBg1) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 6;
  constexpr int kY = 4;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0FA6, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/16));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  const auto expected_bg2 = MakeColumnMajorSnapshot(kX, kY, 4, 4, 0);
  const std::vector<SnapshotTileWrite> expected_bg1 = {
      {kX + 0, kY + 0, 0},
      {kX + 1, kY + 0, 4},
      {kX + 2, kY + 0, 8},
      {kX + 3, kY + 0, 12},
  };

  ExpectTraceMatchesSnapshot(bg2, expected_bg2);
  ExpectTraceMatchesSnapshot(bg1, expected_bg1);
}

TEST(ObjectDrawerRegistryReplayTest,
     StraightInterroomSouthLowerRendersBodyOnBg2AndFrontEdgeOnBg1) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 6;
  constexpr int kY = 4;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0FA8, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/16));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  const auto expected_bg2 = MakeColumnMajorSnapshot(kX, kY, 4, 4, 0);
  const std::vector<SnapshotTileWrite> expected_bg1 = {
      {kX + 0, kY + 3, 3},
      {kX + 1, kY + 3, 7},
      {kX + 2, kY + 3, 11},
      {kX + 3, kY + 3, 15},
  };

  ExpectTraceMatchesSnapshot(bg2, expected_bg2);
  ExpectTraceMatchesSnapshot(bg1, expected_bg1);
}

TEST(ObjectDrawerRegistryReplayTest,
     StraightInterroomLowerPromotesFixedBg1ColumnWithoutPaintingIt) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(1024 * 1024, 0)).ok());
  std::array<uint8_t, 0x10000> room_gfx{};
  room_gfx.fill(1);
  gfx::PaletteGroup palette_group;

  struct Case {
    int16_t object_id;
    int priority_start_y;
    int bg1_raster_y;
  };
  constexpr int kX = 8;
  constexpr int kY = 8;
  const std::array<Case, 2> cases = {
      {{0x0FA6, kY - 4, kY}, {0x0FA8, kY + 4, kY + 3}}};

  for (const auto& test_case : cases) {
    SCOPED_TRACE(::testing::Message()
                 << "object=0x" << std::hex << test_case.object_id);
    gfx::BackgroundBuffer object_bg1(512, 512);
    gfx::BackgroundBuffer object_bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    for (auto* buffer : {&object_bg1, &object_bg2, &layout_bg1, &layout_bg2}) {
      InitializeEmptyDoorBuffer(*buffer);
    }

    ObjectDrawer drawer(&rom, /*room_id=*/0x51, room_gfx.data());
    RoomObject object(test_case.object_id, kX, kY, /*size=*/0,
                      RoomObject::LayerType::BG2);
    object.tiles_loaded_ = true;
    object.tiles_ = MakeSequentialTiles(/*count=*/16);
    ASSERT_TRUE(drawer
                    .DrawObject(object, object_bg1, object_bg2, palette_group,
                                /*state=*/nullptr, &layout_bg1, &layout_bg2)
                    .ok());

    ExpectOnlyCoverageRect(object_bg1, kX, test_case.bg1_raster_y,
                           /*width_tiles=*/4, /*height_tiles=*/1);
    ExpectOnlyCoverageRect(object_bg2, kX, kY, /*width_tiles=*/4,
                           /*height_tiles=*/4);
    ExpectOnlyCoverageRect(layout_bg1, 0, 0, 0, 0);
    ExpectOnlyCoverageRect(layout_bg2, 0, 0, 0, 0);

    ExpectPriorityRectSet(object_bg1, kX, test_case.priority_start_y,
                          /*width_tiles=*/1, /*height_tiles=*/4);
    ExpectPriorityRectSet(layout_bg1, kX, test_case.priority_start_y,
                          /*width_tiles=*/1, /*height_tiles=*/4);
    EXPECT_EQ(object_bg2.GetPriorityAt(kX * 8, test_case.priority_start_y * 8),
              0xFF);
    EXPECT_EQ(layout_bg2.GetPriorityAt(kX * 8, test_case.priority_start_y * 8),
              0xFF);

    const int priority_pixel = test_case.priority_start_y * 8 * 512 + kX * 8;
    ASSERT_LT(priority_pixel,
              static_cast<int>(object_bg1.bitmap().vector().size()));
    EXPECT_EQ(object_bg1.bitmap().vector()[priority_pixel], 255);
    EXPECT_EQ(layout_bg1.bitmap().vector()[priority_pixel], 255);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     WaterHopStairsNorthUseSingleLayerRowMajor4x2Order) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 8;
  constexpr int kY = 9;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0135, kX, kY, /*size=*/0, RoomObject::LayerType::BG2,
      MakeSequentialTiles(/*count=*/8));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  const auto expected = MakeRowMajorSnapshot(kX, kY, 4, 2, 0);

  EXPECT_TRUE(bg1.empty());
  ExpectTraceMatchesSnapshot(bg2, expected);
}

TEST(ObjectDrawerRegistryReplayTest,
     WaterHopStairsSouthDrawToBothLayersInRowMajor4x2Order) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 8;
  constexpr int kY = 9;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0136, kX, kY, /*size=*/0, RoomObject::LayerType::BG2,
      MakeSequentialTiles(/*count=*/8));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  const auto expected = MakeRowMajorSnapshot(kX, kY, 4, 2, 0);

  ExpectTraceMatchesSnapshot(bg1, expected);
  ExpectTraceMatchesSnapshot(bg2, expected);
}

TEST(ObjectDrawerRegistryReplayTest,
     DamFloodGateUsesClosedTilesByDefaultInColumnMajor10x4Order) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 3;
  constexpr int kY = 4;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0137, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/80));

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  const auto expected = MakeColumnMajorSnapshot(kX, kY, 10, 4, 0);

  ExpectTraceMatchesSnapshot(bg1, expected);
  EXPECT_TRUE(bg2.empty());
}

TEST(ObjectDrawerRegistryReplayTest,
     DamFloodGateUsesOpenTilesWhenStateIsActive) {
  ScopedCustomObjectsFlag disable_custom(false);

  FakeDungeonState state;
  state.dam_floodgate_open = true;

  constexpr int kX = 3;
  constexpr int kY = 4;
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0137, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/80), &state);

  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  const auto expected = MakeColumnMajorSnapshot(kX, kY, 10, 4, 40);

  ExpectTraceMatchesSnapshot(bg1, expected);
}

TEST(ObjectDrawerMaskPropagationTest,
     DiagonalMaskBObjectsUsePerPixelBg1Masking) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(0);
  gfx[0] = 1;  // Only the top-left pixel of each tile is opaque.

  gfx::PaletteGroup palette_group;

  for (const int object_id : {0x00A9, 0x00AA, 0x00AB, 0x00AC}) {
    auto trace = ReplayObjectTrace(object_id, /*x=*/2, /*y=*/3, /*size=*/0,
                                   RoomObject::LayerType::BG2,
                                   MakeSequentialTiles(/*count=*/1));
    const auto bg2_trace =
        FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
    ASSERT_FALSE(bg2_trace.empty()) << object_id;

    gfx::BackgroundBuffer obj_bg1(512, 512);
    gfx::BackgroundBuffer obj_bg2(512, 512);
    gfx::BackgroundBuffer layout_bg1(512, 512);
    obj_bg1.EnsureBitmapInitialized();
    obj_bg2.EnsureBitmapInitialized();
    layout_bg1.EnsureBitmapInitialized();

    obj_bg1.bitmap().Fill(10);
    layout_bg1.bitmap().Fill(11);
    obj_bg2.bitmap().Fill(255);
    obj_bg1.ClearPriorityBuffer();
    obj_bg2.ClearPriorityBuffer();
    layout_bg1.ClearPriorityBuffer();

    ObjectDrawer drawer(&rom, /*room_id=*/0, gfx.data());

    RoomObject obj(object_id, /*x=*/2, /*y=*/3, /*size=*/0, /*layer=*/1);
    obj.tiles_loaded_ = true;
    obj.tiles_ = MakeSequentialTiles(/*count=*/1);

    ASSERT_TRUE(drawer
                    .DrawObject(obj, obj_bg1, obj_bg2, palette_group,
                                /*state=*/nullptr,
                                /*layout_bg1=*/&layout_bg1)
                    .ok())
        << object_id;

    const int opaque_x = bg2_trace.front().x_tile * 8;
    const int opaque_y = bg2_trace.front().y_tile * 8;
    const int opaque_idx = opaque_y * obj_bg1.bitmap().width() + opaque_x;
    const int transparent_idx = opaque_idx + 1;

    ASSERT_LT(transparent_idx, static_cast<int>(obj_bg1.bitmap().size()));
    EXPECT_EQ(obj_bg1.bitmap().data()[opaque_idx], 10) << object_id;
    EXPECT_EQ(layout_bg1.bitmap().data()[opaque_idx], 11) << object_id;
    EXPECT_NE(obj_bg1.bg1_reveal_mask_data()[opaque_idx] & kBG2ObjectRevealMask,
              0)
        << object_id;
    EXPECT_NE(
        layout_bg1.bg1_reveal_mask_data()[opaque_idx] & kBG2ObjectRevealMask, 0)
        << object_id;
    EXPECT_EQ(
        obj_bg1.bg1_reveal_mask_data()[transparent_idx] & kBG2ObjectRevealMask,
        0)
        << object_id;
    EXPECT_EQ(layout_bg1.bg1_reveal_mask_data()[transparent_idx] &
                  kBG2ObjectRevealMask,
              0)
        << object_id;
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     PrisonCellDrawsOnlyToObjectStreamTargetLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  std::array<uint8_t, 0x10000> gfx{};
  gfx.fill(1);

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  bg1.EnsureBitmapInitialized();
  bg2.EnsureBitmapInitialized();
  bg1.bitmap().Fill(255);
  bg2.bitmap().Fill(255);

  ObjectDrawer drawer(&rom, /*room_id=*/0x10, gfx.data());

  // PrisonCell maps to routine 97. ZScream "0x20D" corresponds to 0xF8D in
  // our decoded Type 3 ID space (0xF80 + 0x0D).
  gfx::PaletteGroup palette_group;
  for (const auto layer :
       {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
    SCOPED_TRACE(static_cast<int>(layer));
    RoomObject cell(0x0F8D, /*x=*/2, /*y=*/2, /*size=*/0,
                    static_cast<int>(layer));
    cell.tiles_loaded_ = true;
    cell.tiles_.clear();
    for (int i = 0; i < 6; ++i) {
      cell.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                          /*vertical=*/false,
                                          /*horizontal=*/true, /*over=*/false));
    }

    std::vector<ObjectDrawer::TileTrace> trace;
    drawer.SetTraceCollector(&trace, /*trace_only=*/true);
    ASSERT_TRUE(drawer.DrawObject(cell, bg1, bg2, palette_group).ok());
    ASSERT_EQ(trace.size(), 48u);
    for (const auto& write : trace) {
      EXPECT_EQ(write.layer, static_cast<uint8_t>(layer));
      EXPECT_NE(write.flags & 0x1, 0)
          << "USDASM ORA #$4000 must not toggle an existing H-flip off";
    }
    drawer.ClearTraceCollector();
  }
}

TEST(ObjectDrawerCannonHoleTest, RightwardsDrawsFirstMiddleAndClosingSegments) {
  ScopedCustomObjectsFlag disable_custom(false);

  Rom rom;
  std::vector<uint8_t> dummy_rom(1024 * 1024, 0);
  rom.LoadFromData(dummy_rom);

  ObjectDrawer drawer(&rom, /*room_id=*/0, /*room_gfx_buffer=*/nullptr);

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  // Objects 0x51/0x52 use RoomDraw_RightwardsCannonHole4x3_1to16 ($01:9CC6):
  // size+1 two-column segments from words 0..5 (first) and 6..11 (middle,
  // PHX/PLX), then one closing segment from words 12..17 (ADC #$000C). Game
  // tilemap captures of rooms 0x0B9 and 0x0D9 show this layout.
  //
  // size=1 => first + one middle + closing = 3 segments = 6 columns.
  RoomObject obj(0x0051, /*x=*/10, /*y=*/20, /*size=*/1, /*layer=*/0);
  obj.tiles_loaded_ = true;
  obj.tiles_.clear();
  for (int i = 0; i < 18; ++i) {
    obj.tiles_.push_back(gfx::TileInfo(static_cast<uint16_t>(i), /*pal=*/2,
                                       false, false, false));
  }

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/true);

  ASSERT_TRUE(drawer.DrawObject(obj, bg1, bg2, palette_group).ok());
  ASSERT_EQ(trace.size(), 18u);

  // Column-major within each segment: column x holds words first+3x..+2.
  for (int segment = 0; segment < 3; ++segment) {
    const int first = segment * 6;
    for (int x = 0; x < 2; ++x) {
      for (int y = 0; y < 3; ++y) {
        const auto& t = trace[static_cast<size_t>(first + x * 3 + y)];
        EXPECT_EQ(t.x_tile, 10 + segment * 2 + x);
        EXPECT_EQ(t.y_tile, 20 + y);
        EXPECT_EQ(t.tile_id, first + x * 3 + y);
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     RightwardsBigRailUsesUsdasmStartMiddleEndColumns) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 4;
  constexpr int kY = 6;
  constexpr uint8_t kSize = 1;  // middle columns = size + 2 = 3

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x005D, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/15));
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

  std::vector<SnapshotTileWrite> expected;
  expected.reserve(21);

  auto append_column = [&](int x, uint16_t top, uint16_t mid, uint16_t bot) {
    expected.push_back({x, kY + 0, top});
    expected.push_back({x, kY + 1, mid});
    expected.push_back({x, kY + 2, bot});
  };

  append_column(kX + 0, 0, 1, 2);
  append_column(kX + 1, 3, 4, 5);
  append_column(kX + 2, 6, 7, 8);
  append_column(kX + 3, 6, 7, 8);
  append_column(kX + 4, 6, 7, 8);
  append_column(kX + 5, 9, 10, 11);
  append_column(kX + 6, 12, 13, 14);

  ExpectTraceMatchesSnapshot(bg1, expected);
}

std::vector<SnapshotTileWrite> MakeBigHoleSnapshot(int x, int y, uint8_t size) {
  const int max = static_cast<int>(size & 0x0F) + 3;
  std::vector<SnapshotTileWrite> out;
  out.reserve(16);

  out.push_back({x, y, 8});
  out.push_back({x + max, y, 14});
  out.push_back({x, y + max, 17});
  out.push_back({x + max, y + max, 23});

  for (int xx = 1; xx < max; ++xx) {
    for (int yy = 1; yy < max; ++yy) {
      out.push_back({x + xx, y + yy, 0});
    }
    out.push_back({x + xx, y, 10});
    out.push_back({x + xx, y + max, 19});
  }
  for (int yy = 1; yy < max; ++yy) {
    out.push_back({x, y + yy, 9});
    out.push_back({x + max, y + yy, 15});
  }
  return out;
}

std::vector<SnapshotTileWrite> MakeTableRockSnapshot(int x, int y,
                                                     uint8_t size) {
  // RoomDraw_TableRock4x4_1to16 ($01:93DC): rows of [left, (A, B) x
  // size_x+1, right] from payload row 0, then row 1 repeated 2*size_y+1
  // times, then rows 2 and 3.
  const int size_x = (size >> 2) & 0x03;
  const int size_y = size & 0x03;

  std::vector<SnapshotTileWrite> out;
  auto add_row = [&](int row_y, int payload_row) {
    const uint16_t first = static_cast<uint16_t>(payload_row * 4);
    out.push_back({x, row_y, first});
    for (int pair = 0; pair <= size_x; ++pair) {
      out.push_back(
          {x + 1 + pair * 2, row_y, static_cast<uint16_t>(first + 1)});
      out.push_back(
          {x + 2 + pair * 2, row_y, static_cast<uint16_t>(first + 2)});
    }
    out.push_back(
        {x + 3 + size_x * 2, row_y, static_cast<uint16_t>(first + 3)});
  };
  int row_y = y;
  add_row(row_y++, 0);
  for (int i = 0; i < 2 * size_y + 1; ++i) {
    add_row(row_y++, 1);
  }
  add_row(row_y++, 2);
  add_row(row_y, 3);
  return out;
}

std::vector<SnapshotTileWrite> MakeWaterOverlaySnapshot(int x, int y,
                                                        uint8_t size) {
  const int size_x = (size >> 2) & 0x03;
  const int size_y = size & 0x03;
  const int count_x = size_x + 2;
  const int count_y = size_y + 2;

  std::vector<SnapshotTileWrite> out;
  out.reserve(count_x * count_y * 16);

  for (int yy = 0; yy < count_y; ++yy) {
    for (int xx = 0; xx < count_x; ++xx) {
      const int base_x = x + (xx * 4);
      const int base_y = y + (yy * 4);
      for (int tile_x = 0; tile_x < 4; ++tile_x) {
        out.push_back({base_x + tile_x, base_y, static_cast<uint16_t>(tile_x)});
        out.push_back(
            {base_x + tile_x, base_y + 2, static_cast<uint16_t>(tile_x)});
        out.push_back(
            {base_x + tile_x, base_y + 1, static_cast<uint16_t>(4 + tile_x)});
        out.push_back(
            {base_x + tile_x, base_y + 3, static_cast<uint16_t>(4 + tile_x)});
      }
    }
  }
  return out;
}

// 0xDA (RoomDraw_WaterOverlayB8x8_1to16): 2*size_y+3 two-row chunks.
std::vector<SnapshotTileWrite> MakeFloodWaterBSnapshot(int x, int y,
                                                       uint8_t size) {
  const int count_x = ((size >> 2) & 0x03) + 2;
  const int chunks = 2 * (size & 0x03) + 3;
  std::vector<SnapshotTileWrite> out;
  for (int chunk = 0; chunk < chunks; ++chunk) {
    for (int xx = 0; xx < count_x; ++xx) {
      for (int tile_x = 0; tile_x < 4; ++tile_x) {
        out.push_back({x + xx * 4 + tile_x, y + chunk * 2,
                       static_cast<uint16_t>(tile_x)});
        out.push_back({x + xx * 4 + tile_x, y + chunk * 2 + 1,
                       static_cast<uint16_t>(4 + tile_x)});
      }
    }
  }
  return out;
}

TEST(ObjectDrawerRegistryReplayTest,
     BigHoleDrawsBorderedInteriorWithUsdasmTileIndices) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 7;
  constexpr int kY = 9;
  constexpr uint8_t kSize = 0;

  const auto trace = ReplayObjectTrace(
      /*object_id=*/0x00A4, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/24));
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

  ExpectTraceMatchesSnapshot(bg1, MakeBigHoleSnapshot(kX, kY, kSize));
  EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG2).empty());
}

TEST(ObjectDrawerRegistryReplayTest,
     TableRockDrawsFourByFourStampWithUsdasmTileIndices) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 5;
  constexpr int kY = 6;
  constexpr uint8_t kSize = 0;

  const auto trace = ReplayObjectTrace(
      /*object_id=*/0x00DD, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/16));
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

  ExpectTraceMatchesSnapshot(bg1, MakeTableRockSnapshot(kX, kY, kSize));
  EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG2).empty());
}

TEST(ObjectDrawerRegistryReplayTest,
     FloodWaterOverlayDrawsEightByEightStampGridOnBg2) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 3;
  constexpr int kY = 4;
  constexpr uint8_t kSize = 0;

  for (const int object_id : {0x00D8, 0x00DA}) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << object_id);

    const auto trace =
        ReplayObjectTrace(object_id, kX, kY, kSize, RoomObject::LayerType::BG2,
                          MakeSequentialTiles(/*count=*/8));
    const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);

    ExpectTraceMatchesSnapshot(
        bg2, object_id == 0x00DA ? MakeFloodWaterBSnapshot(kX, kY, kSize)
                                 : MakeWaterOverlaySnapshot(kX, kY, kSize));
    EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG1).empty());
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     LongHorizontalAndVerticalRailsUseMatchingCornerMiddleEndSpans) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 4;
  constexpr int kY = 6;
  constexpr uint8_t kSize = 2;  // middle span = size + 21 = 23

  const auto horizontal = ReplayObjectTrace(
      /*object_id=*/0x005F, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/3));
  const auto vertical = ReplayObjectTrace(
      /*object_id=*/0x008A, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/3));

  const auto h_bg1 = FilterTraceByLayer(horizontal, RoomObject::LayerType::BG1);
  const auto v_bg1 = FilterTraceByLayer(vertical, RoomObject::LayerType::BG1);

  EXPECT_EQ(h_bg1.size(), v_bg1.size());
  const int expected_span = static_cast<int>(kSize) + 23;
  ExpectTraceBounds(h_bg1, kX, kY, kX + expected_span - 1, kY);
  ExpectTraceBounds(v_bg1, kX, kY, kX, kY + expected_span - 1);

  for (int offset = 0; offset < expected_span; ++offset) {
    EXPECT_TRUE(TraceHasWriteAt(h_bg1, kX + offset, kY)) << "offset=" << offset;
    EXPECT_TRUE(TraceHasWriteAt(v_bg1, kX, kY + offset)) << "offset=" << offset;
  }

  EXPECT_EQ(h_bg1.front().tile_id, 0);
  EXPECT_EQ(v_bg1.front().tile_id, 0);
  EXPECT_EQ(h_bg1.back().tile_id, 2);
  EXPECT_EQ(v_bg1.back().tile_id, 2);
}

TEST(ObjectDrawerRegistryReplayTest,
     DownwardsBigRailUsesUsdasmTopMiddleBottomSegments) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 6;
  constexpr int kY = 5;
  constexpr uint8_t kSize = 1;  // middle rows = size + 1 = 2

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0088, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/12));
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

  const std::vector<SnapshotTileWrite> expected = {
      // Top 2x2 cap (column-major).
      {kX + 0, kY + 0, 0},
      {kX + 0, kY + 1, 1},
      {kX + 1, kY + 0, 2},
      {kX + 1, kY + 1, 3},
      // Middle repeated 2x1 rows.
      {kX + 0, kY + 2, 4},
      {kX + 1, kY + 2, 5},
      {kX + 0, kY + 3, 4},
      {kX + 1, kY + 3, 5},
      // Bottom 2 columns x 3 rows.
      {kX + 0, kY + 4, 6},
      {kX + 0, kY + 5, 7},
      {kX + 0, kY + 6, 8},
      {kX + 1, kY + 4, 9},
      {kX + 1, kY + 5, 10},
      {kX + 1, kY + 6, 11},
  };

  ExpectTraceMatchesSnapshot(bg1, expected);
}

TEST(ObjectDrawerRegistryReplayTest,
     DownwardsCannonHoleUsesUsdasmSegmentRepeatAndEdge) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 8;
  constexpr int kY = 9;
  constexpr uint8_t kSize = 1;  // first + one middle + closing segment.

  // RoomDraw_DownwardsCannonHole3x4_1to16 ($01:9CEB): first segment from
  // words 0..5, middle segments from 6..11 (PHX/PLX), closing from 12..17.
  // Room 0x0D9's game tilemap shows this layout for 0x85/0x86.
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x0085, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/18));
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

  std::vector<SnapshotTileWrite> expected;
  for (int segment = 0; segment < 3; ++segment) {
    for (int y = 0; y < 2; ++y) {
      for (int x = 0; x < 3; ++x) {
        expected.push_back({kX + x, kY + segment * 2 + y,
                            static_cast<uint16_t>(segment * 6 + y * 3 + x)});
      }
    }
  }
  ExpectTraceMatchesSnapshot(bg1, expected);
}

TEST(ObjectDrawerRegistryReplayTest,
     RightwardsDecor4x3Spaced4UsesEightTileStride) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 5;
  constexpr int kY = 7;
  constexpr uint8_t kSize = 2;  // count = size + 1 = 3 stamps.

  // 0x03A and 0x03B use this routine (usdasm type-1 table entries 03A/03B).
  auto trace = ReplayObjectTrace(
      /*object_id=*/0x003A, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/12));
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

  ASSERT_EQ(bg1.size(), 36u);
  ExpectTraceBounds(bg1, kX, kY, kX + 19, kY + 2);

  // usdasm RoomDraw_RightwardsDecor4x3spaced4_1to16 ($01:9387)
  // draws a 4x3 stamp, then ADC #$0008 after RoomDraw_1x3N_rightwards.
  // The helper already advanced by four tile columns, so the next stamp starts
  // eight tile columns after the previous one.
  EXPECT_TRUE(TraceHasWriteAt(bg1, kX + 0, kY));
  EXPECT_TRUE(TraceHasWriteAt(bg1, kX + 8, kY));
  EXPECT_TRUE(TraceHasWriteAt(bg1, kX + 16, kY));
  EXPECT_FALSE(TraceHasWriteAt(bg1, kX + 6, kY));
  EXPECT_FALSE(TraceHasWriteAt(bg1, kX + 12, kY));
}

// Subtype-3 table rocks draw one 4x3 block: USDASM maps 0xF94, 0xFCE, 0xFE7,
// 0xFE8 and 0xFF9 to RoomDraw_TableRock4x3, and a type-3 object's size bits
// are part of its ID, so nothing repeats. Room tilemaps captured from the game
// show a single block for every vanilla placement.
TEST(ObjectDrawerRegistryReplayTest, Subtype3TableRockDrawsOnce) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 5;
  constexpr int kY = 7;
  for (int16_t object_id : {0x0F94, 0x0FCE, 0x0FE7, 0x0FE8, 0x0FF9}) {
    SCOPED_TRACE(object_id);
    auto trace = ReplayObjectTrace(object_id, kX, kY, /*size=*/13,
                                   RoomObject::LayerType::BG1,
                                   MakeSequentialTiles(/*count=*/12));
    const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
    ASSERT_EQ(bg1.size(), 12u);
    ExpectTraceBounds(bg1, kX, kY, kX + 3, kY + 2);
  }
}

// USDASM RoomDraw_BG2MaskFull (type-3 0xFF3) fills the whole layer of the
// object's list with $01EC, the tilemap erase word, whatever its position.
TEST(ObjectDrawerRegistryReplayTest, BG2MaskFullErasesTheWholeLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  auto trace = ReplayObjectTrace(0x0FF3, /*x=*/20, /*y=*/30, /*size=*/0,
                                 RoomObject::LayerType::BG2, {});
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG1).empty());
  ASSERT_EQ(bg2.size(), 64u * 64u);
  ExpectTraceBounds(bg2, 0, 0, 63, 63);
  for (const auto& tile : bg2) {
    ASSERT_EQ(tile.tile_id, 0x1EC);
    ASSERT_EQ(tile.flags, 0);
  }
}

// USDASM RoomDraw_LampCones (type-3 0xFAA) writes four 12x12 row-major blocks
// from RoomDrawObjectData straight to BG2 at fixed tilemap offsets, ignoring
// the object's position, size and list.
TEST(ObjectDrawerRegistryReplayTest, LampConesUseFixedBg2Blocks) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kDataBase = 0x1B52;  // RoomDrawObjectData
  // First word of the first cone and last word of the fourth cone.
  const std::vector<std::pair<int, uint16_t>> words = {
      {kDataBase + 0x16DC, 0x1234}, {kDataBase + 0x1A2A + 143 * 2, 0x4321}};
  auto trace = ReplayObjectTrace(0x0FAA, /*x=*/3, /*y=*/5, /*size=*/7,
                                 RoomObject::LayerType::BG1, {},
                                 /*state=*/nullptr, words);
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG1).empty());
  ASSERT_EQ(bg2.size(), 4u * 12u * 12u);
  ExpectTraceBounds(bg2, 10, 10, 53, 53);
  EXPECT_TRUE(TraceHasWriteAt(bg2, 21, 21));
  EXPECT_FALSE(TraceHasWriteAt(bg2, 22, 22));  // gap between cones
  for (const auto& tile : bg2) {
    if (tile.x_tile == 10 && tile.y_tile == 10) {
      EXPECT_EQ(tile.tile_id, 0x234);
    }
    if (tile.x_tile == 53 && tile.y_tile == 53) {
      EXPECT_EQ(tile.tile_id, 0x321);
    }
  }
}

// USDASM RoomDraw_AgahnimsWindows (type-3 0xFAE) is a fixed stamp relative
// to the object's tilemap offset: sections a-f store 359 words on BG1, and the
// room tilemaps of 0x00D and 0x020 captured from the game match it.
TEST(ObjectDrawerRegistryReplayTest, AgahnimsWindowsStoresTheFixedStamp) {
  ScopedCustomObjectsFlag disable_custom(false);

  auto trace = ReplayObjectTrace(0x0FAE, /*x=*/0, /*y=*/32, /*size=*/11,
                                 RoomObject::LayerType::BG1, {});
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
  EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG2).empty());
  ASSERT_EQ(bg1.size(), 359u);
  // Leftmost store is .next_b at $7E2504 (column 2); rightmost is .next_c's
  // mirrored edge at $7E25BA (column 29); rows span $220E..$2BBA+5*$80.
  ExpectTraceBounds(bg1, 2, 32 + 4, 29, 32 + 28);
}

// USDASM RoomDraw_VitreousGooGraphics (type-3 0xFE2) always stores to BG2:
// 22x11 from obj20F6 plus a 3x2 block at column +9, rows +11..+12.
TEST(ObjectDrawerRegistryReplayTest, VitreousGooDrawsOnBg2) {
  ScopedCustomObjectsFlag disable_custom(false);

  auto trace = ReplayObjectTrace(0x0FE2, /*x=*/5, /*y=*/6, /*size=*/2,
                                 RoomObject::LayerType::BG1, {});
  const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
  EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG1).empty());
  ASSERT_EQ(bg2.size(), 22u * 11u + 6u);
  ExpectTraceBounds(bg2, 5, 6, 5 + 21, 6 + 12);
}

// USDASM RoomDraw_SomeBigDecors: Kholdstare's (0xF95) and Trinexx's (0xFF2)
// shells are 10x8 blocks on the object's own layer.
TEST(ObjectDrawerRegistryReplayTest, BossShellsDrawTenByEightOnTheirLayer) {
  ScopedCustomObjectsFlag disable_custom(false);

  for (int16_t object_id : {0x0F95, 0x0FF2}) {
    SCOPED_TRACE(object_id);
    auto trace = ReplayObjectTrace(object_id, /*x=*/11, /*y=*/38, /*size=*/8,
                                   RoomObject::LayerType::BG2, {});
    const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
    EXPECT_TRUE(FilterTraceByLayer(trace, RoomObject::LayerType::BG1).empty());
    ASSERT_EQ(bg2.size(), 80u);
    ExpectTraceBounds(bg2, 11, 38, 20, 45);
  }
}

// 0xFC8 and 0xFFA are RoomDraw_4x4: one column-major 4x4 block.
TEST(ObjectDrawerRegistryReplayTest, Subtype3Single4x4DrawsOnce) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 5;
  constexpr int kY = 7;
  for (int16_t object_id : {0x0FC8, 0x0FFA}) {
    SCOPED_TRACE(object_id);
    auto trace = ReplayObjectTrace(object_id, kX, kY, /*size=*/6,
                                   RoomObject::LayerType::BG1,
                                   MakeSequentialTiles(/*count=*/16));
    const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
    ASSERT_EQ(bg1.size(), 16u);
    ExpectTraceBounds(bg1, kX, kY, kX + 3, kY + 3);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     OpenChestPlatformUsesTwoBitSizeFieldsAndFullSegmentHelper) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 4;
  constexpr int kY = 6;
  constexpr uint8_t kSize = 0x05;  // size_x=1, size_y=1.

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x00DC, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/21));
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

  // Width = 2*size_x + 10, height = 2*size_y + 7.
  ASSERT_EQ(bg1.size(), 108u);
  ExpectTraceBounds(bg1, kX, kY, kX + 11, kY + 8);

  EXPECT_EQ(LastTileIdAt(bg1, kX + 0, kY + 0), 0);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 1, kY + 0), 3);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 2, kY + 0), 3);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 3, kY + 0), 6);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 4, kY + 0), 9);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 7, kY + 0), 9);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 8, kY + 0), 12);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 9, kY + 0), 15);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 10, kY + 0), 15);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 11, kY + 0), 18);

  EXPECT_EQ(LastTileIdAt(bg1, kX + 0, kY + 7), 1);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 11, kY + 7), 19);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 0, kY + 8), 2);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 11, kY + 8), 20);
}

TEST(ObjectDrawerRegistryReplayTest,
     ClosedChestPlatformUsesTwoBitSizeFieldsAndCenterOverlay) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 2;
  constexpr int kY = 4;
  constexpr uint8_t kSize = 0x03;  // size_x=0, size_y=3.

  auto trace = ReplayObjectTrace(
      /*object_id=*/0x00C1, kX, kY, kSize, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/68));
  const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

  // Width = 2*size_x + 14, height = 2*size_y + 8.
  ExpectTraceBounds(bg1, kX, kY, kX + 13, kY + 13);

  EXPECT_EQ(LastTileIdAt(bg1, kX + 0, kY + 0), 0);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 2, kY + 2), 8);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 11, kY + 0), 15);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 13, kY + 2), 23);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 0, kY + 11), 40);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 13, kY + 13), 63);

  // The center 2x2 is drawn after the repeated center carpet and must
  // overwrite those positions with tiles 64..67.
  EXPECT_EQ(LastTileIdAt(bg1, kX + 6, kY + 6), 64);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 7, kY + 6), 66);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 6, kY + 7), 65);
  EXPECT_EQ(LastTileIdAt(bg1, kX + 7, kY + 7), 67);
}

TEST(ObjectDrawerRegistryReplayTest, MovingWallsDrawNothingAfterWallMoved) {
  ScopedCustomObjectsFlag disable_custom(false);

  FakeDungeonState state;
  state.wall_moved = true;

  for (const int16_t object_id : {int16_t{0x00CD}, int16_t{0x00CE}}) {
    SCOPED_TRACE(::testing::Message()
                 << "object_id=0x" << std::hex << object_id);
    auto trace = ReplayObjectTrace(object_id, /*x=*/36, /*y=*/4, /*size=*/0,
                                   RoomObject::LayerType::BG1,
                                   MakeSequentialTiles(/*count=*/24), &state);
    EXPECT_TRUE(trace.empty());
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     MovingWallsUseIndependentDirectionAndCountSelectors) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kWestX = 36;
  constexpr int kEastX = 4;
  constexpr int kY = 4;
  for (size_t direction_index = 0;
       direction_index < moving_wall::kDirections.size(); ++direction_index) {
    for (size_t count_index = 0;
         count_index < moving_wall::kObjectCounts.size(); ++count_index) {
      const uint8_t size =
          static_cast<uint8_t>((direction_index << 2) | count_index);
      const int direction = moving_wall::kDirections[direction_index];
      const int count = moving_wall::kObjectCounts[count_index];
      const int height = direction * 2 + 6;
      const size_t expected_writes = count * height + 18 + direction * 6;

      for (const int16_t object_id : {int16_t{0x00CD}, int16_t{0x00CE}}) {
        SCOPED_TRACE(::testing::Message()
                     << "object_id=0x" << std::hex << object_id << " size=0x"
                     << static_cast<int>(size));
        const int object_x = object_id == 0x00CD ? kWestX : kEastX;
        auto trace = ReplayObjectTrace(object_id, object_x, kY, size,
                                       RoomObject::LayerType::BG1,
                                       MakeSequentialTiles(/*count=*/24));
        const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);

        ASSERT_EQ(bg1.size(), expected_writes);
        if (object_id == 0x00CD) {
          ExpectTraceBounds(bg1, object_x - count, kY, object_x + 2,
                            kY + height - 1);
        } else {
          ExpectTraceBounds(bg1, object_x, kY, object_x + count + 2,
                            kY + height - 1);
        }
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     MovingWallsUseUsdasmCornerVerticalAndFillTileLayout) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 36;
  constexpr int kY = 4;
  constexpr int kFillDataOffset = kRoomObjectTileAddress + 0x03D8;
  const std::vector<std::pair<int, uint16_t>> fill_words = {
      {kFillDataOffset + 0, 0x0411},
      {kFillDataOffset + 2, 0x0822},
      {kFillDataOffset + 4, 0x0C33},
  };

  auto west_trace = ReplayObjectTrace(
      /*object_id=*/0x00CD, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/24), nullptr, fill_words);
  const auto west = FilterTraceByLayer(west_trace, RoomObject::LayerType::BG1);

  // West fill grows eight columns left from the anchor. Its top/middle/bottom
  // tiles come from obj03D8, while the 3x3 corners and repeated 3x2 vertical
  // wall use object payload slots 0..23.
  EXPECT_EQ(LastTileIdAt(west, kX - 8, kY + 0), 0x011);
  EXPECT_EQ(LastTileIdAt(west, kX - 8, kY + 1), 0x022);
  EXPECT_EQ(LastTileIdAt(west, kX - 8, kY + 15), 0x033);
  EXPECT_EQ(LastTileIdAt(west, kX + 0, kY + 0), 0);
  EXPECT_EQ(LastTileIdAt(west, kX + 2, kY + 2), 8);
  EXPECT_EQ(LastTileIdAt(west, kX + 0, kY + 3), 9);
  EXPECT_EQ(LastTileIdAt(west, kX + 2, kY + 4), 14);
  EXPECT_EQ(LastTileIdAt(west, kX + 0, kY + 13), 15);
  EXPECT_EQ(LastTileIdAt(west, kX + 1, kY + 14), 19);
  EXPECT_EQ(LastTileIdAt(west, kX + 2, kY + 15), 23);

  auto east_trace = ReplayObjectTrace(
      /*object_id=*/0x00CE, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
      MakeSequentialTiles(/*count=*/24), nullptr, fill_words);
  const auto east = FilterTraceByLayer(east_trace, RoomObject::LayerType::BG1);

  // East keeps the wall at the anchor and grows the fill rightward. Like west,
  // it resets X to obj03D8 before drawing the fill; payload slots 0..23 remain
  // dedicated to the corners and vertical wall.
  EXPECT_EQ(LastTileIdAt(east, kX + 0, kY + 0), 0);
  EXPECT_EQ(LastTileIdAt(east, kX + 2, kY + 2), 8);
  EXPECT_EQ(LastTileIdAt(east, kX + 0, kY + 3), 9);
  EXPECT_EQ(LastTileIdAt(east, kX + 2, kY + 4), 14);
  EXPECT_EQ(LastTileIdAt(east, kX + 0, kY + 13), 15);
  EXPECT_EQ(LastTileIdAt(east, kX + 1, kY + 14), 19);
  EXPECT_EQ(LastTileIdAt(east, kX + 2, kY + 15), 23);
  EXPECT_EQ(LastTileIdAt(east, kX + 3, kY + 0), 0x011);
  EXPECT_EQ(LastTileIdAt(east, kX + 3, kY + 1), 0x022);
  EXPECT_EQ(LastTileIdAt(east, kX + 3, kY + 15), 0x033);
}

TEST(ObjectDrawerRegistryReplayTest,
     RightwardsBarUsesUsdasmEndCapsAndRepeatedMiddleColumn) {
  ScopedCustomObjectsFlag disable_custom(false);

  // $0194BD-$0194DC: one 1x3 opening, 2*(size+1) copies of the 1x3
  // middle, one 1x3 closing. $01B2F6 consumes three words per column.
  // The nine-word payload is sufficient; trailing words must never be drawn.
  for (const int payload_count : {9, 12}) {
    const auto tiles = MakeSequentialTiles(payload_count, 0x200, 5);
    for (const auto layer :
         {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
      for (uint8_t size : {uint8_t{0}, uint8_t{1}, uint8_t{15}}) {
        const int width = 2 * (size + 1) + 2;
        for (const auto [x, y] :
             {std::pair{3, 4}, std::pair{31, 31}, std::pair{64 - width, 61},
              std::pair{63, 63}}) {
          SCOPED_TRACE(::testing::Message()
                       << "payload=" << payload_count
                       << " layer=" << static_cast<int>(layer)
                       << " size=" << static_cast<int>(size) << " origin=(" << x
                       << "," << y << ")");
          const auto trace = ReplayObjectTrace(0x4C, x, y, size, layer, tiles);
          std::vector<SnapshotTileWrite> expected;
          for (int column = 0; column < width && x + column < 64; ++column) {
            const int tile_base = column == 0 ? 0 : column == width - 1 ? 6 : 3;
            for (int row = 0; row < 3; ++row) {
              AddGameWrite(expected, x + column, y + row,
                           static_cast<uint16_t>(0x200 + tile_base + row),
                           layer);
            }
          }
          ExpectTraceMatchesSnapshot(trace, expected);
          for (const auto& write : trace) {
            EXPECT_EQ(write.flags, 5 << 3);
          }
        }
      }
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest, DownwardsBarUsesUsdasmTopThenBodyRows) {
  ScopedCustomObjectsFlag disable_custom(false);

  // $0197B5-$0197DB draws a two-word top row, then 2*(size+2) body
  // rows. It does not repeat the top row or append a bottom cap.
  const auto tiles = MakeSequentialTiles(4, 0x200, 5);
  for (const auto layer :
       {RoomObject::LayerType::BG1, RoomObject::LayerType::BG2}) {
    for (uint8_t size : {uint8_t{0}, uint8_t{1}, uint8_t{15}}) {
      const int height = 2 * (size + 2) + 1;
      for (const auto [x, y] :
           {std::pair{3, 4}, std::pair{31, 31}, std::pair{62, 64 - height},
            std::pair{63, 63}}) {
        SCOPED_TRACE(::testing::Message()
                     << "layer=" << static_cast<int>(layer)
                     << " size=" << static_cast<int>(size) << " origin=(" << x
                     << "," << y << ")");
        const auto trace = ReplayObjectTrace(0x8F, x, y, size, layer, tiles);
        std::vector<SnapshotTileWrite> expected;
        for (int row = 0; row < height; ++row) {
          for (int column = 0; column < 2; ++column) {
            AddGameWrite(
                expected, x + column, y + row,
                static_cast<uint16_t>(0x200 + (row == 0 ? 0 : 2) + column),
                layer);
          }
        }
        ExpectTraceMatchesSnapshot(trace, expected);
        for (const auto& write : trace) {
          EXPECT_EQ(write.flags, 5 << 3);
        }
      }
    }
  }
}

// Versioned policy fixture: this uses the same bank-$01 descriptor and
// Glacia inward-contact profile as the compiled Oracle prototype.
void InstallDoorSurroundPolicy(
    std::vector<uint8_t>& data,
    const std::vector<std::pair<uint16_t, uint16_t>>& exceptions = {},
    uint8_t version = 1) {
  const std::array<uint8_t, 7> hook{0x22, 0x00, 0xC0, 0x2C, 0xEA, 0xEA, 0xEA};
  std::copy(hook.begin(), hook.end(), data.begin() + 0x890D);
  const uint8_t bank = version == 2 ? 0x5E : 0x2C;
  const std::array<uint8_t, 8> bridge{0x20, 0x16, 0x89, 0x6B,
                                      0x00, 0xF0, bank, version};
  std::copy(bridge.begin(), bridge.end(), data.begin() + 0xB558);
  const uint32_t kPolicy = SnesToPc((bank << 16) | 0xF000);
  const int rooms = version == 2 ? 0x110 : 296;
  data[kPolicy] = 'D';
  data[kPolicy + 1] = 'S';
  data[kPolicy + 2] = 'R';
  data[kPolicy + 3] = '0' + version;
  WriteWord(data, kPolicy + 4, rooms);
  data[kPolicy + 6 + 0x9E] = 1;
  WriteWord(data, kPolicy + 6 + rooms, exceptions.size());
  int entry = kPolicy + 8 + rooms;
  for (const auto& [room, face] : exceptions) {
    WriteWord(data, entry, room);
    WriteWord(data, entry + 2, face);
    entry += 4;
  }
  WriteWord(data, entry, 0xFFFF);
  WriteWord(data, entry + 2, 0xFFFF);
}

TEST(ObjectDrawerRegistryReplayTest,
     AutoSurroundsDrawBothNorthFacesBeforeDoorPanels) {
  ScopedCustomObjectsFlag disable_custom(false);
  std::vector<uint8_t> data(2 * 1024 * 1024, 0);
  InstallDoorSurroundPolicy(data);
  WriteWord(data, 0x4D9E + 0x1C, 0x1000);
  WriteWord(data, 0x4E06 + 0x1C, 0x1100);
  WriteDoorObjectDataWords(data, 0x1000, 0x0300, 12);
  WriteDoorObjectDataWords(data, 0x1100, 0x0320, 12);
  WriteDoorObjectDataWords(data, 0x1F52 - 0x1B52, 0x2100, 8);
  WriteDoorObjectDataWords(data, 0x1F62 - 0x1B52, 0x2120, 8);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  auto graphics = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, 0x9E, graphics.data());
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);
  const ObjectDrawer::DoorDef door{DoorType::SmallKeyDoor, DoorDirection::North,
                                   8};
  drawer.DrawDoor(door, 0, bg1, bg2);
  EXPECT_EQ(bg1.GetTileAt(45, 36), 0x2100);
  EXPECT_EQ(bg1.GetTileAt(45, 37), 0x2101);  // Column-major.
  EXPECT_EQ(bg1.GetTileAt(45, 39), 0x2103);
  EXPECT_EQ(bg1.GetTileAt(45, 26), 0x2120);  // Paired south face.
  EXPECT_EQ(bg1.GetTileAt(46, 36), 0x0300);  // Door drawn last.
  EXPECT_EQ(bg1.GetTileAt(46, 27), 0x0320);
  EXPECT_FALSE(TileHasCoverage(bg2, 45, 36));
}

TEST(ObjectDrawerRegistryReplayTest,
     AutoSurroundV2HonorsOneSidedShuttersAndExceptions) {
  std::vector<uint8_t> data(4 * 1024 * 1024, 0);
  InstallDoorSurroundPolicy(data, {{0x9E, 0x80}}, 2);
  const auto policy = DoorSurroundPolicy::Decode(data);
  ASSERT_TRUE(policy.has_value());
  EXPECT_FALSE(policy->Applies(0x9E, DoorType::TopSidedShutter,
                               DoorDirection::North, 8));
  EXPECT_TRUE(policy->Applies(0x9E, DoorType::TopSidedShutter,
                              DoorDirection::South, 2));
  EXPECT_TRUE(policy->Applies(0x9E, DoorType::BottomSidedShutter,
                              DoorDirection::West, 0));
  EXPECT_FALSE(
      policy->Applies(0x110, DoorType::NormalDoor, DoorDirection::West, 0));
  const auto table = SnesToPc(0x5EF000);
  WriteWord(data, table + 6 + 0x110 + 2, 0x110);
  EXPECT_FALSE(DoorSurroundPolicy::Decode(data).has_value());
  InstallDoorSurroundPolicy(data, {}, 2);
  WriteWord(data, table + 4, 296);
  EXPECT_FALSE(DoorSurroundPolicy::Decode(data).has_value());
  InstallDoorSurroundPolicy(data);
  const auto legacy = DoorSurroundPolicy::Decode(data);
  ASSERT_TRUE(legacy.has_value());
  EXPECT_FALSE(legacy->Applies(0x9E, DoorType::TopSidedShutter,
                               DoorDirection::South, 2));
}

TEST(ObjectDrawerRegistryReplayTest, AutoSurroundPolicyRejectsBankCrossing) {
  std::vector<uint8_t> data(2 * 1024 * 1024, 0);
  InstallDoorSurroundPolicy(data);
  ASSERT_TRUE(DoorSurroundPolicy::Decode(data).has_value());
  std::copy_n(data.begin() + SnesToPc(0x2CF000), 308,
              data.begin() + SnesToPc(0x2CFF00));
  data[0xB55C] = 0;
  data[0xB55D] = 0xFF;
  EXPECT_FALSE(DoorSurroundPolicy::Decode(data).has_value());
}

TEST(ObjectDrawerRegistryReplayTest,
     AutoSurroundExceptionSkipsOnlyTheAuthoredPhysicalFace) {
  ScopedCustomObjectsFlag disable_custom(false);
  std::vector<uint8_t> data(2 * 1024 * 1024, 0);
  InstallDoorSurroundPolicy(data, {{0x9E, 0x80}});
  WriteWord(data, 0x4D9E + 0x1C, 0x1000);
  WriteWord(data, 0x4E06 + 0x1C, 0x1100);
  WriteDoorObjectDataWords(data, 0x1000, 0x0300, 12);
  WriteDoorObjectDataWords(data, 0x1100, 0x0320, 12);
  WriteDoorObjectDataWords(data, 0x1F62 - 0x1B52, 0x2120, 8);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  auto graphics = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, 0x9E, graphics.data());
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);
  const ObjectDrawer::DoorDef door{DoorType::SmallKeyDoor, DoorDirection::North,
                                   8};
  drawer.DrawDoor(door, 0, bg1, bg2);
  EXPECT_FALSE(TileHasCoverage(bg1, 45, 36));
  EXPECT_EQ(bg1.GetTileAt(45, 26), 0x2120);
  EXPECT_EQ(bg1.GetTileAt(46, 36), 0x0300);
}

TEST(ObjectDrawerRegistryReplayTest,
     AutoSurroundWestPairUsesRowMajorSideOrnaments) {
  ScopedCustomObjectsFlag disable_custom(false);
  std::vector<uint8_t> data(2 * 1024 * 1024, 0);
  InstallDoorSurroundPolicy(data);
  WriteWord(data, 0x4E66, 0x1000);
  WriteWord(data, 0x4EC6, 0x1100);
  WriteDoorObjectDataWords(data, 0x1000, 0x0300, 12);
  WriteDoorObjectDataWords(data, 0x1100, 0x0320, 12);
  WriteDoorObjectDataWords(data, 0x1F32 - 0x1B52, 0x2140, 8);
  WriteDoorObjectDataWords(data, 0x1F42 - 0x1B52, 0x2160, 8);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  auto graphics = MakeOpaqueDoorGfx();
  ObjectDrawer drawer(&rom, 0x9E, graphics.data());
  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);
  const ObjectDrawer::DoorDef door{DoorType::NormalDoor, DoorDirection::West,
                                   6};
  drawer.DrawDoor(door, 0, bg1, bg2);
  EXPECT_EQ(bg1.GetTileAt(34, 14), 0x2140);
  EXPECT_EQ(bg1.GetTileAt(35, 14), 0x2141);  // Row-major.
  EXPECT_EQ(bg1.GetTileAt(37, 14), 0x2143);
  EXPECT_EQ(bg1.GetTileAt(26, 14), 0x2160);  // Paired east face.
  EXPECT_EQ(bg1.GetTileAt(27, 14), 0x2161);
  EXPECT_EQ(bg1.GetTileAt(34, 15), 0x0300);
  EXPECT_EQ(bg1.GetTileAt(27, 15), 0x0320);
}

TEST(ObjectDrawerRegistryReplayTest,
     Dfr1OverridesDoorGrandExitAndSpiralStairsWithFloorSampling) {
  ScopedCustomObjectsFlag disable_custom(false);
  std::vector<uint8_t> data(2 * 1024 * 1024, 0);
  InstallDoorSurroundPolicy(data);
  // North NormalDoor offset ($4D9E + 0) -> $1000, FancyDungeonExit ($2656) -> 80 words.
  WriteWord(data, 0x4D9E, 0x1000);
  WriteWord(data, 0x4E06, 0x1000);
  WriteDoorObjectDataWords(data, 0x1000, 0x0300, 12);
  WriteDoorObjectDataWords(data, 0x2656, 0x0310, 80);
  // Object 0x138 (SpiralStairsGoingUpUpper) uses kRoomObjectTileAddress (0x1B52).
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  auto graphics = MakeOpaqueDoorGfx();

  DoorFramePatternSet df;
  std::vector<uint16_t> door_pat(24, 0x2801);
  door_pat[0] = 0x2800;
  door_pat[20] = 0xFFFF;  // Samples room floor +2 rows inside room.
  door_pat[21] = 0xFFFF;
  door_pat[23] = 0x6800;
  df.door_patterns[0x1000] = door_pat;
  df.grand_exit_s.assign(60, 0x2900);
  df.grand_exit_s[0] = 0x2901;
  df.grand_exit_s[2] = 0xFFFF;
  df.grand_exit_s[20] = 0xFFFF;  // Row 2, col 0 -> samples DFR1 row 0 at y-2.
  df.stair_up_n.assign(24, 0x2A00);
  df.stair_up_n[0] = 0x2A01;
  df.stair_up_n[20] = 0xFFFF;
  df.stair_up_n[6] = 0xFFFE;
  df.stair_up_n[11] = 0xFFFE;

  WallKitRoomProfile profile;
  profile.profile_id = 1;
  profile.door_frames = df;

  ObjectDrawer drawer(&rom, 0x0CB, graphics.data());
  drawer.SetCompiledWallProfileOverride(profile);

  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512), layout_bg1(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);
  InitializeEmptyDoorBuffer(layout_bg1);

  // North position 0: PositionToRenderTileCoords -> (14, 4).
  // Floor sample for row 3 (y=7) reads y+2 = 9.
  layout_bg1.SetTileAt(15, 9, 0x0042);
  layout_bg1.SetTileAt(16, 9, 0x0081);
  // A later object explicitly painted word zero over the layout at (16, 9).
  bg1.mutable_coverage_data()[(9 * 8) * 512 + 16 * 8] = 1;
  const ObjectDrawer::DoorDef north_door{DoorType::NormalDoor,
                                         DoorDirection::North, 0};
  drawer.DrawDoor(north_door, 0, bg1, bg2, nullptr, &layout_bg1, nullptr);
  EXPECT_EQ(bg1.GetTileAt(13, 4), 0x2800);
  EXPECT_EQ(bg1.GetTileAt(15, 7), 0x0042);  // Sampled from layout_bg1(15, 9).
  EXPECT_EQ(bg1.GetTileAt(16, 7), 0);
  EXPECT_EQ(bg1.GetTileAt(18, 7), 0x6800);

  // The south 4x3 body starts one row below the raw door. Its 6x4 trim
  // starts on the raw row. Check the outside edges against untouched tiles.
  gfx::BackgroundBuffer south_bg(512, 512);
  InitializeEmptyDoorBuffer(south_bg);
  const ObjectDrawer::DoorDef south_door{DoorType::NormalDoor,
                                         DoorDirection::South, 6};
  drawer.DrawDoor(south_door, 0, south_bg, bg2);
  EXPECT_EQ(south_bg.GetTileAt(13, 57), 0);
  EXPECT_EQ(south_bg.GetTileAt(13, 58), 0x2800);
  EXPECT_EQ(south_bg.GetTileAt(18, 61), 0x6800);
  EXPECT_EQ(south_bg.GetTileAt(18, 62), 0);

  // FancyDungeonExit at South pos 6: raw_tile_coords = (14, 58) -> origin (11, 56).
  // DFR1 skips the vanilla 10x8 obj2656 pre-stamp so rows 0..1 (11..20, 54..55) keep
  // existing room wall tiles instead of leaking remapped vanilla tiles above the 10x6
  // frame; StampDfr1Pattern samples bg1 (else layout_bg1) at y-2 for 0xFFFF sentinels.
  bg1.SetTileAt(11, 54, 0x0240);
  bg1.SetTileAt(12, 55, 0x0241);
  layout_bg1.SetTileAt(13, 54, 0x0043);
  const ObjectDrawer::DoorDef grand_exit{DoorType::FancyDungeonExit,
                                         DoorDirection::South, 6};
  drawer.DrawDoor(grand_exit, 1, bg1, bg2, nullptr, &layout_bg1, nullptr);
  EXPECT_EQ(bg1.GetTileAt(11, 54),
            0x0240);  // Vanilla 0x0310 did not stomp row 0.
  EXPECT_EQ(bg1.GetTileAt(12, 55), 0x0241);  // Vanilla row 1 untouched.
  EXPECT_EQ(bg1.GetTileAt(11, 56), 0x2901);
  EXPECT_EQ(bg1.GetTileAt(13, 56), 0x0043);  // Sampled from layout_bg1(13, 54).
  EXPECT_EQ(bg1.GetTileAt(11, 58), 0x2901);

  // The apron occupies two additional rows; the old bottom remains anchored.
  auto apron_profile = profile;
  apron_profile.door_frames->grand_exit_s.insert(
      apron_profile.door_frames->grand_exit_s.begin(), 20, 0x2930);
  ObjectDrawer apron_drawer(&rom, 0x04A, graphics.data());
  apron_drawer.SetCompiledWallProfileOverride(apron_profile);
  apron_drawer.DrawDoor(grand_exit, 1, bg1, bg2, nullptr, &layout_bg1, nullptr);
  EXPECT_EQ(bg1.GetTileAt(11, 54), 0x2930);
  EXPECT_EQ(bg1.GetTileAt(12, 55), 0x2930);
  EXPECT_EQ(bg1.GetTileAt(11, 56), 0x2901);
  EXPECT_EQ(bg1.GetTileAt(11, 61), 0x2900);
  ObjectDrawer::DoorDef lower_exit{DoorType::FancyDungeonExitLower,
                                   DoorDirection::South, 6};
  apron_drawer.DrawDoor(lower_exit, 1, bg1, bg2, nullptr, &layout_bg1, nullptr);
  EXPECT_EQ(bg2.GetTileAt(11, 54), 0x0310);
  EXPECT_EQ(bg1.GetTileAt(11, 61), bg2.GetTileAt(11, 61) | 0x2000u);

  // Vanilla fallback when no grand_exit_s override is active still draws 10x8 obj2656.
  ObjectDrawer vanilla_drawer(&rom, 0x04A, graphics.data());
  gfx::BackgroundBuffer vbg1(512, 512), vbg2(512, 512);
  InitializeEmptyDoorBuffer(vbg1);
  InitializeEmptyDoorBuffer(vbg2);
  vanilla_drawer.DrawDoor(grand_exit, 1, vbg1, vbg2, nullptr, &layout_bg1,
                          nullptr);
  EXPECT_EQ(vbg1.GetTileAt(11, 54), 0x0310);
  EXPECT_EQ(vbg1.GetTileAt(13, 56), 0x0310 + 2 * 10 + 2);

  // Spiral stair object 0x138 at (20, 12) -> origin (19, 12), floor sample at y+2 = 17.
  layout_bg1.SetTileAt(21, 17, 0x0044);
  bg1.SetTileAt(19, 13, 0x5465);
  layout_bg1.SetTileAt(24, 13, 0x1465);
  RoomObject stair(0x138, 20, 12, 0, 0);
  gfx::PaletteGroup pal_group;
  ASSERT_TRUE(
      drawer
          .DrawObject(stair, bg1, bg2, pal_group, nullptr, &layout_bg1, nullptr)
          .ok());
  EXPECT_EQ(bg1.GetTileAt(19, 12), 0x2A01);
  EXPECT_EQ(bg1.GetTileAt(21, 15), 0x0044);
  EXPECT_EQ(bg1.GetTileAt(19, 13), 0x5465);
  EXPECT_EQ(bg1.GetTileAt(24, 13), 0);
  EXPECT_EQ(layout_bg1.GetTileAt(24, 13), 0x1465);
}

// EstateDoor_Stamp keeps the room's own word for $FFFE and copies the roomward
// sample for $FFFF. A $FFFE cell must not draw tile $1FE (black corner) and a
// void $FFFF sample must not draw word 0 (tile 0 on palette 0 is black, the
// game shows the backdrop there).
TEST(ObjectDrawerRegistryReplayTest, Dfr1KeepsRoomWordAndSkipsVoidSamples) {
  ScopedCustomObjectsFlag disable_custom(false);
  std::vector<uint8_t> data(2 * 1024 * 1024, 0);
  InstallDoorSurroundPolicy(data);
  WriteWord(data, 0x4D9E, 0x1000);
  WriteDoorObjectDataWords(data, 0x1000, 0x0300, 12);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  auto graphics = MakeOpaqueDoorGfx();

  DoorFramePatternSet df;
  std::vector<uint16_t> door_pat(24, 0x2801);
  // North position 0 stamps a 6x4 pattern at (13, 4); row 3 samples y + 2 = 9.
  door_pat[0] = 0xFFFE;   // (13, 4): room word lives in the object buffer.
  door_pat[5] = 0xFFFE;   // (18, 4): room word lives in the layout buffer.
  door_pat[18] = 0xFFFF;  // (13, 7): sample (13, 9) is void.
  door_pat[19] = 0xFFFF;  // (14, 7): sample (14, 9) is layout floor.
  door_pat[20] = 0xFFFF;  // (15, 7): sample (15, 9) is an explicit object zero.
  door_pat[21] = 0xFFFF;  // (16, 7): sample (16, 9) is an object word.
  df.door_patterns[0x1000] = door_pat;

  WallKitRoomProfile profile;
  profile.profile_id = 1;
  profile.door_frames = df;
  ObjectDrawer drawer(&rom, 0x0CB, graphics.data());
  drawer.SetCompiledWallProfileOverride(profile);

  gfx::BackgroundBuffer bg1(512, 512), bg2(512, 512), layout_bg1(512, 512);
  InitializeEmptyDoorBuffer(bg1);
  InitializeEmptyDoorBuffer(bg2);
  InitializeEmptyDoorBuffer(layout_bg1);

  bg1.SetTileAt(13, 4, 0x0555);
  layout_bg1.SetTileAt(18, 4, 0x0666);
  // Sentinels: a skipped cell must keep these, a written word 0 would not.
  bg1.SetTileAt(13, 7, 0x0999);
  bg1.SetTileAt(15, 7, 0x0999);
  layout_bg1.SetTileAt(14, 9, 0x0042);
  bg1.mutable_coverage_data()[(9 * 8) * 512 + 15 * 8] = 1;
  bg1.SetTileAt(16, 9, 0x0123);

  const ObjectDrawer::DoorDef north_door{DoorType::NormalDoor,
                                         DoorDirection::North, 0};
  drawer.DrawDoor(north_door, 0, bg1, bg2, nullptr, &layout_bg1, nullptr);

  // $FFFE: the room's own word stays and no tile is drawn over it.
  EXPECT_EQ(bg1.GetTileAt(13, 4), 0x0555);
  EXPECT_EQ(bg1.bitmap().data()[(4 * 8) * 512 + 13 * 8], 255);
  EXPECT_EQ(bg1.GetTileAt(18, 4), 0);
  EXPECT_EQ(bg1.bitmap().data()[(4 * 8) * 512 + 18 * 8], 255);
  // Void sample: the cell is left alone, so it draws nothing and gets no word 0.
  EXPECT_EQ(bg1.GetTileAt(13, 7), 0x0999);
  EXPECT_EQ(bg1.bitmap().data()[(7 * 8) * 512 + 13 * 8], 255);
  // Real samples are still copied, an object's explicit word 0 included.
  EXPECT_EQ(bg1.GetTileAt(14, 7), 0x0042);
  EXPECT_EQ(bg1.GetTileAt(15, 7), 0);
  EXPECT_EQ(bg1.GetTileAt(16, 7), 0x0123);
  // Other pattern words and the unchanged body still draw.
  EXPECT_EQ(bg1.GetTileAt(14, 4), 0x2801);
  EXPECT_EQ(bg1.GetTileAt(17, 7), 0x2801);
  // The raw marker never reaches the tilemap.
  for (int y = 4; y < 8; ++y) {
    for (int x = 13; x < 19; ++x) {
      EXPECT_NE(bg1.GetTileAt(x, y), 0xFFFE) << x << "," << y;
      EXPECT_NE(bg1.GetTileAt(x, y), 0xFFFF) << x << "," << y;
    }
  }

  // Restoring a kept cell is a no-op: original and stamp words are the room's.
  const auto& cells = drawer.dfr1_stamped_cells();
  const auto kept_in_object = std::find_if(
      cells.begin(), cells.end(), [](const ObjectDrawer::Dfr1StampedCell& c) {
        return c.x == 13 && c.y == 4;
      });
  ASSERT_NE(kept_in_object, cells.end());
  EXPECT_EQ(kept_in_object->original_word, 0x0555);
  EXPECT_EQ(kept_in_object->stamp_word, 0x0555);
  const auto kept_in_layout = std::find_if(
      cells.begin(), cells.end(), [](const ObjectDrawer::Dfr1StampedCell& c) {
        return c.x == 18 && c.y == 4;
      });
  ASSERT_NE(kept_in_layout, cells.end());
  EXPECT_EQ(kept_in_layout->original_word, 0x0666);
  EXPECT_EQ(kept_in_layout->stamp_word, 0x0666);
}

TEST(ObjectDrawerRegistryReplayTest,
     ExpandedObjectBg2UnderlayPreservesPixelsBeneathTransparentBg1) {
  std::vector<uint8_t> rom_bytes(0x400000, 0);
  auto write_long24 = [&](uint32_t pc_addr, uint32_t snes_val) {
    rom_bytes[pc_addr + 0] = static_cast<uint8_t>(snes_val & 0xFF);
    rom_bytes[pc_addr + 1] = static_cast<uint8_t>((snes_val >> 8) & 0xFF);
    rom_bytes[pc_addr + 2] = static_cast<uint8_t>((snes_val >> 16) & 0xFF);
  };
  auto write_1x1_bytecode = [&](uint32_t snes_addr, uint16_t tile_word) {
    const uint32_t pc = SnesToPc(snes_addr);
    rom_bytes[pc + 0] = 0x01;
    rom_bytes[pc + 1] = 0x80;
    rom_bytes[pc + 2] = static_cast<uint8_t>(tile_word & 0xFF);
    rom_bytes[pc + 3] = static_cast<uint8_t>(tile_word >> 8);
    rom_bytes[pc + 4] = 0x00;
    rom_bytes[pc + 5] = 0x00;
  };

  constexpr uint32_t kEntriesSnes = 0x739010;
  const uint32_t ooso_pc = SnesToPc(kDefaultExpandedObjectsHeaderSnes);
  rom_bytes[ooso_pc + 0] = 'O';
  rom_bytes[ooso_pc + 1] = 'O';
  rom_bytes[ooso_pc + 2] = 'S';
  rom_bytes[ooso_pc + 3] = 'O';
  WriteWord(rom_bytes, ooso_pc + 4, 1);        // version
  WriteWord(rom_bytes, ooso_pc + 6, 4);        // entry_count (0..3)
  WriteWord(rom_bytes, ooso_pc + 8, 16);       // entry_stride
  WriteWord(rom_bytes, ooso_pc + 10, 0x0001);  // flags
  write_long24(ooso_pc + 12, kEntriesSnes);

  auto write_entry = [&](uint16_t id, uint8_t entry_flags,
                         uint32_t payload_snes) {
    const uint32_t pc = SnesToPc(kEntriesSnes) + id * 16;
    rom_bytes[pc + 0] =
        static_cast<uint8_t>(ExpandedObjectDrawKind::kBytecodeTilemap);
    rom_bytes[pc + 1] = entry_flags;
    rom_bytes[pc + 2] = 1;
    rom_bytes[pc + 3] = 1;
    rom_bytes[pc + 6] = 1;
    write_long24(pc + 8, payload_snes);
    WriteWord(rom_bytes, pc + 14, 0xFFFF);
  };

  // Entry 1: foreground 1x1 with kExpandedEntryFlagBg2Underlay (tile 0x001, pal 2, prio 1).
  // Entry 2: identical foreground 1x1 without kExpandedEntryFlagBg2Underlay.
  // Entry 3: solid underlay 1x1 (tile 0x002, pal 3, prio 1).
  write_entry(0x001, kExpandedEntryFlagBg2Underlay, 0x739200);
  write_entry(0x002, 0x00, 0x739210);
  write_entry(0x003, 0x00, 0x739220);
  write_1x1_bytecode(0x739200, 0x2801);
  write_1x1_bytecode(0x739210, 0x2801);
  write_1x1_bytecode(0x739220, 0x2C02);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_bytes).ok());

  ExpandedEntityCatalog catalog;
  ASSERT_TRUE(catalog.LoadFromRom(rom).ok());

  std::array<uint8_t, 0x10000> gfx{};
  for (int py = 0; py < 8; ++py) {
    for (int px = 0; px < 8; ++px) {
      // Tile 0x001: left half transparent (0), right half opaque (3 -> pal 2 idx 35).
      gfx[py * 128 + 8 + px] = (px < 4) ? 0 : 3;
      // Tile 0x002: solid underlay (5 -> pal 3 idx 53).
      gfx[py * 128 + 16 + px] = 5;
    }
  }

  Room room(/*room_id=*/0x059, &rom);
  for (auto* buffer : {&room.bg1_buffer(), &room.bg2_buffer(),
                       &room.object_bg1_buffer(), &room.object_bg2_buffer()}) {
    InitializeEmptyDoorBuffer(*buffer);
    buffer->ClearTileBuffer();
    buffer->ClearBG1RevealMask();
  }

  ObjectDrawer drawer(&rom, /*room_id=*/0x059, gfx.data());
  drawer.SetExpandedEntityCatalog(&catalog);
  const gfx::PaletteGroup palette;

  // Seed existing priority-1 BG1 tiles:
  // - (10, 12) in object_bg1_buffer_ (earlier BG1 object)
  // - (12, 12) and (14, 12) only in bg1_buffer_ (layout_bg1)
  ASSERT_TRUE(drawer
                  .DrawObject(RoomObject::MakeExpanded(0x003, 10, 12, 0, 0, 0),
                              room.object_bg1_buffer(),
                              room.object_bg2_buffer(), palette)
                  .ok());
  ASSERT_TRUE(drawer
                  .DrawObject(RoomObject::MakeExpanded(0x003, 12, 12, 0, 0, 0),
                              room.bg1_buffer(), room.bg2_buffer(), palette)
                  .ok());
  ASSERT_TRUE(drawer
                  .DrawObject(RoomObject::MakeExpanded(0x003, 14, 12, 0, 0, 0),
                              room.bg1_buffer(), room.bg2_buffer(), palette)
                  .ok());

  std::vector<ObjectDrawer::TileTrace> trace;
  drawer.SetTraceCollector(&trace, /*trace_only=*/false);

  // Draw foreground expanded object with BG2 underlay at (10, 12) and (12, 12),
  // and without BG2 underlay at (14, 12), passing layout_bg1 as Room does.
  ASSERT_TRUE(drawer
                  .DrawObject(RoomObject::MakeExpanded(0x001, 10, 12, 0, 0, 0),
                              room.object_bg1_buffer(),
                              room.object_bg2_buffer(), palette, nullptr,
                              &room.bg1_buffer(), &room.bg2_buffer())
                  .ok());
  ASSERT_TRUE(drawer
                  .DrawObject(RoomObject::MakeExpanded(0x001, 12, 12, 0, 0, 0),
                              room.object_bg1_buffer(),
                              room.object_bg2_buffer(), palette, nullptr,
                              &room.bg1_buffer(), &room.bg2_buffer())
                  .ok());
  ASSERT_TRUE(drawer
                  .DrawObject(RoomObject::MakeExpanded(0x002, 14, 12, 0, 0, 0),
                              room.object_bg1_buffer(),
                              room.object_bg2_buffer(), palette, nullptr,
                              &room.bg1_buffer(), &room.bg2_buffer())
                  .ok());

  drawer.SetTraceCollector(nullptr, /*trace_only=*/false);

  // Trace records underlay writes to BG2 before BG1 foreground writes.
  ASSERT_EQ(trace.size(), 5u);
  EXPECT_EQ(trace[0].x_tile, 10);
  EXPECT_EQ(trace[0].y_tile, 12);
  EXPECT_EQ(trace[0].tile_id, 0x002);
  EXPECT_EQ(trace[0].layer, static_cast<uint8_t>(RoomObject::LayerType::BG2));
  EXPECT_EQ(trace[1].x_tile, 10);
  EXPECT_EQ(trace[1].layer, static_cast<uint8_t>(RoomObject::LayerType::BG1));
  EXPECT_EQ(trace[2].x_tile, 12);
  EXPECT_EQ(trace[2].y_tile, 12);
  EXPECT_EQ(trace[2].tile_id, 0x002);
  EXPECT_EQ(trace[2].layer, static_cast<uint8_t>(RoomObject::LayerType::BG2));
  EXPECT_EQ(trace[3].x_tile, 12);
  EXPECT_EQ(trace[3].layer, static_cast<uint8_t>(RoomObject::LayerType::BG1));
  EXPECT_EQ(trace[4].x_tile, 14);
  EXPECT_EQ(trace[4].layer, static_cast<uint8_t>(RoomObject::LayerType::BG1));

  // Underlay entries copied prev_word to BG2 with priority bit (0x2000) cleared.
  EXPECT_EQ(room.object_bg1_buffer().GetTileAt(10, 12), 0x2801);
  EXPECT_EQ(room.object_bg2_buffer().GetTileAt(10, 12), 0x0C02);
  EXPECT_EQ(room.object_bg1_buffer().GetTileAt(12, 12), 0x2801);
  EXPECT_EQ(room.object_bg2_buffer().GetTileAt(12, 12), 0x0C02);
  EXPECT_EQ(room.object_bg1_buffer().GetTileAt(14, 12), 0x2801);
  EXPECT_EQ(room.object_bg2_buffer().GetTileAt(14, 12), 0);

  const int width = room.object_bg1_buffer().bitmap().width();
  const int underlay_obj_trans_idx = (12 * 8) * width + (10 * 8 + 0);
  const int underlay_obj_opaque_idx = (12 * 8) * width + (10 * 8 + 4);
  const int underlay_layout_trans_idx = (12 * 8) * width + (12 * 8 + 0);
  const int underlay_layout_opaque_idx = (12 * 8) * width + (12 * 8 + 4);
  const int plain_trans_idx = (12 * 8) * width + (14 * 8 + 0);
  const int plain_opaque_idx = (12 * 8) * width + (14 * 8 + 4);

  EXPECT_EQ(room.object_bg1_buffer().bitmap().data()[underlay_obj_trans_idx],
            255);
  EXPECT_EQ(room.object_bg1_buffer().bitmap().data()[underlay_obj_opaque_idx],
            35);
  EXPECT_EQ(room.object_bg2_buffer().bitmap().data()[underlay_obj_trans_idx],
            53);
  EXPECT_EQ(room.object_bg2_buffer().priority_data()[underlay_obj_trans_idx],
            0);
  EXPECT_EQ(room.object_bg1_buffer().bitmap().data()[underlay_layout_trans_idx],
            255);
  EXPECT_EQ(room.object_bg2_buffer().bitmap().data()[underlay_layout_trans_idx],
            53);
  EXPECT_EQ(room.object_bg2_buffer().priority_data()[underlay_layout_trans_idx],
            0);
  EXPECT_EQ(room.object_bg2_buffer().bitmap().data()[plain_trans_idx], 255);

  for (const int layer2_mode : {0x06, 0x00}) {
    SCOPED_TRACE(::testing::Message() << "layer2_mode=" << layer2_mode);
    room.SetLayer2Mode(layer2_mode);
    RoomLayerManager layer_mgr;
    gfx::Bitmap composite;
    layer_mgr.CompositeToOutput(room, composite);
    ASSERT_TRUE(composite.is_active());
    EXPECT_EQ(composite.data()[underlay_obj_trans_idx], 53);
    EXPECT_EQ(composite.data()[underlay_obj_opaque_idx], 35);
    EXPECT_EQ(composite.data()[underlay_layout_trans_idx], 53);
    EXPECT_EQ(composite.data()[underlay_layout_opaque_idx], 35);
    EXPECT_EQ(composite.data()[plain_trans_idx], 0);
    EXPECT_EQ(composite.data()[plain_opaque_idx], 35);
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     UnusedSubtype3Fixed3x2SlotsUseRowMajorOrderAndIgnoreSize) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 5;
  constexpr int kY = 6;
  const auto expected = MakeRowMajorSnapshot(kX, kY, 3, 2, 0);

  for (int16_t object_id :
       {int16_t{0x0FB4}, int16_t{0x0FB5}, int16_t{0x0FB8}, int16_t{0x0FB9}}) {
    for (uint8_t size : {uint8_t{0x00}, uint8_t{0x04}}) {
      SCOPED_TRACE(::testing::Message()
                   << "id=0x" << std::hex << object_id << " size=0x"
                   << static_cast<int>(size));
      auto trace =
          ReplayObjectTrace(object_id, kX, kY, size, RoomObject::LayerType::BG1,
                            MakeSequentialTiles(/*count=*/6));
      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      ExpectTraceMatchesSnapshot(bg1, expected);
      EXPECT_TRUE(bg2.empty());
    }
  }
}

TEST(ObjectDrawerRegistryReplayTest,
     UnusedSubtype3Fixed6x3SlotsUseColumnMajorOrderAndIgnoreSize) {
  ScopedCustomObjectsFlag disable_custom(false);

  constexpr int kX = 7;
  constexpr int kY = 8;
  const auto expected = MakeColumnMajorSnapshot(kX, kY, 6, 3, 0);

  for (int16_t object_id : {int16_t{0x0FB6}, int16_t{0x0FB7}}) {
    for (uint8_t size : {uint8_t{0x00}, uint8_t{0x04}}) {
      SCOPED_TRACE(::testing::Message()
                   << "id=0x" << std::hex << object_id << " size=0x"
                   << static_cast<int>(size));
      auto trace =
          ReplayObjectTrace(object_id, kX, kY, size, RoomObject::LayerType::BG1,
                            MakeSequentialTiles(/*count=*/18));
      const auto bg1 = FilterTraceByLayer(trace, RoomObject::LayerType::BG1);
      const auto bg2 = FilterTraceByLayer(trace, RoomObject::LayerType::BG2);
      ExpectTraceMatchesSnapshot(bg1, expected);
      EXPECT_TRUE(bg2.empty());
    }
  }

  // Control: glove pot (0xFAB) still draws a single 2x2 column-major stamp.
  auto pot_trace =
      ReplayObjectTrace(0x0FAB, kX, kY, /*size=*/0, RoomObject::LayerType::BG1,
                        MakeSequentialTiles(/*count=*/4));
  ExpectTraceMatchesSnapshot(
      FilterTraceByLayer(pot_trace, RoomObject::LayerType::BG1),
      MakeColumnMajorSnapshot(kX, kY, 2, 2, 0));
}

}  // namespace
}  // namespace yaze::zelda3
