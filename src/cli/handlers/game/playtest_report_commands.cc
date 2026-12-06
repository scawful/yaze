#include "cli/handlers/game/playtest_report_commands.h"

#include <algorithm>
#include <optional>
#include <string>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"
#include "zelda3/playtest/playtest_report.h"

namespace yaze::cli::handlers {

namespace {

using zelda3::playtest::ParsePlaytestScope;
using zelda3::playtest::PlaytestPlace;
using zelda3::playtest::PlaytestReport;
using zelda3::playtest::PlaytestScope;
using zelda3::playtest::PlaytestScopeName;

constexpr int kDefaultTop = 10;
constexpr int kMaxTop = 500;

void AddDoubleField(resources::OutputFormatter& formatter,
                    const std::string& key, double value) {
  const std::string formatted = absl::StrFormat("%g", value);
  if (formatter.IsJson()) {
    formatter.AddRawJsonField(key, formatted);
  } else {
    formatter.AddField(key, formatted);
  }
}

void EmitMetrics(resources::OutputFormatter& formatter,
                 const PlaytestPlace& place) {
  formatter.BeginObject("metrics");
  for (const auto& [name, value] : place.metrics) {
    AddDoubleField(formatter, name, value);
  }
  formatter.EndObject();
}

}  // namespace

absl::Status PlaytestReportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (!parser.GetString("report").has_value()) {
    return absl::InvalidArgumentError("Missing required arg --report <json>.");
  }
  if (const auto scope = parser.GetString("scope");
      scope.has_value() && !ParsePlaytestScope(*scope).has_value()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid --scope '%s'. Expected room or area.", *scope));
  }
  if (parser.GetString("id").has_value() &&
      !parser.GetString("scope").has_value()) {
    return absl::InvalidArgumentError("--id needs --scope room|area.");
  }
  if (parser.GetString("top").has_value()) {
    auto top = parser.GetInt("top");
    if (!top.ok() || *top < 1 || *top > kMaxTop) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--top must be between 1 and %d.", kMaxTop));
    }
  }
  return absl::OkStatus();
}

absl::Status PlaytestReportCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto loaded = PlaytestReport::LoadFromFile(*parser.GetString("report"));
  if (!loaded.ok()) {
    return loaded.status();
  }
  const PlaytestReport& report = *loaded;
  const std::optional<PlaytestScope> scope =
      parser.GetString("scope").has_value()
          ? ParsePlaytestScope(*parser.GetString("scope"))
          : std::nullopt;

  formatter.BeginObject("Playtest Report");
  formatter.AddField("schema_version", 1);
  formatter.AddField("rom_sha256", report.rom_sha256());
  formatter.AddField("runs", report.runs());
  if (const auto sha = parser.GetString("rom-sha"); sha.has_value()) {
    formatter.AddField("rom_match",
                       absl::AsciiStrToLower(*sha) ==
                               absl::AsciiStrToLower(report.rom_sha256())
                           ? "true"
                           : "false");
  }

  if (parser.GetString("id").has_value()) {
    auto id = parser.GetHex("id");
    if (!id.ok()) {
      return id.status();
    }
    formatter.AddField("scope", PlaytestScopeName(*scope));
    formatter.AddField("id", *id);
    const PlaytestPlace* place = report.Find(*scope, *id);
    formatter.AddField("observed", place != nullptr ? "true" : "false");
    if (place != nullptr) {
      EmitMetrics(formatter, *place);
    }
    AddDoubleField(formatter, "heat", report.Heat(*scope, *id));
    formatter.BeginArray("card");
    for (const auto& line : report.CardLines(*scope, *id)) {
      formatter.AddArrayItem(line);
    }
    formatter.EndArray();
  } else {
    const std::string metric = parser.GetString("metric").value_or("deaths");
    int top = kDefaultTop;
    if (parser.GetString("top").has_value()) {
      top = *parser.GetInt("top");
    }
    formatter.AddField("metric", metric);
    formatter.BeginArray("places");
    for (const PlaytestPlace* place :
         report.Top(metric, static_cast<size_t>(top), scope)) {
      formatter.BeginObject();
      formatter.AddField("scope", PlaytestScopeName(place->scope));
      formatter.AddField("id", place->id);
      AddDoubleField(formatter, "value", place->Metric(metric));
      AddDoubleField(formatter, "heat",
                     report.Heat(place->scope, place->id, metric));
      formatter.EndObject();
    }
    formatter.EndArray();
  }
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
