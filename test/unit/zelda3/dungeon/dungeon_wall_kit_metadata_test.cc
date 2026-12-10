#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/compression.h"
#include "gtest/gtest.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_wall_profile.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/object_tile_editor.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_png.h"
#include "zelda3/graphics/resolved_graphics_context.h"

namespace yaze::zelda3 {
namespace {

constexpr uint32_t LoRomPc(uint32_t snes) {
  return ((snes >> 16) & 0x7Fu) * 0x8000u + (snes & 0x7FFFu);
}

void PutLe(std::vector<uint8_t>& buf, uint32_t pc, uint32_t val, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    buf[pc + static_cast<size_t>(i)] =
        static_cast<uint8_t>((val >> (8 * i)) & 0xFFu);
  }
}

void PutSnesLe(std::vector<uint8_t>& buf, uint32_t snes, uint32_t val,
               int bytes) {
  PutLe(buf, LoRomPc(snes), val, bytes);
}

struct SyntheticWallKitLayout {
  uint8_t bank = 0x30;
  uint16_t room_count = 0x128;
  uint8_t class_count = 42;
  uint8_t profile_count = 2;
  uint8_t kit_row_base = 0x19;
  uint8_t routed_kits = 2;

  uint32_t addr(uint16_t off) const {
    return (static_cast<uint32_t>(bank) << 16) | off;
  }

  uint32_t hook_entry() const { return addr(0x8700); }
  uint32_t descriptor() const { return addr(0x8600); }
  uint32_t room_profile() const { return addr(0x8000); }
  uint32_t sub1_class() const { return addr(0x8200); }
  uint32_t sub2_class() const { return addr(0x8300); }
  uint32_t profile_base() const { return addr(0x8340); }
  uint32_t slot_src() const { return addr(0x8360); }
  uint32_t slot_len() const { return addr(0x8420); }
  uint32_t data() const { return addr(0x8500); }
  uint32_t profile_blockset() const { return addr(0x85C0); }
  uint32_t profile_palette() const { return addr(0x85D0); }
  uint32_t kit_high_palette() const { return addr(0x8800); }
};

std::vector<uint8_t> BuildSyntheticWallKitRom(
    const SyntheticWallKitLayout& layout = {}) {
  std::vector<uint8_t> buf(0x200000, 0);

  // Palette-half dispatch hook at $00:E636 -> JML hook_entry.
  PutLe(buf, DungeonWallKitMetadata::kDispatchPc, 0x5C, 1);
  PutLe(buf, DungeonWallKitMetadata::kDispatchPc + 1, layout.hook_entry(), 3);

  // Hook header: BRA +8, "WKPM", version 1, dl descriptor.
  PutSnesLe(buf, layout.hook_entry(), 0x0880, 2);
  std::copy_n("WKPM", 4, buf.begin() + LoRomPc(layout.hook_entry() + 2));
  PutSnesLe(buf, layout.hook_entry() + 6, 1, 1);
  PutSnesLe(buf, layout.hook_entry() + 7, layout.descriptor(), 3);

  // WSR1 descriptor.
  std::copy_n("WSR1", 4, buf.begin() + LoRomPc(layout.descriptor()));
  PutSnesLe(buf, layout.descriptor() + 4, layout.room_count, 2);
  PutSnesLe(buf, layout.descriptor() + 6, layout.class_count, 1);
  PutSnesLe(buf, layout.descriptor() + 7, layout.profile_count, 1);
  PutSnesLe(buf, layout.descriptor() + 8, layout.kit_row_base, 1);
  PutSnesLe(buf, layout.descriptor() + 9, layout.routed_kits, 1);

  const std::array<uint32_t, 10> ptrs = {
      layout.room_profile(),
      layout.sub1_class(),
      layout.sub2_class(),
      layout.profile_base(),
      layout.slot_src(),
      layout.slot_len(),
      layout.data(),
      layout.profile_blockset(),
      layout.profile_palette(),
      layout.kit_high_palette(),
  };
  for (size_t i = 0; i < ptrs.size(); ++i) {
    PutSnesLe(buf, layout.descriptor() + 10 + static_cast<uint32_t>(i * 3),
              ptrs[i], 3);
  }

  // Initialize class tables and slot tables to 0xFF (unmapped/vanilla).
  std::fill_n(buf.begin() + LoRomPc(layout.sub1_class()),
              DungeonWallKitMetadata::kSub1ClassCount, 0xFF);
  std::fill_n(buf.begin() + LoRomPc(layout.sub2_class()),
              DungeonWallKitMetadata::kSub2ClassCount, 0xFF);
  const size_t slot_table_bytes =
      static_cast<size_t>(layout.profile_count) * layout.class_count * 2;
  std::fill_n(buf.begin() + LoRomPc(layout.slot_src()), slot_table_bytes, 0xFF);
  std::fill_n(buf.begin() + LoRomPc(layout.slot_len()), slot_table_bytes, 0xFF);

  // ProfileBase: (p - 1) * class_count * 2.
  for (uint8_t p = 0; p < layout.profile_count; ++p) {
    PutSnesLe(buf, layout.profile_base() + p * 2,
              static_cast<uint32_t>(p) * layout.class_count * 2, 2);
  }

  // Bind rooms:
  //   0x09 -> profile 1 (palette-only override 0x22, blockset kept 0xFF, no words)
  //   0x20 -> profile 2 (kit row 0x19, palette 0x26, slot-6 mask, sub1/diag/sub2)
  //   0x21 -> profile 0 (vanilla)
  PutSnesLe(buf, layout.room_profile() + 0x09, 1, 1);
  if (layout.profile_count >= 2) {
    PutSnesLe(buf, layout.room_profile() + 0x20, 2, 1);
  }

  // Profile 1 overrides: blockset 0xFF (keep header), palette 0x22.
  PutSnesLe(buf, layout.profile_blockset() + 0, 0xFF, 1);
  PutSnesLe(buf, layout.profile_palette() + 0, 0x22, 1);

  if (layout.profile_count >= 2) {
    // Profile 2 overrides: blockset kit_row_base (0x19), palette 0x26.
    PutSnesLe(buf, layout.profile_blockset() + 1, layout.kit_row_base, 1);
    PutSnesLe(buf, layout.profile_palette() + 1, 0x26, 1);

    // Map classes:
    //   class 0 -> subtype 1 object 0x001 (8 words)
    //   class 1 -> subtype 2 object 0x100 (16 words)
    //   class 30 -> subtype 1 diagonal 0x009 (5 words)
    PutSnesLe(buf, layout.sub1_class() + 0x001, 0, 1);
    PutSnesLe(buf, layout.sub2_class() + 0x000, 1, 1);
    PutSnesLe(buf, layout.sub1_class() + 0x009, 30, 1);

    const uint32_t p2_base = static_cast<uint32_t>(layout.class_count) * 2;
    uint32_t data_offset = 0;

    // Class 0 (obj 0x001): 8 words -> span = 14, last = 14.
    for (uint16_t i = 0; i < 8; ++i) {
      PutSnesLe(buf, layout.data() + data_offset + i * 2, 0x1580 + i, 2);
    }
    PutSnesLe(buf, layout.slot_src() + p2_base + 0 * 2, data_offset + 14, 2);
    PutSnesLe(buf, layout.slot_len() + p2_base + 0 * 2, 14, 2);
    data_offset += 16;

    // Class 1 (obj 0x100): 16 words -> span = 30, last = data_offset + 30.
    for (uint16_t i = 0; i < 16; ++i) {
      PutSnesLe(buf, layout.data() + data_offset + i * 2, 0x1590 + i, 2);
    }
    PutSnesLe(buf, layout.slot_src() + p2_base + 1 * 2, data_offset + 30, 2);
    PutSnesLe(buf, layout.slot_len() + p2_base + 1 * 2, 30, 2);
    data_offset += 32;

    // Class 30 (obj 0x009): 5 words -> span = 8, last = data_offset + 8.
    for (uint16_t i = 0; i < 5; ++i) {
      PutSnesLe(buf, layout.data() + data_offset + i * 2, 0x15A0 + i, 2);
    }
    PutSnesLe(buf, layout.slot_src() + p2_base + 30 * 2, data_offset + 8, 2);
    PutSnesLe(buf, layout.slot_len() + p2_base + 30 * 2, 8, 2);
  }

  // Kit 0 (row kit_row_base = 0x19) high-palette mask: tiles 0, 1, 16, 47.
  if (layout.routed_kits >= 1) {
    PutSnesLe(buf, layout.kit_high_palette() + 0, 1, 1);
    PutSnesLe(buf, layout.kit_high_palette() + 1, 1, 1);
    PutSnesLe(buf, layout.kit_high_palette() + 16, 1, 1);
    PutSnesLe(buf, layout.kit_high_palette() + 47, 1, 1);
  }

  return buf;
}

void PopulateDungeonPalettePointerTable(std::vector<uint8_t>& bytes) {
  // Standard 20 dungeon palette pointer entries (offset 2*i -> byte offset i*180).
  for (uint16_t i = 0; i < 20; ++i) {
    PutLe(bytes, kDungeonPalettePointerTable + i * 2,
          static_cast<uint32_t>(i) * kDungeonPaletteBytes, 2);
  }
}

void PopulateMinimalRoomHeader(std::vector<uint8_t>& bytes, int room_id,
                               uint8_t palette_set, uint8_t blockset) {
  // Point kRoomHeaderPointer ($00:B5DD -> PC 0x0035DD? Use LoadRoomHeaderFromRom
  // layout: kRoomHeaderPointerBank = 0xB5E7, kRoomHeaderPointer = 0xB5DD).
  // Put the 296-entry header pointer table at $22:8000 (PC 0x110000), and each
  // 14-byte header at $22:8400 + room_id * 16.
  PutLe(bytes, kRoomHeaderPointer, 0x228000, 3);
  PutLe(bytes, kRoomHeaderPointerBank, 0x22, 1);
  const uint16_t header_addr = static_cast<uint16_t>(0x8400 + room_id * 16);
  PutSnesLe(bytes, 0x228000 + room_id * 2, header_addr, 2);
  const uint32_t header_pc = LoRomPc(0x220000u | header_addr);
  bytes[header_pc + 1] = palette_set;
  bytes[header_pc + 2] = blockset;
}

TEST(DungeonWallKitMetadataTest,
     ReturnsEmptyOnVanillaUninitializedAndSmallRoms) {
  // Empty and undersized ROMs fail cleanly to std::nullopt without crashing.
  for (size_t size :
       {size_t{0}, size_t{64}, DungeonWallKitMetadata::kDispatchPc + 5}) {
    Rom rom;
    if (size > 0) {
      ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(size, 0)).ok());
    }
    auto meta = LoadWallKitMetadata(rom);
    ASSERT_TRUE(meta.ok()) << size << ": " << meta.status();
    EXPECT_FALSE(meta->has_value()) << size;
  }

  // Zero-filled and 0xFF-filled synthetic ROMs return std::nullopt.
  for (uint8_t fill : {uint8_t{0x00}, uint8_t{0xFF}}) {
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, fill)).ok());
    auto meta = LoadWallKitMetadata(rom);
    ASSERT_TRUE(meta.ok()) << meta.status();
    EXPECT_FALSE(meta->has_value());
  }

  // Vanilla $00:E636 dispatch bytes return std::nullopt even if WKPM bytes
  // exist elsewhere in ROM.
  auto bytes = BuildSyntheticWallKitRom();
  const std::array<uint8_t, 6> vanilla = {0xA6, 0x0F, 0xE0, 0x04, 0xB0, 0xF7};
  std::copy(vanilla.begin(), vanilla.end(),
            bytes.begin() + DungeonWallKitMetadata::kDispatchPc);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  auto meta = LoadWallKitMetadata(rom);
  ASSERT_TRUE(meta.ok()) << meta.status();
  EXPECT_FALSE(meta->has_value());
}

