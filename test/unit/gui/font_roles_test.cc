#include "app/gui/core/font_roles.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include <gtest/gtest.h>

#include "app/editor/menu/status_bar.h"
#include "app/gui/core/ui_helpers.h"
#include "app/platform/font_loader.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze {
namespace gui {
namespace {

std::filesystem::path AssetFont(const char* file_name) {
  std::error_code ec;
  const std::filesystem::path rel =
      std::filesystem::path("assets/font") / file_name;
  for (std::filesystem::path dir = std::filesystem::current_path(ec);
       !dir.empty(); dir = dir.parent_path()) {
    const auto candidate = dir / rel;
    if (std::filesystem::is_regular_file(candidate, ec)) {
      return candidate;
    }
    if (dir == dir.parent_path()) {
      break;
    }
  }
  const auto from_file = std::filesystem::path(__FILE__)
                             .parent_path()
                             .parent_path()
                             .parent_path()
                             .parent_path() /
                         rel;
  return from_file;
}

ImFont* AddNamedDefaultFont(const char* name) {
  ImFontConfig config;
  std::strncpy(config.Name, name, sizeof(config.Name) - 1);
  return ImGui::GetIO().Fonts->AddFontDefault(&config);
}

class FontRolesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_);
  }

  ImGuiContext* previous_ = nullptr;
  ImGuiContext* context_ = nullptr;
};

TEST(FontRolesNoContextTest, ReturnsNullWithoutContext) {
  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGui::SetCurrentContext(nullptr);
  EXPECT_EQ(FindLoadedFont(kMonoFontFile), nullptr);
  EXPECT_EQ(GetMonoFont(), nullptr);
  ImGui::SetCurrentContext(previous);
}

TEST_F(FontRolesTest, FindsFontByFileName) {
  AddNamedDefaultFont(kUiFontFile);
  ImFont* mono = AddNamedDefaultFont(kMonoFontFile);
  EXPECT_EQ(FindLoadedFont(kMonoFontFile), mono);
  EXPECT_EQ(FindLoadedFont("Missing.ttf"), nullptr);
  EXPECT_EQ(FindLoadedFont(nullptr), nullptr);
}

TEST_F(FontRolesTest, MonoPrefersJetBrainsMonoOverCousine) {
  AddNamedDefaultFont(kUiFontFile);
  AddNamedDefaultFont(kFallbackMonoFontFile);
  ImFont* jetbrains = AddNamedDefaultFont(kMonoFontFile);
  EXPECT_EQ(GetMonoFont(), jetbrains);
}

TEST_F(FontRolesTest, MonoFallsBackToCousineThenNull) {
  AddNamedDefaultFont(kUiFontFile);
  EXPECT_EQ(GetMonoFont(), nullptr);
  ImFont* cousine = AddNamedDefaultFont(kFallbackMonoFontFile);
  EXPECT_EQ(GetMonoFont(), cousine);
}

// Exercise the production merge chain. U+E000 overlaps Inter, and U+E0B0
// overlaps both Inter and JetBrains Mono. Checking existence alone would
// accept the text face's unrelated private-use glyph.
void ExpectEditorGlyphs(ImFont* font) {
  ASSERT_NE(font, nullptr);
  SCOPED_TRACE(font->GetDebugName());
  for (float size : {12.0f, 16.0f, 24.0f, 32.0f}) {
    SCOPED_TRACE(size);
    ImFontBaked* baked = font->GetFontBaked(size);
    ASSERT_NE(baked, nullptr);
    for (ImWchar codepoint : {0xe000, 0xe0b0, 0xe8b8}) {
      const ImFontGlyph* glyph = baked->FindGlyphNoFallback(codepoint);
      ASSERT_NE(glyph, nullptr);
      ASSERT_TRUE(glyph->Visible);
      EXPECT_STREQ(font->Sources[glyph->SourceIdx]->Name,
                   "MaterialIcons-Regular.ttf");
      if (codepoint == 0xe8b8) {  // settings, vertically symmetric
        EXPECT_NEAR((glyph->Y0 + glyph->Y1) / 2, size / 2, 1.0f);
      }
    }
    const auto* text = baked->FindGlyphNoFallback('A');
    ASSERT_NE(text, nullptr);
    EXPECT_EQ(text->SourceIdx, 0u);
    const auto* japanese = baked->FindGlyphNoFallback(0x65e5);  // 日
    ASSERT_NE(japanese, nullptr);
    EXPECT_TRUE(japanese->Visible);
  }
}

