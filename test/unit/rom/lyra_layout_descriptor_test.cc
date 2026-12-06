#include <gtest/gtest.h>

#include "absl/strings/str_format.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "absl/cleanup/cleanup.h"
#include "app/editor/editor_manager.h"
#include "app/editor/overworld/canvas/overworld_context_target.h"
#include "app/editor/overworld/entity/entity_operations.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/editor/system/session/collision_source_pairing.h"
#include "app/editor/system/session/rom_file_manager.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/automation/widget_id_registry.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/handlers/rom/rom_commands.h"
#include "cli/handlers/tools/overworld_validate_commands.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "core/source_artifact_publisher.h"
#include "editor_test_support.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "fixtures/expanded_overworld/synthetic_fixture_data.h"
#include "framework/headless_editor_test.h"
#include "framework/rom_save_fault.h"
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "miniz/miniz.h"
#undef MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "rom/lyra_layout_descriptor.h"
#include "rom/native_overworld_authoring_metadata.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "rom/write_fence.h"
#include "unique_temp_path.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/lyra_terrain_source.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_geometry.h"
#include "zelda3/overworld/overworld_sprite_io.h"
#include "zelda3/overworld/overworld_terrain_io.h"

namespace yaze::editor {
class NativePropertySaveTestPeer {
 public:
  static absl::Status Apply(OverworldEditor& editor,
                            const OverworldPropertyEdit& edit) {
    return editor.map_properties_system_->ApplyPropertyEdit(edit);
  }
  static absl::Status CheckSupported(OverworldEditor& editor,
                                     const OverworldPropertyEdit& edit) {
    return editor.map_properties_system_->CheckPropertyEditSupported(edit);
  }
  static LyraTerrainCanvas& Canvas(OverworldEditor& editor) {
    return editor.lyra_canvas_;
  }
  static UndoManager& History(OverworldEditor& editor) {
    return editor.undo_manager_;
  }
  static void DrawQuickProperties(OverworldEditor& editor, int map_id,
                                  bool compact) {
    editor.sidebar_->DrawQuickProperties(map_id, editor.map_pinned(),
                                         editor.TerrainProject(), compact);
  }
  static core::LyraMapProperties& Draft(OverworldEditor& editor,
                                        int map_index) {
    return editor.lyra_canvas_.PropertyDraftFor(map_index, &editor.overworld());
  }
  static absl::StatusOr<core::LyraMapProperties> CopyNativeGraphics(
      OverworldEditor& editor, int source_map,
      core::LyraMapProperties candidate) {
    return editor.lyra_canvas_.CopyNativeGraphicsSettings(
        editor.overworld(), source_map, std::move(candidate));
  }
  static absl::Status ApplyDraft(OverworldEditor& editor, int map_index) {
    return editor.lyra_canvas_.ApplyPropertyDraft(map_index, editor.overworld(),
                                                  editor.undo_manager_);
  }
  static void RevertDraft(OverworldEditor& editor, int map_index) {
    editor.lyra_canvas_.RevertPropertyDraft(map_index, &editor.overworld());
  }
  static void InstallSidecar(
      OverworldEditor& editor,
      std::shared_ptr<core::LyraTerrainDocument> document) {
    editor.lyra_canvas_.document_ = std::move(document);
  }
};
}  // namespace yaze::editor

