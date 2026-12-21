#include "unit/rom/expanded_overworld_layout_descriptor_test_support.h"

namespace yaze {
namespace {

using namespace expanded_overworld_layout_test_support;

TEST_F(NativeSpecialOverworldEditorTest, PageTile16SavedProjectPreflight) {
  const char* path = std::getenv("YAZE_TEST_PAGE16_PROJECT");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_PAGE16_PROJECT to an opted-in project copy";
  project::YazeProject descriptor;
  ASSERT_TRUE(descriptor.Open(path).ok());
  ASSERT_TRUE(descriptor.experimental_page_tile16);
  ASSERT_EQ(descriptor.rom_metadata.write_policy,
            project::RomWritePolicy::kReadOnly);
  const auto rom_path = descriptor.GetAbsolutePath(descriptor.rom_filename);
  const auto project_before = ReadBytes(path);
  const auto rom_before = ReadBytes(rom_path);
  const auto open = [&](const std::string& target) {
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    const auto opened = manager->OpenRomOrProject(target);
    EXPECT_TRUE(opened.ok()) << opened;
    return manager;
  };
  {
    auto manager = open(path);
    auto* rom = manager->GetCurrentRom();
    ASSERT_NE(rom, nullptr);
    ASSERT_TRUE(rom->experimental_page_tile16());
    const auto layout = rom->InspectLyraLayout();
    ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
    EXPECT_EQ(layout.revision, 5);
    const auto assets =
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld);
    ASSERT_TRUE(assets.ok()) << assets;
    auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    ASSERT_NE(editor, nullptr);
    EXPECT_TRUE(editor->overworld().is_loaded());
  }
  {
    auto manager = open(rom_path);
    ASSERT_NE(manager->GetCurrentRom(), nullptr);
    EXPECT_FALSE(manager->GetCurrentRom()->experimental_page_tile16());
    EXPECT_EQ(manager->GetCurrentRom()->InspectLyraLayout().presence,
              rom::LyraLayoutPresence::kInvalid);
  }
  EXPECT_EQ(ReadBytes(path), project_before);
  EXPECT_EQ(ReadBytes(rom_path), rom_before);
}

TEST(LyraLayoutDescriptorTest,
     NativeSaveRefusalNamesChangedGroupAndFirstMapId) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  auto& save = core::FeatureFlags::get().overworld;
  save.kSaveOverworldMaps = false;
  save.kSaveOverworldSprites = false;
  save.kSaveOverworldProperties = true;
  save.kSaveOverworldEntrances = false;
  save.kSaveOverworldExits = false;
  save.kSaveOverworldItems = true;

  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  // Make $00/$01/$08/$09 a valid 2x2 LargeArea (all four siblings must share
  // parent $00 and LargeArea size).
  for (int map : {0x00, 0x01, 0x08, 0x09}) {
    fixture.bytes[fixture.Entry(7).pc_address + map] = 0x00;
    fixture.bytes[fixture.Entry(30).pc_address + map] =
        static_cast<uint8_t>(zelda3::AreaSizeEnum::LargeArea);
  }

  // Give map $03 a distinct Tile32 ($0004) -> Tile16 ($0001) -> Tile8 ($002A)
  // so mutating tile type $2A pinpoints map $03.
  const size_t kMap03LowStream = 0x240100;
  fixture.bytes[kMap03LowStream] = 0xE4;
  fixture.bytes[kMap03LowStream + 1] = 0xFF;
  fixture.bytes[kMap03LowStream + 2] = 0x04;
  fixture.bytes[kMap03LowStream + 3] = 0xFF;
  fixture.Long(fixture.Entry(21).pc_address + 0x03 * 3,
               NativeDirectoryFixture::Snes(kMap03LowStream));
  fixture.bytes[fixture.Entry(401).pc_address + 6] = 0x01;
  fixture.Word(fixture.Entry(400).pc_address + 1 * 8, 0x002A);
  fixture.Seal();

  Rom image;
  ASSERT_TRUE(image.LoadFromData(fixture.bytes).ok());
  auto world = std::make_unique<zelda3::Overworld>(&image);
  const auto loaded = world->Load(&image);
  ASSERT_TRUE(loaded.ok()) << loaded;

