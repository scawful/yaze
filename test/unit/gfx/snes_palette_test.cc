#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_palette_layout.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <vector>

#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_color_math.h"
#include "core/features.h"
#include "rom/snes.h"
#include "zelda3/game_data.h"

namespace yaze {
namespace test {

using ::testing::ElementsAreArray;
using yaze::gfx::ConvertRgbToSnes;
using yaze::gfx::ConvertSnesToRgb;
using yaze::gfx::Extract;

namespace {
unsigned int test_convert(snes_color col) {
  unsigned int toret;
  toret = col.red << 16;
  toret += col.green << 8;
  toret += col.blue;
  return toret;
}
}  // namespace

TEST(SnesColorConversionTest, RomAndColImportUseCanonicalDisplayExpansion) {
  for (uint16_t word = 0; word < 0x8000; ++word) {
    const uint8_t rom[] = {static_cast<uint8_t>(word),
                           static_cast<uint8_t>(word >> 8)};
    const auto expected = gfx::SnesColor(word);
    for (const auto actual :
         {gfx::ReadColorFromRom(0, rom), gfx::GetCgxColor(word)}) {
      ASSERT_EQ(actual.snes(), word);
      ASSERT_EQ(actual.rgb().x, expected.rgb().x);
      ASSERT_EQ(actual.rgb().y, expected.rgb().y);
      ASSERT_EQ(actual.rgb().z, expected.rgb().z);
    }
  }
}

TEST(SnesColorConversionTest, FiveBitMathBoundaryCases) {
  EXPECT_EQ(gfx::SnesColorMathChannel(31, 31, false, true), 31);
  EXPECT_EQ(gfx::SnesColorMathChannel(31, 31, false, false), 31);
  EXPECT_EQ(gfx::SnesColorMathChannel(2, 1, false, true), 1);
  EXPECT_EQ(gfx::SnesColorMathChannel(1, 2, true, false), 0);
  EXPECT_EQ(gfx::SnesColorMathChannel(31, 2, true, true), 14);
  EXPECT_EQ(gfx::ExpandSnesChannel(15), 123);
  EXPECT_EQ(gfx::ExpandSnesChannel(31), 255);
}

TEST(SnesColorConversionTest, RGBConstructor) {
  ImVec4 rgb(1.0f, 0.5f, 0.25f, 1.0f);
  yaze::gfx::SnesColor color(rgb);
  EXPECT_EQ(color.rgb().x, 255.0f);
  EXPECT_EQ(color.rgb().y, 127.5f);
  EXPECT_EQ(color.rgb().z, 63.75f);
  EXPECT_EQ(color.rgb().w, 255.0f);
}

TEST(SnesColorConversionTest, SNESConstructor) {
  uint16_t snes = 0x4210;
  yaze::gfx::SnesColor color(snes);
  EXPECT_EQ(color.snes(), snes);
}

TEST(SnesColorConversionTest, ConvertRgbToSnes) {
  snes_color color = {132, 132, 132};
  uint16_t snes = ConvertRgbToSnes(color);
  ASSERT_EQ(snes, 0x4210);
}

TEST(SnesColorConversionTest, ConvertSnestoRGB) {
  uint16_t snes = 0x4210;
  snes_color color = ConvertSnesToRgb(snes);
  ASSERT_EQ(color.red, 132);
  ASSERT_EQ(color.green, 132);
  ASSERT_EQ(color.blue, 132);
}

TEST(SnesColorConversionTest, ConvertSnesToRGB_Binary) {
  uint16_t red = 0b0000000000011111;
  uint16_t blue = 0b0111110000000000;
  uint16_t green = 0b0000001111100000;
  uint16_t purple = 0b0111110000011111;
  snes_color testcolor;

  testcolor = ConvertSnesToRgb(red);
  ASSERT_EQ(0xFF0000, test_convert(testcolor));
  testcolor = ConvertSnesToRgb(green);
  ASSERT_EQ(0x00FF00, test_convert(testcolor));
  testcolor = ConvertSnesToRgb(blue);
  ASSERT_EQ(0x0000FF, test_convert(testcolor));
  testcolor = ConvertSnesToRgb(purple);
  ASSERT_EQ(0xFF00FF, test_convert(testcolor));
}

TEST(SnesColorConversionTest, Extraction) {
  // red, blue, green, purple
  char data[8] = {0x1F, 0x00, 0x00, 0x7C, static_cast<char>(0xE0),
                  0x03, 0x1F, 0x7C};
  auto pal = Extract(data, 0, 4);
  ASSERT_EQ(4, pal.size());
  ASSERT_EQ(0xFF0000, test_convert(pal[0]));
  ASSERT_EQ(0x0000FF, test_convert(pal[1]));
  ASSERT_EQ(0x00FF00, test_convert(pal[2]));
  ASSERT_EQ(0xFF00FF, test_convert(pal[3]));
}

TEST(SnesColorConversionTest, Convert) {
  // red, blue, green, purple white
  char data[10] = {0x1F,
                   0x00,
                   0x00,
                   0x7C,
                   static_cast<char>(0xE0),
                   0x03,
                   0x1F,
                   0x7C,
                   static_cast<char>(0xFF),
                   0x1F};
  auto pal = Extract(data, 0, 5);
  auto snes_string = yaze::gfx::Convert(pal);
  EXPECT_EQ(10, snes_string.size());
  EXPECT_THAT(data, ElementsAreArray(snes_string.data(), 10));
}

TEST(SnesPaletteTest, AddColor) {
  yaze::gfx::SnesPalette palette;
  yaze::gfx::SnesColor color;
  palette.AddColor(color);
  ASSERT_EQ(palette.size(), 1);
}

TEST(SnesPaletteTest, AddMultipleColors) {
  yaze::gfx::SnesPalette palette;
  yaze::gfx::SnesColor color1(0x4210);
  yaze::gfx::SnesColor color2(0x7FFF);
  palette.AddColor(color1);
  palette.AddColor(color2);
  ASSERT_EQ(palette.size(), 2);
}

TEST(SnesPaletteTest, UpdateColor) {
  yaze::gfx::SnesPalette palette;
  yaze::gfx::SnesColor color1(0x4210);
  yaze::gfx::SnesColor color2(0x7FFF);
  palette.AddColor(color1);
  palette.UpdateColor(0, color2);
  auto result = palette[0];
  ASSERT_EQ(result.snes(), 0x7FFF);
}

TEST(SnesPaletteTest, SubPalette) {
  yaze::gfx::SnesPalette palette;
  yaze::gfx::SnesColor color1(0x4210);
  yaze::gfx::SnesColor color2(0x7FFF);
  yaze::gfx::SnesColor color3(0x1F1F);
  palette.AddColor(color1);
  palette.AddColor(color2);
  palette.AddColor(color3);

  auto sub = palette.sub_palette(1, 3);
  ASSERT_EQ(sub.size(), 2);
  auto result = sub[0];
  ASSERT_EQ(result.snes(), 0x7FFF);
}

TEST(SnesPaletteTest, Clear) {
  yaze::gfx::SnesPalette palette;
  yaze::gfx::SnesColor color(0x4210);
  palette.AddColor(color);
  ASSERT_EQ(palette.size(), 1);
  palette.clear();
  ASSERT_TRUE(palette.empty());
}

TEST(SnesPaletteTest, Iterator) {
  yaze::gfx::SnesPalette palette;
  yaze::gfx::SnesColor color1(0x4210);
  yaze::gfx::SnesColor color2(0x7FFF);
  palette.AddColor(color1);
  palette.AddColor(color2);

  int count = 0;
  for (const auto& color : palette) {
    EXPECT_TRUE(color.snes() == 0x4210 || color.snes() == 0x7FFF);
    count++;
  }
  EXPECT_EQ(count, 2);
}

TEST(SnesPaletteTest, OperatorAccess) {
  yaze::gfx::SnesPalette palette;
  yaze::gfx::SnesColor color(0x4210);
  palette.AddColor(color);
  EXPECT_EQ(palette[0].snes(), 0x4210);
}

namespace {
using gfx::palette_group_internal::LoadOverworldPaletteRecords;
using gfx::palette_group_internal::OverworldPaletteKind;
using gfx::palette_group_internal::OverworldPaletteLayout;
using gfx::palette_group_internal::ResolvePaletteRecord;

constexpr size_t kPaletteTestRomSize = 0x100000;
constexpr uint32_t kExpectedMainPc = 0xDE6C8;
constexpr uint32_t kExpectedAuxPc = 0xDE86C;
constexpr uint32_t kExpectedAnimPc = 0xDE604;

core::RomAddressOverrides MainExtension(uint32_t pc = 0x22F400) {
  core::RomAddressOverrides overrides;
  overrides.addresses = {
      {core::RomAddressKey::kOverworldMainPaletteExtensionPc, pc},
      {core::RomAddressKey::kOverworldMainPaletteExtensionCount, 16},
      {core::RomAddressKey::kOverworldMainPaletteExtensionAbi, 1}};
  return overrides;
}

core::RomAddressOverrides AuxExtension(uint32_t pc = 0x22F900) {
  core::RomAddressOverrides overrides;
  overrides.addresses = {
      {core::RomAddressKey::kOverworldAuxPaletteExtensionPc, pc},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionCount, 32},
      {core::RomAddressKey::kOverworldAuxPaletteExtensionAbi, 1}};
  return overrides;
}

core::RomAddressOverrides AnimExtension(uint32_t pc = 0x22FE40) {
  core::RomAddressOverrides overrides;
  overrides.addresses = {
      {core::RomAddressKey::kOverworldAnimPaletteExtensionPc, pc},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionCount, 16},
      {core::RomAddressKey::kOverworldAnimPaletteExtensionAbi, 1}};
  return overrides;
}

core::RomAddressOverrides AllOverworldExtensions() {
  core::RomAddressOverrides overrides;
  for (const auto& part : {MainExtension(), AuxExtension(), AnimExtension()}) {
    overrides.addresses.insert(part.addresses.begin(), part.addresses.end());
  }
  return overrides;
}
}  // namespace

