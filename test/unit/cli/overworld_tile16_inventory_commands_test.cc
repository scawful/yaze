#include "cli/handlers/game/overworld_tile16_inventory_commands.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "cli/handlers/tools/overworld_doctor_commands.h"
#include "cli/handlers/tools/overworld_validate_commands.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "unique_temp_path.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/overworld_tile16_bank.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::cli {
namespace {

using test::native_overworld::NativeDirectoryFixture;

Rom BuildOostNativeRom() {
  NativeDirectoryFixture fixture;
  if (fixture.bytes.size() < 0x400000) {
    fixture.bytes.resize(0x400000, 0x00);
  }
  fixture.bytes[zelda3::kMap16ExpandedFlagPos] = 0x3D;

  // Set Tile32 ID 0 quadrants to (0x010, 0x695, 0x302, 0x142) and stamp Tile32
  // 0 across map 0x40 (DW) by writing raw uncompressed/compressed tile bytes.
  auto set_t32_0 = [&](uint16_t entry_id, uint16_t tile16) {
    const size_t pc = fixture.Entry(entry_id).pc_address;
    fixture.bytes[pc + 0] = static_cast<uint8_t>(tile16 & 0xFF);
    fixture.bytes[pc + 4] = static_cast<uint8_t>((tile16 >> 4) & 0xF0);
  };
  set_t32_0(401, 0x010);
  set_t32_0(402, 0x695);
  set_t32_0(403, 0x302);
  set_t32_0(404, 0x142);

  // Collision hazards: CHR 0x01D = $64 Portal, CHR 0x097 = $65 Minish.
  fixture.bytes[zelda3::overworldTilesType + 0x01D] = 0x64;
  fixture.bytes[zelda3::overworldTilesType + 0x097] = 0x65;

  fixture.SeedNativeSpritePrefix();
  fixture.bytes[0x48000] = 0xFF;
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.Seal();

  zelda3::OostTile16BankHeader hdr;
  hdr.present = true;
  hdr.flags = zelda3::kOostFlagWorld1Active | zelda3::kOostFlagWorld1Split16K;
  hdr.world0_pc = zelda3::kOostDefaultWorld0Pc;
  hdr.world1_pc = zelda3::kOostDefaultWorld1Pc;
  hdr.world2_pc = zelda3::kOostDefaultWorld0Pc;
  hdr.world1_hi_pc = zelda3::kOostDefaultWorld1HiPc;
  auto hdr_bytes = zelda3::EncodeOostHeaderBytes(hdr);
  EXPECT_TRUE(hdr_bytes.ok()) << hdr_bytes.status();
  if (hdr_bytes.ok()) {
    std::copy(hdr_bytes->begin(), hdr_bytes->end(),
              fixture.bytes.begin() + zelda3::kOostHeaderPc);
  }

  std::vector<gfx::Tile16> w1_defs(zelda3::kNumTile16Individual);
  auto make = [](uint16_t a, uint16_t b, uint16_t c, uint16_t d) {
    gfx::Tile16 t(gfx::TileInfo(a, 2, false, false, false),
                  gfx::TileInfo(b, 2, false, false, false),
                  gfx::TileInfo(c, 2, false, false, false),
                  gfx::TileInfo(d, 2, false, false, false));
    zelda3::SyncTile16TilesInfo(&t);
    return t;
  };
  w1_defs[0x010] = make(0x0A0, 0x0A1, 0x0A2, 0x0A3);
  w1_defs[0x142] = make(0x01D, 0x01E, 0x02D, 0x02E);
  w1_defs[0x302] = make(0x0A2, 0x0A3, 0x0A2, 0x0A3);
  w1_defs[0x695] = make(0x097, 0x097, 0x097, 0x097);
  w1_defs[0x800] = make(0x180, 0x181, 0x190, 0x191);
  EXPECT_TRUE(
      zelda3::WriteOostWorld1TableToBuffer(&fixture.bytes, hdr, w1_defs).ok());

  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  return rom;
}

TEST(OverworldTile16InventoryCommandsTest, StatsReportsOostAndHazardsJson) {
  Rom rom = BuildOostNativeRom();

  handlers::OverworldTile16StatsCommandHandler stats_handler;
  std::string output;
  const auto status = stats_handler.Run(
      {"--world=dw", "--hazard=hazard", "--sort=id", "--json"}, &rom, &output);
  ASSERT_TRUE(status.ok()) << status << "\n" << output;

  const auto doc = nlohmann::json::parse(output, nullptr, false);
  ASSERT_FALSE(doc.is_discarded()) << output;
  EXPECT_TRUE(doc["oost_present"].get<bool>());
  EXPECT_TRUE(doc["oost_world1_active"].get<bool>());
  EXPECT_TRUE(doc["oost_world1_split_16k"].get<bool>());
  EXPECT_EQ(doc["active_bank_snes"].get<std::string>(), "$64C000");
  EXPECT_EQ(doc["active_bank_hi_snes"].get<std::string>(), "$67C000");
  EXPECT_EQ(doc["portal_64_tiles"].get<int>(), 1);
  EXPECT_EQ(doc["minish_65_tiles"].get<int>(), 1);
  ASSERT_EQ(doc["tiles"].size(), 2u);
  EXPECT_EQ(doc["tiles"][0]["tile16"].get<std::string>(), "0x142");
  EXPECT_TRUE(doc["tiles"][0]["hazard_portal_64"].get<bool>());
  EXPECT_EQ(doc["tiles"][1]["tile16"].get<std::string>(), "0x695");
  EXPECT_TRUE(doc["tiles"][1]["hazard_minish_65"].get<bool>());
}

TEST(OverworldTile16InventoryCommandsTest, SwapDryRunAndWriteOnWorld1Bank) {
  Rom rom = BuildOostNativeRom();
  const auto original = rom.vector();
  const auto tmp_rom =
      std::filesystem::temp_directory_path() /
      ("oost_tile16_swap_test_" +
       std::to_string(::testing::UnitTest::GetInstance()->random_seed()) +
       ".sfc");

  // 1. Dry-run preview does not write to disk and reports World-1 OOST bank.
  handlers::OverworldTile16SwapCommandHandler swap_handler;
  std::string dry_out;
  const auto dry_status =
      swap_handler.Run({"--tile-a=0x695", "--tile-b=0x800", "--mode=swap-defs",
                        "--scope=world", "--world=dw", "--json"},
                       &rom, &dry_out);
  ASSERT_TRUE(dry_status.ok()) << dry_status << "\n" << dry_out;
  const auto dry_doc = nlohmann::json::parse(dry_out, nullptr, false);
  ASSERT_FALSE(dry_doc.is_discarded()) << dry_out;
  EXPECT_TRUE(dry_doc["dry_run"].get<bool>());
  EXPECT_FALSE(dry_doc["written"].get<bool>());
  EXPECT_EQ(dry_doc["target_world_bank"].get<int>(), 1);
  EXPECT_TRUE(dry_doc["tile_a_hazard_65"].get<bool>());

  // 2. Write swap-defs to temporary output ROM and verify World-1 bank traded.
  std::string write_out;
  const auto write_status = swap_handler.Run(
      {"--tile-a=0x695", "--tile-b=0x800", "--mode=swap-defs", "--scope=world",
       "--world=dw", "--write", "--output=" + tmp_rom.string(), "--json"},
      &rom, &write_out);
  ASSERT_TRUE(write_status.ok()) << write_status << "\n" << write_out;
  const auto write_doc = nlohmann::json::parse(write_out, nullptr, false);
  ASSERT_FALSE(write_doc.is_discarded()) << write_out;
  EXPECT_TRUE(write_doc["written"].get<bool>());

  // Reopen the real output. Only the selected low and high definition may differ.
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(tmp_rom.string()).ok());
  std::filesystem::remove(tmp_rom);

