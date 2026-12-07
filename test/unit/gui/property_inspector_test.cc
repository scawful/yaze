#include "app/gui/widgets/property_inspector.h"

#include <cstdint>
#include <functional>
#include <string>

#include <gtest/gtest.h>

#include "app/gui/core/color.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"

namespace yaze {
namespace gui {
namespace {

class PropertyInspectorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    IMGUI_CHECKVERSION();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::NewFrame();
  }

  void TearDown() override {
    ImGui::EndFrame();
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }

  ImGuiContext* context_ = nullptr;
};

TEST_F(PropertyInspectorTest, IsInPropertyTableFalseOutsideTable) {
  EXPECT_FALSE(property_inspector_internal::IsInPropertyTable());
}

TEST_F(PropertyInspectorTest, ResolveWidgetIdOutsideTableIsPlain) {
  EXPECT_EQ(property_inspector_internal::ResolveWidgetId("Retention"),
            "Retention");
}

TEST_F(PropertyInspectorTest, ResolveWidgetIdInsideTableHidesLabel) {
  ASSERT_TRUE(ImGui::Begin("root"));
  ASSERT_TRUE(ImGui::BeginTable("grid", 2));
  ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 120);
  ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableNextRow();

  EXPECT_TRUE(property_inspector_internal::IsInPropertyTable());
  EXPECT_EQ(property_inspector_internal::ResolveWidgetId("Retention"),
            "##Retention");

  ImGui::EndTable();
  ImGui::End();
}

TEST_F(PropertyInspectorTest, DrawPropertyBoolWithoutInputReturnsFalse) {
  ASSERT_TRUE(ImGui::Begin("root"));
  bool value = true;
  EXPECT_FALSE(DrawProperty("Enabled", &value));
  EXPECT_TRUE(value);
  ImGui::End();
}

TEST_F(PropertyInspectorTest, DrawPropertyReadOnlyReturnsFalse) {
  ASSERT_TRUE(ImGui::Begin("root"));
  bool value = true;
  EXPECT_FALSE(DrawProperty("Enabled", &value, {.read_only = true}));
  EXPECT_TRUE(value);
  ImGui::End();
}

TEST_F(PropertyInspectorTest, DrawPropertyIntRendersWithBounds) {
  ASSERT_TRUE(ImGui::Begin("root"));
  int value = 42;
  EXPECT_FALSE(DrawProperty("Count", &value, {.min = 1, .max = 365}));
  EXPECT_EQ(value, 42);
  ImGui::End();
}

TEST_F(PropertyInspectorTest, DrawPropertyFloatPreservesValue) {
  ASSERT_TRUE(ImGui::Begin("root"));
  float value = 3.14f;
  EXPECT_FALSE(DrawProperty("Pi", &value));
  EXPECT_FLOAT_EQ(value, 3.14f);
  ImGui::End();
}

TEST_F(PropertyInspectorTest, DrawPropertyDoublePreservesValue) {
  ASSERT_TRUE(ImGui::Begin("root"));
  double value = 2.71828;
  EXPECT_FALSE(DrawProperty("E", &value));
  EXPECT_DOUBLE_EQ(value, 2.71828);
  ImGui::End();
}

TEST_F(PropertyInspectorTest, DrawPropertyStringPreservesContent) {
  ASSERT_TRUE(ImGui::Begin("root"));
  std::string value = "hello world";
  EXPECT_FALSE(DrawProperty("Name", &value));
  EXPECT_EQ(value, "hello world");
  ImGui::End();
}

TEST_F(PropertyInspectorTest, DrawPropertyColorPreservesRgba) {
  ASSERT_TRUE(ImGui::Begin("root"));
  Color c{0.25f, 0.5f, 0.75f, 1.0f};
  EXPECT_FALSE(DrawProperty("Color", &c));
  EXPECT_FLOAT_EQ(c.red, 0.25f);
  EXPECT_FLOAT_EQ(c.green, 0.5f);
  EXPECT_FLOAT_EQ(c.blue, 0.75f);
  EXPECT_FLOAT_EQ(c.alpha, 1.0f);
  ImGui::End();
}

TEST_F(PropertyInspectorTest, DrawPropertyImVec4PreservesRgba) {
  ASSERT_TRUE(ImGui::Begin("root"));
  ImVec4 c{0.1f, 0.2f, 0.3f, 0.4f};
  EXPECT_FALSE(DrawProperty("Color", &c));
  EXPECT_FLOAT_EQ(c.x, 0.1f);
  EXPECT_FLOAT_EQ(c.y, 0.2f);
  EXPECT_FLOAT_EQ(c.z, 0.3f);
  EXPECT_FLOAT_EQ(c.w, 0.4f);
  ImGui::End();
}

TEST_F(PropertyInspectorTest, DrawPropertyHexPreservesBytes) {
  ASSERT_TRUE(ImGui::Begin("root"));
  std::uint8_t a = 0xAB;
  std::uint16_t b = 0xBEEF;
  std::uint32_t c = 0xCAFED00Du;
  EXPECT_FALSE(DrawPropertyHex("A", &a));
  EXPECT_FALSE(DrawPropertyHex("B", &b));
  EXPECT_FALSE(DrawPropertyHex("C", &c));
  EXPECT_EQ(a, 0xAB);
  EXPECT_EQ(b, 0xBEEF);
  EXPECT_EQ(c, 0xCAFED00Du);
  ImGui::End();
}

enum class TestRole { kReader, kWriter, kAdmin };

