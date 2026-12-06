#include "app/gui/core/theme_manager.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "nlohmann/json.hpp"
#include "util/file_util.h"
#include "util/log.h"
#include "util/platform_paths.h"

namespace yaze {
namespace gui {

namespace {

Color RGBA(int r, int g, int b, int a = 255) {
  return {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
}

constexpr float kMinDisabledContrastTarget = 3.05f;
constexpr float kMinStatusContrastTarget = 4.55f;
constexpr float kMinNavCursorContrastTarget = 4.55f;

Color ResolveContrastBackground(const Theme& theme) {
  const ImVec4 bg = ConvertColorToImVec4(theme.background.WithAlpha(1.0f));
  const ImVec4 win = CompositeColor(ConvertColorToImVec4(theme.window_bg), bg);
  return Color{win.x, win.y, win.z, 1.0f};
}

bool IsLightContrastBackground(const Color& bg) {
  return RelativeLuminance(ConvertColorToImVec4(bg.WithAlpha(1.0f))) >= 0.45f;
}

Color EnsureContrastAgainst(const Color& color, const Color& bg,
                            float min_ratio) {
  const ImVec4 bg_vec = ConvertColorToImVec4(bg.WithAlpha(1.0f));
  const ImVec4 cur_vec = CompositeColor(ConvertColorToImVec4(color), bg_vec);
  if (ContrastRatio(cur_vec, bg_vec) >= min_ratio) {
    return color;
  }

  const bool light_bg = IsLightContrastBackground(bg);
  const float target_chan = light_bg ? 0.0f : 1.0f;
  float alpha = std::clamp(color.alpha, 0.0f, 1.0f);
  const ImVec4 extreme_at_alpha = CompositeColor(
      ImVec4(target_chan, target_chan, target_chan, alpha), bg_vec);
  if (ContrastRatio(extreme_at_alpha, bg_vec) < min_ratio) {
    float lo_a = alpha;
    float hi_a = 1.0f;
    for (int i = 0; i < 16; ++i) {
      const float mid_a = 0.5f * (lo_a + hi_a);
      const ImVec4 cand = CompositeColor(
          ImVec4(target_chan, target_chan, target_chan, mid_a), bg_vec);
      if (ContrastRatio(cand, bg_vec) >= min_ratio) {
        hi_a = mid_a;
      } else {
        lo_a = mid_a;
      }
    }
    alpha = hi_a;
  }

  float lo = 0.0f;
  float hi = 1.0f;
  for (int i = 0; i < 24; ++i) {
    const float mid = 0.5f * (lo + hi);
    const ImVec4 fg(color.red + (target_chan - color.red) * mid,
                    color.green + (target_chan - color.green) * mid,
                    color.blue + (target_chan - color.blue) * mid, alpha);
    if (ContrastRatio(CompositeColor(fg, bg_vec), bg_vec) >= min_ratio) {
      hi = mid;
    } else {
      lo = mid;
    }
  }
  return Color{color.red + (target_chan - color.red) * hi,
               color.green + (target_chan - color.green) * hi,
               color.blue + (target_chan - color.blue) * hi, alpha};
}

// Returns `color` moved toward black (on a light surface) or white (on a dark
// one) just far enough to reach `min_ratio` contrast against the opaque
// `surface`. Hue and alpha are kept; a color that already passes is returned
// unchanged, so the call is idempotent.
Color LiftToContrast(const Color& color, const ImVec4& surface,
                     float min_ratio) {
  const ImVec4 start = ConvertColorToImVec4(color);
  auto ratio_of = [&surface](const ImVec4& fg) {
    return ContrastRatio(CompositeColor(fg, surface), surface);
  };
  if (ratio_of(start) >= min_ratio) {
    return color;
  }
  const ImVec4 black(0.0f, 0.0f, 0.0f, 1.0f);
  const ImVec4 white(1.0f, 1.0f, 1.0f, 1.0f);
  const float toward =
      ContrastRatio(surface, black) >= ContrastRatio(surface, white) ? 0.0f
                                                                     : 1.0f;
  constexpr int kSteps = 50;
  ImVec4 mixed = start;
  for (int step = 1; step <= kSteps; ++step) {
    const float t = static_cast<float>(step) / kSteps;
    mixed = ImVec4(start.x + (toward - start.x) * t,
                   start.y + (toward - start.y) * t,
                   start.z + (toward - start.z) * t, start.w);
    if (ratio_of(mixed) >= min_ratio) {
      break;
    }
  }
  return Color{mixed.x, mixed.y, mixed.z, color.alpha};
}

}  // namespace

Theme BuildClassicYazeTheme() {
  Theme classic_theme;
  classic_theme.name = "Classic YAZE";
  classic_theme.description =
      "Original YAZE theme (direct ColorsYaze() function)";
  classic_theme.author = "YAZE Team";

  classic_theme.primary = RGBA(92, 115, 92);
  classic_theme.secondary = RGBA(71, 92, 71);
  classic_theme.accent = RGBA(89, 119, 89);
  classic_theme.background = RGBA(8, 8, 8);

  classic_theme.text_primary = RGBA(230, 230, 230);
  classic_theme.text_disabled = RGBA(153, 153, 153);
  classic_theme.window_bg = RGBA(8, 8, 8, 217);
  classic_theme.child_bg = RGBA(0, 0, 0, 0);
  classic_theme.popup_bg = RGBA(28, 28, 36, 235);

  classic_theme.button = RGBA(71, 92, 71);
  classic_theme.button_hovered = RGBA(125, 146, 125);
  classic_theme.button_active = RGBA(92, 115, 92);
  classic_theme.header = RGBA(46, 66, 46);
  classic_theme.header_hovered = RGBA(92, 115, 92);
  classic_theme.header_active = RGBA(71, 92, 71);
  classic_theme.menu_bar_bg = RGBA(46, 66, 46);
  classic_theme.tab = RGBA(46, 66, 46);
  classic_theme.tab_hovered = RGBA(71, 92, 71);
  classic_theme.tab_active = RGBA(89, 119, 89);
  classic_theme.tab_unfocused = RGBA(37, 52, 37);
  classic_theme.tab_unfocused_active = RGBA(62, 83, 62);
  classic_theme.title_bg = RGBA(71, 92, 71);
  classic_theme.title_bg_active = RGBA(46, 66, 46);
  classic_theme.title_bg_collapsed = RGBA(71, 92, 71);

  classic_theme.surface = classic_theme.background;
  classic_theme.error = RGBA(220, 50, 50);
  classic_theme.warning = RGBA(255, 200, 50);
  classic_theme.success = classic_theme.primary;
  classic_theme.info = RGBA(70, 170, 255);
  classic_theme.text_secondary = RGBA(200, 200, 200);
  classic_theme.modal_bg = classic_theme.popup_bg;

  classic_theme.border = RGBA(92, 115, 92);
  classic_theme.border_shadow = RGBA(0, 0, 0, 0);
  classic_theme.separator = RGBA(128, 128, 128, 153);
  classic_theme.separator_hovered = RGBA(153, 153, 178);
  classic_theme.separator_active = RGBA(178, 178, 230);

  classic_theme.scrollbar_bg = RGBA(92, 115, 92, 153);
  classic_theme.scrollbar_grab = RGBA(92, 115, 92, 76);
  classic_theme.scrollbar_grab_hovered = RGBA(92, 115, 92, 102);
  classic_theme.scrollbar_grab_active = RGBA(92, 115, 92, 153);

  classic_theme.frame_bg = RGBA(46, 66, 46, 140);
  classic_theme.frame_bg_hovered = RGBA(71, 92, 71, 170);
  classic_theme.frame_bg_active = RGBA(92, 115, 92, 200);
  classic_theme.resize_grip = RGBA(92, 115, 92, 80);
  classic_theme.resize_grip_hovered = RGBA(125, 146, 125, 180);
  classic_theme.resize_grip_active = RGBA(125, 146, 125, 255);
  classic_theme.check_mark = RGBA(125, 255, 125, 255);
  classic_theme.slider_grab = RGBA(92, 115, 92, 255);
  classic_theme.slider_grab_active = RGBA(125, 146, 125, 255);
  classic_theme.input_text_cursor = RGBA(255, 255, 255, 255);
  classic_theme.nav_cursor = RGBA(125, 146, 125, 255);
  classic_theme.nav_windowing_highlight = RGBA(92, 115, 92, 200);
  classic_theme.nav_windowing_dim_bg = RGBA(0, 0, 0, 150);
  classic_theme.modal_window_dim_bg = RGBA(0, 0, 0, 128);
  classic_theme.text_selected_bg = RGBA(92, 115, 92, 128);
  classic_theme.drag_drop_target = RGBA(125, 146, 125, 200);
  classic_theme.table_header_bg = RGBA(46, 66, 46);
  classic_theme.table_border_strong = RGBA(71, 92, 71);
  classic_theme.table_border_light = RGBA(66, 66, 71);
  classic_theme.table_row_bg = RGBA(0, 0, 0, 0);
  classic_theme.table_row_bg_alt = RGBA(255, 255, 255, 18);
  classic_theme.text_link = classic_theme.accent;
  classic_theme.plot_lines = RGBA(255, 255, 255);
  classic_theme.plot_lines_hovered = RGBA(230, 178, 0);
  classic_theme.plot_histogram = RGBA(230, 178, 0);
  classic_theme.plot_histogram_hovered = RGBA(255, 153, 0);
  classic_theme.docking_preview = RGBA(92, 115, 92, 180);
  classic_theme.docking_empty_bg = RGBA(46, 66, 46, 255);
  classic_theme.tree_lines = classic_theme.separator;
  classic_theme.tab_dimmed = RGBA(37, 52, 37);
  classic_theme.tab_dimmed_selected = RGBA(62, 83, 62);
  classic_theme.tab_dimmed_selected_overline = classic_theme.accent;
  classic_theme.tab_selected_overline = classic_theme.accent;

  classic_theme.text_highlight = RGBA(255, 255, 150);
  classic_theme.link_hover = RGBA(140, 220, 255);
  classic_theme.code_background = RGBA(40, 60, 40);
  classic_theme.success_light = RGBA(140, 195, 140);
  classic_theme.warning_light = RGBA(255, 220, 100);
  classic_theme.error_light = RGBA(255, 150, 150);
  classic_theme.info_light = RGBA(150, 200, 255);

  classic_theme.active_selection = classic_theme.accent;
  classic_theme.hover_highlight = RGBA(92, 115, 92, 100);
  classic_theme.focus_border = classic_theme.primary;
  classic_theme.disabled_overlay = RGBA(50, 50, 50, 128);
  classic_theme.editor_background = RGBA(30, 45, 30);
  classic_theme.editor_grid = RGBA(80, 100, 80, 100);
  classic_theme.editor_cursor = RGBA(255, 255, 255);
  classic_theme.editor_selection = RGBA(110, 145, 110, 100);

  // Overworld entity markers: Classic's own values, set here so the Classic
  // struct never depends on the smart-default pass for them.
  classic_theme.entrance_color = EntityMarkerDefaults::Entrance();
  classic_theme.hole_color = EntityMarkerDefaults::Hole();
  classic_theme.exit_color = EntityMarkerDefaults::Exit();
  classic_theme.item_color = EntityMarkerDefaults::Item();
  classic_theme.sprite_color = EntityMarkerDefaults::Sprite();

  classic_theme.window_rounding = 2.0f;
  classic_theme.frame_rounding = 4.0f;
  classic_theme.scrollbar_rounding = 4.0f;
  classic_theme.grab_rounding = 5.0f;
  classic_theme.tab_rounding = 3.0f;
  classic_theme.window_border_size = 1.0f;
  classic_theme.frame_border_size = 0.0f;
  classic_theme.enable_glow_effects = false;

  return classic_theme;
}

void ThemeManager::CreateFallbackYazeClassic() {
  // Fallback theme that matches the original ColorsYaze() function colors but
  // in theme format
  Theme theme;
  theme.name = "YAZE Tre";
  theme.description = "YAZE theme resource edition";
  theme.author = "YAZE Team";

  // Use the exact original ColorsYaze colors
  theme.primary = RGBA(92, 115, 92);   // allttpLightGreen
  theme.secondary = RGBA(71, 92, 71);  // alttpMidGreen
  theme.accent = RGBA(89, 119, 89);    // TabActive
  theme.background =
      RGBA(8, 8, 8);  // Very dark gray for better grid visibility

  theme.text_primary = RGBA(230, 230, 230);   // 0.90f, 0.90f, 0.90f
  theme.text_disabled = RGBA(153, 153, 153);  // 0.60f, 0.60f, 0.60f
  theme.window_bg = RGBA(8, 8, 8, 217);       // Very dark gray with same alpha
  theme.child_bg = RGBA(0, 0, 0, 0);          // Transparent
  theme.popup_bg = RGBA(28, 28, 36, 235);     // 0.11f, 0.11f, 0.14f, 0.92f

  theme.button = RGBA(71, 92, 71);             // alttpMidGreen
  theme.button_hovered = RGBA(125, 146, 125);  // allttpLightestGreen
  theme.button_active = RGBA(92, 115, 92);     // allttpLightGreen

  theme.header = RGBA(46, 66, 46);           // alttpDarkGreen
  theme.header_hovered = RGBA(92, 115, 92);  // allttpLightGreen
  theme.header_active = RGBA(71, 92, 71);    // alttpMidGreen

  theme.menu_bar_bg = RGBA(46, 66, 46);    // alttpDarkGreen
  theme.tab = RGBA(46, 66, 46);            // alttpDarkGreen
  theme.tab_hovered = RGBA(71, 92, 71);    // alttpMidGreen
  theme.tab_active = RGBA(89, 119, 89);    // TabActive
  theme.tab_unfocused = RGBA(37, 52, 37);  // Darker version of tab
  theme.tab_unfocused_active =
      RGBA(62, 83, 62);  // Darker version of tab_active

  // Complete all remaining ImGui colors from original ColorsYaze() function
  theme.title_bg = RGBA(71, 92, 71);            // alttpMidGreen
  theme.title_bg_active = RGBA(46, 66, 46);     // alttpDarkGreen
  theme.title_bg_collapsed = RGBA(71, 92, 71);  // alttpMidGreen

  // Initialize missing fields that were added to the struct
  theme.surface = theme.background;
  theme.error = RGBA(220, 50, 50);
  theme.warning = RGBA(255, 200, 50);
  theme.success = theme.primary;
  theme.info = RGBA(70, 170, 255);
  theme.text_secondary = RGBA(200, 200, 200);
  theme.modal_bg = theme.popup_bg;

  // Borders and separators
  theme.border = RGBA(92, 115, 92);               // allttpLightGreen
  theme.border_shadow = RGBA(0, 0, 0, 0);         // Transparent
  theme.separator = RGBA(128, 128, 128, 153);     // 0.50f, 0.50f, 0.50f, 0.60f
  theme.separator_hovered = RGBA(153, 153, 178);  // 0.60f, 0.60f, 0.70f
  theme.separator_active = RGBA(178, 178, 230);   // 0.70f, 0.70f, 0.90f

  // Scrollbars
  theme.scrollbar_bg = RGBA(92, 115, 92, 153);   // 0.36f, 0.45f, 0.36f, 0.60f
  theme.scrollbar_grab = RGBA(92, 115, 92, 76);  // 0.36f, 0.45f, 0.36f, 0.30f
  theme.scrollbar_grab_hovered =
      RGBA(92, 115, 92, 102);  // 0.36f, 0.45f, 0.36f, 0.40f
  theme.scrollbar_grab_active =
      RGBA(92, 115, 92, 153);  // 0.36f, 0.45f, 0.36f, 0.60f

  // Resize grips (from original - light blue highlights)
  theme.resize_grip = RGBA(255, 255, 255, 26);  // 1.00f, 1.00f, 1.00f, 0.10f
  theme.resize_grip_hovered =
      RGBA(199, 209, 255, 153);  // 0.78f, 0.82f, 1.00f, 0.60f
  theme.resize_grip_active =
      RGBA(199, 209, 255, 230);  // 0.78f, 0.82f, 1.00f, 0.90f

  // ENHANCED: Complete ImGui colors with theme-aware smart defaults
  // Use theme colors instead of hardcoded values for consistency
  theme.check_mark =
      RGBA(125, 255, 125, 255);  // Bright green checkmark (highly visible!)
  theme.slider_grab = RGBA(92, 115, 92, 255);  // Theme green (solid)
  theme.slider_grab_active =
      RGBA(125, 146, 125, 255);  // Lighter green when active
  theme.input_text_cursor =
      RGBA(255, 255, 255, 255);                 // White cursor (always visible)
  theme.nav_cursor = RGBA(125, 146, 125, 255);  // Light green for navigation
  theme.nav_windowing_highlight =
      RGBA(89, 119, 89, 200);  // Accent with high visibility
  theme.nav_windowing_dim_bg =
      RGBA(0, 0, 0, 150);  // Darker overlay for better contrast
  theme.modal_window_dim_bg = RGBA(0, 0, 0, 128);  // 50% alpha for modals
  theme.text_selected_bg = RGBA(
      92, 115, 92, 128);  // Theme green with 50% alpha (visible selection!)
  theme.drag_drop_target =
      RGBA(125, 146, 125, 200);  // Bright green for drop zones

  // Table colors (from original)
  theme.table_header_bg = RGBA(46, 66, 46);      // alttpDarkGreen
  theme.table_border_strong = RGBA(71, 92, 71);  // alttpMidGreen
  theme.table_border_light = RGBA(66, 66, 71);   // 0.26f, 0.26f, 0.28f
  theme.table_row_bg = RGBA(0, 0, 0, 0);         // Transparent
  theme.table_row_bg_alt =
      RGBA(255, 255, 255, 18);  // 1.00f, 1.00f, 1.00f, 0.07f

  // Links and plots - use accent colors intelligently
  theme.text_link = theme.accent;                    // Accent for links
  theme.plot_lines = RGBA(255, 255, 255);            // White for plots
  theme.plot_lines_hovered = RGBA(230, 178, 0);      // 0.90f, 0.70f, 0.00f
  theme.plot_histogram = RGBA(230, 178, 0);          // Same as above
  theme.plot_histogram_hovered = RGBA(255, 153, 0);  // 1.00f, 0.60f, 0.00f

  // Docking colors
  theme.docking_preview =
      RGBA(92, 115, 92, 180);  // Light green with transparency
  theme.docking_empty_bg = RGBA(46, 66, 46, 255);  // Dark green

  // Editor-specific colors
  theme.editor_background = RGBA(30, 45, 30);  // Dark green background
  theme.editor_grid = RGBA(80, 100, 80, 100);  // Subtle grid lines
  theme.editor_cursor = RGBA(255, 255, 255);   // White cursor
  theme.editor_selection =
      RGBA(110, 145, 110, 100);  // Semi-transparent selection

  // Unified selection and interaction colors
  theme.selection_primary = RGBA(255, 230, 51, 204);    // Yellow
  theme.selection_secondary = RGBA(51, 230, 255, 204);  // Cyan
  theme.selection_hover = RGBA(255, 255, 255, 100);    // Semi-transparent white
  theme.selection_pulsing = RGBA(255, 255, 255, 204);  // White pulse
  theme.selection_handle = RGBA(255, 255, 255, 255);   // White handle
  theme.drag_preview = RGBA(128, 128, 255, 102);       // Blueish
  theme.drag_preview_outline = RGBA(153, 153, 255, 204);

  // Common entity colors
  theme.entrance_color = EntityMarkerDefaults::Entrance();  // Yellow-gold
  theme.hole_color = EntityMarkerDefaults::Hole();          // Amber
  theme.exit_color = EntityMarkerDefaults::Exit();          // Cyan-white
  theme.item_color = EntityMarkerDefaults::Item();          // Red
  theme.sprite_color = EntityMarkerDefaults::Sprite();      // Magenta
  theme.transport_color = RGBA(153, 102, 255, 200);         // Purple
  theme.music_zone_color = RGBA(255, 153, 51, 200);         // Orange

  // Dungeon editor colors
  theme.dungeon.selection_primary = RGBA(255, 230, 51, 153);    // Yellow
  theme.dungeon.selection_secondary = RGBA(51, 230, 255, 153);  // Cyan
  theme.dungeon.selection_pulsing = RGBA(255, 255, 255, 204);   // White pulse
  theme.dungeon.selection_handle = RGBA(255, 255, 255, 255);    // White handle
  theme.dungeon.drag_preview = RGBA(128, 128, 255, 102);        // Blueish
  theme.dungeon.drag_preview_outline = RGBA(153, 153, 255, 204);
  theme.dungeon.object_wall = RGBA(153, 153, 153, 255);
  theme.dungeon.object_floor = RGBA(102, 102, 102, 255);
  theme.dungeon.object_chest = RGBA(255, 214, 0, 255);  // Gold
  theme.dungeon.object_door = RGBA(140, 69, 18, 255);
  theme.dungeon.object_pot = RGBA(204, 102, 51, 255);
  theme.dungeon.object_stairs = RGBA(230, 230, 77, 255);
  theme.dungeon.object_decoration = RGBA(153, 204, 153, 255);
  theme.dungeon.object_default = RGBA(204, 204, 204, 255);
  theme.dungeon.grid_cell_highlight = RGBA(77, 204, 77, 77);
  theme.dungeon.grid_cell_selected = RGBA(51, 179, 51, 128);
  theme.dungeon.grid_cell_border = RGBA(102, 102, 102, 128);
  theme.dungeon.grid_text = RGBA(255, 255, 255, 204);
  theme.dungeon.room_border = RGBA(128, 128, 128, 255);
  theme.dungeon.room_border_dark = RGBA(51, 51, 51, 255);
  theme.dungeon.sprite_layer0 = RGBA(77, 204, 77, 255);  // Green
  theme.dungeon.sprite_layer1 = RGBA(77, 77, 204, 255);  // Blue
  theme.dungeon.sprite_layer2 = RGBA(77, 77, 204, 255);
  theme.dungeon.outline_layer0 = RGBA(255, 51, 51, 255);  // Red
  theme.dungeon.outline_layer1 = RGBA(51, 255, 51, 255);  // Green
  theme.dungeon.outline_layer2 = RGBA(51, 51, 255, 255);  // Blue

  // Chat/agent colors
  theme.agent.user_message = RGBA(102, 179, 255, 255);
  theme.agent.agent_message = RGBA(102, 230, 102, 255);
  theme.agent.system_message = RGBA(179, 179, 179, 255);
  theme.agent.text_secondary = theme.text_secondary;
  theme.agent.json_text = RGBA(230, 179, 102, 255);
  theme.agent.command_text = RGBA(230, 102, 102, 255);
  theme.agent.code_background = RGBA(26, 26, 31, 255);

  theme.agent.panel_bg = theme.child_bg;
  theme.agent.panel_bg_darker = RGBA(0, 0, 0, 50);
  theme.agent.panel_border = RGBA(92, 115, 92, 115);
  theme.agent.accent = theme.accent;

  theme.agent.status_active = theme.success;
  theme.agent.status_inactive = theme.text_disabled;
  theme.agent.status_success = theme.success;
  theme.agent.status_warning = theme.warning;
  theme.agent.status_error = theme.error;

  theme.agent.provider_ollama = RGBA(230, 230, 230, 255);
  theme.agent.provider_gemini = RGBA(77, 153, 230, 255);
  theme.agent.provider_mock = RGBA(128, 128, 128, 255);
  theme.agent.provider_openai =
      RGBA(51, 204, 153, 255);  // Teal/green for OpenAI

  theme.agent.collaboration_active = theme.success;
  theme.agent.collaboration_inactive = theme.text_disabled;

  theme.agent.proposal_panel_bg = RGBA(38, 38, 46, 255);
  theme.agent.proposal_accent = RGBA(102, 153, 230, 255);
  theme.agent.button_copy = RGBA(77, 77, 89, 255);
  theme.agent.button_copy_hover = RGBA(102, 102, 115, 255);
  theme.agent.gradient_top = theme.primary;
  theme.agent.gradient_bottom = theme.secondary;

  // Apply original style settings
  theme.window_rounding = 2.0f;
  theme.frame_rounding = 4.0f;
  theme.scrollbar_rounding = 4.0f;
  theme.tab_rounding = 3.0f;
  theme.window_border_size = 1.0f;
  theme.frame_border_size = 1.0f;
  theme.enable_glow_effects = false;

  // Hydrate semantic/interaction defaults so the fallback matches the
  // file-backed theme when LoadThemeFromFile can't reach assets/themes/
  // (e.g. test binaries whose working directory doesn't contain the bundle).
  ApplySmartDefaults(theme);

  themes_["YAZE Tre"] = theme;
}

void ThemeManager::CreateBuiltInAppearanceThemes() {
  for (const bool dark : {true, false}) {
    const Color accent = dark ? RGBA(133, 169, 210) : RGBA(51, 94, 143);
    Theme theme = GenerateThemeFromAccent(accent, dark);
    theme.name = dark ? kCharcoalThemeName : kStudioLightThemeName;
    theme.description = dark ? "Charcoal with a slate-blue accent"
                             : "Soft white with a slate-blue accent";
    theme.author = "YAZE Team";

    const Color background = dark ? RGBA(28, 29, 31) : RGBA(247, 248, 250);
    const Color surface = dark ? RGBA(35, 36, 39) : RGBA(255, 255, 255);
    const Color chrome = dark ? RGBA(39, 41, 44) : RGBA(239, 241, 244);
    const Color idle = dark ? RGBA(46, 48, 52) : RGBA(232, 235, 239);
    const Color hover = dark ? RGBA(55, 58, 63) : RGBA(222, 227, 234);
    const Color selected = dark ? RGBA(61, 73, 87) : RGBA(210, 222, 237);
    const Color border = dark ? RGBA(66, 69, 75) : RGBA(190, 198, 210);

    theme.background = theme.window_bg = background;
    theme.surface = theme.child_bg = theme.popup_bg = theme.modal_bg = surface;
    theme.menu_bar_bg = theme.title_bg = theme.title_bg_active = chrome;
    theme.title_bg_collapsed = chrome;
    theme.editor_background = background;
    theme.docking_empty_bg = background;
    theme.scrollbar_bg = background;

    theme.button = theme.header = theme.tab = idle;
    theme.button_hovered = theme.header_hovered = theme.tab_hovered = hover;
    theme.button_active = theme.header_active = theme.tab_active = selected;
    theme.tab_unfocused = theme.tab_dimmed = chrome;
    theme.tab_unfocused_active = theme.tab_dimmed_selected = hover;
    theme.frame_bg = surface;
    theme.frame_bg_hovered = idle;
    theme.frame_bg_active = selected;
    theme.border = theme.separator = border;
    theme.table_header_bg = chrome;
    theme.table_border_light = theme.table_border_strong = border;
    theme.table_row_bg_alt = chrome.WithAlpha(0.55f);
    theme.scrollbar_grab = border;
    theme.scrollbar_grab_hovered = theme.scrollbar_grab_active = accent;
    theme.text_primary = dark ? RGBA(236, 239, 243) : RGBA(33, 38, 45);
    theme.text_secondary = dark ? RGBA(174, 181, 191) : RGBA(78, 86, 98);
    theme.text_disabled = dark ? RGBA(128, 134, 144) : RGBA(110, 117, 128);
    theme.secondary = theme.accent;
    theme.code_background = surface;
    theme.agent.panel_bg = theme.agent.code_background = surface;
    theme.agent.panel_bg_darker = background;
    theme.agent.panel_border = border;
    theme.agent.text_secondary = theme.agent.system_message =
        theme.text_secondary;
    if (!dark) {
      theme.agent.command_text = theme.error = RGBA(166, 49, 59);
      theme.agent.json_text = theme.warning = RGBA(123, 82, 18);
      theme.agent.agent_message = theme.success = RGBA(33, 110, 65);
      theme.agent.user_message = theme.info = accent;
      theme.agent.status_error = theme.error;
      theme.agent.status_warning = theme.warning;
      theme.agent.status_success = theme.success;
    }
    theme.enable_animations = false;
    themes_[theme.name] = std::move(theme);
  }
}

absl::Status ThemeManager::LoadThemeFromFile(const std::string& filepath) {
  // Try multiple possible paths where theme files might be located
  std::vector<std::string> possible_paths = {filepath};  // Absolute path
  // Prefer the robust asset search (exe-dir, ~/.yaze, /usr/share, repo-relative)
  // so installed/double-click launches resolve bundled themes too.
  if (auto found = util::PlatformPaths::FindAsset("themes/" + filepath);
      found.ok()) {
    possible_paths.push_back(found->string());
  }
  possible_paths.push_back("assets/themes/" + filepath);  // Relative build dir
  possible_paths.push_back("../assets/themes/" + filepath);  // Relative bin dir
  possible_paths.push_back(util::GetResourcePath(
      "assets/themes/" + filepath));  // Platform-specific resource path

  std::ifstream file;
  std::string successful_path;

  for (const auto& path : possible_paths) {
    file.open(path);
    if (file.is_open()) {
      successful_path = path;
      break;
    } else {
      file.clear();  // Clear any error flags before trying next path
    }
  }

  if (!file.is_open()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Cannot open theme file: %s (tried %zu paths)",
                        filepath, possible_paths.size()));
  }

