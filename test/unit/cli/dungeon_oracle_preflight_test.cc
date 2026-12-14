// Unit tests for DungeonOraclePreflightCommandHandler.
//
// All tests use synthetic ROMs (0x200000 blank or 0x100000) so no fixture
// is required. Integration tests against real Oracle ROMs live in
// test/integration/zelda3/minecart_audit_integration_test.cc.

#include "cli/handlers/game/oracle_menu_commands.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <tuple>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "cli/handlers/game/dungeon_collision_commands.h"
#include "cli/handlers/game/dungeon_room_states_commands.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/water_fill_zone.h"

namespace yaze::cli {
namespace {

using ::testing::HasSubstr;
using json = nlohmann::json;

constexpr int kSmallRomSize = 0x100000;  // no water-fill region
constexpr int kFullRomSize = 0x200000;   // water-fill region present

// Injects a stop tile into a room via the import handler so the
// required-room check can succeed on a blank ROM.
// Temp paths must be unique per process: CI runs `ctest ... 4 jobs` and
// gtest_discover_tests gives each case its own process, so a constant filename
// under the shared temp directory is written and deleted by several tests at
// once.
std::string UniqueTempPath(absl::string_view stem) {
  static std::atomic<int> counter{0};
  const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
  const std::string test_name = info ? info->name() : "unknown_test";
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  return (std::filesystem::temp_directory_path() /
          absl::StrCat(stem, "_", test_name, "_", stamp, "_", counter++))
      .string();
}

absl::Status InjectCollisionTile(Rom* rom, int room_id, int offset,
                                 int tile_value) {
  const std::string json = absl::StrFormat(
      R"({"version":1,"rooms":[{"room_id":"0x%02X","tiles":[[%d,%d]]}]})",
      room_id, offset, tile_value);
  auto tmp = UniqueTempPath("yaze_oracle_preflight_inject");
  {
    std::ofstream f(tmp, std::ios::out | std::ios::binary | std::ios::trunc);
    f << json;
  }
  handlers::DungeonImportCustomCollisionJsonCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--in", tmp, "--mock-rom", "--format=json"}, rom, &out);
  std::filesystem::remove(tmp);
  return status;
}

absl::Status WriteD4WaterFillTable(Rom* rom, bool include_room_27) {
  std::vector<zelda3::WaterFillZoneEntry> zones = {
      {.room_id = 0x25, .sram_bit_mask = 0x02, .fill_offsets = {0x0B45}}};
  if (include_room_27) {
    zones.push_back(
        {.room_id = 0x27, .sram_bit_mask = 0x01, .fill_offsets = {0x03EA}});
  }
  return zelda3::WriteWaterFillTable(rom, zones);
}

const json& GetPreflightReport(const json& document) {
  return document.at("Dungeon Oracle Preflight");
}

// ---------------------------------------------------------------------------
// Basic pass/fail cases
// ---------------------------------------------------------------------------

TEST(DungeonOraclePreflightTest, FullRomPassesWithDefaultOptions) {
  // A 0x200000 blank ROM satisfies all default checks: water-fill region
  // present, zero-zone table valid, collision maps load cleanly (null ptrs).
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run({"--format=json"}, &rom, &out);
  EXPECT_TRUE(status.ok()) << status.message();
  EXPECT_THAT(out, HasSubstr("\"ok\": true"));
  EXPECT_THAT(out, HasSubstr("\"status\": \"pass\""));
  EXPECT_THAT(out, HasSubstr("\"error_count\": 0"));
}

TEST(DungeonOraclePreflightTest, SmallRomFailsWaterFillRegionMissing) {
  // ROM smaller than 0x130000 lacks the water-fill reserved region.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kSmallRomSize, 0)).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run({"--format=json"}, &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_THAT(out, HasSubstr("\"ok\": false"));
  EXPECT_THAT(out, HasSubstr("\"status\": \"fail\""));
  EXPECT_THAT(out, HasSubstr("ORACLE_WATER_FILL_REGION_MISSING"));
  EXPECT_THAT(out, HasSubstr("\"water_fill_region_ok\": false"));
}

// ---------------------------------------------------------------------------
// Per-check boolean fields
// ---------------------------------------------------------------------------

TEST(DungeonOraclePreflightTest, JsonOutputContainsPerCheckBooleans) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  ASSERT_TRUE(handler.Run({"--format=json"}, &rom, &out).ok());

