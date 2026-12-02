#include "zelda3/dungeon/room_header_allocator.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "cli/handlers/game/dungeon_edit_commands.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze::zelda3 {
namespace {

using ::testing::HasSubstr;

constexpr size_t kRomSize = 0x200000;
constexpr uint32_t kHeaderTablePc = 0x110000;    // $22:8000
constexpr uint32_t kPackedHeadersPc = 0x110280;  // $22:8280
constexpr int kRoomCount = 320;
constexpr int kNullRoomA = 0x129;
constexpr int kNullRoomB = 0x12E;
constexpr int kTemplateRoom = 0x128;

void Put16(std::vector<uint8_t>& rom, size_t at, uint16_t value) {
  rom[at] = static_cast<uint8_t>(value & 0xFF);
  rom[at + 1] = static_cast<uint8_t>(value >> 8);
}

void Put24(std::vector<uint8_t>& rom, size_t at, uint32_t value) {
  rom[at] = static_cast<uint8_t>(value & 0xFF);
  rom[at + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
  rom[at + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
}

uint16_t Get16(const std::vector<uint8_t>& rom, size_t at) {
  return static_cast<uint16_t>(rom[at] | (rom[at + 1] << 8));
}

// OOSR v1 image with 320 rooms. Every room except two null slots owns one
// packed 14-byte header starting at $22:8280; room 0x128's header is unique.
std::vector<uint8_t> MakeHeaderRom() {
  std::vector<uint8_t> rom(kRomSize, 0);
  const size_t d = kExpandedRoomMetadataPc;
  std::copy(kExpandedRoomMetadataMagic.begin(),
            kExpandedRoomMetadataMagic.end(), rom.begin() + d);
  Put16(rom, d + 0x04, 1);
  Put16(rom, d + 0x06, kRoomCount);
  Put24(rom, d + 0x08, kOosrV1SpritePointersSnes);
  Put24(rom, d + 0x0C, kOosrV1MessageIdsSnes);
  Put24(rom, 0xB5DD, 0x228000);
  rom[0xB5E7] = 0x22;

  uint32_t next = kPackedHeadersPc;
  for (int room = 0; room < kRoomCount; ++room) {
    if (room == kNullRoomA || room == kNullRoomB) {
      continue;  // Header word $0000 -> $22:0000, as on the live ROM.
    }
    Put16(rom, kHeaderTablePc + room * 2,
          static_cast<uint16_t>(PcToSnes(next) & 0xFFFF));
    // Non-erased so the packed area can never look free.
    rom[next] = 0x01;
    rom[next + 1] = static_cast<uint8_t>(room & 0xFF);
    if (room == kTemplateRoom) {
      const std::array<uint8_t, 14> hdr{0x00, 0x05, 0x03, 0x0D, 0, 0, 0,
                                        0,    0,    0x07, 0,    0, 0, 0x01};
      std::copy(hdr.begin(), hdr.end(), rom.begin() + next);
    }
    next += kRoomHeaderSize;
  }
  return rom;
}

uint32_t PackedEndPc() {
  return kPackedHeadersPc + (kRoomCount - 2) * kRoomHeaderSize;
}

TEST(RoomHeaderAllocatorTest, PlansFirstErasedRunPastEveryExistingHeader) {
  auto rom = MakeHeaderRom();
  ASSERT_FALSE(ResolveRoomHeaderPc(rom, kNullRoomB).ok());
  // Range starts inside the packed headers; the plan must skip all of them.
  const auto plan =
      PlanRoomHeaderAllocation(rom, kNullRoomB, std::nullopt,
                               {{PackedEndPc() - 0x40, PackedEndPc() + 0x100}});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->slot_pc, kHeaderTablePc + kNullRoomB * 2);
  EXPECT_EQ(plan->old_word, 0x0000);
  EXPECT_EQ(plan->header_pc, PackedEndPc());
  EXPECT_EQ(plan->new_word, PcToSnes(PackedEndPc()) & 0xFFFF);
  EXPECT_EQ(plan->existing_header_count, kRoomCount - 2);
  EXPECT_EQ(plan->header_bytes, (std::array<uint8_t, 14>{}));

  ASSERT_TRUE(ApplyRoomHeaderAllocation(rom, *plan).ok());
  const auto readback = ResolveRoomHeaderPc(rom, kNullRoomB);
  ASSERT_TRUE(readback.ok()) << readback.status();
  EXPECT_EQ(*readback, PackedEndPc());
  // The other null room is untouched.
  EXPECT_EQ(Get16(rom, kHeaderTablePc + kNullRoomA * 2), 0x0000);
}

TEST(RoomHeaderAllocatorTest, TemplateCopiesHeaderAndNextRoomAvoidsIt) {
  auto rom = MakeHeaderRom();
  const std::vector<DungeonStreamPcRange> range{
      {PackedEndPc(), PackedEndPc() + 0x40}};
  const auto first =
      PlanRoomHeaderAllocation(rom, kNullRoomB, kTemplateRoom, range);
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_EQ(first->header_bytes[1], 0x05);
  EXPECT_EQ(first->header_bytes[3], 0x0D);
  EXPECT_EQ(first->header_bytes[13], 0x01);
  ASSERT_TRUE(ApplyRoomHeaderAllocation(rom, *first).ok());

  // Template bytes start with $00 but are not all-erased; the second room
  // must land after them, never inside.
  const auto second =
      PlanRoomHeaderAllocation(rom, kNullRoomA, std::nullopt, range);
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(second->header_pc, PackedEndPc() + kRoomHeaderSize);
}

TEST(RoomHeaderAllocatorTest, RefusesRoomThatAlreadyHasHeader) {
  const auto rom = MakeHeaderRom();
  const auto plan = PlanRoomHeaderAllocation(
      rom, kTemplateRoom, std::nullopt, {{PackedEndPc(), PackedEndPc() + 64}});
  ASSERT_FALSE(plan.ok());
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(std::string(plan.status().message()),
              HasSubstr("already has a header pointer"));
}

TEST(RoomHeaderAllocatorTest, NeverReusesUnreferencedNonErasedBytes) {
  auto rom = MakeHeaderRom();
  // Orphan data no header references still blocks allocation.
  std::fill(rom.begin() + PackedEndPc(), rom.begin() + PackedEndPc() + 20,
            0x5A);
  const auto exhausted = PlanRoomHeaderAllocation(
      rom, kNullRoomB, std::nullopt, {{PackedEndPc(), PackedEndPc() + 20}});
  ASSERT_FALSE(exhausted.ok());
  EXPECT_EQ(exhausted.status().code(), absl::StatusCode::kResourceExhausted);

  // All-$FF runs count as erased.
  std::fill(rom.begin() + PackedEndPc() + 20, rom.begin() + PackedEndPc() + 40,
            0xFF);
  const auto ff = PlanRoomHeaderAllocation(
      rom, kNullRoomB, std::nullopt, {{PackedEndPc(), PackedEndPc() + 40}});
  ASSERT_TRUE(ff.ok()) << ff.status();
  EXPECT_EQ(ff->header_pc, PackedEndPc() + 20);
}

TEST(RoomHeaderAllocatorTest, NeverAllocatesOverHeaderPointerSlots) {
  const auto rom = MakeHeaderRom();
  // The null slots inside the pointer table are zero words; they must not be
  // mistaken for free space.
  const auto plan = PlanRoomHeaderAllocation(
      rom, kNullRoomB, std::nullopt,
      {{kHeaderTablePc + kNullRoomA * 2 - 4, kHeaderTablePc + 0x280}});
  ASSERT_FALSE(plan.ok());
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kResourceExhausted);
}

TEST(RoomHeaderAllocatorTest, RangeOutsideHeaderBankIsExhausted) {
  const auto rom = MakeHeaderRom();
  // Bank $23 cannot be addressed by a 16-bit $22 header pointer.
  const auto plan = PlanRoomHeaderAllocation(rom, kNullRoomB, std::nullopt,
                                             {{0x118000, 0x118100}});
  ASSERT_FALSE(plan.ok());
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kResourceExhausted);
}

