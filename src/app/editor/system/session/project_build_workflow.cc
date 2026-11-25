#include "app/editor/system/session/project_build_workflow.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_format.h"

#include "app/editor/system/session/session_coordinator.h"
#include "core/native_save_receipt.h"
#include "core/source_artifact_publisher.h"
#include "util/macro.h"
#include "util/platform_paths.h"

#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
#include <nlohmann/json.hpp>
#endif

namespace yaze::editor {

std::string ProjectBuildResultKey(size_t session_id,
                                  const std::string& descriptor_path) {
  return std::to_string(session_id) + "|" + descriptor_path;
}

absl::StatusOr<std::map<std::string, std::string>>
BuildProjectCommandEnvironment(const project::YazeProject& project,
                               const std::string& editing_source_path,
                               const std::string& project_output_path) {
  if (project.filepath.empty()) {
    return absl::FailedPreconditionError("Save the project before building");
  }
  std::error_code error;
  const auto project_file =
      std::filesystem::absolute(project.filepath, error).lexically_normal();
  if (error) {
    return absl::FailedPreconditionError(
        "Cannot resolve the project build context: " + error.message());
  }
  const auto absolute = [&project_file](const std::string& value) {
    if (value.empty()) {
      return std::string();
    }
    const std::filesystem::path path(value);
    return (path.is_absolute() ? path : project_file.parent_path() / path)
        .lexically_normal()
        .string();
  };
  std::string save_context_path;
#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
  if (!editing_source_path.empty()) {
    ASSIGN_OR_RETURN(
        auto save_context,
        core::GetNativeSaveContext(editing_source_path, project_file.string()));
    save_context_path = save_context.path.string();
  }
#endif
  auto environment = std::map<std::string, std::string>{
      {"YAZE_PROJECT_DIR", project_file.parent_path().string()},
      {"YAZE_PROJECT_FILE", project_file.string()},
      {"YAZE_PROJECT_CODE_FOLDER", absolute(project.code_folder)},
      {"YAZE_PROJECT_ROM", absolute(project.rom_filename)},
      {"YAZE_NATIVE_SAVE_RECEIPT", project_file.string() + ".native-save.json"},
      {"YAZE_NATIVE_SAVE_CONTEXT", save_context_path},
      {"YAZE_LYRA_TERRAIN_FILE", absolute(project.lyra_terrain_file)},
      {"OOS_LYRA_PROJECT",
       project.lyra_terrain_file.empty() ? "" : project_file.string()},
      {"OOS_LYRA_REQUEST", absolute(project.lyra_build_request_file)}};
  if (!project_output_path.empty()) {
    environment["YAZE_PROJECT_OUTPUT"] = project_output_path;
  }
  // A GUI launch has no shell PATH, so give build scripts the z3ed that
  // shipped with this yaze unless the caller already chose one.
  const char* inherited_yaze_z3ed = std::getenv("YAZE_Z3ED_BIN");
  const char* inherited_oos_z3ed = std::getenv("OOS_Z3ED_BIN");
  const bool has_yaze_z3ed =
      inherited_yaze_z3ed != nullptr && *inherited_yaze_z3ed != '\0';
  const bool has_oos_z3ed =
      inherited_oos_z3ed != nullptr && *inherited_oos_z3ed != '\0';
  if (!has_yaze_z3ed || !has_oos_z3ed) {
    std::string companion_z3ed;
    const auto executable = util::PlatformPaths::GetExecutablePath();
    if (executable.ok()) {
      companion_z3ed = FindCompanionZ3edPath(*executable);
    }
    if (!has_yaze_z3ed) {
      if (has_oos_z3ed) {
        environment["YAZE_Z3ED_BIN"] = inherited_oos_z3ed;
      } else if (!companion_z3ed.empty()) {
        environment["YAZE_Z3ED_BIN"] = companion_z3ed;
      }
    }
    if (!has_oos_z3ed) {
      if (has_yaze_z3ed) {
        environment["OOS_Z3ED_BIN"] = inherited_yaze_z3ed;
      } else if (!companion_z3ed.empty()) {
        environment["OOS_Z3ED_BIN"] = std::move(companion_z3ed);
      }
    }
  }
  return environment;
}

const std::vector<EmulatorLauncherPreset>& GetEmulatorLauncherPresets() {
  static const auto* kPresets = new std::vector<EmulatorLauncherPreset>{
      {EmulatorLauncherPresetKind::kBuiltIn, "builtin", "Built-in Emulator", "",
       "Leave empty to reload and run inside the built-in SNES emulator."},
      {EmulatorLauncherPresetKind::kMesenCli, "mesen", "Mesen (CLI)",
       "mesen \"$YAZE_PROJECT_OUTPUT\"",
       "Launch Mesen from PATH with the built output ROM."},
      {EmulatorLauncherPresetKind::kBsnesCli, "bsnes", "bsnes (CLI)",
       "bsnes \"$YAZE_PROJECT_OUTPUT\"",
       "Launch bsnes from PATH with the built output ROM."},
      {EmulatorLauncherPresetKind::kSnes9xCli, "snes9x", "Snes9x (CLI)",
       "snes9x \"$YAZE_PROJECT_OUTPUT\"",
       "Launch Snes9x from PATH with the built output ROM."},
      {EmulatorLauncherPresetKind::kRetroArchLibretro, "retroarch",
       "RetroArch (Libretro)", "retroarch -L <core> \"$YAZE_PROJECT_OUTPUT\"",
       "Launch RetroArch with a libretro core (<core>) and output ROM."},
      {EmulatorLauncherPresetKind::kCustom, "custom", "Custom Command", "",
       "Edit the Run Command freely using portable $YAZE_* env vars."},
  };
  return *kPresets;
}

EmulatorLauncherPresetKind MatchEmulatorLauncherPreset(
    std::string_view run_command) {
  const std::string_view trimmed = absl::StripAsciiWhitespace(run_command);
  if (trimmed.empty()) {
    return EmulatorLauncherPresetKind::kBuiltIn;
  }
  for (const auto& preset : GetEmulatorLauncherPresets()) {
    if (preset.kind == EmulatorLauncherPresetKind::kBuiltIn ||
        preset.kind == EmulatorLauncherPresetKind::kCustom) {
      continue;
    }
    if (trimmed == preset.command_template) {
      return preset.kind;
    }
  }
  return EmulatorLauncherPresetKind::kCustom;
}

std::string ApplyEmulatorLauncherPreset(EmulatorLauncherPresetKind kind,
                                        std::string_view current_run_command) {
  if (kind == EmulatorLauncherPresetKind::kCustom) {
    return std::string(current_run_command);
  }
  for (const auto& preset : GetEmulatorLauncherPresets()) {
    if (preset.kind == kind) {
      return preset.command_template;
    }
  }
  return std::string(current_run_command);
}

absl::StatusOr<std::string> ResolveConfiguredProjectRunCommand(
    const project::YazeProject& project) {
  if (!project.project_opened()) {
    return absl::FailedPreconditionError("No project open");
  }
  if (project.run_script.empty()) {
    return absl::NotFoundError(
        "Project does not define a run launcher command");
  }
  return project.run_script;
}

absl::StatusOr<std::string> ResolveConfiguredProjectBuildCommand(
    const project::YazeProject& project) {
  if (!project.project_opened()) {
    return absl::FailedPreconditionError("No project open");
  }
  if (project.rom_metadata.write_policy == project::RomWritePolicy::kReadOnly) {
    return absl::PermissionDeniedError(
        "Build Project is disabled by the project's read-only policy");
  }

  std::string command = project.build_script;
  if (command.empty() && project.hack_manifest.loaded()) {
    const auto& pipeline = project.hack_manifest.build_pipeline();
    if (!pipeline.dev_rom.empty() && !project.rom_filename.empty() &&
        !SessionCoordinator::PathsReferToSameBackingFile(
            project.GetAbsolutePath(pipeline.dev_rom),
            project.GetAbsolutePath(project.rom_filename))) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Build source mismatch: manifest development ROM %s differs from "
          "project ROM %s.",
          project.GetAbsolutePath(pipeline.dev_rom),
          project.GetAbsolutePath(project.rom_filename)));
    }
    command = pipeline.build_script;
    if (!command.empty() &&
        command.find_first_of(" \t\r\n|&;<>()$`'\"\\") == std::string::npos) {
      const std::filesystem::path script_path(command);
      if (script_path.is_absolute() || script_path.has_parent_path() ||
          script_path.extension() == ".sh") {
        const std::string absolute_script = project.GetAbsolutePath(command);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(absolute_script, ec)) {
          return absl::FailedPreconditionError(absl::StrFormat(
              "Manifest build script is unavailable: %s. Configure a build "
              "script for this project before building.",
              absolute_script));
        }
      }
    }
  }
  if (command.empty()) {
    return absl::NotFoundError("Project does not define a build command");
  }
  return command;
}

