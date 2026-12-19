#include "app/editor/menu/status_bar.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "app/editor/editor_manager.h"
#include "app/gfx/backend/null_renderer.h"
#include "app/gui/automation/widget_id_registry.h"
#include "app/gui/core/theme_manager.h"
#include "editor_test_support.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze::editor {
namespace {

TEST(StatusBarContextTest,
     ActiveEditorAndDirtyScopeAreIndependentOfContributions) {
  StatusBar bar;

  bar.SetActiveEditor("Dungeon");
  bar.SetDirtyScope("Rooms+ROM");
  bar.SetCustomSegment("Room", "0x001");

  EXPECT_TRUE(bar.has_active_editor_for_test());
  EXPECT_EQ(bar.active_editor_for_test(), "Dungeon");
  EXPECT_TRUE(bar.has_dirty_scope_for_test());
  EXPECT_EQ(bar.dirty_scope_for_test(), "Rooms+ROM");

  // Editor contributions clear mode/custom only — context strip stays.
  bar.ClearEditorContributions();
  EXPECT_TRUE(bar.has_active_editor_for_test());
  EXPECT_TRUE(bar.has_dirty_scope_for_test());

  bar.ClearActiveEditor();
  bar.ClearDirtyScope();
  EXPECT_FALSE(bar.has_active_editor_for_test());
  EXPECT_FALSE(bar.has_dirty_scope_for_test());
}

TEST(StatusBarContextTest, SessionDisplayNameStoredForMultiSession) {
  StatusBar bar;
  bar.SetSessionInfo(1, 3, "Session 1 (oos168)");
  EXPECT_EQ(bar.session_display_name_for_test(), "Session 1 (oos168)");

  bar.SetSessionInfo(0, 1);
  EXPECT_TRUE(bar.session_display_name_for_test().empty());
}

TEST(StatusBarContextTest, EmptyLabelsClearSegments) {
  StatusBar bar;
  bar.SetActiveEditor("Overworld");
  bar.SetDirtyScope("Project");
  bar.SetActiveEditor("");
  bar.SetDirtyScope("");
  EXPECT_FALSE(bar.has_active_editor_for_test());
  EXPECT_FALSE(bar.has_dirty_scope_for_test());
}

class StatusBarContextClickTest : public ::testing::Test {
 protected:
  void SetUp() override {
    previous_context_ = ImGui::GetCurrentContext();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1000.0f, 600.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.AddMousePosEvent(-1000.0f, -1000.0f);
    bar_.SetEnabled(true);
    // These fixtures click the last-laid-out context chip, so keep the always-on
    // build-identity chip out of the right-hand layout.
    bar_.SetBuildIdentityChipVisible(false);
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    ImGui::SetCurrentContext(previous_context_);
  }

  void DrawFrame() {
    gui::WidgetIdRegistry::Instance().BeginFrame();
    ImGui::NewFrame();
    bar_.Draw();
    ImGui::Render();
    gui::WidgetIdRegistry::Instance().EndFrame();
  }

  ImVec2 WidgetCenter(const std::string& path) {
    auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(path);
    EXPECT_TRUE(info.has_value()) << "Missing widget: " << path;
    if (!info.has_value()) {
      return ImVec2(-1000.0f, -1000.0f);
    }
    EXPECT_TRUE(info->bounds.valid) << "Invalid bounds for: " << path;
    return ImVec2((info->bounds.min_x + info->bounds.max_x) * 0.5f,
                  (info->bounds.min_y + info->bounds.max_y) * 0.5f);
  }

  static ImGuiWindow* FindOpenPopupWindow() {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || ctx->OpenPopupStack.empty()) {
      return nullptr;
    }
    return ctx->OpenPopupStack.back().Window;
  }

  ImVec2 LastSegmentClickPoint() {
    const auto* window = ImGui::FindWindowByName("##StatusBar");
    EXPECT_NE(window, nullptr);
    if (!window) {
      return ImVec2(-1000.0f, -1000.0f);
    }
    // These fixtures draw no right-side contributions. ImGui's last laid-out
    // item is therefore the final context chip; use its right edge/line height
    // instead of hard-coding screen coordinates or exposing a production API.
    return ImVec2(
        window->DC.CursorPosPrevLine.x - 1.0f,
        window->DC.CursorPosPrevLine.y + window->DC.PrevLineSize.y * 0.5f);
  }

