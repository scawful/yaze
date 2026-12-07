#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <vector>

#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/room.h"

namespace yaze {
namespace zelda3 {
namespace test {

class SpriteRelocationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    rom_ = std::make_unique<Rom>();
    std::vector<uint8_t> dummy_data(0x200000, 0x00);
    ASSERT_TRUE(rom_->LoadFromData(dummy_data).ok());

    // kRoomsSpritePointer stores the low 16 bits of a Bank 09 pointer table.
    // Use Bank 09:8000 => PC 0x048000.
    rom_->mutable_data()[kRoomsSpritePointer] = 0x00;
    rom_->mutable_data()[kRoomsSpritePointer + 1] = 0x80;
    sprite_table_pc_ = SnesToPc(0x098000);

    SetAllRoomPointers(kSpritesData);
    WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  }

  void SetAllRoomPointers(int pc_addr) {
    for (int room_id = 0; room_id < kNumberOfRooms; ++room_id) {
      SetRoomPointer(room_id, pc_addr);
    }
    WriteSpriteStream(pc_addr, 0x00, EncodeSpritePayload(0));
  }

  void SetRoomPointer(int room_id, int pc_addr) {
    ASSERT_GE(room_id, 0);
    ASSERT_LT(room_id, kNumberOfRooms);
    const uint32_t snes = PcToSnes(pc_addr);
    const int ptr_off = sprite_table_pc_ + room_id * 2;
    rom_->mutable_data()[ptr_off] = snes & 0xFF;
    rom_->mutable_data()[ptr_off + 1] = (snes >> 8) & 0xFF;
  }

  int GetRoomPointerPc(int room_id) const {
    EXPECT_GE(room_id, 0);
    EXPECT_LT(room_id, kNumberOfRooms);
    const int ptr_off = sprite_table_pc_ + room_id * 2;
    const uint16_t low16 =
        (rom_->data()[ptr_off + 1] << 8) | rom_->data()[ptr_off];
    return SnesToPc(0x090000 | low16);
  }

  std::vector<uint8_t> EncodeSpritePayload(int count,
                                           uint8_t id_base = 0x10) const {
    std::vector<uint8_t> payload;
    payload.reserve(count * 3 + 1);
    for (int i = 0; i < count; ++i) {
      payload.push_back(0x0A + (i & 0x07));  // b1 (y/flags/layer)
      payload.push_back(0x0B + (i & 0x07));  // b2 (x/flags)
      payload.push_back(id_base + i);        // b3 (id)
    }
    payload.push_back(0xFF);
    return payload;
  }

  void WriteSpriteStream(int pc_addr, uint8_t sort_mode,
                         const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> bytes;
    bytes.reserve(payload.size() + 1);
    bytes.push_back(sort_mode);
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    ASSERT_TRUE(rom_->WriteVector(pc_addr, bytes).ok());
  }

  void AddSprites(Room* room, int count, uint8_t id_base = 0x20) const {
    for (int i = 0; i < count; ++i) {
      room->GetSprites().emplace_back(id_base + i, 5 + i, 6 + i, 0, 0);
    }
    room->MarkSpritesDirty();
  }

