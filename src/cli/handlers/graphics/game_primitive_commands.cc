#include "cli/handlers/graphics/game_primitive_commands.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/game_primitive_card.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_inventory.h"
#include "zelda3/overworld/tile_abstraction_catalog.h"

namespace yaze {
namespace cli {
namespace {

absl::StatusOr<uint32_t> ParseHexId(absl::string_view raw, const char* flag) {
  raw = absl::StripAsciiWhitespace(raw);
  if (raw.empty()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--%s requires a value", flag));
  }
  // Accept ovNN for overlay streams.
  std::string owned = absl::AsciiStrToLower(std::string(raw));
  if (absl::StartsWith(owned, "ov")) {
    owned = std::string(absl::StripPrefix(owned, "ov"));
  }
  uint32_t value = 0;
  if (util::ParseHexString(owned, &value) ||
      util::ParseHexString(absl::StrCat("0x", owned), &value) ||
      absl::SimpleAtoi(owned, &value)) {
    return value;
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "--%s: '%s' is not a hex/decimal id", flag, std::string(raw)));
}

std::optional<std::filesystem::path> ResolveExamplesPath(
    const resources::ArgumentParser& parser) {
  if (auto explicit_path = parser.GetString("examples");
      explicit_path.has_value() && !explicit_path->empty()) {
    return std::filesystem::path(*explicit_path);
  }
  const std::vector<std::filesystem::path> candidates = {
      "docs/public/reference/primitives/examples.json",
      "../docs/public/reference/primitives/examples.json",
      "../../docs/public/reference/primitives/examples.json",
  };
  for (const auto& path : candidates) {
    if (std::filesystem::exists(path)) {
      return path;
    }
  }
  return std::nullopt;
}

bool KindNeedsInventory(absl::string_view kind) {
  return kind == "sheet" || kind == "sprite" || kind == "chr" ||
         kind == "object" || kind == "tile16";
}

bool KindNeedsOverworld(absl::string_view kind) {
  return kind == "tile16" || kind == "chr" || kind == "palette" ||
         kind == "overlay" || kind == "sheet";
}

}  // namespace

absl::Status GamePrimitiveCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto kind = parser.GetString("kind");
  if (!kind.has_value() || kind->empty()) {
    return absl::InvalidArgumentError("--kind is required");
  }
  RETURN_IF_ERROR(zelda3::NormalizePrimitiveKind(*kind).status());
  const auto id = parser.GetString("id");
  if (!id.has_value() || id->empty()) {
    return absl::InvalidArgumentError("--id is required");
  }
  RETURN_IF_ERROR(ParseHexId(*id, "id").status());
  if (auto chr = parser.GetString("chr"); chr.has_value() && !chr->empty()) {
    int local = -1;
    if (!absl::SimpleAtoi(*chr, &local) || local < 0 || local > 63) {
      return absl::InvalidArgumentError("--chr must be 0..63");
    }
  }
  return absl::OkStatus();
}