  void ShowContext(int& dirty_clicks, int& editor_clicks) {
    bar_.SetDirtyScope("ROM", {[&dirty_clicks]() { ++dirty_clicks; },
                               "Save pending ROM work"});
    DrawFrame();
    DrawFrame();
    dirty_point_ = LastSegmentClickPoint();

    bar_.SetActiveEditor(
        "Dungeon", {[&editor_clicks]() { ++editor_clicks; }, "Switch editor"});
    DrawFrame();
    editor_point_ = LastSegmentClickPoint();
  }

  void Click(const ImVec2& point) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(point.x, point.y);
    DrawFrame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    DrawFrame();
    DrawFrame();  // Holding must not repeat the callback.
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    DrawFrame();
  }

  StatusBar bar_;
  ImVec2 dirty_point_;
  ImVec2 editor_point_;

 private:
  ImGuiContext* previous_context_ = nullptr;
  ImGuiContext* context_ = nullptr;
};

TEST_F(StatusBarContextClickTest, StaysOnMainViewportWhenPanelsCanDetach) {
  ImGui::NewFrame();
  // Exercise viewport assignment without creating native test windows.
  auto& ctx = *ImGui::GetCurrentContext();
  const auto original_flags = ctx.ConfigFlagsCurrFrame;
  ctx.ConfigFlagsCurrFrame |= ImGuiConfigFlags_ViewportsEnable;
  ctx.IO.ConfigViewportsNoAutoMerge = true;
  ImGui::Begin("Detachable editor");
  EXPECT_NE(ImGui::GetWindowViewport()->ID, ImGui::GetMainViewport()->ID);
  ImGui::End();
  bar_.Draw();
  const auto* bar = ImGui::FindWindowByName("##StatusBar");
  EXPECT_NE(bar, nullptr);
  if (bar) {
    EXPECT_EQ(bar->ViewportId, ImGui::GetMainViewport()->ID);
    EXPECT_FALSE(bar->ViewportOwned);
  }
  ctx.ConfigFlagsCurrFrame = original_flags;
  ImGui::Render();
}

TEST_F(StatusBarContextClickTest, ChipsInvokeOnlyTheirCallbackOncePerClick) {
  int dirty_clicks = 0;
  int editor_clicks = 0;
  ShowContext(dirty_clicks, editor_clicks);

  Click(dirty_point_);
  EXPECT_EQ(dirty_clicks, 1);
  EXPECT_EQ(editor_clicks, 0);
  Click(editor_point_);
  EXPECT_EQ(dirty_clicks, 1);
  EXPECT_EQ(editor_clicks, 1);
}

TEST_F(StatusBarContextClickTest, ClearAllContextRemovesClickTargets) {
  int dirty_clicks = 0;
  int editor_clicks = 0;
  ShowContext(dirty_clicks, editor_clicks);

  bar_.ClearAllContext();
  DrawFrame();
  EXPECT_FALSE(bar_.has_dirty_scope_for_test());
  EXPECT_FALSE(bar_.has_active_editor_for_test());
  Click(dirty_point_);
  Click(editor_point_);
  EXPECT_EQ(dirty_clicks, 0);
  EXPECT_EQ(editor_clicks, 0);
}