namespace yaze {
namespace {

using test::native_overworld::FixtureDir;
using test::native_overworld::NativeDirectoryFixture;
using test::native_overworld::Put32;
using test::native_overworld::ReadBytes;
using test::native_overworld::Reseal;
using test::native_overworld::ResolvePreviewFixturePath;
using test::native_overworld::WriteBytes;

// Compare the editable logical model, independently of the serializer's packed
// Tile32 dictionaries and terrain allocation. A page-local definition must never
// silently replace a global definition or alter a different page's grid.
struct NativeModelSnapshot {
  std::vector<std::array<uint16_t, 1024>> maps;
  std::vector<gfx::Tile16> global_definitions;
};

NativeModelSnapshot CaptureNativeModel(zelda3::Overworld& world) {
  NativeModelSnapshot result;
  result.global_definitions = world.tiles16();
  result.maps.resize(world.materialized_map_count());
  for (size_t map = 0; map < result.maps.size(); ++map) {
    const auto& tiles = world.GetMapTiles(map / 64);
    for (int y = 0; y < 32; ++y)
      for (int x = 0; x < 32; ++x)
        result.maps[map][y * 32 + x] =
            tiles[(map % 8) * 32 + x][((map % 64) / 8) * 32 + y];
  }
  return result;
}

void ExpectNativeModelPreserved(const NativeModelSnapshot& expected,
                                zelda3::Overworld& world) {
  const auto actual = CaptureNativeModel(world);
  EXPECT_EQ(actual.global_definitions, expected.global_definitions);
  ASSERT_EQ(actual.maps.size(), expected.maps.size());
  for (size_t map = 0; map < expected.maps.size(); ++map) {
    SCOPED_TRACE(absl::StrFormat("map $%02X", map));
    EXPECT_EQ(actual.maps[map], expected.maps[map]);
  }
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

std::array<uint16_t, 256> DecodePilotLiterals(
    const std::vector<uint8_t>& bytes) {
  std::array<uint16_t, 256> tiles{};
  // Independent byte-level oracle for this writer's literal-only encoding.
  // Do not call the production descriptor decoder for persisted terrain proof.
  for (size_t pc : {size_t{0x132000}, size_t{0x132200}}) {
    EXPECT_EQ(bytes[pc], 0xE0);
    EXPECT_EQ(bytes[pc + 1], 0xFF);
    EXPECT_EQ(bytes[pc + 258], 0xFF);
  }
  for (size_t i = 0; i < tiles.size(); ++i) {
    tiles[i] = (bytes[0x132002 + i] << 8) | bytes[0x132202 + i];
  }
  return tiles;
}

bool PilotWriteOwns(size_t pc) {
  return (pc >= 0x132000 && pc < 0x132103) ||
         (pc >= 0x132200 && pc < 0x132303) ||
         (pc >= 0x14701C && pc < 0x147020) ||
         (pc >= 0x14724C && pc < 0x147250) || (pc >= 0x14725C && pc < 0x147260);
}

TEST(LyraA0TerrainTest, Revision2CapabilityDoesNotEnableGenericWrites) {
  auto bytes = ReadBytes("EXPANDED_OVERWORLD_WRITABLE_A0.bin");
  const auto offline = rom::InspectLyraLayout(bytes.data(), bytes.size());
  ASSERT_EQ(offline.presence, rom::LyraLayoutPresence::kValid) << offline.error;
  EXPECT_TRUE(offline.a0_terrain_write_supported);
  EXPECT_TRUE(offline.offline_only);
  EXPECT_FALSE(offline.write_supported);
  ASSERT_EQ(offline.entries.size(), 36u);
  EXPECT_EQ(offline.entries.back().pc_address, 0x132000u);
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(bytes).ok());
  EXPECT_FALSE(loaded.CheckLayoutWritable().ok());
  EXPECT_FALSE(loaded.WriteByte(0x100, 1).ok());
  EXPECT_FALSE(loaded.WriteWord(0x132002, 1).ok());
  EXPECT_FALSE(loaded.SaveToFile({}).ok());

  bytes[0x147015] = 2;
  bytes[0x147010] = 161;
  bytes[offline.entries[28].pc_address + 0xA0] = 0;
  Reseal(&bytes, offline);
  const auto runtime = rom::InspectLyraLayout(bytes.data(), bytes.size());
  ASSERT_EQ(runtime.presence, rom::LyraLayoutPresence::kValid) << runtime.error;
  EXPECT_FALSE(runtime.offline_only);
  EXPECT_FALSE(runtime.a0_terrain_write_supported);
  EXPECT_FALSE(runtime.write_supported);
  EXPECT_FALSE(
      rom::SerializeLyraA0Terrain(bytes, DecodePilotLiterals(bytes)).ok());
  for (const auto [flags, active] : {std::pair{2, 160}, std::pair{3, 161},
                                     std::pair{7, 161}, std::pair{3, 192}}) {
    auto invalid = bytes;
    invalid[0x147015] = flags;
    invalid[0x147010] = active;
    Reseal(&invalid, offline);
    EXPECT_EQ(rom::InspectLyraLayout(invalid.data(), invalid.size()).presence,
              rom::LyraLayoutPresence::kInvalid);
  }
}

TEST(LyraA0TerrainTest, RejectsSlotAliasesConsumedOverlapsAndOverflow) {
  const auto bytes = ReadBytes("EXPANDED_OVERWORLD_WRITABLE_A0.bin");
  const auto layout = rom::InspectLyraLayout(bytes.data(), bytes.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid);
  auto invalid = bytes;
  // A legacy stream starts before the reservation but consumes its first bytes.
  const size_t start = 0x131F00;
  invalid[start] = 0xE0;
  invalid[start + 1] = 0xFF;
  std::fill_n(invalid.begin() + start + 2, 256, 0);
  invalid[start + 258] = 0xFF;
  const size_t pointer = layout.entries[19].pc_address;
  const uint32_t snes = 0x269F00;
  for (int i = 0; i < 3; ++i)
    invalid[pointer + i] = static_cast<uint8_t>(snes >> (8 * i));
  Reseal(&invalid, layout);
  auto checked = rom::InspectLyraLayout(invalid.data(), invalid.size());
  EXPECT_EQ(checked.presence, rom::LyraLayoutPresence::kInvalid);
  EXPECT_NE(checked.error.find("overlaps another map"), std::string::npos);

  invalid = bytes;
  // Both A0 halves must point to their own exact slot, without aliasing.
  const size_t low_pointer = layout.entries[20].pc_address + 0xA0 * 3;
  std::copy_n(bytes.begin() + layout.entries[19].pc_address + 0xA0 * 3, 3,
              invalid.begin() + low_pointer);
  Reseal(&invalid, layout);
  EXPECT_EQ(rom::InspectLyraLayout(invalid.data(), invalid.size()).presence,
            rom::LyraLayoutPresence::kInvalid);

  invalid = bytes;
  for (size_t i = 0; i < 256; ++i) {
    invalid[0x132000 + i * 2] = 0;  // 256 one-byte literal commands.
    invalid[0x132001 + i * 2] = 0x21;
  }
  invalid[0x132200] =
      0xFF;  // Consumed extent is 513, beyond the 512-byte slot.
  Reseal(&invalid, layout);
  checked = rom::InspectLyraLayout(invalid.data(), invalid.size());
  EXPECT_EQ(checked.presence, rom::LyraLayoutPresence::kInvalid);
  EXPECT_NE(checked.error.find("dedicated slot"), std::string::npos);

  invalid = bytes;
  invalid[0x147020 + 35 * 16 + 10] = 1;  // 513-byte stride.
  Reseal(&invalid, layout);
  EXPECT_EQ(rom::InspectLyraLayout(invalid.data(), invalid.size()).presence,
            rom::LyraLayoutPresence::kInvalid);
}

TEST(LyraA0TerrainTest, AtomicSaveAsGuardsSourceSnapshotAndEntryAnchors) {
  const auto bytes = ReadBytes("EXPANDED_OVERWORLD_WRITABLE_A0.bin");
  const auto source = test::UniqueTempPath("lyra_a0_source", ".sfc");
  const auto target = test::UniqueTempPath("lyra_a0_target", ".sfc");
  WriteBytes(source, bytes);
  WriteBytes(target, bytes);
  const auto cleanup = absl::MakeCleanup([&] {
    std::filesystem::remove(source);
    std::filesystem::remove(target);
    for (const auto& entry :
         std::filesystem::directory_iterator(target.parent_path())) {
      if (entry.path().string().starts_with(target.string() + "_backup_"))
        std::filesystem::remove(entry.path());
    }
  });
  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromFile(source.string()).ok());
  auto tiles = DecodePilotLiterals(bytes);
  tiles[5 * 16 + 5] = 0x20B2;
  loaded.set_dirty(true);
  {
    ScopedRomReadOnly read_only(loaded);
    const auto refused = loaded.SaveLyraA0TerrainAs(tiles, target.string());
    EXPECT_EQ(refused.code(), absl::StatusCode::kPermissionDenied);
    EXPECT_EQ(loaded.vector(), bytes);
    EXPECT_EQ(loaded.filename(), source.string());
    EXPECT_EQ(ReadBytes(source), bytes);
    EXPECT_EQ(ReadBytes(target), bytes);
  }
  EXPECT_FALSE(loaded.SaveLyraA0TerrainAs(tiles, source.string()).ok());
  loaded.mutable_vector()[0x100] ^= 1;
  EXPECT_FALSE(loaded.SaveLyraA0TerrainAs(tiles, target.string()).ok());
  EXPECT_EQ(ReadBytes(target), bytes);
  loaded.mutable_vector()[0x100] ^= 1;
  auto blocked = tiles;
  blocked[7 * 16 + 7] = 0x20B2;
  EXPECT_FALSE(loaded.SaveLyraA0TerrainAs(blocked, target.string()).ok());
  EXPECT_EQ(ReadBytes(target), bytes);
  Rom::SetStagingFailureForTesting(true);
  const auto reset_staging =
      absl::MakeCleanup([] { Rom::SetStagingFailureForTesting(false); });
  EXPECT_FALSE(loaded.SaveLyraA0TerrainAs(tiles, target.string()).ok());
  EXPECT_EQ(loaded.vector(), bytes);
  EXPECT_EQ(loaded.filename(), source.string());
  EXPECT_TRUE(loaded.dirty());
  EXPECT_EQ(ReadBytes(source), bytes);
  EXPECT_EQ(ReadBytes(target), bytes);
}

TEST(LyraLayoutDescriptorTest, NativeTerrainPublicationKeepsGuardsAndMirrors) {
  NativeDirectoryFixture fixture;
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  const auto original = document.vector();
  ASSERT_TRUE(document.CheckLayoutSaveable().ok());
  EXPECT_FALSE(document.CheckLayoutWritable().ok());
  EXPECT_FALSE(document.WriteByte(fixture.Entry(400).pc_address, 1).ok());
  EXPECT_FALSE(document.WriteWord(fixture.Entry(400).pc_address, 1).ok());
  EXPECT_EQ(document.vector(), original);
  for (size_t pc : {size_t{0x1234}, size_t{fixture.Entry(200).pc_address},
                    size_t{fixture.Entry(300).pc_address}, size_t{0x14701C},
                    fixture.EntryPc(20) + 4}) {
    auto candidate = original;
    candidate[pc] ^= 1;
    EXPECT_FALSE(document.CommitNativeTerrainImage(original, candidate).ok())
        << std::hex << pc;
    EXPECT_EQ(document.vector(), original);
    EXPECT_FALSE(document.dirty());
  }
  auto candidate = original;
  candidate[fixture.Entry(400).pc_address] ^= 1;
  {
    ScopedRomReadOnly read_only(document);
    EXPECT_FALSE(document.CommitNativeTerrainImage(original, candidate).ok());
    EXPECT_FALSE(document.CheckLayoutSaveable().ok());
  }
  {
    rom::WriteFence fence;
    ASSERT_TRUE(fence
                    .Allow(fixture.Entry(400).pc_address,
                           fixture.Entry(400).pc_address + 32768,
                           "dictionary only, no CRC permission")
                    .ok());
    rom::ScopedWriteFence scope(&document, &fence);
    EXPECT_FALSE(document.CommitNativeTerrainImage(original, candidate).ok());
    EXPECT_TRUE(fence.written_ranges().empty());
  }
  EXPECT_EQ(document.vector(), original);
  auto stale = original;
  stale[0x1234] ^= 1;
  EXPECT_FALSE(document.CommitNativeTerrainImage(stale, candidate).ok());
  auto divergent = original;
  divergent[fixture.Entry(20).pc_address] ^= 1;
  EXPECT_FALSE(document.CommitNativeTerrainImage(original, divergent).ok());
  auto broken = original;
  // Both tables agree but the stream is outside all declared pools.
  for (size_t pc : {size_t{0x1794D}, size_t{fixture.Entry(20).pc_address}}) {
    broken[pc] = 0;
    broken[pc + 1] = 0x80;
    broken[pc + 2] = 0x7E;
  }
  EXPECT_FALSE(document.CommitNativeTerrainImage(original, broken).ok());
  EXPECT_EQ(document.vector(), original);
  ASSERT_TRUE(document.CommitNativeTerrainImage(original, candidate).ok());
  EXPECT_TRUE(document.dirty());
  EXPECT_EQ(document.InspectLyraLayout().presence,
            rom::LyraLayoutPresence::kValid);
  const auto saved = document.vector();
  // A stale descriptor CRC alone loads with a warning; Save reseals it.
  auto damaged_crc = saved;
  damaged_crc[0x14701C] ^= 1;
  Rom stale_descriptor;
  ASSERT_TRUE(stale_descriptor.LoadFromData(damaged_crc).ok());
  const auto stale_layout = stale_descriptor.InspectLyraLayout();
  EXPECT_EQ(stale_layout.presence, rom::LyraLayoutPresence::kValid)
      << stale_layout.error;
  EXPECT_TRUE(stale_layout.descriptor_crc_stale);
  EXPECT_TRUE(stale_descriptor.CheckLayoutSaveable().ok());
}

TEST(LyraLayoutDescriptorTest, NativeDirectoryLoadsStaleDataCrcAndSaveReseals) {
  NativeDirectoryFixture fixture;
  const uint32_t pc = fixture.Entry(400).pc_address;
  fixture.bytes[pc] ^= 1;  // Another tool edited the Tile16 table payload.
  const auto layout =
      rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  EXPECT_EQ(layout.stale_crc_entry_ids, std::vector<uint16_t>{400});
  EXPECT_FALSE(layout.descriptor_crc_stale);

  Rom loaded;
  ASSERT_TRUE(loaded.LoadFromData(fixture.bytes).ok());
  ASSERT_TRUE(loaded.CheckLayoutSaveable().ok());
  const auto target = yaze::test::UniqueTempPath("lyra_stale_crc", ".sfc");
  ASSERT_TRUE(loaded.SaveToFile({.filename = target.string()}).ok());
  const auto written = ReadBytes(target);
  std::filesystem::remove(target);
  ASSERT_EQ(written.size(), fixture.bytes.size());
  EXPECT_EQ(written[pc], fixture.bytes[pc]);
  const auto resealed = rom::InspectLyraLayout(written.data(), written.size());
  ASSERT_EQ(resealed.presence, rom::LyraLayoutPresence::kValid)
      << resealed.error;
  EXPECT_FALSE(resealed.has_stale_crcs());
  auto report = rom::CheckLyraLayoutCrcs(written.data(), written.size());
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_FALSE(report->stale());
}

TEST(LyraLayoutDescriptorTest, NativeTerrainPlannerUsesCompleteDirectory) {
  for (int capacity : {160, 192}) {
    NativeDirectoryFixture fixture(capacity);
    Rom document;
    ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
    auto storage = zelda3::ResolveNativeOverworldTerrainStorage(document);
    ASSERT_TRUE(storage.ok()) << storage.status();
    std::vector<zelda3::OverworldTerrainPage> pages(capacity);
    const auto layout = document.InspectLyraLayout();
    for (int map = 0; map < capacity; ++map) {
      const auto decoded =
          rom::LyraMapTile32(layout, document.data(), document.size(), map);
      ASSERT_TRUE(decoded.has_value());
      pages[map] = *decoded;
    }
    pages[0][5] = 0x1234;
    pages[0x9F][7] = 0x1234;
    if (capacity == 192) {
      pages[0xA0][9] = 0x0056;
      pages[0xBF][11] = 0x1234;
      auto partial = *storage;
      partial.map_count = 160;
      EXPECT_FALSE(
          zelda3::PlanOverworldTerrainSave(document, partial, pages).ok());
    }
    auto wrong_pool = *storage;
    wrong_pool.stream_regions[0].start += 4;
    EXPECT_FALSE(
        zelda3::PlanOverworldTerrainSave(document, wrong_pool, pages).ok());
    auto plan = zelda3::PlanOverworldTerrainSave(document, *storage, pages);
    ASSERT_TRUE(plan.ok()) << plan.status();
    const auto applied = zelda3::ApplyOverworldTerrainSave(document, *plan);
    ASSERT_TRUE(applied.ok()) << applied;
    const auto saved_layout = document.InspectLyraLayout();
    ASSERT_EQ(saved_layout.presence, rom::LyraLayoutPresence::kValid);
    for (int map = 0; map < capacity; ++map) {
      const auto decoded = rom::LyraMapTile32(saved_layout, document.data(),
                                              document.size(), map);
      ASSERT_TRUE(decoded.has_value());
      EXPECT_EQ(*decoded, pages[map]) << map;
    }
    for (int id : {200, 201, 202}) {
      const auto& e = fixture.Entry(id);
      EXPECT_TRUE(std::equal(fixture.bytes.begin() + e.pc_address,
                             fixture.bytes.begin() + e.pc_address + e.count,
                             document.vector().begin() + e.pc_address));
    }
    auto noop = zelda3::PlanOverworldTerrainSave(document, *storage, pages);
    ASSERT_TRUE(noop.ok()) << noop.status();
    EXPECT_TRUE(noop->writes.empty());
  }
}

TEST(LyraLayoutDescriptorTest,
     NativeSpriteSavePartitionsMirrorsAndPreservesUnloadedLists) {
  for (uint16_t capacity : {160, 192}) {
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedNativeSpritePrefix();
    const std::vector<uint8_t> untouched = {0xC1, 0x82, 0x52, 2, 3, 0x53, 0xFF};
    std::copy(untouched.begin(), untouched.end(),
              fixture.bytes.begin() + 0x4C882);
    fixture.Word(fixture.Entry(17).pc_address + 10, 0xC882);
    fixture.Word(0x141578 + 10, 0xC882);
    fixture.Seal();
    const auto before = fixture.bytes;
    std::vector<rom::NativeOverworldSpriteEdit> edits = {
        {0, 0, {0x81, 0xC2, 0x54, 0xFF}}, {2, 0x9F, {2, 3, 0x55, 0xFF}}};
    if (capacity == 192) {
      edits.push_back({1, 0xA0, {0x81, 0xC2, 0x54, 0xFF}});
      edits.push_back({2, 0xBF, {3, 4, 0x56, 0xFF}});
    }
    Rom document;
    ASSERT_TRUE(document.LoadFromData(before).ok());
    ASSERT_TRUE(
        document.CommitNativeTerrainImage(before, before, {}, edits).ok());
    const auto layout = document.InspectLyraLayout();
    ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
    for (const auto& edit : edits) {
      const auto bytes = zelda3::ReadOverworldSpriteList(
          document, layout, edit.phase, edit.map_id);
      ASSERT_TRUE(bytes.ok()) << bytes.status();
      EXPECT_EQ(*bytes, edit.value);
    }
    EXPECT_EQ(*zelda3::ReadOverworldSpriteList(document, layout, 1, 5),
              untouched);
    for (int phase = 0; phase < 3; ++phase) {
      constexpr std::array<size_t, 3> mirrors = {0x141438, 0x141578, 0x1416B8};
      EXPECT_TRUE(std::equal(
          document.vector().begin() + fixture.Entry(16 + phase).pc_address,
          document.vector().begin() + fixture.Entry(16 + phase).pc_address +
              320,
          document.vector().begin() + mirrors[phase]));
    }
    const auto saved = document.vector();
    document.set_dirty(false);
    ASSERT_TRUE(
        document.CommitNativeTerrainImage(saved, saved, {}, edits).ok());
    EXPECT_EQ(document.vector(), saved);
    EXPECT_FALSE(document.dirty());
    EXPECT_EQ(fixture.bytes, before);
  }
}

TEST(LyraLayoutDescriptorTest,
     NativeSpriteSaveRefusesOverflowAliasesAndReadOnlyWithoutMutation) {
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  // The byte after table 100 is in use, so the tail lists cannot grow.
  fixture.bytes[fixture.Entry(100).pc_address + fixture.Entry(100).count] =
      0x12;
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  const auto before = document.vector();
  std::vector<rom::NativeOverworldSpriteEdit> edits = {
      {0, 0xA0, {1, 2, 3, 4, 5, 6, 0xFF}},
      {1, 0xA1, {1, 2, 4, 4, 5, 7, 0xFF}},
      {2, 0xBF, {1, 2, 5, 4, 5, 8, 0xFF}}};
  EXPECT_EQ(document.CommitNativeTerrainImage(before, before, {}, edits).code(),
            absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(document.vector(), before);
  edits.resize(1);
  {
    ScopedRomReadOnly read_only(document);
    EXPECT_FALSE(
        document.CommitNativeTerrainImage(before, before, {}, edits).ok());
  }
  {
    rom::WriteFence fence;
    ASSERT_TRUE(fence.Allow(0x147000, 0x147400, "directory only").ok());
    rom::ScopedWriteFence scoped(&document, &fence);
    EXPECT_FALSE(
        document.CommitNativeTerrainImage(before, before, {}, edits).ok());
  }
  EXPECT_EQ(document.vector(), before);
  EXPECT_FALSE(document.dirty());
  // A resealed actor allocation must not borrow the original bank09 pool.
  fixture.rows.tail_actor_bank = fixture.bytes[0x147014] = 9;
  auto& actor = fixture.Entry(100);
  actor.pc_address = 0x4C881;
  actor.snes_address = NativeDirectoryFixture::Snes(actor.pc_address);
  for (int phase = 0; phase < 3; ++phase)
    for (int map = 160; map < 192; ++map)
      fixture.Word(fixture.Entry(16 + phase).pc_address + map * 2, 0xC881);
  fixture.Seal();
  ASSERT_EQ(rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
                .presence,
            rom::LyraLayoutPresence::kValid);
  const auto refused = rom::PlanNativeOverworldSpriteSave(fixture.bytes, edits);
  EXPECT_EQ(refused.status().code(), absl::StatusCode::kPermissionDenied);
}

TEST(LyraLayoutDescriptorTest, NativeTailSpriteSaveGrowsTable100IntoFreeBytes) {
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  const size_t actors = fixture.Entry(100).pc_address;
  ASSERT_EQ(fixture.Entry(100).count, 16);
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  const auto before = document.vector();
  const std::vector<rom::NativeOverworldSpriteEdit> edits = {
      {0, 0xA0, {1, 2, 3, 4, 5, 6, 0xFF}},
      {1, 0xA1, {1, 2, 4, 4, 5, 7, 0xFF}},
      {2, 0xBF, {1, 2, 5, 4, 5, 8, 0xFF}}};
  // One shared empty list plus three 7-byte lists = 22 bytes > 16.
  ASSERT_TRUE(
      document.CommitNativeTerrainImage(before, before, {}, edits).ok());
  const auto& after = document.vector();
  const auto layout = rom::InspectLyraLayout(after.data(), after.size());
  ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid) << layout.error;
  const auto grown = std::find_if(layout.entries.begin(), layout.entries.end(),
                                  [](const auto& e) { return e.id == 100; });
  ASSERT_NE(grown, layout.entries.end());
  EXPECT_EQ(grown->count, 22);
  EXPECT_EQ(grown->pc_address, actors);
  const int bank_base = (layout.tail_actor_bank & 0x7F) * 0x8000 - 0x8000;
  for (const auto& edit : edits) {
    const auto& table = fixture.Entry(16 + edit.phase);
    const size_t pointer = after[table.pc_address + edit.map_id * 2] |
                           (after[table.pc_address + edit.map_id * 2 + 1] << 8);
    const size_t at = bank_base + pointer;
    ASSERT_GE(at, actors);
    ASSERT_LE(at + edit.value.size(), actors + grown->count);
    EXPECT_TRUE(
        std::equal(edit.value.begin(), edit.value.end(), after.begin() + at));
  }
  // Nothing past the grown table changes.
  EXPECT_TRUE(std::equal(after.begin() + actors + 22, after.end(),
                         before.begin() + actors + 22));
  // A cold reopen keeps the grown table, and a second Save is a no-op.
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(after).ok());
  const auto saved = reopened.vector();
  ASSERT_TRUE(reopened.CommitNativeTerrainImage(saved, saved, {}, edits).ok());
  EXPECT_EQ(reopened.vector(), saved);
}

