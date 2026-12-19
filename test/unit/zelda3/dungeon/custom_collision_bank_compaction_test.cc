#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "cli/handlers/game/dungeon_collision_commands.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "unique_temp_path.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/track_collision_generator.h"

namespace yaze::zelda3 {
namespace {

using ::testing::HasSubstr;

class ScopedTempJsonFile {
 public:
  ScopedTempJsonFile(const std::string& stem, const std::string& contents)
      : path_(yaze::test::UniqueTempPath(stem, ".json")) {
    std::ofstream f(path_, std::ios::out | std::ios::binary | std::ios::trunc);
    f << contents;
  }

  ~ScopedTempJsonFile() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

CustomCollisionMap MakeRunMap(int first_offset, int count, uint8_t value) {
  CustomCollisionMap map;
  map.tiles.fill(0);
  for (int i = 0; i < count; ++i) {
    map.SetOverride(static_cast<size_t>(first_offset + i), value);
  }
  return map;
}

uint32_t PointerPc(const Rom& rom, int room_id) {
  const int p = kCustomCollisionRoomPointers + room_id * 3;
  const auto& d = rom.vector();
  return SnesToPc(d[p] | (d[p + 1] << 8) | (d[p + 2] << 16));
}

void InitBankRom(Rom& rom) {
  EXPECT_TRUE(
      rom.LoadFromData(std::vector<uint8_t>(kCustomCollisionDataEnd, 0x00))
          .ok());
  // Distinct sentinel pattern in the WaterFill reserve (with a valid 0-zone
  // header byte so OracleRomSafetyPreflight passes) that compaction must not
  // touch.
  std::vector<uint8_t> water(kCustomCollisionDataEnd - kWaterFillTableStart);
  water[0] = 0x00;
  for (size_t i = 1; i < water.size(); ++i) {
    water[i] = static_cast<uint8_t>((i * 7 + 3) & 0xFF);
  }
  EXPECT_TRUE(rom.WriteVector(kWaterFillTableStart, water).ok());
}

TEST(CustomCollisionCompactionTest,
     ShrunkRoomsAndOneGrownRoomPackBelowSoftEndRoundTripAndKeepWaterFill) {
  Rom rom;
  InitBankRom(rom);
  const CustomCollisionMap a_big = MakeRunMap(100, 300, 0xB0);
  const CustomCollisionMap b_big = MakeRunMap(500, 300, 0xB1);
  const CustomCollisionMap c_small = MakeRunMap(900, 40, 0xB0);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, a_big).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x26, b_big).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x27, c_small).ok());

  // Shrink two rooms in place (leaves holes) and grow the third (relocates).
  const CustomCollisionMap a_small = MakeRunMap(100, 10, 0xB0);
  const CustomCollisionMap b_small = MakeRunMap(500, 10, 0xB1);
  const CustomCollisionMap c_grown = MakeRunMap(900, 400, 0xB0);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, a_small).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x26, b_small).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x27, c_grown).ok());

  const auto before = AnalyzeCustomCollisionBank(rom.vector());
  ASSERT_TRUE(before.ok()) << before.status();
  EXPECT_GT(before->hole_bytes, 0u);
  EXPECT_EQ(before->rooms_with_data, 3);

  const uint32_t old_c_start = PointerPc(rom, 0x27);
  const std::vector<uint8_t> image_before = rom.vector();
  const auto stats = CompactCustomCollisionBank(&rom);
  ASSERT_TRUE(stats.ok()) << stats.status();
  EXPECT_TRUE(stats->compacted);
  EXPECT_EQ(stats->hole_bytes, 0u);
  EXPECT_EQ(
      stats->high_water_pc,
      static_cast<uint32_t>(kCustomCollisionDataPosition) + stats->bytes_used);
  EXPECT_LT(stats->high_water_pc, before->high_water_pc);
  EXPECT_LT(stats->high_water_pc,
            static_cast<uint32_t>(kCustomCollisionDataSoftEnd));
  EXPECT_EQ(stats->bytes_reclaimed,
            before->high_water_pc - stats->high_water_pc);
  EXPECT_EQ(stats->bytes_used, before->bytes_used);

  // Every room round-trips bit-for-bit through the reader.
  for (const auto& [room_id, expected] :
       std::initializer_list<std::pair<int, const CustomCollisionMap*>>{
           {0x25, &a_small}, {0x26, &b_small}, {0x27, &c_grown}}) {
    const auto loaded = LoadCustomCollisionMap(&rom, room_id);
    ASSERT_TRUE(loaded.ok()) << loaded.status();
    EXPECT_EQ(loaded->tiles, expected->tiles) << "room " << room_id;
    EXPECT_EQ(*loaded, *expected) << "room " << room_id;
  }
  // First payload starts at the data position; payloads are contiguous.
  EXPECT_EQ(PointerPc(rom, 0x25),
            static_cast<uint32_t>(kCustomCollisionDataPosition));

  // Only the pointer table and the collision data span changed; the WaterFill
  // reserve and everything else is untouched.
  const auto& after = rom.vector();
  ASSERT_EQ(after.size(), image_before.size());
  const int ptrs_end =
      kCustomCollisionRoomPointers + ResolveRoomCount(after) * 3;
  for (size_t i = 0; i < after.size(); ++i) {
    const bool in_pointers =
        static_cast<int>(i) >= kCustomCollisionRoomPointers &&
        static_cast<int>(i) < ptrs_end;
    const bool in_data =
        i >= static_cast<size_t>(kCustomCollisionDataPosition) &&
        i < static_cast<size_t>(kCustomCollisionDataSoftEnd);
    if (!in_pointers && !in_data) {
      ASSERT_EQ(after[i], image_before[i]) << "byte 0x" << std::hex << i;
    }
  }
  for (int i = kWaterFillTableStart; i < kCustomCollisionDataEnd; ++i) {
    ASSERT_EQ(after[i], image_before[i]);
  }
  // Vacated original collision blob span above high_water_pc is zero-filled.
  for (uint32_t i = std::max(stats->high_water_pc, old_c_start);
       i < before->high_water_pc; ++i) {
    ASSERT_EQ(after[i], 0) << "byte 0x" << std::hex << i;
  }

  // Idempotent: a second pass is a byte-identical no-op.
  const std::vector<uint8_t> packed = rom.vector();
  const auto again = CompactCustomCollisionBank(&rom);
  ASSERT_TRUE(again.ok()) << again.status();
  EXPECT_FALSE(again->compacted);
  EXPECT_EQ(again->bytes_reclaimed, 0u);
  EXPECT_EQ(rom.vector(), packed);
}

