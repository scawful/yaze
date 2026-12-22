#include "app/editor/dungeon/dungeon_editor_v2.h"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/dungeon/d4_water_overlay.h"
#include "app/editor/dungeon/dungeon_bring_in.h"
#include "app/editor/dungeon/dungeon_exchange_routes.h"
#include "app/editor/dungeon/dungeon_room_transfer.h"
#include "app/editor/dungeon/workspace/room_matrix_content.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_id_registry.h"
#include "core/features.h"
#include "core/project.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "unit/editor/room_matrix_content_test_peer.h"
#include "zelda3/dungeon/dungeon_block_codec.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/object_dimensions.h"
#include "zelda3/dungeon/pit_damage_table.h"
#include "zelda3/dungeon/water_fill_zone.h"
#include "zelda3/game_data.h"

namespace yaze::editor {

class DungeonRoomTransferTestPeer {
 public:
  static DungeonCanvasViewer* Viewer(DungeonEditorV2& editor, int room_id) {
    editor.current_room_id_ = room_id;
    auto* viewer = editor.GetViewerForRoom(room_id);
    viewer->RefreshRomBackedState(editor.rom_, nullptr, &editor.rooms_,
                                  room_id);
    return viewer;
  }
  static DungeonCanvasViewer* SecondView(DungeonEditorV2& editor,
                                         bool workbench) {
    // A comparison pane is intentionally always read-only and must not block.
    editor.GetWorkbenchCompareViewer(1)->RefreshRomBackedState(
        editor.rom_, nullptr, &editor.rooms_, 1);
    auto* viewer = workbench ? editor.GetWorkbenchViewer()
                             : editor.GetStandaloneViewerForRoom(1);
    viewer->RefreshRomBackedState(editor.rom_, nullptr, &editor.rooms_, 1);
    return viewer;
  }
  static void ReloadWaterFillZones(DungeonEditorV2& editor) {
    editor.ReloadWaterFillZones();
  }
};

namespace {
constexpr int kChestPc = 0x110000;
constexpr int kHeaderTablePc = 0x0F6000;
constexpr int kHeaderPc = 0x114000;
constexpr int kObjectTablePc = 0x0F8000;
constexpr int kObjectPc = 0x100000;
constexpr int kSpriteTablePc = 0x04D000;
constexpr int kSpritePc = 0x04D900;
constexpr int kPotPc = 0x008000;
constexpr int kPitPc = 0x116000;
constexpr int kBlocksPc = 0x115000;

void WritePointer(Rom& rom, int address, int destination) {
  const auto snes = PcToSnes(destination);
  for (int byte = 0; byte < 3; ++byte) {
    rom.mutable_data()[address + byte] = (snes >> (8 * byte)) & 0xFF;
  }
}

auto DirtyFields(const zelda3::Room& room) {
  const auto dirty = room.CaptureSaveDirtySnapshot();
  return std::tuple{
      dirty.header,    dirty.object_stream, dirty.object_stream_header,
      dirty.sprites,   dirty.chests,        dirty.pot_items,
      dirty.torches,   dirty.blocks,        dirty.custom_collision,
      dirty.water_fill};
}

// Global block slots are assigned when saving a newly copied block. They are
// provenance, not a physical property expected to match the source room.
DungeonRoomDocument WithoutBlockSlots(DungeonRoomDocument document) {
  for (auto& object : document.contents.objects) {
    object.set_block_load_order(zelda3::RoomObject::kBlockLoadOrderNew);
  }
  return document;
}

class DungeonRoomTransferLifecycleTest : public ::testing::TestWithParam<bool> {
 protected:
  void SetUp() override {
    previous_context_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    previous_flags_ = core::FeatureFlags::get().dungeon;
    auto& flags = core::FeatureFlags::get().dungeon;
    flags.kUseWorkbench = GetParam();
    flags.kSaveObjects = flags.kSaveRoomHeaders = flags.kSaveSprites = true;
    flags.kSaveChests = flags.kSavePotItems = true;
    flags.kSaveTorches = flags.kSaveBlocks = true;
    flags.kSavePits = flags.kSaveCollision = flags.kSaveWaterFillZones = false;
    flags.kSaveEntrances = flags.kSavePalettes = false;
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    ASSERT_TRUE(
        rom_.WriteWord(SnesToPc(zelda3::kRoomLayoutPointers.front()), 0xFFFF)
            .ok());
    WritePointer(rom_, zelda3::kPitPointer, kPitPc);
    rom_.mutable_data()[zelda3::kPitCount - 1] = 0xA2;
    rom_.mutable_data()[zelda3::kPitCount] = 0;
    rom_.mutable_data()[zelda3::kPitCount + 1] = 0x00;
    rom_.mutable_data()[zelda3::kPitCount + 2] = 0xA5;
    rom_.mutable_data()[zelda3::kPitCount + 3] = 0xA0;
    rom_.mutable_data()[zelda3::kPitPointer - 1] = 0xDF;
    ASSERT_TRUE(rom_.WriteWord(kPitPc, 2).ok());
    WritePointer(rom_, zelda3::kChestsDataPointer1, kChestPc);
    ASSERT_TRUE(rom_.WriteWord(zelda3::kChestsLengthPointer, 9).ok());
    ASSERT_TRUE(
        rom_.WriteVector(kChestPc, {0, 0, 0xF1, 1, 0, 0x24, 2, 0, 9}).ok());
    WritePointer(rom_, zelda3::kRoomHeaderPointer, kHeaderTablePc);
    rom_.mutable_data()[zelda3::kRoomHeaderPointerBank] =
        (PcToSnes(kHeaderPc) >> 16) & 0xFF;
    WritePointer(rom_, zelda3::kRoomObjectPointer, kObjectTablePc);
    ASSERT_TRUE(rom_.WriteWord(zelda3::kRoomsSpritePointer,
                               PcToSnes(kSpriteTablePc) & 0xFFFF)
                    .ok());
    for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
      const int stream = std::min(id, 3);
      WritePointer(rom_, kObjectTablePc + id * 3, kObjectPc + stream * 0x100);
      ASSERT_TRUE(rom_.WriteWord(kSpriteTablePc + id * 2,
                                 PcToSnes(kSpritePc + stream * 0x100) & 0xFFFF)
                      .ok());
      ASSERT_TRUE(rom_.WriteWord(zelda3::kRoomItemsPointers + id * 2,
                                 PcToSnes(kPotPc + stream * 0x40) & 0xFFFF)
                      .ok());
      ASSERT_TRUE(rom_.WriteWord(kHeaderTablePc + id * 2,
                                 PcToSnes(kHeaderPc + stream * 0x20) & 0xFFFF)
                      .ok());
    }
    for (int id = 0; id < 4; ++id) {
      ASSERT_TRUE(rom_.WriteVector(kObjectPc + id * 0x100,
                                   {0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF,
                                    0xFF, 0xFF})
                      .ok());
      ASSERT_TRUE(rom_.WriteVector(kSpritePc + id * 0x100,
                                   {static_cast<uint8_t>(0x40 + id), 0xFF})
                      .ok());
      ASSERT_TRUE(rom_.WriteWord(kPotPc + id * 0x40, 0xFFFF).ok());
    }
    const std::array<int, 4> block_operands{
        zelda3::kBlocksPointer1, zelda3::kBlocksPointer2,
        zelda3::kBlocksPointer3, zelda3::kBlocksPointer4};
    for (size_t i = 0; i < block_operands.size(); ++i) {
      const int operand = block_operands[i];
      rom_.mutable_data()[operand - 1] = 0xBF;
      WritePointer(rom_, operand, kBlocksPc + i * 0x80);
      rom_.mutable_data()[operand + 3] = 0x9D;
    }
    // These unowned header bits and the destination's sprite sort byte must
    // survive replacement and persistence, rather than following the source.
    rom_.mutable_data()[kHeaderPc + 0x20] = 0x02;
    rom_.mutable_data()[kHeaderPc + 0x20 + 8] = 0xFC;
    editor_ = std::make_unique<DungeonEditorV2>(&rom_);
    for (int id = 0; id < 3; ++id) {
      auto& room = editor_->rooms()[id];
      room = zelda3::LoadRoomFromRom(&rom_, id);
      room.LoadSprites();
      ASSERT_TRUE(room.AreBlocksLoaded());
      ASSERT_TRUE(room.AreTorchesLoaded());
      ASSERT_TRUE(room.ArePotItemsLoaded());
      ASSERT_TRUE(room.AreSpritesLoaded());
      zelda3::RoomObject chest(0xF99, 12 + id, 12,
                               zelda3::CanonicalRoomObjectSize(0xF99, 0), 1);
      chest.set_options(zelda3::ObjectOption::Chest);
      room.SetTileObjects({zelda3::RoomObject(1 + id, 8 + id, 8, 0, 0), chest});
      zelda3::RoomObject torch(0x150, 20 + id * 2, 20, 0, 1);
      torch.set_options(zelda3::ObjectOption::Torch);
      torch.lit_ = true;
      torch.set_torch_reserved_bit(1);
      room.AddTileObject(torch);
      zelda3::RoomObject block(0xE00, 30 + id, 30, 0, 0);
      block.set_options(zelda3::ObjectOption::Block);
      block.set_block_behavior_layer(1);
      room.AddTileObject(block);
      room.GetDoors().push_back(zelda3::Room::Door::FromRomBytes(
          static_cast<uint8_t>(0x63 + id * 0x10), 0));
      room.GetSprites().emplace_back(9 + id, 6 + id, 8, 3, 1);
      room.GetSprites().back().set_key_drop(2);
      room.MarkSpritesDirty();
      room.GetPotItems().push_back({static_cast<uint16_t>(0x0A20 + id * 4),
                                    static_cast<uint8_t>(6 + id)});
      room.MarkPotItemsDirty();
      room.set_floor1(3 + id);
      room.SetMessageId(0x20 + id);
      room.SetHolewarp(0x40 + id);
      room.SetStaircaseRoom(1, 0x50 + id);
      room.SetStaircasePlane(1, id);
    }
    for (int id = 0; id < 3; ++id) {
      const auto status = editor_->SaveRoom(id);
      ASSERT_TRUE(status.ok()) << status;
    }
    for (int id = 0; id < 3; ++id) {
      auto& room = editor_->rooms()[id];
      room = zelda3::LoadRoomFromRom(&rom_, id);
      room.LoadSprites();
      room.ClearSaveDirtyState();
    }
    viewer_ = DungeonRoomTransferTestPeer::Viewer(*editor_, 1);
  }

  void TearDown() override {
    editor_.reset();
    gfx::Arena::Get().ClearTextureQueue();
    core::FeatureFlags::get().dungeon = previous_flags_;
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_context_);
  }

  zelda3::Room& Source() { return editor_->rooms()[0]; }
  zelda3::Room& Target() { return editor_->rooms()[1]; }
  size_t UndoDepth() const { return editor_->undo_manager().UndoStackSize(); }
  size_t RedoDepth() const { return editor_->undo_manager().RedoStackSize(); }
  absl::StatusOr<DungeonRoomTransferPlan> Preview(
      DungeonRoomTransferOptions options = {}) {
    return editor_->PreviewRoomTransfer(1, 0, {}, options);
  }
  void ExpectDocument(const zelda3::Room& room,
                      const DungeonRoomDocument& expected,
                      bool ignore_block_slots = false) {
    const auto actual = CaptureDungeonRoomDocument(room);
    EXPECT_TRUE(ignore_block_slots
                    ? SameDungeonRoomDocument(WithoutBlockSlots(actual),
                                              WithoutBlockSlots(expected))
                    : SameDungeonRoomDocument(actual, expected));
  }
  void ExpectRejectedWithoutChanges(const std::function<absl::Status()>& edit) {
    const auto source = CaptureDungeonRoomDocument(Source());
    const auto target = CaptureDungeonRoomDocument(Target());
    const auto source_dirty = DirtyFields(Source());
    const auto target_dirty = DirtyFields(Target());
    const auto bytes = rom_.vector();
    const auto undo = UndoDepth();
    const auto redo = RedoDepth();
    const auto selection =
        viewer_->object_interaction().GetSelectedObjectIndices();
    EXPECT_FALSE(edit().ok());
    ExpectDocument(Source(), source);
    ExpectDocument(Target(), target);
    EXPECT_EQ(DirtyFields(Source()), source_dirty);
    EXPECT_EQ(DirtyFields(Target()), target_dirty);
    EXPECT_EQ(rom_.vector(), bytes);
    EXPECT_EQ(UndoDepth(), undo);
    EXPECT_EQ(RedoDepth(), redo);
    EXPECT_EQ(viewer_->object_interaction().GetSelectedObjectIndices(),
              selection);
  }

  void CheckAutoChain(int via, bool return_to_middle);

  Rom rom_;
  std::unique_ptr<zelda3::GameData> pit_game_;
  std::unique_ptr<DungeonEditorV2> editor_;
  DungeonCanvasViewer* viewer_ = nullptr;
  decltype(core::FeatureFlags::get().dungeon) previous_flags_{};
  ImGuiContext* previous_context_ = nullptr;
  ImGuiContext* context_ = nullptr;
};

