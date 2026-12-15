#include "cli/handlers/graphics/gfx_sheet_inventory_commands.h"

#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/gfx/types/graphics_sheet_constants.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/project.h"
#include "hacks/oracle/oracle_rom_safety_preflight.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_consumers.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile_abstraction_catalog.h"

namespace yaze {
namespace cli {
namespace {

absl::StatusOr<std::set<uint16_t>> ParseSheetList(const std::string& value,
                                                  const char* flag) {
  std::set<uint16_t> sheets;
  for (absl::string_view part : absl::StrSplit(value, ',')) {
    part = absl::StripAsciiWhitespace(part);
    if (part.empty()) {
      continue;
    }
    // util::ParseHexString instead of absl::SimpleHexAtoi: Ubuntu 22.04's
    // system Abseil (20210324) predates SimpleHexAtoi.
    const bool hex = absl::StartsWith(part, "0x") ||
                     absl::StartsWith(part, "0X") ||
                     absl::StartsWith(part, "$");
    uint32_t sheet = 0;
    const bool ok = hex ? yaze::util::ParseHexString(part, &sheet)
                        : absl::SimpleAtoi(part, &sheet);
    if (!ok || sheet >= gfx::kGraphicsSheetCapacity) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--%s: '%s' is not a sheet id (0-%zu)", flag,
                          std::string(part), gfx::kGraphicsSheetCapacity - 1));
    }
    sheets.insert(static_cast<uint16_t>(sheet));
  }
  return sheets;
}

}  // namespace

absl::Status GfxSheetInventoryCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  if (zelda3::UsesJapaneseGfxSheetTables(*rom)) {
    return absl::FailedPreconditionError(
        "This ROM uses the Japanese graphics pointer tables (header byte "
        "$7FD9 = 0); gfx-sheet-inventory supports US-table ROMs only");
  }

  std::optional<zelda3::GfxSheetWindowWorld> world;
  if (auto world_arg = parser.GetString("world"); world_arg.has_value()) {
    ASSIGN_OR_RETURN(world, zelda3::ParseGfxSheetWindowWorld(*world_arg));
  }

  zelda3::GfxSheetInventoryOptions options =
      core::BuildGfxSheetInventoryOptions(project_, world);
  options.window_world = world;
  if (auto reserved = parser.GetString("reserved"); reserved.has_value()) {
    ASSIGN_OR_RETURN(auto sheets, ParseSheetList(*reserved, "reserved"));
    options.reserved_sheets.insert(sheets.begin(), sheets.end());
  }
  if (auto flagged = parser.GetString("flagged"); flagged.has_value()) {
    ASSIGN_OR_RETURN(auto sheets, ParseSheetList(*flagged, "flagged"));
    options.flagged_sheets.insert(sheets.begin(), sheets.end());
  }
  if (auto csv_path = parser.GetString("labels-csv"); csv_path.has_value()) {
    std::ifstream file(*csv_path);
    if (!file) {
      return absl::NotFoundError("Cannot read --labels-csv " + *csv_path);
    }
    std::stringstream text;
    text << file.rdbuf();
    options.sprite_value_labels = zelda3::ParseSpritesetLabelCsv(text.str());
  }

  ASSIGN_OR_RETURN(const auto areas,
                   zelda3::CollectOverworldAreaGfxChecked(*rom));
  const auto rooms = zelda3::CollectRoomGfx(*rom);
  ASSIGN_OR_RETURN(const zelda3::GfxSheetInventory inventory,
                   zelda3::BuildGfxSheetInventory(*rom, areas, rooms, options));

  nlohmann::json document = nlohmann::json::object();
  document["rom"] = rom->filename();
  if (auto sha = zelda3::ComputeSha256(rom->filename()); sha.ok()) {
    document["rom_sha256"] = *sha;
  }
  nlohmann::json reserved_rules = nlohmann::json::object();
  for (uint16_t sheet : options.reserved_sheets) {
    reserved_rules[absl::StrFormat("0x%02X", sheet)] =
        "reserved by project config";
  }
  document["rules"] = {
      {"sprite_sheet", "spriteset value + 0x73 = gfx index"},
      {"dungeon_spriteset", "room header spriteset + 0x40 = spriteset index"},
      {"reserved", reserved_rules},
  };
  document.update(zelda3::GfxSheetInventoryToJson(inventory));

  if (auto out_path = parser.GetString("out"); out_path.has_value()) {
    std::ofstream out(*out_path, std::ios::trunc);
    if (!out) {
      return absl::PermissionDeniedError("Cannot write --out " + *out_path);
    }
    out << document.dump(1) << "\n";
    if (!out) {
      return absl::DataLossError("Failed writing --out " + *out_path);
    }
  }

  if (formatter.IsJson()) {
    for (const auto& [key, value] : document.items()) {
      formatter.AddRawJsonField(key, value.dump());
    }
    return absl::OkStatus();
  }

  // Text: one line per sprite sheet that has free space, then totals.
  int free_blocks = 0;
  int unreferenced = 0;
  for (const auto& sheet : inventory.sheets) {
    const auto free = sheet.FreeBlocks();
    free_blocks += static_cast<int>(free.size());
    unreferenced += sheet.unreferenced ? 1 : 0;
    if (!sheet.sprite_value.has_value() || free.empty()) {
      continue;
    }
    formatter.AddField(
        absl::StrFormat("sheet 0x%02X (value 0x%02X)", sheet.gfx,
                        *sheet.sprite_value),
        absl::StrFormat("%zu free 16x16 [%s]%s%s; spritesets %zu, areas %zu, "
                        "rooms %zu",
                        free.size(), absl::StrJoin(free, ","),
                        sheet.flagged ? " FLAGGED" : "",
                        sheet.labels.empty()
                            ? ""
                            : (" " + absl::StrJoin(sheet.labels, "; ")).c_str(),
                        sheet.usage.spritesets.size(),
                        sheet.usage.ow_areas_sprite.size(),
                        sheet.usage.rooms_sprite.size()));
  }
  formatter.AddField("sheets", static_cast<int>(inventory.sheets.size()));
  formatter.AddField("overworld_areas", static_cast<int>(areas.size()));
  formatter.AddField("rooms", static_cast<int>(rooms.size()));
  formatter.AddField("free_16x16_blocks", free_blocks);
  formatter.AddField("unreferenced_sheets", unreferenced);
  formatter.AddField("reserved_sheets",
                     static_cast<int>(options.reserved_sheets.size()));
  return absl::OkStatus();
}

absl::Status GfxSheetWorkspaceCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto sheet = parser.GetString("sheet");
  if (!sheet.has_value() || sheet->empty()) {
    return absl::InvalidArgumentError("--sheet <hex> is required");
  }
  return ParseSheetList(*sheet, "sheet").status();
}

absl::Status GfxSheetWorkspaceCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::InvalidArgumentError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(
      const auto sheets,
      ParseSheetList(parser.GetString("sheet").value_or(""), "sheet"));
  if (sheets.size() != 1) {
    return absl::InvalidArgumentError("--sheet expects one sheet id");
  }
  const uint16_t sheet_id = *sheets.begin();

  std::optional<zelda3::GfxSheetWindowWorld> world;
  if (auto world_arg = parser.GetString("world");
      world_arg.has_value() && !world_arg->empty()) {
    ASSIGN_OR_RETURN(world, zelda3::ParseGfxSheetWindowWorld(*world_arg));
  }

  zelda3::GfxSheetInventoryOptions options =
      core::BuildGfxSheetInventoryOptions(project_, world);
  options.window_world = world;
  ASSIGN_OR_RETURN(const auto areas,
                   zelda3::CollectOverworldAreaGfxChecked(*rom));
  const auto rooms = zelda3::CollectRoomGfx(*rom);
  ASSIGN_OR_RETURN(const auto inventory,
                   zelda3::BuildGfxSheetInventory(*rom, areas, rooms, options));

  const zelda3::TileAbstractionCatalog* tile16 = nullptr;
  std::optional<zelda3::TileAbstractionCatalog> owned_catalog;
  std::unique_ptr<zelda3::GameData> game_data;
  if (parser.HasFlag("include-tile16")) {
    game_data = std::make_unique<zelda3::GameData>();
    zelda3::LoadOptions gd_opts;
    gd_opts.expand_rom = false;
    RETURN_IF_ERROR(zelda3::LoadGameData(*rom, *game_data, gd_opts));
    zelda3::Overworld overworld(rom, game_data.get());
    RETURN_IF_ERROR(overworld.Load(rom));
    zelda3::TileAbstractionCatalogOptions cat_opts;
    cat_opts.resolve_graphics_sources = true;
    if (auto overlay_refs = overworld::CollectOverlayStreamTile16Refs(*rom);
        overlay_refs.ok()) {
      cat_opts.overlay_users = *overlay_refs;
    }
    ASSIGN_OR_RETURN(owned_catalog,
                     zelda3::BuildTileAbstractionCatalog(overworld, cat_opts));
    tile16 = &*owned_catalog;
  }

  std::vector<zelda3::GfxSheetObjectHit> object_hits;
  if (parser.HasFlag("include-room-objects")) {
    object_hits =
        zelda3::CollectRoomObjectHitsForSheet(rom, inventory, sheet_id);
  }

  ASSIGN_OR_RETURN(const auto report,
                   zelda3::BuildGfxSheetConsumerReport(inventory, sheet_id,
                                                       tile16, object_hits));
  formatter.AddField("sheet", absl::StrFormat("0x%02X", report.sheet_id));
  formatter.AddField("engine_loaded", report.engine_loaded);
  formatter.AddField("reserved", report.reserved);
  formatter.AddField("free_16x16_blocks", report.free_16x16_blocks);
  formatter.AddField("shared_sheet_domains", report.shared_sheet_domains);
  formatter.AddField("consumer_count",
                     static_cast<int>(report.consumers.size()));
  if (report.shared_sheet_domains > 1) {
    formatter.AddField(
        "shared_warning",
        "Sheet is used by more than one domain (overworld, dungeon, sprite, "
        "or engine). Edits affect every consumer.");
  }
  formatter.BeginArray("consumers");
  for (const auto& row : report.consumers) {
    formatter.BeginObject();
    formatter.AddField("kind", row.kind);
    formatter.AddField("id", row.id);
    formatter.AddField("label", row.label);
    if (row.context_id >= 0) {
      formatter.AddField("context_id", row.context_id);
    }
    if (row.has_tile16) {
      formatter.AddField("tile16", absl::StrFormat("0x%03X", row.tile16_id));
      formatter.AddField("page_local", row.page_local);
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  return absl::OkStatus();
}

}  // namespace cli
}  // namespace yaze
