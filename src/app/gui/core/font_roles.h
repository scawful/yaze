#ifndef YAZE_APP_GUI_CORE_FONT_ROLES_H
#define YAZE_APP_GUI_CORE_FONT_ROLES_H

#include <array>
#include <optional>

#include "app/gui/core/style_guard.h"
#include "imgui/imgui.h"

namespace yaze {
namespace gui {

// Bundled font files. The loader (app/platform/font_loader.cc) adds them to
// the atlas by these names; ImGui names each font after its file basename.
inline constexpr char kUiFontFile[] = "Inter-Regular.ttf";
inline constexpr char kMonoFontFile[] = "JetBrainsMono-Regular.ttf";
inline constexpr char kFallbackMonoFontFile[] = "Cousine-Regular.ttf";

// Minimum effective pixel size for caption (and label) roles across any
// FontScaleMain / FontScaleDpi combination.
inline constexpr float kMinCaptionEffectiveSizePx = 11.0f;

// Standard UI text scale presets matching Settings -> Text size (Small..Largest).
inline constexpr std::array<float, 5> kTextScalePresets = {0.9f, 1.0f, 1.15f,
                                                           1.3f, 1.5f};

// Semantic typographic roles replacing ad-hoc FontSizeBase multipliers and
// raw atlas index lookups.
enum class TextRole {
  kCaption,
  kBody,
  kLabel,
  kSubheading,
  kHeading,
  kTitle,
  kMono,
};

// Returns the atlas font loaded from `file_name` (a basename such as
// "Inter-Regular.ttf"), or nullptr when no ImGui context exists or the font
// is not loaded.
ImFont* FindLoadedFont(const char* file_name);

// The fixed-width font for code, hex and disassembly views: JetBrains Mono,
// else Cousine, else nullptr. Push it with size 0 so it keeps the user's
// current text size: `FontScope mono(GetMonoFont());`. A nullptr font pushes
// the current font, so callers do not need to check.
ImFont* GetMonoFont();

// Scale multiplier relative to the body font size for `role`.
float GetTextRoleScale(TextRole role);

// Returns the ImFont* associated with `role` (GetMonoFont() for kMono; nullptr
// for proportional UI roles so ImGui preserves the active UI face).
ImFont* GetFontForRole(TextRole role);

// Returns the unscaled font size (before FontScaleMain * FontScaleDpi) to pass
// to gui::FontScope for `role`. Enforces kMinCaptionEffectiveSizePx on
// kCaption and kLabel after active global/DPI scaling factors.
float GetTextRoleFontSizeBase(TextRole role, float base_size_override = 0.0f);

// Returns the effective pixel size (ImGui::GetFontSize()) for `role` after
// active global/DPI scaling factors, honoring the kCaption minimum floor.
float GetTextRoleEffectivePixelSize(TextRole role,
                                    float base_size_override = 0.0f);

// Steps `current_scale` to the next (+1) or previous (-1) preset in
// kTextScalePresets (or 1.0f when direction == 0). Preserves out-of-range
// slider values on the outward edge rather than jumping backward.
float StepFontScalePreset(float current_scale, int direction);

// RAII scope guard that binds the font and size for `role` and restores the
// previous font on destruction. Safe as a no-op if no ImGui frame/font is active.
class TextRoleScope {
 public:
  explicit TextRoleScope(TextRole role, float base_size_override = 0.0f);
  ~TextRoleScope();

  TextRoleScope(const TextRoleScope&) = delete;
  TextRoleScope& operator=(const TextRoleScope&) = delete;

 private:
  std::optional<FontScope> font_scope_;
};

// RAII scope guard that enforces monospace/tabular numerals via GetMonoFont()
// for live coordinates, counters, addresses, and hex readouts so changing
// digits do not jitter horizontally. Preserves the active font size when
// `font_size_base` is 0.0f. Safe as a no-op when no ImGui context or active
// frame font exists (headless / unit-test safe).
class ScopedTabularFont {
 public:
  explicit ScopedTabularFont(float font_size_base = 0.0f);
  ~ScopedTabularFont();

  ScopedTabularFont(const ScopedTabularFont&) = delete;
  ScopedTabularFont& operator=(const ScopedTabularFont&) = delete;

  bool pushed() const { return font_scope_.has_value(); }
  bool active() const { return active_; }
  ImFont* font() const { return font_; }

 private:
  ImFont* font_ = nullptr;
  std::optional<FontScope> font_scope_;
  bool active_ = false;
};

}  // namespace gui
}  // namespace yaze

#endif  // YAZE_APP_GUI_CORE_FONT_ROLES_H