  constexpr size_t low = zelda3::kOostDefaultWorld1Pc + 0x695 * 8;
  constexpr size_t high = zelda3::kOostDefaultWorld1HiPc;
  auto expected = original;
  std::swap_ranges(expected.begin() + low, expected.begin() + low + 8,
                   expected.begin() + high);
  EXPECT_EQ(reopened.vector(), expected);

  auto parsed_after = zelda3::InspectOostHeader(reopened);
  ASSERT_TRUE(parsed_after.ok() && parsed_after->has_value());
  auto w1_after = zelda3::ReadOostWorld1Table(reopened, **parsed_after);
  ASSERT_TRUE(w1_after.ok());
  EXPECT_EQ((*w1_after)[0x800].tile0_.id_, 0x097);
  EXPECT_EQ((*w1_after)[0x695].tile0_.id_, 0x180);
}

TEST(OverworldTile16InventoryCommandsTest, ValidateAndDoctorReportOost) {
  Rom rom = BuildOostNativeRom();

  OverworldValidateCommandHandler val_handler;
  std::string val_out;
  ASSERT_TRUE(
      val_handler.Run({"--check-tile16", "--format=json"}, &rom, &val_out).ok())
      << val_out;
  const auto val_doc = nlohmann::json::parse(val_out, nullptr, false);
  ASSERT_FALSE(val_doc.is_discarded()) << val_out;
  EXPECT_TRUE(val_doc["oost_present"].get<bool>());
  EXPECT_TRUE(val_doc["oost_world1_active"].get<bool>());
  EXPECT_TRUE(val_doc["oost_world1_split_16k"].get<bool>());
  EXPECT_EQ(val_doc["oost_world1_snes"].get<std::string>(), "$64C000");
  EXPECT_EQ(val_doc["oost_world1_hi_snes"].get<std::string>(), "$67C000");

  // Corrupt OOST version -> doctor reports oost_header_invalid error finding.
  std::vector<uint8_t> bad_bytes = rom.vector();
  bad_bytes[zelda3::kOostHeaderPc + 0x04] = 0x99;
  Rom bad_rom;
  ASSERT_TRUE(bad_rom.LoadFromData(bad_bytes).ok());
  OverworldDoctorCommandHandler doc_handler;
  std::string doc_out;
  ASSERT_TRUE(doc_handler.Run({"--format=json"}, &bad_rom, &doc_out).ok())
      << doc_out;
  EXPECT_NE(doc_out.find("oost_header_invalid"), std::string::npos) << doc_out;
}

