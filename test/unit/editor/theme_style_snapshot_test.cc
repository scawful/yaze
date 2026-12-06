// Pins semantic theme tokens on Classic YAZE so subsequent migration phases
// (5.3 overlays, 5.4 brand, 5.5 presets) can't silently shift values that
// editor code now reads through `gui::GetErrorColor()` etc.
//
// Scope is deliberately narrow: only the four semantic tokens directly
// consumed by Phase 5.2 migrations (error/warning/success/info) plus a few
// Classic-YAZE identity colors (primary/secondary/accent). A full ImGui
// GetStyle().Colors[] snapshot would be louder but needs an ImGui context
// and regenerates on every minor theme tweak. The semantic-token pin is
// what callers actually depend on.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <utility>

#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "nlohmann/json.hpp"
#include "unique_temp_path.h"

namespace yaze::gui {
namespace {

std::vector<std::string> ShippedFileThemeNames() {
  return {"Blood Moon",
          "Breath of the Wild",
          "Catppuccin Mocha",
          "Clean White",
          "Cyberpunk",
          "Deep Blue",
          "Dracula",
          "Forest",
          "Forest Light",
          "Gallery Dark",
          "Gallery Light",
          "Gruvbox",
          "Majora's Moon",
          "Maroon",
          "Midnight",
          "Midnight Light",
          "Nord",
          "Ocean",
          "Ocean Light",
          "Off-White",
          "Pure Black",
          "Rosé Pine",
          "Slate Gray",
          "Solarized Dark",
          "Solarized Light",
          "Sunset",
          "Temple of Time",
          "Tokyo Night",
          "Twilight",
          "Wind Waker",
          "YAZE Tre"};
}

// Helper: Classic YAZE stores palette entries as 0-255 ints via RGBA(r,g,b,a).
// Color::red/green/blue are floats in [0,1]. Compare with a tiny epsilon so
// roundtrip (int → float → back) doesn't flake.
void ExpectRgbNear(const Color& c, int r, int g, int b, int a = 255) {
  constexpr float kEps = 1.0f / 255.0f + 1e-5f;
  EXPECT_NEAR(c.red, r / 255.0f, kEps) << "red mismatch";
  EXPECT_NEAR(c.green, g / 255.0f, kEps) << "green mismatch";
  EXPECT_NEAR(c.blue, b / 255.0f, kEps) << "blue mismatch";
  EXPECT_NEAR(c.alpha, a / 255.0f, kEps) << "alpha mismatch";
}

// temp_directory_path() is shared by every process for this user, so a fixed
// filename collides when two checkouts (or two CI shards) test at once.
std::filesystem::path TempThemePath(const char* stem) {
  // getpid() is not portable to the Windows job; a clock token plus a counter
  // is, and is unique across concurrent processes either way.
  static const std::string token = std::to_string(
      std::chrono::high_resolution_clock::now().time_since_epoch().count());
  static int serial = 0;
  return std::filesystem::temp_directory_path() /
         (std::string("yaze_") + stem + "_" + token + "_" +
          std::to_string(++serial) + ".theme");
}

// ApplyClassicYazeTheme() calls into ImGui::GetStyle() via ColorsYaze(), which
// aborts without an active context. Fixture spins up a headless ImGui context
// per test so the theme application path is well-defined.
class ThemeStyleSnapshotTest : public ::testing::Test {
 protected:
  void SetUp() override {
    imgui_context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_context_);
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::GetIO().DisplaySize = ImVec2(1280.0f, 720.0f);
  }

  void TearDown() override {
    if (imgui_context_ != nullptr) {
      ImGui::DestroyContext(imgui_context_);
      imgui_context_ = nullptr;
    }
  }

  ImGuiContext* imgui_context_ = nullptr;
};

TEST_F(ThemeStyleSnapshotTest, StudioAppearanceSwitchPersistsInBothDirections) {
  auto& mgr = ThemeManager::Get();
  ASSERT_NE(mgr.GetTheme(kCharcoalThemeName), nullptr);
  ASSERT_NE(mgr.GetTheme(kStudioLightThemeName), nullptr);
  // This test pins the built-in pair; the defaults are file themes.
  mgr.SetPreferredAppearanceThemes(kCharcoalThemeName, kStudioLightThemeName);

  mgr.ApplyClassicYazeTheme(DensityPreset::kCompact);
  std::vector<std::string> applied_names;
  mgr.SetOnThemeChangedCallback(
      [&](const std::string& name) { applied_names.push_back(name); });

  EXPECT_FALSE(mgr.IsLightAppearance());
  mgr.ToggleStudioAppearance();
  EXPECT_TRUE(mgr.IsLightAppearance());
  ExpectRgbNear(mgr.GetCurrentTheme().window_bg, 247, 248, 250);
  ExpectRgbNear(mgr.GetCurrentTheme().text_primary, 33, 38, 45);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().Colors[ImGuiCol_WindowBg].x, 247 / 255.0f);
  EXPECT_EQ(mgr.GetCurrentTheme().density_preset, DensityPreset::kCompact);

  mgr.ToggleStudioAppearance();
  EXPECT_FALSE(mgr.IsLightAppearance());
  ExpectRgbNear(mgr.GetCurrentTheme().window_bg, 28, 29, 31);
  ExpectRgbNear(mgr.GetCurrentTheme().text_primary, 236, 239, 243);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().Colors[ImGuiCol_WindowBg].x, 28 / 255.0f);
  EXPECT_EQ(mgr.GetCurrentTheme().density_preset, DensityPreset::kCompact);
  mgr.SetOnThemeChangedCallback({});

  EXPECT_EQ(applied_names, (std::vector<std::string>{kStudioLightThemeName,
                                                     kCharcoalThemeName}));
  mgr.SetPreferredAppearanceThemes("", "");
  mgr.ApplyClassicYazeTheme(DensityPreset::kNormal);
}

TEST_F(ThemeStyleSnapshotTest,
       AppearanceSwitchUsesPreferredThemesWithFallback) {
  auto& mgr = ThemeManager::Get();
  // Defaults: the shipped Pure Black / Gallery Light pair when their files
  // were discovered, otherwise the built-in pair.
  mgr.SetPreferredAppearanceThemes("", "");
  const bool shipped = mgr.GetTheme(kDefaultDarkThemeName) != nullptr &&
                       mgr.GetTheme(kDefaultLightThemeName) != nullptr;
  EXPECT_EQ(mgr.ResolveAppearanceTheme(false),
            shipped ? kDefaultDarkThemeName : kCharcoalThemeName);
  EXPECT_EQ(mgr.ResolveAppearanceTheme(true),
            shipped ? kDefaultLightThemeName : kStudioLightThemeName);

  // Unknown names fall through to the defaults instead of failing.
  mgr.SetPreferredAppearanceThemes("No Such Dark Theme", "No Such Light");
  EXPECT_EQ(mgr.ResolveAppearanceTheme(false),
            shipped ? kDefaultDarkThemeName : kCharcoalThemeName);

  // A chosen pair drives the switch in both directions.
  mgr.SetPreferredAppearanceThemes(kCharcoalThemeName, kStudioLightThemeName);
  mgr.ApplyTheme(kCharcoalThemeName);
  mgr.ToggleStudioAppearance();
  EXPECT_EQ(mgr.GetCurrentThemeName(), kStudioLightThemeName);
  EXPECT_TRUE(mgr.IsLightTheme(kStudioLightThemeName));
  EXPECT_FALSE(mgr.IsLightTheme(kCharcoalThemeName));
  mgr.ToggleStudioAppearance();
  EXPECT_EQ(mgr.GetCurrentThemeName(), kCharcoalThemeName);

  mgr.SetPreferredAppearanceThemes("", "");
  mgr.ApplyClassicYazeTheme(DensityPreset::kNormal);
}

TEST_F(ThemeStyleSnapshotTest, InterfaceScaleScalesSpacingAndText) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyTheme(kCharcoalThemeName);
  const float padding = ImGui::GetStyle().FramePadding.x;
  mgr.SetInterfaceScale(1.5f);
  EXPECT_FLOAT_EQ(mgr.GetInterfaceScale(), 1.5f);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FramePadding.x, padding * 1.5f);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FontScaleDpi, 1.5f);
  // Switching themes keeps the scale.
  mgr.ApplyTheme(kStudioLightThemeName);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FramePadding.x, padding * 1.5f);
  // Out-of-range values clamp.
  mgr.SetInterfaceScale(9.0f);
  EXPECT_FLOAT_EQ(mgr.GetInterfaceScale(), ThemeManager::kMaxInterfaceScale);
  mgr.SetInterfaceScale(1.0f);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FramePadding.x, padding);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FontScaleDpi, 1.0f);
  mgr.ApplyClassicYazeTheme(DensityPreset::kNormal);
}