TEST(PaletteRecordResolverTest, BoundAuxExtensionPreservesLegacyAndExactRows) {
  const auto layout =
      OverworldPaletteLayout::FromOverrides(AuxExtension(), 0x240000);
  ASSERT_TRUE(layout.ok()) << layout.status();
  EXPECT_EQ(layout->RecordCount(OverworldPaletteKind::kMain), 6);
  EXPECT_EQ(layout->RecordCount(OverworldPaletteKind::kAuxiliary), 52);
  for (int i = 0; i < 52; ++i) {
    const auto record =
        layout->Resolve(OverworldPaletteKind::kAuxiliary, i, 0x240000);
    ASSERT_TRUE(record.ok()) << record.status();
    EXPECT_EQ(record->pc_address(),
              i < 20 ? kExpectedAuxPc + i * 42 : 0x22F900 + (i - 20) * 42);
    EXPECT_EQ(record->color_count(), 21);
  }
  EXPECT_FALSE(layout->Resolve(OverworldPaletteKind::kMain, 6, 0x240000).ok());
  EXPECT_FALSE(
      layout->Resolve(OverworldPaletteKind::kAuxiliary, 52, 0x240000).ok());
  EXPECT_FALSE(
      layout->Resolve(OverworldPaletteKind::kAuxiliary, 20, 0x22FE3F).ok());
  // The legacy public resolver still refuses a long-bank address without ABI binding.
  EXPECT_FALSE(ResolvePaletteRecord(0x45F900, 21, 0x240000).ok());
}