absl::StatusOr<std::string> ResolveConfiguredProjectRunTargetPath(
    const project::YazeProject& project,
    const std::string& editing_source_path) {
  if (!project.project_opened()) {
    return absl::FailedPreconditionError("No project open");
  }

  ASSIGN_OR_RETURN(const auto expanded,
                   project.ResolveExpandedBuildRunTarget(editing_source_path));
  if (expanded) {
    return *expanded;
  }

  std::string target;
  if (project.hack_manifest.loaded()) {
    const auto& pipeline = project.hack_manifest.build_pipeline();
    // A manifest whose development ROM is another file describes another
    // checkout (for example a copied project that still carries the original
    // folder's absolute paths). Its patched ROM is not this project's output,
    // so apply the build command's source rule and skip it.
    const bool manifest_describes_other_source =
        !pipeline.dev_rom.empty() && !project.rom_filename.empty() &&
        !SessionCoordinator::PathsReferToSameBackingFile(
            project.GetAbsolutePath(pipeline.dev_rom),
            project.GetAbsolutePath(project.rom_filename));
    if (!manifest_describes_other_source) {
      target = pipeline.patched_rom;
    } else if (project.build_target.empty()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Run target mismatch: manifest development ROM %s differs from "
          "project ROM %s, and the project defines no build target.",
          project.GetAbsolutePath(pipeline.dev_rom),
          project.GetAbsolutePath(project.rom_filename)));
    }
  }
  if (target.empty()) {
    target = project.build_target;
  }
  if (target.empty()) {
    return absl::NotFoundError("Project does not define a run target ROM");
  }
  return project.GetAbsolutePath(target);
}

