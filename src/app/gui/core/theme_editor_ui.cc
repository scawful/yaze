#include "app/gui/core/theme_manager.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/style_guard.h"
#include "imgui/imgui.h"
#include "util/file_util.h"
#include "util/i18n/tr.h"
#include "util/log.h"

namespace yaze {
namespace gui {

namespace {

// Preview fills are the theme being edited, which may not be applied yet.
// Pick among that theme's own text and surface tokens.
ImVec4 LabelForThemeFill(const ImVec4& fill, const Theme& theme) {
  const ImVec4 backdrop = ConvertColorToImVec4(theme.window_bg);
  return TextColorForFill(CompositeColor(fill, backdrop),
                          ConvertColorToImVec4(theme.text_primary),
                          ConvertColorToImVec4(theme.text_secondary),
                          ConvertColorToImVec4(theme.background),
                          ConvertColorToImVec4(theme.surface));
}

}  // namespace

void ThemeManager::ShowThemeSelector(bool* p_open) {
  if (!p_open || !*p_open)
    return;

  if (ImGui::Begin(
          absl::StrFormat("%s Theme Selector", ICON_MD_PALETTE).c_str(),
          p_open)) {
    // Add subtle particle effects to theme selector
    editor_ui_.theme_animation_time += ImGui::GetIO().DeltaTime;

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImVec2 window_pos = ImGui::GetWindowPos();
    ImVec2 window_size = ImGui::GetWindowSize();

    // Subtle corner particles for theme selector
    for (int i = 0; i < 4; ++i) {
      float corner_offset = i * 1.57f;  // 90 degrees apart
      float x = window_pos.x + window_size.x * 0.5f +
                cosf(editor_ui_.theme_animation_time * 0.8f + corner_offset) *
                    (window_size.x * 0.4f);
      float y = window_pos.y + window_size.y * 0.5f +
                sinf(editor_ui_.theme_animation_time * 0.8f + corner_offset) *
                    (window_size.y * 0.4f);

      float alpha = 0.1f + 0.1f * sinf(editor_ui_.theme_animation_time * 1.2f +
                                       corner_offset);
      auto current_theme = GetCurrentTheme();
      ImU32 particle_color = ImGui::ColorConvertFloat4ToU32(
          ImVec4(current_theme.accent.red, current_theme.accent.green,
                 current_theme.accent.blue, alpha));

      draw_list->AddCircleFilled(ImVec2(x, y), 3.0f, particle_color);
    }

    ImGui::Text(tr("%s Available Themes"), ICON_MD_COLOR_LENS);
    ImGui::Separator();

    // Add Classic YAZE button first (direct ColorsYaze() application)
    bool is_classic_active = (current_theme_name_ == "Classic YAZE");
    {
      std::optional<StyleColorGuard> classic_guard;
      if (is_classic_active) {
        const ImVec4 classic_fill(0.36f, 0.45f, 0.36f,
                                  1.0f);  // allttpLightGreen
        classic_guard.emplace(std::initializer_list<StyleColorGuard::Entry>{
            {ImGuiCol_Button, classic_fill},
            {ImGuiCol_Text, LabelForThemeFill(classic_fill, GetCurrentTheme())},
        });
      }

      if (ImGui::Button(
              absl::StrFormat("%s YAZE Classic (Original)",
                              is_classic_active ? ICON_MD_CHECK : ICON_MD_STAR)
                  .c_str(),
              ImVec2(-1, 50))) {
        ApplyClassicYazeTheme();
      }
    }

    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();
      ImGui::Text(tr("Original YAZE theme using ColorsYaze() function"));
      ImGui::Text(
          tr("This is the authentic classic look - direct function call"));
      ImGui::EndTooltip();
    }

    ImGui::Separator();

    // Sort themes alphabetically for consistent ordering (by name only)
    std::vector<std::string> sorted_theme_names;
    for (const auto& [name, theme] : themes_) {
      sorted_theme_names.push_back(name);
    }
    std::sort(sorted_theme_names.begin(), sorted_theme_names.end());

    // Track if any theme item is hovered for live preview
    bool any_theme_hovered = false;

    for (const auto& name : sorted_theme_names) {
      const auto& theme = themes_.at(name);
      bool is_current =
          (name == current_theme_name_) ||
          (IsPreviewActive() && name == editor_ui_.hovered_theme_name);

      const std::string label = absl::StrFormat(
          "%s %s", is_current ? ICON_MD_CHECK : ICON_MD_CIRCLE, name);
      const ImGuiStyle& style = ImGui::GetStyle();
      constexpr float kSwatch = 20.0f;
      const float available_width = ImGui::GetContentRegionAvail().x;
      const float swatch_width = (kSwatch + style.ItemSpacing.x) * 3;
      const bool show_swatches =
          available_width >= ImGui::CalcTextSize(label.c_str()).x +
                                 style.FramePadding.x * 2 + swatch_width;
      const float button_width =
          show_swatches ? available_width - swatch_width : -1.0f;
      const float row_height = std::max(kSwatch, ImGui::GetFrameHeight());
      bool row_hovered;
      {
        std::optional<StyleColorGuard> current_guard;
        if (is_current) {
          const ImVec4 accent = ConvertColorToImVec4(theme.accent);
          current_guard.emplace(std::initializer_list<StyleColorGuard::Entry>{
              {ImGuiCol_Button, accent},
              {ImGuiCol_Text, LabelForThemeFill(accent, theme)},
          });
        }

        if (ImGui::Button(label.c_str(), ImVec2(button_width, row_height))) {
          // End preview before applying (to restore original first)
          if (IsPreviewActive()) {
            EndPreview();
          }
          ApplyTheme(name);
        }

        // Check hover state for live preview
        row_hovered = ImGui::IsItemHovered();
      }

      if (show_swatches) {
        IdScope row_id(name.c_str());
        const auto draw_swatch = [&](const char* id, Color color) {
          ImGui::SameLine();
          ImGui::ColorButton(id, ConvertColorToImVec4(color),
                             ImGuiColorEditFlags_NoTooltip,
                             ImVec2(kSwatch, kSwatch));
          row_hovered |= ImGui::IsItemHovered();
        };
        draw_swatch("Primary", theme.primary);
        draw_swatch("Secondary", theme.secondary);
        draw_swatch("Accent", theme.accent);
      }

      if (row_hovered) {
        any_theme_hovered = true;
        editor_ui_.hovered_theme_name = name;

        // Start preview if not already previewing this theme
        if (!IsPreviewActive() || current_theme_name_ != name) {
          StartPreview(name);
        }

        ImGui::BeginTooltip();
        ImGui::Text("%s %s", ICON_MD_PREVIEW, "Live Preview Active");
        ImGui::Separator();
        ImGui::Text("%s", theme.description.c_str());
        ImGui::Text(tr("Author: %s"), theme.author.c_str());
        ImGui::EndTooltip();
      }
    }

    // End preview if no theme is hovered
    if (!any_theme_hovered && IsPreviewActive()) {
      EndPreview();
      editor_ui_.hovered_theme_name.clear();
    }

    ImGui::Separator();
    if (ImGui::Button(
            absl::StrFormat("%s Refresh Themes", ICON_MD_REFRESH).c_str())) {
      auto status = RefreshAvailableThemes();
      if (!status.ok()) {
        LOG_ERROR("Theme Manager", "Failed to refresh themes");
      }
    }

    ImGui::SameLine();
    if (ImGui::Button(
            absl::StrFormat("%s Load Custom Theme", ICON_MD_FOLDER_OPEN)
                .c_str())) {
      auto file_path = util::FileDialogWrapper::ShowOpenFileDialog();
      if (!file_path.empty()) {
        auto status = LoadThemeFromFile(file_path);
        if (!status.ok()) {
          // Show error toast (would need access to toast manager)
        }
      }
    }

    ImGui::SameLine();
    if (ImGui::Button(
            absl::StrFormat("%s Theme Editor", ICON_MD_EDIT).c_str())) {
      editor_ui_.show_simple_editor = true;
    }

    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();
      ImGui::Text(tr("Edit and save custom themes"));
      ImGui::Text(tr("Includes 'Save to File' functionality"));
      ImGui::EndTooltip();
    }

