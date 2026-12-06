#include "cli/handlers/game/dungeon_edit_commands.h"
#include "cli/handlers/game/dungeon_collision_commands.h"
#include "cli/handlers/game/dungeon_commands.h"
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
#include "fixtures/lyra/native_directory_fixture.h"
#include "framework/rom_save_fault.h"
#include "rom/lyra_layout_descriptor.h"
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

namespace yaze::cli {
namespace {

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

void ExpectInvalidArgument(const absl::Status& status,
                           const std::string& message_fragment) {
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_THAT(std::string(status.message()), HasSubstr(message_fragment));
}

std::filesystem::path MakeUniqueTempRomPath() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::filesystem::temp_directory_path() /
         ("yaze_dungeon_place_sprite_relocation_" + std::to_string(now) +
          ".sfc");
}

std::vector<std::filesystem::path> FindBackupArtifacts(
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

int CountBackupArtifacts(const std::filesystem::path& rom_path) {
  return static_cast<int>(FindBackupArtifacts(rom_path).size());
}

void CleanupRomArtifacts(const std::filesystem::path& rom_path) {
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

std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(input),
                              std::istreambuf_iterator<char>());
}

void WriteRomFile(const Rom& rom, const std::filesystem::path& path) {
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

RomFailClosedBaseline CaptureRomFailClosedBaseline(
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
nlohmann::json ExpectRomFailedClosed(const std::string& output, const Rom& rom,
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

void WriteLong(Rom* rom, int address, uint32_t value) {
  rom->mutable_data()[address] = value & 0xFF;
  rom->mutable_data()[address + 1] = (value >> 8) & 0xFF;
  rom->mutable_data()[address + 2] = (value >> 16) & 0xFF;
}

void InitializeRoomHeaderRom(Rom* rom) {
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

void InitializeCollisionEditRom(Rom* rom) {
  InitializeRoomHeaderRom(rom);
  rom->Expand(0x200000);
  std::vector<zelda3::Room> rooms;
  rooms.emplace_back(1, rom);
  rooms[0].SetCollisionTile(3, 4, 0xB9);
  ASSERT_TRUE(zelda3::SaveAllCollision(rom, absl::MakeSpan(rooms)).ok());
  rom->set_dirty(false);
}

void InitializeDungeonPaletteRom(Rom* rom) {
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

void SetRoomObjectPointer(Rom* rom, int room_id, int pc_addr);

void InitializeDoorTypeRom(Rom* rom, bool duplicate_coordinate = false) {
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
void InitializeTwoDoorTypeRom(Rom* rom) {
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

void SetRoomPotItemPointer(Rom* rom, int room_id, int pc_addr) {
  const uint16_t pointer = PcToSnes(pc_addr) & 0xFFFFu;
  const int slot = zelda3::kRoomItemsPointers + room_id * 2;
  rom->mutable_data()[slot] = pointer & 0xFF;
  rom->mutable_data()[slot + 1] = (pointer >> 8) & 0xFF;
}

void InitializePotItemRom(Rom* rom) {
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

void SetRoomObjectPointer(Rom* rom, int room_id, int pc_addr) {
  WriteLong(rom, kObjectPointerTablePc + room_id * 3, PcToSnes(pc_addr));
}

int ReadRoomObjectPointerPc(const Rom& rom, int room_id) {
  const int pointer = kObjectPointerTablePc + room_id * 3;
  const uint32_t snes = rom.data()[pointer] |
                        (static_cast<uint32_t>(rom.data()[pointer + 1]) << 8) |
                        (static_cast<uint32_t>(rom.data()[pointer + 2]) << 16);
  return SnesToPc(snes);
}

void WriteEmptyObjectStream(Rom* rom, int pc_addr) {
  const std::vector<uint8_t> stream = {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                       0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
  ASSERT_TRUE(rom->WriteVector(pc_addr, stream).ok());
}

void InitializeTightObjectRom(Rom* rom) {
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

void InitializeDescribeRoomObjectsRom(Rom* rom) {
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
void InitializeStatefulChestObjectRom(Rom* rom) {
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

void InitializePairedChestPlacementRom(Rom* rom, int existing_records = 1) {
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

void WriteObjectCowManifest(const std::filesystem::path& path,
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

void WriteOwnershipOnlyManifest(const std::filesystem::path& path,
                                int protected_pc = -1, int protected_size = 1) {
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

std::vector<std::string> DungeonPaletteSetArgs(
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

void WritePotItemManifest(const std::filesystem::path& path,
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

void SetPotItemBankOperand(Rom* rom, uint8_t bank) {
  rom->mutable_data()[zelda3::kRoomItemsBankOpcode] = 0xA9;
  rom->mutable_data()[zelda3::kRoomItemsBankOperand] = bank;
  rom->mutable_data()[zelda3::kRoomItemsBankOperandHigh] = 0x00;
}

void InitializeRelocatedPotItemRom(Rom* rom) {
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
void WriteRelocatedPotItemManifest(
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

void SetRoomSpritePointer(Rom* rom, int table_pc, int room_id, int pc_addr) {
  const uint32_t snes = PcToSnes(pc_addr);
  const int ptr_off = table_pc + room_id * 2;
  rom->mutable_data()[ptr_off] = snes & 0xFF;
  rom->mutable_data()[ptr_off + 1] = (snes >> 8) & 0xFF;
}

int ReadRoomSpritePointerPc(const Rom& rom, int table_pc, int room_id) {
  const int ptr_off = table_pc + room_id * 2;
  const uint16_t low16 = (rom.data()[ptr_off + 1] << 8) | rom.data()[ptr_off];
  return SnesToPc(0x090000 | low16);
}

void WriteSpriteStream(Rom* rom, int pc_addr, uint8_t sort_mode,
                       const std::vector<uint8_t>& payload) {
  std::vector<uint8_t> bytes;
  bytes.reserve(payload.size() + 1);
  bytes.push_back(sort_mode);
  bytes.insert(bytes.end(), payload.begin(), payload.end());
  ASSERT_TRUE(rom->WriteVector(pc_addr, std::move(bytes)).ok());
}

std::vector<uint8_t> EncodeSpritePayload(int count, uint8_t id_base = 0x10) {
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
// separate free space rather than assuming that any zero-filled ROM is free.
constexpr int kPlacementRoomId = 0xB8;
constexpr int kPlacementNeighborRoomId = 0xB9;
constexpr int kPlacementSpriteTablePc = 0x048000;
constexpr int kPlacementSpriteDataPc = 0x048400;
constexpr int kPlacementSpriteOtherPc = 0x048408;
constexpr int kPlacementSpriteEmptyPc = 0x048420;
constexpr int kPlacementSpriteAllocationPc = 0x048440;
constexpr int kPlacementSpriteEndPc = 0x048480;

class DungeonPlaceSpriteStorageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(rom_.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
    rom_.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
    rom_.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
    for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
      SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc, room_id,
                           kPlacementSpriteEmptyPc);
    }
    SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc, kPlacementRoomId,
                         kPlacementSpriteDataPc);
    SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc,
                         kPlacementNeighborRoomId, kPlacementSpriteOtherPc);
    WriteSpriteStream(&rom_, kPlacementSpriteDataPc, 1, EncodeSpritePayload(2));
    WriteSpriteStream(&rom_, kPlacementSpriteOtherPc, 0, {0xFF});
    WriteSpriteStream(&rom_, kPlacementSpriteEmptyPc, 0, {0xFF});
    PersistFixture();
    WriteManifest();
  }

  void PersistFixture() {
    rom_.set_filename(cleanup_.rom_path.string());
    rom_.set_dirty(false);
    WriteRomFile(rom_, cleanup_.rom_path);
  }

  void WriteManifest(int allocation_size = 0x40, int protected_pc = -1) {
    nlohmann::json manifest = {
        {"manifest_version", 3},
        {"dungeon_stream_regions",
         {{"sprites",
           {{"pointer_table", "0x098000"},
            {"pointer_count", zelda3::kNumberOfRooms},
            {"pointer_encoding", "bank16"},
            {"pointer_bank", "0x09"},
            {"strategy", "copy_on_write"},
            {"data_regions",
             {{{"start", "0x098400"},
               {"end",
                absl::StrFormat("0x%06X", PcToSnes(kPlacementSpriteEndPc))}}}},
            {"allocation_regions",
             {{{"start", "0x098440"},
               {"end", absl::StrFormat("0x%06X",
                                       PcToSnes(kPlacementSpriteAllocationPc +
                                                allocation_size))}}}}}}}}};
    if (protected_pc >= 0) {
      manifest["protected_regions"] = {
          {"total_hooks", 1},
          {"regions",
           {{{"start", absl::StrFormat("0x%06X", PcToSnes(protected_pc))},
             {"end", absl::StrFormat("0x%06X", PcToSnes(protected_pc + 1))},
             {"size", 1},
             {"hook_count", 1},
             {"module", "SpritePlacementGuard"}}}}};
    }
    std::ofstream output(manifest_cleanup_.file_path, std::ios::trunc);
    ASSERT_TRUE(output.is_open());
    output << manifest.dump(2);
    ASSERT_TRUE(output.good());
  }

  std::vector<std::string> Args(int id = 0xA3, int x = 7, int y = 20,
                                int subtype = 2, int layer = 0) const {
    return {"--room=0xB8",
            absl::StrFormat("--id=0x%02X", id),
            absl::StrFormat("--x=%d", x),
            absl::StrFormat("--y=%d", y),
            absl::StrFormat("--subtype=%d", subtype),
            absl::StrFormat("--layer=%d", layer),
            "--manifest=" + manifest_cleanup_.file_path.string(),
            "--format=json"};
  }

  void ExpectUnchanged(const RomFailClosedBaseline& baseline,
                       int backup_count = 0) const {
    EXPECT_EQ(rom_.vector(), baseline.bytes);
    EXPECT_EQ(rom_.size(), baseline.size);
    EXPECT_EQ(rom_.dirty(), baseline.dirty);
    EXPECT_EQ(rom_.filename(), baseline.filename);
    EXPECT_EQ(ReadFile(cleanup_.rom_path), baseline.disk_bytes);
    EXPECT_EQ(CountBackupArtifacts(cleanup_.rom_path), backup_count);
    EXPECT_FALSE(std::filesystem::exists(cleanup_.rom_path.string() + ".tmp"));
  }

  std::vector<uint8_t> ExpectedRelocation(
      const std::vector<uint8_t>& before) const {
    auto expected = before;
    const int pointer = kPlacementSpriteTablePc + kPlacementRoomId * 2;
    const uint32_t snes = PcToSnes(kPlacementSpriteAllocationPc);
    expected[pointer] = snes & 0xFF;
    expected[pointer + 1] = (snes >> 8) & 0xFF;
    const std::vector<uint8_t> stream = {1,    0x0A, 0x0B, 0x10, 0x0B, 0x0C,
                                         0x11, 0x14, 0x47, 0xA3, 0xFF};
    for (size_t i = 0; i < stream.size(); ++i) {
      expected[kPlacementSpriteAllocationPc + i] = stream[i];
    }
    return expected;
  }

  void ExpectRelocationPlan(const nlohmann::json& placement) const {
    EXPECT_EQ(placement.at("preflight_status"), "passed");
    EXPECT_EQ(placement.at("storage_strategy"), "relocate");
    EXPECT_EQ(placement.at("source_data_pc"), "0x048400");
    EXPECT_EQ(placement.at("planned_data_pc"), "0x048440");
    EXPECT_EQ(placement.at("allocator_capability"), "copy_on_write");
    const nlohmann::json expected = {
        {{"begin", "0x048440"}, {"end", "0x04844B"}},
        {{"begin", "0x048170"}, {"end", "0x048172"}}};
    ASSERT_EQ(placement.at("write_ranges").size(), expected.size());
    for (const auto& range : expected) {
      bool found = false;
      for (const auto& actual : placement.at("write_ranges")) {
        found = found || actual == range;
      }
      EXPECT_TRUE(found) << range;
    }
  }

  Rom rom_;
  ScopedRomArtifactsCleanup cleanup_{MakeUniqueTempRomPath()};
  ScopedFileCleanup manifest_cleanup_{cleanup_.rom_path.string() +
                                      ".manifest.json"};
  handlers::DungeonPlaceSpriteCommandHandler handler_;
};

TEST_F(DungeonPlaceSpriteStorageTest,
       FullB8PreviewAndWriteRelocateWithExactDeltaAndReopen) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  auto args = Args();
  std::string preview_output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &preview_output).ok())
      << preview_output;
  const auto preview = nlohmann::json::parse(preview_output);
  ExpectRelocationPlan(preview.at("Place Sprite"));
  EXPECT_EQ(preview.at("Place Sprite").at("mode"), "dry-run");
  ExpectUnchanged(baseline);

  args.push_back("--write");
  std::string write_output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &write_output).ok()) << write_output;
  const auto written = nlohmann::json::parse(write_output);
  ExpectRelocationPlan(written.at("Place Sprite"));
  EXPECT_EQ(written.at("Place Sprite").at("write_status"), "success");
  const auto expected = ExpectedRelocation(baseline.bytes);
  EXPECT_EQ(rom_.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), expected);
  EXPECT_FALSE(rom_.dirty());
  const auto backups = FindBackupArtifacts(cleanup_.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(reopened.vector(), expected);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementRoomId),
            kPlacementSpriteAllocationPc);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementNeighborRoomId),
            kPlacementSpriteOtherPc);
  auto room = zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementRoomId);
  room.LoadSprites();
  ASSERT_EQ(room.GetSprites().size(), 3u);
  const auto& cart = room.GetSprites().back();
  EXPECT_EQ(cart.id(), 0xA3);
  EXPECT_EQ(cart.x(), 7);
  EXPECT_EQ(cart.y(), 20);
  EXPECT_EQ(cart.subtype(), 2);
  EXPECT_EQ(cart.layer(), 0);
  EXPECT_FALSE(cart.IsOverlord());
}

// A native special-overworld image whose B8 sprite stream lives at `data_pc`
// and is bounded by B9's stream at `data_pc + 8`. Bytes are placed directly
// because native layouts refuse generic writes.
std::vector<uint8_t> NativeSpriteRouteImage(int data_pc) {
  test::native_overworld::NativeDirectoryFixture fixture;
  auto& bytes = fixture.bytes;
  const auto point = [&bytes](int room_id, int pc) {
    const uint32_t snes = PcToSnes(pc);
    bytes[kPlacementSpriteTablePc + room_id * 2] = snes & 0xFF;
    bytes[kPlacementSpriteTablePc + room_id * 2 + 1] = (snes >> 8) & 0xFF;
  };
  bytes[zelda3::kRoomsSpritePointer] = 0x00;
  bytes[zelda3::kRoomsSpritePointer + 1] = 0x80;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    point(room_id, kPlacementSpriteEmptyPc);
  }
  point(kPlacementRoomId, data_pc);
  point(kPlacementNeighborRoomId, data_pc + 8);
  const auto payload = EncodeSpritePayload(2);
  bytes[data_pc] = 1;
  std::copy(payload.begin(), payload.end(), bytes.begin() + data_pc + 1);
  for (int pc : {data_pc + 8, kPlacementSpriteEmptyPc}) {
    bytes[pc] = 0;
    bytes[pc + 1] = 0xFF;
  }
  return bytes;
}

class DungeonNativePlaceSpriteStorageTest
    : public DungeonPlaceSpriteStorageTest {
 protected:
  void SetUp() override {
    DungeonPlaceSpriteStorageTest::SetUp();
    ASSERT_TRUE(
        rom_.LoadFromData(NativeSpriteRouteImage(kPlacementSpriteDataPc)).ok());
    ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(rom_.InspectLyraLayout()));
    PersistFixture();
  }

  void ExpectNativeRelocation(const nlohmann::json& placement) const {
    EXPECT_EQ(placement.at("layout"), "native");
    EXPECT_EQ(placement.at("allocator_capability"), "copy_on_write");
    EXPECT_EQ(placement.at("storage_strategy"), "native_copy_on_write");
    EXPECT_EQ(placement.at("source_data_pc"), "0x048400");
    EXPECT_EQ(placement.at("planned_data_pc"), "0x048440");
    EXPECT_EQ(placement.at("planned_stream_bytes"), 11);
    EXPECT_EQ(placement.at("preflight_status"), "passed");
  }
};

TEST_F(DungeonNativePlaceSpriteStorageTest,
       GrowDryRunAndWritePreserveFullStreamsAndReopen) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  auto args = Args();
  std::string output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  ExpectNativeRelocation(nlohmann::json::parse(output).at("Place Sprite"));
  ExpectUnchanged(baseline);

  args.push_back("--write");
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  const auto placement = nlohmann::json::parse(output).at("Place Sprite");
  ExpectNativeRelocation(placement);
  EXPECT_EQ(placement.at("verified_reload"), true);
  const auto expected = ExpectedRelocation(baseline.bytes);
  EXPECT_EQ(rom_.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), expected);
  EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom_.InspectLyraLayout()));
  const auto backups = FindBackupArtifacts(cleanup_.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(reopened.vector(), expected);
  auto room = zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementRoomId);
  room.LoadSprites();
  ASSERT_EQ(room.GetSprites().size(), 3u);
  EXPECT_EQ(room.GetSprites()[0].id(), 0x10);
  EXPECT_EQ(room.GetSprites()[1].id(), 0x11);
  EXPECT_EQ(room.GetSprites()[2].id(), 0xA3);
  EXPECT_EQ(room.GetSprites()[2].x(), 7);
  EXPECT_EQ(room.GetSprites()[2].y(), 20);
  EXPECT_EQ(room.GetSprites()[2].subtype(), 2);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementNeighborRoomId),
            kPlacementSpriteOtherPc);
  EXPECT_EQ(reopened.data()[kPlacementSpriteAllocationPc], 1);
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       SharedAliasRelocationPreservesNeighborAndSortHeader) {
  SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc, kPlacementNeighborRoomId,
                       kPlacementSpriteDataPc);
  PersistFixture();
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  auto args = Args();
  args.push_back("--write");
  std::string output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  ExpectNativeRelocation(nlohmann::json::parse(output).at("Place Sprite"));
  EXPECT_EQ(rom_.vector(), ExpectedRelocation(baseline.bytes));
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementNeighborRoomId),
            kPlacementSpriteDataPc);
  auto neighbor =
      zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementNeighborRoomId);
  neighbor.LoadSprites();
  ASSERT_EQ(neighbor.GetSprites().size(), 2u);
  EXPECT_EQ(neighbor.GetSprites()[0].id(), 0x10);
  EXPECT_EQ(neighbor.GetSprites()[1].id(), 0x11);
  EXPECT_EQ(reopened.data()[kPlacementSpriteDataPc], 1);
  EXPECT_EQ(reopened.data()[kPlacementSpriteAllocationPc], 1);
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       MissingExhaustedAndProtectedOwnershipRefuseBothModes) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (int storage_case = 0; storage_case < 4; ++storage_case) {
    SCOPED_TRACE(storage_case);
    WriteManifest(storage_case == 1 ? 10 : 0x40,
                  storage_case == 2 ? kPlacementSpriteAllocationPc
                  : storage_case == 3
                      ? kPlacementSpriteTablePc + kPlacementRoomId * 2
                      : -1);
    for (const bool write : {false, true}) {
      auto args = Args();
      if (storage_case == 0)
        args.erase(args.end() - 2);  // No --manifest capability.
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler_.Run(args, &rom_, &output);
      EXPECT_EQ(status.code(), storage_case < 2
                                   ? absl::StatusCode::kResourceExhausted
                                   : absl::StatusCode::kPermissionDenied)
          << status;
      const auto result = ExpectRomFailedClosed(output, rom_, baseline);
      EXPECT_EQ(result.at("Place Sprite").at("preflight_status"), "failed");
    }
  }
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       ManifestCannotAllocateOverNativeOverworldStorage) {
  constexpr int kOwnedPc = 0x04C890;
  std::ifstream input(manifest_cleanup_.file_path);
  auto manifest = nlohmann::json::parse(input);
  auto& layout = manifest["dungeon_stream_regions"]["sprites"];
  // Keep the original streams in their own region. Extending that region
  // across $09C298 would hit pointer-source protection before the native fence.
  layout["data_regions"].push_back(
      {{"start", "0x09C890"}, {"end", "0x09C900"}});
  layout["allocation_regions"][0] = {{"start", "0x09C890"},
                                     {"end", "0x09C900"}};
  {
    std::ofstream output(manifest_cleanup_.file_path, std::ios::trunc);
    output << manifest.dump(2);
  }
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (const bool write : {false, true}) {
    auto args = Args();
    if (write)
      args.push_back("--write");
    std::string output;
    const auto status = handler_.Run(args, &rom_, &output);
    ASSERT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("overlaps native overworld storage"));
    const auto result = ExpectRomFailedClosed(output, rom_, baseline);
    EXPECT_EQ(result.at("Place Sprite").at("planned_data_pc"),
              absl::StrFormat("0x%06X", kOwnedPc));
  }
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       FailedDiskSaveRollsBackRelocatedPayloadAndPointer) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  auto args = Args();
  args.push_back("--write");
  std::string output;
  {
    test::ScopedRomStagingFailure fault;
    EXPECT_FALSE(handler_.Run(args, &rom_, &output).ok());
  }
  const auto placement = nlohmann::json::parse(output).at("Place Sprite");
  ExpectNativeRelocation(placement);
  EXPECT_TRUE(placement.contains("save_error"));
  ExpectUnchanged(baseline, 1);
  const auto backups = FindBackupArtifacts(cleanup_.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);
}

TEST_F(DungeonNativePlaceSpriteStorageTest,
       TailRelocatesWithoutManifestWhenVanillaRegionHasSpace) {
  test::native_overworld::NativeDirectoryFixture fixture;
  auto& bytes = fixture.bytes;
  // Move sprite pointer table to $09:D2B2 (pc 0x04D2B2, like Oracle) and
  // streams inside [kSpritesData, kSpritesDataEndExclusive) so tail space at
  // 0x04D8C0..0x04EC9F is inhabited and free of NativeOverworldOwnedRanges.
  bytes[zelda3::kRoomsSpritePointer] = 0xB2;
  bytes[zelda3::kRoomsSpritePointer + 1] = 0xD2;
  constexpr int kTablePc = 0x04D2B2;
  const auto point = [&bytes](int room_id, int pc) {
    const uint32_t snes = PcToSnes(pc);
    bytes[kTablePc + room_id * 2] = snes & 0xFF;
    bytes[kTablePc + room_id * 2 + 1] = (snes >> 8) & 0xFF;
  };
  constexpr int kRoom9aPc = 0x04D8B0;
  constexpr int kNeighborPc = 0x04D8B8;
  constexpr int kEmptyPc = 0x04D8C0;
  for (int r = 0; r < zelda3::kNumberOfRooms; ++r) {
    point(r, kEmptyPc);
  }
  point(0x9A, kRoom9aPc);
  point(0x9B, kNeighborPc);
  const auto p9a = EncodeSpritePayload(2);
  bytes[kRoom9aPc] = 0x01;
  std::copy(p9a.begin(), p9a.end(), bytes.begin() + kRoom9aPc + 1);
  bytes[kNeighborPc] = 0x00;
  bytes[kNeighborPc + 1] = 0xFF;
  bytes[kEmptyPc] = 0x00;
  bytes[kEmptyPc + 1] = 0xFF;

  ASSERT_TRUE(rom_.LoadFromData(bytes).ok());
  PersistFixture();
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);

  handlers::DungeonPlaceSpriteCommandHandler handler;
  const std::vector<std::string> base_args = {
      "--room=0x9A", "--id=0xB8", "--x=16", "--y=10", "--format=json"};
  std::string dry_output;
  ASSERT_TRUE(handler.Run(base_args, &rom_, &dry_output).ok()) << dry_output;
  const auto dry_json = nlohmann::json::parse(dry_output).at("Place Sprite");
  EXPECT_EQ(dry_json.at("layout"), "native");
  EXPECT_EQ(dry_json.at("allocator_capability"), "bank09_tail");
  EXPECT_EQ(dry_json.at("storage_strategy"), "native_relocate");
  EXPECT_EQ(dry_json.at("source_snes_address"), "0x09D8B0");
  EXPECT_EQ(dry_json.at("planned_snes_address"), "0x09D8C2");
  EXPECT_EQ(dry_json.at("planned_stream_bytes"), 11);
  EXPECT_EQ(dry_json.at("bytes_written"), 13);
  EXPECT_EQ(dry_json.at("preflight_status"), "passed");
  ExpectUnchanged(baseline);

  auto write_args = base_args;
  write_args.push_back("--write");
  std::string write_output;
  ASSERT_TRUE(handler.Run(write_args, &rom_, &write_output).ok())
      << write_output;
  const auto write_json =
      nlohmann::json::parse(write_output).at("Place Sprite");
  EXPECT_EQ(write_json.at("storage_strategy"), "native_relocate");
  EXPECT_EQ(write_json.at("planned_snes_address"), "0x09D8C2");
  EXPECT_EQ(write_json.at("verified_reload"), true);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kTablePc, 0x9A), 0x04D8C2);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kTablePc, 0x9B), kNeighborPc);
  auto room9a = zelda3::LoadRoomHeaderFromRom(&reopened, 0x9A);
  room9a.LoadSprites();
  ASSERT_EQ(room9a.GetSprites().size(), 3u);
  EXPECT_EQ(room9a.GetSprites()[2].id(), 0xB8);
  EXPECT_EQ(room9a.GetSprites()[2].x(), 16);
  EXPECT_EQ(room9a.GetSprites()[2].y(), 10);
  EXPECT_EQ(reopened.data()[0x04D8C2], 0x01);  // Preserved sort byte.
  auto room9b = zelda3::LoadRoomHeaderFromRom(&reopened, 0x9B);
  room9b.LoadSprites();
  EXPECT_TRUE(room9b.GetSprites().empty());
}

nlohmann::json RunNativeMove(Rom* rom, int x, int y, bool write,
                             absl::Status* status) {
  handlers::DungeonMoveSpriteCommandHandler handler;
  std::vector<std::string> args = {
      "--room=0xB8", "--index=0", absl::StrFormat("--x=%d", x),
      absl::StrFormat("--y=%d", y), "--format=json"};
  if (write) {
    args.push_back("--write");
  }
  std::string output;
  *status = handler.Run(args, rom, &output);
  return nlohmann::json::parse(output).at("Move Sprite");
}

TEST(DungeonNativeSpriteRouteTest, MoveWritesOnlyRoomStreamAndReverses) {
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromData(NativeSpriteRouteImage(kPlacementSpriteDataPc)).ok());
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();

  // Normal editor Save uses this same exact native room plan. Abandoning its
  // enclosing transaction must restore the caller before the CLI control.
  {
    ScopedRomTransaction transaction(rom);
    auto generic = zelda3::LoadRoomHeaderFromRom(&rom, kPlacementRoomId);
    generic.LoadSprites();
    generic.GetSprites()[0].set_x(12);
    generic.MarkSpritesDirty();
    ASSERT_TRUE(generic.SaveSprites().ok());
    EXPECT_NE(rom.vector(), before);
    EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  }
  EXPECT_EQ(rom.vector(), before);

  absl::Status status;
  auto preview = RunNativeMove(&rom, 12, 9, false, &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(preview.at("layout"), "native");
  EXPECT_EQ(preview.at("storage_strategy"), "native_in_place");
  EXPECT_EQ(preview.at("from_x"), 11);
  EXPECT_EQ(preview.at("from_y"), 10);
  EXPECT_EQ(rom.vector(), before);

  auto moved = RunNativeMove(&rom, 12, 9, true, &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(moved.at("verified_reload"), true);
  ASSERT_NE(rom.vector(), before);
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (rom.vector()[pc] != before[pc]) {
      EXPECT_GT(pc, static_cast<size_t>(kPlacementSpriteDataPc));
      EXPECT_LT(pc, static_cast<size_t>(kPlacementSpriteDataPc + 8));
    }
  }
  EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());

  RunNativeMove(&rom, 11, 10, true, &status);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), before);
}

TEST(DungeonNativeSpriteRouteTest, RefusesNativeOverworldStorage) {
  constexpr int kInsideOriginalSprites = 0x4C890;
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromData(NativeSpriteRouteImage(kInsideOriginalSprites)).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  absl::Status status;
  auto preview = RunNativeMove(&rom, 12, 9, true, &status);
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_EQ(preview.at("preflight_status"), "failed");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  const auto image = rom.vector();
  auto unplanned = image;
  unplanned[kPlacementSpriteEmptyPc + 4] ^= 1;
  const std::array<std::pair<uint32_t, uint32_t>, 1> elsewhere = {
      {{kPlacementSpriteEndPc, kPlacementSpriteEndPc + 1}}};
  EXPECT_EQ(rom.CommitNativeDungeonImage(image, unplanned, elsewhere).code(),
            absl::StatusCode::kPermissionDenied);
  auto owned = image;
  owned[kInsideOriginalSprites] ^= 1;
  const std::array<std::pair<uint32_t, uint32_t>, 1> owned_range = {
      {{kInsideOriginalSprites, kInsideOriginalSprites + 1}}};
  EXPECT_EQ(rom.CommitNativeDungeonImage(image, owned, owned_range).code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(rom.vector(), baseline.bytes);
}

// The native fixture keeps overworld tables at 0x060000, so the native
// object tests use their own stream region.
constexpr int kNativeObjectDataPc = 0x0D0000;
constexpr int kNativeObjectAllocationPc = 0x0D0100;
constexpr int kNativeObjectDataEndPc = 0x0D0200;
constexpr int kNativeSourceStreamPc = kNativeObjectDataPc + 0x40;
constexpr int kNativeDescriptorPc = 0x147000;

void PutLong(std::vector<uint8_t>& bytes, int pc, uint32_t value) {
  bytes[pc] = value & 0xFF;
  bytes[pc + 1] = (value >> 8) & 0xFF;
  bytes[pc + 2] = (value >> 16) & 0xFF;
}

void WriteNativeObjectManifest(const std::filesystem::path& path,
                               int allocation_pc, int allocation_end_pc) {
  std::string extra_region;
  if (allocation_pc >= kNativeObjectDataEndPc ||
      allocation_end_pc <= kNativeObjectDataPc) {
    extra_region =
        absl::StrFormat(R"json(, {"start": "0x%06X", "end": "0x%06X"})json",
                        PcToSnes(allocation_pc), PcToSnes(allocation_end_pc));
  }
  std::ofstream output(path, std::ios::trunc);
  ASSERT_TRUE(output.is_open());
  output << absl::StrFormat(
      R"json({"manifest_version": 3, "dungeon_stream_regions": {"objects": {
  "pointer_table": "0x%06X", "pointer_count": %d,
  "pointer_encoding": "long24", "strategy": "copy_on_write",
  "data_regions": [{"start": "0x%06X", "end": "0x%06X"}%s],
  "allocation_regions": [{"start": "0x%06X", "end": "0x%06X"}]}}})json",
      PcToSnes(kObjectPointerTablePc), zelda3::kNumberOfRooms,
      PcToSnes(kNativeObjectDataPc), PcToSnes(kNativeObjectDataEndPc),
      extra_region, PcToSnes(allocation_pc), PcToSnes(allocation_end_pc));
  ASSERT_TRUE(output.good());
}

