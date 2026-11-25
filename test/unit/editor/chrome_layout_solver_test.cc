#include "app/editor/layout/chrome_layout_solver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "app/editor/dungeon/workspace/dungeon_workbench_content.h"
#include "app/editor/layout/layout_manager.h"
#include "app/editor/layout/layout_presets.h"
#include "app/editor/menu/right_drawer_manager.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/gui/layout/viewport_layout_state.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "unique_temp_path.h"

namespace yaze::editor {
namespace {

gui::ViewportLayoutState MakeViewportState(
    float width, float height, gui::ResizePhase phase = gui::ResizePhase::kIdle,
    float font_size = 13.0f) {
  gui::ViewportLayoutController controller;
  gui::ViewportLayoutInput input;
  input.work_size = ImVec2(width, height);
  input.font_size = font_size;
  auto state = controller.Update(input);
  state.resize_phase = phase;
  return state;
}

int CountLeafDockNodes(const ImGuiDockNode* node) {
  if (!node) {
    return 0;
  }
  if (!node->IsSplitNode()) {
    return 1;
  }
  return CountLeafDockNodes(node->ChildNodes[0]) +
         CountLeafDockNodes(node->ChildNodes[1]);
}

TEST(ChromeLayoutSolverTest, SolvesCanonicalBreakpointsCompactMediumDesktop) {
  // 320pt iPad Slide Over: hides rail, compact menu, overlay panels, 1 pane.
  {
    ChromeLayoutInput input;
    input.viewport = MakeViewportState(320.0f, 568.0f);
    input.left_panel_width = 256.0f;
    input.right_drawer_width = 300.0f;
    const ChromeLayoutMetrics m =
        ChromeLayoutSolver::SolveWorkspaceChrome(input);
    EXPECT_FALSE(m.show_activity_bar);
    EXPECT_TRUE(m.use_compact_menu);
    EXPECT_TRUE(m.side_panels_overlay);
    EXPECT_TRUE(m.single_pane_layout);
    EXPECT_EQ(m.max_docked_panes, 1);
    EXPECT_FLOAT_EQ(m.effective_activity_bar_width, 0.0f);
    EXPECT_FLOAT_EQ(m.left_offset, 0.0f);
    EXPECT_FLOAT_EQ(m.right_offset, 0.0f);
    EXPECT_TRUE(m.suspend_ini_writes);
  }

  // 480px yabai 1/3 tile: same compact behavior across desktop platforms.
  {
    ChromeLayoutInput input;
    input.viewport = MakeViewportState(480.0f, 900.0f);
    input.left_panel_width = 256.0f;
    const ChromeLayoutMetrics m =
        ChromeLayoutSolver::SolveWorkspaceChrome(input);
    EXPECT_FALSE(m.show_activity_bar);
    EXPECT_TRUE(m.use_compact_menu);
    EXPECT_TRUE(m.side_panels_overlay);
    EXPECT_TRUE(m.single_pane_layout);
    EXPECT_EQ(m.max_docked_panes, 1);
    EXPECT_FLOAT_EQ(m.left_offset, 0.0f);
    EXPECT_TRUE(m.suspend_ini_writes);
  }

  // 720px half-tile: keeps 48px rail, allows 1 docked panel, overlays if both open.
  {
    ChromeLayoutInput one_panel;
    one_panel.viewport = MakeViewportState(720.0f, 900.0f);
    one_panel.left_panel_width = 240.0f;
    const ChromeLayoutMetrics m1 =
        ChromeLayoutSolver::SolveWorkspaceChrome(one_panel);
    EXPECT_TRUE(m1.show_activity_bar);
    EXPECT_FALSE(m1.use_compact_menu);
    EXPECT_TRUE(m1.two_pane_layout);
    EXPECT_EQ(m1.max_docked_panes, 2);
    EXPECT_FALSE(m1.side_panels_overlay);
    EXPECT_FLOAT_EQ(m1.left_offset, 288.0f);
    EXPECT_FLOAT_EQ(m1.right_offset, 0.0f);

    ChromeLayoutInput two_panels = one_panel;
    two_panels.right_drawer_width = 320.0f;
    const ChromeLayoutMetrics m2 =
        ChromeLayoutSolver::SolveWorkspaceChrome(two_panels);
    EXPECT_TRUE(m2.side_panels_overlay);
    EXPECT_FLOAT_EQ(m2.left_offset, 48.0f);
    EXPECT_FLOAT_EQ(m2.right_offset, 0.0f);
  }

  // 1440px desktop: full docked layout and ini writes enabled when idle.
  {
    ChromeLayoutInput desktop;
    desktop.viewport = MakeViewportState(1440.0f, 900.0f);
    desktop.left_panel_width = 256.0f;
    desktop.right_drawer_width = 400.0f;
    const ChromeLayoutMetrics m =
        ChromeLayoutSolver::SolveWorkspaceChrome(desktop);
    EXPECT_TRUE(m.show_activity_bar);
    EXPECT_FALSE(m.side_panels_overlay);
    EXPECT_EQ(m.max_docked_panes, 3);
    EXPECT_FLOAT_EQ(m.left_offset, 304.0f);
    EXPECT_FLOAT_EQ(m.right_offset, 400.0f);
    EXPECT_FALSE(m.suspend_ini_writes);
  }
}

TEST(ChromeLayoutSolverTest, RightDrawerBoundsClampAt320ptAndScaleWithEm) {
  // 320pt Slide Over must clamp drawer below viewport width minus margin.
  const RightDrawerBounds slide_over =
      ChromeLayoutSolver::ResolveRightDrawerBounds(RightDrawerBoundsInput{
          .em = 13.0f,
          .viewport_width = 320.0f,
          .min_em = 26.0f,
          .preferred_em = 34.0f,
          .max_em = 52.0f,
          .min_px_floor = 360.0f,
          .max_px_cap = 320.0f * 0.95f,
          .requested_width_px = 480.0f,
      });
  EXPECT_LT(slide_over.clamped_width, 320.0f);
  EXPECT_LE(slide_over.min_width, slide_over.max_width);
  EXPECT_LE(slide_over.clamped_width, slide_over.max_width);

  // Larger em font on 1440px desktop scales drawer bounds proportionally.
  const RightDrawerBounds large_font =
      ChromeLayoutSolver::ResolveRightDrawerBounds(RightDrawerBoundsInput{
          .em = 20.0f,
          .viewport_width = 1440.0f,
          .min_em = 24.0f,
          .preferred_em = 28.0f,
          .max_em = 46.0f,
          .min_px_floor = 340.0f,
          .max_px_cap = 1440.0f * 0.80f,
          .requested_width_px = 360.0f,
      });
  EXPECT_GE(large_font.clamped_width, 480.0f);

  // Live RightDrawerManager respects 320pt & 480px caps without losing 480px.
  RightDrawerManager drawer_mgr;
  drawer_mgr.OpenDrawer(RightDrawerManager::DrawerType::kSettings);
  EXPECT_LT(drawer_mgr.GetClampedPanelWidth(
                RightDrawerManager::DrawerType::kSettings, 320.0f),
            320.0f);
  EXPECT_LT(drawer_mgr.GetClampedPanelWidth(
                RightDrawerManager::DrawerType::kAgentChat, 480.0f),
            480.0f);
  EXPECT_FLOAT_EQ(drawer_mgr.GetClampedPanelWidth(
                      RightDrawerManager::DrawerType::kSettings, 1440.0f),
                  480.0f);
}

TEST(ChromeLayoutSolverTest, MenuBarLayoutCollapsesInCompactAndOverflows) {
  const std::vector<float> menus = {48.0f, 48.0f, 52.0f, 60.0f,
                                    76.0f, 56.0f, 52.0f};  // 392px total

  const auto compact_plan = ChromeLayoutSolver::ResolveMenuBarLayout(
      480.0f, 110.0f, 36.0f, menus, MakeViewportState(480.0f, 900.0f));
  EXPECT_TRUE(compact_plan.collapse_all_to_hamburger);
  EXPECT_EQ(compact_plan.visible_menu_count, 0u);

  const auto tight_medium_plan = ChromeLayoutSolver::ResolveMenuBarLayout(
      400.0f, 110.0f, 36.0f, menus, MakeViewportState(720.0f, 900.0f));
  EXPECT_FALSE(tight_medium_plan.collapse_all_to_hamburger);
  EXPECT_TRUE(tight_medium_plan.has_overflow_menu);
  EXPECT_LT(tight_medium_plan.visible_menu_count, menus.size());
  EXPECT_GT(tight_medium_plan.visible_menu_count, 0u);

  const auto desktop_plan = ChromeLayoutSolver::ResolveMenuBarLayout(
      1440.0f, 110.0f, 36.0f, menus, MakeViewportState(1440.0f, 900.0f));
  EXPECT_FALSE(desktop_plan.collapse_all_to_hamburger);
  EXPECT_FALSE(desktop_plan.has_overflow_menu);
  EXPECT_EQ(desktop_plan.visible_menu_count, menus.size());
}

TEST(ChromeLayoutSolverTest, ConstrainModalSizeFits320ptAnd480pxViewports) {
  for (const ImVec2 vp : {ImVec2(320.0f, 568.0f), ImVec2(480.0f, 900.0f)}) {
    const auto modal = ChromeLayoutSolver::ConstrainModalSize(
        ImVec2(1120.0f, 700.0f), ImVec2(280.0f, 240.0f), vp, 0.95f);
    EXPECT_LE(modal.min_size.x, modal.max_size.x);
    EXPECT_LE(modal.min_size.y, modal.max_size.y);
    EXPECT_LE(modal.initial_size.x, vp.x * 0.95f + 0.01f);
    EXPECT_LE(modal.initial_size.y, vp.y * 0.95f + 0.01f);
  }
}

TEST(ChromeLayoutSolverTest,
     LayoutManagerSuspendsIniWritesAndRestoresExpandedSnapshot) {
  auto* prev_ctx = ImGui::GetCurrentContext();
  ImGuiContext* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);

