#ifndef YAZE_APP_EDITOR_SHELL_FEEDBACK_UI_FRICTION_REPORT_H_
#define YAZE_APP_EDITOR_SHELL_FEEDBACK_UI_FRICTION_REPORT_H_

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace yaze::editor {

// One "report UI friction" capture: what the user saw and where the mouse was.
// Pure data; UiFrictionReporter fills it from live ImGui/editor state.
struct UiFrictionReport {
  struct HoveredWidget {
    std::string id;    // WidgetIdRegistry full path
    std::string type;  // "button", "canvas", ...
    std::string label;
    std::string window_name;  // Window the registry last saw it in
    unsigned int imgui_id = 0;
  };

  absl::Time captured_at = absl::UnixEpoch();
  std::string note;

  // Editor and layout state at capture time.
  std::string active_editor;  // "Overworld", "Dungeon", ... or "None"
  std::string editor_context_title;
  std::string editor_context_subtitle;

  struct Scene {
    std::string target;
    std::string details;
    std::string project;
    std::string loaded_rom_hash;
    bool unsaved = false;
  };
  std::optional<Scene> scene;
  std::vector<std::string> open_panels;
  std::string theme;
  float interface_scale = 1.0f;
  float font_scale = 1.0f;

  // Build identity.
  std::string yaze_version;
  std::string yaze_commit;

  // Mouse target at capture time.
  float mouse_x = 0.0f;
  float mouse_y = 0.0f;
  std::string hovered_window;       // Innermost ImGui window under the mouse
  std::string hovered_root_window;  // Its top-level window
  unsigned int hovered_imgui_id = 0;
  std::optional<HoveredWidget> hovered_widget;

  // Main window size in points and its framebuffer scale.
  float display_width = 0.0f;
  float display_height = 0.0f;
  float framebuffer_scale = 1.0f;

  // Screenshot file name inside the report folder, or empty with a reason.
  std::string screenshot_file;
  std::string screenshot_error;
};

inline constexpr char kUiFrictionReportFile[] = "report.json";
inline constexpr char kUiFrictionScreenshotFile[] = "screenshot.png";
inline constexpr char kUiFrictionPendingDir[] = ".pending";
inline constexpr int kUiFrictionReportSchema = 1;

// UTC folder name for a capture time, e.g. "20261125T031522Z".
std::string FormatUiFrictionFolderName(absl::Time captured_at);

// Report root. YAZE_UI_FRICTION_DIR wins; otherwise the Oracle of Secrets AFS
// scratchpad (~/.context/projects/oracle-of-secrets/scratchpad/ui_friction)
// when that scratchpad exists; otherwise <app data>/ui_friction.
absl::StatusOr<std::filesystem::path> ResolveUiFrictionRoot();

// Creates <root>/.pending/<folder name> for the screenshot. A second capture in
// the same second gets a "-2", "-3", ... suffix.
absl::StatusOr<std::filesystem::path> CreateUiFrictionStagingFolder(
    const std::filesystem::path& root, absl::Time captured_at);

// report.json contents (pretty-printed, trailing newline).
std::string BuildUiFrictionReportJson(const UiFrictionReport& report);

// Writes report.json into the staging folder, then moves the folder to
// <root>/<staging folder name>. Agents only see finished reports.
absl::StatusOr<std::filesystem::path> CommitUiFrictionReport(
    const std::filesystem::path& staging_dir, const std::filesystem::path& root,
    const UiFrictionReport& report);

// Removes a staging folder created by CreateUiFrictionStagingFolder. Refuses
// any path outside <root>/.pending.
absl::Status DiscardUiFrictionStaging(const std::filesystem::path& staging_dir,
                                      const std::filesystem::path& root);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SHELL_FEEDBACK_UI_FRICTION_REPORT_H_