TEST(PaletteRecordResolverTest, BindingRequiresCompleteAbiAndOwnedBankShape) {
  auto absent = OverworldPaletteLayout::FromOverrides({}, 0x240000);
  ASSERT_TRUE(absent.ok());
  EXPECT_FALSE(absent->has_aux_extension());
  for (const auto* key :
       {core::RomAddressKey::kOverworldAuxPaletteExtensionPc,
        core::RomAddressKey::kOverworldAuxPaletteExtensionCount,
        core::RomAddressKey::kOverworldAuxPaletteExtensionAbi}) {
    auto partial = AuxExtension();
    partial.addresses.erase(key);
    EXPECT_FALSE(OverworldPaletteLayout::FromOverrides(partial, 0x240000).ok());
  }
  for (uint32_t pc : {0xDE86Cu, 0x22FF00u, 0x3F0000u, 0xFFFFFFFFu}) {
    EXPECT_FALSE(
        OverworldPaletteLayout::FromOverrides(AuxExtension(pc), 0x400000).ok());
  }
  for (const auto* key :
       {core::RomAddressKey::kOverworldAuxPaletteExtensionCount,
        core::RomAddressKey::kOverworldAuxPaletteExtensionAbi}) {
    auto wrong = AuxExtension();
    wrong.addresses[key] = 2;
    EXPECT_FALSE(OverworldPaletteLayout::FromOverrides(wrong, 0x240000).ok());
  }
  EXPECT_FALSE(
      OverworldPaletteLayout::FromOverrides(AuxExtension(), 0x22FE3F).ok());
}

TEST(PaletteRecordResolverTest,
     GeneralSaveUsesSessionBindingAndPreflightsAllColors) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x240000, 0)).ok());
  zelda3::GameData data(&rom);
  auto layout =
      OverworldPaletteLayout::FromOverrides(AuxExtension(), rom.size());
  ASSERT_TRUE(layout.ok());
  data.overworld_palette_layout = *layout;
  ASSERT_TRUE(zelda3::LoadPalettes(rom, data).ok());
  ASSERT_EQ(data.palette_groups.overworld_aux.size(), 52);
  auto* palette = data.palette_groups.overworld_aux.mutable_palette(21);
  (*palette)[20] = gfx::SnesColor(0x1234);
  (*palette)[20].set_modified(true);
  const uint32_t expected_pc = 0x22F900 + 42 + 40;
  const auto before = rom.vector();
  auto& flag = core::FeatureFlags::get().kSaveAllPalettes;
  const bool previous = flag;
  struct RestoreFlag {
    bool& flag;
    bool value;
    ~RestoreFlag() { flag = value; }
  } restore{flag, previous};
  flag = true;
  // Changing the process-wide project cannot redirect an already loaded session.
  const auto settings_before = core::RomSettings::Get().address_overrides();
  struct RestoreSettings {
    core::RomAddressOverrides value;
    ~RestoreSettings() { core::RomSettings::Get().SetAddressOverrides(value); }
  } settings{settings_before};
  core::RomSettings::Get().SetAddressOverrides(AuxExtension(0x218000));
  ASSERT_TRUE(zelda3::SaveGameData(rom, data).ok());
  EXPECT_EQ(*rom.ReadWord(expected_pc), 0x1234);
  auto expected = before;
  expected[expected_pc] = 0x34;
  expected[expected_pc + 1] = 0x12;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_FALSE((*palette)[20].is_modified());
  const auto disk_path =
      std::filesystem::temp_directory_path() /
      ("yaze_aux_roundtrip_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()) +
       ".sfc");
  struct RemoveFile {
    std::filesystem::path path;
    ~RemoveFile() { std::filesystem::remove(path); }
  } remove_file{disk_path};
  Rom::SaveSettings save;
  save.filename = disk_path.string();
  ASSERT_TRUE(rom.SaveToFile(save).ok());
  Rom reopened_rom;
  const auto reopen_status = reopened_rom.LoadFromFile(disk_path.string());
  ASSERT_TRUE(reopen_status.ok()) << reopen_status;
  EXPECT_EQ(reopened_rom.vector(), expected);
  zelda3::GameData reopened(&reopened_rom);
  reopened.overworld_palette_layout = *layout;
  ASSERT_TRUE(zelda3::LoadPalettes(reopened_rom, reopened).ok());
  EXPECT_EQ(reopened.palette_groups.overworld_aux.palette_ref(21)[20].snes(),
            0x1234);

  // An unbound high selector refuses all writes, including earlier legacy edits.
  (*data.palette_groups.overworld_aux.mutable_palette(0))[0] =
      gfx::SnesColor(0x1111);
  (*data.palette_groups.overworld_aux.mutable_palette(0))[0].set_modified(true);
  (*palette)[20].set_modified(true);
  data.overworld_palette_layout = OverworldPaletteLayout::Legacy();
  EXPECT_FALSE(zelda3::SaveGameData(rom, data).ok());
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_TRUE((*palette)[20].is_modified());
}

