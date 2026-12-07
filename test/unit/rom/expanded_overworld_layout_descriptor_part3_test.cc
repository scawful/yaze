#include "unit/rom/expanded_overworld_layout_descriptor_test_support.h"

namespace yaze {
namespace {

using namespace expanded_overworld_layout_test_support;

TEST_F(NativeSpecialOverworldEditorTest, NormalSaveUndoFailureAndDiskReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native Save/reopen";
  for (const auto& capacity_revision : {std::pair{160, 3}, std::pair{192, 3},
                                        std::pair{160, 5}, std::pair{192, 5}}) {
    // Plain locals, not a structured binding: lambdas below capture them, and
    // the Memory Sanitizer job's clang rejects capturing a structured binding.
    const int capacity = capacity_revision.first;
    const int revision = capacity_revision.second;
    SCOPED_TRACE(absl::StrFormat("capacity%d revision%d", capacity, revision));
    const auto flags = core::FeatureFlags::get();
    auto restore_flags =
        absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
    Rom legacy;
    ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
    zelda3::Overworld reference(&legacy);
    ASSERT_TRUE(reference.Load(&legacy).ok());
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    if (revision == 5) {
      fixture.UpgradeToRevision4();
      rom::NativeOverworldAuthoringMetadata metadata;
      metadata.next_placement_id = 0x7003;
      metadata.placements = {
          {0x7001, rom::NativePlacementState::kPending,
           rom::NativeAuthoringDoorPlacement{0x8D, 10, 11, 0x0B, std::nullopt}},
          {0x7002, rom::NativePlacementState::kDeleted,
           rom::NativeAuthoringReturnPlacement{0x8E, 12, 13, 0x83,
                                               std::nullopt}}};
      fixture.AddAuthoringMetadata(metadata);
    }
    const auto root = test::UniqueTempPath("ow3");
    std::filesystem::create_directories(root);
    auto cleanup =
        absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
    const auto source = root / "in.sfc";
    const auto target = root / "out.sfc";
    WriteBytes(source, fixture.bytes);
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    const auto opened = manager->OpenRomOrProject(source.string());
    ASSERT_TRUE(opened.ok()) << opened;
    // Explicit per-ROM prototype admission, not a UI or project-file feature.
    std::optional<NativeModelSnapshot> before_initialization;
    if (revision == 5) {
      manager->GetCurrentRom()->EnableExperimentalPageTile16();
      auto* document = manager->GetCurrentRom();
      zelda3::Overworld old_model(document);
      ASSERT_TRUE(old_model.Load(document).ok());
      before_initialization = CaptureNativeModel(old_model);
      rom::NativePageTile16Initialization initialization{
          0x2C0000, 16, std::vector<uint8_t>(16 * 12, 0)};
      {
        rom::WriteFence ownership;
        ASSERT_TRUE(ownership.Allow(0x147000, 0x147400, "directory").ok());
        ASSERT_TRUE(ownership
                        .Allow(0x2C0000, 0x2C0000 + 16 * 12,
                               "caller-owned unused storage")
                        .ok());
        rom::ScopedWriteFence scoped(document, &ownership);
        const auto initialized =
            document->InitializeNativePageTile16(fixture.bytes, initialization);
        ASSERT_TRUE(initialized.ok()) << initialized;
      }
      EXPECT_EQ(ReadBytes(source), fixture.bytes);
      fixture.bytes = document->vector();
      fixture.rows = document->InspectLyraLayout();
      EXPECT_FALSE(old_model.SaveNativeTerrain().ok());
      EXPECT_EQ(document->vector(), fixture.bytes);
    }
    const auto assets =
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld);
    ASSERT_TRUE(assets.ok()) << assets;
    auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    ASSERT_NE(editor, nullptr);
    ASSERT_TRUE(editor->overworld().is_loaded());
    auto* document = manager->GetCurrentRom();
    auto& world = editor->overworld();
    const auto original_model = CaptureNativeModel(world);
    if (before_initialization)
      ExpectNativeModelPreserved(*before_initialization, world);
    editor->SetPreviewStoryState(1);
    editor->SetPreviewStoryState(2);
    const auto noop = manager->SaveRom();
    ASSERT_TRUE(noop.ok()) << noop;
    EXPECT_EQ(ReadBytes(source), fixture.bytes);
    ExpectNativeModelPreserved(original_model, world);
    const auto initial_definitions = world.tiles32_unique();
    auto cell = [&](int map) -> uint16_t& {
      return world.GetMapTiles(
          map / 64)[(map % 8) * 32 + 5][((map % 64) / 8) * 32 + 5];
    };
    std::vector<int> edited_maps =
        capacity == 192 ? std::vector<int>{0x00, 0x9F, 0xA0, 0xBF}
                        : std::vector<int>{0x00, 0x80, 0x9F};
    if (revision == 5)
      edited_maps = {0x8D};
    for (int map : edited_maps) {
      const uint16_t old = cell(map);
      const uint16_t next = old == 1 ? 2 : 1;
      const auto painted = editor->ApplyTile16Stencil(map, {{5, 5, old, next}});
      ASSERT_TRUE(painted.ok()) << std::hex << map << ": " << painted.status();
      ASSERT_EQ(*painted, 1);
      EXPECT_EQ(cell(map), next);
      ASSERT_TRUE(editor->Undo().ok());
      EXPECT_EQ(cell(map), old);
      ASSERT_TRUE(editor->Redo().ok());
      EXPECT_EQ(cell(map), next);
    }
    const std::vector<rom::NativePageTile16Definition> page_rows =
        revision == 5
            ? std::vector<rom::NativePageTile16Definition>{{0x8D,
                                                            1,
                                                            {1, 2, 3, 4}},
                                                           {0x8E,
                                                            1,
                                                            {5, 6, 7, 8}}}
            : std::vector<rom::NativePageTile16Definition>{};
    if (revision == 5) {
      // The prototype deliberately has no UI binding. Exercise its existing
      // action while using the actual manager Save path below.
      editor::OverworldPageTile16Action action(&world, {0x8D, 0x8E}, {},
                                               page_rows);
      const auto before_definition = CaptureNativeModel(world);
      ASSERT_TRUE(action.Redo().ok());
      ASSERT_TRUE(action.Undo().ok());
      EXPECT_TRUE(world.page_tile16().empty());
      ExpectNativeModelPreserved(before_definition, world);
      ASSERT_TRUE(action.Redo().ok());
      EXPECT_EQ(world.page_tile16(), page_rows);
      ExpectNativeModelPreserved(before_definition, world);
      const auto& entry = fixture.Entry(413);
      const size_t crc = fixture.EntryPc(413) + 12;
      const auto projects = [&](size_t begin, size_t end) {
        const auto ranges = world.GetProjectedWriteRanges();
        return std::any_of(ranges.begin(), ranges.end(),
                           [&](const auto& range) {
                             return range.first <= begin && range.second >= end;
                           });
      };
      EXPECT_TRUE(projects(entry.pc_address,
                           entry.pc_address + entry.count * entry.stride));
      EXPECT_TRUE(projects(crc, crc + 4));
      auto& map_save = core::FeatureFlags::get().overworld.kSaveOverworldMaps;
      map_save = false;
      EXPECT_FALSE(projects(entry.pc_address,
                            entry.pc_address + entry.count * entry.stride));
      EXPECT_FALSE(projects(crc, crc + 4));
      map_save = true;
    }
    if (revision != 5) {
      auto& definition = world.mutable_tiles16()->at(1);
      definition.tile0_.horizontal_mirror_ =
          !definition.tile0_.horizontal_mirror_;
    }
    const int property_map = world.overworld_map(capacity - 1)->parent();
    const int message = world.overworld_map(property_map)->message_id() ^
                        (revision == 5 ? 0 : 1);
    if (revision != 5)
      ASSERT_TRUE(
          editor::NativePropertySaveTestPeer::Apply(
              *editor, {capacity - 1,
                        editor::OverworldPropertyField::kMessageId, 0, message})
              .ok());
    editor->SetPreviewStoryState(1);
    if (revision == 5) {
      EXPECT_EQ(world.tiles16(), original_model.global_definitions);
    } else if (capacity == 192) {
      const int actor_map = world.overworld_map(0xBF)->parent();
      const auto actor = editor::InsertSprite(
          &world,
          ImVec2((actor_map % 8) * 512 + 16, ((actor_map % 64) / 8) * 512 + 16),
          actor_map, 1, 0x52);
      ASSERT_TRUE(actor.ok()) << actor.status();
    } else {
      auto& sprites = *world.mutable_sprites(1);
      const auto actor =
          std::find_if(sprites.begin(), sprites.end(),
                       [](const auto& value) { return value.map_id() == 2; });
      ASSERT_NE(actor, sprites.end());
      auto draft = *actor;
      draft.set_id(draft.id() ^ 1);
      ASSERT_TRUE(editor->ApplySpriteEdit(&*actor, draft).ok());
    }
    const auto expected_tile16 = world.tiles16();
    const auto expected_model = CaptureNativeModel(world);
    const std::array<zelda3::OverworldBlockset, 3> expected = {
        world.GetMapTiles(0), world.GetMapTiles(1), world.GetMapTiles(2)};
    const auto pending = document->vector();
    const auto filename = document->filename();
    {
      test::ScopedRomStagingFailure fault;
      const auto failed = manager->SaveRomAs(target.string());
      EXPECT_FALSE(failed.ok());
      EXPECT_NE(failed.message().find("staging failure injected for testing"),
                absl::string_view::npos)
          << failed;
    }
    EXPECT_EQ(document->vector(), pending);
    EXPECT_EQ(document->filename(), filename);
    EXPECT_TRUE(document->dirty());
    EXPECT_FALSE(std::filesystem::exists(target));
    EXPECT_EQ(world.tiles32_unique(), initial_definitions);
    EXPECT_EQ(world.tiles16(), expected_tile16);
    EXPECT_EQ(world.page_tile16(), page_rows);
    ExpectNativeModelPreserved(expected_model, world);
    for (int i = 0; i < 3; ++i)
      EXPECT_EQ(world.GetMapTiles(i), expected[i]);
    const auto saved = manager->SaveRomAs(target.string());
    ASSERT_TRUE(saved.ok()) << saved;
    EXPECT_FALSE(document->dirty());
    const auto persisted = ReadBytes(target);
    EXPECT_EQ(ReadBytes(source), fixture.bytes);
    EXPECT_NE(persisted, fixture.bytes);
    auto mutable_byte = [&](size_t pc) {
      if ((pc >= 0x1794D && pc < 0x1794D + 480) ||
          (pc >= 0x17B2D && pc < 0x17B2D + 480) ||
          (pc >= 0x14701C && pc < 0x147020))
        return true;
      for (size_t i = 0; i < fixture.rows.entries.size(); ++i) {
        const auto& e = fixture.rows.entries[i];
        const bool changed_domain =
            revision == 5
                ? (e.id == 20 || e.id == 21 || (e.id >= 210 && e.id <= 213) ||
                   (e.id >= 401 && e.id <= 404) || e.id == 413)
                : ((e.id >= 16 && e.id <= 21) || e.id == 100 ||
                   (e.id >= 210 && e.id <= 213) ||
                   (e.id >= 400 && e.id <= 404));
        if (changed_domain) {
          if (pc >= e.pc_address && pc < e.pc_address + e.count * e.stride)
            return true;
          if (pc >= 0x147020 + i * 16 + 12 && pc < 0x147020 + i * 16 + 16)
            return true;
        }
      }
      if (revision != 5 && ((pc >= 0x4C881 && pc < 0x4D62E) ||
                            (pc >= 0x141438 && pc < 0x1417F8)))
        return true;
      if (revision != 5 && property_map < 160 &&
          pc >= 0x1417F8 + property_map * 2 &&
          pc < 0x1417F8 + property_map * 2 + 2)
        return true;
      return false;
    };
    for (size_t pc = 0; pc < persisted.size(); ++pc)
      if (persisted[pc] != fixture.bytes[pc])
        ASSERT_TRUE(mutable_byte(pc)) << std::hex << pc;
    const auto second = manager->SaveRom();
    ASSERT_TRUE(second.ok()) << second;
    EXPECT_EQ(ReadBytes(target), persisted);
    // Geometry cannot be masked by disabling its property writer. It must
    // stay pending and refuse publication until the coupled edit is valid.
    auto* map = world.mutable_overworld_map(capacity - 1);
    const auto old_size = map->area_size();
    map->SetAreaSize(old_size == zelda3::AreaSizeEnum::SmallArea
                         ? zelda3::AreaSizeEnum::LargeArea
                         : zelda3::AreaSizeEnum::SmallArea);
    EXPECT_FALSE(manager->SaveRom().ok());
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = false;
    const auto disabled = manager->SaveRom();
    EXPECT_FALSE(disabled.ok()) << disabled;
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
    EXPECT_FALSE(manager->SaveRom().ok());
    EXPECT_EQ(ReadBytes(target), persisted);
    manager.reset();
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
    if (revision == 5)
      reopened.EnableExperimentalPageTile16();
    ASSERT_EQ(reopened.InspectLyraLayout().presence,
              rom::LyraLayoutPresence::kValid);
    zelda3::Overworld fresh(&reopened);
    const auto loaded = fresh.Load(&reopened);
    ASSERT_TRUE(loaded.ok()) << loaded;
    EXPECT_EQ(fresh.materialized_map_count(), capacity);
    EXPECT_EQ(fresh.overworld_map(property_map)->message_id(), message);
    EXPECT_EQ(fresh.tiles16(), expected_tile16);
    EXPECT_EQ(fresh.page_tile16(), page_rows);
    ExpectNativeModelPreserved(expected_model, fresh);
    for (int i = 0; i < 3; ++i)
      EXPECT_EQ(fresh.GetMapTiles(i), expected[i]);
    EXPECT_EQ(reopened.vector(), persisted);
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       AreaResizePreservesRawProfilesSpritesUndoAndDiskReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native area editing";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kSaveOverworldMaps = false;
  core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
  core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  for (bool dormant_conflict : {false, true}) {
    SCOPED_TRACE(dormant_conflict);
    NativeDirectoryFixture fixture;
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    for (int parent : {0xB0, 0xB8}) {
      fixture.bytes[fixture.Entry(7).pc_address + parent] = parent;
      fixture.bytes[fixture.Entry(7).pc_address + parent + 1] = parent;
      fixture.bytes[fixture.Entry(30).pc_address + parent] = 2;
      fixture.bytes[fixture.Entry(30).pc_address + parent + 1] = 2;
    }
    fixture.bytes[fixture.Entry(27).pc_address + 0xB1] ^= 1;
    fixture.bytes[fixture.Entry(31).pc_address + 0xB1] = 1;
    fixture.bytes[fixture.Entry(32).pc_address + 0xB1] = 7;
    fixture.bytes[fixture.Entry(33).pc_address + 0xB1] = 8;
    fixture.Entry(100).count = 64;
    const size_t pool = fixture.Entry(100).pc_address;
    const std::vector<uint8_t> top = {14,   0x80 | 23, 0x52, 21,   15,
                                      0x52, 12,        40,   0x52, 0xFF};
    const std::vector<uint8_t> bottom = {0x40 | 11, 13,   0x52, 13,
                                         37,        0x52, 0xFF};
    std::copy(top.begin(), top.end(), fixture.bytes.begin() + pool + 1);
    std::copy(bottom.begin(), bottom.end(), fixture.bytes.begin() + pool + 11);
    fixture.Word(fixture.Entry(17).pc_address + 0xB0 * 2, 0x8001);
    fixture.Word(fixture.Entry(17).pc_address + 0xB8 * 2, 0x800B);
    if (dormant_conflict) {
      const std::array<uint8_t, 4> dormant = {1, 1, 0x53, 0xFF};
      std::copy(dormant.begin(), dormant.end(),
                fixture.bytes.begin() + pool + 18);
      fixture.Word(fixture.Entry(17).pc_address + 0xB1 * 2, 0x8012);
      // Same world pixels/code/flags, but owned by an unrelated area. Its
      // offscreen placement is not evidence that B1's dormant actor survived.
      const std::array<uint8_t, 4> unrelated = {33, 1, 0x53, 0xFF};
      std::copy(unrelated.begin(), unrelated.end(),
                fixture.bytes.begin() + pool + 22);
      fixture.Word(fixture.Entry(17).pc_address + 0xA9 * 2, 0x8016);
    }
    fixture.Seal();
    const auto root = test::UniqueTempPath("owarea");
    std::filesystem::create_directories(root);
    auto cleanup =
        absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
    const auto source = root / "in.sfc", target = root / "out.sfc";
    WriteBytes(source, fixture.bytes);
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    auto& world = editor->overworld();
    auto* document = manager->GetCurrentRom();
    const auto before = world.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(before.ok()) << before.status();
    using Field = editor::OverworldPropertyField;
    auto resize = [&](zelda3::AreaSizeEnum size) {
      return editor::NativePropertySaveTestPeer::Apply(
          *editor, {0xB0, Field::kAreaSize, 0, static_cast<int>(size)});
    };
    if (dormant_conflict) {
      const auto refused = resize(zelda3::AreaSizeEnum::SmallArea);
      EXPECT_FALSE(refused.ok());
      EXPECT_NE(refused.message().find("distinct dormant sprites"),
                absl::string_view::npos)
          << refused;
      const auto unchanged = world.CaptureNativeAreaSnapshot();
      ASSERT_TRUE(unchanged.ok());
      EXPECT_EQ(*unchanged, *before);
      EXPECT_EQ(document->vector(), fixture.bytes);
      EXPECT_FALSE(document->dirty());
      continue;
    }
    {
      ScopedRomReadOnly readonly(*document);
      EXPECT_FALSE(resize(zelda3::AreaSizeEnum::LargeArea).ok());
    }
    ASSERT_TRUE(resize(zelda3::AreaSizeEnum::LargeArea).ok());
    const auto large = world.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(large.ok()) << large.status();
    EXPECT_EQ(large->profiles, before->profiles);
    EXPECT_EQ(document->vector(), fixture.bytes);
    for (int member : {0xB0, 0xB1, 0xB8, 0xB9})
      EXPECT_EQ(world.overworld_map(member)->parent(), 0xB0);
    ASSERT_TRUE(editor->Undo().ok());
    auto undone = world.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(undone.ok());
    EXPECT_EQ(*undone, *before);
    EXPECT_EQ(world.overworld_map(0xB8)->area_size(),
              zelda3::AreaSizeEnum::WideArea);
    ASSERT_TRUE(editor->Redo().ok());
    auto redone = world.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(redone.ok());
    EXPECT_EQ(*redone, *large);
    core::FeatureFlags::get().overworld.kSaveOverworldSprites = false;
    EXPECT_FALSE(manager->SaveRomAs(target.string()).ok());
    EXPECT_EQ(document->vector(), fixture.bytes);
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = false;
    EXPECT_FALSE(manager->SaveRomAs(target.string()).ok());
    EXPECT_TRUE(document->dirty());
    EXPECT_EQ(document->vector(), fixture.bytes);
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
    core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
    {
      test::ScopedRomStagingFailure fault;
      EXPECT_FALSE(manager->SaveRomAs(target.string()).ok());
    }
    EXPECT_EQ(document->vector(), fixture.bytes);
    const auto saved = manager->SaveRomAs(target.string());
    ASSERT_TRUE(saved.ok()) << saved;
    const auto persisted = ReadBytes(target);
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
    zelda3::Overworld fresh(&reopened);
    ASSERT_TRUE(fresh.Load(&reopened).ok());
    const auto fresh_snapshot = fresh.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(fresh_snapshot.ok()) << fresh_snapshot.status();
    EXPECT_EQ(fresh_snapshot->geometry, large->geometry);
    EXPECT_EQ(fresh_snapshot->profiles, before->profiles);
    const auto packed = zelda3::ReadOverworldSpriteList(
        reopened, reopened.InspectLyraLayout(), 1, 0xB0);
    ASSERT_TRUE(packed.ok()) << packed.status();
    EXPECT_EQ(*packed, (std::vector<uint8_t>{14, 0x80 | 23, 0x52, 21, 15, 0x52,
                                             12, 40, 0x52, 0x40 | 43, 13, 0x52,
                                             45, 37, 0x52, 0xFF}));
    const auto cold_split =
        fresh.ConfigureMultiAreaMap(0xB0, zelda3::AreaSizeEnum::SmallArea);
    ASSERT_TRUE(cold_split.ok()) << cold_split;
    EXPECT_EQ(fresh.overworld_map(0xB1)->area_music(0), 7);
    const auto second = manager->SaveRom();
    ASSERT_TRUE(second.ok()) << second;
    EXPECT_EQ(ReadBytes(target), persisted);
    ASSERT_TRUE(editor->Undo().ok());
    EXPECT_TRUE(document->dirty());
    EXPECT_EQ(nlohmann::json::parse(manager->ExecuteEditorControl(
                  R"({"command":"status"})"))["state"]["unsaved"],
              true);
    ASSERT_TRUE(manager->SaveRom().ok());
    ASSERT_TRUE(editor->Redo().ok());
    EXPECT_TRUE(document->dirty());
    ASSERT_TRUE(manager->SaveRom().ok());
    EXPECT_EQ(ReadBytes(target), persisted);
    // A split restores the raw child selector/music values rather than copying
    // the former parent's effective settings into the new gameplay area.
    const auto split = resize(zelda3::AreaSizeEnum::SmallArea);
    ASSERT_TRUE(split.ok()) << split;
    EXPECT_EQ(world.overworld_map(0xB1)->area_graphics(),
              before->profiles[0xB1].graphics);
    EXPECT_EQ(world.overworld_map(0xB1)->area_music(0), 7);
    EXPECT_EQ(world.overworld_map(0xB1)->area_music(1), 8);
    ASSERT_TRUE(editor->Undo().ok());
    ASSERT_TRUE(manager->SaveRom().ok());
    EXPECT_EQ(ReadBytes(target), persisted);
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       PropertyOnlySaveFailureRetryUndoAndFreshReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native property Save/reopen";
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    const auto flags = core::FeatureFlags::get();
    auto restore_flags =
        absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
    core::FeatureFlags::get().overworld.kSaveOverworldMaps = false;
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
    Rom legacy;
    ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
    zelda3::Overworld reference(&legacy);
    ASSERT_TRUE(reference.Load(&legacy).ok());
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    const int last = capacity - 1;
    const int owner = fixture.bytes[fixture.Entry(7).pc_address + last];
    fixture.bytes[fixture.Entry(3).pc_address + owner] |= 0xA0;
    fixture.Seal();
    const auto root = test::UniqueTempPath("owp");
    std::filesystem::create_directories(root);
    auto cleanup =
        absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
    const auto source = root / "in.sfc", target = root / "out.sfc";
    WriteBytes(source, fixture.bytes);
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    auto& world = editor->overworld();
    auto* document = manager->GetCurrentRom();
    auto* map = world.mutable_overworld_map(owner);
    const uint16_t old_message = world.overworld_map(owner)->message_id();
    auto apply = [&](editor::OverworldPropertyField field, int value,
                     int index = 0) {
      return editor::NativePropertySaveTestPeer::Apply(
          *editor, {last, field, index, value});
    };
    using Field = editor::OverworldPropertyField;
    {
      ScopedRomReadOnly read_only(*document);
      EXPECT_FALSE(apply(Field::kMessageId, old_message ^ 1).ok());
      EXPECT_EQ(map->message_id(), old_message);
      EXPECT_EQ(document->vector(), fixture.bytes);
    }
    EXPECT_FALSE(apply(Field::kMosaic, 1).ok());
    ASSERT_TRUE(apply(Field::kMessageId, old_message ^ 1).ok());
    const uint8_t palette = map->main_palette() ^ 1;
    ASSERT_TRUE(apply(Field::kMainPalette, palette).ok());
    const uint16_t background = map->area_specific_bg_color() ^ 1;
    ASSERT_TRUE(apply(Field::kAreaSpecificBgColor, background).ok());
    const uint8_t graphic = map->custom_tileset(0) == 0x3A ? 0x3B : 0x3A;
    ASSERT_TRUE(apply(Field::kCustomTileset, graphic).ok());
    ASSERT_TRUE(apply(Field::kMosaicExpanded, !map->mosaic_expanded()[0]).ok());
    const int music = map->area_music(0) ^ 1;
    ASSERT_TRUE(apply(Field::kMusic, music).ok());
    if (capacity == 192)
      ASSERT_TRUE(apply(Field::kMusic, music ^ 2, 1).ok());
    EXPECT_EQ(document->vector(), fixture.bytes);
    const auto mosaic = map->mosaic_expanded();
    const auto projected = world.GetProjectedWriteRanges();
    const auto pending = document->vector();
    const auto filename = document->filename();
    {
      ScopedRomReadOnly read_only(*document);
      EXPECT_FALSE(manager->SaveRomAs(target.string()).ok());
    }
    {
      test::ScopedRomStagingFailure fault;
      const auto failed = manager->SaveRomAs(target.string());
      EXPECT_FALSE(failed.ok());
      EXPECT_NE(failed.message().find("staging failure injected for testing"),
                absl::string_view::npos)
          << failed;
    }
    EXPECT_EQ(document->vector(), pending);
    EXPECT_EQ(document->filename(), filename);
    EXPECT_TRUE(document->dirty());
    EXPECT_FALSE(std::filesystem::exists(target));
    EXPECT_EQ(map->main_palette(), palette);
    EXPECT_EQ(world.overworld_map(owner)->message_id(), old_message ^ 1);
    const auto saved = manager->SaveRomAs(target.string());
    ASSERT_TRUE(saved.ok()) << saved;
    auto persisted = ReadBytes(target);
    EXPECT_FALSE(document->dirty());
    EXPECT_NE(persisted, fixture.bytes);
    EXPECT_EQ(persisted[fixture.Entry(3).pc_address + owner] & 0xF0, 0xA0);
    for (size_t pc = 0; pc < persisted.size(); ++pc) {
      if (persisted[pc] != fixture.bytes[pc])
        ASSERT_TRUE(std::any_of(
            projected.begin(), projected.end(),
            [pc](const auto& r) { return pc >= r.first && pc < r.second; }))
            << std::hex << pc;
    }
    const auto& definitions = fixture.Entry(400);
    EXPECT_TRUE(std::equal(fixture.bytes.begin() + definitions.pc_address,
                           fixture.bytes.begin() + definitions.pc_address +
                               definitions.count * definitions.stride,
                           persisted.begin() + definitions.pc_address));
    const size_t message_at = owner < 160
                                  ? 0x1417F8 + owner * 2
                                  : fixture.Entry(19).pc_address + owner * 2;
    EXPECT_EQ(persisted[message_at] | (persisted[message_at + 1] << 8),
              old_message ^ 1);
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = false;
    ASSERT_TRUE(apply(Field::kMessageId, old_message ^ 2).ok());
    ASSERT_TRUE(manager->SaveRom().ok());
    EXPECT_EQ(ReadBytes(target), persisted);
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
    ASSERT_TRUE(manager->SaveRom().ok());
    persisted = ReadBytes(target);
    EXPECT_EQ(persisted[message_at] | (persisted[message_at + 1] << 8),
              old_message ^ 2);
    ASSERT_TRUE(editor->Undo().ok());
    ASSERT_TRUE(manager->SaveRom().ok());
    persisted = ReadBytes(target);
    EXPECT_EQ(persisted[message_at] | (persisted[message_at + 1] << 8),
              old_message ^ 1);
    ASSERT_TRUE(editor->Redo().ok());
    ASSERT_TRUE(manager->SaveRom().ok());
    persisted = ReadBytes(target);
    ASSERT_TRUE(manager->SaveRom().ok());
    EXPECT_EQ(ReadBytes(target), persisted);
    EXPECT_EQ(ReadBytes(source), fixture.bytes);
    manager.reset();
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
    zelda3::Overworld fresh(&reopened);
    const auto loaded = fresh.Load(&reopened);
    ASSERT_TRUE(loaded.ok()) << loaded;
    EXPECT_EQ(fresh.overworld_map(owner)->message_id(), old_message ^ 2);
    EXPECT_EQ(fresh.overworld_map(owner)->main_palette(), palette);
    EXPECT_EQ(fresh.overworld_map(owner)->area_specific_bg_color(), background);
    EXPECT_EQ(fresh.overworld_map(owner)->custom_tileset(0), graphic);
    EXPECT_EQ(fresh.overworld_map(owner)->mosaic_expanded(), mosaic);
    EXPECT_EQ(fresh.overworld_map(owner)->area_music(0), music);
    if (capacity == 192)
      EXPECT_EQ(fresh.overworld_map(owner)->area_music(1), music ^ 2);
    EXPECT_EQ(reopened.vector(), persisted);
  }
}

class LyraA0EditorTest : public test::HeadlessEditorTest {};

TEST_F(LyraA0EditorTest, CanvasBrushTargetsA0AndRefusesA1) {
  Rom loaded;
  ASSERT_TRUE(
      loaded.LoadFromData(ReadBytes("EXPANDED_OVERWORLD_WRITABLE_A0.bin"))
          .ok());
  editor::EditorDependencies deps;
  deps.rom = &loaded;
  deps.renderer = renderer_.get();
  deps.window_manager = window_manager_.get();
  auto editor = std::make_unique<editor::OverworldEditor>(&loaded, deps);
  editor->SetGameData(nullptr);
  editor->Initialize();
  ASSERT_TRUE(editor->Load().ok());
  editor->ow_map_canvas().set_global_scale(1.0f);
  auto frame = [&] {
    ImGui::EndFrame();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1200, 900), ImGuiCond_Always);
    ImGui::Begin("Lyra pilot canvas", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
    gui::WidgetIdRegistry::Instance().Clear();
    editor->DrawOverworldCanvas();
    ImGui::End();
  };
  auto click = [&](ImVec2 point) {
    ImGui::GetIO().AddMousePosEvent(point.x, point.y);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    frame();
  };
  frame();
  frame();
  editor->JumpToMap(0xA0);
  frame();
  frame();
  const auto radio = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
      "OverworldLyra/radio:BlockingBorder");
  ASSERT_TRUE(radio.has_value());
  ASSERT_TRUE(radio->bounds.valid);
  click(ImVec2((radio->bounds.min_x + radio->bounds.max_x) / 2,
               (radio->bounds.min_y + radio->bounds.max_y) / 2));
  const auto initial = editor->overworld().lyra_a0_tiles();
  const auto canvas_point = [&](int map, int x, int y) {
    const auto& canvas = editor->ow_map_canvas();
    const auto origin = canvas.zero_point();
    const auto scroll = canvas.scrolling();
    const float scale = canvas.global_scale();
    return ImVec2(
        origin.x + scroll.x + ((map & 7) * 512 + x * 32 + 16) * scale,
        origin.y + scroll.y + (((map & 63) / 8) * 512 + y * 32 + 16) * scale);
  };
  click(canvas_point(0xA0, 5, 5));
  auto expected = initial;
  expected[5 * 16 + 5] = 0x20B2;
  ASSERT_EQ(editor->overworld().lyra_a0_tiles(), expected);
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(editor->overworld().lyra_a0_tiles(), initial);
  ASSERT_TRUE(editor->Redo().ok());
  EXPECT_EQ(editor->overworld().lyra_a0_tiles(), expected);
  const auto world_before_a1 = editor->overworld().GetMapTiles(2);
  click(canvas_point(0xA1, 5, 5));
  EXPECT_EQ(editor->overworld().GetMapTiles(2), world_before_a1);
  EXPECT_EQ(editor->overworld().lyra_a0_tiles(), expected);
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(editor->overworld().lyra_a0_tiles(), initial);
  EXPECT_FALSE(editor->Undo().ok());  // A1 click did not add history.
}

