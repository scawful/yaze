#include "app/editor/graphics/polyhedral_editor_panel.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/plots/implot_support.h"
#include "imgui/imgui.h"
#include "implot.h"
#include "rom/snes.h"
#include "util/macro.h"

namespace yaze {
namespace editor {

namespace {

constexpr uint32_t kPolyTableSnes = 0x09FF8C;
constexpr uint32_t kPolyEntrySize = 6;
constexpr uint32_t kPolyRegionSize = 0x74;  // 116 bytes, $09:FF8C-$09:FFFF
constexpr uint8_t kPolyBank = 0x09;

constexpr ImVec4 kVertexColor(0.3f, 0.8f, 1.0f, 1.0f);
constexpr ImVec4 kSelectedVertexColor(1.0f, 0.75f, 0.2f, 1.0f);

template <typename T>
T Clamp(T value, T min_v, T max_v) {
  return std::max(min_v, std::min(max_v, value));
}

std::string ShapeNameForIndex(int index) {
  switch (index) {
    case 0:
      return "Crystal";
    case 1:
      return "Triforce";
    default:
      return absl::StrFormat("Shape %d", index);
  }
}

uint32_t ToPc(uint16_t bank_offset) {
  return SnesToPc((kPolyBank << 16) | bank_offset);
}

}  // namespace

uint32_t PolyhedralEditorPanel::TablePc() const {
  return SnesToPc(kPolyTableSnes);
}

absl::Status PolyhedralEditorPanel::Load() {
  RETURN_IF_ERROR(LoadShapes());
  dirty_ = false;
  return absl::OkStatus();
}

absl::Status PolyhedralEditorPanel::LoadShapes() {
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }

  // Read the whole 3D object region to keep parsing bounds explicit.
  ASSIGN_OR_RETURN(auto region,
                   rom_->ReadByteVector(TablePc(), kPolyRegionSize));

  shapes_.clear();

  // Two entries live in the table (crystal, triforce). Stop if we run out of
  // room rather than reading garbage.
  for (int i = 0; i < 2; ++i) {
    size_t base = i * kPolyEntrySize;
    if (base + kPolyEntrySize > region.size()) {
      break;
    }

    PolyShape shape;
    shape.name = ShapeNameForIndex(i);
    shape.vertex_count = region[base];
    shape.face_count = region[base + 1];
    shape.vertex_ptr =
        static_cast<uint16_t>(region[base + 2] | (region[base + 3] << 8));
    shape.face_ptr =
        static_cast<uint16_t>(region[base + 4] | (region[base + 5] << 8));

    // Vertices (signed bytes, XYZ triples)
    const uint32_t vertex_pc = ToPc(shape.vertex_ptr);
    const size_t vertex_bytes = static_cast<size_t>(shape.vertex_count) * 3;
    ASSIGN_OR_RETURN(auto vertex_blob,
                     rom_->ReadByteVector(vertex_pc, vertex_bytes));

    shape.vertices.reserve(shape.vertex_count);
    for (size_t idx = 0; idx + 2 < vertex_blob.size(); idx += 3) {
      PolyVertex v;
      v.x = static_cast<int8_t>(vertex_blob[idx]);
      v.y = static_cast<int8_t>(vertex_blob[idx + 1]);
      v.z = static_cast<int8_t>(vertex_blob[idx + 2]);
      shape.vertices.push_back(v);
    }

    // Faces (count byte, indices[count], shade byte)
    uint32_t face_pc = ToPc(shape.face_ptr);
    shape.faces.reserve(shape.face_count);
    for (int f = 0; f < shape.face_count; ++f) {
      ASSIGN_OR_RETURN(auto count_byte, rom_->ReadByte(face_pc++));
      PolyFace face;
      face.vertex_indices.reserve(count_byte);

      for (int j = 0; j < count_byte; ++j) {
        ASSIGN_OR_RETURN(auto idx_byte, rom_->ReadByte(face_pc++));
        face.vertex_indices.push_back(idx_byte);
      }

      ASSIGN_OR_RETURN(auto shade_byte, rom_->ReadByte(face_pc++));
      face.shade = shade_byte;
      shape.faces.push_back(std::move(face));
    }

    shapes_.push_back(std::move(shape));
  }