  std::unique_ptr<Rom> rom_;
  int sprite_table_pc_ = 0;
};

TEST_F(SpriteRelocationTest, LoadSpritesPairsExactKeyMarkersAndRoundTrips) {
  const std::vector<uint8_t> payload = {
      0xFE, 0x00, 0xE4,                    // Leading marker has no carrier.
      0x03, 0x04, 0x10, 0xFE, 0x00, 0xE4,  // Small-key carrier.
      0x05, 0x06, 0x11, 0xFD, 0x00, 0xE4,  // Big-key carrier.
      0xFE, 0x01, 0xE4,                    // An ordinary E4 at a different X.
      0xDE, 0x00, 0xE4,  // An ordinary E4 with different subtype flags.
      0x7E, 0x00, 0xE4,  // An ordinary E4 on the other plane.
      0xFD, 0x00, 0x20,  // Different sprite ID, otherwise marker-shaped.
      0xFF};
  WriteSpriteStream(kSpritesData, 0, payload);
  Room room(0, rom_.get());
  room.LoadSprites();
  const auto& actors = room.GetSprites();
  ASSERT_EQ(actors.size(), 7u);
  EXPECT_EQ(actors[0].id(), 0xE4);
  EXPECT_EQ(actors[0].key_drop(), 0);
  EXPECT_EQ(actors[1].id(), 0x10);
  EXPECT_EQ(actors[1].key_drop(), 1);
  EXPECT_EQ(actors[2].id(), 0x11);
  EXPECT_EQ(actors[2].key_drop(), 2);
  for (size_t i = 3; i < actors.size(); ++i) {
    EXPECT_EQ(actors[i].key_drop(), 0);
  }
  EXPECT_EQ(room.EncodeSprites(), payload);
}

TEST_F(SpriteRelocationTest, FindMaxUsedSpriteAddress_EmptyROM) {
  EXPECT_EQ(FindMaxUsedSpriteAddress(rom_.get()), kSpritesData + 2);
}

TEST_F(SpriteRelocationTest, FindMaxUsedSpriteAddress_WithExistingSprites) {
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(3));
  EXPECT_EQ(FindMaxUsedSpriteAddress(rom_.get()), kSpritesData + 11);
}

TEST_F(SpriteRelocationTest, FindMaxUsedSpriteAddress_MultipleRooms) {
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x20);
  SetRoomPointer(2, kSpritesData + 0x40);

  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(1));
  WriteSpriteStream(kSpritesData + 0x20, 0x01, EncodeSpritePayload(2));
  WriteSpriteStream(kSpritesData + 0x40, 0x00, EncodeSpritePayload(4));

  EXPECT_EQ(FindMaxUsedSpriteAddress(rom_.get()), kSpritesData + 0x40 + 14);
}

TEST_F(SpriteRelocationTest, RelocateSpriteData_WritesToFreeSpace) {
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x30);
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x30, 0x00, EncodeSpritePayload(2));

  const int expected_write_pos = FindMaxUsedSpriteAddress(rom_.get());
  const auto encoded = EncodeSpritePayload(4, 0x40);
  auto status = RelocateSpriteData(rom_.get(), 0, encoded);
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(GetRoomPointerPc(0), expected_write_pos);
  EXPECT_EQ(rom_->data()[expected_write_pos], 0x00);
  for (size_t i = 0; i < encoded.size(); ++i) {
    EXPECT_EQ(rom_->data()[expected_write_pos + 1 + i], encoded[i]);
  }
}

TEST_F(SpriteRelocationTest, RelocateSpriteData_PreservesSortByte) {
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x20);
  WriteSpriteStream(kSpritesData, 0x01, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x20, 0x00, EncodeSpritePayload(1));

  auto status = RelocateSpriteData(rom_.get(), 0, EncodeSpritePayload(2));
  ASSERT_TRUE(status.ok()) << status.message();

  const int relocated_pc = GetRoomPointerPc(0);
  EXPECT_EQ(rom_->data()[relocated_pc], 0x01);
}

TEST_F(SpriteRelocationTest, RelocateSpriteData_UpdatesPointerTable) {
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x20);
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x20, 0x00, EncodeSpritePayload(1));

  const int expected_write_pos = FindMaxUsedSpriteAddress(rom_.get());
  auto status = RelocateSpriteData(rom_.get(), 0, EncodeSpritePayload(2));
  ASSERT_TRUE(status.ok()) << status.message();

  const uint32_t snes = PcToSnes(expected_write_pos);
  const int ptr_off = sprite_table_pc_ + 0;
  EXPECT_EQ(rom_->data()[ptr_off], snes & 0xFF);
  EXPECT_EQ(rom_->data()[ptr_off + 1], (snes >> 8) & 0xFF);
}