TEST_F(StatusBarContextClickTest, ReplacingSessionContextUsesNewCallbacks) {
  int first_dirty_clicks = 0;
  int first_editor_clicks = 0;
  ShowContext(first_dirty_clicks, first_editor_clicks);
  bar_.SetSessionInfo(0, 2, "First session");
  DrawFrame();

  // Model the manager replacing both chips for the next active session. This
  // tests callback ownership only, not EditorManager's SaveRom implementation.
  int next_dirty_clicks = 0;
  int next_editor_clicks = 0;
  bar_.SetSessionInfo(1, 2, "Next session");
  bar_.SetDirtyScope("ROM", {[&]() { ++next_dirty_clicks; }, "Next ROM work"});
  bar_.SetActiveEditor("Dungeon",
                       {[&]() { ++next_editor_clicks; }, "Next editor"});
  DrawFrame();
  editor_point_ = LastSegmentClickPoint();
  // Dirty scope precedes the session label, so its original position is stable.
  Click(dirty_point_);
  Click(editor_point_);
  EXPECT_EQ(next_dirty_clicks, 1);
  EXPECT_EQ(next_editor_clicks, 1);
  EXPECT_EQ(first_dirty_clicks, 0);
  EXPECT_EQ(first_editor_clicks, 0);
}

TEST_F(StatusBarContextClickTest, CompactBarKeepsFitZoomClickable) {
  int clicks = 0;
  StatusBarSegmentOptions options;
  options.label_override = "Fit (120%)";
  options.on_click = [&] {
    ++clicks;
  };
  bar_.SetZoom(1.2f, options);
  bar_.SetEditorMode(std::string(300, 'W'));
  DrawFrame();
  DrawFrame();
  Click(LastSegmentClickPoint());
  EXPECT_EQ(clicks, 1);
}

TEST_F(StatusBarContextClickTest,
       ScalesHeightAndSegmentsWithoutOverlapAcrossScaleMatrix) {
  auto& mgr = gui::ThemeManager::Get();
  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyTheme(gui::kCharcoalThemeName);

  ImGui::GetIO().DisplaySize = ImVec2(1440.0f, 900.0f);
  bar_.SetDirtyScope("ROM", {[]() {}, "Unsaved ROM"});
  bar_.SetSessionInfo(0, 2, "Session 1");
  bar_.SetActiveEditor("Overworld");
  bar_.SetCursorPosition(128, 256);
  bar_.SetSelection(4, 16, 16);
  bar_.SetZoom(1.5f);
  bar_.SetEditorMode("Tile16");
  bar_.SetAgentInfo("openai", "gpt-5", true);
  bar_.SetAgentToggleCallback([]() {});

  ProjectWorkflowStatus build_status;
  build_status.visible = true;
  build_status.label = "Build";
  build_status.summary = "Ready";
  bar_.SetBuildStatus(build_status);

  constexpr float kScales[] = {0.9f, 1.0f, 1.25f, 1.5f};
  float prev_height = 0.0f;
  for (float scale : kScales) {
    ImGui::GetStyle().FontScaleMain = scale;
    mgr.UpdateTransition();
    DrawFrame();
    DrawFrame();

    const float bar_height = bar_.GetHeight();
    EXPECT_GT(bar_height, prev_height);
    EXPECT_GT(bar_height, ImGui::GetTextLineHeight());
    prev_height = bar_height;

    const ImGuiWindow* window = ImGui::FindWindowByName("##StatusBar");
    ASSERT_NE(window, nullptr);
    EXPECT_FLOAT_EQ(window->Size.y, bar_height);
    EXPECT_LE(window->DC.CursorMaxPos.x, window->Pos.x + window->Size.x + 1.0f);
  }

  ImGui::GetStyle().FontScaleMain = 1.0f;
  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyClassicYazeTheme(gui::DensityPreset::kNormal);
}

TEST_F(StatusBarContextClickTest,
       RootWorkspaceSwitcherButtonLabelReflectsActiveEditor) {
  RootWorkspaceSwitcherConfig config;
  EXPECT_NE(StatusBar::BuildRootSwitcherButtonLabel(config).find("Workspace"),
            std::string::npos);
  EXPECT_EQ(StatusBar::BuildRootSwitcherButtonLabel(config).find(" / "),
            std::string::npos);

  config.active_category = "Dashboard";
  EXPECT_EQ(StatusBar::BuildRootSwitcherButtonLabel(config).find("Dashboard"),
            std::string::npos);

  config.active_category = "Dungeon";
  EXPECT_NE(StatusBar::BuildRootSwitcherButtonLabel(config).find(
                "Workspace / Dungeon"),
            std::string::npos);

  config.active_editor_label = "Overworld";
  EXPECT_NE(StatusBar::BuildRootSwitcherButtonLabel(config).find(
                "Workspace / Overworld"),
            std::string::npos);
}

