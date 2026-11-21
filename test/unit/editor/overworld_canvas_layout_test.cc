#include "app/editor/overworld/canvas/overworld_canvas_layout.h"

#include <limits>

#include "app/editor/overworld/canvas/overworld_context_target.h"
#include "app/editor/overworld/canvas/overworld_split_view.h"
#include "gtest/gtest.h"
#include "zelda3/common.h"

namespace yaze::editor {
namespace {

TEST(OverworldCanvasLayoutTest, SingleModeMatchesLegacyMathForAll192Maps) {
  const OverworldCanvasLayout layout(OverworldCanvasLayoutMode::kSingleWorld);
  EXPECT_TRUE(layout.IsSingleWorld());
  EXPECT_FALSE(layout.IsUnified());
  EXPECT_FLOAT_EQ(layout.CanvasSize().x, 4096.0f);
  EXPECT_FLOAT_EQ(layout.CanvasSize().y, 4096.0f);
  EXPECT_FLOAT_EQ(layout.LyraTailOrigin().x, 0.0f);
  EXPECT_FLOAT_EQ(layout.LyraTailOrigin().y, 2048.0f);

  for (int map_id = 0; map_id < zelda3::kExpandedMapCount; ++map_id) {
    const int legacy_world = map_id / 0x40;
    const int legacy_local = map_id % 0x40;
    const float legacy_x = static_cast<float>((legacy_local % 8) * 512);
    const float legacy_y = static_cast<float>((legacy_local / 8) * 512);

    EXPECT_EQ(OverworldCanvasLayout::WorldForMap(map_id), legacy_world);
    EXPECT_EQ(OverworldCanvasLayout::LocalIndex(map_id), legacy_local);
    EXPECT_EQ(OverworldCanvasLayout::MapIdFromLocal(
                  legacy_world, legacy_local % 8, legacy_local / 8),
              map_id);

    const ImVec2 origin = layout.MapOrigin(map_id);
    EXPECT_FLOAT_EQ(origin.x, legacy_x);
    EXPECT_FLOAT_EQ(origin.y, legacy_y);

    for (const ImVec2 offset : {ImVec2(0.0f, 0.0f), ImVec2(511.9f, 0.0f),
                                ImVec2(0.0f, 511.9f), ImVec2(511.9f, 511.9f)}) {
      const auto resolved =
          layout.MapAt(ImVec2(origin.x + offset.x, origin.y + offset.y),
                       legacy_world, zelda3::kExpandedMapCount);
      ASSERT_TRUE(resolved.has_value()) << "map_id=" << map_id;
      EXPECT_EQ(*resolved, map_id);
    }
  }
}

TEST(OverworldCanvasLayoutTest, UnifiedModeMapsBlocksGutterAndEmptyQuadrant) {
  const OverworldCanvasLayout layout(OverworldCanvasLayoutMode::kUnified);
  EXPECT_TRUE(layout.IsUnified());
  EXPECT_EQ(kUnifiedOverworldGutterPx, 32);
  EXPECT_FLOAT_EQ(layout.CanvasSize().x, 8224.0f);
  EXPECT_FLOAT_EQ(layout.CanvasSize().y, 8224.0f);
  EXPECT_FLOAT_EQ(layout.BlockOrigin(0).x, 0.0f);
  EXPECT_FLOAT_EQ(layout.BlockOrigin(0).y, 0.0f);
  EXPECT_FLOAT_EQ(layout.BlockOrigin(1).x, 0.0f);
  EXPECT_FLOAT_EQ(layout.BlockOrigin(1).y, 4128.0f);
  EXPECT_FLOAT_EQ(layout.BlockOrigin(2).x, 4128.0f);
  EXPECT_FLOAT_EQ(layout.BlockOrigin(2).y, 0.0f);
  EXPECT_FLOAT_EQ(layout.LyraTailOrigin().x, 4128.0f);
  EXPECT_FLOAT_EQ(layout.LyraTailOrigin().y, 2048.0f);

  // Every 0x00..0xBF map round-trips regardless of current_world hint.
  for (int map_id = 0; map_id < zelda3::kExpandedMapCount; ++map_id) {
    const ImVec2 origin = layout.MapOrigin(map_id);
    const auto resolved =
        layout.MapAt(ImVec2(origin.x + 256.0f, origin.y + 256.0f),
                     /*current_world=*/0, zelda3::kExpandedMapCount);
    ASSERT_TRUE(resolved.has_value()) << "map_id=" << map_id;
    EXPECT_EQ(*resolved, map_id);
  }

  // Spot-check $B0 (row 6 col 0 in Special Overworld east block).
  const ImVec2 b0_origin = layout.MapOrigin(0xB0);
  EXPECT_FLOAT_EQ(b0_origin.x, 4128.0f);
  EXPECT_FLOAT_EQ(b0_origin.y, 3072.0f);
  EXPECT_EQ(layout.MapAt(ImVec2(b0_origin.x + 16.0f, b0_origin.y + 16.0f), 0,
                         zelda3::kExpandedMapCount),
            0xB0);

  // Gutters, SE empty quadrant, and out-of-bounds return nullopt.
  const float nan = std::numeric_limits<float>::quiet_NaN();
  for (const ImVec2 bad_pt :
       {ImVec2(-1.0f, 100.0f), ImVec2(100.0f, -1.0f), ImVec2(4096.0f, 100.0f),
        ImVec2(4127.5f, 100.0f), ImVec2(100.0f, 4096.0f),
        ImVec2(100.0f, 4127.5f), ImVec2(4128.0f, 4128.0f),
        ImVec2(6000.0f, 6000.0f), ImVec2(8224.0f, 100.0f),
        ImVec2(100.0f, 8224.0f), ImVec2(nan, 100.0f)}) {
    EXPECT_FALSE(layout.MapAt(bad_pt, 0, zelda3::kExpandedMapCount).has_value())
        << "point=(" << bad_pt.x << "," << bad_pt.y << ")";
  }
}

TEST(OverworldCanvasLayoutTest,
     UnifiedModeRejectsTailRowsWhenRomHas160MapsOnly) {
  const OverworldCanvasLayout layout(OverworldCanvasLayoutMode::kUnified);
  const ImVec2 special_9f = layout.MapOrigin(0x9F);
  const ImVec2 tail_a0 = layout.MapOrigin(0xA0);

  EXPECT_EQ(layout.MapAt(ImVec2(special_9f.x + 16.0f, special_9f.y + 16.0f), 0,
                         zelda3::kNumOverworldMaps),
            0x9F);
  EXPECT_FALSE(layout
                   .MapAt(ImVec2(tail_a0.x + 16.0f, tail_a0.y + 16.0f), 0,
                          zelda3::kNumOverworldMaps)
                   .has_value());
}

TEST(OverworldCanvasLayoutTest, MinZoomAndFitScaleAllowFullUnifiedOverview) {
  const OverworldCanvasLayout single(OverworldCanvasLayoutMode::kSingleWorld);
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);
  const ImVec2 viewport(900.0f, 700.0f);

