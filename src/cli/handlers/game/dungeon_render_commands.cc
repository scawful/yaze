#include "cli/handlers/game/dungeon_render_commands.h"
#include "cli/service/resources/render_artifact.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "absl/strings/escaping.h"
#include "zelda3/dungeon/room_art_trace.h"

#include "absl/strings/str_format.h"
#include "app/service/authored_room_preview.h"
#include "app/service/dungeon_render_project.h"
#include "app/service/render_service.h"
#include "cli/handlers/game/annotation_commands.h"
#include "cli/handlers/game/dungeon_abyss_gbc_commands.h"
#include "cli/handlers/game/dungeon_expanded_commands.h"
#include "cli/handlers/game/dungeon_render_object_plan.h"
#include "cli/handlers/game/dungeon_room_states_commands.h"
#include "cli/service/resources/command_context.h"
#include "core/canvas_annotation.h"
#include "core/compiled_build_receipt.h"
#include "core/custom_gfx_manifest.h"
#include "core/custom_gfx_wall_kit.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/gfx_sheet_source.h"
#include "core/source_artifact_publisher.h"
#include "hacks/oracle/compiled_placements.h"
#include "hacks/oracle/room_preview_rules.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/dungeon_tile_patterns.h"
#include "zelda3/dungeon/dungeon_wall_kit_gallery.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/overworld_entrance_context.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/dungeon/room_default_entrance.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_state_manifest.h"
#include "zelda3/game_data.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace {

absl::Status RejectPreviewInputAliases(
    const std::filesystem::path& output,
    const std::vector<std::filesystem::path>& inputs) {
  for (const auto& input : inputs) {
    ASSIGN_OR_RETURN(const bool alias, resources::PathsAlias(output, input));
    if (alias) {
      return absl::InvalidArgumentError(
          "PNG output aliases a read-only custom object, object-plan, manifest "
          "or "
          "room-state input");
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::optional<int>> ParseOptionalEntranceId(
    const resources::ArgumentParser& parser, const char* option = "entrance",
    int entrance_limit = zelda3::kMaxRegularDungeonEntrances) {
  if (!parser.GetString(option).has_value()) {
    if (parser.HasFlag(option)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--%s requires a hexadecimal regular entrance ID", option));
    }
    return std::optional<int>();
  }
  ASSIGN_OR_RETURN(const int entrance_id, parser.GetHex(option));
  if (entrance_id < 0 || entrance_id >= entrance_limit) {
    return absl::OutOfRangeError("Regular dungeon entrance ID is out of range");
  }
  return std::optional<int>(entrance_id);
}

absl::StatusOr<std::optional<uint8_t>> ParseOptionalAnimatedSheet(
    const resources::ArgumentParser& parser) {
  if (!parser.GetString("animated-sheet").has_value()) {
    if (parser.HasFlag("animated-sheet")) {
      return absl::InvalidArgumentError(
          "--animated-sheet requires a hexadecimal sheet ID (0x00-0xFF)");
    }
    return std::optional<uint8_t>();
  }
  ASSIGN_OR_RETURN(const int sheet_id, parser.GetHex("animated-sheet"));
  if (sheet_id < 0 || sheet_id > 0xFF) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Animated graphics sheet 0x%X is out of range (0x00-0xFF)", sheet_id));
  }
  return std::optional<uint8_t>(static_cast<uint8_t>(sheet_id));
}

absl::StatusOr<int> ParseOptionalAnimatedFrame(
    const resources::ArgumentParser& parser) {
  if (!parser.GetString("animated-frame").has_value()) {
    if (parser.HasFlag("animated-frame")) {
      return absl::InvalidArgumentError(
          "--animated-frame requires an integer frame index (0, 1, or 2)");
    }
    return 0;
  }
  ASSIGN_OR_RETURN(const int frame, parser.GetInt("animated-frame"));
  if (frame < 0 || frame >= 3) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid --animated-frame value %d (expected 0, 1, or 2)", frame));
  }
  return frame;
}

// Parse overlays from a comma-separated string into RenderOverlay flags.
uint32_t ParseOverlays(const std::string& s) {
  if (s.empty())
    return app::service::RenderOverlay::kNone;
  uint32_t flags = app::service::RenderOverlay::kNone;
  std::istringstream ss(s);
  std::string tok;
  while (std::getline(ss, tok, ',')) {
    tok.erase(0, tok.find_first_not_of(" \t"));
    if (!tok.empty())
      tok.erase(tok.find_last_not_of(" \t") + 1);
    if (tok == "collision")
      flags |= app::service::RenderOverlay::kCollision;
    else if (tok == "sprites")
      flags |= app::service::RenderOverlay::kSprites;
    else if (tok == "sprite-art")
      flags |= app::service::RenderOverlay::kSpriteArt;
    else if (tok == "sprite-labels")
      flags |= app::service::RenderOverlay::kSpriteLabels;
    else if (tok == "objects")
      flags |= app::service::RenderOverlay::kObjects;
    else if (tok == "track")
      flags |= app::service::RenderOverlay::kTrack;
    else if (tok == "camera")
      flags |= app::service::RenderOverlay::kCameraQuads;
    else if (tok == "grid")
      flags |= app::service::RenderOverlay::kGrid;
    else if (tok == "tiletype")
      flags |= app::service::RenderOverlay::kTileTypes;
    else if (tok == "items")
      flags |= app::service::RenderOverlay::kItems;
    else if (tok == "water")
      flags |= app::service::RenderOverlay::kWater;
    else if (tok == "annotations")
      flags |= app::service::RenderOverlay::kAnnotations;
    else if (tok == "all")
      flags |= app::service::RenderOverlay::kAll;
  }
  return flags;
}

// True when the overlay list names `annotations` itself. `all` also turns the
// layer on, but only when the call says where the annotation file is.
bool OverlaysNameAnnotations(const std::string& s) {
  std::istringstream ss(s);
  std::string tok;
  while (std::getline(ss, tok, ',')) {
    tok.erase(0, tok.find_first_not_of(" \t"));
    if (!tok.empty())
      tok.erase(tok.find_last_not_of(" \t") + 1);
    if (tok == "annotations")
      return true;
  }
  return false;
}

// Which entrance the default graphics come from, and the others that could
// have loaded this room. Reported even with an explicit entrance so a reader
// can see what the option replaced.
void AddDefaultEntranceReport(resources::OutputFormatter& formatter,
                              const zelda3::GameData& game_data, int room_id) {
  if (room_id < 0 ||
      room_id >= static_cast<int>(game_data.room_default_entrances.size())) {
    return;
  }
  const auto& entry = game_data.room_default_entrances[room_id];
  formatter.AddField("default_entrance_source",
                     zelda3::RoomEntranceSourceName(entry.source));
  if (entry.entrance_id >= 0) {
    formatter.AddHexField("default_entrance_id", entry.entrance_id, 2);
    formatter.AddHexField("default_main_blockset", entry.main_blockset, 2);
  }
  if (entry.via_room >= 0) {
    formatter.AddHexField("default_entrance_via_room", entry.via_room, 3);
  }
  formatter.BeginArray("entrance_candidates");
  for (const auto& candidate : entry.candidates) {
    formatter.BeginObject();
    formatter.AddHexField("entrance_id", candidate.entrance_id, 2);
    formatter.AddHexField("main_blockset", candidate.main_blockset, 2);
    formatter.EndObject();
  }
  formatter.EndArray();
}

}  // namespace