  selected_shape_ = 0;
  selected_vertex_ = 0;
  data_loaded_ = true;
  return absl::OkStatus();
}

absl::Status PolyhedralEditorPanel::SaveShapes() {
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  for (auto& shape : shapes_) {
    shape.vertex_count = static_cast<uint8_t>(shape.vertices.size());
    shape.face_count = static_cast<uint8_t>(shape.faces.size());
    RETURN_IF_ERROR(WriteShape(shape));
  }
  dirty_ = false;
  return absl::OkStatus();
}

absl::Status PolyhedralEditorPanel::WriteShape(const PolyShape& shape) {
  // Vertices
  std::vector<uint8_t> vertex_blob;
  vertex_blob.reserve(shape.vertices.size() * 3);
  for (const auto& v : shape.vertices) {
    vertex_blob.push_back(static_cast<uint8_t>(static_cast<int8_t>(v.x)));
    vertex_blob.push_back(static_cast<uint8_t>(static_cast<int8_t>(v.y)));
    vertex_blob.push_back(static_cast<uint8_t>(static_cast<int8_t>(v.z)));
  }

  RETURN_IF_ERROR(
      rom_->WriteVector(ToPc(shape.vertex_ptr), std::move(vertex_blob)));

  // Faces
  std::vector<uint8_t> face_blob;
  for (const auto& face : shape.faces) {
    face_blob.push_back(static_cast<uint8_t>(face.vertex_indices.size()));
    for (auto idx : face.vertex_indices) {
      face_blob.push_back(idx);
    }
    face_blob.push_back(face.shade);
  }

  return rom_->WriteVector(ToPc(shape.face_ptr), std::move(face_blob));
}

void PolyhedralEditorPanel::Draw(bool* p_open) {
  // WindowContent interface - delegate to existing Update() logic
  if (!rom_ || !rom_->is_loaded()) {
    ImGui::TextUnformatted(tr("Load a ROM to edit 3D objects."));
    return;
  }

  if (!data_loaded_) {
    auto status = LoadShapes();
    if (!status.ok()) {
      ImGui::TextColored(gui::GetErrorColor(), tr("Failed to load shapes: %s"),
                         status.message().data());
      return;
    }
  }

  gui::plotting::EnsureImPlotContext();

  ImGui::Text(tr("ALTTP polyhedral data @ $09:%04X (PC $%05X), %u bytes"),
              static_cast<uint16_t>(kPolyTableSnes & 0xFFFF), TablePc(),
              kPolyRegionSize);
  ImGui::TextUnformatted(
      tr("Shapes: 0 = Crystal, 1 = Triforce (IDs used by POLYSHAPE)"));

  // Shape selector
  if (!shapes_.empty()) {
    ImGui::SetNextItemWidth(gui::LayoutHelpers::GetStandardInputWidth());
    if (ImGui::BeginCombo(tr("Shape"), shapes_[selected_shape_].name.c_str())) {
      for (size_t i = 0; i < shapes_.size(); ++i) {
        bool selected = static_cast<int>(i) == selected_shape_;
        if (ImGui::Selectable(shapes_[i].name.c_str(), selected)) {
          selected_shape_ = static_cast<int>(i);
          selected_vertex_ = 0;
        }
      }
      ImGui::EndCombo();
    }
  }

  if (ImGui::Button(ICON_MD_REFRESH " Reload from ROM")) {
    auto status = LoadShapes();
    if (!status.ok()) {
      ImGui::TextColored(gui::GetErrorColor(), tr("Reload failed: %s"),
                         status.message().data());
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope disabled_save(!dirty_);
    if (ImGui::Button(ICON_MD_SAVE " Save 3D objects")) {
      auto status = SaveShapes();
      if (!status.ok()) {
        ImGui::TextColored(gui::GetErrorColor(), tr("Save failed: %s"),
                           status.message().data());
      }
    }
  }

  if (shapes_.empty()) {
    ImGui::TextUnformatted(tr("No polyhedral shapes found."));
    return;
  }

  ImGui::Separator();
  DrawShapeEditor(shapes_[selected_shape_]);
}

absl::Status PolyhedralEditorPanel::Update() {
  if (!rom_ || !rom_->is_loaded()) {
    ImGui::TextUnformatted(tr("Load a ROM to edit 3D objects."));
    return absl::OkStatus();
  }

  if (!data_loaded_) {
    RETURN_IF_ERROR(LoadShapes());
  }

  gui::plotting::EnsureImPlotContext();

  ImGui::Text(tr("ALTTP polyhedral data @ $09:%04X (PC $%05X), %u bytes"),
              static_cast<uint16_t>(kPolyTableSnes & 0xFFFF), TablePc(),
              kPolyRegionSize);
  ImGui::TextUnformatted(
      tr("Shapes: 0 = Crystal, 1 = Triforce (IDs used by POLYSHAPE)"));

  // Shape selector
  if (!shapes_.empty()) {
    ImGui::SetNextItemWidth(gui::LayoutHelpers::GetStandardInputWidth());
    if (ImGui::BeginCombo(tr("Shape"), shapes_[selected_shape_].name.c_str())) {
      for (size_t i = 0; i < shapes_.size(); ++i) {
        bool selected = static_cast<int>(i) == selected_shape_;
        if (ImGui::Selectable(shapes_[i].name.c_str(), selected)) {
          selected_shape_ = static_cast<int>(i);
          selected_vertex_ = 0;
        }
      }
      ImGui::EndCombo();
    }
  }

  if (ImGui::Button(ICON_MD_REFRESH " Reload from ROM")) {
    RETURN_IF_ERROR(LoadShapes());
  }
  ImGui::SameLine();
  {
    gui::DisabledScope disabled_save(!dirty_);
    if (ImGui::Button(ICON_MD_SAVE " Save 3D objects")) {
      RETURN_IF_ERROR(SaveShapes());
    }
  }

  if (shapes_.empty()) {
    ImGui::TextUnformatted(tr("No polyhedral shapes found."));
    return absl::OkStatus();
  }

  ImGui::Separator();
  DrawShapeEditor(shapes_[selected_shape_]);
  return absl::OkStatus();
}

void PolyhedralEditorPanel::DrawShapeEditor(PolyShape& shape) {
  ImGui::Text(tr("Vertices: %u  Faces: %u"), shape.vertex_count,
              shape.face_count);
  ImGui::Text(tr("Vertex data @ $09:%04X (PC $%05X)"), shape.vertex_ptr,
              ToPc(shape.vertex_ptr));
  ImGui::Text(tr("Face data   @ $09:%04X (PC $%05X)"), shape.face_ptr,
              ToPc(shape.face_ptr));

  ImGui::Spacing();

  if (ImGui::BeginTable(
          "##poly_editor", 2,
          ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Data", ImGuiTableColumnFlags_WidthStretch, 0.45f);
    ImGui::TableSetupColumn("Plots", ImGuiTableColumnFlags_WidthStretch, 0.55f);

    ImGui::TableNextColumn();
    DrawVertexList(shape);
    ImGui::Spacing();
    DrawFaceList(shape);

    ImGui::TableNextColumn();
    DrawPlot("XY (X vs Y)", PlotPlane::kXY, shape);
    DrawPlot("XZ (X vs Z)", PlotPlane::kXZ, shape);
    ImGui::Spacing();
    DrawPreview(shape);
    ImGui::EndTable();
  }
}

void PolyhedralEditorPanel::DrawVertexList(PolyShape& shape) {
  if (shape.vertices.empty()) {
    ImGui::TextUnformatted(tr("No vertices"));
    return;
  }

  for (size_t i = 0; i < shape.vertices.size(); ++i) {
    gui::IdScope vertex_scope(static_cast<int>(i));
    const bool is_selected = static_cast<int>(i) == selected_vertex_;
    std::string label = absl::StrFormat("Vertex %zu", i);
    if (ImGui::Selectable(label.c_str(), is_selected)) {
      selected_vertex_ = static_cast<int>(i);
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(gui::LayoutHelpers::GetStandardInputWidth() * 1.2f);
    int coords[3] = {shape.vertices[i].x, shape.vertices[i].y,
                     shape.vertices[i].z};
    if (ImGui::InputInt3("##coords", coords)) {
      shape.vertices[i].x = Clamp(coords[0], -127, 127);
      shape.vertices[i].y = Clamp(coords[1], -127, 127);
      shape.vertices[i].z = Clamp(coords[2], -127, 127);
      dirty_ = true;
    }
  }
}

void PolyhedralEditorPanel::DrawFaceList(PolyShape& shape) {
  if (shape.faces.empty()) {
    ImGui::TextUnformatted(tr("No faces"));
    return;
  }

  ImGui::TextUnformatted(tr("Faces (vertex indices + shade)"));
  for (size_t i = 0; i < shape.faces.size(); ++i) {
    gui::IdScope face_scope(static_cast<int>(i));
    ImGui::Text(tr("Face %zu"), i);
    ImGui::SameLine();
    int shade = shape.faces[i].shade;
    ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth());
    if (ImGui::InputInt(tr("Shade##face"), &shade, 0, 0)) {
      shape.faces[i].shade = static_cast<uint8_t>(Clamp(shade, 0, 0xFF));
      dirty_ = true;
    }

    ImGui::SameLine();
    ImGui::TextUnformatted(tr("Vertices:"));
    const int max_idx = shape.vertices.empty()
                            ? 0
                            : static_cast<int>(shape.vertices.size() - 1);
    for (size_t v = 0; v < shape.faces[i].vertex_indices.size(); ++v) {
      ImGui::SameLine();
      int idx = shape.faces[i].vertex_indices[v];
      ImGui::SetNextItemWidth(gui::LayoutHelpers::GetCompactInputWidth() *
                              0.75f);
      if (ImGui::InputInt(absl::StrFormat("##v%zu", v).c_str(), &idx, 0, 0)) {
        idx = Clamp(idx, 0, max_idx);
        shape.faces[i].vertex_indices[v] = static_cast<uint8_t>(idx);
        dirty_ = true;
      }
    }
  }
}

void PolyhedralEditorPanel::DrawPlot(const char* label, PlotPlane plane,
                                     PolyShape& shape) {
  if (shape.vertices.empty()) {
    return;
  }

  ImVec2 plot_size = ImVec2(-1, 220);
  ImPlotFlags flags = ImPlotFlags_NoLegend | ImPlotFlags_Equal;
  if (ImPlot::BeginPlot(label, plot_size, flags)) {
    const char* x_label = (plane == PlotPlane::kYZ) ? "Y" : "X";
    const char* y_label = (plane == PlotPlane::kXY) ? "Y" : "Z";
    ImPlot::SetupAxes(x_label, y_label, ImPlotAxisFlags_AutoFit,
                      ImPlotAxisFlags_AutoFit);
    ImPlot::SetupAxisLimits(ImAxis_X1, -80, 80, ImGuiCond_Once);
    ImPlot::SetupAxisLimits(ImAxis_Y1, -80, 80, ImGuiCond_Once);

    for (size_t i = 0; i < shape.vertices.size(); ++i) {
      double x = shape.vertices[i].x;
      double y = 0.0;
      switch (plane) {
        case PlotPlane::kXY:
          y = shape.vertices[i].y;
          break;
        case PlotPlane::kXZ:
          y = shape.vertices[i].z;
          break;
        case PlotPlane::kYZ:
          x = shape.vertices[i].y;
          y = shape.vertices[i].z;
          break;
      }

      const bool is_selected = static_cast<int>(i) == selected_vertex_;
      ImVec4 color = is_selected ? kSelectedVertexColor : kVertexColor;
      // ImPlot::DragPoint wants an int ID, so compose one from vertex index and plane.
      int point_id = static_cast<int>(i * 10 + static_cast<size_t>(plane));
      if (ImPlot::DragPoint(point_id, &x, &y, color, 6.0f)) {
        // Round so we keep integer coordinates in ROM
        int rounded_x = Clamp(static_cast<int>(std::lround(x)), -127, 127);
        int rounded_y = Clamp(static_cast<int>(std::lround(y)), -127, 127);

        switch (plane) {
          case PlotPlane::kXY:
            shape.vertices[i].x = rounded_x;
            shape.vertices[i].y = rounded_y;
            break;
          case PlotPlane::kXZ:
            shape.vertices[i].x = rounded_x;
            shape.vertices[i].z = rounded_y;
            break;
          case PlotPlane::kYZ:
            shape.vertices[i].y = rounded_x;
            shape.vertices[i].z = rounded_y;
            break;
        }

        dirty_ = true;
        if (!is_selected) {
          selected_vertex_ = static_cast<int>(i);
        }
      }
    }
    ImPlot::EndPlot();
  }
}

void PolyhedralEditorPanel::DrawPreview(PolyShape& shape) {
  if (shape.vertices.empty() || shape.faces.empty()) {
    return;
  }

  ImGui::TextUnformatted(tr("Preview (orthographic)"));
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());
  ImGui::SliderFloat(tr("Rot X"), &preview_rot_x_, -3.14f, 3.14f, "%.2f");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());
  ImGui::SliderFloat(tr("Rot Y"), &preview_rot_y_, -3.14f, 3.14f, "%.2f");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetComboWidth());
  ImGui::SliderFloat(tr("Rot Z"), &preview_rot_z_, -3.14f, 3.14f, "%.2f");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(gui::LayoutHelpers::GetSliderWidth());
  ImGui::SliderFloat(tr("Zoom"), &preview_zoom_, 0.5f, 3.0f, "%.2f");

