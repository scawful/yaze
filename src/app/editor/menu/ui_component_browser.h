#ifndef YAZE_APP_EDITOR_MENU_UI_COMPONENT_BROWSER_H_
#define YAZE_APP_EDITOR_MENU_UI_COMPONENT_BROWSER_H_

#include <cstdint>
#include <string>

namespace yaze::editor {

// Both hosts use the same native examples. No editor model or ROM binding.
class UiComponentBrowser {
 public:
  enum Group {
    Inputs,
    Buttons,
    Choices,
    Tables,
    Tabs,
    Layout,
    Colors,
    Feedback,
    Overview
  };
  void SelectGroup(Group group) {
    category_ = group;
    filter_.clear();
  }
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
  Group category_ = Overview;
  float amount_ = 0.65f;
  float color_[4] = {.30f, .70f, .94f, .85f};
  int point_[2] = {16, 24};
  float bounds_[2] = {10, 80};
  bool tabs_[3] = {true, true, true};
  int selected_row_ = 0;
  int rows_[3] = {0, 1, 2};
  std::string search_sample_;
};

}  // namespace yaze::editor
#endif
