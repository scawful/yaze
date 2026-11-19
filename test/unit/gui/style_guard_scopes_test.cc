#include "app/gui/core/style_guard.h"

#include <gtest/gtest.h>

#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/themed_widgets.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze {
namespace gui {
namespace {

// The ImGui stacks each scope guard touches. The ID stack lives on the
// current window in ImGui 1.93; the others live on the context.
struct StackState {
  int id_stack_size = 0;
  ImGuiID id_stack_top = 0;
  int disabled_stack_size = 0;
  int item_flags_stack_size = 0;
  int color_stack_size = 0;
  int style_var_stack_size = 0;
  int font_stack_size = 0;
  float font_size_base = 0.0f;
  int item_width_stack_size = 0;
  float item_width = 0.0f;
  int text_wrap_pos_stack_size = 0;
  float text_wrap_pos = 0.0f;
  ImGuiItemFlags item_flags = 0;
  float alpha = 0.0f;
};

StackState CaptureStacks() {
  const ImGuiContext& g = *GImGui;
  StackState state;
  state.id_stack_size = g.CurrentWindow->IDStack.Size;
  state.id_stack_top = g.CurrentWindow->IDStack.back();
  state.disabled_stack_size = g.DisabledStackSize;
  state.item_flags_stack_size = g.ItemFlagsStack.Size;
  state.color_stack_size = g.ColorStack.Size;
  state.style_var_stack_size = g.StyleVarStack.Size;
  state.font_stack_size = g.FontStack.Size;
  state.font_size_base = g.FontSizeBase;
  state.item_width_stack_size = g.CurrentWindow->DC.ItemWidthStack.Size;
  state.item_width = g.CurrentWindow->DC.ItemWidth;
  state.text_wrap_pos_stack_size = g.CurrentWindow->DC.TextWrapPosStack.Size;
  state.text_wrap_pos = g.CurrentWindow->DC.TextWrapPos;
  state.item_flags = g.CurrentItemFlags;
  state.alpha = g.Style.Alpha;
  return state;
}

void ExpectStacksRestored(const StackState& before) {
  const StackState after = CaptureStacks();
  EXPECT_EQ(after.id_stack_size, before.id_stack_size);
  EXPECT_EQ(after.id_stack_top, before.id_stack_top);
  EXPECT_EQ(after.disabled_stack_size, before.disabled_stack_size);
  EXPECT_EQ(after.item_flags_stack_size, before.item_flags_stack_size);
  EXPECT_EQ(after.color_stack_size, before.color_stack_size);
  EXPECT_EQ(after.style_var_stack_size, before.style_var_stack_size);
  EXPECT_EQ(after.font_stack_size, before.font_stack_size);
  EXPECT_FLOAT_EQ(after.font_size_base, before.font_size_base);
  EXPECT_EQ(after.item_width_stack_size, before.item_width_stack_size);
  EXPECT_FLOAT_EQ(after.item_width, before.item_width);
  EXPECT_EQ(after.text_wrap_pos_stack_size, before.text_wrap_pos_stack_size);
  EXPECT_FLOAT_EQ(after.text_wrap_pos, before.text_wrap_pos);
  EXPECT_EQ(after.item_flags, before.item_flags);
  EXPECT_FLOAT_EQ(after.alpha, before.alpha);
}

bool CurrentItemFlagSet(ImGuiItemFlags flag) {
  return (GImGui->CurrentItemFlags & flag) != 0;
}

// Each test body runs inside one window of one frame, so the guards see a
// valid CurrentWindow. TearDown ends the frame; End() and EndFrame() would
// report an unbalanced stack if a guard leaked a push.
class StyleGuardScopesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(640.0f, 480.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    ImGui::NewFrame();
    ImGui::Begin("StyleGuardScopesHost", nullptr,
                 ImGuiWindowFlags_NoSavedSettings);
  }

  void TearDown() override {
    ImGui::End();
    ImGui::EndFrame();
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }

  ImGuiContext* context_ = nullptr;
};

TEST_F(StyleGuardScopesTest, IdScopeStringPushesSameIdAsPushId) {
  const StackState before = CaptureStacks();
  const ImGuiID expected = GImGui->CurrentWindow->GetID("row");
  {
    IdScope id("row");
    EXPECT_EQ(GImGui->CurrentWindow->IDStack.Size, before.id_stack_size + 1);
    EXPECT_EQ(GImGui->CurrentWindow->IDStack.back(), expected);
  }
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest, IdScopeIntPushesSameIdAsPushId) {
  const StackState before = CaptureStacks();
  const ImGuiID expected = GImGui->CurrentWindow->GetID(7);
  {
    IdScope id(7);
    EXPECT_EQ(GImGui->CurrentWindow->IDStack.Size, before.id_stack_size + 1);
    EXPECT_EQ(GImGui->CurrentWindow->IDStack.back(), expected);
  }
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest, IdScopePointerPushesSameIdAsPushId) {
  const int marker = 0;
  const StackState before = CaptureStacks();
  const ImGuiID expected = GImGui->CurrentWindow->GetID(&marker);
  {
    IdScope id(&marker);
    EXPECT_EQ(GImGui->CurrentWindow->IDStack.Size, before.id_stack_size + 1);
    EXPECT_EQ(GImGui->CurrentWindow->IDStack.back(), expected);
  }
  ExpectStacksRestored(before);
}

// The same label must hash to different IDs in two sibling scopes; this is
// what call sites rely on when they wrap a loop body in IdScope.
TEST_F(StyleGuardScopesTest, IdScopeGivesSameLabelDifferentIdsPerScope) {
  ImGuiID first = 0;
  ImGuiID second = 0;
  {
    IdScope id(0);
    first = ImGui::GetID("Delete");
  }
  {
    IdScope id(1);
    second = ImGui::GetID("Delete");
  }
  EXPECT_NE(first, second);
  EXPECT_NE(first, ImGui::GetID("Delete"));
}

TEST_F(StyleGuardScopesTest, DisabledScopeDisablesItemsAndRestores) {
  const StackState before = CaptureStacks();
  ASSERT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_Disabled));
  {
    DisabledScope disabled;
    EXPECT_TRUE(CurrentItemFlagSet(ImGuiItemFlags_Disabled));
    EXPECT_EQ(GImGui->DisabledStackSize, before.disabled_stack_size + 1);
    EXPECT_EQ(GImGui->ItemFlagsStack.Size, before.item_flags_stack_size + 1);
    EXPECT_LT(GImGui->Style.Alpha, before.alpha);
  }
  ExpectStacksRestored(before);
  EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_Disabled));
}

TEST_F(StyleGuardScopesTest, DisabledScopeFalseStillPushesButLeavesEnabled) {
  const StackState before = CaptureStacks();
  {
    DisabledScope disabled(false);
    EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_Disabled));
    EXPECT_EQ(GImGui->DisabledStackSize, before.disabled_stack_size + 1);
    EXPECT_FLOAT_EQ(GImGui->Style.Alpha, before.alpha);
  }
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest, DisabledScopeFalseInsideDisabledStaysDisabled) {
  const StackState before = CaptureStacks();
  {
    DisabledScope outer(true);
    {
      DisabledScope inner(false);
      EXPECT_TRUE(CurrentItemFlagSet(ImGuiItemFlags_Disabled));
      EXPECT_EQ(GImGui->DisabledStackSize, before.disabled_stack_size + 2);
    }
    EXPECT_TRUE(CurrentItemFlagSet(ImGuiItemFlags_Disabled));
  }
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest, ItemFlagScopeSetsFlagAndRestores) {
  const StackState before = CaptureStacks();
  ASSERT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_NoTabStop));
  {
    ItemFlagScope no_tab(ImGuiItemFlags_NoTabStop, true);
    EXPECT_TRUE(CurrentItemFlagSet(ImGuiItemFlags_NoTabStop));
    EXPECT_EQ(GImGui->ItemFlagsStack.Size, before.item_flags_stack_size + 1);
  }
  ExpectStacksRestored(before);
  EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_NoTabStop));
}

// AutoClosePopups is on by default, so enabled=false is the case that clears
// a flag instead of setting one.
TEST_F(StyleGuardScopesTest, ItemFlagScopeFalseClearsDefaultOnFlag) {
  const StackState before = CaptureStacks();
  ASSERT_TRUE(CurrentItemFlagSet(ImGuiItemFlags_AutoClosePopups));
  {
    ItemFlagScope keep_open(ImGuiItemFlags_AutoClosePopups, false);
    EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_AutoClosePopups));
    EXPECT_EQ(GImGui->ItemFlagsStack.Size, before.item_flags_stack_size + 1);
  }
  ExpectStacksRestored(before);
  EXPECT_TRUE(CurrentItemFlagSet(ImGuiItemFlags_AutoClosePopups));
}