TEST_F(FontRolesTest, BundledFacesRenderEditorIconsAtTextSizes) {
  const auto status = LoadPackageFonts();
  ASSERT_TRUE(status.ok()) << status;
  auto& fonts = ImGui::GetIO().Fonts->Fonts;
  ASSERT_FALSE(fonts.empty());
  EXPECT_EQ(fonts[0], FindLoadedFont(kUiFontFile));
  EXPECT_NE(FindLoadedFont("AtkinsonHyperlegible-Regular.ttf"), nullptr);
  for (ImFont* font : fonts) {
    ExpectEditorGlyphs(font);
  }
}

TEST_F(FontRolesTest, InstalledAndImportedFacesRenderEditorIcons) {
  const std::string path = AssetFont(kUiFontFile).string();
  const auto installed = LoadInstalledFont(path);
  ASSERT_TRUE(installed.ok()) << installed.status();
  ExpectEditorGlyphs(ImGui::GetIO().Fonts->Fonts[*installed]);
  std::ifstream file(path, std::ios::binary);
  std::string bytes{std::istreambuf_iterator<char>(file), {}};
  const auto status = LoadFontFromMemory("Imported Inter", bytes, 20.0f);
  ASSERT_TRUE(status.ok()) << status;
  ExpectEditorGlyphs(FindLoadedFont("Imported Inter"));
}

TEST_F(FontRolesTest, RejectedMemoryFontLeavesExistingFaceUsable) {
  auto* original = AddNamedDefaultFont("Existing");
  auto& io = ImGui::GetIO();
  io.FontDefault = original;
  EXPECT_FALSE(LoadFontFromMemory("Empty", "", 16.0f).ok());
  EXPECT_FALSE(
      LoadFontFromMemory("Invalid", std::string(128, 'x'), 16.0f).ok());
  EXPECT_EQ(io.Fonts->Fonts.Size, 1);
  EXPECT_EQ(io.FontDefault, original);
  EXPECT_NE(original->GetFontBaked(16)->FindGlyphNoFallback('A'), nullptr);
}