// A native special-overworld image with a synthetic object table. Room 0's
// doorless stream has no door marker and 16 bytes of capacity before the
// empty stream every other room shares; its pointers use the $80-$FF mirror.
std::vector<uint8_t> NativeObjectRouteImage(uint16_t capacity = 192) {
  test::native_overworld::NativeDirectoryFixture fixture(capacity);
  auto& bytes = fixture.bytes;
  PutLong(bytes, zelda3::kRoomObjectPointer, PcToSnes(kObjectPointerTablePc));
  PutLong(bytes, kObjectPointerTablePc,
          PcToSnes(kNativeObjectDataPc) | 0x800000);
  PutLong(bytes, zelda3::kDoorPointers,
          PcToSnes(kNativeObjectDataPc + 6) | 0x800000);
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    PutLong(bytes, kObjectPointerTablePc + room_id * 3,
            PcToSnes(kNativeObjectDataPc + 0x10));
    PutLong(bytes, zelda3::kDoorPointers + room_id * 3,
            PcToSnes(kNativeObjectDataPc + 0x18));
  }
  const std::vector<uint8_t> room0 = {kObjectHeaderByte0,
                                      kObjectHeaderByte1,
                                      0xFF,
                                      0xFF,
                                      0xFF,
                                      0xFF,
                                      0xFF,
                                      0xFF};
  const std::vector<uint8_t> empty = {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
  std::copy(room0.begin(), room0.end(), bytes.begin() + kNativeObjectDataPc);
  std::copy(empty.begin(), empty.end(),
            bytes.begin() + kNativeObjectDataPc + 0x10);

  const uint16_t pot_pointer = PcToSnes(kSyntheticPotTerminatorPc) & 0xFFFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    bytes[zelda3::kRoomItemsPointers + room_id * 2] = pot_pointer & 0xFF;
    bytes[zelda3::kRoomItemsPointers + room_id * 2 + 1] = pot_pointer >> 8;
  }
  bytes[kSyntheticPotTerminatorPc] = 0xFF;
  bytes[kSyntheticPotTerminatorPc + 1] = 0xFF;
  bytes[zelda3::kChestsLengthPointer] = 0;
  bytes[zelda3::kChestsLengthPointer + 1] = 0;

  const uint32_t header_snes = PcToSnes(kRoomHeaderDataPc);
  PutLong(bytes, zelda3::kRoomHeaderPointer,
          PcToSnes(kRoomHeaderPointerTablePc));
  bytes[zelda3::kRoomHeaderPointerBank] = (header_snes >> 16) & 0xFF;
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    bytes[kRoomHeaderPointerTablePc + room_id * 2] = header_snes & 0xFF;
    bytes[kRoomHeaderPointerTablePc + room_id * 2 + 1] =
        (header_snes >> 8) & 0xFF;
  }
  std::copy(kRoomHeaderSentinel.begin(), kRoomHeaderSentinel.end(),
            bytes.begin() + kRoomHeaderDataPc);
  test::native_overworld::Reseal(&bytes, fixture.rows);
  return bytes;
}

// The source copy of room 0: one object per list and one door, 21 bytes.
std::vector<uint8_t> NativeObjectSourceImage() {
  auto bytes = NativeObjectRouteImage();
  std::vector<uint8_t> stream = {kObjectHeaderByte0, kObjectHeaderByte1};
  const auto append = [&stream](const zelda3::RoomObject& object) {
    const auto encoded = object.EncodeObjectToBytes();
    stream.insert(stream.end(), {encoded.b1, encoded.b2, encoded.b3});
  };
  append(zelda3::RoomObject(0x031, 1, 2, 6, 0));
  stream.insert(stream.end(), {0xFF, 0xFF});
  append(zelda3::RoomObject(0x112, 17, 34, 0, 1));
  stream.insert(stream.end(), {0xFF, 0xFF});
  append(zelda3::RoomObject(0xF92, 3, 4, 8, 2));
  stream.insert(stream.end(), {0xF0, 0xFF, 0x21, 0x04, 0xFF, 0xFF});
  std::copy(stream.begin(), stream.end(),
            bytes.begin() + kNativeSourceStreamPc);
  PutLong(bytes, kObjectPointerTablePc, PcToSnes(kNativeSourceStreamPc));
  return bytes;
}

absl::Status RunNativeImport(Rom* rom, std::vector<std::string> args,
                             nlohmann::json* result) {
  handlers::DungeonImportRoomObjectsCommandHandler handler;
  args.insert(args.begin(), {"--room=0x00", "--format=json"});
  std::string output;
  const absl::Status status = handler.Run(args, rom, &output);
  const auto parsed = nlohmann::json::parse(output, nullptr, false);
  if (result != nullptr && !parsed.is_discarded() &&
      parsed.contains("Import Room Objects")) {
    *result = parsed.at("Import Room Objects");
  }
  return status;
}

uint32_t ReadImageLong(const std::vector<uint8_t>& bytes, int pc) {
  return bytes[pc] | (bytes[pc + 1] << 8) | (bytes[pc + 2] << 16);
}

// A moved door stream with an explicit auxiliary pointer; no old-PC assumption.
std::vector<uint8_t> NativeDoorTypeImage(uint16_t capacity, int stream_pc) {
  auto image = NativeObjectRouteImage(capacity);
  const std::vector<uint8_t> stream = {kObjectHeaderByte0,
                                       kObjectHeaderByte1,
                                       0xFF,
                                       0xFF,
                                       0xFF,
                                       0xFF,
                                       0xF0,
                                       0xFF,
                                       0x81,
                                       0x18,
                                       0xFF,
                                       0xFF};
  std::copy(stream.begin(), stream.end(), image.begin() + stream_pc);
  PutLong(image, kObjectPointerTablePc, PcToSnes(stream_pc) | 0x800000);
  PutLong(image, zelda3::kDoorPointers, PcToSnes(stream_pc + 8) | 0x800000);
  test::native_overworld::NativeDirectoryFixture fixture(capacity);
  test::native_overworld::Reseal(&image, fixture.rows);
  return image;
}

TEST(DungeonNativeDoorTypeTest, DryRunWriteAndColdReopenBothCapacities) {
  for (const uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    constexpr int stream_pc = kNativeObjectDataPc + 0x80;
    Rom rom;
    ASSERT_TRUE(
        rom.LoadFromData(NativeDoorTypeImage(capacity, stream_pc)).ok());
    const auto before = rom.vector();
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
    WriteNativeObjectManifest(manifest.file_path, kNativeObjectAllocationPc,
                              kNativeObjectDataEndPc);
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    handlers::DungeonSetDoorTypeCommandHandler handler;
    std::vector<std::string> args = {
        "--room=0x00",
        "--x=46",
        "--y=58",
        "--type=0x00",
        "--expect-type=0x18",
        "--manifest=" + manifest.file_path.string(),
        "--format=json"};
    std::string output;
    ASSERT_TRUE(handler.Run(args, &rom, &output).ok()) << output;
    EXPECT_EQ(rom.vector(), before);
    EXPECT_EQ(ReadFile(cleanup.rom_path), before);
    EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
    args.push_back("--write");
    const auto status = handler.Run(args, &rom, &output);
    ASSERT_TRUE(status.ok()) << status << output;
    auto expected = before;
    expected[stream_pc + 9] = 0;
    EXPECT_EQ(rom.vector(), expected);
    EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
    EXPECT_FALSE(rom.dirty());
    EXPECT_THAT(output, HasSubstr("\"verified_reload\": true"));
    const auto backups = FindBackupArtifacts(cleanup.rom_path);
    ASSERT_EQ(backups.size(), 1u);
    EXPECT_EQ(ReadFile(backups.front()), before);
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const auto room = zelda3::LoadRoomFromRom(&reopened, 0);
    ASSERT_EQ(room.GetDoors().size(), 1u);
    EXPECT_EQ(room.GetDoors()[0].GetTileCoords(), std::make_pair(46, 58));
    EXPECT_EQ(room.GetDoors()[0].type, zelda3::DoorType::NormalDoor);
  }
}

TEST(DungeonNativeDoorTypeTest, RefusalsPreserveCallerDiskAndBackups) {
  for (const std::string refusal : {"stale", "type", "alias", "native_span"}) {
    for (const bool write : {false, true}) {
      SCOPED_TRACE(refusal + (write ? " write" : " dry-run"));
      test::native_overworld::NativeDirectoryFixture fixture;
      const int stream_pc = refusal == "native_span"
                                ? fixture.Entry(400).pc_address
                                : kNativeObjectDataPc + 0x80;
      auto image = NativeDoorTypeImage(192, stream_pc);
      if (refusal == "alias") {
        PutLong(image, kObjectPointerTablePc + 3, PcToSnes(stream_pc));
        PutLong(image, zelda3::kDoorPointers + 3, PcToSnes(stream_pc + 8));
      }
      Rom rom;
      ASSERT_TRUE(rom.LoadFromData(image).ok());
      ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
      ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
      WriteNativeObjectManifest(manifest.file_path, stream_pc,
                                stream_pc + 0x40);
      WriteRomFile(rom, cleanup.rom_path);
      rom.set_filename(cleanup.rom_path.string());
      rom.set_dirty(false);
      handlers::DungeonSetDoorTypeCommandHandler handler;
      std::vector<std::string> args = {
          "--room=0x00",
          "--x=46",
          "--y=58",
          refusal == "type" ? "--type=0xFF" : "--type=0x00",
          refusal == "stale" ? "--expect-type=0x00" : "--expect-type=0x18",
          "--manifest=" + manifest.file_path.string(),
          "--format=json"};
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler.Run(args, &rom, &output);
      EXPECT_FALSE(status.ok()) << output;
      if (refusal == "native_span")
        EXPECT_THAT(std::string(status.message()),
                    HasSubstr("native overworld storage"));
      EXPECT_EQ(rom.vector(), image);
      EXPECT_EQ(ReadFile(cleanup.rom_path), image);
      EXPECT_FALSE(rom.dirty());
      EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
    }
  }
}

std::vector<uint8_t> PotRelocationImage(uint16_t capacity,
                                        uint16_t position = 0x1A0C,
                                        uint8_t item = 0x09) {
  std::vector<uint8_t> image;
  if (capacity == 0) {
    Rom legacy;
    InitializePotItemRom(&legacy);
    image = legacy.vector();
  } else {
    image = NativeObjectRouteImage(capacity);
  }
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
    const uint16_t pointer = PcToSnes(room == 0 ? kPotDataPc : kOtherPotDataPc);
    image[zelda3::kRoomItemsPointers + room * 2] = pointer & 0xFF;
    image[zelda3::kRoomItemsPointers + room * 2 + 1] = pointer >> 8;
  }
  const std::vector<uint8_t> rows = {static_cast<uint8_t>(position),
                                     static_cast<uint8_t>(position >> 8),
                                     item,
                                     0x18,
                                     0x1A,
                                     0x0D,
                                     0xFF,
                                     0xFF};
  std::copy(rows.begin(), rows.end(), image.begin() + kPotDataPc);
  image[kOtherPotDataPc] = image[kOtherPotDataPc + 1] = 0xFF;
  return image;
}

TEST(DungeonPotRelocationTest, ValuePositionAndCombinedEditsPreserveExactRows) {
  // Zero denotes legacy storage; native cases cover both materialized counts.
  for (const uint16_t capacity : {0, 160, 192}) {
    for (const auto& [position, destination, item, replacement] :
         std::vector<std::tuple<uint16_t, uint16_t, uint8_t, uint8_t>>{
             {0x1A0C, 0x1A0C, 0x09, 0x0D},     // ordinary item value edit
             {0x1A0C, 0x1414, 0x09, 0x09},     // Arrow position-only relocation
             {0x1A18, 0x1594, 0x0D, 0x0D},     // Full Magic position-only
             {0xBA0D, 0xB415, 0x09, 0x0D}}) {  // retain all control bits
      SCOPED_TRACE(
          absl::StrFormat("%d %04X -> %04X", capacity, position, destination));
      Rom rom;
      ASSERT_TRUE(
          rom.LoadFromData(PotRelocationImage(capacity, position, item)).ok());
      const auto before = rom.vector();
      ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
      ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
      WritePotItemManifest(manifest.file_path);
      WriteRomFile(rom, cleanup.rom_path);
      rom.set_filename(cleanup.rom_path.string());
      rom.set_dirty(false);
      std::vector<std::string> args = {
          "--room=0x00",
          "--index=0",
          absl::StrFormat("--expect-position=0x%04X", position),
          absl::StrFormat("--expect-item=0x%02X", item),
          absl::StrFormat("--item=0x%02X", replacement),
          "--manifest=" + manifest.file_path.string(),
          "--format=json"};
      if (destination != position)
        args.push_back(absl::StrFormat("--new-position=0x%04X", destination));
      handlers::DungeonSetPotItemCommandHandler handler;
      std::string output;
      const auto preview = handler.Run(args, &rom, &output);
      ASSERT_TRUE(preview.ok()) << preview << output;
      EXPECT_EQ(rom.vector(), before);
      EXPECT_EQ(ReadFile(cleanup.rom_path), before);
      EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
      if (capacity != 0) {
        const auto result = nlohmann::json::parse(output).at("Set Pot Item");
        ASSERT_EQ(result.at("write_ranges").size(), 1u);
        EXPECT_EQ(result.at("write_ranges")[0].at("begin"), "0x00E000");
        EXPECT_EQ(result.at("write_ranges")[0].at("end"), "0x00E003");
      }
      args.push_back("--write");
      const auto status = handler.Run(args, &rom, &output);
      ASSERT_TRUE(status.ok()) << status << output;
      auto expected = before;
      expected[kPotDataPc] = destination & 0xFF;
      expected[kPotDataPc + 1] = destination >> 8;
      expected[kPotItemBytePc] = replacement;
      EXPECT_EQ(rom.vector(), expected);
      EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
      const auto backups = FindBackupArtifacts(cleanup.rom_path);
      ASSERT_EQ(backups.size(), 1u);
      EXPECT_EQ(ReadFile(backups.front()), before);
      Rom reopened;
      ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
      zelda3::Room room(0, &reopened);
      room.LoadPotItems();
      ASSERT_EQ(room.GetPotItems().size(), 2u);
      EXPECT_EQ(room.GetPotItems()[0].position, destination);
      EXPECT_EQ(room.GetPotItems()[0].item, replacement);
      EXPECT_EQ(room.GetPotItems()[1].position, 0x1A18);
      EXPECT_EQ(room.GetPotItems()[1].item, 0x0D);
    }
  }
}

TEST(DungeonPotRelocationTest,
     RejectsStaleDuplicateAliasFlagsAndForeignRowBytes) {
  for (const uint16_t capacity : {0, 160, 192}) {
    for (const std::string reason :
         {"position", "item", "duplicate", "masked_duplicate", "alias",
          "protected_low", "protected_high", "flags", "terminator", "no_op",
          "missing_value"}) {
      for (const bool write : {false, true}) {
        SCOPED_TRACE(absl::StrFormat("%d %s %d", capacity, reason, write));
        auto image = PotRelocationImage(capacity);
        if (reason == "alias") {
          image[zelda3::kRoomItemsPointers + 2] =
              image[zelda3::kRoomItemsPointers];
          image[zelda3::kRoomItemsPointers + 3] =
              image[zelda3::kRoomItemsPointers + 1];
        }
        if (reason == "masked_duplicate")
          image[kPotDataPc + 4] |= 0x80;
        Rom rom;
        ASSERT_TRUE(rom.LoadFromData(image).ok());
        ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
        ScopedFileCleanup manifest(cleanup.rom_path.string() +
                                   ".manifest.json");
        WritePotItemManifest(manifest.file_path,
                             reason == "protected_low"    ? kPotDataPc
                             : reason == "protected_high" ? kPotDataPc + 1
                                                          : -1);
        WriteRomFile(rom, cleanup.rom_path);
        rom.set_filename(cleanup.rom_path.string());
        rom.set_dirty(false);
        const std::string destination =
            reason == "duplicate" || reason == "masked_duplicate" ? "0x1A18"
            : reason == "flags"                                   ? "0x3414"
            : reason == "terminator"                              ? "0xFFFF"
            : reason == "no_op"                                   ? "0x1A0C"
                                                                  : "0x1414";
        std::vector<std::string> args = {
            "--room=0x00",
            "--index=0",
            "--item=0x09",
            reason == "position" ? "--expect-position=0x1A0E"
                                 : "--expect-position=0x1A0C",
            reason == "item" ? "--expect-item=0x0D" : "--expect-item=0x09",
            reason == "missing_value" ? "--new-position"
                                      : "--new-position=" + destination,
            "--manifest=" + manifest.file_path.string(),
            "--format=json"};
        if (write)
          args.push_back("--write");
        handlers::DungeonSetPotItemCommandHandler handler;
        std::string output;
        const auto status = handler.Run(args, &rom, &output);
        EXPECT_FALSE(status.ok()) << output;
        EXPECT_EQ(rom.vector(), image);
        EXPECT_EQ(ReadFile(cleanup.rom_path), image);
        EXPECT_FALSE(rom.dirty());
        EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
      }
    }
  }
}

TEST(DungeonPotRelocationTest, NativeOwnedSpanRefusedInDryRunAndWrite) {
  for (const uint16_t capacity : {160, 192}) {
    test::native_overworld::NativeDirectoryFixture fixture(capacity);
    fixture.bytes = PotRelocationImage(capacity);
    // A synthetic directory-owned table over the row, without changing the
    // bank01 pot pointer contract. This grants no production storage ownership.
    fixture.Entry(1).pc_address = kPotDataPc;
    fixture.Entry(1).snes_address = PcToSnes(kPotDataPc);
    fixture.Seal();
    for (const bool write : {false, true}) {
      Rom rom;
      ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
      ASSERT_TRUE(handlers::IsNativeDungeonLayout(rom));
      ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
      ScopedFileCleanup manifest(cleanup.rom_path.string() + ".manifest.json");
      WritePotItemManifest(manifest.file_path);
      WriteRomFile(rom, cleanup.rom_path);
      rom.set_filename(cleanup.rom_path.string());
      rom.set_dirty(false);
      std::vector<std::string> args = {
          "--room=0x00",
          "--index=0",
          "--expect-position=0x1A0C",
          "--expect-item=0x09",
          "--item=0x09",
          "--new-position=0x1414",
          "--manifest=" + manifest.file_path.string(),
          "--format=json"};
      if (write)
        args.push_back("--write");
      handlers::DungeonSetPotItemCommandHandler handler;
      std::string output;
      const auto status = handler.Run(args, &rom, &output);
      EXPECT_THAT(std::string(status.message()),
                  HasSubstr("native overworld storage"));
      EXPECT_FALSE(status.ok());
      EXPECT_EQ(rom.vector(), fixture.bytes);
      EXPECT_EQ(ReadFile(cleanup.rom_path), fixture.bytes);
      EXPECT_TRUE(FindBackupArtifacts(cleanup.rom_path).empty());
    }
  }
}

TEST(DungeonNativeObjectRouteTest, ImportMovesStreamIntoAllocRangeAndReopens) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ASSERT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  test::native_overworld::WriteBytes(source_path, NativeObjectSourceImage());
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);

  // A doorless stream without the door marker re-encodes byte for byte.
  auto generic = zelda3::LoadRoomFromRom(&rom, 0);
  EXPECT_EQ(
      generic.EncodeObjects(),
      std::vector<uint8_t>(baseline.bytes.begin() + kNativeObjectDataPc + 2,
                           baseline.bytes.begin() + kNativeObjectDataPc + 8));
  // The shared editor plan now admits this in-place edit on native layouts.
  // Its caller can still abandon the candidate without changing the ROM.
  {
    ScopedRomTransaction transaction(rom);
    generic.AddTileObject(zelda3::RoomObject(0x031, 1, 2, 6, 0));
    ASSERT_TRUE(generic.SaveObjects().ok());
    EXPECT_NE(rom.vector(), baseline.bytes);
    EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  }
  EXPECT_EQ(rom.vector(), baseline.bytes);

  const std::string source_arg = "--source-rom=" + source_path.string();
  const std::string manifest_arg = "--manifest=" + manifest_path.string();
  const int stream_pc = kNativeObjectAllocationPc + 0x80;
  const std::string alloc_arg =
      absl::StrFormat("--alloc-range=0x%06X-0x%06X", PcToSnes(stream_pc),
                      PcToSnes(kNativeObjectDataEndPc));

  // Without a manifest only an in-place rewrite is possible, and it does not
  // fit in the 16-byte slot.
  nlohmann::json out;
  EXPECT_FALSE(RunNativeImport(&rom, {source_arg, "--write"}, &out).ok());
  EXPECT_EQ(out.value("preflight_status", ""), "failed");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  EXPECT_EQ(RunNativeImport(&rom,
                            {source_arg, manifest_arg,
                             absl::StrFormat("--alloc-range=0x%06X-0x%06X",
                                             PcToSnes(kNativeObjectDataPc),
                                             PcToSnes(kNativeObjectDataEndPc))},
                            nullptr)
                .code(),
            absl::StatusCode::kInvalidArgument);

  const absl::Status dry_run =
      RunNativeImport(&rom, {source_arg, manifest_arg, alloc_arg}, &out);
  ASSERT_TRUE(dry_run.ok()) << dry_run << out.dump();
  EXPECT_EQ(out.at("layout"), "native");
  EXPECT_EQ(out.at("storage_strategy"), "native_copy_on_write");
  EXPECT_EQ(out.at("planned_data_pc"), absl::StrFormat("0x%06X", stream_pc));
  EXPECT_EQ(out.at("stream_matches_source"), true);
  EXPECT_EQ(rom.vector(), baseline.bytes);

  const absl::Status written = RunNativeImport(
      &rom, {source_arg, manifest_arg, alloc_arg, "--write"}, &out);
  ASSERT_TRUE(written.ok()) << written << out.dump();
  EXPECT_EQ(out.at("verified_reload"), true);
  const auto& after = rom.vector();
  for (size_t pc = 0; pc < after.size(); ++pc) {
    if (after[pc] == baseline.bytes[pc])
      continue;
    const bool in_stream = pc >= static_cast<size_t>(stream_pc) &&
                           pc < static_cast<size_t>(stream_pc + 21);
    const bool in_slots =
        (pc >= kObjectPointerTablePc && pc < kObjectPointerTablePc + 3) ||
        (pc >= static_cast<size_t>(zelda3::kDoorPointers) &&
         pc < static_cast<size_t>(zelda3::kDoorPointers + 3));
    EXPECT_TRUE(in_stream || in_slots) << absl::StrFormat("0x%06X", pc);
  }
  const auto source = NativeObjectSourceImage();
  EXPECT_TRUE(std::equal(after.begin() + stream_pc,
                         after.begin() + stream_pc + 21,
                         source.begin() + kNativeSourceStreamPc));
  EXPECT_EQ(ReadImageLong(after, kObjectPointerTablePc),
            PcToSnes(stream_pc) | 0x800000);
  EXPECT_EQ(ReadImageLong(after, zelda3::kDoorPointers),
            PcToSnes(stream_pc + 17) | 0x800000);
  EXPECT_TRUE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());
}

// Room 0 rewritten as a doorless stream with objects in its first list, and
// both runtime pointers aimed at it.
std::vector<uint8_t> NativeRoomWithObjectsImage(
    const std::vector<zelda3::RoomObject>& objects) {
  auto bytes = NativeObjectRouteImage();
  std::vector<uint8_t> stream = {kObjectHeaderByte0, kObjectHeaderByte1};
  for (const auto& object : objects) {
    const auto encoded = object.EncodeObjectToBytes();
    stream.insert(stream.end(), {encoded.b1, encoded.b2, encoded.b3});
  }
  stream.insert(stream.end(), {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
  std::copy(stream.begin(), stream.end(),
            bytes.begin() + kNativeSourceStreamPc);
  PutLong(bytes, kObjectPointerTablePc,
          PcToSnes(kNativeSourceStreamPc) | 0x800000);
  PutLong(bytes, zelda3::kDoorPointers,
          PcToSnes(kNativeSourceStreamPc + stream.size() - 2) | 0x800000);
  return bytes;
}

TEST(DungeonNativeObjectRouteTest, ImportRefusesChestOrderOrKindChange) {
  const zelda3::RoomObject small_a(0xF99, 4, 4, 0, 0);
  const zelda3::RoomObject small_b(0xF99, 10, 4, 0, 0);
  const zelda3::RoomObject big_b(0xFB1, 10, 4, 0, 0);
  const zelda3::RoomObject wall(0x031, 1, 2, 6, 0);
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromData(NativeRoomWithObjectsImage({small_a, small_b})).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);
  const std::vector<std::string> args = {
      "--source-rom=" + source_path.string(),
      "--manifest=" + manifest_path.string(),
      absl::StrFormat("--alloc-range=0x%06X-0x%06X",
                      PcToSnes(kNativeObjectAllocationPc + 0x80),
                      PcToSnes(kNativeObjectDataEndPc))};
  const auto dry_run = [&](const std::vector<zelda3::RoomObject>& source,
                           nlohmann::json* out) {
    test::native_overworld::WriteBytes(source_path,
                                       NativeRoomWithObjectsImage(source));
    return RunNativeImport(&rom, args, out);
  };

  // Control: a new non-chest object, chests unchanged and in order.
  nlohmann::json out;
  const absl::Status control = dry_run({wall, small_a, small_b}, &out);
  ASSERT_TRUE(control.ok()) << control << out.dump();
  EXPECT_EQ(out.at("preflight_status"), "passed");

  // Same chest count in both: reordered, then small to big.
  for (const auto& source :
       {std::vector{small_b, small_a}, std::vector{small_a, big_b}}) {
    out = nlohmann::json();
    const absl::Status status = dry_run(source, &out);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
        << status << out.dump();
    EXPECT_THAT(out.value("preflight_error", ""), HasSubstr("chest"));
    ASSERT_TRUE(out.contains("source_event_slot_objects")) << out.dump();
    ASSERT_TRUE(out.contains("target_event_slot_objects")) << out.dump();
    EXPECT_EQ(out.at("target_event_slot_objects").size(), 2u);
    EXPECT_EQ(out.at("source_event_slot_objects").size(), 2u);
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("id"), "0xF99");
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("tile8_x"), 4);
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("tile8_y"), 4);
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("list"), 0);
    EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("order"), 0);
    EXPECT_THAT(out.value("event_slot_guidance", ""), HasSubstr("ordinary"));
  }
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

// NativeRoomWithObjectsImage plus a global chest table at kChestTableDataPc
// holding rows of (room word, receipt) in order.
std::vector<uint8_t> NativeRoomWithChestsImage(
    const std::vector<zelda3::RoomObject>& objects,
    const std::vector<std::pair<uint16_t, uint8_t>>& rows) {
  auto bytes = NativeRoomWithObjectsImage(objects);
  PutLong(bytes, zelda3::kChestsDataPointer1, PcToSnes(kChestTableDataPc));
  const int length =
      static_cast<int>(rows.size()) * zelda3::kChestTableRecordSize;
  bytes[zelda3::kChestsLengthPointer] = length & 0xFF;
  bytes[zelda3::kChestsLengthPointer + 1] = (length >> 8) & 0xFF;
  for (size_t i = 0; i < rows.size(); ++i) {
    const int record = kChestTableDataPc + static_cast<int>(i) * 3;
    bytes[record] = rows[i].first & 0xFF;
    bytes[record + 1] = rows[i].first >> 8;
    bytes[record + 2] = rows[i].second;
  }
  return bytes;
}

// Loads image as a native ROM backed by a temp file.
struct NativeChestRom {
  explicit NativeChestRom(const std::vector<uint8_t>& image)
      : cleanup(MakeUniqueTempRomPath()) {
    EXPECT_TRUE(rom.LoadFromData(image).ok());
    EXPECT_TRUE(handlers::IsNativeDungeonLayout(rom));
    rom.set_filename(cleanup.rom_path.string());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_dirty(false);
  }
  Rom rom;
  ScopedRomArtifactsCleanup cleanup;
};

