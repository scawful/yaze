#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/write_fence.h"
#include "test_utils/expanded_entrance_fixture.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_block_codec.h"
#include "zelda3/dungeon/dungeon_design_audit.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_default_entrance.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_links.h"

namespace yaze {
namespace zelda3 {
namespace test {

class DungeonSaveTest : public ::testing::Test {
 protected:
  struct TestChestRecord {
    uint16_t room_id;
    uint8_t item;
    bool big;
  };

  static constexpr int kChestDataPc = 0x110000;
  static constexpr int kPotRoom0Pc = 0x008000;
  static constexpr int kPotRoom1Pc = 0x008020;
  static constexpr int kPotRoom2Pc = 0x008040;
  static constexpr int kPitDataPc = 0x112000;
  static constexpr int kBlocksRegion1Pc = 0x113000;
  static constexpr int kBlocksRegion2Pc = 0x113080;
  static constexpr int kBlocksRegion3Pc = 0x113100;
  static constexpr int kBlocksRegion4Pc = 0x113180;

  void SetUp() override {
    rom_ = std::make_unique<Rom>();
    // Create a minimal ROM for testing (2MB)
    std::vector<uint8_t> dummy_data(0x200000, 0);
    rom_->LoadFromData(dummy_data);

    SetupRoomObjectPointers();
    SetupSpritePointers();

    room_ = std::make_unique<Room>(0, rom_.get());
  }

  void SetupRoomObjectPointers() {
    // 1. Setup kRoomObjectPointer (0x874C) to point to our table at 0xF8000
    // The code reads 3 bytes from kRoomObjectPointer
    // int object_pointer = (rom_data[room_object_pointer + 2] << 16) + ...
    // We want object_pointer to be 0xF8000 (PC address)
    // 0xF8000 is 1F:8000 in LoROM (Bank 1F)
    // So we write 00 80 1F at 0x874C
    int ptr_loc = kRoomObjectPointer;
    rom_->mutable_data()[ptr_loc] = 0x00;
    rom_->mutable_data()[ptr_loc + 1] = 0x80;
    rom_->mutable_data()[ptr_loc + 2] = 0x1F;

    // 2. Setup Room 0 pointer at 0xF8000
    // We want Room 0 data to be at 0x100000 (Bank 20, PC 0x100000)
    // 0x100000 is 20:8000 in LoROM
    // Write 00 80 20 at 0xF8000
    int table_loc = 0xF8000;
    rom_->mutable_data()[table_loc] = 0x00;
    rom_->mutable_data()[table_loc + 1] = 0x80;
    rom_->mutable_data()[table_loc + 2] = 0x20;

    // 3. Setup Room 1 pointer at 0xF8003 (for size calculation)
    // We want Room 0 to have 0x100 bytes of space
    // So Room 1 starts at 0x100100 (20:8100)
    // Write 00 81 20 at 0xF8003
    rom_->mutable_data()[table_loc + 3] = 0x00;
    rom_->mutable_data()[table_loc + 4] = 0x81;
    rom_->mutable_data()[table_loc + 5] = 0x20;

    // 4. Seed Room 0 object data at 0x100000.
    //
    // Room::LoadObjects expects the room pointer table to point directly at the
    // 2-byte room header (floor gfx/layout). The object stream begins at +2.
    const int room_data_loc = 0x100000;
    rom_->mutable_data()[room_data_loc + 0] = 0x00;  // floor gfx nibble data
    rom_->mutable_data()[room_data_loc + 1] = 0x00;  // layout/flags

    // 5. Provide a valid empty object stream so LoadObjects doesn't scan zeros.
    // Format: layer0 terminator, layer1 terminator, door marker, door terminator.
    const int objects_start = room_data_loc + 2;
    std::vector<uint8_t> empty = {
        0xFF, 0xFF,  // end layer0
        0xFF, 0xFF,  // end layer1
        0xF0, 0xFF,  // door marker ($FFF0)
        0xFF, 0xFF,  // door terminator ($FFFF) (also end layer2)
    };
    ASSERT_TRUE(rom_->WriteVector(objects_start, empty).ok());
  }

  void SetupSpritePointers() {
    // 1. Setup kRoomsSpritePointer (0x4C298)
    // Points to table in Bank 09. Let's put table at 0x48000 (09:8000)
    int ptr_loc = kRoomsSpritePointer;
    rom_->mutable_data()[ptr_loc] = 0x00;
    rom_->mutable_data()[ptr_loc + 1] = 0x80;
    // Bank is hardcoded to 0x09 in code, so we only write low 2 bytes.

    // 2. Setup Sprite Pointer Table at 0x48000 (09:8000)
    // Room 0 pointer -> sprite list at 0x49000 (09:9000)
    // Write 00 90 at 0x48000
    int table_loc = 0x48000;
    rom_->mutable_data()[table_loc] = 0x00;
    rom_->mutable_data()[table_loc + 1] = 0x90;

    // Room 1 pointer at 0x48002 (for size calculation)
    // Let's give 0x50 bytes for sprites.
    // Next room at 0x49050 (09:9050)
    // Write 50 90 at 0x48002
    rom_->mutable_data()[table_loc + 2] = 0x50;
    rom_->mutable_data()[table_loc + 3] = 0x90;

    // 3. Setup Sprite Data at 0x49000
    // Sortsprite byte (0 or 1)
    rom_->mutable_data()[0x49000] = 0x00;
    // End of sprites (0xFF)
    rom_->mutable_data()[0x49001] = 0xFF;
  }

  void SetSpriteRoomPointer(int room_id, int pc_addr) {
    const uint16_t pointer = static_cast<uint16_t>(PcToSnes(pc_addr));
    const int table_loc = 0x48000 + room_id * 2;
    rom_->mutable_data()[table_loc] = pointer & 0xFF;
    rom_->mutable_data()[table_loc + 1] = (pointer >> 8) & 0xFF;
  }

  int GetSpriteRoomPointer(int room_id) const {
    const int table_loc = 0x48000 + room_id * 2;
    const uint16_t pointer =
        (static_cast<uint16_t>(rom_->data()[table_loc + 1]) << 8) |
        rom_->data()[table_loc];
    return static_cast<int>(SnesToPc(0x090000 | pointer));
  }

  void WriteLongPointer(int addr, uint32_t snes_addr) {
    rom_->mutable_data()[addr + 0] = snes_addr & 0xFF;
    rom_->mutable_data()[addr + 1] = (snes_addr >> 8) & 0xFF;
    rom_->mutable_data()[addr + 2] = (snes_addr >> 16) & 0xFF;
  }

  void SetObjectRoomPointer(int room_id, int pc_addr) {
    WriteLongPointer(0xF8000 + room_id * 3, PcToSnes(pc_addr));
  }

  int GetObjectRoomPointer(int room_id) const {
    const int pointer_slot = 0xF8000 + room_id * 3;
    const uint32_t pointer =
        (static_cast<uint32_t>(rom_->data()[pointer_slot + 2]) << 16) |
        (static_cast<uint32_t>(rom_->data()[pointer_slot + 1]) << 8) |
        rom_->data()[pointer_slot];
    return static_cast<int>(SnesToPc(pointer));
  }

  int GetDoorPointer(int room_id) const {
    const int pointer_slot = kDoorPointers + room_id * 3;
    const uint32_t pointer =
        (static_cast<uint32_t>(rom_->data()[pointer_slot + 2]) << 16) |
        (static_cast<uint32_t>(rom_->data()[pointer_slot + 1]) << 8) |
        rom_->data()[pointer_slot];
    return static_cast<int>(SnesToPc(pointer));
  }

  void WriteEmptyObjectStream(int pc_addr, uint8_t header0 = 0,
                              uint8_t header1 = 0) {
    const std::vector<uint8_t> bytes = {
        header0, header1, 0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF,
    };
    ASSERT_TRUE(rom_->WriteVector(pc_addr, bytes).ok());
  }

  void InstallCompiledD4ObjectHook(uint32_t table_snes = 0x1F8000) {
    auto data = rom_->vector();
    data.resize(0x400000);
    ASSERT_TRUE(rom_->LoadFromData(data).ok());
    ASSERT_TRUE(rom_->WriteVector(0x8745, {0x22, 0x00, 0x80, 0x50, 0xEA, 0xEA,
                                           0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA})
                    .ok());
    ASSERT_TRUE(rom_->WriteVector(
                        0x280000,
                        {0xAF, 0xA0, 0x00, 0x7E, 0xC9, 0x25, 0x00, 0xF0, 0x12,
                         0xC9, 0x37, 0x00, 0xF0, 0x35, 0xBF, 0x01, 0x80, 0x1F,
                         0x85, 0xB8, 0xBF, 0x00, 0x80, 0x1F, 0x85, 0xB7, 0x6B})
                    .ok());
    WriteLongPointer(0x28000F, table_snes + 1);
    WriteLongPointer(0x280015, table_snes);
  }

  // The three-room revision also dispatches room $26.
  void InstallCompiledThreeRoomD4ObjectHook(uint32_t table_snes = 0x1F8000) {
    auto data = rom_->vector();
    data.resize(0x400000);
    ASSERT_TRUE(rom_->LoadFromData(data).ok());
    ASSERT_TRUE(rom_->WriteVector(0x8745, {0x22, 0x00, 0x80, 0x50, 0xEA, 0xEA,
                                           0xEA, 0xEA, 0xEA, 0xEA, 0xEA, 0xEA})
                    .ok());
    ASSERT_TRUE(
        rom_->WriteVector(0x280000,
                          {0xAF, 0xA0, 0x00, 0x7E, 0xC9, 0x25, 0x00, 0xF0,
                           0x17, 0xC9, 0x26, 0x00, 0xF0, 0x3A, 0xC9, 0x37,
                           0x00, 0xF0, 0x59, 0xBF, 0x01, 0x80, 0x1F, 0x85,
                           0xB8, 0xBF, 0x00, 0x80, 0x1F, 0x85, 0xB7, 0x6B})
            .ok());
    WriteLongPointer(0x280014, table_snes + 1);
    WriteLongPointer(0x28001A, table_snes);
  }

  void InstallCompiledFourRoomObjectHook() {
    InstallCompiledThreeRoomD4ObjectHook();
    ASSERT_TRUE(
        rom_->WriteVector(
                0x280000,
                {0xAF, 0xA0, 0x00, 0x7E, 0xC9, 0x25, 0x00, 0xF0, 0x1C, 0xC9,
                 0x26, 0x00, 0xF0, 0x3F, 0xC9, 0x37, 0x00, 0xF0, 0x5E, 0xC9,
                 0x36, 0x00, 0xF0, 0x75, 0xBF, 0x01, 0x80, 0x1F, 0x85, 0xB8,
                 0xBF, 0x00, 0x80, 0x1F, 0x85, 0xB7, 0x6B})
            .ok());
    ASSERT_TRUE(rom_->WriteVector(0x28008D, {0x5C, 0x09, 0xC0, 0x6F}).ok());
  }

  DungeonStreamLayout MakeObjectLayout(DungeonStreamPcRange allocation = {
                                           0x100200, 0x100400}) const {
    DungeonStreamLayout layout;
    layout.kind = DungeonStreamKind::kObject;
    layout.pointer_table_pc = 0xF8000;
    layout.pointer_count = 2;
    layout.pointer_encoding = DungeonPointerEncoding::kLong24;
    layout.data_ranges = {{0x100000, 0x100400}};
    layout.allocation_ranges = {allocation};
    return layout;
  }

  DungeonStreamLayout MakeSpriteLayout(DungeonStreamPcRange allocation = {
                                           0x49200, 0x49300}) const {
    DungeonStreamLayout layout;
    layout.kind = DungeonStreamKind::kSprite;
    layout.pointer_table_pc = 0x48000;
    layout.pointer_count = 2;
    layout.pointer_encoding = DungeonPointerEncoding::kFixedBank16;
    layout.pointer_bank = 0x09;
    layout.data_ranges = {{0x49000, 0x49300}};
    layout.allocation_ranges = {allocation};
    return layout;
  }

  void SetupChestTable() {
    WriteLongPointer(kChestsDataPointer1, PcToSnes(kChestDataPc));
    rom_->mutable_data()[kChestsLengthPointer] = 0x00;
    rom_->mutable_data()[kChestsLengthPointer + 1] = 0x00;
    std::fill_n(rom_->mutable_data() + kChestDataPc, kChestTableCapacityBytes,
                0x00);
  }

  void SeedChestEntry(int room_id, uint8_t chest_id, bool big) {
    const uint16_t word = static_cast<uint16_t>(room_id) | (big ? 0x8000 : 0);
    rom_->mutable_data()[kChestsLengthPointer] = kChestTableRecordSize;
    rom_->mutable_data()[kChestsLengthPointer + 1] = 0x00;
    rom_->mutable_data()[kChestDataPc + 0] = word & 0xFF;
    rom_->mutable_data()[kChestDataPc + 1] = (word >> 8) & 0xFF;
    rom_->mutable_data()[kChestDataPc + 2] = chest_id;
  }

  void SeedChestRecords(std::initializer_list<TestChestRecord> records) {
    ASSERT_LE(records.size(), static_cast<size_t>(kChestTableCapacityRecords));
    const uint16_t byte_length = static_cast<uint16_t>(
        records.size() * static_cast<size_t>(kChestTableRecordSize));
    rom_->mutable_data()[kChestsLengthPointer] = byte_length & 0xFF;
    rom_->mutable_data()[kChestsLengthPointer + 1] = byte_length >> 8;
    int offset = kChestDataPc;
    for (const TestChestRecord& record : records) {
      const uint16_t word =
          record.room_id | (record.big ? static_cast<uint16_t>(0x8000) : 0);
      rom_->mutable_data()[offset++] = word & 0xFF;
      rom_->mutable_data()[offset++] = (word >> 8) & 0xFF;
      rom_->mutable_data()[offset++] = record.item;
    }
  }

  void SetupPotItemTable() {
    const uint16_t room0_ptr = static_cast<uint16_t>(PcToSnes(kPotRoom0Pc));
    const uint16_t room1_ptr = static_cast<uint16_t>(PcToSnes(kPotRoom1Pc));
    const uint16_t room2_ptr = static_cast<uint16_t>(PcToSnes(kPotRoom2Pc));

    rom_->mutable_data()[kRoomItemsPointers + 0] = room0_ptr & 0xFF;
    rom_->mutable_data()[kRoomItemsPointers + 1] = (room0_ptr >> 8) & 0xFF;
    rom_->mutable_data()[kRoomItemsPointers + 2] = room1_ptr & 0xFF;
    rom_->mutable_data()[kRoomItemsPointers + 3] = (room1_ptr >> 8) & 0xFF;
    rom_->mutable_data()[kRoomItemsPointers + 4] = room2_ptr & 0xFF;
    rom_->mutable_data()[kRoomItemsPointers + 5] = (room2_ptr >> 8) & 0xFF;

    rom_->mutable_data()[kPotRoom0Pc + 0] = 0xFF;
    rom_->mutable_data()[kPotRoom0Pc + 1] = 0xFF;
    rom_->mutable_data()[kPotRoom1Pc + 0] = 0xFF;
    rom_->mutable_data()[kPotRoom1Pc + 1] = 0xFF;
    rom_->mutable_data()[kPotRoom2Pc + 0] = 0xFF;
    rom_->mutable_data()[kPotRoom2Pc + 1] = 0xFF;
  }

  void SetupSharedPotItemTable() {
    rom_->mutable_data()[kPotRoom0Pc + 0] = 0xFF;
    rom_->mutable_data()[kPotRoom0Pc + 1] = 0xFF;
    for (int room_id = 0; room_id < kNumberOfRooms; ++room_id) {
      SetPotRoomPointer(room_id, kPotRoom0Pc);
    }
  }

  DungeonStreamLayout MakePotRepackLayout(
      DungeonStreamPcRange allocation) const {
    DungeonStreamLayout layout;
    layout.kind = DungeonStreamKind::kPotItem;
    layout.pointer_table_pc = kRoomItemsPointers;
    layout.pointer_count = kNumberOfRooms;
    layout.pointer_encoding = DungeonPointerEncoding::kFixedBank16;
    layout.pointer_bank = 0x01;
    layout.data_ranges = {
        {kPotRoom0Pc, kRoomItemsPointers},
        {kRoomItemsPointers + kNumberOfRooms * 2, 0x010000},
    };
    layout.allocation_ranges = {allocation};
    return layout;
  }

  void SetPotRoomPointer(int room_id, int pc_addr) {
    const uint16_t pointer = static_cast<uint16_t>(PcToSnes(pc_addr));
    const int ptr_off = kRoomItemsPointers + room_id * 2;
    rom_->mutable_data()[ptr_off] = pointer & 0xFF;
    rom_->mutable_data()[ptr_off + 1] = (pointer >> 8) & 0xFF;
  }

  int GetPotRoomPointer(int room_id) const {
    const int ptr_off = kRoomItemsPointers + room_id * 2;
    const uint16_t pointer =
        static_cast<uint16_t>(rom_->data()[ptr_off]) |
        (static_cast<uint16_t>(rom_->data()[ptr_off + 1]) << 8);
    return static_cast<int>(SnesToPc(0x010000u | pointer));
  }

  void SeedPotItemBytes(int pc_addr, std::initializer_list<uint8_t> bytes) {
    std::copy(bytes.begin(), bytes.end(), rom_->mutable_data() + pc_addr);
  }

  void SetupPitRegion() {
    // `kPitCount` is the LDX.w immediate (the maximum X offset, NOT a
    // byte count). max_offset = 0x00 → single 2-byte entry at offset 0.
    // See `RoomsWithPitDamage table format pins` in
    // `test/integration/zelda3/dungeon_save_region_test.cc`.
    WriteLongPointer(kPitPointer, PcToSnes(kPitDataPc));
    rom_->mutable_data()[kPitCount - 1] = 0xA2;
    rom_->mutable_data()[kPitCount] = 0x00;
    rom_->mutable_data()[kPitCount + 1] = 0x00;
    rom_->mutable_data()[kPitCount + 2] = 0xA5;
    rom_->mutable_data()[kPitCount + 3] = 0xA0;
    rom_->mutable_data()[kPitPointer - 1] = 0xDF;
    rom_->mutable_data()[kPitDataPc + 0] = 0x34;
    rom_->mutable_data()[kPitDataPc + 1] = 0x12;
  }

  void SetupBlockRegions() {
    SeedBlockLoaderOperand(kBlocksPointer1);
    SeedBlockLoaderOperand(kBlocksPointer2);
    SeedBlockLoaderOperand(kBlocksPointer3);
    SeedBlockLoaderOperand(kBlocksPointer4);

    WriteLongPointer(kBlocksPointer1, PcToSnes(kBlocksRegion1Pc));
    WriteLongPointer(kBlocksPointer2, PcToSnes(kBlocksRegion2Pc));
    WriteLongPointer(kBlocksPointer3, PcToSnes(kBlocksRegion3Pc));
    WriteLongPointer(kBlocksPointer4, PcToSnes(kBlocksRegion4Pc));

    rom_->mutable_data()[kBlocksLength] = 0x04;
    rom_->mutable_data()[kBlocksLength + 1] = 0x00;

    rom_->mutable_data()[kBlocksRegion1Pc + 0] = 0xAA;
    rom_->mutable_data()[kBlocksRegion1Pc + 1] = 0xBB;
    rom_->mutable_data()[kBlocksRegion1Pc + 2] = 0xCC;
    rom_->mutable_data()[kBlocksRegion1Pc + 3] = 0xDD;
  }

  void SetupVanillaBlockRegions(int entry_count) {
    // USDASM $04F1DE..$04F36A: 99 four-byte records immediately precede
    // SpecialUnderworldObjects_torch, unlike SetupBlockRegions' roomy layout.
    constexpr int kVanillaBlockDataPc = 0x271DE;
    static_assert(kTorchData - kVanillaBlockDataPc == 99 * 4);
    const std::array<int, 4> operands = {kBlocksPointer1, kBlocksPointer2,
                                         kBlocksPointer3, kBlocksPointer4};
    for (size_t page = 0; page < operands.size(); ++page) {
      SeedBlockLoaderOperand(operands[page]);
      WriteLongPointer(operands[page],
                       PcToSnes(kVanillaBlockDataPc + page * 0x80));
    }
    ASSERT_TRUE(rom_->WriteWord(kBlocksLength, entry_count * 4).ok());
    for (int index = 0; index < entry_count; ++index) {
      const auto entry =
          EncodePushableBlockEntry({0, static_cast<uint8_t>(index % 64),
                                    static_cast<uint8_t>((index * 3) % 64),
                                    static_cast<uint8_t>(index % 2), 0});
      ASSERT_TRUE(rom_->WriteVector(kVanillaBlockDataPc + index * 4,
                                    {entry.b1, entry.b2, entry.b3, entry.b4})
                      .ok());
    }
    std::fill_n(rom_->mutable_data() + kTorchData, 0x120, 0xD7);
    ASSERT_TRUE(rom_->WriteWord(kTorchesLengthPointer, 6).ok());
    ASSERT_TRUE(
        rom_->WriteVector(kTorchData, {0x43, 0, 0xAA, 3, 0xFF, 0xFF}).ok());
  }

  void SeedBlockLoaderOperand(int operand_pc) {
    rom_->mutable_data()[operand_pc - 1] = 0xBF;  // LDA.l operand,X
    rom_->mutable_data()[operand_pc + 3] = 0x9D;  // STA.w addr,X
  }

  static RoomObject MakePushableBlock(int px, int py, int draw_layer,
                                      int behavior_layer = 0) {
    RoomObject block(0x0E00, px, py, 0, draw_layer);
    block.set_options(ObjectOption::Block);
    block.set_block_behavior_layer(behavior_layer);
    return block;
  }

  std::unique_ptr<Rom> rom_;
  std::unique_ptr<Room> room_;
};

TEST_F(DungeonSaveTest, CompiledD4InspectionLoadsOriginalObjectsReadOnly) {
  ASSERT_TRUE(
      rom_->WriteVector(0x100000, {0x21, 0x04, 0xC4, 0x0C, 0x05, 0xFF, 0xFF,
                                   0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF})
          .ok());
  Room legacy(0, rom_.get());
  legacy.LoadObjects();
  ASSERT_EQ(legacy.GetTileObjects().size(), 1u);
  const auto legacy_size = CalculateRoomSize(rom_.get(), 0);

  const auto expected = ReadDungeonObjectStream(*rom_, 0);
  ASSERT_TRUE(expected.ok()) << expected.status();
  InstallCompiledD4ObjectHook();
  const auto before = rom_->vector();
  const auto stream = InspectDungeonObjectStream(*rom_, 0);
  ASSERT_TRUE(stream.ok()) << stream.status();
  EXPECT_EQ(stream->encoded_stream, expected->encoded_stream);
  EXPECT_EQ(stream->pointer_slot_pc, expected->pointer_slot_pc);
  EXPECT_EQ(stream->data_pc, expected->data_pc);
  Room compiled(0, rom_.get());
  compiled.LoadObjects();
  ASSERT_EQ(compiled.GetTileObjects().size(), 1u);
  const auto& object = compiled.GetTileObjects().front();
  EXPECT_EQ(object.id_, 5);
  EXPECT_EQ(object.x(), 49);
  EXPECT_EQ(object.y(), 3);
  EXPECT_EQ(compiled.floor1(), legacy.floor1());
  const auto compiled_size = CalculateRoomSize(rom_.get(), 0);
  EXPECT_EQ(compiled_size.room_size_pointer, legacy_size.room_size_pointer);
  EXPECT_EQ(compiled_size.room_size, legacy_size.room_size);
  EXPECT_EQ(rom_->vector(), before);
}

TEST_F(DungeonSaveTest, CompiledD4InspectionRejectsMalformedHookAndHelper) {
  InstallCompiledD4ObjectHook();
  const auto valid = rom_->vector();
  for (int offset : {0x8745, 0x8747, 0x8749, 0x8750, 0x280000, 0x280008,
                     0x28000F, 0x280012, 0x28001A}) {
    SCOPED_TRACE(offset);
    auto malformed = valid;
    malformed[offset] ^= 1;
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(malformed).ok());
    Room room(0, &rom);
    room.LoadObjects();
    EXPECT_TRUE(room.GetTileObjects().empty());
    EXPECT_EQ(CalculateRoomSize(&rom, 0).room_size_pointer, 0);
    EXPECT_FALSE(InspectDungeonObjectStream(rom, 0).ok());
    EXPECT_EQ(rom.vector(), malformed);
  }
}

TEST_F(DungeonSaveTest, CompiledD4InspectionRejectsUnmappedOrTruncatedTable) {
  for (uint32_t table : {0x7E8000u, 0x7F8000u, 0x510000u, 0x7FFFF0u}) {
    SCOPED_TRACE(table);
    InstallCompiledD4ObjectHook(table);
    const auto before = rom_->vector();
    Room room(0, rom_.get());
    room.LoadObjects();
    EXPECT_TRUE(room.GetTileObjects().empty());
    EXPECT_EQ(CalculateRoomSize(rom_.get(), 0).room_size_pointer, 0);
    EXPECT_EQ(rom_->vector(), before);
  }
}

TEST_F(DungeonSaveTest, CompiledD4InspectionRejectsInvalidStreamPointer) {
  InstallCompiledD4ObjectHook();
  for (uint32_t pointer : {0x000000u, 0x7E8000u, 0x7F8000u}) {
    WriteLongPointer(0xF8000, pointer);
    const auto before = rom_->vector();
    Room room(0, rom_.get());
    room.LoadObjects();
    EXPECT_TRUE(room.GetTileObjects().empty());
    EXPECT_EQ(CalculateRoomSize(rom_.get(), 0).room_size, 0);
    EXPECT_EQ(rom_->vector(), before);
  }
}

TEST_F(DungeonSaveTest, CompiledD4InspectionDoesNotGuessDynamicWaterState) {
  InstallCompiledD4ObjectHook();
  const auto stream = InspectDungeonObjectStream(*rom_, 0x25);
  EXPECT_TRUE(absl::IsFailedPrecondition(stream.status()));
  EXPECT_NE(stream.status().message().find("explicit runtime water state"),
            std::string_view::npos);
  for (int id : {0x25, 0x37}) {
    Room room(id, rom_.get());
    room.LoadObjects();
    EXPECT_TRUE(room.GetTileObjects().empty());
    EXPECT_EQ(CalculateRoomSize(rom_.get(), id).room_size_pointer, 0);
  }
}

TEST_F(DungeonSaveTest, CompiledThreeRoomD4InspectionLoadsAndRefusesRoom26) {
  ASSERT_TRUE(
      rom_->WriteVector(0x100000, {0x21, 0x04, 0xC4, 0x0C, 0x05, 0xFF, 0xFF,
                                   0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF})
          .ok());
  InstallCompiledThreeRoomD4ObjectHook();
  const auto valid = rom_->vector();
  Room compiled(0, rom_.get());
  compiled.LoadObjects();
  ASSERT_EQ(compiled.GetTileObjects().size(), 1u);
  EXPECT_EQ(compiled.GetTileObjects().front().id_, 5);
  for (int id : {0x25, 0x26, 0x37}) {
    SCOPED_TRACE(id);
    Room room(id, rom_.get());
    room.LoadObjects();
    EXPECT_TRUE(room.GetTileObjects().empty());
    EXPECT_EQ(CalculateRoomSize(rom_.get(), id).room_size_pointer, 0);
  }
  // A changed branch offset or fallback byte is not a known layout.
  for (int offset :
       {0x280008, 0x28000D, 0x280012, 0x280013, 0x280018, 0x28001F}) {
    SCOPED_TRACE(offset);
    auto malformed = valid;
    malformed[offset] ^= 1;
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(malformed).ok());
    Room room(0, &rom);
    room.LoadObjects();
    EXPECT_TRUE(room.GetTileObjects().empty());
  }
  EXPECT_EQ(rom_->vector(), valid);
}

TEST_F(DungeonSaveTest, FourRoomDispatcherPreservesOrdinaryStreamsReadOnly) {
  ASSERT_TRUE(
      rom_->WriteVector(0x100000, {0x21, 0x04, 0xC4, 0x0C, 0x05, 0xFF, 0xFF,
                                   0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF})
          .ok());
  const auto expected = InspectDungeonObjectStream(*rom_, 0);
  ASSERT_TRUE(expected.ok()) << expected.status();
  InstallCompiledFourRoomObjectHook();
  const auto before = rom_->vector();
  const auto actual = InspectDungeonObjectStream(*rom_, 0);
  ASSERT_TRUE(actual.ok()) << actual.status();
  EXPECT_EQ(actual->encoded_stream, expected->encoded_stream);
  EXPECT_EQ(actual->pointer_slot_pc, expected->pointer_slot_pc);
  auto room = LoadRoomFromRom(rom_.get(), 0);
  ASSERT_TRUE(room.object_load_status().ok()) << room.object_load_status();
  EXPECT_TRUE(room.IsLoaded());
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  EXPECT_EQ(room.GetTileObjects().front().id_, 5);
  EXPECT_FALSE(ResolveRoomObjectTableForAuthoring(*rom_, 0).ok());
  EXPECT_EQ(rom_->vector(), before);
}

TEST_F(DungeonSaveTest, FourRoomDispatcherRefusesEveryStateDependentRoom) {
  InstallCompiledFourRoomObjectHook();
  const auto before = rom_->vector();
  for (int id : {0x25, 0x26, 0x37, 0x36}) {
    SCOPED_TRACE(id);
    const auto stream = InspectDungeonObjectStream(*rom_, id);
    EXPECT_TRUE(absl::IsFailedPrecondition(stream.status()));
    EXPECT_NE(stream.status().message().find("explicit runtime water state"),
              std::string_view::npos);
    auto room = LoadRoomFromRom(rom_.get(), id);
    EXPECT_EQ(room.object_load_status(), stream.status());
    EXPECT_FALSE(room.AreObjectsLoaded());
    EXPECT_FALSE(room.IsLoaded());
    EXPECT_FALSE(LoadDungeonDesignRoomInput(rom_.get(), id).ok());
  }
  EXPECT_EQ(rom_->vector(), before);
}

TEST_F(DungeonSaveTest,
       FourRoomDispatcherRejectsMalformedFourthArmAndRecovers) {
  InstallCompiledFourRoomObjectHook();
  const auto valid = rom_->vector();
  for (int offset : {0x280014, 0x280017, 0x280018, 0x28008D, 0x280090}) {
    SCOPED_TRACE(offset);
    auto malformed = valid;
    // Wrong room, branch displacement, fallback, jump opcode or WRAM target.
    malformed[offset] = offset == 0x280090 ? 0x7E : (malformed[offset] ^ 1);
    ASSERT_TRUE(rom_->LoadFromData(malformed).ok());
    auto room = LoadRoomFromRom(rom_.get(), 0);
    EXPECT_TRUE(absl::IsFailedPrecondition(room.object_load_status()));
    EXPECT_FALSE(room.IsLoaded());
    EXPECT_FALSE(LoadDungeonDesignRoomInput(rom_.get(), 0).ok());
    ASSERT_TRUE(rom_->LoadFromData(valid).ok());
    room.LoadObjects();
    EXPECT_TRUE(room.object_load_status().ok()) << room.object_load_status();
    EXPECT_TRUE(room.AreObjectsLoaded());
  }
}

TEST_F(DungeonSaveTest, TwoRoomD4ReservoirLetsSpillwayUseTheOrdinaryTable) {
  SetObjectRoomPointer(0x37, 0x100000);
  const auto expected = InspectDungeonObjectStream(*rom_, 0x37);
  ASSERT_TRUE(expected.ok()) << expected.status();
  InstallCompiledD4ObjectHook();
  // This revision compares the second arm against the reservoir ($26).
  constexpr int kSecondRoomOperand = 0x28000A;
  ASSERT_TRUE(rom_->WriteByte(kSecondRoomOperand, 0x26).ok());
  const auto before = rom_->vector();
  const auto spillway = InspectDungeonObjectStream(*rom_, 0x37);
  ASSERT_TRUE(spillway.ok()) << spillway.status();
  EXPECT_EQ(spillway->encoded_stream, expected->encoded_stream);
  for (int id : {0x25, 0x26}) {
    SCOPED_TRACE(id);
    const auto state_room = InspectDungeonObjectStream(*rom_, id);
    EXPECT_TRUE(absl::IsFailedPrecondition(state_room.status()));
    EXPECT_NE(
        state_room.status().message().find("explicit runtime water state"),
        std::string_view::npos);
  }
  EXPECT_FALSE(ReadDungeonObjectStream(*rom_, 0x37).ok());
  EXPECT_EQ(rom_->vector(), before);

  ASSERT_TRUE(rom_->WriteByte(kSecondRoomOperand, 0x35).ok());
  EXPECT_FALSE(InspectDungeonObjectStream(*rom_, 0x37).ok());
}

TEST_F(DungeonSaveTest, CompiledD4InspectionDoesNotAuthorizeObjectWrites) {
  InstallCompiledD4ObjectHook();
  // Even if PC 0x356AEA (SnesToPc(0xEAEAEA) from the NOP-overwritten operand)
  // happens to hold bytes that decode as a valid pointer, authoring reads must
  // reject the compiled hook instead of treating 0xEAEAEA as a pointer table.
  WriteLongPointer(0x356AEA, PcToSnes(0x100000));
  Room room(0, rom_.get());
  room.LoadObjects();
  ASSERT_TRUE(room.AddObject(RoomObject(5, 49, 3, 0, 0)).ok());
  const auto before = rom_->vector();
  const auto layout = MakeObjectLayout();
  const auto plan = room.GetObjectSaveWriteRanges(&layout);
  EXPECT_FALSE(plan.ok());
  EXPECT_NE(plan.status().message().find("read-only"), std::string::npos);
  EXPECT_FALSE(room.SaveObjects(&layout).ok());
  const auto read_stream = ReadDungeonObjectStream(*rom_, 0);
  EXPECT_FALSE(read_stream.ok());
  EXPECT_NE(read_stream.status().message().find("read-only"),
            std::string_view::npos)
      << read_stream.status();
  const auto inventory = InventoryDungeonStreams(*rom_, layout);
  EXPECT_FALSE(inventory.ok());
  EXPECT_NE(inventory.status().message().find("read-only"),
            std::string_view::npos)
      << inventory.status();
  EXPECT_EQ(rom_->vector(), before);
}

TEST_F(DungeonSaveTest, SaveObjects_FitsInSpace) {
  // Add a few objects
  WriteEmptyObjectStream(0x100100);
  RoomObject obj1(0x10, 10, 10, 0, 0);
  room_->AddObject(obj1);

  // In-place planning must not demand room in a too-small COW arena.
  const auto layout = MakeObjectLayout({0x100200, 0x100204});
  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();
  const auto ranges = room_->GetObjectSaveWriteRanges(&layout);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  const auto expected = std::vector<std::pair<uint32_t, uint32_t>>{
      {0x100002,
       0x100002 + static_cast<uint32_t>(room_->EncodeObjects().size())},
      {kDoorPointers, kDoorPointers + 3}};
  EXPECT_EQ(*ranges, expected);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room_->object_stream_dirty());

