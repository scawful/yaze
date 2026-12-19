#include "app/gui/core/ui_helpers.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

#include "absl/strings/str_format.h"
#include "app/gui/core/color.h"
#include "app/gui/core/font_roles.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze {
namespace gui {

// ============================================================================
// Theme and Semantic Colors
// ============================================================================

ImVec4 ResolveSemanticColor(SemanticColor color) {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  switch (color) {
    case SemanticColor::Primary:
      return ConvertColorToImVec4(theme.primary);
    case SemanticColor::Secondary:
      return ConvertColorToImVec4(theme.secondary);
    case SemanticColor::Disabled:
      return ConvertColorToImVec4(theme.text_disabled);
    case SemanticColor::Error:
      return ConvertColorToImVec4(theme.error);
    case SemanticColor::Warning:
      return ConvertColorToImVec4(theme.warning);
    case SemanticColor::Success:
      return ConvertColorToImVec4(theme.success);
    case SemanticColor::Info:
      return ConvertColorToImVec4(theme.info);
    case SemanticColor::OnSurface:
      return ConvertColorToImVec4(theme.text_primary);
    case SemanticColor::OnSurfaceVariant:
      return ConvertColorToImVec4(theme.text_secondary);
  }
  return ConvertColorToImVec4(theme.text_primary);
}

ImVec4 GetThemeColor(ImGuiCol idx) {
  return ImGui::GetStyle().Colors[idx];
}

ImVec4 GetSuccessColor() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  return ConvertColorToImVec4(theme.success);
}

ImVec4 GetWarningColor() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  return ConvertColorToImVec4(theme.warning);
}

ImVec4 GetErrorColor() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  return ConvertColorToImVec4(theme.error);
}

ImVec4 GetInfoColor() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  return ConvertColorToImVec4(theme.info);
}

ImVec4 GetAccentColor() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  return ConvertColorToImVec4(theme.accent);
}

ImVec4 GetDisabledColor() {
  return ResolveSemanticColor(SemanticColor::Disabled);
}

// Entity/Map marker colors (from current theme)
ImVec4 GetEntranceColor() {
  return ConvertColorToImVec4(
      ThemeManager::Get().GetCurrentTheme().entrance_color);
}

ImVec4 GetExitColor() {
  return ConvertColorToImVec4(ThemeManager::Get().GetCurrentTheme().exit_color);
}

ImVec4 GetItemColor() {
  return ConvertColorToImVec4(ThemeManager::Get().GetCurrentTheme().item_color);
}

ImVec4 GetSpriteColor() {
  return ConvertColorToImVec4(
      ThemeManager::Get().GetCurrentTheme().sprite_color);
}

ImVec4 GetSelectedColor() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  return ConvertColorToImVec4(theme.accent);
}

ImVec4 GetLockedColor() {
  return GetWarningColor();
}

// Status colors
ImVec4 GetVanillaRomColor() {
  return GetWarningColor();  // Yellow from theme
}

ImVec4 GetCustomRomColor() {
  return GetSuccessColor();  // Green from theme
}

ImVec4 GetModifiedColor() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  return ConvertColorToImVec4(theme.accent);
}

// ============================================================================
// Colored Text Shortcuts
// ============================================================================

void ColoredText(const char* text, const ImVec4& color) {
  StyleColorGuard text_guard(ImGuiCol_Text, color);
  ImGui::TextUnformatted(text);
}

void ColoredTextF(const ImVec4& color, const char* fmt, ...) {
  StyleColorGuard text_guard(ImGuiCol_Text, color);
  va_list args;
  va_start(args, fmt);
  ImGui::TextV(fmt, args);
  va_end(args);
}

void ThemedText(const char* text, SemanticColor color) {
  ColoredText(text, ResolveSemanticColor(color));
}

void ThemedTextF(SemanticColor color, const char* fmt, ...) {
  StyleColorGuard text_guard(ImGuiCol_Text, ResolveSemanticColor(color));
  va_list args;
  va_start(args, fmt);
  ImGui::TextV(fmt, args);
  va_end(args);
}

void TextMuted(const char* fmt, ...) {
  StyleColorGuard text_guard(
      ImGuiCol_Text, ResolveSemanticColor(SemanticColor::OnSurfaceVariant));
  va_list args;
  va_start(args, fmt);
  ImGui::TextV(fmt, args);
  va_end(args);
}

void TextMutedUnformatted(const char* text) {
  if (text == nullptr) {
    return;
  }
  StyleColorGuard text_guard(
      ImGuiCol_Text, ResolveSemanticColor(SemanticColor::OnSurfaceVariant));
  ImGui::TextUnformatted(text);
}

void TextMutedWrapped(const char* fmt, ...) {
  StyleColorGuard text_guard(
      ImGuiCol_Text, ResolveSemanticColor(SemanticColor::OnSurfaceVariant));
  TextWrapScope wrap_scope(0.0f);
  va_list args;
  va_start(args, fmt);
  ImGui::TextV(fmt, args);
  va_end(args);
}