  std::string content((std::istreambuf_iterator<char>(file)),
                      std::istreambuf_iterator<char>());
  file.close();

  if (content.empty()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Theme file is empty: %s", successful_path));
  }

  Theme theme;
  std::set<std::string> declared_keys;
  auto parse_status = ParseThemeFile(content, theme, &declared_keys);
  if (!parse_status.ok()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Failed to parse theme file %s: %s", successful_path,
                        parse_status.message()));
  }

  if (theme.name.empty()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Theme file missing name: %s", successful_path));
  }

  // Fill in any missing properties with smart defaults, leaving alone every
  // field the file named — including ones it deliberately set to black.
  ApplySmartDefaults(theme, declared_keys);

  themes_[theme.name] = theme;
  // Remember where the theme came from. Display-name-derived paths won't round-
  // trip for presets like "Majora's Moon" (filename: majoras_moon.theme) or
  // "Tokyo Night" (tokyo_night.theme); GetCurrentThemeFilePath consults this
  // map first so "Save Over Current" works without guessing.
  theme_file_paths_[theme.name] = successful_path;
  return absl::OkStatus();
}

absl::Status ThemeManager::ParseThemeFile(
    const std::string& content, Theme& theme,
    std::set<std::string>* declared_keys) {
  std::istringstream stream(content);
  std::string line;
  std::string current_section;

  while (std::getline(stream, line)) {
    // Skip empty lines and comments
    if (line.empty() || line[0] == '#') {
      continue;
    }

    // Check for section headers [section_name]
    if (line[0] == '[' && line.back() == ']') {
      current_section = line.substr(1, line.length() - 2);
      continue;
    }

    size_t eq_pos = line.find('=');
    if (eq_pos == std::string::npos) {
      continue;
    }

    std::string key = line.substr(0, eq_pos);
    std::string value = line.substr(eq_pos + 1);

    // Trim whitespace and comments
    key.erase(0, key.find_first_not_of(" \t"));
    key.erase(key.find_last_not_of(" \t") + 1);
    value.erase(0, value.find_first_not_of(" \t"));

    // Remove inline comments
    size_t comment_pos = value.find('#');
    if (comment_pos != std::string::npos) {
      value = value.substr(0, comment_pos);
    }
    value.erase(value.find_last_not_of(" \t") + 1);

    // Record what the file actually named, before any section dispatch. Keys
    // are unique across sections here, so one set is enough.
    if (declared_keys != nullptr) {
      declared_keys->insert(key);
    }

    // Parse based on section
    if (current_section == "colors") {
      Color color = ParseColorFromString(value);

      if (key == "primary")
        theme.primary = color;
      else if (key == "secondary")
        theme.secondary = color;
      else if (key == "accent")
        theme.accent = color;
      else if (key == "background")
        theme.background = color;
      else if (key == "surface")
        theme.surface = color;
      else if (key == "error")
        theme.error = color;
      else if (key == "warning")
        theme.warning = color;
      else if (key == "success")
        theme.success = color;
      else if (key == "info")
        theme.info = color;
      else if (key == "text_primary")
        theme.text_primary = color;
      else if (key == "text_secondary")
        theme.text_secondary = color;
      else if (key == "text_disabled")
        theme.text_disabled = color;
      else if (key == "window_bg")
        theme.window_bg = color;
      else if (key == "child_bg")
        theme.child_bg = color;
      else if (key == "popup_bg")
        theme.popup_bg = color;
      else if (key == "button")
        theme.button = color;
      else if (key == "button_hovered")
        theme.button_hovered = color;
      else if (key == "button_active")
        theme.button_active = color;
      else if (key == "frame_bg")
        theme.frame_bg = color;
      else if (key == "frame_bg_hovered")
        theme.frame_bg_hovered = color;
      else if (key == "frame_bg_active")
        theme.frame_bg_active = color;
      else if (key == "header")
        theme.header = color;
      else if (key == "header_hovered")
        theme.header_hovered = color;
      else if (key == "header_active")
        theme.header_active = color;
      else if (key == "tab")
        theme.tab = color;
      else if (key == "tab_hovered")
        theme.tab_hovered = color;
      else if (key == "tab_active")
        theme.tab_active = color;
      else if (key == "menu_bar_bg")
        theme.menu_bar_bg = color;
      else if (key == "title_bg")
        theme.title_bg = color;
      else if (key == "title_bg_active")
        theme.title_bg_active = color;
      else if (key == "title_bg_collapsed")
        theme.title_bg_collapsed = color;
      else if (key == "separator")
        theme.separator = color;
      else if (key == "separator_hovered")
        theme.separator_hovered = color;
      else if (key == "separator_active")
        theme.separator_active = color;
      else if (key == "scrollbar_bg")
        theme.scrollbar_bg = color;
      else if (key == "scrollbar_grab")
        theme.scrollbar_grab = color;
      else if (key == "scrollbar_grab_hovered")
        theme.scrollbar_grab_hovered = color;
      else if (key == "scrollbar_grab_active")
        theme.scrollbar_grab_active = color;
      else if (key == "border")
        theme.border = color;
      else if (key == "border_shadow")
        theme.border_shadow = color;
      else if (key == "resize_grip")
        theme.resize_grip = color;
      else if (key == "resize_grip_hovered")
        theme.resize_grip_hovered = color;
      else if (key == "resize_grip_active")
        theme.resize_grip_active = color;
      else if (key == "check_mark")
        theme.check_mark = color;
      else if (key == "slider_grab")
        theme.slider_grab = color;
      else if (key == "slider_grab_active")
        theme.slider_grab_active = color;
      else if (key == "input_text_cursor")
        theme.input_text_cursor = color;
      else if (key == "nav_cursor")
        theme.nav_cursor = color;
      else if (key == "nav_windowing_highlight")
        theme.nav_windowing_highlight = color;
      else if (key == "nav_windowing_dim_bg")
        theme.nav_windowing_dim_bg = color;
      else if (key == "modal_window_dim_bg")
        theme.modal_window_dim_bg = color;
      else if (key == "text_selected_bg")
        theme.text_selected_bg = color;
      else if (key == "drag_drop_target")
        theme.drag_drop_target = color;
      else if (key == "table_header_bg")
        theme.table_header_bg = color;
      else if (key == "table_border_strong")
        theme.table_border_strong = color;
      else if (key == "table_border_light")
        theme.table_border_light = color;
      else if (key == "table_row_bg")
        theme.table_row_bg = color;
      else if (key == "table_row_bg_alt")
        theme.table_row_bg_alt = color;
      else if (key == "text_link")
        theme.text_link = color;
      else if (key == "plot_lines")
        theme.plot_lines = color;
      else if (key == "plot_lines_hovered")
        theme.plot_lines_hovered = color;
      else if (key == "plot_histogram")
        theme.plot_histogram = color;
      else if (key == "plot_histogram_hovered")
        theme.plot_histogram_hovered = color;
      else if (key == "tree_lines")
        theme.tree_lines = color;
      else if (key == "tab_dimmed")
        theme.tab_dimmed = color;
      else if (key == "tab_dimmed_selected")
        theme.tab_dimmed_selected = color;
      else if (key == "tab_dimmed_selected_overline")
        theme.tab_dimmed_selected_overline = color;
      else if (key == "tab_selected_overline")
        theme.tab_selected_overline = color;
      else if (key == "text_highlight")
        theme.text_highlight = color;
      else if (key == "link_hover")
        theme.link_hover = color;
      else if (key == "code_background")
        theme.code_background = color;
      else if (key == "success_light")
        theme.success_light = color;
      else if (key == "warning_light")
        theme.warning_light = color;
      else if (key == "error_light")
        theme.error_light = color;
      else if (key == "info_light")
        theme.info_light = color;
      else if (key == "active_selection")
        theme.active_selection = color;
      else if (key == "hover_highlight")
        theme.hover_highlight = color;
      else if (key == "focus_border")
        theme.focus_border = color;
      else if (key == "disabled_overlay")
        theme.disabled_overlay = color;
      else if (key == "editor_background")
        theme.editor_background = color;
      else if (key == "editor_grid")
        theme.editor_grid = color;
      else if (key == "editor_cursor")
        theme.editor_cursor = color;
      else if (key == "editor_selection")
        theme.editor_selection = color;
      else if (key == "docking_preview")
        theme.docking_preview = color;
      else if (key == "docking_empty_bg")
        theme.docking_empty_bg = color;
      else if (key == "entrance_color")
        theme.entrance_color = color;
      else if (key == "hole_color")
        theme.hole_color = color;
      else if (key == "exit_color")
        theme.exit_color = color;
      else if (key == "item_color")
        theme.item_color = color;
      else if (key == "sprite_color")
        theme.sprite_color = color;
      else if (key == "transport_color")
        theme.transport_color = color;
      else if (key == "music_zone_color")
        theme.music_zone_color = color;
    } else if (current_section == "style") {
      // A malformed number must not throw: themes load from the ThemeManager
      // singleton's constructor, where an exception ends the process. Keep the
      // field's current value instead.
      auto parse_float = [](const std::string& text, float fallback) -> float {
        try {
          return std::stof(text);
        } catch (const std::exception&) {
          return fallback;
        }
      };
      if (key == "window_rounding")
        theme.window_rounding = parse_float(value, theme.window_rounding);
      else if (key == "frame_rounding")
        theme.frame_rounding = parse_float(value, theme.frame_rounding);
      else if (key == "scrollbar_rounding")
        theme.scrollbar_rounding = parse_float(value, theme.scrollbar_rounding);
      else if (key == "grab_rounding")
        theme.grab_rounding = parse_float(value, theme.grab_rounding);
      else if (key == "tab_rounding")
        theme.tab_rounding = parse_float(value, theme.tab_rounding);
      else if (key == "window_border_size")
        theme.window_border_size = parse_float(value, theme.window_border_size);
      else if (key == "frame_border_size")
        theme.frame_border_size = parse_float(value, theme.frame_border_size);
      else if (key == "enable_animations")
        theme.enable_animations = (value == "true");
      else if (key == "enable_glow_effects")
        theme.enable_glow_effects = (value == "true");
      else if (key == "animation_speed")
        theme.animation_speed = parse_float(value, theme.animation_speed);
    } else if (current_section == "" || current_section == "metadata") {
      // Top-level metadata
      if (key == "name")
        theme.name = value;
      else if (key == "description")
        theme.description = value;
      else if (key == "author")
        theme.author = value;
    }
  }

  return absl::OkStatus();
}

