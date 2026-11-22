#include "cli/handlers/game/overworld_tile16_refs.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "fixtures/lyra/native_directory_fixture.h"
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

}  // namespace
}  // namespace yaze::cli