  // Precompute rotated vertices
  struct RotV {
    double x;
    double y;
    double z;
  };
  std::vector<RotV> rotated(shape.vertices.size());

  const double cx = std::cos(preview_rot_x_);
  const double sx = std::sin(preview_rot_x_);
  const double cy = std::cos(preview_rot_y_);
  const double sy = std::sin(preview_rot_y_);
  const double cz = std::cos(preview_rot_z_);
  const double sz = std::sin(preview_rot_z_);

  for (size_t i = 0; i < shape.vertices.size(); ++i) {
    const auto& v = shape.vertices[i];
    double x = v.x;
    double y = v.y;
    double z = v.z;

    // Rotate around X
    double y1 = y * cx - z * sx;
    double z1 = y * sx + z * cx;
    // Rotate around Y
    double x2 = x * cy + z1 * sy;
    double z2 = -x * sy + z1 * cy;
    // Rotate around Z
    double x3 = x2 * cz - y1 * sz;
    double y3 = x2 * sz + y1 * cz;

    rotated[i] = {x3 * preview_zoom_, y3 * preview_zoom_, z2 * preview_zoom_};
  }

  struct FaceDepth {
    double depth;
    size_t idx;
  };
  std::vector<FaceDepth> order;
  order.reserve(shape.faces.size());
  for (size_t i = 0; i < shape.faces.size(); ++i) {
    double accum = 0.0;
    for (auto idx : shape.faces[i].vertex_indices) {
      if (idx < rotated.size()) {
        accum += rotated[idx].z;
      }
    }
    double avg =
        shape.faces[i].vertex_indices.empty()
            ? 0.0
            : accum / static_cast<double>(shape.faces[i].vertex_indices.size());
    order.push_back({avg, i});
  }