// Interface scale reaches every ImGui size, not only spacing: authored
// rounding scales, and sizes no theme sets follow ImGui's defaults (never
// below them, so 1 px lines survive 75%). A scale change only resizes; it
// does not start the theme color transition.
TEST_F(ThemeStyleSnapshotTest, InterfaceScaleReachesAllSizesWithoutColorFade) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyTheme(kCharcoalThemeName);
  ASSERT_FALSE(mgr.IsTransitioning());
  const ImGuiStyle defaults;
  const Theme& theme = mgr.GetCurrentTheme();

  mgr.SetInterfaceScale(2.0f);
  EXPECT_FALSE(mgr.IsTransitioning());
  const ImGuiStyle& style = ImGui::GetStyle();
  EXPECT_FLOAT_EQ(style.WindowRounding, theme.window_rounding * 2.0f);
  EXPECT_FLOAT_EQ(style.TabRounding, theme.tab_rounding * 2.0f);
  EXPECT_FLOAT_EQ(style.TabBarOverlineSize,
                  std::trunc(defaults.TabBarOverlineSize * 2.0f));
  EXPECT_FLOAT_EQ(style.SeparatorTextPadding.x,
                  std::trunc(defaults.SeparatorTextPadding.x * 2.0f));
  EXPECT_FLOAT_EQ(style.DockingSeparatorSize,
                  std::trunc(defaults.DockingSeparatorSize * 2.0f));

  mgr.SetInterfaceScale(0.75f);
  EXPECT_FLOAT_EQ(style.InputTextCursorSize, defaults.InputTextCursorSize);
  EXPECT_FLOAT_EQ(style.SeparatorSize, defaults.SeparatorSize);
  EXPECT_FLOAT_EQ(style.FrameRounding, theme.frame_rounding * 0.75f);

  mgr.SetInterfaceScale(1.0f);
  EXPECT_FLOAT_EQ(style.WindowRounding, theme.window_rounding);
  EXPECT_FLOAT_EQ(style.TabBarOverlineSize, defaults.TabBarOverlineSize);
  mgr.ApplyClassicYazeTheme(DensityPreset::kNormal);
}

// Theme convention: every shipped theme keeps its primary text readable on
// the fills it is drawn over. Resting surfaces and selected fills need 4.5:1
// (WCAG AA body text); hover/pressed fills, which show briefly, need 3:1.
// Disabled text needs 2.3:1 and check marks 3:1 against the frame.
TEST_F(ThemeStyleSnapshotTest, ShippedThemesKeepTextReadable) {
  auto& mgr = ThemeManager::Get();
  auto luminance = [](const Color& c) {
    auto lin = [](float x) {
      return x <= 0.03928f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
    };
    return 0.2126f * lin(c.red) + 0.7152f * lin(c.green) +
           0.0722f * lin(c.blue);
  };
  auto ratio = [&](const Color& a, const Color& b) {
    const float la = luminance(a);
    const float lb = luminance(b);
    return (std::max(la, lb) + 0.05f) / (std::min(la, lb) + 0.05f);
  };
  auto over = [](const Color& fg, const Color& bg) {
    const float a = fg.alpha;
    return Color{fg.red * a + bg.red * (1 - a),
                 fg.green * a + bg.green * (1 - a),
                 fg.blue * a + bg.blue * (1 - a), 1.0f};
  };

  int checked = 0;
  for (const auto& path : mgr.DiscoverAvailableThemeFiles()) {
    std::ifstream in(path);
    std::string line;
    std::string name;
    while (std::getline(in, line)) {
      if (line.rfind("name=", 0) == 0) {
        name = line.substr(5);
        break;
      }
    }
    const Theme* theme = mgr.GetTheme(name);
    if (theme == nullptr) {
      continue;
    }
    ++checked;
    const Color base = theme->window_bg.WithAlpha(1.0f);
    const Color text = over(theme->text_primary, base);
    const std::pair<const char*, const Color*> resting[] = {
        {"window_bg", &theme->window_bg},
        {"child_bg", &theme->child_bg},
        {"popup_bg", &theme->popup_bg},
        {"menu_bar_bg", &theme->menu_bar_bg},
        {"button", &theme->button},
        {"frame_bg", &theme->frame_bg},
        {"header", &theme->header},
        {"tab", &theme->tab},
        {"tab_active", &theme->tab_active},
        {"table_header_bg", &theme->table_header_bg}};
    for (const auto& [key, fill] : resting) {
      EXPECT_GE(ratio(text, over(*fill, base)), 4.5f)
          << name << ": text_primary on " << key << " (" << path << ")";
    }
    const std::pair<const char*, const Color*> transient[] = {
        {"button_hovered", &theme->button_hovered},
        {"button_active", &theme->button_active},
        {"header_hovered", &theme->header_hovered},
        {"header_active", &theme->header_active},
        {"tab_hovered", &theme->tab_hovered}};
    for (const auto& [key, fill] : transient) {
      EXPECT_GE(ratio(text, over(*fill, base)), 3.0f)
          << name << ": text_primary on " << key << " (" << path << ")";
    }
    // ApplySmartDefaults lifts hint and status text to 3:1 against the
    // window as composited over the background (readability audit R2/R3).
    const Color surface =
        over(theme->window_bg, theme->background.WithAlpha(1.0f));
    const std::pair<const char*, const Color*> hint_and_status[] = {
        {"text_disabled", &theme->text_disabled},
        {"error", &theme->error},
        {"warning", &theme->warning},
        {"success", &theme->success},
        {"info", &theme->info}};
    for (const auto& [key, color] : hint_and_status) {
      EXPECT_GE(ratio(over(*color, surface), surface), 2.99f)
          << name << ": " << key << " on window_bg";
    }
    EXPECT_GE(ratio(over(theme->check_mark, base), over(theme->frame_bg, base)),
              3.0f)
        << name << ": check_mark on frame_bg";
  }
  EXPECT_GT(checked, 0) << "no shipped theme files were discovered";
}

TEST_F(ThemeStyleSnapshotTest, ClassicYazeSemanticTokens) {
  ThemeManager::Get().ApplyClassicYazeTheme();

  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  EXPECT_EQ(theme.name, "Classic YAZE");

  // Values below are pinned from ApplyClassicYazeTheme() in
  // src/app/gui/core/theme_manager.cc (around line 1981). If Classic YAZE
  // is intentionally retuned, update these expectations with the intended
  // values — do NOT loosen the test.
  ExpectRgbNear(theme.error, 220, 50, 50);
  ExpectRgbNear(theme.warning, 255, 200, 50);
  ExpectRgbNear(theme.success, 92, 115, 92);  // = primary (alttpLightGreen)
  ExpectRgbNear(theme.info, 70, 170, 255);
}

TEST_F(ThemeStyleSnapshotTest, ClassicYazeIdentityColors) {
  ThemeManager::Get().ApplyClassicYazeTheme();
  const auto& theme = ThemeManager::Get().GetCurrentTheme();

  // Canonical Classic YAZE ALTTP greens — if these shift, the theme is no
  // longer "Classic YAZE" in any meaningful sense. These pin the RGBA values
  // used in CreateFallbackYazeClassic.
  ExpectRgbNear(theme.primary, 92, 115, 92);   // alttpLightGreen
  ExpectRgbNear(theme.secondary, 71, 92, 71);  // alttpMidGreen
  ExpectRgbNear(theme.accent, 89, 119, 89);    // TabActive
}

// Regression for the Phase 5.1 restore path. Classic YAZE is intentionally
// kept out of themes_ (see ApplyClassicYazeTheme's off-by-one note), so a
// naive ApplyTheme("Classic YAZE") used to fall through LoadTheme's "not
// found" branch and land on YAZE Tre. The fix routes by name inside ApplyTheme
// so startup restore, command-palette switch, and any programmatic caller all
// end up on Classic YAZE. Without this test, the bug could resurface any time
// someone refactors the classic-theme off-by-one guard.
TEST_F(ThemeStyleSnapshotTest, ApplyThemeByNameRestoresClassicYaze) {
  // Prime to a different theme so the test actually observes a transition.
  // Avoids the false-positive where current_theme_name_ happened to already
  // be "Classic YAZE" from a prior TEST_F on the fixture-owned singleton.
  auto& mgr = ThemeManager::Get();
  mgr.ApplyTheme("YAZE Tre");
  ASSERT_EQ(mgr.GetCurrentThemeName(), "YAZE Tre");

  mgr.ApplyTheme("Classic YAZE");
  EXPECT_EQ(mgr.GetCurrentThemeName(), "Classic YAZE");
  EXPECT_EQ(mgr.GetCurrentTheme().name, "Classic YAZE");
}

TEST_F(ThemeStyleSnapshotTest, MissingThemeFallsBackToClassicYaze) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyTheme("YAZE Tre");
  ASSERT_EQ(mgr.GetCurrentThemeName(), "YAZE Tre");

  mgr.ApplyTheme("Definitely Missing Theme");
  EXPECT_EQ(mgr.GetCurrentThemeName(), "Classic YAZE");
  EXPECT_EQ(mgr.GetCurrentTheme().name, "Classic YAZE");
}

TEST_F(ThemeStyleSnapshotTest, AvailableThemesExposeClassicYaze) {
  auto& mgr = ThemeManager::Get();
  const auto themes = mgr.GetAvailableThemes();

  ASSERT_FALSE(themes.empty());
  EXPECT_EQ(themes.front(), "Classic YAZE");

  const Theme* classic = mgr.GetTheme("Classic YAZE");
  ASSERT_NE(classic, nullptr);
  EXPECT_EQ(classic->name, "Classic YAZE");
}