  auto status = room_->SaveObjects(&layout);
  EXPECT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetObjectRoomPointer(0), 0x100000);
  const auto clean_ranges = room_->GetObjectSaveWriteRanges(&layout);
  ASSERT_TRUE(clean_ranges.ok()) << clean_ranges.status();
  EXPECT_TRUE(clean_ranges->empty());
}

TEST_F(DungeonSaveTest, SaveObjects_PreservesDoorPointerBankMirror) {
  constexpr int kDoorListPc = 0x100000 + 2 + 6;
  const uint32_t mirrored_pointer = PcToSnes(kDoorListPc) | 0x800000u;
  WriteLongPointer(kDoorPointers, mirrored_pointer);

  Room room(0, rom_.get());
  room.LoadObjects();
  Room::Door door;
  door.position = 3;
  door.direction = DoorDirection::North;
  door.type = DoorType::NormalDoor;
  room.AddDoor(door);

  ASSERT_TRUE(room.SaveObjects().ok());
  auto saved_pointer = rom_->ReadLong(kDoorPointers);
  ASSERT_TRUE(saved_pointer.ok()) << saved_pointer.status().message();
  EXPECT_EQ(*saved_pointer, mirrored_pointer);
  EXPECT_EQ(SnesToPc(*saved_pointer), kDoorListPc);
}

TEST_F(DungeonSaveTest, SaveObjects_UpdatesMirroredDoorPointerOffset) {
  constexpr int kOriginalDoorListPc = 0x100000 + 2 + 6;
  WriteLongPointer(kDoorPointers, PcToSnes(kOriginalDoorListPc) | 0x800000u);

  Room room(0, rom_.get());
  room.LoadObjects();
  ASSERT_TRUE(room.AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  Room::Door door;
  door.position = 3;
  door.direction = DoorDirection::North;
  door.type = DoorType::NormalDoor;
  room.AddDoor(door);

  ASSERT_TRUE(room.SaveObjects().ok());
  auto saved_pointer = rom_->ReadLong(kDoorPointers);
  ASSERT_TRUE(saved_pointer.ok()) << saved_pointer.status().message();
  constexpr int kShiftedDoorListPc = kOriginalDoorListPc + 3;
  EXPECT_EQ(*saved_pointer, PcToSnes(kShiftedDoorListPc) | 0x800000u);
  EXPECT_EQ(SnesToPc(*saved_pointer), kShiftedDoorListPc);
}

TEST_F(DungeonSaveTest,
       SaveObjects_InvalidObjectFailsWithoutRomMutationAndStaysDirty) {
  room_->AddTileObject(RoomObject(/*id=*/0x140, /*x=*/10, /*y=*/10,
                                  /*size=*/0, /*layer=*/0));
  const auto before = rom_->vector();

  const auto status = room_->SaveObjects();

  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjects_StreamMarkerCollisionFailsWithoutRomMutationAndStaysDirty) {
  room_->AddTileObject(RoomObject(/*id=*/0x010, /*x=*/60, /*y=*/63,
                                  /*size=*/3, /*layer=*/0));
  const auto before = rom_->vector();

  const auto status = room_->SaveObjects();

  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjects_NoncanonicalSizesFailWithoutRomMutationAndStayDirty) {
  const struct {
    int16_t id;
    uint8_t size;
  } test_cases[] = {
      {/*id=*/0x010, /*size=*/16},
      {/*id=*/0x100, /*size=*/1},
      {/*id=*/0xF99, /*size=*/0},
  };

  for (const auto& test_case : test_cases) {
    room_->GetTileObjects().clear();
    room_->ClearObjectStreamDirty();
    room_->AddTileObject(RoomObject(test_case.id, /*x=*/10, /*y=*/10,
                                    test_case.size, /*layer=*/0));
    const auto before = rom_->vector();

    const auto status = room_->SaveObjects();

    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument)
        << "id=" << test_case.id
        << " size=" << static_cast<int>(test_case.size);
    EXPECT_NE(status.message().find("noncanonical size"), std::string::npos)
        << status.message();
    EXPECT_EQ(rom_->vector(), before);
    EXPECT_TRUE(room_->object_stream_dirty());
  }
}

TEST_F(DungeonSaveTest, SaveObjects_TooLarge) {
  // Add MANY objects to exceed 256 bytes
  // Each object encodes to 3 bytes.
  // We need > 85 objects.
  for (int i = 0; i < 100; ++i) {
    RoomObject obj(0x10, 10, 10, 0, 0);
    room_->AddObject(obj);
  }

  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();
  const auto ranges = room_->GetObjectSaveWriteRanges();
  EXPECT_EQ(ranges.status().code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room_->object_stream_dirty());

  auto status = room_->SaveObjects();
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
}

TEST_F(DungeonSaveTest, ManifestlessWritesRespectForeignRuntimeDoors) {
  // Room 1 independently reads room 0's header and the first terminator.
  WriteLongPointer(kDoorPointers + 3, PcToSnes(0x100000));
  room_->LoadObjects();
  ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  room_->set_floor1(5);
  const auto before = rom_->vector();
  EXPECT_FALSE(room_->SaveObjects().ok());
  EXPECT_FALSE(room_->SaveObjectStreamHeader().ok());
  EXPECT_EQ(rom_->vector(), before);
}

TEST_F(DungeonSaveTest, ObjectOnlyWriteRetainsIndependentDoorPointer) {
  WriteLongPointer(kDoorPointers, PcToSnes(0x100080) | 0x800000u);
  ASSERT_TRUE(rom_->WriteVector(0x100080, {0x82, 0x00, 0xFF, 0xFF}).ok());
  room_->LoadObjects();
  ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  ASSERT_TRUE(room_->SaveObjects().ok());
  EXPECT_EQ(*rom_->ReadLong(kDoorPointers), PcToSnes(0x100080) | 0x800000u);
}

TEST_F(DungeonSaveTest, CopyOnWritePreservesDoorListAliasingOwnObjectBytes) {
  WriteEmptyObjectStream(0x100100);
  WriteLongPointer(kDoorPointers, PcToSnes(0x100002));
  room_->LoadObjects();
  ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  const auto before = rom_->vector();
  EXPECT_FALSE(room_->SaveObjects().ok());
  EXPECT_EQ(rom_->vector(), before);
  const auto layout = MakeObjectLayout();
  ASSERT_TRUE(room_->SaveObjects(&layout).ok());
  EXPECT_NE(*rom_->ReadLong(0xF8000), PcToSnes(0x100000));
  EXPECT_EQ(*rom_->ReadLong(kDoorPointers), PcToSnes(0x100002));
  EXPECT_EQ(*rom_->ReadWord(0x100002), 0xFFFF);
}

TEST_F(DungeonSaveTest, SaveObjects_SharedStreamFailsWithoutMutation) {
  WriteLongPointer(0xF8000 + 3, PcToSnes(0x100000));
  ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  const auto before = rom_->vector();

  const auto status = room_->SaveObjects();

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest, SaveObjects_RestoredSharedStreamNeedsNoAllocation) {
  SetObjectRoomPointer(1, 0x100000);
  WriteLongPointer(kDoorPointers, PcToSnes(0x100008));
  room_->MarkObjectStreamDirty();
  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();

  const auto ranges = room_->GetObjectSaveWriteRanges();
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_TRUE(ranges->empty());
  EXPECT_TRUE(room_->object_stream_dirty());
  ASSERT_TRUE(room_->SaveObjects().ok());
  EXPECT_FALSE(room_->object_stream_dirty());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
}

TEST_F(DungeonSaveTest,
       SaveObjects_RestoredLayersAndDoorsPreserveBothBankMirrors) {
  ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  ASSERT_TRUE(room_->AddObject(RoomObject(0x11, 12, 14, 0, 1)).ok());
  ASSERT_TRUE(room_->AddObject(RoomObject(0x12, 16, 18, 0, 2)).ok());
  Room::Door door{};
  door.position = 3;
  door.direction = DoorDirection::North;
  door.type = DoorType::NormalDoor;
  room_->AddDoor(door);
  ASSERT_TRUE(room_->SaveObjects().ok());
  SetObjectRoomPointer(1, 0x100000);
  const auto layout = MakeObjectLayout({0x100200, 0x100201});
  const uint32_t door_pointer = *rom_->ReadLong(kDoorPointers);

  for (uint32_t mirror : {0u, 0x800000u}) {
    WriteLongPointer(kDoorPointers, (door_pointer & 0x7FFFFFu) | mirror);
    room_->MarkObjectStreamDirty();
    const auto before = rom_->vector();
    const bool was_dirty = rom_->dirty();
    const auto ranges = room_->GetObjectSaveWriteRanges(&layout);
    ASSERT_TRUE(ranges.ok()) << ranges.status();
    EXPECT_TRUE(ranges->empty());
    ASSERT_TRUE(room_->SaveObjects(&layout).ok());
    EXPECT_EQ(rom_->vector(), before);
    EXPECT_EQ(rom_->dirty(), was_dirty);
    EXPECT_EQ(GetObjectRoomPointer(0), 0x100000);
    EXPECT_FALSE(room_->object_stream_dirty());
  }
}

TEST_F(DungeonSaveTest, SaveObjects_RestoredNoOpStillValidatesLayout) {
  SetObjectRoomPointer(1, 0x100000);
  WriteLongPointer(kDoorPointers, PcToSnes(0x100008));
  room_->MarkObjectStreamDirty();
  auto layout = MakeObjectLayout();
  layout.pointer_count = 0;
  const auto before = rom_->vector();
  EXPECT_FALSE(room_->GetObjectSaveWriteRanges(&layout).ok());
  EXPECT_FALSE(room_->SaveObjects(&layout).ok());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest, SaveObjects_IdenticalPayloadStillRepairsDoorPointer) {
  WriteLongPointer(kDoorPointers, PcToSnes(0x100006) | 0x800000u);
  room_->MarkObjectStreamDirty();
  auto ranges = room_->GetObjectSaveWriteRanges();
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_FALSE(ranges->empty());
  ASSERT_TRUE(room_->SaveObjects().ok());
  EXPECT_EQ(*rom_->ReadLong(kDoorPointers), PcToSnes(0x100008) | 0x800000u);

  // An invalid auxiliary pointer must not bypass shared-stream allocation.
  SetObjectRoomPointer(1, 0x100000);
  WriteLongPointer(kDoorPointers, PcToSnes(0x100006));
  room_->MarkObjectStreamDirty();
  const auto layout = MakeObjectLayout({0x100200, 0x100201});
  const auto before = rom_->vector();
  EXPECT_EQ(room_->SaveObjects(&layout).code(),
            absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjects_RestoredBytesBeyondPhysicalBoundaryAreNotNoOp) {
  SetObjectRoomPointer(1, 0x100006);
  WriteLongPointer(kDoorPointers, PcToSnes(0x100008));
  room_->MarkObjectStreamDirty();
  const auto before = rom_->vector();
  EXPECT_FALSE(room_->GetObjectSaveWriteRanges().ok());
  EXPECT_FALSE(room_->SaveObjects().ok());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest, SaveObjectStreamHeaderRestoredSharedNeedsNoAllocation) {
  SetObjectRoomPointer(1, 0x100000);
  WriteEmptyObjectStream(0x100000, 0xA5, 0xE3);
  // Restoring floor/layout values can leave their per-field dirty masks set.
  room_->set_floor1(0x02);
  room_->set_floor1(0x05);
  room_->set_floor2(0x0A);
  room_->SetLayoutId(0x00);
  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();
  const auto layout = MakeObjectLayout({0x100200, 0x100201});
  const auto ranges = room_->GetObjectStreamHeaderSaveWriteRanges(&layout);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_TRUE(ranges->empty());
  ASSERT_TRUE(room_->SaveObjectStreamHeader(&layout).ok());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_FALSE(room_->object_stream_header_dirty());

  room_->set_floor1(0x02);
  room_->set_floor1(0x05);
  ASSERT_TRUE(room_->SaveObjectStreamHeader().ok());
  EXPECT_EQ(rom_->vector(), before);
}

TEST_F(DungeonSaveTest, SaveObjectStreamHeaderRestoredStillValidatesLayout) {
  SetObjectRoomPointer(1, 0x100000);
  room_->set_floor1(0x02);
  room_->set_floor1(0x00);
  auto layout = MakeObjectLayout();
  layout.pointer_count = 0;
  const auto before = rom_->vector();
  EXPECT_FALSE(room_->GetObjectStreamHeaderSaveWriteRanges(&layout).ok());
  EXPECT_FALSE(room_->SaveObjectStreamHeader(&layout).ok());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_header_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjectStreamHeaderUsesPerFieldRmwAndPreservesPayload) {
  constexpr int kStreamPc = 0x100000;
  WriteEmptyObjectStream(kStreamPc, 0xA5, 0xE3);
  const std::vector<uint8_t> payload(rom_->data() + kStreamPc + 2,
                                     rom_->data() + kStreamPc + 10);

  room_->set_floor1(0x02);
  EXPECT_TRUE(room_->object_stream_header_dirty());
  EXPECT_FALSE(room_->object_stream_dirty());
  ASSERT_TRUE(room_->SaveObjectStreamHeader().ok());
  EXPECT_EQ(rom_->data()[kStreamPc], 0xA2);
  EXPECT_EQ(rom_->data()[kStreamPc + 1], 0xE3);

  room_->set_floor2(0x03);
  ASSERT_TRUE(room_->SaveObjectStreamHeader().ok());
  EXPECT_EQ(rom_->data()[kStreamPc], 0x32);
  EXPECT_EQ(rom_->data()[kStreamPc + 1], 0xE3);

  room_->SetLayoutId(0x04);
  ASSERT_TRUE(room_->SaveObjectStreamHeader().ok());
  EXPECT_EQ(rom_->data()[kStreamPc], 0x32);
  EXPECT_EQ(rom_->data()[kStreamPc + 1], 0xF3);
  EXPECT_TRUE(
      std::equal(payload.begin(), payload.end(), rom_->data() + kStreamPc + 2));
  EXPECT_FALSE(room_->object_stream_header_dirty());
  EXPECT_FALSE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjectStreamHeaderRejectsOutOfRangeValueWithoutMutation) {
  WriteEmptyObjectStream(0x100000, 0xA5, 0xE3);
  room_->SetLayoutId(0x08);
  const auto before = rom_->vector();

  const auto status = room_->SaveObjectStreamHeader();

  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_header_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjectStreamHeaderSharedStreamFailsClosedWithoutManifest) {
  SetObjectRoomPointer(1, 0x100000);
  WriteEmptyObjectStream(0x100000, 0xA5, 0xE3);
  room_->SetLayoutId(0x03);
  const auto before = rom_->vector();

  const auto status = room_->SaveObjectStreamHeader();

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_header_dirty());
  EXPECT_FALSE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjectStreamHeaderDetachesSharedStreamWithManifestLayout) {
  constexpr int kOldStreamPc = 0x100000;
  constexpr int kRelocatedStreamPc = 0x100200;
  SetObjectRoomPointer(1, kOldStreamPc);
  WriteEmptyObjectStream(kOldStreamPc, 0xA5, 0xE3);
  const std::vector<uint8_t> old_stream(rom_->data() + kOldStreamPc,
                                        rom_->data() + kOldStreamPc + 10);
  room_->set_floor2(0x03);
  const auto layout = MakeObjectLayout();

  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();
  const auto ranges = room_->GetObjectStreamHeaderSaveWriteRanges(&layout);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_EQ(*ranges, (std::vector<std::pair<uint32_t, uint32_t>>{
                         {kRelocatedStreamPc, kRelocatedStreamPc + 10},
                         {0xF8000, 0xF8003},
                         {kDoorPointers, kDoorPointers + 3}}));
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room_->object_stream_header_dirty());
  EXPECT_FALSE(room_->object_stream_dirty());

  const auto status = room_->SaveObjectStreamHeader(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetObjectRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetObjectRoomPointer(1), kOldStreamPc);
  EXPECT_EQ(GetDoorPointer(0), kRelocatedStreamPc + 8);
  EXPECT_TRUE(std::equal(old_stream.begin(), old_stream.end(),
                         rom_->data() + kOldStreamPc));
  EXPECT_EQ(rom_->data()[kRelocatedStreamPc], 0x35);
  EXPECT_EQ(rom_->data()[kRelocatedStreamPc + 1], 0xE3);
  EXPECT_TRUE(std::equal(old_stream.begin() + 2, old_stream.end(),
                         rom_->data() + kRelocatedStreamPc + 2));
  EXPECT_FALSE(room_->object_stream_header_dirty());
  const auto clean_ranges =
      room_->GetObjectStreamHeaderSaveWriteRanges(&layout);
  ASSERT_TRUE(clean_ranges.ok()) << clean_ranges.status();
  EXPECT_TRUE(clean_ranges->empty());
}

TEST_F(DungeonSaveTest,
       SaveObjectStreamHeaderDetachesOverlappingSuffixWithManifestLayout) {
  constexpr int kOwnerStreamPc = 0x100000;
  constexpr int kSuffixStreamPc = kOwnerStreamPc + 2;
  constexpr int kRelocatedStreamPc = 0x100200;
  SetObjectRoomPointer(0, kSuffixStreamPc);
  SetObjectRoomPointer(1, kOwnerStreamPc);
  ASSERT_TRUE(rom_->WriteVector(kOwnerStreamPc, {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                                 0xFF, 0xFF, 0xFF, 0xFF, 0xFF})
                  .ok());
  const std::vector<uint8_t> owner_stream(rom_->data() + kOwnerStreamPc,
                                          rom_->data() + kOwnerStreamPc + 10);
  room_->SetLayoutId(0x03);
  const auto layout = MakeObjectLayout();

  const auto status = room_->SaveObjectStreamHeader(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetObjectRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetObjectRoomPointer(1), kOwnerStreamPc);
  EXPECT_TRUE(std::equal(owner_stream.begin(), owner_stream.end(),
                         rom_->data() + kOwnerStreamPc));
  EXPECT_EQ(rom_->data()[kRelocatedStreamPc], 0xFF);
  EXPECT_EQ(rom_->data()[kRelocatedStreamPc + 1], 0xEF);
  EXPECT_TRUE(std::equal(owner_stream.begin() + 4, owner_stream.end(),
                         rom_->data() + kRelocatedStreamPc + 2));
  EXPECT_FALSE(room_->object_stream_header_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjectStreamHeaderAllocatorExhaustionRollsBackRomAndDirtyState) {
  SetObjectRoomPointer(1, 0x100000);
  WriteEmptyObjectStream(0x100000, 0xA5, 0xE3);
  room_->set_floor1(0x02);
  const auto before = rom_->vector();
  const auto layout = MakeObjectLayout({0x100200, 0x100204});

  const auto status = room_->SaveObjectStreamHeader(&layout);

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_header_dirty());
  EXPECT_FALSE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjectsThenHeaderPreservesCombinedPayloadAndPropertyEdits) {
  constexpr int kOldStreamPc = 0x100000;
  constexpr int kRelocatedStreamPc = 0x100200;
  SetObjectRoomPointer(1, kOldStreamPc);
  WriteEmptyObjectStream(kOldStreamPc, 0xA5, 0xE3);
  ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  room_->SetLayoutId(0x03);
  const auto encoded = room_->EncodeObjects();
  const auto layout = MakeObjectLayout();

  ASSERT_TRUE(room_->SaveObjects(&layout).ok());
  ASSERT_TRUE(room_->SaveObjectStreamHeader(&layout).ok());

  EXPECT_EQ(GetObjectRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetObjectRoomPointer(1), kOldStreamPc);
  EXPECT_EQ(rom_->data()[kRelocatedStreamPc], 0xA5);
  EXPECT_EQ(rom_->data()[kRelocatedStreamPc + 1], 0xEF);
  EXPECT_TRUE(std::equal(encoded.begin(), encoded.end(),
                         rom_->data() + kRelocatedStreamPc + 2));
  EXPECT_FALSE(room_->object_stream_dirty());
  EXPECT_FALSE(room_->object_stream_header_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjects_SharedStreamDetachesWithDeclaredAllocatorSpace) {
  constexpr int kOldStreamPc = 0x100000;
  constexpr int kRelocatedStreamPc = 0x100200;
  SetObjectRoomPointer(1, kOldStreamPc);
  WriteEmptyObjectStream(kOldStreamPc, 0xA5, 0x5A);
  ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  Room::Door door;
  door.position = 3;
  door.direction = DoorDirection::North;
  door.type = DoorType::NormalDoor;
  room_->AddDoor(door);

  const std::vector<uint8_t> old_stream(rom_->data() + kOldStreamPc,
                                        rom_->data() + kOldStreamPc + 16);
  std::vector<uint8_t> expected_replacement = {0xA5, 0x5A};
  const auto encoded = room_->EncodeObjects();
  expected_replacement.insert(expected_replacement.end(), encoded.begin(),
                              encoded.end());
  const int expected_door_pc =
      kRelocatedStreamPc + static_cast<int>(expected_replacement.size()) -
      static_cast<int>(room_->GetDoors().size()) * 2 - 2;
  const auto layout = MakeObjectLayout();

  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();
  const auto ranges = room_->GetObjectSaveWriteRanges(&layout);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_EQ(*ranges,
            (std::vector<std::pair<uint32_t, uint32_t>>{
                {kRelocatedStreamPc,
                 kRelocatedStreamPc +
                     static_cast<uint32_t>(expected_replacement.size())},
                {0xF8000, 0xF8003},
                {kDoorPointers, kDoorPointers + 3}}));
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room_->object_stream_dirty());

  const auto status = room_->SaveObjects(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetObjectRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetObjectRoomPointer(1), kOldStreamPc);
  EXPECT_EQ(GetDoorPointer(0), expected_door_pc);
  EXPECT_TRUE(std::equal(old_stream.begin(), old_stream.end(),
                         rom_->data() + kOldStreamPc));
  EXPECT_TRUE(std::equal(expected_replacement.begin(),
                         expected_replacement.end(),
                         rom_->data() + kRelocatedStreamPc));
  EXPECT_FALSE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjects_OverlappingSuffixDetachesWithoutMutatingOwnerStream) {
  constexpr int kOwnerStreamPc = 0x100000;
  constexpr int kSuffixStreamPc = kOwnerStreamPc + 2;
  constexpr int kRelocatedStreamPc = 0x100200;
  SetObjectRoomPointer(0, kSuffixStreamPc);
  SetObjectRoomPointer(1, kOwnerStreamPc);
  ASSERT_TRUE(rom_->WriteVector(kOwnerStreamPc, {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                                 0xFF, 0xFF, 0xFF, 0xFF, 0xFF})
                  .ok());
  ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());

  const std::vector<uint8_t> owner_stream(rom_->data() + kOwnerStreamPc,
                                          rom_->data() + kOwnerStreamPc + 10);
  const auto layout = MakeObjectLayout();

  const auto status = room_->SaveObjects(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetObjectRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetObjectRoomPointer(1), kOwnerStreamPc);
  EXPECT_TRUE(std::equal(owner_stream.begin(), owner_stream.end(),
                         rom_->data() + kOwnerStreamPc));
  EXPECT_FALSE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjects_OverflowRelocatesWithDeclaredAllocatorSpace) {
  constexpr int kOldStreamPc = 0x100000;
  constexpr int kNextStreamPc = 0x100010;
  constexpr int kRelocatedStreamPc = 0x100200;
  SetObjectRoomPointer(1, kNextStreamPc);
  WriteEmptyObjectStream(kNextStreamPc, 0x11, 0x22);
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  }

  const std::vector<uint8_t> old_bytes(rom_->data() + kOldStreamPc,
                                       rom_->data() + kNextStreamPc + 10);
  std::vector<uint8_t> expected_replacement = {0x00, 0x00};
  const auto encoded = room_->EncodeObjects();
  expected_replacement.insert(expected_replacement.end(), encoded.begin(),
                              encoded.end());
  const int expected_door_pc =
      kRelocatedStreamPc + static_cast<int>(expected_replacement.size()) - 2;
  const auto layout = MakeObjectLayout();

  const auto status = room_->SaveObjects(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetObjectRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetObjectRoomPointer(1), kNextStreamPc);
  EXPECT_EQ(GetDoorPointer(0), expected_door_pc);
  EXPECT_TRUE(std::equal(old_bytes.begin(), old_bytes.end(),
                         rom_->data() + kOldStreamPc));
  EXPECT_TRUE(std::equal(expected_replacement.begin(),
                         expected_replacement.end(),
                         rom_->data() + kRelocatedStreamPc));
  EXPECT_FALSE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest, SaveObjects_AllocatorExhaustionFailsWithoutMutation) {
  SetObjectRoomPointer(1, 0x100000);
  ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  const auto before = rom_->vector();
  const auto layout = MakeObjectLayout({0x100200, 0x100204});

  const auto status = room_->SaveObjects(&layout);

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjects_UsesNearestPhysicalPointerInsteadOfNextRoomId) {
  WriteLongPointer(0xF8000 + 3, PcToSnes(0x100200));
  WriteLongPointer(0xF8000 + 6, PcToSnes(0x100010));
  std::fill_n(rom_->mutable_data() + 0x100010, 0x20, 0xA5);

  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  }
  EXPECT_EQ(CalculateRoomSize(rom_.get(), 0).room_size, 0x10);
  const auto before = rom_->vector();

  const auto status = room_->SaveObjects();

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest, SaveObjects_SectionOneTailExactFitStopsAtHardEnd) {
  constexpr int kStreamStart = 0x0535A6;
  constexpr int kObjectCount = 128;
  constexpr int kEncodedSize = 8 + (kObjectCount * 3);
  static_assert(kStreamStart + 2 + kEncodedSize ==
                kDungeonObjectDataRegions[0].end);
  WriteLongPointer(0xF8000, PcToSnes(kStreamStart));
  rom_->mutable_data()[kDungeonObjectDataRegions[0].end] = 0xA5;

  for (int i = 0; i < kObjectCount; ++i) {
    ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  }

  const auto status = room_->SaveObjects();

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->data()[kDungeonObjectDataRegions[0].end], 0xA5);
  EXPECT_FALSE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest,
       SaveObjects_SectionOneTailOneByteOverFailsWithoutMutation) {
  constexpr int kStreamStart = 0x0535A7;
  constexpr int kObjectCount = 128;
  constexpr int kEncodedSize = 8 + (kObjectCount * 3);
  static_assert(kStreamStart + 2 + kEncodedSize ==
                kDungeonObjectDataRegions[0].end + 1);
  WriteLongPointer(0xF8000, PcToSnes(kStreamStart));

  for (int i = 0; i < kObjectCount; ++i) {
    ASSERT_TRUE(room_->AddObject(RoomObject(0x10, 10, 10, 0, 0)).ok());
  }
  const auto before = rom_->vector();

  const auto status = room_->SaveObjects();

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->object_stream_dirty());
}

TEST_F(DungeonSaveTest, SaveSprites_FitsInSpace) {
  // Add a sprite
  rom_->mutable_data()[0x49000] = 0x01;
  rom_->mutable_data()[0x49050] = 0x00;
  rom_->mutable_data()[0x49051] = 0xFF;
  zelda3::Sprite spr(0x10, 10, 10, 0, 0);
  room_->GetSprites().push_back(spr);
  room_->MarkSpritesDirty();

  const auto layout = MakeSpriteLayout({0x49200, 0x49202});
  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();
  const auto ranges = room_->GetSpriteSaveWriteRanges(&layout);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_EQ(*ranges,
            (std::vector<std::pair<uint32_t, uint32_t>>{{0x49001, 0x49005}}));
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room_->sprites_dirty());

  auto status = room_->SaveSprites(&layout);
  EXPECT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->data()[0x49000], 0x01);
  const auto clean_ranges = room_->GetSpriteSaveWriteRanges(&layout);
  ASSERT_TRUE(clean_ranges.ok()) << clean_ranges.status();
  EXPECT_TRUE(clean_ranges->empty());
}

TEST_F(DungeonSaveTest, SaveSprites_TooLargeFailsWithoutMutation) {
  // Add MANY sprites to exceed 0x50 (80) bytes
  // Each sprite is 3 bytes.
  // We need > 26 sprites.
  for (int i = 0; i < 30; ++i) {
    zelda3::Sprite spr(0x10, 10, 10, 0, 0);
    room_->GetSprites().push_back(spr);
  }
  room_->MarkSpritesDirty();

  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();

  const auto ranges = room_->GetSpriteSaveWriteRanges();
  EXPECT_EQ(ranges.status().code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room_->sprites_dirty());

  auto status = room_->SaveSprites();
  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest, SaveSprites_FinalTerminatorFitsExclusiveHardEnd) {
  constexpr int kStreamStart = kSpritesDataEndExclusive - 2;
  SetSpriteRoomPointer(0, kStreamStart);
  rom_->mutable_data()[kStreamStart] = 0x00;
  rom_->mutable_data()[kSpritesDataEndExclusive] = 0xA5;
  room_->MarkSpritesDirty();

  const auto status = room_->SaveSprites();

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->data()[kSpritesEndData], 0xFF);
  EXPECT_EQ(rom_->data()[kSpritesDataEndExclusive], 0xA5);
  EXPECT_FALSE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest,
       SaveSprites_FinalStreamOneByteOverHardEndFailsWithoutMutation) {
  constexpr int kStreamStart = kSpritesDataEndExclusive - 4;
  SetSpriteRoomPointer(0, kStreamStart);
  room_->GetSprites().emplace_back(0x10, 10, 10, 0, 0);
  room_->MarkSpritesDirty();
  const auto before = rom_->vector();

  const auto status = room_->SaveSprites();

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest, SaveSprites_PreservesSortspriteHeaderByte) {
  // Seed the room with a known sort-byte value (0x00) followed by terminator.
  rom_->mutable_data()[0x49000] = 0x00;
  rom_->mutable_data()[0x49001] = 0xFF;

  zelda3::Sprite spr(0x10, 10, 10, 0, 0);
  room_->GetSprites().push_back(spr);
  room_->MarkSpritesDirty();

  auto status = room_->SaveSprites();
  ASSERT_TRUE(status.ok()) << status.message();

  // SaveSprites must preserve the first byte (SortSprites mode) and write
  // encoded payload after it.
  EXPECT_EQ(rom_->data()[0x49000], 0x00);
  EXPECT_EQ(rom_->data()[0x49001], 0x0A);  // b1 (Y)
  EXPECT_EQ(rom_->data()[0x49002], 0x0A);  // b2 (X)
  EXPECT_EQ(rom_->data()[0x49003], 0x10);  // b3 (sprite id)
  EXPECT_EQ(rom_->data()[0x49004], 0xFF);  // terminator
}

TEST_F(DungeonSaveTest, SaveSprites_SharedStreamFailsWithoutMutation) {
  SetSpriteRoomPointer(1, 0x49000);
  room_->GetSprites().emplace_back(0x10, 10, 10, 0, 0);
  room_->MarkSpritesDirty();
  const auto before = rom_->vector();

  const auto status = room_->SaveSprites();

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest,
       SaveSprites_DirtySharedStreamMatchingRomNeedsNoRelocation) {
  SetSpriteRoomPointer(1, 0x49000);
  ASSERT_TRUE(room_->GetSprites().empty());
  ASSERT_EQ(room_->EncodeSprites(), (std::vector<uint8_t>{0xFF}));
  room_->MarkSpritesDirty();  // Undo can restore the ROM's original content.
  const auto layout = MakeSpriteLayout({0x49200, 0x49201});
  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();

  const auto ranges = room_->GetSpriteSaveWriteRanges(&layout);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_TRUE(ranges->empty());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room_->sprites_dirty());

  const auto status = room_->SaveSprites(&layout);
  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_FALSE(room_->sprites_dirty());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_EQ(GetSpriteRoomPointer(0), 0x49000);
  EXPECT_EQ(GetSpriteRoomPointer(1), 0x49000);
  EXPECT_EQ(rom_->data()[0x48000], before[0x48000]);
  EXPECT_EQ(rom_->data()[0x48001], before[0x48001]);
  EXPECT_EQ(rom_->data()[0x48002], before[0x48002]);
  EXPECT_EQ(rom_->data()[0x48003], before[0x48003]);
}

