#include "cli/handlers/game/overworld_tile16_reuse_audit.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_item.h"

namespace yaze::cli {
namespace {

using test::native_overworld::NativeDirectoryFixture;
using ::testing::HasSubstr;

TEST(OverworldTile16ReuseAuditTest, ValidateArgsChecksMapAndRoleFlags) {
  handlers::OverworldTile16ReuseAuditCommandHandler handler;
  std::string output;
  Rom rom;

  // Missing --map and --find-for-map fails validation.
  EXPECT_FALSE(handler.Run({"--format=json"}, &rom, &output).ok());

  // Bad --role fails validation.
  output.clear();
  EXPECT_FALSE(
      handler.Run({"--find-for-map=0x90", "--role=invalid"}, &rom, &output)
          .ok());

  // Bad --map fails validation.
  output.clear();
  EXPECT_FALSE(handler.Run({"--map=0xZZ"}, &rom, &output).ok());
}

TEST(OverworldTile16ReuseAuditTest, AuditsSyntheticNativeOverworldWithPins) {
  NativeDirectoryFixture fixture;
  // Build two identical expanded Tile16 defs at 0x450 and 0x451 in Entry 400.
  const uint32_t t16_pc = fixture.Entry(400).pc_address;
  const std::vector<uint8_t> tile_def = {0x12, 0x08, 0x12, 0x08,
                                         0x12, 0x08, 0x12, 0x08};
  std::copy(tile_def.begin(), tile_def.end(),
            fixture.bytes.begin() + t16_pc + 0x034 * 8);
  std::copy(tile_def.begin(), tile_def.end(),
            fixture.bytes.begin() + t16_pc + 0x450 * 8);
  std::copy(tile_def.begin(), tile_def.end(),
            fixture.bytes.begin() + t16_pc + 0x451 * 8);
  // Use Tile32 ID 0 across map 0x80 instead of the fixture default 0x11.
  fixture.bytes[0x240002] = 0x00;
  // Populate Tile32 ID 0 quadrants (Entry 401..404 = TL,TR,BL,BR) to use
  // (0x034, 0x450, 0x451, 0x034). For quadrant=0: byte[0] is low 8 bits and
  // high nibble of byte[4] is bits 8..11.
  auto set_t32_0 = [&](uint16_t entry_id, uint16_t tile16) {
    const size_t pc = fixture.Entry(entry_id).pc_address;
    fixture.bytes[pc + 0] = static_cast<uint8_t>(tile16 & 0xFF);
    fixture.bytes[pc + 4] = static_cast<uint8_t>((tile16 >> 4) & 0xF0);
  };
  set_t32_0(401, 0x034);
  set_t32_0(402, 0x450);
  set_t32_0(403, 0x451);
  set_t32_0(404, 0x034);
  // Ensure map 0x80 and 0x1E use slightly different slot-3 sheets in Entry 6.
  fixture.bytes[fixture.Entry(6).pc_address + 0x80 * 8 + 3] = 110;
  fixture.bytes[fixture.Entry(6).pc_address + 0x1E * 8 + 3] = 61;
  // Seed valid empty native sprite and item lists so Overworld::Load succeeds.
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[0x48000] = 0xFF;
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.Seal();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());

  const auto pins_path =
      std::filesystem::temp_directory_path() /
      ("tile16_reuse_pins_" +
       std::to_string(::testing::UnitTest::GetInstance()->random_seed()) +
       ".json");
  {
    std::ofstream out(pins_path);
    out << R"({"tile16": {"451": {"def": "1208120812081208", "users": ["ovTest"]}}})";
  }

  handlers::OverworldTile16ReuseAuditCommandHandler handler;
  std::string output;
  const auto status = handler.Run({"--map=0x80", "--reference-map=0x1E",
                                   "--pins", pins_path.string(), "--json"},
                                  &rom, &output);
  std::filesystem::remove(pins_path);
  ASSERT_TRUE(status.ok()) << status << "\n" << output;

  const auto json = nlohmann::json::parse(output);
  EXPECT_EQ(json["map_id"], "0x80");
  ASSERT_EQ(json["duplicate_groups"].size(), 1u);
  EXPECT_EQ(json["duplicate_groups"][0]["canonical_id"], "0x034");
  EXPECT_THAT(json["duplicate_groups"][0]["retireable_ids"].dump(),
              HasSubstr("0x450"));
  EXPECT_THAT(json["duplicate_groups"][0]["skipped_protected_ids"].dump(),
              HasSubstr("0x451"));
}

}  // namespace
}  // namespace yaze::cli
