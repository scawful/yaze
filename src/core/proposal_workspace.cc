#include "core/proposal_workspace.h"

#include <chrono>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>

#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "cli/service/ai/subprocess_runner.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "util/platform_paths.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_spawn_point.h"

#if defined(YAZE_WITH_JSON)
#include "nlohmann/json.hpp"
#endif

namespace yaze::core {
namespace fs = std::filesystem;
#if defined(YAZE_WITH_JSON)
namespace {

nlohmann::json ReadJson(const fs::path& path) {
  std::ifstream stream(path);
  if (!stream)
    throw std::runtime_error("Cannot read " + path.string());
  return nlohmann::json::parse(stream);
}

absl::StatusOr<fs::path> ContainedPath(const fs::path& root,
                                       const std::string& value) {
  const fs::path relative(value);
  if (relative.empty() || relative.is_absolute()) {
    return absl::InvalidArgumentError("Proposal path must be relative");
  }
  auto current = root;
  if (fs::is_symlink(current))
    return absl::InvalidArgumentError("Proposal root contains a symlink");
  for (const auto& part : relative) {
    if (part == "..")
      return absl::InvalidArgumentError("Proposal path escapes its packet");
    current /= part;
    if (fs::is_symlink(current))
      return absl::InvalidArgumentError("Proposal path contains a symlink");
  }
  return current;
}

// Compare the committed files through the same decoder and JSON contract as z3ed.
absl::StatusOr<nlohmann::json> CompareSavedTarget(
    const ProposalWorkspace& workspace, bool page_tile16) {
  ASSIGN_OR_RETURN(auto executable, util::PlatformPaths::GetExecutablePath());
  cli::SubprocessOptions process;
  process.executable = util::FindCompanionZ3edPath(executable);
  if (process.executable.empty())
    return absl::NotFoundError("The companion z3ed is missing");
  const bool dungeon = workspace.domain == "dungeon";
  process.args = {
      dungeon ? "dungeon-room-diff" : "overworld-map-diff",
      "--rom=" + workspace.rom_file.string(),
      "--baseline=" + (workspace.root / "baseline.rom").string(),
      absl::StrFormat("--%s=0x%X", dungeon ? "room" : "map", workspace.target),
      "--format=json"};
  if (dungeon) {
    process.args.push_back(absl::StrFormat("--graphics-entrance=0x%X",
                                           workspace.graphics_entrance_slot));
  } else {
    process.args.push_back("--include-children");
    if (page_tile16)
      process.args.push_back("--experimental-page-tile16");
  }
  ASSIGN_OR_RETURN(auto result, cli::RunSubprocess(process));
  if (result.exit_code != 0 || result.output_truncated)
    return absl::FailedPreconditionError("Target comparison failed: " +
                                         result.stderr_output);
  auto report = nlohmann::json::parse(result.stdout_output, nullptr, false);
  if (!report.is_object() || !report.contains(dungeon ? "rooms" : "maps"))
    return absl::DataLossError("z3ed returned an incomplete target comparison");
  if (!dungeon && report.value("mode", "") != "area")
    return absl::FailedPreconditionError(
        "The companion z3ed does not support area comparisons");
  return report;
}

}  // namespace
#endif

absl::Status ValidateProposalProjectBindings(
    const project::YazeProject& project, const ProposalWorkspace& workspace) {
  try {
    const auto root = fs::canonical(workspace.project_file.parent_path());
    const auto check = [&](const std::string& value) -> absl::Status {
      if (value.empty())
        return absl::OkStatus();
      const auto resolved =
          fs::weakly_canonical(project.GetAbsolutePath(value));
      const auto relative = resolved.lexically_relative(root);
      if (relative.empty() || relative.is_absolute())
        return absl::FailedPreconditionError(
            "Proposal binding is outside its draft: " + value);
      for (const auto& part : relative) {
        if (part == "..")
          return absl::FailedPreconditionError(
              "Proposal binding is outside its draft: " + value);
      }
      return absl::OkStatus();
    };
    if (fs::weakly_canonical(project.filepath) != workspace.project_file ||
        fs::weakly_canonical(project.GetAbsolutePath(project.rom_filename)) !=
            workspace.rom_file) {
      return absl::FailedPreconditionError(
          "Descriptor does not bind this proposal's draft ROM");
    }
    for (const auto* value : {&project.rom_backup_folder,
                              &project.code_folder,
                              &project.assets_folder,
                              &project.patches_folder,
                              &project.labels_filename,
                              &project.symbols_filename,
                              &project.cutscene_shots,
                              &project.overworld_graphics_preview,
                              &project.overworld_shape_presets,
                              &project.overworld_flight_paths,
                              &project.sprite_requirements_file,
                              &project.dungeon_tile_patterns,
                              &project.custom_collision_json,
                              &project.custom_objects_folder,
                              &project.hack_manifest_file,
                              &project.sprite_catalog_file,
                              &project.sprite_source_root,
                              &project.terrain_catalog_file,
                              &project.lyra_terrain_file,
                              &project.lyra_build_request_file,
                              &project.native_save_producer_file,
                              &project.native_save_transfer_proof_file,
                              &project.native_save_receipt_file,
                              &project.palette_catalog_file,
                              &project.art_catalog_file,
                              &project.output_folder,
                              &project.build_target,
                              &project.asm_entry_point,
                              &project.git_repository,
                              &project.planning.file,
                              &project.atlas.symbols,
                              &project.atlas.export_folder}) {
      RETURN_IF_ERROR(check(*value));
    }
    if (!project.additional_roms.empty())
      return absl::FailedPreconditionError(
          "Proposal must own exactly one editing ROM");
    for (const auto& path : project.asm_sources)
      RETURN_IF_ERROR(check(path));
    for (const auto& path : project.atlas.annotations)
      RETURN_IF_ERROR(check(path));
    if (!project.graphics_sheets.source_spec.empty()) {
      RETURN_IF_ERROR(
          check((fs::path(project.GetAbsolutePath(project.code_folder)) /
                 project.graphics_sheets.source_spec)
                    .string()));
    }
    for (const auto& asset : project.sprite_assets) {
      RETURN_IF_ERROR(check(asset.zsm_path));
      RETURN_IF_ERROR(check(asset.source_path));
      for (const auto& graphics : asset.graphics_sources)
        RETURN_IF_ERROR(check(graphics.path));
    }
    return absl::OkStatus();
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(error.what());
  }
}

static absl::StatusOr<ProposalWorkspace> ReadProposalWorkspace(
    const fs::path& packet_root, bool* page_tile16) {
#if defined(YAZE_WITH_JSON)
  try {
    ProposalWorkspace result;
    fs::path normalized_root = packet_root;
    std::error_code root_error;
    if (normalized_root.filename() == "proposal.json" &&
        fs::is_regular_file(normalized_root, root_error)) {
      normalized_root = normalized_root.parent_path();
    }
    result.root = fs::canonical(normalized_root);
    const auto packet = ReadJson(result.root / "proposal.json");
    if (packet.at("schema") != "yaze.proposal-workbench.v1")
      return absl::InvalidArgumentError("Unsupported proposal schema");
    result.proposal_id = packet.at("proposal_id").get<std::string>();
    result.domain = packet.at("domain").get<std::string>();
    result.context_note = packet.value("context_note", std::string());
    if (const auto origin = packet.value("original_project", std::string());
        !origin.empty()) {
      result.original_project = fs::path(origin);
    }
    if (!packet.at("target").is_number_integer())
      return absl::InvalidArgumentError("Proposal target must be an integer");
    result.target = packet.at("target").get<int>();
    if ((result.domain != "dungeon" && result.domain != "overworld") ||
        result.target < 0 ||
        (result.domain == "overworld" && result.target >= 192)) {
      return absl::InvalidArgumentError("Invalid proposal domain or target");
    }
    if (result.domain == "dungeon") {
      // The unified slot is authoritative; a regular entrance ID or spawn
      // point may name the same context and must agree with it.
      const auto read_optional =
          [&](const char* key, std::optional<int>* value) -> absl::Status {
        if (!packet.contains(key) || packet.at(key).is_null())
          return absl::OkStatus();
        if (!packet.at(key).is_number_integer())
          return absl::InvalidArgumentError(
              "Graphics entrance must be an integer");
        *value = packet.at(key).get<int>();
        return absl::OkStatus();
      };
      std::optional<int> slot, regular, spawn;
      RETURN_IF_ERROR(read_optional("graphics_entrance_slot", &slot));
      RETURN_IF_ERROR(read_optional("graphics_entrance_id", &regular));
      RETURN_IF_ERROR(read_optional("graphics_spawn_point", &spawn));
      if (!slot && !regular && !spawn)
        return absl::InvalidArgumentError(
            "Graphics entrance must be an integer");
      if (regular && spawn)
        return absl::InvalidArgumentError(
            "Proposal names both a regular entrance and a spawn point");
      if (slot && (*slot < 0 || *slot >= zelda3::kNumDungeonEntranceSlots))
        return absl::InvalidArgumentError("Invalid proposal graphics entrance");
      std::optional<int> named;
      if (regular) {
        ASSIGN_OR_RETURN(const int from_regular,
                         GraphicsSlotFromRegularEntrance(*regular));
        named = from_regular;
      } else if (spawn) {
        ASSIGN_OR_RETURN(const int from_spawn,
                         GraphicsSlotFromSpawnPoint(*spawn));
        named = from_spawn;
      }
      if (slot && named && *slot != *named)
        return absl::InvalidArgumentError(
            "Proposal graphics entrance slot disagrees with its entrance ID");
      result.graphics_entrance_slot = slot ? *slot : *named;
    }
    ASSIGN_OR_RETURN(
        auto draft,
        ContainedPath(result.root,
                      packet.at("draft_project").get<std::string>()));
    result.project_file = draft / "project.yaze";
    ASSIGN_OR_RETURN(result.rom_file,
                     ContainedPath(draft, packet.at("rom").get<std::string>()));
    if (fs::is_symlink(result.project_file) ||
        fs::is_symlink(result.root / "baseline.rom") ||
        fs::is_symlink(result.root / "baseline.json") ||
        !fs::is_regular_file(result.project_file) ||
        !fs::is_regular_file(result.rom_file)) {
      return absl::InvalidArgumentError(
          "Proposal draft project or ROM is missing");
    }
    if (result.domain == "dungeon") {
      Rom rom;
      Rom::LoadOptions options;
      options.load_resource_labels = false;
      RETURN_IF_ERROR(rom.LoadFromFile(result.rom_file.string(), options));
      ASSIGN_OR_RETURN(auto layout,
                       zelda3::ResolveDungeonRoomLayout(rom.vector()));
      if (!layout.contains_room(result.target))
        return absl::InvalidArgumentError(
            "Proposal room is outside the loaded ROM");
    }
    ASSIGN_OR_RETURN(auto baseline_hash, ComputeSourceArtifactFileSha256(
                                             result.root / "baseline.rom"));
    result.baseline_rom_sha256 =
        packet.at("baseline_rom_sha256").get<std::string>();
    ASSIGN_OR_RETURN(auto inventory_hash, ComputeSourceArtifactFileSha256(
                                              result.root / "baseline.json"));
    if (baseline_hash != result.baseline_rom_sha256 ||
        inventory_hash !=
            packet.at("baseline_inventory_sha256").get<std::string>()) {
      return absl::FailedPreconditionError("Proposal baseline changed");
    }
    ASSIGN_OR_RETURN(
        auto source_inventory_hash,
        ComputeSourceArtifactFileSha256(result.root / "baseline-files.json"));
    if (source_inventory_hash !=
        packet.at("baseline_files_inventory_sha256").get<std::string>())
      return absl::FailedPreconditionError(
          "Proposal source baseline inventory changed");
    const auto sources = ReadJson(result.root / "baseline-files.json");
    for (auto it = sources.begin(); it != sources.end(); ++it) {
      ASSIGN_OR_RETURN(auto path,
                       ContainedPath(result.root / "baseline-files", it.key()));
      ASSIGN_OR_RETURN(auto hash, ComputeSourceArtifactFileSha256(path));
      if (hash != it.value().get<std::string>())
        return absl::FailedPreconditionError(
            "Proposal source baseline changed");
    }
    result.unbound_references = packet.at("references").size();
    std::ifstream descriptor(result.project_file);
    std::stringstream contents;
    contents << descriptor.rdbuf();
    if (!descriptor.good() && !descriptor.eof())
      return absl::InvalidArgumentError("Cannot read draft project descriptor");
    project::YazeProject parsed;
    RETURN_IF_ERROR(parsed.LoadDescriptorFromString(
        contents.str(), result.project_file.string()));
    RETURN_IF_ERROR(ValidateProposalProjectBindings(parsed, result));
    if (page_tile16)
      *page_tile16 = parsed.experimental_page_tile16;
    return result;
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(error.what());
  }
#else
  return absl::UnimplementedError("Proposal workspaces require JSON support");
#endif
}

absl::StatusOr<ProposalWorkspace> LoadProposalWorkspace(
    const fs::path& packet_root) {
  return ReadProposalWorkspace(packet_root, nullptr);
}

absl::StatusOr<fs::path> ExportProposalFeedback(
    const ProposalWorkspace& workspace, const std::string& note) {
#if defined(YAZE_WITH_JSON)
  bool page_tile16 = false;
  ASSIGN_OR_RETURN(auto fresh,
                   ReadProposalWorkspace(workspace.root, &page_tile16));
  if (fresh.project_file != workspace.project_file ||
      fresh.rom_file != workspace.rom_file ||
      fresh.proposal_id != workspace.proposal_id ||
      fresh.domain != workspace.domain || fresh.target != workspace.target ||
      fresh.context_note != workspace.context_note ||
      fresh.graphics_entrance_slot != workspace.graphics_entrance_slot ||
      fresh.baseline_rom_sha256 != workspace.baseline_rom_sha256) {
    return absl::FailedPreconditionError(
        "Proposal identity changed; reopen it");
  }
  try {
    const auto baseline = ReadJson(fresh.root / "baseline.json");
    nlohmann::json current = nlohmann::json::object();
    const auto draft = fresh.project_file.parent_path();
    for (const auto& entry : fs::recursive_directory_iterator(draft)) {
      if (entry.is_symlink())
        return absl::FailedPreconditionError("Draft contains a symlink");
      if (!entry.is_regular_file())
        continue;
      ASSIGN_OR_RETURN(auto hash,
                       ComputeSourceArtifactFileSha256(entry.path()));
      current[fs::relative(entry.path(), draft).generic_string()] = hash;
    }
    std::set<std::string> names;
    for (auto it = baseline.begin(); it != baseline.end(); ++it)
      names.insert(it.key());
    for (auto it = current.begin(); it != current.end(); ++it)
      names.insert(it.key());
    auto changed = nlohmann::json::array();
    auto ephemeral_changed = nlohmann::json::array();
    for (const auto& name : names) {
      const auto before = baseline.value(name, nlohmann::json(nullptr));
      const auto after = current.value(name, nlohmann::json(nullptr));
      if (before != after) {
        auto change = nlohmann::json{
            {"path", name}, {"before_sha256", before}, {"after_sha256", after}};
        if (IsEphemeralProposalRuntimeFile(name)) {
          ephemeral_changed.push_back(std::move(change));
        } else {
          changed.push_back(std::move(change));
        }
      }
    }
    ASSIGN_OR_RETURN(auto edited_hash,
                     ComputeSourceArtifactFileSha256(fresh.rom_file));
    nlohmann::json feedback = {
        {"schema", "yaze.proposal-feedback.v1"},
        {"proposal_id", fresh.proposal_id},
        {"domain", fresh.domain},
        {"target", fresh.target},
        {"context_note", fresh.context_note},
        {"graphics_entrance_slot", fresh.graphics_entrance_slot},
        {"baseline_rom_sha256", fresh.baseline_rom_sha256},
        {"edited_rom_sha256", edited_hash},
        {"changed_files", changed},
        {"ephemeral_changed_files", ephemeral_changed},
        {"note", note},
        {"unbound_reference_count", fresh.unbound_references},
        {"adoption", "never automatic"}};
    if (edited_hash == fresh.baseline_rom_sha256) {
      feedback["semantic_diff"] = {{"status", "rom_unchanged"}};
    } else {
      auto diff = CompareSavedTarget(fresh, page_tile16);
      if (diff.ok())
        feedback["semantic_diff"] = {{"status", "compared"}, {"report", *diff}};
      else
        feedback["semantic_diff"] = {
            {"status", "unavailable"},
            {"reason", std::string(diff.status().message())}};
    }
    const auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    const auto path =
        fresh.root / ("feedback-" + std::to_string(stamp) + ".json");
    RETURN_IF_ERROR(project::WriteProjectFileAtomically(
        path.string(), feedback.dump(2) + "\n", false));
    return path;
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(error.what());
  }
#else
  return absl::UnimplementedError("Proposal workspaces require JSON support");
#endif
}

fs::path ProposalNoteDraftPath(const ProposalWorkspace& workspace) {
  return workspace.root / "note-draft.txt";
}

absl::StatusOr<std::string> ReadProposalNoteDraft(
    const ProposalWorkspace& workspace) {
  const auto path = ProposalNoteDraftPath(workspace);
  std::error_code error;
  if (fs::is_symlink(path, error))
    return absl::FailedPreconditionError("Proposal note draft is a symlink");
  if (!fs::exists(path, error))
    return std::string();
  std::ifstream stream(path, std::ios::binary);
  if (!stream)
    return absl::InvalidArgumentError("Cannot read " + path.string());
  std::stringstream contents;
  contents << stream.rdbuf();
  return contents.str();
}

absl::Status WriteProposalNoteDraft(const ProposalWorkspace& workspace,
                                    const std::string& note) {
  if (workspace.root.empty())
    return absl::FailedPreconditionError("No proposal is loaded");
  const auto path = ProposalNoteDraftPath(workspace);
  std::error_code error;
  if (fs::is_symlink(path, error))
    return absl::FailedPreconditionError("Proposal note draft is a symlink");
  if (note.empty()) {
    fs::remove(path, error);
    if (error)
      return absl::InternalError("Cannot remove " + path.string());
    return absl::OkStatus();
  }
  return project::WriteProjectFileAtomically(path.string(), note, true);
}

absl::StatusOr<int> GraphicsSlotFromRegularEntrance(int regular_entrance_id) {
  if (regular_entrance_id < 0 ||
      regular_entrance_id >= zelda3::kMaxRegularDungeonEntrances) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Regular entrance 0x%X is outside 0x00-0x%02X", regular_entrance_id,
        zelda3::kMaxRegularDungeonEntrances - 1));
  }
  return zelda3::kNumDungeonSpawnPoints + regular_entrance_id;
}