TEST_P(DungeonRoomTransferLifecycleTest,
       ExportAndDetachedPreviewPreserveLiveRoomsRomDirtyStateAndHistory) {
  const auto source = CaptureDungeonRoomDocument(Source());
  const auto target = CaptureDungeonRoomDocument(Target());
  const auto bytes = rom_.vector();
  const auto exported = editor_->ExportRoomDocument(0);
  ASSERT_TRUE(exported.ok()) << exported.status();
  const auto parsed = ParseDungeonRoomDocument(*exported);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_TRUE(SameDungeonRoomDocument(*parsed, WithoutBlockSlots(source)));
  const auto clone = Preview();
  ASSERT_TRUE(clone.ok()) << clone.status();
  const auto imported = editor_->PreviewRoomTransfer(1, -1, *exported, {});
  ASSERT_TRUE(imported.ok()) << imported.status();
  EXPECT_TRUE(SameDungeonRoomDocument(clone->after, imported->after));
  EXPECT_TRUE(clone->changed());
  ExpectDocument(Source(), source);
  ExpectDocument(Target(), target);
  EXPECT_FALSE(Source().HasUnsavedChanges());
  EXPECT_FALSE(Target().HasUnsavedChanges());
  EXPECT_EQ(rom_.vector(), bytes);
  EXPECT_EQ(UndoDepth(), 0u);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       OracleSizedLegacyCountsExportAndPreviewUnrelatedDomains) {
  for (const auto [object_count, chest_count] :
       {std::pair{463u, 0u}, std::pair{425u, 0u}, std::pair{0u, 21u},
        std::pair{0u, 23u}}) {
    SCOPED_TRACE(object_count);
    SCOPED_TRACE(chest_count);
    Source().SetTileObjects(std::vector<zelda3::RoomObject>(
        object_count, zelda3::RoomObject(0x21, 8, 8, 0, 0)));
    Source().GetChests().assign(chest_count, {0x24, false});
    Source().ClearSaveDirtyState();
    const auto source = CaptureDungeonRoomDocument(Source());
    const auto target = CaptureDungeonRoomDocument(Target());
    const auto bytes = rom_.vector();
    const auto exported = editor_->ExportRoomDocument(0);
    ASSERT_TRUE(exported.ok()) << exported.status();
    const auto parsed = ParseDungeonRoomDocument(*exported);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_EQ(parsed->contents.objects.size(), object_count);
    EXPECT_EQ(parsed->contents.chests.size(), chest_count);
    EXPECT_TRUE(SameDungeonRoomDocument(source, *parsed));

    const auto clone = Preview({kTransferSprites});
    ASSERT_TRUE(clone.ok()) << clone.status();
    const auto imported =
        editor_->PreviewRoomTransfer(1, -1, *exported, {kTransferSprites});
    ASSERT_TRUE(imported.ok()) << imported.status();
    EXPECT_TRUE(SameDungeonRoomDocument(clone->after, imported->after));
    ExpectRejectedWithoutChanges(
        [&] { return Preview({kTransferObjects}).status(); });
    ExpectDocument(Source(), source);
    ExpectDocument(Target(), target);
    EXPECT_FALSE(Source().HasUnsavedChanges());
    EXPECT_FALSE(Target().HasUnsavedChanges());
    EXPECT_EQ(rom_.vector(), bytes);
    EXPECT_EQ(UndoDepth(), 0u);
  }
}

TEST_P(DungeonRoomTransferLifecycleTest,
       ExactLegacyImportPreservesBlockSlotsDirtyStateAndHistory) {
  auto objects = Target().GetTileObjects();
  objects.resize(425, zelda3::RoomObject(0x21, 8, 8, 0, 0));
  Target().SetTileObjects(objects);
  Target().GetChests().assign(23, {0x24, false});
  Target().ClearSaveDirtyState();
  const auto target = CaptureDungeonRoomDocument(Target());
  ASSERT_GE(target.contents.objects[3].block_load_order(), 0);
  const auto bytes = rom_.vector();
  const auto exported = editor_->ExportRoomDocument(1);
  ASSERT_TRUE(exported.ok()) << exported.status();
  const auto plan =
      editor_->PreviewRoomTransfer(1, -1, *exported, {kTransferAll, true});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_FALSE(plan->changed());
  EXPECT_TRUE(SameDungeonRoomDocument(target, plan->after));
  ASSERT_TRUE(editor_->ApplyRoomTransfer(*plan).ok());
  ExpectDocument(Target(), target);
  EXPECT_FALSE(Target().HasUnsavedChanges());
  EXPECT_EQ(rom_.vector(), bytes);
  EXPECT_EQ(UndoDepth(), 0u);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       CoreCloneIsOneUndoActionPreservingSourceAndTargetSelection) {
  const auto source = CaptureDungeonRoomDocument(Source());
  const auto target = CaptureDungeonRoomDocument(Target());
  viewer_->object_interaction().SetSelectedObjects({0, 1});
  const auto plan = Preview();
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(editor_->ApplyRoomTransfer(*plan).ok());
  ExpectDocument(Target(), plan->after);
  EXPECT_EQ(UndoDepth(), 1u);
  ExpectDocument(Source(), source);
  EXPECT_FALSE(Source().HasUnsavedChanges());
  EXPECT_EQ(Target().holewarp(), target.metadata.holewarp);
  EXPECT_EQ(Target().staircase_room(1), target.metadata.staircase_rooms[1]);
  ASSERT_TRUE(editor_->Undo().ok());
  ExpectDocument(Target(), target);
  EXPECT_EQ(viewer_->object_interaction().GetSelectedObjectIndices(),
            (std::vector<size_t>{0, 1}));
  ASSERT_TRUE(editor_->Redo().ok());
  ExpectDocument(Target(), plan->after);
  ExpectDocument(Source(), source);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       PartialTransferPreservesUnknownExcludedDataAndProjectOverlays) {
  Target().GetDoors()[0] = zelda3::Room::Door::FromRomBytes(0xFC, 0xFE);
  Target().GetChests()[0].id = 0xE7;
  Target().custom_collision().has_data = true;
  Target().custom_collision().tiles[65] = 0xFC;
  Target().SetWaterFillTile(2, 3, true);
  Target().set_water_fill_sram_bit_mask(0x20);
  Target().ClearSaveDirtyState();
  Target().ClearWaterFillDirty();
  const auto before = CaptureDungeonRoomDocument(Target());
  const auto plan = Preview({kTransferSprites});
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(editor_->ApplyRoomTransfer(*plan).ok());
  auto expected = before;
  expected.contents.sprites =
      CaptureDungeonRoomDocument(Source()).contents.sprites;
  ExpectDocument(Target(), expected);
  EXPECT_TRUE(Target().sprites_dirty());
  EXPECT_FALSE(Target().object_stream_dirty());
  EXPECT_FALSE(Target().chests_dirty());
  EXPECT_FALSE(Target().water_fill_dirty());
  ASSERT_TRUE(editor_->Undo().ok());
  ExpectDocument(Target(), before);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       NoopImportPreservesExistingRedoHistory) {
  const auto changed = Preview({kTransferDoors});
  ASSERT_TRUE(changed.ok()) << changed.status();
  ASSERT_TRUE(editor_->ApplyRoomTransfer(*changed).ok());
  ASSERT_TRUE(editor_->Undo().ok());
  const auto exported = editor_->ExportRoomDocument(1);
  ASSERT_TRUE(exported.ok()) << exported.status();
  const auto noop =
      editor_->PreviewRoomTransfer(1, -1, *exported, {kTransferDoors});
  ASSERT_TRUE(noop.ok()) << noop.status();
  ASSERT_FALSE(noop->changed());
  const auto dirty = DirtyFields(Target());
  ASSERT_TRUE(editor_->ApplyRoomTransfer(*noop).ok());
  EXPECT_EQ(UndoDepth(), 0u);
  EXPECT_EQ(RedoDepth(), 1u);
  EXPECT_EQ(DirtyFields(Target()), dirty);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(Target().GetDoors()[0].EncodeBytes(),
            Source().GetDoors()[0].EncodeBytes());
}

TEST_P(DungeonRoomTransferLifecycleTest,
       StaleSourceAndTargetRejectWithoutChangingEitherRoom) {
  const auto plan = Preview();
  ASSERT_TRUE(plan.ok()) << plan.status();
  Source().GetTileObjects()[0].x_ += 1;
  ExpectRejectedWithoutChanges(
      [&] { return editor_->ApplyRoomTransfer(*plan); });
  Source().GetTileObjects()[0].x_ -= 1;
  Target().GetSprites()[0].set_layer(0);
  ExpectRejectedWithoutChanges(
      [&] { return editor_->ApplyRoomTransfer(*plan); });
}

TEST_P(DungeonRoomTransferLifecycleTest,
       ForeignRomAndForeignUndoTargetRejectBeforePublication) {
  const auto plan = Preview();
  ASSERT_TRUE(plan.ok()) << plan.status();
  Rom foreign;
  ASSERT_TRUE(foreign.LoadFromData(rom_.vector()).ok());
  auto foreign_plan = *plan;
  foreign_plan.rom = &foreign;
  ExpectRejectedWithoutChanges(
      [&] { return editor_->ApplyRoomTransfer(foreign_plan); });
  ASSERT_TRUE(editor_->ApplyRoomTransfer(*plan).ok());
  Target().SetRom(&foreign);
  ExpectRejectedWithoutChanges([&] { return editor_->Undo(); });
  Target().SetRom(&rom_);
  ASSERT_TRUE(editor_->Undo().ok());
}

TEST_P(DungeonRoomTransferLifecycleTest, ChangedDomainsMustHaveSavingEnabled) {
  auto& flags = core::FeatureFlags::get().dungeon;
  for (bool* enabled :
       {&flags.kSaveSprites, &flags.kSaveTorches, &flags.kSaveBlocks}) {
    *enabled = false;
    ExpectRejectedWithoutChanges([&] { return Preview().status(); });
    *enabled = true;
  }
  EXPECT_EQ(UndoDepth(), 0u);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       ScratchSaveRejectsActualStreamGrowthBeyondPhysicalCapacity) {
  for (int i = 0; i < 100; ++i) {
    Source().AddTileObject(zelda3::RoomObject(1, i % 32, i / 32, 0, 0));
  }
  const auto plan = Preview({kTransferObjects});
  EXPECT_FALSE(plan.ok());
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kResourceExhausted);
  ExpectRejectedWithoutChanges(
      [&] { return Preview({kTransferObjects}).status(); });
}

TEST_P(DungeonRoomTransferLifecycleTest,
       VanillaBlockGrowthCannotOverwriteTorchesDuringPreview) {
  constexpr int native_blocks = 0x271DE;
  const std::array<int, 4> operands{
      zelda3::kBlocksPointer1, zelda3::kBlocksPointer2, zelda3::kBlocksPointer3,
      zelda3::kBlocksPointer4};
  for (size_t page = 0; page < operands.size(); ++page)
    WritePointer(rom_, operands[page], native_blocks + page * 0x80);
  ASSERT_TRUE(rom_.WriteWord(zelda3::kBlocksLength, 99 * 4).ok());
  for (int slot = 0; slot < 99; ++slot) {
    const uint16_t room = slot < 5 ? 0 : slot < 9 ? 1 : 2;
    const auto encoded = zelda3::EncodePushableBlockEntry(
        {room, static_cast<uint8_t>(slot % 32), 10, 0, 0});
    ASSERT_TRUE(
        rom_.WriteVector(native_blocks + slot * 4,
                         {encoded.b1, encoded.b2, encoded.b3, encoded.b4})
            .ok());
  }
  for (int id = 0; id < 3; ++id) {
    editor_->rooms()[id] = zelda3::LoadRoomFromRom(&rom_, id);
    editor_->rooms()[id].LoadSprites();
  }
  const auto rejected = Preview({kTransferObjects});
  ASSERT_FALSE(rejected.ok());
  EXPECT_NE(std::string(rejected.status().message()).find("torch"),
            std::string::npos)
      << rejected.status();
  ExpectRejectedWithoutChanges(
      [&] { return Preview({kTransferObjects}).status(); });
}

