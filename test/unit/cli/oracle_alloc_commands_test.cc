#include "cli/handlers/game/oracle_alloc_commands.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "cli/service/command_registry.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_tables_descriptor.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "test_utils/expanded_entrance_fixture.h"
#include "unit/zelda3/dungeon/room_census_test_rom.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::cli::handlers {
namespace {

void Put16(std::vector<uint8_t>* rom, size_t pc, uint16_t val) {
  (*rom)[pc + 0] = static_cast<uint8_t>(val & 0xFFu);
  (*rom)[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
}

void Put24(std::vector<uint8_t>* rom, size_t pc, uint32_t val) {
  (*rom)[pc + 0] = static_cast<uint8_t>(val & 0xFFu);
  (*rom)[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
  (*rom)[pc + 2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
}

void Put32(std::vector<uint8_t>* rom, size_t pc, uint32_t val) {
  (*rom)[pc + 0] = static_cast<uint8_t>(val & 0xFFu);
  (*rom)[pc + 1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
  (*rom)[pc + 2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
  (*rom)[pc + 3] = static_cast<uint8_t>((val >> 24) & 0xFFu);
}

void SeedTerminatedVanillaRoomStreams(std::vector<uint8_t>* rom,
                                      int room_count) {
  auto base = zelda3::test::BuildRoomCensusTestRom();
  if (rom->size() < base.size()) {
    rom->resize(base.size(), 0x00);
  }
  std::copy(base.begin(), base.end(), rom->begin());
  if (room_count > zelda3::kLegacyDungeonRoomCount) {
    constexpr uint32_t kExtSprSnes = 0x0009EABC;
    constexpr uint32_t kExtMsgSnes = 0x000FFEA0;
    const uint32_t header_table_pc =
        SnesToPc(zelda3::test::kTestHeaderTableSnes);
    const uint32_t ext_spr_pc = SnesToPc(kExtSprSnes);
    const uint16_t empty_sprite_ptr =
        static_cast<uint16_t>(PcToSnes(zelda3::kSpritesData) & 0xFFFFu);
    const uint32_t empty_obj_snes = PcToSnes(zelda3::test::kTestObjectDataPc);
    for (int room = zelda3::kLegacyDungeonRoomCount; room < room_count;
         ++room) {
      Put24(rom, zelda3::test::kTestObjectPointerTablePc + room * 3,
            empty_obj_snes);
      Put16(rom, header_table_pc + room * 2, zelda3::test::kTestDefaultHeader);
      const int extra_idx = room - zelda3::kLegacyDungeonRoomCount;
      Put16(rom, ext_spr_pc + extra_idx * 2, empty_sprite_ptr);
      Put16(rom, SnesToPc(kExtMsgSnes) + extra_idx * 2, 0x0000);
    }
  }
}

std::vector<uint8_t> BuildLegacyTestRom() {
  std::vector<uint8_t> rom(0x200000, 0);
  SeedTerminatedVanillaRoomStreams(&rom, 296);
  rom[zelda3::kOverworldEntranceExpandedFlagPos] = 0xB8;
  Put24(&rom, zelda3::kChestsDataPointer1, 0x01F672);
  Put16(&rom, zelda3::kChestsLengthPointer, 10 * 3);

  // Mark exits 0..9 active, 10..78 deleted.
  for (int i = 0; i < zelda3::kNumOverworldExits; ++i) {
    const uint16_t coord = i < 10 ? 0x0100 : 0xFFFF;
    Put16(&rom, zelda3::OWExitYPlayer + i * 2, coord);
    Put16(&rom, zelda3::OWExitXPlayer + i * 2, coord);
  }
  // Mark OW entrances 0..19 active, 20..128 deleted.
  for (int i = 0; i < zelda3::kNumOverworldEntrances; ++i) {
    Put16(&rom, zelda3::kOverworldEntrancePos + i * 2,
          i < 20 ? 0x0100 : 0xFFFF);
  }
  // Mark holes 0..4 active, 5..18 deleted.
  for (int i = 0; i < zelda3::kNumOverworldHoles; ++i) {
    Put16(&rom, zelda3::kOverworldHolePos + i * 2, i < 5 ? 0x0200 : 0xFFFF);
  }
  // Mark dungeon entrances 0..0x10 used via non-zero room word.
  for (int i = 0; i <= 0x10; ++i) {
    Put16(
        &rom,
        zelda3::kLegacyEntranceLayout.address(zelda3::EntranceField::kRoom, i),
        0x0002);
  }
  return rom;
}

std::vector<uint8_t> BuildStageAExpandedTestRom() {
  std::vector<uint8_t> rom(0x400000, 0);
  SeedTerminatedVanillaRoomStreams(&rom, 320);

  // Extended sprite & message tables for 24 extra rooms (320 total) at $09/$0F
  constexpr uint32_t kExtSprSnes = 0x0009EABC;
  constexpr uint32_t kExtMsgSnes = 0x000FFEA0;
  yaze::test::InstallExpandedEntranceLoader(rom);
  yaze::test::InstallExpandedRoomMetadata(rom, /*room_count=*/320, kExtSprSnes,
                                          kExtMsgSnes, /*ext_ent_count=*/255);

  const uint32_t exits_snes = rom::kExpandedTablesHeaderSnes + 0x0040u;
  const uint32_t holes_snes = rom::kExpandedTablesHeaderSnes + 0x1740u;
  const uint32_t chests_snes = rom::kExpandedTablesHeaderSnes + 0x1880u;

  const size_t base = rom::kExpandedTablesHeaderPc;
  rom[base + 0x00] = 'O';
  rom[base + 0x01] = 'O';
  rom[base + 0x02] = 'S';
  rom[base + 0x03] = 'X';
  Put16(&rom, base + 0x04, rom::kExpandedTablesSupportedVersion);
  Put16(&rom, base + 0x06, rom::kExpandedTablesSupportedFlagsMask);
  Put16(&rom, base + 0x08, rom::kExpandedExitCapacity);
  Put16(&rom, base + 0x0A, rom::kExpandedOwEntranceCapacity);
  Put16(&rom, base + 0x0C, rom::kExpandedHoleCapacity);
  Put16(&rom, base + 0x0E, rom::kExpandedChestCapacity);
  rom[base + 0x10] = rom::kExpandedDungeonIdCapacity;
  rom[base + 0x11] = rom::kExpandedOwEntranceBaseCount;
  Put16(&rom, base + 0x12, rom::kExpandedOwEntranceMinExtPlaneBytes);
  Put32(&rom, base + 0x14, exits_snes);
  Put32(&rom, base + 0x18, 0x001BB96Fu);
  Put32(&rom, base + 0x1C, 0x005E8000u);
  Put32(&rom, base + 0x20, holes_snes);
  Put32(&rom, base + 0x24, chests_snes);
  Put16(&rom, base + 0x30, 0x0140);
  Put16(&rom, base + 0x32, 0x0008);

  // Fill exits $00..$4E, leave $4F..$FF deleted.
  const uint32_t exits_pc = SnesToPc(exits_snes);
  for (int i = 0; i < 256; ++i) {
    const bool deleted = i >= 0x4F;
    Put16(&rom, exits_pc + i * 2, deleted ? 0xFFFF : 0x0011);
    Put16(&rom, exits_pc + 9 * 256 + i * 2, deleted ? 0xFFFF : 0x0100);
    Put16(&rom, exits_pc + 11 * 256 + i * 2, deleted ? 0xFFFF : 0x0100);
  }

  // Fill OW entrances 0..129 active, 130..255 deleted.
  const uint32_t base_pc = SnesToPc(0x001BB96Fu);
  for (int i = 0; i < 129; ++i) {
    Put16(&rom, base_pc + 2 * 129 + i * 2, 0x0120);
    rom[base_pc + 4 * 129 + i] = 0x02;
  }
  const uint32_t ext_pc = SnesToPc(0x005E8000u);
  for (int i = 0; i <= 127; ++i) {
    const bool active = (i == 0);  // Unified row 129 active.
    Put16(&rom, ext_pc + i * 2, active ? 0x0005 : 0xFFFF);
    Put16(&rom, ext_pc + 256 + i * 2, active ? 0x0120 : 0xFFFF);
    rom[ext_pc + 512 + i] = active ? 0x03 : 0xFF;
  }

  // Fill holes 0..18 active, 19..63 deleted.
  const uint32_t holes_pc = SnesToPc(holes_snes);
  for (int i = 0; i < 64; ++i) {
    const bool deleted = i >= 19;
    Put16(&rom, holes_pc + i * 2, deleted ? 0xFFFF : 0x0200);
    Put16(&rom, holes_pc + 2 * 64 + i * 2, deleted ? 0xFFFF : 0x0001);
    rom[holes_pc + 4 * 64 + i] = deleted ? 0xFF : 0x04;
  }

  // Fill dungeon entrances 0x00..0x84 with room=0x0003, leaving 0x85..0xFE free
  // (including ZScream legacy spillover bytes at 0x85..0x86 matching legacy).
  for (int i = 0; i < 0x85; ++i) {
    Put16(&rom,
          zelda3::kExpandedEntranceLayout.address(zelda3::EntranceField::kRoom,
                                                  i),
          0x0003);
  }
  for (int id : {0x85, 0x86}) {
    Put16(
        &rom,
        zelda3::kLegacyEntranceLayout.address(zelda3::EntranceField::kRoom, id),
        0x2121);
    Put16(&rom,
          zelda3::kLegacyEntranceLayout.address(
              zelda3::EntranceField::kYPosition, id),
          0x0187);
    Put16(&rom,
          zelda3::kLegacyEntranceLayout.address(
              zelda3::EntranceField::kXPosition, id),
          0x017F);
    rom[zelda3::kLegacyEntranceLayout.address(zelda3::EntranceField::kDungeon,
                                              id)] = 0x01;
    Put16(&rom,
          zelda3::kExpandedEntranceLayout.address(zelda3::EntranceField::kRoom,
                                                  id),
          0x2121);
    Put16(&rom,
          zelda3::kExpandedEntranceLayout.address(
              zelda3::EntranceField::kYPosition, id),
          0x0187);
    Put16(&rom,
          zelda3::kExpandedEntranceLayout.address(
              zelda3::EntranceField::kXPosition, id),
          0x017F);
    rom[zelda3::kExpandedEntranceLayout.address(zelda3::EntranceField::kDungeon,
                                                id)] = 0x01;
  }

  // Set 170 packed chest records at $68:B880 (> 168!).
  Put24(&rom, zelda3::kChestsDataPointer1, chests_snes);
  Put16(&rom, zelda3::kChestsLengthPointer, 170 * 3);
  return rom;
}

TEST(OracleAllocCommandsTest, LegacyRomStatusAndDeterministicNext) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildLegacyTestRom()).ok());

  OracleAllocStatusCommandHandler status_handler;
  std::string out;
  ASSERT_TRUE(status_handler.Run({"--json"}, &rom, &out).ok()) << out;
  const auto j = nlohmann::json::parse(out, nullptr, false);
  ASSERT_FALSE(j.is_discarded()) << out;

  EXPECT_FALSE(j["layout"]["oosr_present"].get<bool>());
  EXPECT_FALSE(j["layout"]["oosx_present"].get<bool>());
  EXPECT_EQ(j["layout"]["room_count"], 296);
  EXPECT_EQ(j["slots"]["exit"]["capacity"], 79);
  EXPECT_EQ(j["slots"]["exit"]["next_id"], 10);
  EXPECT_EQ(j["slots"]["ow-entrance"]["capacity"], 129);
  EXPECT_EQ(j["slots"]["ow-entrance"]["next_id"], 20);
  EXPECT_EQ(j["slots"]["hole"]["capacity"], 19);
  EXPECT_EQ(j["slots"]["hole"]["next_id"], 5);
  EXPECT_EQ(j["slots"]["chest"]["capacity"], 168);
  EXPECT_EQ(j["slots"]["chest"]["next_id"], 10);
  EXPECT_EQ(j["slots"]["dungeon-entrance"]["capacity"], 133);
  EXPECT_EQ(j["slots"]["dungeon-entrance"]["next_id"], 0x11);
  EXPECT_EQ(j["slots"]["dungeon-id"]["capacity"], 14);

  OracleAllocNextCommandHandler next_handler;
  out.clear();
  ASSERT_TRUE(next_handler.Run({"--kind=exit", "--json"}, &rom, &out).ok());
  const auto exit_j = nlohmann::json::parse(out);
  EXPECT_EQ(exit_j["next_id"], 10);
  EXPECT_EQ(exit_j["next_id_hex"], "0x0A");
}

TEST(OracleAllocCommandsTest, ExpandedOosrAndOosxStageAStatusAndNext) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildStageAExpandedTestRom()).ok());

