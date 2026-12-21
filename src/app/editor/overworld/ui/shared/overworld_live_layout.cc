#include "app/editor/overworld/ui/shared/overworld_live_layout.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <utility>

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

std::string Decode(Json root, OverworldLiveLayout& out) {
  if (!root.is_object())
    return "Expected a JSON object";
  if (auto it = root.find("toolbar"); it != root.end()) {
    auto panel = *it;
    if (!panel.is_object())
      return "toolbar must be an object";
    if (!Read(panel, "tools", out.toolbar.tools))
      return "Invalid toolbar.tools";
    if (!Read(panel, "gap", out.toolbar.gap, 0, 14))
      return "Invalid toolbar.gap";
    if (!Read(panel, "padding", out.toolbar.padding, 1, 12))
      return "Invalid toolbar.padding";
    if (!Read(panel, "text", out.toolbar.text))
      return "Invalid toolbar.text";
    if (!Read(panel, "overflow", out.toolbar.overflow))
      return "Invalid toolbar.overflow";
    if (!Read(panel, "zoom", out.toolbar.zoom))
      return "Invalid toolbar.zoom";
    if (!panel.empty())
      return "Unknown toolbar key " + panel.begin().key();
    root.erase(it);
  }
  if (auto it = root.find("graphics"); it != root.end()) {
    auto panel = *it;
    if (!panel.is_object())
      return "graphics must be an object";
    if (!Read(panel, "tabs", out.graphics.tabs))
      return "Invalid graphics.tabs";
    if (!Read(panel, "sections", out.graphics.sections))
      return "Invalid graphics.sections";
    if (!Read(panel, "columns", out.graphics.columns, 0, 8))
      return "Invalid graphics.columns";
    if (!Read(panel, "preview", out.graphics.preview, 64, 320))
      return "Invalid graphics.preview";
    if (!Read(panel, "gap", out.graphics.gap, 0, 14))
      return "Invalid graphics.gap";
    if (!Read(panel, "palettes_inline", out.graphics.palettes_inline))
      return "Invalid graphics.palettes_inline";
    if (!Read(panel, "palette_labels", out.graphics.palette_labels))
      return "Invalid graphics.palette_labels";
    if (!Read(panel, "drag_hex", out.graphics.drag_hex))
      return "Invalid graphics.drag_hex";
    if (!panel.empty())
      return "Unknown graphics key " + panel.begin().key();
    root.erase(it);
  }
  if (auto it = root.find("tile16"); it != root.end()) {
    auto panel = *it;
    if (!panel.is_object())
      return "tile16 must be an object";
    if (!Read(panel, "controls", out.tile16.controls))
      return "Invalid tile16.controls";
    if (!Read(panel, "text", out.tile16.text))
      return "Invalid tile16.text";
    if (!Read(panel, "stack", out.tile16.stack))
      return "Invalid tile16.stack";
    if (!Read(panel, "gap", out.tile16.gap, -1, 20))
      return "Invalid tile16.gap";
    if (!Read(panel, "next_first", out.tile16.next_first))
      return "Invalid tile16.next_first";
    if (!panel.empty())
      return "Unknown tile16 key " + panel.begin().key();
    root.erase(it);
  }
  if (auto it = root.find("map"); it != root.end()) {
    auto panel = *it;
    if (!panel.is_object())
      return "map must be an object";
    if (!Read(panel, "tabs", out.map.tabs))
      return "Invalid map.tabs";
    if (!Read(panel, "map", out.map.map))
      return "Invalid map.map";
    if (!Read(panel, "art", out.map.art))
      return "Invalid map.art";
    if (!Read(panel, "label_width", out.map.label_width, 60, 240))
      return "Invalid map.label_width";
    if (!Read(panel, "gap", out.map.gap, -1, 18))
      return "Invalid map.gap";
    if (!Read(panel, "steppers", out.map.steppers))
      return "Invalid map.steppers";
    if (!panel.empty())
      return "Unknown map key " + panel.begin().key();
    root.erase(it);
  }
  if (auto it = root.find("scratch"); it != root.end()) {
    auto panel = *it;
    if (!panel.is_object())
      return "scratch must be an object";
    if (!Read(panel, "actions", out.scratch.actions))
      return "Invalid scratch.actions";
    if (!Read(panel, "compact_below", out.scratch.compact_below, 380, 1400))
      return "Invalid scratch.compact_below";
    if (!Read(panel, "thumbnail", out.scratch.thumbnail, 32, 144))
      return "Invalid scratch.thumbnail";
    if (!Read(panel, "columns", out.scratch.columns, 1, 6))
      return "Invalid scratch.columns";
    if (!Read(panel, "icons", out.scratch.icons))
      return "Invalid scratch.icons";
    if (!Read(panel, "whole_page_first", out.scratch.whole_page_first))
      return "Invalid scratch.whole_page_first";
    if (!Read(panel, "gap", out.scratch.gap, -1, 18))
      return "Invalid scratch.gap";
    if (!panel.empty())
      return "Unknown scratch key " + panel.begin().key();
    root.erase(it);
  }

  if (!root.empty())
    return "Unknown panel " + root.begin().key();
  return {};
}