TEST_P(DungeonRoomTransferLifecycleTest,
       ProtectedDestinationRejectsDetachedSaveWithoutWritingLiveRom) {
  project::YazeProject project;
  ASSERT_TRUE(project.hack_manifest
                  .LoadFromString(R"json({
    "manifest_version": 3,
    "protected_regions": {"total_hooks": 1, "regions": [{
      "start": "0x208100", "end": "0x208200", "size": 256,
      "hook_count": 1, "module": "TransferDestinationGuard"
    }]}
  })json")
                  .ok());
  project.rom_metadata.write_policy = project::RomWritePolicy::kBlock;
  EditorDependencies dependencies;
  dependencies.rom = &rom_;
  dependencies.project = &project;
  editor_->SetDependencies(dependencies);
  ExpectRejectedWithoutChanges([&] { return Preview().status(); });
  dependencies.project = nullptr;
  editor_->SetDependencies(dependencies);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MetadataReplacementRejectsExactAndPartialHeaderAliases) {
  Source().SetPalette(2);
  for (const int overlap : {0, 7}) {
    SCOPED_TRACE(overlap);
    ASSERT_TRUE(rom_.WriteWord(kHeaderTablePc + 2 * 2,
                               PcToSnes(kHeaderPc + 0x20 + overlap) & 0xFFFF)
                    .ok());
    const auto plan = Preview({kTransferMetadata});
    ASSERT_FALSE(plan.ok());
    EXPECT_EQ(plan.status().code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_NE(std::string(plan.status().message()).find("header overlaps"),
              std::string::npos);
    EXPECT_TRUE(plan.status().GetPayload(kRoomTransferSharedHeaderPayload));
    ExpectRejectedWithoutChanges(
        [&] { return Preview({kTransferMetadata}).status(); });
    const auto contents_only = Preview({kTransferCore & ~kTransferMetadata});
    ASSERT_TRUE(contents_only.ok()) << contents_only.status();
    EXPECT_EQ(contents_only->after.metadata, contents_only->before.metadata);
  }
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MalformedHeaderTableDoesNotOfferSharedHeaderRecovery) {
  Source().SetPalette(2);
  rom_.mutable_data()[zelda3::kRoomHeaderPointer + 1] = 0x00;
  const auto plan = Preview({kTransferMetadata});
  ASSERT_FALSE(plan.ok());
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(
      plan.status().GetPayload(kRoomTransferSharedHeaderPayload).has_value());
  ExpectRejectedWithoutChanges(
      [&] { return Preview({kTransferMetadata}).status(); });
}

TEST_P(DungeonRoomTransferLifecycleTest,
       GlobalChestCapacityIncludesUnopenedRoomsBeforeClone) {
  for (int index = 3; index < zelda3::kChestTableCapacityRecords; ++index) {
    ASSERT_TRUE(rom_.WriteVector(kChestPc + index * 3, {0x50, 0, 0xF0}).ok());
  }
  ASSERT_TRUE(rom_.WriteWord(zelda3::kChestsLengthPointer,
                             zelda3::kChestTableCapacityBytes)
                  .ok());
  zelda3::RoomObject chest(0xF99, 16, 16,
                           zelda3::CanonicalRoomObjectSize(0xF99, 0), 1);
  chest.set_options(zelda3::ObjectOption::Chest);
  Source().AddTileObject(chest);
  Source().GetChests().push_back({0xFA, false});
  Source().MarkChestsDirty();
  ExpectRejectedWithoutChanges(
      [&] { return Preview({kTransferObjects}).status(); });
}

TEST_P(DungeonRoomTransferLifecycleTest,
       LazyPotExportAcceptsTerminatorSharedWithEmptyRoom) {
  Source() = zelda3::LoadRoomHeaderFromRom(&rom_, 0);
  ASSERT_TRUE(
      rom_.WriteVector(kPotPc, {0xCC, 0x13, 0x0A, 0x60, 0x26, 0x0B, 0xFF, 0xFF})
          .ok());
  ASSERT_TRUE(rom_.WriteWord(zelda3::kRoomItemsPointers + 8 * 2,
                             PcToSnes(kPotPc + 6) & 0xFFFF)
                  .ok());
  const auto before = rom_.vector();
  const auto exported = editor_->ExportRoomDocument(0);
  ASSERT_TRUE(exported.ok()) << exported.status();
  const auto document = ParseDungeonRoomDocument(*exported);
  ASSERT_TRUE(document.ok()) << document.status();
  ASSERT_EQ(document->contents.items.size(), 2u);
  EXPECT_EQ(document->contents.items[1].position, 0x2660);
  const auto preview = Preview({kTransferItems});
  ASSERT_TRUE(preview.ok()) << preview.status();
  EXPECT_EQ(rom_.vector(), before);
  EXPECT_EQ(UndoDepth(), 0u);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MalformedLazySpriteAndPotStreamsCannotBecomeEmptyCloneSources) {
  Source() = zelda3::LoadRoomHeaderFromRom(&rom_, 0);
  ASSERT_TRUE(rom_.WriteWord(kSpriteTablePc, 0).ok());
  ExpectRejectedWithoutChanges([&] { return Preview().status(); });
  EXPECT_FALSE(Source().AreSpritesLoaded());
  ASSERT_TRUE(
      rom_.WriteWord(kSpriteTablePc, PcToSnes(kSpritePc) & 0xFFFF).ok());
  ASSERT_TRUE(rom_.WriteWord(zelda3::kRoomItemsPointers, 0).ok());
  ExpectRejectedWithoutChanges([&] { return Preview().status(); });
  EXPECT_FALSE(Source().ArePotItemsLoaded());
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MalformedLazyTorchTablesCannotBecomeIncompleteCloneSources) {
  struct TorchCase {
    const char* name;
    uint16_t length;
    std::vector<uint8_t> bytes;
  };
  const std::array<TorchCase, 4> cases = {{
      {"odd length", 3, {0, 0, 0}},
      {"length exceeds capacity", 0x122, {}},
      {"missing segment terminator", 4, {0, 0, 0x14, 0x05}},
      {"duplicate source segments",
       12,
       {0, 0, 0x14, 0x05, 0xFF, 0xFF, 0, 0, 0x16, 0x05, 0xFF, 0xFF}},
  }};
  for (const auto& test : cases) {
    SCOPED_TRACE(test.name);
    Source() = zelda3::LoadRoomHeaderFromRom(&rom_, 0);
    ASSERT_FALSE(Source().AreTorchesLoaded());
    ASSERT_TRUE(
        rom_.WriteWord(zelda3::kTorchesLengthPointer, test.length).ok());
    if (!test.bytes.empty()) {
      ASSERT_TRUE(rom_.WriteVector(zelda3::kTorchData, test.bytes).ok());
    }
    const auto plan = Preview();
    ASSERT_FALSE(plan.ok());
    EXPECT_EQ(plan.status().code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_NE(std::string(plan.status().message()).find("Torch"),
              std::string::npos);
    ExpectRejectedWithoutChanges([&] { return Preview().status(); });
    EXPECT_FALSE(Source().AreTorchesLoaded());
  }
}

TEST_P(DungeonRoomTransferLifecycleTest,
       DirtyUnloadedSpecialTablesAreNotDiscardedDuringHydration) {
  Source() = zelda3::LoadRoomHeaderFromRom(&rom_, 0);
  Source().MarkTorchesDirty();
  ExpectRejectedWithoutChanges([&] { return Preview().status(); });
  EXPECT_FALSE(Source().AreTorchesLoaded());
  Source().ClearTorchesDirty();
  Source().MarkBlocksDirty();
  ExpectRejectedWithoutChanges([&] { return Preview().status(); });
  EXPECT_FALSE(Source().AreBlocksLoaded());
}

TEST_P(DungeonRoomTransferLifecycleTest,
       SelectSluiceLeavesPaintAndMovesOnlyStar) {
  constexpr int id = 0x38;
  // The generic fixture aliases all streams above room 2. Give the aqueduct
  // its own bounded stream and leave the following room as a dry control.
  for (int i : {0, 1}) {
    const int pc = kObjectPc + (4 + i) * 0x100;
    WritePointer(rom_, kObjectTablePc + (id + i) * 3, pc);
    ASSERT_TRUE(rom_.WriteVector(pc, {0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF,
                                      0xFF, 0xFF})
                    .ok());
  }
  auto& room = editor_->rooms()[id];
  room = zelda3::LoadRoomFromRom(&rom_, id);
  room.LoadSprites();
  room.SetTileObjects({zelda3::RoomObject(1, 8, 8, 0, 0),
                       zelda3::RoomObject(0x11F, 51, 47, 0, 0)});
  viewer_ = DungeonRoomTransferTestPeer::Viewer(*editor_, id);
  project::YazeProject oracle;
  ASSERT_TRUE(
      oracle.hack_manifest
          .LoadFromString(R"({"version":1,"hack_name":"Oracle of Secrets"})")
          .ok());
  ASSERT_TRUE(oracle.IsOracleCompatible());
  viewer_->SetProject(&oracle);
  auto& widgets = gui::WidgetIdRegistry::Instance();
  absl::Cleanup clear = [&] {
    viewer_->SetProject(nullptr);
    widgets.Clear();
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1512, 982);
  io.DeltaTime = 1.0f / 60.0f;
  io.ConfigInputTrickleEventQueue = false;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  auto frame = [&] {
    widgets.Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({20, 20});
    ImGui::SetNextWindowSize({430, 800});
    ImGui::Begin("Water controls", nullptr, ImGuiWindowFlags_NoSavedSettings);
    DrawWaterPreviewControls(*viewer_);
    ImGui::End();
    ImGui::Render();
  };
  frame();
  // Model a recognized source without probing a real compiler or project.
  auto& water = viewer_->water_preview();
  water.enabled = true;
  water.source = d4_water::Source::kStar;
  auto select = [&] {
    frame();
    for (const auto& entry : widgets.GetAllWidgets()) {
      const auto& w = entry.second;
      if (w.label != gui::WidgetIdRegistry::NormalizeLabel("Select sluice"))
        continue;
      ASSERT_TRUE(w.visible && w.enabled && w.bounds.valid);
      io.AddMousePosEvent((w.bounds.min_x + w.bounds.max_x) / 2,
                          (w.bounds.min_y + w.bounds.max_y) / 2);
      frame();
      io.AddMouseButtonEvent(0, true);
      frame();
      io.AddMouseButtonEvent(0, false);
      frame();
      return;
    }
    FAIL() << "Missing Select sluice";
  };
  const auto before = CaptureDungeonRoomDocument(room);
  const auto bytes = rom_.vector();
  // A Workbench switch can leave the tool pointed at a different room for a frame.
  viewer_->object_interaction().SetCurrentRoom(&editor_->rooms(), 1);
  frame();
  for (const auto& entry : widgets.GetAllWidgets())
    EXPECT_NE(entry.second.label,
              gui::WidgetIdRegistry::NormalizeLabel("Select sluice"));
  viewer_->object_interaction().SetCurrentRoom(&editor_->rooms(), id);
  auto& input = viewer_->object_interaction();
  for (auto mode :
       {InteractionMode::PaintWaterFill, InteractionMode::PaintCollision}) {
    input.SetPaintMode(mode);
    input.SetSelectedObjects({0});
    input.ArmReplaceSelection();
    ASSERT_NO_FATAL_FAILURE(select());
    ASSERT_EQ(input.mode_manager().GetMode(), InteractionMode::Select);
    ASSERT_FALSE(input.IsReplaceArmed());
    ASSERT_EQ(input.GetSelectedObjectIndices(), std::vector<size_t>{1});
    ExpectDocument(room, before);
    EXPECT_EQ(UndoDepth(), 0u);
  }
  ASSERT_TRUE(input.NudgeSelected(1, 0));
  ASSERT_TRUE(input.NudgeSelected(0, -1));
  auto star = d4_water::FindSluice(id, room.GetTileObjects());
  ASSERT_TRUE(star.valid());
  EXPECT_EQ(star.x, 52);
  EXPECT_EQ(star.y, 46);
  EXPECT_EQ(room.GetTileObjects()[0].x(), 8);
  EXPECT_EQ(room.GetTileObjects()[0].y(), 8);
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_TRUE(editor_->Undo().ok());
  ExpectDocument(room, before);
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  star = d4_water::FindSluice(id, room.GetTileObjects());
  EXPECT_EQ(star.x, 52);
  EXPECT_EQ(star.y, 46);
  // On the fixed compiler only the art can move. Prior selection must not
  // be dragged along, and the command must share the editor's undo stack.
  viewer_->SetProject(&oracle);
  water.source = d4_water::Source::kFixed;
  input.SetSelectedObjects({0});
  auto stale = star;
  ++stale.x;
  EXPECT_FALSE(AlignFixedSluice(*viewer_, stale));
  viewer_->SetHeaderReadOnly(true);
  EXPECT_FALSE(AlignFixedSluice(*viewer_, star));
  viewer_->SetHeaderReadOnly(false);
  water.source = d4_water::Source::kStar;
  EXPECT_FALSE(AlignFixedSluice(*viewer_, star));
  water.source = d4_water::Source::kFixed;
  EXPECT_EQ(UndoDepth(), 2u);
  ASSERT_TRUE(AlignFixedSluice(*viewer_, star));
  EXPECT_EQ(UndoDepth(), 3u);
  const auto aligned = d4_water::FindSluice(id, room.GetTileObjects());
  ASSERT_TRUE(aligned.valid());
  EXPECT_EQ(aligned.x, 51);
  EXPECT_EQ(aligned.y, 47);
  EXPECT_FALSE(AlignFixedSluice(*viewer_, aligned));
  EXPECT_EQ(room.GetTileObjects()[0].x(), 8);
  EXPECT_EQ(room.GetTileObjects()[0].y(), 8);
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(d4_water::FindSluice(id, room.GetTileObjects()).x, 51);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(d4_water::FindSluice(id, room.GetTileObjects()).x, 52);
  EXPECT_EQ(rom_.vector(), bytes);
  const auto saved = editor_->SaveRoom(id);
  ASSERT_TRUE(saved.ok()) << saved;
  auto fresh = zelda3::LoadRoomFromRom(&rom_, id);
  const auto restored = d4_water::FindSluice(id, fresh.GetTileObjects());
  ASSERT_TRUE(restored.valid());
  EXPECT_EQ(restored.x, 52);
  EXPECT_EQ(restored.y, 46);
  auto control = zelda3::LoadRoomFromRom(&rom_, id + 1);
  EXPECT_TRUE(control.GetTileObjects().empty());
}

TEST_P(DungeonRoomTransferLifecycleTest, MatrixReviewTracksIncomingDrafts) {
  auto& neighbor = editor_->rooms()[2];
  neighbor.SetHolewarp(1);
  neighbor.SetStaircaseRoom(2, 1);
  std::string text;
  auto command = editor_->PrepareRoomExchange(0, 1, &text);
  ASSERT_TRUE(command.ok()) << command.status();
  EXPECT_NE(text.find("$002 pit/warp"), std::string::npos);
  EXPECT_NE(text.find("$002 stair 3"), std::string::npos);
  EXPECT_NE(text.find("Zero targets omitted"), std::string::npos);
  neighbor.SetStaircaseRoom(2, 8);
  ExpectRejectedWithoutChanges([&] { return (*command)(); });
  EXPECT_EQ(neighbor.staircase_room(2), 8);
  EXPECT_TRUE(neighbor.header_dirty());
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixSeparatesWaterFillFromZoraRules) {
  auto& rooms = editor_->rooms();
  const auto bytes = rom_.vector();
  const auto inspect = [&](int first, int second, bool oracle = true) {
    return exchange_routes::Inspect(rom_, rooms, first, second, oracle)
        .warnings;
  };
  const auto rivers = inspect(0x38, 0x37);
  EXPECT_NE(rivers.find("Water Fill moves"), std::string::npos);
  EXPECT_NE(rivers.find("$038  south current and sluice"), std::string::npos);
  EXPECT_NE(rivers.find("$037  closed inlet layout, west current and undertow"),
            std::string::npos);
  EXPECT_EQ(inspect(0x38, 0x37, false).find("Zora water"), std::string::npos);
  EXPECT_EQ(inspect(0x138, 0x137).find("Zora water"), std::string::npos);
  EXPECT_EQ(inspect(0x27, 0x28).find("Zora water"), std::string::npos);
  EXPECT_NE(inspect(0x25, 0x26).find("dam layouts"), std::string::npos);
  EXPECT_NE(inspect(0x26, 0x36).find("low reservoir"), std::string::npos);
  EXPECT_NE(inspect(0x36, 0x44).find("drained layout"), std::string::npos);
  EXPECT_NE(inspect(0x44, 0x45).find("$044  dive curtain"), std::string::npos);
  EXPECT_NE(inspect(0x44, 0x45).find("$045  dive curtain"), std::string::npos);
  EXPECT_EQ(rivers.find("sluice star"), std::string::npos);
  auto& aqueduct = rooms[0x38];
  aqueduct = zelda3::LoadRoomFromRom(&rom_, 0x38);
  aqueduct.SetTileObjects({zelda3::RoomObject(0x11F, 51, 47, 0, 0)});
  auto& donor = rooms[0x37];
  donor = zelda3::LoadRoomFromRom(&rom_, 0x37);
  donor.SetTileObjects({});
  EXPECT_NE(inspect(0x38, 0x37).find("(51,47) -> missing"), std::string::npos);
  donor.SetTileObjects({zelda3::RoomObject(0x11F, 46, 43, 0, 0)});
  EXPECT_NE(inspect(0x37, 0x38).find("(51,47) -> (46,43)"), std::string::npos);
  donor.SetTileObjects({zelda3::RoomObject(0x11F, 46, 43, 0, 1)});
  EXPECT_NE(inspect(0x38, 0x37).find("-> lower floor"), std::string::npos);
  donor.AddTileObject(zelda3::RoomObject(0x11F, 51, 47, 0, 0));
  EXPECT_NE(inspect(0x37, 0x38).find("-> multiple stars"), std::string::npos);
  EXPECT_EQ(inspect(0x38, 0x37, false).find("sluice star"), std::string::npos);
  EXPECT_EQ(inspect(0x138, 0x37).find("sluice star"), std::string::npos);
  EXPECT_EQ(aqueduct.GetTileObjects().size(), 1u);
  EXPECT_EQ(donor.GetTileObjects().size(), 2u);
  EXPECT_EQ(rom_.vector(), bytes);
}

TEST_P(DungeonRoomTransferLifecycleTest, MatrixReviewExplainsPageChange) {
  Source().SetHolewarp(0x1D);
  const auto before = rom_.vector();
  auto& rooms = editor_->rooms();
  const auto* untouched = rooms.GetIfMaterialized(0x119);
  const auto review = exchange_routes::Inspect(rom_, rooms, 0, 0x119);
  EXPECT_NE(review.warnings.find("Page change"), std::string::npos);
  EXPECT_NE(review.warnings.find("$01D"), std::string::npos);
  EXPECT_NE(review.warnings.find("$11D"), std::string::npos);
  // The unopened fixture rooms share stream 3. An inbound header from
  // the upper page must resolve to $119 even though the stored byte is $19.
  ASSERT_TRUE(rom_.WriteByte(kHeaderPc + 3 * 0x20 + 10, 0x19).ok());
  auto from_rom = exchange_routes::Inspect(rom_, rooms, 0x19, 0x119);
  EXPECT_NE(from_rom.Incoming(0x119).find("$100 stair 1"), std::string::npos);
  EXPECT_NE(from_rom.Incoming(0x19).find("$003 stair 1"), std::string::npos);
  ASSERT_TRUE(rom_.WriteByte(kHeaderPc + 3 * 0x20 + 10,
                             before.at(kHeaderPc + 3 * 0x20 + 10))
                  .ok());
  EXPECT_EQ(rooms.GetIfMaterialized(0x119), untouched);
  EXPECT_EQ(rom_.vector(), before);
  EXPECT_EQ(UndoDepth(), 0u);
  const auto same = exchange_routes::Inspect(rom_, rooms, 0, 1);
  EXPECT_EQ(same.warnings.find("Page change"), std::string::npos);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixRetainedPreviewsFollowDraftSwapSaveUndoRedo) {
  gfx::Arena::Get().ClearTextureQueue();
  gfx::Arena::Get().Initialize(nullptr);
  pit_game_ = std::make_unique<zelda3::GameData>(&rom_);
  auto& game = *pit_game_;
  ASSERT_TRUE(
      zelda3::PitDamageTable::LoadFromRom(&rom_, &game.pit_damage_table).ok());
  game.graphics_buffer.assign(zelda3::kNumGfxSheets * 4096, 1);
  game.palette_groups.dungeon_main.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(90, gfx::SnesColor(64, 96, 128))));
  game.palette_groups.hud.AddPalette(gfx::SnesPalette(
      std::vector<gfx::SnesColor>(32, gfx::SnesColor(0, 0, 0))));
  for (int id = 0; id < 3; ++id) {
    game.room_blockset_ids[id][0] = 11 + id;
    std::fill_n(game.graphics_buffer.begin() + (11 + id) * 4096, 4096, 3 + id);
  }
  editor_->SetGameData(&game);
  // Save the control and keep the target's new graphics unsaved. Each
  // consumer stays on its original ID throughout, never manually invalidated.
  editor_->rooms()[2].SetBlockset(2);
  ASSERT_TRUE(editor_->Save().ok());
  Target().SetBlockset(1);
  const auto original = rom_.vector();
  const std::array docs{CaptureDungeonRoomDocument(Source()),
                        CaptureDungeonRoomDocument(Target()),
                        CaptureDungeonRoomDocument(editor_->rooms()[2])};
  std::array<int, 3> current{0, 1, 2};
  ImVector<int> active;
  std::array<std::unique_ptr<RoomMatrixContent>, 3> panels;
  for (int id = 0; id < 3; ++id)
    panels[id] = std::make_unique<RoomMatrixContent>(
        &current[id], &active, [](int) {}, nullptr, &editor_->rooms());
  auto check = [&](std::array<int, 3> order) {
    const auto bytes = rom_.vector();
    const auto undo = UndoDepth();
    const auto redo = RedoDepth();
    for (int id = 0; id < 3; ++id) {
      SCOPED_TRACE(id);
      auto& live = editor_->rooms()[id];
      const auto dirty = DirtyFields(live);
      const auto revision = live.composite_source_revision();
      auto& panel = *panels[id];
      auto* copy = RoomMatrixContentTestPeer::Preview(panel, id);
      ASSERT_NE(copy, nullptr);
      ASSERT_NE(copy, &live);
      ASSERT_TRUE(RoomMatrixContentTestPeer::HasComposite(panel));
      EXPECT_EQ(copy->id(), id);
      EXPECT_EQ(copy->blockset(), order[id]);
      EXPECT_EQ(copy->get_gfx_buffer()[3 * 4096],
                3 + order[id] + copy->BackgroundPaletteOffset(3));
      ExpectDocument(*copy, docs[order[id]], true);
      ExpectDocument(live, docs[order[id]], true);
      EXPECT_EQ(DirtyFields(live), dirty);
      EXPECT_EQ(live.composite_source_revision(), revision);
    }
    EXPECT_EQ(rom_.vector(), bytes);
    EXPECT_EQ(UndoDepth(), undo);
    EXPECT_EQ(RedoDepth(), redo);
  };
  ASSERT_NO_FATAL_FAILURE(check({0, 1, 2}));
  std::string review;
  auto command = editor_->PrepareRoomExchange(0, 1, &review);
  ASSERT_TRUE(command.ok()) << command.status();
  ASSERT_NO_FATAL_FAILURE(check({0, 1, 2}));
  ASSERT_TRUE((*command)().ok());
  ASSERT_NO_FATAL_FAILURE(check({1, 0, 2}));
  EXPECT_EQ(rom_.vector(), original);
  ASSERT_TRUE(editor_->Save().ok());
  ASSERT_NO_FATAL_FAILURE(check({1, 0, 2}));
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_NO_FATAL_FAILURE(check({0, 1, 2}));
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_NO_FATAL_FAILURE(check({1, 0, 2}));
}