TEST_F(LyraA0EditorTest, EditorMutationUndoSaveAsAndFreshReopenPreserveRom) {
  const auto original = ReadBytes("EXPANDED_OVERWORLD_WRITABLE_A0.bin");
  const auto source = test::UniqueTempPath("lyra_a0_editor_source", ".sfc");
  const auto target = test::UniqueTempPath("lyra_a0_editor_saved", ".sfc");
  WriteBytes(source, original);
  const auto cleanup = absl::MakeCleanup([&] {
    std::error_code error;
    std::filesystem::remove(source, error);
    EXPECT_FALSE(error) << source.string() << ": " << error.message();
    error.clear();
    std::filesystem::remove(target, error);
    EXPECT_FALSE(error) << target.string() << ": " << error.message();
  });
  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(editor, nullptr);
  // Synthetic graphics intentionally stay blank; this tests real editor/model
  // mutations and coordinated Save As, not art or runtime acceptance.
  editor->SetGameData(nullptr);
  editor->Initialize();
  ASSERT_TRUE(editor->Load().ok());
  ASSERT_TRUE(editor->lyra_a0_terrain_writable());
  const auto initial_tiles = editor->overworld().lyra_a0_tiles();
  ASSERT_EQ(initial_tiles[5 * 16 + 5], 0x2103);
  EXPECT_EQ(editor->overworld().GetMapTiles(2)[10][138], 1);
  EXPECT_FALSE(editor->PaintLyraA0Terrain(0xA1, 5, 5, 0x20B2).ok());
  EXPECT_FALSE(editor->PaintLyraA0Terrain(0xC0, 5, 5, 0x20B2).ok());
  EXPECT_FALSE(editor->PaintLyraA0Terrain(0xA0, 7, 7, 0x20B2).ok());
  EXPECT_FALSE(editor->PaintLyraA0Terrain(0xA0, 5, 5, 0x7FFF).ok());
  EXPECT_TRUE(editor->GetUndoDescription().empty());
  ASSERT_TRUE(editor->PaintLyraA0Terrain(0xA0, 5, 5, 0x2103).ok());
  EXPECT_TRUE(editor->GetUndoDescription().empty());
  ASSERT_TRUE(editor->PaintLyraA0Terrain(0xA0, 5, 5, 0x20B2).ok());
  EXPECT_EQ(editor->overworld().GetMapTiles(2)[10][138], 2);
  EXPECT_TRUE(manager->GetCurrentRom()->dirty());
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(editor->overworld().lyra_a0_tiles(), initial_tiles);
  EXPECT_EQ(editor->overworld().GetMapTiles(2)[10][138], 1);
  ASSERT_TRUE(editor->Redo().ok());
  EXPECT_EQ(editor->overworld().GetMapTiles(2)[10][138], 2);
  const auto expected_tiles = editor->overworld().lyra_a0_tiles();
  EXPECT_FALSE(editor->Save().ok());
  EXPECT_FALSE(manager->SaveRom().ok());
  const auto saved = manager->SaveRomAs(target.string());
  ASSERT_TRUE(saved.ok()) << saved;
  EXPECT_EQ(ReadBytes(source), original);
  const auto persisted = ReadBytes(target);
  ASSERT_EQ(persisted.size(), original.size());
  EXPECT_NE(persisted, original);
  EXPECT_EQ(DecodePilotLiterals(persisted), expected_tiles);
  for (size_t pc = 0; pc < original.size(); ++pc) {
    if (!PilotWriteOwns(pc))
      ASSERT_EQ(persisted[pc], original[pc]) << "Unowned PC " << std::hex << pc;
  }
  EXPECT_FALSE(manager->GetCurrentRom()->dirty());
  manager.reset();  // Destroy the entire saving editor session before reopen.
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
  auto fresh = std::make_unique<editor::OverworldEditor>(&reopened);
  fresh->Initialize();
  ASSERT_TRUE(fresh->Load().ok());
  EXPECT_EQ(fresh->overworld().lyra_a0_tiles(), expected_tiles);
  EXPECT_EQ(fresh->overworld().GetMapTiles(2)[10][138], 2);
  EXPECT_FALSE(fresh->Undo().ok());
  EXPECT_FALSE(reopened.CheckLayoutWritable().ok());
}

