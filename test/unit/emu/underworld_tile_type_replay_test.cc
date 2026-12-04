/**
 * @file underworld_tile_type_replay_test.cc
 * @brief Z1: room collision follows tile-type hooks yaze cannot decode
 *        (Oracle of Secrets WallSel_HeaderGfx / WallSel_LoadTileAttr).
 */

#include "app/emu/render/underworld_tile_type_replay.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "rom/rom.h"
#include "zelda3/dungeon/game_tilemap_comparison.h"
#include "zelda3/dungeon/room_collision.h"

namespace yaze {
namespace emu {
namespace {

constexpr int kUnderworldTileTypes = 0x071659;  // $0E:9659
constexpr int kLoadCustomTileTypes = 0x07142A;  // $0E:942A
constexpr int kHeaderBlocksetLoad = 0x00B641;   // $01:B641
constexpr int kHeaderHook = 0x100000;           // $20:8000
constexpr int kLoaderHook = 0x100100;           // $20:8100
constexpr uint16_t kDoorChar = 0x0A3;

void Put(std::vector<uint8_t>& data, int pc, std::vector<uint8_t> bytes) {
  for (uint8_t b : bytes) {
    data[static_cast<size_t>(pc++)] = b;
  }
}

// A ROM shaped like Oracle's wall-kit hooks:
//   $01:B641 JSL $20:8000  INY : LDA [$0D],Y : STA $0AA2, then room $4A
//                          moves $0AA2 to kit row $17.
//   $0E:942A JSL $20:8100  kit row $17 opens char $0A3 (static type $02)
//                          and sets char $140 to $77; other rows set $55.
class UnderworldTileTypeReplayTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::vector<uint8_t> data(0x200000, 0);
    data[kUnderworldTileTypes + kDoorChar] = 0x02;  // solid door-frame row
    data[kUnderworldTileTypes + 0x005] = 0x27;
    Put(data, kHeaderBlocksetLoad, {0x22, 0x00, 0x80, 0x20, 0xEA, 0xEA});
    Put(data, kHeaderHook,
        {0xC8,                    // INY
         0xB7, 0x0D,              // LDA [$0D],Y
         0x8F, 0xA2, 0x0A, 0x7E,  // STA.l $7E0AA2
         0xC2, 0x20,              // REP #$20
         0xA5, 0xA0,              // LDA $A0
         0xC9, 0x4A, 0x00,        // CMP #$004A
         0xE2, 0x20,              // SEP #$20
         0xD0, 0x06,              // BNE +6
         0xA9, 0x17,              // LDA #$17
         0x8F, 0xA2, 0x0A, 0x7E,  // STA.l $7E0AA2
         0x6B});                  // RTL
    Put(data, kLoadCustomTileTypes, {0x22, 0x00, 0x81, 0x20, 0x6B});
    Put(data, kLoaderHook, {0xE2, 0x30,              // SEP #$30
                            0xAF, 0xA2, 0x0A, 0x7E,  // LDA.l $7E0AA2
                            0xC9, 0x17,              // CMP #$17
                            0xD0, 0x0D,              // BNE plain
                            0xA9, 0x00,              // LDA #$00
                            0x8F, 0xA3, 0xFE, 0x7E,  // STA.l $7EFEA3
                            0xA9, 0x77,              // LDA #$77
                            0x8F, 0x40, 0xFF, 0x7E,  // STA.l $7EFF40
                            0x6B,                    // RTL
                            0xA9, 0x55,              // plain: LDA #$55
                            0x8F, 0x40, 0xFF, 0x7E,  // STA.l $7EFF40
                            0x6B});                  // RTL
    ASSERT_TRUE(rom_.LoadFromData(data).ok());
  }

  void TearDown() override { zelda3::SetUnderworldTileTypeReplayer(nullptr); }