// ============================================================================
// Button Color Sets
// ============================================================================

ButtonColorSet GetPrimaryButtonColors() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  ImVec4 base = ConvertColorToImVec4(theme.primary);
  return {
      base,
      ImVec4(base.x * 1.2f, base.y * 1.2f, base.z * 1.2f, base.w),
      ImVec4(base.x * 0.8f, base.y * 0.8f, base.z * 0.8f, base.w),
  };
}

ButtonColorSet GetDangerButtonColors() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  ImVec4 base = ConvertColorToImVec4(theme.error);
  return {
      base,
      ImVec4(base.x * 1.2f, base.y * 1.2f, base.z * 1.2f, base.w),
      ImVec4(base.x * 0.8f, base.y * 0.8f, base.z * 0.8f, base.w),
  };
}

ButtonColorSet GetSuccessButtonColors() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  ImVec4 base = ConvertColorToImVec4(theme.success);
  return {
      base,
      ImVec4(base.x * 1.2f, base.y * 1.2f, base.z * 1.2f, base.w),
      ImVec4(base.x * 0.8f, base.y * 0.8f, base.z * 0.8f, base.w),
  };
}

ButtonColorSet GetWarningButtonColors() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  ImVec4 base = ConvertColorToImVec4(theme.warning);
  return {
      base,
      ImVec4(base.x * 1.2f, base.y * 1.2f, base.z * 1.2f, base.w),
      ImVec4(base.x * 0.8f, base.y * 0.8f, base.z * 0.8f, base.w),
  };
}

// ============================================================================
// Themed Separator
// ============================================================================

void ThemedSeparator() {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  StyleColorGuard sep_guard(ImGuiCol_Separator,
                            ConvertColorToImVec4(theme.border));
  ImGui::Separator();
}

// ============================================================================
// Layout Helpers
// ============================================================================

void BeginField(const char* label, float label_width) {
  ImGui::BeginGroup();
  if (label_width > 0.0f) {
    ImGui::Text("%s:", label);
    ImGui::SameLine(label_width);
  } else {
    ImGui::TextUnformatted(label);
    ImGui::SameLine();
  }
  ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
}

void EndField() {
  ImGui::PopItemWidth();
  ImGui::EndGroup();
}

bool BeginPropertyTable(const char* id, int columns,
                        ImGuiTableFlags extra_flags) {
  ImGuiTableFlags flags =
      ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit | extra_flags;
  if (ImGui::BeginTable(id, columns, flags)) {
    ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 150);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
    return true;
  }
  return false;
}

void EndPropertyTable() {
  ImGui::EndTable();
}

void PropertyRow(const char* label, const char* value) {
  ImGui::TableNextColumn();
  ImGui::Text("%s", label);
  ImGui::TableNextColumn();
  ImGui::TextWrapped("%s", value);
}

void PropertyRow(const char* label, int value) {
  ImGui::TableNextColumn();
  ImGui::Text("%s", label);
  ImGui::TableNextColumn();
  ImGui::Text("%d", value);
}

void PropertyRowHex(const char* label, uint8_t value) {
  ImGui::TableNextColumn();
  ImGui::Text("%s", label);
  ImGui::TableNextColumn();
  ScopedTabularFont tabular_font;
  ImGui::Text(tr("0x%02X"), value);
}

void PropertyRowHex(const char* label, uint16_t value) {
  ImGui::TableNextColumn();
  ImGui::Text("%s", label);
  ImGui::TableNextColumn();
  ScopedTabularFont tabular_font;
  ImGui::Text(tr("0x%04X"), value);
}

void SectionHeader(const char* icon, const char* label, const ImVec4& color) {
  ImGui::TextColored(color, "%s %s", icon, label);
  ImGui::Separator();
}

// ============================================================================
// Common Widget Patterns
// ============================================================================

bool IconButton(const char* icon, const char* label, const ImVec2& size) {
  std::string button_text = std::string(icon) + " " + std::string(label);
  return ImGui::Button(button_text.c_str(), size);
}

bool IconButton(const char* icon, const char* tooltip) {
  bool clicked = false;
  {
    StyleColorGuard btn_guard(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    clicked = ImGui::Button(icon);
  }

  if (tooltip && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tooltip);
  }
  return clicked;
}

