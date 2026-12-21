#include "cli/handlers/game/overworld_tile16_refs.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "rom/rom.h"

namespace yaze::cli {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

constexpr size_t kRomSize = 0x200000;
constexpr uint32_t kStreamPc = 0x078000;       // SNES $0F:8000
constexpr uint32_t kEmptyStreamPc = 0x078100;  // SNES $0F:8100

void PutPointer(std::vector<uint8_t>& rom, int map, uint32_t snes) {
  const size_t at = overworld::kOverlayStreamPointerPc + map * 3;
  rom[at] = snes & 0xFF;
  rom[at + 1] = (snes >> 8) & 0xFF;
  rom[at + 2] = (snes >> 16) & 0xFF;
}

void PutDefinition(std::vector<uint8_t>& rom, uint16_t id, uint8_t fill) {
  for (int i = 0; i < 8; ++i) {
    rom[overworld::kExpandedTile16Pc + id * 8 + i] =
        static_cast<uint8_t>(fill + i);
  }
}

// Every map points at a bare RTL except ov1B, which draws $0611, $0612 (INC A,
// STA abs,X) and $0094. Map ov1E reuses $0094.
std::vector<uint8_t> BuildOverlayRom() {
  std::vector<uint8_t> rom(kRomSize, 0);
  rom[kEmptyStreamPc] = 0x6B;
  for (int map = 0; map < overworld::kOverlayStreamMapCount; ++map) {
    PutPointer(rom, map, 0x0F8100);
  }
  const std::vector<uint8_t> stream = {
      0xA9, 0x11, 0x06,  // LDA #$0611
      0x8D, 0x00, 0x20,  // STA $2000
      0x1A,              // INC A
      0x9D, 0x02, 0x20,  // STA $2002,X
      0xA9, 0x94, 0x00,  // LDA #$0094
      0x8D, 0x04, 0x20,  // STA $2004
      0x6B,              // RTL
  };
  std::copy(stream.begin(), stream.end(), rom.begin() + kStreamPc);
  PutPointer(rom, 0x1B, 0x0F8000);
  const std::vector<uint8_t> second = {0xA9, 0x94, 0x00, 0x8D,
                                       0x10, 0x20, 0x6B};
  std::copy(second.begin(), second.end(), rom.begin() + kStreamPc + 0x40);
  PutPointer(rom, 0x1E, 0x0F8040);
  PutDefinition(rom, 0x611, 0x10);
  PutDefinition(rom, 0x612, 0x20);
  PutDefinition(rom, 0x094, 0x30);
  return rom;
}

TEST(OverworldTile16RefsTest, DecodesLdaStaIncStreams) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildOverlayRom()).ok());
  auto refs = overworld::CollectOverlayStreamTile16Refs(rom);
  ASSERT_TRUE(refs.ok()) << refs.status();
  ASSERT_EQ(refs->size(), 3u);
  EXPECT_THAT(refs->at(0x611), ElementsAre("ov1B"));
  EXPECT_THAT(refs->at(0x612), ElementsAre("ov1B"));
  EXPECT_THAT(refs->at(0x094), ElementsAre("ov1B", "ov1E"));
}

TEST(OverworldTile16RefsTest, UnknownOpcodeAndMissingRtlFail) {
  auto data = BuildOverlayRom();
  data[kStreamPc + 6] = 0xEA;  // NOP in place of INC A
  Rom bad_op;
  ASSERT_TRUE(bad_op.LoadFromData(data).ok());
  auto refs = overworld::CollectOverlayStreamTile16Refs(bad_op);
  ASSERT_FALSE(refs.ok());
  EXPECT_THAT(std::string(refs.status().message()),
              HasSubstr("ov1B: unexpected opcode $EA at PC $078006"));

  data = BuildOverlayRom();
  for (size_t at = 0x070000; at + 3 <= 0x070000 + 3 * 1100; at += 3) {
    data[at] = 0x8D;
  }
  PutPointer(data, 0x05, 0x0E8000);  // PC $070000: STA forever
  Rom no_rtl;
  ASSERT_TRUE(no_rtl.LoadFromData(data).ok());
  refs = overworld::CollectOverlayStreamTile16Refs(no_rtl);
  ASSERT_FALSE(refs.ok());
  EXPECT_THAT(std::string(refs.status().message()),
              HasSubstr("ov05: no RTL after 1024 stores"));
}

