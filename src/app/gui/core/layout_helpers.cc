#include "app/gui/core/layout_helpers.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && TARGET_OS_IOS == 1
#include "app/platform/ios/ios_platform_state.h"
#endif

namespace yaze {
namespace gui {

namespace {

// BeginTableWithTheming() pushes exactly this many entries on every path, so
// EndTableWithTheming() can pop them without knowing the caller's flags.
constexpr int kThemedTableColorCount = 5;
constexpr int kThemedTableVarCount = 1;
constexpr int kCardColorCount = 2;
constexpr int kCardVarCount = 3;

float LiveFontSize() {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx == nullptr) {
    return 13.0f;
  }
  if (ctx->WithinFrameScope && ImGui::GetFontSize() > 0.0f) {
    return ImGui::GetFontSize();
  }
  const float base = (ImGui::GetStyle().FontSizeBase > 0.0f)
                         ? ImGui::GetStyle().FontSizeBase
                         : 13.0f;
  return base * GetEffectiveUiScale();
}

}  // namespace

std::string ColumnLabel(absl::string_view text, absl::string_view stable_id) {
  return absl::StrCat(text, "###", stable_id);
}

// Core sizing functions
float LayoutHelpers::GetStandardWidgetHeight() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 24.0f;
  }
  const auto& theme = GetTheme();
  const float frame_h = ImGui::GetFrameHeight();
  const float themed =
      LiveFontSize() * theme.widget_height_multiplier * theme.compact_factor;
  return std::max(frame_h, themed);
}

float LayoutHelpers::GetStandardSpacing() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 6.0f;
  }
  const auto& theme = GetTheme();
  return LiveFontSize() * 0.5f * theme.spacing_multiplier *
         theme.compact_factor;
}

float LayoutHelpers::GetToolbarHeight() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 32.0f;
  }
  const auto& theme = GetTheme();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float min_frame_toolbar =
      ImGui::GetFrameHeight() + style.FramePadding.y * 2.0f;
  const float themed =
      LiveFontSize() * theme.toolbar_height_multiplier * theme.compact_factor;
  return std::max(min_frame_toolbar, themed);
}

float LayoutHelpers::GetPanelPadding() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 6.5f;
  }
  const auto& theme = GetTheme();
  return LiveFontSize() * 0.5f * theme.panel_padding_multiplier *
         theme.compact_factor;
}

float LayoutHelpers::GetStandardInputWidth() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 104.0f;
  }
  const auto& theme = GetTheme();
  return LiveFontSize() * 8.0f * theme.input_width_multiplier *
         theme.compact_factor;
}

float LayoutHelpers::GetHexInputWidth() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 52.0f;
  }
  return LiveFontSize() * 4.0f * GetTheme().compact_factor;
}

float LayoutHelpers::GetComboWidth() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 78.0f;
  }
  return LiveFontSize() * 6.0f * GetTheme().input_width_multiplier *
         GetTheme().compact_factor;
}

float LayoutHelpers::GetSliderWidth() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 65.0f;
  }
  return LiveFontSize() * 5.0f * GetTheme().input_width_multiplier *
         GetTheme().compact_factor;
}

float LayoutHelpers::GetCompactInputWidth() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 39.0f;
  }
  return LiveFontSize() * 3.0f * GetTheme().compact_factor;
}

float LayoutHelpers::GetButtonPadding() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 4.0f;
  }
  const auto& theme = GetTheme();
  return LiveFontSize() * 0.3f * theme.button_padding_multiplier *
         theme.compact_factor;
}

float LayoutHelpers::GetTableRowHeight() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 20.0f;
  }
  const auto& theme = GetTheme();
  const float themed =
      LiveFontSize() * theme.table_row_height_multiplier * theme.compact_factor;
  return std::max(ImGui::GetFrameHeight(), themed);
}

float LayoutHelpers::GetCanvasToolbarHeight() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 32.0f;
  }
  const auto& theme = GetTheme();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float min_frame_toolbar =
      ImGui::GetFrameHeight() + style.FramePadding.y * 2.0f;
  const float themed =
      LiveFontSize() * theme.canvas_toolbar_multiplier * theme.compact_factor;
  return std::max(min_frame_toolbar, themed);
}

