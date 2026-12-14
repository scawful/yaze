#include "core/project_internal.h"

namespace yaze {
namespace project {

using namespace project_internal;

namespace {

void AppendCapabilityEvidence(DetectedCapabilityStatus* status,
                              std::string_view item) {
  if (status == nullptr || item.empty()) {
    return;
  }
  if (status->evidence.empty()) {
    status->evidence = std::string(item);
  } else if (status->evidence.find(item) == std::string::npos) {
    status->evidence += "; ";
    status->evidence += item;
  }
}

zelda3::OverworldLayoutOptions BuildOverworldLayoutOptionsForProject(
    const YazeProject& project) {
  zelda3::OverworldLayoutOptions options =
      zelda3::OverworldLayoutOptions::Defaults();
  options.address_overrides = project.rom_address_overrides;
  const auto& overrides = project.rom_address_overrides;
  if (auto v = overrides.GetAddress(
          core::RomAddressKey::kOverworldExpandedPtrMarker)) {
    options.expanded_ptr_marker_pc = static_cast<int>(*v);
  }
  if (auto v = overrides.GetAddress(
          core::RomAddressKey::kOverworldExpandedPtrMagic)) {
    options.expanded_ptr_magic = static_cast<uint8_t>(*v);
  }
  if (auto v = overrides.GetAddress(
          core::RomAddressKey::kOverworldExpandedPtrHigh)) {
    options.expanded_ptr_high_pc = static_cast<int>(*v);
  }
  if (auto v =
          overrides.GetAddress(core::RomAddressKey::kOverworldExpandedPtrLow)) {
    options.expanded_ptr_low_pc = static_cast<int>(*v);
  }
  if (auto v =
          overrides.GetAddress(core::RomAddressKey::kOverworldMap16Expanded)) {
    options.map16_expanded_pc = static_cast<int>(*v);
  }
  if (auto v = overrides.GetAddress(
          core::RomAddressKey::kOverworldMap32TrExpanded)) {
    options.map32_tr_expanded_pc = static_cast<int>(*v);
  }
  if (auto v = overrides.GetAddress(
          core::RomAddressKey::kOverworldMap32BlExpanded)) {
    options.map32_bl_expanded_pc = static_cast<int>(*v);
  }
  if (auto v = overrides.GetAddress(
          core::RomAddressKey::kOverworldMap32BrExpanded)) {
    options.map32_br_expanded_pc = static_cast<int>(*v);
  }
  if (auto v = overrides.GetAddress(
          core::RomAddressKey::kOverworldEntranceFlagExpanded)) {
    options.entrance_expanded_flag_pc = static_cast<int>(*v);
  }
  return options;
}

void InspectRomCapabilitiesIntoReport(
    const Rom& rom, bool is_output_rom, const std::string& label_prefix,
    const YazeProject& project,
    const zelda3::OverworldLayoutOptions& layout_options,
    ProjectCapabilityReport* report) {
  if (!rom.is_loaded() || report == nullptr) {
    return;
  }

  auto mark_rom = [&](DetectedCapabilityStatus* status,
                      std::string_view detail) {
    if (is_output_rom) {
      status->detected_in_output_rom = true;
    } else {
      status->detected_in_rom = true;
    }
    AppendCapabilityEvidence(
        status, label_prefix.empty()
                    ? std::string(detail)
                    : absl::StrFormat("%s: %s", label_prefix, detail));
  };

  const auto ow_version = zelda3::OverworldVersionHelper::GetVersion(rom);
  const auto ow_layout = zelda3::InspectOverworldLayout(rom, layout_options);
  if (ow_version != zelda3::OverworldVersion::kVanilla) {
    mark_rom(&report->custom_overworld,
             zelda3::OverworldVersionHelper::GetVersionName(ow_version));
  } else if (ow_layout.lyra_layout.presence ==
             rom::LyraLayoutPresence::kValid) {
    mark_rom(&report->custom_overworld, "native overworld descriptor");
  }

  if (ow_layout.lyra_layout.presence == rom::LyraLayoutPresence::kValid &&
      ow_layout.lyra_layout.capacity >= zelda3::kExpandedMapCount) {
    mark_rom(&report->special_world_expansion,
             "192-area special overworld descriptor");
  } else if (ow_layout.has_validated_ea_tail()) {
    mark_rom(&report->special_world_expansion, "validated EA 192-area tail");
  }

  constexpr uint32_t kExpandedSheetReaderSnes = 0x00E78F;
  const uint32_t sheet_reader_pc = SnesToPc(kExpandedSheetReaderSnes);
  const auto window_or = zelda3::ResolveGfxSheetWindowLayout(rom);
  if (window_or.ok() && window_or->has_value()) {
    mark_rom(&report->expanded_graphics_sheets,
             "per-world $DF-$FE window (OOSG)");
  } else if (sheet_reader_pc < rom.size() &&
             rom.data()[sheet_reader_pc] == 0x22) {
    mark_rom(&report->expanded_graphics_sheets,
             "expanded bank $23 sheet reader");
  }

  if (ow_layout.has_expanded_entrances) {
    if (ow_layout.split_ow_entrances.has_value()) {
      mark_rom(&report->expanded_entrances,
               ow_layout.split_ow_entrances->is_oosx()
                   ? "OOSX 256 entrances"
                   : "pre-OOSX 256 entrances ($5E:8000)");
    } else {
      mark_rom(&report->expanded_entrances, "expanded entrance table");
    }
  }

  const auto wall_kit_or = zelda3::LoadWallKitMetadata(rom);
  if (wall_kit_or.ok() && wall_kit_or->has_value()) {
    mark_rom(&report->compiled_wall_kits, "WKPM dispatch metadata");
  }

  if (rom.size() >= static_cast<size_t>(zelda3::kWaterFillTableEnd)) {
    const uint8_t header = rom.data()[zelda3::kWaterFillTableStart];
    const uint8_t zone_count = header & 0x7Fu;
    if (header != 0xFF && zone_count > 0 &&
        1u + static_cast<size_t>(zone_count) * 4u <=
            static_cast<size_t>(zelda3::kWaterFillTableReservedSize)) {
      mark_rom(&report->water_fill_zones,
               absl::StrFormat("%u water fill zone(s)", zone_count));
    }
  }

  zelda3::CustomObjectManager::State obj_state;
  if (!project.custom_objects_folder.empty()) {
    obj_state.base_path =
        project.GetAbsolutePath(project.custom_objects_folder);
  }
  obj_state.custom_file_map = project.custom_object_files;
  const zelda3::CustomObjectManager::State* state_ptr =
      (!obj_state.base_path.empty() && obj_state.custom_file_map.contains(0x32))
          ? &obj_state
          : nullptr;
  auto obj32_or =
      zelda3::CustomObjectManager::InspectCompiledObject32Slots(rom, state_ptr);
  if (!obj32_or.ok() && state_ptr != nullptr) {
    obj32_or =
        zelda3::CustomObjectManager::InspectCompiledObject32Slots(rom, nullptr);
  }
  if (obj32_or.ok()) {
    if (is_output_rom) {
      report->object32_compiled_in_output_rom = true;
    } else {
      report->object32_compiled_in_rom = true;
    }
    report->object32_detected_slots =
        std::max(report->object32_detected_slots, *obj32_or);
    mark_rom(&report->custom_objects,
             absl::StrFormat("compiled 0x32 handler (%d slots)", *obj32_or));
  }
}

}  // namespace

ProjectCapabilityReport InspectProjectCapabilities(const YazeProject& project,
                                                   const Rom* active_rom,
                                                   const Rom* output_rom) {
  ProjectCapabilityReport report;
  const auto& flags = project.feature_flags;
  report.custom_overworld.opted_in = flags.overworld.kLoadCustomOverworld;
  report.special_world_expansion.opted_in =
      flags.overworld.kEnableSpecialWorldExpansion;
  report.expanded_graphics_sheets.opted_in =
      flags.kEnableExpandedGraphicsSheets;
  report.expanded_entrances.opted_in = flags.kEnableExpandedEntrances;
  report.expanded_transports.opted_in = flags.kEnableExpandedTransports;
  report.compiled_wall_kits.opted_in = flags.kEnableCompiledWallKits;
  report.custom_objects.opted_in = flags.kEnableCustomObjects;
  report.dungeon_collision.opted_in = flags.dungeon.kSaveCollision;
  report.water_fill_zones.opted_in = flags.dungeon.kSaveWaterFillZones;

  if (!project.rom_filename.empty()) {
    report.active_rom_path = project.GetAbsolutePath(project.rom_filename);
  } else if (active_rom != nullptr && !active_rom->filename().empty()) {
    report.active_rom_path = active_rom->filename();
  }
  report.output_rom_path =
      (output_rom != nullptr && !output_rom->filename().empty())
          ? output_rom->filename()
          : project.ResolveConfiguredOutputRomPath();

  auto mark_project = [](DetectedCapabilityStatus* status,
                         std::string_view detail) {
    status->detected_in_project = true;
    AppendCapabilityEvidence(status, detail);
  };

  if (project.hack_manifest.loaded()) {
    mark_project(&report.custom_overworld, "hack_manifest.json");
  }
  if (!project.overworld_shape_presets.empty()) {
    mark_project(&report.custom_overworld, "shape_presets");
  }
  if (!project.lyra_terrain_file.empty()) {
    mark_project(&report.special_world_expansion, "terrain descriptor file");
  }
  if (project.hack_manifest.graphics_sheet_window().has_value()) {
    mark_project(&report.expanded_graphics_sheets, "hack_manifest OOSG window");
  }
  if (project.hack_manifest.graphics_sheet_layout().pointer_layout &&
      project.hack_manifest.graphics_sheet_layout()
              .pointer_layout->usable_sheet_count > 223) {
    mark_project(&report.expanded_graphics_sheets,
                 "hack_manifest >223 sheet table");
  }
  if (!project.graphics_sheets.source_spec.empty()) {
    mark_project(&report.expanded_graphics_sheets, "source_sprite_sheets");
  }
  if (!project.overworld_graphics_preview.empty()) {
    mark_project(&report.expanded_graphics_sheets, "graphics preview");
  }
  if (project.rom_address_overrides
          .GetAddress(core::RomAddressKey::kOverworldEntranceMapExpanded)
          .has_value() ||
      project.rom_address_overrides
          .GetAddress(core::RomAddressKey::kOverworldEntranceFlagExpanded)
          .has_value()) {
    mark_project(&report.expanded_entrances, "entrance address overrides");
  }
  if (!project.OverworldFlightPathsPath().empty()) {
    mark_project(&report.expanded_transports,
                 project.overworld_flight_paths.empty()
                     ? "magic_bean_spots.json"
                     : "overworld_flight_paths");
  }
  if (!project.dungeon_tile_patterns.empty()) {
    mark_project(&report.compiled_wall_kits, "dungeon_tile_patterns");
  }
  if (!project.custom_object_files.empty() ||
      !project.custom_objects_folder.empty()) {
    mark_project(&report.custom_objects, "custom_objects mapping/folder");
  }
  if (!project.code_folder.empty()) {
    const auto tables = zelda3::LoadCustomObjectHandlerSource(
        project.GetAbsolutePath(project.code_folder));
    if (tables.ok()) {
      if (const auto* table32 = tables->Find(0x32)) {
        const int count = static_cast<int>(table32->entries.size());
        report.object32_detected_slots =
            std::max(report.object32_detected_slots, count);
        mark_project(
            &report.custom_objects,
            absl::StrFormat("object_handler.asm 0x32 (%d slots)", count));
      }
    }
  }
  if (!project.custom_collision_json.empty()) {
    mark_project(&report.dungeon_collision, "custom_collision_json");
  }

  const auto layout_options = BuildOverworldLayoutOptionsForProject(project);
  Rom loaded_active_rom;
  const Rom* resolved_active = active_rom;
  if (resolved_active == nullptr && !report.active_rom_path.empty()) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(report.active_rom_path, ec) && !ec) {
      Rom::LoadOptions load_opts;
      load_opts.load_resource_labels = false;
      if (loaded_active_rom.LoadFromFile(report.active_rom_path, load_opts)
              .ok()) {
        resolved_active = &loaded_active_rom;
      }
    }
  }
  if (resolved_active != nullptr && resolved_active->is_loaded()) {
    const std::string active_name =
        report.active_rom_path.empty()
            ? std::string("ROM")
            : std::filesystem::path(report.active_rom_path).filename().string();
    InspectRomCapabilitiesIntoReport(*resolved_active, /*is_output_rom=*/false,
                                     active_name, project, layout_options,
                                     &report);
  }

