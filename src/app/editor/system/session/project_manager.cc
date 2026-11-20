#include "project_manager.h"

#include <filesystem>
#include <fstream>

#include "absl/strings/str_format.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "core/project.h"
#include "util/macro.h"

namespace yaze {
namespace editor {

ProjectManager::ProjectManager(ToastManager* toast_manager)
    : toast_manager_(toast_manager) {}

absl::Status ProjectManager::CreateNewProject(
    const std::string& template_name) {
  // ROM-first workflow: Creating a project requires a ROM to be loaded
  // The actual project creation happens after ROM selection in the wizard

  if (template_name.empty()) {
    // Create default project - will be configured after ROM load
    current_project_ = project::YazeProject();
    current_project_.name = "New Project";
    current_project_.filepath = GenerateProjectFilename("New Project");

    if (toast_manager_) {
      toast_manager_->Show("New project created - select a ROM to continue",
                           ToastType::kInfo);
    }

    // Mark that we're waiting for ROM selection
    pending_rom_selection_ = true;
    return absl::OkStatus();
  }

  return CreateFromTemplate(template_name, "New Project");
}

absl::Status ProjectManager::OpenProject(const std::string& filename) {
  if (filename.empty()) {
    // TODO: Show file dialog
    return absl::InvalidArgumentError("No filename provided");
  }

  return LoadProjectFromFile(filename);
}

absl::Status ProjectManager::LoadProjectFromFile(const std::string& filename) {
  if (!IsValidProjectFile(filename)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid project file: %s", filename));
  }

  auto status = current_project_.Open(filename);
  if (!status.ok()) {
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("Failed to load project: %s", status.message()),
          ToastType::kError);
    }
    return status;
  }

  if (toast_manager_) {
    toast_manager_->Show(absl::StrFormat("Project loaded: %s",
                                         current_project_.GetDisplayName()),
                         ToastType::kSuccess);
  }

  return absl::OkStatus();
}

absl::Status ProjectManager::SaveProject() {
  if (!HasActiveProject()) {
    return absl::FailedPreconditionError("No active project to save");
  }

  return SaveProjectToFile(current_project_.filepath);
}

absl::Status ProjectManager::SaveProjectAs(const std::string& filename) {
  if (filename.empty()) {
    // TODO: Show save dialog
    return absl::InvalidArgumentError("No filename provided for save as");
  }

  return SaveProjectToFile(filename);
}

absl::Status ProjectManager::SaveProjectToFile(const std::string& filename) {
  auto status = current_project_.SaveAs(filename);
  if (!status.ok()) {
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("Failed to save project: %s", status.message()),
          ToastType::kError);
    }
    return status;
  }

  if (toast_manager_) {
    toast_manager_->Show(absl::StrFormat("Project saved: %s", filename),
                         ToastType::kSuccess);
  }

  return absl::OkStatus();
}

absl::Status ProjectManager::ImportProject(const std::string& project_path) {
  if (project_path.empty()) {
    return absl::InvalidArgumentError("No project path provided");
  }

#ifndef __EMSCRIPTEN__
  if (!std::filesystem::exists(project_path)) {
    return absl::NotFoundError(
        absl::StrFormat("Project path does not exist: %s", project_path));
  }
#endif

  project::YazeProject imported_project;

  // Handle ZScream project imports (.zsproj files)
  if (project_path.ends_with(".zsproj")) {
    RETURN_IF_ERROR(imported_project.ImportZScreamProject(project_path));
    if (toast_manager_) {
      toast_manager_->Show(
          "ZScream project imported successfully. Please configure ROM and "
          "folders.",
          ToastType::kInfo, 5.0f);
    }
  } else {
    // Standard yaze project import
    RETURN_IF_ERROR(imported_project.Open(project_path));
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("Project imported: %s", project_path),
          ToastType::kSuccess);
    }
  }

  current_project_ = std::move(imported_project);
  return absl::OkStatus();
}

absl::Status ProjectManager::ExportProject(const std::string& export_path) {
  if (!HasActiveProject()) {
    return absl::FailedPreconditionError("No active project to export");
  }

  if (export_path.empty()) {
    return absl::InvalidArgumentError("No export path provided");
  }

  // TODO: Implement project export logic
  // This would typically create a package with all project files

  if (toast_manager_) {
    toast_manager_->Show(absl::StrFormat("Project exported: %s", export_path),
                         ToastType::kSuccess);
  }

  return absl::OkStatus();
}