TEST_F(DungeonSaveTest, SaveSprites_DirtySharedNoOpStillRejectsInvalidLayout) {
  SetSpriteRoomPointer(1, 0x49000);
  ASSERT_TRUE(room_->GetSprites().empty());
  room_->MarkSpritesDirty();
  auto layout = MakeSpriteLayout({0x49200, 0x49201});
  layout.pointer_count = 0;
  const auto before = rom_->vector();

  const auto ranges = room_->GetSpriteSaveWriteRanges(&layout);
  EXPECT_FALSE(ranges.ok());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->sprites_dirty());
  const auto status = room_->SaveSprites(&layout);
  EXPECT_EQ(status.code(), ranges.status().code());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest,
       SaveSprites_SharedStreamDetachesWithDeclaredAllocatorSpace) {
  constexpr int kOldStreamPc = 0x49000;
  constexpr int kRelocatedStreamPc = 0x49200;
  SetSpriteRoomPointer(1, kOldStreamPc);
  rom_->mutable_data()[kOldStreamPc] = 0x01;
  room_->GetSprites().emplace_back(0x10, 10, 10, 0, 0);
  room_->MarkSpritesDirty();

  const std::vector<uint8_t> old_stream(rom_->data() + kOldStreamPc,
                                        rom_->data() + kOldStreamPc + 16);
  std::vector<uint8_t> expected_replacement = {0x01};
  const auto encoded = room_->EncodeSprites();
  expected_replacement.insert(expected_replacement.end(), encoded.begin(),
                              encoded.end());
  const auto layout = MakeSpriteLayout();

  const auto status = room_->SaveSprites(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetSpriteRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetSpriteRoomPointer(1), kOldStreamPc);
  EXPECT_TRUE(std::equal(old_stream.begin(), old_stream.end(),
                         rom_->data() + kOldStreamPc));
  EXPECT_TRUE(std::equal(expected_replacement.begin(),
                         expected_replacement.end(),
                         rom_->data() + kRelocatedStreamPc));
  EXPECT_FALSE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest, SaveSprites_CopyOnWritePreservesSmallAndBigKeyMarkers) {
  constexpr int kOldStreamPc = 0x49000;
  constexpr int kRelocatedStreamPc = 0x49200;
  const std::vector<uint8_t> sprite_stream = {
      0x01,              // sort byte
      0x0A, 0x0A, 0x10,  // sprite with small-key drop
      0xFE, 0x00, 0xE4,  // hidden small-key marker
      0x12, 0x0E, 0x21,  // sprite with big-key drop
      0xFD, 0x00, 0xE4,  // hidden big-key marker
      0xFF,
  };
  ASSERT_TRUE(rom_->WriteVector(kOldStreamPc, sprite_stream).ok());
  SetSpriteRoomPointer(1, kOldStreamPc);  // Force alias-safe COW.
  room_->LoadSprites();
  ASSERT_EQ(room_->GetSprites().size(), 2u);
  ASSERT_EQ(room_->GetSprites()[0].key_drop(), 1);
  ASSERT_EQ(room_->GetSprites()[1].key_drop(), 2);
  room_->GetSprites()[0].set_x(11);
  room_->MarkSpritesDirty();
  const auto old_stream =
      std::vector<uint8_t>(rom_->data() + kOldStreamPc,
                           rom_->data() + kOldStreamPc + sprite_stream.size());
  std::vector<uint8_t> replacement = {sprite_stream.front()};
  const auto encoded = room_->EncodeSprites();
  replacement.insert(replacement.end(), encoded.begin(), encoded.end());
  ASSERT_NE(replacement, sprite_stream);
  const auto layout = MakeSpriteLayout();

  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();
  const auto ranges = room_->GetSpriteSaveWriteRanges(&layout);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_EQ(
      *ranges,
      (std::vector<std::pair<uint32_t, uint32_t>>{
          {kRelocatedStreamPc,
           kRelocatedStreamPc + static_cast<uint32_t>(replacement.size())},
          {0x48000, 0x48002}}));
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room_->sprites_dirty());

  const auto status = room_->SaveSprites(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetSpriteRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetSpriteRoomPointer(1), kOldStreamPc);
  EXPECT_TRUE(std::equal(old_stream.begin(), old_stream.end(),
                         rom_->data() + kOldStreamPc));
  EXPECT_TRUE(std::equal(replacement.begin(), replacement.end(),
                         rom_->data() + kRelocatedStreamPc));

  room_->LoadSprites();
  ASSERT_EQ(room_->GetSprites().size(), 2u);
  EXPECT_EQ(room_->GetSprites()[0].x(), 11);
  EXPECT_EQ(room_->GetSprites()[0].key_drop(), 1);
  EXPECT_EQ(room_->GetSprites()[1].key_drop(), 2);
}

TEST_F(DungeonSaveTest,
       SaveSprites_OverlappingSuffixDetachesWithoutMutatingOwnerStream) {
  constexpr int kOwnerStreamPc = 0x49000;
  constexpr int kSuffixStreamPc = kOwnerStreamPc + 2;
  constexpr int kRelocatedStreamPc = 0x49200;
  SetSpriteRoomPointer(0, kSuffixStreamPc);
  SetSpriteRoomPointer(1, kOwnerStreamPc);
  ASSERT_TRUE(
      rom_->WriteVector(kOwnerStreamPc, {0x00, 0x11, 0x22, 0xFF, 0xFF}).ok());
  room_->GetSprites().emplace_back(0x10, 10, 10, 0, 0);
  room_->MarkSpritesDirty();

  const std::vector<uint8_t> owner_stream(rom_->data() + kOwnerStreamPc,
                                          rom_->data() + kOwnerStreamPc + 5);
  const auto layout = MakeSpriteLayout();

  const auto status = room_->SaveSprites(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetSpriteRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetSpriteRoomPointer(1), kOwnerStreamPc);
  EXPECT_TRUE(std::equal(owner_stream.begin(), owner_stream.end(),
                         rom_->data() + kOwnerStreamPc));
  EXPECT_FALSE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest, SaveSprites_DeclaredDataBoundaryForcesCopyOnWrite) {
  constexpr int kOldStreamPc = 0x49000;
  constexpr int kRelocatedStreamPc = 0x49200;
  rom_->mutable_data()[kOldStreamPc + 2] = 0xA5;
  room_->GetSprites().emplace_back(0x10, 10, 10, 0, 0);
  room_->MarkSpritesDirty();

  auto layout = MakeSpriteLayout();
  layout.pointer_count = 1;
  layout.data_ranges = {{kOldStreamPc, kOldStreamPc + 2},
                        {kRelocatedStreamPc, 0x49300}};
  layout.allocation_ranges = {{kRelocatedStreamPc, 0x49300}};

  const auto status = room_->SaveSprites(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetSpriteRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(rom_->data()[kOldStreamPc], 0x00);
  EXPECT_EQ(rom_->data()[kOldStreamPc + 1], 0xFF);
  EXPECT_EQ(rom_->data()[kOldStreamPc + 2], 0xA5);
  EXPECT_FALSE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest,
       SaveSprites_OverflowRelocatesWithDeclaredAllocatorSpace) {
  constexpr int kOldStreamPc = 0x49000;
  constexpr int kNextStreamPc = 0x49002;
  constexpr int kRelocatedStreamPc = 0x49200;
  SetSpriteRoomPointer(1, kNextStreamPc);
  ASSERT_TRUE(
      rom_->WriteVector(kNextStreamPc, std::vector<uint8_t>{0x01, 0xFF}).ok());
  room_->GetSprites().emplace_back(0x10, 10, 10, 0, 0);
  room_->MarkSpritesDirty();

  const std::vector<uint8_t> old_stream(rom_->data() + kOldStreamPc,
                                        rom_->data() + kNextStreamPc + 2);
  std::vector<uint8_t> expected_replacement = {0x00};
  const auto encoded = room_->EncodeSprites();
  expected_replacement.insert(expected_replacement.end(), encoded.begin(),
                              encoded.end());
  const auto layout = MakeSpriteLayout();

  const auto status = room_->SaveSprites(&layout);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(GetSpriteRoomPointer(0), kRelocatedStreamPc);
  EXPECT_EQ(GetSpriteRoomPointer(1), kNextStreamPc);
  EXPECT_TRUE(std::equal(old_stream.begin(), old_stream.end(),
                         rom_->data() + kOldStreamPc));
  EXPECT_TRUE(std::equal(expected_replacement.begin(),
                         expected_replacement.end(),
                         rom_->data() + kRelocatedStreamPc));
  EXPECT_FALSE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest,
       SaveSprites_UsesNearestPhysicalPointerInsteadOfNextRoomId) {
  SetSpriteRoomPointer(1, 0x49100);
  SetSpriteRoomPointer(2, 0x49004);
  room_->GetSprites().emplace_back(0x10, 10, 10, 0, 0);
  room_->MarkSpritesDirty();
  const auto before = rom_->vector();

  const auto status = room_->SaveSprites();

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room_->sprites_dirty());
}

TEST_F(DungeonSaveTest, LoadSprites_DoesNotDuplicateOnReload) {
  // sort byte + one sprite + terminator
  rom_->mutable_data()[0x49000] = 0x00;
  rom_->mutable_data()[0x49001] = 0x0A;  // b1 (Y)
  rom_->mutable_data()[0x49002] = 0x0A;  // b2 (X)
  rom_->mutable_data()[0x49003] = 0x10;  // b3 (id)
  rom_->mutable_data()[0x49004] = 0xFF;

  room_->LoadSprites();
  ASSERT_EQ(room_->GetSprites().size(), 1u);

  // Reloading the same room should refresh, not append duplicate entries.
  room_->LoadSprites();
  EXPECT_EQ(room_->GetSprites().size(), 1u);
}

TEST_F(DungeonSaveTest, EncodeSprites_PreservesKeyDropMarkersOnRoundTrip) {
  // sort byte + small-key sprite/marker + big-key sprite/marker + terminator
  const std::vector<uint8_t> sprite_stream = {
      0x00, 0x0A, 0x0A, 0x10,  // sprite with small-key drop
      0xFE, 0x00, 0xE4,        // hidden small-key marker
      0x12, 0x0E, 0x21,        // sprite with big-key drop
      0xFD, 0x00, 0xE4,        // hidden big-key marker
      0xFF,
  };
  ASSERT_TRUE(rom_->WriteVector(0x49000, sprite_stream).ok());

  room_->LoadSprites();
  ASSERT_EQ(room_->GetSprites().size(), 2u);
  EXPECT_EQ(room_->GetSprites()[0].key_drop(), 1);
  EXPECT_EQ(room_->GetSprites()[1].key_drop(), 2);

  const std::vector<uint8_t> expected_payload(sprite_stream.begin() + 1,
                                              sprite_stream.end());
  const auto encoded = room_->EncodeSprites();
  EXPECT_EQ(encoded, expected_payload);

  ASSERT_TRUE(rom_->WriteVector(0x49001, encoded).ok());
  room_->LoadSprites();
  ASSERT_EQ(room_->GetSprites().size(), 2u);
  EXPECT_EQ(room_->GetSprites()[0].key_drop(), 1);
  EXPECT_EQ(room_->GetSprites()[1].key_drop(), 2);
}

TEST_F(DungeonSaveTest, EncodeObjects_SkipsTorchesAndBlocks) {
  Room room(0, rom_.get());
  room.ClearTileObjects();

  // One normal room object plus two "special table" objects.
  RoomObject normal(0x10, 1, 1, 0, 0);
  RoomObject torch(0x150, 2, 2, 0, 0);
  torch.set_options(ObjectOption::Torch);
  RoomObject block(0x0E00, 3, 3, 0, 0);
  block.set_options(ObjectOption::Block);

  room.AddTileObject(normal);
  room.AddTileObject(torch);
  room.AddTileObject(block);

  auto encoded = room.EncodeObjects();

  // Expect only the normal object to be encoded:
  // - 3 bytes object
  // - layer0 terminator (FF FF)
  // - layer1 terminator (FF FF)
  // - door marker (F0 FF) (in layer2 stream)
  // - door terminator (FF FF) (also layer2 terminator)
  EXPECT_EQ(encoded.size(), 11u);

  const auto nb = normal.EncodeObjectToBytes();
  EXPECT_EQ(encoded[0], nb.b1);
  EXPECT_EQ(encoded[1], nb.b2);
  EXPECT_EQ(encoded[2], nb.b3);

  EXPECT_EQ(encoded[3], 0xFF);
  EXPECT_EQ(encoded[4], 0xFF);
  EXPECT_EQ(encoded[5], 0xFF);
  EXPECT_EQ(encoded[6], 0xFF);

  EXPECT_EQ(encoded[7], 0xF0);
  EXPECT_EQ(encoded[8], 0xFF);
  EXPECT_EQ(encoded[9], 0xFF);
  EXPECT_EQ(encoded[10], 0xFF);
}

TEST_F(DungeonSaveTest, SaveObjects_RoundTripsDoorsInLayer2Stream) {
  // Seed the room's object stream with a valid empty encoding:
  // layer0 terminator, layer1 terminator, door marker, door terminator.
  const int objects_start_pc = 0x100000 + 2;  // 2-byte header at 0x100000
  std::vector<uint8_t> empty = {
      0xFF, 0xFF,  // end layer0
      0xFF, 0xFF,  // end layer1
      0xF0, 0xFF,  // door marker ($FFF0)
      0xFF, 0xFF,  // door terminator ($FFFF) (also end layer2)
  };
  ASSERT_TRUE(rom_->WriteVector(objects_start_pc, empty).ok());

  Room room(0, rom_.get());
  room.LoadObjects();
  EXPECT_EQ(room.GetDoors().size(), 0u);

  // Add one door and save.
  Room::Door door;
  door.position = 3;
  door.direction = DoorDirection::North;
  door.type = DoorType::NormalDoor;
  room.AddDoor(door);

  auto save_status = room.SaveObjects();
  ASSERT_TRUE(save_status.ok()) << save_status.message();

  // Reload and verify the door is still present.
  Room room2(0, rom_.get());
  room2.LoadObjects();
  ASSERT_EQ(room2.GetDoors().size(), 1u);

  const auto [b1_expected, b2_expected] = door.EncodeBytes();
  const auto [b1_actual, b2_actual] = room2.GetDoors()[0].EncodeBytes();
  EXPECT_EQ(b1_actual, b1_expected);
  EXPECT_EQ(b2_actual, b2_expected);
}

TEST_F(DungeonSaveTest, SaveAllTorches_WritesLitBit) {
  std::vector<Room> rooms(kNumberOfRooms);

  RoomObject torch(0x150, 10, 20, 0, 1);
  torch.set_options(ObjectOption::Torch);
  torch.lit_ = true;
  rooms[1].AddTileObject(torch);

  auto status = SaveAllTorches(rom_.get(), rooms);
  EXPECT_TRUE(status.ok()) << status.message();

  const auto& rom_data = rom_->vector();
  const uint16_t torch_len =
      static_cast<uint16_t>(rom_data[kTorchesLengthPointer]) |
      (static_cast<uint16_t>(rom_data[kTorchesLengthPointer + 1]) << 8);
  EXPECT_EQ(torch_len, 6u);

  EXPECT_EQ(rom_data[kTorchData + 0], 0x01);
  EXPECT_EQ(rom_data[kTorchData + 1], 0x00);

  // word = ((x + y*64) << 1) with draw layer in bit 13 and lit in bit 15.
  EXPECT_EQ(rom_data[kTorchData + 2], 0x14);  // low byte
  EXPECT_EQ(rom_data[kTorchData + 3],
            0xAA);  // high byte: draw layer + lit + address bits

  EXPECT_EQ(rom_data[kTorchData + 4], 0xFF);
  EXPECT_EQ(rom_data[kTorchData + 5], 0xFF);
}

TEST_F(DungeonSaveTest, TorchWriteRangesPlanIsPureAndMatchesSave) {
  Room room(1, rom_.get());
  RoomObject torch(0x150, 10, 20, 0, 1);
  torch.set_options(ObjectOption::Torch);
  torch.lit_ = true;
  room.AddTileObject(torch);
  ASSERT_TRUE(room.torches_dirty());
  const auto lookup = [&room](int id) -> const Room* {
    return id == 1 ? &room : nullptr;
  };
  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();

  const auto ranges = GetTorchSaveWriteRanges(rom_.get(), 2, lookup);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_EQ(*ranges, (std::vector<std::pair<uint32_t, uint32_t>>{
                         {kTorchesLengthPointer, kTorchesLengthPointer + 2},
                         {kTorchData, kTorchData + 6}}));
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room.torches_dirty());
  EXPECT_FALSE(room.AreTorchesLoaded());

  ASSERT_TRUE(SaveAllTorches(rom_.get(), 2, lookup).ok());
  EXPECT_EQ(rom_->ReadWord(kTorchesLengthPointer).value(), 6);
  EXPECT_FALSE(room.torches_dirty());
  const auto no_op_ranges = GetTorchSaveWriteRanges(rom_.get(), 2, lookup);
  ASSERT_TRUE(no_op_ranges.ok()) << no_op_ranges.status();
  EXPECT_TRUE(no_op_ranges->empty());
}

TEST_F(DungeonSaveTest, TorchWriteRangesRejectTruncatedPayloadBeforeRead) {
  std::vector<uint8_t> truncated(kTorchData + 2, 0);
  truncated[kTorchesLengthPointer] = 6;
  ASSERT_TRUE(rom_->LoadFromData(truncated).ok());
  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();

  const auto ranges = GetTorchSaveWriteRanges(
      rom_.get(), 2, [](int) -> const Room* { return nullptr; });
  EXPECT_EQ(ranges.status().code(), absl::StatusCode::kOutOfRange);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
}

TEST_F(DungeonSaveTest, SaveAllTorches_RejectsLayerTwoWithoutMutatingRom) {
  std::vector<Room> rooms(kNumberOfRooms);

  RoomObject torch(0x150, 10, 20, 0, 2);
  torch.set_options(ObjectOption::Torch);
  rooms[1].AddTileObject(torch);
  ASSERT_TRUE(rooms[1].torches_dirty());
  const auto before = rom_->vector();

  const auto status = SaveAllTorches(rom_.get(), rooms);

  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_NE(std::string(status.message()).find("draw-layer selector 2"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[1].torches_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllTorches_RejectsOutOfBoundsTwoByTwoAnchorWithoutMutatingRom) {
  for (const auto [x, y] : {std::pair{63, 20}, std::pair{10, 63}}) {
    SCOPED_TRACE("x=" + std::to_string(x) + " y=" + std::to_string(y));
    std::vector<Room> rooms(kNumberOfRooms);
    RoomObject torch(0x150, x, y, 0, 0);
    torch.set_options(ObjectOption::Torch);
    rooms[1].AddTileObject(torch);
    ASSERT_TRUE(rooms[1].torches_dirty());
    const auto before = rom_->vector();

    const auto status = SaveAllTorches(rom_.get(), rooms);

    EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
    EXPECT_NE(std::string(status.message()).find("expected x/y in range 0..62"),
              std::string::npos);
    EXPECT_EQ(rom_->vector(), before);
    EXPECT_TRUE(rooms[1].torches_dirty());
  }
}

TEST_F(DungeonSaveTest, SaveAllTorches_AcceptsMaxInBoundsTwoByTwoAnchor) {
  std::vector<Room> rooms(kNumberOfRooms);
  RoomObject torch(0x150, 62, 62, 0, 0);
  torch.set_options(ObjectOption::Torch);
  rooms[1].AddTileObject(torch);

  const auto status = SaveAllTorches(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status.message();
  const auto& rom_data = rom_->vector();
  EXPECT_EQ(rom_data[kTorchData + 0], 0x01);
  EXPECT_EQ(rom_data[kTorchData + 1], 0x00);
  EXPECT_EQ(rom_data[kTorchData + 2], 0x7C);
  EXPECT_EQ(rom_data[kTorchData + 3], 0x1F);
  EXPECT_EQ(rom_data[kTorchData + 4], 0xFF);
  EXPECT_EQ(rom_data[kTorchData + 5], 0xFF);
}

TEST_F(DungeonSaveTest, SaveAllTorches_NoOpWhenUnchanged) {
  // Seed ROM with a torch blob identical to what SaveAllTorches would emit.
  // This should be a no-op (no writes) and keep the ROM clean.
  std::vector<uint8_t> blob = {
      0x01, 0x00,  // room_id = 1
      0x14, 0xAA,  // torch word (x=10,y=20,draw_layer=1,lit=1)
      0xFF, 0xFF,  // terminator
      0xFF, 0xFF,  // standalone authoring padding
      0xFF, 0xFF,  // standalone authoring padding
  };
  ASSERT_TRUE(
      rom_->WriteWord(kTorchesLengthPointer, static_cast<uint16_t>(blob.size()))
          .ok());
  ASSERT_TRUE(rom_->WriteVector(kTorchData, blob).ok());
  rom_->ClearDirty();

  std::vector<Room> rooms(kNumberOfRooms);
  RoomObject torch(0x150, 10, 20, 0, 1);
  torch.set_options(ObjectOption::Torch);
  torch.lit_ = true;
  rooms[1].AddTileObject(torch);

  auto status = SaveAllTorches(rom_.get(), rooms);
  EXPECT_TRUE(status.ok()) << status.message();
  EXPECT_FALSE(rooms[1].torches_dirty());
  EXPECT_FALSE(rom_->dirty());
  EXPECT_TRUE(std::equal(blob.begin(), blob.end(),
                         rom_->vector().begin() + kTorchData));
}

TEST_F(DungeonSaveTest,
       SaveAllTorches_LowerLayerReservedBitRoundTripsWithoutMutation) {
  std::vector<uint8_t> blob = {
      0x01, 0x00,  // room_id = 1
      0x14, 0xEA,  // torch word (x=10,y=20,draw=1,reserved=1,lit=1)
      0xFF, 0xFF,  // terminator
  };
  ASSERT_TRUE(
      rom_->WriteWord(kTorchesLengthPointer, static_cast<uint16_t>(blob.size()))
          .ok());
  ASSERT_TRUE(rom_->WriteVector(kTorchData, blob).ok());
  rom_->ClearDirty();

  Room room(1, rom_.get());
  room.LoadTorches();
  ASSERT_TRUE(room.AreTorchesLoaded());
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  const RoomObject& torch = room.GetTileObjects().front();
  EXPECT_EQ(torch.x(), 10);
  EXPECT_EQ(torch.y(), 20);
  EXPECT_EQ(torch.GetLayerValue(), 1);
  EXPECT_EQ(torch.torch_reserved_bit(), 1);
  EXPECT_TRUE(torch.lit_);

  const auto status = SaveAllTorches(rom_.get(), kNumberOfRooms,
                                     [&room](int room_id) -> const Room* {
                                       return room_id == 1 ? &room : nullptr;
                                     });
  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_FALSE(rom_->dirty());
  EXPECT_TRUE(std::equal(blob.begin(), blob.end(),
                         rom_->vector().begin() + kTorchData));
}

TEST_F(DungeonSaveTest, SaveAllTorches_LoadedRoomCanDeleteLastTorch) {
  std::vector<uint8_t> blob = {
      0x01, 0x00,  // room_id = 1
      0x14, 0xAA,  // torch word (x=10,y=20,draw_layer=1,lit=1)
      0xFF, 0xFF,  // terminator
      0x02, 0x00,  // room_id = 2
      0x0A, 0x03,  // torch word (x=5,y=6,draw_layer=0,lit=0)
      0xFF, 0xFF,  // terminator
  };
  ASSERT_TRUE(
      rom_->WriteWord(kTorchesLengthPointer, static_cast<uint16_t>(blob.size()))
          .ok());
  ASSERT_TRUE(rom_->WriteVector(kTorchData, blob).ok());

  Room room(1, rom_.get());
  room.LoadTorches();
  ASSERT_TRUE(room.AreTorchesLoaded());
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  room.RemoveTileObject(0);
  ASSERT_TRUE(room.torches_dirty());

  auto status = SaveAllTorches(rom_.get(), kNumberOfRooms,
                               [&room](int room_id) -> const Room* {
                                 return room_id == 1 ? &room : nullptr;
                               });
  ASSERT_TRUE(status.ok()) << status.message();

  const auto& rom_data = rom_->vector();
  const uint16_t torch_len =
      static_cast<uint16_t>(rom_data[kTorchesLengthPointer]) |
      (static_cast<uint16_t>(rom_data[kTorchesLengthPointer + 1]) << 8);
  EXPECT_EQ(torch_len, 6u);
  EXPECT_EQ(rom_data[kTorchData + 0], 0x02);
  EXPECT_EQ(rom_data[kTorchData + 1], 0x00);
  EXPECT_EQ(rom_data[kTorchData + 2], 0x0A);
  EXPECT_EQ(rom_data[kTorchData + 3], 0x03);
  EXPECT_EQ(rom_data[kTorchData + 4], 0xFF);
  EXPECT_EQ(rom_data[kTorchData + 5], 0xFF);
  EXPECT_FALSE(room.torches_dirty());
}

TEST_F(DungeonSaveTest, LoadObjectsPreservesAllChestContentsAndAnnotations) {
  SetupChestTable();
  SeedChestRecords({{0, 0x11, false}, {1, 0x22, false}, {0, 0xFE, true}});
  Room stream;
  stream.AddTileObject(
      RoomObject(0xF99, 8, 8, CanonicalRoomObjectSize(0xF99, 0), 0));
  stream.AddTileObject(
      RoomObject(0xFB1, 12, 12, CanonicalRoomObjectSize(0xFB1, 0), 2));
  ASSERT_TRUE(rom_->WriteVector(0x100002, stream.EncodeObjects()).ok());
  const auto original = rom_->vector();

  room_->LoadObjects();

  EXPECT_TRUE(room_->AreChestsLoaded());
  ASSERT_EQ(room_->GetChests().size(), 2u);
  EXPECT_EQ(room_->GetChests()[0].id, 0x11);
  EXPECT_FALSE(room_->GetChests()[0].size);
  EXPECT_EQ(room_->GetChests()[1].id, 0xFE);
  EXPECT_TRUE(room_->GetChests()[1].size);
  ASSERT_EQ(room_->GetTileObjects().size(), 2u);
  for (const auto& object : room_->GetTileObjects()) {
    EXPECT_NE(object.options() & ObjectOption::Chest, ObjectOption::Nothing);
  }
  EXPECT_FALSE(room_->chests_dirty());
  EXPECT_EQ(rom_->vector(), original);
}

TEST_F(DungeonSaveTest, LoadObjectsPreservesUnsavedChestContents) {
  SetupChestTable();
  SeedChestEntry(0, 0x11, false);
  room_->LoadChests();
  room_->GetChests() = {{0xFE, false}, {0xFF, true}};
  room_->MarkChestsDirty();
  const auto original = rom_->vector();

  room_->LoadObjects();

  EXPECT_TRUE(room_->AreChestsLoaded());
  ASSERT_EQ(room_->GetChests().size(), 2u);
  EXPECT_EQ(room_->GetChests()[0].id, 0xFE);
  EXPECT_EQ(room_->GetChests()[1].id, 0xFF);
  EXPECT_TRUE(room_->GetChests()[1].size);
  EXPECT_TRUE(room_->chests_dirty());
  EXPECT_EQ(rom_->vector(), original);
}

TEST_F(DungeonSaveTest, LoadObjectsDoesNotResurrectUnsavedChestDeletion) {
  SetupChestTable();
  SeedChestEntry(0, 0x11, false);
  room_->LoadChests();
  room_->GetChests().clear();
  room_->MarkChestsDirty();

  room_->LoadObjects();

  EXPECT_TRUE(room_->AreChestsLoaded());
  EXPECT_TRUE(room_->GetChests().empty());
  EXPECT_TRUE(room_->chests_dirty());
}

// Loaded/dirty contract for chest + pot save tests
// -------------------------------------------------
// `SaveAllChests` / `SaveAllPotItems` preserve header-only rooms by
// design: a room is treated as "owned by the editor" only when
// `AreChestsLoaded() == true` (set by `LoadChests`) OR
// `chests_dirty() == true` (set by `MarkChestsDirty`). The same
// pattern applies to pot items. `SetLoaded(true)` on its own only
// flips `is_loaded_`; it does NOT cascade into the per-table loaded
// flags, because the editor materializes those tables individually
// via dedicated `Load*` calls.
//
// The fixture below skips `LoadChests`/`LoadPotItems` (those would
// read vanilla bytes back into the in-memory vectors) and instead
// mutates `GetChests()` / `GetPotItems()` directly to exercise the
// writer. To make those mutations visible to the writer's
// "owned-by-editor" gate, every test that edits a room's chest or
// pot list must call `MarkChestsDirty()` / `MarkPotItemsDirty()`
// afterwards. This mirrors the editor's actual flow: when a UI edit
// changes a chest, the chest editor emits a dirty flip. Tests that
// expect the loaded-but-empty path (e.g.
// `LoadedRoomWithNoChestsClearsExistingRomEntries`) must also mark
// dirty — that is the declaration of "I intend this room's empty
// state to overwrite the vanilla bytes".

TEST_F(DungeonSaveTest, SaveAllChests_WritesSingleSmallChest) {
  SetupChestTable();

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);
  rooms[0].GetChests().push_back(chest_data{0x42, false});
  rooms[0].MarkChestsDirty();

  auto status = SaveAllChests(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 0x03);
  EXPECT_EQ(rom_->data()[kChestsLengthPointer + 1], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 0], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 1], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 2], 0x42);
}

TEST_F(DungeonSaveTest, SaveAllChests_WritesBigChestWithHighBit) {
  SetupChestTable();

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);
  rooms[0].GetChests().push_back(chest_data{0x77, true});
  rooms[0].MarkChestsDirty();

  auto status = SaveAllChests(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 0x03);
  EXPECT_EQ(rom_->data()[kChestsLengthPointer + 1], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 0], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 1], 0x80);
  EXPECT_EQ(rom_->data()[kChestDataPc + 2], 0x77);
}

TEST_F(DungeonSaveTest, SaveAllChests_PreservesRomEntriesForUntouchedRooms) {
  SetupChestTable();
  SeedChestEntry(/*room_id=*/1, /*chest_id=*/0x99, /*big=*/false);

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);
  rooms[0].GetChests().push_back(chest_data{0x42, false});
  rooms[0].MarkChestsDirty();
  // rooms[1] intentionally untouched — no SetLoaded, no MarkChestsDirty —
  // so the writer must fall back to ParseRomChests for that room and
  // preserve its `0x99` entry.

  auto status = SaveAllChests(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 0x06);
  EXPECT_EQ(rom_->data()[kChestsLengthPointer + 1], 0x00);

  // The untouched room-1 record retains its original physical slot. The new
  // room-0 record has no slot to replace, so it is appended.
  EXPECT_EQ(rom_->data()[kChestDataPc + 0], 0x01);
  EXPECT_EQ(rom_->data()[kChestDataPc + 1], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 2], 0x99);

  EXPECT_EQ(rom_->data()[kChestDataPc + 3], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 4], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 5], 0x42);
}

TEST_F(DungeonSaveTest,
       SaveAllChests_LoadedRoomWithNoChestsClearsExistingRomEntries) {
  SetupChestTable();
  SeedChestEntry(/*room_id=*/0, /*chest_id=*/0x55, /*big=*/false);

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);
  // No chests added in memory, but we mark dirty to declare
  // "this room's empty state is intentional and should overwrite
  // the vanilla 0x55 entry".
  rooms[0].MarkChestsDirty();

  auto status = SaveAllChests(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 0x00);
  EXPECT_EQ(rom_->data()[kChestsLengthPointer + 1], 0x00);
}

TEST_F(DungeonSaveTest, SaveAllChests_ReloadedRoomMatchesSerializedState) {
  SetupChestTable();

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);
  rooms[0].GetChests().push_back(chest_data{0x42, false});
  rooms[0].GetChests().push_back(chest_data{0x77, true});
  rooms[0].MarkChestsDirty();

  auto status = SaveAllChests(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status.message();

  Room reloaded_room(0, rom_.get());
  reloaded_room.LoadChests();

  ASSERT_EQ(reloaded_room.GetChests().size(), 2u);
  EXPECT_EQ(reloaded_room.GetChests()[0].id, 0x42);
  EXPECT_FALSE(reloaded_room.GetChests()[0].size);
  EXPECT_EQ(reloaded_room.GetChests()[1].id, 0x77);
  EXPECT_TRUE(reloaded_room.GetChests()[1].size);
}

TEST_F(DungeonSaveTest, LoadChests_InterpretsLengthAsBytes) {
  SetupChestTable();
  rom_->mutable_data()[kChestsLengthPointer] = 0x06;
  rom_->mutable_data()[kChestDataPc + 0] = 0x00;
  rom_->mutable_data()[kChestDataPc + 1] = 0x00;
  rom_->mutable_data()[kChestDataPc + 2] = 0x42;
  rom_->mutable_data()[kChestDataPc + 3] = 0x01;
  rom_->mutable_data()[kChestDataPc + 4] = 0x00;
  rom_->mutable_data()[kChestDataPc + 5] = 0x77;

  Room room0(0, rom_.get());
  room0.LoadChests();
  ASSERT_EQ(room0.GetChests().size(), 1u);
  EXPECT_EQ(room0.GetChests()[0].id, 0x42);
}