TEST(LyraLayoutDescriptorTest, NativeTailSpriteGrowthStopsAtFirstUsedByte) {
  // 22 bytes are needed. A used byte at +22 leaves exactly enough room; a
  // used byte at +21 is one short. FF bytes count as free like 00 bytes.
  const std::vector<rom::NativeOverworldSpriteEdit> edits = {
      {0, 0xA0, {1, 2, 3, 4, 5, 6, 0xFF}},
      {1, 0xA1, {1, 2, 4, 4, 5, 7, 0xFF}},
      {2, 0xBF, {1, 2, 5, 4, 5, 8, 0xFF}}};
  struct Case {
    size_t used_at;
    uint8_t fill;
    bool fits;
  };
  for (const auto& c : {Case{22, 0x00, true}, Case{21, 0x00, false},
                        Case{22, 0xFF, true}, Case{21, 0xFF, false}}) {
    SCOPED_TRACE(
        absl::StrFormat("used byte at +%d, fill %02X", c.used_at, c.fill));
    NativeDirectoryFixture fixture;
    fixture.SeedNativeSpritePrefix();
    const size_t actors = fixture.Entry(100).pc_address;
    std::fill(fixture.bytes.begin() + actors + 16,
              fixture.bytes.begin() + actors + 64, c.fill);
    fixture.bytes[actors + c.used_at] = 0x12;
    fixture.Seal();
    Rom document;
    ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
    const auto before = document.vector();
    const auto saved =
        document.CommitNativeTerrainImage(before, before, {}, edits);
    EXPECT_EQ(saved.ok(), c.fits) << saved;
    if (!c.fits) {
      EXPECT_EQ(document.vector(), before);
      continue;
    }
    const auto layout = document.InspectLyraLayout();
    const auto grown =
        std::find_if(layout.entries.begin(), layout.entries.end(),
                     [](const auto& e) { return e.id == 100; });
    ASSERT_NE(grown, layout.entries.end());
    EXPECT_EQ(grown->count, 22);
    EXPECT_EQ(document.vector()[actors + c.used_at], 0x12);
  }
}

TEST(LyraLayoutDescriptorTest, NativeTailSpriteGrowthPublishesLayoutOnCommit) {
  const auto flags = core::FeatureFlags::get();
  auto restore = absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  auto& save = core::FeatureFlags::get().overworld;
  save.kSaveOverworldMaps = false;
  save.kSaveOverworldSprites = true;
  save.kSaveOverworldProperties = false;
  save.kSaveOverworldEntrances = false;
  save.kSaveOverworldExits = false;
  save.kSaveOverworldItems = false;
  NativeDirectoryFixture fixture;
  fixture.SeedNativeSpritePrefix();
  // A full model load also reads items and map properties.
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map)
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  fixture.Seal();
  ASSERT_EQ(fixture.Entry(100).count, 16);
  for (const bool commit : {false, true}) {
    SCOPED_TRACE(commit ? "commit" : "rollback");
    Rom image;
    ASSERT_TRUE(image.LoadFromData(fixture.bytes).ok());
    auto world = std::make_unique<zelda3::Overworld>(&image);
    const auto loaded = world->Load(&image);
    ASSERT_TRUE(loaded.ok()) << loaded;
    const int owner = world->overworld_map(0xA0)->parent();
    // Five sprites on one tail map: 5 * 3 + 1 bytes plus the shared empty
    // list is 17 bytes, one past the stored 16.
    for (int i = 0; i < 5; ++i) {
      const ImVec2 position((owner % 8) * 512 + 16 + i * 32,
                            ((owner % 64) / 8) * 512 + 16);
      const auto added = editor::InsertSprite(world.get(), position, owner, 0,
                                              static_cast<uint8_t>(0x10 + i));
      ASSERT_TRUE(added.ok()) << added.status();
    }
    const auto saved = world->SaveNativeTerrain();
    ASSERT_TRUE(saved.ok()) << saved;
    const auto stored = image.InspectLyraLayout();
    const auto stored_100 =
        std::find_if(stored.entries.begin(), stored.entries.end(),
                     [](const auto& e) { return e.id == 100; });
    ASSERT_NE(stored_100, stored.entries.end());
    ASSERT_GT(stored_100->count, 16);
    auto model_count = [&] {
      const auto& model = world->descriptor_layout();
      return std::find_if(model.entries.begin(), model.entries.end(),
                          [](const auto& e) { return e.id == 100; })
          ->count;
    };
    // Until the save transaction commits, the model keeps the loaded bound.
    EXPECT_EQ(model_count(), 16);
    if (!commit) {
      world->RollbackSavedMapTiles();
      EXPECT_EQ(model_count(), 16);
      continue;
    }
    world->CommitSavedMapTiles();
    EXPECT_EQ(model_count(), stored_100->count);
    // The tail list now reaches past byte 16; reading it through the model's
    // descriptor must use the grown bound.
    const auto list = zelda3::ReadOverworldSpriteList(
        image, world->descriptor_layout(), 0, owner);
    ASSERT_TRUE(list.ok()) << list.status();
    EXPECT_EQ(list->size(), 16u);
  }
}

class NativeSpecialOverworldEditorTest : public test::HeadlessEditorTest {};

