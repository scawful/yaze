#include "unit/rom/expanded_overworld_layout_descriptor_test_support.h"
#include "zelda3/overworld/quest_placements.h"

namespace yaze {
namespace {

using namespace expanded_overworld_layout_test_support;

TEST(QuestPlacementsTest, LinkedTriggersPreviewExactlyWhatSaveWrites) {
  const std::string data = R"(!Area = $AB
!PoolX = $06D0
!PoolY = $0AB0
!West = $059A
!East = $059C
!SouthWest = $061A
!SouthEast = $061C
!FrogX = $07A4
!FrogY = $0B00
; @quest Area Frog Choir
; @point Pool 32 32
; @point Frog 16 16 46 6
; @offset West 0 0
; @offset East 1 0
; @offset SouthWest 0 1
; @offset SouthEast 1 1
)";
  zelda3::QuestPlacements doc, reopened;
  ASSERT_TRUE(doc.Parse(data));
  auto& g = doc.groups.front();
  ASSERT_EQ(g.offsets.size(), 4);
  g.points[1].adjustment[0] = 16;
  g.points[1].adjustment[1] = -8;
  ASSERT_TRUE(reopened.Parse(doc.Moved()));
  for (size_t i = 0; i < g.offsets.size(); ++i) {
    EXPECT_EQ(g.MovedOffset(g.offsets[i]), g.offsets[i].value);
    EXPECT_EQ(reopened.groups[0].offsets[i].value, g.offsets[i].value);
  }
  g.Reset();
  EXPECT_EQ(doc.Moved(), data);
  g.dx = 2;
  g.dy = -1;
  const std::array<int, 4> expected = {0x51E, 0x520, 0x59E, 0x5A0};
  const auto moved = doc.Moved();
  EXPECT_EQ(moved.size(), data.size());
  ASSERT_TRUE(reopened.Parse(moved));
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(g.MovedOffset(g.offsets[i]), expected[i]);
    EXPECT_EQ(reopened.groups[0].offsets[i].key, g.offsets[i].key);
    EXPECT_EQ(reopened.groups[0].offsets[i].value, expected[i]);
  }
  g.dx = 20;
  EXPECT_FALSE(doc.Fits(g));
  EXPECT_TRUE(doc.Moved().empty());
}

TEST(QuestPlacementsTest, RejectsTriggerOutsideMapEvenWhenAnchorStillFits) {
  zelda3::QuestPlacements doc;
  const std::string source = R"(!Area = $80
!PoolX = $0000
!PoolY = $0000
!Trigger = $003E
; @quest Area Spring
; @point Pool 16 16
; @offset Trigger 31 0
)";
  ASSERT_TRUE(doc.Parse(source));
  doc.groups[0].dx = 1;
  EXPECT_FALSE(doc.Fits(doc.groups[0]));
  EXPECT_TRUE(doc.Moved().empty());
  // A four-digit write must never overwrite the next bytes in the include.
  auto truncated = source;
  truncated.replace(source.find("$003E"), 5, "$3E");
  EXPECT_FALSE(doc.Parse(truncated));
}

TEST(QuestPlacementsTest, GroupMoveReopensWithPixelsAndMap16InSync) {
  const std::string data = R"(!Area = $AB
!PoolX = $06D0
!PoolY = $0AB0
!PoolOffset = $059A
!ActorX = $07A4
!ActorY = $0B0E
; @quest Area Spring
; @point Pool 32 32
; @point Actor 16 16 46 6
; @offset PoolOffset 0 0
)";
  zelda3::QuestPlacements doc, reopened;
  ASSERT_TRUE(doc.Parse(data));
  doc.groups[0].dx = doc.groups[0].dy = -1;
  const auto moved = doc.Moved();
  EXPECT_NE(moved.find("$0518"), std::string::npos);
  ASSERT_TRUE(reopened.Parse(moved));
  EXPECT_EQ(reopened.groups[0].points[1].x, 0x794);
  EXPECT_EQ(reopened.groups[0].points[1].y, 0xafe);
  reopened.groups[0].dx = reopened.groups[0].dy = 1;
  EXPECT_EQ(reopened.Moved(), data);
  reopened.groups[0].Reset();
  reopened.groups[0].points[1].adjustment[0] = 3;
  const auto nudged = reopened.Moved();
  ASSERT_TRUE(reopened.Parse(nudged));
  EXPECT_EQ(reopened.groups[0].points[1].x, 0x797);
  EXPECT_EQ(reopened.groups[0].points[0].x, 0x6c0);
  EXPECT_NE(nudged.find("$0518"), std::string::npos);
  doc.groups[0].dx = 10;
  EXPECT_TRUE(doc.Moved().empty());
  EXPECT_FALSE(doc.Parse(data + "!Orphan = $1234\n"));
  EXPECT_FALSE(doc.Parse(data + "!Area = $82\n"));
}

TEST(LyraLayoutDescriptorTest, SeparateNightSelectorsKeepOriginalMirror) {
  NativeDirectoryFixture fixture(192);
  fixture.UpgradeToRevision4();
  rom::NativePageTile16Initialization init{0x2C0000, 1,
                                           std::vector<uint8_t>(12, 0)};
  std::fill_n(fixture.bytes.begin() + init.storage_pc, 12, 0);
  const auto base =
      rom::PlanNativePageTile16Initialization(fixture.bytes, init, true);
  ASSERT_TRUE(base.ok()) << base.status();
  const std::vector<rom::NativeOverworldPropertyEdit> edits = {
      {39, 0x86, {0x35}}, {38, 0x86, {2}}, {500, 0xae, {0x36}}};
  auto saved =
      rom::SealNativeOverworldTerrain(*base, *base, edits, {}, nullptr, nullptr,
                                      nullptr, nullptr, nullptr, true);
  ASSERT_TRUE(saved.ok()) << saved.status();
  EXPECT_EQ((*saved)[fixture.Entry(39).pc_address + 0x86], 0x35);
  EXPECT_EQ((*saved)[fixture.Entry(38).pc_address + 0x86], 2);
  EXPECT_EQ((*saved)[0x7a41 + 0xae], 0x36);
  for (int id : {24, 25, 36, 37}) {
    auto at = fixture.Entry(id).pc_address + 0x86;
    EXPECT_EQ((*saved)[at], (*base)[at]);
  }
  for (int at : {0x166e7, 0x16707, 0x7a41 + 46, 0x7a41 + 110})
    EXPECT_EQ((*saved)[at], (*base)[at]);
  EXPECT_FALSE(
      rom::SealNativeOverworldTerrain(fixture.bytes, fixture.bytes, edits)
          .ok());
}

TEST(LyraLayoutDescriptorTest, PageTile16CodecRejectsAmbiguityAndOverflow) {
  using Row = rom::NativePageTile16Definition;
  const std::vector<Row> rows = {{0x8D, 0x234, {1, 2, 3, 4}},
                                 {0x8E, 0x234, {0xC001, 6, 7, 8}}};
  for (const size_t capacity : {size_t{2}, size_t{17}, size_t{2730}}) {
    const auto bytes = rom::EncodeNativePageTile16(rows, 192, capacity);
    ASSERT_TRUE(bytes.ok()) << bytes.status();
    EXPECT_EQ(bytes->size(), capacity * 12);
    EXPECT_EQ(rom::DecodeNativePageTile16(*bytes, 192).value(), rows);
  }
  EXPECT_FALSE(rom::EncodeNativePageTile16(rows, 192, 1).ok());
  auto duplicate = rows;
  duplicate[1].map_id = duplicate[0].map_id;
  EXPECT_FALSE(rom::EncodeNativePageTile16(duplicate, 192, 2).ok());
  duplicate = rows;
  duplicate[1].tile_id = 4096;
  EXPECT_FALSE(rom::EncodeNativePageTile16(duplicate, 192, 2).ok());
  duplicate = rows;
  duplicate[1].map_id = 0xC0;
  EXPECT_FALSE(rom::EncodeNativePageTile16(duplicate, 192, 2).ok());
  auto bytes = rom::EncodeNativePageTile16(rows, 192, 3).value();
  bytes.back() = 0;
  EXPECT_FALSE(rom::DecodeNativePageTile16(bytes, 192).ok());
}

TEST(LyraLayoutDescriptorTest,
     PageTile16InitializationPreservesExistingRecords) {
  for (const uint16_t capacity : {160, 192}) {
    for (const uint16_t rows : {1, 512, 2730}) {
      for (const uint8_t fill : {0, 0xFF}) {
        SCOPED_TRACE(
            absl::StrFormat("maps%d rows%d fill%d", capacity, rows, fill));
        NativeDirectoryFixture fixture(capacity);
        fixture.UpgradeToRevision4();
        if (rows != 1)
          fixture.AddAuthoringMetadata();
        rom::NativePageTile16Initialization initialization{
            0x2C0000, rows, std::vector<uint8_t>(rows * 12, fill)};
        std::copy(initialization.expected_storage.begin(),
                  initialization.expected_storage.end(),
                  fixture.bytes.begin() + initialization.storage_pc);
        const auto before = fixture.bytes;
        const auto staged = rom::PlanNativePageTile16Initialization(
            before, initialization, true);
        ASSERT_TRUE(staged.ok()) << staged.status();
        const auto layout =
            rom::InspectLyraLayout(staged->data(), staged->size());
        ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid)
            << layout.error;
        EXPECT_EQ(layout.revision, 5);
        EXPECT_EQ(layout.capacity, capacity);
        EXPECT_EQ(layout.entries.size(), fixture.rows.entries.size() + 1);
        const auto& added = layout.entries.back();
        EXPECT_EQ(added.id, 413);
        EXPECT_EQ(added.kind, 10);
        EXPECT_EQ(added.count, rows);
        EXPECT_EQ(added.stride, 12);
        EXPECT_EQ(added.pc_address, initialization.storage_pc);
        EXPECT_TRUE(rom::DecodeNativePageTile16(
                        {staged->data() + added.pc_address, size_t{rows} * 12},
                        capacity)
                        ->empty());
        for (size_t i = 0; i < fixture.rows.entries.size(); ++i) {
          const auto& entry = fixture.rows.entries[i];
          EXPECT_TRUE(std::equal(
              before.begin() + entry.pc_address,
              before.begin() + entry.pc_address + entry.count * entry.stride,
              staged->begin() + entry.pc_address))
              << entry.id;
          EXPECT_TRUE(std::equal(before.begin() + 0x147020 + i * 16,
                                 before.begin() + 0x147020 + (i + 1) * 16,
                                 staged->begin() + 0x147020 + i * 16));
        }
        for (size_t pc = 0; pc < before.size(); ++pc)
          if (before[pc] != (*staged)[pc])
            ASSERT_TRUE(
                (pc >= 0x147000 && pc < 0x147400) ||
                (pc >= added.pc_address && pc < added.pc_address + rows * 12))
                << std::hex << pc;
        Rom document;
        ASSERT_TRUE(document.LoadFromData(before).ok());
        document.EnableExperimentalPageTile16();
        rom::WriteFence ownership;
        ASSERT_TRUE(ownership.Allow(0x147000, 0x147400, "directory").ok());
        ASSERT_TRUE(ownership
                        .Allow(added.pc_address, added.pc_address + rows * 12,
                               "storage")
                        .ok());
        rom::ScopedWriteFence scoped(&document, &ownership);
        ASSERT_TRUE(
            document.InitializeNativePageTile16(before, initialization).ok());
        EXPECT_EQ(document.vector(), *staged);
        EXPECT_TRUE(document.dirty());
        EXPECT_FALSE(ownership.written_ranges().empty());
        EXPECT_FALSE(rom::PlanNativePageTile16Initialization(
                         document.vector(), initialization, true)
                         .ok());
        EXPECT_EQ(fixture.bytes, before);
      }
    }
  }
}

