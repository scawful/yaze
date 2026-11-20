#include "app/gfx/util/palette_manager.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/palette/palette_editor.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_palette_layout.h"
#include "app/gui/widgets/palette_editor_widget.h"
#include "core/features.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"

namespace yaze {
namespace gfx {
namespace {

struct DungeonSaveFlagsGuard {
  decltype(core::FeatureFlags::get().dungeon) previous =
      core::FeatureFlags::get().dungeon;
  ~DungeonSaveFlagsGuard() { core::FeatureFlags::get().dungeon = previous; }
};

void ConfigurePaletteOnlyDungeonSave() {
  auto& flags = core::FeatureFlags::get().dungeon;
  flags.kSaveObjects = false;
  flags.kSaveSprites = false;
  flags.kSaveRoomHeaders = false;
  flags.kSaveTorches = false;
  flags.kSavePits = false;
  flags.kSaveBlocks = false;
  flags.kSaveCollision = false;
  flags.kSaveWaterFillZones = false;
  flags.kSaveChests = false;
  flags.kSavePotItems = false;
  flags.kSaveEntrances = false;
  flags.kSavePalettes = true;
}

void SeedPaletteGroup(PaletteGroup* group, int palette_count, int color_count,
                      uint16_t seed) {
  ASSERT_NE(group, nullptr);
  group->clear();
  for (int palette_index = 0; palette_index < palette_count; ++palette_index) {
    SnesPalette palette;
    for (int color_index = 0; color_index < color_count; ++color_index) {
      palette.AddColor(SnesColor(static_cast<uint16_t>(
          (seed + palette_index * color_count + color_index) & 0x7FFF)));
    }
    group->AddPalette(palette);
  }
}

using PaletteWriteRanges = std::vector<std::pair<uint32_t, uint32_t>>;

void ExpectPaletteWriteRanges(const absl::StatusOr<PaletteWriteRanges>& actual,
                              const PaletteWriteRanges& expected) {
  ASSERT_TRUE(actual.ok()) << actual.status();
  EXPECT_EQ(*actual, expected);
}

std::string ManifestProtectingPcRange(uint32_t begin, uint32_t end) {
  return absl::StrFormat(
      R"json(
{
  "manifest_version": 3,
  "hack_name": "Synthetic palette save guard",
  "protected_regions": {
    "total_hooks": 1,
    "regions": [
      {
        "start": "0x%06X",
        "end": "0x%06X",
        "hook_count": 1,
        "module": "SyntheticPaletteGuard"
      }
    ]
  }
}
)json",
      PcToSnes(begin), PcToSnes(end));
}

// Test fixture for PaletteManager integration tests
class PaletteManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // PaletteManager is a singleton, so reset it for test isolation
    PaletteManager::Get().ResetForTesting();
  }

  void TearDown() override {
    // Clean up any test state
    PaletteManager::Get().ClearHistory();
  }
};

// ============================================================================
// Dirty Tracking Tests
// ============================================================================

TEST_F(PaletteManagerTest, TracksModifiedGroups) {
  auto& manager = PaletteManager::Get();

  // Initially, no groups should be modified
  auto modified_groups = manager.GetModifiedGroups();
  EXPECT_TRUE(modified_groups.empty());
}

TEST_F(PaletteManagerTest, BoundAuxiliarySessionsUndoSaveAndColdReload) {
  Rom first_rom;
  Rom second_rom;
  ASSERT_TRUE(first_rom.LoadFromData(std::vector<uint8_t>(0x240000, 0)).ok());
  ASSERT_TRUE(second_rom.LoadFromData(std::vector<uint8_t>(0x240000, 0)).ok());
  zelda3::GameData first(&first_rom), second(&second_rom);
  auto bind = [](zelda3::GameData& data, uint32_t pc) -> absl::Status {
    core::RomAddressOverrides overrides;
    overrides.addresses = {
        {core::RomAddressKey::kOverworldAuxPaletteExtensionPc, pc},
        {core::RomAddressKey::kOverworldAuxPaletteExtensionCount, 32},
        {core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 1}};
    ASSIGN_OR_RETURN(
        data.overworld_palette_layout,
        palette_group_internal::OverworldPaletteLayout::FromOverrides(
            overrides, data.rom()->size()));
    return zelda3::LoadPalettes(*data.rom(), data);
  };
  ASSERT_TRUE(bind(first, 0x22F900).ok());
  ASSERT_TRUE(bind(second, 0x218000).ok());
  auto& manager = PaletteManager::Get();
  manager.Initialize(&first);
  ASSERT_TRUE(manager.SetColor("ow_aux", 21, 20, SnesColor(0x1234)).ok());
  const uint32_t first_pc = 0x22F900 + 42 + 40;
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(),
                           {{first_pc, first_pc + 2}});
  manager.Undo();
  EXPECT_EQ(manager.GetColor("ow_aux", 21, 20).snes(), 0);
  manager.Redo();
  EXPECT_EQ(manager.GetColor("ow_aux", 21, 20).snes(), 0x1234);
  manager.Initialize(&second);
  ASSERT_TRUE(manager.SetColor("ow_aux", 21, 20, SnesColor(0x4321)).ok());
  manager.ActivateSession(&first);
  const auto before = first_rom.vector();
  ASSERT_TRUE(manager.SaveAllToRom().ok());
  auto expected = before;
  expected[first_pc] = 0x34;
  expected[first_pc + 1] = 0x12;
  EXPECT_EQ(first_rom.vector(), expected);
  EXPECT_EQ(*second_rom.ReadWord(0x218000 + 42 + 40), 0);
  EXPECT_TRUE(manager.HasUnsavedChanges(&second));
  zelda3::GameData reopened(&first_rom);
  ASSERT_TRUE(bind(reopened, 0x22F900).ok());
  EXPECT_EQ(reopened.palette_groups.overworld_aux.palette_ref(21)[20].snes(),
            0x1234);
  manager.ActivateSession(&second);
  // Stale/unbound metadata cannot redirect this pending write to legacy data.
  second.overworld_palette_layout =
      palette_group_internal::OverworldPaletteLayout::Legacy();
  const auto second_before = second_rom.vector();
  EXPECT_FALSE(manager.SaveAllToRom().ok());
  EXPECT_EQ(second_rom.vector(), second_before);
  EXPECT_TRUE(manager.HasUnsavedChanges(&second));
}

TEST_F(PaletteManagerTest, GetModifiedColorCount) {
  auto& manager = PaletteManager::Get();

  // Initially, no colors modified
  EXPECT_EQ(manager.GetModifiedColorCount(), 0);

  // After initialization and making changes, count should increase
  // (This would require a valid ROM to test properly)
}

// ============================================================================
// Undo/Redo Tests
// ============================================================================

TEST_F(PaletteManagerTest, ClearHistoryResetsStacks) {
  auto& manager = PaletteManager::Get();

  // Clear history should reset both stacks
  manager.ClearHistory();

  EXPECT_FALSE(manager.CanUndo());
  EXPECT_FALSE(manager.CanRedo());
  EXPECT_EQ(manager.GetUndoStackSize(), 0);
  EXPECT_EQ(manager.GetRedoStackSize(), 0);
}

TEST_F(PaletteManagerTest, UndoWithoutChangesIsNoOp) {
  auto& manager = PaletteManager::Get();

  EXPECT_FALSE(manager.CanUndo());

  // Should not crash
  manager.Undo();

  EXPECT_FALSE(manager.CanUndo());
}

TEST_F(PaletteManagerTest, RedoWithoutUndoIsNoOp) {
  auto& manager = PaletteManager::Get();

  EXPECT_FALSE(manager.CanRedo());

  // Should not crash
  manager.Redo();

  EXPECT_FALSE(manager.CanRedo());
}

// ============================================================================
// Batch Operations Tests
// ============================================================================

TEST_F(PaletteManagerTest, BatchModeTracking) {
  auto& manager = PaletteManager::Get();

  EXPECT_FALSE(manager.InBatch());

  manager.BeginBatch();
  EXPECT_TRUE(manager.InBatch());

  manager.EndBatch();
  EXPECT_FALSE(manager.InBatch());
}

TEST_F(PaletteManagerTest, NestedBatchOperations) {
  auto& manager = PaletteManager::Get();

  EXPECT_FALSE(manager.InBatch());

  manager.BeginBatch();
  EXPECT_TRUE(manager.InBatch());

  manager.BeginBatch();  // Nested
  EXPECT_TRUE(manager.InBatch());

  manager.EndBatch();
  EXPECT_TRUE(manager.InBatch());  // Still in batch (outer)

  manager.EndBatch();
  EXPECT_FALSE(manager.InBatch());  // Now out of batch
}

TEST_F(PaletteManagerTest, EndBatchWithoutBeginIsNoOp) {
  auto& manager = PaletteManager::Get();

  EXPECT_FALSE(manager.InBatch());

  // Should not crash
  manager.EndBatch();

  EXPECT_FALSE(manager.InBatch());
}