void ThemeManager::ApplySmartDefaults(
    Theme& theme, const std::set<std::string>& declared_keys) {
  // A key absent from a .theme file leaves its field default-constructed, and
  // Color declares `alpha = 1.0f`, so an omitted field reads as opaque black
  // rather than transparent black. Detecting "unset" by value alone therefore
  // cannot distinguish an omitted field from one the author deliberately set
  // to black — and the parser accepts black for text, backgrounds and borders,
  // where it is an entirely reasonable choice on a light or OLED theme.
  //
  // So the value test only applies to fields the file did NOT declare. Callers
  // that build a Theme in code (Classic YAZE, GenerateThemeFromAccent) pass no
  // declared keys, which is correct: nothing was declared, so every field with
  // a default-looking value is genuinely unset.
  auto declared = [&declared_keys](const char* key) {
    return key != nullptr && declared_keys.count(key) != 0;
  };
  auto looks_default = [](const Color& color) {
    return color.red == 0.0f && color.green == 0.0f && color.blue == 0.0f &&
           (color.alpha == 0.0f || color.alpha == 1.0f);
  };
  auto is_unset = [&](const Color& color, const char* key = nullptr) {
    return !declared(key) && looks_default(color);
  };
  // Legacy theme files often omit newer semantic fields, which then remain at
  // default-constructed opaque black. Treat that as "missing" for
  // semantic/interaction colors to avoid black overlays and handles.
  auto needs_semantic_default = [&](const Color& color,
                                    const char* key = nullptr) {
    return is_unset(color, key);
  };

  // Seed the five source colors FIRST. Around twenty fields below derive from
  // accent/error/warning/success/info, but nothing guaranteed those were set:
  // a theme file that omits `info` handed black to text_link, plot_histogram,
  // text_highlight, info_light and selection_secondary. Every shipped preset
  // declares all five, which is why this never surfaced — a minimal or
  // hand-written theme is not so lucky.
  //
  // The status colors are fixed rather than accent-derived on purpose: red
  // means error and green means success regardless of the theme's hue, which
  // ThemeGeneratorTest.StatusColorsAreStableAcrossAccents pins. Values match
  // GenerateThemeFromAccent so both paths agree.
  if (is_unset(theme.accent, "accent")) {
    theme.accent = is_unset(theme.primary, "primary")
                       ? Color{0.35f, 0.70f, 0.95f, 1.0f}
                       : theme.primary;
  }
  if (is_unset(theme.error, "error")) {
    theme.error = Color{0.90f, 0.30f, 0.30f, 1.0f};
  }
  if (is_unset(theme.warning, "warning")) {
    theme.warning = Color{0.95f, 0.75f, 0.25f, 1.0f};
  }
  if (is_unset(theme.success, "success")) {
    theme.success = Color{0.30f, 0.85f, 0.45f, 1.0f};
  }
  if (is_unset(theme.info, "info")) {
    theme.info = Color{0.35f, 0.70f, 0.95f, 1.0f};
  }

  // WCAG contrast enforcement (audits R2 & R3):
  // - Lift text_disabled to >= 3.0:1 against window_bg across all presets.
  // - Darken status colors (error/warning/success/info) to >= 4.5:1 on light
  //   themes so status text and pills stay legible on pale grounds.
  const Color contrast_bg = ResolveContrastBackground(theme);
  theme.text_disabled = EnsureContrastAgainst(theme.text_disabled, contrast_bg,
                                              kMinDisabledContrastTarget);
  if (IsLightContrastBackground(contrast_bg)) {
    theme.error = EnsureContrastAgainst(theme.error, contrast_bg,
                                        kMinStatusContrastTarget);
    theme.warning = EnsureContrastAgainst(theme.warning, contrast_bg,
                                          kMinStatusContrastTarget);
    theme.success = EnsureContrastAgainst(theme.success, contrast_bg,
                                          kMinStatusContrastTarget);
    theme.info = EnsureContrastAgainst(theme.info, contrast_bg,
                                       kMinStatusContrastTarget);
  }

  // Helper to create a color with modified alpha
  auto with_alpha = [](const Color& color, float alpha) {
    return Color{color.red, color.green, color.blue, alpha};
  };

  // Helper to lighten a color
  auto lighten = [](const Color& color, float amount) {
    return Color{std::min(1.0f, color.red + amount),
                 std::min(1.0f, color.green + amount),
                 std::min(1.0f, color.blue + amount), color.alpha};
  };

  // Helper to darken a color
  auto darken = [](const Color& color, float amount) {
    return Color{std::max(0.0f, color.red - amount),
                 std::max(0.0f, color.green - amount),
                 std::max(0.0f, color.blue - amount), color.alpha};
  };
  auto darken_with_floor = [](const Color& color, float amount,
                              float floor = 0.03f) {
    return Color{std::max(floor, color.red - amount),
                 std::max(floor, color.green - amount),
                 std::max(floor, color.blue - amount), color.alpha};
  };
  auto is_effectively_transparent = [](const Color& color) {
    return color.alpha <= 0.01f;
  };

  // Borders and separators
  if (is_unset(theme.border, "border")) {
    theme.border = theme.primary;
  }
  if (is_unset(theme.border_shadow, "border_shadow")) {
    theme.border_shadow = RGBA(0, 0, 0, 0);
  }
  if (is_unset(theme.separator, "separator")) {
    theme.separator = with_alpha(theme.secondary, 0.6f);
  }
  if (is_unset(theme.separator_hovered, "separator_hovered")) {
    theme.separator_hovered = with_alpha(theme.primary, 0.8f);
  }
  if (is_unset(theme.separator_active, "separator_active")) {
    theme.separator_active = theme.accent;
  }

  // Scrollbars
  if (is_unset(theme.scrollbar_bg, "scrollbar_bg")) {
    theme.scrollbar_bg = with_alpha(theme.surface, 0.6f);
  }
  if (is_unset(theme.scrollbar_grab, "scrollbar_grab")) {
    theme.scrollbar_grab = with_alpha(theme.secondary, 0.5f);
  }
  if (is_unset(theme.scrollbar_grab_hovered, "scrollbar_grab_hovered")) {
    theme.scrollbar_grab_hovered = with_alpha(theme.secondary, 0.7f);
  }
  if (is_unset(theme.scrollbar_grab_active, "scrollbar_grab_active")) {
    theme.scrollbar_grab_active = with_alpha(theme.secondary, 0.9f);
  }

  // Resize grips
  if (is_unset(theme.resize_grip, "resize_grip")) {
    theme.resize_grip = RGBA(255, 255, 255, 26);
  }
  if (is_unset(theme.resize_grip_hovered, "resize_grip_hovered")) {
    theme.resize_grip_hovered = with_alpha(theme.accent, 0.6f);
  }
  if (is_unset(theme.resize_grip_active, "resize_grip_active")) {
    theme.resize_grip_active = with_alpha(theme.accent, 0.9f);
  }

  // Controls
  if (is_unset(theme.check_mark, "check_mark")) {
    theme.check_mark = lighten(theme.accent, 0.2f);
  }
  if (is_unset(theme.slider_grab, "slider_grab")) {
    theme.slider_grab = theme.primary;
  }
  if (is_unset(theme.slider_grab_active, "slider_grab_active")) {
    theme.slider_grab_active = theme.accent;
  }

  // Tables
  if (is_unset(theme.table_header_bg, "table_header_bg")) {
    theme.table_header_bg = theme.header;
  }
  if (is_unset(theme.table_border_strong, "table_border_strong")) {
    theme.table_border_strong = theme.secondary;
  }
  if (is_unset(theme.table_border_light, "table_border_light")) {
    theme.table_border_light = with_alpha(theme.surface, 0.5f);
  }
  if (is_unset(theme.table_row_bg, "table_row_bg")) {
    theme.table_row_bg = RGBA(0, 0, 0, 0);
  }
  if (is_unset(theme.table_row_bg_alt, "table_row_bg_alt")) {
    theme.table_row_bg_alt = RGBA(255, 255, 255, 20);
  }

  // Links
  if (is_unset(theme.text_link, "text_link")) {
    theme.text_link = theme.info;
  }

  // Plots. No .theme file ships these, so without a fallback every preset
  // draws ImGui plots and histograms in opaque black.
  if (is_unset(theme.plot_lines, "plot_lines")) {
    theme.plot_lines = theme.accent;
  }
  if (is_unset(theme.plot_lines_hovered, "plot_lines_hovered")) {
    theme.plot_lines_hovered = lighten(theme.accent, 0.15f);
  }
  if (is_unset(theme.plot_histogram, "plot_histogram")) {
    theme.plot_histogram = theme.info;
  }
  if (is_unset(theme.plot_histogram_hovered, "plot_histogram_hovered")) {
    theme.plot_histogram_hovered = lighten(theme.info, 0.15f);
  }

  // Navigation and special elements
  if (is_unset(theme.input_text_cursor, "input_text_cursor")) {
    theme.input_text_cursor = theme.text_primary;
  }
  if (is_unset(theme.nav_cursor, "nav_cursor")) {
    theme.nav_cursor = theme.accent;
  }
  theme.nav_cursor =
      EnsureContrastAgainst(theme.nav_cursor.WithAlpha(1.0f), contrast_bg,
                            kMinNavCursorContrastTarget);
  if (is_unset(theme.nav_windowing_highlight, "nav_windowing_highlight")) {
    theme.nav_windowing_highlight = with_alpha(theme.accent, 0.8f);
  }
  if (is_unset(theme.nav_windowing_dim_bg, "nav_windowing_dim_bg")) {
    theme.nav_windowing_dim_bg = RGBA(0, 0, 0, 128);
  }
  if (is_unset(theme.modal_window_dim_bg, "modal_window_dim_bg")) {
    theme.modal_window_dim_bg = RGBA(0, 0, 0, 100);
  }
  if (is_unset(theme.text_selected_bg, "text_selected_bg")) {
    theme.text_selected_bg = with_alpha(theme.primary, 0.4f);
  }
  if (is_unset(theme.drag_drop_target, "drag_drop_target")) {
    theme.drag_drop_target = with_alpha(theme.accent, 0.8f);
  }

  // Docking
  if (is_unset(theme.docking_preview, "docking_preview")) {
    theme.docking_preview = with_alpha(theme.primary, 0.7f);
  }
  if (is_unset(theme.docking_empty_bg, "docking_empty_bg")) {
    theme.docking_empty_bg = theme.header;
  }

  // Tree
  if (is_unset(theme.tree_lines, "tree_lines")) {
    theme.tree_lines = with_alpha(theme.separator, 0.6f);
  }

  // Tab variations
  if (is_unset(theme.tab_dimmed, "tab_dimmed")) {
    theme.tab_dimmed = darken(theme.tab, 0.1f);
  }
  if (is_unset(theme.tab_dimmed_selected, "tab_dimmed_selected")) {
    theme.tab_dimmed_selected = darken(theme.tab_active, 0.1f);
  }
  if (is_unset(theme.tab_dimmed_selected_overline,
               "tab_dimmed_selected_overline")) {
    theme.tab_dimmed_selected_overline = theme.accent;
  }
  if (is_unset(theme.tab_selected_overline, "tab_selected_overline")) {
    theme.tab_selected_overline = theme.accent;
  }

  // Surface variants (if missing)
  if (is_unset(theme.surface, "surface")) {
    theme.surface = theme.background;
  }
  if (is_unset(theme.modal_bg)) {
    theme.modal_bg = theme.popup_bg;
  }

  // Enhanced semantic colors
  if (needs_semantic_default(theme.text_highlight, "text_highlight")) {
    theme.text_highlight = with_alpha(theme.info, 0.25f);
  }
  if (needs_semantic_default(theme.link_hover, "link_hover")) {
    theme.link_hover = lighten(theme.text_link, 0.12f);
  }
  if (needs_semantic_default(theme.code_background, "code_background")) {
    theme.code_background = darken_with_floor(theme.surface, 0.08f);
  }
  if (needs_semantic_default(theme.success_light, "success_light")) {
    theme.success_light = lighten(theme.success, 0.15f);
  }
  if (needs_semantic_default(theme.warning_light, "warning_light")) {
    theme.warning_light = lighten(theme.warning, 0.12f);
  }
  if (needs_semantic_default(theme.error_light, "error_light")) {
    theme.error_light = lighten(theme.error, 0.18f);
  }
  if (needs_semantic_default(theme.info_light, "info_light")) {
    theme.info_light = lighten(theme.info, 0.12f);
  }

  // Selection sources first: the UI state colors below derive from them.
  if (needs_semantic_default(theme.selection_primary)) {
    theme.selection_primary = theme.warning;
  }
  if (needs_semantic_default(theme.selection_secondary)) {
    theme.selection_secondary = theme.info;
  }

  // UI state colors
  if (needs_semantic_default(theme.active_selection, "active_selection")) {
    theme.active_selection = with_alpha(theme.selection_primary, 0.35f);
  }
  if (needs_semantic_default(theme.hover_highlight, "hover_highlight")) {
    theme.hover_highlight = with_alpha(theme.selection_secondary, 0.2f);
  }
  if (needs_semantic_default(theme.focus_border, "focus_border")) {
    theme.focus_border = theme.primary;
  }
  if (needs_semantic_default(theme.disabled_overlay, "disabled_overlay")) {
    theme.disabled_overlay = with_alpha(theme.background, 0.5f);
  }

  // Editor-specific defaults
  if (needs_semantic_default(theme.editor_background, "editor_background")) {
    theme.editor_background =
        (theme.background.red <= 0.01f && theme.background.green <= 0.01f &&
         theme.background.blue <= 0.01f)
            ? RGBA(8, 8, 10, 255)
            : theme.background;
  }
  if (needs_semantic_default(theme.editor_grid, "editor_grid")) {
    theme.editor_grid = with_alpha(theme.text_secondary, 0.2f);
  }
  if (needs_semantic_default(theme.editor_cursor, "editor_cursor")) {
    theme.editor_cursor = theme.text_primary;
  }
  if (needs_semantic_default(theme.editor_selection, "editor_selection")) {
    theme.editor_selection = with_alpha(theme.primary, 0.3f);
  }

  // Interaction defaults
  if (needs_semantic_default(theme.selection_hover)) {
    theme.selection_hover = with_alpha(theme.text_primary, 0.2f);
  }
  if (needs_semantic_default(theme.selection_pulsing)) {
    theme.selection_pulsing = with_alpha(theme.text_primary, 0.8f);
  }
  if (needs_semantic_default(theme.selection_handle)) {
    theme.selection_handle = theme.text_primary;
  }
  if (needs_semantic_default(theme.drag_preview)) {
    theme.drag_preview = with_alpha(theme.secondary, 0.4f);
  }
  if (needs_semantic_default(theme.drag_preview_outline)) {
    theme.drag_preview_outline = with_alpha(theme.secondary, 0.8f);
  }

  // Overworld entity marker defaults. These used to borrow the status colors
  // (entrance=success, exit=error, item=warning, sprite=info), which painted
  // exits red and sprites blue and tied marker colors to each theme's status
  // palette. They are fixed per entity type now; a theme can still override
  // any of them by declaring the key.
  if (needs_semantic_default(theme.entrance_color, "entrance_color")) {
    theme.entrance_color = EntityMarkerDefaults::Entrance();
  }
  if (needs_semantic_default(theme.hole_color, "hole_color")) {
    theme.hole_color = EntityMarkerDefaults::Hole();
  }
  if (needs_semantic_default(theme.exit_color, "exit_color")) {
    theme.exit_color = EntityMarkerDefaults::Exit();
  }
  if (needs_semantic_default(theme.item_color, "item_color")) {
    theme.item_color = EntityMarkerDefaults::Item();
  }
  if (needs_semantic_default(theme.sprite_color, "sprite_color")) {
    theme.sprite_color = EntityMarkerDefaults::Sprite();
  }
  if (needs_semantic_default(theme.transport_color, "transport_color")) {
    theme.transport_color = lighten(theme.secondary, 0.2f);
  }
  if (needs_semantic_default(theme.music_zone_color, "music_zone_color")) {
    theme.music_zone_color = darken(theme.warning, 0.1f);
  }

  // Dungeon semantic defaults
  if (needs_semantic_default(theme.dungeon.selection_primary)) {
    theme.dungeon.selection_primary = theme.selection_primary;
  }
  if (needs_semantic_default(theme.dungeon.selection_secondary)) {
    theme.dungeon.selection_secondary = theme.selection_secondary;
  }
  if (needs_semantic_default(theme.dungeon.selection_pulsing)) {
    theme.dungeon.selection_pulsing = theme.selection_pulsing;
  }
  if (needs_semantic_default(theme.dungeon.selection_handle)) {
    theme.dungeon.selection_handle = theme.selection_handle;
  }
  if (needs_semantic_default(theme.dungeon.drag_preview)) {
    theme.dungeon.drag_preview = theme.drag_preview;
  }
  if (needs_semantic_default(theme.dungeon.drag_preview_outline)) {
    theme.dungeon.drag_preview_outline = theme.drag_preview_outline;
  }
  if (needs_semantic_default(theme.dungeon.object_wall)) {
    theme.dungeon.object_wall = with_alpha(theme.text_secondary, 1.0f);
  }
  if (needs_semantic_default(theme.dungeon.object_floor)) {
    theme.dungeon.object_floor =
        darken(with_alpha(theme.text_secondary, 1.0f), 0.2f);
  }
  if (needs_semantic_default(theme.dungeon.object_chest)) {
    theme.dungeon.object_chest = theme.warning;
  }
  if (needs_semantic_default(theme.dungeon.object_door)) {
    theme.dungeon.object_door = darken(theme.warning, 0.45f);
  }
  if (needs_semantic_default(theme.dungeon.object_pot)) {
    theme.dungeon.object_pot = darken(theme.warning, 0.25f);
  }
  if (needs_semantic_default(theme.dungeon.object_stairs)) {
    theme.dungeon.object_stairs = lighten(theme.warning, 0.1f);
  }
  if (needs_semantic_default(theme.dungeon.object_decoration)) {
    theme.dungeon.object_decoration = theme.success;
  }
  if (needs_semantic_default(theme.dungeon.object_default)) {
    theme.dungeon.object_default = theme.text_secondary;
  }
  if (needs_semantic_default(theme.dungeon.grid_cell_highlight)) {
    theme.dungeon.grid_cell_highlight = with_alpha(theme.success, 0.3f);
  }
  if (needs_semantic_default(theme.dungeon.grid_cell_selected)) {
    theme.dungeon.grid_cell_selected = with_alpha(theme.success, 0.5f);
  }
  if (needs_semantic_default(theme.dungeon.grid_cell_border)) {
    theme.dungeon.grid_cell_border = with_alpha(theme.border, 0.5f);
  }
  if (needs_semantic_default(theme.dungeon.grid_text)) {
    theme.dungeon.grid_text = with_alpha(theme.text_primary, 0.8f);
  }
  if (needs_semantic_default(theme.dungeon.room_border)) {
    theme.dungeon.room_border = with_alpha(theme.text_secondary, 1.0f);
  }
  if (needs_semantic_default(theme.dungeon.room_border_dark)) {
    theme.dungeon.room_border_dark =
        darken(with_alpha(theme.text_secondary, 1.0f), 0.3f);
  }
  if (needs_semantic_default(theme.dungeon.sprite_layer0)) {
    theme.dungeon.sprite_layer0 = theme.success;
  }
  if (needs_semantic_default(theme.dungeon.sprite_layer1)) {
    theme.dungeon.sprite_layer1 = theme.info;
  }
  if (needs_semantic_default(theme.dungeon.sprite_layer2)) {
    theme.dungeon.sprite_layer2 = theme.info;
  }
  if (needs_semantic_default(theme.dungeon.outline_layer0)) {
    theme.dungeon.outline_layer0 = theme.error;
  }
  if (needs_semantic_default(theme.dungeon.outline_layer1)) {
    theme.dungeon.outline_layer1 = theme.success;
  }
  if (needs_semantic_default(theme.dungeon.outline_layer2)) {
    theme.dungeon.outline_layer2 = theme.info;
  }

  // Agent semantic defaults
  if (needs_semantic_default(theme.agent.user_message)) {
    theme.agent.user_message = theme.info;
  }
  if (needs_semantic_default(theme.agent.agent_message)) {
    theme.agent.agent_message = theme.success;
  }
  if (needs_semantic_default(theme.agent.system_message)) {
    theme.agent.system_message = theme.text_secondary;
  }
  if (needs_semantic_default(theme.agent.text_secondary)) {
    theme.agent.text_secondary = theme.text_secondary;
  }
  if (needs_semantic_default(theme.agent.json_text)) {
    theme.agent.json_text = theme.warning;
  }
  if (needs_semantic_default(theme.agent.command_text)) {
    theme.agent.command_text = theme.error;
  }
  if (needs_semantic_default(theme.agent.code_background)) {
    theme.agent.code_background = darken_with_floor(theme.surface, 0.1f);
  }
  if (needs_semantic_default(theme.agent.panel_bg)) {
    theme.agent.panel_bg = is_effectively_transparent(theme.child_bg)
                               ? with_alpha(theme.surface, 0.95f)
                               : theme.child_bg;
  }
  if (needs_semantic_default(theme.agent.panel_bg_darker)) {
    theme.agent.panel_bg_darker = darken_with_floor(
        with_alpha(theme.agent.panel_bg, theme.agent.panel_bg.alpha), 0.06f,
        0.02f);
  }
  if (needs_semantic_default(theme.agent.panel_border)) {
    // Editor panels use this compatibility palette too. Keep panel separation
    // visible without repeating the theme accent around every nested child.
    theme.agent.panel_border =
        with_alpha(theme.border, std::min(theme.border.alpha, 0.45f));
  }
  if (needs_semantic_default(theme.agent.accent)) {
    theme.agent.accent = theme.accent;
  }
  if (needs_semantic_default(theme.agent.status_active)) {
    theme.agent.status_active = theme.success;
  }
  if (needs_semantic_default(theme.agent.status_inactive)) {
    theme.agent.status_inactive = theme.text_disabled;
  }
  if (needs_semantic_default(theme.agent.status_success)) {
    theme.agent.status_success = theme.success;
  }
  if (needs_semantic_default(theme.agent.status_warning)) {
    theme.agent.status_warning = theme.warning;
  }
  if (needs_semantic_default(theme.agent.status_error)) {
    theme.agent.status_error = theme.error;
  }
  if (needs_semantic_default(theme.agent.provider_ollama)) {
    theme.agent.provider_ollama = theme.text_primary;
  }
  if (needs_semantic_default(theme.agent.provider_gemini)) {
    theme.agent.provider_gemini = theme.info;
  }
  if (needs_semantic_default(theme.agent.provider_mock)) {
    theme.agent.provider_mock = theme.text_disabled;
  }
  if (needs_semantic_default(theme.agent.provider_openai)) {
    theme.agent.provider_openai = theme.success;
  }
  if (needs_semantic_default(theme.agent.collaboration_active)) {
    theme.agent.collaboration_active = theme.success;
  }
  if (needs_semantic_default(theme.agent.collaboration_inactive)) {
    theme.agent.collaboration_inactive = theme.text_disabled;
  }
  if (needs_semantic_default(theme.agent.proposal_panel_bg)) {
    theme.agent.proposal_panel_bg = with_alpha(theme.surface, 1.0f);
  }
  if (needs_semantic_default(theme.agent.proposal_accent)) {
    theme.agent.proposal_accent = theme.info;
  }
  if (needs_semantic_default(theme.agent.button_copy)) {
    theme.agent.button_copy = with_alpha(theme.secondary, 1.0f);
  }
  if (needs_semantic_default(theme.agent.button_copy_hover)) {
    theme.agent.button_copy_hover = lighten(theme.secondary, 0.1f);
  }
  if (needs_semantic_default(theme.agent.gradient_top)) {
    theme.agent.gradient_top = theme.primary;
  }
  if (needs_semantic_default(theme.agent.gradient_bottom)) {
    theme.agent.gradient_bottom = theme.secondary;
  }

  // Readability floor. Hint and secondary text draws in ImGuiCol_TextDisabled
  // and status messages draw in error/warning/success/info, so on several
  // light presets (warning at 2.0-2.4:1 on white) they were hard to read.
  // Lift each to 3:1 against the window, keeping its hue. This runs last so
  // the canvas overlays derived from the status colors above keep their
  // values; only the text-facing tokens move. Classic YAZE already passes.
  constexpr float kMinTextContrast = 3.0f;
  ImVec4 surface = ConvertColorToImVec4(theme.background);
  surface.w = 1.0f;
  surface = CompositeColor(ConvertColorToImVec4(theme.window_bg), surface);
  for (Color* text_color : {&theme.text_disabled, &theme.error, &theme.warning,
                            &theme.success, &theme.info}) {
    *text_color = LiftToContrast(*text_color, surface, kMinTextContrast);
  }
}

