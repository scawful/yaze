#include "app/gui/core/theme_manager.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/layout_helpers.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"

namespace yaze {
namespace gui {
namespace {

std::filesystem::path ThemesDir() {
  std::error_code ec;
  const std::filesystem::path rel("assets/themes");
  for (std::filesystem::path dir = std::filesystem::current_path(ec);
       !dir.empty(); dir = dir.parent_path()) {
    const auto candidate = dir / rel;
    if (std::filesystem::is_directory(candidate, ec)) {
      return candidate;
    }
    if (dir == dir.parent_path()) {
      break;
    }
  }
  return std::filesystem::path(__FILE__)
             .parent_path()
             .parent_path()
             .parent_path()
             .parent_path() /
         rel;
}

ImVec4 EffectiveSurface(const Theme& theme) {
  const ImVec4 bg(theme.background.red, theme.background.green,
                  theme.background.blue, 1.0f);
  const ImVec4 win = ConvertColorToImVec4(theme.window_bg);
  if (win.w <= 0.01f) {
    return bg;
  }
  ImVec4 out = CompositeColor(win, bg);
  out.w = 1.0f;
  return out;
}

float ContrastOnSurface(const Color& color, const ImVec4& surface) {
  return ContrastRatio(CompositeColor(ConvertColorToImVec4(color), surface),
                       surface);
}

void ExpectThemePassesWcagFloors(const Theme& theme, const std::string& label,
                                 float min_secondary_ratio) {
  const ImVec4 bg = EffectiveSurface(theme);
  EXPECT_GE(ContrastOnSurface(theme.text_primary, bg), 4.5f) << label;
  EXPECT_GE(ContrastOnSurface(theme.text_secondary, bg), min_secondary_ratio)
      << label;
  EXPECT_GE(ContrastOnSurface(theme.text_disabled, bg), 3.0f) << label;

  const ImVec4 nav_opaque(theme.nav_cursor.red, theme.nav_cursor.green,
                          theme.nav_cursor.blue, 1.0f);
  EXPECT_GE(ContrastRatio(nav_opaque, bg), 4.5f) << label;

  if (RelativeLuminance(bg) > 0.35f) {
    EXPECT_GE(ContrastOnSurface(theme.error, bg), 4.5f) << label << " error";
    EXPECT_GE(ContrastOnSurface(theme.warning, bg), 4.5f)
        << label << " warning";
    EXPECT_GE(ContrastOnSurface(theme.success, bg), 4.5f)
        << label << " success";
    EXPECT_GE(ContrastOnSurface(theme.info, bg), 4.5f) << label << " info";
  }
}

class ThemeContrastTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->AddFontDefault();
    io.DisplaySize = ImVec2(1280.0f, 800.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_);
  }