bool ColoredButton(const char* label, ButtonType type, const ImVec2& size) {
  ImVec4 color;
  switch (type) {
    case ButtonType::Success:
      color = GetSuccessColor();
      break;
    case ButtonType::Warning:
      color = GetWarningColor();
      break;
    case ButtonType::Error:
      color = GetErrorColor();
      break;
    case ButtonType::Info:
      color = GetInfoColor();
      break;
    default:
      color = GetThemeColor(ImGuiCol_Button);
      break;
  }

  StyleColorGuard btn_colors({
      {ImGuiCol_Button, color},
      {ImGuiCol_ButtonHovered,
       ImVec4(color.x * 1.2f, color.y * 1.2f, color.z * 1.2f, color.w)},
      {ImGuiCol_ButtonActive,
       ImVec4(color.x * 0.8f, color.y * 0.8f, color.z * 0.8f, color.w)},
  });

  return ImGui::Button(label, size);
}

bool StyledButton(const char* label, const ImVec4& color, const ImVec2& size) {
  StyleColorGuard btn_colors({
      {ImGuiCol_Button, color},
      {ImGuiCol_ButtonHovered,
       ImVec4(color.x * 1.2f, color.y * 1.2f, color.z * 1.2f, color.w)},
      {ImGuiCol_ButtonActive,
       ImVec4(color.x * 0.8f, color.y * 0.8f, color.z * 0.8f, color.w)},
  });

  return ImGui::Button(label, size);
}

bool ToggleIconButton(const char* icon_on, const char* icon_off, bool* state,
                      const char* tooltip) {
  const char* icon = *state ? icon_on : icon_off;
  ImVec4 color = *state ? GetSuccessColor() : GetThemeColor(ImGuiCol_Button);

  bool result = false;
  {
    StyleColorGuard btn_guard(ImGuiCol_Button, color);
    result = ImGui::SmallButton(icon);
  }

  if (result)
    *state = !*state;

  if (tooltip && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tooltip);
  }

  return result;
}

bool ToggleButton(const char* label, bool active, const ImVec2& size) {
  std::optional<StyleColorGuard> btn_colors;
  if (active) {
    btn_colors.emplace(std::initializer_list<StyleColorGuard::Entry>{
        {ImGuiCol_Button, GetAccentColor()},
        {ImGuiCol_ButtonHovered, GetAccentColor()},
        {ImGuiCol_ButtonActive, GetAccentColor()},
    });
  }

  return ImGui::Button(label, size);
}

void HelpMarker(const char* desc) {
  TextMutedUnformatted(ICON_MD_HELP_OUTLINE);
  if (ImGui::IsItemHovered()) {
    ImGui::BeginTooltip();
    TextWrapScope wrap_scope(ImGui::GetFontSize() * 35.0f);
    ImGui::TextUnformatted(desc);
    ImGui::EndTooltip();
  }
}

void SeparatorText(const char* label) {
  ImGui::SeparatorText(label);
}

void StatusBadge(const char* text, ButtonType type, const char* icon) {
  if (ImGui::GetCurrentContext() == nullptr || text == nullptr) {
    return;
  }

  ImVec4 accent;
  const char* default_icon = ICON_MD_LABEL;
  switch (type) {
    case ButtonType::Success:
      accent = GetSuccessColor();
      default_icon = ICON_MD_CHECK_CIRCLE;
      break;
    case ButtonType::Warning:
      accent = GetWarningColor();
      default_icon = ICON_MD_WARNING;
      break;
    case ButtonType::Error:
      accent = GetErrorColor();
      default_icon = ICON_MD_ERROR;
      break;
    case ButtonType::Info:
      accent = GetInfoColor();
      default_icon = ICON_MD_INFO;
      break;
    default:
      accent = ResolveSemanticColor(SemanticColor::OnSurfaceVariant);
      default_icon = ICON_MD_LABEL;
      break;
  }
  const char* effective_icon = (icon != nullptr) ? icon : default_icon;

  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  const ImVec4 win_bg =
      CompositeColor(ImGui::GetStyleColorVec4(ImGuiCol_WindowBg),
                     ConvertColorToImVec4(theme.background.WithAlpha(1.0f)));
  const ImVec4 pill_bg =
      CompositeColor(ImVec4(accent.x, accent.y, accent.z, 0.16f), win_bg);
  const ImVec4 pill_border(accent.x, accent.y, accent.z, 0.52f);

  ImVec4 fg(accent.x, accent.y, accent.z, 1.0f);
  if (ContrastRatio(fg, pill_bg) < 4.5f) {
    fg = TextColorForFill(pill_bg, fg, ImGui::GetStyleColorVec4(ImGuiCol_Text),
                          ConvertColorToImVec4(theme.text_primary),
                          ImVec4(0.08f, 0.08f, 0.10f, 1.0f),
                          ImVec4(0.96f, 0.96f, 0.98f, 1.0f));
  }

  const ImGuiStyle& style = ImGui::GetStyle();
  const float pad_x = std::max(style.FramePadding.x, 7.0f);
  const float pad_y = std::max(style.FramePadding.y * 0.55f, 2.5f);
  const bool has_icon = effective_icon != nullptr && effective_icon[0] != '\0';
  const bool has_text = text[0] != '\0';
  const float icon_gap =
      (has_icon && has_text) ? style.ItemInnerSpacing.x : 0.0f;
  const ImVec2 icon_size =
      has_icon ? ImGui::CalcTextSize(effective_icon) : ImVec2(0.0f, 0.0f);
  const ImVec2 text_size =
      has_text ? ImGui::CalcTextSize(text) : ImVec2(0.0f, 0.0f);
  const float content_h =
      std::max({icon_size.y, text_size.y, ImGui::GetTextLineHeight()});
  const float pill_w = pad_x * 2.0f + icon_size.x + icon_gap + text_size.x;
  const float pill_h = content_h + pad_y * 2.0f;

  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(pill_w, pill_h));
  const ImVec2 rect_max(origin.x + pill_w, origin.y + pill_h);
  if (!ImGui::IsRectVisible(origin, rect_max)) {
    return;
  }

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const float rounding = pill_h * 0.5f;
  draw_list->AddRectFilled(origin, rect_max, ImGui::GetColorU32(pill_bg),
                           rounding);
  draw_list->AddRect(origin, rect_max, ImGui::GetColorU32(pill_border),
                     rounding);

  ImFont* font = ImGui::GetFont();
  const float font_size = ImGui::GetFontSize();
  const ImU32 fg_u32 = ImGui::GetColorU32(fg);
  float cursor_x = origin.x + pad_x;
  if (has_icon) {
    const float icon_y = origin.y + (pill_h - icon_size.y) * 0.5f;
    draw_list->AddText(font, font_size, ImVec2(cursor_x, icon_y), fg_u32,
                       effective_icon);
    cursor_x += icon_size.x + icon_gap;
  }
  if (has_text) {
    const float text_y = origin.y + (pill_h - text_size.y) * 0.5f;
    draw_list->AddText(font, font_size, ImVec2(cursor_x, text_y), fg_u32, text);
  }
}

