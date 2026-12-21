#include "app/testing/ui_snapshot_plan.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <set>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"

namespace yaze::test {
namespace {

using nlohmann::json;

absl::Status StepError(size_t index, const std::string& message) {
  return absl::InvalidArgumentError(
      absl::StrFormat("UI snapshot step %d: %s", index, message));
}

bool IsPlainFileName(const std::string& name) {
  if (name.empty() || name == "." || name == ".." || name.size() > 96) {
    return false;
  }
  return std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
  });
}

absl::StatusOr<std::string> RequiredString(const json& step, size_t index,
                                           const char* key) {
  const auto it = step.find(key);
  if (it == step.end() || !it->is_string() || it->get<std::string>().empty()) {
    return StepError(index,
                     absl::StrFormat("\"%s\" must be a non-empty string", key));
  }
  return it->get<std::string>();
}

absl::StatusOr<int> RequiredInt(const json& step, size_t index, const char* key,
                                int min, int max) {
  const auto it = step.find(key);
  if (it == step.end() || !it->is_number_integer()) {
    return StepError(index, absl::StrFormat("\"%s\" must be an integer", key));
  }
  const auto value = it->get<int64_t>();
  if (value < min || value > max) {
    return StepError(index,
                     absl::StrFormat("\"%s\" must be %d-%d", key, min, max));
  }
  return static_cast<int>(value);
}