absl::Status ProjectManager::RepairCurrentProject() {
  if (!HasActiveProject()) {
    return absl::FailedPreconditionError("No active project to repair");
  }

  // TODO: Implement project repair logic
  // This would check for missing files, broken references, etc.

  if (toast_manager_) {
    toast_manager_->Show("Project repair completed", ToastType::kSuccess);
  }

  return absl::OkStatus();
}

absl::Status ProjectManager::ValidateProject() {
  if (!HasActiveProject()) {
    return absl::FailedPreconditionError("No active project to validate");
  }

  auto result = current_project_.Validate();
  if (!result.ok()) {
    if (toast_manager_) {
      toast_manager_->Show(
          absl::StrFormat("Project validation failed: %s", result.message()),
          ToastType::kError);
    }
    return result;
  }

  if (toast_manager_) {
    toast_manager_->Show("Project validation passed", ToastType::kSuccess);
  }

  return absl::OkStatus();
}

std::string ProjectManager::GetProjectName() const {
  return current_project_.name;
}

std::string ProjectManager::GetProjectPath() const {
  return current_project_.filepath;
}

std::vector<std::string> ProjectManager::GetAvailableTemplates() const {
  // TODO: Scan templates directory and return available templates
  return {"Empty Project", "Dungeon Editor Project", "Overworld Editor Project",
          "Graphics Editor Project", "Full Editor Project"};
}

absl::Status ProjectManager::CreateFromTemplate(
    const std::string& template_name, const std::string& project_name) {
  if (template_name.empty() || project_name.empty()) {
    return absl::InvalidArgumentError(
        "Template name and project name required");
  }

  // TODO: Implement template-based project creation
  // This would copy template files and customize them

  current_project_ = project::YazeProject();
  current_project_.name = project_name;
  current_project_.filepath = GenerateProjectFilename(project_name);
  const std::string preset_name =
      template_name == "Basic ROM Hack" ? "Vanilla ROM Hack" : template_name;
  const auto zso_templates = GetZsoTemplates();
  if (std::any_of(zso_templates.begin(), zso_templates.end(),
                  [&preset_name](const auto& project_template) {
                    return project_template.name == preset_name;
                  })) {
    RETURN_IF_ERROR(ApplyZsoPreset(preset_name));
  }
  pending_rom_selection_ = true;
  pending_template_name_ = template_name;

  if (toast_manager_) {
    toast_manager_->Show(
        absl::StrFormat("Project created from template: %s", template_name),
        ToastType::kSuccess);
  }

  return absl::OkStatus();
}

std::string ProjectManager::GenerateProjectFilename(
    const std::string& project_name) {
  // Convert project name to valid filename
  std::string filename = project_name;
  std::replace(filename.begin(), filename.end(), ' ', '_');
  std::replace(filename.begin(), filename.end(), '/', '_');
  std::replace(filename.begin(), filename.end(), '\\', '_');

  return absl::StrFormat("%s.yaze", filename);
}

bool ProjectManager::IsValidProjectFile(const std::string& filename) const {
  if (filename.empty()) {
    return false;
  }

  std::string extension = std::filesystem::path(filename).extension().string();

  // Accept .yazeproj by extension on all platforms. On native builds we can
  // additionally verify it is a directory; on WASM we trust the extension.
  if (extension == ".yazeproj") {
#ifndef __EMSCRIPTEN__
    return std::filesystem::is_directory(filename);
#else
    return true;
#endif
  }

#ifndef __EMSCRIPTEN__
  // Accept a file that lives inside a .yazeproj bundle directory.
  const std::string bundle_root =
      project::YazeProject::ResolveBundleRoot(filename);
  if (!bundle_root.empty()) {
    return true;
  }

  if (!std::filesystem::exists(filename)) {
    return false;
  }
#endif

  return extension == ".yaze" || extension == ".zsproj";
}

absl::Status ProjectManager::InitializeProjectStructure(
    const std::string& project_path) {
#ifdef __EMSCRIPTEN__
  // WASM uses virtual storage; nothing to provision eagerly.
  return absl::OkStatus();
#else
  try {
    std::filesystem::create_directories(project_path);
    std::filesystem::create_directories(project_path + "/assets");
    std::filesystem::create_directories(project_path + "/scripts");
    std::filesystem::create_directories(project_path + "/output");
    return absl::OkStatus();
  } catch (const std::exception& e) {
    return absl::InternalError(
        absl::StrFormat("Failed to create project structure: %s", e.what()));
  }
#endif
}