TEST_F(LyraA0EditorTest, OwnedPilotEditorSaveAsArtifact) {
  const char* input_path = std::getenv("YAZE_LYRA_PILOT_INPUT");
  const char* output_path = std::getenv("YAZE_LYRA_PILOT_OUTPUT");
  if (input_path == nullptr || output_path == nullptr) {
    GTEST_SKIP()
        << "Requires explicit owned offline pilot input and new output paths";
  }
  const std::filesystem::path source(input_path);
  const std::filesystem::path target(output_path);
  ASSERT_FALSE(std::filesystem::exists(target));
  ASSERT_FALSE(std::filesystem::exists(target.string() + ".json"));
  const auto original = ReadBytes(source);
  ASSERT_FALSE(original.empty());
  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  auto* loaded_rom = manager->GetCurrentRom();
  ASSERT_FALSE(loaded_rom->has_copier_header());
  ASSERT_TRUE(loaded_rom->InspectLyraLayout().a0_terrain_write_supported);
  auto* game_data = manager->GetCurrentGameData();
  ASSERT_NE(game_data, nullptr);
  const auto assets = zelda3::LoadGameData(*loaded_rom, *game_data);
  ASSERT_TRUE(assets.ok()) << assets;
  auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  ASSERT_NE(editor, nullptr);
  editor->SetGameData(game_data);
  editor->Initialize();
  ASSERT_TRUE(editor->Load().ok());
  editor->SelectMapForEditing(0xA0, false);
  ASSERT_TRUE(editor->map_bitmap(0xA0).is_active());
  const auto initial_tiles = editor->overworld().lyra_a0_tiles();
  ASSERT_EQ(initial_tiles[5 * 16 + 5], 0x2103);
  std::vector<uint8_t> before_pixels(
      editor->map_bitmap(0xA0).data(),
      editor->map_bitmap(0xA0).data() + 512 * 512);
  ASSERT_TRUE(editor->PaintLyraA0Terrain(0xA0, 5, 5, 0x20B2).ok());
  std::vector<uint8_t> authored_pixels(
      editor->map_bitmap(0xA0).data(),
      editor->map_bitmap(0xA0).data() + 512 * 512);
  EXPECT_NE(authored_pixels, before_pixels);
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(editor->overworld().lyra_a0_tiles(), initial_tiles);
  EXPECT_EQ(std::memcmp(editor->map_bitmap(0xA0).data(), before_pixels.data(),
                        before_pixels.size()),
            0);
  ASSERT_TRUE(editor->Redo().ok());
  const auto expected_tiles = editor->overworld().lyra_a0_tiles();
  EXPECT_EQ(expected_tiles[5 * 16 + 5], 0x20B2);
  EXPECT_EQ(std::memcmp(editor->map_bitmap(0xA0).data(), authored_pixels.data(),
                        authored_pixels.size()),
            0);
  const auto save = manager->SaveRomAs(target.string());
  ASSERT_TRUE(save.ok()) << save;
  EXPECT_EQ(ReadBytes(source), original);
  const auto persisted = ReadBytes(target);
  ASSERT_EQ(persisted.size(), original.size());
  EXPECT_EQ(DecodePilotLiterals(persisted), expected_tiles);
  size_t changed_bytes = 0;
  for (size_t pc = 0; pc < original.size(); ++pc) {
    if (!PilotWriteOwns(pc))
      ASSERT_EQ(persisted[pc], original[pc]) << "Unowned PC " << std::hex << pc;
    changed_bytes += original[pc] != persisted[pc];
  }
  ASSERT_GT(changed_bytes, 0u);
  manager.reset();
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
  auto fresh_data = std::make_unique<zelda3::GameData>(&reopened);
  ASSERT_TRUE(zelda3::LoadGameData(reopened, *fresh_data).ok());
  auto fresh = std::make_unique<editor::OverworldEditor>(&reopened);
  fresh->SetGameData(fresh_data.get());
  fresh->Initialize();
  ASSERT_TRUE(fresh->Load().ok());
  fresh->SelectMapForEditing(0xA0, false);
  EXPECT_EQ(fresh->overworld().lyra_a0_tiles(), expected_tiles);
  EXPECT_EQ(std::memcmp(fresh->map_bitmap(0xA0).data(), authored_pixels.data(),
                        authored_pixels.size()),
            0);
  EXPECT_FALSE(fresh->Undo().ok());
  const nlohmann::json receipt = {{"input_path", source.string()},
                                  {"output_path", target.string()},
                                  {"map", 0xA0},
                                  {"tile32_x", 5},
                                  {"tile32_y", 5},
                                  {"before_tile32", 0x2103},
                                  {"after_tile32", 0x20B2},
                                  {"changed_bytes", changed_bytes},
                                  {"unowned_bytes_preserved", true},
                                  {"runtime_verified", false}};
  std::ofstream out(target.string() + ".json");
  ASSERT_TRUE(out.good());
  out << receipt.dump(2) << '\n';
  ASSERT_TRUE(out.good());
}

