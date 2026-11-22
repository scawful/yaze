#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "cli/handlers/tools/rom_doctor_commands.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::cli {
namespace {

TEST(RomDoctorWaterFillTest, ReportsFindingWhenWaterFillTableIsInvalid) {
  Rom rom;
  std::vector<uint8_t> dummy(0x200000, 0x00);
  ASSERT_TRUE(rom.LoadFromData(dummy).ok());

  // Make room 0 custom collision pointer point into the reserved region so
  // LoadWaterFillTable() fails its overlap safety check.
  const uint32_t snes =
      PcToSnes(static_cast<uint32_t>(yaze::zelda3::kWaterFillTableStart));
  const int ptr_offset = yaze::zelda3::kCustomCollisionRoomPointers + 0;
  ASSERT_TRUE(rom.WriteByte(ptr_offset + 0, snes & 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(ptr_offset + 1, (snes >> 8) & 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(ptr_offset + 2, (snes >> 16) & 0xFF).ok());

  RomDoctorCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--format=json"}, &rom, &out).ok());

  EXPECT_NE(out.find("water_fill_table_invalid"), std::string::npos) << out;
}

TEST(RomDoctorGfxSheetWindowTest,
     ReportsInvalidWindowHeaderAndCorruptWindowSlot) {
  auto fixture = yaze::test::BuildWindowGfxSheetTestRom();
  const auto sample = yaze::test::MakeTestSheetContents(
      0x1F7, yaze::zelda3::kGfxSheet3bppBytes);
  yaze::test::StoreWindowCompressedSheet(
      fixture.bytes, yaze::zelda3::GfxSheetWindowWorld::kDarkWorld, 0xF7,
      0x369000u, sample);

  // 1. Valid OOSG ROM reports gfx_sheet_window_valid=true and no window findings.
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
    RomDoctorCommandHandler handler;
    std::string out;
    ASSERT_TRUE(handler.Run({"--format=json"}, &rom, &out).ok());
    EXPECT_NE(out.find("\"gfx_sheet_window_valid\": true"), std::string::npos)
        << out;
    EXPECT_EQ(out.find("gfx_sheet_window_invalid"), std::string::npos) << out;
    EXPECT_EQ(out.find("gfx_sheet_window_slot_invalid"), std::string::npos)
        << out;
  }

  // 2. Corrupt WRAM pointer in claimed DW slot triggers slot finding.
  {
    auto bad_slot = fixture.bytes;
    yaze::test::SetWindowSlotPointer(
        bad_slot, yaze::zelda3::GfxSheetWindowWorld::kDarkWorld, 0xF7,
        0x008000u);
    bad_slot[0x368000u + 32 + (0xF7 - 0xDF)] = 0x7E;  // WRAM bank $7E
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(bad_slot).ok());
    RomDoctorCommandHandler handler;
    std::string out;
    ASSERT_TRUE(handler.Run({"--format=json"}, &rom, &out).ok());
    EXPECT_NE(out.find("gfx_sheet_window_slot_invalid"), std::string::npos)
        << out;
  }

  // 3. Corrupt OOSG header version fails closed in rom-doctor.
  {
    auto bad_hdr = fixture.bytes;
    yaze::test::WriteLe16(bad_hdr, yaze::zelda3::kGfxSheetWindowHeaderPc + 4,
                          2);
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(bad_hdr).ok());
    RomDoctorCommandHandler handler;
    std::string out;
    ASSERT_TRUE(handler.Run({"--format=json"}, &rom, &out).ok());
    EXPECT_NE(out.find("gfx_sheet_window_invalid"), std::string::npos) << out;
  }
}

}  // namespace
}  // namespace yaze::cli