TEST(CustomCollisionCompactionTest, AliasedRoomsKeepSharingOnePayload) {
  Rom rom;
  InitBankRom(rom);
  const CustomCollisionMap filler = MakeRunMap(10, 60, 0xB0);
  const CustomCollisionMap shared = MakeRunMap(200, 20, 0xB1);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x24, filler).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, shared).ok());
  // Shrink the filler so a hole appears before the shared payload.
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x24, MakeRunMap(10, 2, 0xB0)).ok());
  // Alias 0x26 onto 0x25's payload.
  const int src = kCustomCollisionRoomPointers + 0x25 * 3;
  const int dst = kCustomCollisionRoomPointers + 0x26 * 3;
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(rom.WriteByte(dst + i, rom.vector()[src + i]).ok());
  }

  const auto stats = CompactCustomCollisionBank(&rom);
  ASSERT_TRUE(stats.ok()) << stats.status();
  EXPECT_TRUE(stats->compacted);
  EXPECT_EQ(stats->unique_blobs, 2);
  EXPECT_EQ(stats->rooms_with_data, 3);
  EXPECT_EQ(PointerPc(rom, 0x25), PointerPc(rom, 0x26));
  const auto loaded = LoadCustomCollisionMap(&rom, 0x26);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->tiles, shared.tiles);
}

