#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "cli/handlers/tools/diagnostic_types.h"
#include "cli/handlers/tools/overworld_doctor_commands.h"
#include "cli/handlers/tools/rom_doctor_commands.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_item.h"

namespace yaze::cli {
namespace {

// Valid Oracle of Secrets tile16 entries 0x0F1, 0x0F2 and 0xEA8. An earlier
// doctor heuristic flagged them as corrupt and --fix zeroed them.
constexpr uint32_t kTile16F1 = 0x1E8788;
constexpr uint32_t kTile16EA8 = 0x1EF540;
const std::vector<uint8_t> kTile16F1F2 = {0x16, 0x30, 0x00, 0x30, 0x26, 0x30,
                                          0x10, 0x30, 0xC9, 0x28, 0xC9, 0x68,
                                          0xDF, 0x28, 0xDF, 0x68};
const std::vector<uint8_t> kTile16EA8Words = {0xAA, 0x08, 0xAA, 0x08,
                                              0xAA, 0x08, 0xAA, 0x08};

Rom MakeExpandedTile16Rom() {
  std::vector<uint8_t> data(0x200000, 0x00);
  data[kZSCustomVersionPos] = 3;
  data[kMap16ExpandedFlagPos] = 0x00;
  std::copy(kTile16F1F2.begin(), kTile16F1F2.end(), data.begin() + kTile16F1);
  std::copy(kTile16EA8Words.begin(), kTile16EA8Words.end(),
            data.begin() + kTile16EA8);
  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(data).ok());
  return rom;
}

std::vector<uint8_t> Bytes(const Rom& rom, uint32_t addr, size_t count) {
  return {rom.data() + addr, rom.data() + addr + count};
}

TEST(OverworldDoctorTile16Test, NativeCoverageCountsExpandedSecrets) {
  test::native_overworld::NativeDirectoryFixture fixture(192);
  fixture.SeedNativeSpritePrefix();
  fixture.bytes[zelda3::overworldItemsAddressBank] = 0x1B;
  fixture.Word(0xD8000, 0xFFFF);
  for (int map = 0; map < 192; ++map) {
    fixture.Word(fixture.Entry(23).pc_address + map * 2, 0x8000);
  }
  fixture.Word(fixture.Entry(23).pc_address + 2 * 0xAB, 0x8010);
  fixture.Word(0xD8010, 2 * (7 * 64 + 5));
  fixture.bytes[0xD8012] = 0x0C;
  fixture.Word(0xD8013, 0xFFFF);
  fixture.UpgradeToRevision4();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  OverworldDoctorCommandHandler handler;
  std::string out;
  testing::internal::CaptureStdout();
  const auto status = handler.Run({"--format=text", "--dry-run"}, &rom, &out);
  const auto text = testing::internal::GetCapturedStdout();
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_NE(text.find("items     : total=1 unique=1 most_common=0xAB (1)"),
            std::string::npos)
      << text;
  EXPECT_EQ(rom.vector(), fixture.bytes);
}

TEST(OverworldDoctorExitTest, ReportsCollapsedTableWithoutRepairingIt) {
  for (uint8_t map : {0x00, 0x2A}) {
    SCOPED_TRACE(static_cast<int>(map));
    auto data = MakeExpandedTile16Rom().vector();
    std::fill_n(data.begin() + zelda3::OWExitMapId, zelda3::kNumOverworldExits,
                map);
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(data).ok());
    OverworldDoctorCommandHandler handler;
    std::string out;
    ASSERT_TRUE(handler.Run({"--fix", "--format=json"}, &rom, &out).ok());
    const auto report = nlohmann::json::parse(out);
    EXPECT_TRUE(report.at("has_problems").get<bool>());
    EXPECT_GT(report.at("error_count").get<int>(), 0);
    int matches = 0;
    for (const auto& item : report.at("findings")) {
      const auto finding = nlohmann::json::parse(item.get<std::string>());
      if (finding.at("id") == "exit_map_collapse") {
        ++matches;
        EXPECT_EQ(finding.at("severity"), "error");
        EXPECT_FALSE(finding.at("fixable").get<bool>());
      }
    }
    EXPECT_EQ(matches, 1);
    EXPECT_EQ(Bytes(rom, zelda3::OWExitMapId, zelda3::kNumOverworldExits),
              std::vector<uint8_t>(zelda3::kNumOverworldExits, map));
  }
}

TEST(OverworldDoctorExitTest, AllowsMapZeroAndRepeatedDestinations) {
  auto data = MakeExpandedTile16Rom().vector();
  data[zelda3::OWExitMapId + zelda3::kNumOverworldExits - 1] = 0x0B;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  OverworldDoctorCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--format=json"}, &rom, &out).ok());
  EXPECT_EQ(out.find("exit_map_collapse"), std::string::npos) << out;
}

TEST(OverworldDoctorTile16Test, FixLeavesValidTile16EntriesAlone) {
  Rom rom = MakeExpandedTile16Rom();

  OverworldDoctorCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--fix", "--format=json"}, &rom, &out).ok());

  EXPECT_EQ(out.find("tile16_corruption"), std::string::npos) << out;
  EXPECT_EQ(Bytes(rom, kTile16F1, kTile16F1F2.size()), kTile16F1F2);
  EXPECT_EQ(Bytes(rom, kTile16EA8, kTile16EA8Words.size()), kTile16EA8Words);
}

TEST(OverworldDoctorTile16Test, RomDoctorDoesNotFlagFixedAddresses) {
  Rom rom = MakeExpandedTile16Rom();

  RomDoctorCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--format=json"}, &rom, &out).ok());

  EXPECT_EQ(out.find("known_corruption_pattern"), std::string::npos) << out;
}

}  // namespace
}  // namespace yaze::cli
