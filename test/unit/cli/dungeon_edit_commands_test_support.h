#ifndef YAZE_TEST_UNIT_CLI_DUNGEON_EDIT_COMMANDS_TEST_SUPPORT_H_
#define YAZE_TEST_UNIT_CLI_DUNGEON_EDIT_COMMANDS_TEST_SUPPORT_H_

#include "cli/handlers/game/dungeon_collision_commands.h"
#include "cli/handlers/game/dungeon_commands.h"
#include "cli/handlers/game/dungeon_edit_commands.h"
#include "cli/handlers/game/overworld_commands.h"
#include "cli/handlers/tools/dungeon_doctor_commands.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_palette.h"
#include "cli/service/command_registry.h"
#include "core/project.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "framework/rom_save_fault.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "test_utils/expanded_entrance_fixture.h"
#include "unique_temp_path.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/door_position.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_torch_codec.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/oosr2_room_inspection.h"
#include "zelda3/dungeon/oracle_rom_safety_preflight.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/game_data.h"
#include "zelda3/resource_labels.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace yaze::cli::dungeon_edit_test_support {

using ::testing::HasSubstr;
using ::testing::Not;

constexpr int kObjectPointerTablePc = 0x070000;
constexpr int kObjectDataPc = 0x060000;
constexpr int kObjectAllocationPc = 0x060100;
constexpr int kObjectDataEndPc = 0x060200;
constexpr int kSyntheticPotTerminatorPc = 0x00F000;
constexpr int kChestTableDataPc = 0x00F100;
constexpr int kRoomHeaderPointerTablePc = 0x020000;
constexpr int kRoomHeaderDataPc = 0x021000;
constexpr std::array<uint8_t, 14> kRoomHeaderSentinel = {
    0xAF, 0x11, 0x22, 0x33, 0x04, 0x05, 0x06,
    0xE4, 0xCF, 0x77, 0x88, 0x99, 0xAA, 0xBB,
};
constexpr uint16_t kRoomMessageSentinel = 0xDDCC;
constexpr uint8_t kObjectHeaderByte0 = 0xA5;
constexpr uint8_t kObjectHeaderByte1 = 0xE3;
constexpr int kDoorEntryPc = kObjectDataPc + 8;
constexpr int kDoorTypePc = kDoorEntryPc + 1;
constexpr int kPotDataPc = 0x00E000;
constexpr int kOtherPotDataPc = 0x00E040;
constexpr int kPotDataEndPc = 0x00E100;
constexpr int kPotItemBytePc = kPotDataPc + 2;
constexpr int kDungeonPaletteSetId = 0x40;
constexpr int kDungeonPaletteAliasSetId = 0x20;
constexpr int kDungeonPaletteIndex = 4;
constexpr int kDungeonPaletteColorIndex = 7;
constexpr uint16_t kDungeonPaletteOldColor = 0x1234;
constexpr uint16_t kDungeonPaletteNewColor = 0x4321;
constexpr int kUnrelatedPaletteBaselinePc = 0x000100;
constexpr int kDungeonPaletteColorPc =
    gfx::kDungeonMainPalettes +
    kDungeonPaletteIndex * zelda3::kDungeonPaletteBytes +
    kDungeonPaletteColorIndex * 2;

inline void ExpectInvalidArgument(const absl::Status& status,
                                  const std::string& message_fragment) {
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(std::string(status.message()), HasSubstr(message_fragment));
}

inline std::filesystem::path MakeUniqueTempRomPath() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::filesystem::temp_directory_path() /
         ("yaze_dungeon_place_sprite_relocation_" + std::to_string(now) +
          ".sfc");
}

inline std::vector<std::filesystem::path> FindBackupArtifacts(
    const std::filesystem::path& rom_path) {
  std::error_code ec;
  const auto parent = rom_path.parent_path();
  const std::string prefix = rom_path.filename().string() + "_backup_";

  std::vector<std::filesystem::path> backups;
  for (const auto& entry : std::filesystem::directory_iterator(parent, ec)) {
    if (ec || !entry.is_regular_file()) {
      continue;
    }
    const std::string filename = entry.path().filename().string();
    if (filename.rfind(prefix, 0) == 0) {
      backups.push_back(entry.path());
    }
  }
  return backups;
}

inline int CountBackupArtifacts(const std::filesystem::path& rom_path) {
  return static_cast<int>(FindBackupArtifacts(rom_path).size());
}

inline void CleanupRomArtifacts(const std::filesystem::path& rom_path) {
  std::error_code ec;
  std::filesystem::remove(rom_path, ec);
  std::filesystem::remove_all(rom_path.string() + ".tmp", ec);

  const auto parent = rom_path.parent_path();
  const std::string prefix = rom_path.filename().string() + "_backup_";
  for (const auto& entry : std::filesystem::directory_iterator(parent, ec)) {
    if (ec || !entry.is_regular_file()) {
      continue;
    }
    const std::string filename = entry.path().filename().string();
    if (filename.rfind(prefix, 0) == 0) {
      std::filesystem::remove(entry.path(), ec);
    }
  }
}