TEST(OverworldTile16RefsTest, AsmImmediatesUseTheLastLabel) {
  overworld::Tile16Users refs;
  overworld::AddOverlayAsmTile16Refs(
      "  LDA.w #$0001 : STA.w $2000\n"
      "ZoraTemple_EntranceAnimation:\n"
      "  LDA.w #$0094 : STA.w $2000\n"
      "  LDA.w #$1234 : STA.w $2000 ; not a Tile16 ID\n"
      "  LDA #$0095\n",
      "overlays.asm", &refs);
  ASSERT_EQ(refs.size(), 2u);
  EXPECT_THAT(refs.at(0x001), ElementsAre("overlays.asm"));
  EXPECT_THAT(refs.at(0x094), ElementsAre("ZoraTemple_EntranceAnimation"));
  EXPECT_THAT(overworld::CollectAsmTile16Constants(
                  "LDA #$0123\nlda #$0aBc : CMP #$1234\n"),
              ElementsAre(0x123, 0xABC));
}

TEST(OverworldTile16RefsTest, RechecksContentsAndMembershipOnEveryAllocation) {
  namespace fs = std::filesystem;
  const auto dir =
      fs::temp_directory_path() /
      ("new_tile16_refs_" +
       std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
  ASSERT_TRUE(fs::create_directory(dir));
  const auto file = dir / "map.asm";
  std::ofstream(file) << "LDA #$0043";
  const auto stamp = fs::last_write_time(file);
  int count = 0;
  auto scan = [&]() {
    auto result =
        overworld::CollectAsmTile16ConstantsFromDir(dir.string(), &count);
    EXPECT_TRUE(result.ok());
    return result.value_or(std::set<uint16_t>{});
  };
  EXPECT_THAT(scan(), ElementsAre(0x43));
  EXPECT_THAT(scan(), ElementsAre(0x43));
  std::ofstream(file) << "LDA #$0047";
  fs::last_write_time(file, stamp);
  EXPECT_THAT(scan(), ElementsAre(0x47));
  std::ofstream(dir / "new.asm") << "LDA #$0043";
  EXPECT_THAT(scan(), ElementsAre(0x43, 0x47));
  EXPECT_EQ(count, 2);
  fs::remove(file);
  EXPECT_THAT(scan(), ElementsAre(0x43));
  EXPECT_EQ(count, 1);
  fs::remove(dir / "new.asm");
  EXPECT_TRUE(scan().empty());
  EXPECT_EQ(count, 0);
  fs::remove(dir);
  EXPECT_FALSE(
      overworld::CollectAsmTile16ConstantsFromDir(dir.string(), &count).ok());
}

TEST(OverworldTile16RefsTest, RuntimePinsKeepWarnOnlySlotsWritable) {
  const auto pins_path =
      std::filesystem::temp_directory_path() /
      ("tile16_runtime_pins_" +
       std::to_string(::testing::UnitTest::GetInstance()->random_seed()) +
       ".json");
  {
    std::ofstream out(pins_path);
    out << R"({"tile16": {
      "001": {"def": "0000000000000000", "users": ["overlay"]},
      "036": {"def": "0000000000000000", "policy": "block",
              "users": ["bush match"]},
      "DD3": {"def": "0000000000000000", "policy": "warn",
              "users": ["old grave reveal"]}
    }})";
  }
  const auto allocation = overworld::LoadTile16Pins(pins_path.string(), true);
  ASSERT_TRUE(allocation.ok()) << allocation.status();
  EXPECT_EQ(allocation->at(0xDD3), (std::set<std::string>{"old grave reveal"}));
  const auto pins = overworld::LoadTile16Pins(pins_path.string());
  std::filesystem::remove(pins_path);
  ASSERT_TRUE(pins.ok()) << pins.status();
  EXPECT_EQ(pins->size(), 2);
  EXPECT_EQ(pins->at(0x001), (std::set<std::string>{"overlay"}));
  EXPECT_EQ(pins->at(0x036), (std::set<std::string>{"bush match"}));
  EXPECT_FALSE(pins->contains(0xDD3));
}

