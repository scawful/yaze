#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "app/editor/code/memory_editor.h"
#include "app/gui/imgui_memory_editor.h"
#include "rom/rom.h"

namespace yaze::editor {
namespace {

TEST(MemoryEditorCompareTest, CancelledDialogPathIsIgnored) {
  MemoryEditor editor;
  EXPECT_FALSE(editor.LoadComparisonRom(""));
  EXPECT_FALSE(editor.show_compare_rom());
  EXPECT_TRUE(editor.compare_status().empty());
}

TEST(MemoryEditorCompareTest, UnreadablePathKeepsViewHidden) {
  MemoryEditor editor;
  EXPECT_FALSE(editor.LoadComparisonRom(
      "/nonexistent/yaze-memory-editor-compare-test/missing.sfc"));
  EXPECT_FALSE(editor.show_compare_rom());
  EXPECT_TRUE(editor.compare_status_is_error());
  EXPECT_FALSE(editor.compare_status().empty());
}

TEST(MemoryEditorWidgetTest, ComparisonDataStartsNull) {
  // Uninitialized ComparisonData caused Hex Editor SIGSEGV on DrawContents.
  gui::MemoryEditorWidget widget;
  EXPECT_EQ(widget.ComparisonData, nullptr);
  EXPECT_EQ(widget.ReadFn, nullptr);
  EXPECT_EQ(widget.WriteFn, nullptr);
  EXPECT_EQ(widget.HighlightFn, nullptr);
}

TEST(MemoryEditorSearchTest,
     ParseHexBytePatternHandlesFormatsAndRejectsInvalidInput) {
  auto spaced = ParseHexBytePattern("A9 01 8D");
  ASSERT_TRUE(spaced.ok()) << spaced.status();
  EXPECT_EQ(*spaced, (std::vector<uint8_t>{0xA9, 0x01, 0x8D}));

  auto prefixed = ParseHexBytePattern("$a9, 0x01-8d:ff");
  ASSERT_TRUE(prefixed.ok()) << prefixed.status();
  EXPECT_EQ(*prefixed, (std::vector<uint8_t>{0xA9, 0x01, 0x8D, 0xFF}));

  auto compact = ParseHexBytePattern("a9018d");
  ASSERT_TRUE(compact.ok()) << compact.status();
  EXPECT_EQ(*compact, (std::vector<uint8_t>{0xA9, 0x01, 0x8D}));

  EXPECT_FALSE(ParseHexBytePattern("").ok());
  EXPECT_FALSE(ParseHexBytePattern("   ").ok());
  EXPECT_FALSE(ParseHexBytePattern("A91").ok());
  EXPECT_FALSE(ParseHexBytePattern("GG").ok());
}

TEST(MemoryEditorSearchTest,
     FindPatternAndAsciiInBufferSupportForwardBackwardAndWrap) {
  const std::vector<uint8_t> buf = {
      0x00, 0xA9, 0x01, 0x8D, 0x20, 0xA9, 0x01, 0x8D, 0xFF,
  };
  const std::vector<uint8_t> needle = {0xA9, 0x01, 0x8D};

  EXPECT_EQ(FindPatternInBuffer(buf.data(), buf.size(), needle, 0, true, true),
            1u);
  EXPECT_EQ(FindPatternInBuffer(buf.data(), buf.size(), needle, 2, true, true),
            5u);
  // Forward wrap-around back to offset 1.
  EXPECT_EQ(FindPatternInBuffer(buf.data(), buf.size(), needle, 6, true, true),
            1u);
  EXPECT_EQ(FindPatternInBuffer(buf.data(), buf.size(), needle, 6, true, false),
            std::nullopt);
  // Backward search and wrap-around.
  EXPECT_EQ(FindPatternInBuffer(buf.data(), buf.size(), needle, 4, false, true),
            1u);
  EXPECT_EQ(FindPatternInBuffer(buf.data(), buf.size(), needle, 0, false, true),
            5u);

  const std::string text = "abc ZELDA def zelda ghi";
  const auto* bytes = reinterpret_cast<const uint8_t*>(text.data());
  EXPECT_EQ(FindAsciiInBuffer(bytes, text.size(), "zelda", 0,
                              /*case_sensitive=*/false, true, true),
            4u);
  EXPECT_EQ(FindAsciiInBuffer(bytes, text.size(), "zelda", 5,
                              /*case_sensitive=*/false, true, true),
            14u);
  EXPECT_EQ(FindAsciiInBuffer(bytes, text.size(), "zelda", 0,
                              /*case_sensitive=*/true, true, true),
            14u);
  EXPECT_EQ(FindAsciiInBuffer(bytes, text.size(), "", 0, false, true, true),
            std::nullopt);
}

TEST(MemoryEditorSearchTest,
     MemoryEditorSearchMovesCurrentAddressAndSetsStatus) {
  Rom rom;
  std::vector<uint8_t> data(0x4000, 0x00);
  data[0x0100] = 0xA9;
  data[0x0101] = 0x42;
  data[0x0102] = 0x8D;
  data[0x0500] = 0xA9;
  data[0x0501] = 0x42;
  data[0x0502] = 0x8D;
  constexpr const char kTag[] = "ORACLE_OF_SECRETS";
  std::memcpy(data.data() + 0x0900, kTag, std::strlen(kTag));
  ASSERT_TRUE(rom.LoadFromData(data).ok());

  MemoryEditor editor(&rom);
  EXPECT_TRUE(editor.CanFind());
  EXPECT_TRUE(editor.Find().ok());

  // First hex match at 0x0100.
  auto first = editor.Search("A9 42 8D", /*ascii_mode=*/false,
                             /*forward=*/true);
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(*first, 0x0100u);
  EXPECT_EQ(editor.current_address(), 0x0100u);
  EXPECT_FALSE(editor.search_status_is_error());

  // Next hex match advances to 0x0500.
  auto second = editor.Search("A9 42 8D", /*ascii_mode=*/false,
                              /*forward=*/true);
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(*second, 0x0500u);
  EXPECT_EQ(editor.current_address(), 0x0500u);

  // Third hex match wraps back to 0x0100.
  auto wrapped = editor.Search("A9 42 8D", /*ascii_mode=*/false,
                               /*forward=*/true);
  ASSERT_TRUE(wrapped.has_value());
  EXPECT_EQ(*wrapped, 0x0100u);

  // Case-insensitive ASCII search finds embedded tag.
  auto ascii = editor.Search("oracle_of_secrets", /*ascii_mode=*/true,
                             /*forward=*/true, /*case_sensitive=*/false);
  ASSERT_TRUE(ascii.has_value());
  EXPECT_EQ(*ascii, 0x0900u);
  EXPECT_EQ(editor.current_address(), 0x0900u);
  EXPECT_FALSE(editor.search_status_is_error());

  // Invalid hex pattern reports an error status without moving address.
  auto invalid = editor.Search("ZZ", /*ascii_mode=*/false, /*forward=*/true);
  EXPECT_FALSE(invalid.has_value());
  EXPECT_TRUE(editor.search_status_is_error());
  EXPECT_EQ(editor.current_address(), 0x0900u);

  // Missing pattern reports not-found error status.
  auto missing = editor.Search("DE AD BE EF CA FE", /*ascii_mode=*/false,
                               /*forward=*/true);
  EXPECT_FALSE(missing.has_value());
  EXPECT_TRUE(editor.search_status_is_error());
}

}  // namespace
}  // namespace yaze::editor