TEST_F(PaletteManagerTest, BatchedColorSwapIsOneUndoAndRedoStep) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 2, 90,
                   0x0200);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);

  constexpr int kPalette = 1;
  constexpr int kFirst = 31;
  constexpr int kSecond = 32;
  const SnesColor first = manager.GetColor("dungeon_main", kPalette, kFirst);
  const SnesColor second = manager.GetColor("dungeon_main", kPalette, kSecond);
  ASSERT_NE(first.snes(), second.snes());
  int notifications = 0;
  bool expect_swapped = true;
  const int listener =
      manager.RegisterChangeListener([&](const PaletteChangeEvent& event) {
        if (event.type == PaletteChangeEvent::Type::kColorChanged &&
            event.group_name == "dungeon_main") {
          ++notifications;
          EXPECT_EQ(manager.GetColor("dungeon_main", kPalette, kFirst).snes(),
                    expect_swapped ? second.snes() : first.snes());
          EXPECT_EQ(manager.GetColor("dungeon_main", kPalette, kSecond).snes(),
                    expect_swapped ? first.snes() : second.snes());
        }
      });

  manager.BeginBatch();
  ASSERT_TRUE(manager.SetColor("dungeon_main", kPalette, kFirst, second).ok());
  manager.BeginBatch();
  ASSERT_TRUE(manager.SetColor("dungeon_main", kPalette, kSecond, first).ok());
  manager.EndBatch();
  EXPECT_EQ(manager.GetUndoStackSize(), 0u);
  manager.EndBatch();
  EXPECT_EQ(manager.GetUndoStackSize(), 1u);
  EXPECT_EQ(notifications, 2);
  EXPECT_EQ(manager.GetColor("dungeon_main", kPalette, kFirst).snes(),
            second.snes());
  EXPECT_EQ(manager.GetColor("dungeon_main", kPalette, kSecond).snes(),
            first.snes());

  expect_swapped = false;
  manager.Undo();
  EXPECT_EQ(manager.GetUndoStackSize(), 0u);
  EXPECT_EQ(manager.GetRedoStackSize(), 1u);
  EXPECT_EQ(notifications, 4);
  EXPECT_EQ(manager.GetColor("dungeon_main", kPalette, kFirst).snes(),
            first.snes());
  EXPECT_EQ(manager.GetColor("dungeon_main", kPalette, kSecond).snes(),
            second.snes());
  EXPECT_FALSE(manager.HasUnsavedChanges());

  expect_swapped = true;
  manager.Redo();
  EXPECT_EQ(manager.GetUndoStackSize(), 1u);
  EXPECT_EQ(manager.GetRedoStackSize(), 0u);
  EXPECT_EQ(notifications, 6);
  EXPECT_EQ(manager.GetColor("dungeon_main", kPalette, kFirst).snes(),
            second.snes());
  EXPECT_EQ(manager.GetColor("dungeon_main", kPalette, kSecond).snes(),
            first.snes());
  manager.UnregisterChangeListener(listener);
}

TEST_F(PaletteManagerTest,
       RepeatedSlotBatchRejectsUndoAndRedoWithoutPartialReplay) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData data(&rom);
  SeedPaletteGroup(data.palette_groups.get_group("dungeon_main"), 1, 90,
                   0x0200);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&data);
  const auto first = manager.GetColor("dungeon_main", 0, 31);
  const auto second = manager.GetColor("dungeon_main", 0, 32);
  manager.BeginBatch();
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 31, SnesColor(0x1111)).ok());
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 31, SnesColor(0x2222)).ok());
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 32, SnesColor(0x3333)).ok());
  manager.EndBatch();
  ASSERT_EQ(manager.GetUndoStackSize(), 1u);
  auto external = [&](int color, SnesColor before, SnesColor after) {
    return manager.ApplyExternalChanges(
        &data, {{"dungeon_main", 0, color, before, after, 0}},
        [] { return absl::OkStatus(); });
  };
  // Undo visits slot32 first. A slot31 conflict must leave BOTH slots alone.
  ASSERT_TRUE(external(31, SnesColor(0x2222), SnesColor(0x4444)).ok());
  int notifications = 0;
  const int listener =
      manager.RegisterChangeListener([&](const auto&) { ++notifications; });
  const auto undo_revision = manager.ColorRevision(&data);
  const auto undo_dirty = manager.GetModifiedColorCount();
  EXPECT_FALSE(manager.CanUndo());
  manager.Undo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(), 0x4444);
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 32).snes(), 0x3333);
  EXPECT_EQ(manager.GetUndoStackSize(), 1u);
  EXPECT_EQ(manager.GetRedoStackSize(), 0u);
  EXPECT_EQ(manager.ColorRevision(&data), undo_revision);
  EXPECT_EQ(manager.GetModifiedColorCount(), undo_dirty);
  EXPECT_EQ(notifications, 0);
  ASSERT_TRUE(external(31, SnesColor(0x4444), SnesColor(0x2222)).ok());
  ASSERT_TRUE(manager.CanUndo());
  manager.Undo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(), first.snes());
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 32).snes(), second.snes());
  EXPECT_FALSE(manager.HasUnsavedChanges());
  // Redo visits slot31 first. A slot32 conflict must not partially apply31.
  ASSERT_TRUE(external(32, second, SnesColor(0x5555)).ok());
  notifications = 0;
  const auto redo_revision = manager.ColorRevision(&data);
  const auto redo_dirty = manager.GetModifiedColorCount();
  EXPECT_FALSE(manager.CanRedo());
  manager.Redo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(), first.snes());
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 32).snes(), 0x5555);
  EXPECT_EQ(manager.GetUndoStackSize(), 0u);
  EXPECT_EQ(manager.GetRedoStackSize(), 1u);
  EXPECT_EQ(manager.ColorRevision(&data), redo_revision);
  EXPECT_EQ(manager.GetModifiedColorCount(), redo_dirty);
  EXPECT_EQ(notifications, 0);
  ASSERT_TRUE(external(32, SnesColor(0x5555), second).ok());
  ASSERT_TRUE(manager.CanRedo());
  manager.Redo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(), 0x2222);
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 32).snes(), 0x3333);
  EXPECT_EQ(manager.GetUndoStackSize(), 1u);
  EXPECT_EQ(manager.GetRedoStackSize(), 0u);
  manager.UnregisterChangeListener(listener);
}

TEST_F(PaletteManagerTest, ExternalChangesPreserveUnrelatedHistoryReplay) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData data(&rom);
  SeedPaletteGroup(data.palette_groups.get_group("dungeon_main"), 1, 90,
                   0x0200);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&data);
  const auto first = manager.GetColor("dungeon_main", 0, 31);
  const auto second = manager.GetColor("dungeon_main", 0, 32);
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 31, SnesColor(0x1111)).ok());
  manager.Undo();
  ASSERT_TRUE(manager
                  .ApplyExternalChanges(
                      &data,
                      {{"dungeon_main", 0, 32, second, SnesColor(0x3333), 0}},
                      [] { return absl::OkStatus(); })
                  .ok());
  ASSERT_TRUE(manager.CanRedo());
  manager.Redo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(), 0x1111);
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 32).snes(), 0x3333);
  ASSERT_TRUE(manager.CanUndo());
  manager.Undo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(), first.snes());
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 32).snes(), 0x3333);
  EXPECT_EQ(manager.GetRedoStackSize(), 1u);
  EXPECT_TRUE(manager.IsColorModified("dungeon_main", 0, 32));
}

TEST_F(PaletteManagerTest, NetNoOpBatchKeepsRedoAndRejectsInvalidColor) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 1, 90,
                   0x0200);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);

  const SnesColor original = manager.GetColor("dungeon_main", 0, 31);
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 31, SnesColor(0x7FFF)).ok());
  manager.Undo();
  ASSERT_EQ(manager.GetRedoStackSize(), 1u);

  manager.BeginBatch();
  EXPECT_FALSE(manager.SetColor("dungeon_main", 0, 90, SnesColor(0x1111)).ok());
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 31, SnesColor(0x1111)).ok());
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 31, original).ok());
  manager.EndBatch();

  EXPECT_EQ(manager.GetUndoStackSize(), 0u);
  EXPECT_EQ(manager.GetRedoStackSize(), 1u);
  EXPECT_FALSE(manager.HasUnsavedChanges());
  manager.Redo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(), 0x7FFF);
}

TEST_F(PaletteManagerTest, BatchHistoryStaysWithItsRomSession) {
  Rom first_rom;
  Rom second_rom;
  ASSERT_TRUE(first_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  ASSERT_TRUE(second_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData first_data(&first_rom);
  zelda3::GameData second_data(&second_rom);
  SeedPaletteGroup(first_data.palette_groups.get_group("dungeon_main"), 1, 90,
                   0x0200);
  SeedPaletteGroup(second_data.palette_groups.get_group("dungeon_main"), 1, 90,
                   0x0300);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&first_data);
  const SnesColor first_original = manager.GetColor("dungeon_main", 0, 31);
  manager.BeginBatch();
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 31, SnesColor(0x1111)).ok());
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 32, SnesColor(0x2222)).ok());
  manager.EndBatch();
  ASSERT_EQ(manager.GetUndoStackSize(), 1u);

  manager.Initialize(&second_data);
  const SnesColor second_original = manager.GetColor("dungeon_main", 0, 31);
  ASSERT_EQ(manager.GetUndoStackSize(), 0u);
  manager.Undo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(),
            second_original.snes());

  manager.ActivateSession(&first_data);
  ASSERT_EQ(manager.GetUndoStackSize(), 1u);
  manager.Undo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(),
            first_original.snes());
  EXPECT_EQ(manager.GetUndoStackSize(), 0u);
  EXPECT_EQ(manager.GetRedoStackSize(), 1u);
  manager.Redo();
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(), 0x1111);
  manager.ActivateSession(&second_data);
  EXPECT_EQ(manager.GetUndoStackSize(), 0u);
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(),
            second_original.snes());
}

