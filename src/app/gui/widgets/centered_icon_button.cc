#define IMGUI_DEFINE_MATH_OPERATORS
#include "app/gui/widgets/centered_icon_button.h"

#include <algorithm>
#include <cstring>
#include <optional>

#include "app/gui/core/style_guard.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze::gui {

CenteredGlyphBounds ComputeCenteredGlyphBounds(
    float rect_min_x, float rect_min_y, float rect_max_x, float rect_max_y,
    float glyph_width, float glyph_height, float inset) {
  CenteredGlyphBounds bounds;
  if (glyph_width <= 0.0f || glyph_height <= 0.0f) {
    return bounds;
  }
  const float box_w = rect_max_x - rect_min_x;
  const float box_h = rect_max_y - rect_min_y;
  if (box_w <= 0.0f || box_h <= 0.0f) {
    return bounds;
  }
  const float safe_inset = std::max(0.0f, inset);
  const float avail_w = std::max(1.0f, box_w - 2.0f * safe_inset);
  const float avail_h = std::max(1.0f, box_h - 2.0f * safe_inset);
  const float fit =
      std::min({1.0f, avail_w / glyph_width, avail_h / glyph_height});
  const float fitted_w = glyph_width * fit;
  const float fitted_h = glyph_height * fit;
  bounds.valid = true;
  bounds.scale = fit;
  bounds.min_x = (rect_min_x + rect_max_x - fitted_w) * 0.5f;
  bounds.min_y = (rect_min_y + rect_max_y - fitted_h) * 0.5f;
  bounds.max_x = bounds.min_x + fitted_w;
  bounds.max_y = bounds.min_y + fitted_h;
  return bounds;
}

bool IsSingleGlyphIconLabel(const char* label) {
  if (label == nullptr || label[0] == '\0') {
    return false;
  }
  const char* suffix = std::strstr(label, "##");
  const size_t visible_len = suffix != nullptr
                                 ? static_cast<size_t>(suffix - label)
                                 : std::strlen(label);
  if (visible_len == 0) {
    return false;
  }
  const unsigned char lead = static_cast<unsigned char>(label[0]);
  size_t expected_len = 0;
  if ((lead & 0x80u) == 0) {
    expected_len = 1;
  } else if ((lead & 0xE0u) == 0xC0u) {
    expected_len = 2;
  } else if ((lead & 0xF0u) == 0xE0u) {
    expected_len = 3;
  } else if ((lead & 0xF8u) == 0xF0u) {
    expected_len = 4;
  } else {
    return false;
  }
  return visible_len == expected_len;
}

bool DrawCenteredButtonGlyph(const char* label, ImU32 color) {
  if (!IsSingleGlyphIconLabel(label)) {
    return false;
  }

  unsigned int codepoint = 0;
  ImTextCharFromUtf8(&codepoint, label, nullptr);
  auto* baked = ImGui::GetFontBaked();
  if (!baked) {
    return false;
  }
  const auto* glyph = baked->FindGlyph(static_cast<ImWchar>(codepoint));
  if (!glyph || !glyph->Visible) {
    return false;
  }

  const float font_scale = ImGui::GetFontSize() / baked->Size;
  const float width = (glyph->X1 - glyph->X0) * font_scale;
  const float height = (glyph->Y1 - glyph->Y0) * font_scale;
  const ImVec2 min = ImGui::GetItemRectMin();
  const ImVec2 max = ImGui::GetItemRectMax();
  // Keep the existing compact frame size; fit oversized glyphs inside it while
  // bounding inset so tight custom boxes at large scales stay legible.
  const float min_dim = std::min(max.x - min.x, max.y - min.y);
  const float inset =
      std::min(ImGui::GetFontSize() / 8.0f, std::max(1.0f, min_dim * 0.125f));
  const CenteredGlyphBounds bounds = ComputeCenteredGlyphBounds(
      min.x, min.y, max.x, max.y, width, height, inset);
  if (!bounds.valid) {
    return false;
  }

  ImGui::GetWindowDrawList()->AddImage(
      ImGui::GetFont()->OwnerAtlas->TexRef, ImVec2(bounds.min_x, bounds.min_y),
      ImVec2(bounds.max_x, bounds.max_y), ImVec2(glyph->U0, glyph->V0),
      ImVec2(glyph->U1, glyph->V1), color);
  return true;
}

// Material icons are merged with a text-baseline offset. Center their visible
// glyph bounds, not the text line box, while retaining ordinary button input,
// navigation, IDs, and disabled styling. This is for one-glyph controls only.
bool CenteredIconButton(const char* label, const ImVec2& button_size) {
  const bool single_glyph = IsSingleGlyphIconLabel(label);
  const bool pressed = [&] {
    std::optional<StyleColorGuard> transparent_text;
    if (single_glyph) {
      transparent_text.emplace(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    }
    return ImGui::Button(label, button_size);
  }();
  if (single_glyph && ImGui::IsItemVisible()) {
    DrawCenteredButtonGlyph(label, ImGui::GetColorU32(ImGuiCol_Text));
  }
  return pressed;
}

bool CenteredIconButton(const char* label, float button_size) {
  return CenteredIconButton(label, ImVec2(button_size, button_size));
}

bool SmallIconButton(const char* label, float size) {
  const float resolved_size = size > 0.0f ? size : ImGui::GetFrameHeight();
  return CenteredIconButton(label, resolved_size);
}

}  // namespace yaze::gui