TEST_F(NativeSpecialOverworldEditorTest,
       PageTile16InitializerCommandDryRunWriteAndExport) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native initialization/export";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  fixture.AddAuthoringMetadata();
  const auto root = test::UniqueTempPath("native_init");
  std::filesystem::create_directories(root);
  const auto cleanup =
      absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto target = root / "source.sfc";
  WriteBytes(target, fixture.bytes);
  Rom document;
  ASSERT_TRUE(document.LoadFromFile(target.string()).ok());
  const auto before = document.vector();
  const auto hash = [](std::span<const uint8_t> bytes) {
    return core::ComputeSourceArtifactSha256(
        {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
  };
  std::vector<std::string> args = {
      "--storage-pc=0x2C0000", "--row-capacity=512", "--format=json",
      "--expected-rom-sha256=" + hash(before),
      "--expected-storage-sha256=" +
          hash(std::span<const uint8_t>(before).subspan(0x2C0000, 512 * 12))};
  cli::handlers::OverworldInitPageTile16CommandHandler initialize;
  std::string output;
  EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
  args.push_back("--experimental-page-tile16");
  ASSERT_TRUE(initialize.Run(args, &document, &output).ok());
  const auto planned = nlohmann::json::parse(output);
  EXPECT_EQ(planned["mode"], "dry-run");
  EXPECT_FALSE(planned["runtime_supported"].get<bool>());
  EXPECT_EQ(planned["row_capacity"], 512);
  EXPECT_EQ(document.vector(), before);
  EXPECT_FALSE(document.experimental_page_tile16());
  EXPECT_FALSE(document.dirty());
  EXPECT_EQ(ReadBytes(target), before);
  auto bad = args;
  bad[4] = "--expected-storage-sha256=" + std::string(64, '0');
  EXPECT_FALSE(initialize.Run(bad, &document, &output).ok());
  auto changed_disk = before;
  changed_disk[0] ^= 1;
  WriteBytes(target, changed_disk);
  EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
  EXPECT_EQ(ReadBytes(target), changed_disk);
  WriteBytes(target, before);
  args.push_back("--write");
  {
    ScopedRomReadOnly read_only(document);
    EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
  }
  {
    rom::WriteFence outer_ownership;
    ASSERT_TRUE(
        outer_ownership.Allow(0x147000, 0x147400, "directory only").ok());
    rom::ScopedWriteFence scoped(&document, &outer_ownership);
    EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
    EXPECT_TRUE(outer_ownership.written_ranges().empty());
  }
  {
    test::ScopedRomStagingFailure failure;
    EXPECT_FALSE(initialize.Run(args, &document, &output).ok());
  }
  EXPECT_EQ(document.vector(), before);
  EXPECT_EQ(ReadBytes(target), before);
  EXPECT_FALSE(document.experimental_page_tile16());
  EXPECT_FALSE(document.dirty());
  const auto written = initialize.Run(args, &document, &output);
  ASSERT_TRUE(written.ok()) << written;
  EXPECT_NE(ReadBytes(target), before);
  EXPECT_EQ(ReadBytes(target), document.vector());
  EXPECT_EQ(nlohmann::json::parse(output)["planned_rom_sha256"],
            planned["planned_rom_sha256"]);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
  EXPECT_FALSE(reopened.experimental_page_tile16());
  const auto saved = reopened.vector();
  cli::handlers::OverworldExportNativeSourceCommandHandler export_source;
  EXPECT_FALSE(export_source.Run({"--format=json"}, &reopened, &output).ok());
  const auto exported = export_source.Run(
      {"--format=json", "--experimental-page-tile16"}, &reopened, &output);
  ASSERT_TRUE(exported.ok()) << exported;
  const auto source = nlohmann::json::parse(output)["native_source"];
  EXPECT_EQ(source["directory_revision"], 5);
  EXPECT_EQ(source["materialized_map_count"], 192);
  EXPECT_FALSE(source["runtime_supported"].get<bool>());
  EXPECT_TRUE(source["page_tile16_definitions"]["rows"].empty());
  EXPECT_EQ(source["page_tile16_definitions"]["count"], 512);
  EXPECT_EQ(reopened.vector(), saved);
  EXPECT_FALSE(reopened.dirty());
}

TEST_F(NativeSpecialOverworldEditorTest,
       AuthoringSpriteBindingRequiresExactSavedWitness) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for placement model binding";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  const auto reference_loaded = reference.Load(&legacy);
  ASSERT_TRUE(reference_loaded.ok()) << reference_loaded;
  for (int variant = 0; variant < 6; ++variant) {
    SCOPED_TRACE(variant);
    NativeDirectoryFixture fixture;
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    fixture.UpgradeToRevision4();
    auto metadata = fixture.SeedCanonicalPlacementRows();
    // Change the LAST binding so a failure must not assign earlier IDs.
    auto& last = std::get<rom::NativeAuthoringSpritePlacement>(
        metadata.placements[4].value);
    if (variant == 1)
      last.packed[2] ^= 1;
    if (variant == 2)
      last.ordinal = 127;
    if (variant == 3)
      last.owner_map = 0xB1;
    if (variant == 4) {
      metadata.placements[4].state = rom::NativePlacementState::kDeleted;
      last.packed[2] ^= 1;  // A tombstone deliberately binds no live row.
    }
    if (variant == 5)
      last.phase = 0;
    const auto encoded = rom::EncodeNativeOverworldAuthoringMetadata(
        metadata, fixture.Entry(1).count);
    ASSERT_TRUE(encoded.ok()) << encoded.status();
    std::copy(encoded->begin(), encoded->end(),
              fixture.bytes.begin() + fixture.Entry(412).pc_address);
    fixture.Seal();
    Rom document;
    ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
    ASSERT_EQ(document.InspectLyraLayout().presence,
              rom::LyraLayoutPresence::kValid);
    zelda3::Overworld world(&document);
    const auto loaded = world.Load(&document);
    if (variant != 0 && variant != 4) {
      // A stale witness (for example a build patch that rewrote sprite IDs)
      // keeps the ROM readable, binds no identity and refuses sprite saves.
      ASSERT_TRUE(loaded.ok()) << loaded;
      const auto& stale = world.native_sprite_witness_status();
      EXPECT_EQ(stale.code(), absl::StatusCode::kFailedPrecondition);
      EXPECT_NE(stale.message().find("Native sprite placement"),
                absl::string_view::npos)
          << stale;
      EXPECT_NE(stale.message().find("id 20484"), absl::string_view::npos)
          << stale;
      for (const auto& sprite : world.sprites(1))
        EXPECT_FALSE(sprite.placement_id().has_value());
      const auto proposal = world.ProposeNativeAuthoringMetadataForSave();
      EXPECT_EQ(proposal.status(), stale);
    } else {
      ASSERT_TRUE(loaded.ok()) << loaded;
      EXPECT_TRUE(world.native_sprite_witness_status().ok());
      std::vector<uint32_t> identities;
      for (const auto& sprite : world.sprites(1)) {
        if (sprite.placement_id())
          identities.push_back(*sprite.placement_id());
        if (sprite.map_id() < 160)
          EXPECT_FALSE(sprite.placement_id().has_value());
      }
      auto expected = std::vector<uint32_t>{0x5001, 0x5002, 0x5005, 0x5003};
      if (variant == 0)
        expected.push_back(0x5004);
      EXPECT_EQ(identities, expected);
      const auto sprites = world.sprites(1);
      const auto found = std::find_if(
          sprites.begin(), sprites.end(),
          [](const auto& sprite) { return sprite.placement_id() == 0x5001; });
      ASSERT_NE(found, sprites.end());
      auto copied = *found;
      copied.set_id(0x53);
      copied.set_deleted(true);
      EXPECT_EQ(copied.placement_id(), 0x5001);
      copied.InitSprite({}, 0xB0, 0x52, 1, 1, 16, 16);
      EXPECT_FALSE(copied.placement_id().has_value());
    }
    EXPECT_EQ(document.vector(), fixture.bytes);
    EXPECT_FALSE(document.dirty());
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       AuthoringMetadataOrdinarySaveKeepsUnchangedSpriteLists) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for authoring metadata Save/reopen";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
  core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  for (int capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    fixture.UpgradeToRevision4();
    if (capacity == 192)
      fixture.SeedCanonicalPlacementRows();
    else
      fixture.AddAuthoringMetadata();
    const auto root = test::UniqueTempPath("om");
    std::filesystem::create_directories(root);
    auto cleanup =
        absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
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
    ASSERT_TRUE(world.LoadSprites().ok());
    const auto lists = world.PrepareNativeSpriteSave();
    ASSERT_TRUE(lists.ok()) << lists.status();
    ASSERT_FALSE(lists->empty());
    const auto plan = rom::PlanNativeOverworldSpriteSave(fixture.bytes, *lists);
    ASSERT_TRUE(plan.ok()) << plan.status();
    EXPECT_TRUE(plan->empty());
    ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
    EXPECT_EQ(ReadBytes(source), fixture.bytes);
    const auto old_message = world.overworld_map(0x80)->message_id();
    ASSERT_TRUE(editor::NativePropertySaveTestPeer::Apply(
                    *editor, {0x80, editor::OverworldPropertyField::kMessageId,
                              0, old_message ^ 1})
                    .ok());
    {
      test::ScopedRomStagingFailure fault;
      EXPECT_FALSE(manager->SaveCurrentSession(false).ok());
    }
    EXPECT_EQ(ReadBytes(source), fixture.bytes);
    ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(source.string()).ok());
    const auto inspected = reopened.InspectLyraLayout();
    ASSERT_EQ(inspected.presence, rom::LyraLayoutPresence::kValid)
        << inspected.error;
    EXPECT_TRUE(inspected.has_authoring_metadata);
    const auto metadata = fixture.Entry(412);
    EXPECT_TRUE(std::equal(fixture.bytes.begin() + metadata.pc_address,
                           fixture.bytes.begin() + metadata.pc_address +
                               metadata.count * metadata.stride,
                           reopened.vector().begin() + metadata.pc_address));
    zelda3::Overworld fresh(&reopened);
    ASSERT_TRUE(fresh.Load(&reopened).ok());
    EXPECT_EQ(fresh.overworld_map(0x80)->message_id(), old_message ^ 1);
    if (capacity == 192) {
      std::vector<uint32_t> identities;
      for (const auto& sprite : fresh.sprites(1))
        if (sprite.placement_id())
          identities.push_back(*sprite.placement_id());
      EXPECT_EQ(identities, (std::vector<uint32_t>{0x5001, 0x5002, 0x5005,
                                                   0x5003, 0x5004}));
    }
  }
}

