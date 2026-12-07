#include "app/gui/widgets/centered_icon_button.h"

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <limits>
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

TEST(CenteredIconButtonTest, OpticalOffsetNudgesAndClampsWithinButtonBounds) {
  // Default zero nudge matches explicit ImVec2(0, 0).
  const auto default_bounds = ComputeCenteredGlyphBounds(
      10.0f, 20.0f, 38.0f, 48.0f, 12.0f, 12.0f, 2.0f);
  const auto zero_bounds = ComputeCenteredGlyphBounds(
      10.0f, 20.0f, 38.0f, 48.0f, 12.0f, 12.0f, 2.0f, ImVec2(0.0f, 0.0f));
  ASSERT_TRUE(default_bounds.valid);
  ASSERT_TRUE(zero_bounds.valid);
  EXPECT_FLOAT_EQ(default_bounds.min_x, zero_bounds.min_x);
  EXPECT_FLOAT_EQ(default_bounds.min_y, zero_bounds.min_y);
  EXPECT_FLOAT_EQ(default_bounds.max_x, zero_bounds.max_x);
  EXPECT_FLOAT_EQ(default_bounds.max_y, zero_bounds.max_y);

  // Custom optical offset nudges ink bounds while preserving fitted dimensions.
  const auto nudged = ComputeCenteredGlyphBounds(
      10.0f, 20.0f, 38.0f, 48.0f, 12.0f, 12.0f, 2.0f, ImVec2(1.5f, -2.0f));
  ASSERT_TRUE(nudged.valid);
  EXPECT_FLOAT_EQ(nudged.min_x, default_bounds.min_x + 1.5f);
  EXPECT_FLOAT_EQ(nudged.max_x, default_bounds.max_x + 1.5f);
  EXPECT_FLOAT_EQ(nudged.min_y, default_bounds.min_y - 2.0f);
  EXPECT_FLOAT_EQ(nudged.max_y, default_bounds.max_y - 2.0f);

  // Excessive optical offset clamps inside the button rectangle.
  const auto clamped_pos = ComputeCenteredGlyphBounds(
      10.0f, 20.0f, 38.0f, 48.0f, 12.0f, 12.0f, 2.0f, ImVec2(50.0f, 50.0f));
  ASSERT_TRUE(clamped_pos.valid);
  EXPECT_FLOAT_EQ(clamped_pos.max_x, 38.0f);
  EXPECT_FLOAT_EQ(clamped_pos.max_y, 48.0f);
  EXPECT_FLOAT_EQ(clamped_pos.min_x, 26.0f);
  EXPECT_FLOAT_EQ(clamped_pos.min_y, 36.0f);

  const auto clamped_neg = ComputeCenteredGlyphBounds(
      10.0f, 20.0f, 38.0f, 48.0f, 12.0f, 12.0f, 2.0f, ImVec2(-50.0f, -50.0f));
  ASSERT_TRUE(clamped_neg.valid);
  EXPECT_FLOAT_EQ(clamped_neg.min_x, 10.0f);
  EXPECT_FLOAT_EQ(clamped_neg.min_y, 20.0f);

  // Non-finite optical offsets sanitize to zero nudge.
  const float nan_val = std::numeric_limits<float>::quiet_NaN();
  const float inf_val = std::numeric_limits<float>::infinity();
  const auto non_finite = ComputeCenteredGlyphBounds(
      10.0f, 20.0f, 38.0f, 48.0f, 12.0f, 12.0f, 2.0f, ImVec2(nan_val, inf_val));
  ASSERT_TRUE(non_finite.valid);
  EXPECT_FLOAT_EQ(non_finite.min_x, default_bounds.min_x);
  EXPECT_FLOAT_EQ(non_finite.min_y, default_bounds.min_y);
}