TEST(LyraLayoutDescriptorTest, PageTile16InitializationRefusesWithoutMutation) {
  NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  const auto before = fixture.bytes;
  const rom::NativePageTile16Initialization initialization{
      0x2C0000, 16, std::vector<uint8_t>(16 * 12, 0)};
  Rom document;
  ASSERT_TRUE(document.LoadFromData(before).ok());
  rom::WriteFence ownership;
  ASSERT_TRUE(ownership.Allow(0x147000, 0x147400, "directory").ok());
  ASSERT_TRUE(ownership.Allow(0x2C0000, 0x2C0000 + 16 * 12, "storage").ok());
  EXPECT_FALSE(
      rom::PlanNativePageTile16Initialization(before, initialization).ok());
  {
    rom::ScopedWriteFence scoped(&document, &ownership);
    EXPECT_FALSE(
        document.InitializeNativePageTile16(before, initialization).ok());
  }
  document.EnableExperimentalPageTile16();
  EXPECT_FALSE(
      document.InitializeNativePageTile16(before, initialization).ok());
  {
    rom::WriteFence directory_only;
    ASSERT_TRUE(directory_only.Allow(0x147000, 0x147400, "directory").ok());
    rom::ScopedWriteFence scoped(&document, &directory_only);
    EXPECT_FALSE(
        document.InitializeNativePageTile16(before, initialization).ok());
    EXPECT_TRUE(directory_only.written_ranges().empty());
  }
  {
    rom::ScopedWriteFence scoped(&document, &ownership);
    ScopedRomReadOnly read_only(document);
    EXPECT_FALSE(
        document.InitializeNativePageTile16(before, initialization).ok());
  }
  const auto refuse = [&](const std::vector<uint8_t>& baseline,
                          const rom::NativePageTile16Initialization& request) {
    rom::ScopedWriteFence scoped(&document, &ownership);
    EXPECT_FALSE(document.InitializeNativePageTile16(baseline, request).ok());
    EXPECT_EQ(document.vector(), before);
    EXPECT_FALSE(document.dirty());
    EXPECT_TRUE(ownership.written_ranges().empty());
  };
  auto stale = before;
  stale[0] ^= 1;
  refuse(stale, initialization);
  for (const uint32_t pc :
       {0x2C7FF8u, 0xFFFFFFFFu, 0x1473C0u, fixture.Entry(300).pc_address}) {
    auto request = initialization;
    request.storage_pc = pc;
    EXPECT_FALSE(
        rom::PlanNativePageTile16Initialization(before, request, true).ok());
    refuse(before, request);
  }
  auto overlaps = initialization;
  overlaps.storage_pc = fixture.Entry(411).pc_address;
  EXPECT_EQ(rom::PlanNativePageTile16Initialization(before, overlaps, true)
                .status()
                .code(),
            absl::StatusCode::kPermissionDenied);
  for (const uint16_t rows : {0, 2731, 65535}) {
    auto request = initialization;
    request.row_capacity = rows;
    refuse(before, request);
  }
  for (const uint8_t fill : {1, 0xFF}) {
    auto request = initialization;
    std::fill(request.expected_storage.begin(), request.expected_storage.end(),
              fill);
    refuse(before, request);
  }
  auto mixed = initialization;
  mixed.expected_storage.back() = 0xFF;
  refuse(before, mixed);
  mixed.expected_storage.pop_back();
  refuse(before, mixed);
  const NativeDirectoryFixture revision3;
  ASSERT_EQ(
      rom::InspectLyraLayout(revision3.bytes.data(), revision3.bytes.size())
          .presence,
      rom::LyraLayoutPresence::kValid);
  EXPECT_FALSE(rom::PlanNativePageTile16Initialization(revision3.bytes,
                                                       initialization, true)
                   .ok());
  for (const uint16_t revision : {3, 6}) {
    auto invalid = fixture;
    invalid.Word(0x147008, revision);
    invalid.Seal();
    EXPECT_FALSE(rom::PlanNativePageTile16Initialization(invalid.bytes,
                                                         initialization, true)
                     .ok());
  }
  auto occupied = before;
  occupied[initialization.storage_pc] = 1;
  EXPECT_FALSE(
      rom::PlanNativePageTile16Initialization(occupied, initialization, true)
          .ok());
  auto no_slot = fixture;
  no_slot.bytes[0x147020 + fixture.rows.entries.size() * 16] = 1;
  no_slot.Seal();
  EXPECT_FALSE(rom::PlanNativePageTile16Initialization(no_slot.bytes,
                                                       initialization, true)
                   .ok());
}

TEST(LyraLayoutDescriptorTest, PageTile16AdmissionPreservationAndStaleSeal) {
  using Row = rom::NativePageTile16Definition;
  for (const uint16_t capacity : {160, 192}) {
    for (const bool authoring : {false, true}) {
      NativeDirectoryFixture fixture(capacity);
      fixture.UpgradeToRevision4();
      if (authoring) {
        rom::NativeOverworldAuthoringMetadata metadata;
        metadata.next_placement_id = 0x7003;
        metadata.placements = {{0x7001, rom::NativePlacementState::kPending,
                                rom::NativeAuthoringDoorPlacement{
                                    0x8D, 10, 11, 0x0B, std::nullopt}},
                               {0x7002, rom::NativePlacementState::kDeleted,
                                rom::NativeAuthoringReturnPlacement{
                                    0x8E, 12, 13, 0x83, std::nullopt}}};
        fixture.AddAuthoringMetadata(metadata);
      }
      fixture.AddPageTile16(17);
      const auto baseline = fixture.bytes;
      const auto baseline_layout =
          rom::InspectLyraLayout(baseline.data(), baseline.size());
      auto layout = rom::InspectLyraLayout(baseline.data(), baseline.size());
      ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid)
          << layout.error;
      EXPECT_TRUE(layout.offline_only);
      Rom image;
      ASSERT_TRUE(image.LoadFromData(baseline).ok());
      EXPECT_FALSE(image.CheckLayoutSaveable().ok());
      EXPECT_FALSE(image.CommitNativeTerrainImage(baseline, baseline).ok());
      EXPECT_FALSE(rom::SealNativeOverworldTerrain(baseline, baseline).ok());
      image.EnableExperimentalPageTile16();
      ASSERT_TRUE(image.CommitNativeTerrainImage(baseline, baseline).ok());
      EXPECT_EQ(image.vector(), baseline);
      const rom::NativePageTile16Edits edits{
          {}, {{0x8D, 0x234, {1, 2, 3, 4}}, {0x8E, 0x234, {5, 6, 7, 8}}}};
      ASSERT_TRUE(image
                      .CommitNativeTerrainImage(baseline, baseline, {}, {},
                                                nullptr, nullptr, nullptr,
                                                nullptr, &edits)
                      .ok());
      const auto saved = image.vector();
      EXPECT_FALSE(image
                       .CommitNativeTerrainImage(baseline, baseline, {}, {},
                                                 nullptr, nullptr, nullptr,
                                                 nullptr, &edits)
                       .ok());
      EXPECT_FALSE(image
                       .CommitNativeTerrainImage(saved, saved, {}, {}, nullptr,
                                                 nullptr, nullptr, nullptr,
                                                 &edits)
                       .ok());
      EXPECT_EQ(image.vector(), saved);
      layout = image.InspectLyraLayout();
      const auto& entry = fixture.Entry(413);
      EXPECT_EQ(
          rom::DecodeNativePageTile16({image.data() + entry.pc_address,
                                       entry.count * size_t{entry.stride}},
                                      capacity)
              .value(),
          edits.value);
      for (const auto& e : fixture.rows.entries) {
        if (e.id == 413)
          continue;
        EXPECT_TRUE(
            std::equal(baseline.begin() + e.pc_address,
                       baseline.begin() + e.pc_address + e.count * e.stride,
                       saved.begin() + e.pc_address))
            << e.id;
      }
      for (int map = 0; map < capacity; ++map)
        EXPECT_EQ(rom::LyraMapTile32(layout, saved.data(), saved.size(), map),
                  rom::LyraMapTile32(baseline_layout, baseline.data(),
                                     baseline.size(), map));
      auto raw = saved;
      raw[entry.pc_address + 4] ^= 1;
      EXPECT_FALSE(image.CommitNativeTerrainImage(saved, raw).ok());
      EXPECT_EQ(image.vector(), saved);
      fixture.bytes = saved;
      fixture.Word(0x147008, 6);
      fixture.Seal();
      EXPECT_EQ(
          rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
              .presence,
          rom::LyraLayoutPresence::kInvalid);
      fixture.Word(0x147008, 5);
      fixture.bytes[0x147000] = 0;
      fixture.Seal();
      EXPECT_EQ(
          rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
              .presence,
          rom::LyraLayoutPresence::kInvalid);
    }
  }
}

TEST(LyraLayoutDescriptorTest, PageTile16NormalModelSaveUndoFailureAndReopen) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  auto& save = core::FeatureFlags::get().overworld;
  save.kSaveOverworldMaps = true;
  save.kSaveOverworldSprites = false;
  save.kSaveOverworldProperties = false;
  save.kSaveOverworldEntrances = false;
  save.kSaveOverworldExits = false;
  save.kSaveOverworldItems = false;
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map)
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  fixture.AddPageTile16();
  Rom image;
  ASSERT_TRUE(image.LoadFromData(fixture.bytes).ok());
  image.EnableExperimentalPageTile16();
  auto world = std::make_unique<zelda3::Overworld>(&image);
  auto loaded = world->Load(&image);
  ASSERT_TRUE(loaded.ok()) << loaded;
  const auto light = world->GetMapTiles(0);
  const auto dark = world->GetMapTiles(1);
  const auto special = world->GetMapTiles(2);
  const auto global = world->tiles16();
  const auto preserved_model = CaptureNativeModel(*world);
  ASSERT_TRUE(world->SaveNativeTerrain().ok());
  world->CommitSavedMapTiles();
  EXPECT_EQ(image.vector(), fixture.bytes);
  const std::vector<rom::NativePageTile16Definition> rows = {
      {0x8D, 0x234, {1, 2, 3, 4}}, {0x8E, 0x234, {5, 6, 7, 8}}};
  editor::OverworldPageTile16Action action(world.get(), {0x8D, 0x8E}, {}, rows);
  ASSERT_TRUE(action.Redo().ok());
  save.kSaveOverworldMaps = false;
  EXPECT_FALSE(world->SaveNativeTerrain().ok());
  EXPECT_EQ(image.vector(), fixture.bytes);
  save.kSaveOverworldMaps = true;
  EXPECT_TRUE(image.dirty());
  EXPECT_EQ(gfx::TileInfoToWord(world->Tiles16ForMap(0x8D)[0x234].tile0_), 1);
  EXPECT_EQ(gfx::TileInfoToWord(world->Tiles16ForMap(0x8E)[0x234].tile0_), 5);
  EXPECT_EQ(world->Tiles16ForMap(0x8F), global);
  EXPECT_EQ(world->tiles16(), global);
  const auto root = test::UniqueTempPath("page_tile16");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto target = root / "source.sfc";
  WriteBytes(target, fixture.bytes);
  auto save_file = [&]() -> absl::Status {
    ScopedRomTransaction transaction(image);
    const auto model_save = world->SaveNativeTerrain();
    if (!model_save.ok())
      return model_save;
    const auto disk_save = image.SaveToFile({.filename = target.string()});
    if (!disk_save.ok()) {
      world->RollbackSavedMapTiles();
      return disk_save;
    }
    world->CommitSavedMapTiles();
    transaction.Commit();
    return absl::OkStatus();
  };
  {
    test::ScopedRomStagingFailure failure;
    EXPECT_FALSE(save_file().ok());
  }
  EXPECT_EQ(image.vector(), fixture.bytes);
  EXPECT_EQ(ReadBytes(target), fixture.bytes);
  EXPECT_EQ(world->page_tile16(), rows);
  ExpectNativeModelPreserved(preserved_model, *world);
  auto saved = save_file();
  ASSERT_TRUE(saved.ok()) << saved;
  const auto persisted = ReadBytes(target);
  ASSERT_TRUE(action.Undo().ok());
  ExpectNativeModelPreserved(preserved_model, *world);
  ASSERT_TRUE(save_file().ok());
  EXPECT_EQ(ReadBytes(target), fixture.bytes);
  ASSERT_TRUE(action.Redo().ok());
  ASSERT_TRUE(save_file().ok());
  EXPECT_EQ(ReadBytes(target), persisted);
  EXPECT_EQ(world->GetMapTiles(0), light);
  EXPECT_EQ(world->GetMapTiles(1), dark);
  EXPECT_EQ(world->GetMapTiles(2), special);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(ReadBytes(target)).ok());
  EXPECT_FALSE(reopened.CheckLayoutSaveable().ok());
  reopened.EnableExperimentalPageTile16();
  auto fresh = std::make_unique<zelda3::Overworld>(&reopened);
  loaded = fresh->Load(&reopened);
  ASSERT_TRUE(loaded.ok()) << loaded;
  EXPECT_EQ(fresh->page_tile16(), rows);
  ExpectNativeModelPreserved(preserved_model, *fresh);
  EXPECT_EQ(fresh->GetMapTiles(2), special);
  ASSERT_TRUE(fresh->SaveNativeTerrain().ok());
  EXPECT_EQ(reopened.vector(), persisted);
  // A separately resealed allocation change is stale even with identical rows.
  fixture.bytes = persisted;
  auto& moved = fixture.Entry(413);
  std::copy_n(fixture.bytes.begin() + moved.pc_address,
              moved.count * moved.stride, fixture.bytes.begin() + 0x2C1000);
  moved.pc_address = 0x2C1000;
  moved.snes_address = NativeDirectoryFixture::Snes(moved.pc_address);
  fixture.Seal();
  reopened.mutable_vector() = fixture.bytes;
  EXPECT_EQ(reopened.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kValid);
  EXPECT_FALSE(fresh->SaveNativeTerrain().ok());
  EXPECT_EQ(reopened.vector(), fixture.bytes);
  ExpectNativeModelPreserved(preserved_model, *fresh);
}