TEST_F(DungeonSaveTest, SaveAllChests_NoDirtyRoomsIsNoOp) {
  SetupChestTable();
  SeedChestEntry(/*room_id=*/0, /*chest_id=*/0x42, /*big=*/false);
  std::vector<Room> rooms(kNumberOfRooms);
  const auto before = rom_->vector();
  rom_->ClearDirty();

  const auto status = SaveAllChests(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllChests_NoDirtyRoomsIgnoresUnsupportedDataTarget) {
  SetupChestTable();
  WriteLongPointer(kChestsDataPointer1, 0x7FFFFF);
  std::vector<Room> rooms(kNumberOfRooms);
  const auto before = rom_->vector();
  rom_->ClearDirty();

  const auto status = SaveAllChests(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllChests_DirtyRoomRejectsUnsupportedTargetBeforeMutation) {
  SetupChestTable();
  WriteLongPointer(kChestsDataPointer1, 0x7FFFFF);
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetChests().push_back(chest_data{0x42, false});
  rooms[0].MarkChestsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllChests(rom_.get(), rooms);

  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[0].chests_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllChests_DirtyRoomRejectsPointerOperandAliasBeforeMutation) {
  SetupChestTable();
  WriteLongPointer(kChestsDataPointer1, PcToSnes(kChestsDataPointer1));
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetChests().push_back(chest_data{0x42, false});
  rooms[0].MarkChestsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllChests(rom_.get(), rooms);

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[0].chests_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllChests_DirtyRoomRejectsLengthOperandAliasBeforeMutation) {
  SetupChestTable();
  // End the 504-byte target one byte into the length operand so this covers
  // the writable metadata alias without also reaching the pointer operand.
  constexpr int kLengthOnlyAliasPc =
      kChestsLengthPointer - kChestTableCapacityBytes + 1;
  static_assert(kLengthOnlyAliasPc + kChestTableCapacityBytes ==
                kChestsLengthPointer + 1);
  WriteLongPointer(kChestsDataPointer1, PcToSnes(kLengthOnlyAliasPc));
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetChests().push_back(chest_data{0x42, false});
  rooms[0].MarkChestsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllChests(rom_.get(), rooms);

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[0].chests_dirty());
}

TEST_F(DungeonSaveTest, SaveAllChests_UnchangedDirtyRoomAvoidsRomWrite) {
  SetupChestTable();
  SeedChestEntry(/*room_id=*/0, /*chest_id=*/0x42, /*big=*/false);
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0] = Room(0, rom_.get());
  rooms[0].LoadChests();
  rooms[0].MarkChestsDirty();
  rom_->ClearDirty();

  const auto status = SaveAllChests(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_FALSE(rom_->dirty());
  EXPECT_FALSE(rooms[0].chests_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllChests_NonMonotonicDirtyNoOpPreservesPhysicalBytes) {
  SetupChestTable();
  SeedChestRecords({
      {2, 0x20, false},
      {1, 0x10, false},
      {2, 0x21, true},
      {0x013D, 0x7A, false},  // Unknown to the 296-room editor model.
      {1, 0x11, true},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();
  ASSERT_EQ(rooms[2].GetChests().size(), 2u);
  rooms[2].MarkChestsDirty();
  const auto before = rom_->vector();
  rom_->ClearDirty();

  const auto status = SaveAllChests(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
  EXPECT_FALSE(rooms[2].chests_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllChests_MutatesSelectedOccurrenceWithoutMovingOtherRecords) {
  SetupChestTable();
  SeedChestRecords({
      {2, 0x20, false},
      {1, 0x10, false},
      {2, 0x21, true},
      {0x013D, 0x7A, false},  // Must survive byte-for-byte.
      {1, 0x11, true},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();
  ASSERT_EQ(rooms[2].GetChests().size(), 2u);
  rooms[2].GetChests()[0].id = 0x22;
  rooms[2].GetChests()[0].size = true;
  rooms[2].MarkChestsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllChests(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->data()[kChestDataPc + 0], before[kChestDataPc + 0]);
  EXPECT_EQ(rom_->data()[kChestDataPc + 1], 0x80);
  EXPECT_EQ(rom_->data()[kChestDataPc + 2], 0x22);
  EXPECT_TRUE(std::equal(before.begin() + kChestDataPc + 3,
                         before.begin() + kChestDataPc + 15,
                         rom_->vector().begin() + kChestDataPc + 3));
  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 15);
  EXPECT_EQ(rom_->data()[kChestsLengthPointer + 1], 0);
  EXPECT_FALSE(rooms[2].chests_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllChests_OneForOneEditPlansAndWritesOnlyChangedBytes) {
  SetupChestTable();
  SeedChestRecords({
      {2, 0x20, false},
      {1, 0x10, false},
      {0x013D, 0x7A, false},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();
  ASSERT_EQ(rooms[2].GetChests().size(), 1u);
  rooms[2].GetChests()[0].id = 0x22;
  rooms[2].GetChests()[0].size = true;
  rooms[2].MarkChestsDirty();

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });
  ASSERT_TRUE(plan.ok()) << plan.status().message();
  EXPECT_EQ(plan->write_ranges(), (std::vector<std::pair<uint32_t, uint32_t>>{
                                      {kChestDataPc + 1, kChestDataPc + 3}}));
  ASSERT_EQ(plan->writes.size(), 1u);
  EXPECT_EQ(plan->writes[0].expected_bytes, (std::vector<uint8_t>{0x00, 0x20}));
  EXPECT_EQ(plan->writes[0].replacement_bytes,
            (std::vector<uint8_t>{0x80, 0x22}));

  yaze::rom::WriteFence exact_delta_fence;
  ASSERT_TRUE(
      exact_delta_fence
          .Allow(kChestDataPc + 1, kChestDataPc + 3, "OneForOneChestDelta")
          .ok());
  yaze::rom::ScopedWriteFence exact_delta_scope(rom_.get(), &exact_delta_fence);

  const auto status = ApplyChestSavePlan(
      rom_.get(), *plan,
      [&rooms](int room_id) -> const Room* { return &rooms[room_id]; });

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->data()[kChestDataPc + 0], 0x02);
  EXPECT_EQ(rom_->data()[kChestDataPc + 1], 0x80);
  EXPECT_EQ(rom_->data()[kChestDataPc + 2], 0x22);
  EXPECT_FALSE(rooms[2].chests_dirty());
}

TEST_F(DungeonSaveTest,
       ApplyChestSavePlan_GrowthWritesOnlyLengthAndNewTailBytes) {
  SetupChestTable();
  SeedChestRecords({
      {1, 0x10, false},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetChests().push_back(chest_data{0x42, false});
  rooms[0].MarkChestsDirty();

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });
  ASSERT_TRUE(plan.ok()) << plan.status().message();
  EXPECT_EQ(plan->write_ranges(),
            (std::vector<std::pair<uint32_t, uint32_t>>{
                {kChestsLengthPointer, kChestsLengthPointer + 1},
                {kChestDataPc + 5, kChestDataPc + 6},
            }));

  yaze::rom::WriteFence exact_delta_fence;
  for (const auto& [begin, end] : plan->write_ranges()) {
    ASSERT_TRUE(exact_delta_fence.Allow(begin, end, "ChestGrowthDelta").ok());
  }
  yaze::rom::ScopedWriteFence exact_delta_scope(rom_.get(), &exact_delta_fence);

  const auto status = ApplyChestSavePlan(
      rom_.get(), *plan,
      [&rooms](int room_id) -> const Room* { return &rooms[room_id]; });

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 0x06);
  EXPECT_EQ(rom_->data()[kChestsLengthPointer + 1], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 5], 0x42);
  EXPECT_FALSE(rooms[0].chests_dirty());
}

TEST_F(DungeonSaveTest,
       BuildChestSavePlan_LengthBoundaryWritesBothLengthBytes) {
  SetupChestTable();
  constexpr int kInitialRecordCount = 85;
  constexpr uint16_t kInitialByteLength =
      kInitialRecordCount * kChestTableRecordSize;
  static_assert(kInitialByteLength == 0x00FF);
  rom_->mutable_data()[kChestsLengthPointer] = 0xFF;
  rom_->mutable_data()[kChestsLengthPointer + 1] = 0x00;
  for (int i = 0; i < kInitialRecordCount; ++i) {
    const int offset = kChestDataPc + (i * kChestTableRecordSize);
    rom_->mutable_data()[offset + 0] = 0x01;
    rom_->mutable_data()[offset + 1] = 0x00;
    rom_->mutable_data()[offset + 2] = static_cast<uint8_t>(i);
  }
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetChests().push_back(chest_data{0x42, false});
  rooms[0].MarkChestsDirty();

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });

  ASSERT_TRUE(plan.ok()) << plan.status().message();
  EXPECT_EQ(plan->write_ranges(),
            (std::vector<std::pair<uint32_t, uint32_t>>{
                {kChestsLengthPointer, kChestsLengthPointer + 2},
                {kChestDataPc + 0x0101, kChestDataPc + 0x0102},
            }));
  ASSERT_EQ(plan->writes.size(), 2u);
  EXPECT_EQ(plan->writes[0].expected_bytes, (std::vector<uint8_t>{0xFF, 0x00}));
  EXPECT_EQ(plan->writes[0].replacement_bytes,
            (std::vector<uint8_t>{0x02, 0x01}));
}

TEST_F(DungeonSaveTest,
       ApplyChestSavePlan_ShrinkLeavesObsoleteTailUntouchedAndUnwritten) {
  SetupChestTable();
  SeedChestRecords({
      {1, 0x10, false},
      {2, 0x20, false},
      {3, 0x30, false},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[1] = Room(1, rom_.get());
  rooms[1].LoadChests();
  rooms[1].GetChests().clear();
  rooms[1].MarkChestsDirty();
  // Surplus room-1 slot is the first physical record; tail-fill copies the
  // final room-3 record into that hole and shortens the length. Slot 1 (room 2)
  // is unchanged; obsolete bytes at the old room-3 slot stay physical.
  const std::array<uint8_t, 3> obsolete_tail = {0x03, 0x00, 0x30};

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });
  ASSERT_TRUE(plan.ok()) << plan.status().message();
  EXPECT_EQ(plan->write_ranges(),
            (std::vector<std::pair<uint32_t, uint32_t>>{
                {kChestsLengthPointer, kChestsLengthPointer + 1},
                {kChestDataPc, kChestDataPc + 1},
                {kChestDataPc + 2, kChestDataPc + 3},
            }));
  for (const auto& [begin, end] : plan->write_ranges()) {
    EXPECT_TRUE(end <= kChestDataPc + 6 || begin >= kChestDataPc + 9);
  }
  auto prot = plan->protection_ranges();
  EXPECT_FALSE(prot.empty());
  // Manifest protection sees full-record footprints for the hole, donor, and
  // logically excluded obsolete tail (no overlap with exact writes required).
  bool covers_obsolete = false;
  for (const auto& [begin, end] : prot) {
    if (begin <= kChestDataPc + 6 && end > kChestDataPc + 6) {
      covers_obsolete = true;
      break;
    }
  }
  EXPECT_TRUE(covers_obsolete);

  yaze::rom::WriteFence exact_delta_fence;
  for (const auto& [begin, end] : plan->write_ranges()) {
    ASSERT_TRUE(exact_delta_fence.Allow(begin, end, "ChestShrinkDelta").ok());
  }
  yaze::rom::ScopedWriteFence exact_delta_scope(rom_.get(), &exact_delta_fence);

  const auto status = ApplyChestSavePlan(
      rom_.get(), *plan,
      [&rooms](int room_id) -> const Room* { return &rooms[room_id]; });

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 0x06);
  EXPECT_EQ(rom_->data()[kChestDataPc + 0], 0x03);
  EXPECT_EQ(rom_->data()[kChestDataPc + 1], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 2], 0x30);
  EXPECT_EQ(rom_->data()[kChestDataPc + 3], 0x02);
  EXPECT_EQ(rom_->data()[kChestDataPc + 4], 0x00);
  EXPECT_EQ(rom_->data()[kChestDataPc + 5], 0x20);
  EXPECT_TRUE(std::equal(obsolete_tail.begin(), obsolete_tail.end(),
                         rom_->vector().begin() + kChestDataPc + 6));
  EXPECT_FALSE(rooms[1].chests_dirty());

  Room r3(3, rom_.get());
  r3.LoadChests();
  ASSERT_EQ(r3.GetChests().size(), 1u);
  EXPECT_EQ(r3.GetChests()[0].id, 0x30);
  EXPECT_FALSE(r3.GetChests()[0].size);
}

TEST_F(DungeonSaveTest,
       ApplyChestSavePlan_LaterFenceFailureRollsBackEarlierRun) {
  SetupChestTable();
  SeedChestRecords({
      {2, 0x20, false},
      {1, 0x10, false},
      {0x013D, 0x7A, false},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[1] = Room(1, rom_.get());
  rooms[1].LoadChests();
  rooms[1].GetChests()[0].id = 0x11;
  rooms[1].MarkChestsDirty();
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();
  rooms[2].GetChests()[0].id = 0x21;
  rooms[2].MarkChestsDirty();

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });
  ASSERT_TRUE(plan.ok()) << plan.status().message();
  ASSERT_EQ(plan->write_ranges(), (std::vector<std::pair<uint32_t, uint32_t>>{
                                      {kChestDataPc + 2, kChestDataPc + 3},
                                      {kChestDataPc + 5, kChestDataPc + 6}}));

  rom_->set_dirty(false);
  const auto before = rom_->vector();
  yaze::rom::WriteFence first_run_only;
  ASSERT_TRUE(
      first_run_only
          .Allow(kChestDataPc + 2, kChestDataPc + 3, "OnlyFirstChestRun")
          .ok());
  absl::Status status;
  {
    yaze::rom::ScopedWriteFence scope(rom_.get(), &first_run_only);
    status = ApplyChestSavePlan(
        rom_.get(), *plan,
        [&rooms](int room_id) -> const Room* { return &rooms[room_id]; });
  }

  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
  EXPECT_TRUE(rooms[1].chests_dirty());
  EXPECT_TRUE(rooms[2].chests_dirty());
}

TEST_F(DungeonSaveTest, ApplyChestSavePlan_RejectsStaleTableBeforeMutation) {
  SetupChestTable();
  SeedChestRecords({
      {2, 0x20, false},
      {1, 0x10, false},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();
  rooms[2].GetChests()[0].id = 0x21;
  rooms[2].MarkChestsDirty();

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });
  ASSERT_TRUE(plan.ok()) << plan.status().message();

  rom_->mutable_vector()[kChestDataPc + 4] ^= 0x80;
  const auto before_apply = rom_->vector();
  const auto status = ApplyChestSavePlan(
      rom_.get(), *plan,
      [&rooms](int room_id) -> const Room* { return &rooms[room_id]; });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(rom_->vector(), before_apply);
  EXPECT_TRUE(rooms[2].chests_dirty());
}

TEST_F(DungeonSaveTest, ApplyChestSavePlan_RejectsMutatedWriteRun) {
  SetupChestTable();
  SeedChestRecords({
      {2, 0x20, false},
      {1, 0x10, false},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();
  rooms[2].GetChests()[0].id = 0x21;
  rooms[2].MarkChestsDirty();

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });
  ASSERT_TRUE(plan.ok()) << plan.status().message();
  ASSERT_EQ(plan->writes.size(), 1u);
  plan->writes[0].pc = kChestDataPc + 0x20;
  const auto before = rom_->vector();

  const auto status = ApplyChestSavePlan(
      rom_.get(), *plan,
      [&rooms](int room_id) -> const Room* { return &rooms[room_id]; });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[2].chests_dirty());
}

TEST_F(DungeonSaveTest, ApplyChestSavePlan_RejectsCleanPlanAfterNewEdit) {
  SetupChestTable();
  SeedChestRecords({
      {2, 0x20, false},
      {1, 0x10, false},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });
  ASSERT_TRUE(plan.ok()) << plan.status().message();
  ASSERT_FALSE(plan->any_dirty);

  rooms[2].GetChests()[0].id = 0x21;
  rooms[2].MarkChestsDirty();
  const auto before = rom_->vector();

  const auto status = ApplyChestSavePlan(
      rom_.get(), *plan,
      [&rooms](int room_id) -> const Room* { return &rooms[room_id]; });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[2].chests_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllChests_RemovesSurplusAndAppendsGrowthDeterministically) {
  SetupChestTable();
  SeedChestRecords({
      {2, 0x20, false},
      {1, 0x10, false},
      {2, 0x21, true},
      {0x013D, 0x7A, false},
      {3, 0x30, false},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetChests().push_back(chest_data{0x01, false});
  rooms[0].MarkChestsDirty();
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();
  rooms[2].GetChests().resize(1);
  rooms[2].GetChests()[0].id = 0x22;
  rooms[2].MarkChestsDirty();
  rooms[3] = Room(3, rom_.get());
  rooms[3].LoadChests();
  rooms[3].GetChests().push_back(chest_data{0x31, true});
  rooms[3].MarkChestsDirty();

  const auto status = SaveAllChests(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status.message();
  const std::array<uint8_t, 18> expected = {
      0x02, 0x00, 0x22,  // room 2 retained in its first physical slot
      0x01, 0x00, 0x10,  // untouched room 1
      0x00, 0x00, 0x01,  // room 0 growth uses the explicit deletion hole
      0x3D, 0x01, 0x7A,  // opaque record retains its original slot
      0x03, 0x00, 0x30,  // room 3's existing occurrence stays in place
      0x03, 0x80, 0x31,  // room 3 growth follows its earlier occurrence
  };
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(),
                         rom_->vector().begin() + kChestDataPc));
  EXPECT_EQ(rom_->data()[kChestsLengthPointer], expected.size());
  EXPECT_EQ(rom_->data()[kChestsLengthPointer + 1], 0);
}

TEST_F(DungeonSaveTest,
       BuildChestSavePlan_MixedDeletionGrowthUsesExplicitHole) {
  SetupChestTable();
  SeedChestRecords({{2, 0x20, false}, {1, 0x10, false}, {2, 0x21, true}});
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetChests().push_back({0x01, false});
  rooms[0].MarkChestsDirty();
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();
  rooms[2].GetChests().resize(1);
  rooms[2].MarkChestsDirty();
  ASSERT_TRUE(SaveAllChests(rom_.get(), rooms).ok());
  const std::array<uint8_t, 9> expected = {2, 0, 0x20, 1, 0, 0x10, 0, 0, 1};
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(),
                         rom_->data() + kChestDataPc));
  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 9);
}

TEST_F(DungeonSaveTest,
       ApplyChestSavePlan_TailFillHoleBeforeMiddleRecordsMovesDonorOnly) {
  // Physical order: room A, room B, surplus room A (hole), unique tail donor
  // room C. Middle room B must stay byte-identical; hole filled from tail;
  // obsolete C bytes at end stay physical.
  SetupChestTable();
  SeedChestRecords({
      {0x0008, 0xAA, false},
      {0x0009, 0xBB, false},
      {0x0008, 0xCC, false},
      {0x000A, 0xDD, false},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[8] = Room(8, rom_.get());
  rooms[8].LoadChests();
  rooms[8].GetChests().resize(1);
  rooms[8].GetChests()[0].id = 0xAA;
  rooms[8].MarkChestsDirty();

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });
  ASSERT_TRUE(plan.ok()) << plan.status().message();

  yaze::rom::WriteFence fence;
  for (const auto& [begin, end] : plan->write_ranges()) {
    ASSERT_TRUE(fence.Allow(begin, end, "ChestTailFill").ok());
  }
  yaze::rom::ScopedWriteFence scope(rom_.get(), &fence);
  ASSERT_TRUE(ApplyChestSavePlan(rom_.get(), *plan, [&rooms](int id) {
                return &rooms[id];
              }).ok());

  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 9);
  const std::array<uint8_t, 12> expected = {8,    0, 0xAA, 9,    0, 0xBB,
                                            0x0A, 0, 0xDD, 0x0A, 0, 0xDD};
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(),
                         rom_->data() + kChestDataPc));

  rooms[9] = Room(9, rom_.get());
  rooms[9].SetLoaded(true);
  rooms[9].LoadChests();
  ASSERT_EQ(rooms[9].GetChests().size(), 1u);
  EXPECT_EQ(rooms[9].GetChests()[0].id, 0xBB);
  Room r8(8, rom_.get());
  r8.LoadChests();
  ASSERT_EQ(r8.GetChests().size(), 1u);
  EXPECT_EQ(r8.GetChests()[0].id, 0xAA);
  Room ra(0x0A, rom_.get());
  ra.LoadChests();
  ASSERT_EQ(ra.GetChests().size(), 1u);
  EXPECT_EQ(ra.GetChests()[0].id, 0xDD);
}

TEST_F(DungeonSaveTest,
       ApplyChestSavePlan_TailFillPreservesMultiChestRoomOrder) {
  // Tail donor belongs to a 2-chest room (room 5). Pruning room 6 fills the
  // hole while re-ordering only room 5's own slots so (0x10, 0x20) stay in
  // exact ordinal order and unrelated middle rooms remain byte-identical.
  SetupChestTable();
  SeedChestRecords({
      {6, 0x30, false},
      {9, 0xBB, false},
      {5, 0x10, false},
      {8, 0xCC, false},
      {5, 0x20, true},
  });
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[6] = Room(6, rom_.get());
  rooms[6].LoadChests();
  rooms[6].GetChests().clear();
  rooms[6].MarkChestsDirty();

  auto plan =
      BuildChestSavePlan(rom_.get(), static_cast<int>(rooms.size()),
                         [&rooms](int room_id) { return &rooms[room_id]; });
  ASSERT_TRUE(plan.ok()) << plan.status().message();
  ASSERT_TRUE(ApplyChestSavePlan(rom_.get(), *plan, [&rooms](int id) {
                return &rooms[id];
              }).ok());

  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 12);
  EXPECT_EQ(rom_->data()[kChestsLengthPointer + 1], 0);
  const std::array<uint8_t, 15> expected = {
      5, 0x00, 0x10,  // room 5 first chest moved into hole 0
      9, 0x00, 0xBB,  // untouched room 9 byte-identical
      5, 0x80, 0x20,  // room 5 second (big) chest shifted to slot 2
      8, 0x00, 0xCC,  // untouched room 8 byte-identical
      5, 0x80, 0x20,  // obsolete physical tail left untouched
  };
  EXPECT_TRUE(std::equal(expected.begin(), expected.end(),
                         rom_->data() + kChestDataPc));

  Room r5(5, rom_.get());
  r5.LoadChests();
  ASSERT_EQ(r5.GetChests().size(), 2u);
  EXPECT_EQ(r5.GetChests()[0].id, 0x10);
  EXPECT_FALSE(r5.GetChests()[0].size);
  EXPECT_EQ(r5.GetChests()[1].id, 0x20);
  EXPECT_TRUE(r5.GetChests()[1].size);

  Room r6(6, rom_.get());
  r6.LoadChests();
  EXPECT_TRUE(r6.GetChests().empty());
}

TEST_F(DungeonSaveTest, BuildChestSavePlan_RefusesOpaqueTailRelocation) {
  SetupChestTable();
  SeedChestRecords({{1, 0x10, false}, {0x13D, 0x7A, false}});
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[1] = Room(1, rom_.get());
  rooms[1].LoadChests();
  rooms[1].GetChests().clear();
  rooms[1].MarkChestsDirty();
  const auto before = rom_->vector();
  EXPECT_FALSE(SaveAllChests(rom_.get(), rooms).ok());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[1].chests_dirty());
}

TEST_F(DungeonSaveTest,
       ChestIdentityGuardsCoverUnchangedItemAndRejectTampering) {
  SetupChestTable();
  SeedChestRecords({{2, 0x20, false}});
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[2] = Room(2, rom_.get());
  rooms[2].LoadChests();
  rooms[2].GetChests()[0].size = true;
  rooms[2].MarkChestsDirty();
  auto lookup = [&rooms](int id) -> const Room* {
    return &rooms[id];
  };
  const auto plan = BuildChestSavePlan(rom_.get(), rooms.size(), lookup);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->write_ranges(), (std::vector<std::pair<uint32_t, uint32_t>>{
                                      {kChestDataPc + 1, kChestDataPc + 2}}));
  EXPECT_EQ(plan->identity_guard_ranges,
            (std::vector<std::pair<uint32_t, uint32_t>>{
                {kChestDataPc, kChestDataPc + 3}}));
  auto forged = *plan;
  forged.identity_guard_ranges.clear();
  const auto before = rom_->vector();
  EXPECT_FALSE(ApplyChestSavePlan(rom_.get(), forged, lookup).ok());
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[2].chests_dirty());
}

TEST_F(DungeonSaveTest, SaveAllChests_AtCapacityWrites01F8ByteLength) {
  SetupChestTable();
  std::vector<Room> rooms(kNumberOfRooms);
  for (int i = 0; i < kChestTableCapacityRecords; ++i) {
    rooms[0].GetChests().push_back(chest_data{static_cast<uint8_t>(i), false});
  }
  rooms[0].MarkChestsDirty();

  const auto status = SaveAllChests(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->data()[kChestsLengthPointer], 0xF8);
  EXPECT_EQ(rom_->data()[kChestsLengthPointer + 1], 0x01);
  EXPECT_FALSE(rooms[0].chests_dirty());
}

TEST_F(DungeonSaveTest, SaveAllChests_OverCapacityFailsWithoutMutation) {
  SetupChestTable();
  std::vector<Room> rooms(kNumberOfRooms);
  for (int i = 0; i < kChestTableCapacityRecords + 1; ++i) {
    rooms[0].GetChests().push_back(chest_data{static_cast<uint8_t>(i), false});
  }
  rooms[0].MarkChestsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllChests(rom_.get(), rooms);

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[0].chests_dirty());
}

TEST_F(DungeonSaveTest, SaveAllPotItems_LoadedRoomWritesEntriesAndTerminator) {
  SetupPotItemTable();

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);

  PotItem item;
  item.position = 0x1234;
  item.item = 0x56;
  rooms[0].GetPotItems().push_back(item);
  rooms[0].MarkPotItemsDirty();

  auto status = SaveAllPotItems(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 0], 0x34);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 1], 0x12);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 2], 0x56);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 3], 0xFF);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 4], 0xFF);
}

TEST_F(DungeonSaveTest, SaveAllPotItems_ReloadedRoomMatchesSerializedState) {
  SetupPotItemTable();

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);

  PotItem first;
  first.position = 0x1234;
  first.item = 0x56;
  rooms[0].GetPotItems().push_back(first);

  PotItem second;
  second.position = 0x5678;
  second.item = 0x9A;
  rooms[0].GetPotItems().push_back(second);
  rooms[0].MarkPotItemsDirty();

  auto status = SaveAllPotItems(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status.message();

  Room reloaded_room(0, rom_.get());
  reloaded_room.LoadPotItems();

  ASSERT_EQ(reloaded_room.GetPotItems().size(), 2u);
  EXPECT_EQ(reloaded_room.GetPotItems()[0].position, 0x1234);
  EXPECT_EQ(reloaded_room.GetPotItems()[0].item, 0x56);
  EXPECT_EQ(reloaded_room.GetPotItems()[1].position, 0x5678);
  EXPECT_EQ(reloaded_room.GetPotItems()[1].item, 0x9A);
}

TEST_F(DungeonSaveTest, SaveAllPotItems_MovedFlaggedPositionReloadsExactly) {
  SetupPotItemTable();
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);
  const auto position = EncodePotItemPosition(304, 312, 0xA660);
  ASSERT_TRUE(position);
  rooms[0].GetPotItems().push_back({*position, 7});
  rooms[0].MarkPotItemsDirty();
  ASSERT_TRUE(SaveAllPotItems(rom_.get(), rooms).ok());
  Room reloaded(0, rom_.get());
  reloaded.LoadPotItems();
  ASSERT_EQ(reloaded.GetPotItems().size(), 1);
  const auto& item = reloaded.GetPotItems()[0];
  EXPECT_EQ(item.position, 0xB3CC);
  EXPECT_EQ(item.GetPixelX(), 304);
  EXPECT_EQ(item.GetPixelY(), 312);
  EXPECT_EQ(item.item, 7);
}

TEST_F(DungeonSaveTest, SaveAllPotItems_UnloadedRoomPreservesExistingRomData) {
  SetupPotItemTable();
  SeedPotItemBytes(kPotRoom0Pc, {0x34, 0x12, 0x56, 0xFF, 0xFF});

  std::vector<Room> rooms(kNumberOfRooms);

  auto status = SaveAllPotItems(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 0], 0x34);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 1], 0x12);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 2], 0x56);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 3], 0xFF);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 4], 0xFF);
}

TEST_F(DungeonSaveTest, SaveAllPotItems_LoadedRoomWithNoItemsWritesTerminator) {
  SetupPotItemTable();
  SeedPotItemBytes(kPotRoom0Pc, {0x34, 0x12, 0x56, 0xFF, 0xFF});

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);
  // No pot items added in memory, but we mark dirty to declare
  // "this room's empty state is intentional and should overwrite
  // the seeded vanilla bytes with a fresh terminator".
  rooms[0].MarkPotItemsDirty();

  auto status = SaveAllPotItems(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 0], 0xFF);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 1], 0xFF);
}

TEST_F(DungeonSaveTest, SaveAllPotItems_DirtyRoomTooLargeFailsAndStaysDirty) {
  SetupPotItemTable();
  SeedPotItemBytes(kPotRoom0Pc, {0x34, 0x12, 0x56, 0xFF, 0xFF});

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetLoaded(true);

  for (int i = 0; i < 11; ++i) {
    PotItem item;
    item.position = static_cast<uint16_t>(0x1200 + i);
    item.item = static_cast<uint8_t>(0x40 + i);
    rooms[0].GetPotItems().push_back(item);
  }
  rooms[0].MarkPotItemsDirty();

  auto status = SaveAllPotItems(rom_.get(), rooms);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(std::string(status.message()).find("pot item data too large"),
            std::string::npos);
  EXPECT_TRUE(rooms[0].pot_items_dirty());
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 0], 0x34);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 1], 0x12);
  EXPECT_EQ(rom_->data()[kPotRoom0Pc + 2], 0x56);
}