TEST(DungeonWallKitMetadataTest,
     ParsesAllWsr1FieldsAndPointersInRelocatedBank) {
  const SyntheticWallKitLayout layout;
  const auto bytes = BuildSyntheticWallKitRom(layout);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto meta_or = LoadWallKitMetadata(rom);
  ASSERT_TRUE(meta_or.ok()) << meta_or.status();
  ASSERT_TRUE(meta_or->has_value());
  const auto& meta = **meta_or;

  EXPECT_EQ(meta.version, 1);
  EXPECT_EQ(meta.hook_entry.snes, layout.hook_entry());
  EXPECT_EQ(meta.hook_entry.pc, LoRomPc(layout.hook_entry()));
  EXPECT_EQ(meta.descriptor.snes, layout.descriptor());
  EXPECT_EQ(meta.descriptor.pc, LoRomPc(layout.descriptor()));
  EXPECT_EQ(meta.room_count, 0x128);
  EXPECT_EQ(meta.class_count, 42);
  EXPECT_EQ(meta.profile_count, 2);
  EXPECT_EQ(meta.kit_row_base, 0x19);
  EXPECT_EQ(meta.routed_kits, 2);

  EXPECT_EQ(meta.room_profile.snes, layout.room_profile());
  EXPECT_EQ(meta.room_profile.pc, LoRomPc(layout.room_profile()));
  EXPECT_EQ(meta.sub1_class.snes, layout.sub1_class());
  EXPECT_EQ(meta.sub2_class.snes, layout.sub2_class());
  EXPECT_EQ(meta.profile_base.snes, layout.profile_base());
  EXPECT_EQ(meta.slot_src.snes, layout.slot_src());
  EXPECT_EQ(meta.slot_len.snes, layout.slot_len());
  EXPECT_EQ(meta.data.snes, layout.data());
  EXPECT_EQ(meta.profile_blockset.snes, layout.profile_blockset());
  EXPECT_EQ(meta.profile_palette.snes, layout.profile_palette());
  EXPECT_EQ(meta.kit_high_palette.snes, layout.kit_high_palette());

  // Unprofiled room 0x21 -> vanilla.
  auto p0 = meta.EffectiveProfileId(rom, 0x21);
  ASSERT_TRUE(p0.ok());
  EXPECT_EQ(*p0, 0);
  auto r0 = meta.ResolveRoom(rom, 0x21);
  ASSERT_TRUE(r0.ok());
  EXPECT_FALSE(r0->has_value());

  // Profile 1 room 0x09 -> palette-only override (0x22), header blockset kept.
  auto p1 = meta.EffectiveProfileId(rom, 0x09);
  ASSERT_TRUE(p1.ok());
  EXPECT_EQ(*p1, 1);
  auto bs1 = meta.EffectiveBlocksetOverride(rom, 1);
  ASSERT_TRUE(bs1.ok());
  EXPECT_FALSE(bs1->has_value());
  auto pal1 = meta.EffectivePaletteOverride(rom, 1);
  ASSERT_TRUE(pal1.ok());
  ASSERT_TRUE(pal1->has_value());
  EXPECT_EQ(**pal1, 0x22);
  auto r1 = meta.ResolveRoom(rom, 0x09, 0x07);
  ASSERT_TRUE(r1.ok());
  ASSERT_TRUE(r1->has_value());
  EXPECT_EQ((*r1)->profile_id, 1);
  EXPECT_EQ((*r1)->blockset, 0xFF);
  EXPECT_EQ((*r1)->palette, 0x22);
  EXPECT_EQ((*r1)->slot6_high_palette, 0u);
  EXPECT_TRUE((*r1)->class_words.empty());

  // Profile 2 room 0x20 -> kit row 0x19, palette 0x26, mask, sub1/diag/sub2.
  auto p2 = meta.EffectiveProfileId(rom, 0x20);
  ASSERT_TRUE(p2.ok());
  EXPECT_EQ(*p2, 2);
  auto bs2 = meta.EffectiveBlocksetOverride(rom, 2);
  ASSERT_TRUE(bs2.ok());
  ASSERT_TRUE(bs2->has_value());
  EXPECT_EQ(**bs2, 0x19);
  auto pal2 = meta.EffectivePaletteOverride(rom, 2);
  ASSERT_TRUE(pal2.ok());
  ASSERT_TRUE(pal2->has_value());
  EXPECT_EQ(**pal2, 0x26);

  const uint64_t expected_mask = (uint64_t{1} << 0) | (uint64_t{1} << 1) |
                                 (uint64_t{1} << 16) | (uint64_t{1} << 47);
  auto mask = meta.LookupSlot6HighPaletteMask(rom, 0x19);
  ASSERT_TRUE(mask.ok());
  EXPECT_EQ(*mask, expected_mask);
  auto no_mask = meta.LookupSlot6HighPaletteMask(rom, 0x0B);
  ASSERT_TRUE(no_mask.ok());
  EXPECT_EQ(*no_mask, 0u);

  auto sub1_words = meta.LookupObjectWords(rom, 2, 0x001);
  ASSERT_TRUE(sub1_words.ok());
  ASSERT_TRUE(sub1_words->has_value());
  EXPECT_EQ((*sub1_words)->size(), 8u);
  EXPECT_EQ((*sub1_words)->front(), 0x1580);
  EXPECT_EQ((*sub1_words)->back(), 0x1587);

  auto sub2_words = meta.LookupObjectWords(rom, 2, 0x100);
  ASSERT_TRUE(sub2_words.ok());
  ASSERT_TRUE(sub2_words->has_value());
  EXPECT_EQ((*sub2_words)->size(), 16u);
  EXPECT_EQ((*sub2_words)->front(), 0x1590);
  EXPECT_EQ((*sub2_words)->back(), 0x159F);

  auto diag_words = meta.LookupObjectWords(rom, 2, 0x009);
  ASSERT_TRUE(diag_words.ok());
  ASSERT_TRUE(diag_words->has_value());
  EXPECT_EQ((*diag_words)->size(), 5u);
  EXPECT_EQ((*diag_words)->front(), 0x15A0);
  EXPECT_EQ((*diag_words)->back(), 0x15A4);

  auto unmapped_words = meta.LookupObjectWords(rom, 2, 0x005);
  ASSERT_TRUE(unmapped_words.ok());
  EXPECT_FALSE(unmapped_words->has_value());

  auto resolved = meta.ResolveRoom(rom, 0x20);
  ASSERT_TRUE(resolved.ok());
  ASSERT_TRUE(resolved->has_value());
  EXPECT_EQ((*resolved)->profile_id, 2);
  EXPECT_EQ((*resolved)->blockset, 0x19);
  EXPECT_EQ((*resolved)->palette, 0x26);
  EXPECT_EQ((*resolved)->slot6_high_palette, expected_mask);
  EXPECT_EQ((*resolved)->class_words.size(), 3u);
  EXPECT_EQ(rom.vector(), bytes);
}

