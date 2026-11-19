#ifndef YAZE_APP_EDITOR_CODE_MEMORY_EDITOR_H
#define YAZE_APP_EDITOR_CODE_MEMORY_EDITOR_H

#include "absl/container/flat_hash_map.h"
#include "app/editor/editor.h"
#include "app/gui/core/input.h"
#include "app/gui/imgui_memory_editor.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/file_util.h"
#include "util/macro.h"

namespace yaze {
namespace editor {

using ImGui::SameLine;
using ImGui::Text;

class MemoryEditor : public Editor {
 public:
  explicit MemoryEditor(Rom* rom = nullptr) : rom_(rom) {
    type_ = EditorType::kHex;
  }

  void SetDependencies(const EditorDependencies& deps) override {
    Editor::SetDependencies(deps);
    rom_ = deps.rom;
  }

  void Initialize() override {}
  absl::Status Load() override { return absl::OkStatus(); }
  absl::Status Save() override { return absl::OkStatus(); }
  absl::Status Update() override;

  absl::Status Undo() override { return absl::OkStatus(); }
  absl::Status Redo() override { return absl::OkStatus(); }
  absl::Status Cut() override { return absl::OkStatus(); }
  absl::Status Copy() override { return absl::OkStatus(); }
  absl::Status Paste() override { return absl::OkStatus(); }
  absl::Status Find() override { return absl::OkStatus(); }
  // Edit-menu actions are no-ops for this editor.
  bool CanUndo() const override { return false; }
  bool CanRedo() const override { return false; }
  bool CanCut() const override { return false; }
  bool CanCopy() const override { return false; }
  bool CanPaste() const override { return false; }

  // Set the ROM pointer
  void SetRom(Rom* rom) { rom_ = rom; }

  // Get the ROM pointer
  Rom* rom() const { return rom_; }

  // Loads the comparison ROM and shows it. Returns false and leaves the view
  // hidden when `path` is empty (a cancelled file dialog) or fails to load.
  bool LoadComparisonRom(const std::string& path);
  bool show_compare_rom() const { return show_compare_rom_; }

 private:
  void DrawToolbar();
  void DrawJumpToAddressPopup();
  void DrawBookmarksPopup();

  Rom* rom_;
  gui::MemoryEditorWidget memory_widget_;
  gui::MemoryEditorWidget comparison_widget_;
  bool show_compare_rom_ = false;
  Rom comparison_rom_;

  // Toolbar state
  char jump_address_[16] = "0x000000";
  uint32_t current_address_ = 0;
  int convert_address_ = 0;

  struct Bookmark {
    uint32_t address;
    std::string name;
    std::string description;
  };
  std::vector<Bookmark> bookmarks_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_CODE_MEMORY_EDITOR_H