TEST_F(StatusBarContextClickTest,
       AnnotateUiButtonDisplaysCountAndInvokesCallback) {
  int clicks = 0;
  bar_.SetUiAnnotateCallback([&clicks]() { ++clicks; });
  bar_.SetUiAnnotateState(/*active=*/false, /*saved_count=*/0);
  DrawFrame();

  auto info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
      "StatusBar/Button:AnnotateUi");
  ASSERT_TRUE(info.has_value());
  EXPECT_NE(info->label.find("Annotate UI"), std::string::npos);
  EXPECT_EQ(info->label.find("("), std::string::npos);
  EXPECT_FALSE(bar_.ui_annotate_active_for_test());
  EXPECT_EQ(bar_.ui_annotate_saved_count_for_test(), 0);

  Click(WidgetCenter("StatusBar/Button:AnnotateUi"));
  EXPECT_EQ(clicks, 1);

  bar_.SetUiAnnotateState(/*active=*/true, /*saved_count=*/4);
  DrawFrame();
  info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
      "StatusBar/Button:AnnotateUi");
  ASSERT_TRUE(info.has_value());
  EXPECT_NE(info->label.find("Annotate UI (4)"), std::string::npos);
  EXPECT_TRUE(bar_.ui_annotate_active_for_test());
  EXPECT_EQ(bar_.ui_annotate_saved_count_for_test(), 4);

  Click(WidgetCenter("StatusBar/Button:AnnotateUi"));
  EXPECT_EQ(clicks, 2);
}

TEST_F(StatusBarContextClickTest,
       RootWorkspaceSwitcherAndAnnotateUiScaleCleanlyAcrossScaleMatrix) {
  auto& mgr = gui::ThemeManager::Get();
  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyTheme(gui::kCharcoalThemeName);

  ImGui::GetIO().DisplaySize = ImVec2(1440.0f, 900.0f);

  RootWorkspaceSwitcherConfig config;
  config.categories = {"Overworld", "Dungeon", "Graphics", "Planning"};
  config.active_category = "Dungeon";
  config.has_rom = true;
  config.dungeon_available = true;
  config.dungeon_workbench_mode = true;
  config.sidebar_visible = true;
  config.proposal_inbox_available = true;
  config.proposal_inbox_count = 2;
  config.proposal_workbench_available = true;
  bar_.SetRootWorkspaceSwitcher(config);
  bar_.SetUiAnnotateCallback([]() {});
  bar_.SetUiAnnotateState(/*active=*/true, /*saved_count=*/3);

  constexpr float kScales[] = {0.9f, 1.0f, 1.25f, 1.5f};
  float prev_bar_height = 0.0f;
  float prev_switcher_width = 0.0f;
  float prev_annotate_width = 0.0f;
  float prev_popup_width = 0.0f;

  for (float scale : kScales) {
    ImGui::GetStyle().FontScaleMain = scale;
    mgr.UpdateTransition();

    DrawFrame();
    DrawFrame();

    const float bar_height = bar_.GetHeight();
    EXPECT_GT(bar_height, prev_bar_height);
    prev_bar_height = bar_height;

    const auto switcher_info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        "StatusBar/Button:RootWorkspaceSwitcher");
    const auto annotate_info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        "StatusBar/Button:AnnotateUi");
    ASSERT_TRUE(switcher_info.has_value());
    ASSERT_TRUE(annotate_info.has_value());
    ASSERT_TRUE(switcher_info->bounds.valid);
    ASSERT_TRUE(annotate_info->bounds.valid);

    const float switcher_w =
        switcher_info->bounds.max_x - switcher_info->bounds.min_x;
    const float annotate_w =
        annotate_info->bounds.max_x - annotate_info->bounds.min_x;
    EXPECT_GT(switcher_w, prev_switcher_width);
    EXPECT_GT(annotate_w, prev_annotate_width);
    prev_switcher_width = switcher_w;
    prev_annotate_width = annotate_w;

    EXPECT_LT(switcher_info->bounds.max_x, annotate_info->bounds.min_x);

    const ImGuiWindow* bar_win = ImGui::FindWindowByName("##StatusBar");
    ASSERT_NE(bar_win, nullptr);
    EXPECT_GE(switcher_info->bounds.min_y, bar_win->Pos.y);
    EXPECT_LE(switcher_info->bounds.max_y, bar_win->Pos.y + bar_win->Size.y);
    EXPECT_GE(annotate_info->bounds.min_y, bar_win->Pos.y);
    EXPECT_LE(annotate_info->bounds.max_y, bar_win->Pos.y + bar_win->Size.y);

    // Open the Root Workspace Switcher popup and verify it scales cleanly.
    Click(WidgetCenter("StatusBar/Button:RootWorkspaceSwitcher"));
    DrawFrame();
    const ImGuiWindow* popup_win = FindOpenPopupWindow();
    ASSERT_NE(popup_win, nullptr);
    EXPECT_TRUE(popup_win->Active);
    EXPECT_GT(popup_win->Size.x, prev_popup_width);
    prev_popup_width = popup_win->Size.x;
    EXPECT_LE(popup_win->DC.CursorMaxPos.x,
              popup_win->Pos.x + popup_win->Size.x + 1.0f);
    EXPECT_LE(popup_win->Pos.y + popup_win->Size.y,
              ImGui::GetMainViewport()->WorkPos.y +
                  ImGui::GetMainViewport()->WorkSize.y + 1.0f);

    // Dismiss popup before advancing to next scale by clicking outside it.
    Click(ImVec2(bar_win->Pos.x + bar_win->Size.x - 10.0f, 10.0f));
    EXPECT_EQ(FindOpenPopupWindow(), nullptr);
  }

  ImGui::GetStyle().FontScaleMain = 1.0f;
  mgr.SetInterfaceScale(1.0f);
  mgr.ApplyClassicYazeTheme(gui::DensityPreset::kNormal);
}