std::vector<int> ChangedPcs(const std::vector<uint8_t>& before,
                            const std::vector<uint8_t>& after) {
  std::vector<int> changed;
  for (size_t pc = 0; pc < before.size() && pc < after.size(); ++pc) {
    if (before[pc] != after[pc])
      changed.push_back(static_cast<int>(pc));
  }
  return changed;
}

TEST(DungeonDoctorTest, RefusesUnrecognizedLayoutBeforeReportingCoverage) {
  auto bytes = NativeRoomWithChestsImage({}, {});
  const auto pc = zelda3::kExpandedRoomMetadataPc;
  std::copy(zelda3::kExpandedRoomMetadataMagic.begin(),
            zelda3::kExpandedRoomMetadataMagic.end(), bytes.begin() + pc);
  bytes[pc + 4] = 0xFF;
  bytes[pc + 5] = 0xFF;
  NativeChestRom fixture(bytes);
  DungeonDoctorCommandHandler doctor;
  std::string output;
  const auto status =
      doctor.Run({"--all", "--format=json"}, &fixture.rom, &output);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(std::string(status.message()), HasSubstr("descriptor version"));
  EXPECT_THAT(output, Not(HasSubstr("total_rooms")));
}

// A closed 16x16 rim: 4x4 corners plus 8-tile faces enclose 8x8 Tile8 cells.
// Wall faces 0x001/0x002/0x061/0x062 draw `size` 2-tile repeats (size 4 = 8).
std::vector<zelda3::RoomObject> ClosedWallRimBox() {
  return {
      zelda3::RoomObject(0x100, 8, 8, 0, 0),
      zelda3::RoomObject(0x001, 12, 8, 4, 0),
      zelda3::RoomObject(0x102, 20, 8, 0, 0),
      zelda3::RoomObject(0x062, 20, 12, 4, 0),
      zelda3::RoomObject(0x103, 20, 20, 0, 0),
      zelda3::RoomObject(0x002, 12, 20, 4, 0),
      zelda3::RoomObject(0x101, 8, 20, 0, 0),
      zelda3::RoomObject(0x061, 8, 12, 4, 0),
  };
}

std::vector<nlohmann::json> ParseDoctorFindingObjects(
    const nlohmann::json& report) {
  std::vector<nlohmann::json> out;
  for (const auto& entry : report.at("findings")) {
    out.push_back(entry.is_string()
                      ? nlohmann::json::parse(entry.get<std::string>())
                      : entry);
  }
  return out;
}

bool HasFindingId(const std::vector<nlohmann::json>& findings,
                  const std::string& id) {
  for (const auto& f : findings) {
    if (f.value("id", "") == id) {
      return true;
    }
  }
  return false;
}

TEST(DungeonDoctorTest, FlagsStackedWallFaceRows) {
  const zelda3::RoomObject wall_top(0x001, 10, 8, 3, 0);
  const zelda3::RoomObject wall_stacked(0x001, 10, 12, 3, 0);
  NativeChestRom stacked_horiz(
      NativeRoomWithChestsImage({wall_top, wall_stacked}, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &stacked_horiz.rom, &output)
          .ok())
      << output;
  const auto json = nlohmann::json::parse(output);
  const auto findings = ParseDoctorFindingObjects(json);
  EXPECT_TRUE(HasFindingId(findings, "stacked_wall_face")) << output;
  EXPECT_FALSE(HasFindingId(findings, "closed_wall_rim_no_ceiling_fill"));
  const auto room_entry =
      nlohmann::json::parse(json.at("rooms").at(0).get<std::string>());
  EXPECT_TRUE(room_entry.at("objects_valid").get<bool>());

  // Vertical stacked wall faces (0x061 side-by-side) also trigger.
  const zelda3::RoomObject v_left(0x061, 8, 10, 3, 0);
  const zelda3::RoomObject v_right(0x061, 12, 10, 3, 0);
  NativeChestRom stacked_vert(NativeRoomWithChestsImage({v_left, v_right}, {}));
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &stacked_vert.rom, &output)
          .ok())
      << output;
  EXPECT_TRUE(
      HasFindingId(ParseDoctorFindingObjects(nlohmann::json::parse(output)),
                   "stacked_wall_face"))
      << output;

  // Separated opposite walls and collinear continuations stay clean.
  const zelda3::RoomObject wall_ext(0x001, 18, 8, 3, 0);
  const zelda3::RoomObject wall_south(0x002, 10, 20, 3, 0);
  NativeChestRom valid(
      NativeRoomWithChestsImage({wall_top, wall_ext, wall_south}, {}));
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &valid.rom, &output).ok())
      << output;
  EXPECT_FALSE(
      HasFindingId(ParseDoctorFindingObjects(nlohmann::json::parse(output)),
                   "stacked_wall_face"))
      << output;
}

TEST(DungeonDoctorTest, FlagsClosedWallRimWithoutCeilingOrFloor) {
  NativeChestRom no_fill(NativeRoomWithChestsImage(ClosedWallRimBox(), {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &no_fill.rom, &output).ok())
      << output;
  EXPECT_TRUE(
      HasFindingId(ParseDoctorFindingObjects(nlohmann::json::parse(output)),
                   "closed_wall_rim_no_ceiling_fill"))
      << output;

  // A partial 4x4 ceiling (0x0C0 size=0) leaves 48 of 64 interior cells open.
  auto partial_objects = ClosedWallRimBox();
  partial_objects.emplace_back(0x0C0, 12, 12, 0, 0);
  NativeChestRom partial_fill(NativeRoomWithChestsImage(partial_objects, {}));
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &partial_fill.rom, &output)
          .ok())
      << output;
  EXPECT_TRUE(
      HasFindingId(ParseDoctorFindingObjects(nlohmann::json::parse(output)),
                   "closed_wall_rim_incomplete_ceiling_fill"))
      << output;
}

TEST(DungeonDoctorTest, AllowsClosedWallRimWithCeilingFillOrFloor) {
  // Full 8x8 ceiling fill (0x0C0 size=0x05 -> 2x2 super-squares = 8x8 tiles).
  auto ceiling_objects = ClosedWallRimBox();
  ceiling_objects.emplace_back(0x0C0, 12, 12, 0x05, 0);
  NativeChestRom filled_ceiling(NativeRoomWithChestsImage(ceiling_objects, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &filled_ceiling.rom, &output)
          .ok())
      << output;
  const auto ceiling_findings =
      ParseDoctorFindingObjects(nlohmann::json::parse(output));
  EXPECT_FALSE(
      HasFindingId(ceiling_findings, "closed_wall_rim_no_ceiling_fill"))
      << output;
  EXPECT_FALSE(
      HasFindingId(ceiling_findings, "closed_wall_rim_incomplete_ceiling_fill"))
      << output;
  EXPECT_FALSE(HasFindingId(ceiling_findings, "stacked_wall_face")) << output;

  // Explicit 8x8 floor tile object (0x0C4 Floor 1) inside the rim is valid.
  auto floor_objects = ClosedWallRimBox();
  floor_objects.emplace_back(0x0C4, 12, 12, 0x05, 0);
  NativeChestRom filled_floor(NativeRoomWithChestsImage(floor_objects, {}));
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &filled_floor.rom, &output)
          .ok())
      << output;
  const auto floor_findings =
      ParseDoctorFindingObjects(nlohmann::json::parse(output));
  EXPECT_FALSE(HasFindingId(floor_findings, "closed_wall_rim_no_ceiling_fill"))
      << output;
  EXPECT_FALSE(
      HasFindingId(floor_findings, "closed_wall_rim_incomplete_ceiling_fill"))
      << output;
}

TEST(DungeonDoctorTest, AllowsOpenSplitDividerAndPlayableChamberWithSprites) {
  // Room-spanning horizontal divider wall stays open to exterior room bounds.
  const zelda3::RoomObject split_left(0x002, 0, 16, 15, 0);
  const zelda3::RoomObject split_right(0x002, 32, 16, 15, 0);
  NativeChestRom split_rom(
      NativeRoomWithChestsImage({split_left, split_right}, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &split_rom.rom, &output).ok())
      << output;
  const auto split_findings =
      ParseDoctorFindingObjects(nlohmann::json::parse(output));
  EXPECT_FALSE(HasFindingId(split_findings, "closed_wall_rim_no_ceiling_fill"))
      << output;
  EXPECT_FALSE(HasFindingId(split_findings, "stacked_wall_face")) << output;

  // Closed rim with a sprite inside marks a playable enclosed sub-chamber.
  // The fixture image is inspection-only once loaded, so the sprite pointer
  // table and streams go into the image bytes before the ROM opens.
  auto bytes = NativeRoomWithChestsImage(ClosedWallRimBox(), {});
  bytes[zelda3::kRoomsSpritePointer] = 0x00;
  bytes[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);
  const auto set_sprite_pointer = [&](int room_id, int pc_addr) {
    const uint32_t snes = PcToSnes(pc_addr);
    bytes[table_pc + room_id * 2] = snes & 0xFF;
    bytes[table_pc + room_id * 2 + 1] = (snes >> 8) & 0xFF;
  };
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    set_sprite_pointer(room_id, zelda3::kSpritesData + 0x20);
  }
  set_sprite_pointer(0, zelda3::kSpritesData);
  // Sort byte, then one sprite at 16px (7,7) = Tile8 (14,14), inside the rim.
  const std::vector<uint8_t> room0_sprites = {0x00, 7, 7, 0x10, 0xFF};
  std::copy(room0_sprites.begin(), room0_sprites.end(),
            bytes.begin() + zelda3::kSpritesData);
  bytes[zelda3::kSpritesData + 0x20] = 0x00;
  bytes[zelda3::kSpritesData + 0x21] = 0xFF;
  NativeChestRom sprite_rom(bytes);
  output.clear();
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &sprite_rom.rom, &output).ok())
      << output;
  const auto sprite_json = nlohmann::json::parse(output);
  EXPECT_EQ(sprite_json.at("total_sprites").get<int>(), 1) << output;
  EXPECT_FALSE(HasFindingId(ParseDoctorFindingObjects(sprite_json),
                            "closed_wall_rim_no_ceiling_fill"))
      << output;
}

std::vector<nlohmann::json> RunDoctorFindings(
    const std::vector<zelda3::RoomObject>& objects) {
  NativeChestRom fixture(NativeRoomWithChestsImage(objects, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  EXPECT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &fixture.rom, &output).ok())
      << output;
  return ParseDoctorFindingObjects(nlohmann::json::parse(output));
}

// A wall return hanging from a north wall between two doors (Oracle D4 room
// 0x46, accepted revision): concave joins at the outer wall, side faces,
// convex corners, a bottom run, and a 0x0C0 ceiling filling the interior.
std::vector<zelda3::RoomObject> CeilingFilledWallReturn() {
  return {
      zelda3::RoomObject(0x001, 6, 36, 0, 0),   // outer wall, 52 tiles
      zelda3::RoomObject(0x102, 22, 36, 0, 0),  // concave NW join
      zelda3::RoomObject(0x100, 34, 36, 0, 0),  // concave NE join
      zelda3::RoomObject(0x0C0, 26, 36, 5, 0),  // 8x8 ceiling fill
      zelda3::RoomObject(0x062, 22, 40, 2, 0),  // west face
      zelda3::RoomObject(0x061, 34, 40, 2, 0),  // east face
      zelda3::RoomObject(0x106, 22, 44, 0, 0),  // convex SW
      zelda3::RoomObject(0x104, 34, 44, 0, 0),  // convex SE
      zelda3::RoomObject(0x001, 26, 44, 4, 0),  // bottom run
  };
}

TEST(DungeonDoctorTest, ListsWallLintRulesInJson) {
  NativeChestRom fixture(NativeRoomWithChestsImage({}, {}));
  DungeonDoctorCommandHandler doctor;
  std::string output;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &fixture.rom, &output).ok())
      << output;
  const auto json = nlohmann::json::parse(output);
  ASSERT_TRUE(json.contains("wall_lint_rules")) << output;
  std::vector<std::string> rules;
  for (const auto& rule : json.at("wall_lint_rules")) {
    rules.push_back(rule.get<std::string>());
  }
  EXPECT_THAT(rules, ::testing::Contains("stacked_wall_face"));
  EXPECT_THAT(rules, ::testing::Contains("wall_corner_missing_arm"));
}

TEST(DungeonDoctorTest, AcceptsCeilingFilledWallReturn) {
  const auto findings = RunDoctorFindings(CeilingFilledWallReturn());
  EXPECT_FALSE(HasFindingId(findings, "stacked_wall_face"));
  EXPECT_FALSE(HasFindingId(findings, "wall_corner_missing_arm"));
  EXPECT_FALSE(HasFindingId(findings, "closed_wall_rim_no_ceiling_fill"));
  EXPECT_FALSE(
      HasFindingId(findings, "closed_wall_rim_incomplete_ceiling_fill"));
}

TEST(DungeonDoctorTest, FlagsWallReturnFilledWithStackedFaces) {
  // The rejected revision filled the same return with two extra 0x001 rows
  // instead of a ceiling ("it needs ceiling tiles not repeated walls").
  auto objects = CeilingFilledWallReturn();
  objects.erase(objects.begin() + 3);  // drop the 0x0C0 fill
  objects.emplace_back(0x001, 26, 38, 4, 0);
  objects.emplace_back(0x001, 26, 41, 4, 0);
  const auto findings = RunDoctorFindings(objects);
  EXPECT_TRUE(HasFindingId(findings, "stacked_wall_face"));
  EXPECT_FALSE(HasFindingId(findings, "wall_corner_missing_arm"));
}

TEST(DungeonDoctorTest, FlagsWallCornerWithoutJoiningRuns) {
  // A convex SW corner alone on the floor joins nothing on its N or E side.
  const auto lone =
      RunDoctorFindings({zelda3::RoomObject(0x106, 30, 30, 0, 0)});
  ASSERT_TRUE(HasFindingId(lone, "wall_corner_missing_arm"));
  for (const auto& f : lone) {
    if (f.value("id", "") == "wall_corner_missing_arm") {
      EXPECT_THAT(f.value("message", ""), HasSubstr("0x106 at (30,30)"));
      EXPECT_THAT(f.value("message", ""), HasSubstr("its NE side"));
    }
  }

  // With only the west face above it, the east arm is still missing.
  const auto half = RunDoctorFindings({
      zelda3::RoomObject(0x062, 30, 26, 2, 0),
      zelda3::RoomObject(0x106, 30, 30, 0, 0),
  });
  ASSERT_TRUE(HasFindingId(half, "wall_corner_missing_arm"));
  for (const auto& f : half) {
    if (f.value("id", "") == "wall_corner_missing_arm") {
      EXPECT_THAT(f.value("message", ""), HasSubstr("its E side"));
    }
  }

  // A stair closes an arm just as a wall run does.
  const auto stair_join = RunDoctorFindings({
      zelda3::RoomObject(0x062, 30, 26, 2, 0),
      zelda3::RoomObject(0x106, 30, 30, 0, 0),
      zelda3::RoomObject(0x131, 34, 30, 0, 0),
  });
  EXPECT_FALSE(HasFindingId(stair_join, "wall_corner_missing_arm"));

  // An arm that runs off the room edge needs no join: convex SE 0x104 at the
  // top edge, with its west arm joined by a north-side run.
  const auto edge = RunDoctorFindings({
      zelda3::RoomObject(0x001, 52, 0, 4, 0),
      zelda3::RoomObject(0x104, 60, 0, 0, 0),
  });
  EXPECT_FALSE(HasFindingId(edge, "wall_corner_missing_arm"));
}

TEST(DungeonNativeChestTest, SetChestItemWritesOnlyTheReceiptByte) {
  const zelda3::RoomObject chest(0xF99, 4, 4, 0, 0);
  NativeChestRom fixture(NativeRoomWithChestsImage({chest}, {{0x0000, 0x24}}));
  const auto image = fixture.rom.vector();

  handlers::DungeonSetChestItemCommandHandler handler;
  std::string output;
  // A stale guard refuses without touching the ROM.
  EXPECT_EQ(handler
                .Run({"--room=0x00", "--index=0", "--item=0x12",
                      "--expect-item=0x33", "--write", "--format=json"},
                     &fixture.rom, &output)
                .code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(fixture.rom.vector(), image);

  output.clear();
  const absl::Status dry =
      handler.Run({"--room=0x00", "--index=0", "--item=0x12",
                   "--expect-item=0x24", "--format=json"},
                  &fixture.rom, &output);
  ASSERT_TRUE(dry.ok()) << dry << output;
  EXPECT_EQ(fixture.rom.vector(), image);

  output.clear();
  const absl::Status written =
      handler.Run({"--room=0x00", "--index=0", "--item=0x12",
                   "--expect-item=0x24", "--write", "--format=json"},
                  &fixture.rom, &output);
  ASSERT_TRUE(written.ok()) << written << output;
  EXPECT_EQ(ChangedPcs(image, fixture.rom.vector()),
            std::vector<int>{kChestTableDataPc + 2});
  EXPECT_EQ(fixture.rom.vector()[kChestTableDataPc + 2], 0x12);
  EXPECT_EQ(ReadFile(fixture.cleanup.rom_path), fixture.rom.vector());
  const auto reopened = zelda3::LoadRoomFromRom(&fixture.rom, 0);
  ASSERT_EQ(reopened.GetChests().size(), 1u);
  EXPECT_EQ(reopened.GetChests()[0].id, 0x12);

  EXPECT_EQ(
      handler
          .Run({"--room=0x00", "--index=1", "--item=0x12", "--format=json"},
               &fixture.rom, &output)
          .code(),
      absl::StatusCode::kOutOfRange);
}

TEST(DungeonNativeChestTest, PruneDropsRecordsNoChestCanOpen) {
  const zelda3::RoomObject chest(0xF99, 4, 4, 0, 0);
  // Room 0 has one chest object but two records; room 1 has no chest object.
  NativeChestRom fixture(NativeRoomWithChestsImage(
      {chest}, {{0x0000, 0x24}, {0x0001, 0x30}, {0x0000, 0x25}}));
  const auto image = fixture.rom.vector();

  handlers::DungeonPruneChestRowsCommandHandler handler;
  std::string output;
  EXPECT_EQ(handler.Run({"--format=json"}, &fixture.rom, &output).code(),
            absl::StatusCode::kInvalidArgument);

  output.clear();
  const absl::Status dry =
      handler.Run({"--all", "--format=json"}, &fixture.rom, &output);
  ASSERT_TRUE(dry.ok()) << dry << output;
  auto json = nlohmann::json::parse(output).at("Prune Chest Rows");
  EXPECT_EQ(json.at("rooms_changed"), 2);
  EXPECT_EQ(json.at("records_pruned"), 2);
  EXPECT_EQ(fixture.rom.vector(), image);

  // The doctor reports both rooms before the prune.
  {
    yaze::cli::DungeonDoctorCommandHandler doctor;
    std::string report;
    ASSERT_TRUE(
        doctor.Run({"--room=0", "--format=json"}, &fixture.rom, &report).ok())
        << report;
    EXPECT_THAT(report, HasSubstr("chest_orphan_rows"));
  }

  output.clear();
  const absl::Status written =
      handler.Run({"--all", "--write", "--format=json"}, &fixture.rom, &output);
  ASSERT_TRUE(written.ok()) << written << output;
  const auto& after = fixture.rom.vector();
  EXPECT_EQ(after[zelda3::kChestsLengthPointer], 3);
  EXPECT_EQ(after[zelda3::kChestsLengthPointer + 1], 0);
  EXPECT_EQ(after[kChestTableDataPc], 0x00);
  EXPECT_EQ(after[kChestTableDataPc + 2], 0x24);
  for (const int pc : ChangedPcs(image, after)) {
    const bool in_table =
        pc >= kChestTableDataPc &&
        pc < kChestTableDataPc + zelda3::kChestTableCapacityBytes;
    const bool in_length = pc >= zelda3::kChestsLengthPointer &&
                           pc < zelda3::kChestsLengthPointer + 2;
    EXPECT_TRUE(in_table || in_length) << absl::StrFormat("0x%06X", pc);
  }
  EXPECT_EQ(ReadFile(fixture.cleanup.rom_path), after);
  EXPECT_EQ(zelda3::LoadRoomFromRom(&fixture.rom, 1).GetChests().size(), 0u);

  yaze::cli::DungeonDoctorCommandHandler doctor;
  std::string report;
  ASSERT_TRUE(
      doctor.Run({"--room=0", "--format=json"}, &fixture.rom, &report).ok());
  EXPECT_THAT(report, Not(HasSubstr("chest_orphan_rows")));
}

TEST(DungeonNativeChestTest, RemoveChestObjectDropsOnlyItsRecord) {
  const zelda3::RoomObject chest_a(0xF99, 4, 4, 0, 0);
  const zelda3::RoomObject chest_b(0xF99, 10, 4, 0, 0);
  NativeChestRom fixture(NativeRoomWithChestsImage(
      {chest_a, chest_b}, {{0x0000, 0x24}, {0x0000, 0x25}}));

  const auto room = zelda3::LoadRoomFromRom(&fixture.rom, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 2u);
  const auto& target = room.GetTileObjects()[0];
  // The fixture stream has no measured capacity, so the rewrite relocates
  // into manifest-owned space.
  const std::filesystem::path manifest_path =
      fixture.cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);
  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status written = handler.Run(
      {"--room=0x00", "--index=0", "--manifest=" + manifest_path.string(),
       absl::StrFormat("--alloc-range=0x%06X-0x%06X",
                       PcToSnes(kNativeObjectAllocationPc + 0x80),
                       PcToSnes(kNativeObjectDataEndPc)),
       absl::StrFormat("--expect-id=0x%03X", target.id_),
       absl::StrFormat("--expect-x=%d", target.x()),
       absl::StrFormat("--expect-y=%d", target.y()),
       absl::StrFormat("--expect-size=%d", target.size_),
       absl::StrFormat("--expect-layer=%d", target.GetLayerValue()), "--write",
       "--format=json"},
      &fixture.rom, &output);
  ASSERT_TRUE(written.ok()) << written << output;
  const auto reopened = zelda3::LoadRoomFromRom(&fixture.rom, 0);
  ASSERT_EQ(reopened.GetTileObjects().size(), 1u);
  EXPECT_EQ(reopened.GetTileObjects()[0].x(), 10);
  ASSERT_EQ(reopened.GetChests().size(), 1u);
  EXPECT_EQ(reopened.GetChests()[0].id, 0x25);
  EXPECT_EQ(ReadFile(fixture.cleanup.rom_path), fixture.rom.vector());
}

TEST(DungeonNativeObjectRouteTest, ImportRefusesBigKeyLockEventSlotChange) {
  const zelda3::RoomObject small_a(0xF99, 4, 4, 0, 0);
  const zelda3::RoomObject small_b(0xF99, 10, 4, 0, 0);
  const zelda3::RoomObject lock(0xF98, 16, 4, 0, 0);
  Rom rom;
  ASSERT_TRUE(
      rom.LoadFromData(NativeRoomWithObjectsImage({small_a, small_b})).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);
  const std::vector<std::string> args = {
      "--source-rom=" + source_path.string(),
      "--manifest=" + manifest_path.string(),
      absl::StrFormat("--alloc-range=0x%06X-0x%06X",
                      PcToSnes(kNativeObjectAllocationPc + 0x80),
                      PcToSnes(kNativeObjectDataEndPc))};

  // The chests keep their order, but a lock before them takes event slot 0,
  // so each chest-table row would pair with the next slot.
  test::native_overworld::WriteBytes(
      source_path, NativeRoomWithObjectsImage({lock, small_a, small_b}));
  nlohmann::json out;
  const absl::Status status = RunNativeImport(&rom, args, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
      << status << out.dump();
  EXPECT_THAT(out.value("preflight_error", ""), HasSubstr("big-key lock"));
  ASSERT_TRUE(out.contains("source_event_slot_objects")) << out.dump();
  ASSERT_TRUE(out.contains("target_event_slot_objects")) << out.dump();
  EXPECT_EQ(out.at("source_event_slot_objects").size(), 3u);
  EXPECT_EQ(out.at("target_event_slot_objects").size(), 2u);
  EXPECT_EQ(out.at("source_event_slot_objects").at(0).at("id"), "0xF98");
  EXPECT_EQ(out.at("source_event_slot_objects").at(0).at("kind"),
            "big_key_lock");
  EXPECT_EQ(out.at("source_event_slot_objects").at(0).at("tile8_x"), 16);
  EXPECT_EQ(out.at("source_event_slot_objects").at(0).at("order"), 0);
  EXPECT_EQ(out.at("target_event_slot_objects").at(0).at("kind"), "chest");
  EXPECT_THAT(out.value("event_slot_guidance", ""),
              HasSubstr("dungeon-place-object"));
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonNativeObjectRouteTest, ReopenCheckRefusesWrongDoorPointer) {
  // Room 0's door list starts 17 bytes into the source stream.
  auto image = NativeObjectSourceImage();
  const int door_list_pc = kNativeSourceStreamPc + 17;
  PutLong(image, zelda3::kDoorPointers, PcToSnes(door_list_pc) | 0x800000);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  const zelda3::Room expected = zelda3::LoadRoomFromRom(&rom, 0);
  ASSERT_EQ(expected.GetDoors().size(), 1u);
  const absl::Status good =
      handlers::CheckReopenedRoomObjects(image, 0, expected);
  EXPECT_TRUE(good.ok()) << good;

  // Off by one door entry, and still at the previous stream.
  for (const int wrong_pc : {door_list_pc - 2, kNativeObjectDataPc + 6}) {
    auto wrong = image;
    PutLong(wrong, zelda3::kDoorPointers, PcToSnes(wrong_pc) | 0x800000);
    const absl::Status status =
        handlers::CheckReopenedRoomObjects(wrong, 0, expected);
    EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
        << absl::StrFormat("0x%06X: ", wrong_pc) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("Door pointer"));
  }
}

TEST(DungeonNativeObjectRouteTest, ImportKeepsDoorSlotMirrorBit) {
  // Object slot in the $80 mirror, door slot not: a move keeps each as found.
  auto image = NativeObjectRouteImage();
  PutLong(image, zelda3::kDoorPointers, PcToSnes(kNativeObjectDataPc + 6));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  test::native_overworld::WriteBytes(source_path, NativeObjectSourceImage());
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeObjectAllocationPc,
                            kNativeObjectDataEndPc);
  const int stream_pc = kNativeObjectAllocationPc + 0x80;

  nlohmann::json out;
  const absl::Status written = RunNativeImport(
      &rom,
      {"--source-rom=" + source_path.string(),
       "--manifest=" + manifest_path.string(),
       absl::StrFormat("--alloc-range=0x%06X-0x%06X", PcToSnes(stream_pc),
                       PcToSnes(kNativeObjectDataEndPc)),
       "--write"},
      &out);
  ASSERT_TRUE(written.ok()) << written << out.dump();
  EXPECT_EQ(ReadImageLong(rom.vector(), kObjectPointerTablePc),
            PcToSnes(stream_pc) | 0x800000);
  EXPECT_EQ(ReadImageLong(rom.vector(), zelda3::kDoorPointers),
            PcToSnes(stream_pc + 17));
}

TEST(DungeonNativeObjectRouteTest, DryRunRefusesUnplannedChangedByte) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  const auto baseline = rom.vector();
  auto candidate = baseline;
  const uint32_t planned = kNativeObjectAllocationPc + 0x80;
  candidate[planned] ^= 0xFF;
  candidate[planned + 0x10] ^= 0xFF;
  resources::OutputFormatter formatter(
      resources::OutputFormatter::Format::kJson);
  bool checked = false;
  const absl::Status status = handlers::CommitNativeDungeonCandidate(
      &rom, baseline, candidate, {{planned, planned + 8}}, nullptr,
      /*do_write=*/false, formatter, [&checked](const std::vector<uint8_t>&) {
        checked = true;
        return absl::OkStatus();
      });
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("unplanned byte"));
  EXPECT_FALSE(checked);
  EXPECT_EQ(rom.vector(), baseline);
}

TEST(DungeonNativeObjectRouteTest, RefusesAllocationOverNativeStorage) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  test::native_overworld::WriteBytes(source_path, NativeObjectSourceImage());
  // A wrong manifest that lets the allocator use the native descriptor.
  const std::filesystem::path manifest_path =
      cleanup.rom_path.string() + ".manifest.json";
  ScopedFileCleanup manifest_cleanup(manifest_path);
  WriteNativeObjectManifest(manifest_path, kNativeDescriptorPc,
                            kNativeDescriptorPc + 0x400);

  nlohmann::json out;
  const absl::Status status =
      RunNativeImport(&rom,
                      {"--source-rom=" + source_path.string(),
                       "--manifest=" + manifest_path.string(), "--write"},
                      &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied) << status;
  EXPECT_EQ(out.at("planned_data_pc"),
            absl::StrFormat("0x%06X", kNativeDescriptorPc));
  EXPECT_EQ(out.at("preflight_status"), "failed");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest, SetRoomPropertyExplicitDryRunPreservesRom) {
  for (const bool native : {false, true}) {
    SCOPED_TRACE(native ? "native layout" : "legacy layout");
    Rom rom;
    if (native) {
      ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
    } else {
      InitializeRoomHeaderRom(&rom);
    }
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    rom.set_filename(cleanup.rom_path.string());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_dirty(true);
    const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
    const std::array<std::pair<const char*, const char*>, 2> cases = {
        {{"tag1", "--dry-run"}, {"floor1", "--dry-run=true"}}};
    for (const auto& [property, preview_flag] : cases) {
      SCOPED_TRACE(property);
      handlers::DungeonSetRoomPropertyCommandHandler handler;
      std::string output;
      const auto status =
          handler.Run({"--room=0x00", std::string("--property=") + property,
                       "--value=2", preview_flag, "--format=json"},
                      &rom, &output);
      ASSERT_TRUE(status.ok()) << status << output;
      const auto report = ExpectRomFailedClosed(output, rom, baseline);
      const auto& result = report.at("Dungeon Room Property Set");
      EXPECT_EQ(result.at("mode"), "dry-run");
      EXPECT_EQ(result.at("preflight_status"), "passed");
      EXPECT_EQ(result.at("save_status"), "dry-run-skipped");
    }
  }
}

