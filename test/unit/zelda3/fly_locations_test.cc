#include "zelda3/overworld/fly_locations.h"

#include "gtest/gtest.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "zelda3/resource_labels.h"

namespace yaze::zelda3 {
namespace {

void WriteWord(Rom& rom, uint32_t pc, uint16_t value) {
  ASSERT_TRUE(rom.WriteWord(static_cast<int>(pc), value).ok());
}

void WriteVanillaPin(Rom& rom, int pin, uint16_t screen, uint16_t link_y,
                     uint16_t link_x) {
  WriteWord(rom, kFlyTransportScreenIdPc + static_cast<uint32_t>(pin * 2),
            screen);
  WriteWord(rom, kFlyTransportLinkYPc + static_cast<uint32_t>(pin * 2), link_y);
  WriteWord(rom, kFlyTransportLinkXPc + static_cast<uint32_t>(pin * 2), link_x);
}

Rom SyntheticRom() {
  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  return rom;
}

TEST(FlyLocationTableTest, AddressesMatchTheLoadTransportPool) {
  // usdasm bank_02.asm: .screen_id at $02EAE5, .link_pos_y at $02EB6D,
  // .link_pos_x at $02EB8F. LoROM PC of $02:EAE5 is $016AE5.
  EXPECT_EQ(kFlyTransportScreenIdPc, 0x016AE5u);
  EXPECT_EQ(kFlyTransportLinkYPc, 0x016B6Du);
  EXPECT_EQ(kFlyTransportLinkXPc, 0x016B8Fu);
  EXPECT_EQ(kCachedExitRecordBytes, 0x32);
  EXPECT_EQ(kCachedExitLinkYOffset, 0x08);
  EXPECT_EQ(kCachedExitLinkXOffset, 0x0A);
}

TEST(FlyLocationLoadTest, VanillaParsesEightFluteRowsAndSkipsThePyramid) {
  Rom rom = SyntheticRom();
  for (int pin = 0; pin < 6; ++pin) {
    WriteVanillaPin(rom, pin, static_cast<uint16_t>(0x10 + pin),
                    static_cast<uint16_t>(0x100 + pin),
                    static_cast<uint16_t>(0x200 + pin * 2));
  }
  WriteVanillaPin(rom, 6, 0x003F, 0x0F67, 0x0EF3);
  // Past the eight bird words: pyramid, which LoadTransport shares with the
  // whirlpool rows. It must not become a fly pin.
  WriteWord(rom, kFlyTransportScreenIdPc + 16, 0x005B);
  WriteWord(rom, kFlyTransportLinkYPc + 16, 0x065C);
  WriteWord(rom, kFlyTransportLinkXPc + 16, 0x07F0);
  // A screen outside $00-$BF is not a world map.
  WriteVanillaPin(rom, 7, 0x00C0, 0x0001, 0x0002);

  auto loaded = LoadFlyLocations(rom);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_FALSE(loaded->expanded_unavailable);
  ASSERT_EQ(loaded->locations.size(), 7u);

  const FlyLocation& first = loaded->locations[0];
  EXPECT_EQ(first.pin_index, 0);
  EXPECT_EQ(first.map_id, 0x10);
  EXPECT_EQ(first.world, 0);
  EXPECT_EQ(first.y, 0x100);
  EXPECT_EQ(first.x, 0x200);
  EXPECT_EQ(first.source, FlyLocationSource::kVanilla);
  EXPECT_EQ(first.label,
            GetResourceLabels().GetLabel(ResourceType::kOverworldMap, 0x10));

  const FlyLocation& lake = loaded->locations[6];
  EXPECT_EQ(lake.pin_index, 6);
  EXPECT_EQ(lake.map_id, 0x3F);
  EXPECT_EQ(lake.y, 0x0F67);
  EXPECT_EQ(lake.x, 0x0EF3);

  for (const FlyLocation& location : loaded->locations) {
    EXPECT_NE(location.map_id, 0x5B);
    EXPECT_NE(location.map_id, 0xC0);
  }
}

TEST(FlyLocationLoadTest, ShortRomDoesNotInventDestinations) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x100, 0)).ok());
  auto loaded = LoadFlyLocations(rom);
  EXPECT_FALSE(loaded.ok());
}