TEST_P(DungeonRoomTransferLifecycleTest, MatrixContextReviewCancelThenSwap) {
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1512, 982);
  io.DeltaTime = 1.0f / 60.0f;
  io.ConfigInputTrickleEventQueue = false;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  auto& widgets = gui::WidgetIdRegistry::Instance();
  absl::Cleanup clear = [&] {
    widgets.Clear();
  };
  int current = 0, navigated = 0, reviews = 0;
  ImVector<int> active;
  RoomMatrixContent matrix(
      &current, &active, [&](int) { ++navigated; },
      [&](int, int) { ++navigated; });
  matrix.SetExchangeCallback([&](int from, int to, std::string* review) {
    ++reviews;
    EXPECT_EQ(from, 0);
    EXPECT_EQ(to, 1);
    return editor_->PrepareRoomExchange(from, to, review);
  });
  const auto a = CaptureDungeonRoomDocument(Source());
  const auto b = CaptureDungeonRoomDocument(Target());
  const auto original = rom_.vector();
  auto frame = [&] {
    widgets.Clear();
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({20, 20}, ImGuiCond_Always);
    ImGui::SetNextWindowSize({460, 680}, ImGuiCond_Always);
    ImGui::Begin("Room matrix", nullptr, ImGuiWindowFlags_NoSavedSettings);
    if (GetParam())
      matrix.DrawInWorkbench();
    else
      matrix.Draw(nullptr);
    ImGui::End();
    ImGui::Render();
  };
  auto click = [&](ImVec2 point, int button) {
    io.AddMousePosEvent(point.x, point.y);
    frame();
    io.AddMouseButtonEvent(button, true);
    frame();
    io.AddMouseButtonEvent(button, false);
    frame();
    frame();
    frame();
  };
  auto hit = [&](const char* name, int button) {
    for (const auto& entry : widgets.GetAllWidgets()) {
      const auto& w = entry.second;
      if (w.label != name)
        continue;
      ASSERT_TRUE(w.visible && w.enabled) << name;
      click({(w.bounds.min_x + w.bounds.max_x) * 0.5f,
             (w.bounds.min_y + w.bounds.max_y) * 0.5f},
            button);
      return;
    }
    FAIL() << "Missing matrix control " << name;
  };
  auto open_review = [&] {
    ASSERT_NO_FATAL_FAILURE(hit("Room 0x001", ImGuiMouseButton_Right));
    ASSERT_FALSE(context_->OpenPopupStack.empty());
    auto* popup = context_->OpenPopupStack.back().Window;
    ASSERT_NE(popup, nullptr);
    // Swap Room Data is the last row. Use its rendered line instead of
    // assuming a fixed font size, padding, popup placement or window origin.
    ASSERT_GT(popup->DC.PrevLineSize.y, 0.0f);
    const ImVec2 pos(
        popup->Pos.x + popup->Size.x * 0.5f,
        popup->DC.CursorPosPrevLine.y + popup->DC.PrevLineSize.y * 0.5f);
    ASSERT_TRUE(popup->Rect().Contains(pos));
    click(pos, ImGuiMouseButton_Left);
    EXPECT_EQ(navigated, 0);
    EXPECT_EQ(UndoDepth(), 0u);
    ExpectDocument(Source(), a);
    ExpectDocument(Target(), b);
    EXPECT_EQ(rom_.vector(), original);
  };
  frame();
  frame();
  ASSERT_NO_FATAL_FAILURE(open_review());
  ASSERT_EQ(reviews, 1);
  io.AddKeyEvent(ImGuiKey_Escape, true);
  frame();
  io.AddKeyEvent(ImGuiKey_Escape, false);
  frame();
  frame();
  ASSERT_TRUE(context_->OpenPopupStack.empty());
  ASSERT_NO_FATAL_FAILURE(open_review());
  ASSERT_EQ(reviews, 2);
  ASSERT_NO_FATAL_FAILURE(hit("MatrixSwapBoth", ImGuiMouseButton_Left));
  EXPECT_EQ(navigated, 0);
  EXPECT_TRUE(context_->OpenPopupStack.empty());
  EXPECT_EQ(UndoDepth(), 1u);
  EXPECT_EQ(rom_.vector(), original);
  ExpectDocument(Source(), b, true);
  ExpectDocument(Target(), a, true);
  ASSERT_TRUE(editor_->Undo().ok());
  ExpectDocument(Source(), a, true);
  ExpectDocument(Target(), b, true);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixLateFailureRestoresBothRoomsForRetry) {
  pit_game_ = std::make_unique<zelda3::GameData>(&rom_);
  ASSERT_TRUE(
      zelda3::PitDamageTable::LoadFromRom(&rom_, &pit_game_->pit_damage_table)
          .ok());
  editor_->SetGameData(pit_game_.get());
  core::FeatureFlags::get().dungeon.kSavePits = true;
  auto& third = editor_->rooms()[2];
  const std::array docs{CaptureDungeonRoomDocument(Source()),
                        CaptureDungeonRoomDocument(Target()),
                        CaptureDungeonRoomDocument(third)};
  std::string review;
  auto command = editor_->PrepareRoomExchange(0, 1, &review);
  ASSERT_TRUE(command.ok()) << command.status();
  ASSERT_TRUE((*command)().ok());

  // A clean stream skips relocation planning. Its loaded data is validated
  // in room order, after both swapped streams have been written.
  ASSERT_FALSE(third.object_stream_dirty());
  ASSERT_FALSE(third.GetTileObjects().empty());
  const auto x = third.GetTileObjects()[0].x_;
  third.GetTileObjects()[0].x_ = 64;
  ExpectRejectedWithoutChanges([&] {
    const auto status = editor_->Save();
    EXPECT_NE(
        std::string(status.message()).find("Room 0x002 failed validation"),
        std::string::npos)
        << status;
    return status;
  });
  EXPECT_EQ(third.GetTileObjects()[0].x_, 64);
  third.GetTileObjects()[0].x_ = x;
  EXPECT_FALSE(editor_->SaveRoom(0).ok());
  EXPECT_FALSE(editor_->SaveRoom(1).ok());
  const auto retry = editor_->Save();
  ASSERT_TRUE(retry.ok()) << retry;
  Rom fresh;
  ASSERT_TRUE(fresh.LoadFromData(rom_.vector()).ok());
  const std::array order{1, 0, 2};
  for (int id : {0, 1, 2}) {
    auto room = zelda3::LoadRoomFromRom(&fresh, id);
    room.LoadSprites();
    ExpectDocument(room, docs[order[id]], true);
  }
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixTwoSwapsRetryFullSaveAndUndoEachAcrossReload) {
  pit_game_ = std::make_unique<zelda3::GameData>(&rom_);
  auto& pits = pit_game_->pit_damage_table;
  ASSERT_TRUE(zelda3::PitDamageTable::LoadFromRom(&rom_, &pits).ok());
  editor_->SetGameData(pit_game_.get());
  auto& flags = core::FeatureFlags::get().dungeon;
  flags.kSavePits = true;
  const auto original = rom_.vector();
  const std::array docs{CaptureDungeonRoomDocument(Source()),
                        CaptureDungeonRoomDocument(Target()),
                        CaptureDungeonRoomDocument(editor_->rooms()[2])};
  auto swap = [&](int first, int second) {
    std::string review;
    auto command = editor_->PrepareRoomExchange(first, second, &review);
    ASSERT_TRUE(command.ok()) << command.status();
    const auto status = (*command)();
    ASSERT_TRUE(status.ok()) << status;
  };
  // Reversed click order, with room 1 participating in both exchanges.
  ASSERT_NO_FATAL_FAILURE(swap(1, 0));
  ASSERT_NO_FATAL_FAILURE(swap(2, 1));
  ASSERT_EQ(UndoDepth(), 2u);
  EXPECT_EQ(rom_.vector(), original);
  auto pending = [&] {
    ExpectDocument(Source(), docs[1], true);
    ExpectDocument(Target(), docs[2], true);
    ExpectDocument(editor_->rooms()[2], docs[0], true);
    EXPECT_TRUE(pits.Contains(1));
    EXPECT_TRUE(pits.dirty());
    EXPECT_EQ(UndoDepth(), 2u);
    for (int id : {0, 1, 2})
      EXPECT_FALSE(editor_->SaveRoom(id).ok());
    EXPECT_EQ(rom_.vector(), original);
  };
  ASSERT_NO_FATAL_FAILURE(pending());
  flags.kSaveSprites = false;
  EXPECT_FALSE(editor_->Save().ok());
  flags.kSaveSprites = true;
  ASSERT_NO_FATAL_FAILURE(pending());
  // Simulate a later File > Save participant declining the transaction.
  {
    ScopedRomTransaction transaction(rom_);
    ASSERT_TRUE(editor_->BeginSaveTransaction().ok());
    const auto status = editor_->Save();
    editor_->RollbackSaveTransaction();
    transaction.Rollback();
    ASSERT_TRUE(status.ok()) << status;
  }
  ASSERT_NO_FATAL_FAILURE(pending());
  auto persist = [&](std::array<int, 3> order, int pit) {
    const auto status = editor_->Save();
    ASSERT_TRUE(status.ok()) << status;
    Rom fresh;
    ASSERT_TRUE(fresh.LoadFromData(rom_.vector()).ok());
    zelda3::PitDamageTable table;
    ASSERT_TRUE(zelda3::PitDamageTable::LoadFromRom(&fresh, &table).ok());
    ASSERT_EQ(table.room_ids().size(), 1u);
    EXPECT_TRUE(table.Contains(pit));
    for (int id : {0, 1, 2}) {
      auto room = zelda3::LoadRoomFromRom(&fresh, id);
      room.LoadSprites();
      ExpectDocument(room, docs[order[id]], true);
    }
  };
  ASSERT_NO_FATAL_FAILURE(persist({1, 2, 0}, 1));
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_NO_FATAL_FAILURE(persist({1, 0, 2}, 2));
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_NO_FATAL_FAILURE(persist({0, 1, 2}, 2));
  ASSERT_EQ(UndoDepth(), 0u);
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_NO_FATAL_FAILURE(persist({1, 2, 0}, 1));
}