TEST(OverworldTile16RefsTest, PinsReportChangedAndUnpinned) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildOverlayRom()).ok());
  auto refs = overworld::CollectOverlayStreamTile16Refs(rom);
  ASSERT_TRUE(refs.ok());
  auto def611 = overworld::Tile16DefinitionHex(rom, 0x611);
  ASSERT_TRUE(def611.ok());
  EXPECT_EQ(*def611, "1011121314151617");
  const std::string pins = R"({"tile16": {
      "611": {"def": "1011121314151617", "users": ["ov1B"]},
      "094": {"def": "0000000000000000", "users": ["ov1B", "ov1E"]}}})";
  auto report = overworld::CompareTile16Pins(rom, *refs, pins);
  ASSERT_TRUE(report.ok()) << report.status();
  EXPECT_EQ(report->matched, 1);
  ASSERT_EQ(report->changed.size(), 1u);
  EXPECT_EQ(report->changed[0].id, 0x094);
  EXPECT_EQ(report->changed[0].current, "3031323334353637");
  EXPECT_THAT(report->unpinned, ElementsAre(0x612));
  EXPECT_FALSE(overworld::CompareTile16Pins(rom, *refs, "[]").ok());
}

TEST(OverworldTile16RefsTest, CommandListsRefsAndFailsOnChangedPin) {
  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(BuildOverlayRom()).ok());
  handlers::OverworldTile16RefsCommandHandler handler;
  std::string output;
  ASSERT_TRUE(handler.Run({"--format=json"}, &rom, &output).ok()) << output;
  auto json = nlohmann::json::parse(output);
  EXPECT_EQ(json["referenced_ids"], 3);
  ASSERT_EQ(json["references"].size(), 3u);
  EXPECT_EQ(json["references"][0]["tile16"], "0x094");
  EXPECT_EQ(json["references"][0]["definition"], "3031323334353637");

  const auto pins_path =
      std::filesystem::temp_directory_path() /
      ("tile16_pins_" +
       std::to_string(::testing::UnitTest::GetInstance()->random_seed()) +
       ".json");
  {
    std::ofstream out(pins_path);
    out << R"({"tile16": {"612": {"def": "ffffffffffffffff"}}})";
  }
  output.clear();
  const auto status = handler.Run(
      {"--pins", pins_path.string(), "--format=json"}, &rom, &output);
  std::filesystem::remove(pins_path);
  EXPECT_FALSE(status.ok());
  EXPECT_THAT(output, HasSubstr("\"changed\""));
  EXPECT_THAT(output, HasSubstr("0x612"));
}

TEST(OverworldTile16RefsTest, ReadsTile16DefinitionFromLyraEntry400) {
  test::native_overworld::NativeDirectoryFixture fixture;
  const uint32_t table_pc = fixture.Entry(400).pc_address;
  ASSERT_NE(table_pc, static_cast<uint32_t>(overworld::kExpandedTile16Pc));
  const std::vector<uint8_t> def = {0x11, 0x22, 0x33, 0x44,
                                    0x55, 0x66, 0x77, 0x88};
  std::copy(def.begin(), def.end(),
            fixture.bytes.begin() + table_pc + 0x05 * 8);
  fixture.Seal();

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  auto hex = overworld::Tile16DefinitionHex(rom, 0x005);
  ASSERT_TRUE(hex.ok()) << hex.status();
  EXPECT_EQ(*hex, "1122334455667788");
}

