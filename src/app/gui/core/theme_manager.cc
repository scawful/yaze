#include "app/gui/core/theme_manager.h"

#include <algorithm>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gui/animation/animator.h"
#include "app/gui/core/style.h"  // For ColorsYaze function
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/log.h"

namespace yaze {
namespace gui {

namespace {

// Interface scale shared by ThemeManager and Theme. It lives outside the
// singleton because Theme::ApplyDensitySizingToImGui() also runs while
// ThemeManager::Get() is still constructing the instance (an ImGui context
// already exists at startup); calling Get() there re-enters the
// function-local static and aborts.
float g_interface_scale = 1.0f;
float g_applied_font_scale_main = 1.0f;

float SafeFontScaleMain() {
  if (ImGui::GetCurrentContext() == nullptr) {
    return 1.0f;
  }
  const float scale = ImGui::GetStyle().FontScaleMain;
  return (scale > 0.01f && std::isfinite(scale)) ? scale : 1.0f;
}

// Scales the spacing metrics already present in ImGui's style by `factor`.
// Used only after ColorsYaze(), whose values are Classic YAZE's identity and
// must be scaled in place rather than recomputed from the shared base.
void ScaleCurrentStyleSpacing(float factor) {
  if (factor == 1.0f) {
    return;
  }
  ImGuiStyle* style = &ImGui::GetStyle();
  style->WindowPadding.x *= factor;
  style->WindowPadding.y *= factor;
  style->FramePadding.x *= factor;
  style->FramePadding.y *= factor;
  style->CellPadding.x *= factor;
  style->CellPadding.y *= factor;
  style->ItemSpacing.x *= factor;
  style->ItemSpacing.y *= factor;
  style->ItemInnerSpacing.x *= factor;
  style->ItemInnerSpacing.y *= factor;
  style->IndentSpacing *= factor;
  style->ScrollbarSize *= factor;
  style->GrabMinSize *= factor;
}

void ApplyPureBlackAccent(Theme& theme, Color accent) {
  // Lift dark choices in OKLab so strokes and links share uniform perceptual
  // brightness against #000000. Shade active fills in OKLab separately so white
  // labels remain readable over every accent hue.
  constexpr float kMinAccentOklabL = 0.70f;
  const Oklab accent_lab = RgbToOklab(accent);
  const Color opaque_accent = accent.WithAlpha(1.0f);
  const Color visible =
      accent_lab.l < kMinAccentOklabL
          ? AdjustPerceptualLightness(opaque_accent,
                                      kMinAccentOklabL - accent_lab.l)
          : opaque_accent;
  const Oklab visible_lab = RgbToOklab(visible);
  const float target_fill_l =
      std::min(0.44f, std::max(0.24f, visible_lab.l - 0.34f));
  const Color fill =
      AdjustPerceptualLightness(visible, target_fill_l - visible_lab.l);

  for (Color* role :
       {&theme.accent, &theme.primary, &theme.text_link, &theme.check_mark,
        &theme.slider_grab, &theme.slider_grab_active, &theme.focus_border,
        &theme.nav_cursor, &theme.nav_windowing_highlight,
        &theme.separator_active, &theme.scrollbar_grab_active,
        &theme.resize_grip_hovered, &theme.resize_grip_active,
        &theme.tab_selected_overline, &theme.tab_dimmed_selected_overline,
        &theme.drag_drop_target, &theme.docking_preview, &theme.agent.accent}) {
    *role = visible.WithAlpha(role->alpha);
  }
  for (Color* role :
       {&theme.secondary, &theme.button_active, &theme.header_active,
        &theme.tab_active, &theme.text_selected_bg}) {
    *role = fill.WithAlpha(role->alpha);
  }
  theme.link_hover =
      ThemeManager::DeriveHoverColor(visible, theme.window_bg, 0.08f);
}

}  // namespace

void Theme::ApplyToImGui() const {
  ImGuiStyle* style = &ImGui::GetStyle();
  ImVec4* colors = style->Colors;

  // Apply colors
  colors[ImGuiCol_Text] = ConvertColorToImVec4(text_primary);
  colors[ImGuiCol_TextDisabled] = ConvertColorToImVec4(text_disabled);
  colors[ImGuiCol_WindowBg] = ConvertColorToImVec4(window_bg);
  colors[ImGuiCol_ChildBg] = ConvertColorToImVec4(child_bg);
  colors[ImGuiCol_PopupBg] = ConvertColorToImVec4(popup_bg);
  colors[ImGuiCol_Border] = ConvertColorToImVec4(border);
  colors[ImGuiCol_BorderShadow] = ConvertColorToImVec4(border_shadow);
  colors[ImGuiCol_FrameBg] = ConvertColorToImVec4(frame_bg);
  colors[ImGuiCol_FrameBgHovered] = ConvertColorToImVec4(frame_bg_hovered);
  colors[ImGuiCol_FrameBgActive] = ConvertColorToImVec4(frame_bg_active);
  colors[ImGuiCol_TitleBg] = ConvertColorToImVec4(title_bg);
  colors[ImGuiCol_TitleBgActive] = ConvertColorToImVec4(title_bg_active);
  colors[ImGuiCol_TitleBgCollapsed] = ConvertColorToImVec4(title_bg_collapsed);
  colors[ImGuiCol_MenuBarBg] = ConvertColorToImVec4(menu_bar_bg);
  colors[ImGuiCol_ScrollbarBg] = ConvertColorToImVec4(scrollbar_bg);
  colors[ImGuiCol_ScrollbarGrab] = ConvertColorToImVec4(scrollbar_grab);
  colors[ImGuiCol_ScrollbarGrabHovered] =
      ConvertColorToImVec4(scrollbar_grab_hovered);
  colors[ImGuiCol_ScrollbarGrabActive] =
      ConvertColorToImVec4(scrollbar_grab_active);
  colors[ImGuiCol_Button] = ConvertColorToImVec4(button);
  colors[ImGuiCol_ButtonHovered] = ConvertColorToImVec4(button_hovered);
  colors[ImGuiCol_ButtonActive] = ConvertColorToImVec4(button_active);
  colors[ImGuiCol_Header] = ConvertColorToImVec4(header);
  colors[ImGuiCol_HeaderHovered] = ConvertColorToImVec4(header_hovered);
  colors[ImGuiCol_HeaderActive] = ConvertColorToImVec4(header_active);
  colors[ImGuiCol_Separator] = ConvertColorToImVec4(separator);
  colors[ImGuiCol_SeparatorHovered] = ConvertColorToImVec4(separator_hovered);
  colors[ImGuiCol_SeparatorActive] = ConvertColorToImVec4(separator_active);
  colors[ImGuiCol_ResizeGrip] = ConvertColorToImVec4(resize_grip);
  colors[ImGuiCol_ResizeGripHovered] =
      ConvertColorToImVec4(resize_grip_hovered);
  colors[ImGuiCol_ResizeGripActive] = ConvertColorToImVec4(resize_grip_active);
  colors[ImGuiCol_Tab] = ConvertColorToImVec4(tab);
  colors[ImGuiCol_TabHovered] = ConvertColorToImVec4(tab_hovered);
  colors[ImGuiCol_TabSelected] = ConvertColorToImVec4(tab_active);
  colors[ImGuiCol_DockingPreview] = ConvertColorToImVec4(docking_preview);
  colors[ImGuiCol_DockingEmptyBg] = ConvertColorToImVec4(docking_empty_bg);

  // Complete ImGui color support
  colors[ImGuiCol_CheckMark] = ConvertColorToImVec4(check_mark);
  // Derived rather than themed: checked checkboxes blend perceptually toward
  // the hover color in OKLab so midpoints stay clean across dark & light themes.
  colors[ImGuiCol_CheckboxSelectedBg] = MixOklab(
      colors[ImGuiCol_FrameBg], colors[ImGuiCol_FrameBgHovered], 0.65f);
  colors[ImGuiCol_SliderGrab] = ConvertColorToImVec4(slider_grab);
  colors[ImGuiCol_SliderGrabActive] = ConvertColorToImVec4(slider_grab_active);
  colors[ImGuiCol_InputTextCursor] = ConvertColorToImVec4(input_text_cursor);
  colors[ImGuiCol_NavCursor] = ConvertColorToImVec4(nav_cursor);
  colors[ImGuiCol_NavWindowingHighlight] =
      ConvertColorToImVec4(nav_windowing_highlight);
  colors[ImGuiCol_NavWindowingDimBg] =
      ConvertColorToImVec4(nav_windowing_dim_bg);
  colors[ImGuiCol_ModalWindowDimBg] = ConvertColorToImVec4(modal_window_dim_bg);
  colors[ImGuiCol_TextSelectedBg] = ConvertColorToImVec4(text_selected_bg);
  colors[ImGuiCol_DragDropTarget] = ConvertColorToImVec4(drag_drop_target);
  // Not themed; mirrors ColorsYaze(). Left unwritten, a preset applied after
  // Classic YAZE would keep Classic's near-white unsaved marker, which
  // disappears on light themes.
  colors[ImGuiCol_DragDropTargetBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
  colors[ImGuiCol_UnsavedMarker] = colors[ImGuiCol_Text];
  colors[ImGuiCol_TableHeaderBg] = ConvertColorToImVec4(table_header_bg);
  colors[ImGuiCol_TableBorderStrong] =
      ConvertColorToImVec4(table_border_strong);
  colors[ImGuiCol_TableBorderLight] = ConvertColorToImVec4(table_border_light);
  colors[ImGuiCol_TableRowBg] = ConvertColorToImVec4(table_row_bg);
  colors[ImGuiCol_TableRowBgAlt] = ConvertColorToImVec4(table_row_bg_alt);
  colors[ImGuiCol_TextLink] = ConvertColorToImVec4(text_link);
  colors[ImGuiCol_PlotLines] = ConvertColorToImVec4(plot_lines);
  colors[ImGuiCol_PlotLinesHovered] = ConvertColorToImVec4(plot_lines_hovered);
  colors[ImGuiCol_PlotHistogram] = ConvertColorToImVec4(plot_histogram);
  colors[ImGuiCol_PlotHistogramHovered] =
      ConvertColorToImVec4(plot_histogram_hovered);
  colors[ImGuiCol_TreeLines] = ConvertColorToImVec4(tree_lines);

  // Additional ImGui colors for complete coverage
  colors[ImGuiCol_TabDimmed] = ConvertColorToImVec4(tab_dimmed);
  colors[ImGuiCol_TabDimmedSelected] =
      ConvertColorToImVec4(tab_dimmed_selected);
  colors[ImGuiCol_TabDimmedSelectedOverline] =
      ConvertColorToImVec4(tab_dimmed_selected_overline);
  colors[ImGuiCol_TabSelectedOverline] =
      ConvertColorToImVec4(tab_selected_overline);

  ApplyDensitySizingToImGui();
}

void Theme::ApplyDensitySizingToImGui() const {
  ImGuiStyle* style = &ImGui::GetStyle();
  const float dpi_scale = g_interface_scale;
  const float font_scale_main = SafeFontScaleMain();
  const float scale = dpi_scale * font_scale_main;
  g_applied_font_scale_main = font_scale_main;
  style->FontScaleDpi = dpi_scale;

  // Authored rounding and borders, at the interface scale. A theme file may set
  // one to 0; that value is the authored metric and must reach ImGui.
  style->WindowRounding = window_rounding * scale;
  style->ChildRounding = window_rounding * 0.5f * scale;
  style->FrameRounding = frame_rounding * scale;
  style->PopupRounding = frame_rounding * scale;
  style->ScrollbarRounding = scrollbar_rounding * scale;
  style->GrabRounding = grab_rounding * scale;
  style->TabRounding = tab_rounding * scale;
  style->WindowBorderSize = window_border_size * scale;
  style->ChildBorderSize = frame_border_size * scale;
  style->PopupBorderSize = window_border_size * scale;
  style->FrameBorderSize = frame_border_size * scale;
  style->TabBorderSize = frame_border_size * scale;

  // Sizes no theme authors follow ImGui's defaults at the same scale, so none
  // stay at 1x (tab and separator sizes, drop targets, text cursor, docking
  // splitters). ScaleAllSizes truncates to whole pixels, which would turn the
  // 1 px cursor and separator lines into 0 px below 1x, so these only grow.
  // WindowMinSize, TouchExtraPadding and DisplaySafeAreaPadding are left
  // alone: the iOS backend owns them.
  ImGuiStyle sized;
  sized.ScaleAllSizes(std::max(scale, 1.0f));
  style->WindowBorderHoverPadding = sized.WindowBorderHoverPadding;
  style->ColumnsMinSpacing = sized.ColumnsMinSpacing;
  style->ScrollbarPadding = sized.ScrollbarPadding;
  style->LogSliderDeadzone = sized.LogSliderDeadzone;
  style->ImageRounding = sized.ImageRounding;
  style->ImageBorderSize = sized.ImageBorderSize;
  style->TabMinWidthBase = sized.TabMinWidthBase;
  style->TabMinWidthShrink = sized.TabMinWidthShrink;
  style->TabCloseButtonMinWidthSelected = sized.TabCloseButtonMinWidthSelected;
  style->TabCloseButtonMinWidthUnselected =
      sized.TabCloseButtonMinWidthUnselected;
  style->TabBarBorderSize = sized.TabBarBorderSize;
  style->TabBarOverlineSize = sized.TabBarOverlineSize;
  style->TreeLinesSize = sized.TreeLinesSize;
  style->TreeLinesRounding = sized.TreeLinesRounding;
  style->MenuItemRounding = sized.MenuItemRounding;
  style->SelectableRounding = sized.SelectableRounding;
  style->DragDropTargetRounding = sized.DragDropTargetRounding;
  style->DragDropTargetBorderSize = sized.DragDropTargetBorderSize;
  style->DragDropTargetPadding = sized.DragDropTargetPadding;
  style->ColorMarkerSize = sized.ColorMarkerSize;
  style->InputTextCursorSize = sized.InputTextCursorSize;
  style->SeparatorSize = sized.SeparatorSize;
  style->SeparatorTextBorderSize = sized.SeparatorTextBorderSize;
  style->SeparatorTextPadding = sized.SeparatorTextPadding;
  style->DockingSeparatorSize = sized.DockingSeparatorSize;
  style->DisplayWindowPadding = sized.DisplayWindowPadding;
  style->MouseCursorScale = sized.MouseCursorScale;

  float base_spacing = 8.0f * compact_factor * scale;
  style->WindowPadding = ImVec2(base_spacing * 1.25f, base_spacing * 1.25f);
  style->FramePadding = ImVec2(base_spacing * 1.0f, base_spacing * 0.625f);
  style->CellPadding = ImVec2(base_spacing * 0.75f, base_spacing * 0.5f);
  style->ItemSpacing = ImVec2(base_spacing * 1.0f, base_spacing * 0.75f);
  style->ItemInnerSpacing = ImVec2(base_spacing * 0.75f, base_spacing * 0.5f);
  style->IndentSpacing = base_spacing * 2.5f;
  style->ScrollbarSize = 14.0f * compact_factor * scale;
  style->GrabMinSize = 12.0f * compact_factor * scale;
}

void Theme::ApplyDensityPreset(DensityPreset preset) {
  density_preset = preset;

  switch (preset) {
    case DensityPreset::kCompact:
      compact_factor = 0.75f;
      widget_height_multiplier = 0.85f;
      spacing_multiplier = 0.7f;
      toolbar_height_multiplier = 0.65f;
      panel_padding_multiplier = 0.75f;
      button_padding_multiplier = 0.8f;
      table_row_height_multiplier = 0.85f;
      canvas_toolbar_multiplier = 0.6f;
      break;

    case DensityPreset::kNormal:
      compact_factor = 1.0f;
      widget_height_multiplier = 1.0f;
      spacing_multiplier = 1.0f;
      toolbar_height_multiplier = 0.8f;
      panel_padding_multiplier = 1.0f;
      button_padding_multiplier = 1.0f;
      table_row_height_multiplier = 1.0f;
      canvas_toolbar_multiplier = 0.75f;
      break;

    case DensityPreset::kComfortable:
      compact_factor = 1.25f;
      widget_height_multiplier = 1.2f;
      spacing_multiplier = 1.3f;
      toolbar_height_multiplier = 1.0f;
      panel_padding_multiplier = 1.25f;
      button_padding_multiplier = 1.2f;
      table_row_height_multiplier = 1.2f;
      canvas_toolbar_multiplier = 0.9f;
      break;
  }
}

// ThemeManager Implementation
ThemeManager& ThemeManager::Get() {
  static ThemeManager instance;
  return instance;
}

void ThemeManager::InitializeBuiltInThemes() {
  CreateFallbackYazeClassic();
  CreateBuiltInAppearanceThemes();

  auto status = LoadAllAvailableThemes();
  if (!status.ok()) {
    LOG_ERROR("Theme Manager", "Failed to load some theme files");
  }

  if (current_theme_name_.empty()) {
    current_theme_ = themes_.at(ResolveAppearanceTheme(/*light=*/false));
    current_theme_name_ = current_theme_.name;

    // Lazy initialization can first be requested during rendering.
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (ctx != nullptr && !ctx->WithinFrameScope) {
      current_theme_.ApplyToImGui();
    }
  }
}

absl::Status ThemeManager::LoadTheme(const std::string& theme_name) {
  auto it = themes_.find(theme_name);
  if (it == themes_.end()) {
    return absl::NotFoundError(
        absl::StrFormat("Theme '%s' not found", theme_name));
  }

  if (theme_name == kPureBlackThemeName) {
    Theme theme = it->second;
    theme.ApplyDensityPreset(current_theme_.density_preset);
    if (const auto accent = GetPureBlackAccentColor()) {
      ApplyPureBlackAccent(theme, *accent);
    }
    ApplyLoadedTheme(theme);
  } else {
    ApplyLoadedTheme(it->second);
  }
  return absl::OkStatus();
}

std::optional<Color> ThemeManager::GetPureBlackAccentColor() const {
  const int rgb = pure_black_accent_rgb_;
  if (rgb < 0) {
    return std::nullopt;
  }
  return Color{((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f,
               (rgb & 0xFF) / 255.0f, 1.0f};
}

void ThemeManager::SetPureBlackAccentRgb(int rgb) {
  pure_black_accent_rgb_ = rgb < 0 || rgb > 0xFFFFFF ? -1 : rgb;
  if (current_theme_name_ == kPureBlackThemeName &&
      ImGui::GetCurrentContext() != nullptr) {
    LoadTheme(kPureBlackThemeName).IgnoreError();
  }
}

void ThemeManager::ApplyLoadedTheme(const Theme& theme) {
  current_theme_ = theme;
  current_theme_name_ = theme.name;
  current_theme_.ApplyToImGui();
  // Cancel any in-progress color transition so the requested theme applies
  // immediately and doesn't get overridden by UpdateTransition().
  transitioning_ = false;
  transition_progress_ = 0.0f;
  NotifyThemeChanged();
}

bool ThemeManager::IsLightAppearance() const {
  const auto& background = current_theme_.window_bg;
  const float luma = 0.2126f * background.red + 0.7152f * background.green +
                     0.0722f * background.blue;
  return luma >= 0.55f;
}

bool ThemeManager::IsLightTheme(const std::string& name) const {
  const Theme* theme = GetTheme(name);
  if (theme == nullptr) {
    return false;
  }
  const auto& background = theme->window_bg;
  const float luma = 0.2126f * background.red + 0.7152f * background.green +
                     0.0722f * background.blue;
  return luma >= 0.55f;
}

void ThemeManager::SetPreferredAppearanceThemes(
    const std::string& dark_theme, const std::string& light_theme) {
  preferred_dark_theme_ =
      dark_theme.empty() ? kDefaultDarkThemeName : dark_theme;
  preferred_light_theme_ =
      light_theme.empty() ? kDefaultLightThemeName : light_theme;
}

std::string ThemeManager::ResolveAppearanceTheme(bool light) const {
  // Classic YAZE lives outside themes_, so only names themes_ holds resolve.
  const std::string candidates[] = {
      light ? preferred_light_theme_ : preferred_dark_theme_,
      light ? kDefaultLightThemeName : kDefaultDarkThemeName,
      light ? kStudioLightThemeName : kCharcoalThemeName};
  for (const auto& name : candidates) {
    if (themes_.count(name) != 0) {
      return name;
    }
  }
  return light ? kStudioLightThemeName : kCharcoalThemeName;
}

float ThemeManager::GetInterfaceScale() const {
  return g_interface_scale;
}

void ThemeManager::SetInterfaceScale(float scale) {
  if (!(scale > 0.0f)) {
    scale = 1.0f;
  }
  scale = std::clamp(scale, kMinInterfaceScale, kMaxInterfaceScale);
  if (scale == g_interface_scale) {
    return;
  }
  g_interface_scale = scale;
  if (ImGui::GetCurrentContext() == nullptr || current_theme_name_.empty()) {
    return;
  }
  // Only sizes change. ReapplyTheme() would also capture the colors and run
  // the 250 ms color transition between identical colors.
  if (current_theme_name_ == "Classic YAZE") {
    ApplyClassicYazeTheme(current_theme_.density_preset);
    return;
  }
  current_theme_.ApplyDensitySizingToImGui();
  NotifyThemeChanged();
}

void ThemeManager::ToggleStudioAppearance() {
  const std::string name = ResolveAppearanceTheme(!IsLightAppearance());
  Theme next = themes_.at(name);
  const auto density = preview_active_ ? preview_original_theme_.density_preset
                                       : current_theme_.density_preset;
  next.ApplyDensityPreset(density);
  if (name == kPureBlackThemeName) {
    if (const auto accent = GetPureBlackAccentColor()) {
      ApplyPureBlackAccent(next, *accent);
    }
  }
  preview_active_ = false;
  ApplyLoadedTheme(next);
}

void ThemeManager::NotifyThemeChanged() {
  // Suppress during preview so hover-over-theme-names doesn't churn persistence
  // to disk. EndPreview() fires once the original theme is restored.
  if (preview_active_) {
    return;
  }
  if (on_theme_changed_) {
    on_theme_changed_(current_theme_name_);
  }
}

std::vector<std::string> ThemeManager::GetAvailableThemes() const {
  std::vector<std::string> theme_names = {"Classic YAZE"};
  for (const auto& [name, theme] : themes_) {
    if (name != "Classic YAZE") {
      theme_names.push_back(name);
    }
  }
  return theme_names;
}

const Theme* ThemeManager::GetTheme(const std::string& name) const {
  if (name == "Classic YAZE") {
    static const Theme classic_theme = BuildClassicYazeTheme();
    return &classic_theme;
  }
  auto it = themes_.find(name);
  return (it != themes_.end()) ? &it->second : nullptr;
}

void ThemeManager::ApplyTheme(const std::string& theme_name) {
  // Classic YAZE is intentionally kept out of themes_ (see ApplyClassicYazeTheme
  // for the off-by-one note). Route by name so callers — including the restore
  // path in EditorManager::Initialize — don't silently fall back to YAZE Tre.
  if (theme_name == "Classic YAZE") {
    ApplyClassicYazeTheme();
    return;
  }

  auto status = LoadTheme(theme_name);
  if (!status.ok()) {
    // Preserve the Classic YAZE fallback for stale saved theme names.
    ApplyClassicYazeTheme();
  }
}

void ThemeManager::ReapplyTheme(const Theme& theme) {
  if (theme.name == "Classic YAZE") {
    ApplyClassicYazeTheme(theme.density_preset);
    return;
  }
  ApplyTheme(theme);
}

void ThemeManager::ApplyTheme(const Theme& theme) {
  // Capture current ImGui colors as transition start
  const bool should_transition =
      current_theme_.enable_animations && theme.enable_animations &&
      !GetAnimator().reduced_motion() && !preview_active_;

  if (should_transition) {
    ImVec4* colors = ImGui::GetStyle().Colors;
    for (int idx = 0; idx < ImGuiCol_COUNT; ++idx) {
      transition_from_[idx] = colors[idx];
    }
  }

  current_theme_ = theme;
  current_theme_name_ = theme.name;  // CRITICAL: Update the name tracking
  current_theme_.ApplyToImGui();

  if (should_transition) {
    // Capture the target colors after applying
    ImVec4* colors = ImGui::GetStyle().Colors;
    for (int idx = 0; idx < ImGuiCol_COUNT; ++idx) {
      transition_to_[idx] = colors[idx];
    }
    // Restore the starting colors — UpdateTransition() will lerp toward target
    for (int idx = 0; idx < ImGuiCol_COUNT; ++idx) {
      colors[idx] = transition_from_[idx];
    }
    transitioning_ = true;
    transition_progress_ = 0.0f;
  } else {
    // Ensure non-transition theme changes are not overridden by a previous
    // transition in progress (e.g. selecting a theme while a density transition
    // is running, or starting a live preview).
    transitioning_ = false;
    transition_progress_ = 0.0f;
  }

  NotifyThemeChanged();
}

void ThemeManager::UpdateTransition() {
  if (!transitioning_) {
    if (ImGui::GetCurrentContext() != nullptr && !current_theme_name_.empty() &&
        std::abs(SafeFontScaleMain() - g_applied_font_scale_main) > 1e-4f) {
      if (current_theme_name_ == "Classic YAZE") {
        ApplyClassicYazeTheme(current_theme_.density_preset);
      } else {
        current_theme_.ApplyDensitySizingToImGui();
      }
    }
    return;
  }

  const float delta_time = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.05f);
  constexpr float kTransitionSpeed = 4.0f;  // ~250ms to complete

  transition_progress_ += delta_time * kTransitionSpeed;
  if (transition_progress_ >= 1.0f) {
    transition_progress_ = 1.0f;
    transitioning_ = false;
  }

  // Smooth ease-out curve: t' = 1 - (1 - t)^2
  const float eased =
      1.0f - (1.0f - transition_progress_) * (1.0f - transition_progress_);

  ImVec4* colors = ImGui::GetStyle().Colors;
  for (int idx = 0; idx < ImGuiCol_COUNT; ++idx) {
    colors[idx] = MixOklab(transition_from_[idx], transition_to_[idx], eased);
  }
}

Color ThemeManager::DeriveElevatedSurface(const Color& base_surface,
                                          float elevation_step,
                                          bool is_light_surface) {
  const float step = std::clamp(elevation_step, -4.0f, 6.0f);
  const float delta_l = is_light_surface ? (-step * 0.035f) : (step * 0.055f);
  return AdjustPerceptualLightness(base_surface, delta_l);
}

Color ThemeManager::DeriveHoverColor(const Color& base_color,
                                     const Color& surface, float delta_l) {
  const float mag = std::abs(delta_l);
  const bool is_light = RgbToOklab(surface).l >= 0.55f;
  const float base_l = RgbToOklab(base_color).l;
  float signed_delta = is_light ? -mag : mag;
  if (signed_delta > 0.0f && base_l + signed_delta > 0.97f) {
    signed_delta = -mag;
  } else if (signed_delta < 0.0f && base_l + signed_delta < 0.03f) {
    signed_delta = mag;
  }
  return AdjustPerceptualLightness(base_color, signed_delta);
}

Color ThemeManager::DeriveActiveColor(const Color& base_color,
                                      const Color& surface, float delta_l) {
  return DeriveHoverColor(base_color, surface, std::abs(delta_l));
}

Color ThemeManager::DeriveSurfaceElevation(int level) const {
  return DeriveElevatedSurface(current_theme_.window_bg,
                               static_cast<float>(level), IsLightAppearance());
}

Color ThemeManager::DeriveInteractiveHover(const Color& base_color,
                                           float delta_l) const {
  return DeriveHoverColor(base_color, current_theme_.window_bg, delta_l);
}

Color ThemeManager::DeriveInteractiveActive(const Color& base_color,
                                            float delta_l) const {
  return DeriveActiveColor(base_color, current_theme_.window_bg, delta_l);
}

Color ThemeManager::GetWelcomeScreenBackground() const {
  // Subtle perceptually uniform backdrop shift from the active window surface.
  return AdjustPerceptualLightness(current_theme_.window_bg, -0.045f);
}

Color ThemeManager::GetWelcomeScreenBorder() const {
  return current_theme_.accent;
}

Color ThemeManager::GetWelcomeScreenAccent() const {
  return current_theme_.primary;
}

void ThemeManager::ApplyClassicYazeTheme(std::optional<DensityPreset> density) {
  // Apply the original ColorsYaze() function directly
  ColorsYaze();
  current_theme_name_ = "Classic YAZE";
  Theme classic_theme = BuildClassicYazeTheme();
  // Hydrate the same semantic/interaction/dungeon/agent defaults that file-
  // loaded themes get via LoadThemeFromFile → ApplySmartDefaults, so Classic
  // isn't missing fields (selection_primary, dungeon.object_door, agent.*).
  ApplySmartDefaults(classic_theme);
  // Carry the active Display Density across the switch. ColorsYaze() writes
  // Classic's OWN metrics (FramePadding 6x3, ItemSpacing 6x4, WindowPadding
  // 8x8), which are not the shared 8px base that Theme::ApplyToImGui uses.
  // Scale what ColorsYaze just wrote instead of calling the generic density
  // sizing, which would substitute that base and change Classic's look at
  // every density — including Normal, i.e. on every startup.
  const float font_scale_main = SafeFontScaleMain();
  const float effective_scale = g_interface_scale * font_scale_main;
  g_applied_font_scale_main = font_scale_main;
  classic_theme.ApplyDensityPreset(
      density.value_or(current_theme_.density_preset));
  ScaleCurrentStyleSpacing(classic_theme.compact_factor * effective_scale);
  if (effective_scale > 1.0f) {
    ImGuiStyle sized;
    sized.ScaleAllSizes(effective_scale);
    ImGuiStyle* style = &ImGui::GetStyle();
    style->WindowBorderHoverPadding = sized.WindowBorderHoverPadding;
    style->ColumnsMinSpacing = sized.ColumnsMinSpacing;
    style->ScrollbarPadding = sized.ScrollbarPadding;
    style->LogSliderDeadzone = sized.LogSliderDeadzone;
    style->SeparatorSize = sized.SeparatorSize;
    style->SeparatorTextBorderSize = sized.SeparatorTextBorderSize;
    style->SeparatorTextPadding = sized.SeparatorTextPadding;
    style->DockingSeparatorSize = sized.DockingSeparatorSize;
    style->InputTextCursorSize = sized.InputTextCursorSize;
  }
  ImGui::GetStyle().FontScaleDpi = g_interface_scale;
  current_theme_ = classic_theme;

  // Mirror the bookkeeping that LoadTheme and ApplyTheme(const Theme&) do:
  // cancel any in-progress color transition so switches to Classic apply
  // immediately instead of getting lerped over by UpdateTransition().
  transitioning_ = false;
  transition_progress_ = 0.0f;
  NotifyThemeChanged();
}

void ThemeManager::StartPreview(const std::string& theme_name) {
  // Don't start a new preview if already previewing
  if (preview_active_) {
    // If previewing a different theme, just switch to the new one
    ApplyTheme(theme_name);
    return;
  }

  // Store the original theme state before preview
  preview_original_theme_ = current_theme_;
  preview_original_name_ = current_theme_name_;
  preview_active_ = true;

  // Apply the preview theme
  ApplyTheme(theme_name);
}

void ThemeManager::EndPreview() {
  if (!preview_active_) {
    return;
  }

  // Restore the original theme
  current_theme_ = preview_original_theme_;
  current_theme_name_ = preview_original_name_;

  // Re-apply the original theme's colors to ImGui. preview_active_ is still
  // true here, so ApplyTheme's NotifyThemeChanged() is suppressed — we fire
  // once below, after clearing the preview flag, with the restored name.
  ReapplyTheme(current_theme_);

  preview_active_ = false;
  NotifyThemeChanged();
}

bool ThemeManager::IsPreviewActive() const {
  return preview_active_;
}

}  // namespace gui
}  // namespace yaze
