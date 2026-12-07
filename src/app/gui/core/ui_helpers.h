#ifndef YAZE_APP_GUI_UI_HELPERS_H
#define YAZE_APP_GUI_UI_HELPERS_H

#include <cstddef>
#include <functional>
#include <string>

#include "imgui/imgui.h"

namespace yaze {
namespace gui {

// A collection of helper functions and widgets to standardize UI development
// and reduce boilerplate ImGui code across all editors.

// ============================================================================
// Theme and Semantic Colors
// ============================================================================

// Semantic color enum for type-safe theme color access.
enum class SemanticColor {
  Primary,
  Secondary,
  Disabled,
  Error,
  Warning,
  Success,
  Info,
  OnSurface,
  OnSurfaceVariant
};

// Resolve a SemanticColor to an ImVec4 from the current theme.
ImVec4 ResolveSemanticColor(SemanticColor color);

// Gets a color from the current theme
ImVec4 GetThemeColor(ImGuiCol idx);

// Semantic colors from current theme
ImVec4 GetSuccessColor();
ImVec4 GetWarningColor();
ImVec4 GetErrorColor();
ImVec4 GetInfoColor();
ImVec4 GetAccentColor();
ImVec4 GetDisabledColor();

// Entity/Map marker colors (for overworld, dungeon)
ImVec4 GetEntranceColor();
ImVec4 GetExitColor();
ImVec4 GetItemColor();
ImVec4 GetSpriteColor();
ImVec4 GetSelectedColor();
ImVec4 GetLockedColor();

// Status colors
ImVec4 GetVanillaRomColor();
ImVec4 GetCustomRomColor();
ImVec4 GetModifiedColor();

// ============================================================================
// Colored Text Shortcuts
// ============================================================================
// Replace PushStyleColor(ImGuiCol_Text, c); Text(...); PopStyleColor();

// Render text with an explicit ImVec4 color.
void ColoredText(const char* text, const ImVec4& color);

// Render formatted text with an explicit ImVec4 color.
void ColoredTextF(const ImVec4& color, const char* fmt, ...) IM_FMTARGS(2);

// Render text with a SemanticColor from the current theme.
void ThemedText(const char* text, SemanticColor color);

// Render formatted text with a SemanticColor from the current theme.
void ThemedTextF(SemanticColor color, const char* fmt, ...) IM_FMTARGS(2);

// Render muted secondary text using theme.text_secondary (>= 5:1 contrast).
// Prefer these over ImGui::TextDisabled for hints, subtitles, and metadata.
void TextMuted(const char* fmt, ...) IM_FMTARGS(1);
void TextMutedUnformatted(const char* text);
void TextMutedWrapped(const char* fmt, ...) IM_FMTARGS(1);

// ============================================================================
// Button Color Sets
// ============================================================================

// Pre-computed 3-color set for styled buttons (button, hovered, active).
struct ButtonColorSet {
  ImVec4 button;
  ImVec4 hovered;
  ImVec4 active;
};

ButtonColorSet GetPrimaryButtonColors();
ButtonColorSet GetDangerButtonColors();
ButtonColorSet GetSuccessButtonColors();
ButtonColorSet GetWarningButtonColors();

// ============================================================================
// Themed Separator
// ============================================================================

// Draw a separator using the theme's separator/border color.
void ThemedSeparator();

// ============================================================================
// Layout Helpers
// ============================================================================

// Label + widget field pattern
void BeginField(const char* label, float label_width = 0.0f);
void EndField();

// Property table pattern (common in editors)
bool BeginPropertyTable(const char* id, int columns = 2,
                        ImGuiTableFlags extra_flags = 0);
void EndPropertyTable();

// Property row helpers
void PropertyRow(const char* label, const char* value);
void PropertyRow(const char* label, int value);
void PropertyRowHex(const char* label, uint8_t value);
void PropertyRowHex(const char* label, uint16_t value);

// Section headers with icons
void SectionHeader(const char* icon, const char* label,
                   const ImVec4& color = ImVec4(1, 1, 1, 1));

// ============================================================================
// Common Widget Patterns
// ============================================================================

// Button with icon
bool IconButton(const char* icon, const char* label,
                const ImVec2& size = ImVec2(0, 0));

// Icon-only button
bool IconButton(const char* icon, const char* tooltip = nullptr);

// Colored button for status actions
enum class ButtonType { Default, Success, Warning, Error, Info };
bool ColoredButton(const char* label, ButtonType type,
                   const ImVec2& size = ImVec2(0, 0));

// Styled button with custom color
bool StyledButton(const char* label, const ImVec4& color,
                  const ImVec2& size = ImVec2(0, 0));

// Toggle button with visual state
bool ToggleIconButton(const char* icon_on, const char* icon_off, bool* state,
                      const char* tooltip = nullptr);

// Toggle button that looks like a regular button but stays pressed
bool ToggleButton(const char* label, bool active,
                  const ImVec2& size = ImVec2(0, 0));

// Help marker with tooltip
void HelpMarker(const char* desc);

// Separator with text
void SeparatorText(const char* label);

// Status badge (tinted pill with Material icon + guaranteed-contrast text)
void StatusBadge(const char* text, ButtonType type = ButtonType::Default,
                 const char* icon = nullptr);

// ============================================================================
// Editor-Specific Patterns
// ============================================================================

// Canvas container patterns
void BeginCanvasContainer(const char* id, bool scrollable = true);
void EndCanvasContainer();

// Tab pattern for editor modes
bool EditorTabItem(const char* icon, const char* label, bool* p_open = nullptr);

// Modal confirmation dialog
bool ConfirmationDialog(const char* id, const char* title, const char* message,
                        const char* confirm_text = "OK",
                        const char* cancel_text = "Cancel");

// ============================================================================
// Visual Indicators
// ============================================================================

// Status indicator dot + label
void StatusIndicator(const char* label, bool active,
                     const char* tooltip = nullptr);

// Provider badge
void RenderProviderBadge(const char* provider);

// ROM version badge
void RomVersionBadge(const char* version, bool is_vanilla);

// Locked/Unlocked indicator
void LockIndicator(bool locked, const char* label);

// ============================================================================
// Spacing and Alignment
// ============================================================================

void VerticalSpacing(float pixels = 8.0f);
void HorizontalSpacing(float pixels = 8.0f);
void CenterText(const char* text);
void RightAlign(float width);

// ============================================================================
// Animation Helpers
// ============================================================================

// Pulsing alpha animation (for loading indicators, etc.)
float GetPulseAlpha(float speed = 1.0f);

// Fade-in animation (for panel transitions)
float GetFadeIn(float duration = 0.3f);

// Apply pulsing effect to next widget
void PushPulseEffect(float speed = 1.0f);
void PopPulseEffect();

// Loading spinner (animated circle)
void LoadingSpinner(const char* label = nullptr, float radius = 10.0f);

// ============================================================================
// Responsive Layout Helpers
// ============================================================================

// Get responsive width based on available space
float GetResponsiveWidth(float min_width, float max_width, float ratio = 0.5f);

// Auto-fit table columns
void SetupResponsiveColumns(int count, float min_col_width = 100.0f);

// Responsive two-column layout
void BeginTwoColumns(const char* id, float split_ratio = 0.6f);
void SwitchColumn();
void EndTwoColumns();

// ============================================================================
// Input Helpers (complement existing gui::InputHex functions)
// ============================================================================

// Labeled hex input with automatic formatting
bool LabeledInputHex(const char* label, uint8_t* value);
bool LabeledInputHex(const char* label, uint16_t* value);

// Combo with icon
bool IconCombo(const char* icon, const char* label, int* current,
               const char* const items[], int count);

// Helper to create consistent card titles
std::string MakePanelTitle(const std::string& title);

// ============================================================================
// Shared UX Micro-Primitives
// ============================================================================

// Show a tooltip on the previous item even when it is disabled.
void DisabledTooltip(const char* reason);

// Guard for editor-level keyboard shortcuts so active text inputs, open
// popups, or unfocused windows do not hijack keystrokes.
struct EditorKeyGuard {
  static bool CanProcessShortcuts(bool require_window_focused = true);
  static bool IsModifierHeld();
};

// Search input with hint text and an inline clear button when non-empty.
// Safe inside tables and toolbars. Returns true when text changed or cleared.
bool SearchBox(const char* id, char* buffer, size_t buffer_size,
               const char* hint = "Search...", float width = -1.0f);

// Compact "-", "<pct>%", "+" zoom cluster inside IdScope(id).
// Clamps to [min_zoom, max_zoom] and returns true when *zoom changes.
bool ZoomControl(const char* id, float* zoom, float min_zoom = 0.25f,
                 float max_zoom = 8.0f, float step = 0.25f,
                 float default_zoom = 1.0f);

// Compact themed status strip showing save scope and optional secondary detail.
void SaveScopeBanner(const char* scope_label, const char* detail = nullptr);

// ============================================================================
// Baseline Alignment & Tabular Readouts
// ============================================================================

// Aligns a Material icon and proportional label onto a shared baseline
// (optionally calling ImGui::AlignTextToFramePadding() so they match adjacent
// buttons, inputs, or hex badges). Safe no-op without an active ImGui window.
void AlignIconLabelBaseline(const char* icon, const char* label,
                            SemanticColor color = SemanticColor::OnSurface,
                            bool align_to_frame_padding = true);

// Renders an optional Material icon + proportional label followed by a
// theme-compliant monospace/tabular hex or numeric badge aligned to the same
// frame-padded baseline. Safe no-op without an active ImGui window.
void DrawAlignedHexBadge(const char* value, const char* label = nullptr,
                         const char* icon = nullptr,
                         SemanticColor accent = SemanticColor::Info);

// Renders an optional Material icon + proportional label + inline monospace
// tabular value (for live coordinates, offsets, and counters) on one baseline.
// Safe no-op without an active ImGui window.
void DrawAlignedTabularReadout(
    const char* icon, const char* label, const char* value,
    SemanticColor label_color = SemanticColor::OnSurfaceVariant,
    SemanticColor value_color = SemanticColor::OnSurface);

}  // namespace gui
}  // namespace yaze

#endif  // YAZE_APP_GUI_UI_HELPERS_H
