#include "cli/handlers/graphics/gfx_sheet_window_commands.h"

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "core/project.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze {
namespace cli {

namespace {

absl::Status ValidateWriteMode(const resources::ArgumentParser& parser) {
  const bool dry_run = parser.HasFlag("dry-run");
  const bool write = parser.HasFlag("write");
  if (dry_run == write) {
    return absl::InvalidArgumentError("Pass exactly one of --dry-run, --write");
  }
  if (write && !parser.GetString("out").has_value()) {
    return absl::InvalidArgumentError(
        "--write needs --out <rom file>; the input ROM is never overwritten");
  }
  return absl::OkStatus();
}

absl::Status CheckProjectWritable(const project::YazeProject* project,
                                  const resources::ArgumentParser& parser) {
  if (parser.HasFlag("write") && project != nullptr &&
      project->rom_metadata.write_policy ==
          project::RomWritePolicy::kReadOnly) {
    return absl::PermissionDeniedError(
        "Sheet window edits are disabled by the project's read-only policy");
  }
  return absl::OkStatus();
}

nlohmann::json LayoutJson(const zelda3::GfxSheetWindowLayout& layout) {
  nlohmann::json j = {
      {"version", layout.version},
      {"world_count", layout.world_count},
      {"plane_stride", layout.plane_stride},
      {"window_tables_snes",
       absl::StrFormat("0x%06X", layout.window_tables_snes)},
      {"window_tables_size", layout.window_tables_size},
  };
  if (layout.HasWorldSelect()) {
    j["world_select_snes"] =
        absl::StrFormat("0x%06X", layout.world_select_snes);
    j["world_select_pc"] = absl::StrFormat("0x%06X", layout.world_select_pc);
    auto rooms = nlohmann::json::array();
    for (const auto& r : layout.room_worlds) {
      rooms.push_back(
          {{"room", absl::StrFormat("0x%03X", r.room_id)},
           {"world", std::string(zelda3::GfxSheetWindowWorldName(r.world))}});
    }
    j["room_overrides"] = std::move(rooms);
    auto maps = nlohmann::json::object();
    for (size_t m = 0; m < zelda3::kGfxSheetWindowOverworldMapCount; ++m) {
      const auto default_world =
          zelda3::WindowWorldForOverworldMap(static_cast<int>(m));
      const auto world =
          static_cast<zelda3::GfxSheetWindowWorld>(layout.overworld_worlds[m]);
      if (default_world != world) {
        maps[absl::StrFormat("0x%02X", m)] =
            std::string(zelda3::GfxSheetWindowWorldName(world));
      }
    }
    j["map_overrides"] = std::move(maps);
  }
  return j;
}

nlohmann::json WritesJson(
    const std::vector<zelda3::GfxSheetWindowByteWrite>& writes) {
  auto out = nlohmann::json::array();
  for (const auto& w : writes) {
    size_t changed = 0;
    for (size_t i = 0; i < w.after.size(); ++i) {
      if (w.before[i] != w.after[i])
        ++changed;
    }
    out.push_back({{"pc", absl::StrFormat("0x%06X", w.pc)},
                   {"size", w.after.size()},
                   {"changed_bytes", changed}});
  }
  return out;
}

absl::Status WriteOut(const Rom& rom, const Rom& result,
                      const resources::ArgumentParser& parser,
                      resources::OutputFormatter& formatter) {
  if (parser.HasFlag("dry-run")) {
    formatter.AddField("mode", "dry-run");
    return absl::OkStatus();
  }
  const std::string out = *parser.GetString("out");
  std::error_code ec;
  if (!rom.filename().empty() && std::filesystem::exists(out, ec) &&
      std::filesystem::equivalent(out, rom.filename(), ec)) {
    return absl::InvalidArgumentError(
        "--out is the input ROM; write to a new file");
  }
  RETURN_IF_ERROR(util::WriteBinaryFile(out, result.vector()));
  formatter.AddField("mode", "write");
  formatter.AddField("out", out);
  return absl::OkStatus();
}

}  // namespace

absl::Status GfxSheetWindowUpgradeCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return ValidateWriteMode(parser);
}

absl::Status GfxSheetWindowUpgradeCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(CheckProjectWritable(project_, parser));
  Rom simulated = *rom;
  ASSIGN_OR_RETURN(const auto plan,
                   zelda3::UpgradeGfxSheetWindowToV2(simulated));
  // Re-read so the report reflects what the new ROM actually parses as.
  ASSIGN_OR_RETURN(const auto reread,
                   zelda3::ResolveGfxSheetWindowLayout(simulated));
  if (!reread.has_value() || !reread->HasWorldSelect()) {
    return absl::InternalError("Upgraded window did not parse as version 2");
  }
  formatter.AddRawJsonField("before", LayoutJson(plan.before).dump());
  formatter.AddRawJsonField("after", LayoutJson(*reread).dump());
  formatter.AddRawJsonField("writes", WritesJson(plan.writes).dump());
  return WriteOut(*rom, simulated, parser, formatter);
}

absl::Status GfxSheetWindowSetWorldCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"world"}));
  if (parser.GetString("map").has_value() ==
      parser.GetString("room").has_value()) {
    return absl::InvalidArgumentError("Pass exactly one of --map, --room");
  }
  return ValidateWriteMode(parser);
}

absl::Status GfxSheetWindowSetWorldCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(CheckProjectWritable(project_, parser));
  ASSIGN_OR_RETURN(const auto world, zelda3::ParseGfxSheetWindowWorld(
                                         *parser.GetString("world")));
  Rom simulated = *rom;
  zelda3::GfxSheetWindowWorldAssignment result;
  if (parser.GetString("map").has_value()) {
    ASSIGN_OR_RETURN(const int map, parser.GetInt("map"));
    ASSIGN_OR_RETURN(result, zelda3::SetGfxSheetWindowOverworldMapWorld(
                                 simulated, map, world));
  } else {
    ASSIGN_OR_RETURN(const int room, parser.GetInt("room"));
    ASSIGN_OR_RETURN(
        result, zelda3::SetGfxSheetWindowRoomWorld(simulated, room, world));
  }
  formatter.AddField("target", result.target);
  formatter.AddField("id", result.target == "map"
                               ? absl::StrFormat("0x%02X", result.id)
                               : absl::StrFormat("0x%03X", result.id));
  formatter.AddField(
      "before", std::string(zelda3::GfxSheetWindowWorldName(result.before)));
  formatter.AddField(
      "after", std::string(zelda3::GfxSheetWindowWorldName(result.after)));
  formatter.AddField("changed", !result.writes.empty());
  formatter.AddRawJsonField("writes", WritesJson(result.writes).dump());
  return WriteOut(*rom, simulated, parser, formatter);
}

}  // namespace cli
}  // namespace yaze