TEST(CustomCollisionCompactionTest,
     PartiallyOverlappingPayloadsRefuseUntouched) {
  Rom rom;
  InitBankRom(rom);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, MakeRunMap(100, 30, 0xB0)).ok());
  // Point room 0x26 into the middle of 0x25's payload.
  const uint32_t inside = PointerPc(rom, 0x25) + 2;
  const uint32_t snes = PcToSnes(inside);
  const int dst = kCustomCollisionRoomPointers + 0x26 * 3;
  ASSERT_TRUE(rom.WriteByte(dst, snes & 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(dst + 1, (snes >> 8) & 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(dst + 2, (snes >> 16) & 0xFF).ok());

  const std::vector<uint8_t> image = rom.vector();
  const auto stats = CompactCustomCollisionBank(&rom);
  EXPECT_FALSE(stats.ok());
  EXPECT_EQ(rom.vector(), image);
}

TEST(CustomCollisionCompactionTest,
     ReplaceAllImportCompactsAndReportsBankFields) {
  Rom rom;
  InitBankRom(rom);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, MakeRunMap(100, 200, 0xB0)).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x26, MakeRunMap(500, 200, 0xB1)).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x27, MakeRunMap(900, 200, 0xB0)).ok());
  const auto before = AnalyzeCustomCollisionBank(rom.vector());
  ASSERT_TRUE(before.ok()) << before.status();

  ScopedTempJsonFile in_file(
      "custom_collision_compact",
      R"({"version":1,"rooms":[{"room_id":"0x25","tiles":[[65,"0xB7"]]}]})");

  cli::handlers::DungeonImportCustomCollisionJsonCommandHandler handler;
  // Dry run reports the current bank without writing.
  std::string dry;
  const std::vector<uint8_t> image = rom.vector();
  ASSERT_TRUE(handler
                  .Run({"--in", in_file.path().string(), "--replace-all",
                        "--force", "--dry-run", "--mock-rom", "--format=json"},
                       &rom, &dry)
                  .ok());
  EXPECT_THAT(dry, HasSubstr("\"bytes_free\""));
  EXPECT_THAT(dry, HasSubstr("\"high_water_pc\""));
  EXPECT_EQ(rom.vector(), image);

  std::string out;
  const absl::Status status =
      handler.Run({"--in", in_file.path().string(), "--replace-all", "--force",
                   "--mock-rom", "--format=json"},
                  &rom, &out);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(out, HasSubstr("\"compact\": true"));
  EXPECT_THAT(out, HasSubstr("\"compacted\": true"));
  EXPECT_THAT(out, HasSubstr("\"hole_bytes\": 0"));
  EXPECT_THAT(out, HasSubstr("\"high_water_pc\""));
  EXPECT_THAT(out, HasSubstr("\"bytes_used\""));

  const auto after = AnalyzeCustomCollisionBank(rom.vector());
  ASSERT_TRUE(after.ok()) << after.status();
  EXPECT_EQ(after->rooms_with_data, 1);
  EXPECT_EQ(after->hole_bytes, 0u);
  EXPECT_LT(after->high_water_pc, before->high_water_pc);
  EXPECT_EQ(PointerPc(rom, 0x25),
            static_cast<uint32_t>(kCustomCollisionDataPosition));
  const auto cleared = LoadCustomCollisionMap(&rom, 0x26);
  ASSERT_TRUE(cleared.ok()) << cleared.status();
  EXPECT_FALSE(cleared->has_data);
}