TEST_F(NativeSpecialOverworldEditorTest, SavedNativeSourceExport) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for saved native source export";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  const auto old_addresses = core::RomSettings::Get().address_overrides();
  auto restore = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(old_addresses); });
  core::RomSettings::Get().ClearOverrides();
  for (int capacity : {160, 192}) {
    for (int revision : {3, 4, 5}) {
      SCOPED_TRACE(
          absl::StrFormat("capacity%d revision%d", capacity, revision));
      NativeDirectoryFixture fixture(capacity);
      fixture.SeedLoadedLegacyForModelTest(legacy, reference);
      for (int map = 128; map < capacity; ++map) {
        fixture.bytes[fixture.Entry(7).pc_address + map] = map;
        fixture.bytes[fixture.Entry(30).pc_address + map] = 0;
      }
      const int selected = capacity == 192 ? 0xB1 : 0x91;
      const int parent = selected - 1;
      for (int member : {parent, selected}) {
        fixture.bytes[fixture.Entry(7).pc_address + member] = parent;
        fixture.bytes[fixture.Entry(30).pc_address + member] = 2;
        fixture.bytes[fixture.Entry(2).pc_address + member] = 2;
        fixture.bytes[fixture.Entry(31).pc_address + member] = 2;
      }
      for (const auto [id, graphics] :
           {std::pair{24, 1}, std::pair{36, 2}, std::pair{39, 3}})
        fixture.bytes[fixture.Entry(id).pc_address + parent] = graphics;
      // Legacy unused special maps can contain code bytes in their sprite
      // palette slots. This synthetic active area supplies a valid selector.
      for (const int id : {25, 37, 38})
        fixture.bytes[fixture.Entry(id).pc_address + parent] = 1;
      if (revision >= 4) {
        fixture.UpgradeToRevision4();
        fixture.bytes[fixture.Entry(410).pc_address + selected] = 3;
        fixture.Word(
            fixture.Entry(411).pc_address + (selected - 128) * 256 + 254,
            0x3210);
      }
      if (revision == 5) {
        fixture.AddPageTile16();
        const std::vector<rom::NativePageTile16Definition> rows = {
            {static_cast<uint16_t>(parent), 0x234, {1, 2, 3, 4}},
            {static_cast<uint16_t>(selected), 0x234, {5, 6, 7, 8}}};
        auto encoded = rom::EncodeNativePageTile16(rows, capacity, 16);
        ASSERT_TRUE(encoded.ok());
        std::copy(encoded->begin(), encoded->end(),
                  fixture.bytes.begin() + fixture.Entry(413).pc_address);
      }
      fixture.Seal();
      Rom document;
      ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
      if (revision == 5)
        document.EnableExperimentalPageTile16();
      const auto before = document.vector();
      cli::handlers::OverworldExportNativeSourceCommandHandler command;
      cli::resources::ArgumentParser args({});
      auto run = [&]() -> absl::StatusOr<nlohmann::json> {
        cli::resources::OutputFormatter out(
            cli::resources::OutputFormatter::Format::kJson);
        out.BeginObject();
        const auto result = command.Execute(&document, args, out);
        if (!result.ok())
          return result;
        out.EndObject();
        return nlohmann::json::parse(out.GetOutput());
      };
      const auto exported = run();
      ASSERT_TRUE(exported.ok()) << exported.status();
      const auto& source = exported->at("native_source");
      EXPECT_EQ(source["schema"],
                revision == 5
                    ? "yaze.special-overworld-native-source.experimental-v2"
                    : "yaze.special-overworld-native-source.v1");
      EXPECT_EQ(source["directory_revision"], revision);
      EXPECT_EQ(source["materialized_map_count"], capacity);
      EXPECT_EQ(source["pages"].size(), capacity - 128);
      EXPECT_EQ(
          source["source_rom_sha256"],
          core::ComputeSourceArtifactSha256(
              {reinterpret_cast<const char*>(before.data()), before.size()}));
      EXPECT_EQ(exported->at("native_source_sha256"),
                core::ComputeSourceArtifactSha256(source.dump()));
      const auto& page = source["pages"][selected - 128];
      EXPECT_EQ(page["parent_map_id"], parent);
      EXPECT_EQ(page["tiles"].size(), 1024);
      EXPECT_EQ(page["resolved_states"].size(), revision >= 4 ? 3 : 0);
      zelda3::GameData data;
      zelda3::LoadOptions options;
      options.expand_rom = false;
      ASSERT_TRUE(zelda3::LoadGameData(document, data, options).ok());
      zelda3::Overworld expected(&document, &data);
      ASSERT_TRUE(expected.Load(&document).ok());
      const auto preserved_model = CaptureNativeModel(expected);
      const auto& dictionary = fixture.Entry(400);
      EXPECT_EQ(source["tile16_dictionary"]["sha256"],
                core::ComputeSourceArtifactSha256(
                    {reinterpret_cast<const char*>(before.data() +
                                                   dictionary.pc_address),
                     size_t{dictionary.count} * dictionary.stride}));
      // Check every exported grid, including pages outside the edited area.
      for (const auto& exported_page : source["pages"]) {
        const auto map = exported_page["map_id"].get<size_t>();
        ASSERT_LT(map, preserved_model.maps.size());
        EXPECT_EQ(exported_page["tiles"].get<std::vector<uint16_t>>(),
                  std::vector<uint16_t>(preserved_model.maps[map].begin(),
                                        preserved_model.maps[map].end()))
            << "map " << map;
      }
      EXPECT_EQ(
          page["tiles"][19 * 32 + 7],
          expected.GetMapTiles(
              2)[(selected % 8) * 32 + 7][((selected % 64) / 8) * 32 + 19]);
      const auto area = std::find_if(source["gameplay_areas"].begin(),
                                     source["gameplay_areas"].end(),
                                     [parent](const auto& item) {
                                       return item["parent_map_id"] == parent;
                                     });
      ASSERT_NE(area, source["gameplay_areas"].end());
      EXPECT_EQ((*area)["size"], "wide");
      EXPECT_EQ((*area)["maps"], nlohmann::json::array({parent, selected}));
      for (int phase = 0; revision >= 4 && phase < 3; ++phase) {
        const auto& state = page["resolved_states"][phase];
        EXPECT_EQ(state["sprite_graphics"], phase + 1);
        std::vector<uint8_t> pixels(0x10000, 0);
        for (int slot = 0; slot < 16; ++slot) {
          const auto& description = state["slots"][slot];
          if (description["empty"].get<bool>())
            continue;
          const size_t sheet = description["sheet_id"].get<size_t>();
          for (int pixel = 0; pixel < 0x1000; ++pixel)
            pixels[slot * 0x1000 + pixel] = static_cast<uint8_t>(
                data.graphics_buffer[sheet * 0x1000 + pixel] +
                ((slot == 0 || slot == 3 || slot == 4 || slot == 5) ? 0x88
                                                                    : 0));
        }
        const size_t animated = state["animation"]["sheet_id"].get<size_t>();
        if (animated != 0)
          std::copy_n(data.graphics_buffer.begin() + animated * 0x1000, 0x800,
                      pixels.begin() + 7 * 0x1000);
        EXPECT_EQ(
            state["graphics_sha256"],
            core::ComputeSourceArtifactSha256(
                {reinterpret_cast<const char*>(pixels.data()), pixels.size()}));
      }
      if (revision >= 4)
        EXPECT_NE(page["resolved_states"][0]["graphics_sha256"],
                  page["resolved_states"][1]["graphics_sha256"]);
      if (revision >= 4) {
        EXPECT_EQ(page["source_profile"]["appearance_flags"], 3);
        EXPECT_EQ(page["source_profile"]["background_palette_words"][127],
                  0x3210);
        // The selected page is a child of a wide area: its own BG row stays in
        // the source profile, but it renders with the area parent's colors.
        for (const auto& state : page["resolved_states"])
          EXPECT_NE(state["palette"]["words"][127], 0x3210);
      } else {
        EXPECT_TRUE(
            page["source_profile"]["background_palette_words"].is_null());
      }
      const auto repeated = run();
      ASSERT_TRUE(repeated.ok()) << repeated.status();
      EXPECT_EQ(*repeated, *exported);
      if (revision == 5) {
        ASSERT_FALSE(source["runtime_supported"].get<bool>());
        EXPECT_EQ(source["page_tile16_definitions"]["rows"].size(), 2);
        const std::array<uint16_t, 1> selected_maps = {
            static_cast<uint16_t>(selected)};
        ASSERT_TRUE(expected.ImportPageTile16(selected_maps, {}).ok());
        ASSERT_EQ(expected.page_tile16().size(), 1);
        ASSERT_TRUE(zelda3::ImportNativePageTile16Source(
                        expected, source.dump(), selected_maps)
                        .ok());
        EXPECT_EQ(expected.page_tile16().size(), 2);
        EXPECT_EQ(expected.page_tile16()[0].words[0], 1);
        EXPECT_EQ(expected.page_tile16()[1].words[0], 5);
        auto malformed = source;
        malformed["page_tile16_definitions"]["rows"][0]["tile_id"] = 4096;
        EXPECT_FALSE(zelda3::ImportNativePageTile16Source(
                         expected, malformed.dump(), selected_maps)
                         .ok());
        EXPECT_EQ(expected.page_tile16().size(), 2);
        EXPECT_EQ(expected.tiles16(), reference.tiles16());
        ExpectNativeModelPreserved(preserved_model, expected);
        document.ClearDirty();
      }
      EXPECT_EQ(document.vector(), before);
      EXPECT_FALSE(document.dirty());
      if (revision == 5) {
        const std::array<rom::NativeOverworldPropertyEdit, 1> clear_appearance =
            {rom::NativeOverworldPropertyEdit{
                410, static_cast<uint16_t>(selected), {0}}};
        ASSERT_TRUE(document
                        .CommitNativeTerrainImage(document.vector(),
                                                  document.vector(),
                                                  clear_appearance)
                        .ok());
        document.ClearDirty();
        const auto page_only = run();
        ASSERT_TRUE(page_only.ok()) << page_only.status();
        EXPECT_EQ(
            page_only
                ->at(
                    "native_source")["pages"][selected - 128]["resolved_states"]
                .size(),
            3);
      }
      document.set_dirty(true);
      const auto refused = run();
      EXPECT_TRUE(absl::IsFailedPrecondition(refused.status()));
      ExpectNativeModelPreserved(preserved_model, expected);
      EXPECT_TRUE(document.dirty());
    }
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       NativeSourceExportReadsHighSheetsOnlyFromTheBoundSource) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for saved native source export";
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  const auto old_addresses = core::RomSettings::Get().address_overrides();
  auto restore = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(old_addresses); });
  core::RomSettings::Get().ClearOverrides();
  NativeDirectoryFixture fixture(192);
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  for (int map = 128; map < 192; ++map) {
    fixture.bytes[fixture.Entry(7).pc_address + map] = map;
    fixture.bytes[fixture.Entry(30).pc_address + map] = 0;
  }
  constexpr int kMap = 0xB1;
  fixture.bytes[fixture.Entry(2).pc_address + kMap] = 2;
  fixture.bytes[fixture.Entry(31).pc_address + kMap] = 2;
  for (const auto [id, graphics] :
       {std::pair{24, 1}, std::pair{36, 2}, std::pair{39, 3}})
    fixture.bytes[fixture.Entry(id).pc_address + kMap] = graphics;
  for (const int id : {25, 37, 38})
    fixture.bytes[fixture.Entry(id).pc_address + kMap] = 1;
  fixture.UpgradeToRevision4();
  fixture.bytes[fixture.Entry(410).pc_address + kMap] = 3;
  fixture.bytes[fixture.Entry(6).pc_address + kMap * 8] = 0xEB;
  fixture.Seal();
  Rom document;
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  const auto before = document.vector();

  const auto root = test::UniqueTempPath("native-source-sheets");
  const absl::Cleanup remove = [&] {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  };
  std::filesystem::create_directories(root / "Data/graphics");
  std::filesystem::create_directories(root / "Util");
  const auto write = [](const std::filesystem::path& file,
                        const std::string& text) {
    std::ofstream output(file, std::ios::binary);
    output << text;
  };
  std::vector<uint8_t> sky(4096, 0);
  for (size_t i = 0; i < sky.size(); ++i)
    sky[i] = static_cast<uint8_t>(i % 7 + 1);
  write(root / "Data/graphics/eb.txt", core::GfxSheetSource::EncodeText(sky));
  const nlohmann::json spec = {
      {"schema_version", 2},
      {"start", "0x40D000"},
      {"capacity", "0x3000"},
      {"encoding", "lz2"},
      {"sheets",
       {{{"global_sheet", "0xEB"},
         {"source", "eb.txt"},
         {"decoded_sha256", core::GfxSheetSource::DecodedSha256(sky)},
         {"flag", "ENABLE_SKY_OVERWORLD_GRAPHICS"},
         {"why", "Flag-only high global"}}}}};
  write(root / "Data/graphics/source_sprite_sheets.json", spec.dump(2) + "\n");
  project::YazeProject project;
  project.name = "Bound native graphics source";
  project.filepath = (root / "source.yaze").string();
  project.code_folder = root.string();
  project.graphics_sheets.source_spec =
      "Data/graphics/source_sprite_sheets.json";
  project.graphics_sheets.source_spec_sha1 =
      core::GfxSheetSource::SpecSha1(spec.dump(2) + "\n");
  ASSERT_TRUE(project.Save().ok());

  cli::handlers::OverworldExportNativeSourceCommandHandler command;
  cli::resources::ArgumentParser args({});
  auto run = [&]() -> absl::StatusOr<nlohmann::json> {
    cli::resources::OutputFormatter out(
        cli::resources::OutputFormatter::Format::kJson);
    out.BeginObject();
    const auto result = command.Execute(&document, args, out);
    if (!result.ok())
      return result;
    out.EndObject();
    return nlohmann::json::parse(out.GetOutput());
  };

  // Without the project, $EB is past the ROM's legacy table: refused.
  const auto unbound = run();
  ASSERT_TRUE(absl::IsOutOfRange(unbound.status())) << unbound.status();
  EXPECT_NE(unbound.status().message().find("sheet $EB"), std::string::npos);

  // The selecting define is off: the bound source does not declare $EB.
  write(root / "Util/macros.asm", "!ENABLE_SKY_OVERWORLD_GRAPHICS = 0\n");
  command.SetProjectContext(&project);
  EXPECT_TRUE(absl::IsOutOfRange(run().status()));

  write(root / "Util/macros.asm", "!ENABLE_SKY_OVERWORLD_GRAPHICS = 1\n");
  const auto exported = run();
  ASSERT_TRUE(exported.ok()) << exported.status();
  const auto& source = exported->at("native_source");
  const auto sky_hash = core::ComputeSourceArtifactSha256(
      {reinterpret_cast<const char*>(sky.data()), sky.size()});
  const auto& state = source["pages"][kMap - 128]["resolved_states"][0];
  EXPECT_EQ(state["slots"][0]["sheet_id"], 0xEB);
  EXPECT_EQ(state["slots"][0]["decoded_sheet_sha256"], sky_hash);
  const auto& binding = source.at("graphics_source");
  EXPECT_EQ(binding["spec"], "Data/graphics/source_sprite_sheets.json");
  EXPECT_EQ(binding["spec_sha1"], project.graphics_sheets.source_spec_sha1);
  EXPECT_EQ(binding["sheets"],
            nlohmann::json::array({{{"sheet_id", 0xEB},
                                    {"source", "eb.txt"},
                                    {"flag", "ENABLE_SKY_OVERWORLD_GRAPHICS"},
                                    {"decoded_sheet_sha256", sky_hash}}}));
  EXPECT_EQ(exported->at("native_source_sha256"),
            core::ComputeSourceArtifactSha256(source.dump()));

  // A stale source binding is refused before any graphics load.
  project.graphics_sheets.source_spec_sha1 = std::string(40, '0');
  EXPECT_TRUE(absl::IsFailedPrecondition(run().status()));
  EXPECT_EQ(document.vector(), before);
  EXPECT_FALSE(document.dirty());
}