TEST(DungeonWallKitMetadataTest, SupportsZeroRoutedKitsDescriptor) {
  SyntheticWallKitLayout layout;
  layout.profile_count = 1;
  layout.routed_kits = 0;
  const auto bytes = BuildSyntheticWallKitRom(layout);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto meta = LoadWallKitMetadata(rom);
  ASSERT_TRUE(meta.ok()) << meta.status();
  ASSERT_TRUE(meta->has_value());
  EXPECT_EQ((*meta)->routed_kits, 0);

  auto resolved = (*meta)->ResolveRoom(rom, 0x09, 0x19);
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  ASSERT_TRUE(resolved->has_value());
  EXPECT_EQ((*resolved)->profile_id, 1);
  EXPECT_EQ((*resolved)->palette, 0x22);
  EXPECT_EQ((*resolved)->slot6_high_palette, 0u);
}

TEST(DungeonWallKitMetadataTest,
     FailsClosedOnMalformedAndTruncatedDescriptors) {
  const SyntheticWallKitLayout layout;
  enum class Mutation {
    kUnknownDispatchOpcode,
    kWramHookPointer,
    kLowAddrHookPointer,
    kOutOfRomHookPointer,
    kBadBraOpcode,
    kBadWkpmMagic,
    kUnsupportedVersion,
    kBadWsr1Magic,
    kZeroRoomCount,
    kZeroClassCount,
    kZeroProfileCount,
    kKitRowOverflow,
    kWramTablePointer,
    kBankCrossingTablePointer,
  };

  for (Mutation mode : {
           Mutation::kUnknownDispatchOpcode,
           Mutation::kWramHookPointer,
           Mutation::kLowAddrHookPointer,
           Mutation::kOutOfRomHookPointer,
           Mutation::kBadBraOpcode,
           Mutation::kBadWkpmMagic,
           Mutation::kUnsupportedVersion,
           Mutation::kBadWsr1Magic,
           Mutation::kZeroRoomCount,
           Mutation::kZeroClassCount,
           Mutation::kZeroProfileCount,
           Mutation::kKitRowOverflow,
           Mutation::kWramTablePointer,
           Mutation::kBankCrossingTablePointer,
       }) {
    SCOPED_TRACE(static_cast<int>(mode));
    auto bytes = BuildSyntheticWallKitRom(layout);
    switch (mode) {
      case Mutation::kUnknownDispatchOpcode:
        bytes[DungeonWallKitMetadata::kDispatchPc] = 0x22;
        break;
      case Mutation::kWramHookPointer:
        PutLe(bytes, DungeonWallKitMetadata::kDispatchPc + 1, 0x7E8700, 3);
        break;
      case Mutation::kLowAddrHookPointer:
        PutLe(bytes, DungeonWallKitMetadata::kDispatchPc + 1, 0x307000, 3);
        break;
      case Mutation::kOutOfRomHookPointer:
        PutLe(bytes, DungeonWallKitMetadata::kDispatchPc + 1, 0x508700, 3);
        break;
      case Mutation::kBadBraOpcode:
        PutSnesLe(bytes, layout.hook_entry(), 0x0680, 2);
        break;
      case Mutation::kBadWkpmMagic:
        bytes[LoRomPc(layout.hook_entry() + 2)] = 'X';
        break;
      case Mutation::kUnsupportedVersion:
        PutSnesLe(bytes, layout.hook_entry() + 6, 2, 1);
        break;
      case Mutation::kBadWsr1Magic:
        bytes[LoRomPc(layout.descriptor() + 3)] = '2';
        break;
      case Mutation::kZeroRoomCount:
        PutSnesLe(bytes, layout.descriptor() + 4, 0, 2);
        break;
      case Mutation::kZeroClassCount:
        PutSnesLe(bytes, layout.descriptor() + 6, 0, 1);
        break;
      case Mutation::kZeroProfileCount:
        PutSnesLe(bytes, layout.descriptor() + 7, 0, 1);
        break;
      case Mutation::kKitRowOverflow:
        PutSnesLe(bytes, layout.descriptor() + 8, kNumRoomBlocksets - 1, 1);
        PutSnesLe(bytes, layout.descriptor() + 9, 2, 1);
        break;
      case Mutation::kWramTablePointer:
        PutSnesLe(bytes, layout.descriptor() + 10, 0x7F8000, 3);
        break;
      case Mutation::kBankCrossingTablePointer:
        // RoomProfile length 0x128 placed at $30:FF00 crosses bank end.
        PutSnesLe(bytes, layout.descriptor() + 10, 0x30FF00, 3);
        break;
    }
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(bytes).ok());
    EXPECT_FALSE(LoadWallKitMetadata(rom).ok());
  }
}

TEST(DungeonWallKitMetadataTest, AcceptsOosrV2RoomCapacityAndRejectsOverflow) {
  const SyntheticWallKitLayout layout;
  for (int count : {kMaxOosrV2DungeonRooms, kMaxOosrV2DungeonRooms + 1}) {
    auto bytes = BuildSyntheticWallKitRom(layout);
    PutSnesLe(bytes, layout.descriptor() + 4, count, 2);
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(bytes).ok());
    auto metadata = LoadWallKitMetadata(rom);
    if (count > kMaxOosrV2DungeonRooms) {
      EXPECT_FALSE(metadata.ok());
      continue;
    }
    ASSERT_TRUE(metadata.ok()) << metadata.status();
    ASSERT_TRUE(metadata->has_value());
    EXPECT_TRUE((*metadata)->EffectiveProfileId(rom, count - 1).ok());
  }
}

TEST(DungeonWallKitMetadataTest, RejectsMalformedRoomEntriesAndWordSpans) {
  const SyntheticWallKitLayout layout;
  enum class Mutation {
    kProfileOutOfRange,
    kOddPaletteOffset,
    kPaletteOffsetPastTable,
    kBlocksetPastTable,
    kAnimatedSlot6Bit,
    kNonBooleanMaskByte,
    kBadProfileBase,
    kOddSpan,
    kSpanExceedsWramWindow,
    kLastLessThanSpan,
    kDataCrossesBank,
  };

  for (Mutation mode : {
           Mutation::kProfileOutOfRange,
           Mutation::kOddPaletteOffset,
           Mutation::kPaletteOffsetPastTable,
           Mutation::kBlocksetPastTable,
           Mutation::kAnimatedSlot6Bit,
           Mutation::kNonBooleanMaskByte,
           Mutation::kBadProfileBase,
           Mutation::kOddSpan,
           Mutation::kSpanExceedsWramWindow,
           Mutation::kLastLessThanSpan,
           Mutation::kDataCrossesBank,
       }) {
    SCOPED_TRACE(static_cast<int>(mode));
    auto bytes = BuildSyntheticWallKitRom(layout);
    const uint32_t p2_base = static_cast<uint32_t>(layout.class_count) * 2;
    switch (mode) {
      case Mutation::kProfileOutOfRange:
        PutSnesLe(bytes, layout.room_profile() + 0x20, 3, 1);
        break;
      case Mutation::kOddPaletteOffset:
        PutSnesLe(bytes, layout.profile_palette() + 1, 0x21, 1);
        break;
      case Mutation::kPaletteOffsetPastTable:
        PutSnesLe(bytes, layout.profile_palette() + 1, 0x28, 1);
        break;
      case Mutation::kBlocksetPastTable:
        PutSnesLe(bytes, layout.profile_blockset() + 1, kNumRoomBlocksets, 1);
        break;
      case Mutation::kAnimatedSlot6Bit:
        PutSnesLe(bytes, layout.kit_high_palette() + 48, 1, 1);
        break;
      case Mutation::kNonBooleanMaskByte:
        PutSnesLe(bytes, layout.kit_high_palette() + 2, 2, 1);
        break;
      case Mutation::kBadProfileBase:
        PutSnesLe(bytes, layout.profile_base() + 2, 0x0002, 2);
        break;
      case Mutation::kOddSpan:
        PutSnesLe(bytes, layout.slot_len() + p2_base, 13, 2);
        break;
      case Mutation::kSpanExceedsWramWindow:
        PutSnesLe(bytes, layout.slot_src() + p2_base, 32, 2);
        PutSnesLe(bytes, layout.slot_len() + p2_base, 32, 2);
        break;
      case Mutation::kLastLessThanSpan:
        PutSnesLe(bytes, layout.slot_src() + p2_base, 4, 2);
        break;
      case Mutation::kDataCrossesBank:
        // Move Data pointer to $30:FFF8 so 16-byte class 0 span crosses bank.
        PutSnesLe(bytes, layout.descriptor() + 10 + 6 * 3, 0x30FFF8, 3);
        break;
    }
    Rom rom;
    ASSERT_TRUE(rom.LoadFromData(bytes).ok());
    EXPECT_FALSE(ReadCompiledWallProfile(rom, 0x20).ok());
  }
}