  EXPECT_THAT(out, HasSubstr("\"water_fill_region_ok\""));
  EXPECT_THAT(out, HasSubstr("\"water_fill_table_ok\""));
  EXPECT_THAT(out, HasSubstr("\"custom_collision_maps_ok\""));
  EXPECT_THAT(out, HasSubstr("\"errors\""));
}

TEST(DungeonOraclePreflightTest, SkipCollisionMapsOmitsMapCheck) {
  // --skip-collision-maps should still emit custom_collision_maps_ok: true
  // (because no map errors were generated) and succeed.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--skip-collision-maps", "--format=json"}, &rom, &out);
  EXPECT_TRUE(status.ok()) << status.message();
  EXPECT_THAT(out, HasSubstr("\"custom_collision_maps_ok\": true"));
}

// ---------------------------------------------------------------------------
// Required-room checks
// ---------------------------------------------------------------------------

TEST(DungeonOraclePreflightTest, RequiredCollisionRoomsFailsWhenRoomHasNoData) {
  // Room 0x32 (D3 prison) has no authored collision on a blank ROM.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--required-collision-rooms=0x32", "--format=json"}, &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(out, HasSubstr("\"required_rooms_ok\": false"));
  EXPECT_THAT(out, HasSubstr("ORACLE_REQUIRED_ROOM_MISSING_COLLISION"));
  EXPECT_THAT(out, HasSubstr("\"required_rooms_checked\": 1"));
  EXPECT_THAT(out, HasSubstr("\"required_rooms_check\": \"ran\""));
}

TEST(DungeonOraclePreflightTest, RequiredCollisionRoomsPassesWhenDataPresent) {
  // Inject collision for room 0x25, then run preflight requiring it.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  // Offset 500 = y=7, x=52 in the 64x64 grid.
  ASSERT_TRUE(InjectCollisionTile(&rom, 0x25, 500, 0xB7).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--required-collision-rooms=0x25", "--format=json"}, &rom, &out);
  EXPECT_TRUE(status.ok()) << status.message();
  EXPECT_THAT(out, HasSubstr("\"required_rooms_ok\": true"));
  EXPECT_THAT(out, HasSubstr("\"required_rooms_checked\": 1"));
  EXPECT_THAT(out, HasSubstr("\"required_rooms_check\": \"ran\""));
}

TEST(DungeonOraclePreflightTest, D4WaterRoomsRequiredCheck) {
  // Simulate D4 water profile validation: rooms 0x25 and 0x27 both required.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  // Only inject 0x25 — 0x27 is missing. Preflight should fail.
  ASSERT_TRUE(InjectCollisionTile(&rom, 0x25, 500, 0xB7).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--required-collision-rooms=0x25,0x27", "--format=json"}, &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(out, HasSubstr("\"required_rooms_ok\": false"));
  EXPECT_THAT(out, HasSubstr("\"required_rooms_checked\": 2"));
  // Full-size ROM: check ran, so the field must say "ran".
  EXPECT_THAT(out, HasSubstr("\"required_rooms_check\": \"ran\""));
}

TEST(DungeonOraclePreflightTest, InvalidRoomIdInRequiredListErrors) {
  // Hex parse error in the room list should return InvalidArgument.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--required-collision-rooms=not_a_hex", "--format=json"}, &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

TEST(DungeonOraclePreflightTest,
     RequiredWaterFillRoomsFailsForStructurallyValidOneRoomTable) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());
  ASSERT_TRUE(WriteD4WaterFillTable(&rom, /*include_room_27=*/false).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--required-water-fill-rooms=0x25,0x27", "--format=json"}, &rom, &out);
  EXPECT_FALSE(status.ok());

  const auto document = json::parse(out);
  const auto& report = GetPreflightReport(document);
  EXPECT_FALSE(report.at("ok").get<bool>());
  EXPECT_TRUE(report.at("water_fill_table_ok").get<bool>());
  EXPECT_EQ(report.at("required_water_fill_rooms_checked").get<int>(), 2);
  EXPECT_FALSE(report.at("required_water_fill_rooms_ok").get<bool>());
  ASSERT_EQ(report.at("errors").size(), 1u) << report.dump(2);
  EXPECT_EQ(report.at("errors").at(0).at("code").get<std::string>(),
            "ORACLE_REQUIRED_WATER_FILL_ROOM_MISSING");
  EXPECT_EQ(report.at("errors").at(0).at("room_id").get<std::string>(), "0x27");
}

TEST(DungeonOraclePreflightTest,
     RequiredWaterFillRoomsPassForTrackedD4TwoRoomTable) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());
  ASSERT_TRUE(WriteD4WaterFillTable(&rom, /*include_room_27=*/true).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--required-water-fill-rooms=0x25,0x27", "--format=json"}, &rom, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto document = json::parse(out);
  const auto& report = GetPreflightReport(document);
  EXPECT_TRUE(report.at("ok").get<bool>());
  EXPECT_TRUE(report.at("water_fill_table_ok").get<bool>());
  EXPECT_EQ(report.at("required_water_fill_rooms_checked").get<int>(), 2);
  EXPECT_TRUE(report.at("required_water_fill_rooms_ok").get<bool>());
  EXPECT_TRUE(report.at("errors").empty());

  const auto zones_or = zelda3::LoadWaterFillTable(&rom);
  ASSERT_TRUE(zones_or.ok()) << zones_or.status().message();
  ASSERT_EQ(zones_or->size(), 2u);
  EXPECT_EQ(zones_or->at(0).room_id, 0x25);
  EXPECT_EQ(zones_or->at(0).sram_bit_mask, 0x02);
  EXPECT_EQ(zones_or->at(1).room_id, 0x27);
  EXPECT_EQ(zones_or->at(1).sram_bit_mask, 0x01);
}

TEST(DungeonOraclePreflightTest, InvalidRequiredWaterFillRoomErrors) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--required-water-fill-rooms=not_a_hex", "--format=json"}, &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

TEST(DungeonOraclePreflightTest,
     RequiredWaterFillRoomAboveByteRangeIsInvalidArgument) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status = handler.Run({"--required-water-fill-rooms=0x100",
                                   "--skip-collision-maps", "--format=json"},
                                  &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);

  const auto document = json::parse(out);
  const auto& report = GetPreflightReport(document);
  EXPECT_FALSE(report.at("ok").get<bool>());
  ASSERT_EQ(report.at("errors").size(), 1u) << report.dump(2);
  EXPECT_EQ(report.at("errors").at(0).at("code").get<std::string>(),
            "ORACLE_REQUIRED_WATER_FILL_ROOM_OUT_OF_RANGE");
  EXPECT_EQ(report.at("errors").at(0).at("status").get<std::string>(),
            "INVALID_ARGUMENT");
  EXPECT_EQ(report.at("errors").at(0).at("room_id").get<std::string>(),
            "0x100");
}

TEST(DungeonOraclePreflightTest,
     StructurallyValidWaterFillTableStillPassesWithoutMembershipOptIn) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());
  ASSERT_TRUE(WriteD4WaterFillTable(&rom, /*include_room_27=*/false).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--skip-collision-maps", "--format=json"}, &rom, &out);
  EXPECT_TRUE(status.ok()) << status.message() << "\n" << out;

  const auto document = json::parse(out);
  const auto& report = GetPreflightReport(document);
  EXPECT_TRUE(report.at("ok").get<bool>());
  EXPECT_TRUE(report.at("water_fill_table_ok").get<bool>());
  EXPECT_FALSE(report.contains("required_water_fill_rooms_checked"));
  EXPECT_FALSE(report.contains("required_water_fill_rooms_ok"));
}