TEST(DungeonNativeObjectRouteTest, RoomPropertyChangesOneHeaderByte) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();

  const auto set_tag1 = [&rom](const std::string& value) {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--property=tag1", "--value=" + value, "--format=json"},
        &rom, &output);
    EXPECT_TRUE(status.ok()) << status << output;
    return nlohmann::json::parse(output).at("Dungeon Room Property Set");
  };
  const auto out = set_tag1("0x32");
  EXPECT_EQ(out.at("layout"), "native");
  EXPECT_EQ(out.at("verified_reload"), true);
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (pc == static_cast<size_t>(kRoomHeaderDataPc + 5)) {
      EXPECT_EQ(rom.vector()[pc], 0x32);
    } else {
      EXPECT_EQ(rom.vector()[pc], before[pc]) << absl::StrFormat("0x%06X", pc);
    }
  }
  EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());
  set_tag1(absl::StrFormat("0x%02X", kRoomHeaderSentinel[5]));
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonNativeObjectRouteTest, RoomStairPropertiesChangeOneHeaderByte) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();

  const auto set_prop = [&rom](const std::string& property,
                               const std::string& value) {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--property=" + property,
                     "--value=" + value, "--format=json"},
                    &rom, &output);
    return std::make_pair(status, output);
  };

  // Header bytes 10-13 are the stair1..stair4 destination rooms; accept both
  // the short names and the dungeon-room-header field names.
  for (int slot = 0; slot < 4; ++slot) {
    for (const char* suffix : {"", "_room"}) {
      const std::string property =
          absl::StrFormat("stair%d%s", slot + 1, suffix);
      SCOPED_TRACE(property);
      const size_t field_pc =
          static_cast<size_t>(kRoomHeaderDataPc + 10 + slot);
      const uint8_t original = kRoomHeaderSentinel[10 + slot];
      const uint8_t edited = static_cast<uint8_t>(original ^ 0x5A);
      auto [status, output] =
          set_prop(property, absl::StrFormat("0x%02X", edited));
      ASSERT_TRUE(status.ok()) << status << output;
      const auto out =
          nlohmann::json::parse(output).at("Dungeon Room Property Set");
      EXPECT_EQ(out.at("layout"), "native");
      EXPECT_EQ(out.at("verified_reload"), true);
      EXPECT_EQ(out.at("changed_bytes"), 1);
      for (size_t pc = 0; pc < before.size(); ++pc) {
        if (pc == field_pc) {
          EXPECT_EQ(rom.vector()[pc], edited);
        } else {
          EXPECT_EQ(rom.vector()[pc], before[pc])
              << absl::StrFormat("0x%06X", pc);
        }
      }
      EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());
      EXPECT_EQ(zelda3::LoadRoomFromRom(&rom, 0).staircase_room(slot), edited);

      auto [restore_status, restore_output] =
          set_prop(property, absl::StrFormat("0x%02X", original));
      ASSERT_TRUE(restore_status.ok()) << restore_status << restore_output;
      EXPECT_EQ(rom.vector(), before);
    }
  }

  auto [bad_status, bad_output] = set_prop("stair2", "0x100");
  EXPECT_EQ(bad_status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonNativeObjectRouteTest, RoomDarkPropertyFlipsOnlyHeaderBit0) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto before = rom.vector();
  ASSERT_EQ(kRoomHeaderSentinel[0] & 0x01, 0x01);  // sentinel room is dark

  const auto set_dark = [&rom](const std::string& value) {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--property=dark", "--value=" + value, "--format=json"},
        &rom, &output);
    return std::make_pair(status, output);
  };

  auto [lit_status, lit_output] = set_dark("0");
  ASSERT_TRUE(lit_status.ok()) << lit_status << lit_output;
  EXPECT_EQ(nlohmann::json::parse(lit_output)
                .at("Dungeon Room Property Set")
                .at("verified_reload"),
            true);
  const size_t byte0_pc = static_cast<size_t>(kRoomHeaderDataPc);
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (pc == byte0_pc) {
      EXPECT_EQ(rom.vector()[pc], kRoomHeaderSentinel[0] & 0xFE);
    } else {
      EXPECT_EQ(rom.vector()[pc], before[pc]) << absl::StrFormat("0x%06X", pc);
    }
  }
  EXPECT_EQ(ReadFile(cleanup.rom_path), rom.vector());

  auto [dark_status, dark_output] = set_dark("1");
  ASSERT_TRUE(dark_status.ok()) << dark_status << dark_output;
  EXPECT_EQ(rom.vector(), before);

  const auto lit_again = rom.vector();
  auto [bad_status, bad_output] = set_dark("2");
  EXPECT_EQ(bad_status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(rom.vector(), lit_again);
}

TEST(DungeonNativeObjectRouteTest, RoomFloorEditChecksDoorPointer) {
  const auto set_floor1 = [](Rom* rom, nlohmann::json* out) {
    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--property=floor1", "--value=0x3", "--format=json"},
        rom, &output);
    *out = nlohmann::json::parse(output, nullptr, false)
               .value("Dungeon Room Property Set", nlohmann::json());
    return status;
  };

  // Control: the floor nibble shares the object stream header and reopens.
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(NativeObjectRouteImage()).ok());
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    WriteRomFile(rom, cleanup.rom_path);
    nlohmann::json out;
    const absl::Status status = set_floor1(&rom, &out);
    ASSERT_TRUE(status.ok()) << status << out.dump();
    EXPECT_EQ(out.at("changed_bytes"), 1);
    EXPECT_EQ(out.at("verified_reload"), true);
  }

  // Room 0's door slot points two bytes short of its door list.
  auto image = NativeObjectRouteImage();
  PutLong(image, zelda3::kDoorPointers,
          PcToSnes(kNativeObjectDataPc + 4) | 0x800000);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  nlohmann::json out;
  const absl::Status status = set_floor1(&rom, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
      << status << out.dump();
  EXPECT_THAT(std::string(status.message()), HasSubstr("Door pointer"));
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

// A legacy image with room 0's doorless stream at stream_pc.
std::vector<uint8_t> LegacyRoomZeroImage(const std::vector<uint8_t>& stream,
                                         int stream_pc) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  std::vector<uint8_t> bytes = rom.vector();
  std::copy(stream.begin(), stream.end(), bytes.begin() + stream_pc);
  PutLong(bytes, kObjectPointerTablePc, PcToSnes(stream_pc));
  PutLong(bytes, zelda3::kDoorPointers,
          PcToSnes(stream_pc + stream.size() - 2));
  return bytes;
}

TEST(DungeonLegacyObjectImportTest, ReopenCheckRunsBeforeTheWrite) {
  const std::vector<uint8_t> doorless = {kObjectHeaderByte0,
                                         kObjectHeaderByte1,
                                         0xFF,
                                         0xFF,
                                         0xFF,
                                         0xFF,
                                         0xFF,
                                         0xFF};
  // Room 0's stream ends where the door pointer table begins, and room 1's
  // stream follows the table. The legacy writer sizes in-place capacity by
  // the next room stream, so a longer stream fits and runs over the table.
  auto image = LegacyRoomZeroImage(doorless, zelda3::kDoorPointers - 8);
  const int room1_pc = zelda3::kDoorPointers + 0x400;
  const std::vector<uint8_t> empty = {0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xF0, 0xFF, 0xFF, 0xFF};
  std::copy(empty.begin(), empty.end(), image.begin() + room1_pc);
  PutLong(image, kObjectPointerTablePc + 3, PcToSnes(room1_pc));
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(image).ok());
  ASSERT_FALSE(rom::IsNativeSpecialOverworldLayout(rom.InspectLyraLayout()));
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  WriteRomFile(rom, cleanup.rom_path);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  const std::filesystem::path source_path =
      cleanup.rom_path.string() + ".source.sfc";
  ScopedFileCleanup source_cleanup(source_path);
  std::vector<uint8_t> longer = {kObjectHeaderByte0, kObjectHeaderByte1};
  const auto wall = zelda3::RoomObject(0x031, 1, 2, 6, 0).EncodeObjectToBytes();
  longer.insert(longer.end(), {wall.b1, wall.b2, wall.b3});
  longer.insert(longer.end(), {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
  test::native_overworld::WriteBytes(
      source_path, LegacyRoomZeroImage(longer, kObjectDataPc));

  nlohmann::json out;
  const absl::Status status = RunNativeImport(
      &rom, {"--source-rom=" + source_path.string(), "--write"}, &out);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition)
      << status << out.dump();
  EXPECT_THAT(std::string(status.message()), HasSubstr("save/reopen"));
  EXPECT_EQ(out.value("preflight_status", ""), "passed");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST_F(DungeonPlaceSpriteStorageTest, SharedAliasDetachesOnlySelectedRoom) {
  SetRoomSpritePointer(&rom_, kPlacementSpriteTablePc, kPlacementNeighborRoomId,
                       kPlacementSpriteDataPc);
  PersistFixture();
  const auto before = rom_.vector();
  auto args = Args();
  args.push_back("--write");
  std::string output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  ExpectRelocationPlan(nlohmann::json::parse(output).at("Place Sprite"));
  EXPECT_EQ(rom_.vector(), ExpectedRelocation(before));
  EXPECT_EQ(ReadFile(cleanup_.rom_path), ExpectedRelocation(before));

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementNeighborRoomId),
            kPlacementSpriteDataPc);
  auto neighbor =
      zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementNeighborRoomId);
  neighbor.LoadSprites();
  ASSERT_EQ(neighbor.GetSprites().size(), 2u);
  EXPECT_EQ(neighbor.GetSprites()[0].id(), 0x10);
  EXPECT_EQ(neighbor.GetSprites()[1].id(), 0x11);
  EXPECT_EQ(reopened.data()[kPlacementSpriteDataPc], 1);
}

TEST_F(DungeonPlaceSpriteStorageTest,
       InPlacePreservesSortModeAndValidOverlord) {
  WriteSpriteStream(&rom_, kPlacementSpriteDataPc, 1, {0xFF});
  PersistFixture();
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  // The upper valid overlord ID is meaningful even though subtype 7 would
  // corrupt an ordinary A3 cart into an overlord record.
  auto args = Args(0x1A, 7, 20, 7);
  std::string output;
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  const auto preview = nlohmann::json::parse(output).at("Place Sprite");
  EXPECT_EQ(preview.at("preflight_status"), "passed");
  EXPECT_EQ(preview.at("storage_strategy"), "in_place");
  EXPECT_EQ(preview.at("source_data_pc"), "0x048400");
  EXPECT_EQ(preview.at("planned_data_pc"), "0x048400");
  const nlohmann::json ranges = {{{"begin", "0x048401"}, {"end", "0x048405"}}};
  EXPECT_EQ(preview.at("write_ranges"), ranges);
  ExpectUnchanged(baseline);

  args.push_back("--write");
  ASSERT_TRUE(handler_.Run(args, &rom_, &output).ok()) << output;
  auto expected = baseline.bytes;
  expected[kPlacementSpriteDataPc + 1] = 0x14;
  expected[kPlacementSpriteDataPc + 2] = 0xE7;
  expected[kPlacementSpriteDataPc + 3] = 0x1A;
  expected[kPlacementSpriteDataPc + 4] = 0xFF;
  EXPECT_EQ(rom_.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup_.rom_path), expected);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup_.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, kPlacementSpriteTablePc,
                                    kPlacementRoomId),
            kPlacementSpriteDataPc);
  EXPECT_EQ(reopened.data()[kPlacementSpriteDataPc], 1);
  auto room = zelda3::LoadRoomHeaderFromRom(&reopened, kPlacementRoomId);
  room.LoadSprites();
  ASSERT_EQ(room.GetSprites().size(), 1u);
  EXPECT_EQ(room.GetSprites().front().id(), 0x1A);
  EXPECT_EQ(room.GetSprites().front().subtype(), 7);
  EXPECT_TRUE(room.GetSprites().front().IsOverlord());
}

TEST_F(DungeonPlaceSpriteStorageTest,
       ExhaustedOrProtectedStorageRejectsBothModesWithoutMutation) {
  struct StorageCase {
    const char* name;
    int allocation_size;
    int protected_pc;
    absl::StatusCode code;
  };
  const std::array<StorageCase, 3> cases = {{
      {"exhausted", 10, -1, absl::StatusCode::kResourceExhausted},
      {"protected payload", 0x40, kPlacementSpriteAllocationPc,
       absl::StatusCode::kPermissionDenied},
      {"protected pointer", 0x40,
       kPlacementSpriteTablePc + kPlacementRoomId * 2,
       absl::StatusCode::kPermissionDenied},
  }};
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.name);
    WriteManifest(test_case.allocation_size, test_case.protected_pc);
    absl::Status preview_status;
    for (const bool write : {false, true}) {
      auto args = Args();
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler_.Run(args, &rom_, &output);
      EXPECT_EQ(status.code(), test_case.code) << status;
      const auto result = ExpectRomFailedClosed(output, rom_, baseline);
      ASSERT_TRUE(result.contains("Place Sprite")) << output;
      const auto& placement = result.at("Place Sprite");
      EXPECT_EQ(placement.at("preflight_status"), "failed");
      EXPECT_FALSE(placement.contains("write_status"));
      if (write) {
        EXPECT_EQ(status.code(), preview_status.code());
        EXPECT_EQ(status.message(), preview_status.message());
      } else {
        preview_status = status;
      }
    }
  }
}

TEST_F(DungeonPlaceSpriteStorageTest,
       MissingMalformedOrNoSpriteManifestRejectsBothModes) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (const std::string manifest_case :
       {"missing", "malformed", "no sprites"}) {
    SCOPED_TRACE(manifest_case);
    if (manifest_case == "missing") {
      std::error_code error;
      ASSERT_TRUE(std::filesystem::remove(manifest_cleanup_.file_path, error));
      ASSERT_FALSE(error);
    } else {
      std::ofstream manifest(manifest_cleanup_.file_path, std::ios::trunc);
      ASSERT_TRUE(manifest.is_open());
      manifest << (manifest_case == "malformed" ? "{"
                                                : "{\"manifest_version\":3}");
      ASSERT_TRUE(manifest.good());
    }
    absl::Status preview_status;
    for (const bool write : {false, true}) {
      auto args = Args();
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler_.Run(args, &rom_, &output);
      EXPECT_FALSE(status.ok());
      // These validations precede BeginObject, so no JSON shape is promised.
      ExpectUnchanged(baseline);
      if (write) {
        EXPECT_EQ(status.code(), preview_status.code());
        EXPECT_EQ(status.message(), preview_status.message());
      } else {
        preview_status = status;
      }
      if (manifest_case == "no sprites") {
        EXPECT_THAT(std::string(status.message()),
                    HasSubstr("dungeon_stream_regions.sprites"));
      }
    }
  }
}

TEST_F(DungeonPlaceSpriteStorageTest, UnsafeEncodingsRejectBothModes) {
  struct EncodingCase {
    int id;
    int x;
    int y;
    int subtype;
    int layer;
    const char* error;
  };
  const std::array<EncodingCase, 9> cases = {{
      {0xA3, 7, 20, 7, 0, "overlord"},
      {0xA3, 7, 20, 15, 0, "overlord"},
      {0xA3, 7, 20, 23, 0, "overlord"},
      {0xA3, 7, 20, 31, 0, "overlord"},
      {0x00, 7, 20, 7, 0, "overlord"},
      {0x1B, 7, 20, 7, 0, "overlord"},
      {0xA3, 7, 31, 24, 1, "0xFF"},
      {0xE4, 0, 29, 24, 1, "hidden key marker"},
      {0xE4, 0, 30, 24, 1, "hidden key marker"},
  }};
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  for (const auto& test_case : cases) {
    SCOPED_TRACE(absl::StrFormat("id=%02X subtype=%d y=%d", test_case.id,
                                 test_case.subtype, test_case.y));
    for (const bool write : {false, true}) {
      auto args = Args(test_case.id, test_case.x, test_case.y,
                       test_case.subtype, test_case.layer);
      if (write)
        args.push_back("--write");
      std::string output;
      const auto status = handler_.Run(args, &rom_, &output);
      ExpectInvalidArgument(status, test_case.error);
      ExpectUnchanged(baseline);
    }
  }
}

TEST_F(DungeonPlaceSpriteStorageTest,
       DiskStagingFailureRollsBackRelocationAndCallerRom) {
  const auto baseline = CaptureRomFailClosedBaseline(rom_, cleanup_.rom_path);
  yaze::test::ScopedRomStagingFailure staging_failure;
  auto args = Args();
  args.push_back("--write");
  std::string output;
  const auto status = handler_.Run(args, &rom_, &output);
  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  const auto result = nlohmann::json::parse(output, nullptr, false);
  ASSERT_FALSE(result.is_discarded()) << output;
  const auto& placement = result.at("Place Sprite");
  ExpectRelocationPlan(placement);
  EXPECT_EQ(placement.at("write_status"), "success");
  EXPECT_TRUE(placement.contains("save_error"));
  ExpectUnchanged(baseline, 1);
  const auto backups = FindBackupArtifacts(cleanup_.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);
}

TEST(DungeonEditCommandsTest, PlaceSpriteRejectsInvalidX) {
  handlers::DungeonPlaceSpriteCommandHandler handler;
  std::string output;
  const auto status = handler.Run({"--mock-rom", "--room=0x77", "--id=0xA3",
                                   "--x=nope", "--y=21", "--format=json"},
                                  nullptr, &output);

  ExpectInvalidArgument(status, "Invalid integer for '--x'");
}

TEST(DungeonEditCommandsTest, PlaceSpriteRejectsInvalidSubtype) {
  handlers::DungeonPlaceSpriteCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x77", "--id=0xA3", "--x=16", "--y=21",
                   "--subtype=nope", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status, "Invalid integer for '--subtype'");
}

TEST(DungeonEditCommandsTest, RemoveSpriteRejectsInvalidIndex) {
  handlers::DungeonRemoveSpriteCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--room=0x77", "--index=nope", "--format=json"}, nullptr,
      &output);

  ExpectInvalidArgument(status, "Invalid integer for '--index'");
}

TEST(DungeonEditCommandsTest, RemoveSpriteRejectsMixedSelectors) {
  handlers::DungeonRemoveSpriteCommandHandler handler;
  std::string output;
  const auto status = handler.Run({"--mock-rom", "--room=0x77", "--index=1",
                                   "--x=10", "--y=5", "--format=json"},
                                  nullptr, &output);

  ExpectInvalidArgument(status, "Use either --index or --x/--y");
}

TEST(DungeonEditCommandsTest, RemoveSpriteRejectsPartialCoordinates) {
  handlers::DungeonRemoveSpriteCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x77", "--x=10", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status, "Both --x and --y are required");
}

TEST(DungeonEditCommandsTest, RemoveSpriteRejectsOutOfRangeCoordinates) {
  handlers::DungeonRemoveSpriteCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--room=0x77", "--x=99", "--y=0", "--format=json"},
      nullptr, &output);

  ExpectInvalidArgument(status, "X must be 0-31");
}

TEST(DungeonEditCommandsTest, RemoveObjectRejectsInvalidIndex) {
  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x00", "--index=nope",
                   "--expect-id=0x031", "--expect-x=1", "--expect-y=2",
                   "--expect-size=6", "--expect-layer=0", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status, "Invalid integer for '--index'");
}

TEST(DungeonEditCommandsTest, RemoveObjectRejectsGuardMismatch) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--index=0", "--expect-id=0x032",
                   "--expect-x=1", "--expect-y=2", "--expect-size=6",
                   "--expect-layer=0", "--write", "--format=json"},
                  &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Object guard mismatch at index 0"));
  const auto result = ExpectRomFailedClosed(output, rom, baseline);
  // The guard runs before any structured removal report is opened.
  EXPECT_FALSE(result.contains("Remove Object"));
}

TEST(DungeonEditCommandsTest, RemoveObjectRejectsStatefulChest) {
  Rom rom;
  InitializeStatefulChestObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  // Derive the guards from the loaded room so the rejection can only come from
  // the chest guard, never from an incidental identity mismatch.
  const zelda3::Room room = zelda3::LoadRoomFromRom(&rom, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 2u);
  const auto& chest = room.GetTileObjects()[1];
  ASSERT_TRUE(zelda3::UsesRoomObjectStream(chest));
  ASSERT_TRUE((chest.options() & zelda3::ObjectOption::Chest) !=
              zelda3::ObjectOption::Nothing);

  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--index=1",
                   absl::StrFormat("--expect-id=0x%03X", chest.id_),
                   absl::StrFormat("--expect-x=%d", chest.x()),
                   absl::StrFormat("--expect-y=%d", chest.y()),
                   absl::StrFormat("--expect-size=%d", chest.size_),
                   absl::StrFormat("--expect-layer=%d", chest.GetLayerValue()),
                   "--write", "--format=json"},
                  &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("requires coordinated chest-table editing"));
  const auto result = ExpectRomFailedClosed(output, rom, baseline);
  EXPECT_FALSE(result.contains("Remove Object"));
}

TEST(DungeonEditCommandsTest, RemoveObjectIndexExcludesTableBackedObjects) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  // The room holds three stream objects plus one table-backed torch, which the
  // command's stream index must never be able to address.
  const zelda3::Room room = zelda3::LoadRoomFromRom(&rom, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 4u);
  const auto& torch = room.GetTileObjects()[3];
  ASSERT_FALSE(zelda3::UsesRoomObjectStream(torch));

  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  // Asking for the torch's own vector index and exact identity still fails as
  // an out-of-range stream index.
  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string torch_output;
  const absl::Status torch_status =
      handler.Run({"--room=0x00", "--index=3",
                   absl::StrFormat("--expect-id=0x%03X", torch.id_),
                   absl::StrFormat("--expect-x=%d", torch.x()),
                   absl::StrFormat("--expect-y=%d", torch.y()),
                   absl::StrFormat("--expect-size=%d", torch.size_),
                   absl::StrFormat("--expect-layer=%d", torch.GetLayerValue()),
                   "--write", "--format=json"},
                  &rom, &torch_output);

  EXPECT_TRUE(absl::IsOutOfRange(torch_status)) << torch_status;
  EXPECT_THAT(std::string(torch_status.message()),
              HasSubstr("Object index 3 out of range (room has 3 objects)"));
  const auto torch_result = ExpectRomFailedClosed(torch_output, rom, baseline);
  EXPECT_FALSE(torch_result.contains("Remove Object"));

  // The last addressable stream index still resolves to the last stream
  // object, proving the exclusion is not an off-by-one.
  std::string last_output;
  const absl::Status last_status = handler.Run(
      {"--room=0x00", "--index=2", "--expect-id=0xF92", "--expect-x=3",
       "--expect-y=4", "--expect-size=8", "--expect-layer=2", "--format=json"},
      &rom, &last_output);

  ASSERT_TRUE(last_status.ok()) << last_status;
  const auto last_result = nlohmann::json::parse(last_output);
  const auto& removal = last_result.at("Remove Object");
  EXPECT_EQ(removal.at("object_id"), "0xF92");
  EXPECT_EQ(removal.at("objects_before"), 3);
  EXPECT_EQ(removal.at("objects_after"), 2);
  EXPECT_EQ(removal.at("mode"), "dry-run");
  EXPECT_EQ(removal.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     RemoveObjectManifestConflictFailsClosedWithBalancedJson) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/true);
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-id=0x031", "--expect-x=1",
       "--expect-y=2", "--expect-size=6", "--expect-layer=0",
       "--manifest=" + manifest_cleanup.file_path.string(), "--write",
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Write conflict with Hack Manifest"));

  // The preflight failure happens after the removal report is opened, so the
  // nested object must still be closed for the JSON to stay parseable.
  const auto result = ExpectRomFailedClosed(output, rom, baseline);
  ASSERT_TRUE(result.contains("Remove Object"));
  const auto& removal = result.at("Remove Object");
  EXPECT_EQ(removal.at("allocator_capability"), "copy_on_write");
  EXPECT_EQ(removal.at("manifest_write_policy"), "block");
  EXPECT_EQ(removal.at("objects_before"), 3);
  EXPECT_EQ(removal.at("objects_after"), 2);
  EXPECT_EQ(removal.at("mode"), "write");
  EXPECT_EQ(removal.at("preflight_status"), "failed");
  EXPECT_THAT(removal.at("preflight_error").get<std::string>(),
              HasSubstr("Write conflict with Hack Manifest"));
  EXPECT_FALSE(removal.contains("write_status"));
  EXPECT_FALSE(removal.contains("save_status"));
}

TEST(DungeonEditCommandsTest, RemoveObjectDryRunPreflightsAndPreservesRom) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-id=0x031", "--expect-x=1",
       "--expect-y=2", "--expect-size=6", "--expect-layer=0", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& removal = result.at("Remove Object");
  EXPECT_EQ(removal.at("object_id"), "0x031");
  EXPECT_EQ(removal.at("objects_before"), 3);
  EXPECT_EQ(removal.at("objects_after"), 2);
  EXPECT_EQ(removal.at("mode"), "dry-run");
  EXPECT_EQ(removal.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, RemoveObjectWriteSavesAndReopens) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());

  handlers::DungeonRemoveObjectCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--index=0", "--expect-id=0x031",
                   "--expect-x=1", "--expect-y=2", "--expect-size=6",
                   "--expect-layer=0", "--write", "--format=json"},
                  &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 3u);
  EXPECT_EQ(room.GetTileObjects()[0].id_, 0x112);
  EXPECT_EQ(room.GetTileObjects()[1].id_, 0xF92);
}

TEST(DungeonEditCommandsTest, PlaceObjectRejectsInvalidSize) {
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x98", "--id=0x0031", "--x=1", "--y=2",
                   "--size=nope", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status, "Invalid integer for '--size'");
}

TEST(DungeonEditCommandsTest, PlaceObjectPreservesOmittedType1Size) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--id=0x031", "--x=1", "--y=2", "--format=json"}, &rom,
      &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& placement = result.at("Place Object");
  EXPECT_EQ(placement.at("size"), 0);
  EXPECT_EQ(placement.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, PlaceObjectDefaultsOmittedType2Size) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--id=0x100", "--x=1", "--y=2", "--format=json"}, &rom,
      &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& placement = result.at("Place Object");
  EXPECT_EQ(placement.at("size"), 0);
  EXPECT_EQ(placement.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, PlaceObjectDefaultsOmittedType3Size) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  WriteLong(&rom, zelda3::kChestsDataPointer1, PcToSnes(kChestTableDataPc));
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--room=0x00", "--id=0xF99", "--x=1", "--y=2",
                   "--chest-item=0x33", "--format=json"},
                  &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& placement = result.at("Place Object");
  EXPECT_EQ(placement.at("size"), 6);
  EXPECT_EQ(placement.at("preflight_status"), "success");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, PlaceObjectRejectsNoncanonicalFixedSize) {
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--mock-rom", "--room=0x98", "--id=0xF99", "--x=1", "--y=2",
                   "--size=0", "--format=json"},
                  nullptr, &output);

  ExpectInvalidArgument(status,
                        "Size 0 is not encodable for object 0xF99; expected 6");
}

TEST(DungeonEditCommandsTest, PlaceObjectRejectsRoomIdOutOfRange) {
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run({"--mock-rom", "--room=0x200", "--id=0x0031",
                                   "--x=1", "--y=2", "--format=json"},
                                  nullptr, &output);

  ExpectInvalidArgument(status, "Room ID out of range");
}

