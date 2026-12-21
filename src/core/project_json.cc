#include "absl/strings/ascii.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "core/project_internal.h"

namespace yaze {
namespace project {

using namespace project_internal;

// JSON Format Support (Optional)
// ============================================================================

#ifdef YAZE_ENABLE_JSON_PROJECT_FORMAT

absl::Status YazeProject::LoadFromJsonFormat(const std::string& project_path) {
  rom_metadata.write_policy = RomWritePolicy::kWarn;
  feature_flags.overworld.kSaveOverworldSprites = true;
  feature_flags.overworld.kEnableSpecialWorldExpansion = false;
  experimental_page_tile16 = false;
  feature_flags.kSaveWithChangeQueue = false;
  feature_flags.kEnableObject32PrisonSlots = false;
  feature_flags.kEnableExpandedGraphicsSheets = false;
  feature_flags.kEnableExpandedEntrances = false;
  feature_flags.kEnableExpandedTransports = false;
  feature_flags.kEnableCompiledWallKits = false;
  feature_flags.kEnableCustomObjects = false;
  custom_object_asset_sha256.clear();
  terrain_catalog_file.clear();
  lyra_terrain_file.clear();
  minish_terrain.clear();
  lyra_build_request_file.clear();
  native_save_producer_file.clear();
  native_save_transfer_proof_file.clear();
  native_save_receipt_file.clear();
  palette_catalog_file.clear();
  art_catalog_file.clear();
  graphics_sheets = GraphicsSheetSettings{};
  overworld_shape_presets.clear();
  overworld_scratch.clear();
  file_passthrough = ProjectFilePassthrough{};
  overworld_flight_paths.clear();
  sprite_requirements_file.clear();
  dungeon_tile_patterns.clear();
#ifdef __EMSCRIPTEN__
  return absl::UnimplementedError(
      "JSON project format loading is not supported in the web build");
#endif
  std::ifstream file(project_path);
  if (!file.is_open()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Cannot open JSON project file: %s", project_path));
  }

  try {
    Json j;
    file >> j;

    sprite_catalog_file.clear();
    sprite_source_root.clear();
    sprite_assets.clear();
    run_script.clear();

    // Parse project metadata
    if (j.contains("yaze_project")) {
      auto& proj = j["yaze_project"];

      if (proj.contains("name"))
        name = proj["name"].get<std::string>();
      if (proj.contains("description"))
        metadata.description = proj["description"].get<std::string>();
      if (proj.contains("author"))
        metadata.author = proj["author"].get<std::string>();
      if (proj.contains("version"))
        metadata.version = proj["version"].get<std::string>();
      if (proj.contains("created"))
        metadata.created_date = proj["created"].get<std::string>();
      if (proj.contains("modified"))
        metadata.last_modified = proj["modified"].get<std::string>();
      if (proj.contains("created_by"))
        metadata.created_by = proj["created_by"].get<std::string>();

      // Files
      if (proj.contains("rom_filename"))
        rom_filename = proj["rom_filename"].get<std::string>();
      if (proj.contains("rom_backup_folder"))
        rom_backup_folder = proj["rom_backup_folder"].get<std::string>();
      if (proj.contains("code_folder"))
        code_folder = proj["code_folder"].get<std::string>();
      if (proj.contains("assets_folder"))
        assets_folder = proj["assets_folder"].get<std::string>();
      if (proj.contains("patches_folder"))
        patches_folder = proj["patches_folder"].get<std::string>();
      if (proj.contains("labels_filename"))
        labels_filename = proj["labels_filename"].get<std::string>();
      if (proj.contains("symbols_filename"))
        symbols_filename = proj["symbols_filename"].get<std::string>();
      if (proj.contains("dungeon_tile_patterns"))
        dungeon_tile_patterns =
            proj["dungeon_tile_patterns"].get<std::string>();
      if (proj.contains("overworld_shape_presets"))
        overworld_shape_presets =
            proj["overworld_shape_presets"].get<std::string>();
      if (proj.contains("overworld_reference_books")) {
        const auto books = proj.at("overworld_reference_books")
                               .get<std::vector<std::string>>();
        ProjectFilePassthrough::Section files{"files", true, {}};
        for (const auto& path : books) {
          if (path.empty() ||
              path.find_first_of(",\r\n") != std::string::npos ||
              path.find('\0') != std::string::npos)
            return absl::InvalidArgumentError("Invalid reference book path");
        }
        if (!books.empty()) {
          files.lines.push_back(
              {ProjectFilePassthrough::Line::Kind::kUnknownLine,
               "overworld_reference_books",
               "overworld_reference_books=" + absl::StrJoin(books, ",")});
          file_passthrough.sections.push_back(std::move(files));
        }
      }
      if (proj.contains("overworld_scratch"))
        overworld_scratch = proj["overworld_scratch"].get<std::string>();
      if (proj.contains("overworld_flight_paths"))
        overworld_flight_paths =
            proj["overworld_flight_paths"].get<std::string>();
      if (proj.contains("sprite_requirements_file"))
        sprite_requirements_file =
            proj["sprite_requirements_file"].get<std::string>();
      if (proj.contains("palette_catalog_file"))
        palette_catalog_file = proj["palette_catalog_file"].get<std::string>();
      if (proj.contains("art_catalog_file"))
        art_catalog_file = proj["art_catalog_file"].get<std::string>();
      if (proj.contains("terrain_catalog_file"))
        terrain_catalog_file = proj["terrain_catalog_file"].get<std::string>();
      if (proj.contains("lyra_terrain_file"))
        lyra_terrain_file = proj["lyra_terrain_file"].get<std::string>();
      if (proj.contains("minish_terrain"))
        minish_terrain = proj["minish_terrain"].get<std::string>();
      if (proj.contains("lyra_build_request_file"))
        lyra_build_request_file =
            proj["lyra_build_request_file"].get<std::string>();
      if (proj.contains("native_save_producer_file"))
        native_save_producer_file =
            proj["native_save_producer_file"].get<std::string>();
      if (proj.contains("native_save_transfer_proof_file"))
        native_save_transfer_proof_file =
            proj["native_save_transfer_proof_file"].get<std::string>();
      if (proj.contains("native_save_receipt_file"))
        native_save_receipt_file =
            proj["native_save_receipt_file"].get<std::string>();
      if (proj.contains("hack_manifest_file"))
        hack_manifest_file = proj["hack_manifest_file"].get<std::string>();
      if (proj.contains("sprite_catalog_file"))
        sprite_catalog_file = proj["sprite_catalog_file"].get<std::string>();
      if (proj.contains("sprite_source_root"))
        sprite_source_root = proj["sprite_source_root"].get<std::string>();
      if (proj.contains("sprite_assets")) {
        if (!proj["sprite_assets"].is_array() ||
            proj["sprite_assets"].size() > 4096)
          return absl::InvalidArgumentError("Invalid sprite_assets array");
        for (const auto& value : proj["sprite_assets"]) {
          auto asset = SpriteAssetFromJson(value);
          if (!asset.ok())
            return asset.status();
          for (const auto& prior : sprite_assets)
            if (prior.zsm_path == asset->zsm_path)
              return absl::InvalidArgumentError("Duplicate sprite asset path");
          sprite_assets.push_back(std::move(*asset));
        }
      }

      if (proj.contains("rom") && proj["rom"].is_object()) {
        auto& rom = proj["rom"];
        if (rom.contains("role"))
          rom_metadata.role = ParseRomRole(rom["role"].get<std::string>());
        if (rom.contains("expected_hash"))
          rom_metadata.expected_hash = rom["expected_hash"].get<std::string>();
        if (rom.contains("write_policy"))
          rom_metadata.write_policy =
              ParseRomWritePolicy(rom["write_policy"].get<std::string>());
        if (rom.contains("adopt_hash_on_open") &&
            rom["adopt_hash_on_open"].is_boolean())
          rom_metadata.adopt_hash_on_open =
              rom["adopt_hash_on_open"].get<bool>();
        if (rom.contains("editor_lock_file") &&
            rom["editor_lock_file"].is_string())
          rom_metadata.editor_lock_file =
              rom["editor_lock_file"].get<std::string>();
        if (rom.contains("editor_control") &&
            rom["editor_control"].is_boolean())
          rom_metadata.editor_control = rom["editor_control"].get<bool>();
      }

      // Embedded labels flag
      if (proj.contains("use_embedded_labels")) {
        use_embedded_labels = proj["use_embedded_labels"].get<bool>();
      }

      // Feature flags
      if (proj.contains("feature_flags")) {
        auto& flags = proj["feature_flags"];
        // REMOVED: kLogInstructions (deprecated - DisassemblyViewer always
        // active)
        if (flags.contains("kSaveDungeonMaps"))
          feature_flags.kSaveDungeonMaps =
              flags["kSaveDungeonMaps"].get<bool>();
        if (flags.contains("kSaveWithChangeQueue"))
          feature_flags.kSaveWithChangeQueue =
              flags["kSaveWithChangeQueue"].get<bool>();
        if (flags.contains("kEnableSpecialWorldExpansion"))
          feature_flags.overworld.kEnableSpecialWorldExpansion =
              flags["kEnableSpecialWorldExpansion"].get<bool>();
        if (flags.contains("kExperimentalPageTile16"))
          experimental_page_tile16 =
              flags["kExperimentalPageTile16"].get<bool>();
        if (flags.contains("kSaveOverworldMaps"))
          feature_flags.overworld.kSaveOverworldMaps =
              flags["kSaveOverworldMaps"].get<bool>();
        if (flags.contains("kSaveOverworldEntrances"))
          feature_flags.overworld.kSaveOverworldEntrances =
              flags["kSaveOverworldEntrances"].get<bool>();
        if (flags.contains("kSaveOverworldExits"))
          feature_flags.overworld.kSaveOverworldExits =
              flags["kSaveOverworldExits"].get<bool>();
        if (flags.contains("kSaveOverworldItems"))
          feature_flags.overworld.kSaveOverworldItems =
              flags["kSaveOverworldItems"].get<bool>();
        if (flags.contains("kSaveOverworldSprites"))
          feature_flags.overworld.kSaveOverworldSprites =
              flags["kSaveOverworldSprites"].get<bool>();
        if (flags.contains("kSaveOverworldProperties"))
          feature_flags.overworld.kSaveOverworldProperties =
              flags["kSaveOverworldProperties"].get<bool>();
        if (flags.contains("kSaveDungeonObjects"))
          feature_flags.dungeon.kSaveObjects =
              flags["kSaveDungeonObjects"].get<bool>();
        if (flags.contains("kSaveDungeonSprites"))
          feature_flags.dungeon.kSaveSprites =
              flags["kSaveDungeonSprites"].get<bool>();
        if (flags.contains("kSaveDungeonRoomHeaders"))
          feature_flags.dungeon.kSaveRoomHeaders =
              flags["kSaveDungeonRoomHeaders"].get<bool>();
        if (flags.contains("kSaveDungeonTorches"))
          feature_flags.dungeon.kSaveTorches =
              flags["kSaveDungeonTorches"].get<bool>();
        if (flags.contains("kSaveDungeonPits"))
          feature_flags.dungeon.kSavePits =
              flags["kSaveDungeonPits"].get<bool>();
        if (flags.contains("kSaveDungeonBlocks"))
          feature_flags.dungeon.kSaveBlocks =
              flags["kSaveDungeonBlocks"].get<bool>();
        if (flags.contains("kSaveDungeonCollision"))
          feature_flags.dungeon.kSaveCollision =
              flags["kSaveDungeonCollision"].get<bool>();
        if (flags.contains("kSaveDungeonWaterFillZones"))
          feature_flags.dungeon.kSaveWaterFillZones =
              flags["kSaveDungeonWaterFillZones"].get<bool>();
        if (flags.contains("kSaveDungeonChests"))
          feature_flags.dungeon.kSaveChests =
              flags["kSaveDungeonChests"].get<bool>();
        if (flags.contains("kSaveDungeonPotItems"))
          feature_flags.dungeon.kSavePotItems =
              flags["kSaveDungeonPotItems"].get<bool>();
        if (flags.contains("kSaveDungeonEntrances"))
          feature_flags.dungeon.kSaveEntrances =
              flags["kSaveDungeonEntrances"].get<bool>();
        if (flags.contains("kSaveDungeonPalettes"))
          feature_flags.dungeon.kSavePalettes =
              flags["kSaveDungeonPalettes"].get<bool>();
        if (flags.contains("kSaveGraphicsSheet"))
          feature_flags.kSaveGraphicsSheet =
              flags["kSaveGraphicsSheet"].get<bool>();
        if (flags.contains("kSaveAllPalettes"))
          feature_flags.kSaveAllPalettes =
              flags["kSaveAllPalettes"].get<bool>();
        if (flags.contains("kSaveGfxGroups"))
          feature_flags.kSaveGfxGroups = flags["kSaveGfxGroups"].get<bool>();
        if (flags.contains("kSaveMessages"))
          feature_flags.kSaveMessages = flags["kSaveMessages"].get<bool>();
        if (flags.contains("kEnableCustomObjects"))
          feature_flags.kEnableCustomObjects =
              flags["kEnableCustomObjects"].get<bool>();
        if (flags.contains("kEnableObject32PrisonSlots"))
          feature_flags.kEnableObject32PrisonSlots =
              flags["kEnableObject32PrisonSlots"].get<bool>();
        if (flags.contains("kEnableExpandedGraphicsSheets"))
          feature_flags.kEnableExpandedGraphicsSheets =
              flags["kEnableExpandedGraphicsSheets"].get<bool>();
        if (flags.contains("kEnableExpandedEntrances"))
          feature_flags.kEnableExpandedEntrances =
              flags["kEnableExpandedEntrances"].get<bool>();
        if (flags.contains("kEnableExpandedTransports"))
          feature_flags.kEnableExpandedTransports =
              flags["kEnableExpandedTransports"].get<bool>();
        if (flags.contains("kEnableCompiledWallKits"))
          feature_flags.kEnableCompiledWallKits =
              flags["kEnableCompiledWallKits"].get<bool>();
      }

      // Workspace settings
      if (proj.contains("workspace_settings")) {
        auto& ws = proj["workspace_settings"];
        if (ws.contains("auto_save_enabled"))
          workspace_settings.autosave_enabled =
              ws["auto_save_enabled"].get<bool>();
        if (ws.contains("auto_save_interval"))
          workspace_settings.autosave_interval_secs =
              ws["auto_save_interval"].get<float>();
        if (ws.contains("backup_on_save"))
          workspace_settings.backup_on_save = ws["backup_on_save"].get<bool>();
        if (ws.contains("backup_retention_count"))
          workspace_settings.backup_retention_count =
              ws["backup_retention_count"].get<int>();
        if (ws.contains("backup_keep_daily"))
          workspace_settings.backup_keep_daily =
              ws["backup_keep_daily"].get<bool>();
        if (ws.contains("backup_keep_daily_days"))
          workspace_settings.backup_keep_daily_days =
              ws["backup_keep_daily_days"].get<int>();
      }

      if (proj.contains("rom_addresses") && proj["rom_addresses"].is_object()) {
        rom_address_overrides.addresses.clear();
        for (auto it = proj["rom_addresses"].begin();
             it != proj["rom_addresses"].end(); ++it) {
          if (it.value().is_number_unsigned()) {
            rom_address_overrides.addresses[it.key()] =
                it.value().get<uint32_t>();
          } else if (it.value().is_string()) {
            auto parsed = ParseHexUint32(it.value().get<std::string>());
            if (parsed.has_value()) {
              rom_address_overrides.addresses[it.key()] = *parsed;
            }
          }
        }
      }

      if (proj.contains("custom_objects") &&
          proj["custom_objects"].is_object()) {
        custom_object_files.clear();
        for (auto it = proj["custom_objects"].begin();
             it != proj["custom_objects"].end(); ++it) {
          if (!it.value().is_array())
            continue;
          auto parsed = ParseHexUint32(it.key());
          if (!parsed.has_value()) {
            continue;
          }
          std::vector<std::string> files;
          for (const auto& entry : it.value()) {
            if (entry.is_string()) {
              files.push_back(entry.get<std::string>());
            }
          }
          if (!files.empty()) {
            custom_object_files[static_cast<int>(*parsed)] = std::move(files);
          }
        }
      }

      if (proj.contains("graphics_sheets") &&
          proj["graphics_sheets"].is_object()) {
        const auto& gs = proj["graphics_sheets"];
        if (gs.contains("source_spec") && gs["source_spec"].is_string())
          graphics_sheets.source_spec = gs["source_spec"].get<std::string>();
        if (gs.contains("source_spec_sha1") &&
            gs["source_spec_sha1"].is_string())
          graphics_sheets.source_spec_sha1 =
              gs["source_spec_sha1"].get<std::string>();
        if (gs.contains("custom_gfx_manifest") &&
            gs["custom_gfx_manifest"].is_string())
          graphics_sheets.custom_gfx_manifest =
              gs["custom_gfx_manifest"].get<std::string>();
        if (gs.contains("sheet_associations_file") &&
            gs["sheet_associations_file"].is_string())
          graphics_sheets.sheet_associations_file =
              gs["sheet_associations_file"].get<std::string>();
      }

      // Map already cleared at load start so an absent JSON section cannot
      // inherit identities from a previously opened project instance.
      if (proj.contains("custom_object_asset_sha256") &&
          proj["custom_object_asset_sha256"].is_object()) {
        for (auto it = proj["custom_object_asset_sha256"].begin();
             it != proj["custom_object_asset_sha256"].end(); ++it) {
          if (it.value().is_string()) {
            custom_object_asset_sha256[it.key()] =
                it.value().get<std::string>();
          }
        }
      }

      if (proj.contains("agent_settings") &&
          proj["agent_settings"].is_object()) {
        auto& agent = proj["agent_settings"];
        agent_settings.ai_provider =
            agent.value("ai_provider", agent_settings.ai_provider);
        agent_settings.ai_model =
            agent.value("ai_model", agent_settings.ai_model);
        agent_settings.ollama_host =
            agent.value("ollama_host", agent_settings.ollama_host);
        agent_settings.gemini_api_key =
            agent.value("gemini_api_key", agent_settings.gemini_api_key);
        agent_settings.use_custom_prompt =
            agent.value("use_custom_prompt", agent_settings.use_custom_prompt);
        agent_settings.custom_system_prompt = agent.value(
            "custom_system_prompt", agent_settings.custom_system_prompt);
        agent_settings.show_reasoning =
            agent.value("show_reasoning", agent_settings.show_reasoning);
        agent_settings.verbose = agent.value("verbose", agent_settings.verbose);
        agent_settings.max_tool_iterations = agent.value(
            "max_tool_iterations", agent_settings.max_tool_iterations);
        agent_settings.max_retry_attempts = agent.value(
            "max_retry_attempts", agent_settings.max_retry_attempts);
        agent_settings.temperature =
            agent.value("temperature", agent_settings.temperature);
        agent_settings.top_p = agent.value("top_p", agent_settings.top_p);
        agent_settings.max_output_tokens =
            agent.value("max_output_tokens", agent_settings.max_output_tokens);
        agent_settings.stream_responses =
            agent.value("stream_responses", agent_settings.stream_responses);
        if (agent.contains("favorite_models") &&
            agent["favorite_models"].is_array()) {
          agent_settings.favorite_models.clear();
          for (const auto& model : agent["favorite_models"]) {
            if (model.is_string())
              agent_settings.favorite_models.push_back(
                  model.get<std::string>());
          }
        }
        if (agent.contains("model_chain") && agent["model_chain"].is_array()) {
          agent_settings.model_chain.clear();
          for (const auto& model : agent["model_chain"]) {
            if (model.is_string())
              agent_settings.model_chain.push_back(model.get<std::string>());
          }
        }
        agent_settings.chain_mode =
            agent.value("chain_mode", agent_settings.chain_mode);
        agent_settings.enable_tool_resources = agent.value(
            "enable_tool_resources", agent_settings.enable_tool_resources);
        agent_settings.enable_tool_dungeon = agent.value(
            "enable_tool_dungeon", agent_settings.enable_tool_dungeon);
        agent_settings.enable_tool_overworld = agent.value(
            "enable_tool_overworld", agent_settings.enable_tool_overworld);
        agent_settings.enable_tool_messages = agent.value(
            "enable_tool_messages", agent_settings.enable_tool_messages);
        agent_settings.enable_tool_dialogue = agent.value(
            "enable_tool_dialogue", agent_settings.enable_tool_dialogue);
        agent_settings.enable_tool_gui =
            agent.value("enable_tool_gui", agent_settings.enable_tool_gui);
        agent_settings.enable_tool_music =
            agent.value("enable_tool_music", agent_settings.enable_tool_music);
        agent_settings.enable_tool_sprite = agent.value(
            "enable_tool_sprite", agent_settings.enable_tool_sprite);
        agent_settings.enable_tool_emulator = agent.value(
            "enable_tool_emulator", agent_settings.enable_tool_emulator);
        agent_settings.enable_tool_memory_inspector =
            agent.value("enable_tool_memory_inspector",
                        agent_settings.enable_tool_memory_inspector);
        agent_settings.builder_blueprint_path = agent.value(
            "builder_blueprint_path", agent_settings.builder_blueprint_path);
      }

      if (!graphics_sheets.empty()) {
        auto& gs = proj["graphics_sheets"];
        if (!graphics_sheets.source_spec.empty()) {
          gs["source_spec"] = graphics_sheets.source_spec;
        }
        if (!graphics_sheets.source_spec_sha1.empty()) {
          gs["source_spec_sha1"] = graphics_sheets.source_spec_sha1;
        }
        if (!graphics_sheets.custom_gfx_manifest.empty()) {
          gs["custom_gfx_manifest"] = graphics_sheets.custom_gfx_manifest;
        }
        if (!graphics_sheets.sheet_associations_file.empty()) {
          gs["sheet_associations_file"] =
              graphics_sheets.sheet_associations_file;
        }
      }

      // Build settings
      if (proj.contains("build_script"))
        build_script = proj["build_script"].get<std::string>();
      if (proj.contains("run_script"))
        run_script = proj["run_script"].get<std::string>();
      if (proj.contains("output_folder"))
        output_folder = proj["output_folder"].get<std::string>();
      if (proj.contains("git_repository"))
        git_repository = proj["git_repository"].get<std::string>();
      if (proj.contains("track_changes"))
        track_changes = proj["track_changes"].get<bool>();
    }

    return absl::OkStatus();
  } catch (const Json::exception& e) {
    return absl::InvalidArgumentError(
        absl::StrFormat("JSON parse error: %s", e.what()));
  }
}

absl::Status YazeProject::SaveToJsonFormat() {
#ifdef __EMSCRIPTEN__
  return absl::UnimplementedError(
      "JSON project format saving is not supported in the web build");
#endif
  Json j;
  auto& proj = j["yaze_project"];

  // Metadata
  proj["version"] = metadata.version;
  proj["name"] = name;
  proj["author"] = metadata.author;
  proj["created_by"] = metadata.created_by;
  proj["description"] = metadata.description;
  proj["created"] = metadata.created_date;
  proj["modified"] = metadata.last_modified;

  // Files
  proj["rom_filename"] = rom_filename;
  proj["rom_backup_folder"] = rom_backup_folder;
  proj["code_folder"] = code_folder;
  proj["assets_folder"] = assets_folder;
  proj["patches_folder"] = patches_folder;
  proj["labels_filename"] = labels_filename;
  proj["symbols_filename"] = symbols_filename;
  proj["dungeon_tile_patterns"] =
      GetRelativePath(GetAbsolutePath(dungeon_tile_patterns));
  if (!overworld_shape_presets.empty()) {
    proj["overworld_shape_presets"] =
        GetRelativePath(GetAbsolutePath(overworld_shape_presets));
  }
  for (const auto& section : file_passthrough.sections) {
    if (section.name != "files")
      continue;
    for (const auto& line : section.lines) {
      if (line.key != "overworld_reference_books")
        continue;
      const auto eq = line.text.find('=');
      if (eq == std::string::npos)
        return absl::InvalidArgumentError("Malformed reference book list");
      const auto value = line.text.substr(eq + 1);
      for (auto path : absl::StrSplit(value, ','))
        proj["overworld_reference_books"].push_back(
            std::string(absl::StripAsciiWhitespace(path)));
    }
  }
  if (!overworld_scratch.empty()) {
    proj["overworld_scratch"] =
        GetRelativePath(GetAbsolutePath(overworld_scratch));
  }
  if (!overworld_flight_paths.empty()) {
    proj["overworld_flight_paths"] =
        GetRelativePath(GetAbsolutePath(overworld_flight_paths));
  }
  if (!sprite_requirements_file.empty()) {
    proj["sprite_requirements_file"] =
        GetRelativePath(GetAbsolutePath(sprite_requirements_file));
  }
  proj["palette_catalog_file"] =
      GetRelativePath(GetAbsolutePath(palette_catalog_file));
  if (!art_catalog_file.empty()) {
    proj["art_catalog_file"] =
        GetRelativePath(GetAbsolutePath(art_catalog_file));
  }
  proj["terrain_catalog_file"] =
      GetRelativePath(GetAbsolutePath(terrain_catalog_file));
  proj["lyra_terrain_file"] =
      GetRelativePath(GetAbsolutePath(lyra_terrain_file));
  if (!minish_terrain.empty())
    proj["minish_terrain"] = minish_terrain;
  proj["lyra_build_request_file"] =
      GetRelativePath(GetAbsolutePath(lyra_build_request_file));
  if (!native_save_producer_file.empty()) {
    proj["native_save_producer_file"] =
        GetRelativePath(GetAbsolutePath(native_save_producer_file));
  }
  if (!native_save_transfer_proof_file.empty()) {
    proj["native_save_transfer_proof_file"] =
        GetRelativePath(GetAbsolutePath(native_save_transfer_proof_file));
  }
  if (!native_save_receipt_file.empty()) {
    proj["native_save_receipt_file"] =
        GetRelativePath(GetAbsolutePath(native_save_receipt_file));
  }
  proj["hack_manifest_file"] = hack_manifest_file;
  proj["sprite_catalog_file"] =
      GetRelativePath(GetAbsolutePath(sprite_catalog_file));
  proj["sprite_source_root"] =
      GetRelativePath(GetAbsolutePath(sprite_source_root));
  proj["sprite_assets"] = nlohmann::json::array();
  for (auto asset : sprite_assets) {
    asset.zsm_path = GetRelativePath(GetAbsolutePath(asset.zsm_path));
    for (auto& source : asset.graphics_sources) {
      if (source.kind == "bin") {
        source.path = GetRelativePath(GetAbsolutePath(source.path));
      }
    }
    proj["sprite_assets"].push_back(SpriteAssetToJson(asset));
  }
  proj["output_folder"] = output_folder;

  proj["rom"]["role"] = RomRoleToString(rom_metadata.role);
  proj["rom"]["expected_hash"] = rom_metadata.expected_hash;
  proj["rom"]["write_policy"] =
      RomWritePolicyToString(rom_metadata.write_policy);
  if (rom_metadata.adopt_hash_on_open) {
    proj["rom"]["adopt_hash_on_open"] = true;
  }
  if (!rom_metadata.editor_lock_file.empty()) {
    proj["rom"]["editor_lock_file"] = rom_metadata.editor_lock_file;
  }
  if (rom_metadata.editor_control) {
    proj["rom"]["editor_control"] = true;
  }

  // Embedded labels
  proj["use_embedded_labels"] = use_embedded_labels;

  // Feature flags
  // REMOVED: kLogInstructions (deprecated)
  proj["feature_flags"]["kSaveDungeonMaps"] = feature_flags.kSaveDungeonMaps;
  proj["feature_flags"]["kSaveWithChangeQueue"] =
      feature_flags.kSaveWithChangeQueue;
  proj["feature_flags"]["kEnableSpecialWorldExpansion"] =
      feature_flags.overworld.kEnableSpecialWorldExpansion;
  if (experimental_page_tile16)
    proj["feature_flags"]["kExperimentalPageTile16"] = true;
  proj["feature_flags"]["kSaveOverworldMaps"] =
      feature_flags.overworld.kSaveOverworldMaps;
  proj["feature_flags"]["kSaveOverworldEntrances"] =
      feature_flags.overworld.kSaveOverworldEntrances;
  proj["feature_flags"]["kSaveOverworldExits"] =
      feature_flags.overworld.kSaveOverworldExits;
  proj["feature_flags"]["kSaveOverworldItems"] =
      feature_flags.overworld.kSaveOverworldItems;
  proj["feature_flags"]["kSaveOverworldSprites"] =
      feature_flags.overworld.kSaveOverworldSprites;
  proj["feature_flags"]["kSaveOverworldProperties"] =
      feature_flags.overworld.kSaveOverworldProperties;
  proj["feature_flags"]["kSaveDungeonObjects"] =
      feature_flags.dungeon.kSaveObjects;
  proj["feature_flags"]["kSaveDungeonSprites"] =
      feature_flags.dungeon.kSaveSprites;
  proj["feature_flags"]["kSaveDungeonRoomHeaders"] =
      feature_flags.dungeon.kSaveRoomHeaders;
  proj["feature_flags"]["kSaveDungeonTorches"] =
      feature_flags.dungeon.kSaveTorches;
  proj["feature_flags"]["kSaveDungeonPits"] = feature_flags.dungeon.kSavePits;
  proj["feature_flags"]["kSaveDungeonBlocks"] =
      feature_flags.dungeon.kSaveBlocks;
  proj["feature_flags"]["kSaveDungeonCollision"] =
      feature_flags.dungeon.kSaveCollision;
  proj["feature_flags"]["kSaveDungeonWaterFillZones"] =
      feature_flags.dungeon.kSaveWaterFillZones;
  proj["feature_flags"]["kSaveDungeonChests"] =
      feature_flags.dungeon.kSaveChests;
  proj["feature_flags"]["kSaveDungeonPotItems"] =
      feature_flags.dungeon.kSavePotItems;
  proj["feature_flags"]["kSaveDungeonEntrances"] =
      feature_flags.dungeon.kSaveEntrances;
  proj["feature_flags"]["kSaveDungeonPalettes"] =
      feature_flags.dungeon.kSavePalettes;
  proj["feature_flags"]["kSaveGraphicsSheet"] =
      feature_flags.kSaveGraphicsSheet;
  proj["feature_flags"]["kSaveAllPalettes"] = feature_flags.kSaveAllPalettes;
  proj["feature_flags"]["kSaveGfxGroups"] = feature_flags.kSaveGfxGroups;
  proj["feature_flags"]["kSaveMessages"] = feature_flags.kSaveMessages;
  proj["feature_flags"]["kEnableCustomObjects"] =
      feature_flags.kEnableCustomObjects;
  proj["feature_flags"]["kEnableObject32PrisonSlots"] =
      feature_flags.kEnableObject32PrisonSlots;
  proj["feature_flags"]["kEnableExpandedGraphicsSheets"] =
      feature_flags.kEnableExpandedGraphicsSheets;
  proj["feature_flags"]["kEnableExpandedEntrances"] =
      feature_flags.kEnableExpandedEntrances;
  proj["feature_flags"]["kEnableExpandedTransports"] =
      feature_flags.kEnableExpandedTransports;
  proj["feature_flags"]["kEnableCompiledWallKits"] =
      feature_flags.kEnableCompiledWallKits;

  // Workspace settings
  proj["workspace_settings"]["auto_save_enabled"] =
      workspace_settings.autosave_enabled;
  proj["workspace_settings"]["auto_save_interval"] =
      workspace_settings.autosave_interval_secs;
  proj["workspace_settings"]["backup_on_save"] =
      workspace_settings.backup_on_save;
  proj["workspace_settings"]["backup_retention_count"] =
      workspace_settings.backup_retention_count;
  proj["workspace_settings"]["backup_keep_daily"] =
      workspace_settings.backup_keep_daily;
  proj["workspace_settings"]["backup_keep_daily_days"] =
      workspace_settings.backup_keep_daily_days;

  auto& agent = proj["agent_settings"];
  agent["ai_provider"] = agent_settings.ai_provider;
  agent["ai_model"] = agent_settings.ai_model;
  agent["ollama_host"] = agent_settings.ollama_host;
  agent["gemini_api_key"] = agent_settings.gemini_api_key;
  agent["use_custom_prompt"] = agent_settings.use_custom_prompt;
  agent["custom_system_prompt"] = agent_settings.custom_system_prompt;
  agent["show_reasoning"] = agent_settings.show_reasoning;
  agent["verbose"] = agent_settings.verbose;
  agent["max_tool_iterations"] = agent_settings.max_tool_iterations;
  agent["max_retry_attempts"] = agent_settings.max_retry_attempts;
  agent["temperature"] = agent_settings.temperature;
  agent["top_p"] = agent_settings.top_p;
  agent["max_output_tokens"] = agent_settings.max_output_tokens;
  agent["stream_responses"] = agent_settings.stream_responses;
  agent["favorite_models"] = agent_settings.favorite_models;
  agent["model_chain"] = agent_settings.model_chain;
  agent["chain_mode"] = agent_settings.chain_mode;
  agent["enable_tool_resources"] = agent_settings.enable_tool_resources;
  agent["enable_tool_dungeon"] = agent_settings.enable_tool_dungeon;
  agent["enable_tool_overworld"] = agent_settings.enable_tool_overworld;
  agent["enable_tool_messages"] = agent_settings.enable_tool_messages;
  agent["enable_tool_dialogue"] = agent_settings.enable_tool_dialogue;
  agent["enable_tool_gui"] = agent_settings.enable_tool_gui;
  agent["enable_tool_music"] = agent_settings.enable_tool_music;
  agent["enable_tool_sprite"] = agent_settings.enable_tool_sprite;
  agent["enable_tool_emulator"] = agent_settings.enable_tool_emulator;
  agent["enable_tool_memory_inspector"] =
      agent_settings.enable_tool_memory_inspector;
  agent["builder_blueprint_path"] = agent_settings.builder_blueprint_path;

  if (!rom_address_overrides.addresses.empty()) {
    auto& addrs = proj["rom_addresses"];
    for (const auto& [key, value] : rom_address_overrides.addresses) {
      addrs[key] = value;
    }
  }

  if (!custom_object_files.empty()) {
    auto& objs = proj["custom_objects"];
    for (const auto& [object_id, files] : custom_object_files) {
      objs[absl::StrFormat("0x%X", object_id)] = files;
    }
  }

  if (!custom_object_asset_sha256.empty()) {
    auto& hashes = proj["custom_object_asset_sha256"];
    for (const auto& [filename, digest] : custom_object_asset_sha256) {
      hashes[filename] = digest;
    }
  }

  if (!graphics_sheets.empty()) {
    auto& gs = proj["graphics_sheets"];
    if (!graphics_sheets.source_spec.empty()) {
      gs["source_spec"] = graphics_sheets.source_spec;
    }
    if (!graphics_sheets.source_spec_sha1.empty()) {
      gs["source_spec_sha1"] = graphics_sheets.source_spec_sha1;
    }
    if (!graphics_sheets.custom_gfx_manifest.empty()) {
      gs["custom_gfx_manifest"] = graphics_sheets.custom_gfx_manifest;
    }
    if (!graphics_sheets.sheet_associations_file.empty()) {
      gs["sheet_associations_file"] = graphics_sheets.sheet_associations_file;
    }
  }

  // Build settings
  proj["build_script"] = build_script;
  proj["run_script"] = run_script;
  proj["git_repository"] = git_repository;
  proj["track_changes"] = track_changes;

  // Write to file
  std::ofstream file(filepath);
  if (!file.is_open()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Cannot write JSON project file: %s", filepath));
  }

  file << j.dump(2);  // Pretty print with 2-space indent
  return absl::OkStatus();
}

#endif  // YAZE_ENABLE_JSON_PROJECT_FORMAT

// RecentFilesManager implementation
std::string RecentFilesManager::GetFilePath() const {
  auto config_dir = util::PlatformPaths::GetConfigDirectory();
  if (!config_dir.ok()) {
    return "";  // Or handle error appropriately
  }
  return (*config_dir / kRecentFilesFilename).string();
}

void RecentFilesManager::Save() {
#ifdef __EMSCRIPTEN__
  auto status = platform::WasmStorage::SaveProject(
      kRecentFilesFilename, absl::StrJoin(recent_files_, "\n"));
  if (!status.ok()) {
    LOG_WARN("RecentFilesManager", "Could not persist recent files: %s",
             status.ToString().c_str());
  }
  return;
#endif
  // Ensure config directory exists
  auto config_dir_status = util::PlatformPaths::GetConfigDirectory();
  if (!config_dir_status.ok()) {
    LOG_ERROR("Project", "Failed to get or create config directory: %s",
              config_dir_status.status().ToString().c_str());
    return;
  }

  std::string filepath = GetFilePath();
  std::ofstream file(filepath);
  if (!file.is_open()) {
    LOG_WARN("RecentFilesManager", "Could not save recent files to %s",
             filepath.c_str());
    return;
  }

  for (const auto& file_path : recent_files_) {
    file << file_path << std::endl;
  }
}

void RecentFilesManager::Load() {
#ifdef __EMSCRIPTEN__
  auto storage_or = platform::WasmStorage::LoadProject(kRecentFilesFilename);
  if (!storage_or.ok()) {
    return;
  }
  recent_files_.clear();
  std::istringstream stream(storage_or.value());
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.empty()) {
      recent_files_.push_back(line);
    }
  }
  BumpGeneration();
  return;
#else
  std::string filepath = GetFilePath();
  std::ifstream file(filepath);
  if (!file.is_open()) {
    // File doesn't exist yet, which is fine
    return;
  }

  recent_files_.clear();
  std::string line;
  while (std::getline(file, line)) {
    if (!line.empty()) {
      recent_files_.push_back(line);
    }
  }
  BumpGeneration();
#endif
}

}  // namespace project
}  // namespace yaze
