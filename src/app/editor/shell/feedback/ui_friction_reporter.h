#ifndef YAZE_APP_EDITOR_SHELL_FEEDBACK_UI_FRICTION_REPORTER_H_
#define YAZE_APP_EDITOR_SHELL_FEEDBACK_UI_FRICTION_REPORTER_H_

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "app/editor/shell/feedback/ui_friction_report.h"

namespace yaze::editor {

class EditorManager;
class ToastManager;

/**
 * One-key "Report UI Friction" capture.
 *
 * Begin() records editor state and the widget under the mouse, then asks for a
 * screenshot of the next frame (before any popup is drawn). When the
 * screenshot lands, a small popup asks for a one-line note; Send writes
 * <root>/<UTC timestamp>/{screenshot.png,report.json} and toasts the result.
 * When a modal dialog is already open the report is saved without a note, so
 * the dialog is not closed.
 */
class UiFrictionReporter {
 public:
  // Called once with the saved screenshot path, or with why it failed.
  using ScreenshotCallback =
      std::function<void(absl::StatusOr<std::string> saved_path)>;
  // Captures the whole main window to `path` (PNG) after the current frame
  // renders. Must invoke the callback on the UI thread.
  using ScreenshotRequester =
      std::function<void(const std::string& path, ScreenshotCallback)>;

  UiFrictionReporter(EditorManager* editor_manager, ToastManager& toasts);

  void SetScreenshotRequester(ScreenshotRequester requester) {
    screenshot_requester_ = std::move(requester);
  }

  // Shortcut / command palette entry point.
  void Begin();
  void BeginSceneReport(bool unsaved);
  // Draw every frame from the UI coordinator (top level, outside any window).
  void Draw();

  bool IsBusy() const { return state_ != State::kIdle; }

  static constexpr char kCommandName[] = "Help: Report UI Friction";

 private:
  enum class State {
    kIdle,
    kPendingCapture,      // Screenshot is requested on the next frame
    kAwaitingScreenshot,  // Requested; waiting for the render-thread callback
    kReady,               // Screenshot settled; open the popup next frame
    kOpen,                // Popup visible
  };

  void RequestScreenshot();
  void OnScreenshot(int generation, absl::StatusOr<std::string> saved_path);
  void DrawPopup();
  void Start(std::optional<UiFrictionReport::Scene> scene);
  void DrawScenePopup();
  void Send(bool ask_agent = false);
  size_t scene_session_ = 0;
  void Cancel();
  void Reset();

  EditorManager* editor_manager_;
  ToastManager& toasts_;
  ScreenshotRequester screenshot_requester_;

  State state_ = State::kIdle;
  bool save_without_note_ = false;
  int generation_ = 0;
  int begin_frame_ = 0;
  absl::Time screenshot_requested_at_ = absl::InfinitePast();
  std::filesystem::path root_;
  std::filesystem::path staging_dir_;
  UiFrictionReport report_;
  std::array<char, 512> note_buffer_{};
  std::string send_error_;
  bool focus_note_ = false;
  // Late screenshot callbacks check this before touching the reporter.
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};

// Fills editor, appearance, build and mouse fields from live state.
UiFrictionReport CollectUiFrictionContext(EditorManager* editor_manager);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SHELL_FEEDBACK_UI_FRICTION_REPORTER_H_