TEST_F(DungeonSaveTest, SaveAllPotItems_FinalStreamExactFitStopsAtHardEnd) {
  SetupPotItemTable();
  constexpr int kSerializedSize = (5 * 3) + 2;
  constexpr int kStreamStart = kRoomItemsDataEnd - kSerializedSize;
  SetPotRoomPointer(0, kStreamStart);
  rom_->mutable_data()[kRoomItemsDataEnd] = 0xA5;

  std::vector<Room> rooms(kNumberOfRooms);
  for (int i = 0; i < 5; ++i) {
    rooms[0].GetPotItems().push_back(PotItem{static_cast<uint16_t>(0x1200 + i),
                                             static_cast<uint8_t>(0x40 + i)});
  }
  rooms[0].MarkPotItemsDirty();

  const auto status = SaveAllPotItems(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(rom_->data()[kRoomItemsDataEnd - 2], 0xFF);
  EXPECT_EQ(rom_->data()[kRoomItemsDataEnd - 1], 0xFF);
  EXPECT_EQ(rom_->data()[kRoomItemsDataEnd], 0xA5);
  EXPECT_FALSE(rooms[0].pot_items_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllPotItems_FinalStreamOneByteOverHardEndFailsWithoutMutation) {
  SetupPotItemTable();
  constexpr int kSerializedSize = (6 * 3) + 2;
  constexpr int kAvailableSize = kSerializedSize - 1;
  constexpr int kStreamStart = kRoomItemsDataEnd - kAvailableSize;
  SetPotRoomPointer(0, kStreamStart);

  std::vector<Room> rooms(kNumberOfRooms);
  for (int i = 0; i < 6; ++i) {
    rooms[0].GetPotItems().push_back(PotItem{static_cast<uint16_t>(0x1200 + i),
                                             static_cast<uint8_t>(0x40 + i)});
  }
  rooms[0].MarkPotItemsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllPotItems(rom_.get(), rooms);

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[0].pot_items_dirty());
}

TEST_F(DungeonSaveTest, SaveAllPotItems_SharedStreamFailsWithoutMutation) {
  SetupPotItemTable();
  SetPotRoomPointer(1, kPotRoom0Pc);
  SeedPotItemBytes(kPotRoom0Pc, {0x34, 0x12, 0x56, 0xFF, 0xFF});

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetPotItems().push_back(PotItem{0x5678, 0x9A});
  rooms[0].MarkPotItemsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllPotItems(rom_.get(), rooms);

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[0].pot_items_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllPotItems_RepackDetachesDirtyRoomFromSharedEmptyStream) {
  SetupSharedPotItemTable();
  auto layout = MakePotRepackLayout({0x00E100, 0x00E140});
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetPotItems().push_back(PotItem{0x1234, 0x56});
  rooms[0].MarkPotItemsDirty();

  const auto status =
      SaveAllPotItems(rom_.get(), absl::MakeConstSpan(rooms), &layout);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_FALSE(rooms[0].pot_items_dirty());
  EXPECT_EQ(GetPotRoomPointer(0), 0x00E100);
  EXPECT_EQ(GetPotRoomPointer(1), 0x00E105);
  EXPECT_NE(GetPotRoomPointer(0), GetPotRoomPointer(1));
  Room reloaded(0, rom_.get());
  reloaded.LoadPotItems();
  ASSERT_EQ(reloaded.GetPotItems().size(), 1u);
  EXPECT_EQ(reloaded.GetPotItems()[0].position, 0x1234);
  EXPECT_EQ(reloaded.GetPotItems()[0].item, 0x56);
}

TEST_F(DungeonSaveTest, SaveAllPotItems_RepackAcceptsExactFit) {
  SetupSharedPotItemTable();
  auto layout = MakePotRepackLayout({0x00E100, 0x00E107});
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetPotItems().push_back(PotItem{0x1234, 0x56});
  rooms[0].MarkPotItemsDirty();

  const auto status =
      SaveAllPotItems(rom_.get(), absl::MakeConstSpan(rooms), &layout);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_FALSE(rooms[0].pot_items_dirty());
  EXPECT_EQ(GetPotRoomPointer(0), 0x00E100);
  EXPECT_EQ(GetPotRoomPointer(1), 0x00E105);
}

TEST_F(DungeonSaveTest,
       SaveAllPotItems_RepackFailurePreservesRomAndDirtyState) {
  SetupSharedPotItemTable();
  auto layout = MakePotRepackLayout({0x00E100, 0x00E106});
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetPotItems().push_back(PotItem{0x1234, 0x56});
  rooms[0].MarkPotItemsDirty();
  const auto before = rom_->vector();

  const auto status =
      SaveAllPotItems(rom_.get(), absl::MakeConstSpan(rooms), &layout);

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[0].pot_items_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllPotItems_UsesNearestPhysicalPointerInsteadOfNextRoomId) {
  SetupPotItemTable();
  SetPotRoomPointer(1, kPotRoom2Pc);
  SetPotRoomPointer(2, kPotRoom1Pc);

  std::vector<Room> rooms(kNumberOfRooms);
  for (int i = 0; i < 11; ++i) {
    rooms[0].GetPotItems().push_back(PotItem{static_cast<uint16_t>(0x1200 + i),
                                             static_cast<uint8_t>(0x40 + i)});
  }
  rooms[0].MarkPotItemsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllPotItems(rom_.get(), rooms);

  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[0].pot_items_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllPotItems_PreflightsAllDirtyRoomsBeforeFirstWrite) {
  SetupPotItemTable();
  SetPotRoomPointer(2, kPotRoom1Pc);
  SeedPotItemBytes(kPotRoom0Pc, {0x34, 0x12, 0x56, 0xFF, 0xFF});

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetPotItems().push_back(PotItem{0x5678, 0x9A});
  rooms[0].MarkPotItemsDirty();
  rooms[1].GetPotItems().push_back(PotItem{0x1111, 0x22});
  rooms[1].MarkPotItemsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllPotItems(rom_.get(), rooms);

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(rooms[0].pot_items_dirty());
  EXPECT_TRUE(rooms[1].pot_items_dirty());
}

TEST_F(DungeonSaveTest, DungeonSpawnPointWriteRangesAreExactAndNonAliased) {
  constexpr int kSpawnId = 2;
  auto loaded = DungeonSpawnPoint::Load(*rom_, kSpawnId);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  std::array<DungeonSpawnPoint, kNumDungeonSpawnPoints> spawn_points{};
  spawn_points[kSpawnId] = *loaded;
  spawn_points[kSpawnId].MarkDirty();

  const std::vector<DungeonSpawnPointWriteRange> expected = {
      {kDungeonSpawnRoom + kSpawnId * 2, kDungeonSpawnRoom + kSpawnId * 2 + 2},
      {kDungeonSpawnCameraScrollBoundaries + kSpawnId * 8,
       kDungeonSpawnCameraScrollBoundaries + kSpawnId * 8 + 8},
      {kDungeonSpawnHorizontalScroll + kSpawnId * 2,
       kDungeonSpawnHorizontalScroll + kSpawnId * 2 + 2},
      {kDungeonSpawnVerticalScroll + kSpawnId * 2,
       kDungeonSpawnVerticalScroll + kSpawnId * 2 + 2},
      {kDungeonSpawnYCoordinate + kSpawnId * 2,
       kDungeonSpawnYCoordinate + kSpawnId * 2 + 2},
      {kDungeonSpawnXCoordinate + kSpawnId * 2,
       kDungeonSpawnXCoordinate + kSpawnId * 2 + 2},
      {kDungeonSpawnCameraTriggerY + kSpawnId * 2,
       kDungeonSpawnCameraTriggerY + kSpawnId * 2 + 2},
      {kDungeonSpawnCameraTriggerX + kSpawnId * 2,
       kDungeonSpawnCameraTriggerX + kSpawnId * 2 + 2},
      {kDungeonSpawnMainGfx + kSpawnId, kDungeonSpawnMainGfx + kSpawnId + 1},
      {kDungeonSpawnFloor + kSpawnId, kDungeonSpawnFloor + kSpawnId + 1},
      {kDungeonSpawnDungeonId + kSpawnId,
       kDungeonSpawnDungeonId + kSpawnId + 1},
      {kDungeonSpawnLayer + kSpawnId, kDungeonSpawnLayer + kSpawnId + 1},
      {kDungeonSpawnCameraScrollController + kSpawnId,
       kDungeonSpawnCameraScrollController + kSpawnId + 1},
      {kDungeonSpawnQuadrant + kSpawnId, kDungeonSpawnQuadrant + kSpawnId + 1},
      {kDungeonSpawnOverworldDoorTilemap + kSpawnId * 2,
       kDungeonSpawnOverworldDoorTilemap + kSpawnId * 2 + 2},
      {kDungeonSpawnEntranceId + kSpawnId * 2,
       kDungeonSpawnEntranceId + kSpawnId * 2 + 2},
      {kDungeonSpawnSong + kSpawnId, kDungeonSpawnSong + kSpawnId + 1},
  };

  const auto ranges = CollectDirtyDungeonSpawnPointWriteRanges(spawn_points);
  EXPECT_EQ(ranges, expected);
  size_t unique_bytes = 0;
  for (const auto& [begin, end] : ranges) {
    unique_bytes += end - begin;
  }
  EXPECT_EQ(ranges.size(), 17u);
  EXPECT_EQ(unique_bytes, 33u);
  EXPECT_EQ(std::count(ranges.begin(), ranges.end(),
                       DungeonSpawnPointWriteRange{
                           kDungeonSpawnQuadrant + kSpawnId,
                           kDungeonSpawnQuadrant + kSpawnId + 1}),
            1);
  EXPECT_EQ(kStartingEntranceDoor, kStartingEntranceScrollQuadrant);
}

TEST_F(DungeonSaveTest,
       DungeonSpawnPointLoadKeepsRoomDoorTilemapAndEntranceIdDistinct) {
  constexpr int kSpawnId = 1;
  ASSERT_TRUE(rom_->WriteShort(kDungeonSpawnRoom + kSpawnId * 2, 0x01AB).ok());
  ASSERT_TRUE(
      rom_->WriteShort(kDungeonSpawnHorizontalScroll + kSpawnId * 2, 0x1234)
          .ok());
  ASSERT_TRUE(
      rom_->WriteShort(kDungeonSpawnVerticalScroll + kSpawnId * 2, 0x5678)
          .ok());
  ASSERT_TRUE(rom_->WriteByte(kDungeonSpawnQuadrant + kSpawnId, 0x21).ok());
  ASSERT_TRUE(
      rom_->WriteShort(kDungeonSpawnOverworldDoorTilemap + kSpawnId * 2, 0xA5C3)
          .ok());
  ASSERT_TRUE(
      rom_->WriteShort(kDungeonSpawnEntranceId + kSpawnId * 2, 0x0084).ok());

  auto loaded = DungeonSpawnPoint::Load(*rom_, kSpawnId);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->room_id, 0x01AB);
  EXPECT_EQ(loaded->horizontal_scroll, 0x1234);
  EXPECT_EQ(loaded->vertical_scroll, 0x5678);
  EXPECT_EQ(loaded->quadrant, 0x21);
  EXPECT_EQ(loaded->overworld_door_tilemap, 0xA5C3);
  EXPECT_EQ(loaded->entrance_id, 0x0084);

  const RoomEntrance navigation_view(rom_.get(), kSpawnId, true);
  EXPECT_EQ(navigation_view.room_, 0x01AB);
  EXPECT_EQ(navigation_view.camera_x_, 0x1234);
  EXPECT_EQ(navigation_view.camera_y_, 0x5678);
  EXPECT_EQ(navigation_view.scroll_quadrant_, 0x21);
  EXPECT_EQ(navigation_view.door_, 0);
  EXPECT_EQ(static_cast<uint16_t>(navigation_view.exit_), 0xA5C3);
}

TEST_F(DungeonSaveTest,
       SaveAllDungeonSpawnPointsWritesOnlyExactDedicatedRecord) {
  constexpr int kSpawnId = 2;
  auto loaded = DungeonSpawnPoint::Load(*rom_, kSpawnId);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  std::array<DungeonSpawnPoint, kNumDungeonSpawnPoints> spawn_points{};
  spawn_points[kSpawnId] = *loaded;
  auto& spawn = spawn_points[kSpawnId];
  spawn.room_id = 0x01AB;
  spawn.camera_scroll_boundaries = {0x10, 0x11, 0x12, 0x13,
                                    0x14, 0x15, 0x16, 0x17};
  spawn.horizontal_scroll = 0x1234;
  spawn.vertical_scroll = 0x2345;
  spawn.y_coordinate = 0x3456;
  spawn.x_coordinate = 0x4567;
  spawn.camera_trigger_y = 0x5678;
  spawn.camera_trigger_x = 0x6789;
  spawn.main_gfx = 0x11;
  spawn.floor = 0xFE;
  spawn.dungeon_id = 0x22;
  spawn.layer = 0x31;
  spawn.camera_scroll_controller = 0x42;
  spawn.quadrant = 0x21;
  spawn.overworld_door_tilemap = 0xA5C3;
  spawn.entrance_id = 0x0084;
  spawn.song = 0x33;
  spawn.MarkDirty();
  const auto before = rom_->vector();
  const auto expected_ranges = DungeonSpawnPointWriteRanges(kSpawnId);

  const absl::Status status =
      SaveAllDungeonSpawnPoints(rom_.get(), spawn_points);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_FALSE(spawn.dirty());
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (before[pc] == rom_->data()[pc]) {
      continue;
    }
    EXPECT_TRUE(std::any_of(expected_ranges.begin(), expected_ranges.end(),
                            [pc](const DungeonSpawnPointWriteRange& range) {
                              return range.first <= pc && pc < range.second;
                            }))
        << "Spawn write escaped exact ranges at PC 0x" << std::hex << pc;
  }

  auto reopened = DungeonSpawnPoint::Load(*rom_, kSpawnId);
  ASSERT_TRUE(reopened.ok()) << reopened.status();
  EXPECT_EQ(reopened->room_id, 0x01AB);
  EXPECT_EQ(
      reopened->camera_scroll_boundaries,
      (std::array<uint8_t, 8>{0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17}));
  EXPECT_EQ(reopened->horizontal_scroll, 0x1234);
  EXPECT_EQ(reopened->vertical_scroll, 0x2345);
  EXPECT_EQ(reopened->y_coordinate, 0x3456);
  EXPECT_EQ(reopened->x_coordinate, 0x4567);
  EXPECT_EQ(reopened->camera_trigger_y, 0x5678);
  EXPECT_EQ(reopened->camera_trigger_x, 0x6789);
  EXPECT_EQ(reopened->main_gfx, 0x11);
  EXPECT_EQ(reopened->floor, 0xFE);
  EXPECT_EQ(reopened->dungeon_id, 0x22);
  EXPECT_EQ(reopened->layer, 0x31);
  EXPECT_EQ(reopened->camera_scroll_controller, 0x42);
  EXPECT_EQ(reopened->overworld_door_tilemap, 0xA5C3);
  EXPECT_EQ(reopened->entrance_id, 0x0084);
  EXPECT_EQ(reopened->quadrant, 0x21);
  EXPECT_EQ(reopened->song, 0x33);
}

TEST_F(DungeonSaveTest,
       SaveAllDungeonSpawnPointsPreflightsEveryRecordBeforeFirstWrite) {
  std::array<DungeonSpawnPoint, kNumDungeonSpawnPoints> spawn_points{};
  for (int spawn_id : {0, 1}) {
    auto loaded = DungeonSpawnPoint::Load(*rom_, spawn_id);
    ASSERT_TRUE(loaded.ok()) << loaded.status();
    spawn_points[spawn_id] = *loaded;
  }
  spawn_points[0].room_id = 1;
  spawn_points[0].MarkDirty();
  spawn_points[1].room_id = 0x0200;
  spawn_points[1].MarkDirty();
  const auto before = rom_->vector();

  const absl::Status status =
      SaveAllDungeonSpawnPoints(rom_.get(), spawn_points);

  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(spawn_points[0].dirty());
  EXPECT_TRUE(spawn_points[1].dirty());
}

TEST_F(DungeonSaveTest,
       DungeonSpawnPointRejectsInvalidIdsAndTruncatedRomBeforeMutation) {
  auto loaded = DungeonSpawnPoint::Load(*rom_, 2);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  loaded->room_id = 1;
  loaded->MarkDirty();
  const auto before = rom_->vector();

  const absl::Status mismatch = loaded->Save(rom_.get(), 3);
  EXPECT_EQ(mismatch.code(), absl::StatusCode::kInvalidArgument) << mismatch;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(loaded->dirty());

  loaded->entrance_id = kNumRegularDungeonEntrances;
  const absl::Status invalid_entrance = loaded->Save(rom_.get(), 2);
  EXPECT_EQ(invalid_entrance.code(), absl::StatusCode::kOutOfRange)
      << invalid_entrance;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(loaded->dirty());

  Rom truncated;
  ASSERT_TRUE(
      truncated.LoadFromData(std::vector<uint8_t>(kDungeonSpawnSong, 0)).ok());
  const auto truncated_before = truncated.vector();
  auto truncated_load = DungeonSpawnPoint::Load(truncated, 0);
  EXPECT_EQ(truncated_load.status().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(truncated.vector(), truncated_before);
}

TEST_F(DungeonSaveTest, SaveAllDungeonEntrances_WritesDirtyRegularEntrance) {
  std::array<RoomEntrance, kNumDungeonEntranceSlots> entrances{};
  entrances[kNumDungeonSpawnPoints + 3] = RoomEntrance(rom_.get(), 3, false);
  auto& entrance = entrances[kNumDungeonSpawnPoints + 3];
  entrance.room_ = 0x0123;
  entrance.x_position_ = 0x0456;
  entrance.y_position_ = 0x0789;
  entrance.camera_x_ = 0x0102;
  entrance.camera_y_ = 0x0304;
  entrance.camera_trigger_x_ = 0x0506;
  entrance.camera_trigger_y_ = 0x0708;
  entrance.exit_ = 0x0009;
  entrance.blockset_ = 0x0A;
  entrance.music_ = 0x0B;
  entrance.dungeon_id_ = 0x0C;
  entrance.door_ = 0x0D;
  entrance.floor_ = 0x0E;
  entrance.ladder_bg_ = 0x0F;
  entrance.scrolling_ = 0x10;
  entrance.scroll_quadrant_ = 0x11;
  entrance.camera_boundary_qn_ = 0x12;
  entrance.camera_boundary_fn_ = 0x13;
  entrance.camera_boundary_qs_ = 0x14;
  entrance.camera_boundary_fs_ = 0x15;
  entrance.camera_boundary_qw_ = 0x16;
  entrance.camera_boundary_fw_ = 0x17;
  entrance.camera_boundary_qe_ = 0x18;
  entrance.camera_boundary_fe_ = 0x19;
  entrance.MarkDirty();

  auto status = SaveAllDungeonEntrances(rom_.get(), entrances);
  ASSERT_TRUE(status.ok()) << status.message();

  const int entrance_id = 3;
  EXPECT_EQ(rom_->data()[kEntranceRoom + entrance_id * 2], 0x23);
  EXPECT_EQ(rom_->data()[kEntranceRoom + entrance_id * 2 + 1], 0x01);
  EXPECT_EQ(rom_->data()[kEntranceXPosition + entrance_id * 2], 0x56);
  EXPECT_EQ(rom_->data()[kEntranceYPosition + entrance_id * 2], 0x89);
  EXPECT_EQ(rom_->data()[kEntranceBlockset + entrance_id], 0x0A);
  EXPECT_EQ(rom_->data()[kEntranceMusic + entrance_id], 0x0B);
  EXPECT_EQ(rom_->data()[kEntranceScrollEdge + entrance_id * 8], 0x12);
  EXPECT_EQ(rom_->data()[kEntranceScrollEdge + entrance_id * 8 + 7], 0x19);
  EXPECT_FALSE(entrance.dirty());
}

TEST_F(DungeonSaveTest, CollectDirtyRegularDungeonEntranceWriteRangesIsExact) {
  constexpr int kEntranceId = 3;
  std::array<RoomEntrance, kNumDungeonEntranceSlots> entrances{};
  entrances[kNumDungeonSpawnPoints + kEntranceId].MarkDirty();

  const std::vector<DungeonEntranceWriteRange> expected = {
      {kEntranceRoom + kEntranceId * 2, kEntranceRoom + kEntranceId * 2 + 2},
      {kEntranceScrollEdge + kEntranceId * 8,
       kEntranceScrollEdge + kEntranceId * 8 + 8},
      {kEntranceYScroll + kEntranceId * 2,
       kEntranceYScroll + kEntranceId * 2 + 2},
      {kEntranceXScroll + kEntranceId * 2,
       kEntranceXScroll + kEntranceId * 2 + 2},
      {kEntranceYPosition + kEntranceId * 2,
       kEntranceYPosition + kEntranceId * 2 + 2},
      {kEntranceXPosition + kEntranceId * 2,
       kEntranceXPosition + kEntranceId * 2 + 2},
      {kEntranceCameraYTrigger + kEntranceId * 2,
       kEntranceCameraYTrigger + kEntranceId * 2 + 2},
      {kEntranceCameraXTrigger + kEntranceId * 2,
       kEntranceCameraXTrigger + kEntranceId * 2 + 2},
      {kEntranceBlockset + kEntranceId, kEntranceBlockset + kEntranceId + 1},
      {kEntranceFloor + kEntranceId, kEntranceFloor + kEntranceId + 1},
      {kEntranceDungeon + kEntranceId, kEntranceDungeon + kEntranceId + 1},
      {kEntranceDoor + kEntranceId, kEntranceDoor + kEntranceId + 1},
      {kEntranceLadderBG + kEntranceId, kEntranceLadderBG + kEntranceId + 1},
      {kEntrancescrolling + kEntranceId, kEntrancescrolling + kEntranceId + 1},
      {kEntranceScrollQuadrant + kEntranceId,
       kEntranceScrollQuadrant + kEntranceId + 1},
      {kEntranceExit + kEntranceId * 2, kEntranceExit + kEntranceId * 2 + 2},
      {kEntranceMusic + kEntranceId, kEntranceMusic + kEntranceId + 1},
  };

  const auto ranges_or =
      CollectDirtyRegularDungeonEntranceWriteRanges(*rom_, entrances);
  ASSERT_TRUE(ranges_or.ok()) << ranges_or.status();
  const auto& ranges = *ranges_or;
  EXPECT_EQ(ranges, expected);
  size_t unique_bytes = 0;
  for (const auto& [begin, end] : ranges) {
    unique_bytes += end - begin;
  }
  EXPECT_EQ(ranges.size(), 17u);
  EXPECT_EQ(unique_bytes, 32u);
}

TEST_F(DungeonSaveTest,
       SaveAllDungeonEntrances_PreflightsEveryRegularBeforeFirstWrite) {
  std::array<RoomEntrance, kNumDungeonEntranceSlots> entrances{};
  entrances[kNumDungeonSpawnPoints] = RoomEntrance(rom_.get(), 0, false);
  entrances[kNumDungeonSpawnPoints + 1] = RoomEntrance(rom_.get(), 1, false);
  auto& first = entrances[kNumDungeonSpawnPoints];
  first.room_ = 1;
  first.MarkDirty();
  auto& invalid = entrances[kNumDungeonSpawnPoints + 1];
  invalid.room_ = kNumberOfRooms;
  invalid.MarkDirty();
  const auto before = rom_->vector();

  const absl::Status status = SaveAllDungeonEntrances(rom_.get(), entrances);

  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(first.dirty());
  EXPECT_TRUE(invalid.dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllDungeonEntrances_RejectsOutOfBoundsRangeBeforeMutation) {
  ASSERT_TRUE(rom_->LoadFromData(std::vector<uint8_t>(kEntranceMusic, 0)).ok());
  std::array<RoomEntrance, kNumDungeonEntranceSlots> entrances{};
  auto& entrance = entrances[kNumDungeonSpawnPoints];
  entrance.room_ = 1;
  entrance.MarkDirty();
  const auto before = rom_->vector();

  const absl::Status status = SaveAllDungeonEntrances(rom_.get(), entrances);

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(entrance.dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllDungeonEntrances_RejectsDirtySpawnBeforeMutation) {
  std::array<RoomEntrance, kNumDungeonEntranceSlots> entrances{};
  entrances[kNumDungeonSpawnPoints] = RoomEntrance(rom_.get(), 0, false);
  entrances[2] = RoomEntrance(rom_.get(), 2, true);
  auto& regular = entrances[kNumDungeonSpawnPoints];
  regular.room_ = 1;
  regular.MarkDirty();
  auto& spawn = entrances[2];
  spawn.room_ = 0x0034;
  spawn.MarkDirty();
  const auto before = rom_->vector();

  const absl::Status status = SaveAllDungeonEntrances(rom_.get(), entrances);

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(spawn.dirty());
  EXPECT_TRUE(regular.dirty());
}

TEST_F(DungeonSaveTest,
       RoomEntranceSave_DirectSpawnModelFailsClosedWithoutMutation) {
  RoomEntrance spawn(rom_.get(), 2, true);
  spawn.room_ = 0x0034;
  spawn.MarkDirty();
  const auto before = rom_->vector();

  const absl::Status status = spawn.Save(rom_.get(), 2, true);

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_NE(std::string(status.message()).find("dedicated spawn ROM schema"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(spawn.dirty());
}

TEST_F(DungeonSaveTest,
       RoomEntranceSave_RegularModelPassedAsSpawnFailsClosedWithoutMutation) {
  RoomEntrance entrance(rom_.get(), 3, false);
  entrance.room_ = 0x0123;
  entrance.MarkDirty();
  const auto before = rom_->vector();

  const absl::Status status = entrance.Save(rom_.get(), 3, true);

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_NE(std::string(status.message()).find("dedicated spawn ROM schema"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(entrance.dirty());
}

TEST_F(DungeonSaveTest, RoomEntranceSave_InvalidRegularIdsFailBeforeMutation) {
  for (const int invalid_id : {-1, kNumRegularDungeonEntrances}) {
    SCOPED_TRACE(invalid_id);
    RoomEntrance entrance(rom_.get(), 3, false);
    entrance.room_ = 0x0123;
    entrance.MarkDirty();
    const auto before = rom_->vector();

    const absl::Status status = entrance.Save(rom_.get(), invalid_id, false);

    EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange) << status;
    EXPECT_EQ(rom_->vector(), before);
    EXPECT_TRUE(entrance.dirty());
  }
}

TEST_F(DungeonSaveTest,
       RoomEntranceSave_SpawnModelAsRegularFailsBeforeMutation) {
  RoomEntrance spawn(rom_.get(), 2, true);
  spawn.room_ = 0x0034;
  spawn.MarkDirty();
  const auto before = rom_->vector();

  const absl::Status status = spawn.Save(rom_.get(), 2, false);

  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(spawn.dirty());
}

TEST_F(DungeonSaveTest, RoomEntranceSave_ModelIdMismatchFailsBeforeMutation) {
  RoomEntrance entrance(rom_.get(), 3, false);
  entrance.room_ = 0x0123;
  entrance.MarkDirty();
  const auto before = rom_->vector();

  const absl::Status status = entrance.Save(rom_.get(), 4, false);

  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(entrance.dirty());
}

TEST_F(DungeonSaveTest, SaveAllCollision_DirtyRoomWithoutCustomRegionFails) {
  std::vector<uint8_t> small_data(0x100000, 0);
  rom_->LoadFromData(small_data);

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].SetCollisionTile(1, 1, 0x2A);

  auto status = SaveAllCollision(rom_.get(), absl::MakeSpan(rooms));
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
}

TEST_F(DungeonSaveTest, SaveAllPits_ValidRegionPreservesExistingBytes) {
  SetupPitRegion();

  const auto before0 = rom_->data()[kPitDataPc + 0];
  const auto before1 = rom_->data()[kPitDataPc + 1];

  auto status = SaveAllPits(rom_.get());
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kPitDataPc + 0], before0);
  EXPECT_EQ(rom_->data()[kPitDataPc + 1], before1);
}

TEST_F(DungeonSaveTest, SaveAllBlocks_ValidRegionsPreserveExistingBytes) {
  SetupBlockRegions();

  auto status = SaveAllBlocks(rom_.get());
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 0], 0xAA);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 1], 0xBB);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 2], 0xCC);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 3], 0xDD);
}

TEST_F(DungeonSaveTest, BlockWriteRangesPlanPreservesRomAndRoomIdentity) {
  SetupBlockRegions();
  const auto original = EncodePushableBlockEntry({0, 10, 20, 1, 0});
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = original.b1;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = original.b2;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = original.b3;
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = original.b4;
  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  room.AddTileObject(MakePushableBlock(11, 20, 1));
  ASSERT_TRUE(room.blocks_dirty());
  ASSERT_EQ(room.GetTileObjects()[0].block_load_order(), 0);
  ASSERT_EQ(room.GetTileObjects()[1].block_load_order(),
            RoomObject::kBlockLoadOrderNew);
  const auto lookup = [&room](int id) -> const Room* {
    return id == 0 ? &room : nullptr;
  };
  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();

  const auto ranges = GetBlockSaveWriteRanges(rom_.get(), 1, lookup);
  ASSERT_TRUE(ranges.ok()) << ranges.status();
  EXPECT_EQ(*ranges, (std::vector<std::pair<uint32_t, uint32_t>>{
                         {kBlocksRegion1Pc, kBlocksRegion1Pc + 8},
                         {kBlocksLength, kBlocksLength + 2}}));
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room.blocks_dirty());
  EXPECT_TRUE(room.AreBlocksLoaded());
  EXPECT_EQ(room.GetTileObjects()[0].block_load_order(), 0);
  EXPECT_EQ(room.GetTileObjects()[1].block_load_order(),
            RoomObject::kBlockLoadOrderNew);

  ASSERT_TRUE(SaveAllBlocks(rom_.get(), 1, lookup).ok());
  EXPECT_EQ(rom_->ReadWord(kBlocksLength).value(), 8);
  EXPECT_EQ(room.GetTileObjects()[1].block_load_order(), 1);
  EXPECT_FALSE(room.blocks_dirty());
}

TEST_F(DungeonSaveTest, SaveAllBlocks_RejectsCorruptLoaderOperand) {
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksPointer1 - 1] = 0xEA;  // Not LDA.l.

  const auto status = SaveAllBlocks(rom_.get());

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("LDA.l ...,X / STA.w"),
            std::string::npos);
}

TEST_F(DungeonSaveTest, SaveAllBlocks_RoomAware_RejectsCorruptLoaderOperand) {
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksPointer1 - 1] = 0xEA;  // Not LDA.l.

  const auto status =
      SaveAllBlocks(rom_.get(), 296, [this](int rid) -> const Room* {
        return rid == 0 ? room_.get() : nullptr;
      });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("LDA.l ...,X / STA.w"),
            std::string::npos);
}