// Loads the shipped files the way font_loader does (file path, no Name) and
// checks the mono role really is fixed-width and the UI font is not.
TEST_F(FontRolesTest, ShippedFontsLoadAndMonoIsFixedWidth) {
  const auto ui_path = AssetFont(kUiFontFile);
  const auto mono_path = AssetFont(kMonoFontFile);
  ASSERT_TRUE(std::filesystem::is_regular_file(ui_path)) << ui_path;
  ASSERT_TRUE(std::filesystem::is_regular_file(mono_path)) << mono_path;

  ImGuiIO& io = ImGui::GetIO();
  ImFont* ui = io.Fonts->AddFontFromFileTTF(ui_path.string().c_str(), 16.0f);
  ImFont* mono =
      io.Fonts->AddFontFromFileTTF(mono_path.string().c_str(), 16.0f);
  ASSERT_NE(ui, nullptr);
  ASSERT_NE(mono, nullptr);
  EXPECT_EQ(FindLoadedFont(kUiFontFile), ui);
  EXPECT_EQ(GetMonoFont(), mono);

  io.DisplaySize = ImVec2(640.0f, 480.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGui::NewFrame();
  const float mono_narrow = mono->CalcTextSizeA(16.0f, FLT_MAX, 0.0f, "i").x;
  const float mono_wide = mono->CalcTextSizeA(16.0f, FLT_MAX, 0.0f, "W").x;
  const float mono_hex = mono->CalcTextSizeA(16.0f, FLT_MAX, 0.0f, "#").x;
  const float ui_narrow = ui->CalcTextSizeA(16.0f, FLT_MAX, 0.0f, "i").x;
  const float ui_wide = ui->CalcTextSizeA(16.0f, FLT_MAX, 0.0f, "W").x;
  ImGui::EndFrame();

  EXPECT_GT(mono_narrow, 0.0f);
  EXPECT_FLOAT_EQ(mono_narrow, mono_wide);
  EXPECT_FLOAT_EQ(mono_narrow, mono_hex);
  EXPECT_LT(ui_narrow, ui_wide);
}

TEST_F(FontRolesTest, RoleScaleOrderingAndMinimumCaptionFloor) {
  EXPECT_LT(GetTextRoleScale(TextRole::kCaption),
            GetTextRoleScale(TextRole::kBody));
  EXPECT_FLOAT_EQ(GetTextRoleScale(TextRole::kBody),
                  GetTextRoleScale(TextRole::kMono));
  EXPECT_LT(GetTextRoleScale(TextRole::kBody),
            GetTextRoleScale(TextRole::kSubheading));
  EXPECT_LT(GetTextRoleScale(TextRole::kSubheading),
            GetTextRoleScale(TextRole::kHeading));
  EXPECT_LT(GetTextRoleScale(TextRole::kHeading),
            GetTextRoleScale(TextRole::kTitle));

  ImGuiIO& io = ImGui::GetIO();
  io.Fonts->AddFontDefault();
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  for (const float scale_main : {0.5f, 0.75f, 0.9f, 1.0f, 1.3f}) {
    ImGui::GetStyle().FontScaleMain = scale_main;
    ImGui::NewFrame();
    EXPECT_GE(GetTextRoleEffectivePixelSize(TextRole::kCaption, 13.0f),
              kMinCaptionEffectiveSizePx)
        << "scale_main=" << scale_main;
    EXPECT_GE(GetTextRoleEffectivePixelSize(TextRole::kLabel, 12.0f),
              kMinCaptionEffectiveSizePx)
        << "scale_main=" << scale_main;
    {
      TextRoleScope caption_scope(TextRole::kCaption, 13.0f);
      EXPECT_GE(ImGui::GetFontSize(), kMinCaptionEffectiveSizePx - 0.05f)
          << "scale_main=" << scale_main;
    }
    ImGui::EndFrame();
  }
}

TEST_F(FontRolesTest, TextRoleScopeDoesNotCompoundWhenNested) {
  const auto ui_path = AssetFont(kUiFontFile);
  const auto mono_path = AssetFont(kMonoFontFile);
  ASSERT_TRUE(std::filesystem::is_regular_file(ui_path));
  ASSERT_TRUE(std::filesystem::is_regular_file(mono_path));

  ImGuiIO& io = ImGui::GetIO();
  ImFont* ui = io.Fonts->AddFontFromFileTTF(ui_path.string().c_str(), 16.0f);
  ImFont* mono =
      io.Fonts->AddFontFromFileTTF(mono_path.string().c_str(), 16.0f);
  ASSERT_NE(ui, nullptr);
  ASSERT_NE(mono, nullptr);
  io.FontDefault = ui;
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  ImGui::NewFrame();
  const float base_size = ImGui::GetFontSize();
  float standalone_sub = 0.0f;
  {
    TextRoleScope sub_scope(TextRole::kSubheading);
    standalone_sub = ImGui::GetFontSize();
  }
  EXPECT_FLOAT_EQ(ImGui::GetFontSize(), base_size);

  {
    TextRoleScope heading_scope(TextRole::kHeading);
    const float heading_size = ImGui::GetFontSize();
    EXPECT_GT(heading_size, standalone_sub);
    {
      TextRoleScope nested_sub(TextRole::kSubheading);
      EXPECT_NEAR(ImGui::GetFontSize(), standalone_sub, 0.05f);
      {
        TextRoleScope nested_caption(TextRole::kCaption);
        EXPECT_GE(ImGui::GetFontSize(), kMinCaptionEffectiveSizePx - 0.05f);
        EXPECT_LT(ImGui::GetFontSize(), standalone_sub);
      }
    }
    EXPECT_NEAR(ImGui::GetFontSize(), heading_size, 0.05f);
    {
      TextRoleScope mono_scope(TextRole::kMono);
      EXPECT_EQ(ImGui::GetFont(), mono);
    }
    EXPECT_EQ(ImGui::GetFont(), ui);
  }
  EXPECT_FLOAT_EQ(ImGui::GetFontSize(), base_size);
  EXPECT_EQ(ImGui::GetFont(), ui);
  ImGui::EndFrame();
}

TEST(FontScalePresetsTest, StepsCleanlyAcrossPresetsAndClampsOutward) {
  EXPECT_FLOAT_EQ(StepFontScalePreset(0.9f, 1), 1.0f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.0f, 1), 1.15f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.15f, 1), 1.3f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.3f, 1), 1.5f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.5f, 1), 1.5f);

  EXPECT_FLOAT_EQ(StepFontScalePreset(1.5f, -1), 1.3f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.3f, -1), 1.15f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.15f, -1), 1.0f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.0f, -1), 0.9f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(0.9f, -1), 0.9f);

  // Slider-derived intermediate values snap to next preset in requested dir.
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.07f, 1), 1.15f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.07f, -1), 1.0f);

  // Values outside preset bounds preserve outward edge rather than shrinking.
  EXPECT_FLOAT_EQ(StepFontScalePreset(0.7f, -1), 0.7f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(0.7f, 1), 0.9f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.8f, 1), 1.8f);
  EXPECT_FLOAT_EQ(StepFontScalePreset(1.8f, -1), 1.5f);

  EXPECT_FLOAT_EQ(StepFontScalePreset(1.3f, 0), 1.0f);
}