TEST_F(PaletteManagerTest, BatchStopsNotificationsOnSessionSwitch) {
  Rom first_rom;
  Rom second_rom;
  ASSERT_TRUE(first_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  ASSERT_TRUE(second_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData first_data(&first_rom);
  zelda3::GameData second_data(&second_rom);
  SeedPaletteGroup(first_data.palette_groups.get_group("dungeon_main"), 1, 90,
                   0x0200);
  SeedPaletteGroup(second_data.palette_groups.get_group("dungeon_main"), 1, 90,
                   0x0300);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&first_data);
  const uint64_t second_revision = manager.ColorRevision(&second_data);
  int notifications = 0;
  const int listener =
      manager.RegisterChangeListener([&](const PaletteChangeEvent& event) {
        if (event.type == PaletteChangeEvent::Type::kColorChanged) {
          ++notifications;
          manager.Initialize(&second_data);
        }
      });

  manager.BeginBatch();
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 31, SnesColor(0x1111)).ok());
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 32, SnesColor(0x2222)).ok());
  manager.EndBatch();
  EXPECT_EQ(notifications, 1);
  EXPECT_EQ(manager.ColorRevision(&second_data), second_revision);
  EXPECT_EQ(manager.GetUndoStackSize(), 0u);  // Active second session.

  manager.UnregisterChangeListener(listener);
  manager.ActivateSession(&first_data);
  EXPECT_EQ(manager.GetUndoStackSize(), 1u);
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 31).snes(), 0x1111);
  EXPECT_EQ(manager.GetColor("dungeon_main", 0, 32).snes(), 0x2222);
}

// ============================================================================
// Change Notification Tests
// ============================================================================

TEST_F(PaletteManagerTest, RegisterAndUnregisterListener) {
  auto& manager = PaletteManager::Get();

  int callback_count = 0;
  auto callback = [&callback_count](const PaletteChangeEvent& event) {
    callback_count++;
  };

  // Register listener
  int id = manager.RegisterChangeListener(callback);
  EXPECT_GT(id, 0);

  // Unregister listener
  manager.UnregisterChangeListener(id);

  // After unregistering, callback should not be called
  // (Would need to trigger an event to test this properly)
}

TEST_F(PaletteManagerTest, MultipleListeners) {
  auto& manager = PaletteManager::Get();

  int callback1_count = 0;
  int callback2_count = 0;

  auto callback1 = [&callback1_count](const PaletteChangeEvent& event) {
    callback1_count++;
  };

  auto callback2 = [&callback2_count](const PaletteChangeEvent& event) {
    callback2_count++;
  };

  int id1 = manager.RegisterChangeListener(callback1);
  int id2 = manager.RegisterChangeListener(callback2);

  EXPECT_NE(id1, id2);

  // Clean up
  manager.UnregisterChangeListener(id1);
  manager.UnregisterChangeListener(id2);
}

// ============================================================================
// Color Query Tests (without ROM)
// ============================================================================

TEST_F(PaletteManagerTest, ResetPaletteWithoutInitializationFails) {
  auto& manager = PaletteManager::Get();

  auto status = manager.ResetPalette("ow_main", 0);

  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
}

// ============================================================================
// Save/Discard Tests (without ROM)
// ============================================================================

TEST_F(PaletteManagerTest, SaveGroupWithoutInitializationFails) {
  auto& manager = PaletteManager::Get();

  auto status = manager.SaveGroup("ow_main");

  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(PaletteManagerTest, SaveAllWithoutInitializationFails) {
  auto& manager = PaletteManager::Get();

  auto status = manager.SaveAllToRom();

  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(PaletteManagerTest, LegacyOverworldRangesAndSavesUseExactNativeBytes) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_main"), 6, 35,
                   0x0100);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_aux"), 20, 21,
                   0x0200);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager.SetColor("ow_main", 5, 34, SnesColor(0x3456)).ok());
  ASSERT_TRUE(manager.SetColor("ow_aux", 19, 20, SnesColor(0x5678)).ok());
  constexpr uint32_t kMainColor = 0xDE6C8 + 5 * 70 + 34 * 2;
  constexpr uint32_t kAuxColor = 0xDE86C + 19 * 42 + 20 * 2;
  ExpectPaletteWriteRanges(manager.GetModifiedGroupColorWriteRanges("ow_main"),
                           {{kMainColor, kMainColor + 2}});
  ExpectPaletteWriteRanges(manager.GetModifiedGroupColorWriteRanges("ow_aux"),
                           {{kAuxColor, kAuxColor + 2}});
  ExpectPaletteWriteRanges(
      manager.GetModifiedColorWriteRanges(&game_data),
      {{kMainColor, kMainColor + 2}, {kAuxColor, kAuxColor + 2}});

  auto expected = rom.vector();
  expected[kMainColor] = 0x56;
  expected[kMainColor + 1] = 0x34;
  ASSERT_TRUE(manager.SaveGroup("ow_main").ok());
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_FALSE(manager.IsGroupModified("ow_main"));
  EXPECT_TRUE(manager.IsColorModified("ow_aux", 19, 20));
  EXPECT_TRUE(rom.dirty());
  expected[kAuxColor] = 0x78;
  expected[kAuxColor + 1] = 0x56;
  ASSERT_TRUE(manager.SaveAllToRom().ok());
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_FALSE(manager.HasUnsavedChanges());
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(), {});
}

TEST_F(PaletteManagerTest, UnboundOverworldRecordsPreserveSaveRetryState) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_main"), 7, 35,
                   0x0100);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_aux"), 22, 21,
                   0x0200);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager.SetColor("ow_main", 6, 0, SnesColor(0x1111)).ok());
  ASSERT_TRUE(manager.SetColor("ow_aux", 20, 0, SnesColor(0x2222)).ok());
  ASSERT_TRUE(manager.SetColor("ow_aux", 21, 0, SnesColor(0x3333)).ok());
  const auto before = rom.vector();
  const bool dirty = rom.dirty();
  const auto undo_size = manager.GetUndoStackSize();
  const auto redo_size = manager.GetRedoStackSize();
  EXPECT_FALSE(manager.GetModifiedColorWriteRanges().ok());
  EXPECT_FALSE(manager.GetModifiedColorWriteRanges(&game_data).ok());
  for (const std::string group : {"ow_main", "ow_aux"}) {
    EXPECT_FALSE(manager.GetModifiedGroupColorWriteRanges(group).ok());
    EXPECT_FALSE(manager.SaveGroup(group).ok());
  }
  EXPECT_FALSE(manager.SaveAllToRom().ok());
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty);
  EXPECT_TRUE(manager.IsGroupModified("ow_main"));
  EXPECT_TRUE(manager.IsGroupModified("ow_aux"));
  EXPECT_TRUE(manager.IsColorModified("ow_main", 6, 0));
  EXPECT_TRUE(manager.IsColorModified("ow_aux", 20, 0));
  EXPECT_TRUE(manager.IsColorModified("ow_aux", 21, 0));
  EXPECT_EQ(manager.GetModifiedColorCount(), 3u);
  EXPECT_EQ(manager.GetUndoStackSize(), undo_size);
  EXPECT_EQ(manager.GetRedoStackSize(), redo_size);
  EXPECT_EQ(manager.GetColor("ow_main", 6, 0).snes(), 0x1111);
  EXPECT_EQ(manager.GetColor("ow_aux", 20, 0).snes(), 0x2222);
  EXPECT_EQ(manager.GetColor("ow_aux", 21, 0).snes(), 0x3333);
}

TEST_F(PaletteManagerTest, InvalidNativeColorPreservesSaveRetryState) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_main"), 6, 36,
                   0x0100);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager.BeginColorEdit("ow_main", 5, 35).ok());
  ASSERT_TRUE(manager.SetColor("ow_main", 5, 35, SnesColor(0x3456)).ok());
  const auto before = rom.vector();
  const bool dirty = rom.dirty();
  const auto undo_size = manager.GetUndoStackSize();
  const auto redo_size = manager.GetRedoStackSize();
  EXPECT_FALSE(manager.GetModifiedGroupColorWriteRanges("ow_main").ok());
  EXPECT_FALSE(manager.GetModifiedColorWriteRanges().ok());
  EXPECT_FALSE(manager.SaveGroup("ow_main").ok());
  EXPECT_FALSE(manager.SaveAllToRom().ok());
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty);
  EXPECT_TRUE(manager.IsGroupModified("ow_main"));
  EXPECT_TRUE(manager.IsColorModified("ow_main", 5, 35));
  EXPECT_EQ(manager.GetModifiedColorCount(), 1u);
  EXPECT_EQ(manager.GetUndoStackSize(), undo_size);
  EXPECT_EQ(manager.GetRedoStackSize(), redo_size);
  EXPECT_TRUE(manager.HasColorEdit());
  EXPECT_EQ(manager.GetColor("ow_main", 5, 35).snes(), 0x3456);
}