LayoutHelpers::SafeAreaInsets LayoutHelpers::GetSafeAreaInsets() {
  SafeAreaInsets insets{};
#if defined(__APPLE__) && TARGET_OS_IOS == 1
  const auto ios_insets = ::yaze::platform::ios::GetSafeAreaInsets();
  insets.left = ios_insets.left;
  insets.right = ios_insets.right;
  insets.top = ios_insets.top;
  insets.bottom = ios_insets.bottom;
#else
  // Desktop (macOS, Linux, Windows): no safe area insets needed.
  // DisplaySafeAreaPadding default (3px) is meant for mobile notch, not desktop.
  insets = {};
#endif
  return insets;
}

float LayoutHelpers::GetTopInset() {
  float top = GetSafeAreaInsets().top;
#if defined(__APPLE__) && TARGET_OS_IOS == 1
  top = std::max(top, ::yaze::platform::ios::GetOverlayTopInset());
#endif
  return top;
}

bool LayoutHelpers::IsTouchDevice() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return false;
  }
  ImGuiIO& io = ImGui::GetIO();
  return (io.ConfigFlags & ImGuiConfigFlags_IsTouchScreen) != 0;
}

float LayoutHelpers::GetMinTouchTarget() {
  return IsTouchDevice() ? std::max(44.0f, ScaledPx(44.0f)) : 0.0f;
}

float LayoutHelpers::GetTouchSafeWidgetHeight() {
  return std::max(GetStandardWidgetHeight(), GetMinTouchTarget());
}

LayoutHelpers::WindowClampResult LayoutHelpers::ClampWindowToRect(
    const ImVec2& pos, const ImVec2& size, const ImVec2& rect_pos,
    const ImVec2& rect_size, float min_visible) {
  WindowClampResult result{pos, false};

  if (rect_size.x <= 0.0f || rect_size.y <= 0.0f) {
    return result;
  }

  const float max_visible_x = std::max(1.0f, size.x - 1.0f);
  const float max_visible_y = std::max(1.0f, size.y - 1.0f);
  float min_visible_x = std::min(min_visible, max_visible_x);
  float min_visible_y = std::min(min_visible, max_visible_y);

  // Avoid impossible constraints on tiny viewports.
  min_visible_x = std::min(min_visible_x, rect_size.x * 0.5f);
  min_visible_y = std::min(min_visible_y, rect_size.y * 0.5f);

  const float min_x = rect_pos.x + min_visible_x - size.x;
  const float max_x = rect_pos.x + rect_size.x - min_visible_x;
  const float min_y = rect_pos.y + min_visible_y - size.y;
  const float max_y = rect_pos.y + rect_size.y - min_visible_y;

  result.pos.x = std::clamp(pos.x, min_x, max_x);
  result.pos.y = std::clamp(pos.y, min_y, max_y);
  result.clamped = (result.pos.x != pos.x) || (result.pos.y != pos.y);
  return result;
}

// Layout utilities
void LayoutHelpers::BeginPaddedPanel(const char* label, float padding) {
  if (padding < 0.0f) {
    padding = GetPanelPadding();
  }
  ImGui::BeginChild(label, ImVec2(0, 0), ImGuiChildFlags_Borders);
  ImGui::Dummy(ImVec2(padding, padding));
  ImGui::SameLine();
  ImGui::BeginGroup();
  ImGui::Dummy(ImVec2(0, padding));
}

void LayoutHelpers::EndPaddedPanel() {
  ImGui::Dummy(ImVec2(0, GetPanelPadding()));
  ImGui::EndGroup();
  ImGui::SameLine();
  ImGui::Dummy(ImVec2(GetPanelPadding(), 0));
  ImGui::EndChild();
}