// ---------------------------------------------------------------------------
// required_rooms_check: "skipped" when ROM lacks write-support region
// ---------------------------------------------------------------------------

TEST(DungeonOraclePreflightTest, RequiredRoomsCheckReportsSkippedOnSmallRom) {
  // A small ROM (0x100000) lacks HasCustomCollisionWriteSupport.
  // The preflight library skips the required-room check; the command must
  // report "required_rooms_check": "skipped" rather than silently claiming
  // required_rooms_ok: true.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kSmallRomSize, 0)).ok());

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  // Ignore the status — small ROM fails water-fill region check first.
  // We only care about the shape of the output, not the exit code.
  [[maybe_unused]] auto ignored_status = handler.Run(
      {"--required-collision-rooms=0x25", "--format=json"}, &rom, &out);

  EXPECT_THAT(out, HasSubstr("\"required_rooms_check\": \"skipped\""));
  // required_rooms_ok must NOT be present when the check was skipped.
  EXPECT_THAT(out, ::testing::Not(HasSubstr("\"required_rooms_ok\"")));
}

// ---------------------------------------------------------------------------
// --report write path: fail loudly on unwritable path
// ---------------------------------------------------------------------------

TEST(DungeonOraclePreflightTest, ReportWriteFailsOnUnwritablePath) {
  // An unwritable --report path must:
  //   (a) return PermissionDenied
  //   (b) produce EMPTY stdout (not "{}" — ValidateArgs runs before the
  //       formatter, so no wrapper object is emitted on this failure path)
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  const std::string bad_path = "/nonexistent_yaze_test_dir_zzzz/report.json";

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--report", bad_path, "--format=json"}, &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kPermissionDenied)
      << status.message();
  // stdout must be empty — the probe fires in ValidateArgs() before the
  // formatter wrapper object is opened by CommandHandler::Run().
  EXPECT_TRUE(out.empty()) << "Expected empty stdout on PermissionDenied, got: "
                           << out;
}

TEST(DungeonOraclePreflightTest, InvalidRequiredRoomsDoesNotClobberReportFile) {
  // Validation probe must not truncate an existing report file if Execute()
  // later fails argument parsing (invalid required-collision-rooms token).
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  const auto report_path =
      UniqueTempPath("yaze_oracle_preflight_no_clobber_report");
  const std::string sentinel = "SENTINEL_REPORT_CONTENT\n";
  {
    std::ofstream f(report_path,
                    std::ios::out | std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(f.is_open());
    f << sentinel;
    ASSERT_TRUE(f.good());
  }

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--report", report_path,
                   "--required-collision-rooms=not_a_hex", "--format=json"},
                  &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument)
      << status.message();

  std::ifstream f(report_path, std::ios::in | std::ios::binary);
  const std::string content((std::istreambuf_iterator<char>(f)),
                            std::istreambuf_iterator<char>());
  EXPECT_EQ(content, sentinel);
  f.close();

  std::error_code cleanup_ec;
  std::filesystem::remove(report_path, cleanup_ec);
}

TEST(DungeonOraclePreflightTest, ReportWriteSucceedsAndContainsFullJson) {
  // A valid temp path must produce a well-formed JSON file with all fields.
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(kFullRomSize, 0)).ok());

  const auto report_path = UniqueTempPath("yaze_oracle_preflight_report");

  handlers::DungeonOraclePreflightCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--report", report_path, "--format=json"}, &rom, &out);
  ASSERT_TRUE(status.ok()) << status.message();

  // Report file must exist and contain the expected keys.
  ASSERT_TRUE(std::filesystem::exists(report_path));
  std::ifstream f(report_path);
  const std::string content((std::istreambuf_iterator<char>(f)),
                            std::istreambuf_iterator<char>());
  EXPECT_THAT(content, HasSubstr("\"ok\""));
  EXPECT_THAT(content, HasSubstr("\"status\""));
  EXPECT_THAT(content, HasSubstr("\"errors\""));
  EXPECT_THAT(content, HasSubstr("\"water_fill_region_ok\""));
  f.close();

  std::error_code cleanup_ec;
  std::filesystem::remove(report_path, cleanup_ec);
}

// ============================================================================
// DungeonRoomStatesDeriveCommandHandler unit tests
// ============================================================================

struct ScopedTempDir {
  std::filesystem::path path;
  explicit ScopedTempDir(absl::string_view stem) : path(UniqueTempPath(stem)) {
    std::filesystem::create_directories(path);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void WriteFileBytes(const std::filesystem::path& path,
                    const std::vector<uint8_t>& bytes) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  ASSERT_TRUE(out.good()) << path;
}

void WriteFileText(const std::filesystem::path& path, absl::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  ASSERT_TRUE(out.is_open()) << path;
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  ASSERT_TRUE(out.good()) << path;
}

std::string ReadFileText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in.is_open()) << path;
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

std::string SelectedPairSha256Pair(const std::vector<uint8_t>& low,
                                   const std::vector<uint8_t>& high) {
  const std::string low_str(reinterpret_cast<const char*>(low.data()),
                            low.size());
  const std::string high_str(reinterpret_cast<const char*>(high.data()),
                             high.size());
  return absl::StrCat(core::ComputeSourceArtifactSha256(low_str), ",",
                      core::ComputeSourceArtifactSha256(high_str));
}

std::string SelectedPairSha256Arg(const std::vector<uint8_t>& low,
                                  const std::vector<uint8_t>& high) {
  return absl::StrCat("--selected-pair-sha256=",
                      SelectedPairSha256Pair(low, high));
}

