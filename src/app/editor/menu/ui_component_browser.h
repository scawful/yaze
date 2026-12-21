#ifndef YAZE_APP_EDITOR_MENU_UI_COMPONENT_BROWSER_H_
#define YAZE_APP_EDITOR_MENU_UI_COMPONENT_BROWSER_H_

#include <cstdint>
#include <string>

namespace yaze::editor {

// Both hosts use the same native examples. No editor model or ROM binding.
class UiComponentBrowser {
 public:
  void DrawWindow(bool* open);
  void DrawPicker(std::string* key);

 private:
  void DrawExamples(std::string* selection);
  std::string filter_;
  std::string copied_;
  uint8_t byte_ = 0x3e;
  uint16_t word_ = 0x034;
  int number_ = 16;
  int choice_ = 0;
  int clicks_ = 0;
  bool checked_ = true;
  std::string text_ = "Map name";
};

}  // namespace yaze::editor
#endif