TEST_F(PropertyInspectorTest, DrawPropertyComboCompilesForEnum) {
  ASSERT_TRUE(ImGui::Begin("root"));
  static constexpr const char* kRoles[] = {"Reader", "Writer", "Admin",
                                           nullptr};
  TestRole role = TestRole::kWriter;
  EXPECT_FALSE(DrawPropertyCombo("Role", &role, kRoles));
  EXPECT_EQ(role, TestRole::kWriter);
  ImGui::End();
}

TEST_F(PropertyInspectorTest, MultiplePropertiesRenderInsideTableWithoutError) {
  ASSERT_TRUE(ImGui::Begin("root"));
  ASSERT_TRUE(ImGui::BeginTable("pgrid", 2));
  ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 120);
  ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

  bool enabled = true;
  int count = 42;
  float ratio = 0.5f;
  std::string name = "test";
  std::uint8_t byte = 0x7F;
  Color tint{1.0f, 0.5f, 0.25f, 1.0f};

  DrawProperty("Enabled", &enabled);
  DrawProperty("Count", &count);
  DrawProperty("Ratio", &ratio);
  DrawProperty("Name", &name);
  DrawPropertyHex("Byte", &byte);
  DrawProperty("Tint", &tint);

  ImGui::EndTable();
  ImGui::End();
  SUCCEED();
}

class DeferredScalarInputTest : public ::testing::Test {
 protected:
  void SetUp() override {
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(640.0f, 480.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }

  void RunFrame(const std::function<void(ImGuiIO&)>& inject_events = {}) {
    ImGuiIO& io = ImGui::GetIO();
    if (inject_events) {
      inject_events(io);
    }

    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(240.0f, 120.0f), ImGuiCond_Always);
    ImGui::SetNextWindowFocus();
    ImGui::Begin(
        "DeferredScalarHost", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetNextItemWidth(100.0f);
    committed_ = InputScalarDeferred("Value", ImGuiDataType_S32, &value_, "%d",
                                     0, target_identity_);
    const ImVec2 input_min = ImGui::GetItemRectMin();
    const ImVec2 input_max = ImGui::GetItemRectMax();
    input_center_ = ImVec2((input_min.x + input_max.x) * 0.5f,
                           (input_min.y + input_max.y) * 0.5f);
    ImGui::End();
    ImGui::EndFrame();
  }

  void ActivateAndType(const char* text) {
    RunFrame();
    RunFrame([&](ImGuiIO& io) {
      io.AddMousePosEvent(input_center_.x, input_center_.y);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    });
    RunFrame([](ImGuiIO& io) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    });
    RunFrame([&](ImGuiIO& io) { io.AddInputCharactersUTF8(text); });
  }

  void RunFrameWithoutInput() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(240.0f, 120.0f), ImGuiCond_Always);
    ImGui::Begin(
        "DeferredScalarHost", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted("Input hidden");
    ImGui::End();
    ImGui::EndFrame();
  }

  ImGuiContext* context_ = nullptr;
  ImVec2 input_center_{};
  int value_ = 42;
  bool committed_ = false;
  InputScalarTargetIdentity target_identity_{1, 0, 0};
};

TEST_F(DeferredScalarInputTest, CommitsOnlyAfterEnterDeactivatesItem) {
  ActivateAndType("99");
  EXPECT_EQ(value_, 42);
  EXPECT_FALSE(committed_);

  RunFrame([](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, true); });

  EXPECT_EQ(value_, 99);
  EXPECT_TRUE(committed_);
}

TEST_F(DeferredScalarInputTest, EscapeDiscardsPendingCandidate) {
  ActivateAndType("99");
  EXPECT_EQ(value_, 42);
  EXPECT_FALSE(committed_);

  RunFrame([](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Escape, true); });

  EXPECT_EQ(value_, 42);
  EXPECT_FALSE(committed_);
}

TEST_F(DeferredScalarInputTest, DisappearingWidgetCannotCommitStaleCandidate) {
  ActivateAndType("99");
  EXPECT_EQ(value_, 42);

  RunFrameWithoutInput();
  RunFrame();

  EXPECT_EQ(value_, 42);
  EXPECT_FALSE(committed_);
}

TEST_F(DeferredScalarInputTest, ModelChangeCancelsPendingCandidate) {
  ActivateAndType("99");
  EXPECT_EQ(value_, 42);

  value_ = 77;
  RunFrame([](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, true); });

  EXPECT_EQ(value_, 77);
  EXPECT_FALSE(committed_);
}

TEST_F(DeferredScalarInputTest,
       EqualValuedSemanticTargetChangeCancelsPendingCandidate) {
  ActivateAndType("99");
  EXPECT_EQ(value_, 42);

  target_identity_ = {2, 0, 0};
  RunFrame();
  EXPECT_EQ(value_, 42);
  EXPECT_FALSE(committed_);

  RunFrame([](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, true); });

  EXPECT_EQ(value_, 42);
  EXPECT_FALSE(committed_);
}