// ============================================================================
// ROM-First Workflow Implementation
// ============================================================================

absl::Status ProjectManager::SetProjectRom(const std::string& rom_path) {
  if (rom_path.empty()) {
    return absl::InvalidArgumentError("ROM path cannot be empty");
  }

#ifndef __EMSCRIPTEN__
  if (!std::filesystem::exists(rom_path)) {
    return absl::NotFoundError(
        absl::StrFormat("ROM file not found: %s", rom_path));
  }
#endif

  current_project_.rom_filename = rom_path;

  if (toast_manager_) {
    toast_manager_->Show(
        absl::StrFormat("ROM set for project: %s",
                        std::filesystem::path(rom_path).filename().string()),
        ToastType::kSuccess);
  }

  return absl::OkStatus();
}

std::string ProjectManager::ResolveProjectCreationPath(
    const std::string& project_name, const std::string& project_path) const {
  return ProjectCreationPathFor(project_name, project_path,
                                current_project_.rom_filename);
}

std::string ProjectManager::ProjectCreationPathFor(
    const std::string& project_name, const std::string& project_path,
    const std::string& rom_filename) {
  if (!project_path.empty()) {
#ifndef __EMSCRIPTEN__
    const std::filesystem::path requested_path(project_path);
    std::error_code directory_error;
    if (requested_path.extension() != ".yazeproj" &&
        std::filesystem::is_directory(requested_path, directory_error)) {
      return (requested_path / GenerateProjectFilename(project_name)).string();
    }
#endif
    return project_path;
  }
  if (!rom_filename.empty()) {
    return (std::filesystem::path(rom_filename).parent_path() /
            GenerateProjectFilename(project_name))
        .string();
  }
  return GenerateProjectFilename(project_name);
}

absl::Status ProjectManager::ValidateProjectCreationTarget(
    const std::string& project_name, const std::string& project_path) const {
  if (project_name.empty()) {
    return absl::InvalidArgumentError("Project name cannot be empty");
  }

  const std::string target_filepath =
      ResolveProjectCreationPath(project_name, project_path);

#ifndef __EMSCRIPTEN__
  std::error_code exists_error;
  const bool target_exists =
      std::filesystem::exists(target_filepath, exists_error);
  if (exists_error) {
    return absl::InternalError(
        absl::StrFormat("Could not inspect project file %s: %s",
                        target_filepath, exists_error.message()));
  }
  if (target_exists) {
    return absl::AlreadyExistsError(
        absl::StrFormat("Project file already exists: %s", target_filepath));
  }
#endif

  return absl::OkStatus();
}

absl::Status ProjectManager::FinalizeProjectCreation(
    const std::string& project_name, const std::string& project_path) {
  RETURN_IF_ERROR(ValidateProjectCreationTarget(project_name, project_path));
  const std::string target_filepath =
      ResolveProjectCreationPath(project_name, project_path);

  current_project_.name = project_name;
  current_project_.filepath = target_filepath;

  std::string project_dir;
#ifndef __EMSCRIPTEN__
  project_dir =
      std::filesystem::path(current_project_.filepath).parent_path().string();
  if (!project_dir.empty()) {
    std::error_code directory_error;
    std::filesystem::create_directories(project_dir, directory_error);
    if (directory_error) {
      return absl::InternalError(
          absl::StrFormat("Could not create project directory %s: %s",
                          project_dir, directory_error.message()));
    }
  }
#endif

  // A project is not complete until its descriptor exists on disk. Save it
  // before provisioning auxiliary directories so a competing creator cannot
  // leave orphaned structure after losing the atomic no-clobber race.
  RETURN_IF_ERROR(current_project_.SaveNew());

  // Initialize project structure if we have a directory.
  if (!project_dir.empty()) {
    auto status = InitializeProjectStructure(project_dir);
    if (!status.ok()) {
      if (toast_manager_) {
        toast_manager_->Show("Could not create project directories",
                             ToastType::kWarning);
      }
    }
  }

  pending_rom_selection_ = false;
  pending_template_name_.clear();

  if (toast_manager_) {
    toast_manager_->Show(absl::StrFormat("Project created: %s", project_name),
                         ToastType::kSuccess);
  }

  return absl::OkStatus();
}

void ProjectManager::CancelPendingProject() {
  if (pending_rom_selection_) {
    pending_rom_selection_ = false;
    pending_template_name_.clear();
    current_project_ = project::YazeProject();

    if (toast_manager_) {
      toast_manager_->Show("Project creation cancelled", ToastType::kInfo);
    }
  }
}