Theme ThemeManager::GenerateThemeFromAccent(const Color& accent,
                                            bool dark_mode) {
  Theme theme;
  theme.name = "Custom Accent Theme";
  theme.description = "Generated from accent color";
  theme.author = "YAZE Theme Generator";

  // Get HSL of accent for derivation
  Color::HSL accent_hsl = accent.ToHSL();

  // Generate primary as a slightly darker/less saturated version of accent
  theme.primary = accent;
  theme.accent = accent;

  // Generate secondary with complementary hue shift (30 degrees)
  theme.secondary = accent.ShiftHue(30.0f).Desaturate(0.1f);

  if (dark_mode) {
    // Dark theme: very dark backgrounds, light text
    theme.background = Color::FromHSL(accent_hsl.h, 0.15f, 0.08f);
    theme.surface = Color::FromHSL(accent_hsl.h, 0.12f, 0.12f);
    theme.window_bg = theme.background.WithAlpha(0.95f);
    theme.child_bg = Color::FromHSL(accent_hsl.h, 0.10f, 0.10f).WithAlpha(0.8f);
    theme.popup_bg =
        Color::FromHSL(accent_hsl.h, 0.12f, 0.14f).WithAlpha(0.98f);
    theme.modal_bg = theme.popup_bg;

    // Light text on dark backgrounds
    theme.text_primary = Color{0.95f, 0.95f, 0.95f, 1.0f};
    theme.text_secondary = Color{0.75f, 0.75f, 0.78f, 1.0f};
    theme.text_disabled = Color{0.45f, 0.45f, 0.48f, 1.0f};

    // Buttons derived from accent
    theme.button = accent.Darker(0.15f).Desaturate(0.1f);
    theme.button_hovered = accent;
    theme.button_active = accent.Lighter(0.1f);

    // Frame backgrounds (inputs, etc.)
    theme.frame_bg = Color::FromHSL(accent_hsl.h, 0.08f, 0.15f);
    theme.frame_bg_hovered = Color::FromHSL(accent_hsl.h, 0.12f, 0.20f);
    theme.frame_bg_active = Color::FromHSL(accent_hsl.h, 0.15f, 0.25f);

    // Headers
    theme.header = Color::FromHSL(accent_hsl.h, 0.20f, 0.18f);
    theme.header_hovered = accent.Darker(0.2f);
    theme.header_active = accent.Darker(0.1f);

    // Tabs
    theme.tab = Color::FromHSL(accent_hsl.h, 0.12f, 0.12f);
    theme.tab_hovered = accent.Darker(0.25f);
    theme.tab_active = accent.Darker(0.15f);

    // Title bars
    theme.title_bg = Color::FromHSL(accent_hsl.h, 0.15f, 0.10f);
    theme.title_bg_active = Color::FromHSL(accent_hsl.h, 0.20f, 0.14f);
    theme.title_bg_collapsed = theme.title_bg;

    // Menu bar
    theme.menu_bar_bg = Color::FromHSL(accent_hsl.h, 0.10f, 0.12f);

  } else {
    // Light theme: light backgrounds, dark text
    theme.background = Color::FromHSL(accent_hsl.h, 0.05f, 0.96f);
    theme.surface = Color::FromHSL(accent_hsl.h, 0.08f, 0.94f);
    theme.window_bg = theme.background.WithAlpha(0.98f);
    theme.child_bg = Color::FromHSL(accent_hsl.h, 0.05f, 0.92f).WithAlpha(0.8f);
    theme.popup_bg = Color{1.0f, 1.0f, 1.0f, 0.98f};
    theme.modal_bg = theme.popup_bg;

    // Dark text on light backgrounds
    theme.text_primary = Color{0.12f, 0.12f, 0.15f, 1.0f};
    theme.text_secondary = Color{0.35f, 0.35f, 0.40f, 1.0f};
    theme.text_disabled = Color{0.60f, 0.60f, 0.65f, 1.0f};

    // Buttons derived from accent
    theme.button = accent.Lighter(0.1f);
    theme.button_hovered = accent;
    theme.button_active = accent.Darker(0.1f);

    // Frame backgrounds (inputs, etc.)
    theme.frame_bg = Color::FromHSL(accent_hsl.h, 0.05f, 0.90f);
    theme.frame_bg_hovered = Color::FromHSL(accent_hsl.h, 0.08f, 0.85f);
    theme.frame_bg_active = Color::FromHSL(accent_hsl.h, 0.12f, 0.80f);

    // Headers
    theme.header = Color::FromHSL(accent_hsl.h, 0.08f, 0.88f);
    theme.header_hovered = accent.Lighter(0.2f);
    theme.header_active = accent.Lighter(0.1f);

    // Tabs
    theme.tab = Color::FromHSL(accent_hsl.h, 0.05f, 0.90f);
    theme.tab_hovered = accent.Lighter(0.25f);
    theme.tab_active = accent.Lighter(0.15f);

    // Title bars
    theme.title_bg = Color::FromHSL(accent_hsl.h, 0.05f, 0.92f);
    theme.title_bg_active = Color::FromHSL(accent_hsl.h, 0.10f, 0.88f);
    theme.title_bg_collapsed = theme.title_bg;

    // Menu bar
    theme.menu_bar_bg = Color::FromHSL(accent_hsl.h, 0.05f, 0.94f);
  }

  // Status colors (independent of dark/light mode)
  theme.error = Color{0.90f, 0.30f, 0.30f, 1.0f};
  theme.warning = Color{0.95f, 0.75f, 0.25f, 1.0f};
  theme.success = Color{0.30f, 0.85f, 0.45f, 1.0f};
  theme.info = Color{0.35f, 0.70f, 0.95f, 1.0f};

  // Borders using accent hue
  theme.border = accent.WithAlpha(0.6f);
  theme.border_shadow = Color{0.0f, 0.0f, 0.0f, 0.0f};
  theme.separator = accent.Desaturate(0.3f).WithAlpha(0.4f);
  theme.separator_hovered = accent.WithAlpha(0.7f);
  theme.separator_active = accent;

  // Scrollbars
  theme.scrollbar_bg = dark_mode ? Color::FromHSL(accent_hsl.h, 0.08f, 0.12f)
                                 : Color::FromHSL(accent_hsl.h, 0.05f, 0.88f);
  theme.scrollbar_grab = accent.Darker(0.2f).WithAlpha(0.6f);
  theme.scrollbar_grab_hovered = accent.WithAlpha(0.8f);
  theme.scrollbar_grab_active = accent;

  // Resize grips
  theme.resize_grip = Color{1.0f, 1.0f, 1.0f, 0.1f};
  theme.resize_grip_hovered = accent.WithAlpha(0.6f);
  theme.resize_grip_active = accent;

  // Controls
  theme.check_mark = accent.Lighter(0.2f);
  theme.slider_grab = accent;
  theme.slider_grab_active = accent.Lighter(0.15f);

  // Tables
  theme.table_header_bg = theme.header;
  theme.table_border_strong = accent.Desaturate(0.2f);
  theme.table_border_light = accent.Desaturate(0.4f).WithAlpha(0.5f);
  theme.table_row_bg = Color{0.0f, 0.0f, 0.0f, 0.0f};
  theme.table_row_bg_alt = accent.WithAlpha(0.05f);

  // Links
  theme.text_link = accent.Lighter(0.1f);

  // Navigation
  theme.input_text_cursor = theme.text_primary;
  theme.nav_cursor = accent;
  theme.nav_windowing_highlight = accent.WithAlpha(0.7f);
  theme.nav_windowing_dim_bg = Color{0.0f, 0.0f, 0.0f, 0.5f};
  theme.modal_window_dim_bg = Color{0.0f, 0.0f, 0.0f, 0.4f};
  theme.text_selected_bg = accent.WithAlpha(0.35f);
  theme.drag_drop_target = accent.WithAlpha(0.8f);

  // Docking
  theme.docking_preview = accent.WithAlpha(0.7f);
  theme.docking_empty_bg = theme.menu_bar_bg;

  // Tree lines
  theme.tree_lines = accent.Desaturate(0.3f).WithAlpha(0.4f);

  // Tab variations
  theme.tab_unfocused = theme.tab.Darker(0.05f);
  theme.tab_unfocused_active = theme.tab_active.Darker(0.1f);
  theme.tab_dimmed = theme.tab.Darker(0.1f);
  theme.tab_dimmed_selected = theme.tab_active.Darker(0.05f);
  theme.tab_dimmed_selected_overline = accent;
  theme.tab_selected_overline = accent;

  // Style parameters
  theme.window_rounding = 8.0f;
  theme.frame_rounding = 6.0f;
  theme.scrollbar_rounding = 8.0f;
  theme.grab_rounding = 4.0f;
  theme.tab_rounding = 6.0f;
  theme.window_border_size = 1.0f;
  theme.frame_border_size = 0.0f;

  // Animation settings
  theme.enable_animations = true;
  theme.animation_speed = 1.0f;
  theme.enable_glow_effects = false;

  // Hydrate semantic/editor/dungeon/agent fields. Without this they reach
  // ConvertColorToImVec4 as default-constructed opaque black, unlike every
  // file-loaded theme, which gets these via LoadThemeFromFile.
  ApplySmartDefaults(theme);

  return theme;
}

