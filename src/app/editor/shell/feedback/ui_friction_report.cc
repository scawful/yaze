#include "app/editor/shell/feedback/ui_friction_report.h"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "nlohmann/json.hpp"
#include "util/platform_paths.h"

namespace yaze::editor {
namespace {

namespace fs = std::filesystem;

constexpr char kRootEnvVar[] = "YAZE_UI_FRICTION_DIR";
constexpr int kMaxFolderSuffix = 100;

double RoundForJson(float value) {
  return std::round(static_cast<double>(value) * 1000.0) / 1000.0;
}

nlohmann::json StringOrNull(const std::string& value) {
  return value.empty() ? nlohmann::json(nullptr) : nlohmann::json(value);
}

std::string DescribeError(const std::error_code& ec) {
  return ec ? ec.message() : std::string("unknown error");
}

}  // namespace

std::string FormatUiFrictionFolderName(absl::Time captured_at) {
  return absl::FormatTime("%Y%m%dT%H%M%SZ", captured_at, absl::UTCTimeZone());
}

absl::StatusOr<fs::path> ResolveUiFrictionRoot() {
  if (const char* override_dir = std::getenv(kRootEnvVar);
      override_dir != nullptr && *override_dir != '\0') {
    return fs::path(override_dir);
  }

  const fs::path home = util::PlatformPaths::GetHomeDirectory();
  if (!home.empty() && home != ".") {
    const fs::path scratchpad =
        home / ".context" / "projects" / "oracle-of-secrets" / "scratchpad";
    std::error_code ec;
    if (fs::is_directory(scratchpad, ec) && !ec) {
      return scratchpad / "ui_friction";
    }
  }

  auto app_data = util::PlatformPaths::GetAppDataDirectory();
  if (!app_data.ok()) {
    return absl::FailedPreconditionError(absl::StrCat(
        "No folder for UI friction reports: ", app_data.status().message()));
  }
  return *app_data / "ui_friction";
}

absl::StatusOr<fs::path> CreateUiFrictionStagingFolder(const fs::path& root,
                                                       absl::Time captured_at) {
  if (root.empty()) {
    return absl::InvalidArgumentError("The report folder path is empty.");
  }
  const fs::path pending = root / kUiFrictionPendingDir;
  std::error_code ec;
  fs::create_directories(pending, ec);
  if (ec) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Could not create %s: %s", pending.string(), DescribeError(ec)));
  }

  const std::string base = FormatUiFrictionFolderName(captured_at);
  for (int attempt = 1; attempt <= kMaxFolderSuffix; ++attempt) {
    const std::string name =
        attempt == 1 ? base : absl::StrCat(base, "-", attempt);
    // A finished report with this name already exists; skip the name so the
    // later rename cannot collide.
    if (fs::exists(root / name, ec)) {
      continue;
    }
    const fs::path candidate = pending / name;
    ec.clear();
    if (fs::create_directory(candidate, ec)) {
      return candidate;
    }
    if (ec) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "Could not create %s: %s", candidate.string(), DescribeError(ec)));
    }
  }
  return absl::ResourceExhaustedError(
      absl::StrFormat("More than %d reports for %s already exist in %s.",
                      kMaxFolderSuffix, base, root.string()));
}

