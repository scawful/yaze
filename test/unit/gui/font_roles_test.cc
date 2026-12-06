#include "app/gui/core/font_roles.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include <gtest/gtest.h>

#include "app/platform/font_loader.h"
#include "imgui/imgui.h"

namespace yaze {
namespace gui {
namespace {

std::filesystem::path AssetFont(const char* file_name) {
  // test/unit/gui/font_roles_test.cc -> repo root
  return std::filesystem::path(__FILE__)
             .parent_path()
             .parent_path()
             .parent_path()
             .parent_path() /
         "assets/font" / file_name;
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

}  // namespace
}  // namespace gui
}  // namespace yaze