void AppendType1(std::vector<uint8_t>& dst, uint8_t id, uint8_t x, uint8_t y,
                 uint8_t size) {
  dst.push_back(static_cast<uint8_t>((x << 2) | ((size >> 2) & 0x03)));
  dst.push_back(static_cast<uint8_t>((y << 2) | (size & 0x03)));
  dst.push_back(id);
}

void AppendType2(std::vector<uint8_t>& dst, uint16_t id, uint8_t x, uint8_t y) {
  dst.push_back(static_cast<uint8_t>(0xFC | ((x >> 4) & 0x03)));
  dst.push_back(static_cast<uint8_t>(((x & 0x0F) << 4) | ((y >> 2) & 0x0F)));
  dst.push_back(static_cast<uint8_t>(((y & 0x03) << 6) | (id & 0x3F)));
}

void AppendType3(std::vector<uint8_t>& dst, uint16_t id, uint8_t x, uint8_t y) {
  dst.push_back(static_cast<uint8_t>((x << 2) | (id & 0x03)));
  dst.push_back(static_cast<uint8_t>((y << 2) | ((id >> 2) & 0x03)));
  dst.push_back(static_cast<uint8_t>((id >> 4) & 0xFF));
}

void AppendU16LE(std::vector<uint8_t>& buf, size_t offset, uint16_t value) {
  buf[offset] = static_cast<uint8_t>(value & 0xFF);
  buf[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}

void AppendU24LE(std::vector<uint8_t>& buf, size_t offset, uint32_t value) {
  buf[offset] = static_cast<uint8_t>(value & 0xFF);
  buf[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
  buf[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
}

std::vector<uint8_t> BuildD4LowStream(bool with_extra_decor) {
  std::vector<uint8_t> s = {0x00, 0x00};
  AppendType2(s, 0x11F, 24, 8);
  AppendType2(s, 0x124, 13, 9);
  AppendType2(s, 0x129, 12, 27);
  AppendType3(s, 0xFEE, 6, 49);
  AppendType3(s, 0xFEF, 55, 49);
  AppendType1(s, 0x005, 2, 2, 1);
  if (with_extra_decor) {
    AppendType1(s, 0x005, 10, 2, 1);
  }
  AppendType2(s, 0x132, 12, 39);
  AppendType2(s, 0x132, 30, 25);
  // End layer 0, empty layer 1, empty layer 2.
  s.insert(s.end(), {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});
  return s;
}

std::vector<uint8_t> BuildD4HighStream(bool with_extra_decor) {
  std::vector<uint8_t> s = {0x00, 0x00};
  AppendType2(s, 0x11F, 24, 8);
  AppendType2(s, 0x124, 13, 9);
  AppendType2(s, 0x129, 12, 27);
  AppendType3(s, 0xFEE, 6, 49);
  AppendType3(s, 0xFEF, 55, 49);
  AppendType1(s, 0x005, 2, 2, 1);
  if (with_extra_decor) {
    AppendType1(s, 0x005, 10, 2, 1);
  }
  AppendType2(s, 0x133, 12, 39);
  AppendType2(s, 0x135, 30, 25);
  s.insert(s.end(), {0xFF, 0xFF});  // End layer 0.

  // Layer 1: exact 1328-cell one-Tile8 inset for both 0xC9 and 0xD9.
  constexpr std::array<std::tuple<uint8_t, uint8_t, uint8_t>, 12> kBlocks = {{
      {22, 26, 14},
      {34, 26, 14},
      {22, 28, 14},
      {34, 28, 14},
      {6, 40, 15},
      {22, 40, 15},
      {38, 40, 15},
      {42, 40, 15},
      {6, 42, 15},
      {22, 42, 15},
      {38, 42, 15},
      {42, 42, 15},
  }};
  for (uint8_t id : {uint8_t{0xC9}, uint8_t{0xD9}}) {
    for (const auto& [x, y, sz] : kBlocks) {
      AppendType1(s, id, x, y, sz);
    }
  }
  s.insert(s.end(), {0xFF, 0xFF, 0xFF, 0xFF});  // End layer 1 & layer 2.
  return s;
}

void PopulateD4ProjectRoot(const std::filesystem::path& root,
                           const std::vector<uint8_t>& low_template,
                           const std::vector<uint8_t>& high_template,
                           bool include_empty_table_guard = true) {
  WriteFileText(root / "Dungeons/Collision/CollisionTablesExpanded.asm",
                "; stub\n");
  WriteFileText(root / "Dungeons/wall_profile_selector.asm", "; stub\n");
  WriteFileText(root / "Dungeons/Data/wall_profiles/wall_profiles.asm",
                "; stub\n");
  WriteFileText(root / "Dungeons/Collision/water_collision.asm", "; stub\n");

  const std::string guard_body =
      include_empty_table_guard ? "  STA.b $08\n"
                                  "  SEP #$20\n"
                                  "  LDA.b #$50 : STA.b $0A\n"
                                  "  REP #$20\n"
                                  "  LDY.w #$0000\n"
                                  "  LDA.b [$08],Y : CMP.w #$FFFF : BEQ .done\n"
                                  "  TAX\n"
                                  "  LDY.w #$0003\n"
                                  "  NOP\n"
                                : "  STA.b $08\n  TAX\n";
  const std::string control_asm = absl::StrCat(
      "D4Water_ApplyCollision:\n{\n  .pointer\n", guard_body,
      "  .next\n  .done\n  RTL\n}\n"
      "D4Water25Low: incbin \"Dungeons/generated/d4_water/25-low.bin\"\n"
      "D4Water25High: incbin \"Dungeons/generated/d4_water/25-high.bin\"\n"
      "D4Water25LowCollision: incbin "
      "\"Dungeons/generated/d4_water/25-low-collision.bin\"\n"
      "D4Water25HighCollision: incbin "
      "\"Dungeons/generated/d4_water/25-high-collision.bin\"\n");
  WriteFileText(root / "Dungeons/d4_water_control.asm", control_asm);

  WriteFileBytes(root / "Data/Rooms/d4_water/25-low.bin", low_template);
  WriteFileBytes(root / "Data/Rooms/d4_water/25-high.bin", high_template);
  WriteFileBytes(root / "Data/Rooms/d4_water/25-empty-collision.bin",
                 {0xFF, 0xFF});

  const std::string manifest = R"({
  "version": 1,
  "rooms": [
    {
      "room_id": "0x25",
      "label": "D4 Water Hub",
      "states": [
        {
          "name": "low",
          "when": [{"address": "0x7EF411", "mask": "0x04", "set": false}],
          "objects": {"file": "Data/Rooms/d4_water/25-low.bin"},
          "collision": {"file": "Data/Rooms/d4_water/25-empty-collision.bin"}
        },
        {
          "name": "high",
          "when": [{"address": "0x7EF411", "mask": "0x04", "set": true}],
          "objects": {"file": "Data/Rooms/d4_water/25-high.bin"},
          "collision": {"file": "Data/Rooms/d4_water/25-empty-collision.bin"}
        }
      ]
    }
  ]
})";
  WriteFileText(root / "Dungeons/room_states.json", manifest);
}

void BuildD4SyntheticRom(Rom& rom, const std::vector<uint8_t>& room25_objects,
                         uint8_t room25_custom_collision_tile = 0xF5) {
  std::vector<uint8_t> data(kFullRomSize, 0x00);

  // Room header table at $04:8000 (PC 0x20000); default header at $04:8400,
  // Room 0x25 header at $04:8420.
  AppendU24LE(data, zelda3::kRoomHeaderPointer, 0x048000);
  data[zelda3::kRoomHeaderPointerBank] = 0x04;
  for (int r = 0; r < zelda3::kNumberOfRooms; ++r) {
    AppendU16LE(data, 0x20000 + r * 2, r == 0x25 ? 0x8420 : 0x8400);
  }
  data[0x20420 + 0] = 0x90;
  data[0x20420 + 2] = 0x01;
  data[0x20420 + 4] = 0x00;
  data[0x20420 + 5] = 0x00;
  data[0x20420 + 6] = 0x00;
  data[0x20420 + 10] = 0x34;

  // Object pointer table at $1F:8000 (PC 0xF8000); empty stream at $1F:8800,
  // Room 0x25 at $1F:8900, Room 0x27 (overlay + switch target) at $1F:8C00.
  AppendU24LE(data, zelda3::kRoomObjectPointer, 0x1F8000);
  for (int r = 0; r < zelda3::kNumberOfRooms; ++r) {
    uint32_t ptr = 0x1F8800;
    if (r == 0x25) {
      ptr = 0x1F8900;
    } else if (r == 0x27) {
      ptr = 0x1F8C00;
    }
    AppendU24LE(data, 0xF8000 + r * 3, ptr);
  }
  const std::vector<uint8_t> empty_obj = {0x00, 0x00, 0xFF, 0xFF,
                                          0xFF, 0xFF, 0xFF, 0xFF};
  std::copy(empty_obj.begin(), empty_obj.end(), data.begin() + 0xF8800);
  std::copy(room25_objects.begin(), room25_objects.end(),
            data.begin() + 0xF8900);

  std::vector<uint8_t> room27_objects = {0x00, 0x00};
  AppendType2(room27_objects, 0x137, 10, 12);
  room27_objects.insert(room27_objects.end(), {0xFF, 0xFF});
  AppendType1(room27_objects, 0xC9, 8, 8, 0);
  room27_objects.insert(room27_objects.end(), {0xFF, 0xFF, 0xFF, 0xFF});
  std::copy(room27_objects.begin(), room27_objects.end(),
            data.begin() + 0xF8C00);

  // Sprite pointer table at $09:D62E (PC 0x4D62E); empty stream at $09:D8AE,
  // Room 0x25 ABI v2 at $09:D8C0, Room 0x27 switch at $09:D8E0.
  AppendU16LE(data, zelda3::kRoomsSpritePointer, 0xD62E);
  for (int r = 0; r < zelda3::kNumberOfRooms; ++r) {
    uint16_t ptr = 0xD8AE;
    if (r == 0x25) {
      ptr = 0xD8C0;
    } else if (r == 0x27) {
      ptr = 0xD8E0;
    }
    AppendU16LE(data, 0x4D62E + r * 2, ptr);
  }
  data[0x4D8AE] = 0x00;
  data[0x4D8AF] = 0xFF;
  // Room 0x25 ABI v2: paired valve 0x04 at (7,6) and (7,15) + Baby 0x39 (5,19).
  const std::vector<uint8_t> room25_sprites = {
      0x00, 0x06, 0x07, 0x04, 0x0F, 0x07, 0x04, 0x13, 0x05, 0x39, 0xFF};
  std::copy(room25_sprites.begin(), room25_sprites.end(),
            data.begin() + 0x4D8C0);
  // Room 0x27 switch 0x21 at (5,6).
  const std::vector<uint8_t> room27_sprites = {0x00, 0x06, 0x05, 0x21, 0xFF};
  std::copy(room27_sprites.begin(), room27_sprites.end(),
            data.begin() + 0x4D8E0);

  // Room 0x25 single-tile custom collision at $25:8450 (PC 0x128450).
  AppendU24LE(data, zelda3::kCustomCollisionRoomPointers + 0x25 * 3, 0x258450);
  const std::vector<uint8_t> col_blob = {
      0xF0, 0xF0, 0x00, 0x00, room25_custom_collision_tile, 0xFF, 0xFF};
  std::copy(col_blob.begin(), col_blob.end(), data.begin() + 0x128450);

  ASSERT_TRUE(rom.LoadFromData(data).ok());
}

TEST(DungeonRoomStatesDeriveTest,
     DerivesSavedRoom25AndRuntimeTablesFromManifestFixture) {
  ScopedTempDir tmp("yaze_d4_derive_ok");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  const auto saved_room25 = BuildD4LowStream(/*with_extra_decor=*/true);
  const auto expected_high = BuildD4HighStream(/*with_extra_decor=*/true);
  PopulateD4ProjectRoot(root, low_template, high_template);

  Rom rom;
  BuildD4SyntheticRom(rom, saved_room25, /*room25_custom_collision_tile=*/0xF5);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--root=" + root.string(), "--output=" + output.string(),
       "--room-states=" + (root / "Dungeons/room_states.json").string(),
       "--state-root=" + root.string(),
       SelectedPairSha256Arg(low_template, high_template), "--format=json"},
      &rom, &out);
  ASSERT_TRUE(status.ok()) << status.message();

  const auto parsed = json::parse(out);
  EXPECT_TRUE(parsed.at("enabled").get<bool>());
  EXPECT_FALSE(parsed.at("dry_run").get<bool>());
  EXPECT_EQ(parsed.at("selected_pair_sha256").get<std::string>(),
            SelectedPairSha256Pair(low_template, high_template));
  EXPECT_TRUE(parsed.at("selected_pair_sha256_override").get<bool>());
  EXPECT_EQ(parsed.at("files").get<int>(), 5);
  EXPECT_FALSE(parsed.at("low_matches_saved").get<bool>());

  const std::string low_bytes = ReadFileText(output / "d4_water/25-low.bin");
  const std::string high_bytes = ReadFileText(output / "d4_water/25-high.bin");
  const std::string low_col =
      ReadFileText(output / "d4_water/25-low-collision.bin");
  const std::string high_col =
      ReadFileText(output / "d4_water/25-high-collision.bin");
  const std::string asm_text =
      ReadFileText(output / "water_gate_runtime_tables.asm");

  EXPECT_EQ(std::vector<uint8_t>(low_bytes.begin(), low_bytes.end()),
            saved_room25);
  EXPECT_EQ(std::vector<uint8_t>(high_bytes.begin(), high_bytes.end()),
            expected_high);
  EXPECT_EQ(low_col, std::string("\xFF\xFF", 2));
  EXPECT_EQ(high_col, std::string("\xFF\xFF", 2));
  EXPECT_EQ(parsed.at("generated_sha256").at("d4_water/25-low.bin"),
            core::ComputeSourceArtifactSha256(low_bytes));
  EXPECT_EQ(parsed.at("generated_sha256").at("d4_water/25-high.bin"),
            core::ComputeSourceArtifactSha256(high_bytes));
  EXPECT_EQ(parsed.at("generated_sha256").at("water_gate_runtime_tables.asm"),
            core::ComputeSourceArtifactSha256(asm_text));

  // Byte-for-byte parity with generate_water_gate_runtime_tables.py output.
  EXPECT_THAT(asm_text, HasSubstr("db $27 : dw WaterOverlayData_Room27\n"));
  EXPECT_THAT(
      asm_text,
      HasSubstr("db $20, $20, $C9 ; id=$00C9 x=8 y=8 size=0 layer=1\n"));
  EXPECT_THAT(asm_text,
              HasSubstr("db $25, $34, $24 ; marker=$0124 obj=(13,9)\n"));
  EXPECT_THAT(asm_text,
              HasSubstr("db $27, $28, $30 ; marker=$0137 obj=(10,12)\n"));
  EXPECT_THAT(
      asm_text,
      HasSubstr(
          "\n; Room25 typed contacts ABI2; Tile8 objects, Tile16 actors.\n"
          "; RemoteXY,ManualXY,HatchXY,MouthXY,CatchXmin/Xend/Ymin/Yend\n"
          "D4HubContacts:\n"
          "D4HubContactsBound = 1\n"
          "  db $02, $01\n"
          "  dw $0A70, $0460, $0A70, $04F0, $0A68, $0448, $0A68, $0470, "
          "$0A30, $0A99, $0468, $0479\n"));
}