  OracleAllocStatusCommandHandler status_handler;
  std::string out;
  ASSERT_TRUE(status_handler.Run({"--json"}, &rom, &out).ok()) << out;
  const auto j = nlohmann::json::parse(out, nullptr, false);
  ASSERT_FALSE(j.is_discarded()) << out;

  EXPECT_TRUE(j["layout"]["oosr_present"].get<bool>());
  EXPECT_TRUE(j["layout"]["oosx_present"].get<bool>());
  EXPECT_EQ(j["layout"]["oosx_flags"], "0x001F");
  EXPECT_EQ(j["layout"]["room_count"], 320);
  EXPECT_EQ(j["layout"]["regular_entrance_count"], 255);

  EXPECT_EQ(j["slots"]["room"]["capacity"], 320);
  EXPECT_EQ(j["slots"]["room"]["next_id"], 0x128);
  EXPECT_EQ(j["slots"]["dungeon-entrance"]["capacity"], 255);
  EXPECT_TRUE(j["slots"]["dungeon-entrance"]["blocked"].get<bool>());
  EXPECT_TRUE(j["slots"]["dungeon-entrance"]["next_id"].is_null());
  EXPECT_EQ(j["slots"]["ow-entrance"]["capacity"], 256);
  EXPECT_EQ(j["slots"]["ow-entrance"]["used"], 130);
  EXPECT_EQ(j["slots"]["ow-entrance"]["next_id"], 130);
  // Control: a sealed OOSX header stops the ASM slot init, so no reservation.
  EXPECT_FALSE(j["slots"]["ow-entrance"].contains("reserved_ids"));
  EXPECT_EQ(j["slots"]["exit"]["capacity"], 256);
  EXPECT_EQ(j["slots"]["exit"]["source"], "OOSX $68:A040");
  EXPECT_EQ(j["slots"]["exit"]["next_id"], 0x4F);
  EXPECT_EQ(j["slots"]["hole"]["capacity"], 64);
  EXPECT_EQ(j["slots"]["hole"]["source"], "OOSX $68:B740");
  EXPECT_EQ(j["slots"]["hole"]["next_id"], 19);
  EXPECT_EQ(j["slots"]["chest"]["capacity"], 512);
  EXPECT_EQ(j["slots"]["chest"]["source"], "OOSX $68:B880");
  EXPECT_EQ(j["slots"]["chest"]["used"], 170);
  EXPECT_EQ(j["slots"]["chest"]["next_id"], 170);
  EXPECT_EQ(j["slots"]["dungeon-id"]["capacity"], 16);

