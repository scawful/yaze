#include "app/editor/overworld/ui/shared/overworld_live_layout.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

#include "core/project.h"
#include "imgui/imgui.h"
#include "nlohmann/json.hpp"
#include "util/build_identity.h"

namespace yaze::editor {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

bool Read(Json& obj, const char* name, bool& value) {
  auto it = obj.find(name);
  if (it == obj.end())
    return true;
  if (!it->is_boolean())
    return false;
  value = it->get<bool>();
  obj.erase(it);
  return true;
}

bool Read(Json& obj, const char* name, int& value, int low, int high) {
  auto it = obj.find(name);
  if (it == obj.end())
    return true;
  if (!it->is_number_integer() || *it < low || *it > high)
    return false;
  value = it->get<int>();
  obj.erase(it);
  return true;
}

// Every group must remain reachable exactly once.
bool Read(Json& obj, const char* name, std::vector<std::string>& order) {
  auto it = obj.find(name);
  if (it == obj.end())
    return true;
  if (!it->is_array() || it->size() != order.size() ||
      !std::all_of(it->begin(), it->end(),
                   [](const Json& v) { return v.is_string(); }))
    return false;
  auto next = it->get<std::vector<std::string>>();
  if (!std::is_permutation(next.begin(), next.end(), order.begin()))
    return false;
  order = std::move(next);
  obj.erase(it);
  return true;
}

// One list owns the file format, bounds and live controls. Order fields are
// permutations: changing a layout can never remove a tool or add a callback.
template <typename Layout, typename Visit>
void Fields(Layout& l, Visit visit) {
  visit("toolbar", "tools", "Tools", l.toolbar.tools);
  visit("toolbar", "text", "Text labels", l.toolbar.text);
  visit("toolbar", "zoom", "Zoom readout", l.toolbar.zoom);
  visit("toolbar", "gap", "Spacing", l.toolbar.gap, 0, 14);
  visit("toolbar", "padding", "Padding", l.toolbar.padding, 1, 12);
  visit("graphics", "tabs", "Tabs", l.graphics.tabs);
  visit("graphics", "sections", "Sections", l.graphics.sections);
  visit("graphics", "columns", "Columns", l.graphics.columns, 0, 8);
  visit("graphics", "preview", "Preview size", l.graphics.preview, 64, 320);
  visit("graphics", "gap", "Spacing", l.graphics.gap, 0, 14);
  visit("graphics", "palettes_inline", "Inline palettes",
        l.graphics.palettes_inline);
  visit("graphics", "palette_labels", "Palette labels",
        l.graphics.palette_labels);
  visit("graphics", "drag_hex", "Drag hex values", l.graphics.drag_hex);
  visit("tile16", "controls", "Controls", l.tile16.controls);
  visit("tile16", "text", "Text labels", l.tile16.text);
  visit("tile16", "stack", "Stack controls", l.tile16.stack);
  visit("tile16", "gap", "Spacing", l.tile16.gap, -1, 20);
  visit("tile16", "next_first", "Next tile first", l.tile16.next_first);
  visit("map", "tabs", "Tabs", l.map.tabs);
  visit("map", "map", "Map", l.map.map);
  visit("map", "art", "Art", l.map.art);
  visit("map", "label_width", "Label width", l.map.label_width, 60, 240);
  visit("map", "gap", "Spacing", l.map.gap, -1, 20);
  visit("map", "steppers", "Step buttons", l.map.steppers);
  visit("scratch", "actions", "Actions", l.scratch.actions);
  visit("scratch", "compact_below", "Compact below", l.scratch.compact_below,
        380, 1400);
  visit("scratch", "thumbnail", "Thumbnail size", l.scratch.thumbnail, 32, 144);
  visit("scratch", "columns", "Columns", l.scratch.columns, 1, 6);
  visit("scratch", "icons", "Icons", l.scratch.icons);
  visit("scratch", "whole_page_first", "Whole page first",
        l.scratch.whole_page_first);
  visit("scratch", "gap", "Spacing", l.scratch.gap, -1, 18);
}
}  // namespace

