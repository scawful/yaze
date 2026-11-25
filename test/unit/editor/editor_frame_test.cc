#include "app/editor/shell/editor_frame.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_scratch_asset.h"
#include "app/editor/graphics/palette_controls_panel.h"
#include "app/editor/graphics/project_graphics_assets_panel.h"
#include "app/editor/graphics/ui/image_import/image_import_view.h"
#include "app/editor/graphics/ui/usage/usage_preview_view.h"
#include "app/editor/hack/workflow/hack_workflow_backend.h"
#include "app/editor/oracle/panels/oracle_validation_panel.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/registry/undo_manager.h"
#include "app/editor/system/session/user_settings.h"
#include "app/gfx/resource/arena.h"
#include "app/gui/automation/widget_id_registry.h"
#include "core/project.h"
#include "gtest/gtest.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "unique_temp_path.h"
#include "util/indexed_png.h"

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

struct GeometryAuditPoint {
  const char* label;
  float pane_width_px;
  float ui_scale;
};

class MockValidationBackend final : public workflow::HackWorkflowBackend,
                                    public workflow::ValidationCapability {
 public:
  std::string GetBackendId() const override { return "oracle"; }

  core::HackManifest* ResolveManifest(
      project::YazeProject* /*project*/) const override {
    return nullptr;
  }

  oracle_validation::OracleRunResult RunValidation(
      oracle_validation::RunMode mode,
      const oracle_validation::SmokeOptions& /*smoke_options*/,
      const oracle_validation::PreflightOptions& /*preflight_options*/,
      Rom* /*rom_context*/) const override {
    oracle_validation::OracleRunResult result;
    result.mode = mode;
    return result;
  }
};

util::PngImage MakeMatrixStripPng() {
  constexpr int kWidth = 128;
  constexpr int kArtHeight = 16;
  constexpr uint8_t kColors[8][4] = {
      {255, 255, 255, 255}, {248, 248, 248, 255}, {176, 184, 48, 255},
      {176, 96, 40, 255},   {240, 160, 104, 255}, {40, 40, 40, 255},
      {240, 120, 128, 255}, {184, 64, 72, 255},
  };
  util::PngImage png;
  png.width = kWidth;
  png.height = kArtHeight + 8;
  png.indexed = false;
  png.rgba.assign(static_cast<size_t>(png.width) * png.height * 4, 0);
  auto put = [&](int x, int y, int idx) {
    const size_t at = (static_cast<size_t>(y) * png.width + x) * 4;
    for (int c = 0; c < 4; ++c) {
      png.rgba[at + c] = kColors[idx][c];
    }
  };
  for (int y = 0; y < kArtHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      put(x, y, (x + y) % 8);
    }
  }
  for (int y = kArtHeight; y < png.height; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      put(x, y, (x / 8) % 8);
    }
  }
  return png;
}

void AcknowledgeImGuiTextures() {
  ImDrawData* draw_data = ImGui::GetDrawData();
  if (draw_data == nullptr || draw_data->Textures == nullptr) {
    return;
  }
  for (ImTextureData* tex : *draw_data->Textures) {
    if (tex->Status == ImTextureStatus_WantCreate) {
      tex->SetTexID(static_cast<ImTextureID>(0x4321));
      tex->SetStatus(ImTextureStatus_OK);
    } else if (tex->Status == ImTextureStatus_WantUpdates) {
      tex->SetStatus(ImTextureStatus_OK);
    }
  }
}