TEST(FlyLocationLoadTest, ExpandedPinsUseCacheDropoffNotAreaByteOrder) {
  Rom rom = SyntheticRom();
  for (int pin = 0; pin < kVanillaFlyDestinationCount; ++pin) {
    WriteVanillaPin(rom, pin, static_cast<uint16_t>(0x03 + pin), 0x0328,
                    0x0678);
  }

  // Special-world membership is grouped by mask. The first eight bytes are
  // not eight pins: $81,$82,$89,$8A are all pin 0, and pin 1 starts at $83.
  constexpr uint32_t kSpecialAreas = 0x180000;
  constexpr uint32_t kSpecialCaches = 0x180100;
  const uint8_t special_areas[] = {0x81, 0x82, 0x89, 0x8A, 0x83};
  const uint8_t special_masks[] = {0x01, 0x01, 0x01, 0x01, 0x02};
  ASSERT_TRUE(
      rom.WriteVector(kSpecialAreas,
                      std::vector<uint8_t>(special_areas, special_areas + 5))
          .ok());
  ASSERT_TRUE(
      rom.WriteVector(kSpecialAreas + 5,
                      std::vector<uint8_t>(special_masks, special_masks + 5))
          .ok());
  // Pin 0 drop-off is the cached-exit record, not areas[0] alone.
  WriteWord(rom, kSpecialCaches + 0x00, 0x0081);
  WriteWord(rom, kSpecialCaches + kCachedExitLinkYOffset, 0x0100);
  WriteWord(rom, kSpecialCaches + kCachedExitLinkXOffset, 0x0340);
  // Pin 1. Reading areas[1] ($82) would be the wrong map.
  WriteWord(rom, kSpecialCaches + kCachedExitRecordBytes + 0x00, 0x0083);
  WriteWord(rom,
            kSpecialCaches + kCachedExitRecordBytes + kCachedExitLinkYOffset,
            0x0140);
  WriteWord(rom,
            kSpecialCaches + kCachedExitRecordBytes + kCachedExitLinkXOffset,
            0x0688);

  constexpr uint32_t kDarkAreas = 0x181000;
  constexpr uint32_t kDarkCaches = 0x181100;
  const uint8_t dark_areas[] = {0x40, 0x41, 0x48};
  const uint8_t dark_masks[] = {0x01, 0x01, 0x01};
  ASSERT_TRUE(rom.WriteVector(kDarkAreas,
                              std::vector<uint8_t>(dark_areas, dark_areas + 3))
                  .ok());
  ASSERT_TRUE(rom.WriteVector(kDarkAreas + 3,
                              std::vector<uint8_t>(dark_masks, dark_masks + 3))
                  .ok());
  WriteWord(rom, kDarkCaches + 0x00, 0x0040);
  WriteWord(rom, kDarkCaches + kCachedExitLinkYOffset, 0x0170);
  WriteWord(rom, kDarkCaches + kCachedExitLinkXOffset, 0x0240);

  const ExpandedFlyTable tables[] = {
      {0x80, 0xC0, "SpecialTravelDest_Areas", "SpecialTravelDest_Masks",
       "SpecialSoaring_Caches"},
      {0x40, 0x80, "AbyssTravelDest_Areas", "AbyssTravelDest_Masks",
       "AbyssSoaring_Caches"},
  };
  const auto snes = [](uint32_t pc) {
    return PcToSnes(pc);
  };
  FlySymbolLookup lookup =
      [&](std::string_view name) -> std::optional<uint32_t> {
    if (name == "SpecialTravelDest_Areas") {
      return snes(kSpecialAreas);
    }
    if (name == "SpecialTravelDest_Masks") {
      return snes(kSpecialAreas + 5);
    }
    if (name == "SpecialSoaring_Caches") {
      return snes(kSpecialCaches);
    }
    if (name == "AbyssTravelDest_Areas") {
      return snes(kDarkAreas);
    }
    if (name == "AbyssTravelDest_Masks") {
      return snes(kDarkAreas + 3);
    }
    if (name == "AbyssSoaring_Caches") {
      return snes(kDarkCaches);
    }
    return std::nullopt;
  };

  auto loaded = LoadFlyLocations(rom, tables, lookup);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_FALSE(loaded->expanded_unavailable);

  const FlyLocation* special_pin0 = nullptr;
  const FlyLocation* special_pin1 = nullptr;
  const FlyLocation* dark_pin0 = nullptr;
  int expanded = 0;
  int vanilla = 0;
  for (const FlyLocation& location : loaded->locations) {
    if (location.source == FlyLocationSource::kVanilla) {
      ++vanilla;
      continue;
    }
    ++expanded;
    EXPECT_EQ(location.source, FlyLocationSource::kExpanded);
    if (location.map_id == 0x81 && location.pin_index == 0) {
      special_pin0 = &location;
    }
    if (location.pin_index == 1 && location.world == 2) {
      special_pin1 = &location;
    }
    if (location.map_id == 0x40 && location.pin_index == 0) {
      dark_pin0 = &location;
    }
  }
  EXPECT_EQ(vanilla, kVanillaFlyDestinationCount);
  EXPECT_EQ(expanded, 3);
  ASSERT_NE(special_pin0, nullptr);
  EXPECT_EQ(special_pin0->world, 2);
  EXPECT_EQ(special_pin0->y, 0x0100);
  EXPECT_EQ(special_pin0->x, 0x0340);
  EXPECT_EQ(special_pin0->label,
            GetResourceLabels().GetLabel(ResourceType::kOverworldMap, 0x81));
  ASSERT_NE(special_pin1, nullptr);
  EXPECT_EQ(special_pin1->map_id, 0x83);
  EXPECT_NE(special_pin1->map_id, 0x82);
  EXPECT_EQ(special_pin1->y, 0x0140);
  EXPECT_EQ(special_pin1->x, 0x0688);
  ASSERT_NE(dark_pin0, nullptr);
  EXPECT_EQ(dark_pin0->world, 1);
  EXPECT_EQ(dark_pin0->y, 0x0170);
  EXPECT_EQ(dark_pin0->x, 0x0240);
}

