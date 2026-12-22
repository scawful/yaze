#include "zelda3/dungeon/pot_item_icon.h"

#include <array>
#include <cstdint>

#include "gtest/gtest.h"
#include "zelda3/sprite/sprite_oam_tables.h"

namespace yaze::zelda3 {
namespace {

using Kind = PotItemIconKind;

// Expected kind for each defined pot item code $00..$1B, from SpawnSecret in
// usdasm bank_06.
constexpr std::array<Kind, kPotItemKnownCodeCount> kExpectedKinds = {
    Kind::kNothing,       // 00 Nothing
    Kind::kGreenRupee,    // 01
    Kind::kRockHoarder,   // 02
    Kind::kBee,           // 03
    Kind::kRandomDrop,    // 04
    Kind::kBomb,          // 05
    Kind::kHeart,         // 06
    Kind::kBlueRupee,     // 07
    Kind::kKey,           // 08
    Kind::kArrow,         // 09
    Kind::kBomb,          // 0A
    Kind::kHeart,         // 0B
    Kind::kSmallMagic,    // 0C
    Kind::kLargeMagic,    // 0D
    Kind::kCucco,         // 0E
    Kind::kGreenSoldier,  // 0F
    Kind::kBushStal,      // 10
    Kind::kBlueSoldier,   // 11
    Kind::kLandmine,      // 12
    Kind::kGreenRupee,    // 13
    Kind::kFairy,         // 14
    Kind::kHeart,         // 15
    Kind::kNothing,       // 16 Nothing (22)
    Kind::kHole,          // 17
    Kind::kWarp,          // 18
    Kind::kStaircase,     // 19
    Kind::kBombable,      // 1A
    Kind::kSwitch,        // 1B
};

TEST(PotItemIconTest, EveryDefinedCodeMapsToItsActualKind) {
  for (uint8_t code = 0; code < kPotItemKnownCodeCount; ++code) {
    EXPECT_EQ(ClassifyPotItem(code), kExpectedKinds[code])
        << "code 0x" << std::hex << static_cast<int>(code);
  }
}

TEST(PotItemIconTest, PreviouslyMisclassifiedCodesUseTheirRealKind) {
  // The room-bitmap indicator used to treat these as other items.
  EXPECT_EQ(ClassifyPotItem(12), Kind::kSmallMagic);    // was "blue rupee"
  EXPECT_EQ(ClassifyPotItem(13), Kind::kLargeMagic);    // was "heart"
  EXPECT_EQ(ClassifyPotItem(14), Kind::kCucco);         // was "small magic"
  EXPECT_EQ(ClassifyPotItem(15), Kind::kGreenSoldier);  // was "big magic"
  EXPECT_EQ(ClassifyPotItem(16), Kind::kBushStal);      // was "bomb refill"
  EXPECT_EQ(ClassifyPotItem(17), Kind::kBlueSoldier);   // was "arrow refill"
  EXPECT_EQ(ClassifyPotItem(18), Kind::kLandmine);      // was "fairy"
  EXPECT_EQ(ClassifyPotItem(19), Kind::kGreenRupee);    // was "key"
  EXPECT_EQ(ClassifyPotItem(20), Kind::kFairy);
  EXPECT_EQ(ClassifyPotItem(22), Kind::kNothing);  // was the random colour
}

TEST(PotItemIconTest, UnknownBytesArePreservedAsUnknown) {
  for (int code = kPotItemKnownCodeCount; code <= 0xFF; ++code) {
    const auto byte = static_cast<uint8_t>(code);
    EXPECT_EQ(ClassifyPotItem(byte), Kind::kUnknown)
        << "code 0x" << std::hex << code;
    EXPECT_FALSE(PotItemSpriteId(byte).has_value())
        << "code 0x" << std::hex << code;
  }
  // Key-drop sentinels passed to the indicator drawer are not pot codes.
  EXPECT_EQ(ClassifyPotItem(0xFD), Kind::kUnknown);
  EXPECT_EQ(ClassifyPotItem(0xFE), Kind::kUnknown);
}

// Sprite_SpawnSecret.ID, $06:81F4 in usdasm bank_06.
TEST(PotItemIconTest, SpritesMatchWhatTheGameSpawns) {
  EXPECT_EQ(PotItemSpriteId(uint8_t{1}), 0xD9);
  EXPECT_EQ(PotItemSpriteId(uint8_t{2}), 0x3E);
  EXPECT_EQ(PotItemSpriteId(uint8_t{5}), 0xDC);
  EXPECT_EQ(PotItemSpriteId(uint8_t{6}), 0xD8);
  EXPECT_EQ(PotItemSpriteId(uint8_t{7}), 0xDA);
  EXPECT_EQ(PotItemSpriteId(uint8_t{8}), 0xE4);
  EXPECT_EQ(PotItemSpriteId(uint8_t{9}), 0xE1);
  EXPECT_EQ(PotItemSpriteId(uint8_t{12}), 0xDF);
  EXPECT_EQ(PotItemSpriteId(uint8_t{13}), 0xE0);
  EXPECT_EQ(PotItemSpriteId(uint8_t{14}), 0x0B);
  EXPECT_EQ(PotItemSpriteId(uint8_t{16}), 0xD3);
  EXPECT_EQ(PotItemSpriteId(uint8_t{20}), 0xE3);
  // No verified static layout: never borrow another item's art.
  for (uint8_t code : {0, 3, 4, 15, 17, 18, 22, 23, 24, 25, 26, 27}) {
    EXPECT_FALSE(PotItemSpriteId(code).has_value())
        << "code 0x" << std::hex << static_cast<int>(code);
  }
}

TEST(PotItemIconTest, EverySpriteIdHasAMatchingRegisteredLayout) {
  for (uint8_t code = 0; code < kPotItemKnownCodeCount; ++code) {
    const auto id = PotItemSpriteId(code);
    if (!id)
      continue;
    const SpriteOamLayout* layout = SpriteOamRegistry::GetLayout(*id);
    ASSERT_NE(layout, nullptr) << "code 0x" << std::hex << int{code};
    EXPECT_EQ(layout->sprite_id, *id);
  }
}

TEST(PotItemIconTest, EquivalentCodesShareOneIcon) {
  for (uint8_t code : {6, 11, 21}) {
    EXPECT_EQ(PotItemSpriteId(code), PotItemSpriteId(uint8_t{6}));
  }
  EXPECT_EQ(PotItemSpriteId(uint8_t{19}), PotItemSpriteId(uint8_t{1}));
}

}  // namespace
}  // namespace yaze::zelda3