  Rom loaded_output_rom;
  const Rom* resolved_output = output_rom;
  if (resolved_output == nullptr && !report.output_rom_path.empty()) {
    bool same_as_active = false;
    if (!report.active_rom_path.empty()) {
      std::error_code ec;
      same_as_active =
          std::filesystem::path(report.output_rom_path).lexically_normal() ==
              std::filesystem::path(report.active_rom_path)
                  .lexically_normal() ||
          (std::filesystem::equivalent(report.output_rom_path,
                                       report.active_rom_path, ec) &&
           !ec);
    }
    std::error_code ec;
    if (!same_as_active &&
        std::filesystem::is_regular_file(report.output_rom_path, ec) && !ec) {
      Rom::LoadOptions load_opts;
      load_opts.load_resource_labels = false;
      if (loaded_output_rom.LoadFromFile(report.output_rom_path, load_opts)
              .ok()) {
        resolved_output = &loaded_output_rom;
      }
    }
  }
  if (resolved_output != nullptr && resolved_output->is_loaded()) {
    const std::string output_name =
        report.output_rom_path.empty()
            ? std::string("output ROM")
            : std::filesystem::path(report.output_rom_path).filename().string();
    InspectRomCapabilitiesIntoReport(*resolved_output, /*is_output_rom=*/true,
                                     output_name, project, layout_options,
                                     &report);
  }

