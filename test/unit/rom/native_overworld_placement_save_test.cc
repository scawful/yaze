#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <memory>
#include <tuple>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/editor_manager.h"
#include "app/editor/overworld/entity/entity_mutation_service.h"
#include "app/editor/overworld/overworld_editor.h"
#include "editor_test_support.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "framework/headless_editor_test.h"
#include "framework/rom_save_fault.h"
#include "rom/write_fence.h"
#include "unique_temp_path.h"

namespace yaze {
namespace {
using namespace test::native_overworld;

rom::NativeOverworldAuthoringMetadata Metadata(const Rom& document) {
  const auto layout = document.InspectLyraLayout();
  const auto it =
      std::find_if(layout.entries.begin(), layout.entries.end(),
                   [](const auto& entry) { return entry.id == 412; });
  if (it == layout.entries.end())
    return {};
  const auto value = rom::DecodeNativeOverworldAuthoringMetadata(
      {document.data() + it->pc_address, rom::kNativeAuthoringMetadataSize},
      layout.capacity);
  EXPECT_TRUE(value.ok()) << value.status();
  return value.ok() ? *value : rom::NativeOverworldAuthoringMetadata{};
}

zelda3::Sprite* FindId(zelda3::Overworld& world, uint32_t id) {
  auto& rows = *world.mutable_sprites(1);
  const auto it = std::find_if(
      rows.begin(), rows.end(),
      [id](const auto& sprite) { return sprite.placement_id() == id; });
  return it == rows.end() ? nullptr : &*it;
}

void GrowActorFixture(NativeDirectoryFixture& fixture) {
  fixture.Entry(100).count = 512;
  fixture.Seal();
}

TEST(NativePlacementCommitTest, AtomicMetadataSpriteBatchAndOwnershipRefusals) {
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  const auto original = fixture.SeedCanonicalPlacementRows();
  GrowActorFixture(fixture);
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  auto proposed = original;
  std::get<rom::NativeAuthoringSpritePlacement>(proposed.placements[1].value)
      .packed[1]++;
  auto stream = std::vector<uint8_t>{14, 23, 0x52, 21, 16, 0x52, 12,  40, 0x52,
                                     43, 13, 0x52, 45, 37, 0x52, 0xFF};
  const std::vector<rom::NativeOverworldSpriteEdit> edits = {{1, 0xB0, stream}};
  const auto before = document.vector();
  EXPECT_FALSE(
      document.CommitNativeTerrainImage(before, before, {}, edits).ok());
  EXPECT_FALSE(document
                   .CommitNativeTerrainImage(before, before, {}, edits, nullptr,
                                             &proposed)
                   .ok());
  EXPECT_FALSE(document
                   .CommitNativeTerrainImage(before, before, {}, edits,
                                             &original, nullptr)
                   .ok());
  auto bad = original;
  bad.placements.clear();
  EXPECT_FALSE(
      document.CommitNativeTerrainImage(before, before, {}, {}, &original, &bad)
          .ok());
  bad = proposed;
  bad.next_placement_id = 0;
  EXPECT_FALSE(rom::PlanNativeOverworldSpriteSave(before, edits, &bad).ok());
  auto raw = before;
  raw[fixture.Entry(412).pc_address + 16] ^= 1;
  EXPECT_FALSE(document
                   .CommitNativeTerrainImage(before, raw, {}, edits, &original,
                                             &proposed)
                   .ok());
  {
    ScopedRomReadOnly read_only(document);
    EXPECT_FALSE(document
                     .CommitNativeTerrainImage(before, before, {}, edits,
                                               &original, &proposed)
                     .ok());
  }
  {
    rom::WriteFence fence;
    const auto at = fixture.Entry(412).pc_address;
    ASSERT_TRUE(fence.Allow(0, at, "before metadata").ok());
    ASSERT_TRUE(fence
                    .Allow(at + rom::kNativeAuthoringMetadataSize,
                           before.size(), "after metadata")
                    .ok());
    rom::ScopedWriteFence scope(&document, &fence);
    EXPECT_FALSE(document
                     .CommitNativeTerrainImage(before, before, {}, edits,
                                               &original, &proposed)
                     .ok());
  }
  EXPECT_EQ(document.vector(), before);
  EXPECT_FALSE(document.dirty());
  ASSERT_TRUE(document
                  .CommitNativeTerrainImage(before, before, {}, edits,
                                            &original, &proposed)
                  .ok());
  EXPECT_EQ(Metadata(document), proposed);
  const auto saved = document.vector();
  ASSERT_TRUE(document
                  .CommitNativeTerrainImage(saved, saved, {}, edits, &proposed,
                                            &proposed)
                  .ok());
  EXPECT_EQ(document.vector(), saved);
}

TEST(NativePlacementCommitTest, MetadataCannotAliasOriginalEngineTables) {
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  fixture.UpgradeToRevision4();
  const auto metadata = fixture.SeedCanonicalPlacementRows();
  auto& entry = fixture.Entry(412);
  entry.pc_address = 0x140480;
  entry.snes_address = NativeDirectoryFixture::Snes(entry.pc_address);
  const auto encoded =
      rom::EncodeNativeOverworldAuthoringMetadata(metadata, 192);
  ASSERT_TRUE(encoded.ok());
  std::copy(encoded->begin(), encoded->end(),
            fixture.bytes.begin() + entry.pc_address);
  fixture.Seal();
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  ASSERT_EQ(document.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kValid);
  const auto status = document.CommitNativeTerrainImage(
      fixture.bytes, fixture.bytes, {}, {}, &metadata, &metadata);
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_EQ(document.vector(), fixture.bytes);
}

class NativePlacementSaveTest : public test::HeadlessEditorTest {};

TEST_F(NativePlacementSaveTest, HistoryFailureRetryAndColdReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kSaveOverworldMaps = false;
  core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
  core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  fixture.SeedCanonicalPlacementRows();
  GrowActorFixture(fixture);
  const auto root = test::UniqueTempPath("pls");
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
  auto& world = editor->overworld();
  auto* document = manager->GetCurrentRom();
  editor->SetPreviewStoryState(1);
  ASSERT_TRUE(world.LoadSprites().ok());
  auto* selected = FindId(world, 0x5002);
  ASSERT_NE(selected, nullptr);
  const auto old = *selected;
  auto moved = old;
  moved.set_x(old.x() + 16);
  moved.set_id(0x53);
  ASSERT_TRUE(editor->ApplySpriteEdit(selected, moved).ok());
  {
    ScopedRomReadOnly read_only(*document);
    EXPECT_FALSE(editor->Undo().ok());
  }
  EXPECT_EQ(FindId(world, 0x5002)->x(), moved.x());
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(FindId(world, 0x5002)->x(), old.x());
  ASSERT_TRUE(editor->Redo().ok());
  const auto before_failure = document->vector();
  {
    test::ScopedRomStagingFailure fault;
    EXPECT_FALSE(manager->SaveCurrentSession(false).ok());
  }
  EXPECT_EQ(document->vector(), before_failure);
  EXPECT_EQ(ReadBytes(source), fixture.bytes);
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  auto cold = [&] {
    Rom reopened;
    EXPECT_TRUE(reopened.LoadFromFile(source.string()).ok());
    return Metadata(reopened);
  };
  auto saved = cold();
  EXPECT_EQ(
      std::get<rom::NativeAuthoringSpritePlacement>(saved.placements[1].value)
          .packed,
      (std::array<uint8_t, 3>{21, 16, 0x53}));
  auto* service = editor->entity_mutation_service();
  ASSERT_NE(service, nullptr);
  ASSERT_TRUE(service->DeleteSprite(FindId(world, 0x5002), 1).ok());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  auto deleted = cold();
  EXPECT_EQ(deleted.placements[1].state, rom::NativePlacementState::kDeleted);
  EXPECT_EQ(deleted.placements[1].value, saved.placements[1].value);
  EXPECT_EQ(
      std::get<rom::NativeAuthoringSpritePlacement>(deleted.placements[2].value)
          .ordinal,
      1);
  ASSERT_TRUE(editor->Undo().ok());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  EXPECT_EQ(cold().placements[1].state, rom::NativePlacementState::kBound);
  ASSERT_TRUE(editor->Redo().ok());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  ASSERT_TRUE(editor->Undo().ok());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  auto inserted = service->InsertEntity("sprite", ImVec2(32, 3104), 0xB0, 1);
  ASSERT_TRUE(inserted.ok()) << inserted.status;
  const auto new_id =
      static_cast<zelda3::Sprite*>(inserted.entity)->placement_id();
  ASSERT_EQ(new_id, 0x6003);
  ASSERT_TRUE(editor->Undo().ok());
  ASSERT_TRUE(FindId(world, *new_id)->deleted());
  EXPECT_TRUE(world.HasPendingNativeSpriteChanges());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  EXPECT_EQ(cold().placements.back().state,
            rom::NativePlacementState::kDeleted);
  EXPECT_EQ(cold().next_placement_id, 0x6004);
  ASSERT_TRUE(editor->Redo().ok());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  EXPECT_EQ(cold().placements.back().state, rom::NativePlacementState::kBound);
  // Untracked legacy rows precede new identities in the actual packed list.
  auto prefix = service->InsertEntity("sprite", ImVec2(1040, 16), 2, 1);
  ASSERT_TRUE(prefix.ok()) << prefix.status;
  const auto prefix_id =
      static_cast<zelda3::Sprite*>(prefix.entity)->placement_id();
  auto proposal = world.ProposeNativeAuthoringMetadataForSave();
  ASSERT_TRUE(proposal.ok()) << proposal.status();
  const auto& last = std::get<rom::NativeAuthoringSpritePlacement>(
      proposal->placements.back().value);
  EXPECT_GT(last.ordinal, 0);
  EXPECT_NE(prefix_id, new_id);
  ASSERT_TRUE(
      editor->Undo().ok());  // Bank09 is full; preserve only its tombstone.
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  // Disabled sprite Save retains pending edits and the saved metadata exactly.
  auto draft = *FindId(world, 0x5001);
  draft.set_id(0x54);
  ASSERT_TRUE(editor->ApplySpriteEdit(FindId(world, 0x5001), draft).ok());
  auto persisted = Metadata(*document);
  core::FeatureFlags::get().overworld.kSaveOverworldSprites = false;
  const auto message = world.overworld_map(0x80)->message_id() ^ 1;
  world.mutable_overworld_map(0x80)->set_message_id(message);
  document->set_dirty(true);
  const auto partial_save = manager->SaveCurrentSession(false);
  EXPECT_EQ(partial_save.code(), absl::StatusCode::kFailedPrecondition)
      << partial_save;
  EXPECT_NE(partial_save.message().find("unsaved"), absl::string_view::npos);
  EXPECT_EQ(cold(), persisted);
  EXPECT_FALSE(document->dirty());
  EXPECT_TRUE(world.HasPendingNativeSpriteChanges());
  Rom property_saved;
  ASSERT_TRUE(property_saved.LoadFromFile(source.string()).ok());
  const auto message_record = rom::LyraLayoutRecord(
      property_saved.InspectLyraLayout(), property_saved.data(),
      property_saved.size(), 19, 0x80);
  ASSERT_TRUE(message_record.has_value());
  EXPECT_EQ((*message_record)[0] | ((*message_record)[1] << 8), message);
  core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  EXPECT_FALSE(world.HasPendingNativeSpriteChanges());
  EXPECT_EQ(
      std::get<rom::NativeAuthoringSpritePlacement>(cold().placements[0].value)
          .packed[2],
      0x54);
  // Resize history can predate a later insertion that has been undone. Its
  // extra deleted ID must remain reserved while the old geometry is restored.
  const auto area = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(area.ok()) << area.status();
  const auto resize =
      world.ConfigureMultiAreaMap(0xB0, zelda3::AreaSizeEnum::SmallArea);
  ASSERT_TRUE(resize.ok()) << resize;
  auto later = service->InsertEntity("sprite", ImVec2(48, 3120), 0xB0, 1);
  ASSERT_TRUE(later.ok()) << later.status;
  const auto later_id =
      static_cast<zelda3::Sprite*>(later.entity)->placement_id();
  EXPECT_FALSE(world.RestoreNativeAreaSnapshot(*area).ok());
  ASSERT_TRUE(editor->Undo().ok());
  ASSERT_TRUE(world.RestoreNativeAreaSnapshot(*area).ok());
  EXPECT_TRUE(FindId(world, *later_id)->deleted());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  EXPECT_EQ(cold().placements.back().id, later_id);
  EXPECT_EQ(cold().placements.back().state,
            rom::NativePlacementState::kDeleted);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(source.string()).ok());
  zelda3::Overworld fresh(&reopened);
  ASSERT_TRUE(fresh.Load(&reopened).ok());
  ASSERT_NE(FindId(fresh, 0x6003), nullptr);
  EXPECT_EQ(FindId(fresh, 0x6003)->placement_id(), new_id);
  EXPECT_EQ(fresh.overworld_map(0x80)->message_id(), message);
  // Another valid typed writer advanced the ROM after this model loaded.
  // Preserve that change and refuse to publish the stale editor draft.
  const auto expected = Metadata(*document);
  auto external = expected;
  ++external.next_placement_id;
  const auto ram_before = document->vector();
  ASSERT_TRUE(document
                  ->CommitNativeTerrainImage(ram_before, ram_before, {}, {},
                                             &expected, &external)
                  .ok());
  const auto external_bytes = document->vector();
  const auto disk_before = ReadBytes(source);
  const auto stale = manager->SaveCurrentSession(false);
  EXPECT_FALSE(stale.ok());
  EXPECT_NE(stale.message().find("baseline"), absl::string_view::npos) << stale;
  EXPECT_EQ(document->vector(), external_bytes);
  EXPECT_EQ(ReadBytes(source), disk_before);
}

TEST_F(NativePlacementSaveTest, FullTableReusesDeletedSlotsAfterReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kSaveOverworldMaps = false;
  core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
  core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  auto full = fixture.SeedCanonicalPlacementRows();
  // Fill the table with endpoint plans, which must keep their exact slots.
  while (full.placements.size() < rom::kNativeAuthoringMetadataSlots) {
    full.placements.push_back({full.next_placement_id++,
                               rom::NativePlacementState::kPending,
                               rom::NativeAuthoringDoorPlacement{
                                   0xB0, 0, 0, std::nullopt, std::nullopt}});
  }
  const auto encoded = rom::EncodeNativeOverworldAuthoringMetadata(full, 192);
  ASSERT_TRUE(encoded.ok());
  std::copy(encoded->begin(), encoded->end(),
            fixture.bytes.begin() + fixture.Entry(412).pc_address);
  GrowActorFixture(fixture);
  const auto root = test::UniqueTempPath("slots");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  WriteBytes(source, fixture.bytes);

  std::unique_ptr<editor::EditorManager> manager;
  editor::OverworldEditor* editor = nullptr;
  auto open = [&] {
    editor = nullptr;
    manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    editor->SetPreviewStoryState(1);
    ASSERT_TRUE(editor->overworld().LoadSprites().ok());
  };
  auto insert = [&](float x) {
    return editor->entity_mutation_service()->InsertEntity(
        "sprite", ImVec2(x, 3104), 0xB0, 1);
  };
  auto cold = [&] {
    Rom reopened;
    EXPECT_TRUE(reopened.LoadFromFile(source.string()).ok());
    return Metadata(reopened);
  };

  ASSERT_NO_FATAL_FAILURE(open());
  auto* service = editor->entity_mutation_service();
  for (uint32_t id : {0x5005u, 0x5002u}) {
    ASSERT_TRUE(service->DeleteSprite(FindId(editor->overworld(), id), 1).ok());
  }
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  // This session's Undo can still restore both sprites, so their slots stay.
  const auto held = insert(32);
  ASSERT_TRUE(held.ok()) << held.status;
  EXPECT_FALSE(
      static_cast<zelda3::Sprite*>(held.entity)->placement_id().has_value());
  ASSERT_TRUE(editor->Undo().ok());
  ASSERT_TRUE(editor->Undo().ok());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  EXPECT_EQ(cold().placements[1].state, rom::NativePlacementState::kBound);
  ASSERT_TRUE(editor->Redo().ok());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  const auto deleted = cold();
  ASSERT_EQ(deleted.placements.size(), rom::kNativeAuthoringMetadataSlots);
  ASSERT_EQ(deleted.placements[1].state, rom::NativePlacementState::kDeleted);
  ASSERT_EQ(deleted.placements[2].state, rom::NativePlacementState::kDeleted);

  ASSERT_NO_FATAL_FAILURE(open());
  const auto first = insert(32);
  ASSERT_TRUE(first.ok()) << first.status;
  const auto first_id =
      static_cast<zelda3::Sprite*>(first.entity)->placement_id();
  EXPECT_EQ(first_id, full.next_placement_id);
  // Undo and Redo keep the new identity bound to the slot it took.
  ASSERT_TRUE(editor->Undo().ok());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  EXPECT_EQ(cold().placements[1].id, first_id);
  EXPECT_EQ(cold().placements[1].state, rom::NativePlacementState::kDeleted);
  ASSERT_TRUE(editor->Redo().ok());
  const auto second = insert(64);
  ASSERT_TRUE(second.ok()) << second.status;
  const auto second_id =
      static_cast<zelda3::Sprite*>(second.entity)->placement_id();
  // Only two slots were deleted; live records are never taken.
  const auto third = insert(96);
  ASSERT_TRUE(third.ok()) << third.status;
  EXPECT_FALSE(
      static_cast<zelda3::Sprite*>(third.entity)->placement_id().has_value());
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());

