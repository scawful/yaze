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
  // Freed span is zero-filled.
  for (uint32_t i = stats->high_water_pc; i < before->high_water_pc; ++i) {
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

}  // namespace
}  // namespace yaze::zelda3