  const std::filesystem::path ini_path =
      ::yaze::test::UniqueTempPath("responsive_imgui_ini_guard.ini");
  const std::string ini_path_str = ini_path.string();
  std::error_code ec;
  std::filesystem::remove(ini_path, ec);

  absl::Cleanup cleanup = [&] {
    std::error_code rm_ec;
    std::filesystem::remove(ini_path, rm_ec);
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(prev_ctx);
  };

  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = ini_path_str.c_str();
  io.DisplaySize = ImVec2(1440.0f, 900.0f);
  io.DeltaTime = 1.0f / 60.0f;
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

  WorkspaceWindowManager window_manager;
  window_manager.RegisterSession(0);
  window_manager.SetActiveSession(0);

  bool vis_editor = true;
  bool vis_browser = true;
  bool vis_scratch = true;
  auto reg = [&](const char* id, const char* name, bool* flag) {
    WindowDescriptor desc;
    desc.card_id = id;
    desc.display_name = name;
    desc.icon = "ICON";
    desc.category = "Graphics";
    desc.visibility_flag = flag;
    window_manager.RegisterWindow(0, desc);
  };
  reg(LayoutPresets::Panels::kGraphicsSheetEditor, "Sheet Editor", &vis_editor);
  reg(LayoutPresets::Panels::kGraphicsSheetBrowser, "Sheet Browser",
      &vis_browser);
  reg(LayoutPresets::Panels::kGraphicsScratch, "Scratch", &vis_scratch);

