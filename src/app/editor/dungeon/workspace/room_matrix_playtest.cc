#include "app/editor/dungeon/workspace/room_matrix_playtest.h"

#include <algorithm>
#include <cstdlib>

#include "absl/strings/str_format.h"
#include "app/gui/core/theme_manager.h"

namespace yaze {
namespace editor {

namespace {

namespace fs = std::filesystem;
using zelda3::playtest::PlaytestScope;

constexpr double kReloadCheckSeconds = 3.0;
constexpr float kMinBlend = 0.30f;
constexpr float kMaxBlend = 0.85f;

// Metrics the combo offers, label first.
struct MetricChoice {
  const char* id;
  const char* label;
};
constexpr MetricChoice kMetricChoices[] = {
    {"risk", "Risk (worst of all)"},
    {"deaths", "Deaths"},
    {"lag_pct", "Lag"},
    {"tripwires", "Tripwires"},
    {"survey_failures", "Entrance survey"},
    {"divergences", "Route divergences"},
    {"hp_lost", "HP lost"},
    {"seconds", "Time played"},
};

}  // namespace

fs::path RoomMatrixPlaytestOverlay::DefaultReportPath() {
  if (const char* env = std::getenv("YAZE_PLAYTEST_REPORT");
      env != nullptr && *env != '\0') {
    return fs::path(env);
  }
  const char* home = std::getenv("HOME");
  return fs::path(home != nullptr ? home : ".") /
         ".context/projects/oracle-of-secrets/scratchpad/playtest_report.json";
}

void RoomMatrixPlaytestOverlay::SetEnabled(bool enabled) {
  enabled_ = enabled;
  if (enabled_) {
    Reload();
  }
}

void RoomMatrixPlaytestOverlay::SetReportPath(fs::path path) {
  path_ = std::move(path);
  if (enabled_) {
    Reload();
  }
}

void RoomMatrixPlaytestOverlay::Reload() {
  std::error_code ec;
  const auto mtime = fs::last_write_time(path_, ec);
  if (ec) {
    report_.reset();
    error_ = absl::StrFormat("No playtest report at %s", path_.string());
    return;
  }
  auto loaded = zelda3::playtest::PlaytestReport::LoadFromFile(path_.string());
  if (!loaded.ok()) {
    report_.reset();
    error_ = std::string(loaded.status().message());
    return;
  }
  report_ = std::move(*loaded);
  error_.clear();
  loaded_mtime_ = mtime;
}

void RoomMatrixPlaytestOverlay::Update() {
  if (!enabled_) {
    return;
  }
  const double now = ImGui::GetTime();
  if (now < next_check_time_) {
    return;
  }
  next_check_time_ = now + kReloadCheckSeconds;
  std::error_code ec;
  const auto mtime = fs::last_write_time(path_, ec);
  if (ec ? report_.has_value()
         : (!report_.has_value() || mtime != loaded_mtime_)) {
    Reload();
  }
}

double RoomMatrixPlaytestOverlay::Heat(int room_id) const {
  const auto* current = report();
  return current == nullptr
             ? 0.0
             : current->Heat(PlaytestScope::kRoom, room_id, metric_);
}

ImU32 RoomMatrixPlaytestOverlay::Tint(int room_id, ImU32 base) const {
  const double heat = Heat(room_id);
  if (heat <= 0.0) {
    return base;
  }
  const float t =
      kMinBlend + static_cast<float>(heat) * (kMaxBlend - kMinBlend);
  const ImVec4 heat_color =
      gui::ThemeManager::Get().GetCurrentTheme().agent.status_error;
  const ImVec4 from = ImGui::ColorConvertU32ToFloat4(base);
  const ImVec4 mixed(from.x + (heat_color.x - from.x) * t,
                     from.y + (heat_color.y - from.y) * t,
                     from.z + (heat_color.z - from.z) * t, from.w);
  return ImGui::ColorConvertFloat4ToU32(mixed);
}

void RoomMatrixPlaytestOverlay::DrawControls() {
  bool on = enabled_;
  if (ImGui::Checkbox("Playtest heat", &on)) {
    SetEnabled(on);
  }
  if (!enabled_) {
    return;
  }
  const char* current_label = metric_.c_str();
  for (const auto& choice : kMetricChoices) {
    if (metric_ == choice.id) {
      current_label = choice.label;
    }
  }
  if (ImGui::BeginCombo("Metric", current_label)) {
    for (const auto& choice : kMetricChoices) {
      if (ImGui::Selectable(choice.label, metric_ == choice.id)) {
        metric_ = choice.id;
      }
    }
    ImGui::EndCombo();
  }
  if (const auto* current = report(); current != nullptr) {
    ImGui::TextDisabled("%d run(s), ROM %.12s", current->runs(),
                        current->rom_sha256().c_str());
  } else if (!error_.empty()) {
    ImGui::TextWrapped("%s", error_.c_str());
  }
}

void RoomMatrixPlaytestOverlay::DrawTooltip(int room_id) const {
  const auto* current = report();
  if (current == nullptr) {
    return;
  }
  const auto lines = current->CardLines(PlaytestScope::kRoom, room_id);
  if (lines.empty()) {
    ImGui::TextDisabled("Playtest: no data");
    return;
  }
  ImGui::TextUnformatted("Playtest");
  for (const auto& line : lines) {
    ImGui::BulletText("%s", line.c_str());
  }
}

}  // namespace editor
}  // namespace yaze