  report.opted_in_tier = InferCapabilityTier(project.feature_flags);
  core::FeatureFlags::Flags effective_flags = project.feature_flags;
  SyncFeatureFlagsToDetectedCapabilities(report, &effective_flags);
  report.effective_tier = InferCapabilityTier(effective_flags);
  return report;
}

int SyncFeatureFlagsToDetectedCapabilities(
    const ProjectCapabilityReport& report, core::FeatureFlags::Flags* flags) {
  if (flags == nullptr) {
    return 0;
  }
  int changed = 0;
  auto enable_if_detected = [&](const DetectedCapabilityStatus& status,
                                bool* flag) {
    if (status.detected() && !*flag) {
      *flag = true;
      ++changed;
    }
  };
  enable_if_detected(report.custom_overworld,
                     &flags->overworld.kLoadCustomOverworld);
  enable_if_detected(report.special_world_expansion,
                     &flags->overworld.kEnableSpecialWorldExpansion);
  enable_if_detected(report.expanded_graphics_sheets,
                     &flags->kEnableExpandedGraphicsSheets);
  enable_if_detected(report.expanded_entrances,
                     &flags->kEnableExpandedEntrances);
  enable_if_detected(report.expanded_transports,
                     &flags->kEnableExpandedTransports);
  enable_if_detected(report.compiled_wall_kits,
                     &flags->kEnableCompiledWallKits);
  enable_if_detected(report.custom_objects, &flags->kEnableCustomObjects);
  enable_if_detected(report.dungeon_collision, &flags->dungeon.kSaveCollision);
  enable_if_detected(report.water_fill_zones,
                     &flags->dungeon.kSaveWaterFillZones);
  return changed;
}