TEST(PaletteRecordResolverTest, RejectsExactAndPartialRelocatedStorageOverlap) {
  for (const auto& [key, span] :
       {std::pair{core::RomAddressKey::kOverworldMap16Expanded, 32768u},
        std::pair{core::RomAddressKey::kOverworldMap32TrExpanded, 0x67E0u},
        std::pair{core::RomAddressKey::kOverworldExpandedPtrHigh, 576u},
        std::pair{core::RomAddressKey::kOverworldExpandedPtrMarker, 1u},
        std::pair{core::RomAddressKey::kOverworldEntranceFlagExpanded, 1u},
        std::pair{core::RomAddressKey::kOverworldGfxPtr1, 256u}}) {
    for (uint32_t other : {0x22F900u, 0x22F900u - span + 1, 0x22FE3Fu}) {
      auto overrides = AuxExtension();
      overrides.addresses[key] = other;
      EXPECT_EQ(OverworldPaletteLayout::FromOverrides(overrides, 0x240000)
                    .status()
                    .code(),
                absl::StatusCode::kFailedPrecondition)
          << key;
    }
    for (uint32_t other : {0x22F900u - span, 0x22FE40u}) {
      auto overrides = AuxExtension();
      overrides.addresses[key] = other;
      EXPECT_TRUE(
          OverworldPaletteLayout::FromOverrides(overrides, 0x240000).ok())
          << key;
    }
  }
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x240000, 0)).ok());
  zelda3::GameData data(&rom);
  gfx::SnesPalette old;
  old.AddColor(gfx::SnesColor(0x1234));
  data.palette_groups.overworld_aux.AddPalette(old);
  const auto before = rom.vector();
  const auto previous = core::RomSettings::Get().address_overrides();
  struct RestoreSettings {
    core::RomAddressOverrides value;
    ~RestoreSettings() { core::RomSettings::Get().SetAddressOverrides(value); }
  } restore{previous};
  auto overlap = AuxExtension();
  overlap.addresses[core::RomAddressKey::kOverworldMap16Expanded] = 0x22F900;
  core::RomSettings::Get().SetAddressOverrides(overlap);
  zelda3::LoadOptions options;
  options.load_graphics = false;
  options.load_gfx_groups = false;
  options.expand_rom = false;
  EXPECT_FALSE(zelda3::LoadGameData(rom, data, options).ok());
  ASSERT_EQ(data.palette_groups.overworld_aux.size(), 1);
  EXPECT_EQ(data.palette_groups.overworld_aux.palette_ref(0)[0].snes(), 0x1234);
  EXPECT_EQ(rom.vector(), before);
  EXPECT_FALSE(data.overworld_palette_layout.has_value());
}

TEST(PaletteRecordResolverTest, LegacyRecordsHaveExactAddressesAndColorRanges) {
  const auto layout = OverworldPaletteLayout::Legacy();
  EXPECT_EQ(layout.RecordCount(OverworldPaletteKind::kMain), 6);
  EXPECT_EQ(layout.RecordCount(OverworldPaletteKind::kAuxiliary), 20);
  for (const auto kind :
       {OverworldPaletteKind::kMain, OverworldPaletteKind::kAuxiliary}) {
    const bool main = kind == OverworldPaletteKind::kMain;
    const int colors = main ? 35 : 21;
    const uint32_t base = main ? kExpectedMainPc : kExpectedAuxPc;
    const uint32_t bytes = main ? 70 : 42;
    for (int selector = 0; selector < layout.RecordCount(kind); ++selector) {
      SCOPED_TRACE(selector);
      const auto record = layout.Resolve(kind, selector, kPaletteTestRomSize);
      ASSERT_TRUE(record.ok()) << record.status();
      const uint32_t expected = base + selector * bytes;
      EXPECT_EQ(record->pc_address(), expected);
      EXPECT_EQ(record->snes_address(), PcToSnes(expected));
      EXPECT_EQ(SnesToPc(record->snes_address()), expected);
      EXPECT_EQ(record->byte_size(), bytes);
      EXPECT_EQ(record->color_count(), colors);
      const auto proposed = OverworldPaletteLayout::ProposedUnbound().Resolve(
          kind, selector, kPaletteTestRomSize);
      ASSERT_TRUE(proposed.ok()) << proposed.status();
      EXPECT_EQ(proposed->pc_address(), expected);
      EXPECT_EQ(proposed->byte_size(), bytes);
      EXPECT_EQ(proposed->color_count(), colors);
      for (int color = 0; color < colors; ++color) {
        const auto address = record->ColorAddress(color);
        const auto range = record->ColorWriteRange(color);
        ASSERT_TRUE(address.ok()) << address.status();
        ASSERT_TRUE(range.ok()) << range.status();
        EXPECT_EQ(*address, expected + color * 2);
        EXPECT_EQ(range->first, expected + color * 2);
        EXPECT_EQ(range->second, expected + color * 2 + 2);
      }
      EXPECT_FALSE(record->ColorAddress(-1).ok());
      EXPECT_FALSE(record->ColorAddress(colors).ok());
      EXPECT_FALSE(record->ColorWriteRange(-1).ok());
      EXPECT_FALSE(record->ColorWriteRange(colors).ok());
    }
  }
  const auto last_main =
      layout.Resolve(OverworldPaletteKind::kMain, 5, kPaletteTestRomSize);
  ASSERT_TRUE(last_main.ok()) << last_main.status();
  EXPECT_EQ(last_main->pc_address() + last_main->byte_size(), kExpectedAuxPc);
}