  ImGuiContext* previous_ = nullptr;
  ImGuiContext* context_ = nullptr;
};

TEST_F(ThemeContrastTest, AllBundledThemeFilesMeetContrastFloors) {
  const auto themes_dir = ThemesDir();
  ASSERT_TRUE(std::filesystem::is_directory(themes_dir)) << themes_dir;

  std::vector<std::filesystem::path> files;
  for (const auto& entry : std::filesystem::directory_iterator(themes_dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".theme") {
      files.push_back(entry.path());
    }
  }
  std::sort(files.begin(), files.end());
  ASSERT_GE(files.size(), 31u);

  auto& manager = ThemeManager::Get();
  for (const auto& file : files) {
    const absl::Status status = manager.LoadThemeFromFile(file.string());
    ASSERT_TRUE(status.ok()) << file << ": " << status;
    const Theme& theme = manager.GetCurrentTheme();
    ExpectThemePassesWcagFloors(theme, file.filename().string(), 5.0f);
  }
}

TEST_F(ThemeContrastTest, BuiltInAndGeneratedThemesMeetContrastFloors) {
  auto& manager = ThemeManager::Get();
  manager.InitializeBuiltInThemes();

  ExpectThemePassesWcagFloors(BuildClassicYazeTheme(), "builtin:Classic YAZE",
                              4.5f);
  for (const char* name :
       {"YAZE Tre", kCharcoalThemeName, kStudioLightThemeName}) {
    const Theme* theme = manager.GetTheme(name);
    ASSERT_NE(theme, nullptr) << name;
    ExpectThemePassesWcagFloors(*theme, std::string("builtin:") + name, 4.5f);
  }

  for (const float hue : {15.0f, 45.0f, 130.0f, 210.0f, 285.0f}) {
    const Color accent = Color::FromHSL(hue, 0.7f, 0.5f);
    for (const bool dark_mode : {true, false}) {
      const Theme generated =
          manager.GenerateThemeFromAccent(accent, dark_mode);
      ExpectThemePassesWcagFloors(
          generated,
          "generated(hue=" + std::to_string(static_cast<int>(hue)) +
              ", dark=" + std::to_string(dark_mode) + ")",
          4.5f);
    }
  }
}

TEST_F(ThemeContrastTest,
       ApplyToImGuiSetsCrispNavCursorAndRendersMutedHelpers) {
  auto& manager = ThemeManager::Get();
  manager.InitializeBuiltInThemes();

  manager.ApplyClassicYazeTheme();
  {
    const ImGuiStyle& style = ImGui::GetStyle();
    ImVec4 bg = style.Colors[ImGuiCol_WindowBg];
    bg.w = 1.0f;
    ImVec4 nav = style.Colors[ImGuiCol_NavCursor];
    EXPECT_GE(nav.w, 0.99f);
    nav.w = 1.0f;
    EXPECT_GE(ContrastRatio(nav, bg), 4.5f);
  }

  manager.ApplyTheme(kStudioLightThemeName);
  {
    const ImGuiStyle& style = ImGui::GetStyle();
    ImVec4 bg = style.Colors[ImGuiCol_WindowBg];
    bg.w = 1.0f;
    ImVec4 nav = style.Colors[ImGuiCol_NavCursor];
    EXPECT_GE(nav.w, 0.99f);
    nav.w = 1.0f;
    EXPECT_GE(ContrastRatio(nav, bg), 4.5f);
  }

  ImGui::NewFrame();
  ImGui::Begin("Accessibility Helpers");
  TextMuted("Secondary %d", 1);
  TextMutedUnformatted("Unformatted secondary");
  TextMutedWrapped("Wrapped secondary guidance text");
  StatusBadge("Board synced", ButtonType::Success, ICON_MD_CLOUD_DONE);
  StatusBadge("Pending", ButtonType::Warning);
  ImGui::End();
  ImGui::Render();
}

TEST(ResponsiveLayoutHelpersTest, BreakpointsSplitAndScaleWorkAcrossMonitors) {
  EXPECT_EQ(LayoutHelpers::GetResponsiveBreakpoint(500.0f, 16.0f),
            LayoutBreakpoint::kCompact);
  EXPECT_EQ(LayoutHelpers::GetResponsiveBreakpoint(900.0f, 16.0f),
            LayoutBreakpoint::kStandard);
  EXPECT_EQ(LayoutHelpers::GetResponsiveBreakpoint(1600.0f, 16.0f),
            LayoutBreakpoint::kWide);

  EXPECT_FALSE(LayoutHelpers::ShouldUseSplitLayout(450.0f, 16.0f));
  EXPECT_TRUE(LayoutHelpers::ShouldUseSplitLayout(960.0f, 16.0f));

  EXPECT_FLOAT_EQ(LayoutHelpers::ComputeMasterPaneWidth(450.0f, 16.0f), 0.0f);
  const float laptop_pane =
      LayoutHelpers::ComputeMasterPaneWidth(960.0f, 16.0f);
  EXPECT_GE(laptop_pane, 17.0f * 16.0f);
  EXPECT_LE(laptop_pane, 28.0f * 16.0f);

  const float ultrawide_pane =
      LayoutHelpers::ComputeMasterPaneWidth(2400.0f, 16.0f);
  EXPECT_FLOAT_EQ(ultrawide_pane, 28.0f * 16.0f);

  // Laptop vs 4K responsiveness.
  EXPECT_FLOAT_EQ(
      LayoutHelpers::ComputeResponsiveUiScale(1440.0f, 900.0f, 1.0f, 1.0f),
      1.0f);
  EXPECT_GT(
      LayoutHelpers::ComputeResponsiveUiScale(3840.0f, 2160.0f, 1.0f, 1.0f),
      1.0f);
  EXPECT_FLOAT_EQ(
      LayoutHelpers::ComputeResponsiveUiScale(0.0f, 0.0f, 1.0f, 1.0f), 1.0f);

  EXPECT_EQ(LayoutHelpers::ComputeResponsiveColumns(200.0f, 180.0f), 1);
  EXPECT_EQ(LayoutHelpers::ComputeResponsiveColumns(800.0f, 180.0f, 8.0f, 6),
            4);
}

}  // namespace
}  // namespace gui
}  // namespace yaze
