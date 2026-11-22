#ifndef YAZE_APP_EDITOR_SPRITE_PANELS_SPRITE_EDITOR_PANELS_H_
#define YAZE_APP_EDITOR_SPRITE_PANELS_SPRITE_EDITOR_PANELS_H_

#include <functional>
#include <string>

#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze {
namespace editor {

class SpriteCatalogPanel : public WindowContent {
 public:
  explicit SpriteCatalogPanel(std::function<void()> draw)
      : draw_(std::move(draw)) {}
  std::string GetId() const override { return "sprite.catalog"; }
  std::string GetDisplayName() const override { return "Sprite Catalog"; }
  std::string GetIcon() const override { return ICON_MD_SMART_TOY; }
  std::string GetEditorCategory() const override { return "Sprite"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 15; }
  bool IsVisibleByDefault() const override { return false; }
  float GetPreferredWidth() const override { return 900.0f; }
  void Draw(bool*) override {
    if (draw_)
      draw_();
  }

 private:
  std::function<void()> draw_;
};

// Every sprite ID in one list with placements, messages, notes and ideas.
class SpriteDirectoryPanel : public WindowContent {
 public:
  explicit SpriteDirectoryPanel(std::function<void()> draw)
      : draw_(std::move(draw)) {}
  std::string GetId() const override { return "sprite.directory"; }
  std::string GetDisplayName() const override { return "Sprite Directory"; }
  std::string GetIcon() const override { return ICON_MD_LIST_ALT; }
  std::string GetEditorCategory() const override { return "Sprite"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 16; }
  bool IsVisibleByDefault() const override { return false; }
  float GetPreferredWidth() const override { return 1000.0f; }
  void Draw(bool*) override {
    if (draw_)
      draw_();
  }

 private:
  std::function<void()> draw_;
};

// =============================================================================
// WindowContent wrappers for SpriteEditor panels
// =============================================================================

/**
 * @brief WindowContent for Vanilla Sprite Editor
 *
 * Displays the vanilla sprite browser and editor for ROM sprites.
 * Includes sprite list, canvas preview, and tile selector.
 */
class VanillaSpriteEditorPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit VanillaSpriteEditorPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "sprite.vanilla_editor"; }
  std::string GetDisplayName() const override { return "Vanilla Sprites"; }
  std::string GetIcon() const override { return ICON_MD_SMART_TOY; }
  std::string GetEditorCategory() const override { return "Sprite"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }
  int GetPriority() const override { return 10; }
  bool IsVisibleByDefault() const override { return true; }
  float GetPreferredWidth() const override { return 900.0f; }

  void Draw(bool* p_open) override {
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

/**
 * @brief WindowContent for Custom Sprite Editor (ZSM format)
 *
 * Allows creating and editing custom sprites in ZSM format.
 * Includes animation editor, properties panel, and user routines.
 */
class CustomSpriteEditorPanel : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit CustomSpriteEditorPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "sprite.custom_editor"; }
  std::string GetDisplayName() const override { return "Custom Sprites"; }
  std::string GetIcon() const override { return ICON_MD_ADD_CIRCLE; }
  std::string GetEditorCategory() const override { return "Sprite"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 20; }
  float GetPreferredWidth() const override { return 1000.0f; }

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

#endif  // YAZE_APP_EDITOR_SPRITE_PANELS_SPRITE_EDITOR_PANELS_H_