TEST_F(PaletteManagerTest, TruncatedNativeRecordRefusesEvenAnInBoundsColor) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0xDE6C8 + 70 - 1, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_main"), 1, 35,
                   0x0100);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager.SetColor("ow_main", 0, 0, SnesColor(0x1234)).ok());
  const auto before = rom.vector();
  const bool dirty = rom.dirty();
  const auto undo_size = manager.GetUndoStackSize();
  EXPECT_FALSE(manager.GetModifiedGroupColorWriteRanges("ow_main").ok());
  EXPECT_FALSE(manager.GetModifiedColorWriteRanges().ok());
  EXPECT_FALSE(manager.SaveGroup("ow_main").ok());
  EXPECT_FALSE(manager.SaveAllToRom().ok());
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty);
  EXPECT_TRUE(manager.IsGroupModified("ow_main"));
  EXPECT_TRUE(manager.IsColorModified("ow_main", 0, 0));
  EXPECT_EQ(manager.GetModifiedColorCount(), 1u);
  EXPECT_EQ(manager.GetUndoStackSize(), undo_size);
  EXPECT_EQ(manager.GetColor("ow_main", 0, 0).snes(), 0x1234);
}

TEST_F(PaletteManagerTest,
       SaveAllPreflightsValidAndUnboundGroupsBeforeWriting) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_main"), 6, 35,
                   0x0100);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_aux"), 21, 21,
                   0x0200);
  SeedPaletteGroup(game_data.palette_groups.get_group("hud"), 1, 32, 0x0300);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager.SetColor("ow_main", 0, 0, SnesColor(0x1111)).ok());
  ASSERT_TRUE(manager.SetColor("hud", 0, 4, SnesColor(0x2222)).ok());
  ASSERT_TRUE(manager.SetColor("ow_aux", 20, 0, SnesColor(0x3333)).ok());
  ExpectPaletteWriteRanges(manager.GetModifiedGroupColorWriteRanges("ow_main"),
                           {{0xDE6C8, 0xDE6CA}});
  const auto before = rom.vector();
  const bool dirty = rom.dirty();
  const auto undo_size = manager.GetUndoStackSize();
  const auto redo_size = manager.GetRedoStackSize();
  EXPECT_FALSE(manager.SaveAllToRom().ok());
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty);
  EXPECT_TRUE(manager.IsGroupModified("ow_main"));
  EXPECT_TRUE(manager.IsGroupModified("hud"));
  EXPECT_TRUE(manager.IsGroupModified("ow_aux"));
  EXPECT_TRUE(manager.IsColorModified("ow_main", 0, 0));
  EXPECT_TRUE(manager.IsColorModified("hud", 0, 4));
  EXPECT_TRUE(manager.IsColorModified("ow_aux", 20, 0));
  EXPECT_EQ(manager.GetModifiedColorCount(), 3u);
  EXPECT_EQ(manager.GetUndoStackSize(), undo_size);
  EXPECT_EQ(manager.GetRedoStackSize(), redo_size);
}

TEST_F(PaletteManagerTest,
       PaletteSaveCallersPropagateRangeFailureBeforeManifest) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_main"), 7, 35,
                   0x0100);
  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager.SetColor("ow_main", 6, 0, SnesColor(0x1234)).ok());
  const auto ranges = manager.GetModifiedColorWriteRanges(&game_data);
  ASSERT_FALSE(ranges.ok());
  project::YazeProject project;
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromString(ManifestProtectingPcRange(0xD8000, 0xE0000))
                  .ok());
  editor::PaletteEditor palette_editor(&rom);
  editor::EditorDependencies dependencies;
  dependencies.rom = &rom;
  dependencies.game_data = &game_data;
  dependencies.project = &project;
  palette_editor.SetDependencies(dependencies);
  palette_editor.SetGameData(&game_data);
  editor::OverworldMainPalettePanel panel(&rom, &game_data);
  panel.SetProject(&project);
  const auto before = rom.vector();
  const bool dirty = rom.dirty();
  const auto undo_size = manager.GetUndoStackSize();
  const auto editor_status = palette_editor.Save();
  const auto panel_status = panel.SaveToRom();
  EXPECT_EQ(editor_status.code(), ranges.status().code());
  EXPECT_EQ(panel_status.code(), ranges.status().code());
  EXPECT_NE(editor_status.code(), absl::StatusCode::kPermissionDenied);
  EXPECT_NE(panel_status.code(), absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty);
  EXPECT_TRUE(manager.IsGroupModified("ow_main"));
  EXPECT_TRUE(manager.IsColorModified("ow_main", 6, 0));
  EXPECT_EQ(manager.GetModifiedColorCount(), 1u);
  EXPECT_EQ(manager.GetUndoStackSize(), undo_size);
  EXPECT_EQ(manager.GetColor("ow_main", 6, 0).snes(), 0x1234);
}

TEST_F(PaletteManagerTest, SaveTransactionRollbackRestoresRetryState) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  auto* group = game_data.palette_groups.get_group("ow_main");
  ASSERT_NE(group, nullptr);
  group->clear();
  SnesPalette palette;
  palette.AddColor(SnesColor(0x0000));
  group->AddPalette(palette);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager.SetColor("ow_main", 0, 0, SnesColor(0x001F)).ok());
  ASSERT_TRUE(manager.HasUnsavedChanges());
  ASSERT_TRUE(manager.BeginSaveTransaction().ok());
  ASSERT_TRUE(manager.SaveAllToRom().ok());
  ASSERT_FALSE(manager.HasUnsavedChanges());

  manager.RollbackSaveTransaction();
  EXPECT_TRUE(manager.HasUnsavedChanges());
  EXPECT_TRUE(manager.IsColorModified("ow_main", 0, 0));

  ASSERT_TRUE(manager.ResetColor("ow_main", 0, 0).ok());
  EXPECT_EQ(manager.GetColor("ow_main", 0, 0).snes(), 0x0000);
}

TEST_F(PaletteManagerTest, DungeonRenderEditsMapToManagedHudAndDungeonColors) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("hud"), 1, 32, 0x0100);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 2, 90,
                   0x0200);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);

  gui::PaletteEditorWidget widget;
  widget.Initialize(&game_data);
  widget.SetDungeonRenderPaletteMode(true);
  widget.SetCurrentPaletteId(1);
  int callback_count = 0;
  int callback_palette = -1;
  gui::DungeonRenderPaletteSource callback_source =
      gui::DungeonRenderPaletteSource::kDungeonMain;
  widget.SetOnDungeonPaletteChanged([&](gui::DungeonPaletteChange change) {
    ++callback_count;
    callback_palette = change.palette_id;
    callback_source = change.source;
  });

  constexpr int kHudDisplayIndex = 17;
  constexpr int kDungeonDisplayIndex = 99;
  constexpr int kDungeonColorIndex = 62;
  const SnesColor original_dungeon_color =
      manager.GetColor("dungeon_main", 1, kDungeonColorIndex);
  const SnesColor new_hud_color(0x001F);
  const SnesColor new_dungeon_color(0x7C00);

  ASSERT_TRUE(
      widget.ApplyDungeonRenderColorEdit(kHudDisplayIndex, new_hud_color).ok());
  EXPECT_EQ(callback_source, gui::DungeonRenderPaletteSource::kHud);
  ASSERT_TRUE(
      widget
          .ApplyDungeonRenderColorEdit(kDungeonDisplayIndex, new_dungeon_color)
          .ok());
  EXPECT_EQ(callback_source, gui::DungeonRenderPaletteSource::kDungeonMain);

  EXPECT_TRUE(manager.IsColorModified("hud", 0, kHudDisplayIndex));
  EXPECT_TRUE(manager.IsColorModified("dungeon_main", 1, kDungeonColorIndex));
  EXPECT_EQ(manager.GetColor("hud", 0, kHudDisplayIndex).snes(),
            new_hud_color.snes());
  EXPECT_EQ(manager.GetColor("dungeon_main", 1, kDungeonColorIndex).snes(),
            new_dungeon_color.snes());
  EXPECT_EQ(callback_count, 2);
  EXPECT_EQ(callback_palette, 1);

  std::array<uint16_t, 256> cgram{};
  const auto& dungeon_palette =
      game_data.palette_groups.dungeon_main.palette_ref(1);
  const auto& hud_palette = game_data.palette_groups.hud.palette_ref(0);
  zelda3::LoadDungeonRenderPaletteToCgram(cgram, dungeon_palette, &hud_palette);
  EXPECT_EQ(cgram[kHudDisplayIndex], new_hud_color.snes());
  EXPECT_EQ(cgram[kDungeonDisplayIndex], new_dungeon_color.snes());

  ASSERT_TRUE(
      widget.ApplyDungeonRenderColorEdit(kDungeonDisplayIndex, std::nullopt)
          .ok());
  EXPECT_EQ(manager.GetColor("dungeon_main", 1, kDungeonColorIndex).snes(),
            original_dungeon_color.snes());
  EXPECT_EQ(callback_count, 3);

  constexpr int kReservedRowStart = 96;
  const absl::Status reserved_status =
      widget.ApplyDungeonRenderColorEdit(kReservedRowStart, new_dungeon_color);
  EXPECT_FALSE(reserved_status.ok());
  EXPECT_EQ(reserved_status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(callback_count, 3);
}