TEST_F(NativeSpecialOverworldEditorTest,
       SpriteSaveEditorUndoFailureRetryAndFreshReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native sprite Save/reopen";
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    const auto flags = core::FeatureFlags::get();
    auto restore_flags =
        absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
    core::FeatureFlags::get().overworld.kSaveOverworldMaps = false;
    core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
    Rom legacy;
    ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
    zelda3::Overworld reference(&legacy);
    ASSERT_TRUE(reference.Load(&legacy).ok());
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    const auto root = test::UniqueTempPath("ows");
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
    editor->SetPreviewStoryState(1);
    const int owner =
        capacity == 192 ? world.overworld_map(capacity - 1)->parent() : 2;
    const ImVec2 position((owner % 8) * 512 + 16,
                          ((owner % 64) / 8) * 512 + 16);
    const auto original_count = world.sprites(1).size();
    {
      ScopedRomReadOnly read_only(*document);
      EXPECT_FALSE(editor::InsertSprite(&world, position, owner, 1, 0x52).ok());
      EXPECT_EQ(world.sprites(1).size(), original_count);
    }
    if (capacity == 160) {
      const auto original = zelda3::ReadOverworldSpriteList(
          *document, document->InspectLyraLayout(), 1, owner);
      ASSERT_TRUE(original.ok()) << original.status();
      auto more = *original;
      more.insert(more.end() - 1, {1, 1, 0x52});
      const std::vector<rom::NativeOverworldSpriteEdit> overflow_edits = {
          {1, static_cast<uint16_t>(owner), more}};
      const auto overflow = rom::PlanNativeOverworldSpriteSave(
          document->vector(), overflow_edits);
      EXPECT_EQ(overflow.status().code(), absl::StatusCode::kResourceExhausted)
          << overflow.status();
      EXPECT_EQ(document->vector(), fixture.bytes);
    }
    auto existing = std::find_if(
        world.mutable_sprites(1)->begin(), world.mutable_sprites(1)->end(),
        [owner](const auto& sprite) { return sprite.map_id() == owner; });
    if (capacity == 160)
      ASSERT_NE(existing, world.mutable_sprites(1)->end());
    // The real bank09 fixture is full (2609/2609 bytes); edit its existing
    // unique map2 stream. Added maps use the separately declared tail pool.
    const auto added =
        capacity == 192 ? editor::InsertSprite(&world, position, owner, 1, 0x52)
                        : absl::StatusOr<zelda3::Sprite*>(&*existing);
    ASSERT_TRUE(added.ok()) << added.status();
    const auto old_id = (*added)->id();
    const size_t row = *added - world.mutable_sprites(1)->data();
    const auto& model_sprites = *world.mutable_sprites(1);
    const size_t owner_row =
        std::count_if(model_sprites.begin(), model_sprites.begin() + row,
                      [owner](const auto& sprite) {
                        return sprite.map_id() == owner && !sprite.deleted();
                      });
    auto draft = **added;
    if (capacity == 192) {
      auto outside = draft;
      outside.set_x((owner % 8) * 512 + 512);
      EXPECT_FALSE(editor->ValidateSpriteEdit(*added, outside).ok());
      const int old_x = (*added)->x();
      (*added)->set_x(outside.x());
      EXPECT_FALSE(world.PrepareNativeSpriteSave().ok());
      (*added)->set_x(old_x);
    }
    draft.set_id(0x53);
    draft.set_x(draft.x() + 16);
    {
      ScopedRomReadOnly read_only(*document);
      EXPECT_FALSE(editor->ApplySpriteEdit(*added, draft).ok());
      EXPECT_EQ((*added)->id(), old_id);
    }
    ASSERT_TRUE(editor->ApplySpriteEdit(*added, draft).ok());
    ASSERT_TRUE(editor->Undo().ok());
    EXPECT_EQ((*added)->id(), old_id);
    ASSERT_TRUE(editor->Redo().ok());
    EXPECT_EQ((*added)->id(), 0x53);
    EXPECT_EQ(document->vector(), fixture.bytes);
    const auto planned = world.PrepareNativeSpriteSave();
    ASSERT_TRUE(planned.ok()) << planned.status();
    const auto expected = std::find_if(
        planned->begin(), planned->end(), [owner](const auto& edit) {
          return edit.phase == 1 && edit.map_id == owner;
        });
    ASSERT_NE(expected, planned->end());
    {
      test::ScopedRomStagingFailure fault;
      EXPECT_FALSE(manager->SaveRomAs(target.string()).ok());
    }
    EXPECT_EQ(document->vector(), fixture.bytes);
    EXPECT_FALSE(std::filesystem::exists(target));
    const auto saved_status = manager->SaveRomAs(target.string());
    ASSERT_TRUE(saved_status.ok()) << saved_status;
    const auto saved = ReadBytes(target);
    ASSERT_NE(saved, fixture.bytes);
    ASSERT_TRUE(manager->SaveRom().ok());
    EXPECT_EQ(ReadBytes(target), saved);
    // Disabling a domain leaves its edits pending for a later enabled Save.
    auto later = world.mutable_sprites(1)->at(row);
    later.set_id(0x54);
    ASSERT_TRUE(
        editor->ApplySpriteEdit(&world.mutable_sprites(1)->at(row), later)
            .ok());
    core::FeatureFlags::get().overworld.kSaveOverworldSprites = false;
    ASSERT_TRUE(manager->SaveRom().ok());
    EXPECT_EQ(ReadBytes(target), saved);
    core::FeatureFlags::get().overworld.kSaveOverworldSprites = true;
    ASSERT_TRUE(manager->SaveRom().ok());
    const auto final = ReadBytes(target);
    EXPECT_NE(final, saved);
    manager.reset();
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(target.string()).ok());
    const auto layout = reopened.InspectLyraLayout();
    ASSERT_EQ(layout.presence, rom::LyraLayoutPresence::kValid);
    const auto bytes =
        zelda3::ReadOverworldSpriteList(reopened, layout, 1, owner);
    ASSERT_TRUE(bytes.ok()) << bytes.status();
    auto final_expected = expected->value;
    final_expected[owner_row * 3 + 2] = 0x54;
    EXPECT_EQ(*bytes, final_expected);
    zelda3::Overworld fresh(&reopened);
    ASSERT_TRUE(fresh.Load(&reopened).ok());
    EXPECT_EQ(fresh.materialized_map_count(), capacity);
    EXPECT_EQ(reopened.vector(), final);
  }
}

TEST_F(NativeSpecialOverworldEditorTest, SidecarLifecycle) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native editor lifecycle";
  // Keep sibling atomic-save names below the Windows legacy path limit.
  const auto root = test::UniqueTempPath("ow3");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  project::YazeProject project;
  project.name = "Native editor lifecycle fixture";
  project.filepath = (root / "fixture.yaze").string();
  project.rom_filename = path;
  const auto created = project.SaveNew();
  ASSERT_TRUE(created.ok()) << created;
  Rom document;
  ASSERT_TRUE(document.LoadFromData(ReadBytes(path)).ok());
  zelda3::GameData data;
  ASSERT_TRUE(zelda3::LoadGameData(document, data).ok());
  editor::EditorDependencies deps;
  deps.rom = &document;
  deps.project = &project;
  deps.renderer = renderer_.get();
  deps.window_manager = window_manager_.get();
  auto editor = std::make_unique<editor::OverworldEditor>(&document, deps);
  editor->SetGameData(&data);
  editor->Initialize();
  ASSERT_TRUE(editor->Load().ok());
  NativeDirectoryFixture fixture;
  fixture.SeedLoadedLegacyForModelTest(document, editor->overworld());
  Rom replacement;
  ASSERT_TRUE(replacement.LoadFromData(fixture.bytes).ok());
  ASSERT_TRUE(editor->CreateLyraTerrain().ok());
  ASSERT_TRUE(editor->lyra_canvas_.dirty());
  const auto* draft = editor->lyra_canvas_.document();
  const auto before = document.vector();
  EXPECT_FALSE(editor->CheckRomReplacement(replacement).ok());
  EXPECT_FALSE(editor->Load().ok());
  EXPECT_EQ(editor->lyra_canvas_.document(), draft);
  EXPECT_TRUE(editor->lyra_canvas_.dirty());
  EXPECT_EQ(document.vector(), before);

  const auto saved = editor->lyra_canvas_.Save(&project, editor->overworld());
  ASSERT_TRUE(saved.ok()) << saved;
  const auto project_saved = project.Save();
  ASSERT_TRUE(project_saved.ok()) << project_saved;
  editor->ProjectSaveCommitted();
  ASSERT_FALSE(editor->lyra_canvas_.dirty());
  const auto sidecar = project.lyra_terrain_file;
  const auto sidecar_before = ReadBytes(sidecar);
  ASSERT_FALSE(sidecar_before.empty());
  ASSERT_TRUE(editor->CheckRomReplacement(replacement).ok());
  ASSERT_TRUE(document.LoadFromData(fixture.bytes).ok());
  ASSERT_TRUE(zelda3::LoadGameData(document, data).ok());
  const auto loaded = editor->Load();
  ASSERT_TRUE(loaded.ok()) << loaded;
  EXPECT_FALSE(editor->is_lyra_preview());
  EXPECT_FALSE(editor->lyra_canvas_.loaded());
  EXPECT_FALSE(editor->IsProjectTerrainMap(0xBF));
  EXPECT_EQ(editor->DisplayedMapCount(), 192);
  editor->SelectMapForEditing(0xBF, false);
  EXPECT_TRUE(editor->map_bitmap(0xBF).is_active());
  editor->SetPreviewStoryState(1);
  EXPECT_EQ(editor->overworld().overworld_map(0xBF)->game_state(), 1);
  editor->SetPreviewStoryState(2);
  EXPECT_EQ(editor->overworld().overworld_map(0xBF)->game_state(), 2);
  EXPECT_FALSE(editor->CreateLyraTerrain().ok());
  EXPECT_FALSE(editor->OpenLyraTerrain(sidecar).ok());
  EXPECT_FALSE(editor->lyra_canvas_.loaded());
  EXPECT_EQ(ReadBytes(sidecar), sidecar_before);
  EXPECT_EQ(project.lyra_terrain_file, sidecar);
  EXPECT_EQ(document.vector(), fixture.bytes);
}