struct ScopedRomArtifactsCleanup {
  explicit ScopedRomArtifactsCleanup(std::filesystem::path path)
      : rom_path(std::move(path)) {}
  ~ScopedRomArtifactsCleanup() { CleanupRomArtifacts(rom_path); }

  std::filesystem::path rom_path;
};

struct ScopedFileCleanup {
  explicit ScopedFileCleanup(std::filesystem::path path)
      : file_path(std::move(path)) {}
  ~ScopedFileCleanup() {
    std::error_code ec;
    std::filesystem::remove(file_path, ec);
  }

  std::filesystem::path file_path;
};

inline std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(input),
                              std::istreambuf_iterator<char>());
}

inline void WriteRomFile(const Rom& rom, const std::filesystem::path& path) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(output.is_open());
  output.write(reinterpret_cast<const char*>(rom.data()),
               static_cast<std::streamsize>(rom.size()));
  ASSERT_TRUE(output.good());
}

// Everything a fail-closed dungeon edit must leave exactly as it found it.
struct RomFailClosedBaseline {
  std::vector<uint8_t> bytes;
  size_t size = 0;
  bool dirty = false;
  std::string filename;
  std::vector<uint8_t> disk_bytes;
  std::filesystem::path rom_path;
};

inline RomFailClosedBaseline CaptureRomFailClosedBaseline(
    const Rom& rom, const std::filesystem::path& rom_path) {
  return RomFailClosedBaseline{.bytes = rom.vector(),
                               .size = rom.size(),
                               .dirty = rom.dirty(),
                               .filename = rom.filename(),
                               .disk_bytes = ReadFile(rom_path),
                               .rom_path = rom_path};
}

// Asserts the documented fail-closed contract: the command still emits
// balanced, parseable JSON, and neither the caller's ROM, its file, nor any
// backup artifact changed. Returns the parsed output so callers can assert on
// the structured diagnostics the failing command reported.
inline nlohmann::json ExpectRomFailedClosed(
    const std::string& output, const Rom& rom,
    const RomFailClosedBaseline& baseline) {
  auto result = nlohmann::json::parse(output, nullptr,
                                      /*allow_exceptions=*/false);
  EXPECT_FALSE(result.is_discarded()) << output;
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(rom.size(), baseline.size);
  EXPECT_EQ(rom.dirty(), baseline.dirty);
  EXPECT_EQ(rom.filename(), baseline.filename);
  EXPECT_EQ(ReadFile(baseline.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(baseline.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(baseline.rom_path.string() + ".tmp"));
  return result;
}

inline void WriteLong(Rom* rom, int address, uint32_t value) {
  rom->mutable_data()[address] = value & 0xFF;
  rom->mutable_data()[address + 1] = (value >> 8) & 0xFF;
  rom->mutable_data()[address + 2] = (value >> 16) & 0xFF;
}

inline void InitializeRoomHeaderRom(Rom* rom) {
  ASSERT_TRUE(rom->LoadFromData(std::vector<uint8_t>(0x100000, 0x00)).ok());

  const uint32_t table_snes = PcToSnes(kRoomHeaderPointerTablePc);
  const uint32_t header_snes = PcToSnes(kRoomHeaderDataPc);
  WriteLong(rom, zelda3::kRoomHeaderPointer, table_snes);
  rom->mutable_data()[zelda3::kRoomHeaderPointerBank] =
      (header_snes >> 16) & 0xFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    const int pointer = kRoomHeaderPointerTablePc + room_id * 2;
    rom->mutable_data()[pointer] = header_snes & 0xFF;
    rom->mutable_data()[pointer + 1] = (header_snes >> 8) & 0xFF;
  }
  for (size_t index = 0; index < kRoomHeaderSentinel.size(); ++index) {
    rom->mutable_data()[kRoomHeaderDataPc + index] = kRoomHeaderSentinel[index];
  }
  rom->mutable_data()[zelda3::kMessagesIdDungeon] = kRoomMessageSentinel & 0xFF;
  rom->mutable_data()[zelda3::kMessagesIdDungeon + 1] =
      (kRoomMessageSentinel >> 8) & 0xFF;

  WriteLong(rom, zelda3::kRoomObjectPointer, PcToSnes(kObjectPointerTablePc));
  WriteLong(rom, kObjectPointerTablePc, PcToSnes(kObjectDataPc));
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    WriteLong(rom, kObjectPointerTablePc + room_id * 3,
              PcToSnes(kObjectDataPc + 0x10));
  }
  ASSERT_TRUE(rom->WriteVector(kObjectDataPc,
                               {kObjectHeaderByte0, kObjectHeaderByte1, 0xFF,
                                0xFF, 0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF})
                  .ok());
  ASSERT_TRUE(
      rom->WriteVector(kObjectDataPc + 0x10, {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                              0xFF, 0xF0, 0xFF, 0xFF, 0xFF})
          .ok());

  const uint16_t pot_pointer = PcToSnes(kSyntheticPotTerminatorPc) & 0xFFFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    const int pointer = zelda3::kRoomItemsPointers + room_id * 2;
    rom->mutable_data()[pointer] = pot_pointer & 0xFF;
    rom->mutable_data()[pointer + 1] = (pot_pointer >> 8) & 0xFF;
  }
  rom->mutable_data()[kSyntheticPotTerminatorPc] = 0xFF;
  rom->mutable_data()[kSyntheticPotTerminatorPc + 1] = 0xFF;
  rom->set_dirty(false);
}