absl::Status GamePrimitiveCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }

  ASSIGN_OR_RETURN(
      const std::string kind,
      zelda3::NormalizePrimitiveKind(parser.GetString("kind").value_or("")));
  ASSIGN_OR_RETURN(const uint32_t id,
                   ParseHexId(parser.GetString("id").value_or(""), "id"));

  zelda3::GamePrimitiveCardOptions options;
  options.kind = kind;
  options.id = id;
  options.rom = rom;
  options.include_tile16_on_sheet = parser.HasFlag("include-tile16");
  options.include_room_objects = parser.HasFlag("include-room-objects");
  options.full_consumers = parser.HasFlag("full-consumers");

  if (auto chr = parser.GetString("chr"); chr.has_value() && !chr->empty()) {
    int local = 0;
    absl::SimpleAtoi(*chr, &local);
    options.local_chr = local;
  }
  if (auto map = parser.GetString("map"); map.has_value() && !map->empty()) {
    ASSIGN_OR_RETURN(const uint32_t map_id, ParseHexId(*map, "map"));
    options.map_id = static_cast<int>(map_id);
  }
  if (auto room = parser.GetString("room");
      room.has_value() && !room->empty()) {
    ASSIGN_OR_RETURN(const uint32_t room_id, ParseHexId(*room, "room"));
    options.room_id = static_cast<int>(room_id);
  }

  std::optional<zelda3::GfxSheetWindowWorld> world;
  if (auto world_arg = parser.GetString("world");
      world_arg.has_value() && !world_arg->empty()) {
    ASSIGN_OR_RETURN(world, zelda3::ParseGfxSheetWindowWorld(*world_arg));
  }

  std::vector<zelda3::GamePrimitiveExample> examples;
  if (auto examples_path = ResolveExamplesPath(parser); examples_path) {
    if (auto loaded =
            zelda3::LoadPrimitiveExamplesFromFile(examples_path->string());
        loaded.ok()) {
      examples = std::move(*loaded);
      options.examples_index = &examples;
    }
  }

  std::optional<zelda3::GfxSheetInventory> inventory;
  if (KindNeedsInventory(kind) || options.include_room_objects ||
      options.include_tile16_on_sheet) {
    zelda3::GfxSheetInventoryOptions inv_opts =
        core::BuildGfxSheetInventoryOptions(project_, world);
    inv_opts.window_world = world;
    const auto areas = zelda3::CollectOverworldAreaGfx(*rom);
    const auto rooms = zelda3::CollectRoomGfx(*rom);
    ASSIGN_OR_RETURN(inventory, zelda3::BuildGfxSheetInventory(
                                    *rom, areas, rooms, inv_opts));
    options.inventory = &*inventory;
  }

  std::unique_ptr<zelda3::GameData> game_data;
  std::unique_ptr<zelda3::Overworld> overworld;
  std::optional<zelda3::Tile16InventoryReport> tile16_report;
  std::optional<zelda3::TileAbstractionCatalog> tile16_catalog;
  std::optional<std::map<uint16_t, std::set<std::string>>> overlay_users;

  const bool need_ow = KindNeedsOverworld(kind) ||
                       options.include_tile16_on_sheet || kind == "chr" ||
                       kind == "overlay";
  if (need_ow) {
    game_data = std::make_unique<zelda3::GameData>();
    zelda3::LoadOptions gd_opts;
    gd_opts.expand_rom = false;
    if (zelda3::LoadGameData(*rom, *game_data, gd_opts).ok()) {
      overworld = std::make_unique<zelda3::Overworld>(rom, game_data.get());
      if (overworld->Load(rom).ok()) {
        options.overworld = overworld.get();

        if (kind == "tile16" || kind == "overlay" || kind == "palette") {
          zelda3::Tile16InventoryBuildOptions build_opts;
          if (options.map_id.has_value()) {
            build_opts.selected_map_id = options.map_id;
            build_opts.target_world =
                zelda3::WorldForOverworldMap(*options.map_id);
          }
          if (auto report =
                  zelda3::BuildTile16Inventory(*overworld, build_opts);
              report.ok()) {
            tile16_report = std::move(*report);
            options.tile16_report = &*tile16_report;
          }
        }

        if (kind == "chr" || kind == "sheet" ||
            options.include_tile16_on_sheet || kind == "overlay" ||
            kind == "tile16") {
          if (auto refs = overworld::CollectOverlayStreamTile16Refs(*rom);
              refs.ok()) {
            overlay_users = std::move(*refs);
            options.overlay_users = &*overlay_users;
          }
        }

        if (kind == "chr" || options.include_tile16_on_sheet) {
          zelda3::TileAbstractionCatalogOptions cat_opts;
          cat_opts.resolve_graphics_sources = true;
          if (overlay_users.has_value()) {
            cat_opts.overlay_users = *overlay_users;
          }
          if (auto catalog =
                  zelda3::BuildTileAbstractionCatalog(*overworld, cat_opts);
              catalog.ok()) {
            tile16_catalog = std::move(*catalog);
            options.tile16_catalog = &*tile16_catalog;
          }
        }
      }
    }
  }

  // Overlay-only path without full inventory still wants overlay_users.
  if (kind == "overlay" && !overlay_users.has_value()) {
    if (auto refs = overworld::CollectOverlayStreamTile16Refs(*rom);
        refs.ok()) {
      overlay_users = std::move(*refs);
      options.overlay_users = &*overlay_users;
    }
  }

  ASSIGN_OR_RETURN(const auto card, zelda3::BuildGamePrimitiveCard(options));
  const nlohmann::json document = zelda3::GamePrimitiveCardToJson(card);

  if (formatter.IsJson()) {
    for (const auto& [key, value] : document.items()) {
      formatter.AddRawJsonField(key, value.dump());
    }
    return absl::OkStatus();
  }

  formatter.AddField("kind", card.kind);
  formatter.AddField("id", card.id);
  formatter.AddField("label", card.label);
  formatter.AddField("safe_to_edit", card.safe_to_edit);
  formatter.AddField("hard_stops", absl::StrJoin(card.hard_stops, ","));
  formatter.AddField("sources", absl::StrJoin(card.sources, ","));
  formatter.AddField("consumers", card.consumer_count);
  formatter.AddField("consumers_truncated", card.consumers_truncated);
  formatter.AddField("examples", static_cast<int>(card.examples.size()));
  return absl::OkStatus();
}

}  // namespace cli
}  // namespace yaze
