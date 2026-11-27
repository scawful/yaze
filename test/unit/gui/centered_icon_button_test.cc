#include "app/gui/widgets/centered_icon_button.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/gui/core/icons.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "util/platform_paths.h"

namespace yaze::gui {
namespace {

std::filesystem::path ResolveFontPath(const char* filename) {
#ifdef YAZE_TEST_FIXTURE_DIR
  return std::filesystem::path(YAZE_TEST_FIXTURE_DIR)
             .parent_path()
             .parent_path() /
         "assets/font" / filename;
#else
  auto asset = util::PlatformPaths::FindAsset(std::string("font/") + filename);
  return asset.ok() ? *asset : std::filesystem::path{};
#endif
}

struct RenderedGlyphCheck {
  int visible_quads = 0;
  ImVec2 quad_min{0.0f, 0.0f};
  ImVec2 quad_max{0.0f, 0.0f};
};

RenderedGlyphCheck FindVisibleGlyphQuads(const ImDrawList* draw_list,
                                         const ImFontGlyph* glyph,
                                         const ImVec2& rect_min,
                                         const ImVec2& rect_max) {
  RenderedGlyphCheck result;
  const auto& vertices = draw_list->VtxBuffer;
  for (int i = 0; i + 3 < vertices.Size; ++i) {
    const auto& a = vertices[i];
    const auto& b = vertices[i + 1];
    const auto& c = vertices[i + 2];
    const auto& d = vertices[i + 3];
    if (a.uv.x != glyph->U0 || a.uv.y != glyph->V0 || b.uv.x != glyph->U1 ||
        b.uv.y != glyph->V0 || c.uv.x != glyph->U1 || c.uv.y != glyph->V1 ||
        d.uv.x != glyph->U0 || d.uv.y != glyph->V1 ||
        (a.col & IM_COL32_A_MASK) == 0) {
      continue;
    }
    const float center_x = (a.pos.x + c.pos.x) * 0.5f;
    const float center_y = (a.pos.y + c.pos.y) * 0.5f;
    if (center_x < rect_min.x || center_x > rect_max.x ||
        center_y < rect_min.y || center_y > rect_max.y) {
      continue;
    }
    if (result.visible_quads == 0) {
      result.quad_min = a.pos;
      result.quad_max = c.pos;
    }
    ++result.visible_quads;
  }
  return result;
}

TEST(CenteredIconButtonTest, ComputeCenteredGlyphBoundsFitsAndCenters) {
  // Invalid inputs reject cleanly.
  EXPECT_FALSE(
      ComputeCenteredGlyphBounds(0, 0, 24, 24, 0.0f, 16.0f, 2.0f).valid);
  EXPECT_FALSE(
      ComputeCenteredGlyphBounds(0, 0, 0, 24, 16.0f, 16.0f, 2.0f).valid);

  // Small glyph stays unscaled and centered.
  const auto unscaled = ComputeCenteredGlyphBounds(10.0f, 20.0f, 38.0f, 48.0f,
                                                   14.0f, 14.0f, 2.0f);
  ASSERT_TRUE(unscaled.valid);
  EXPECT_FLOAT_EQ(unscaled.scale, 1.0f);
  EXPECT_NEAR((unscaled.min_x + unscaled.max_x) * 0.5f, 24.0f, 0.01f);
  EXPECT_NEAR((unscaled.min_y + unscaled.max_y) * 0.5f, 34.0f, 0.01f);
  EXPECT_FLOAT_EQ(unscaled.max_x - unscaled.min_x, 14.0f);
  EXPECT_FLOAT_EQ(unscaled.max_y - unscaled.min_y, 14.0f);

  // Oversized rectangular glyph fits within available inset preserving aspect.
  const auto fitted =
      ComputeCenteredGlyphBounds(0.0f, 0.0f, 20.0f, 20.0f, 32.0f, 16.0f, 2.0f);
  ASSERT_TRUE(fitted.valid);
  EXPECT_FLOAT_EQ(fitted.scale, 0.5f);
  EXPECT_FLOAT_EQ(fitted.min_x, 2.0f);
  EXPECT_FLOAT_EQ(fitted.max_x, 18.0f);
  EXPECT_FLOAT_EQ(fitted.min_y, 6.0f);
  EXPECT_FLOAT_EQ(fitted.max_y, 14.0f);
}

TEST(CenteredIconButtonTest, SingleGlyphLabelDetectionHandlesSuffixesAndText) {
  EXPECT_FALSE(IsSingleGlyphIconLabel(nullptr));
  EXPECT_FALSE(IsSingleGlyphIconLabel(""));
  EXPECT_FALSE(IsSingleGlyphIconLabel("##HiddenOnly"));
  EXPECT_TRUE(IsSingleGlyphIconLabel("X"));
  EXPECT_TRUE(IsSingleGlyphIconLabel("X##Suffix"));
  EXPECT_TRUE(IsSingleGlyphIconLabel(ICON_MD_CHEVRON_LEFT));
  EXPECT_TRUE(IsSingleGlyphIconLabel(ICON_MD_CONTENT_COPY "##CopyRoomId"));
  EXPECT_TRUE(IsSingleGlyphIconLabel(ICON_MD_EDIT "##RenameRoom"));
  EXPECT_TRUE(IsSingleGlyphIconLabel(ICON_MD_AUTO_FIX_HIGH "##Walls"));
  EXPECT_FALSE(IsSingleGlyphIconLabel(ICON_MD_EDIT " Rename"));
  EXPECT_FALSE(IsSingleGlyphIconLabel(ICON_MD_EDIT ICON_MD_CLOSE));
  EXPECT_FALSE(IsSingleGlyphIconLabel("Edit"));
}

TEST(CenteredIconButtonTest,
     SmallAndTransparentIconButtonsCenterAndFitMaterialGlyphs) {
  ImGuiContext* previous = ImGui::GetCurrentContext();
  ImGuiContext* context = ImGui::CreateContext();
  absl::Cleanup cleanup = [&] {
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
  };

  const auto text_font = ResolveFontPath("Inter-Regular.ttf");
  const auto icon_font = ResolveFontPath("MaterialIcons-Regular.ttf");
  ASSERT_TRUE(std::filesystem::is_regular_file(text_font)) << text_font;
  ASSERT_TRUE(std::filesystem::is_regular_file(icon_font)) << icon_font;

  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.FontDefault =
      io.Fonts->AddFontFromFileTTF(text_font.string().c_str(), 16.0f);
  ASSERT_NE(io.FontDefault, nullptr);

  ImFontConfig icons_cfg;
  icons_cfg.MergeMode = true;
  icons_cfg.GlyphOffset.y = 5.0f;
  icons_cfg.GlyphMinAdvanceX = 13.0f;
  icons_cfg.PixelSnapH = true;
  static const ImWchar ranges[] = {ICON_MIN_MD, 0xf900, 0};
  ASSERT_NE(io.Fonts->AddFontFromFileTTF(icon_font.string().c_str(), 18.0f,
                                         &icons_cfg, ranges),
            nullptr);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  // Adversarial baseline/alignment from parent styles must not shift glyphs.
  ImGui::GetStyle().ButtonTextAlign = ImVec2(0.0f, 1.0f);

  struct Sample {
    const char* label;
    bool transparent;
    ImVec2 size;
  };
  const std::vector<Sample> samples = {
      {ICON_MD_CONTENT_COPY "##CopyRoomId", false, ImVec2(0.0f, 0.0f)},
      {ICON_MD_EDIT "##RenameRoom", false, ImVec2(0.0f, 0.0f)},
      {ICON_MD_CHEVRON_LEFT "##CollapseLeft", true, ImVec2(24.0f, 24.0f)},
      {ICON_MD_CHEVRON_RIGHT "##ExpandRight", true, ImVec2(24.0f, 24.0f)},
      {ICON_MD_MORE_HORIZ "##QuickActions", true, ImVec2(28.0f, 28.0f)},
  };

  struct RecordedItem {
    const char* label;
    ImVec2 min;
    ImVec2 max;
  };
  std::vector<RecordedItem> items;

  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(400.0f, 300.0f), ImGuiCond_Always);
  ASSERT_TRUE(ImGui::Begin("IconButtonHost", nullptr,
                           ImGuiWindowFlags_NoSavedSettings));

