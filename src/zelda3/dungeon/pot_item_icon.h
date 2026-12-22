#ifndef YAZE_ZELDA3_DUNGEON_POT_ITEM_ICON_H_
#define YAZE_ZELDA3_DUNGEON_POT_ITEM_ICON_H_

#include <cstdint>
#include <optional>

namespace yaze::zelda3 {

// Number of pot item codes with a defined meaning ($00..$1B). It matches
// kPotItemNames (dungeon_entity_inspector.cc) and kSecretItemNames
// (overworld_item.h). Any larger byte is preserved by the room model and
// must be presented as unknown, never aliased to a known icon.
inline constexpr uint8_t kPotItemKnownCodeCount = 28;

enum class PotItemIconKind : uint8_t {
  kNothing,
  kGreenRupee,
  kBlueRupee,
  kHeart,
  kRandomDrop,
  kKey,
  kSmallMagic,
  kLargeMagic,
  kBomb,
  kArrow,
  kFairy,
  kRockHoarder,
  kBee,
  kCucco,
  kGreenSoldier,
  kBushStal,
  kBlueSoldier,
  kLandmine,
  kHole,
  kWarp,
  kStaircase,
  kBombable,
  kSwitch,
  kUnknown,
};

// The single code -> kind table for pot item icons. Code 4 rolls one of codes
// $13-$16 (green rupee, fairy, heart or nothing) each time; see SpawnSecret,
// $06:8275 in usdasm bank_06.
constexpr PotItemIconKind ClassifyPotItem(uint8_t item) {
  switch (item) {
    case 0:
    case 22:
      return PotItemIconKind::kNothing;
    case 1:
    case 19:
      return PotItemIconKind::kGreenRupee;
    case 2:
      return PotItemIconKind::kRockHoarder;
    case 3:
      return PotItemIconKind::kBee;
    case 4:
      return PotItemIconKind::kRandomDrop;
    case 6:
    case 11:
    case 21:
      return PotItemIconKind::kHeart;
    case 5:
    case 10:
      return PotItemIconKind::kBomb;
    case 7:
      return PotItemIconKind::kBlueRupee;
    case 8:
      return PotItemIconKind::kKey;
    case 9:
      return PotItemIconKind::kArrow;
    case 12:
      return PotItemIconKind::kSmallMagic;
    case 13:
      return PotItemIconKind::kLargeMagic;
    case 14:
      return PotItemIconKind::kCucco;
    case 15:
      return PotItemIconKind::kGreenSoldier;
    case 16:
      return PotItemIconKind::kBushStal;
    case 17:
      return PotItemIconKind::kBlueSoldier;
    case 18:
      return PotItemIconKind::kLandmine;
    case 20:
      return PotItemIconKind::kFairy;
    case 23:
      return PotItemIconKind::kHole;
    case 24:
      return PotItemIconKind::kWarp;
    case 25:
      return PotItemIconKind::kStaircase;
    case 26:
      return PotItemIconKind::kBombable;
    case 27:
      return PotItemIconKind::kSwitch;
    default:
      return PotItemIconKind::kUnknown;
  }
}

// The sprite the game spawns for this kind, from Sprite_SpawnSecret.ID
// ($06:81F4 in usdasm bank_06). Only sprites with a registered pose are
// listed; random drops, bees, soldiers and room mechanics have none and draw no
// art rather than borrowing another item's.
constexpr std::optional<uint8_t> PotItemSpriteId(PotItemIconKind kind) {
  switch (kind) {
    case PotItemIconKind::kGreenRupee:
      return 0xD9;
    case PotItemIconKind::kBlueRupee:
      return 0xDA;
    case PotItemIconKind::kHeart:
      return 0xD8;
    case PotItemIconKind::kKey:
      return 0xE4;
    case PotItemIconKind::kSmallMagic:
      return 0xDF;
    case PotItemIconKind::kLargeMagic:
      return 0xE0;
    case PotItemIconKind::kBomb:
      return 0xDC;
    case PotItemIconKind::kArrow:
      return 0xE1;
    case PotItemIconKind::kFairy:
      return 0xE3;
    case PotItemIconKind::kRockHoarder:
      return 0x3E;
    case PotItemIconKind::kCucco:
      return 0x0B;
    case PotItemIconKind::kBushStal:
      return 0xD3;
    default:
      return std::nullopt;
  }
}

constexpr std::optional<uint8_t> PotItemSpriteId(uint8_t item) {
  return PotItemSpriteId(ClassifyPotItem(item));
}

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_DUNGEON_POT_ITEM_ICON_H_
