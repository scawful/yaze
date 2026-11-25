#include "zelda3/sprite/sprite_rom_properties.h"

#include <algorithm>

#include "absl/strings/str_format.h"
#include "rom/rom.h"
#include "rom/snes.h"

namespace yaze::zelda3 {
namespace {

constexpr std::array<uint32_t, 8> kTableSnesBases = {
    kSpritePropOamHarmSnes,   kSpritePropHealthSnes,
    kSpritePropBumpSnes,      kSpritePropOamPropSnes,
    kSpritePropHitboxSnes,    kSpritePropTileInteractionSnes,
    kSpritePropPrizePackSnes, kSpritePropDeflectionSnes,
};

absl::Status ValidateSpriteRomAccess(const Rom& rom, uint8_t sprite_id) {
  if (!rom.is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  if (sprite_id > kMaxVanillaSpritePropertyId) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Sprite ID $%02X exceeds vanilla property table range ($00-$%02X)",
        sprite_id, kMaxVanillaSpritePropertyId));
  }
  for (uint32_t snes_base : kTableSnesBases) {
    const uint32_t pc = SnesToPc(snes_base + sprite_id);
    if (pc >= rom.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "ROM too small for sprite property table at PC 0x%06X", pc));
    }
  }
  return absl::OkStatus();
}

}  // namespace

SpriteRomProperties DecodeSpriteRomBytes(uint8_t sprite_id,
                                         const std::array<uint8_t, 8>& raw) {
  SpriteRomProperties props;
  props.sprite_id = sprite_id;

  const uint8_t oam_harm = raw[0];
  props.oam_tile_count = static_cast<uint8_t>(oam_harm & 0x1Fu);
  props.oam_harm_bit5 = (oam_harm & 0x20u) != 0;
  props.fast = (oam_harm & 0x40u) != 0;
  props.harmless = (oam_harm & 0x80u) != 0;

  props.hp = raw[1];

  const uint8_t bump = raw[2];
  props.damage_subclass = static_cast<uint8_t>(bump & 0x0Fu);
  props.bump_high_flags = static_cast<uint8_t>((bump >> 4) & 0x0Fu);

  const uint8_t oam_prop = raw[3];
  props.name_table = static_cast<uint8_t>(oam_prop & 0x01u);
  props.palette = static_cast<uint8_t>((oam_prop >> 1) & 0x07u);
  props.shadow = (oam_prop & 0x10u) != 0;
  props.small_shadow = (oam_prop & 0x20u) != 0;
  props.impervious = (oam_prop & 0x40u) != 0;
  props.custom_death = (oam_prop & 0x80u) != 0;

  const uint8_t hitbox = raw[4];
  props.hitbox_id = static_cast<uint8_t>(hitbox & 0x1Fu);
  props.persist = (hitbox & 0x20u) != 0;
  props.statis = (hitbox & 0x40u) != 0;
  props.collision_layer = (hitbox & 0x80u) != 0;

  const uint8_t tile_int = raw[5];
  props.can_fall = (tile_int & 0x01u) != 0;
  props.is_boss = (tile_int & 0x02u) != 0;
  props.tile_interaction_bit2 = (tile_int & 0x04u) != 0;
  props.deflect_arrows = (tile_int & 0x08u) != 0;
  props.tile_interaction_high = static_cast<uint8_t>((tile_int >> 4) & 0x0Fu);

  const uint8_t prize = raw[6];
  props.prize_pack = static_cast<uint8_t>(prize & 0x0Fu);
  props.damage_sound = (prize & 0x10u) != 0;
  props.blockable = (prize & 0x20u) != 0;
  props.water_sprite = (prize & 0x40u) != 0;
  props.interaction = (prize & 0x80u) != 0;

  const uint8_t deflection = raw[7];
  props.deflection_bit0 = (deflection & 0x01u) != 0;
  props.impervious_arrow = (deflection & 0x02u) != 0;
  props.impervious_melee = (deflection & 0x04u) != 0;
  props.deflection_bit3 = (deflection & 0x08u) != 0;
  props.deflect_projectiles = (deflection & 0x10u) != 0;
  props.statue = (deflection & 0x20u) != 0;
  props.deflection_bit6 = (deflection & 0x40u) != 0;
  props.deflection_bit7 = (deflection & 0x80u) != 0;

  return props;
}