TEST_F(StatusBarContextClickTest,
       RootWorkspaceSwitcherPopupFiresEditorDungeonAndWorkspaceActions) {
  std::string selected_category;
  std::vector<bool> dungeon_modes;
  std::vector<std::string> toggled_windows;
  int inbox_clicks = 0;
  int workbench_toggles = 0;
  int activity_toggles = 0;
  int browser_clicks = 0;
  int dashboard_clicks = 0;
  int rom_library_clicks = 0;
  int build_clicks = 0;
  int run_clicks = 0;
  int sessions_clicks = 0;
  int commands_clicks = 0;

  RootWorkspaceSwitcherConfig config;
  config.categories = {"Overworld", "Dungeon", "Graphics", "Planning"};
  config.active_category = "Overworld";
  config.has_rom = true;
  config.has_project = true;
  config.dungeon_available = true;
  config.dungeon_workbench_mode = true;
  config.sidebar_visible = true;
  config.proposal_inbox_available = true;
  config.proposal_inbox_count = 2;
  config.proposal_workbench_available = true;
  config.proposal_workbench_open = false;
  config.on_select_category = [&](const std::string& cat) {
    selected_category = cat;
  };
  config.on_set_dungeon_workflow_mode = [&](bool workbench) {
    dungeon_modes.push_back(workbench);
  };
  config.is_window_open = [](const std::string& id) {
    return id == "dungeon.object_selector";
  };
  config.on_toggle_window = [&](const std::string& id) {
    toggled_windows.push_back(id);
  };
  config.on_open_proposals_inbox = [&]() {
    ++inbox_clicks;
  };
  config.on_toggle_proposal_workbench = [&]() {
    ++workbench_toggles;
  };
  config.on_toggle_activity_bar = [&]() {
    ++activity_toggles;
  };
  config.on_open_window_browser = [&]() {
    ++browser_clicks;
  };
  config.on_open_project_dashboard = [&]() {
    ++dashboard_clicks;
  };
  config.on_open_rom_library = [&]() {
    ++rom_library_clicks;
  };
  config.on_build_project = [&]() {
    ++build_clicks;
  };
  config.on_run_project = [&]() {
    ++run_clicks;
  };
  config.on_open_session_switcher = [&]() {
    ++sessions_clicks;
  };
  config.on_open_command_palette = [&]() {
    ++commands_clicks;
  };

  bar_.SetRootWorkspaceSwitcher(config);
  DrawFrame();

  auto open_popup_and_click = [&](const std::string& widget_path) {
    Click(WidgetCenter("StatusBar/Button:RootWorkspaceSwitcher"));
    DrawFrame();
    Click(WidgetCenter(widget_path));
  };

  // While Overworld is active, Dungeon controls are collapsed into a submenu
  // rather than taking vertical space inline.
  Click(WidgetCenter("StatusBar/Button:RootWorkspaceSwitcher"));
  DrawFrame();
  const auto hidden_dungeon_btn =
      gui::WidgetIdRegistry::Instance().GetWidgetInfo(
          "RootWorkspaceSwitcherPopup/Button:RootSwitcherDungeonModular");
  EXPECT_FALSE(hidden_dungeon_btn.has_value() &&
               hidden_dungeon_btn->bounds.valid);
  Click(WidgetCenter("RootWorkspaceSwitcherPopup/Editor:Dungeon"));
  EXPECT_EQ(selected_category, "Dungeon");

  // Once Dungeon is active, the Dungeon Workflow section expands inline.
  config.active_category = "Dungeon";
  bar_.SetRootWorkspaceSwitcher(config);
  DrawFrame();

  open_popup_and_click(
      "RootWorkspaceSwitcherPopup/Button:RootSwitcherDungeonModular");
  ASSERT_EQ(dungeon_modes.size(), 1u);
  EXPECT_FALSE(dungeon_modes[0]);

  open_popup_and_click(
      "RootWorkspaceSwitcherPopup/Button:RootSwitcherDungeonWorkbench");
  ASSERT_EQ(dungeon_modes.size(), 2u);
  EXPECT_TRUE(dungeon_modes[1]);

  open_popup_and_click(
      "RootWorkspaceSwitcherPopup/Toggle:dungeon.object_selector");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Toggle:dungeon.room_matrix");
  open_popup_and_click(
      "RootWorkspaceSwitcherPopup/Toggle:dungeon.room_graphics");
  open_popup_and_click(
      "RootWorkspaceSwitcherPopup/Toggle:dungeon.palette_editor");
  EXPECT_EQ(toggled_windows,
            (std::vector<std::string>{
                "dungeon.object_selector", "dungeon.room_matrix",
                "dungeon.room_graphics", "dungeon.palette_editor"}));

  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:Build");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:Run");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:Sessions");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:Commands");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:ProposalsInbox");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:ProposalWorkbench");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:ToggleActivityBar");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:WindowBrowser");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:ProjectDashboard");
  open_popup_and_click("RootWorkspaceSwitcherPopup/Action:RomLibrary");

  EXPECT_EQ(build_clicks, 1);
  EXPECT_EQ(run_clicks, 1);
  EXPECT_EQ(sessions_clicks, 1);
  EXPECT_EQ(commands_clicks, 1);
  EXPECT_EQ(inbox_clicks, 1);
  EXPECT_EQ(workbench_toggles, 1);
  EXPECT_EQ(activity_toggles, 1);
  EXPECT_EQ(browser_clicks, 1);
  EXPECT_EQ(dashboard_clicks, 1);
  EXPECT_EQ(rom_library_clicks, 1);
}