absl::StatusOr<UiSnapshotStep> ParseStep(const json& step, size_t index) {
  if (!step.is_object()) {
    return StepError(index, "must be an object");
  }
  const auto action = step.find("do");
  if (action == step.end() || !action->is_string()) {
    return StepError(index, "\"do\" must name an action");
  }
  UiSnapshotStep out;
  out.action = action->get<std::string>();
  const std::string& what = out.action;
  if (what == "wait_ready") {
    out.kind = UiSnapshotStep::Kind::kWaitReady;
    out.timeout_ms = 120000;
    if (step.contains("timeout_ms")) {
      auto timeout = RequiredInt(step, index, "timeout_ms", 1, 600000);
      if (!timeout.ok())
        return timeout.status();
      out.timeout_ms = *timeout;
    }
  } else if (what == "wait_frames") {
    out.kind = UiSnapshotStep::Kind::kWaitFrames;
    auto frames = RequiredInt(step, index, "frames", 1, 100000);
    if (!frames.ok())
      return frames.status();
    out.frames = *frames;
  } else if (what == "window_size") {
    out.kind = UiSnapshotStep::Kind::kWindowSize;
    auto width = RequiredInt(step, index, "width", 320, 8192);
    if (!width.ok())
      return width.status();
    auto height = RequiredInt(step, index, "height", 240, 8192);
    if (!height.ok())
      return height.status();
    out.width = *width;
    out.height = *height;
  } else if (what == "theme" || what == "editor" || what == "drawer") {
    out.kind = what == "theme"    ? UiSnapshotStep::Kind::kTheme
               : what == "editor" ? UiSnapshotStep::Kind::kEditor
                                  : UiSnapshotStep::Kind::kDrawer;
    auto name = RequiredString(step, index, "name");
    if (!name.ok())
      return name.status();
    out.name = *name;
    if (out.kind == UiSnapshotStep::Kind::kDrawer &&
        std::find(std::begin(kUiSnapshotDrawers), std::end(kUiSnapshotDrawers),
                  out.name) == std::end(kUiSnapshotDrawers)) {
      return StepError(index, "unknown drawer \"" + out.name + "\"");
    }
  } else if (what == "interface_scale") {
    out.kind = UiSnapshotStep::Kind::kInterfaceScale;
    const auto value = step.find("value");
    if (value == step.end() || !value->is_number()) {
      return StepError(index, "\"value\" must be a number");
    }
    out.value = value->get<float>();
    // Same range the Settings > Appearance interface scale offers.
    if (!std::isfinite(out.value) || out.value < 0.75f || out.value > 2.0f) {
      return StepError(index, "\"value\" must be 0.75-2.0");
    }
  } else if (what == "status_bar") {
    out.kind = UiSnapshotStep::Kind::kStatusBar;
    const auto show = step.find("show");
    if (show == step.end() || !show->is_boolean()) {
      return StepError(index, "\"show\" must be true or false");
    }
    out.show = show->get<bool>();
  } else if (what == "click") {
    out.kind = UiSnapshotStep::Kind::kClick;
    auto ref = RequiredString(step, index, "ref");
    if (!ref.ok())
      return ref.status();
    out.ref = *ref;
  } else if (what == "pointer") {
    out.kind = UiSnapshotStep::Kind::kPointer;
    auto name = RequiredString(step, index, "name");
    if (!name.ok())
      return name.status();
    if (*name != "down" && *name != "up" && *name != "move" &&
        *name != "verified_stamp" && *name != "click" &&
        *name != "right_click" && *name != "double_click" &&
        *name != "wheel_up" && *name != "wheel_down")
      return StepError(index, "unknown pointer action");
    out.name = *name;
    if (step.contains("room")) {
      auto room = RequiredInt(step, index, "room", 0, 0x3ff);
      if (!room.ok())
        return room.status();
      out.room = *room;
    }
    if (*name == "verified_stamp" && !step.contains("map"))
      return StepError(index, "verified_stamp requires an overworld map");
    if (step.contains("map")) {
      if (out.room >= 0 ||
          (*name != "move" && *name != "click" && *name != "right_click" &&
           *name != "verified_stamp"))
        return StepError(index,
                         "map pointers require a move or click without a room");
      auto map = RequiredInt(step, index, "map", 0, 0xbf);
      if (!map.ok())
        return map.status();
      out.map = *map;
    }
    if (step.contains("source")) {
      if (!step.at("source").is_boolean() || out.room >= 0 || out.map >= 0)
        return StepError(index,
                         "source must be a boolean without a room or map");
      out.source = step.at("source").get<bool>();
    }
    const int limit =
        out.source ? 7 : (out.room >= 0 || out.map >= 0 ? 511 : 8191);
    auto x = RequiredInt(step, index, "x", 0, limit);
    auto y = RequiredInt(step, index, "y", 0, limit);
    if (!x.ok())
      return x.status();
    if (!y.ok())
      return y.status();
    out.x = *x;
    out.y = *y;
  } else if (what == "shortcut") {
    out.kind = UiSnapshotStep::Kind::kShortcut;
    auto name = RequiredString(step, index, "name");
    if (!name.ok())
      return name.status();
    if (*name != "undo" && *name != "redo" && *name != "save" &&
        *name != "escape" && *name != "space_down" && *name != "space_up")
      return StepError(index, "unknown snapshot shortcut");
    out.name = *name;
  } else if (what == "panel") {
    out.kind = UiSnapshotStep::Kind::kPanel;
    auto id = RequiredString(step, index, "id");
    if (!id.ok())
      return id.status();
    out.panel = *id;
    for (auto key : {"floating", "pinned"}) {
      if (step.contains(key) && !step.at(key).is_boolean())
        return StepError(index, "floating and pinned must be booleans");
    }
    out.floating = step.value("floating", false);
    out.pinned = step.value("pinned", false);
  } else if (what == "layout_preset") {
    out.kind = UiSnapshotStep::Kind::kLayoutPreset;
    auto name = RequiredString(step, index, "name");
    if (!name.ok())
      return name.status();
    out.name = *name;
  } else if (what == "sheet") {
    out.kind = UiSnapshotStep::Kind::kSheet;
    auto id = RequiredInt(step, index, "id", 0, 0xFF);
    if (!id.ok())
      return id.status();
    out.sheet = *id;
  } else if (what == "graphics_baseline") {
    out.kind = UiSnapshotStep::Kind::kGraphicsBaseline;
  } else if (what == "tile16") {
    out.kind = UiSnapshotStep::Kind::kTile16;
    auto id = RequiredInt(step, index, "id", 0, 0xffff);
    if (!id.ok())
      return id.status();
    out.tile16 = *id;
    if (step.contains("quadrant")) {
      auto q = RequiredInt(step, index, "quadrant", 1, 4);
      if (!q.ok())
        return q.status();
      out.quadrant = *q;
    }
  } else if (what == "map") {
    out.kind = UiSnapshotStep::Kind::kMap;
    auto id = RequiredInt(step, index, "id", 0, 0xbf);
    if (!id.ok())
      return id.status();
    out.map = *id;
    out.x = out.y = -1;
    if (step.contains("tile_x") || step.contains("tile_y")) {
      auto x = RequiredInt(step, index, "tile_x", 0, 31);
      auto y = RequiredInt(step, index, "tile_y", 0, 31);
      if (!x.ok())
        return x.status();
      if (!y.ok())
        return y.status();
      out.x = *x;
      out.y = *y;
    }
  } else if (what == "room") {
    out.kind = UiSnapshotStep::Kind::kRoom;
    auto id = RequiredInt(step, index, "id", 0, 0x3FF);
    if (!id.ok())
      return id.status();
    out.room = *id;
    if (step.contains("placement")) {
      auto placement = RequiredInt(step, index, "placement", 0, 65535);
      if (!placement.ok())
        return placement.status();
      out.placement = *placement;
      if (step.contains("native_review")) {
        if (!step.at("native_review").is_string())
          return StepError(index, "native_review requires a manifest path");
        out.native_review = step.at("native_review").get<std::string>();
      }
      if (step.contains("regular_entrance")) {
        auto entrance = RequiredInt(step, index, "regular_entrance", -1, 255);
        if (!entrance.ok())
          return entrance.status();
        out.regular_entrance = *entrance;
      }
      if (!step.contains("door") || !step["door"].is_boolean())
        return StepError(index, "room placement requires boolean door");
      out.door = step.at("door").get<bool>();
    }
  } else if (what == "capture") {
    out.kind = UiSnapshotStep::Kind::kCapture;
    auto name = RequiredString(step, index, "name");
    if (!name.ok())
      return name.status();
    if (!IsPlainFileName(*name)) {
      return StepError(index,
                       "capture name must use letters, digits, '-', "
                       "'_' or '.'");
    }
    out.name = *name;
    if (step.contains("window")) {
      auto window = RequiredString(step, index, "window");
      if (!window.ok())
        return window.status();
      out.window = *window;
    }
  } else {
    return StepError(index, "unknown action \"" + what + "\"");
  }
  return out;
}

}  // namespace