TEST(DungeonWallKitMetadataTest,
     RoomGraphicsPaletteAndContextUseWallKitAndStayVanillaWhenAbsent) {
  auto bytes = BuildSyntheticWallKitRom();
  PopulateDungeonPalettePointerTable(bytes);
  // Room 0x20: header palette set 0x01 (offset 0x02 -> palette 1), blockset 0x0B.
  // WKPM profile 2 overrides blockset -> 0x19, palette -> 0x26 (palette 19).
  PopulateMinimalRoomHeader(bytes, 0x20, /*palette_set=*/0x01,
                            /*blockset=*/0x0B);
  // Room 0x21: same header, profile 0 (vanilla).
  PopulateMinimalRoomHeader(bytes, 0x21, /*palette_set=*/0x01,
                            /*blockset=*/0x0B);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto data = std::make_unique<GameData>();
  data->graphics_buffer.assign(256 * 4096, 0);
  data->gfx_sheet_table.count = 255;
  for (int i = 0; i < 20; ++i) {
    gfx::SnesPalette pal;
    for (int c = 0; c < 90; ++c) {
      pal.AddColor(
          gfx::SnesColor(static_cast<uint16_t>((i * 31 + c) & 0x7FFF)));
    }
    data->palette_groups.dungeon_main.AddPalette(pal);
  }
  data->paletteset_ids[0x01] = {0x02, 0, 0, 0};  // vanilla -> dungeon palette 1
  data->main_blockset_ids[0x0B] = {0x60, 0x01, 0x13, 0x07,
                                   0x0E, 0x21, 0x1A, 0x0F};
  data->room_blockset_ids[0x0B] = {0x11, 0x12, 0x13, 0x14};
  data->room_blockset_ids[0x19] = {0xF0, 0x00, 0x27, 0xF1};
  for (int i = 0; i < 4096; ++i) {
    data->graphics_buffer[0xF1 * 4096 + i] = static_cast<uint8_t>(i % 8);
    data->graphics_buffer[0x14 * 4096 + i] = static_cast<uint8_t>(i % 8);
  }

  // Header-only room (before LoadRoomGraphics!) must already resolve the
  // WKPM palette override and EffectiveBlockset without mutating header fields.
  Room profiled = LoadRoomHeaderFromRom(&rom, 0x20);
  profiled.SetGameData(data.get());
  EXPECT_EQ(profiled.blockset(), 0x0B);
  EXPECT_EQ(profiled.EffectiveBlockset(), 0x19);
  EXPECT_EQ(profiled.ResolveDungeonPaletteId(), 19);

  // Full graphics load applies kit blockset sheets + slot-6 high-palette mask.
  profiled.LoadRoomGraphics(0x0B);
  ASSERT_TRUE(profiled.compiled_wall_profile_status().ok());
  EXPECT_EQ(profiled.blockset(), 0x0B);
  EXPECT_EQ(profiled.blocks()[3], 0xF0);
  EXPECT_EQ(profiled.blocks()[4], 0x0E);  // zero in row 0x19 inherits main
  EXPECT_EQ(profiled.blocks()[5], 0x27);
  EXPECT_EQ(profiled.blocks()[6], 0xF1);
  EXPECT_EQ(profiled.ResolveDungeonPaletteId(), 19);

  profiled.CopyRoomGraphicsToBuffer();
  const auto& gfx = profiled.get_gfx_buffer();
  // Tile 0 (masked) pixel 1 -> 1 | 8 = 9; tile 2 (unmasked) pixel 1 -> 1.
  EXPECT_EQ(gfx[6 * 4096 + 1], 9);
  EXPECT_EQ(gfx[6 * 4096 + 2 * 8 + 1], 1);

  // ResolvedGraphicsContext agrees with the loader on WKPM rooms.
  const auto ctx = DescribeDungeonGraphicsContext(profiled);
  EXPECT_TRUE(ctx.graphics_loaded);
  EXPECT_TRUE(ctx.loader_agrees) << ctx.ToJson();
  EXPECT_EQ(ctx.slots[3].source, "wall_kit_blockset");
  EXPECT_EQ(ctx.slots[6].source, "wall_kit_blockset");
  const bool has_wall_kit_pal =
      std::any_of(ctx.palettes.begin(), ctx.palettes.end(), [](const auto& p) {
        return p.name == "wall_kit_palette_offset" && p.selector == 0x26;
      });
  EXPECT_TRUE(has_wall_kit_pal);

  // ResolveRoomSheetPalette honors both the kit blockset and kit palette.
  auto sheet_ctx = ResolveRoomSheetPalette(rom, *data, 0x20, 6, 2);
  ASSERT_TRUE(sheet_ctx.ok()) << sheet_ctx.status();
  EXPECT_EQ(sheet_ctx->background.sheets[6], 0xF1);

  // Unprofiled room 0x21 stays completely vanilla.
  Room unprofiled = LoadRoomHeaderFromRom(&rom, 0x21);
  unprofiled.SetGameData(data.get());
  EXPECT_EQ(unprofiled.EffectiveBlockset(), 0x0B);
  EXPECT_EQ(unprofiled.ResolveDungeonPaletteId(), 1);
  unprofiled.LoadRoomGraphics(0x0B);
  ASSERT_TRUE(unprofiled.compiled_wall_profile_status().ok());
  EXPECT_EQ(unprofiled.blocks()[3], 0x11);
  EXPECT_EQ(unprofiled.blocks()[6], 0x14);
  unprofiled.CopyRoomGraphicsToBuffer();
  EXPECT_EQ(unprofiled.get_gfx_buffer()[6 * 4096 + 1], 1);
  const auto unprofiled_ctx = DescribeDungeonGraphicsContext(unprofiled);
  EXPECT_TRUE(unprofiled_ctx.loader_agrees);
  EXPECT_EQ(unprofiled_ctx.slots[6].source, "room_blockset");

  // Restoring vanilla dispatch at $00:E636 reverts room 0x20 back to vanilla.
  auto vanilla_bytes = bytes;
  const std::array<uint8_t, 6> vanilla_dispatch = {0xA6, 0x0F, 0xE0,
                                                   0x04, 0xB0, 0xF7};
  std::copy(vanilla_dispatch.begin(), vanilla_dispatch.end(),
            vanilla_bytes.begin() + DungeonWallKitMetadata::kDispatchPc);
  Rom vanilla_rom;
  ASSERT_TRUE(vanilla_rom.LoadFromData(vanilla_bytes).ok());
  Room vanilla_room = LoadRoomHeaderFromRom(&vanilla_rom, 0x20);
  vanilla_room.SetGameData(data.get());
  EXPECT_EQ(vanilla_room.EffectiveBlockset(), 0x0B);
  EXPECT_EQ(vanilla_room.ResolveDungeonPaletteId(), 1);
  vanilla_room.LoadRoomGraphics(0x0B);
  EXPECT_EQ(vanilla_room.blocks()[6], 0x14);
}