// Drives the hex inputs through real frames so wheel, button, and text input
// reach them the way they do in the editor.
class HexInputTest : public ::testing::Test {
 protected:
  void SetUp() override {
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(640.0f, 480.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }

  // Events are injected before NewFrame, so they target the item rect
  // recorded on the previous frame.
  void RunFrame(const std::function<void()>& draw,
                const std::function<void(ImGuiIO&)>& inject_events = {},
                bool focus_host = true) {
    ImGuiIO& io = ImGui::GetIO();
    if (inject_events) {
      inject_events(io);
    }

    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(320.0f, 120.0f), ImGuiCond_Always);
    if (focus_host) {
      ImGui::SetNextWindowFocus();
    }
    ImGui::Begin(
        "HexInputHost", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    draw();
    item_min_ = ImGui::GetItemRectMin();
    item_max_ = ImGui::GetItemRectMax();
    frame_height_ = ImGui::GetFrameHeight();
    ImGui::End();
    ImGui::EndFrame();
  }

  float CenterY() const { return (item_min_.y + item_max_.y) * 0.5f; }

  void MoveMouse(const std::function<void()>& draw, float x, float y) {
    RunFrame(draw, [=](ImGuiIO& io) { io.AddMousePosEvent(x, y); });
  }

  void Click(const std::function<void()>& draw, float x, float y) {
    MoveMouse(draw, x, y);
    RunFrame(draw, [](ImGuiIO& io) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    });
    RunFrame(draw, [](ImGuiIO& io) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    });
  }

  void WheelBehindPopup(const std::function<void()>& draw_input,
                        ImGuiKey modifier = ImGuiMod_Ctrl) {
    bool show_popup = false;
    bool popup_open = false;
    bool hovered_normally = false;
    bool hovered_allowing_popup = false;
    auto draw = [&] {
      draw_input();
      hovered_normally = ImGui::IsItemHovered();
      hovered_allowing_popup =
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);
      if (show_popup) {
        if (!ImGui::IsPopupOpen("WheelBlocker")) {
          ImGui::OpenPopup("WheelBlocker");
        }
        // Keep the popup away from the input: popup blocking, rather than
        // another window covering the item, must reject the wheel.
        ImGui::SetNextWindowPos(ImVec2(380.0f, 20.0f), ImGuiCond_Always);
        popup_open = ImGui::BeginPopup("WheelBlocker");
        if (popup_open) {
          ImGui::TextUnformatted("Popup blocks the underlying input");
          ImGui::EndPopup();
        }
      }
    };
    RunFrame(draw);
    MoveMouse(draw, (item_min_.x + item_max_.x) * 0.5f, CenterY());
    show_popup = true;
    RunFrame(draw);
    // Refocusing the host would close its popup before the wheel arrives.
    RunFrame(
        draw, [modifier](ImGuiIO& io) { io.AddKeyEvent(modifier, true); },
        /*focus_host=*/false);
    RunFrame(
        draw, [](ImGuiIO& io) { io.AddMouseWheelEvent(0.0f, 1.0f); },
        /*focus_host=*/false);
    RunFrame(draw, {}, /*focus_host=*/false);

    ASSERT_TRUE(popup_open);
    EXPECT_FALSE(hovered_normally);
    EXPECT_TRUE(hovered_allowing_popup);
  }

  ImGuiContext* context_ = nullptr;
  ImVec2 item_min_{};
  ImVec2 item_max_{};
  float frame_height_ = 0.0f;
};

// Hovering is not enough: a plain wheel over a field scrolls the panel.
// Callers apply on ShouldApply(), so a reported no-op change would reach
// them on every scroll tick.
TEST_F(HexInputTest, PlainWheelOverWordFieldReportsNoChange) {
  uint16_t value = 0x0010;
  bool reported = false;
  auto draw = [&] {
    reported |= InputHexWordEx("##Room", &value, 80.0f, true).changed;
  };
  RunFrame(draw);
  MoveMouse(draw, (item_min_.x + item_max_.x) * 0.5f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddMouseWheelEvent(0.0f, 1.0f); });
  RunFrame(draw);

  EXPECT_EQ(value, 0x0010);
  EXPECT_FALSE(reported);
}

TEST_F(HexInputTest, CtrlWheelStepsWordByOneAsImmediateChange) {
  uint16_t value = 0x0010;
  bool should_apply = false;
  auto draw = [&] {
    should_apply |= InputHexWordEx("##Room", &value, 80.0f, true).ShouldApply();
  };
  RunFrame(draw);
  MoveMouse(draw, (item_min_.x + item_max_.x) * 0.5f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiMod_Ctrl, true); });
  RunFrame(draw, [](ImGuiIO& io) { io.AddMouseWheelEvent(0.0f, 1.0f); });
  RunFrame(draw);

  EXPECT_EQ(value, 0x0011);
  EXPECT_TRUE(should_apply);
}

TEST_F(HexInputTest, CtrlWheelBehindPopupDoesNotChangeByteField) {
  uint8_t value = 0x10;
  bool reported = false;
  WheelBehindPopup([&] {
    reported |= InputHexByteEx("##Room", &value, 80.0f, true).ShouldApply();
  });

  EXPECT_EQ(value, 0x10);
  EXPECT_FALSE(reported);
}

TEST_F(HexInputTest, SuperWheelBehindPopupDoesNotChangeClampedByteField) {
  uint8_t value = 0x10;
  bool reported = false;
  WheelBehindPopup(
      [&] {
        reported |= InputHexByteEx("##Room", &value, uint8_t{0x3F}, 80.0f, true)
                        .ShouldApply();
      },
      ImGuiMod_Super);

  EXPECT_EQ(value, 0x10);
  EXPECT_FALSE(reported);
}

TEST_F(HexInputTest, CtrlWheelBehindPopupDoesNotChangeWordField) {
  uint16_t value = 0x0010;
  bool reported = false;
  WheelBehindPopup([&] {
    reported |= InputHexWordEx("##Room", &value, 80.0f, true).ShouldApply();
  });

  EXPECT_EQ(value, 0x0010);
  EXPECT_FALSE(reported);
}

