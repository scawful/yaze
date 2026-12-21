#pragma once

#include "app/editor/dungeon/dungeon_room_composite.h"
#include "app/editor/dungeon/workspace/room_matrix_content.h"
#include "app/gfx/core/bitmap.h"

namespace yaze::editor {

class RoomMatrixContentTestPeer {
 public:
  static void UseFullPalette(RoomMatrixContent& matrix) {
    matrix.full_palette_ = true;
  }
  static zelda3::Room* Preview(RoomMatrixContent& matrix, int room_id) {
    auto* room = matrix.HoverPreviewRoom(room_id);
    if (room)
      PrepareCanonicalRoomComposite(*room, matrix.tooltip_composite_output_);
    return room;
  }

  static ImVec4 Swatch(const ImVec4& color) {
    return ImGui::ColorConvertU32ToFloat4(
        RoomMatrixContent::SoftenPaletteSwatch(
            ImGui::ColorConvertFloat4ToU32(color)));
  }

  static bool HasCachedRoom(const RoomMatrixContent& matrix) {
    return matrix.hover_preview_room_ != nullptr;
  }

  static bool HasCachedDocument(const RoomMatrixContent& matrix) {
    return matrix.hover_preview_document_.has_value();
  }

  static bool HasComposite(const RoomMatrixContent& matrix) {
    return matrix.tooltip_composite_output_.bitmap().is_active();
  }
};

}  // namespace yaze::editor