TEST_F(StatusBarContextClickTest,
       RootWorkspaceSwitcherDisablesRomRequiredEditorsWithoutRom) {
  std::string selected_category;
  RootWorkspaceSwitcherConfig config;
  config.categories = {"Overworld", "Dungeon", "Emulator", "Agent", "Planning"};
  config.has_rom = false;
  config.dungeon_available = false;
  config.on_select_category = [&](const std::string& cat) {
    selected_category = cat;
  };
  bar_.SetRootWorkspaceSwitcher(config);
  DrawFrame();

  Click(WidgetCenter("StatusBar/Button:RootWorkspaceSwitcher"));
  DrawFrame();

  const auto dungeon_info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
      "RootWorkspaceSwitcherPopup/Editor:Dungeon");
  const auto planning_info = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
      "RootWorkspaceSwitcherPopup/Editor:Planning");
  ASSERT_TRUE(dungeon_info.has_value());
  ASSERT_TRUE(planning_info.has_value());
  EXPECT_FALSE(dungeon_info->enabled);
  EXPECT_TRUE(planning_info->enabled);

  Click(WidgetCenter("RootWorkspaceSwitcherPopup/Editor:Dungeon"));
  EXPECT_TRUE(selected_category.empty());

  // Re-open if closed or click Planning directly while popup remains open.
  if (FindOpenPopupWindow() == nullptr) {
    Click(WidgetCenter("StatusBar/Button:RootWorkspaceSwitcher"));
    DrawFrame();
  }
  Click(WidgetCenter("RootWorkspaceSwitcherPopup/Editor:Planning"));
  EXPECT_EQ(selected_category, "Planning");
}