  std::sort(order.begin(), order.end(),
            [](const FaceDepth& a, const FaceDepth& b) {
              return a.depth < b.depth;  // back to front
            });

  ImVec2 preview_size(-1, 260);
  ImPlotFlags flags = ImPlotFlags_NoLegend | ImPlotFlags_Equal;
  if (ImPlot::BeginPlot("PreviewXY", preview_size, flags)) {
    ImPlot::SetupAxes(nullptr, nullptr, ImPlotAxisFlags_NoDecorations,
                      ImPlotAxisFlags_NoDecorations);
    ImPlot::SetupAxisLimits(ImAxis_X1, -120, 120, ImGuiCond_Always);
    ImPlot::SetupAxisLimits(ImAxis_Y1, -120, 120, ImGuiCond_Always);

    ImDrawList* dl = ImPlot::GetPlotDrawList();
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    ImVec4 base_color =
        gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.55f));

    for (const auto& fd : order) {
      const auto& face = shape.faces[fd.idx];
      if (face.vertex_indices.size() < 3) {
        continue;
      }

      std::vector<ImVec2> pts;
      pts.reserve(face.vertex_indices.size());

      for (auto idx : face.vertex_indices) {
        if (idx >= rotated.size()) {
          continue;
        }
        ImVec2 p = ImPlot::PlotToPixels(rotated[idx].x, rotated[idx].y);
        pts.push_back(p);
      }

      if (pts.size() < 3) {
        continue;
      }

      ImU32 fill_col = ImGui::GetColorU32(base_color);
      ImU32 line_col = ImGui::GetColorU32(
          gui::ConvertColorToImVec4(theme.accent.Darker(0.25f)));
      dl->AddConvexPolyFilled(pts.data(), static_cast<int>(pts.size()),
                              fill_col);
      dl->AddPolyline(pts.data(), static_cast<int>(pts.size()), line_col, 2.0f,
                      ImDrawFlags_Closed);
    }

    // Draw vertices as dots
    for (size_t i = 0; i < rotated.size(); ++i) {
      ImVec2 p = ImPlot::PlotToPixels(rotated[i].x, rotated[i].y);
      ImU32 col = ImGui::GetColorU32(kVertexColor);
      dl->AddCircleFilled(p, 4.0f, col);
    }

    ImPlot::EndPlot();
  }
}

}  // namespace editor
}  // namespace yaze