TEST(ScopedTabularFontNoContextTest, SafeNoOpWithoutImGuiContext) {
  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGui::SetCurrentContext(nullptr);

  {
    ScopedTabularFont tabular;
    EXPECT_FALSE(tabular.pushed());
    EXPECT_FALSE(tabular.active());
    EXPECT_EQ(tabular.font(), nullptr);
  }

  // Baseline and hex badge helpers must also be safe no-ops without a context.
  AlignIconLabelBaseline("I", "Label");
  DrawAlignedHexBadge("$7E0010", "Addr");
  DrawAlignedTabularReadout("I", "Pos", "X:00 Y:00");

  ImGui::SetCurrentContext(previous);
}

TEST_F(FontRolesTest, ScopedTabularFontIsNoOpBeforeActiveFrame) {
  AddNamedDefaultFont(kUiFontFile);
  AddNamedDefaultFont(kMonoFontFile);
  // Context exists, but ImGui::NewFrame() has not run so ctx->Font is null.
  ScopedTabularFont tabular;
  EXPECT_FALSE(tabular.pushed());
  EXPECT_FALSE(tabular.active());
  EXPECT_EQ(tabular.font(), nullptr);
}

TEST_F(FontRolesTest,
       ScopedTabularFontBindsMonoWithTabularDigitsAndRestoresFont) {
  const auto ui_path = AssetFont(kUiFontFile);
  const auto mono_path = AssetFont(kMonoFontFile);
  ASSERT_TRUE(std::filesystem::is_regular_file(ui_path)) << ui_path;
  ASSERT_TRUE(std::filesystem::is_regular_file(mono_path)) << mono_path;

  ImGuiIO& io = ImGui::GetIO();
  ImFont* ui = io.Fonts->AddFontFromFileTTF(ui_path.string().c_str(), 16.0f);
  ImFont* mono =
      io.Fonts->AddFontFromFileTTF(mono_path.string().c_str(), 16.0f);
  ASSERT_NE(ui, nullptr);
  ASSERT_NE(mono, nullptr);
  io.FontDefault = ui;
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;

  ImGui::NewFrame();
  const float base_size = ImGui::GetFontSize();
  EXPECT_EQ(ImGui::GetFont(), ui);

  {
    ScopedTabularFont tabular;
    EXPECT_TRUE(tabular.pushed());
    EXPECT_TRUE(tabular.active());
    EXPECT_EQ(tabular.font(), mono);
    EXPECT_EQ(ImGui::GetFont(), mono);
    EXPECT_FLOAT_EQ(ImGui::GetFontSize(), base_size);

    const float w_ones = ImGui::CalcTextSize("1111").x;
    const float w_eights = ImGui::CalcTextSize("8888").x;
    const float w_hex = ImGui::CalcTextSize("00FF").x;
    EXPECT_GT(w_ones, 0.0f);
    EXPECT_FLOAT_EQ(w_ones, w_eights);
    EXPECT_FLOAT_EQ(w_ones, w_hex);

    {
      ScopedTabularFont sized(20.0f);
      EXPECT_TRUE(sized.pushed());
      EXPECT_TRUE(sized.active());
      EXPECT_EQ(ImGui::GetFont(), mono);
      EXPECT_GT(ImGui::GetFontSize(), base_size);
    }
    EXPECT_FLOAT_EQ(ImGui::GetFontSize(), base_size);
  }

  EXPECT_EQ(ImGui::GetFont(), ui);
  EXPECT_FLOAT_EQ(ImGui::GetFontSize(), base_size);
  ImGui::EndFrame();
}

