#include "zelda3/gfx_sheet_storage.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unique_temp_path.h"
#include "unit/zelda3/gfx_sheet_test_rom.h"
#include "util/rom_hash.h"
#include "zelda3/game_data.h"

namespace yaze::test {
namespace {

using zelda3::GfxSheetPlacement;
using zelda3::GfxSheetWritePolicy;

Rom LoadTestRom(const std::vector<uint8_t>& bytes) {
  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(bytes).ok());
  return rom;
}

GfxSheetWritePolicy PolicyWithFreeSpace() {
  GfxSheetWritePolicy policy;
  policy.allocation_regions.push_back(
      {GfxSheetTestRom::kFreeStart, GfxSheetTestRom::kFreeEnd});
  return policy;
}

// Noise does not compress, so the new stream is larger than the old one.
std::vector<uint8_t> IncompressibleSheet(uint32_t seed) {
  std::mt19937 rng(seed);
  std::vector<uint8_t> data(zelda3::kGfxSheet3bppBytes);
  for (auto& byte : data) {
    byte = static_cast<uint8_t>(rng());
  }
  return data;
}

void ExpectOtherSheetsUnchanged(
    const Rom& rom, const std::map<uint16_t, std::vector<uint8_t>>& before,
    std::initializer_list<uint16_t> changed) {
  const auto after = ReadAllGfxSheets(rom);
  ASSERT_EQ(after.size(), before.size());
  for (const auto& [sheet, data] : before) {
    if (std::find(changed.begin(), changed.end(), sheet) != changed.end()) {
      continue;
    }
    EXPECT_EQ(after.at(sheet), data) << "sheet " << sheet;
  }
}

constexpr zelda3::GfxSheetPointerTables kExpandedTestTables = {0x70000, 0x70100,
                                                               0x70200};

GfxSheetTestRom BuildExpandedSheetTestRom() {
  auto fixture = BuildGfxSheetTestRom();
  const zelda3::GfxSheetPointerTables legacy;
  // The new rows deliberately alias valid 3bpp streams. Their contents are
  // distinct from the font/UI sheets immediately before the new ID range.
  for (uint16_t sheet = 0; sheet < 256; ++sheet) {
    const uint16_t source =
        sheet < zelda3::kGfxSheetCount ? sheet : (sheet == 0xFE ? 0x21 : 0x20);
    fixture.bytes[kExpandedTestTables.bank + sheet] =
        fixture.bytes[legacy.bank + source];
    fixture.bytes[kExpandedTestTables.high + sheet] =
        fixture.bytes[legacy.high + source];
    fixture.bytes[kExpandedTestTables.low + sheet] =
        fixture.bytes[legacy.low + source];
    if (sheet >= zelda3::kGfxSheetCount) {
      fixture.sheets[sheet] = fixture.sheets.at(source);
    }
  }
  return fixture;
}

zelda3::ResolvedGfxSheetLayout ExpandedLayoutFor(const Rom& rom) {
  zelda3::ResolvedGfxSheetLayout layout;
  layout.tables = kExpandedTestTables;
  layout.physical_table_rows = 256;
  layout.usable_sheet_count = 255;
  layout.explicit_layout = true;
  layout.rom_sha1 = util::ComputeSha1Hex(rom.data(), rom.size());
  layout.rom_role = "compiled";
  layout.source_path = "Data/graphics/source_sprite_sheets.json";
  // Reader tests declare the origin. File-content verification belongs to
  // the project adapter, not this storage-only contract.
  layout.source_sha1 = std::string(40, 'a');
  return layout;
}

TEST(GfxSheetResolvedLayoutTest,
     LegacyControlKeepsExistingReadsAndWriterLimit) {
  const auto fixture = BuildGfxSheetTestRom();
  const Rom rom = LoadTestRom(fixture.bytes);
  const zelda3::ResolvedGfxSheetLayout layout;
  ASSERT_TRUE(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).ok());
  EXPECT_FALSE(layout.write_authorized());
  EXPECT_EQ(zelda3::kGfxSheetCount, 223);
  for (uint16_t sheet : {0x20, 0x71, 0x73, 0xDA, 0xDE}) {
    SCOPED_TRACE(sheet);
    const auto pc = zelda3::ReadGfxSheetPcResolved(rom, sheet, layout);
    const auto legacy_pc = zelda3::ReadGfxSheetPc(rom, sheet);
    ASSERT_TRUE(pc.ok()) << pc.status();
    ASSERT_TRUE(legacy_pc.ok()) << legacy_pc.status();
    EXPECT_EQ(*pc, *legacy_pc);
    const auto data = zelda3::ReadGfxSheetDataResolved(rom, sheet, layout);
    ASSERT_TRUE(data.ok()) << data.status();
    EXPECT_EQ(*data, fixture.sheets.at(sheet));
  }
  EXPECT_EQ(zelda3::ReadGfxSheetPcResolved(rom, 0xDF, layout).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(GfxSheetResolvedLayoutTest, ReadsNewDfAndFeAsCompressed3bpp) {
  const auto fixture = BuildExpandedSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  const auto layout = ExpandedLayoutFor(rom);
  ASSERT_TRUE(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).ok());
  EXPECT_FALSE(layout.write_authorized());
  for (uint16_t sheet : {0xDF, 0xFE}) {
    SCOPED_TRACE(sheet);
    const auto extent = zelda3::ReadGfxSheetExtentResolved(rom, sheet, layout);
    ASSERT_TRUE(extent.ok()) << extent.status();
    EXPECT_EQ(extent->kind, zelda3::GfxSheetStorageKind::kCompressed3bpp);
    EXPECT_EQ(extent->decoded_size, zelda3::kGfxSheet3bppBytes);
    const auto data = zelda3::ReadGfxSheetDataResolved(rom, sheet, layout);
    ASSERT_TRUE(data.ok()) << data.status();
    EXPECT_EQ(*data, fixture.sheets.at(sheet));
    // An explicit reader contract never expands the old writer's admission.
    EXPECT_EQ(zelda3::ReadGfxSheetPc(rom, sheet, layout.tables).status().code(),
              absl::StatusCode::kInvalidArgument);
    const auto written = zelda3::WriteGfxSheet(
        rom, sheet, fixture.sheets.at(sheet), {}, layout.tables);
    EXPECT_EQ(written.status().code(), absl::StatusCode::kInvalidArgument);
  }
  EXPECT_EQ(rom.vector(), fixture.bytes);
}

TEST(GfxSheetResolvedLayoutTest, RejectsFfSentinelAndIdsPastUsableRows) {
  const auto fixture = BuildExpandedSheetTestRom();
  const Rom rom = LoadTestRom(fixture.bytes);
  const auto layout = ExpandedLayoutFor(rom);
  for (uint16_t sheet : {0xFF, 0x100, 0xFFFF}) {
    SCOPED_TRACE(sheet);
    EXPECT_EQ(
        zelda3::ReadGfxSheetPcResolved(rom, sheet, layout).status().code(),
        absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(
        zelda3::ReadGfxSheetExtentResolved(rom, sheet, layout).status().code(),
        absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(
        zelda3::ReadGfxSheetDataResolved(rom, sheet, layout).status().code(),
        absl::StatusCode::kInvalidArgument);
  }
}

TEST(GfxSheetResolvedLayoutTest, RequiresSupportedCountsDefaultAndLoadedRom) {
  const auto fixture = BuildExpandedSheetTestRom();
  const Rom rom = LoadTestRom(fixture.bytes);
  const auto original = ExpandedLayoutFor(rom);
  for (const auto& counts : std::vector<std::pair<uint16_t, uint16_t>>{
           {0, 0}, {223, 255}, {255, 255}, {256, 256}, {256, 223}}) {
    auto layout = original;
    layout.physical_table_rows = counts.first;
    layout.usable_sheet_count = counts.second;
    EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
              absl::StatusCode::kInvalidArgument);
  }
  auto layout = original;
  layout.default_sheet_id = 0;
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(Rom{}, original).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(GfxSheetResolvedLayoutTest, ChecksFullPhysicalSpansAndDisjointTables) {
  const auto fixture = BuildExpandedSheetTestRom();
  const Rom rom = LoadTestRom(fixture.bytes);
  auto layout = ExpandedLayoutFor(rom);
  // All usable rows fit, but the physical sentinel row is truncated.
  layout.tables.low = static_cast<uint32_t>(rom.size() - 255);
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kOutOfRange);
  layout.tables.low = std::numeric_limits<uint32_t>::max();
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kOutOfRange);
  layout = ExpandedLayoutFor(rom);
  layout.tables.high = layout.tables.bank + 255;
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kInvalidArgument);
  layout.tables.high = layout.tables.bank;
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(GfxSheetResolvedLayoutTest, ExplicitLayoutsRequireCurrentRomIdentity) {
  const auto fixture = BuildExpandedSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  auto layout = ExpandedLayoutFor(rom);
  layout.explicit_layout = false;
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kFailedPrecondition);
  layout = ExpandedLayoutFor(rom);
  layout.rom_sha1.clear();
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kFailedPrecondition);
  layout = ExpandedLayoutFor(rom);
  rom.mutable_vector()[0] ^= 1;
  EXPECT_EQ(zelda3::ReadGfxSheetPcResolved(rom, 0xDF, layout).status().code(),
            absl::StatusCode::kFailedPrecondition);
  // Explicit legacy dimensions also require a matching identity.
  layout = {};
  layout.explicit_layout = true;
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kFailedPrecondition);
  layout.rom_sha1 = util::ComputeSha1Hex(rom.data(), rom.size());
  layout.rom_role = "development";
  layout.source_path = "Data/graphics/source_sprite_sheets.json";
  layout.source_sha1 = std::string(40, 'a');
  EXPECT_TRUE(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).ok());
  layout.rom_sha1[0] = layout.rom_sha1[0] == '0' ? '1' : '0';
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(GfxSheetResolvedLayoutTest, RequiresExplicitDeclaredSourceProvenance) {
  const auto fixture = BuildExpandedSheetTestRom();
  const Rom rom = LoadTestRom(fixture.bytes);
  const auto original = ExpandedLayoutFor(rom);
  auto layout = original;
  layout.rom_role = "dev";
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kInvalidArgument);
  layout = original;
  layout.source_path = "elsewhere/source_sprite_sheets.json";
  EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
            absl::StatusCode::kInvalidArgument);
  for (const auto& sha1 :
       {std::string(), std::string(39, 'a'), std::string(40, 'g')}) {
    layout = original;
    layout.source_sha1 = sha1;
    EXPECT_EQ(zelda3::ValidateResolvedGfxSheetLayout(rom, layout).code(),
              absl::StatusCode::kInvalidArgument);
  }
}

