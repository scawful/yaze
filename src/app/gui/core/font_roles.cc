#include "app/gui/core/font_roles.h"

#include <cstring>

namespace yaze {
namespace gui {

ImFont* FindLoadedFont(const char* file_name) {
  if (file_name == nullptr || ImGui::GetCurrentContext() == nullptr) {
    return nullptr;
  }
  ImFontAtlas* atlas = ImGui::GetIO().Fonts;
  if (atlas == nullptr) {
    return nullptr;
  }
  for (ImFont* font : atlas->Fonts) {
    if (font != nullptr && std::strcmp(font->GetDebugName(), file_name) == 0) {
      return font;
    }
  }
  return nullptr;
}

ImFont* GetMonoFont() {
  if (ImFont* font = FindLoadedFont(kMonoFontFile)) {
    return font;
  }
  return FindLoadedFont(kFallbackMonoFontFile);
}

}  // namespace gui
}  // namespace yaze
