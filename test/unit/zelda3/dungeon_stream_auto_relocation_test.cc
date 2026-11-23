#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "core/features.h"
#include "core/project.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_editor_system.h"
#include "zelda3/dungeon/dungeon_object_editor.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::editor {

class DungeonStreamAutoRelocationTestPeer {
 public:
  static zelda3::DungeonEditorSystem* EditorSystem(DungeonEditorV2& editor) {
    return editor.dungeon_editor_system_.get();
  }

  static zelda3::Room& LoadRoom(DungeonEditorV2& editor, int room_id) {
    auto& room = editor.rooms_[room_id];
    EXPECT_TRUE(editor.room_loader_.LoadRoom(room_id, room).ok());
    return room;
  }
};

namespace {

constexpr int kObjectPointerTablePc = 0x0F8000;
constexpr int kSpritePointerTablePc = 0x048000;
constexpr int kHeaderTablePc = 0x0F6000;
constexpr int kRoom012ObjectPc = 0x100000;
constexpr int kRoom013ObjectPc = 0x10000D;
constexpr int kSharedEmptyObjectPc = 0x100200;
constexpr int kAllocationBeginPc = 0x100300;
constexpr int kAllocationEndPc = 0x100800;

constexpr int kRoom0SpritePc = 0x049000;
constexpr int kRoom012HeaderPc = 0x114000;
constexpr int kRoom013HeaderPc = 0x114020;
constexpr int kSharedHeaderPc = 0x114040;
constexpr int kChestDataPc = 0x110000;
constexpr int kSharedPotPc = 0x008000;

struct FeatureFlagsGuard {
  core::FeatureFlags::Flags prev = core::FeatureFlags::get();
  ~FeatureFlagsGuard() { core::FeatureFlags::get() = prev; }
};

void WriteLongPointer(Rom& rom, int addr, uint32_t snes_addr) {
  rom.mutable_data()[addr + 0] = snes_addr & 0xFF;
  rom.mutable_data()[addr + 1] = (snes_addr >> 8) & 0xFF;
  rom.mutable_data()[addr + 2] = (snes_addr >> 16) & 0xFF;
}

uint32_t ReadLongPointerPc(const Rom& rom, int addr) {
  const auto& data = rom.data();
  const uint32_t snes = static_cast<uint32_t>(data[addr]) |
                        (static_cast<uint32_t>(data[addr + 1]) << 8) |
                        (static_cast<uint32_t>(data[addr + 2]) << 16);
  return SnesToPc(snes);
}

void WriteEmptyObjectStream(Rom& rom, int pc_addr) {
  const std::vector<uint8_t> bytes = {
      0x00, 0x00,  // 2-byte room object header
      0xFF, 0xFF,  // end layer 0
      0xFF, 0xFF,  // end layer 1
      0xF0, 0xFF,  // door marker
      0xFF, 0xFF,  // door / layer 2 terminator
  };
  ASSERT_TRUE(rom.WriteVector(pc_addr, bytes).ok());
}

void WritePackedRoom012Stream(Rom& rom) {
  // Exact 13-byte capacity up to kRoom013ObjectPc (0x10000D):
  // 2 header bytes + 1 Type-1 object (3 bytes) + 8 terminator bytes = 13 bytes.
  zelda3::RoomObject initial_obj(0x10, 8, 8, 2, 0);
  const std::vector<uint8_t> encoded = {
      0x00, 0x00,  // header
      0xFF, 0xFF,  // end layer 0
      0xFF, 0xFF,  // end layer 1
      0xF0, 0xFF,  // door marker
      0xFF, 0xFF,  // door terminator
  };
  ASSERT_TRUE(rom.WriteVector(kRoom012ObjectPc, encoded).ok());
  zelda3::Room seeded(0x12, &rom);
  seeded.LoadObjects();
  ASSERT_TRUE(seeded.AddObject(initial_obj).ok());
  // Temporarily extend Room 0x13 pointer far away only if needed? No,
  // SaveObjects with no layout isn't needed for seeding: write the exact bytes
  // directly so Room 0x12 is tightly packed right before 0x10000D.
  const auto obj_bytes = seeded.EncodeObjects();
  ASSERT_EQ(obj_bytes.size(), 11u);
  ASSERT_TRUE(rom.WriteVector(kRoom012ObjectPc + 2, obj_bytes).ok());
  WriteLongPointer(rom, zelda3::kDoorPointers + 0x12 * 3,
                   PcToSnes(kRoom012ObjectPc + 2 + 9));
}

void SetupSyntheticPackedRom(Rom& rom) {
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());