namespace {

#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
constexpr char kBuildRecordKind[] = "yaze.build_result.v1";
constexpr uint64_t kMaxBuildRecordBytes = 64 * 1024;
#endif

std::string CanonicalPathText(const std::string& path) {
  if (path.empty()) {
    return {};
  }
  std::error_code error;
  const auto canonical =
      std::filesystem::weakly_canonical(std::filesystem::u8path(path), error);
  if (error) {
    return {};
  }
  const auto utf8 = canonical.generic_u8string();
  return std::string(utf8.begin(), utf8.end());
}

}  // namespace

absl::StatusOr<std::filesystem::path> ProjectBuildRecordPath(
    const std::string& descriptor_path) {
  const std::string descriptor = CanonicalPathText(descriptor_path);
  if (descriptor.empty()) {
    return absl::FailedPreconditionError(
        "Cannot resolve the project descriptor for its build record");
  }
  ASSIGN_OR_RETURN(const auto app_data,
                   util::PlatformPaths::GetAppDataDirectory());
  return app_data / "build-results" /
         (core::ComputeSourceArtifactSha256(descriptor) + ".json");
}

absl::Status WriteProjectBuildRecord(const std::string& descriptor_path,
                                     const ProjectBuildRecord& record) {
#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
  ASSIGN_OR_RETURN(const auto path, ProjectBuildRecordPath(descriptor_path));
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) {
    return absl::FailedPreconditionError(
        "Cannot create the build record directory");
  }
  const nlohmann::json json = {
      {"kind", kBuildRecordKind},
      {"descriptor_path", CanonicalPathText(descriptor_path)},
      {"editing_source_path", CanonicalPathText(record.editing_source_path)},
      {"output_path", record.output_path},
      {"output_sha256", record.output_sha256},
      {"output_size", record.output_size},
      {"saved_input",
       {{"fingerprint_sha256", record.saved_input.fingerprint_sha256},
        {"uses_native_receipt", record.saved_input.uses_native_receipt},
        {"native_generation", record.saved_input.native_generation},
        {"native_operation_id", record.saved_input.native_operation_id}}}};
  return project::WriteProjectFileAtomically(path.string(), json.dump(2),
                                             /*replace_existing=*/true);