// The game reads every page of a large area through its parent ($8A). A child
// page whose own table 410 row asks for a physical-page BG profile still
// renders with the parent's graphics, palette set, main palette and BG128 row,
// while its own rows stay stored as authored.
TEST_F(NativeSpecialOverworldEditorTest,
       ChildPagesRenderWithAreaParentProfile) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native area parent profiles";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = false;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture(192);
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  for (int member : {0xB0, 0xB1, 0xB8, 0xB9}) {
    const bool root = member == 0xB0;
    fixture.bytes[fixture.Entry(7).pc_address + member] = 0xB0;
    fixture.bytes[fixture.Entry(30).pc_address + member] = 1;
    fixture.bytes[fixture.Entry(410).pc_address + member] = root ? 3 : 1;
    fixture.bytes[fixture.Entry(2).pc_address + member] = root ? 2 : 1;
    fixture.bytes[fixture.Entry(27).pc_address + member] = root ? 2 : 1;
    fixture.bytes[fixture.Entry(31).pc_address + member] = root ? 2 : 1;
    fixture.Word(fixture.Entry(411).pc_address + (member - 0x80) * 256 + 10,
                 root ? 0x1234 : 0x4321);
  }
  fixture.Seal();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  zelda3::GameData data;
  zelda3::LoadOptions options;
  options.expand_rom = false;
  ASSERT_TRUE(zelda3::LoadGameData(rom, data, options).ok());
  zelda3::Overworld world(&rom, &data);
  ASSERT_TRUE(world.Load(&rom).ok());
  const auto* area_root = world.overworld_map(0xB0);
  ASSERT_TRUE(area_root->uses_native_screen_appearance());
  ASSERT_EQ(area_root->area_graphics(), 2);
  ASSERT_EQ(area_root->area_palette(), 2);
  ASSERT_EQ(area_root->native_appearance_bg_palette()[5], 0x1234);
  ASSERT_TRUE(world.mutable_overworld_map(0xB0)->LoadPalette().ok());
  EXPECT_EQ(area_root->current_palette()[5].snes(), 0x1234);
  const auto snapshot = world.CaptureNativeAreaSnapshot();
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  for (int child : {0xB1, 0xB8, 0xB9}) {
    SCOPED_TRACE(child);
    auto* map = world.mutable_overworld_map(child);
    EXPECT_FALSE(map->uses_native_screen_appearance());
    EXPECT_EQ(map->area_graphics(), 2);
    EXPECT_EQ(map->area_palette(), 2);
    EXPECT_EQ(map->render_main_palette(), 2);
    EXPECT_EQ(map->area_render_properties().appearance_flags, 3);
    ASSERT_TRUE(map->LoadPalette().ok());
    EXPECT_EQ(map->current_palette()[5].snes(), 0x1234);
    // Raw child rows stay as authored, so Save writes them back unchanged.
    EXPECT_EQ(map->native_appearance_flags(), 1);
    EXPECT_EQ(map->native_appearance_bg_palette()[5], 0x4321);
    EXPECT_EQ(snapshot->profiles[child].graphics, 1);
    EXPECT_EQ(snapshot->profiles[child].palette, 1);
  }
  // Preview mode draws a child page with its own rows.
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
  zelda3::Overworld preview(&rom, &data);
  ASSERT_TRUE(preview.Load(&rom).ok());
  EXPECT_TRUE(preview.overworld_map(0xB1)->uses_native_screen_appearance());
  EXPECT_EQ(preview.overworld_map(0xB1)->area_graphics(), 1);
  EXPECT_EQ(preview.overworld_map(0xB1)->render_main_palette(), 1);
}

TEST_F(NativeSpecialOverworldEditorTest, ScreenAppearanceSaveUndoAndReopen) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native appearance Save/reopen";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  // Child page $B1 authors its own screen appearance (editor preview mode).
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
  for (int capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    Rom legacy;
    ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
    zelda3::Overworld reference(&legacy);
    ASSERT_TRUE(reference.Load(&legacy).ok());
    NativeDirectoryFixture fixture(capacity);
    fixture.SeedLoadedLegacyForModelTest(legacy, reference);
    fixture.UpgradeToRevision4();
    const int page = capacity == 192 ? 0xB1 : 0x9F;
    if (capacity == 192) {
      for (int member : {0xB0, 0xB1, 0xB8, 0xB9}) {
        fixture.bytes[fixture.Entry(7).pc_address + member] = 0xB0;
        fixture.bytes[fixture.Entry(30).pc_address + member] = 1;
        fixture.bytes[fixture.Entry(410).pc_address + member] = 1;
        fixture.bytes[fixture.Entry(2).pc_address + member] = member & 1;
        fixture.bytes[fixture.Entry(27).pc_address + member] = member & 1;
        fixture.bytes[fixture.Entry(31).pc_address + member] = member & 1;
      }
    }
    fixture.bytes[fixture.Entry(410).pc_address + page] = 1;
    fixture.bytes[fixture.Entry(2).pc_address + page] = 1;
    fixture.bytes[fixture.Entry(27).pc_address + page] = 1;
    fixture.bytes[fixture.Entry(31).pc_address + page] = 1;
    fixture.Word(fixture.Entry(411).pc_address + (page - 0x80) * 256 + 10,
                 0x1234);
    fixture.Seal();
    const auto root = test::UniqueTempPath("ap");
    std::filesystem::create_directories(root);
    auto cleanup =
        absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
    const auto source = root / "in.sfc";
    WriteBytes(source, fixture.bytes);
    auto manager = std::make_unique<editor::EditorManager>();
    test::InitializeWithIsolatedSettings(*manager, renderer_.get());
    manager->SetAssetLoadMode(AssetLoadMode::kLazy);
    manager->user_settings().prefs().backup_before_save = false;
    ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
    // Opening a ROM applies its project flags; re-enable preview mode.
    core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
    ASSERT_TRUE(
        manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
    auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
    auto& world = editor->overworld();
    auto* document = manager->GetCurrentRom();
    auto* screen = world.mutable_overworld_map(page);
    ASSERT_EQ(screen->native_appearance_bg_palette()[5], 0x1234);
    const auto before = world.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(before.ok()) << before.status();
    using Field = editor::OverworldPropertyField;
    auto apply = [&](Field field, int index, int value) {
      return editor::NativePropertySaveTestPeer::Apply(
          *editor, {page, field, index, value});
    };
    {
      ScopedRomReadOnly readonly(*document);
      EXPECT_FALSE(apply(Field::kScreenColor, 5, 0x3210).ok());
    }
    ASSERT_TRUE(apply(Field::kMainPalette, 0, 2).ok());
    EXPECT_EQ(screen->main_palette(), 2);
    ASSERT_TRUE(apply(Field::kAreaPalette, 0, 2).ok());
    ASSERT_TRUE(apply(Field::kAreaGraphics, 0, 2).ok());
    EXPECT_EQ(screen->area_palette(), 2);
    EXPECT_EQ(screen->area_graphics(), 2);
    if (capacity == 192) {
      EXPECT_EQ(world.overworld_map(0xB0)->main_palette(), 0);
      EXPECT_EQ(world.overworld_map(0xB8)->main_palette(), 0);
      EXPECT_EQ(world.overworld_map(0xB9)->main_palette(), 1);
      for (int other : {0xB0, 0xB8, 0xB9}) {
        EXPECT_EQ(world.overworld_map(other)->area_palette(), other & 1);
        EXPECT_EQ(world.overworld_map(other)->area_graphics(), other & 1);
      }
    }
    ASSERT_TRUE(apply(Field::kScreenColor, 5, 0x3210).ok());
    const auto changed = world.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(changed.ok()) << changed.status();
    EXPECT_EQ(changed->pages[page].appearance_bg_palette[5], 0x3210);
    ASSERT_TRUE(editor->Undo().ok());
    EXPECT_EQ(screen->native_appearance_bg_palette()[5], 0x1234);
    ASSERT_TRUE(editor->Redo().ok());
    EXPECT_EQ(screen->native_appearance_bg_palette()[5], 0x3210);
    ASSERT_TRUE(screen->LoadPalette().ok());
    const auto source_palette = screen->current_palette();
    ASSERT_TRUE(apply(Field::kScreenAppearance, 0, 3).ok());
    ASSERT_TRUE(screen->LoadPalette().ok());
    EXPECT_EQ(screen->current_palette()[5].snes(), 0x3210);
    for (int color = 128; color < 256; ++color)
      EXPECT_EQ(screen->current_palette()[color].snes(),
                source_palette[color].snes());
    ASSERT_TRUE(apply(Field::kScreenAppearance, 0, 1).ok());
    EXPECT_EQ(screen->native_appearance_bg_palette()[5], 0x3210);
    ASSERT_TRUE(screen->LoadPalette().ok());
    EXPECT_EQ(screen->current_palette()[5].snes(), source_palette[5].snes());
    ASSERT_TRUE(editor->Undo().ok());
    EXPECT_EQ(screen->native_appearance_flags(), 3);
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = false;
    EXPECT_FALSE(manager->SaveCurrentSession(false).ok());
    core::FeatureFlags::get().overworld.kSaveOverworldProperties = true;
    {
      test::ScopedRomStagingFailure fault;
      EXPECT_FALSE(manager->SaveCurrentSession(false).ok());
    }
    EXPECT_EQ(document->vector(), fixture.bytes);
    EXPECT_EQ(screen->native_appearance_bg_palette()[5], 0x3210);
    const auto saved = manager->SaveCurrentSession(false);
    ASSERT_TRUE(saved.ok()) << saved;
    const auto persisted = ReadBytes(source);
    ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
    EXPECT_EQ(ReadBytes(source), persisted);
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(source.string()).ok());
    zelda3::Overworld fresh(&reopened);
    const auto loaded = fresh.Load(&reopened);
    ASSERT_TRUE(loaded.ok()) << loaded;
    const auto restored = fresh.CaptureNativeAreaSnapshot();
    ASSERT_TRUE(restored.ok()) << restored.status();
    EXPECT_EQ(restored->pages[page].appearance_flags, 3);
    EXPECT_EQ(restored->pages[page].appearance_bg_palette[5], 0x3210);
    EXPECT_EQ(restored->pages[page].main_palette, 2);
    EXPECT_EQ(restored->profiles[page].palette, 2);
    EXPECT_EQ(restored->profiles[page].graphics, 2);
    EXPECT_EQ(restored->geometry, before->geometry);
    for (int other = 0; other < capacity; ++other)
      if (other != page) {
        EXPECT_EQ(restored->pages[other], before->pages[other]);
        EXPECT_EQ(restored->profiles[other], before->profiles[other]);
      }
    ASSERT_TRUE(editor->Redo().ok());
    const auto cleared = manager->SaveCurrentSession(false);
    ASSERT_TRUE(cleared.ok()) << cleared;
    Rom clear_reopen;
    ASSERT_TRUE(clear_reopen.LoadFromFile(source.string()).ok());
    zelda3::Overworld clear_world(&clear_reopen);
    ASSERT_TRUE(clear_world.Load(&clear_reopen).ok());
    EXPECT_EQ(clear_world.overworld_map(page)->native_appearance_flags(), 1);
    EXPECT_EQ(
        clear_world.overworld_map(page)->native_appearance_bg_palette()[5],
        0x3210);
  }
}