inline void InitializeCollisionEditRom(Rom* rom) {
  InitializeRoomHeaderRom(rom);
  rom->Expand(0x200000);
  std::vector<zelda3::Room> rooms;
  rooms.emplace_back(1, rom);
  rooms[0].SetCollisionTile(3, 4, 0xB9);
  ASSERT_TRUE(zelda3::SaveAllCollision(rom, absl::MakeSpan(rooms)).ok());
  rom->set_dirty(false);
}

inline void InitializeDungeonPaletteRom(Rom* rom) {
  InitializeRoomHeaderRom(rom);
  rom->mutable_data()[0x7FD9] = 0x01;

  // Give every room a distinct header while keeping all headers in the same
  // LoROM bank used by kRoomHeaderPointerBank.
  const uint32_t header_bank_snes = PcToSnes(kRoomHeaderDataPc);
  rom->mutable_data()[zelda3::kRoomHeaderPointerBank] =
      (header_bank_snes >> 16) & 0xFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    const int header_pc =
        kRoomHeaderDataPc + room_id * kRoomHeaderSentinel.size();
    const uint32_t header_snes = PcToSnes(header_pc);
    ASSERT_EQ((header_snes >> 16) & 0xFF, (header_bank_snes >> 16) & 0xFF);
    const int pointer = kRoomHeaderPointerTablePc + room_id * 2;
    rom->mutable_data()[pointer] = header_snes & 0xFF;
    rom->mutable_data()[pointer + 1] = (header_snes >> 8) & 0xFF;
    for (size_t index = 0; index < kRoomHeaderSentinel.size(); ++index) {
      rom->mutable_data()[header_pc + index] = kRoomHeaderSentinel[index];
    }
    rom->mutable_data()[header_pc + 1] = 0x01;
  }

  // Two different palette-set IDs intentionally alias global palette 4.
  rom->mutable_data()[kRoomHeaderDataPc + 1] = kDungeonPaletteSetId;
  rom->mutable_data()[kRoomHeaderDataPc + kRoomHeaderSentinel.size() + 1] =
      kDungeonPaletteAliasSetId;

  for (int palette_set = 0;
       palette_set < static_cast<int>(zelda3::kNumPalettesets); ++palette_set) {
    const int entry = zelda3::kPalettesetIdsAddress + palette_set * 4;
    rom->mutable_data()[entry] = (palette_set % 20) * 2;
    rom->mutable_data()[entry + 1] = 0;
    rom->mutable_data()[entry + 2] = 0;
    rom->mutable_data()[entry + 3] = 0;
  }
  rom->mutable_data()[zelda3::kPalettesetIdsAddress +
                      kDungeonPaletteSetId * 4] = kDungeonPaletteIndex * 2;
  rom->mutable_data()[zelda3::kPalettesetIdsAddress +
                      kDungeonPaletteAliasSetId * 4] = kDungeonPaletteIndex * 2;

  // Match known Oracle behavior: unused table rows may be malformed. A strict
  // resolver must validate referenced rows, not reject unreachable rows.
  rom->mutable_data()[zelda3::kPalettesetIdsAddress + 0x30 * 4] = 0x01;
  rom->mutable_data()[zelda3::kPalettesetIdsAddress + 0x37 * 4] = 0xFF;

  for (int palette = 0; palette < gfx::DungeonsMainPalettesMax; ++palette) {
    const uint16_t offset =
        static_cast<uint16_t>(palette * zelda3::kDungeonPaletteBytes);
    const int pointer = zelda3::kDungeonPalettePointerTable + palette * 2;
    rom->mutable_data()[pointer] = offset & 0xFF;
    rom->mutable_data()[pointer + 1] = (offset >> 8) & 0xFF;
  }
  for (int palette = 0; palette < gfx::DungeonsMainPalettesMax; ++palette) {
    for (int color = 0; color < 90; ++color) {
      const uint16_t value =
          static_cast<uint16_t>((palette * 90 + color) & 0x7FFF);
      const int pc = gfx::kDungeonMainPalettes +
                     palette * zelda3::kDungeonPaletteBytes + color * 2;
      rom->mutable_data()[pc] = value & 0xFF;
      rom->mutable_data()[pc + 1] = (value >> 8) & 0xFF;
    }
  }
  rom->mutable_data()[kDungeonPaletteColorPc] = kDungeonPaletteOldColor & 0xFF;
  rom->mutable_data()[kDungeonPaletteColorPc + 1] =
      (kDungeonPaletteOldColor >> 8) & 0xFF;
  rom->set_dirty(false);
}