TEST(DungeonEditCommandsTest,
     DescribeChestUsesReceiptNamesAndReportsProvenance) {
  for (const auto& [id, name] : std::vector<std::pair<uint8_t, std::string>>{
           {0x00, "Fighter Sword"},
           {0x1B, "Power Glove"},
           {0x24, "Small Key"},
           {0x25, "Compass"},
           {0x32, "Big Key"},
           {0x3A, "Tossed Bow"},
           {0xFF, "Unknown item FF"}}) {
    SCOPED_TRACE(static_cast<int>(id));
    Rom rom;
    InitializeStatefulChestObjectRom(&rom);
    rom.mutable_data()[kChestTableDataPc + 2] = id;
    rom.set_dirty(false);
    const auto before = rom.vector();
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::string output;
    ASSERT_TRUE(
        handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
    const auto result = nlohmann::json::parse(output);
    ASSERT_EQ(result.at("chests").size(), 1u);
    EXPECT_EQ(result.at("chests")[0].at("item_name"), name);
    EXPECT_EQ(result.at("chests")[0].at("item_name_source"),
              id == 0xFF ? "unknown" : "vanilla_receipt");
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest, StaircaseReportIsOptInAndReadOnly) {
  Rom rom;
  InitializeStatefulChestObjectRom(&rom);
  auto room = zelda3::LoadRoomHeaderFromRom(&rom, 0);
  const int layout_pc = SnesToPc(zelda3::kRoomLayoutPointers[room.layout_id()]);
  rom.mutable_data()[layout_pc] = 0xFF;
  rom.mutable_data()[layout_pc + 1] = 0xFF;
  // Replace the first object with a spiral stair; preserve stream delimiters.
  const auto encoded =
      zelda3::RoomObject(0x138, 10, 10, 0).EncodeObjectToBytes();
  rom.mutable_data()[kObjectDataPc + 2] = encoded.b1;
  rom.mutable_data()[kObjectDataPc + 3] = encoded.b2;
  rom.mutable_data()[kObjectDataPc + 4] = encoded.b3;
  rom.set_dirty(false);
  const auto before = rom.vector();
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler
                  .Run({"--room=0x00", "--include-staircase-resolution",
                        "--format=json"},
                       &rom, &output)
                  .ok());
  const auto report = nlohmann::json::parse(output).at("staircase_resolution");
  EXPECT_EQ(report.at("model"), "vanilla_collision_preview");
  EXPECT_FALSE(report.at("runtime_qualified").get<bool>());
  ASSERT_EQ(report.at("objects").size(), 1u);
  EXPECT_EQ(report.at("objects")[0].at("vanilla_slot"), 0);
  EXPECT_EQ(report.at("objects")[0].at("status"), "resolved");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, ChestReadbackHonorsExplicitProjectReceiptLabel) {
  zelda3::ResourceLabelProvider::ProjectLabels labels;
  labels["item_receipt"]["0x3A"] = "Wolf Mask";
  struct ResetLabels {
    ~ResetLabels() { zelda3::GetResourceLabels().SetProjectLabels(nullptr); }
  } reset;
  zelda3::GetResourceLabels().SetProjectLabels(&labels);
  Rom rom;
  InitializeStatefulChestObjectRom(&rom);
  rom.mutable_data()[kChestTableDataPc + 2] = 0x3A;
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto result = nlohmann::json::parse(output);
  EXPECT_EQ(result.at("chests")[0].at("item_id"), "0x3A");
  EXPECT_EQ(result.at("chests")[0].at("item_name"), "Wolf Mask");
  EXPECT_EQ(result.at("chests")[0].at("item_name_source"), "project");
}

TEST(DungeonEditCommandsTest, ChestSummaryCountsReceiptZeroAsReward) {
  Rom rom;
  InitializeStatefulChestObjectRom(&rom);
  rom.mutable_data()[zelda3::kChestsLengthPointer] = 6;
  for (int i = 0; i < 6; ++i)
    rom.mutable_data()[kChestTableDataPc + i] = 0;
  rom.set_dirty(false);
  const auto before = rom.vector();
  handlers::DungeonListChestsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto result = nlohmann::json::parse(output).at("Dungeon Chests");
  EXPECT_EQ(result.at("summary").at("unique_items"), 1);
  const auto& duplicates = result.at("summary").at("duplicate_items");
  ASSERT_EQ(duplicates.size(), 1u);
  EXPECT_EQ(duplicates[0].at("item_name"), "Fighter Sword");
  EXPECT_EQ(duplicates[0].at("count"), 2);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, PotReadbackKeepsOddRowBitOutOfXCoordinate) {
  Rom rom;
  InitializePotItemRom(&rom);
  rom.mutable_data()[kPotDataPc] = 0xCE;
  rom.mutable_data()[kPotDataPc + 1] = 0x04;
  rom.set_dirty(false);
  const auto before = rom.vector();
  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto result = nlohmann::json::parse(output).at("Dungeon Pot Items");
  EXPECT_EQ(result.at("items")[0].at("position"), "0x04CE");
  EXPECT_EQ(result.at("items")[0].at("tile_x"), 39);
  EXPECT_EQ(result.at("items")[0].at("tile_y"), 9);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     DescribeRoomWithoutObjectsFlagPreservesLegacyShapeAndCount) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  EXPECT_FALSE(result.contains("objects"));
  EXPECT_FALSE(result.contains("staircase_resolution"));
  EXPECT_FALSE(result.contains("inspection"));
  EXPECT_FALSE(result.contains("pot_items"));
  // The legacy count includes the synthesized lightable-torch table object.
  EXPECT_EQ(result.at("properties").at("object_count"), 4);
  ASSERT_EQ(result.at("doors").size(), 1u);
  EXPECT_EQ(result.at("doors").at(0).at("index"), 0);
  EXPECT_EQ(result.at("doors").at(0).at("type_id"), "0x04");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     DescribeRoomIncludesEncodedObjectsInStreamOrderAndIsReadOnly) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--include-objects", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output);
  const auto& objects = result.at("objects");
  ASSERT_EQ(objects.size(), 3u);
  EXPECT_EQ(result.at("properties").at("object_count"), objects.size());

  EXPECT_EQ(objects.at(0).at("object_id"), "0x031");
  EXPECT_EQ(objects.at(0).at("subtype"), 1);
  EXPECT_EQ(objects.at(0).at("x"), 1);
  EXPECT_EQ(objects.at(0).at("y"), 2);
  EXPECT_EQ(objects.at(0).at("size"), 6);
  EXPECT_EQ(objects.at(0).at("stream_index"), 0);
  EXPECT_EQ(objects.at(0).at("entity_kind"), "room_object");
  EXPECT_EQ(objects.at(0).at("coordinate_space"), "room_tile8");
  EXPECT_EQ(objects.at(0).at("name_source"), "vanilla_object_catalog");
  EXPECT_FALSE(objects.at(0).at("name").get<std::string>().empty());

  EXPECT_EQ(objects.at(1).at("object_id"), "0x112");
  EXPECT_EQ(objects.at(1).at("subtype"), 2);
  EXPECT_EQ(objects.at(1).at("x"), 17);
  EXPECT_EQ(objects.at(1).at("y"), 34);
  EXPECT_EQ(objects.at(1).at("size"), 0);
  EXPECT_EQ(objects.at(1).at("stream_index"), 1);

  EXPECT_EQ(objects.at(2).at("object_id"), "0xF92");
  EXPECT_EQ(objects.at(2).at("subtype"), 3);
  EXPECT_EQ(objects.at(2).at("x"), 3);
  EXPECT_EQ(objects.at(2).at("y"), 4);
  EXPECT_EQ(objects.at(2).at("size"), 8);
  EXPECT_EQ(objects.at(2).at("stream_index"), 2);

  // The table-backed torch is intentionally absent, while the door parsed
  // from the encoded stream remains available through the existing array.
  ASSERT_EQ(result.at("doors").size(), 1u);
  const auto& door = result.at("doors").at(0);
  EXPECT_EQ(door.at("entity_kind"), "door");
  EXPECT_EQ(door.at("bounds_px").at("coordinate_space"), "room_pixels");
  EXPECT_EQ(door.at("bounds_px").at("x"), door.at("tile_x").get<int>() * 8);
  // This fixture's south door is drawn one tile below its encoded anchor.
  // Scene overlays need the render bounds, not anchor * 8 on every axis.
  EXPECT_EQ(door.at("tile_y"), 26);
  EXPECT_EQ(door.at("bounds_px").at("y"), 216);
  EXPECT_GT(door.at("bounds_px").at("width").get<int>(), 0);
  EXPECT_GT(door.at("bounds_px").at("height").get<int>(), 0);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest, DescribeRoomKeepsUnicodeObjectNames) {
  Rom rom;
  InitializeDescribeRoomObjectsRom(&rom);
  const auto encoded =
      zelda3::RoomObject(0x005, 45, 35, 0).EncodeObjectToBytes();
  rom.mutable_data()[kObjectDataPc + 2] = encoded.b1;
  rom.mutable_data()[kObjectDataPc + 3] = encoded.b2;
  rom.mutable_data()[kObjectDataPc + 4] = encoded.b3;
  const auto before = rom.vector();
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler
                  .Run({"--room=0x00", "--include-objects", "--format=json"},
                       &rom, &output)
                  .ok());
  const auto result = nlohmann::json::parse(output);
  EXPECT_EQ(result.at("objects").at(0).at("name"), "Wall columns (north) ↔");
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest, SetCollisionTileRejectsRoomIdOutOfRange) {
  handlers::DungeonSetCollisionTileCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--room=0x200", "--tiles=10,5,0xB7", "--format=json"},
      nullptr, &output);

  ExpectInvalidArgument(status, "Room ID out of range");
}

TEST(DungeonEditCommandsTest, SetCollisionTileRejectsMalformedTileTuple) {
  handlers::DungeonSetCollisionTileCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--mock-rom", "--room=0xB8", "--tiles=10,5", "--format=json"}, nullptr,
      &output);

  ExpectInvalidArgument(status, "Invalid tile spec");
}

TEST(DungeonEditCommandsTest,
     CollisionFloorPreviewReportsPresenceWithoutChangingRomOrDisk) {
  Rom rom;
  InitializeCollisionEditRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);

  handlers::DungeonSetCollisionTileCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler
                  .Run({"--room=0x00", "--tiles=10,5,0x00", "--format=json"},
                       &rom, &output)
                  .ok());
  const auto result = ExpectRomFailedClosed(output, rom, baseline);
  const auto& report = result.at("Set Collision Tiles");
  EXPECT_EQ(report.at("mode"), "dry-run");
  ASSERT_EQ(report.at("changes").size(), 1u);
  EXPECT_EQ(report.at("changes")[0].at("old_tile"), "0x00");
  EXPECT_EQ(report.at("changes")[0].at("new_tile"), "0x00");
  EXPECT_FALSE(report.at("changes")[0].at("old_override_present"));
  EXPECT_TRUE(report.at("changes")[0].at("new_override_present"));
}

TEST(DungeonEditCommandsTest,
     CollisionFloorWriteReopensWithAbsentNeighborAndUnrelatedRoomIntact) {
  for (const bool mixed : {false, true}) {
    SCOPED_TRACE(mixed);
    Rom rom;
    InitializeCollisionEditRom(&rom);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());
    const auto before = rom.vector();
    const auto other = zelda3::LoadCustomCollisionMap(&rom, 1);
    ASSERT_TRUE(other.ok()) << other.status();
    handlers::DungeonSetCollisionTileCommandHandler handler;
    std::string output;
    ASSERT_TRUE(
        handler
            .Run({"--room=0x00",
                  mixed ? "--tiles=10,5,0x00;11,5,0xB7" : "--tiles=10,5,0x00",
                  "--write", "--format=json"},
                 &rom, &output)
            .ok());
    EXPECT_EQ(nlohmann::json::parse(output)
                  .at("Set Collision Tiles")
                  .at("save_status"),
              "saved");

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const auto map = zelda3::LoadCustomCollisionMap(&reopened, 0);
    ASSERT_TRUE(map.ok()) << map.status();
    ASSERT_TRUE(map->has_data);
    EXPECT_TRUE(map->HasOverride(5 * 64 + 10));
    EXPECT_EQ(map->tiles[5 * 64 + 10], 0);
    EXPECT_FALSE(map->HasOverride(5 * 64 + 12));
    EXPECT_EQ(map->tiles[5 * 64 + 12], 0);
    EXPECT_EQ(map->HasOverride(5 * 64 + 11), mixed);
    const auto other_after = zelda3::LoadCustomCollisionMap(&reopened, 1);
    ASSERT_TRUE(other_after.ok()) << other_after.status();
    EXPECT_EQ(*other_after, *other);
    EXPECT_EQ(rom.vector(), reopened.vector());

    // Only room 0's pointer and its newly allocated sparse stream may change.
    const int pointer_pc = zelda3::kCustomCollisionRoomPointers;
    const uint32_t pointer = reopened.data()[pointer_pc] |
                             (reopened.data()[pointer_pc + 1] << 8) |
                             (reopened.data()[pointer_pc + 2] << 16);
    const int data_pc = SnesToPc(pointer);
    const int stream_bytes = mixed ? 10 : 7;
    ASSERT_GE(data_pc, zelda3::kCustomCollisionDataPosition);
    ASSERT_LE(data_pc + stream_bytes, zelda3::kCustomCollisionDataSoftEnd);
    ASSERT_EQ(reopened.size(), before.size());
    for (size_t pc = 0; pc < before.size(); ++pc) {
      if (before[pc] != reopened.data()[pc]) {
        EXPECT_TRUE((pc >= static_cast<size_t>(pointer_pc) &&
                     pc < static_cast<size_t>(pointer_pc + 3)) ||
                    (pc >= static_cast<size_t>(data_pc) &&
                     pc < static_cast<size_t>(data_pc + stream_bytes)))
            << "Unexpected write at PC " << pc;
      }
    }
    const auto backups = FindBackupArtifacts(cleanup.rom_path);
    ASSERT_EQ(backups.size(), 1u);
    EXPECT_EQ(ReadFile(backups.front()), before);

    handlers::DungeonListCustomCollisionCommandHandler list;
    ASSERT_TRUE(
        list.Run({"--room=0x00", "--all", "--format=json"}, &reopened, &output)
            .ok());
    const auto readback =
        nlohmann::json::parse(output).at("Dungeon Custom Collision");
    EXPECT_EQ(readback.at("override_tiles"), mixed ? 2 : 1);
    EXPECT_EQ(readback.at("nonzero_tiles"), mixed ? 1 : 0);
    ASSERT_EQ(readback.at("tiles").size(), 4096u);
    EXPECT_TRUE(readback.at("tiles")[5 * 64 + 10].at("override_present"));
    EXPECT_FALSE(readback.at("tiles")[5 * 64 + 12].at("override_present"));

    output.clear();
    ASSERT_TRUE(
        list.Run({"--room=0x00", "--format=json"}, &reopened, &output).ok());
    const auto default_readback =
        nlohmann::json::parse(output).at("Dungeon Custom Collision");
    EXPECT_EQ(default_readback.at("filter_mode"), "overrides");
    EXPECT_EQ(default_readback.at("match_count"), mixed ? 2 : 1);
    ASSERT_EQ(default_readback.at("tiles").size(), mixed ? 2u : 1u);
    EXPECT_EQ(default_readback.at("tiles")[0].at("x"), 10);
    EXPECT_EQ(default_readback.at("tiles")[0].at("y"), 5);
    EXPECT_EQ(default_readback.at("tiles")[0].at("tile"), "0x00");
    EXPECT_TRUE(default_readback.at("tiles")[0].at("override_present"));
  }
}

TEST(DungeonEditCommandsTest,
     CollisionFloorSaveFailureRollsBackAndKeepsBackup) {
  Rom rom;
  InitializeCollisionEditRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  yaze::test::ScopedRomStagingFailure fault;
  handlers::DungeonSetCollisionTileCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--tiles=10,5,0x00", "--write", "--format=json"}, &rom,
      &output);
  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_TRUE(nlohmann::json::parse(output)
                  .at("Set Collision Tiles")
                  .contains("save_error"));
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(rom.size(), baseline.size);
  EXPECT_EQ(rom.filename(), baseline.filename);
  EXPECT_EQ(rom.dirty(), baseline.dirty);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRejectsMalformedValueWithStructuredError) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=palette",
                   "--value=nope", "--format=json"},
                  &rom, &output);

  ExpectInvalidArgument(status, "Invalid value format");
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Room Property Set");
  EXPECT_EQ(result.at("status"), "error");
  EXPECT_THAT(result.at("error").get<std::string>(),
              HasSubstr("Invalid value format"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRejectsUnsupportedPropertyWithStructuredError) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=unknown",
                   "--value=0x01", "--format=json"},
                  &rom, &output);

  ExpectInvalidArgument(status, "Unsupported property");
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Room Property Set");
  EXPECT_EQ(result.at("status"), "error");
  EXPECT_THAT(result.at("error").get<std::string>(),
              HasSubstr("Unsupported property"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRejectsOutOfRangeRoomIdWithoutMutation) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x128", "--property=palette",
                   "--value=0x01", "--format=json"},
                  &rom, &output);

  ExpectInvalidArgument(status, "Invalid room ID");
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Room Property Set");
  EXPECT_EQ(result.at("status"), "error");
  EXPECT_THAT(result.at("error").get<std::string>(),
              HasSubstr("Invalid room ID"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetRoomPropertyMockRomCommitsSerializedHeader) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=palette",
                   "--value=0x02", "--format=json"},
                  &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(rom.data()[kRoomHeaderDataPc + 1], 0x02);
  EXPECT_TRUE(rom.dirty());
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"mock-rom-skipped\""));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyHeaderManifestConflictsCreateNoSaveArtifacts) {
  struct Case {
    const char* name;
    const char* property;
    const char* value;
    int protected_pc;
  };
  const std::array<Case, 3> cases = {{
      {"palette byte", "palette", "0x02", kRoomHeaderDataPc + 1},
      {"tag2 byte", "tag2", "0x07", kRoomHeaderDataPc + 6},
      {"message ID footprint", "palette", "0x02", zelda3::kMessagesIdDungeon},
  }};

  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Rom rom;
    InitializeRoomHeaderRom(&rom);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteOwnershipOnlyManifest(manifest_cleanup.file_path,
                               test_case.protected_pc);
    const std::vector<uint8_t> before = rom.vector();
    const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--property=" + std::string(test_case.property),
         "--value=" + std::string(test_case.value),
         "--manifest=" + manifest_cleanup.file_path.string(), "--format=json"},
        &rom, &output);

    EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Write conflict with Hack Manifest"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
    EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
    EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
    EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
  }
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyHeaderAcceptsOwnershipOnlyManifest) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path, kObjectDataPc);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--mock-rom", "--room=0x00", "--property=palette", "--value=0x02",
       "--manifest=" + manifest_cleanup.file_path.string(), "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(rom.data()[kRoomHeaderDataPc + 1], 0x02);
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Room Property Set");
  EXPECT_EQ(result.at("manifest"), manifest_cleanup.file_path.string());
  EXPECT_FALSE(result.contains("allocator_capability"));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyPersistsObjectStreamHeaderFieldsWithPerFieldRmw) {
  struct Case {
    const char* property;
    const char* value;
    uint8_t expected_byte0;
    uint8_t expected_byte1;
    uint8_t expected_layout;
    uint8_t expected_floor1;
    uint8_t expected_floor2;
  };
  const std::array<Case, 4> cases = {{
      {"layout", "0x03", kObjectHeaderByte0, 0xEF, 3, 5, 10},
      {"layout_id", "0x04", kObjectHeaderByte0, 0xF3, 4, 5, 10},
      {"floor1", "0x02", 0xA2, kObjectHeaderByte1, 0, 2, 10},
      {"floor2", "0x03", 0x35, kObjectHeaderByte1, 0, 5, 3},
  }};

  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.property);
    Rom rom;
    InitializeRoomHeaderRom(&rom);
    const std::vector<uint8_t> payload_before(rom.data() + kObjectDataPc + 2,
                                              rom.data() + kObjectDataPc + 10);

    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--mock-rom", "--room=0x00",
         "--property=" + std::string(test_case.property),
         "--value=" + std::string(test_case.value), "--format=json"},
        &rom, &output);

    ASSERT_TRUE(status.ok()) << status;
    EXPECT_EQ(rom.data()[kObjectDataPc], test_case.expected_byte0);
    EXPECT_EQ(rom.data()[kObjectDataPc + 1], test_case.expected_byte1);
    EXPECT_TRUE(std::equal(payload_before.begin(), payload_before.end(),
                           rom.data() + kObjectDataPc + 2));
    const zelda3::Room reloaded = zelda3::LoadRoomFromRom(&rom, 0);
    EXPECT_EQ(reloaded.layout_id(), test_case.expected_layout);
    EXPECT_EQ(reloaded.floor1(), test_case.expected_floor1);
    EXPECT_EQ(reloaded.floor2(), test_case.expected_floor2);
    EXPECT_THAT(output, HasSubstr("\"status\": \"success\""));
    EXPECT_THAT(output, HasSubstr("\"save_status\": \"mock-rom-skipped\""));
  }
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRejectsObjectStreamHeaderValuesOutsideEncodedRange) {
  const std::array<std::pair<const char*, const char*>, 3> cases = {{
      {"layout", "0x08"},
      {"floor1", "0x10"},
      {"floor2", "0x10"},
  }};
  for (const auto& [property, value] : cases) {
    SCOPED_TRACE(property);
    Rom rom;
    InitializeRoomHeaderRom(&rom);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    WriteRomFile(rom, cleanup.rom_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    const auto before = rom.vector();

    handlers::DungeonSetRoomPropertyCommandHandler handler;
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--property=" + std::string(property),
                     "--value=" + std::string(value), "--format=json"},
                    &rom, &output);

    ExpectInvalidArgument(status, "must be in range");
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
    EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
    EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
  }
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertySharedObjectHeaderFailsClosedWithoutManifest) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  rom.set_dirty(false);
  const auto before = rom.vector();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--mock-rom", "--room=0x00", "--property=layout",
                   "--value=0x03", "--format=json"},
                  &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("copy-on-write"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertySharedObjectHeaderUsesManifestCopyOnWrite) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  rom.set_dirty(false);
  const std::vector<uint8_t> old_stream(rom.data() + kObjectDataPc,
                                        rom.data() + kObjectDataPc + 10);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--mock-rom", "--room=0x00", "--property=layout", "--value=0x03",
       "--manifest=" + manifest_cleanup.file_path.string(), "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectAllocationPc);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 1), kObjectDataPc);
  EXPECT_TRUE(std::equal(old_stream.begin(), old_stream.end(),
                         rom.data() + kObjectDataPc));
  EXPECT_EQ(rom.data()[kObjectAllocationPc], kObjectHeaderByte0);
  EXPECT_EQ(rom.data()[kObjectAllocationPc + 1], 0xEF);
  EXPECT_TRUE(std::equal(old_stream.begin() + 2, old_stream.end(),
                         rom.data() + kObjectAllocationPc + 2));
  EXPECT_THAT(output, HasSubstr("\"allocator_capability\": \"copy_on_write\""));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyManifestPreflightFailureCreatesNoSaveArtifacts) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/true);
  const auto before = rom.vector();
  const auto disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=layout", "--value=0x03",
       "--manifest=" + manifest_cleanup.file_path.string(), "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyRequiredBackupFailureRollsBackCallerRom) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  InitializeRoomHeaderRom(&rom);

  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::string filename = "yaze_room_property_backup_" + std::to_string(nonce);
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'r');

  ScopedRomArtifactsCleanup cleanup(parent / filename);
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const size_t size_before = rom.size();
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=palette", "--value=0x02", "--format=json"},
      &rom, &output);

  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  EXPECT_THAT(output, HasSubstr("\"status\": \"error\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.size(), size_before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
#endif
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyDiskSaveFailureRollsBackCallerRom) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const size_t size_before = rom.size();
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=palette", "--value=0x02", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"status\": \"error\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.size(), size_before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);
}

TEST(DungeonEditCommandsTest, SetRoomPropertySavesBackupAndReopens) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=palette", "--value=0x02", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  std::vector<uint8_t> expected = disk_before;
  expected[kRoomHeaderDataPc + 1] = 0x02;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomHeaderFromRom(&reopened, 0);
  EXPECT_EQ(room.bg2(), background2::DarkRoom);
  EXPECT_EQ(room.collision(), static_cast<zelda3::CollisionKey>(3));
  EXPECT_EQ(room.palette(), 0x02);
  EXPECT_EQ(room.blockset(), 0x22);
  EXPECT_EQ(room.spriteset(), 0x33);
  EXPECT_EQ(room.effect(), static_cast<zelda3::EffectKey>(0x04));
  EXPECT_EQ(room.tag1(), static_cast<zelda3::TagKey>(0x05));
  EXPECT_EQ(room.tag2(), static_cast<zelda3::TagKey>(0x06));
  EXPECT_EQ(room.staircase_plane(0), 0x01);
  EXPECT_EQ(room.staircase_plane(1), 0x02);
  EXPECT_EQ(room.staircase_plane(2), 0x03);
  EXPECT_EQ(room.staircase_plane(3), 0x03);
  EXPECT_EQ(room.holewarp(), 0x77);
  EXPECT_EQ(room.staircase_room(0), 0x88);
  EXPECT_EQ(room.staircase_room(1), 0x99);
  EXPECT_EQ(room.staircase_room(2), 0xAA);
  EXPECT_EQ(room.staircase_room(3), 0xBB);
  EXPECT_EQ(room.message_id(), kRoomMessageSentinel);
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyObjectHeaderDiskFailureRollsBackCallerRom) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=layout", "--value=0x03", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyObjectHeaderRequiredBackupFailureRollsBackCallerRom) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  std::string filename =
      "yaze_object_header_backup_" +
      std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count());
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'h');
  ScopedRomArtifactsCleanup cleanup(parent / filename);
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=floor1", "--value=0x02", "--format=json"},
      &rom, &output);

  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
#endif
}

TEST(DungeonEditCommandsTest,
     SetRoomPropertyObjectHeaderSavesBackupAndReopens) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetRoomPropertyCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--property=layout", "--value=0x03", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  std::vector<uint8_t> expected = disk_before;
  expected[kObjectDataPc + 1] = 0xEF;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  EXPECT_EQ(room.layout_id(), 3);
  EXPECT_EQ(room.floor1(), 5);
  EXPECT_EQ(room.floor2(), 10);
}

TEST(DungeonEditCommandsTest,
     PlaceSpriteWriteFailsClosedWhenRepackingRequired) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());

  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  {
    std::ofstream seed(cleanup.rom_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(seed.is_open());
    seed.write(reinterpret_cast<const char*>(rom.data()),
               static_cast<std::streamsize>(rom.size()));
    ASSERT_TRUE(seed.good());
  }
  rom.set_filename(cleanup.rom_path.string());

  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);

  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomSpritePointer(&rom, table_pc, room_id, zelda3::kSpritesEndData - 2);
  }
  SetRoomSpritePointer(&rom, table_pc, 0, zelda3::kSpritesData);
  SetRoomSpritePointer(&rom, table_pc, 1, zelda3::kSpritesData + 0x02);

  const std::vector<uint8_t> empty_payload = {0xFF};
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0x00, empty_payload);
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x02, 0x00, empty_payload);
  WriteSpriteStream(&rom, zelda3::kSpritesEndData - 2, 0x00, empty_payload);

  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  const auto before = rom.vector();
  handlers::DungeonPlaceSpriteCommandHandler place_handler;

  std::string dry_output;
  auto dry_status =
      place_handler.Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                         "--subtype=4", "--format=json"},
                        &rom, &dry_output);
  EXPECT_TRUE(absl::IsResourceExhausted(dry_status)) << dry_status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("\"preflight_status\": \"failed\""));

  std::string write_output;
  auto write_status =
      place_handler.Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                         "--subtype=4", "--write", "--format=json"},
                        &rom, &write_output);
  EXPECT_TRUE(absl::IsResourceExhausted(write_status))
      << write_status.message();
  EXPECT_EQ(write_status.code(), dry_status.code());
  EXPECT_EQ(write_status.message(), dry_status.message());
  EXPECT_THAT(write_output, HasSubstr("repacking is required"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 0), zelda3::kSpritesData);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     PlaceSpriteWriteRelocatesWhenTailFitsAndRoundTrips) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());

  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomSpritePointer(&rom, table_pc, room_id, zelda3::kSpritesData + 0x20);
  }
  SetRoomSpritePointer(&rom, table_pc, 0, zelda3::kSpritesData);
  SetRoomSpritePointer(&rom, table_pc, 1, zelda3::kSpritesData + 0x02);
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0x01, {0xFF});
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x02, 0x00, {0xFF});
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x20, 0x00, {0xFF});
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  handlers::DungeonPlaceSpriteCommandHandler place_handler;

  std::string dry_output;
  ASSERT_TRUE(place_handler
                  .Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                        "--subtype=4", "--format=json"},
                       &rom, &dry_output)
                  .ok())
      << dry_output;
  const auto dry_json = nlohmann::json::parse(dry_output).at("Place Sprite");
  EXPECT_EQ(dry_json.at("allocator_capability"), "bank09_tail");
  EXPECT_EQ(dry_json.at("storage_strategy"), "relocate");
  EXPECT_EQ(dry_json.at("source_snes_address"), "0x09D8B0");
  EXPECT_EQ(dry_json.at("planned_snes_address"), "0x09D8D2");
  EXPECT_EQ(dry_json.at("bytes_written"), 7);
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::string write_output;
  ASSERT_TRUE(place_handler
                  .Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                        "--subtype=4", "--write", "--format=json"},
                       &rom, &write_output)
                  .ok())
      << write_output;
  const auto write_json =
      nlohmann::json::parse(write_output).at("Place Sprite");
  EXPECT_EQ(write_json.at("storage_strategy"), "relocate");
  EXPECT_EQ(write_json.at("planned_snes_address"), "0x09D8D2");
  EXPECT_EQ(write_json.at("verified_reload"), true);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, table_pc, 0),
            zelda3::kSpritesData + 0x22);
  EXPECT_EQ(ReadRoomSpritePointerPc(reopened, table_pc, 1),
            zelda3::kSpritesData + 0x02);
  EXPECT_EQ(reopened.data()[zelda3::kSpritesData + 0x22], 0x01);
  auto room0 = zelda3::LoadRoomHeaderFromRom(&reopened, 0);
  room0.LoadSprites();
  ASSERT_EQ(room0.GetSprites().size(), 1u);
  EXPECT_EQ(room0.GetSprites()[0].id(), 0xA3);
}

