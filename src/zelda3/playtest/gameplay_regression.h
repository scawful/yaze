#ifndef YAZE_ZELDA3_PLAYTEST_GAMEPLAY_REGRESSION_H_
#define YAZE_ZELDA3_PLAYTEST_GAMEPLAY_REGRESSION_H_

#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::zelda3::playtest {

struct GameplayPreview {
  std::string label, image, baseline_image;
  int frame;
  std::string detail;
};

// Results describe recorded gameplay only. A successful check does not certify
// the currently open ROM or any frames outside the interval in the suite.
struct GameplayCheck {
  std::string name;
  std::string kind;
  std::string status;  // "pass", "fail" or "incomplete"
  std::string summary;
  std::string run_sha256;
  std::string baseline_sha256;
  std::string image;
  std::string baseline_image;
  int first_frame = -1;
  std::vector<std::string> details;
  int frames_checked = 0;
  int first_scene = -1;
  int first_tick = -1;
  int first_actor = -1;
  int first_camera = -1;
  int first_player = -1;
  int first_oam = -1;
  int first_pixels = -1;
  int first_hp = -1;
  std::vector<GameplayPreview> previews;
};

struct GameplayReport {
  std::vector<GameplayCheck> checks;
  bool passed() const;
};

// The editor and CLI look for the same local, optional suite. No recording
// is read until the reviewer explicitly runs the checks.
std::string ProjectGameplaySuite(const std::string& project_file);

// Open an explicit suite or project folder. Resolve relative paths beside the suite. This can
// read many frame pairs, so callers in the editor should use a worker thread.
absl::StatusOr<GameplayReport> CheckGameplaySuite(const std::string& path);

}  // namespace yaze::zelda3::playtest

#endif  // YAZE_ZELDA3_PLAYTEST_GAMEPLAY_REGRESSION_H_