  WriteLongPointer(rom, zelda3::kRoomObjectPointer,
                   PcToSnes(kObjectPointerTablePc));
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    WriteLongPointer(rom, kObjectPointerTablePc + room_id * 3,
                     PcToSnes(kSharedEmptyObjectPc));
    WriteLongPointer(rom, zelda3::kDoorPointers + room_id * 3,
                     PcToSnes(kSharedEmptyObjectPc + 8));
  }
  WriteEmptyObjectStream(rom, kSharedEmptyObjectPc);

  // Room 0x012 packed immediately ahead of Room 0x013.
  WriteLongPointer(rom, kObjectPointerTablePc + 0x12 * 3,
                   PcToSnes(kRoom012ObjectPc));
  WriteLongPointer(rom, kObjectPointerTablePc + 0x13 * 3,
                   PcToSnes(kRoom013ObjectPc));
  WriteEmptyObjectStream(rom, kRoom013ObjectPc);
  WriteLongPointer(rom, zelda3::kDoorPointers + 0x13 * 3,
                   PcToSnes(kRoom013ObjectPc + 8));
  WritePackedRoom012Stream(rom);

  // Sprites table
  const uint16_t sprite_table_word =
      static_cast<uint16_t>(PcToSnes(kSpritePointerTablePc));
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 0] =
      sprite_table_word & 0xFF;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] =
      (sprite_table_word >> 8) & 0xFF;
  const uint16_t sprite_word = static_cast<uint16_t>(PcToSnes(kRoom0SpritePc));
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    const int slot = kSpritePointerTablePc + room_id * 2;
    rom.mutable_data()[slot + 0] = sprite_word & 0xFF;
    rom.mutable_data()[slot + 1] = (sprite_word >> 8) & 0xFF;
  }
  rom.mutable_data()[kRoom0SpritePc + 0] = 0x00;
  rom.mutable_data()[kRoom0SpritePc + 1] = 0xFF;

  // Headers table
  WriteLongPointer(rom, zelda3::kRoomHeaderPointer, PcToSnes(kHeaderTablePc));
  rom.mutable_data()[zelda3::kRoomHeaderPointerBank] =
      (PcToSnes(kRoom012HeaderPc) >> 16) & 0xFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    const int header_pc = room_id == 0x12 ? kRoom012HeaderPc
                                          : (room_id == 0x13 ? kRoom013HeaderPc
                                                             : kSharedHeaderPc);
    const uint16_t ptr = static_cast<uint16_t>(PcToSnes(header_pc));
    rom.mutable_data()[kHeaderTablePc + room_id * 2 + 0] = ptr & 0xFF;
    rom.mutable_data()[kHeaderTablePc + room_id * 2 + 1] = (ptr >> 8) & 0xFF;
  }

  // Chests and pot items
  WriteLongPointer(rom, zelda3::kChestsDataPointer1, PcToSnes(kChestDataPc));
  rom.mutable_data()[zelda3::kChestsLengthPointer] = 0x00;
  rom.mutable_data()[zelda3::kChestsLengthPointer + 1] = 0x00;
  const uint16_t pot_ptr = static_cast<uint16_t>(PcToSnes(kSharedPotPc));
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    rom.mutable_data()[zelda3::kRoomItemsPointers + room_id * 2 + 0] =
        pot_ptr & 0xFF;
    rom.mutable_data()[zelda3::kRoomItemsPointers + room_id * 2 + 1] =
        (pot_ptr >> 8) & 0xFF;
  }
  rom.mutable_data()[kSharedPotPc + 0] = 0xFF;
  rom.mutable_data()[kSharedPotPc + 1] = 0xFF;
}