TEST(LyraLayoutDescriptorTest, ShortAndUnrelatedImagesAreNotAttributed) {
  std::vector<uint8_t> short_rom(0x100000, 0x77);
  EXPECT_EQ(rom::InspectLyraLayout(short_rom.data(), short_rom.size()).presence,
            rom::LyraLayoutPresence::kAbsent);
  std::vector<uint8_t> other_hack(0x200000, 0x55);
  EXPECT_EQ(
      rom::InspectLyraLayout(other_hack.data(), other_hack.size()).presence,
      rom::LyraLayoutPresence::kAbsent);
}

TEST(LyraLayoutDescriptorTest, PortableVectorsPreserveProductCompatibility) {
  const auto dir = FixtureDir();
  nlohmann::json cases;
  if (dir.empty()) {
    cases = nlohmann::json::parse(test::expanded_overworld::kCases)["cases"];
  } else {
    std::ifstream in(dir / "editor_cases.json");
    ASSERT_TRUE(in.good());
    cases = nlohmann::json::parse(in)["cases"];
  }
  ASSERT_EQ(cases.size(), 16u);
  for (const auto& item : cases) {
    const std::string name = item["name"];
    SCOPED_TRACE(name);
    auto bytes = ReadBytes(dir / item["base"].get<std::string>());
    ASSERT_FALSE(bytes.empty());
    for (const auto& patch : item["patches"]) {
      const size_t pc = patch["pc"];
      const std::string hex = patch["hex"];
      ASSERT_EQ(hex.size() % 2, 0u);
      ASSERT_LE(pc + hex.size() / 2, bytes.size());
      for (size_t i = 0; i < hex.size(); i += 2) {
        bytes[pc + i / 2] =
            static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16));
      }
    }
    if (!item["truncate_to"].is_null()) {
      bytes.resize(item["truncate_to"].get<size_t>());
    }
    const auto result = rom::InspectLyraLayout(bytes.data(), bytes.size());
    const std::string expected = item["expected"];
    if (expected == "supported_offline_inspection_only") {
      EXPECT_EQ(result.presence, rom::LyraLayoutPresence::kValid);
      EXPECT_EQ(result.revision, 1);
      EXPECT_EQ(result.capacity, 192);
      EXPECT_EQ(result.active_count, 160);
      EXPECT_FALSE(result.write_supported);
      EXPECT_EQ(result.entries.size(), 35u);
    } else if (expected == "legacy_160" ||
               name == "old_tail_marker_without_descriptor") {
      // The descriptor parser leaves the older EA family to Yaze. A marker
      // alone identifies that family but cannot validate its runtime tables.
      EXPECT_EQ(result.presence, rom::LyraLayoutPresence::kAbsent);
      if (name == "old_tail_marker_without_descriptor") {
        Rom older;
        ASSERT_TRUE(older.LoadFromData(bytes).ok());
        const auto profile = zelda3::DetectOverworldRomProfile(older);
        EXPECT_EQ(profile.layout_kind,
                  zelda3::OverworldRomProfile::LayoutKind::kOlderTailEa);
        EXPECT_EQ(profile.editable_map_count, 160);
        EXPECT_FALSE(profile.has_tail_map_expansion);
        const auto layout = zelda3::InspectOverworldLayout(
            older, zelda3::OverworldLayoutOptions::Defaults());
        EXPECT_FALSE(
            layout
                .CheckOperation(zelda3::OverworldLayoutDomain::kTerrainPointers,
                                zelda3::OverworldLayoutOperation::kSerialize,
                                -1, 0)
                .ok());
      }
    } else {
      EXPECT_EQ(result.presence, rom::LyraLayoutPresence::kInvalid)
          << result.error;
      EXPECT_FALSE(result.write_supported);
      Rom malformed;
      ASSERT_TRUE(malformed.LoadFromData(bytes).ok());
      EXPECT_FALSE(malformed.CheckLayoutWritable().ok());
      const auto profile = zelda3::DetectOverworldRomProfile(malformed);
      EXPECT_EQ(profile.layout_kind,
                zelda3::OverworldRomProfile::LayoutKind::kLyraOffline);
      zelda3::Overworld overworld(&malformed);
      EXPECT_FALSE(overworld.Load(&malformed).ok());
    }
  }
}