void ThemeManager::ApplyAccentColor(const Color& accent, bool dark_mode) {
  Theme generated = GenerateThemeFromAccent(accent, dark_mode);
  ApplyTheme(generated);
  current_theme_ = generated;
  current_theme_name_ = "Custom Accent";
  // ApplyTheme(generated) already fired with generated.name; re-fire with the
  // user-visible "Custom Accent" label so persistence records the right value.
  NotifyThemeChanged();
}

Color ThemeManager::ParseColorFromString(const std::string& color_str) const {
  std::vector<std::string> components = absl::StrSplit(color_str, ',');
  if (components.size() != 4) {
    return RGBA(255, 255, 255, 255);  // White fallback
  }

  try {
    int r = std::stoi(components[0]);
    int g = std::stoi(components[1]);
    int b = std::stoi(components[2]);
    int a = std::stoi(components[3]);
    return RGBA(r, g, b, a);
  } catch (...) {
    return RGBA(255, 255, 255, 255);  // White fallback
  }
}

std::string ThemeManager::SerializeTheme(const Theme& theme) const {
  std::ostringstream ss;

  // Helper function to convert color to RGB string
  auto colorToString = [](const Color& c) -> std::string {
    int r = static_cast<int>(c.red * 255.0f + 0.5f);
    int g = static_cast<int>(c.green * 255.0f + 0.5f);
    int b = static_cast<int>(c.blue * 255.0f + 0.5f);
    int a = static_cast<int>(c.alpha * 255.0f + 0.5f);
    return std::to_string(r) + "," + std::to_string(g) + "," +
           std::to_string(b) + "," + std::to_string(a);
  };

  ss << "# yaze Theme File\n";
  ss << "# Generated by YAZE Theme Editor\n";
  ss << "name=" << theme.name << "\n";
  ss << "description=" << theme.description << "\n";
  ss << "author=" << theme.author << "\n";
  ss << "version=1.0\n";
  ss << "\n[colors]\n";

  // Primary colors
  ss << "# Primary colors\n";
  ss << "primary=" << colorToString(theme.primary) << "\n";
  ss << "secondary=" << colorToString(theme.secondary) << "\n";
  ss << "accent=" << colorToString(theme.accent) << "\n";
  ss << "background=" << colorToString(theme.background) << "\n";
  ss << "surface=" << colorToString(theme.surface) << "\n";
  ss << "\n";

  // Status colors
  ss << "# Status colors\n";
  ss << "error=" << colorToString(theme.error) << "\n";
  ss << "warning=" << colorToString(theme.warning) << "\n";
  ss << "success=" << colorToString(theme.success) << "\n";
  ss << "info=" << colorToString(theme.info) << "\n";
  ss << "\n";

  // Text colors
  ss << "# Text colors\n";
  ss << "text_primary=" << colorToString(theme.text_primary) << "\n";
  ss << "text_secondary=" << colorToString(theme.text_secondary) << "\n";
  ss << "text_disabled=" << colorToString(theme.text_disabled) << "\n";
  ss << "\n";

  // Window colors
  ss << "# Window colors\n";
  ss << "window_bg=" << colorToString(theme.window_bg) << "\n";
  ss << "child_bg=" << colorToString(theme.child_bg) << "\n";
  ss << "popup_bg=" << colorToString(theme.popup_bg) << "\n";
  ss << "\n";

  // Interactive elements
  ss << "# Interactive elements\n";
  ss << "button=" << colorToString(theme.button) << "\n";
  ss << "button_hovered=" << colorToString(theme.button_hovered) << "\n";
  ss << "button_active=" << colorToString(theme.button_active) << "\n";
  ss << "frame_bg=" << colorToString(theme.frame_bg) << "\n";
  ss << "frame_bg_hovered=" << colorToString(theme.frame_bg_hovered) << "\n";
  ss << "frame_bg_active=" << colorToString(theme.frame_bg_active) << "\n";
  ss << "\n";

  // Navigation
  ss << "# Navigation\n";
  ss << "header=" << colorToString(theme.header) << "\n";
  ss << "header_hovered=" << colorToString(theme.header_hovered) << "\n";
  ss << "header_active=" << colorToString(theme.header_active) << "\n";
  ss << "tab=" << colorToString(theme.tab) << "\n";
  ss << "tab_hovered=" << colorToString(theme.tab_hovered) << "\n";
  ss << "tab_active=" << colorToString(theme.tab_active) << "\n";
  ss << "menu_bar_bg=" << colorToString(theme.menu_bar_bg) << "\n";
  ss << "title_bg=" << colorToString(theme.title_bg) << "\n";
  ss << "title_bg_active=" << colorToString(theme.title_bg_active) << "\n";
  ss << "title_bg_collapsed=" << colorToString(theme.title_bg_collapsed)
     << "\n";
  ss << "\n";

  // Borders and separators
  ss << "# Borders and separators\n";
  ss << "border=" << colorToString(theme.border) << "\n";
  ss << "border_shadow=" << colorToString(theme.border_shadow) << "\n";
  ss << "separator=" << colorToString(theme.separator) << "\n";
  ss << "separator_hovered=" << colorToString(theme.separator_hovered) << "\n";
  ss << "separator_active=" << colorToString(theme.separator_active) << "\n";
  ss << "\n";

  // Scrollbars and controls
  ss << "# Scrollbars and controls\n";
  ss << "scrollbar_bg=" << colorToString(theme.scrollbar_bg) << "\n";
  ss << "scrollbar_grab=" << colorToString(theme.scrollbar_grab) << "\n";
  ss << "scrollbar_grab_hovered=" << colorToString(theme.scrollbar_grab_hovered)
     << "\n";
  ss << "scrollbar_grab_active=" << colorToString(theme.scrollbar_grab_active)
     << "\n";
  ss << "resize_grip=" << colorToString(theme.resize_grip) << "\n";
  ss << "resize_grip_hovered=" << colorToString(theme.resize_grip_hovered)
     << "\n";
  ss << "resize_grip_active=" << colorToString(theme.resize_grip_active)
     << "\n";
  ss << "check_mark=" << colorToString(theme.check_mark) << "\n";
  ss << "slider_grab=" << colorToString(theme.slider_grab) << "\n";
  ss << "slider_grab_active=" << colorToString(theme.slider_grab_active)
     << "\n";
  ss << "\n";

  // Navigation and special elements
  ss << "# Navigation and special elements\n";
  ss << "input_text_cursor=" << colorToString(theme.input_text_cursor) << "\n";
  ss << "nav_cursor=" << colorToString(theme.nav_cursor) << "\n";
  ss << "nav_windowing_highlight="
     << colorToString(theme.nav_windowing_highlight) << "\n";
  ss << "nav_windowing_dim_bg=" << colorToString(theme.nav_windowing_dim_bg)
     << "\n";
  ss << "modal_window_dim_bg=" << colorToString(theme.modal_window_dim_bg)
     << "\n";
  ss << "text_selected_bg=" << colorToString(theme.text_selected_bg) << "\n";
  ss << "drag_drop_target=" << colorToString(theme.drag_drop_target) << "\n";
  ss << "docking_preview=" << colorToString(theme.docking_preview) << "\n";
  ss << "docking_empty_bg=" << colorToString(theme.docking_empty_bg) << "\n";
  ss << "\n";

  // Table colors
  ss << "# Table colors\n";
  ss << "table_header_bg=" << colorToString(theme.table_header_bg) << "\n";
  ss << "table_border_strong=" << colorToString(theme.table_border_strong)
     << "\n";
  ss << "table_border_light=" << colorToString(theme.table_border_light)
     << "\n";
  ss << "table_row_bg=" << colorToString(theme.table_row_bg) << "\n";
  ss << "table_row_bg_alt=" << colorToString(theme.table_row_bg_alt) << "\n";
  ss << "\n";

  // Links and plots
  ss << "# Links and plots\n";
  ss << "text_link=" << colorToString(theme.text_link) << "\n";
  ss << "plot_lines=" << colorToString(theme.plot_lines) << "\n";
  ss << "plot_lines_hovered=" << colorToString(theme.plot_lines_hovered)
     << "\n";
  ss << "plot_histogram=" << colorToString(theme.plot_histogram) << "\n";
  ss << "plot_histogram_hovered=" << colorToString(theme.plot_histogram_hovered)
     << "\n";
  ss << "tree_lines=" << colorToString(theme.tree_lines) << "\n";
  ss << "\n";

  // Tab variations
  ss << "# Tab variations\n";
  ss << "tab_dimmed=" << colorToString(theme.tab_dimmed) << "\n";
  ss << "tab_dimmed_selected=" << colorToString(theme.tab_dimmed_selected)
     << "\n";
  ss << "tab_dimmed_selected_overline="
     << colorToString(theme.tab_dimmed_selected_overline) << "\n";
  ss << "tab_selected_overline=" << colorToString(theme.tab_selected_overline)
     << "\n";
  ss << "\n";

  // Enhanced semantic colors
  ss << "# Enhanced semantic colors\n";
  ss << "text_highlight=" << colorToString(theme.text_highlight) << "\n";
  ss << "link_hover=" << colorToString(theme.link_hover) << "\n";
  ss << "code_background=" << colorToString(theme.code_background) << "\n";
  ss << "success_light=" << colorToString(theme.success_light) << "\n";
  ss << "warning_light=" << colorToString(theme.warning_light) << "\n";
  ss << "error_light=" << colorToString(theme.error_light) << "\n";
  ss << "info_light=" << colorToString(theme.info_light) << "\n";
  ss << "\n";

  // UI state colors
  ss << "# UI state colors\n";
  ss << "active_selection=" << colorToString(theme.active_selection) << "\n";
  ss << "hover_highlight=" << colorToString(theme.hover_highlight) << "\n";
  ss << "focus_border=" << colorToString(theme.focus_border) << "\n";
  ss << "disabled_overlay=" << colorToString(theme.disabled_overlay) << "\n";
  ss << "\n";

  // Editor-specific colors
  ss << "# Editor-specific colors\n";
  ss << "editor_background=" << colorToString(theme.editor_background) << "\n";
  ss << "editor_grid=" << colorToString(theme.editor_grid) << "\n";
  ss << "editor_cursor=" << colorToString(theme.editor_cursor) << "\n";
  ss << "editor_selection=" << colorToString(theme.editor_selection) << "\n";
  ss << "\n";

  // Map entity marker colors
  ss << "# Map entity marker colors\n";
  ss << "entrance_color=" << colorToString(theme.entrance_color) << "\n";
  ss << "hole_color=" << colorToString(theme.hole_color) << "\n";
  ss << "exit_color=" << colorToString(theme.exit_color) << "\n";
  ss << "item_color=" << colorToString(theme.item_color) << "\n";
  ss << "sprite_color=" << colorToString(theme.sprite_color) << "\n";
  ss << "transport_color=" << colorToString(theme.transport_color) << "\n";
  ss << "music_zone_color=" << colorToString(theme.music_zone_color) << "\n";
  ss << "\n";

  // Style settings
  ss << "[style]\n";
  ss << "window_rounding=" << theme.window_rounding << "\n";
  ss << "frame_rounding=" << theme.frame_rounding << "\n";
  ss << "scrollbar_rounding=" << theme.scrollbar_rounding << "\n";
  ss << "grab_rounding=" << theme.grab_rounding << "\n";
  ss << "tab_rounding=" << theme.tab_rounding << "\n";
  ss << "window_border_size=" << theme.window_border_size << "\n";
  ss << "frame_border_size=" << theme.frame_border_size << "\n";
  ss << "enable_animations=" << (theme.enable_animations ? "true" : "false")
     << "\n";
  ss << "animation_speed=" << theme.animation_speed << "\n";
  ss << "enable_glow_effects=" << (theme.enable_glow_effects ? "true" : "false")
     << "\n";

  return ss.str();
}