TEST(DungeonWallKitMetadataTest,
     PalettePreviewChangesRenderPaletteOnlyAndKitOverrideWins) {
  auto bytes = BuildSyntheticWallKitRom();
  PopulateDungeonPalettePointerTable(bytes);
  PopulateMinimalRoomHeader(bytes, 0x20, /*palette_set=*/0x01,
                            /*blockset=*/0x0B);
  PopulateMinimalRoomHeader(bytes, 0x21, /*palette_set=*/0x01,
                            /*blockset=*/0x0B);
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  const auto rom_before = rom.vector();

  auto data = std::make_unique<GameData>();
  for (int i = 0; i < 20; ++i) {
    gfx::SnesPalette pal;
    for (int c = 0; c < 90; ++c) {
      pal.AddColor(
          gfx::SnesColor(static_cast<uint16_t>((i * 31 + c) & 0x7FFF)));
    }
    data->palette_groups.dungeon_main.AddPalette(pal);
  }
  data->paletteset_ids[0x01] = {0x02, 0, 0, 0};  // -> dungeon palette 1
  data->paletteset_ids[0x02] = {0x06, 0, 0, 0};  // -> dungeon palette 3

  Room room = LoadRoomHeaderFromRom(&rom, 0x21);
  room.SetGameData(data.get());
  room.ClearSaveDirtyState();
  EXPECT_FALSE(room.HasWallKitPaletteOverride());
  EXPECT_EQ(room.ResolveDungeonPaletteIdFor(0x02), 3);
  EXPECT_EQ(room.ResolveRenderPaletteId(), 1);

  room.SetPalettePreview(0x02);
  EXPECT_EQ(room.ResolveRenderPaletteId(), 3);
  EXPECT_EQ(room.palette(), 0x01);
  EXPECT_EQ(room.ResolveDungeonPaletteId(), 1);
  EXPECT_FALSE(room.HasUnsavedChanges());
  EXPECT_EQ(room.CaptureMetadataSnapshot(),
            LoadRoomHeaderFromRom(&rom, 0x21).CaptureMetadataSnapshot());

  room.SetPalettePreview(std::nullopt);
  EXPECT_EQ(room.ResolveRenderPaletteId(), 1);
  EXPECT_FALSE(room.HasUnsavedChanges());
  EXPECT_EQ(rom.vector(), rom_before);

  // Room 0x20 has a wall-kit palette: every header value resolves to it.
  Room profiled = LoadRoomHeaderFromRom(&rom, 0x20);
  profiled.SetGameData(data.get());
  EXPECT_TRUE(profiled.HasWallKitPaletteOverride());
  EXPECT_EQ(profiled.ResolveDungeonPaletteIdFor(0x02), 19);
  profiled.SetPalettePreview(0x02);
  EXPECT_EQ(profiled.ResolveRenderPaletteId(), 19);
}