TEST_F(StyleGuardScopesTest, ReadOnlyScopeSetsReadOnlyFlagAndRestores) {
  const StackState before = CaptureStacks();
  ASSERT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_ReadOnly));
  {
    ReadOnlyScope read_only;
    EXPECT_TRUE(CurrentItemFlagSet(ImGuiItemFlags_ReadOnly));
    EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_Disabled));
    EXPECT_EQ(GImGui->ItemFlagsStack.Size, before.item_flags_stack_size + 1);
    // Read-only items are not dimmed, unlike disabled ones.
    EXPECT_FLOAT_EQ(GImGui->Style.Alpha, before.alpha);
  }
  ExpectStacksRestored(before);
  EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_ReadOnly));
}

TEST_F(StyleGuardScopesTest, ReadOnlyScopeFalseStillPushesButLeavesEditable) {
  const StackState before = CaptureStacks();
  {
    ReadOnlyScope read_only(false);
    EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_ReadOnly));
    EXPECT_EQ(GImGui->ItemFlagsStack.Size, before.item_flags_stack_size + 1);
  }
  ExpectStacksRestored(before);
}

// The reason for the guards: a return from inside nested scopes must still
// pop every stack.
TEST_F(StyleGuardScopesTest, EarlyReturnInsideNestedScopesRestoresAllStacks) {
  const StackState before = CaptureStacks();
  auto draw_row = [before](bool stop_early) {
    IdScope id("row");
    DisabledScope disabled(true);
    ItemFlagScope no_tab(ImGuiItemFlags_NoTabStop, true);
    ReadOnlyScope read_only;
    FontScope font(nullptr, before.font_size_base * 1.25f);
    ItemWidthScope item_width(120.0f);
    TextWrapScope text_wrap(200.0f);
    StyleColorGuard text_color(ImGuiCol_Text, ImVec4(0.5f, 0.5f, 0.5f, 1.0f));
    StyleVarGuard alpha_var(ImGuiStyleVar_Alpha, 0.75f);
    if (stop_early) {
      return;
    }
    ImGui::Text("unreached");
  };
  draw_row(true);
  ExpectStacksRestored(before);
  EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_Disabled));
  EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_NoTabStop));
  EXPECT_FALSE(CurrentItemFlagSet(ImGuiItemFlags_ReadOnly));
}