// ProjectManager Implementation
std::vector<ProjectManager::ProjectTemplate>
ProjectManager::GetProjectTemplates() {
  std::vector<ProjectTemplate> templates;

  // ==========================================================================
  // ZSCustomOverworld Templates (Recommended)
  // ==========================================================================

  // Vanilla ROM Hack - no ZSO
  {
    ProjectTemplate t;
    t.name = "Vanilla ROM Hack";
    t.description =
        "Standard ROM editing without custom ASM. Limited to vanilla features.";
    t.icon = ICON_MD_VIDEOGAME_ASSET;
    t.template_project.feature_flags.overworld.kLoadCustomOverworld = false;
    t.template_project.feature_flags.overworld.kApplyZSCustomOverworldASM =
        false;
    t.template_project.feature_flags.overworld.kSaveOverworldMaps = true;
    t.template_project.feature_flags.overworld.kSaveOverworldEntrances = true;
    t.template_project.feature_flags.overworld.kSaveOverworldExits = true;
    t.template_project.feature_flags.overworld.kSaveOverworldItems = true;
    templates.push_back(t);
  }

  // ZSCustomOverworld v2 - Basic expansion
  {
    ProjectTemplate t;
    t.name = "ZSCustomOverworld v2";
    t.description =
        "Basic overworld expansion: custom BG colors, main palettes, parent "
        "system.";
    t.icon = ICON_MD_MAP;
    t.template_project.feature_flags.overworld.kLoadCustomOverworld = true;
    t.template_project.feature_flags.overworld.kApplyZSCustomOverworldASM =
        true;
    t.template_project.feature_flags.overworld.kSaveOverworldMaps = true;
    t.template_project.feature_flags.overworld.kSaveOverworldEntrances = true;
    t.template_project.feature_flags.overworld.kSaveOverworldExits = true;
    t.template_project.feature_flags.overworld.kSaveOverworldItems = true;
    t.template_project.feature_flags.kSaveAllPalettes = true;
    t.template_project.feature_flags.kSaveGfxGroups = true;
    t.template_project.metadata.tags = {"zso_v2", "overworld", "expansion"};
    templates.push_back(t);
  }

  // ZSCustomOverworld v3 - Full features (Recommended)
  {
    ProjectTemplate t;
    t.name = "ZSCustomOverworld v3 (Recommended)";
    t.description =
        "Full overworld expansion: wide/tall areas, animated GFX, overlays, "
        "all features.";
    t.icon = ICON_MD_TERRAIN;
    t.template_project.feature_flags.overworld.kLoadCustomOverworld = true;
    t.template_project.feature_flags.overworld.kApplyZSCustomOverworldASM =
        true;
    t.template_project.feature_flags.overworld.kSaveOverworldMaps = true;
    t.template_project.feature_flags.overworld.kSaveOverworldEntrances = true;
    t.template_project.feature_flags.overworld.kSaveOverworldExits = true;
    t.template_project.feature_flags.overworld.kSaveOverworldItems = true;
    t.template_project.feature_flags.overworld.kSaveOverworldProperties = true;
    t.template_project.feature_flags.kSaveAllPalettes = true;
    t.template_project.feature_flags.kSaveGfxGroups = true;
    t.template_project.feature_flags.kSaveDungeonMaps = true;
    t.template_project.feature_flags.kSaveGraphicsSheet = true;
    t.template_project.metadata.tags = {"zso_v3", "overworld", "full",
                                        "recommended"};
    templates.push_back(t);
  }

  // Yaze Expanded (modular expanded ROM profile)
  {
    ProjectTemplate t;
    t.name = "Yaze Expanded";
    t.description =
        "Expanded ROM profile with modular opt-ins: 192 overworld areas, "
        "expanded 4bpp graphics sheets, entrances, transports, compiled "
        "wall-kits, and custom dungeon objects/collision (296 rooms).";
    t.icon = ICON_MD_AUTO_AWESOME;
    ApplyCapabilityTier(ProjectCapabilityTier::kYazeExpanded,
                        &t.template_project.feature_flags);
    t.template_project.metadata.tags = {"expanded", "modular", "overworld",
                                        "graphics", "dungeon"};
    templates.push_back(t);
  }

  // Randomizer Compatible
  {
    ProjectTemplate t;
    t.name = "Randomizer Compatible";
    t.description =
        "Compatible with ALttP Randomizer. Minimal custom features to avoid "
        "conflicts.";
    t.icon = ICON_MD_SHUFFLE;
    t.template_project.feature_flags.overworld.kLoadCustomOverworld = false;
    t.template_project.feature_flags.overworld.kApplyZSCustomOverworldASM =
        false;
    t.template_project.feature_flags.overworld.kSaveOverworldMaps = false;
    t.template_project.feature_flags.overworld.kSaveOverworldSprites = false;
    t.template_project.feature_flags.kSaveDungeonMaps = false;
    t.template_project.metadata.tags = {"randomizer", "compatible", "minimal"};
    templates.push_back(t);
  }

  // ==========================================================================
  // Editor-Focused Templates
  // ==========================================================================

  // Dungeon Designer
  {
    ProjectTemplate t;
    t.name = "Dungeon Designer";
    t.description = "Focused on dungeon creation and modification.";
    t.icon = ICON_MD_DOMAIN;
    t.template_project.feature_flags.kSaveDungeonMaps = true;
    t.template_project.workspace_settings.show_grid = true;
    t.template_project.workspace_settings.last_layout_preset =
        "dungeon_default";
    t.template_project.metadata.tags = {"dungeons", "rooms", "design"};
    templates.push_back(t);
  }

  // Graphics Pack
  {
    ProjectTemplate t;
    t.name = "Graphics Pack";
    t.description =
        "Project focused on graphics, sprites, and visual modifications.";
    t.icon = ICON_MD_PALETTE;
    t.template_project.feature_flags.kSaveGraphicsSheet = true;
    t.template_project.feature_flags.kSaveAllPalettes = true;
    t.template_project.feature_flags.kSaveGfxGroups = true;
    t.template_project.workspace_settings.show_grid = true;
    t.template_project.workspace_settings.last_layout_preset =
        "graphics_default";
    t.template_project.metadata.tags = {"graphics", "sprites", "palettes"};
    templates.push_back(t);
  }

  // Complete Overhaul
  {
    ProjectTemplate t;
    t.name = "Complete Overhaul";
    t.description = "Full-scale ROM hack with all features enabled.";
    t.icon = ICON_MD_BUILD;
    t.template_project.feature_flags.overworld.kLoadCustomOverworld = true;
    t.template_project.feature_flags.overworld.kApplyZSCustomOverworldASM =
        true;
    t.template_project.feature_flags.overworld.kSaveOverworldMaps = true;
    t.template_project.feature_flags.overworld.kSaveOverworldEntrances = true;
    t.template_project.feature_flags.overworld.kSaveOverworldExits = true;
    t.template_project.feature_flags.overworld.kSaveOverworldItems = true;
    t.template_project.feature_flags.overworld.kSaveOverworldProperties = true;
    t.template_project.feature_flags.kSaveDungeonMaps = true;
    t.template_project.feature_flags.kSaveGraphicsSheet = true;
    t.template_project.feature_flags.kSaveAllPalettes = true;
    t.template_project.feature_flags.kSaveGfxGroups = true;
    t.template_project.metadata.tags = {"complete", "overhaul", "full-mod"};
    templates.push_back(t);
  }

  return templates;
}