TEST(LyraLayoutDescriptorTest, HeaderedImageAndTwoSessionsKeepSavePolicy) {
  const auto dir = FixtureDir();
  const auto offline = ReadBytes(dir / "OFFLINE_ONLY.bin");
  const auto legacy = ReadBytes(dir / "legacy_160_input.bin");
  ASSERT_FALSE(offline.empty());
  ASSERT_FALSE(legacy.empty());
  Rom lyra;
  std::vector<uint8_t> headered(0x200, 0);
  headered.insert(headered.end(), offline.begin(), offline.end());
  ASSERT_TRUE(lyra.LoadFromData(headered).ok());
  EXPECT_TRUE(lyra.has_copier_header());
  ASSERT_EQ(lyra.InspectLyraLayout().presence, rom::LyraLayoutPresence::kValid);
  Rom copied = lyra;
  EXPECT_FALSE(copied.CheckLayoutWritable().ok());
  copied.Close();
  EXPECT_TRUE(copied.CheckLayoutWritable().ok());
  zelda3::Overworld overworld(&lyra);
  EXPECT_FALSE(overworld.Load(&lyra).ok());
  EXPECT_TRUE(overworld.LoadLyraTerrainPreview(&lyra).ok());
  EXPECT_TRUE(overworld.is_lyra_preview());
  EXPECT_FALSE(overworld.descriptor_sprite_display_available());
  EXPECT_FALSE(overworld.Save(&lyra).ok());
  Rom ordinary;
  ASSERT_TRUE(ordinary.LoadFromData(legacy).ok());
  EXPECT_EQ(ordinary.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kAbsent);
  EXPECT_TRUE(ordinary.CheckLayoutWritable().ok());

  const auto before = lyra.vector();
  const bool dirty = lyra.dirty();
  const auto destination = test::UniqueTempPath("lyra_save_refusal");
  const auto refused = lyra.SaveToFile({.filename = destination.string()});
  EXPECT_FALSE(refused.ok());
  EXPECT_FALSE(std::filesystem::exists(destination));
  EXPECT_EQ(lyra.vector(), before);
  EXPECT_EQ(lyra.dirty(), dirty);
  EXPECT_FALSE(lyra.WriteByte(0x100, 0x42).ok());
  EXPECT_EQ(lyra.vector(), before);

  // A damaged signature must not downgrade this loaded session to legacy.
  lyra.mutable_vector()[0x147000] = 0;
  EXPECT_EQ(lyra.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kInvalid);
  EXPECT_FALSE(lyra.CheckLayoutWritable().ok());
  std::fill_n(lyra.mutable_vector().begin() + 0x147000, 1024, 0);
  EXPECT_EQ(lyra.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kInvalid);
  EXPECT_FALSE(lyra.CheckLayoutWritable().ok());
  EXPECT_TRUE(ordinary.CheckLayoutWritable().ok());
}