TEST(DungeonRoomStatesDeriveTest,
     DerivesSavedRoom25FromDefaultTemplatePathWithAbsentD4WaterDir) {
  ScopedTempDir tmp("yaze_d4_derive_default_path");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated";
  // Pre-create <output> without <output>/d4_water to exercise directory
  // creation before artifact ROM alias validation on a fresh clone.
  std::filesystem::create_directories(output);
  ASSERT_FALSE(std::filesystem::exists(output / "d4_water"));

  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  const auto saved_room25 = BuildD4LowStream(/*with_extra_decor=*/true);
  const auto expected_high = BuildD4HighStream(/*with_extra_decor=*/true);
  PopulateD4ProjectRoot(root, low_template, high_template);

  Rom rom;
  BuildD4SyntheticRom(rom, saved_room25);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--root=" + root.string(), "--output=" + output.string(),
       SelectedPairSha256Arg(low_template, high_template), "--format=json"},
      &rom, &out);
  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_TRUE(std::filesystem::is_directory(output / "d4_water"));

  const auto parsed = json::parse(out);
  EXPECT_TRUE(parsed.at("enabled").get<bool>());
  EXPECT_FALSE(parsed.at("dry_run").get<bool>());
  EXPECT_FALSE(parsed.contains("manifest"));
  EXPECT_EQ(parsed.at("selected_pair_sha256").get<std::string>(),
            SelectedPairSha256Pair(low_template, high_template));
  EXPECT_TRUE(parsed.at("selected_pair_sha256_override").get<bool>());
  EXPECT_EQ(parsed.at("files").get<int>(), 5);

  const std::string low_bytes = ReadFileText(output / "d4_water/25-low.bin");
  const std::string high_bytes = ReadFileText(output / "d4_water/25-high.bin");
  const std::string low_col =
      ReadFileText(output / "d4_water/25-low-collision.bin");
  const std::string high_col =
      ReadFileText(output / "d4_water/25-high-collision.bin");
  const std::string asm_text =
      ReadFileText(output / "water_gate_runtime_tables.asm");
  EXPECT_EQ(std::vector<uint8_t>(low_bytes.begin(), low_bytes.end()),
            saved_room25);
  EXPECT_EQ(std::vector<uint8_t>(high_bytes.begin(), high_bytes.end()),
            expected_high);
  EXPECT_EQ(low_col, std::string("\xFF\xFF", 2));
  EXPECT_EQ(high_col, std::string("\xFF\xFF", 2));
  EXPECT_EQ(parsed.at("generated_sha256").at("d4_water/25-low.bin"),
            core::ComputeSourceArtifactSha256(low_bytes));
  EXPECT_EQ(parsed.at("generated_sha256").at("d4_water/25-high.bin"),
            core::ComputeSourceArtifactSha256(high_bytes));
  EXPECT_EQ(parsed.at("generated_sha256").at("water_gate_runtime_tables.asm"),
            core::ComputeSourceArtifactSha256(asm_text));
}