TEST(GfxSheetResolvedLayoutTest, RefusesWramBanksWithoutChangingLegacyReader) {
  auto bytes = BuildGfxSheetTestRom().bytes;
  bytes.resize(0x400000, 0);
  const zelda3::GfxSheetPointerTables tables;
  for (uint8_t bank : {0x7E, 0x7F}) {
    bytes[tables.bank + 0x20] = bank;
    bytes[tables.high + 0x20] = 0x80;
    bytes[tables.low + 0x20] = 0;
    const Rom rom = LoadTestRom(bytes);
    // The legacy API's historical acceptance is deliberately preserved.
    EXPECT_TRUE(zelda3::ReadGfxSheetPc(rom, 0x20).ok());
    EXPECT_EQ(zelda3::ReadGfxSheetPcResolved(rom, 0x20, {}).status().code(),
              absl::StatusCode::kDataLoss);
  }
}

TEST(GfxSheetResolvedLayoutTest, RejectsWrong3bppSizeAndTruncatedStreams) {
  const auto fixture = BuildGfxSheetTestRom();
  auto bytes = fixture.bytes;
  const zelda3::GfxSheetPointerTables tables;
  // A valid 2bpp-sized stream remains readable by the legacy measuring API,
  // but cannot be accepted as a resolved 3bpp sheet.
  for (uint32_t table : {tables.bank, tables.high, tables.low}) {
    bytes[table + 0x20] = bytes[table + 0x71];
  }
  Rom rom = LoadTestRom(bytes);
  const zelda3::ResolvedGfxSheetLayout legacy;
  ASSERT_TRUE(zelda3::ReadGfxSheetExtent(rom, 0x20).ok());
  EXPECT_EQ(
      zelda3::ReadGfxSheetExtentResolved(rom, 0x20, legacy).status().code(),
      absl::StatusCode::kDataLoss);
  EXPECT_EQ(zelda3::ReadGfxSheetDataResolved(rom, 0x20, legacy).status().code(),
            absl::StatusCode::kDataLoss);
  // A byte-fill command without its operand/terminator runs off the ROM.
  SetTestSheetPointer(bytes, 0x20, static_cast<uint32_t>(bytes.size() - 1),
                      /*fast_rom=*/false);
  bytes.back() = 0x20;
  const Rom truncated_rom = LoadTestRom(bytes);
  EXPECT_FALSE(
      zelda3::ReadGfxSheetExtentResolved(truncated_rom, 0x20, legacy).ok());
  EXPECT_FALSE(
      zelda3::ReadGfxSheetDataResolved(truncated_rom, 0x20, legacy).ok());
}

TEST(GfxSheetStorageTest, ClassifiesSheetKinds) {
  using zelda3::GfxSheetStorageKind;
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(0),
            GfxSheetStorageKind::kCompressed3bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(112),
            GfxSheetStorageKind::kCompressed3bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(113),
            GfxSheetStorageKind::kCompressed2bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(115), GfxSheetStorageKind::kRaw3bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(126), GfxSheetStorageKind::kRaw3bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(127),
            GfxSheetStorageKind::kCompressed3bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(217),
            GfxSheetStorageKind::kCompressed3bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(218),
            GfxSheetStorageKind::kCompressed2bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(0xDE),
            GfxSheetStorageKind::kCompressed2bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(0xDF),
            GfxSheetStorageKind::kCompressed3bpp);
  EXPECT_EQ(zelda3::GetGfxSheetStorageKind(0xFE),
            GfxSheetStorageKind::kCompressed3bpp);
}

TEST(GfxSheetStorageTest, ReadsEveryTestSheet) {
  const auto fixture = BuildGfxSheetTestRom();
  const Rom rom = LoadTestRom(fixture.bytes);
  const auto sheets = ReadAllGfxSheets(rom);
  ASSERT_EQ(sheets.size(), zelda3::kGfxSheetCount);
  for (const auto& [sheet, data] : sheets) {
    EXPECT_EQ(data, fixture.sheets.at(sheet)) << "sheet " << sheet;
  }
}

TEST(GfxSheetStorageTest, SmallerSheetIsWrittenInPlace) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  const auto before = ReadAllGfxSheets(rom);
  auto old_extent = zelda3::ReadGfxSheetExtent(rom, 0x20);
  ASSERT_TRUE(old_extent.ok());

  std::vector<uint8_t> edited(zelda3::kGfxSheet3bppBytes, 0x00);
  edited[0x40] = 0x7E;
  auto result = zelda3::WriteGfxSheet(rom, 0x20, edited, PolicyWithFreeSpace());
  ASSERT_TRUE(result.ok()) << result.status();

  EXPECT_EQ(result->placement, GfxSheetPlacement::kInPlace);
  EXPECT_EQ(result->new_pc, old_extent->pc);
  EXPECT_LE(result->new_stored_size, old_extent->stored_size);
  auto readback = zelda3::ReadGfxSheetData(rom, 0x20);
  ASSERT_TRUE(readback.ok());
  EXPECT_EQ(*readback, edited);
  ExpectOtherSheetsUnchanged(rom, before, {0x20});
  // Nothing past the old stream changed.
  for (uint32_t pc = old_extent->pc + old_extent->stored_size;
       pc < fixture.bytes.size(); ++pc) {
    ASSERT_EQ(rom.vector()[pc], fixture.bytes[pc]) << "pc " << pc;
  }
}