zelda3::DungeonStreamLayout MakeSyntheticObjectLayout() {
  zelda3::DungeonStreamLayout layout;
  layout.kind = zelda3::DungeonStreamKind::kObject;
  layout.pointer_table_pc = kObjectPointerTablePc;
  layout.pointer_count = zelda3::kNumberOfRooms;
  layout.pointer_encoding = zelda3::DungeonPointerEncoding::kLong24;
  layout.data_ranges = {{kRoom012ObjectPc, kAllocationEndPc}};
  layout.allocation_ranges = {{kAllocationBeginPc, kAllocationEndPc}};
  return layout;
}

TEST(DungeonStreamAutoRelocationTest,
     PackedRoom012FailsWithoutLayoutAndRelocatesViaObjectEditor) {
  Rom rom;
  SetupSyntheticPackedRom(rom);

  // Without a layout, growing packed room 0x012 must fail RESOURCE_EXHAUSTED.
  {
    zelda3::DungeonEditorSystem system(&rom);
    ASSERT_TRUE(system.Initialize().ok());
    ASSERT_TRUE(system.SetCurrentRoom(0x12).ok());
    auto object_editor = system.GetObjectEditor();
    ASSERT_NE(object_editor, nullptr);
    ASSERT_TRUE(object_editor->InsertObject(24, 24, 0x10, 2, 0).ok());

    const auto failed = object_editor->SaveRoom();
    EXPECT_EQ(failed.code(), absl::StatusCode::kResourceExhausted) << failed;
    EXPECT_EQ(ReadLongPointerPc(rom, kObjectPointerTablePc + 0x12 * 3),
              static_cast<uint32_t>(kRoom012ObjectPc));
  }

  // With a COW layout wired on DungeonEditorSystem, DungeonObjectEditor
  // receives it and relocates room 0x012 cleanly.
  zelda3::DungeonEditorSystem system(&rom);
  system.SetDungeonStreamLayouts(MakeSyntheticObjectLayout(), std::nullopt);
  ASSERT_TRUE(system.Initialize().ok());
  ASSERT_TRUE(system.SetCurrentRoom(0x12).ok());

  auto object_editor = system.GetObjectEditor();
  ASSERT_NE(object_editor, nullptr);
  ASSERT_TRUE(object_editor->object_stream_layout().has_value());
  ASSERT_TRUE(object_editor->InsertObject(24, 24, 0x10, 2, 0).ok());

  const auto saved = object_editor->SaveRoom();
  ASSERT_TRUE(saved.ok()) << saved;

  const uint32_t relocated_obj_pc =
      ReadLongPointerPc(rom, kObjectPointerTablePc + 0x12 * 3);
  const uint32_t relocated_door_pc =
      ReadLongPointerPc(rom, zelda3::kDoorPointers + 0x12 * 3);
  EXPECT_GE(relocated_obj_pc, static_cast<uint32_t>(kAllocationBeginPc));
  EXPECT_LT(relocated_obj_pc, static_cast<uint32_t>(kAllocationEndPc));
  EXPECT_GE(relocated_door_pc, relocated_obj_pc);
  EXPECT_LT(relocated_door_pc, static_cast<uint32_t>(kAllocationEndPc));

  const zelda3::Room reopened = zelda3::LoadRoomFromRom(&rom, 0x12);
  ASSERT_EQ(reopened.GetTileObjects().size(), 2u);
  EXPECT_EQ(reopened.GetTileObjects()[0].x_, 8);
  EXPECT_EQ(reopened.GetTileObjects()[0].y_, 8);
  EXPECT_EQ(reopened.GetTileObjects()[1].x_, 24);
  EXPECT_EQ(reopened.GetTileObjects()[1].y_, 24);
}