bool LayoutHelpers::BeginTableWithTheming(const char* str_id, int columns,
                                          ImGuiTableFlags flags,
                                          const ImVec2& outer_size,
                                          float inner_width) {
  const auto& theme = GetTheme();

  // Apply theme colors to table
  const std::pair<ImGuiCol, ImVec4> table_colors[] = {
      {ImGuiCol_TableHeaderBg, ConvertColorToImVec4(theme.table_header_bg)},
      {ImGuiCol_TableBorderStrong,
       ConvertColorToImVec4(theme.table_border_strong)},
      {ImGuiCol_TableBorderLight,
       ConvertColorToImVec4(theme.table_border_light)},
      {ImGuiCol_TableRowBg, ConvertColorToImVec4(theme.table_row_bg)},
      {ImGuiCol_TableRowBgAlt, ConvertColorToImVec4(theme.table_row_bg_alt)},
  };
  for (const auto& [col_idx, col_val] : table_colors) {
    ImGui::PushStyleColor(col_idx, col_val);
  }

  // Set row height if not overridden by caller. The var is pushed either way
  // (with the unchanged padding when the caller opts out) so the pop count
  // does not depend on flags.
  ImVec2 cell_padding = ImGui::GetStyle().CellPadding;
  if (!(flags & ImGuiTableFlags_NoHostExtendY)) {
    cell_padding.y = GetTableRowHeight() * 0.25f;
  }
  ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, cell_padding);

  if (!ImGui::BeginTable(str_id, columns, flags, outer_size, inner_width)) {
    // Callers skip EndTableWithTheming() when this returns false, so undo
    // the pushes here.
    ImGui::PopStyleVar(kThemedTableVarCount);
    ImGui::PopStyleColor(kThemedTableColorCount);
    return false;
  }
  return true;
}

void LayoutHelpers::EndTableWithTheming() {
  ImGui::EndTable();
  ImGui::PopStyleVar(kThemedTableVarCount);
  ImGui::PopStyleColor(kThemedTableColorCount);
}

void LayoutHelpers::BeginCanvasPanel(const char* label, ImVec2* canvas_size) {
  const auto& theme = GetTheme();

  // Apply theme to canvas container
  ImGui::PushStyleColor(ImGuiCol_ChildBg,
                        ConvertColorToImVec4(theme.editor_background));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));

  if (canvas_size) {
    ImGui::BeginChild(label, *canvas_size, ImGuiChildFlags_Borders);
  } else {
    ImGui::BeginChild(label, ImVec2(0, 0), ImGuiChildFlags_Borders);
  }
}

void LayoutHelpers::EndCanvasPanel() {
  ImGui::EndChild();
  ImGui::PopStyleVar(1);
  ImGui::PopStyleColor(1);
}

bool LayoutHelpers::BeginContentChild(const char* id, const ImVec2& min_size,
                                      bool border, ImGuiWindowFlags flags) {
  const ImVec2 size = GetContentRegionAvailClamped(min_size);
  return ImGui::BeginChild(
      id, size, border ? ImGuiChildFlags_Borders : ImGuiChildFlags_None, flags);
}

bool LayoutHelpers::BeginCard(const char* id, const ImVec2& size, float padding,
                              bool border, ImGuiChildFlags extra_child_flags,
                              ImGuiWindowFlags flags) {
  const auto& theme = GetTheme();
  const ImGuiStyle& style = ImGui::GetStyle();
  const float effective_padding =
      padding >= 0.0f ? padding : std::max(GetPanelPadding(), 8.0f);
  const float rounding = std::max(style.FrameRounding, ScaledPx(6.0f));
  const float border_size =
      border ? std::max(1.0f, style.ChildBorderSize) : 0.0f;

  ImVec4 card_bg = ConvertColorToImVec4(theme.surface);
  if (card_bg.w <= 0.01f) {
    card_bg = ImGui::GetStyleColorVec4(ImGuiCol_ChildBg);
  }
  ImVec4 card_border = ConvertColorToImVec4(theme.agent.panel_border);
  if (card_border.w <= 0.01f) {
    card_border = ConvertColorToImVec4(theme.border);
    card_border.w =
        std::min(card_border.w > 0.0f ? card_border.w : 0.45f, 0.45f);
  }

  const std::pair<ImGuiCol, ImVec4> panel_colors[] = {
      {ImGuiCol_ChildBg, card_bg},
      {ImGuiCol_Border, card_border},
  };
  for (const auto& [col_idx, col_val] : panel_colors) {
    ImGui::PushStyleColor(col_idx, col_val);
  }
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                      ImVec2(effective_padding, effective_padding));
  const std::pair<ImGuiStyleVar, float> panel_scalar_vars[] = {
      {ImGuiStyleVar_ChildRounding, rounding},
      {ImGuiStyleVar_ChildBorderSize, border_size},
  };
  for (const auto& [var_idx, var_val] : panel_scalar_vars) {
    ImGui::PushStyleVar(var_idx, var_val);
  }

  const ImGuiChildFlags child_flags =
      (border ? ImGuiChildFlags_Borders : ImGuiChildFlags_None) |
      extra_child_flags;
  return ImGui::BeginChild(id, size, child_flags, flags);
}

