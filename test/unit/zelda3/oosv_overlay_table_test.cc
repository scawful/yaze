#include "zelda3/overworld/oosv_overlay_table.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "rom/rom.h"
#include "unit/zelda3/overworld_allocation_test_rom.h"
#include "zelda3/overworld/overworld_allocation.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {
namespace {

constexpr uint32_t kHighTableSnes = 0x5DE020u;
constexpr uint32_t kLowTableSnes = 0x5DE050u;
constexpr uint32_t kProfilesSnes = 0x5DE080u;
constexpr uint32_t kHighTablePc = 0x2EE020u;
constexpr uint32_t kLowTablePc = 0x2EE050u;
constexpr uint32_t kProfilesPc = 0x2EE080u;
constexpr uint32_t kStreamsBaseSnes = 0x5DE100u;
constexpr uint32_t kStreamsBasePc = 0x2EE100u;

void WriteLe16(std::vector<uint8_t>& d, size_t offset, uint16_t value) {
  d[offset] = static_cast<uint8_t>(value & 0xFFu);
  d[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

void WriteLe24(std::vector<uint8_t>& d, size_t offset, uint32_t value) {
  d[offset] = static_cast<uint8_t>(value & 0xFFu);
  d[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  d[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
}

// Stamps a valid OOSV v1 table at $5D:E000 (PC 0x2EE000) matching the
// finalized Phase 1 layout: 16 slots ($90-$9F), populated $93-$97 and $9C-$9F
// (with $97 and $9D sharing deduped streams), spare slots $90-$92 and $98-$9B.
void StampValidOosvV1(std::vector<uint8_t>& rom) {
  if (rom.size() < 0x300000) {
    rom.resize(0x300000, 0x00);
  }

  std::memcpy(rom.data() + kOosvHeaderPc, "OOSV", 4);
  WriteLe16(rom, kOosvHeaderPc + 0x04, kOosvSupportedVersion);
  WriteLe16(rom, kOosvHeaderPc + 0x06, kOosvDefaultSlotCount);
  WriteLe16(rom, kOosvHeaderPc + 0x08, kOosvDefaultBaseOverlayId);
  WriteLe16(rom, kOosvHeaderPc + 0x0A, kOosvProfileSize);
  WriteLe16(rom, kOosvHeaderPc + 0x0C, kOosvFlagMap32Relocated);
  WriteLe16(rom, kOosvHeaderPc + 0x0E, 0);
  WriteLe24(rom, kOosvHeaderPc + 0x10, kHighTableSnes);
  rom[kOosvHeaderPc + 0x13] = 0x00;
  WriteLe24(rom, kOosvHeaderPc + 0x14, kLowTableSnes);
  rom[kOosvHeaderPc + 0x17] = 0x00;
  WriteLe24(rom, kOosvHeaderPc + 0x18, kProfilesSnes);
  rom[kOosvHeaderPc + 0x1B] = 0x00;

  // LC-LZ2 streams at $5D:E100+:
  //   stream 0 (high = 0x01 x 256): {0xE4, 0xFF, 0x01, 0xFF}
  //   stream 1 (low  = 0x23 x 256): {0xE4, 0xFF, 0x23, 0xFF}
  //   stream 2 (high = 0x00 x 256): {0xE4, 0xFF, 0x00, 0xFF}
  //   stream 3 (low  = 0x00..0xFF): {0xEC, 0xFF, 0x00, 0xFF}
  const std::array<uint8_t, 4> high_const = {0xE4, 0xFF, 0x01, 0xFF};
  const std::array<uint8_t, 4> low_const = {0xE4, 0xFF, 0x23, 0xFF};
  const std::array<uint8_t, 4> high_zero = {0xE4, 0xFF, 0x00, 0xFF};
  const std::array<uint8_t, 4> low_ramp = {0xEC, 0xFF, 0x00, 0xFF};

  std::copy(high_const.begin(), high_const.end(),
            rom.begin() + kStreamsBasePc + 0x00);
  std::copy(low_const.begin(), low_const.end(),
            rom.begin() + kStreamsBasePc + 0x10);
  std::copy(high_zero.begin(), high_zero.end(),
            rom.begin() + kStreamsBasePc + 0x20);
  std::copy(low_ramp.begin(), low_ramp.end(),
            rom.begin() + kStreamsBasePc + 0x30);

  const std::array<uint16_t, 9> populated_ids = {0x93, 0x94, 0x95, 0x96, 0x97,
                                                 0x9C, 0x9D, 0x9E, 0x9F};
  for (uint16_t id : populated_ids) {
    const uint16_t slot = static_cast<uint16_t>(id - kOosvDefaultBaseOverlayId);
    const bool use_dedup_fog = (id == 0x97 || id == 0x9D);
    const uint32_t hi_snes = kStreamsBaseSnes + (use_dedup_fog ? 0x20u : 0x00u);
    const uint32_t lo_snes = kStreamsBaseSnes + (use_dedup_fog ? 0x30u : 0x10u);
    WriteLe24(rom, kHighTablePc + slot * 3, hi_snes);
    WriteLe24(rom, kLowTablePc + slot * 3, lo_snes);

    const size_t p_off = kProfilesPc + static_cast<size_t>(slot) * 8;
    const bool is_backdrop =
        (id == 0x94 || id == 0x95 || id == 0x96 || id == 0x9C);
    rom[p_off + 0] = is_backdrop ? 0x20 : 0x72;  // cgadsub
    rom[p_off + 1] = 0x02;                       // cgwsel
    rom[p_off + 2] = 0x00;                       // scroll_mode
    rom[p_off + 3] = 0x00;                       // drift_vx
    rom[p_off + 4] = 0x00;                       // drift_vy
    rom[p_off + 5] = 0x00;                       // hdma_preset
    rom[p_off + 6] = 0x00;                       // coldata_preset
    rom[p_off + 7] =
        static_cast<uint8_t>(kOosvProfileFlagPopulated |
                             (is_backdrop ? kOosvProfileFlagBackdropOnly : 0));
  }
}

TEST(OosvOverlayTableTest, AbsentMagicReturnsNulloptForVanillaAndLegacyRoms) {
  std::vector<uint8_t> vanilla_1mb(0x100000, 0x00);
  EXPECT_FALSE(HasOosvMagic(vanilla_1mb));
  auto vanilla_res = InspectOosvHeader(vanilla_1mb);
  ASSERT_TRUE(vanilla_res.ok()) << vanilla_res.status();
  EXPECT_FALSE(vanilla_res->has_value());

  std::vector<uint8_t> legacy_3mb(0x300000, 0x00);
  EXPECT_FALSE(HasOosvMagic(legacy_3mb));
  auto legacy_res = InspectOosvHeader(legacy_3mb);
  ASSERT_TRUE(legacy_res.ok()) << legacy_res.status();
  EXPECT_FALSE(legacy_res->has_value());
}

TEST(OosvOverlayTableTest, ParsesValidHeaderPointersProfilesAndDecodesMap32) {
  std::vector<uint8_t> rom_bytes;
  StampValidOosvV1(rom_bytes);

  EXPECT_TRUE(HasOosvMagic(rom_bytes));
  auto header_or = InspectOosvHeader(rom_bytes);
  ASSERT_TRUE(header_or.ok()) << header_or.status();
  ASSERT_TRUE(header_or->has_value());

  const OosvOverlayHeader& header = **header_or;
  EXPECT_TRUE(header.present);
  EXPECT_TRUE(header.relocated_active());
  EXPECT_FALSE(header.profiles_active());
  EXPECT_EQ(header.version, 1);
  EXPECT_EQ(header.slot_count, 16);
  EXPECT_EQ(header.base_overlay_id, 0x0090);
  EXPECT_EQ(header.profile_stride, 8);
  EXPECT_EQ(header.map32_high_ptrs_pc, kHighTablePc);
  EXPECT_EQ(header.map32_low_ptrs_pc, kLowTablePc);
  EXPECT_EQ(header.profiles_ptr_pc, kProfilesPc);

  // Spare slots ($90-$92, $98-$9B) are unpopulated.
  for (uint16_t spare : {0x90, 0x91, 0x92, 0x98, 0x99, 0x9A, 0x9B}) {
    EXPECT_EQ(header.FindEntry(spare), nullptr)
        << "slot 0x" << std::hex << spare;
    EXPECT_FALSE(header.HasRelocatedOverlay(spare));
  }

  // Populated slots ($93-$97, $9C-$9F) resolve with expected pointers & profiles.
  const auto* entry_94 = header.FindEntry(0x94);
  ASSERT_NE(entry_94, nullptr);
  EXPECT_EQ(entry_94->high_pc, kStreamsBasePc + 0x00);
  EXPECT_EQ(entry_94->low_pc, kStreamsBasePc + 0x10);
  EXPECT_TRUE(entry_94->profile.is_populated());
  EXPECT_TRUE(entry_94->profile.is_backdrop_only());
  EXPECT_EQ(SubscreenOverlayScreen(0x0094, &header), 0x94);
  EXPECT_TRUE(IsBackgroundSubscreenOverlay(0x0094, &header));

  // $97 and $9D share deduped streams.
  const auto* entry_97 = header.FindEntry(0x97);
  const auto* entry_9d = header.FindEntry(0x9D);
  ASSERT_NE(entry_97, nullptr);
  ASSERT_NE(entry_9d, nullptr);
  EXPECT_EQ(entry_97->high_pc, entry_9d->high_pc);
  EXPECT_EQ(entry_97->low_pc, entry_9d->low_pc);
  EXPECT_FALSE(IsBackgroundSubscreenOverlay(0x0097, &header));

  // Decode Map32 Tile32 grids.
  auto decoded_94 = DecodeOosvOverlayTile32(rom_bytes, *entry_94);
  ASSERT_TRUE(decoded_94.ok()) << decoded_94.status();
  EXPECT_EQ((*decoded_94)[0], 0x0123);
  EXPECT_EQ((*decoded_94)[255], 0x0123);

  auto decoded_9d = DecodeOosvOverlayTile32(rom_bytes, *entry_9d);
  ASSERT_TRUE(decoded_9d.ok()) << decoded_9d.status();
  EXPECT_EQ((*decoded_9d)[0], 0x0000);
  EXPECT_EQ((*decoded_9d)[42], 0x002A);
  EXPECT_EQ((*decoded_9d)[255], 0x00FF);
}

TEST(OosvOverlayTableTest, RelocatedSourceNeverFallsThroughToPlayablePage) {
  OosvOverlayHeader header;
  header.present = true;
  header.flags = kOosvFlagMap32Relocated | kOosvFlagProfilesActive;
  header.base_overlay_id = 0x94;
  header.entries.resize(2);
  header.slot_count = 2;
  for (const uint16_t id : {0x94, 0x95}) {
    auto& slot = header.entries[id - header.base_overlay_id];
    slot.overlay_id = id;
    EXPECT_FALSE(HasSubscreenSource(&header, id, id, 192));
    EXPECT_TRUE(HasSubscreenSource(&header, id, 1, 192));
    slot.populated = true;
    slot.profile.flags = kOosvProfileFlagPopulated;
    slot.high_pc = 0x120;
    slot.low_pc = 0x240;
    EXPECT_TRUE(HasSubscreenSource(&header, id, id, 192));
    for (int i = 0; i < 5; ++i) {
      auto broken = header;
      auto& entry = broken.entries[id - header.base_overlay_id];
      if (i == 0) broken.flags = kOosvFlagMap32Relocated;
      if (i == 1) entry.profile.flags = 0;
      if (i == 2) entry.high_pc = 0;
      if (i == 3) entry.low_pc = 0;
      if (i == 4) entry.overlay_id++;
      EXPECT_FALSE(IsOosvOverlayReady(&broken, id));
      EXPECT_FALSE(HasSubscreenSource(&broken, id, 1, 192));
    }
  }
  EXPECT_FALSE(HasSubscreenSource(nullptr, 0xFF, 1, 192));
  EXPECT_FALSE(HasSubscreenSource(nullptr, 0x94, -1, 192));
  EXPECT_FALSE(HasSubscreenSource(nullptr, 0x94, 1, 128));
}

TEST(OosvOverlayTableTest, PlacementUsesLoadedProfileAndExplicitOverride) {
  using P = SubscreenLayerPlacement;
  OosvOverlayHeader header;
  header.present = true;
  header.flags = kOosvFlagMap32Relocated | kOosvFlagProfilesActive;
  header.base_overlay_id = 0x94;
  header.entries.resize(4);
  header.slot_count = 4;
  for (const uint16_t id : {0x94, 0x97}) {
    const bool legacy = IsBackgroundSubscreenOverlay(id);
    auto& entry = header.entries[id - header.base_overlay_id];
    entry.overlay_id = id;
    entry.populated = true;
    entry.profile.flags = kOosvProfileFlagPopulated |
                          (legacy ? 0 : kOosvProfileFlagBackdropOnly);
    EXPECT_EQ(ResolveSubscreenLayerIsBackground(id, P::kAuto, &header), !legacy);
    EXPECT_TRUE(ResolveSubscreenLayerIsBackground(id, P::kBackground, &header));
    EXPECT_FALSE(ResolveSubscreenLayerIsBackground(id, P::kForeground, &header));
    EXPECT_EQ(ResolveSubscreenLayerIsBackground(id, P::kAuto), legacy);
    entry.profile.flags ^= kOosvProfileFlagBackdropOnly;
    EXPECT_EQ(ResolveSubscreenLayerIsBackground(id, P::kAuto, &header), legacy);
    entry.profile.flags = 0;
    EXPECT_EQ(ResolveSubscreenLayerIsBackground(id, P::kAuto, &header), legacy);
    entry.populated = false;
    EXPECT_FALSE(header.HasRelocatedOverlay(id));
  }
  EXPECT_EQ(SubscreenOverlayScreen(0xFF, &header), -1);
}

TEST(OosvOverlayTableTest, FailsClosedOnMalformedHeader) {
  std::vector<uint8_t> rom_bytes;
  StampValidOosvV1(rom_bytes);

  // Unsupported version.
  {
    auto bad = rom_bytes;
    WriteLe16(bad, kOosvHeaderPc + 0x04, 2);
    EXPECT_FALSE(InspectOosvHeader(bad).ok());
  }

  // Unsupported profile_stride.
  {
    auto bad = rom_bytes;
    WriteLe16(bad, kOosvHeaderPc + 0x0A, 12);
    EXPECT_FALSE(InspectOosvHeader(bad).ok());
  }

  // Half-populated slot (high ptr set, low ptr cleared).
  {
    auto bad = rom_bytes;
    const uint16_t slot = 0x94 - kOosvDefaultBaseOverlayId;
    WriteLe24(bad, kLowTablePc + slot * 3, 0x000000);
    EXPECT_FALSE(InspectOosvHeader(bad).ok());
  }
}

TEST(OosvOverlayTableTest, AllocationPermitsReclaimedOverlaySlotsUnderOosvV1) {
  // Baseline ZS v3 ROM without OOSV v1: $93-$97, $9D-$9F are blocked as
  // overlay donors (either by kZsCodeOverlayIds or OverlayTable users).
  auto legacy_bytes = test::BuildOverworldAllocationTestRom(/*zs_v3=*/true);
  Rom legacy_rom;
  ASSERT_TRUE(legacy_rom.LoadFromData(legacy_bytes).ok());
  auto legacy_report = BuildOverworldAllocationReport(&legacy_rom);
  ASSERT_TRUE(legacy_report.ok()) << legacy_report.status();

  EXPECT_TRUE(legacy_report->areas[0x94].overlay_named_in_code);
  EXPECT_TRUE(legacy_report->areas[0x97].overlay_users ==
              std::vector<int>{0x80});
  EXPECT_TRUE(legacy_report->areas[0x9D].overlay_named_in_code);
  EXPECT_TRUE(legacy_report->areas[0x9E].overlay_named_in_code);
  EXPECT_TRUE(legacy_report->areas[0x9F].overlay_named_in_code);
  for (int id : {0x93, 0x94, 0x95, 0x96, 0x97, 0x9D, 0x9E, 0x9F}) {
    EXPECT_TRUE(legacy_report->areas[id].used)
        << "legacy ROM should mark 0x" << std::hex << id << " as used";
  }

  // Same ROM with OOSV v1 stamped at $5D:E000: relocated overlay slots
  // $93-$97, $9D-$9F are no longer consumed as overlay donors and are
  // permitted as playable Special Overworld screens.
  auto oosv_bytes = legacy_bytes;
  StampValidOosvV1(oosv_bytes);
  Rom oosv_rom;
  ASSERT_TRUE(oosv_rom.LoadFromData(oosv_bytes).ok());
  auto oosv_report = BuildOverworldAllocationReport(&oosv_rom);
  ASSERT_TRUE(oosv_report.ok()) << oosv_report.status();

  for (int id : {0x93, 0x94, 0x95, 0x96, 0x97, 0x9D, 0x9E, 0x9F}) {
    const AreaAllocation& area = oosv_report->areas[id];
    EXPECT_FALSE(area.overlay_named_in_code)
        << "OOSV v1 ROM should clear overlay_named_in_code for 0x" << std::hex
        << id;
    EXPECT_TRUE(area.overlay_users.empty())
        << "OOSV v1 ROM should clear overlay_users for 0x" << std::hex << id;
    EXPECT_FALSE(area.used)
        << "OOSV v1 ROM should permit blank reclaimed slot 0x" << std::hex << id
        << " as free/playable";
  }
  EXPECT_TRUE(oosv_report->oosv_aliases.empty());
  const std::string clean_json =
      OverworldAllocationToJson(*oosv_report, nullptr);
  EXPECT_EQ(clean_json.find("\"oosv_aliases\""), std::string::npos);
}

TEST(OosvOverlayTableTest, DetectsPhysicalMapAliasesAndProtectsAllocation) {
  auto alias_bytes = test::BuildOverworldAllocationTestRom(/*zs_v3=*/true);
  StampValidOosvV1(alias_bytes);

  // Give map $94 its own distinct low stream so alias assertions stay exact,
  // and point OOSV slot $94's low plane directly at it (b110-style alias).
  constexpr uint32_t kDedicated94LowPc = 0x058040u;
  const std::array<uint8_t, 4> blank_stream = {0xE4, 0xFF, 0x00, 0xFF};
  std::copy(blank_stream.begin(), blank_stream.end(),
            alias_bytes.begin() + kDedicated94LowPc);
  test::TestWriteLong(alias_bytes, 0x17B2D + 0x94 * 3,
                      test::TestPcToSnes(kDedicated94LowPc));
  WriteLe24(alias_bytes, kLowTablePc + (0x94 - kOosvDefaultBaseOverlayId) * 3,
            test::TestPcToSnes(kDedicated94LowPc));

  // Cross-plane interior alias: point OOSV slot $96 high plane inside map
  // $80's low stream [0x058010, 0x058014).
  WriteLe24(alias_bytes, kHighTablePc + (0x96 - kOosvDefaultBaseOverlayId) * 3,
            test::TestPcToSnes(test::kTestContentLowStreamPc + 1));

  Rom alias_rom;
  ASSERT_TRUE(alias_rom.LoadFromData(alias_bytes).ok());
  auto report = BuildOverworldAllocationReport(&alias_rom);
  ASSERT_TRUE(report.ok()) << report.status();

  EXPECT_TRUE(IsOosvOverlayAliased(0x94, report->oosv_aliases));
  EXPECT_TRUE(IsOosvOverlayAliased(0x96, report->oosv_aliases));
  // Unaffected cleanly relocated slot $95 stays free.
  EXPECT_FALSE(IsOosvOverlayAliased(0x95, report->oosv_aliases));
  EXPECT_FALSE(report->areas[0x95].overlay_named_in_code);
  EXPECT_FALSE(report->areas[0x95].used);
  EXPECT_TRUE(report->areas[0x95].oosv_alias_maps.empty());

  // Aliased slot $94 retains its code reservation and reports explicit map.
  EXPECT_TRUE(report->areas[0x94].overlay_named_in_code);
  EXPECT_TRUE(report->areas[0x94].used);
  EXPECT_EQ(report->areas[0x94].oosv_alias_maps, std::vector<int>{0x94});
  EXPECT_TRUE(report->areas[0x96].overlay_named_in_code);
  EXPECT_TRUE(report->areas[0x96].used);
  EXPECT_NE(std::find(report->areas[0x96].oosv_alias_maps.begin(),
                      report->areas[0x96].oosv_alias_maps.end(), 0x80),
            report->areas[0x96].oosv_alias_maps.end());

  const std::string json = OverworldAllocationToJson(*report, nullptr);
  EXPECT_NE(json.find("\"oosv_aliases\""), std::string::npos);
  EXPECT_NE(json.find("\"oosv_alias_maps\""), std::string::npos);
  const std::string text = FormatOverworldAllocationText(*report, nullptr);
  EXPECT_NE(text.find("OOSV aliases"), std::string::npos);
  EXPECT_NE(text.find("overlay $94 -> map $94 (low)"), std::string::npos);
}

}  // namespace
}  // namespace yaze::zelda3
