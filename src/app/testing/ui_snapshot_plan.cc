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
  } else if (what == "panel") {
    out.kind = UiSnapshotStep::Kind::kPanel;
    auto id = RequiredString(step, index, "id");
    if (!id.ok())
      return id.status();
    out.panel = *id;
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
  for (size_t i = 0; i < steps->size(); ++i) {
    auto step = ParseStep((*steps)[i], i);
    if (!step.ok()) {
      return step.status();
    }
    if (step->kind == UiSnapshotStep::Kind::kCapture &&
        !captures.insert(step->name).second) {
      return StepError(i, "capture name \"" + step->name + "\" repeats");
    }
    plan.steps.push_back(std::move(*step));
  }
  if (captures.empty()) {
    return absl::InvalidArgumentError("UI snapshot plan has no capture step");
  }
  return plan;
}

}  // namespace yaze::test