  ImFontBaked* baked = ImGui::GetFontBaked();
  ASSERT_NE(baked, nullptr);
  ImDrawList* draw_list = ImGui::GetWindowDrawList();
  const float expected_small_size = ImGui::GetFrameHeight();

  for (const auto& sample : samples) {
    if (sample.transparent) {
      TransparentIconButton(sample.label, sample.size);
    } else {
      SmallIconButton(sample.label, sample.size.x);
    }
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    if (!sample.transparent) {
      EXPECT_FLOAT_EQ(max.x - min.x, expected_small_size) << sample.label;
      EXPECT_FLOAT_EQ(max.y - min.y, expected_small_size) << sample.label;
    } else {
      EXPECT_FLOAT_EQ(max.x - min.x, sample.size.x) << sample.label;
      EXPECT_FLOAT_EQ(max.y - min.y, sample.size.y) << sample.label;
    }
    items.push_back({sample.label, min, max});
  }

  // Non-single-glyph TransparentIconButton keeps regular text rendering without
  // crashing or clipping errors.
  TransparentIconButton("OK##MultiChar", ImVec2(32.0f, 24.0f));
  ThemedIconButton(ICON_MD_AUTO_FIX_HIGH "##ThemedIcon", "Walls",
                   ImVec2(28.0f, 28.0f), /*is_active=*/true);

  ImGui::End();
  ImGui::Render();

  for (const auto& item : items) {
    SCOPED_TRACE(item.label);
    unsigned int codepoint = 0;
    ImTextCharFromUtf8(&codepoint, item.label, nullptr);
    const ImFontGlyph* glyph = baked->FindGlyphNoFallback(codepoint);
    ASSERT_NE(glyph, nullptr);
    ASSERT_TRUE(glyph->Visible);

    const RenderedGlyphCheck check =
        FindVisibleGlyphQuads(draw_list, glyph, item.min, item.max);
    EXPECT_EQ(check.visible_quads, 1);
    EXPECT_NEAR((check.quad_min.x + check.quad_max.x) * 0.5f,
                (item.min.x + item.max.x) * 0.5f, 0.5f);
    EXPECT_NEAR((check.quad_min.y + check.quad_max.y) * 0.5f,
                (item.min.y + item.max.y) * 0.5f, 0.5f);
    EXPECT_GE(check.quad_min.x, item.min.x);
    EXPECT_GE(check.quad_min.y, item.min.y);
    EXPECT_LE(check.quad_max.x, item.max.x);
    EXPECT_LE(check.quad_max.y, item.max.y);
  }
}

}  // namespace
}  // namespace yaze::gui
