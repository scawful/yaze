#ifndef YAZE_APP_EDITOR_SPRITE_ACTOR_CANVAS_PREVIEW_H_
#define YAZE_APP_EDITOR_SPRITE_ACTOR_CANVAS_PREVIEW_H_
#include <optional>
#include <string>
#include "app/editor/graphics/graphics_preview_image.h"
#include "imgui/imgui.h"
namespace yaze::editor {
struct ActorCanvasPreview {
  int frame = -10, target = -1, phase = 0;
  std::optional<size_t> original_index;
  std::optional<ImVec2> position;
  uint8_t sprite_id = 0, subtype = 0, layer = 0;
  int anchor_x = 0, anchor_y = 0;
  usage_preview::PreviewImage art;
  std::string name;
  bool Visible() const {
    return frame >= 0 && ImGui::GetFrameCount() - frame <= 1;
  }
  void DrawPixels(ImDrawList* draw, float x, float y, float scale) const;
  void Draw(ImDrawList* draw, ImVec2 origin, float scale) const;
};
}  // namespace yaze::editor
#endif