  OracleAllocNextCommandHandler next_handler;
  for (const auto& [kind, expected_id, expected_region] :
       std::vector<std::tuple<std::string, int, std::string>>{
           {"room", 0x128, "oosr-tail"},
           {"ow-entrance", 130, "oosx-ext"},
           {"exit", 0x4F, "oosx-exits"},
           {"hole", 19, "oosx-holes"},
           {"chest", 170, "oosx-chests"},
       }) {
    out.clear();
    ASSERT_TRUE(next_handler.Run({"--kind=" + kind, "--json"}, &rom, &out).ok())
        << kind;
    const auto alloc_j = nlohmann::json::parse(out);
    EXPECT_EQ(alloc_j["next_id"], expected_id) << kind;
    EXPECT_EQ(alloc_j["region"], expected_region) << kind;
  }

  // Batch count allocation for dense chest table returns consecutive IDs.
  out.clear();
  ASSERT_TRUE(
      next_handler.Run({"--kind=chest", "--count=3", "--json"}, &rom, &out)
          .ok());
  const auto chest_batch = nlohmann::json::parse(out);
  ASSERT_EQ(chest_batch["allocated"].size(), 3u);
  EXPECT_EQ(chest_batch["allocated"][0]["id"], 170);
  EXPECT_EQ(chest_batch["allocated"][1]["id"], 171);
  EXPECT_EQ(chest_batch["allocated"][2]["id"], 172);
}