// ============================================================================
// Editor-Specific Patterns
// ============================================================================

void BeginCanvasContainer(const char* id, bool scrollable) {
  ImGuiWindowFlags flags = scrollable ? ImGuiWindowFlags_AlwaysVerticalScrollbar
                                      : ImGuiWindowFlags_None;
  ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_Borders, flags);
}

void EndCanvasContainer() {
  ImGui::EndChild();
}

bool EditorTabItem(const char* icon, const char* label, bool* p_open) {
  char tab_label[256];
  snprintf(tab_label, sizeof(tab_label), "%s %s", icon, label);
  return ImGui::BeginTabItem(tab_label, p_open);
}

bool ConfirmationDialog(const char* id, const char* title, const char* message,
                        const char* confirm_text, const char* cancel_text) {
  bool confirmed = false;

  if (ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("%s", title);
    ImGui::Separator();
    ImGui::TextWrapped("%s", message);
    ImGui::Separator();

    if (ColoredButton(confirm_text, ButtonType::Warning, ImVec2(120, 0))) {
      confirmed = true;
      ImGui::CloseCurrentPopup();
    }

    ImGui::SameLine();
    if (ImGui::Button(cancel_text, ImVec2(120, 0))) {
      ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
  }

  return confirmed;
}

// ============================================================================
// Visual Indicators
// ============================================================================

void StatusIndicator(const char* label, bool active, const char* tooltip) {
  ImVec4 color =
      active ? GetSuccessColor() : GetThemeColor(ImGuiCol_TextDisabled);

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  ImVec2 pos = ImGui::GetCursorScreenPos();
  float radius = 5.0f;

  pos.x += radius + 3;
  pos.y += ImGui::GetTextLineHeight() * 0.5f;

  draw_list->AddCircleFilled(pos, radius, ImGui::GetColorU32(color));

  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + radius * 2 + 8);
  ImGui::Text("%s", label);

  if (tooltip && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", tooltip);
  }
}

void RenderProviderBadge(const char* provider) {
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  ImVec4 color = ConvertColorToImVec4(theme.agent.provider_mock);

  if (strcmp(provider, "ollama") == 0) {
    color = ConvertColorToImVec4(theme.agent.provider_ollama);
  } else if (strcmp(provider, "gemini") == 0) {
    color = ConvertColorToImVec4(theme.agent.provider_gemini);
  } else if (strcmp(provider, "anthropic") == 0) {
    color = ConvertColorToImVec4(theme.agent.provider_openai);
  } else if (strcmp(provider, "openai") == 0) {
    color = ConvertColorToImVec4(theme.agent.provider_openai);
  }

  {
    StyleColorGuard text_guard(ImGuiCol_Text, color);
    ImGui::Text("[%s]", provider);
  }
}

void RomVersionBadge(const char* version, bool is_vanilla) {
  ImVec4 color = is_vanilla ? GetWarningColor() : GetSuccessColor();
  const char* icon = is_vanilla ? ICON_MD_INFO : ICON_MD_CHECK_CIRCLE;

  StyleColorGuard text_guard(ImGuiCol_Text, color);
  ImGui::Text("%s %s", icon, version);
}

