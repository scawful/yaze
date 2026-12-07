#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "app/editor/code/assembly_editor.h"
#include "core/project.h"
#include "testing.h"

#include "imgui/imgui.h"

namespace yaze::editor {
namespace {

struct ScopedDirCleanup {
  std::filesystem::path path;
  ~ScopedDirCleanup() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

struct ScopedImGuiContext {
  ImGuiContext* ctx = nullptr;
  ScopedImGuiContext() {
    ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }
  ~ScopedImGuiContext() {
    if (ctx) {
      ImGui::DestroyContext(ctx);
      ctx = nullptr;
    }
  }
};

std::filesystem::path MakeTempDir(const std::string& basename) {
  const auto nonce = static_cast<uint64_t>(
      std::chrono::high_resolution_clock::now().time_since_epoch().count());
  return std::filesystem::temp_directory_path() /
         (basename + "_" + std::to_string(nonce));
}

TEST(AssemblyEditorSymbolJumpTest,
     JumpToSymbolDefinitionOpensFileAndMovesCursor) {
  ScopedImGuiContext imgui;

  const std::filesystem::path code_dir = MakeTempDir("yaze_asm_jump");
  ScopedDirCleanup cleanup{code_dir};
  std::filesystem::create_directories(code_dir);

  const std::filesystem::path asm_file = code_dir / "main.asm";
  {
    std::ofstream out(asm_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "; test\n";
    out << "TestSymbol:\n";
    out << "  RTS\n";
    ASSERT_TRUE(out.good());
  }

  project::YazeProject project;
  project.code_folder = code_dir.string();
  project.filepath = (code_dir / "project.yaze").string();

  EditorDependencies deps;
  deps.project = &project;

  AssemblyEditor editor(nullptr);
  editor.SetDependencies(deps);

  auto status = editor.JumpToSymbolDefinition("TestSymbol");
  EXPECT_TRUE(status.ok()) << status;
  EXPECT_EQ(editor.active_file_path(), asm_file.string());
  EXPECT_EQ(editor.active_cursor_position().mLine, 1);
  EXPECT_EQ(editor.active_cursor_position().mColumn, 0);

  // Second jump should reuse cached location (no behavioral change).
  status = editor.JumpToSymbolDefinition("TestSymbol");
  EXPECT_TRUE(status.ok()) << status;
  EXPECT_EQ(editor.active_file_path(), asm_file.string());
  EXPECT_EQ(editor.active_cursor_position().mLine, 1);
  EXPECT_EQ(editor.active_cursor_position().mColumn, 0);
}

TEST(AssemblyEditorSymbolJumpTest,
     JumpToReferenceParsesFileLineAndMovesCursor) {
  ScopedImGuiContext imgui;

  const std::filesystem::path code_dir = MakeTempDir("yaze_asm_ref");
  ScopedDirCleanup cleanup{code_dir};
  std::filesystem::create_directories(code_dir);

  const std::filesystem::path asm_file = code_dir / "main.asm";
  {
    std::ofstream out(asm_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "; line 1\n";
    out << "; line 2\n";
    out << "SomeLabel:\n";
    out << "  RTS\n";
    ASSERT_TRUE(out.good());
  }

  project::YazeProject project;
  project.code_folder = code_dir.string();
  project.filepath = (code_dir / "project.yaze").string();

  EditorDependencies deps;
  deps.project = &project;

  AssemblyEditor editor(nullptr);
  editor.SetDependencies(deps);

  // Jump to the label line via file:line reference (1-based line numbers).
  auto status = editor.JumpToReference("main.asm:3");
  EXPECT_TRUE(status.ok()) << status;
  EXPECT_EQ(editor.active_file_path(), asm_file.string());
  EXPECT_EQ(editor.active_cursor_position().mLine, 2);
  EXPECT_EQ(editor.active_cursor_position().mColumn, 0);

  // Alternate format: file#Lline.
  status = editor.JumpToReference("main.asm#L4");
  EXPECT_TRUE(status.ok()) << status;
  EXPECT_EQ(editor.active_file_path(), asm_file.string());
  EXPECT_EQ(editor.active_cursor_position().mLine, 3);
  EXPECT_EQ(editor.active_cursor_position().mColumn, 0);
}

TEST(AssemblyEditorSymbolJumpTest,
     JumpToReferenceParsesFileSymbolAndMovesCursor) {
  ScopedImGuiContext imgui;

  const std::filesystem::path code_dir = MakeTempDir("yaze_asm_ref_sym");
  ScopedDirCleanup cleanup{code_dir};
  std::filesystem::create_directories(code_dir);

  const std::filesystem::path asm_file = code_dir / "main.asm";
  {
    std::ofstream out(asm_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "; line 1\n";
    out << "; line 2\n";
    out << "SomeLabel:\n";
    out << "  RTS\n";
    ASSERT_TRUE(out.good());
  }

  project::YazeProject project;
  project.code_folder = code_dir.string();
  project.filepath = (code_dir / "project.yaze").string();

  EditorDependencies deps;
  deps.project = &project;

  AssemblyEditor editor(nullptr);
  editor.SetDependencies(deps);

  // Jump via file:symbol.
  auto status = editor.JumpToReference("main.asm:SomeLabel");
  EXPECT_TRUE(status.ok()) << status;
  EXPECT_EQ(editor.active_file_path(), asm_file.string());
  EXPECT_EQ(editor.active_cursor_position().mLine, 2);
  EXPECT_EQ(editor.active_cursor_position().mColumn, 0);

  // Alternate format: file#symbol.
  status = editor.JumpToReference("main.asm#SomeLabel");
  EXPECT_TRUE(status.ok()) << status;
  EXPECT_EQ(editor.active_file_path(), asm_file.string());
  EXPECT_EQ(editor.active_cursor_position().mLine, 2);
  EXPECT_EQ(editor.active_cursor_position().mColumn, 0);
}

TEST(AssemblyEditorSymbolJumpTest,
     JumpToSymbolDefinitionReturnsNotFoundForUnknown) {
  ScopedImGuiContext imgui;

  const std::filesystem::path code_dir = MakeTempDir("yaze_asm_jump_nf");
  ScopedDirCleanup cleanup{code_dir};
  std::filesystem::create_directories(code_dir);

  const std::filesystem::path asm_file = code_dir / "main.asm";
  {
    std::ofstream out(asm_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "OtherLabel:\n";
    out << "  RTS\n";
    ASSERT_TRUE(out.good());
  }

  project::YazeProject project;
  project.code_folder = code_dir.string();
  project.filepath = (code_dir / "project.yaze").string();

  EditorDependencies deps;
  deps.project = &project;

  AssemblyEditor editor(nullptr);
  editor.SetDependencies(deps);

  auto status = editor.JumpToSymbolDefinition("MissingLabel");
  EXPECT_EQ(status.code(), absl::StatusCode::kNotFound) << status;

  // Repeating should still return NotFound (and should hit negative cache).
  status = editor.JumpToSymbolDefinition("MissingLabel");
  EXPECT_EQ(status.code(), absl::StatusCode::kNotFound) << status;
}

TEST(AssemblyEditorSymbolJumpTest,
     FindMatchesInLinesSupportsCaseInsensitiveAndCaseSensitiveSearch) {
  const std::vector<std::string> lines = {
      "; Load link state",
      "LDA #$01 ; lda again",
      "STA $7E0010",
  };

  EXPECT_TRUE(FindMatchesInLines(lines, "", false).empty());

  const auto insensitive = FindMatchesInLines(lines, "lda", false);
  ASSERT_EQ(insensitive.size(), 2u);
  EXPECT_EQ(insensitive[0].line, 1);
  EXPECT_EQ(insensitive[0].column, 0);
  EXPECT_EQ(insensitive[0].length, 3);
  EXPECT_EQ(insensitive[1].line, 1);
  EXPECT_EQ(insensitive[1].column, 11);
  EXPECT_EQ(insensitive[1].length, 3);

  const auto sensitive = FindMatchesInLines(lines, "LDA", true);
  ASSERT_EQ(sensitive.size(), 1u);
  EXPECT_EQ(sensitive[0].line, 1);
  EXPECT_EQ(sensitive[0].column, 0);
}

TEST(AssemblyEditorSymbolJumpTest,
     UnsavedBufferTracksDirtyStateAndGuardsTabClose) {
  ScopedImGuiContext imgui;

  const std::filesystem::path code_dir = MakeTempDir("yaze_asm_dirty_guard");
  ScopedDirCleanup cleanup{code_dir};
  std::filesystem::create_directories(code_dir);

  const std::filesystem::path first_file = code_dir / "first.asm";
  const std::filesystem::path second_file = code_dir / "second.asm";
  {
    std::ofstream out(first_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "Start:\n  RTS\n";
    ASSERT_TRUE(out.good());
  }
  {
    std::ofstream out(second_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "Helper:\n  RTL\n";
    ASSERT_TRUE(out.good());
  }

  AssemblyEditor editor(nullptr);
  editor.ChangeActiveFile(first_file.string());
  const int first_id = editor.active_file_id();
  ASSERT_GE(first_id, 0);
  EXPECT_EQ(editor.open_tab_count(), 1u);
  EXPECT_FALSE(editor.IsFileDirty(first_id));
  EXPECT_FALSE(editor.IsActiveFileDirty());
  EXPECT_FALSE(editor.HasUnsavedFiles());

  // Open a clean second tab and verify closing a clean tab closes immediately.
  editor.ChangeActiveFile(second_file.string());
  const int second_id = editor.active_file_id();
  EXPECT_EQ(editor.open_tab_count(), 2u);
  editor.RequestCloseTab(second_id);
  EXPECT_EQ(editor.pending_close_file_id(), -1);
  EXPECT_EQ(editor.open_tab_count(), 1u);
  EXPECT_EQ(editor.active_file_id(), first_id);

  // Edit active buffer -> dirty flag activates and tab close is deferred.
  editor.SetActiveBufferTextForTest("Start:\n  NOP\n  RTS\n");
  EXPECT_TRUE(editor.IsFileDirty(first_id));
  EXPECT_TRUE(editor.IsActiveFileDirty());
  EXPECT_TRUE(editor.HasUnsavedFiles());

  editor.RequestCloseTab(first_id);
  EXPECT_EQ(editor.pending_close_file_id(), first_id);
  EXPECT_EQ(editor.open_tab_count(), 1u);

  // Canceling keeps the tab open and dirty.
  editor.CancelCloseTab();
  EXPECT_EQ(editor.pending_close_file_id(), -1);
  EXPECT_EQ(editor.open_tab_count(), 1u);
  EXPECT_TRUE(editor.IsFileDirty(first_id));

  // Confirming with Save & Close persists edits to disk and closes the tab.
  editor.RequestCloseTab(first_id);
  EXPECT_TRUE(editor.ConfirmCloseTab(/*save_before_close=*/true));
  EXPECT_EQ(editor.open_tab_count(), 0u);
  EXPECT_FALSE(editor.HasUnsavedFiles());

  std::ifstream verify_saved(first_file, std::ios::binary);
  std::string disk_text((std::istreambuf_iterator<char>(verify_saved)),
                        std::istreambuf_iterator<char>());
  EXPECT_NE(disk_text.find("NOP"), std::string::npos);

  // Reopen, edit again, and verify Discard closes without modifying disk.
  editor.ChangeActiveFile(first_file.string());
  const int reopened_id = editor.active_file_id();
  editor.SetActiveBufferTextForTest("DISCARD_ME:\n  BRK\n");
  EXPECT_TRUE(editor.IsFileDirty(reopened_id));
  editor.RequestCloseTab(reopened_id);
  EXPECT_TRUE(editor.ConfirmCloseTab(/*save_before_close=*/false));
  EXPECT_EQ(editor.open_tab_count(), 0u);

  std::ifstream verify_discarded(first_file, std::ios::binary);
  std::string disk_after_discard(
      (std::istreambuf_iterator<char>(verify_discarded)),
      std::istreambuf_iterator<char>());
  EXPECT_EQ(disk_after_discard.find("DISCARD_ME"), std::string::npos);
  EXPECT_NE(disk_after_discard.find("NOP"), std::string::npos);
}

TEST(AssemblyEditorSymbolJumpTest,
     FindInActiveBufferNavigatesNextAndPrevWithWrapAround) {
  ScopedImGuiContext imgui;

  const std::filesystem::path code_dir = MakeTempDir("yaze_asm_find");
  ScopedDirCleanup cleanup{code_dir};
  std::filesystem::create_directories(code_dir);

  const std::filesystem::path asm_file = code_dir / "find.asm";
  {
    std::ofstream out(asm_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.is_open());
    out << "HookA:\n";
    out << "  JSL Target ; first\n";
    out << "HookB:\n";
    out << "  jsl target ; second\n";
    out << "  RTS\n";
    ASSERT_TRUE(out.good());
  }

  AssemblyEditor editor(nullptr);
  EXPECT_TRUE(editor.CanFind());
  editor.ChangeActiveFile(asm_file.string());

  EXPECT_TRUE(editor.Find().ok());
  EXPECT_TRUE(editor.is_find_bar_open());

  EXPECT_EQ(editor.FindInActiveBuffer("target", /*case_sensitive=*/false), 2u);
  EXPECT_EQ(editor.current_find_match_index(), 0);
  EXPECT_EQ(editor.active_cursor_position().mLine, 1);

  EXPECT_TRUE(editor.JumpToNextFindMatch());
  EXPECT_EQ(editor.current_find_match_index(), 1);
  EXPECT_EQ(editor.active_cursor_position().mLine, 3);

  // Wrap forward back to match 0.
  EXPECT_TRUE(editor.JumpToNextFindMatch());
  EXPECT_EQ(editor.current_find_match_index(), 0);
  EXPECT_EQ(editor.active_cursor_position().mLine, 1);

  // Wrap backward to last match.
  EXPECT_TRUE(editor.JumpToPrevFindMatch());
  EXPECT_EQ(editor.current_find_match_index(), 1);
  EXPECT_EQ(editor.active_cursor_position().mLine, 3);

  // Case-sensitive search narrows to the capitalized occurrence only.
  EXPECT_EQ(editor.FindInActiveBuffer("Target", /*case_sensitive=*/true), 1u);
  EXPECT_EQ(editor.current_find_match_index(), 0);
  EXPECT_EQ(editor.active_cursor_position().mLine, 1);

  // Missing query clears matches cleanly.
  EXPECT_EQ(editor.FindInActiveBuffer("DoesNotExist", false), 0u);
  EXPECT_EQ(editor.current_find_match_index(), -1);
  EXPECT_FALSE(editor.JumpToNextFindMatch());
}

}  // namespace
}  // namespace yaze::editor