TEST(LyraLayoutDescriptorTest, PageTile16ReusedModelClearsOverrides) {
  const char* legacy_path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!legacy_path || !std::filesystem::exists(legacy_path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for reused-model legacy loading";
  NativeDirectoryFixture prototype;
  prototype.SeedNativeSpritePrefix();
  prototype.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  prototype.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map)
    prototype.Word(prototype.Entry(23).pc_address + map * 2, 0x8000);
  prototype.UpgradeToRevision4();
  prototype.AddPageTile16();
  const std::vector<rom::NativePageTile16Definition> rows = {
      {0x8D, 0x2A, {0xC123, 0x4567, 0x89AB, 0xCDEF}}};
  const auto encoded = rom::EncodeNativePageTile16(rows, 192, 16);
  ASSERT_TRUE(encoded.ok()) << encoded.status();
  std::copy(encoded->begin(), encoded->end(),
            prototype.bytes.begin() + prototype.Entry(413).pc_address);
  prototype.Seal();
  Rom admitted;
  ASSERT_TRUE(admitted.LoadFromData(prototype.bytes).ok());
  admitted.EnableExperimentalPageTile16();
  auto world = std::make_unique<zelda3::Overworld>(&admitted);
  for (const int revision : {3, 4, 0}) {
    SCOPED_TRACE(revision);
    ASSERT_TRUE(world->Load(&admitted).ok());
    ASSERT_EQ(world->page_tile16(), rows);
    EXPECT_NE(world->Tiles16ForMap(0x8D)[0x2A], world->tiles16()[0x2A]);
    NativeDirectoryFixture ordinary;
    ordinary.SeedNativeSpritePrefix();
    ordinary.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
    ordinary.Word(0xD8000, 0xFFFF);
    for (int map = 0; map < 192; ++map)
      ordinary.Word(ordinary.Entry(23).pc_address + map * 2, 0x8000);
    if (revision == 4)
      ordinary.UpgradeToRevision4();
    ordinary.Seal();
    const auto bytes = revision == 0 ? ReadBytes(legacy_path) : ordinary.bytes;
    Rom replacement;
    ASSERT_TRUE(replacement.LoadFromData(bytes).ok());
    EXPECT_FALSE(replacement.experimental_page_tile16());
    const auto loaded = world->Load(&replacement);
    ASSERT_TRUE(loaded.ok()) << loaded;
    ASSERT_TRUE(world->page_tile16().empty());
    EXPECT_EQ(world->Tiles16ForMap(0x8D)[0x2A], world->tiles16()[0x2A]);
    EXPECT_EQ(replacement.vector(), bytes);
    ASSERT_TRUE(world->Load(&admitted).ok());
    ASSERT_FALSE(world->page_tile16().empty());
    world->Destroy();
    EXPECT_TRUE(world->page_tile16().empty());
  }
}

TEST(LyraLayoutDescriptorTest, PageTile16OldFormatsNormalSavePreservesBytes) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  auto& save = core::FeatureFlags::get().overworld;
  save.kSaveOverworldMaps = true;
  save.kSaveOverworldSprites = false;
  save.kSaveOverworldProperties = false;
  save.kSaveOverworldEntrances = false;
  save.kSaveOverworldExits = false;
  save.kSaveOverworldItems = false;
  const auto root = test::UniqueTempPath("old_page_tile16");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  for (const uint16_t capacity : {160, 192}) {
    for (const int revision : {3, 4}) {
      NativeDirectoryFixture fixture(capacity);
      fixture.SeedNativeSpritePrefix();
      fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
      fixture.Word(0xD8000, 0xFFFF);
      for (int map = 0; map < capacity; ++map)
        fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
      if (revision == 4) {
        fixture.UpgradeToRevision4();
        fixture.AddAuthoringMetadata();
      }
      fixture.Seal();
      Rom image;
      ASSERT_TRUE(image.LoadFromData(fixture.bytes).ok());
      auto world = std::make_unique<zelda3::Overworld>(&image);
      const auto loaded = world->Load(&image);
      ASSERT_TRUE(loaded.ok()) << loaded;
      const auto saved = world->SaveNativeTerrain();
      ASSERT_TRUE(saved.ok()) << saved;
      world->CommitSavedMapTiles();
      EXPECT_EQ(image.vector(), fixture.bytes);
      const auto target = root / (std::to_string(capacity) + "_" +
                                  std::to_string(revision) + ".sfc");
      ASSERT_TRUE(image.SaveToFile({.filename = target.string()}).ok());
      EXPECT_EQ(ReadBytes(target), fixture.bytes);
      Rom reopened;
      ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
      auto fresh = std::make_unique<zelda3::Overworld>(&reopened);
      ASSERT_TRUE(fresh->Load(&reopened).ok());
      ASSERT_TRUE(fresh->SaveNativeTerrain().ok());
      EXPECT_EQ(reopened.vector(), fixture.bytes);
      EXPECT_TRUE(world->page_tile16().empty());
      const std::array<uint16_t, 1> maps = {0x8D};
      EXPECT_FALSE(world->ImportPageTile16(maps, {}).ok());
    }
  }
}

TEST(LyraLayoutDescriptorTest, NativeDirectoryDecodesBothCapacitiesById) {
  for (uint16_t capacity : {160, 192}) {
    NativeDirectoryFixture fixture(capacity);
    // Directory order is independent of table identity and physical order.
    std::reverse(fixture.rows.entries.begin(), fixture.rows.entries.end());
    fixture.Seal();
    const auto layout =
        rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
    ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
    EXPECT_EQ(layout.capacity, capacity);
    EXPECT_EQ(layout.active_count, capacity);
    EXPECT_EQ(layout.tail_actor_bank, 0x4C);
    EXPECT_FALSE(layout.offline_only);
    EXPECT_FALSE(layout.write_supported);
    EXPECT_FALSE(layout.a0_terrain_write_supported);
    for (size_t map = 0; map < capacity; ++map) {
      const auto page = rom::LyraMapTile32(layout, fixture.bytes.data(),
                                           fixture.bytes.size(), map);
      ASSERT_TRUE(page.has_value());
      const uint16_t expected = map == 0xA0   ? 0x1234
                                : map == 0xBF ? 0x56
                                              : 0x11;
      EXPECT_TRUE(
          std::all_of(page->begin(), page->end(),
                      [expected](uint16_t tile) { return tile == expected; }));
      const auto role = rom::LyraLayoutRecord(layout, fixture.bytes.data(),
                                              fixture.bytes.size(), 29, map);
      ASSERT_TRUE(role.has_value());
      EXPECT_EQ((*role)[0], 0xFF);
    }
    EXPECT_FALSE(rom::LyraMapTile32(layout, fixture.bytes.data(),
                                    fixture.bytes.size(), capacity));
    Rom loaded;
    ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
    auto options = zelda3::OverworldLayoutOptions::Defaults();
    options.map16_expanded_pc = 0x10000;
    const auto resolved = zelda3::InspectOverworldLayout(loaded, options);
    EXPECT_EQ(resolved.layout_kind,
              zelda3::OverworldLayout::LayoutKind::kNativeSpecialOverworld);
    EXPECT_EQ(resolved.special_storage_slots, capacity - 128);
    EXPECT_EQ(resolved.terrain_table_entries, capacity);
    EXPECT_EQ(resolved.tile16_pc.value, fixture.Entry(400).pc_address);
    for (size_t i = 0; i < 4; ++i)
      EXPECT_EQ(resolved.tile32_pcs[i].value,
                fixture.Entry(401 + i).pc_address);
    EXPECT_EQ(resolved.terrain_high_table_pc.value,
              fixture.Entry(20).pc_address);
    EXPECT_FALSE(loaded.CheckLayoutWritable().ok());
    auto world = std::make_unique<zelda3::Overworld>(&loaded);
    EXPECT_FALSE(world->LoadLyraTerrainPreview(&loaded).ok());
    EXPECT_EQ(world->materialized_map_count(), 0);
  }
}

TEST(LyraLayoutDescriptorTest,
     NativeDirectoryRejectsResealedShapeAndOwnershipDamage) {
  NativeDirectoryFixture fixture;
  auto rejects = [&](const char* label, auto mutate, const char* error) {
    SCOPED_TRACE(label);
    auto changed = fixture.bytes;
    mutate(changed);
    Reseal(&changed, fixture.rows);
    const auto layout = rom::InspectLyraLayout(changed.data(), changed.size());
    EXPECT_EQ(layout.presence, rom::LyraLayoutPresence::kInvalid);
    EXPECT_NE(layout.error.find(error), std::string::npos) << layout.error;
  };
  rejects("unsupported flags", [](auto& b) { b[0x147015] = 0x0F; }, "flags");
  rejects("materialized count", [](auto& b) { b[0x147010] = 160; }, "capacity");
  rejects(
      "duplicate ID", [&](auto& b) { b[fixture.EntryPc(39)] = 38; },
      "duplicate");
  rejects(
      "old compact family", [&](auto& b) { b[fixture.EntryPc(24) + 8] = 64; },
      "entry");
  rejects(
      "dictionary width", [&](auto& b) { b[fixture.EntryPc(401) + 10] = 8; },
      "entry");
  rejects(
      "physical alias",
      [&](auto& b) {
        Put32(&b, fixture.EntryPc(401) + 4, fixture.Entry(400).snes_address);
      },
      "overlap");
  rejects(
      "descriptor alias",
      [&](auto& b) { Put32(&b, fixture.EntryPc(1) + 4, 0x28F000); },
      "descriptor");
  rejects(
      "WRAM entry",
      [&](auto& b) { Put32(&b, fixture.EntryPc(210) + 4, 0x7E8000); },
      "outside bank");
  rejects(
      "short pool", [&](auto& b) { b[fixture.EntryPc(210) + 9] = 0x40; },
      "entry");
}

