#include "cli/handlers/game/dungeon_expanded_commands.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "cli/service/resources/command_context.h"
#include "cli/util/hex_util.h"
#include "core/hack_manifest.h"
#include "core/project.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/door_types.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace fs = std::filesystem;

namespace {

const char* OpenConditionName(zelda3::ExpandedDoorOpenConditionKind kind) {
  switch (kind) {
    case zelda3::ExpandedDoorOpenConditionKind::kVanilla:
      return "vanilla";
    case zelda3::ExpandedDoorOpenConditionKind::kSramBitSet:
      return "sram_bit_set";
    case zelda3::ExpandedDoorOpenConditionKind::kSramByteGte:
      return "sram_byte_gte";
    case zelda3::ExpandedDoorOpenConditionKind::kCallbackTable:
      return "callback_table";
  }
  return "unknown";
}

bool ParseIntegerOrHex(std::string_view text, int* out) {
  const std::string trimmed(absl::StripAsciiWhitespace(text));
  if (trimmed.empty()) {
    return false;
  }
  return util::ParseHexString(trimmed, out);
}

// Directory candidates for resolving the manifest's repo-relative
// catalog_path: the manifest's directory and its two parents.
std::string InferProjectRoot(const std::string& manifest_path,
                             const core::HackManifest* manifest,
                             const std::optional<std::string>& explicit_root) {
  if (explicit_root.has_value()) {
    return *explicit_root;
  }
  if (manifest_path.empty() || manifest == nullptr) {
    return "";
  }
  std::vector<std::string> catalogs;
  if (manifest->expanded_objects().has_value()) {
    catalogs.push_back(manifest->expanded_objects()->catalog_path);
  }
  if (manifest->expanded_doors().has_value()) {
    catalogs.push_back(manifest->expanded_doors()->catalog_path);
  }
  fs::path dir = fs::path(manifest_path).parent_path();
  for (int depth = 0; depth < 3 && !dir.empty(); ++depth) {
    const bool all_exist =
        !catalogs.empty() && std::all_of(catalogs.begin(), catalogs.end(),
                                         [&](const std::string& rel) {
                                           std::error_code ec;
                                           return fs::exists(dir / rel, ec);
                                         });
    if (all_exist) {
      return dir.string();
    }
    dir = dir.parent_path();
  }
  return "";
}

}  // namespace

const char* ExpandedDrawKindName(zelda3::ExpandedObjectDrawKind kind) {
  switch (kind) {
    case zelda3::ExpandedObjectDrawKind::kNull:
      return "null";
    case zelda3::ExpandedObjectDrawKind::kBytecodeTilemap:
      return "bytecode_tilemap";
    case zelda3::ExpandedObjectDrawKind::kOrientedVariants:
      return "oriented_variants";
    case zelda3::ExpandedObjectDrawKind::kParametricRoutine:
      return "parametric_routine";
  }
  return "unknown";
}

const char* ExpandedCollisionKindName(
    zelda3::ExpandedObjectCollisionKind kind) {
  switch (kind) {
    case zelda3::ExpandedObjectCollisionKind::kNone:
      return "none";
    case zelda3::ExpandedObjectCollisionKind::kUniformRect:
      return "uniform_rect";
    case zelda3::ExpandedObjectCollisionKind::kParamTableRect:
      return "param_table_rect";
    case zelda3::ExpandedObjectCollisionKind::kAutoCartStop:
      return "auto_cart_stop";
    case zelda3::ExpandedObjectCollisionKind::kCustomCallback:
      return "custom_callback";
    case zelda3::ExpandedObjectCollisionKind::kPatternGrid:
      return "pattern_grid";
  }
  return "unknown";
}