TEST(DungeonStreamAutoRelocationTest,
     PackedRoom012RelocatesViaDungeonEditorSystemSaveDungeonAndSaveRoom) {
  for (const bool use_save_dungeon : {true, false}) {
    SCOPED_TRACE(use_save_dungeon ? "SaveDungeon" : "SaveRoom");
    Rom rom;
    SetupSyntheticPackedRom(rom);

    zelda3::DungeonEditorSystem system(&rom);
    ASSERT_TRUE(system.Initialize().ok());
    system.SetDungeonStreamLayouts(MakeSyntheticObjectLayout(), std::nullopt);
    ASSERT_TRUE(system.SetCurrentRoom(0x12).ok());

    auto object_editor = system.GetObjectEditor();
    ASSERT_NE(object_editor, nullptr);
    ASSERT_TRUE(object_editor->InsertObject(24, 24, 0x10, 2, 0).ok());

    const absl::Status status =
        use_save_dungeon ? system.SaveDungeon() : system.SaveRoom(0x12);
    ASSERT_TRUE(status.ok()) << status;

    const uint32_t relocated_obj_pc =
        ReadLongPointerPc(rom, kObjectPointerTablePc + 0x12 * 3);
    const uint32_t relocated_door_pc =
        ReadLongPointerPc(rom, zelda3::kDoorPointers + 0x12 * 3);
    EXPECT_GE(relocated_obj_pc, static_cast<uint32_t>(kAllocationBeginPc));
    EXPECT_LT(relocated_obj_pc, static_cast<uint32_t>(kAllocationEndPc));
    EXPECT_GE(relocated_door_pc, relocated_obj_pc);
    EXPECT_LT(relocated_door_pc, static_cast<uint32_t>(kAllocationEndPc));

    const zelda3::Room reopened = zelda3::LoadRoomFromRom(&rom, 0x12);
    ASSERT_EQ(reopened.GetTileObjects().size(), 2u);
    EXPECT_EQ(reopened.GetTileObjects()[1].x_, 24);
    EXPECT_EQ(reopened.GetTileObjects()[1].y_, 24);
  }
}

TEST(DungeonStreamAutoRelocationTest,
     DungeonEditorV2SyncsAndClearsSystemStreamLayoutsOnProjectRebind) {
  Rom rom;
  SetupSyntheticPackedRom(rom);

  project::YazeProject with_manifest;
  ASSERT_TRUE(with_manifest.hack_manifest
                  .LoadFromString(R"json({
  "manifest_version": 2,
  "hack_name": "TestHack",
  "hack_version": "1.0",
  "dungeon_stream_regions": {
    "objects": {
      "pointer_table": "0x1F8000",
      "pointer_count": 296,
      "pointer_encoding": "long24",
      "strategy": "copy_on_write",
      "data_regions": [{"start": "0x208000", "end": "0x218000"}],
      "allocation_regions": [{"start": "0x208300", "end": "0x208800"}]
    },
    "sprites": {
      "pointer_table": "0x098000",
      "pointer_count": 296,
      "pointer_encoding": "bank16",
      "pointer_bank": "0x09",
      "strategy": "copy_on_write",
      "data_regions": [{"start": "0x099000", "end": "0x099400"}],
      "allocation_regions": [{"start": "0x099200", "end": "0x099400"}]
    }
  }
})json")
                  .ok());

  DungeonEditorV2 editor(&rom);
  EditorDependencies deps;
  deps.rom = &rom;
  deps.project = &with_manifest;
  editor.SetDependencies(deps);
  editor.Initialize();

  auto* system = DungeonStreamAutoRelocationTestPeer::EditorSystem(editor);
  ASSERT_NE(system, nullptr);
  ASSERT_TRUE(system->object_stream_layout().has_value());
  ASSERT_TRUE(system->sprite_stream_layout().has_value());
  ASSERT_TRUE(system->GetObjectEditor()->object_stream_layout().has_value());

  // Rebinding to a project without a loaded manifest must clear the layouts.
  project::YazeProject without_manifest;
  deps.project = &without_manifest;
  editor.SetDependencies(deps);
  EXPECT_FALSE(system->object_stream_layout().has_value());
  EXPECT_FALSE(system->sprite_stream_layout().has_value());
  EXPECT_FALSE(system->GetObjectEditor()->object_stream_layout().has_value());
}