TEST_F(ThemeStyleSnapshotTest, PreviewClassicYazeThroughThemeListApi) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyTheme("YAZE Tre");
  ASSERT_EQ(mgr.GetCurrentThemeName(), "YAZE Tre");

  mgr.StartPreview("Classic YAZE");
  EXPECT_TRUE(mgr.IsPreviewActive());
  EXPECT_EQ(mgr.GetCurrentThemeName(), "Classic YAZE");

  mgr.EndPreview();
  EXPECT_EQ(mgr.GetCurrentThemeName(), "YAZE Tre");
}

// Regression for the review follow-up on 07619173: the new
// ApplyTheme("Classic YAZE") short-circuit routed directly to
// ApplyClassicYazeTheme, but that helper skipped the transition reset and
// AgentUI refresh that LoadTheme and ApplyTheme(const Theme&) perform. Left
// unchecked, an in-progress transition would keep lerping over the Classic
// style on subsequent UpdateTransition frames and agent panels would draw
// against stale cached theme colors. Assert that Classic apply leaves the
// transition state clean regardless of how it was entered.
TEST_F(ThemeStyleSnapshotTest, ApplyClassicYazeClearsTransitionState) {
  auto& mgr = ThemeManager::Get();

  // Prime a non-classic theme, then trigger a transition by re-applying it
  // through the Theme& overload (which sets transitioning_ when animations
  // are enabled). YAZE Tre ships with enable_animations=true by default.
  mgr.ApplyTheme("YAZE Tre");
  const auto* tre = mgr.GetTheme("YAZE Tre");
  ASSERT_NE(tre, nullptr);
  Theme tre_with_animation = *tre;
  tre_with_animation.enable_animations = true;
  mgr.ApplyTheme(tre_with_animation);
  ASSERT_TRUE(mgr.IsTransitioning())
      << "pre-condition: YAZE Tre re-apply should start a transition";

  mgr.ApplyTheme("Classic YAZE");
  EXPECT_FALSE(mgr.IsTransitioning())
      << "Classic YAZE apply must cancel the in-flight transition so "
         "UpdateTransition doesn't overwrite the Classic style.";
}

// Regression for the second review follow-up: Phase 5 initially only recorded
// theme file paths on load, so "Save Over Current" broke for themes that were
// freshly saved or renamed through the save dialog. SaveThemeToFile now
// populates theme_file_paths_ too — exercise that round trip.
TEST_F(ThemeStyleSnapshotTest, SaveThemeToFileRecordsPathForRenamedTheme) {
  namespace fs = std::filesystem;
  auto& mgr = ThemeManager::Get();

  // Build a freshly-named theme that has no pre-existing file association.
  const auto* base = mgr.GetTheme("YAZE Tre");
  ASSERT_NE(base, nullptr);
  Theme renamed = *base;
  renamed.name = "YazeThemeSnapshotRenamed";

  // Write it to a path no other test process uses.
  fs::path tmp_path =
      ::yaze::test::UniqueTempPath("yaze_theme_snapshot_renamed", ".theme");
  std::error_code ec;
  fs::remove(tmp_path, ec);  // ignore absent-file error

  auto save_status = mgr.SaveThemeToFile(renamed, tmp_path.string());
  ASSERT_TRUE(save_status.ok()) << save_status.message();

  // Apply by value so current_theme_name_ matches the renamed theme, then
  // ask the manager where the current theme lives. Without the save-side
  // path recording, this would fall through to filename synthesis and miss
  // the temp path entirely.
  mgr.ApplyTheme(renamed);
  EXPECT_EQ(mgr.GetCurrentThemeName(), "YazeThemeSnapshotRenamed");
  EXPECT_EQ(mgr.GetCurrentThemeFilePath(), tmp_path.string());

  fs::remove(tmp_path, ec);
}

// ColorsYaze() is the only writer for Classic YAZE's ImGui palette, so any
// ImGuiCol_ slot it skips keeps whatever the previously applied preset wrote.
// Switching preset -> Classic left docking previews, the text caret and tab
// overlines painted in the preset's colors.
TEST_F(ThemeStyleSnapshotTest, ClassicYazeWritesEveryImGuiColorSlot) {
  auto& mgr = ThemeManager::Get();
  // Poison every slot. ColorsYaze() is the ONLY writer for Classic YAZE, so
  // any slot it skips keeps whatever was there before — in practice the
  // previously applied preset, which is how Cyberpunk's purple docking
  // preview survived a switch to Classic. Asserting the whole array guards
  // the bug class, including slots a future ImGui upgrade adds.
  constexpr ImVec4 kSentinel(1.0f, 0.0f, 1.0f, 0.123f);
  ImVec4* colors = ImGui::GetStyle().Colors;
  for (int i = 0; i < ImGuiCol_COUNT; ++i) {
    colors[i] = kSentinel;
  }

  mgr.ApplyClassicYazeTheme();

  for (int i = 0; i < ImGuiCol_COUNT; ++i) {
    const bool untouched =
        colors[i].x == kSentinel.x && colors[i].y == kSentinel.y &&
        colors[i].z == kSentinel.z && colors[i].w == kSentinel.w;
    EXPECT_FALSE(untouched)
        << "ColorsYaze() left ImGuiCol_" << ImGui::GetStyleColorName(i)
        << " (index " << i << ") unwritten; it will inherit the previous theme";
  }
  // Style scalars ColorsYaze must also own.
  EXPECT_FLOAT_EQ(ImGui::GetStyle().TabRounding, 3.0f);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().GrabRounding, 5.0f);
}

// The preset writer has the same contract: Theme::ApplyToImGui() paints every
// slot, so switching Classic -> preset cannot leave Classic colors behind.
// Before ImGui 1.93 it skipped DragDropTargetBg and UnsavedMarker.
TEST_F(ThemeStyleSnapshotTest, PresetThemeWritesEveryImGuiColorSlot) {
  constexpr ImVec4 kSentinel(1.0f, 0.0f, 1.0f, 0.123f);
  ImVec4* colors = ImGui::GetStyle().Colors;
  for (int i = 0; i < ImGuiCol_COUNT; ++i) {
    colors[i] = kSentinel;
  }

  Theme().ApplyToImGui();

  for (int i = 0; i < ImGuiCol_COUNT; ++i) {
    const bool untouched =
        colors[i].x == kSentinel.x && colors[i].y == kSentinel.y &&
        colors[i].z == kSentinel.z && colors[i].w == kSentinel.w;
    EXPECT_FALSE(untouched)
        << "Theme::ApplyToImGui() left ImGuiCol_" << ImGui::GetStyleColorName(i)
        << " (index " << i << ") unwritten; it will inherit the previous theme";
  }
}

// Classic YAZE's spacing is part of its identity: ColorsYaze() sets
// FramePadding 6x3 and ItemSpacing 6x4. Carrying density across a theme
// switch must scale those authored dimensions, not replace them.
TEST_F(ThemeStyleSnapshotTest, ClassicYazeKeepsItsOwnSpacingAtNormalDensity) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyTheme("Cyberpunk");
  mgr.ApplyClassicYazeTheme();

  const ImGuiStyle& style = ImGui::GetStyle();
  ASSERT_EQ(mgr.GetCurrentTheme().density_preset, DensityPreset::kNormal);
  EXPECT_FLOAT_EQ(style.FramePadding.x, 6.0f);
  EXPECT_FLOAT_EQ(style.FramePadding.y, 3.0f);
  EXPECT_FLOAT_EQ(style.ItemSpacing.x, 6.0f);
  EXPECT_FLOAT_EQ(style.ItemSpacing.y, 4.0f);
  EXPECT_FLOAT_EQ(style.WindowPadding.x, 8.0f);
  EXPECT_FLOAT_EQ(style.WindowPadding.y, 8.0f);
  EXPECT_FLOAT_EQ(style.GrabMinSize, 14.0f);
  EXPECT_FLOAT_EQ(style.FrameBorderSize, 0.0f);
}

// EndPreview restores through ApplyTheme(const Theme&), which repaints from the
// Theme struct. For Classic YAZE that struct cannot reproduce ColorsYaze(), so
// the restore has to route back to ApplyClassicYazeTheme().
TEST_F(ThemeStyleSnapshotTest, EndPreviewRestoresClassicYazeAppearance) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyClassicYazeTheme();
  ASSERT_EQ(mgr.GetCurrentThemeName(), "Classic YAZE");
  const ImVec4* colors = ImGui::GetStyle().Colors;
  const ImVec4 classic_check = colors[ImGuiCol_CheckMark];
  const ImVec4 classic_title = colors[ImGuiCol_TitleBgActive];
  const float classic_grab_rounding = ImGui::GetStyle().GrabRounding;

  mgr.StartPreview("Nord");
  ASSERT_EQ(mgr.GetCurrentThemeName(), "Nord");
  mgr.EndPreview();

  EXPECT_EQ(mgr.GetCurrentThemeName(), "Classic YAZE");
  EXPECT_FLOAT_EQ(colors[ImGuiCol_CheckMark].x, classic_check.x);
  EXPECT_FLOAT_EQ(colors[ImGuiCol_CheckMark].y, classic_check.y);
  EXPECT_FLOAT_EQ(colors[ImGuiCol_CheckMark].z, classic_check.z);
  EXPECT_FLOAT_EQ(colors[ImGuiCol_TitleBgActive].x, classic_title.x);
  EXPECT_FLOAT_EQ(colors[ImGuiCol_TitleBgActive].y, classic_title.y);
  EXPECT_FLOAT_EQ(colors[ImGuiCol_TitleBgActive].z, classic_title.z);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().GrabRounding, classic_grab_rounding);
}