  // 1. Tile type mutations identify "tile types" and map $03.
  {
    auto* types = world->mutable_all_tiles_types();
    const uint8_t prev = (*types)[0x2A];
    (*types)[0x2A] = static_cast<uint8_t>(prev ^ 0x01);
    const absl::Status tile_refusal = world->SaveNativeTerrain();
    EXPECT_EQ(tile_refusal.code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_NE(std::string(tile_refusal.message()).find("tile types"),
              std::string::npos)
        << tile_refusal;
    EXPECT_NE(std::string(tile_refusal.message()).find("map $03"),
              std::string::npos)
        << tile_refusal;
    (*types)[0x2A] = prev;
  }

  // 2. Child-map inherited property mutations identify "child-map properties"
  // and child map $01.
  {
    auto* child = world->mutable_overworld_map(0x01);
    ASSERT_NE(child, nullptr);
    const uint8_t prev_gfx = child->area_graphics();
    child->set_area_graphics(static_cast<uint8_t>(prev_gfx + 1));
    const absl::Status child_refusal = world->SaveNativeTerrain();
    EXPECT_EQ(child_refusal.code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_NE(std::string(child_refusal.message()).find("child-map properties"),
              std::string::npos)
        << child_refusal;
    EXPECT_NE(std::string(child_refusal.message()).find("map $01"),
              std::string::npos)
        << child_refusal;
    child->set_area_graphics(prev_gfx);
  }

  // Reverted baseline saves cleanly as control.
  EXPECT_TRUE(world->SaveNativeTerrain().ok());

  // 3. Secret item edits on both standard ($28) and tail ($AB) maps now
  // publish natively without refusal.
  {
    auto* items = world->mutable_all_items();
    items->emplace_back(/*id=*/0x01, /*room_map_id=*/0x28, /*x=*/16, /*y=*/2576,
                        /*bg2=*/false);
    items->emplace_back(/*id=*/0x02, /*room_map_id=*/0xAB, /*x=*/1568,
                        /*y=*/2592, /*bg2=*/false);
    const absl::Status item_save = world->SaveNativeTerrain();
    EXPECT_TRUE(item_save.ok()) << item_save;
    world->CommitSavedMapTiles();
    EXPECT_FALSE(world->HasPendingNativeItemChanges());
  }
}

namespace {

uint16_t EncodeItemPos(int game_x, int game_y) {
  return static_cast<uint16_t>(((game_y << 6) | game_x) << 1);
}

uint16_t ReadWordAt(const std::vector<uint8_t>& bytes, size_t pc) {
  return static_cast<uint16_t>(bytes[pc] | (bytes[pc + 1] << 8));
}

uint16_t EncodeBank1BWordAt(size_t pc) {
  return static_cast<uint16_t>(0x8000u | ((pc - 0x0D8000u) & 0x7FFFu));
}

struct SeededNativeItemSpec {
  int game_x;
  int game_y;
  uint8_t item_id;
};

void SeedNativeItemsRegion(
    NativeDirectoryFixture* fixture,
    const std::map<uint16_t, std::vector<SeededNativeItemSpec>>& streams) {
  constexpr size_t kBegin = 0x0DC2F9;
  constexpr size_t kEnd = 0x0DC89C;
  fixture->bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  std::fill(fixture->bytes.begin() + kBegin, fixture->bytes.begin() + kEnd,
            0xFF);
  const size_t capacity = fixture->Entry(23).count;
  std::vector<size_t> map_pc(capacity, 0);
  size_t cursor = kBegin;
  std::optional<size_t> shared_empty_pc;

  for (const auto& [map_id, list] : streams) {
    if (list.empty() || map_id >= capacity) {
      continue;
    }
    const size_t needed = list.size() * 3 + 2;
    ASSERT_LE(cursor + needed, kEnd);
    map_pc[map_id] = cursor;
    for (const auto& rec : list) {
      const uint16_t pos = EncodeItemPos(rec.game_x, rec.game_y);
      fixture->bytes[cursor++] = static_cast<uint8_t>(pos & 0xFF);
      fixture->bytes[cursor++] = static_cast<uint8_t>((pos >> 8) & 0x1F);
      fixture->bytes[cursor++] = rec.item_id;
    }
    fixture->bytes[cursor++] = 0xFF;
    fixture->bytes[cursor++] = 0xFF;
    shared_empty_pc = cursor - 2;
  }
  if (!shared_empty_pc.has_value()) {
    fixture->bytes[cursor++] = 0xFF;
    fixture->bytes[cursor++] = 0xFF;
    shared_empty_pc = kBegin;
  }
  for (size_t map = 0; map < capacity; ++map) {
    const size_t pc = map_pc[map] != 0 ? map_pc[map] : *shared_empty_pc;
    const uint16_t word = EncodeBank1BWordAt(pc);
    fixture->Word(fixture->Entry(23).pc_address + map * 2, word);
    fixture->Word(fixture->Entry(22).pc_address + map * 2, 0x0000);
    if (map < 160) {
      fixture->Word(zelda3::kOverworldItemsPointersNew + map * 2, word);
      fixture->Word(zelda3::kOverworldBombDoorItemLocationsNew + map * 2,
                    0x0000);
    }
  }
  for (const auto& [map_id, list] : streams) {
    if (map_id >= capacity) {
      continue;
    }
    for (const auto& rec : list) {
      if (rec.item_id == 0x86) {
        const uint16_t pos = EncodeItemPos(rec.game_x, rec.game_y);
        fixture->Word(fixture->Entry(22).pc_address + map_id * 2, pos);
        if (map_id < 160) {
          fixture->Word(zelda3::kOverworldBombDoorItemLocationsNew + map_id * 2,
                        pos);
        }
      }
    }
  }
}

void ConfigureMultiScreenNativeFixture(NativeDirectoryFixture* fixture) {
  // Mark ROM header country byte as US ($01) so headless EditorManager tests
  // satisfy US palette carrier checks on save.
  fixture->bytes[0x7FD9] = 0x01;
  // $00/$01/$08/$09 form a 2x2 LargeArea with parent $00.
  for (int map : {0x00, 0x01, 0x08, 0x09}) {
    fixture->bytes[fixture->Entry(7).pc_address + map] = 0x00;
    fixture->bytes[fixture->Entry(30).pc_address + map] =
        static_cast<uint8_t>(zelda3::AreaSizeEnum::LargeArea);
  }
  // $A0/$A1 form a tail WideArea with parent $A0.
  for (int map : {0xA0, 0xA1}) {
    fixture->bytes[fixture->Entry(7).pc_address + map] = 0xA0;
    fixture->bytes[fixture->Entry(30).pc_address + map] =
        static_cast<uint8_t>(zelda3::AreaSizeEnum::WideArea);
  }
}

}  // namespace

TEST(LyraLayoutDescriptorTest,
     NativeItemsRoundTripAcrossWorldsMultiScreenAreasTailAndBombDoors) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  auto& save = core::FeatureFlags::get().overworld;
  save.kSaveOverworldMaps = false;
  save.kSaveOverworldSprites = false;
  save.kSaveOverworldProperties = false;
  save.kSaveOverworldEntrances = false;
  save.kSaveOverworldExits = false;
  save.kSaveOverworldItems = true;

  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  ConfigureMultiScreenNativeFixture(&fixture);
  SeedNativeItemsRegion(&fixture, {
                                      {0x00, {{4, 4, 0x01}, {10, 12, 0x05}}},
                                      {0x02, {{8, 9, 0x07}}},
                                  });
  // Keep child page $01's raw unused pointer slot at 0x0000 so the writer
  // proves child-page tolerance and leaves $01/$00 mirror words untouched.
  fixture.Word(fixture.Entry(23).pc_address + 0x01 * 2, 0x0000);
  fixture.Word(zelda3::kOverworldItemsPointersNew + 0x01 * 2, 0x0000);
  fixture.Seal();

  Rom image;
  ASSERT_TRUE(image.LoadFromData(fixture.bytes).ok());
  const std::vector<uint8_t> map00_01_mirror_before(
      image.vector().begin() + zelda3::kOverworldItemsPointersNew,
      image.vector().begin() + zelda3::kOverworldItemsPointersNew + 4);

  zelda3::Overworld world(&image);
  ASSERT_TRUE(world.Load(&image).ok());
  ASSERT_EQ(world.all_items().size(), 3u);
  EXPECT_FALSE(world.HasPendingNativeItemChanges());

  auto* items = world.mutable_all_items();
  // Move $00 item #0 across LargeArea into bottom-right child quadrant $09.
  (*items)[0].x_ = 640;
  (*items)[0].y_ = 672;
  (*items)[0].UpdateMapProperties(0x09, &world);
  EXPECT_EQ((*items)[0].room_map_id_, 0x00);
  EXPECT_EQ((*items)[0].map_id_, 0x00);
  EXPECT_EQ((*items)[0].game_x_, 40);
  EXPECT_EQ((*items)[0].game_y_, 42);

  // Delete $00 item #1 (shrinks $00 in place at 0x0DC2F9).
  (*items)[1].deleted = true;

  // Add items in DW ($40), SW ($80), tail WideArea child $A1 (resolves $A0),
  // tail SmallArea $BF, and 0x86 bomb doors on $28 and tail $AE.
  zelda3::OverworldItem dw_item(0x09, 0x40, 160, 160, false);
  dw_item.UpdateMapProperties(0x40, &world);
  items->push_back(dw_item);

  zelda3::OverworldItem sw_item(0x0A, 0x80, 256, 256, false);
  sw_item.UpdateMapProperties(0x80, &world);
  items->push_back(sw_item);

  zelda3::OverworldItem tail_wide(0x0B, 0xA1, 640, 2208, false);
  tail_wide.UpdateMapProperties(0xA1, &world);
  ASSERT_EQ(tail_wide.room_map_id_, 0xA0);
  ASSERT_EQ(tail_wide.game_x_, 40);
  ASSERT_EQ(tail_wide.game_y_, 10);
  items->push_back(tail_wide);

  zelda3::OverworldItem tail_bf(0x0D, 0xBF, 3968, 3712, false);
  tail_bf.UpdateMapProperties(0xBF, &world);
  ASSERT_EQ(tail_bf.room_map_id_, 0xBF);
  ASSERT_EQ(tail_bf.game_x_, 24);
  ASSERT_EQ(tail_bf.game_y_, 8);
  items->push_back(tail_bf);

  zelda3::OverworldItem bomb_28(0x86, 0x28, 128, 2688, false);
  bomb_28.UpdateMapProperties(0x28, &world);
  ASSERT_EQ(bomb_28.game_x_, 8);
  ASSERT_EQ(bomb_28.game_y_, 8);
  items->push_back(bomb_28);

  zelda3::OverworldItem bomb_ae(0x86, 0xAE, 3200, 2720, false);
  bomb_ae.UpdateMapProperties(0xAE, &world);
  ASSERT_EQ(bomb_ae.game_x_, 8);
  ASSERT_EQ(bomb_ae.game_y_, 10);
  items->push_back(bomb_ae);

  EXPECT_TRUE(world.HasPendingNativeItemChanges());
  const absl::Status saved = world.SaveNativeTerrain();
  ASSERT_TRUE(saved.ok()) << saved;
  world.CommitSavedMapTiles();
  EXPECT_FALSE(world.HasPendingNativeItemChanges());
  // Deleted items must be compacted out after commit.
  EXPECT_EQ(world.all_items().size(), 8u);

  const auto layout = image.InspectLyraLayout();
  EXPECT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  // Minimal-churn Tier 1 kept $00 in-place and left $01 raw slot alone.
  const std::vector<uint8_t> map00_01_mirror_after(
      image.vector().begin() + zelda3::kOverworldItemsPointersNew,
      image.vector().begin() + zelda3::kOverworldItemsPointersNew + 4);
  EXPECT_EQ(map00_01_mirror_after, map00_01_mirror_before);

  for (size_t map = 0; map < 160; ++map) {
    EXPECT_EQ(
        ReadWordAt(image.vector(), fixture.Entry(23).pc_address + map * 2),
        ReadWordAt(image.vector(),
                   zelda3::kOverworldItemsPointersNew + map * 2));
    EXPECT_EQ(
        ReadWordAt(image.vector(), fixture.Entry(22).pc_address + map * 2),
        ReadWordAt(image.vector(),
                   zelda3::kOverworldBombDoorItemLocationsNew + map * 2));
  }
  EXPECT_EQ(ReadWordAt(image.vector(), fixture.Entry(22).pc_address + 0x28 * 2),
            EncodeItemPos(8, 8));
  EXPECT_EQ(ReadWordAt(image.vector(), fixture.Entry(22).pc_address + 0xAE * 2),
            EncodeItemPos(8, 10));

  zelda3::Overworld reopened(&image);
  ASSERT_TRUE(reopened.Load(&image).ok());
  ASSERT_EQ(reopened.all_items().size(), 8u);
  auto find_item =
      [&](uint16_t map_id,
          uint8_t item_id) -> std::optional<zelda3::OverworldItem> {
    for (const auto& item : reopened.all_items()) {
      if (item.room_map_id_ == map_id && item.id_ == item_id) {
        return item;
      }
    }
    return std::nullopt;
  };
  const auto got0 = find_item(0x00, 0x01);
  ASSERT_TRUE(got0.has_value());
  EXPECT_EQ(got0->game_x_, 40);
  EXPECT_EQ(got0->game_y_, 42);
  EXPECT_EQ(got0->x_, 640);
  EXPECT_EQ(got0->y_, 672);
  EXPECT_TRUE(find_item(0x02, 0x07).has_value());
  EXPECT_TRUE(find_item(0x40, 0x09).has_value());
  EXPECT_TRUE(find_item(0x80, 0x0A).has_value());
  const auto got_a0 = find_item(0xA0, 0x0B);
  ASSERT_TRUE(got_a0.has_value());
  EXPECT_EQ(got_a0->x_, 640);
  EXPECT_EQ(got_a0->y_, 2208);
  const auto got_bf = find_item(0xBF, 0x0D);
  ASSERT_TRUE(got_bf.has_value());
  EXPECT_EQ(got_bf->x_, 3968);
  EXPECT_EQ(got_bf->y_, 3712);

  // Removing 0x86 items clears Entry 22 and < $A0 mirror slots back to $0000.
  for (auto& item : *world.mutable_all_items()) {
    if (item.id_ == 0x86) {
      item.deleted = true;
    }
  }
  ASSERT_TRUE(world.SaveNativeTerrain().ok());
  world.CommitSavedMapTiles();
  EXPECT_EQ(ReadWordAt(image.vector(), fixture.Entry(22).pc_address + 0x28 * 2),
            0x0000);
  EXPECT_EQ(ReadWordAt(image.vector(),
                       zelda3::kOverworldBombDoorItemLocationsNew + 0x28 * 2),
            0x0000);
  EXPECT_EQ(ReadWordAt(image.vector(), fixture.Entry(22).pc_address + 0xAE * 2),
            0x0000);
}

TEST_F(NativeSpecialOverworldEditorTest,
       NativeItemsEditorSessionDirtyConsecutiveSavesAndUndoRedo) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });

  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  ConfigureMultiScreenNativeFixture(&fixture);
  SeedNativeItemsRegion(&fixture, {{0x00, {{4, 4, 0x01}}}});
  fixture.Seal();

  const auto root = test::UniqueTempPath("ow_items_session");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  const auto target = root / "out.sfc";
  WriteBytes(source, fixture.bytes);

  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  auto& ow_flags = core::FeatureFlags::get().overworld;
  ow_flags.kSaveOverworldMaps = false;
  ow_flags.kSaveOverworldSprites = false;
  ow_flags.kSaveOverworldProperties = false;
  ow_flags.kSaveOverworldEntrances = false;
  ow_flags.kSaveOverworldExits = false;
  ow_flags.kSaveOverworldItems = true;
  ASSERT_TRUE(
      manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());

  auto* ow_editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(ow_editor, nullptr);
  EXPECT_FALSE(ow_editor->HasPendingNativeItemChanges());
  EXPECT_FALSE(manager->session_coordinator()->IsSessionModified(
      manager->GetCurrentSessionIndex()));

  // 1) Item-only edit marks session dirty and saves via SaveRomAs.
  auto inserted_a1 = editor::InsertItem(&ow_editor->overworld(),
                                        ImVec2(640, 2208), 0xA1, 0x0B);
  ASSERT_TRUE(inserted_a1.ok()) << inserted_a1.status();
  EXPECT_EQ((*inserted_a1)->room_map_id_, 0xA0);
  EXPECT_TRUE(ow_editor->HasPendingNativeItemChanges());
  EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(
      manager->GetCurrentSessionIndex()));

  // Duplicate through OverworldEditor so real OverworldItemsEditAction is on
  // the undo stack alongside item edits.
  ASSERT_TRUE(ow_editor->SelectItemByIdentity(**inserted_a1));
  ASSERT_TRUE(ow_editor->DuplicateSelectedItem(16, 0));

  const absl::Status save1 = manager->SaveRomAs(target.string());
  ASSERT_TRUE(save1.ok()) << save1;
  EXPECT_FALSE(ow_editor->HasPendingNativeItemChanges());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  EXPECT_FALSE(manager->session_coordinator()->IsSessionModified(
      manager->GetCurrentSessionIndex()));

  // 2) Second item edit + save in same session without reload (baseline moved).
  auto inserted_02 = editor::InsertItem(&ow_editor->overworld(),
                                        ImVec2(1184, 160), 0x02, 0x0E);
  ASSERT_TRUE(inserted_02.ok()) << inserted_02.status();
  ASSERT_TRUE(ow_editor->SelectItemByIdentity(**inserted_02));
  ASSERT_TRUE(ow_editor->DuplicateSelectedItem(32, 0));
  EXPECT_TRUE(ow_editor->HasPendingNativeItemChanges());

  const absl::Status save2 = manager->SaveRom();
  ASSERT_TRUE(save2.ok()) << save2;
  EXPECT_FALSE(ow_editor->HasPendingNativeItemChanges());
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());

  // 3) Undo removes the duplicated $02 item, marks session dirty, and saves.
  ASSERT_TRUE(ow_editor->Undo().ok());
  EXPECT_TRUE(ow_editor->HasPendingNativeItemChanges());
  EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(
      manager->GetCurrentSessionIndex()));
  const absl::Status save3 = manager->SaveRom();
  ASSERT_TRUE(save3.ok()) << save3;
  EXPECT_FALSE(ow_editor->HasPendingNativeItemChanges());

  Rom disk_rom;
  ASSERT_TRUE(disk_rom.LoadFromFile(target.string()).ok());
  zelda3::Overworld disk_world(&disk_rom);
  ASSERT_TRUE(disk_world.Load(&disk_rom).ok());
  // Expected surviving items: $00(0x01), $A0(0x0B), $A0(dup 0x0B), $02(0x0E).
  EXPECT_EQ(disk_world.all_items().size(), 4u);
}