absl::StatusOr<ExpandedCliCatalog> LoadExpandedCliCatalog(
    const Rom& rom, const resources::ArgumentParser& parser,
    const core::HackManifest* manifest, const std::string& manifest_path) {
  ExpandedCliCatalog result;
  result.manifest_path = manifest_path;
  const auto explicit_root = parser.GetString("project-root");
  result.project_root =
      InferProjectRoot(manifest_path, manifest, explicit_root);

  const bool manifest_declares = manifest != nullptr && manifest->loaded() &&
                                 (manifest->expanded_objects().has_value() ||
                                  manifest->expanded_doors().has_value());
  if (manifest_declares && result.project_root.empty()) {
    // Binary tables still decode; only the JSON overlay is unavailable.
    RETURN_IF_ERROR(result.catalog.LoadFromRom(rom, manifest));
    result.overlay_status =
        "unavailable: catalog_path not found near the manifest "
        "(pass --project-root)";
  } else if (manifest_declares) {
    ASSIGN_OR_RETURN(result.catalog,
                     zelda3::ExpandedEntityCatalog::LoadFromRomAndManifest(
                         rom, manifest, result.project_root));
    result.overlay_status = "applied";
  } else {
    RETURN_IF_ERROR(result.catalog.LoadFromRom(rom, manifest));
  }

  const fs::path root =
      result.project_root.empty() ? fs::path() : fs::path(result.project_root);
  if (const auto objects_json = parser.GetString("objects-json");
      objects_json.has_value()) {
    RETURN_IF_ERROR(
        result.catalog.LoadObjectsJsonFromFile(*objects_json, root));
    result.overlay_status = "applied";
  }
  if (const auto doors_json = parser.GetString("doors-json");
      doors_json.has_value()) {
    RETURN_IF_ERROR(result.catalog.LoadDoorsJsonFromFile(*doors_json, root));
    result.overlay_status = "applied";
  }
  return result;
}

absl::StatusOr<ExpandedCliCatalog> LoadExpandedCliCatalog(
    const Rom& rom, const resources::ArgumentParser& parser) {
  const auto manifest_path = parser.GetString("manifest");
  if (!manifest_path.has_value()) {
    return LoadExpandedCliCatalog(rom, parser, nullptr, "");
  }
  core::HackManifest manifest;
  RETURN_IF_ERROR(manifest.LoadFromFile(*manifest_path));
  return LoadExpandedCliCatalog(rom, parser, &manifest, *manifest_path);
}

std::optional<ExpandedCliCatalog> TryLoadExpandedCliCatalog(
    const Rom& rom, const resources::ArgumentParser& parser) {
  auto loaded = LoadExpandedCliCatalog(rom, parser);
  if (!loaded.ok()) {
    return std::nullopt;
  }
  return std::move(*loaded);
}

zelda3::ExpandedObjectBuildSources BuildExpandedObjectBuildSources(
    const project::YazeProject* project, const core::HackManifest* manifest) {
  zelda3::ExpandedObjectBuildSources sources;
  sources.manifest = manifest;
  if (project == nullptr) {
    return sources;
  }
  if (sources.manifest == nullptr && project->hack_manifest.loaded()) {
    sources.manifest = &project->hack_manifest;
  }
  if (!project->code_folder.empty()) {
    sources.code_folder = project->GetAbsolutePath(project->code_folder);
  }
  if (!project->symbols_filename.empty()) {
    sources.symbols_path = project->GetAbsolutePath(project->symbols_filename);
  }
  if (!project->build_target.empty()) {
    sources.output_rom_path = project->GetAbsolutePath(project->build_target);
  }
  if (!project->asm_entry_point.empty()) {
    sources.asm_entry_point =
        project->GetAbsolutePath(project->asm_entry_point);
  }
  return sources;
}