TEST(CustomCollisionCompactionTest,
     CompactImportReclaimsHolesBeforeGrowingRoomInNearFullBank) {
  Rom rom;
  InitBankRom(rom);
  // Fill most of Bank $25 with untouched rooms so little tail space remains.
  const CustomCollisionMap big_filler = MakeRunMap(0, 1200, 0xB0);
  for (int r = 0x10; r < 0x16; ++r) {
    ASSERT_TRUE(WriteTrackCollision(&rom, r, big_filler).ok());
  }
  // Room 0x25 starts small; room 0x26 starts large and leaves only a tight tail.
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, MakeRunMap(10, 10, 0xB0)).ok());
  const auto before_tail = AnalyzeCustomCollisionBank(rom.vector());
  ASSERT_TRUE(before_tail.ok()) << before_tail.status();
  // Leave < 60 bytes free at the tail by sizing room 0x26 to nearly fill it.
  const int tiles_for_26 = static_cast<int>((before_tail->bytes_free - 40) / 3);
  ASSERT_GT(tiles_for_26, 200);
  ASSERT_TRUE(
      WriteTrackCollision(&rom, 0x26, MakeRunMap(0, tiles_for_26, 0xB1)).ok());
  const auto tight = AnalyzeCustomCollisionBank(rom.vector());
  ASSERT_TRUE(tight.ok()) << tight.status();
  ASSERT_LT(tight->bytes_free, 60u);

  // One --compact import grows 0x25 (+120 tiles = ~364B > bytes_free) while
  // shrinking 0x26 down to 4 tiles. Without pre-compaction, writing 0x25 first
  // would exhaust the tail.
  std::string json_text =
      R"({"version":1,"rooms":[{"room_id":"0x25","tiles":[)";
  for (int i = 0; i < 120; ++i) {
    if (i > 0)
      json_text += ",";
    json_text += "[" + std::to_string(i) + ",\"0xB0\"]";
  }
  json_text +=
      R"(]},{"room_id":"0x26","tiles":[[0,"0xB1"],[1,"0xB1"],[2,"0xB1"],[3,"0xB1"]]}]})";
  ScopedTempJsonFile patch_file("custom_collision_near_full", json_text);

  cli::handlers::DungeonImportCustomCollisionJsonCommandHandler handler;
  std::string out;
  const absl::Status status =
      handler.Run({"--in", patch_file.path().string(), "--compact",
                   "--mock-rom", "--format=json"},
                  &rom, &out);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(out, HasSubstr("\"compact\": true"));
  EXPECT_THAT(out, HasSubstr("\"compacted\": true"));
  EXPECT_THAT(out, HasSubstr("\"hole_bytes\": 0"));

  const auto after = AnalyzeCustomCollisionBank(rom.vector());
  ASSERT_TRUE(after.ok()) << after.status();
  EXPECT_EQ(after->hole_bytes, 0u);
  EXPECT_LT(after->high_water_pc, tight->high_water_pc);
  EXPECT_GT(after->bytes_free, 200u);
  const auto r25 = LoadCustomCollisionMap(&rom, 0x25);
  ASSERT_TRUE(r25.ok()) << r25.status();
  EXPECT_EQ(r25->tiles[119], 0xB0);
  const auto r26 = LoadCustomCollisionMap(&rom, 0x26);
  ASSERT_TRUE(r26.ok()) << r26.status();
  EXPECT_EQ(r26->tiles[3], 0xB1);
  EXPECT_FALSE(r26->HasOverride(10));
}

std::vector<uint8_t> MakeValidCompressedGfxSheet(int blocks_of_32) {
  std::vector<uint8_t> stream;
  for (int b = 0; b < blocks_of_32; ++b) {
    stream.push_back(0x1F);  // LC-LZ2 direct copy of 32 bytes.
    for (int i = 0; i < 32; ++i) {
      stream.push_back(
          static_cast<uint8_t>(((b * 37 + i * 13 + 5) & 0xFE) | 1));
    }
  }
  stream.push_back(0xFF);  // LC-LZ2 end-of-stream marker.
  return stream;
}

void PinGfxSheetPointer(Rom& rom, uint8_t sheet_id, uint32_t pc_addr) {
  const uint32_t snes = PcToSnes(pc_addr) | 0x800000u;  // FastROM $A5:...
  const uint8_t bank = static_cast<uint8_t>((snes >> 16) & 0xFF);
  const uint8_t high = static_cast<uint8_t>((snes >> 8) & 0xFF);
  const uint8_t low = static_cast<uint8_t>(snes & 0xFF);
  // Vanilla US GFX pointer table (0x4F80/0x505F/0x513E)
  ASSERT_TRUE(rom.WriteByte(0x004F80 + sheet_id, bank).ok());
  ASSERT_TRUE(rom.WriteByte(0x00505F + sheet_id, high).ok());
  ASSERT_TRUE(rom.WriteByte(0x00513E + sheet_id, low).ok());
  // Oracle Bank $23 expanded GFX pointer table ($23:FD00/$23:FE00/$23:FF00)
  ASSERT_TRUE(rom.WriteByte(0x11FD00 + sheet_id, bank).ok());
  ASSERT_TRUE(rom.WriteByte(0x11FE00 + sheet_id, high).ok());
  ASSERT_TRUE(rom.WriteByte(0x11FF00 + sheet_id, low).ok());
}