inline void SetRoomObjectPointer(Rom* rom, int room_id, int pc_addr);

inline void InitializeDoorTypeRom(Rom* rom, bool duplicate_coordinate = false) {
  InitializeRoomHeaderRom(rom);

  constexpr int kOtherObjectDataPc = kObjectDataPc + 0x20;
  SetRoomObjectPointer(rom, 0, kObjectDataPc);
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomObjectPointer(rom, room_id, kOtherObjectDataPc);
  }

  std::vector<uint8_t> selected_stream = {
      kObjectHeaderByte0,
      kObjectHeaderByte1,
      0xFF,
      0xFF,
      0xFF,
      0xFF,
      0xF0,
      0xFF,
      0x81,
      0x18,
  };
  if (duplicate_coordinate) {
    selected_stream.insert(selected_stream.end(), {0x81, 0x00});
  }
  selected_stream.insert(selected_stream.end(), {0xFF, 0xFF});
  ASSERT_TRUE(rom->WriteVector(kObjectDataPc, std::move(selected_stream)).ok());
  ASSERT_TRUE(
      rom->WriteVector(kOtherObjectDataPc, {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
                                            0xF0, 0xFF, 0xFF, 0xFF})
          .ok());

  WriteLong(rom, zelda3::kDoorPointers, PcToSnes(kDoorEntryPc));
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    WriteLong(rom, zelda3::kDoorPointers + room_id * 3,
              PcToSnes(kOtherObjectDataPc + 8));
  }
  rom->set_dirty(false);
}

// Room 0 has two door records so remove-door can prove the non-target survives.
// Door 0: (46,58) type 0x18 (same as InitializeDoorTypeRom).
// Door 1: West lower-style encoding position/dir/type 0x02 at its tile coords.
inline void InitializeTwoDoorTypeRom(Rom* rom) {
  InitializeRoomHeaderRom(rom);

  constexpr int kOtherObjectDataPc = kObjectDataPc + 0x20;
  SetRoomObjectPointer(rom, 0, kObjectDataPc);
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomObjectPointer(rom, room_id, kOtherObjectDataPc);
  }

  const auto second = zelda3::DoorPositionManager::EncodeDoorBytes(
      /*position=*/5, zelda3::DoorType::NormalDoorLower,
      zelda3::DoorDirection::West);
  std::vector<uint8_t> selected_stream = {
      kObjectHeaderByte0,
      kObjectHeaderByte1,
      0xFF,
      0xFF,
      0xFF,
      0xFF,
      0xF0,
      0xFF,
      0x81,
      0x18,
      second.first,
      second.second,
      0xFF,
      0xFF,
  };
  ASSERT_TRUE(rom->WriteVector(kObjectDataPc, std::move(selected_stream)).ok());
  ASSERT_TRUE(
      rom->WriteVector(kOtherObjectDataPc, {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
                                            0xF0, 0xFF, 0xFF, 0xFF})
          .ok());

  WriteLong(rom, zelda3::kDoorPointers, PcToSnes(kDoorEntryPc));
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    WriteLong(rom, zelda3::kDoorPointers + room_id * 3,
              PcToSnes(kOtherObjectDataPc + 8));
  }
  rom->set_dirty(false);
}

inline void SetRoomPotItemPointer(Rom* rom, int room_id, int pc_addr) {
  const uint16_t pointer = PcToSnes(pc_addr) & 0xFFFFu;
  const int slot = zelda3::kRoomItemsPointers + room_id * 2;
  rom->mutable_data()[slot] = pointer & 0xFF;
  rom->mutable_data()[slot + 1] = (pointer >> 8) & 0xFF;
}

inline void InitializePotItemRom(Rom* rom) {
  InitializeRoomHeaderRom(rom);
  SetRoomPotItemPointer(rom, 0, kPotDataPc);
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomPotItemPointer(rom, room_id, kOtherPotDataPc);
  }
  ASSERT_TRUE(rom->WriteVector(kPotDataPc,
                               {0x34, 0x12, 0x56, 0x78, 0x56, 0x9A, 0xFF, 0xFF})
                  .ok());
  ASSERT_TRUE(rom->WriteVector(kOtherPotDataPc, {0xFF, 0xFF}).ok());
  rom->set_dirty(false);
}