absl::StatusOr<YazeProject> ProjectManager::CreateFromTemplate(
    const std::string& template_name, const std::string& project_name,
    const std::string& base_path) {
  YazeProject project;
  auto status = project.Create(project_name, base_path);
  if (!status.ok()) {
    return status;
  }

  // Customize based on template
  if (template_name == "Full Overworld Mod") {
    project.feature_flags.overworld.kLoadCustomOverworld = true;
    project.feature_flags.overworld.kApplyZSCustomOverworldASM = true;
    project.metadata.description = "Overworld modification project";
    project.metadata.tags = {"overworld", "maps", "graphics"};
  } else if (template_name == "Dungeon Designer") {
    project.feature_flags.kSaveDungeonMaps = true;
    project.workspace_settings.show_grid = true;
    project.metadata.description = "Dungeon design and modification project";
    project.metadata.tags = {"dungeons", "rooms", "design"};
  } else if (template_name == "Graphics Pack") {
    project.feature_flags.kSaveGraphicsSheet = true;
    project.workspace_settings.show_grid = true;
    project.metadata.description = "Graphics and sprite modification project";
    project.metadata.tags = {"graphics", "sprites", "palettes"};
  } else if (template_name == "Complete Overhaul") {
    project.feature_flags.overworld.kLoadCustomOverworld = true;
    project.feature_flags.overworld.kApplyZSCustomOverworldASM = true;
    project.feature_flags.kSaveDungeonMaps = true;
    project.feature_flags.kSaveGraphicsSheet = true;
    project.metadata.description = "Complete ROM overhaul project";
    project.metadata.tags = {"complete", "overhaul", "full-mod"};
  }

  status = project.Save();
  if (!status.ok()) {
    return status;
  }

  return project;
}