std::string BuildUiFrictionReportJson(const UiFrictionReport& report) {
  nlohmann::json json;
  json["schema"] = kUiFrictionReportSchema;
  json["captured_at_utc"] = absl::FormatTime(
      "%Y-%m-%dT%H:%M:%SZ", report.captured_at, absl::UTCTimeZone());
  json["note"] = report.note;
  if (report.scene) {
    const auto& scene = *report.scene;
    json["scene"] = {{"target", scene.target},
                     {"details", scene.details},
                     {"project", scene.project},
                     {"loaded_rom_hash", scene.loaded_rom_hash},
                     {"unsaved", scene.unsaved}};
  }
  json["active_editor"] = report.active_editor;
  json["editor_context"] = {
      {"title", StringOrNull(report.editor_context_title)},
      {"subtitle", StringOrNull(report.editor_context_subtitle)},
  };
  json["open_panels"] = report.open_panels;
  json["theme"] = report.theme;
  json["interface_scale"] = RoundForJson(report.interface_scale);
  json["font_scale"] = RoundForJson(report.font_scale);
  json["yaze_version"] = report.yaze_version;
  json["yaze_commit"] = report.yaze_commit;
  json["mouse"] = {{"x", RoundForJson(report.mouse_x)},
                   {"y", RoundForJson(report.mouse_y)}};
  json["hovered_window"] = StringOrNull(report.hovered_window);
  json["hovered_root_window"] = StringOrNull(report.hovered_root_window);
  json["hovered_imgui_id"] = report.hovered_imgui_id;
  if (report.hovered_widget.has_value()) {
    const auto& widget = *report.hovered_widget;
    json["hovered_widget"] = {
        {"id", widget.id},
        {"type", widget.type},
        {"label", widget.label},
        {"window", widget.window_name},
        {"imgui_id", widget.imgui_id},
    };
  } else {
    json["hovered_widget"] = nullptr;
  }
  json["display"] = {
      {"width", RoundForJson(report.display_width)},
      {"height", RoundForJson(report.display_height)},
      {"framebuffer_scale", RoundForJson(report.framebuffer_scale)},
  };
  json["screenshot"] = StringOrNull(report.screenshot_file);
  json["screenshot_error"] = StringOrNull(report.screenshot_error);

  // Notes are user text; replace invalid UTF-8 instead of throwing.
  return json.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) +
         "\n";
}

absl::StatusOr<fs::path> CommitUiFrictionReport(
    const fs::path& staging_dir, const fs::path& root,
    const UiFrictionReport& report) {
  std::error_code ec;
  if (!fs::is_directory(staging_dir, ec)) {
    return absl::NotFoundError(absl::StrFormat(
        "The capture folder %s is gone; press the shortcut again.",
        staging_dir.string()));
  }

  const fs::path report_path = staging_dir / kUiFrictionReportFile;
  {
    std::ofstream out(report_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Could not write %s.", report_path.string()));
    }
    out << BuildUiFrictionReportJson(report);
    out.flush();
    if (!out) {
      return absl::DataLossError(absl::StrFormat(
          "Writing %s stopped early (disk full?).", report_path.string()));
    }
  }

  const std::string base = staging_dir.filename().string();
  for (int attempt = 1; attempt <= kMaxFolderSuffix; ++attempt) {
    const fs::path target =
        root / (attempt == 1 ? base : absl::StrCat(base, "-", attempt));
    if (fs::exists(target, ec)) {
      continue;
    }
    ec.clear();
    fs::rename(staging_dir, target, ec);
    if (!ec) {
      return target;
    }
    return absl::PermissionDeniedError(
        absl::StrFormat("Could not move the report to %s: %s", target.string(),
                        DescribeError(ec)));
  }
  return absl::ResourceExhaustedError(
      absl::StrFormat("More than %d reports named %s already exist in %s.",
                      kMaxFolderSuffix, base, root.string()));
}

absl::Status DiscardUiFrictionStaging(const fs::path& staging_dir,
                                      const fs::path& root) {
  if (staging_dir.empty()) {
    return absl::OkStatus();
  }
  const fs::path pending = (root / kUiFrictionPendingDir).lexically_normal();
  const fs::path parent = staging_dir.lexically_normal().parent_path();
  if (parent != pending) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Refusing to delete %s: it is not a capture folder in %s.",
        staging_dir.string(), pending.string()));
  }
  std::error_code ec;
  fs::remove_all(staging_dir, ec);
  if (ec) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Could not remove %s: %s", staging_dir.string(), DescribeError(ec)));
  }
  return absl::OkStatus();
}

}  // namespace yaze::editor