void LayoutHelpers::EndCard() {
  ImGui::EndChild();
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  if (ctx != nullptr && ctx->StyleVarStack.Size >= kCardVarCount) {
    ImGui::PopStyleVar(kCardVarCount);
  }
  if (ctx != nullptr && ctx->ColorStack.Size >= kCardColorCount) {
    ImGui::PopStyleColor(kCardColorCount);
  }
}

LayoutBreakpoint LayoutHelpers::GetResponsiveBreakpoint(float available_width,
                                                        float em_size) {
  const float safe_em =
      (std::isfinite(em_size) && em_size >= 8.0f) ? em_size : 16.0f;
  const float safe_width =
      (std::isfinite(available_width) && available_width > 0.0f)
          ? available_width
          : 0.0f;
  if (safe_width < 42.0f * safe_em) {
    return LayoutBreakpoint::kCompact;
  }
  if (safe_width < 75.0f * safe_em) {
    return LayoutBreakpoint::kStandard;
  }
  return LayoutBreakpoint::kWide;
}

float LayoutHelpers::ComputeResponsiveUiScale(float viewport_width,
                                              float viewport_height,
                                              float dpi_scale,
                                              float user_scale) {
  const float safe_dpi = (std::isfinite(dpi_scale) && dpi_scale > 0.1f)
                             ? std::clamp(dpi_scale, 0.5f, 4.0f)
                             : 1.0f;
  const float safe_user = (std::isfinite(user_scale) && user_scale > 0.1f)
                              ? std::clamp(user_scale, 0.5f, 2.5f)
                              : 1.0f;
  float auto_factor = 1.0f;
  // When OS DPI scaling isn't already >= 1.5x (e.g., unscaled external 4K or
  // QHD/ultrawide displays), gently scale up UI elements so text and controls
  // stay comfortable to read across monitors.
  if (std::isfinite(viewport_width) && std::isfinite(viewport_height) &&
      viewport_width > 0.0f && viewport_height > 0.0f && safe_dpi < 1.5f) {
    if (viewport_width >= 3200.0f && viewport_height >= 1800.0f) {
      auto_factor = std::max(1.0f, 1.35f / safe_dpi);
    } else if (viewport_width >= 2400.0f && viewport_height >= 1300.0f) {
      auto_factor = std::max(1.0f, 1.15f / safe_dpi);
    }
  }
  return std::clamp(safe_user * auto_factor, ThemeManager::kMinInterfaceScale,
                    ThemeManager::kMaxInterfaceScale);
}

bool LayoutHelpers::ShouldUseSplitLayout(float available_width, float em_size,
                                         float split_threshold_em) {
  const float safe_em =
      (std::isfinite(em_size) && em_size >= 8.0f) ? em_size : 16.0f;
  const float threshold =
      (std::isfinite(split_threshold_em) && split_threshold_em > 0.0f)
          ? split_threshold_em
          : 42.0f;
  return std::isfinite(available_width) &&
         available_width >= threshold * safe_em;
}