  const auto after = cold();
  ASSERT_EQ(after.placements.size(), deleted.placements.size());
  EXPECT_EQ(after.next_placement_id, full.next_placement_id + 2);
  for (size_t i = 0; i < after.placements.size(); ++i) {
    SCOPED_TRACE(i);
    if (i == 1 || i == 2) {
      EXPECT_EQ(after.placements[i].id, i == 1 ? first_id : second_id);
      EXPECT_EQ(after.placements[i].state, rom::NativePlacementState::kBound);
    } else if (i > 4) {
      EXPECT_EQ(after.placements[i], deleted.placements[i]);
    } else {
      EXPECT_EQ(after.placements[i].id, deleted.placements[i].id);
      EXPECT_EQ(after.placements[i].state, deleted.placements[i].state);
    }
  }
  ASSERT_NO_FATAL_FAILURE(open());
  EXPECT_NE(FindId(editor->overworld(), *first_id), nullptr);
  EXPECT_NE(FindId(editor->overworld(), *second_id), nullptr);
  EXPECT_EQ(FindId(editor->overworld(), 0x5002), nullptr);
  EXPECT_EQ(FindId(editor->overworld(), 0x5005), nullptr);
}

TEST_F(NativePlacementSaveTest, ExhaustedIdsRefuseButAFullTableDoesNot) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  for (bool full : {false, true}) {
    SCOPED_TRACE(full);
    NativeDirectoryFixture fixture;
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    fixture.UpgradeToRevision4();
    auto metadata = fixture.SeedCanonicalPlacementRows();
    if (full) {
      while (metadata.placements.size() < rom::kNativeAuthoringMetadataSlots) {
        metadata.placements.push_back(
            {metadata.next_placement_id++, rom::NativePlacementState::kPending,
             rom::NativeAuthoringDoorPlacement{0xB0, 0, 0, std::nullopt,
                                               std::nullopt}});
      }
    } else {
      metadata.next_placement_id = std::numeric_limits<uint32_t>::max();
    }
    const auto encoded =
        rom::EncodeNativeOverworldAuthoringMetadata(metadata, 192);
    ASSERT_TRUE(encoded.ok());
    std::copy(encoded->begin(), encoded->end(),
              fixture.bytes.begin() + fixture.Entry(412).pc_address);
    fixture.Seal();
    Rom document;
    ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
    zelda3::Overworld world(&document);
    ASSERT_TRUE(world.Load(&document).ok());
    const auto count = world.sprites(1).size();
    editor::EntityMutationService service(world);
    const auto inserted =
        service.InsertEntity("sprite", ImVec2(32, 3104), 0xB0, 1);
    EXPECT_EQ(
        inserted.status.code(),
        full ? absl::StatusCode::kOk : absl::StatusCode::kResourceExhausted)
        << inserted.status;
    EXPECT_EQ(world.sprites(1).size(), count + (full ? 1 : 0));
    // Either way the insert leaves the table and the ROM alone.
    const auto after = world.ProposeNativeAuthoringMetadataForSave();
    ASSERT_TRUE(after.ok()) << after.status();
    EXPECT_EQ(*after, metadata);
    EXPECT_EQ(document.vector(), fixture.bytes);
    EXPECT_FALSE(document.dirty());
  }
}