TEST(OracleAllocCommandsTest, FailClosedExhaustedInvalidAndMergedErrors) {
  auto bytes = BuildStageAExpandedTestRom();
  // Fill all 512 chest slots -> chest allocation returns ResourceExhausted.
  Put16(&bytes, zelda3::kChestsLengthPointer, 512 * 3);
  Rom full_rom;
  ASSERT_TRUE(full_rom.LoadFromData(bytes).ok());

  OracleAllocNextCommandHandler next_handler;
  std::string out;
  EXPECT_EQ(
      next_handler.Run({"--kind=chest", "--json"}, &full_rom, &out).code(),
      absl::StatusCode::kResourceExhausted);
  EXPECT_EQ(
      next_handler.Run({"--kind=bogus", "--json"}, &full_rom, &out).code(),
      absl::StatusCode::kInvalidArgument);

  // Malformed OOSX fails closed in status & next.
  bytes[rom::kExpandedTablesHeaderPc + 0x07] = 0x80;  // unsupported flag bit
  Rom corrupt_rom;
  ASSERT_TRUE(corrupt_rom.LoadFromData(bytes).ok());
  OracleAllocStatusCommandHandler status_handler;
  EXPECT_EQ(status_handler.Run({"--json"}, &corrupt_rom, &out).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(
      next_handler.Run({"--kind=exit", "--json"}, &corrupt_rom, &out).code(),
      absl::StatusCode::kFailedPrecondition);

  // Non-OOSX ZScream combined holes layout blocks independent --kind=hole.
  auto zscream_bytes = BuildLegacyTestRom();
  zscream_bytes[zelda3::OverworldCustomASMHasBeenApplied] = 0x03;
  zscream_bytes[zelda3::kOverworldEntranceExpandedFlagPos] = 0x00;
  Rom zscream_rom;
  ASSERT_TRUE(zscream_rom.LoadFromData(zscream_bytes).ok());
  EXPECT_EQ(
      next_handler.Run({"--kind=hole", "--json"}, &zscream_rom, &out).code(),
      absl::StatusCode::kFailedPrecondition);
}

TEST(OracleAllocCommandsTest, RegisteredInOracleCategoryAndTextFormat) {
  auto& registry = CommandRegistry::Instance();
  const auto commands = registry.GetCommandsInCategory("oracle");
  EXPECT_NE(std::find(commands.begin(), commands.end(), "oracle-alloc-status"),
            commands.end());
  EXPECT_NE(std::find(commands.begin(), commands.end(), "oracle-alloc-next"),
            commands.end());

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildLegacyTestRom()).ok());
  OracleAllocStatusCommandHandler status_handler;
  std::string out;
  ASSERT_TRUE(status_handler.Run({"--format=text"}, &rom, &out).ok());
  EXPECT_NE(out.find("ow-entrance"), std::string::npos);
  EXPECT_NE(out.find("chest"), std::string::npos);
}