std::string ThemeManager::ExportCurrentThemeJson() const {
  nlohmann::json j;
  const auto& t = current_theme_;

  j["name"] = t.name;
  j["description"] = t.description;
  j["author"] = t.author;

  // Helper to convert Color to hex string (#RRGGBB or #RRGGBBAA)
  auto colorToHex = [](const Color& c) -> std::string {
    int r = static_cast<int>(c.red * 255.0f + 0.5f);
    int g = static_cast<int>(c.green * 255.0f + 0.5f);
    int b = static_cast<int>(c.blue * 255.0f + 0.5f);
    int a = static_cast<int>(c.alpha * 255.0f + 0.5f);
    if (a == 255) {
      return absl::StrFormat("#%02X%02X%02X", r, g, b);
    }
    return absl::StrFormat("#%02X%02X%02X%02X", r, g, b, a);
  };

  j["colors"] = {{"primary", colorToHex(t.primary)},
                 {"secondary", colorToHex(t.secondary)},
                 {"accent", colorToHex(t.accent)},
                 {"background", colorToHex(t.background)},
                 {"surface", colorToHex(t.surface)},
                 {"error", colorToHex(t.error)},
                 {"warning", colorToHex(t.warning)},
                 {"success", colorToHex(t.success)},
                 {"info", colorToHex(t.info)},
                 {"text_primary", colorToHex(t.text_primary)},
                 {"text_secondary", colorToHex(t.text_secondary)},
                 {"text_disabled", colorToHex(t.text_disabled)},
                 {"window_bg", colorToHex(t.window_bg)},
                 {"child_bg", colorToHex(t.child_bg)},
                 {"popup_bg", colorToHex(t.popup_bg)},
                 {"modal_bg", colorToHex(t.modal_bg)},
                 {"button", colorToHex(t.button)},
                 {"button_hovered", colorToHex(t.button_hovered)},
                 {"button_active", colorToHex(t.button_active)},
                 {"header", colorToHex(t.header)},
                 {"header_hovered", colorToHex(t.header_hovered)},
                 {"header_active", colorToHex(t.header_active)},
                 {"border", colorToHex(t.border)},
                 {"border_shadow", colorToHex(t.border_shadow)},
                 {"separator", colorToHex(t.separator)},
                 // Editor semantic colors
                 {"editor_background", colorToHex(t.editor_background)},
                 {"editor_grid", colorToHex(t.editor_grid)},
                 {"editor_cursor", colorToHex(t.editor_cursor)},
                 {"editor_selection", colorToHex(t.editor_selection)},
                 // Map entity marker colors
                 {"entrance_color", colorToHex(t.entrance_color)},
                 {"hole_color", colorToHex(t.hole_color)},
                 {"exit_color", colorToHex(t.exit_color)},
                 {"item_color", colorToHex(t.item_color)},
                 {"sprite_color", colorToHex(t.sprite_color)},
                 {"transport_color", colorToHex(t.transport_color)},
                 {"music_zone_color", colorToHex(t.music_zone_color)},
                 // Enhanced semantic colors
                 {"code_background", colorToHex(t.code_background)},
                 {"text_highlight", colorToHex(t.text_highlight)},
                 {"link_hover", colorToHex(t.link_hover)}};

  j["style"] = {{"window_rounding", t.window_rounding},
                {"frame_rounding", t.frame_rounding},
                {"compact_factor", t.compact_factor}};

  return j.dump();
}