// The editor says when sprites are about to stop getting placement IDs.
TEST_F(NativePlacementSaveTest, WarnsWhileTheTableStillHasRoom) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  // `spare` slots are free: never used, or held by saved deleted sprites.
  for (const bool tombstones : {false, true}) {
    SCOPED_TRACE(tombstones);
    constexpr size_t kSpare = 18;
    NativeDirectoryFixture fixture;
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    fixture.UpgradeToRevision4();
    auto metadata = fixture.SeedCanonicalPlacementRows();
    while (metadata.placements.size() <
           rom::kNativeAuthoringMetadataSlots - kSpare) {
      metadata.placements.push_back(
          {metadata.next_placement_id++, rom::NativePlacementState::kPending,
           rom::NativeAuthoringDoorPlacement{0xB0, 0, 0, std::nullopt,
                                             std::nullopt}});
    }
    for (size_t i = 0; tombstones && i < kSpare; ++i) {
      metadata.placements.push_back(
          {metadata.next_placement_id++, rom::NativePlacementState::kDeleted,
           rom::NativeAuthoringSpritePlacement{1, 0xB0, 0, {14, 23, 0x52}}});
    }
    const auto encoded =
        rom::EncodeNativeOverworldAuthoringMetadata(metadata, 192);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    std::copy(encoded->begin(), encoded->end(),
              fixture.bytes.begin() + fixture.Entry(412).pc_address);
    fixture.Seal();
    Rom document;
    ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
    zelda3::Overworld world(&document);
    ASSERT_TRUE(world.Load(&document).ok());
    ASSERT_TRUE(world.LoadSprites().ok());
    editor::EntityMutationService service(world);
    int column = 0;
    auto insert = [&] {
      return service.InsertEntity(
          "sprite", ImVec2(static_cast<float>(16 * column++), 3104), 0xB0, 1);
    };
    auto says = [](const auto& result, const char* text) {
      return result.warning_message.find(text) != std::string::npos;
    };

    // Control: 17 slots remain after this one, so nothing is said.
    const auto roomy = insert();
    ASSERT_TRUE(roomy.ok()) << roomy.status;
    EXPECT_FALSE(says(roomy, "placement slots")) << roomy.warning_message;
    const auto near_full = insert();
    ASSERT_TRUE(near_full.ok()) << near_full.status;
    EXPECT_TRUE(says(near_full, "16 of 255 placement slots left"))
        << near_full.warning_message;
    EXPECT_FALSE(says(near_full, "reopen the ROM to free"))
        << near_full.warning_message;

    // A sprite deleted now keeps its slot for Undo until the ROM is reopened.
    ASSERT_TRUE(service.DeleteSprite(FindId(world, 0x5002), 1).ok());
    const auto held = insert();
    ASSERT_TRUE(held.ok()) << held.status;
    EXPECT_TRUE(says(held, "15 of 255 placement slots left"))
        << held.warning_message;
    EXPECT_TRUE(says(held, "reopen the ROM to free 1 more"))
        << held.warning_message;
    FindId(world, 0x5002)->set_deleted(false);

    for (int left = 14; left >= 0; --left) {
      SCOPED_TRACE(left);
      const auto result = insert();
      ASSERT_TRUE(result.ok()) << result.status;
      EXPECT_TRUE(says(result, "placement slots")) << result.warning_message;
      if (left == 0)
        EXPECT_TRUE(says(result, "All 255 placement slots are in use"))
            << result.warning_message;
    }
    // Later sprites go in without an ID, and the editor does not repeat itself.
    const auto untracked = insert();
    ASSERT_TRUE(untracked.ok()) << untracked.status;
    EXPECT_FALSE(static_cast<zelda3::Sprite*>(untracked.entity)
                     ->placement_id()
                     .has_value());
    EXPECT_FALSE(says(untracked, "placement slots"))
        << untracked.warning_message;
  }
}

