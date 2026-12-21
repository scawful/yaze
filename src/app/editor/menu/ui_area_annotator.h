#ifndef YAZE_APP_EDITOR_MENU_UI_AREA_ANNOTATOR_H_
#define YAZE_APP_EDITOR_MENU_UI_AREA_ANNOTATOR_H_

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/menu/ui_component_browser.h"

namespace yaze::editor {

struct UiRectPx {
  float x = 0.0f;
  float y = 0.0f;
  float w = 0.0f;
  float h = 0.0f;
};

struct UiNormalizedRect {
  float x = 0.0f;
  float y = 0.0f;
  float w = 0.0f;
  float h = 0.0f;
};

struct UiAnnotatorContext {
  std::string active_editor;
  std::string active_category;
  std::string project_path;
  std::string rom_path;
  std::string detail_context;
  std::filesystem::path output_dir;
  std::function<std::string(std::string_view)> resolve_panel_display_name;
  std::function<void(const std::string&)> notify_toast;
  size_t session_id = 0;
};

struct UiAnnotationTarget {
  std::string panel_id;
  std::string panel_display_name;
  std::string window_name;
  UiRectPx viewport_rect;
  UiNormalizedRect normalized_rect;
  UiRectPx window_relative_rect;
  float ui_scale = 1.0f;
};

struct UiAnnotationRecord {
  std::string id;
  std::string created_utc;
  std::string note;
  std::string active_editor;
  std::string active_category;
  std::string detail_context;
  std::string project_path;
  std::string rom_path;
  UiAnnotationTarget target;
  std::filesystem::path saved_json_path;
  std::filesystem::path saved_markdown_path;
  size_t session_id = 0;  // In-memory pin scope only.
  bool preserve_only = false;
  bool whole_panel = false;
  std::string preserve;
  std::string component_key;
};

/**
 * @brief Interactive UI region capture and agent feedback annotator.
 *
 * Renders an optional full-viewport capture scrim and marquee/click selector,
 * resolves the underlying ImGui window/panel target in reverse Z-order,
 * presents an em-scaled feedback popover, and writes structured Markdown/JSON
 * prompts alongside numbered viewport pins and a saved-feedback viewer.
 */
class UiAreaAnnotator {
 public:
  UiAreaAnnotator() = default;
  ~UiAreaAnnotator() = default;

  void ToggleCapture();
  void StartCapture();
  void CancelCapture();

  bool is_capturing() const { return capturing_; }
  bool show_pins() const { return show_pins_; }
  void set_show_pins(bool show_pins) { show_pins_ = show_pins; }
  bool is_viewer_open() const { return viewer_open_; }
  void SetViewerOpen(bool open) { viewer_open_ = open; }
  void OpenComponents() { components_open_ = true; }
  bool is_popover_open() const { return popover_open_; }

  const std::vector<UiAnnotationRecord>& annotations() const {
    return annotations_;
  }
  const UiAnnotationTarget& pending_target() const { return pending_target_; }
  void AddAnnotation(UiAnnotationRecord record) {
    annotations_.push_back(std::move(record));
  }
  void ClearAnnotations() { annotations_.clear(); }
  bool RemoveAnnotation(size_t index);

  void DrawOverlay(const UiAnnotatorContext& ctx);

  static UiAnnotationTarget ResolveTargetForRect(
      const UiRectPx& viewport_rect, const UiAnnotatorContext& ctx = {});
  static std::string FormatAgentPrompt(const UiAnnotationRecord& record);
  static std::string FormatBatchAgentPrompt(
      const std::vector<UiAnnotationRecord>& records);
  static absl::StatusOr<UiAnnotationRecord> SaveAnnotationToDirectory(
      UiAnnotationRecord record, const std::filesystem::path& output_dir);

 private:
  void DrawCaptureOverlay(const UiAnnotatorContext& ctx);
  void DrawFeedbackPopover(const UiAnnotatorContext& ctx);
  void DrawSavedPins(const UiAnnotatorContext& ctx) const;
  void DrawSavedViewerWindow(const UiAnnotatorContext& ctx);
  void FinalizeSelection(const UiRectPx& viewport_rect,
                         const UiAnnotatorContext& ctx);
  UiAnnotationRecord BuildDraftRecord(const UiAnnotatorContext& ctx) const;
  static std::filesystem::path ResolveDefaultOutputDirectory();

  bool capturing_ = false;
  bool bring_overlay_to_front_ = false;
  bool dragging_ = false;
  bool show_pins_ = false;
  bool viewer_open_ = false;
  bool popover_open_ = false;
  bool open_popover_next_frame_ = false;
  bool focus_note_next_frame_ = false;

  float drag_start_x_ = 0.0f;
  float drag_start_y_ = 0.0f;
  float drag_current_x_ = 0.0f;
  float drag_current_y_ = 0.0f;

  UiAnnotationTarget pending_target_;
  UiComponentBrowser components_;
  bool components_open_ = false;
  bool preserve_only_ = false;
  bool whole_panel_ = false;
  std::string preserve_;
  std::string component_key_;
  std::string note_buffer_;
  std::string popover_error_;
  std::vector<UiAnnotationRecord> annotations_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_MENU_UI_AREA_ANNOTATOR_H_