TEST(PaletteRecordResolverTest, RejectsSelectorsOutsideDeclaredLayout) {
  for (const auto layout : {OverworldPaletteLayout::Legacy(),
                            OverworldPaletteLayout::ProposedUnbound()}) {
    for (const auto kind :
         {OverworldPaletteKind::kMain, OverworldPaletteKind::kAuxiliary}) {
      EXPECT_FALSE(layout.Resolve(kind, -1, kPaletteTestRomSize).ok());
      EXPECT_FALSE(
          layout.Resolve(kind, layout.RecordCount(kind), kPaletteTestRomSize)
              .ok());
      EXPECT_FALSE(layout
                       .Resolve(kind, std::numeric_limits<int>::max(),
                                kPaletteTestRomSize)
                       .ok());
    }
  }
}

TEST(PaletteRecordResolverTest, ProposedSlotsRemainUnbound) {
  const auto layout = OverworldPaletteLayout::ProposedUnbound();
  EXPECT_EQ(layout.RecordCount(OverworldPaletteKind::kMain), 7);
  EXPECT_EQ(layout.RecordCount(OverworldPaletteKind::kAuxiliary), 22);
  EXPECT_FALSE(
      layout.Resolve(OverworldPaletteKind::kMain, 6, kPaletteTestRomSize).ok());
  EXPECT_FALSE(
      layout.Resolve(OverworldPaletteKind::kAuxiliary, 20, kPaletteTestRomSize)
          .ok());
  EXPECT_FALSE(
      layout.Resolve(OverworldPaletteKind::kAuxiliary, 21, kPaletteTestRomSize)
          .ok());
  // Missing provenance cannot manufacture a record with a color/write range.
  EXPECT_FALSE(
      ResolvePaletteRecord(std::nullopt, 35, kPaletteTestRomSize).ok());
  EXPECT_FALSE(
      ResolvePaletteRecord(std::nullopt, 21, kPaletteTestRomSize).ok());
}

TEST(PaletteRecordResolverTest, AcceptsCanonicalBankAndFastRomMirror) {
  const auto canonical =
      ResolvePaletteRecord(0x1BE6C8, 35, kPaletteTestRomSize);
  const auto mirrored = ResolvePaletteRecord(0x9BE6C8, 35, kPaletteTestRomSize);
  ASSERT_TRUE(canonical.ok()) << canonical.status();
  ASSERT_TRUE(mirrored.ok()) << mirrored.status();
  EXPECT_EQ(canonical->pc_address(), kExpectedMainPc);
  EXPECT_EQ(mirrored->pc_address(), kExpectedMainPc);
  EXPECT_EQ(SnesToPc(mirrored->snes_address()), kExpectedMainPc);
  EXPECT_EQ(canonical->byte_size(), mirrored->byte_size());
}

TEST(PaletteRecordResolverTest, RejectsInvalidMappingBankAndCrossingRows) {
  for (uint32_t address :
       {0x1B7FFFU, 0x1CE6C8U, 0x7EE6C8U, 0x11BE6C8U, 0x1BFFC0U, 0x9BFFC0U}) {
    SCOPED_TRACE(address);
    EXPECT_FALSE(ResolvePaletteRecord(address, 35, kPaletteTestRomSize).ok());
  }
}

TEST(PaletteRecordResolverTest, RejectsUnsupportedAndOverflowingColorCounts) {
  for (uint64_t count : {uint64_t{0}, uint64_t{1}, uint64_t{22}, uint64_t{36},
                         std::numeric_limits<uint64_t>::max() / 2 + 1,
                         std::numeric_limits<uint64_t>::max()}) {
    SCOPED_TRACE(count);
    EXPECT_FALSE(
        ResolvePaletteRecord(0x1BE6C8, count, kPaletteTestRomSize).ok());
  }
}

TEST(PaletteRecordResolverTest, RequiresTheEntireRecordWithinNormalizedRom) {
  for (uint64_t colors : {uint64_t{21}, uint64_t{35}}) {
    const size_t end = kExpectedMainPc + colors * 2;
    EXPECT_TRUE(ResolvePaletteRecord(0x1BE6C8, colors, end).ok());
    EXPECT_FALSE(ResolvePaletteRecord(0x1BE6C8, colors, end - 1).ok());
    EXPECT_FALSE(ResolvePaletteRecord(0x1BE6C8, colors, kExpectedMainPc).ok());
    EXPECT_FALSE(ResolvePaletteRecord(0x1BE6C8, colors, 0).ok());
  }
}