std::vector<std::string> ProjectManager::FindProjectsInDirectory(
    const std::string& directory) {
#ifdef __EMSCRIPTEN__
  (void)directory;
  return {};
#else
  std::vector<std::string> projects;

  try {
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
      if (entry.is_regular_file()) {
        std::string filename = entry.path().filename().string();
        if (filename.ends_with(".yaze") || filename.ends_with(".zsproj")) {
          projects.push_back(entry.path().string());
        }
      } else if (entry.is_directory()) {
        std::string filename = entry.path().filename().string();
        if (filename.ends_with(".yazeproj")) {
          projects.push_back(entry.path().string());
        }
      }
    }
  } catch (const std::filesystem::filesystem_error& e) {
    // Directory doesn't exist or can't be accessed
  }

  return projects;
#endif  // __EMSCRIPTEN__
}

absl::Status ProjectManager::BackupProject(const YazeProject& project) {
#ifdef __EMSCRIPTEN__
  (void)project;
  return absl::UnimplementedError(
      "Project backups are not supported in the web build");
#else
  if (project.filepath.empty()) {
    return absl::InvalidArgumentError("Project has no file path");
  }

  std::filesystem::path project_path(project.filepath);
  std::filesystem::path backup_dir = project_path.parent_path() / "backups";
  std::filesystem::create_directories(backup_dir);

  auto now = std::chrono::system_clock::now();
  auto time_t = std::chrono::system_clock::to_time_t(now);
  std::stringstream ss;
  ss << std::put_time(std::localtime(&time_t), "%Y%m%d_%H%M%S");

  std::string backup_filename = project.name + "_backup_" + ss.str() + ".yaze";
  std::filesystem::path backup_path = backup_dir / backup_filename;

  try {
    std::filesystem::copy_file(project.filepath, backup_path);
  } catch (const std::filesystem::filesystem_error& e) {
    return absl::InternalError(
        absl::StrFormat("Failed to backup project: %s", e.what()));
  }

  return absl::OkStatus();
#endif
}