TEST(OverworldTile16InventoryCommandsTest,
     SwapWriteInPlaceKeepsBackupAndRefusesOracleCheckout) {
  const std::vector<std::string> args = {
      "--tile-a=0x695", "--tile-b=0x800", "--mode=swap-defs",
      "--scope=world",  "--world=dw",     "--write",
      "--json"};
  const auto root = yaze::test::UniqueTempPath("tile16_swap_inplace", "");
  std::filesystem::create_directories(root / "Roms");
  const auto rom_path = root / "Roms" / "work.sfc";
  {
    Rom built = BuildOostNativeRom();
    std::ofstream(rom_path, std::ios::binary)
        .write(reinterpret_cast<const char*>(built.vector().data()),
               static_cast<std::streamsize>(built.vector().size()));
  }
  handlers::OverworldTile16SwapCommandHandler swap_handler;

  // In place (no --output) outside an Oracle checkout: the replaced file is
  // backed up and the reopened file matches the swapped image.
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromFile(rom_path.string()).ok());
    std::string out;
    const auto status = swap_handler.Run(args, &rom, &out);
    ASSERT_TRUE(status.ok()) << status << "\n" << out;
    const auto doc = nlohmann::json::parse(out, nullptr, false);
    ASSERT_FALSE(doc.is_discarded()) << out;
    EXPECT_TRUE(doc["written"].get<bool>());
    EXPECT_TRUE(doc["verified_reload"].get<bool>());
    int backups = 0;
    for (const auto& entry :
         std::filesystem::directory_iterator(root / "Roms")) {
      backups +=
          entry.path().filename().string().find("_backup_") != std::string::npos
              ? 1
              : 0;
    }
    EXPECT_EQ(backups, 1);
  }

  // The same ROM inside an Oracle checkout is refused without
  // --allow-project-rom, and the file is left unchanged.
  std::ofstream(root / "Oracle_main.asm") << "; checkout marker\n";
  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromFile(rom_path.string()).ok());
    const auto before = rom.vector();
    std::string out;
    const auto status = swap_handler.Run(args, &rom, &out);
    EXPECT_TRUE(absl::IsPermissionDenied(status)) << status;
    Rom reopened;
    ASSERT_TRUE(reopened.LoadFromFile(rom_path.string()).ok());
    EXPECT_EQ(reopened.vector(), before);
  }
  std::filesystem::remove_all(root);
}