void ProjectManager::RequestRomSelection() {
  if (rom_selection_callback_) {
    rom_selection_callback_();
  }
}

// ============================================================================
// ZSCustomOverworld Presets
// ============================================================================

std::vector<project::ProjectManager::ProjectTemplate>
ProjectManager::GetZsoTemplates() {
  std::vector<project::ProjectManager::ProjectTemplate> templates;

  // Vanilla ROM Hack
  {
    project::ProjectManager::ProjectTemplate t;
    t.name = "Vanilla ROM Hack";
    t.description =
        "Standard ROM editing without custom ASM patches. "
        "Limited to vanilla game features.";
    t.icon = "MD_GAMEPAD";
    t.template_project.feature_flags.overworld.kLoadCustomOverworld = false;
    t.template_project.feature_flags.overworld.kSaveOverworldMaps = true;
    templates.push_back(t);
  }

  // ZSCustomOverworld v2
  {
    project::ProjectManager::ProjectTemplate t;
    t.name = "ZSCustomOverworld v2";
    t.description =
        "Basic overworld expansion with custom BG colors, "
        "main palettes, and parent system.";
    t.icon = "MD_MAP";
    t.template_project.feature_flags.overworld.kLoadCustomOverworld = true;
    t.template_project.feature_flags.overworld.kSaveOverworldMaps = true;
    t.template_project.feature_flags.kSaveAllPalettes = true;
    templates.push_back(t);
  }

  // ZSCustomOverworld v3 (Recommended)
  {
    project::ProjectManager::ProjectTemplate t;
    t.name = "ZSCustomOverworld v3";
    t.description =
        "Full overworld expansion: wide/tall areas, animated GFX, "
        "subscreen overlays, and all custom features.";
    t.icon = "MD_TERRAIN";
    t.template_project.feature_flags.overworld.kLoadCustomOverworld = true;
    t.template_project.feature_flags.overworld.kSaveOverworldMaps = true;
    t.template_project.feature_flags.overworld.kSaveOverworldEntrances = true;
    t.template_project.feature_flags.overworld.kSaveOverworldExits = true;
    t.template_project.feature_flags.overworld.kSaveOverworldItems = true;
    t.template_project.feature_flags.overworld.kSaveOverworldProperties = true;
    t.template_project.feature_flags.kSaveAllPalettes = true;
    t.template_project.feature_flags.kSaveGfxGroups = true;
    t.template_project.feature_flags.kSaveDungeonMaps = true;
    templates.push_back(t);
  }

  // Yaze Expanded (modular expanded ROM profile)
  {
    project::ProjectManager::ProjectTemplate t;
    t.name = "Yaze Expanded";
    t.description =
        "First-class expanded ROM profile: 192 overworld areas ($00-$BF), "
        "expanded graphics sheets, expanded entrances & transports, compiled "
        "wall-kits, and custom dungeon objects/collision (standard 296 rooms).";
    t.icon = "MD_AUTO_AWESOME";
    project::ApplyCapabilityTier(project::ProjectCapabilityTier::kYazeExpanded,
                                 &t.template_project.feature_flags);
    templates.push_back(t);
  }

  // Randomizer Compatible
  {
    project::ProjectManager::ProjectTemplate t;
    t.name = "Randomizer Compatible";
    t.description =
        "Minimal editing preset compatible with ALttP Randomizer. "
        "Avoids changes that break randomizer compatibility.";
    t.icon = "MD_SHUFFLE";
    t.template_project.feature_flags.overworld.kLoadCustomOverworld = false;
    t.template_project.feature_flags.overworld.kSaveOverworldMaps = false;
    templates.push_back(t);
  }

  return templates;
}

absl::Status ProjectManager::ApplyZsoPreset(const std::string& preset_name) {
  auto templates = GetZsoTemplates();

  for (const auto& t : templates) {
    if (t.name == preset_name) {
      // Apply feature flags from template
      current_project_.feature_flags = t.template_project.feature_flags;

      if (toast_manager_) {
        toast_manager_->Show(absl::StrFormat("Applied preset: %s", preset_name),
                             ToastType::kSuccess);
      }

      return absl::OkStatus();
    }
  }

  return absl::NotFoundError(
      absl::StrFormat("Unknown preset: %s", preset_name));
}

}  // namespace editor
}  // namespace yaze