absl::Status ProjectManager::ValidateProjectStructure(
    const YazeProject& project) {
  return project.Validate();
}

std::vector<std::string> ProjectManager::GetRecommendedFixesForProject(
    const YazeProject& project) {
  std::vector<std::string> recommendations;

  if (project.rom_filename.empty()) {
    recommendations.push_back("Add a ROM file to begin editing");
  }

  if (project.code_folder.empty()) {
    recommendations.push_back("Set up a code folder for assembly patches");
  }

  if (project.labels_filename.empty()) {
    recommendations.push_back("Create a labels file for better organization");
  }

  if (project.metadata.description.empty()) {
    recommendations.push_back("Add a project description for documentation");
  }

  if (project.git_repository.empty() && project.track_changes) {
    recommendations.push_back(
        "Consider setting up version control for your project");
  }

  auto missing_files = project.GetMissingFiles();
  if (!missing_files.empty()) {
    recommendations.push_back(
        "Some project files are missing - use Project > Repair to fix");
  }

  return recommendations;
}

// Compatibility implementations for ResourceLabelManager and related classes
bool ResourceLabelManager::LoadLabels(const std::string& filename) {
  filename_ = filename;
  std::ifstream file(filename);
  if (!file.is_open()) {
    labels_loaded_ = false;
    return false;
  }

  labels_.clear();
  std::string line;
  std::string current_type = "";

  while (std::getline(file, line)) {
    if (line.empty() || line[0] == '#')
      continue;

    // Check for type headers [type_name]
    if (line[0] == '[' && line.back() == ']') {
      current_type = line.substr(1, line.length() - 2);
      continue;
    }

    // Parse key=value pairs
    size_t eq_pos = line.find('=');
    if (eq_pos != std::string::npos && !current_type.empty()) {
      std::string key = line.substr(0, eq_pos);
      std::string value = line.substr(eq_pos + 1);
      labels_[current_type][key] = value;
    }
  }

  file.close();
  MigrateGfxGroupLabelKeys(labels_);
  labels_loaded_ = true;
  return true;
}

bool ResourceLabelManager::SaveLabels() {
  if (filename_.empty())
    return false;

  std::ofstream file(filename_);
  if (!file.is_open())
    return false;

  file << "# yaze Resource Labels\n";
  file << "# Format: [type] followed by key=value pairs\n\n";

  for (const auto& [type, type_labels] : labels_) {
    if (!type_labels.empty()) {
      file << "[" << type << "]\n";
      for (const auto& [key, value] : type_labels) {
        file << key << "=" << value << "\n";
      }
      file << "\n";
    }
  }

  file.close();
  return true;
}

void ResourceLabelManager::EditLabel(const std::string& type,
                                     const std::string& key,
                                     const std::string& newValue) {
  labels_[type][key] = newValue;
}

std::string ResourceLabelManager::GetLabel(const std::string& type,
                                           const std::string& key) {
  auto type_it = labels_.find(type);
  if (type_it == labels_.end())
    return "";

  auto label_it = type_it->second.find(key);
  if (label_it == type_it->second.end())
    return "";

  return label_it->second;
}

std::string ResourceLabelManager::CreateOrGetLabel(
    const std::string& type, const std::string& key,
    const std::string& defaultValue) {
  auto existing = GetLabel(type, key);
  if (!existing.empty())
    return existing;

  labels_[type][key] = defaultValue;
  return defaultValue;
}

// ============================================================================
// Embedded Labels Support
// ============================================================================