// The Display Density combo builds a copy of the current theme, flips its
// preset and re-applies it. Classic YAZE routes through ApplyClassicYazeTheme,
// which rebuilds from BuildClassicYazeTheme — so the incoming preset has to be
// threaded through, and the sizing has to be re-applied over ColorsYaze()'s
// hardcoded padding.
TEST_F(ThemeStyleSnapshotTest, DensityChangeTakesEffectUnderClassicYaze) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyClassicYazeTheme();
  Theme normal = mgr.GetCurrentTheme();
  normal.ApplyDensityPreset(DensityPreset::kNormal);
  mgr.ReapplyTheme(normal);
  const ImVec2 normal_padding = ImGui::GetStyle().FramePadding;
  const float normal_scrollbar = ImGui::GetStyle().ScrollbarSize;

  Theme compact = mgr.GetCurrentTheme();
  compact.ApplyDensityPreset(DensityPreset::kCompact);
  mgr.ReapplyTheme(compact);

  EXPECT_EQ(mgr.GetCurrentTheme().density_preset, DensityPreset::kCompact);
  EXPECT_LT(ImGui::GetStyle().FramePadding.x, normal_padding.x);
  EXPECT_LT(ImGui::GetStyle().FramePadding.y, normal_padding.y);
  EXPECT_LT(ImGui::GetStyle().ScrollbarSize, normal_scrollbar);
}

// The Classic YAZE restore path must not swallow deliberate edits: the theme
// editor seeds `edit_theme` from the current theme, so while Classic is active
// every live edit still carries the name "Classic YAZE". ApplyTheme paints
// what it is handed; only ReapplyTheme re-routes to ColorsYaze().
TEST_F(ThemeStyleSnapshotTest, ApplyThemeHonorsEditsToClassicYazeStruct) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyClassicYazeTheme();
  Theme edited = mgr.GetCurrentTheme();
  ASSERT_EQ(edited.name, "Classic YAZE");
  edited.button = {0.9f, 0.1f, 0.6f, 1.0f};
  // ApplyTheme lerps from the old colors when the OUTGOING theme has
  // animations on, so pin Classic with animations off first — otherwise the
  // frame after the switch still shows the start color, not the target.
  Theme unanimated_classic = edited;
  unanimated_classic.button = mgr.GetCurrentTheme().button;
  unanimated_classic.enable_animations = false;
  mgr.ApplyTheme(unanimated_classic);
  edited.enable_animations = false;

  mgr.ApplyTheme(edited);

  const ImVec4* colors = ImGui::GetStyle().Colors;
  EXPECT_NEAR(colors[ImGuiCol_Button].x, 0.9f, 0.02f);
  EXPECT_NEAR(colors[ImGuiCol_Button].y, 0.1f, 0.02f);
  EXPECT_NEAR(colors[ImGuiCol_Button].z, 0.6f, 0.02f);

  // ReapplyTheme on the same struct discards the edit and restores Classic's
  // ColorsYaze() green.
  mgr.ReapplyTheme(edited);
  EXPECT_LT(colors[ImGuiCol_Button].x, 0.6f);
  EXPECT_GT(colors[ImGuiCol_Button].y, colors[ImGuiCol_Button].x);
}

// No shipped .theme file declares plot colors, and active_selection/
// hover_highlight derive from selection colors that the file parser also does
// not set. Without ApplySmartDefaults they reach ImGui as opaque black.
TEST_F(ThemeStyleSnapshotTest, FileThemesHydratePlotAndSelectionColors) {
  auto& mgr = ThemeManager::Get();
  auto is_black = [](const Color& c) {
    return c.red == 0.0f && c.green == 0.0f && c.blue == 0.0f;
  };
  for (const auto& name : ShippedFileThemeNames()) {
    const Theme* theme = mgr.GetTheme(name);
    ASSERT_NE(theme, nullptr) << name;
    EXPECT_FALSE(is_black(theme->plot_lines)) << name << " plot_lines";
    EXPECT_FALSE(is_black(theme->plot_histogram)) << name << " plot_histogram";
    EXPECT_FALSE(is_black(theme->active_selection))
        << name << " active_selection";
    EXPECT_FALSE(is_black(theme->hover_highlight))
        << name << " hover_highlight";
    EXPECT_FALSE(is_black(theme->selection_primary))
        << name << " selection_primary";
  }
}

// GenerateThemeFromAccent built colors field by field and never ran the
// semantic-default pass, so accent themes shipped the same black holes.
// Color declares `alpha = 1.0f`, so a field a .theme file never mentions is
// default-constructed to OPAQUE black — byte-identical to one the author set
// to black on purpose. Detecting "unset" by value alone therefore cannot tell
// them apart, and the parser accepts black for text, backgrounds and borders,
// where it is a perfectly ordinary choice on a light or OLED theme.
// ApplySmartDefaults now honours the keys the file actually declared.
TEST_F(ThemeStyleSnapshotTest, DeclaredBlackSurvivesSmartDefaults) {
  const auto path = TempThemePath("declared_black");
  {
    std::ofstream out(path);
    out << "name=Yaze Declared Black Test\n"
        << "[colors]\n"
        << "primary=120,90,200,255\n"
        << "accent=200,160,60,255\n"
        << "background=255,255,255,255\n"
        // Every one of these is a field ApplySmartDefaults would otherwise
        // overwrite, and every one is a defensible choice on a light theme.
        << "text_primary=0,0,0,255\n"
        << "text_secondary=0,0,0,255\n"
        << "border=0,0,0,255\n"
        << "plot_lines=0,0,0,255\n"
        << "active_selection=0,0,0,255\n"
        << "text_link=0,0,0,255\n";
  }
  auto& mgr = ThemeManager::Get();
  const auto status = mgr.LoadThemeFromFile(path.string());
  std::error_code ec;
  std::filesystem::remove(path, ec);
  ASSERT_TRUE(status.ok()) << status.message();

  const Theme* parsed = mgr.GetTheme("Yaze Declared Black Test");
  ASSERT_NE(parsed, nullptr);
  auto expect_black = [](const Color& c, const char* field) {
    EXPECT_FLOAT_EQ(c.red, 0.0f) << field << " was overwritten";
    EXPECT_FLOAT_EQ(c.green, 0.0f) << field << " was overwritten";
    EXPECT_FLOAT_EQ(c.blue, 0.0f) << field << " was overwritten";
  };
  expect_black(parsed->text_primary, "text_primary");
  expect_black(parsed->text_secondary, "text_secondary");
  expect_black(parsed->border, "border");
  expect_black(parsed->plot_lines, "plot_lines");
  expect_black(parsed->active_selection, "active_selection");
  expect_black(parsed->text_link, "text_link");

  // ...while a field the file never mentioned is still hydrated, so the
  // guard narrows the rule rather than disabling it.
  EXPECT_FALSE(parsed->plot_histogram.red == 0.0f &&
               parsed->plot_histogram.green == 0.0f &&
               parsed->plot_histogram.blue == 0.0f)
      << "an undeclared field should still get a default";
}

// Light presets declared orange/green status colors and light-gray hint text
// that read at 2.0-2.6:1 on white. The smart-default pass lifts them to 3:1
// by darkening, keeps their hue, and leaves colors that already pass alone.
TEST_F(ThemeStyleSnapshotTest, SmartDefaultsLiftFaintTextOnLightThemes) {
  const auto path = TempThemePath("faint_text");
  {
    std::ofstream out(path);
    out << "name=Yaze Faint Text Test\n"
        << "[colors]\n"
        << "primary=0,122,255,255\n"
        << "accent=0,122,255,255\n"
        << "background=255,255,255,255\n"
        << "window_bg=255,255,255,255\n"
        << "text_primary=28,28,30,255\n"
        << "text_disabled=170,170,170,255\n"
        << "warning=255,149,0,255\n"
        << "success=52,199,89,255\n"
        << "error=200,30,30,255\n";
  }
  auto& mgr = ThemeManager::Get();
  const auto status = mgr.LoadThemeFromFile(path.string());
  std::error_code ec;
  std::filesystem::remove(path, ec);
  ASSERT_TRUE(status.ok()) << status.message();

  const Theme* parsed = mgr.GetTheme("Yaze Faint Text Test");
  ASSERT_NE(parsed, nullptr);
  const ImVec4 white(1.0f, 1.0f, 1.0f, 1.0f);
  for (const auto& [key, color] :
       std::initializer_list<std::pair<const char*, const Color*>>{
           {"text_disabled", &parsed->text_disabled},
           {"warning", &parsed->warning},
           {"success", &parsed->success}}) {
    EXPECT_GE(ContrastRatio(ConvertColorToImVec4(*color), white), 2.99f)
        << key << " was not lifted";
  }
  // Darkened, not recolored: orange stays red > green > blue.
  EXPECT_GT(parsed->warning.red, parsed->warning.green);
  EXPECT_GT(parsed->warning.green, parsed->warning.blue);
  EXPECT_LT(parsed->warning.red, 1.0f);
  // Already readable (about 5.7:1), so untouched.
  ExpectRgbNear(parsed->error, 200, 30, 30);
}

