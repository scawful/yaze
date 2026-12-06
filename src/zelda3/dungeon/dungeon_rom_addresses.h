#ifndef YAZE_APP_ZELDA3_DUNGEON_ROM_ADDRESSES_H
#define YAZE_APP_ZELDA3_DUNGEON_ROM_ADDRESSES_H

#include <array>  // Added for std::array
#include <cstddef>
#include <cstdint>
#include <span>

#include "zelda3/dungeon/dungeon_room_layout.h"

namespace yaze {
namespace zelda3 {

// ============================================================================
// Dungeon ROM Address Constants
// ============================================================================
// This file contains all ROM addresses for dungeon-related data in ALTTP.
// Organized by category for readability and maintainability.

// === Room Data Pointers ===
constexpr int kRoomObjectLayoutPointer = 0x882D;  // Layout pointer table
constexpr int kRoomObjectPointer = 0x874C;        // Object data pointer (Long)
constexpr int kRoomHeaderPointer = 0xB5DD;        // Room header pointer (LONG)
constexpr int kRoomHeaderPointerBank = 0xB5E7;    // Room header bank byte

struct DungeonObjectDataRegion {
  int begin;
  int end;
};

// Half-open ZScream room-object sections. In-place saves may use the containing
// section's end as a physical boundary when there is no later room pointer.
constexpr std::array<DungeonObjectDataRegion, 5> kDungeonObjectDataRegions = {{
    {0x050008, 0x053730},
    {0x0F878A, 0x100000},
    {0x01EB90, 0x020000},
    {0x138000, 0x140000},
    {0x148000, 0x150000},
}};

constexpr int GetDungeonObjectDataRegionEnd(int pc_address) {
  for (const auto& region : kDungeonObjectDataRegions) {
    if (pc_address >= region.begin && pc_address < region.end) {
      return region.end;
    }
  }
  return -1;
}

// === Palette Data ===
constexpr int kDungeonsMainBgPalettePointers = 0xDEC4B;  // JP Same
constexpr int kDungeonsPalettes = 0xDD734;               // Dungeon palette data

// === Item & Sprite Data ===
constexpr int kRoomItemsPointers = 0xDB69;  // JP 0xDB67
constexpr int kRoomItemsDataEnd = 0xE6B2;   // Exclusive PC boundary
// RevealPotItem ($01:E6B2) is the only runtime reader of pot-item data. It
// reads a 16-bit pointer from kRoomItemsPointers and takes the data bank from
// the immediate `LDA.w #$0001` at $01:E6C7 (bytes A9 01 00 at PC
// 0xE6C7-0xE6C9). The low operand byte is the bank of every pot-item stream;
// a hack relocates the streams by patching that byte. The pointer table
// itself never moves.
constexpr int kRoomItemsBankOpcode = 0xE6C7;       // A9 (LDA #imm16)
constexpr int kRoomItemsBankOperand = 0xE6C8;      // Data bank, vanilla 0x01
constexpr int kRoomItemsBankOperandHigh = 0xE6C9;  // Always 0x00
constexpr uint8_t kRoomItemsVanillaDataBank = 0x01;
constexpr int kRoomsSpritePointer = 0x4C298;    // JP Same (2-byte bank 09D62E)
constexpr int kSpriteBlocksetPointer = 0x5B57;  // Sprite graphics pointer
// Dungeon IDs index the 144-entry graphics table after its first 64 groups.
constexpr int kMaxDungeonSpriteset = 0x4F;

// === Graphics Data ===
constexpr int kGfxGroupsPointer = 0x6237;    // Graphics group table
constexpr int kTileAddress = 0x001B52;       // Main tile graphics
constexpr int kTileAddressFloor = 0x001B5A;  // Floor tile graphics

// === Block Data ===
constexpr int kBlocksLength = 0x8896;     // Word value
constexpr int kBlocksPointer1 = 0x15AFA;  // Block data pointer 1
constexpr int kBlocksPointer2 = 0x15B01;  // Block data pointer 2
constexpr int kBlocksPointer3 = 0x15B08;  // Block data pointer 3
constexpr int kBlocksPointer4 = 0x15B0F;  // Block data pointer 4

// === Chests ===
// The value at kChestsLengthPointer is a byte length, not a record count.
// Vanilla reserves 0x01F8 bytes: 168 records at 3 bytes per record.
constexpr int kChestsLengthPointer = 0xEBF6;
constexpr int kChestsDataPointer1 = 0xEBFB;  // Chest data start
constexpr int kChestTableRecordSize = 3;
constexpr int kChestTableCapacityRecords = 168;
constexpr int kChestTableCapacityBytes =
    kChestTableRecordSize * kChestTableCapacityRecords;

// === Torches ===
constexpr int kTorchData = 0x2736A;            // JP 0x2704A
constexpr int kTorchesLengthPointer = 0x88C1;  // Torch count pointer

// === RoomsWithPitDamage gating table (legacy "pits" name) ===
//
// These constants name two operand slots inside the runtime routine
// `DetermineConsequencesOfFalling` at bank_07.asm:4193, NOT
// pit-position data fields. The table they describe is
// `RoomsWithPitDamage` (SNES $00:990C, PC 0x0190C) — a 57-entry
// list of room IDs in which falling deals damage instead of
// transitioning Link to a different floor. Per-pit positions and the
// per-room pit destination (`Room::pits_`) are stored elsewhere
// (room collision/layout for positions, room header for destination)
// and are unrelated to these two symbols.
//
// Layout:
//   PC 0x394A5     = 0xA2  (LDX.w opcode)
//   PC 0x394A6..7  = LDX.w immediate; low byte is the **maximum X
//                    offset** the CMP loop tests (NOT a byte count).
//                    Entries = (kPitCount / 2) + 1 = 57 in vanilla.
//   PC 0x394AA     = 0xDF  (CMP.l ,X opcode)
//   PC 0x394AB..D  = 3-byte SNES long-address operand pointing at
//                    the table base.
constexpr int kPitPointer = 0x394AB;  // CMP.l ,X long-address operand
constexpr int kPitCount = 0x394A6;    // LDX.w immediate (max X offset)

// === Doors ===
constexpr int kDoorPointers = 0xF83C0;        // Door data table
constexpr int kDoorGfxUp = 0x4D9E;            // Door graphics (up)
constexpr int kDoorGfxDown = 0x4E06;          // Door graphics (down)
constexpr int kDoorGfxCaveExitDown = 0x4E06;  // Cave exit door
constexpr int kDoorGfxLeft = 0x4E66;          // Door graphics (left)
constexpr int kDoorGfxRight = 0x4EC6;         // Door graphics (right)
constexpr int kDoorPosUp = 0x197E;            // Door position (up)
constexpr int kDoorPosDown = 0x1996;          // Door position (down)
constexpr int kDoorPosLeft = 0x19AE;          // Door position (left)
constexpr int kDoorPosRight = 0x19C6;         // Door position (right)

// === Sprites ===
constexpr int kSpritesData = 0x4D8B0;           // Sprite data start
constexpr int kSpritesDataEmptyRoom = 0x4D8AE;  // Empty room sprite marker
constexpr int kSpritesEndData = 0x4EC9E;        // Last valid data byte
constexpr int kSpritesDataEndExclusive =
    kSpritesEndData + 1;  // Half-open sprite data boundary
constexpr int kDungeonSpritePointers =
    0x090000;  // Dungeon sprite pointer table

// === Messages ===
constexpr int kMessagesIdDungeon =
    kLegacyMessagesIdDungeonPc;  // Dungeon message IDs
static_assert(kMessagesIdDungeon == 0x3F61D);

// === Custom Collision (ZScream expanded region) ===
constexpr int kCustomCollisionRoomPointers =
    0x128090;  // 320 rooms ($000-$13F) × 3 bytes; data starts at 0x128450
constexpr int kCustomCollisionDataPosition = 0x128450;
constexpr int kCustomCollisionDataEnd = 0x130000;

// === Water Fill Zones (Oracle of Secrets) ===
// Reserve a tail region inside the custom collision bank for editor-authored
// water fill zone data. This prevents collision writers from ever overwriting
// the water table.
//
// NOTE: This region is intentionally small; the format is compact (room list +
// offset lists). Oracle's table is under 1 KiB. The reserve was 8 KiB
// ($25:E000-$25:FFFF) until 2026-12-02, when collision data filled its region.
// It is now 4 KiB ($25:F000-$25:FFFF, PC 0x12F000), which gives custom
// collision 4 KiB more room. Oracle's Dungeons/Collision/water_collision.asm
// (Oracle_WaterFillTable) and generate_water_fill_table.py must match.
constexpr int kWaterFillTableReservedSize = 0x1000;  // 4 KiB
constexpr int kWaterFillTableStart =
    kCustomCollisionDataEnd - kWaterFillTableReservedSize;
constexpr int kWaterFillTableEnd = kCustomCollisionDataEnd;

// Soft end of collision data to avoid clobbering the reserved WaterFill table.
constexpr int kCustomCollisionDataSoftEnd = kWaterFillTableStart;

// === Room Metadata ===
constexpr int kNumberOfRooms =
    kLegacyDungeonRoomCount;  // Legacy dungeon rooms (0x00-0x127)
constexpr int kMaxNumberOfRooms =
    kMaxExpandedDungeonRooms;  // Maximum expanded rooms (0x000-0x13F)

// Stair objects (special handling)
constexpr uint16_t kStairsObjects[] = {0x139, 0x138, 0x13B, 0x12E, 0x12D};

// === ROM Region Guardrail Helpers ===
// These helpers centralize "does this ROM support feature X?" checks so the
// UI and save pipeline enforce the same boundaries.

constexpr bool HasCustomCollisionPointerTable(std::size_t rom_size,
                                              int room_count = kNumberOfRooms) {
  return room_count >= 0 &&
         static_cast<std::size_t>(kCustomCollisionRoomPointers) +
                 static_cast<std::size_t>(room_count) * 3u <=
             rom_size;
}

constexpr bool HasCustomCollisionDataRegion(std::size_t rom_size) {
  return static_cast<std::size_t>(kCustomCollisionDataPosition) < rom_size &&
         static_cast<std::size_t>(kCustomCollisionDataSoftEnd) <= rom_size;
}

constexpr bool HasCustomCollisionWriteSupport(std::size_t rom_size) {
  return HasCustomCollisionPointerTable(rom_size) &&
         HasCustomCollisionDataRegion(rom_size);
}

constexpr bool HasWaterFillReservedRegion(std::size_t rom_size) {
  return static_cast<std::size_t>(kWaterFillTableEnd) <= rom_size;
}

// === Layout Pointers (referenced in comments) ===
// Layout00 ptr: 0x47EF04
// Layout01 ptr: 0xAFEF04
// Layout02 ptr: 0xF0EF04
// Layout03 ptr: 0x4CF004
// Layout04 ptr: 0xA8F004
// Layout05 ptr: 0xECF004
// Layout06 ptr: 0x48F104
// Layout07 ptr: 0xA4F104

// === Notes ===
// - Layout arrays are NOT exactly the same as rooms
// - Object array is terminated by 0xFFFF (no layers)
// - In normal room, 0xFFFF goes to next layer (layers 0, 1, 2)

// Static pointers for the 8 predefined room layouts
static const std::array<int, 8> kRoomLayoutPointers = {
    0x04EF47, 0x04EFAF, 0x04EFF0, 0x04F04C,
    0x04F0A8, 0x04F0EC, 0x04F148, 0x04F1A4,
};

// Exclusive end of LayoutData_07; WaterOverlayData starts here (USDASM bank04).
// The fixed layouts occupy successive spans beginning at the pointers above.
inline constexpr int kRoomLayoutDataEnd = 0x04F1CD;

// Returns the SNES bank RevealPotItem loads pot-item streams from.
//
// Rule: when the ROM holds `A9 xx 00` at PC 0xE6C7-0xE6C9 the result is `xx`;
// any other byte pattern (short ROM, zero-filled test image, rewritten
// routine) falls back to the vanilla bank 0x01. The returned byte is not
// validated here. Every consumer must:
//   1. refuse a bank rejected by IsRoomItemsDataBankReadable(), and
//   2. bounds-check the resulting PC offset against the ROM size,
// and report either case as its existing null/invalid-pointer failure.
inline uint8_t ResolveRoomItemsDataBank(std::span<const uint8_t> rom) {
  if (rom.size() > static_cast<std::size_t>(kRoomItemsBankOperandHigh) &&
      rom[kRoomItemsBankOpcode] == 0xA9 &&
      rom[kRoomItemsBankOperandHigh] == 0x00) {
    return rom[kRoomItemsBankOperand];
  }
  return kRoomItemsVanillaDataBank;
}

// Banks $7E/$7F are WRAM, and LoROM maps their $FE/$FF mirrors onto the same
// PC range (0x3F0000-0x3FFFFF) that the editor treats as WRAM-backed. A
// pot-item operand naming one of them cannot be read from the ROM image.
constexpr bool IsRoomItemsDataBankReadable(uint8_t bank) {
  return bank != 0x7E && bank != 0x7F && bank != 0xFE && bank != 0xFF;
}

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_APP_ZELDA3_DUNGEON_ROM_ADDRESSES_H