TEST(PaletteRecordResolverTest, LoadsEveryLegacyRecordFromSyntheticRom) {
  std::vector<uint8_t> body(kPaletteTestRomSize, 0);
  const auto layout = OverworldPaletteLayout::Legacy();
  for (const auto kind :
       {OverworldPaletteKind::kMain, OverworldPaletteKind::kAuxiliary}) {
    const bool main = kind == OverworldPaletteKind::kMain;
    const int colors = main ? 35 : 21;
    const uint32_t base = main ? kExpectedMainPc : kExpectedAuxPc;
    for (int selector = 0; selector < layout.RecordCount(kind); ++selector) {
      for (int color = 0; color < colors; ++color) {
        const uint16_t word = 1 + selector * colors + color;
        const size_t pc = base + (selector * colors + color) * 2;
        body[pc] = static_cast<uint8_t>(word);
        body[pc + 1] = static_cast<uint8_t>(word >> 8);
      }
    }
    gfx::PaletteGroup group;
    ASSERT_TRUE(LoadOverworldPaletteRecords(kind, layout, body, group).ok());
    ASSERT_EQ(group.size(), layout.RecordCount(kind));
    for (int selector = 0; selector < layout.RecordCount(kind); ++selector) {
      ASSERT_EQ(group.palette_ref(selector).size(), colors);
      for (int color = 0; color < colors; ++color) {
        EXPECT_EQ(group.palette_ref(selector)[color].snes(),
                  1 + selector * colors + color);
      }
    }
  }
}

TEST(PaletteRecordResolverTest, UnboundLoadPreservesExistingGroup) {
  const std::vector<uint8_t> body(kPaletteTestRomSize, 0);
  for (const auto kind :
       {OverworldPaletteKind::kMain, OverworldPaletteKind::kAuxiliary}) {
    gfx::PaletteGroup group("preserved");
    group.AddPalette(gfx::SnesPalette(std::vector<uint16_t>{0x1234, 0x5678}));
    EXPECT_FALSE(
        LoadOverworldPaletteRecords(
            kind, OverworldPaletteLayout::ProposedUnbound(), body, group)
            .ok());
    EXPECT_EQ(group.name(), "preserved");
    ASSERT_EQ(group.size(), 1);
    ASSERT_EQ(group.palette_ref(0).size(), 2);
    EXPECT_EQ(group.palette_ref(0)[0].snes(), 0x1234);
    EXPECT_EQ(group.palette_ref(0)[1].snes(), 0x5678);
  }
}

TEST(PaletteRecordResolverTest,
     ExistingLoadersRetainLegacyCountsAndLastColors) {
  std::vector<uint8_t> body(kPaletteTestRomSize, 0);
  const size_t main_last = kExpectedMainPc + 6 * 70 - 2;
  const size_t aux_last = kExpectedAuxPc + 20 * 42 - 2;
  body[main_last] = 0x34;
  body[main_last + 1] = 0x12;
  body[aux_last] = 0x78;
  body[aux_last + 1] = 0x56;
  gfx::PaletteGroupMap groups;
  ASSERT_TRUE(gfx::LoadAllPalettes(body, groups).ok());
  ASSERT_EQ(groups.overworld_main.size(), 6);
  ASSERT_EQ(groups.overworld_aux.size(), 20);
  EXPECT_EQ(groups.overworld_main.palette_ref(5)[34].snes(), 0x1234);
  EXPECT_EQ(groups.overworld_aux.palette_ref(19)[20].snes(), 0x5678);
}

TEST(PaletteRecordResolverTest, TruncatedFinalRecordDoesNotPartiallyLoad) {
  for (const auto kind :
       {OverworldPaletteKind::kMain, OverworldPaletteKind::kAuxiliary}) {
    const bool main = kind == OverworldPaletteKind::kMain;
    const size_t end =
        main ? kExpectedMainPc + 6 * 70 : kExpectedAuxPc + 20 * 42;
    const std::vector<uint8_t> body(end - 1, 0);
    gfx::PaletteGroup group;
    group.AddPalette(gfx::SnesPalette(std::vector<uint16_t>{0x4321}));
    EXPECT_FALSE(LoadOverworldPaletteRecords(
                     kind, OverworldPaletteLayout::Legacy(), body, group)
                     .ok());
    ASSERT_EQ(group.size(), 1);
    ASSERT_EQ(group.palette_ref(0).size(), 1);
    EXPECT_EQ(group.palette_ref(0)[0].snes(), 0x4321);
  }
}

TEST(PaletteRecordResolverTest,
     BoundMainAndAnimExtensionsPreserveLegacyAndExactRows) {
  const auto layout =
      OverworldPaletteLayout::FromOverrides(AllOverworldExtensions(), 0x240000);
  ASSERT_TRUE(layout.ok()) << layout.status();
  EXPECT_TRUE(layout->has_main_extension());
  EXPECT_TRUE(layout->has_aux_extension());
  EXPECT_TRUE(layout->has_anim_extension());
  EXPECT_TRUE(layout->has_any_extension());
  EXPECT_EQ(layout->RecordCount(OverworldPaletteKind::kMain), 22);
  EXPECT_EQ(layout->RecordCount(OverworldPaletteKind::kAuxiliary), 52);
  EXPECT_EQ(layout->RecordCount(OverworldPaletteKind::kAnimated), 30);

  for (int i = 0; i < 22; ++i) {
    const auto record =
        layout->Resolve(OverworldPaletteKind::kMain, i, 0x240000);
    ASSERT_TRUE(record.ok()) << record.status();
    EXPECT_EQ(record->pc_address(),
              i < 6 ? kExpectedMainPc + i * 70 : 0x22F400 + (i - 6) * 70);
    EXPECT_EQ(record->color_count(), 35);
  }
  for (int i = 0; i < 30; ++i) {
    const auto record =
        layout->Resolve(OverworldPaletteKind::kAnimated, i, 0x240000);
    ASSERT_TRUE(record.ok()) << record.status();
    EXPECT_EQ(record->pc_address(),
              i < 14 ? kExpectedAnimPc + i * 14 : 0x22FE40 + (i - 14) * 14);
    EXPECT_EQ(record->color_count(), 7);
  }

  EXPECT_FALSE(layout->Resolve(OverworldPaletteKind::kMain, 22, 0x240000).ok());
  EXPECT_FALSE(
      layout->Resolve(OverworldPaletteKind::kAnimated, 30, 0x240000).ok());
  EXPECT_FALSE(layout->Resolve(OverworldPaletteKind::kMain, 6, 0x22F85F).ok());
  EXPECT_FALSE(
      layout->Resolve(OverworldPaletteKind::kAnimated, 14, 0x22FF1F).ok());
}