TEST(OverworldTile16RefsTest, DecodesIndexedOverlayStreamsWithLdxRepSepAndRts) {
  auto data = BuildOverlayRom();
  data[0x77676] = 0x6B;  // Custom 24-bit overlay table active
  const std::vector<uint8_t> indexed_stream = {
      0xC2, 0x30,        // REP #$30 (16-bit A/X)
      0xA9, 0x26, 0x01,  // LDA #$0126
      0xA2, 0x40, 0x00,  // LDX #$0040
      0x9D, 0x00, 0x21,  // STA $2100,X -> $2140 (Map16 buffer)
      0x1A,              // INC A -> #$0127
      0x9D, 0x02, 0x21,  // STA $2102,X -> $2142 (Map16 buffer)
      0xE2, 0x30,        // SEP #$30 (8-bit A/X)
      0xA9, 0x15,        // LDA #$15 (8-bit SFX byte, NOT Tile16)
      0x8D, 0x2F, 0x01,  // STA $012F (SFX register outside $2000..$3FFE)
      0x60,              // RTS
  };
  std::copy(indexed_stream.begin(), indexed_stream.end(),
            data.begin() + kStreamPc + 0x80);
  PutPointer(data, 0x04, 0x0F8080);

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(data).ok());
  auto refs = overworld::CollectOverlayStreamTile16Refs(rom);
  ASSERT_TRUE(refs.ok()) << refs.status();
  EXPECT_THAT(refs->at(0x126), ElementsAre("ov04"));
  EXPECT_THAT(refs->at(0x127), ElementsAre("ov04"));
  EXPECT_FALSE(refs->contains(0x015));
  EXPECT_FALSE(refs->contains(0x115));

  // Vanilla bank-$0E 16-bit pointer table at $077664 also decodes indexed RTS.
  std::vector<uint8_t> vanilla(kRomSize, 0);
  vanilla[0x77676] = 0x00;
  vanilla[0x77664 + 0x04 * 2] = 0x00;
  vanilla[0x77664 + 0x04 * 2 + 1] = 0x82;  // $0E:8200 -> PC $070200
  std::copy(indexed_stream.begin(), indexed_stream.end(),
            vanilla.begin() + 0x070200);
  Rom vanilla_rom;
  ASSERT_TRUE(vanilla_rom.LoadFromData(vanilla).ok());
  auto vanilla_refs = overworld::CollectOverlayStreamTile16Refs(vanilla_rom);
  ASSERT_TRUE(vanilla_refs.ok()) << vanilla_refs.status();
  EXPECT_THAT(vanilla_refs->at(0x126), ElementsAre("ov04"));
  EXPECT_THAT(vanilla_refs->at(0x127), ElementsAre("ov04"));
}

TEST(OverworldTile16RefsTest, TileWordBoundariesAndPatchAnnotations) {
  auto ids = overworld::CollectAsmTile16Constants(
      "  lda #$0abc : cmp #$0CDE ; #$0EEE\n"
      "  lda #$01111 : cmp #$0222_A : lda #$0333Z\n"
      "#mixed_gApTiLe16: dw $0123,$0456\n"
      "mixed_GapTile16_End:\n"
      "  dw $0777\n"
      " OrG   $02AD0A ; GraveyardReveals\n"
      "  dw $0789\n"
      "  nop\n"
      " org $X123 ; Door\n"
      "  dw $0888\n");
  EXPECT_THAT(ids, ElementsAre(0x123, 0x456, 0x789, 0xABC, 0xCDE));
}