TEST(CustomCollisionCompactionTest,
     PreservesBank25GfxSheetAndUnownedSpansAcrossCompaction) {
  Rom rom;
  InitBankRom(rom);
  const CustomCollisionMap r25_map = MakeRunMap(100, 40, 0xB0);
  const CustomCollisionMap r26_map = MakeRunMap(300, 30, 0xB1);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, r25_map).ok());

  // Pin compressed Graphics Sheet 0x29 at PC 0x12C800 ($A5:C800), matching
  // Oracle of Secrets' real Bank $25 layout.
  constexpr uint32_t kSheet29Pc = 0x12C800;
  const std::vector<uint8_t> sheet29 = MakeValidCompressedGfxSheet(4);
  ASSERT_TRUE(rom.WriteVector(kSheet29Pc, sheet29).ok());
  PinGfxSheetPointer(rom, 0x29, kSheet29Pc);

  // Place an unowned foreign sentinel in a gap between Sheet 0x29 and 0x12CE00.
  constexpr uint32_t kUnownedSentinelPc = 0x12CD80;
  ASSERT_TRUE(rom.WriteByte(kUnownedSentinelPc, 0x5A).ok());

  // Place room 0x26 AFTER Sheet 0x29 at 0x12CE00 (mirroring Oracle 0x65/0x97).
  constexpr uint32_t kAfterSheetPc = 0x12CE00;
  std::vector<uint8_t> r26_encoded = {0xF0, 0xF0};
  for (int i = 0; i < 30; ++i) {
    const uint16_t off = static_cast<uint16_t>(300 + i);
    r26_encoded.push_back(static_cast<uint8_t>(off & 0xFF));
    r26_encoded.push_back(static_cast<uint8_t>(off >> 8));
    r26_encoded.push_back(0xB1);
  }
  r26_encoded.push_back(0xFF);
  r26_encoded.push_back(0xFF);
  ASSERT_TRUE(rom.WriteVector(kAfterSheetPc, r26_encoded).ok());
  const uint32_t r26_snes = PcToSnes(kAfterSheetPc);
  const int r26_ptr = kCustomCollisionRoomPointers + 0x26 * 3;
  ASSERT_TRUE(rom.WriteByte(r26_ptr, r26_snes & 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(r26_ptr + 1, (r26_snes >> 8) & 0xFF).ok());
  ASSERT_TRUE(rom.WriteByte(r26_ptr + 2, (r26_snes >> 16) & 0xFF).ok());

  // Compact via the CLI handler (--compact --replace-all --force).
  const auto exported = DumpCustomCollisionSourceFromRom(&rom);
  ASSERT_TRUE(exported.ok()) << exported.status();
  ScopedTempJsonFile in_file("custom_collision_sheet29", *exported);

  cli::handlers::DungeonImportCustomCollisionJsonCommandHandler handler;
  std::string out;
  const absl::Status status =
      handler.Run({"--in", in_file.path().string(), "--compact",
                   "--replace-all", "--force", "--mock-rom", "--format=json"},
                  &rom, &out);
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_THAT(out, HasSubstr("\"compacted\": true"));
  EXPECT_THAT(
      out, HasSubstr("\"reserved_bytes\": " + std::to_string(sheet29.size())));

  const auto after = AnalyzeCustomCollisionBank(rom.vector());
  ASSERT_TRUE(after.ok()) << after.status();
  EXPECT_EQ(after->reserved_bytes, sheet29.size());
  EXPECT_EQ(after->hole_bytes, 0u);
  EXPECT_LT(after->high_water_pc, kSheet29Pc);

  // 0 bytes changed in Sheet 0x29 and unowned gap sentinel.
  const auto& vec = rom.vector();
  for (size_t i = 0; i < sheet29.size(); ++i) {
    ASSERT_EQ(vec[kSheet29Pc + i], sheet29[i]) << "Sheet 0x29 byte " << i;
  }
  EXPECT_EQ(vec[kUnownedSentinelPc], 0x5A);
  // Original moved room 0x26 span above high_water_pc was cleanly zeroed.
  for (size_t i = 0; i < r26_encoded.size(); ++i) {
    ASSERT_EQ(vec[kAfterSheetPc + i], 0) << "old 0x26 byte " << i;
  }

  // Both rooms round-trip bit-for-bit.
  const auto loaded25 = LoadCustomCollisionMap(&rom, 0x25);
  ASSERT_TRUE(loaded25.ok()) << loaded25.status();
  EXPECT_EQ(*loaded25, r25_map);
  const auto loaded26 = LoadCustomCollisionMap(&rom, 0x26);
  ASSERT_TRUE(loaded26.ok()) << loaded26.status();
  EXPECT_EQ(*loaded26, r26_map);
}

