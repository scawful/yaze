#ifndef YAZE_GUI_COLOR_H
#define YAZE_GUI_COLOR_H

#include <algorithm>
#include <cmath>
#include <string>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/gfx/types/snes_palette.h"
#include "imgui/imgui.h"

namespace yaze {
namespace gui {

struct Color {
  float red = 0.0f;
  float green = 0.0f;
  float blue = 0.0f;
  float alpha = 1.0f;

  operator ImVec4() const { return ImVec4(red, green, blue, alpha); }

  // HSL conversion utilities for theme generation
  struct HSL {
    float h = 0.0f;  // 0-360
    float s = 0.0f;  // 0-1
    float l = 0.0f;  // 0-1
  };

  HSL ToHSL() const {
    float max_val = std::max({red, green, blue});
    float min_val = std::min({red, green, blue});
    float delta = max_val - min_val;

    HSL hsl;
    hsl.l = (max_val + min_val) / 2.0f;

    if (delta < 0.00001f) {
      hsl.h = 0.0f;
      hsl.s = 0.0f;
    } else {
      hsl.s = hsl.l > 0.5f ? delta / (2.0f - max_val - min_val)
                           : delta / (max_val + min_val);

      if (max_val == red) {
        hsl.h = 60.0f * fmodf((green - blue) / delta, 6.0f);
      } else if (max_val == green) {
        hsl.h = 60.0f * ((blue - red) / delta + 2.0f);
      } else {
        hsl.h = 60.0f * ((red - green) / delta + 4.0f);
      }
      if (hsl.h < 0.0f) {
        hsl.h += 360.0f;
      }
    }
    return hsl;
  }

  static Color FromHSL(float h, float s, float l, float a = 1.0f) {
    auto hue_to_rgb = [](float p, float q, float t) {
      if (t < 0.0f)
        t += 1.0f;
      if (t > 1.0f)
        t -= 1.0f;
      if (t < 1.0f / 6.0f)
        return p + (q - p) * 6.0f * t;
      if (t < 1.0f / 2.0f)
        return q;
      if (t < 2.0f / 3.0f)
        return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
      return p;
    };

    Color result;
    result.alpha = a;

    if (s < 0.00001f) {
      result.red = result.green = result.blue = l;
    } else {
      float h_norm = h / 360.0f;
      float q = l < 0.5f ? l * (1.0f + s) : l + s - l * s;
      float p = 2.0f * l - q;
      result.red = hue_to_rgb(p, q, h_norm + 1.0f / 3.0f);
      result.green = hue_to_rgb(p, q, h_norm);
      result.blue = hue_to_rgb(p, q, h_norm - 1.0f / 3.0f);
    }
    return result;
  }

  // Derive a new color by adjusting HSL components
  Color WithHue(float new_hue) const {
    HSL hsl = ToHSL();
    return FromHSL(new_hue, hsl.s, hsl.l, alpha);
  }

  Color WithSaturation(float new_sat) const {
    HSL hsl = ToHSL();
    return FromHSL(hsl.h, std::clamp(new_sat, 0.0f, 1.0f), hsl.l, alpha);
  }

  Color WithLightness(float new_light) const {
    HSL hsl = ToHSL();
    return FromHSL(hsl.h, hsl.s, std::clamp(new_light, 0.0f, 1.0f), alpha);
  }

  Color Lighter(float amount) const {
    HSL hsl = ToHSL();
    return FromHSL(hsl.h, hsl.s, std::clamp(hsl.l + amount, 0.0f, 1.0f), alpha);
  }

  Color Darker(float amount) const {
    HSL hsl = ToHSL();
    return FromHSL(hsl.h, hsl.s, std::clamp(hsl.l - amount, 0.0f, 1.0f), alpha);
  }

  Color Saturate(float amount) const {
    HSL hsl = ToHSL();
    return FromHSL(hsl.h, std::clamp(hsl.s + amount, 0.0f, 1.0f), hsl.l, alpha);
  }

  Color Desaturate(float amount) const {
    HSL hsl = ToHSL();
    return FromHSL(hsl.h, std::clamp(hsl.s - amount, 0.0f, 1.0f), hsl.l, alpha);
  }