TEST(PaletteRecordResolverTest,
     MainAndAnimExtensionsValidateCompletenessAndOverlaps) {
  for (const auto* key :
       {core::RomAddressKey::kOverworldMainPaletteExtensionPc,
        core::RomAddressKey::kOverworldMainPaletteExtensionCount,
        core::RomAddressKey::kOverworldMainPaletteExtensionAbi}) {
    auto partial = MainExtension();
    partial.addresses.erase(key);
    EXPECT_FALSE(OverworldPaletteLayout::FromOverrides(partial, 0x240000).ok());
  }
  for (const auto* key :
       {core::RomAddressKey::kOverworldAnimPaletteExtensionPc,
        core::RomAddressKey::kOverworldAnimPaletteExtensionCount,
        core::RomAddressKey::kOverworldAnimPaletteExtensionAbi}) {
    auto partial = AnimExtension();
    partial.addresses.erase(key);
    EXPECT_FALSE(OverworldPaletteLayout::FromOverrides(partial, 0x240000).ok());
  }
  auto wrong_main_count = MainExtension();
  wrong_main_count
      .addresses[core::RomAddressKey::kOverworldMainPaletteExtensionCount] = 32;
  EXPECT_FALSE(
      OverworldPaletteLayout::FromOverrides(wrong_main_count, 0x240000).ok());

  auto wrong_anim_count = AnimExtension();
  wrong_anim_count
      .addresses[core::RomAddressKey::kOverworldAnimPaletteExtensionCount] = 14;
  EXPECT_FALSE(
      OverworldPaletteLayout::FromOverrides(wrong_anim_count, 0x240000).ok());

  // Main and Aux overlap when Main begins at 0x22F800 (ends 0x22FC60 > 0x22F900).
  auto main_aux_overlap = AllOverworldExtensions();
  main_aux_overlap
      .addresses[core::RomAddressKey::kOverworldMainPaletteExtensionPc] =
      0x22F800;
  EXPECT_FALSE(
      OverworldPaletteLayout::FromOverrides(main_aux_overlap, 0x240000).ok());

  // Aux and Anim overlap when Anim begins at 0x22FE00 (< 0x22FE40).
  auto aux_anim_overlap = AllOverworldExtensions();
  aux_anim_overlap
      .addresses[core::RomAddressKey::kOverworldAnimPaletteExtensionPc] =
      0x22FE00;
  EXPECT_FALSE(
      OverworldPaletteLayout::FromOverrides(aux_anim_overlap, 0x240000).ok());

  // Bank overflow for Animated extension at 0x22FF80 (+224B crosses 0x8000).
  EXPECT_FALSE(
      OverworldPaletteLayout::FromOverrides(AnimExtension(0x22FF80), 0x400000)
          .ok());
}

TEST(PaletteRecordResolverTest,
     GeneralSaveUsesMainAndAnimExtensionsAndOwMainForEach) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(std::vector<uint8_t>(0x240000, 0)).ok());
  zelda3::GameData data(&rom);
  auto layout = OverworldPaletteLayout::FromOverrides(AllOverworldExtensions(),
                                                      rom.size());
  ASSERT_TRUE(layout.ok()) << layout.status();
  data.overworld_palette_layout = *layout;
  ASSERT_TRUE(zelda3::LoadPalettes(rom, data).ok());
  ASSERT_EQ(data.palette_groups.overworld_main.size(), 22);
  ASSERT_EQ(data.palette_groups.overworld_aux.size(), 52);
  ASSERT_EQ(data.palette_groups.overworld_animated.size(), 30);

  auto* main_pal = data.palette_groups.overworld_main.mutable_palette(21);
  (*main_pal)[34] = gfx::SnesColor(0x2345);
  (*main_pal)[34].set_modified(true);

  auto* aux_pal = data.palette_groups.overworld_aux.mutable_palette(51);
  (*aux_pal)[20] = gfx::SnesColor(0x3456);
  (*aux_pal)[20].set_modified(true);

  auto* anim_pal = data.palette_groups.overworld_animated.mutable_palette(29);
  (*anim_pal)[6] = gfx::SnesColor(0x4567);
  (*anim_pal)[6].set_modified(true);

  const uint32_t expected_main_pc = 0x22F400 + 15 * 70 + 68;
  const uint32_t expected_aux_pc = 0x22F900 + 31 * 42 + 40;
  const uint32_t expected_anim_pc = 0x22FE40 + 15 * 14 + 12;

  const auto before = rom.vector();
  auto& flag = core::FeatureFlags::get().kSaveAllPalettes;
  const bool previous = flag;
  struct RestoreFlag {
    bool& flag;
    bool value;
    ~RestoreFlag() { flag = value; }
  } restore{flag, previous};
  flag = true;

  ASSERT_TRUE(zelda3::SaveGameData(rom, data).ok());
  auto expected = before;
  expected[expected_main_pc] = 0x45;
  expected[expected_main_pc + 1] = 0x23;
  expected[expected_aux_pc] = 0x56;
  expected[expected_aux_pc + 1] = 0x34;
  expected[expected_anim_pc] = 0x67;
  expected[expected_anim_pc + 1] = 0x45;
  EXPECT_EQ(rom.vector(), expected);
  EXPECT_FALSE((*main_pal)[34].is_modified());
  EXPECT_FALSE((*aux_pal)[20].is_modified());
  EXPECT_FALSE((*anim_pal)[6].is_modified());

  zelda3::GameData reloaded(&rom);
  reloaded.overworld_palette_layout = *layout;
  ASSERT_TRUE(zelda3::LoadPalettes(rom, reloaded).ok());
  EXPECT_EQ(reloaded.palette_groups.overworld_main.palette_ref(21)[34].snes(),
            0x2345);
  EXPECT_EQ(reloaded.palette_groups.overworld_aux.palette_ref(51)[20].snes(),
            0x3456);
  EXPECT_EQ(
      reloaded.palette_groups.overworld_animated.palette_ref(29)[6].snes(),
      0x4567);
}