fs::path LayoutPath() {
#if defined(__APPLE__) && !defined(__EMSCRIPTEN__)
  const char* home = std::getenv("HOME");
  if (home && *home && util::detail::CompiledBuildChannel() == "dev")
    return fs::path(home) / ".yaze/dev/overworld-ui.json";
#endif
  return {};
}

struct LayoutState {
  const fs::path path = LayoutPath();
  OverworldLiveLayout current;
  std::optional<fs::file_time_type> stamp;
  Clock::time_point due{};
  int frame = -1;
  int revision = 0;
  bool enabled = true;
  bool requested = true;
  std::string error;

  void Poll() {
    if (path.empty() || frame == ImGui::GetFrameCount())
      return;
    frame = ImGui::GetFrameCount();
    const auto now = Clock::now();
    if (now < due && requested == enabled)
      return;
    // Never move a hit target during painting, text entry or popup selection.
    if (ImGui::IsAnyItemActive() || ImGui::GetIO().WantTextInput ||
        ImGui::IsMouseDown(0) || ImGui::IsMouseDown(1) ||
        ImGui::IsMouseDown(2) ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))
      return;
    due = now + std::chrono::milliseconds(350);
    enabled = requested;
    if (!enabled)
      return;
    std::error_code ec;
    const auto changed = fs::last_write_time(path, ec);
    if (ec) {
      if (stamp)
        error = "Layout unavailable. Keeping previous layout.";
      stamp.reset();
      return;
    }
    if (stamp == changed)
      return;
    const auto size = fs::file_size(path, ec);
    if (ec || size > 32768) {
      error = "Cannot read layout (32 KiB limit)";
      return;
    }
    std::ifstream input(path, std::ios::binary);
    std::string data(size, '\0');
    if (!input.read(data.data(), size) || input.peek() != EOF ||
        fs::last_write_time(path, ec) != changed || ec)
      return;
    stamp = changed;
    OverworldLiveLayout candidate;
    error = Decode(Json::parse(data, nullptr, false), candidate);
    if (!error.empty())
      return;
    current = std::move(candidate);
    ++revision;
  }
};

LayoutState& State() {
  static LayoutState state;
  return state;
}
}  // namespace

const OverworldLiveLayout& CurrentOverworldLayout() {
  static const OverworldLiveLayout defaults;
  auto& state = State();
  state.Poll();
  return state.enabled ? state.current : defaults;
}

void DrawOverworldLayoutStatus() {
  auto& state = State();
  if (state.path.empty())
    return;
  ImGui::Separator();
  ImGui::MenuItem("Live Overworld layout", nullptr, &state.requested);
  if (!state.error.empty())
    ImGui::TextWrapped("%s", state.error.c_str());
  else if (state.enabled && state.revision)
    ImGui::TextDisabled("Layout revision %d", state.revision);
  else
    ImGui::TextDisabled("Built-in layout");
  if (ImGui::MenuItem("Copy layout path"))
    ImGui::SetClipboardText(state.path.string().c_str());
}
}  // namespace yaze::editor
