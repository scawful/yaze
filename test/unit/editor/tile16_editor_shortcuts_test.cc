#include "app/editor/overworld/tile16/tile16_editor_shortcuts.h"

#include "app/editor/overworld/ui/tiles/tile16_selector_toolbar.h"
#include "gtest/gtest.h"

namespace yaze::editor {
namespace {

TEST(Tile16EditorShortcutsTest, PlainDigitsOneThroughFourFocusQuadrants) {
  for (int i = 0; i < 4; ++i) {
    const auto shortcut = ResolveTile16NumericShortcut(
        /*ctrl_held=*/false, /*number_index=*/i);
    ASSERT_TRUE(shortcut.quadrant_focus.has_value());
    EXPECT_EQ(*shortcut.quadrant_focus, i);
    EXPECT_FALSE(shortcut.palette_id.has_value());
  }
}

TEST(Tile16EditorShortcutsTest, PlainDigitsFiveThroughEightDoNotMutateState) {
  for (int i = 4; i < 8; ++i) {
    const auto shortcut = ResolveTile16NumericShortcut(
        /*ctrl_held=*/false, /*number_index=*/i);
    EXPECT_FALSE(shortcut.quadrant_focus.has_value());
    EXPECT_FALSE(shortcut.palette_id.has_value());
  }
}

TEST(Tile16EditorShortcutsTest, CtrlDigitsMapToPaletteRowsOneThroughEight) {
  for (int i = 0; i < 8; ++i) {
    const auto shortcut = ResolveTile16NumericShortcut(
        /*ctrl_held=*/true, /*number_index=*/i);
    EXPECT_FALSE(shortcut.quadrant_focus.has_value());
    ASSERT_TRUE(shortcut.palette_id.has_value());
    EXPECT_EQ(*shortcut.palette_id, static_cast<uint8_t>(i));
  }
}

TEST(Tile16EditorShortcutsTest, InvalidDigitsAreIgnored) {
  auto negative = ResolveTile16NumericShortcut(
      /*ctrl_held=*/false, /*number_index=*/-1);
  EXPECT_FALSE(negative.quadrant_focus.has_value());
  EXPECT_FALSE(negative.palette_id.has_value());

  auto oversized = ResolveTile16NumericShortcut(
      /*ctrl_held=*/true, /*number_index=*/8);
  EXPECT_FALSE(oversized.quadrant_focus.has_value());
  EXPECT_FALSE(oversized.palette_id.has_value());
}

TEST(Tile16EditorShortcutsTest,
     ShortcutGateBlocksWhenTextInputActivePopupOpenOrUnfocused) {
  Tile16ShortcutGateInput base;
  base.window_focused = true;
  EXPECT_TRUE(ShouldHandleTile16EditorShortcuts(base));

  {
    auto input = base;
    input.window_focused = false;
    EXPECT_FALSE(ShouldHandleTile16EditorShortcuts(input));
  }
  {
    auto input = base;
    input.any_item_active = true;
    EXPECT_FALSE(ShouldHandleTile16EditorShortcuts(input));
  }
  {
    auto input = base;
    input.want_text_input = true;
    EXPECT_FALSE(ShouldHandleTile16EditorShortcuts(input));
  }
  {
    auto input = base;
    input.any_popup_open = true;
    EXPECT_FALSE(ShouldHandleTile16EditorShortcuts(input));
  }
}

TEST(Tile16EditorShortcutsTest, BareKeysRejectCtrlAltAndSuperModifiers) {
  EXPECT_TRUE(CanFireBareTile16Key(false, false, false));
  EXPECT_FALSE(CanFireBareTile16Key(true, false, false));
  EXPECT_FALSE(CanFireBareTile16Key(false, true, false));
  EXPECT_FALSE(CanFireBareTile16Key(false, false, true));
}

TEST(Tile16EditorShortcutsTest,
     SelectorCloneShortcutRespectsFocusTextInputAltAndPopups) {
  EXPECT_TRUE(ShouldTriggerTile16CloneShortcut(
      /*window_focused=*/true, /*primary_held=*/true, /*shift_held=*/true,
      /*alt_held=*/false, /*want_text_input=*/false, /*any_popup_open=*/false,
      /*key_d_pressed=*/true));

  EXPECT_FALSE(ShouldTriggerTile16CloneShortcut(
      /*window_focused=*/false, true, true, false, false, false, true));
  EXPECT_FALSE(ShouldTriggerTile16CloneShortcut(
      true, /*primary_held=*/false, true, false, false, false, true));
  EXPECT_FALSE(ShouldTriggerTile16CloneShortcut(
      true, true, /*shift_held=*/false, false, false, false, true));
  EXPECT_FALSE(ShouldTriggerTile16CloneShortcut(
      true, true, true, /*alt_held=*/true, false, false, true));
  EXPECT_FALSE(ShouldTriggerTile16CloneShortcut(
      true, true, true, false, /*want_text_input=*/true, false, true));
  EXPECT_FALSE(ShouldTriggerTile16CloneShortcut(true, true, true, false, false,
                                                /*any_popup_open=*/true, true));
  EXPECT_FALSE(ShouldTriggerTile16CloneShortcut(
      true, true, true, false, false, false, /*key_d_pressed=*/false));
}

}  // namespace
}  // namespace yaze::editor