TEST_F(PaletteManagerTest,
       DungeonRenderDisplaySlot40MapsToDungeonPaletteColor7) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("hud"), 1, 32, 0x0100);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 8, 90,
                   0x0200);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);

  gui::PaletteEditorWidget widget;
  widget.Initialize(&game_data);
  widget.SetDungeonRenderPaletteMode(true);
  widget.SetCurrentPaletteId(7);

  constexpr int kDungeonDisplayIndex = 40;
  constexpr int kDungeonColorIndex = 7;
  const SnesColor edited_color(0x7FFE);
  ASSERT_TRUE(
      widget.ApplyDungeonRenderColorEdit(kDungeonDisplayIndex, edited_color)
          .ok());

  EXPECT_TRUE(manager.IsColorModified("dungeon_main", 7, kDungeonColorIndex));
  EXPECT_EQ(manager.GetColor("dungeon_main", 7, kDungeonColorIndex).snes(),
            edited_color.snes());
  EXPECT_FALSE(manager.IsColorModified("hud", 0, kDungeonColorIndex));
}

TEST_F(PaletteManagerTest,
       DungeonWriteRangesMapHudAndDungeonColorsExactlyAndCoalesce) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("hud"), 1, 32, 0x0100);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 2, 90,
                   0x0200);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager.SetColor("dungeon_main", 1, 64, SnesColor(0x001F)).ok());
  ASSERT_TRUE(manager.SetColor("hud", 0, 5, SnesColor(0x03E0)).ok());
  ASSERT_TRUE(manager.SetColor("dungeon_main", 1, 62, SnesColor(0x7C00)).ok());
  ASSERT_TRUE(manager.SetColor("hud", 0, 4, SnesColor(0x7FFF)).ok());

  const uint32_t hud_begin = GetPaletteAddress("hud", 0, 4);
  const uint32_t dungeon_begin = GetPaletteAddress("dungeon_main", 1, 62);
  const uint32_t later_dungeon_color = GetPaletteAddress("dungeon_main", 1, 64);
  std::vector<std::pair<uint32_t, uint32_t>> expected = {
      {hud_begin, hud_begin + 4},
      {dungeon_begin, dungeon_begin + 2},
      {later_dungeon_color, later_dungeon_color + 2}};
  std::sort(expected.begin(), expected.end());

  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(), expected);
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(&game_data),
                           expected);

  DungeonSaveFlagsGuard flags_guard;
  ConfigurePaletteOnlyDungeonSave();
  editor::DungeonEditorV2 dungeon_editor(&rom);
  editor::EditorDependencies dependencies;
  dependencies.rom = &rom;
  dependencies.game_data = &game_data;
  dungeon_editor.SetDependencies(dependencies);
  dungeon_editor.SetGameData(&game_data);
  EXPECT_EQ(dungeon_editor.CollectWriteRanges(), expected);
}

TEST_F(PaletteManagerTest,
       DungeonWriteRangesStayIsolatedAcrossSessionSwitches) {
  Rom first_rom;
  Rom second_rom;
  ASSERT_TRUE(first_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  ASSERT_TRUE(second_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData first_game_data(&first_rom);
  zelda3::GameData second_game_data(&second_rom);
  SeedPaletteGroup(first_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0200);
  SeedPaletteGroup(second_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0300);

  constexpr int kPaletteIndex = 1;
  constexpr int kFirstColorIndex = 62;
  constexpr int kSecondColorIndex = 66;
  const uint32_t first_address =
      GetPaletteAddress("dungeon_main", kPaletteIndex, kFirstColorIndex);
  const uint32_t second_address =
      GetPaletteAddress("dungeon_main", kPaletteIndex, kSecondColorIndex);
  const std::vector<std::pair<uint32_t, uint32_t>> first_expected = {
      {first_address, first_address + 2}};
  const std::vector<std::pair<uint32_t, uint32_t>> second_expected = {
      {second_address, second_address + 2}};

  auto& manager = PaletteManager::Get();
  manager.Initialize(&first_game_data);
  ASSERT_TRUE(manager
                  .SetColor("dungeon_main", kPaletteIndex, kFirstColorIndex,
                            SnesColor(0x1111))
                  .ok());
  manager.Initialize(&second_game_data);
  ASSERT_TRUE(manager
                  .SetColor("dungeon_main", kPaletteIndex, kSecondColorIndex,
                            SnesColor(0x2222))
                  .ok());

  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(),
                           second_expected);
  ExpectPaletteWriteRanges(
      manager.GetModifiedColorWriteRanges(&first_game_data), first_expected);
  ExpectPaletteWriteRanges(
      manager.GetModifiedColorWriteRanges(&second_game_data), second_expected);

  DungeonSaveFlagsGuard flags_guard;
  ConfigurePaletteOnlyDungeonSave();
  editor::DungeonEditorV2 first_editor(&first_rom);
  editor::DungeonEditorV2 second_editor(&second_rom);
  first_editor.SetGameData(&first_game_data);
  second_editor.SetGameData(&second_game_data);
  EXPECT_EQ(first_editor.CollectWriteRanges(), first_expected);
  EXPECT_EQ(second_editor.CollectWriteRanges(), second_expected);

  manager.ActivateSession(&first_game_data);
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(),
                           first_expected);
  ExpectPaletteWriteRanges(
      manager.GetModifiedColorWriteRanges(&second_game_data), second_expected);
  EXPECT_EQ(first_editor.CollectWriteRanges(), first_expected);
  EXPECT_EQ(second_editor.CollectWriteRanges(), second_expected);

  manager.ActivateSession(&second_game_data);
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(),
                           second_expected);
  ExpectPaletteWriteRanges(
      manager.GetModifiedColorWriteRanges(&first_game_data), first_expected);
}

TEST_F(PaletteManagerTest,
       DungeonWriteRangesOmitPalettesWhenPaletteSavingIsDisabled) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 1, 90,
                   0x0200);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 10, SnesColor(0x7C00)).ok());
  const auto ranges = manager.GetModifiedColorWriteRanges();
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  ASSERT_FALSE(ranges->empty());

  DungeonSaveFlagsGuard flags_guard;
  ConfigurePaletteOnlyDungeonSave();
  core::FeatureFlags::get().dungeon.kSavePalettes = false;
  editor::DungeonEditorV2 dungeon_editor(&rom);
  dungeon_editor.SetGameData(&game_data);
  EXPECT_TRUE(dungeon_editor.CollectWriteRanges().empty());
}

TEST_F(PaletteManagerTest,
       DungeonWriteRangesOmitPalettesManagedForDifferentRomSession) {
  Rom first_rom;
  Rom second_rom;
  ASSERT_TRUE(first_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  ASSERT_TRUE(second_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData first_game_data(&first_rom);
  zelda3::GameData second_game_data(&second_rom);
  SeedPaletteGroup(second_game_data.palette_groups.get_group("dungeon_main"), 1,
                   90, 0x0200);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&second_game_data);
  ASSERT_TRUE(manager.SetColor("dungeon_main", 0, 10, SnesColor(0x7C00)).ok());
  const auto ranges = manager.GetModifiedColorWriteRanges();
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  ASSERT_FALSE(ranges->empty());

  DungeonSaveFlagsGuard flags_guard;
  ConfigurePaletteOnlyDungeonSave();
  editor::DungeonEditorV2 dungeon_editor(&first_rom);
  dungeon_editor.SetGameData(&first_game_data);
  EXPECT_TRUE(dungeon_editor.CollectWriteRanges().empty());
}

TEST_F(PaletteManagerTest, DungeonWriteRangesAreEmptyWithoutDirtyColors) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 1, 90,
                   0x0200);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(), {});

  DungeonSaveFlagsGuard flags_guard;
  ConfigurePaletteOnlyDungeonSave();
  editor::DungeonEditorV2 dungeon_editor(&rom);
  dungeon_editor.SetGameData(&game_data);
  EXPECT_TRUE(dungeon_editor.CollectWriteRanges().empty());
}

