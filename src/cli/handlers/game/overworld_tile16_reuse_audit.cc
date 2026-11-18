#include "cli/handlers/game/overworld_tile16_reuse_audit.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "cli/util/hex_util.h"
#include "nlohmann/json.hpp"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::cli::handlers {

namespace {

absl::StatusOr<std::string> ReadTextFile(const std::string& path,
                                         absl::string_view label) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return absl::NotFoundError(
        absl::StrFormat("Cannot open %s file: %s", label, path));
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

absl::StatusOr<int> ParseHexMapArg(const std::string& raw,
                                   absl::string_view flag) {
  int value = -1;
  if (!util::ParseHexString(raw, &value) || value < 0 ||
      value >= zelda3::kExpandedMapCount) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s must be a valid hex map ID ($00-$BF)", flag));
  }
  return value;
}

absl::Status ParsePinsProtectedIds(const std::string& pins_json,
                                   std::set<uint16_t>* out) {
  nlohmann::json root = nlohmann::json::parse(pins_json, nullptr, false);
  if (root.is_discarded() || !root.is_object() || !root.contains("tile16") ||
      !root["tile16"].is_object()) {
    return absl::InvalidArgumentError(
        "--pins file must be a JSON object containing a \"tile16\" object");
  }
  for (const auto& [key, val] : root["tile16"].items()) {
    (void)val;
    uint32_t id = 0;
    if (absl::SimpleHexAtoi(key, &id) &&
        id < static_cast<uint32_t>(overworld::kExpandedTile16Count)) {
      out->insert(static_cast<uint16_t>(id));
    }
  }
  return absl::OkStatus();
}

std::string HexId(uint16_t id) {
  return absl::StrFormat("0x%03X", id);
}

std::string HexMap(int map_id) {
  return absl::StrFormat("0x%02X", map_id);
}

void FormatArrayOfHexIds(resources::OutputFormatter& formatter,
                         const char* name, const std::vector<uint16_t>& ids) {
  formatter.BeginArray(name);
  for (uint16_t id : ids) {
    formatter.AddArrayItem(HexId(id));
  }
  formatter.EndArray();
}

void FormatMirrorPairs(resources::OutputFormatter& formatter, const char* name,
                       const std::vector<zelda3::Tile16MirrorPair>& pairs) {
  formatter.BeginArray(name);
  for (const auto& p : pairs) {
    formatter.BeginObject();
    formatter.AddField("canonical_id", HexId(p.canonical_id));
    formatter.AddField("mirror_id", HexId(p.mirror_id));
    formatter.AddField("axis", p.axis);
    formatter.AddField("mirror_protected", p.mirror_protected);
    formatter.EndObject();
  }
  formatter.EndArray();
}

}  // namespace

absl::Status OverworldTile16ReuseAuditCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto map_arg = parser.GetString("map");
  const auto find_arg = parser.GetString("find-for-map");
  if ((!map_arg.has_value() || map_arg->empty()) &&
      (!find_arg.has_value() || find_arg->empty())) {
    return absl::InvalidArgumentError(
        "Either --map <hex> or --find-for-map <hex> is required");
  }
  if (map_arg.has_value() && !map_arg->empty()) {
    RETURN_IF_ERROR(ParseHexMapArg(*map_arg, "--map").status());
  }
  if (find_arg.has_value() && !find_arg->empty()) {
    RETURN_IF_ERROR(ParseHexMapArg(*find_arg, "--find-for-map").status());
    if (const auto role = parser.GetString("role");
        role.has_value() && !role->empty() &&
        zelda3::ParseTile16Role(*role) == zelda3::Tile16Role::kUnknown) {
      return absl::InvalidArgumentError(
          "--role must be cliff, stair, or water-edge");
    }
  }
  if (const auto ref = parser.GetString("reference-map");
      ref.has_value() && !ref->empty()) {
    RETURN_IF_ERROR(ParseHexMapArg(*ref, "--reference-map").status());
  }
  if (const auto lim = parser.GetString("limit"); lim.has_value()) {
    int n = 0;
    if (!absl::SimpleAtoi(*lim, &n) || n <= 0 || n > 256) {
      return absl::InvalidArgumentError("--limit must be in 1..256");
    }
  }
  return absl::OkStatus();
}