TEST_F(SpriteRelocationTest, RelocateSpriteData_PreservesUnsharedOldSlot) {
  SetAllRoomPointers(kSpritesData + 0x20);
  SetRoomPointer(0, kSpritesData);
  WriteSpriteStream(kSpritesData + 0x20, 0x00, EncodeSpritePayload(0));
  const auto old_payload = EncodeSpritePayload(2);
  WriteSpriteStream(kSpritesData, 0x00, old_payload);

  auto status = RelocateSpriteData(rom_.get(), 0, EncodeSpritePayload(4));
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(rom_->data()[kSpritesData], 0x00);
  for (size_t i = 0; i < old_payload.size(); ++i) {
    EXPECT_EQ(rom_->data()[kSpritesData + 1 + i], old_payload[i]);
  }
}

TEST_F(SpriteRelocationTest, RelocateSpriteData_PreservesSharedOldSlot) {
  SetAllRoomPointers(kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x20);
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x20, 0x00, EncodeSpritePayload(0));

  auto status = RelocateSpriteData(rom_.get(), 0, EncodeSpritePayload(1));
  ASSERT_TRUE(status.ok()) << status.message();

  // Shared stream must remain valid for other rooms still pointing at it.
  EXPECT_EQ(rom_->data()[kSpritesData], 0x00);
  EXPECT_EQ(rom_->data()[kSpritesData + 1], 0xFF);
}

TEST_F(SpriteRelocationTest, SaveSprites_InsufficientHeadroomFailsClosed) {
  SetAllRoomPointers(kSpritesData + 0x04);
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x02);
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x02, 0x00, EncodeSpritePayload(0));

  Room room(0, rom_.get());
  AddSprites(&room, 1, 0x55);
  const auto before = rom_->vector();
  auto status = room.SaveSprites();
  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);

  EXPECT_EQ(GetRoomPointerPc(0), kSpritesData);
  EXPECT_EQ(rom_->vector(), before);
  EXPECT_TRUE(room.sprites_dirty());
}

TEST_F(SpriteRelocationTest, SaveSprites_InPlaceStillWorks) {
  SetAllRoomPointers(kSpritesData + 0x80);
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x20);
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x20, 0x00, EncodeSpritePayload(0));

  Room room(0, rom_.get());
  AddSprites(&room, 1, 0x33);
  auto status = room.SaveSprites();
  ASSERT_TRUE(status.ok()) << status.message();

  EXPECT_EQ(GetRoomPointerPc(0), kSpritesData);
  EXPECT_EQ(rom_->data()[kSpritesData], 0x00);
  EXPECT_EQ(rom_->data()[kSpritesData + 4], 0xFF);
}

TEST_F(SpriteRelocationTest, SaveSprites_InPlaceRoundTrip) {
  SetAllRoomPointers(kSpritesData + 0x40);
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x20);
  WriteSpriteStream(kSpritesData, 0x01, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x20, 0x00, EncodeSpritePayload(0));

  Room room(0, rom_.get());
  room.GetSprites().emplace_back(0xA3, 10, 12, 0, 0);
  room.GetSprites().emplace_back(0x21, 14, 18, 0, 0);
  room.MarkSpritesDirty();
  auto save_status = room.SaveSprites();
  ASSERT_TRUE(save_status.ok()) << save_status.message();

  room.LoadSprites();
  ASSERT_EQ(room.GetSprites().size(), 2u);
  EXPECT_EQ(room.GetSprites()[0].id(), 0xA3);
  EXPECT_EQ(room.GetSprites()[1].id(), 0x21);
}

TEST_F(SpriteRelocationTest, SaveSprites_DoesNotRelocateMultipleRooms) {
  SetAllRoomPointers(kSpritesData + 0x08);
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x02);
  SetRoomPointer(2, kSpritesData + 0x04);
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x02, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x04, 0x00, EncodeSpritePayload(0));

  Room room_a(0, rom_.get());
  AddSprites(&room_a, 1, 0x60);
  EXPECT_EQ(room_a.SaveSprites().code(), absl::StatusCode::kResourceExhausted);

  Room room_b(1, rom_.get());
  AddSprites(&room_b, 2, 0x70);
  EXPECT_EQ(room_b.SaveSprites().code(), absl::StatusCode::kResourceExhausted);

  EXPECT_EQ(GetRoomPointerPc(0), kSpritesData);
  EXPECT_EQ(GetRoomPointerPc(1), kSpritesData + 0x02);
}