TEST_F(DungeonSaveTest, LoadBlocks_RejectsCorruptLoaderOperand) {
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksPointer1 - 1] = 0xEA;  // Not LDA.l.
  RoomObject existing_block(0x0E00, 3, 3, 0, 0);
  existing_block.set_options(ObjectOption::Block);
  room_->AddTileObject(existing_block);

  room_->LoadBlocks();

  EXPECT_FALSE(room_->AreBlocksLoaded());
  ASSERT_EQ(room_->GetTileObjects().size(), 1U);
  EXPECT_NE(room_->GetTileObjects()[0].options() & ObjectOption::Block,
            ObjectOption::Nothing);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_PreservesUnmaterializedRoomBytes) {
  // Migration safety invariant: when only some rooms are
  // materialized, blocks for the other rooms (lookup returns null,
  // OR returns a Room whose blocks weren't loaded) must keep their
  // existing ROM bytes verbatim. The encoder cannot drop them just
  // because no in-memory representation was supplied.
  //
  // Setup: two encoded entries in slot 0 (room 0, materialized) and
  // slot 1 (room 5, NOT materialized). Save with a lookup that only
  // returns room_ for id=0. Both slots must come out unchanged.
  SetupBlockRegions();
  // Slot 0: room 0, px=10, py=20, upper draw, lower behavior (0x4A14).
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = 0x14;
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = 0x4A;
  // Slot 1: room 5, px=15, py=25, both selectors clear.
  //   word = (15 << 1) | (25 << 7) = 30 | 3200 = 0x0C9E
  //   → b3 = 0x9E, b4 = 0x0C.
  rom_->mutable_data()[kBlocksRegion1Pc + 4] = 0x05;
  rom_->mutable_data()[kBlocksRegion1Pc + 5] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 6] = 0x9E;
  rom_->mutable_data()[kBlocksRegion1Pc + 7] = 0x0C;
  rom_->mutable_data()[kBlocksLength] = 0x08;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;

  const std::array<uint8_t, 8> before = {0x00, 0x00, 0x14, 0x4A,
                                         0x05, 0x00, 0x9E, 0x0C};

  // Materialize room 0 only. LoadBlocks scans the global buffer for
  // matching room_id, so only slot 0 lands in tile_objects_. Room 5
  // stays unloaded — its block bytes must survive the save.
  room_->LoadBlocks();
  ASSERT_EQ(room_->GetTileObjects().size(), 1U);
  ASSERT_TRUE(room_->AreBlocksLoaded());

  // Lookup hands out room_ for id 0; everything else is null
  // (simulates an editor that only materialized room 0).
  auto status = SaveAllBlocks(rom_.get(), 296, [this](int rid) -> const Room* {
    return rid == 0 ? room_.get() : nullptr;
  });
  ASSERT_TRUE(status.ok()) << status.message();

  for (int i = 0; i < 8; ++i) {
    EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + i], before[i])
        << "byte " << i
        << " — unmaterialized room 5's block bytes must survive a save "
           "where only room 0 was materialized.";
  }
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x08);
  EXPECT_EQ(rom_->data()[kBlocksLength + 1], 0x00);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_EditedBlockPreservesUnmaterializedNeighbor) {
  // Migration safety invariant #2: an edit to a materialized room's
  // block writes through, AND an unmaterialized room's adjacent slot
  // remains byte-identical. This is the test that pins the encoder
  // boundary between "owned by editor, re-encode" and "owned by ROM,
  // preserve verbatim".
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = 0x14;  // px=10
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = 0x4A;
  rom_->mutable_data()[kBlocksRegion1Pc + 4] = 0x05;
  rom_->mutable_data()[kBlocksRegion1Pc + 5] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 6] = 0x9E;
  rom_->mutable_data()[kBlocksRegion1Pc + 7] = 0x0C;
  rom_->mutable_data()[kBlocksLength] = 0x08;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;

  room_->LoadBlocks();
  ASSERT_EQ(room_->GetTileObjects().size(), 1U);

  // Edit room 0's block: px 10 -> 30. The independent lower behavior bit is
  // preserved: (30<<1)|(20<<7)|(1<<14) = 0x4A3C.
  for (auto& obj : room_->GetTileObjects()) {
    if ((obj.options() & ObjectOption::Block) == ObjectOption::Block) {
      obj.set_x(30);
      break;
    }
  }

  auto status = SaveAllBlocks(rom_.get(), 296, [this](int rid) -> const Room* {
    return rid == 0 ? room_.get() : nullptr;
  });
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 0], 0x00);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 1], 0x00);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 2], 0x3C) << "edited px=30";
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 3], 0x4A);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 4], 0x05) << "room 5 preserved";
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 5], 0x00);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 6], 0x9E);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 7], 0x0C);
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x08);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_NoOpRoundTripPreservesPointedBytes) {
  // Real encoder invariant #1 (test-first for the SaveAllBlocks
  // follow-up). After Load → Save with no in-memory mutation, the
  // bytes at the dereferenced data region must be byte-identical to
  // the original — vanilla saves with no edits cannot reshuffle
  // anything. Single block in single room: source-order preservation
  // is trivial here, so this pins the simpler invariant first; a
  // multi-room ordering test belongs to the real ROM round-trip
  // follow-up.
  SetupBlockRegions();
  // Replace the fixture's sample 0xAA..0xDD with a real entry for
  // room 0 at (px=10, py=20, draw=upper, behavior=lower) -- the same shape used by
  // LoadBlocks_ReadsFromDereferencedPointerRegion.
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = 0x14;
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = 0x4A;

  const std::array<uint8_t, 4> before = {0x00, 0x00, 0x14, 0x4A};

  room_->LoadBlocks();
  ASSERT_EQ(room_->GetTileObjects().size(), 1U)
      << "Pre-save: LoadBlocks should have produced exactly one Block "
         "tile object.";

  auto status = SaveAllBlocks(rom_.get(), 1, [this](int rid) -> const Room* {
    return rid == 0 ? room_.get() : nullptr;
  });
  ASSERT_TRUE(status.ok()) << status.message();

  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + i], before[i])
        << "byte " << i
        << " — no-op round trip must not mutate the pointed region.";
  }
  // Length immediate also stays at 4 (one entry × 4 bytes).
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x04);
  EXPECT_EQ(rom_->data()[kBlocksLength + 1], 0x00);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsDeletingFinalEntryWithoutMutation) {
  SetupBlockRegions();
  const auto only_entry =
      EncodePushableBlockEntry({/*room_id=*/0, /*px=*/10, /*py=*/20,
                                /*draw_layer=*/1, /*behavior_layer=*/0});
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = only_entry.b1;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = only_entry.b2;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = only_entry.b3;
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = only_entry.b4;

  Room room0(0, rom_.get());
  Room room1(1, rom_.get());
  room0.LoadBlocks();
  room1.LoadBlocks();
  ASSERT_TRUE(room0.AreBlocksLoaded());
  ASSERT_TRUE(room1.AreBlocksLoaded());
  ASSERT_EQ(room0.GetTileObjects().size(), 1u);
  ASSERT_TRUE(room1.GetTileObjects().empty());

  room0.RemoveTileObject(0);
  room1.MarkBlocksDirty();
  ASSERT_TRUE(room0.blocks_dirty());
  ASSERT_TRUE(room1.blocks_dirty());
  const auto before = rom_->vector();

  const auto status = SaveAllBlocks(
      rom_.get(), 2, [&room0, &room1](int room_id) -> const Room* {
        if (room_id == 0)
          return &room0;
        if (room_id == 1)
          return &room1;
        return nullptr;
      });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("cannot be empty"),
            std::string::npos);
  EXPECT_NE(std::string(status.message()).find("at least one"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x04);
  EXPECT_EQ(rom_->data()[kBlocksLength + 1], 0x00);
  EXPECT_TRUE(room0.blocks_dirty());
  EXPECT_TRUE(room1.blocks_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsDirtyUnloadedRoomWithoutMutation) {
  SetupBlockRegions();
  Room room(0, rom_.get());
  room.AddTileObject(MakePushableBlock(/*px=*/10, /*py=*/20,
                                       /*draw_layer=*/1));
  ASSERT_FALSE(room.AreBlocksLoaded());
  ASSERT_TRUE(room.blocks_dirty());
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  ASSERT_EQ(room.GetTileObjects()[0].block_load_order(),
            RoomObject::kBlockLoadOrderNew);
  const auto before = rom_->vector();

  const auto status =
      SaveAllBlocks(rom_.get(), 1, [&room](int room_id) -> const Room* {
        return room_id == 0 ? &room : nullptr;
      });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Room 0x000"),
            std::string::npos);
  EXPECT_NE(std::string(status.message()).find("block table is not loaded"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room.blocks_dirty());
  EXPECT_EQ(room.GetTileObjects()[0].block_load_order(),
            RoomObject::kBlockLoadOrderNew);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_OneEntryWritesFourByteRuntimeLimit) {
  SetupBlockRegions();
  const auto surviving_entry =
      EncodePushableBlockEntry({/*room_id=*/0, /*px=*/10, /*py=*/20,
                                /*draw_layer=*/1, /*behavior_layer=*/0});
  const auto deleted_entry =
      EncodePushableBlockEntry({/*room_id=*/1, /*px=*/15, /*py=*/25,
                                /*draw_layer=*/0, /*behavior_layer=*/1});
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = surviving_entry.b1;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = surviving_entry.b2;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = surviving_entry.b3;
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = surviving_entry.b4;
  rom_->mutable_data()[kBlocksRegion1Pc + 4] = deleted_entry.b1;
  rom_->mutable_data()[kBlocksRegion1Pc + 5] = deleted_entry.b2;
  rom_->mutable_data()[kBlocksRegion1Pc + 6] = deleted_entry.b3;
  rom_->mutable_data()[kBlocksRegion1Pc + 7] = deleted_entry.b4;
  rom_->mutable_data()[kBlocksLength] = 0x08;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;

  Room room0(0, rom_.get());
  Room room1(1, rom_.get());
  room0.LoadBlocks();
  room1.LoadBlocks();
  ASSERT_EQ(room0.GetTileObjects().size(), 1u);
  ASSERT_EQ(room1.GetTileObjects().size(), 1u);
  EXPECT_EQ(room0.GetTileObjects()[0].block_load_order(), 0);
  EXPECT_EQ(room1.GetTileObjects()[0].block_load_order(), 1);

  room0.MarkBlocksDirty();
  room1.RemoveTileObject(0);
  const auto status = SaveAllBlocks(
      rom_.get(), 2, [&room0, &room1](int room_id) -> const Room* {
        if (room_id == 0)
          return &room0;
        if (room_id == 1)
          return &room1;
        return nullptr;
      });
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 0], surviving_entry.b1);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 1], surviving_entry.b2);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 2], surviving_entry.b3);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 3], surviving_entry.b4);
  // The runtime adds four after processing its first entry, then compares
  // against this immediate. Four is therefore the exact safe minimum.
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x04);
  EXPECT_EQ(rom_->data()[kBlocksLength + 1], 0x00);
  EXPECT_EQ(room0.GetTileObjects()[0].block_load_order(), 0);
  EXPECT_FALSE(room0.blocks_dirty());
  EXPECT_FALSE(room1.blocks_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RebasesCompactedSlotsBeforeSecondSave) {
  SetupBlockRegions();
  constexpr int kLoadedRoomId = 0x10B;
  constexpr int kUnmaterializedRoomId = 0xA8;
  const auto deleted_entry =
      EncodePushableBlockEntry({/*room_id=*/kLoadedRoomId, /*px=*/10, /*py=*/20,
                                /*draw_layer=*/0, /*behavior_layer=*/0});
  const auto surviving_entry =
      EncodePushableBlockEntry({/*room_id=*/kLoadedRoomId, /*px=*/30, /*py=*/21,
                                /*draw_layer=*/1, /*behavior_layer=*/1});
  const auto unmaterialized_entry = EncodePushableBlockEntry(
      {/*room_id=*/kUnmaterializedRoomId, /*px=*/25, /*py=*/45,
       /*draw_layer=*/0, /*behavior_layer=*/1});
  const std::array<PushableBlockBytes, 3> entries = {
      deleted_entry, surviving_entry, unmaterialized_entry};
  for (size_t slot = 0; slot < entries.size(); ++slot) {
    const int pc = kBlocksRegion1Pc + static_cast<int>(slot * 4);
    rom_->mutable_data()[pc + 0] = entries[slot].b1;
    rom_->mutable_data()[pc + 1] = entries[slot].b2;
    rom_->mutable_data()[pc + 2] = entries[slot].b3;
    rom_->mutable_data()[pc + 3] = entries[slot].b4;
  }
  rom_->mutable_data()[kBlocksLength] = 0x0C;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;

  Room loaded_room(kLoadedRoomId, rom_.get());
  loaded_room.LoadBlocks();
  ASSERT_EQ(loaded_room.GetTileObjects().size(), 2u);
  EXPECT_EQ(loaded_room.GetTileObjects()[0].block_load_order(), 0);
  EXPECT_EQ(loaded_room.GetTileObjects()[1].block_load_order(), 1);

  loaded_room.RemoveTileObject(0);
  ASSERT_EQ(loaded_room.GetTileObjects().size(), 1u);
  ASSERT_EQ(loaded_room.GetTileObjects()[0].block_load_order(), 1);
  const auto lookup = [&loaded_room](int room_id) -> const Room* {
    return room_id == kLoadedRoomId ? &loaded_room : nullptr;
  };

  const auto first_status = SaveAllBlocks(rom_.get(), kNumberOfRooms, lookup);
  ASSERT_TRUE(first_status.ok()) << first_status.message();
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x08);
  EXPECT_EQ(rom_->data()[kBlocksLength + 1], 0x00);
  EXPECT_EQ(loaded_room.GetTileObjects()[0].block_load_order(), 0)
      << "The surviving loaded block compacted from slot 1 to slot 0.";
  EXPECT_FALSE(loaded_room.blocks_dirty());
  const std::array<PushableBlockBytes, 2> expected_after_delete = {
      surviving_entry, unmaterialized_entry};
  for (size_t slot = 0; slot < expected_after_delete.size(); ++slot) {
    const int pc = kBlocksRegion1Pc + static_cast<int>(slot * 4);
    EXPECT_EQ(rom_->data()[pc + 0], expected_after_delete[slot].b1);
    EXPECT_EQ(rom_->data()[pc + 1], expected_after_delete[slot].b2);
    EXPECT_EQ(rom_->data()[pc + 2], expected_after_delete[slot].b3);
    EXPECT_EQ(rom_->data()[pc + 3], expected_after_delete[slot].b4);
  }

  // A second ordinary no-op save must use the rebased slot 0 identity. With
  // the stale pre-compaction identity (1), slot 0 appears deleted and the
  // unmaterialized room's shifted neighbor is the only entry left.
  const auto before_second_save = rom_->vector();
  const auto second_status = SaveAllBlocks(rom_.get(), kNumberOfRooms, lookup);
  ASSERT_TRUE(second_status.ok()) << second_status.message();
  EXPECT_EQ(rom_->vector(), before_second_save);
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x08);
  EXPECT_EQ(loaded_room.GetTileObjects()[0].block_load_order(), 0);
  EXPECT_FALSE(loaded_room.blocks_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_SaveUndoRedoSaveReconcilesStaleSlotIdentities) {
  SetupBlockRegions();
  constexpr int kLoadedRoomId = 0x10B;
  constexpr int kUnmaterializedRoomId = 0xA8;
  const auto first_loaded_entry =
      EncodePushableBlockEntry({/*room_id=*/kLoadedRoomId, /*px=*/10, /*py=*/20,
                                /*draw_layer=*/0, /*behavior_layer=*/0});
  const auto second_loaded_entry =
      EncodePushableBlockEntry({/*room_id=*/kLoadedRoomId, /*px=*/30, /*py=*/21,
                                /*draw_layer=*/1, /*behavior_layer=*/1});
  const auto unmaterialized_entry = EncodePushableBlockEntry(
      {/*room_id=*/kUnmaterializedRoomId, /*px=*/25, /*py=*/45,
       /*draw_layer=*/0, /*behavior_layer=*/1});
  const std::array<PushableBlockBytes, 3> entries = {
      first_loaded_entry, unmaterialized_entry, second_loaded_entry};
  for (size_t slot = 0; slot < entries.size(); ++slot) {
    const int pc = kBlocksRegion1Pc + static_cast<int>(slot * 4);
    rom_->mutable_data()[pc + 0] = entries[slot].b1;
    rom_->mutable_data()[pc + 1] = entries[slot].b2;
    rom_->mutable_data()[pc + 2] = entries[slot].b3;
    rom_->mutable_data()[pc + 3] = entries[slot].b4;
  }
  rom_->mutable_data()[kBlocksLength] = 0x0C;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;

  Room loaded_room(kLoadedRoomId, rom_.get());
  loaded_room.LoadBlocks();
  ASSERT_EQ(loaded_room.GetTileObjects().size(), 2u);
  const std::vector<RoomObject> before_objects = loaded_room.GetTileObjects();

  loaded_room.RemoveTileObject(0);
  ASSERT_EQ(loaded_room.GetTileObjects().size(), 1u);
  const std::vector<RoomObject> after_objects = loaded_room.GetTileObjects();
  ASSERT_EQ(after_objects[0].block_load_order(), 2);

  const auto lookup = [&loaded_room](int room_id) -> const Room* {
    return room_id == kLoadedRoomId ? &loaded_room : nullptr;
  };
  const auto delete_status = SaveAllBlocks(rom_.get(), kNumberOfRooms, lookup);
  ASSERT_TRUE(delete_status.ok()) << delete_status.message();
  ASSERT_EQ(rom_->data()[kBlocksLength], 0x08);
  ASSERT_EQ(loaded_room.GetTileObjects()[0].block_load_order(), 1);

  // DungeonObjectsAction restores these complete vectors. The pre-save
  // snapshot still claims slots 0 and 2, while the committed table is now
  // [unmaterialized_entry, second_loaded_entry]. Slot 0 therefore belongs to
  // another room and slot 2 is no longer materialized; neither stale identity
  // may replace or discard the unmaterialized neighbor.
  loaded_room.SetTileObjects(before_objects);
  ASSERT_TRUE(loaded_room.blocks_dirty());
  const auto undo_save_status =
      SaveAllBlocks(rom_.get(), kNumberOfRooms, lookup);
  ASSERT_TRUE(undo_save_status.ok()) << undo_save_status.message();
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x0C);
  EXPECT_FALSE(loaded_room.blocks_dirty());

  Room reopened_loaded_after_undo(kLoadedRoomId, rom_.get());
  Room reopened_neighbor_after_undo(kUnmaterializedRoomId, rom_.get());
  reopened_loaded_after_undo.LoadBlocks();
  reopened_neighbor_after_undo.LoadBlocks();
  ASSERT_EQ(reopened_loaded_after_undo.GetTileObjects().size(), 2u);
  std::vector<int> undo_loaded_x;
  for (const auto& object : reopened_loaded_after_undo.GetTileObjects()) {
    undo_loaded_x.push_back(object.x());
  }
  std::sort(undo_loaded_x.begin(), undo_loaded_x.end());
  EXPECT_EQ(undo_loaded_x, (std::vector<int>{10, 30}));
  ASSERT_EQ(reopened_neighbor_after_undo.GetTileObjects().size(), 1u);
  EXPECT_EQ(reopened_neighbor_after_undo.GetTileObjects()[0].x(), 25);

  // Redo restores the post-delete snapshot, whose sole block still carries
  // the old slot-2 identity. A second reconciliation must preserve both that
  // block and the unmaterialized neighbor.
  loaded_room.SetTileObjects(after_objects);
  ASSERT_TRUE(loaded_room.blocks_dirty());
  const auto redo_save_status =
      SaveAllBlocks(rom_.get(), kNumberOfRooms, lookup);
  ASSERT_TRUE(redo_save_status.ok()) << redo_save_status.message();
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x08);
  EXPECT_FALSE(loaded_room.blocks_dirty());

  Room reopened_loaded_after_redo(kLoadedRoomId, rom_.get());
  Room reopened_neighbor_after_redo(kUnmaterializedRoomId, rom_.get());
  reopened_loaded_after_redo.LoadBlocks();
  reopened_neighbor_after_redo.LoadBlocks();
  ASSERT_EQ(reopened_loaded_after_redo.GetTileObjects().size(), 1u);
  EXPECT_EQ(reopened_loaded_after_redo.GetTileObjects()[0].x(), 30);
  ASSERT_EQ(reopened_neighbor_after_redo.GetTileObjects().size(), 1u);
  EXPECT_EQ(reopened_neighbor_after_redo.GetTileObjects()[0].x(), 25);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsDuplicateCurrentSlotClaim) {
  SetupBlockRegions();
  const auto entry =
      EncodePushableBlockEntry({/*room_id=*/0, /*px=*/10, /*py=*/20,
                                /*draw_layer=*/0, /*behavior_layer=*/0});
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = entry.b1;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = entry.b2;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = entry.b3;
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = entry.b4;

  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  ASSERT_EQ(room.GetTileObjects()[0].block_load_order(), 0);
  auto duplicate = room.GetTileObjects()[0];
  duplicate.set_x(12);
  room.AddTileObject(duplicate);
  rom_->ClearDirty();
  const auto before = rom_->vector();

  const auto status =
      SaveAllBlocks(rom_.get(), 1, [&room](int room_id) -> const Room* {
        return room_id == 0 ? &room : nullptr;
      });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("multiple pushable blocks"),
            std::string::npos);
  EXPECT_NE(std::string(status.message()).find("load-order slot 0"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
  EXPECT_TRUE(room.blocks_dirty());
  ASSERT_EQ(room.GetTileObjects().size(), 2u);
  EXPECT_EQ(room.GetTileObjects()[0].block_load_order(), 0);
  EXPECT_EQ(room.GetTileObjects()[1].block_load_order(), 0);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsDuplicateStaleSlotClaim) {
  SetupBlockRegions();
  const auto entry =
      EncodePushableBlockEntry({/*room_id=*/1, /*px=*/10, /*py=*/20,
                                /*draw_layer=*/0, /*behavior_layer=*/0});
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = entry.b1;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = entry.b2;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = entry.b3;
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = entry.b4;

  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());
  ASSERT_TRUE(room.GetTileObjects().empty());
  RoomObject first = MakePushableBlock(/*px=*/11, /*py=*/20,
                                       /*draw_layer=*/0);
  first.set_block_load_order(0);
  room.AddTileObject(first);
  RoomObject second = MakePushableBlock(/*px=*/12, /*py=*/20,
                                        /*draw_layer=*/0);
  second.set_block_load_order(0);
  room.AddTileObject(second);
  ASSERT_TRUE(room.blocks_dirty());
  ASSERT_EQ(room.GetTileObjects().size(), 2u);
  ASSERT_EQ(room.GetTileObjects()[0].block_load_order(), 0);
  ASSERT_EQ(room.GetTileObjects()[1].block_load_order(), 0);
  rom_->ClearDirty();
  const auto before = rom_->vector();

  const auto status =
      SaveAllBlocks(rom_.get(), 1, [&room](int room_id) -> const Room* {
        return room_id == 0 ? &room : nullptr;
      });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("multiple pushable blocks"),
            std::string::npos);
  EXPECT_NE(std::string(status.message()).find("load-order slot 0"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
  EXPECT_TRUE(room.blocks_dirty());
  EXPECT_EQ(room.GetTileObjects()[0].block_load_order(), 0);
  EXPECT_EQ(room.GetTileObjects()[1].block_load_order(), 0);
}

TEST_F(DungeonSaveTest, SaveAllBlocks_RoomAware_EditedBlockUpdatesRegion) {
  // Real encoder invariant #2: an in-memory edit (here, moving the
  // block from px=10 to px=30) writes back through the pointed
  // region. The block stays at load_order=0 since it was loaded —
  // the encoder must keep it in slot 0 and just rewrite its bytes.
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = 0x14;  // px=10
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = 0x4A;  // py=20, behavior=lower

  room_->LoadBlocks();
  ASSERT_EQ(room_->GetTileObjects().size(), 1U);

  // Mutate px to 30 in place. New encoded word:
  //   word = (30 << 1) | (20 << 7) | (behavior_layer << 14)
  //        = 60 | 2560 | 16384 = 19004 = 0x4A3C
  // → b3 = 0x3C, b4 = 0x4A.
  for (auto& obj : room_->GetTileObjects()) {
    if ((obj.options() & ObjectOption::Block) == ObjectOption::Block) {
      obj.set_x(30);
      break;
    }
  }

  auto status = SaveAllBlocks(rom_.get(), 1, [this](int rid) -> const Room* {
    return rid == 0 ? room_.get() : nullptr;
  });
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 0], 0x00) << "room_id lo";
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 1], 0x00) << "room_id hi";
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 2], 0x3C) << "word lo (px=30)";
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 3], 0x4A) << "word hi";
}

TEST_F(DungeonSaveTest, SaveAllBlocks_RoomAware_ClearsBlockDirtyAfterWrite) {
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksLength] = 0x00;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;

  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());

  RoomObject block(0x0E00, 10, 20, 0, 1);
  block.set_options(ObjectOption::Block);
  room.AddTileObject(block);
  ASSERT_TRUE(room.blocks_dirty());
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  EXPECT_EQ(room.GetTileObjects()[0].block_load_order(),
            RoomObject::kBlockLoadOrderNew);

  auto status = SaveAllBlocks(rom_.get(), 1, [&room](int rid) -> const Room* {
    return rid == 0 ? &room : nullptr;
  });
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kBlocksLength], 0x04);
  EXPECT_EQ(rom_->data()[kBlocksLength + 1], 0x00);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 0], 0x00);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 1], 0x00);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 2], 0x14);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 3], 0x2A);
  EXPECT_EQ(room.GetTileObjects()[0].block_load_order(), 0);
  EXPECT_FALSE(room.blocks_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsLayerTwoWithoutMutatingRom) {
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksLength] = 0x00;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;

  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());

  RoomObject block(0x0E00, 10, 20, 0, 2);
  block.set_options(ObjectOption::Block);
  room.AddTileObject(block);
  ASSERT_TRUE(room.blocks_dirty());
  const auto before = rom_->vector();

  const auto status = SaveAllBlocks(
      rom_.get(), 1,
      [&room](int rid) -> const Room* { return rid == 0 ? &room : nullptr; });

  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_NE(std::string(status.message()).find("draw-layer selector 2"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room.blocks_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RelocatedPagesAllowFullWramCapacity) {
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksLength] = 0x00;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;

  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());

  constexpr int kWramBlockCapacity = 128;
  for (int i = 0; i < kWramBlockCapacity; ++i) {
    room.AddTileObject(MakePushableBlock(i % 64, (i * 3) % 64, i % 2));
  }

  const auto status = SaveAllBlocks(
      rom_.get(), 1, [&room](int rid) { return rid == 0 ? &room : nullptr; });
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kBlocksLength], 0x00);
  EXPECT_EQ(rom_->data()[kBlocksLength + 1], 0x02)
      << "128 entries * 4 bytes = 0x0200 bytes";

  const auto first = EncodePushableBlockEntry({0, 0, 0, 0});
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 0], first.b1);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 1], first.b2);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 2], first.b3);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 3], first.b4);

  const auto last = EncodePushableBlockEntry(
      {0, static_cast<uint8_t>(127 % 64), static_cast<uint8_t>((127 * 3) % 64),
       static_cast<uint8_t>(127 % 2), 0});
  const int last_entry_pc = kBlocksRegion4Pc + 0x7C;
  EXPECT_EQ(rom_->data()[last_entry_pc + 0], last.b1);
  EXPECT_EQ(rom_->data()[last_entry_pc + 1], last.b2);
  EXPECT_EQ(rom_->data()[last_entry_pc + 2], last.b3);
  EXPECT_EQ(rom_->data()[last_entry_pc + 3], last.b4);
  EXPECT_FALSE(room.blocks_dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_VanillaLayoutFits99WithoutTouchingTorches) {
  SetupVanillaBlockRegions(98);
  const std::vector<uint8_t> torch_bytes(rom_->data() + kTorchData,
                                         rom_->data() + kTorchData + 0x120);
  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());
  ASSERT_EQ(room.GetTileObjects().size(), 98u);
  room.AddTileObject(MakePushableBlock(22, 24, 1));
  const auto status = SaveAllBlocks(
      rom_.get(), 1, [&room](int id) { return id == 0 ? &room : nullptr; });
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(rom_->ReadWord(kBlocksLength).value(), 99 * 4);
  const auto last = EncodePushableBlockEntry({0, 22, 24, 1, 0});
  EXPECT_EQ(rom_->data()[kTorchData - 4], last.b1);
  EXPECT_EQ(rom_->data()[kTorchData - 3], last.b2);
  EXPECT_EQ(rom_->data()[kTorchData - 2], last.b3);
  EXPECT_EQ(rom_->data()[kTorchData - 1], last.b4);
  EXPECT_EQ(std::vector<uint8_t>(rom_->data() + kTorchData,
                                 rom_->data() + kTorchData + 0x120),
            torch_bytes);
  EXPECT_FALSE(room.blocks_dirty());
  EXPECT_EQ(room.GetTileObjects().back().block_load_order(), 98);
  const auto saved = rom_->vector();
  ASSERT_TRUE(SaveAllBlocks(rom_.get()).ok());
  EXPECT_EQ(rom_->vector(), saved);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_VanillaLayoutRejects100BeforeAnyWrite) {
  SetupVanillaBlockRegions(99);
  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());
  ASSERT_EQ(room.GetTileObjects().size(), 99u);
  room.AddTileObject(MakePushableBlock(22, 24, 1));
  const auto before = rom_->vector();
  const auto status = SaveAllBlocks(
      rom_.get(), 1, [&room](int id) { return id == 0 ? &room : nullptr; });
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
  EXPECT_NE(std::string(status.message()).find("overlaps torch data"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->ReadWord(kBlocksLength).value(), 99 * 4);
  EXPECT_TRUE(room.blocks_dirty());
  EXPECT_EQ(room.GetTileObjects().back().block_load_order(),
            RoomObject::kBlockLoadOrderNew);
  EXPECT_EQ(room.GetTileObjects()[98].block_load_order(), 98);
}