void LockIndicator(bool locked, const char* label) {
  if (locked) {
    ImGui::TextColored(GetLockedColor(), ICON_MD_LOCK " %s (Locked)", label);
  } else {
    ImGui::Text(ICON_MD_LOCK_OPEN " %s", label);
  }
}

// ============================================================================
// Spacing and Alignment
// ============================================================================

void VerticalSpacing(float pixels) {
  ImGui::Dummy(ImVec2(0, pixels));
}

void HorizontalSpacing(float pixels) {
  ImGui::Dummy(ImVec2(pixels, 0));
  ImGui::SameLine();
}

void CenterText(const char* text) {
  float text_width = ImGui::CalcTextSize(text).x;
  ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - text_width) * 0.5f);
  ImGui::Text("%s", text);
}

void RightAlign(float width) {
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                       ImGui::GetContentRegionAvail().x - width);
}

// ============================================================================
// Animation Helpers
// ============================================================================

float GetPulseAlpha(float speed) {
  return 0.5f +
         0.5f * sinf(static_cast<float>(ImGui::GetTime()) * speed * 2.0f);
}

float GetFadeIn(float duration) {
  static double start_time = 0.0;
  double current_time = ImGui::GetTime();

  if (start_time == 0.0) {
    start_time = current_time;
  }

  float elapsed = static_cast<float>(current_time - start_time);
  float alpha = ImClamp(elapsed / duration, 0.0f, 1.0f);

  // Reset after complete
  if (alpha >= 1.0f) {
    start_time = 0.0;
  }

  return alpha;
}

void PushPulseEffect(float speed) {
  ImGui::PushStyleVar(ImGuiStyleVar_Alpha,
                      ImGui::GetStyle().Alpha * GetPulseAlpha(speed));
}

void PopPulseEffect() {
  ImGui::PopStyleVar();
}

void LoadingSpinner(const char* label, float radius) {
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  ImVec2 pos = ImGui::GetCursorScreenPos();
  pos.x += radius + 4;
  pos.y += radius + 4;

  const float rotation = static_cast<float>(ImGui::GetTime()) * 3.0f;
  const int segments = 16;
  const float thickness = 3.0f;

  const float start_angle = rotation;
  const float end_angle = rotation + IM_PI * 1.5f;

  draw_list->PathArcTo(pos, radius, start_angle, end_angle, segments);
  draw_list->PathStroke(ImGui::GetColorU32(GetAccentColor()), thickness);

  if (label) {
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + radius * 2 + 8);
    ImGui::Text("%s", label);
  } else {
    ImGui::Dummy(ImVec2(radius * 2 + 8, radius * 2 + 8));
  }
}

// ============================================================================
// Responsive Layout Helpers
// ============================================================================

float GetResponsiveWidth(float min_width, float max_width, float ratio) {
  float available = ImGui::GetContentRegionAvail().x;
  float target = available * ratio;

  if (target < min_width)
    return min_width;
  if (target > max_width)
    return max_width;
  return target;
}

void SetupResponsiveColumns(int count, float min_col_width) {
  float available = ImGui::GetContentRegionAvail().x;
  float col_width = available / count;

  if (col_width < min_col_width) {
    col_width = min_col_width;
  }

  for (int i = 0; i < count; ++i) {
    ImGui::TableSetupColumn("##col", ImGuiTableColumnFlags_WidthFixed,
                            col_width);
  }
}

static int g_two_col_table_active = 0;

void BeginTwoColumns(const char* id, float split_ratio) {
  ImGuiTableFlags flags = ImGuiTableFlags_Resizable |
                          ImGuiTableFlags_BordersInnerV |
                          ImGuiTableFlags_SizingStretchProp;

  if (ImGui::BeginTable(id, 2, flags)) {
    float available = ImGui::GetContentRegionAvail().x;
    ImGui::TableSetupColumn("##left", ImGuiTableColumnFlags_None,
                            available * split_ratio);
    ImGui::TableSetupColumn("##right", ImGuiTableColumnFlags_None,
                            available * (1.0f - split_ratio));
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    g_two_col_table_active++;
  }
}

void SwitchColumn() {
  ImGui::TableNextColumn();
}

void EndTwoColumns() {
  ImGui::EndTable();
  g_two_col_table_active--;
}

// ============================================================================
// Input Helpers
// ============================================================================

bool LabeledInputHex(const char* label, uint8_t* value) {
  BeginField(label);
  ItemWidthScope width_scope(60);
  ScopedTabularFont tabular_font;
  bool changed =
      ImGui::InputScalar("##hex", ImGuiDataType_U8, value, nullptr, nullptr,
                         "%02X", ImGuiInputTextFlags_CharsHexadecimal);
  EndField();
  return changed;
}