TEST_F(FontRolesTest, ScopedTabularFontFallsBackCleanlyWithoutMonoFont) {
  ImGuiIO& io = ImGui::GetIO();
  ImFont* ui = AddNamedDefaultFont(kUiFontFile);
  ASSERT_NE(ui, nullptr);
  io.FontDefault = ui;
  io.DisplaySize = ImVec2(640.0f, 480.0f);
  io.DeltaTime = 1.0f / 60.0f;

  ImGui::NewFrame();
  EXPECT_EQ(GetMonoFont(), nullptr);
  {
    ScopedTabularFont tabular;
    EXPECT_TRUE(tabular.pushed());
    EXPECT_FALSE(tabular.active());
    EXPECT_EQ(tabular.font(), ui);
    EXPECT_EQ(ImGui::GetFont(), ui);
  }
  EXPECT_EQ(ImGui::GetFont(), ui);
  ImGui::EndFrame();
}

TEST_F(FontRolesTest, AlignedBaselineAndHexBadgeHelpersRenderAndRestoreFont) {
  const auto ui_path = AssetFont(kUiFontFile);
  const auto mono_path = AssetFont(kMonoFontFile);
  ASSERT_TRUE(std::filesystem::is_regular_file(ui_path)) << ui_path;
  ASSERT_TRUE(std::filesystem::is_regular_file(mono_path)) << mono_path;

  ImGuiIO& io = ImGui::GetIO();
  ImFont* ui = io.Fonts->AddFontFromFileTTF(ui_path.string().c_str(), 16.0f);
  ImFont* mono =
      io.Fonts->AddFontFromFileTTF(mono_path.string().c_str(), 16.0f);
  ASSERT_NE(ui, nullptr);
  ASSERT_NE(mono, nullptr);
  io.FontDefault = ui;
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;

  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(400.0f, 200.0f), ImGuiCond_Always);
  ASSERT_TRUE(ImGui::Begin("TabularBaselineHost", nullptr,
                           ImGuiWindowFlags_NoSavedSettings));

  const float expected_frame_h = ImGui::GetFrameHeight();
  AlignIconLabelBaseline("*", "Room");
  EXPECT_EQ(ImGui::GetFont(), ui);

  DrawAlignedHexBadge("$002A", "Addr", "*", SemanticColor::Info);
  const ImVec2 badge_size = ImGui::GetItemRectSize();
  EXPECT_GT(badge_size.x, 0.0f);
  EXPECT_GE(badge_size.y, expected_frame_h - 0.5f);
  EXPECT_EQ(ImGui::GetFont(), ui);

  DrawAlignedTabularReadout("*", "Tile", "X:12 Y:08");
  EXPECT_GT(ImGui::GetItemRectSize().x, 0.0f);
  EXPECT_EQ(ImGui::GetFont(), ui);

  ImGui::End();
  ImGui::Render();
}