TEST(LyraLayoutDescriptorTest,
     NativeDirectoryValidatesTailActorsAndAreaFootprints) {
  NativeDirectoryFixture fixture;
  auto rejects = [&](auto mutate, const char* error) {
    auto changed = fixture.bytes;
    mutate(changed);
    Reseal(&changed, fixture.rows);
    const auto layout = rom::InspectLyraLayout(changed.data(), changed.size());
    EXPECT_EQ(layout.presence, rom::LyraLayoutPresence::kInvalid);
    EXPECT_NE(layout.error.find(error), std::string::npos) << layout.error;
  };
  rejects([&](auto& b) { b[fixture.Entry(7).pc_address + 0xBF] = 0xC0; },
          "parent");
  rejects([&](auto& b) { b[fixture.Entry(29).pc_address + 0xBF] = 4; }, "role");
  rejects([&](auto& b) { b[fixture.Entry(30).pc_address + 0xBF] = 2; },
          "footprint");
  rejects([](auto& b) { b[0x147014] = 0x4D; }, "actor bank");
  rejects(
      [&](auto& b) { b[fixture.Entry(16).pc_address + 0xA0 * 2 + 1] = 0x7F; },
      "actor pointer");
  rejects(
      [&](auto& b) {
        std::fill_n(b.begin() + fixture.Entry(100).pc_address, 16, 0);
      },
      "actor record");
  for (size_t map : {0xB6, 0xB7, 0xBE, 0xBF}) {
    fixture.bytes[fixture.Entry(7).pc_address + map] = 0xB6;
    fixture.bytes[fixture.Entry(30).pc_address + map] = 1;
  }
  fixture.Seal();
  const auto large =
      rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
  EXPECT_EQ(large.presence, rom::LyraLayoutPresence::kValid) << large.error;
}

TEST(LyraLayoutDescriptorTest,
     NativeDirectoryRejectsCorruptBindingsAndBoundedStreams) {
  NativeDirectoryFixture fixture;
  auto rejects = [&](const char* label, auto mutate, const char* error) {
    SCOPED_TRACE(label);
    auto changed = fixture.bytes;
    mutate(changed);
    Reseal(&changed, fixture.rows);
    const auto layout = rom::InspectLyraLayout(changed.data(), changed.size());
    EXPECT_EQ(layout.presence, rom::LyraLayoutPresence::kInvalid);
    EXPECT_NE(layout.error.find(error), std::string::npos) << layout.error;
  };
  const size_t binding = fixture.Entry(301).pc_address;
  rejects(
      "installed hook mismatch", [](auto& b) { b[0x1759D] = 0xEA; }, "binding");
  rejects("wrong table", [&](auto& b) { b[binding + 8] = 21; }, "ABI");
  rejects(
      "missing full reader", [&](auto& b) { b[binding + 10] = 3; },
      "required reader");
  rejects("nonzero reserved", [&](auto& b) { b[binding + 11] = 1; }, "binding");
  rejects(
      "WRAM stream",
      [&](auto& b) { b[fixture.Entry(20).pc_address + 2] = 0x7E; },
      "terrain stream");
  rejects(
      "bank-end stream",
      [&](auto& b) {
        const size_t pc = fixture.Entry(20).pc_address;
        b[pc] = 0xFE;
        b[pc + 1] = 0xFF;
        b[pc + 2] = 0x48;
        b[0x247FFE] = 0xE4;
        b[0x247FFF] = 0xFF;
      },
      "terrain stream");
  rejects(
      "Tile32 exceeds dictionary", [&](auto& b) { b[0x24000A] = 0xFF; },
      "Tile32");
}

std::vector<rom::NativeOverworldPropertyEdit> GeometryEdits(
    std::span<const zelda3::OverworldGeometryRow> rows,
    std::span<const int> map_ids) {
  std::vector<rom::NativeOverworldPropertyEdit> edits;
  for (int map : map_ids) {
    edits.push_back({7, static_cast<uint16_t>(map), {rows[map].parent}});
    edits.push_back({30,
                     static_cast<uint16_t>(map),
                     {static_cast<uint8_t>(rows[map].size)}});
    for (size_t i = 0; i < rows[map].words.size(); ++i) {
      const uint16_t value = rows[map].words[i];
      edits.push_back(
          {static_cast<uint16_t>(8 + i),
           static_cast<uint16_t>(map),
           {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)}});
    }
  }
  return edits;
}

TEST(LyraLayoutDescriptorTest, NativeGeometryPlansAcceptedAreasAndAllSizes) {
  NativeDirectoryFixture fixture;
  Rom image;
  ASSERT_TRUE(image.LoadFromData(fixture.bytes).ok());
  const auto layout = image.InspectLyraLayout();
  std::vector<zelda3::OverworldMap> maps;
  for (int i = 0; i < layout.capacity; ++i) {
    auto map =
        zelda3::OverworldMap::CreateFromLayout(i, &image, nullptr, &layout);
    ASSERT_TRUE(map.ok()) << map.status();
    maps.push_back(std::move(*map));
  }
  for (int parent : {0xA0, 0xBE}) {
    maps[parent].SetAsWideMap(parent, 0);
    maps[parent + 1].SetAsWideMap(parent, 1);
  }
  for (int parent : {0xA6, 0xB0, 0xB3}) {
    for (int q = 0; q < 4; ++q)
      maps[parent + q / 2 * 8 + q % 2].SetAsLargeMap(parent, q);
  }
  auto plan = zelda3::PlanExpandedOverworldGeometry(maps);
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_EQ(plan->size(), 192u);
  int tail_areas = 0;
  for (int map = 0xA0; map < 0xC0; ++map) {
    const auto& row = (*plan)[map];
    tail_areas += row.parent == map;
    const int x = row.parent % 8;
    const int y = row.parent % 64 / 8;
    EXPECT_EQ(row.words[4], y * 0x200);
    EXPECT_EQ(row.words[5], x * 0x200);
    EXPECT_EQ(row.words[6], static_cast<uint16_t>(y * 0x200 - 0xE0));
    EXPECT_EQ(row.words[7], static_cast<uint16_t>(x * 0x200 - 0x100));
  }
  EXPECT_EQ(tail_areas, 21);
  EXPECT_EQ((*plan)[0xBF].parent, 0xBE);
  EXPECT_EQ((*plan)[0xBF].size, zelda3::AreaSizeEnum::WideArea);
  EXPECT_EQ((*plan)[0xB9].parent, 0xB0);
  EXPECT_EQ((*plan)[0xB9].size, zelda3::AreaSizeEnum::LargeArea);
  // A8 is small below A0/A1 wide; B8/B9 are the lower half of B0 large.
  EXPECT_EQ((*plan)[0xA8].words[0], 0x0060);
  EXPECT_EQ((*plan)[0xA9].words[2], 0x17C0);
  EXPECT_EQ((*plan)[0xB9].words[0], 0x1060);
  EXPECT_EQ((*plan)[0xB9].words[2], 0x1840);
  // A tall area uses 2x2 quadrant numbering (bottom=2), including the BF edge.
  maps[0xBE].SetAsSmallMap(0xBE);
  maps[0xBF].SetAsSmallMap(0xBF);
  maps[0xB7].SetAsTallMap(0xB7, 0);
  maps[0xBF].SetAsTallMap(0xB7, 2);
  plan = zelda3::PlanExpandedOverworldGeometry(maps);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ((*plan)[0xBF].parent, 0xB7);
  EXPECT_EQ((*plan)[0xBF].words[0], 0x1060);
  EXPECT_EQ((*plan)[0xBF].words[3], 0x2000);
  EXPECT_EQ(image.vector(), fixture.bytes);
  // A partial old group is refused before planning any writes.
  maps[0xB9].SetAsSmallMap(0xB9);
  EXPECT_FALSE(zelda3::PlanExpandedOverworldGeometry(maps).ok());
  // A horizontal area cannot wrap into the next physical row.
  for (int i = 0; i < static_cast<int>(maps.size()); ++i)
    maps[i].SetAsSmallMap(i);
  maps[0xA7].SetAsWideMap(0xA7, 0);
  maps[0xA8].SetAsWideMap(0xA7, 1);
  EXPECT_FALSE(zelda3::PlanExpandedOverworldGeometry(maps).ok());
}

TEST(LyraLayoutDescriptorTest, NativeGeometryBatchMirrorsAndReopensAtomically) {
  for (int capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    NativeDirectoryFixture fixture(capacity);
    const std::array<size_t, 10> mirrors = {
        0x140998, 0x1788D,  0x140A38, 0x140B78, 0x140CB8,
        0x140DF8, 0x140F38, 0x141078, 0x1411B8, 0x1412F8};
    constexpr std::array<uint16_t, 10> ids = {7,  30, 8,  9,  10,
                                              11, 12, 13, 14, 15};
    // Start with coherent original-prefix mirrors. An unchanged row must not
    // repair unrelated baseline bytes as a side effect of another map's edit.
    for (size_t i = 0; i < ids.size(); ++i) {
      const auto& table = fixture.Entry(ids[i]);
      std::copy_n(fixture.bytes.begin() + table.pc_address, 160 * table.stride,
                  fixture.bytes.begin() + mirrors[i]);
    }
    Rom image;
    ASSERT_TRUE(image.LoadFromData(fixture.bytes).ok());
    const auto layout = image.InspectLyraLayout();
    std::vector<zelda3::OverworldMap> maps;
    for (int i = 0; i < capacity; ++i) {
      auto map =
          zelda3::OverworldMap::CreateFromLayout(i, &image, nullptr, &layout);
      ASSERT_TRUE(map.ok()) << map.status();
      maps.push_back(std::move(*map));
    }
    const int parent = capacity - 10;
    const std::array<int, 4> members = {parent, parent + 1, parent + 8,
                                        parent + 9};
    for (int q = 0; q < 4; ++q)
      maps[members[q]].SetAsLargeMap(parent, q);
    const auto plan = zelda3::PlanExpandedOverworldGeometry(maps);
    ASSERT_TRUE(plan.ok()) << plan.status();
    auto edits = GeometryEdits(*plan, members);
    const auto original = image.vector();
    auto saved = rom::SealNativeOverworldTerrain(original, original, edits);
    ASSERT_TRUE(saved.ok()) << saved.status();
    const auto checked = rom::InspectLyraLayout(saved->data(), saved->size());
    ASSERT_EQ(checked.presence, rom::LyraLayoutPresence::kValid)
        << checked.error;
    for (size_t n = 0; n < edits.size(); ++n) {
      const auto& edit = edits[n];
      SCOPED_TRACE(::testing::Message() << edit.table_id << ":" << edit.map_id);
      const auto& table = fixture.Entry(edit.table_id);
      const size_t at = table.pc_address + edit.map_id * table.stride;
      EXPECT_TRUE(std::equal(edit.value.begin(), edit.value.end(),
                             saved->begin() + at));
      if (edit.map_id < 160) {
        const size_t mirror = mirrors[n % 10] + edit.map_id * table.stride;
        EXPECT_TRUE(std::equal(edit.value.begin(), edit.value.end(),
                               saved->begin() + mirror));
      }
    }
    if (capacity == 192) {
      for (size_t i = 0; i < ids.size(); ++i) {
        const size_t end = mirrors[i] + 160 * fixture.Entry(ids[i]).stride;
        EXPECT_TRUE(std::equal(original.begin() + mirrors[i],
                               original.begin() + end,
                               saved->begin() + mirrors[i]));
      }
    }
    auto repeated = rom::SealNativeOverworldTerrain(*saved, *saved, edits);
    ASSERT_TRUE(repeated.ok()) << repeated.status();
    EXPECT_EQ(*repeated, *saved);
    // The ordinary atomic publisher retains read-only, fence and stale guards.
    {
      ScopedRomReadOnly readonly(image);
      EXPECT_FALSE(
          image.CommitNativeTerrainImage(original, original, edits).ok());
    }
    {
      rom::WriteFence fence;
      rom::ScopedWriteFence scope(&image, &fence);
      EXPECT_FALSE(
          image.CommitNativeTerrainImage(original, original, edits).ok());
    }
    EXPECT_EQ(image.vector(), original);
    auto partial = edits;
    partial.pop_back();
    EXPECT_FALSE(
        rom::SealNativeOverworldTerrain(original, original, partial).ok());
    auto inconsistent = edits;
    inconsistent[10].value[0] = members[1];
    EXPECT_FALSE(
        rom::SealNativeOverworldTerrain(original, original, inconsistent).ok());
    auto duplicate = edits;
    duplicate.push_back(edits.front());
    EXPECT_FALSE(
        rom::SealNativeOverworldTerrain(original, original, duplicate).ok());
    ASSERT_TRUE(image.CommitNativeTerrainImage(original, original, edits).ok());
    EXPECT_EQ(image.vector(), *saved);
    EXPECT_FALSE(
        image.CommitNativeTerrainImage(original, original, edits).ok());
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromData(image.vector()).ok());
    const auto reopened_layout = reopened.InspectLyraLayout();
    auto child = zelda3::OverworldMap::CreateFromLayout(
        members[3], &reopened, nullptr, &reopened_layout);
    ASSERT_TRUE(child.ok()) << child.status();
    EXPECT_EQ(child->parent(), parent);
    EXPECT_EQ(child->area_size(), zelda3::AreaSizeEnum::LargeArea);
  }
}