TEST_F(PaletteManagerTest,
       DungeonRenderEditRejectsManagerBoundToDifferentRomSession) {
  Rom first_rom;
  Rom second_rom;
  ASSERT_TRUE(first_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  ASSERT_TRUE(second_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData first_game_data(&first_rom);
  zelda3::GameData second_game_data(&second_rom);
  SeedPaletteGroup(first_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0200);
  SeedPaletteGroup(second_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0300);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&first_game_data);

  gui::PaletteEditorWidget stale_widget;
  stale_widget.Initialize(&first_game_data);
  stale_widget.SetDungeonRenderPaletteMode(true);
  stale_widget.SetCurrentPaletteId(1);
  int callback_count = 0;
  stale_widget.SetOnDungeonPaletteChanged(
      [&](gui::DungeonPaletteChange) { ++callback_count; });

  constexpr int kDungeonDisplayIndex = 99;
  constexpr int kDungeonColorIndex = 62;
  const SnesColor first_original =
      first_game_data.palette_groups.dungeon_main.palette_ref(
          1)[kDungeonColorIndex];
  const SnesColor second_original =
      second_game_data.palette_groups.dungeon_main.palette_ref(
          1)[kDungeonColorIndex];

  manager.Initialize(&second_game_data);
  ASSERT_TRUE(manager.IsManaging(&second_game_data));
  ASSERT_FALSE(manager.HasUnsavedChanges());

  const absl::Status edit_status = stale_widget.ApplyDungeonRenderColorEdit(
      kDungeonDisplayIndex, SnesColor(0x7C00));
  EXPECT_EQ(edit_status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(first_game_data.palette_groups.dungeon_main
                .palette_ref(1)[kDungeonColorIndex]
                .snes(),
            first_original.snes());
  EXPECT_EQ(second_game_data.palette_groups.dungeon_main
                .palette_ref(1)[kDungeonColorIndex]
                .snes(),
            second_original.snes());
  EXPECT_EQ(callback_count, 0);
  EXPECT_FALSE(manager.HasUnsavedChanges());
}

TEST_F(PaletteManagerTest,
       DungeonPaletteSaveIgnoresChangesOwnedByDifferentRomSession) {
  Rom first_rom;
  Rom second_rom;
  ASSERT_TRUE(first_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  ASSERT_TRUE(second_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData first_game_data(&first_rom);
  zelda3::GameData second_game_data(&second_rom);
  SeedPaletteGroup(first_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0200);
  SeedPaletteGroup(second_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0300);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&second_game_data);
  constexpr int kDungeonColorIndex = 62;
  const uint32_t second_color_address =
      GetPaletteAddress("dungeon_main", 1, kDungeonColorIndex);
  ASSERT_TRUE(second_rom.ReadWord(second_color_address).ok());
  const uint16_t second_rom_color = *second_rom.ReadWord(second_color_address);
  ASSERT_TRUE(
      manager.SetColor("dungeon_main", 1, kDungeonColorIndex, SnesColor(0x7C00))
          .ok());
  ASSERT_TRUE(manager.HasUnsavedChanges());

  DungeonSaveFlagsGuard flags_guard;
  ConfigurePaletteOnlyDungeonSave();
  editor::DungeonEditorV2 dungeon_editor(&first_rom);
  editor::EditorDependencies dependencies;
  dependencies.rom = &first_rom;
  dependencies.game_data = &first_game_data;
  dungeon_editor.SetDependencies(dependencies);
  dungeon_editor.SetGameData(&first_game_data);

  const absl::Status save_status = dungeon_editor.Save();
  EXPECT_TRUE(save_status.ok()) << save_status.message();
  ASSERT_TRUE(second_rom.ReadWord(second_color_address).ok());
  EXPECT_EQ(*second_rom.ReadWord(second_color_address), second_rom_color);
  EXPECT_TRUE(manager.HasUnsavedChanges());
  EXPECT_TRUE(manager.IsColorModified("dungeon_main", 1, kDungeonColorIndex));
}

TEST_F(PaletteManagerTest,
       DungeonSaveBlocksManifestProtectedPaletteAndKeepsRetryState) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 2, 90,
                   0x0200);

  constexpr int kPaletteIndex = 1;
  constexpr int kColorIndex = 62;
  const SnesColor edited_color(0x1234);
  const uint32_t color_address =
      GetPaletteAddress("dungeon_main", kPaletteIndex, kColorIndex);
  const std::vector<std::pair<uint32_t, uint32_t>> expected_ranges = {
      {color_address, color_address + 2}};

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(
      manager.SetColor("dungeon_main", kPaletteIndex, kColorIndex, edited_color)
          .ok());

  project::YazeProject project;
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromString(ManifestProtectingPcRange(color_address,
                                                            color_address + 2))
                  .ok());
  ASSERT_TRUE(project.hack_manifest.loaded());
  ASSERT_FALSE(
      project.hack_manifest.AnalyzePcWriteRanges(expected_ranges).empty());

  DungeonSaveFlagsGuard flags_guard;
  ConfigurePaletteOnlyDungeonSave();
  editor::DungeonEditorV2 dungeon_editor(&rom);
  editor::EditorDependencies dependencies;
  dependencies.rom = &rom;
  dependencies.game_data = &game_data;
  dependencies.project = &project;
  dungeon_editor.SetDependencies(dependencies);
  dungeon_editor.SetGameData(&game_data);

  const std::vector<uint8_t> rom_before = rom.vector();
  const bool rom_dirty_before = rom.dirty();
  const absl::Status save_status = dungeon_editor.Save();

  EXPECT_EQ(save_status.code(), absl::StatusCode::kPermissionDenied)
      << save_status;
  EXPECT_EQ(rom.vector(), rom_before);
  EXPECT_EQ(rom.dirty(), rom_dirty_before);
  EXPECT_EQ(manager.GetColor("dungeon_main", kPaletteIndex, kColorIndex).snes(),
            edited_color.snes());
  EXPECT_TRUE(manager.HasUnsavedChanges(&game_data));
  EXPECT_TRUE(
      manager.IsColorModified("dungeon_main", kPaletteIndex, kColorIndex));
  EXPECT_EQ(manager.GetModifiedColorCount(&game_data), 1u);
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(&game_data),
                           expected_ranges);
}

TEST_F(PaletteManagerTest,
       DungeonSaveRoomBlocksManifestProtectedPaletteAndKeepsRetryState) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 2, 90,
                   0x0200);

  constexpr int kPaletteIndex = 1;
  constexpr int kColorIndex = 62;
  const SnesColor edited_color(0x2345);
  const uint32_t color_address =
      GetPaletteAddress("dungeon_main", kPaletteIndex, kColorIndex);
  const std::vector<std::pair<uint32_t, uint32_t>> expected_ranges = {
      {color_address, color_address + 2}};

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(
      manager.SetColor("dungeon_main", kPaletteIndex, kColorIndex, edited_color)
          .ok());

  project::YazeProject project;
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromString(ManifestProtectingPcRange(color_address,
                                                            color_address + 2))
                  .ok());
  ASSERT_TRUE(project.hack_manifest.loaded());
  ASSERT_FALSE(
      project.hack_manifest.AnalyzePcWriteRanges(expected_ranges).empty());

  DungeonSaveFlagsGuard flags_guard;
  ConfigurePaletteOnlyDungeonSave();
  editor::DungeonEditorV2 dungeon_editor(&rom);
  editor::EditorDependencies dependencies;
  dependencies.rom = &rom;
  dependencies.game_data = &game_data;
  dependencies.project = &project;
  dungeon_editor.SetDependencies(dependencies);
  dungeon_editor.SetGameData(&game_data);

  const std::vector<uint8_t> rom_before = rom.vector();
  const bool rom_dirty_before = rom.dirty();
  const absl::Status save_status = dungeon_editor.SaveRoom(0);

  EXPECT_EQ(save_status.code(), absl::StatusCode::kPermissionDenied)
      << save_status;
  EXPECT_EQ(rom.vector(), rom_before);
  EXPECT_EQ(rom.dirty(), rom_dirty_before);
  EXPECT_EQ(manager.GetColor("dungeon_main", kPaletteIndex, kColorIndex).snes(),
            edited_color.snes());
  EXPECT_TRUE(manager.HasUnsavedChanges(&game_data));
  EXPECT_TRUE(
      manager.IsColorModified("dungeon_main", kPaletteIndex, kColorIndex));
  EXPECT_EQ(manager.GetModifiedColorCount(&game_data), 1u);
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(&game_data),
                           expected_ranges);
}

TEST_F(PaletteManagerTest,
       PaletteEditorSaveBlocksManifestProtectedPaletteAndKeepsRetryState) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 2, 90,
                   0x0200);

  constexpr int kPaletteIndex = 1;
  constexpr int kColorIndex = 62;
  const SnesColor edited_color(0x3456);
  const uint32_t color_address =
      GetPaletteAddress("dungeon_main", kPaletteIndex, kColorIndex);
  const std::vector<std::pair<uint32_t, uint32_t>> expected_ranges = {
      {color_address, color_address + 2}};

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(
      manager.SetColor("dungeon_main", kPaletteIndex, kColorIndex, edited_color)
          .ok());

  project::YazeProject project;
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromString(ManifestProtectingPcRange(color_address,
                                                            color_address + 2))
                  .ok());

  editor::PaletteEditor palette_editor(&rom);
  editor::EditorDependencies dependencies;
  dependencies.rom = &rom;
  dependencies.game_data = &game_data;
  dependencies.project = &project;
  palette_editor.SetDependencies(dependencies);
  palette_editor.SetGameData(&game_data);

  const std::vector<uint8_t> rom_before = rom.vector();
  const bool rom_dirty_before = rom.dirty();
  const absl::Status save_status = palette_editor.Save();

  EXPECT_EQ(save_status.code(), absl::StatusCode::kPermissionDenied)
      << save_status;
  EXPECT_EQ(rom.vector(), rom_before);
  EXPECT_EQ(rom.dirty(), rom_dirty_before);
  EXPECT_EQ(manager.GetColor("dungeon_main", kPaletteIndex, kColorIndex).snes(),
            edited_color.snes());
  EXPECT_TRUE(manager.HasUnsavedChanges(&game_data));
  EXPECT_TRUE(
      manager.IsColorModified("dungeon_main", kPaletteIndex, kColorIndex));
  EXPECT_EQ(manager.GetModifiedColorCount(&game_data), 1u);
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(&game_data),
                           expected_ranges);
  ExpectPaletteWriteRanges(
      manager.GetModifiedGroupColorWriteRanges("dungeon_main"),
      expected_ranges);
}