// Pack the first rooms' object streams end to end, so no room has spare space
// behind it, and grow room 0 well past any other slot. Mirrors a full ROM.
class DungeonRoomTightSwapTest : public DungeonRoomTransferLifecycleTest {
 protected:
  void SetUp() override {
    DungeonRoomTransferLifecycleTest::SetUp();
    auto& big = Source();
    for (int i = 0; i < 24; ++i)
      big.AddTileObject(zelda3::RoomObject(0x10, 4 + i, 40, 1, 0));
    big.MarkObjectStreamDirty();
    ASSERT_TRUE(editor_->SaveRoom(0).ok());
    std::vector<std::vector<uint8_t>> streams;
    for (int id = 0; id < 4; ++id) {
      const auto stream = zelda3::ReadDungeonObjectStream(rom_, id);
      ASSERT_TRUE(stream.ok()) << stream.status();
      streams.push_back(stream->encoded_stream);
    }
    int pc = kObjectPc;
    for (int id = 0; id < 4; ++id) {
      ASSERT_TRUE(rom_.WriteVector(pc, streams[id]).ok());
      const auto doors = zelda3::DungeonObjectDoorListOffset(streams[id]);
      ASSERT_TRUE(doors.ok());
      for (int room = id; room < (id == 3 ? zelda3::kNumberOfRooms : id + 1);
           ++room) {
        WritePointer(rom_, kObjectTablePc + room * 3, pc);
        WritePointer(rom_, zelda3::kDoorPointers + room * 3, pc + *doors);
      }
      pc += static_cast<int>(streams[id].size());
    }
    // Distinct floors prove that each stream header stays with its room.
    for (int id = 0; id < 3; ++id) {
      auto& room = editor_->rooms()[id];
      room = zelda3::LoadRoomFromRom(&rom_, id);
      room.LoadSprites();
      room.ClearSaveDirtyState();
    }
  }
  uint32_t Slot(int id) const {
    return SnesToPc(*rom_.ReadLong(kObjectTablePc + id * 3));
  }
  void SaveAndCheck(const std::vector<DungeonRoomDocument>& expected) {
    const auto status = editor_->Save();
    ASSERT_TRUE(status.ok()) << status;
    for (int id = 0; id < static_cast<int>(expected.size()); ++id) {
      SCOPED_TRACE(id);
      auto fresh = zelda3::LoadRoomFromRom(&rom_, id);
      fresh.LoadSprites();
      ExpectDocument(fresh, expected[id], true);
      const auto stream = zelda3::ReadDungeonObjectStream(rom_, id);
      ASSERT_TRUE(stream.ok()) << stream.status();
      const auto doors =
          zelda3::DungeonObjectDoorListOffset(stream->encoded_stream);
      ASSERT_TRUE(doors.ok());
      EXPECT_EQ(SnesToPc(*rom_.ReadLong(zelda3::kDoorPointers + id * 3)),
                stream->data_pc + *doors);
    }
  }
};

TEST_P(DungeonRoomTightSwapTest, DifferentSizesTradeSlotsAndUndo) {
  const auto a = CaptureDungeonRoomDocument(Source());
  const auto b = CaptureDungeonRoomDocument(Target());
  const auto c = CaptureDungeonRoomDocument(editor_->rooms()[2]);
  const auto slot_a = Slot(0), slot_b = Slot(1), slot_c = Slot(2);
  const auto bytes = rom_.vector();
  std::string review;
  auto command = editor_->PrepareRoomExchange(0, 1, &review);
  ASSERT_TRUE(command.ok()) << command.status();
  EXPECT_EQ(rom_.vector(), bytes);
  ASSERT_TRUE((*command)().ok());
  // Every byte Save changes in the object data must have been announced.
  const auto ranges = editor_->CollectWriteRanges();
  SaveAndCheck({b, a, c});
  EXPECT_EQ(Slot(0), slot_b);
  EXPECT_EQ(Slot(1), slot_a);
  EXPECT_EQ(Slot(2), slot_c);
  for (uint32_t pc = kObjectPc; pc < slot_c + 0x100u; ++pc) {
    if (rom_.vector()[pc] == bytes[pc])
      continue;
    EXPECT_TRUE(std::any_of(ranges.begin(), ranges.end(), [&](const auto& r) {
      return pc >= r.first && pc < r.second;
    })) << pc;
  }
  ASSERT_TRUE(editor_->Undo().ok());
  SaveAndCheck({a, b, c});
  EXPECT_EQ(Slot(0), slot_a);
  EXPECT_EQ(Slot(1), slot_b);
  ASSERT_TRUE(editor_->Redo().ok());
  SaveAndCheck({b, a, c});
}

TEST_P(DungeonRoomTightSwapTest, OverlappingSwapsSaveTogether) {
  // The fixture lists room 2 for pit damage, which needs loaded game data.
  ASSERT_TRUE(rom_.WriteWord(kPitPc, 9).ok());
  const auto a = CaptureDungeonRoomDocument(Source());
  const auto b = CaptureDungeonRoomDocument(Target());
  const auto c = CaptureDungeonRoomDocument(editor_->rooms()[2]);
  for (const auto& [left, right] : {std::pair{0, 1}, std::pair{1, 2}}) {
    std::string review;
    auto command = editor_->PrepareRoomExchange(left, right, &review);
    ASSERT_TRUE(command.ok()) << command.status();
    ASSERT_TRUE((*command)().ok());
  }
  SaveAndCheck({b, c, a});
}

TEST_P(DungeonRoomTightSwapTest, SharedSlotIsNeverTraded) {
  // Room 3's stream is shared by every later room.
  auto& shared = editor_->rooms()[3];
  shared = zelda3::LoadRoomFromRom(&rom_, 3);
  const auto bytes = rom_.vector();
  const size_t big = Source().EncodeObjects().size() + 2;
  const auto ranges = zelda3::ExchangeRoomObjectSlots(
      &rom_, {{0, shared.EncodeObjects().size() + 2}, {3, big}});
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_TRUE(ranges->empty());
  EXPECT_EQ(rom_.vector(), bytes);
}

TEST_P(DungeonRoomTightSwapTest, RoomsThatAlreadyFitStayInPlace) {
  const auto bytes = rom_.vector();
  const auto ranges = zelda3::ExchangeRoomObjectSlots(
      &rom_, {{0, Source().EncodeObjects().size() + 2},
              {1, Target().EncodeObjects().size() + 2}});
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_TRUE(ranges->empty());
  EXPECT_EQ(rom_.vector(), bytes);
}

TEST_P(DungeonRoomTightSwapTest, FailedSaveRestoresTradedSlots) {
  std::string review;
  auto command = editor_->PrepareRoomExchange(0, 1, &review);
  ASSERT_TRUE(command.ok()) << command.status();
  ASSERT_TRUE((*command)().ok());
  // Room 2 outgrows its packed slot and has nowhere to move.
  auto& third = editor_->rooms()[2];
  for (int i = 0; i < 40; ++i)
    third.AddTileObject(zelda3::RoomObject(0x10, 4 + i, 44, 1, 0));
  third.MarkObjectStreamDirty();
  const auto bytes = rom_.vector();
  EXPECT_FALSE(editor_->Save().ok());
  EXPECT_EQ(rom_.vector(), bytes);
}

INSTANTIATE_TEST_SUITE_P(ViewerModes, DungeonRoomTightSwapTest,
                         ::testing::Bool());

TEST_P(DungeonRoomTransferLifecycleTest, MatrixExchangeRoundTripAndOneUndo) {
  const auto a = CaptureDungeonRoomDocument(Source());
  const auto b = CaptureDungeonRoomDocument(Target());
  const auto c = CaptureDungeonRoomDocument(editor_->rooms()[2]);
  const auto bytes = rom_.vector();
  std::string review;
  auto command = editor_->PrepareRoomExchange(0, 1, &review);
  ASSERT_TRUE(command.ok()) << command.status();
  EXPECT_NE(review.find("$000"), std::string::npos);
  EXPECT_NE(review.find("$001"), std::string::npos);
  EXPECT_EQ(UndoDepth(), 0u);
  ExpectDocument(Source(), a);
  ExpectDocument(Target(), b);
  ASSERT_TRUE((*command)().ok());
  EXPECT_EQ(UndoDepth(), 1u);
  EXPECT_FALSE((*command)().ok());
  EXPECT_FALSE(editor_->SaveRoom(1).ok());
  EXPECT_EQ(rom_.vector(), bytes);
  auto save_and_check = [&](const auto& left, const auto& right) {
    const auto status = editor_->Save();
    ASSERT_TRUE(status.ok()) << status;
    for (const auto& [id, expected] :
         {std::pair{0, left}, std::pair{1, right}, std::pair{2, c}}) {
      auto fresh = zelda3::LoadRoomFromRom(&rom_, id);
      fresh.LoadSprites();
      ExpectDocument(fresh, expected, true);
    }
  };
  save_and_check(b, a);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(UndoDepth(), 0u);
  save_and_check(a, b);
  ASSERT_TRUE(editor_->Redo().ok());
  save_and_check(b, a);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixChecksBothEditorsBeforeSwapping) {
  auto* second = DungeonRoomTransferTestPeer::SecondView(*editor_, !GetParam());
  ASSERT_NE(second, viewer_);
  ASSERT_EQ(viewer_->current_room_id(), 1);
  ASSERT_EQ(second->current_room_id(), 1);
  const auto before = CaptureDungeonRoomDocument(Target());
  const auto original = rom_.vector();
  auto* standalone = GetParam() ? second : viewer_;
  auto* workbench = GetParam() ? viewer_ : second;
  std::string summary;
  auto preview = [&] {
    return editor_->PrepareRoomExchange(0, 1, &summary);
  };
  zelda3::RoomStateDefinition low;
  low.name = "low";
  zelda3::RoomStateSet room;
  room.room_id = 1;
  room.states = {low};
  zelda3::RoomStateManifest manifest;
  manifest.rooms = {room};
  auto& state = standalone->room_state_preview();
  state.SetManifest(&rom_, nullptr, manifest, {});
  ASSERT_TRUE(state.Select(1, "low").ok());
  ASSERT_TRUE(standalone->IsPreviewingRoomState(1));
  ExpectRejectedWithoutChanges([&] { return preview().status(); });
  ASSERT_TRUE(state.Select(1, "").ok());
  auto plan = preview();
  ASSERT_TRUE(plan.ok()) << plan.status();
  for (auto* panel : {standalone, workbench}) {
    panel->SetHeaderReadOnly(true);
    ExpectRejectedWithoutChanges([&] { return (*plan)(); });
    panel->SetHeaderReadOnly(false);
  }
  ASSERT_TRUE((*plan)().ok());
  ASSERT_EQ(UndoDepth(), 1u);
  ASSERT_TRUE(state.Select(1, "low").ok());
  ExpectRejectedWithoutChanges([&] { return editor_->Undo(); });
  ASSERT_TRUE(state.Select(1, "").ok());
  ASSERT_TRUE(editor_->Undo().ok());
  ExpectDocument(Target(), before);
  ASSERT_TRUE(state.Select(1, "low").ok());
  ExpectRejectedWithoutChanges([&] { return editor_->Redo(); });
  ASSERT_TRUE(state.Select(1, "").ok());
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(UndoDepth(), 1u);
  EXPECT_EQ(rom_.vector(), original);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixExchangeRejectsStalePairAndDisabledSave) {
  std::string summary;
  EXPECT_FALSE(editor_->PrepareRoomExchange(0, 0, &summary).ok());
  EXPECT_FALSE(editor_->PrepareRoomExchange(0, -1, &summary).ok());
  for (int id : {0, 1}) {
    auto plan = editor_->PrepareRoomExchange(0, 1, &summary);
    ASSERT_TRUE(plan.ok()) << plan.status();
    editor_->rooms()[id].SetMessageId(0x80 + id);
    ExpectRejectedWithoutChanges([&] { return (*plan)(); });
  }
  core::FeatureFlags::get().dungeon.kSaveSprites = false;
  ExpectRejectedWithoutChanges(
      [&] { return editor_->PrepareRoomExchange(0, 1, &summary).status(); });
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixExchangeNamesRoomsThatCannotSwap) {
  EXPECT_TRUE(exchange_routes::CheckRoom(rom_, 0).ok());
  EXPECT_NE(std::string(
                exchange_routes::CheckRoom(rom_, zelda3::kMaxOosrV1DungeonRooms)
                    .message())
                .find("can't be swapped yet"),
            std::string::npos);
  rom_.mutable_data()[kHeaderTablePc + 2] = 0;
  rom_.mutable_data()[kHeaderTablePc + 3] = 0;
  std::string summary;
  const auto refused = editor_->PrepareRoomExchange(0, 1, &summary).status();
  EXPECT_NE(std::string(refused.message()).find("$001 has no header yet"),
            std::string::npos)
      << refused;
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixExchangePreservesPitBehaviorThroughSaveAndUndo) {
  std::string summary;
  core::FeatureFlags::get().dungeon.kSavePits = true;
  rom_.mutable_data()[zelda3::kPitCount] = 2;
  ASSERT_TRUE(rom_.WriteWord(kPitPc + 2, 0).ok());
  auto reject = [&]() {
    ExpectRejectedWithoutChanges(
        [&] { return editor_->PrepareRoomExchange(0, 1, &summary).status(); });
  };
  reject();
  pit_game_ = std::make_unique<zelda3::GameData>(&rom_);
  editor_->SetGameData(pit_game_.get());
  reject();
  auto& pits = pit_game_->pit_damage_table;
  ASSERT_TRUE(zelda3::PitDamageTable::LoadFromRom(&rom_, &pits).ok());
  auto command = editor_->PrepareRoomExchange(0, 1, &summary);
  ASSERT_TRUE(command.ok()) << command.status();
  ASSERT_TRUE(rom_.WriteWord(kPitPc + 2, 1).ok());
  ExpectRejectedWithoutChanges([&] { return (*command)(); });
  ASSERT_TRUE(rom_.WriteWord(kPitPc + 2, 0).ok());
  command = editor_->PrepareRoomExchange(0, 1, &summary);
  ASSERT_TRUE(command.ok()) << command.status();
  ASSERT_TRUE((*command)().ok());
  auto check = [&](uint16_t id) {
    const std::vector<uint16_t> expected{2, id};
    EXPECT_EQ(pits.room_ids(), expected);
    ASSERT_TRUE(editor_->Save().ok());
    zelda3::PitDamageTable reopened;
    ASSERT_TRUE(zelda3::PitDamageTable::LoadFromRom(&rom_, &reopened).ok());
    EXPECT_EQ(reopened.room_ids(), expected);
  };
  ASSERT_NO_FATAL_FAILURE(check(1));
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_NO_FATAL_FAILURE(check(0));
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_NO_FATAL_FAILURE(check(1));
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixExchangeRejectsHookedPitDamageEvenParity) {
  std::string summary;
  core::FeatureFlags::get().dungeon.kSavePits = true;
  // Oracle JML $58E7C6; NOP; CMP.l $33F860,X has even byte 0xC6 at kPitCount.
  const uint8_t hooked_bytes[] = {0x5C, 0xC6, 0xE7, 0x58, 0xEA,
                                  0xDF, 0x60, 0xF8, 0x33};
  std::copy(std::begin(hooked_bytes), std::end(hooked_bytes),
            rom_.mutable_data() + (zelda3::kPitCount - 1));
  pit_game_ = std::make_unique<zelda3::GameData>(&rom_);
  editor_->SetGameData(pit_game_.get());
  ASSERT_TRUE(
      zelda3::PitDamageTable::LoadFromRom(&rom_, &pit_game_->pit_damage_table)
          .ok());
  ExpectRejectedWithoutChanges(
      [&] { return editor_->PrepareRoomExchange(0, 1, &summary).status(); });
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixAutoWaterBitsFollowZonesThroughSaveUndoAndRedo) {
  ASSERT_TRUE(zelda3::WriteWaterFillTable(&rom_, {{8, 1, {99}}}).ok());
  core::FeatureFlags::get().dungeon.kSaveWaterFillZones = true;
  DungeonRoomTransferTestPeer::ReloadWaterFillZones(*editor_);
  Source().SetWaterFillTile(3, 2, true);
  Target().SetWaterFillTile(7, 4, true);
  const auto original = rom_.vector();
  std::string summary;
  auto swap = editor_->PrepareRoomExchange(0, 1, &summary);
  ASSERT_TRUE(swap.ok()) << swap.status();
  // A manual edit after review must never be mistaken for allocation.
  Source().set_water_fill_sram_bit_mask(8);
  ExpectRejectedWithoutChanges([&] { return (*swap)(); });
  Source().set_water_fill_sram_bit_mask(0);
  ASSERT_TRUE((*swap)().ok());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(Source().water_fill_sram_bit_mask(), 0);
  EXPECT_EQ(Target().water_fill_sram_bit_mask(), 0);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(rom_.vector(), original);
  auto save = [&](bool swapped) {
    const auto status = editor_->Save();
    ASSERT_TRUE(status.ok()) << status;
    Rom fresh;
    ASSERT_TRUE(fresh.LoadFromData(rom_.vector()).ok());
    auto table = zelda3::LoadWaterFillTable(&fresh);
    ASSERT_TRUE(table.ok()) << table.status();
    ASSERT_EQ(table->size(), 3u);
    auto check = [&](int room, uint8_t mask, uint16_t offset) {
      const auto* zone = zelda3::FindWaterFillZoneForRoom(*table, room);
      ASSERT_NE(zone, nullptr);
      EXPECT_EQ(zone->sram_bit_mask, mask);
      EXPECT_EQ(zone->fill_offsets, (std::vector<uint16_t>{offset}));
    };
    check(swapped ? 0 : 1, 2, 263);
    check(swapped ? 1 : 0, 4, 131);
    check(8, 1, 99);
  };
  ASSERT_NO_FATAL_FAILURE(save(true));
  // A clean in-memory mask alone is insufficient without table readback.
  Source().set_water_fill_sram_bit_mask(8);
  Source().ClearWaterFillDirty();
  ExpectRejectedWithoutChanges([&] { return editor_->Undo(); });
  Source().set_water_fill_sram_bit_mask(2);
  Source().ClearWaterFillDirty();
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_NO_FATAL_FAILURE(save(false));
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_NO_FATAL_FAILURE(save(true));
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixChainedAutoWaterUndoTwiceBeforeSaving) {
  CheckAutoChain(2, false);
}

