#include "rom/expanded_overworld_old_table_audit.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "cli/handlers/game/overworld_expanded_table_audit_commands.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "gtest/gtest.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/native_overworld_storage.h"
#include "rom/rom.h"

namespace yaze {
namespace {

using test::native_overworld::NativeDirectoryFixture;

// Copies every present family's current rows into its old table so the audit
// starts clean. Old tables sit outside the directory, so no reseal is needed.
void AlignOldTables(std::vector<uint8_t>* bytes) {
  const auto audit = rom::AuditLyraOldTables(bytes->data(), bytes->size());
  ASSERT_TRUE(audit.ok()) << audit.status();
  for (const auto& result : audit->families) {
    if (!result.present)
      continue;
    const auto& family = *result.family;
    for (uint32_t map = family.first_map;
         map < family.first_map + family.map_count; ++map) {
      std::copy_n(bytes->begin() + result.current_pc + map * result.stride,
                  result.stride,
                  bytes->begin() + family.old_pc +
                      (map - family.first_map) * result.stride);
    }
  }
}

size_t CurrentPc(const std::vector<uint8_t>& bytes, uint16_t table_id,
                 uint16_t map) {
  const auto layout = rom::InspectLyraLayout(bytes.data(), bytes.size());
  for (const auto& e : layout.entries) {
    if (e.id == table_id)
      return e.pc_address + map * e.stride;
  }
  ADD_FAILURE() << "missing entry " << table_id;
  return 0;
}

constexpr uint16_t kMap = 0x5A;
constexpr size_t kOldGfx = 0x140480 + kMap * 8;
constexpr size_t kOldAreaGfx = 0x7C9C + kMap;
constexpr size_t kOldPaletteSet = 0x4C635 + kMap;

TEST(LyraOldTableAuditTest, FamiliesMatchNativeMirrorStorage) {
  for (const auto& family : rom::kLyraDualReadFamilies) {
    SCOPED_TRACE(family.name);
    bool found = false;
    auto check = [&](const auto& table) {
      for (const auto& storage : table) {
        if (storage.id != family.table_id || storage.native_pc == 0)
          continue;
        found = true;
        EXPECT_EQ(storage.native_pc, family.old_pc);
        EXPECT_EQ(storage.native_first, family.first_map);
        EXPECT_EQ(storage.native_count, family.map_count);
      }
    };
    check(rom::internal::kProperties);
    check(rom::internal::kOtherNativeStorage);
    EXPECT_TRUE(found);
  }
}

TEST(LyraOldTableAuditTest, ReportsOnlyRowsThatDiffer) {
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    NativeDirectoryFixture fixture(capacity);
    auto& bytes = fixture.bytes;
    ASSERT_NO_FATAL_FAILURE(AlignOldTables(&bytes));

    auto clean = rom::AuditLyraOldTables(bytes.data(), bytes.size());
    ASSERT_TRUE(clean.ok()) << clean.status();
    EXPECT_EQ(clean->missing_families, 0);
    EXPECT_TRUE(clean->mismatches.empty());
    EXPECT_GT(clean->compared_rows, 0);

    // The 2026-11-22 $5A case: current rows edited, old rows left behind.
    bytes[kOldGfx + 4] ^= 0xFF;
    bytes[kOldGfx + 5] ^= 0xFF;
    bytes[kOldPaletteSet] ^= 0x01;

    auto drift = rom::AuditLyraOldTables(bytes.data(), bytes.size());
    ASSERT_TRUE(drift.ok()) << drift.status();
    ASSERT_EQ(drift->mismatches.size(), 2u);
    for (const auto& m : drift->mismatches) {
      EXPECT_EQ(m.map_id, kMap);
      EXPECT_NE(m.old_bytes, m.current_bytes);
    }
    const auto& gfx =
        *std::find_if(drift->mismatches.begin(), drift->mismatches.end(),
                      [](const auto& m) { return m.family->table_id == 6; });
    EXPECT_EQ(gfx.old_pc, kOldGfx);
    EXPECT_EQ(gfx.current_pc, CurrentPc(bytes, 6, kMap));
    ASSERT_EQ(gfx.old_bytes.size(), 8u);
    EXPECT_TRUE(std::equal(gfx.old_bytes.begin(), gfx.old_bytes.begin() + 4,
                           gfx.current_bytes.begin()));

    auto other_map =
        rom::AuditLyraOldTables(bytes.data(), bytes.size(), uint16_t{kMap + 1});
    ASSERT_TRUE(other_map.ok());
    EXPECT_TRUE(other_map->mismatches.empty());
    // special_entry_gfx covers $80-$9F only.
    EXPECT_EQ(other_map->compared_rows,
              static_cast<int>(rom::kLyraDualReadFamilies.size()) - 1);

    auto tail =
        rom::AuditLyraOldTables(bytes.data(), bytes.size(), uint16_t{0xA5});
    ASSERT_TRUE(tail.ok());
    EXPECT_EQ(tail->compared_rows, 0);
  }
}

TEST(LyraOldTableAuditTest, RejectsImageWithoutNativeDirectory) {
  std::vector<uint8_t> bytes(0x200000, 0);
  EXPECT_FALSE(rom::AuditLyraOldTables(bytes.data(), bytes.size()).ok());
  EXPECT_FALSE(rom::AuditLyraOldTables(nullptr, 0).ok());
}

// LT-2: a yaze save of entry 6/26/31 for a map < $A0 writes the old row the
// game reads, so the audit stays clean after the seal.
TEST(LyraOldTableAuditTest, SealMirrorsGraphicsRowsForEarlyMaps) {
  for (uint16_t capacity : {160, 192}) {
    SCOPED_TRACE(capacity);
    NativeDirectoryFixture fixture(capacity);
    ASSERT_NO_FATAL_FAILURE(AlignOldTables(&fixture.bytes));
    const auto original = fixture.bytes;

    std::vector<uint8_t> gfx(8);
    const size_t gfx_cur = CurrentPc(original, 6, kMap);
    for (int i = 0; i < 8; ++i)
      gfx[i] = original[gfx_cur + i] ^ static_cast<uint8_t>(0x11 * (i + 1));
    const uint8_t area_gfx = original[CurrentPc(original, 26, kMap)] ^ 0x5A;
    const uint8_t palette_set = original[CurrentPc(original, 31, kMap)] ^ 0x0E;
    std::vector<rom::NativeOverworldPropertyEdit> edits = {
        {6, kMap, gfx}, {26, kMap, {area_gfx}}, {31, kMap, {palette_set}}};

    auto saved = rom::SealNativeOverworldTerrain(original, original, edits);
    ASSERT_TRUE(saved.ok()) << saved.status();
    EXPECT_EQ(rom::InspectLyraLayout(saved->data(), saved->size()).presence,
              rom::LyraLayoutPresence::kValid);
    EXPECT_TRUE(std::equal(gfx.begin(), gfx.end(), saved->begin() + kOldGfx));
    EXPECT_EQ((*saved)[kOldAreaGfx], area_gfx);
    EXPECT_EQ((*saved)[kOldPaletteSet], palette_set);
    EXPECT_EQ((*saved)[CurrentPc(*saved, 26, kMap)], area_gfx);
    EXPECT_EQ((*saved)[CurrentPc(*saved, 31, kMap)], palette_set);

    auto audit = rom::AuditLyraOldTables(saved->data(), saved->size());
    ASSERT_TRUE(audit.ok()) << audit.status();
    EXPECT_TRUE(audit->mismatches.empty());

    if (capacity == 192) {
      // Tail maps have no old row; the seal must leave the old tables alone.
      const uint8_t tail_value = (*saved)[CurrentPc(*saved, 26, 0xA5)] ^ 0x33;
      const std::vector<rom::NativeOverworldPropertyEdit> tail_edits = {
          {26, 0xA5, {tail_value}}};
      auto tail = rom::SealNativeOverworldTerrain(*saved, *saved, tail_edits);
      ASSERT_TRUE(tail.ok()) << tail.status();
      EXPECT_EQ((*tail)[CurrentPc(*tail, 26, 0xA5)], tail_value);
      auto tail_audit = rom::AuditLyraOldTables(tail->data(), tail->size());
      ASSERT_TRUE(tail_audit.ok()) << tail_audit.status();
      EXPECT_TRUE(tail_audit->mismatches.empty());
      for (const auto& result : tail_audit->families) {
        const size_t old_pc = result.family->old_pc;
        const size_t span = result.family->map_count * result.stride;
        EXPECT_TRUE(std::equal(saved->begin() + old_pc,
                               saved->begin() + old_pc + span,
                               tail->begin() + old_pc))
            << result.family->name;
      }
    }
  }
}

TEST(LyraOldTableAuditTest, CommandPrintsJsonAndFailsOnDrift) {
  NativeDirectoryFixture fixture(160);
  ASSERT_NO_FATAL_FAILURE(AlignOldTables(&fixture.bytes));

  {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
    cli::handlers::OverworldLyraTableAuditCommandHandler handler;
    std::string output;
    const auto status = handler.Run({"--map=0x5A"}, &rom, &output);
    ASSERT_TRUE(status.ok()) << status << "\n" << output;
    const auto json = nlohmann::json::parse(output);
    EXPECT_EQ(json["map"], "0x5A");
    EXPECT_EQ(json["mismatch_count"], 0);
    EXPECT_EQ(json["missing_family_count"], 0);
    EXPECT_EQ(json["families"].size(), rom::kLyraDualReadFamilies.size());
  }

  fixture.bytes[kOldGfx + 4] ^= 0xFF;
  fixture.bytes[kOldGfx + 5] ^= 0xFF;
  fixture.bytes[kOldPaletteSet] ^= 0x01;
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  cli::handlers::OverworldLyraTableAuditCommandHandler handler;
  std::string output;
  const auto status = handler.Run(std::vector<std::string>{}, &rom, &output);
  EXPECT_FALSE(status.ok());
  const auto json = nlohmann::json::parse(output);
  EXPECT_EQ(json["mismatch_count"], 2);
  ASSERT_EQ(json["mismatches"].size(), 2u);
  for (const auto& m : json["mismatches"])
    EXPECT_EQ(m["map"], "0x5A");
  const auto& gfx = json["mismatches"][0]["family"] == "gfx"
                        ? json["mismatches"][0]
                        : json["mismatches"][1];
  EXPECT_EQ(gfx["old_pc"], "0x140750");
  EXPECT_EQ(gfx["differing_slots"], nlohmann::json({"4", "5"}));

  std::string bad;
  EXPECT_FALSE(handler.Run({"--map=0xZZ"}, &rom, &bad).ok());
}

}  // namespace
}  // namespace yaze
