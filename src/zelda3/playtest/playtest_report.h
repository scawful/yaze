#ifndef YAZE_ZELDA3_PLAYTEST_PLAYTEST_REPORT_H_
#define YAZE_ZELDA3_PLAYTEST_PLAYTEST_REPORT_H_

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace yaze::zelda3::playtest {

// Reader for `oos.playtest_report.v1`, the place-keyed export of the Oracle
// playtest store (Scripts/QA/playtest_store.py report). Each location is a
// dungeon/interior room ($A0) or an overworld area ($8A) with named metrics:
// seconds, visits, deaths, hp_lost, lag_pct, tripwires, survey_failures,
// divergences, damage_taken, route_visits. Read-only; the ROM is not involved.

inline constexpr char kPlaytestReportSchema[] = "oos.playtest_report.v1";

enum class PlaytestScope { kRoom, kArea };

const char* PlaytestScopeName(PlaytestScope scope);
std::optional<PlaytestScope> ParsePlaytestScope(const std::string& text);

struct PlaytestPlace {
  PlaytestScope scope = PlaytestScope::kRoom;
  int id = 0;
  std::map<std::string, double> metrics;

  double Metric(const std::string& name) const;
};

struct PlaytestMarker {
  double dt = 0.0;
  std::string text;
  std::optional<PlaytestScope> scope;
  int id = -1;
};

// Metrics where a larger number means a worse place, in digest order. Heat
// folds these; seconds, visits and route_visits are traffic, not risk.
const std::vector<std::string>& PlaytestRiskMetrics();

class PlaytestReport {
 public:
  static absl::StatusOr<PlaytestReport> Parse(const std::string& json_text);
  static absl::StatusOr<PlaytestReport> LoadFromFile(const std::string& path);

  const std::string& rom_sha256() const { return rom_sha256_; }
  int runs() const { return runs_; }
  const std::vector<PlaytestPlace>& places() const { return places_; }
  const std::vector<PlaytestMarker>& markers() const { return markers_; }

  const PlaytestPlace* Find(PlaytestScope scope, int id) const;
  std::vector<PlaytestMarker> MarkersAt(PlaytestScope scope, int id) const;

  // Largest value of a metric across places of one scope (0 when none).
  double MaxMetric(PlaytestScope scope, const std::string& metric) const;
  // Places with a positive value for `metric`, worst first, at most `limit`.
  std::vector<const PlaytestPlace*> Top(
      const std::string& metric, size_t limit,
      std::optional<PlaytestScope> scope = std::nullopt) const;
  // 0..1. `risk` folds every risk metric (each divided by its scope maximum;
  // lag_pct by 10 percent, capped); any other name is that metric over its
  // scope maximum. Unknown places and empty reports are 0.
  double Heat(PlaytestScope scope, int id,
              const std::string& metric = "risk") const;
  // Plain-text lines for a tooltip or card, empty when nothing was observed.
  std::vector<std::string> CardLines(PlaytestScope scope, int id) const;

 private:
  std::string rom_sha256_;
  int runs_ = 0;
  std::vector<PlaytestPlace> places_;
  std::vector<PlaytestMarker> markers_;
};

}  // namespace yaze::zelda3::playtest

#endif  // YAZE_ZELDA3_PLAYTEST_PLAYTEST_REPORT_H_