TEST(GfxSheetStorageTest, GrownSheetRelocatesAndUpdatesAllPointerBytes) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  const auto before = ReadAllGfxSheets(rom);
  const zelda3::GfxSheetPointerTables tables;

  for (uint16_t sheet : {0x20, 0x21}) {  // SlowROM, then FastROM pointer
    SCOPED_TRACE(sheet);
    auto old_extent = zelda3::ReadGfxSheetExtent(rom, sheet);
    ASSERT_TRUE(old_extent.ok());
    const uint8_t old_bank = rom.vector()[tables.bank + sheet];
    const auto edited = IncompressibleSheet(sheet);

    auto result =
        zelda3::WriteGfxSheet(rom, sheet, edited, PolicyWithFreeSpace());
    ASSERT_TRUE(result.ok()) << result.status();

    EXPECT_EQ(result->placement, GfxSheetPlacement::kRelocated);
    EXPECT_GT(result->new_stored_size, old_extent->stored_size);
    EXPECT_GE(result->new_pc, GfxSheetTestRom::kFreeStart);
    EXPECT_LE(result->new_pc + result->new_stored_size,
              GfxSheetTestRom::kFreeEnd);

    const uint8_t bank = rom.vector()[tables.bank + sheet];
    EXPECT_EQ(bank & 0x80, old_bank & 0x80);
    EXPECT_EQ(bank & 0x7F, result->new_pc >> 15);
    EXPECT_EQ(rom.vector()[tables.high + sheet],
              (0x80 | ((result->new_pc >> 8) & 0x7F)));
    EXPECT_EQ(rom.vector()[tables.low + sheet], result->new_pc & 0xFF);

    auto readback = zelda3::ReadGfxSheetData(rom, sheet);
    ASSERT_TRUE(readback.ok());
    EXPECT_EQ(*readback, edited);
  }

  // The second relocation did not land on the first one.
  auto first = zelda3::ReadGfxSheetExtent(rom, 0x20);
  auto second = zelda3::ReadGfxSheetExtent(rom, 0x21);
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(second.ok());
  EXPECT_GE(second->pc, first->pc + first->stored_size);
  ExpectOtherSheetsUnchanged(rom, before, {0x20, 0x21});
}

TEST(GfxSheetStorageTest, RelocatedSheetCanBeRewrittenInPlace) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  auto grown = zelda3::WriteGfxSheet(rom, 0x30, IncompressibleSheet(1),
                                     PolicyWithFreeSpace());
  ASSERT_TRUE(grown.ok()) << grown.status();
  ASSERT_EQ(grown->placement, GfxSheetPlacement::kRelocated);

  // Blank tail: the new stream is shorter than the relocated one.
  auto smaller = IncompressibleSheet(2);
  std::fill(smaller.end() - 0x100, smaller.end(), 0x00);
  auto again = zelda3::WriteGfxSheet(rom, 0x30, smaller, PolicyWithFreeSpace());
  ASSERT_TRUE(again.ok()) << again.status();
  EXPECT_EQ(again->placement, GfxSheetPlacement::kInPlace);
  EXPECT_EQ(again->new_pc, grown->new_pc);
}

TEST(GfxSheetStorageTest, RefusalsLeaveTheRomUntouched) {
  const auto fixture = BuildGfxSheetTestRom();

  struct Case {
    const char* name;
    uint16_t sheet;
    std::vector<uint8_t> data;
    GfxSheetWritePolicy policy;
    absl::StatusCode code;
  };
  GfxSheetWritePolicy reserved = PolicyWithFreeSpace();
  reserved.reserved_sheets.insert(0x7B);
  GfxSheetWritePolicy tiny;
  tiny.allocation_regions.push_back(
      {GfxSheetTestRom::kFreeStart, GfxSheetTestRom::kFreeStart + 0x40});
  GfxSheetWritePolicy protected_all = PolicyWithFreeSpace();
  protected_all.check_write = [](uint32_t, uint32_t) {
    return absl::FailedPreconditionError("protected");
  };
  GfxSheetWritePolicy past_end;
  past_end.allocation_regions.push_back(
      {GfxSheetTestRom::kFreeStart, GfxSheetTestRom::kRomSize + 0x100});

  const std::vector<Case> cases = {
      {"no free space registered", 0x20, IncompressibleSheet(3),
       GfxSheetWritePolicy{}, absl::StatusCode::kFailedPrecondition},
      {"free space too small", 0x20, IncompressibleSheet(3), tiny,
       absl::StatusCode::kResourceExhausted},
      {"reserved sheet", 0x7B,
       std::vector<uint8_t>(zelda3::kGfxSheet3bppBytes, 0), reserved,
       absl::StatusCode::kFailedPrecondition},
      {"2bpp sheet", 113, std::vector<uint8_t>(zelda3::kGfxSheet3bppBytes, 0),
       PolicyWithFreeSpace(), absl::StatusCode::kUnimplemented},
      {"wrong size", 0x20, std::vector<uint8_t>(0x800, 0),
       PolicyWithFreeSpace(), absl::StatusCode::kInvalidArgument},
      {"protected in place", 0x20,
       std::vector<uint8_t>(zelda3::kGfxSheet3bppBytes, 0), protected_all,
       absl::StatusCode::kFailedPrecondition},
      {"protected raw", 115,
       std::vector<uint8_t>(zelda3::kGfxSheet3bppBytes, 0), protected_all,
       absl::StatusCode::kFailedPrecondition},
      {"region past ROM end", 0x20, IncompressibleSheet(3), past_end,
       absl::StatusCode::kInvalidArgument},
  };
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.name);
    Rom rom = LoadTestRom(fixture.bytes);
    auto result = zelda3::WriteGfxSheet(rom, test_case.sheet, test_case.data,
                                        test_case.policy);
    EXPECT_EQ(result.status().code(), test_case.code) << result.status();
    EXPECT_EQ(rom.vector(), fixture.bytes);
  }
}

TEST(GfxSheetStorageTest, ReservedBlocksMustKeepTheirPixels) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  GfxSheetWritePolicy policy = PolicyWithFreeSpace();
  policy.reserved_blocks[0x20] = {3};

  // Changing a pixel outside block 3 is allowed.
  auto edited = fixture.sheets.at(0x20);
  const int free_tile = zelda3::GfxSheetBlockTiles(0)[0];
  edited[free_tile * 24] ^= 0xFF;
  ASSERT_TRUE(zelda3::WriteGfxSheet(rom, 0x20, edited, policy).ok());

  // Changing one byte of block 3's bottom-right tile is refused.
  const int reserved_tile = zelda3::GfxSheetBlockTiles(3)[3];
  edited[reserved_tile * 24 + 5] ^= 0x01;
  const auto before = rom.vector();
  auto refused = zelda3::WriteGfxSheet(rom, 0x20, edited, policy);
  EXPECT_EQ(refused.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_NE(std::string(refused.status().message()).find("block 3"),
            std::string::npos);
  EXPECT_EQ(rom.vector(), before);
}

TEST(GfxSheetStorageTest, RawSheetWritesExactlyItsOwnBytes) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  auto extent = zelda3::ReadGfxSheetExtent(rom, 116);
  ASSERT_TRUE(extent.ok());
  const auto edited = IncompressibleSheet(116);

  auto result = zelda3::WriteGfxSheet(rom, 116, edited, GfxSheetWritePolicy{});
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->placement, GfxSheetPlacement::kInPlace);
  EXPECT_EQ(result->new_stored_size, zelda3::kGfxSheet3bppBytes);

  for (uint32_t pc = 0; pc < fixture.bytes.size(); ++pc) {
    const bool inside =
        pc >= extent->pc && pc < extent->pc + zelda3::kGfxSheet3bppBytes;
    const uint8_t expected =
        inside ? edited[pc - extent->pc] : fixture.bytes[pc];
    ASSERT_EQ(rom.vector()[pc], expected) << "pc " << pc;
  }
}

TEST(GfxSheetStorageTest, AliasedSheetMovesInsteadOfChangingItsTwin) {
  const auto fixture = BuildGfxSheetTestRom(/*alias_2bpp=*/false);
  auto bytes = fixture.bytes;
  // Point 3bpp sheet 0x41 at sheet 0x40's data.
  const zelda3::GfxSheetPointerTables tables;
  for (uint32_t table : {tables.bank, tables.high, tables.low}) {
    bytes[table + 0x41] = bytes[table + 0x40];
  }
  Rom rom = LoadTestRom(bytes);
  const auto before = ReadAllGfxSheets(rom);

  std::vector<uint8_t> edited(zelda3::kGfxSheet3bppBytes, 0x00);
  auto result = zelda3::WriteGfxSheet(rom, 0x41, edited, PolicyWithFreeSpace());
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->placement, GfxSheetPlacement::kRelocated);
  EXPECT_EQ(*zelda3::ReadGfxSheetData(rom, 0x40), before.at(0x40));
  EXPECT_EQ(*zelda3::ReadGfxSheetData(rom, 0x41), edited);
}