  LayoutManager layout_manager;
  layout_manager.SetWindowManager(&window_manager);
  layout_manager.RegisterLayoutIniHandler();

  constexpr ImGuiID kDockId = 0x51525354u;

  // Frame 1: initialize kExpanded desktop layout at 1440x900.
  ImGui::NewFrame();
  layout_manager.InitializeEditorLayout(EditorType::kGraphics, kDockId);
  layout_manager.UpdateResponsiveLayout(
      MakeViewportState(1440.0f, 900.0f, gui::ResizePhase::kIdle));
  ImGui::EndFrame();

  ASSERT_NE(ImGui::DockBuilderGetNode(kDockId), nullptr);
  const int expanded_leaves =
      CountLeafDockNodes(ImGui::DockBuilderGetNode(kDockId));
  EXPECT_GE(expanded_leaves, 3);
  EXPECT_FALSE(layout_manager.IsIniWritesSuspended());
  EXPECT_TRUE(layout_manager.HasExpandedSnapshot());
  ASSERT_NE(io.IniFilename, nullptr);

  ImGui::SaveIniSettingsToDisk(ini_path_str.c_str());
  auto read_file_str = [&]() -> std::string {
    std::ifstream in(ini_path_str, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
  };
  const std::string saved_desktop_ini = read_file_str();
  ASSERT_FALSE(saved_desktop_ini.empty());

  // Instant yabai tile to 480px (kResizing -> kSettled -> kIdle).
  io.DisplaySize = ImVec2(480.0f, 900.0f);
  ImGui::NewFrame();
  layout_manager.UpdateResponsiveLayout(
      MakeViewportState(480.0f, 900.0f, gui::ResizePhase::kResizing));
  ImGui::EndFrame();
  EXPECT_TRUE(layout_manager.IsIniWritesSuspended());
  EXPECT_EQ(io.IniFilename, nullptr);

  ImGui::NewFrame();
  layout_manager.UpdateResponsiveLayout(
      MakeViewportState(480.0f, 900.0f, gui::ResizePhase::kSettled));
  ImGui::EndFrame();
  EXPECT_TRUE(layout_manager.IsIniWritesSuspended());
  EXPECT_EQ(io.IniFilename, nullptr);
  EXPECT_EQ(layout_manager.active_responsive_size_class(),
            gui::SizeClass::kCompact);
  EXPECT_EQ(CountLeafDockNodes(ImGui::DockBuilderGetNode(kDockId)), 1);

  ImGui::NewFrame();
  layout_manager.UpdateResponsiveLayout(
      MakeViewportState(480.0f, 900.0f, gui::ResizePhase::kIdle));
  ImGui::EndFrame();
  EXPECT_EQ(read_file_str(), saved_desktop_ini);

  // Tile to 720px half-tile -> <= 2 panes, ini still protected.
  io.DisplaySize = ImVec2(720.0f, 900.0f);
  ImGui::NewFrame();
  layout_manager.UpdateResponsiveLayout(
      MakeViewportState(720.0f, 900.0f, gui::ResizePhase::kSettled));
  ImGui::EndFrame();
  EXPECT_TRUE(layout_manager.IsIniWritesSuspended());
  EXPECT_LE(CountLeafDockNodes(ImGui::DockBuilderGetNode(kDockId)), 2);
  EXPECT_EQ(read_file_str(), saved_desktop_ini);

  // Return to 1440px kExpanded: snapshot restores multi-split desktop tree.
  io.DisplaySize = ImVec2(1440.0f, 900.0f);
  ImGui::NewFrame();
  layout_manager.UpdateResponsiveLayout(
      MakeViewportState(1440.0f, 900.0f, gui::ResizePhase::kSettled));
  ImGui::EndFrame();
  EXPECT_FALSE(layout_manager.IsIniWritesSuspended());
  EXPECT_EQ(layout_manager.active_responsive_size_class(),
            gui::SizeClass::kExpanded);
  EXPECT_EQ(CountLeafDockNodes(ImGui::DockBuilderGetNode(kDockId)),
            expanded_leaves);

  ImGui::NewFrame();
  layout_manager.UpdateResponsiveLayout(
      MakeViewportState(1440.0f, 900.0f, gui::ResizePhase::kIdle));
  ImGui::EndFrame();
  EXPECT_NE(io.IniFilename, nullptr);
}

TEST(ChromeLayoutSolverTest,
     DungeonWorkbenchNarrowOverlayTogglesWithoutClobberingDesktopState) {
  int room_id = 0;
  std::deque<int> recents;
  DungeonWorkbenchContent workbench(
      nullptr, &room_id, [](int) {}, [](int, RoomSelectionIntent) {},
      [](int) {}, []() {}, []() -> DungeonCanvasViewer* { return nullptr; },
      [](int) -> DungeonCanvasViewer* { return nullptr; },
      [&recents]() -> const std::deque<int>& { return recents; }, [](int) {},
      [](bool) {});

  DungeonWorkbenchLayoutState initial;
  initial.left_width = 310.0f;
  initial.right_width = 340.0f;
  initial.show_left_sidebar = true;
  initial.show_right_inspector = true;
  workbench.SetLayoutStateForTesting(initial);

  // At 480px (< 650px), neither docked pane fits; clicking toolbar buttons
  // toggles dismissible overlay drawers while preserving desktop layout_state_.
  workbench.TriggerToolbarPaneToggleForTesting(
      /*toggle_left=*/true, /*toggle_right=*/false, 480.0f);
  EXPECT_EQ(workbench.narrow_overlay_pane(),
            DungeonWorkbenchContent::NarrowOverlayPane::kLeftBrowser);
  EXPECT_FLOAT_EQ(workbench.layout_state().left_width, 310.0f);
  EXPECT_FLOAT_EQ(workbench.layout_state().right_width, 340.0f);
  EXPECT_TRUE(workbench.layout_state().show_left_sidebar);
  EXPECT_TRUE(workbench.layout_state().show_right_inspector);

  workbench.TriggerToolbarPaneToggleForTesting(
      /*toggle_left=*/false, /*toggle_right=*/true, 480.0f);
  EXPECT_EQ(workbench.narrow_overlay_pane(),
            DungeonWorkbenchContent::NarrowOverlayPane::kRightInspector);

  workbench.TriggerToolbarPaneToggleForTesting(
      /*toggle_left=*/false, /*toggle_right=*/true, 480.0f);
  EXPECT_EQ(workbench.narrow_overlay_pane(),
            DungeonWorkbenchContent::NarrowOverlayPane::kNone);
  EXPECT_FLOAT_EQ(workbench.layout_state().left_width, 310.0f);
  EXPECT_FLOAT_EQ(workbench.layout_state().right_width, 340.0f);
  EXPECT_TRUE(workbench.layout_state().show_left_sidebar);
  EXPECT_TRUE(workbench.layout_state().show_right_inspector);

  // Growing back >= 650px clears narrow overlay and restores docked toggling.
  workbench.TriggerToolbarPaneToggleForTesting(
      /*toggle_left=*/true, /*toggle_right=*/false, 1200.0f);
  EXPECT_EQ(workbench.narrow_overlay_pane(),
            DungeonWorkbenchContent::NarrowOverlayPane::kNone);
  EXPECT_FALSE(workbench.layout_state().show_left_sidebar);
}

TEST(ChromeLayoutSolverTest,
     ExpandedDesktopDecouplesMinCanvasWidthFromHighUiScale) {
  ChromeLayoutInput input;
  input.viewport =
      MakeViewportState(1600.0f, 900.0f, gui::ResizePhase::kIdle, 26.0f);
  input.left_panel_width = 256.0f;
  input.right_drawer_width = 380.0f;

  EXPECT_FLOAT_EQ(
      ChromeLayoutSolver::DefaultMinCanvasWidth(input.viewport, 26.0f), 520.0f);

  const ChromeLayoutMetrics metrics =
      ChromeLayoutSolver::SolveWorkspaceChrome(input);
  EXPECT_FALSE(metrics.side_panels_overlay);
  EXPECT_GE(metrics.min_canvas_width, 520.0f);
}

TEST(ChromeLayoutSolverTest,
     RightDrawerBoundsCapsMinWidthToSaneViewportFraction) {
  const RightDrawerBounds narrow =
      ChromeLayoutSolver::ResolveRightDrawerBounds(RightDrawerBoundsInput{
          .em = 20.0f,
          .viewport_width = 400.0f,
          .min_em = 30.0f,
          .preferred_em = 35.0f,
          .max_em = 50.0f,
          .min_px_floor = 480.0f,
          .max_px_cap = 320.0f,
          .requested_width_px = 450.0f,
      });
  EXPECT_LE(narrow.min_width, narrow.max_width);
  EXPECT_LE(narrow.clamped_width, narrow.max_width);
  EXPECT_LE(narrow.min_width, 400.0f * 0.45f);
}

}  // namespace
}  // namespace yaze::editor