bool LabeledInputHex(const char* label, uint16_t* value) {
  BeginField(label);
  ItemWidthScope width_scope(80);
  ScopedTabularFont tabular_font;
  bool changed =
      ImGui::InputScalar("##hex", ImGuiDataType_U16, value, nullptr, nullptr,
                         "%04X", ImGuiInputTextFlags_CharsHexadecimal);
  EndField();
  return changed;
}

bool IconCombo(const char* icon, const char* label, int* current,
               const char* const items[], int count) {
  ImGui::Text("%s", icon);
  ImGui::SameLine();
  return ImGui::Combo(label, current, items, count);
}

std::string MakePanelTitle(const std::string& title) {
  return title;
}

// ============================================================================
// Shared UX Micro-Primitives
// ============================================================================

void DisabledTooltip(const char* reason) {
  if (reason && reason[0] != '\0' &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", reason);
  }
}

bool EditorKeyGuard::CanProcessShortcuts(bool require_window_focused) {
  if (ImGui::GetCurrentContext() == nullptr) {
    return false;
  }
  if (ImGui::GetIO().WantTextInput) {
    return false;
  }
  if (ImGui::IsPopupOpen(
          "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
    return false;
  }
  if (require_window_focused) {
    if (ImGui::GetCurrentWindowRead() == nullptr ||
        !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
      return false;
    }
  }
  return true;
}

bool EditorKeyGuard::IsModifierHeld() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return false;
  }
  const ImGuiIO& io = ImGui::GetIO();
  return io.KeyCtrl || io.KeyAlt || io.KeySuper;
}

bool SearchBox(const char* id, char* buffer, size_t buffer_size,
               const char* hint, float width) {
  if (!buffer || buffer_size == 0) {
    return false;
  }

  IdScope scope(id && id[0] != '\0' ? id : "##SearchBox");
  ImGui::BeginGroup();

  const ImGuiStyle& style = ImGui::GetStyle();
  const bool has_text = buffer[0] != '\0';
  const float button_size = ImGui::GetFrameHeight();
  const float clear_reserve =
      has_text ? (button_size + style.ItemInnerSpacing.x) : 0.0f;

  if (width > 0.0f) {
    ImGui::SetNextItemWidth(width);
  } else {
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > clear_reserve + 1.0f) {
      ImGui::SetNextItemWidth(avail - clear_reserve);
    }
  }

  bool changed = ImGui::InputTextWithHint("##input", hint ? hint : "", buffer,
                                          buffer_size);
  if (has_text && ImGui::IsItemActive() &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, /*repeat=*/false)) {
    buffer[0] = '\0';
    changed = true;
  }

  if (has_text) {
    ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
    if (ImGui::Button(ICON_MD_CLOSE "##clear", ImVec2(button_size, 0.0f))) {
      buffer[0] = '\0';
      changed = true;
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("Clear");
    }
  }

  ImGui::EndGroup();
  return changed;
}

bool ZoomControl(const char* id, float* zoom, float min_zoom, float max_zoom,
                 float step, float default_zoom) {
  if (!zoom) {
    return false;
  }

  const float lo = std::min(min_zoom, max_zoom);
  const float hi = std::max(min_zoom, max_zoom);
  const float effective_step = step > 0.0f ? step : 0.25f;
  const float reset_zoom = std::clamp(default_zoom, lo, hi);
  const float previous_zoom = *zoom;
  const float clamped_current = std::clamp(previous_zoom, lo, hi);
  constexpr float kEps = 1e-5f;

  float next_zoom = previous_zoom;
  bool interacted = false;

  IdScope scope(id && id[0] != '\0' ? id : "##ZoomControl");
  ImGui::BeginGroup();

  const ImGuiStyle& style = ImGui::GetStyle();
  const float button_w = ImGui::GetFrameHeight();
  const bool at_min = clamped_current <= lo + kEps;
  const bool at_max = clamped_current >= hi - kEps;

  {
    DisabledScope min_guard(at_min);
    if (ImGui::Button("-", ImVec2(button_w, 0.0f))) {
      next_zoom = std::clamp(clamped_current - effective_step, lo, hi);
      interacted = true;
    }
  }
  DisabledTooltip(at_min ? "Minimum zoom" : "Zoom out");

  ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
  char pct_text[32];
  std::snprintf(pct_text, sizeof(pct_text), "%d%%",
                static_cast<int>(std::lround(clamped_current * 100.0f)));
  char reset_label[48];
  std::snprintf(reset_label, sizeof(reset_label), "%s###reset", pct_text);
  const float pct_w =
      std::max(ImGui::CalcTextSize("800%").x, ImGui::CalcTextSize(pct_text).x) +
      style.FramePadding.x * 2.0f;
  if (ImGui::Button(reset_label, ImVec2(pct_w, 0.0f))) {
    next_zoom = reset_zoom;
    interacted = true;
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Reset zoom to %d%%",
                      static_cast<int>(std::lround(reset_zoom * 100.0f)));
  }

  ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
  {
    DisabledScope max_guard(at_max);
    if (ImGui::Button("+", ImVec2(button_w, 0.0f))) {
      next_zoom = std::clamp(clamped_current + effective_step, lo, hi);
      interacted = true;
    }
  }
  DisabledTooltip(at_max ? "Maximum zoom" : "Zoom in");

  ImGui::EndGroup();

  if (interacted && std::fabs(next_zoom - previous_zoom) > kEps) {
    *zoom = next_zoom;
    return true;
  }
  return false;
}