TEST(LyraLayoutDescriptorTest, NativePropertiesMirrorOnlyEditedSlots) {
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    NativeDirectoryFixture fixture(capacity);
    const uint16_t map = capacity - 1;
    const std::vector<rom::NativeOverworldPropertyEdit> edits = {
        {2, 0x9F, {5}},
        {19, map, {0x34, 0x12}},
        {6, map, {1, 2, 3, 4, 5, 6, 7, 8}}};
    const auto original = fixture.bytes;
    auto saved = rom::SealNativeOverworldTerrain(original, original, edits);
    ASSERT_TRUE(saved.ok()) << saved.status();
    EXPECT_EQ(rom::InspectLyraLayout(saved->data(), saved->size()).presence,
              rom::LyraLayoutPresence::kValid);
    EXPECT_EQ((*saved)[fixture.Entry(2).pc_address + 0x9F], 5);
    EXPECT_EQ((*saved)[0x140160 + 0x9F], 5);
    EXPECT_EQ((*saved)[fixture.Entry(19).pc_address + map * 2], 0x34);
    if (capacity == 160) {
      EXPECT_EQ((*saved)[0x1417F8 + map * 2], 0x34);
      EXPECT_EQ((*saved)[0x140480 + map * 8], 1);
    } else {
      EXPECT_EQ((*saved)[0x1417F8 + map * 2], original[0x1417F8 + map * 2]);
      EXPECT_EQ((*saved)[0x140480 + map * 8], original[0x140480 + map * 8]);
    }
    for (size_t pc = 0; pc < original.size(); ++pc) {
      if (original[pc] == (*saved)[pc])
        continue;
      bool allowed = pc >= 0x14701C && pc < 0x147020;
      for (uint16_t id : {2, 6, 19}) {
        const auto& e = fixture.Entry(id);
        allowed |= pc >= e.pc_address && pc < e.pc_address + e.count * e.stride;
        allowed |=
            pc >= fixture.EntryPc(id) + 12 && pc < fixture.EntryPc(id) + 16;
      }
      allowed |= pc == 0x140160 + 0x9F;
      if (capacity == 160) {
        allowed |= pc >= 0x1417F8 + map * 2 && pc < 0x1417F8 + map * 2 + 2;
        allowed |= pc >= 0x140480 + map * 8 && pc < 0x140480 + map * 8 + 8;
      }
      ASSERT_TRUE(allowed) << std::hex << pc;
    }
    const auto repeated =
        rom::SealNativeOverworldTerrain(*saved, *saved, edits);
    ASSERT_TRUE(repeated.ok()) << repeated.status();
    EXPECT_EQ(*repeated, *saved);
    EXPECT_EQ(fixture.bytes, original);
  }
}

TEST(LyraLayoutDescriptorTest, NativePropertiesPreserveLegacyPhaseAliases) {
  NativeDirectoryFixture fixture;
  for (const auto& edits :
       std::vector<std::vector<rom::NativeOverworldPropertyEdit>>{
           {{32, 0x90, {7}}}, {{36, 0x90, {7}}}, {{38, 0x90, {7}}}}) {
    EXPECT_FALSE(
        rom::SealNativeOverworldTerrain(fixture.bytes, fixture.bytes, edits)
            .ok());
  }
  const std::vector<rom::NativeOverworldPropertyEdit> edits = {
      {28, 0x90, {7}}, {32, 0x90, {7}},  {33, 0x90, {7}}, {34, 0x90, {7}},
      {35, 0x90, {7}}, {24, 0x90, {8}},  {36, 0x90, {8}}, {39, 0x90, {8}},
      {32, 0xBF, {9}}, {33, 0xBF, {10}}, {36, 0xBF, {11}}};
  auto saved =
      rom::SealNativeOverworldTerrain(fixture.bytes, fixture.bytes, edits);
  ASSERT_TRUE(saved.ok()) << saved.status();
  EXPECT_EQ((*saved)[0x14403 + 0x90 - 64], 7);
  EXPECT_EQ((*saved)[fixture.Entry(28).pc_address + 0x90], 7);
  EXPECT_EQ((*saved)[0x166E1 + 0x90 - 128], 8);
  EXPECT_EQ((*saved)[fixture.Entry(32).pc_address + 0xBF], 9);
  EXPECT_EQ((*saved)[fixture.Entry(33).pc_address + 0xBF], 10);
  EXPECT_EQ((*saved)[fixture.Entry(36).pc_address + 0xBF], 11);
  EXPECT_EQ(rom::InspectLyraLayout(saved->data(), saved->size()).presence,
            rom::LyraLayoutPresence::kValid);
}

TEST(LyraLayoutDescriptorTest,
     Revision4LayoutValidatesAndRefusesInvalidAppearance) {
  NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  const auto ok =
      rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
  ASSERT_EQ(ok.presence, rom::LyraLayoutPresence::kValid) << ok.error;
  EXPECT_EQ(ok.revision, 4);

  auto rejects = [&](const char* label, auto mutate) {
    SCOPED_TRACE(label);
    auto changed = fixture.bytes;
    mutate(changed);
    Reseal(&changed, fixture.rows);
    const auto bad = rom::InspectLyraLayout(changed.data(), changed.size());
    EXPECT_EQ(bad.presence, rom::LyraLayoutPresence::kInvalid);
  };
  rejects("invalid flags byte",
          [&](auto& b) { b[fixture.Entry(410).pc_address + 0x50] = 4; });
  rejects("fullBG without bit0",
          [&](auto& b) { b[fixture.Entry(410).pc_address + 0x90] = 2; });
  rejects("rough21 nonzero flags",
          [&](auto& b) { b[fixture.Entry(410).pc_address + 0x3F] = 1; });
  rejects("palette word range", [&](auto& b) {
    const size_t row = (0xBF - 0x80) * 256;
    b[fixture.Entry(411).pc_address + row + 1] = 0x80;
  });
}

TEST(LyraLayoutDescriptorTest,
     Revision4AuthoringCapabilityPreservesExistingFormatBytes) {
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedNativeSpritePrefix();
    auto inspected =
        rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
    ASSERT_EQ(inspected.presence, rom::LyraLayoutPresence::kValid)
        << inspected.error;
    EXPECT_FALSE(inspected.has_authoring_metadata);
    EXPECT_EQ(fixture.bytes[0x147015], 0x0C);
    EXPECT_EQ(inspected.entries.size(), 54);
    const auto old3 =
        rom::SealNativeOverworldTerrain(fixture.bytes, fixture.bytes);
    ASSERT_TRUE(old3.ok()) << old3.status();
    EXPECT_EQ(*old3, fixture.bytes);
    fixture.UpgradeToRevision4();
    inspected =
        rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
    ASSERT_EQ(inspected.presence, rom::LyraLayoutPresence::kValid)
        << inspected.error;
    EXPECT_FALSE(inspected.has_authoring_metadata);
    EXPECT_EQ(fixture.bytes[0x147015], 0x1C);
    EXPECT_EQ(inspected.entries.size(), 56);
    const auto old4 =
        rom::SealNativeOverworldTerrain(fixture.bytes, fixture.bytes);
    ASSERT_TRUE(old4.ok()) << old4.status();
    EXPECT_EQ(*old4, fixture.bytes);
    const auto before = fixture.bytes;
    const auto original_entries = fixture.rows.entries;
    fixture.AddAuthoringMetadata();
    inspected =
        rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
    ASSERT_EQ(inspected.presence, rom::LyraLayoutPresence::kValid)
        << inspected.error;
    EXPECT_TRUE(inspected.has_authoring_metadata);
    EXPECT_FALSE(inspected.write_supported);
    EXPECT_EQ(inspected.entries.size(), 57);
    EXPECT_EQ(fixture.bytes[0x147015], 0x3C);
    EXPECT_EQ(fixture.bytes[0x14700C], 0xB0);
    EXPECT_EQ(fixture.bytes[0x14700D], 3);
    for (const auto& entry : original_entries) {
      EXPECT_TRUE(std::equal(
          before.begin() + entry.pc_address,
          before.begin() + entry.pc_address + entry.count * entry.stride,
          fixture.bytes.begin() + entry.pc_address));
    }
    const auto saved =
        rom::SealNativeOverworldTerrain(fixture.bytes, fixture.bytes);
    ASSERT_TRUE(saved.ok()) << saved.status();
    EXPECT_EQ(*saved, fixture.bytes);
    auto changed = fixture.bytes;
    Put32(&changed, fixture.Entry(412).pc_address + 16, 2);
    // Metadata is readable but has no mutation grant in the terrain sealer.
    EXPECT_FALSE(rom::SealNativeOverworldTerrain(fixture.bytes, changed).ok());
    const std::vector<rom::NativeOverworldPropertyEdit> unsupported = {
        {412, 0, std::vector<uint8_t>(32, 0)}};
    EXPECT_FALSE(rom::SealNativeOverworldTerrain(fixture.bytes, fixture.bytes,
                                                 unsupported)
                     .ok());
    const std::vector<rom::NativeOverworldSpriteEdit> sprite_edits = {
        {0, 0x80, {0x01, 0x02, 0x52, 0xFF}}};
    const auto sprite_refused =
        rom::PlanNativeOverworldSpriteSave(fixture.bytes, sprite_edits);
    EXPECT_TRUE(absl::IsFailedPrecondition(sprite_refused.status()));
    EXPECT_NE(
        sprite_refused.status().message().find("stable placement-ID binding"),
        std::string::npos);
    EXPECT_TRUE(rom::PlanNativeOverworldSpriteSave(fixture.bytes, {}).ok());
    const std::vector<rom::NativeOverworldSpriteEdit> same_lists = {
        {0, 0x80, {0xFF}}, {1, 0, {0xFF}}};
    const auto unchanged =
        rom::PlanNativeOverworldSpriteSave(fixture.bytes, same_lists);
    ASSERT_TRUE(unchanged.ok()) << unchanged.status();
    EXPECT_TRUE(unchanged->empty());
    // Phase-0 map $00 shares the bank09 pool at 0x4C881; materialize one sprite
    // triple so an optional placement witness can be checked with no sprite edits.
    fixture.bytes[0x4C881 + 0] = 0x0E;
    fixture.bytes[0x4C881 + 1] = 0x17;
    fixture.bytes[0x4C881 + 2] = 0x52;
    fixture.bytes[0x4C881 + 3] = 0xFF;
    rom::NativeOverworldAuthoringMetadata witness;
    witness.next_placement_id = 2;
    witness.placements = {
        {1, rom::NativePlacementState::kBound,
         rom::NativeAuthoringSpritePlacement{0, 0, 0, {0x0E, 0x17, 0x52}}}};
    const auto meta_ok =
        rom::PlanNativeOverworldSpriteSave(fixture.bytes, {}, &witness);
    ASSERT_TRUE(meta_ok.ok()) << meta_ok.status();
    auto bad = witness;
    std::get<rom::NativeAuthoringSpritePlacement>(bad.placements[0].value)
        .packed[2] ^= 1;
    EXPECT_FALSE(
        rom::PlanNativeOverworldSpriteSave(fixture.bytes, {}, &bad).ok());
  }
}