TEST(CustomCollisionCompactionTest,
     SkipsOverBank25GfxSheetWhenCollisionCrossesIt) {
  Rom rom;
  InitBankRom(rom);
  // Pin Sheet 0x29 close to the start of Bank $25 (0x128800, 944 bytes in).
  constexpr uint32_t kSheetPc = 0x128800;
  const std::vector<uint8_t> sheet = MakeValidCompressedGfxSheet(4);
  ASSERT_TRUE(rom.WriteVector(kSheetPc, sheet).ok());
  PinGfxSheetPointer(rom, 0x29, kSheetPc);

  // Room 0x25 (~604 B) fits before 0x128800; room 0x26 (~604 B) must skip
  // cleanly past [0x128800, 0x128800 + sheet.size()).
  const CustomCollisionMap r25 = MakeRunMap(10, 200, 0xB0);
  const CustomCollisionMap r26 = MakeRunMap(300, 200, 0xB1);
  const CustomCollisionMap r27 = MakeRunMap(700, 100, 0xB2);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, r25).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x26, r26).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x27, r27).ok());

  EXPECT_LT(PointerPc(rom, 0x25), kSheetPc);
  EXPECT_GE(PointerPc(rom, 0x26), kSheetPc + sheet.size());
  for (size_t i = 0; i < sheet.size(); ++i) {
    ASSERT_EQ(rom.vector()[kSheetPc + i], sheet[i]);
  }

  // Shrink 0x25 slightly (still leaves 0x26 too large to fit before kSheetPc)
  // and compact: 0x26 must remain after the sheet and sheet must stay 0B diff.
  const CustomCollisionMap r25_shrunk = MakeRunMap(10, 150, 0xB0);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, r25_shrunk).ok());
  const auto stats = CompactCustomCollisionBank(&rom);
  ASSERT_TRUE(stats.ok()) << stats.status();
  EXPECT_EQ(stats->reserved_bytes, sheet.size());
  EXPECT_LT(PointerPc(rom, 0x25), kSheetPc);
  EXPECT_GE(PointerPc(rom, 0x26), kSheetPc + sheet.size());
  for (size_t i = 0; i < sheet.size(); ++i) {
    ASSERT_EQ(rom.vector()[kSheetPc + i], sheet[i]);
  }
  for (const auto& [rid, expected] :
       std::initializer_list<std::pair<int, const CustomCollisionMap*>>{
           {0x25, &r25_shrunk}, {0x26, &r26}, {0x27, &r27}}) {
    const auto loaded = LoadCustomCollisionMap(&rom, rid);
    ASSERT_TRUE(loaded.ok()) << loaded.status();
    EXPECT_EQ(*loaded, *expected);
  }
}

