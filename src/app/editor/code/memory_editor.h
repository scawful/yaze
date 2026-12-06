#ifndef YAZE_APP_EDITOR_CODE_MEMORY_EDITOR_H
#define YAZE_APP_EDITOR_CODE_MEMORY_EDITOR_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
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

// Pure Hex Editor search helpers (unit-tested directly without ImGui).
absl::StatusOr<std::vector<uint8_t>> ParseHexBytePattern(
    std::string_view query);
std::optional<size_t> FindPatternInBuffer(const uint8_t* data, size_t size,
                                          const std::vector<uint8_t>& needle,
                                          size_t start_offset,
                                          bool forward = true,
                                          bool wrap = true);
std::optional<size_t> FindAsciiInBuffer(const uint8_t* data, size_t size,
                                        std::string_view needle,
                                        size_t start_offset,
                                        bool case_sensitive = true,
                                        bool forward = true, bool wrap = true);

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
  absl::Status Find() override;
  bool CanFind() const override { return true; }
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
  const std::string& compare_status() const { return compare_status_; }
  bool compare_status_is_error() const { return compare_status_is_error_; }

  // Byte / ASCII search API (drives the Search modal and testable directly).
  std::optional<size_t> Search(std::string_view query, bool ascii_mode,
                               bool forward = true,
                               bool case_sensitive = false);
  uint32_t current_address() const { return current_address_; }
  const std::string& search_status() const { return search_status_; }
  bool search_status_is_error() const { return search_status_is_error_; }

 private:
  void DrawToolbar();
  void DrawJumpToAddressPopup();
  void DrawSearchPopup();
  void DrawBookmarksPopup();

  Rom* rom_;
  gui::MemoryEditorWidget memory_widget_;
  gui::MemoryEditorWidget comparison_widget_;
  bool show_compare_rom_ = false;
  Rom comparison_rom_;
  std::string compare_status_;
  bool compare_status_is_error_ = false;

  // Toolbar & popup state
  char jump_address_[16] = "0x000000";
  std::string jump_error_;
  uint32_t current_address_ = 0;
  int convert_address_ = 0;

  // Search state
  bool open_search_popup_ = false;
  bool search_ascii_mode_ = false;
  bool search_case_sensitive_ = false;
  char search_query_[128] = {};
  std::string last_search_query_;
  bool last_search_was_ascii_ = false;
  std::optional<size_t> last_search_match_;
  size_t last_search_length_ = 0;
  std::string search_status_;
  bool search_status_is_error_ = false;
  bool confirm_clear_bookmarks_ = false;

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