TEST_F(ThemeStyleSnapshotTest, GeneratedAccentThemeHydratesSemanticColors) {
  auto& mgr = ThemeManager::Get();
  const Color accent{120.0f / 255.0f, 90.0f / 255.0f, 200.0f / 255.0f, 1.0f};
  const Theme theme = mgr.GenerateThemeFromAccent(accent, true);
  auto not_black = [](const Color& c, const char* field) {
    EXPECT_FALSE(c.red == 0.0f && c.green == 0.0f && c.blue == 0.0f)
        << field << " is black";
  };
  not_black(theme.plot_lines, "plot_lines");
  not_black(theme.plot_histogram, "plot_histogram");
  not_black(theme.active_selection, "active_selection");
  not_black(theme.hover_highlight, "hover_highlight");
  not_black(theme.selection_primary, "selection_primary");
}

// The [style] parser called std::stof unguarded: one bad value in a
// hand-edited or third-party .theme file threw std::invalid_argument out of
// the loader, and themes load from the ThemeManager singleton's constructor
// where that ends the process. Malform EVERY numeric key rather than one:
// guarding six of seven keys looks identical to guarding all of them if the
// test only ever feeds a bad value to the first.
TEST_F(ThemeStyleSnapshotTest,
       MalformedStyleValueKeepsDefaultInsteadOfThrowing) {
  const char* kNumericStyleKeys[] = {"window_rounding",    "frame_rounding",
                                     "scrollbar_rounding", "grab_rounding",
                                     "tab_rounding",       "window_border_size",
                                     "frame_border_size",  "animation_speed"};

  for (const char* bad_key : kNumericStyleKeys) {
    const std::string theme_name =
        std::string("Yaze Malformed ") + bad_key + " Test";
    const auto path = TempThemePath("malformed_style");
    {
      std::ofstream out(path);
      out << "name=" << theme_name << "\n"
          << "[colors]\n"
          << "primary=10,20,30,255\n"
          << "[style]\n";
      // Every numeric key present and valid except the one under test, so a
      // failure names exactly which key is unguarded.
      for (const char* key : kNumericStyleKeys) {
        out << key << "=" << (key == bad_key ? "not-a-number" : "4.0") << "\n";
      }
    }
    auto& mgr = ThemeManager::Get();
    const auto status = mgr.LoadThemeFromFile(path.string());
    std::error_code ec;
    std::filesystem::remove(path, ec);
    ASSERT_TRUE(status.ok()) << bad_key << ": " << status.message();

    const Theme* parsed = mgr.GetTheme(theme_name);
    ASSERT_NE(parsed, nullptr) << bad_key;
    // The other keys still parsed, and the bad one kept its default rather
    // than aborting the whole load.
    EXPECT_FLOAT_EQ(parsed->frame_rounding,
                    std::string(bad_key) == "frame_rounding"
                        ? Theme{}.frame_rounding
                        : 4.0f)
        << bad_key;
    if (std::string(bad_key) == "animation_speed") {
      EXPECT_FLOAT_EQ(parsed->animation_speed, Theme{}.animation_speed);
    }
    if (std::string(bad_key) == "window_rounding") {
      EXPECT_FLOAT_EQ(parsed->window_rounding, Theme{}.window_rounding);
    }
  }
}

// GetCurrentThemeFilePath normalises a display name into a filename with
// std::isalnum. That function takes an int which must be representable as
// unsigned char or EOF, and plain `char` is signed here — so every
// continuation byte of a non-ASCII name arrives negative and the call is
// undefined behaviour. No shipped theme had a non-ASCII name when the code
// was written; "Rosé Pine" is the first one queued to land.
TEST_F(ThemeStyleSnapshotTest, NonAsciiThemeNameNormalizesToASafeFilename) {
  auto& mgr = ThemeManager::Get();
  Theme theme = *mgr.GetTheme("YAZE Tre");
  theme.name = "Unicode Filename Test Rosé";

  const auto path = TempThemePath("non_ascii_name");
  ASSERT_TRUE(mgr.SaveThemeToFile(theme, path.string()).ok());
  const auto status = mgr.LoadThemeFromFile(path.string());
  std::error_code ec;
  std::filesystem::remove(path, ec);
  ASSERT_TRUE(status.ok()) << status.message();

  // Applying by value makes this the current theme, which is what the
  // filename synthesis reads.
  mgr.ApplyTheme(theme);
  ASSERT_EQ(mgr.GetCurrentThemeName(), "Unicode Filename Test Rosé");

  // The recorded path wins; clear the association so the synthesis path that
  // owns the isalnum call is the one under test.
  const std::string synthesized = mgr.GetCurrentThemeFilePath();
  EXPECT_FALSE(synthesized.empty());
  // Every byte of the produced filename must be one the normaliser allows:
  // alphanumeric, '.', '_', or a path separator. A negative byte surviving
  // into the result means the isalnum guard did not classify it.
  const auto slash = synthesized.find_last_of("/\\");
  const std::string leaf =
      slash == std::string::npos ? synthesized : synthesized.substr(slash + 1);
  for (const char c : leaf) {
    const auto byte = static_cast<unsigned char>(c);
    EXPECT_TRUE(std::isalnum(byte) || c == '.' || c == '_')
        << "unnormalized byte 0x" << std::hex << static_cast<int>(byte)
        << " in " << leaf;
  }
}

TEST_F(ThemeStyleSnapshotTest, SerializedThemeKeepsEveryParsedStyleKey) {
  auto& mgr = ThemeManager::Get();
  Theme theme = *mgr.GetTheme("YAZE Tre");
  theme.name = "Yaze Style Roundtrip Test";
  // Every numeric key ParseThemeFile's [style] branch recognises, each with a
  // distinct value. The test's name promises the invariant "the serializer
  // writes everything the parser reads" — pinning only the keys one commit
  // happened to add would let the next omission through exactly as
  // animation_speed's did.
  theme.window_rounding = 1.5f;
  theme.frame_rounding = 2.5f;
  theme.scrollbar_rounding = 3.5f;
  theme.grab_rounding = 7.0f;
  theme.tab_rounding = 4.5f;
  theme.window_border_size = 2.0f;
  theme.frame_border_size = 3.0f;
  theme.animation_speed = 1.75f;
  theme.enable_animations = false;
  theme.enable_glow_effects = true;

  const auto path = TempThemePath("style_roundtrip");
  ASSERT_TRUE(mgr.SaveThemeToFile(theme, path.string()).ok());
  const auto status = mgr.LoadThemeFromFile(path.string());
  std::error_code ec;
  std::filesystem::remove(path, ec);
  ASSERT_TRUE(status.ok()) << status.message();

  const Theme* parsed = mgr.GetTheme(theme.name);
  ASSERT_NE(parsed, nullptr);
  EXPECT_FLOAT_EQ(parsed->window_rounding, 1.5f);
  EXPECT_FLOAT_EQ(parsed->frame_rounding, 2.5f);
  EXPECT_FLOAT_EQ(parsed->scrollbar_rounding, 3.5f);
  EXPECT_FLOAT_EQ(parsed->grab_rounding, 7.0f);
  EXPECT_FLOAT_EQ(parsed->tab_rounding, 4.5f);
  EXPECT_FLOAT_EQ(parsed->window_border_size, 2.0f);
  EXPECT_FLOAT_EQ(parsed->frame_border_size, 3.0f);
  EXPECT_FLOAT_EQ(parsed->animation_speed, 1.75f);
  EXPECT_FALSE(parsed->enable_animations);
  EXPECT_TRUE(parsed->enable_glow_effects);
}

TEST_F(ThemeStyleSnapshotTest, SemanticHelpersReturnThemeTokens) {
  // The ui_helpers::GetSuccessColor/GetErrorColor/etc. functions are what
  // Phase 5.2 migrated callers use. Assert they return exactly what the
  // theme struct holds — not some parallel hardcoded palette.
  ThemeManager::Get().ApplyClassicYazeTheme();
  const auto& theme = ThemeManager::Get().GetCurrentTheme();

  auto ExpectEqual = [](const ImVec4& lhs, const Color& rhs) {
    constexpr float kEps = 1e-6f;
    EXPECT_NEAR(lhs.x, rhs.red, kEps);
    EXPECT_NEAR(lhs.y, rhs.green, kEps);
    EXPECT_NEAR(lhs.z, rhs.blue, kEps);
    EXPECT_NEAR(lhs.w, rhs.alpha, kEps);
  };

  ExpectEqual(GetSuccessColor(), theme.success);
  ExpectEqual(GetWarningColor(), theme.warning);
  ExpectEqual(GetErrorColor(), theme.error);
  ExpectEqual(GetInfoColor(), theme.info);
}