// Regular hex inputs allowed popup-blocked hover before the upgrade. Keep
// that separate contract while restoring the extended inputs' stricter one.
TEST_F(HexInputTest, RegularWordFieldKeepsLegacyWheelBehaviorBehindPopup) {
  uint16_t value = 0x0010;
  bool reported = false;
  WheelBehindPopup(
      [&] { reported |= InputHexWord("##Room", &value, 80.0f, true); });

  EXPECT_EQ(value, 0x0011);
  EXPECT_TRUE(reported);
}

TEST_F(HexInputTest, U64StepButtonAddsOne) {
  uint64_t value = 0;
  auto draw = [&] {
    InputHex("##Offset", &value);
  };
  RunFrame(draw);
  // With a hidden label the group ends at the "+" button.
  Click(draw, item_max_.x - frame_height_ * 0.5f, CenterY());
  RunFrame(draw);

  EXPECT_EQ(value, 1u);
}

TEST_F(HexInputTest, U64TextEntryKeepsUpperBits) {
  uint64_t value = 0;
  auto draw = [&] {
    InputHex("##Offset", &value);
  };
  RunFrame(draw);
  Click(draw, item_min_.x + 8.0f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddInputCharactersUTF8("123456789A"); });
  RunFrame(draw, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, true); });
  RunFrame(draw);

  EXPECT_EQ(value, 0x123456789Aull);
}

class PropertyTransactionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    IMGUI_CHECKVERSION();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(640.0f, 480.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }

  void RunFrame(const std::function<void()>& draw,
                const std::function<void(ImGuiIO&)>& inject_events = {},
                bool focus_host = true) {
    ImGuiIO& io = ImGui::GetIO();
    if (inject_events) {
      inject_events(io);
    }

    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(320.0f, 160.0f), ImGuiCond_Always);
    if (focus_host) {
      ImGui::SetNextWindowFocus();
    }
    ImGui::Begin(
        "PropertyTransactionHost", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    draw();
    item_min_ = ImGui::GetItemRectMin();
    item_max_ = ImGui::GetItemRectMax();
    frame_height_ = ImGui::GetFrameHeight();
    ImGui::End();
    ImGui::EndFrame();
  }

  float CenterY() const { return (item_min_.y + item_max_.y) * 0.5f; }

  void ClickAt(const std::function<void()>& draw, float x, float y) {
    RunFrame(draw, [=](ImGuiIO& io) { io.AddMousePosEvent(x, y); });
    RunFrame(draw, [](ImGuiIO& io) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    });
    RunFrame(draw, [](ImGuiIO& io) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    });
  }

  ImGuiContext* context_ = nullptr;
  ImVec2 item_min_{};
  ImVec2 item_max_{};
  float frame_height_ = 0.0f;
};

TEST_F(PropertyTransactionTest, IntCommitsOnEnterDeactivation) {
  int value = 42;
  PropertyEditTransactionResult<int> result;
  auto draw = [&] {
    result = DrawPropertyTransaction("##Value", &value);
  };

  RunFrame(draw);
  ClickAt(draw, item_min_.x + 12.0f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddInputCharactersUTF8("99"); });
  EXPECT_EQ(value, 42);
  EXPECT_FALSE(result.committed);
  EXPECT_FALSE(result.cancelled);

  RunFrame(draw, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, true); });
  EXPECT_EQ(value, 99);
  EXPECT_TRUE(result.changed);
  EXPECT_TRUE(result.committed);
  EXPECT_FALSE(result.cancelled);
  EXPECT_EQ(result.before_value, 42);
  EXPECT_EQ(result.after_value, 99);

  RunFrame(draw, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, false); });
  EXPECT_FALSE(result.committed);
  EXPECT_FALSE(result.cancelled);
}

TEST_F(PropertyTransactionTest, IntCommitsOnFocusLossDeactivation) {
  int value = 42;
  PropertyEditTransactionResult<int> result;
  auto draw = [&] {
    result = DrawPropertyTransaction("##Value", &value);
  };

  RunFrame(draw);
  ClickAt(draw, item_min_.x + 12.0f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddInputCharactersUTF8("77"); });
  EXPECT_FALSE(result.committed);

  // Click empty host window area below the widget to lose focus.
  RunFrame(draw, [&](ImGuiIO& io) {
    io.AddMousePosEvent(item_min_.x + 12.0f, item_max_.y + 24.0f);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  });
  EXPECT_EQ(value, 77);
  EXPECT_TRUE(result.committed);
  EXPECT_FALSE(result.cancelled);
  EXPECT_EQ(result.before_value, 42);
  EXPECT_EQ(result.after_value, 77);
}

TEST_F(PropertyTransactionTest, IntDoesNotCommitWhenUnchanged) {
  int value = 42;
  PropertyEditTransactionResult<int> result;
  auto draw = [&] {
    result = DrawPropertyTransaction("##Value", &value);
  };

  RunFrame(draw);
  ClickAt(draw, item_min_.x + 12.0f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddInputCharactersUTF8("42"); });
  RunFrame(draw, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, true); });

  EXPECT_EQ(value, 42);
  EXPECT_FALSE(result.committed);
  EXPECT_FALSE(result.cancelled);
  EXPECT_FALSE(result.changed);
}

