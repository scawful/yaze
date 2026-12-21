#pragma once

#include <string>
#include <vector>

namespace yaze::editor {

// Layout only. Editing callbacks, document state and widget IDs stay in C++.
struct OverworldLiveLayout {
  struct {
    std::vector<std::string> tools = {"select", "paint", "fill", "insert",
                                      "annotate"};
    int gap = 2;
    int padding = 4;
    bool text = false;
    bool zoom = true;
  } toolbar;
  struct {
    std::vector<std::string> tabs = {"sheets", "tile8"};
    std::vector<std::string> sections = {"tiles", "sprites", "palettes"};
    int columns = 0;
    int preview = 144;
    int gap = 3;
    bool palettes_inline = false;
    bool palette_labels = false;
    bool drag_hex = false;
  } graphics;
  struct {
    std::vector<std::string> controls = {"lookup", "view", "actions"};
    bool text = false;
    bool stack = false;
    int gap = -1;
    bool next_first = false;
  } tile16;
  struct {
    std::vector<std::string> tabs = {"map", "art", "source", "layers"};
    std::vector<std::string> map = {"area", "transitions", "music"};
    std::vector<std::string> art = {"graphics", "palettes"};
    int label_width = 124;
    int gap = -1;
    bool steppers = false;
  } map;
  struct {
    std::vector<std::string> actions = {"capture", "save"};
    int compact_below = 440;
    int thumbnail = 40;
    int columns = 1;
    bool icons = false;
    bool whole_page_first = false;
    int gap = -1;
  } scratch;
};

std::string ParseOverworldLayout(const std::string& bytes,
                                 OverworldLiveLayout& out);
std::string SerializeOverworldLayout(const OverworldLiveLayout& layout);
const OverworldLiveLayout& CurrentOverworldLayout();
void DrawOverworldLayoutMenu();
void DrawOverworldLayoutEditor();

}  // namespace yaze::editor