TEST_F(ThemeStyleSnapshotTest, FileThemesHydrateEnhancedSemanticDefaults) {
  auto& mgr = ThemeManager::Get();

  auto expect_hydrated = [](const Theme& theme, const char* name) {
    auto not_missing = [name](const Color& c, const char* field) {
      const bool all_zero =
          c.red == 0.0f && c.green == 0.0f && c.blue == 0.0f && c.alpha == 0.0f;
      const bool opaque_black =
          c.red == 0.0f && c.green == 0.0f && c.blue == 0.0f && c.alpha == 1.0f;
      EXPECT_FALSE(all_zero) << name << " missing " << field;
      EXPECT_FALSE(opaque_black)
          << name << " defaulted " << field << " to opaque black";
    };

    not_missing(theme.text_highlight, "text_highlight");
    not_missing(theme.link_hover, "link_hover");
    not_missing(theme.code_background, "code_background");
    not_missing(theme.success_light, "success_light");
    not_missing(theme.warning_light, "warning_light");
    not_missing(theme.error_light, "error_light");
    not_missing(theme.info_light, "info_light");
    not_missing(theme.active_selection, "active_selection");
    not_missing(theme.hover_highlight, "hover_highlight");
    not_missing(theme.focus_border, "focus_border");
    not_missing(theme.disabled_overlay, "disabled_overlay");
    not_missing(theme.editor_background, "editor_background");
    not_missing(theme.editor_grid, "editor_grid");
    not_missing(theme.selection_primary, "selection_primary");
    not_missing(theme.selection_secondary, "selection_secondary");
    not_missing(theme.dungeon.object_door, "dungeon.object_door");
    not_missing(theme.agent.panel_bg, "agent.panel_bg");
    not_missing(theme.agent.code_background, "agent.code_background");
    EXPECT_GT(theme.agent.panel_border.alpha, 0.0f)
        << name << " panel border is invisible";
    constexpr float kMaxQuietBorderAlpha = 115.0f / 255.0f + 1e-5f;
    EXPECT_LE(theme.agent.panel_border.alpha, kMaxQuietBorderAlpha)
        << name << " panel border competes with active controls";
  };

  for (const auto& theme_name : ShippedFileThemeNames()) {
    mgr.ApplyTheme(theme_name);
    SCOPED_TRACE(theme_name);
    expect_hydrated(mgr.GetCurrentTheme(), theme_name.c_str());
  }
}

TEST_F(ThemeStyleSnapshotTest, ForestPairUsesQuietChrome) {
  auto& mgr = ThemeManager::Get();

  const Theme* forest = mgr.GetTheme("Forest");
  ASSERT_NE(forest, nullptr);
  ExpectRgbNear(forest->background, 13, 18, 15);
  ExpectRgbNear(forest->surface, 21, 27, 23);
  ExpectRgbNear(forest->button, 37, 49, 41);
  ExpectRgbNear(forest->border, 74, 91, 79, 115);
  EXPECT_LT(forest->button.green, forest->primary.green);

  const Theme* forest_light = mgr.GetTheme("Forest Light");
  ASSERT_NE(forest_light, nullptr);
  ExpectRgbNear(forest_light->button, 232, 226, 211);
  ExpectRgbNear(forest_light->border, 72, 102, 80, 110);
  EXPECT_LT(forest_light->border.alpha, 0.5f);
}

TEST_F(ThemeStyleSnapshotTest, AdditionalThemePackFilesParseAndApply) {
  struct ThemeExpectation {
    const char* filename;
    const char* name;
    int primary_red;
    int primary_green;
    int primary_blue;
    int background_red;
    int background_green;
    int background_blue;
  };

  constexpr ThemeExpectation kThemes[] = {
      {"blood_moon.theme", "Blood Moon", 230, 57, 70, 23, 19, 23},
      {"catppuccin_mocha.theme", "Catppuccin Mocha", 203, 166, 247, 30, 30, 46},
      {"dracula.theme", "Dracula", 189, 147, 249, 40, 42, 54},
      {"rose_pine.theme", "Rosé Pine", 235, 188, 186, 25, 23, 36},
      {"temple_of_time.theme", "Temple of Time", 230, 195, 67, 20, 25, 35},
  };

  auto& mgr = ThemeManager::Get();

  for (const auto& expected : kThemes) {
    SCOPED_TRACE(expected.filename);
    // Reach the theme the way the application does, through ThemeManager's
    // own discovery, rather than walking up from __FILE__ to find the source
    // tree. Locating the asset by source path baked the build machine's
    // absolute path into the test binary and made the test fail (not skip)
    // anywhere the sources were absent. ShippedFileThemeNames below names
    // these five, so discovery is already the contract being relied on.
    const Theme* discovered = mgr.GetTheme(expected.name);
    ASSERT_NE(discovered, nullptr)
        << "theme not discovered: " << expected.filename;

    mgr.ApplyTheme(expected.name);
    ASSERT_EQ(mgr.GetCurrentThemeName(), expected.name);
    const auto& theme = mgr.GetCurrentTheme();
    EXPECT_EQ(theme.name, expected.name);
    ExpectRgbNear(theme.primary, expected.primary_red, expected.primary_green,
                  expected.primary_blue);
    ExpectRgbNear(theme.background, expected.background_red,
                  expected.background_green, expected.background_blue);
  }
}

TEST_F(ThemeStyleSnapshotTest,
       ParseThemeFileLoadsEnhancedSemanticAndEditorFields) {
  auto& mgr = ThemeManager::Get();
  Theme theme = *mgr.GetTheme("YAZE Tre");
  theme.name = "YAZE Tre Roundtrip Test";

  theme.text_highlight = {0.11f, 0.22f, 0.33f, 0.44f};
  theme.link_hover = {0.21f, 0.32f, 0.43f, 1.0f};
  theme.code_background = {0.07f, 0.08f, 0.09f, 1.0f};
  theme.success_light = {0.31f, 0.72f, 0.43f, 1.0f};
  theme.active_selection = {0.91f, 0.61f, 0.21f, 0.51f};
  theme.focus_border = {0.17f, 0.47f, 0.77f, 1.0f};
  theme.editor_background = {0.09f, 0.14f, 0.19f, 1.0f};
  theme.editor_grid = {0.23f, 0.28f, 0.33f, 0.39f};
  theme.editor_cursor = {0.95f, 0.9f, 0.85f, 1.0f};
  theme.editor_selection = {0.24f, 0.44f, 0.64f, 0.34f};

  const auto temp_path =
      ::yaze::test::UniqueTempPath("yaze_theme_roundtrip", ".theme");
  ASSERT_TRUE(mgr.SaveThemeToFile(theme, temp_path.string()).ok());
  ASSERT_TRUE(mgr.LoadThemeFromFile(temp_path.string()).ok());
  const Theme* parsed = mgr.GetTheme(theme.name);
  ASSERT_NE(parsed, nullptr);

  auto expect_same = [](const Color& lhs, const Color& rhs) {
    constexpr float kEps = 1.0f / 255.0f + 1e-5f;
    EXPECT_NEAR(lhs.red, rhs.red, kEps);
    EXPECT_NEAR(lhs.green, rhs.green, kEps);
    EXPECT_NEAR(lhs.blue, rhs.blue, kEps);
    EXPECT_NEAR(lhs.alpha, rhs.alpha, kEps);
  };

  expect_same(parsed->text_highlight, theme.text_highlight);
  expect_same(parsed->link_hover, theme.link_hover);
  expect_same(parsed->code_background, theme.code_background);
  expect_same(parsed->success_light, theme.success_light);
  expect_same(parsed->active_selection, theme.active_selection);
  expect_same(parsed->focus_border, theme.focus_border);
  expect_same(parsed->editor_background, theme.editor_background);
  expect_same(parsed->editor_grid, theme.editor_grid);
  expect_same(parsed->editor_cursor, theme.editor_cursor);
  expect_same(parsed->editor_selection, theme.editor_selection);

  std::error_code ec;
  std::filesystem::remove(temp_path, ec);
}

// Overworld entity marker tokens. They used to fall back to the status
// colors (exit=error red, sprite=info blue, item=warning gold,
// entrance=success green); they are their own fixed defaults now, per
// docs/public/developer/architecture.md section 3.4.
bool SameRgba(const Color& a, const Color& b) {
  auto byte = [](float v) {
    return static_cast<int>(v * 255.0f + 0.5f);
  };
  return byte(a.red) == byte(b.red) && byte(a.green) == byte(b.green) &&
         byte(a.blue) == byte(b.blue) && byte(a.alpha) == byte(b.alpha);
}

void ExpectDefaultEntityMarkers(const Theme& theme, const std::string& name) {
  const Color markers[] = {theme.entrance_color, theme.exit_color,
                           theme.item_color, theme.sprite_color};
  for (int i = 0; i < 4; ++i) {
    for (int j = i + 1; j < 4; ++j) {
      EXPECT_FALSE(SameRgba(markers[i], markers[j]))
          << name << ": marker tokens " << i << " and " << j << " match";
    }
  }
  EXPECT_TRUE(SameRgba(theme.entrance_color, EntityMarkerDefaults::Entrance()))
      << name << " entrance_color";
  EXPECT_TRUE(SameRgba(theme.hole_color, EntityMarkerDefaults::Hole()))
      << name << " hole_color";
  EXPECT_TRUE(SameRgba(theme.exit_color, EntityMarkerDefaults::Exit()))
      << name << " exit_color";
  EXPECT_TRUE(SameRgba(theme.item_color, EntityMarkerDefaults::Item()))
      << name << " item_color";
  EXPECT_TRUE(SameRgba(theme.sprite_color, EntityMarkerDefaults::Sprite()))
      << name << " sprite_color";
}

TEST_F(ThemeStyleSnapshotTest, ClassicYazeHasDedicatedEntityMarkerColors) {
  ThemeManager::Get().ApplyClassicYazeTheme();
  const auto& theme = ThemeManager::Get().GetCurrentTheme();
  ExpectDefaultEntityMarkers(theme, "Classic YAZE");
  // The regression: markers were the status colors.
  EXPECT_FALSE(SameRgba(theme.exit_color, theme.error));
  EXPECT_FALSE(SameRgba(theme.sprite_color, theme.info));
  EXPECT_FALSE(SameRgba(theme.item_color, theme.warning));
  EXPECT_FALSE(SameRgba(theme.entrance_color, theme.success));
}