TEST(DungeonEditCommandsTest,
     RemoveAndMoveSpriteSharedStreamRelocateWhenTailFits) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());

  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomSpritePointer(&rom, table_pc, room_id, zelda3::kSpritesData + 0x30);
  }
  SetRoomSpritePointer(&rom, table_pc, 0, zelda3::kSpritesData);
  SetRoomSpritePointer(&rom, table_pc, 1, zelda3::kSpritesData);  // Shared!
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0x00, EncodeSpritePayload(2));
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x30, 0x00, {0xFF});
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  handlers::DungeonMoveSpriteCommandHandler move_handler;
  std::string move_out;
  ASSERT_TRUE(move_handler
                  .Run({"--room=0x00", "--index=0", "--x=15", "--y=16",
                        "--write", "--format=json"},
                       &rom, &move_out)
                  .ok())
      << move_out;
  EXPECT_EQ(
      nlohmann::json::parse(move_out).at("Move Sprite").at("storage_strategy"),
      "relocate");
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 0),
            zelda3::kSpritesData + 0x32);
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 1), zelda3::kSpritesData);

  handlers::DungeonRemoveSpriteCommandHandler remove_handler;
  SetRoomSpritePointer(&rom, table_pc, 2, zelda3::kSpritesData);
  WriteRomFile(rom, cleanup.rom_path);
  std::string rm_out;
  ASSERT_TRUE(remove_handler
                  .Run({"--room=0x01", "--index=0", "--write", "--format=json"},
                       &rom, &rm_out)
                  .ok())
      << rm_out;
  EXPECT_EQ(
      nlohmann::json::parse(rm_out).at("Remove Sprite").at("storage_strategy"),
      "relocate");
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 2), zelda3::kSpritesData);
  auto room2 = zelda3::LoadRoomHeaderFromRom(&rom, 2);
  room2.LoadSprites();
  EXPECT_EQ(room2.GetSprites().size(), 2u);
  auto room1 = zelda3::LoadRoomHeaderFromRom(&rom, 1);
  room1.LoadSprites();
  EXPECT_EQ(room1.GetSprites().size(), 1u);
}

TEST(DungeonEditCommandsTest,
     PlaceSpriteRequiredBackupFailureRollsBackCallerRom) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0x00)).ok());

  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  const int table_pc = SnesToPc(0x098000);
  for (int room_id = 0; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomSpritePointer(&rom, table_pc, room_id, zelda3::kSpritesData + 0x20);
  }
  SetRoomSpritePointer(&rom, table_pc, 0, zelda3::kSpritesData);
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(&rom, zelda3::kSpritesData + 0x20, 0x00,
                    EncodeSpritePayload(0));

  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::string filename = "yaze_required_backup_" + std::to_string(nonce);
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'r');

  ScopedRomArtifactsCleanup cleanup(parent / filename);
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const int pointer_before = ReadRoomSpritePointerPc(rom, table_pc, 0);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonPlaceSpriteCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--id=0xA3", "--x=16", "--y=21",
                   "--subtype=4", "--write", "--format=json"},
                  &rom, &output);

  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadRoomSpritePointerPc(rom, table_pc, 0), pointer_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
#endif
}

TEST(DungeonEditCommandsTest,
     PlaceObjectDryRunMatchesManifestlessWriteFailure) {
  Rom rom;
  InitializeTightObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  WriteRomFile(rom, cleanup.rom_path);
  rom.set_filename(cleanup.rom_path.string());

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonPlaceObjectCommandHandler handler;
  const std::vector<std::string> args = {"--room=0x00", "--id=0x0031",
                                         "--x=1",       "--y=2",
                                         "--size=6",    "--format=json"};

  std::string dry_output;
  const absl::Status dry_status = handler.Run(args, &rom, &dry_output);
  EXPECT_TRUE(absl::IsResourceExhausted(dry_status)) << dry_status;
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("\"preflight_status\": \"failed\""));
  EXPECT_THAT(dry_output, HasSubstr("object data too large"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectDataPc);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::vector<std::string> write_args = args;
  write_args.push_back("--write");
  std::string write_output;
  const absl::Status write_status =
      handler.Run(write_args, &rom, &write_output);
  EXPECT_EQ(write_status.code(), dry_status.code());
  EXPECT_EQ(write_status.message(), dry_status.message());
  EXPECT_THAT(write_output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(write_output, HasSubstr("\"preflight_status\": \"failed\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectDataPc);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     PlaceObjectManifestDryRunAndWriteRelocatesAndReopens) {
  Rom rom;
  InitializeTightObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonPlaceObjectCommandHandler handler;
  const std::vector<std::string> args = {
      "--room=0x00",
      "--id=0x0031",
      "--x=1",
      "--y=2",
      "--size=6",
      absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
      "--format=json"};

  std::string dry_output;
  const absl::Status dry_status = handler.Run(args, &rom, &dry_output);
  ASSERT_TRUE(dry_status.ok()) << dry_status;
  EXPECT_THAT(dry_output,
              HasSubstr("\"allocator_capability\": \"copy_on_write\""));
  EXPECT_THAT(dry_output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectDataPc);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::vector<std::string> write_args = args;
  write_args.push_back("--write");
  std::string write_output;
  const absl::Status write_status =
      handler.Run(write_args, &rom, &write_output);
  ASSERT_TRUE(write_status.ok()) << write_status;
  EXPECT_THAT(write_output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(write_output, HasSubstr("\"save_status\": \"saved\""));
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectAllocationPc);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  EXPECT_EQ(ReadRoomObjectPointerPc(reopened, 0), kObjectAllocationPc);
  zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  ASSERT_EQ(room.GetTileObjects().size(), 1u);
  const zelda3::RoomObject& object = room.GetTileObjects().front();
  EXPECT_EQ(object.id_, 0x0031);
  EXPECT_EQ(object.x(), 1);
  EXPECT_EQ(object.y(), 2);
  EXPECT_EQ(object.size(), 6);
  EXPECT_EQ(object.GetLayerValue(), 0);

  zelda3::Room untouched = zelda3::LoadRoomFromRom(&reopened, 1);
  EXPECT_TRUE(untouched.GetTileObjects().empty());
  EXPECT_EQ(ReadRoomObjectPointerPc(reopened, 1), kObjectDataPc + 10);
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectDryRunAndWritePairsRewardAtFinalGlobalSlot) {
  for (const int object_id : {0xF99, 0xFB1}) {
    SCOPED_TRACE(object_id);
    Rom rom;
    InitializePairedChestPlacementRom(&rom,
                                      zelda3::kChestTableCapacityRecords - 1);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteRomFile(rom, cleanup.rom_path);
    WriteObjectCowManifest(manifest_cleanup.file_path);
    rom.set_filename(cleanup.rom_path.string());
    const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
    handlers::DungeonPlaceObjectCommandHandler handler;
    const std::vector<std::string> args = {
        "--room=0x00",
        absl::StrFormat("--id=0x%03X", object_id),
        "--x=20",
        "--y=52",
        "--layer=0",
        "--chest-item=0x33",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};

    std::string dry_output;
    ASSERT_TRUE(handler.Run(args, &rom, &dry_output).ok()) << dry_output;
    const auto dry = ExpectRomFailedClosed(dry_output, rom, baseline);
    EXPECT_EQ(dry.at("Place Object").at("mode"), "dry-run");
    EXPECT_EQ(dry.at("Place Object").at("chest_item"), "0x33");
    EXPECT_EQ(dry.at("Place Object").at("chest_index"), 0);
    EXPECT_EQ(dry.at("Place Object").at("preflight_status"), "success");

    auto write_args = args;
    write_args.push_back("--write");
    std::string output;
    const auto status = handler.Run(write_args, &rom, &output);
    ASSERT_TRUE(status.ok()) << status << output;
    const auto result = nlohmann::json::parse(output).at("Place Object");
    EXPECT_EQ(result.at("write_status"), "success");
    EXPECT_EQ(result.at("save_status"), "saved");
    EXPECT_EQ(result.at("chest_index"), 0);
    EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), kObjectAllocationPc);
    EXPECT_EQ(rom.data()[kObjectAllocationPc], kObjectHeaderByte0);
    EXPECT_EQ(rom.data()[kObjectAllocationPc + 1], kObjectHeaderByte1);
    const auto door_pointer = rom.ReadLong(zelda3::kDoorPointers);
    ASSERT_TRUE(door_pointer.ok()) << door_pointer.status();
    EXPECT_EQ(SnesToPc(*door_pointer), kObjectAllocationPc + 11);
    EXPECT_EQ(rom.data()[kObjectAllocationPc + 11], 0x81);
    EXPECT_EQ(rom.data()[kObjectAllocationPc + 12], 0x18);

    constexpr int kOldChestBytes = (zelda3::kChestTableCapacityRecords - 1) *
                                   zelda3::kChestTableRecordSize;
    EXPECT_EQ(
        std::vector<uint8_t>(rom.data() + kChestTableDataPc,
                             rom.data() + kChestTableDataPc + kOldChestBytes),
        std::vector<uint8_t>(
            baseline.bytes.begin() + kChestTableDataPc,
            baseline.bytes.begin() + kChestTableDataPc + kOldChestBytes));
    EXPECT_EQ(rom.data()[kChestTableDataPc + kOldChestBytes], 0x00);
    EXPECT_EQ(rom.data()[kChestTableDataPc + kOldChestBytes + 1],
              object_id == 0xFB1 ? 0x80 : 0x00);
    EXPECT_EQ(rom.data()[kChestTableDataPc + kOldChestBytes + 2], 0x33);
    EXPECT_EQ(rom.data()[zelda3::kChestsLengthPointer], 0xF8);
    EXPECT_EQ(rom.data()[zelda3::kChestsLengthPointer + 1], 0x01);
    EXPECT_EQ(
        std::vector<uint8_t>(rom.data() + kObjectDataPc,
                             rom.data() + kObjectDataPc + 12),
        std::vector<uint8_t>(baseline.bytes.begin() + kObjectDataPc,
                             baseline.bytes.begin() + kObjectDataPc + 12));
    EXPECT_EQ(
        std::vector<uint8_t>(
            rom.data() + kObjectPointerTablePc + 3,
            rom.data() + kObjectPointerTablePc + zelda3::kNumberOfRooms * 3),
        std::vector<uint8_t>(baseline.bytes.begin() + kObjectPointerTablePc + 3,
                             baseline.bytes.begin() + kObjectPointerTablePc +
                                 zelda3::kNumberOfRooms * 3));
    EXPECT_EQ(
        std::vector<uint8_t>(
            rom.data() + zelda3::kDoorPointers + 3,
            rom.data() + zelda3::kDoorPointers + zelda3::kNumberOfRooms * 3),
        std::vector<uint8_t>(baseline.bytes.begin() + zelda3::kDoorPointers + 3,
                             baseline.bytes.begin() + zelda3::kDoorPointers +
                                 zelda3::kNumberOfRooms * 3));
    const auto backups = FindBackupArtifacts(cleanup.rom_path);
    ASSERT_EQ(backups.size(), 1u);
    EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const auto reopened_door_pointer = reopened.ReadLong(zelda3::kDoorPointers);
    ASSERT_TRUE(reopened_door_pointer.ok()) << reopened_door_pointer.status();
    EXPECT_EQ(SnesToPc(*reopened_door_pointer), kObjectAllocationPc + 11);
    auto room = zelda3::LoadRoomFromRom(&reopened, 0);
    ASSERT_EQ(room.GetTileObjects().size(), 1u);
    EXPECT_EQ(room.GetTileObjects().front().id_, object_id);
    EXPECT_EQ(room.GetTileObjects().front().x(), 20);
    EXPECT_EQ(room.GetTileObjects().front().y(), 52);
    EXPECT_EQ(room.GetTileObjects().front().GetLayerValue(), 0);
    ASSERT_EQ(room.GetChests().size(), 1u);
    EXPECT_EQ(room.GetChests().front().id, 0x33);
    EXPECT_EQ(room.GetChests().front().size, object_id == 0xFB1);
    ASSERT_EQ(room.GetDoors().size(), 1u);
    EXPECT_EQ(room.GetDoors().front().type,
              zelda3::DoorType::DoubleSidedShutter);
    auto other = zelda3::LoadRoomFromRom(&reopened, 1);
    ASSERT_EQ(other.GetChests().size(), 1u);
    EXPECT_EQ(other.GetChests().front().id, 0x24);
    EXPECT_FALSE(other.GetChests().front().size);
    EXPECT_EQ(ReadRoomObjectPointerPc(reopened, 2), kObjectDataPc);
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectRejectsMissingOrMisappliedReceiptWithoutMutation) {
  const std::vector<std::pair<std::vector<std::string>, std::string>> cases = {
      {{"--id=0xF99"}, "requires --chest-item"},
      {{"--id=0xFB1"}, "requires --chest-item"},
      {{"--id=0x031", "--chest-item=0x33"}, "only valid for stateful chest"}};
  for (const auto& [options, error] : cases) {
    for (const bool write : {false, true}) {
      SCOPED_TRACE(error);
      SCOPED_TRACE(write);
      Rom rom;
      InitializePairedChestPlacementRom(&rom);
      ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
      WriteRomFile(rom, cleanup.rom_path);
      rom.set_filename(cleanup.rom_path.string());
      const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
      std::vector<std::string> args = {"--room=0x00", "--x=20", "--y=52",
                                       "--format=json"};
      args.insert(args.end(), options.begin(), options.end());
      if (write)
        args.push_back("--write");
      handlers::DungeonPlaceObjectCommandHandler handler;
      std::string output;
      const auto status = handler.Run(args, &rom, &output);
      ExpectInvalidArgument(status, error);
      ExpectRomFailedClosed(output, rom, baseline);
    }
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectFullGlobalTableRejectsBothModesWithoutMutation) {
  Rom rom;
  InitializePairedChestPlacementRom(&rom, zelda3::kChestTableCapacityRecords);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  for (const bool write : {false, true}) {
    auto args = std::vector<std::string>{
        "--room=0x00",
        "--id=0xF99",
        "--x=20",
        "--y=52",
        "--chest-item=0x33",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};
    if (write)
      args.push_back("--write");
    handlers::DungeonPlaceObjectCommandHandler handler;
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsResourceExhausted(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("capacity is 168"));
    ExpectRomFailedClosed(output, rom, baseline);
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectProtectedRewardRejectsBothModesBeforeSave) {
  Rom rom;
  InitializePairedChestPlacementRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path, false,
                         kChestTableDataPc + zelda3::kChestTableRecordSize + 2);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  for (const bool write : {false, true}) {
    std::vector<std::string> args = {
        "--room=0x00",
        "--id=0xF99",
        "--x=20",
        "--y=52",
        "--chest-item=0x33",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};
    if (write)
      args.push_back("--write");
    handlers::DungeonPlaceObjectCommandHandler handler;
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("Hack Manifest"));
    ExpectRomFailedClosed(output, rom, baseline);
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectOverlappingCowAndTableRejectsBothModes) {
  Rom rom;
  InitializePairedChestPlacementRom(&rom);
  rom.mutable_data()[zelda3::kChestsLengthPointer] = 0;
  rom.mutable_data()[zelda3::kChestsLengthPointer + 1] = 0;
  ASSERT_TRUE(rom.WriteVector(kChestTableDataPc,
                              std::vector<uint8_t>(
                                  zelda3::kChestTableCapacityBytes, 0xFF))
                  .ok());
  rom.set_dirty(false);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  {
    std::ifstream input(manifest_cleanup.file_path);
    auto manifest = nlohmann::json::parse(input);
    // The 15-byte object stream would end with FF FF at the table's first
    // two FF bytes, so stale-preimage comparison alone cannot detect aliasing.
    const auto overlap = nlohmann::json{
        {"start", absl::StrFormat("0x%06X", PcToSnes(kChestTableDataPc - 13))},
        {"end", absl::StrFormat("0x%06X", PcToSnes(kChestTableDataPc + 2))}};
    auto& objects = manifest["dungeon_stream_regions"]["objects"];
    objects["data_regions"].push_back(overlap);
    objects["allocation_regions"] = nlohmann::json::array({overlap});
    std::ofstream output(manifest_cleanup.file_path, std::ios::trunc);
    output << manifest;
    ASSERT_TRUE(output.good());
  }
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  for (const bool write : {false, true}) {
    std::vector<std::string> args = {
        "--room=0x00",
        "--id=0xF99",
        "--x=20",
        "--y=52",
        "--chest-item=0x33",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};
    if (write)
      args.push_back("--write");
    handlers::DungeonPlaceObjectCommandHandler handler;
    std::string output;
    const auto status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Object and chest save ranges overlap"));
    ExpectRomFailedClosed(output, rom, baseline);
  }
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectSaveFailureRollsBackObjectRewardAndCallerState) {
  Rom rom;
  InitializePairedChestPlacementRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  yaze::test::ScopedRomStagingFailure staging_failure;
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--id=0xF99", "--x=20", "--y=52", "--chest-item=0x33",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);
  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), baseline.bytes);
  EXPECT_EQ(rom.size(), baseline.size);
  EXPECT_EQ(rom.dirty(), baseline.dirty);
  EXPECT_EQ(rom.filename(), baseline.filename);
  EXPECT_EQ(ReadFile(cleanup.rom_path), baseline.disk_bytes);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), baseline.disk_bytes);
}

