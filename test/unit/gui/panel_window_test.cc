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