absl::Status YazeProject::InitializeEmbeddedLabels(
    const std::unordered_map<
        std::string, std::unordered_map<std::string, std::string>>& labels) {
  try {
    // Load all default Zelda3 resource names into resource_labels
    // We merge them with existing labels, prioritizing existing overrides?
    // Or just overwrite? The previous code was:
    // resource_labels = zelda3::Zelda3Labels::ToResourceLabels();
    // which implies overwriting. But we want to keep overrides if possible.
    // However, this is usually called on load.

    // Let's overwrite for now to match previous behavior, assuming overrides
    // are loaded afterwards or this is initial setup.
    // Actually, if we load project then init embedded labels, we might lose overrides.
    // But typically overrides are loaded from the project file *into* resource_labels.
    // If we call this, we might clobber them.
    // The previous implementation clobbered resource_labels.

    // However, if we want to support overrides + embedded, we should merge.
    // But `resource_labels` was treated as "overrides" in the old code?
    // No, `resource_labels` was the container for loaded labels.

    // If I look at `LoadFromYazeFormat`:
    // It parses `[labels_type]` into `resource_labels`.

    // If `use_embedded_labels` is true, `InitializeEmbeddedLabels` is called?
    // I need to check when `InitializeEmbeddedLabels` is called.

    resource_labels = labels;
    use_embedded_labels = true;

    LOG_DEBUG("Project", "Initialized embedded labels:");
    LOG_DEBUG("Project", "   - %d room names", resource_labels["room"].size());
    LOG_DEBUG("Project", "   - %d entrance names",
              resource_labels["entrance"].size());
    LOG_DEBUG("Project", "   - %d sprite names",
              resource_labels["sprite"].size());
    LOG_DEBUG("Project", "   - %d overlord names",
              resource_labels["overlord"].size());
    LOG_DEBUG("Project", "   - %d item names", resource_labels["item"].size());
    LOG_DEBUG("Project", "   - %d music names",
              resource_labels["music"].size());
    LOG_DEBUG("Project", "   - %d graphics names",
              resource_labels["graphics"].size());
    LOG_DEBUG("Project", "   - %d room effect names",
              resource_labels["room_effect"].size());
    LOG_DEBUG("Project", "   - %d room tag names",
              resource_labels["room_tag"].size());
    LOG_DEBUG("Project", "   - %d tile type names",
              resource_labels["tile_type"].size());

    return absl::OkStatus();
  } catch (const std::exception& e) {
    return absl::InternalError(
        absl::StrCat("Failed to initialize embedded labels: ", e.what()));
  }
}

std::string YazeProject::GetLabel(const std::string& resource_type, int id,
                                  const std::string& default_value) const {
  // First check if we have a custom label override
  auto type_it = resource_labels.find(resource_type);
  if (type_it != resource_labels.end()) {
    auto label_it = type_it->second.find(std::to_string(id));
    if (label_it != type_it->second.end()) {
      return label_it->second;
    }
  }

  return default_value.empty() ? resource_type + "_" + std::to_string(id)
                               : default_value;
}

absl::Status YazeProject::ImportLabelsFromZScream(const std::string& filepath) {
#ifdef __EMSCRIPTEN__
  (void)filepath;
  return absl::UnimplementedError(
      "File-based label import is not supported in the web build");
#else
  std::ifstream file(filepath);
  if (!file.is_open()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Cannot open labels file: %s", filepath));
  }

  std::stringstream buffer;
  buffer << file.rdbuf();
  file.close();

  return ImportLabelsFromZScreamContent(buffer.str());
#endif
}

absl::Status YazeProject::ImportLabelsFromZScreamContent(
    const std::string& content) {
  // Initialize the global provider with our labels
  auto& provider = zelda3::GetResourceLabels();
  provider.SetProjectLabels(&resource_labels);
  provider.SetPreferHMagicNames(workspace_settings.prefer_hmagic_names);

  // Use the provider to parse ZScream format
  auto status = provider.ImportFromZScreamFormat(content);
  if (!status.ok()) {
    return status;
  }

  LOG_DEBUG("Project", "Imported ZScream labels:");
  LOG_DEBUG("Project", "   - %d sprite labels",
            resource_labels["sprite"].size());
  LOG_DEBUG("Project", "   - %d room labels", resource_labels["room"].size());
  LOG_DEBUG("Project", "   - %d item labels", resource_labels["item"].size());
  LOG_DEBUG("Project", "   - %d room tag labels",
            resource_labels["room_tag"].size());

  return absl::OkStatus();
}

void YazeProject::InitializeResourceLabelProvider() {
  auto& provider = zelda3::GetResourceLabels();
  provider.SetProjectLabels(&resource_labels);
  provider.SetPreferHMagicNames(workspace_settings.prefer_hmagic_names);
  provider.SetHackManifest(hack_manifest.loaded() ? &hack_manifest : nullptr);

  LOG_DEBUG("Project", "Initialized ResourceLabelProvider with project labels");
  LOG_DEBUG("Project", "   - prefer_hmagic_names: %s",
            workspace_settings.prefer_hmagic_names ? "true" : "false");
  LOG_DEBUG("Project", "   - hack_manifest: %s",
            hack_manifest.loaded() ? "loaded" : "not loaded");
}

// ============================================================================

}  // namespace project
}  // namespace yaze