TEST(DungeonWallKitMetadataTest,
     ObjectDrawerSubstitutesSubtype1AndSubtype2WallWords) {
  auto bytes = BuildSyntheticWallKitRom();

  // Populate vanilla subtype-1 ($01:8000) and subtype-2 ($01:83F0) offset
  // tables and vanilla RoomDrawObjectData ($00:9B52 = PC 0x1B52).
  constexpr uint16_t kVanillaSub1Off = 0x0100;
  constexpr uint16_t kVanillaSub2Off = 0x0140;
  PutLe(bytes, kRoomObjectSubtype1 + 0x001 * 2, kVanillaSub1Off, 2);
  PutLe(bytes, kRoomObjectSubtype2 + 0x000 * 2, kVanillaSub2Off, 2);
  for (uint16_t i = 0; i < 8; ++i) {
    PutLe(bytes, kRoomObjectTileAddress + kVanillaSub1Off + i * 2, 0x0410 + i,
          2);
  }
  for (uint16_t i = 0; i < 16; ++i) {
    PutLe(bytes, kRoomObjectTileAddress + kVanillaSub2Off + i * 2, 0x0420 + i,
          2);
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  gfx::BackgroundBuffer bg1(512, 512);
  gfx::BackgroundBuffer bg2(512, 512);
  gfx::PaletteGroup palette_group;

  auto trace_object = [&](int room_id, uint16_t obj_id) {
    ObjectDrawer drawer(&rom, room_id, nullptr);
    std::vector<ObjectDrawer::TileTrace> trace;
    drawer.SetTraceCollector(&trace, /*trace_only=*/true);
    RoomObject obj(static_cast<int16_t>(obj_id), /*x=*/4, /*y=*/4, /*size=*/0,
                   /*layer=*/0);
    const auto status = drawer.DrawObject(obj, bg1, bg2, palette_group);
    EXPECT_TRUE(status.ok()) << status;
    return trace;
  };

  // Profiled room 0x20 gets WKPM replacement tiles for both subtype 1 & 2.
  const auto wkpm_sub1 = trace_object(0x20, 0x001);
  ASSERT_FALSE(wkpm_sub1.empty());
  EXPECT_TRUE(std::any_of(wkpm_sub1.begin(), wkpm_sub1.end(),
                          [](const auto& t) { return t.tile_id == 0x180; }));

  const auto wkpm_sub2 = trace_object(0x20, 0x100);
  ASSERT_FALSE(wkpm_sub2.empty());
  EXPECT_TRUE(std::any_of(wkpm_sub2.begin(), wkpm_sub2.end(),
                          [](const auto& t) { return t.tile_id == 0x190; }));

  // Unprofiled room 0x21 stays on vanilla tiles.
  const auto vanilla_sub1 = trace_object(0x21, 0x001);
  ASSERT_FALSE(vanilla_sub1.empty());
  EXPECT_TRUE(std::any_of(vanilla_sub1.begin(), vanilla_sub1.end(),
                          [](const auto& t) { return t.tile_id == 0x010; }));
  EXPECT_TRUE(std::none_of(vanilla_sub1.begin(), vanilla_sub1.end(),
                           [](const auto& t) { return t.tile_id == 0x180; }));

  const auto vanilla_sub2 = trace_object(0x21, 0x100);
  ASSERT_FALSE(vanilla_sub2.empty());
  EXPECT_TRUE(std::any_of(vanilla_sub2.begin(), vanilla_sub2.end(),
                          [](const auto& t) { return t.tile_id == 0x020; }));
  EXPECT_TRUE(std::none_of(vanilla_sub2.begin(), vanilla_sub2.end(),
                           [](const auto& t) { return t.tile_id == 0x190; }));

  EXPECT_EQ(rom.vector(), bytes);
}

TEST(DungeonWallKitMetadataTest,
     RoomPreviewModesPropagateToRoomRenderLayoutDrawAndCaptureObjectLayout) {
  auto bytes = BuildSyntheticWallKitRom();
  PopulateDungeonPalettePointerTable(bytes);
  PopulateMinimalRoomHeader(bytes, 0x20, /*palette_set=*/0x01,
                            /*blockset=*/0x0B);

  // Vanilla subtype-1 table entry for object 0x001 (tile IDs 0x010..0x017).
  constexpr uint16_t kVanillaSub1Off = 0x0100;
  PutLe(bytes, kRoomObjectSubtype1 + 0x001 * 2, kVanillaSub1Off, 2);
  for (uint16_t i = 0; i < 8; ++i) {
    PutLe(bytes, kRoomObjectTileAddress + kVanillaSub1Off + i * 2, 0x0410 + i,
          2);
  }

  // Encode subtype-1 object 0x001 at (8, 8) into layout slot 0 for
  // RoomLayout::Draw coverage.
  const RoomObject layout_obj(/*id=*/0x001, /*x=*/8, /*y=*/8, /*size=*/0,
                              /*layer=*/0);
  const auto encoded = layout_obj.EncodeObjectToBytes();
  const int layout_pc = static_cast<int>(LoRomPc(kRoomLayoutPointers[0]));
  ASSERT_GE(layout_pc, 0);
  ASSERT_LT(layout_pc + 5, static_cast<int>(bytes.size()));
  bytes[layout_pc] = encoded.b1;
  bytes[layout_pc + 1] = encoded.b2;
  bytes[layout_pc + 2] = encoded.b3;
  bytes[layout_pc + 3] = 0xFF;
  bytes[layout_pc + 4] = 0xFF;

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto data = std::make_unique<GameData>();
  data->graphics_buffer.assign(256 * 4096, 0);
  data->gfx_sheet_table.count = 255;
  for (int i = 0; i < 20; ++i) {
    gfx::SnesPalette pal;
    for (int c = 0; c < 16; ++c) {
      pal.AddColor(
          gfx::SnesColor(static_cast<uint16_t>((i * 31 + c) & 0x7FFF)));
    }
    data->palette_groups.dungeon_main.AddPalette(pal);
  }
  data->paletteset_ids[0x01] = {0x02, 0, 0, 0};
  data->main_blockset_ids[0x0B] = {0x60, 0x01, 0x13, 0x07,
                                   0x11, 0x12, 0x13, 0x14};

  Room room = LoadRoomHeaderFromRom(&rom, 0x20);
  room.SetGameData(data.get());
  room.SetTileObjects({RoomObject(0x001, /*x=*/4, /*y=*/4, /*size=*/0,
                                  /*layer=*/0)});
  room.bg1_buffer().EnsureBitmapInitialized();
  room.bg2_buffer().EnsureBitmapInitialized();
  room.object_bg1_buffer().EnsureBitmapInitialized();
  room.object_bg2_buffer().EnsureBitmapInitialized();

  ObjectTileEditor tile_editor(&rom);
  auto capture_has_tile = [&](uint16_t tile_id) -> bool {
    auto layout_or = tile_editor.CaptureObjectLayout(
        /*object_id=*/0x001, room, data->palette_groups.dungeon_main);
    if (!layout_or.ok()) {
      return false;
    }
    return std::any_of(
        layout_or->cells.begin(), layout_or->cells.end(),
        [&](const auto& cell) { return cell.tile_info.id_ == tile_id; });
  };

  auto render_room_tile = [&]() -> uint16_t {
    room.LoadRoomGraphics(0x0B);
    room.MarkObjectsDirty();
    room.RenderObjectsToBackground();
    return room.object_bg1_buffer().GetTileAt(4, 4) & 0x03FFu;
  };

  // Default kAuto uses WKPM profile 2 replacement tiles (0x180).
  EXPECT_EQ(render_room_tile(), 0x180u);
  EXPECT_TRUE(capture_has_tile(0x180u));
  EXPECT_FALSE(capture_has_tile(0x010u));

  // kDisabled (Vanilla) must suppress WKPM profile tiles in both
  // RenderObjectsToBackground and CaptureObjectLayout.
  room.SetWallKitPreviewMode(Room::WallKitPreviewMode::kDisabled);
  EXPECT_EQ(render_room_tile(), 0x010u);
  EXPECT_TRUE(capture_has_tile(0x010u));
  EXPECT_FALSE(capture_has_tile(0x180u));

  // kCustomProfile propagates custom in-memory class_words into
  // RenderObjectsToBackground, CaptureObjectLayout, and RoomLayout::Draw.
  room.SetWallKitPreviewMode(Room::WallKitPreviewMode::kAuto);
  room.LoadRoomGraphics(0x0B);
  ASSERT_TRUE(room.compiled_wall_profile().has_value());
  CompiledWallProfile custom = *room.compiled_wall_profile();
  custom.class_words[0x001] = std::vector<uint16_t>(8, 0x0642u);
  room.SetCustomWallProfilePreview(custom);
  EXPECT_EQ(render_room_tile(), 0x242u);
  EXPECT_TRUE(capture_has_tile(0x242u));

  RoomLayout room_layout(&rom);
  ASSERT_TRUE(room_layout.LoadLayout(0).ok());

  auto draw_layout_tile = [&]() -> uint16_t {
    bool has_override = false;
    std::optional<CompiledWallProfile> wall_override;
    EXPECT_TRUE(
        room.ResolveWallProfileOverrideForDraw(&has_override, &wall_override)
            .ok());
    EXPECT_TRUE(has_override);

    gfx::BackgroundBuffer layout_bg1(512, 512);
    gfx::BackgroundBuffer layout_bg2(512, 512);
    layout_bg1.EnsureBitmapInitialized();
    layout_bg2.EnsureBitmapInitialized();
    EXPECT_TRUE(room_layout
                    .Draw(0x20, room.get_gfx_buffer().data(), layout_bg1,
                          layout_bg2, data->palette_groups.dungeon_main,
                          nullptr, room.floor1(), room.floor2(),
                          has_override ? &wall_override : nullptr)
                    .ok());
    return layout_bg1.GetTileAt(8, 8) & 0x03FFu;
  };

  EXPECT_EQ(draw_layout_tile(), 0x242u);

  room.SetWallKitPreviewMode(Room::WallKitPreviewMode::kDisabled);
  room.LoadRoomGraphics(0x0B);
  EXPECT_EQ(draw_layout_tile(), 0x010u);
}

TEST(DungeonWallKitMetadataTest, DecodesExpandedRoomCountWallProfile) {
  SyntheticWallKitLayout layout;
  layout.room_count = 0x140;
  std::vector<uint8_t> bytes = BuildSyntheticWallKitRom(layout);
  PutSnesLe(bytes, layout.room_profile() + 0x128, 1, 1);
  PutSnesLe(bytes, layout.room_profile() + 0x13F, 1, 1);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  for (int room_id : {0x128, 0x13F}) {
    auto profile = ReadCompiledWallProfile(rom, room_id);
    ASSERT_TRUE(profile.ok()) << profile.status();
    ASSERT_TRUE(profile->has_value());
    EXPECT_EQ((*profile)->profile_id, 1);
    EXPECT_EQ((*profile)->palette, 0x22);
  }
  auto oob = ReadCompiledWallProfile(rom, 0x140);
  EXPECT_FALSE(oob.ok());
  EXPECT_TRUE(absl::IsOutOfRange(oob.status()));
}

TEST(DungeonWallKitMetadataTest,
     DecodesWsr2RowRemapsWindowRemapsAndExpandedPalette) {
  SyntheticWallKitLayout layout;
  std::vector<uint8_t> bytes = BuildSyntheticWallKitRom(layout);

  // Upgrade descriptor in place from WSR1 to WSR2 (55 bytes at $30:8600).
  std::copy_n("WSR2", 4, bytes.begin() + LoRomPc(layout.descriptor()));
  const uint32_t kSyncStylePtr = layout.addr(0x8900);
  const uint32_t kRowRemapPtr = layout.addr(0x8910);
  const uint32_t kSyncRemapPtr = layout.addr(0x8920);
  const uint32_t kExpandedPalPtr = layout.addr(0x8930);
  PutSnesLe(bytes, layout.descriptor() + 40, 1, 1);  // row_remap_count
  PutSnesLe(bytes, layout.descriptor() + 41, 1, 1);  // sync_remap_count
  PutSnesLe(bytes, layout.descriptor() + 42, 1, 1);  // expanded_palette_count
  PutSnesLe(bytes, layout.descriptor() + 43, kSyncStylePtr, 3);
  PutSnesLe(bytes, layout.descriptor() + 46, kRowRemapPtr, 3);
  PutSnesLe(bytes, layout.descriptor() + 49, kSyncRemapPtr, 3);
  PutSnesLe(bytes, layout.descriptor() + 52, kExpandedPalPtr, 3);

  // Profile 1 sync_style = 0, Profile 2 sync_style = 0x83.
  PutSnesLe(bytes, kSyncStylePtr + 0, 0x00, 1);
  PutSnesLe(bytes, kSyncStylePtr + 1, 0x83, 1);

  // Row remap for blockset row 0x19 (Profile 2's kit row), remap_from 0x02.
  std::vector<uint8_t> sheet_3bpp(0x600);
  for (size_t i = 0; i < sheet_3bpp.size(); ++i) {
    sheet_3bpp[i] = static_cast<uint8_t>((i * 19 + 5) & 0xFF);
  }
  int packed_size = 0;
  auto packed = gfx::HyruleMagicCompress(
      sheet_3bpp.data(), static_cast<int>(sheet_3bpp.size()), &packed_size, 0);
  ASSERT_GT(packed_size, 0);
  packed.resize(static_cast<size_t>(packed_size));

  const uint32_t kStreamSnes = 0x318000;
  std::copy(packed.begin(), packed.end(), bytes.begin() + LoRomPc(kStreamSnes));
  PutSnesLe(bytes, kRowRemapPtr + 0, layout.kit_row_base, 1);
  PutSnesLe(bytes, kRowRemapPtr + 1, 0x02, 1);
  PutSnesLe(bytes, kRowRemapPtr + 2, kStreamSnes, 3);

  // Sync remap: sync_style 0x83, remap_from 0x01 -> sheet 0xEC world 3.
  PutSnesLe(bytes, kSyncRemapPtr + 0, 0x83, 1);
  PutSnesLe(bytes, kSyncRemapPtr + 1, 0x01, 1);
  PutSnesLe(bytes, kSyncRemapPtr + 2, 0xEC, 1);
  PutSnesLe(bytes, kSyncRemapPtr + 3, 3, 1);

  // Expanded 90-word palette for sync_style 0x83 at $31:9000.
  const uint32_t kPalDataSnes = 0x319000;
  PutSnesLe(bytes, kExpandedPalPtr + 0, 0x83, 1);
  PutSnesLe(bytes, kExpandedPalPtr + 1, kPalDataSnes, 3);
  for (size_t w = 0; w < 90; ++w) {
    PutSnesLe(bytes, kPalDataSnes + static_cast<uint32_t>(w * 2),
              static_cast<uint32_t>(0x3000 + w), 2);
  }

  // The final WSR2 profile is backed by a declared OOSR v2 room.
  const size_t d = kExpandedRoomMetadataPc;
  std::copy(kExpandedRoomMetadataMagic.begin(),
            kExpandedRoomMetadataMagic.end(), bytes.begin() + d);
  PutLe(bytes, d + 4, 2, 2);
  PutLe(bytes, d + 6, 0x150, 2);
  PutLe(bytes, d + 8, kOosrV1SpritePointersSnes, 3);
  PutLe(bytes, d + 12, kOosrV1MessageIdsSnes, 3);
  PutLe(bytes, d + 16, 0xFF, 2);
  PutLe(bytes, d + 18, kOosrV2RoomBase, 2);
  PutLe(bytes, d + 20, kOosrV2HeaderPointersSnes, 3);
  PutLe(bytes, d + 24, kOosrV2SpritePointersSnes, 3);
  PutLe(bytes, d + 28, kOosrV2MessageIdsSnes, 3);
  PutSnesLe(bytes, layout.descriptor() + 4, 0x150, 2);
  PutSnesLe(bytes, layout.room_profile() + 0x14F, 2, 1);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto meta_or = LoadWallKitMetadata(rom);
  ASSERT_TRUE(meta_or.ok()) << meta_or.status();
  ASSERT_TRUE(meta_or->has_value());
  EXPECT_EQ((*meta_or)->metadata_version, 2);
  EXPECT_EQ((*meta_or)->row_remap_count, 1);
  EXPECT_EQ((*meta_or)->sync_remap_count, 1);
  EXPECT_EQ((*meta_or)->expanded_palette_count, 1);

  auto profile2 = (*meta_or)->ResolveRoom(rom, 0x20);
  ASSERT_TRUE(profile2.ok()) << profile2.status();
  ASSERT_TRUE(profile2->has_value());
  EXPECT_EQ((*profile2)->sync_style, 0x83);

  auto expected_8bpp = gfx::SnesTo8bppSheet(
      std::span<const uint8_t>(sheet_3bpp.data(), sheet_3bpp.size()), 3);
  expected_8bpp.resize(0x1000, 0);
  ASSERT_EQ((*profile2)->sheet_overrides.count(0x02), 1u);
  EXPECT_EQ((*profile2)->sheet_overrides.at(0x02), expected_8bpp);

  ASSERT_EQ((*profile2)->sheet_window_remaps.count(0x01), 1u);
  EXPECT_EQ((*profile2)->sheet_window_remaps.at(0x01).target_sheet, 0xEC);
  EXPECT_EQ((*profile2)->sheet_window_remaps.at(0x01).world, 3);

  ASSERT_EQ((*profile2)->expanded_palette_words.size(), 90u);
  EXPECT_EQ((*profile2)->expanded_palette_words[0], 0x3000);
  EXPECT_EQ((*profile2)->expanded_palette_words[89], 0x3059);

  auto last = (*meta_or)->ResolveRoom(rom, 0x14F);
  ASSERT_TRUE(last.ok()) << last.status();
  ASSERT_TRUE(last->has_value());
  EXPECT_EQ((*last)->profile_id, 2);
  EXPECT_FALSE((*meta_or)->ResolveRoom(rom, 0x150).ok());
  auto short_layout = bytes;
  PutLe(short_layout, d + 6, 0x14F, 2);
  Rom short_rom;
  ASSERT_TRUE(short_rom.LoadFromData(short_layout).ok());
  EXPECT_FALSE(LoadWallKitMetadata(short_rom).ok());

  // Corrupt world >= 4 fails closed.
  std::vector<uint8_t> bad_world = bytes;
  PutSnesLe(bad_world, kSyncRemapPtr + 3, 4, 1);
  Rom bad_rom;
  ASSERT_TRUE(bad_rom.LoadFromData(bad_world).ok());
  auto bad_meta = LoadWallKitMetadata(bad_rom);
  ASSERT_TRUE(bad_meta.ok());
  EXPECT_FALSE((*bad_meta)->ResolveRoom(bad_rom, 0x20).ok());

  // Truncated WSR2 pointer out of bounds fails closed at LoadWallKitMetadata.
  std::vector<uint8_t> bad_ptr = bytes;
  PutSnesLe(bad_ptr, layout.descriptor() + 52, 0x7E8000, 3);
  Rom bad_ptr_rom;
  ASSERT_TRUE(bad_ptr_rom.LoadFromData(bad_ptr).ok());
  EXPECT_FALSE(LoadWallKitMetadata(bad_ptr_rom).ok());
}

TEST(DungeonWallKitMetadataTest,
     DecodesWsr3SyncStreamsDoorFramesAndExpandedRoomCount) {
  SyntheticWallKitLayout layout;
  layout.room_count = 0x150;
  std::vector<uint8_t> bytes = BuildSyntheticWallKitRom(layout);
  PutSnesLe(bytes, layout.room_profile() + 0x14F, 2, 1);

  // Upgrade descriptor in place from WSR1 (40 B) to WSR3 (63 B at $30:8600).
  std::copy_n("WSR3", 4, bytes.begin() + LoRomPc(layout.descriptor()));
  const uint32_t kSyncStylePtr = layout.addr(0x8900);
  const uint32_t kRowRemapPtr = layout.addr(0x8910);
  const uint32_t kSyncRemapPtr = layout.addr(0x8920);
  const uint32_t kExpandedPalPtr = layout.addr(0x8930);
  const uint32_t kSyncStreamPtr = layout.addr(0x8950);
  const uint32_t kDoorFrameStylePtr = layout.addr(0x8970);
  PutSnesLe(bytes, layout.descriptor() + 40, 0, 1);  // row_remap_count
  PutSnesLe(bytes, layout.descriptor() + 41, 0, 1);  // sync_remap_count
  PutSnesLe(bytes, layout.descriptor() + 42, 0, 1);  // expanded_palette_count
  PutSnesLe(bytes, layout.descriptor() + 43, kSyncStylePtr, 3);
  PutSnesLe(bytes, layout.descriptor() + 46, kRowRemapPtr, 3);
  PutSnesLe(bytes, layout.descriptor() + 49, kSyncRemapPtr, 3);
  PutSnesLe(bytes, layout.descriptor() + 52, kExpandedPalPtr, 3);
  PutSnesLe(bytes, layout.descriptor() + 55, 1, 1);  // sync_stream_count
  PutSnesLe(bytes, layout.descriptor() + 56, 1, 1);  // door_frame_style_count
  PutSnesLe(bytes, layout.descriptor() + 57, kSyncStreamPtr, 3);
  PutSnesLe(bytes, layout.descriptor() + 60, kDoorFrameStylePtr, 3);

  PutSnesLe(bytes, kSyncStylePtr + 0, 0x00, 1);
  PutSnesLe(bytes, kSyncStylePtr + 1, 0x8B, 1);

  // Sync stream for $8B, animated sheet $5D at $32:8000.
  std::vector<uint8_t> anim_3bpp(0x600);
  for (size_t i = 0; i < anim_3bpp.size(); ++i) {
    anim_3bpp[i] = static_cast<uint8_t>((i * 29 + 3) & 0xFF);
  }
  int packed_size = 0;
  auto packed = gfx::HyruleMagicCompress(
      anim_3bpp.data(), static_cast<int>(anim_3bpp.size()), &packed_size, 0);
  ASSERT_GT(packed_size, 0);
  packed.resize(static_cast<size_t>(packed_size));
  const uint32_t kAnimStreamSnes = 0x328000;
  std::copy(packed.begin(), packed.end(),
            bytes.begin() + LoRomPc(kAnimStreamSnes));
  PutSnesLe(bytes, kSyncStreamPtr + 0, 0x8B, 1);
  PutSnesLe(bytes, kSyncStreamPtr + 1, 0x5D, 1);
  PutSnesLe(bytes, kSyncStreamPtr + 2, kAnimStreamSnes, 3);

  // DFR1 style entry for $8B in bank $33 (+ $00 terminator).
  const uint32_t kLookupSnes = 0x338000;
  const uint32_t kDoorPatSnes = 0x338100;
  const uint32_t kGrandExitSnes = 0x338200;
  const uint32_t kStairUpSnes = 0x338300;
  const uint32_t kStairDownSnes = 0x338400;
  PutSnesLe(bytes, kDoorFrameStylePtr + 0, 0x8B, 1);
  PutSnesLe(bytes, kDoorFrameStylePtr + 1, kLookupSnes, 3);
  PutSnesLe(bytes, kDoorFrameStylePtr + 4, kGrandExitSnes, 3);
  PutSnesLe(bytes, kDoorFrameStylePtr + 7, kStairUpSnes, 3);
  PutSnesLe(bytes, kDoorFrameStylePtr + 10, kStairDownSnes, 3);
  PutSnesLe(bytes, kDoorFrameStylePtr + 13, 0x00, 1);

  PutSnesLe(bytes, kLookupSnes + 0, 0x2716, 2);
  PutSnesLe(bytes, kLookupSnes + 2, kDoorPatSnes & 0xFFFFu, 2);
  PutSnesLe(bytes, kLookupSnes + 4, 0xFFFF, 2);
  for (size_t w = 0; w < DungeonWallKitMetadata::kDoorPatternWords; ++w) {
    PutSnesLe(bytes, kDoorPatSnes + static_cast<uint32_t>(w * 2),
              static_cast<uint32_t>(w == 20 ? 0xFFFF : 0x2800 + w), 2);
  }
  for (size_t w = 0; w < DungeonWallKitMetadata::kGrandExitPatternWords; ++w) {
    PutSnesLe(bytes, kGrandExitSnes + static_cast<uint32_t>(w * 2),
              static_cast<uint32_t>(0x3100 + w), 2);
  }
  for (size_t w = 0; w < DungeonWallKitMetadata::kStairPatternWords; ++w) {
    PutSnesLe(bytes, kStairUpSnes + static_cast<uint32_t>(w * 2),
              static_cast<uint32_t>(0x3200 + w), 2);
    PutSnesLe(bytes, kStairDownSnes + static_cast<uint32_t>(w * 2),
              static_cast<uint32_t>(0x3300 + w), 2);
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());

  auto meta_or = LoadWallKitMetadata(rom);
  ASSERT_TRUE(meta_or.ok()) << meta_or.status();
  ASSERT_TRUE(meta_or->has_value());
  EXPECT_EQ((*meta_or)->metadata_version, 3);
  EXPECT_EQ((*meta_or)->room_count, 0x150);
  EXPECT_EQ((*meta_or)->sync_stream_count, 1);
  EXPECT_EQ((*meta_or)->door_frame_style_count, 1);

  auto resolved = (*meta_or)->ResolveRoom(rom, 0x014F);
  ASSERT_TRUE(resolved.ok()) << resolved.status();
  ASSERT_TRUE(resolved->has_value());
  EXPECT_EQ((*resolved)->sync_style, 0x8B);

  auto expected_anim = gfx::SnesTo8bppSheet(
      std::span<const uint8_t>(anim_3bpp.data(), anim_3bpp.size()), 3);
  expected_anim.resize(0x1000, 0);
  ASSERT_EQ((*resolved)->sheet_overrides.count(0x5D), 1u);
  EXPECT_EQ((*resolved)->sheet_overrides.at(0x5D), expected_anim);

  ASSERT_TRUE((*resolved)->door_frames.has_value());
  ASSERT_EQ((*resolved)->door_frames->door_patterns.count(0x2716), 1u);
  EXPECT_EQ((*resolved)->door_frames->door_patterns.at(0x2716).size(), 24u);
  EXPECT_EQ((*resolved)->door_frames->door_patterns.at(0x2716)[0], 0x2800u);
  EXPECT_EQ((*resolved)->door_frames->door_patterns.at(0x2716)[20], 0xFFFFu);
  ASSERT_EQ((*resolved)->door_frames->grand_exit_s.size(), 60u);
  EXPECT_EQ((*resolved)->door_frames->grand_exit_s[59], 0x313Bu);
  ASSERT_EQ((*resolved)->door_frames->stair_up_n.size(), 24u);
  EXPECT_EQ((*resolved)->door_frames->stair_up_n[0], 0x3200u);
  ASSERT_EQ((*resolved)->door_frames->stair_down_n.size(), 24u);
  EXPECT_EQ((*resolved)->door_frames->stair_down_n[23], 0x3317u);

  // APR1 follows the 13-byte records and their zero terminator. The ABI
  // pointer still addresses the lower six rows; the top two precede it.
  auto expanded = bytes;
  for (size_t i = 0; i < 4; ++i)
    PutSnesLe(expanded, kDoorFrameStylePtr + 14 + i, "APR1"[i], 1);
  PutSnesLe(expanded, kDoorFrameStylePtr + 18, 1, 1);
  PutSnesLe(expanded, kDoorFrameStylePtr + 19, 0x8B, 1);
  PutSnesLe(expanded, kGrandExitSnes - 40, 0x1234, 2);
  Rom tall_rom;
  ASSERT_TRUE(tall_rom.LoadFromData(expanded).ok());
  auto tall = (*meta_or)->ResolveRoom(tall_rom, 0x014F);
  ASSERT_TRUE(tall.ok()) << tall.status();
  ASSERT_EQ((*tall)->door_frames->grand_exit_s.size(), 80u);
  EXPECT_EQ((*tall)->door_frames->grand_exit_s.front(), 0x1234u);
  EXPECT_EQ((*tall)->door_frames->grand_exit_s[20], 0x3100u);
  EXPECT_EQ((*tall)->door_frames->grand_exit_s.back(), 0x313Bu);

  // WSR4 adds an NGX1 pointer after APR1, preserving the 63-byte header.
  auto native_bytes = expanded;
  std::copy_n("WSR4", 4, native_bytes.begin() + LoRomPc(layout.descriptor()));
  const uint32_t native_table = 0x338500;
  PutSnesLe(native_bytes, kDoorFrameStylePtr + 20, native_table, 3);
  for (size_t i = 0; i < 4; ++i)
    PutSnesLe(native_bytes, native_table + i, "NGX1"[i], 1);
  PutSnesLe(native_bytes, native_table + 4, 1, 2);
  PutSnesLe(native_bytes, native_table + 6, 0x014E, 2);
  Rom unchanged_room;
  ASSERT_TRUE(unchanged_room.LoadFromData(native_bytes).ok());
  auto native_meta = LoadWallKitMetadata(unchanged_room);
  ASSERT_TRUE(native_meta.ok() && native_meta->has_value());
  EXPECT_EQ((*native_meta)->metadata_version, 4);
  auto unaffected = (*native_meta)->ResolveRoom(unchanged_room, 0x014F);
  ASSERT_TRUE(unaffected.ok() && unaffected->has_value());
  EXPECT_EQ((*unaffected)->door_frames->grand_exit_s.size(), 80u);
  PutSnesLe(native_bytes, native_table + 6, 0x014F, 2);
  Rom native_room;
  ASSERT_TRUE(native_room.LoadFromData(native_bytes).ok());
  auto native = (*native_meta)->ResolveRoom(native_room, 0x014F);
  ASSERT_TRUE(native.ok() && native->has_value() && (*native)->door_frames);
  EXPECT_TRUE((*native)->door_frames->grand_exit_s.empty());
  EXPECT_EQ((*native)->door_frames->door_patterns,
            (*tall)->door_frames->door_patterns);
  EXPECT_EQ((*native)->door_frames->stair_up_n,
            (*tall)->door_frames->stair_up_n);
  EXPECT_EQ((*native)->door_frames->stair_down_n,
            (*tall)->door_frames->stair_down_n);
  for (int fault = 0; fault < 5; ++fault) {
    auto malformed = native_bytes;
    if (fault == 0) {
      PutSnesLe(malformed, native_table + 4, 0xFFFF, 2);
    } else if (fault == 1) {
      PutSnesLe(malformed, native_table + 6, 0x0150, 2);
    } else if (fault == 2) {
      PutSnesLe(malformed, native_table + 4, 2, 2);
      PutSnesLe(malformed, native_table + 8, 0x014F, 2);
    } else if (fault == 3) {
      PutSnesLe(malformed, kDoorFrameStylePtr + 20, 0x7E8000, 3);
    } else {
      PutSnesLe(malformed, native_table, 0, 1);
    }
    Rom invalid;
    ASSERT_TRUE(invalid.LoadFromData(malformed).ok());
    EXPECT_FALSE((*native_meta)->ResolveRoom(invalid, 0x014F).ok());
  }
  PutSnesLe(expanded, kDoorFrameStylePtr + 19, 0x77, 1);
  Rom bad_apron;
  ASSERT_TRUE(bad_apron.LoadFromData(expanded).ok());
  EXPECT_FALSE((*meta_or)->ResolveRoom(bad_apron, 0x014F).ok());

  // Unterminated door pattern lookup must fail closed.
  std::vector<uint8_t> bad_lookup = bytes;
  PutSnesLe(bad_lookup, kLookupSnes + 4, 0x0000, 2);
  PutSnesLe(bad_lookup, kLookupSnes + 6, kDoorPatSnes & 0xFFFFu, 2);
  Rom bad_lookup_rom;
  ASSERT_TRUE(bad_lookup_rom.LoadFromData(bad_lookup).ok());
  auto bad_meta = LoadWallKitMetadata(bad_lookup_rom);
  ASSERT_TRUE(bad_meta.ok());
  EXPECT_FALSE((*bad_meta)->ResolveRoom(bad_lookup_rom, 0x014F).ok());
}

}  // namespace
}  // namespace yaze::zelda3