ExpandedRoomReadContext ResolveExpandedRoomReadContext(
    const Rom& rom, const resources::ArgumentParser& parser,
    const project::YazeProject* project) {
  ExpandedRoomReadContext result;
  const fs::path code_folder =
      (project != nullptr && !project->code_folder.empty())
          ? fs::path(project->GetAbsolutePath(project->code_folder))
          : fs::path();

  result.cli_catalog = TryLoadExpandedCliCatalog(rom, parser);

  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value()) {
    core::HackManifest cli_manifest;
    if (cli_manifest.LoadFromFile(*manifest_path).ok()) {
      zelda3::ExpandedObjectBuildSources cli_sources =
          BuildExpandedObjectBuildSources(project, &cli_manifest);
      if (zelda3::ProjectBuildDeclaresExpandedObjectTable(cli_sources)) {
        result.expanded_object_records = true;
      }
      if (!result.cli_catalog.has_value()) {
        const std::string inferred_root = InferProjectRoot(
            *manifest_path, &cli_manifest, parser.GetString("project-root"));
        auto cat_or =
            zelda3::ExpandedEntityCatalog::LoadFromRomWithProjectFallback(
                rom, &cli_manifest, inferred_root, code_folder);
        if (cat_or.ok() &&
            (!cat_or->objects().empty() || !cat_or->doors().empty() ||
             cat_or->has_objects_table() || cat_or->has_doors_table())) {
          ExpandedCliCatalog cli;
          cli.catalog = std::move(*cat_or);
          cli.manifest_path = *manifest_path;
          cli.project_root = inferred_root;
          cli.overlay_status = "applied";
          result.cli_catalog = std::move(cli);
        }
      }
    }
  }

  zelda3::ExpandedObjectBuildSources sources =
      BuildExpandedObjectBuildSources(project, nullptr);
  if (const auto cli_symbols = parser.GetString("symbols");
      cli_symbols.has_value() && !cli_symbols->empty()) {
    sources.symbols_path = *cli_symbols;
  }
  if (zelda3::ProjectBuildDeclaresExpandedObjectTable(sources)) {
    result.expanded_object_records = true;
  }

  const bool need_project_catalog =
      !result.cli_catalog.has_value() ||
      (!result.cli_catalog->catalog.has_objects_table() &&
       result.cli_catalog->catalog.objects().empty());
  if (project != nullptr && need_project_catalog) {
    const core::HackManifest* project_manifest =
        project->hack_manifest.loaded() ? &project->hack_manifest : nullptr;
    std::string manifest_path;
    if (!project->hack_manifest_file.empty()) {
      manifest_path = project->GetAbsolutePath(project->hack_manifest_file);
    }
    const std::string manifest_root = InferProjectRoot(
        manifest_path, project_manifest, parser.GetString("project-root"));
    auto cat_or = zelda3::ExpandedEntityCatalog::LoadFromRomWithProjectFallback(
        rom, project_manifest, manifest_root, code_folder);
    if (cat_or.ok() &&
        (!cat_or->objects().empty() || !cat_or->doors().empty() ||
         cat_or->has_objects_table() || cat_or->has_doors_table())) {
      ExpandedCliCatalog cli;
      cli.catalog = std::move(*cat_or);
      cli.manifest_path = manifest_path;
      cli.project_root = manifest_root;
      cli.overlay_status =
          (!cli.catalog.objects().empty() || !cli.catalog.doors().empty())
              ? "applied"
              : "none";
      const fs::path root =
          cli.project_root.empty() ? code_folder : fs::path(cli.project_root);
      if (const auto objects_json = parser.GetString("objects-json");
          objects_json.has_value()) {
        (void)cli.catalog.LoadObjectsJsonFromFile(*objects_json, root);
      }
      if (const auto doors_json = parser.GetString("doors-json");
          doors_json.has_value()) {
        (void)cli.catalog.LoadDoorsJsonFromFile(*doors_json, root);
      }
      result.cli_catalog = std::move(cli);
    }
  }

  if (zelda3::RomHasExpandedObjectTable(rom.vector()) ||
      (result.catalog() != nullptr && !result.catalog()->objects().empty())) {
    result.expanded_object_records = true;
  }
  return result;
}