TEST(FlyLocationLoadTest, MissingSymbolsKeepVanillaAndReportOnce) {
  Rom rom = SyntheticRom();
  for (int pin = 0; pin < kVanillaFlyDestinationCount; ++pin) {
    WriteVanillaPin(rom, pin, 0x0003, 0x0328, 0x0678);
  }
  const ExpandedFlyTable tables[] = {
      {0x80, 0xC0, "SpecialTravelDest_Areas", "SpecialTravelDest_Masks",
       "SpecialSoaring_Caches"},
  };
  FlySymbolLookup missing = [](std::string_view) {
    return std::nullopt;
  };
  auto loaded = LoadFlyLocations(rom, tables, missing);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_TRUE(loaded->expanded_unavailable);
  ASSERT_EQ(loaded->locations.size(),
            static_cast<size_t>(kVanillaFlyDestinationCount));
  for (const FlyLocation& location : loaded->locations) {
    EXPECT_EQ(location.source, FlyLocationSource::kVanilla);
    EXPECT_EQ(location.map_id, 0x03);
    EXPECT_EQ(location.label,
              GetResourceLabels().GetLabel(ResourceType::kOverworldMap, 0x03));
  }

  auto no_lookup = LoadFlyLocations(rom, tables, {});
  ASSERT_TRUE(no_lookup.ok()) << no_lookup.status();
  EXPECT_TRUE(no_lookup->expanded_unavailable);
  EXPECT_EQ(no_lookup->locations.size(), loaded->locations.size());
}

}  // namespace
}  // namespace yaze::zelda3
