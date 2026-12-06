#define IMGUI_DEFINE_MATH_OPERATORS
#include "app/gui/widgets/centered_icon_button.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

#include "app/gui/core/style_guard.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze::gui {

ImVec2 GetGlyphOpticalOffsetFactor(unsigned int codepoint) {
  // Known asymmetric Material Icons glyphs whose visual center of mass sits
  // slightly off their geometric bounding-box center. Fractions are relative
  // to the fitted glyph width/height and stay subtle so icons remain well
  // within compact square button bounds.
  switch (codepoint) {
    case 0xE037u:  // ICON_MD_PLAY_ARROW
    case 0xE5DFu:  // ICON_MD_ARROW_RIGHT
      return ImVec2(0.08f, 0.0f);
    case 0xE5DEu:  // ICON_MD_ARROW_LEFT
      return ImVec2(-0.08f, 0.0f);
    case 0xE01Fu:  // ICON_MD_FAST_FORWARD
      return ImVec2(0.05f, 0.0f);
    case 0xE020u:  // ICON_MD_FAST_REWIND
      return ImVec2(-0.05f, 0.0f);
    case 0xE044u:  // ICON_MD_SKIP_NEXT
    case 0xE5CCu:  // ICON_MD_CHEVRON_RIGHT
    case 0xE409u:  // ICON_MD_NAVIGATE_NEXT
    case 0xE315u:  // ICON_MD_KEYBOARD_ARROW_RIGHT
      return ImVec2(0.04f, 0.0f);
    case 0xE045u:  // ICON_MD_SKIP_PREVIOUS
    case 0xE5CBu:  // ICON_MD_CHEVRON_LEFT
    case 0xE408u:  // ICON_MD_NAVIGATE_BEFORE
    case 0xE314u:  // ICON_MD_KEYBOARD_ARROW_LEFT
      return ImVec2(-0.04f, 0.0f);
    case 0xE5C5u:  // ICON_MD_ARROW_DROP_DOWN
      return ImVec2(0.0f, 0.05f);
    case 0xE5C7u:  // ICON_MD_ARROW_DROP_UP
      return ImVec2(0.0f, -0.05f);
    default:
      return ImVec2(0.0f, 0.0f);
  }
}

ImVec2 GetIconOpticalOffsetFactor(const char* label) {
  if (!IsSingleGlyphIconLabel(label)) {
    return ImVec2(0.0f, 0.0f);
  }
  unsigned int codepoint = 0;
  ImTextCharFromUtf8(&codepoint, label, nullptr);
  return GetGlyphOpticalOffsetFactor(codepoint);
}

CenteredGlyphBounds ComputeCenteredGlyphBounds(
    float rect_min_x, float rect_min_y, float rect_max_x, float rect_max_y,
    float glyph_width, float glyph_height, float inset, ImVec2 optical_offset) {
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
  const float nudge_x =
      std::isfinite(optical_offset.x) ? optical_offset.x : 0.0f;
  const float nudge_y =
      std::isfinite(optical_offset.y) ? optical_offset.y : 0.0f;
  float min_x = (rect_min_x + rect_max_x - fitted_w) * 0.5f + nudge_x;
  float min_y = (rect_min_y + rect_max_y - fitted_h) * 0.5f + nudge_y;
  if (fitted_w <= box_w) {
    min_x = std::clamp(min_x, rect_min_x, rect_max_x - fitted_w);
  }
  if (fitted_h <= box_h) {
    min_y = std::clamp(min_y, rect_min_y, rect_max_y - fitted_h);
  }
  bounds.valid = true;
  bounds.scale = fit;
  bounds.min_x = min_x;
  bounds.min_y = min_y;
  bounds.max_x = min_x + fitted_w;
  bounds.max_y = min_y + fitted_h;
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

bool DrawCenteredButtonGlyph(const char* label, ImU32 color,
                             ImVec2 optical_offset) {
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
  const CenteredGlyphBounds base_bounds = ComputeCenteredGlyphBounds(
      min.x, min.y, max.x, max.y, width, height, inset);
  if (!base_bounds.valid) {
    return false;
  }
  const float fitted_w = base_bounds.max_x - base_bounds.min_x;
  const float fitted_h = base_bounds.max_y - base_bounds.min_y;
  const ImVec2 auto_factor = GetGlyphOpticalOffsetFactor(codepoint);
  const float manual_x =
      std::isfinite(optical_offset.x) ? optical_offset.x : 0.0f;
  const float manual_y =
      std::isfinite(optical_offset.y) ? optical_offset.y : 0.0f;
  const ImVec2 total_offset(auto_factor.x * fitted_w + manual_x,
                            auto_factor.y * fitted_h + manual_y);
  const CenteredGlyphBounds bounds = ComputeCenteredGlyphBounds(
      min.x, min.y, max.x, max.y, width, height, inset, total_offset);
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
bool CenteredIconButton(const char* label, const ImVec2& button_size,
                        ImVec2 optical_offset) {
  const bool single_glyph = IsSingleGlyphIconLabel(label);
  const bool pressed = [&] {
    std::optional<StyleColorGuard> transparent_text;
    if (single_glyph) {
      transparent_text.emplace(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    }
    return ImGui::Button(label, button_size);
  }();
  if (single_glyph && ImGui::IsItemVisible()) {
    DrawCenteredButtonGlyph(label, ImGui::GetColorU32(ImGuiCol_Text),
                            optical_offset);
  }
  return pressed;
}

bool CenteredIconButton(const char* label, float button_size,
                        ImVec2 optical_offset) {
  return CenteredIconButton(label, ImVec2(button_size, button_size),
                            optical_offset);
}

bool SmallIconButton(const char* label, float size, ImVec2 optical_offset) {
  const float resolved_size = size > 0.0f ? size : ImGui::GetFrameHeight();
  return CenteredIconButton(label, resolved_size, optical_offset);
}

}  // namespace yaze::gui
