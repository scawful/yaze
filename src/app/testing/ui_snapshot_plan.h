#ifndef YAZE_APP_TESTING_UI_SNAPSHOT_PLAN_H_
#define YAZE_APP_TESTING_UI_SNAPSHOT_PLAN_H_

// A UI snapshot plan lists the surfaces a hidden (service-mode) yaze walks
// through and captures, so agents can check UI changes with screenshots
// instead of opening a window. scripts/agents/ui_snapshot.py writes the plan
// and passes its path in YAZE_UI_SNAPSHOT_PLAN. Format (schema_version 1):
//
//   {"schema_version": 1, "output_dir": "/abs/dir", "settle_frames": 12,
//    "steps": [{"do": "wait_ready", "timeout_ms": 120000},
//              {"do": "window_size", "width": 1600, "height": 1000},
//              {"do": "theme", "name": "Pure Black"},
//              {"do": "interface_scale", "value": 1.5},
//              {"do": "editor", "name": "Dungeon"},
//              {"do": "drawer", "name": "settings"},
//              {"do": "status_bar", "show": true},
//              {"do": "click", "ref": "##MainMenuBar/File"},
//              {"do": "panel", "id": "graphics.sheet_browser_v2"},
//              {"do": "layout_preset", "name": "Desktop Studio"},
//              {"do": "sheet", "id": 224},
//              {"do": "room", "id": 152},
//              {"do": "wait_frames", "frames": 30},
//              {"do": "capture", "name": "settings-pure-black",
//               "window": "##RightPanel"}]}
//
// Captures write <output_dir>/<name>.png; "window" crops to that ImGui
// window. "status_bar" shows or hides the global status bar for this run
// only (never saved). "panel" opens a registered window by id in the current
// session; "layout_preset" applies a named layout preset; "sheet" selects a
// graphics sheet (0-0xFF) in the Graphics editor; "room" focuses a dungeon
// room (0-0x3FF) in the Dungeon editor. The runner writes
// <output_dir>/result.json and quits.

#include <filesystem>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::test {

struct UiSnapshotStep {
  enum class Kind {
    kWaitReady,
    kWaitFrames,
    kWindowSize,
    kTheme,
    kInterfaceScale,
    kEditor,
    kDrawer,
    kStatusBar,
    kClick,
    kPanel,
    kLayoutPreset,
    kSheet,
    kRoom,
    kCapture,
  };
  Kind kind = Kind::kWaitFrames;
  std::string action;  // The "do" value, echoed in result.json.
  int frames = 0;
  int timeout_ms = 0;
  int width = 0;
  int height = 0;
  float value = 0.0f;
  bool show = false;  // Status bar: shown or hidden.
  std::string name;   // Theme, editor, drawer, preset or capture name.
  std::string ref;    // Click: ImGui test engine reference.
  std::string panel;  // Panel: window id, e.g. "dungeon.workbench".
  int sheet = -1;     // Sheet: graphics sheet id (0-0xFF).
  int room = -1;      // Room: dungeon room id.
  std::string native_review;
  int regular_entrance =
      -2;  // Omitted unless a room view explicitly selects an entrance.
  int placement = -1;  // Optional placed object or door index for a room.
  bool door = false;
  std::string window;  // Capture: optional ImGui window to crop to.
};

struct UiSnapshotPlan {
  std::filesystem::path output_dir;
  int settle_frames = 12;
  std::vector<UiSnapshotStep> steps;
};

// Drawer names accepted by the "drawer" step.
inline constexpr const char* kUiSnapshotDrawers[] = {
    "none",          "settings",   "project",   "help",
    "notifications", "properties", "proposals", "agent"};

// Parses and validates a plan. Rejects unknown actions, missing fields,
// relative output directories, and capture names that are not plain file
// names (letters, digits, '-', '_', '.'; unique within the plan).
absl::StatusOr<UiSnapshotPlan> ParseUiSnapshotPlan(const std::string& json);

}  // namespace yaze::test

#endif  // YAZE_APP_TESTING_UI_SNAPSHOT_PLAN_H_