void SaveScopeBanner(const char* scope_label, const char* detail) {
  if (!ImGui::GetCurrentContext() || !scope_label || scope_label[0] == '\0') {
    return;
  }

  const ImGuiStyle& style = ImGui::GetStyle();
  const ImVec4 bg = GetSurfaceContainerVec4();
  ImVec4 border = ResolveSemanticColor(SemanticColor::Info);
  border.w *= 0.45f;
  const ImVec4 icon_color = ResolveSemanticColor(SemanticColor::Info);
  const ImVec4 label_color = ResolveSemanticColor(SemanticColor::OnSurface);
  const ImVec4 detail_color =
      ResolveSemanticColor(SemanticColor::OnSurfaceVariant);

  const ImVec2 pad(style.FramePadding.x * 1.5f, style.FramePadding.y);
  const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
  const float inner_w = std::max(1.0f, avail_w - pad.x * 2.0f);
  const float gap = style.ItemInnerSpacing.x;
  const ImVec2 icon_size = ImGui::CalcTextSize(ICON_MD_SAVE);
  const ImVec2 label_size = ImGui::CalcTextSize(scope_label);
  const float header_w = icon_size.x + gap + label_size.x;
  const float line_h = std::max(icon_size.y, label_size.y);

  const bool has_detail = detail != nullptr && detail[0] != '\0';
  bool inline_detail = false;
  float detail_h = 0.0f;
  if (has_detail) {
    const ImVec2 detail_size = ImGui::CalcTextSize(detail);
    if (header_w + style.ItemSpacing.x + detail_size.x <= inner_w) {
      inline_detail = true;
      detail_h = detail_size.y;
    } else {
      detail_h = ImGui::CalcTextSize(detail, nullptr, false, inner_w).y;
    }
  }

  const float content_h =
      has_detail
          ? (inline_detail ? std::max(line_h, detail_h)
                           : line_h + style.ItemSpacing.y * 0.5f + detail_h)
          : line_h;
  const float total_h = content_h + pad.y * 2.0f;

  const ImVec2 origin = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(avail_w, total_h));
  const ImVec2 rect_max(origin.x + avail_w, origin.y + total_h);
  if (!ImGui::IsRectVisible(origin, rect_max)) {
    return;
  }

  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  draw_list->AddRectFilled(origin, rect_max, ImGui::GetColorU32(bg),
                           style.FrameRounding);
  draw_list->AddRect(origin, rect_max, ImGui::GetColorU32(border),
                     style.FrameRounding, 1.0f);

  ImFont* font = ImGui::GetFont();
  const float font_size = ImGui::GetFontSize();
  const ImVec2 icon_pos(origin.x + pad.x, origin.y + pad.y);
  const ImVec2 label_pos(icon_pos.x + icon_size.x + gap, origin.y + pad.y);
  draw_list->AddText(font, font_size, icon_pos, ImGui::GetColorU32(icon_color),
                     ICON_MD_SAVE);
  draw_list->AddText(font, font_size, label_pos,
                     ImGui::GetColorU32(label_color), scope_label);
  if (has_detail) {
    if (inline_detail) {
      const ImVec2 detail_pos(label_pos.x + label_size.x + style.ItemSpacing.x,
                              origin.y + pad.y);
      draw_list->AddText(font, font_size, detail_pos,
                         ImGui::GetColorU32(detail_color), detail);
    } else {
      const ImVec2 detail_pos(origin.x + pad.x, origin.y + pad.y + line_h +
                                                    style.ItemSpacing.y * 0.5f);
      draw_list->AddText(font, font_size, detail_pos,
                         ImGui::GetColorU32(detail_color), detail, nullptr,
                         inner_w);
    }
  }
}

// ============================================================================
// Baseline Alignment & Tabular Readouts
// ============================================================================

