#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "cli/handlers/tools/graphics_doctor_commands.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unique_temp_path.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"

namespace yaze::cli {
namespace {

using test::BuildGfxSheetTestRom;
using test::GfxSheetTestRom;

nlohmann::json RunDoctor(Rom& rom) {
  GraphicsDoctorCommandHandler handler;
  std::string out;
  const absl::Status status = handler.Run({"--format=json"}, &rom, &out);
  EXPECT_TRUE(status.ok()) << status;
  const auto begin = out.find('{');
  EXPECT_NE(begin, std::string::npos) << out;
  return nlohmann::json::parse(out.substr(begin), nullptr,
                               /*allow_exceptions=*/false);
}

bool HasFinding(const nlohmann::json& report, const std::string& id) {
  if (!report.contains("findings")) {
    return false;
  }
  // Each finding is emitted as a JSON-encoded string.
  for (const auto& finding : report["findings"]) {
    const std::string text =
        finding.is_string() ? finding.get<std::string>() : finding.dump();
    if (text.find("\"" + id + "\"") != std::string::npos) {
      return true;
    }
  }
  return false;
}

Rom LoadRom(const std::vector<uint8_t>& bytes) {
  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(bytes).ok());
  return rom;
}

std::vector<uint8_t> Encode(const std::vector<uint8_t>& data) {
  int size = 0;
  auto encoded = gfx::HyruleMagicCompress(
      data.data(), static_cast<int>(data.size()), &size, /*flag=*/0);
  encoded.resize(size);
  return encoded;
}

TEST(GraphicsDoctorTest, CleanRomHasNoErrorsAndReportsAliasesAsInfo) {
  const auto fixture = BuildGfxSheetTestRom(/*alias_2bpp=*/true);
  Rom rom = LoadRom(fixture.bytes);
  const auto report = RunDoctor(rom);
  ASSERT_FALSE(report.is_discarded());

  EXPECT_EQ(report["successful_decompressions"], 223) << report.dump(2);
  EXPECT_EQ(report["failed_decompressions"], 0);
  EXPECT_EQ(report["error_count"], 0) << report.dump(2);
  EXPECT_EQ(report["critical_count"], 0);
  EXPECT_EQ(report["warning_count"], 0) << report.dump(2);
  EXPECT_EQ(report["aliased_sheets"], 2);
  EXPECT_EQ(report["overlapping_sheets"], 0);
  EXPECT_TRUE(HasFinding(report, "sheet_alias"));
}

TEST(GraphicsDoctorTest, FlagsA3bppSheetThatOverrunsItsWramBuffer) {
  auto fixture = BuildGfxSheetTestRom();
  // Sheet 0x10 re-encoded as 0x800 bytes, as older yaze saves did.
  auto oversized = fixture.sheets.at(0x10);
  oversized.resize(0x800, 0x00);
  const auto stream = Encode(oversized);
  std::copy(stream.begin(), stream.end(),
            fixture.bytes.begin() + GfxSheetTestRom::kFreeStart);
  test::SetTestSheetPointer(fixture.bytes, 0x10, GfxSheetTestRom::kFreeStart,
                            /*fast_rom=*/false);

  Rom rom = LoadRom(fixture.bytes);
  const auto report = RunDoctor(rom);
  EXPECT_EQ(report["oversized_sheets"], 1) << report.dump(2);
  EXPECT_GE(report["error_count"], 1);
  EXPECT_TRUE(HasFinding(report, "sheet_decoded_size"));
}

TEST(GraphicsDoctorTest, FlagsPartiallyOverlappingSheets) {
  auto fixture = BuildGfxSheetTestRom();
  // Sheet 0x12's stream begins two bytes into sheet 0x11's stream.
  const auto tail = Encode(fixture.sheets.at(0x12));
  std::vector<uint8_t> head = {0x00, 0x5A};  // one literal byte
  head.insert(head.end(), tail.begin(), tail.end());
  std::copy(head.begin(), head.end(),
            fixture.bytes.begin() + GfxSheetTestRom::kFreeStart);
  test::SetTestSheetPointer(fixture.bytes, 0x11, GfxSheetTestRom::kFreeStart,
                            false);
  test::SetTestSheetPointer(fixture.bytes, 0x12,
                            GfxSheetTestRom::kFreeStart + 2, false);

  Rom rom = LoadRom(fixture.bytes);
  const auto report = RunDoctor(rom);
  EXPECT_EQ(report["overlapping_sheets"], 1) << report.dump(2);
  EXPECT_TRUE(HasFinding(report, "sheet_overlap"));
}

TEST(GraphicsDoctorTest, WarnsWhenASpritesetNamesASheetPastTheTables) {
  auto fixture = BuildGfxSheetTestRom();
  // 0x6E + 0x73 = sheet 225; the tables hold 223 sheets.
  fixture.bytes[zelda3::kSpriteBlocksetPointer + 61 * 4] = 0x6E;

  Rom rom = LoadRom(fixture.bytes);
  const auto report = RunDoctor(rom);
  EXPECT_EQ(report["invalid_group_refs"], 1) << report.dump(2);
  EXPECT_EQ(report["error_count"], 0);
  EXPECT_TRUE(HasFinding(report, "invalid_group_sheet_ref"));
}

TEST(GraphicsDoctorTest, SingleSheetModeReportsItsExtent) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadRom(fixture.bytes);
  GraphicsDoctorCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--sheet=116", "--format=json"}, &rom, &out).ok());
  EXPECT_NE(out.find("\"stored_size\": 1536"), std::string::npos) << out;
  EXPECT_NE(out.find("\"successful_decompressions\": 1"), std::string::npos)
      << out;
}