inline void SetRoomObjectPointer(Rom* rom, int room_id, int pc_addr) {
  WriteLong(rom, kObjectPointerTablePc + room_id * 3, PcToSnes(pc_addr));
}

inline int ReadRoomObjectPointerPc(const Rom& rom, int room_id) {
  const int pointer = kObjectPointerTablePc + room_id * 3;
  const uint32_t snes = rom.data()[pointer] |
                        (static_cast<uint32_t>(rom.data()[pointer + 1]) << 8) |
                        (static_cast<uint32_t>(rom.data()[pointer + 2]) << 16);
  return SnesToPc(snes);
}

inline void WriteEmptyObjectStream(Rom* rom, int pc_addr) {
  const std::vector<uint8_t> stream = {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                       0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
  ASSERT_TRUE(rom->WriteVector(pc_addr, stream).ok());
}

inline void InitializeTightObjectRom(Rom* rom) {
  ASSERT_TRUE(rom->LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());
  WriteLong(rom, zelda3::kRoomObjectPointer, PcToSnes(kObjectPointerTablePc));
  SetRoomObjectPointer(rom, 0, kObjectDataPc);
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomObjectPointer(rom, room_id, kObjectDataPc + 10);
  }
  WriteEmptyObjectStream(rom, kObjectDataPc);
  WriteEmptyObjectStream(rom, kObjectDataPc + 10);

  // Keep LoadRoomFromRom's unrelated pot-item scan bounded in the synthetic
  // fixture so the object-stream assertions stay focused and deterministic.
  const uint16_t pot_pointer = PcToSnes(kSyntheticPotTerminatorPc) & 0xFFFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    const int pointer = zelda3::kRoomItemsPointers + room_id * 2;
    rom->mutable_data()[pointer] = pot_pointer & 0xFF;
    rom->mutable_data()[pointer + 1] = (pot_pointer >> 8) & 0xFF;
  }
  rom->mutable_data()[kSyntheticPotTerminatorPc] = 0xFF;
  rom->mutable_data()[kSyntheticPotTerminatorPc + 1] = 0xFF;
}

inline void InitializeDescribeRoomObjectsRom(Rom* rom) {
  InitializeTightObjectRom(rom);

  constexpr int kOtherRoomsObjectDataPc = kObjectDataPc + 0x40;
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomObjectPointer(rom, room_id, kOtherRoomsObjectDataPc);
  }
  WriteEmptyObjectStream(rom, kOtherRoomsObjectDataPc);

  std::vector<uint8_t> stream = {0x00, 0x00};
  const auto append_object = [&stream](const zelda3::RoomObject& object) {
    const auto bytes = object.EncodeObjectToBytes();
    stream.push_back(bytes.b1);
    stream.push_back(bytes.b2);
    stream.push_back(bytes.b3);
  };

  append_object(zelda3::RoomObject(0x031, 1, 2, 6, 0));
  stream.insert(stream.end(), {0xFF, 0xFF});
  append_object(zelda3::RoomObject(0x112, 17, 34, 0, 1));
  stream.insert(stream.end(), {0xFF, 0xFF});
  append_object(zelda3::RoomObject(0xF92, 3, 4, 8, 2));
  // Door records remain part of the room object/door stream, but are reported
  // through the command's existing doors array rather than as tile objects.
  stream.insert(stream.end(), {0xF0, 0xFF, 0x21, 0x04, 0xFF, 0xFF});
  ASSERT_TRUE(rom->WriteVector(kObjectDataPc, std::move(stream)).ok());

  const auto torch = zelda3::EncodeLightableTorchEntry(
      {.px = 10, .py = 11, .draw_layer = 1, .reserved = 0, .lit = false});
  constexpr uint16_t kTorchDataLength = 6;
  rom->mutable_data()[zelda3::kTorchesLengthPointer] = kTorchDataLength & 0xFF;
  rom->mutable_data()[zelda3::kTorchesLengthPointer + 1] =
      (kTorchDataLength >> 8) & 0xFF;
  rom->mutable_data()[zelda3::kTorchData] = 0x00;
  rom->mutable_data()[zelda3::kTorchData + 1] = 0x00;
  rom->mutable_data()[zelda3::kTorchData + 2] = torch.low;
  rom->mutable_data()[zelda3::kTorchData + 3] = torch.high;
  rom->mutable_data()[zelda3::kTorchData + 4] = 0xFF;
  rom->mutable_data()[zelda3::kTorchData + 5] = 0xFF;
  rom->set_dirty(false);
}