TEST_F(ThemeStyleSnapshotTest, EveryThemeHasDedicatedEntityMarkerColors) {
  auto& mgr = ThemeManager::Get();
  for (const auto& name : ShippedFileThemeNames()) {
    const Theme* theme = mgr.GetTheme(name);
    ASSERT_NE(theme, nullptr) << name;
    ExpectDefaultEntityMarkers(*theme, name);
  }
  const Color accent{120.0f / 255.0f, 90.0f / 255.0f, 200.0f / 255.0f, 1.0f};
  ExpectDefaultEntityMarkers(mgr.GenerateThemeFromAccent(accent, true),
                             "accent (dark)");
  ExpectDefaultEntityMarkers(mgr.GenerateThemeFromAccent(accent, false),
                             "accent (light)");
}

TEST_F(ThemeStyleSnapshotTest, EntityMarkerColorsRoundTripThroughThemeFile) {
  namespace fs = std::filesystem;
  auto& mgr = ThemeManager::Get();
  const auto* base = mgr.GetTheme("YAZE Tre");
  ASSERT_NE(base, nullptr);
  Theme custom = *base;
  custom.name = "Yaze Entity Marker Round Trip";
  custom.entrance_color = Color{10 / 255.0f, 20 / 255.0f, 30 / 255.0f, 1.0f};
  custom.hole_color = Color{40 / 255.0f, 50 / 255.0f, 60 / 255.0f, 1.0f};
  custom.exit_color = Color{70 / 255.0f, 80 / 255.0f, 90 / 255.0f, 1.0f};
  custom.item_color = Color{100 / 255.0f, 110 / 255.0f, 120 / 255.0f, 1.0f};
  custom.sprite_color =
      Color{130 / 255.0f, 140 / 255.0f, 150 / 255.0f, 200 / 255.0f};
  custom.transport_color =
      Color{160 / 255.0f, 170 / 255.0f, 180 / 255.0f, 1.0f};
  custom.music_zone_color =
      Color{190 / 255.0f, 200 / 255.0f, 210 / 255.0f, 1.0f};

  const fs::path path =
      ::yaze::test::UniqueTempPath("yaze_entity_marker_roundtrip", ".theme");
  ASSERT_TRUE(mgr.SaveThemeToFile(custom, path.string()).ok());
  const auto load_status = mgr.LoadThemeFromFile(path.string());
  std::error_code ec;
  fs::remove(path, ec);
  ASSERT_TRUE(load_status.ok()) << load_status.message();

  const Theme* loaded = mgr.GetTheme("Yaze Entity Marker Round Trip");
  ASSERT_NE(loaded, nullptr);
  ExpectRgbNear(loaded->entrance_color, 10, 20, 30);
  ExpectRgbNear(loaded->hole_color, 40, 50, 60);
  ExpectRgbNear(loaded->exit_color, 70, 80, 90);
  ExpectRgbNear(loaded->item_color, 100, 110, 120);
  ExpectRgbNear(loaded->sprite_color, 130, 140, 150, 200);
  ExpectRgbNear(loaded->transport_color, 160, 170, 180);
  ExpectRgbNear(loaded->music_zone_color, 190, 200, 210);
}

TEST_F(ThemeStyleSnapshotTest, MissingEntityMarkerKeysFallBackToDefaults) {
  // A file that declares only exit_color keeps it; the other markers get
  // the defaults, not the file's status colors.
  const auto path = TempThemePath("entity_marker_partial");
  {
    std::ofstream out(path);
    out << "name=Yaze Entity Marker Partial\n"
        << "[colors]\n"
        << "primary=120,90,200,255\n"
        << "error=250,0,0,255\n"
        << "info=0,0,250,255\n"
        << "exit_color=1,2,3,255\n";
  }
  auto& mgr = ThemeManager::Get();
  const auto status = mgr.LoadThemeFromFile(path.string());
  std::error_code ec;
  std::filesystem::remove(path, ec);
  ASSERT_TRUE(status.ok()) << status.message();

  const Theme* parsed = mgr.GetTheme("Yaze Entity Marker Partial");
  ASSERT_NE(parsed, nullptr);
  ExpectRgbNear(parsed->exit_color, 1, 2, 3);
  EXPECT_TRUE(
      SameRgba(parsed->entrance_color, EntityMarkerDefaults::Entrance()));
  EXPECT_TRUE(SameRgba(parsed->item_color, EntityMarkerDefaults::Item()));
  EXPECT_TRUE(SameRgba(parsed->sprite_color, EntityMarkerDefaults::Sprite()));
}

TEST_F(ThemeStyleSnapshotTest, ThemeJsonExportIncludesEntityMarkerColors) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyClassicYazeTheme();
  const auto json = nlohmann::json::parse(mgr.ExportCurrentThemeJson());
  const auto& colors = json.at("colors");
  EXPECT_EQ(colors.at("entrance_color"), "#FFCC00");
  EXPECT_EQ(colors.at("hole_color"), "#FF9600");
  EXPECT_EQ(colors.at("exit_color"), "#96EBFF");
  EXPECT_EQ(colors.at("item_color"), "#EB2D2D");
  EXPECT_EQ(colors.at("sprite_color"), "#EB3CEB");
  EXPECT_TRUE(colors.contains("transport_color"));
  EXPECT_TRUE(colors.contains("music_zone_color"));
}

TEST_F(ThemeStyleSnapshotTest, AuthoredBorderMetricsReachImGui) {
  Theme borderless;
  borderless.window_border_size = 0.0f;
  borderless.frame_border_size = 0.0f;
  borderless.window_rounding = 0.0f;
  borderless.frame_rounding = 0.0f;
  borderless.ApplyToImGui();

  const ImGuiStyle& cleared = ImGui::GetStyle();
  EXPECT_FLOAT_EQ(cleared.WindowBorderSize, 0.0f);
  EXPECT_FLOAT_EQ(cleared.ChildBorderSize, 0.0f);
  EXPECT_FLOAT_EQ(cleared.PopupBorderSize, 0.0f);
  EXPECT_FLOAT_EQ(cleared.FrameBorderSize, 0.0f);
  EXPECT_FLOAT_EQ(cleared.TabBorderSize, 0.0f);
  EXPECT_FLOAT_EQ(cleared.ChildRounding, 0.0f);
  EXPECT_FLOAT_EQ(cleared.PopupRounding, 0.0f);

  auto& mgr = ThemeManager::Get();
  mgr.ApplyTheme("Solarized Dark");
  ASSERT_EQ(mgr.GetCurrentThemeName(), "Solarized Dark");
  const Theme& solarized = mgr.GetCurrentTheme();
  EXPECT_FLOAT_EQ(solarized.window_border_size, 0.0f);
  EXPECT_FLOAT_EQ(solarized.frame_border_size, 0.0f);
  const ImGuiStyle& solarized_style = ImGui::GetStyle();
  EXPECT_FLOAT_EQ(solarized_style.WindowBorderSize,
                  solarized.window_border_size);
  EXPECT_FLOAT_EQ(solarized_style.FrameBorderSize, solarized.frame_border_size);
  EXPECT_FLOAT_EQ(solarized_style.ChildBorderSize, solarized.frame_border_size);
  EXPECT_FLOAT_EQ(solarized_style.ChildRounding,
                  solarized.window_rounding * 0.5f);

  mgr.ApplyTheme("Pure Black");
  ASSERT_EQ(mgr.GetCurrentThemeName(), "Pure Black");
  EXPECT_FLOAT_EQ(mgr.GetCurrentTheme().window_border_size, 1.0f);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().WindowBorderSize, 1.0f);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FrameBorderSize, 1.0f);
}

TEST_F(ThemeStyleSnapshotTest,
       InitializeBuiltInThemesMidFrameDoesNotMutateImGuiStyle) {
  auto& mgr = ThemeManager::Get();
  mgr.ApplyTheme(kStudioLightThemeName);
  ImGuiStyle& style = ImGui::GetStyle();
  const ImVec4 sentinel_bg(0.11f, 0.22f, 0.33f, 0.44f);
  style.Colors[ImGuiCol_WindowBg] = sentinel_bg;
  style.WindowRounding = 17.0f;

  ImGui::GetIO().IniFilename = nullptr;
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGui::NewFrame();
  ASSERT_TRUE(imgui_context_->WithinFrameScope);

  mgr.InitializeBuiltInThemes();

  EXPECT_EQ(mgr.GetCurrentThemeName(), kStudioLightThemeName);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().WindowRounding, 17.0f);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().Colors[ImGuiCol_WindowBg].x, sentinel_bg.x);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().Colors[ImGuiCol_WindowBg].y, sentinel_bg.y);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().Colors[ImGuiCol_WindowBg].z, sentinel_bg.z);
  EXPECT_FLOAT_EQ(ImGui::GetStyle().Colors[ImGuiCol_WindowBg].w, sentinel_bg.w);

  ImGui::EndFrame();
}