TEST(GfxSheetStorageTest, InPlacePlanFitsOldStreamAndLeavesRomUntouched) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  auto old_extent = zelda3::ReadGfxSheetExtent(rom, 0x20);
  ASSERT_TRUE(old_extent.ok());
  std::vector<uint8_t> edited(zelda3::kGfxSheet3bppBytes, 0x00);
  edited[0x40] = 0x7E;
  auto plan = zelda3::PlanGfxSheetInPlaceWrite(rom, 0x20, edited, {});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->pc, old_extent->pc);
  EXPECT_EQ(plan->old_stored_size, old_extent->stored_size);
  EXPECT_LE(plan->bytes.size(), old_extent->stored_size);
  EXPECT_EQ(rom.vector(), fixture.bytes);  // Planning never writes.

  auto applied = fixture.bytes;
  std::copy(plan->bytes.begin(), plan->bytes.end(), applied.begin() + plan->pc);
  Rom written = LoadTestRom(applied);
  EXPECT_EQ(*zelda3::ReadGfxSheetData(written, 0x20), edited);

  // Unchanged pixels need no bytes.
  auto same =
      zelda3::PlanGfxSheetInPlaceWrite(rom, 0x21, fixture.sheets.at(0x21), {});
  ASSERT_TRUE(same.ok()) << same.status();
  EXPECT_TRUE(same->bytes.empty());
}

TEST(GfxSheetStorageTest, InPlacePlanRefusesGrowthAndSharedStreams) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  auto grown = zelda3::PlanGfxSheetInPlaceWrite(
      rom, 0x20, IncompressibleSheet(7), PolicyWithFreeSpace());
  EXPECT_FALSE(grown.ok());
  EXPECT_NE(std::string(grown.status().message()).find("in place"),
            std::string::npos)
      << grown.status();

  auto bytes = fixture.bytes;
  const zelda3::GfxSheetPointerTables tables;
  for (uint32_t table : {tables.bank, tables.high, tables.low})
    bytes[table + 0x41] = bytes[table + 0x40];
  Rom aliased = LoadTestRom(bytes);
  std::vector<uint8_t> edited(zelda3::kGfxSheet3bppBytes, 0x00);
  auto shared = zelda3::PlanGfxSheetInPlaceWrite(aliased, 0x41, edited, {});
  EXPECT_FALSE(shared.ok());
  EXPECT_NE(std::string(shared.status().message()).find("shares ROM bytes"),
            std::string::npos)
      << shared.status();
  EXPECT_EQ(aliased.vector(), bytes);
}

TEST(GfxSheetStorageTest, InPlacePlanWritesRawSheetsExactly) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  std::vector<uint8_t> edited(zelda3::kGfxSheet3bppBytes, 0x5A);
  auto plan = zelda3::PlanGfxSheetInPlaceWrite(rom, 115, edited, {});
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->bytes, edited);
  EXPECT_EQ(plan->old_stored_size, zelda3::kGfxSheet3bppBytes);
}

TEST(GfxSheetStorageTest, VerifiedWriteSurvivesSaveAndReopen) {
  const auto fixture = BuildGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  const auto edited = IncompressibleSheet(0x55);
  ASSERT_TRUE(
      zelda3::WriteGfxSheet(rom, 0x55, edited, PolicyWithFreeSpace()).ok());

  const auto path = UniqueTempPath("gfx_sheet_reopen", ".sfc");
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(rom.vector().data()),
              static_cast<std::streamsize>(rom.vector().size()));
  }
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(path.string()).ok());
  std::filesystem::remove(path);

  auto readback = zelda3::ReadGfxSheetData(reopened, 0x55);
  ASSERT_TRUE(readback.ok());
  EXPECT_EQ(*readback, edited);
}

// On a copy of the Oracle RC ROM: grow a real sheet past its stored size,
// relocate it into test-declared space past the end of the image, save,
// reopen, and prove every other sheet decodes to exactly what it did before.
TEST(GfxSheetStorageRomTest, OracleSheetGrowsRelocatesAndReopens) {
  const char* env = std::getenv("YAZE_TEST_ROM_OOS");
  if (env == nullptr || !std::filesystem::exists(env)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM";
  }
  std::ifstream file(env, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  const size_t original_size = bytes.size();
  // Test-only space, so the check never depends on which ROM bytes the
  // hack happens to leave unused.
  const uint32_t free_begin =
      static_cast<uint32_t>((original_size + 0x7FFF) & ~0x7FFFu);
  bytes.resize(free_begin + 0x8000, 0xFF);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  const auto before = ReadAllGfxSheets(rom);
  ASSERT_EQ(before.size(), zelda3::kGfxSheetCount);

  constexpr uint16_t kSheet = 0x20;
  auto old_extent = zelda3::ReadGfxSheetExtent(rom, kSheet);
  ASSERT_TRUE(old_extent.ok());
  GfxSheetWritePolicy policy;
  policy.allocation_regions.push_back({free_begin, free_begin + 0x8000});
  policy.reserved_sheets = {0x7B, 0x7C};
  const auto edited = IncompressibleSheet(2026);

  auto result = zelda3::WriteGfxSheet(rom, kSheet, edited, policy);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->placement, GfxSheetPlacement::kRelocated);
  EXPECT_GT(result->new_stored_size, old_extent->stored_size);
  EXPECT_EQ(result->new_pc, free_begin);
  // The original image is untouched except for the three pointer bytes.
  const zelda3::GfxSheetPointerTables tables;
  for (size_t pc = 0; pc < original_size; ++pc) {
    if (pc == tables.bank + kSheet || pc == tables.high + kSheet ||
        pc == tables.low + kSheet) {
      continue;
    }
    ASSERT_EQ(rom.vector()[pc], bytes[pc]) << "pc " << pc;
  }

  EXPECT_EQ(zelda3::WriteGfxSheet(rom, 0x7B, edited, policy).status().code(),
            absl::StatusCode::kFailedPrecondition);

  const auto path = UniqueTempPath("oracle_gfx_sheet_reopen", ".sfc");
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(rom.vector().data()),
              static_cast<std::streamsize>(rom.vector().size()));
  }
  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(path.string()).ok());
  std::filesystem::remove(path);
  EXPECT_EQ(*zelda3::ReadGfxSheetData(reopened, kSheet), edited);
  ExpectOtherSheetsUnchanged(reopened, before, {kSheet});
}

TEST(GfxSheetStorageTest,
     Bank23RelocationSyncsUnpatchedVanillaTablesAndRespectsPatchedHook) {
  auto fixture = BuildOracleGfxSheetTestRom();
  const zelda3::GfxSheetPointerTables vanilla;
  const auto bank23 = OracleGfxSheetTables();
  ASSERT_EQ(bank23.bank, SnesToPc(0x23FD00));
  ASSERT_EQ(bank23.high, SnesToPc(0x23FE00));
  ASSERT_EQ(bank23.low, SnesToPc(0x23FF00));

  GfxSheetWritePolicy policy;
  policy.allocation_regions.push_back({0x118000, 0x11C000});

  // 1. Unpatched ROM ($00:E772 and $00:E78F != 0x22): relocating a legacy sheet
  // through bank $23 syncs the matching row in bank $00 inside the journal.
  {
    Rom rom = LoadTestRom(fixture.bytes);
    const std::vector<uint8_t> edited = IncompressibleSheet(0x1020);
    auto result = zelda3::WriteGfxSheet(rom, 0x20, edited, policy, bank23);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->placement, GfxSheetPlacement::kRelocated);
    EXPECT_GE(result->new_pc, 0x118000u);
    EXPECT_LT(result->new_pc + result->new_stored_size, 0x11C000u);

    EXPECT_EQ(rom.data()[vanilla.bank + 0x20], rom.data()[bank23.bank + 0x20]);
    EXPECT_EQ(rom.data()[vanilla.high + 0x20], rom.data()[bank23.high + 0x20]);
    EXPECT_EQ(rom.data()[vanilla.low + 0x20], rom.data()[bank23.low + 0x20]);

    EXPECT_EQ(*zelda3::ReadGfxSheetData(rom, 0x20, vanilla), edited);
    EXPECT_EQ(*zelda3::ReadGfxSheetData(rom, 0x20, bank23), edited);
  }

  // 2. If bank $00 pointer tables are protected, the journal rolls back cleanly
  // without leaving bank $23 or the new stream modified.
  {
    Rom rom = LoadTestRom(fixture.bytes);
    const auto before = rom.vector();
    GfxSheetWritePolicy protected_policy = policy;
    protected_policy.check_write = [&](uint32_t begin, uint32_t end) {
      if (begin < vanilla.low + zelda3::kGfxSheetCount && end > vanilla.bank) {
        return absl::PermissionDeniedError("protected bank $00 table");
      }
      return absl::OkStatus();
    };
    const auto status = zelda3::WriteGfxSheet(
        rom, 0x20, IncompressibleSheet(0x1021), protected_policy, bank23);
    EXPECT_EQ(status.status().code(), absl::StatusCode::kPermissionDenied);
    EXPECT_EQ(rom.vector(), before);
  }

  // 3. Once $00:E78F has the reader JSL opcode (0x22), bank $23 writes must not
  // mutate bank $00.
  {
    auto patched_bytes = fixture.bytes;
    patched_bytes[SnesToPc(0x00E78F)] = 0x22;
    Rom rom = LoadTestRom(patched_bytes);
    const std::vector<uint8_t> edited = IncompressibleSheet(0x1022);
    auto result = zelda3::WriteGfxSheet(rom, 0x20, edited, policy, bank23);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->placement, GfxSheetPlacement::kRelocated);

    EXPECT_EQ(rom.data()[vanilla.bank + 0x20],
              patched_bytes[vanilla.bank + 0x20]);
    EXPECT_EQ(rom.data()[vanilla.high + 0x20],
              patched_bytes[vanilla.high + 0x20]);
    EXPECT_EQ(rom.data()[vanilla.low + 0x20],
              patched_bytes[vanilla.low + 0x20]);
    EXPECT_NE(rom.data()[bank23.low + 0x20], patched_bytes[bank23.low + 0x20]);
    EXPECT_EQ(*zelda3::ReadGfxSheetData(rom, 0x20, bank23), edited);
  }
}