TEST_F(DungeonSaveTest,
       BlockWriteRangesVanillaCapacityRejectsThenRepointedPageAccepts) {
  SetupVanillaBlockRegions(99);
  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_EQ(room.GetTileObjects().size(), 99u);
  room.AddTileObject(MakePushableBlock(22, 24, 1));
  const auto lookup = [&room](int id) -> const Room* {
    return id == 0 ? &room : nullptr;
  };
  const auto before_repoint = rom_->vector();

  const auto rejected = GetBlockSaveWriteRanges(rom_.get(), 1, lookup);
  EXPECT_EQ(rejected.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(SaveAllBlocks(rom_.get(), 1, lookup).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom_->vector(), before_repoint);
  EXPECT_TRUE(room.blocks_dirty());
  EXPECT_EQ(room.GetTileObjects().back().block_load_order(),
            RoomObject::kBlockLoadOrderNew);

  constexpr int kVanillaFourthPagePc = 0x271DE + 3 * 0x80;
  ASSERT_TRUE(rom_->WriteVector(
                      kBlocksRegion4Pc,
                      std::vector<uint8_t>(rom_->data() + kVanillaFourthPagePc,
                                           rom_->data() + kTorchData))
                  .ok());
  WriteLongPointer(kBlocksPointer4, PcToSnes(kBlocksRegion4Pc));
  const auto repointed = rom_->vector();
  const bool was_dirty = rom_->dirty();

  const auto accepted = GetBlockSaveWriteRanges(rom_.get(), 1, lookup);
  ASSERT_TRUE(accepted.ok()) << accepted.status();
  EXPECT_EQ(*accepted, (std::vector<std::pair<uint32_t, uint32_t>>{
                           {0x271DE, 0x271DE + 0x80},
                           {0x271DE + 0x80, 0x271DE + 0x100},
                           {0x271DE + 0x100, 0x271DE + 0x180},
                           {kBlocksRegion4Pc, kBlocksRegion4Pc + 16},
                           {kBlocksLength, kBlocksLength + 2}}));
  EXPECT_EQ(rom_->vector(), repointed);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room.blocks_dirty());
  EXPECT_EQ(room.GetTileObjects().back().block_load_order(),
            RoomObject::kBlockLoadOrderNew);

  ASSERT_TRUE(SaveAllBlocks(rom_.get(), 1, lookup).ok());
  EXPECT_EQ(rom_->ReadWord(kBlocksLength).value(), 100 * 4);
  EXPECT_FALSE(room.blocks_dirty());
  EXPECT_EQ(room.GetTileObjects().back().block_load_order(), 99);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RejectsExistingVanillaLengthIntoTorchesBeforeAnyWrite) {
  SetupVanillaBlockRegions(99);
  ASSERT_TRUE(rom_->WriteWord(kBlocksLength, 100 * 4).ok());
  const auto before = rom_->vector();
  EXPECT_EQ(SaveAllBlocks(rom_.get()).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(
      SaveAllBlocks(rom_.get(), 1, [](int) -> const Room* { return nullptr; })
          .code(),
      absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom_->vector(), before);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RelocatedFourthPageCanGrowPast99) {
  SetupVanillaBlockRegions(99);
  constexpr int kVanillaFourthPagePc = 0x271DE + 3 * 0x80;
  const std::vector<uint8_t> last_original_entries(
      rom_->data() + kVanillaFourthPagePc, rom_->data() + kTorchData);
  ASSERT_TRUE(rom_->WriteVector(kBlocksRegion4Pc, last_original_entries).ok());
  WriteLongPointer(kBlocksPointer4, PcToSnes(kBlocksRegion4Pc));
  const std::vector<uint8_t> torch_bytes(rom_->data() + kTorchData,
                                         rom_->data() + kTorchData + 0x120);
  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_EQ(room.GetTileObjects().size(), 99u);
  for (int index = 99; index < 128; ++index) {
    room.AddTileObject(
        MakePushableBlock(index % 64, (index * 3) % 64, index % 2));
  }
  const auto status = SaveAllBlocks(
      rom_.get(), 1, [&room](int id) { return id == 0 ? &room : nullptr; });
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(rom_->ReadWord(kBlocksLength).value(), 128 * 4);
  EXPECT_EQ(room.GetTileObjects().back().block_load_order(), 127);
  EXPECT_FALSE(room.blocks_dirty());
  EXPECT_EQ(std::vector<uint8_t>(rom_->data() + kTorchData,
                                 rom_->data() + kTorchData + 0x120),
            torch_bytes);
  EXPECT_EQ(std::vector<uint8_t>(rom_->data() + kVanillaFourthPagePc,
                                 rom_->data() + kTorchData),
            last_original_entries);
  Room reopened(0, rom_.get());
  reopened.LoadBlocks();
  ASSERT_EQ(reopened.GetTileObjects().size(), 128u);
  EXPECT_EQ(reopened.GetTileObjects().back().x(), 127 % 64);
  EXPECT_EQ(reopened.GetTileObjects().back().y(), (127 * 3) % 64);
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsAnyRelocatedPageInsideTorchAllocation) {
  const std::array<int, 4> operands = {kBlocksPointer1, kBlocksPointer2,
                                       kBlocksPointer3, kBlocksPointer4};
  for (size_t page = 0; page < operands.size(); ++page) {
    SCOPED_TRACE(page);
    SetupBlockRegions();
    ASSERT_TRUE(rom_->WriteWord(kBlocksLength, 0).ok());
    Room room(0, rom_.get());
    room.LoadBlocks();
    ASSERT_TRUE(room.AreBlocksLoaded());
    WriteLongPointer(operands[page], PcToSnes(kTorchData + 4));
    for (size_t index = 0; index < page * 32 + 1; ++index) {
      room.AddTileObject(MakePushableBlock(index % 64, (index * 3) % 64, 0));
    }
    const auto before = rom_->vector();
    const auto status = SaveAllBlocks(
        rom_.get(), 1, [&room](int id) { return id == 0 ? &room : nullptr; });
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
    EXPECT_NE(std::string(status.message()).find("overlaps torch data"),
              std::string::npos);
    EXPECT_EQ(rom_->vector(), before);
    EXPECT_TRUE(room.blocks_dirty());
    EXPECT_EQ(room.GetTileObjects().back().block_load_order(),
              RoomObject::kBlockLoadOrderNew);
  }
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsOverflowWithoutPartialWrite) {
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksLength] = 0x00;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;
  std::fill_n(rom_->mutable_data() + kBlocksRegion1Pc, 0x80, 0x11);
  std::fill_n(rom_->mutable_data() + kBlocksRegion2Pc, 0x80, 0x22);
  std::fill_n(rom_->mutable_data() + kBlocksRegion3Pc, 0x80, 0x33);
  std::fill_n(rom_->mutable_data() + kBlocksRegion4Pc, 0x80, 0x44);

  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());

  constexpr int kOverflowEntryCount = 129;
  for (int i = 0; i < kOverflowEntryCount; ++i) {
    room.AddTileObject(MakePushableBlock(i % 64, (i * 3) % 64, i % 2));
  }

  const auto lookup = [&room](int rid) -> const Room* {
    return rid == 0 ? &room : nullptr;
  };
  const auto before = rom_->vector();
  const bool was_dirty = rom_->dirty();
  const auto ranges = GetBlockSaveWriteRanges(rom_.get(), 1, lookup);
  EXPECT_EQ(ranges.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->dirty(), was_dirty);
  EXPECT_TRUE(room.blocks_dirty());
  EXPECT_EQ(room.GetTileObjects().front().block_load_order(),
            RoomObject::kBlockLoadOrderNew);

  const auto status = SaveAllBlocks(rom_.get(), 1, lookup);

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("Pushable-block table overflow"),
            std::string::npos);
  EXPECT_EQ(rom_->data()[kBlocksLength], 0x00);
  EXPECT_EQ(rom_->data()[kBlocksLength + 1], 0x00);
  EXPECT_TRUE(std::all_of(rom_->data() + kBlocksRegion1Pc,
                          rom_->data() + kBlocksRegion1Pc + 0x80,
                          [](uint8_t b) { return b == 0x11; }));
  EXPECT_TRUE(std::all_of(rom_->data() + kBlocksRegion2Pc,
                          rom_->data() + kBlocksRegion2Pc + 0x80,
                          [](uint8_t b) { return b == 0x22; }));
  EXPECT_TRUE(std::all_of(rom_->data() + kBlocksRegion3Pc,
                          rom_->data() + kBlocksRegion3Pc + 0x80,
                          [](uint8_t b) { return b == 0x33; }));
  EXPECT_TRUE(std::all_of(rom_->data() + kBlocksRegion4Pc,
                          rom_->data() + kBlocksRegion4Pc + 0x80,
                          [](uint8_t b) { return b == 0x44; }));
  EXPECT_TRUE(room.blocks_dirty())
      << "Failed saves must not mark overflowing block edits clean.";
  EXPECT_TRUE(std::all_of(
      room.GetTileObjects().begin(), room.GetTileObjects().end(),
      [](const RoomObject& block) {
        return block.block_load_order() == RoomObject::kBlockLoadOrderNew;
      }))
      << "Failed saves must not commit pending slot identities.";
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsAliasedPagesWithoutMutation) {
  SetupBlockRegions();
  WriteLongPointer(kBlocksPointer2, PcToSnes(kBlocksRegion1Pc));
  rom_->ClearDirty();
  const auto before = rom_->vector();

  const auto status =
      SaveAllBlocks(rom_.get(), 1, [](int) -> const Room* { return nullptr; });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("data pages 1 and 2 overlap"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsMalformedUnusedPageWithoutMutation) {
  SetupBlockRegions();
  // A one-entry table only reads page 1, but every loader page is a possible
  // future write destination and must be validated before any save mutation.
  rom_->mutable_data()[kBlocksPointer4 - 1] = 0xEA;  // Not LDA.l.
  rom_->ClearDirty();
  const auto before = rom_->vector();

  const auto status =
      SaveAllBlocks(rom_.get(), 1, [](int) -> const Room* { return nullptr; });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("LDA.l ...,X / STA.w"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsLengthMetadataOverlapWithoutMutation) {
  SetupBlockRegions();
  WriteLongPointer(kBlocksPointer1, PcToSnes(kBlocksLength));
  rom_->ClearDirty();
  const auto before = rom_->vector();

  const auto status =
      SaveAllBlocks(rom_.get(), 1, [](int) -> const Room* { return nullptr; });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("length metadata"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_RejectsLoaderMetadataOverlapWithoutMutation) {
  SetupBlockRegions();
  WriteLongPointer(kBlocksPointer1, PcToSnes(kBlocksPointer1 - 1));
  rom_->ClearDirty();
  const auto before = rom_->vector();

  const auto status =
      SaveAllBlocks(rom_.get(), 1, [](int) -> const Room* { return nullptr; });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("opcode/operand metadata"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_PreflightsNewRegionOperandBeforeWriting) {
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksLength] = 0x00;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;
  std::fill_n(rom_->mutable_data() + kBlocksRegion1Pc, 0x80, 0x11);

  // Growth to 33 entries needs region 2, whose operand points at unrelated but
  // otherwise in-range data. A malformed loader opcode must be caught before
  // region 1 is written.
  constexpr int kUnrelatedPc = 0x120000;
  WriteLongPointer(kBlocksPointer2, PcToSnes(kUnrelatedPc));
  rom_->mutable_data()[kBlocksPointer2 - 1] = 0xEA;  // Not LDA.l.
  std::fill_n(rom_->mutable_data() + kUnrelatedPc, 4, 0x77);

  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());
  constexpr int kEntriesRequiringSecondRegion = 33;
  for (int i = 0; i < kEntriesRequiringSecondRegion; ++i) {
    room.AddTileObject(MakePushableBlock(i % 64, (i * 3) % 64, i % 2));
  }
  rom_->ClearDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllBlocks(rom_.get(), 1, [&room](int room_id) {
    return room_id == 0 ? &room : nullptr;
  });

  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("LDA.l ...,X / STA.w"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
  EXPECT_TRUE(room.blocks_dirty());
  EXPECT_TRUE(std::all_of(
      room.GetTileObjects().begin(), room.GetTileObjects().end(),
      [](const RoomObject& block) {
        return block.block_load_order() == RoomObject::kBlockLoadOrderNew;
      }));
}

TEST_F(DungeonSaveTest,
       SaveAllBlocks_RoomAware_PreflightsNewRegionRangeBeforeWriting) {
  SetupBlockRegions();
  rom_->mutable_data()[kBlocksLength] = 0x00;
  rom_->mutable_data()[kBlocksLength + 1] = 0x00;
  std::fill_n(rom_->mutable_data() + kBlocksRegion1Pc, 0x80, 0x22);

  // Keep the region-2 loader instruction shape valid but point it beyond this
  // fixture ROM. The saver must reject the destination before writing region 1.
  WriteLongPointer(kBlocksPointer2, 0xFFFFFF);

  Room room(0, rom_.get());
  room.LoadBlocks();
  ASSERT_TRUE(room.AreBlocksLoaded());
  constexpr int kEntriesRequiringSecondRegion = 33;
  for (int i = 0; i < kEntriesRequiringSecondRegion; ++i) {
    room.AddTileObject(MakePushableBlock(i % 64, (i * 3) % 64, i % 2));
  }
  rom_->ClearDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllBlocks(rom_.get(), 1, [&room](int room_id) {
    return room_id == 0 ? &room : nullptr;
  });

  EXPECT_EQ(status.code(), absl::StatusCode::kOutOfRange);
  EXPECT_NE(std::string(status.message()).find("data region out of range"),
            std::string::npos);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_FALSE(rom_->dirty());
  EXPECT_TRUE(room.blocks_dirty());
  EXPECT_TRUE(std::all_of(
      room.GetTileObjects().begin(), room.GetTileObjects().end(),
      [](const RoomObject& block) {
        return block.block_load_order() == RoomObject::kBlockLoadOrderNew;
      }));
}

TEST_F(DungeonSaveTest, LoadBlocks_ReadsFromDereferencedPointerRegion) {
  // Loader/saver invariant: `kBlocksPointer1..4` are 3-byte SNES
  // long-address operand slots embedded in the bank_02 LDA.l
  // instructions that fan the pushable-block table into WRAM. The actual
  // entry bytes live at the pointed-to region (`kBlocksRegion1Pc..` in
  // this fixture's mock layout).
  //
  // `SaveAllBlocks` already dereferences each pointer slot and writes
  // data at the SNES address it encodes. `LoadBlocks` previously read
  // bytes directly out of the operand slots — i.e. it was decoding the
  // LDA.l opcode operand bytes as block data and silently producing
  // garbage. This test pins the dereference invariant.
  SetupBlockRegions();

  // Overwrite the fixture's sample 0xAA..0xDD seed with an encoded
  // pushable-block entry for room_id=0 at (px=10, py=20), upper draw and
  // lower behavior:
  //   word = (px << 1) | (py << 7) | (behavior_layer << 14)
  //        = 20 | 2560 | 16384 = 18964 = 0x4A14
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = 0x00;  // room_id lo
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = 0x00;  // room_id hi
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = 0x14;  // word lo
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = 0x4A;  // word hi

  room_->LoadBlocks();

  int block_count = 0;
  for (const auto& obj : room_->GetTileObjects()) {
    if ((obj.options() & ObjectOption::Block) != ObjectOption::Block)
      continue;
    ++block_count;
    EXPECT_EQ(obj.x(), 10);
    EXPECT_EQ(obj.y(), 20);
    EXPECT_EQ(obj.GetLayerValue(), 0);
    EXPECT_EQ(obj.block_behavior_layer(), 1);
  }
  EXPECT_EQ(block_count, 1)
      << "LoadBlocks must dereference kBlocksPointer1 as a 3-byte SNES "
         "long-address operand and load block data from the pointed "
         "region — not from the operand slot itself.";
}

TEST_F(DungeonSaveTest,
       PushableBlockIndependentSelectorsSurviveEditSaveAndReopen) {
  SetupBlockRegions();
  // Exact vanilla room 0xCA sample: $56B2 decodes to (25,45), draws on
  // upper/BG1 (bit 13 clear), and uses lower-layer pit behavior (bit 14 set).
  rom_->mutable_data()[kBlocksRegion1Pc + 0] = 0xCA;
  rom_->mutable_data()[kBlocksRegion1Pc + 1] = 0x00;
  rom_->mutable_data()[kBlocksRegion1Pc + 2] = 0xB2;
  rom_->mutable_data()[kBlocksRegion1Pc + 3] = 0x56;

  Room room(/*room_id=*/0xCA, rom_.get());
  room.LoadBlocks();
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  auto& block = room.GetTileObjects()[0];
  EXPECT_EQ(block.x(), 25);
  EXPECT_EQ(block.y(), 45);
  EXPECT_EQ(block.GetLayerValue(), 0);
  EXPECT_EQ(block.block_behavior_layer(), 1);

  // Exercise a normal editor mutation: move right and change only the draw
  // target. The behavior bit must stay set independently.
  block.set_x(26);
  block.layer_ = RoomObject::LayerType::BG2;
  room.MarkBlocksDirty();
  ASSERT_TRUE(SaveAllBlocks(rom_.get(), kNumberOfRooms,
                            [&room](int room_id) -> const Room* {
                              return room_id == room.id() ? &room : nullptr;
                            })
                  .ok());
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 2], 0xB4);
  EXPECT_EQ(rom_->data()[kBlocksRegion1Pc + 3], 0x76);

  Room reopened(/*room_id=*/0xCA, rom_.get());
  reopened.LoadBlocks();
  ASSERT_EQ(reopened.GetTileObjects().size(), 1u);
  const auto& reopened_block = reopened.GetTileObjects()[0];
  EXPECT_EQ(reopened_block.x(), 26);
  EXPECT_EQ(reopened_block.y(), 45);
  EXPECT_EQ(reopened_block.GetLayerValue(), 1);
  EXPECT_EQ(reopened_block.block_behavior_layer(), 1);
}

// These cases exercise production resolution and model persistence using a
// literal game-loader fixture independent of the resolver's table constants.
TEST(ExpandedEntranceLayoutTest, AlternatingRomsDoNotShareDetection) {
  Rom legacy, expanded;
  std::vector<uint8_t> data(0x200000, 0);
  ASSERT_TRUE(legacy.LoadFromData(data).ok());
  yaze::test::InstallExpandedEntranceLoader(data);
  ASSERT_TRUE(expanded.LoadFromData(data).ok());
  for (int i = 0; i < 3; ++i) {
    auto a = ResolveEntranceLayout(legacy.vector());
    auto b = ResolveEntranceLayout(expanded.vector());
    ASSERT_TRUE(a.ok()) << a.status();
    ASSERT_TRUE(b.ok()) << b.status();
    EXPECT_EQ(a->kind, EntranceLayoutKind::kLegacy);
    EXPECT_EQ(b->kind, EntranceLayoutKind::kZscreamExpanded);
    EXPECT_EQ(b->table(EntranceField::kYScroll), 0x78C00u);
    EXPECT_EQ(b->table(EntranceField::kXScroll), 0x78A00u);
  }
}

TEST(ExpandedEntranceLayoutTest, FirstAndLastRecordReadWriteUseGameTables) {
  Rom rom;
  std::vector<uint8_t> data(0x200000, 0);
  yaze::test::InstallExpandedEntranceLoader(data);
  // Existing legacy and expanded facing/tail bytes are canaries, not padding.
  std::fill(data.begin() + 0x14813, data.begin() + 0x158B3, 0xA5);
  std::fill(data.begin() + 0x78000, data.begin() + 0x7A100, 0x6D);
  for (int id : {0, 0x84}) {
    data[0x78000 + id * 2] = 0x23;
    data[0x78001 + id * 2] = 1;
    data[0x78C00 + id * 2] = 0x12;
    data[0x78C01 + id * 2] = 0x34;
    data[0x78A00 + id * 2] = 0x56;
    data[0x78A01 + id * 2] = 0x78;
  }
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  for (int id : {0, 0x84}) {
    RoomEntrance e(&rom, id);
    ASSERT_TRUE(e.load_status().ok()) << e.load_status();
    EXPECT_EQ(e.room_, 0x123);
    EXPECT_EQ(e.camera_y_, 0x3412);
    EXPECT_EQ(e.camera_x_, 0x7856);
    ASSERT_TRUE(e.Save(&rom, id).ok());
    EXPECT_EQ(rom.vector(), data) << "Every field must round-trip unchanged";
  }
  for (int id : {0, 0x84}) {
    RoomEntrance e(&rom, id);
    auto before = rom.vector();
    e.room_ = 0x42;
    e.camera_y_ = 0xFEDC;
    e.camera_x_ = 0xBA98;
    e.blockset_ = 3;
    e.music_ = 7;
    e.MarkDirty();
    const auto ranges = RegularDungeonEntranceWriteRanges(rom, id);
    ASSERT_TRUE(ranges.ok());
    ASSERT_EQ(ranges->size(), 18u);
    rom::WriteFence fence;
    for (auto [first, last] : *ranges)
      ASSERT_TRUE(fence.Allow(first, last, "regular entrance").ok());
    rom::ScopedWriteFence scope(&rom, &fence);
    ASSERT_TRUE(e.Save(&rom, id).ok());
    EXPECT_FALSE(e.dirty());
    EXPECT_EQ(rom.ReadWord(0x78C00 + id * 2).value(), 0xFEDC);
    EXPECT_EQ(rom.ReadWord(0x78A00 + id * 2).value(), 0xBA98);
    size_t changed = 0;
    for (size_t pc = 0; pc < before.size(); ++pc) {
      if (before[pc] == rom.data()[pc])
        continue;
      ++changed;
      EXPECT_TRUE(std::any_of(ranges->begin(), ranges->end(), [pc](auto r) {
        return pc >= r.first && pc < r.second;
      })) << pc;
    }
    EXPECT_EQ(changed, 8u);
    auto target = ReadDungeonEntranceTarget(rom, id);
    ASSERT_TRUE(target.has_value());
    EXPECT_EQ(target->room_id, 0x42);
  }
  EXPECT_TRUE(RegularDungeonEntranceWriteRanges(rom, 0x85).ok());
  EXPECT_TRUE(RegularDungeonEntranceWriteRanges(rom, 0xA0).ok());
  EXPECT_TRUE(RegularDungeonEntranceWriteRanges(rom, 0xFF).ok());
  EXPECT_FALSE(RegularDungeonEntranceWriteRanges(rom, 0x100).ok());
  EXPECT_FALSE(RegularDungeonEntranceWriteRanges(rom, -1).ok());
  EXPECT_TRUE(RoomEntrance(&rom, 0x85).load_status().ok());
  EXPECT_TRUE(RoomEntrance(&rom, 0xFF).load_status().ok());
}

TEST(ExpandedEntranceLayoutTest, LegacyLayoutRejectsIdsAbove0x84) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  const auto before = rom.vector();
  EXPECT_FALSE(RegularDungeonEntranceWriteRanges(rom, 0x85).ok());
  EXPECT_FALSE(RoomEntrance(&rom, 0x85).load_status().ok());
  RoomEntrance entrance(&rom, 0);
  ASSERT_TRUE(entrance.load_status().ok());
  entrance.room_ = 0x10;
  EXPECT_FALSE(entrance.Save(&rom, 0x85).ok());
  EXPECT_EQ(rom.vector(), before);
}

TEST(ExpandedEntranceLayoutTest,
     IdAbove0x84RoundTripsEveryFieldIncludingExtra) {
  Rom rom;
  std::vector<uint8_t> data(0x200000, 0);
  yaze::test::InstallExpandedEntranceLoader(data);
  std::fill(data.begin() + 0x78000, data.begin() + 0x7A100, 0x6D);
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  constexpr int kId = 0xA0;
  RoomEntrance entrance(&rom, kId);
  ASSERT_TRUE(entrance.load_status().ok()) << entrance.load_status();
  EXPECT_EQ(entrance.extra_, 0x6D);
  entrance.room_ = 0x42;
  entrance.y_position_ = 0x1111;
  entrance.x_position_ = 0x2222;
  entrance.camera_y_ = 0x3333;
  entrance.camera_x_ = 0x4444;
  entrance.camera_trigger_y_ = 0x5555;
  entrance.camera_trigger_x_ = 0x6666;
  entrance.exit_ = 0x7777;
  entrance.blockset_ = 0x10;
  entrance.floor_ = 0x11;
  entrance.dungeon_id_ = 0x12;
  entrance.door_ = 0x13;
  entrance.ladder_bg_ = 0x14;
  entrance.scrolling_ = 0x15;
  entrance.scroll_quadrant_ = 0x16;
  entrance.music_ = 0x17;
  entrance.camera_boundary_qn_ = 0x21;
  entrance.camera_boundary_fn_ = 0x22;
  entrance.camera_boundary_qs_ = 0x23;
  entrance.camera_boundary_fs_ = 0x24;
  entrance.camera_boundary_qw_ = 0x25;
  entrance.camera_boundary_fw_ = 0x26;
  entrance.camera_boundary_qe_ = 0x27;
  entrance.camera_boundary_fe_ = 0x28;
  entrance.extra_ = 0x01;
  entrance.MarkDirty();
  const auto ranges = RegularDungeonEntranceWriteRanges(rom, kId);
  ASSERT_TRUE(ranges.ok());
  ASSERT_EQ(ranges->size(), 18u);
  ASSERT_TRUE(entrance.Save(&rom, kId).ok());
  EXPECT_EQ(rom.ReadWord(0x78000 + kId * 2).value(), 0x42);
  EXPECT_EQ(rom.ReadWord(0x78E00 + kId * 2).value(), 0x1111);
  EXPECT_EQ(rom.ReadWord(0x79000 + kId * 2).value(), 0x2222);
  EXPECT_EQ(rom.ReadWord(0x78C00 + kId * 2).value(), 0x3333);
  EXPECT_EQ(rom.ReadWord(0x78A00 + kId * 2).value(), 0x4444);
  EXPECT_EQ(rom.ReadWord(0x79200 + kId * 2).value(), 0x5555);
  EXPECT_EQ(rom.ReadWord(0x79400 + kId * 2).value(), 0x6666);
  EXPECT_EQ(rom.ReadWord(0x79D00 + kId * 2).value(), 0x7777);
  EXPECT_EQ(rom.data()[0x79600 + kId], 0x10);
  EXPECT_EQ(rom.data()[0x79700 + kId], 0x11);
  EXPECT_EQ(rom.data()[0x79800 + kId], 0x12);
  EXPECT_EQ(rom.data()[0x79900 + kId], 0x13);
  EXPECT_EQ(rom.data()[0x79A00 + kId], 0x14);
  EXPECT_EQ(rom.data()[0x79B00 + kId], 0x15);
  EXPECT_EQ(rom.data()[0x79C00 + kId], 0x16);
  EXPECT_EQ(rom.data()[0x79F00 + kId], 0x17);
  EXPECT_EQ(rom.data()[0x78200 + kId * 8 + 0], 0x21);
  EXPECT_EQ(rom.data()[0x78200 + kId * 8 + 7], 0x28);
  EXPECT_EQ(rom.data()[0x7A000 + kId], 0x01);
  EXPECT_EQ(rom.data()[0x15724], 0);
  EXPECT_EQ(rom.data()[0x15724 + kId * 2], 0);

  const auto path =
      std::filesystem::temp_directory_path() /
      ("yaze-entrance-a0-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()) +
       ".sfc");
  ASSERT_TRUE(rom.SaveToFile({.filename = path.string()}).ok());
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(path.string()).ok());
  std::error_code ec;
  std::filesystem::remove(path, ec);
  RoomEntrance loaded(&reopened, kId);
  ASSERT_TRUE(loaded.load_status().ok()) << loaded.load_status();
  EXPECT_EQ(loaded.room_, 0x42);
  EXPECT_EQ(loaded.y_position_, 0x1111);
  EXPECT_EQ(loaded.x_position_, 0x2222);
  EXPECT_EQ(loaded.camera_y_, 0x3333);
  EXPECT_EQ(loaded.camera_x_, 0x4444);
  EXPECT_EQ(loaded.camera_trigger_y_, 0x5555);
  EXPECT_EQ(loaded.camera_trigger_x_, 0x6666);
  EXPECT_EQ(loaded.exit_, 0x7777);
  EXPECT_EQ(loaded.blockset_, 0x10);
  EXPECT_EQ(loaded.floor_, 0x11);
  EXPECT_EQ(loaded.dungeon_id_, 0x12);
  EXPECT_EQ(loaded.door_, 0x13);
  EXPECT_EQ(loaded.ladder_bg_, 0x14);
  EXPECT_EQ(loaded.scrolling_, 0x15);
  EXPECT_EQ(loaded.scroll_quadrant_, 0x16);
  EXPECT_EQ(loaded.music_, 0x17);
  EXPECT_EQ(loaded.camera_boundary_qn_, 0x21);
  EXPECT_EQ(loaded.camera_boundary_fe_, 0x28);
  EXPECT_TRUE(loaded.faces_down());
  EXPECT_EQ(loaded.extra_ & 0x01, 0x01);
  EXPECT_EQ(reopened.vector(), rom.vector());
}

TEST(ExpandedEntranceLayoutTest,
     SaveAllDungeonEntrancesWritesDirtyIdAbove0x84) {
  Rom rom;
  std::vector<uint8_t> data(0x200000, 0);
  yaze::test::InstallExpandedEntranceLoader(data);
  std::fill(data.begin() + 0x78000, data.begin() + 0x7A100, 0x6D);
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  std::array<RoomEntrance, kNumDungeonEntranceSlots> entrances{};
  constexpr int kId = 0xA0;
  entrances[kNumDungeonSpawnPoints + kId] = RoomEntrance(&rom, kId);
  ASSERT_TRUE(entrances[kNumDungeonSpawnPoints + kId].load_status().ok());
  auto& entrance = entrances[kNumDungeonSpawnPoints + kId];
  entrance.room_ = 0x42;
  entrance.extra_ = 0x01;
  entrance.MarkDirty();

  auto dirty_ranges =
      CollectDirtyRegularDungeonEntranceWriteRanges(rom, entrances);
  ASSERT_TRUE(dirty_ranges.ok()) << dirty_ranges.status();
  EXPECT_FALSE(dirty_ranges->empty());

  ASSERT_TRUE(ValidateRegularDungeonEntrancesForSave(rom, entrances).ok());
  ASSERT_TRUE(SaveAllDungeonEntrances(&rom, entrances).ok());
  EXPECT_EQ(rom.ReadWord(0x78000 + kId * 2).value(), 0x42);
  EXPECT_EQ(rom.data()[0x7A000 + kId], 0x01);
  EXPECT_FALSE(entrance.dirty());

  RoomEntrance reloaded(&rom, kId);
  ASSERT_TRUE(reloaded.load_status().ok());
  EXPECT_EQ(reloaded.room_, 0x42);
  EXPECT_TRUE(reloaded.faces_down());
}

TEST(ExpandedEntranceLayoutTest, ExpandedSpawnAcceptsEntranceAbove0x84) {
  Rom legacy;
  ASSERT_TRUE(legacy.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto spawn = DungeonSpawnPoint::Load(legacy, 0);
  ASSERT_TRUE(spawn.ok()) << spawn.status();
  spawn->entrance_id = 0xA0;
  EXPECT_EQ(spawn->Save(&legacy, 0).code(), absl::StatusCode::kOutOfRange);

  Rom expanded;
  std::vector<uint8_t> data(0x200000, 0);
  yaze::test::InstallExpandedEntranceLoader(data);
  ASSERT_TRUE(expanded.LoadFromData(data).ok());
  spawn = DungeonSpawnPoint::Load(expanded, 0);
  ASSERT_TRUE(spawn.ok()) << spawn.status();
  spawn->entrance_id = 0xA0;
  spawn->room_id = 0x12;
  ASSERT_TRUE(spawn->Save(&expanded, 0).ok());
  auto reloaded = DungeonSpawnPoint::Load(expanded, 0);
  ASSERT_TRUE(reloaded.ok()) << reloaded.status();
  EXPECT_EQ(reloaded->entrance_id, 0xA0);
  EXPECT_EQ(reloaded->room_id, 0x12);
  spawn->entrance_id = 0x100;
  EXPECT_EQ(spawn->Save(&expanded, 0).code(), absl::StatusCode::kOutOfRange);
}

TEST(ExpandedEntranceLayoutTest, RecognizedMalformedLayoutsNeverFallBack) {
  std::vector<uint8_t> valid(0x200000, 0);
  yaze::test::InstallExpandedEntranceLoader(valid);
  // Each detection/DB/table site is independently corrupted; legacy records
  // remain valid-looking to expose accidental fallback.
  for (size_t pc : {0x7F000u, 0x7F001u, 0x159A0u, 0x15ACFu, 0x7F00Fu, 0x7F01Au,
                    0x159A4u, 0x159ACu, 0x159B9u, 0x15A75u, 0x15A1Bu, 0x15A45u,
                    0x15AABu, 0x15ABCu, 0x15ACCu}) {
    SCOPED_TRACE(pc);
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(valid).ok());
    RoomEntrance loaded(&rom, 0);
    loaded.room_ = 0x23;
    loaded.MarkDirty();
    rom.mutable_data()[pc] ^= 0x01;
    rom.set_filename("unchanged-session.sfc");
    rom.set_dirty(true);
    const auto before = rom.vector();
    EXPECT_FALSE(ResolveEntranceLayout(rom.vector()).ok());
    EXPECT_FALSE(RoomEntrance(&rom, 0).load_status().ok());
    EXPECT_FALSE(ReadDungeonEntranceTarget(rom, 0).has_value());
    EXPECT_FALSE(RegularDungeonEntranceWriteRanges(rom, 0).ok());
    const auto defaults = ComputeRoomDefaultEntrances(rom);
    EXPECT_TRUE(std::all_of(defaults.begin(), defaults.end(), [](auto d) {
      return d.source == RoomEntranceSource::kNone;
    }));
    EXPECT_FALSE(loaded.Save(&rom, 0).ok());
    EXPECT_EQ(rom.vector(), before);
    EXPECT_TRUE(loaded.dirty());
    EXPECT_TRUE(rom.dirty());
    EXPECT_EQ(rom.filename(), "unchanged-session.sfc");
  }
  valid.resize(0x7F010);
  EXPECT_FALSE(ResolveEntranceLayout(valid).ok());
  std::vector<uint8_t> truncated_legacy(0x15800, 0);
  EXPECT_FALSE(ResolveEntranceLayout(truncated_legacy).ok());
}

TEST(ExpandedEntranceLayoutTest, LayoutChangeRequiresReloadBeforeSaving) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  RoomEntrance e(&rom, 0);
  e.room_ = 0x23;
  e.MarkDirty();
  yaze::test::InstallExpandedEntranceLoader(rom.mutable_vector());
  const auto before = rom.vector();
  const auto status = e.Save(&rom, 0);
  EXPECT_FALSE(status.ok());
  EXPECT_NE(status.message().find("reload entrances"), std::string::npos);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_TRUE(e.dirty());
}

TEST(ExpandedEntranceLayoutTest, OracleAndVanillaSaveAsFreshReopen) {
  for (const char* env : {"YAZE_TEST_ROM_OOS", "YAZE_TEST_ROM_VANILLA"}) {
    const char* source = std::getenv(env);
    if (!source)
      GTEST_SKIP() << "Set both Oracle and vanilla ROM fixtures";
    SCOPED_TRACE(env);
    Rom rom;
    ASSERT_TRUE(rom.LoadFromFile(source).ok());
    const auto pristine = rom.vector();
    const bool expanded = std::string(env) == "YAZE_TEST_ROM_OOS";
    if (expanded) {
      // The Oracle project explicitly opts into its native Page Tile16 layout.
      rom.EnableExperimentalPageTile16();
    }
    if (Oosr2RoomInspection::HasDescriptor(rom.vector()) &&
        !HasStagedSplitRoomLoaderOperands(rom.vector())) {
      // On a compiled v2 image the regular entrances can be inspected, but a
      // generic entrance Save must refuse before touching either table.
      ASSERT_TRUE(
          ResolveEntranceLayout(rom.vector(), EntranceLayoutAccess::kInspect)
              .ok());
      RoomEntrance entrance(&rom, 0x29);
      ASSERT_TRUE(entrance.load_status().ok()) << entrance.load_status();
      EXPECT_EQ(entrance.room_, rom.ReadWord(0x78000 + 0x29 * 2).value());
      entrance.blockset_ ^= 1;
      entrance.MarkDirty();
      const auto refused = entrance.Save(&rom, 0x29);
      EXPECT_EQ(refused.code(), absl::StatusCode::kFailedPrecondition)
          << refused;
      EXPECT_NE(refused.message().find("explicit inspection mode"),
                std::string_view::npos)
          << refused;
      EXPECT_EQ(rom.vector(), pristine);
      EXPECT_TRUE(entrance.dirty());
      continue;
    }
    if (::yaze::rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout())) {
      // A native special-overworld image refuses every generic write by
      // design (dedicated native commits own those ranges), so the entrance
      // Save contract below cannot run against it. Prove the refusal leaves
      // the image untouched, then exercise the entrance writers on a copy
      // whose Lyra descriptor region is blanked (an expanded-entrance image
      // with no overworld layout attribution).
      RoomEntrance native_entrance(&rom, 0);
      ASSERT_TRUE(native_entrance.load_status().ok());
      const auto refused = native_entrance.Save(&rom, 0);
      EXPECT_EQ(refused.code(), absl::StatusCode::kFailedPrecondition)
          << refused;
      EXPECT_NE(std::string(refused.message()).find("inspection-only"),
                std::string::npos)
          << refused;
      EXPECT_EQ(rom.vector(), pristine);
      constexpr size_t kLyraDescriptorPc = 0x147000;
      constexpr size_t kLyraDescriptorSize = 1024;
      ASSERT_GE(pristine.size(), kLyraDescriptorPc + kLyraDescriptorSize);
      auto blanked = pristine;
      std::fill_n(blanked.begin() + kLyraDescriptorPc, kLyraDescriptorSize,
                  uint8_t{0});
      ASSERT_TRUE(rom.LoadFromData(blanked).ok());
      ASSERT_EQ(rom.InspectLyraLayout().presence,
                ::yaze::rom::LyraLayoutPresence::kAbsent);
    }
    const auto original = rom.vector();
    const auto layout = ResolveEntranceLayout(rom.vector());
    ASSERT_TRUE(layout.ok()) << layout.status();
    EXPECT_EQ(layout->kind, expanded ? EntranceLayoutKind::kZscreamExpanded
                                     : EntranceLayoutKind::kLegacy);
    if (expanded) {
      RoomEntrance e29(&rom, 0x29), e2d(&rom, 0x2D);
      // The approved room art can change. Read the game loader's expanded
      // byte directly so this still catches a fallback to the legacy table.
      const auto blockset29 = original[0x79600 + 0x29];
      EXPECT_EQ(e29.blockset_, blockset29);
      EXPECT_EQ(e29.room_, 0x90);
      EXPECT_EQ(e2d.blockset_, 0x0D);
      EXPECT_EQ(rom.data()[0x15381 + 0x29], 9);
      const auto defaults = ComputeRoomDefaultEntrances(rom);
      EXPECT_EQ(defaults[0x90].main_blockset, blockset29);
    }
    for (int id = 0; id < 0x85; ++id) {
      RoomEntrance e(&rom, id);
      ASSERT_TRUE(e.load_status().ok()) << id;
      // Literal semantic addresses from the game loader, independent of the
      // product resolver and of ZScream/Yaze's old reversed scroll names.
      const auto word = [&](int pc) {
        return rom.ReadWord(pc + id * 2).value();
      };
      EXPECT_EQ(e.room_, word(expanded ? 0x78000 : 0x14813));
      EXPECT_EQ(e.camera_y_, word(expanded ? 0x78C00 : 0x14E4F));
      EXPECT_EQ(e.camera_x_, word(expanded ? 0x78A00 : 0x14D45));
      EXPECT_EQ(e.y_position_, word(expanded ? 0x78E00 : 0x14F59));
      EXPECT_EQ(e.x_position_, word(expanded ? 0x79000 : 0x15063));
      EXPECT_EQ(e.camera_trigger_y_, word(expanded ? 0x79200 : 0x1516D));
      EXPECT_EQ(e.camera_trigger_x_, word(expanded ? 0x79400 : 0x15277));
      EXPECT_EQ(static_cast<uint16_t>(e.exit_),
                word(expanded ? 0x79D00 : 0x15724));
      const std::array<uint8_t, 8> actual = {
          e.blockset_,  e.floor_,     e.dungeon_id_,      e.door_,
          e.ladder_bg_, e.scrolling_, e.scroll_quadrant_, e.music_};
      const std::array<int, 8> legacy = {0x15381, 0x15406, 0x1548B, 0x15510,
                                         0x15595, 0x1561A, 0x1569F, 0x1582E};
      const std::array<int, 8> relocated = {0x79600, 0x79700, 0x79800, 0x79900,
                                            0x79A00, 0x79B00, 0x79C00, 0x79F00};
      for (size_t f = 0; f < actual.size(); ++f)
        EXPECT_EQ(actual[f],
                  rom.data()[(expanded ? relocated[f] : legacy[f]) + id]);
      const std::array<uint8_t, 8> edges = {
          e.camera_boundary_qn_, e.camera_boundary_fn_, e.camera_boundary_qs_,
          e.camera_boundary_fs_, e.camera_boundary_qw_, e.camera_boundary_fw_,
          e.camera_boundary_qe_, e.camera_boundary_fe_};
      for (size_t f = 0; f < edges.size(); ++f)
        EXPECT_EQ(edges[f],
                  rom.data()[(expanded ? 0x78200 : 0x1491D) + 8 * id + f]);
      const auto save_status = e.Save(&rom, id);
      ASSERT_TRUE(save_status.ok()) << id << ": " << save_status;
    }
    EXPECT_EQ(rom.vector(), original);
    for (bool x_axis : {true, false}) {
      Rom directed;
      ASSERT_TRUE(directed.LoadFromData(original).ok());
      RoomEntrance axis(&directed, 0x29);
      const uint16_t value = x_axis ? 0x0192 : 0x03A4;
      const int pc = (expanded ? (x_axis ? 0x78A00 : 0x78C00)
                               : (x_axis ? 0x14D45 : 0x14E4F)) +
                     0x29 * 2;
      ASSERT_NE(directed.ReadWord(pc).value(), value);
      if (x_axis)
        axis.camera_x_ = value;
      else
        axis.camera_y_ = value;
      axis.MarkDirty();
      ASSERT_TRUE(axis.Save(&directed, 0x29).ok());
      auto expected_axis = original;
      expected_axis[pc] = value & 0xFF;
      expected_axis[pc + 1] = value >> 8;
      EXPECT_EQ(directed.vector(), expected_axis)
          << "A directed edit must change only the selected runtime scroll "
             "word";
    }
    RoomEntrance edit(&rom, 0x29);
    edit.blockset_ = 2;
    edit.MarkDirty();
    ASSERT_TRUE(edit.Save(&rom, 0x29).ok());
    auto expected = original;
    expected[expanded ? 0x79629 : 0x153AA] = 2;
    EXPECT_EQ(rom.vector(), expected);
    const auto nonce =
        std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::temp_directory_path() /
                     ("yaze-entrance-layout-" + std::to_string(nonce));
    ASSERT_TRUE(std::filesystem::create_directory(dir));
    struct Cleanup {
      std::filesystem::path dir;
      ~Cleanup() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
      }
    } cleanup{dir};
    const auto saved = cleanup.dir / "copy.sfc";
    // An explicit filename is Save As; save_new requests an additional
    // timestamp suffix and is a different product option.
    const auto save_status = rom.SaveToFile({.filename = saved.string()});
    ASSERT_TRUE(save_status.ok()) << save_status;
    Rom reopened;
    const auto reopen_status = reopened.LoadFromFile(saved.string());
    ASSERT_TRUE(reopen_status.ok()) << reopen_status;
    EXPECT_EQ(reopened.vector(), expected);
    RoomEntrance result(&reopened, 0x29);
    EXPECT_EQ(result.blockset_, 2);
    EXPECT_EQ(result.camera_x_, edit.camera_x_);
    EXPECT_EQ(result.camera_y_, edit.camera_y_);
    Rom source_again;
    ASSERT_TRUE(source_again.LoadFromFile(source).ok());
    EXPECT_EQ(source_again.vector(), pristine);
  }
}

// Pot-item data relocated out of bank $01. The pointer table stays at PC
// 0xDB69; the RevealPotItem operand at PC 0xE6C8 names the data bank.
class DungeonSaveRelocatedPotTest : public DungeonSaveTest {
 protected:
  static constexpr int kRelocatedRomSize = 0x300000;
  static constexpr uint8_t kRelocatedBank = 0x5A;
  static constexpr int kRelocatedBegin = 0x2D0000;
  static constexpr int kRelocatedEnd = 0x2D8000;
  static constexpr int kPotTableEnd = kRoomItemsPointers + kNumberOfRooms * 2;

  void SetUp() override {
    rom_ = std::make_unique<Rom>();
    ASSERT_TRUE(
        rom_->LoadFromData(std::vector<uint8_t>(kRelocatedRomSize, 0)).ok());
    SetupRoomObjectPointers();
    SetupSpritePointers();
    room_ = std::make_unique<Room>(0, rom_.get());
    SetPotBankOperand(0xA9, kRelocatedBank, 0x00);
  }