absl::StatusOr<RoomObjectLabelsLoad> LoadRoomObjectLabels(
    const resources::ArgumentParser& parser,
    const project::YazeProject* project) {
  RoomObjectLabelsLoad result;
  if (const auto explicit_path = parser.GetString("object-labels");
      explicit_path.has_value() && !explicit_path->empty()) {
    ASSIGN_OR_RETURN(result.table, zelda3::RoomObjectLabelTable::LoadFromFile(
                                       *explicit_path));
    return result;
  }

  const fs::path relative(zelda3::RoomObjectLabelTable::kDefaultRelativePath);
  std::vector<fs::path> candidates;
  const auto add_manifest = [&](const std::string& manifest_path,
                                const core::HackManifest* manifest) {
    if (manifest_path.empty()) {
      return;
    }
    const std::string root = InferProjectRoot(manifest_path, manifest,
                                              parser.GetString("project-root"));
    if (!root.empty() && manifest != nullptr &&
        manifest->expanded_objects().has_value()) {
      candidates.push_back(
          fs::path(root) /
          fs::path(manifest->expanded_objects()->catalog_path).parent_path() /
          relative.filename());
    }
    fs::path dir = fs::path(manifest_path).parent_path();
    for (int depth = 0; depth < 3 && !dir.empty(); ++depth) {
      candidates.push_back(dir / relative);
      dir = dir.parent_path();
    }
  };

  if (const auto manifest_path = parser.GetString("manifest");
      manifest_path.has_value() && !manifest_path->empty()) {
    core::HackManifest manifest;
    const bool loaded = manifest.LoadFromFile(*manifest_path).ok();
    add_manifest(*manifest_path, loaded ? &manifest : nullptr);
  }
  if (project != nullptr) {
    if (!project->code_folder.empty()) {
      candidates.push_back(
          fs::path(project->GetAbsolutePath(project->code_folder)) / relative);
    }
    if (!project->hack_manifest_file.empty()) {
      add_manifest(
          project->GetAbsolutePath(project->hack_manifest_file),
          project->hack_manifest.loaded() ? &project->hack_manifest : nullptr);
    }
  }

  for (const auto& candidate : candidates) {
    std::error_code ec;
    if (!fs::is_regular_file(candidate, ec)) {
      continue;
    }
    // A discovered table is optional context: a broken one must not stop a
    // read-only listing. Report it and use vanilla names.
    auto table = zelda3::RoomObjectLabelTable::LoadFromFile(candidate);
    if (table.ok()) {
      result.table = std::move(*table);
    } else {
      result.warning =
          absl::StrCat("object labels ignored (vanilla names used): ",
                       table.status().message());
      std::cerr << "warning: " << result.warning << "\n";
    }
    return result;
  }
  return result;
}

absl::StatusOr<ObjectPlanCatalog> LoadObjectPlanCatalog(
    const Rom& rom, const resources::ArgumentParser& parser,
    const core::HackManifest* manifest) {
  ObjectPlanCatalog result;
  const auto receipt = parser.GetString("catalog-build-receipt");
  if (!receipt && !parser.HasFlag("catalog-build-receipt")) {
    result.expanded = TryLoadExpandedCliCatalog(rom, parser);
    return result;
  }
  const auto manifest_path = parser.GetString("manifest");
  if (!receipt || receipt->empty() || !manifest_path || !manifest ||
      !manifest->expanded_objects()) {
    return absl::InvalidArgumentError(
        "--catalog-build-receipt requires a build receipt and --manifest "
        "declaring expanded_objects");
  }
  if (parser.GetString("objects-json") || parser.GetString("doors-json")) {
    return absl::InvalidArgumentError(
        "A companion catalog uses only the manifest's checksum-bound overlays "
        "(use --project-root)");
  }
  ASSIGN_OR_RETURN(const auto receipt_input,
                   resources::ResolveStableArtifactPath(*receipt));
  ASSIGN_OR_RETURN(const auto manifest_input,
                   resources::ResolveStableArtifactPath(*manifest_path));
  ASSIGN_OR_RETURN(auto build,
                   core::VerifyCatalogBuildReceipt(receipt_input, rom.data(),
                                                   rom.size(), manifest_input));
  Rom compiled;
  Rom::LoadOptions options;
  options.strip_header = false;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(compiled.LoadFromFile(build.output_rom_path, options));
  RETURN_IF_ERROR(
      core::CheckCompiledBuildBytes(build, compiled.data(), compiled.size()));
  ASSIGN_OR_RETURN(
      result.expanded,
      LoadExpandedCliCatalog(compiled, parser, manifest, build.manifest_path));
  result.companion = std::move(build);
  return result;
}

