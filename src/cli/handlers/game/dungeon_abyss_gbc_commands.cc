#include "cli/handlers/game/dungeon_abyss_gbc_commands.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <system_error>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "core/project.h"
#include "util/macro.h"
#include "zelda3/resource_labels.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace abyss = zelda3::abyss_gbc;

namespace {

bool Contains(const std::vector<int>& rooms, int room_id) {
  return std::find(rooms.begin(), rooms.end(), room_id) != rooms.end();
}

// The coverage.json style that was generated with `room_id`, or "" when the
// last generator run did not include the room.
std::string CoverageStyleForRoom(const abyss::Coverage& coverage, int room_id) {
  for (const auto& [name, style] : coverage.styles()) {
    if (Contains(style.rooms, room_id)) {
      return name;
    }
  }
  return "";
}

absl::StatusOr<std::string> ReadText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot read %s", path.string()));
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

absl::StatusOr<std::optional<abyss::Coverage>> LoadCoverageIfPresent(
    const std::filesystem::path& data_dir) {
  const auto path = data_dir / abyss::kCoverageFileName;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return std::optional<abyss::Coverage>();
  }
  ASSIGN_OR_RETURN(auto coverage, abyss::Coverage::LoadFile(path));
  return std::optional<abyss::Coverage>(std::move(coverage));
}

void AddRoomArray(resources::OutputFormatter& formatter, const std::string& key,
                  const std::vector<int>& rooms) {
  formatter.BeginArray(key);
  for (int room : rooms) {
    formatter.AddArrayItem(abyss::FormatRoomId(room));
  }
  formatter.EndArray();
}

void AddDrift(resources::OutputFormatter& formatter,
              const abyss::StyleConfig& config,
              const std::optional<abyss::Coverage>& coverage) {
  formatter.AddField("coverage_present", coverage.has_value());
  if (!coverage.has_value()) {
    return;
  }
  const auto drift = abyss::CoverageDrift(config, *coverage);
  formatter.AddField("regenerate_needed", !drift.empty());
  formatter.BeginArray("drift");
  for (const auto& line : drift) {
    formatter.AddArrayItem(line);
  }
  formatter.EndArray();
  if (!drift.empty()) {
    formatter.AddField("regenerate_command", abyss::kRegenerateCommand);
  }
}

}  // namespace

absl::StatusOr<std::filesystem::path> ResolveAbyssGbcDataDir(
    const resources::ArgumentParser& parser,
    const project::YazeProject* project) {
  if (const auto dir = parser.GetString("abyss-dir"); dir.has_value()) {
    if (dir->empty() || absl::StartsWith(*dir, "--")) {
      return absl::InvalidArgumentError("--abyss-dir needs a directory");
    }
    return std::filesystem::path(*dir);
  }

  std::string code_folder;
  if (project != nullptr) {
    if (!project->code_folder.empty()) {
      code_folder = project->GetAbsolutePath(project->code_folder);
    }
  } else if (const auto project_path = parser.GetString("project-context");
             project_path.has_value() && !project_path->empty()) {
    // Opening a project rewires the global label provider; put it back.
    const auto label_state = zelda3::GetResourceLabels().SnapshotState();
    project::YazeProject local;
    const auto status = local.Open(*project_path);
    if (status.ok() && !local.code_folder.empty()) {
      code_folder = local.GetAbsolutePath(local.code_folder);
    }
    zelda3::GetResourceLabels().RestoreState(label_state);
    if (!status.ok()) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Failed to open project context '%s': %s",
                          *project_path, status.message()));
    }
  } else {
    return absl::InvalidArgumentError(
        "Pass --abyss-dir=<Dungeons/Data/abyss_gbc> or "
        "--project-context=<project.yaze>");
  }

  if (code_folder.empty()) {
    return absl::FailedPreconditionError(
        "The project has no code_folder, so its Abyss GBC data cannot be "
        "found; pass --abyss-dir");
  }
  return std::filesystem::path(code_folder) / abyss::kDataDirRelative;
}