absl::Status DungeonRenderCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"room", "output"}));
  if (parser.HasFlag("authored-placements")) {
    if (!parser.GetString("compiled-build-receipt") ||
        parser.GetString("room-state") || parser.GetString("try-wall-kit") ||
        parser.HasFlag("abyss-gbc") || parser.GetString("abyss-style")) {
      return absl::InvalidArgumentError(
          "--authored-placements requires a compiled build without previews");
    }
  }
  if (parser.GetString("output")->empty()) {
    return absl::InvalidArgumentError("--output cannot be empty");
  }
  if ((parser.HasFlag("object-plan") &&
       !parser.GetString("object-plan").has_value()) ||
      (parser.HasFlag("manifest") &&
       !parser.GetString("manifest").has_value())) {
    return absl::InvalidArgumentError(
        "--object-plan and --manifest require file paths");
  }
  for (const char* name : {"object-plan", "manifest"}) {
    if (const auto value = parser.GetString(name);
        value.has_value() && value->empty()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s cannot be empty", name));
    }
  }
  if (parser.GetString("manifest").has_value() &&
      !parser.GetString("object-plan").has_value()) {
    return absl::InvalidArgumentError("--manifest requires --object-plan");
  }
  if ((parser.GetString("catalog-build-receipt") ||
       parser.HasFlag("catalog-build-receipt")) &&
      !parser.GetString("object-plan")) {
    return absl::InvalidArgumentError(
        "--catalog-build-receipt requires --object-plan");
  }
  if (parser.GetString("object-plan").has_value() &&
      (parser.GetString("compiled-build-receipt").has_value() ||
       parser.HasFlag("compiled-build-receipt"))) {
    return absl::InvalidArgumentError(
        "--object-plan previews authoring edits; it cannot be combined with "
        "--compiled-build-receipt");
  }
  if (parser.GetString("baseline-of").has_value() ||
      parser.HasFlag("baseline-of")) {
    const auto baseline = parser.GetString("baseline-of");
    if (!baseline.has_value() || baseline->empty()) {
      return absl::InvalidArgumentError(
          "--baseline-of requires a saved ROM path");
    }
    if (parser.GetString("compiled-build-receipt").has_value() ||
        parser.HasFlag("compiled-build-receipt")) {
      return absl::InvalidArgumentError(
          "--baseline-of cannot be combined with --compiled-build-receipt");
    }
  }
  RETURN_IF_ERROR(ValidateRoomStateArgs(parser));
  const bool has_room_state = parser.GetString("room-state").has_value();
  if (has_room_state && parser.GetString("object-plan").has_value()) {
    return absl::InvalidArgumentError(
        "--room-state and --object-plan both replace the room's object "
        "stream; pass one");
  }
  if (!has_room_state && (parser.GetString("room-states").has_value() ||
                          parser.GetString("state-root").has_value())) {
    return absl::InvalidArgumentError(
        "--room-states and --state-root require --room-state");
  }
  if (parser.HasFlag("abyss-style") &&
      (!parser.GetString("abyss-style").has_value() ||
       parser.GetString("abyss-style")->empty())) {
    return absl::InvalidArgumentError("--abyss-style needs a style name");
  }
  if (const auto scale = parser.GetString("scale"); scale.has_value()) {
    RETURN_IF_ERROR(app::service::ParseRenderScale(*scale).status());
  }
  if ((parser.GetString("entrance").has_value() ||
       parser.HasFlag("entrance")) &&
      (parser.GetString("graphics-entrance").has_value() ||
       parser.HasFlag("graphics-entrance"))) {
    return absl::InvalidArgumentError(
        "--entrance and --graphics-entrance are mutually exclusive");
  }
  if (parser.HasExplicitValue("ignore-legacy-tile-patterns")) {
    return absl::InvalidArgumentError(
        "--ignore-legacy-tile-patterns does not take a value");
  }
  if (parser.HasExplicitValue("no-project-wall-kits")) {
    return absl::InvalidArgumentError(
        "--no-project-wall-kits does not take a value");
  }
  if (parser.GetString("try-wall-kit").has_value() ||
      parser.HasFlag("try-wall-kit")) {
    const auto kit = parser.GetString("try-wall-kit");
    if (!kit.has_value() || !core::IsSafeCustomGfxAssetId(*kit)) {
      return absl::InvalidArgumentError(
          "--try-wall-kit requires a custom graphics asset id");
    }
    if (parser.GetString("compiled-build-receipt").has_value() ||
        parser.HasFlag("compiled-build-receipt")) {
      return absl::InvalidArgumentError(
          "--try-wall-kit previews project art; it cannot be combined with "
          "--compiled-build-receipt");
    }
  }
  RETURN_IF_ERROR(ParseOptionalEntranceId(parser).status());
  RETURN_IF_ERROR(
      ParseOptionalEntranceId(parser, "graphics-entrance").status());
  RETURN_IF_ERROR(ParseOptionalAnimatedSheet(parser).status());
  return ParseOptionalAnimatedFrame(parser).status();
}