TEST_F(NativeSpecialOverworldEditorTest,
       StackedItemMovesAcrossChildAndPreservesOrderThroughSaves) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  ConfigureMultiScreenNativeFixture(&fixture);
  // Rows zero and one are identical on disk. Row two shares the cell
  // with a different secret. Preserve the lookup order and the tail map.
  SeedNativeItemsRegion(&fixture,
                        {
                            {0x00, {{31, 4, 1}, {31, 4, 1}, {31, 4, 5}}},
                            {0xA0, {{40, 10, 7}}},
                        });
  fixture.Seal();
  const auto root = test::UniqueTempPath("ow_stacked_item_history");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  const auto target = root / "out.sfc";
  WriteBytes(source, fixture.bytes);
  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  auto& save = core::FeatureFlags::get().overworld;
  save.kSaveOverworldMaps = false;
  save.kSaveOverworldSprites = false;
  save.kSaveOverworldProperties = false;
  save.kSaveOverworldEntrances = false;
  save.kSaveOverworldExits = false;
  save.kSaveOverworldItems = true;
  ASSERT_TRUE(
      manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
  auto* ow = manager->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(ow, nullptr);
  ow->SetEntitiesVisible(true);
  ow->SetEditingMode(editor::EditingMode::MOUSE);
  auto* input = editor::NativePropertySaveTestPeer::ItemInput(*ow);
  ASSERT_NE(input, nullptr);
  auto arrow = [&](ImGuiKey key) {
    for (bool down : {true, false}) {
      ImGui::EndFrame();
      ImGui::GetIO().AddKeyEvent(key, down);
      ImGui::NewFrame();
      input->Update(nullptr);
    }
  };
  auto& rows = *ow->overworld().mutable_all_items();
  ASSERT_EQ(rows.size(), 4u);
  ASSERT_TRUE(ow->SelectItemByIdentity(rows[1]));
  ASSERT_EQ(ow->GetSelectedItem(), &rows[1]);
  EXPECT_FALSE(ow->NudgeSelectedItem(1, 0));
  EXPECT_FALSE(ow->NudgeSelectedItem(-1, 0));
  EXPECT_FALSE(ow->HasPendingNativeItemChanges());
  arrow(ImGuiKey_RightArrow);
  ASSERT_EQ(rows[1].x_, 512);
  ASSERT_EQ(rows[1].room_map_id_, 0);
  arrow(ImGuiKey_DownArrow);
  ASSERT_EQ(rows[1].y_, 80);
  ASSERT_TRUE(ow->Undo().ok());
  ASSERT_EQ(ow->GetSelectedItem(), &rows[1]);
  EXPECT_EQ(rows[1].game_x_, 32);
  EXPECT_EQ(rows[1].game_y_, 4);
  ASSERT_TRUE(ow->Redo().ok());
  ASSERT_EQ(ow->GetSelectedItem(), &rows[1]);
  ASSERT_TRUE(ow->HasPendingNativeItemChanges());
  const auto check_disk = [&](bool deleted, int x, int y) {
    Rom disk;
    ASSERT_TRUE(disk.LoadFromFile(target.string()).ok());
    zelda3::Overworld reopened(&disk);
    ASSERT_TRUE(reopened.Load(&disk).ok());
    const auto& restored = reopened.all_items();
    ASSERT_EQ(restored.size(), deleted ? 3u : 4u);
    auto check = [&](size_t i, int map, int gx, int gy, int id) {
      const auto& item = restored[i];
      EXPECT_EQ(item.room_map_id_, map);
      EXPECT_EQ(item.game_x_, gx);
      EXPECT_EQ(item.game_y_, gy);
      EXPECT_EQ(item.x_, (map % 8) * 512 + gx * 16);
      EXPECT_EQ(item.y_, ((map % 64) / 8) * 512 + gy * 16);
      EXPECT_EQ(item.id_, id);
    };
    check(0, 0, 31, 4, 1);
    if (!deleted)
      check(1, 0, x, y, 1);
    check(restored.size() - 2, 0, 31, 4, 5);
    check(restored.size() - 1, 0xA0, 40, 10, 7);
    EXPECT_FALSE(ow->HasPendingNativeItemChanges());
  };
  ASSERT_TRUE(manager->SaveRomAs(target.string()).ok());
  check_disk(false, 32, 5);
  ASSERT_TRUE(ow->Undo().ok());
  ASSERT_TRUE(ow->Undo().ok());
  ASSERT_EQ(ow->GetSelectedItem(), &rows[1]);
  ASSERT_TRUE(manager->SaveRom().ok());
  check_disk(false, 31, 4);
  ASSERT_TRUE(ow->DeletePickedEntity(&rows[1], ow->game_state()).ok());
  ASSERT_TRUE(manager->SaveRom().ok());
  check_disk(true, 0, 0);
  ASSERT_TRUE(ow->Undo().ok());
  ASSERT_EQ(ow->GetSelectedItem(), &rows[1]);
  ASSERT_TRUE(manager->SaveRom().ok());
  check_disk(false, 31, 4);
  ASSERT_TRUE(ow->Redo().ok());
  ASSERT_TRUE(manager->SaveRom().ok());
  check_disk(true, 0, 0);
  EXPECT_EQ(ReadBytes(source), fixture.bytes);
}