std::string ParseOverworldLayout(const std::string& bytes,
                                 OverworldLiveLayout& out) {
  if (bytes.size() > 32768)
    return "Layout exceeds 32 KiB";
  auto root = Json::parse(bytes, nullptr, false);
  if (!root.is_object())
    return "Expected a JSON object";
  // Older Dev layouts had a switch for hiding all drawing tools.
  if (root.contains("toolbar") && root["toolbar"].is_object()) {
    bool legacy = false;
    if (!Read(root["toolbar"], "overflow", legacy))
      return "Invalid toolbar.overflow";
  }
  OverworldLiveLayout candidate;
  std::string error;
  Fields(candidate, [&](const char* panel, const char* key, const char*,
                        auto& value, auto... bounds) {
    if (!error.empty() || !root.contains(panel))
      return;
    auto& group = root[panel];
    if (!group.is_object() || !Read(group, key, value, bounds...)) {
      error = std::string("Invalid ") + panel + "." + key;
    } else if (group.empty()) {
      root.erase(panel);
    }
  });
  if (!error.empty())
    return error;
  if (!root.empty()) {
    auto it = root.begin();
    return "Unknown setting " + it.key() +
           (it->is_object() && !it->empty() ? "." + it->begin().key() : "");
  }
  out = std::move(candidate);
  return {};
}

std::string SerializeOverworldLayout(const OverworldLiveLayout& layout) {
  Json root;
  Fields(layout, [&](const char* panel, const char* key, const char*,
                     const auto& value, auto...) { root[panel][key] = value; });
  return root.dump(2) + "\n";
}

namespace {
fs::path LayoutPath() {
#if defined(__APPLE__) && !defined(__EMSCRIPTEN__) && \
    !defined(__IPHONE_OS_VERSION_MIN_REQUIRED)
  const char* home = std::getenv("HOME");
  const auto channel = util::detail::CompiledBuildChannel();
  if (home && *home && (channel == "dev" || channel == "daily"))
    return fs::path(home) / ".yaze/dev/overworld-ui.json";
#endif
  return {};
}

// Nullopt represents a missing file. Other read errors must never authorize
// overwriting a layout that the user may be editing outside of Yaze.
bool ReadLayout(const fs::path& path, std::optional<std::string>& result) {
  std::error_code ec;
  auto info = fs::symlink_status(path, ec);
  if (info.type() == fs::file_type::not_found) {
    result.reset();
    return true;
  }
  if (ec || !fs::is_regular_file(info))
    return false;
  auto size = fs::file_size(path, ec);
  if (ec || size > 32768)
    return false;
  std::ifstream input(path, std::ios::binary);
  std::string bytes(size, '\0');
  if (!input.read(bytes.data(), size) || input.peek() != EOF)
    return false;
  result = std::move(bytes);
  return true;
}

struct LayoutState {
  const fs::path path = LayoutPath();
  OverworldLiveLayout current;
  std::optional<OverworldLiveLayout> draft;
  std::optional<std::string> saved;
  Clock::time_point due{};
  int frame = -1;
  int window_frame = -1;
  std::string error;
  std::string save_error;

  void Poll(bool refresh = false) {
    if (path.empty() || draft || (!refresh && frame == ImGui::GetFrameCount()))
      return;
    frame = ImGui::GetFrameCount();
    const auto now = Clock::now();
    if (!refresh && (now < due || ImGui::IsAnyItemActive() ||
                     ImGui::GetIO().WantTextInput || ImGui::IsMouseDown(0) ||
                     ImGui::IsMouseDown(1) || ImGui::IsMouseDown(2) ||
                     ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)))
      return;
    due = now + std::chrono::milliseconds(350);
    std::optional<std::string> input;
    if (!ReadLayout(path, input)) {
      error = "Cannot read the layout. Keeping the previous settings.";
      return;
    }
    if (input == saved && error.empty())
      return;
    if (!input && saved) {
      error = "Layout removed outside Yaze. Keeping the previous settings.";
      return;
    }
    error = input ? ParseOverworldLayout(*input, current) : std::string{};
    if (error.empty())
      saved = std::move(input);
  }
  void Save() {
    std::optional<std::string> disk;
    if (!ReadLayout(path, disk) || disk != saved) {
      save_error = "Layout changed on disk. Cancel and reopen to reload.";
      return;
    }
    auto bytes = SerializeOverworldLayout(*draft);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
      save_error = ec.message();
      return;
    }
    auto status = project::WriteProjectFileAtomically(path.string(), bytes,
                                                      saved.has_value());
    if (!status.ok()) {
      save_error = std::string(status.message());
      return;
    }
    current = *draft;
    saved = std::move(bytes);
    draft.reset();
  }
};