void AuditGeometryCase(const std::string& label, ImGuiContext* ctx,
                       float host_width_px, float host_height_px,
                       float ui_scale, bool enforce_no_horizontal_scroll,
                       bool check_body_children,
                       const std::function<void()>& draw_fn) {
  SCOPED_TRACE(label);
  ASSERT_NE(ctx, nullptr);

  ImGuiIO& io = ImGui::GetIO();
  io.DisplaySize = ImVec2(std::max(1280.0f, host_width_px + 64.0f),
                          std::max(900.0f, host_height_px + 64.0f));
  io.DeltaTime = 1.0f / 60.0f;

  // Render three frames so ImGui vertical-scrollbar activation (frame 0 -> 1)
  // and post-scrollbar ContentSize.x / ScrollMax.x settle cleanly.
  const std::string host_id = absl::StrFormat("GeometryAuditHost_%s", label);
  for (int frame = 0; frame < 3; ++frame) {
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::GetStyle() = ImGuiStyle();
    ImGui::GetStyle().FontScaleMain = ui_scale;
    ImGui::GetStyle().ScaleAllSizes(ui_scale);

    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(8.0f, 8.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(
        ImVec2(host_width_px + 32.0f, host_height_px + 32.0f),
        ImGuiCond_Always);
    ASSERT_TRUE(ImGui::Begin(
        "GeometryAuditOuter", nullptr,
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove));

    const bool child_visible = ImGui::BeginChild(
        host_id.c_str(), ImVec2(host_width_px, host_height_px),
        ImGuiChildFlags_None, ImGuiWindowFlags_None);
    ImGuiWindow* host = ImGui::GetCurrentWindow();
    ASSERT_NE(host, nullptr);
    EXPECT_EQ(host->Flags & ImGuiWindowFlags_AlwaysAutoResize, 0);

    const int style_vars_before = ctx->StyleVarStack.Size;
    const int colors_before = ctx->ColorStack.Size;
    const int windows_before = ctx->CurrentWindowStack.Size;
    const int popups_before = ctx->BeginPopupStack.Size;

    if (child_visible) {
      draw_fn();
    }

    EXPECT_EQ(ctx->StyleVarStack.Size, style_vars_before) << "StyleVar leak";
    EXPECT_EQ(ctx->ColorStack.Size, colors_before) << "ColorStack leak";
    EXPECT_EQ(ctx->CurrentWindowStack.Size, windows_before)
        << "WindowStack leak";
    EXPECT_EQ(ctx->BeginPopupStack.Size, popups_before) << "PopupStack leak";

    ImGui::EndChild();
    ImGui::End();
    ImGui::Render();
    AcknowledgeImGuiTextures();

    if (frame == 2 && enforce_no_horizontal_scroll) {
      EXPECT_LE(host->ScrollMax.x, 1.0f)
          << label << " ContentSize.x=" << host->ContentSize.x
          << " InnerRect.Width=" << host->InnerRect.GetWidth();
    }
    if (frame == 2 && check_body_children) {
      for (ImGuiWindow* w : ctx->Windows) {
        if (w == nullptr || !w->Active) {
          continue;
        }
        if ((w->Flags & ImGuiWindowFlags_HorizontalScrollbar) == 0 &&
            std::string(w->Name).find("/##body") != std::string::npos) {
          EXPECT_LE(w->ScrollMax.x, 1.0f)
              << label << " child=" << w->Name
              << " ContentSize.x=" << w->ContentSize.x
              << " InnerRect.Width=" << w->InnerRect.GetWidth();
        }
      }
    }
  }
}

TEST(EditorFrameTest, WindowGeometryAuditMatrixNoOverflowAndBalancedStacks) {
  ImGuiContext* previous_ctx = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ASSERT_NE(ctx, nullptr);
  ImGui::SetCurrentContext(ctx);

  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(2048.0f, 1024.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.ConfigInputTrickleEventQueue = false;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset |
                     ImGuiBackendFlags_RendererHasTextures;

  auto* previous_project = ContentRegistry::Context::current_project();
  auto* previous_backend = ContentRegistry::Context::hack_workflow_backend();

  const auto temp_dir =
      test::UniqueTempPath("editor_frame_geometry_matrix", "");
  std::error_code ec;
  std::filesystem::create_directories(temp_dir, ec);
  ASSERT_FALSE(ec);
  {
    std::ofstream bin(temp_dir / "matrix_sheet.4bpp", std::ios::binary);
    std::vector<char> zeros(4096, 0);
    bin.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
    ASSERT_TRUE(bin.good());
  }

  absl::Cleanup cleanup = [&] {
    ContentRegistry::Context::SetCurrentProject(previous_project);
    ContentRegistry::Context::SetHackWorkflowBackend(previous_backend);
    gfx::Arena::Get().ClearTextureQueue();
    gui::WidgetIdRegistry::Instance().Clear();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous_ctx);
    std::error_code rm_ec;
    std::filesystem::remove_all(temp_dir, rm_ec);
  };

  GraphicsEditorState state;
  UndoManager undo_manager;
  ImageImportView empty_import_view(&state, &undo_manager);
  ImageImportView loaded_import_view(&state, &undo_manager);
  loaded_import_view.LoadFromPngImage(MakeMatrixStripPng(), "matrix_donor.png",
                                      3);

  GraphicsScratchAsset scratch;
  scratch.id = 42;
  scratch.name = "MatrixScratch";
  scratch.source = "geometry_matrix";
  scratch.bpp = 4;
  scratch.pixels.assign(4096, 1);

  UsagePreviewView empty_usage_view(&state);
  UsagePreviewView assembled_usage_view(&state);
  assembled_usage_view.SetScratchAssetProvider(
      [&](uint64_t id) -> const GraphicsScratchAsset* {
        return id == scratch.id ? &scratch : nullptr;
      });

  PaletteControlsPanel palette_panel(&state);
  OracleValidationPanel oracle_panel;
  ProjectGraphicsAssetsPanel assets_panel;

  project::YazeProject project;
  project.name = "OracleGeometryMatrix";
  project.filepath = (temp_dir / "matrix.yaze").string();
  MockValidationBackend mock_backend;

  constexpr GeometryAuditPoint kMatrix[] = {
      {"260px@1.0x", 260.0f, 1.0f},
      {"260px@1.5x", 260.0f, 1.5f},
      {"320px@1.5x", 320.0f, 1.5f},
      {"420px@2.0x", 420.0f, 2.0f},
  };

  for (const auto& pt : kMatrix) {
    ContentRegistry::Context::SetCurrentProject(nullptr);
    ContentRegistry::Context::SetHackWorkflowBackend(nullptr);

    AuditGeometryCase(absl::StrFormat("ImageImportView/empty/%s", pt.label),
                      ctx, pt.pane_width_px, 600.0f, pt.ui_scale, true, false,
                      [&] { EXPECT_TRUE(empty_import_view.Update().ok()); });

    AuditGeometryCase(absl::StrFormat("ImageImportView/loaded/%s", pt.label),
                      ctx, pt.pane_width_px, 600.0f, pt.ui_scale, true, false,
                      [&] { EXPECT_TRUE(loaded_import_view.Update().ok()); });

    state.active_scratch_asset_id.reset();
    AuditGeometryCase(absl::StrFormat("UsagePreviewView/empty/%s", pt.label),
                      ctx, pt.pane_width_px, 600.0f, pt.ui_scale, true, false,
                      [&] { empty_usage_view.Draw(); });

    state.active_scratch_asset_id = scratch.id;
    assembled_usage_view.RequestAssembledTab();
    AuditGeometryCase(
        absl::StrFormat("UsagePreviewView/assembled/%s", pt.label), ctx,
        pt.pane_width_px, 600.0f, pt.ui_scale, true, false,
        [&] { assembled_usage_view.Draw(); });
    state.active_scratch_asset_id.reset();

    AuditGeometryCase(
        absl::StrFormat("OracleValidationPanel/disabled/%s", pt.label), ctx,
        pt.pane_width_px, 600.0f, pt.ui_scale, true, false, [&] {
          bool open = true;
          oracle_panel.Draw(&open);
        });

    ContentRegistry::Context::SetCurrentProject(&project);
    ContentRegistry::Context::SetHackWorkflowBackend(&mock_backend);

    AuditGeometryCase(
        absl::StrFormat("OracleValidationPanel/enabled/%s", pt.label), ctx,
        pt.pane_width_px, 600.0f, pt.ui_scale, true, false, [&] {
          bool open = true;
          oracle_panel.Draw(&open);
        });

    AuditGeometryCase(
        absl::StrFormat("ProjectGraphicsAssetsPanel/%s", pt.label), ctx,
        pt.pane_width_px, 600.0f, pt.ui_scale, true, false, [&] {
          bool open = true;
          assets_panel.Draw(&open);
        });

    // PaletteControlsPanel stays on stack-balance monitoring until Wave 2
    // adapts its unwrapped status text and fixed preset button strip.
    AuditGeometryCase(
        absl::StrFormat("PaletteControlsPanel/stack/%s", pt.label), ctx,
        pt.pane_width_px, 600.0f, pt.ui_scale, false, false, [&] {
          bool open = true;
          palette_panel.Draw(&open);
        });

    // Narrow center-only DrawEditorFrame at exact matrix pane width.
    AuditGeometryCase(absl::StrFormat("DrawEditorFrame/center/%s", pt.label),
                      ctx, pt.pane_width_px, 600.0f, pt.ui_scale, true, true,
                      [&] {
                        EditorFrameConfig config;
                        config.editor_id = "matrix_center";
                        config.automation_prefix = "MatrixCenter";
                        config.show_top_bar = false;
                        config.draw_center = [&] {
                          bool open = true;
                          oracle_panel.Draw(&open);
                        };
                        std::vector<EditorViewSpec> views;
                        EditorFrameState frame_state;
                        frame_state.show_left = false;
                        frame_state.show_right = false;
                        DrawEditorFrame(config, views, frame_state);
                      });

    // Full DrawEditorFrame with both sidebars sized to `pt.pane_width_px`.
    const float em_px = 13.0f * pt.ui_scale;
    const float side_em = pt.pane_width_px / std::max(em_px, 1.0f);
    const float center_reserve = std::max(em_px * 18.0f, 520.0f);
    const float workspace_w = pt.pane_width_px * 2.0f + center_reserve + 32.0f;
    AuditGeometryCase(
        absl::StrFormat("DrawEditorFrame/sidebars/%s", pt.label), ctx,
        workspace_w, 720.0f, pt.ui_scale, true, true, [&] {
          std::vector<EditorViewSpec> views = {
              {.id = "import",
               .title = "Image Import",
               .default_side = EditorFrameSide::kLeft,
               .open = true,
               .fill = true,
               .preferred_em = 18.0f,
               .min_em = 6.0f,
               .draw_body =
                   [&](float /*h*/) {
                     EXPECT_TRUE(loaded_import_view.Update().ok());
                   }},
              {.id = "assets",
               .title = "Project Graphics Assets",
               .default_side = EditorFrameSide::kLeft,
               .open = true,
               .fill = false,
               .preferred_em = 14.0f,
               .min_em = 5.0f,
               .draw_body =
                   [&](float /*h*/) {
                     bool open = true;
                     assets_panel.Draw(&open);
                   }},
              {.id = "usage",
               .title = "Usage Preview",
               .default_side = EditorFrameSide::kRight,
               .open = true,
               .fill = true,
               .preferred_em = 18.0f,
               .min_em = 6.0f,
               .draw_body = [&](float /*h*/) { empty_usage_view.Draw(); }},
              {.id = "validation",
               .title = "Oracle Validation",
               .default_side = EditorFrameSide::kRight,
               .open = true,
               .fill = false,
               .preferred_em = 14.0f,
               .min_em = 5.0f,
               .draw_body =
                   [&](float /*h*/) {
                     bool open = true;
                     oracle_panel.Draw(&open);
                   }},
          };
          EditorFrameConfig config;
          config.editor_id = "matrix_sidebars";
          config.automation_prefix = "MatrixSidebars";
          config.document_title = "Matrix Workspace";
          config.min_sidebar_width_em = std::min(14.0f, side_em);
          config.max_sidebar_width_em = std::max(36.0f, side_em + 4.0f);
          config.draw_center = [] {
            ImGui::TextDisabled("Canvas");
          };
          EditorFrameState frame_state;
          frame_state.left_width_em = side_em;
          frame_state.right_width_em = side_em;
          frame_state.show_left = true;
          frame_state.show_right = true;
          frame_state.EnsureViewsInitialized(views);
          DrawEditorFrame(config, views, frame_state);
        });
  }
}

}  // namespace
}  // namespace yaze::editor