// The Oracle RC ROM must have no graphics errors. Warnings (for example an
// Oracle spriteset naming a sheet past the tables) are allowed and printed.
TEST(GraphicsDoctorRomTest, OracleRomHasNoGraphicsErrors) {
  const char* env = std::getenv("YAZE_TEST_ROM_OOS");
  if (env == nullptr || !std::filesystem::exists(env)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM";
  }
  std::ifstream file(env, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  Rom rom = LoadRom(bytes);
  const auto report = RunDoctor(rom);
  ASSERT_FALSE(report.is_discarded());
  EXPECT_EQ(report["critical_count"], 0) << report.dump(2);
  EXPECT_EQ(report["error_count"], 0) << report.dump(2);
  EXPECT_EQ(report["successful_decompressions"], 223);
  EXPECT_EQ(report["oversized_sheets"], 0);
  EXPECT_EQ(report["overlapping_sheets"], 0);
  std::cout << "graphics-doctor warnings: " << report["warning_count"]
            << ", invalid group refs: " << report["invalid_group_refs"] << "\n";
}

TEST(GraphicsDoctorTest, HeadroomReportComputesSlotSlackCeilingAndRegions) {
  auto fixture = BuildGfxSheetTestRom();
  fixture.bytes.resize(0x128000, 0x00);
  fixture.bytes[0x7FD9] = 0x01;  // US pointer tables

  const zelda3::GfxSheetPointerTables vanilla;
  const uint32_t bank23 = SnesToPc(0x23FD00);
  const uint32_t high23 = SnesToPc(0x23FE00);
  const uint32_t low23 = SnesToPc(0x23FF00);
  for (uint16_t row = 0; row < zelda3::kGfxSheetCount; ++row) {
    fixture.bytes[bank23 + row] = fixture.bytes[vanilla.bank + row];
    fixture.bytes[high23 + row] = fixture.bytes[vanilla.high + row];
    fixture.bytes[low23 + row] = fixture.bytes[vanilla.low + row];
  }

  // Place one expanded row $EC at 0x118000 (leaving 31 unclaimed $DF+ rows).
  const auto ec_data =
      test::MakeTestSheetContents(0x2EC, zelda3::kGfxSheet3bppBytes);
  const auto ec_encoded = Encode(ec_data);
  constexpr uint32_t kEcPc = 0x118000;
  std::copy(ec_encoded.begin(), ec_encoded.end(),
            fixture.bytes.begin() + kEcPc);
  test::SetTestSheetPointer(fixture.bytes, 0xEC, kEcPc, /*fast_rom=*/true,
                            {bank23, high23, low23});

  // Move sheet 0x10 to 0x11A000 with an incompressible 3bpp stream (>= 1387).
  std::vector<uint8_t> noisy(zelda3::kGfxSheet3bppBytes);
  uint32_t state = 0xCAFEBABEu;
  for (auto& byte : noisy) {
    state = state * 1664525u + 1013904223u;
    byte = static_cast<uint8_t>(state >> 24);
  }
  const auto s10_encoded = Encode(noisy);
  ASSERT_GE(s10_encoded.size(), 1387u);
  constexpr uint32_t kS10Pc = 0x11A000;
  std::copy(s10_encoded.begin(), s10_encoded.end(),
            fixture.bytes.begin() + kS10Pc);
  test::SetTestSheetPointer(fixture.bytes, 0x10, kS10Pc, /*fast_rom=*/true,
                            vanilla);
  test::SetTestSheetPointer(fixture.bytes, 0x10, kS10Pc, /*fast_rom=*/true,
                            {bank23, high23, low23});

  const auto manifest_path =
      test::UniqueTempPath("gfx_headroom_manifest", ".json");
  {
    std::ofstream out(manifest_path, std::ios::trunc);
    out << R"json({
  "manifest_version": 3,
  "graphics_sheet_regions": {
    "allocation_regions": [
      {"start": "0x238000", "end": "0x23C000"}
    ]
  }
})json";
  }

  Rom rom = LoadRom(fixture.bytes);
  GraphicsDoctorCommandHandler handler;
  std::string json_out;
  const absl::Status json_status = handler.Run(
      {"--headroom", "--manifest=" + manifest_path.string(), "--format=json"},
      &rom, &json_out);
  ASSERT_TRUE(json_status.ok()) << json_status;
  const auto begin = json_out.find('{');
  ASSERT_NE(begin, std::string::npos) << json_out;
  const nlohmann::json report = nlohmann::json::parse(
      json_out.substr(begin), nullptr, /*allow_exceptions=*/false);
  ASSERT_FALSE(report.is_discarded()) << json_out;

  EXPECT_EQ(report["mode"], "headroom");
  EXPECT_EQ(report["table_mode"], "expanded_from_rom_data");
  EXPECT_EQ(report["total_sheets"], 255);
  EXPECT_EQ(report["active_sheets"], 224);
  EXPECT_EQ(report["unclaimed_sheets"], 31);
  EXPECT_EQ(report["failed_decompressions"], 0);
  EXPECT_EQ(report["lz2_ceiling_bytes"], 1541);
  EXPECT_EQ(report["near_ceiling_threshold_bytes"], 1387);
  EXPECT_GE(report["near_ceiling_count"].get<int>(), 1);
  EXPECT_EQ(report["total_region_bytes"], 0x4000);
  const size_t expected_used = ec_encoded.size() + s10_encoded.size();
  const size_t gap1 = kS10Pc - (kEcPc + ec_encoded.size());
  const size_t gap2 = 0x11C000u - (kS10Pc + s10_encoded.size());
  EXPECT_EQ(report["total_region_used_bytes"], expected_used);
  EXPECT_EQ(report["total_region_free_bytes"], 0x4000u - expected_used);
  EXPECT_EQ(report["largest_region_gap_bytes"], std::max(gap1, gap2));

  bool saw_s10_near_ceiling = false;
  for (const auto& entry : report["near_ceiling_sheets"]) {
    if (entry["sheet"] == "0x10") {
      saw_s10_near_ceiling = true;
      EXPECT_EQ(entry["stored_size"], s10_encoded.size());
      EXPECT_EQ(entry["slack_bytes"], gap2);
    }
  }
  EXPECT_TRUE(saw_s10_near_ceiling) << report.dump(2);

  bool saw_ec_sheet = false;
  for (const auto& entry : report["sheets"]) {
    if (entry["sheet"] == "0xEC") {
      saw_ec_sheet = true;
      EXPECT_EQ(entry["pc"], "0x118000");
      EXPECT_EQ(entry["stored_size"], ec_encoded.size());
      EXPECT_EQ(entry["slack_bytes"], gap1);
      EXPECT_EQ(entry["slot_size"], kS10Pc - kEcPc);
    }
  }
  EXPECT_TRUE(saw_ec_sheet);

  std::string text_out;
  const absl::Status text_status = handler.Run(
      {"--headroom", "--manifest=" + manifest_path.string(), "--format=text"},
      &rom, &text_out);
  std::filesystem::remove(manifest_path);
  ASSERT_TRUE(text_status.ok()) << text_status;
  EXPECT_NE(text_out.find("Graphics Headroom Report (expanded_from_rom_data)"),
            std::string::npos)
      << text_out;
  EXPECT_NE(text_out.find("largest_gap="), std::string::npos) << text_out;
}

TEST(GraphicsDoctorRomTest, OracleHeadroomReportWhenProvided) {
  const char* env = std::getenv("YAZE_TEST_ROM_OOS");
  if (env == nullptr || !std::filesystem::exists(env)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM";
  }
  std::ifstream file(env, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  Rom rom = LoadRom(bytes);
  std::vector<std::string> args = {"--headroom", "--format=json"};
  if (const char* manifest_env = std::getenv("YAZE_TEST_MANIFEST_OOS");
      manifest_env != nullptr && std::filesystem::exists(manifest_env)) {
    args.push_back(std::string("--manifest=") + manifest_env);
  }
  GraphicsDoctorCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run(args, &rom, &out).ok());
  const auto begin = out.find('{');
  ASSERT_NE(begin, std::string::npos);
  const auto report = nlohmann::json::parse(out.substr(begin), nullptr,
                                            /*allow_exceptions=*/false);
  ASSERT_FALSE(report.is_discarded());
  EXPECT_EQ(report["mode"], "headroom");
  EXPECT_EQ(report["failed_decompressions"], 0);
}

}  // namespace
}  // namespace yaze::cli