TEST(DungeonRoomStatesDeriveTest, AcceptsSameLineOpenBraceInD4WaterControlAsm) {
  ScopedTempDir tmp("yaze_d4_derive_same_line_brace");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated_not_created";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  PopulateD4ProjectRoot(root, low_template, high_template);

  WriteFileText(
      root / "Dungeons/d4_water_control.asm",
      "D4Water_ApplyCollision: {\n"
      "  .pointer\n"
      "  STA.b $08\n"
      "  SEP #$20\n"
      "  LDA.b #$50 : STA.b $0A\n"
      "  REP #$20\n"
      "  LDY.w #$0000\n"
      "  LDA.b [$08],Y : CMP.w #$FFFF : BEQ .done\n"
      "  TAX\n"
      "  LDY.w #$0003\n"
      "  NOP\n"
      "  .next\n  .done\n  RTL\n}\n"
      "D4Water25Low: incbin \"Dungeons/generated/d4_water/25-low.bin\"\n"
      "D4Water25High: incbin \"Dungeons/generated/d4_water/25-high.bin\"\n"
      "D4Water25LowCollision: incbin "
      "\"Dungeons/generated/d4_water/25-low-collision.bin\"\n"
      "D4Water25HighCollision: incbin "
      "\"Dungeons/generated/d4_water/25-high-collision.bin\"\n");

  Rom rom;
  BuildD4SyntheticRom(rom, low_template);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--root=" + root.string(), "--output=" + output.string(),
                   SelectedPairSha256Arg(low_template, high_template),
                   "--dry-run", "--format=json"},
                  &rom, &out);
  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_FALSE(std::filesystem::exists(output));
}