TEST(GfxSheetStorageTest, DefaultImportKeepsExpandedAuthoringTableReadable) {
  const auto fixture = BuildOracleGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  const zelda3::GfxSheetPointerTables vanilla;
  auto layout = [&] {
    return zelda3::ResolveGfxSheetPointerTable(rom, vanilla.bank, vanilla.high,
                                               vanilla.low);
  };
  ASSERT_TRUE(layout().expanded_from_rom_data);
  GfxSheetWritePolicy policy;
  policy.allocation_regions.push_back({0x118000, 0x11C000});
  const auto edited = IncompressibleSheet(0x1020);
  auto status =
      zelda3::WriteGfxSheetForWorld(rom, 0x0F, std::nullopt, edited, policy);
  ASSERT_TRUE(status.ok()) << status.status();
  EXPECT_EQ(status->placement, GfxSheetPlacement::kRelocated);
  EXPECT_TRUE(layout().expanded_from_rom_data);
  EXPECT_EQ(*zelda3::ReadGfxSheetData(rom, 0x0F, OracleGfxSheetTables()),
            edited);
  EXPECT_EQ(*zelda3::ReadGfxSheetData(rom, 0x0F, vanilla), edited);
}

TEST(GfxSheetStorageTest,
     RelocationProtectsBank23ExpandedStreamsInsideAllocationRegion) {
  auto fixture = BuildOracleGfxSheetTestRom();
  const auto bank23 = OracleGfxSheetTables();
  const auto ec_data = MakeTestSheetContents(0x2EC, zelda3::kGfxSheet3bppBytes);
  int ec_size = 0;
  auto ec_encoded = gfx::HyruleMagicCompress(
      ec_data.data(), static_cast<int>(ec_data.size()), &ec_size, /*flag=*/0);
  ec_encoded.resize(ec_size);

  // Place expanded sheet $EC directly at the start of the allocation region.
  constexpr uint32_t kEcPc = 0x118000;
  std::copy(ec_encoded.begin(), ec_encoded.end(),
            fixture.bytes.begin() + kEcPc);
  SetTestSheetPointer(fixture.bytes, 0xEC, kEcPc, /*fast_rom=*/true, bank23);

  Rom rom = LoadTestRom(fixture.bytes);
  GfxSheetWritePolicy policy;
  policy.allocation_regions.push_back({0x118000, 0x11C000});

  const std::vector<uint8_t> edited = IncompressibleSheet(0x2020);
  // Relocate via vanilla bank $00 tables: FindFreeSpace must still avoid $EC.
  auto result = zelda3::WriteGfxSheet(rom, 0x20, edited, policy);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->placement, GfxSheetPlacement::kRelocated);
  EXPECT_GE(result->new_pc, kEcPc + static_cast<uint32_t>(ec_size));

  const auto ec_readback = gfx::lc_lz2::DecompressExact(
      rom.data(), rom.size(), kEcPc, zelda3::kGfxSheet3bppBytes,
      /*big_endian_copy=*/false);
  ASSERT_TRUE(ec_readback.ok()) << ec_readback.status();
  EXPECT_EQ(ec_readback->data, ec_data);
}

TEST(GfxSheetStorageTest, WindowHeaderAbsentAndFailClosedCases) {
  {
    const auto vanilla = BuildGfxSheetTestRom();
    Rom rom = LoadTestRom(vanilla.bytes);
    auto win = zelda3::ResolveGfxSheetWindowLayout(rom);
    ASSERT_TRUE(win.ok()) << win.status();
    EXPECT_FALSE(win->has_value());
    EXPECT_FALSE(zelda3::WriteGfxSheetForWorld(
                     rom, 0xDF, zelda3::GfxSheetWindowWorld::kDarkWorld,
                     IncompressibleSheet(0x11), PolicyWithFreeSpace())
                     .ok());
  }

  auto make_bad = [](auto mutate) {
    auto fixture = BuildWindowGfxSheetTestRom();
    mutate(fixture.bytes);
    Rom rom = LoadTestRom(fixture.bytes);
    return zelda3::ResolveGfxSheetWindowLayout(rom);
  };

  EXPECT_FALSE(make_bad([](auto& b) {
                 WriteLe16(b, zelda3::kGfxSheetWindowHeaderPc + 4, 2);
               }).ok());
  EXPECT_FALSE(make_bad([](auto& b) {
                 b[zelda3::kGfxSheetWindowHeaderPc + 6] = 0xDE;
               }).ok());
  EXPECT_FALSE(make_bad([](auto& b) {
                 b[zelda3::kGfxSheetWindowHeaderPc + 7] = 0x10;
               }).ok());
  EXPECT_FALSE(make_bad([](auto& b) {
                 b[zelda3::kGfxSheetWindowHeaderPc + 8] = 3;
               }).ok());
  EXPECT_FALSE(make_bad([](auto& b) {
                 WriteLe16(b, zelda3::kGfxSheetWindowHeaderPc + 10, 64);
               }).ok());
  EXPECT_FALSE(make_bad([](auto& b) {
                 WriteLe32(b, zelda3::kGfxSheetWindowHeaderPc + 12,
                           0x006D7000u);
               }).ok());
  EXPECT_FALSE(make_bad([](auto& b) {
                 WriteLe32(b, zelda3::kGfxSheetWindowHeaderPc + 12,
                           0x007E8000u);
               }).ok());
  EXPECT_FALSE(make_bad([](auto& b) {
                 WriteLe32(b, zelda3::kGfxSheetWindowHeaderPc + 12,
                           0x006DFF00u);
               }).ok());
  EXPECT_FALSE(make_bad([](auto& b) {
                 WriteLe32(b, zelda3::kGfxSheetWindowHeaderPc + 12,
                           0x000FFED0u);
               }).ok());
  EXPECT_FALSE(make_bad([](auto& b) {
                 WriteLe32(b, zelda3::kGfxSheetWindowHeaderPc + 12,
                           0x0023FD00u);
               }).ok());
}