TEST(DungeonStreamAutoRelocationBundleTest,
     OraclePackedRoomGrowthRelocatesToBank29AcrossEditorAndSystem) {
  const char* bundle = std::getenv("YAZE_TEST_Y1_ORACLE_BUNDLE");
  if (bundle == nullptr || bundle[0] == '\0') {
    GTEST_SKIP() << "YAZE_TEST_Y1_ORACLE_BUNDLE is not set";
  }

  FeatureFlagsGuard flags_guard;
  core::FeatureFlags::get().dungeon.kSaveObjects = true;
  core::FeatureFlags::get().dungeon.kSaveSprites = false;
  core::FeatureFlags::get().dungeon.kSaveRoomHeaders = false;
  core::FeatureFlags::get().dungeon.kSaveTorches = false;
  core::FeatureFlags::get().dungeon.kSavePits = false;
  core::FeatureFlags::get().dungeon.kSaveBlocks = false;
  core::FeatureFlags::get().dungeon.kSaveCollision = false;
  core::FeatureFlags::get().dungeon.kSaveWaterFillZones = false;
  core::FeatureFlags::get().dungeon.kSaveChests = false;
  core::FeatureFlags::get().dungeon.kSavePotItems = false;
  core::FeatureFlags::get().dungeon.kSaveEntrances = false;
  core::FeatureFlags::get().dungeon.kSavePalettes = false;

  project::YazeProject project;
  ASSERT_TRUE(project.Open(bundle).ok());
  ASSERT_TRUE(project.hack_manifest.loaded());
  const std::string rom_path = project.GetAbsolutePath(project.rom_filename);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile(rom_path).ok());
  if (project.experimental_page_tile16) {
    ASSERT_TRUE(rom::AdmitProjectExperimentalPageTile16(project, &rom));
  }

  // Keep a pristine copy loaded from the same path before saving so
  // DungeonEditorSystem::SaveRoom can also be tested independently.
  Rom system_rom;
  ASSERT_TRUE(system_rom.LoadFromFile(rom_path).ok());
  if (project.experimental_page_tile16) {
    ASSERT_TRUE(rom::AdmitProjectExperimentalPageTile16(project, &system_rom));
  }

  const auto* manifest_obj_layout =
      project.hack_manifest.GetDungeonStreamLayout(
          core::DungeonStreamType::kObjects);
  ASSERT_NE(manifest_obj_layout, nullptr);
  const uint32_t obj_table_pc = SnesToPc(manifest_obj_layout->pointer_table);
  const uint32_t initial_obj_pc =
      ReadLongPointerPc(rom, static_cast<int>(obj_table_pc + 0x12 * 3));
  constexpr uint32_t kBank29StartPc = 0x148000;  // SNES $29:8000
  constexpr uint32_t kBank29EndPc = 0x150000;    // SNES $2A:8000 (exclusive)
  ASSERT_LT(initial_obj_pc, kBank29StartPc);

  // 1. DungeonEditorV2::SaveRoom(0x12) + Rom::SaveToFile + cold reopen.
  size_t initial_object_count = 0;
  {
    DungeonEditorV2 editor(&rom);
    EditorDependencies deps;
    deps.rom = &rom;
    deps.project = &project;
    editor.SetDependencies(deps);
    editor.Initialize();

    auto* system = DungeonStreamAutoRelocationTestPeer::EditorSystem(editor);
    ASSERT_NE(system, nullptr);
    ASSERT_TRUE(system->object_stream_layout().has_value());

    auto& room = DungeonStreamAutoRelocationTestPeer::LoadRoom(editor, 0x12);
    initial_object_count = room.GetTileObjects().size();
    ASSERT_GT(initial_object_count, 0u);
    ASSERT_TRUE(room.AddObject(zelda3::RoomObject(0x54, 20, 20, 0, 0)).ok());
    ASSERT_TRUE(room.object_stream_dirty());

    const auto save_status = editor.SaveRoom(0x12);
    ASSERT_TRUE(save_status.ok()) << save_status;

    Rom::SaveSettings settings;
    settings.filename = rom_path;
    ASSERT_TRUE(rom.SaveToFile(settings).ok());
  }

  Rom reopened_rom;
  ASSERT_TRUE(reopened_rom.LoadFromFile(rom_path).ok());
  const uint32_t relocated_obj_pc = ReadLongPointerPc(
      reopened_rom, static_cast<int>(obj_table_pc + 0x12 * 3));
  const uint32_t relocated_door_pc =
      ReadLongPointerPc(reopened_rom, zelda3::kDoorPointers + 0x12 * 3);
  EXPECT_GE(relocated_obj_pc, kBank29StartPc);
  EXPECT_LT(relocated_obj_pc, kBank29EndPc);
  EXPECT_GE(relocated_door_pc, kBank29StartPc);
  EXPECT_LT(relocated_door_pc, kBank29EndPc);
  std::printf(
      "Oracle Room 0x012 relocated: obj PC 0x%06X -> 0x%06X (SNES $%06X), "
      "door PC -> 0x%06X\n",
      initial_obj_pc, relocated_obj_pc, PcToSnes(relocated_obj_pc),
      relocated_door_pc);

  const zelda3::Room reopened_room =
      zelda3::LoadRoomFromRom(&reopened_rom, 0x12);
  ASSERT_EQ(reopened_room.GetTileObjects().size(), initial_object_count + 1);
  const zelda3::RoomObject* found = nullptr;
  for (const auto& obj : reopened_room.GetTileObjects()) {
    if (obj.id_ == 0x54 && obj.x_ == 20 && obj.y_ == 20 &&
        obj.GetLayerValue() == 0) {
      found = &obj;
    }
  }
  ASSERT_NE(found, nullptr) << "Appended 0x54 object missing after cold reopen";

  // 2. Also prove DungeonEditorSystem::SaveRoom(0x12) relocates cleanly on the
  //    real Oracle ROM when given the same manifest COW layout.
  {
    DungeonEditorV2 editor(&system_rom);
    EditorDependencies deps;
    deps.rom = &system_rom;
    deps.project = &project;
    editor.SetDependencies(deps);
    editor.Initialize();

    auto* system = DungeonStreamAutoRelocationTestPeer::EditorSystem(editor);
    ASSERT_NE(system, nullptr);
    ASSERT_TRUE(system->SetCurrentRoom(0x12).ok());
    auto object_editor = system->GetObjectEditor();
    ASSERT_NE(object_editor, nullptr);
    auto* sys_room = object_editor->GetMutableRoom();
    ASSERT_NE(sys_room, nullptr);
    ASSERT_TRUE(
        sys_room->AddObject(zelda3::RoomObject(0x54, 22, 22, 0, 0)).ok());

    const auto sys_save = system->SaveRoom(0x12);
    ASSERT_TRUE(sys_save.ok()) << sys_save;

    const uint32_t sys_obj_pc = ReadLongPointerPc(
        system_rom, static_cast<int>(obj_table_pc + 0x12 * 3));
    EXPECT_GE(sys_obj_pc, kBank29StartPc);
    EXPECT_LT(sys_obj_pc, kBank29EndPc);

    const zelda3::Room sys_reopened =
        zelda3::LoadRoomFromRom(&system_rom, 0x12);
    EXPECT_EQ(sys_reopened.GetTileObjects().size(), initial_object_count + 1);
  }
}

}  // namespace
}  // namespace yaze::editor