TEST_P(DungeonRoomTransferLifecycleTest, MatrixAutoWaterReturnsViaThirdRoom) {
  CheckAutoChain(2, true);
}

TEST_P(DungeonRoomTransferLifecycleTest, MatrixAutoWaterReturnsViaFirstRoom) {
  CheckAutoChain(0, true);
}

void DungeonRoomTransferLifecycleTest::CheckAutoChain(int via,
                                                      bool return_to_middle) {
  pit_game_ = std::make_unique<zelda3::GameData>(&rom_);
  ASSERT_TRUE(
      zelda3::PitDamageTable::LoadFromRom(&rom_, &pit_game_->pit_damage_table)
          .ok());
  editor_->SetGameData(pit_game_.get());
  auto& flags = core::FeatureFlags::get().dungeon;
  flags.kSavePits = flags.kSaveWaterFillZones = true;
  // Identical shape in another room must never substitute for ownership.
  ASSERT_TRUE(zelda3::WriteWaterFillTable(&rom_, {{8, 1, {131}}}).ok());
  DungeonRoomTransferTestPeer::ReloadWaterFillZones(*editor_);
  Source().SetWaterFillTile(3, 2, true);
  auto swap = [&](int a, int b) {
    std::string review;
    auto command = editor_->PrepareRoomExchange(a, b, &review);
    ASSERT_TRUE(command.ok()) << command.status();
    const auto result = (*command)();
    ASSERT_TRUE(result.ok()) << result;
  };
  ASSERT_NO_FATAL_FAILURE(swap(0, 1));
  ASSERT_NO_FATAL_FAILURE(swap(1, via));
  if (return_to_middle) {
    ASSERT_NO_FATAL_FAILURE(swap(via, 1));
  }
  const int last = return_to_middle ? 1 : via;
  auto persist = [&](int wet) {
    const auto status = editor_->Save();
    ASSERT_TRUE(status.ok()) << status;
    Rom fresh;
    ASSERT_TRUE(fresh.LoadFromData(rom_.vector()).ok());
    const auto table = zelda3::LoadWaterFillTable(&fresh);
    ASSERT_TRUE(table.ok()) << table.status();
    ASSERT_EQ(table->size(), 2u);
    auto check = [&](int room, uint8_t mask, uint16_t offset) {
      const auto* zone = zelda3::FindWaterFillZoneForRoom(*table, room);
      ASSERT_NE(zone, nullptr);
      EXPECT_EQ(zone->sram_bit_mask, mask);
      EXPECT_EQ(zone->fill_offsets, (std::vector<uint16_t>{offset}));
    };
    check(wet, 2, 131);
    check(8, 1, 131);
  };
  ASSERT_NO_FATAL_FAILURE(persist(last));
  ASSERT_TRUE(editor_->Undo().ok());
  if (return_to_middle) {
    ASSERT_EQ(editor_->rooms()[via].water_fill_sram_bit_mask(), 2);
    ASSERT_TRUE(editor_->Undo().ok());
  }
  ASSERT_TRUE(Target().water_fill_dirty());
  ASSERT_EQ(Target().water_fill_sram_bit_mask(), 2);
  Target().set_water_fill_sram_bit_mask(1);
  ExpectRejectedWithoutChanges([&] { return editor_->Undo(); });
  Target().set_water_fill_sram_bit_mask(8);
  ExpectRejectedWithoutChanges([&] { return editor_->Undo(); });
  Target().set_water_fill_sram_bit_mask(2);
  Target().SetWaterFillTile(4, 2, true);
  ExpectRejectedWithoutChanges([&] { return editor_->Undo(); });
  Target().SetWaterFillTile(4, 2, false);
  auto& third = editor_->rooms()[2];
  ASSERT_FALSE(third.has_water_fill_zone());
  third.SetWaterFillTile(3, 2, true);
  third.set_water_fill_sram_bit_mask(2);
  ExpectRejectedWithoutChanges([&] { return editor_->Undo(); });
  EXPECT_EQ(third.water_fill_sram_bit_mask(), 2);
  third.ClearWaterFillZone();
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(UndoDepth(), 0u);
  ASSERT_NO_FATAL_FAILURE(persist(0));
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(Target().water_fill_sram_bit_mask(), 2);
  ASSERT_TRUE(editor_->Redo().ok());
  if (return_to_middle) {
    ASSERT_EQ(editor_->rooms()[via].water_fill_sram_bit_mask(), 2);
    ASSERT_TRUE(editor_->Redo().ok());
  }
  EXPECT_EQ(UndoDepth(), return_to_middle ? 3u : 2u);
  ASSERT_NO_FATAL_FAILURE(persist(last));
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixRejectsExchangedBitsOnIdenticalDisplacedZones) {
  pit_game_ = std::make_unique<zelda3::GameData>(&rom_);
  ASSERT_TRUE(
      zelda3::PitDamageTable::LoadFromRom(&rom_, &pit_game_->pit_damage_table)
          .ok());
  editor_->SetGameData(pit_game_.get());
  auto& flags = core::FeatureFlags::get().dungeon;
  flags.kSavePits = flags.kSaveWaterFillZones = true;
  auto& b = Target();
  auto& c = editor_->rooms()[2];
  b.SetWaterFillTile(3, 2, true);
  c.SetWaterFillTile(3, 2, true);
  auto swap = [&](int a, int other) {
    std::string review;
    auto cmd = editor_->PrepareRoomExchange(a, other, &review);
    ASSERT_TRUE(cmd.ok()) << cmd.status();
    const auto status = (*cmd)();
    ASSERT_TRUE(status.ok()) << status;
  };
  ASSERT_NO_FATAL_FAILURE(swap(1, 2));
  ASSERT_NO_FATAL_FAILURE(swap(1, 0));
  ASSERT_NO_FATAL_FAILURE(swap(2, 1));
  ASSERT_TRUE(editor_->Save().ok());
  ASSERT_EQ(Source().water_fill_sram_bit_mask(), 1);
  ASSERT_EQ(b.water_fill_sram_bit_mask(), 2);
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_EQ(b.water_fill_sram_bit_mask(), 1);
  ASSERT_EQ(c.water_fill_sram_bit_mask(), 2);
  b.set_water_fill_sram_bit_mask(2);
  c.set_water_fill_sram_bit_mask(1);
  ExpectRejectedWithoutChanges([&] { return editor_->Undo(); });
  EXPECT_EQ(c.water_fill_sram_bit_mask(), 1);
  b.set_water_fill_sram_bit_mask(0);
  c.set_water_fill_sram_bit_mask(2);
  ExpectRejectedWithoutChanges([&] { return editor_->Undo(); });
  b.set_water_fill_sram_bit_mask(1);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(b.water_fill_sram_bit_mask(), 2);
  EXPECT_EQ(c.water_fill_sram_bit_mask(), 1);
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Save().ok());
  EXPECT_EQ(Source().water_fill_sram_bit_mask(), 1);
  EXPECT_EQ(b.water_fill_sram_bit_mask(), 2);
  EXPECT_FALSE(c.has_water_fill_zone());
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixUndoAfterRevertingWaterPanelEditOnSavedAutoZone) {
  core::FeatureFlags::get().dungeon.kSaveWaterFillZones = true;
  Source().SetWaterFillTile(3, 2, true);
  std::string summary;
  auto swap = editor_->PrepareRoomExchange(0, 1, &summary);
  ASSERT_TRUE(swap.ok()) << swap.status();
  ASSERT_TRUE((*swap)().ok());
  ASSERT_TRUE(editor_->Save().ok());
  ASSERT_EQ(Target().water_fill_sram_bit_mask(), 1);
  const auto saved = rom_.vector();
  auto* viewer = DungeonRoomTransferTestPeer::Viewer(*editor_, 1);
  ASSERT_NE(viewer, nullptr);
  // Use the same interaction and undo hooks as the mask combo.
  ASSERT_TRUE(
      viewer->object_interaction().EditRoomWaterFill(1, [](zelda3::Room& room) {
        room.set_water_fill_sram_bit_mask(4);
        return true;
      }));
  ASSERT_EQ(UndoDepth(), 2u);
  ASSERT_EQ(Target().water_fill_sram_bit_mask(), 4);
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_EQ(Target().water_fill_sram_bit_mask(), 1);
  ASSERT_TRUE(Target().water_fill_dirty());
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(Source().water_fill_sram_bit_mask(), 1);
  EXPECT_FALSE(Target().has_water_fill_zone());
  EXPECT_EQ(rom_.vector(), saved);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(Target().water_fill_sram_bit_mask(), 1);
  ASSERT_TRUE(editor_->Redo().ok());
  EXPECT_EQ(Target().water_fill_sram_bit_mask(), 4);
  ASSERT_TRUE(editor_->Save().ok());
  Rom fresh;
  ASSERT_TRUE(fresh.LoadFromData(rom_.vector()).ok());
  const auto zones = zelda3::LoadWaterFillTable(&fresh);
  ASSERT_TRUE(zones.ok()) << zones.status();
  ASSERT_EQ(zones->size(), 1u);
  EXPECT_EQ(zones->front().room_id, 1);
  EXPECT_EQ(zones->front().sram_bit_mask, 4);
  EXPECT_EQ(zones->front().fill_offsets, (std::vector<uint16_t>{131}));
}

