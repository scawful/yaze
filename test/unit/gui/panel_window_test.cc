#include "absl/cleanup/cleanup.h"
#include "gtest/gtest.h"

#include "app/gui/app/editor_layout.h"
#include "imgui/imgui_internal.h"

namespace yaze::gui {
namespace {

TEST(PanelWindowTest, StableIdAppendsHiddenSuffix) {
  PanelWindow window("Room List", "ICON");
  window.SetStableId("panel.room_list");

  EXPECT_STREQ(window.GetWindowName(), "ICON Room List##panel.room_list");
}

TEST(PanelWindowTest, EmptyStableIdKeepsLabel) {
  PanelWindow window("Room List", "ICON");

  EXPECT_STREQ(window.GetWindowName(), "ICON Room List");
}

TEST(PanelWindowTest, NewProjectViewJoinsAnExistingTabAndStaysDocked) {
  auto* previous_context = ImGui::GetCurrentContext();
  auto* context = ImGui::CreateContext();
  ImGui::SetCurrentContext(context);
  absl::Cleanup cleanup = [&] {
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous_context);
  };
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {900, 700};
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  constexpr ImGuiID kDockHost = 0x7814;
  constexpr char kExistingTab[] = "Existing tab";
  constexpr char kPanelName[] = "Proposals##proposal.inbox";
  bool open = true;
  for (int frame = 0; frame < 6; ++frame) {
    ImGui::NewFrame();
    if (frame == 0) {
      ImGui::DockBuilderAddNode(kDockHost, ImGuiDockNodeFlags_DockSpace);
      ImGui::DockBuilderSetNodeSize(kDockHost, io.DisplaySize);
      ImGui::DockBuilderDockWindow(kExistingTab, kDockHost);
      ImGui::DockBuilderFinish(kDockHost);
    }
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("Dock host");
    ImGui::DockSpace(kDockHost);
    ImGui::End();
    ImGui::Begin(kExistingTab);
    ImGui::End();
    if (frame >= 2) {
      // WorkspaceWindowManager recreates this wrapper every frame, and
      // consumes the requested dock ID on the first open.
      PanelWindow panel("Proposals", "", &open);
      panel.SetStableId("proposal.inbox");
      PanelWindow::NativePlacement placement;
      if (frame == 2) {
        placement.dock_id = kDockHost;
        placement.focus = true;
      }
      panel.Begin(&open, &placement);
      panel.End();
    }
    ImGui::EndFrame();
  }
  const auto* window = ImGui::FindWindowByName(kPanelName);
  const auto* sibling = ImGui::FindWindowByName(kExistingTab);
  ASSERT_NE(window, nullptr);
  ASSERT_NE(sibling, nullptr);
  EXPECT_EQ(window->DockId, kDockHost);
  EXPECT_EQ(sibling->DockId, kDockHost);
  ASSERT_NE(window->DockNode, nullptr);
  ASSERT_NE(window->DockNode->TabBar, nullptr);
  EXPECT_EQ(window->DockNode->TabBar->Tabs.Size, 2);
  EXPECT_TRUE(window->DockTabIsVisible);
}

#if defined(__APPLE__) && defined(YAZE_USE_SDL3_GPU)
TEST(PanelWindowTest, OnlyOwnedDecoratedNativeViewportHidesTitle) {
  ImGui::CreateContext();
  auto& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = {900, 700};
  io.DeltaTime = 1.0f / 60.0f;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  ImGui::NewFrame();
  constexpr char kName[] = "Room List##panel.room_list";
  ImGui::Begin(kName);
  auto* window = ImGui::GetCurrentWindow();
  auto* main_viewport = window->Viewport;
  const bool previously_owned = window->ViewportOwned;
  const auto previous_flags = io.ConfigFlags;
  ImGuiViewportP detached;
  int platform_window = 0;
  constexpr auto kHidden =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse;

  io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
  EXPECT_EQ(NativeDetachedTitleBarFlags(kName), ImGuiWindowFlags_None);
  window->ViewportOwned = true;
  window->Viewport = &detached;
  EXPECT_EQ(NativeDetachedTitleBarFlags(kName), ImGuiWindowFlags_None);
  detached.PlatformWindowCreated = true;
  detached.PlatformHandleRaw = &platform_window;
  EXPECT_EQ(NativeDetachedTitleBarFlags(kName), kHidden);
  detached.Flags |= ImGuiViewportFlags_NoDecoration;
  EXPECT_EQ(NativeDetachedTitleBarFlags(kName), ImGuiWindowFlags_None);
  detached.Flags &= ~ImGuiViewportFlags_NoDecoration;
  window->DockId = 1;
  EXPECT_EQ(NativeDetachedTitleBarFlags(kName), ImGuiWindowFlags_None);
  window->DockId = 0;
  window->ViewportOwned = false;
  EXPECT_EQ(NativeDetachedTitleBarFlags(kName), ImGuiWindowFlags_None);

  window->ViewportOwned = previously_owned;
  window->Viewport = main_viewport;
  io.ConfigFlags = previous_flags;
  ImGui::End();
  ImGui::EndFrame();
  ImGui::DestroyContext();
}
#endif

}  // namespace
}  // namespace yaze::gui