TEST(PaletteRecordResolverTest,
     BoundPaletteSetExtensionValidatesRangeOverlapAndAddresses) {
  core::RomAddressOverrides with_palset = AllOverworldExtensions();
  with_palset.addresses.insert({
      {core::RomAddressKey::kOverworldPaletteSetExtensionPc, 0x22FF20},
      {core::RomAddressKey::kOverworldPaletteSetExtensionCount, 56},
      {core::RomAddressKey::kOverworldPaletteSetExtensionAbi, 1},
  });
  const auto layout =
      OverworldPaletteLayout::FromOverrides(with_palset, 0x240000);
  ASSERT_TRUE(layout.ok()) << layout.status();
  EXPECT_TRUE(layout->has_palette_set_extension());
  EXPECT_EQ(layout->PaletteSetCount(), 0x57);
  EXPECT_EQ(layout->MaxPaletteSetSelector(), 0x56);

  const uint32_t legacy_base = 0x075504;
  const auto legacy =
      layout->ResolvePaletteSetAddress(0x1E, legacy_base, 0x240000);
  ASSERT_TRUE(legacy.ok()) << legacy.status();
  EXPECT_EQ(*legacy, legacy_base + 0x1E * 4);

  const auto first_ext =
      layout->ResolvePaletteSetAddress(0x1F, legacy_base, 0x240000);
  ASSERT_TRUE(first_ext.ok()) << first_ext.status();
  EXPECT_EQ(*first_ext, 0x22FF20u);

  const auto last_ext =
      layout->ResolvePaletteSetAddress(0x56, legacy_base, 0x240000);
  ASSERT_TRUE(last_ext.ok()) << last_ext.status();
  EXPECT_EQ(*last_ext, 0x22FF20u + 55u * 4u);

  EXPECT_FALSE(
      layout->ResolvePaletteSetAddress(0x57, legacy_base, 0x240000).ok());

  // Missing one key, bad ABI, count=0, count>97, bank overflow, or Anim overlap
  // must fail closed.
  for (const auto* key :
       {core::RomAddressKey::kOverworldPaletteSetExtensionPc,
        core::RomAddressKey::kOverworldPaletteSetExtensionCount,
        core::RomAddressKey::kOverworldPaletteSetExtensionAbi}) {
    auto partial = with_palset;
    partial.addresses.erase(key);
    EXPECT_FALSE(OverworldPaletteLayout::FromOverrides(partial, 0x240000).ok());
  }
  for (uint32_t bad_count : {0u, 98u}) {
    auto bad = with_palset;
    bad.addresses[core::RomAddressKey::kOverworldPaletteSetExtensionCount] =
        bad_count;
    EXPECT_FALSE(OverworldPaletteLayout::FromOverrides(bad, 0x240000).ok());
  }
  {
    auto bad_abi = with_palset;
    bad_abi.addresses[core::RomAddressKey::kOverworldPaletteSetExtensionAbi] =
        2;
    EXPECT_FALSE(OverworldPaletteLayout::FromOverrides(bad_abi, 0x240000).ok());
  }
  {
    auto anim_overlap = with_palset;
    anim_overlap
        .addresses[core::RomAddressKey::kOverworldPaletteSetExtensionPc] =
        0x22FF00;
    EXPECT_FALSE(
        OverworldPaletteLayout::FromOverrides(anim_overlap, 0x240000).ok());
  }
  {
    auto bank_overflow = with_palset;
    bank_overflow
        .addresses[core::RomAddressKey::kOverworldPaletteSetExtensionPc] =
        0x22FFF0;
    EXPECT_FALSE(
        OverworldPaletteLayout::FromOverrides(bank_overflow, 0x400000).ok());
  }
  EXPECT_FALSE(
      OverworldPaletteLayout::FromOverrides(with_palset, 0x22FFFF).ok());
}

}  // namespace test
}  // namespace yaze