TEST_F(PropertyTransactionTest, IntEscapeCancelsAndRestoresSnapshot) {
  int value = 42;
  PropertyEditTransactionResult<int> result;
  auto draw = [&] {
    result = DrawPropertyTransaction("##Value", &value);
  };

  RunFrame(draw);
  ClickAt(draw, item_min_.x + 12.0f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddInputCharactersUTF8("99"); });
  EXPECT_EQ(value, 42);
  EXPECT_FALSE(result.committed);

  RunFrame(draw, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Escape, true); });
  EXPECT_EQ(value, 42);
  EXPECT_TRUE(result.cancelled);
  EXPECT_FALSE(result.committed);
  EXPECT_EQ(result.before_value, 42);
  EXPECT_EQ(result.after_value, 42);

  RunFrame(draw, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Escape, false); });
  EXPECT_FALSE(result.cancelled);
  EXPECT_FALSE(result.committed);
}

TEST_F(PropertyTransactionTest, IntStepButtonCommitsSnapshotOnRelease) {
  int value = 42;
  PropertyEditTransactionResult<int> result;
  auto draw = [&] {
    result = DrawPropertyTransaction("##Value", &value);
  };

  RunFrame(draw);
  const float plus_x = item_max_.x - frame_height_ * 0.5f;
  RunFrame(draw, [=](ImGuiIO& io) { io.AddMousePosEvent(plus_x, CenterY()); });
  RunFrame(draw, [](ImGuiIO& io) {
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  });
  EXPECT_EQ(value, 43);
  EXPECT_TRUE(result.changed);
  EXPECT_FALSE(result.committed);

  RunFrame(draw, [](ImGuiIO& io) {
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  });
  EXPECT_EQ(value, 43);
  EXPECT_TRUE(result.committed);
  EXPECT_FALSE(result.cancelled);
  EXPECT_EQ(result.before_value, 42);
  EXPECT_EQ(result.after_value, 43);
}

TEST_F(PropertyTransactionTest, StringCommitsOnEnterAndRestoresOnEscape) {
  std::string value = "alpha";
  PropertyEditTransactionResult<std::string> result;
  auto draw = [&] {
    result = DrawPropertyTransaction("##Name", &value);
  };

  RunFrame(draw);
  // Click near the right end of the input so the caret lands after "alpha".
  ClickAt(draw, item_max_.x - 12.0f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddInputCharactersUTF8("-beta"); });
  EXPECT_EQ(value, "alpha-beta");
  EXPECT_TRUE(result.changed);
  EXPECT_FALSE(result.committed);
  EXPECT_FALSE(result.cancelled);

  RunFrame(draw, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Escape, true); });
  EXPECT_EQ(value, "alpha");
  EXPECT_TRUE(result.cancelled);
  EXPECT_FALSE(result.committed);
  EXPECT_EQ(result.before_value, "alpha");
  EXPECT_EQ(result.after_value, "alpha");

  RunFrame(draw, [](ImGuiIO& io) {
    io.AddKeyEvent(ImGuiKey_Escape, false);
    io.DeltaTime = 0.5f;  // Advance past ImGui's double-click window.
  });
  RunFrame(draw, [](ImGuiIO& io) { io.DeltaTime = 1.0f / 60.0f; });
  ClickAt(draw, item_max_.x - 28.0f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddInputCharactersUTF8("-gamma"); });
  EXPECT_EQ(value, "alpha-gamma");
  EXPECT_FALSE(result.committed);

  RunFrame(draw, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, true); });
  EXPECT_EQ(value, "alpha-gamma");
  EXPECT_TRUE(result.committed);
  EXPECT_FALSE(result.cancelled);
  EXPECT_EQ(result.before_value, "alpha");
  EXPECT_EQ(result.after_value, "alpha-gamma");
}

TEST_F(PropertyTransactionTest, BoolCommitsImmediatelyOnToggle) {
  bool value = false;
  PropertyEditTransactionResult<bool> result;
  auto draw = [&] {
    result = DrawPropertyTransaction("Enabled", &value);
  };

  RunFrame(draw);
  ClickAt(draw, item_min_.x + frame_height_ * 0.5f, CenterY());
  EXPECT_TRUE(value);
  EXPECT_TRUE(result.changed);
  EXPECT_TRUE(result.committed);
  EXPECT_FALSE(result.cancelled);
  EXPECT_FALSE(result.before_value);
  EXPECT_TRUE(result.after_value);

  bool read_only_value = false;
  PropertyEditTransactionResult<bool> read_only_result;
  auto draw_readonly = [&] {
    read_only_result = DrawPropertyTransaction(
        "Locked", &read_only_value,
        {.tooltip = "Disabled reason", .read_only = true});
  };
  RunFrame(draw_readonly);
  ClickAt(draw_readonly, item_min_.x + frame_height_ * 0.5f, CenterY());
  EXPECT_FALSE(read_only_value);
  EXPECT_FALSE(read_only_result.changed);
  EXPECT_FALSE(read_only_result.committed);
}