TEST(OverworldTile16RefsTest,
     AsmScannerExtractsScopedTile16DefinesAndDwTablesWithoutFalsePositives) {
  const std::string asm_source =
      "; Commented-out #$0999 and dw $0998 must be ignored\n"
      "!Boat_IslandOpenTile = $085E\n"
      "!Gate_OpenLeft = $0FAE\n"
      "!Gate_SealTile = $08AC\n"
      "!Dig_CustomTile16 = $0FF2\n"
      "!Gate_OffLeft = $04EA ; buffer offset, not a Tile16 ID\n"
      "!QuestIndoorX = $0178 ; pixel coordinate, not a door Tile16\n"
      "OverworldDoorStyles:\n"
      "  dw $00FB, $00FC, $0126, $01A9\n"
      "OverworldDoorStyles_end:\n"
      "PaletteColors:\n"
      "  dw $0C04, $048D\n"
      "HorseFenceTile16s:\n"
      "  dw $0EF2, $0EF4\n"
      "HorseFenceTile16s_End:\n"
      "MawOffsets:\n"
      "  dw $03A4, $03A6\n"
      "Custom_MawTiles:\n"
      "  dw $0818, $0DAB\n"
      "  LDA.b $10\n"
      "org $02AD0A ; @hook module=Overworld name=GraveyardReveals kind=patch\n"
      "  dw $0756, $0758\n"
      "assert pc() == $02AD0E\n";

  const auto ids = overworld::CollectAsmTile16Constants(asm_source);
  EXPECT_TRUE(ids.contains(0x85E));
  EXPECT_TRUE(ids.contains(0xFAE));
  EXPECT_TRUE(ids.contains(0x8AC));
  EXPECT_TRUE(ids.contains(0xFF2));
  EXPECT_TRUE(ids.contains(0x0FB));
  EXPECT_TRUE(ids.contains(0x0FC));
  EXPECT_TRUE(ids.contains(0x126));
  EXPECT_TRUE(ids.contains(0x1A9));
  EXPECT_TRUE(ids.contains(0xEF2));
  EXPECT_TRUE(ids.contains(0xEF4));
  EXPECT_TRUE(ids.contains(0x818));
  EXPECT_TRUE(ids.contains(0xDAB));
  EXPECT_TRUE(ids.contains(0x756));
  EXPECT_TRUE(ids.contains(0x758));

  // Unrelated offsets, coordinates, colors, and comments stay excluded.
  EXPECT_FALSE(ids.contains(0x999));
  EXPECT_FALSE(ids.contains(0x998));
  EXPECT_FALSE(ids.contains(0x4EA));
  EXPECT_FALSE(ids.contains(0x178));
  EXPECT_FALSE(ids.contains(0xC04));
  EXPECT_FALSE(ids.contains(0x48D));
  EXPECT_FALSE(ids.contains(0x3A4));
  EXPECT_FALSE(ids.contains(0x3A6));
}

TEST(OverworldTile16RefsTest, ResolveProtectionSurfacesCorruptOverlayStreams) {
  auto data = BuildOverlayRom();
  data[kStreamPc + 6] = 0xEA;  // Corrupt opcode in ov1B
  Rom bad_rom;
  ASSERT_TRUE(bad_rom.LoadFromData(data).ok());

  auto resolved = overworld::ResolveTile16Protection(
      bad_rom, /*project_context=*/nullptr, /*project_arg=*/std::nullopt,
      /*asm_root=*/std::nullopt, /*raw_pin_args=*/{});
  EXPECT_FALSE(resolved.ok());
  EXPECT_THAT(std::string(resolved.status().message()),
              HasSubstr("unexpected opcode $EA"));
}

TEST(OverworldTile16RefsTest,
     AsmConstantsExtractDoorStyleAndRevealTablesWithoutNoisyDw) {
  const std::string asm_text =
      "OverworldDoorStyles:\n"
      "  dw $00FB, $00FC, $0126, $01A9 ; house door\n"
      "  dw $0B82, $0B83, $01BB, $0476 ; boat cabin\n"
      "OverworldDoorStyles_end:\n"
      "WoodenDoorOpenTiles:\n"
      "  dw $0127\n"
      "org $1BC955 ; @hook module=Overworld name=OverworldDoor_WoodenOpenL\n"
      "  dw $0126\n"
      "org $02AD32 ; @hook module=Overworld "
      "name=Liftables_GraveyardRevealsPit\n"
      "  dw $016A, $03E0, $066C, $0571\n"
      "UnrelatedCoordTable:\n"
      "  dw $0222, $0333 ; not tile16\n";
  const auto ids = overworld::CollectAsmTile16Constants(asm_text);
  EXPECT_TRUE(ids.contains(0x0126));
  EXPECT_TRUE(ids.contains(0x0127));
  EXPECT_TRUE(ids.contains(0x01A9));
  EXPECT_TRUE(ids.contains(0x01BB));
  EXPECT_TRUE(ids.contains(0x0476));
  EXPECT_TRUE(ids.contains(0x016A));
  EXPECT_FALSE(ids.contains(0x0222));
  EXPECT_FALSE(ids.contains(0x0333));
}

