#include "app/emu/input/input_backend.h"

#include <gtest/gtest.h>

#include "app/emu/input/input_manager.h"
#include "app/emu/snes.h"
#include "app/platform/sdl_compat.h"
#include "imgui/imgui.h"

namespace yaze::emu::input {
namespace {

TEST(InputBackendTest, KeyboardCaptureHonorsForceGameInput) {
  InputManager manager;
  ASSERT_TRUE(manager.Initialize());
  auto config = manager.GetConfig();
  EXPECT_TRUE(config.ignore_imgui_text_input);
  config.ignore_imgui_text_input = false;
  manager.SetConfig(config);
  EXPECT_FALSE(manager.GetConfig().ignore_imgui_text_input);

  // Inject SDL key events without a window or a physical keyboard.
  auto* backend = manager.backend();
  config = manager.GetConfig();
  config.continuous_polling = false;
  backend->SetConfig(config);
  auto key = [&](int code, bool down) {
    SDL_Event event{};
    event.type = down ? platform::kEventKeyDown : platform::kEventKeyUp;
#ifdef YAZE_USE_SDL3
    event.key.key = code;
#else
    event.key.keysym.sym = code;
#endif
    manager.ProcessEvent(&event);
  };
  auto* previous = ImGui::GetCurrentContext();
  auto* ctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(ctx);
  key(config.key_a, true);
  key(config.key_left, true);
  auto snes = std::make_unique<Snes>();
  auto latch = [&] {
    manager.Poll(snes.get());
    snes->HandleInput();
    EXPECT_EQ(snes->GetPortAutoRead(1), 0);
    return snes->GetPortAutoRead(0);
  };
  constexpr uint16_t kLeftAndA = 0x0280;
  EXPECT_EQ(latch(), kLeftAndA);
  ImGui::GetIO().WantTextInput = true;
  EXPECT_EQ(latch(), 0);
  config.ignore_imgui_text_input = true;
  backend->SetConfig(config);
  EXPECT_EQ(latch(), kLeftAndA);
  key(config.key_a, false);
  key(config.key_left, false);
  EXPECT_EQ(latch(), 0);
  ImGui::DestroyContext(ctx);
  ImGui::SetCurrentContext(previous);
}

TEST(InputBackendTest, ControllerStateTracksButtons) {
  ControllerState state;

  EXPECT_FALSE(state.IsPressed(SnesButton::A));
  state.SetButton(SnesButton::A, true);
  EXPECT_TRUE(state.IsPressed(SnesButton::A));

  state.SetButton(SnesButton::A, false);
  EXPECT_FALSE(state.IsPressed(SnesButton::A));
}

TEST(InputBackendTest, ApplyDefaultKeyBindingsFillsUnsetKeys) {
  InputConfig config;
  config.key_a = 1234;

  ApplyDefaultKeyBindings(config);

  EXPECT_EQ(config.key_a, 1234);
  EXPECT_EQ(config.key_b, platform::kKeyZ);
  EXPECT_EQ(config.key_x, platform::kKeyS);
  EXPECT_EQ(config.key_y, platform::kKeyA);
  EXPECT_EQ(config.key_l, platform::kKeyD);
  EXPECT_EQ(config.key_r, platform::kKeyC);
  EXPECT_EQ(config.key_start, platform::kKeyReturn);
  EXPECT_EQ(config.key_select, platform::kKeyRShift);
  EXPECT_EQ(config.key_up, platform::kKeyUp);
  EXPECT_EQ(config.key_down, platform::kKeyDown);
  EXPECT_EQ(config.key_left, platform::kKeyLeft);
  EXPECT_EQ(config.key_right, platform::kKeyRight);
}

}  // namespace
}  // namespace yaze::emu::input