TEST(LyraLayoutDescriptorTest, SyntheticTerrainVectorsNeedNoGameGraphics) {
  const auto bytes = ReadBytes("EXPANDED_OVERWORLD_PREVIEW_A0_A1.bin");
  ASSERT_FALSE(bytes.empty());
  const auto layout = rom::InspectLyraLayout(bytes.data(), bytes.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  EXPECT_EQ(layout.capacity, 192);
  EXPECT_EQ(layout.active_count, 160);
  EXPECT_FALSE(layout.write_supported);
  const auto a0 = rom::LyraMapTile32(layout, bytes.data(), bytes.size(), 0xA0);
  const auto a1 = rom::LyraMapTile32(layout, bytes.data(), bytes.size(), 0xA1);
  ASSERT_TRUE(a0.has_value());
  ASSERT_TRUE(a1.has_value());
  EXPECT_NE(*a0, *a1);
  EXPECT_EQ((*a0)[7 * 16 + 15], 0x2103);
  EXPECT_EQ((*a1)[7 * 16], 0x2103);
  EXPECT_EQ((*a1)[7 * 16 + 8], 0x20B2);
  EXPECT_FALSE(rom::LyraMapTile32(layout, bytes.data(), bytes.size(), 0xC0));
  Rom lyra;
  ASSERT_TRUE(lyra.LoadFromData(bytes).ok());
  EXPECT_FALSE(lyra.CheckLayoutWritable().ok());
}

TEST(LyraLayoutDescriptorTest, LayoutMapConstructionAndEdgeAreasCover192Slots) {
  const auto bytes = ReadBytes("OFFLINE_ONLY.bin");
  ASSERT_FALSE(bytes.empty());
  Rom image;
  ASSERT_TRUE(image.LoadFromData(bytes).ok());
  const auto layout = image.InspectLyraLayout();
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  std::vector<zelda3::OverworldMap> maps;
  for (int map_id = 0; map_id < layout.capacity; ++map_id) {
    auto map = zelda3::OverworldMap::CreateFromLayout(map_id, &image, nullptr,
                                                      &layout);
    ASSERT_TRUE(map.ok()) << map.status();
    maps.push_back(std::move(*map));
  }
  ASSERT_EQ(maps.size(), 192u);
  EXPECT_FALSE(
      zelda3::OverworldMap::CreateFromLayout(0xC0, &image, nullptr, &layout)
          .ok());
  zelda3::Overworld world(&image);
  const auto reset_models = [&maps] {
    for (int map_id = 0; map_id < static_cast<int>(maps.size()); ++map_id)
      maps[map_id].SetAsSmallMap(map_id);
  };
  reset_models();
  maps[0xBE].SetAreaSize(zelda3::AreaSizeEnum::WideArea);
  world.AssignMapSizes(maps);
  EXPECT_EQ(maps[0xBF].parent(), 0xBE);
  EXPECT_EQ(maps[0xBF].large_index(), 1);
  reset_models();
  maps[0xB7].SetAreaSize(zelda3::AreaSizeEnum::TallArea);
  world.AssignMapSizes(maps);
  EXPECT_EQ(maps[0xBF].parent(), 0xB7);
  EXPECT_EQ(maps[0xBF].large_index(), 2);
  reset_models();
  maps[0xB6].SetAreaSize(zelda3::AreaSizeEnum::LargeArea);
  world.AssignMapSizes(maps);
  EXPECT_EQ(maps[0xBF].parent(), 0xB6);
  EXPECT_EQ(maps[0xBF].large_index(), 3);
  EXPECT_EQ(image.vector(), bytes);
}

TEST(LyraLayoutDescriptorTest,
     MaterializedMapCountAndUnloadBoundsFollowTheModel) {
  Rom image;
  ASSERT_TRUE(image.LoadFromData(ReadBytes("OFFLINE_ONLY.bin")).ok());
  zelda3::Overworld world(&image);
  EXPECT_EQ(world.materialized_map_count(), 0);
  ASSERT_TRUE(world.LoadLyraTerrainPreview(&image).ok());
  EXPECT_EQ(world.materialized_map_count(), 192);
  EXPECT_NE(world.overworld_map(0xBF), nullptr);
  EXPECT_EQ(world.overworld_map(0xC0), nullptr);
  const auto before = image.vector();
  const auto parent = world.overworld_map(0xA1)->parent();
  const auto size = world.overworld_map(0xA0)->area_size();
  EXPECT_FALSE(
      world.ConfigureMultiAreaMap(0xA0, zelda3::AreaSizeEnum::WideArea).ok());
  EXPECT_EQ(world.overworld_map(0xA1)->parent(), parent);
  EXPECT_EQ(world.overworld_map(0xA0)->area_size(), size);
  EXPECT_EQ(image.vector(), before);
  world.Destroy();
  EXPECT_EQ(world.materialized_map_count(), 0);
  EXPECT_FALSE(world.EnsureMapBuilt(0).ok());
}

TEST(LyraLayoutDescriptorTest, InactiveA0A1TerrainUsesDescriptorRenderPath) {
  const auto fixture = ResolvePreviewFixturePath();
  if (fixture.empty() || !std::filesystem::exists(fixture)) {
    GTEST_SKIP() << "Set YAZE_EXPANDED_OVERWORLD_FIXTURE_DIR to the disposable "
                    "preview packet";
  }
  Rom lyra;
  ASSERT_TRUE(lyra.LoadFromData(ReadBytes(fixture)).ok());
  const auto layout = lyra.InspectLyraLayout();
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid);
  EXPECT_EQ(layout.capacity, 192);
  EXPECT_EQ(layout.active_count, 160);
  EXPECT_FALSE(layout.write_supported);
  const auto a0_tiles =
      rom::LyraMapTile32(layout, lyra.data(), lyra.size(), 0xA0);
  const auto a1_tiles =
      rom::LyraMapTile32(layout, lyra.data(), lyra.size(), 0xA1);
  ASSERT_TRUE(a0_tiles.has_value());
  ASSERT_TRUE(a1_tiles.has_value());
  EXPECT_NE(*a0_tiles, *a1_tiles);
  EXPECT_EQ((*a0_tiles)[7 * 16 + 15], 0x2103);
  EXPECT_EQ((*a1_tiles)[7 * 16], 0x2103);
  EXPECT_EQ((*a1_tiles)[7 * 16 + 8], 0x20B2);
  EXPECT_FALSE(rom::LyraMapTile32(layout, lyra.data(), lyra.size(), 0xC0));

  zelda3::GameData game_data(&lyra);
  ASSERT_TRUE(zelda3::LoadGameData(lyra, game_data).ok());
  zelda3::Overworld world(&lyra, &game_data);
  EXPECT_FALSE(world.Load(&lyra).ok());
  ASSERT_TRUE(world.LoadLyraTerrainPreview(&lyra).ok());
  ASSERT_EQ(world.overworld_maps().size(), 192u);
  ASSERT_TRUE(world.EnsureMapBuilt(0xA0).ok());
  ASSERT_TRUE(world.EnsureMapBuilt(0xA1).ok());
  const auto* a0 = world.overworld_map(0xA0);
  const auto* a1 = world.overworld_map(0xA1);
  ASSERT_NE(a0, nullptr);
  ASSERT_NE(a1, nullptr);
  EXPECT_EQ(a0->parent(), 0xA0);
  EXPECT_EQ(a1->parent(), 0xA1);
  EXPECT_EQ(a0->area_specific_bg_color(), 0x19C6);
  EXPECT_EQ(a0->main_palette(), 0);
  EXPECT_EQ(a0->subscreen_overlay(), 0x00FF);
  EXPECT_EQ(a0->animated_gfx(), 0x5B);
  EXPECT_EQ(a0->custom_tileset(0), 0x3A);
  EXPECT_EQ(a0->area_palette(), 0x0A);
  EXPECT_EQ(a0->bitmap_data().size(), 512u * 512u);
  EXPECT_EQ(a1->bitmap_data().size(), 512u * 512u);
  EXPECT_NE(a0->bitmap_data(), a1->bitmap_data());
  EXPECT_FALSE(lyra.CheckLayoutWritable().ok());

  Rom sealed;
  ASSERT_TRUE(
      sealed.LoadFromData(ReadBytes(FixtureDir() / "OFFLINE_ONLY.bin")).ok());
  zelda3::Overworld sealed_world(&sealed);
  ASSERT_TRUE(sealed_world.LoadLyraTerrainPreview(&sealed).ok());
  const auto sealed_tiles = rom::LyraMapTile32(
      sealed.InspectLyraLayout(), sealed.data(), sealed.size(), 0xA0);
  ASSERT_TRUE(sealed_tiles.has_value());
  EXPECT_NE(*sealed_tiles, *a0_tiles);
  EXPECT_EQ((*sealed_tiles)[7 * 16 + 15], 0);

  // Keep the failure semantic: reseal the CRCs so stream decoding, rather
  // than the descriptor checksum, rejects the broken source.
  auto malformed_bytes = ReadBytes(fixture);
  malformed_bytes[0x131010] = 0xFF;
  Reseal(&malformed_bytes, layout);
  Rom malformed;
  ASSERT_TRUE(malformed.LoadFromData(malformed_bytes).ok());
  EXPECT_EQ(malformed.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kInvalid);
  zelda3::Overworld bad_world(&malformed);
  EXPECT_FALSE(bad_world.Load(&malformed).ok());
  EXPECT_FALSE(bad_world.LoadLyraTerrainPreview(&malformed).ok());
}

class LyraCanvasPreviewTest : public test::HeadlessEditorTest {
 protected:
  void SetUp() override {
    HeadlessEditorTest::SetUp();
    const auto fixture = ResolvePreviewFixturePath();
    if (fixture.empty() || !std::filesystem::exists(fixture)) {
      GTEST_SKIP()
          << "Set YAZE_EXPANDED_OVERWORLD_FIXTURE_DIR to the preview packet";
    }
    rom_ = std::make_unique<Rom>();
    ASSERT_TRUE(rom_->LoadFromData(ReadBytes(fixture)).ok());
    game_data_ = std::make_unique<zelda3::GameData>(rom_.get());
    ASSERT_TRUE(zelda3::LoadGameData(*rom_, *game_data_).ok());
    editor::EditorDependencies deps;
    deps.rom = rom_.get();
    deps.game_data = game_data_.get();
    deps.window_manager = window_manager_.get();
    deps.renderer = renderer_.get();
    editor_ = std::make_unique<editor::OverworldEditor>(rom_.get(), deps);
    editor_->SetGameData(game_data_.get());
    editor_->Initialize();
  }

  void TearDown() override {
    editor_.reset();
    game_data_.reset();
    HeadlessEditorTest::TearDown();
  }

  std::unique_ptr<editor::OverworldEditor> editor_;
};

TEST_F(LyraCanvasPreviewTest, FreshCanvasSelectsA0A1AndRejectsC0) {
  ASSERT_TRUE(editor_->Load().ok());
  ASSERT_TRUE(editor_->is_lyra_preview());
  EXPECT_FALSE(editor_->overlay_preview_enabled());
  EXPECT_EQ(editor_->current_map_id(), 0xA0);
  EXPECT_EQ(editor_->current_world_id(), 2);
  EXPECT_FALSE(editor_->overworld().descriptor_sprite_display_available());

  editor_->SelectMapForEditing(0xA0, false);
  ASSERT_TRUE(editor_->map_bitmap(0xA0).is_active());
  editor_->SelectMapForEditing(0xA1, false);
  ASSERT_TRUE(editor_->map_bitmap(0xA1).is_active());
  EXPECT_EQ(editor_->current_map_id(), 0xA1);
  EXPECT_NE(std::memcmp(editor_->map_bitmap(0xA0).data(),
                        editor_->map_bitmap(0xA1).data(), 512 * 512),
            0);

  const auto& palette = editor_->map_bitmap(0xA0).palette();
  ASSERT_FALSE(palette.empty());
  EXPECT_EQ(palette[0].snes(), 0x19C6);
  const auto expected_rgb = gfx::SnesColor(palette[0].snes()).rgb();
  EXPECT_EQ(palette[0].rgb().x, expected_rgb.x);
  EXPECT_EQ(palette[0].rgb().y, expected_rgb.y);
  EXPECT_EQ(palette[0].rgb().z, expected_rgb.z);
  EXPECT_EQ(
      palette[0].snes(),
      editor_->overworld().overworld_map(0xA0)->current_palette()[0].snes());

  const auto a1_target = editor::ResolveOverworldContextTarget(
      2, 0, ImVec2(512.0f, 2048.0f), ImVec2(0, 0), ImVec2(0, 0), 1.0f,
      zelda3::kExpandedMapCount);
  ASSERT_TRUE(a1_target.has_value());
  EXPECT_EQ(a1_target->map_id, 0xA1);
  EXPECT_FALSE(
      editor::ResolveOverworldContextTarget(2, 0, ImVec2(512.0f, 2048.0f),
                                            ImVec2(0, 0), ImVec2(0, 0), 1.0f)
          .has_value());
  editor_->JumpToMap(0xC0);
  EXPECT_EQ(editor_->current_map_id(), 0xA1);

  ASSERT_TRUE(editor_->Update().ok());
  ImGui::Begin("Lyra canvas headless");
  editor_->DrawOverworldCanvas();
  ImGui::End();
  EXPECT_FALSE(rom_->CheckLayoutWritable().ok());
  EXPECT_FALSE(editor_->Save().ok());
  EXPECT_FALSE(editor_->Undo().ok());
  EXPECT_FALSE(editor_->Redo().ok());
  EXPECT_FALSE(editor_->Paste().ok());
}