TEST_F(SpriteRelocationTest, RelocateSpriteData_RegionFull) {
  SetRoomPointer(kNumberOfRooms - 1, kSpritesEndData - 2);
  WriteSpriteStream(kSpritesEndData - 2, 0x00, EncodeSpritePayload(0));

  auto status = RelocateSpriteData(rom_.get(), 0, EncodeSpritePayload(1));
  EXPECT_EQ(status.code(), absl::StatusCode::kResourceExhausted);
}

TEST_F(SpriteRelocationTest, RelocateSpriteData_EmptyRoom) {
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x20);
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x20, 0x00, EncodeSpritePayload(0));

  auto status = RelocateSpriteData(rom_.get(), 0, EncodeSpritePayload(0));
  ASSERT_TRUE(status.ok()) << status.message();

  const int relocated_pc = GetRoomPointerPc(0);
  EXPECT_EQ(rom_->data()[relocated_pc], 0x00);
  EXPECT_EQ(rom_->data()[relocated_pc + 1], 0xFF);
}

TEST_F(SpriteRelocationTest, RelocateSpriteData_RejectsMalformedPayload) {
  SetRoomPointer(0, kSpritesData);
  SetRoomPointer(1, kSpritesData + 0x20);
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x20, 0x00, EncodeSpritePayload(0));

  std::vector<uint8_t> malformed = {0x10, 0xFF};  // Not N*3 + terminator.
  auto status = RelocateSpriteData(rom_.get(), 0, malformed);
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

TEST_F(SpriteRelocationTest, FindMaxUsedSpriteAddress_LastRoom) {
  SetRoomPointer(kNumberOfRooms - 1, kSpritesData + 0x60);
  WriteSpriteStream(kSpritesData + 0x60, 0x00, EncodeSpritePayload(3));

  EXPECT_EQ(FindMaxUsedSpriteAddress(rom_.get()), kSpritesData + 0x60 + 11);
}

TEST_F(SpriteRelocationTest,
       FindMaxUsedSpriteAddress_IncludesStreamCrossingSpritesDataStart) {
  // Mirror Oracle room $3A starting before kSpritesData (0x4D8AF) and extending
  // past kSpritesData without other rooms still pointing into the middle of it.
  SetAllRoomPointers(kSpritesData - 1);
  WriteSpriteStream(kSpritesData - 1, 0x00, EncodeSpritePayload(2));

  EXPECT_EQ(FindMaxUsedSpriteAddress(rom_.get()), (kSpritesData - 1) + 8);
}

