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

// Returns a normalized optical nudge fraction (proportional to fitted glyph
// width/height) for known asymmetric Material Icons glyphs (e.g., play arrow,
// chevrons, skip/rewind arrows). Symmetric or unknown glyphs return (0, 0).
ImVec2 GetGlyphOpticalOffsetFactor(unsigned int codepoint);

// Convenience overload extracting the first UTF-8 codepoint from a single-glyph
// `label` (ignoring any ImGui "##..." ID suffix). Returns (0, 0) for
// non-single-glyph labels or symmetric/unknown glyphs.
ImVec2 GetIconOpticalOffsetFactor(const char* label);

// Computes centered and aspect-fitted ink bounds inside [rect_min, rect_max]
// for a visible glyph of unscaled size (glyph_width, glyph_height).
// `optical_offset` applies an optional pixel nudge clamped so the glyph stays
// within [rect_min, rect_max].
CenteredGlyphBounds ComputeCenteredGlyphBounds(
    float rect_min_x, float rect_min_y, float rect_max_x, float rect_max_y,
    float glyph_width, float glyph_height, float inset,
    ImVec2 optical_offset = ImVec2(0.0f, 0.0f));

// Returns true when `label` begins with one visible UTF-8 codepoint,
// optionally followed by an ImGui "##..." ID suffix.
bool IsSingleGlyphIconLabel(const char* label);

// Draws the first visible UTF-8 glyph of `label` centered by its exact ink
// bounds inside the last ImGui item rectangle, applying automatic optical
// centering for known asymmetric glyphs plus any caller-provided pixel
// `optical_offset`. Returns true if drawn.
bool DrawCenteredButtonGlyph(const char* label, ImU32 color,
                             ImVec2 optical_offset = ImVec2(0.0f, 0.0f));

// Button for one visible font glyph, optionally followed by an ImGui
// ## ID suffix. Centers the glyph ink independently of its inline-text bearing
// and applies optical centering for asymmetric icons plus optional
// `optical_offset` (in pixels). Retains ordinary button input, navigation, IDs,
// styling and disabled alpha.
bool CenteredIconButton(const char* label, float button_size,
                        ImVec2 optical_offset = ImVec2(0.0f, 0.0f));
bool CenteredIconButton(const char* label, const ImVec2& button_size,
                        ImVec2 optical_offset = ImVec2(0.0f, 0.0f));

// Compact square icon button defaulting to ImGui::GetFrameHeight().
bool SmallIconButton(const char* label, float size = 0.0f,
                     ImVec2 optical_offset = ImVec2(0.0f, 0.0f));

}  // namespace yaze::gui

#endif  // YAZE_APP_GUI_WIDGETS_CENTERED_ICON_BUTTON_H_
