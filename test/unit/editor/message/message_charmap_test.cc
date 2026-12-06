#include "app/editor/message/message_charmap.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "app/editor/message/message_data.h"
#include "app/editor/message/message_editor.h"
#include "fixtures/expanded_overworld/native_directory_fixture.h"
#include "rom/rom.h"

namespace yaze::editor {

class MessageEditorFontSaveTestPeer {
 public:
  static void SeedWidthTableAndMarkDirty(MessageEditor& editor, uint8_t slot,
                                         uint8_t value) {
    editor.message_preview_.width_array[slot] = value;
    editor.MarkDomainDirty(MessageEditor::SaveDomain::kFontWidths);
  }

  static void SetFontDataLoaded(MessageEditor& editor) {
    editor.font_graphics_loaded_ = true;
    editor.raw_font_gfx_data_.fill(0);
    // Seed a couple of visible pixels in base letter 'a' (0x1A) and '!' (0x3E)
    // so Spanish glyph synthesis writes real non-zero pixels.
    for (int y = 6; y <= 12; ++y) {
      SetGlyphPixel(editor.raw_font_gfx_data_, 0x1A, 2, y, 2);
      SetGlyphPixel(editor.raw_font_gfx_data_, 0x1A, 3, y, 1);
      SetGlyphPixel(editor.raw_font_gfx_data_, 0x3E, 2, y, 2);
    }
  }

  static absl::StatusOr<std::vector<std::pair<uint32_t, uint32_t>>>
  PlannedRanges(const MessageEditor& editor) {
    auto plan_or = editor.BuildSavePlan(true, true, true, true);
    if (!plan_or.ok()) {
      return plan_or.status();
    }
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (const auto& write : plan_or->writes) {
      out.emplace_back(write.start, write.end());
    }
    return out;
  }