// Room 0 gets an ordinary object followed by a stateful small chest (0xF99),
// plus the matching global chest-table record so LoadObjects tags the chest
// object with ObjectOption::Chest.
inline void InitializeStatefulChestObjectRom(Rom* rom) {
  InitializeTightObjectRom(rom);

  constexpr int kOtherRoomsObjectDataPc = kObjectDataPc + 0x40;
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomObjectPointer(rom, room_id, kOtherRoomsObjectDataPc);
  }
  WriteEmptyObjectStream(rom, kOtherRoomsObjectDataPc);

  std::vector<uint8_t> stream = {0x00, 0x00};
  for (const auto& object : {zelda3::RoomObject(0x031, 1, 2, 6, 0),
                             zelda3::RoomObject(0xF99, 3, 4, 6, 0)}) {
    const auto bytes = object.EncodeObjectToBytes();
    stream.push_back(bytes.b1);
    stream.push_back(bytes.b2);
    stream.push_back(bytes.b3);
  }
  stream.insert(stream.end(), {0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF});
  ASSERT_TRUE(rom->WriteVector(kObjectDataPc, std::move(stream)).ok());

  WriteLong(rom, zelda3::kChestsDataPointer1, PcToSnes(kChestTableDataPc));
  rom->mutable_data()[zelda3::kChestsLengthPointer] =
      zelda3::kChestTableRecordSize;
  rom->mutable_data()[zelda3::kChestsLengthPointer + 1] = 0x00;
  rom->mutable_data()[kChestTableDataPc] = 0x00;
  rom->mutable_data()[kChestTableDataPc + 1] = 0x00;
  rom->mutable_data()[kChestTableDataPc + 2] = 0x24;
  rom->set_dirty(false);
}

inline void InitializePairedChestPlacementRom(Rom* rom,
                                              int existing_records = 1) {
  InitializeDoorTypeRom(rom);
  // Keep another room on the selected stream so placement must detach through
  // COW, retaining both the alias and its real door record.
  SetRoomObjectPointer(rom, 2, kObjectDataPc);
  WriteLong(rom, zelda3::kDoorPointers + 2 * 3, PcToSnes(kDoorEntryPc));

  constexpr int kOtherChestObjectPc = kObjectDataPc + 0x40;
  SetRoomObjectPointer(rom, 1, kOtherChestObjectPc);
  const auto encoded =
      zelda3::RoomObject(0xF99, 3, 4, 6, 0).EncodeObjectToBytes();
  ASSERT_TRUE(rom->WriteVector(kOtherChestObjectPc,
                               {0x00, 0x00, encoded.b1, encoded.b2, encoded.b3,
                                0xFF, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF})
                  .ok());
  WriteLong(rom, zelda3::kDoorPointers + 3, PcToSnes(kOtherChestObjectPc + 11));

  WriteLong(rom, zelda3::kChestsDataPointer1, PcToSnes(kChestTableDataPc));
  const int length = existing_records * zelda3::kChestTableRecordSize;
  rom->mutable_data()[zelda3::kChestsLengthPointer] = length & 0xFF;
  rom->mutable_data()[zelda3::kChestsLengthPointer + 1] = (length >> 8) & 0xFF;
  for (int index = 0; index < existing_records; ++index) {
    const int record =
        kChestTableDataPc + index * zelda3::kChestTableRecordSize;
    rom->mutable_data()[record] = static_cast<uint8_t>(index + 1);
    rom->mutable_data()[record + 1] = 0x00;
    rom->mutable_data()[record + 2] = 0x24;
  }
  rom->set_dirty(false);
}

inline void WriteObjectCowManifest(const std::filesystem::path& path,
                                   bool protect_allocation = false,
                                   int protected_pc = -1,
                                   int pointer_count = zelda3::kNumberOfRooms) {
  std::string protected_section;
  if (protect_allocation) {
    protected_section = absl::StrFormat(
        R"json(,
  "protected_regions": {
    "total_hooks": 1,
    "regions": [
      {
        "start": "0x%06X",
        "end": "0x%06X",
        "size": %d,
        "hook_count": 1,
        "module": "ObjectAllocatorGuard"
      }
    ]
  })json",
        PcToSnes(kObjectAllocationPc), PcToSnes(kObjectDataEndPc),
        kObjectDataEndPc - kObjectAllocationPc);
  } else if (protected_pc >= 0) {
    protected_section = absl::StrFormat(
        R"json(,
  "protected_regions": {
    "total_hooks": 1,
    "regions": [
      {
        "start": "0x%06X",
        "end": "0x%06X",
        "size": 1,
        "hook_count": 1,
        "module": "DoorTypeGuard"
      }
    ]
  })json",
        PcToSnes(protected_pc), PcToSnes(protected_pc + 1));
  }
  const std::string json = absl::StrFormat(
      R"json({
  "manifest_version": 3,
  "dungeon_stream_regions": {
    "objects": {
      "pointer_table": "0x%06X",
      "pointer_count": %d,
      "pointer_encoding": "long24",
      "strategy": "copy_on_write",
      "data_regions": [
        {"start": "0x%06X", "end": "0x%06X"}
      ],
      "allocation_regions": [
        {"start": "0x%06X", "end": "0x%06X"}
      ]
    }
  }%s
})json",
      PcToSnes(kObjectPointerTablePc), pointer_count, PcToSnes(kObjectDataPc),
      PcToSnes(kObjectDataEndPc), PcToSnes(kObjectAllocationPc),
      PcToSnes(kObjectDataEndPc), protected_section);
  std::ofstream output(path, std::ios::trunc);
  ASSERT_TRUE(output.is_open());
  output << json;
  ASSERT_TRUE(output.good());
}