TEST_F(SpriteRelocationTest,
       PlanBank09SpriteRelocation_ChecksSlackInhabitedRegionAndBounds) {
  SetAllRoomPointers(kSpritesData + 0x20);
  SetRoomPointer(0, kSpritesData);
  WriteSpriteStream(kSpritesData, 0x02, EncodeSpritePayload(0));
  WriteSpriteStream(kSpritesData + 0x20, 0x00, EncodeSpritePayload(1));

  const auto payload = EncodeSpritePayload(2, 0x40);
  auto plan =
      PlanBank09SpriteRelocation(rom_->vector(), 0, payload,
                                 /*require_inhabited_vanilla_region=*/true);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->source_data_pc, static_cast<uint32_t>(kSpritesData));
  EXPECT_EQ(plan->target_data_pc, static_cast<uint32_t>(kSpritesData + 0x25));
  EXPECT_EQ(plan->source_snes_address, PcToSnes(kSpritesData));
  EXPECT_EQ(plan->target_snes_address, PcToSnes(kSpritesData + 0x25));
  EXPECT_EQ(plan->relocated_stream.size(), 1u + payload.size());
  EXPECT_EQ(plan->relocated_stream.front(), 0x02);
  EXPECT_EQ(plan->relocated_stream.back(), 0xFF);

  // Non-empty non-slack bytes at the tail must refuse cleanly.
  rom_->mutable_data()[kSpritesData + 0x26] = 0x22;
  auto non_slack = PlanBank09SpriteRelocation(
      rom_->vector(), 0, payload, /*require_inhabited_vanilla_region=*/true);
  EXPECT_EQ(non_slack.status().code(), absl::StatusCode::kPermissionDenied);
  rom_->mutable_data()[kSpritesData + 0x26] = 0x00;

  // When all rooms live outside [kSpritesDataEmptyRoom, kSpritesDataEndExclusive),
  // inhabited check fails closed without --manifest.
  SetAllRoomPointers(0x048400);
  WriteSpriteStream(0x048400, 0x00, EncodeSpritePayload(0));
  auto outside = PlanBank09SpriteRelocation(
      rom_->vector(), 0, payload, /*require_inhabited_vanilla_region=*/true);
  EXPECT_EQ(outside.status().code(), absl::StatusCode::kResourceExhausted);
}

