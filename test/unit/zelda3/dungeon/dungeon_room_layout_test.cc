#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "cli/handlers/tools/dungeon_doctor_commands.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/custom_collision.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/track_collision_generator.h"
#include "zelda3/dungeon/water_fill_zone.h"

namespace yaze::zelda3 {
namespace {

using ::testing::HasSubstr;

constexpr size_t kRomSize = 0x200000;

void Put16(std::vector<uint8_t>& rom, size_t at, uint16_t value) {
  rom[at] = static_cast<uint8_t>(value & 0xFF);
  rom[at + 1] = static_cast<uint8_t>(value >> 8);
}

void Put24(std::vector<uint8_t>& rom, size_t at, uint32_t value) {
  rom[at] = static_cast<uint8_t>(value & 0xFF);
  rom[at + 1] = static_cast<uint8_t>((value >> 8) & 0xFF);
  rom[at + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
}

// Writes the 32-byte descriptor emitted by Dungeons/expanded_rooms.asm.
void WriteDescriptor(std::vector<uint8_t>& rom, uint16_t version,
                     uint16_t room_count, uint16_t entrances = 0xFF) {
  const size_t d = kExpandedRoomMetadataPc;
  std::fill(rom.begin() + d, rom.begin() + d + kExpandedRoomMetadataSize, 0);
  std::copy(kExpandedRoomMetadataMagic.begin(),
            kExpandedRoomMetadataMagic.end(), rom.begin() + d);
  Put16(rom, d + 0x04, version);
  Put16(rom, d + 0x06, room_count);
  Put24(rom, d + 0x08, kOosrV1SpritePointersSnes);
  Put24(rom, d + 0x0C, kOosrV1MessageIdsSnes);
  Put16(rom, d + 0x10, entrances);
  if (version == 2) {
    Put16(rom, d + 0x12, kOosrV2RoomBase);
    Put24(rom, d + 0x14, kOosrV2HeaderPointersSnes);
    Put24(rom, d + 0x18, kOosrV2SpritePointersSnes);
    Put24(rom, d + 0x1C, kOosrV2MessageIdsSnes);
  }
}

std::vector<uint8_t> MakeRom(uint16_t version, uint16_t room_count,
                             uint16_t entrances = 0xFF) {
  std::vector<uint8_t> rom(kRomSize, 0);
  WriteDescriptor(rom, version, room_count, entrances);
  return rom;
}

TEST(DungeonRoomLayoutTest, VanillaRomResolvesLegacyLayout) {
  std::vector<uint8_t> rom(kRomSize, 0);
  const auto layout = ResolveDungeonRoomLayout(rom);
  ASSERT_TRUE(layout.ok()) << layout.status();
  EXPECT_FALSE(layout->is_expanded());
  EXPECT_EQ(layout->version, 0);
  EXPECT_EQ(layout->room_count, kLegacyDungeonRoomCount);
  EXPECT_FALSE(layout->has_v2_tables());
}

TEST(DungeonRoomLayoutTest, OosrV1ResolvesUpTo320RoomsWithoutV2Tables) {
  auto rom = MakeRom(1, 320, 0);
  const auto layout = ResolveDungeonRoomLayout(rom);
  ASSERT_TRUE(layout.ok()) << layout.status();
  EXPECT_TRUE(layout->is_expanded());
  EXPECT_EQ(layout->version, 1);
  EXPECT_EQ(layout->room_count, 320);
  EXPECT_EQ(layout->regular_entrance_count, 0);
  EXPECT_EQ(layout->extra_room_count(), 24);
  EXPECT_EQ(layout->total_extra_room_count(), 24);
  EXPECT_FALSE(layout->has_v2_tables());
  EXPECT_EQ(layout->extended_sprite_pointer_pc, 0x04EABCu);
  EXPECT_EQ(layout->extended_message_table_pc, 0x07FEA0u);
  EXPECT_EQ(layout->v2_sprite_pointer_pc, 0u);
  EXPECT_TRUE(layout->contains_room(0x13F));
  EXPECT_FALSE(layout->contains_room(0x140));
  EXPECT_FALSE(layout->uses_v2_tables(0x13F));

  // A v1 descriptor never reads the v2-only bytes at +0x12..+0x1F.
  std::fill(rom.begin() + kExpandedRoomMetadataPc + 0x12,
            rom.begin() + kExpandedRoomMetadataPc + 0x20, 0xFF);
  EXPECT_TRUE(ResolveDungeonRoomLayout(rom).ok());

  const auto msg = ResolveRoomMessageIdPc(rom, 0x13F);
  ASSERT_TRUE(msg.ok()) << msg.status();
  EXPECT_EQ(*msg, 0x07FEA0u + 23u * 2u);
  EXPECT_FALSE(ResolveRoomMessageIdPc(rom, 0x140).ok());
  const auto slot = ResolveRoomSpritePointerSlot(rom, 0x4C000, 0x13F);
  ASSERT_TRUE(slot.ok()) << slot.status();
  EXPECT_EQ(slot->slot_pc, 0x04EABCu + 23u * 2u);
  EXPECT_FALSE(ResolveRoomSpritePointerSlot(rom, 0x4C000, 0x140).ok());
}

TEST(DungeonRoomLayoutTest, OosrV1RejectsRoomCountsPastTheV1Window) {
  EXPECT_FALSE(ResolveDungeonRoomLayout(MakeRom(1, 321)).ok());
  EXPECT_FALSE(ResolveDungeonRoomLayout(MakeRom(1, 336)).ok());
  EXPECT_FALSE(ResolveDungeonRoomLayout(MakeRom(1, 295)).ok());
  EXPECT_FALSE(ResolveDungeonRoomLayout(MakeRom(1, 320, 0x84)).ok());
  EXPECT_FALSE(ResolveDungeonRoomLayout(MakeRom(1, 320, 0x101)).ok());
  EXPECT_EQ(ResolveRoomCount(MakeRom(1, 321)), kLegacyDungeonRoomCount);
}

TEST(DungeonRoomLayoutTest, OosrV2Resolves336RoomsAndSplitTables) {
  const auto rom = MakeRom(2, 336);
  const auto layout = ResolveDungeonRoomLayout(rom);
  ASSERT_TRUE(layout.ok()) << layout.status();
  EXPECT_EQ(layout->version, 2);
  EXPECT_EQ(layout->room_count, 336);
  EXPECT_EQ(layout->regular_entrance_count, 0xFF);
  EXPECT_EQ(layout->extra_room_count(), 24);
  EXPECT_EQ(layout->total_extra_room_count(), 40);
  EXPECT_EQ(layout->v2_room_count(), 16);
  EXPECT_TRUE(layout->has_v2_tables());
  EXPECT_EQ(layout->pot_item_room_count(), 320);
  EXPECT_EQ(layout->v2_header_pointer_pc, 0x117E00u);
  EXPECT_EQ(layout->v2_object_pointer_pc, 0x117E20u);
  EXPECT_EQ(layout->v2_door_pointer_pc, 0x117E50u);
  EXPECT_EQ(layout->v2_sprite_pointer_pc, 0x04EC00u);
  EXPECT_EQ(layout->v2_message_table_pc, 0x07FEF0u);
  EXPECT_EQ(ResolveRoomCount(rom), 336);
  EXPECT_TRUE(IsValidDungeonRoomId(rom, 0x14F));
  EXPECT_FALSE(IsValidDungeonRoomId(rom, 0x150));

  EXPECT_FALSE(layout->uses_v2_tables(0x13F));
  EXPECT_TRUE(layout->uses_v2_tables(0x140));
  EXPECT_TRUE(layout->uses_v2_tables(0x14F));
  EXPECT_FALSE(layout->uses_v2_tables(0x150));

  EXPECT_FALSE(ResolveV2RoomHeaderSlotPc(*layout, 0x13F).has_value());
  EXPECT_EQ(*ResolveV2RoomHeaderSlotPc(*layout, 0x140), 0x117E00u);
  EXPECT_EQ(*ResolveV2RoomHeaderSlotPc(*layout, 0x14F), 0x117E00u + 30u);
  EXPECT_EQ(*ResolveV2RoomObjectSlotPc(*layout, 0x141), 0x117E20u + 3u);
  EXPECT_EQ(*ResolveV2RoomDoorSlotPc(*layout, 0x14F), 0x117E50u + 45u);
  EXPECT_FALSE(ResolveV2RoomDoorSlotPc(*layout, 0x150).has_value());

  // Rooms 0x128..0x13F stay on the v1 tables; 0x140..0x14F use the v2 tables.
  EXPECT_EQ(*ResolveRoomMessageIdPc(rom, 0x128), 0x07FEA0u);
  EXPECT_EQ(*ResolveRoomMessageIdPc(rom, 0x13F), 0x07FEA0u + 46u);
  EXPECT_EQ(*ResolveRoomMessageIdPc(rom, 0x140), 0x07FEF0u);
  EXPECT_EQ(*ResolveRoomMessageIdPc(rom, 0x14F), 0x07FEF0u + 30u);
  EXPECT_FALSE(ResolveRoomMessageIdPc(rom, 0x150).ok());

  const auto v1_slot = ResolveRoomSpritePointerSlot(rom, 0x4C000, 0x13F);
  ASSERT_TRUE(v1_slot.ok()) << v1_slot.status();
  EXPECT_EQ(v1_slot->slot_pc, 0x04EABCu + 46u);
  const auto v2_slot = ResolveRoomSpritePointerSlot(rom, 0x4C000, 0x140);
  ASSERT_TRUE(v2_slot.ok()) << v2_slot.status();
  EXPECT_EQ(v2_slot->slot_pc, 0x04EC00u);
  EXPECT_EQ(v2_slot->bank, 0x09);
  const auto last_slot = ResolveRoomSpritePointerSlot(rom, 0x4C000, 0x14F);
  ASSERT_TRUE(last_slot.ok()) << last_slot.status();
  EXPECT_EQ(last_slot->slot_pc, 0x04EC00u + 30u);
  EXPECT_FALSE(ResolveRoomSpritePointerSlot(rom, 0x4C000, 0x150).ok());
}

TEST(DungeonRoomLayoutTest, OosrV2AcceptsPartialV2WindowAndV1RoomCounts) {
  const auto partial = ResolveDungeonRoomLayout(MakeRom(2, 0x145));
  ASSERT_TRUE(partial.ok()) << partial.status();
  EXPECT_EQ(partial->v2_room_count(), 5);
  EXPECT_TRUE(partial->uses_v2_tables(0x144));
  EXPECT_FALSE(partial->uses_v2_tables(0x145));

  const auto only_v1 = ResolveDungeonRoomLayout(MakeRom(2, 310));
  ASSERT_TRUE(only_v1.ok()) << only_v1.status();
  EXPECT_FALSE(only_v1->has_v2_tables());
  EXPECT_EQ(only_v1->extra_room_count(), 14);
}

TEST(DungeonRoomLayoutTest, OosrV2RejectsMalformedDescriptors) {
  const auto expect_malformed = [](const std::vector<uint8_t>& rom,
                                   const char* detail) {
    const auto layout = ResolveDungeonRoomLayout(rom);
    ASSERT_FALSE(layout.ok()) << detail;
    EXPECT_TRUE(absl::IsFailedPrecondition(layout.status())) << detail;
    EXPECT_THAT(std::string(layout.status().message()),
                HasSubstr("malformed expanded dungeon room metadata"))
        << detail;
    // Fail-closed callers fall back to the legacy room count.
    EXPECT_EQ(ResolveRoomCount(rom), kLegacyDungeonRoomCount) << detail;
    EXPECT_FALSE(IsValidDungeonRoomId(rom, 0x140)) << detail;
  };
  const size_t d = kExpandedRoomMetadataPc;

  expect_malformed(MakeRom(2, 337), "room count above 336");
  expect_malformed(MakeRom(2, 295), "room count below 296");
  expect_malformed(MakeRom(2, 336, 0x84), "entrance count below 0x85");
  expect_malformed(MakeRom(2, 336, 0x101), "entrance count above 0x100");
  expect_malformed(MakeRom(3, 336), "unknown version");
  expect_malformed(MakeRom(0, 336), "version zero");

  auto bad_base = MakeRom(2, 336);
  Put16(bad_base, d + 0x12, 0x0138);
  expect_malformed(bad_base, "ext2 base is not 0x0140");

  auto bad_header = MakeRom(2, 336);
  Put24(bad_header, d + 0x14, 0x22FE40);
  expect_malformed(bad_header, "header pointer moved");

  auto bad_sprite = MakeRom(2, 336);
  Put24(bad_sprite, d + 0x18, 0x0AEC00);
  expect_malformed(bad_sprite, "sprite pointer in wrong bank");

  auto bad_message = MakeRom(2, 336);
  Put24(bad_message, d + 0x1C, 0x0FFF00);
  expect_malformed(bad_message, "message pointer moved");

  auto bad_v1_sprite = MakeRom(2, 336);
  Put24(bad_v1_sprite, d + 0x08, 0x09EBBC);
  expect_malformed(bad_v1_sprite, "v1 sprite pointer moved in v2 descriptor");

  auto overlapping_v1_msg = MakeRom(1, 320);
  Put24(overlapping_v1_msg, d + 0x0C, 0x0FFE90);
  expect_malformed(overlapping_v1_msg, "v1 message table overlaps descriptor");

  auto overlapping_v1_tables = MakeRom(1, 320);
  Put24(overlapping_v1_tables, d + 0x0C, 0x0FFEA0 - 0x10);
  Put24(overlapping_v1_tables, d + 0x08, 0x09EABC);
  expect_malformed(overlapping_v1_tables, "v1 message table lands before");
}

TEST(DungeonRoomLayoutTest, OosrV2RejectsTruncatedImages) {
  // Descriptor itself truncated.
  std::vector<uint8_t> short_descriptor(kExpandedRoomMetadataPc + 0x10, 0);
  std::copy(kExpandedRoomMetadataMagic.begin(),
            kExpandedRoomMetadataMagic.end(),
            short_descriptor.begin() + kExpandedRoomMetadataPc);
  Put16(short_descriptor, kExpandedRoomMetadataPc + 0x04, 2);
  Put16(short_descriptor, kExpandedRoomMetadataPc + 0x06, 336);
  const auto truncated = ResolveDungeonRoomLayout(short_descriptor);
  ASSERT_FALSE(truncated.ok());
  EXPECT_THAT(std::string(truncated.status().message()),
              HasSubstr("descriptor truncated"));

  // Descriptor present but the Bank-$22 split tables are past the image end.
  auto no_bank22 = std::vector<uint8_t>(0x100000, 0);
  WriteDescriptor(no_bank22, 2, 336);
  const auto no_tables = ResolveDungeonRoomLayout(no_bank22);
  ASSERT_FALSE(no_tables.ok());
  EXPECT_THAT(std::string(no_tables.status().message()),
              HasSubstr("v2 header/object/door pointer tables invalid"));

  // The last v2 door slot cuts off mid-pointer.
  auto cut_doors = std::vector<uint8_t>(0x117E50 + 47, 0);
  WriteDescriptor(cut_doors, 2, 336);
  EXPECT_FALSE(ResolveDungeonRoomLayout(cut_doors).ok());
  auto exact_doors = std::vector<uint8_t>(0x117E50 + 48, 0);
  WriteDescriptor(exact_doors, 2, 336);
  EXPECT_TRUE(ResolveDungeonRoomLayout(exact_doors).ok());
}

// --- Room loading across OOSR v2 split tables -------------------------------

struct V2RoomRom {
  std::vector<uint8_t> bytes = MakeRom(2, 336);
  Rom rom;

  V2RoomRom() {
    // Contiguous poison: any code that indexes the vanilla-style tables past
    // 0x13F would land on these bytes and report a room the split tables do
    // not describe.
    Put24(bytes, kRoomObjectPointer, PcToSnes(kContiguousObjectTablePc));
    Put16(bytes, kRoomsSpritePointer, 0x8000);
    for (int room = kMaxOosrV1DungeonRooms; room < 0x150; ++room) {
      Put24(bytes, kContiguousObjectTablePc + room * 3, PcToSnes(0x090000));
      Put24(bytes, kDoorPointers + room * 3, PcToSnes(0x090010));
      Put16(bytes, kRoomItemsPointers + room * 2, 0xE000);
    }
    // Pot data a mistaken contiguous read would find for 0x141.
    bytes[SnesToPc(0x01E000)] = 0x10;
    bytes[SnesToPc(0x01E000) + 1] = 0x20;
    bytes[SnesToPc(0x01E000) + 2] = 0x01;
    bytes[SnesToPc(0x01E000) + 3] = 0xFF;
    bytes[SnesToPc(0x01E000) + 4] = 0xFF;
  }

  void Load() { ASSERT_TRUE(rom.LoadFromData(bytes).ok()); }

  static constexpr uint32_t kContiguousObjectTablePc = 0x078000;
};

TEST(DungeonRoomLayoutTest, OosrV2LoadsSplitHeadersForRooms140To14F) {
  V2RoomRom fixture;
  // Header for room 0x143 at $22:9000 and for 0x14F at $22:9100.
  Put16(fixture.bytes, 0x117E00 + 2 * 3, 0x9000);
  Put16(fixture.bytes, 0x117E00 + 2 * 15, 0x9100);
  const std::array<uint8_t, 14> hdr_a{0x00, 0x2A, 0x11, 0x22, 0, 0, 0,
                                      0,    0,    0x33, 0,    0, 0, 0};
  const std::array<uint8_t, 14> hdr_b{0x00, 0x3B, 0x44, 0x55, 0, 0, 0,
                                      0,    0,    0x66, 0,    0, 0, 0};
  std::copy(hdr_a.begin(), hdr_a.end(),
            fixture.bytes.begin() + SnesToPc(0x229000));
  std::copy(hdr_b.begin(), hdr_b.end(),
            fixture.bytes.begin() + SnesToPc(0x229100));
  fixture.Load();

  const Room a = LoadRoomHeaderFromRom(&fixture.rom, 0x143);
  EXPECT_EQ(a.palette(), 0x2A);
  EXPECT_EQ(a.blockset(), 0x11);
  EXPECT_EQ(a.spriteset(), 0x22);
  const Room b = LoadRoomHeaderFromRom(&fixture.rom, 0x14F);
  EXPECT_EQ(b.palette(), 0x3B);
  EXPECT_EQ(b.blockset(), 0x44);
  EXPECT_EQ(b.spriteset(), 0x55);
  // Unstaged split slot: header word zero resolves to an empty room.
  const Room unstaged = LoadRoomHeaderFromRom(&fixture.rom, 0x140);
  EXPECT_EQ(unstaged.palette(), 0);
  // Past the 336-room window nothing loads.
  const Room outside = LoadRoomHeaderFromRom(&fixture.rom, 0x150);
  EXPECT_EQ(outside.palette(), 0);
}

TEST(DungeonRoomLayoutTest, PartialOosrV2LoadsHeadersWithinDeclaredCount) {
  V2RoomRom fixture;
  WriteDescriptor(fixture.bytes, 2, 0x145);
  Put16(fixture.bytes, 0x117E00 + 2 * 4, 0x9200);
  const std::array<uint8_t, 14> hdr{0x00, 0x1F, 0x09, 0x12, 0, 0, 0,
                                    0,    0,    0,    0,    0, 0, 0};
  std::copy(hdr.begin(), hdr.end(), fixture.bytes.begin() + SnesToPc(0x229200));
  fixture.Load();

  const Room in_range = LoadRoomHeaderFromRom(&fixture.rom, 0x144);
  EXPECT_EQ(in_range.palette(), 0x1F);
  EXPECT_EQ(in_range.blockset(), 0x09);
  EXPECT_EQ(in_range.spriteset(), 0x12);
  const Room at_limit = LoadRoomHeaderFromRom(&fixture.rom, 0x145);
  EXPECT_EQ(at_limit.palette(), 0);
}

TEST(DungeonRoomLayoutTest,
     InventoryCapsContiguousObjectTablesAt320OnOosrV2Rom) {
  V2RoomRom fixture;
  // Populate all 320 contiguous slots with a valid empty stream in Bank $1F
  // just past the 320-room door table (0x0F8780) so an unchecked 336-room door
  // range (0x0F83C0 + 336*3 = 0x0F87B0) would falsely collide with it.
  const uint32_t empty_stream_pc = 0x0F878A;
  const uint32_t empty_stream_snes = PcToSnes(empty_stream_pc);
  const std::array<uint8_t, 8> empty_objects{0x00, 0x00, 0xFF, 0xFF,
                                             0xFF, 0xFF, 0xFF, 0xFF};
  std::copy(empty_objects.begin(), empty_objects.end(),
            fixture.bytes.begin() + empty_stream_pc);
  for (int room = 0; room < kMaxOosrV1DungeonRooms; ++room) {
    Put24(fixture.bytes, V2RoomRom::kContiguousObjectTablePc + room * 3,
          empty_stream_snes);
  }
  fixture.Load();

  DungeonStreamLayout layout;
  layout.kind = DungeonStreamKind::kObject;
  layout.pointer_encoding = DungeonPointerEncoding::kLong24;
  layout.pointer_table_pc = V2RoomRom::kContiguousObjectTablePc;
  layout.pointer_count = kMaxOosrV1DungeonRooms;
  layout.data_ranges = {{empty_stream_pc, 0x100000}};

  const auto inventory = InventoryDungeonStreams(fixture.rom, layout);
  ASSERT_TRUE(inventory.ok()) << inventory.status();
  EXPECT_TRUE(inventory->ok());
  EXPECT_EQ(inventory->streams.size(),
            static_cast<size_t>(kMaxOosrV1DungeonRooms));

  layout.pointer_count = kMaxOosrV2DungeonRooms;
  const auto oversized = InventoryDungeonStreams(fixture.rom, layout);
  EXPECT_FALSE(oversized.ok());
  EXPECT_TRUE(absl::IsInvalidArgument(oversized.status()))
      << oversized.status();
}

TEST(DungeonRoomLayoutTest, OosrV2ReadsObjectAndSpriteStreamsFromSplitTables) {
  V2RoomRom fixture;
  // Room 0x141 objects at $23:8000 (empty three-layer stream + door list).
  const uint32_t objects_pc = SnesToPc(0x238000);
  Put24(fixture.bytes, 0x117E20 + 3 * 1, 0x238000);
  const std::array<uint8_t, 10> empty_objects{0x00, 0x00, 0xFF, 0xFF, 0xFF,
                                              0xFF, 0xFF, 0xFF, 0xF0, 0xFF};
  std::copy(empty_objects.begin(), empty_objects.end(),
            fixture.bytes.begin() + objects_pc);
  Put24(fixture.bytes, 0x117E50 + 3 * 1, 0x238008);
  // Room 0x141 sprites at $09:F000: mode byte, one sprite, terminator.
  Put16(fixture.bytes, 0x04EC00 + 2 * 1, 0xF000);
  const std::array<uint8_t, 5> sprites{0x00, 0x05, 0x06, 0x07, 0xFF};
  std::copy(sprites.begin(), sprites.end(),
            fixture.bytes.begin() + SnesToPc(0x09F000));
  fixture.Load();

  const auto object_stream = ReadDungeonObjectStream(fixture.rom, 0x141);
  ASSERT_TRUE(object_stream.ok()) << object_stream.status();
  EXPECT_EQ(object_stream->room_id, 0x141u);
  EXPECT_EQ(object_stream->data_pc, objects_pc);
  EXPECT_EQ(object_stream->pointer_slot_pc, 0x117E20u + 3u);

  const auto sprite_stream = ReadDungeonSpriteStream(fixture.rom, 0x141);
  ASSERT_TRUE(sprite_stream.ok()) << sprite_stream.status();
  EXPECT_EQ(sprite_stream->data_pc, SnesToPc(0x09F000));
  EXPECT_EQ(sprite_stream->pointer_slot_pc, 0x04EC00u + 2u);

  Room room = LoadRoomHeaderFromRom(&fixture.rom, 0x141);
  room.LoadSprites();
  EXPECT_EQ(room.GetSprites().size(), 1u);
  room.LoadObjects();
  EXPECT_TRUE(room.GetTileObjects().empty());
}

TEST(DungeonRoomLayoutTest, OosrV2SplitRoomsHaveNoPotItemsOrCollisionSlots) {
  V2RoomRom fixture;
  fixture.Load();

  // The contiguous pot table poison points room 0x141 at a real item; the v2
  // hook returns an empty list, so the loader must not read the poison.
  Room room(0x141, &fixture.rom);
  room.LoadPotItems();
  EXPECT_TRUE(room.GetPotItems().empty());
  const auto pot_stream = ReadDungeonPotItemStream(fixture.rom, 0x141);
  EXPECT_FALSE(pot_stream.ok());
  EXPECT_TRUE(absl::IsOutOfRange(pot_stream.status())) << pot_stream.status();
}

TEST(DungeonRoomLayoutTest,
     OosrV2CapsCustomCollisionAt320BeforeLivePayloadAt128450) {
  V2RoomRom fixture;
  // Room 0 points to a live 48-byte custom collision rectangle starting at
  // kCustomCollisionDataPosition (0x128450..0x12847F), right where an
  // uncapped 336-room pointer table would read/write slots 0x140..0x14F.
  Put24(fixture.bytes, kCustomCollisionRoomPointers,
        PcToSnes(kCustomCollisionDataPosition));
  std::vector<uint8_t> live_blob = {0xF3, 0x09, 0x07, 0x06};
  live_blob.insert(live_blob.end(), 42, 0x02);
  live_blob.push_back(0xFF);
  live_blob.push_back(0xFF);
  ASSERT_EQ(live_blob.size(), 48u);
  std::copy(live_blob.begin(), live_blob.end(),
            fixture.bytes.begin() + kCustomCollisionDataPosition);
  fixture.Load();

  // (a) 0x140..0x14F return empty maps without reading 0x128450; 0x150 fails.
  const auto split_map = LoadCustomCollisionMap(&fixture.rom, 0x140);
  ASSERT_TRUE(split_map.ok()) << split_map.status();
  EXPECT_FALSE(split_map->has_data);
  const auto oob_map = LoadCustomCollisionMap(&fixture.rom, 0x150);
  EXPECT_FALSE(oob_map.ok());
  EXPECT_TRUE(absl::IsOutOfRange(oob_map.status())) << oob_map.status();

  // (b) DumpCustomCollisionSourceFromRom succeeds and ignores 0x140..0x14F.
  const auto dumped = DumpCustomCollisionSourceFromRom(&fixture.rom);
  ASSERT_TRUE(dumped.ok()) << dumped.status();
  const auto dump_json = nlohmann::json::parse(*dumped);
  ASSERT_EQ(dump_json.at("rooms").size(), 1u);
  EXPECT_EQ(dump_json.at("rooms")[0].at("room_id"), "0x00");

  // (c) ValidateCustomCollisionDoesNotOverlapWaterFillReserved succeeds via
  // LoadWaterFillTable without scanning 0x140..0x14F.
  const auto water_zones = LoadWaterFillTable(&fixture.rom);
  ASSERT_TRUE(water_zones.ok()) << water_zones.status();

  // (d) WriteTrackCollision rejects 0x140 without touching 0x128450..0x12847F,
  // and succeeds for 0x01 with fence capped at 0x128450 leaving the live
  // payload intact.
  CustomCollisionMap track_map;
  track_map.SetOverride(0x0105, 0x08);

  const absl::Status split_write =
      WriteTrackCollision(&fixture.rom, 0x140, track_map);
  EXPECT_FALSE(split_write.ok());
  EXPECT_TRUE(absl::IsFailedPrecondition(split_write)) << split_write;
  EXPECT_TRUE(
      std::equal(live_blob.begin(), live_blob.end(),
                 fixture.rom.vector().begin() + kCustomCollisionDataPosition));

  const absl::Status room1_write =
      WriteTrackCollision(&fixture.rom, 0x01, track_map);
  ASSERT_TRUE(room1_write.ok()) << room1_write;
  EXPECT_TRUE(
      std::equal(live_blob.begin(), live_blob.end(),
                 fixture.rom.vector().begin() + kCustomCollisionDataPosition));
  const auto room1_loaded = LoadCustomCollisionMap(&fixture.rom, 0x01);
  ASSERT_TRUE(room1_loaded.ok()) << room1_loaded.status();
  EXPECT_TRUE(room1_loaded->has_data);
  EXPECT_EQ(room1_loaded->tiles[0x0105], 0x08);
}

// --- dungeon-doctor on OOSR v2 ----------------------------------------------

TEST(DungeonRoomLayoutTest, DungeonDoctorAcceptsOosrV2AndWarnsOnDefaultScope) {
  V2RoomRom fixture;
  // Stage a valid empty three-layer object stream at $23:8000 for every
  // contiguous room (0x000..0x13F) and OOSR v2 split room (0x140..0x14F) so
  // Room::LoadObjects succeeds while leaving the contiguous poison intact.
  const uint32_t empty_stream_snes = 0x238000;
  const uint32_t empty_stream_pc = SnesToPc(empty_stream_snes);
  const std::array<uint8_t, 8> empty_objects{0x00, 0x00, 0xFF, 0xFF,
                                             0xFF, 0xFF, 0xFF, 0xFF};
  std::copy(empty_objects.begin(), empty_objects.end(),
            fixture.bytes.begin() + empty_stream_pc);
  for (int room = 0; room < kMaxOosrV1DungeonRooms; ++room) {
    Put24(fixture.bytes, V2RoomRom::kContiguousObjectTablePc + room * 3,
          empty_stream_snes);
  }
  const uint32_t v2_object_table_pc = SnesToPc(kOosrV2ObjectPointersSnes);
  for (int room = kOosrV2RoomBase; room < kMaxOosrV2DungeonRooms; ++room) {
    Put24(fixture.bytes, v2_object_table_pc + (room - kOosrV2RoomBase) * 3,
          empty_stream_snes);
  }
  fixture.Load();
  cli::DungeonDoctorCommandHandler doctor;
  std::string output;

  const absl::Status room_status =
      doctor.Run({"--room=0x14F", "--format=json"}, &fixture.rom, &output);
  ASSERT_TRUE(room_status.ok()) << room_status;
  const auto room_json = nlohmann::json::parse(output);
  EXPECT_EQ(room_json.at("room_layout_version"), 2);
  EXPECT_EQ(room_json.at("room_capacity"), 336);
  EXPECT_EQ(room_json.at("total_rooms"), 1);
  ASSERT_EQ(room_json.at("rooms").size(), 1u);
  const auto room_diag =
      nlohmann::json::parse(room_json.at("rooms")[0].get<std::string>());
  EXPECT_EQ(room_diag.at("room_id"), 335);
  EXPECT_TRUE(room_diag.at("header_valid").get<bool>());
  EXPECT_TRUE(room_diag.at("objects_valid").get<bool>());
  EXPECT_TRUE(room_diag.at("sprites_valid").get<bool>());

  output.clear();
  EXPECT_FALSE(
      doctor.Run({"--room=0x150", "--format=json"}, &fixture.rom, &output)
          .ok());

  output.clear();
  testing::internal::CaptureStderr();
  const absl::Status defaulted =
      doctor.Run({"--format=json"}, &fixture.rom, &output);
  const std::string warning = testing::internal::GetCapturedStderr();
  EXPECT_TRUE(defaulted.ok()) << defaulted;
  EXPECT_THAT(warning, HasSubstr("WARNING"));
  EXPECT_THAT(warning, HasSubstr("without --all or --room"));
  EXPECT_EQ(nlohmann::json::parse(output).at("total_rooms"), 19);

  output.clear();
  testing::internal::CaptureStderr();
  const absl::Status all =
      doctor.Run({"--all", "--format=json"}, &fixture.rom, &output);
  const std::string all_stderr = testing::internal::GetCapturedStderr();
  EXPECT_TRUE(all.ok()) << all;
  EXPECT_THAT(all_stderr, testing::Not(HasSubstr("WARNING")));
  const auto json = nlohmann::json::parse(output);
  EXPECT_EQ(json.at("room_layout_version"), 2);
  EXPECT_EQ(json.at("room_capacity"), 336);
  EXPECT_EQ(json.at("total_rooms"), 336);
  EXPECT_EQ(json.at("rooms").size(), 336u);
  EXPECT_EQ(json.at("error_rooms"), 0);
}

TEST(DungeonRoomLayoutTest,
     DungeonDoctorReportsUnstagedOosrV2ObjectPointerAsError) {
  V2RoomRom fixture;
  fixture.Load();
  cli::DungeonDoctorCommandHandler doctor;
  std::string output;

  const absl::Status status =
      doctor.Run({"--room=0x14F", "--format=json"}, &fixture.rom, &output);
  ASSERT_TRUE(status.ok()) << status;
  const auto json = nlohmann::json::parse(output);
  EXPECT_EQ(json.at("error_rooms"), 1);
  ASSERT_EQ(json.at("rooms").size(), 1u);
  const auto room_diag =
      nlohmann::json::parse(json.at("rooms")[0].get<std::string>());
  EXPECT_FALSE(room_diag.at("objects_valid").get<bool>());
  EXPECT_FALSE(room_diag.at("sprites_valid").get<bool>());
  const auto& findings = room_diag.at("findings");
  ASSERT_TRUE(findings.is_array());
  const auto object_load_failed = std::find_if(
      findings.begin(), findings.end(), [](const nlohmann::json& finding) {
        return finding.is_object() &&
               finding.value("id", std::string{}) == "object_load_failed";
      });
  ASSERT_NE(object_load_failed, findings.end()) << findings.dump();
  EXPECT_EQ(object_load_failed->at("severity"), "error");
}

// Staged authoring ROMs keep the vanilla `LDA long,X` loader operands. Asar's
// OOSR v2 build replaces them with JSL dispatchers.
void WriteStagedLoaderOperands(std::vector<uint8_t>& rom) {
  rom[0xB5DC] = 0xBF;
  Put24(rom, 0xB5DD, 0x228000);
  rom[0xB5E7] = 0x22;
  rom[0x874B] = 0xBF;
  Put24(rom, 0x874C, 0x1F8000);
  rom[0xB6CB] = 0xBF;
  Put24(rom, 0xB6CC, 0x1F83C0);
}

TEST(DungeonRoomLayoutTest, StagedOosrV2IsAnAuthoringRomNotCompiledOutput) {
  auto staged = MakeRom(2, 336);
  WriteStagedLoaderOperands(staged);
  EXPECT_TRUE(HasStagedSplitRoomLoaderOperands(staged));
  EXPECT_FALSE(IsCompiledSplitTableRom(staged));

  auto compiled = MakeRom(2, 336);
  WriteStagedLoaderOperands(compiled);
  // JSL OOSR2_LoadHeaderPtr in place of LDA $228000,X.
  compiled[0xB5DC] = 0x22;
  Put24(compiled, 0xB5DD, 0x6CA879);
  EXPECT_FALSE(HasStagedSplitRoomLoaderOperands(compiled));
  EXPECT_TRUE(IsCompiledSplitTableRom(compiled));

  // v1 and vanilla ROMs are never compiled split-table output.
  EXPECT_FALSE(IsCompiledSplitTableRom(MakeRom(1, 320)));
  EXPECT_FALSE(IsCompiledSplitTableRom(std::vector<uint8_t>(kRomSize, 0)));
}

TEST(DungeonRoomLayoutTest, RoomHeaderSlotsFollowTheTableThatServesTheRoom) {
  auto staged = MakeRom(2, 336);
  WriteStagedLoaderOperands(staged);
  auto low = ResolveRoomHeaderSlot(staged, 0x010);
  ASSERT_TRUE(low.ok()) << low.status();
  EXPECT_EQ(low->slot_pc, 0x110000u + 0x20u);
  EXPECT_EQ(low->bank, 0x22);
  auto split = ResolveRoomHeaderSlot(staged, 0x14B);
  ASSERT_TRUE(split.ok()) << split.status();
  EXPECT_EQ(split->slot_pc, 0x117E00u + 0x16u);
  EXPECT_EQ(split->bank, 0x22);
  EXPECT_FALSE(ResolveRoomHeaderSlot(staged, 0x150).ok());

  // Compiled output has no table operand at $01:B5DD; the loader hard-codes
  // $22:8000 for rooms below 0x140.
  auto compiled = staged;
  compiled[0xB5DC] = 0x22;
  Put24(compiled, 0xB5DD, 0x6CA879);
  auto compiled_low = ResolveRoomHeaderSlot(compiled, 0x010);
  ASSERT_TRUE(compiled_low.ok()) << compiled_low.status();
  EXPECT_EQ(compiled_low->slot_pc, 0x110000u + 0x20u);
}

TEST(DungeonRoomLayoutTest, StagedOosrV2RoomHeadersSaveInPlace) {
  auto bytes = MakeRom(2, 336);
  WriteStagedLoaderOperands(bytes);
  Put16(bytes, 0x110000 + 2 * 0x10, 0x9200);
  Put16(bytes, 0x117E00 + 2 * 0x0B, 0x9300);
  bytes[SnesToPc(0x229200) + 1] = 0x05;  // palette

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(bytes).ok());
  EXPECT_EQ(*ResolveRoomHeaderPc(rom.vector(), 0x010), SnesToPc(0x229200));
  EXPECT_EQ(*ResolveRoomHeaderPc(rom.vector(), 0x14B), SnesToPc(0x229300));

  Room low = LoadRoomHeaderFromRom(&rom, 0x010);
  EXPECT_EQ(low.palette(), 0x05);
  low.SetPalette(0x07);
  ASSERT_TRUE(low.SaveRoomHeader().ok());
  EXPECT_EQ(rom.vector()[SnesToPc(0x229200) + 1], 0x07);

  Room split = LoadRoomHeaderFromRom(&rom, 0x14B);
  split.SetPalette(0x09);
  ASSERT_TRUE(split.SaveRoomHeader().ok());
  EXPECT_EQ(rom.vector()[SnesToPc(0x229300) + 1], 0x09);
  // The contiguous slot a stale table index would hit stays untouched.
  EXPECT_EQ(rom.vector()[0x110000 + 2 * 0x14B], 0);

  auto compiled_bytes = bytes;
  compiled_bytes[0xB5DC] = 0x22;
  Put24(compiled_bytes, 0xB5DD, 0x6CA879);
  Rom compiled;
  ASSERT_TRUE(compiled.LoadFromData(compiled_bytes).ok());
  Room compiled_room = LoadRoomHeaderFromRom(&compiled, 0x010);
  compiled_room.SetPalette(0x07);
  const auto status = compiled_room.SaveRoomHeader();
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(std::string(status.message()),
              HasSubstr("compiled headers are read-only"));
  EXPECT_EQ(compiled.vector()[SnesToPc(0x229200) + 1], 0x05);
}

}  // namespace
}  // namespace yaze::zelda3