TEST_F(NativeSpecialOverworldEditorTest,
       NativeItemsRollbackOnStagingFailureAndDisabledFlagRetainsPending) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });

  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  ConfigureMultiScreenNativeFixture(&fixture);
  SeedNativeItemsRegion(&fixture, {{0x00, {{4, 4, 0x01}}}});
  fixture.Seal();

  const auto root = test::UniqueTempPath("ow_items_rollback");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  const auto target = root / "out.sfc";
  WriteBytes(source, fixture.bytes);

  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  auto& ow_flags = core::FeatureFlags::get().overworld;
  ow_flags.kSaveOverworldMaps = true;
  ow_flags.kSaveOverworldSprites = false;
  ow_flags.kSaveOverworldProperties = false;
  ow_flags.kSaveOverworldEntrances = false;
  ow_flags.kSaveOverworldExits = false;
  ow_flags.kSaveOverworldItems = true;
  ASSERT_TRUE(
      manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());

  auto* ow_editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(ow_editor, nullptr);
  ASSERT_TRUE(
      editor::InsertItem(&ow_editor->overworld(), ImVec2(1600, 160), 0x03, 0x0F)
          .ok());
  EXPECT_TRUE(ow_editor->HasPendingNativeItemChanges());

  const auto rom_before_fail = manager->GetCurrentRom()->vector();
  {
    test::ScopedRomStagingFailure fault;
    const absl::Status failed = manager->SaveRomAs(target.string());
    EXPECT_FALSE(failed.ok());
  }
  EXPECT_FALSE(std::filesystem::exists(target));
  EXPECT_EQ(ReadBytes(source), fixture.bytes);
  EXPECT_EQ(manager->GetCurrentRom()->vector(), rom_before_fail);
  // staged_native_items_ must have rolled back so pending state survives retry.
  EXPECT_TRUE(ow_editor->HasPendingNativeItemChanges());

  ASSERT_TRUE(manager->SaveRomAs(target.string()).ok());
  EXPECT_FALSE(ow_editor->HasPendingNativeItemChanges());

  // Disable item saving while saving terrain: terrain persists, item bytes on
  // disk are unchanged, HasPendingNativeItemChanges remains true, and a
  // warning toast informs the user after transaction commit (while a failed
  // save emits no spurious skipped-items warning).
  ow_flags.kSaveOverworldItems = false;
  ASSERT_TRUE(
      editor::InsertItem(&ow_editor->overworld(), ImVec2(1632, 160), 0x03, 0x10)
          .ok());
  auto& map03_cell = ow_editor->overworld().GetMapTiles(0)[3 * 32 + 5][5];
  const uint16_t old_tile = map03_cell;
  const uint16_t new_tile = old_tile == 1 ? 2 : 1;
  ASSERT_TRUE(
      ow_editor->ApplyTile16Stencil(0x03, {{5, 5, old_tile, new_tile}}).ok());

  const auto contains_skipped_item_warning = [&](size_t from_idx) {
    for (size_t i = from_idx; i < manager->toast_manager()->pending_count();
         ++i) {
      const auto* toast = manager->toast_manager()->GetPendingToast(i);
      if (toast->type == editor::ToastType::kWarning &&
          toast->message.find("not saved") != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  {
    const size_t toast_begin = manager->toast_manager()->pending_count();
    test::ScopedRomStagingFailure fault;
    EXPECT_FALSE(manager->SaveRom().ok());
    EXPECT_FALSE(contains_skipped_item_warning(toast_begin));
  }

  const size_t toast_begin = manager->toast_manager()->pending_count();
  ASSERT_TRUE(manager->SaveRom().ok());
  EXPECT_TRUE(contains_skipped_item_warning(toast_begin));
  EXPECT_TRUE(ow_editor->HasPendingNativeItemChanges());
  EXPECT_TRUE(manager->session_coordinator()->IsSessionModified(
      manager->GetCurrentSessionIndex()));

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
  zelda3::Overworld disk_world(&reopened);
  ASSERT_TRUE(disk_world.Load(&reopened).ok());
  EXPECT_EQ(disk_world.GetMapTiles(0)[3 * 32 + 5][5], new_tile);
  EXPECT_EQ(disk_world.all_items().size(), 2u);
}

TEST(LyraLayoutDescriptorTest,
     NativeItemsTier2CompactionOverflowStoplossAndInvalidBoundsRejection) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  auto& save = core::FeatureFlags::get().overworld;
  save.kSaveOverworldMaps = false;
  save.kSaveOverworldSprites = false;
  save.kSaveOverworldProperties = false;
  save.kSaveOverworldEntrances = false;
  save.kSaveOverworldExits = false;
  save.kSaveOverworldItems = true;

  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  constexpr size_t kBegin = 0x0DC2F9;
  constexpr size_t kEnd = 0x0DC89C;
  std::fill(fixture.bytes.begin() + kBegin, fixture.bytes.begin() + kEnd, 0xFF);
  // Fragment [0x0DC2F9, 0x0DC89C) with 1-item (5-byte) streams every 32 bytes
  // separated by 0x00 non-empty padding bytes, leaving no contiguous >= 8-byte
  // gap for Tier 1 when adding a new 2-item stream, forcing Tier 2 repack.
  constexpr size_t kFragmentedMaps = 45;
  for (size_t map = 0; map < kFragmentedMaps; ++map) {
    const size_t pc = kBegin + map * 32;
    const uint16_t pos = EncodeItemPos(static_cast<int>(map % 30), 1);
    fixture.bytes[pc] = static_cast<uint8_t>(pos & 0xFF);
    fixture.bytes[pc + 1] = static_cast<uint8_t>((pos >> 8) & 0x1F);
    fixture.bytes[pc + 2] = static_cast<uint8_t>(0x01 + (map % 0x70));
    fixture.bytes[pc + 3] = 0xFF;
    fixture.bytes[pc + 4] = 0xFF;
    std::fill_n(fixture.bytes.begin() + pc + 5, 27, 0x00);
    const uint16_t word = EncodeBank1BWordAt(pc);
    fixture.Word(fixture.Entry(23).pc_address + map * 2, word);
    fixture.Word(zelda3::kOverworldItemsPointersNew + map * 2, word);
  }
  const uint16_t empty_word = EncodeBank1BWordAt(kBegin + 3);
  for (size_t map = kFragmentedMaps; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, empty_word);
    if (map < 160) {
      fixture.Word(zelda3::kOverworldItemsPointersNew + map * 2, empty_word);
    }
  }
  fixture.Seal();

  Rom image;
  ASSERT_TRUE(image.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld world(&image);
  ASSERT_TRUE(world.Load(&image).ok());

  // Pack right up to exact 1443-byte capacity via Tier 2 compact repack:
  // 17 maps * (27 * 3 + 2 = 83 bytes) + 1 map * (10 * 3 + 2 = 32 bytes)
  // + empty maps sharing trailing FF FF = 1443 bytes!
  world.mutable_all_items()->clear();
  size_t map_idx = 0;
  for (; map_idx < 17; ++map_idx) {
    const int origin_x = static_cast<int>(map_idx % 8) * 512;
    const int origin_y = static_cast<int>(map_idx / 8) * 512;
    for (int k = 0; k < 27; ++k) {
      world.mutable_all_items()->emplace_back(
          static_cast<uint8_t>(0x01 + ((map_idx + k) % 0x7F)),
          static_cast<uint16_t>(map_idx), origin_x + (k % 30) * 16,
          origin_y + (k / 30) * 16, false);
    }
  }
  {
    const int origin_x = static_cast<int>(map_idx % 8) * 512;
    const int origin_y = static_cast<int>(map_idx / 8) * 512;
    for (int k = 0; k < 10; ++k) {
      world.mutable_all_items()->emplace_back(
          static_cast<uint8_t>(0x10 + k), static_cast<uint16_t>(map_idx),
          origin_x + k * 16, origin_y + 128, false);
    }
  }

  ASSERT_TRUE(world.SaveNativeTerrain().ok());
  world.CommitSavedMapTiles();

  zelda3::Overworld reopened(&image);
  ASSERT_TRUE(reopened.Load(&image).ok());
  EXPECT_EQ(reopened.all_items().size(), 17u * 27u + 10u);

  // One more distinct item overflows 1443 bytes -> kResourceExhausted, 0 bytes
  // mutated in ROM.
  const auto rom_exact_cap = image.vector();
  world.mutable_all_items()->emplace_back(0x33, 0x02, 2 * 512 + 16, 16, false);
  const absl::Status overflow = world.SaveNativeTerrain();
  EXPECT_EQ(overflow.code(), absl::StatusCode::kResourceExhausted) << overflow;
  EXPECT_EQ(image.vector(), rom_exact_cap);
  world.mutable_all_items()->pop_back();

  // Direct child-map planner edits still fail kInvalidArgument, while
  // Overworld::PrepareNativeItemSave / SaveNativeTerrain re-homes child items
  // onto their owning parent area. Out-of-bounds coordinates still refuse with
  // kInvalidArgument and zero ROM bytes mutated.
  {
    NativeDirectoryFixture child_fixture = fixture;
    ConfigureMultiScreenNativeFixture(&child_fixture);
    SeedNativeItemsRegion(&child_fixture, {{0x02, {{1, 1, 0x05}}}});
    // Give already-child page $01 both a non-FFFF raw stream pointer (aliasing
    // $02's non-empty stream) and a non-zero Entry(22) word: an empty edit on
    // child $01 must emit zero writes to stream, Entry(23), and Entry(22).
    const uint16_t map02_ptr = ReadWordAt(
        child_fixture.bytes, child_fixture.Entry(23).pc_address + 0x02 * 2);
    child_fixture.Word(child_fixture.Entry(23).pc_address + 0x01 * 2,
                       map02_ptr);
    child_fixture.Word(zelda3::kOverworldItemsPointersNew + 0x01 * 2,
                       map02_ptr);
    child_fixture.Word(child_fixture.Entry(22).pc_address + 0x01 * 2, 0x1234);
    child_fixture.Word(zelda3::kOverworldBombDoorItemLocationsNew + 0x01 * 2,
                       0x1234);
    child_fixture.Seal();
    Rom child_image;
    ASSERT_TRUE(child_image.LoadFromData(child_fixture.bytes).ok());
    const auto rom_before_invalid = child_image.vector();
    const auto direct_child_plan = rom::PlanNativeOverworldItemSave(
        child_image.vector(), {{{0x01, {{EncodeItemPos(1, 1), 0x09}}}}});
    EXPECT_EQ(direct_child_plan.status().code(),
              absl::StatusCode::kInvalidArgument)
        << direct_child_plan.status();
    const auto direct_child_empty_plan =
        rom::PlanNativeOverworldItemSave(child_image.vector(), {{{0x01, {}}}});
    ASSERT_TRUE(direct_child_empty_plan.ok())
        << direct_child_empty_plan.status();
    EXPECT_TRUE(direct_child_empty_plan->empty());

    zelda3::Overworld child_world(&child_image);
    ASSERT_TRUE(child_world.Load(&child_image).ok());

    // Out-of-area coordinate on SmallArea $02 -> kInvalidArgument, 0 bytes diff.
    child_world.mutable_all_items()->emplace_back(0x09, 0x02, 1600, 16, false);
    const absl::Status bad_bounds = child_world.SaveNativeTerrain();
    EXPECT_EQ(bad_bounds.code(), absl::StatusCode::kInvalidArgument)
        << bad_bounds;
    EXPECT_EQ(child_image.vector(), rom_before_invalid);
    child_world.mutable_all_items()->pop_back();

    // Child-map $01 item inside LargeArea $00 re-homes cleanly onto $00.
    child_world.mutable_all_items()->emplace_back(0x09, 0x01, 528, 16, false);
    ASSERT_TRUE(child_world.SaveNativeTerrain().ok());
    child_world.CommitSavedMapTiles();
    EXPECT_FALSE(child_world.HasPendingNativeItemChanges());
    zelda3::Overworld child_reopened(&child_image);
    ASSERT_TRUE(child_reopened.Load(&child_image).ok());
    const auto& reopened_items = child_reopened.all_items();
    const auto rehomed = std::find_if(
        reopened_items.begin(), reopened_items.end(), [](const auto& it) {
          return it.room_map_id_ == 0x00 && it.id_ == 0x09;
        });
    ASSERT_NE(rehomed, reopened_items.end());
    EXPECT_EQ(rehomed->game_x_, 33);
    EXPECT_EQ(rehomed->game_y_, 1);
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       NativeItemsAreaMergeSplitRehomingAndCrossEdgeNudge) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });

  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  ConfigureMultiScreenNativeFixture(&fixture);
  SeedNativeItemsRegion(&fixture, {
                                      {0x00, {{63, 10, 0x04}}},
                                      {0x03, {{4, 6, 0x07}, {6, 6, 0x86}}},
                                  });
  // Dormant Entry 22 bomb-door word on LargeArea child $01 must not be cleared
  // when empty child map $01 is untouched or re-homed. Also seed WideArea
  // $12/$13 with dormant Entry 22 on $13 to test P3-1 split protection without
  // hitting map $00's zero-initialized entrances/holes in the blank fixture.
  fixture.Word(fixture.Entry(22).pc_address + 0x01 * 2, 0x1234);
  fixture.Word(zelda3::kOverworldBombDoorItemLocationsNew + 0x01 * 2, 0x1234);
  for (int map : {0x12, 0x13}) {
    fixture.bytes[fixture.Entry(7).pc_address + map] = 0x12;
    fixture.bytes[fixture.Entry(30).pc_address + map] =
        static_cast<uint8_t>(zelda3::AreaSizeEnum::WideArea);
  }
  fixture.Word(fixture.Entry(22).pc_address + 0x13 * 2, 0x1234);
  fixture.Seal();

  const auto root = test::UniqueTempPath("ow_items_merge_nudge");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  const auto target = root / "out.sfc";
  WriteBytes(source, fixture.bytes);

  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  auto& ow_flags = core::FeatureFlags::get().overworld;
  ow_flags.kSaveOverworldMaps = false;
  ow_flags.kSaveOverworldProperties = true;
  ow_flags.kSaveOverworldSprites = true;
  ow_flags.kSaveOverworldEntrances = false;
  ow_flags.kSaveOverworldExits = false;
  ow_flags.kSaveOverworldItems = false;
  ASSERT_TRUE(
      manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());

  auto* ow_editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(ow_editor, nullptr);
  auto& world = ow_editor->overworld();

  // 0) While kSaveOverworldItems=false:
  //    - Merging item-bearing $02+$03 refuses at edit time with item/map reason,
  //      and a subsequent tile-only save still succeeds (no trapped session).
  //    - Merging item-free $04+$05 succeeds cleanly, then Undo restores it.
  using Field = editor::OverworldPropertyField;
  {
    const absl::Status resize_refused =
        editor::NativePropertySaveTestPeer::Apply(
            *ow_editor, {0x02, Field::kAreaSize, 0,
                         static_cast<int>(zelda3::AreaSizeEnum::WideArea)});
    EXPECT_EQ(resize_refused.code(), absl::StatusCode::kFailedPrecondition)
        << resize_refused;
    EXPECT_NE(resize_refused.message().find("item"), std::string::npos)
        << resize_refused;
    EXPECT_NE(resize_refused.message().find("$03"), std::string::npos)
        << resize_refused;
    EXPECT_EQ(world.overworld_map(0x02)->area_size(),
              zelda3::AreaSizeEnum::SmallArea);

    ow_flags.kSaveOverworldMaps = true;
    auto& tile_cell = world.GetMapTiles(0)[2 * 32 + 4][4];
    const uint16_t prev_tile = tile_cell;
    const uint16_t alt_tile = prev_tile == 1 ? 2 : 1;
    ASSERT_TRUE(
        ow_editor->ApplyTile16Stencil(0x02, {{4, 4, prev_tile, alt_tile}})
            .ok());
    const auto tile_only_target = root / "tile_only.sfc";
    ASSERT_TRUE(manager->SaveRomAs(tile_only_target.string()).ok());
    std::filesystem::remove(tile_only_target);
    ow_flags.kSaveOverworldMaps = false;

    ASSERT_TRUE(
        editor::NativePropertySaveTestPeer::Apply(
            *ow_editor, {0x04, Field::kAreaSize, 0,
                         static_cast<int>(zelda3::AreaSizeEnum::WideArea)})
            .ok());
    ASSERT_TRUE(ow_editor->Undo().ok());
  }

  // 1) Enable item saving:
  //    - Splitting WideArea $12 fails P3-1 because child $13 holds dormant
  //      Entry(22) bomb-door data (0x1234).
  //    - Merging SmallAreas $02+$03 (where $03 owns normal + 0x86 items) into
  //      WideArea $02 re-homes both items onto $02.
  ow_flags.kSaveOverworldItems = true;
  {
    const absl::Status dormant_split =
        editor::NativePropertySaveTestPeer::Apply(
            *ow_editor, {0x12, Field::kAreaSize, 0,
                         static_cast<int>(zelda3::AreaSizeEnum::SmallArea)});
    EXPECT_EQ(dormant_split.code(), absl::StatusCode::kFailedPrecondition)
        << dormant_split;
    EXPECT_NE(dormant_split.message().find("dormant bomb-door"),
              std::string::npos)
        << dormant_split;
  }
  ASSERT_TRUE(
      editor::NativePropertySaveTestPeer::Apply(
          *ow_editor, {0x02, Field::kAreaSize, 0,
                       static_cast<int>(zelda3::AreaSizeEnum::WideArea)})
          .ok());
  auto find_item = [&](uint8_t id) -> const zelda3::OverworldItem* {
    const auto& items = world.all_items();
    for (const auto& item : items) {
      if (!item.deleted && item.id_ == id) {
        return &item;
      }
    }
    return nullptr;
  };
  ASSERT_NE(find_item(0x07), nullptr);
  EXPECT_EQ(find_item(0x07)->room_map_id_, 0x02);
  EXPECT_EQ(find_item(0x07)->game_x_, 36);
  EXPECT_EQ(find_item(0x07)->game_y_, 6);
  ASSERT_NE(find_item(0x86), nullptr);
  EXPECT_EQ(find_item(0x86)->room_map_id_, 0x02);
  EXPECT_EQ(find_item(0x86)->game_x_, 38);

  // Undo/Redo restores item ownership between $03 and $02 cleanly.
  ASSERT_TRUE(ow_editor->Undo().ok());
  EXPECT_EQ(find_item(0x07)->room_map_id_, 0x03);
  EXPECT_EQ(find_item(0x07)->game_x_, 4);
  ASSERT_TRUE(ow_editor->Redo().ok());
  EXPECT_EQ(find_item(0x07)->room_map_id_, 0x02);
  EXPECT_EQ(find_item(0x07)->game_x_, 36);

  // Toggling kSaveOverworldItems=false after an item-affecting resize still
  // refuses at save time (defense-in-depth) before touching disk.
  ow_flags.kSaveOverworldItems = false;
  const absl::Status blocked = manager->SaveRomAs(target.string());
  EXPECT_EQ(blocked.code(), absl::StatusCode::kFailedPrecondition) << blocked;
  EXPECT_FALSE(std::filesystem::exists(target));

  ow_flags.kSaveOverworldItems = true;
  ASSERT_TRUE(manager->SaveRomAs(target.string()).ok());
  EXPECT_FALSE(ow_editor->HasPendingNativeItemChanges());
  {
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
    EXPECT_EQ(
        ReadWordAt(reopened.vector(), fixture.Entry(22).pc_address + 0x01 * 2),
        0x1234);
    EXPECT_EQ(ReadWordAt(reopened.vector(),
                         zelda3::kOverworldBombDoorItemLocationsNew + 0x01 * 2),
              0x1234);
    EXPECT_EQ(
        ReadWordAt(reopened.vector(), fixture.Entry(22).pc_address + 0x02 * 2),
        EncodeItemPos(38, 6));
    EXPECT_EQ(ReadWordAt(reopened.vector(),
                         zelda3::kOverworldBombDoorItemLocationsNew + 0x02 * 2),
              EncodeItemPos(38, 6));
    EXPECT_EQ(
        ReadWordAt(reopened.vector(), fixture.Entry(22).pc_address + 0x03 * 2),
        0x0000);
    EXPECT_EQ(ReadWordAt(reopened.vector(),
                         zelda3::kOverworldBombDoorItemLocationsNew + 0x03 * 2),
              0x0000);
    zelda3::Overworld disk_world(&reopened);
    ASSERT_TRUE(disk_world.Load(&reopened).ok());
    EXPECT_EQ(disk_world.overworld_map(0x02)->area_size(),
              zelda3::AreaSizeEnum::WideArea);
    bool saw_07 = false;
    bool saw_86 = false;
    for (const auto& item : disk_world.all_items()) {
      if (item.room_map_id_ == 0x02 && item.id_ == 0x07) {
        saw_07 = true;
        EXPECT_EQ(item.game_x_, 36);
        EXPECT_EQ(item.game_y_, 6);
      } else if (item.room_map_id_ == 0x02 && item.id_ == 0x86) {
        saw_86 = true;
        EXPECT_EQ(item.game_x_, 38);
      }
    }
    EXPECT_TRUE(saw_07);
    EXPECT_TRUE(saw_86);
  }

  // 2) Split $02 back into SmallAreas: items re-home back to $03 cleanly.
  ASSERT_TRUE(
      editor::NativePropertySaveTestPeer::Apply(
          *ow_editor, {0x02, Field::kAreaSize, 0,
                       static_cast<int>(zelda3::AreaSizeEnum::SmallArea)})
          .ok());
  EXPECT_EQ(find_item(0x07)->room_map_id_, 0x03);
  EXPECT_EQ(find_item(0x07)->game_x_, 4);
  EXPECT_EQ(find_item(0x86)->room_map_id_, 0x03);
  EXPECT_EQ(find_item(0x86)->game_x_, 6);
  ASSERT_TRUE(manager->SaveRom().ok());
  EXPECT_FALSE(ow_editor->HasPendingNativeItemChanges());

  // 3) Nudge $00 edge item 0x04 at (1008, 160) by +32 px into $02 and save.
  const zelda3::OverworldItem* edge_item = find_item(0x04);
  ASSERT_NE(edge_item, nullptr);
  ASSERT_TRUE(ow_editor->SelectItemByIdentity(*edge_item));
  ASSERT_TRUE(ow_editor->NudgeSelectedItem(32, 0));
  edge_item = find_item(0x04);
  ASSERT_NE(edge_item, nullptr);
  EXPECT_EQ(edge_item->room_map_id_, 0x02);
  EXPECT_EQ(edge_item->game_x_, 1);
  EXPECT_EQ(edge_item->game_y_, 10);
  ASSERT_TRUE(manager->SaveRom().ok());

  Rom final_rom;
  ASSERT_TRUE(final_rom.LoadFromFile(target.string()).ok());
  zelda3::Overworld final_world(&final_rom);
  ASSERT_TRUE(final_world.Load(&final_rom).ok());
  bool saw_nudged_04 = false;
  bool saw_split_07 = false;
  bool saw_split_86 = false;
  for (const auto& item : final_world.all_items()) {
    if (item.id_ == 0x04 && item.room_map_id_ == 0x02 && item.game_x_ == 1 &&
        item.game_y_ == 10) {
      saw_nudged_04 = true;
    } else if (item.id_ == 0x07 && item.room_map_id_ == 0x03 &&
               item.game_x_ == 4 && item.game_y_ == 6) {
      saw_split_07 = true;
    } else if (item.id_ == 0x86 && item.room_map_id_ == 0x03 &&
               item.game_x_ == 6 && item.game_y_ == 6) {
      saw_split_86 = true;
    }
  }
  EXPECT_TRUE(saw_nudged_04);
  EXPECT_TRUE(saw_split_07);
  EXPECT_TRUE(saw_split_86);

  // 4) Isolate Note 5 stale-word clear: merge former SmallArea $07 (whose ONLY
  // item is 0x86) into WideArea $06 and confirm both Entry(22)[$07] and
  // 0x012644[$07] clear to 0x0000 while $06 receives 0x86's re-homed word.
  {
    NativeDirectoryFixture iso_fixture;
    iso_fixture.SeedNativeSpritePrefix();
    iso_fixture.UpgradeToRevision4();
    iso_fixture.AddAuthoringMetadata();
    iso_fixture.bytes[0x7FD9] = 0x01;
    SeedNativeItemsRegion(&iso_fixture, {{0x07, {{5, 7, 0x86}}}});
    iso_fixture.Seal();

    const auto iso_in = root / "iso_in.sfc";
    const auto iso_out = root / "iso_out.sfc";
    WriteBytes(iso_in, iso_fixture.bytes);
    auto iso_mgr = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*iso_mgr, renderer_.get());
    iso_mgr->SetAssetLoadMode(AssetLoadMode::kLazy);
    iso_mgr->user_settings().prefs().backup_before_save = false;
    ASSERT_TRUE(iso_mgr->OpenRomOrProject(iso_in.string()).ok());
    ASSERT_TRUE(
        iso_mgr->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    auto* iso_ow = iso_mgr->GetCurrentEditorSet()->GetOverworldEditor();
    ASSERT_TRUE(editor::NativePropertySaveTestPeer::Apply(
                    *iso_ow, {0x06, Field::kAreaSize, 0,
                              static_cast<int>(zelda3::AreaSizeEnum::WideArea)})
                    .ok());
    ASSERT_TRUE(iso_mgr->SaveRomAs(iso_out.string()).ok());

    Rom iso_reopened;
    ASSERT_TRUE(iso_reopened.LoadFromFile(iso_out.string()).ok());
    EXPECT_EQ(ReadWordAt(iso_reopened.vector(),
                         iso_fixture.Entry(22).pc_address + 0x06 * 2),
              EncodeItemPos(37, 7));
    EXPECT_EQ(ReadWordAt(iso_reopened.vector(),
                         zelda3::kOverworldBombDoorItemLocationsNew + 0x06 * 2),
              EncodeItemPos(37, 7));
    EXPECT_EQ(ReadWordAt(iso_reopened.vector(),
                         iso_fixture.Entry(22).pc_address + 0x07 * 2),
              0x0000);
    EXPECT_EQ(ReadWordAt(iso_reopened.vector(),
                         zelda3::kOverworldBombDoorItemLocationsNew + 0x07 * 2),
              0x0000);
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       NativeItemsSaveAndReopenOnOracleProjectCopy) {
  const char* env_path = std::getenv("YAZE_TEST_ORACLE_PROJECT_COPY");
  if (env_path == nullptr || *env_path == '\0' ||
      !std::filesystem::exists(env_path)) {
    GTEST_SKIP() << "Set YAZE_TEST_ORACLE_PROJECT_COPY to a disposable copy";
  }
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });

  std::filesystem::path project_path(env_path);
  if (std::filesystem::is_directory(project_path)) {
    project_path /= "project.yaze";
  }
  ASSERT_TRUE(std::filesystem::exists(project_path)) << project_path;

  size_t baseline_ranch_count = 0;
  uint8_t moved_item_id = 0;
  {
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    const absl::Status opened =
        manager->OpenRomOrProject(project_path.string());
    ASSERT_TRUE(opened.ok()) << opened;

    auto* rom = manager->GetCurrentRom();
    ASSERT_NE(rom, nullptr);
    const auto layout = rom->InspectLyraLayout();
    ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
    ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(layout));

    // Enable native item saves as Settings does on the disposable project copy.
    core::FeatureFlags::get().overworld.kSaveOverworldItems = true;
    ASSERT_NE(manager->GetCurrentProject(), nullptr);
    manager->GetCurrentProject()->feature_flags.overworld.kSaveOverworldItems =
        true;

    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    auto* ow_editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    ASSERT_NE(ow_editor, nullptr);
    auto& world = ow_editor->overworld();

    std::vector<size_t> ranch_indices;
    for (size_t i = 0; i < world.all_items().size(); ++i) {
      const auto& item = world.all_items()[i];
      if (!item.deleted && item.room_map_id_ == 0x00) {
        ranch_indices.push_back(i);
      }
    }
    ASSERT_GE(ranch_indices.size(), 2u);
    baseline_ranch_count = ranch_indices.size();

    auto* items = world.mutable_all_items();
    moved_item_id = (*items)[ranch_indices[0]].id_;
    (*items)[ranch_indices[0]].x_ = 640;
    (*items)[ranch_indices[0]].y_ = 160;
    (*items)[ranch_indices[0]].UpdateMapProperties(0x01, &world);
    ASSERT_EQ((*items)[ranch_indices[0]].room_map_id_, 0x00);
    ASSERT_EQ((*items)[ranch_indices[0]].game_x_, 40);
    ASSERT_EQ((*items)[ranch_indices[0]].game_y_, 10);

    (*items)[ranch_indices[1]].deleted = true;

    ASSERT_EQ(world.overworld_map(0x01)->parent(), 0x00);
    ASSERT_EQ(world.overworld_map(0xA1)->parent(), 0xA0);
    ASSERT_EQ(world.overworld_map(0xBF)->parent(), 0xBE);
    ASSERT_EQ(world.overworld_map(0xBD)->parent(), 0xBD);

    ASSERT_TRUE(editor::InsertItem(&world, ImVec2(1184, 160), 0x02, 0x0B).ok());
    auto a0_ins = editor::InsertItem(&world, ImVec2(640, 2208), 0xA1, 0x0C);
    ASSERT_TRUE(a0_ins.ok()) << a0_ins.status();
    ASSERT_EQ((*a0_ins)->room_map_id_, 0xA0);
    // Tail $BF is child of WideArea $BE in Oracle; insertion resolves parent.
    auto be_ins = editor::InsertItem(&world, ImVec2(3968, 3712), 0xBF, 0x0D);
    ASSERT_TRUE(be_ins.ok()) << be_ins.status();
    ASSERT_EQ((*be_ins)->room_map_id_, 0xBE);
    // Standalone tail SmallArea $BD.
    auto bd_ins = editor::InsertItem(&world, ImVec2(2720, 3712), 0xBD, 0x0E);
    ASSERT_TRUE(bd_ins.ok()) << bd_ins.status();
    ASSERT_EQ((*bd_ins)->room_map_id_, 0xBD);

    const size_t toast_begin = manager->toast_manager()->pending_count();
    const absl::Status saved = manager->SaveRom();
    ASSERT_TRUE(saved.ok()) << saved;
    for (size_t i = toast_begin; i < manager->toast_manager()->pending_count();
         ++i) {
      const auto* toast = manager->toast_manager()->GetPendingToast(i);
      EXPECT_NE(toast->type, editor::ToastType::kError) << toast->message;
    }
    EXPECT_FALSE(ow_editor->HasPendingNativeItemChanges());
  }

  // Fresh cold reopen from disk in a brand-new EditorManager.
  {
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    const absl::Status reopened =
        manager->OpenRomOrProject(project_path.string());
    ASSERT_TRUE(reopened.ok()) << reopened;
    auto* rom = manager->GetCurrentRom();
    ASSERT_NE(rom, nullptr);
    const auto layout = rom->InspectLyraLayout();
    EXPECT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    auto* ow_editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    ASSERT_NE(ow_editor, nullptr);
    const auto& items = ow_editor->overworld().all_items();

    size_t ranch_count = 0;
    bool found_moved_ranch = false;
    bool found_02 = false;
    bool found_a0 = false;
    bool found_be = false;
    bool found_bd = false;
    for (const auto& item : items) {
      if (item.room_map_id_ == 0x00) {
        ++ranch_count;
        if (item.id_ == moved_item_id && item.x_ == 640 && item.y_ == 160 &&
            item.game_x_ == 40 && item.game_y_ == 10) {
          found_moved_ranch = true;
        }
      } else if (item.room_map_id_ == 0x02 && item.id_ == 0x0B &&
                 item.x_ == 1184 && item.y_ == 160) {
        found_02 = true;
      } else if (item.room_map_id_ == 0xA0 && item.id_ == 0x0C &&
                 item.x_ == 640 && item.y_ == 2208) {
        found_a0 = true;
      } else if (item.room_map_id_ == 0xBE && item.id_ == 0x0D &&
                 item.x_ == 3968 && item.y_ == 3712) {
        found_be = true;
      } else if (item.room_map_id_ == 0xBD && item.id_ == 0x0E &&
                 item.x_ == 2720 && item.y_ == 3712) {
        found_bd = true;
      }
    }
    EXPECT_EQ(ranch_count, baseline_ranch_count - 1);
    EXPECT_TRUE(found_moved_ranch);
    EXPECT_TRUE(found_02);
    EXPECT_TRUE(found_a0);
    EXPECT_TRUE(found_be);
    EXPECT_TRUE(found_bd);
  }
}