absl::Status OverworldTile16ReuseAuditCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  zelda3::Tile16ReuseAuditOptions options;
  const auto find_arg = parser.GetString("find-for-map");
  const auto map_arg = parser.GetString("map");
  if (find_arg.has_value() && !find_arg->empty()) {
    options.find_for_map = true;
    ASSIGN_OR_RETURN(options.map_id,
                     ParseHexMapArg(*find_arg, "--find-for-map"));
    const std::string role_str = parser.GetString("role").value_or("cliff");
    options.role = zelda3::ParseTile16Role(role_str);
    if (options.role == zelda3::Tile16Role::kUnknown) {
      return absl::InvalidArgumentError(
          "--role must be cliff, stair, or water-edge");
    }
  } else {
    ASSIGN_OR_RETURN(options.map_id, ParseHexMapArg(*map_arg, "--map"));
  }
  if (const auto ref = parser.GetString("reference-map");
      ref.has_value() && !ref->empty()) {
    ASSIGN_OR_RETURN(options.reference_map_id,
                     ParseHexMapArg(*ref, "--reference-map"));
  }
  if (const auto lim = parser.GetString("limit"); lim.has_value()) {
    int n = 24;
    if (absl::SimpleAtoi(*lim, &n) && n > 0) {
      options.max_candidates = n;
    }
  }

  // Gather protected Tile16 IDs from overlay streams, pins, and optional ASM.
  if (auto overlay_refs = overworld::CollectOverlayStreamTile16Refs(*rom);
      overlay_refs.ok()) {
    for (const auto& [id, users] : *overlay_refs) {
      (void)users;
      options.protected_ids.insert(id);
    }
  }
  if (const auto pins_path = parser.GetString("pins");
      pins_path.has_value() && !pins_path->empty()) {
    ASSIGN_OR_RETURN(const std::string text,
                     ReadTextFile(*pins_path, "--pins"));
    RETURN_IF_ERROR(ParsePinsProtectedIds(text, &options.protected_ids));
  }
  if (const auto asm_path = parser.GetString("overlay-asm");
      asm_path.has_value() && !asm_path->empty()) {
    ASSIGN_OR_RETURN(const std::string asm_text,
                     ReadTextFile(*asm_path, "--overlay-asm"));
    overworld::Tile16Users asm_refs;
    overworld::AddOverlayAsmTile16Refs(asm_text, *asm_path, &asm_refs);
    for (const auto& [id, users] : asm_refs) {
      (void)users;
      options.protected_ids.insert(id);
    }
    for (uint16_t id : overworld::CollectAsmTile16Constants(asm_text)) {
      options.protected_ids.insert(id);
    }
  }

  auto game_data_owner = std::make_unique<zelda3::GameData>();
  zelda3::GameData* game_data_ptr = game_data_owner.get();
  if (auto gd_status =
          LoadNativeSourceGameData(*rom, project_, *game_data_owner);
      !gd_status.ok()) {
    if (project_ != nullptr) {
      return gd_status;
    }
    zelda3::LoadOptions fallback_opts;
    fallback_opts.load_graphics = false;
    fallback_opts.load_palettes = false;
    fallback_opts.expand_rom = false;
    if (!zelda3::LoadGameData(*rom, *game_data_owner, fallback_opts).ok()) {
      game_data_ptr = nullptr;
    }
  }
  zelda3::Overworld overworld(rom, game_data_ptr);
  RETURN_IF_ERROR(overworld.Load(rom));

  ASSIGN_OR_RETURN(const auto report,
                   zelda3::AnalyzeOverworldMapTile16Reuse(overworld, options));

  formatter.AddField("map_id", HexMap(report.map_id));
  formatter.BeginArray("static_graphics");
  for (uint8_t s : report.static_graphics) {
    formatter.AddArrayItem(absl::StrFormat("0x%02X", s));
  }
  formatter.EndArray();
  if (report.reference_static_graphics.has_value()) {
    formatter.BeginArray("reference_static_graphics");
    for (uint8_t s : *report.reference_static_graphics) {
      formatter.AddArrayItem(absl::StrFormat("0x%02X", s));
    }
    formatter.EndArray();
  }
  formatter.AddField("unique_used_on_map", report.unique_used_on_map);
  formatter.AddField("vanilla_range_used_on_map",
                     report.vanilla_range_used_on_map);
  formatter.AddField("expanded_used_on_map", report.expanded_used_on_map);
  formatter.AddField("total_reference_scanned", report.total_reference_scanned);
  formatter.AddField("broken_reference_count", report.broken_reference_count);
  formatter.AddField("protected_id_count",
                     static_cast<int>(options.protected_ids.size()));

  FormatArrayOfHexIds(formatter, "protected_ids_used_on_map",
                      report.protected_ids_used_on_map);
  FormatArrayOfHexIds(formatter, "single_use_expanded_ids",
                      report.single_use_expanded_ids);

  formatter.BeginArray("duplicate_groups");
  for (const auto& g : report.duplicate_groups) {
    formatter.BeginObject();
    formatter.AddField("pixel_hash",
                       absl::StrFormat("0x%016llX", g.pixel_hash));
    formatter.AddField("canonical_id", HexId(g.canonical_id));
    formatter.AddField("canonical_is_vanilla_range",
                       g.canonical_is_vanilla_range);
    formatter.AddField("same_tile_types", g.same_tile_types);
    FormatArrayOfHexIds(formatter, "member_ids", g.member_ids);
    FormatArrayOfHexIds(formatter, "retireable_ids", g.retireable_ids);
    FormatArrayOfHexIds(formatter, "skipped_protected_ids",
                        g.skipped_protected_ids);
    formatter.EndObject();
  }
  formatter.EndArray();

  FormatMirrorPairs(formatter, "mirror_pairs", report.mirror_pairs);

  formatter.BeginArray("broken_vanilla_refs");
  for (const auto& b : report.broken_vanilla_refs) {
    formatter.BeginObject();
    formatter.AddField("tile16", HexId(b.tile_id));
    formatter.AddField("map_count", b.map_count);
    formatter.AddField("global_count", b.global_count);
    formatter.BeginArray("broken_slots");
    for (int slot : b.broken_slots) {
      formatter.AddArrayItem(std::to_string(slot));
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginArray("context_leaks");
  for (const auto& leak : report.context_leaks) {
    formatter.BeginObject();
    formatter.AddField("x", leak.x);
    formatter.AddField("y", leak.y);
    formatter.AddField("tile16", HexId(leak.tile_id));
    formatter.AddField("kind", leak.kind);
    formatter.BeginArray("water_quadrants");
    for (int q : leak.water_quadrants) {
      formatter.AddArrayItem(std::to_string(q));
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.BeginObject("page_tile16");
  formatter.AddField("total_rows_for_map",
                     report.page_tile16.total_rows_for_map);
  formatter.AddField("total_rows_all_pages",
                     report.page_tile16.total_rows_all_pages);
  FormatArrayOfHexIds(formatter, "used_on_page",
                      report.page_tile16.used_on_page);
  FormatArrayOfHexIds(formatter, "unused_on_page",
                      report.page_tile16.unused_on_page);
  FormatArrayOfHexIds(formatter, "single_use_on_page",
                      report.page_tile16.single_use_on_page);
  FormatMirrorPairs(formatter, "mirror_pairs", report.page_tile16.mirror_pairs);
  formatter.EndObject();

  if (options.find_for_map) {
    formatter.AddField("role", zelda3::Tile16RoleName(options.role));
    formatter.BeginArray("role_candidates");
    for (const auto& c : report.role_candidates) {
      formatter.BeginObject();
      formatter.AddField("tile16", HexId(c.tile_id));
      formatter.AddField("score", c.score);
      formatter.AddField("map_count", c.map_count);
      formatter.AddField("global_count", c.global_count);
      formatter.AddField("sheet_compatible", c.sheet_compatible);
      formatter.AddField("is_vanilla_range", c.is_vanilla_range);
      formatter.AddField("is_protected", c.is_protected);
      formatter.AddField("reason", c.reason);
      formatter.BeginArray("words");
      for (uint16_t w : c.words) {
        formatter.AddArrayItem(absl::StrFormat("0x%04X", w));
      }
      formatter.EndArray();
      formatter.EndObject();
    }
    formatter.EndArray();
  }

  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