  static bool HasFontGraphicsWrite(const MessageEditor& editor) {
    auto plan_or = editor.BuildSavePlan(true, true, true, true);
    return plan_or.ok() && plan_or->saves_font_graphics;
  }
};

namespace {

Rom MakeFontTestRom() {
  std::vector<uint8_t> data(0x200000, 0x00);
  // Populate vanilla Bank $0E VWF bitmask sentinel at PC 0x74B42 ($0E:CB42).
  constexpr std::array<uint8_t, 8> kBitmask = {0x80, 0x40, 0x20, 0x10,
                                               0x08, 0x04, 0x02, 0x01};
  std::copy(kBitmask.begin(), kBitmask.end(),
            data.begin() + kStockRomVwfBitmaskPc);
  // Plant sentinel patterns in HUD tiles (0x70C70..0x70CFF, 0x70D70..0x70FFF)
  // and executable Bank $0E code (0x71000..0x73FFF).
  std::fill(data.begin() + 0x70C70, data.begin() + 0x70D00, uint8_t{0xA5});
  std::fill(data.begin() + 0x70D70, data.begin() + 0x71000, uint8_t{0x5A});
  std::fill(data.begin() + 0x71000, data.begin() + 0x74000, uint8_t{0xCC});

  Rom rom;
  EXPECT_TRUE(rom.LoadFromData(data).ok());
  return rom;
}

TEST(MessageCharmapTest, SpanishPresetMatchesOptionAContractAndJsonRoundTrips) {
  const MessageCharmap es = MessageCharmap::BuildSpanishCharmapPreset();
  EXPECT_EQ(es.locale, "es");
  ASSERT_EQ(es.size(), 16u);

  // Exact Option A 16-slot layout.
  EXPECT_EQ(es.EncodeChar("\xC3\xA1"), std::optional<uint8_t>(0x5F));  // á
  EXPECT_EQ(es.EncodeChar("\xC3\xA9"), std::optional<uint8_t>(0x61));  // é
  EXPECT_EQ(es.EncodeChar("\xC3\xAD"), std::optional<uint8_t>(0x62));  // í
  EXPECT_EQ(es.EncodeChar("\xC3\xB3"), std::optional<uint8_t>(0x63));  // ó
  EXPECT_EQ(es.EncodeChar("\xC3\xBA"), std::optional<uint8_t>(0x64));  // ú
  EXPECT_EQ(es.EncodeChar("\xC3\xB1"), std::optional<uint8_t>(0x65));  // ñ
  EXPECT_EQ(es.EncodeChar("\xC3\xBC"), std::optional<uint8_t>(0x66));  // ü
  EXPECT_EQ(es.EncodeChar("\xC2\xA1"), std::optional<uint8_t>(0x60));  // ¡
  EXPECT_EQ(es.EncodeChar("\xC2\xBF"), std::optional<uint8_t>(0x5A));  // ¿
  EXPECT_EQ(es.EncodeChar("\xC3\x81"), std::optional<uint8_t>(0x52));  // Á
  EXPECT_EQ(es.EncodeChar("\xC3\x89"), std::optional<uint8_t>(0x53));  // É
  EXPECT_EQ(es.EncodeChar("\xC3\x8D"), std::optional<uint8_t>(0x54));  // Í
  EXPECT_EQ(es.EncodeChar("\xC3\x93"), std::optional<uint8_t>(0x55));  // Ó
  EXPECT_EQ(es.EncodeChar("\xC3\x9A"), std::optional<uint8_t>(0x56));  // Ú
  EXPECT_EQ(es.EncodeChar("\xC3\x91"), std::optional<uint8_t>(0x57));  // Ñ
  EXPECT_EQ(es.EncodeChar("\xC3\x9C"), std::optional<uint8_t>(0x58));  // Ü

  EXPECT_EQ(es.WidthOverrideFor(0x60), std::optional<uint8_t>(3));
  EXPECT_EQ(es.WidthOverrideFor(0x5A), std::optional<uint8_t>(7));
  EXPECT_EQ(es.WidthOverrideFor(0x62), std::optional<uint8_t>(4));

  // Preserved vanilla/special slots must NOT be claimed by Option A.
  for (uint8_t preserved : {0x43, 0x47, 0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D,
                            0x4E, 0x4F, 0x50, 0x5B, 0x5C, 0x5D, 0x5E}) {
    EXPECT_EQ(es.EntryForByte(preserved), nullptr)
        << "Slot 0x" << std::hex << static_cast<int>(preserved);
  }

  // JSON round-trip + file save/load.
  const std::string json_text = es.SerializeJson();
  auto parsed_or = MessageCharmap::ParseJson(json_text);
  ASSERT_TRUE(parsed_or.ok()) << parsed_or.status();
  EXPECT_EQ(parsed_or->locale, "es");
  EXPECT_EQ(parsed_or->size(), 16u);
  EXPECT_EQ(parsed_or->DecodeByte(0x65),
            std::optional<std::string_view>("\xC3\xB1"));

  const auto dir =
      std::filesystem::temp_directory_path() /
      ("yaze_charmap_test_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto path = dir / "charmap.json";
  ASSERT_TRUE(es.SaveToFile(path).ok());
  auto loaded = MessageCharmap::LoadFromFile(path);
  ASSERT_TRUE(loaded.ok()) << loaded.status();
  EXPECT_EQ(loaded->size(), 16u);
  EXPECT_EQ(loaded->EncodeChar("\xC2\xBF"), std::optional<uint8_t>(0x5A));
  std::filesystem::remove_all(dir);
}

TEST(MessageCharmapTest,
     Utf8SpanishCodecRoundTripsLosslesslyWithControlTokens) {
  const MessageCharmap es = MessageCharmap::BuildSpanishCharmapPreset();
  const std::string text =
      "[W:02][S:03]\xC2\xA1"
      "Hola, [L]! \xC2\xBF"
      "Est\xC3\xA1"
      "s bien?[2]"
      "Ping\xC3\xBC"
      "ino, ni\xC3\xB1"
      "o, m\xC3\xBAsica, \xC3\x81\xC3\x89"
      "\xC3\x8D\xC3\x93\xC3\x9A\xC3\x91\xC3\x9C"
      " \xC3\xA9\xC3\xAD\xC3\xB3"
      "[...][K][SFX:2D]";

  // Vanilla ASCII parser (charmap == nullptr) rejects non-ASCII Spanish UTF-8.
  const auto vanilla_parse = ParseMessageToDataWithDiagnostics(text, nullptr);
  EXPECT_FALSE(vanilla_parse.ok());

  // Charmap-aware parser encodes cleanly and decodes back bit-for-bit.
  const auto es_parse = ParseMessageToDataWithDiagnostics(text, &es);
  ASSERT_TRUE(es_parse.ok())
      << (es_parse.errors.empty() ? "" : es_parse.errors.front());
  ASSERT_FALSE(es_parse.bytes.empty());

  const std::string decoded = DecodeMessageBytes(es_parse.bytes, {}, &es);
  // DecodeMessageBytes inserts a display newline before [2], which is ignored
  // by the encoder; strip '\n' for exact round-trip comparison.
  std::string flat_decoded = decoded;
  flat_decoded.erase(
      std::remove(flat_decoded.begin(), flat_decoded.end(), '\n'),
      flat_decoded.end());
  EXPECT_EQ(flat_decoded, text);
}

TEST(MessageCharmapTest, TwoBppPixelReadWriteAndSpanishSynthesisProtectBank0E) {
  std::array<uint8_t, kRawFontGraphicsBytes> raw{};
  // Plant sentinel bytes outside 0x00..0x66 dialogue glyph tiles.
  std::fill(raw.begin() + 0x0C70, raw.begin() + 0x0D00, uint8_t{0xA5});
  std::fill(raw.begin() + 0x0D70, raw.end(), uint8_t{0xCC});

  // Pixel read/write across top (y=3) and bottom (y=11) tiles for colors 0..3.
  for (uint8_t c = 0; c < 4; ++c) {
    SetGlyphPixel(raw, 0x1A, c, 3, c);
    SetGlyphPixel(raw, 0x1A, c, 11, c);
    EXPECT_EQ(GetGlyphPixel(raw, 0x1A, c, 3), c);
    EXPECT_EQ(GetGlyphPixel(raw, 0x1A, c, 11), c);
  }

  // Seed representative base glyphs used by Spanish synthesis.
  for (uint8_t base : {0x00, 0x04, 0x08, 0x0D, 0x0E, 0x14, 0x1A, 0x1E, 0x22,
                       0x27, 0x28, 0x2E, 0x3E, 0x3F}) {
    for (int y = 5; y <= 13; ++y) {
      SetGlyphPixel(raw, base, 2, y, 2);
      SetGlyphPixel(raw, base, 3, y, 1);
    }
  }

  const MessageCharmap es = MessageCharmap::BuildSpanishCharmapPreset();
  std::array<uint8_t, kDialogueGlyphSlotCount> widths{};
  std::set<uint8_t> modified;
  const int synthesized =
      ApplyCharmapGlyphSynthesis(raw, widths, es, &modified);
  EXPECT_EQ(synthesized, 16);
  EXPECT_EQ(modified.size(), 16u);

  // Every synthesized slot must contain non-zero pixels.
  for (uint8_t slot : modified) {
    bool any_pixel = false;
    for (int y = 0; y < 16 && !any_pixel; ++y) {
      for (int x = 0; x < 8; ++x) {
        if (GetGlyphPixel(raw, slot, x, y) != 0) {
          any_pixel = true;
          break;
        }
      }
    }
    EXPECT_TRUE(any_pixel) << "Synthesized slot 0x" << std::hex
                           << static_cast<int>(slot) << " is blank";
  }

  // HUD tiles and Bank $0E executable code regions must be untouched.
  for (size_t i = 0x0C70; i < 0x0D00; ++i) {
    EXPECT_EQ(raw[i], 0xA5) << "HUD tile byte mutated at 0x" << std::hex << i;
  }
  for (size_t i = 0x0D70; i < raw.size(); ++i) {
    EXPECT_EQ(raw[i], 0xCC)
        << "Protected Bank $0E byte mutated at 0x" << std::hex << i;
  }
}

TEST(MessageCharmapSavePlanTest,
     FontWidthSaveClampsTo99BytesAndProtectsVwfBitmask) {
  Rom rom = MakeFontTestRom();
  EditorDependencies deps;
  deps.rom = &rom;
  MessageEditor editor(&rom, deps);

  // Modify both a stock slot (0x5F) and an extended slot (0x63).
  MessageEditorFontSaveTestPeer::SeedWidthTableAndMarkDirty(editor, 0x5F, 6);
  MessageEditorFontSaveTestPeer::SeedWidthTableAndMarkDirty(editor, 0x63, 7);

  auto ranges_or = MessageEditorFontSaveTestPeer::PlannedRanges(editor);
  ASSERT_TRUE(ranges_or.ok()) << ranges_or.status();
  ASSERT_EQ(ranges_or->size(), 1u);
  EXPECT_EQ((*ranges_or)[0].first, static_cast<uint32_t>(kCharactersWidth));
  EXPECT_EQ((*ranges_or)[0].second, kStockRomVwfBitmaskPc);

  ASSERT_TRUE(editor.Save().ok());
  EXPECT_EQ(rom.vector()[kCharactersWidth + 0x5F], 6);
  // Byte 0x63 at PC 0x74B42 is $80 (VWF bitmask) and MUST remain untouched!
  EXPECT_EQ(rom.vector()[kStockRomVwfBitmaskPc], 0x80);
}

TEST(MessageCharmapSavePlanTest,
     FontGraphicsSaveEmitsNarrowDialogueRangesAndProtectsBank0ECode) {
  test::native_overworld::NativeDirectoryFixture fixture;
  // Seed Bank $0E VWF bitmask + HUD/code sentinels in native layout ROM.
  fixture.bytes[kStockRomVwfBitmaskPc] = 0x80;
  std::fill(fixture.bytes.begin() + 0x70C70, fixture.bytes.begin() + 0x70D00,
            uint8_t{0xA5});
  std::fill(fixture.bytes.begin() + 0x70D70, fixture.bytes.begin() + 0x71000,
            uint8_t{0x5A});
  std::fill(fixture.bytes.begin() + 0x71000, fixture.bytes.begin() + 0x74000,
            uint8_t{0xCC});

  Rom rom;
  ASSERT_TRUE(rom.LoadFromData(fixture.bytes).ok());
  EditorDependencies deps;
  deps.rom = &rom;
  MessageEditor editor(&rom, deps);

  // Ordinary untouched editor emits zero font graphics writes.
  EXPECT_FALSE(MessageEditorFontSaveTestPeer::HasFontGraphicsWrite(editor));

  MessageEditorFontSaveTestPeer::SetFontDataLoaded(editor);
  editor.ApplySpanishPresetAndSynthesize();
  EXPECT_TRUE(MessageEditorFontSaveTestPeer::HasFontGraphicsWrite(editor));

  auto ranges_or = MessageEditorFontSaveTestPeer::PlannedRanges(editor);
  ASSERT_TRUE(ranges_or.ok()) << ranges_or.status();
  ASSERT_FALSE(ranges_or->empty());
  for (const auto& [start, end] : *ranges_or) {
    if (start >= kFontGraphicsRomPc && start < kFontGraphicsRomPc + 0x4000) {
      EXPECT_LE(end, kFontGraphicsSafeEndPc)
          << "Font write range leaked into Bank $0E code >= 0x71000";
      const bool touches_hud_gap = (start < 0x70D00 && end > 0x70C70);
      EXPECT_FALSE(touches_hud_gap)
          << "Font write range overlapped HUD tiles 0x70C70..0x70CFF";
    }
    if (start == static_cast<uint32_t>(kCharactersWidth)) {
      EXPECT_LE(end, kStockRomVwfBitmaskPc);
    }
  }

  ASSERT_TRUE(editor.Save().ok());
  // Verify Bank $0E VWF bitmask, HUD tiles, and Bank $0E code are untouched.
  EXPECT_EQ(rom.vector()[kStockRomVwfBitmaskPc], 0x80);
  for (size_t i = 0x70C70; i < 0x70D00; ++i) {
    EXPECT_EQ(rom.vector()[i], 0xA5);
  }
  for (size_t i = 0x70D70; i < 0x71000; ++i) {
    EXPECT_EQ(rom.vector()[i], 0x5A);
  }
  for (size_t i = 0x71000; i < 0x74000; ++i) {
    EXPECT_EQ(rom.vector()[i], 0xCC);
  }
  // Verify native overworld owned ranges stayed byte-exact.
  const auto owned = rom::NativeOverworldOwnedRanges(
      rom.InspectLyraLayout(), fixture.bytes.data(), fixture.bytes.size());
  ASSERT_TRUE(owned.ok()) << owned.status();
  for (const auto& [begin, end] : *owned) {
    EXPECT_TRUE(std::equal(fixture.bytes.begin() + begin,
                           fixture.bytes.begin() + end,
                           rom.vector().begin() + begin));
  }
}

}  // namespace
}  // namespace yaze::editor