TEST(OverworldTile16InventoryCommandsTest,
     SwapAndStatsRespectAutoDiscoveredPinsAndEventOverlayStreams) {
  Rom base_rom = BuildOostNativeRom();
  std::vector<uint8_t> bytes = base_rom.vector();
  // Stage an indexed event overlay stream on ov40 (DW) referencing 0x501.
  bytes[0x77676] = 0x6B;
  const std::vector<uint8_t> ov_stream = {
      0xA9, 0x01, 0x05,  // LDA #$0501
      0xA2, 0x08, 0x00,  // LDX #$0008
      0x9D, 0x00, 0x20,  // STA $2000,X
      0x6B,              // RTL
  };
  std::copy(ov_stream.begin(), ov_stream.end(), bytes.begin() + 0x078000);
  bytes[0x77677 + 0x40 * 3 + 0] = 0x00;
  bytes[0x77677 + 0x40 * 3 + 1] = 0x80;
  bytes[0x77677 + 0x40 * 3 + 2] = 0x0F;  // $0F:8000 -> PC 0x078000

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  const auto code_dir = yaze::test::UniqueTempPath("tile16_inv_pins_guard", "");
  std::filesystem::create_directories(code_dir / "Data");
  std::ofstream(code_dir / "Data" / "tile16_pins.json") << R"({
    "tile16": {
      "502": {"def": "0000000000000000", "policy": "block", "users": ["reveal_slot"]}
    }
  })";
  std::ofstream(code_dir / "Data" / "overlay_tile16_pins.json") << R"({
    "tile16": {
      "695": {"def": "0000000000000000", "users": ["ov_bridge"]}
    }
  })";

  // 1. overworld-tile16-stats --usage=unused excludes 0x501 (overlay stream)
  //    and 0x502 (auto-discovered pin) by default, unless --pinned=include.
  handlers::OverworldTile16StatsCommandHandler stats_handler;
  std::string stats_out;
  ASSERT_TRUE(
      stats_handler
          .Run({"--world=dw", "--usage=unused", "--limit=0", "--sort=id",
                "--asm-root=" + code_dir.string(), "--json"},
               &rom, &stats_out)
          .ok())
      << stats_out;
  const auto stats_doc = nlohmann::json::parse(stats_out, nullptr, false);
  ASSERT_FALSE(stats_doc.is_discarded());
  auto contains_tile = [](const nlohmann::json& doc, const std::string& hex) {
    for (const auto& row : doc["tiles"]) {
      if (row["tile16"] == hex)
        return true;
    }
    return false;
  };
  EXPECT_FALSE(contains_tile(stats_doc, "0x501"));
  EXPECT_FALSE(contains_tile(stats_doc, "0x502"));
  EXPECT_TRUE(contains_tile(stats_doc, "0x503"));

  stats_out.clear();
  ASSERT_TRUE(
      stats_handler
          .Run({"--world=dw", "--usage=unused", "--pinned=include", "--limit=0",
                "--sort=id", "--asm-root=" + code_dir.string(), "--json"},
               &rom, &stats_out)
          .ok())
      << stats_out;
  const auto incl_doc = nlohmann::json::parse(stats_out, nullptr, false);
  ASSERT_FALSE(incl_doc.is_discarded());
  EXPECT_TRUE(contains_tile(incl_doc, "0x501"));
  EXPECT_TRUE(contains_tile(incl_doc, "0x502"));

  // 2. overworld-tile16-swap refuses remap, relocate, and swap-both on
  //    overlay-referenced (0x501) or auto-pinned (0x695) IDs without
  //    --allow-pinned, and permits them when --allow-pinned is passed.
  handlers::OverworldTile16SwapCommandHandler swap_handler;
  for (const char* mode : {"remap", "relocate", "swap-both"}) {
    std::string out;
    const auto ov_refused = swap_handler.Run(
        {"--tile-a=0x501", "--tile-b=0x503", std::string("--mode=") + mode,
         "--scope=world", "--world=dw", "--json"},
        &rom, &out);
    EXPECT_TRUE(absl::IsFailedPrecondition(ov_refused))
        << "mode=" << mode << " status=" << ov_refused << "\n"
        << out;

    out.clear();
    const auto pin_refused = swap_handler.Run(
        {"--tile-a=0x695", "--tile-b=0x503", std::string("--mode=") + mode,
         "--scope=world", "--world=dw", "--asm-root=" + code_dir.string(),
         "--json"},
        &rom, &out);
    EXPECT_TRUE(absl::IsFailedPrecondition(pin_refused))
        << "mode=" << mode << " status=" << pin_refused << "\n"
        << out;
  }

  std::string allowed_out;
  const auto allowed_status = swap_handler.Run(
      {"--tile-a=0x695", "--tile-b=0x503", "--mode=relocate", "--scope=world",
       "--world=dw", "--asm-root=" + code_dir.string(), "--allow-pinned",
       "--json"},
      &rom, &allowed_out);
  EXPECT_TRUE(allowed_status.ok()) << allowed_status << "\n" << allowed_out;

  std::filesystem::remove_all(code_dir);
}

}  // namespace
}  // namespace yaze::cli