absl::StatusOr<std::optional<AbyssGbcRoomView>> LoadAbyssGbcRoomView(
    const std::filesystem::path& data_dir, int room_id,
    std::string_view style_override) {
  ASSIGN_OR_RETURN(auto config, abyss::StyleConfig::LoadFile(
                                    data_dir / abyss::kStylesFileName));
  ASSIGN_OR_RETURN(auto coverage, abyss::Coverage::LoadFile(
                                      data_dir / abyss::kCoverageFileName));

  const auto assignment = config.StyleForRoom(room_id);
  const abyss::Style* style = assignment.style;
  if (!style_override.empty()) {
    style = config.FindStyle(style_override);
    if (style == nullptr) {
      return absl::NotFoundError(
          absl::StrFormat("No Abyss GBC style named '%s'", style_override));
    }
  }
  if (style == nullptr) {
    return std::optional<AbyssGbcRoomView>();
  }

  const auto* coverage_style = coverage.FindStyle(style->name);
  if (coverage_style == nullptr) {
    return absl::FailedPreconditionError(
        absl::StrFormat("coverage.json has no '%s' style yet; run %s",
                        style->name, abyss::kRegenerateCommand));
  }

  AbyssGbcRoomView view;
  view.style_name = style->name;
  view.style_id = style->style_id;
  view.assigned = assignment.style == style;
  view.voter = view.assigned && assignment.voter;
  view.generated = Contains(coverage_style->rooms, room_id);
  ASSIGN_OR_RETURN(view.view, abyss::BuildStyleView(data_dir, *coverage_style));
  return std::optional<AbyssGbcRoomView>(std::move(view));
}

absl::Status DungeonAbyssStyleCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const bool list = parser.HasFlag("list");
  const bool has_room = parser.GetString("room").has_value();
  if (list == has_room) {
    return absl::InvalidArgumentError("Pass exactly one of --list or --room");
  }
  if (list && (parser.GetString("set").has_value() || parser.HasFlag("set"))) {
    return absl::InvalidArgumentError("--set needs --room, not --list");
  }
  if (parser.HasFlag("set") && !parser.GetString("set").has_value()) {
    return absl::InvalidArgumentError("--set needs a style name or none");
  }
  if (!parser.GetString("set").has_value() &&
      (parser.HasFlag("voter") || parser.HasFlag("write"))) {
    return absl::InvalidArgumentError("--voter and --write need --set");
  }
  if (has_room) {
    RETURN_IF_ERROR(abyss::ParseRoomId(*parser.GetString("room")).status());
  }
  return absl::OkStatus();
}

absl::Status DungeonAbyssStyleCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const auto data_dir,
                   ResolveAbyssGbcDataDir(parser, project_));
  const auto styles_path = data_dir / abyss::kStylesFileName;
  ASSIGN_OR_RETURN(const std::string styles_text, ReadText(styles_path));
  ASSIGN_OR_RETURN(const auto config, abyss::StyleConfig::Parse(styles_text));
  ASSIGN_OR_RETURN(const auto coverage, LoadCoverageIfPresent(data_dir));

  formatter.AddField("styles_path", styles_path.string());

  if (parser.HasFlag("list")) {
    formatter.BeginArray("styles");
    for (const auto& style : config.styles()) {
      formatter.BeginObject();
      formatter.AddField("name", style.name);
      formatter.AddField("style_id", style.style_id);
      AddRoomArray(formatter, "rooms", style.rooms);
      AddRoomArray(formatter, "more_rooms", style.more_rooms);
      formatter.EndObject();
    }
    formatter.EndArray();
    AddDrift(formatter, config, coverage);
    return absl::OkStatus();
  }

  ASSIGN_OR_RETURN(const int room_id,
                   abyss::ParseRoomId(*parser.GetString("room")));
  const auto current = config.StyleForRoom(room_id);
  formatter.AddField("room", abyss::FormatRoomId(room_id));
  formatter.AddField("style",
                     current.style != nullptr ? current.style->name : "none");
  formatter.AddField("style_id",
                     current.style != nullptr ? current.style->style_id : 0);
  formatter.AddField("voter", current.voter);
  if (coverage.has_value()) {
    const std::string built = CoverageStyleForRoom(*coverage, room_id);
    formatter.AddField("generated_style", built.empty() ? "none" : built);
    formatter.AddField(
        "generated_matches",
        built == (current.style != nullptr ? current.style->name : ""));
  }

  const auto set = parser.GetString("set");
  if (!set.has_value()) {
    return absl::OkStatus();
  }

  std::string target = *set;
  if (absl::AsciiStrToLower(target) == "none") {
    target.clear();
  }
  const bool voter = parser.HasFlag("voter");
  bool changed = false;
  ASSIGN_OR_RETURN(
      const std::string edited,
      abyss::SetRoomStyleInText(styles_text, room_id, target, voter, &changed));
  (void)edited;

  formatter.BeginObject("set");
  formatter.AddField("style", target.empty() ? "none" : target);
  formatter.AddField("voter", !target.empty() && voter);
  formatter.AddField("changed", changed);
  const bool write = parser.HasFlag("write");
  formatter.AddField("mode", write ? "write" : "dry_run");
  if (write && changed) {
    ASSIGN_OR_RETURN(
        const bool wrote,
        abyss::SetRoomStyleInFile(styles_path, room_id, target, voter));
    formatter.AddField("written", wrote);
  } else {
    formatter.AddField("written", false);
  }
  if (changed) {
    formatter.AddField("regenerate_command", abyss::kRegenerateCommand);
  }
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