TEST(GfxSheetStorageTest,
     FourWorldWindowsRoundTripSaveReopenAndAliasIsolation) {
  auto fixture = BuildWindowGfxSheetTestRom();
  const auto lw_init = MakeTestSheetContents(0x301, zelda3::kGfxSheet3bppBytes);
  const auto dw_init = MakeTestSheetContents(0x302, zelda3::kGfxSheet3bppBytes);
  const auto dungeon_init =
      MakeTestSheetContents(0x304, zelda3::kGfxSheet3bppBytes);

  uint32_t cursor = 0x2F0000u;
  const uint32_t lw_pc = cursor;
  cursor = StoreWindowCompressedSheet(fixture.bytes,
                                      zelda3::GfxSheetWindowWorld::kLightWorld,
                                      0xF7, lw_pc, lw_init);
  // Alias Special world 0xF7 directly onto Light world 0xF7's compressed stream.
  SetWindowSlotPointer(fixture.bytes,
                       zelda3::GfxSheetWindowWorld::kSpecialWorld, 0xF7, lw_pc);
  cursor = StoreWindowCompressedSheet(fixture.bytes,
                                      zelda3::GfxSheetWindowWorld::kDarkWorld,
                                      0xF7, cursor, dw_init);
  cursor = StoreWindowCompressedSheet(fixture.bytes,
                                      zelda3::GfxSheetWindowWorld::kDungeon,
                                      0xF7, cursor, dungeon_init);
  ASSERT_LT(cursor, 0x2F8000u);

  Rom rom = LoadTestRom(fixture.bytes);
  auto policy = PolicyWithFreeSpace();

  // Overwriting LW 0xF7 with larger incompressible data must relocate rather
  // than corrupting aliased Special 0xF7.
  const auto lw_edit = IncompressibleSheet(0x4101);
  auto lw_write = zelda3::WriteGfxSheetForWorld(
      rom, 0xF7, zelda3::GfxSheetWindowWorld::kLightWorld, lw_edit, policy);
  ASSERT_TRUE(lw_write.ok()) << lw_write.status();
  EXPECT_EQ(lw_write->placement, GfxSheetPlacement::kRelocated);

  // Overwriting DW 0xF7 must leave LW, Special, Dungeon, and global rows untouched.
  const auto dw_edit = IncompressibleSheet(0x4202);
  auto dw_write = zelda3::WriteGfxSheetForWorld(
      rom, 0xF7, zelda3::GfxSheetWindowWorld::kDarkWorld, dw_edit, policy);
  ASSERT_TRUE(dw_write.ok()) << dw_write.status();

  const auto temp_rom = UniqueTempPath("window_4worlds_roundtrip", ".sfc");
  ASSERT_TRUE(
      rom.SaveToFile(Rom::SaveSettings{.filename = temp_rom.string()}).ok());

  Rom reopened;
  ASSERT_TRUE(reopened.LoadFromFile(temp_rom.string()).ok());
  std::filesystem::remove(temp_rom);

  const auto win = zelda3::ResolveGfxSheetWindowLayout(reopened);
  ASSERT_TRUE(win.ok() && win->has_value());
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                reopened, 0xF7, zelda3::GfxSheetWindowWorld::kLightWorld),
            lw_edit);
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                reopened, 0xF7, zelda3::GfxSheetWindowWorld::kDarkWorld),
            dw_edit);
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                reopened, 0xF7, zelda3::GfxSheetWindowWorld::kSpecialWorld),
            lw_init);
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                reopened, 0xF7, zelda3::GfxSheetWindowWorld::kDungeon),
            dungeon_init);
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(reopened, 0x10, std::nullopt),
            fixture.sheets.at(0x10));
}

TEST(GfxSheetStorageTest,
     OracleBank23ExpandedSheetsWorkWithoutWindowHeaderThroughWorldEntryPoints) {
  const auto fixture = BuildOracleGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  const auto window = zelda3::ResolveGfxSheetWindowLayout(rom);
  ASSERT_TRUE(window.ok() && !window->has_value());

  EXPECT_EQ(zelda3::ResolveUsableGfxSheetCount(rom), 255u);
  EXPECT_EQ(zelda3::ResolveActiveGfxSheetTables(rom, 0x20).bank,
            zelda3::GfxSheetPointerTables{}.bank);
  const auto df_tables = zelda3::ResolveActiveGfxSheetTables(rom, 0xDF);
  EXPECT_EQ(df_tables.bank, OracleGfxSheetTables().bank);
  EXPECT_EQ(df_tables.usable_rows, 255u);

  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(rom, 0xDF, std::nullopt),
            fixture.sheets.at(0xDF));
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(rom, 0xFE, std::nullopt),
            fixture.sheets.at(0xFE));
  EXPECT_EQ(
      zelda3::ReadGfxSheetDataForWorld(rom, 0xFF, std::nullopt).status().code(),
      absl::StatusCode::kInvalidArgument);

  GfxSheetWritePolicy policy;
  policy.allocation_regions.push_back({0x130000u, 0x140000u});
  const auto edited = IncompressibleSheet(0xDF01);
  auto written =
      zelda3::WriteGfxSheetForWorld(rom, 0xDF, std::nullopt, edited, policy);
  ASSERT_TRUE(written.ok()) << written.status();
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(rom, 0xDF, std::nullopt), edited);
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(rom, 0xFE, std::nullopt),
            fixture.sheets.at(0xFE));

  auto jp_bytes = fixture.bytes;
  jp_bytes[0x7FD9] = 0;
  Rom jp_rom = LoadTestRom(jp_bytes);
  EXPECT_EQ(zelda3::ResolveUsableGfxSheetCount(jp_rom), zelda3::kGfxSheetCount);
}

// --- Version 2 window: fifth (minish) world + world-select block ---------

// Deliberately use non-contiguous tables and distinct values per page.
// These are synthetic memory fixtures, never allocations in a project.
constexpr uint32_t kTestRows[] = {
    0x28EF00, 0x28EF30, 0x28ED00, 0x28ED10, 0x28ED20, 0x28EE00, 0x28ED30,
    0x28ED40, 0x28ED50, 0x28ED60, 0x28ED70, 0x28ED80, 0x28ED90};

void InstallMinishRows(Rom& rom) {
  auto* bytes = rom.mutable_data();
  auto* header = bytes + zelda3::kMinishDirectoryPc;
  const uint8_t prefix[] = {'O', 'O', 'S', 'M', 1, 0xC0, 16, 4};
  std::copy_n(prefix, sizeof(prefix), header);
  auto write24 = [](uint8_t* dest, uint32_t value) {
    for (int b = 0; b < 3; ++b) {
      dest[b] = static_cast<uint8_t>(value >> (8 * b));
    }
  };
  for (size_t col = 0; col < std::size(kTestRows); ++col) {
    write24(header + 8 + 3 * col, kTestRows[col]);
    auto* table = bytes + SnesToPc(kTestRows[col]);
    for (int i = 0; i < 16; ++i) {
      if (col < 2) {
        write24(table + i * 3, 0x108000 + col * 0x1000 + i * 0x100);
      } else if (col == 5) {
        for (int s = 0; s < 8; ++s)
          table[8 * i + s] = 0xDF + i + s;
      } else if (col == 2) {
        table[i] = 0;
      } else if (col == 3) {
        table[i] = 0xC0 + i;
      } else if (col == 4) {
        table[i] = i == 3 ? 0x40 : 0;
      } else {
        table[i] = col + i;
      }
    }
  }
}

TEST(GfxSheetWindowV2Test, NativeMinishPagesKeepIndependentLookAndWorld) {
  Rom rom = LoadTestRom(BuildWindowGfxSheetTestRom().bytes);
  ASSERT_TRUE(zelda3::UpgradeGfxSheetWindowToV2(rom).ok());
  const auto before = zelda3::ResolveGfxSheetWindowLayout(rom);
  ASSERT_TRUE(before.ok() && before->has_value());
  EXPECT_FALSE(zelda3::WindowWorldForOverworldMap(*before, 0xC0));
  InstallMinishRows(rom);
  const auto win = zelda3::ResolveGfxSheetWindowLayout(rom);
  ASSERT_TRUE(win.ok()) << win.status();
  ASSERT_TRUE(win->has_value());
  EXPECT_EQ((*win)->overworld_worlds, (*before)->overworld_worlds);
  EXPECT_EQ(zelda3::WindowWorldForOverworldMap(*win, 0xBF),
            zelda3::GfxSheetWindowWorld::kSpecialWorld);
  EXPECT_FALSE(zelda3::WindowWorldForOverworldMap(*win, 0xD0));
  EXPECT_EQ((*win)->FindMinishArea(0xBF), nullptr);
  EXPECT_EQ((*win)->FindMinishArea(0xD0), nullptr);
  for (int i = 0; i < 16; ++i) {
    const auto* area = (*win)->FindMinishArea(0xC0 + i);
    ASSERT_NE(area, nullptr);
    EXPECT_EQ(area->parent, 0xC0 + i);
    EXPECT_EQ(area->dark, i == 3);
    EXPECT_EQ(area->map32_high_snes, 0x108000u + 0x100 * i);
    EXPECT_EQ(area->map32_low_snes, 0x109000u + 0x100 * i);
    EXPECT_EQ(area->main_palette, 6 + i);
    EXPECT_EQ(area->palette_set, 7 + i);
    EXPECT_EQ(area->animated, 8 + i);
    EXPECT_EQ(area->area_gfx, 9 + i);
    EXPECT_EQ(area->entry_gfx, 10 + i);
    EXPECT_EQ(area->sprite_gfx, 11 + i);
    EXPECT_EQ(area->sprite_palette, 12 + i);
    for (int s = 0; s < 8; ++s)
      EXPECT_EQ(area->sheets[s], 0xDF + i + s);
    EXPECT_EQ(zelda3::WindowWorldForOverworldMap(*win, 0xC0 + i),
              zelda3::GfxSheetWindowWorld::kMinish);
  }
  EXPECT_FALSE(zelda3::PlanGfxSheetWindowOverworldMapWorld(
                   rom, 0xC0, zelda3::GfxSheetWindowWorld::kLightWorld)
                   .ok());
}

