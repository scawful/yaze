#include <gtest/gtest.h>

#include "app/editor/code/memory_editor.h"
#include "app/gui/imgui_memory_editor.h"

namespace yaze::editor {
namespace {

TEST(MemoryEditorCompareTest, CancelledDialogPathIsIgnored) {
  MemoryEditor editor;
  EXPECT_FALSE(editor.LoadComparisonRom(""));
  EXPECT_FALSE(editor.show_compare_rom());
}

TEST(MemoryEditorCompareTest, UnreadablePathKeepsViewHidden) {
  MemoryEditor editor;
  EXPECT_FALSE(editor.LoadComparisonRom(
      "/nonexistent/yaze-memory-editor-compare-test/missing.sfc"));
  EXPECT_FALSE(editor.show_compare_rom());
}

TEST(MemoryEditorWidgetTest, ComparisonDataStartsNull) {
  // Uninitialized ComparisonData caused Hex Editor SIGSEGV on DrawContents.
  gui::MemoryEditorWidget widget;
  EXPECT_EQ(widget.ComparisonData, nullptr);
  EXPECT_EQ(widget.ReadFn, nullptr);
  EXPECT_EQ(widget.WriteFn, nullptr);
  EXPECT_EQ(widget.HighlightFn, nullptr);
}

}  // namespace
}  // namespace yaze::editor