namespace {
NativeDirectoryFixture MakeTailGraphicsTestFixture(const char* rom_path) {
  Rom legacy;
  EXPECT_TRUE(legacy.LoadFromData(ReadBytes(rom_path)).ok());
  zelda3::Overworld reference(&legacy);
  EXPECT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();

  const auto us_tables = zelda3::kVersionConstantsMap.at(zelda3_version::US);
  // Ensure palette set 0x1A and sprite palette 0x03 have valid non-0xFF rows.
  fixture.bytes[us_tables.kOverworldMapPaletteGroup + 0x1A * 4 + 0] = 0x02;
  fixture.bytes[us_tables.kOverworldMapPaletteGroup + 0x1A * 4 + 1] = 0x03;
  fixture.bytes[us_tables.kOverworldMapPaletteGroup + 0x1A * 4 + 2] = 0x01;
  fixture.bytes[us_tables.kOverworldMapPaletteGroup + 0x1A * 4 + 3] = 0xFF;
  fixture.bytes[zelda3::kOverworldSpritePaletteGroup + 0x03 * 2 + 0] = 0x01;
  fixture.bytes[zelda3::kOverworldSpritePaletteGroup + 0x03 * 2 + 1] = 0x02;

  // Configure donor $3A and native source $2F with distinct custom sheets.
  const std::array<uint8_t, 8> kLoomSheets = {0x3A, 0x3B, 0x3C, 0x3D,
                                              0x47, 0x48, 0x3E, 0x5B};
  const std::array<uint8_t, 8> kCoastSheets = {0x3A, 0x3B, 0x3C, 0x3D,
                                               0x2B, 0x2C, 0x3E, 0x5B};
  std::copy(kLoomSheets.begin(), kLoomSheets.end(),
            fixture.bytes.begin() + fixture.Entry(6).pc_address + 0x3A * 8);
  fixture.bytes[fixture.Entry(31).pc_address + 0x3A] = 0x01;
  fixture.bytes[fixture.Entry(4).pc_address + 0x3A] = 0x5B;

  fixture.bytes[fixture.Entry(7).pc_address + 0x2F] = 0x2F;
  fixture.bytes[0x140998 + 0x2F] = 0x2F;
  fixture.bytes[fixture.Entry(30).pc_address + 0x2F] = 0x00;
  fixture.bytes[0x12844 + 0x2F] = 0x00;
  std::copy(kCoastSheets.begin(), kCoastSheets.end(),
            fixture.bytes.begin() + fixture.Entry(6).pc_address + 0x2F * 8);
  std::copy(kCoastSheets.begin(), kCoastSheets.end(),
            fixture.bytes.begin() + 0x140480 + 0x2F * 8);
  fixture.bytes[fixture.Entry(31).pc_address + 0x2F] = 0x1A;
  fixture.bytes[0x7D1C + 0x2F] = 0x1A;
  fixture.bytes[fixture.Entry(4).pc_address + 0x2F] = 0x5B;
  fixture.bytes[0x1402A0 + 0x2F] = 0x5B;
  fixture.bytes[fixture.Entry(2).pc_address + 0x2F] = 0x00;
  fixture.bytes[0x140160 + 0x2F] = 0x00;
  for (int phase = 0; phase < 3; ++phase) {
    fixture.bytes[zelda3::kOverworldSpriteset + phase * 64 + 0x2F] = 0x01;
    fixture.bytes[zelda3::kOverworldSpritePaletteIds + phase * 64 + 0x2F] =
        0x03;
  }

  // Seed Small tail map $B6 with Loom defaults.
  fixture.bytes[fixture.Entry(7).pc_address + 0xB6] = 0xB6;
  fixture.bytes[fixture.Entry(30).pc_address + 0xB6] = 0x00;
  std::copy(kLoomSheets.begin(), kLoomSheets.end(),
            fixture.bytes.begin() + fixture.Entry(6).pc_address + 0xB6 * 8);
  fixture.bytes[fixture.Entry(31).pc_address + 0xB6] = 0x01;
  fixture.bytes[fixture.Entry(410).pc_address + 0xB6] = 0x01;

  // Seed Large 2x2 tail group $B0/$B1/$B8/$B9 with intentional child 410/411
  // drift on $B1 so group Apply verifies 6/31/410/411 group synchronization.
  for (int member : {0xB0, 0xB1, 0xB8, 0xB9}) {
    fixture.bytes[fixture.Entry(7).pc_address + member] = 0xB0;
    fixture.bytes[fixture.Entry(30).pc_address + member] = 0x01;
    std::copy(kLoomSheets.begin(), kLoomSheets.end(),
              fixture.bytes.begin() + fixture.Entry(6).pc_address + member * 8);
    fixture.bytes[fixture.Entry(31).pc_address + member] = 0x01;
    fixture.bytes[fixture.Entry(410).pc_address + member] =
        (member == 0xB1) ? 0x00 : 0x03;
    fixture.Word(fixture.Entry(411).pc_address + (member - 0x80) * 256 + 4,
                 (member == 0xB1) ? 0x1111 : 0x2222);
  }

  // Seed distinct marker values on protected maps ($4B $4C $53 $54, $9C).
  for (uint8_t prot : {0x4B, 0x4C, 0x53, 0x54, 0x9C}) {
    for (int slot = 0; slot < 8; ++slot) {
      const uint8_t v = static_cast<uint8_t>(0x10 + slot + (prot & 0x0F));
      fixture.bytes[fixture.Entry(6).pc_address + prot * 8 + slot] = v;
      if (prot < 160) {
        fixture.bytes[0x140480 + prot * 8 + slot] = v;
      }
    }
    fixture.bytes[fixture.Entry(31).pc_address + prot] = 0x07;
    if (prot < 160) {
      fixture.bytes[0x7D1C + prot] = 0x07;
    }
    if (prot >= 0x80) {
      fixture.bytes[fixture.Entry(410).pc_address + prot] = 0x03;
      fixture.Word(fixture.Entry(411).pc_address + (prot - 0x80) * 256 + 2,
                   0x3ABC);
    }
  }

  fixture.Seal();
  return fixture;
}
}  // namespace