  void SetPotBankOperand(uint8_t opcode, uint8_t bank, uint8_t high) {
    SeedPotItemBytes(kRoomItemsBankOpcode, {opcode, bank, high});
  }

  // Seeds room 0 (one item), room 1 (two items) and one empty stream shared by
  // every other room, already packed in the order a repack produces.
  void SetupPackedRelocatedPots() {
    SeedPotItemBytes(kRelocatedBegin, {0x34, 0x12, 0x56, 0xFF, 0xFF});
    SeedPotItemBytes(kRelocatedBegin + 5,
                     {0x11, 0x11, 0x22, 0x33, 0x33, 0x44, 0xFF, 0xFF});
    SeedPotItemBytes(kRelocatedBegin + 13, {0xFF, 0xFF});
    for (int room_id = 0; room_id < kNumberOfRooms; ++room_id) {
      SetPotRoomPointer(room_id, kRelocatedBegin + 13);
    }
    SetPotRoomPointer(0, kRelocatedBegin);
    SetPotRoomPointer(1, kRelocatedBegin + 5);
    // Different bytes at the same pointer words in bank $01. A reader or
    // writer that still assumes bank $01 touches these instead.
    SeedPotItemBytes(kPotRoom0Pc, {0xAA, 0xAA, 0xBB, 0xFF, 0xFF});
  }

  DungeonStreamLayout MakeRelocatedRepackLayout() const {
    DungeonStreamLayout layout;
    layout.kind = DungeonStreamKind::kPotItem;
    layout.pointer_table_pc = kRoomItemsPointers;
    layout.pointer_count = kNumberOfRooms;
    layout.pointer_encoding = DungeonPointerEncoding::kFixedBank16;
    layout.pointer_bank = kRelocatedBank;
    layout.data_ranges = {{kRelocatedBegin, kRelocatedEnd}};
    layout.allocation_ranges = {{kRelocatedBegin, kRelocatedEnd}};
    return layout;
  }

  int GetRelocatedPotRoomPointer(int room_id) const {
    const int ptr_off = kRoomItemsPointers + room_id * 2;
    const uint16_t pointer =
        static_cast<uint16_t>(rom_->data()[ptr_off]) |
        (static_cast<uint16_t>(rom_->data()[ptr_off + 1]) << 8);
    return static_cast<int>(
        SnesToPc((static_cast<uint32_t>(kRelocatedBank) << 16) | pointer));
  }

  std::vector<PotItem> LoadRoomPotItems(int room_id) {
    Room room(room_id, rom_.get());
    room.LoadPotItems();
    return room.GetPotItems();
  }

  // Every changed byte must be in the pointer table or in bank $5A.
  void ExpectOnlyTableAndRelocatedBankChanged(
      const std::vector<uint8_t>& before, bool expect_table_change) const {
    const auto& after = rom_->vector();
    ASSERT_EQ(after.size(), before.size());
    size_t table_changes = 0;
    size_t data_changes = 0;
    for (size_t pc = 0; pc < after.size(); ++pc) {
      if (after[pc] == before[pc]) {
        continue;
      }
      if (pc >= static_cast<size_t>(kRoomItemsPointers) &&
          pc < static_cast<size_t>(kPotTableEnd)) {
        ++table_changes;
      } else if (pc >= static_cast<size_t>(kRelocatedBegin) &&
                 pc < static_cast<size_t>(kRelocatedEnd)) {
        ++data_changes;
      } else {
        ADD_FAILURE() << "Pot save changed PC 0x" << std::hex << pc
                      << " outside the pointer table and bank $5A";
        return;
      }
    }
    EXPECT_GT(data_changes, 0u);
    EXPECT_EQ(table_changes > 0, expect_table_change);
  }
};

TEST_F(DungeonSaveRelocatedPotTest, NativePlanReadsLegacyExpansionSentinel) {
  SetupPackedRelocatedPots();
  auto bytes = rom_->vector();
  yaze::test::InstallExpandedEntranceLoader(bytes);
  yaze::test::InstallExpandedRoomMetadata(bytes, 320, 0x09EABC, 0x0FFEA0, 255);
  for (int id = kNumberOfRooms; id < 320; ++id) {
    bytes[kRoomItemsPointers + id * 2] = 0xFE;
    bytes[kRoomItemsPointers + id * 2 + 1] = 0xFF;
  }
  bytes[kRelocatedEnd - 2] = bytes[kRelocatedEnd - 1] = 0xFF;
  ASSERT_TRUE(rom_->LoadFromData(bytes).ok());
  auto layout = MakeRelocatedRepackLayout();
  layout.data_ranges[0].end = layout.allocation_ranges[0].end =
      kRelocatedEnd - 2;
  Room room(0, rom_.get());
  room.LoadPotItems();
  ASSERT_EQ(room.GetPotItems().size(), 1u);
  room.GetPotItems().front().position = 0x1430;
  room.MarkPotItemsDirty();
  const auto lookup = [&](int id) -> const Room* {
    return id == 0 ? &room : nullptr;
  };
  auto writes = PlanNativePotItemWrites(*rom_, 320, lookup, &layout);
  ASSERT_TRUE(writes.ok()) << writes.status();
  ASSERT_EQ(writes->size(), 1u);
  EXPECT_EQ(writes->front().address, kRelocatedBegin);
  EXPECT_EQ(writes->front().bytes, (std::vector<uint8_t>{0x30, 0x14}));
  bytes[kRoomItemsPointers + kNumberOfRooms * 2] = 0x00;
  ASSERT_TRUE(rom_->LoadFromData(bytes).ok());
  EXPECT_FALSE(PlanNativePotItemWrites(*rom_, 320, lookup, &layout).ok());
}

TEST_F(DungeonSaveRelocatedPotTest, NativePlanDetachesSharedRewardList) {
  SetupPackedRelocatedPots();
  SetPotRoomPointer(2, kRelocatedBegin);
  auto layout = MakeRelocatedRepackLayout();
  Room room(0, rom_.get());
  room.LoadPotItems();
  ASSERT_EQ(room.GetPotItems().size(), 1u);
  room.GetPotItems().front().position = 0x1430;
  room.MarkPotItemsDirty();
  const auto writes = PlanNativePotItemWrites(
      *rom_, kNumberOfRooms,
      [&](int id) -> const Room* { return id == 0 ? &room : nullptr; },
      &layout);
  ASSERT_TRUE(writes.ok()) << writes.status();
  ASSERT_EQ(writes->size(), 2u);
  EXPECT_GE(writes->front().address, kRelocatedBegin + 15);
  EXPECT_EQ(writes->back().address, kRoomItemsPointers);
  auto candidate = rom_->vector();
  for (const auto& write : *writes)
    std::copy(write.bytes.begin(), write.bytes.end(),
              candidate.begin() + write.address);
  ASSERT_TRUE(rom_->LoadFromData(candidate).ok());
  ASSERT_EQ(LoadRoomPotItems(0).size(), 1u);
  EXPECT_EQ(LoadRoomPotItems(0).front().position, 0x1430);
  ASSERT_EQ(LoadRoomPotItems(2).size(), 1u);
  EXPECT_EQ(LoadRoomPotItems(2).front().position, 0x1234);
}

TEST_F(DungeonSaveRelocatedPotTest, LoadPotItems_ReadsBankNamedByOperand) {
  SetupPackedRelocatedPots();

  const auto relocated = LoadRoomPotItems(0);
  ASSERT_EQ(relocated.size(), 1u);
  EXPECT_EQ(relocated[0].position, 0x1234);
  EXPECT_EQ(relocated[0].item, 0x56);
  const auto relocated_room1 = LoadRoomPotItems(1);
  ASSERT_EQ(relocated_room1.size(), 2u);
  EXPECT_EQ(relocated_room1[0].position, 0x1111);
  EXPECT_EQ(relocated_room1[0].item, 0x22);
  EXPECT_EQ(relocated_room1[1].position, 0x3333);
  EXPECT_EQ(relocated_room1[1].item, 0x44);
  EXPECT_TRUE(LoadRoomPotItems(2).empty());

  // The same pointer word reads bank $01 when the operand is vanilla, and
  // when the bytes at PC 0xE6C7 are not "A9 xx 00" at all.
  SetPotBankOperand(0xA9, 0x01, 0x00);
  const auto vanilla = LoadRoomPotItems(0);
  ASSERT_EQ(vanilla.size(), 1u);
  EXPECT_EQ(vanilla[0].position, 0xAAAA);
  EXPECT_EQ(vanilla[0].item, 0xBB);

  SetPotBankOperand(0x00, 0x00, 0x00);
  const auto zeroed = LoadRoomPotItems(0);
  ASSERT_EQ(zeroed.size(), 1u);
  EXPECT_EQ(zeroed[0].position, 0xAAAA);
  EXPECT_EQ(zeroed[0].item, 0xBB);
}

TEST_F(DungeonSaveRelocatedPotTest,
       LoadPotItems_UnreadableOperandBankLoadsNoItems) {
  SetupPackedRelocatedPots();

  // WRAM banks and their mirrors have no ROM bytes; bank $70 word $8000 is PC
  // 0x380000, past this 0x300000-byte image.
  for (const uint8_t bank : {0x7E, 0x7F, 0xFE, 0xFF, 0x70}) {
    SCOPED_TRACE(::testing::Message()
                 << "bank=0x" << std::hex << static_cast<int>(bank));
    SetPotBankOperand(0xA9, bank, 0x00);
    Room room(0, rom_.get());
    room.LoadPotItems();
    EXPECT_TRUE(room.GetPotItems().empty());

    std::vector<Room> rooms(kNumberOfRooms);
    rooms[0].GetPotItems().push_back(PotItem{0x1234, 0x56});
    rooms[0].MarkPotItemsDirty();
    const auto before = rom_->vector();
    const auto status = SaveAllPotItems(rom_.get(), rooms);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
    EXPECT_EQ(rom_->vector(), before);
    EXPECT_TRUE(rooms[0].pot_items_dirty());
  }
}

TEST_F(DungeonSaveRelocatedPotTest,
       SaveAllPotItems_RepackAddsItemInsideRelocatedBank) {
  SetupPackedRelocatedPots();
  auto layout = MakeRelocatedRepackLayout();
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetPotItems() = LoadRoomPotItems(0);
  rooms[0].GetPotItems().push_back(PotItem{0x5678, 0x9A});
  rooms[0].MarkPotItemsDirty();
  const auto before = rom_->vector();

  const auto status =
      SaveAllPotItems(rom_.get(), absl::MakeConstSpan(rooms), &layout);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_FALSE(rooms[0].pot_items_dirty());
  ExpectOnlyTableAndRelocatedBankChanged(before, /*expect_table_change=*/true);
  EXPECT_EQ(rom_->data()[kRoomItemsBankOperand], kRelocatedBank);
  EXPECT_EQ(GetRelocatedPotRoomPointer(0), kRelocatedBegin);
  EXPECT_EQ(GetRelocatedPotRoomPointer(1), kRelocatedBegin + 8);
  EXPECT_EQ(GetRelocatedPotRoomPointer(2), kRelocatedBegin + 16);
  EXPECT_EQ(GetRelocatedPotRoomPointer(kNumberOfRooms - 1),
            kRelocatedBegin + 16);

  const auto room0 = LoadRoomPotItems(0);
  ASSERT_EQ(room0.size(), 2u);
  EXPECT_EQ(room0[0].position, 0x1234);
  EXPECT_EQ(room0[0].item, 0x56);
  EXPECT_EQ(room0[1].position, 0x5678);
  EXPECT_EQ(room0[1].item, 0x9A);
  const auto room1 = LoadRoomPotItems(1);
  ASSERT_EQ(room1.size(), 2u);
  EXPECT_EQ(room1[0].position, 0x1111);
  EXPECT_EQ(room1[1].position, 0x3333);
  EXPECT_TRUE(LoadRoomPotItems(2).empty());
  EXPECT_TRUE(LoadRoomPotItems(kNumberOfRooms - 1).empty());
}

TEST_F(DungeonSaveRelocatedPotTest,
       SaveAllPotItems_RepackRefusesLayoutBankMismatch) {
  SetupPackedRelocatedPots();
  SeedPotItemBytes(kPotRoom0Pc + 13, {0xFF, 0xFF});
  const auto expect_refused = [this](DungeonStreamLayout layout,
                                     const std::string& layout_bank,
                                     const std::string& rom_bank) {
    std::vector<Room> rooms(kNumberOfRooms);
    rooms[0].GetPotItems().push_back(PotItem{0x5678, 0x9A});
    rooms[0].MarkPotItemsDirty();
    const auto before = rom_->vector();

    const auto status =
        SaveAllPotItems(rom_.get(), absl::MakeConstSpan(rooms), &layout);

    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition) << status;
    const std::string message(status.message());
    EXPECT_NE(message.find("pointer bank " + layout_bank), std::string::npos)
        << message;
    EXPECT_NE(message.find("data bank " + rom_bank), std::string::npos)
        << message;
    EXPECT_NE(message.find("0x00E6C8"), std::string::npos) << message;
    EXPECT_EQ(rom_->vector(), before);
    EXPECT_TRUE(rooms[0].pot_items_dirty());
  };

  {
    SCOPED_TRACE("vanilla layout, relocated ROM");
    expect_refused(MakePotRepackLayout({0x00E100, 0x00E140}), "0x01", "0x5A");
  }
  {
    SCOPED_TRACE("relocated layout, vanilla ROM");
    SetPotBankOperand(0xA9, 0x01, 0x00);
    expect_refused(MakeRelocatedRepackLayout(), "0x5A", "0x01");
  }
  {
    SCOPED_TRACE("relocated layout, no LDA at the operand");
    SetPotBankOperand(0x00, 0x00, 0x00);
    expect_refused(MakeRelocatedRepackLayout(), "0x5A", "0x01");
  }
}

TEST_F(DungeonSaveRelocatedPotTest,
       SaveAllPotItems_NoOpSaveLeavesRelocatedRomByteIdentical) {
  SetupPackedRelocatedPots();
  const auto before = rom_->vector();

  {
    SCOPED_TRACE("in-place save, dirty room with unchanged items");
    std::vector<Room> rooms(kNumberOfRooms);
    rooms[0].GetPotItems() = LoadRoomPotItems(0);
    rooms[0].MarkPotItemsDirty();
    rooms[1].GetPotItems() = LoadRoomPotItems(1);
    rooms[1].MarkPotItemsDirty();
    const auto status = SaveAllPotItems(rom_.get(), rooms);
    ASSERT_TRUE(status.ok()) << status;
    EXPECT_FALSE(rooms[0].pot_items_dirty());
    EXPECT_FALSE(rooms[1].pot_items_dirty());
    EXPECT_EQ(rom_->vector(), before);
  }
  {
    SCOPED_TRACE("repack save, dirty room with unchanged items");
    auto layout = MakeRelocatedRepackLayout();
    std::vector<Room> rooms(kNumberOfRooms);
    rooms[0].GetPotItems() = LoadRoomPotItems(0);
    rooms[0].MarkPotItemsDirty();
    const auto status =
        SaveAllPotItems(rom_.get(), absl::MakeConstSpan(rooms), &layout);
    ASSERT_TRUE(status.ok()) << status;
    EXPECT_FALSE(rooms[0].pot_items_dirty());
    EXPECT_EQ(rom_->vector(), before);
  }
  {
    SCOPED_TRACE("repack save, no dirty room");
    auto layout = MakeRelocatedRepackLayout();
    std::vector<Room> rooms(kNumberOfRooms);
    const auto status =
        SaveAllPotItems(rom_.get(), absl::MakeConstSpan(rooms), &layout);
    ASSERT_TRUE(status.ok()) << status;
    EXPECT_EQ(rom_->vector(), before);
  }
}

TEST_F(DungeonSaveRelocatedPotTest,
       SaveAllPotItems_InPlaceEditStaysInRelocatedBank) {
  SetupPackedRelocatedPots();
  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetPotItems().push_back(PotItem{0x4321, 0x65});
  rooms[0].MarkPotItemsDirty();
  const auto before = rom_->vector();

  const auto status = SaveAllPotItems(rom_.get(), rooms);

  ASSERT_TRUE(status.ok()) << status;
  ExpectOnlyTableAndRelocatedBankChanged(before, /*expect_table_change=*/false);
  const auto room0 = LoadRoomPotItems(0);
  ASSERT_EQ(room0.size(), 1u);
  EXPECT_EQ(room0[0].position, 0x4321);
  EXPECT_EQ(room0[0].item, 0x65);
  // Room 0 owns five bytes before room 1's stream; a second item cannot fit.
  rooms[0].GetPotItems().push_back(PotItem{0x5678, 0x9A});
  rooms[0].MarkPotItemsDirty();
  const auto full = rom_->vector();
  const auto too_large = SaveAllPotItems(rom_.get(), rooms);
  EXPECT_EQ(too_large.code(), absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(rom_->vector(), full);
}

TEST_F(DungeonSaveRelocatedPotTest,
       SaveAllPotItems_InPlaceFinalStreamStopsAtRelocatedBankEnd) {
  // Room 0 holds the physically last stream: eight bytes up to the end of
  // bank $5A. It is past kRoomItemsDataEnd, which only bounds bank $01.
  constexpr int kStreamStart = kRelocatedEnd - 8;
  SetPotRoomPointer(0, kStreamStart);
  SeedPotItemBytes(kStreamStart, {0xFF, 0xFF});
  SeedPotItemBytes(kRelocatedEnd, {0x5A, 0x5A, 0x5A});

  std::vector<Room> rooms(kNumberOfRooms);
  rooms[0].GetPotItems().push_back(PotItem{0x1234, 0x56});
  rooms[0].GetPotItems().push_back(PotItem{0x5678, 0x9A});
  rooms[0].MarkPotItemsDirty();
  auto status = SaveAllPotItems(rom_.get(), rooms);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(LoadRoomPotItems(0).size(), 2u);
  EXPECT_EQ(rom_->data()[kRelocatedEnd - 2], 0xFF);
  EXPECT_EQ(rom_->data()[kRelocatedEnd - 1], 0xFF);

  rooms[0].GetPotItems().push_back(PotItem{0x1357, 0x24});
  rooms[0].MarkPotItemsDirty();
  const auto before = rom_->vector();
  status = SaveAllPotItems(rom_.get(), rooms);
  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted) << status;
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_EQ(rom_->data()[kRelocatedEnd], 0x5A);
}

TEST(ExpandedRoomLayoutTest, VanillaAndPlainZscreamDefaultsPreserved) {
  std::vector<uint8_t> vanilla_bytes(0x200000, 0);
  Rom vanilla;
  ASSERT_TRUE(vanilla.LoadFromData(vanilla_bytes).ok());

  const auto vanilla_rooms = ResolveDungeonRoomLayout(vanilla);
  ASSERT_TRUE(vanilla_rooms.ok()) << vanilla_rooms.status();
  EXPECT_EQ(vanilla_rooms->kind, DungeonRoomLayoutKind::kLegacy);
  EXPECT_EQ(vanilla_rooms->room_count, 296);
  EXPECT_FALSE(IsValidDungeonRoomId(vanilla.vector(), 0x128));
  EXPECT_FALSE(ResolveRoomMessageIdPc(vanilla.vector(), 0x128).ok());
  EXPECT_FALSE(
      ResolveRoomSpritePointerSlot(vanilla.vector(), kRoomsSpritePointer, 0x128)
          .ok());
  const auto vanilla_ent = ResolveEntranceLayout(vanilla.vector());
  ASSERT_TRUE(vanilla_ent.ok()) << vanilla_ent.status();
  EXPECT_EQ(ActiveRegularEntranceCount(*vanilla_ent), 0x85);

  std::vector<uint8_t> zscream_bytes(0x200000, 0);
  yaze::test::InstallExpandedEntranceLoader(zscream_bytes);
  Rom zscream;
  ASSERT_TRUE(zscream.LoadFromData(zscream_bytes).ok());

  const auto zscream_rooms = ResolveDungeonRoomLayout(zscream);
  ASSERT_TRUE(zscream_rooms.ok()) << zscream_rooms.status();
  EXPECT_EQ(zscream_rooms->kind, DungeonRoomLayoutKind::kLegacy);
  EXPECT_EQ(zscream_rooms->room_count, 296);
  const auto zscream_ent = ResolveEntranceLayout(zscream.vector());
  ASSERT_TRUE(zscream_ent.ok()) << zscream_ent.status();
  EXPECT_EQ(ActiveRegularEntranceCount(*zscream_ent), 0x100);
  EXPECT_TRUE(RegularDungeonEntranceWriteRanges(zscream, 0xFF).ok());
  EXPECT_TRUE(RoomEntrance(&zscream, 0xFF).load_status().ok());
}

TEST(ExpandedRoomLayoutTest,
     ExpandedRoomDescriptorControlsEntrancesAndSplitTables) {
  std::vector<uint8_t> data(0x200000, 0);
  yaze::test::InstallExpandedEntranceLoader(data);
  yaze::test::InstallExpandedRoomMetadata(data, /*room_count=*/320,
                                          /*ext_spr_ptr_snes=*/0x0009EABC,
                                          /*ext_msg_tbl_snes=*/0x000FFEA0,
                                          /*ext_ent_count=*/255);

  auto put16 = [&](int pc, uint16_t val) {
    data[pc] = static_cast<uint8_t>(val & 0xFFu);
    data[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
  };
  auto put24 = [&](int pc, uint32_t val) {
    data[pc] = static_cast<uint8_t>(val & 0xFFu);
    data[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
    data[pc + 2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
  };

  // Bank $22 headers ($22:8000 = 0x110000), object table ($1F:8000 =
  // 0x0F8000, just before kDoorPointers 0x0F83C0), Bank $09 primary sprite
  // table ($09:D2B2 = 0x04D2B2), extended sprites ($09:EABC = 0x04EABC),
  // pot table ($01:DB69), collision pointers (0x128090).
  put24(kRoomHeaderPointer, 0x228000);
  data[kRoomHeaderPointerBank] = 0x22;
  put24(kRoomObjectPointer, PcToSnes(0x0F8000));
  put16(kRoomsSpritePointer, 0xD2B2);
  data[kRoomItemsBankOpcode] = 0xA9;
  data[kRoomItemsBankOperand] = 0x01;
  data[kRoomItemsBankOperandHigh] = 0x00;

  // Room layouts terminator (layout 0..7) so object loads stay bounded.
  for (uint32_t layout_ptr : kRoomLayoutPointers) {
    put16(SnesToPc(layout_ptr), 0xFFFF);
  }

  // Empty shared streams for legacy/unused rooms, plus dedicated slots for
  // 0x000, 0x128, and 0x13F.
  constexpr int kObjDefaultPc = 0x139000;
  constexpr int kObj128Pc = 0x138000;
  constexpr int kObj13FPc = 0x138100;
  constexpr int kDoorDefaultPc = 0x13A000;
  constexpr int kDoor128Pc = 0x13A100;
  constexpr int kDoor13FPc = 0x13A200;
  for (int pc : {kObjDefaultPc, kObj128Pc, kObj13FPc}) {
    std::copy_n(std::array<uint8_t, 10>{0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
                                        0xF0, 0xFF, 0xFF, 0xFF}
                    .begin(),
                10, data.begin() + pc);
  }
  for (int pc : {kDoorDefaultPc, kDoor128Pc, kDoor13FPc}) {
    put16(pc, 0xFFFF);
  }
  constexpr int kSprEmptyPc = 0x04EAEC;
  constexpr int kSpr0Pc = 0x04D880;
  constexpr int kSpr128Pc = 0x04EB00;
  data[kSprEmptyPc] = 0x00;
  data[kSprEmptyPc + 1] = 0xFF;
  data[kSpr0Pc] = 0x00;
  data[kSpr0Pc + 1] = 0xFF;
  data[kSpr128Pc] = 0x00;
  data[kSpr128Pc + 1] = 0xFF;

  constexpr int kPotEmptyPc = 0x00E600;
  constexpr int kPot128Pc = 0x00E000;
  put16(kPotEmptyPc, 0xFFFF);
  put16(kPot128Pc, 0xFFFF);

  for (int room_id = 0; room_id < 320; ++room_id) {
    put24(0x0F8000 + room_id * 3, PcToSnes(kObjDefaultPc));
    put24(kDoorPointers + room_id * 3, PcToSnes(kDoorDefaultPc));
    put16(kRoomItemsPointers + room_id * 2,
          static_cast<uint16_t>(PcToSnes(kPotEmptyPc)));
    if (room_id < 296) {
      put16(0x110000 + room_id * 2, 0x9000);
      put16(0x04D2B2 + room_id * 2,
            static_cast<uint16_t>(PcToSnes(kSprEmptyPc)));
    } else {
      put16(0x04EABC + (room_id - 296) * 2,
            static_cast<uint16_t>(PcToSnes(kSprEmptyPc)));
    }
  }
  // Leave room 0x129 header word unauthored (0x0000) to confirm graceful load,
  // while room 0x128 & 0x13F have dedicated Bank $22 headers and streams.
  put16(0x110000 + 0x128 * 2, 0xB650);
  put16(0x110000 + 0x13F * 2, 0xB670);
  put24(0x0F8000 + 0x128 * 3, PcToSnes(kObj128Pc));
  put24(0x0F8000 + 0x13F * 3, PcToSnes(kObj13FPc));
  put24(kDoorPointers + 0x128 * 3, PcToSnes(kDoor128Pc));
  put24(kDoorPointers + 0x13F * 3, PcToSnes(kDoor13FPc));
  put16(0x04D2B2 + 0 * 2, static_cast<uint16_t>(PcToSnes(kSpr0Pc)));
  put16(0x04EABC + (0x128 - 296) * 2,
        static_cast<uint16_t>(PcToSnes(kSpr128Pc)));
  put16(kRoomItemsPointers + 0x128 * 2,
        static_cast<uint16_t>(PcToSnes(kPot128Pc)));

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  // 1. Entrance cap 255 ($00..$FE): $FE valid, $FF rejected, $85 -> $0128.
  const auto ent_layout = ResolveEntranceLayout(rom.vector());
  ASSERT_TRUE(ent_layout.ok()) << ent_layout.status();
  EXPECT_EQ(ActiveRegularEntranceCount(*ent_layout), 255);
  EXPECT_TRUE(RoomEntrance(&rom, 0xFE).load_status().ok());
  EXPECT_FALSE(RoomEntrance(&rom, 0xFF).load_status().ok());
  EXPECT_FALSE(RegularDungeonEntranceWriteRanges(rom, 0xFF).ok());
  EXPECT_TRUE(RegularDungeonEntranceWriteRanges(rom, 0xFE).ok());

  RoomEntrance ent85(&rom, 0x85);
  ASSERT_TRUE(ent85.load_status().ok()) << ent85.load_status();
  ent85.room_ = 0x128;
  ent85.blockset_ = 0x12;
  ent85.dungeon_id_ = 0x05;
  ent85.MarkDirty();
  ASSERT_TRUE(ent85.Save(&rom, 0x85).ok());
  RoomEntrance ent_ff;
  ent_ff.entrance_id_ = 0xFF;
  ent_ff.room_ = 0x10;
  EXPECT_FALSE(ValidateRegularDungeonEntranceForSave(rom, ent_ff, 0xFF).ok());

  const auto defaults = ComputeRoomDefaultEntrances(rom);
  ASSERT_EQ(defaults.size(), 320u);
  EXPECT_EQ(defaults[0x128].entrance_id, 0x85);
  EXPECT_EQ(defaults[0x128].main_blockset, 0x12);

  // 2. Unauthored slot $129 header (< 0x8000) loads cleanly without crash.
  Room r129 = LoadRoomHeaderFromRom(&rom, 0x129);
  EXPECT_EQ(r129.id(), 0x129);

  // 3. Header & split message ID table ($0F:FEA0) save/reload for 0x128 & 0x13F.
  Room r128 = LoadRoomHeaderFromRom(&rom, 0x128);
  r128.SetPalette(0x13);
  r128.SetMessageId(0x1234);
  ASSERT_TRUE(r128.SaveRoomHeader().ok());
  EXPECT_EQ(rom.ReadWord(0x07FEA0 + (0x128 - 296) * 2).value(), 0x1234);
  EXPECT_EQ(rom.ReadWord(kMessagesIdDungeon + 0 * 2).value(), 0x0000);
  Room r128_reloaded = LoadRoomHeaderFromRom(&rom, 0x128);
  EXPECT_EQ(r128_reloaded.palette(), 0x13);
  EXPECT_EQ(r128_reloaded.message_id(), 0x1234);

  // 4. Split Bank $09 sprites ($09:EABC) & relocation avoids extended table.
  r128.LoadSprites();
  r128.GetSprites().emplace_back(0x10, 5, 6, 0, 0);
  r128.MarkSpritesDirty();
  ASSERT_TRUE(r128.SaveSprites().ok());
  Room r128_spr = LoadRoomHeaderFromRom(&rom, 0x128);
  r128_spr.LoadSprites();
  ASSERT_EQ(r128_spr.GetSprites().size(), 1u);
  EXPECT_EQ(r128_spr.GetSprites()[0].id(), 0x10);

  const std::array<uint8_t, 32> ext_table_before = [&]() {
    std::array<uint8_t, 32> copy{};
    std::copy_n(rom.data() + 0x04EABC, 32, copy.begin());
    return copy;
  }();
  const auto reloc =
      PlanBank09SpriteRelocation(rom.vector(), 0, {0x00, 0x10, 0x20, 0xFF},
                                 /*require_inhabited_vanilla_region=*/true);
  ASSERT_TRUE(reloc.ok()) << reloc.status();
  EXPECT_GE(reloc->target_data_pc, 0x04EAECu);
  for (size_t i = 0; i < ext_table_before.size(); ++i) {
    EXPECT_EQ(rom.data()[0x04EABC + i], ext_table_before[i]);
  }

  // 5. Objects, pot items, and custom collision for room 0x128 & 0x13F.
  Room r13f = LoadRoomHeaderFromRom(&rom, 0x13F);
  r13f.LoadObjects();
  r13f.SetTileObjects({RoomObject(0x001, 4, 5, 0, 0)});
  const absl::Status r13f_save_status = r13f.SaveObjects();
  ASSERT_TRUE(r13f_save_status.ok()) << r13f_save_status;
  Room r13f_reloaded = LoadRoomHeaderFromRom(&rom, 0x13F);
  r13f_reloaded.LoadObjects();
  ASSERT_EQ(r13f_reloaded.GetTileObjects().size(), 1u);
  EXPECT_EQ(r13f_reloaded.GetTileObjects()[0].id_, 0x001);

  std::vector<Room> all_rooms(320);
  all_rooms[0x128] = LoadRoomHeaderFromRom(&rom, 0x128);
  all_rooms[0x128].GetPotItems().push_back(PotItem{0x1234, 0x07});
  all_rooms[0x128].MarkPotItemsDirty();
  ASSERT_TRUE(SaveAllPotItems(&rom, all_rooms).ok());
  all_rooms[0x128].GetPotItems().clear();
  all_rooms[0x128].LoadPotItems();
  ASSERT_EQ(all_rooms[0x128].GetPotItems().size(), 1u);
  EXPECT_EQ(all_rooms[0x128].GetPotItems()[0].item, 0x07);

  all_rooms[0x13F] = LoadRoomHeaderFromRom(&rom, 0x13F);
  all_rooms[0x13F].custom_collision().SetOverride(70, 0x18);
  all_rooms[0x13F].MarkCustomCollisionDirty();
  ASSERT_TRUE(SaveAllCollision(&rom, absl::MakeSpan(all_rooms)).ok());
  const auto col = LoadCustomCollisionMap(&rom, 0x13F);
  ASSERT_TRUE(col.ok()) << col.status();
  EXPECT_TRUE(col->has_data);
  EXPECT_EQ(col->tiles[70], 0x18);
}

TEST(ExpandedRoomLayoutTest, MalformedExpandedRoomDescriptorFailsClosed) {
  std::vector<uint8_t> base(0x200000, 0);
  yaze::test::InstallExpandedEntranceLoader(base);
  yaze::test::InstallExpandedRoomMetadata(base, 320, 0x0009EABC, 0x000FFEA0,
                                          255);

  const auto check_invalid = [&](const std::vector<uint8_t>& mutated) {
    const auto room_layout = ResolveDungeonRoomLayout(mutated);
    EXPECT_FALSE(room_layout.ok());
    EXPECT_TRUE(absl::IsFailedPrecondition(room_layout.status()));
    EXPECT_FALSE(ResolveEntranceLayout(mutated).ok());
  };

  {
    auto bad = base;
    bad[0x07FE84] = 3;  // unsupported version (OOSR v1 and v2 are valid)
    check_invalid(bad);
  }
  {
    auto bad = base;
    bad[0x07FE86] = 0x41;  // 321 (> 320)
    bad[0x07FE87] = 0x01;
    check_invalid(bad);
  }
  {
    auto bad = base;
    bad[0x07FE86] = 0x27;  // 295 (< 296)
    bad[0x07FE87] = 0x01;
    check_invalid(bad);
  }
  {
    auto bad = base;
    bad[0x07FE90] = 0x84;  // ext_ent_count 132 (< 133)
    bad[0x07FE91] = 0x00;
    check_invalid(bad);
  }
  {
    auto bad = base;
    bad[0x07FE8A] = 0x0A;  // wrong bank for sprite table (not bank $09)
    check_invalid(bad);
  }
  {
    auto bad = base;
    // Overlap message table with metadata at $0F:FE80.
    bad[0x07FE8C] = 0x80;
    bad[0x07FE8D] = 0xFE;
    bad[0x07FE8E] = 0x0F;
    check_invalid(bad);
  }
  {
    auto truncated = base;
    truncated.resize(0x07FE90);
    check_invalid(truncated);
  }
}

}  // namespace test
}  // namespace zelda3
}  // namespace yaze