std::array<uint8_t, 8> EncodeSpriteRomBytes(const SpriteRomProperties& props) {
  std::array<uint8_t, 8> raw{};

  raw[0] = static_cast<uint8_t>(
      (props.oam_tile_count & 0x1Fu) | (props.oam_harm_bit5 ? 0x20u : 0u) |
      (props.fast ? 0x40u : 0u) | (props.harmless ? 0x80u : 0u));

  raw[1] = props.hp;

  raw[2] = static_cast<uint8_t>((props.damage_subclass & 0x0Fu) |
                                ((props.bump_high_flags & 0x0Fu) << 4));

  raw[3] = static_cast<uint8_t>(
      (props.name_table & 0x01u) | ((props.palette & 0x07u) << 1) |
      (props.shadow ? 0x10u : 0u) | (props.small_shadow ? 0x20u : 0u) |
      (props.impervious ? 0x40u : 0u) | (props.custom_death ? 0x80u : 0u));

  raw[4] = static_cast<uint8_t>(
      (props.hitbox_id & 0x1Fu) | (props.persist ? 0x20u : 0u) |
      (props.statis ? 0x40u : 0u) | (props.collision_layer ? 0x80u : 0u));

  raw[5] = static_cast<uint8_t>((props.can_fall ? 0x01u : 0u) |
                                (props.is_boss ? 0x02u : 0u) |
                                (props.tile_interaction_bit2 ? 0x04u : 0u) |
                                (props.deflect_arrows ? 0x08u : 0u) |
                                ((props.tile_interaction_high & 0x0Fu) << 4));

  raw[6] = static_cast<uint8_t>(
      (props.prize_pack & 0x0Fu) | (props.damage_sound ? 0x10u : 0u) |
      (props.blockable ? 0x20u : 0u) | (props.water_sprite ? 0x40u : 0u) |
      (props.interaction ? 0x80u : 0u));

  raw[7] = static_cast<uint8_t>((props.deflection_bit0 ? 0x01u : 0u) |
                                (props.impervious_arrow ? 0x02u : 0u) |
                                (props.impervious_melee ? 0x04u : 0u) |
                                (props.deflection_bit3 ? 0x08u : 0u) |
                                (props.deflect_projectiles ? 0x10u : 0u) |
                                (props.statue ? 0x20u : 0u) |
                                (props.deflection_bit6 ? 0x40u : 0u) |
                                (props.deflection_bit7 ? 0x80u : 0u));

  return raw;
}

absl::StatusOr<SpriteRomProperties> ReadSpriteRomProperties(const Rom& rom,
                                                            uint8_t sprite_id) {
  const auto status = ValidateSpriteRomAccess(rom, sprite_id);
  if (!status.ok()) {
    return status;
  }
  std::array<uint8_t, 8> raw{};
  for (size_t i = 0; i < kTableSnesBases.size(); ++i) {
    const uint32_t pc = SnesToPc(kTableSnesBases[i] + sprite_id);
    auto byte = rom.ReadByte(static_cast<int>(pc));
    if (!byte.ok()) {
      return byte.status();
    }
    raw[i] = *byte;
  }
  return DecodeSpriteRomBytes(sprite_id, raw);
}

absl::Status WriteSpriteRomProperties(Rom& rom, uint8_t sprite_id,
                                      const SpriteRomProperties& props) {
  const auto status = ValidateSpriteRomAccess(rom, sprite_id);
  if (!status.ok()) {
    return status;
  }
  const auto raw = EncodeSpriteRomBytes(props);
  for (size_t i = 0; i < kTableSnesBases.size(); ++i) {
    const uint32_t pc = SnesToPc(kTableSnesBases[i] + sprite_id);
    const auto write_status = rom.WriteByte(static_cast<int>(pc), raw[i]);
    if (!write_status.ok()) {
      return write_status;
    }
  }
  return absl::OkStatus();
}

}  // namespace yaze::zelda3
