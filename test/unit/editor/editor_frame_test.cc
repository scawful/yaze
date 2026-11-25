#include "app/editor/shell/editor_frame.h"

#include <filesystem>
#include <system_error>
#include <vector>

#include "app/editor/system/session/user_settings.h"
#include "gtest/gtest.h"
#include "unique_temp_path.h"

namespace yaze::editor {
namespace {

std::vector<EditorViewStackInput> MakeSpecs(bool fill_middle = true) {
  return {
      {.open = true, .fill = false, .preferred_em = 10.0f, .min_em = 4.0f},
      {.open = true,
       .fill = fill_middle,
       .preferred_em = 12.0f,
       .min_em = 6.0f},
      {.open = true, .fill = false, .preferred_em = 8.0f, .min_em = 3.0f},
  };
}

TEST(EditorFrameTest, KeepsPreferredAndFillsRemainingSpace) {
  const auto layout = ResolveEditorViewStackHeights(MakeSpecs(true), 1000.0f,
                                                    10.0f, 20.0f, 4.0f);
  ASSERT_EQ(layout.heights_px.size(), 3u);
  EXPECT_FLOAT_EQ(layout.heights_px[0], 100.0f);
  EXPECT_FLOAT_EQ(layout.heights_px[2], 80.0f);
  // 1000 - 3*20 (headers) - 2*4 (splitters) - 180 = 752.
  EXPECT_FLOAT_EQ(layout.heights_px[1], 752.0f);
  EXPECT_FALSE(layout.needs_scroll);
}

TEST(EditorFrameTest, TightHeightRequestsScrollInsteadOfSilentOverflow) {
  const auto layout = ResolveEditorViewStackHeights(MakeSpecs(true), 160.0f,
                                                    10.0f, 20.0f, 4.0f);
  // Minimum bodies = 40 + 60 + 30 = 130, fixed = 68 -> 198 > 160.
  EXPECT_FLOAT_EQ(layout.heights_px[0], 40.0f);
  EXPECT_FLOAT_EQ(layout.heights_px[1], 60.0f);
  EXPECT_FLOAT_EQ(layout.heights_px[2], 30.0f);
  EXPECT_TRUE(layout.needs_scroll);
  EXPECT_GT(layout.content_height_px, 160.0f);
}

TEST(EditorFrameTest, GuardsNonPositiveEmHeight) {
  const auto layout =
      ResolveEditorViewStackHeights(MakeSpecs(true), 400.0f, 0.0f, 20.0f, 4.0f);
  EXPECT_FALSE(layout.needs_scroll);
  EXPECT_GE(layout.heights_px[1], 6.0f);
}

TEST(EditorFrameTest, SplitterDragTransfersHeightBelowFillWithoutPushingFill) {
  std::vector<EditorViewStackInput> specs = {
      {.open = true, .fill = true, .preferred_em = 10.0f, .min_em = 5.0f},
      {.open = true, .fill = false, .preferred_em = 10.0f, .min_em = 3.0f},
      {.open = true, .fill = false, .preferred_em = 8.0f, .min_em = 3.0f},
  };
  const float before_sum = specs[1].preferred_em + specs[2].preferred_em;
  EXPECT_TRUE(ApplyEditorStackSplitterDrag(specs, /*splitter_after_index=*/1,
                                           /*delta_em=*/2.5f));
  EXPECT_FLOAT_EQ(specs[0].preferred_em, 10.0f);
  EXPECT_FLOAT_EQ(specs[1].preferred_em, 12.5f);
  EXPECT_FLOAT_EQ(specs[2].preferred_em, 5.5f);
  EXPECT_FLOAT_EQ(specs[1].preferred_em + specs[2].preferred_em, before_sum);
}

TEST(EditorFrameTest, StateMovesHidesAndResetsViews) {
  std::vector<EditorViewSpec> views = {
      {.id = "rooms",
       .title = "Rooms",
       .default_side = EditorFrameSide::kLeft,
       .preferred_em = 12.0f},
      {.id = "props",
       .title = "Properties",
       .default_side = EditorFrameSide::kRight,
       .preferred_em = 9.0f},
  };
  EditorFrameState state;
  state.EnsureViewsInitialized(views);
  EXPECT_EQ(state.views.at("rooms").side, EditorFrameSide::kLeft);
  EXPECT_TRUE(state.SetViewSide("rooms", EditorFrameSide::kRight));
  EXPECT_EQ(state.views.at("rooms").side, EditorFrameSide::kRight);
  EXPECT_TRUE(state.SetViewVisible("props", false));
  EXPECT_FALSE(state.views.at("props").visible);

  state.ResetLayout(views, 17.5f, 24.0f);
  EXPECT_FLOAT_EQ(state.left_width_em, 17.5f);
  EXPECT_FLOAT_EQ(state.right_width_em, 24.0f);
  EXPECT_EQ(state.views.at("rooms").side, EditorFrameSide::kLeft);
  EXPECT_TRUE(state.views.at("props").visible);
}

TEST(EditorFrameTest, SidebarWidthsScaleWithEmHeightAndProtectCenter) {
  EditorFrameConfig config;
  config.min_sidebar_width_em = 14.0f;
  config.max_sidebar_width_em = 36.0f;
  EditorFrameState state;
  state.left_width_em = 20.0f;
  state.right_width_em = 25.0f;

  const auto scale1 = ResolveEditorFrameSidebarWidthsPx(
      config, state, 1600.0f, /*em_px=*/13.0f, 12.0f, true, true);
  const auto scale2 = ResolveEditorFrameSidebarWidthsPx(
      config, state, 3200.0f, /*em_px=*/26.0f, 24.0f, true, true);
  EXPECT_FLOAT_EQ(scale1.left_px, 260.0f);
  EXPECT_FLOAT_EQ(scale1.right_px, 325.0f);
  EXPECT_FLOAT_EQ(scale2.left_px, 520.0f);
  EXPECT_FLOAT_EQ(scale2.right_px, 650.0f);

  // Tight window clamps pixels safely without mutating the saved em values.
  const auto tight = ResolveEditorFrameSidebarWidthsPx(
      config, state, 900.0f, /*em_px=*/20.0f, 12.0f, true, true);
  EXPECT_GE(tight.center_px, 20.0f * 16.0f);
  EXPECT_GE(tight.max_left_px, tight.min_side_px);
  EXPECT_GE(tight.max_right_px, tight.min_side_px);
  EXPECT_FLOAT_EQ(state.left_width_em, 20.0f);
  EXPECT_FLOAT_EQ(state.right_width_em, 25.0f);
}

TEST(EditorFrameTest, UserSettingsRoundTripsEditorFrames) {
  const auto path = test::UniqueTempPath("editor_frames_settings", ".json");
  std::error_code ec;
  std::filesystem::remove(path, ec);

  {
    UserSettings settings;
    settings.SetSettingsFilePathForTesting(path.string());
    UserSettings::Preferences::EditorFrameSavedState frame;
    frame.left_width_em = 19.5f;
    frame.right_width_em = 26.0f;
    frame.show_left = false;
    frame.show_right = true;
    frame.views["rooms"] = {.side = 1,
                            .open = false,
                            .visible = true,
                            .preferred_em = 14.5f,
                            .order = 2};
    settings.prefs().editor_frames["dungeon"] = frame;
    ASSERT_TRUE(settings.Save().ok());
  }

  {
    UserSettings reloaded;
    reloaded.SetSettingsFilePathForTesting(path.string());
    ASSERT_TRUE(reloaded.Load().ok());
    ASSERT_EQ(reloaded.prefs().editor_frames.count("dungeon"), 1u);
    const auto& frame = reloaded.prefs().editor_frames.at("dungeon");
    EXPECT_FLOAT_EQ(frame.left_width_em, 19.5f);
    EXPECT_FLOAT_EQ(frame.right_width_em, 26.0f);
    EXPECT_FALSE(frame.show_left);
    EXPECT_TRUE(frame.show_right);
    ASSERT_EQ(frame.views.count("rooms"), 1u);
    EXPECT_EQ(frame.views.at("rooms").side, 1);
    EXPECT_FALSE(frame.views.at("rooms").open);
    EXPECT_TRUE(frame.views.at("rooms").visible);
    EXPECT_FLOAT_EQ(frame.views.at("rooms").preferred_em, 14.5f);
    EXPECT_EQ(frame.views.at("rooms").order, 2);
  }

  std::filesystem::remove(path, ec);
}

TEST(EditorFrameTest, MoveViewUpAndDownReorderWithinSide) {
  std::vector<EditorViewSpec> views = {
      {.id = "matrix",
       .title = "Matrix",
       .default_side = EditorFrameSide::kLeft},
      {.id = "dungeons",
       .title = "Dungeons",
       .default_side = EditorFrameSide::kLeft},
      {.id = "entrances",
       .title = "Entrances",
       .default_side = EditorFrameSide::kLeft},
  };
  EditorFrameState state;
  state.EnsureViewsInitialized(views);
  EXPECT_EQ(state.OrderedViewIds(EditorFrameSide::kLeft),
            (std::vector<std::string>{"matrix", "dungeons", "entrances"}));

  EXPECT_FALSE(state.MoveViewUp("matrix"));
  EXPECT_FALSE(state.MoveViewDown("entrances"));

  EXPECT_TRUE(state.MoveViewDown("matrix"));
  EXPECT_EQ(state.OrderedViewIds(EditorFrameSide::kLeft),
            (std::vector<std::string>{"dungeons", "matrix", "entrances"}));

  EXPECT_TRUE(state.MoveViewUp("entrances"));
  EXPECT_EQ(state.OrderedViewIds(EditorFrameSide::kLeft),
            (std::vector<std::string>{"dungeons", "entrances", "matrix"}));

  // Hidden intermediate view is skipped by one-step visible moves.
  EXPECT_TRUE(state.SetViewVisible("entrances", false));
  EXPECT_TRUE(state.MoveViewUp("matrix"));
  EXPECT_EQ(state.OrderedViewIds(EditorFrameSide::kLeft, true),
            (std::vector<std::string>{"matrix", "dungeons"}));
}

TEST(EditorFrameTest, MoveViewBeforeReordersWithinAndAcrossSides) {
  std::vector<EditorViewSpec> views = {
      {.id = "matrix",
       .title = "Matrix",
       .default_side = EditorFrameSide::kLeft},
      {.id = "dungeons",
       .title = "Dungeons",
       .default_side = EditorFrameSide::kLeft},
      {.id = "room_props",
       .title = "Room properties",
       .default_side = EditorFrameSide::kRight},
      {.id = "place",
       .title = "Place",
       .default_side = EditorFrameSide::kRight},
  };
  EditorFrameState state;
  state.EnsureViewsInitialized(views);

  // Same-side before first view.
  EXPECT_TRUE(
      state.MoveViewBefore("dungeons", EditorFrameSide::kLeft, "matrix"));
  EXPECT_EQ(state.OrderedViewIds(EditorFrameSide::kLeft),
            (std::vector<std::string>{"dungeons", "matrix"}));
  // No-op when already immediately before target.
  EXPECT_FALSE(
      state.MoveViewBefore("dungeons", EditorFrameSide::kLeft, "matrix"));

  // Cross-side before specific view.
  EXPECT_TRUE(
      state.MoveViewBefore("room_props", EditorFrameSide::kLeft, "matrix"));
  EXPECT_EQ(state.OrderedViewIds(EditorFrameSide::kLeft),
            (std::vector<std::string>{"dungeons", "room_props", "matrix"}));
  EXPECT_EQ(state.OrderedViewIds(EditorFrameSide::kRight),
            (std::vector<std::string>{"place"}));

  // Append to tail when target is empty.
  EXPECT_TRUE(state.MoveViewBefore("dungeons", EditorFrameSide::kRight, ""));
  EXPECT_EQ(state.OrderedViewIds(EditorFrameSide::kRight),
            (std::vector<std::string>{"place", "dungeons"}));
  EXPECT_EQ(state.OrderedViewIds(EditorFrameSide::kLeft),
            (std::vector<std::string>{"room_props", "matrix"}));
}

TEST(EditorFrameTest, SettingsHelpersRoundTripOrderAndLayout) {
  const auto path = test::UniqueTempPath("editor_frames_helpers", ".json");
  std::error_code ec;
  std::filesystem::remove(path, ec);

  std::vector<EditorViewSpec> views = {
      {.id = "matrix",
       .title = "Matrix",
       .default_side = EditorFrameSide::kLeft,
       .preferred_em = 16.0f},
      {.id = "dungeons",
       .title = "Dungeons",
       .default_side = EditorFrameSide::kLeft,
       .preferred_em = 14.0f},
      {.id = "room_props",
       .title = "Room properties",
       .default_side = EditorFrameSide::kRight,
       .preferred_em = 15.0f},
  };

  {
    UserSettings settings;
    settings.SetSettingsFilePathForTesting(path.string());
    EditorFrameState state;
    EXPECT_FALSE(
        LoadEditorFrameStateFromSettings(settings, "dungeon", views, &state));
    state.left_width_em = 20.5f;
    state.right_width_em = 24.5f;
    state.show_right = false;
    state.MoveViewBefore("room_props", EditorFrameSide::kLeft, "matrix");
    state.views["dungeons"].open = false;
    state.views["dungeons"].preferred_em = 11.25f;
    SaveEditorFrameStateToSettings(&settings, "dungeon", state);
    ASSERT_TRUE(settings.Save().ok());
  }

  {
    UserSettings reloaded;
    reloaded.SetSettingsFilePathForTesting(path.string());
    ASSERT_TRUE(reloaded.Load().ok());
    EditorFrameState loaded;
    EXPECT_TRUE(
        LoadEditorFrameStateFromSettings(reloaded, "dungeon", views, &loaded));
    EXPECT_FLOAT_EQ(loaded.left_width_em, 20.5f);
    EXPECT_FLOAT_EQ(loaded.right_width_em, 24.5f);
    EXPECT_TRUE(loaded.show_left);
    EXPECT_FALSE(loaded.show_right);
    EXPECT_EQ(loaded.OrderedViewIds(EditorFrameSide::kLeft),
              (std::vector<std::string>{"room_props", "matrix", "dungeons"}));
    EXPECT_FALSE(loaded.views.at("dungeons").open);
    EXPECT_FLOAT_EQ(loaded.views.at("dungeons").preferred_em, 11.25f);
  }

  std::filesystem::remove(path, ec);
}

}  // namespace
}  // namespace yaze::editor