TEST(CenteredIconButtonTest,
     AsymmetricIconOpticalOffsetLookupMatchesDirectionalBalance) {
  // Symmetric icons and invalid/multi-char labels get zero nudge.
  EXPECT_FLOAT_EQ(GetIconOpticalOffsetFactor(nullptr).x, 0.0f);
  EXPECT_FLOAT_EQ(GetIconOpticalOffsetFactor("").x, 0.0f);
  EXPECT_FLOAT_EQ(GetIconOpticalOffsetFactor("Play").x, 0.0f);
  EXPECT_FLOAT_EQ(GetIconOpticalOffsetFactor(ICON_MD_SETTINGS "##Settings").x,
                  0.0f);
  EXPECT_FLOAT_EQ(GetIconOpticalOffsetFactor(ICON_MD_SETTINGS "##Settings").y,
                  0.0f);
  EXPECT_FLOAT_EQ(GetIconOpticalOffsetFactor(ICON_MD_STOP "##Stop").x, 0.0f);
  EXPECT_FLOAT_EQ(GetIconOpticalOffsetFactor(ICON_MD_CLOSE "##Close").x, 0.0f);

  // Play triangle nudges visually right.
  const ImVec2 play_offset =
      GetIconOpticalOffsetFactor(ICON_MD_PLAY_ARROW "##Play");
  EXPECT_GT(play_offset.x, 0.0f);
  EXPECT_FLOAT_EQ(play_offset.y, 0.0f);

  // Paired directional icons have mirrored horizontal/vertical nudges.
  const ImVec2 chev_right =
      GetIconOpticalOffsetFactor(ICON_MD_CHEVRON_RIGHT "##Next");
  const ImVec2 chev_left =
      GetIconOpticalOffsetFactor(ICON_MD_CHEVRON_LEFT "##Prev");
  EXPECT_GT(chev_right.x, 0.0f);
  EXPECT_FLOAT_EQ(chev_left.x, -chev_right.x);
  EXPECT_FLOAT_EQ(chev_right.y, 0.0f);
  EXPECT_FLOAT_EQ(chev_left.y, 0.0f);

  const ImVec2 skip_next =
      GetIconOpticalOffsetFactor(ICON_MD_SKIP_NEXT "##SkipNext");
  const ImVec2 skip_prev =
      GetIconOpticalOffsetFactor(ICON_MD_SKIP_PREVIOUS "##SkipPrev");
  EXPECT_GT(skip_next.x, 0.0f);
  EXPECT_FLOAT_EQ(skip_prev.x, -skip_next.x);

  const ImVec2 ff = GetIconOpticalOffsetFactor(ICON_MD_FAST_FORWARD);
  const ImVec2 rw = GetIconOpticalOffsetFactor(ICON_MD_FAST_REWIND);
  EXPECT_GT(ff.x, 0.0f);
  EXPECT_FLOAT_EQ(rw.x, -ff.x);

  const ImVec2 drop_down = GetIconOpticalOffsetFactor(ICON_MD_ARROW_DROP_DOWN);
  const ImVec2 drop_up = GetIconOpticalOffsetFactor(ICON_MD_ARROW_DROP_UP);
  EXPECT_GT(drop_down.y, 0.0f);
  EXPECT_FLOAT_EQ(drop_up.y, -drop_down.y);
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

TEST(CenteredIconButtonTest,
     RenderedPlayArrowAndCustomOpticalOffsetShiftGlyphQuad) {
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

  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(400.0f, 200.0f), ImGuiCond_Always);
  ASSERT_TRUE(ImGui::Begin("OpticalOffsetHost", nullptr,
                           ImGuiWindowFlags_NoSavedSettings));

  ImFontBaked* baked = ImGui::GetFontBaked();
  ASSERT_NE(baked, nullptr);
  ImDrawList* draw_list = ImGui::GetWindowDrawList();

  CenteredIconButton(ICON_MD_STOP "##StopDefault", 32.0f);
  const ImVec2 stop_default_min = ImGui::GetItemRectMin();
  const ImVec2 stop_default_max = ImGui::GetItemRectMax();

  CenteredIconButton(ICON_MD_STOP "##StopNudged", 32.0f, ImVec2(2.0f, -1.5f));
  const ImVec2 stop_nudged_min = ImGui::GetItemRectMin();
  const ImVec2 stop_nudged_max = ImGui::GetItemRectMax();

  CenteredIconButton(ICON_MD_PLAY_ARROW "##PlayAuto", 32.0f);
  const ImVec2 play_min = ImGui::GetItemRectMin();
  const ImVec2 play_max = ImGui::GetItemRectMax();

  ImGui::End();
  ImGui::Render();

  auto glyph_for = [&](const char* label) -> const ImFontGlyph* {
    unsigned int cp = 0;
    ImTextCharFromUtf8(&cp, label, nullptr);
    return baked->FindGlyphNoFallback(cp);
  };

  const ImFontGlyph* stop_glyph = glyph_for(ICON_MD_STOP);
  const ImFontGlyph* play_glyph = glyph_for(ICON_MD_PLAY_ARROW);
  ASSERT_NE(stop_glyph, nullptr);
  ASSERT_NE(play_glyph, nullptr);

  const auto stop_default_quad = FindVisibleGlyphQuads(
      draw_list, stop_glyph, stop_default_min, stop_default_max);
  ASSERT_EQ(stop_default_quad.visible_quads, 1);
  EXPECT_NEAR(
      (stop_default_quad.quad_min.x + stop_default_quad.quad_max.x) * 0.5f,
      (stop_default_min.x + stop_default_max.x) * 0.5f, 0.01f);
  EXPECT_NEAR(
      (stop_default_quad.quad_min.y + stop_default_quad.quad_max.y) * 0.5f,
      (stop_default_min.y + stop_default_max.y) * 0.5f, 0.01f);

  const auto stop_nudged_quad = FindVisibleGlyphQuads(
      draw_list, stop_glyph, stop_nudged_min, stop_nudged_max);
  ASSERT_EQ(stop_nudged_quad.visible_quads, 1);
  EXPECT_NEAR(
      (stop_nudged_quad.quad_min.x + stop_nudged_quad.quad_max.x) * 0.5f,
      (stop_nudged_min.x + stop_nudged_max.x) * 0.5f + 2.0f, 0.01f);
  EXPECT_NEAR(
      (stop_nudged_quad.quad_min.y + stop_nudged_quad.quad_max.y) * 0.5f,
      (stop_nudged_min.y + stop_nudged_max.y) * 0.5f - 1.5f, 0.01f);

  const auto play_quad =
      FindVisibleGlyphQuads(draw_list, play_glyph, play_min, play_max);
  ASSERT_EQ(play_quad.visible_quads, 1);
  const float play_center_x =
      (play_quad.quad_min.x + play_quad.quad_max.x) * 0.5f;
  const float play_box_center_x = (play_min.x + play_max.x) * 0.5f;
  EXPECT_GT(play_center_x, play_box_center_x);
  EXPECT_GE(play_quad.quad_min.x, play_min.x);
  EXPECT_LE(play_quad.quad_max.x, play_max.x);
}

}  // namespace
}  // namespace yaze::gui
