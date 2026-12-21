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
//              {"do": "click", "ref": "widget:GuardSight"},
//              {"do": "panel", "id": "graphics.sheet_browser_v2"},
//              {"do": "panel", "id": "overworld.tile16_editor",
//               "floating": true, "pinned": true},
//              {"do": "layout_preset", "name": "Desktop Studio"},
//              {"do": "sheet", "id": 224},
//              {"do": "room", "id": 152},
//              {"do": "pointer", "name": "down", "room": 152, "x": 88, "y": 72},
//              {"do": "pointer", "name": "move", "room": 152, "x": 104, "y": 72},
//              {"do": "pointer", "name": "up", "room": 152, "x": 104, "y": 72},
//              {"do": "shortcut", "name": "undo"},
//              {"do": "editor", "name": "Overworld"},
//              {"do": "map", "id": 144, "tile_x": 31, "tile_y": 3},
//              {"do": "pointer", "name": "click", "map": 144, "x": 504, "y": 56},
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
// "graphics_baseline" samples an open indexed map source once and compares
// later UI preview requests against it. Use after Edit Graphics and before
// a real pointer stroke. It does not trigger additional preview updates.
// In Overworld, {"do":"tile16","id":1687,"quadrant":1} selects the editable
// tile and its 1-based Q1..Q4 without discarding pending edits. Use a "click"
// with "ref":"panel:overworld.tile16_editor/Edit Graphics Q1" to press the
// displayed action. "widget:" resolves a registered, visible label instead.
// "pointer" sends click, right_click, down, move or up through the test engine.
// Coordinates are logical app pixels, pixels in the named visible room or map,
// or local pixels 0..7 on the focused source tile when "source":true.
// "shortcut" sends undo, redo, save, escape, space_down or space_up.
// Use a disposable project for edits.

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
    kPointer,
    kShortcut,
    kPanel,
    kLayoutPreset,
    kSheet,
    kGraphicsBaseline,
    kRoom,
    kMap,
    kTile16,
    kCapture,
  };
  Kind kind = Kind::kWaitFrames;
  std::string action;  // The "do" value, echoed in result.json.
  int frames = 0;
  int timeout_ms = 0;
  int width = 0;
  int height = 0;
  int x = 0;
  int y = 0;
  float value = 0.0f;
  bool show = false;      // Status bar: shown or hidden.
  bool floating = false;  // Panel: pop out of the dock.
  bool pinned = false;    // Panel: remain open across editor switches.
  bool source = false;    // Pointer: pixel in the focused 8x8 source canvas.
  std::string name;       // Theme, editor, drawer, preset or capture name.
  std::string ref;        // Click: ImGui test engine reference.
  std::string panel;      // Panel: window id, e.g. "dungeon.workbench".
  int sheet = -1;         // Sheet: graphics sheet id (0-0xFF).
  int room = -1;          // Room: dungeon room id.
  int map = -1;      // Overworld map id. Pointer coordinates are local pixels.
  int tile16 = -1;   // Overworld Tile16. Selection honors pending edits.
  int quadrant = 1;  // 1..4 as labeled in the Tile16 workbench.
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
