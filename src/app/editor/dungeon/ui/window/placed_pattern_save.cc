#include <fstream>
#include <random>
#include "app/editor/dungeon/ui/window/dungeon_wall_kit_studio_panel.h"
#include "util/macro.h"
#include "util/platform_paths.h"

namespace yaze::editor {
namespace fs = std::filesystem;
namespace {
absl::StatusOr<std::vector<core::SourceArtifactUpdate>> PrepareWallSource(
    const fs::path& code, const nlohmann::json& request) {
  ASSIGN_OR_RETURN(auto script, util::PlatformPaths::FindAsset(
                                    "scripts/prepare_room_wall_pattern.py"));
  ASSIGN_OR_RETURN(auto temp, util::PlatformPaths::GetTempDirectory());
  auto dir = temp / ("yaze-pattern-" + std::to_string(std::random_device{}()));
  std::error_code ec;
  if (!fs::create_directory(dir, ec))
    return absl::InternalError("Cannot create pattern staging directory");
  struct Cleanup {
    fs::path dir;
    ~Cleanup() {
      std::error_code ignored;
      fs::remove_all(dir, ignored);
    }
  } cleanup{dir};
  auto input = dir / "request.json", output = dir / "result.json";
  {
    std::ofstream f(input);
    if (!(f << request.dump()))
      return absl::DataLossError("Could not stage pattern request");
  }
  BackgroundCommandTask task;
#ifdef _WIN32
  constexpr auto command = "python \"%YAZE_PATTERN_TOOL%\"";
#else
  constexpr auto command = "python3 \"$YAZE_PATTERN_TOOL\"";
#endif
  RETURN_IF_ERROR(task.Start(command, code.string(),
                             {{"YAZE_PATTERN_TOOL", script.string()},
                              {"YAZE_PATTERN_REQUEST", input.string()},
                              {"YAZE_PATTERN_RESULT", output.string()},
                              {"PYTHONDONTWRITEBYTECODE", "1"}}));
  RETURN_IF_ERROR(task.Wait());
  const auto result = task.GetSnapshot();
  if (result.exit_code != 0)
    return absl::FailedPreconditionError(result.output_tail);
  std::vector<core::SourceArtifactUpdate> updates;
  try {
    std::ifstream stream(output);
    auto plan = nlohmann::json::parse(stream);
    for (const auto& change : plan) {
      fs::path path =
          fs::weakly_canonical(code / change.at("path").get<std::string>());
      auto rel = path.lexically_relative(fs::canonical(code) / "Dungeons/Data");
      if (rel.empty() || *rel.begin() == "..")
        return absl::InvalidArgumentError(
            "Invalid generated pattern destination");
      std::optional<std::string> before;
      if (!change.at("before").is_null())
        before = change.at("before").get<std::string>();
      updates.push_back(
          {path, std::move(before), change.at("after").get<std::string>()});
    }
  } catch (const std::exception& e) {
    return absl::DataLossError(e.what());
  }
  return updates;
}
}  // namespace

absl::StatusOr<std::vector<core::SourceArtifactUpdate>>
DungeonWallKitStudioPanel::FrameChanges() const {
  if (!HasFrameChanges())
    return std::vector<core::SourceArtifactUpdate>{};
  auto& p = *placed_;
  if (!project_ || project_->filepath != p.project_file ||
      project_->GetAbsolutePath(project_->code_folder) != p.project_code_folder)
    return absl::FailedPreconditionError(
        "The selected pattern belongs to a different project source");
  if (p.expanded)
    return p.expanded->Changes();
  if (p.frame)
    return p.frame->Changes();
  if (p.wall) {
    std::vector<uint16_t> after;
    for (const auto& cell : p.grid().cells)
      after.push_back(cell.word);
    return PrepareWallSource(bound_code_folder_, {{"room", p.room_id},
                                                  {"profile", p.profile_name},
                                                  {"class", p.object_id},
                                                  {"before", p.original},
                                                  {"after", after},
                                                  {"local", p.room_copy}});
  }
  if (!p.native_source)
    return absl::FailedPreconditionError("No writable native pattern source");
  std::map<uint32_t, uint16_t> replacements;
  for (size_t i = 0; i < p.original.size(); ++i)
    if (p.original[i] != p.tiles.cells[i].word)
      replacements[p.tiles.cells[i].pc_address] = p.tiles.cells[i].word;
  ASSIGN_OR_RETURN(auto after, zelda3::PrepareStagedDungeonTilePatterns(
                                   *p.native_source, replacements));
  std::vector<core::SourceArtifactUpdate> updates{
      {p.native_source->source_path, p.native_source->source_text, after}};
  if (!p.native_build_source.empty())
    updates.push_back(
        {p.native_build_source, p.native_source->source_text, after});
  return updates;
}
}  // namespace yaze::editor