inline void WriteOwnershipOnlyManifest(const std::filesystem::path& path,
                                       int protected_pc = -1,
                                       int protected_size = 1) {
  std::string protected_section;
  if (protected_pc >= 0) {
    protected_section = absl::StrFormat(
        R"json(,
  "protected_regions": {
    "total_hooks": 1,
    "regions": [
      {
        "start": "0x%06X",
        "end": "0x%06X",
        "size": %d,
        "hook_count": 1,
        "module": "RoomPropertyGuard"
      }
    ]
  })json",
        PcToSnes(protected_pc), PcToSnes(protected_pc + protected_size),
        protected_size);
  }
  const std::string json = absl::StrFormat(
      R"json({
  "manifest_version": 3%s
})json",
      protected_section);
  std::ofstream output(path, std::ios::trunc);
  ASSERT_TRUE(output.is_open());
  output << json;
  ASSERT_TRUE(output.good());
}

inline std::vector<std::string> DungeonPaletteSetArgs(
    const std::filesystem::path& manifest_path,
    std::string replacement = "0x4321") {
  return {
      "--room=0x00",
      "--index=7",
      "--expect-palette-set=0x40",
      "--expect-palette-index=4",
      "--expect-color=0x1234",
      absl::StrFormat("--color=%s", replacement),
      absl::StrFormat("--manifest=%s", manifest_path.string()),
      "--format=json",
  };
}

inline void WritePotItemManifest(const std::filesystem::path& path,
                                 int protected_pc = -1,
                                 int pointer_count = zelda3::kNumberOfRooms,
                                 int data_start_pc = kPotDataPc) {
  std::string protected_section;
  if (protected_pc >= 0) {
    protected_section = absl::StrFormat(
        R"json(,
  "protected_regions": {
    "total_hooks": 1,
    "regions": [
      {
        "start": "0x%06X",
        "end": "0x%06X",
        "size": 1,
        "hook_count": 1,
        "module": "PotItemGuard"
      }
    ]
  })json",
        PcToSnes(protected_pc), PcToSnes(protected_pc + 1));
  }
  const std::string json = absl::StrFormat(
      R"json({
  "manifest_version": 3,
  "dungeon_stream_regions": {
    "pot_items": {
      "pointer_table": "0x%06X",
      "pointer_count": %d,
      "pointer_encoding": "bank16",
      "pointer_bank": "0x01",
      "strategy": "repack_all",
      "data_regions": [
        {"start": "0x%06X", "end": "0x%06X"}
      ],
      "allocation_regions": [
        {"start": "0x%06X", "end": "0x%06X"}
      ]
    }
  }%s
})json",
      PcToSnes(zelda3::kRoomItemsPointers), pointer_count,
      PcToSnes(data_start_pc), PcToSnes(kPotDataEndPc), PcToSnes(data_start_pc),
      PcToSnes(kPotDataEndPc), protected_section);
  std::ofstream output(path, std::ios::trunc);
  ASSERT_TRUE(output.is_open());
  output << json;
  ASSERT_TRUE(output.good());
}

// Oracle moves pot-item DATA into LoROM bank $5A by rewriting the bank operand
// of RevealPotItem (PC 0xE6C8). The pointer table stays at PC 0xDB69.
constexpr uint8_t kRelocatedPotBank = 0x5A;
constexpr int kRelocatedPotDataPc = 0x2D0000;
constexpr int kRelocatedOtherPotDataPc = 0x2D0040;
constexpr int kRelocatedPotDataEndPc = 0x2D8000;
constexpr int kRelocatedPotItemBytePc = kRelocatedPotDataPc + 2;

inline void SetPotItemBankOperand(Rom* rom, uint8_t bank) {
  rom->mutable_data()[zelda3::kRoomItemsBankOpcode] = 0xA9;
  rom->mutable_data()[zelda3::kRoomItemsBankOperand] = bank;
  rom->mutable_data()[zelda3::kRoomItemsBankOperandHigh] = 0x00;
}

inline void InitializeRelocatedPotItemRom(Rom* rom) {
  InitializeRoomHeaderRom(rom);
  rom->Expand(0x300000);
  SetPotItemBankOperand(rom, kRelocatedPotBank);
  // Both pointer words are bank-relative: $8000 and $8040.
  SetRoomPotItemPointer(rom, 0, kRelocatedPotDataPc);
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomPotItemPointer(rom, room_id, kRelocatedOtherPotDataPc);
  }
  ASSERT_TRUE(rom->WriteVector(kRelocatedPotDataPc,
                               {0x34, 0x12, 0x56, 0x78, 0x56, 0x9A, 0xFF, 0xFF})
                  .ok());
  ASSERT_TRUE(rom->WriteVector(kRelocatedOtherPotDataPc, {0xFF, 0xFF}).ok());
  rom->set_dirty(false);
}