TEST_F(NativeSpecialOverworldEditorTest,
       ScreenColorsSidebarWidgetsRevision4Headless) {
  const char* path = std::getenv("YAZE_TEST_ROM_OOS");
  if (!path || !std::filesystem::exists(path))
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS for native screen color UI harness";
  const auto flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = flags; });
  // Child page $B1 authors its own screen appearance (editor preview mode).
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(ReadBytes(path)).ok());
  zelda3::Overworld reference(&legacy);
  ASSERT_TRUE(reference.Load(&legacy).ok());
  NativeDirectoryFixture fixture(192);
  fixture.SeedLoadedLegacyForModelTest(legacy, reference);
  fixture.UpgradeToRevision4();
  const int page = 0xB1;
  for (int member : {0xB0, 0xB1, 0xB8, 0xB9}) {
    fixture.bytes[fixture.Entry(7).pc_address + member] = 0xB0;
    fixture.bytes[fixture.Entry(30).pc_address + member] = 1;
    fixture.bytes[fixture.Entry(410).pc_address + member] = 1;
    fixture.bytes[fixture.Entry(2).pc_address + member] = member & 1;
    fixture.bytes[fixture.Entry(27).pc_address + member] = member & 1;
    fixture.bytes[fixture.Entry(31).pc_address + member] = member & 1;
  }
  fixture.bytes[fixture.Entry(410).pc_address + page] = 3;
  fixture.bytes[fixture.Entry(2).pc_address + page] = 1;
  fixture.bytes[fixture.Entry(27).pc_address + page] = 1;
  fixture.bytes[fixture.Entry(31).pc_address + page] = 1;
  fixture.Word(fixture.Entry(411).pc_address + (page - 0x80) * 256 + 10,
               0x1234);
  fixture.Seal();
  const auto root = test::UniqueTempPath("ow_sc");
  std::filesystem::create_directories(root);
  auto cleanup = absl::MakeCleanup([&] { std::filesystem::remove_all(root); });
  const auto source = root / "in.sfc";
  WriteBytes(source, fixture.bytes);
  auto manager = std::make_unique<editor::EditorManager>();
  test::InitializeWithIsolatedSettings(*manager, renderer_.get());
  manager->SetAssetLoadMode(AssetLoadMode::kLazy);
  manager->user_settings().prefs().backup_before_save = false;
  ASSERT_TRUE(manager->OpenRomOrProject(source.string()).ok());
  // Opening a ROM applies its project flags; re-enable preview mode.
  core::FeatureFlags::get().overworld.kPreviewChildScreenAppearance = true;
  ASSERT_TRUE(
      manager->EnsureEditorAssetsLoaded(editor::EditorType::kOverworld).ok());
  auto* editor = manager->GetCurrentEditorSet()->GetOverworldEditor();
  auto* document = manager->GetCurrentRom();
  auto& world = editor->overworld();
  project::YazeProject project;
  project.name = "Native screen colors";
  project.lyra_terrain_file = "legacy-import-only.lyra-terrain.json";
  editor->SetProjectContextProvider([&] { return &project; });
  editor->SelectMapForEditing(page, true);
  auto* main_screen = world.mutable_overworld_map(page);
  ASSERT_TRUE(main_screen->LoadPalette().ok());
  const uint16_t obj_sample_before = main_screen->current_palette()[200].snes();
  const uint16_t neighbor_color5 =
      world.overworld_map(0xB0)->native_appearance_bg_palette()[5];

  auto frame = [&] {
    ImGui::EndFrame();
    ImGui::GetIO().DisplaySize = ImVec2(1920, 2400);
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1400, 2200), ImGuiCond_Always);
    ImGui::Begin("OwNativeScreenUi", nullptr,
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
    editor->DrawMapProperties();
    ImGui::End();
  };

  auto click_widget = [&](const std::string& path) {
    auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(path);
    ASSERT_TRUE(info.has_value()) << path;
    ASSERT_TRUE(info->bounds.valid) << path;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent((info->bounds.min_x + info->bounds.max_x) * 0.5f,
                        (info->bounds.min_y + info->bounds.max_y) * 0.5f);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
  };

  for (int i = 0; i < 3; ++i) {
    frame();
  }

  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch7F", page));
  ASSERT_FALSE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
  auto key = [&](ImGuiKey code) {
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(code, true);
    frame();
    io.AddKeyEvent(code, false);
    frame();
  };
  auto enter_color = [&](const char* text, bool commit) {
    click_widget(absl::StrFormat(
        "OverworldSidebar/native_screen/m%02X/color_value", page));
    auto& io = ImGui::GetIO();
    const auto modifier =
        io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(modifier, true);
    key(ImGuiKey_A);
    io.AddKeyEvent(modifier, false);
    frame();
    io.AddInputCharactersUTF8(text);
    frame();
    if (commit)
      key(ImGuiKey_Enter);
  };
  enter_color("3210", true);
  EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
  const uint16_t after_edit = main_screen->native_appearance_bg_palette()[127];
  EXPECT_EQ(after_edit, 0x3210);
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[127], 0x0000);
  ASSERT_TRUE(editor->Redo().ok());
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[127], 0x3210);
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  const auto persisted = ReadBytes(source);
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(source.string()).ok());
  zelda3::Overworld saved_world(&reopened);
  ASSERT_TRUE(saved_world.Load(&reopened).ok());
  EXPECT_EQ(
      saved_world.overworld_map(page)->native_appearance_bg_palette()[127],
      0x3210);
  ASSERT_TRUE(manager->SaveCurrentSession(false).ok());
  EXPECT_EQ(ReadBytes(source), persisted);

  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
  ASSERT_FALSE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
  {
    auto& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frame();
  }
  EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[5], 0x1234);

  using Field = editor::OverworldPropertyField;
  {
    ScopedRomReadOnly read_only(*document);
    EXPECT_FALSE(editor::NativePropertySaveTestPeer::Apply(
                     *editor, {page, Field::kScreenColor, 10, 0x3210})
                     .ok());
  }

  click_widget(absl::StrFormat(
      "OverworldSidebar/native_screen/m%02X/reset_source", page));
  EXPECT_EQ(main_screen->native_appearance_flags() & 3, 1);
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(main_screen->native_appearance_flags(), 3);

  // A draft cannot follow a changed physical selection or a ROM reload.
  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
  enter_color("1111", false);
  editor->SelectMapForEditing(0xB0, true);
  frame();
  key(ImGuiKey_Enter);
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[5], 0x1234);
  EXPECT_EQ(world.overworld_map(0xB0)->native_appearance_bg_palette()[5],
            neighbor_color5);
  editor->SelectMapForEditing(page, true);
  frame();
  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
  enter_color("1111", false);
  // Both changed words cancelled the former XOR generation fingerprint.
  auto external = main_screen->native_appearance_bg_palette();
  external[0] ^= 0x0100;
  external[1] ^= 0x0001;
  main_screen->set_native_appearance_bg_palette(external);
  frame();
  key(ImGuiKey_Enter);
  EXPECT_EQ(main_screen->native_appearance_bg_palette()[5], 0x1234);
  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
  enter_color("1111", false);
  ASSERT_TRUE(editor->Load().ok());
  frame();
  key(ImGuiKey_Enter);
  EXPECT_EQ(world.overworld_map(page)->native_appearance_bg_palette()[5],
            0x1234);
  main_screen = world.mutable_overworld_map(page);
  {
    ScopedRomReadOnly read_only(*document);
    frame();
    click_widget(
        absl::StrFormat("OverworldSidebar/native_screen/m%02X/swatch05", page));
    EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty());
    EXPECT_EQ(main_screen->native_appearance_bg_palette()[5], 0x1234);
  }
  frame();

  // Enabling screen appearance on an inherited child must keep its parent exact.
  ASSERT_TRUE(editor::NativePropertySaveTestPeer::Apply(
                  *editor, {page, Field::kScreenAppearance, 0, 0})
                  .ok());
  frame();
  click_widget(
      absl::StrFormat("OverworldSidebar/native_screen/m%02X/mode", page));
  // ImGui sizes and positions a newly opened combo over its first frames.
  frame();
  frame();
  click_widget(absl::StrFormat(
      "OverworldSidebar/native_screen/m%02X/mode_option1", page));
  EXPECT_EQ(main_screen->native_appearance_flags(), 1);
  EXPECT_EQ(world.overworld_map(0xB0)->native_appearance_flags(), 1);
  ASSERT_TRUE(editor->Undo().ok());
  EXPECT_EQ(main_screen->native_appearance_flags(), 0);
  ASSERT_TRUE(editor->Redo().ok());
  EXPECT_EQ(main_screen->native_appearance_flags(), 1);

  ASSERT_TRUE(main_screen->LoadPalette().ok());
  EXPECT_EQ(main_screen->current_palette()[200].snes(), obj_sample_before);
  EXPECT_EQ(world.overworld_map(0xB0)->native_appearance_bg_palette()[5],
            neighbor_color5);
}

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
                .find("updated Lyra sidecar"),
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
    ASSERT_TRUE(prefix_toolbar.has_value()) << std::hex << prefix_map;
    EXPECT_TRUE(prefix_sidebar->enabled) << std::hex << prefix_map;
    EXPECT_TRUE(prefix_toolbar->enabled) << std::hex << prefix_map;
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
    ASSERT_TRUE(tail_toolbar.has_value()) << std::hex << tail_map;
    ASSERT_TRUE(lyra_apply.has_value()) << std::hex << tail_map;
    EXPECT_FALSE(tail_sidebar->enabled) << std::hex << tail_map;
    EXPECT_FALSE(tail_toolbar->enabled) << std::hex << tail_map;
    EXPECT_TRUE(lyra_apply->enabled) << std::hex << tail_map;
  }
}

}  // namespace
}  // namespace yaze
