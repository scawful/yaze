#include "cli/handlers/game/dungeon_wall_profile_commands.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "app/service/render_service.h"
#include "cli/service/resources/command_context.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "rom/rom.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_spawn_point.h"
#include "zelda3/dungeon/dungeon_wall_joint_inspector.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/dungeon_wall_profile.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/game_data.h"

namespace yaze::cli::handlers {
namespace {

absl::StatusOr<std::pair<int, int>> ParseTileCoordinates(
    const std::string& raw) {
  std::vector<std::string> parts = absl::StrSplit(raw, ',');
  if (parts.size() != 2 || parts[0].empty() || parts[1].empty()) {
    return absl::InvalidArgumentError(
        "--tile must be in x,y format (0..63,0..63)");
  }
  int x = -1;
  int y = -1;
  if (!absl::SimpleAtoi(parts[0], &x) || !absl::SimpleAtoi(parts[1], &y)) {
    return absl::InvalidArgumentError(
        "--tile coordinates must be integers (0..63,0..63)");
  }
  if (x < 0 || x >= 64 || y < 0 || y >= 64) {
    return absl::OutOfRangeError("--tile coordinates must be in 0..63");
  }
  return std::make_pair(x, y);
}

absl::StatusOr<zelda3::WallJointLayerFilter> ParseLayerFilter(
    const std::optional<std::string>& raw) {
  if (!raw.has_value()) {
    return zelda3::WallJointLayerFilter::kAuto;
  }
  if (*raw == "auto") {
    return zelda3::WallJointLayerFilter::kAuto;
  }
  if (*raw == "bg1") {
    return zelda3::WallJointLayerFilter::kBg1;
  }
  if (*raw == "bg2") {
    return zelda3::WallJointLayerFilter::kBg2;
  }
  return absl::InvalidArgumentError("--layer must be one of: auto, bg1, bg2");
}

absl::StatusOr<zelda3::WallProfileContext> ParseContext(
    const resources::ArgumentParser& parser, int max_room_count) {
  zelda3::WallProfileContext context;
  ASSIGN_OR_RETURN(context.room, parser.GetInt("room"));
  if (parser.GetString("world")) {
    int world;
    ASSIGN_OR_RETURN(world, parser.GetInt("world"));
    context.world = world;
  }
  if (parser.GetString("entrance")) {
    int entrance;
    ASSIGN_OR_RETURN(entrance, parser.GetInt("entrance"));
    context.entrance = entrance;
  }
  if (parser.GetString("graphics-entrance")) {
    int g_entrance;
    ASSIGN_OR_RETURN(g_entrance, parser.GetInt("graphics-entrance"));
    if (g_entrance < 0 || g_entrance >= zelda3::kMaxRegularDungeonEntrances) {
      return absl::InvalidArgumentError(
          "Wall profile graphics-entrance is out of range");
    }
  }
  if (context.room < 0 || context.room >= max_room_count ||
      (context.world && (*context.world < 0 || *context.world > 1))) {
    return absl::InvalidArgumentError("Wall profile context is out of range");
  }
  if (context.entrance) {
    // Expanded layouts address 0x00-0xFF; legacy stays at 0x00-0x84.
    const int limit = zelda3::kMaxRegularDungeonEntrances;
    if (*context.entrance < 0 || *context.entrance >= limit) {
      return absl::InvalidArgumentError("Wall profile context is out of range");
    }
  }
  return context;
}

absl::Status RequireMissing(const std::filesystem::path& path) {
  std::error_code error;
  const auto status = std::filesystem::symlink_status(path, error);
  if (error && error != std::errc::no_such_file_or_directory) {
    return absl::FailedPreconditionError("Cannot inspect artifact output: " +
                                         path.string());
  }
  if (std::filesystem::exists(status) || std::filesystem::is_symlink(status)) {
    return absl::AlreadyExistsError("Artifact output must be a fresh file: " +
                                    path.string());
  }
  return absl::OkStatus();
}

absl::Status ProtectOutput(
    const std::filesystem::path& output,
    const resources::CommandInvocationContext& invocation,
    const std::vector<std::filesystem::path>& inputs,
    const char* option_name = "--output") {
  RETURN_IF_ERROR(
      resources::RejectArtifactRomAliases(option_name, output, invocation));
  for (const auto& input : inputs) {
    if (input.empty()) {
      continue;
    }
    bool alias;
    ASSIGN_OR_RETURN(alias, resources::PathsAlias(output, input));
    if (alias) {
      return absl::InvalidArgumentError(
          "Artifact output aliases a protected input: " + input.string());
    }
  }
  return absl::OkStatus();
}

std::string PreviewAsm(const zelda3::DungeonTilePatterns& patterns) {
  std::string result =
      "; Generated wall-profile PREVIEW overlay; not a room-scoped ROM patch.\n"
      "lorom\n";
  std::optional<uint32_t> previous;
  for (const auto& [pc, word] : patterns.words) {
    if (!previous || pc != *previous + 2) {
      result += absl::StrFormat("org $%06X\n", pc + 0x8000);
    }
    result += absl::StrFormat("  dw $%04X\n", word);
    previous = pc;
  }
  return result;
}

void DrawRectOutline(std::vector<uint8_t>& rgba, int img_w, int img_h, int x0,
                     int y0, int x1, int y1, int thickness, uint8_t r,
                     uint8_t g, uint8_t b, uint8_t a) {
  for (int t = 0; t < thickness; ++t) {
    const int bx0 = std::max(0, x0 + t);
    const int by0 = std::max(0, y0 + t);
    const int bx1 = std::min(img_w - 1, x1 - 1 - t);
    const int by1 = std::min(img_h - 1, y1 - 1 - t);
    if (bx0 > bx1 || by0 > by1) {
      break;
    }
    auto plot = [&](int px, int py) {
      const size_t off = (static_cast<size_t>(py) * img_w + px) * 4;
      rgba[off + 0] = r;
      rgba[off + 1] = g;
      rgba[off + 2] = b;
      rgba[off + 3] = a;
    };
    for (int px = bx0; px <= bx1; ++px) {
      plot(px, by0);
      plot(px, by1);
    }
    for (int py = by0; py <= by1; ++py) {
      plot(bx0, py);
      plot(bx1, py);
    }
  }
}

void AddDecodedWordFields(resources::OutputFormatter& formatter,
                          const zelda3::WallJointDecodedWord& word) {
  formatter.AddField("word", static_cast<int>(word.word));
  formatter.AddField("word_hex", absl::StrFormat("$%04X", word.word));
  formatter.AddField("tile_id", static_cast<int>(word.tile_id));
  formatter.AddField("tile_id_hex", absl::StrFormat("$%03X", word.tile_id));
  formatter.AddField("palette", static_cast<int>(word.palette));
  formatter.AddField("priority", word.priority);
  formatter.AddField("h_flip", word.h_flip);
  formatter.AddField("v_flip", word.v_flip);
  formatter.AddField("vram_slot", word.vram_slot);
  formatter.AddField("tile_in_sheet", word.tile_in_sheet);
  formatter.AddField("in_bg_sheet_range", word.in_bg_sheet_range);
}

void AddWriterFields(resources::OutputFormatter& formatter,
                     const zelda3::WallJointWriterEntry& w) {
  formatter.AddField("draw_order", w.draw_order);
  formatter.AddField("source_kind", w.source_kind);
  formatter.AddField("list_index", w.list_index);
  formatter.AddField("object_index", w.object_index);
  formatter.AddField("door_index", w.door_index);
  formatter.AddField("object_id", w.object_id);
  if (w.object_id >= 0) {
    formatter.AddField("object_id_hex", absl::StrFormat("$%03X", w.object_id));
  }
  formatter.AddField("door_type", w.door_type);
  formatter.AddField("door_direction", w.door_direction);
  formatter.AddField("door_name", w.door_name);
  formatter.AddField("object_x", w.object_x);
  formatter.AddField("object_y", w.object_y);
  formatter.AddField("object_size", w.object_size);
  formatter.AddField("target_layer", w.target_layer);
  formatter.BeginObject("tile");
  AddDecodedWordFields(formatter, w.tile);
  formatter.EndObject();
  if (w.pattern_col.has_value()) {
    formatter.AddField("pattern_col", *w.pattern_col);
  }
  if (w.pattern_row.has_value()) {
    formatter.AddField("pattern_row", *w.pattern_row);
  }
  if (w.pattern_index.has_value()) {
    formatter.AddField("pattern_index", *w.pattern_index);
  }
  if (w.pattern_pc_address.has_value()) {
    formatter.AddField("pattern_pc_address",
                       static_cast<uint64_t>(*w.pattern_pc_address));
    formatter.AddField("pattern_pc_hex",
                       absl::StrFormat("$%06X", *w.pattern_pc_address));
  }
  formatter.AddField("class_label", w.class_label);
  formatter.AddField("role_group", w.role_group);
  formatter.AddField("provenance",
                     zelda3::WallJointProvenanceName(w.provenance));
  formatter.AddField("inherited", w.inherited);
  formatter.AddField("unmodeled", w.unmodeled);
  formatter.AddField("unmodeled_reason", w.unmodeled_reason);
  formatter.AddField("overwritten_same_layer", w.overwritten_same_layer);
  formatter.AddField("is_final_bg_writer", w.is_final_bg_writer);
}

absl::Status WriteCropArtifact(
    Rom* rom, zelda3::GameData* game_data, project::YazeProject* active_project,
    int room_id, int tile_x, int tile_y, int radius,
    std::optional<int> entrance_id, std::optional<int> graphics_entrance_id,
    bool ignore_legacy_patterns,
    const resources::CommandInvocationContext& invocation,
    const std::filesystem::path& resolved_destination,
    const std::string& raw_output,
    const std::vector<std::filesystem::path>& protected_inputs) {
  RETURN_IF_ERROR(ProtectOutput(resolved_destination, invocation,
                                protected_inputs, "--crop-out"));
  RETURN_IF_ERROR(RequireMissing(raw_output));
  RETURN_IF_ERROR(RequireMissing(resolved_destination));

  app::service::RenderService render_service(rom, game_data);
  app::service::RenderRequest req;
  req.room_id = room_id;
  req.overlay_flags = app::service::RenderOverlay::kNone;
  req.scale = 1.0f;
  req.entrance_id = entrance_id;
  req.graphics_entrance_id = graphics_entrance_id;
  req.ignore_legacy_tile_patterns = ignore_legacy_patterns;

  ASSIGN_OR_RETURN(const auto compiled_meta, zelda3::LoadWallKitMetadata(*rom));
  if (!compiled_meta.has_value() && active_project != nullptr &&
      !active_project->code_folder.empty()) {
    const auto code_folder =
        active_project->GetAbsolutePath(active_project->code_folder);
    ASSIGN_OR_RETURN(
        auto resolver,
        zelda3::ProjectWallKitResolver::LoadFromCodeFolder(code_folder));
    if (resolver.has_value() && resolver->HasRoom(room_id)) {
      ASSIGN_OR_RETURN(req.project_wall_profile_fallback,
                       resolver->ResolveForRoom(room_id, *rom));
    }
  }

  ASSIGN_OR_RETURN(const auto render, render_service.RenderDungeonRoom(req));
  ASSIGN_OR_RETURN(const auto decoded, util::DecodePng(render.png_data));
  if (decoded.width <= 0 || decoded.height <= 0 ||
      decoded.rgba.size() <
          static_cast<size_t>(decoded.width * decoded.height * 4)) {
    return absl::InternalError("Decoded room render is invalid");
  }

  const int crop_r = std::max(4, radius);
  const int min_tx = std::max(0, tile_x - crop_r);
  const int max_tx = std::min(63, tile_x + crop_r);
  const int min_ty = std::max(0, tile_y - crop_r);
  const int max_ty = std::min(63, tile_y + crop_r);

  const int src_x0 = min_tx * 8;
  const int src_y0 = min_ty * 8;
  const int src_w = std::min(decoded.width - src_x0, (max_tx - min_tx + 1) * 8);
  const int src_h =
      std::min(decoded.height - src_y0, (max_ty - min_ty + 1) * 8);
  if (src_w <= 0 || src_h <= 0) {
    return absl::InternalError("Crop rectangle is empty");
  }

  constexpr int kZoom = 4;
  const int out_w = src_w * kZoom;
  const int out_h = src_h * kZoom;
  std::vector<uint8_t> zoom_rgba(static_cast<size_t>(out_w) * out_h * 4, 255);
  for (int sy = 0; sy < src_h; ++sy) {
    for (int sx = 0; sx < src_w; ++sx) {
      const size_t src_off =
          (static_cast<size_t>(src_y0 + sy) * decoded.width + (src_x0 + sx)) *
          4;
      for (int zy = 0; zy < kZoom; ++zy) {
        for (int zx = 0; zx < kZoom; ++zx) {
          const size_t dst_off = (static_cast<size_t>(sy * kZoom + zy) * out_w +
                                  (sx * kZoom + zx)) *
                                 4;
          zoom_rgba[dst_off + 0] = decoded.rgba[src_off + 0];
          zoom_rgba[dst_off + 1] = decoded.rgba[src_off + 1];
          zoom_rgba[dst_off + 2] = decoded.rgba[src_off + 2];
          zoom_rgba[dst_off + 3] = decoded.rgba[src_off + 3];
        }
      }
    }
  }

  if (radius > 0) {
    const int n_min_tx = std::max(min_tx, tile_x - radius);
    const int n_max_tx = std::min(max_tx, tile_x + radius);
    const int n_min_ty = std::max(min_ty, tile_y - radius);
    const int n_max_ty = std::min(max_ty, tile_y + radius);
    DrawRectOutline(zoom_rgba, out_w, out_h, (n_min_tx - min_tx) * 8 * kZoom,
                    (n_min_ty - min_ty) * 8 * kZoom,
                    (n_max_tx - min_tx + 1) * 8 * kZoom,
                    (n_max_ty - min_ty + 1) * 8 * kZoom, 1, 80, 220, 255, 255);
  }

  const int tx0 = (tile_x - min_tx) * 8 * kZoom;
  const int ty0 = (tile_y - min_ty) * 8 * kZoom;
  const int tx1 = tx0 + 8 * kZoom;
  const int ty1 = ty0 + 8 * kZoom;
  DrawRectOutline(zoom_rgba, out_w, out_h, tx0, ty0, tx1, ty1, 1, 16, 16, 16,
                  255);
  DrawRectOutline(zoom_rgba, out_w, out_h, tx0 + 1, ty0 + 1, tx1 - 1, ty1 - 1,
                  2, 255, 204, 0, 255);

  ASSIGN_OR_RETURN(const auto png_bytes,
                   util::EncodeRgbaPng(out_w, out_h, zoom_rgba));

  RETURN_IF_ERROR(ProtectOutput(resolved_destination, invocation,
                                protected_inputs, "--crop-out"));
  RETURN_IF_ERROR(RequireMissing(resolved_destination));
  if (resolved_destination.has_parent_path()) {
    std::error_code dir_ec;
    std::filesystem::create_directories(resolved_destination.parent_path(),
                                        dir_ec);
    if (dir_ec) {
      return absl::PermissionDeniedError(
          "Cannot create directory for crop PNG: " + dir_ec.message());
    }
  }
  std::ofstream out(resolved_destination, std::ios::binary);
  if (!out) {
    return absl::InternalError(
        absl::StrFormat("Cannot open crop PNG output: %s", raw_output));
  }
  out.write(reinterpret_cast<const char*>(png_bytes.data()),
            static_cast<std::streamsize>(png_bytes.size()));
  out.close();
  if (!out) {
    return absl::InternalError(
        absl::StrFormat("Failed writing crop PNG output: %s", raw_output));
  }
  return absl::OkStatus();
}

}  // namespace

bool DungeonWallProfileCommandHandler::RequiresRomForArgs(
    const resources::ArgumentParser& parser) const {
  return !(parser.GetString("project").has_value() &&
           !parser.GetString("rom").has_value() && !parser.HasFlag("mock-rom"));
}

resources::CommandHandler::Descriptor
DungeonWallProfileCommandHandler::Describe() const {
  Descriptor descriptor;
  descriptor.display_name = "Dungeon Wall Profile";
  descriptor.summary =
      "Validate and resolve a strict room-selected wall profile, or inspect a "
      "rendered 8x8 wall joint (--tile=x,y) read-only without mutating ROM or "
      "project files.";
  descriptor.entries = {
      {"--source",
       "Version-1 wall profile JSON collection (required without --tile)", ""},
      {"--room", "Room ID 0..0x127 (decimal or 0x-prefixed)", ""},
      {"--world", "Optional explicit world 0 or 1", ""},
      {"--entrance",
       "Optional explicit entrance 0..0x84 (decimal or 0x-prefixed)", ""},
      {"--graphics-entrance",
       "Optional inherited graphics entrance ID (decimal or 0x-prefixed)", ""},
      {"--legacy-source", "Literal legacy ASM; defaults to project descriptor",
       ""},
      {"--ignore-legacy-tile-patterns",
       "Ignore project dungeon_tile_patterns instead of merging legacy words",
       ""},
      {"--output", "Optional fresh preview ASM artifact; never overwritten",
       ""},
      {"--tile",
       "Inspect joint at 8x8 tile coordinates x,y (0..63,0..63); enables "
       "read-only joint-inspector JSON mode",
       ""},
      {"--layer", "Joint layer filter: auto (default), bg1, or bg2", ""},
      {"--radius", "Surrounding cell radius 0..8 around --tile (default 0)",
       ""},
      {"--project",
       "Optional .yaze project or .yazeproj bundle path for ROM and wall-kit "
       "resolution",
       ""},
      {"--contact-library",
       "Measured stair contact library JSON for the selected cell", ""},
      {"--no-usage-scan",
       "Skip cross-room character usage scan in joint-inspector mode", ""},
      {"--crop-out",
       "Optional fresh zoomed PNG crop artifact highlighting --tile "
       "neighborhood",
       ""},
  };
  return descriptor;
}

absl::Status DungeonWallProfileCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const bool joint_mode =
      parser.GetString("tile").has_value() || parser.HasFlag("tile");
  if (parser.HasFlag("contact-library") &&
      (!joint_mode || parser.GetString("contact-library").value_or("").empty()))
    return absl::InvalidArgumentError(
        "--contact-library requires a path and --tile=x,y");
  if (joint_mode) {
    RETURN_IF_ERROR(parser.RequireArgs({"room", "tile"}));
  } else {
    RETURN_IF_ERROR(parser.RequireArgs({"source", "room"}));
  }
  for (const auto* field : {"source", "room", "world", "entrance",
                            "graphics-entrance", "legacy-source", "output",
                            "tile", "layer", "radius", "project", "crop-out"}) {
    if (const auto value = parser.GetString(field); value && value->empty()) {
      return absl::InvalidArgumentError(std::string("--") + field +
                                        " cannot be empty");
    }
  }
  if (parser.HasExplicitValue("ignore-legacy-tile-patterns")) {
    return absl::InvalidArgumentError(
        "--ignore-legacy-tile-patterns does not take a value");
  }
  if (parser.HasExplicitValue("no-usage-scan")) {
    return absl::InvalidArgumentError("--no-usage-scan does not take a value");
  }
  if (parser.HasFlag("ignore-legacy-tile-patterns") &&
      (parser.GetString("legacy-source").has_value() ||
       parser.HasFlag("legacy-source"))) {
    return absl::InvalidArgumentError(
        "--legacy-source and --ignore-legacy-tile-patterns are mutually "
        "exclusive");
  }
  if (parser.GetString("entrance").has_value() &&
      parser.GetString("graphics-entrance").has_value()) {
    return absl::InvalidArgumentError(
        "--entrance and --graphics-entrance are mutually exclusive");
  }
  if (joint_mode) {
    ASSIGN_OR_RETURN(const auto tile_xy,
                     ParseTileCoordinates(*parser.GetString("tile")));
    (void)tile_xy;
    RETURN_IF_ERROR(ParseLayerFilter(parser.GetString("layer")).status());
    if (parser.GetString("radius").has_value()) {
      ASSIGN_OR_RETURN(const int radius, parser.GetInt("radius"));
      if (radius < 0 || radius > 8) {
        return absl::OutOfRangeError("--radius must be in 0..8");
      }
    }
  }
  return ParseContext(parser, zelda3::kMaxExpandedDungeonRooms).status();
}