// `region_end_snes` is the half-open end of the data and allocation region.
inline void WriteRelocatedPotItemManifest(
    const std::filesystem::path& path,
    uint32_t region_end_snes = PcToSnes(kRelocatedPotDataEndPc)) {
  const std::string json = absl::StrFormat(
      R"json({
  "manifest_version": 3,
  "dungeon_stream_regions": {
    "pot_items": {
      "pointer_table": "0x%06X",
      "pointer_count": %d,
      "pointer_encoding": "bank16",
      "pointer_bank": "0x%02X",
      "strategy": "repack_all",
      "data_regions": [
        {"start": "0x%06X", "end": "0x%06X"}
      ],
      "allocation_regions": [
        {"start": "0x%06X", "end": "0x%06X"}
      ]
    }
  }
})json",
      PcToSnes(zelda3::kRoomItemsPointers), zelda3::kNumberOfRooms,
      kRelocatedPotBank, PcToSnes(kRelocatedPotDataPc), region_end_snes,
      PcToSnes(kRelocatedPotDataPc), region_end_snes);
  std::ofstream output(path, std::ios::trunc);
  ASSERT_TRUE(output.is_open());
  output << json;
  ASSERT_TRUE(output.good());
}

inline void SetRoomSpritePointer(Rom* rom, int table_pc, int room_id,
                                 int pc_addr) {
  const uint32_t snes = PcToSnes(pc_addr);
  const int ptr_off = table_pc + room_id * 2;
  rom->mutable_data()[ptr_off] = snes & 0xFF;
  rom->mutable_data()[ptr_off + 1] = (snes >> 8) & 0xFF;
}

inline int ReadRoomSpritePointerPc(const Rom& rom, int table_pc, int room_id) {
  const int ptr_off = table_pc + room_id * 2;
  const uint16_t low16 = (rom.data()[ptr_off + 1] << 8) | rom.data()[ptr_off];
  return SnesToPc(0x090000 | low16);
}

inline void WriteSpriteStream(Rom* rom, int pc_addr, uint8_t sort_mode,
                              const std::vector<uint8_t>& payload) {
  std::vector<uint8_t> bytes;
  bytes.reserve(payload.size() + 1);
  bytes.push_back(sort_mode);
  bytes.insert(bytes.end(), payload.begin(), payload.end());
  ASSERT_TRUE(rom->WriteVector(pc_addr, std::move(bytes)).ok());
}

inline std::vector<uint8_t> EncodeSpritePayload(int count,
                                                uint8_t id_base = 0x10) {
  std::vector<uint8_t> payload;
  payload.reserve(count * 3 + 1);
  for (int i = 0; i < count; ++i) {
    payload.push_back(0x0A + (i & 0x07));
    payload.push_back(0x0B + (i & 0x07));
    payload.push_back(id_base + i);
  }
  payload.push_back(0xFF);
  return payload;
}

// B8 has an eight-byte stream, immediately followed by B9. The manifest owns

// OOSR v1 descriptor (320 rooms): the runtime object/door tables also serve
// rooms 0x128..0x13F, which a dev-ROM manifest (296 rooms) does not list.
inline void AddOosrV1Descriptor(Rom* rom, int extra_room_object_pc) {
  auto* bytes = rom->mutable_data();
  const uint32_t d = zelda3::kExpandedRoomMetadataPc;
  std::fill(bytes + d, bytes + d + zelda3::kExpandedRoomMetadataSize, 0);
  std::copy(zelda3::kExpandedRoomMetadataMagic.begin(),
            zelda3::kExpandedRoomMetadataMagic.end(), bytes + d);
  bytes[d + 4] = 0x01;
  bytes[d + 6] = zelda3::kMaxOosrV1DungeonRooms & 0xFF;
  bytes[d + 7] = zelda3::kMaxOosrV1DungeonRooms >> 8;
  WriteLong(rom, d + 0x08, zelda3::kOosrV1SpritePointersSnes);
  WriteLong(rom, d + 0x0C, zelda3::kOosrV1MessageIdsSnes);
  for (int room_id = zelda3::kNumberOfRooms;
       room_id < zelda3::kMaxOosrV1DungeonRooms; ++room_id) {
    SetRoomObjectPointer(rom, room_id, extra_room_object_pc);
  }
  rom->set_dirty(false);
}

}  // namespace yaze::cli::dungeon_edit_test_support

#endif  // YAZE_TEST_UNIT_CLI_DUNGEON_EDIT_COMMANDS_TEST_SUPPORT_H_