absl::StatusOr<int> GraphicsSlotFromSpawnPoint(int spawn_point) {
  if (spawn_point < 0 || spawn_point >= zelda3::kNumDungeonSpawnPoints) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Spawn point %d is outside 0-%d", spawn_point,
                        zelda3::kNumDungeonSpawnPoints - 1));
  }
  return spawn_point;
}

bool IsEphemeralProposalRuntimeFile(std::string_view relative_path) {
  return relative_path == ".rom-editor.lock" ||
         relative_path == ".yaze-message-source-sync.lock" ||
         relative_path == "manifest.json" ||
         relative_path == "project.yaze.native-save.json" ||
         absl::StartsWith(relative_path, "backups/") ||
         absl::EndsWith(relative_path, ".native-save.json");
}

bool IsProposalDraftProject(const std::string& project_path) {
  if (project_path.empty())
    return false;
  std::error_code error;
  const fs::path descriptor(project_path);
  const auto root = descriptor.parent_path().parent_path();
  if (root.empty() || !fs::is_regular_file(root / "proposal.json", error))
    return false;
  const auto workspace = LoadProposalWorkspace(root);
  if (!workspace.ok())
    return false;
  return fs::weakly_canonical(descriptor, error) == workspace->project_file &&
         !error;
}
}  // namespace yaze::core