TEST(GfxSheetWindowV2Test, RejectsMalformedNativeMinishRows) {
  Rom rom = LoadTestRom(BuildWindowGfxSheetTestRom().bytes);
  ASSERT_TRUE(zelda3::UpgradeGfxSheetWindowToV2(rom).ok());
  InstallMinishRows(rom);
  auto reject = [&](uint32_t pc, uint8_t value) {
    auto& byte = rom.mutable_data()[pc];
    const auto saved = byte;
    byte = value;
    EXPECT_FALSE(zelda3::ResolveGfxSheetWindowLayout(rom).ok()) << pc;
    byte = saved;
  };
  reject(zelda3::kMinishDirectoryPc + 4, 2);      // version
  reject(zelda3::kMinishDirectoryPc + 6, 17);     // count
  reject(zelda3::kMinishDirectoryPc + 10, 0x7E);  // WRAM
  reject(zelda3::kMinishDirectoryPc + 11, 0);     // low overlaps high
  reject(SnesToPc(kTestRows[0]) + 47, 0x7F);      // final stream in WRAM
  reject(SnesToPc(kTestRows[3]), 0xBF);           // foreign parent
  reject(SnesToPc(kTestRows[4]), 1);              // invalid dark flag
  std::fill_n(rom.mutable_data() + SnesToPc(kTestRows[1]), 3, 0xFF);
  EXPECT_FALSE(zelda3::ResolveGfxSheetWindowLayout(rom).ok());
}

TEST(GfxSheetWindowV2Test, UpgradeKeepsEveryWorldReadAndDefaults) {
  auto fixture = BuildWindowGfxSheetTestRom();
  const auto lw = MakeTestSheetContents(0x501, zelda3::kGfxSheet3bppBytes);
  const auto dw = MakeTestSheetContents(0x502, zelda3::kGfxSheet3bppBytes);
  const auto dg = MakeTestSheetContents(0x504, zelda3::kGfxSheet3bppBytes);
  uint32_t cursor = 0x2F0000u;
  cursor = StoreWindowCompressedSheet(fixture.bytes,
                                      zelda3::GfxSheetWindowWorld::kLightWorld,
                                      0xF7, cursor, lw);
  cursor = StoreWindowCompressedSheet(
      fixture.bytes, zelda3::GfxSheetWindowWorld::kDarkWorld, 0xFE, cursor, dw);
  cursor = StoreWindowCompressedSheet(
      fixture.bytes, zelda3::GfxSheetWindowWorld::kDungeon, 0xDF, cursor, dg);
  Rom rom = LoadTestRom(fixture.bytes);

  auto plan = zelda3::UpgradeGfxSheetWindowToV2(rom);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->before.version, 1);
  EXPECT_EQ(plan->after.world_count, 5);

  const auto win = zelda3::ResolveGfxSheetWindowLayout(rom);
  ASSERT_TRUE(win.ok()) << win.status();
  ASSERT_TRUE(win->has_value());
  EXPECT_EQ((*win)->version, zelda3::kGfxSheetWindowVersion2);
  EXPECT_EQ((*win)->world_count, 5);
  EXPECT_EQ((*win)->plane_stride, 0xA0);
  EXPECT_EQ((*win)->world_select_snes, 0x5DFDE0u);
  EXPECT_TRUE((*win)->room_worlds.empty());

  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                rom, 0xF7, zelda3::GfxSheetWindowWorld::kLightWorld),
            lw);
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                rom, 0xFE, zelda3::GfxSheetWindowWorld::kDarkWorld),
            dw);
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                rom, 0xDF, zelda3::GfxSheetWindowWorld::kDungeon),
            dg);
  for (uint16_t s = 0xDF; s <= 0xFE; ++s) {
    EXPECT_TRUE((*win)->IsWorldSlotUnclaimed(
        rom, zelda3::GfxSheetWindowWorld::kMinish, s))
        << s;
  }
  for (int m = 0; m < 0xC0; ++m) {
    EXPECT_EQ(zelda3::WindowWorldForOverworldMap(*win, m),
              zelda3::WindowWorldForOverworldMap(m))
        << m;
  }
  EXPECT_EQ(zelda3::WindowWorldForRoom(*win, 0x14D),
            zelda3::GfxSheetWindowWorld::kDungeon);

  // Already version 2.
  EXPECT_FALSE(zelda3::PlanGfxSheetWindowUpgradeV2(rom).ok());
}

TEST(GfxSheetWindowV2Test, UpgradeRefusesUsedBytesAfterTables) {
  auto fixture = BuildWindowGfxSheetTestRom();
  fixture.bytes[0x2EFD80u + 0x100u] = 0x12;
  Rom rom = LoadTestRom(fixture.bytes);
  const auto before = rom.vector();
  auto plan = zelda3::UpgradeGfxSheetWindowToV2(rom);
  EXPECT_EQ(plan.status().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(rom.vector(), before);
}

TEST(GfxSheetWindowV2Test, AssignMapsAndRoomsToMinishWorld) {
  auto fixture = BuildWindowGfxSheetTestRom();
  const auto lw = MakeTestSheetContents(0x601, zelda3::kGfxSheet3bppBytes);
  StoreWindowCompressedSheet(fixture.bytes,
                             zelda3::GfxSheetWindowWorld::kLightWorld, 0xFA,
                             0x2F0000u, lw);
  Rom rom = LoadTestRom(fixture.bytes);

  // Version 1 has no world-select block.
  EXPECT_FALSE(zelda3::SetGfxSheetWindowOverworldMapWorld(
                   rom, 0x93, zelda3::GfxSheetWindowWorld::kMinish)
                   .ok());
  ASSERT_TRUE(zelda3::UpgradeGfxSheetWindowToV2(rom).ok());

  auto map = zelda3::SetGfxSheetWindowOverworldMapWorld(
      rom, 0x93, zelda3::GfxSheetWindowWorld::kMinish);
  ASSERT_TRUE(map.ok()) << map.status();
  EXPECT_EQ(map->before, zelda3::GfxSheetWindowWorld::kSpecialWorld);
  EXPECT_EQ(map->writes.size(), 1u);
  EXPECT_FALSE(zelda3::SetGfxSheetWindowOverworldMapWorld(
                   rom, 0x93, zelda3::GfxSheetWindowWorld::kDungeon)
                   .ok());
  EXPECT_FALSE(zelda3::SetGfxSheetWindowOverworldMapWorld(
                   rom, 0xC0, zelda3::GfxSheetWindowWorld::kMinish)
                   .ok());

  ASSERT_TRUE(zelda3::SetGfxSheetWindowRoomWorld(
                  rom, 0x14D, zelda3::GfxSheetWindowWorld::kMinish)
                  .ok());
  ASSERT_TRUE(zelda3::SetGfxSheetWindowRoomWorld(
                  rom, 0x020, zelda3::GfxSheetWindowWorld::kMinish)
                  .ok());

  auto win = zelda3::ResolveGfxSheetWindowLayout(rom);
  ASSERT_TRUE(win.ok() && win->has_value()) << win.status();
  EXPECT_EQ(zelda3::WindowWorldForOverworldMap(*win, 0x93),
            zelda3::GfxSheetWindowWorld::kMinish);
  EXPECT_EQ(zelda3::WindowWorldForOverworldMap(*win, 0x94),
            zelda3::GfxSheetWindowWorld::kSpecialWorld);
  ASSERT_EQ((*win)->room_worlds.size(), 2u);
  EXPECT_EQ((*win)->room_worlds[0].room_id, 0x020);  // kept sorted
  EXPECT_EQ(zelda3::WindowWorldForRoom(*win, 0x14D),
            zelda3::GfxSheetWindowWorld::kMinish);

  // A minish sheet is independent of the light-world one.
  const auto minish = IncompressibleSheet(0x6602);
  auto write = zelda3::WriteGfxSheetForWorld(
      rom, 0xFA, zelda3::GfxSheetWindowWorld::kMinish, minish,
      PolicyWithFreeSpace());
  ASSERT_TRUE(write.ok()) << write.status();
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                rom, 0xFA, zelda3::GfxSheetWindowWorld::kMinish),
            minish);
  EXPECT_EQ(*zelda3::ReadGfxSheetDataForWorld(
                rom, 0xFA, zelda3::GfxSheetWindowWorld::kLightWorld),
            lw);

  // Setting a room back to dungeon removes its override.
  auto removed = zelda3::SetGfxSheetWindowRoomWorld(
      rom, 0x020, zelda3::GfxSheetWindowWorld::kDungeon);
  ASSERT_TRUE(removed.ok()) << removed.status();
  EXPECT_EQ(removed->before, zelda3::GfxSheetWindowWorld::kMinish);
  win = zelda3::ResolveGfxSheetWindowLayout(rom);
  ASSERT_TRUE(win.ok() && win->has_value());
  ASSERT_EQ((*win)->room_worlds.size(), 1u);
  EXPECT_EQ((*win)->room_worlds[0].room_id, 0x14D);

  // Unchanged assignment plans no writes.
  auto same = zelda3::PlanGfxSheetWindowRoomWorld(
      rom, 0x14D, zelda3::GfxSheetWindowWorld::kMinish);
  ASSERT_TRUE(same.ok());
  EXPECT_TRUE(same->writes.empty());
}