absl::Status DungeonRenderCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status DungeonRenderCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  // Parse --room (decimal or 0x-hex).
  auto room_str = parser.GetString("room").value();
  int room_id = 0;
  try {
    room_id = std::stoi(room_str, nullptr, 0);
  } catch (...) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid room id: %s", room_str));
  }

  // Parse --output.
  const std::string output_path = parser.GetString("output").value();
  ASSIGN_OR_RETURN(const auto resolved_output,
                   resources::ResolveStableArtifactPath(output_path));
  RETURN_IF_ERROR(resources::CheckRenderArtifact("--output", resolved_output,
                                                 invocation_context, project_));

  std::optional<nlohmann::json> object_plan;
  std::optional<core::HackManifest> manifest_override;
  std::vector<std::filesystem::path> preview_inputs;
  if (const auto path = parser.GetString("object-plan"); path.has_value()) {
    ASSIGN_OR_RETURN(const auto input,
                     resources::ResolveStableArtifactPath(*path));
    preview_inputs.push_back(input);
    if (const auto manifest_path = parser.GetString("manifest");
        manifest_path.has_value()) {
      ASSIGN_OR_RETURN(const auto manifest_input,
                       resources::ResolveStableArtifactPath(*manifest_path));
      preview_inputs.push_back(manifest_input);
    }
    RETURN_IF_ERROR(RejectPreviewInputAliases(resolved_output, preview_inputs));
    ASSIGN_OR_RETURN(object_plan, LoadDungeonObjectPlanFile(input));
    if (preview_inputs.size() > 1) {
      manifest_override.emplace();
      RETURN_IF_ERROR(
          manifest_override->LoadFromFile(preview_inputs[1].string()));
    }
  }

  // Resolve --room-state before any rendering. The state's object stream and
  // collision list are decoded from their files into RAM; no ROM image, on
  // disk or in memory, is written. A state that cannot be decoded fails here
  // with an error naming the room and the state.
  std::optional<RoomStateInputs> room_state_inputs;
  std::optional<zelda3::ResolvedRoomState> room_state;
  if (const auto state_name = parser.GetString("room-state");
      state_name.has_value()) {
    ASSIGN_OR_RETURN(room_state_inputs, LoadRoomStateInputs(parser, project_));
    ASSIGN_OR_RETURN(
        const auto manifest_input,
        resources::ResolveStableArtifactPath(room_state_inputs->manifest_path));
    preview_inputs.push_back(manifest_input);
    ASSIGN_OR_RETURN(room_state, zelda3::ResolveRoomState(
                                     room_state_inputs->manifest, room_id,
                                     *state_name, room_state_inputs->root));
    for (const auto* source :
         {&room_state->definition.objects, &room_state->definition.collision}) {
      if (source->native) {
        continue;
      }
      ASSIGN_OR_RETURN(const auto state_file,
                       resources::ResolveStableArtifactPath(
                           room_state_inputs->root / source->file));
      preview_inputs.push_back(state_file);
    }
    RETURN_IF_ERROR(RejectPreviewInputAliases(resolved_output, preview_inputs));
  }

  // Parse --overlays (optional, default none).
  uint32_t overlay_flags = app::service::RenderOverlay::kNone;
  bool annotations_requested = false;
  if (auto ov = parser.GetString("overlays"); ov.has_value()) {
    overlay_flags = ParseOverlays(ov.value());
    annotations_requested = OverlaysNameAnnotations(ov.value());
  }

  // The annotation layer reads the project's annotations.json. Naming the
  // layer without a file to read is an error; `all` skips it quietly.
  std::optional<std::filesystem::path> annotation_file;
  if (overlay_flags & app::service::RenderOverlay::kAnnotations) {
    auto file_or = ResolveAnnotationFileArg(parser);
    if (file_or.ok()) {
      annotation_file = *file_or;
    } else if (annotations_requested) {
      return absl::InvalidArgumentError(
          "--overlays=annotations needs --project-context=<project.yaze> or "
          "--annotations=<annotations.json>");
    }
  }

  // Parse --scale (optional, default 1.0, finite 0.25–8.0).
  float scale = 1.0f;
  if (auto sc = parser.GetString("scale"); sc.has_value()) {
    ASSIGN_OR_RETURN(scale, app::service::ParseRenderScale(*sc));
  }

  if (!rom || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const auto entrance_layout,
                   zelda3::ResolveEntranceLayout(
                       rom->vector(), zelda3::EntranceLayoutAccess::kInspect));
  const int entrance_count =
      zelda3::ActiveRegularEntranceCount(entrance_layout);
  ASSIGN_OR_RETURN(const auto parsed_entrance_id,
                   ParseOptionalEntranceId(parser, "entrance", entrance_count));
  ASSIGN_OR_RETURN(
      const auto parsed_graphics_entrance_id,
      ParseOptionalEntranceId(parser, "graphics-entrance", entrance_count));
  ASSIGN_OR_RETURN(const auto parsed_animated_sheet,
                   ParseOptionalAnimatedSheet(parser));
  ASSIGN_OR_RETURN(const int parsed_animated_frame,
                   ParseOptionalAnimatedFrame(parser));

  // Load GameData (palette groups, tileset tables). Sheet pixels always come
  // from the loaded ROM; the project's graphics source is never selected here.
  const auto* compiled = invocation_context.compiled_build;
  const auto* baseline = invocation_context.baseline_proof;
  if (compiled != nullptr && project_ == nullptr) {
    return absl::FailedPreconditionError(
        "A compiled build render requires its project context");
  }
  if (baseline != nullptr &&
      (project_ == nullptr || baseline->baseline_rom == nullptr ||
       baseline->room_id != room_id)) {
    return absl::FailedPreconditionError(
        "A --baseline-of render requires verified room-sprite proof for the "
        "requested room");
  }
  // Keep ordinary diagnostic exports available even when the compiler
  // descriptor is incomplete. An authored overlay must use a bound tree.
  std::string object_status = "unconfigured";
  if (project_ != nullptr && !project_->custom_objects_folder.empty()) {
    namespace fs = std::filesystem;
    const auto folder =
        project_->GetAbsolutePath(project_->custom_objects_folder);
    const auto root = fs::path(project_->filepath).parent_path();
    std::error_code ec;
    const bool available = fs::is_directory(folder, ec);
    if (fs::path(project_->GetAbsolutePath(project_->code_folder)) ==
            root / "source-native" &&
        fs::path(folder) == root / "compiler-source/Dungeons/Objects/Data") {
      object_status = "stale_compiler_path";
    } else {
      object_status = available ? "project_files" : "directory_unavailable";
    }
    if (compiled && parser.HasFlag("authored-placements") &&
        object_status != "project_files") {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Compiled custom_objects_folder %s (%s). Check the retained Build "
          "descriptor before exporting authored placements.",
          folder, object_status));
    }
    if (compiled && available) {
      for (const auto& mapping : project_->custom_object_files) {
        for (const auto& name : mapping.second) {
          if (name.empty())
            continue;
          ASSIGN_OR_RETURN(auto path,
                           zelda3::ResolveCustomObjectAssetPath(folder, name));
          preview_inputs.push_back(std::move(path));
        }
      }
      RETURN_IF_ERROR(
          RejectPreviewInputAliases(resolved_output, preview_inputs));
    }
  }
  zelda3::LoadOptions load_options;
  // Compiled receipts, object plans, and baseline-of draft clones identify the
  // original ROM body. Padding a vanilla image here would invalidate identity.
  if (compiled != nullptr || object_plan.has_value() || baseline != nullptr) {
    load_options.expand_rom = false;
  }
  if (project_ != nullptr) {
    ASSIGN_OR_RETURN(
        auto layout,
        compiled != nullptr
            ? core::ResolveGfxSheetLayout(*rom, *project_, *compiled)
        : baseline != nullptr
            ? core::ResolveGfxSheetLayout(*baseline->baseline_rom, *project_)
            : core::ResolveGfxSheetLayout(*rom, *project_));
    // Keep ordinary ROM decoding unchanged. Expanded inspection must use the
    // identity-bound project layout rather than the legacy sheet limit.
    if (layout.explicit_layout) {
      load_options.gfx_sheet_layout = std::move(layout);
    }
  }
  auto game_data_owner = std::make_unique<zelda3::GameData>();
  auto& game_data = *game_data_owner;
  auto gd_status = zelda3::LoadGameData(*rom, game_data, load_options);
  if (!gd_status.ok()) {
    return absl::InternalError(
        absl::StrFormat("Failed to load game data: %s", gd_status.message()));
  }

  // Bind graphics against the original image above. The object-save plan and
  // rendering below use only detached RAM; never save or mutate the caller.
  ObjectPlanCatalog catalog;
  std::optional<zelda3::ExpandedEntityCatalog::ScopedActiveCatalog>
      active_catalog;
  std::optional<DungeonRenderObjectPreview> preview;
  if (object_plan.has_value()) {
    const auto* manifest =
        manifest_override.has_value()
            ? &*manifest_override
            : (project_ ? &project_->hack_manifest : nullptr);
    ASSIGN_OR_RETURN(catalog, LoadObjectPlanCatalog(*rom, parser, manifest));
    if (catalog.expanded) {
      active_catalog.emplace(&catalog.expanded->catalog);
      for (const auto* key : {"objects-json", "doors-json"}) {
        if (const auto overlay = parser.GetString(key)) {
          preview_inputs.emplace_back(*overlay);
        }
      }
      if (manifest && !catalog.expanded->project_root.empty()) {
        const auto root =
            std::filesystem::u8path(catalog.expanded->project_root);
        if (const auto& objects = manifest->expanded_objects()) {
          preview_inputs.push_back(root / objects->catalog_path);
        }
        if (const auto& doors = manifest->expanded_doors()) {
          preview_inputs.push_back(root / doors->catalog_path);
        }
      }
    }
    if (catalog.companion) {
      for (const auto& path :
           {catalog.companion->receipt_path, catalog.companion->base_rom_path,
            catalog.companion->output_rom_path}) {
        preview_inputs.push_back(std::filesystem::u8path(path));
      }
    }
    RETURN_IF_ERROR(RejectPreviewInputAliases(resolved_output, preview_inputs));
    ASSIGN_OR_RETURN(preview, PreviewDungeonRenderObjectPlan(
                                  *rom, room_id, *object_plan, manifest));
  }
  Rom* render_rom = (preview.has_value() && preview->rom != nullptr)
                        ? preview->rom.get()
                        : rom;
  app::service::RenderService render_service(render_rom, &game_data);
  app::service::RenderRequest req;
  req.room_id = room_id;
  if (preview.has_value() && preview->encoded_object_stream.has_value()) {
    req.object_stream_override = *preview->encoded_object_stream;
  }
  req.require_drawn_objects = preview.has_value();
  req.overlay_flags = overlay_flags;
  req.scale = scale;
  req.entrance_id = parsed_entrance_id;
  req.graphics_entrance_id = parsed_graphics_entrance_id;
  req.ignore_legacy_tile_patterns =
      parser.HasFlag("ignore-legacy-tile-patterns");
  req.animated_sheet = parsed_animated_sheet;
  req.animated_frame = parsed_animated_frame;
  std::optional<bool> state_objects_match_saved;
  if (room_state.has_value()) {
    auto matches = zelda3::RoomStateObjectsMatchSaved(*rom, *room_state);
    if (matches.ok()) {
      state_objects_match_saved = *matches;
    }
    req.room_state = *room_state;
  }
  int annotations_drawn = 0;
  if (annotation_file.has_value()) {
    ASSIGN_OR_RETURN(const auto annotation_document,
                     core::LoadCanvasAnnotationFile(*annotation_file));
    req.annotation_lines = RoomAnnotationRenderLines(
        annotation_document, room_id, &annotations_drawn);
  }

  // Render-only kit try-on, the same mapping as the dungeon editor gallery.
  std::optional<core::WallKitPreviewSource> try_kit;
  if (const auto kit_id = parser.GetString("try-wall-kit");
      kit_id.has_value()) {
    if (project_ == nullptr) {
      return absl::FailedPreconditionError(
          "--try-wall-kit requires --project-context");
    }
    ASSIGN_OR_RETURN(auto gfx_manifest,
                     core::CustomGfxManifest::Load(*project_));
    const core::CustomGfxAsset* asset = nullptr;
    for (const auto& candidate : gfx_manifest.assets) {
      if (candidate.id == *kit_id) {
        asset = &candidate;
        break;
      }
    }
    if (asset == nullptr) {
      return absl::NotFoundError(absl::StrFormat(
          "No custom graphics asset '%s' in the project manifest", *kit_id));
    }
    ASSIGN_OR_RETURN(try_kit,
                     core::LoadWallKitPreviewSource(gfx_manifest, *asset));
    req.wall_kit_pages = try_kit->pages;
    if (try_kit->words_file.has_value()) {
      ASSIGN_OR_RETURN(auto words, zelda3::DungeonWallWordsFile::LoadFromFile(
                                       *try_kit->words_file));
      if (words.loaded()) {
        req.wall_kit_class_words = words.classes();
      }
    }
  }

  // Eon Abyss view: substitute the room's GBC style sheets and palette in
  // memory. A room with no style renders unchanged, as it does in the game.
  // Room::ResolveActiveWallProfile mirrors runtime $7EF3CA == $40: Abyss
  // rooms keep words and unguarded room/row sheets while dropping Light-World
  // sync_style, sync streams, expanded palettes, and door frames.
  Rom& active_rom =
      (preview.has_value() && preview->rom != nullptr) ? *preview->rom : *rom;
  const auto abyss_style = parser.GetString("abyss-style");
  const bool abyss_view =
      parser.HasFlag("abyss-gbc") || abyss_style.has_value();
  req.abyss_world_preview = abyss_view;
  std::optional<AbyssGbcRoomView> abyss_room_view;
  if (abyss_view) {
    ASSIGN_OR_RETURN(const auto abyss_dir,
                     ResolveAbyssGbcDataDir(parser, project_));
    ASSIGN_OR_RETURN(
        abyss_room_view,
        LoadAbyssGbcRoomView(abyss_dir, room_id, abyss_style.value_or("")));
    if (abyss_room_view.has_value()) {
      req.abyss_style_preview =
          std::make_shared<zelda3::abyss_gbc::StyleView>(abyss_room_view->view);
    }
  }

  std::string project_wall_profile_name;
  std::string project_wall_kit_name;
  std::optional<zelda3::ExpandedEntityCatalog> expanded_catalog;
  const auto* manifest = manifest_override
                             ? &*manifest_override
                             : (project_ && project_->hack_manifest.loaded()
                                    ? &project_->hack_manifest
                                    : nullptr);
  RETURN_IF_ERROR(app::service::BindDungeonRenderProject(
      active_rom, project_, manifest,
      compiled == nullptr && !try_kit &&
          !parser.HasFlag("no-project-wall-kits"),
      req, expanded_catalog, project_wall_profile_name, project_wall_kit_name));

  std::optional<core::CompiledPlacementSymbols> placement_symbols;
  std::vector<oracle::placements::Placement> authored;
  if (parser.HasFlag("authored-placements")) {
    if (!compiled)
      return absl::FailedPreconditionError("Missing verified Build receipt");
    const auto& bytes = active_rom.vector();
    RETURN_IF_ERROR(
        core::CheckCompiledBuildBytes(*compiled, bytes.data(), bytes.size()));
    ASSIGN_OR_RETURN(placement_symbols,
                     core::ReadCompiledPlacementSymbols(*compiled));
    const auto& symbols = *placement_symbols;
    preview_inputs.emplace_back(std::filesystem::u8path(symbols.path));
    RETURN_IF_ERROR(RejectPreviewInputAliases(resolved_output, preview_inputs));
    if (bytes.size() != 0x400000 || bytes[0x8874] != 0x22 ||
        bytes[0x8878] != 0xea ||
        (bytes[0x8875] | bytes[0x8876] << 8 | bytes[0x8877] << 16) !=
            static_cast<int>(symbols.draw))
      return absl::FailedPreconditionError("Missing third-list placement hook");
    auto plan = oracle::placements::ReadPlacements(bytes, symbols.directory,
                                                   symbols.find);
    if (!plan.error.empty())
      return absl::DataLossError(plan.error);
    // Never use a fallback JSON definition for a cartridge-owned placement.
    expanded_catalog.emplace();
    RETURN_IF_ERROR(expanded_catalog->LoadFromRom(active_rom, manifest));
    req.expanded_catalog = &*expanded_catalog;
    req.expanded_object_records = true;
    for (auto& p : plan.records) {
      if (p.room != room_id)
        continue;
      RETURN_IF_ERROR(
          expanded_catalog->ResolveObjectForDraw(p.id, p.param).status());
      authored.push_back(std::move(p));
    }
    RETURN_IF_ERROR(app::service::SetAuthoredRoomPreview(authored, req));
  }
  const auto uncovered =
      oracle::placements::UpperStampsWithoutArt(authored, room_id);

  // Explicit Abyss models the pre-crystal HeaderGfx branch. Attach it to the
  // Abyss style view (matching DungeonAbyssGbcController::ApplyToRoom) so
  // Room::LoadRoomGraphics applies it as render-local rows only under
  // WallKitPreviewMode::kAuto and compiled profile 4.
  if (abyss_view && room_id == 0xAC && !try_kit &&
      req.abyss_style_preview != nullptr) {
    namespace rules = zelda3::room_preview_rules;
    ASSIGN_OR_RETURN(const auto meta, zelda3::LoadWallKitMetadata(active_rom));
    const auto header = rules::AbyssHeader(
        room_id, active_rom.vector(), meta,
        project_ ? project_->GetAbsolutePath(project_->code_folder) : "");
    if (header &&
        (meta || (req.project_wall_profile_fallback &&
                  req.project_wall_profile_fallback->profile_id == 4))) {
      auto local = std::make_shared<zelda3::abyss_gbc::StyleView>(
          *req.abyss_style_preview);
      local->header = header;
      req.abyss_style_preview = std::move(local);
    }
  }

  // One read-only report for the gallery, source resolver and expanded doors.
  nlohmann::json kit_report;
  const auto candidate = parser.GetString("kit-candidate");
  const auto proposed_door = parser.GetString("kit-door");
  if (candidate || proposed_door || parser.HasFlag("kit-inspect")) {
    if (!project_ || project_->code_folder.empty() ||
        !req.graphics_entrance_id || req.room_state ||
        req.object_stream_override || compiled || abyss_view)
      return absl::InvalidArgumentError(
          "Select a project and graphics entrance");
    const auto code = project_->GetAbsolutePath(project_->code_folder);
    ASSIGN_OR_RETURN(auto primary,
                     zelda3::ProjectWallKitResolver::LoadFromCodeFolder(code));
    ASSIGN_OR_RETURN(
        auto alternate,
        zelda3::ProjectWallKitResolver::LoadFromCodeFolder(code, true));
    ASSIGN_OR_RETURN(auto wkpm, zelda3::LoadWallKitMetadata(active_rom));
    kit_report = {{"compiled", wkpm.has_value()},
                  {"kits", nlohmann::json::array()},
                  {"profiles", nlohmann::json::array()},
                  {"doors", nlohmann::json::array()}};
    kit_report["gallery"] = nlohmann::json::object();
    const auto styles = zelda3::DungeonStyleManifest::LoadFromFile(
        std::filesystem::path(code) /
        "Dungeons/Data/wall_profiles/wall_profiles.json");
    const auto assets = core::CustomGfxManifest::Load(*project_);
    if (assets.ok()) {
      for (const auto& asset : assets->assets) {
        if (asset.category != "dungeon_kits" && asset.wall_kit_name.empty())
          continue;
        auto& match = kit_report["gallery"][asset.id];
        match = "";
        if (styles.ok()) {
          auto usage = zelda3::FindWallKitUsage(asset.id, *styles);
          if (usage.profile)
            match = usage.profile->name;
        }
      }
    }
    if (primary && alternate) {
      for (const auto& name : primary->ListKits()) {
        auto owner = primary->GraphicsSourceKitName(name);
        kit_report["kits"].push_back(
            {{"name", name}, {"owner", owner.ok() ? *owner : ""}});
      }
      for (const auto& name : primary->ListProfiles()) {
        kit_report["profiles"].push_back(
            {{"name", name},
             {"kit", primary->KitNameForProfile(name)},
             {"rooms", primary->RoomsForProfile(name)},
             {"abyss", alternate->RoomsForProfile(name)}});
      }
    }
    for (auto kind : zelda3::GetPlaceableDoorTypes()) {
      nlohmann::json faces = nlohmann::json::object();
      for (int d = 0; d < 4; ++d) {
        const auto face = static_cast<zelda3::DoorDirection>(d);
        if (zelda3::IsNonvisualDoorMarker(kind, face))
          continue;
        if ((kind == zelda3::DoorType::FancyDungeonExit ||
             kind == zelda3::DoorType::FancyDungeonExitLower) &&
            d != 1)
          continue;
        std::optional<uint16_t> offset;
        auto grid = zelda3::ResolvePlacedDoorTilePattern(
            &active_rom, face, kind, nullptr, false, false, &offset);
        if (grid.ok())
          faces[std::string(zelda3::GetDoorDirectionName(face))] =
              offset ? static_cast<int>(*offset) : -1;
      }
      kit_report["doors"].push_back(
          {{"type", static_cast<int>(kind)},
           {"name", std::string(zelda3::GetDoorTypeName(kind))},
           {"faces", faces},
           {"compiled", true},
           {"custom", false},
           {"portal", false}});
    }
    if (req.expanded_catalog) {
      for (const auto& [id, def] : req.expanded_catalog->doors()) {
        nlohmann::json faces = nlohmann::json::object();
        for (int d = 0; d < 4; ++d) {
          const auto face = static_cast<zelda3::DoorDirection>(d);
          if (def.composition && def.composition->SupportsFace(face))
            faces[std::string(zelda3::GetDoorDirectionName(face))] = -1;
        }
        kit_report["doors"].push_back(
            {{"type", id},
             {"name", def.display_name},
             {"slug", def.slug},
             {"base", static_cast<int>(def.base_behavior)},
             {"faces", faces},
             {"compiled", def.compiled_in_rom},
             {"custom", (def.flags & zelda3::kExpandedDoorFlagCustomGfx) != 0},
             {"portal",
              (def.flags & zelda3::kExpandedDoorFlagMinecartPortal) != 0}});
      }
    }
    if (candidate) {
      if (try_kit || wkpm || !primary)
        return absl::FailedPreconditionError(
            "Cannot replace compiled or missing profile");
      const bool profile = candidate->starts_with("profile:");
      if (!profile && !candidate->starts_with("kit:"))
        return absl::InvalidArgumentError("Unknown candidate kind");
      const auto name = candidate->substr(profile ? 8 : 4);
      if (profile && primary->ProfileNameForRoom(room_id) == name) {
        ASSIGN_OR_RETURN(req.project_wall_profile_fallback,
                         primary->ResolveForRoom(room_id, active_rom));
      } else if (profile) {
        ASSIGN_OR_RETURN(req.project_wall_profile_fallback,
                         primary->ResolveForProfile(name, active_rom));
      } else {
        ASSIGN_OR_RETURN(req.project_wall_profile_fallback,
                         primary->ResolveForKit(name, active_rom));
      }
      if (!req.project_wall_profile_fallback)
        return absl::NotFoundError("Kit assets unavailable");
      project_wall_profile_name =
          profile ? name : primary->ProfileNameForKit(name);
      project_wall_kit_name = profile ? primary->KitNameForProfile(name) : name;
      kit_report["candidate"] = *candidate;
    }
    if (proposed_door) {
      auto values = nlohmann::json::parse(*proposed_door, nullptr, false);
      if (!values.is_array() || values.size() != 5)
        return absl::InvalidArgumentError("Missing door selection");
      std::array<int, 5> fields{};
      for (int i = 0; i < 5; ++i) {
        if (!values[i].is_number_unsigned() || values[i] > 254)
          return absl::InvalidArgumentError("Invalid door selection");
        fields[i] = values[i].get<int>();
      }
      if (fields[2] > 3)
        return absl::InvalidArgumentError("Invalid door face");
      const auto face = static_cast<zelda3::DoorDirection>(fields[2]);
      bool compatible = false;
      for (const auto& item : kit_report["doors"]) {
        if (item["type"] == fields[4] && item["compiled"] == true &&
            item["faces"].contains(
                std::string(zelda3::GetDoorDirectionName(face))))
          compatible = true;
      }
      if (!compatible)
        return absl::FailedPreconditionError("Unsupported door face");
      req.preview_door = fields;
      kit_report["door"] = values;
    }
    req.require_drawn_objects = true;
  }
  std::unique_ptr<zelda3::RoomArtTrace> art;
  if (parser.HasFlag("object-art"))
    art = std::make_unique<zelda3::RoomArtTrace>();
  auto result_or = render_service.RenderDungeonRoom(req, art.get());
  if (!result_or.ok())
    return result_or.status();
  const auto& result = *result_or;
  if (!kit_report.is_null()) {
    if (candidate && !result.wall_kit_from_project)
      return absl::FailedPreconditionError("Kit fallback did not resolve");
    kit_report["offsets"] = nlohmann::json::array();
    kit_report["grand"] = false;
    if (result.wall_kit_profile && result.wall_kit_profile->door_frames) {
      const auto& frames = *result.wall_kit_profile->door_frames;
      for (const auto& [offset, words] : frames.door_patterns)
        if (words.size() == zelda3::DungeonWallKitMetadata::kDoorPatternWords)
          kit_report["offsets"].push_back(offset);
      const auto count = frames.grand_exit_s.size();
      kit_report["grand"] = count == 60 || count == 80;
    }
    formatter.AddRawJsonField("tablet_kit", kit_report.dump());
  }

  std::vector<zelda3::ProjectWallKitResolver::GraphicsRoute> routes;
  auto source_root = parser.GetString("kit-source-root");
  if (!source_root && project_ && !project_->code_folder.empty())
    source_root = project_->GetAbsolutePath(project_->code_folder);
  if (source_root && !abyss_view) {
    ASSIGN_OR_RETURN(
        auto resolver,
        zelda3::ProjectWallKitResolver::LoadFromCodeFolder(*source_root));
    if (resolver && resolver->HasRoom(room_id)) {
      auto kit = resolver->KitNameForRoom(room_id);
      if (!kit.empty()) {
        ASSIGN_OR_RETURN(routes, resolver->GraphicsRoutes(kit));
      }
    }
  }
  if (placement_symbols && result.project_objects_without_data > 0) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Room 0x%03X lacks data for %d project objects. Render without "
        "--authored-placements to inspect the omissions.",
        room_id, result.project_objects_without_data));
  }
  // Write PNG to disk.
  // Recheck identity after rendering, before opening a truncating stream. Use
  // the resolved path, not a caller-supplied parent symlink a second time.
  RETURN_IF_ERROR(resources::CheckRenderArtifact("--output", resolved_output,
                                                 invocation_context, project_));
  RETURN_IF_ERROR(RejectPreviewInputAliases(resolved_output, preview_inputs));
  std::ofstream out(resolved_output, std::ios::binary);
  if (!out) {
    return absl::InternalError(
        absl::StrFormat("Cannot open output file: %s", output_path));
  }
  out.write(reinterpret_cast<const char*>(result.png_data.data()),
            static_cast<std::streamsize>(result.png_data.size()));
  if (!out) {
    return absl::InternalError(
        absl::StrFormat("Write failed for: %s", output_path));
  }
  out.close();
  if (!out) {
    return absl::InternalError(
        absl::StrFormat("Close failed for: %s", output_path));
  }

  formatter.AddField("room_id", absl::StrFormat("0x%02X", room_id));
  formatter.AddField("output", output_path);
  if (art) {
    formatter.BeginObject("object_art");
    if (!art->final_words.empty()) {
      formatter.AddField("merge", art->merge);
      formatter.AddField(
          "finalWords",
          absl::Base64Escape(absl::string_view(
              reinterpret_cast<const char*>(art->final_words.data()),
              art->final_words.size())));
    }
    formatter.AddField("palette", result.resolved_palette_id);
    formatter.BeginArray("colors");
    for (const auto& row : art->colors)
      for (auto color : row)
        formatter.AddRawJsonArrayItem(std::to_string(color));
    formatter.EndArray();
    formatter.BeginArray("slots");
    for (const auto& slot : art->slots) {
      formatter.BeginObject();
      formatter.AddField("sheet", slot.sheet);
      formatter.AddField("world", slot.world);
      formatter.AddHexField("high", slot.high, 16);
      formatter.AddField("source",
                         absl::Base64Escape(absl::string_view(
                             reinterpret_cast<const char*>(slot.source.data()),
                             slot.source.size())));
      formatter.AddField("pixels",
                         absl::Base64Escape(absl::string_view(
                             reinterpret_cast<const char*>(slot.pixels.data()),
                             slot.pixels.size())));
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.BeginArray("placements");
    for (const auto& entry : art->placements) {
      formatter.BeginObject();
      formatter.AddField("id", entry.id);
      formatter.AddField("x", entry.x);
      formatter.AddField("y", entry.y);
      formatter.BeginArray("cells");
      for (auto cell : entry.cells)
        formatter.AddRawJsonArrayItem(std::to_string(cell));
      formatter.EndArray();
      formatter.BeginArray("words");
      for (auto [character, row] : entry.characters)
        formatter.AddRawJsonArrayItem(std::to_string(character | (row << 10)));
      formatter.EndArray();
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.AddField("width", result.width);
  formatter.AddField("height", result.height);
  formatter.AddField("size_bytes", static_cast<int>(result.png_data.size()));
  if ((overlay_flags & app::service::RenderOverlay::kSpriteArt) != 0) {
    formatter.BeginObject("sprite_art");
    formatter.AddField("evidence", "static_preview");
    formatter.BeginArray("placements");
    for (const auto& pose : result.sprite_art) {
      formatter.BeginObject();
      formatter.AddHexField("sprite_id", pose.id, 2);
      formatter.AddField("origin_x_px", pose.origin_x);
      formatter.AddField("origin_y_px", pose.origin_y);
      formatter.AddField("source", pose.source);
      formatter.AddField("status", pose.status);
      formatter.AddField("painted_pixels", pose.painted_pixels);
      if (!pose.reason.empty())
        formatter.AddField("reason", pose.reason);
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  if (annotation_file.has_value()) {
    formatter.AddField("annotations_file", annotation_file->string());
    formatter.AddField("annotations_drawn", annotations_drawn);
  }
  if (baseline != nullptr) {
    formatter.BeginObject("baseline_of");
    formatter.AddField("mode", baseline->scope);
    formatter.AddField("path", baseline->baseline_path);
    formatter.AddField("baseline_sha256", baseline->baseline_sha256);
    formatter.AddField("draft_sha256", baseline->draft_sha256);
    formatter.AddField("room_id", absl::StrFormat("0x%02X", baseline->room_id));
    formatter.AddField("changed_bytes",
                       static_cast<int>(baseline->changed_bytes));
    formatter.BeginArray("allowed_ranges");
    for (const auto& range : baseline->allowed_ranges) {
      formatter.BeginObject();
      formatter.AddField("begin", absl::StrFormat("0x%06X", range.begin));
      formatter.AddField("end", absl::StrFormat("0x%06X", range.end));
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  if (preview.has_value()) {
    formatter.BeginObject("object_plan");
    formatter.AddField("mode", "ram_only");
    if (catalog.companion) {
      formatter.AddField("catalog_compiled_rom_sha256",
                         catalog.companion->output_rom_sha256);
      formatter.AddField("catalog_build_receipt_sha256",
                         catalog.companion->receipt_sha256);
    }
    formatter.AddField("rom_sha256",
                       (*object_plan)["rom_sha256"].get<std::string>());
    formatter.AddField("source_stream_sha256", preview->source_stream_sha256);
    formatter.AddField("edit_count", preview->edit_count);
    formatter.AddField("objects_before", preview->objects_before);
    formatter.AddField("objects_after", preview->objects_after);
    AddPitMaskWarnings(preview->pit_mask_warnings, formatter);
    formatter.AddField("rom_file_written", false);
    formatter.EndObject();
  }
  if (room_state.has_value()) {
    formatter.BeginObject("room_state");
    AddRoomStateDefinitionFields(formatter, room_state->definition);
    formatter.AddField("manifest", room_state_inputs->manifest_path.string());
    formatter.AddField("state_root", room_state_inputs->root.string());
    formatter.AddField("mode", "ram_only");
    if (state_objects_match_saved.has_value()) {
      formatter.AddField("objects_match_saved", *state_objects_match_saved);
    }
    formatter.AddField("object_stream_bytes",
                       static_cast<int>(room_state->object_stream.size()));
    formatter.AddField("state_collision_cells", result.state_collision_cells);
    formatter.AddField("rom_file_written", false);
    formatter.EndObject();
  }
  if (result.has_water_classes) {
    formatter.BeginObject("water_cells");
    for (int cls = 0; cls < zelda3::kWaterCellClassCount; ++cls) {
      formatter.AddField(
          zelda3::WaterCellClassName(static_cast<zelda3::WaterCellClass>(cls)),
          result.water_cells[cls]);
    }
    formatter.EndObject();
  }
  if (try_kit.has_value()) {
    formatter.BeginObject("try_wall_kit");
    formatter.AddField("asset_id", try_kit->asset_id);
    formatter.AddField("pages", static_cast<int>(try_kit->pages.size()));
    formatter.AddField("words_applied", !req.wall_kit_class_words.empty());
    formatter.AddField("words_file",
                       try_kit->words_file.has_value()
                           ? try_kit->words_file->filename().string()
                           : std::string("none; room keeps its own words"));
    formatter.BeginArray("notes");
    for (const auto& note : result.wall_kit_notes) {
      formatter.AddArrayItem(note);
    }
    for (const auto& warning : try_kit->warnings) {
      formatter.AddArrayItem(warning);
    }
    formatter.EndArray();
    formatter.AddField("rom_file_written", false);
    formatter.EndObject();
  }
  if (abyss_view) {
    formatter.BeginObject("abyss_gbc");
    if (abyss_room_view.has_value()) {
      formatter.AddField("style", abyss_room_view->style_name);
      formatter.AddField("style_id", abyss_room_view->style_id);
      formatter.AddField("assigned", abyss_room_view->assigned);
      formatter.AddField("voter", abyss_room_view->voter);
      formatter.AddField("generated", abyss_room_view->generated);
      if (!abyss_room_view->generated) {
        formatter.AddField(
            "warning",
            absl::StrFormat(
                "coverage.json does not include room 0x%03X under style '%s'; "
                "regenerate Abyss GBC assets to match styles.json",
                room_id, abyss_room_view->style_name));
      }
      formatter.BeginArray("sheets_overridden");
      for (const auto& [sheet_id, pixels] :
           abyss_room_view->view.sheet_overrides) {
        formatter.AddArrayItem(absl::StrFormat("0x%02X", sheet_id));
      }
      formatter.EndArray();
      formatter.AddField(
          "palette_colors",
          static_cast<int>(abyss_room_view->view.palette.size()));
    } else {
      formatter.AddField("style", "none");
      formatter.AddField("unchanged", true);
    }
    formatter.EndObject();
  }
  if (req.entrance_id.has_value()) {
    formatter.AddHexField("entrance_id", *req.entrance_id, 2);
  }
  if (req.graphics_entrance_id.has_value()) {
    formatter.AddHexField("graphics_entrance_id", *req.graphics_entrance_id, 2);
  }
  if (compiled != nullptr) {
    formatter.BeginObject("compiled_build");
    resources::AddVerifiedBuildFields(formatter, *compiled);
    formatter.AddField("graphics_pixels", "compiled_rom");
    if (!project_->custom_objects_folder.empty()) {
      formatter.AddField("custom_objects_folder",
                         project_->custom_objects_folder);
      formatter.AddField("custom_object_assets", object_status);
    }
    formatter.AddField(
        "project_graphics_source",
        core::GfxSheetSource::Selected(*project_) ? "not_used" : "none");
    formatter.EndObject();
  }
  if (placement_symbols) {
    formatter.BeginObject("authored_placements");
    formatter.BeginArray("upper_stamps_without_authored_art");
    for (const auto& [cell, value] : uncovered) {
      formatter.BeginObject();
      formatter.AddField("x", cell % 64);
      formatter.AddField("y", cell / 64);
      formatter.AddHexField("value", value, 2);
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.AddField("symbols_sha256", placement_symbols->sha256);
    formatter.AddField("source", "Oracle_ExpandedObjPlacement_Rooms");
    formatter.BeginArray("records");
    for (const auto& p : authored) {
      formatter.BeginObject();
      formatter.AddField("ordinal", p.ordinal);
      formatter.AddHexField("record_snes", p.snes, 6);
      formatter.AddHexField("expanded_id", p.id, 3);
      formatter.AddField("x", p.x);
      formatter.AddField("y", p.y);
      formatter.AddField("param", p.param);
      formatter.AddField("flags", p.flags);
      formatter.AddField("width", p.width);
      formatter.AddField("height", p.height);
      formatter.BeginArray("upper_stamps");
      for (const auto& cell : p.writes) {
        formatter.BeginObject();
        formatter.AddField("x", cell.x);
        formatter.AddField("y", cell.y);
        formatter.AddHexField("value", cell.value, 2);
        formatter.EndObject();
      }
      formatter.EndArray();
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.AddHexField("main_blockset", result.main_blockset, 2);
  if (req.preview_header) {
    formatter.AddHexField("secondary_blockset", result.effective_blockset, 2);
    formatter.AddHexField("header_palette", req.preview_header->palette, 2);
  }
  if (result.resolved_animated_sheet >= 0) {
    formatter.AddHexField("animated_sheet", result.resolved_animated_sheet, 2);
  }
  formatter.AddField("animated_frame", result.animated_frame);
  if (req.animated_sheet.has_value()) {
    formatter.AddField("animated_sheet_override", true);
  }
  if (result.wall_kit_profile.has_value()) {
    const auto& wall_kit = *result.wall_kit_profile;
    formatter.BeginObject("wall_kit_profile");
    formatter.AddField("profile_id", static_cast<int>(wall_kit.profile_id));
    if (!project_wall_profile_name.empty()) {
      formatter.AddField("profile_name", project_wall_profile_name);
    }
    if (!project_wall_kit_name.empty()) {
      formatter.AddField("kit_name", project_wall_kit_name);
    }
    if (wall_kit.blockset != zelda3::DungeonWallKitMetadata::kNoOverride) {
      formatter.AddHexField("blockset_override", wall_kit.blockset, 2);
    }
    if (wall_kit.palette != zelda3::DungeonWallKitMetadata::kNoOverride) {
      formatter.AddHexField("palette_override", wall_kit.palette, 2);
    }
    if (wall_kit.sync_style != 0) {
      formatter.AddHexField("sync_style", wall_kit.sync_style, 2);
    }
    formatter.AddHexField("slot6_high_palette_mask",
                          wall_kit.slot6_high_palette, 16);
    formatter.AddField("class_word_overrides",
                       static_cast<int>(wall_kit.class_words.size()));
    formatter.AddField("sheet_overrides",
                       static_cast<int>(wall_kit.sheet_overrides.size()));
    formatter.AddField("sheet_window_remaps",
                       static_cast<int>(wall_kit.sheet_window_remaps.size()));
    formatter.AddField(
        "expanded_palette",
        wall_kit.expanded_palette_words.size() ==
            zelda3::DungeonWallKitMetadata::kExpandedPaletteWordCount);
    formatter.EndObject();
  }
  const bool has_wall_kit = result.wall_kit_profile.has_value();
  const bool legacy_patterns_configured =
      (project_ != nullptr && !project_->dungeon_tile_patterns.empty()) ||
      result.legacy_tile_patterns_configured;
  const bool legacy_patterns_active = result.legacy_tile_patterns_active;
  const bool legacy_tile_patterns_override_detected =
      has_wall_kit && legacy_patterns_active;
  std::string wall_profile_source = "vanilla";
  if (has_wall_kit) {
    if (result.wall_kit_from_project) {
      wall_profile_source = legacy_patterns_active
                                ? "project_wall_kit_with_legacy_tile_patterns"
                                : "project_wall_kit";
    } else {
      wall_profile_source = legacy_patterns_active
                                ? "compiled_wall_kit_with_legacy_tile_patterns"
                                : "compiled_wall_kit";
    }
  } else if (legacy_patterns_active) {
    wall_profile_source = "legacy_tile_patterns";
  }
  formatter.AddField("wall_profile_source", wall_profile_source);
  formatter.AddField("legacy_tile_patterns_override_detected",
                     legacy_tile_patterns_override_detected);
  formatter.AddField("legacy_tile_patterns_configured",
                     legacy_patterns_configured);
  formatter.AddField("legacy_tile_patterns_ignored",
                     result.legacy_tile_patterns_ignored);
  if (!result.main_blockset_source.empty()) {
    formatter.AddField("main_blockset_source", result.main_blockset_source);
  }
  if (project_ != nullptr && !project_->custom_objects_folder.empty()) {
    formatter.AddField("custom_objects_folder",
                       project_->custom_objects_folder);
    formatter.AddField("custom_object_assets", object_status);
  }
  AddDefaultEntranceReport(formatter, game_data, room_id);
  int entrance =
      req.graphics_entrance_id.value_or(req.entrance_id.value_or(-1));
  if (!req.graphics_entrance_id && !req.entrance_id &&
      room_id < game_data.room_default_entrances.size())
    entrance = game_data.room_default_entrances[room_id].entrance_id;
  if (entrance >= 0) {
    auto maps = zelda3::ReadEntrancePlacementMaps(active_rom);
    formatter.AddField("entrance_placement", !maps.ok() ? "unknown"
                                             : maps->contains(entrance)
                                                 ? "overworld_placed"
                                                 : "table_record_only");
    if (maps.ok() && maps->contains(entrance)) {
      formatter.BeginArray("overworld_placements");
      for (int map : maps->at(entrance)) {
        formatter.BeginObject();
        formatter.AddHexField("map", map, 2);
        formatter.EndObject();
      }
      formatter.EndArray();
    }
    formatter.AddField("controller_traversal", "unverified");
  }
  formatter.AddField("project_objects_without_data",
                     result.project_objects_without_data);
  if (result.project_objects_without_data > 0) {
    formatter.AddField(
        "warning",
        "Room objects are missing project data. Check --project-context, "
        "the custom objects folder, and the project's object mappings.");
  }
  formatter.BeginArray("slots");
  for (size_t slot = 0; slot < result.graphics_sheets.size(); ++slot) {
    formatter.BeginObject();
    formatter.AddField("slot", static_cast<int>(slot));
    const auto installed = result.graphics_sheets[slot];
    formatter.AddHexField("sheet", installed, 2);
    // Kit routes describe the shared binding. Report a room-specific
    // replacement separately so the base asset isn't mistaken for the donor.
    if (!abyss_view && result.wall_kit_profile &&
        result.wall_kit_profile->primary_world_override) {
      const auto& patch = *result.wall_kit_profile->primary_world_override;
      if (auto it = patch.sheets.find(installed);
          patch.room_id == room_id && it != patch.sheets.end()) {
        const auto& pixels = it->second;
        formatter.AddField(
            "room_sheet_pixels_sha256",
            core::ComputeSourceArtifactSha256(std::string_view(
                reinterpret_cast<const char*>(pixels.data()), pixels.size())));
      }
    }
    if (!routes.empty() && slot < 8) {
      formatter.BeginArray("kit_routes");
      for (const auto& route : routes) {
        if (route.slot != static_cast<int>(slot) &&
            !(route.slot < 0 && route.expected_sheet == installed))
          continue;
        formatter.BeginObject();
        formatter.AddField("asset", route.asset);
        formatter.AddField("global_bg_sheet", route.global_bg_sheet);
        if (route.source_sheet >= 0)
          formatter.AddHexField("source_sheet", route.source_sheet, 2);
        if (route.expected_sheet >= 0)
          formatter.AddHexField("expects_sheet", route.expected_sheet, 2);
        if (route.target_sheet >= 0)
          formatter.AddHexField("remap_target", route.target_sheet, 2);
        if (route.world >= 0)
          formatter.AddField("remap_world", route.world);
        formatter.AddField(
            "binding", route.expected_sheet == installed ? "bound" : "unbound");
        formatter.EndObject();
      }
      formatter.EndArray();
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