TEST_P(DungeonRoomTransferLifecycleTest,
       MatrixExchangeCarriesWaterAndLeavesOtherMasks) {
  ASSERT_TRUE(zelda3::WriteWaterFillTable(
                  &rom_, {{1, 0x02, {131, 263}}, {8, 0x04, {99}}})
                  .ok());
  core::FeatureFlags::get().dungeon.kSaveWaterFillZones = true;
  DungeonRoomTransferTestPeer::ReloadWaterFillZones(*editor_);
  ASSERT_TRUE(Target().has_water_fill_zone());
  std::string summary;
  auto swap = editor_->PrepareRoomExchange(0, 1, &summary);
  ASSERT_TRUE(swap.ok()) << swap.status();
  ASSERT_TRUE((*swap)().ok());
  EXPECT_FALSE(Target().has_water_fill_zone());
  EXPECT_EQ(Source().water_fill_sram_bit_mask(), 0x02);
  ASSERT_TRUE(editor_->Save().ok());
  auto check = [&](int wet_room) {
    auto zones = zelda3::LoadWaterFillTable(&rom_);
    ASSERT_TRUE(zones.ok()) << zones.status();
    ASSERT_EQ(zones->size(), 2u);
    bool wet = false, control = false;
    for (const auto& zone : *zones) {
      if (zone.room_id == wet_room) {
        wet = true;
        EXPECT_EQ(zone.sram_bit_mask, 2);
        EXPECT_EQ(zone.fill_offsets, (std::vector<uint16_t>{131, 263}));
      } else {
        control = true;
        EXPECT_EQ(zone.room_id, 8);
        EXPECT_EQ(zone.sram_bit_mask, 4);
        EXPECT_EQ(zone.fill_offsets, (std::vector<uint16_t>{99}));
      }
    }
    EXPECT_TRUE(wet && control);
  };
  ASSERT_NO_FATAL_FAILURE(check(0));
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_TRUE(Target().has_water_fill_zone());
  EXPECT_FALSE(Source().has_water_fill_zone());
  ASSERT_TRUE(editor_->Save().ok());
  ASSERT_NO_FATAL_FAILURE(check(1));
  ASSERT_TRUE(editor_->Redo().ok());
  ASSERT_TRUE(editor_->Save().ok());
  ASSERT_NO_FATAL_FAILURE(check(0));
}

TEST_P(DungeonRoomTransferLifecycleTest,
       SaveReloadUndoResaveRetainsGlobalsReservedBytesAndOtherRooms) {
  const auto source = CaptureDungeonRoomDocument(Source());
  const auto other = CaptureDungeonRoomDocument(editor_->rooms()[2]);
  const auto target = CaptureDungeonRoomDocument(Target());
  const auto plan = Preview();
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(editor_->ApplyRoomTransfer(*plan).ok());
  const auto clone_save = editor_->SaveRoom(1);
  ASSERT_TRUE(clone_save.ok()) << clone_save;
  auto reloaded = zelda3::LoadRoomFromRom(&rom_, 1);
  reloaded.LoadSprites();
  ExpectDocument(reloaded, plan->after, true);
  EXPECT_EQ(rom_.vector()[kHeaderPc + 0x20] & 0x02, 0x02);
  EXPECT_EQ(rom_.vector()[kHeaderPc + 0x20 + 8] & 0xFC, 0xFC);
  EXPECT_EQ(rom_.vector()[kSpritePc + 0x100], 0x41);
  for (const auto& [id, expected] :
       {std::pair{0, source}, std::pair{2, other}}) {
    auto untouched = zelda3::LoadRoomFromRom(&rom_, id);
    untouched.LoadSprites();
    ExpectDocument(untouched, expected, true);
  }
  ASSERT_TRUE(editor_->Undo().ok());
  const auto undo_save = editor_->SaveRoom(1);
  ASSERT_TRUE(undo_save.ok()) << undo_save;
  auto restored = zelda3::LoadRoomFromRom(&rom_, 1);
  restored.LoadSprites();
  ExpectDocument(restored, target, true);
  ASSERT_TRUE(editor_->Redo().ok());
  const auto redo_save = editor_->SaveRoom(1);
  ASSERT_TRUE(redo_save.ok()) << redo_save;
  auto redone = zelda3::LoadRoomFromRom(&rom_, 1);
  redone.LoadSprites();
  ExpectDocument(redone, plan->after, true);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       CloneFinishesPendingDragAndUndoRestoresItAsSeparateAction) {
  auto& interaction = viewer_->object_interaction();
  auto& coordinator = interaction.entity_coordinator();
  interaction.SetSelectedObjects({0});
  coordinator.SetSelectedEntities({{EntityType::Sprite, 0}});
  coordinator.BeginSelectionDrag(ImVec2(72, 64));
  coordinator.HandleDrag(ImVec2(88, 80), ImVec2(16, 16));
  ASSERT_EQ(UndoDepth(), 0u);
  ASSERT_EQ(Target().GetTileObjects()[0].x_, 11);
  const auto moved = CaptureDungeonRoomDocument(Target());
  const auto plan = Preview();
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(editor_->ApplyRoomTransfer(*plan).ok());
  EXPECT_EQ(UndoDepth(), 2u);
  ASSERT_TRUE(editor_->Undo().ok());
  ExpectDocument(Target(), moved);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(Target().GetTileObjects()[0].x_, 9);
}

TEST_P(DungeonRoomTransferLifecycleTest,
       LazyExportLoadsEveryIncludedDomainWithoutMutatingRomOrHistory) {
  const auto expected = CaptureDungeonRoomDocument(Source());
  Source() = zelda3::LoadRoomHeaderFromRom(&rom_, 0);
  const auto bytes = rom_.vector();
  const auto document = editor_->ExportRoomDocument(0);
  ASSERT_TRUE(document.ok()) << document.status();
  const auto parsed = ParseDungeonRoomDocument(*document);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_TRUE(SameDungeonRoomDocument(*parsed, WithoutBlockSlots(expected)));
  EXPECT_TRUE(Source().AreObjectsLoaded());
  EXPECT_TRUE(Source().AreSpritesLoaded());
  EXPECT_TRUE(Source().ArePotItemsLoaded());
  EXPECT_TRUE(Source().AreChestsLoaded());
  EXPECT_TRUE(Source().AreBlocksLoaded());
  EXPECT_TRUE(Source().AreTorchesLoaded());
  EXPECT_FALSE(Source().HasUnsavedChanges());
  EXPECT_EQ(rom_.vector(), bytes);
  EXPECT_EQ(UndoDepth(), 0u);
}

TEST_P(
    DungeonRoomTransferLifecycleTest,
    WaterCloneIntoLowerRoomAllocatesDistinctBitAndPreservesSourceAndUnopenedZone) {
  ASSERT_TRUE(zelda3::WriteWaterFillTable(
                  &rom_, {{2, 0x01, {131, 263}}, {8, 0x04, {99}}})
                  .ok());
  // Only the source is materialized here. The detached preflight must retain
  // room 8's ROM-backed zone too, rather than normalizing it away.
  auto& source = editor_->rooms()[2];
  source.SetWaterFillTile(3, 2, true);
  source.SetWaterFillTile(7, 4, true);
  source.set_water_fill_sram_bit_mask(0x01);
  source.ClearWaterFillDirty();
  core::FeatureFlags::get().dungeon.kSaveWaterFillZones = true;
  const auto bytes = rom_.vector();
  const auto plan = editor_->PreviewRoomTransfer(1, 2, {}, {kTransferWater});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->after.water.sram_bit_mask, 0x02);
  EXPECT_EQ(source.water_fill_sram_bit_mask(), 0x01);
  EXPECT_EQ(rom_.vector(), bytes);
  ASSERT_TRUE(editor_->ApplyRoomTransfer(*plan).ok());
  ASSERT_TRUE(editor_->SaveRoom(1).ok());
  const auto zones = zelda3::LoadWaterFillTable(&rom_);
  ASSERT_TRUE(zones.ok()) << zones.status();
  ASSERT_EQ(zones->size(), 3u);
  for (const auto& zone : *zones) {
    if (zone.room_id == 1)
      EXPECT_EQ(zone.sram_bit_mask, 0x02);
    if (zone.room_id == 2)
      EXPECT_EQ(zone.sram_bit_mask, 0x01);
    if (zone.room_id == 8) {
      EXPECT_EQ(zone.sram_bit_mask, 0x04);
      EXPECT_EQ(zone.fill_offsets, (std::vector<uint16_t>{99}));
    }
  }
  EXPECT_EQ(source.water_fill_sram_bit_mask(), 0x01);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_FALSE(Target().has_water_fill_zone());
  EXPECT_EQ(source.water_fill_sram_bit_mask(), 0x01);
}

// A native special-overworld (Lyra) layout repurposes the vanilla shared
// block table. Apply Room's shadow preflight and SaveRoom must leave it alone,
// exactly as DungeonEditorV2::Save() does.
TEST_P(DungeonRoomTransferLifecycleTest,
       NativeLyraLayoutRoomTransferNeverWritesSharedBlockTable) {
  constexpr int kVanillaBlocks = 0x271DE;
  constexpr int kBlockPages = 4;
  const std::array<int, kBlockPages> operands{
      zelda3::kBlocksPointer1, zelda3::kBlocksPointer2, zelda3::kBlocksPointer3,
      zelda3::kBlocksPointer4};
  ASSERT_TRUE(core::FeatureFlags::get().dungeon.kSaveBlocks);

  // Overlay the fixture's dungeon data onto a native Lyra image and point the
  // vanilla block loader slots at PC 0x271DE, preserving whatever native/torch
  // bytes already occupy that range.
  test::native_overworld::NativeDirectoryFixture native;
  std::vector<uint8_t> merged = native.bytes;
  const std::vector<uint8_t>& dungeon = rom_.vector();
  ASSERT_LE(dungeon.size(), merged.size());
  for (size_t i = 0; i < dungeon.size(); ++i) {
    ASSERT_TRUE(dungeon[i] == 0 || merged[i] == 0 || merged[i] == dungeon[i])
        << "fixture overlap at pc 0x" << std::hex << i;
    if (dungeon[i] != 0)
      merged[i] = dungeon[i];
  }
  for (int page = 0; page < kBlockPages; ++page) {
    const auto snes = PcToSnes(kVanillaBlocks + page * 0x80);
    for (int byte = 0; byte < 3; ++byte)
      merged[operands[page] + byte] = (snes >> (8 * byte)) & 0xFF;
  }
  ASSERT_TRUE(rom_.LoadFromData(merged).ok());
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(rom_.InspectLyraLayout()))
      << rom_.InspectLyraLayout().error;

  editor_ = std::make_unique<DungeonEditorV2>(&rom_);
  for (int id = 0; id < 3; ++id) {
    auto& room = editor_->rooms()[id];
    room = zelda3::LoadRoomFromRom(&rom_, id);
    room.LoadSprites();
    ASSERT_TRUE(room.AreBlocksLoaded());
    room.ClearSaveDirtyState();
  }
  viewer_ = DungeonRoomTransferTestPeer::Viewer(*editor_, 1);

  const auto bytes_before = rom_.vector();
  const auto block_table = [&] {
    std::vector<uint8_t> table(
        rom_.vector().begin() + kVanillaBlocks,
        rom_.vector().begin() + kVanillaBlocks + kBlockPages * 0x80);
    table.push_back(rom_.vector()[zelda3::kBlocksLength]);
    table.push_back(rom_.vector()[zelda3::kBlocksLength + 1]);
    return table;
  };
  const auto table_before = block_table();

  // Transfer a domain supported on native Lyra (sprites) so ValidateSaveScope
  // permits both shadow preflight (`SaveRoomImpl(1, true)`) and `SaveRoom(1)`
  // while `kSaveBlocks`, `kSaveTorches`, and `kSaveChests` remain enabled.
  const auto plan = Preview({kTransferSprites});
  ASSERT_TRUE(plan.ok()) << plan.status();
  ASSERT_TRUE(plan->changed());
  EXPECT_EQ(rom_.vector(), bytes_before);  // Preview is detached.
  EXPECT_EQ(block_table(), table_before);

  ASSERT_TRUE(editor_->ApplyRoomTransfer(*plan).ok());
  EXPECT_EQ(rom_.vector(), bytes_before);  // Apply edits the live model only.

  const auto saved = editor_->SaveRoom(1);
  ASSERT_TRUE(saved.ok()) << saved;
  EXPECT_NE(rom_.vector(), bytes_before);  // Room data itself was written.
  EXPECT_EQ(block_table(), table_before);
  EXPECT_EQ(rom_.vector()[kVanillaBlocks], table_before[0]);
}

// Another copy of the open project, edited and saved through its own editor.
std::vector<uint8_t> SavedCopy(
    const Rom& start, const std::vector<int>& changed,
    const std::function<void(int, zelda3::Room&)>& edit) {
  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(start.vector()).ok());
  DungeonEditorV2 editor(&rom);
  for (const int id : changed) {
    auto& room = editor.rooms()[id];
    room = zelda3::LoadRoomFromRom(&rom, id);
    room.LoadSprites();
    edit(id, room);
  }
  for (const int id : changed) {
    const auto status = editor.SaveRoom(id);
    EXPECT_TRUE(status.ok()) << status;
  }
  return rom.vector();
}

void AddObject(zelda3::Room& room, int x) {
  room.AddTileObject(zelda3::RoomObject(0x07, x, 44, 0, 0));
  room.MarkObjectStreamDirty();
}

void AddSprite(zelda3::Room& room) {
  room.GetSprites().emplace_back(0x41, 9, 9, 0, 0);
  room.MarkSpritesDirty();
}