absl::StatusOr<uint16_t> ResolveExpandedObjectId(
    const zelda3::ExpandedEntityCatalog& catalog, std::string_view slug_or_hex,
    bool require_compiled_in_rom) {
  const std::string text(absl::StripAsciiWhitespace(slug_or_hex));
  const zelda3::ExpandedObjectDef* def = catalog.FindObjectBySlug(text);
  if (def == nullptr) {
    int id = 0;
    if (!ParseIntegerOrHex(text, &id)) {
      return absl::NotFoundError(absl::StrFormat(
          "Unknown expanded object '%s' (not a catalog slug or hex id)", text));
    }
    if (id < zelda3::kMinExpandedObjectId ||
        id > zelda3::kMaxExpandedObjectId) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Expanded object id 0x%X must be in 0x%03X..0x%03X", id,
          zelda3::kMinExpandedObjectId, zelda3::kMaxExpandedObjectId));
    }
    def = catalog.FindObject(static_cast<uint16_t>(id));
    if (def == nullptr) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Expanded object 0x%03X is not compiled into the ROM OOSO table",
          id));
    }
  }
  if (require_compiled_in_rom && !def->compiled_in_rom) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded object 0x%03X (%s) is declared in the catalog but not "
        "compiled into the ROM OOSO table",
        def->id, def->slug));
  }
  return def->id;
}

absl::StatusOr<uint8_t> ResolveExpandedParam(
    const zelda3::ExpandedObjectDef& def, std::string_view name_or_int) {
  const std::string text(absl::StripAsciiWhitespace(name_or_int));
  for (const auto& option : def.param_options) {
    if (absl::EqualsIgnoreCase(option.name, text)) {
      return option.value;
    }
  }
  int value = 0;
  if (!ParseIntegerOrHex(text, &value)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Unknown param '%s' for expanded object %s", text, def.slug));
  }
  if (value < 0 || value > 15) {
    return absl::InvalidArgumentError("--param must be 0..15");
  }
  if (def.param_schema_kind == "enum" && !def.param_options.empty()) {
    const bool declared =
        std::any_of(def.param_options.begin(), def.param_options.end(),
                    [value](const zelda3::ExpandedParamOption& option) {
                      return option.value == value;
                    });
    if (!declared) {
      std::vector<std::string> names;
      for (const auto& option : def.param_options) {
        names.push_back(absl::StrFormat("%d=%s", option.value, option.name));
      }
      return absl::InvalidArgumentError(
          absl::StrFormat("Param %d is not declared for %s (declared: %s)",
                          value, def.slug, absl::StrJoin(names, ", ")));
    }
  }
  return static_cast<uint8_t>(value);
}

absl::StatusOr<uint8_t> ResolveExpandedDoorType(
    const zelda3::ExpandedEntityCatalog& catalog,
    std::string_view slug_or_hex) {
  const std::string text(absl::StripAsciiWhitespace(slug_or_hex));
  const zelda3::ExpandedDoorDef* def = catalog.FindDoorBySlug(text);
  if (def == nullptr) {
    int type = 0;
    if (!ParseIntegerOrHex(text, &type)) {
      return absl::NotFoundError(absl::StrFormat(
          "Unknown expanded door '%s' (not a catalog slug or hex type)", text));
    }
    if (type < zelda3::kMinExpandedDoorType ||
        type > zelda3::kMaxExpandedDoorType) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Expanded door type 0x%X must be in 0x%02X..0x%02X", type,
          zelda3::kMinExpandedDoorType, zelda3::kMaxExpandedDoorType));
    }
    def = catalog.FindDoor(static_cast<uint8_t>(type));
    if (def == nullptr) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Expanded door 0x%02X is not compiled into the ROM OOSD table",
          type));
    }
  }
  if (!def->compiled_in_rom) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Expanded door 0x%02X (%s) is declared in the catalog but not "
        "compiled into the ROM OOSD table",
        def->door_type, def->slug));
  }
  return def->door_type;
}

void AddExpandedObjectFields(resources::OutputFormatter& formatter,
                             const zelda3::RoomObject& object,
                             const zelda3::ExpandedEntityCatalog* catalog) {
  formatter.AddField("is_expanded", object.is_expanded_);
  if (!object.is_expanded_) {
    return;
  }
  formatter.AddHexField("expanded_id", object.expanded_id_, 3);
  formatter.AddField("expanded_flags",
                     static_cast<int>(object.expanded_flags_));
  formatter.AddField("param", static_cast<int>(object.size_));
  const zelda3::ExpandedObjectDef* def =
      catalog != nullptr ? catalog->FindObject(object.expanded_id_) : nullptr;
  formatter.AddField(
      "expanded_slug",
      def != nullptr ? def->slug
                     : absl::StrFormat("expanded.%03X", object.expanded_id_));
  if (def != nullptr) {
    for (const auto& option : def->param_options) {
      if (option.value == object.size_) {
        formatter.AddField("param_name", option.name);
        break;
      }
    }
    formatter.AddField("compiled_in_rom", def->compiled_in_rom);
  }
}

absl::Status DungeonListExpandedObjectsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("A loaded ROM is required");
  }
  ASSIGN_OR_RETURN(const ExpandedCliCatalog loaded,
                   LoadExpandedCliCatalog(*rom, parser));
  const auto& catalog = loaded.catalog;
  const auto category = parser.GetString("category");
  const auto tag = parser.GetString("tag");

  formatter.BeginObject("Expanded Objects");
  formatter.AddField("schema_version", 1);
  formatter.AddField("opcode", "0xF7");
  formatter.AddField("header_present", catalog.has_objects_table());
  formatter.AddHexField("header_snes", catalog.objects_header_snes(), 6);
  formatter.AddHexField("table_flags", catalog.objects_table_flags(), 4);
  formatter.AddField("overlay_status", loaded.overlay_status);
  if (!loaded.manifest_path.empty()) {
    formatter.AddField("manifest", loaded.manifest_path);
  }
  if (!loaded.project_root.empty()) {
    formatter.AddField("project_root", loaded.project_root);
  }

  int emitted = 0;
  int compiled = 0;
  formatter.BeginArray("objects");
  for (const auto& [id, def] : catalog.objects()) {
    if (category.has_value() &&
        !absl::EqualsIgnoreCase(def.category, *category)) {
      continue;
    }
    if (tag.has_value() && std::none_of(def.tags.begin(), def.tags.end(),
                                        [&](const std::string& t) {
                                          return absl::EqualsIgnoreCase(t,
                                                                        *tag);
                                        })) {
      continue;
    }
    ++emitted;
    if (def.compiled_in_rom) {
      ++compiled;
    }
    formatter.BeginObject();
    formatter.AddHexField("id", def.id, 3);
    formatter.AddField("slug", def.slug);
    formatter.AddField("display_name", def.display_name);
    formatter.AddField("category", def.category);
    formatter.AddField("verification",
                       def.compiled_in_rom
                           ? (def.has_json_overlay ? "rom+catalog" : "rom_only")
                           : "catalog_only_not_compiled");
    formatter.AddField("compiled_in_rom", def.compiled_in_rom);
    formatter.AddField("has_json_overlay", def.has_json_overlay);
    formatter.AddField("draw_kind", ExpandedDrawKindName(def.draw_kind));
    formatter.AddHexField("entry_flags", def.entry_flags, 2);
    formatter.AddField("width_tiles", static_cast<int>(def.width_tiles));
    formatter.AddField("height_tiles", static_cast<int>(def.height_tiles));
    formatter.AddField("collision_kind",
                       ExpandedCollisionKindName(def.collision_kind));
    formatter.AddHexField("collision_arg", def.collision_arg, 2);
    formatter.AddField("variant_count", static_cast<int>(def.variant_count));
    formatter.AddField("default_param", static_cast<int>(def.default_param));
    formatter.AddHexField("payload_snes", def.payload_snes, 6);
    formatter.AddHexField("aux_snes", def.aux_snes, 6);
    if (def.legacy_alias != 0xFFFF) {
      formatter.AddHexField("legacy_alias", def.legacy_alias, 4);
    }
    formatter.AddField("param_schema_kind", def.param_schema_kind);
    formatter.BeginArray("params");
    for (const auto& option : def.param_options) {
      formatter.BeginObject();
      formatter.AddField("value", static_cast<int>(option.value));
      formatter.AddField("name", option.name);
      formatter.AddField("label", option.label);
      formatter.AddField("collision_tile", option.collision_tile);
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.BeginArray("tags");
    for (const auto& t : def.tags) {
      formatter.AddArrayItem(t);
    }
    formatter.EndArray();
    formatter.BeginObject("tileset_hint");
    formatter.AddField("palette_row", def.tileset_hint.palette_row);
    formatter.BeginArray("wall_kits");
    for (const auto& kit : def.tileset_hint.wall_kits) {
      formatter.AddArrayItem(kit);
    }
    formatter.EndArray();
    formatter.BeginArray("tile_ids");
    for (const uint16_t tile : def.tileset_hint.tile_ids) {
      formatter.AddArrayItem(absl::StrFormat("0x%03X", tile));
    }
    formatter.EndArray();
    formatter.EndObject();
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.AddField("object_count", emitted);
  formatter.AddField("compiled_count", compiled);
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status DungeonListExpandedDoorsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("A loaded ROM is required");
  }
  ASSIGN_OR_RETURN(const ExpandedCliCatalog loaded,
                   LoadExpandedCliCatalog(*rom, parser));
  const auto& catalog = loaded.catalog;

  formatter.BeginObject("Expanded Doors");
  formatter.AddField("schema_version", 1);
  formatter.AddField("header_present", catalog.has_doors_table());
  formatter.AddHexField("header_snes", catalog.doors_header_snes(), 6);
  formatter.AddHexField("table_flags", catalog.doors_table_flags(), 4);
  formatter.AddHexField("surround_policy_snes",
                        catalog.doors_surround_policy_snes(), 6);
  formatter.AddField("overlay_status", loaded.overlay_status);
  if (!loaded.manifest_path.empty()) {
    formatter.AddField("manifest", loaded.manifest_path);
  }

  int compiled = 0;
  formatter.BeginArray("doors");
  for (const auto& [type, def] : catalog.doors()) {
    if (def.compiled_in_rom) {
      ++compiled;
    }
    formatter.BeginObject();
    formatter.AddHexField("door_type", def.door_type, 2);
    formatter.AddField("index", static_cast<int>(def.index));
    formatter.AddField("slug", def.slug);
    formatter.AddField("display_name", def.display_name);
    formatter.AddField("verification",
                       def.compiled_in_rom
                           ? (def.has_json_overlay ? "rom+catalog" : "rom_only")
                           : "catalog_only_not_compiled");
    formatter.AddField("compiled_in_rom", def.compiled_in_rom);
    formatter.AddField("has_json_overlay", def.has_json_overlay);
    formatter.AddHexField("base_behavior",
                          static_cast<uint8_t>(def.base_behavior), 2);
    formatter.AddField("base_behavior_name",
                       std::string(zelda3::GetDoorTypeName(def.base_behavior)));
    formatter.AddHexField("flags", def.flags, 2);
    formatter.AddField("lower_layer",
                       (def.flags & zelda3::kExpandedDoorFlagLowerLayer) != 0);
    formatter.AddField(
        "draw_surround",
        (def.flags & zelda3::kExpandedDoorFlagDrawSurround) != 0);
    formatter.AddField(
        "minecart_portal",
        (def.flags & zelda3::kExpandedDoorFlagMinecartPortal) != 0);
    formatter.AddField(
        "persistent_068c",
        (def.flags & zelda3::kExpandedDoorFlagPersistent068C) != 0);
    formatter.AddField("custom_gfx",
                       (def.flags & zelda3::kExpandedDoorFlagCustomGfx) != 0);
    formatter.AddHexField("collision_closed", def.collision_closed, 2);
    formatter.AddHexField("collision_open", def.collision_open, 2);
    formatter.AddField("open_condition", OpenConditionName(def.open_cond_kind));
    formatter.AddHexField("open_cond_mask", def.open_cond_mask, 2);
    formatter.AddHexField("open_cond_addr16", def.open_cond_addr16, 4);
    if (def.composition.has_value()) {
      formatter.BeginObject("composition");
      formatter.AddField("width_tiles", def.composition->width_tiles);
      formatter.AddField("height_tiles", def.composition->height_tiles);
      formatter.BeginArray("supported_faces");
      for (const auto face : def.composition->supported_faces) {
        formatter.AddArrayItem(std::string(zelda3::GetDoorDirectionName(face)));
      }
      formatter.EndArray();
      formatter.EndObject();
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.AddField("door_count", static_cast<int>(catalog.doors().size()));
  formatter.AddField("compiled_count", compiled);
  formatter.AddField("status", "success");
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
