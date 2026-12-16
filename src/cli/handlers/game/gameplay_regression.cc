#include "cli/handlers/game/gameplay_regression.h"

#include <nlohmann/json.hpp>
#include "absl/strings/str_format.h"
#include "zelda3/playtest/gameplay_regression.h"

namespace yaze::cli::handlers {

absl::Status GameplayRegressionCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (parser.GetString("suite").value_or("").empty())
    return absl::InvalidArgumentError("Specify --suite=<checks.json>");
  return absl::OkStatus();
}

absl::Status GameplayRegressionCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto report =
      zelda3::playtest::CheckGameplaySuite(*parser.GetString("suite"));
  if (!report.ok())
    return report.status();
  formatter.AddField("schema", "yaze.gameplay-results.v1");
  formatter.AddField("passed", report->passed());
  nlohmann::json results = nlohmann::json::array();
  int failed = 0, incomplete = 0;
  for (const auto& r : report->checks) {
    failed += r.status == "fail";
    incomplete += r.status == "incomplete";
    if (formatter.IsJson()) {
      nlohmann::json item{{"name", r.name},
                          {"status", r.status},
                          {"kind", r.kind},
                          {"summary", r.summary},
                          {"run_sha256", r.run_sha256},
                          {"frames_checked", r.frames_checked},
                          {"details", r.details}};
      if (!r.baseline_sha256.empty())
        item["baseline_sha256"] = r.baseline_sha256;
      if (!r.image.empty())
        item["image"] = r.image;
      if (!r.baseline_image.empty())
        item["baseline_image"] = r.baseline_image;
      if (r.first_frame > 0)
        item["first_frame"] = r.first_frame;
      if (r.first_scene > 0)
        item["first_scene"] = r.first_scene;
      if (r.first_tick > 0)
        item["first_tick"] = r.first_tick;
      if (r.first_actor > 0)
        item["first_actor"] = r.first_actor;
      if (r.first_player > 0)
        item["first_player"] = r.first_player;
      if (r.first_camera > 0)
        item["first_camera"] = r.first_camera;
      if (r.first_oam > 0)
        item["first_oam"] = r.first_oam;
      if (r.first_pixels > 0)
        item["first_pixels"] = r.first_pixels;
      if (r.first_hp > 0)
        item["first_hp"] = r.first_hp;
      for (const auto& p : r.previews)
        item["previews"].push_back({{"label", p.label},
                                    {"frame", p.frame},
                                    {"detail", p.detail},
                                    {"image", p.image},
                                    {"baseline_image", p.baseline_image}});
      results.push_back(std::move(item));
    } else {
      formatter.AddRawText(
          absl::StrFormat("[%s] %s  %s\n", r.status, r.name, r.summary));
      for (const auto& d : r.details)
        formatter.AddRawText("  " + d + "\n");
    }
  }
  if (formatter.IsJson())
    formatter.AddRawJsonField("checks", results.dump());
  formatter.AddField("failed", failed);
  formatter.AddField("incomplete", incomplete);
  if (!report->passed() && !parser.HasFlag("report-only"))
    return absl::FailedPreconditionError(absl::StrFormat(
        "Gameplay checks: %d failed, %d incomplete", failed, incomplete));
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