TEST_F(PaletteManagerTest,
       DungeonPalettePanelSaveBlocksManifestAndKeepsRetryState) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 2, 90,
                   0x0200);

  constexpr int kPaletteIndex = 1;
  constexpr int kColorIndex = 62;
  const SnesColor edited_color(0x4567);
  const uint32_t color_address =
      GetPaletteAddress("dungeon_main", kPaletteIndex, kColorIndex);
  const std::vector<std::pair<uint32_t, uint32_t>> expected_ranges = {
      {color_address, color_address + 2}};

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(
      manager.SetColor("dungeon_main", kPaletteIndex, kColorIndex, edited_color)
          .ok());

  project::YazeProject project;
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromString(ManifestProtectingPcRange(color_address,
                                                            color_address + 2))
                  .ok());

  editor::WorkspaceWindowManager window_manager;
  window_manager.RegisterSession(0);
  window_manager.SetActiveSession(0);
  editor::PaletteEditor palette_editor(&rom);
  editor::EditorDependencies dependencies;
  dependencies.rom = &rom;
  dependencies.game_data = &game_data;
  dependencies.window_manager = &window_manager;
  palette_editor.SetDependencies(dependencies);
  palette_editor.SetGameData(&game_data);
  ASSERT_TRUE(palette_editor.Load().ok());
  auto* panel = dynamic_cast<editor::DungeonMainPalettePanel*>(
      window_manager.GetWindowContent(0, "palette.dungeon_main"));
  ASSERT_NE(panel, nullptr);

  // Panel rebinding remains ROM-owned even if a dependency caller omits the
  // optional GameData pointer.
  dependencies.game_data = nullptr;
  dependencies.project = &project;
  palette_editor.SetDependencies(dependencies);

  const std::vector<uint8_t> rom_before = rom.vector();
  const bool rom_dirty_before = rom.dirty();
  const absl::Status save_status = panel->SaveToRom();

  EXPECT_EQ(save_status.code(), absl::StatusCode::kPermissionDenied)
      << save_status;
  EXPECT_EQ(rom.vector(), rom_before);
  EXPECT_EQ(rom.dirty(), rom_dirty_before);
  EXPECT_EQ(manager.GetColor("dungeon_main", kPaletteIndex, kColorIndex).snes(),
            edited_color.snes());
  EXPECT_TRUE(manager.HasUnsavedChanges(&game_data));
  EXPECT_TRUE(
      manager.IsColorModified("dungeon_main", kPaletteIndex, kColorIndex));
  EXPECT_EQ(manager.GetModifiedColorCount(&game_data), 1u);
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(&game_data),
                           expected_ranges);
  ExpectPaletteWriteRanges(
      manager.GetModifiedGroupColorWriteRanges("dungeon_main"),
      expected_ranges);
}

TEST_F(PaletteManagerTest, SafeGroupSaveIgnoresProtectedDirtyDungeonPalette) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("ow_main"), 1, 16,
                   0x0100);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 2, 90,
                   0x0200);

  constexpr int kOverworldPaletteIndex = 0;
  constexpr int kOverworldColorIndex = 4;
  constexpr int kDungeonPaletteIndex = 1;
  constexpr int kDungeonColorIndex = 62;
  const SnesColor overworld_color(0x5678);
  const SnesColor dungeon_color(0x6789);
  const uint32_t overworld_address = GetPaletteAddress(
      "ow_main", kOverworldPaletteIndex, kOverworldColorIndex);
  const uint32_t dungeon_address = GetPaletteAddress(
      "dungeon_main", kDungeonPaletteIndex, kDungeonColorIndex);
  const std::vector<std::pair<uint32_t, uint32_t>> overworld_ranges = {
      {overworld_address, overworld_address + 2}};
  const std::vector<std::pair<uint32_t, uint32_t>> dungeon_ranges = {
      {dungeon_address, dungeon_address + 2}};

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);
  ASSERT_TRUE(manager
                  .SetColor("ow_main", kOverworldPaletteIndex,
                            kOverworldColorIndex, overworld_color)
                  .ok());
  ASSERT_TRUE(manager
                  .SetColor("dungeon_main", kDungeonPaletteIndex,
                            kDungeonColorIndex, dungeon_color)
                  .ok());
  ExpectPaletteWriteRanges(manager.GetModifiedGroupColorWriteRanges("ow_main"),
                           overworld_ranges);
  ExpectPaletteWriteRanges(
      manager.GetModifiedGroupColorWriteRanges("dungeon_main"), dungeon_ranges);

  project::YazeProject project;
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromString(ManifestProtectingPcRange(
                      dungeon_address, dungeon_address + 2))
                  .ok());
  ASSERT_FALSE(
      project.hack_manifest.AnalyzePcWriteRanges(dungeon_ranges).empty());
  EXPECT_TRUE(
      project.hack_manifest.AnalyzePcWriteRanges(overworld_ranges).empty());

  const uint16_t dungeon_rom_before = *rom.ReadWord(dungeon_address);
  editor::OverworldMainPalettePanel panel(&rom, &game_data);
  panel.SetProject(&project);

  const absl::Status save_status = panel.SaveToRom();

  EXPECT_TRUE(save_status.ok()) << save_status;
  EXPECT_EQ(*rom.ReadWord(overworld_address), overworld_color.snes());
  EXPECT_EQ(*rom.ReadWord(dungeon_address), dungeon_rom_before);
  EXPECT_FALSE(manager.IsGroupModified("ow_main"));
  EXPECT_FALSE(manager.IsColorModified("ow_main", kOverworldPaletteIndex,
                                       kOverworldColorIndex));
  EXPECT_TRUE(manager.IsGroupModified("dungeon_main"));
  EXPECT_TRUE(manager.IsColorModified("dungeon_main", kDungeonPaletteIndex,
                                      kDungeonColorIndex));
  EXPECT_EQ(manager.GetModifiedColorCount(&game_data), 1u);
  ExpectPaletteWriteRanges(manager.GetModifiedGroupColorWriteRanges("ow_main"),
                           {});
  ExpectPaletteWriteRanges(
      manager.GetModifiedGroupColorWriteRanges("dungeon_main"), dungeon_ranges);
  ExpectPaletteWriteRanges(manager.GetModifiedColorWriteRanges(&game_data),
                           dungeon_ranges);
}