TEST(DungeonEditCommandsTest,
     PlaceChestObjectRequiredBackupFailureLeavesObjectAndRewardUnchanged) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  InitializePairedChestPlacementRom(&rom);
  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  std::string filename =
      "yaze_paired_chest_backup_" +
      std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count());
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'c');
  ScopedRomArtifactsCleanup cleanup(parent / filename);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  const auto baseline = CaptureRomFailClosedBaseline(rom, cleanup.rom_path);
  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const auto status = handler.Run(
      {"--room=0x00", "--id=0xF99", "--x=20", "--y=52", "--chest-item=0x33",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  ExpectRomFailedClosed(output, rom, baseline);
#endif
}

TEST(DungeonEditCommandsTest,
     PlaceObjectDiskSaveFailureRollsBackCowPlanAndCallerRom) {
  Rom rom;
  InitializeTightObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const int pointer_before = ReadRoomObjectPointerPc(rom, 0);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonPlaceObjectCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--id=0x0031", "--x=1", "--y=2", "--size=6",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), pointer_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);
}

TEST(DungeonEditCommandsTest,
     PlaceObjectProtectedCowRangeRejectsDryRunAndWriteBeforeMutation) {
  Rom rom;
  InitializeTightObjectRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/true);
  rom.set_filename(cleanup.rom_path.string());

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  auto disk_hash_before = zelda3::ComputeSha256(cleanup.rom_path.string());
  ASSERT_TRUE(disk_hash_before.ok()) << disk_hash_before.status();
  const int pointer_before = ReadRoomObjectPointerPc(rom, 0);
  const bool dirty_before = rom.dirty();

  handlers::DungeonPlaceObjectCommandHandler handler;
  const std::vector<std::string> args = {
      "--room=0x00",
      "--id=0x0031",
      "--x=1",
      "--y=2",
      "--size=6",
      absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
      "--format=json"};

  std::string dry_output;
  const absl::Status dry_status = handler.Run(args, &rom, &dry_output);
  EXPECT_EQ(dry_status.code(), absl::StatusCode::kPermissionDenied)
      << dry_status;
  EXPECT_EQ(dry_status.message(), "Write conflict with Hack Manifest");
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("\"manifest_write_policy\": \"block\""));
  EXPECT_THAT(dry_output, HasSubstr("\"preflight_status\": \"failed\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  auto disk_hash_after_dry = zelda3::ComputeSha256(cleanup.rom_path.string());
  ASSERT_TRUE(disk_hash_after_dry.ok()) << disk_hash_after_dry.status();
  EXPECT_EQ(*disk_hash_after_dry, *disk_hash_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), pointer_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::vector<std::string> write_args = args;
  write_args.push_back("--write");
  std::string write_output;
  const absl::Status write_status =
      handler.Run(write_args, &rom, &write_output);
  EXPECT_EQ(write_status.code(), dry_status.code()) << write_status;
  EXPECT_EQ(write_status.message(), dry_status.message());
  EXPECT_THAT(write_output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(write_output, HasSubstr("\"preflight_status\": \"failed\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  auto disk_hash_after_write = zelda3::ComputeSha256(cleanup.rom_path.string());
  ASSERT_TRUE(disk_hash_after_write.ok()) << disk_hash_after_write.status();
  EXPECT_EQ(*disk_hash_after_write, *disk_hash_before);
  EXPECT_EQ(ReadRoomObjectPointerPc(rom, 0), pointer_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeDryRunLeavesRomDiskAndBackupsUnchanged) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"door_index\": 0"));
  EXPECT_THAT(output, HasSubstr("\"direction\": \"South\""));
  EXPECT_THAT(output, HasSubstr("\"old_type\": \"0x18\""));
  EXPECT_THAT(output, HasSubstr("\"new_type\": \"0x00\""));
  EXPECT_THAT(output, HasSubstr("\"type_pc\": \"0x060009\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     RemoveDoorDryRunLeavesRomDiskAndBackupsUnchanged) {
  Rom rom;
  InitializeTwoDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const auto target = zelda3::LoadRoomFromRom(&rom, 0).GetDoors()[1];
  const auto [tx, ty] = target.GetTileCoords();
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonRemoveDoorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", absl::StrFormat("--x=%d", tx),
       absl::StrFormat("--y=%d", ty), "--expect-type=0x02",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"door_index\": 1"));
  EXPECT_THAT(output, HasSubstr("\"doors_before\": 2"));
  EXPECT_THAT(output, HasSubstr("\"doors_after\": 1"));
  EXPECT_THAT(output, HasSubstr("\"preserved_door_count\": 1"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

// OOSR v1 descriptor (320 rooms): the runtime object/door tables also serve
// rooms 0x128..0x13F, which a dev-ROM manifest (296 rooms) does not list.
void AddOosrV1Descriptor(Rom* rom, int extra_room_object_pc) {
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

TEST(DungeonEditCommandsTest,
     RemoveDoorAcceptsLegacyManifestOnOosrRomAndGuardsReservedRooms) {
  for (const bool reserved_room_aliases_target : {false, true}) {
    SCOPED_TRACE(reserved_room_aliases_target);
    Rom rom;
    InitializeTwoDoorTypeRom(&rom);
    // Rooms 0x128..0x13F share the empty stream after room 0's, or room
    // 0x12F shares room 0's stream, which an in-place edit would change.
    AddOosrV1Descriptor(&rom, kObjectDataPc + 0x20);
    if (reserved_room_aliases_target) {
      SetRoomObjectPointer(&rom, 0x12F, kObjectDataPc);
      rom.set_dirty(false);
    }
    ASSERT_EQ(zelda3::ResolveRoomCount(rom.vector()),
              zelda3::kMaxOosrV1DungeonRooms);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteRomFile(rom, cleanup.rom_path);
    WriteObjectCowManifest(manifest_cleanup.file_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);

    const auto target = zelda3::LoadRoomFromRom(&rom, 0).GetDoors()[1];
    const auto [tx, ty] = target.GetTileCoords();
    const std::vector<uint8_t> before = rom.vector();
    handlers::DungeonRemoveDoorCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", absl::StrFormat("--x=%d", tx),
         absl::StrFormat("--y=%d", ty), "--expect-type=0x02",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_EQ(rom.vector(), before);
    if (reserved_room_aliases_target) {
      EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
      EXPECT_THAT(std::string(status.message()),
                  HasSubstr("shared by 2 rooms"));
      continue;
    }
    ASSERT_TRUE(status.ok()) << status << "\n" << output;
    EXPECT_THAT(output, HasSubstr("\"doors_after\": 1"));
  }
}

TEST(DungeonEditCommandsTest, RemoveDoorRejectsManifestOfAnotherTableSize) {
  Rom rom;
  InitializeTwoDoorTypeRom(&rom);
  AddOosrV1Descriptor(&rom, kObjectDataPc + 0x20);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path, false, -1,
                         zelda3::kNumberOfRooms - 1);
  const auto target = zelda3::LoadRoomFromRom(&rom, 0).GetDoors()[1];
  const auto [tx, ty] = target.GetTileCoords();
  handlers::DungeonRemoveDoorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", absl::StrFormat("--x=%d", tx),
       absl::StrFormat("--y=%d", ty), "--expect-type=0x02",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("pointer_count must equal 296 or 320 rooms (got 295)"));
}

TEST(DungeonEditCommandsTest,
     RemoveDoorRejectsStaleExpectedTypeWithoutMutation) {
  Rom rom;
  InitializeTwoDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonRemoveDoorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--expect-type=0x02",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("compare-and-swap"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     RemoveDoorWriteRemovesTargetAndPreservesOtherDoor) {
  Rom rom;
  InitializeTwoDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const zelda3::Room before_room = zelda3::LoadRoomFromRom(&rom, 0);
  ASSERT_EQ(before_room.GetDoors().size(), 2u);
  const auto [remove_x, remove_y] = before_room.GetDoors()[1].GetTileCoords();
  const auto preserved = before_room.GetDoors()[0];

  handlers::DungeonRemoveDoorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", absl::StrFormat("--x=%d", remove_x),
       absl::StrFormat("--y=%d", remove_y), "--expect-type=0x02",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(output, HasSubstr("\"doors_after\": 1"));

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  ASSERT_EQ(room.GetDoors().size(), 1u);
  EXPECT_EQ(room.GetDoors().front().EncodeBytes(), preserved.EncodeBytes());
  EXPECT_EQ(room.GetDoors().front().GetTileCoords(), preserved.GetTileCoords());
}

TEST(DungeonEditCommandsTest, RemoveDoorExpectTypePicksOneOfStackedDoors) {
  // Room 0 stacks door 0 (type 0x18) and door 1 (type 0x00) on (46,58).
  const auto run_remove = [](Rom* rom, const std::string& manifest,
                             const std::string& expect_type, bool write,
                             std::string* output) {
    handlers::DungeonRemoveDoorCommandHandler handler;
    std::vector<std::string> args = {"--room=0x00",
                                     "--x=46",
                                     "--y=58",
                                     "--expect-type=" + expect_type,
                                     "--manifest=" + manifest,
                                     "--format=json"};
    if (write) {
      args.push_back("--write");
    }
    return handler.Run(args, rom, output);
  };

  for (const auto& [expect_type, removed_index, kept_type] :
       std::vector<std::tuple<std::string, int, int>>{{"0x18", 0, 0x00},
                                                      {"0x00", 1, 0x18}}) {
    SCOPED_TRACE(expect_type);
    Rom rom;
    InitializeDoorTypeRom(&rom, /*duplicate_coordinate=*/true);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteRomFile(rom, cleanup.rom_path);
    WriteObjectCowManifest(manifest_cleanup.file_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    ASSERT_EQ(zelda3::LoadRoomFromRom(&rom, 0).GetDoors().size(), 2u);

    std::string output;
    const absl::Status status =
        run_remove(&rom, manifest_cleanup.file_path.string(), expect_type,
                   /*write=*/true, &output);
    ASSERT_TRUE(status.ok()) << status << "\n" << output;
    EXPECT_THAT(output, HasSubstr(absl::StrFormat("\"door_index\": %d",
                                                  removed_index)));
    EXPECT_THAT(output, HasSubstr("\"doors_after\": 1"));

    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
    const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
    ASSERT_EQ(room.GetDoors().size(), 1u);
    EXPECT_EQ(static_cast<int>(room.GetDoors().front().type), kept_type);
    EXPECT_EQ(room.GetDoors().front().GetTileCoords(), std::make_pair(46, 58));
  }

  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);

  // No stacked door has the expected type.
  {
    Rom rom;
    InitializeDoorTypeRom(&rom, /*duplicate_coordinate=*/true);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status =
        run_remove(&rom, manifest_cleanup.file_path.string(), "0x02",
                   /*write=*/false, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("compare-and-swap"));
    EXPECT_EQ(rom.vector(), before);
  }

  // An exact (x, y, type) duplicate stays ambiguous.
  {
    Rom rom;
    InitializeDoorTypeRom(&rom, /*duplicate_coordinate=*/true);
    rom.mutable_data()[kObjectDataPc + 11] = 0x18;
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status =
        run_remove(&rom, manifest_cleanup.file_path.string(), "0x18",
                   /*write=*/false, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Multiple doors match"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest,
     ListPotItemsReportsExactPositionsCoordinatesAndAddresses) {
  Rom rom;
  InitializePotItemRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Pot Items");
  EXPECT_EQ(result.at("room_id"), "0x000");
  EXPECT_EQ(result.at("stream_pc"), "0x00E000");
  EXPECT_EQ(result.at("stream_end_pc"), "0x00E008");
  ASSERT_EQ(result.at("items").size(), 2u);
  EXPECT_EQ(result.at("items")[0].at("index"), 0);
  EXPECT_EQ(result.at("items")[0].at("position"), "0x1234");
  EXPECT_EQ(result.at("items")[0].at("tile_x"), 26);
  EXPECT_EQ(result.at("items")[0].at("tile_y"), 36);
  EXPECT_EQ(result.at("items")[0].at("item_id"), "0x56");
  EXPECT_EQ(result.at("items")[0].at("item_pc"), "0x00E002");
  EXPECT_EQ(result.at("items")[0].at("item_snes"), "0x01E002");
  EXPECT_EQ(result.at("items")[1].at("index"), 1);
  EXPECT_EQ(result.at("items")[1].at("position"), "0x5678");
  EXPECT_EQ(result.at("items")[1].at("item_id"), "0x9A");
  EXPECT_EQ(result.at("items")[1].at("item_pc"), "0x00E005");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, ListPotItemsRejectsMalformedTerminator) {
  Rom rom;
  InitializePotItemRom(&rom);
  rom.mutable_data()[kPotDataPc + 6] = 0xFF;
  rom.mutable_data()[kPotDataPc + 7] = 0x00;
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  EXPECT_TRUE(absl::IsDataLoss(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("truncated record"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

void SetDispatchEntry(Rom* rom, int object_id, uint16_t routine) {
  const int pc = object_id >= 0xF80 ? 0x0085F0 + (object_id - 0xF80) * 2
                                    : 0x008200 + object_id * 2;
  rom->mutable_data()[pc] = routine & 0xFF;
  rom->mutable_data()[pc + 1] = routine >> 8;
}

// Room 0: pots at (10,10), (20,10), (22,10), a hammer peg at (40,10), a pot
// object 0xFB0 whose routine is not the vanilla one at (50,20) and an
// expanded-code object 0x031 at (60,40) on the upper list, and a pot at
// (30,30) on the lower list, with one row per status.
void InitializePotPairingRom(Rom* rom) {
  InitializeTightObjectRom(rom);
  constexpr int kOtherRoomsObjectDataPc = kObjectDataPc + 0x40;
  for (int room_id = 1; room_id < zelda3::kNumberOfRooms; ++room_id) {
    SetRoomObjectPointer(rom, room_id, kOtherRoomsObjectDataPc);
  }
  WriteEmptyObjectStream(rom, kOtherRoomsObjectDataPc);

  std::vector<uint8_t> stream = {0x00, 0x00};
  const auto append_object = [&stream](const zelda3::RoomObject& object) {
    const auto bytes = object.EncodeObjectToBytes();
    stream.insert(stream.end(), {bytes.b1, bytes.b2, bytes.b3});
  };
  append_object(zelda3::RoomObject(0xFAF, 10, 10, 0, 0));
  append_object(zelda3::RoomObject(0x0BC, 20, 10, 1, 0));
  append_object(zelda3::RoomObject(0xF96, 40, 10, 0, 0));
  append_object(zelda3::RoomObject(0xFB0, 50, 20, 0, 0));
  append_object(zelda3::RoomObject(0x031, 60, 40, 0, 0));
  stream.insert(stream.end(), {0xFF, 0xFF});
  append_object(zelda3::RoomObject(0xFAF, 30, 30, 0, 1));
  stream.insert(stream.end(), {0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF});
  ASSERT_TRUE(rom->WriteVector(kObjectDataPc, std::move(stream)).ok());

  SetDispatchEntry(rom, 0x0BC, 0xB376);
  SetDispatchEntry(rom, 0xF96, 0xB493);
  SetDispatchEntry(rom, 0xFAF, 0xB395);
  SetDispatchEntry(rom, 0xFB0, 0xB540);
  SetDispatchEntry(rom, 0x031, 0xB53C);
  ASSERT_TRUE(rom->WriteVector(0x00B53C, {0x22, 0x17, 0x80, 0x2C}).ok());

  SetRoomPotItemPointer(rom, 0, kPotDataPc);
  ASSERT_TRUE(rom->WriteVector(kPotDataPc, {0x14, 0x05, 0x0B,  // paired
                                            0x2C, 0x25, 0x0C,  // lower plane
                                            0x96, 0x05, 0x0D,  // (11,11)
                                            0x50, 0x05, 0x0E,  // the peg
                                            0x00, 0x0A, 0x0F,  // nothing
                                            0x15, 0x05, 0x10,  // bit 0 set
                                            0x3C, 0x2F, 0x11,  // lower pot
                                            0x7C, 0x15, 0x12,  // (62,42)
                                            0xFF, 0xFF})
                  .ok());
  rom->set_dirty(false);
}

TEST(DungeonEditCommandsTest,
     DescribeRelationshipsBindsLiftableAndSpriteSources) {
  Rom rom;
  InitializePotPairingRom(&rom);
  WriteLong(&rom, zelda3::kRoomHeaderPointer,
            PcToSnes(kRoomHeaderPointerTablePc));
  const uint32_t header_snes = PcToSnes(kRoomHeaderDataPc);
  rom.mutable_data()[zelda3::kRoomHeaderPointerBank] = header_snes >> 16;
  rom.mutable_data()[kRoomHeaderPointerTablePc] = header_snes & 0xFF;
  rom.mutable_data()[kRoomHeaderPointerTablePc + 1] = (header_snes >> 8) & 0xFF;
  rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
    SetRoomSpritePointer(&rom, SnesToPc(0x098000), room, zelda3::kSpritesData);
  }
  // A small-key marker belongs to the preceding sprite and consumes no actor slot.
  WriteSpriteStream(&rom, zelda3::kSpritesData, 0,
                    {3, 4, 0x10, 0xFE, 0, 0xE4, 0xFF});
  rom.set_dirty(false);
  const auto before = rom.vector();
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--room=0x00", "--include-relationships", "--format=json"},
                  &rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  EXPECT_EQ(report.at("inspection").at("runtime_qualified"), false);
  EXPECT_EQ(
      report.at("inspection").at("rom_body_sha256").get<std::string>().size(),
      64u);
  EXPECT_EQ(report.at("shared_palette").at("status"), "unavailable");
  EXPECT_EQ(report.at("direct_entrances").at("layout"), "legacy");
  EXPECT_TRUE(report.contains("staircase_resolution"));
  const auto& pot = report.at("pot_items");
  const int slot = pot.at("items").at(0).at("liftable_slot");
  const int index = pot.at("liftables").at("slots").at(slot).at("object_index");
  EXPECT_EQ(report.at("objects").at(index).at("object_id"), "0xFAF");
  EXPECT_EQ(report.at("objects").at(index).at("decoded_object_index"), index);
  EXPECT_EQ(pot.at("liftables").at("slots").at(slot).at("object_source"),
            "room_object_stream");
  EXPECT_EQ(report.at("objects").at(index).at("object_list"), 0);
  ASSERT_EQ(report.at("sprites").size(), 1u);
  EXPECT_EQ(report.at("sprites").at(0).at("index"), 0);
  EXPECT_EQ(report.at("sprites").at(0).at("key_drop"), 1);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     DescribeRelationshipsRejectsUnreadableSelectedHeader) {
  Rom rom;
  InitializePotPairingRom(
      &rom);  // Valid room objects, invalid header pointer table.
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  const auto status =
      handler.Run({"--room=0x00", "--include-relationships", "--format=json"},
                  &rom, &output);
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(status.message()).find("room-header pointer"),
            std::string::npos);
}

TEST(DungeonEditCommandsTest,
     ResolveRoomHeaderPcStrictSupportsOosrV2BehindJslAndRejectsBadLayouts) {
  Rom base_rom;
  InitializePotPairingRom(&base_rom);
  base_rom.mutable_data()[zelda3::kRoomsSpritePointer] = 0x00;
  base_rom.mutable_data()[zelda3::kRoomsSpritePointer + 1] = 0x80;
  for (int room = 0; room < zelda3::kNumberOfRooms; ++room) {
    SetRoomSpritePointer(&base_rom, SnesToPc(0x098000), room,
                         zelda3::kSpritesData);
  }
  WriteSpriteStream(&base_rom, zelda3::kSpritesData, 0, {0xFF});

  std::vector<uint8_t> bytes = base_rom.vector();
  bytes.resize(0x240000, 0);
  yaze::test::InstallExpandedEntranceLoader(bytes);
  const auto put16 = [&](size_t pc, uint16_t v) {
    bytes[pc] = v & 0xFF;
    bytes[pc + 1] = (v >> 8) & 0xFF;
  };
  constexpr uint8_t descriptor[] = {'O',  'O',  'S',  'R', 2,    0,    0x50, 1,
                                    0xBC, 0xEA, 9,    0,   0xA0, 0xFE, 0x0F, 0,
                                    0xFF, 0,    0x40, 1,   0,    0xFE, 0x22, 0,
                                    0,    0xEC, 9,    0,   0xF0, 0xFE, 0x0F, 0};
  std::copy(std::begin(descriptor), std::end(descriptor),
            bytes.begin() + zelda3::kExpandedRoomMetadataPc);
  // $01:B5DC JSL OOSR2_LoadHeaderPtr ($6C:A879) overwrites kRoomHeaderPointer.
  constexpr std::array<uint8_t, 4> jsl_hook{0x22, 0x79, 0xA8, 0x6C};
  std::copy(jsl_hook.begin(), jsl_hook.end(),
            bytes.begin() + zelda3::kRoomHeaderPointer - 1);

  put16(zelda3::Oosr2RoomInspection::HeaderSlot(0x065), 0x8806);
  put16(zelda3::Oosr2RoomInspection::HeaderSlot(0x130), 0x8840);
  put16(zelda3::Oosr2RoomInspection::HeaderSlot(0x14C), 0x9020);
  // Leave room 0x14D unstaged (0x0000).

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  const auto orig_pc = handlers::ResolveRoomHeaderPcStrict(rom, 0x065);
  ASSERT_TRUE(orig_pc.ok()) << orig_pc.status();
  EXPECT_EQ(*orig_pc, 0x110806u);

  const auto v1_pc = handlers::ResolveRoomHeaderPcStrict(rom, 0x130);
  ASSERT_TRUE(v1_pc.ok()) << v1_pc.status();
  EXPECT_EQ(*v1_pc, 0x110840u);

  const auto v2_pc = handlers::ResolveRoomHeaderPcStrict(rom, 0x14C);
  ASSERT_TRUE(v2_pc.ok()) << v2_pc.status();
  EXPECT_EQ(*v2_pc, 0x111020u);

  const auto unstaged = handlers::ResolveRoomHeaderPcStrict(rom, 0x14D);
  EXPECT_EQ(unstaged.status().code(), absl::StatusCode::kFailedPrecondition);

  handlers::DungeonDescribeRoomCommandHandler describe_handler;
  std::string output;
  const auto describe_status = describe_handler.Run(
      {"--room=0x65", "--include-relationships", "--format=json"}, &rom,
      &output);
  ASSERT_TRUE(describe_status.ok()) << describe_status;
  const auto report = nlohmann::json::parse(output);
  EXPECT_EQ(report.at("inspection").at("room_header_pc"), "0x110806");

  // Malformed OOSR v2 descriptor fails closed instead of using JSL operand.
  auto bad_desc = bytes;
  bad_desc[zelda3::kExpandedRoomMetadataPc + 0x14] = 1;
  ASSERT_TRUE(rom.LoadFromData(bad_desc).ok());
  EXPECT_EQ(handlers::ResolveRoomHeaderPcStrict(rom, 0x065).status().code(),
            absl::StatusCode::kFailedPrecondition);

  // Bare $01:B5DC JSL without an OOSR v2 descriptor also fails strictly.
  auto bare_jsl = bytes;
  std::fill(bare_jsl.begin() + zelda3::kExpandedRoomMetadataPc,
            bare_jsl.begin() + zelda3::kExpandedRoomMetadataPc + 6, 0);
  ASSERT_TRUE(rom.LoadFromData(bare_jsl).ok());
  EXPECT_EQ(handlers::ResolveRoomHeaderPcStrict(rom, 0x065).status().code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(DungeonEditCommandsTest, DescribeRelationshipsRejectsUnknownObjectLoader) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  // The ordinary table operand still looks usable, but the compiled loader
  // jumps elsewhere. A dossier must inspect the actual object owner.
  for (uint8_t opcode : {0x22, 0x4C, 0x5C}) {
    SCOPED_TRACE(static_cast<int>(opcode));
    rom.mutable_data()[0x8745] = opcode;
    const auto before = rom.vector();
    handlers::DungeonDescribeRoomCommandHandler handler;
    std::string output;
    const auto status =
        handler.Run({"--room=0", "--include-relationships", "--format=json"},
                    &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status));
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Unsupported compiled room-object loader"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest, DescribeRelationshipsRefusesUnknownRoom) {
  Rom rom;
  InitializePotPairingRom(&rom);
  handlers::DungeonDescribeRoomCommandHandler handler;
  std::string output;
  EXPECT_EQ(
      handler.Run({"--room=0x128", "--include-relationships"}, &rom, &output)
          .code(),
      absl::StatusCode::kOutOfRange);
}

TEST(DungeonEditCommandsTest, ListPotItemsPairsRowsWithReplayedLiftables) {
  Rom rom;
  InitializePotPairingRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output).ok());
  const auto plain = nlohmann::json::parse(output).at("Dungeon Pot Items");
  EXPECT_FALSE(plain.contains("liftables"));
  EXPECT_FALSE(plain.at("items")[0].contains("pair_status"));

  output.clear();
  const absl::Status status = handler.Run(
      {"--room=0x00", "--pair-liftables", "--format=json"}, &rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto result = nlohmann::json::parse(output).at("Dungeon Pot Items");
  const auto& items = result.at("items");
  ASSERT_EQ(items.size(), 8u);
  const char* statuses[] = {
      "paired",   "plane_mismatch", "off_anchor", "non_revealing_target",
      "orphaned", "extra_bits",     "paired",     "unmodeled_target"};
  const int matched_slots[] = {0, 2, 0, 3, -1, 0, 5, -1};
  for (int i = 0; i < 8; ++i) {
    EXPECT_EQ(items[i].at("pair_status"), statuses[i]) << i;
    if (matched_slots[i] >= 0) {
      EXPECT_EQ(items[i].at("liftable_slot"), matched_slots[i]) << i;
    } else {
      EXPECT_FALSE(items[i].contains("liftable_slot")) << i;
    }
  }
  EXPECT_EQ(items[1].at("plane"), "lower");
  EXPECT_EQ(items[6].at("pixel_x"), 240);
  EXPECT_EQ(items[6].at("pixel_y"), 240);
  EXPECT_FALSE(items[0].contains("liftable_routine_hooked"));
  EXPECT_EQ(items[7].at("unmodeled_object_index"), 4);
  EXPECT_FALSE(items[4].contains("unmodeled_object_index"));

  const auto& liftables = result.at("liftables");
  const auto& slots = liftables.at("slots");
  ASSERT_EQ(slots.size(), 6u);
  EXPECT_EQ(slots[0].at("draw_routine"), "vanilla");
  EXPECT_EQ(slots[0].at("routine"), "0x01B395");
  EXPECT_EQ(slots[0].at("kind"), "pot");
  EXPECT_EQ(slots[0].at("attribute"), "0x70");
  EXPECT_EQ(slots[0].at("position"), "0x0514");
  EXPECT_EQ(slots[0].at("object_id"), "0xFAF");
  EXPECT_EQ(slots[0].at("drop"), "paired");
  EXPECT_EQ(slots[0].at("drop_index"), 0);
  EXPECT_EQ(slots[1].at("object_index"), 1);
  EXPECT_EQ(slots[1].at("tile_x"), 20);
  EXPECT_EQ(slots[1].at("drop"), "no_drop_row");
  EXPECT_EQ(slots[2].at("position"), "0x052C");
  EXPECT_EQ(slots[2].at("drop"), "no_drop_row");
  EXPECT_EQ(slots[3].at("kind"), "hammer_peg");
  EXPECT_FALSE(slots[3].contains("drop"));
  EXPECT_EQ(slots[3].at("draw_routine"), "vanilla");
  EXPECT_EQ(slots[4].at("object_id"), "0xFB0");
  EXPECT_EQ(slots[4].at("draw_routine"), "hooked");
  EXPECT_EQ(slots[4].at("routine"), "0x01B540");
  EXPECT_EQ(slots[4].at("drop"), "no_drop_row");
  EXPECT_EQ(slots[5].at("plane"), "lower");
  EXPECT_EQ(slots[5].at("object_list"), 1);
  EXPECT_EQ(slots[5].at("drop_index"), 6);
  EXPECT_EQ(liftables.at("paired_drops"), 2);
  EXPECT_EQ(liftables.at("unpaired_drops"), 6);
  EXPECT_EQ(liftables.at("liftables_without_drop"), 3);
  EXPECT_EQ(liftables.at("hooked_slots"), 1);
  const auto& unmodeled = liftables.at("unmodeled_objects");
  ASSERT_EQ(unmodeled.size(), 1u);
  EXPECT_EQ(unmodeled[0].at("object_index"), 4);
  EXPECT_EQ(unmodeled[0].at("object_id"), "0x031");
  EXPECT_EQ(unmodeled[0].at("routine"), "0x01B53C");
  EXPECT_EQ(unmodeled[0].at("jump_target"), "0x2C8017");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetPotItemDryRunLeavesRomDiskAndBackupsUnchanged) {
  Rom rom;
  InitializePotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WritePotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"position\": \"0x1234\""));
  EXPECT_THAT(output, HasSubstr("\"old_item\": \"0x56\""));
  EXPECT_THAT(output, HasSubstr("\"new_item\": \"0x06\""));
  EXPECT_THAT(output, HasSubstr("\"item_pc\": \"0x00E002\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest,
     SetPotItemRequiresManifestAndExactPositionItemCas) {
  handlers::DungeonSetPotItemCommandHandler handler;

  {
    Rom rom;
    InitializePotItemRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--index=0", "--expect-position=0x1234",
                     "--expect-item=0x56", "--item=0x06", "--format=json"},
                    &rom, &output);
    EXPECT_TRUE(absl::IsInvalidArgument(status)) << status;
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }

  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path);
  for (const auto& [position, item] :
       std::array<std::pair<const char*, const char*>, 2>{
           {{"0x1235", "0x56"}, {"0x1234", "0x57"}}}) {
    SCOPED_TRACE(absl::StrFormat("%s/%s", position, item));
    Rom rom;
    InitializePotItemRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--index=0",
         "--expect-position=" + std::string(position),
         "--expect-item=" + std::string(item), "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("compare-and-swap failed"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsSharedOverlappingAndInteriorPointers) {
  struct Case {
    int pointer_pc;
    const char* message;
  };
  const std::array<Case, 3> cases = {{
      {kPotDataPc, "shared by 2 rooms"},
      {kPotDataPc + 3, "overlaps PC range"},
      {kPotDataPc + 2, "Pot-item stream inventory is invalid at room 0x001"},
  }};
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path);

  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.message);
    Rom rom;
    InitializePotItemRom(&rom);
    SetRoomPotItemPointer(&rom, 1, test_case.pointer_pc);
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();

    handlers::DungeonSetPotItemCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--index=0", "--expect-position=0x1234",
         "--expect-item=0x56", "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);

    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr(test_case.message));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsMalformedSelectedStreamAndPartialInventory) {
  handlers::DungeonSetPotItemCommandHandler handler;

  {
    Rom rom;
    InitializePotItemRom(&rom);
    rom.mutable_data()[kPotDataPc + 6] = 0xFF;
    rom.mutable_data()[kPotDataPc + 7] = 0x00;
    rom.set_dirty(false);
    ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                       ".manifest.json");
    WritePotItemManifest(manifest_cleanup.file_path);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--index=0", "--expect-position=0x1234",
         "--expect-item=0x56", "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Pot-item stream inventory is invalid"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }

  {
    Rom rom;
    InitializePotItemRom(&rom);
    ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                       ".manifest.json");
    WritePotItemManifest(manifest_cleanup.file_path, /*protected_pc=*/-1,
                         /*pointer_count=*/zelda3::kNumberOfRooms - 1);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--index=0", "--expect-position=0x1234",
         "--expect-item=0x56", "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("pointer_count must equal 296 rooms"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsMalformedPredecessorThatConsumesSelectedBytes) {
  Rom rom;
  InitializePotItemRom(&rom);
  constexpr int kMalformedPredecessorPc = kPotDataPc - 1;
  rom.mutable_data()[kMalformedPredecessorPc] = 0x00;
  SetRoomPotItemPointer(&rom, 1, kMalformedPredecessorPc);
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path, /*protected_pc=*/-1,
                       /*pointer_count=*/zelda3::kNumberOfRooms,
                       /*data_start_pc=*/kMalformedPredecessorPc);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Pot-item stream inventory is invalid at room 0x001"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsUnrelatedMalformedRoomInCompleteInventory) {
  Rom rom;
  InitializePotItemRom(&rom);
  SetRoomPotItemPointer(&rom, 1, kOtherPotDataPc + 2);
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Pot-item stream inventory is invalid at room 0x001"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetPotItemRejectsProtectedByteWithoutMutationOrArtifacts) {
  Rom rom;
  InitializePotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WritePotItemManifest(manifest_cleanup.file_path, kPotItemBytePc);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("conflicts with Hack Manifest"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest, SetPotItemWriteChangesOneByteBacksUpAndReopens) {
  Rom rom;
  InitializePotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WritePotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  EXPECT_THAT(output, HasSubstr("\"readback_status\": \"pre_save_verified\""));
  std::vector<uint8_t> expected = before;
  expected[kPotItemBytePc] = 0x06;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());

  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  zelda3::Room reopened_room(0, &reopened);
  reopened_room.LoadPotItems();
  ASSERT_EQ(reopened_room.GetPotItems().size(), 2u);
  EXPECT_EQ(reopened_room.GetPotItems()[0].position, 0x1234);
  EXPECT_EQ(reopened_room.GetPotItems()[0].item, 0x06);
  EXPECT_EQ(reopened_room.GetPotItems()[1].position, 0x5678);
  EXPECT_EQ(reopened_room.GetPotItems()[1].item, 0x9A);
}

TEST(DungeonEditCommandsTest,
     ListPotItemsReadsBankNamedByRevealPotItemOperand) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
  // Bank $01 decoy at the same pointer word must not be read.
  ASSERT_TRUE(rom.WriteVector(0x008000, {0xAA, 0xAA, 0xBB, 0xFF, 0xFF}).ok());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonListPotItemsCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Pot Items");
  EXPECT_EQ(result.at("stream_pc"), "0x2D0000");
  EXPECT_EQ(result.at("stream_end_pc"), "0x2D0008");
  ASSERT_EQ(result.at("items").size(), 2u);
  EXPECT_EQ(result.at("items")[0].at("position"), "0x1234");
  EXPECT_EQ(result.at("items")[0].at("item_id"), "0x56");
  EXPECT_EQ(result.at("items")[0].at("item_pc"), "0x2D0002");
  EXPECT_EQ(result.at("items")[0].at("item_snes"), "0x5A8002");
  EXPECT_EQ(result.at("items")[1].at("position"), "0x5678");
  EXPECT_EQ(result.at("items")[1].at("item_id"), "0x9A");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());

  // The same pointer word resolves into bank $01 once the operand says so.
  SetPotItemBankOperand(&rom, 0x01);
  rom.set_dirty(false);
  std::string vanilla_output;
  const absl::Status vanilla_status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &vanilla_output);
  ASSERT_TRUE(vanilla_status.ok()) << vanilla_status;
  const auto vanilla_report = nlohmann::json::parse(vanilla_output);
  const auto& vanilla_result = vanilla_report.at("Dungeon Pot Items");
  EXPECT_EQ(vanilla_result.at("stream_pc"), "0x008000");
  ASSERT_EQ(vanilla_result.at("items").size(), 1u);
  EXPECT_EQ(vanilla_result.at("items")[0].at("position"), "0xAAAA");
  EXPECT_EQ(vanilla_result.at("items")[0].at("item_snes"), "0x018002");
}

TEST(DungeonEditCommandsTest, ListPotItemsRejectsUnreadableOperandBank) {
  for (const int bank_value : {0x7E, 0x7F, 0xFE, 0xFF}) {
    const auto bank = static_cast<uint8_t>(bank_value);
    SCOPED_TRACE(absl::StrFormat("bank 0x%02X", bank));
    Rom rom;
    InitializeRelocatedPotItemRom(&rom);
    SetPotItemBankOperand(&rom, bank);
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();

    handlers::DungeonListPotItemsCommandHandler handler;
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr(absl::StrFormat("pot-item data bank 0x%02X", bank)));
    EXPECT_THAT(std::string(status.message()), HasSubstr("0x00E6C8"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemAcceptsBank5AManifestWhenOperandIsBank5A) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteRelocatedPotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const std::string manifest_arg =
      absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string());

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string dry_output;
  const absl::Status dry = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06", manifest_arg, "--format=json"},
      &rom, &dry_output);
  ASSERT_TRUE(dry.ok()) << dry << "\n" << dry_output;
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("0x2D0002"));
  EXPECT_THAT(dry_output, HasSubstr("0x5A8002"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);

  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--index=0", "--expect-position=0x1234",
                   "--expect-item=0x56", "--item=0x06", manifest_arg, "--write",
                   "--format=json"},
                  &rom, &output);
  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  std::vector<uint8_t> expected = before;
  expected[kRelocatedPotItemBytePc] = 0x06;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  zelda3::Room reopened_room(0, &reopened);
  reopened_room.LoadPotItems();
  ASSERT_EQ(reopened_room.GetPotItems().size(), 2u);
  EXPECT_EQ(reopened_room.GetPotItems()[0].position, 0x1234);
  EXPECT_EQ(reopened_room.GetPotItems()[0].item, 0x06);
  EXPECT_EQ(reopened_room.GetPotItems()[1].position, 0x5678);
  EXPECT_EQ(reopened_room.GetPotItems()[1].item, 0x9A);
}

// A region written as 0x5A8000-0x5AFFFF is half-open: it ends one byte before
// the bank end and is still a valid bank-$5A layout.
TEST(DungeonEditCommandsTest, SetPotItemAcceptsBank5AManifestEndingAt5AFFFF) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteRelocatedPotItemManifest(manifest_cleanup.file_path, 0x5AFFFF);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("0x2D0002"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetPotItemRefusesBank5AManifestWhenOperandIsStillBank01) {
  for (const bool write : {false, true}) {
    SCOPED_TRACE(write ? "write" : "dry-run");
    Rom rom;
    InitializeRelocatedPotItemRom(&rom);
    SetPotItemBankOperand(&rom, 0x01);
    ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
    ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                       ".manifest.json");
    WriteRomFile(rom, cleanup.rom_path);
    WriteRelocatedPotItemManifest(manifest_cleanup.file_path);
    rom.set_filename(cleanup.rom_path.string());
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();
    const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

    std::vector<std::string> args = {
        "--room=0x00",
        "--index=0",
        "--expect-position=0x1234",
        "--expect-item=0x56",
        "--item=0x06",
        absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
        "--format=json"};
    if (write) {
      args.push_back("--write");
    }
    handlers::DungeonSetPotItemCommandHandler handler;
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);

    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("layout pointer bank 0x5A"));
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("ROM pot-item data bank 0x01"));
    EXPECT_THAT(std::string(status.message()), HasSubstr("0x00E6C8"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
    EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
    EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  }
}