// The table holds authoring identities only, so a full one must not stop a
// sprite from being added, edited, saved and read back.
TEST_F(NativePlacementSaveTest, FullTableKeepsTakingSprites) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kSaveOverworldMaps = false;
  core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
  core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  auto full = fixture.SeedCanonicalPlacementRows();
  while (full.placements.size() < rom::kNativeAuthoringMetadataSlots) {
    full.placements.push_back({full.next_placement_id++,
                               rom::NativePlacementState::kPending,
                               rom::NativeAuthoringDoorPlacement{
                                   0xB0, 0, 0, std::nullopt, std::nullopt}});
  }
  const auto encoded = rom::EncodeNativeOverworldAuthoringMetadata(full, 192);
  ASSERT_TRUE(encoded.ok()) << encoded.status();
  std::copy(encoded->begin(), encoded->end(),
            fixture.bytes.begin() + fixture.Entry(412).pc_address);
  GrowActorFixture(fixture);
  const auto root = test::UniqueTempPath("untracked");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  WriteBytes(source, fixture.bytes);

  std::unique_ptr<editor::EditorManager> manager;
  editor::OverworldEditor* editor = nullptr;
  auto open = [&] {
    editor = nullptr;
    manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    editor->SetPreviewStoryState(1);
    ASSERT_TRUE(editor->overworld().LoadSprites().ok());
  };
  auto save = [&] {
    const auto status = manager->SaveCurrentSession(false);
    ASSERT_TRUE(status.ok()) << status;
    // No save here may touch the table, whatever happens to the sprite.
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(source.string()).ok());
    EXPECT_EQ(Metadata(reopened), full);
  };
  // Every live sprite in every list, so an edit that spills shows up.
  using Row = std::tuple<int, int, int, int, int>;
  auto rows = [&] {
    std::vector<Row> result;
    for (int phase = 0; phase < 3; ++phase)
      for (const auto& s : editor->overworld().sprites(phase))
        if (!s.deleted())
          result.emplace_back(phase, s.map_id(), s.x(), s.y(), s.id());
    std::sort(result.begin(), result.end());
    return result;
  };
  auto plus = [](std::vector<Row> base, Row extra) {
    base.insert(std::upper_bound(base.begin(), base.end(), extra), extra);
    return base;
  };
  auto at = [&](int x) -> zelda3::Sprite* {
    for (auto& s : *editor->overworld().mutable_sprites(1))
      if (!s.deleted() && s.map_id() == 0xB0 && s.x() == x && s.y() == 3104)
        return &s;
    return nullptr;
  };

  // An untouched project saves back byte for byte.
  ASSERT_NO_FATAL_FAILURE(open());
  const auto original = rows();
  ASSERT_NO_FATAL_FAILURE(save());
  EXPECT_EQ(ReadBytes(source), fixture.bytes);

  // Add, with Undo and Redo, then save and reopen.
  auto& world = editor->overworld();
  const auto added = editor->entity_mutation_service()->InsertEntity(
      "sprite", ImVec2(32, 3104), 0xB0, 1);
  ASSERT_TRUE(added.ok()) << added.status;
  const int id = static_cast<zelda3::Sprite*>(added.entity)->id();
  EXPECT_FALSE(at(32)->placement_id().has_value());
  EXPECT_TRUE(world.HasPendingNativeSpriteChanges());
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(rows(), original);
  ASSERT_TRUE(editor->Redo().ok());
  const auto with_added = plus(original, {1, 0xB0, 32, 3104, id});
  EXPECT_EQ(rows(), with_added);
  ASSERT_NO_FATAL_FAILURE(save());
  EXPECT_FALSE(world.HasPendingNativeSpriteChanges());
  ASSERT_NO_FATAL_FAILURE(open());
  EXPECT_EQ(rows(), with_added);
  EXPECT_NE(FindId(editor->overworld(), 0x5004), nullptr);

  // Move.
  ASSERT_NE(at(32), nullptr);
  auto moved = *at(32);
  moved.set_x(64);
  ASSERT_TRUE(editor->ApplySpriteEdit(at(32), moved).ok());
  ASSERT_NO_FATAL_FAILURE(save());
  ASSERT_NO_FATAL_FAILURE(open());
  EXPECT_EQ(rows(), plus(original, {1, 0xB0, 64, 3104, id}));

  // Remove: the ROM's lists are back to where they started.
  ASSERT_NE(at(64), nullptr);
  ASSERT_TRUE(editor->entity_mutation_service()->DeleteSprite(at(64), 1).ok());
  ASSERT_NO_FATAL_FAILURE(save());
  ASSERT_NO_FATAL_FAILURE(open());
  EXPECT_EQ(rows(), original);

  // An area resize can still be undone past an insert that was undone.
  auto& resized = editor->overworld();
  const auto area = resized.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(area.ok()) << area.status();
  ASSERT_TRUE(
      resized.ConfigureMultiAreaMap(0xB0, zelda3::AreaSizeEnum::SmallArea)
          .ok());
  const auto later = editor->entity_mutation_service()->InsertEntity(
      "sprite", ImVec2(48, 3120), 0xB0, 1);
  ASSERT_TRUE(later.ok()) << later.status;
  EXPECT_FALSE(resized.RestoreNativeAreaSnapshot(*area).ok());
  ASSERT_TRUE(editor->Undo().ok());
  const auto restored = resized.RestoreNativeAreaSnapshot(*area);
  ASSERT_TRUE(restored.ok()) << restored;
  EXPECT_EQ(rows(), original);
}