absl::Status ThemeManager::SaveThemeToFile(const Theme& theme,
                                           const std::string& filepath) {
  std::string theme_content = SerializeTheme(theme);

  std::ofstream file(filepath);
  if (!file.is_open()) {
    return absl::InternalError(
        absl::StrFormat("Failed to open file for writing: %s", filepath));
  }

  file << theme_content;
  file.close();

  if (file.fail()) {
    return absl::InternalError(
        absl::StrFormat("Failed to write theme file: %s", filepath));
  }

  // Record the file association so GetCurrentThemeFilePath can find it by
  // display name without guessing a filename. Covers Save Over Current, Save
  // As, Save to File, and Export — previously only the load path recorded.
  if (!theme.name.empty()) {
    theme_file_paths_[theme.name] = filepath;
  }

  return absl::OkStatus();
}

std::vector<std::string> ThemeManager::GetThemeSearchPaths() const {
  std::vector<std::string> search_paths;

  // Priority 1: User themes directory (~/.yaze/themes/)
  // This is the primary location for user-installed and custom themes
  auto config_dir = util::PlatformPaths::GetConfigDirectory();
  if (config_dir.ok()) {
    auto user_themes = *config_dir / "themes";
    // Ensure the directory exists for user themes
    (void)util::PlatformPaths::EnsureDirectoryExists(user_themes);
    search_paths.push_back(user_themes.string() + "/");
  }

  // Priority 2: Application bundle/install themes. Keep this aligned with
  // every other runtime asset instead of maintaining platform-specific paths.
  if (auto themes = util::PlatformPaths::FindAsset("themes"); themes.ok()) {
    search_paths.push_back(themes->string() + "/");
  }

  // Priority 3: Legacy development paths (relative to working directory)
  search_paths.push_back("assets/themes/");
  search_paths.push_back("../assets/themes/");
#ifdef _WIN32
  search_paths.push_back("./assets/themes/");
  search_paths.push_back("./themes/");
#endif

  return search_paths;
}

