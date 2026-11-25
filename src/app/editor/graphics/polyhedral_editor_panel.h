#ifndef YAZE_APP_EDITOR_GRAPHICS_POLYHEDRAL_EDITOR_PANEL_H_
#define YAZE_APP_EDITOR_GRAPHICS_POLYHEDRAL_EDITOR_PANEL_H_

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"
#include "rom/rom.h"

namespace yaze {
namespace editor {

struct PolyVertex {
  int x = 0;
  int y = 0;
  int z = 0;
};

struct PolyFace {
  uint8_t shade = 0;
  std::vector<uint8_t> vertex_indices;
};

struct PolyShape {
  std::string name;
  uint8_t vertex_count = 0;
  uint8_t face_count = 0;
  uint16_t vertex_ptr = 0;
  uint16_t face_ptr = 0;
  std::vector<PolyVertex> vertices;
  std::vector<PolyFace> faces;
};

class PolyhedralEditorPanel : public WindowContent {
 public:
  explicit PolyhedralEditorPanel(Rom* rom = nullptr) : rom_(rom) {}

  // ==========================================================================
  // WindowContent Identity
  // ==========================================================================

  std::string GetId() const override { return "graphics.polyhedral"; }
  std::string GetDisplayName() const override { return "Polyhedral Editor"; }
  std::string GetIcon() const override { return ICON_MD_VIEW_IN_AR; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  int GetPriority() const override { return 50; }

  // ==========================================================================
  // WindowContent Lifecycle
  // ==========================================================================

  void SetRom(Rom* rom) {
    rom_ = rom;
    data_loaded_ = false;
    dirty_ = false;
    shapes_.clear();
    selected_shape_ = 0;
    selected_vertex_ = 0;
  }

  bool dirty() const { return dirty_; }
  void SetDirty(bool dirty) { dirty_ = dirty; }
  absl::Status Save() { return dirty_ ? SaveShapes() : absl::OkStatus(); }

  absl::Status Load();

  /**
   * @brief Draw the polyhedral editor UI (WindowContent interface)
   */
  void Draw(bool* p_open) override;

  /**
   * @brief Legacy Update method for backward compatibility
   */
  absl::Status Update();

 private:
  enum class PlotPlane { kXY, kXZ, kYZ };

  absl::Status LoadShapes();
  absl::Status SaveShapes();
  absl::Status WriteShape(const PolyShape& shape);
  void DrawShapeEditor(PolyShape& shape);
  void DrawVertexList(PolyShape& shape);
  void DrawFaceList(PolyShape& shape);
  void DrawPlot(const char* label, PlotPlane plane, PolyShape& shape);
  void DrawPreview(PolyShape& shape);

  uint32_t TablePc() const;

  Rom* rom_ = nullptr;
  bool data_loaded_ = false;
  bool dirty_ = false;
  int selected_shape_ = 0;
  int selected_vertex_ = 0;
  float preview_rot_x_ = 0.35f;
  float preview_rot_y_ = -0.4f;
  float preview_rot_z_ = 0.0f;
  float preview_zoom_ = 1.0f;

  std::vector<PolyShape> shapes_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_GRAPHICS_POLYHEDRAL_EDITOR_PANEL_H_
