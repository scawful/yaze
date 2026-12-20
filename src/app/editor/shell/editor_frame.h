#ifndef YAZE_APP_EDITOR_SHELL_EDITOR_FRAME_H_
#define YAZE_APP_EDITOR_SHELL_EDITOR_FRAME_H_

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "imgui/imgui.h"

namespace yaze::editor {

class UserSettings;

enum class EditorFrameSide {
  kLeft = 0,
  kRight = 1,
};

struct EditorViewStackInput {
  bool open = true;
  bool fill = false;
  float preferred_em = 8.0f;
  float min_em = 3.0f;
};

struct EditorViewStackLayout {
  std::vector<float> heights_px;
  bool needs_scroll = false;
  float content_height_px = 0.0f;
};

// Pure layout solver for a stacked column of collapsing views. Every section
// keeps its header; open bodies except the last are separated by splitters.
// Non-fill sections shrink proportionally toward `min_em` before the fill
// section drops below its own minimum. When even all minimums exceed
// `available_px`, `needs_scroll` is set true so callers can enable scrolling
// instead of clipping sections offscreen.
EditorViewStackLayout ResolveEditorViewStackHeights(
    const std::vector<EditorViewStackInput>& specs, float available_px,
    float em_px, float header_px, float splitter_px);

// Adjusts section `preferred_em` values in response to dragging the splitter
// immediately below `splitter_after_index` by `delta_em` (positive = downward).
// Handles borders above `fill`, borders adjacent to `fill`, and borders
// between two non-fill sections below `fill` without shifting unrelated panes.
bool ApplyEditorStackSplitterDrag(std::vector<EditorViewStackInput>& specs,
                                  int splitter_after_index, float delta_em,
                                  float max_preferred_em = 60.0f);

struct EditorViewRuntimeState {
  EditorFrameSide side = EditorFrameSide::kLeft;
  bool open = true;
  bool visible = true;
  float preferred_em = 8.0f;
  int order = -1;
};

struct EditorFrameState {
  float left_width_em = 18.0f;
  float right_width_em = 22.0f;
  bool show_left = true;
  bool show_right = true;
  std::map<std::string, EditorViewRuntimeState> views;

  // Populates missing view entries from `specs` without overwriting existing
  // persisted values, and normalizes per-side `order` indices.
  void EnsureViewsInitialized(const std::vector<struct EditorViewSpec>& specs);
  void ResetLayout(const std::vector<struct EditorViewSpec>& specs,
                   float default_left_width_em = 18.0f,
                   float default_right_width_em = 22.0f);
  std::vector<std::string> OrderedViewIds(EditorFrameSide side,
                                          bool visible_only = false) const;
  void NormalizeViewOrder(const std::vector<struct EditorViewSpec>& specs);
  // Swaps `id` with the preceding or following visible view on the same side.
  bool MoveViewUp(const std::string& id);
  bool MoveViewDown(const std::string& id);
  // Moves `drag_id` onto `target_side` immediately before `before_id` (or at
  // the end when `before_id` is empty or absent), renumbering per-side order.
  bool MoveViewBefore(const std::string& drag_id, EditorFrameSide target_side,
                      const std::string& before_id);
  bool SetViewSide(const std::string& id, EditorFrameSide side);
  bool SetViewVisible(const std::string& id, bool visible);
};

struct EditorViewSpec {
  std::string id;
  std::string title;
  std::string summary;
  EditorFrameSide default_side = EditorFrameSide::kLeft;
  bool open = true;
  bool fill = false;
  float preferred_em = 8.0f;
  float min_em = 3.0f;
  ImGuiWindowFlags body_flags = ImGuiWindowFlags_None;
  std::function<void(float body_height)> draw_body;
  // Transient absence must not overwrite the user's visibility or order.
  bool available = true;
};

struct EditorFrameConfig {
  std::string editor_id = "editor";
  std::string automation_prefix = "Editor";
  std::string document_title;
  std::string document_subtitle;
  bool has_unsaved_changes = false;
  bool can_save = false;
  std::string save_tooltip;
  std::function<void()> on_save;
  std::function<void()> draw_context;
  std::function<void()> draw_tools_menu;
  std::function<void()> draw_view_menu;
  std::function<void()> draw_center;
  std::function<void()> draw_bottom_bar;
  float default_left_width_em = 18.0f;
  float default_right_width_em = 22.0f;
  float min_sidebar_width_em = 14.0f;
  float max_sidebar_width_em = 36.0f;
  float max_preferred_em = 60.0f;
  bool show_top_bar = true;
  bool compact_sidebars = false;
  ImGuiWindowFlags center_flags = ImGuiWindowFlags_None;
};

struct EditorFrameSidebarWidthsPx {
  float left_px = 0.0f;
  float right_px = 0.0f;
  float center_px = 0.0f;
  float min_side_px = 0.0f;
  float max_left_px = 0.0f;
  float max_right_px = 0.0f;
};

// Computes scaled pixel sidebar & center widths from `em` settings while
// protecting a minimum center document area.
EditorFrameSidebarWidthsPx ResolveEditorFrameSidebarWidthsPx(
    const EditorFrameConfig& config, const EditorFrameState& state,
    float total_width_px, float em_px, float splitter_reserve_px,
    bool render_left, bool render_right);

struct EditorFrameDrawResult {
  bool layout_changed = false;
  bool layout_dirty_on_release = false;
  bool reset_requested = false;
};

// Draws one vertical stack of EditorViewSpec items bound to `state`. Caller-
// supplied `all_specs_for_reset` (optional) enables the "Reset layout" item in
// each header's context menu.
EditorFrameDrawResult DrawEditorViewStack(
    const char* stack_id, std::string_view automation_prefix,
    std::vector<EditorViewSpec*>& side_specs, EditorFrameState& state,
    const std::function<void()>& on_reset_layout = {},
    float max_preferred_em = 60.0f, bool compact_headers = false);

// Draws the unified non-docked editor frame (top bar, left stack, center
// document area, right stack, optional bottom bar) inside the current window.
// Never reads/writes ImGui dock state (`imgui.ini`) or calls `SetWindowFocus`.
EditorFrameDrawResult DrawEditorFrame(const EditorFrameConfig& config,
                                      std::vector<EditorViewSpec>& views,
                                      EditorFrameState& state);

// Loads persisted frame geometry and view order from `settings` into `state`
// and ensures all `specs` are initialized. Returns false when no saved entry
// existed for `editor_id`.
bool LoadEditorFrameStateFromSettings(const UserSettings& settings,
                                      const std::string& editor_id,
                                      const std::vector<EditorViewSpec>& specs,
                                      EditorFrameState* state);

// Saves `state` geometry, visibility, and per-view ordering into `settings`.
void SaveEditorFrameStateToSettings(UserSettings* settings,
                                    const std::string& editor_id,
                                    const EditorFrameState& state);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SHELL_EDITOR_FRAME_H_