TEST_F(LyraCanvasPreviewTest, ExistingSpecialOverlayStillBuilds) {
  ASSERT_TRUE(editor_->Load().ok());
  editor_->SelectMapForEditing(0x80, false);
  const auto* map = editor_->overworld().overworld_map(0x80);
  ASSERT_NE(map, nullptr);
  const int overlay_screen =
      zelda3::SubscreenOverlayScreen(map->render_subscreen_overlay());
  ASSERT_GE(overlay_screen, 0);
  ASSERT_LT(overlay_screen, 0xA0);
  auto layer = editor_->overworld().BuildSubscreenOverlayLayer(0x80);
  ASSERT_TRUE(layer.ok()) << layer.status();
  EXPECT_EQ(layer->overlay_screen, overlay_screen);
  EXPECT_EQ(layer->pixels.size(), 512u * 512u);
}

TEST_F(LyraCanvasPreviewTest, IdenticalRollbackReloadKeepsBoundPreview) {
  ASSERT_TRUE(editor_->Load().ok());
  editor_->SelectMapForEditing(0xA1, false);
  const bool dirty = rom_->dirty();
  const auto before = rom_->vector();
  EXPECT_TRUE(editor_->Load().ok());
  EXPECT_EQ(editor_->current_map_id(), 0xA1);
  rom_->mutable_vector()[0x100] ^= 1;
  const auto refused = editor_->Load();
  EXPECT_FALSE(refused.ok());
  EXPECT_EQ(editor_->current_map_id(), 0xA1);
  EXPECT_TRUE(editor_->is_lyra_preview());
  EXPECT_EQ(rom_->dirty(), dirty);
  rom_->mutable_vector()[0x100] ^= 1;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(editor_->Load().ok());
  EXPECT_EQ(editor_->current_map_id(), 0xA1);
}

TEST_F(LyraCanvasPreviewTest, LegacyCanvasRequiresFreshSessionForLyra) {
  Rom legacy;
  ASSERT_TRUE(
      legacy.LoadFromData(ReadBytes(FixtureDir() / "legacy_160_input.bin"))
          .ok());
  auto legacy_data = std::make_unique<zelda3::GameData>(&legacy);
  ASSERT_TRUE(zelda3::LoadGameData(legacy, *legacy_data).ok());
  auto legacy_editor = std::make_unique<editor::OverworldEditor>(&legacy);
  legacy_editor->SetGameData(legacy_data.get());
  legacy_editor->Initialize();
  ASSERT_TRUE(legacy_editor->Load().ok());
  ASSERT_FALSE(legacy_editor->is_lyra_preview());
  EXPECT_TRUE(legacy_editor->CheckRomReplacement(legacy).ok());
  EXPECT_EQ(legacy_editor->CheckRomReplacement(*rom_).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(legacy_editor->is_lyra_preview());
}

TEST(LyraLayoutDescriptorTest, ResealedSemanticCorruptionAndIdentityFail) {
  const auto dir = FixtureDir();
  const auto original_bytes = ReadBytes(dir / "OFFLINE_ONLY.bin");
  const auto original =
      rom::InspectLyraLayout(original_bytes.data(), original_bytes.size());
  ASSERT_EQ(original.presence, rom::LyraLayoutPresence::kValid);
  ASSERT_EQ(original.entries.size(), 35u);

  for (int mutation = 0; mutation < 7; ++mutation) {
    SCOPED_TRACE(mutation);
    auto bytes = original_bytes;
    std::string expected;
    switch (mutation) {
      case 0:
        bytes[0x147000 + 900] = 1;
        expected = "padding";
        break;
      case 1:
        std::fill_n(bytes.begin() + 0x1E4000, 0x4000, 0);
        expected = "sprite pointer";
        break;
      case 2:
        bytes[original.entries[19].pc_address + 3 * 160] = 0xFF;
        bytes[original.entries[19].pc_address + 3 * 160 + 1] = 0xFF;
        bytes[original.entries[19].pc_address + 3 * 160 + 2] = 0x26;
        bytes[0x137FFF] = 0xE4;
        expected = "compressed map stream";
        break;
      case 3:
        bytes[0x131002] = 0xFF;
        expected = "Tile32";
        break;
      case 4:
        bytes[original.entries[6].pc_address + 160] = 0xC0;
        expected = "inactive tail";
        break;
      case 5:
        bytes[0x1423FF] = 0xEA;
        expected = "Conflicting";
        break;
      case 6:
        bytes[0x140145] = 2;
        expected = "Conflicting";
        break;
    }
    Reseal(&bytes, original);
    const auto result = rom::InspectLyraLayout(bytes.data(), bytes.size());
    EXPECT_EQ(result.presence, rom::LyraLayoutPresence::kInvalid);
    EXPECT_NE(result.error.find(expected), std::string::npos) << result.error;
    Rom malformed;
    ASSERT_TRUE(malformed.LoadFromData(bytes).ok());
    EXPECT_EQ(zelda3::DetectOverworldRomProfile(malformed).layout_kind,
              zelda3::OverworldRomProfile::LayoutKind::kLyraOffline);
    EXPECT_FALSE(malformed.CheckLayoutWritable().ok());
  }
}

TEST(LyraLayoutDescriptorTest, InvalidDescriptorFailsCliValidation) {
  const auto dir = FixtureDir();
  cli::handlers::RomValidateCommandHandler validate;
  std::string output;
  for (const char* filename : {"OFFLINE_ONLY.bin", "legacy_160_input.bin"}) {
    Rom control;
    ASSERT_TRUE(control.LoadFromData(ReadBytes(dir / filename)).ok());
    output.clear();
    ASSERT_TRUE(validate.Run({"--format=json"}, &control, &output).ok());
    EXPECT_TRUE(
        nlohmann::json::parse(output).at("validation_passed").get<bool>());
  }
  auto bytes = ReadBytes(dir / "OFFLINE_ONLY.bin");
  bytes[0x14701C] ^= 1;
  Rom malformed;
  ASSERT_TRUE(malformed.LoadFromData(bytes).ok());
  cli::handlers::RomInfoCommandHandler info;
  output.clear();
  ASSERT_TRUE(info.Run({"--format=json"}, &malformed, &output).ok());
  EXPECT_FALSE(
      nlohmann::json::parse(output).at("overworld_format_valid").get<bool>());
  output.clear();
  const auto status = validate.Run({"--format=json"}, &malformed, &output);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(std::string(status.message()).find("CRC"), std::string::npos);
  const auto result = nlohmann::json::parse(output);
  EXPECT_FALSE(result.at("validation_passed").get<bool>());
  EXPECT_NE(
      result.at("results").get<std::string>().find("lyra_descriptor: FAILED"),
      std::string::npos);
}

TEST(LyraLayoutDescriptorTest, PairedSourceAndBackupsRefuseBeforeWrites) {
  const auto dir = FixtureDir();
  const auto root = test::UniqueTempPath("lyra_paired_refusal");
  std::filesystem::create_directories(root);
  struct Cleanup {
    std::filesystem::path root;
    ~Cleanup() { std::filesystem::remove_all(root); }
  } cleanup{root};
  const auto source = root / "source.sfc";
  const auto destination = root / "destination.sfc";
  const auto missing_json = root / "missing.json";
  const auto changed_json = root / "changed.json";
  const auto backups = root / "backups";
  const auto source_bytes = ReadBytes(dir / "OFFLINE_ONLY.bin");
  const std::vector<uint8_t> destination_bytes(64, 0xA5);
  WriteBytes(source, source_bytes);
  WriteBytes(destination, destination_bytes);
  std::filesystem::create_directory(backups);

  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromFile(source.string()).ok());
  const auto disk_source = zelda3::DumpCustomCollisionSourceFromRom(&loaded);
  ASSERT_TRUE(disk_source.ok()) << disk_source.status();
  const std::vector<uint8_t> changed_bytes(disk_source->begin(),
                                           disk_source->end());
  WriteBytes(changed_json, changed_bytes);
  // Room $25 has a single-tile collision stream in both fixture corpora. Change
  // one tile in memory while the sidecar remains coherent with the disk ROM.
  constexpr int kRoom = 0x25;
  const int pointer_offset = zelda3::kCustomCollisionRoomPointers + kRoom * 3;
  auto& memory = loaded.mutable_vector();
  const uint32_t snes = memory[pointer_offset] |
                        (memory[pointer_offset + 1] << 8) |
                        (memory[pointer_offset + 2] << 16);
  const int stream_pc = SnesToPc(snes);
  ASSERT_GE(stream_pc, 0);
  ASSERT_LT(static_cast<size_t>(stream_pc + 4), memory.size());
  ASSERT_EQ(memory[stream_pc], 0xF0);
  ASSERT_EQ(memory[stream_pc + 1], 0xF0);
  memory[stream_pc + 4] ^= 1;
  const auto pending_source = zelda3::DumpCustomCollisionSourceFromRom(&loaded);
  ASSERT_TRUE(pending_source.ok()) << pending_source.status();
  ASSERT_NE(*pending_source, *disk_source);
  loaded.set_dirty(true);
  const auto memory_before = loaded.vector();
  const auto filename_before = loaded.filename();
  auto expect_unchanged = [&] {
    EXPECT_EQ(loaded.vector(), memory_before);
    EXPECT_TRUE(loaded.dirty());
    EXPECT_EQ(loaded.filename(), filename_before);
    EXPECT_EQ(ReadBytes(source), source_bytes);
    EXPECT_EQ(ReadBytes(destination), destination_bytes);
    EXPECT_FALSE(std::filesystem::exists(missing_json));
    EXPECT_EQ(ReadBytes(changed_json), changed_bytes);
    EXPECT_TRUE(std::filesystem::is_empty(backups));
  };
  for (const auto& json : {missing_json, changed_json}) {
    const auto direct = editor::SaveRomWithCollisionSource(&loaded, json);
    EXPECT_EQ(direct.code(), absl::StatusCode::kFailedPrecondition) << direct;
    expect_unchanged();
  }
  editor::RomFileManager manager(nullptr);
  manager.SetBackupFolder(backups.string());
  manager.SetBackupBeforeSave(true);
  for (const auto& json : {missing_json, changed_json}) {
    const auto paired = manager.SaveRom(&loaded, json);
    EXPECT_EQ(paired.code(), absl::StatusCode::kFailedPrecondition) << paired;
    expect_unchanged();
  }
  EXPECT_FALSE(manager.SaveRom(&loaded).ok());
  expect_unchanged();
  EXPECT_FALSE(manager.SaveRomAs(&loaded, destination.string()).ok());
  expect_unchanged();
}