TEST(DungeonRoomStatesDeriveTest,
     UnchangedProjectProducesIdenticalBytesAndSkipsRewrite) {
  ScopedTempDir tmp("yaze_d4_derive_control");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  PopulateD4ProjectRoot(root, low_template, high_template);

  Rom rom;
  BuildD4SyntheticRom(rom, low_template);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  const std::vector<std::string> args = {
      "--root=" + root.string(),
      "--output=" + output.string(),
      "--room-states=" + (root / "Dungeons/room_states.json").string(),
      "--state-root=" + root.string(),
      SelectedPairSha256Arg(low_template, high_template),
      "--format=json"};
  std::string out1;
  ASSERT_TRUE(handler.Run(args, &rom, &out1).ok());

  const auto asm_path = output / "water_gate_runtime_tables.asm";
  const auto backdated =
      std::filesystem::last_write_time(asm_path) - std::chrono::seconds(120);
  std::filesystem::last_write_time(asm_path, backdated);
  const std::string before_asm = ReadFileText(asm_path);

  std::string out2;
  ASSERT_TRUE(handler.Run(args, &rom, &out2).ok());
  EXPECT_EQ(ReadFileText(asm_path), before_asm);
  EXPECT_EQ(std::filesystem::last_write_time(asm_path), backdated);
  EXPECT_EQ(json::parse(out1).at("generated_sha256"),
            json::parse(out2).at("generated_sha256"));
}

TEST(DungeonRoomStatesDeriveTest, DryRunValidatesAndWritesNoFiles) {
  ScopedTempDir tmp("yaze_d4_derive_dryrun");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated_not_created";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  PopulateD4ProjectRoot(root, low_template, high_template);

  Rom rom;
  BuildD4SyntheticRom(rom, low_template);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--root=" + root.string(), "--output=" + output.string(),
       "--room-states=" + (root / "Dungeons/room_states.json").string(),
       "--state-root=" + root.string(),
       SelectedPairSha256Arg(low_template, high_template), "--dry-run",
       "--format=json"},
      &rom, &out);
  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_FALSE(std::filesystem::exists(output));
  const auto parsed = json::parse(out);
  EXPECT_TRUE(parsed.at("dry_run").get<bool>());
  EXPECT_EQ(parsed.at("files").get<int>(), 5);
}

TEST(DungeonRoomStatesDeriveTest,
     RefusesMissingEmptyTableGuardInD4WaterControlAsm) {
  ScopedTempDir tmp("yaze_d4_derive_no_guard");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  PopulateD4ProjectRoot(root, low_template, high_template,
                        /*include_empty_table_guard=*/false);

  Rom rom;
  BuildD4SyntheticRom(rom, low_template);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--root=" + root.string(), "--output=" + output.string(),
       SelectedPairSha256Arg(low_template, high_template), "--format=json"},
      &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(status.message(), HasSubstr("empty-table loader admission"));
  EXPECT_FALSE(std::filesystem::exists(output));
}