TEST(RoomHeaderAllocatorTest, ApplyIsCompareAndSwap) {
  const auto base = MakeHeaderRom();
  const auto plan = PlanRoomHeaderAllocation(
      base, kNullRoomB, std::nullopt, {{PackedEndPc(), PackedEndPc() + 64}});
  ASSERT_TRUE(plan.ok()) << plan.status();

  auto slot_changed = base;
  Put16(slot_changed, plan->slot_pc, 0x0001);
  EXPECT_EQ(ApplyRoomHeaderAllocation(slot_changed, *plan).code(),
            absl::StatusCode::kAborted);
  EXPECT_EQ(Get16(slot_changed, plan->slot_pc), 0x0001);

  auto run_taken = base;
  run_taken[plan->header_pc + 3] = 0x42;
  EXPECT_EQ(ApplyRoomHeaderAllocation(run_taken, *plan).code(),
            absl::StatusCode::kAborted);
  EXPECT_EQ(Get16(run_taken, plan->slot_pc), 0x0000);
}

TEST(RoomHeaderAllocatorTest, TemplateRoomWithoutHeaderIsRefused) {
  const auto rom = MakeHeaderRom();
  const auto plan = PlanRoomHeaderAllocation(
      rom, kNullRoomB, kNullRoomA, {{PackedEndPc(), PackedEndPc() + 64}});
  ASSERT_FALSE(plan.ok());
  EXPECT_THAT(std::string(plan.status().message()),
              HasSubstr("has no header to copy"));
}

