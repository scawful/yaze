#ifndef YAZE_ZELDA3_SPRITE_SPRITE_ROM_PROPERTIES_H_
#define YAZE_ZELDA3_SPRITE_SPRITE_ROM_PROPERTIES_H_

#include <array>
#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace yaze {
class Rom;

namespace zelda3 {

// Vanilla ALTTP LoROM sprite property tables in bank $0D (243 entries, IDs
// $00..$F2). Immediately after $0DB817 is executable routine
// SpritePrep_LoadProperties ($0DB818 / PC 0x06B818), so IDs >= $F3 must not be
// read or written from these vanilla tables.
//
// LoROM -> PC mapping via SnesToPc(addr) = (addr & 0x7FFF) + ((addr / 2) & 0xFF8000):
//   $0DB080 -> PC 0x06B080 : SpriteData_OAMHarm         ($0E40, X)
//   $0DB173 -> PC 0x06B173 : SpriteData_Health          ($0E50, X)
//   $0DB266 -> PC 0x06B266 : SpriteData_Bump            ($0CD2, X)
//   $0DB359 -> PC 0x06B359 : SpriteData_OAMProp         ($0E60, X / $0F50, X)
//   $0DB44C -> PC 0x06B44C : SpriteData_HitBox          ($0F60, X)
//   $0DB53F -> PC 0x06B53F : SpriteData_TileInteraction ($0B6B, X)
//   $0DB632 -> PC 0x06B632 : SpriteData_PrizePack       ($0BE0, X)
//   $0DB725 -> PC 0x06B725 : SpriteData_Deflection      ($0CAA, X)
inline constexpr uint8_t kMaxVanillaSpritePropertyId = 0xF2;

inline constexpr uint32_t kSpritePropOamHarmSnes = 0x0DB080;
inline constexpr uint32_t kSpritePropHealthSnes = 0x0DB173;
inline constexpr uint32_t kSpritePropBumpSnes = 0x0DB266;
inline constexpr uint32_t kSpritePropOamPropSnes = 0x0DB359;
inline constexpr uint32_t kSpritePropHitboxSnes = 0x0DB44C;
inline constexpr uint32_t kSpritePropTileInteractionSnes = 0x0DB53F;
inline constexpr uint32_t kSpritePropPrizePackSnes = 0x0DB632;
inline constexpr uint32_t kSpritePropDeflectionSnes = 0x0DB725;

inline constexpr uint32_t kSpritePropOamHarmPc = 0x06B080;
inline constexpr uint32_t kSpritePropHealthPc = 0x06B173;
inline constexpr uint32_t kSpritePropBumpPc = 0x06B266;
inline constexpr uint32_t kSpritePropOamPropPc = 0x06B359;
inline constexpr uint32_t kSpritePropHitboxPc = 0x06B44C;
inline constexpr uint32_t kSpritePropTileInteractionPc = 0x06B53F;
inline constexpr uint32_t kSpritePropPrizePackPc = 0x06B632;
inline constexpr uint32_t kSpritePropDeflectionPc = 0x06B725;

struct SpriteRomProperties {
  uint8_t sprite_id = 0;

  // $0DB080 (SpriteData_OAMHarm -> $0E40): hmwo oooo
  uint8_t oam_tile_count = 0;  // Bits 0..4 (0..31)
  bool oam_harm_bit5 = false;  // Bit 5 (preserved vanilla flag)
  bool fast = false;           // Bit 6 (!HVelocity)
  bool harmless = false;       // Bit 7 (!Harmless)

  // $0DB173 (SpriteData_Health -> $0E50)
  uint8_t hp = 0;  // 0..255

  // $0DB266 (SpriteData_Bump -> $0CD2): high nibble flags + damage subclass
  uint8_t damage_subclass = 0;  // Bits 0..3 (0..15)
  uint8_t bump_high_flags = 0;  // Bits 4..7 (0..15, preserved)

  // $0DB359 (SpriteData_OAMProp -> $0E60 / $0F50): nios pppt
  uint8_t name_table = 0;     // Bit 0 (0..1)
  uint8_t palette = 0;        // Bits 1..3 (0..7)
  bool shadow = false;        // Bit 4 (!Shadow)
  bool small_shadow = false;  // Bit 5 (!SmallShadow)
  bool impervious = false;    // Bit 6 (!ImperviousAll)
  bool custom_death = false;  // Bit 7 (!DeathAnimation)

  // $0DB44C (SpriteData_HitBox -> $0F60): isph hhhh
  uint8_t hitbox_id = 0;         // Bits 0..4 (0..31)
  bool persist = false;          // Bit 5 (!Persist)
  bool statis = false;           // Bit 6 (!Statis)
  bool collision_layer = false;  // Bit 7 (!CollisionLayer)

  // $0DB53F (SpriteData_TileInteraction -> $0B6B)
  bool can_fall = false;               // Bit 0 (!CanFall)
  bool is_boss = false;                // Bit 1 (!Boss)
  bool tile_interaction_bit2 = false;  // Bit 2 (preserved)
  bool deflect_arrows = false;         // Bit 3 (!DeflectArrow)
  uint8_t tile_interaction_high = 0;   // Bits 4..7 (0..15, preserved)

  // $0DB632 (SpriteData_PrizePack -> $0BE0): iwbs pppp
  uint8_t prize_pack = 0;     // Bits 0..3 (0..15)
  bool damage_sound = false;  // Bit 4 (!Sound)
  bool blockable = false;     // Bit 5 (!Blockable)
  bool water_sprite = false;  // Bit 6 (!WaterSprite)
  bool interaction = false;   // Bit 7 (!Interaction)

  // $0DB725 (SpriteData_Deflection -> $0CAA)
  bool deflection_bit0 = false;      // Bit 0 (preserved)
  bool impervious_arrow = false;     // Bit 1 (!ImperviousArrow)
  bool impervious_melee = false;     // Bit 2 (!ImpervSwordHammer)
  bool deflection_bit3 = false;      // Bit 3 (preserved)
  bool deflect_projectiles = false;  // Bit 4 (!DeflectProjectiles)
  bool statue = false;               // Bit 5 (!Statue)
  bool deflection_bit6 = false;      // Bit 6 (preserved)
  bool deflection_bit7 = false;      // Bit 7 (preserved)

  bool operator==(const SpriteRomProperties& other) const = default;
};

// Decodes all 8 vanilla per-sprite ROM property bytes for `sprite_id` into
// `SpriteRomProperties`.
SpriteRomProperties DecodeSpriteRomBytes(uint8_t sprite_id,
                                         const std::array<uint8_t, 8>& raw);

// Encodes `SpriteRomProperties` back into the 8 vanilla per-sprite ROM bytes
// matching `$0DB080..$0DB725` order.
std::array<uint8_t, 8> EncodeSpriteRomBytes(const SpriteRomProperties& props);

// Reads and decodes vanilla sprite ROM properties for `sprite_id` ($00..$F2).
absl::StatusOr<SpriteRomProperties> ReadSpriteRomProperties(const Rom& rom,
                                                            uint8_t sprite_id);

// Encodes and writes vanilla sprite ROM properties for `sprite_id` ($00..$F2).
absl::Status WriteSpriteRomProperties(Rom& rom, uint8_t sprite_id,
                                      const SpriteRomProperties& props);

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_ZELDA3_SPRITE_SPRITE_ROM_PROPERTIES_H_
