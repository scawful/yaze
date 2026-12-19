#ifndef YAZE_APP_EDITOR_MESSAGE_PANELS_MESSAGE_EDITOR_PANELS_H_
#define YAZE_APP_EDITOR_MESSAGE_PANELS_MESSAGE_EDITOR_PANELS_H_

#include <functional>
#include <string>

#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze {
namespace editor {

// =============================================================================
// WindowContent wrappers for MessageEditor panels
// =============================================================================

/**
 * @brief WindowContent for Message List
 */
class MessageListPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit MessageListPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "message.message_list"; }
  std::string GetDisplayName() const override { return "Message List"; }
  std::string GetIcon() const override { return ICON_MD_LIST; }
  std::string GetEditorCategory() const override { return "Message"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 10; }
  float GetPreferredWidth() const override { return 300.0f; }
  float GetPreferredHeight() const override { return 560.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

/**
 * @brief WindowContent for Message Editor
 */
class MessageEditorPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit MessageEditorPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "message.message_editor"; }
  std::string GetDisplayName() const override { return "Message Editor"; }
  std::string GetIcon() const override { return ICON_MD_EDIT; }
  std::string GetEditorCategory() const override { return "Message"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }
  int GetPriority() const override { return 20; }
  float GetPreferredWidth() const override { return 680.0f; }
  float GetPreferredHeight() const override { return 540.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

/**
 * @brief WindowContent for the shared message preview renderer.
 */
class MessagePreviewPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit MessagePreviewPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "message.preview"; }
  std::string GetDisplayName() const override { return "Message Preview"; }
  std::string GetIcon() const override { return ICON_MD_PREVIEW; }
  std::string GetEditorCategory() const override { return "Message"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 25; }
  float GetPreferredWidth() const override { return 380.0f; }
  float GetPreferredHeight() const override { return 320.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

/**
 * @brief WindowContent for Font Atlas
 */
class FontAtlasPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit FontAtlasPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "message.font_atlas"; }
  std::string GetDisplayName() const override { return "Font Atlas"; }
  std::string GetIcon() const override { return ICON_MD_FONT_DOWNLOAD; }
  std::string GetEditorCategory() const override { return "Message"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 30; }
  float GetPreferredWidth() const override { return 360.0f; }
  float GetPreferredHeight() const override { return 360.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

/**
 * @brief Load and inspect the project's expanded dialogue source.
 */
class ExpandedSourcePanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit ExpandedSourcePanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "message.expanded_source"; }
  std::string GetDisplayName() const override { return "Expanded Source"; }
  std::string GetIcon() const override { return ICON_MD_LIBRARY_ADD; }
  std::string GetEditorCategory() const override { return "Message"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 50; }
  float GetPreferredWidth() const override { return 520.0f; }
  float GetPreferredHeight() const override { return 460.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

/**
 * @brief WindowContent for Dictionary
 */
class DictionaryPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit DictionaryPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "message.dictionary"; }
  std::string GetDisplayName() const override { return "Dictionary"; }
  std::string GetIcon() const override { return ICON_MD_BOOK; }
  std::string GetEditorCategory() const override { return "Message"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 40; }
  float GetPreferredWidth() const override { return 360.0f; }
  float GetPreferredHeight() const override { return 420.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

/**
 * @brief Commands and symbols for the current message. The dictionary table
 * stays in DictionaryPanel.
 */
class MessageToolsPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit MessageToolsPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "message.tools"; }
  std::string GetDisplayName() const override { return "Message Tools"; }
  std::string GetIcon() const override { return ICON_MD_CONSTRUCTION; }
  std::string GetEditorCategory() const override { return "Message"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 35; }
  float GetPreferredWidth() const override { return 480.0f; }
  float GetPreferredHeight() const override { return 240.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

/**
 * @brief WindowContent for side-by-side multi-version comparison and locale
 * translation workspace.
 */
class MessageComparisonPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit MessageComparisonPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "message.comparison"; }
  std::string GetDisplayName() const override { return "Compare & Translate"; }
  std::string GetIcon() const override { return ICON_MD_COMPARE; }
  std::string GetEditorCategory() const override { return "Message"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 24; }
  float GetPreferredWidth() const override { return 820.0f; }
  float GetPreferredHeight() const override { return 540.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

/**
 * @brief WindowContent for per-message review status, comments and context
 */
class MessageReviewPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit MessageReviewPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "message.review"; }
  std::string GetDisplayName() const override { return "Dialogue Review"; }
  std::string GetIcon() const override { return ICON_MD_RATE_REVIEW; }
  std::string GetEditorCategory() const override { return "Message"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 22; }
  float GetPreferredWidth() const override { return 380.0f; }
  float GetPreferredHeight() const override { return 380.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_MESSAGE_PANELS_MESSAGE_EDITOR_PANELS_H_