absl::StatusOr<UiSnapshotPlan> ParseUiSnapshotPlan(const std::string& text) {
  const json root = json::parse(text, nullptr, /*allow_exceptions=*/false);
  if (root.is_discarded() || !root.is_object()) {
    return absl::InvalidArgumentError("UI snapshot plan is not a JSON object");
  }
  const auto version = root.find("schema_version");
  if (version == root.end() || !version->is_number_integer() ||
      version->get<int>() != 1) {
    return absl::InvalidArgumentError(
        "UI snapshot plan schema_version must be 1");
  }
  UiSnapshotPlan plan;
  const auto output = root.find("output_dir");
  if (output == root.end() || !output->is_string()) {
    return absl::InvalidArgumentError(
        "UI snapshot plan output_dir must be a string");
  }
  plan.output_dir = std::filesystem::path(output->get<std::string>());
  if (!plan.output_dir.is_absolute()) {
    return absl::InvalidArgumentError(
        "UI snapshot plan output_dir must be absolute");
  }
  if (const auto settle = root.find("settle_frames"); settle != root.end()) {
    if (!settle->is_number_integer() || settle->get<int64_t>() < 0 ||
        settle->get<int64_t>() > 600) {
      return absl::InvalidArgumentError(
          "UI snapshot plan settle_frames must be 0-600");
    }
    plan.settle_frames = settle->get<int>();
  }
  const auto steps = root.find("steps");
  if (steps == root.end() || !steps->is_array() || steps->empty()) {
    return absl::InvalidArgumentError(
        "UI snapshot plan needs a non-empty steps array");
  }
  std::set<std::string> captures;
  bool pointer_down = false;
  bool space_down = false;
  bool graphics_baseline = false;
  for (size_t i = 0; i < steps->size(); ++i) {
    auto step = ParseStep((*steps)[i], i);
    if (!step.ok()) {
      return step.status();
    }
    if (step->kind == UiSnapshotStep::Kind::kGraphicsBaseline) {
      if (graphics_baseline)
        return StepError(i, "only one graphics baseline per plan");
      graphics_baseline = true;
    }
    if (step->kind == UiSnapshotStep::Kind::kShortcut &&
        (step->name == "space_down" || step->name == "space_up")) {
      if ((step->name == "space_down") == space_down)
        return StepError(i, "unbalanced Space key");
      space_down = !space_down;
    } else if (space_down && step->kind != UiSnapshotStep::Kind::kCapture &&
               step->kind != UiSnapshotStep::Kind::kWaitFrames &&
               !(step->kind == UiSnapshotStep::Kind::kPointer &&
                 step->name == "move")) {
      return StepError(i, "release Space before editing");
    }
    if (step->kind == UiSnapshotStep::Kind::kPointer) {
      if ((step->name == "up" && !pointer_down) ||
          (pointer_down &&
           (step->name == "click" || step->name == "right_click" ||
            step->name == "double_click" || step->name == "verified_stamp" ||
            step->name == "down")))
        return StepError(i, "unbalanced pointer action");
      if (step->name == "down")
        pointer_down = true;
      if (step->name == "up")
        pointer_down = false;
    } else if (pointer_down && step->kind != UiSnapshotStep::Kind::kCapture &&
               step->kind != UiSnapshotStep::Kind::kWaitFrames) {
      return StepError(i, "release the pointer before changing view");
    }
    if (step->kind == UiSnapshotStep::Kind::kCapture &&
        !captures.insert(step->name).second) {
      return StepError(i, "capture name \"" + step->name + "\" repeats");
    }
    plan.steps.push_back(std::move(*step));
  }
  if (pointer_down)
    return absl::InvalidArgumentError("UI snapshot plan leaves a drag open");
  if (space_down)
    return absl::InvalidArgumentError("UI snapshot plan leaves Space held");
  if (captures.empty()) {
    return absl::InvalidArgumentError("UI snapshot plan has no capture step");
  }
  return plan;
}

}  // namespace yaze::test
