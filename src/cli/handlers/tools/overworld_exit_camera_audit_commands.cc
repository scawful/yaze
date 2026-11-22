#include "cli/handlers/tools/overworld_exit_camera_audit_commands.h"

#include <cstdlib>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "zelda3/overworld/overworld_exit.h"

namespace yaze::cli {

const char* ExitCameraStatusName(ExitCameraStatus status) {
  switch (status) {
    case ExitCameraStatus::kOk:
      return "ok";
    case ExitCameraStatus::kWarning:
      return "warning";
    case ExitCameraStatus::kViolation:
      return "violation";
    case ExitCameraStatus::kSkipped:
      return "skipped";
  }
  return "unknown";
}

ExitCameraAuditReport AuditExitCameraTriggers(
    const std::vector<zelda3::OverworldExit>& exits) {
  ExitCameraAuditReport report;
  report.findings.reserve(exits.size());
  for (size_t i = 0; i < exits.size(); ++i) {
    const zelda3::OverworldExit& exit = exits[i];
    ExitCameraFinding f;
    f.index = static_cast<int>(i);
    f.room_id = exit.room_id_;
    f.overworld_id = static_cast<uint8_t>(exit.map_id_);
    f.vertical_scroll = exit.y_scroll_;
    f.horizontal_scroll = exit.x_scroll_;
    f.camera_trigger_y = exit.y_camera_;
    f.camera_trigger_x = exit.x_camera_;
    f.expected_y =
        static_cast<uint16_t>(exit.y_scroll_ + kExitCameraTriggerYOffset);
    f.expected_x =
        static_cast<uint16_t>(exit.x_scroll_ + kExitCameraTriggerXOffset);
    f.delta_y = static_cast<int>(f.camera_trigger_y) - f.expected_y;
    f.delta_x = static_cast<int>(f.camera_trigger_x) - f.expected_x;

    if (exit.deleted_) {
      f.status = ExitCameraStatus::kSkipped;
      f.skip_reason = "deleted (player X/Y = $FFFF)";
    } else if (f.overworld_id >= 0x80 && f.overworld_id <= 0x8F) {
      // Original special overworld areas (Master Sword grove, Zora's
      // Domain, ...) use their own camera bounds.
      f.status = ExitCameraStatus::kSkipped;
      f.skip_reason = "special overworld area $80-$8F";
    } else if (f.delta_y == 0 && f.delta_x == 0) {
      f.status = ExitCameraStatus::kOk;
    } else if (std::abs(f.delta_y) <= kExitCameraTriggerTolerance &&
               std::abs(f.delta_x) <= kExitCameraTriggerTolerance) {
      f.status = ExitCameraStatus::kWarning;
    } else {
      f.status = ExitCameraStatus::kViolation;
    }

    switch (f.status) {
      case ExitCameraStatus::kOk:
        ++report.ok;
        break;
      case ExitCameraStatus::kWarning:
        ++report.warnings;
        break;
      case ExitCameraStatus::kViolation:
        ++report.violations;
        break;
      case ExitCameraStatus::kSkipped:
        ++report.skipped;
        break;
    }
    report.findings.push_back(std::move(f));
  }
  return report;
}

namespace {

nlohmann::ordered_json FindingToJson(const ExitCameraFinding& f) {
  nlohmann::ordered_json j;
  j["index"] = f.index;
  j["room_id"] = absl::StrFormat("0x%03X", f.room_id);
  j["overworld_id"] = absl::StrFormat("0x%02X", f.overworld_id);
  j["vertical_scroll"] = absl::StrFormat("0x%04X", f.vertical_scroll);
  j["horizontal_scroll"] = absl::StrFormat("0x%04X", f.horizontal_scroll);
  j["camera_trigger_y"] = absl::StrFormat("0x%04X", f.camera_trigger_y);
  j["camera_trigger_x"] = absl::StrFormat("0x%04X", f.camera_trigger_x);
  j["expected_y"] = absl::StrFormat("0x%04X", f.expected_y);
  j["expected_x"] = absl::StrFormat("0x%04X", f.expected_x);
  j["delta_y"] = f.delta_y;
  j["delta_x"] = f.delta_x;
  j["status"] = ExitCameraStatusName(f.status);
  if (!f.skip_reason.empty()) {
    j["skip_reason"] = f.skip_reason;
  }
  return j;
}

std::string FindingToText(const ExitCameraFinding& f) {
  return absl::StrFormat(
      "  #%-2d room $%03X ow $%02X  scroll y=$%04X x=$%04X  trigger "
      "y=$%04X x=$%04X  expected y=$%04X x=$%04X  delta %+d/%+d\n",
      f.index, f.room_id, f.overworld_id, f.vertical_scroll,
      f.horizontal_scroll, f.camera_trigger_y, f.camera_trigger_x, f.expected_y,
      f.expected_x, f.delta_y, f.delta_x);
}

}  // namespace

absl::Status OverworldExitCameraAuditCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& /*parser*/,
    resources::OutputFormatter& formatter) {
  auto exits_or = zelda3::LoadExits(rom);
  if (!exits_or.ok()) {
    return exits_or.status();
  }
  const ExitCameraAuditReport report = AuditExitCameraTriggers(*exits_or);
  const int checked = static_cast<int>(report.findings.size()) - report.skipped;

  if (formatter.IsJson()) {
    nlohmann::ordered_json summary;
    summary["entries"] = report.findings.size();
    summary["checked"] = checked;
    summary["ok"] = report.ok;
    summary["warnings"] = report.warnings;
    summary["violations"] = report.violations;
    summary["skipped"] = report.skipped;
    summary["rule"] =
        "camera_trigger_y == vertical_scroll + 0x6F; camera_trigger_x == "
        "horizontal_scroll + 0x7F";
    summary["tolerance"] = kExitCameraTriggerTolerance;
    nlohmann::ordered_json violations = nlohmann::ordered_json::array();
    nlohmann::ordered_json warnings = nlohmann::ordered_json::array();
    nlohmann::ordered_json skipped = nlohmann::ordered_json::array();
    for (const auto& f : report.findings) {
      if (f.status == ExitCameraStatus::kViolation) {
        violations.push_back(FindingToJson(f));
      } else if (f.status == ExitCameraStatus::kWarning) {
        warnings.push_back(FindingToJson(f));
      } else if (f.status == ExitCameraStatus::kSkipped) {
        skipped.push_back(FindingToJson(f));
      }
    }
    formatter.AddRawJsonField("summary", summary.dump());
    formatter.AddRawJsonField("violations", violations.dump());
    formatter.AddRawJsonField("warnings", warnings.dump());
    formatter.AddRawJsonField("skipped", skipped.dump());
  } else {
    std::string text = absl::StrFormat(
        "UnderworldExitData: %d entries, %d checked, %d ok, %d warnings "
        "(within %d px), %d violations, %d skipped\n"
        "Rule: trigger Y = scroll Y + $6F, trigger X = scroll X + $7F\n",
        static_cast<int>(report.findings.size()), checked, report.ok,
        report.warnings, kExitCameraTriggerTolerance, report.violations,
        report.skipped);
    const struct {
      ExitCameraStatus status;
      const char* heading;
    } sections[] = {{ExitCameraStatus::kViolation, "Violations"},
                    {ExitCameraStatus::kWarning, "Warnings"},
                    {ExitCameraStatus::kSkipped, "Skipped"}};
    for (const auto& section : sections) {
      std::string body;
      for (const auto& f : report.findings) {
        if (f.status != section.status)
          continue;
        body += FindingToText(f);
        if (!f.skip_reason.empty()) {
          body += "      reason: " + f.skip_reason + "\n";
        }
      }
      if (!body.empty()) {
        text += std::string(section.heading) + ":\n" + body;
      }
    }
    formatter.AddRawText(text);
  }

  if (report.violations > 0) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "%d exit camera trigger violation(s)", report.violations));
  }
  return absl::OkStatus();
}

}  // namespace yaze::cli