std::string ThemeManager::GetThemesDirectory() const {
  auto search_paths = GetThemeSearchPaths();

  // Try each search path and return the first one that exists
  for (const auto& path : search_paths) {
    std::ifstream test_file(
        path + ".");  // Test if directory exists by trying to access it
    if (test_file.good()) {
      return path;
    }

    // Also try with platform-specific directory separators
    std::string normalized_path = path;
    if (!normalized_path.empty() && normalized_path.back() != '/' &&
        normalized_path.back() != '\\') {
      normalized_path += "/";
    }

    std::ifstream test_file2(normalized_path + ".");
    if (test_file2.good()) {
      return normalized_path;
    }
  }

  return search_paths.empty() ? "assets/themes/" : search_paths[0];
}

std::string ThemeManager::GetUserThemesDirectory() const {
  // Always return the user themes directory (~/.yaze/themes/)
  // This is the canonical location for user-created and exported themes
  auto config_dir = util::PlatformPaths::GetConfigDirectory();
  if (config_dir.ok()) {
    auto user_themes_path = *config_dir / "themes";
    // Ensure the directory exists
    (void)util::PlatformPaths::EnsureDirectoryExists(user_themes_path);
    return user_themes_path.string() + "/";
  }

  // Fallback to development path if config directory unavailable
  return "assets/themes/";
}

std::vector<std::string> ThemeManager::DiscoverAvailableThemeFiles() const {
  std::vector<std::string> theme_files;
  auto search_paths = GetThemeSearchPaths();

  for (const auto& search_path : search_paths) {
    try {
      std::filesystem::path dir_path(search_path);

      // Skip if directory doesn't exist
      std::error_code ec;
      if (!std::filesystem::exists(dir_path, ec) || ec) {
        continue;
      }

      if (!std::filesystem::is_directory(dir_path, ec) || ec) {
        continue;
      }

      // Iterate directory entries using std::filesystem (cross-platform)
      for (const auto& entry :
           std::filesystem::directory_iterator(dir_path, ec)) {
        if (ec) {
          LOG_WARN("Theme Manager", "Error iterating directory: %s",
                   ec.message().c_str());
          break;
        }

        if (!entry.is_regular_file(ec) || ec) {
          continue;
        }

        std::string filename = entry.path().filename().string();
        std::string extension = entry.path().extension().string();

        // Accept both .theme and .theme.json extensions
        if (extension == ".theme" ||
            (filename.length() > 11 &&
             filename.substr(filename.length() - 11) == ".theme.json")) {
          theme_files.push_back(entry.path().string());
        }
      }
    } catch (const std::exception& e) {
      LOG_WARN("Theme Manager", "Error scanning directory %s: %s",
               search_path.c_str(), e.what());
    }
  }

  // Remove duplicates while preserving order (user themes take priority)
  std::vector<std::string> unique_files;
  std::set<std::string> seen_basenames;

  for (const auto& file : theme_files) {
    std::string basename = util::GetFileName(file);
    // Normalize basename by removing both .theme and .theme.json extensions
    if (basename.length() > 11 &&
        basename.substr(basename.length() - 11) == ".theme.json") {
      basename = basename.substr(0, basename.length() - 11);
    } else if (basename.length() > 6 &&
               basename.substr(basename.length() - 6) == ".theme") {
      basename = basename.substr(0, basename.length() - 6);
    }

    if (seen_basenames.find(basename) == seen_basenames.end()) {
      unique_files.push_back(file);
      seen_basenames.insert(basename);
    }
  }

  LOG_INFO("Theme Manager", "Discovered %zu theme files", unique_files.size());
  return unique_files;
}

absl::Status ThemeManager::LoadAllAvailableThemes() {
  auto theme_files = DiscoverAvailableThemeFiles();

  int successful_loads = 0;
  int failed_loads = 0;

  for (const auto& theme_file : theme_files) {
    auto status = LoadThemeFromFile(theme_file);
    if (status.ok()) {
      successful_loads++;
    } else {
      failed_loads++;
    }
  }

  if (successful_loads == 0 && failed_loads > 0) {
    return absl::InternalError(absl::StrFormat(
        "Failed to load any themes (%d failures)", failed_loads));
  }

  return absl::OkStatus();
}

absl::Status ThemeManager::RefreshAvailableThemes() {
  return LoadAllAvailableThemes();
}

std::string ThemeManager::GetCurrentThemeFilePath() const {
  if (current_theme_name_ == "Classic YAZE") {
    return "";  // Classic theme doesn't have a file
  }

  // Prefer the exact load path recorded when the theme file was discovered.
  // Names like "Majora's Moon" don't normalize back to majoras_moon.theme; the
  // stored path lets "Save Over Current" succeed without guessing the filename.
  auto path_it = theme_file_paths_.find(current_theme_name_);
  if (path_it != theme_file_paths_.end()) {
    std::ifstream test_file(path_it->second);
    if (test_file.good()) {
      return path_it->second;
    }
    // Stored path no longer valid (e.g., file moved after install). Fall
    // through to the filename-synthesis heuristic below.
  }

  // Fallback: synthesize a filename from the display name. Works for legacy
  // presets whose filenames match the name after alnum normalization.
  auto search_paths = GetThemeSearchPaths();
  std::string theme_filename = current_theme_name_ + ".theme";

  // Convert theme name to safe filename (replace spaces and special chars).
  // The cast is load-bearing, not decoration: std::isalnum takes an int whose
  // value must be representable as unsigned char or EOF, and plain `char` is
  // signed on the platforms this builds for. Any byte above 0x7F — every
  // continuation byte of a UTF-8 theme name such as "Rosé Pine" — arrives
  // negative and the call is undefined behaviour.
  for (char& c : theme_filename) {
    const auto byte = static_cast<unsigned char>(c);
    if (!std::isalnum(byte) && c != '.' && c != '_') {
      c = '_';
    }
  }

  for (const auto& search_path : search_paths) {
    std::string full_path = search_path + theme_filename;
    std::ifstream test_file(full_path);
    if (test_file.good()) {
      return full_path;
    }
  }

  // If not found, return path in the first search directory (for new saves)
  return search_paths.empty() ? theme_filename
                              : search_paths[0] + theme_filename;
}

}  // namespace gui
}  // namespace yaze