  EXPECT_FLOAT_EQ(single.MinZoom(viewport, 0, zelda3::kNumOverworldMaps),
                  kOverworldMinZoom);
  const float unified_min =
      unified.MinZoom(viewport, 0, zelda3::kExpandedMapCount);
  const float unified_fit =
      unified.FitScale(viewport, 0, zelda3::kExpandedMapCount);
  EXPECT_LT(unified_min, kOverworldMinZoom);
  EXPECT_LE(unified_min, unified_fit);
  EXPECT_LE(unified_fit * 8224.0f, viewport.y + 0.01f);
}

TEST(OverworldCanvasLayoutTest,
     ResolveOverworldContextTargetNormalizesUnifiedCoordinatesToWorldLocal) {
  const OverworldCanvasLayout unified(OverworldCanvasLayoutMode::kUnified);
  // Click at tile (2, 3) on map $B0 inside Special Overworld east block at 0.5x.
  const ImVec2 b0_origin = unified.MapOrigin(0xB0);  // (4128, 3072)
  const ImVec2 canvas_pt(b0_origin.x + 40.0f, b0_origin.y + 56.0f);
  const ImVec2 origin(100.0f, 50.0f);
  const ImVec2 scroll(-20.0f, -10.0f);
  constexpr float scale = 0.5f;
  const ImVec2 screen_pos(origin.x + scroll.x + canvas_pt.x * scale,
                          origin.y + scroll.y + canvas_pt.y * scale);

  const auto target = ResolveOverworldContextTarget(
      unified, /*current_world=*/0, /*game_state=*/1, screen_pos, origin,
      scroll, scale, zelda3::kExpandedMapCount);
  ASSERT_TRUE(target.has_value());
  EXPECT_EQ(target->world, 2);
  EXPECT_EQ(target->map_id, 0xB0);
  EXPECT_FLOAT_EQ(target->world_position.x, 40.0f);
  EXPECT_FLOAT_EQ(target->world_position.y, 3072.0f + 56.0f);
}

OverworldCanvasLayout Unified(OverworldWorldVisibility visibility) {
  return OverworldCanvasLayout(OverworldCanvasLayoutMode::kUnified, visibility);
}

// Representative screens: LW $07, Abyss $45, Special $82, Lyra tail $A0 and $B0.
constexpr int kSampleMaps[] = {0x07, 0x45, 0x82, 0xA0, 0xB0, 0xBF};

TEST(OverworldCanvasLayoutTest, EmptyVisibilityMaskShowsEveryWorld) {
  const auto visibility = OverworldWorldVisibility::FromMask(0);
  EXPECT_EQ(visibility, OverworldWorldVisibility::All());
  EXPECT_EQ(visibility.Mask(), OverworldWorldVisibility::kAllMask);
  EXPECT_EQ(visibility.WithWorld(0, false).Mask(),
            OverworldWorldVisibility::kDarkBit |
                OverworldWorldVisibility::kSpecialBit);
  const auto only_light =
      OverworldWorldVisibility::FromMask(OverworldWorldVisibility::kLightBit);
  EXPECT_EQ(only_light.WithWorld(0, false), only_light);
  EXPECT_EQ(only_light.Count(), 1);
}

TEST(OverworldCanvasLayoutTest, UnifiedVisibilityPacksOriginsAndHitTests) {
  struct Case {
    const char* name;
    int mask;
    float width;
    float height;
    // Expected block origins for worlds 0, 1, 2. Negative means off-canvas.
    float origin_x[3];
    float origin_y[3];
  };
  const float step =
      static_cast<float>(kOverworldWorldBlockPx + kUnifiedOverworldGutterPx);
  const Case cases[] = {
      {"LW",
       OverworldWorldVisibility::kLightBit,
       4096.0f,
       4096.0f,
       {0.0f, -1.0f, -1.0f},
       {0.0f, -1.0f, -1.0f}},
      {"LW+SW",
       OverworldWorldVisibility::kLightBit |
           OverworldWorldVisibility::kSpecialBit,
       8224.0f,
       4096.0f,
       {0.0f, -1.0f, step},
       {0.0f, -1.0f, 0.0f}},
      {"LW+Abyss",
       OverworldWorldVisibility::kLightBit | OverworldWorldVisibility::kDarkBit,
       8224.0f,
       4096.0f,
       {0.0f, step, -1.0f},
       {0.0f, 0.0f, -1.0f}},
      {"Abyss+SW",
       OverworldWorldVisibility::kDarkBit |
           OverworldWorldVisibility::kSpecialBit,
       8224.0f,
       4096.0f,
       {-1.0f, 0.0f, step},
       {-1.0f, 0.0f, 0.0f}},
      {"LW+Abyss+SW",
       OverworldWorldVisibility::kAllMask,
       8224.0f,
       8224.0f,
       {0.0f, 0.0f, step},
       {0.0f, step, 0.0f}},
  };

  for (const Case& expected : cases) {
    SCOPED_TRACE(expected.name);
    const auto visibility = OverworldWorldVisibility::FromMask(expected.mask);
    const OverworldCanvasLayout layout = Unified(visibility);
    EXPECT_FLOAT_EQ(layout.CanvasSize().x, expected.width);
    EXPECT_FLOAT_EQ(layout.CanvasSize().y, expected.height);
    EXPECT_FLOAT_EQ(layout.FitExtent(0, zelda3::kExpandedMapCount).x,
                    expected.width);
    EXPECT_FLOAT_EQ(layout.FitExtent(0, zelda3::kExpandedMapCount).y,
                    expected.height);
    EXPECT_EQ(layout.VisibleWorldCount(), visibility.Count());

    for (int world = 0; world < kOverworldWorldCount; ++world) {
      const ImVec2 origin = layout.BlockOrigin(world);
      if (expected.origin_x[world] < 0.0f) {
        EXPECT_FALSE(layout.IsWorldVisible(world));
        EXPECT_LT(origin.x, 0.0f);
        EXPECT_LT(origin.y, 0.0f);
        continue;
      }
      EXPECT_TRUE(layout.IsWorldVisible(world));
      EXPECT_FLOAT_EQ(origin.x, expected.origin_x[world]);
      EXPECT_FLOAT_EQ(origin.y, expected.origin_y[world]);
    }

    if (visibility.IsVisible(2)) {
      const ImVec2 tail = layout.LyraTailOrigin();
      EXPECT_FLOAT_EQ(tail.x, expected.origin_x[2]);
      EXPECT_FLOAT_EQ(tail.y, expected.origin_y[2] + 2048.0f);
    } else {
      EXPECT_LT(layout.LyraTailOrigin().x, 0.0f);
    }

    for (int map_id : kSampleMaps) {
      const int world = OverworldCanvasLayout::WorldForMap(map_id);
      const ImVec2 origin = layout.MapOrigin(map_id);
      const ImVec2 probe(origin.x + 16.0f, origin.y + 16.0f);
      if (!visibility.IsVisible(world)) {
        EXPECT_LT(origin.x, 0.0f);
        EXPECT_FALSE(
            layout.MapAt(probe, 0, zelda3::kExpandedMapCount).has_value());
        continue;
      }
      const ImVec2 local = OverworldCanvasLayout::SingleMapOrigin(map_id);
      EXPECT_FLOAT_EQ(origin.x, expected.origin_x[world] + local.x);
      EXPECT_FLOAT_EQ(origin.y, expected.origin_y[world] + local.y);
      const auto resolved =
          layout.MapAt(ImVec2(origin.x + 256.0f, origin.y + 256.0f),
                       /*current_world=*/0, zelda3::kExpandedMapCount);
      ASSERT_TRUE(resolved.has_value()) << "map_id=" << map_id;
      EXPECT_EQ(*resolved, map_id);
    }

    // The 32px gutter between side-by-side blocks is not a map.
    if (visibility.Count() >= 2) {
      EXPECT_FALSE(
          layout.MapAt(ImVec2(4100.0f, 100.0f), 0, zelda3::kExpandedMapCount)
              .has_value());
    }
    // Nothing lives below a one-row packing, including the old Dark World slot.
    if (visibility.Count() < 3) {
      EXPECT_FALSE(
          layout.MapAt(ImVec2(100.0f, 4128.0f), 0, zelda3::kExpandedMapCount)
              .has_value());
    }
  }
}

TEST(OverworldCanvasLayoutTest, TwoWorldPackingDoesNotReuseTheHiddenWorldSlot) {
  const OverworldCanvasLayout light_and_abyss = Unified(
      OverworldWorldVisibility::FromMask(OverworldWorldVisibility::kLightBit |
                                         OverworldWorldVisibility::kDarkBit));
  // The right-hand block is Abyss, not Special. Lyra $A0 must not resolve here.
  EXPECT_EQ(light_and_abyss.MapAt(ImVec2(4128.0f + 16.0f, 2048.0f + 16.0f), 0,
                                  zelda3::kExpandedMapCount),
            0x60);
  EXPECT_EQ(light_and_abyss.MapAt(ImVec2(4128.0f + 16.0f, 16.0f), 0,
                                  zelda3::kExpandedMapCount),
            0x40);

  const OverworldCanvasLayout light_and_special =
      Unified(OverworldWorldVisibility::FromMask(
          OverworldWorldVisibility::kLightBit |
          OverworldWorldVisibility::kSpecialBit));
  EXPECT_EQ(light_and_special.MapAt(ImVec2(4128.0f + 16.0f, 2048.0f + 16.0f), 0,
                                    zelda3::kExpandedMapCount),
            0xA0);
  EXPECT_EQ(light_and_special.MapAt(ImVec2(4128.0f + 16.0f, 3072.0f + 16.0f), 0,
                                    zelda3::kExpandedMapCount),
            0xB0);

  const OverworldCanvasLayout abyss_and_special =
      Unified(OverworldWorldVisibility::FromMask(
          OverworldWorldVisibility::kDarkBit |
          OverworldWorldVisibility::kSpecialBit));
  EXPECT_EQ(abyss_and_special.MapAt(ImVec2(16.0f, 16.0f), 0,
                                    zelda3::kExpandedMapCount),
            0x40);
  EXPECT_EQ(abyss_and_special.MapAt(ImVec2(4128.0f + 16.0f, 3584.0f + 16.0f), 0,
                                    zelda3::kExpandedMapCount),
            0xB8);
}

TEST(OverworldCanvasLayoutTest, UnifiedMinZoomReachesTheFloorForVisibleWorlds) {
  const ImVec2 tiny(80.0f, 60.0f);
  const OverworldCanvasLayout all = Unified(OverworldWorldVisibility::All());
  const OverworldCanvasLayout light_only = Unified(
      OverworldWorldVisibility::FromMask(OverworldWorldVisibility::kLightBit));
  EXPECT_FLOAT_EQ(all.MinZoom(tiny, 0, zelda3::kExpandedMapCount),
                  kUnifiedOverworldMinZoomFloor);
  EXPECT_FLOAT_EQ(light_only.MinZoom(tiny, 0, zelda3::kExpandedMapCount),
                  kUnifiedOverworldMinZoomFloor);
  EXPECT_GE(all.FitScale(tiny, 0, zelda3::kExpandedMapCount),
            kUnifiedOverworldMinZoomFloor);
  EXPECT_GE(light_only.FitScale(tiny, 0, zelda3::kExpandedMapCount),
            kUnifiedOverworldMinZoomFloor);

  // A two-world row is 4096px tall, so fit is limited by the 8224px width.
  const OverworldCanvasLayout light_and_special =
      Unified(OverworldWorldVisibility::FromMask(
          OverworldWorldVisibility::kLightBit |
          OverworldWorldVisibility::kSpecialBit));
  const ImVec2 viewport(900.0f, 700.0f);
  const float fit =
      light_and_special.FitScale(viewport, 0, zelda3::kExpandedMapCount);
  EXPECT_LE(fit * 8224.0f, viewport.x + 0.01f);
  EXPECT_LE(fit * 4096.0f, viewport.y + 0.01f);
  EXPECT_GT(fit * 8224.0f, viewport.y);
}

TEST(OverworldCanvasLayoutTest,
     SplitViewLayoutUsesSingleWorldExtentAndReachesLowFitZoom) {
  const OverworldCanvasLayout layout(OverworldCanvasLayoutMode::kSplitView);
  EXPECT_TRUE(layout.IsSplitView());
  EXPECT_FALSE(layout.IsSingleWorld());
  EXPECT_FALSE(layout.IsUnified());
  EXPECT_FLOAT_EQ(layout.CanvasSize().x,
                  static_cast<float>(kOverworldWorldBlockPx));
  EXPECT_FLOAT_EQ(layout.CanvasSize().y,
                  static_cast<float>(kOverworldWorldBlockPx));
  EXPECT_FLOAT_EQ(layout.BlockOrigin(0).x, 0.0f);
  EXPECT_FLOAT_EQ(layout.BlockOrigin(2).x, 0.0f);
  const float min_zoom =
      layout.MinZoom(ImVec2(480.0f, 360.0f), 0, zelda3::kExpandedMapCount);
  EXPECT_LT(min_zoom, kOverworldMinZoom);
  EXPECT_GE(min_zoom, kUnifiedOverworldMinZoomFloor);
}

TEST(OverworldSplitViewStateTest,
     DefaultsAndFirstEnterKeepRightSpecialWorldPaired) {
  OverworldSplitViewState state;
  EXPECT_FALSE(state.initialized());
  EXPECT_EQ(state.active_pane(), OverworldSplitPane::kLeft);
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(state.PaneMap(OverworldSplitPane::kLeft), 0x00);
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_EQ(state.PaneMap(OverworldSplitPane::kRight), 0x80);
  EXPECT_FLOAT_EQ(state.split_ratio(), kDefaultSplitViewRatio);
  EXPECT_FALSE(state.link_zoom());
  EXPECT_TRUE(state.IsLightSpecialPreset());
  EXPECT_FALSE(state.IsDarkSpecialPreset());

  // Entering from Light World preserves the current map on Left while pairing
  // Special World ($80) on Right.
  state.InitializeOnFirstEnter(/*current_world=*/0, /*current_map=*/0x15,
                               zelda3::kExpandedMapCount,
                               /*current_zoom=*/1.25f);
  EXPECT_TRUE(state.initialized());
  EXPECT_EQ(state.active_pane(), OverworldSplitPane::kLeft);
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(state.PaneMap(OverworldSplitPane::kLeft), 0x15);
  EXPECT_FLOAT_EQ(state.PaneZoom(OverworldSplitPane::kLeft), 1.25f);
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_EQ(state.PaneMap(OverworldSplitPane::kRight), 0x80);
  EXPECT_FLOAT_EQ(state.PaneZoom(OverworldSplitPane::kRight), 1.25f);
  EXPECT_TRUE(state.IsLightSpecialPreset());

  // Second entry does not clobber already-parked split panes.
  state.InitializeOnFirstEnter(/*current_world=*/2, /*current_map=*/0x88,
                               zelda3::kExpandedMapCount,
                               /*current_zoom=*/0.5f);
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(state.PaneMap(OverworldSplitPane::kLeft), 0x15);

  // Entering from Dark World keeps the default LW | SW pairing.
  OverworldSplitViewState from_dark;
  from_dark.InitializeOnFirstEnter(/*current_world=*/1, /*current_map=*/0x45,
                                   zelda3::kExpandedMapCount, 1.0f);
  EXPECT_EQ(from_dark.active_pane(), OverworldSplitPane::kLeft);
  EXPECT_EQ(from_dark.PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(from_dark.PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_TRUE(from_dark.IsLightSpecialPreset());

  // Entering while currently viewing Special World highlights the Right pane
  // alongside Light World on the Left rather than showing SW | SW.
  OverworldSplitViewState from_special;
  from_special.InitializeOnFirstEnter(/*current_world=*/2, /*current_map=*/0x85,
                                      zelda3::kExpandedMapCount, 1.0f);
  EXPECT_EQ(from_special.active_pane(), OverworldSplitPane::kRight);
  EXPECT_EQ(from_special.PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(from_special.PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_EQ(from_special.PaneMap(OverworldSplitPane::kRight), 0x85);
}

TEST(OverworldSplitViewStateTest,
     WorldSwitchPreservesLocalOffsetAndClampsSpecialWorld) {
  OverworldSplitViewState state;
  ASSERT_TRUE(state.SetPaneMap(OverworldSplitPane::kLeft, 0x12,
                               zelda3::kExpandedMapCount));
  ASSERT_TRUE(state.SetPaneWorld(OverworldSplitPane::kLeft, 1,
                                 zelda3::kExpandedMapCount));
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kLeft), 1);
  EXPECT_EQ(state.PaneMap(OverworldSplitPane::kLeft), 0x52);

  // Local offset 0x35 exceeds vanilla 160-map Special World capacity (0x80-0x9F),
  // so switching to SW clamps cleanly inside [0x80, 0x9F].
  ASSERT_TRUE(state.SetPaneMap(OverworldSplitPane::kLeft, 0x35,
                               zelda3::kNumOverworldMaps));
  ASSERT_TRUE(state.SetPaneWorld(OverworldSplitPane::kLeft, 2,
                                 zelda3::kNumOverworldMaps));
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kLeft), 2);
  EXPECT_EQ(state.PaneMap(OverworldSplitPane::kLeft),
            zelda3::kNumOverworldMaps - 1);

  // Normalize resets out-of-range maps back to the pane world's start map when
  // switching down from expanded ROMs.
  ASSERT_TRUE(state.SetPaneMap(OverworldSplitPane::kRight, 0xA8,
                               zelda3::kExpandedMapCount));
  state.Normalize(zelda3::kNumOverworldMaps);
  EXPECT_EQ(state.PaneMap(OverworldSplitPane::kRight), 0x80);
}

TEST(OverworldSplitViewStateTest,
     PresetsRatioClampingZoomLinkAndFindPaneRoutingWork) {
  OverworldSplitViewState state;
  state.ApplyPresetDarkSpecial(zelda3::kExpandedMapCount);
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kLeft), 1);
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_TRUE(state.IsDarkSpecialPreset());

  state.ApplyPresetLightSpecial(zelda3::kExpandedMapCount);
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kLeft), 0);
  EXPECT_EQ(state.PaneWorld(OverworldSplitPane::kRight), 2);
  EXPECT_TRUE(state.IsLightSpecialPreset());

  state.SetSplitRatio(0.05f);
  EXPECT_FLOAT_EQ(state.split_ratio(), kMinSplitViewRatio);
  state.SetSplitRatio(0.95f);
  EXPECT_FLOAT_EQ(state.split_ratio(), kMaxSplitViewRatio);

  // Unlinked zoom keeps Left and Right independent.
  state.SetPaneZoom(OverworldSplitPane::kLeft, 1.75f);
  state.SetPaneZoom(OverworldSplitPane::kRight, 0.75f);
  EXPECT_FLOAT_EQ(state.PaneZoom(OverworldSplitPane::kLeft), 1.75f);
  EXPECT_FLOAT_EQ(state.PaneZoom(OverworldSplitPane::kRight), 0.75f);

  // Enabling link_zoom synchronizes future updates from the active/source pane.
  state.SetActivePane(OverworldSplitPane::kLeft);
  state.SetLinkZoom(true);
  EXPECT_FLOAT_EQ(state.PaneZoom(OverworldSplitPane::kRight), 1.75f);
  state.SetPaneZoom(OverworldSplitPane::kRight, 2.25f);
  EXPECT_FLOAT_EQ(state.PaneZoom(OverworldSplitPane::kLeft), 2.25f);

  // FindPaneForWorld returns matching pane and prefers active_pane when both match.
  EXPECT_EQ(state.FindPaneForWorld(0), OverworldSplitPane::kLeft);
  EXPECT_EQ(state.FindPaneForWorld(2), OverworldSplitPane::kRight);
  EXPECT_EQ(state.FindPaneForWorld(1), std::nullopt);
  ASSERT_TRUE(state.SetPaneWorld(OverworldSplitPane::kRight, 0));
  state.SetActivePane(OverworldSplitPane::kRight);
  EXPECT_EQ(state.FindPaneForWorld(0), OverworldSplitPane::kRight);
}

}  // namespace
}  // namespace yaze::editor