TEST(DungeonEditCommandsTest,
     SetPotItemRefusesBank01ManifestWhenOperandIsBank5A) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("layout pointer bank 0x01"));
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("ROM pot-item data bank 0x5A"));
  EXPECT_THAT(std::string(status.message()), HasSubstr("0x00E6C8"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetPotItemDiskSaveFailureRollsBackCallerRom) {
  Rom rom;
  InitializePotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WritePotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonSetPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--index=0", "--expect-position=0x1234",
       "--expect-item=0x56", "--item=0x06",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"readback_status\": \"pre_save_verified\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);
}

constexpr char kEmptyPotStreamSha256[] =
    "ca2fd00fa001190744c15c317643ab092e7048ce086a243e2be9437c898de1bb";

TEST(DungeonEditCommandsTest,
     AppendPotItemCowFromAliasedEmptyPreservesSharedTerminator) {
  Rom rom;
  InitializePotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WritePotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> shared_before(
      before.begin() + kOtherPotDataPc, before.begin() + kOtherPotDataPc + 2);

  handlers::DungeonAppendPotItemCommandHandler handler;
  std::string dry_output;
  const absl::Status dry = handler.Run(
      {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
       absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &dry_output);
  ASSERT_TRUE(dry.ok()) << dry << "\n" << dry_output;
  EXPECT_THAT(dry_output, HasSubstr("\"mode\": \"dry-run\""));
  EXPECT_THAT(dry_output, HasSubstr("\"storage_strategy\": \"copy_on_write\""));
  EXPECT_THAT(dry_output,
              HasSubstr("\"stream_alias_status\": \"exact_alias\""));
  EXPECT_THAT(dry_output, HasSubstr("\"position\": \"0x0C70\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());

  std::string write_output;
  const absl::Status written = handler.Run(
      {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
       absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &write_output);
  ASSERT_TRUE(written.ok()) << written << "\n" << write_output;
  EXPECT_THAT(write_output, HasSubstr("\"verified_reload\": true"));
  EXPECT_THAT(write_output, HasSubstr("\"status\": \"success\""));
  EXPECT_NE(rom.vector(), before);
  EXPECT_EQ(std::vector<uint8_t>(rom.vector().begin() + kOtherPotDataPc,
                                 rom.vector().begin() + kOtherPotDataPc + 2),
            shared_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  zelda3::Room room1(1, &reopened);
  room1.LoadPotItems();
  ASSERT_EQ(room1.GetPotItems().size(), 1u);
  EXPECT_EQ(room1.GetPotItems()[0].position, 0x0C70);
  EXPECT_EQ(room1.GetPotItems()[0].item, 0x0B);
  EXPECT_EQ(room1.GetPotItems()[0].GetTileX(), 56);
  EXPECT_EQ(room1.GetPotItems()[0].GetTileY(), 24);

  zelda3::Room peer(2, &reopened);
  peer.LoadPotItems();
  EXPECT_TRUE(peer.GetPotItems().empty());
}

TEST(DungeonEditCommandsTest,
     LegacyPotManifestOnOosrRomGuardsUncoveredLiveLists) {
  // Room 0x131 sits past a 296-room manifest: the $FFFE sentinel, a live
  // list elsewhere, or a live list inside room 0's stream.
  struct Case {
    uint16_t room_131_word;
    bool set_ok;
  };
  for (const Case c :
       {Case{0xFFFE, true}, Case{0xE040, true}, Case{0xE003, false}}) {
    SCOPED_TRACE(absl::StrFormat("0x%04X", c.room_131_word));
    Rom rom;
    InitializePotItemRom(&rom);
    AddOosrV1Descriptor(&rom, kObjectDataPc);
    for (int room_id = zelda3::kNumberOfRooms;
         room_id < zelda3::kMaxOosrV1DungeonRooms; ++room_id) {
      const uint16_t word = room_id == 0x131 ? c.room_131_word : 0xFFFE;
      rom.mutable_data()[zelda3::kRoomItemsPointers + room_id * 2] =
          word & 0xFF;
      rom.mutable_data()[zelda3::kRoomItemsPointers + room_id * 2 + 1] =
          word >> 8;
    }
    rom.set_dirty(false);
    ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                       ".manifest.json");
    WritePotItemManifest(manifest_cleanup.file_path);
    const std::vector<uint8_t> before = rom.vector();

    // An in-place set may run beside an uncovered list it does not touch.
    handlers::DungeonSetPotItemCommandHandler set_handler;
    std::string output;
    const absl::Status set = set_handler.Run(
        {"--room=0x00", "--index=0", "--expect-position=0x1234",
         "--expect-item=0x56", "--item=0x06",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_EQ(rom.vector(), before);
    if (c.set_ok) {
      EXPECT_TRUE(set.ok()) << set << "\n" << output;
    } else {
      EXPECT_TRUE(absl::IsFailedPrecondition(set)) << set;
      EXPECT_THAT(std::string(set.message()),
                  HasSubstr("overlaps the live list of room 0x131"));
    }

    // Append allocates, so any uncovered live list refuses it.
    handlers::DungeonAppendPotItemCommandHandler append_handler;
    const absl::Status append = append_handler.Run(
        {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
         absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_EQ(rom.vector(), before);
    if (c.room_131_word == 0xFFFE) {
      EXPECT_TRUE(append.ok()) << append << "\n" << output;
    } else {
      EXPECT_TRUE(absl::IsFailedPrecondition(append)) << append;
      EXPECT_THAT(std::string(append.message()),
                  HasSubstr("room 0x131 has a live list"));
    }
  }
}

TEST(DungeonEditCommandsTest, AppendPotItemStaysInsideRelocatedBank) {
  Rom rom;
  InitializeRelocatedPotItemRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteRelocatedPotItemManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonAppendPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
       absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);
  ASSERT_TRUE(status.ok()) << status << "\n" << output;
  EXPECT_THAT(output, HasSubstr("\"verified_reload\": true"));

  const int table_begin = zelda3::kRoomItemsPointers;
  const int table_end = table_begin + zelda3::kNumberOfRooms * 2;
  ASSERT_EQ(rom.vector().size(), before.size());
  size_t changed = 0;
  for (size_t pc = 0; pc < before.size(); ++pc) {
    if (rom.vector()[pc] == before[pc]) {
      continue;
    }
    ++changed;
    const bool in_table = pc >= static_cast<size_t>(table_begin) &&
                          pc < static_cast<size_t>(table_end);
    const bool in_bank = pc >= static_cast<size_t>(kRelocatedPotDataPc) &&
                         pc < static_cast<size_t>(kRelocatedPotDataEndPc);
    ASSERT_TRUE(in_table || in_bank)
        << absl::StrFormat("unexpected write at PC 0x%06X", pc);
  }
  EXPECT_GT(changed, 0u);
  EXPECT_EQ(rom.vector()[zelda3::kRoomItemsBankOperand], kRelocatedPotBank);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  zelda3::Room room1(1, &reopened);
  room1.LoadPotItems();
  ASSERT_EQ(room1.GetPotItems().size(), 1u);
  EXPECT_EQ(room1.GetPotItems()[0].position, 0x0C70);
  EXPECT_EQ(room1.GetPotItems()[0].item, 0x0B);
  zelda3::Room room0(0, &reopened);
  room0.LoadPotItems();
  ASSERT_EQ(room0.GetPotItems().size(), 2u);
  EXPECT_EQ(room0.GetPotItems()[0].position, 0x1234);
  zelda3::Room peer(2, &reopened);
  peer.LoadPotItems();
  EXPECT_TRUE(peer.GetPotItems().empty());
}

TEST(DungeonEditCommandsTest, AppendPotItemRejectsCountAndHashCasMisses) {
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path);
  handlers::DungeonAppendPotItemCommandHandler handler;

  {
    Rom rom;
    InitializePotItemRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=1",
         absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("count compare-and-swap failed"));
    EXPECT_EQ(rom.vector(), before);
  }
  {
    Rom rom;
    InitializePotItemRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
         "--expect-stream-sha256="
         "0000000000000000000000000000000000000000000000000000000000000000",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("stream sha256 compare-and-swap failed"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest, AppendPotItemRejectsWhenAllocationExhausted) {
  Rom rom;
  InitializePotItemRom(&rom);
  // Shrink allocation to only the already-occupied bytes so first-fit fails.
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WritePotItemManifest(manifest_cleanup.file_path, /*protected_pc=*/-1,
                       /*pointer_count=*/zelda3::kNumberOfRooms,
                       /*data_start_pc=*/kPotDataPc);
  // Overwrite allocation_regions end to equal the occupied unique stream end.
  {
    std::ofstream out(manifest_cleanup.file_path, std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << absl::StrFormat(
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
  }
})json",
        PcToSnes(zelda3::kRoomItemsPointers), zelda3::kNumberOfRooms,
        PcToSnes(kPotDataPc), PcToSnes(kPotDataEndPc), PcToSnes(kPotDataPc),
        PcToSnes(kPotDataPc + 8));
  }
  const std::vector<uint8_t> before = rom.vector();
  handlers::DungeonAppendPotItemCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x01", "--x=56", "--y=24", "--item=0x0B", "--expect-count=0",
       absl::StrFormat("--expect-stream-sha256=%s", kEmptyPotStreamSha256),
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);
  EXPECT_TRUE(absl::IsResourceExhausted(status)) << status;
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsStaleExpectedTypeWithoutMutation) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x1A",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("compare-and-swap failed"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetDoorTypeRejectsInvalidDoorTypeValues) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();
  handlers::DungeonSetDoorTypeCommandHandler handler;

  for (const std::string& type : {"0x19", "0x68"}) {
    SCOPED_TRACE(type);
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--x=46", "--y=58", "--type=" + type,
         "--expect-type=0x18",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    ExpectInvalidArgument(status, "even door type");
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsMissingAndAmbiguousCoordinates) {
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  handlers::DungeonSetDoorTypeCommandHandler handler;

  {
    Rom rom;
    InitializeDoorTypeRom(&rom);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--x=45", "--y=58", "--type=0x00", "--expect-type=0x18",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsNotFound(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr("No door matches"));
    EXPECT_EQ(rom.vector(), before);
  }

  {
    Rom rom;
    InitializeDoorTypeRom(&rom, /*duplicate_coordinate=*/true);
    const std::vector<uint8_t> before = rom.vector();
    std::string output;
    const absl::Status status = handler.Run(
        {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
         absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
         "--format=json"},
        &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("Multiple doors match"));
    EXPECT_EQ(rom.vector(), before);
  }
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsAliasedSelectedStreamWithoutMutation) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("shared by 2 rooms"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsOverlappingSelectedStreamWithoutMutation) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ASSERT_TRUE(
      rom.WriteVector(kObjectDataPc, {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xF0, 0xFF, 0x81, 0x18, 0xFF, 0xFF})
          .ok());
  SetRoomObjectPointer(&rom, 0, kObjectDataPc + 2);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc);
  WriteLong(&rom, zelda3::kDoorPointers, PcToSnes(kObjectDataPc + 10));
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("overlaps PC range"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetDoorTypeAllowsUnrelatedMalformedObjectStream) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  SetRoomObjectPointer(&rom, 1, kObjectDataPc + 0x80);
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"preflight_status\": \"success\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsMalformedPointerInsideSelectedStream) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  constexpr int kSelectedStreamPc = kObjectDataEndPc - 12;
  constexpr int kSelectedDoorPc = kSelectedStreamPc + 8;
  constexpr int kSelectedTypePc = kSelectedDoorPc + 1;
  ASSERT_TRUE(
      rom.WriteVector(kSelectedStreamPc,
                      {kObjectHeaderByte0, kObjectHeaderByte1, 0xFF, 0xFF, 0xFF,
                       0xFF, 0xF0, 0xFF, 0x81, 0x18, 0xFF, 0xFF})
          .ok());
  SetRoomObjectPointer(&rom, 0, kSelectedStreamPc);
  SetRoomObjectPointer(&rom, 1, kSelectedTypePc);
  WriteLong(&rom, zelda3::kDoorPointers, PcToSnes(kSelectedDoorPc));
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("starts inside selected object stream"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsPartialManifestPointerInventory) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/false,
                         /*protected_pc=*/-1,
                         /*pointer_count=*/zelda3::kNumberOfRooms - 1);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("pointer_count must equal 296 rooms"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsOtherRoomDoorPointerInsideSelectedStream) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  WriteLong(&rom, zelda3::kDoorPointers + 3, PcToSnes(kDoorTypePc));
  rom.set_dirty(false);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteObjectCowManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("door pointer PC 0x060009 points inside selected"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDoorTypeRejectsProtectedByteWithoutMutationOrArtifacts) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path,
                         /*protect_allocation=*/false, kDoorTypePc);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("conflicts with Hack Manifest"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
}

TEST(DungeonEditCommandsTest, SetDoorTypeWriteChangesOneByteBacksUpAndReopens) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(output, HasSubstr("\"mode\": \"write\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_status\": \"saved\""));
  EXPECT_THAT(output, HasSubstr("\"readback_status\": \"pre_save_verified\""));
  std::vector<uint8_t> expected = before;
  expected[kDoorTypePc] = 0x00;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());

  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  const zelda3::Room room = zelda3::LoadRoomFromRom(&reopened, 0);
  ASSERT_EQ(room.GetDoors().size(), 1u);
  const auto& door = room.GetDoors().front();
  EXPECT_EQ(door.GetTileCoords(), std::make_pair(46, 58));
  EXPECT_EQ(door.direction, zelda3::DoorDirection::South);
  EXPECT_EQ(door.position, 8);
  EXPECT_EQ(door.type, zelda3::DoorType::NormalDoor);
}

TEST(DungeonEditCommandsTest, SetDoorTypeDiskSaveFailureRollsBackCallerRom) {
  Rom rom;
  InitializeDoorTypeRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteObjectCowManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  handlers::DungeonSetDoorTypeCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      {"--room=0x00", "--x=46", "--y=58", "--type=0x00", "--expect-type=0x18",
       absl::StrFormat("--manifest=%s", manifest_cleanup.file_path.string()),
       "--write", "--format=json"},
      &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"readback_status\": \"pre_save_verified\""));
  EXPECT_THAT(output, HasSubstr("\"write_status\": \"success\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 1);
}

TEST(DungeonEditCommandsTest,
     DungeonPaletteCommandsAreRegisteredWithSafetyHelp) {
  auto& registry = CommandRegistry::Instance();
  EXPECT_TRUE(registry.HasCommand("dungeon-get-palette"));
  EXPECT_TRUE(registry.HasCommand("dungeon-set-palette-color"));

  const std::string get_help = registry.GenerateHelp("dungeon-get-palette");
  EXPECT_THAT(get_help, HasSubstr("--room"));
  EXPECT_THAT(get_help, HasSubstr("--index"));

  const std::string set_help =
      registry.GenerateHelp("dungeon-set-palette-color");
  EXPECT_THAT(set_help, HasSubstr("--expect-palette-set"));
  EXPECT_THAT(set_help, HasSubstr("--expect-palette-index"));
  EXPECT_THAT(set_help, HasSubstr("--expect-color"));
  EXPECT_THAT(set_help, HasSubstr("--manifest"));
  EXPECT_THAT(set_help, HasSubstr("--write"));
}

TEST(DungeonEditCommandsTest,
     DungeonRoomHeaderReportsFullEightBitPaletteSetId) {
  Rom rom;
  InitializeRoomHeaderRom(&rom);
  rom.mutable_data()[kRoomHeaderDataPc + 1] = 0xC1;
  rom.set_dirty(false);

  handlers::DungeonRoomHeaderCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  EXPECT_EQ(report.at("Room Header Debug").at("decoded").at("palette"), 0xC1);
}

TEST(DungeonEditCommandsTest,
     GetDungeonPaletteResolvesFullSetAndSharedAliasFanout) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  const std::vector<uint8_t> before = rom.vector();

  handlers::DungeonGetPaletteCommandHandler handler;
  std::string output;
  const absl::Status status =
      handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Dungeon Palette");
  EXPECT_EQ(result.at("room_id"), "0x000");
  EXPECT_EQ(result.at("palette_set_id"), "0x40");
  EXPECT_EQ(result.at("resolved_palette_index"), kDungeonPaletteIndex);
  EXPECT_EQ(result.at("palette_pointer_offset"), "0x08");
  EXPECT_EQ(result.at("palette_pointer_word"), "0x02D0");
  EXPECT_EQ(result.at("scope"), "shared_global_dungeon_palette");
  EXPECT_EQ(result.at("affected_room_count"), 2);
  ASSERT_EQ(result.at("affected_rooms").size(), 2u);
  EXPECT_EQ(result.at("affected_rooms")[0], "0x000");
  EXPECT_EQ(result.at("affected_rooms")[1], "0x001");
  ASSERT_EQ(result.at("colors").size(), 90u);
  EXPECT_EQ(result.at("colors")[kDungeonPaletteColorIndex].at("index"),
            kDungeonPaletteColorIndex);
  EXPECT_EQ(result.at("colors")[kDungeonPaletteColorIndex].at("snes_color"),
            "0x1234");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());

  // The decimal-or-0x parser must accept the last legal color index.
  std::string indexed_output;
  const absl::Status indexed_status = handler.Run(
      {"--room=0x00", "--index=0x59", "--format=json"}, &rom, &indexed_output);
  ASSERT_TRUE(indexed_status.ok()) << indexed_status;
  const auto indexed_report = nlohmann::json::parse(indexed_output);
  EXPECT_EQ(indexed_report.at("Dungeon Palette").at("color_index"), 89);
  EXPECT_EQ(rom.vector(), before);
}

TEST(DungeonEditCommandsTest,
     DungeonPaletteCommandsRejectUnsupportedJapaneseAndEuropeanLayouts) {
  handlers::DungeonGetPaletteCommandHandler handler;
  for (const uint8_t destination_code : {uint8_t{0x00}, uint8_t{0x02}}) {
    SCOPED_TRACE(static_cast<int>(destination_code));
    Rom rom;
    InitializeDungeonPaletteRom(&rom);
    rom.mutable_data()[0x7FD9] = destination_code;
    rom.set_dirty(false);
    const std::vector<uint8_t> before = rom.vector();

    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--format=json"}, &rom, &output);

    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()),
                HasSubstr("support only the US/OOS table layout"));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteDryRunIsManifestCheckedAndImmutable) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      DungeonPaletteSetArgs(manifest_cleanup.file_path), &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Set Dungeon Palette Color");
  EXPECT_EQ(result.at("mode"), "dry-run");
  EXPECT_EQ(result.at("status"), "dry-run");
  EXPECT_EQ(result.at("preflight_status"), "success");
  EXPECT_EQ(result.at("palette_set_id"), "0x40");
  EXPECT_EQ(result.at("resolved_palette_index"), kDungeonPaletteIndex);
  EXPECT_EQ(result.at("affected_rooms"),
            nlohmann::json::array({"0x000", "0x001"}));
  EXPECT_EQ(result.at("color_pc"),
            absl::StrFormat("0x%06X", kDungeonPaletteColorPc));
  EXPECT_EQ(result.at("old_color"), "0x1234");
  EXPECT_EQ(result.at("new_color"), "0x4321");
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest, SetDungeonPaletteRequiresManifestAndExactCas) {
  handlers::DungeonSetPaletteColorCommandHandler handler;

  {
    Rom rom;
    InitializeDungeonPaletteRom(&rom);
    std::string output;
    const absl::Status status =
        handler.Run({"--room=0x00", "--index=7", "--expect-palette-set=0x40",
                     "--expect-palette-index=4", "--expect-color=0x1234",
                     "--color=0x4321", "--format=json"},
                    &rom, &output);
    ExpectInvalidArgument(status, "manifest");
  }

  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  const std::vector<uint8_t> before = rom.vector();

  struct CasCase {
    size_t argument_index;
    const char* replacement;
    const char* message;
  };
  const std::array<CasCase, 3> cases = {{
      {2, "--expect-palette-set=0x00", "Palette-set CAS failed"},
      {3, "--expect-palette-index=5", "Resolved palette CAS failed"},
      {4, "--expect-color=0x1235", "Color CAS failed"},
  }};
  for (const CasCase& test_case : cases) {
    auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
    args[test_case.argument_index] = test_case.replacement;
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);
    EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
    EXPECT_THAT(std::string(status.message()), HasSubstr(test_case.message));
    EXPECT_EQ(rom.vector(), before);
    EXPECT_FALSE(rom.dirty());
  }
}

TEST(DungeonEditCommandsTest,
     DungeonPaletteRejectsMalformedReferencedMappingButIgnoresUnusedRows) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  const std::vector<uint8_t> valid_before = rom.vector();

  handlers::DungeonGetPaletteCommandHandler get_handler;
  std::string valid_output;
  ASSERT_TRUE(
      get_handler.Run({"--room=0x00", "--format=json"}, &rom, &valid_output)
          .ok());
  EXPECT_EQ(rom.vector(), valid_before);

  rom.mutable_data()[zelda3::kPalettesetIdsAddress + kDungeonPaletteSetId * 4] =
      0x01;
  rom.set_dirty(false);
  const std::vector<uint8_t> malformed_before = rom.vector();
  std::string output;
  const absl::Status status =
      get_handler.Run({"--room=0x00", "--format=json"}, &rom, &output);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("malformed dungeon palette pointer offset"));
  EXPECT_EQ(rom.vector(), malformed_before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest, SetDungeonPaletteRejectsRangeBit15AndNoOp) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  handlers::DungeonSetPaletteColorCommandHandler handler;
  const std::vector<uint8_t> before = rom.vector();

  {
    auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
    args[1] = "--index=90";
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);
    ExpectInvalidArgument(status, "--index");
  }
  {
    auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
    args[5] = "--color=0x8000";
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);
    ExpectInvalidArgument(status, "15-bit");
  }
  {
    auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path, "0x1234");
    std::string output;
    const absl::Status status = handler.Run(args, &rom, &output);
    ExpectInvalidArgument(status, "no-op");
  }
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());

  rom.mutable_data()[kDungeonPaletteColorPc] = 0x34;
  rom.mutable_data()[kDungeonPaletteColorPc + 1] = 0x92;
  rom.set_dirty(false);
  const std::vector<uint8_t> bit15_before = rom.vector();
  std::string output;
  const absl::Status status = handler.Run(
      DungeonPaletteSetArgs(manifest_cleanup.file_path), &rom, &output);
  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()), HasSubstr("not a 15-bit"));
  EXPECT_EQ(rom.vector(), bit15_before);
  EXPECT_FALSE(rom.dirty());
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteRejectsManifestProtectedSecondByte) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path,
                             kDungeonPaletteColorPc + 1);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(
      DungeonPaletteSetArgs(manifest_cleanup.file_path), &rom, &output);

  EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("conflicts with Hack Manifest"));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteWriteRejectsPreexistingDirtyCallerRom) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  ASSERT_TRUE(rom.WriteByte(kUnrelatedPaletteBaselinePc, 0x5A).ok());
  ASSERT_TRUE(rom.dirty());
  const std::vector<uint8_t> caller_before = rom.vector();

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("requires a clean file-backed ROM"));
  EXPECT_EQ(rom.vector(), caller_before);
  EXPECT_TRUE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteWriteRejectsCleanFlagWithDiskByteMismatch) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.mutable_data()[kUnrelatedPaletteBaselinePc] = 0x5A;
  rom.set_dirty(false);
  const std::vector<uint8_t> caller_before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  EXPECT_TRUE(absl::IsFailedPrecondition(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("exactly match the current file"));
  EXPECT_EQ(rom.vector(), caller_before);
  EXPECT_FALSE(rom.dirty());
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteWriteBacksUpAtomicallyDiffsAndExternallyReopens) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto report = nlohmann::json::parse(output);
  const auto& result = report.at("Set Dungeon Palette Color");
  EXPECT_EQ(result.at("mode"), "write");
  EXPECT_EQ(result.at("write_status"), "success");
  EXPECT_EQ(result.at("whole_rom_diff_status"), "verified");
  EXPECT_EQ(result.at("changed_byte_count"), 2);
  EXPECT_EQ(result.at("changed_byte_pcs"),
            nlohmann::json::array(
                {absl::StrFormat("0x%06X", kDungeonPaletteColorPc),
                 absl::StrFormat("0x%06X", kDungeonPaletteColorPc + 1)}));
  EXPECT_EQ(result.at("save_status"), "saved");
  EXPECT_EQ(result.at("readback_status"), "external_reopen_verified");
  EXPECT_EQ(result.at("status"), "success");

  std::vector<uint8_t> expected = before;
  expected[kDungeonPaletteColorPc] = kDungeonPaletteNewColor & 0xFF;
  expected[kDungeonPaletteColorPc + 1] = (kDungeonPaletteNewColor >> 8) & 0xFF;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_EQ(ReadFile(cleanup.rom_path), expected);
  EXPECT_FALSE(rom.dirty());
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));

  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(cleanup.rom_path.string()).ok());
  ASSERT_EQ(reopened.vector(), expected);
  auto reopened_color = reopened.ReadWord(kDungeonPaletteColorPc);
  ASSERT_TRUE(reopened_color.ok()) << reopened_color.status();
  EXPECT_EQ(*reopened_color, kDungeonPaletteNewColor);
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteWholeRomDiffAllowsOneChangedByte) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path, "0x5634");
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  ASSERT_TRUE(status.ok()) << status;
  const auto result =
      nlohmann::json::parse(output).at("Set Dungeon Palette Color");
  EXPECT_EQ(result.at("changed_byte_count"), 1);
  EXPECT_EQ(result.at("changed_byte_pcs"),
            nlohmann::json::array(
                {absl::StrFormat("0x%06X", kDungeonPaletteColorPc + 1)}));
  EXPECT_EQ(result.at("readback_status"), "external_reopen_verified");
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteDiskSaveFailureRollsBackAndRetainsBackup) {
  Rom rom;
  InitializeDungeonPaletteRom(&rom);
  ScopedRomArtifactsCleanup cleanup(MakeUniqueTempRomPath());
  ScopedFileCleanup manifest_cleanup(cleanup.rom_path.string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  yaze::test::ScopedRomStagingFailure staging_failure;
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  EXPECT_TRUE(absl::IsInternal(status)) << status;
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("Could not create temp ROM file"));
  EXPECT_THAT(output, HasSubstr("\"whole_rom_diff_status\": \"verified\""));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  const auto backups = FindBackupArtifacts(cleanup.rom_path);
  ASSERT_EQ(backups.size(), 1u);
  EXPECT_EQ(ReadFile(backups.front()), disk_before);
}

TEST(DungeonEditCommandsTest,
     SetDungeonPaletteRequiredBackupFailureRollsBackWithoutArtifacts) {
#if defined(_WIN32)
  GTEST_SKIP() << "NAME_MAX backup failure fixture is POSIX-only";
#else
  Rom rom;
  InitializeDungeonPaletteRom(&rom);

  const auto parent = std::filesystem::temp_directory_path();
  const long name_max = pathconf(parent.c_str(), _PC_NAME_MAX);
  if (name_max < 128) {
    GTEST_SKIP() << "Filesystem does not expose a usable NAME_MAX";
  }
  const auto nonce =
      std::chrono::steady_clock::now().time_since_epoch().count();
  std::string filename = "yaze_dungeon_palette_backup_" + std::to_string(nonce);
  const size_t target_length = static_cast<size_t>(name_max) - 4;
  ASSERT_LT(filename.size(), target_length);
  filename.append(target_length - filename.size(), 'r');

  ScopedRomArtifactsCleanup cleanup(parent / filename);
  ScopedFileCleanup manifest_cleanup(MakeUniqueTempRomPath().string() +
                                     ".manifest.json");
  WriteRomFile(rom, cleanup.rom_path);
  WriteOwnershipOnlyManifest(manifest_cleanup.file_path);
  rom.set_filename(cleanup.rom_path.string());
  rom.set_dirty(false);
  const std::vector<uint8_t> before = rom.vector();
  const std::vector<uint8_t> disk_before = ReadFile(cleanup.rom_path);
  const bool dirty_before = rom.dirty();
  const std::string filename_before = rom.filename();

  auto args = DungeonPaletteSetArgs(manifest_cleanup.file_path);
  args.push_back("--write");
  handlers::DungeonSetPaletteColorCommandHandler handler;
  std::string output;
  const absl::Status status = handler.Run(args, &rom, &output);

  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("required ROM backup"));
  EXPECT_THAT(output, HasSubstr("\"save_error\""));
  EXPECT_EQ(rom.vector(), before);
  EXPECT_EQ(rom.dirty(), dirty_before);
  EXPECT_EQ(rom.filename(), filename_before);
  EXPECT_EQ(ReadFile(cleanup.rom_path), disk_before);
  EXPECT_EQ(CountBackupArtifacts(cleanup.rom_path), 0);
  EXPECT_FALSE(std::filesystem::exists(cleanup.rom_path.string() + ".tmp"));
#endif
}

TEST(DungeonPageTile16AdmissionTest,
     WritersRequireExplicitFlagOrProjectOptInOnRevision5) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.UpgradeToRevision4();
  fixture.AddPageTile16();
  fixture.Seal();
  ASSERT_EQ(rom::InspectLyraLayout(fixture.bytes.data(), fixture.bytes.size())
                .revision,
            5);

  const auto root = test::UniqueTempPath("dungeon_page16_admission");
  std::filesystem::create_directories(root);
  const auto rom_path = root / "native.sfc";
  const auto project_path = root / "admit.yaze";
  test::native_overworld::WriteBytes(rom_path, fixture.bytes);

  auto load = [&] {
    Rom rom;
    EXPECT_TRUE(rom.LoadFromFile(rom_path.string()).ok());
    rom.set_dirty(false);
    return rom;
  };
  auto collision_args = [&](bool admit_flag) {
    std::vector<std::string> args = {"--room=0x00", "--tiles=1,1,0x00",
                                     "--format=json"};
    if (admit_flag)
      args.push_back("--experimental-page-tile16");
    return args;
  };
  auto cleared_admission = [](const absl::Status& status) {
    return status.message().find("explicit source-only prototype admission") ==
           std::string::npos;
  };

  {
    Rom plain = load();
    EXPECT_FALSE(handlers::IsNativeDungeonLayout(plain));
    const auto gate = handlers::RefuseInvalidDungeonLayout(plain);
    EXPECT_FALSE(gate.ok());
    EXPECT_THAT(std::string(gate.message()),
                HasSubstr("explicit source-only prototype admission"));
    handlers::DungeonSetCollisionTileCommandHandler writer;
    std::string output;
    const auto refused = writer.Run(collision_args(false), &plain, &output);
    EXPECT_FALSE(refused.ok());
    EXPECT_THAT(std::string(refused.message()),
                HasSubstr("explicit source-only prototype admission"));
    EXPECT_EQ(plain.vector(), fixture.bytes);
    EXPECT_EQ(test::native_overworld::ReadBytes(rom_path), fixture.bytes);
  }

  {
    Rom admitted = load();
    handlers::DungeonSetCollisionTileCommandHandler writer;
    std::string output;
    const auto status = writer.Run(collision_args(true), &admitted, &output);
    EXPECT_TRUE(cleared_admission(status)) << status;
    EXPECT_TRUE(admitted.experimental_page_tile16());
    EXPECT_TRUE(handlers::IsNativeDungeonLayout(admitted));
    EXPECT_EQ(test::native_overworld::ReadBytes(rom_path), fixture.bytes);
  }

  {
    Rom admitted = load();
    handlers::DungeonSetCollisionTileCommandHandler writer;
    std::string output;
    const auto status =
        writer.Run({"--room=0x00", "--tiles=1,1,0x00", "--format=json",
                    "--allow-lyra-layout-writes"},
                   &admitted, &output);
    EXPECT_TRUE(cleared_admission(status)) << status;
    EXPECT_TRUE(admitted.experimental_page_tile16());
    EXPECT_TRUE(handlers::IsNativeDungeonLayout(admitted));
    EXPECT_EQ(test::native_overworld::ReadBytes(rom_path), fixture.bytes);
  }

  {
    project::YazeProject project;
    project.name = "Dungeon Page16 Admission";
    project.filepath = project_path.string();
    project.rom_filename = rom_path.string();
    project.rom_metadata.expected_hash =
        ::yaze::util::ComputeRomIdentityHashes(fixture.bytes.data(),
                                               fixture.bytes.size())
            .crc32;
    project.experimental_page_tile16 = true;
    ASSERT_TRUE(project.Save().ok()) << "failed to persist project opt-in";

    Rom via_project = load();
    handlers::DungeonSetCollisionTileCommandHandler writer;
    std::string output;
    const auto status =
        writer.Run({"--room=0x00", "--tiles=1,1,0x00", "--format=json",
                    "--project-context=" + project_path.string()},
                   &via_project, &output);
    EXPECT_TRUE(cleared_admission(status)) << status;
    EXPECT_TRUE(via_project.experimental_page_tile16());
    EXPECT_TRUE(handlers::IsNativeDungeonLayout(via_project));
    EXPECT_EQ(test::native_overworld::ReadBytes(rom_path), fixture.bytes);
  }

  {
    // Unrelated overworld get-tile keeps the same explicit-flag contract.
    Rom ow = load();
    handlers::OverworldGetTileCommandHandler get;
    std::string output;
    const auto denied =
        get.Run({"--map=80", "--x=0", "--y=0", "--format=json"}, &ow, &output);
    EXPECT_FALSE(denied.ok());
    ow = load();
    const auto allowed =
        get.Run({"--map=80", "--x=0", "--y=0", "--experimental-page-tile16",
                 "--format=json"},
                &ow, &output);
    EXPECT_TRUE(cleared_admission(allowed)) << allowed;
    EXPECT_TRUE(ow.experimental_page_tile16());
  }

  std::error_code ec;
  std::filesystem::remove_all(root, ec);
}

}  // namespace
}  // namespace yaze::cli