absl::Status DungeonWallProfileCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext context;
  if (rom != nullptr && !rom->filename().empty()) {
    context.source_rom_path = rom->filename();
    context.active_rom_path = rom->filename();
  }
  return ExecuteWithContext(rom, parser, formatter, context);
}

absl::Status DungeonWallProfileCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation) {
  RETURN_IF_ERROR(ValidateArgs(parser));

  // Optional --project resolution when --project-context was not used (or when
  // --project provides the ROM path directly).
  std::optional<resources::CommandContext> local_cmd_context;
  resources::CommandInvocationContext local_invocation = invocation;
  Rom* active_rom = rom;
  project::YazeProject* active_project = project_;

  if (const auto proj_arg = parser.GetString("project");
      proj_arg.has_value() &&
      (active_rom == nullptr || active_project == nullptr)) {
    std::string resolved_rom_path;
    if (active_rom == nullptr) {
      project::YazeProject probe_project;
      RETURN_IF_ERROR(probe_project.Open(*proj_arg));
      if (probe_project.rom_filename.empty()) {
        return absl::FailedPreconditionError(
            "Project does not specify rom_filename and no --rom was given");
      }
      resolved_rom_path =
          probe_project.GetAbsolutePath(probe_project.rom_filename);
    }

    resources::CommandContext::Config cfg;
    cfg.project_context_path = *proj_arg;
    cfg.ignore_legacy_tile_patterns =
        parser.HasFlag("ignore-legacy-tile-patterns");
    if (active_rom != nullptr && active_rom->is_loaded()) {
      cfg.external_rom_context = active_rom;
    } else {
      cfg.rom_path = resolved_rom_path;
    }
    local_cmd_context.emplace(cfg);
    ASSIGN_OR_RETURN(active_rom, local_cmd_context->GetRom());
    active_project = local_cmd_context->GetProjectContext();
    if (!active_rom->filename().empty()) {
      std::error_code ec;
      const auto canonical_rom =
          std::filesystem::weakly_canonical(active_rom->filename(), ec);
      const auto id =
          ec ? std::filesystem::path(active_rom->filename()) : canonical_rom;
      if (!local_invocation.source_rom_path.has_value()) {
        local_invocation.source_rom_path = id;
      }
      if (!local_invocation.active_rom_path.has_value()) {
        local_invocation.active_rom_path = id;
      }
    }
  }

  const int max_room_count =
      (active_rom != nullptr && active_rom->is_loaded())
          ? zelda3::ResolveRoomCount(active_rom->vector())
          : zelda3::kLegacyDungeonRoomCount;
  zelda3::WallProfileContext context;
  ASSIGN_OR_RETURN(context, ParseContext(parser, max_room_count));

  if (const auto tile_arg = parser.GetString("tile"); tile_arg.has_value()) {
    if (active_rom == nullptr || !active_rom->is_loaded()) {
      return absl::FailedPreconditionError(
          "Joint inspection requires a loaded ROM (--rom or --project)");
    }
    ASSIGN_OR_RETURN(const auto tile_xy, ParseTileCoordinates(*tile_arg));
    ASSIGN_OR_RETURN(const auto layer_filter,
                     ParseLayerFilter(parser.GetString("layer")));
    int radius = 0;
    if (parser.GetString("radius").has_value()) {
      ASSIGN_OR_RETURN(radius, parser.GetInt("radius"));
    }
    std::optional<int> graphics_entrance;
    if (parser.GetString("graphics-entrance").has_value()) {
      ASSIGN_OR_RETURN(graphics_entrance, parser.GetInt("graphics-entrance"));
    }
    const bool ignore_legacy = parser.HasFlag("ignore-legacy-tile-patterns");

    zelda3::DungeonTilePatterns explicit_legacy;
    const zelda3::DungeonTilePatterns* legacy_ptr = nullptr;
    std::optional<std::string> legacy_path = parser.GetString("legacy-source");
    if (!ignore_legacy && !legacy_path.has_value() &&
        active_project != nullptr &&
        !active_project->dungeon_tile_patterns.empty()) {
      legacy_path = active_project->GetAbsolutePath(
          active_project->dungeon_tile_patterns);
    }
    if (legacy_path.has_value() && !legacy_path->empty()) {
      auto loaded_pat = zelda3::LoadDungeonTilePatterns(*legacy_path);
      if (loaded_pat.ok()) {
        explicit_legacy = std::move(*loaded_pat);
        legacy_ptr = &explicit_legacy;
      }
    }

    // Load GameData with project GFX sheet layout when available so expanded
    // custom sheets and blocks resolve identically to RenderService / UI.
    zelda3::GameData game_data;
    bool has_game_data = false;
    {
      zelda3::LoadOptions load_options;
      if (local_invocation.compiled_build != nullptr) {
        load_options.expand_rom = false;
      }
      if (active_project != nullptr) {
        auto layout_or =
            local_invocation.compiled_build != nullptr
                ? core::ResolveGfxSheetLayout(*active_rom, *active_project,
                                              *local_invocation.compiled_build)
                : core::ResolveGfxSheetLayout(*active_rom, *active_project);
        if (layout_or.ok() && layout_or->explicit_layout) {
          load_options.gfx_sheet_layout = std::move(*layout_or);
        }
      }
      if (zelda3::LoadGameData(*active_rom, game_data, load_options).ok() &&
          !game_data.main_blockset_ids.empty()) {
        has_game_data = true;
      }
    }

    std::filesystem::path code_folder;
    if (active_project != nullptr && !active_project->code_folder.empty()) {
      code_folder =
          active_project->GetAbsolutePath(active_project->code_folder);
    }

    std::optional<std::string> crop_out = parser.GetString("crop-out");
    std::optional<std::filesystem::path> resolved_crop_out;
    std::vector<std::filesystem::path> protected_inputs;
    if (active_project != nullptr && !active_project->filepath.empty()) {
      protected_inputs.push_back(active_project->filepath);
    }
    if (legacy_path.has_value()) {
      protected_inputs.push_back(*legacy_path);
    }
    if (crop_out.has_value()) {
      ASSIGN_OR_RETURN(resolved_crop_out,
                       resources::ResolveStableArtifactPath(*crop_out));
      RETURN_IF_ERROR(ProtectOutput(*resolved_crop_out, local_invocation,
                                    protected_inputs, "--crop-out"));
      RETURN_IF_ERROR(RequireMissing(*crop_out));
      RETURN_IF_ERROR(RequireMissing(*resolved_crop_out));
    }

    zelda3::WallJointInspectRequest inspect_req;
    inspect_req.rom = active_rom;
    inspect_req.game_data = has_game_data ? &game_data : nullptr;
    inspect_req.room_id = context.room;
    inspect_req.tile_x = tile_xy.first;
    inspect_req.tile_y = tile_xy.second;
    inspect_req.layer = layer_filter;
    inspect_req.entrance_id = context.entrance;
    inspect_req.graphics_entrance_id = graphics_entrance;
    inspect_req.code_folder = code_folder;
    if (auto library = parser.GetString("contact-library")) {
      inspect_req.contact_library = *library;
      protected_inputs.emplace_back(*library);
    }
    inspect_req.legacy_patterns = legacy_ptr;
    inspect_req.ignore_legacy_tile_patterns = ignore_legacy;
    inspect_req.neighborhood_radius = radius;
    inspect_req.scan_character_usage = !parser.HasFlag("no-usage-scan");

    ASSIGN_OR_RETURN(const auto res, zelda3::InspectWallJoint(inspect_req));

    if (crop_out.has_value()) {
      if (!has_game_data) {
        return absl::FailedPreconditionError(
            "--crop-out requires loadable GameData from the ROM");
      }
      if (!res.words_file.empty()) {
        protected_inputs.emplace_back(res.words_file);
      }
      RETURN_IF_ERROR(WriteCropArtifact(
          active_rom, &game_data, active_project, context.room, tile_xy.first,
          tile_xy.second, radius, context.entrance, graphics_entrance,
          ignore_legacy, local_invocation, *resolved_crop_out, *crop_out,
          protected_inputs));
    }

    formatter.AddField("mode", "joint_inspector");
    formatter.AddField("room", res.room_id);
    formatter.AddField("room_hex", absl::StrFormat("0x%03X", res.room_id));
    if (res.entrance_id.has_value()) {
      formatter.AddField("entrance", *res.entrance_id);
      formatter.AddField("entrance_hex",
                         absl::StrFormat("0x%02X", *res.entrance_id));
    }
    if (res.graphics_entrance_id.has_value()) {
      formatter.AddField("graphics_entrance", *res.graphics_entrance_id);
      formatter.AddField("graphics_entrance_hex",
                         absl::StrFormat("0x%02X", *res.graphics_entrance_id));
    }
    formatter.BeginObject("tile");
    formatter.AddField("x", res.tile_x);
    formatter.AddField("y", res.tile_y);
    formatter.EndObject();
    formatter.AddField("layer_filter",
                       zelda3::WallJointLayerFilterName(res.layer_filter));
    formatter.AddField("room_blockset", static_cast<int>(res.room_blockset));
    formatter.AddField("effective_blockset",
                       static_cast<int>(res.effective_blockset));
    formatter.AddField("main_blockset", static_cast<int>(res.main_blockset));
    formatter.AddField("palette_id", static_cast<int>(res.palette_id));
    formatter.BeginArray("graphics_sheets");
    for (uint8_t sheet : res.graphics_sheets) {
      formatter.AddRawJsonArrayItem(std::to_string(static_cast<int>(sheet)));
    }
    formatter.EndArray();

    formatter.BeginObject("wall_kit");
    formatter.AddField("source_kind", res.kit_source_kind);
    formatter.AddField("profile_id", static_cast<int>(res.profile_id));
    formatter.AddField("profile_name", res.profile_name);
    formatter.AddField("kit_name", res.kit_name);
    formatter.AddField("words_file", res.words_file);
    formatter.BeginArray("assigned_rooms");
    for (int assigned_room : res.kit_assigned_rooms) {
      formatter.AddRawJsonArrayItem(std::to_string(assigned_room));
    }
    formatter.EndArray();
    formatter.EndObject();

    formatter.BeginObject("composition");
    formatter.AddField("effective_layer", res.effective_layer);
    formatter.AddField("composition_mode", res.composition_mode);
    formatter.AddField("same_layer_overwritten_count",
                       res.same_layer_overwritten_count);
    formatter.AddField("bg_composited", res.bg_composited);
    formatter.AddField("layer_merge_id", static_cast<int>(res.layer_merge_id));
    formatter.AddField("layer_merge_name", res.layer_merge_name);
    formatter.AddField("layer2_on_top", res.layer2_on_top);
    formatter.AddField("layer2_translucent", res.layer2_translucent);
    formatter.AddField("layer2_visible", res.layer2_visible);
    formatter.AddField("bg1_word", static_cast<int>(res.bg1_word));
    formatter.AddField("bg2_word", static_cast<int>(res.bg2_word));
    formatter.AddField("effective_word",
                       static_cast<int>(res.effective_tile.word));
    formatter.AddField("effective_word_hex",
                       absl::StrFormat("$%04X", res.effective_tile.word));
    formatter.AddField("tile_id", static_cast<int>(res.effective_tile.tile_id));
    formatter.AddField("tile_id_hex",
                       absl::StrFormat("$%03X", res.effective_tile.tile_id));
    formatter.AddField("palette", static_cast<int>(res.effective_tile.palette));
    formatter.AddField("priority", res.effective_tile.priority);
    formatter.AddField("h_flip", res.effective_tile.h_flip);
    formatter.AddField("v_flip", res.effective_tile.v_flip);
    formatter.AddField("vram_slot", res.effective_tile.vram_slot);
    formatter.AddField("tile_in_sheet", res.effective_tile.tile_in_sheet);
    formatter.AddField("source_sheet_id", res.source_sheet_id);
    formatter.AddField("sheet_overridden", res.sheet_overridden);
    formatter.AddField("sheet_remapped", res.sheet_remapped);
    formatter.AddField("remapped_target_sheet", res.remapped_target_sheet);
    formatter.AddField("remapped_world", res.remapped_world);
    formatter.BeginObject("bg1_tile");
    AddDecodedWordFields(formatter, res.bg1_tile);
    formatter.EndObject();
    formatter.BeginObject("bg2_tile");
    AddDecodedWordFields(formatter, res.bg2_tile);
    formatter.EndObject();
    formatter.EndObject();

    formatter.BeginObject("collision");
    formatter.AddField("upper_attr", static_cast<int>(res.upper_attr));
    formatter.AddField("upper_attr_hex",
                       absl::StrFormat("$%02X", res.upper_attr));
    formatter.AddField("upper_name", res.upper_name);
    formatter.AddField("upper_source", res.upper_source);
    formatter.AddField("lower_attr", static_cast<int>(res.lower_attr));
    formatter.AddField("lower_attr_hex",
                       absl::StrFormat("$%02X", res.lower_attr));
    formatter.AddField("lower_name", res.lower_name);
    formatter.AddField("lower_source", res.lower_source);
    formatter.AddField("has_custom_override",
                       res.has_custom_collision_override);
    formatter.AddField("custom_tile",
                       static_cast<int>(res.custom_collision_tile));
    formatter.AddField("custom_name", res.custom_collision_name);
    formatter.EndObject();

    formatter.BeginObject("provenance");
    formatter.AddField("kind", zelda3::WallJointProvenanceName(res.provenance));
    formatter.AddField("inherited", res.inherited);
    formatter.AddField("unmodeled", res.unmodeled);
    formatter.AddField("unmodeled_reason", res.unmodeled_reason);
    formatter.BeginObject("editable_target");
    formatter.AddField("words_file", res.editable_words_file);
    if (res.editable_class_id.has_value()) {
      formatter.AddField("class_id", static_cast<int>(*res.editable_class_id));
      formatter.AddField("class_id_hex",
                         absl::StrFormat("$%03X", *res.editable_class_id));
    }
    if (res.editable_pattern_col.has_value()) {
      formatter.AddField("pattern_col", *res.editable_pattern_col);
    }
    if (res.editable_pattern_row.has_value()) {
      formatter.AddField("pattern_row", *res.editable_pattern_row);
    }
    if (res.editable_pattern_index.has_value()) {
      formatter.AddField("pattern_index", *res.editable_pattern_index);
    }
    if (res.editable_pc_address.has_value()) {
      formatter.AddField("pc_address",
                         static_cast<uint64_t>(*res.editable_pc_address));
    }
    if (res.editable_door_direction.has_value()) {
      formatter.AddField("door_direction",
                         static_cast<int>(*res.editable_door_direction));
    }
    if (res.editable_door_type.has_value()) {
      formatter.AddField("door_type",
                         static_cast<int>(*res.editable_door_type));
    }
    formatter.EndObject();
    formatter.EndObject();

    if (!res.contact_library.empty()) {
      formatter.AddField("contact_library", res.contact_library);
      formatter.BeginArray("stair_contact_cells");
      for (const auto& f : res.stair_contacts) {
        formatter.BeginObject();
        formatter.AddField("family", f.family);
        formatter.AddField("donor_room", f.source_room);
        formatter.AddField("reference_contact_sha256", f.digest);
        formatter.AddField("stair_index", f.stair_index);
        if (f.background >= 0)
          formatter.AddField("background", f.background == 0 ? "bg1" : "bg2");
        formatter.AddField("verdict", f.verdict);
        formatter.AddField("reason", f.reason);
        if (f.expected_index >= 0)
          formatter.AddField("expected_object_index", f.expected_index);
        if (f.final_index >= 0)
          formatter.AddField("final_object_index", f.final_index);
        formatter.AddField("ends_certified", false);
        formatter.EndObject();
      }
      formatter.EndArray();
    }
    formatter.BeginArray("writers");
    for (const auto& w : res.writers) {
      formatter.BeginObject();
      AddWriterFields(formatter, w);
      formatter.EndObject();
    }
    formatter.EndArray();

    formatter.BeginObject("final_writers");
    if (res.final_bg1_writer.has_value()) {
      formatter.BeginObject("bg1");
      AddWriterFields(formatter, *res.final_bg1_writer);
      formatter.EndObject();
    }
    if (res.final_bg2_writer.has_value()) {
      formatter.BeginObject("bg2");
      AddWriterFields(formatter, *res.final_bg2_writer);
      formatter.EndObject();
    }
    formatter.EndObject();

    formatter.BeginObject("character_usage");
    formatter.AddField("scan_performed", res.usage_scan_performed);
    formatter.AddField("rooms_scanned", res.rooms_scanned);
    formatter.AddField("source_sheet_id", res.source_sheet_id);
    formatter.AddField("tile_id", static_cast<int>(res.effective_tile.tile_id));
    formatter.BeginArray("kit_assigned_rooms");
    for (int assigned_room : res.kit_assigned_rooms) {
      formatter.AddRawJsonArrayItem(std::to_string(assigned_room));
    }
    formatter.EndArray();
    formatter.BeginArray("measured_uses");
    for (const auto& use : res.measured_character_uses) {
      formatter.BeginObject();
      formatter.AddField("room_id", use.room_id);
      formatter.AddField("room_hex", absl::StrFormat("0x%03X", use.room_id));
      formatter.AddField("bg1_hits", use.bg1_hits);
      formatter.AddField("bg2_hits", use.bg2_hits);
      formatter.EndObject();
    }
    formatter.EndArray();
    formatter.EndObject();

    if (radius > 0) {
      formatter.BeginArray("neighbors");
      for (const auto& n : res.neighbors) {
        formatter.BeginObject();
        formatter.AddField("x", n.tile_x);
        formatter.AddField("y", n.tile_y);
        formatter.AddField("bg1_word", static_cast<int>(n.bg1_word));
        formatter.AddField("bg2_word", static_cast<int>(n.bg2_word));
        formatter.AddField("effective_layer", n.effective_layer);
        formatter.AddField("effective_word",
                           static_cast<int>(n.effective_tile.word));
        formatter.AddField("tile_id",
                           static_cast<int>(n.effective_tile.tile_id));
        formatter.AddField("final_object_id", n.final_object_id);
        formatter.AddField("final_source_kind", n.final_source_kind);
        formatter.AddField("provenance", n.provenance);
        formatter.AddField("inherited", n.inherited);
        formatter.AddField("unmodeled", n.unmodeled);
        formatter.AddField("source_sheet_id", n.source_sheet_id);
        if (n.pattern_col.has_value()) {
          formatter.AddField("pattern_col", *n.pattern_col);
        }
        if (n.pattern_row.has_value()) {
          formatter.AddField("pattern_row", *n.pattern_row);
        }
        formatter.AddField("has_custom_collision", n.has_custom_collision);
        formatter.AddField("upper_attr", static_cast<int>(n.upper_attr));
        formatter.AddField("lower_attr", static_cast<int>(n.lower_attr));
        formatter.EndObject();
      }
      formatter.EndArray();
    }

    if (resolved_crop_out.has_value()) {
      formatter.AddField("crop_out", resolved_crop_out->string());
    }
    formatter.AddField("rom_written", false);
    return absl::OkStatus();
  }

  // Legacy wall-profile JSON validation and optional preview ASM output.
  std::shared_ptr<const zelda3::DungeonWallProfileCollection> collection;
  ASSIGN_OR_RETURN(collection,
                   zelda3::LoadDungeonWallProfiles(*parser.GetString("source"),
                                                   max_room_count));
  const bool ignore_legacy_tile_patterns =
      parser.HasFlag("ignore-legacy-tile-patterns");
  const bool project_configures_legacy =
      active_project != nullptr &&
      !active_project->dungeon_tile_patterns.empty();
  zelda3::DungeonTilePatterns legacy;
  std::optional<std::string> legacy_path = parser.GetString("legacy-source");
  if (!ignore_legacy_tile_patterns && !legacy_path &&
      project_configures_legacy) {
    legacy_path =
        active_project->GetAbsolutePath(active_project->dungeon_tile_patterns);
  }
  if (legacy_path) {
    ASSIGN_OR_RETURN(legacy, zelda3::LoadDungeonTilePatterns(*legacy_path));
  }
  ASSIGN_OR_RETURN(
      zelda3::ResolvedWallProfile resolved,
      zelda3::ResolveWallProfile(*collection, context, legacy, max_room_count));

  std::set<uint32_t> profile_addresses;
  if (resolved.profile_id()) {
    for (const auto& profile : collection->profiles()) {
      if (profile.id != *resolved.profile_id())
        continue;
      for (const auto& pattern : profile.patterns) {
        for (size_t i = 0; i < pattern.words.size(); ++i) {
          profile_addresses.insert(pattern.pc_offset + i * 2);
        }
      }
    }
  }
  const auto output = parser.GetString("output");
  if (output) {
    if (resolved.patterns().words.empty()) {
      return absl::FailedPreconditionError(
          "No resolved words to emit; retain the existing ROM/project "
          "fallback");
    }
    std::filesystem::path destination;
    ASSIGN_OR_RETURN(destination,
                     resources::ResolveStableArtifactPath(*output));
    std::vector<std::filesystem::path> inputs{collection->source_path()};
    if (legacy_path)
      inputs.push_back(legacy.source_path);
    if (active_project != nullptr && !active_project->filepath.empty()) {
      inputs.push_back(active_project->filepath);
    }
    RETURN_IF_ERROR(ProtectOutput(destination, local_invocation, inputs));
    RETURN_IF_ERROR(RequireMissing(*output));
    RETURN_IF_ERROR(RequireMissing(destination));
    const std::string preview = PreviewAsm(resolved.patterns());
    auto parsed = zelda3::ParseDungeonTilePatterns(preview);
    if (!parsed.ok())
      return parsed.status();
    if (parsed->words != resolved.patterns().words) {
      return absl::DataLossError("Preview ASM changed resolved tile words");
    }
    const core::SourceArtifactPublisherLabels labels{
        .subject = "wall profile preview", .published_file = "preview ASM"};
    std::unique_ptr<core::SourceArtifactPublicationLock> lock;
    ASSIGN_OR_RETURN(lock, core::AcquireSourceArtifactPublicationLock(
                               {destination}, labels, inputs));
    RETURN_IF_ERROR(ProtectOutput(destination, local_invocation, inputs));
    RETURN_IF_ERROR(RequireMissing(destination));
    std::vector<core::SourceArtifactUpdate> updates{
        {collection->source_path(), collection->source_text(),
         collection->source_text()}};
    if (legacy_path) {
      updates.push_back(
          {legacy.source_path, legacy.source_text, legacy.source_text});
    }
    updates.push_back({destination, std::nullopt, preview});
    RETURN_IF_ERROR(core::PublishSourceArtifacts(
        *lock, std::move(updates),
        core::ComputeSourceArtifactSha256(collection->source_text()), [&]() {
          auto readback = zelda3::LoadDungeonTilePatterns(destination.string());
          if (!readback.ok())
            return readback.status();
          if (readback->words != resolved.patterns().words) {
            return absl::DataLossError("Preview ASM readback differs");
          }
          return absl::OkStatus();
        }));
    formatter.AddField("output", destination.string());
  }
  formatter.AddField("source", collection->source_path());
  formatter.AddField("source_sha256", core::ComputeSourceArtifactSha256(
                                          collection->source_text()));
  formatter.AddField("selected", resolved.profile_id().has_value());
  formatter.AddField("selected_profile", resolved.profile_id().value_or(""));
  formatter.AddField("room", context.room);
  const uint64_t legacy_word_count = static_cast<uint64_t>(
      resolved.patterns().words.size() - profile_addresses.size());
  const bool has_selected_profile = resolved.profile_id().has_value();
  const bool legacy_override_detected =
      has_selected_profile && legacy_word_count > 0;
  std::string wall_profile_source = "vanilla";
  if (has_selected_profile) {
    wall_profile_source = legacy_word_count > 0
                              ? "wall_profile_with_legacy_tile_patterns"
                              : "wall_profile";
  } else if (legacy_word_count > 0) {
    wall_profile_source = "legacy_tile_patterns";
  }
  formatter.AddField("resolved_word_count",
                     static_cast<uint64_t>(resolved.patterns().words.size()));
  formatter.AddField("profile_word_count",
                     static_cast<uint64_t>(profile_addresses.size()));
  formatter.AddField("legacy_word_count", legacy_word_count);
  formatter.AddField("wall_profile_source", wall_profile_source);
  formatter.AddField("legacy_tile_patterns_override_detected",
                     legacy_override_detected);
  formatter.AddField("legacy_tile_patterns_configured",
                     legacy_path.has_value() || project_configures_legacy);
  formatter.AddField("legacy_tile_patterns_ignored",
                     ignore_legacy_tile_patterns);
  formatter.AddField("preview_written", output.has_value());
  formatter.AddField("rom_written", false);
  formatter.AddField("scope", "preview_overlay_only_not_native_dispatch");
  formatter.BeginArray("words");
  for (const auto& [pc, word] : resolved.patterns().words) {
    formatter.BeginObject();
    formatter.AddField("pc_offset", static_cast<uint64_t>(pc));
    formatter.AddField("word", static_cast<int>(word));
    formatter.AddField("origin",
                       profile_addresses.contains(pc) ? "profile" : "legacy");
    formatter.EndObject();
  }
  formatter.EndArray();
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