  Color ShiftHue(float degrees) const {
    HSL hsl = ToHSL();
    float new_hue = fmodf(hsl.h + degrees, 360.0f);
    if (new_hue < 0.0f)
      new_hue += 360.0f;
    return FromHSL(new_hue, hsl.s, hsl.l, alpha);
  }

  Color WithAlpha(float new_alpha) const {
    return Color{red, green, blue, std::clamp(new_alpha, 0.0f, 1.0f)};
  }
};

inline ImVec4 ConvertColorToImVec4(const Color& color) {
  return ImVec4(color.red, color.green, color.blue, color.alpha);
}

// sRGB relative luminance in 0..1. Used to choose a theme text token that
// stays readable on a control fill. ImGui does not do this itself.
inline float LinearizeSrgbChannel(float channel) {
  channel = std::clamp(channel, 0.0f, 1.0f);
  return channel <= 0.04045f ? channel / 12.92f
                             : std::pow((channel + 0.055f) / 1.055f, 2.4f);
}

inline float DelinearizeSrgbChannel(float channel) {
  channel = std::clamp(channel, 0.0f, 1.0f);
  return channel <= 0.0031308f
             ? 12.92f * channel
             : 1.055f * std::pow(channel, 1.0f / 2.4f) - 0.055f;
}

inline float RelativeLuminance(const ImVec4& color) {
  return 0.2126f * LinearizeSrgbChannel(color.x) +
         0.7152f * LinearizeSrgbChannel(color.y) +
         0.0722f * LinearizeSrgbChannel(color.z);
}

inline float RelativeLuminance(const Color& color) {
  return RelativeLuminance(ConvertColorToImVec4(color));
}

inline float ContrastRatio(const ImVec4& a, const ImVec4& b) {
  const float lighter = std::max(RelativeLuminance(a), RelativeLuminance(b));
  const float darker = std::min(RelativeLuminance(a), RelativeLuminance(b));
  return (lighter + 0.05f) / (darker + 0.05f);
}

inline float ContrastRatio(const Color& a, const Color& b) {
  return ContrastRatio(ConvertColorToImVec4(a), ConvertColorToImVec4(b));
}

// Perceptually uniform OKLab color coordinates (Bjorn Ottosson's OKLab).
struct Oklab {
  float l = 0.0f;  // Perceptual lightness in [0, 1]
  float a = 0.0f;  // Green-red opponent axis
  float b = 0.0f;  // Blue-yellow opponent axis
};

Oklab RgbToOklab(const Color& color);
Oklab RgbToOklab(const ImVec4& color);
Color OklabToRgb(const Oklab& lab, float alpha = 1.0f);
ImVec4 OklabToImVec4(const Oklab& lab, float alpha = 1.0f);

// Shift perceptual lightness by `delta_l` in OKLab while soft-clipping chroma
// to stay inside the sRGB gamut and preserve hue.
Color AdjustPerceptualLightness(const Color& color, float delta_l);
ImVec4 AdjustPerceptualLightness(const ImVec4& color, float delta_l);

// Perceptually uniform interpolation in OKLab space.
Color MixOklab(const Color& a, const Color& b, float t);
ImVec4 MixOklab(const ImVec4& a, const ImVec4& b, float t);

// Blends a translucent control fill over the surface it is drawn on.
inline ImVec4 CompositeColor(const ImVec4& foreground,
                             const ImVec4& background) {
  const float alpha = std::clamp(foreground.w, 0.0f, 1.0f);
  return ImVec4(foreground.x * alpha + background.x * (1.0f - alpha),
                foreground.y * alpha + background.y * (1.0f - alpha),
                foreground.z * alpha + background.z * (1.0f - alpha), 1.0f);
}

// Picks the candidate theme color with the highest contrast against `fill`.
// Alpha is forced to 1 so a translucent background token cannot fade a label.
template <typename... Candidates>
inline ImVec4 TextColorForFill(const ImVec4& fill,
                               const Candidates&... candidates) {
  ImVec4 best(1.0f, 1.0f, 1.0f, 1.0f);
  float best_ratio = -1.0f;
  auto consider = [&](ImVec4 candidate) {
    candidate.w = 1.0f;
    const float ratio = ContrastRatio(fill, candidate);
    if (ratio > best_ratio) {
      best_ratio = ratio;
      best = candidate;
    }
  };
  (consider(candidates), ...);
  return best;
}

inline std::string ColorToHexString(const Color& color) {
  return absl::StrFormat("%02X%02X%02X%02X", static_cast<int>(color.red * 255),
                         static_cast<int>(color.green * 255),
                         static_cast<int>(color.blue * 255),
                         static_cast<int>(color.alpha * 255));
}

// A utility function to convert an SnesColor object to an ImVec4 with
// normalized color values
ImVec4 ConvertSnesColorToImVec4(const gfx::SnesColor& color);

// A utility function to convert an ImVec4 to an SnesColor object
gfx::SnesColor ConvertImVec4ToSnesColor(const ImVec4& color);

// Clipboard formats for a SNES color, shared by every "Copy as" menu.
std::string SnesColorToSnesString(const gfx::SnesColor& color);  // "$7FFF"
std::string SnesColorToRgbString(const gfx::SnesColor& color);   // "(r,g,b)"
std::string SnesColorToHexString(const gfx::SnesColor& color);   // "#RRGGBB"

// Renders "Copy as SNES / RGB / Hex" menu items, each showing the value it
// copies in the shortcut column. Call inside an open popup or menu.
void SnesColorCopyMenuItems(const gfx::SnesColor& color);

// The wrapper function for ImGui::ColorButton that takes a SnesColor reference
IMGUI_API bool SnesColorButton(absl::string_view id, gfx::SnesColor& color,
                               ImGuiColorEditFlags flags = 0,
                               const ImVec2& size_arg = ImVec2(0, 0));

IMGUI_API bool SnesColorEdit4(absl::string_view label, gfx::SnesColor* color,
                              ImGuiColorEditFlags flags = 0);

// ============================================================================
// Palette Widget Functions
// ============================================================================

/**
 * @brief Small inline palette selector - just color buttons for selection
 * @param palette Palette to display
 * @param num_colors Number of colors to show (default 8)
 * @param selected_index Pointer to store selected color index (optional)
 * @return True if a color was selected
 */
IMGUI_API bool InlinePaletteSelector(gfx::SnesPalette& palette,
                                     int num_colors = 8,
                                     int* selected_index = nullptr);

/**
 * @brief Full inline palette editor with color picker and copy options
 * @param palette Palette to edit
 * @param title Display title
 * @param flags ImGui color edit flags
 * @return Status of the operation
 */
IMGUI_API absl::Status InlinePaletteEditor(gfx::SnesPalette& palette,
                                           const std::string& title = "",
                                           ImGuiColorEditFlags flags = 0);

/**
 * @brief Popup palette editor - same as inline but in a popup
 * @param popup_id ID for the popup window
 * @param palette Palette to edit
 * @param flags ImGui color edit flags
 * @return True if palette was modified
 */
IMGUI_API bool PopupPaletteEditor(const char* popup_id,
                                  gfx::SnesPalette& palette,
                                  ImGuiColorEditFlags flags = 0);

// Legacy functions (kept for compatibility, will be deprecated)
IMGUI_API bool DisplayPalette(gfx::SnesPalette& palette, bool loaded);

IMGUI_API absl::Status DisplayEditablePalette(gfx::SnesPalette& palette,
                                              const std::string& title = "",
                                              bool show_color_picker = false,
                                              int colors_per_row = 8,
                                              ImGuiColorEditFlags flags = 0);

void SelectablePalettePipeline(uint64_t& palette_id, bool& refresh_graphics,
                               gfx::SnesPalette& palette);

// Palette color button with selection and modification indicators
IMGUI_API bool PaletteColorButton(const char* id, const gfx::SnesColor& color,
                                  bool is_selected, bool is_modified,
                                  const ImVec2& size = ImVec2(28, 28),
                                  ImGuiColorEditFlags flags = 0);

}  // namespace gui
}  // namespace yaze

#endif
