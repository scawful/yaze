#ifndef YAZE_APP_GUI_WIDGETS_CENTERED_ICON_BUTTON_H_
#define YAZE_APP_GUI_WIDGETS_CENTERED_ICON_BUTTON_H_

#include "imgui/imgui.h"

namespace yaze::gui {

struct CenteredGlyphBounds {
  bool valid = false;
  float min_x = 0.0f;
  float min_y = 0.0f;
  float max_x = 0.0f;
  float max_y = 0.0f;
  float scale = 1.0f;
};

// Computes centered and aspect-fitted ink bounds inside [rect_min, rect_max]
// for a visible glyph of unscaled size (glyph_width, glyph_height).
CenteredGlyphBounds ComputeCenteredGlyphBounds(
    float rect_min_x, float rect_min_y, float rect_max_x, float rect_max_y,
    float glyph_width, float glyph_height, float inset);

// Returns true when `label` begins with one visible UTF-8 codepoint,
// optionally followed by an ImGui "##..." ID suffix.
bool IsSingleGlyphIconLabel(const char* label);

// Draws the first visible UTF-8 glyph of `label` centered by its exact ink
// bounds inside the last ImGui item rectangle. Returns true if drawn.
bool DrawCenteredButtonGlyph(const char* label, ImU32 color);

// Button for one visible font glyph, optionally followed by an ImGui
// ## ID suffix. Centers the glyph ink independently of its inline-text bearing.
// Retains ordinary button input, navigation, IDs, styling and disabled alpha.
bool CenteredIconButton(const char* label, float button_size);
bool CenteredIconButton(const char* label, const ImVec2& button_size);

// Compact square icon button defaulting to ImGui::GetFrameHeight().
bool SmallIconButton(const char* label, float size = 0.0f);

}  // namespace yaze::gui

#endif  // YAZE_APP_GUI_WIDGETS_CENTERED_ICON_BUTTON_H_
