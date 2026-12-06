#ifndef YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_MATRIX_PLAYTEST_H_
#define YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_MATRIX_PLAYTEST_H_

#include <filesystem>
#include <optional>
#include <string>

#include "imgui/imgui.h"
#include "zelda3/playtest/playtest_report.h"

namespace yaze {
namespace editor {

/**
 * @brief "Playtest" heat overlay for the Room Matrix.
 *
 * Reads the place-keyed export of the Oracle playtest store
 * (`oos.playtest_report.v1`, written by Scripts/QA/playtest_store.py and the
 * nightly digest) and tints each room by how badly playtesters and the
 * automated surveys fared there: deaths, lag, tripwires, entrance survey
 * failures and route divergences. Hovering a room adds its card. The file is
 * re-read when it changes; nothing is written and the ROM is not touched.
 */
class RoomMatrixPlaytestOverlay {
 public:
  // $YAZE_PLAYTEST_REPORT, else the AFS scratchpad export.
  static std::filesystem::path DefaultReportPath();

  bool enabled() const { return enabled_; }
  void SetEnabled(bool enabled);
  void SetReportPath(std::filesystem::path path);
  const std::filesystem::path& report_path() const { return path_; }

  // Once per frame while drawing the grid; reloads a changed file (checked
  // every few seconds).
  void Update();
  // Only meaningful when report() is non-null.
  const zelda3::playtest::PlaytestReport* report() const {
    return enabled_ && report_.has_value() ? &*report_ : nullptr;
  }
  const std::string& error() const { return error_; }

  // Cell color for a room: `base` blended toward red by the room's heat.
  // Rooms nobody has data for keep `base`.
  ImU32 Tint(int room_id, ImU32 base) const;
  double Heat(int room_id) const;
  void DrawControls();
  void DrawTooltip(int room_id) const;

  // Test hooks.
  void SetMetric(const std::string& metric) { metric_ = metric; }
  void LoadForTest(zelda3::playtest::PlaytestReport report) {
    report_ = std::move(report);
    error_.clear();
  }

 private:
  void Reload();

  bool enabled_ = false;
  std::filesystem::path path_ = DefaultReportPath();
  std::optional<zelda3::playtest::PlaytestReport> report_;
  std::string error_;
  std::string metric_ = "risk";
  std::filesystem::file_time_type loaded_mtime_{};
  double next_check_time_ = 0.0;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_DUNGEON_WORKSPACE_ROOM_MATRIX_PLAYTEST_H_