#else
  return absl::OkStatus();
#endif
}

absl::Status RemoveProjectBuildRecord(const std::string& descriptor_path) {
#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
  ASSIGN_OR_RETURN(const auto path, ProjectBuildRecordPath(descriptor_path));
  std::error_code error;
  std::filesystem::remove(path, error);
  std::error_code status_error;
  if (error || std::filesystem::exists(
                   std::filesystem::symlink_status(path, status_error))) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Cannot remove the previous build record %s; Build was not started",
        path.string()));
  }
#endif
  return absl::OkStatus();
}

std::optional<ProjectBuildRecord> ReadProjectBuildRecord(
    const std::string& descriptor_path,
    const std::string& editing_source_path) {
#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
  const auto path = ProjectBuildRecordPath(descriptor_path);
  if (!path.ok()) {
    return std::nullopt;
  }
  std::error_code error;
  if (!std::filesystem::is_regular_file(
          std::filesystem::symlink_status(*path, error)) ||
      error) {
    return std::nullopt;
  }
  const auto size = std::filesystem::file_size(*path, error);
  if (error || size > kMaxBuildRecordBytes) {
    return std::nullopt;
  }
  std::ifstream input(*path, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(input), {}};
  if (!input.good() && !input.eof()) {
    return std::nullopt;
  }
  const auto json = nlohmann::json::parse(text, nullptr, false);
  try {
    if (!json.is_object() || json.at("kind") != kBuildRecordKind ||
        json.at("descriptor_path") != CanonicalPathText(descriptor_path) ||
        json.at("editing_source_path") !=
            CanonicalPathText(editing_source_path)) {
      return std::nullopt;
    }
    ProjectBuildRecord record;
    record.editing_source_path =
        json.at("editing_source_path").get<std::string>();
    record.output_path = json.at("output_path").get<std::string>();
    record.output_sha256 = json.at("output_sha256").get<std::string>();
    record.output_size = json.at("output_size").get<uint64_t>();
    const auto& saved = json.at("saved_input");
    record.saved_input.fingerprint_sha256 =
        saved.at("fingerprint_sha256").get<std::string>();
    record.saved_input.uses_native_receipt =
        saved.at("uses_native_receipt").get<bool>();
    record.saved_input.native_generation =
        saved.at("native_generation").get<uint64_t>();
    record.saved_input.native_operation_id =
        saved.at("native_operation_id").get<std::string>();
    if (record.output_path.empty() || record.output_sha256.size() != 64 ||
        record.saved_input.fingerprint_sha256.empty()) {
      return std::nullopt;
    }
    return record;
  } catch (const nlohmann::json::exception&) {
    return std::nullopt;
  }
#else
  return std::nullopt;
#endif
}

}  // namespace yaze::editor