TEST_F(PropertyTransactionTest, ScalarOverloadsCommitOnEnter) {
  std::uint8_t u8_val = 10;
  std::uint16_t u16_val = 200;
  std::uint32_t u32_val = 3000;
  float f_val = 1.5f;
  double d_val = 2.5;

  PropertyEditTransactionResult<std::uint8_t> u8_res;
  PropertyEditTransactionResult<std::uint16_t> u16_res;
  PropertyEditTransactionResult<std::uint32_t> u32_res;
  PropertyEditTransactionResult<float> f_res;
  PropertyEditTransactionResult<double> d_res;

  auto draw_u8 = [&] {
    u8_res = DrawPropertyTransaction("##U8", &u8_val);
  };
  RunFrame(draw_u8);
  ClickAt(draw_u8, item_min_.x + 12.0f, CenterY());
  RunFrame(draw_u8, [](ImGuiIO& io) { io.AddInputCharactersUTF8("25"); });
  RunFrame(draw_u8, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, true); });
  EXPECT_EQ(u8_val, 25);
  EXPECT_TRUE(u8_res.committed);
  EXPECT_EQ(u8_res.before_value, 10);
  EXPECT_EQ(u8_res.after_value, 25);
  RunFrame(draw_u8, [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, false); });

  auto draw_float = [&] {
    f_res = DrawPropertyTransaction("##F", &f_val);
  };
  RunFrame(draw_float);
  ClickAt(draw_float, item_min_.x + 12.0f, CenterY());
  RunFrame(draw_float, [](ImGuiIO& io) { io.AddInputCharactersUTF8("4.25"); });
  RunFrame(draw_float,
           [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, true); });
  EXPECT_FLOAT_EQ(f_val, 4.25f);
  EXPECT_TRUE(f_res.committed);
  EXPECT_FLOAT_EQ(f_res.before_value, 1.5f);
  EXPECT_FLOAT_EQ(f_res.after_value, 4.25f);
  RunFrame(draw_float,
           [](ImGuiIO& io) { io.AddKeyEvent(ImGuiKey_Enter, false); });

  // Exercise remaining overloads to ensure clean instantiation & tracking.
  RunFrame([&] {
    u16_res = DrawPropertyTransaction("##U16", &u16_val);
    u32_res = DrawPropertyTransaction("##U32", &u32_val);
    d_res = DrawPropertyTransaction("##D", &d_val);
  });
  EXPECT_FALSE(u16_res.committed);
  EXPECT_FALSE(u32_res.committed);
  EXPECT_FALSE(d_res.committed);
  EXPECT_EQ(u16_val, 200);
  EXPECT_EQ(u32_val, 3000u);
  EXPECT_DOUBLE_EQ(d_val, 2.5);
}

TEST_F(PropertyTransactionTest, DisabledWidgetSupportsHoverTooltip) {
  int value = 12;
  bool hovered_disabled = false;
  auto draw = [&] {
    DrawProperty("##ReadOnlyInt", &value,
                 {.tooltip = "Read-only field", .read_only = true});
    hovered_disabled =
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
  };

  RunFrame(draw);
  RunFrame(draw, [&](ImGuiIO& io) {
    io.AddMousePosEvent(item_min_.x + 12.0f, CenterY());
  });
  EXPECT_TRUE(hovered_disabled);
}

class UiHelpersMicroPrimitivesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    IMGUI_CHECKVERSION();
    context_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(context_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  }

  void TearDown() override {
    ImGui::DestroyContext(context_);
    context_ = nullptr;
  }

  void RunFrame(const std::function<void()>& draw,
                const std::function<void(ImGuiIO&)>& inject_events = {},
                bool focus_host = true) {
    ImGuiIO& io = ImGui::GetIO();
    if (inject_events) {
      inject_events(io);
    }

    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(400.0f, 200.0f), ImGuiCond_Always);
    if (focus_host) {
      ImGui::SetNextWindowFocus();
    }
    ImGui::Begin(
        "UiHelpersHost", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    draw();
    item_min_ = ImGui::GetItemRectMin();
    item_max_ = ImGui::GetItemRectMax();
    frame_height_ = ImGui::GetFrameHeight();
    ImGui::End();
    ImGui::EndFrame();
  }

  float CenterY() const { return (item_min_.y + item_max_.y) * 0.5f; }

  void ClickAt(const std::function<void()>& draw, float x, float y) {
    RunFrame(draw, [=](ImGuiIO& io) { io.AddMousePosEvent(x, y); });
    RunFrame(draw, [](ImGuiIO& io) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    });
    RunFrame(draw, [](ImGuiIO& io) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    });
  }

  ImGuiContext* context_ = nullptr;
  ImVec2 item_min_{};
  ImVec2 item_max_{};
  float frame_height_ = 0.0f;
};