TEST(DungeonRoomStatesDeriveTest, RefusesNonF5CustomCollisionInRoom25) {
  ScopedTempDir tmp("yaze_d4_derive_bad_col");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  PopulateD4ProjectRoot(root, low_template, high_template);

  Rom rom;
  BuildD4SyntheticRom(rom, low_template, /*room25_custom_collision_tile=*/0x08);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--root=" + root.string(), "--output=" + output.string(),
       "--room-states=" + (root / "Dungeons/room_states.json").string(),
       "--state-root=" + root.string(),
       SelectedPairSha256Arg(low_template, high_template), "--format=json"},
      &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(status.message(),
              HasSubstr("unqualified physical custom collision"));
  EXPECT_FALSE(std::filesystem::exists(output));
}

TEST(DungeonRoomStatesDeriveTest, RefusesStateFamilyMutationInSavedRoom25) {
  ScopedTempDir tmp("yaze_d4_derive_wet_saved");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  PopulateD4ProjectRoot(root, low_template, high_template);

  // Mutate saved Room 0x25 by injecting a wet-state 0x133 object in layer 0.
  std::vector<uint8_t> mutated = low_template;
  mutated.resize(mutated.size() - 6);
  AppendType2(mutated, 0x133, 20, 20);
  mutated.insert(mutated.end(), {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF});

  Rom rom;
  BuildD4SyntheticRom(rom, mutated);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--root=" + root.string(), "--output=" + output.string(),
       "--room-states=" + (root / "Dungeons/room_states.json").string(),
       "--state-root=" + root.string(),
       SelectedPairSha256Arg(low_template, high_template), "--format=json"},
      &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(status.message(), HasSubstr("wet-state objects"));
  EXPECT_FALSE(std::filesystem::exists(output));
}

TEST(DungeonRoomStatesDeriveTest, RefusesUnpinnedTemplateShaWithoutManifest) {
  ScopedTempDir tmp("yaze_d4_derive_unpinned");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  PopulateD4ProjectRoot(root, low_template, high_template);

  Rom rom;
  BuildD4SyntheticRom(rom, low_template);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status =
      handler.Run({"--root=" + root.string(), "--output=" + output.string(),
                   "--format=json"},
                  &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(status.message(),
              HasSubstr("unqualified Room25 state transformation"));
  EXPECT_FALSE(std::filesystem::exists(output));
}

TEST(DungeonRoomStatesDeriveTest, RefusesUnpinnedTemplateShaWithManifest) {
  ScopedTempDir tmp("yaze_d4_derive_unpinned_manifest");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  PopulateD4ProjectRoot(root, low_template, high_template);

  Rom rom;
  BuildD4SyntheticRom(rom, low_template);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--root=" + root.string(), "--output=" + output.string(),
       "--room-states=" + (root / "Dungeons/room_states.json").string(),
       "--state-root=" + root.string(), "--format=json"},
      &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(status.message(),
              HasSubstr("unqualified Room25 state transformation"));
  EXPECT_FALSE(std::filesystem::exists(output));

  const auto bad_override =
      handler.Run({"--root=" + root.string(), "--output=" + output.string(),
                   "--selected-pair-sha256=not-a-sha256", "--format=json"},
                  &rom, &out);
  EXPECT_FALSE(bad_override.ok());
  EXPECT_THAT(bad_override.message(), HasSubstr("--selected-pair-sha256"));
  EXPECT_FALSE(std::filesystem::exists(output));
}

TEST(DungeonRoomStatesDeriveTest,
     RefusesManifestPointingRoom25UnderDungeonsGenerated) {
  ScopedTempDir tmp("yaze_d4_derive_generated_manifest");
  const auto root = tmp.path / "project";
  const auto output = tmp.path / "generated_out";
  const auto low_template = BuildD4LowStream(/*with_extra_decor=*/false);
  const auto high_template = BuildD4HighStream(/*with_extra_decor=*/false);
  PopulateD4ProjectRoot(root, low_template, high_template);

  WriteFileBytes(root / "Dungeons/generated/d4_water/25-low.bin", low_template);
  WriteFileBytes(root / "Dungeons/generated/d4_water/25-high.bin",
                 high_template);
  const std::string bad_manifest = R"({
  "version": 1,
  "rooms": [
    {
      "room_id": "0x25",
      "label": "D4 Water Hub",
      "states": [
        {
          "name": "low",
          "when": [{"address": "0x7EF411", "mask": "0x04", "set": false}],
          "objects": {"file": "Dungeons/generated/d4_water/25-low.bin"},
          "collision": {"file": "Data/Rooms/d4_water/25-empty-collision.bin"}
        },
        {
          "name": "high",
          "when": [{"address": "0x7EF411", "mask": "0x04", "set": true}],
          "objects": {"file": "Dungeons/generated/d4_water/25-high.bin"},
          "collision": {"file": "Data/Rooms/d4_water/25-empty-collision.bin"}
        }
      ]
    }
  ]
})";
  const auto bad_manifest_path = root / "Dungeons/room_states_generated.json";
  WriteFileText(bad_manifest_path, bad_manifest);

  Rom rom;
  BuildD4SyntheticRom(rom, low_template);

  handlers::DungeonRoomStatesDeriveCommandHandler handler;
  std::string out;
  const auto status = handler.Run(
      {"--root=" + root.string(), "--output=" + output.string(),
       "--room-states=" + bad_manifest_path.string(),
       "--state-root=" + root.string(),
       SelectedPairSha256Arg(low_template, high_template), "--format=json"},
      &rom, &out);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(status.message(), HasSubstr("Dungeons/generated/"));
  EXPECT_FALSE(std::filesystem::exists(output));
}

}  // namespace
}  // namespace yaze::cli