  zelda3::UnderworldTileTypeReplayRequest Request(int room_id) const {
    zelda3::UnderworldTileTypeReplayRequest request;
    request.room_id = room_id;
    request.blockset = 0x04;
    request.defaults = zelda3::LoadUnderworldTileAttributeTable(rom_, 0x04);
    return request;
  }

  Rom rom_;
};

TEST_F(UnderworldTileTypeReplayTest, HookedRomNeedsReplay) {
  EXPECT_TRUE(zelda3::UnderworldTileTypesNeedReplay(rom_));
  EXPECT_EQ(zelda3::ResolveCustomTileTypeTable(rom_).source,
            zelda3::CustomTileTypeSource::kUnrecognizedHook);
}

TEST_F(UnderworldTileTypeReplayTest, ReplayRunsHeaderAndLoaderHooksPerRoom) {
  const auto kit_room = ReplayUnderworldTileTypes(rom_, Request(0x4A));
  ASSERT_TRUE(kit_room.has_value());
  EXPECT_EQ((*kit_room)[kDoorChar], 0x00);
  EXPECT_EQ((*kit_room)[0x140], 0x77);
  EXPECT_EQ((*kit_room)[0x005], 0x27);  // untouched defaults survive

  const auto plain_room = ReplayUnderworldTileTypes(rom_, Request(0x4B));
  ASSERT_TRUE(plain_room.has_value());
  EXPECT_EQ((*plain_room)[kDoorChar], 0x02);
  EXPECT_EQ((*plain_room)[0x140], 0x55);
}

TEST_F(UnderworldTileTypeReplayTest, CollisionMapUsesRegisteredReplay) {
  zelda3::RoomCollisionInput input;
  input.room_id = 0x4A;
  input.blockset = 0x04;
  input.tilemaps.bg1.assign(zelda3::kRoomTilemapWords, 0);
  input.tilemaps.bg2.assign(zelda3::kRoomTilemapWords, 0);
  // The S door-frame row (y=58) the static table makes solid.
  for (int x = 30; x < 34; ++x) {
    input.tilemaps.bg1[58 * 64 + x] = kDoorChar;
  }

  // Without a replayer the static (vanilla-table) type stays.
  bool replayed = true;
  auto table = zelda3::LoadRoomTileAttributeTable(rom_, 0x4A, 0x04, &replayed);
  EXPECT_FALSE(replayed);
  EXPECT_EQ(table[kDoorChar], 0x02);
  EXPECT_EQ(zelda3::ComputeRoomCollisionMaps(rom_, input).upper(30, 58), 0x02);

  RegisterUnderworldTileTypeReplayer();
  table = zelda3::LoadRoomTileAttributeTable(rom_, 0x4A, 0x04, &replayed);
  EXPECT_TRUE(replayed);
  EXPECT_EQ(table[kDoorChar], 0x00);
  const auto maps = zelda3::ComputeRoomCollisionMaps(rom_, input);
  for (int x = 30; x < 34; ++x) {
    EXPECT_EQ(maps.upper(x, 58), 0x00) << "x=" << x;
  }
}

TEST_F(UnderworldTileTypeReplayTest, RunawayHookFallsBackToStaticTable) {
  std::vector<uint8_t> data(rom_.vector());
  data[kLoaderHook] = 0x80;  // BRA -2: never returns
  data[kLoaderHook + 1] = 0xFE;
  Rom looping;
  ASSERT_TRUE(looping.LoadFromData(data).ok());
  EXPECT_FALSE(ReplayUnderworldTileTypes(looping, Request(0x4A)).has_value());

  RegisterUnderworldTileTypeReplayer();
  bool replayed = true;
  const auto table =
      zelda3::LoadRoomTileAttributeTable(looping, 0x4A, 0x04, &replayed);
  EXPECT_FALSE(replayed);
  EXPECT_EQ(table[kDoorChar], 0x02);
}

}  // namespace
}  // namespace emu
}  // namespace yaze