TEST(GfxSheetWindowV2Test, RoomOverrideCapacityIsEnforced) {
  auto fixture = BuildWindowGfxSheetTestRom();
  Rom rom = LoadTestRom(fixture.bytes);
  ASSERT_TRUE(zelda3::UpgradeGfxSheetWindowToV2(rom).ok());
  for (int r = 0;
       r < static_cast<int>(zelda3::kGfxSheetWindowRoomOverrideCapacity); ++r) {
    ASSERT_TRUE(zelda3::SetGfxSheetWindowRoomWorld(
                    rom, 0x100 + r, zelda3::GfxSheetWindowWorld::kMinish)
                    .ok())
        << r;
  }
  EXPECT_EQ(zelda3::SetGfxSheetWindowRoomWorld(
                rom, 0x200, zelda3::GfxSheetWindowWorld::kMinish)
                .status()
                .code(),
            absl::StatusCode::kResourceExhausted);
}

TEST(GfxSheetWindowV2Test, InvalidWorldSelectFailsClosed) {
  auto make = [](auto mutate) {
    auto fixture = BuildWindowGfxSheetTestRom();
    Rom rom = LoadTestRom(fixture.bytes);
    EXPECT_TRUE(zelda3::UpgradeGfxSheetWindowToV2(rom).ok());
    std::vector<uint8_t> bytes = rom.vector();
    mutate(bytes);
    Rom bad = LoadTestRom(bytes);
    return zelda3::ResolveGfxSheetWindowLayout(bad);
  };
  constexpr uint32_t kSelect = 0x2EFC00u + 3u * 0xA0u;
  EXPECT_TRUE(make([](auto&) {}).ok());
  // A map may not read the dungeon world.
  EXPECT_FALSE(make([](auto& b) { b[kSelect + 2 + 0x93] = 3; }).ok());
  EXPECT_FALSE(make([](auto& b) { b[kSelect + 2 + 0x10] = 5; }).ok());
  EXPECT_FALSE(make([](auto& b) { b[kSelect] = 0x80; }).ok());
  EXPECT_FALSE(make([](auto& b) { b[kSelect + 1] = 33; }).ok());
  // Room overrides must be sorted and not name the dungeon world.
  EXPECT_FALSE(make([](auto& b) {
                 b[kSelect + 1] = 1;
                 WriteLe16(b, kSelect + 0xC2, 0x14D);
                 b[kSelect + 0xC4] = 3;
               }).ok());
  // Version 2 with only four worlds.
  EXPECT_FALSE(
      make([](auto& b) { b[zelda3::kGfxSheetWindowHeaderPc + 8] = 4; }).ok());
}

// On a real Oracle ROM, upgrading the version 1 window must leave every
// world 0-3 read exactly as it was, leave world 4 empty, keep every map on its
// default world, and touch only the header and the table region.
TEST(GfxSheetWindowV2RomTest, OracleWindowUpgradeKeepsEveryRead) {
  const char* env = std::getenv("YAZE_TEST_ROM_OOS");
  if (env == nullptr || !std::filesystem::exists(env)) {
    GTEST_SKIP() << "Set YAZE_TEST_ROM_OOS to an Oracle ROM";
  }
  std::ifstream file(env, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  auto before_win = zelda3::ResolveGfxSheetWindowLayout(rom);
  ASSERT_TRUE(before_win.ok()) << before_win.status();
  if (!before_win->has_value() || (*before_win)->version != 1) {
    GTEST_SKIP() << "ROM has no version 1 sheet window";
  }

  using Read = std::pair<absl::StatusCode, std::vector<uint8_t>>;
  auto read_all = [](const Rom& r) {
    std::vector<Read> out;
    for (uint8_t w = 0; w < 4; ++w) {
      for (uint16_t s = 0xDF; s <= 0xFE; ++s) {
        auto data = zelda3::ReadGfxSheetDataForWorld(
            r, s, static_cast<zelda3::GfxSheetWindowWorld>(w));
        out.emplace_back(data.status().code(),
                         data.ok() ? *data : std::vector<uint8_t>{});
      }
    }
    return out;
  };
  const auto reads_before = read_all(rom);

  // Built Oracle ROMs use the native expanded layout, whose commit guard
  // refuses in-memory edits without source admission; apply the planned bytes
  // to a copy instead so this checks the plan itself.
  auto plan = zelda3::PlanGfxSheetWindowUpgradeV2(rom);
  ASSERT_TRUE(plan.ok()) << plan.status();
  std::vector<uint8_t> upgraded_bytes = bytes;
  for (const auto& w : plan->writes) {
    ASSERT_LE(w.pc + w.after.size(), upgraded_bytes.size());
    std::copy(w.after.begin(), w.after.end(), upgraded_bytes.begin() + w.pc);
  }
  Rom upgraded;
  ASSERT_TRUE(upgraded.LoadFromData(upgraded_bytes).ok());
  EXPECT_EQ(read_all(upgraded), reads_before);

  const auto win = zelda3::ResolveGfxSheetWindowLayout(upgraded);
  ASSERT_TRUE(win.ok() && win->has_value()) << win.status();
  EXPECT_EQ((*win)->version, 2);
  for (uint16_t s = 0xDF; s <= 0xFE; ++s) {
    EXPECT_TRUE((*win)->IsWorldSlotUnclaimed(
        upgraded, zelda3::GfxSheetWindowWorld::kMinish, s));
  }
  for (int m = 0; m < 0xC0; ++m) {
    EXPECT_EQ(zelda3::WindowWorldForOverworldMap(*win, m),
              zelda3::WindowWorldForOverworldMap(m));
  }

  const uint32_t tables = (*before_win)->window_tables_pc;
  const uint32_t tables_end =
      tables + 3u * 0xA0u +
      static_cast<uint32_t>(zelda3::kGfxSheetWindowWorldSelectSize);
  for (size_t i = 0; i < bytes.size(); ++i) {
    if (rom.vector()[i] == bytes[i])
      continue;
    const bool in_header =
        i >= zelda3::kGfxSheetWindowHeaderPc &&
        i < zelda3::kGfxSheetWindowHeaderPc + zelda3::kGfxSheetWindowHeaderSize;
    const bool in_tables = i >= tables && i < tables_end;
    EXPECT_TRUE(in_header || in_tables) << "changed PC 0x" << std::hex << i;
  }
}

TEST(GfxSheetWindowV2Test, ParsesMinishWorldName) {
  EXPECT_EQ(*zelda3::ParseGfxSheetWindowWorld("minish"),
            zelda3::GfxSheetWindowWorld::kMinish);
  EXPECT_EQ(*zelda3::ParseGfxSheetWindowWorld("4"),
            zelda3::GfxSheetWindowWorld::kMinish);
  EXPECT_EQ(
      zelda3::GfxSheetWindowWorldName(zelda3::GfxSheetWindowWorld::kMinish),
      "minish");
}

}  // namespace
}  // namespace yaze::test