TEST(LyraLayoutDescriptorTest,
     SealTailMapGraphicsPropertiesByteDiffGroupAndProtectedMaps) {
  NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();

  const std::array<uint8_t, 8> kLoomSheets = {0x3A, 0x3B, 0x3C, 0x3D,
                                              0x47, 0x48, 0x3E, 0x5B};
  const std::array<uint8_t, 8> kCoastSheets = {0x3A, 0x3B, 0x3C, 0x3D,
                                               0x2B, 0x2C, 0x3E, 0x5B};

  fixture.bytes[fixture.Entry(7).pc_address + 0xB6] = 0xB6;
  fixture.bytes[fixture.Entry(30).pc_address + 0xB6] = 0x00;
  std::copy(kLoomSheets.begin(), kLoomSheets.end(),
            fixture.bytes.begin() + fixture.Entry(6).pc_address + 0xB6 * 8);
  fixture.bytes[fixture.Entry(31).pc_address + 0xB6] = 0x01;

  for (int member : {0xB0, 0xB1, 0xB8, 0xB9}) {
    fixture.bytes[fixture.Entry(7).pc_address + member] = 0xB0;
    fixture.bytes[fixture.Entry(30).pc_address + member] = 0x01;
    std::copy(kLoomSheets.begin(), kLoomSheets.end(),
              fixture.bytes.begin() + fixture.Entry(6).pc_address + member * 8);
    fixture.bytes[fixture.Entry(31).pc_address + member] = 0x01;
    fixture.bytes[fixture.Entry(410).pc_address + member] =
        (member == 0xB1) ? 0x00 : 0x03;
    fixture.Word(fixture.Entry(411).pc_address + (member - 0x80) * 256 + 4,
                 (member == 0xB1) ? 0x1111 : 0x2222);
  }
  for (uint8_t prot : {0x4B, 0x4C, 0x53, 0x54, 0x9C}) {
    fixture.bytes[fixture.Entry(6).pc_address + prot * 8] = prot;
    if (prot < 160) {
      fixture.bytes[0x140480 + prot * 8] = prot;
    }
    fixture.bytes[fixture.Entry(31).pc_address + prot] = 0x07;
    if (prot < 160) {
      fixture.bytes[0x7D1C + prot] = 0x07;
    }
  }
  fixture.Seal();
  const std::vector<uint8_t> before = fixture.bytes;

  // Reject non-tail maps without mutation.
  EXPECT_FALSE(
      rom::SealTailMapGraphicsProperties(before, 0x2F, kCoastSheets, 0x1A)
          .ok());
  EXPECT_FALSE(
      rom::SealTailMapGraphicsProperties(before, 0x9C, kCoastSheets, 0x1A)
          .ok());

  // Seal single tail map $B6 and verify exact byte diff + valid descriptor + SNES checksum.
  const auto sealed_b6 =
      rom::SealTailMapGraphicsProperties(before, 0xB6, kCoastSheets, 0x1A);
  ASSERT_TRUE(sealed_b6.ok()) << sealed_b6.status();
  EXPECT_EQ(sealed_b6->parent_map_id, 0xB6);
  EXPECT_EQ(sealed_b6->group_maps, (std::vector<uint8_t>{0xB6}));

  const auto verified =
      rom::InspectLyraLayout(sealed_b6->image.data(), sealed_b6->image.size());
  ASSERT_EQ(verified.presence, rom::LyraLayoutPresence::kValid)
      << verified.error;

  const size_t e6_pc = fixture.Entry(6).pc_address + 0xB6 * 8;
  const size_t e31_pc = fixture.Entry(31).pc_address + 0xB6;
  const size_t crc6 = fixture.EntryPc(6) + 12;
  const size_t crc31 = fixture.EntryPc(31) + 12;
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (before[pc] == sealed_b6->image[pc])
      continue;
    const bool allowed =
        (pc >= e6_pc && pc < e6_pc + 8) || (pc == e31_pc) ||
        (pc >= crc6 && pc < crc6 + 4) || (pc >= crc31 && pc < crc31 + 4) ||
        (pc >= 0x14701C && pc < 0x147020) || (pc >= 0x7FDC && pc < 0x7FE0);
    EXPECT_TRUE(allowed) << absl::StrFormat("Unowned write at 0x%06X", pc);
  }
  const uint16_t comp = static_cast<uint16_t>(sealed_b6->image[0x7FDC] |
                                              (sealed_b6->image[0x7FDD] << 8));
  const uint16_t chk = static_cast<uint16_t>(sealed_b6->image[0x7FDE] |
                                             (sealed_b6->image[0x7FDF] << 8));
  EXPECT_EQ(static_cast<uint16_t>(comp ^ chk), 0xFFFF);

  // Seal multi-page group via child $B1 and verify all 4 group pages match.
  const auto sealed_group = rom::SealTailMapGraphicsProperties(
      sealed_b6->image, 0xB1, kCoastSheets, 0x1A);
  ASSERT_TRUE(sealed_group.ok()) << sealed_group.status();
  EXPECT_EQ(sealed_group->parent_map_id, 0xB0);
  EXPECT_EQ(sealed_group->group_maps,
            (std::vector<uint8_t>{0xB0, 0xB1, 0xB8, 0xB9}));
  const auto verified_grp = rom::InspectLyraLayout(sealed_group->image.data(),
                                                   sealed_group->image.size());
  ASSERT_EQ(verified_grp.presence, rom::LyraLayoutPresence::kValid);
  for (uint8_t m : {0xB0, 0xB1, 0xB8, 0xB9}) {
    const auto r6 =
        rom::LyraLayoutRecord(verified_grp, sealed_group->image.data(),
                              sealed_group->image.size(), 6, m);
    const auto r31 =
        rom::LyraLayoutRecord(verified_grp, sealed_group->image.data(),
                              sealed_group->image.size(), 31, m);
    const auto r410 =
        rom::LyraLayoutRecord(verified_grp, sealed_group->image.data(),
                              sealed_group->image.size(), 410, m);
    const auto r411 =
        rom::LyraLayoutRecord(verified_grp, sealed_group->image.data(),
                              sealed_group->image.size(), 411, m - 0x80);
    ASSERT_TRUE(r6 && r31 && r410 && r411);
    EXPECT_TRUE(
        std::equal(kCoastSheets.begin(), kCoastSheets.end(), r6->begin()));
    EXPECT_EQ((*r31)[0], 0x1A);
    EXPECT_EQ((*r410)[0], 0x03);
    EXPECT_EQ(static_cast<uint16_t>((*r411)[4] | ((*r411)[5] << 8)), 0x2222);
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       TailMapGraphicsApplyWritesOnlyOwnedRecordsAndValidatesForZ3ed) {
  const char* rom_path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!rom_path || !std::filesystem::exists(rom_path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for full editor tail graphics test";
  auto fixture = MakeTailGraphicsTestFixture(rom_path);
  const auto root = test::UniqueTempPath("q226_apply");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  const auto saved_path = root / "out.sfc";
  WriteBytes(source, fixture.bytes);

  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  ASSERT_TRUE(
      manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
  auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(editor, nullptr);
  auto* rom = manager->GetCurrentRom();
  ASSERT_NE(rom, nullptr);
  EXPECT_FALSE(editor::NativePropertySaveTestPeer::Canvas(*editor).loaded());

  const std::vector<uint8_t> rom_before = rom->vector();
  const auto layout_before = rom->InspectLyraLayout();
  ASSERT_EQ(layout_before.presence, rom::LyraLayoutPresence::kValid);

  // Copy $2F graphics settings into $B6 draft and Apply.
  constexpr int kB6Index = 0xB6 - 0xA0;
  auto& draft = editor::NativePropertySaveTestPeer::Draft(*editor, kB6Index);
  auto copied = editor::NativePropertySaveTestPeer::CopyNativeGraphics(
      *editor, 0x2F, draft);
  ASSERT_TRUE(copied.ok()) << copied.status();
  draft = *copied;
  const std::array<uint8_t, 8> kExpectedSheets = {0x3A, 0x3B, 0x3C, 0x3D,
                                                  0x2B, 0x2C, 0x3E, 0x5B};
  EXPECT_EQ(draft.graphics_sheets, kExpectedSheets);
  EXPECT_EQ(draft.palette_set, 0x1A);

  const auto apply_status =
      editor::NativePropertySaveTestPeer::ApplyDraft(*editor, kB6Index);
  ASSERT_TRUE(apply_status.ok()) << apply_status;
  EXPECT_TRUE(rom->dirty());

  const auto& rom_after = rom->vector();
  const auto layout_after = rom->InspectLyraLayout();
  ASSERT_EQ(layout_after.presence, rom::LyraLayoutPresence::kValid)
      << layout_after.error;

  const auto b6_gfx = rom::LyraLayoutRecord(layout_after, rom_after.data(),
                                            rom_after.size(), 6, 0xB6);
  const auto b6_pal = rom::LyraLayoutRecord(layout_after, rom_after.data(),
                                            rom_after.size(), 31, 0xB6);
  ASSERT_TRUE(b6_gfx.has_value() && b6_pal.has_value());
  EXPECT_TRUE(std::equal(kExpectedSheets.begin(), kExpectedSheets.end(),
                         b6_gfx->begin()));
  EXPECT_EQ((*b6_pal)[0], 0x1A);

  // (a) Strict byte-diff check: ONLY $B6 entry 6 (8B), $B6 entry 31 (1B),
  // descriptor CRCs (entries 6 & 31 + header CRC), and SNES checksum 0x7FDC..7FDF.
  const size_t b6_e6_pc =
      static_cast<size_t>(b6_gfx->data() - rom_after.data());
  const size_t b6_e31_pc =
      static_cast<size_t>(b6_pal->data() - rom_after.data());
  const size_t crc_e6_pc = fixture.EntryPc(6) + 12;
  const size_t crc_e31_pc = fixture.EntryPc(31) + 12;
  size_t diff_bytes = 0;
  for (size_t pc = 0; pc < rom_before.size(); ++pc) {
    if (rom_before[pc] == rom_after[pc])
      continue;
    ++diff_bytes;
    const bool in_b6_e6 = (pc >= b6_e6_pc && pc < b6_e6_pc + 8);
    const bool in_b6_e31 = (pc == b6_e31_pc);
    const bool in_crc_e6 = (pc >= crc_e6_pc && pc < crc_e6_pc + 4);
    const bool in_crc_e31 = (pc >= crc_e31_pc && pc < crc_e31_pc + 4);
    const bool in_hdr_crc = (pc >= 0x14701C && pc < 0x147020);
    const bool in_snes_chk = (pc >= 0x7FDC && pc < 0x7FE0);
    EXPECT_TRUE(in_b6_e6 || in_b6_e31 || in_crc_e6 || in_crc_e31 ||
                in_hdr_crc || in_snes_chk)
        << absl::StrFormat("Unexpected modified byte at PC 0x%06X", pc);
  }
  EXPECT_GT(diff_bytes, 0u);

  // SNES LoROM internal checksum + complement invariant.
  const uint16_t complement =
      static_cast<uint16_t>(rom_after[0x7FDC] | (rom_after[0x7FDD] << 8));
  const uint16_t checksum =
      static_cast<uint16_t>(rom_after[0x7FDE] | (rom_after[0x7FDF] << 8));
  EXPECT_EQ(static_cast<uint16_t>(complement ^ checksum), 0xFFFF);

  // Protected maps ($4B $4C $53 $54, $9C) stay byte-identical across all tables.
  for (uint8_t prot : {0x4B, 0x4C, 0x53, 0x54, 0x9C}) {
    for (const auto& entry : layout_before.entries) {
      if (entry.kind != 1 && entry.id != 410 && entry.id != 411)
        continue;
      if (entry.id == 411 && prot < 0x80)
        continue;
      const size_t row = entry.id == 411 ? (prot - 0x80) : prot;
      if (row >= entry.count)
        continue;
      const size_t pc = entry.pc_address + row * entry.stride;
      EXPECT_TRUE(std::equal(rom_before.begin() + pc,
                             rom_before.begin() + pc + entry.stride,
                             rom_after.begin() + pc))
          << absl::StrFormat("Protected map $%02X table %u mutated", prot,
                             entry.id);
    }
  }

  // Toast feedback names $B6, entries 6 & 31, and resealed descriptor/checksum.
  const std::string toast_b6 =
      editor::NativePropertySaveTestPeer::Canvas(*editor).last_toast_message();
  EXPECT_NE(toast_b6.find("$B6"), std::string::npos) << toast_b6;
  EXPECT_NE(toast_b6.find("entries 6"), std::string::npos) << toast_b6;
  EXPECT_NE(toast_b6.find("31"), std::string::npos) << toast_b6;

  // (b) Save ROM and verify cold reload + z3ed CLI validation/render succeed
  // with zero "Invalid Lyra descriptor" errors.
  ASSERT_TRUE(manager->SaveRomAs(saved_path.string()).ok());
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(saved_path.string()).ok());
  EXPECT_EQ(reopened.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kValid);
  zelda3::Overworld reopened_ow(&reopened);
  ASSERT_TRUE(reopened_ow.Load(&reopened).ok());
  for (int i = 0; i < 8; ++i) {
    EXPECT_EQ(reopened_ow.overworld_map(0xB6)->custom_tileset(i),
              kExpectedSheets[i]);
  }
  EXPECT_EQ(reopened_ow.overworld_map(0xB6)->area_palette(), 0x1A);

  cli::handlers::RomInfoCommandHandler rom_info;
  std::string cli_out;
  ASSERT_TRUE(rom_info.Run({"--format=json"}, &reopened, &cli_out).ok());
  EXPECT_TRUE(
      nlohmann::json::parse(cli_out).at("overworld_format_valid").get<bool>());

  cli::OverworldValidateCommandHandler ow_validate;
  cli_out.clear();
  const auto val_status =
      ow_validate.Run({"--include-tail", "--format=json"}, &reopened, &cli_out);
  ASSERT_TRUE(val_status.ok()) << val_status << "\n" << cli_out;
  EXPECT_EQ(cli_out.find("Invalid Lyra descriptor"), std::string::npos);

  // Group policy test: Apply on child $B1 of Large group $B0/$B1/$B8/$B9
  // merges pending field deltas across sibling group drafts without refusing
  // (non-overlapping field edits from $B8 merge in; same-field conflicts give
  // precedence to the clicked target map $B1), propagates across all 4 group
  // members, clears all group pending drafts, and reverts in one Undo step.
  constexpr int kB1Index = 0xB1 - 0xA0;
  constexpr int kB8Index = 0xB8 - 0xA0;
  auto& b1_draft = editor::NativePropertySaveTestPeer::Draft(*editor, kB1Index);
  b1_draft = *copied;  // edits slots 4 & 5 -> 0x2B/0x2C and palette_set -> 0x1A
  auto& b8_draft = editor::NativePropertySaveTestPeer::Draft(*editor, kB8Index);
  b8_draft.graphics_sheets[7] = 0x5A;  // distinct field edit on sibling $B8
  b8_draft.palette_set = 0x05;         // same-field edit overridden by $B1
  const auto rom_pre_merge = rom->vector();

  const auto merge_status =
      editor::NativePropertySaveTestPeer::ApplyDraft(*editor, kB1Index);
  ASSERT_TRUE(merge_status.ok()) << merge_status;
  EXPECT_EQ(
      editor::NativePropertySaveTestPeer::Draft(*editor, kB8Index).palette_set,
      0x1A);
  const std::string group_toast =
      editor::NativePropertySaveTestPeer::Canvas(*editor).last_toast_message();
  EXPECT_NE(group_toast.find("$B0, $B1, $B8, $B9"), std::string::npos)
      << group_toast;

  const std::array<uint8_t, 8> kMergedSheets = {0x3A, 0x3B, 0x3C, 0x3D,
                                                0x2B, 0x2C, 0x3E, 0x5A};
  const auto group_layout = rom->InspectLyraLayout();
  ASSERT_EQ(group_layout.presence, rom::LyraLayoutPresence::kValid);
  for (uint8_t m : {0xB0, 0xB1, 0xB8, 0xB9}) {
    const auto rec6 =
        rom::LyraLayoutRecord(group_layout, rom->data(), rom->size(), 6, m);
    const auto rec31 =
        rom::LyraLayoutRecord(group_layout, rom->data(), rom->size(), 31, m);
    const auto rec410 =
        rom::LyraLayoutRecord(group_layout, rom->data(), rom->size(), 410, m);
    const auto rec411 = rom::LyraLayoutRecord(group_layout, rom->data(),
                                              rom->size(), 411, m - 0x80);
    ASSERT_TRUE(rec6 && rec31 && rec410 && rec411);
    EXPECT_TRUE(
        std::equal(kMergedSheets.begin(), kMergedSheets.end(), rec6->begin()));
    EXPECT_EQ((*rec31)[0], 0x1A);
    EXPECT_EQ((*rec410)[0], 0x03);
    EXPECT_EQ(static_cast<uint16_t>((*rec411)[4] | ((*rec411)[5] << 8)),
              0x2222);
  }

  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(rom->vector(), rom_pre_merge);
  ASSERT_TRUE(editor->Redo().ok());
}

TEST_F(NativeSpecialOverworldEditorTest,
       TailMapGraphicsUndoRedoRestoresExactRomAndSidecarTogether) {
  const char* rom_path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!rom_path || !std::filesystem::exists(rom_path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for full editor tail graphics test";
  auto fixture = MakeTailGraphicsTestFixture(rom_path);
  const auto root = test::UniqueTempPath("q226_undo");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  WriteBytes(source, fixture.bytes);

  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  ASSERT_TRUE(
      manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
  auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  auto* rom = manager->GetCurrentRom();
  ASSERT_NE(editor, nullptr);
  ASSERT_NE(rom, nullptr);

  constexpr int kB6Index = 0xB6 - 0xA0;
  auto& history = editor::NativePropertySaveTestPeer::History(*editor);

  // 1. Native ROM without sidecar: 1 Undo entry restores exact ROM bytes + dirty.
  const std::vector<uint8_t> rom_before_1 = rom->vector();
  ASSERT_FALSE(rom->dirty());
  ASSERT_EQ(history.UndoStackSize(), 0u);

  auto& draft1 = editor::NativePropertySaveTestPeer::Draft(*editor, kB6Index);
  const auto copied1 = editor::NativePropertySaveTestPeer::CopyNativeGraphics(
      *editor, 0x2F, draft1);
  ASSERT_TRUE(copied1.ok()) << copied1.status();
  draft1 = *copied1;
  ASSERT_TRUE(
      editor::NativePropertySaveTestPeer::ApplyDraft(*editor, kB6Index).ok());
  EXPECT_EQ(history.UndoStackSize(), 1u);
  EXPECT_TRUE(rom->dirty());
  const std::vector<uint8_t> rom_after_1 = rom->vector();
  EXPECT_NE(rom_after_1, rom_before_1);

  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(rom->vector(), rom_before_1);
  EXPECT_FALSE(rom->dirty());
  EXPECT_EQ(editor->overworld().overworld_map(0xB6)->area_palette(), 0x01);
  EXPECT_EQ(editor->overworld().overworld_map(0xB6)->custom_tileset(4), 0x47);

  ASSERT_TRUE(editor->Redo().ok());
  EXPECT_EQ(rom->vector(), rom_after_1);
  EXPECT_TRUE(rom->dirty());
  EXPECT_EQ(editor->overworld().overworld_map(0xB6)->area_palette(), 0x1A);
  EXPECT_EQ(editor->overworld().overworld_map(0xB6)->custom_tileset(4), 0x2B);

  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(rom->vector(), rom_before_1);
  history.Clear();

  // 2. Native ROM WITH sidecar document attached: 1 Undo entry restores BOTH
  // exact ROM bytes and LyraTerrainDocument authoring state together.
  core::LyraTerrainProfile profile;
  ASSERT_TRUE(
      zelda3::BindLyraTerrainSource(editor->overworld(), &profile).ok());
  auto created_doc = core::LyraTerrainDocument::Create(profile);
  ASSERT_TRUE(created_doc.ok()) << created_doc.status();
  auto sidecar = std::make_shared<core::LyraTerrainDocument>(*created_doc);
  sidecar->MarkSaved();
  editor::NativePropertySaveTestPeer::InstallSidecar(*editor, sidecar);

  const std::vector<uint8_t> rom_before_2 = rom->vector();
  const core::LyraAuthoringState authoring_before = sidecar->authoring();
  editor::NativePropertySaveTestPeer::RevertDraft(*editor, kB6Index);

  auto& draft2 = editor::NativePropertySaveTestPeer::Draft(*editor, kB6Index);
  const auto copied2 = editor::NativePropertySaveTestPeer::CopyNativeGraphics(
      *editor, 0x2F, draft2);
  ASSERT_TRUE(copied2.ok()) << copied2.status();
  draft2 = *copied2;
  draft2.message_id = 0x0142;

  ASSERT_TRUE(
      editor::NativePropertySaveTestPeer::ApplyDraft(*editor, kB6Index).ok());
  EXPECT_EQ(history.UndoStackSize(), 1u);
  const std::vector<uint8_t> rom_after_2 = rom->vector();
  const core::LyraAuthoringState authoring_after = sidecar->authoring();
  EXPECT_NE(rom_after_2, rom_before_2);
  EXPECT_NE(authoring_after, authoring_before);
  EXPECT_EQ(authoring_after.maps[kB6Index].properties.palette_set, 0x1A);
  EXPECT_EQ(authoring_after.maps[kB6Index].properties.graphics_sheets[4], 0x2B);
  EXPECT_EQ(authoring_after.maps[kB6Index].properties.message_id, 0x0142);
  EXPECT_NE(editor::NativePropertySaveTestPeer::Canvas(*editor)
                .last_toast_message()
                .find("and terrain draft"),
            std::string::npos);

  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(rom->vector(), rom_before_2);
  EXPECT_EQ(sidecar->authoring(), authoring_before);

  ASSERT_TRUE(editor->Redo().ok());
  EXPECT_EQ(rom->vector(), rom_after_2);
  EXPECT_EQ(sidecar->authoring(), authoring_after);
}

TEST_F(NativeSpecialOverworldEditorTest,
       AreaGraphicsDisabledOnTailMapsAndUnchangedOnNativePrefix) {
  const char* rom_path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!rom_path || !std::filesystem::exists(rom_path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for full editor tail graphics test";
  auto fixture = MakeTailGraphicsTestFixture(rom_path);
  const auto root = test::UniqueTempPath("q226_areagfx");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  WriteBytes(source, fixture.bytes);

  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  ASSERT_TRUE(
      manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
  auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  auto* rom = manager->GetCurrentRom();
  ASSERT_NE(editor, nullptr);
  ASSERT_NE(rom, nullptr);

  // ImGui widget disabled-state check across native prefix ($00-$9F) vs tail
  // ($A0-$BF), plus metadata paste omission of kAreaGraphics on tail maps.
  editor::OverworldMapMetadataClipboard clipboard;
  clipboard.valid = true;
  clipboard.area_graphics = 0x40;
  const auto prefix_paste = editor::BuildOverworldMetadataPasteEdits(
      0x2F, clipboard, editor::OverworldMapMetadataClipboardScope::kGraphics);
  const auto tail_paste = editor::BuildOverworldMetadataPasteEdits(
      0xA8, clipboard, editor::OverworldMapMetadataClipboardScope::kGraphics);
  EXPECT_TRUE(std::any_of(
      prefix_paste.begin(), prefix_paste.end(), [](const auto& edit) {
        return edit.field == editor::OverworldPropertyField::kAreaGraphics;
      }));
  EXPECT_FALSE(
      std::any_of(tail_paste.begin(), tail_paste.end(), [](const auto& edit) {
        return edit.field == editor::OverworldPropertyField::kAreaGraphics;
      }));

  bool opened_graphics = false;
  auto render_for_map = [&](int map_id) {
    editor->SelectMapForEditing(map_id, true);
    for (int i = 0; i < 2; ++i) {
      ImGui::EndFrame();
      ImGui::GetIO().DisplaySize = ImVec2(1920, 2400);
      gui::WidgetIdRegistry::Instance().Clear();
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(1400, 2200), ImGuiCond_Always);
      ImGui::Begin("OwAreaGfxUiCheck", nullptr,
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
      editor::NativePropertySaveTestPeer::DrawQuickProperties(*editor, map_id,
                                                              false);
      editor->DrawMapProperties();
      if (!opened_graphics) {
        for (const auto& [path, widget] :
             gui::WidgetIdRegistry::Instance().GetAllWidgets()) {
          if (widget.label == "MapGraphics") {
            ImGui::ActivateItemByID(widget.imgui_id);
            opened_graphics = true;
            break;
          }
        }
      }
      ImGui::End();
    }
  };

  for (int prefix_map : {0x00, 0x2F, 0x40, 0x80, 0x9F}) {
    render_for_map(prefix_map);
    const auto prefix_sidebar = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        "OverworldSidebar/field:AreaGfx");
    const auto prefix_toolbar = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        "OverworldToolbar/field:Graphics");
    ASSERT_TRUE(prefix_sidebar.has_value()) << std::hex << prefix_map;
    // Custom-sheet-per-map layouts hide the unused toolbar Graphics ID.
    EXPECT_FALSE(prefix_toolbar.has_value()) << std::hex << prefix_map;
    EXPECT_TRUE(prefix_sidebar->enabled) << std::hex << prefix_map;
  }

  for (int tail_map = 0xA0; tail_map < 0xC0; ++tail_map) {
    render_for_map(tail_map);
    const auto tail_sidebar = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        "OverworldSidebar/field:AreaGfx");
    const auto tail_toolbar = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        "OverworldToolbar/field:Graphics");
    const auto lyra_apply = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        "LyraMapProperties/button:Apply");
    ASSERT_TRUE(tail_sidebar.has_value()) << std::hex << tail_map;
    EXPECT_FALSE(tail_toolbar.has_value()) << std::hex << tail_map;
    ASSERT_TRUE(lyra_apply.has_value()) << std::hex << tail_map;
    EXPECT_FALSE(tail_sidebar->enabled) << std::hex << tail_map;
    EXPECT_TRUE(lyra_apply->enabled) << std::hex << tail_map;
  }
}

}  // namespace
}  // namespace yaze