float LayoutHelpers::ComputeMasterPaneWidth(float available_width,
                                            float em_size, float ratio,
                                            float min_em, float max_em,
                                            float split_threshold_em) {
  if (!ShouldUseSplitLayout(available_width, em_size, split_threshold_em)) {
    return 0.0f;
  }
  const float safe_em =
      (std::isfinite(em_size) && em_size >= 8.0f) ? em_size : 16.0f;
  const float safe_ratio =
      std::isfinite(ratio) ? std::clamp(ratio, 0.15f, 0.65f) : 0.34f;
  const float min_w = std::max(1.0f, min_em) * safe_em;
  const float max_w = std::max(min_w, max_em * safe_em);
  return std::clamp(available_width * safe_ratio, min_w, max_w);
}

int LayoutHelpers::ComputeResponsiveColumns(float available_width,
                                            float min_item_width, float spacing,
                                            int max_columns) {
  const int safe_max = std::max(1, max_columns);
  if (!std::isfinite(available_width) || available_width <= 0.0f ||
      !std::isfinite(min_item_width) || min_item_width <= 0.0f) {
    return 1;
  }
  const float safe_spacing =
      (std::isfinite(spacing) && spacing >= 0.0f) ? spacing : 0.0f;
  const int cols = static_cast<int>((available_width + safe_spacing) /
                                    (min_item_width + safe_spacing));
  return std::clamp(cols, 1, safe_max);
}

// Input field helpers
bool LayoutHelpers::AutoSizedInputField(const char* label, char* buf,
                                        size_t buf_size,
                                        ImGuiInputTextFlags flags) {
  ImGui::SetNextItemWidth(GetStandardInputWidth());
  return ImGui::InputText(label, buf, buf_size, flags);
}

bool LayoutHelpers::AutoSizedInputInt(const char* label, int* v, int step,
                                      int step_fast,
                                      ImGuiInputTextFlags flags) {
  ImGui::SetNextItemWidth(GetStandardInputWidth());
  return ImGui::InputInt(label, v, step, step_fast, flags);
}

bool LayoutHelpers::AutoSizedInputFloat(const char* label, float* v, float step,
                                        float step_fast, const char* format,
                                        ImGuiInputTextFlags flags) {
  ImGui::SetNextItemWidth(GetStandardInputWidth());
  return ImGui::InputFloat(label, v, step, step_fast, format, flags);
}

// Input preset functions for common patterns
bool LayoutHelpers::InputHexRow(const char* label, uint8_t* data) {
  float input_width = GetHexInputWidth();

  ImGui::AlignTextToFramePadding();
  ImGui::Text("%s", label);
  ImGui::SameLine();

  // Use theme-aware input width for hex byte (2 chars + controls)
  ImGui::SetNextItemWidth(input_width);

  char buf[8];
  snprintf(buf, sizeof(buf), "%02X", *data);

  bool changed = ImGui::InputText(
      ("##" + std::string(label)).c_str(), buf, sizeof(buf),
      ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_AutoSelectAll);

  if (changed) {
    unsigned int temp;
    if (sscanf(buf, "%X", &temp) == 1) {
      *data = static_cast<uint8_t>(temp & 0xFF);
    }
  }

  return changed;
}

bool LayoutHelpers::InputHexRow(const char* label, uint16_t* data) {
  float input_width = GetHexInputWidth() * 1.2f;  // Hex word slightly wider

  ImGui::AlignTextToFramePadding();
  ImGui::Text("%s", label);
  ImGui::SameLine();

  // Use theme-aware input width for hex word (4 chars + controls)
  ImGui::SetNextItemWidth(input_width);

  char buf[8];
  snprintf(buf, sizeof(buf), "%04X", *data);

  bool changed = ImGui::InputText(
      ("##" + std::string(label)).c_str(), buf, sizeof(buf),
      ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_AutoSelectAll);

  if (changed) {
    unsigned int temp;
    if (sscanf(buf, "%X", &temp) == 1) {
      *data = static_cast<uint16_t>(temp & 0xFFFF);
    }
  }

  return changed;
}