    if (editor_ui_.show_simple_editor) {
      ShowSimpleThemeEditor(&editor_ui_.show_simple_editor);
    }
  }
  ImGui::End();
}

void ThemeManager::ShowSimpleThemeEditor(bool* p_open) {
  if (!p_open || !*p_open)
    return;

  ImGui::SetNextWindowSize(ImVec2(800, 600), ImGuiCond_FirstUseEver);

  if (ImGui::Begin(absl::StrFormat("%s Theme Editor", ICON_MD_PALETTE).c_str(),
                   p_open, ImGuiWindowFlags_MenuBar)) {
    // Add gentle particle effects to theme editor background
    editor_ui_.editor_animation_time += ImGui::GetIO().DeltaTime;

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImVec2 window_pos = ImGui::GetWindowPos();
    ImVec2 window_size = ImGui::GetWindowSize();

    // Floating color orbs representing different color categories
    auto current_theme = GetCurrentTheme();
    std::vector<gui::Color> theme_colors = {
        current_theme.primary, current_theme.secondary, current_theme.accent,
        current_theme.success, current_theme.warning,   current_theme.error};

    for (size_t i = 0; i < theme_colors.size(); ++i) {
      float time_offset = i * 1.0f;
      float orbit_radius = 60.0f + i * 8.0f;
      float x = window_pos.x + window_size.x * 0.8f +
                cosf(editor_ui_.editor_animation_time * 0.3f + time_offset) *
                    orbit_radius;
      float y = window_pos.y + window_size.y * 0.3f +
                sinf(editor_ui_.editor_animation_time * 0.3f + time_offset) *
                    orbit_radius;

      float alpha =
          0.15f +
          0.1f * sinf(editor_ui_.editor_animation_time * 1.5f + time_offset);
      ImU32 orb_color = ImGui::ColorConvertFloat4ToU32(
          ImVec4(theme_colors[i].red, theme_colors[i].green,
                 theme_colors[i].blue, alpha));

      float radius =
          4.0f +
          sinf(editor_ui_.editor_animation_time * 2.0f + time_offset) * 1.0f;
      draw_list->AddCircleFilled(ImVec2(x, y), radius, orb_color);
    }

    // Menu bar for theme operations
    if (ImGui::BeginMenuBar()) {
      if (ImGui::BeginMenu(tr("File"))) {
        if (ImGui::MenuItem(
                absl::StrFormat("%s New Theme", ICON_MD_ADD).c_str())) {
          // Reset to default theme
          ApplyClassicYazeTheme();
        }
        if (ImGui::MenuItem(
                absl::StrFormat("%s Load Theme", ICON_MD_FOLDER_OPEN)
                    .c_str())) {
          auto file_path = util::FileDialogWrapper::ShowOpenFileDialog();
          if (!file_path.empty()) {
            (void)LoadThemeFromFile(file_path);
          }
        }
        ImGui::Separator();
        if (ImGui::MenuItem(
                absl::StrFormat("%s Save Theme", ICON_MD_SAVE).c_str())) {
          // Save current theme to its existing file
          std::string current_file_path = GetCurrentThemeFilePath();
          if (!current_file_path.empty()) {
            auto status = SaveThemeToFile(current_theme_, current_file_path);
            if (!status.ok()) {
              LOG_ERROR("Theme Manager", "Failed to save theme");
            }
          } else {
            // No existing file, prompt for new location
            auto file_path = util::FileDialogWrapper::ShowSaveFileDialog(
                current_theme_.name, "theme");
            if (!file_path.empty()) {
              auto status = SaveThemeToFile(current_theme_, file_path);
              if (!status.ok()) {
                LOG_ERROR("Theme Manager", "Failed to save theme");
              }
            }
          }
        }
        if (ImGui::MenuItem(
                absl::StrFormat("%s Save As...", ICON_MD_SAVE_AS).c_str())) {
          // Save theme to new file
          auto file_path = util::FileDialogWrapper::ShowSaveFileDialog(
              current_theme_.name, "theme");
          if (!file_path.empty()) {
            auto status = SaveThemeToFile(current_theme_, file_path);
            if (!status.ok()) {
              LOG_ERROR("Theme Manager", "Failed to save theme");
            }
          }
        }
        ImGui::Separator();
        if (ImGui::MenuItem(
                absl::StrFormat("%s Export to User Themes", ICON_MD_FOLDER_OPEN)
                    .c_str())) {
          // Export current theme to ~/.yaze/themes/ for cross-platform sharing
          std::string user_themes_dir = GetUserThemesDirectory();
          std::string safe_name = current_theme_.name.empty()
                                      ? "custom_theme"
                                      : current_theme_.name;
          // Sanitize filename: replace invalid characters with underscores
          for (char& c : safe_name) {
            if (c == ' ' || c == '/' || c == '\\' || c == ':' || c == '*' ||
                c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
              c = '_';
            }
          }
          std::string file_path = user_themes_dir + safe_name + ".theme";

          auto status = SaveThemeToFile(current_theme_, file_path);
          if (status.ok()) {
            LOG_INFO("Theme Manager", "Exported theme to: %s",
                     file_path.c_str());
          } else {
            LOG_ERROR("Theme Manager", "Failed to export theme to user themes");
          }
        }
        ImGui::EndMenu();
      }

      if (ImGui::BeginMenu(tr("Presets"))) {
        if (ImGui::MenuItem(tr("YAZE Classic"))) {
          ApplyClassicYazeTheme();
        }

        auto available_themes = GetAvailableThemes();
        if (!available_themes.empty()) {
          ImGui::Separator();
          for (const auto& theme_name : available_themes) {
            if (theme_name == "Classic YAZE") {
              continue;
            }
            if (ImGui::MenuItem(theme_name.c_str())) {
              ApplyTheme(theme_name);
            }
          }
        }
        ImGui::EndMenu();
      }

      ImGui::EndMenuBar();
    }

    if (!editor_ui_.edit_theme_initialized) {
      editor_ui_.edit_theme = current_theme_;
      editor_ui_.edit_theme_initialized = true;
    }
    Theme& edit_theme = editor_ui_.edit_theme;
    auto& theme_name = editor_ui_.theme_name;
    auto& theme_description = editor_ui_.theme_description;
    auto& theme_author = editor_ui_.theme_author;
    bool& live_preview = editor_ui_.live_preview;
    Theme& original_theme = editor_ui_.original_theme;
    bool& theme_backup_made = editor_ui_.theme_backup_made;

    // Helper lambda for live preview application
    auto apply_live_preview = [&]() {
      if (live_preview) {
        if (!theme_backup_made) {
          original_theme = current_theme_;
          theme_backup_made = true;
        }
        // Apply the edit theme directly to ImGui without changing theme manager
        // state
        edit_theme.ApplyToImGui();
      }
    };

    // Live preview toggle
    ImGui::Checkbox(tr("Live Preview"), &live_preview);
    ImGui::SameLine();
    ImGui::Text(tr("| Changes apply immediately when enabled"));

    // If live preview was just disabled, restore original theme
    bool& prev_live_preview = editor_ui_.prev_live_preview;
    if (prev_live_preview && !live_preview && theme_backup_made) {
      ReapplyTheme(original_theme);
      theme_backup_made = false;
    }
    prev_live_preview = live_preview;

    ImGui::Separator();

    // Theme metadata in a table for better layout
    if (ImGui::BeginTable("ThemeMetadata", 2,
                          ImGuiTableFlags_SizingStretchProp)) {
      ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthFixed,
                              100.0f);
      ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::Text(tr("Name:"));
      ImGui::TableNextColumn();
      if (ImGui::InputText("##theme_name", theme_name, sizeof(theme_name))) {
        edit_theme.name = std::string(theme_name);
      }

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::Text(tr("Description:"));
      ImGui::TableNextColumn();
      if (ImGui::InputText("##theme_description", theme_description,
                           sizeof(theme_description))) {
        edit_theme.description = std::string(theme_description);
      }

      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      ImGui::Text(tr("Author:"));
      ImGui::TableNextColumn();
      if (ImGui::InputText("##theme_author", theme_author,
                           sizeof(theme_author))) {
        edit_theme.author = std::string(theme_author);
      }

      ImGui::EndTable();
    }

    ImGui::Separator();

    // Enhanced theme editing with tabs for better organization
    if (ImGui::BeginTabBar("ThemeEditorTabs", ImGuiTabBarFlags_None)) {
      // Apply live preview on first frame if enabled
      bool& first_frame = editor_ui_.first_frame;
      if (first_frame && live_preview) {
        apply_live_preview();
        first_frame = false;
      }

      // Primary Colors Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Primary", ICON_MD_COLOR_LENS).c_str())) {

        // Accent Color Generator Section
        {
          const ImGuiStyle& style = ImGui::GetStyle();
          const ImVec4 child_bg = ConvertColorToImVec4(edit_theme.child_bg);
          const ImVec4 child_text = LabelForThemeFill(child_bg, edit_theme);
          // Fixed 120px clips the preview row once density padding grows.
          const float generator_height =
              style.WindowPadding.y * 2.0f +
              ImGui::GetTextLineHeightWithSpacing() +
              ImGui::GetFrameHeightWithSpacing() +
              std::max(24.0f, ImGui::GetFrameHeight()) + style.ItemSpacing.y;
          StyleColorGuard child_colors({
              {ImGuiCol_ChildBg, child_bg},
              {ImGuiCol_Text, child_text},
          });
          ImGui::BeginChild("AccentGenerator", ImVec2(0, generator_height),
                            ImGuiChildFlags_Borders);

          ImGui::Text(tr("%s Generate Theme from Accent Color"),
                      ICON_MD_AUTO_FIX_HIGH);
          ImGui::Separator();

          Color& accent_picker_color = editor_ui_.accent_picker_color;
          bool& dark_mode_generate = editor_ui_.dark_mode_generate;

          ImGui::Text(tr("Accent Color:"));
          ImGui::SameLine();
          ImVec4 accent_vec = ConvertColorToImVec4(accent_picker_color);
          if (ImGui::ColorEdit3("##AccentPicker", &accent_vec.x,
                                ImGuiColorEditFlags_NoInputs)) {
            accent_picker_color = {accent_vec.x, accent_vec.y, accent_vec.z,
                                   1.0f};
          }

          ImGui::SameLine();
          ImGui::Checkbox(tr("Dark Mode"), &dark_mode_generate);

          ImGui::SameLine();
          if (ImGui::Button(
                  absl::StrFormat("%s Generate", ICON_MD_BOLT).c_str(),
                  ImVec2(120, 0))) {
            // Generate and apply theme from accent color
            Theme generated = GenerateThemeFromAccent(accent_picker_color,
                                                      dark_mode_generate);
            edit_theme = generated;
            apply_live_preview();
          }

          // Show color harmony preview
          ImGui::Text(tr("Preview: "));
          ImGui::SameLine();

          // Show primary, secondary, background as color swatches
          Theme preview_theme =
              GenerateThemeFromAccent(accent_picker_color, dark_mode_generate);
          ImVec4 prev_primary = ConvertColorToImVec4(preview_theme.primary);
          ImVec4 prev_secondary = ConvertColorToImVec4(preview_theme.secondary);
          ImVec4 prev_bg = ConvertColorToImVec4(preview_theme.background);
          ImVec4 prev_surface = ConvertColorToImVec4(preview_theme.surface);

          ImGui::ColorButton("##prev_primary", prev_primary, 0, ImVec2(24, 24));
          ImGui::SameLine(0, 2);
          ImGui::ColorButton("##prev_secondary", prev_secondary, 0,
                             ImVec2(24, 24));
          ImGui::SameLine(0, 2);
          ImGui::ColorButton("##prev_bg", prev_bg, 0, ImVec2(24, 24));
          ImGui::SameLine(0, 2);
          ImGui::ColorButton("##prev_surface", prev_surface, 0, ImVec2(24, 24));

          ImGui::EndChild();
        }

        ImGui::Spacing();

        if (ImGui::BeginTable("PrimaryColorsTable", 3,
                              ImGuiTableFlags_SizingStretchProp)) {
          ImGui::TableSetupColumn("Color", ImGuiTableColumnFlags_WidthFixed,
                                  120.0f);
          ImGui::TableSetupColumn("Picker", ImGuiTableColumnFlags_WidthStretch,
                                  0.6f);
          ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch,
                                  0.4f);
          ImGui::TableHeadersRow();

          // Primary color
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::AlignTextToFramePadding();
          ImGui::Text(tr("Primary:"));
          ImGui::TableNextColumn();
          ImVec4 primary = ConvertColorToImVec4(edit_theme.primary);
          if (ImGui::ColorEdit3("##primary", &primary.x)) {
            edit_theme.primary = {primary.x, primary.y, primary.z, primary.w};
            apply_live_preview();
          }
          ImGui::TableNextColumn();
          {
            const ImVec4 fill = ConvertColorToImVec4(edit_theme.primary);
            StyleColorGuard preview_guard({
                {ImGuiCol_Button, fill},
                {ImGuiCol_Text, LabelForThemeFill(fill, edit_theme)},
            });
            ImGui::Button(tr("Primary Preview"), ImVec2(-1, 0));
          }

          // Secondary color
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::AlignTextToFramePadding();
          ImGui::Text(tr("Secondary:"));
          ImGui::TableNextColumn();
          ImVec4 secondary = ConvertColorToImVec4(edit_theme.secondary);
          if (ImGui::ColorEdit3("##secondary", &secondary.x)) {
            edit_theme.secondary = {secondary.x, secondary.y, secondary.z,
                                    secondary.w};
            apply_live_preview();
          }
          ImGui::TableNextColumn();
          {
            StyleColorGuard sec_guard({
                {ImGuiCol_Button, secondary},
                {ImGuiCol_Text, LabelForThemeFill(secondary, edit_theme)},
            });
            ImGui::Button(tr("Secondary Preview"), ImVec2(-1, 0));
          }

          // Accent color
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::AlignTextToFramePadding();
          ImGui::Text(tr("Accent:"));
          ImGui::TableNextColumn();
          ImVec4 accent = ConvertColorToImVec4(edit_theme.accent);
          if (ImGui::ColorEdit3("##accent", &accent.x)) {
            edit_theme.accent = {accent.x, accent.y, accent.z, accent.w};
            apply_live_preview();
          }
          ImGui::TableNextColumn();
          {
            StyleColorGuard acc_guard({
                {ImGuiCol_Button, accent},
                {ImGuiCol_Text, LabelForThemeFill(accent, edit_theme)},
            });
            ImGui::Button(tr("Accent Preview"), ImVec2(-1, 0));
          }

          // Background color
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::AlignTextToFramePadding();
          ImGui::Text(tr("Background:"));
          ImGui::TableNextColumn();
          ImVec4 background = ConvertColorToImVec4(edit_theme.background);
          if (ImGui::ColorEdit4("##background", &background.x)) {
            edit_theme.background = {background.x, background.y, background.z,
                                     background.w};
            apply_live_preview();
          }
          ImGui::TableNextColumn();
          ImGui::Text(tr("Background preview shown in window"));

          ImGui::EndTable();
        }
        ImGui::EndTabItem();
      }

      // Text Colors Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Text", ICON_MD_TEXT_FIELDS).c_str())) {
        if (ImGui::BeginTable("TextColorsTable", 3,
                              ImGuiTableFlags_SizingStretchProp)) {
          ImGui::TableSetupColumn("Color", ImGuiTableColumnFlags_WidthFixed,
                                  120.0f);
          ImGui::TableSetupColumn("Picker", ImGuiTableColumnFlags_WidthStretch,
                                  0.6f);
          ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch,
                                  0.4f);
          ImGui::TableHeadersRow();

          // Text colors with live preview
          auto text_colors = std::vector<std::pair<const char*, Color*>>{
              {"Primary Text", &edit_theme.text_primary},
              {"Secondary Text", &edit_theme.text_secondary},
              {"Disabled Text", &edit_theme.text_disabled},
              {"Link Text", &edit_theme.text_link},
              {"Text Highlight", &edit_theme.text_highlight},
              {"Link Hover", &edit_theme.link_hover},
              {"Text Selected BG", &edit_theme.text_selected_bg},
              {"Input Text Cursor", &edit_theme.input_text_cursor}};

          for (auto& [label, color_ptr] : text_colors) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s:", label);

            ImGui::TableNextColumn();
            ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
            std::string id = absl::StrFormat("##%s", label);
            if (ImGui::ColorEdit3(id.c_str(), &color_vec.x)) {
              *color_ptr = {color_vec.x, color_vec.y, color_vec.z, color_vec.w};
              apply_live_preview();
            }

            ImGui::TableNextColumn();
            {
              StyleColorGuard text_guard(ImGuiCol_Text, color_vec);
              ImGui::Text(tr("Sample %s"), label);
            }
          }

          ImGui::EndTable();
        }
        ImGui::EndTabItem();
      }

      // Interactive Elements Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Interactive", ICON_MD_TOUCH_APP).c_str())) {
        if (ImGui::BeginTable("InteractiveColorsTable", 3,
                              ImGuiTableFlags_SizingStretchProp)) {
          ImGui::TableSetupColumn("Element", ImGuiTableColumnFlags_WidthFixed,
                                  120.0f);
          ImGui::TableSetupColumn("Picker", ImGuiTableColumnFlags_WidthStretch,
                                  0.6f);
          ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch,
                                  0.4f);
          ImGui::TableHeadersRow();

          // Interactive element colors
          auto interactive_colors =
              std::vector<std::tuple<const char*, Color*, ImGuiCol>>{
                  {"Button", &edit_theme.button, ImGuiCol_Button},
                  {"Button Hovered", &edit_theme.button_hovered,
                   ImGuiCol_ButtonHovered},
                  {"Button Active", &edit_theme.button_active,
                   ImGuiCol_ButtonActive},
                  {"Frame Background", &edit_theme.frame_bg, ImGuiCol_FrameBg},
                  {"Frame BG Hovered", &edit_theme.frame_bg_hovered,
                   ImGuiCol_FrameBgHovered},
                  {"Frame BG Active", &edit_theme.frame_bg_active,
                   ImGuiCol_FrameBgActive},
                  {"Check Mark", &edit_theme.check_mark, ImGuiCol_CheckMark},
                  {"Slider Grab", &edit_theme.slider_grab, ImGuiCol_SliderGrab},
                  {"Slider Grab Active", &edit_theme.slider_grab_active,
                   ImGuiCol_SliderGrabActive}};

          for (auto& [label, color_ptr, imgui_col] : interactive_colors) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s:", label);

            ImGui::TableNextColumn();
            ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
            std::string id = absl::StrFormat("##%s", label);
            if (ImGui::ColorEdit3(id.c_str(), &color_vec.x)) {
              *color_ptr = {color_vec.x, color_vec.y, color_vec.z, color_vec.w};
              apply_live_preview();
            }

            ImGui::TableNextColumn();
            {
              StyleColorGuard preview_guard(imgui_col, color_vec);
              ImGui::Button(absl::StrFormat("Preview %s", label).c_str(),
                            ImVec2(-1, 30));
            }
          }

          ImGui::EndTable();
        }
        ImGui::EndTabItem();
      }

      // Style Parameters Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Style", ICON_MD_TUNE).c_str())) {
        ImGui::Text(tr("Rounding and Border Settings:"));

        if (ImGui::SliderFloat(tr("Window Rounding"),
                               &edit_theme.window_rounding, 0.0f, 20.0f)) {
          if (live_preview)
            ApplyTheme(edit_theme);
        }
        if (ImGui::SliderFloat(tr("Frame Rounding"), &edit_theme.frame_rounding,
                               0.0f, 20.0f)) {
          if (live_preview)
            ApplyTheme(edit_theme);
        }
        if (ImGui::SliderFloat(tr("Scrollbar Rounding"),
                               &edit_theme.scrollbar_rounding, 0.0f, 20.0f)) {
          if (live_preview)
            ApplyTheme(edit_theme);
        }
        if (ImGui::SliderFloat(tr("Tab Rounding"), &edit_theme.tab_rounding,
                               0.0f, 20.0f)) {
          if (live_preview)
            ApplyTheme(edit_theme);
        }
        if (ImGui::SliderFloat(tr("Grab Rounding"), &edit_theme.grab_rounding,
                               0.0f, 20.0f)) {
          if (live_preview)
            ApplyTheme(edit_theme);
        }

        ImGui::Separator();
        ImGui::Text(tr("Border Sizes:"));

        if (ImGui::SliderFloat(tr("Window Border Size"),
                               &edit_theme.window_border_size, 0.0f, 3.0f)) {
          if (live_preview)
            ApplyTheme(edit_theme);
        }
        if (ImGui::SliderFloat(tr("Frame Border Size"),
                               &edit_theme.frame_border_size, 0.0f, 3.0f)) {
          if (live_preview)
            ApplyTheme(edit_theme);
        }

        ImGui::Separator();
        ImGui::Text(tr("Animation & Effects:"));

        if (ImGui::Checkbox(tr("Enable Animations"),
                            &edit_theme.enable_animations)) {
          if (live_preview)
            ApplyTheme(edit_theme);
        }
        if (edit_theme.enable_animations) {
          if (ImGui::SliderFloat(tr("Animation Speed"),
                                 &edit_theme.animation_speed, 0.1f, 3.0f)) {
            apply_live_preview();
          }
        }
        if (ImGui::Checkbox(tr("Enable Glow Effects"),
                            &edit_theme.enable_glow_effects)) {
          if (live_preview)
            ApplyTheme(edit_theme);
        }

        ImGui::EndTabItem();
      }

      // Navigation & Windows Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Navigation", ICON_MD_NAVIGATION).c_str())) {
        if (ImGui::BeginTable("NavigationTable", 3,
                              ImGuiTableFlags_SizingStretchProp)) {
          ImGui::TableSetupColumn("Element", ImGuiTableColumnFlags_WidthFixed,
                                  120.0f);
          ImGui::TableSetupColumn("Picker", ImGuiTableColumnFlags_WidthStretch,
                                  0.6f);
          ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch,
                                  0.4f);
          ImGui::TableHeadersRow();

          // Window colors
          auto window_colors =
              std::vector<std::tuple<const char*, Color*, const char*>>{
                  {"Window Background", &edit_theme.window_bg,
                   "Main window background"},
                  {"Child Background", &edit_theme.child_bg,
                   "Child window background"},
                  {"Popup Background", &edit_theme.popup_bg,
                   "Popup window background"},
                  {"Modal Background", &edit_theme.modal_bg,
                   "Modal window background"},
                  {"Menu Bar BG", &edit_theme.menu_bar_bg,
                   "Menu bar background"}};

          for (auto& [label, color_ptr, description] : window_colors) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s:", label);

            ImGui::TableNextColumn();
            ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
            std::string id = absl::StrFormat("##window_%s", label);
            if (ImGui::ColorEdit4(id.c_str(), &color_vec.x)) {
              *color_ptr = {color_vec.x, color_vec.y, color_vec.z, color_vec.w};
              apply_live_preview();
            }

            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", description);
          }

          ImGui::EndTable();
        }

        ImGui::Separator();

        // Header and Tab colors
        if (ImGui::CollapsingHeader(tr("Headers & Tabs"),
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          if (ImGui::BeginTable("HeaderTabTable", 3,
                                ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Element", ImGuiTableColumnFlags_WidthFixed,
                                    120.0f);
            ImGui::TableSetupColumn("Picker",
                                    ImGuiTableColumnFlags_WidthStretch, 0.6f);
            ImGui::TableSetupColumn("Preview",
                                    ImGuiTableColumnFlags_WidthStretch, 0.4f);
            ImGui::TableHeadersRow();

            auto header_tab_colors =
                std::vector<std::pair<const char*, Color*>>{
                    {"Header", &edit_theme.header},
                    {"Header Hovered", &edit_theme.header_hovered},
                    {"Header Active", &edit_theme.header_active},
                    {"Tab", &edit_theme.tab},
                    {"Tab Hovered", &edit_theme.tab_hovered},
                    {"Tab Active", &edit_theme.tab_active},
                    {"Tab Unfocused", &edit_theme.tab_unfocused},
                    {"Tab Unfocused Active", &edit_theme.tab_unfocused_active},
                    {"Tab Dimmed", &edit_theme.tab_dimmed},
                    {"Tab Dimmed Selected", &edit_theme.tab_dimmed_selected},
                    {"Title Background", &edit_theme.title_bg},
                    {"Title BG Active", &edit_theme.title_bg_active},
                    {"Title BG Collapsed", &edit_theme.title_bg_collapsed}};

            for (auto& [label, color_ptr] : header_tab_colors) {
              ImGui::TableNextRow();
              ImGui::TableNextColumn();
              ImGui::AlignTextToFramePadding();
              ImGui::Text("%s:", label);

              ImGui::TableNextColumn();
              ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
              std::string id = absl::StrFormat("##header_%s", label);
              if (ImGui::ColorEdit3(id.c_str(), &color_vec.x)) {
                *color_ptr = {color_vec.x, color_vec.y, color_vec.z,
                              color_vec.w};
                apply_live_preview();
              }

              ImGui::TableNextColumn();
              {
                StyleColorGuard btn_guard(ImGuiCol_Button, color_vec);
                ImGui::Button(absl::StrFormat("Preview %s", label).c_str(),
                              ImVec2(-1, 25));
              }
            }

            ImGui::EndTable();
          }
        }

        // Navigation and Special Elements
        if (ImGui::CollapsingHeader(tr("Navigation & Special"))) {
          if (ImGui::BeginTable("NavSpecialTable", 3,
                                ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Element", ImGuiTableColumnFlags_WidthFixed,
                                    120.0f);
            ImGui::TableSetupColumn("Picker",
                                    ImGuiTableColumnFlags_WidthStretch, 0.6f);
            ImGui::TableSetupColumn("Description",
                                    ImGuiTableColumnFlags_WidthStretch, 0.4f);
            ImGui::TableHeadersRow();

            auto nav_special_colors =
                std::vector<std::tuple<const char*, Color*, const char*>>{
                    {"Nav Cursor", &edit_theme.nav_cursor,
                     "Navigation cursor color"},
                    {"Nav Win Highlight", &edit_theme.nav_windowing_highlight,
                     "Window selection highlight"},
                    {"Nav Win Dim BG", &edit_theme.nav_windowing_dim_bg,
                     "Background dimming for navigation"},
                    {"Modal Win Dim BG", &edit_theme.modal_window_dim_bg,
                     "Background dimming for modals"},
                    {"Drag Drop Target", &edit_theme.drag_drop_target,
                     "Drag and drop target highlight"},
                    {"Docking Preview", &edit_theme.docking_preview,
                     "Docking area preview"},
                    {"Docking Empty BG", &edit_theme.docking_empty_bg,
                     "Empty docking space background"}};

            for (auto& [label, color_ptr, description] : nav_special_colors) {
              ImGui::TableNextRow();
              ImGui::TableNextColumn();
              ImGui::AlignTextToFramePadding();
              ImGui::Text("%s:", label);

              ImGui::TableNextColumn();
              ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
              std::string id = absl::StrFormat("##nav_%s", label);
              if (ImGui::ColorEdit4(id.c_str(), &color_vec.x)) {
                *color_ptr = {color_vec.x, color_vec.y, color_vec.z,
                              color_vec.w};
                apply_live_preview();
              }

              ImGui::TableNextColumn();
              ImGui::TextWrapped("%s", description);
            }

            ImGui::EndTable();
          }
        }

        ImGui::EndTabItem();
      }

      // Tables & Data Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Tables", ICON_MD_TABLE_CHART).c_str())) {
        if (ImGui::BeginTable("TablesDataTable", 3,
                              ImGuiTableFlags_SizingStretchProp)) {
          ImGui::TableSetupColumn("Element", ImGuiTableColumnFlags_WidthFixed,
                                  120.0f);
          ImGui::TableSetupColumn("Picker", ImGuiTableColumnFlags_WidthStretch,
                                  0.6f);
          ImGui::TableSetupColumn("Description",
                                  ImGuiTableColumnFlags_WidthStretch, 0.4f);
          ImGui::TableHeadersRow();

          auto table_colors =
              std::vector<std::tuple<const char*, Color*, const char*>>{
                  {"Table Header BG", &edit_theme.table_header_bg,
                   "Table column headers"},
                  {"Table Border Strong", &edit_theme.table_border_strong,
                   "Outer table borders"},
                  {"Table Border Light", &edit_theme.table_border_light,
                   "Inner table borders"},
                  {"Table Row BG", &edit_theme.table_row_bg,
                   "Normal table rows"},
                  {"Table Row BG Alt", &edit_theme.table_row_bg_alt,
                   "Alternating table rows"},
                  {"Tree Lines", &edit_theme.tree_lines,
                   "Tree view connection lines"}};

          for (auto& [label, color_ptr, description] : table_colors) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s:", label);

            ImGui::TableNextColumn();
            ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
            std::string id = absl::StrFormat("##table_%s", label);
            if (ImGui::ColorEdit4(id.c_str(), &color_vec.x)) {
              *color_ptr = {color_vec.x, color_vec.y, color_vec.z, color_vec.w};
              apply_live_preview();
            }

            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", description);
          }

          ImGui::EndTable();
        }

        ImGui::Separator();

        // Plots and Graphs
        if (ImGui::CollapsingHeader(tr("Plots & Graphs"))) {
          if (ImGui::BeginTable("PlotsTable", 3,
                                ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Element", ImGuiTableColumnFlags_WidthFixed,
                                    120.0f);
            ImGui::TableSetupColumn("Picker",
                                    ImGuiTableColumnFlags_WidthStretch, 0.6f);
            ImGui::TableSetupColumn("Description",
                                    ImGuiTableColumnFlags_WidthStretch, 0.4f);
            ImGui::TableHeadersRow();

            auto plot_colors =
                std::vector<std::tuple<const char*, Color*, const char*>>{
                    {"Plot Lines", &edit_theme.plot_lines, "Line plot color"},
                    {"Plot Lines Hovered", &edit_theme.plot_lines_hovered,
                     "Line plot hover color"},
                    {"Plot Histogram", &edit_theme.plot_histogram,
                     "Histogram fill color"},
                    {"Plot Histogram Hovered",
                     &edit_theme.plot_histogram_hovered,
                     "Histogram hover color"}};

            for (auto& [label, color_ptr, description] : plot_colors) {
              ImGui::TableNextRow();
              ImGui::TableNextColumn();
              ImGui::AlignTextToFramePadding();
              ImGui::Text("%s:", label);

              ImGui::TableNextColumn();
              ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
              std::string id = absl::StrFormat("##plot_%s", label);
              if (ImGui::ColorEdit3(id.c_str(), &color_vec.x)) {
                *color_ptr = {color_vec.x, color_vec.y, color_vec.z,
                              color_vec.w};
                apply_live_preview();
              }

              ImGui::TableNextColumn();
              ImGui::TextWrapped("%s", description);
            }

            ImGui::EndTable();
          }
        }

        ImGui::EndTabItem();
      }

      // Borders & Controls Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Borders", ICON_MD_BORDER_ALL).c_str())) {
        if (ImGui::BeginTable("BordersControlsTable", 3,
                              ImGuiTableFlags_SizingStretchProp)) {
          ImGui::TableSetupColumn("Element", ImGuiTableColumnFlags_WidthFixed,
                                  120.0f);
          ImGui::TableSetupColumn("Picker", ImGuiTableColumnFlags_WidthStretch,
                                  0.6f);
          ImGui::TableSetupColumn("Description",
                                  ImGuiTableColumnFlags_WidthStretch, 0.4f);
          ImGui::TableHeadersRow();

          auto border_control_colors =
              std::vector<std::tuple<const char*, Color*, const char*>>{
                  {"Border", &edit_theme.border, "General border color"},
                  {"Border Shadow", &edit_theme.border_shadow,
                   "Border shadow/depth"},
                  {"Separator", &edit_theme.separator,
                   "Horizontal/vertical separators"},
                  {"Separator Hovered", &edit_theme.separator_hovered,
                   "Separator hover state"},
                  {"Separator Active", &edit_theme.separator_active,
                   "Separator active/dragged state"},
                  {"Scrollbar BG", &edit_theme.scrollbar_bg,
                   "Scrollbar track background"},
                  {"Scrollbar Grab", &edit_theme.scrollbar_grab,
                   "Scrollbar handle"},
                  {"Scrollbar Grab Hovered", &edit_theme.scrollbar_grab_hovered,
                   "Scrollbar handle hover"},
                  {"Scrollbar Grab Active", &edit_theme.scrollbar_grab_active,
                   "Scrollbar handle active"},
                  {"Resize Grip", &edit_theme.resize_grip,
                   "Window resize grip"},
                  {"Resize Grip Hovered", &edit_theme.resize_grip_hovered,
                   "Resize grip hover"},
                  {"Resize Grip Active", &edit_theme.resize_grip_active,
                   "Resize grip active"}};

          for (auto& [label, color_ptr, description] : border_control_colors) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s:", label);

            ImGui::TableNextColumn();
            ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
            std::string id = absl::StrFormat("##border_%s", label);
            if (ImGui::ColorEdit4(id.c_str(), &color_vec.x)) {
              *color_ptr = {color_vec.x, color_vec.y, color_vec.z, color_vec.w};
              apply_live_preview();
            }

            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", description);
          }

          ImGui::EndTable();
        }

        ImGui::EndTabItem();
      }

      // Enhanced Colors Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Enhanced", ICON_MD_AUTO_AWESOME).c_str())) {
        ImGui::Text(
            tr("Enhanced semantic colors and editor-specific customization"));
        ImGui::Separator();

        // Enhanced semantic colors section
        if (ImGui::CollapsingHeader(tr("Enhanced Semantic Colors"),
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          if (ImGui::BeginTable("EnhancedSemanticTable", 3,
                                ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Color", ImGuiTableColumnFlags_WidthFixed,
                                    120.0f);
            ImGui::TableSetupColumn("Picker",
                                    ImGuiTableColumnFlags_WidthStretch, 0.6f);
            ImGui::TableSetupColumn("Description",
                                    ImGuiTableColumnFlags_WidthStretch, 0.4f);
            ImGui::TableHeadersRow();

            auto enhanced_colors =
                std::vector<std::tuple<const char*, Color*, const char*>>{
                    {"Code Background", &edit_theme.code_background,
                     "Code blocks background"},
                    {"Success Light", &edit_theme.success_light,
                     "Light success variant"},
                    {"Warning Light", &edit_theme.warning_light,
                     "Light warning variant"},
                    {"Error Light", &edit_theme.error_light,
                     "Light error variant"},
                    {"Info Light", &edit_theme.info_light,
                     "Light info variant"}};

            for (auto& [label, color_ptr, description] : enhanced_colors) {
              ImGui::TableNextRow();
              ImGui::TableNextColumn();
              ImGui::AlignTextToFramePadding();
              ImGui::Text("%s:", label);

              ImGui::TableNextColumn();
              ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
              std::string id = absl::StrFormat("##enhanced_%s", label);
              if (ImGui::ColorEdit3(id.c_str(), &color_vec.x)) {
                *color_ptr = {color_vec.x, color_vec.y, color_vec.z,
                              color_vec.w};
                apply_live_preview();
              }

              ImGui::TableNextColumn();
              ImGui::TextWrapped("%s", description);
            }

            ImGui::EndTable();
          }
        }

        // UI State colors section
        if (ImGui::CollapsingHeader(tr("UI State Colors"))) {
          if (ImGui::BeginTable("UIStateTable", 3,
                                ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Color", ImGuiTableColumnFlags_WidthFixed,
                                    120.0f);
            ImGui::TableSetupColumn("Picker",
                                    ImGuiTableColumnFlags_WidthStretch, 0.6f);
            ImGui::TableSetupColumn("Description",
                                    ImGuiTableColumnFlags_WidthStretch, 0.4f);
            ImGui::TableHeadersRow();

            // UI state colors with alpha support where needed
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text(tr("Active Selection:"));
            ImGui::TableNextColumn();
            ImVec4 active_selection =
                ConvertColorToImVec4(edit_theme.active_selection);
            if (ImGui::ColorEdit4("##active_selection", &active_selection.x)) {
              edit_theme.active_selection = {
                  active_selection.x, active_selection.y, active_selection.z,
                  active_selection.w};
              apply_live_preview();
            }
            ImGui::TableNextColumn();
            ImGui::TextWrapped(tr("Active/selected UI elements"));

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text(tr("Hover Highlight:"));
            ImGui::TableNextColumn();
            ImVec4 hover_highlight =
                ConvertColorToImVec4(edit_theme.hover_highlight);
            if (ImGui::ColorEdit4("##hover_highlight", &hover_highlight.x)) {
              edit_theme.hover_highlight = {
                  hover_highlight.x, hover_highlight.y, hover_highlight.z,
                  hover_highlight.w};
              apply_live_preview();
            }
            ImGui::TableNextColumn();
            ImGui::TextWrapped(tr("General hover state highlighting"));

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text(tr("Focus Border:"));
            ImGui::TableNextColumn();
            ImVec4 focus_border = ConvertColorToImVec4(edit_theme.focus_border);
            if (ImGui::ColorEdit3("##focus_border", &focus_border.x)) {
              edit_theme.focus_border = {focus_border.x, focus_border.y,
                                         focus_border.z, focus_border.w};
              apply_live_preview();
            }
            ImGui::TableNextColumn();
            ImGui::TextWrapped(tr("Border for focused input elements"));

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text(tr("Disabled Overlay:"));
            ImGui::TableNextColumn();
            ImVec4 disabled_overlay =
                ConvertColorToImVec4(edit_theme.disabled_overlay);
            if (ImGui::ColorEdit4("##disabled_overlay", &disabled_overlay.x)) {
              edit_theme.disabled_overlay = {
                  disabled_overlay.x, disabled_overlay.y, disabled_overlay.z,
                  disabled_overlay.w};
              apply_live_preview();
            }
            ImGui::TableNextColumn();
            ImGui::TextWrapped(
                tr("Semi-transparent overlay for disabled elements"));

            ImGui::EndTable();
          }
        }

        // Editor-specific colors section
        if (ImGui::CollapsingHeader(tr("Editor-Specific Colors"))) {
          if (ImGui::BeginTable("EditorColorsTable", 3,
                                ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Color", ImGuiTableColumnFlags_WidthFixed,
                                    120.0f);
            ImGui::TableSetupColumn("Picker",
                                    ImGuiTableColumnFlags_WidthStretch, 0.6f);
            ImGui::TableSetupColumn("Description",
                                    ImGuiTableColumnFlags_WidthStretch, 0.4f);
            ImGui::TableHeadersRow();

            auto editor_colors =
                std::vector<std::tuple<const char*, Color*, const char*, bool>>{
                    {"Editor Background", &edit_theme.editor_background,
                     "Main editor canvas background", false},
                    {"Editor Grid", &edit_theme.editor_grid,
                     "Grid lines in map/graphics editors", true},
                    {"Editor Cursor", &edit_theme.editor_cursor,
                     "Cursor color in editors", false},
                    {"Editor Selection", &edit_theme.editor_selection,
                     "Selection highlight in editors", true},
                    {"Entrance Marker", &edit_theme.entrance_color,
                     "Overworld entrance boxes", true},
                    {"Hole Marker", &edit_theme.hole_color,
                     "Overworld hole boxes", true},
                    {"Exit Marker", &edit_theme.exit_color,
                     "Overworld exit boxes", true},
                    {"Item Marker", &edit_theme.item_color,
                     "Overworld item boxes", true},
                    {"Sprite Marker", &edit_theme.sprite_color,
                     "Overworld sprite boxes", true},
                    {"Transport Marker", &edit_theme.transport_color,
                     "Transport and connection markers", true},
                    {"Music Zone Marker", &edit_theme.music_zone_color,
                     "Music zone markers", true}};

            for (auto& [label, color_ptr, description, use_alpha] :
                 editor_colors) {
              ImGui::TableNextRow();
              ImGui::TableNextColumn();
              ImGui::AlignTextToFramePadding();
              ImGui::Text("%s:", label);

              ImGui::TableNextColumn();
              ImVec4 color_vec = ConvertColorToImVec4(*color_ptr);
              std::string id = absl::StrFormat("##editor_%s", label);
              if (use_alpha ? ImGui::ColorEdit4(id.c_str(), &color_vec.x)
                            : ImGui::ColorEdit3(id.c_str(), &color_vec.x)) {
                *color_ptr = {color_vec.x, color_vec.y, color_vec.z,
                              color_vec.w};
                apply_live_preview();
              }

              ImGui::TableNextColumn();
              ImGui::TextWrapped("%s", description);
            }

            ImGui::EndTable();
          }
        }

        ImGui::EndTabItem();
      }

      // Density & Layout Tab
      if (ImGui::BeginTabItem(
              absl::StrFormat("%s Density", ICON_MD_DENSITY_SMALL).c_str())) {
        ImGui::Text(tr("Control UI density, spacing, and typography scaling"));
        ImGui::Separator();

        // Density Preset Selector
        {
          StyleColorGuard preset_heading(
              ImGuiCol_Text, ConvertColorToImVec4(edit_theme.text_primary));
          ImGui::Text(tr("%s Quick Presets"), ICON_MD_TUNE);
        }
        ImGui::Spacing();

        // Get current preset
        int current_preset = static_cast<int>(edit_theme.density_preset);

        // 20x12 padding inside a fixed 130px button clips "Comfortable".
        // Use the theme's button padding and size the control to its label.
        const float preset_pad = LayoutHelpers::GetButtonPadding();
        StyleVarGuard preset_vars({
            {ImGuiStyleVar_FramePadding,
             ImVec2(preset_pad, preset_pad * 0.75f)},
            {ImGuiStyleVar_ItemSpacing,
             ImVec2(LayoutHelpers::GetStandardSpacing(),
                    ImGui::GetStyle().ItemSpacing.y)},
        });

        const float content_right =
            ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        float row_right = ImGui::GetCursorScreenPos().x;
        bool placed_preset = false;
        const ImVec4 accent_fill(edit_theme.accent.red, edit_theme.accent.green,
                                 edit_theme.accent.blue, 0.8f);
        auto draw_preset = [&](const char* label, bool selected,
                               DensityPreset preset, const char* tooltip) {
          const ImVec2 text_size = ImGui::CalcTextSize(label);
          const ImVec2 frame = ImGui::GetStyle().FramePadding;
          const ImVec2 button_size(text_size.x + frame.x * 2.0f,
                                   text_size.y + frame.y * 2.0f);
          const float spacing = ImGui::GetStyle().ItemSpacing.x;
          if (placed_preset &&
              row_right + spacing + button_size.x <= content_right + 0.5f) {
            ImGui::SameLine();
          }
          std::optional<StyleColorGuard> selected_guard;
          if (selected) {
            selected_guard.emplace(
                std::initializer_list<StyleColorGuard::Entry>{
                    {ImGuiCol_Button, accent_fill},
                    {ImGuiCol_Text, LabelForThemeFill(accent_fill, edit_theme)},
                });
          }
          if (ImGui::Button(label, button_size)) {
            edit_theme.ApplyDensityPreset(preset);
            apply_live_preview();
          }
          row_right = ImGui::GetItemRectMax().x;
          placed_preset = true;
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", tooltip);
          }
        };

        draw_preset(absl::StrFormat("%s Compact", ICON_MD_COMPRESS).c_str(),
                    current_preset == 0, DensityPreset::kCompact,
                    tr("Dense UI with smaller widgets and tighter spacing\n"
                       "Best for: Information-dense workflows"));
        draw_preset(absl::StrFormat("%s Normal", ICON_MD_CHECK).c_str(),
                    current_preset == 1, DensityPreset::kNormal,
                    tr("Balanced spacing and widget sizes\n"
                       "Best for: General use"));
        draw_preset(absl::StrFormat("%s Comfortable", ICON_MD_EXPAND).c_str(),
                    current_preset == 2, DensityPreset::kComfortable,
                    tr("Spacious layout with larger click targets\n"
                       "Best for: Touch screens, accessibility"));

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // Advanced Controls
        if (ImGui::CollapsingHeader(tr("Advanced Density Controls"))) {
          ImGui::Indent();

          ImGui::Text(tr("Fine-tune individual spacing multipliers:"));
          ImGui::Spacing();

          // Compact factor slider
          if (ImGui::SliderFloat(tr("Compact Factor"),
                                 &edit_theme.compact_factor, 0.5f, 1.5f,
                                 "%.2f")) {
            apply_live_preview();
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                tr("Global density multiplier (0.5 = very compact, "
                   "1.5 = very spacious)"));
          }

          ImGui::Spacing();

          // Widget height
          if (ImGui::SliderFloat(tr("Widget Height"),
                                 &edit_theme.widget_height_multiplier, 0.6f,
                                 1.5f, "%.2f")) {
            apply_live_preview();
          }

          // Spacing
          if (ImGui::SliderFloat(tr("Item Spacing"),
                                 &edit_theme.spacing_multiplier, 0.5f, 1.5f,
                                 "%.2f")) {
            apply_live_preview();
          }

          // Toolbar height
          if (ImGui::SliderFloat(tr("Toolbar Height"),
                                 &edit_theme.toolbar_height_multiplier, 0.5f,
                                 1.2f, "%.2f")) {
            apply_live_preview();
          }

          // Panel padding
          if (ImGui::SliderFloat(tr("Panel Padding"),
                                 &edit_theme.panel_padding_multiplier, 0.5f,
                                 1.5f, "%.2f")) {
            apply_live_preview();
          }

          // Button padding
          if (ImGui::SliderFloat(tr("Button Padding"),
                                 &edit_theme.button_padding_multiplier, 0.5f,
                                 1.5f, "%.2f")) {
            apply_live_preview();
          }

          // Table row height
          if (ImGui::SliderFloat(tr("Table Row Height"),
                                 &edit_theme.table_row_height_multiplier, 0.7f,
                                 1.5f, "%.2f")) {
            apply_live_preview();
          }

          ImGui::Unindent();
        }

        // Style Rounding Controls
        if (ImGui::CollapsingHeader(tr("Corner Rounding"))) {
          ImGui::Indent();

          if (ImGui::SliderFloat(tr("Window Rounding"),
                                 &edit_theme.window_rounding, 0.0f, 20.0f,
                                 "%.1f")) {
            apply_live_preview();
          }

          if (ImGui::SliderFloat(tr("Frame Rounding"),
                                 &edit_theme.frame_rounding, 0.0f, 12.0f,
                                 "%.1f")) {
            apply_live_preview();
          }

          if (ImGui::SliderFloat(tr("Tab Rounding"), &edit_theme.tab_rounding,
                                 0.0f, 12.0f, "%.1f")) {
            apply_live_preview();
          }

          if (ImGui::SliderFloat(tr("Scrollbar Rounding"),
                                 &edit_theme.scrollbar_rounding, 0.0f, 12.0f,
                                 "%.1f")) {
            apply_live_preview();
          }

          if (ImGui::SliderFloat(tr("Grab Rounding"), &edit_theme.grab_rounding,
                                 0.0f, 12.0f, "%.1f")) {
            apply_live_preview();
          }

          ImGui::Unindent();
        }

        // Animation Settings
        if (ImGui::CollapsingHeader(tr("Animation Settings"))) {
          ImGui::Indent();

          if (ImGui::Checkbox(tr("Enable Animations"),
                              &edit_theme.enable_animations)) {
            apply_live_preview();
          }

          if (edit_theme.enable_animations) {
            if (ImGui::SliderFloat(tr("Animation Speed"),
                                   &edit_theme.animation_speed, 0.5f, 2.0f,
                                   "%.2f")) {
              apply_live_preview();
            }
          }

          if (ImGui::Checkbox(tr("Enable Glow Effects"),
                              &edit_theme.enable_glow_effects)) {
            apply_live_preview();
          }

          ImGui::Unindent();
        }

        ImGui::EndTabItem();
      }

      ImGui::EndTabBar();
    }

    ImGui::Separator();

    // These actions used to share one SameLine run and clipped once the
    // native window was narrower than the combined labels.
    const float action_right =
        ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    float action_row_right = ImGui::GetCursorScreenPos().x;
    bool placed_action = false;
    auto theme_action = [&](const char* label) {
      const ImVec2 text_size = ImGui::CalcTextSize(label);
      const ImVec2 frame = ImGui::GetStyle().FramePadding;
      const float width = text_size.x + frame.x * 2.0f;
      const float spacing = ImGui::GetStyle().ItemSpacing.x;
      if (placed_action &&
          action_row_right + spacing + width <= action_right + 0.5f) {
        ImGui::SameLine();
      }
      placed_action = true;
      const bool clicked = ImGui::Button(label);
      action_row_right = ImGui::GetItemRectMax().x;
      return clicked;
    };

    if (theme_action(tr("Preview Theme"))) {
      ApplyTheme(edit_theme);
    }

    if (theme_action(tr("Reset to Current"))) {
      edit_theme = current_theme_;
      // Safe string copy with bounds checking
      size_t name_len =
          std::min(current_theme_.name.length(), sizeof(theme_name) - 1);
      std::memcpy(theme_name, current_theme_.name.c_str(), name_len);
      theme_name[name_len] = '\0';

      size_t desc_len = std::min(current_theme_.description.length(),
                                 sizeof(theme_description) - 1);
      std::memcpy(theme_description, current_theme_.description.c_str(),
                  desc_len);
      theme_description[desc_len] = '\0';

      size_t author_len =
          std::min(current_theme_.author.length(), sizeof(theme_author) - 1);
      std::memcpy(theme_author, current_theme_.author.c_str(), author_len);
      theme_author[author_len] = '\0';

      // Reset backup state since we're back to current theme
      if (theme_backup_made) {
        theme_backup_made = false;
        // Restore-the-canonical-theme, so it must route through ReapplyTheme:
        // ApplyToImGui cannot reproduce ColorsYaze() for Classic YAZE. Copy
        // first — ReapplyTheme reassigns current_theme_.
        const Theme restored = current_theme_;
        ReapplyTheme(restored);
      }
    }

    if (theme_action(tr("Save Theme"))) {
      edit_theme.name = std::string(theme_name);
      edit_theme.description = std::string(theme_description);
      edit_theme.author = std::string(theme_author);

      // Add to themes map and apply
      themes_[edit_theme.name] = edit_theme;
      ApplyTheme(edit_theme);

      // Reset backup state since theme is now applied
      theme_backup_made = false;
    }

    // Save Over Current button - overwrites the current theme file
    std::string current_file_path = GetCurrentThemeFilePath();
    bool can_save_over = !current_file_path.empty();

    {
      DisabledScope disabled_save(!can_save_over);

      if (theme_action(tr("Save Over Current"))) {
        edit_theme.name = std::string(theme_name);
        edit_theme.description = std::string(theme_description);
        edit_theme.author = std::string(theme_author);

        auto status = SaveThemeToFile(edit_theme, current_file_path);
        if (status.ok()) {
          // Update themes map and apply
          themes_[edit_theme.name] = edit_theme;
          ApplyTheme(edit_theme);
          theme_backup_made =
              false;  // Reset backup state since theme is now applied
        } else {
          LOG_ERROR("Theme Manager", "Failed to save over current theme");
        }
      }
    }

    if (ImGui::IsItemHovered() && can_save_over) {
      ImGui::BeginTooltip();
      ImGui::Text(tr("Save over current theme file:"));
      ImGui::Text("%s", current_file_path.c_str());
      ImGui::EndTooltip();
    } else if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();
      ImGui::Text(tr("No current theme file to overwrite"));
      ImGui::Text(tr("Use 'Save to File...' to create a new theme file"));
      ImGui::EndTooltip();
    }

    if (theme_action(tr("Save to File..."))) {
      edit_theme.name = std::string(theme_name);
      edit_theme.description = std::string(theme_description);
      edit_theme.author = std::string(theme_author);

      // Use save file dialog with proper defaults
      std::string safe_name =
          edit_theme.name.empty() ? "custom_theme" : edit_theme.name;
      auto file_path =
          util::FileDialogWrapper::ShowSaveFileDialog(safe_name, "theme");

      if (!file_path.empty()) {
        // Ensure .theme extension
        if (file_path.find(".theme") == std::string::npos) {
          file_path += ".theme";
        }

        auto status = SaveThemeToFile(edit_theme, file_path);
        if (status.ok()) {
          // Also add to themes map for immediate use
          themes_[edit_theme.name] = edit_theme;
          ApplyTheme(edit_theme);
        } else {
          LOG_ERROR("Theme Manager", "Failed to save theme");
        }
      }
    }

    if (ImGui::IsItemHovered()) {
      ImGui::BeginTooltip();
      ImGui::Text(tr("Save theme to a .theme file"));
      ImGui::Text(tr("Saved themes can be shared and loaded later"));
      ImGui::EndTooltip();
    }
  }
  ImGui::End();
}

}  // namespace gui
}  // namespace yaze