TEST_F(UiHelpersMicroPrimitivesTest, EditorKeyGuardRespectsFocusPopupsAndText) {
  bool can_focused = false;
  bool can_unfocused_allowed = false;

  // Focused window, no popup, no text input.
  RunFrame([&] {
    can_focused = EditorKeyGuard::CanProcessShortcuts(true);
    can_unfocused_allowed = EditorKeyGuard::CanProcessShortcuts(false);
  });
  EXPECT_TRUE(can_focused);
  EXPECT_TRUE(can_unfocused_allowed);

  // Unfocused window: require_window_focused=true blocks, false allows.
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(200.0f, 100.0f), ImGuiCond_Always);
  ImGui::Begin("FirstWindow");
  can_focused = EditorKeyGuard::CanProcessShortcuts(true);
  can_unfocused_allowed = EditorKeyGuard::CanProcessShortcuts(false);
  ImGui::End();
  ImGui::SetNextWindowPos(ImVec2(240.0f, 20.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(200.0f, 100.0f), ImGuiCond_Always);
  ImGui::SetNextWindowFocus();
  ImGui::Begin("SecondWindow");
  ImGui::End();
  ImGui::EndFrame();
  // On the frame SecondWindow steals focus during its Begin(), FirstWindow ran
  // earlier; run a second frame so SecondWindow is the active NavWindow.
  ImGui::NewFrame();
  ImGui::Begin("FirstWindow");
  can_focused = EditorKeyGuard::CanProcessShortcuts(true);
  can_unfocused_allowed = EditorKeyGuard::CanProcessShortcuts(false);
  ImGui::End();
  ImGui::Begin("SecondWindow");
  ImGui::End();
  ImGui::EndFrame();
  EXPECT_FALSE(can_focused);
  EXPECT_TRUE(can_unfocused_allowed);

  // Open popup blocks shortcuts regardless of require_window_focused.
  bool open_popup = true;
  RunFrame([&] {
    if (open_popup) {
      ImGui::OpenPopup("GuardBlocker");
      open_popup = false;
    }
    if (ImGui::BeginPopup("GuardBlocker")) {
      ImGui::TextUnformatted("Blocking");
      ImGui::EndPopup();
    }
    can_focused = EditorKeyGuard::CanProcessShortcuts(true);
    can_unfocused_allowed = EditorKeyGuard::CanProcessShortcuts(false);
  });
  EXPECT_FALSE(can_focused);
  EXPECT_FALSE(can_unfocused_allowed);

  // Active text input sets io.WantTextInput -> blocks shortcuts.
  char text_buf[64] = "";
  auto draw_text = [&] {
    ImGui::InputText("##Text", text_buf, sizeof(text_buf));
    can_focused = EditorKeyGuard::CanProcessShortcuts(true);
    can_unfocused_allowed = EditorKeyGuard::CanProcessShortcuts(false);
  };
  RunFrame(draw_text);
  ClickAt(draw_text, item_min_.x + 12.0f, CenterY());
  RunFrame(draw_text);
  EXPECT_TRUE(ImGui::GetIO().WantTextInput);
  EXPECT_FALSE(can_focused);
  EXPECT_FALSE(can_unfocused_allowed);
}

TEST_F(UiHelpersMicroPrimitivesTest, EditorKeyGuardDetectsModifiers) {
  bool mod = false;
  RunFrame([&] { mod = EditorKeyGuard::IsModifierHeld(); });
  EXPECT_FALSE(mod);

  RunFrame([&] { mod = EditorKeyGuard::IsModifierHeld(); },
           [](ImGuiIO& io) { io.AddKeyEvent(ImGuiMod_Ctrl, true); });
  EXPECT_TRUE(mod);

  RunFrame([&] { mod = EditorKeyGuard::IsModifierHeld(); },
           [](ImGuiIO& io) {
             io.AddKeyEvent(ImGuiMod_Ctrl, false);
             io.AddKeyEvent(ImGuiMod_Alt, true);
           });
  EXPECT_TRUE(mod);

  RunFrame([&] { mod = EditorKeyGuard::IsModifierHeld(); },
           [](ImGuiIO& io) {
             io.AddKeyEvent(ImGuiMod_Alt, false);
             io.AddKeyEvent(ImGuiMod_Super, true);
           });
  EXPECT_TRUE(mod);

  RunFrame([&] { mod = EditorKeyGuard::IsModifierHeld(); },
           [](ImGuiIO& io) { io.AddKeyEvent(ImGuiMod_Super, false); });
  EXPECT_FALSE(mod);
}

TEST_F(UiHelpersMicroPrimitivesTest, SearchBoxEditsAndClearsInline) {
  char query[64] = "";
  bool changed = false;
  auto draw = [&] {
    changed = SearchBox("main_search", query, sizeof(query), "Find...", 180.0f);
  };

  RunFrame(draw);
  EXPECT_FALSE(changed);

  ClickAt(draw, item_min_.x + 12.0f, CenterY());
  RunFrame(draw, [](ImGuiIO& io) { io.AddInputCharactersUTF8("link"); });
  EXPECT_TRUE(changed);
  EXPECT_STREQ(query, "link");

  // Re-run one frame so item_max_ includes the newly revealed clear button.
  RunFrame(draw);
  EXPECT_FALSE(changed);
  const float clear_x = item_max_.x - frame_height_ * 0.5f;
  ClickAt(draw, clear_x, CenterY());
  EXPECT_TRUE(changed);
  EXPECT_STREQ(query, "");

  // Safe inside tables with both empty and populated text.
  char table_query[32] = "seed";
  RunFrame([&] {
    if (ImGui::BeginTable("SearchTable", 2)) {
      ImGui::TableNextColumn();
      ImGui::TextUnformatted("Filter");
      ImGui::TableNextColumn();
      SearchBox("table_search", table_query, sizeof(table_query));
      ImGui::EndTable();
    }
  });
  SUCCEED();
}

