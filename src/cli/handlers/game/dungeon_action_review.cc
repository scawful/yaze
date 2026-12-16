#include "cli/handlers/game/dungeon_action_review.h"

#include "cli/service/resources/render_artifact.h"

#include <algorithm>
#include <filesystem>
#include <string_view>
#include <vector>
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_action_review.h"
#include "zelda3/game_data.h"

namespace yaze::cli::handlers {
namespace {
using Json = nlohmann::json;
using resources::ArgumentParser;
using zelda3::DungeonActionPlan;
using zelda3::DungeonActionReview;

absl::StatusOr<DungeonActionPlan> ReadPlan(const ArgumentParser& args) {
  DungeonActionPlan plan;
  const auto layer = args.GetString("layer").value_or("upper");
  if (layer != "upper" && layer != "lower")
    return absl::InvalidArgumentError("Choose upper or lower collision layer");
  plan.lower = layer == "lower";
  for (size_t i = 0; i < plan.points.size(); ++i) {
    const char* key = zelda3::kActionKeys[i];
    auto raw = args.GetString(key);
    if (!raw && !args.HasFlag(key))
      continue;
    const std::string coords = raw.value_or("");
    std::vector<std::string> parts = absl::StrSplit(coords, ',');
    auto& point = plan.points[i];
    if (parts.size() != 2 || !absl::SimpleAtoi(parts[0], &point.x) ||
        !absl::SimpleAtoi(parts[1], &point.y) || point.x < 0 || point.y < 0)
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s expects decimal x,y", key));
  }
  RETURN_IF_ERROR(zelda3::ValidateActionPlan(plan));
  return plan;
}

std::string Identity(const Rom& rom) {
  const auto& bytes = rom.vector();
  return core::ComputeSourceArtifactSha256(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

absl::StatusOr<DungeonActionReview> Review(
    Rom& rom, project::YazeProject* project,
    const core::CompiledBuildIdentity* compiled, int room, int entrance,
    const DungeonActionPlan& plan) {
  zelda3::WallJointInspectRequest req;
  req.rom = &rom;
  req.room_id = room;
  req.graphics_entrance_id = entrance;
  zelda3::LoadOptions options;
  options.expand_rom = false;
  zelda3::DungeonTilePatterns patterns;
  if (project) {
    ASSIGN_OR_RETURN(auto layout,
                     compiled
                         ? core::ResolveGfxSheetLayout(rom, *project, *compiled)
                         : core::ResolveGfxSheetLayout(rom, *project));
    if (layout.explicit_layout)
      options.gfx_sheet_layout = std::move(layout);
    if (!project->code_folder.empty())
      req.code_folder = project->GetAbsolutePath(project->code_folder);
    if (!compiled && !project->dungeon_tile_patterns.empty()) {
      ASSIGN_OR_RETURN(patterns,
                       zelda3::LoadDungeonTilePatterns(project->GetAbsolutePath(
                           project->dungeon_tile_patterns)));
      req.legacy_patterns = &patterns;
    }
  }
  req.ignore_legacy_tile_patterns = compiled != nullptr;
  zelda3::GameData data;
  RETURN_IF_ERROR(zelda3::LoadGameData(rom, data, options));
  if (data.main_blockset_ids.empty())
    return absl::FailedPreconditionError("No dungeon blocksets loaded");
  req.game_data = &data;
  return zelda3::InspectDungeonAction(req, plan);
}

Json SampleJson(const zelda3::ActionSample& s) {
  Json cells = Json::array();
  for (const auto& c : s.cells) {
    cells.push_back({{"x", c.x},
                     {"y", c.y},
                     {"bg1", c.bg1},
                     {"bg2", c.bg2},
                     {"bg1_palette", (c.bg1 >> 10) & 7},
                     {"bg2_palette", (c.bg2 >> 10) & 7},
                     {"bg1_priority", (c.bg1 & 0x2000) != 0},
                     {"bg2_priority", (c.bg2 & 0x2000) != 0},
                     {"upper", c.upper},
                     {"lower", c.lower},
                     {"source", c.source},
                     {"object_id", c.object_id},
                     {"sheet", c.source_sheet},
                     {"custom", c.custom},
                     {"unmodeled", c.unmodeled}});
  }
  return {{"stage", zelda3::kActionKeys[static_cast<size_t>(s.stage)]},
          {"x", s.point.x},
          {"y", s.point.y},
          {"cells", std::move(cells)},
          {"owner", s.owner},
          {"object_id", s.writer_id},
          {"writer_index", s.writer_index},
          {"door_type", s.door_type},
          {"door_direction", s.door_direction},
          {"overwritten", s.overwritten},
          {"attribute", s.attribute},
          {"collision_source", s.collision_source},
          {"solid_cells", s.solid_cells},
          {"assessment", s.assessment},
          {"profile", s.profile},
          {"kit_source", s.kit_source},
          {"palette", s.palette}};
}
}  // namespace

DungeonActionReviewCommandHandler::Descriptor
DungeonActionReviewCommandHandler::Describe() const {
  Descriptor d;
  d.summary =
      "Inspect a planned room action against drawn owners and both collision "
      "planes. Static evidence only.";
  d.entries = {
      {"--room", "Room ID", ""},
      {"--graphics-entrance", "Entrance that supplied the blockset", ""},
      {"--layer", "Upper or lower collision plane", ""},
      {"--action", "Intended player action", ""},
      {"--cost", "Expected wrong-try cost", ""},
      {"--baseline", "Previous ROM to compare at the same points", ""},
      {"--baseline-project", "Previous authoring project for --baseline", ""},
      {"--recording", "Unverified local input or frame reference", ""},
      {"--recording-sha256", "Declared ROM SHA256 for this reference", ""}};
  for (size_t i = 0; i < zelda3::kActionKeys.size(); ++i)
    d.entries.push_back({std::string("--") + zelda3::kActionKeys[i],
                         std::string(zelda3::kActionLabels[i]) + " Tile8 x,y",
                         ""});
  return d;
}

absl::Status DungeonActionReviewCommandHandler::ValidateArgs(
    const ArgumentParser& args) {
  RETURN_IF_ERROR(args.RequireArgs({"room", "graphics-entrance"}));
  if (args.HasFlag("write") || args.HasExplicitValue("write"))
    return absl::InvalidArgumentError("Action review is read-only");
  for (const auto* key : {"layer", "baseline", "baseline-project", "recording",
                          "recording-sha256", "action", "cost"}) {
    const auto value = args.GetString(key);
    if ((args.HasFlag(key) || value) &&
        (!value || value->empty() || value->rfind("--", 0) == 0))
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s needs a value", key));
  }
  if (args.GetString("baseline-project") && !args.GetString("baseline"))
    return absl::InvalidArgumentError("--baseline-project requires --baseline");
  const auto sha = args.GetString("recording-sha256");
  if (args.GetString("recording").has_value() != sha.has_value() ||
      (sha && (sha->size() != 64 ||
               !std::all_of(sha->begin(), sha->end(), [](unsigned char c) {
                 return absl::ascii_isxdigit(c);
               }))))
    return absl::InvalidArgumentError(
        "Give --recording and its declared 64-digit ROM --recording-sha256 "
        "together");
  return ReadPlan(args).status();
}

absl::Status DungeonActionReviewCommandHandler::Execute(
    Rom* rom, const ArgumentParser& args, resources::OutputFormatter& f) {
  return ExecuteWithContext(rom, args, f, {});
}

absl::Status DungeonActionReviewCommandHandler::ExecuteWithContext(
    Rom* rom, const ArgumentParser& args, resources::OutputFormatter& f,
    const resources::CommandInvocationContext& context) {
  RETURN_IF_ERROR(ValidateArgs(args));
  ASSIGN_OR_RETURN(auto plan, ReadPlan(args));
  ASSIGN_OR_RETURN(int room, args.GetInt("room"));
  ASSIGN_OR_RETURN(int entrance, args.GetInt("graphics-entrance"));
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError(
        "Load a ROM before reviewing an action");
  const auto hash = Identity(*rom);
  ASSIGN_OR_RETURN(auto current, Review(*rom, project_, context.compiled_build,
                                        room, entrance, plan));
  std::optional<DungeonActionReview> previous;
  std::string previous_hash;
  std::optional<std::string> baseline_project;
  if (const auto path = args.GetString("baseline")) {
    resources::CommandContext::Config config;
    config.rom_path = *path;
    config.project_context_path = args.GetString("baseline-project");
    if (project_ && !config.project_context_path)
      config.project_context_path = project_->filepath;
    baseline_project = config.project_context_path;
    resources::CommandContext before(config);
    ASSIGN_OR_RETURN(auto* base, before.GetRom());
    previous_hash = Identity(*base);
    ASSIGN_OR_RETURN(previous, Review(*base, before.GetProjectContext(),
                                      nullptr, room, entrance, plan));
  }

  f.AddField("schema", "dungeon-action-review.v1");
  f.AddField("rom_sha256", hash);
  if (context.compiled_build) {
    f.BeginObject("compiled_build");
    resources::AddVerifiedBuildFields(f, *context.compiled_build);
    f.EndObject();
  }
  if (project_)
    f.AddField("project", project_->filepath);
  if (baseline_project)
    f.AddField("baseline_project", *baseline_project);
  f.AddField("room", room);
  f.AddField("graphics_entrance", entrance);
  f.AddField("layer", plan.lower ? "lower" : "upper");
  f.AddField("action", args.GetString("action").value_or("unspecified"));
  f.AddField("planned_wrong_try_cost",
             args.GetString("cost").value_or("unspecified"));
  f.AddField("evidence", "static_samples");
  f.AddField("gameplay_verified", false);
  f.AddField("scope",
             "Tile8 x,y anchors, 2x2 down/right. Sampled words, writers and "
             "attributes only. No pixel or traversal verification.");
  if (previous)
    f.AddField("baseline_sha256", previous_hash);
  if (const auto ref = args.GetString("recording")) {
    const auto declared =
        absl::AsciiStrToLower(*args.GetString("recording-sha256"));
    std::error_code ec;
    const bool present = std::filesystem::is_regular_file(*ref, ec) &&
                         std::filesystem::file_size(*ref, ec) > 0 && !ec;
    f.AddField("recording", *ref);
    f.AddField("declared_rom_sha256", declared);
    f.AddField("recording_status", !present ? "missing_or_empty"
                                   : declared != hash
                                       ? "rom_mismatch"
                                       : "declared_match_unverified");
  } else {
    f.AddField("recording_status", "none");
  }
  Json stages = Json::array();
  for (const auto& sample : current.samples) {
    Json entry = SampleJson(sample);
    if (previous) {
      std::vector<std::string> differences;
      const auto comparison = zelda3::CompareActionSample(
          *previous, current, sample.stage, &differences);
      entry["comparison"] = zelda3::ActionComparisonName(comparison);
      if (comparison != zelda3::ActionComparison::Unpaired)
        entry["differences"] = differences;
      for (const auto& old : previous->samples)
        if (old.stage == sample.stage)
          entry["before"] = SampleJson(old);
    }
    if (!f.IsJson()) {
      f.AddField(zelda3::kActionKeys[static_cast<size_t>(sample.stage)],
                 absl::StrFormat("(%d,%d) %s | %s | %s | %s", sample.point.x,
                                 sample.point.y, sample.owner, sample.attribute,
                                 sample.assessment,
                                 entry.value("comparison", "no baseline")));
    }
    stages.push_back(std::move(entry));
  }
  f.AddRawJsonField("stages", stages.dump());
  return absl::OkStatus();
}
}  // namespace yaze::cli::handlers