TEST(CustomCollisionCompactionTest,
     AnalyzeAndCompactClampToContiguousRoomCountOnOosrV2Rom) {
  Rom rom;
  InitBankRom(rom);
  rom.Expand(0x200000);

  // Stamp an OOSR v2 expanded-room header (0x150 total rooms). The custom
  // collision pointer table at 0x128090 holds only contiguous rooms 0x000..0x13F
  // (ending at 0x128450 == kCustomCollisionDataPosition). Scanning room 0x140
  // would misread the first collision payload bytes at 0x128450 as a pointer.
  const uint32_t d = kExpandedRoomMetadataPc;
  auto* bytes = rom.mutable_data();
  auto write_le32 = [bytes](uint32_t off, uint32_t val) {
    bytes[off] = static_cast<uint8_t>(val & 0xFF);
    bytes[off + 1] = static_cast<uint8_t>((val >> 8) & 0xFF);
    bytes[off + 2] = static_cast<uint8_t>((val >> 16) & 0xFF);
    bytes[off + 3] = static_cast<uint8_t>((val >> 24) & 0xFF);
  };
  std::fill(bytes + d, bytes + d + kExpandedRoomMetadataSize, 0);
  std::copy(kExpandedRoomMetadataMagic.begin(),
            kExpandedRoomMetadataMagic.end(), bytes + d);
  bytes[d + 4] = 0x02;
  bytes[d + 6] = kMaxOosrV2DungeonRooms & 0xFF;
  bytes[d + 7] = kMaxOosrV2DungeonRooms >> 8;
  write_le32(d + 0x08, kOosrV1SpritePointersSnes);
  write_le32(d + 0x0C, kOosrV1MessageIdsSnes);
  bytes[d + 0x10] = 0xFF;
  bytes[d + 0x12] = kOosrV2RoomBase & 0xFF;
  bytes[d + 0x13] = kOosrV2RoomBase >> 8;
  write_le32(d + 0x14, kOosrV2HeaderPointersSnes);
  write_le32(d + 0x18, kOosrV2SpritePointersSnes);
  write_le32(d + 0x1C, kOosrV2MessageIdsSnes);

  ASSERT_EQ(ResolveRoomCount(rom.vector()), kMaxOosrV2DungeonRooms);
  ASSERT_EQ(ResolveContiguousRoomCount(rom.vector()), kMaxOosrV1DungeonRooms);

  const CustomCollisionMap r25_big = MakeRunMap(100, 120, 0xB0);
  const CustomCollisionMap r26 = MakeRunMap(300, 80, 0xB1);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, r25_big).ok());
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x26, r26).ok());
  // Confirm non-zero payload bytes live at 0x128450 (slot 0x140 if misread).
  ASSERT_EQ(rom.vector()[kCustomCollisionDataPosition], 0xF0);
  ASSERT_EQ(rom.vector()[kCustomCollisionDataPosition + 1], 0xF0);

  const CustomCollisionMap r25_small = MakeRunMap(100, 12, 0xB0);
  ASSERT_TRUE(WriteTrackCollision(&rom, 0x25, r25_small).ok());

  const auto before = AnalyzeCustomCollisionBank(rom.vector());
  ASSERT_TRUE(before.ok()) << before.status();
  EXPECT_GT(before->hole_bytes, 0u);

  const auto stats = CompactCustomCollisionBank(&rom);
  ASSERT_TRUE(stats.ok()) << stats.status();
  EXPECT_TRUE(stats->compacted);
  EXPECT_EQ(stats->hole_bytes, 0u);
  EXPECT_GT(stats->bytes_reclaimed, 0u);

  const auto loaded25 = LoadCustomCollisionMap(&rom, 0x25);
  ASSERT_TRUE(loaded25.ok()) << loaded25.status();
  EXPECT_EQ(*loaded25, r25_small);
  const auto loaded26 = LoadCustomCollisionMap(&rom, 0x26);
  ASSERT_TRUE(loaded26.ok()) << loaded26.status();
  EXPECT_EQ(*loaded26, r26);
}

}  // namespace
}  // namespace yaze::zelda3