// --- z3ed dungeon-create-room-header --------------------------------------

std::filesystem::path TempRomPath() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::filesystem::temp_directory_path() /
         ("yaze_create_room_header_" + std::to_string(now) + ".sfc");
}

void RemoveRomArtifacts(const std::filesystem::path& rom_path) {
  std::error_code ec;
  std::filesystem::remove(rom_path, ec);
  const std::string prefix = rom_path.filename().string() + "_backup_";
  for (const auto& entry :
       std::filesystem::directory_iterator(rom_path.parent_path(), ec)) {
    if (entry.path().filename().string().rfind(prefix, 0) == 0) {
      std::filesystem::remove(entry.path(), ec);
    }
  }
}

std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(input),
                              std::istreambuf_iterator<char>());
}

class CreateRoomHeaderCommandTest : public ::testing::Test {
 protected:
  void SetUp() override {
    path_ = TempRomPath();
    const auto bytes = MakeHeaderRom();
    {
      std::ofstream out(path_, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }
    ASSERT_TRUE(rom_.LoadFromFile(path_.string()).ok());
  }
  void TearDown() override { RemoveRomArtifacts(path_); }

  std::string RangeArg() const {
    return absl::StrFormat("--alloc-range=0x%06X-0x%06X",
                           PcToSnes(PackedEndPc()),
                           PcToSnes(PackedEndPc() + 0x40));
  }

  std::filesystem::path path_;
  Rom rom_;
  cli::handlers::DungeonCreateRoomHeaderCommandHandler handler_;
};

TEST_F(CreateRoomHeaderCommandTest, DryRunPlansWithoutWriting) {
  const auto before = rom_.vector();
  std::string output;
  ASSERT_TRUE(handler_
                  .Run({"--room=0x12E", "--from-room=0x128", RangeArg(),
                        "--format=json"},
                       &rom_, &output)
                  .ok())
      << output;
  const auto json = nlohmann::json::parse(output).at("Create Room Header");
  EXPECT_EQ(json.at("mode"), "dry-run");
  EXPECT_EQ(json.at("status"), "planned");
  EXPECT_EQ(json.at("old_word"), "0x0000");
  EXPECT_EQ(rom_.vector(), before);
  EXPECT_EQ(ReadFile(path_), before);
}

TEST_F(CreateRoomHeaderCommandTest, WriteSavesHeaderAndPointerAndReopens) {
  const auto before = rom_.vector();
  std::string output;
  ASSERT_TRUE(handler_
                  .Run({"--room=0x12E", "--from-room=0x128", RangeArg(),
                        "--write", "--format=json"},
                       &rom_, &output)
                  .ok())
      << output;
  const auto json = nlohmann::json::parse(output).at("Create Room Header");
  EXPECT_EQ(json.at("status"), "written");

  const auto disk = ReadFile(path_);
  const auto readback = ResolveRoomHeaderPc(disk, kNullRoomB);
  ASSERT_TRUE(readback.ok()) << readback.status();
  EXPECT_EQ(*readback, PackedEndPc());
  EXPECT_EQ(disk[PackedEndPc() + 3], 0x0D);
  // Only the 14 header bytes and the 2 slot bytes differ.
  int changed = 0;
  for (size_t i = 0; i < disk.size(); ++i) {
    changed += disk[i] != before[i] ? 1 : 0;
  }
  EXPECT_LE(changed, 16);
  EXPECT_GE(changed, 4);

  // A second run is refused: the slot is no longer null.
  std::string again;
  EXPECT_FALSE(
      handler_
          .Run({"--room=0x12E", RangeArg(), "--write", "--format=json"}, &rom_,
               &again)
          .ok());
  EXPECT_EQ(ReadFile(path_), disk);
}

TEST_F(CreateRoomHeaderCommandTest, NeedsAnExplicitAllocationSpace) {
  std::string output;
  const auto status =
      handler_.Run({"--room=0x12E", "--format=json"}, &rom_, &output);
  ASSERT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("--alloc-range"));
}

TEST_F(CreateRoomHeaderCommandTest, PlaceObjectStartEmptyRequiresManifest) {
  cli::handlers::DungeonPlaceObjectCommandHandler place;
  std::string output;
  const auto status = place.Run({"--room=0x12E", "--id=0x0031", "--x=20",
                                 "--y=20", "--start-empty", "--format=json"},
                                &rom_, &output);
  ASSERT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()), HasSubstr("--start-empty"));
}

}  // namespace
}  // namespace yaze::zelda3