LayoutState& State() {
  static LayoutState state;
  return state;
}

void OrderRow(const char* label, std::vector<std::string>& items) {
  ImGui::TextDisabled("%s", label);
  const float right =
      ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  int from = -1, to = -1;
  for (int i = 0; i < static_cast<int>(items.size()); ++i) {
    auto& item = items[i];
    const auto width = ImGui::CalcTextSize(item.c_str()).x +
                       2 * ImGui::GetStyle().FramePadding.x;
    if (i &&
        ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <
            right)
      ImGui::SameLine();
    ImGui::PushID(item.c_str());
    ImGui::Button(item.c_str());
    ImGui::SetItemTooltip(
        "Drag to reorder, or use the left and right arrow keys");
    int step = 0;
    if (ImGui::IsItemActive() &&
        ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
      const auto x = ImGui::GetIO().MousePos.x;
      step = x < ImGui::GetItemRectMin().x
                 ? -1
                 : (x > ImGui::GetItemRectMax().x ? 1 : 0);
    } else if (ImGui::IsItemFocused()) {
      step = ImGui::IsKeyPressed(ImGuiKey_LeftArrow)
                 ? -1
                 : (ImGui::IsKeyPressed(ImGuiKey_RightArrow) ? 1 : 0);
    }
    if (step && i + step >= 0 && i + step < static_cast<int>(items.size())) {
      from = i;
      to = i + step;
    }
    ImGui::PopID();
  }
  if (from >= 0)
    std::swap(items[from], items[to]);
}
}  // namespace

const OverworldLiveLayout& CurrentOverworldLayout() {
  auto& state = State();
  state.Poll();
  return state.draft ? *state.draft : state.current;
}

void DrawOverworldLayoutMenu() {
  auto& state = State();
  if (state.path.empty())
    return;
  if (ImGui::MenuItem("Panel layout", nullptr, state.draft.has_value())) {
    state.Poll(true);
    state.save_error.clear();
    if (!state.draft)
      state.draft = state.current;
    ImGui::SetWindowFocus("Panel layout###OWLayout");
  }
}

void DrawOverworldLayoutEditor() {
  auto& state = State();
  if (!state.draft || state.window_frame == ImGui::GetFrameCount())
    return;
  state.window_frame = ImGui::GetFrameCount();
  bool open = true;
  ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 26, 0));
  if (ImGui::Begin("Panel layout###OWLayout", &open,
                   ImGuiWindowFlags_NoDocking |
                       ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_AlwaysAutoResize)) {
    static const char* panels[] = {"toolbar", "graphics", "tile16", "map",
                                   "scratch"};
    static int panel = 0;
    ImGui::SetNextItemWidth(-1.f);
    ImGui::Combo("##Panel", &panel,
                 "Toolbar\0Graphics\0Tile16\0Map\0Scratch\0");
    ImGui::Separator();
    Fields(*state.draft, [&](const char* section, const char* key,
                             const char* label, auto& value, int low = 0,
                             int high = 0) {
      if (std::string_view(section) != panels[panel])
        return;
      ImGui::PushID(section);
      ImGui::PushID(key);
      using Type = std::decay_t<decltype(value)>;
      if constexpr (std::is_same_v<Type, bool>) {
        ImGui::Checkbox(label, &value);
      } else if constexpr (std::is_same_v<Type, int>) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11);
        const bool automatic =
            value == low &&
            (low == -1 || (low == 0 && std::string_view(key) == "columns"));
        ImGui::SliderInt(label, &value, low, high, automatic ? "Auto" : "%d",
                         ImGuiSliderFlags_AlwaysClamp);
      } else {
        OrderRow(label, value);
      }
      ImGui::PopID();
      ImGui::PopID();
    });
    ImGui::Separator();
    if (!state.error.empty() || !state.save_error.empty()) {
      ImGui::TextWrapped(
          "%s", (state.error.empty() ? state.save_error : state.error).c_str());
      if (ImGui::SmallButton("Copy layout path"))
        ImGui::SetClipboardText(state.path.string().c_str());
    }
    ImGui::BeginDisabled(!state.error.empty());
    if (ImGui::Button("Save layout") && open)
      state.Save();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel"))
      open = false;
    ImGui::SameLine();
    if (ImGui::Button("Defaults") && state.draft)
      *state.draft = OverworldLiveLayout{};
  }
  ImGui::End();
  if (!open)
    state.draft.reset();
}
}  // namespace yaze::editor