TEST_F(StyleGuardScopesTest, StyleColorGuardSingleColorPushesAndRestores) {
  const StackState before = CaptureStacks();
  const ImVec4 tint(0.25f, 0.5f, 0.75f, 1.0f);
  {
    StyleColorGuard guard(ImGuiCol_Text, tint);
    EXPECT_EQ(GImGui->ColorStack.Size, before.color_stack_size + 1);
    const ImVec4 active = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    EXPECT_FLOAT_EQ(active.x, tint.x);
    EXPECT_FLOAT_EQ(active.y, tint.y);
    EXPECT_FLOAT_EQ(active.z, tint.z);
    EXPECT_FLOAT_EQ(active.w, tint.w);
  }
  ExpectStacksRestored(before);

  const Color accent{0.1f, 0.8f, 0.4f, 0.9f};
  {
    StyleColorGuard guard(ImGuiCol_Border, accent);
    EXPECT_EQ(GImGui->ColorStack.Size, before.color_stack_size + 1);
    const ImVec4 active = ImGui::GetStyleColorVec4(ImGuiCol_Border);
    EXPECT_FLOAT_EQ(active.x, accent.red);
    EXPECT_FLOAT_EQ(active.y, accent.green);
    EXPECT_FLOAT_EQ(active.z, accent.blue);
    EXPECT_FLOAT_EQ(active.w, accent.alpha);
  }
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest, StyleColorGuardInitializerListPushesAndRestores) {
  const StackState before = CaptureStacks();
  {
    StyleColorGuard guard({
        {ImGuiCol_Button, ImVec4(0.15f, 0.25f, 0.35f, 1.0f)},
        {ImGuiCol_ButtonHovered, ImVec4(0.25f, 0.35f, 0.45f, 1.0f)},
        {ImGuiCol_ButtonActive, ImVec4(0.35f, 0.45f, 0.55f, 1.0f)},
    });
    EXPECT_EQ(GImGui->ColorStack.Size, before.color_stack_size + 3);
    EXPECT_FLOAT_EQ(ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered).x, 0.25f);
  }
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest,
       StyleVarGuardSingleAndInitializerListPushAndRestore) {
  const StackState before = CaptureStacks();
  {
    StyleVarGuard guard(ImGuiStyleVar_Alpha, 0.5f);
    EXPECT_EQ(GImGui->StyleVarStack.Size, before.style_var_stack_size + 1);
    EXPECT_FLOAT_EQ(GImGui->Style.Alpha, 0.5f);
  }
  ExpectStacksRestored(before);

  {
    StyleVarGuard guard(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 6.0f));
    EXPECT_EQ(GImGui->StyleVarStack.Size, before.style_var_stack_size + 1);
    EXPECT_FLOAT_EQ(GImGui->Style.WindowPadding.x, 12.0f);
    EXPECT_FLOAT_EQ(GImGui->Style.WindowPadding.y, 6.0f);
  }
  ExpectStacksRestored(before);

  {
    StyleVarGuard guard({
        {ImGuiStyleVar_FrameRounding, 9.0f},
        {ImGuiStyleVar_CellPadding, ImVec2(4.0f, 2.0f)},
    });
    EXPECT_EQ(GImGui->StyleVarStack.Size, before.style_var_stack_size + 2);
    EXPECT_FLOAT_EQ(GImGui->Style.FrameRounding, 9.0f);
    EXPECT_FLOAT_EQ(GImGui->Style.CellPadding.x, 4.0f);
    EXPECT_FLOAT_EQ(GImGui->Style.CellPadding.y, 2.0f);
  }
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest, GuiHelpersRestoreImGuiStacks) {
  const StackState before = CaptureStacks();
  ColoredButton("Apply", ButtonType::Success);
  StyledButton("Custom", ImVec4(0.2f, 0.4f, 0.8f, 1.0f));
  ToggleButton("ToggleOn", true);
  ToggleButton("ToggleOff", false);
  bool toggle_state = false;
  ToggleIconButton("On", "Off", &toggle_state, "Toggle tooltip");
  IconButton("S");

  float zoom = 1.0f;
  EXPECT_FALSE(ZoomControl("##zoom_check", &zoom));

  ThemedIconButton("T", "Settings", ImVec2(24.0f, 24.0f), true, false);
  TransparentIconButton("U", ImVec2(24.0f, 24.0f), "Star", true);
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest, FontScopePushesAndRestoresSize) {
  const StackState before = CaptureStacks();
  ASSERT_GT(before.font_size_base, 0.0f);
  const float scaled_size = before.font_size_base * 1.5f;
  {
    FontScope font_scope(nullptr, scaled_size);
    EXPECT_EQ(GImGui->FontStack.Size, before.font_stack_size + 1);
    EXPECT_FLOAT_EQ(GImGui->FontSizeBase, scaled_size);
  }
  ExpectStacksRestored(before);

  {
    FontScope default_size_scope(nullptr);
    EXPECT_EQ(GImGui->FontStack.Size, before.font_stack_size + 1);
    EXPECT_FLOAT_EQ(GImGui->FontSizeBase, before.font_size_base);
  }
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest, ItemWidthScopePushesAndRestoresWidth) {
  const StackState before = CaptureStacks();
  {
    ItemWidthScope outer_width(144.0f);
    EXPECT_EQ(GImGui->CurrentWindow->DC.ItemWidthStack.Size,
              before.item_width_stack_size + 1);
    EXPECT_FLOAT_EQ(GImGui->CurrentWindow->DC.ItemWidth, 144.0f);
    {
      ItemWidthScope inner_width(80.0f);
      EXPECT_EQ(GImGui->CurrentWindow->DC.ItemWidthStack.Size,
                before.item_width_stack_size + 2);
      EXPECT_FLOAT_EQ(GImGui->CurrentWindow->DC.ItemWidth, 80.0f);
    }
    EXPECT_EQ(GImGui->CurrentWindow->DC.ItemWidthStack.Size,
              before.item_width_stack_size + 1);
    EXPECT_FLOAT_EQ(GImGui->CurrentWindow->DC.ItemWidth, 144.0f);
  }
  ExpectStacksRestored(before);
}

TEST_F(StyleGuardScopesTest, TextWrapScopePushesAndRestoresWrapPos) {
  const StackState before = CaptureStacks();
  {
    TextWrapScope wrap_scope(240.0f);
    EXPECT_EQ(GImGui->CurrentWindow->DC.TextWrapPosStack.Size,
              before.text_wrap_pos_stack_size + 1);
    EXPECT_FLOAT_EQ(GImGui->CurrentWindow->DC.TextWrapPos, 240.0f);
  }
  ExpectStacksRestored(before);
}

}  // namespace
}  // namespace gui
}  // namespace yaze
