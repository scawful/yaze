#ifndef YAZE_APP_EMU_UI_EMULATOR_UI_H_
#define YAZE_APP_EMU_UI_EMULATOR_UI_H_

#include "imgui/imgui.h"

namespace yaze {
namespace emu {

// Forward declarations
class Emulator;
class Snes;

namespace ui {

/**
 * @brief Tracks temporary Tab-hold turbo mode without clobbering the manual
 * Turbo checkbox toggle.
 */
struct TurboHoldState {
  bool tab_held_active = false;
  bool turbo_before_tab = false;
};

/**
 * @brief Returns true when emulator keyboard shortcuts (Space, F10, F1, Tab)
 * may safely execute without colliding with text input or modal popups.
 */
bool ShouldHandleEmulatorShortcuts(bool want_text_input, bool any_popup_open);

/**
 * @brief Resolves the effective turbo mode across Tab hold/release transitions
 * while preserving the user's manual Turbo toggle state.
 */
bool ComputeTurboModeForTabHold(bool tab_pressed, bool shortcuts_allowed,
                                bool current_turbo, TurboHoldState* state);

/**
 * @brief Main emulator UI interface - renders the emulator window
 */
void RenderEmulatorInterface(Emulator* emu);

/**
 * @brief Navigation bar with play/pause, step, reset controls
 */
void RenderNavBar(Emulator* emu);

/**
 * @brief SNES PPU output display
 */
void RenderSnesPpu(Emulator* emu);

/**
 * @brief Performance metrics (FPS, frame time, audio status)
 */
void RenderPerformanceMonitor(Emulator* emu);

/**
 * @brief Save States panel with truthful disabled state until slot I/O is wired
 */
void RenderSaveStates(Emulator* emu);

/**
 * @brief Keyboard shortcuts help overlay (F1 in modern emulators)
 */
void RenderKeyboardShortcuts(bool* show);

/**
 * @brief Virtual SNES controller for testing input without keyboard
 * Useful for debugging input issues - bypasses keyboard capture entirely
 */
void RenderVirtualController(Emulator* emu);

}  // namespace ui
}  // namespace emu
}  // namespace yaze

#endif  // YAZE_APP_EMU_UI_EMULATOR_UI_H_