// Without a slot to run out of, position and list length still have to hold.
TEST_F(NativePlacementSaveTest, FullTableStillChecksPositionAndListLength) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  auto full = fixture.SeedCanonicalPlacementRows();
  while (full.placements.size() < rom::kNativeAuthoringMetadataSlots) {
    full.placements.push_back({full.next_placement_id++,
                               rom::NativePlacementState::kPending,
                               rom::NativeAuthoringDoorPlacement{
                                   0xB0, 0, 0, std::nullopt, std::nullopt}});
  }
  const auto encoded = rom::EncodeNativeOverworldAuthoringMetadata(full, 192);
  ASSERT_TRUE(encoded.ok()) << encoded.status();
  std::copy(encoded->begin(), encoded->end(),
            fixture.bytes.begin() + fixture.Entry(412).pc_address);
  GrowActorFixture(fixture);
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld world(&document);
  ASSERT_TRUE(world.Load(&document).ok());
  ASSERT_TRUE(world.LoadSprites().ok());
  editor::EntityMutationService service(world);
  int live = 5;  // the fixture's own sprites on this map
  for (int n = 0; live < 128; ++n, ++live) {
    const auto result =
        service.InsertEntity("sprite",
                             ImVec2(static_cast<float>(n % 64 * 16),
                                    static_cast<float>(3104 + n / 64 * 16)),
                             0xB0, 1);
    ASSERT_TRUE(result.ok()) << live << ": " << result.status;
  }
  const auto count = world.sprites(1).size();
  const auto over = service.InsertEntity("sprite", ImVec2(32, 3200), 0xB0, 1);
  EXPECT_EQ(over.status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_NE(over.status.message().find("list is full"), absl::string_view::npos)
      << over.status;
  EXPECT_EQ(world.sprites(1).size(), count);

  auto off_grid = world.sprites(1).back();
  off_grid.set_x(40);
  off_grid.set_untracked_insert(false);
  EXPECT_EQ(
      world.ReserveNativeAuthoringSpritePlacement(1, 0xB0, &off_grid).code(),
      absl::StatusCode::kInvalidArgument);
  auto outside = world.sprites(1).back();
  outside.set_x(1024);
  EXPECT_EQ(
      world.ReserveNativeAuthoringSpritePlacement(1, 0xB0, &outside).code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_FALSE(off_grid.untracked_insert());
  EXPECT_EQ(*world.ProposeNativeAuthoringMetadataForSave(), full);
}

// This fixture's list pool for maps $00-$9F is already full. The insert itself
// succeeds and only Save would refuse, so the insert has to say so.
TEST_F(NativePlacementSaveTest, WarnsWhenMainSpriteListsWillNotFit) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  zelda3::Overworld world(&document);
  ASSERT_TRUE(world.Load(&document).ok());
  ASSERT_TRUE(world.LoadSprites().ok());
  const auto before = world.native_main_sprite_data();
  ASSERT_TRUE(before.has_value());
  EXPECT_LE(before->used, before->total);
  auto save_status = [&] {
    const auto edits = world.PrepareNativeSpriteSave();
    return edits.ok()
               ? rom::PlanNativeOverworldSpriteSave(document.vector(), *edits)
                     .status()
               : edits.status();
  };
  editor::EntityMutationService service(world);
  // Control: the Lyra Sea maps use another pool.
  const auto sea = service.InsertEntity("sprite", ImVec2(16, 3104), 0xB0, 1);
  ASSERT_TRUE(sea.ok()) << sea.status;
  EXPECT_EQ(sea.warning_message.find("maps $00-$9F"), std::string::npos)
      << sea.warning_message;
  EXPECT_EQ(world.native_main_sprite_data()->used, before->used);

  const auto main = service.InsertEntity("sprite", ImVec2(1040, 16), 2, 1);
  ASSERT_TRUE(main.ok()) << main.status;
  EXPECT_NE(main.warning_message.find("Save will be refused"),
            std::string::npos)
      << main.warning_message;
  EXPECT_GT(world.native_main_sprite_data()->used, before->total);
  EXPECT_EQ(save_status().code(), absl::StatusCode::kResourceExhausted);
  world.mutable_sprites(1)->back().set_deleted(true);
  EXPECT_EQ(world.native_main_sprite_data()->used, before->used);
}

}  // namespace
}  // namespace yaze