TEST(OracleAllocCommandsTest,
     PreOosxOverflowEntrancesReport256CapacityWithoutMergingHoles) {
  auto bytes = BuildLegacyTestRom();
  bytes.resize(0x400000, 0);
  // Fill all 129 base rows and populate pre-OOSX Bank $5E overflow slots 0..5.
  for (int i = 0; i < zelda3::kNumOverworldEntrances; ++i) {
    Put16(&bytes, zelda3::kOverworldEntranceMap + i * 2, 0x0000);
    Put16(&bytes, zelda3::kOverworldEntrancePos + i * 2, 0x0100);
    bytes[zelda3::kOverworldEntranceEntranceId + i] =
        static_cast<uint8_t>(i & 0x7F);
  }
  const size_t ext_pc = rom::kPreOosxOwEntranceExtPc;
  std::fill(
      bytes.begin() + ext_pc,
      bytes.begin() + ext_pc + 3u * rom::kExpandedOwEntranceMinExtPlaneBytes,
      0xFF);
  struct SeedRow {
    uint16_t screen;
    uint16_t pos;
    uint8_t ent_id;
  };
  const std::vector<SeedRow> rows = {
      {0x0063, 0x035C, 0x33}, {0x0063, 0x0360, 0x33}, {0x0063, 0x0362, 0x33},
      {0x0018, 0x10BC, 0x87}, {0x0090, 0x031E, 0x88}, {0x00A0, 0x08CE, 0x47},
  };
  for (size_t s = 0; s < rows.size(); ++s) {
    Put16(&bytes, ext_pc + s * 2u, rows[s].screen);
    Put16(&bytes, ext_pc + rom::kExpandedOwEntranceMinExtPlaneBytes + s * 2u,
          rows[s].pos);
    bytes[ext_pc + 2u * rom::kExpandedOwEntranceMinExtPlaneBytes + s] =
        rows[s].ent_id;
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  OracleAllocStatusCommandHandler status_handler;
  std::string out;
  ASSERT_TRUE(status_handler.Run({"--json"}, &rom, &out).ok()) << out;
  const auto j = nlohmann::json::parse(out, nullptr, false);
  ASSERT_FALSE(j.is_discarded()) << out;
  EXPECT_FALSE(j["layout"]["oosx_present"].get<bool>());
  EXPECT_FALSE(j["layout"]["holes_merged_with_entrances"].get<bool>());
  EXPECT_EQ(j["slots"]["ow-entrance"]["capacity"], 256);
  EXPECT_EQ(j["slots"]["ow-entrance"]["used"], 135);
  // Rows 135-137 (overflow slots 6/7/8) are reserved by the Oracle build:
  // Loomi Ent $89 margin, and the conditional Ent $8A / $8B init in
  // Overworld/entrances.asm that fills slots 7/8 while they are still $FFFF.
  EXPECT_EQ(j["slots"]["ow-entrance"]["free"], 118);
  EXPECT_EQ(j["slots"]["ow-entrance"]["next_id"], 138);
  EXPECT_EQ(
      j["slots"]["ow-entrance"].value("reserved_ids", nlohmann::json::array()),
      nlohmann::json::array({135, 136, 137}));
  EXPECT_EQ(j["slots"]["ow-entrance"]["source"],
            "pre-OOSX overflow ($1B:B96F + $5E:8000)");
  EXPECT_FALSE(j["slots"]["hole"]["blocked"].get<bool>());

  OracleAllocNextCommandHandler next_handler;
  out.clear();
  ASSERT_TRUE(
      next_handler.Run({"--kind=ow-entrance", "--json"}, &rom, &out).ok());
  const auto next_j = nlohmann::json::parse(out);
  EXPECT_EQ(next_j["next_id"], 138);
  EXPECT_EQ(next_j["region"], "extended");

  // A reserved slot the base ROM already holds counts as used, not reserved:
  // the build's conditional init skips it, so nothing is hidden twice.
  Put16(&bytes, ext_pc + 7u * 2u, 0x00AD);
  Put16(&bytes, ext_pc + rom::kExpandedOwEntranceMinExtPlaneBytes + 7u * 2u,
        0x0A9E);
  bytes[ext_pc + 2u * rom::kExpandedOwEntranceMinExtPlaneBytes + 7u] = 0x8A;
  Rom seeded;
  ASSERT_TRUE(seeded.LoadFromData(bytes).ok());
  out.clear();
  ASSERT_TRUE(status_handler.Run({"--json"}, &seeded, &out).ok()) << out;
  const auto sj = nlohmann::json::parse(out);
  EXPECT_EQ(sj["slots"]["ow-entrance"]["used"], 136);
  EXPECT_EQ(sj["slots"]["ow-entrance"]["free"], 118);
  EXPECT_EQ(
      sj["slots"]["ow-entrance"].value("reserved_ids", nlohmann::json::array()),
      nlohmann::json::array({135, 137}));

  // Control: vanilla ROM without Bank $5E overflow stays at capacity 129.
  Rom vanilla;
  ASSERT_TRUE(vanilla.LoadFromData(BuildLegacyTestRom()).ok());
  out.clear();
  ASSERT_TRUE(status_handler.Run({"--json"}, &vanilla, &out).ok());
  const auto vj = nlohmann::json::parse(out);
  EXPECT_EQ(vj["slots"]["ow-entrance"]["capacity"], 129);
  EXPECT_EQ(vj["slots"]["ow-entrance"]["source"], "legacy ($1B:B96F)");
  EXPECT_FALSE(vj["slots"]["ow-entrance"].contains("reserved_ids"));
}

namespace {

class ScopedTempDir {
 public:
  explicit ScopedTempDir(const std::string& prefix) {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            (prefix + "_" + std::to_string(stamp));
    std::filesystem::remove_all(path_);
    std::filesystem::create_directories(path_);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  const std::filesystem::path& path() const { return path_; }

  void WriteFile(const std::string& rel_path,
                 const std::string& content) const {
    const auto full = path_ / rel_path;
    std::filesystem::create_directories(full.parent_path());
    std::ofstream out(full);
    ASSERT_TRUE(out.is_open()) << full.string();
    out << content;
    out.close();
    ASSERT_FALSE(out.fail()) << full.string();
  }

 private:
  std::filesystem::path path_;
};

std::vector<uint8_t> BuildEntranceGapTestRom(int fill_through_exclusive) {
  auto bytes = BuildStageAExpandedTestRom();
  // Clear seeded rows 0x85..0xFE in expanded tables and legacy spillover bytes.
  for (int id = 0x85; id < 0xFF; ++id) {
    for (const auto field :
         {zelda3::EntranceField::kRoom, zelda3::EntranceField::kYScroll,
          zelda3::EntranceField::kXScroll, zelda3::EntranceField::kYPosition,
          zelda3::EntranceField::kXPosition}) {
      Put16(&bytes, zelda3::kExpandedEntranceLayout.address(field, id), 0x0000);
      Put16(&bytes, zelda3::kLegacyEntranceLayout.address(field, id), 0x0000);
    }
    bytes[zelda3::kExpandedEntranceLayout.address(
        zelda3::EntranceField::kDungeon, id)] = 0xFF;
    bytes[zelda3::kLegacyEntranceLayout.address(zelda3::EntranceField::kDungeon,
                                                id)] = 0xFF;
  }
  for (int id = 0; id < fill_through_exclusive; ++id) {
    Put16(&bytes,
          zelda3::kExpandedEntranceLayout.address(zelda3::EntranceField::kRoom,
                                                  id),
          0x0003);
  }
  return bytes;
}

}  // namespace

TEST(OracleAllocCommandsTest,
     DungeonEntranceStatusAndNextHonorAsmAssignmentsAndReportConflicts) {
  ScopedTempDir asm_dir("oracle_alloc_asm_entrances");
  asm_dir.WriteFile("Overworld/entrances.asm", R"(
; Conditional pre-OOSX table initialization (matches Oracle layout)
!OOSX_EntNeedsInit = 0
if read4($68A000) != $58534F4F
  if read2($5E8000) == $FFFF
    !OOSX_EntNeedsInit #= 1
  endif
endif
if !OOSX_EntNeedsInit == 1
  pushpc
  org $5E8000
  Overworld_ExpandedEntranceScreens:
    dw $0063, $0063, $0063, $0018, $0090, $00A0, $FFFF, $00AD, $0083
    fillbyte $FF : fill 238
  Overworld_ExpandedEntranceTileIndex:
    dw $035C, $0360, $0362, $10BC, $031E, $08CE, $FFFF, $0A9E, $109E
    fillbyte $FF : fill 238
  Overworld_ExpandedEntranceID:
    db $33, $33, $33, $87, $88, $47, $FF, $8A, $8B
    fillbyte $FF : fill 247
  pullpc
else
  if read4($68A000) != $58534F4F && read2($5E800C) == $FFFF
    pushpc
    org $5E8206 : db $89
    pullpc
  endif
endif

; Conditional bank $0F row definitions for Ent $8A and $8B (no OOSX guard).
if read2($0F8114) == $0000 && read2($0F9E14) == $FFFF
  pushpc
  org $0F:8114 : dw $0126 ; Room ($0F:8000 + $8A*2)
  org $0F9E14 : dw $0000
  pullpc
endif
if read2($0F8116) == $0000 && read2($0F9E16) == $FFFF
  pushpc
  org $0F8000 + ($8B * 2) : dw $0147 ; Room ($0F:8000 + $8B*2)
  org $0F988B : db $26
  pullpc
endif
)");

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildEntranceGapTestRom(0x8A)).ok());

  OracleAllocStatusCommandHandler status_handler;
  OracleAllocNextCommandHandler next_handler;

  // A ROM-only census can count blank slots but cannot assign one.
  std::string baseline_out;
  ASSERT_TRUE(status_handler.Run({"--json"}, &rom, &baseline_out).ok())
      << baseline_out;
  const auto baseline_j = nlohmann::json::parse(baseline_out, nullptr, false);
  ASSERT_FALSE(baseline_j.is_discarded()) << baseline_out;
  EXPECT_FALSE(baseline_j["layout"].contains("asm_root"));
  EXPECT_TRUE(baseline_j["slots"]["dungeon-entrance"]["next_id"].is_null());
  EXPECT_TRUE(baseline_j["slots"]["dungeon-entrance"]["next_id_hex"].is_null());
  EXPECT_EQ(
      next_handler.Run({"--kind=dungeon-entrance"}, &rom, &baseline_out).code(),
      absl::StatusCode::kFailedPrecondition);
  EXPECT_FALSE(
      baseline_j["slots"]["dungeon-entrance"].contains("reserved_ids"));
  EXPECT_FALSE(baseline_j["slots"]["dungeon-entrance"].contains("conflicts"));
  EXPECT_FALSE(
      baseline_j["slots"]["dungeon-entrance"].contains("asm_assigned"));
  const int baseline_free =
      baseline_j["slots"]["dungeon-entrance"]["free"].get<int>();
  const int baseline_used =
      baseline_j["slots"]["dungeon-entrance"]["used"].get<int>();

  // With --asm-root, 0x8A and 0x8B are reserved and next shifts to 0x8C.
  // 0x89 is pre-OOSX-only, so on this sealed OOSX ROM it stays inactive.
  std::string out;
  ASSERT_TRUE(
      status_handler
          .Run({"--asm-root=" + asm_dir.path().string(), "--json"}, &rom, &out)
          .ok())
      << out;
  const auto j = nlohmann::json::parse(out, nullptr, false);
  ASSERT_FALSE(j.is_discarded()) << out;

  EXPECT_EQ(j["layout"]["asm_root"], asm_dir.path().string());
  EXPECT_EQ(j["layout"]["asm_discovery"], "explicit");
  EXPECT_EQ(j["layout"]["asm_files_scanned"], 1);

  const auto& de = j["slots"]["dungeon-entrance"];
  EXPECT_EQ(de["source"], "OOSR + $0F:8000 + ASM");
  EXPECT_EQ(de["used"], baseline_used);
  EXPECT_EQ(de["free"], baseline_free - 2);
  EXPECT_EQ(de["reserved_ids"], nlohmann::json::array({0x8A, 0x8B}));
  EXPECT_EQ(de["reserved_reason"],
            "ASM-assigned dungeon entrances (Overworld/entrances.asm)");
  EXPECT_EQ(de["next_id"], 0x8C);
  EXPECT_EQ(de["next_id_hex"], "0x8C");
  EXPECT_EQ(de["used"].get<int>() + de["free"].get<int>() +
                static_cast<int>(de["reserved_ids"].size()),
            de["capacity"].get<int>());

  ASSERT_TRUE(de.contains("asm_assigned"));
  bool saw_89 = false;
  bool saw_8a = false;
  bool saw_8b = false;
  for (const auto& item : de["asm_assigned"]) {
    const int id = item["id"].get<int>();
    if (id == 0x89) {
      saw_89 = true;
      EXPECT_FALSE(item["active"].get<bool>());
      EXPECT_TRUE(item["pre_oosx_only"].get<bool>());
    } else if (id == 0x8A) {
      saw_8a = true;
      EXPECT_TRUE(item["active"].get<bool>());
      EXPECT_EQ(item["hex"], "0x8A");
      EXPECT_EQ(item["rom_state"], "free");
      EXPECT_EQ(item["room_id"], 0x0126);
      EXPECT_EQ(item["room_id_hex"], "0x126");
      EXPECT_TRUE(item["conditional"].get<bool>());
      EXPECT_FALSE(item["pre_oosx_only"].get<bool>());
      ASSERT_FALSE(item["sources"].empty());
      EXPECT_NE(item["sources"][0].get<std::string>().find(
                    "Overworld/entrances.asm:"),
                std::string::npos);
    } else if (id == 0x8B) {
      saw_8b = true;
      EXPECT_TRUE(item["active"].get<bool>());
      EXPECT_EQ(item["hex"], "0x8B");
      EXPECT_EQ(item["rom_state"], "free");
      EXPECT_EQ(item["room_id"], 0x0147);
      EXPECT_EQ(item["room_id_hex"], "0x147");
    }
  }
  EXPECT_TRUE(saw_89);
  EXPECT_TRUE(saw_8a);
  EXPECT_TRUE(saw_8b);

  ASSERT_EQ(de["conflicts"].size(), 2u);
  EXPECT_EQ(de["conflicts"][0]["hex"], "0x8A");
  EXPECT_EQ(de["conflicts"][0]["kind"], "rom-free-asm-assigned");
  EXPECT_EQ(de["conflicts"][1]["hex"], "0x8B");
  EXPECT_EQ(de["conflicts"][1]["kind"], "rom-free-asm-assigned");

  // oracle-alloc-next shares the same ASM reservation logic.
  out.clear();
  ASSERT_TRUE(next_handler
                  .Run({"--kind=dungeon-entrance",
                        "--asm-root=" + asm_dir.path().string(), "--json"},
                       &rom, &out)
                  .ok())
      << out;
  const auto next_j = nlohmann::json::parse(out, nullptr, false);
  ASSERT_FALSE(next_j.is_discarded()) << out;
  EXPECT_EQ(next_j["next_id"], 0x8C);
  EXPECT_EQ(next_j["next_id_hex"], "0x8C");
  EXPECT_EQ(next_j["source"], "OOSR + $0F:8000 + ASM");

  // Text output surfaces ASM root, reserved IDs, and conflicts clearly.
  out.clear();
  ASSERT_TRUE(
      status_handler
          .Run({"--asm-root=" + asm_dir.path().string(), "--format=text"}, &rom,
               &out)
          .ok())
      << out;
  EXPECT_NE(out.find("ASM:"), std::string::npos);
  EXPECT_NE(out.find("0x8C"), std::string::npos);
  EXPECT_NE(out.find("Reserved dungeon-entrance: 0x8A, 0x8B"),
            std::string::npos);
  EXPECT_NE(out.find("CONFLICT dungeon-entrance 0x8A [rom-free-asm-assigned]"),
            std::string::npos);
}