TEST_F(PaletteManagerTest,
       SessionStateSurvivesSwitchesWithSaveResetAndUndoIsolation) {
  Rom first_rom;
  Rom second_rom;
  ASSERT_TRUE(first_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  ASSERT_TRUE(second_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData first_game_data(&first_rom);
  zelda3::GameData second_game_data(&second_rom);
  SeedPaletteGroup(first_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0200);
  SeedPaletteGroup(second_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0300);

  constexpr int kPaletteIndex = 1;
  constexpr int kColorIndex = 62;
  const uint32_t color_address =
      GetPaletteAddress("dungeon_main", kPaletteIndex, kColorIndex);
  const uint16_t first_original = first_game_data.palette_groups.dungeon_main
                                      .palette_ref(kPaletteIndex)[kColorIndex]
                                      .snes();
  const uint16_t second_original = second_game_data.palette_groups.dungeon_main
                                       .palette_ref(kPaletteIndex)[kColorIndex]
                                       .snes();
  const uint16_t first_rom_original = *first_rom.ReadWord(color_address);
  const uint16_t second_rom_original = *second_rom.ReadWord(color_address);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&first_game_data);
  ASSERT_TRUE(manager
                  .SetColor("dungeon_main", kPaletteIndex, kColorIndex,
                            SnesColor(0x1111))
                  .ok());
  EXPECT_TRUE(manager.HasUnsavedChanges(&first_game_data));
  EXPECT_EQ(manager.GetUndoStackSize(), 1u);

  manager.Initialize(&second_game_data);
  EXPECT_TRUE(manager.IsManaging(&second_game_data));
  EXPECT_FALSE(manager.HasUnsavedChanges());
  ASSERT_TRUE(manager
                  .SetColor("dungeon_main", kPaletteIndex, kColorIndex,
                            SnesColor(0x2222))
                  .ok());
  EXPECT_TRUE(manager.HasUnsavedChanges(&first_game_data));
  EXPECT_TRUE(manager.HasUnsavedChanges(&second_game_data));

  manager.Undo();
  EXPECT_EQ(manager.GetColor("dungeon_main", kPaletteIndex, kColorIndex).snes(),
            second_original);
  EXPECT_FALSE(manager.HasUnsavedChanges(&second_game_data));
  EXPECT_TRUE(manager.HasUnsavedChanges(&first_game_data));
  EXPECT_TRUE(manager.CanRedo());
  manager.Redo();
  EXPECT_EQ(manager.GetColor("dungeon_main", kPaletteIndex, kColorIndex).snes(),
            0x2222);

  manager.ActivateSession(&first_game_data);
  ASSERT_TRUE(manager.IsManaging(&first_game_data));
  EXPECT_EQ(manager.GetColor("dungeon_main", kPaletteIndex, kColorIndex).snes(),
            0x1111);
  EXPECT_EQ(manager.GetUndoStackSize(), 1u);
  ASSERT_TRUE(manager.ResetPalette("dungeon_main", kPaletteIndex).ok());
  EXPECT_EQ(manager.GetColor("dungeon_main", kPaletteIndex, kColorIndex).snes(),
            first_original);
  EXPECT_FALSE(manager.HasUnsavedChanges(&first_game_data));
  EXPECT_TRUE(manager.HasUnsavedChanges(&second_game_data));

  ASSERT_TRUE(manager
                  .SetColor("dungeon_main", kPaletteIndex, kColorIndex,
                            SnesColor(0x3333))
                  .ok());
  ASSERT_TRUE(manager.SaveAllToRom().ok());
  EXPECT_EQ(*first_rom.ReadWord(color_address), 0x3333);
  EXPECT_EQ(*second_rom.ReadWord(color_address), second_rom_original);
  EXPECT_FALSE(manager.HasUnsavedChanges(&first_game_data));
  EXPECT_TRUE(manager.HasUnsavedChanges(&second_game_data));

  manager.ActivateSession(&second_game_data);
  ASSERT_TRUE(manager.IsManaging(&second_game_data));
  EXPECT_EQ(manager.GetColor("dungeon_main", kPaletteIndex, kColorIndex).snes(),
            0x2222);
  ASSERT_TRUE(manager.SaveAllToRom().ok());
  EXPECT_EQ(*second_rom.ReadWord(color_address), 0x2222);
  EXPECT_NE(*first_rom.ReadWord(color_address), first_rom_original);
  EXPECT_FALSE(manager.HasUnsavedChanges(&second_game_data));
}

TEST_F(PaletteManagerTest, ReleaseSessionPreservesOtherSessionState) {
  Rom first_rom;
  Rom second_rom;
  ASSERT_TRUE(first_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  ASSERT_TRUE(second_rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData first_game_data(&first_rom);
  zelda3::GameData second_game_data(&second_rom);
  SeedPaletteGroup(first_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0200);
  SeedPaletteGroup(second_game_data.palette_groups.get_group("dungeon_main"), 2,
                   90, 0x0300);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&first_game_data);
  ASSERT_TRUE(manager.SetColor("dungeon_main", 1, 62, SnesColor(0x1111)).ok());
  manager.Initialize(&second_game_data);
  ASSERT_TRUE(manager.SetColor("dungeon_main", 1, 62, SnesColor(0x2222)).ok());

  manager.ReleaseSession(&first_game_data);
  EXPECT_FALSE(manager.HasUnsavedChanges(&first_game_data));
  EXPECT_TRUE(manager.IsManaging(&second_game_data));
  EXPECT_TRUE(manager.HasUnsavedChanges(&second_game_data));
  EXPECT_EQ(manager.GetColor("dungeon_main", 1, 62).snes(), 0x2222);
}

TEST_F(PaletteManagerTest,
       DungeonRenderEditSurvivesPaletteEditorLoadAndPersistsThroughSave) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100000, 0)).ok());
  zelda3::GameData game_data(&rom);
  SeedPaletteGroup(game_data.palette_groups.get_group("dungeon_main"), 2, 90,
                   0x0200);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);

  gui::PaletteEditorWidget widget;
  widget.Initialize(&game_data);
  widget.SetDungeonRenderPaletteMode(true);
  widget.SetCurrentPaletteId(1);

  constexpr int kDungeonDisplayIndex = 99;
  constexpr int kDungeonColorIndex = 62;
  const SnesColor edited_color(0x1234);
  const uint32_t color_address =
      GetPaletteAddress("dungeon_main", 1, kDungeonColorIndex);
  ASSERT_TRUE(rom.ReadWord(color_address - 2).ok());
  ASSERT_TRUE(rom.ReadWord(color_address + 2).ok());
  const uint16_t previous_color = *rom.ReadWord(color_address - 2);
  const uint16_t next_color = *rom.ReadWord(color_address + 2);

  ASSERT_TRUE(
      widget.ApplyDungeonRenderColorEdit(kDungeonDisplayIndex, edited_color)
          .ok());
  ASSERT_TRUE(manager.HasUnsavedChanges());
  ASSERT_TRUE(manager.IsColorModified("dungeon_main", 1, kDungeonColorIndex));

  editor::PaletteEditor palette_editor(&rom);
  palette_editor.SetGameData(&game_data);
  const absl::Status palette_load_status = palette_editor.Load();
  ASSERT_TRUE(palette_load_status.ok()) << palette_load_status.message();
  ASSERT_TRUE(manager.HasUnsavedChanges());
  ASSERT_TRUE(manager.IsColorModified("dungeon_main", 1, kDungeonColorIndex));

  DungeonSaveFlagsGuard flags_guard;
  ConfigurePaletteOnlyDungeonSave();
  auto dungeon_editor = std::make_unique<editor::DungeonEditorV2>(&rom);
  editor::EditorDependencies dependencies;
  dependencies.rom = &rom;
  dependencies.game_data = &game_data;
  dungeon_editor->SetDependencies(dependencies);
  dungeon_editor->SetGameData(&game_data);

  const absl::Status save_status = dungeon_editor->Save();
  ASSERT_TRUE(save_status.ok()) << save_status.message();

  ASSERT_TRUE(rom.ReadWord(color_address).ok());
  EXPECT_EQ(*rom.ReadWord(color_address), edited_color.snes());
  EXPECT_EQ(*rom.ReadWord(color_address - 2), previous_color);
  EXPECT_EQ(*rom.ReadWord(color_address + 2), next_color);

  PaletteGroupMap reloaded_groups;
  const absl::Status reload_status =
      LoadAllPalettes(rom.vector(), reloaded_groups);
  ASSERT_TRUE(reload_status.ok()) << reload_status.message();
  ASSERT_GT(reloaded_groups.dungeon_main.size(), 1u);
  ASSERT_GT(reloaded_groups.dungeon_main.palette_ref(1).size(),
            static_cast<size_t>(kDungeonColorIndex));
  EXPECT_EQ(
      reloaded_groups.dungeon_main.palette_ref(1)[kDungeonColorIndex].snes(),
      edited_color.snes());
  EXPECT_FALSE(manager.HasUnsavedChanges());
}

// ============================================================================
// Invalid Input Tests
// ============================================================================

TEST_F(PaletteManagerTest, SetColorInvalidGroupName) {
  auto& manager = PaletteManager::Get();

  SnesColor color(0x7FFF);
  auto status = manager.SetColor("invalid_group", 0, 0, color);

  EXPECT_FALSE(status.ok());
}

TEST_F(PaletteManagerTest, GetColorInvalidGroupName) {
  auto& manager = PaletteManager::Get();

  SnesColor color = manager.GetColor("invalid_group", 0, 0);

  // Should return default color
  auto rgb = color.rgb();
  EXPECT_FLOAT_EQ(rgb.x, 0.0f);
  EXPECT_FLOAT_EQ(rgb.y, 0.0f);
  EXPECT_FLOAT_EQ(rgb.z, 0.0f);
}

TEST_F(PaletteManagerTest, IsGroupModifiedInvalidGroupName) {
  auto& manager = PaletteManager::Get();

  EXPECT_FALSE(manager.IsGroupModified("invalid_group"));
}

TEST_F(PaletteManagerTest, BoundMainAndAnimExtensionsUndoRedoAndSaveRoundtrip) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x240000, 0)).ok());
  core::RomAddressOverrides overrides;
  overrides.addresses = {
      {core::RomAddressKey::kOverworldMainPaletteExtensionPc, 0x22F400},
      {core::RomAddressKey::kOverworldMainPaletteExtensionCount, 16},
      {core::RomAddressKey::kOverworldMainPaletteExtensionAbi, 1},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionPc, 0x22F900},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionCount, 32},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 1},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionPc, 0x22FE40},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionCount, 16},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionAbi, 1}};
  auto layout = palette_group_internal::OverworldPaletteLayout::FromOverrides(
      overrides, rom.size());
  ASSERT_TRUE(layout.ok()) << layout.status();

  zelda3::GameData game_data(&rom);
  game_data.overworld_palette_layout = *layout;
  ASSERT_TRUE(zelda3::LoadPalettes(rom, game_data).ok());
  ASSERT_EQ(game_data.palette_groups.overworld_main.size(), 22);
  ASSERT_EQ(game_data.palette_groups.overworld_animated.size(), 30);

  auto& manager = PaletteManager::Get();
  manager.Initialize(&game_data);

  ASSERT_TRUE(manager.SetColor("ow_main", 21, 34, SnesColor(0x2345)).ok());
  ASSERT_TRUE(manager.SetColor("ow_animated", 29, 6, SnesColor(0x4567)).ok());
  EXPECT_EQ(manager.GetColor("ow_main", 21, 34).snes(), 0x2345);
  EXPECT_EQ(manager.GetColor("ow_animated", 29, 6).snes(), 0x4567);

  manager.Undo();
  EXPECT_EQ(manager.GetColor("ow_animated", 29, 6).snes(), 0);
  manager.Redo();
  EXPECT_EQ(manager.GetColor("ow_animated", 29, 6).snes(), 0x4567);

  const uint32_t expected_main_pc = 0x22F400 + 15 * 70 + 68;
  const uint32_t expected_anim_pc = 0x22FE40 + 15 * 14 + 12;
  ExpectPaletteWriteRanges(manager.GetModifiedGroupColorWriteRanges("ow_main"),
                           {{expected_main_pc, expected_main_pc + 2}});
  ExpectPaletteWriteRanges(
      manager.GetModifiedGroupColorWriteRanges("ow_animated"),
      {{expected_anim_pc, expected_anim_pc + 2}});

  const auto before = rom.vector();
  ASSERT_TRUE(manager.SaveAllToRom().ok());
  auto expected = before;
  expected[expected_main_pc] = 0x45;
  expected[expected_main_pc + 1] = 0x23;
  expected[expected_anim_pc] = 0x67;
  expected[expected_anim_pc + 1] = 0x45;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_FALSE(manager.IsGroupModified("ow_main"));
  EXPECT_FALSE(manager.IsGroupModified("ow_animated"));
}

}  // namespace
}  // namespace gfx
}  // namespace yaze