TEST(LyraLayoutDescriptorTest, MainSpriteEditKeepsOtherNightRowsInPlace) {
  // An area regroup can change a list in phase 0. Moving the unrelated night
  // list breaks a source patch which owns its bytes at a fixed address.
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  constexpr int kNight = 0x4C882;
  constexpr int kRow = 0x1A * 2;
  const std::vector<uint8_t> night = {2, 3, 0x52, 0xFF};
  std::copy(night.begin(), night.end(), fixture.bytes.begin() + kNight);
  const int table = fixture.Entry(18).pc_address;
  fixture.Word(table + kRow, 0xC882);
  fixture.Word(0x1416B8 + kRow, 0xC882);
  fixture.Seal();

  const std::vector<uint8_t> moved = {1, 4, 0x62, 4, 6, 0x52, 0xFF};
  std::vector<rom::NativeOverworldSpriteEdit> edits = {
      {0, 0x86, moved}, {1, 0x86, moved}, {2, 0x1A, night}};
  const auto plan = rom::PlanNativeOverworldSpriteSave(fixture.bytes, edits);
  ASSERT_TRUE(plan.ok()) << plan.status();
  auto image = fixture.bytes;
  for (const auto& write : *plan)
    std::copy(write.bytes.begin(), write.bytes.end(),
              image.begin() + write.address);
  auto pointer = [&](int pc) {
    return image[pc] | (image[pc + 1] << 8);
  };
  EXPECT_EQ(pointer(table + kRow), 0xC882);
  EXPECT_EQ(pointer(0x1416B8 + kRow), 0xC882);
  EXPECT_TRUE(std::equal(night.begin(), night.end(), image.begin() + kNight));
  // Other maps still share the old empty list. The two new lists share one
  // allocation even though the pool now follows physical order.
  EXPECT_EQ(pointer(0x141438), 0xC881);
  const int picked = pointer(0x141438 + 2 * 0x86);
  EXPECT_EQ(picked, pointer(0x141578 + 2 * 0x86));
  EXPECT_EQ(picked, pointer(fixture.Entry(16).pc_address + 2 * 0x86));
  EXPECT_TRUE(
      std::equal(moved.begin(), moved.end(), image.begin() + 0x40000 + picked));
  const auto room = rom::MeasureNativeMainSpriteData(fixture.bytes, edits);
  ASSERT_TRUE(room.ok()) << room.status();
  EXPECT_EQ(room->used, 12);
}

TEST(LyraLayoutDescriptorTest, MainSpriteSaveCompactsWhenTheGapsAreTooSmall) {
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  // A twelve-byte pool, four pinned bytes in the middle and the empty list at
  // the start. Only a compact layout can hold one more seven-byte list.
  fixture.Word(0x4C298, 0xC88D);
  const std::vector<uint8_t> old = {2, 3, 0x52, 0xFF};
  std::copy(old.begin(), old.end(), fixture.bytes.begin() + 0x4C886);
  fixture.Word(fixture.Entry(18).pc_address, 0xC886);
  fixture.Word(0x1416B8, 0xC886);
  fixture.Seal();
  const std::vector<rom::NativeOverworldSpriteEdit> edits = {
      {0, 0x86, {1, 4, 0x62, 4, 6, 0x52, 0xFF}}};
  const auto plan = rom::PlanNativeOverworldSpriteSave(fixture.bytes, edits);
  ASSERT_TRUE(plan.ok()) << plan.status();
  auto image = fixture.bytes;
  for (const auto& write : *plan)
    std::copy(write.bytes.begin(), write.bytes.end(),
              image.begin() + write.address);
  for (const auto& [pc, expected] :
       std::array<std::pair<int, std::vector<uint8_t>>, 2>{
           {{0x1416B8, old}, {0x141438 + 2 * 0x86, edits.front().value}}}) {
    const auto at = 0x40000 + image[pc] + (image[pc + 1] << 8);
    ASSERT_GE(at, 0x4C881);
    ASSERT_LE(at + expected.size(), 0x4C88D);
    EXPECT_TRUE(
        std::equal(expected.begin(), expected.end(), image.begin() + at));
  }
  EXPECT_EQ(image[0x4C88D], fixture.bytes[0x4C88D]);
}

// The measured size must be the size Save writes, up to the last byte.
TEST(LyraLayoutDescriptorTest, MainSpriteDataMeasureMatchesTheSavePlan) {
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  const auto empty = rom::MeasureNativeMainSpriteData(fixture.bytes, {});
  ASSERT_TRUE(empty.ok()) << empty.status();
  EXPECT_EQ(empty->total, 0x4D62E - 0x4C881);
  EXPECT_EQ(empty->used, 1);

  std::vector<rom::NativeOverworldSpriteEdit> edits;
  auto list = [](uint8_t code, int rows) {
    std::vector<uint8_t> bytes;
    for (int i = 0; i < rows; ++i)
      bytes.insert(bytes.end(), {1, static_cast<uint8_t>(i % 32), code});
    bytes.push_back(0xFF);
    return bytes;
  };
  auto used = [&] {
    const auto room = rom::MeasureNativeMainSpriteData(fixture.bytes, edits);
    EXPECT_TRUE(room.ok()) << room.status();
    return room.ok() ? room->used : -1;
  };
  // Shared lists are stored once until one phase differs.
  edits = {{1, 0, list(0x52, 20)}, {2, 0, list(0x52, 20)}};
  EXPECT_EQ(used(), 1 + 61);
  edits[1].value = list(0x52, 21);
  EXPECT_EQ(used(), 1 + 61 + 64);

  // 1 empty list + 9 of 385 bytes + 16 + 19 is exactly the 3501-byte pool.
  edits.clear();
  for (uint16_t map = 0; map < 9; ++map)
    edits.push_back({1, map, list(static_cast<uint8_t>(map + 1), 128)});
  edits.push_back({1, 9, list(0x20, 5)});
  edits.push_back({2, 9, list(0x21, 6)});
  EXPECT_EQ(used(), empty->total);
  const auto full = rom::PlanNativeOverworldSpriteSave(fixture.bytes, edits);
  ASSERT_TRUE(full.ok()) << full.status();
  EXPECT_EQ(static_cast<int>(full->back().bytes.size()), empty->total);
  edits.back().value = list(0x21, 7);
  EXPECT_EQ(used(), empty->total + 3);
  EXPECT_EQ(
      rom::PlanNativeOverworldSpriteSave(fixture.bytes, edits).status().code(),
      absl::StatusCode::kResourceExhausted);
}

TEST(LyraLayoutDescriptorTest,
     Revision4AuthoringCapabilityRefusesMismatchedAndMalformedRecords) {
  NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  // Flag alone cannot grant a new capability on the old directory shape.
  auto changed = fixture.bytes;
  changed[0x147015] = 0x3C;
  Reseal(&changed, fixture.rows);
  EXPECT_EQ(rom::InspectLyraLayout(changed.data(), changed.size()).presence,
            rom::LyraLayoutPresence::kInvalid);
  fixture.AddAuthoringMetadata();
  auto rejects = [&](const char* label, auto mutate) {
    SCOPED_TRACE(label);
    auto bad = fixture.bytes;
    mutate(bad);
    Reseal(&bad, fixture.rows);
    EXPECT_EQ(rom::InspectLyraLayout(bad.data(), bad.size()).presence,
              rom::LyraLayoutPresence::kInvalid);
  };
  rejects("metadata without flag", [](auto& b) { b[0x147015] = 0x1C; });
  rejects("unknown flag", [](auto& b) { b[0x147015] |= 0x40; });
  rejects("native3 cannot acquire metadata", [&](auto& b) { b[0x147008] = 3; });
  rejects("wrong kind", [&](auto& b) { b[fixture.EntryPc(412) + 2] = 8; });
  rejects("wrong count", [&](auto& b) { b[fixture.EntryPc(412) + 8] = 0xFF; });
  rejects("wrong stride", [&](auto& b) { b[fixture.EntryPc(412) + 10] = 31; });
  rejects("malformed codec with valid CRC",
          [&](auto& b) { b[fixture.Entry(412).pc_address + 20] = 1; });
  rejects("metadata aliases appearance", [&](auto& b) {
    Put32(&b, fixture.EntryPc(412) + 4, fixture.Entry(411).snes_address);
  });
}

TEST(LyraLayoutDescriptorTest,
     Revision4AuthoringDamagedMagicRemainsAttributedAfterReorder) {
  for (uint16_t capacity : {160, 192}) {
    NativeDirectoryFixture fixture(capacity);
    fixture.UpgradeToRevision4();
    fixture.AddAuthoringMetadata();
    std::reverse(fixture.rows.entries.begin(), fixture.rows.entries.end());
    fixture.Seal();
    const auto ok =
        rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
    ASSERT_EQ(ok.presence, rom::LyraLayoutPresence::kValid) << ok.error;
    fixture.bytes[0x147000] = 'X';
    const auto bad =
        rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
    EXPECT_EQ(bad.presence, rom::LyraLayoutPresence::kInvalid);
  }
}

TEST(LyraLayoutDescriptorTest,
     Revision4PropertySealRejectsAppearanceEditOnRev3) {
  NativeDirectoryFixture fixture;
  std::vector<uint8_t> pal(256, 0);
  const std::vector<rom::NativeOverworldPropertyEdit> edits = {
      {410, 0xA0, {3}}, {411, 0xBF, pal}};
  EXPECT_FALSE(
      rom::SealNativeOverworldTerrain(fixture.bytes, fixture.bytes, edits)
          .ok());
}

TEST(LyraLayoutDescriptorTest,
     Revision4SourceChangesRequireExplicitPropertyEdits) {
  NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  auto candidate = fixture.bytes;
  candidate[fixture.Entry(411).pc_address + 2] = 1;
  EXPECT_FALSE(rom::SealNativeOverworldTerrain(fixture.bytes, candidate).ok());
  candidate = fixture.bytes;
  candidate[fixture.Entry(410).pc_address + 0xA0] = 1;
  EXPECT_FALSE(rom::SealNativeOverworldTerrain(fixture.bytes, candidate).ok());
}

TEST(LyraLayoutDescriptorTest, Revision4AppearanceRecordSealAndPaletteWords) {
  NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  const auto original = fixture.bytes;
  std::vector<uint8_t> pal(256);
  pal[2] = 0x34;
  pal[3] = 0x12;
  const std::vector<rom::NativeOverworldPropertyEdit> edits = {
      {410, 0xA0, {3}},
      {411, 0xBF, std::move(pal)},
  };
  auto saved = rom::SealNativeOverworldTerrain(original, original, edits);
  ASSERT_TRUE(saved.ok()) << saved.status();
  const size_t f = fixture.Entry(410).pc_address + 0xA0;
  EXPECT_EQ((*saved)[f], 3);
  EXPECT_EQ((*saved)[fixture.Entry(411).pc_address + (0xBF - 0x80) * 256 + 2],
            0x34);
  gfx::SnesPalette palette(std::vector<uint16_t>(256, 0));
  std::array<uint16_t, 128> words{};
  const uint8_t* row =
      saved->data() + fixture.Entry(411).pc_address + (0xBF - 0x80) * 256;
  for (size_t i = 0; i < 128; ++i)
    words[i] = static_cast<uint16_t>(row[i * 2] | (row[i * 2 + 1] << 8));
  ASSERT_TRUE(zelda3::ApplyLyraBackgroundPaletteWords128(palette, words).ok());
}