TEST(StatusBarCornerFallbackTest,
     CornerRootSwitcherPillAppearsWhenBothSidebarAndStatusBarHidden) {
  ImGuiContext* prev_ctx = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(1280.0f, 720.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.Fonts->AddFontDefault();
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  {
    auto renderer = std::make_unique<gfx::NullRenderer>();
    auto manager = std::make_unique<EditorManager>();
    ::yaze::test::InitializeWithIsolatedSettings(*manager, renderer.get());

    // Dismiss Welcome screen and hide both sidebar and status bar.
    manager->ui_coordinator()->SetWelcomeScreenBehavior(
        StartupVisibility::kHide);
    manager->SetSidebarVisible(false);
    manager->user_settings().prefs().show_status_bar = false;
    manager->status_bar()->SetEnabled(false);

    auto draw_manager_frame = [&]() {
      gui::WidgetIdRegistry::Instance().BeginFrame();
      ImGui::NewFrame();
      ASSERT_TRUE(manager->Update().ok());
      ImGui::Render();
      gui::WidgetIdRegistry::Instance().EndFrame();
    };

    draw_manager_frame();
    const ImGuiWindow* corner_win =
        ImGui::FindWindowByName("##CornerRootWorkspaceSwitcher");
    ASSERT_NE(corner_win, nullptr);
    EXPECT_TRUE(corner_win->Active);

    const auto corner_btn = gui::WidgetIdRegistry::Instance().GetWidgetInfo(
        "CornerRootSwitcher/Button:RootWorkspaceSwitcher");
    ASSERT_TRUE(corner_btn.has_value());
    ASSERT_TRUE(corner_btn->bounds.valid);

    // Click the floating corner pill to open ##RootWorkspaceSwitcherPopup.
    const ImVec2 btn_center(
        (corner_btn->bounds.min_x + corner_btn->bounds.max_x) * 0.5f,
        (corner_btn->bounds.min_y + corner_btn->bounds.max_y) * 0.5f);
    io.AddMousePosEvent(btn_center.x, btn_center.y);
    draw_manager_frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    draw_manager_frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    draw_manager_frame();
    draw_manager_frame();

    ASSERT_FALSE(ctx->OpenPopupStack.empty());
    const ImGuiWindow* popup_win = ctx->OpenPopupStack.back().Window;
    ASSERT_NE(popup_win, nullptr);
    EXPECT_TRUE(popup_win->Active);
    EXPECT_TRUE(
        gui::WidgetIdRegistry::Instance()
            .GetWidgetInfo("RootWorkspaceSwitcherPopup/Action:WindowBrowser")
            .has_value());

    // Enabling StatusBar hides the floating corner fallback pill.
    manager->user_settings().prefs().show_status_bar = true;
    manager->status_bar()->SetEnabled(true);
    draw_manager_frame();
    corner_win = ImGui::FindWindowByName("##CornerRootWorkspaceSwitcher");
    EXPECT_TRUE(corner_win == nullptr || !corner_win->Active);
  }

  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(prev_ctx);
}

}  // namespace
}  // namespace yaze::editor