bool LayoutHelpers::InputToolbarField(const char* label, char* buf,
                                      size_t buf_size) {
  // Compact input field for toolbars
  float compact_width =
      GetStandardInputWidth() * 0.8f * GetTheme().compact_factor;
  ImGui::SetNextItemWidth(compact_width);

  return ImGui::InputText(label, buf, buf_size,
                          ImGuiInputTextFlags_AutoSelectAll);
}

// Toolbar helpers
void LayoutHelpers::BeginToolbar(const char* label) {
  const auto& theme = GetTheme();
  ImGui::PushStyleColor(ImGuiCol_ChildBg,
                        ConvertColorToImVec4(theme.menu_bar_bg));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                      ImVec2(GetButtonPadding(), GetButtonPadding()));

  // Ensure the toolbar is tall enough to fit standard widgets without clipping,
  // especially at higher DPI or with larger icon glyphs. Use touch-safe height
  // so iOS toolbars meet the 44px Apple HIG minimum.
  const float min_height = (GetTouchSafeWidgetHeight() + ScaledPx(6.0f)) +
                           (GetButtonPadding() * 2.0f) + ScaledPx(2.0f);
  const float height = std::max(GetToolbarHeight(), min_height);

  ImGui::BeginChild(
      label, ImVec2(0, height), ImGuiChildFlags_Borders,
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

void LayoutHelpers::EndToolbar() {
  ImGuiContext* ctx = ImGui::GetCurrentContext();
  const bool has_child_window =
      ctx != nullptr && ctx->CurrentWindow != nullptr &&
      ((ctx->CurrentWindow->Flags & ImGuiWindowFlags_ChildWindow) != 0);

  // Guard against scope recovery edge-cases where the current window stack has
  // already been unwound before toolbar teardown.
  if (has_child_window) {
    ImGui::EndChild();
  }

  if (ctx != nullptr && ctx->StyleVarStack.Size > 0) {
    ImGui::PopStyleVar(1);
  }
  if (ctx != nullptr && ctx->ColorStack.Size > 0) {
    ImGui::PopStyleColor(1);
  }
}

void LayoutHelpers::ToolbarSeparator() {
  ImGui::SameLine();
  ImGui::Dummy(ImVec2(GetStandardSpacing(), 0));
  ImGui::SameLine();
  ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
  ImGui::SameLine();
  ImGui::Dummy(ImVec2(GetStandardSpacing(), 0));
  ImGui::SameLine();
}

bool LayoutHelpers::ToolbarButton(const char* label, const ImVec2& size) {
  const float min_touch = GetMinTouchTarget();
  ImVec2 effective_size = size;
  if (min_touch > 0.0f) {
    effective_size.x = std::max(effective_size.x, min_touch);
    effective_size.y = std::max(effective_size.y, min_touch);
  }
  StyleVarGuard padding_guard(ImGuiStyleVar_FramePadding,
                              ImVec2(GetButtonPadding(), GetButtonPadding()));
  return ImGui::Button(label, effective_size);
}

// Common layout patterns
void LayoutHelpers::PropertyRow(const char* label,
                                std::function<void()> widget_callback) {
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);
  ImGui::AlignTextToFramePadding();
  ImGui::Text("%s", label);
  ImGui::TableSetColumnIndex(1);
  ImGui::SetNextItemWidth(-1);
  widget_callback();
}

void LayoutHelpers::SectionHeader(const char* label) {
  const auto& theme = GetTheme();
  StyleColorGuard text_color(ImGuiCol_Text, ConvertColorToImVec4(theme.accent));
  ImGui::SeparatorText(label);
}

void LayoutHelpers::HelpMarker(const char* desc) {
  TextMutedUnformatted("(?)");
  if (ImGui::BeginItemTooltip()) {
    TextWrapScope wrap_scope(ImGui::GetFontSize() * 35.0f);
    ImGui::TextUnformatted(desc);
    ImGui::EndTooltip();
  }
}

}  // namespace gui
}  // namespace yaze
