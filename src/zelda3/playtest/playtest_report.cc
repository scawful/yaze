#include "zelda3/playtest/playtest_report.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>
#include "absl/status/status.h"
#include "absl/strings/str_format.h"

namespace yaze::zelda3::playtest {

namespace {

constexpr double kLagFullHeatPercent = 10.0;

std::optional<PlaytestScope> ScopeFromJson(const nlohmann::json& value) {
  if (!value.is_string()) {
    return std::nullopt;
  }
  return ParsePlaytestScope(value.get<std::string>());
}

}  // namespace

const char* PlaytestScopeName(PlaytestScope scope) {
  return scope == PlaytestScope::kRoom ? "room" : "area";
}

std::optional<PlaytestScope> ParsePlaytestScope(const std::string& text) {
  if (text == "room") {
    return PlaytestScope::kRoom;
  }
  if (text == "area") {
    return PlaytestScope::kArea;
  }
  return std::nullopt;
}

double PlaytestPlace::Metric(const std::string& name) const {
  const auto it = metrics.find(name);
  return it == metrics.end() ? 0.0 : it->second;
}

const std::vector<std::string>& PlaytestRiskMetrics() {
  static const std::vector<std::string> kMetrics = {
      "deaths",      "tripwires", "survey_failures", "lag_pct",
      "divergences", "hp_lost",   "damage_taken"};
  return kMetrics;
}

absl::StatusOr<PlaytestReport> PlaytestReport::Parse(
    const std::string& json_text) {
  nlohmann::json doc = nlohmann::json::parse(json_text, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) {
    return absl::InvalidArgumentError("playtest report is not a JSON object");
  }
  if (doc.value("schema", std::string()) != kPlaytestReportSchema) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "playtest report schema must be %s", kPlaytestReportSchema));
  }
  PlaytestReport report;
  report.rom_sha256_ = doc.value("rom_sha256", std::string());
  report.runs_ = doc.value("runs", 0);
  if (const auto it = doc.find("locations");
      it != doc.end() && it->is_array()) {
    for (const auto& row : *it) {
      const auto scope = ScopeFromJson(row.value("scope", nlohmann::json()));
      if (!scope.has_value() || !row.contains("id") ||
          !row["id"].is_number_integer()) {
        return absl::InvalidArgumentError(
            "playtest location needs scope room|area and an integer id");
      }
      PlaytestPlace place;
      place.scope = *scope;
      place.id = row["id"].get<int>();
      if (const auto metrics = row.find("metrics");
          metrics != row.end() && metrics->is_object()) {
        for (const auto& [name, value] : metrics->items()) {
          if (value.is_number()) {
            place.metrics[name] = value.get<double>();
          }
        }
      }
      report.places_.push_back(std::move(place));
    }
  }
  if (const auto it = doc.find("markers"); it != doc.end() && it->is_array()) {
    for (const auto& row : *it) {
      PlaytestMarker marker;
      marker.dt = row.value("dt", 0.0);
      marker.text = row.value("text", std::string());
      marker.scope = ScopeFromJson(row.value("scope", nlohmann::json()));
      if (row.contains("loc") && row["loc"].is_number_integer()) {
        marker.id = row["loc"].get<int>();
      }
      report.markers_.push_back(std::move(marker));
    }
  }
  return report;
}

absl::StatusOr<PlaytestReport> PlaytestReport::LoadFromFile(
    const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return absl::NotFoundError(
        absl::StrFormat("cannot read playtest report %s", path));
  }
  std::stringstream buffer;
  buffer << file.rdbuf();
  return Parse(buffer.str());
}

const PlaytestPlace* PlaytestReport::Find(PlaytestScope scope, int id) const {
  for (const auto& place : places_) {
    if (place.scope == scope && place.id == id) {
      return &place;
    }
  }
  return nullptr;
}

std::vector<PlaytestMarker> PlaytestReport::MarkersAt(PlaytestScope scope,
                                                      int id) const {
  std::vector<PlaytestMarker> out;
  for (const auto& marker : markers_) {
    if (marker.scope == scope && marker.id == id) {
      out.push_back(marker);
    }
  }
  return out;
}

double PlaytestReport::MaxMetric(PlaytestScope scope,
                                 const std::string& metric) const {
  double best = 0.0;
  for (const auto& place : places_) {
    if (place.scope == scope) {
      best = std::max(best, place.Metric(metric));
    }
  }
  return best;
}

std::vector<const PlaytestPlace*> PlaytestReport::Top(
    const std::string& metric, size_t limit,
    std::optional<PlaytestScope> scope) const {
  std::vector<const PlaytestPlace*> rows;
  for (const auto& place : places_) {
    if ((!scope.has_value() || place.scope == *scope) &&
        place.Metric(metric) > 0.0) {
      rows.push_back(&place);
    }
  }
  std::stable_sort(rows.begin(), rows.end(),
                   [&metric](const PlaytestPlace* a, const PlaytestPlace* b) {
                     return a->Metric(metric) > b->Metric(metric);
                   });
  if (rows.size() > limit) {
    rows.resize(limit);
  }
  return rows;
}

double PlaytestReport::Heat(PlaytestScope scope, int id,
                            const std::string& metric) const {
  const PlaytestPlace* place = Find(scope, id);
  if (place == nullptr) {
    return 0.0;
  }
  auto normalized = [&](const std::string& name) {
    const double value = place->Metric(name);
    if (value <= 0.0) {
      return 0.0;
    }
    if (name == "lag_pct") {
      return std::min(1.0, value / kLagFullHeatPercent);
    }
    const double max = MaxMetric(scope, name);
    return max > 0.0 ? std::min(1.0, value / max) : 0.0;
  };
  if (metric != "risk") {
    return normalized(metric);
  }
  double heat = 0.0;
  for (const auto& name : PlaytestRiskMetrics()) {
    heat = std::max(heat, normalized(name));
  }
  return heat;
}

std::vector<std::string> PlaytestReport::CardLines(PlaytestScope scope,
                                                   int id) const {
  std::vector<std::string> lines;
  const PlaytestPlace* place = Find(scope, id);
  if (place == nullptr) {
    return lines;
  }
  if (place->Metric("visits") > 0.0 || place->Metric("seconds") > 0.0) {
    lines.push_back(absl::StrFormat("Played: %g visit(s), %.0f s",
                                    place->Metric("visits"),
                                    place->Metric("seconds")));
  }
  if (place->Metric("route_visits") > 0.0) {
    lines.push_back("On the earned route");
  }
  struct Row {
    const char* metric;
    const char* label;
  };
  static const Row kRows[] = {
      {"deaths", "Deaths"},
      {"hp_lost", "HP lost"},
      {"damage_taken", "Boss damage taken"},
      {"tripwires", "Tripwire hits"},
      {"survey_failures", "Entrance survey failures"},
      {"divergences", "Route divergences"},
  };
  for (const auto& row : kRows) {
    if (const double value = place->Metric(row.metric); value > 0.0) {
      lines.push_back(absl::StrFormat("%s: %g", row.label, value));
    }
  }
  if (const double lag = place->Metric("lag_pct"); lag > 0.0) {
    lines.push_back(absl::StrFormat("Lag frames: %.1f%%", lag));
  }
  for (const auto& marker : MarkersAt(scope, id)) {
    lines.push_back("Note: " + marker.text);
  }
  return lines;
}

}  // namespace yaze::zelda3::playtest