std::vector<uint8_t> NativeImage(bool page_tile16) {
  NativeDirectoryFixture fixture;
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  if (page_tile16)
    fixture.AddPageTile16();
  fixture.Seal();
  return fixture.bytes;
}

project::YazeProject PageTile16Project(const std::filesystem::path& root,
                                       const std::filesystem::path& rom,
                                       const std::vector<uint8_t>& bytes) {
  project::YazeProject project;
  project.name = "Page Tile16 Admission";
  project.filepath = (root / "page16.yaze").string();
  project.rom_filename = rom.string();
  project.rom_metadata.expected_hash =
      util::ComputeRomIdentityHashes(bytes.data(), bytes.size()).crc32;
  project.experimental_page_tile16 = true;
  return project;
}

TEST(LyraLayoutDescriptorTest, PageTile16SavedProjectAdmissionMatrix) {
  const auto root = test::UniqueTempPath("page16_admission");
  std::filesystem::create_directories(root);
  const auto cleanup =
      absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto bytes = NativeImage(true);
  ASSERT_EQ(rom::InspectLyraLayout(bytes.data(), bytes.size()).revision, 5);
  const auto rom_path = root / "native.sfc";
  const auto copy_path = root / "copy.sfc";
  WriteBytes(rom_path, bytes);
  WriteBytes(copy_path, bytes);
  const auto project = PageTile16Project(root, rom_path, bytes);
  const auto admit = [](const project::YazeProject& owner,
                        const std::filesystem::path& path) {
    Rom rom;
    EXPECT_TRUE(rom.LoadFromFile(path.string()).ok());
    const bool admitted =
        editor::RomLifecycleManager::AdmitProjectPageTile16(owner, &rom);
    EXPECT_EQ(rom.experimental_page_tile16(), admitted);
    EXPECT_EQ(
        rom.InspectLyraLayout().presence == rom::LyraLayoutPresence::kValid,
        admitted);
    return admitted;
  };
  EXPECT_TRUE(admit(project, rom_path));
  auto sha1 = project;
  sha1.rom_metadata.expected_hash =
      util::ComputeRomIdentityHashes(bytes.data(), bytes.size()).sha1;
  EXPECT_TRUE(admit(sha1, rom_path));

  auto opted_out = project;
  opted_out.experimental_page_tile16 = false;
  EXPECT_FALSE(admit(opted_out, rom_path));
  auto closed = project;
  closed.filepath.clear();
  EXPECT_FALSE(admit(closed, rom_path));
  EXPECT_FALSE(admit(project, copy_path));
  auto unbound = project;
  unbound.rom_metadata.expected_hash.clear();
  EXPECT_FALSE(admit(unbound, rom_path));
  auto stale = project;
  const auto legacy = NativeImage(false);
  stale.rom_metadata.expected_hash =
      util::ComputeRomIdentityHashes(legacy.data(), legacy.size()).crc32;
  EXPECT_FALSE(admit(stale, rom_path));

  auto corrupt = bytes;
  corrupt[0x147008] = 99;
  WriteBytes(rom_path, corrupt);
  EXPECT_FALSE(admit(PageTile16Project(root, rom_path, corrupt), rom_path));

  WriteBytes(rom_path, legacy);
  Rom revision4;
  ASSERT_TRUE(revision4.LoadFromFile(rom_path.string()).ok());
  EXPECT_FALSE(editor::RomLifecycleManager::AdmitProjectPageTile16(
      PageTile16Project(root, rom_path, legacy), &revision4));
  EXPECT_FALSE(revision4.experimental_page_tile16());
  EXPECT_EQ(revision4.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kValid);
  EXPECT_EQ(revision4.vector(), legacy);
}

TEST(LyraLayoutDescriptorTest, PageTile16ScratchCopyAdoptsOnlyIdenticalBytes) {
  const auto bytes = NativeImage(true);
  Rom session;
  ASSERT_TRUE(session.LoadFromData(bytes).ok());
  session.EnableExperimentalPageTile16();
  Rom scratch;
  ASSERT_TRUE(scratch.LoadFromData(session.vector()).ok());
  EXPECT_FALSE(scratch.experimental_page_tile16());
  scratch.AdoptExperimentalPageTile16(session);
  EXPECT_TRUE(scratch.experimental_page_tile16());
  EXPECT_EQ(scratch.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kValid);

  auto other = bytes;
  other[0x100] ^= 1;
  Rom unrelated;
  ASSERT_TRUE(unrelated.LoadFromData(other).ok());
  unrelated.AdoptExperimentalPageTile16(session);
  EXPECT_FALSE(unrelated.experimental_page_tile16());
  EXPECT_EQ(unrelated.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kInvalid);

  Rom unadmitted;
  ASSERT_TRUE(unadmitted.LoadFromData(bytes).ok());
  scratch.AdoptExperimentalPageTile16(unadmitted);
  EXPECT_FALSE(scratch.experimental_page_tile16());
}

TEST_F(NativeSpecialOverworldEditorTest,
       PageTile16SavedProjectOpenReloadColdReopenAndNoLeak) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for saved-project admission";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  const rom::NativePageTile16Initialization initialization{
      0x2C0000, 16, std::vector<uint8_t>(16 * 12, 0)};
  const auto staged = rom::PlanNativePageTile16Initialization(
      fixture.bytes, initialization, true);
  ASSERT_TRUE(staged.ok()) << staged.status();
  const auto& bytes = *staged;

  const auto root = test::UniqueTempPath("page16_project");
  std::filesystem::create_directories(root);
  const auto cleanup =
      absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto rom_path = root / "rom.sfc";
  WriteBytes(rom_path, bytes);
  const auto crc32 =
      util::ComputeRomIdentityHashes(bytes.data(), bytes.size()).crc32;
  const auto write_project = [&](const std::string& name,
                                 const std::string& expected_hash,
                                 bool opt_in) {
    const auto project = root / (name + ".yaze");
    const std::string text = "[project]\nname=" + name +
                             "\n\n[files]\nrom_filename=rom.sfc\n\n" +
                             "[rom]\nrole=dev\nexpected_hash=" + expected_hash +
                             "\nwrite_policy=warn\n\n[feature_flags]\n" +
                             (opt_in ? "experimental_page_tile16=true\n" : "");
    WriteBytes(project, std::vector<uint8_t>(text.begin(), text.end()));
    return project;
  };
  const auto open = [&](const std::filesystem::path& target) {
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    const auto opened = manager->OpenRomOrProject(target.string());
    EXPECT_TRUE(opened.ok()) << opened;
    return manager;
  };
  const auto admitted = [](editor::EditorManager& manager) {
    const auto* rom = manager.GetCurrentRom();
    return rom != nullptr && rom->experimental_page_tile16() &&
           rom->InspectLyraLayout().presence == rom::LyraLayoutPresence::kValid;
  };

  const auto opted_in = write_project("opted_in", crc32, true);
  {
    auto manager = open(opted_in);
    ASSERT_TRUE(admitted(*manager));
    const auto assets =
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld);
    ASSERT_TRUE(assets.ok()) << assets;
    auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    ASSERT_NE(editor, nullptr);
    EXPECT_TRUE(editor->overworld().is_loaded());
    const auto reloaded = manager->ReloadProjectRom();
    ASSERT_TRUE(reloaded.ok()) << reloaded;
    EXPECT_TRUE(admitted(*manager));
    const auto reverted = manager->RevertRomToSaved();
    ASSERT_TRUE(reverted.ok()) << reverted;
    EXPECT_TRUE(admitted(*manager));

    // Closing the opted-in project must not carry admission to a raw open.
    manager->CloseRom();
    ASSERT_FALSE(manager->GetCurrentProject() &&
                 manager->GetCurrentProject()->project_opened());
    const auto raw = manager->OpenRomOrProject(rom_path.string());
    ASSERT_TRUE(raw.ok()) << raw;
    EXPECT_FALSE(manager->GetCurrentRom()->experimental_page_tile16());
    EXPECT_EQ(manager->GetCurrentRom()->InspectLyraLayout().presence,
              rom::LyraLayoutPresence::kInvalid);
  }
  EXPECT_EQ(ReadBytes(rom_path), bytes);

  // Cold reopen in a fresh manager re-admits from the saved project alone.
  EXPECT_TRUE(admitted(*open(opted_in)));
  EXPECT_FALSE(admitted(*open(write_project("opted_out", crc32, false))));
  EXPECT_FALSE(admitted(*open(write_project("stale", "00000000", true))));
  EXPECT_FALSE(admitted(*open(rom_path)));
  EXPECT_EQ(ReadBytes(rom_path), bytes);
}

}  // namespace
}  // namespace yaze