TEST_F(FontRolesTest, StatusBarTabularReadoutsRenderCleanlyWithoutFontLeak) {
  const auto ui_path = AssetFont(kUiFontFile);
  const auto mono_path = AssetFont(kMonoFontFile);
  ASSERT_TRUE(std::filesystem::is_regular_file(ui_path)) << ui_path;
  ASSERT_TRUE(std::filesystem::is_regular_file(mono_path)) << mono_path;

  ImGuiIO& io = ImGui::GetIO();
  ImFont* ui = io.Fonts->AddFontFromFileTTF(ui_path.string().c_str(), 16.0f);
  ImFont* mono =
      io.Fonts->AddFontFromFileTTF(mono_path.string().c_str(), 16.0f);
  ASSERT_NE(ui, nullptr);
  ASSERT_NE(mono, nullptr);
  io.FontDefault = ui;
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  io.DeltaTime = 1.0f / 60.0f;

  editor::StatusBar status_bar;
  status_bar.SetEnabled(true);
  status_bar.SetBuildIdentityChipVisible(false);
  status_bar.SetSessionInfo(1, 3);
  status_bar.SetCursorPosition(128, 64, "Tile");
  status_bar.SetSelection(4, 2, 2);
  status_bar.SetZoom(1.75f);
  status_bar.SetCustomSegment("Room", "0x024");
  status_bar.SetCustomSegment("Live Sync", "Watching");

  ImGui::NewFrame();
  ImGui::LogToBuffer();
  status_bar.Draw();
  const std::string rendered_log =
      ImGui::GetCurrentContext()->LogBuffer.c_str();
  ImGui::LogFinish();
  EXPECT_EQ(ImGui::GetFont(), ui);
  EXPECT_EQ(ImGui::GetCurrentContext()->ColorStack.Size, 0);
  EXPECT_EQ(ImGui::GetCurrentContext()->StyleVarStack.Size, 0);

  // Plain-text custom segments stay intact while numeric/hex readouts use
  // equal-width tabular figures without jitter.
  EXPECT_NE(rendered_log.find("Live Sync: Watching"), std::string::npos);
  EXPECT_NE(rendered_log.find("175%"), std::string::npos);
  EXPECT_NE(rendered_log.find("0x024"), std::string::npos);

  {
    ScopedTabularFont tabular;
    ASSERT_TRUE(tabular.active());
    EXPECT_FLOAT_EQ(ImGui::CalcTextSize("00, 00").x,
                    ImGui::CalcTextSize("88, 99").x);
    EXPECT_FLOAT_EQ(ImGui::CalcTextSize("0x00").x,
                    ImGui::CalcTextSize("0xFF").x);
    EXPECT_FLOAT_EQ(ImGui::CalcTextSize("100%").x,
                    ImGui::CalcTextSize("888%").x);
  }
  EXPECT_EQ(ImGui::GetFont(), ui);

  ImGui::Render();
}

}  // namespace
}  // namespace gui
}  // namespace yaze
