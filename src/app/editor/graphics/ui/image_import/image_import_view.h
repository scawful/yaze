#ifndef YAZE_APP_EDITOR_GRAPHICS_UI_IMAGE_IMPORT_IMAGE_IMPORT_VIEW_H
#define YAZE_APP_EDITOR_GRAPHICS_UI_IMAGE_IMPORT_IMAGE_IMPORT_VIEW_H

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/sheet_image_import.h"

namespace yaze::editor {

class UndoManager;

/**
 * @brief Import view hosted by the existing graphics Image Import WindowContent.
 * Imports exact indexed sheets or converts ordinary artwork to SNES colors.
 *
 * The imported art can be saved as 2bpp/3bpp/4bpp tiles or an indexed PNG, or
 * written into the current 3bpp sheet as one undoable step. Its colors are
 * written into the sheet's preview palette only when asked, after a
 * confirmation that lists each changed slot.
 */
class ImageImportView {
 public:
  ImageImportView(GraphicsEditorState* state, UndoManager* undo_manager)
      : state_(state), undo_manager_(undo_manager) {}

  absl::Status Update();

  void LoadPastedPng(const std::vector<uint8_t>& bytes, int target_bpp) {
    mode_ = SheetImageColorMode::kAutomatic;
    bpp_ = (target_bpp >= 2 && target_bpp <= 4) ? target_bpp : 3;
    Load(bytes, "clipboard");
  }

  void SetUseAsDonorCallback(
      std::function<void(const ImportedSheetImage&)> callback) {
    use_as_donor_ = std::move(callback);
  }

 private:
  void Load(absl::StatusOr<std::vector<uint8_t>> png_bytes,
            const std::string& source);
  void Prepare();
  void DrawImage();
  void DrawSaveButtons();
  void DrawWriteIntoSheet();
  void DrawPaletteImport();
  void SetStatus(std::string message, bool is_error);

  GraphicsEditorState* state_ = nullptr;
  UndoManager* undo_manager_ = nullptr;

  std::function<void(const ImportedSheetImage&)> use_as_donor_;
  SheetImageColorMode mode_ = SheetImageColorMode::kAutomatic;
  int bpp_ = 3;
  int picked_x_ = -1;
  int picked_y_ = -1;
  std::string path_;
  std::optional<util::PngImage> original_;
  std::optional<ImportedSheetImage> image_;
  std::string source_;
  std::string status_;
  bool status_is_error_ = false;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_UI_IMAGE_IMPORT_IMAGE_IMPORT_VIEW_H