TEST_F(
    SpriteRelocationTest,
    PlanBank09SpriteRelocation_OosrFallbackUsesVerifiedZeroPoolWhenTailFull) {
  // Set up an OOSR v2 ROM where a trailing vanilla room ($00F7) occupies the
  // tail right up to kSpritesDataEndExclusive, while the OOSR bank-$09 pool
  // between $09:EAEC and $09:EC00 (and $09:EC20..$09:EC88) holds verified zero
  // bytes.
  const uint32_t d = kExpandedRoomMetadataPc;
  auto* raw = rom_->mutable_data();
  std::copy(kExpandedRoomMetadataMagic.begin(),
            kExpandedRoomMetadataMagic.end(), raw + d);
  raw[d + 4] = 0x02;
  raw[d + 5] = 0x00;
  raw[d + 6] = kMaxOosrV2DungeonRooms & 0xFF;
  raw[d + 7] = kMaxOosrV2DungeonRooms >> 8;
  auto write_long = [&](uint32_t pc, uint32_t val) {
    raw[pc] = val & 0xFF;
    raw[pc + 1] = (val >> 8) & 0xFF;
    raw[pc + 2] = (val >> 16) & 0xFF;
  };
  auto write_word = [&](uint32_t pc, uint16_t val) {
    raw[pc] = val & 0xFF;
    raw[pc + 1] = (val >> 8) & 0xFF;
  };
  write_long(d + 0x08, kOosrV1SpritePointersSnes);
  write_long(d + 0x0C, kOosrV1MessageIdsSnes);
  write_word(d + 0x10, 0x00FF);
  write_word(d + 0x12, kOosrV2RoomBase);
  write_long(d + 0x14, kOosrV2HeaderPointersSnes);
  write_long(d + 0x18, kOosrV2SpritePointersSnes);
  write_long(d + 0x1C, kOosrV2MessageIdsSnes);

  const uint32_t v1_pc = SnesToPc(kOosrV1SpritePointersSnes);  // 0x04EABC
  const uint32_t v2_pc = SnesToPc(kOosrV2SpritePointersSnes);  // 0x04EC00
  const uint32_t empty_pc = v1_pc + 24 * 2;                    // 0x04EAEC
  const uint32_t tail_pc = kSpritesEndData - 4;                // 0x04EC9B

  SetAllRoomPointers(kSpritesData);
  WriteSpriteStream(kSpritesData, 0x00, EncodeSpritePayload(0));
  SetRoomPointer(0xF7, tail_pc);
  WriteSpriteStream(tail_pc, 0x00, EncodeSpritePayload(1, 0x20));

  // Shared empty list at $09:EAEC + unreferenced non-zero bytes at $09:EAEE.
  WriteSpriteStream(empty_pc, 0x00, EncodeSpritePayload(0));
  raw[empty_pc + 2] = 0x55;
  raw[empty_pc + 3] = 0xAA;

  for (int r = kNumberOfRooms; r < kMaxOosrV1DungeonRooms; ++r) {
    write_word(v1_pc + (r - kNumberOfRooms) * 2, PcToSnes(empty_pc) & 0xFFFF);
  }
  for (int r = kOosrV2RoomBase; r < kMaxOosrV2DungeonRooms; ++r) {
    write_word(v2_pc + (r - kOosrV2RoomBase) * 2, PcToSnes(empty_pc) & 0xFFFF);
  }

  // Relocating OOSR room $012C must skip empty_pc and the non-zero bytes,
  // landing cleanly at empty_pc + 4 (0x04EAF0) without clobbering anything.
  const std::vector<uint8_t> ganondorf_payload = {0x17, 0x07, 0xD3, 0xFF};
  const auto plan =
      PlanBank09SpriteRelocation(rom_->vector(), 0x012C, ganondorf_payload,
                                 /*require_inhabited_vanilla_region=*/true);
  ASSERT_TRUE(plan.ok()) << plan.status();
  EXPECT_EQ(plan->target_data_pc, empty_pc + 4);
  EXPECT_EQ(plan->pointer_slot_pc, v1_pc + (0x12C - kNumberOfRooms) * 2);

  ASSERT_TRUE(RelocateSpriteData(rom_.get(), 0x012C, ganondorf_payload).ok());

  // Second OOSR room ($0142) must skip $012C's 5-byte stream and update the v2
  // split table at $09:EC04.
  const std::vector<uint8_t> v2_payload = {0x08, 0x09, 0x41, 0xFF};
  const auto plan2 =
      PlanBank09SpriteRelocation(rom_->vector(), 0x0142, v2_payload,
                                 /*require_inhabited_vanilla_region=*/true);
  ASSERT_TRUE(plan2.ok()) << plan2.status();
  EXPECT_EQ(plan2->target_data_pc, empty_pc + 4 + 5);
  EXPECT_EQ(plan2->pointer_slot_pc, v2_pc + (0x142 - kOosrV2RoomBase) * 2);
  ASSERT_TRUE(RelocateSpriteData(rom_.get(), 0x0142, v2_payload).ok());

  // Verify cold Room::LoadSprites readback on $012C and $0142.
  Room room_12c(0x012C, rom_.get());
  room_12c.LoadSprites();
  ASSERT_EQ(room_12c.GetSprites().size(), 1u);
  EXPECT_EQ(room_12c.GetSprites()[0].id(), 0xD3);
  EXPECT_EQ(room_12c.GetSprites()[0].x(), 7);
  EXPECT_EQ(room_12c.GetSprites()[0].y(), 23);

  Room room_142(0x0142, rom_.get());
  room_142.LoadSprites();
  ASSERT_EQ(room_142.GetSprites().size(), 1u);
  EXPECT_EQ(room_142.GetSprites()[0].id(), 0x41);
  EXPECT_EQ(room_142.GetSprites()[0].x(), 9);
  EXPECT_EQ(room_142.GetSprites()[0].y(), 8);

  // Fill every remaining byte in the OOSR pool with non-zero bytes and verify
  // relocation fails closed with kResourceExhausted.
  std::fill(raw + empty_pc + 4 + 10, raw + v2_pc, 0xEE);
  std::fill(raw + v2_pc + kOosrV2ExtraRoomCount * 2, raw + tail_pc, 0xEE);
  const auto exhausted =
      PlanBank09SpriteRelocation(rom_->vector(), 0x012D, ganondorf_payload,
                                 /*require_inhabited_vanilla_region=*/true);
  EXPECT_EQ(exhausted.status().code(), absl::StatusCode::kResourceExhausted);
}

}  // namespace test
}  // namespace zelda3
}  // namespace yaze