TEST_F(UiHelpersMicroPrimitivesTest, ZoomControlStepsResetsAndClamps) {
  float zoom = 1.0f;
  bool changed = false;
  auto draw = [&] {
    changed = ZoomControl("canvas_zoom", &zoom, 0.25f, 8.0f, 0.25f, 1.0f);
  };

  RunFrame(draw);
  EXPECT_FALSE(changed);
  EXPECT_FLOAT_EQ(zoom, 1.0f);

  // "+" button on the right edge of the cluster.
  ClickAt(draw, item_max_.x - frame_height_ * 0.5f, CenterY());
  EXPECT_TRUE(changed);
  EXPECT_FLOAT_EQ(zoom, 1.25f);

  // "-" button on the left edge of the cluster.
  ClickAt(draw, item_min_.x + frame_height_ * 0.5f, CenterY());
  EXPECT_TRUE(changed);
  EXPECT_FLOAT_EQ(zoom, 1.0f);

  // Clicking reset button while already at default_zoom is a no-op.
  ClickAt(draw, (item_min_.x + item_max_.x) * 0.5f, CenterY());
  EXPECT_FALSE(changed);
  EXPECT_FLOAT_EQ(zoom, 1.0f);

  // Reset from 2.0f back to 1.0f.
  zoom = 2.0f;
  RunFrame(draw);
  ClickAt(draw, (item_min_.x + item_max_.x) * 0.5f, CenterY());
  EXPECT_TRUE(changed);
  EXPECT_FLOAT_EQ(zoom, 1.0f);

  // Upper clamp to max_zoom and disabled "+" at ceiling.
  zoom = 7.9f;
  RunFrame(draw);
  ClickAt(draw, item_max_.x - frame_height_ * 0.5f, CenterY());
  EXPECT_TRUE(changed);
  EXPECT_FLOAT_EQ(zoom, 8.0f);
  ClickAt(draw, item_max_.x - frame_height_ * 0.5f, CenterY());
  EXPECT_FALSE(changed);
  EXPECT_FLOAT_EQ(zoom, 8.0f);

  // Lower clamp to min_zoom and disabled "-" at floor.
  zoom = 0.35f;
  RunFrame(draw);
  ClickAt(draw, item_min_.x + frame_height_ * 0.5f, CenterY());
  EXPECT_TRUE(changed);
  EXPECT_FLOAT_EQ(zoom, 0.25f);
  ClickAt(draw, item_min_.x + frame_height_ * 0.5f, CenterY());
  EXPECT_FALSE(changed);
  EXPECT_FLOAT_EQ(zoom, 0.25f);
}

TEST_F(UiHelpersMicroPrimitivesTest, DisabledTooltipAndSaveScopeBannerRender) {
  bool disabled_hovered = false;
  ImVec2 btn_min{};
  ImVec2 btn_max{};
  auto draw = [&] {
    {
      DisabledScope disabled(true);
      ImGui::Button("Locked Action");
    }
    btn_min = ImGui::GetItemRectMin();
    btn_max = ImGui::GetItemRectMax();
    DisabledTooltip("Open a ROM first");
    disabled_hovered =
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
    SaveScopeBanner("ROM", "Applies changes to the working ROM copy");
    SaveScopeBanner("Project");
  };

  RunFrame(draw);
  RunFrame(draw, [&](ImGuiIO& io) {
    io.AddMousePosEvent((btn_min.x + btn_max.x) * 0.5f,
                        (btn_min.y + btn_max.y) * 0.5f);
  });
  EXPECT_TRUE(disabled_hovered);

  // Narrow window triggers wrapped secondary detail without cursor assertions.
  ImGui::NewFrame();
  ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(140.0f, 120.0f), ImGuiCond_Always);
  ImGui::Begin("NarrowBannerHost");
  SaveScopeBanner("ROM", "Very long detail line that wraps cleanly");
  ImGui::End();
  ImGui::EndFrame();
  SUCCEED();
}

TEST_F(PropertyInspectorTest,
       ComputePropertyLabelColumnWidthScalesWithFontAndClampsToAvail) {
  const float default_w = ComputePropertyLabelColumnWidth(400.0f);
  EXPECT_GT(default_w, 60.0f);
  EXPECT_LE(default_w, 400.0f * 0.45f + 1.0f);

  // Larger font scale increases preferred column width when space permits.
  // ImGui 1.93 updates GetFontSize() from FontScaleMain at NewFrame().
  ImGui::EndFrame();
  ImGui::GetStyle().FontScaleMain = 1.5f;
  ImGui::NewFrame();
  const float large_w = ComputePropertyLabelColumnWidth(600.0f);
  EXPECT_GT(large_w, default_w);
  ImGui::EndFrame();
  ImGui::GetStyle().FontScaleMain = 1.0f;
  ImGui::NewFrame();

  // Tight pane clamps cleanly to max_ratio.
  const float tight_w = ComputePropertyLabelColumnWidth(180.0f, 12.0f, 0.45f);
  EXPECT_LE(tight_w, 180.0f * 0.45f + 1.0f);
}

TEST_F(PropertyInspectorTest, ResolveTooltipPrefersDisabledReasonWhenReadOnly) {
  PropertyOptions editable;
  editable.tooltip = "Edits value";
  editable.disabled_reason = "ROM is read-only";
  EXPECT_STREQ(property_inspector_internal::ResolveTooltip(editable),
               "Edits value");

  PropertyOptions locked = editable;
  locked.read_only = true;
  EXPECT_STREQ(property_inspector_internal::ResolveTooltip(locked),
               "ROM is read-only");

  PropertyOptions locked_default;
  locked_default.read_only = true;
  EXPECT_STREQ(property_inspector_internal::ResolveTooltip(locked_default),
               "Read-only");
}

TEST_F(PropertyInspectorTest,
       DrawPropertyWithIconAndTabularNumericValuesPreservesValues) {
  ASSERT_TRUE(ImGui::Begin("PropertyTabularHost"));
  ASSERT_TRUE(BeginPropertyTable("##prop_tabular_test"));

  std::uint16_t addr = 0x1234;
  int count = 42;
  PropertyOptions opts;
  opts.icon = "\xef\x80\x82";
  opts.read_only = true;
  opts.disabled_reason = "Locked during verification";
  EXPECT_FALSE(DrawPropertyHex("Address", &addr, opts));
  EXPECT_FALSE(DrawProperty("Count", &count, opts));
  EXPECT_EQ(addr, 0x1234u);
  EXPECT_EQ(count, 42);

  EndPropertyTable();
  ImGui::End();
}

}  // namespace
}  // namespace gui
}  // namespace yaze