TEST(LyraLayoutDescriptorTest, NativePropertyCapabilityKeepsPublicationGuards) {
  NativeDirectoryFixture fixture;
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  const std::vector<rom::NativeOverworldPropertyEdit> edits = {{2, 0xBF, {5}}};
  const auto original = loaded.vector();
  {
    ScopedRomReadOnly read_only(loaded);
    EXPECT_FALSE(
        loaded.CommitNativeTerrainImage(original, original, edits).ok());
  }
  {
    rom::WriteFence fence;
    const auto& table = fixture.Entry(2);
    ASSERT_TRUE(fence
                    .Allow(table.pc_address, table.pc_address + table.count,
                           "property bytes without CRC grant")
                    .ok());
    rom::ScopedWriteFence scope(&loaded, &fence);
    EXPECT_FALSE(
        loaded.CommitNativeTerrainImage(original, original, edits).ok());
  }
  EXPECT_EQ(loaded.vector(), original);
  EXPECT_FALSE(loaded.dirty());
  for (auto edit :
       std::vector<rom::NativeOverworldPropertyEdit>{{7, 0xBF, {0xBE}},
                                                     {29, 0xBF, {0}},
                                                     {16, 0xBF, {0, 0}},
                                                     {24, 0x7F, {1}},
                                                     {2, 192, {1}},
                                                     {2, 0xBF, {1, 2}}}) {
    EXPECT_FALSE(
        rom::SealNativeOverworldTerrain(original, original, std::span(&edit, 1))
            .ok());
  }
  const std::vector<rom::NativeOverworldPropertyEdit> duplicates = {
      {2, 0xBF, {1}}, {2, 0xBF, {2}}};
  EXPECT_FALSE(
      rom::SealNativeOverworldTerrain(original, original, duplicates).ok());
  auto unowned = original;
  unowned[fixture.Entry(2).pc_address + 0xBF] = 5;
  EXPECT_FALSE(rom::SealNativeOverworldTerrain(original, unowned, edits).ok());
  ASSERT_TRUE(loaded.CommitNativeTerrainImage(original, original, edits).ok());
  EXPECT_TRUE(loaded.dirty());
  const auto committed = loaded.vector();
  EXPECT_FALSE(loaded.CommitNativeTerrainImage(original, original, edits).ok());
  EXPECT_EQ(loaded.vector(), committed);
}

TEST(LyraLayoutDescriptorTest, NativeMosaicTailWriteSealsWithoutZsPoolAlias) {
  NativeDirectoryFixture fixture;
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  const auto original = loaded.vector();
  const std::vector<rom::NativeOverworldPropertyEdit> edits = {
      {3, 0xB0, {0x09}}};
  auto sealed = rom::SealNativeOverworldTerrain(original, original, edits);
  ASSERT_TRUE(sealed.ok()) << sealed.status();
  const auto& mosaic = fixture.Entry(3);
  EXPECT_EQ((*sealed)[mosaic.pc_address + 0xB0], 0x09);
  // Tail maps must not poke the ZS pool animated/mosaic collision zone.
  EXPECT_EQ((*sealed)[0x140200 + 0xB0], original[0x140200 + 0xB0]);
  EXPECT_EQ(rom::InspectLyraLayout(sealed->data(), sealed->size()).presence,
            rom::LyraLayoutPresence::kValid);
}

TEST(LyraLayoutDescriptorTest, NativeMosaicLightWorldWriteMirrorsZsPool) {
  NativeDirectoryFixture fixture;
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  const auto original = loaded.vector();
  constexpr uint16_t kMap = 0x42;
  const std::vector<rom::NativeOverworldPropertyEdit> edits = {
      {3, kMap, {0x08}}};
  auto sealed = rom::SealNativeOverworldTerrain(original, original, edits);
  ASSERT_TRUE(sealed.ok()) << sealed.status();
  const auto& mosaic = fixture.Entry(3);
  EXPECT_NE(mosaic.pc_address, 0x140200u);
  EXPECT_EQ((*sealed)[mosaic.pc_address + kMap], 0x08);
  EXPECT_EQ((*sealed)[0x140200 + kMap], 0x08);
  EXPECT_NE((*sealed)[0x140200 + kMap], original[0x140200 + kMap]);
  EXPECT_EQ(rom::InspectLyraLayout(sealed->data(), sealed->size()).presence,
            rom::LyraLayoutPresence::kValid);
}

TEST(LyraLayoutDescriptorTest, NativePropertyTailCannotAliasNativePrefix) {
  NativeDirectoryFixture fixture;
  auto& palette = fixture.Entry(2);
  palette.pc_address = 0x140160;
  palette.snes_address = NativeDirectoryFixture::Snes(palette.pc_address);
  fixture.Seal();
  const auto layout =
      rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  const auto original = loaded.vector();
  const std::vector<rom::NativeOverworldPropertyEdit> edits = {{2, 0xA0, {5}}};
  EXPECT_FALSE(loaded.CommitNativeTerrainImage(original, original, edits).ok());
  EXPECT_EQ(loaded.vector(), original);
  EXPECT_FALSE(loaded.dirty());
  EXPECT_EQ(loaded.vector()[0x140200], original[0x140200]);
}

TEST(LyraLayoutDescriptorTest, NativePropertyPhaseAliasesCannotHideWrites) {
  NativeDirectoryFixture fixture;
  auto& packed = fixture.Entry(28);
  packed.pc_address = 0x140170;
  packed.snes_address = NativeDirectoryFixture::Snes(packed.pc_address);
  fixture.Seal();
  ASSERT_EQ(rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
                .presence,
            rom::LyraLayoutPresence::kValid);
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  const auto original = loaded.vector();
  std::vector<rom::NativeOverworldPropertyEdit> edits = {
      {32, 0x90, {7}}, {33, 0x90, {7}}, {34, 0x90, {7}}, {35, 0x90, {7}}};
  EXPECT_FALSE(loaded.CommitNativeTerrainImage(original, original, edits).ok());
  // The packed row is explicit, so it cannot bypass the same ownership check.
  edits.push_back({28, 0x90, {7}});
  EXPECT_FALSE(loaded.CommitNativeTerrainImage(original, original, edits).ok());
  EXPECT_EQ(loaded.vector(), original);
  EXPECT_FALSE(loaded.dirty());
}

TEST(LyraLayoutDescriptorTest,
     NativeDirectoryKeepsAttributionAndCrcFailuresDistinct) {
  NativeDirectoryFixture fixture;
  const auto baseline = fixture.bytes;
  fixture.bytes[fixture.Entry(300).pc_address] ^= 1;
  EXPECT_EQ(
      rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size()).error,
      "Native special-overworld data CRC mismatch");
  fixture.bytes = baseline;
  fixture.bytes[0x147000] = 'X';
  EXPECT_EQ(rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
                .presence,
            rom::LyraLayoutPresence::kInvalid);
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(baseline).ok());
  std::fill_n(loaded.mutable_vector().begin() + 0x147000, 1024, 0);
  EXPECT_EQ(loaded.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kInvalid);
  EXPECT_FALSE(loaded.CheckLayoutWritable().ok());
}

TEST(LyraLayoutDescriptorTest,
     NativeDirectoryReorderedDamagedMagicRefusesFreshLoadWrites) {
  for (uint16_t capacity : {160, 192}) {
    NativeDirectoryFixture fixture(capacity);
    std::reverse(fixture.rows.entries.begin(), fixture.rows.entries.end());
    fixture.Seal();
    fixture.bytes[0x147000] = 'X';
    EXPECT_EQ(rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
                  .presence,
              rom::LyraLayoutPresence::kInvalid);
    Rom loaded;
    ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
    const auto before = loaded.vector();
    EXPECT_EQ(loaded.InspectLyraLayout().presence,
              rom::LyraLayoutPresence::kInvalid);
    EXPECT_FALSE(loaded.CheckLayoutWritable().ok());
    EXPECT_FALSE(loaded.WriteByte(0x100, 1).ok());
    EXPECT_FALSE(loaded.WriteWord(0x100, 1).ok());
    EXPECT_EQ(loaded.vector(), before);
    EXPECT_FALSE(loaded.dirty());
  }
}

TEST(LyraLayoutDescriptorTest, NativeDirectoryReaderInstructionFitsTheCpuBank) {
  for (uint32_t site : {0x03FFFC, 0x03FFFE, 0x03FFFF}) {
    SCOPED_TRACE(site);
    NativeDirectoryFixture fixture;
    const size_t actor = fixture.Entry(301).pc_address + 4 * 16;
    Put32(&fixture.bytes, actor, site);
    const size_t pc = (site >> 16) * 0x8000 + (site & 0x7FFF);
    std::copy_n(fixture.bytes.begin() + actor + 12, 4,
                fixture.bytes.begin() + pc);
    fixture.Seal();
    const auto layout =
        rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
    if (site == 0x03FFFC) {
      EXPECT_EQ(layout.presence, rom::LyraLayoutPresence::kValid)
          << layout.error;
    } else {
      EXPECT_EQ(layout.presence, rom::LyraLayoutPresence::kInvalid);
      EXPECT_EQ(layout.error,
                "Native special-overworld reader binding invalid");
    }
  }
}

TEST(LyraLayoutDescriptorTest,
     NativeDirectoryAcceptsFeFfPoolsWithoutAcceptingWram) {
  NativeDirectoryFixture fixture;
  fixture.bytes.resize(0x400000);
  std::copy_n(fixture.bytes.begin() + 0x240000, 0x8000,
              fixture.bytes.begin() + 0x3F0000);
  for (uint16_t id : {210, 211}) {
    auto& entry = fixture.Entry(id);
    entry.pc_address = id == 210 ? 0x3F0000 : 0x3F8000;
    entry.snes_address = NativeDirectoryFixture::Snes(entry.pc_address);
  }
  for (uint16_t id : {20, 21}) {
    for (size_t map = 0; map < 192; ++map) {
      const size_t at = fixture.Entry(id).pc_address + map * 3;
      if (fixture.bytes[at + 2] == 0x48)
        fixture.bytes[at + 2] = 0xFE;
    }
  }
  fixture.bytes[0x3F8000] = 0xE4;
  fixture.bytes[0x3F8001] = 0xFF;
  fixture.bytes[0x3F8002] = 0;
  fixture.bytes[0x3F8003] = 0xFF;
  const size_t bf_high = fixture.Entry(20).pc_address + 0xBF * 3;
  fixture.Long(bf_high, 0xFF8000);
  fixture.Seal();
  const auto layout =
      rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  const auto bf = rom::LyraMapTile32(layout, fixture.bytes.data(),
                                     fixture.bytes.size(), 0xBF);
  ASSERT_TRUE(bf.has_value());
  EXPECT_EQ((*bf)[0], 0x56);
  const auto a0 = rom::LyraMapTile32(layout, fixture.bytes.data(),
                                     fixture.bytes.size(), 0xA0);
  ASSERT_TRUE(a0.has_value());
  EXPECT_EQ((*a0)[0], 0x1234);
  fixture.bytes[bf_high + 2] = 0x7F;
  Reseal(&fixture.bytes, fixture.rows);
  EXPECT_EQ(rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
                .presence,
            rom::LyraLayoutPresence::kInvalid);
}

