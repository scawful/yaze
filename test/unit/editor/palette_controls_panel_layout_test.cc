#include "app/editor/graphics/palette_controls_panel_internal.h"

#include <gtest/gtest.h>

#include "app/editor/graphics/palette_controls_panel.h"
#include "app/editor/graphics/paletteset_editor_panel.h"
#include "app/gui/widgets/palette_editor_widget.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"

namespace yaze {
namespace editor {
namespace {

// Pins palette_controls_panel_internal::GetPaletteRowLayout's truth table.
//
// This function decides how the panel lays out a palette group's display
// (cells per row + whether column 0 is the transparent slot). The mapping is
// derived from observation of the original palette banks and is *load-bearing*
// for sub-palette slicing in ComputePaletteSlice (palette_controls_panel.cc).
// A change to either the row count or the transparent-column handling for a
// known group will silently corrupt SetPaletteWithTransparent slices.
//
// A future plan (review-all-usages-of-vast-thunder slice 8 / B1) considered
// migrating this onto sheet_role_palette_table::DefaultBindingFor; see the
// header comment in palette_controls_panel_internal.h for why that migration
// was deferred. These tests exist as the safety net the migration would need.
//
// If you tighten or extend the mapping, change these tests in lockstep.
using internal::GetPaletteRowCount;
using internal::GetPaletteRowLayout;
using internal::PaletteRowLayout;

// 7-cell rows, no explicit transparent (sub-palettes derived from a single
// SNES palette row). Includes overworld bank graphics + sprite aux banks.
TEST(PaletteControlsPanelLayoutTest, OverworldAndSpriteAuxRowsAreSevenWide) {
  for (std::string_view group :
       {"ow_main", "ow_aux", "ow_animated", "sprites_aux1", "sprites_aux2",
        "sprites_aux3"}) {
    const PaletteRowLayout layout = GetPaletteRowLayout(group, /*size=*/0);
    EXPECT_EQ(layout.colors_per_row, 7) << group;
    EXPECT_FALSE(layout.has_explicit_transparent) << group;
  }
}

// 15-cell rows for groups whose palette banks pack one full SNES sub-palette
// per row (transparent slot lives upstream, not in the row).
TEST(PaletteControlsPanelLayoutTest, FullSpriteAndDungeonRowsAreFifteenWide) {
  for (std::string_view group : {"global_sprites", "armors", "dungeon_main"}) {
    const PaletteRowLayout layout = GetPaletteRowLayout(group, /*size=*/0);
    EXPECT_EQ(layout.colors_per_row, 15) << group;
    EXPECT_FALSE(layout.has_explicit_transparent) << group;
  }
}

// 16-cell rows WITH explicit transparent at column 0. ComputePaletteSlice
// will skip column 0 when slicing into a sheet's palette.
TEST(PaletteControlsPanelLayoutTest, HudAndMiniMapRowsHaveExplicitTransparent) {
  for (std::string_view group : {"hud", "ow_mini_map"}) {
    const PaletteRowLayout layout = GetPaletteRowLayout(group, /*size=*/0);
    EXPECT_EQ(layout.colors_per_row, 16) << group;
    EXPECT_TRUE(layout.has_explicit_transparent) << group;
  }
}

// Equipment and special groups have narrow palette tables specific to
// vanilla data layout. Off-by-ones here corrupt sub-palette slices into
// sheets in non-obvious ways, so they're pinned individually.
TEST(PaletteControlsPanelLayoutTest, SwordsRowsAreThreeWide) {
  const auto layout = GetPaletteRowLayout("swords", 0);
  EXPECT_EQ(layout.colors_per_row, 3);
  EXPECT_FALSE(layout.has_explicit_transparent);
}

TEST(PaletteControlsPanelLayoutTest, ShieldsRowsAreFourWide) {
  const auto layout = GetPaletteRowLayout("shields", 0);
  EXPECT_EQ(layout.colors_per_row, 4);
  EXPECT_FALSE(layout.has_explicit_transparent);
}

TEST(PaletteControlsPanelLayoutTest, GrassRowsAreThreeWide) {
  const auto layout = GetPaletteRowLayout("grass", 0);
  EXPECT_EQ(layout.colors_per_row, 3);
  EXPECT_FALSE(layout.has_explicit_transparent);
}

TEST(PaletteControlsPanelLayoutTest, ThreeDObjectRowsAreEightWide) {
  const auto layout = GetPaletteRowLayout("3d_object", 0);
  EXPECT_EQ(layout.colors_per_row, 8);
  EXPECT_FALSE(layout.has_explicit_transparent);
}

// When the group name is unknown the layout falls back to palette_size
// modular tests. Tests below pin that fallback ladder so a future reorder
// (which has happened in the past with this kind of code) is caught.
TEST(PaletteControlsPanelLayoutTest, UnknownGroupSize256FallsBackToHudShape) {
  // 256 % 16 == 0 -> 16-wide rows with explicit transparent.
  const auto layout = GetPaletteRowLayout("unknown_group", 256);
  EXPECT_EQ(layout.colors_per_row, 16);
  EXPECT_TRUE(layout.has_explicit_transparent);
}

TEST(PaletteControlsPanelLayoutTest, UnknownGroupSize60FallsBackToFifteenWide) {
  // 60 % 16 != 0, 60 % 15 == 0 -> 15-wide, no transparent.
  const auto layout = GetPaletteRowLayout("unknown_group", 60);
  EXPECT_EQ(layout.colors_per_row, 15);
  EXPECT_FALSE(layout.has_explicit_transparent);
}

TEST(PaletteControlsPanelLayoutTest, UnknownGroupSize14FallsBackToSevenWide) {
  // 14 % 16 != 0, 14 % 15 != 0, 14 % 7 == 0 -> 7-wide.
  const auto layout = GetPaletteRowLayout("unknown_group", 14);
  EXPECT_EQ(layout.colors_per_row, 7);
  EXPECT_FALSE(layout.has_explicit_transparent);
}

TEST(PaletteControlsPanelLayoutTest, UnknownGroupOddSizeFallsBackToOneRow) {
  // Doesn't divide 16/15/7 evenly -> single row at the palette's actual size.
  const auto layout = GetPaletteRowLayout("unknown_group", 11);
  EXPECT_EQ(layout.colors_per_row, 11);
  EXPECT_FALSE(layout.has_explicit_transparent);
}

TEST(PaletteControlsPanelLayoutTest, UnknownGroupSizeZeroHitsFirstModBranch) {
  // Quirk: 0 % 16 == 0, so a size-0 palette with an unknown group name
  // falls into the "size divides 16" branch and returns the HUD shape
  // (16-wide, explicit transparent at column 0). The size>0 fallback at the
  // tail of the function is unreachable for size 0 because 0 divides every
  // modulus check above it. Pinned here so a future "tighten size==0
  // handling" change has to look at this test first.
  const auto layout = GetPaletteRowLayout("unknown_group", 0);
  EXPECT_EQ(layout.colors_per_row, 16);
  EXPECT_TRUE(layout.has_explicit_transparent);
}

// GetPaletteRowCount is the cousin function used to size the panel grid; pin
// its three branches because it's the second half of the slicing math.
TEST(PaletteControlsPanelLayoutTest, RowCountDividesEvenlyForKnownSizes) {
  EXPECT_EQ(GetPaletteRowCount(/*size=*/256, /*colors_per_row=*/16), 16);
  EXPECT_EQ(GetPaletteRowCount(/*size=*/15, /*colors_per_row=*/15), 1);
  EXPECT_EQ(GetPaletteRowCount(/*size=*/14, /*colors_per_row=*/7), 2);
}

TEST(PaletteControlsPanelLayoutTest, RowCountRoundsUpForRagged) {
  EXPECT_EQ(GetPaletteRowCount(/*size=*/17, /*colors_per_row=*/16), 2);
  EXPECT_EQ(GetPaletteRowCount(/*size=*/8, /*colors_per_row=*/7), 2);
}

TEST(PaletteControlsPanelLayoutTest, RowCountIsOneForZeroOrNegativeWidth) {
  // Defensive: divide-by-zero guard returns 1 instead of UB.
  EXPECT_EQ(GetPaletteRowCount(/*size=*/100, /*colors_per_row=*/0), 1);
  EXPECT_EQ(GetPaletteRowCount(/*size=*/100, /*colors_per_row=*/-3), 1);
}

TEST(PaletteColorReadoutTest, FormatsSnesRgb555Rgb888AndOklabLightness) {
  const auto black = gui::FormatPaletteColorReadout(gfx::SnesColor(0x0000));
  EXPECT_EQ(black.snes_rgb555, 0x0000);
  EXPECT_EQ(black.snes_hex, "$0000");
  EXPECT_EQ(black.r8, 0);
  EXPECT_EQ(black.g8, 0);
  EXPECT_EQ(black.b8, 0);
  EXPECT_NEAR(black.oklab_l, 0.0f, 1e-3f);
  EXPECT_EQ(black.oklab_l_text, "OKLab L 0.000");

  const auto white = gui::FormatPaletteColorReadout(gfx::SnesColor(0x7FFF));
  EXPECT_EQ(white.snes_rgb555, 0x7FFF);
  EXPECT_EQ(white.snes_hex, "$7FFF");
  EXPECT_EQ(white.r8, 255);
  EXPECT_EQ(white.g8, 255);
  EXPECT_EQ(white.b8, 255);
  EXPECT_NEAR(white.oklab_l, 1.0f, 1e-2f);

  // Perceptual OKLab lightness ordering: pure green > pure red > pure blue.
  const auto red = gui::FormatPaletteColorReadout(gfx::SnesColor(0x001F));
  const auto green = gui::FormatPaletteColorReadout(gfx::SnesColor(0x03E0));
  const auto blue = gui::FormatPaletteColorReadout(gfx::SnesColor(0x7C00));
  EXPECT_GT(green.oklab_l, red.oklab_l);
  EXPECT_GT(red.oklab_l, blue.oklab_l);
}

TEST(PaletteColorReadoutTest,
     BeforeAfterComparisonAndTabularReadoutRenderCleanly) {
  IMGUI_CHECKVERSION();
  ImGuiContext* prev = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(640.0f, 480.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  ImGui::NewFrame();
  ASSERT_TRUE(ImGui::Begin("PaletteReadoutHost"));
  const gfx::SnesColor orig(0x03E0);
  const gfx::SnesColor modified(0x7C00);
  EXPECT_FALSE(gui::DrawColorBeforeAfterComparison("##Unchanged", orig, orig));
  EXPECT_FALSE(
      gui::DrawColorBeforeAfterComparison("##Modified", orig, modified));
  gui::DrawPaletteColorReadout(modified);
  ImGui::End();
  ImGui::EndFrame();

  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(prev);
}

TEST(PaletteControlsPanelLayoutTest,
     RowStepDisabledReasonsAndSwatchTooltipFormatting) {
  EXPECT_STREQ(PaletteControlsPanel::RowStepDisabledReason(0, 1, -1),
               "This palette has only one row");
  EXPECT_STREQ(PaletteControlsPanel::RowStepDisabledReason(0, 4, -1),
               "Already on the first palette row");
  EXPECT_EQ(PaletteControlsPanel::RowStepDisabledReason(0, 4, +1), nullptr);
  EXPECT_STREQ(PaletteControlsPanel::RowStepDisabledReason(3, 4, +1),
               "Already on the last palette row");
  EXPECT_EQ(PaletteControlsPanel::RowStepDisabledReason(3, 4, -1), nullptr);

  EXPECT_EQ(
      PaletteControlsPanel::FormatPaletteSwatchTooltip(1, "Walls", 5, 0x03E0),
      "Row 2 (Walls), slot 5: $03E0");
}

TEST(PaletteControlsPanelLayoutTest,
     PaletteControlsAndPalettesetPanelsRenderCleanly) {
  IMGUI_CHECKVERSION();
  ImGuiContext* prev = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  GraphicsEditorState state;
  PaletteControlsPanel controls(&state);
  PalettesetEditorPanel paletteset_panel;
  paletteset_panel.set_selected_paletteset(200);
  EXPECT_EQ(paletteset_panel.selected_paletteset(), 71);

  ImGui::NewFrame();
  ASSERT_TRUE(ImGui::Begin("PalettePanelsHost"));
  EXPECT_TRUE(controls.Update().ok());
  DrawGraphicsPreviewPaletteSelector(state,
                                     GraphicsPaletteSelectorLayout::kInline);
  EXPECT_TRUE(paletteset_panel.Update().ok());
  ImGui::End();
  ImGui::EndFrame();

  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(prev);
}

}  // namespace
}  // namespace editor
}  // namespace yaze