TEST(
    OracleAllocCommandsTest,
    AsmScanControlsIgnoreEmptyCommentsUnrelatedHexMacrosAndMatchAutoDiscovery) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildEntranceGapTestRom(0x8A)).ok());
  OracleAllocStatusCommandHandler status_handler;

  // 1. Empty directory: zero findings cannot establish ownership.
  ScopedTempDir empty_dir("oracle_alloc_asm_empty");
  std::string out;
  ASSERT_TRUE(status_handler
                  .Run({"--asm-root=" + empty_dir.path().string(), "--json"},
                       &rom, &out)
                  .ok())
      << out;
  auto j = nlohmann::json::parse(out);
  EXPECT_EQ(j["layout"]["asm_files_scanned"], 0);
  EXPECT_TRUE(j["slots"]["dungeon-entrance"]["next_id"].is_null());
  EXPECT_FALSE(j["slots"]["dungeon-entrance"].contains("reserved_ids"));
  EXPECT_FALSE(j["slots"]["dungeon-entrance"].contains("conflicts"));

  // 2. Comments, unrelated bank writes, macro bodies, assertions, pullpc.
  ScopedTempDir noise_dir("oracle_alloc_asm_noise");
  noise_dir.WriteFile("Overworld/noise.asm", R"(
; org $0F8114 : dw $0126
; 0x8A - OW XX - Fake comment
; 0x8B - OW XX - Another comment
assert read1($0F9F00+$29) == $0F, "not a write"
if read2($0F8114) == $0000
  LDA.l $0F8114
  CMP.w #$0126
endif
macro EmitEntrance()
  org $0F8114 : dw $0126
endmacro
pushpc
org $1BC955
  dw $0126, $0147
pullpc
ValidDoorTypesExpanded_low:
  dw $00FE, $0126
org $5E8207 : db $FF
org $0F8114 : dw $0000
)");
  out.clear();
  ASSERT_TRUE(status_handler
                  .Run({"--asm-root=" + noise_dir.path().string(), "--json"},
                       &rom, &out)
                  .ok())
      << out;
  j = nlohmann::json::parse(out);
  EXPECT_EQ(j["layout"]["asm_files_scanned"], 1);
  EXPECT_TRUE(j["slots"]["dungeon-entrance"]["next_id"].is_null());
  EXPECT_FALSE(j["slots"]["dungeon-entrance"].contains("reserved_ids"));
  EXPECT_FALSE(j["slots"]["dungeon-entrance"].contains("asm_assigned"));
  EXPECT_FALSE(j["slots"]["dungeon-entrance"].contains("conflicts"));

  // 3. Invalid / missing --asm-root fails cleanly.
  EXPECT_EQ(
      status_handler
          .Run({"--asm-root=" + (empty_dir.path() / "does_not_exist").string(),
                "--json"},
               &rom, &out)
          .code(),
      absl::StatusCode::kNotFound);
  EXPECT_EQ(status_handler.Run({"--asm-root=", "--json"}, &rom, &out).code(),
            absl::StatusCode::kInvalidArgument);

  // A recognized owner plus one ambiguous write still cannot assign an ID.
  OracleAllocNextCommandHandler next_handler;
  ScopedTempDir partial("oracle_alloc_partial");
  for (const char* unresolved :
       {"org !unknown : dw $0126", "org $0F8114 : dw !room",
        "org $0F8114 : incbin \"data.bin\" : dw $0126"}) {
    partial.WriteFile("Overworld/entrances.asm",
                      std::string("org $0F8116 : dw $0147\n") + unresolved);
    out.clear();
    EXPECT_EQ(next_handler
                  .Run({"--asm-root=" + partial.path().string(),
                        "--kind=dungeon-entrance"},
                       &rom, &out)
                  .code(),
              absl::StatusCode::kFailedPrecondition)
        << unresolved;
  }

  // 4. Unconditional room mismatch emits rom-room-mismatch; conditional yield
  //    when ROM slot is already populated emits no conflict.
  auto used_bytes = BuildEntranceGapTestRom(0x8C);
  Put16(&used_bytes,
        zelda3::kExpandedEntranceLayout.address(zelda3::EntranceField::kRoom,
                                                0x8A),
        0x0130);
  Rom used_rom;
  ASSERT_TRUE(used_rom.LoadFromData(used_bytes).ok());
  ScopedTempDir mismatch_dir("oracle_alloc_asm_mismatch");
  mismatch_dir.WriteFile("Overworld/entrances.asm", R"(
if read2($0F8114) == $0000
  org $0F8114 : dw $0126
endif
org $0F8116 : dw $0199
)");
  out.clear();
  ASSERT_TRUE(status_handler
                  .Run({"--asm-root=" + mismatch_dir.path().string(), "--json"},
                       &used_rom, &out)
                  .ok())
      << out;
  j = nlohmann::json::parse(out);
  EXPECT_EQ(j["slots"]["dungeon-entrance"]["next_id"], 0x8C);
  ASSERT_EQ(j["slots"]["dungeon-entrance"]["conflicts"].size(), 1u);
  EXPECT_EQ(j["slots"]["dungeon-entrance"]["conflicts"][0]["hex"], "0x8B");
  EXPECT_EQ(j["slots"]["dungeon-entrance"]["conflicts"][0]["kind"],
            "rom-room-mismatch");

  // 5. Auto-discovery from --project folder and ROM ancestor directory.
  ScopedTempDir repo_dir("oracle_alloc_asm_repo");
  repo_dir.WriteFile("Overworld/entrances.asm", R"(
org $0F8114 : dw $0126
org $0F8116 : dw $0147
)");
  out.clear();
  ASSERT_TRUE(
      status_handler
          .Run({"--project=" + repo_dir.path().string(), "--json"}, &rom, &out)
          .ok())
      << out;
  j = nlohmann::json::parse(out);
  EXPECT_EQ(j["layout"]["asm_discovery"], "project");
  EXPECT_EQ(j["slots"]["dungeon-entrance"]["next_id"], 0x8C);

  const auto saved_rom_path = repo_dir.path() / "Roms" / "saved.sfc";
  std::filesystem::create_directories(saved_rom_path.parent_path());
  {
    auto rom_bytes = BuildEntranceGapTestRom(0x8A);
    std::ofstream rom_out(saved_rom_path, std::ios::binary);
    rom_out.write(reinterpret_cast<const char*>(rom_bytes.data()),
                  static_cast<std::streamsize>(rom_bytes.size()));
    ASSERT_FALSE(rom_out.fail());
  }
  Rom disk_rom;
  ASSERT_TRUE(disk_rom.LoadFromFile(saved_rom_path.string()).ok());
  out.clear();
  ASSERT_TRUE(status_handler.Run({"--json"}, &disk_rom, &out).ok()) << out;
  j = nlohmann::json::parse(out);
  EXPECT_EQ(j["layout"]["asm_discovery"], "rom-ancestor");
  EXPECT_EQ(j["slots"]["dungeon-entrance"]["next_id"], 0x8C);
  EXPECT_EQ(j["slots"]["dungeon-entrance"]["reserved_ids"],
            nlohmann::json::array({0x8A, 0x8B}));
}

}  // namespace
}  // namespace yaze::cli::handlers