TEST(LyraLayoutDescriptorTest, NativeMapOwnsLayoutAndUsesAbsolutePhaseRecords) {
  NativeDirectoryFixture fixture;
  constexpr size_t parent = 0xB6;
  for (size_t map : {0xB6, 0xB7, 0xBE, 0xBF}) {
    fixture.bytes[fixture.Entry(7).pc_address + map] = parent;
    fixture.bytes[fixture.Entry(30).pc_address + map] = 1;
  }
  fixture.bytes[fixture.Entry(26).pc_address + parent] = 3;
  fixture.bytes[fixture.Entry(27).pc_address + parent] = 9;
  fixture.Word(fixture.Entry(19).pc_address + parent * 2, 0x1234);
  fixture.Word(fixture.Entry(19).pc_address + 0xBF * 2, 0x5678);
  fixture.Word(fixture.Entry(1).pc_address + parent * 2, 0x1111);
  fixture.Word(fixture.Entry(1).pc_address + 0xBF * 2, 0x2222);
  fixture.bytes[fixture.Entry(2).pc_address + parent] = 1;
  fixture.bytes[fixture.Entry(2).pc_address + 0xBF] = 2;
  fixture.bytes[fixture.Entry(3).pc_address + parent] = 0;
  fixture.bytes[fixture.Entry(3).pc_address + 0xBF] = 0x0F;
  fixture.bytes[fixture.Entry(4).pc_address + parent] = 3;
  fixture.bytes[fixture.Entry(4).pc_address + 0xBF] = 4;
  fixture.Word(fixture.Entry(5).pc_address + parent * 2, 0x95);
  fixture.Word(fixture.Entry(5).pc_address + 0xBF * 2, 0x9D);
  fixture.bytes[fixture.Entry(6).pc_address + parent * 8] = 5;
  fixture.bytes[fixture.Entry(6).pc_address + 0xBF * 8] = 6;
  for (int phase = 0; phase < 3; ++phase) {
    constexpr std::array<uint16_t, 3> gfx = {24, 36, 39};
    constexpr std::array<uint16_t, 3> palettes = {25, 37, 38};
    fixture.bytes[fixture.Entry(gfx[phase]).pc_address + parent] = 11 + phase;
    fixture.bytes[fixture.Entry(palettes[phase]).pc_address + parent] =
        21 + phase;
  }
  for (int phase = 0; phase < 4; ++phase)
    fixture.bytes[fixture.Entry(32 + phase).pc_address + parent] = 31 + phase;
  fixture.Seal();
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  auto owner = std::make_shared<const rom::LyraLayoutInspection>(
      loaded.InspectLyraLayout());
  ASSERT_EQ(owner->presence, rom::LyraLayoutPresence::kValid) << owner->error;
  std::weak_ptr<const rom::LyraLayoutInspection> weak = owner;
  {
    auto map =
        zelda3::OverworldMap::CreateFromLayout(0xBF, &loaded, nullptr, owner);
    ASSERT_TRUE(map.ok()) << map.status();
    owner.reset();
    EXPECT_FALSE(weak.expired());
    EXPECT_EQ(map->parent(), parent);
    EXPECT_EQ(map->area_graphics(), 9);
    EXPECT_EQ(map->message_id(), 0x5678);
    EXPECT_EQ(map->area_specific_bg_color(), 0x2222);
    EXPECT_EQ(map->main_palette(), 2);
    EXPECT_EQ(map->animated_gfx(), 4);
    EXPECT_EQ(map->subscreen_overlay(), 0x9D);
    EXPECT_EQ(map->custom_tileset(0), 6);
    EXPECT_TRUE(std::all_of(map->mosaic_expanded().begin(),
                            map->mosaic_expanded().end(),
                            [](bool set) { return set; }));
    EXPECT_EQ(map->area_render_properties().area_specific_bg_color, 0x1111);
    EXPECT_EQ(map->render_main_palette(), 1);
    EXPECT_EQ(map->area_render_properties().animated_gfx, 3);
    EXPECT_EQ(map->render_subscreen_overlay(), 0x95);
    EXPECT_EQ(map->area_render_properties().custom_gfx_ids[0], 5);
    for (int phase = 0; phase < 3; ++phase) {
      EXPECT_EQ(map->sprite_graphics(phase), 11 + phase);
      EXPECT_EQ(map->sprite_palette(phase), 21 + phase);
    }
    for (int phase = 0; phase < 4; ++phase)
      EXPECT_EQ(map->area_music(phase), 31 + phase);
  }
  EXPECT_TRUE(weak.expired());
}

TEST(LyraLayoutDescriptorTest,
     NativeTailActorPhasesUseDeclaredBankAndKeepFlags) {
  NativeDirectoryFixture fixture;
  for (int phase = 0; phase < 3; ++phase) {
    const size_t at = fixture.Entry(100).pc_address + 4 + phase * 4;
    fixture.bytes[at] = 0x81 + phase;
    fixture.bytes[at + 1] = 0xC2 + phase;
    fixture.bytes[at + 2] = 0xA0 + phase;
    fixture.bytes[at + 3] = 0xFF;
    fixture.Word(fixture.Entry(16 + phase).pc_address + 0xBF * 2,
                 0x8004 + phase * 4);
  }
  fixture.Seal();
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  const auto layout = loaded.InspectLyraLayout();
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  for (int phase = 0; phase < 3; ++phase) {
    auto list = zelda3::ReadOverworldSpriteList(loaded, layout, phase, 0xBF);
    ASSERT_TRUE(list.ok()) << list.status();
    EXPECT_EQ(*list,
              (std::vector<uint8_t>{static_cast<uint8_t>(0x81 + phase),
                                    static_cast<uint8_t>(0xC2 + phase),
                                    static_cast<uint8_t>(0xA0 + phase), 0xFF}));
  }
  EXPECT_FALSE(zelda3::ReadOverworldSpriteList(loaded, layout, 3, 0xBF).ok());
  EXPECT_FALSE(zelda3::ReadOverworldSpriteList(loaded, layout, 0, 0xC0).ok());
  EXPECT_EQ(loaded.vector(), fixture.bytes);
  loaded.mutable_vector().resize(0x250000);
  EXPECT_FALSE(zelda3::ReadOverworldSpriteList(loaded, layout, 0, 0xBF).ok());
}

TEST(LyraLayoutDescriptorTest,
     NativeItemListsFollowAbsolutePointersAndBankLimits) {
  NativeDirectoryFixture fixture;
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  for (size_t map = 0; map < 192; ++map)
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0xC2F9);
  fixture.Word(0xDC2F9, 0xFFFF);
  fixture.Word(fixture.Entry(23).pc_address + 0xBF * 2, 0xC300);
  fixture.Word(0xDC300, 2 * (3 + 2 * 64));
  fixture.bytes[0xDC302] = 0x42;
  fixture.Word(0xDC303, 0xFFFF);
  fixture.Seal();
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  const auto layout = std::make_shared<const rom::LyraLayoutInspection>(
      loaded.InspectLyraLayout());
  ASSERT_EQ(layout->presence, rom::LyraLayoutPresence::kValid) << layout->error;
  std::vector<zelda3::OverworldMap> maps;
  for (int map = 0; map < 192; ++map) {
    auto m =
        zelda3::OverworldMap::CreateFromLayout(map, &loaded, nullptr, layout);
    ASSERT_TRUE(m.ok()) << m.status();
    maps.push_back(std::move(*m));
  }
  auto items = zelda3::LoadItems(&loaded, maps, layout.get());
  ASSERT_TRUE(items.ok()) << items.status();
  ASSERT_EQ(items->size(), 1);
  EXPECT_EQ(items->at(0).room_map_id_, 0xBF);
  EXPECT_EQ(items->at(0).id_, 0x42);
  EXPECT_EQ(items->at(0).game_x_, 3);
  EXPECT_EQ(items->at(0).game_y_, 2);
  EXPECT_EQ(loaded.vector(), fixture.bytes);
  const size_t pointer = fixture.Entry(23).pc_address + 0xBF * 2;
  loaded.mutable_vector()[pointer] = 0xFF;
  loaded.mutable_vector()[pointer + 1] = 0xFF;
  EXPECT_FALSE(zelda3::LoadItems(&loaded, maps, layout.get()).ok());
}

TEST(LyraLayoutDescriptorTest,
     NativeNormalLoadUsesDeclaredDictionariesAndAllPages) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for normal-model native fixture";
  Rom original;
  ASSERT_TRUE(original.LoadFromData(ReadBytes(path)).ok());
  zelda3::GameData original_data;
  ASSERT_TRUE(zelda3::LoadGameData(original, original_data).ok());
  auto reference =
      std::make_unique<zelda3::Overworld>(&original, &original_data);
  ASSERT_TRUE(reference->Load(&original).ok());
  const auto source_before = original.vector();
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(original, *reference);
    if (capacity == 192) {
      fixture.bytes[fixture.Entry(7).pc_address + 0xBF] = 0xB7;
      fixture.bytes[fixture.Entry(30).pc_address + 0xB7] = 3;
      fixture.bytes[fixture.Entry(30).pc_address + 0xBF] = 3;
      fixture.Word(fixture.Entry(1).pc_address + 0xB7 * 2, 0x5678);
      fixture.Word(fixture.Entry(1).pc_address + 0xBF * 2, 0x1234);
      fixture.Word(fixture.Entry(19).pc_address + 0xB7 * 2, 0xFEED);
      fixture.Word(fixture.Entry(19).pc_address + 0xBF * 2, 0xBEEF);
      fixture.Seal();
    }
    Rom loaded;
    ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
    const auto layout = loaded.InspectLyraLayout();
    ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
    zelda3::GameData data;
    ASSERT_TRUE(zelda3::LoadGameData(loaded, data).ok());
    auto world = std::make_unique<zelda3::Overworld>(&loaded, &data);
    const auto status = world->Load(&loaded);
    ASSERT_TRUE(status.ok()) << status;
    EXPECT_FALSE(world->is_lyra_preview());
    EXPECT_EQ(world->materialized_map_count(), capacity);
    EXPECT_EQ(world->inspected_map_count(), capacity);
    ASSERT_EQ(world->tiles32_unique().size(),
              reference->tiles32_unique().size());
    EXPECT_EQ(world->tiles32_unique()[0].tile0_,
              reference->tiles32_unique()[0].tile0_);
    EXPECT_EQ(world->tiles16(), reference->tiles16());
    for (int map = 0; map < 160; ++map) {
      EXPECT_EQ(world->overworld_map(map)->message_id(),
                reference->overworld_map(map)->message_id());
      EXPECT_EQ(world->overworld_map(map)->area_specific_bg_color(),
                reference->overworld_map(map)->area_specific_bg_color());
      const int kind = map < 0x40 ? 0 : map < 0x80 ? 1 : 2;
      const auto& actual = world->GetMapTiles(kind);
      const auto& expected = reference->GetMapTiles(kind);
      const int x = map % 8 * 32, y = (map % 64) / 8 * 32;
      for (int dx = 0; dx < 32; ++dx)
        for (int dy = 0; dy < 32; ++dy)
          ASSERT_EQ(actual[x + dx][y + dy], expected[x + dx][y + dy]);
    }
    if (capacity == 192) {
      const auto special_before = world->GetMapTiles(2);
      ASSERT_TRUE(world->EnsureMapBuilt(0xBF).ok());
      EXPECT_EQ(world->GetMapTiles(2), special_before);
      EXPECT_FALSE(world->overworld_map(0xBF)->bitmap_data().empty());
      EXPECT_EQ(world->overworld_map(0xBF)->message_id(), 0xBEEF);
      EXPECT_EQ(world->overworld_map(0xBF)->area_specific_bg_color(), 0x1234);
      EXPECT_EQ(world->overworld_map(0xBF)
                    ->area_render_properties()
                    .area_specific_bg_color,
                0x5678);
      const auto& tile = reference->tiles32_unique()[0x56];
      EXPECT_EQ(world->GetMapTiles(2)[7 * 32][7 * 32], tile.tile0_);
      EXPECT_FALSE(world->overworld_map(0xC0));
    } else {
      EXPECT_FALSE(world->EnsureMapBuilt(0xA0).ok());
    }
    EXPECT_EQ(loaded.vector(), fixture.bytes);
    ASSERT_TRUE(world->Load(&loaded).ok());
    EXPECT_EQ(world->materialized_map_count(), capacity);
    if (capacity == 192) {
      EXPECT_EQ(world->overworld_map(0xBF)->message_id(), 0xBEEF);
      EXPECT_EQ(world->overworld_map(0xBF)->area_specific_bg_color(), 0x1234);
    }
    EXPECT_EQ(loaded.vector(), fixture.bytes);
  }
  EXPECT_EQ(original.vector(), source_before);
}

}  // namespace
}  // namespace yaze
