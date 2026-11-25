#ifndef YAZE_APP_EDITOR_GRAPHICS_UI_IMAGE_IMPORT_IMAGE_IMPORT_VIEW_H
#define YAZE_APP_EDITOR_GRAPHICS_UI_IMAGE_IMPORT_IMAGE_IMPORT_VIEW_H

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/graphics/art_stamp_slicer.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/sheet_image_import.h"

namespace yaze::project {
struct YazeProject;
}

namespace yaze::editor {

class GraphicsScratchView;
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

  void LoadFromFile(const std::string& path);
  void LoadFromPngImage(util::PngImage png, const std::string& source,
                        int target_bpp = 3);

  void SetUseAsDonorCallback(
      std::function<void(const ImportedSheetImage&)> callback) {
    use_as_donor_ = std::move(callback);
  }
  void SetProjectProvider(
      std::function<const project::YazeProject*()> provider) {
    project_provider_ = std::move(provider);
  }
  void SetScratchView(GraphicsScratchView* scratch_view) {
    scratch_view_ = scratch_view;
  }

 private:
  void Load(absl::StatusOr<std::vector<uint8_t>> png_bytes,
            const std::string& source);
  void Prepare();
  void DrawImage();
  void DrawSaveButtons();
  void DrawStampSlicerModal();
  void DrawWriteIntoSheet();
  void DrawPaletteImport();
  std::string RefreshActiveTargetPalette();
  void SetStatus(std::string message, bool is_error);

  GraphicsEditorState* state_ = nullptr;
  UndoManager* undo_manager_ = nullptr;
  GraphicsScratchView* scratch_view_ = nullptr;

  std::function<void(const ImportedSheetImage&)> use_as_donor_;
  std::function<const project::YazeProject*()> project_provider_;
  SheetImageColorMode mode_ = SheetImageColorMode::kAutomatic;
  SheetImageReduceOptions reduce_options_;
  std::vector<uint16_t> last_prepared_target_palette_;
  std::string active_palette_label_;
  bool picking_color_key_ = false;
  int write_dst_tile_x_ = 0;
  int write_dst_tile_y_ = 0;
  int write_src_x_ = 0;
  int write_src_y_ = 0;
  int write_crop_w_ = 0;
  int write_crop_h_ = 0;
  bool write_skip_transparent_ = false;
  bool write_snap_tile8_ = true;
  bool open_slicer_modal_ = false;
  ArtStampSliceOptions slicer_options_;
  int slicer_export_mode_ = 0;  // 0 = Overworld V2 pack, 1 = Dungeon 0x6E
  std::string slicer_output_dir_;
  std::string slicer_object_bin_path_;
  std::string slicer_sheet_bin_path_;
  std::string slicer_status_;
  bool slicer_status_is_error_ = false;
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