TEST(OverworldTile16RefsTest,
     ResolveProtectionDiscoversViaAsmRootAndProjectYaze) {
  const auto base =
      std::filesystem::temp_directory_path() /
      ("tile16_ledger_discovery_" +
       std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
  std::filesystem::remove_all(base);
  std::filesystem::create_directories(base / "repo" / "Data");
  std::filesystem::create_directories(base / "repo" / "Roms");
  std::filesystem::create_directories(base / "bundle");
  {
    std::ofstream out(base / "repo" / "Data" / "tile16_pins.json");
    out << R"({"tile16": {
      "126": {"def": "0000000000000000", "policy": "block", "users": ["door"]},
      "1A9": {"def": "0000000000000000", "policy": "block", "users": ["door"]},
      "DD3": {"def": "0000000000000000", "policy": "warn", "users": ["legacy"]}
    }})";
  }
  {
    std::ofstream out(base / "repo" / "Data" / "overlay_tile16_pins.json");
    out << R"({"tile16": {
      "476": {"def": "0000000000000000", "users": ["boat"]}
    }})";
  }
  {
    std::ofstream out(base / "bundle" / "project.yaze");
    out << "[files]\ncode_folder=../repo\n";
  }
  {
    std::ofstream out(base / "bundle" / "rom");
    std::string zero(0x200000, '\0');
    out.write(zero.data(), static_cast<std::streamsize>(zero.size()));
  }
  {
    std::ofstream out(base / "repo" / "Roms" / "edit.sfc");
    std::string zero(0x200000, '\0');
    out.write(zero.data(), static_cast<std::streamsize>(zero.size()));
  }

  Rom rom;
  ASSERT_TRUE(rom.LoadFromFile((base / "bundle" / "rom").string()).ok());

  // 1. Without --asm-root: discovers via <rom_dir>/project.yaze -> code_folder/Data.
  auto via_bundle = overworld::ResolveTile16Protection(
      rom, nullptr, std::nullopt, std::nullopt, {});
  ASSERT_TRUE(via_bundle.ok()) << via_bundle.status();
  EXPECT_TRUE(via_bundle->contains(0x126));
  EXPECT_TRUE(via_bundle->contains(0x1A9));
  EXPECT_TRUE(via_bundle->contains(0x476));
  EXPECT_FALSE(via_bundle->contains(0xDD3));

  // 2. Without --asm-root: discovers via ROM ancestor <repo>/Roms/edit.sfc -> <repo>/Data.
  Rom repo_rom;
  ASSERT_TRUE(
      repo_rom.LoadFromFile((base / "repo" / "Roms" / "edit.sfc").string())
          .ok());
  auto via_ancestor = overworld::ResolveTile16Protection(
      repo_rom, nullptr, std::nullopt, std::nullopt, {});
  ASSERT_TRUE(via_ancestor.ok()) << via_ancestor.status();
  EXPECT_TRUE(via_ancestor->contains(0x126));
  EXPECT_TRUE(via_ancestor->contains(0x476));
  EXPECT_FALSE(via_ancestor->contains(0xDD3));

  // 3. With --asm-root on an unassociated ROM: discovers <asm_root>/Data ledgers.
  Rom bare_rom;
  ASSERT_TRUE(bare_rom.LoadFromData(std::vector<uint8_t>(0x200000, 0)).ok());
  auto via_asm = overworld::ResolveTile16Protection(
      bare_rom, nullptr, std::nullopt, (base / "repo").string(), {});
  ASSERT_TRUE(via_asm.ok()) << via_asm.status();
  EXPECT_TRUE(via_asm->contains(0x126));
  EXPECT_TRUE(via_asm->contains(0x476));
  EXPECT_FALSE(via_asm->contains(0xDD3));

  std::filesystem::remove_all(base);
}

}  // namespace
}  // namespace yaze::cli