void AlignIconLabelBaseline(const char* icon, const char* label,
                            SemanticColor color, bool align_to_frame_padding) {
  if (ImGui::GetCurrentContext() == nullptr ||
      ImGui::GetCurrentWindowRead() == nullptr) {
    return;
  }
  const bool has_icon = icon != nullptr && icon[0] != '\0';
  const bool has_label = label != nullptr && label[0] != '\0';
  if (!has_icon && !has_label) {
    return;
  }

  if (align_to_frame_padding) {
    ImGui::AlignTextToFramePadding();
  }

  const ImVec4 text_color = ResolveSemanticColor(color);
  const ImGuiStyle& style = ImGui::GetStyle();
  if (has_icon) {
    ColoredText(icon, text_color);
  }
  if (has_icon && has_label) {
    ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
    if (align_to_frame_padding) {
      ImGui::AlignTextToFramePadding();
    }
  }
  if (has_label) {
    ColoredText(label, text_color);
  }
}

void DrawAlignedHexBadge(const char* value, const char* label, const char* icon,
                         SemanticColor accent) {
  if (ImGui::GetCurrentContext() == nullptr ||
      ImGui::GetCurrentWindowRead() == nullptr || value == nullptr ||
      value[0] == '\0') {
    return;
  }

  const ImGuiStyle& style = ImGui::GetStyle();
  const bool has_icon = icon != nullptr && icon[0] != '\0';
  const bool has_label = label != nullptr && label[0] != '\0';

  ImGui::BeginGroup();
  if (has_icon || has_label) {
    AlignIconLabelBaseline(icon, label, SemanticColor::OnSurfaceVariant,
                           /*align_to_frame_padding=*/true);
    ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
  }

  const ImVec4 accent_col = ResolveSemanticColor(accent);
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  const ImVec4 win_bg =
      CompositeColor(ImGui::GetStyleColorVec4(ImGuiCol_WindowBg),
                     ConvertColorToImVec4(theme.background.WithAlpha(1.0f)));
  const ImVec4 badge_bg = CompositeColor(
      ImVec4(accent_col.x, accent_col.y, accent_col.z, 0.16f), win_bg);
  const ImVec4 badge_border(accent_col.x, accent_col.y, accent_col.z, 0.52f);

  ImVec4 value_col(accent_col.x, accent_col.y, accent_col.z, 1.0f);
  if (ContrastRatio(value_col, badge_bg) < 4.5f) {
    value_col = TextColorForFill(badge_bg, value_col,
                                 ResolveSemanticColor(SemanticColor::OnSurface),
                                 ImGui::GetStyleColorVec4(ImGuiCol_Text),
                                 ConvertColorToImVec4(theme.text_primary),
                                 ConvertColorToImVec4(theme.background));
  }

  {
    ScopedTabularFont tabular_font;
    const ImVec2 text_size = ImGui::CalcTextSize(value);
    const float pad_x = std::max(style.FramePadding.x, 6.0f);
    const float badge_h = std::max(ImGui::GetFrameHeight(),
                                   text_size.y + style.FramePadding.y * 2.0f);
    const float badge_w = text_size.x + pad_x * 2.0f;

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(badge_w, badge_h));
    const ImVec2 rect_max(origin.x + badge_w, origin.y + badge_h);
    if (ImGui::IsRectVisible(origin, rect_max)) {
      ImDrawList* draw_list = ImGui::GetWindowDrawList();
      draw_list->AddRectFilled(origin, rect_max, ImGui::GetColorU32(badge_bg),
                               style.FrameRounding);
      draw_list->AddRect(origin, rect_max, ImGui::GetColorU32(badge_border),
                         style.FrameRounding, 1.0f);
      const ImVec2 text_pos(origin.x + pad_x,
                            origin.y + (badge_h - text_size.y) * 0.5f);
      draw_list->AddText(ImGui::GetFont(), ImGui::GetFontSize(), text_pos,
                         ImGui::GetColorU32(value_col), value);
    }
  }
  ImGui::EndGroup();
}

void DrawAlignedTabularReadout(const char* icon, const char* label,
                               const char* value, SemanticColor label_color,
                               SemanticColor value_color) {
  if (ImGui::GetCurrentContext() == nullptr ||
      ImGui::GetCurrentWindowRead() == nullptr) {
    return;
  }
  const bool has_icon = icon != nullptr && icon[0] != '\0';
  const bool has_label = label != nullptr && label[0] != '\0';
  const bool has_value = value != nullptr && value[0] != '\0';
  if (!has_icon && !has_label && !has_value) {
    return;
  }

  const ImGuiStyle& style = ImGui::GetStyle();
  ImGui::BeginGroup();
  if (has_icon || has_label) {
    AlignIconLabelBaseline(icon, label, label_color,
                           /*align_to_frame_padding=*/true);
  }
  if (has_value) {
    if (has_icon || has_label) {
      ImGui::SameLine(0.0f, style.ItemInnerSpacing.x);
    }
    ScopedTabularFont tabular_font;
    ImGui::AlignTextToFramePadding();
    ColoredText(value, ResolveSemanticColor(value_color));
  }
  ImGui::EndGroup();
}

}  // namespace gui
}  // namespace yaze