TEST_P(DungeonRoomTransferLifecycleTest,
       BringInTakesOtherRoomsAndKeepsUnsavedOnes) {
  const auto base = rom_.vector();
  const auto theirs = SavedCopy(rom_, {1, 2}, [](int id, zelda3::Room& room) {
    AddObject(room, 40 + id);
    if (id == 2)
      AddSprite(room);
  });
  AddObject(Source(), 50);
  const auto mine_0 = CaptureDungeonRoomDocument(Source());
  const auto base_1 = CaptureDungeonRoomDocument(Target());
  const auto base_2 = CaptureDungeonRoomDocument(editor_->rooms()[2]);

  auto loaded = DungeonBringIn::Load(&base, theirs, *editor_);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  auto& changes = **loaded;
  ASSERT_EQ(changes.rooms().size(), 2u);
  EXPECT_EQ(changes.rooms()[0].room_id, 1);
  EXPECT_EQ(changes.rooms()[1].room_id, 2);
  EXPECT_EQ(changes.Count(BringInState::kReady), 2);
  EXPECT_EQ(rom_.vector(), base);
  EXPECT_EQ(UndoDepth(), 0u);

  const auto all = changes.BringInAll(*editor_);
  EXPECT_TRUE(all.status.ok()) << all.status;
  EXPECT_EQ(all.brought_in, 2);
  EXPECT_EQ(all.conflicts, 0);
  EXPECT_EQ(UndoDepth(), 2u);
  EXPECT_EQ(changes.Count(BringInState::kBroughtIn), 2);
  ExpectDocument(Source(), mine_0);
  EXPECT_EQ(rom_.vector(), base);

  // Undo takes back one room, and the list notices.
  ASSERT_TRUE(editor_->Undo().ok());
  ExpectDocument(editor_->rooms()[2], base_2);
  changes.Refresh(*editor_);
  EXPECT_EQ(changes.Find(2)->state(), BringInState::kReady);
  EXPECT_EQ(changes.Find(1)->state(), BringInState::kBroughtIn);

  const auto saved = editor_->Save();
  ASSERT_TRUE(saved.ok()) << saved;
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromData(rom_.vector()).ok());
  Rom before;
  ASSERT_TRUE(before.LoadFromData(base).ok());
  for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
    SCOPED_TRACE(id);
    auto now = zelda3::LoadRoomFromRom(&reopened, id);
    now.LoadSprites();
    auto then = zelda3::LoadRoomFromRom(&before, id);
    then.LoadSprites();
    const auto status =
        CompareDungeonRooms(nullptr,
                            id == 0   ? mine_0
                            : id == 1 ? *changes.Find(1)->theirs
                                      : CaptureDungeonRoomDocument(then),
                            CaptureDungeonRoomDocument(now));
    for (size_t part = 0; part < kDungeonRoomPartCount; ++part) {
      EXPECT_EQ(status.at(static_cast<DungeonRoomPart>(part)),
                BringInPartState::kSame)
          << part;
    }
  }
  EXPECT_FALSE(SameDungeonRoomDocument(base_1, *changes.Find(1)->theirs));
}

TEST_P(DungeonRoomTransferLifecycleTest, BringInAsksWhenBothChangedAPart) {
  const auto base = rom_.vector();
  const auto theirs = SavedCopy(rom_, {1}, [](int, zelda3::Room& room) {
    AddObject(room, 40);
    AddSprite(room);
  });
  AddObject(Target(), 50);
  const auto mine = CaptureDungeonRoomDocument(Target());

  auto loaded = DungeonBringIn::Load(&base, theirs, *editor_);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  auto& changes = **loaded;
  ASSERT_NE(changes.Find(1), nullptr);
  EXPECT_EQ(changes.Find(1)->state(), BringInState::kConflict);
  EXPECT_EQ(changes.Find(1)->status.at(DungeonRoomPart::kSprites),
            BringInPartState::kTheirs);
  ExpectRejectedWithoutChanges([&] { return changes.BringIn(*editor_, 1); });
  const auto all = changes.BringInAll(*editor_);
  EXPECT_EQ(all.brought_in, 0);
  EXPECT_EQ(all.conflicts, 1);
  ExpectDocument(Target(), mine);

  // Mine keeps the objects. Their sprites do not depend on that choice.
  changes.Choose(1, DungeonRoomPart::kObjects, BringInPartChoice::kMine);
  auto status = changes.BringIn(*editor_, 1);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(UndoDepth(), 1u);
  const auto mixed = CaptureDungeonRoomDocument(Target());
  EXPECT_TRUE(SameDungeonRoomPart(DungeonRoomPart::kObjects, mixed, mine));
  EXPECT_TRUE(SameDungeonRoomPart(DungeonRoomPart::kSprites, mixed,
                                  *changes.Find(1)->theirs));
  EXPECT_EQ(changes.Find(1)->state(), BringInState::kKeptMine);

  // Theirs replaces them, and Undo returns my version.
  changes.Choose(1, DungeonRoomPart::kObjects, BringInPartChoice::kTheirs);
  status = changes.BringIn(*editor_, 1);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(changes.Find(1)->state(), BringInState::kBroughtIn);
  ASSERT_TRUE(editor_->Undo().ok());
  ASSERT_TRUE(editor_->Undo().ok());
  ExpectDocument(Target(), mine);
}

// The file changed under an unsaved session: the session continues from their
// bytes and puts back what was not theirs to replace.
TEST_P(DungeonRoomTransferLifecycleTest, MovingOntoTheirFileKeepsUnsavedRooms) {
  const auto base = rom_.vector();
  const auto theirs = SavedCopy(rom_, {1, 2}, [](int, zelda3::Room& room) {
    AddObject(room, 40);
    AddSprite(room);
  });
  AddObject(Source(), 50);
  AddObject(Target(), 51);
  const auto mine_0 = CaptureDungeonRoomDocument(Source());
  const auto mine_1 = CaptureDungeonRoomDocument(Target());
  auto loaded = DungeonBringIn::Load(&base, theirs, *editor_);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  auto& changes = **loaded;

  // Room 1 is undecided, so nothing is planned.
  EXPECT_EQ(changes.PlanMoveOnto(theirs, *editor_).status().code(),
            absl::StatusCode::kFailedPrecondition);
  changes.Choose(1, DungeonRoomPart::kObjects, BringInPartChoice::kMine);
  auto keep = changes.PlanMoveOnto(theirs, *editor_);
  ASSERT_TRUE(keep.ok()) << keep.status();
  ASSERT_EQ(keep->size(), 2u);
  EXPECT_EQ(rom_.vector(), base);
  ExpectDocument(Source(), mine_0);
  ExpectDocument(Target(), mine_1);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(theirs).ok());
  DungeonEditorV2 editor(&rom);
  for (const auto& room : *keep) {
    const auto status =
        editor.ReapplyRoom(room.room_id, room.document, room.domains);
    ASSERT_TRUE(status.ok()) << status;
  }
  ASSERT_TRUE(editor.Save().ok());
  Rom reopened, before;
  ASSERT_TRUE(reopened.LoadFromData(rom.vector()).ok());
  ASSERT_TRUE(before.LoadFromData(theirs).ok());
  for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
    SCOPED_TRACE(id);
    auto now = zelda3::LoadRoomFromRom(&reopened, id);
    now.LoadSprites();
    auto then = zelda3::LoadRoomFromRom(&before, id);
    then.LoadSprites();
    const auto document = CaptureDungeonRoomDocument(now);
    const auto file = CaptureDungeonRoomDocument(then);
    EXPECT_TRUE(
        SameDungeonRoomPart(DungeonRoomPart::kObjects, document,
                            id == 0 ? mine_0 : (id == 1 ? mine_1 : file)));
    EXPECT_TRUE(SameDungeonRoomPart(DungeonRoomPart::kSprites, document, file));
  }
  // Undo steps back one kept room at a time, to their version.
  ASSERT_TRUE(editor.Undo().ok());
  ASSERT_TRUE(editor.Undo().ok());
  EXPECT_FALSE(editor.CanUndo());
}

TEST_P(DungeonRoomTransferLifecycleTest, UnsavedRoomsSurviveABackedOutMove) {
  AddObject(Source(), 50);
  const auto mine = CaptureDungeonRoomDocument(Source());
  auto rooms = CaptureUnsavedRooms(*editor_);
  ASSERT_TRUE(rooms.ok()) << rooms.status();
  ASSERT_EQ(rooms->size(), 1u);
  EXPECT_EQ(rooms->front().room_id, 0);
  ExpectDocument(Source(), rooms->front().document);
  ExpectDocument(Source(), mine);

  const auto theirs = SavedCopy(
      rom_, {1}, [](int, zelda3::Room& room) { AddObject(room, 40); });
  auto loaded = DungeonBringIn::Load(nullptr, theirs, *editor_);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  auto status = (*loaded)->BringIn(*editor_, 1);
  EXPECT_FALSE(status.ok());  // No base, so it asks.
  (*loaded)->ChooseAll(1, BringInPartChoice::kTheirs);
  status = (*loaded)->BringIn(*editor_, 1);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(UndoDepth(), 1u);
  auto history = editor_->TakeUndoHistory();
  EXPECT_FALSE(editor_->CanUndo());
  editor_->RestoreUndoHistory(std::move(history));
  EXPECT_EQ(UndoDepth(), 1u);
  EXPECT_TRUE(editor_->Undo().ok());
}

TEST_P(DungeonRoomTransferLifecycleTest, BringInWithoutABaseAlwaysAsks) {
  const auto theirs = SavedCopy(
      rom_, {2}, [](int, zelda3::Room& room) { AddObject(room, 40); });
  auto loaded = DungeonBringIn::Load(nullptr, theirs, *editor_);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  ASSERT_EQ((*loaded)->rooms().size(), 1u);
  EXPECT_FALSE((*loaded)->has_base());
  EXPECT_EQ((*loaded)->Find(2)->state(), BringInState::kConflict);
}

TEST_P(DungeonRoomTransferLifecycleTest, BringInListsARoomItCannotRead) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(rom_.vector()).ok());
  // Their room 2 points at a sprite list that never ends.
  const int sprites = (kSpritePc & ~0x7FFF) + 0x7FF0;
  ASSERT_TRUE(rom.WriteVector(sprites, std::vector<uint8_t>(0x10, 0)).ok());
  ASSERT_TRUE(
      rom.WriteWord(kSpriteTablePc + 2 * 2, PcToSnes(sprites) & 0xFFFF).ok());
  const auto base = rom_.vector();
  for (const auto* start : {&base, static_cast<decltype(&base)>(nullptr)}) {
    auto loaded = DungeonBringIn::Load(start, rom.vector(), *editor_);
    ASSERT_TRUE(loaded.ok()) << loaded.status();
    const auto* room = (*loaded)->Find(2);
    ASSERT_NE(room, nullptr);
    EXPECT_EQ(room->state(), BringInState::kUnsupported);
    EXPECT_NE(room->reason.find("could not be read"), std::string::npos);
  }
}

// A water room's save-state bit is part of the choice. It is never swapped
// for another one without saying so.
TEST_P(DungeonRoomTransferLifecycleTest, BringInTakesTheirWaterBitOrRefuses) {
  core::FeatureFlags::get().dungeon.kSaveWaterFillZones = true;
  ASSERT_TRUE(zelda3::WriteWaterFillTable(&rom_, {{1, 1, {99}}}).ok());
  DungeonRoomTransferTestPeer::ReloadWaterFillZones(*editor_);
  const auto base = rom_.vector();
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(base).ok());
  ASSERT_TRUE(zelda3::WriteWaterFillTable(&rom, {{1, 4, {99}}}).ok());
  auto loaded = DungeonBringIn::Load(&base, rom.vector(), *editor_);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  auto& changes = **loaded;
  ASSERT_EQ(changes.Count(BringInState::kReady), 1);
  auto status = changes.BringIn(*editor_, 1);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(Target().water_fill_sram_bit_mask(), 4);
  ASSERT_TRUE(editor_->Undo().ok());
  EXPECT_EQ(Target().water_fill_sram_bit_mask(), 1);

  // An unsaved room here already uses that bit.
  Source().SetWaterFillTile(3, 2, true);
  Source().set_water_fill_sram_bit_mask(4);
  ExpectRejectedWithoutChanges(
      [&] { return status = changes.BringIn(*editor_, 1); });
  EXPECT_NE(status.message().find("save-state bit $04"), std::string::npos)
      << status;
}

TEST_P(DungeonRoomTransferLifecycleTest, ReviewShowsTheirRoomWithoutEditing) {
  const auto base = rom_.vector();
  const auto theirs = SavedCopy(
      rom_, {1}, [](int, zelda3::Room& room) { AddObject(room, 40); });
  auto loaded = DungeonBringIn::Load(&base, theirs, *editor_);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  const auto mine = CaptureDungeonRoomDocument(Target());
  const auto* changes = loaded->get();
  editor_->SetRoomReview(
      [changes](int id) -> const DungeonRoomDocument* {
        const auto* room = changes->Find(id);
        return room && room->theirs ? &*room->theirs : nullptr;
      },
      "Theirs");
  EXPECT_EQ(editor_->GetRoomReviewViewer(0), nullptr);
  auto* viewer = editor_->GetRoomReviewViewer(1);
  ASSERT_NE(viewer, nullptr);
  ASSERT_NE(viewer->rooms(), nullptr);
  ExpectDocument((*viewer->rooms())[1], *changes->Find(1)->theirs);
  EXPECT_FALSE(viewer->IsObjectInteractionEnabled());
  EXPECT_EQ(editor_->GetRoomReviewViewer(1), viewer);
  ExpectDocument(Target(), mine);
  EXPECT_FALSE(editor_->HasPendingDungeonChanges());
  editor_->SetRoomReview({}, {});
  EXPECT_EQ(editor_->GetRoomReviewViewer(1), nullptr);
}

TEST_P(DungeonRoomTightSwapTest, BringInThatDoesNotFitChangesNothing) {
  const auto base = rom_.vector();
  // Their copy keeps the same rooms at other addresses, with space to grow.
  Rom loose;
  ASSERT_TRUE(loose.LoadFromData(base).ok());
  for (int id = 0; id < zelda3::kNumberOfRooms; ++id) {
    const int slot = std::min(id, 3);
    const auto stream = zelda3::ReadDungeonObjectStream(rom_, id);
    ASSERT_TRUE(stream.ok()) << stream.status();
    const auto doors =
        zelda3::DungeonObjectDoorListOffset(stream->encoded_stream);
    ASSERT_TRUE(doors.ok());
    const int pc = kObjectPc + 0x2000 + slot * 0x400;
    ASSERT_TRUE(loose.WriteVector(pc, stream->encoded_stream).ok());
    WritePointer(loose, kObjectTablePc + id * 3, pc);
    WritePointer(loose, zelda3::kDoorPointers + id * 3, pc + *doors);
  }
  const auto theirs = SavedCopy(loose, {1}, [](int, zelda3::Room& room) {
    for (int i = 0; i < 40; ++i)
      AddObject(room, 4 + i);
  });
  auto loaded = DungeonBringIn::Load(&base, theirs, *editor_);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  // Moving a room is not a change to it.
  ASSERT_EQ((*loaded)->rooms().size(), 1u);
  EXPECT_EQ((*loaded)->rooms()[0].room_id, 1);

  absl::Status refused;
  ExpectRejectedWithoutChanges(
      [&] { return refused = (*loaded)->BringIn(*editor_, 1); });
  EXPECT_NE(refused.message().find("bytes short"), std::string::npos)
      << refused;
  EXPECT_EQ((*loaded)->Find(1)->state(), BringInState::kReady);
}

INSTANTIATE_TEST_SUITE_P(ViewerModes, DungeonRoomTransferLifecycleTest,
                         ::testing::Bool(), [](const auto& param) {
                           return param.param ? "Workbench" : "Standalone";
                         });
}  // namespace
}  // namespace yaze::editor