TEST_F(ThemeStyleSnapshotTest, PureBlackAccentPreservesSurfacesAndResets) {
  auto& manager = ThemeManager::Get();
  const auto* shipped = manager.GetTheme(kPureBlackThemeName);
  ASSERT_NE(shipped, nullptr);
  const Theme base = *shipped;
  ASSERT_TRUE(manager.LoadTheme(kPureBlackThemeName).ok());
  Theme compact = manager.GetCurrentTheme();
  compact.ApplyDensityPreset(DensityPreset::kCompact);
  manager.ReapplyTheme(compact);
  manager.SetPureBlackAccentRgb(0x57C49A);
  const auto& theme = manager.GetCurrentTheme();
  EXPECT_EQ(manager.GetCurrentThemeName(), kPureBlackThemeName);
  EXPECT_EQ(theme.density_preset, DensityPreset::kCompact);
  EXPECT_EQ(ColorToHexString(theme.window_bg),
            ColorToHexString(base.window_bg));
  EXPECT_EQ(ColorToHexString(theme.text_primary),
            ColorToHexString(base.text_primary));
  EXPECT_EQ(ColorToHexString(theme.error), ColorToHexString(base.error));
  EXPECT_EQ(ColorToHexString(theme.entrance_color),
            ColorToHexString(base.entrance_color));
  ExpectRgbNear(theme.text_link, 0x57, 0xC4, 0x9A);
  EXPECT_LT(theme.button_active.green, theme.text_link.green);
  EXPECT_EQ(ImGui::GetStyleColorVec4(ImGuiCol_NavCursor).y,
            theme.nav_cursor.green);

  manager.ApplyTheme(kCharcoalThemeName);
  EXPECT_EQ(manager.GetPureBlackAccentRgb(), 0x57C49A);
  ASSERT_TRUE(manager.LoadTheme(kPureBlackThemeName).ok());
  ExpectRgbNear(manager.GetCurrentTheme().text_link, 0x57, 0xC4, 0x9A);
  manager.SetPureBlackAccentRgb(0x000000);
  EXPECT_GT(manager.GetCurrentTheme().nav_cursor.red, 0.5f);
  manager.SetPureBlackAccentRgb(-1);
  EXPECT_FALSE(manager.GetPureBlackAccentColor().has_value());
  EXPECT_EQ(ColorToHexString(manager.GetCurrentTheme().accent),
            ColorToHexString(base.accent));
  manager.ApplyClassicYazeTheme(DensityPreset::kNormal);
}

TEST_F(ThemeStyleSnapshotTest, EntityHelperColorsTrackActiveTheme) {
  auto expect_matches_color = [](const ImVec4& actual, const Color& expected) {
    const ImVec4 converted = ConvertColorToImVec4(expected);
    EXPECT_FLOAT_EQ(actual.x, converted.x);
    EXPECT_FLOAT_EQ(actual.y, converted.y);
    EXPECT_FLOAT_EQ(actual.z, converted.z);
    EXPECT_FLOAT_EQ(actual.w, converted.w);
  };

  auto& mgr = ThemeManager::Get();
  mgr.ApplyClassicYazeTheme();
  const Theme& classic = mgr.GetCurrentTheme();
  const ImVec4 classic_entrance = GetEntranceColor();
  const ImVec4 classic_exit = GetExitColor();
  const ImVec4 classic_item = GetItemColor();
  const ImVec4 classic_sprite = GetSpriteColor();
  const ImVec4 classic_locked = GetLockedColor();

  expect_matches_color(classic_entrance, classic.entrance_color);
  expect_matches_color(classic_exit, classic.exit_color);
  expect_matches_color(classic_item, classic.item_color);
  expect_matches_color(classic_sprite, classic.sprite_color);
  expect_matches_color(classic_locked, classic.warning);

  Theme custom = classic;
  custom.name = "Entity Helper Theme Test";
  custom.entrance_color = Color{0.10f, 0.20f, 0.30f, 1.0f};
  custom.exit_color = Color{0.40f, 0.50f, 0.60f, 1.0f};
  custom.item_color = Color{0.70f, 0.80f, 0.90f, 1.0f};
  custom.sprite_color = Color{0.25f, 0.75f, 0.50f, 0.85f};
  custom.warning = Color{0.35f, 0.15f, 0.95f, 1.0f};
  mgr.ApplyTheme(custom);

  const ImVec4 custom_entrance = GetEntranceColor();
  const ImVec4 custom_exit = GetExitColor();
  const ImVec4 custom_item = GetItemColor();
  const ImVec4 custom_sprite = GetSpriteColor();
  const ImVec4 custom_locked = GetLockedColor();

  expect_matches_color(custom_entrance, custom.entrance_color);
  expect_matches_color(custom_exit, custom.exit_color);
  expect_matches_color(custom_item, custom.item_color);
  expect_matches_color(custom_sprite, custom.sprite_color);
  expect_matches_color(custom_locked, custom.warning);

  EXPECT_NE(custom_entrance.x, classic_entrance.x);
  EXPECT_NE(custom_exit.x, classic_exit.x);
  EXPECT_NE(custom_item.x, classic_item.x);
  EXPECT_NE(custom_sprite.x, classic_sprite.x);
  EXPECT_NE(custom_locked.x, classic_locked.x);

  mgr.ApplyClassicYazeTheme();
}

#if GTEST_HAS_DEATH_TEST
// The editor creates its ImGui context before its first ThemeManager::Get().
// Constructing the singleton then applies the default theme, and that apply
// must not call Get() again: re-entering the function-local static aborts
// (2026-11-24 startup crash). The "threadsafe" style re-runs this test in a
// fresh process, so the singleton is built there for the first time with a
// context already current, as in the app.
TEST(ThemeManagerStartupTest, FirstGetWithImGuiContextDoesNotReenter) {
  const std::string saved_style = GTEST_FLAG_GET(death_test_style);
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_EXIT(
      {
        ImGui::CreateContext();
        ThemeManager::Get();
        std::_Exit(0);
      },
      ::testing::ExitedWithCode(0), "");
  GTEST_FLAG_SET(death_test_style, saved_style);
}
#endif

TEST_F(ThemeStyleSnapshotTest,
       FontScaleMainCoherentlyScalesStyleAcrossScaleMatrix) {
  auto& mgr = ThemeManager::Get();
  mgr.SetInterfaceScale(1.0f);
  ImGui::GetStyle().FontScaleMain = 1.0f;
  mgr.ApplyTheme(kCharcoalThemeName);

  const ImVec2 base_frame_pad = ImGui::GetStyle().FramePadding;
  const ImVec2 base_item_spacing = ImGui::GetStyle().ItemSpacing;
  const float base_grab_min = ImGui::GetStyle().GrabMinSize;
  const float base_scrollbar = ImGui::GetStyle().ScrollbarSize;

  constexpr float kScales[] = {0.9f, 1.0f, 1.25f, 1.5f};
  float prev_frame_pad_x = 0.0f;
  for (float scale : kScales) {
    ImGui::GetStyle().FontScaleMain = scale;
    mgr.UpdateTransition();

    EXPECT_FLOAT_EQ(ImGui::GetStyle().FontScaleDpi, 1.0f);
    EXPECT_FLOAT_EQ(ImGui::GetStyle().FontScaleMain, scale);
    EXPECT_NEAR(ImGui::GetStyle().FramePadding.x, base_frame_pad.x * scale,
                1e-4f);
    EXPECT_NEAR(ImGui::GetStyle().ItemSpacing.y, base_item_spacing.y * scale,
                1e-4f);
    EXPECT_NEAR(ImGui::GetStyle().GrabMinSize, base_grab_min * scale, 1e-4f);
    EXPECT_NEAR(ImGui::GetStyle().ScrollbarSize, base_scrollbar * scale, 1e-4f);
    EXPECT_GT(ImGui::GetStyle().FramePadding.x, prev_frame_pad_x);
    prev_frame_pad_x = ImGui::GetStyle().FramePadding.x;
  }

  // Combining FontScaleDpi (1.25x) and FontScaleMain (1.2x) -> 1.5x total.
  mgr.SetInterfaceScale(1.25f);
  ImGui::GetStyle().FontScaleMain = 1.2f;
  mgr.UpdateTransition();
  EXPECT_FLOAT_EQ(ImGui::GetStyle().FontScaleDpi, 1.25f);
  EXPECT_NEAR(ImGui::GetStyle().FramePadding.x, base_frame_pad.x * 1.5f, 1e-4f);
  EXPECT_NEAR(ImGui::GetStyle().GrabMinSize, base_grab_min * 1.5f, 1e-4f);

  // Classic YAZE also coherently scales its metrics across the matrix.
  mgr.SetInterfaceScale(1.0f);
  for (float scale : kScales) {
    ImGui::GetStyle().FontScaleMain = scale;
    mgr.ApplyClassicYazeTheme(DensityPreset::kNormal);
    mgr.UpdateTransition();
    EXPECT_NEAR(ImGui::GetStyle().FramePadding.x, 6.0f * scale, 1e-4f);
    EXPECT_NEAR(ImGui::GetStyle().WindowPadding.x, 8.0f * scale, 1e-4f);
    EXPECT_NEAR(ImGui::GetStyle().GrabMinSize, 14.0f * scale, 1e-4f);
  }

  ImGui::GetStyle().FontScaleMain = 1.0f;
  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyClassicYazeTheme(DensityPreset::kNormal);
}

}  // namespace
}  // namespace yaze::gui
