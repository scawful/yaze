#include "cli/handlers/game/overworld_commands.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "app/gfx/types/snes_color.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "cli/handlers/game/overworld_sprite_edit_commands.h"
#include "cli/handlers/game/overworld_structure_audits.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "cli/util/hex_util.h"
#include "cli/util/sprite_label_fields.h"
#include "core/features.h"
#include "core/gfx_sheet_source.h"
#include "core/project.h"
#include "core/rom_settings.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/native_overworld_endpoint_io.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "util/macro.h"
#include "util/rom_hash.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/expanded_overworld_terrain_source.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/overworld/special_entrance_inspector.h"

namespace yaze {
namespace cli {
namespace handlers {

using util::ParseHexString;

namespace {

absl::Status ValidateMapId(int map_id, int map_count) {
  if (map_id < 0 || map_id >= map_count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Map ID out of range: 0x%02X", map_id));
  }
  return absl::OkStatus();
}

// IDs (map, screen, tile) are hex like every other overworld command;
// coordinates are decimal with an optional 0x prefix (ArgumentParser::GetInt),
// matching the dungeon and overworld-sprite editing commands.
absl::StatusOr<int> ParseMapIdArg(const resources::ArgumentParser& parser,
                                  const std::string& name,
                                  int map_count = zelda3::kNumOverworldMaps) {
  const auto value = parser.GetString(name);
  int map_id = 0;
  if (!value.has_value() || !ParseHexString(*value, &map_id)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--%s must be a hex map id (e.g. 0x40 or 40)", name));
  }
  RETURN_IF_ERROR(ValidateMapId(map_id, map_count));
  return map_id;
}

// Only a validated native directory admits tail maps before model loading.
// Other commands retain their existing standard160 parsing by default.
int TileCommandMapCount(const Rom* rom) {
  if (rom) {
    const auto layout = rom->InspectLyraLayout();
    if (rom::IsNativeSpecialOverworldLayout(layout))
      return layout.capacity;
  }
  return zelda3::kNumOverworldMaps;
}

absl::StatusOr<int> ParseTileIdArg(const resources::ArgumentParser& parser) {
  const auto value = parser.GetString("tile");
  int tile_id = 0;
  if (!value.has_value() || !ParseHexString(*value, &tile_id)) {
    return absl::InvalidArgumentError(
        "--tile must be a hex tile16 id (e.g. 0x0255)");
  }
  if (tile_id < 0 || tile_id > 0xFFFF) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Tile ID out of range: 0x%X", tile_id));
  }
  return tile_id;
}

absl::StatusOr<int> ParseCoordinateArg(const resources::ArgumentParser& parser,
                                       const std::string& name) {
  auto value = parser.GetInt(name);
  if (!value.ok()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--%s must be a decimal tile coordinate (or 0x-prefixed hex): %s", name,
        value.status().message()));
  }
  return *value;
}

void AddTileLocationFields(resources::OutputFormatter& formatter,
                           const overworld::AreaTileLocation& location) {
  formatter.AddHexField("map_id", location.map_id, 2);
  formatter.AddField("world", overworld::WorldName(location.world));
  formatter.AddHexField("parent_area", location.parent_map, 2);
  formatter.AddField("area_tiles", absl::StrFormat("%dx%d", location.area_width,
                                                   location.area_height));
  formatter.AddField("x", location.area_x);
  formatter.AddField("y", location.area_y);
  formatter.AddHexField("screen", location.screen_id, 2);
  formatter.AddField("screen_x", location.screen_x);
  formatter.AddField("screen_y", location.screen_y);
  formatter.AddField("world_x", location.world_x);
  formatter.AddField("world_y", location.world_y);
}

// Mirrors OverworldEditor::Save's map path: rebuild the tile32 table from the
// edited tile16 grid, then write tile32 definitions (vanilla or expanded
// layout) and the compressed screens. Tile16 definitions are untouched.
absl::Status SaveOverworldTileGrid(Rom& rom, zelda3::Overworld& overworld) {
  overworld.ReResolveLayoutFromRom();
  const auto& layout = overworld.resolved_layout();
  if (rom::IsNativeSpecialOverworldLayout(layout.lyra_layout))
    return overworld.SaveNativeTerrain();
  RETURN_IF_ERROR(layout.CheckOperation(
      zelda3::OverworldLayoutDomain::kTerrainPointers,
      zelda3::OverworldLayoutOperation::kSerialize, -1, 0));
  const auto profile = zelda3::ToOverworldRomProfile(layout);
  RETURN_IF_ERROR(overworld.CreateTile32Tilemap());
  if (profile.has_expanded_tile32) {
    RETURN_IF_ERROR(overworld.SaveMap32Expanded());
  } else {
    RETURN_IF_ERROR(overworld.SaveMap32Tiles());
  }
  return overworld.SaveOverworldMaps();
}

// Reload the saved bytes and require every world's tile16 grid to match the
// edited grid exactly.
absl::Status VerifyTileGridRoundTrip(const Rom& rom,
                                     const zelda3::Overworld& expected) {
  Rom reloaded;
  Rom::LoadOptions options;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(reloaded.LoadFromData(rom.vector(), options));
  reloaded.AdoptExperimentalPageTile16(rom);
  zelda3::Overworld actual(&reloaded);
  RETURN_IF_ERROR(actual.Load(&reloaded));
  const auto want = expected.map_tiles();
  const auto got = actual.map_tiles();
  const zelda3::OverworldBlockset* want_worlds[] = {
      &want.light_world, &want.dark_world, &want.special_world};
  const zelda3::OverworldBlockset* got_worlds[] = {
      &got.light_world, &got.dark_world, &got.special_world};
  for (int world = 0; world < 3; ++world) {
    const auto& w = *want_worlds[world];
    const auto& g = *got_worlds[world];
    if (w.size() != g.size()) {
      return absl::DataLossError("Reloaded tile grid has a different size");
    }
    for (size_t x = 0; x < w.size(); ++x) {
      if (w[x] == g[x]) {
        continue;
      }
      for (size_t y = 0; y < w[x].size() && y < g[x].size(); ++y) {
        if (w[x][y] != g[x][y]) {
          return absl::DataLossError(absl::StrFormat(
              "Saved overworld does not read back: %s World tile (%d,%d) is "
              "0x%04X, expected 0x%04X",
              overworld::WorldName(world), static_cast<int>(x),
              static_cast<int>(y), g[x][y], w[x][y]));
        }
      }
      return absl::DataLossError("Reloaded tile grid column size differs");
    }
  }
  return absl::OkStatus();
}

struct TileEdit {
  overworld::AreaTileLocation location;
  uint16_t tile_id = 0;
};

// Reads each edited position back from a fresh load of `rom`'s bytes.
absl::StatusOr<std::vector<uint16_t>> ReadBackTiles(
    const Rom& rom, const std::vector<TileEdit>& edits) {
  Rom reloaded;
  Rom::LoadOptions options;
  options.load_resource_labels = false;
  RETURN_IF_ERROR(reloaded.LoadFromData(rom.vector(), options));
  reloaded.AdoptExperimentalPageTile16(rom);
  zelda3::Overworld actual(&reloaded);
  RETURN_IF_ERROR(actual.Load(&reloaded));
  std::vector<uint16_t> tiles;
  tiles.reserve(edits.size());
  for (const auto& edit : edits) {
    ASSIGN_OR_RETURN(const uint16_t tile,
                     overworld::ReadAreaTile(actual, edit.location));
    tiles.push_back(tile);
  }
  return tiles;
}

struct TileBatchApplyOptions {
  bool do_write = false;
  bool mock_rom = false;
  std::string output_path;
  bool check_placements = false;
  bool fail_on_placement_error = false;
  std::string allow_placement_at;
};

// A terrain edit cannot reorder sprites. Compare the collision problem at the
// same actor, never the Tile16 number, graphics, or frequency of a pattern.
using PlacementKey = std::tuple<int, int, int, int, int, int, std::string>;
PlacementKey PlacementIdentity(const PlacementFinding& f) {
  return {f.parent_map, f.phase, f.list_index, f.sprite_id, f.x, f.y, f.kind};
}

absl::Status RunAndFormatPlacementAuditForMaps(
    zelda3::Overworld& overworld, const std::set<int>& parent_maps,
    const TileBatchApplyOptions& opts, const std::set<PlacementKey>& baseline,
    resources::OutputFormatter& formatter) {
  int new_errors = 0;
  int blocked = 0;
  std::string first_blocked;
  int total_placements = 0;
  int total_ok = 0;
  int total_errors = 0;
  int total_warnings = 0;
  nlohmann::json checked_maps = nlohmann::json::array();
  nlohmann::json findings_json = nlohmann::json::array();

  for (int parent_map : parent_maps) {
    checked_maps.push_back(absl::StrFormat("0x%02X", parent_map));
    PlacementAuditOptions audit_opts;
    audit_opts.only_map = parent_map;
    ASSIGN_OR_RETURN(const auto report,
                     RunOverworldPlacementAudit(overworld, audit_opts));
    total_placements += report.placements_scanned;
    total_ok += report.ok_count;
    total_errors += report.error_count;
    total_warnings += report.warning_count;
    for (const auto& f : report.findings) {
      const bool introduced =
          f.severity == "error" && !baseline.count(PlacementIdentity(f));
      const auto anchor =
          absl::StrFormat("0x%02X,%d,%d", f.parent_map, f.x, f.y);
      const bool allowed = introduced && !opts.fail_on_placement_error &&
                           opts.allow_placement_at == anchor;
      if (introduced)
        ++new_errors;
      if (f.severity == "error" &&
          (opts.fail_on_placement_error || (introduced && !allowed))) {
        ++blocked;
        if (first_blocked.empty()) {
          first_blocked =
              absl::StrFormat("%s phase %d: %s", anchor, f.phase, f.detail);
        }
      }
      nlohmann::json fj = {
          {"introduced", introduced},
          {"allowed", allowed},
          {"severity", f.severity},
          {"kind", f.kind},
          {"parent_map", absl::StrFormat("0x%02X", f.parent_map)},
          {"map", absl::StrFormat("0x%02X", f.map_id)},
          {"phase", f.phase},
          {"x", f.x},
          {"y", f.y},
          {"sprite_id", absl::StrFormat("0x%02X", f.sprite_id)},
          {"habitat", f.habitat},
          {"detail", f.detail},
      };
      if (f.has_tile16) {
        fj["tile16"] = absl::StrFormat("0x%03X", f.tile16);
      }
      findings_json.push_back(std::move(fj));
    }
  }

  nlohmann::json audit_obj = {
      {"new_error_count", new_errors},
      {"blocked_count", blocked},
      {"maps_checked", std::move(checked_maps)},
      {"placements_scanned", total_placements},
      {"ok_count", total_ok},
      {"error_count", total_errors},
      {"warning_count", total_warnings},
      {"findings", std::move(findings_json)},
  };
  if (opts.check_placements || total_errors || total_warnings)
    formatter.AddRawJsonField("placement_audit", audit_obj.dump());
  if (blocked) {
    formatter.AddField("write_status", "refused");
    return absl::FailedPreconditionError(absl::StrFormat(
        "Placement audit blocked %d sprite error(s). First at %s. "
        "Nothing was written.",
        blocked, first_blocked));
  }
  return absl::OkStatus();
}

// Dry-run and --write run the same save path on the in-memory ROM and verify
// that a fresh load reads back the edited grid; only --write commits it. All
// edits share one transaction, one save and one backup. With `readback`, each
// edited position is also read from a fresh load of the verified image.
absl::Status ApplyTileEdits(Rom& rom, zelda3::Overworld& overworld,
                            const std::vector<TileEdit>& edits,
                            const TileBatchApplyOptions& apply_opts,
                            resources::OutputFormatter& formatter,
                            std::vector<uint16_t>* readback = nullptr) {
  std::vector<const TileEdit*> pending;
  std::set<int> touched_parents;
  for (const auto& edit : edits) {
    touched_parents.insert(edit.location.parent_map);
    ASSIGN_OR_RETURN(const uint16_t before,
                     overworld::ReadAreaTile(overworld, edit.location));
    if (before != edit.tile_id)
      pending.push_back(&edit);
  }
  std::set<PlacementKey> baseline;
  if (!pending.empty() || apply_opts.check_placements) {
    for (int parent : touched_parents) {
      PlacementAuditOptions options;
      options.only_map = parent;
      ASSIGN_OR_RETURN(const auto before,
                       RunOverworldPlacementAudit(overworld, options));
      for (const auto& f : before.findings) {
        if (f.severity == "error")
          baseline.insert(PlacementIdentity(f));
      }
    }
  }
  if (pending.empty()) {
    if (apply_opts.check_placements) {
      RETURN_IF_ERROR(RunAndFormatPlacementAuditForMaps(
          overworld, touched_parents, apply_opts, baseline, formatter));
    }
    formatter.AddField("write_status", "not-needed");
    if (readback != nullptr) {
      ASSIGN_OR_RETURN(*readback, ReadBackTiles(rom, edits));
    }
    return absl::OkStatus();
  }

  const std::vector<uint8_t> before_rom = rom.vector();
  overworld.ReResolveLayoutFromRom();
  std::set<int> checked_maps;
  for (const TileEdit* edit : pending) {
    if (!checked_maps.insert(edit->location.map_id).second)
      continue;
    RETURN_IF_ERROR(overworld.resolved_layout().CheckOperation(
        zelda3::OverworldLayoutDomain::kTerrainPointers,
        zelda3::OverworldLayoutOperation::kMutateModel, edit->location.map_id,
        0));
  }
  ScopedRomTransaction transaction(rom);
  auto rollback_baseline =
      absl::MakeCleanup([&] { overworld.RollbackSavedMapTiles(); });
  for (const TileEdit* edit : pending) {
    RETURN_IF_ERROR(
        overworld::WriteAreaTile(overworld, edit->location, edit->tile_id));
  }
  RETURN_IF_ERROR(RunAndFormatPlacementAuditForMaps(
      overworld, touched_parents, apply_opts, baseline, formatter));
  RETURN_IF_ERROR(SaveOverworldTileGrid(rom, overworld));
  RETURN_IF_ERROR(VerifyTileGridRoundTrip(rom, overworld));
  if (readback != nullptr) {
    ASSIGN_OR_RETURN(*readback, ReadBackTiles(rom, edits));
  }

  // Every changed byte must fall inside the regions an overworld map save is
  // documented to own (tile32 quadrants, tile16 table, compressed map banks
  // and their pointer tables); anything else fails closed.
  const auto save_ranges = overworld.GetProjectedWriteRanges();
  const auto& after_rom = rom.vector();
  int changed_bytes = 0;
  int changed_ranges = 0;
  int outside_bytes = 0;
  size_t first_outside = 0;
  bool in_range = false;
  for (size_t i = 0; i < after_rom.size(); ++i) {
    const bool differs =
        i >= before_rom.size() || after_rom[i] != before_rom[i];
    changed_bytes += differs ? 1 : 0;
    changed_ranges += (differs && !in_range) ? 1 : 0;
    in_range = differs;
    if (!differs) {
      continue;
    }
    bool owned = false;
    for (const auto& [start, end] : save_ranges) {
      owned |= i >= start && i < end;
    }
    if (!owned && outside_bytes++ == 0) {
      first_outside = i;
    }
  }
  formatter.AddField("changed_bytes", changed_bytes);
  formatter.AddField("changed_ranges", changed_ranges);
  formatter.AddField("bytes_outside_save_ranges", outside_bytes);
  if (outside_bytes > 0) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Overworld save changed %d byte(s) outside its documented ranges, "
        "first at PC $%06X; nothing was written",
        outside_bytes, first_outside));
  }
  formatter.AddField("verified_grid", true);

  if (!apply_opts.do_write) {
    formatter.AddField("write_status", "dry-run");
    return absl::OkStatus();  // the transaction restores the ROM
  }
  if (apply_opts.mock_rom) {
    formatter.AddField("save_status", "mock-rom-skipped");
    return absl::OkStatus();
  }

  const std::string dest_path =
      apply_opts.output_path.empty() ? rom.filename() : apply_opts.output_path;
  Rom::SaveSettings save_settings;
  save_settings.filename = dest_path;
  save_settings.require_backup = true;
  RETURN_IF_ERROR(rom.SaveToFile(save_settings));
  overworld.CommitSavedMapTiles();
  transaction.Commit();
  formatter.AddField("save_status", "saved");
  if (!apply_opts.output_path.empty()) {
    formatter.AddField("output_file", dest_path);
  }

  // The file on disk must be exactly the verified image.
  Rom reopened;
  RETURN_IF_ERROR(reopened.LoadFromFile(dest_path));
  if (reopened.vector() != rom.vector()) {
    return absl::DataLossError(
        "Saved ROM file differs from the verified image");
  }
  formatter.AddField("verified_reload", true);
  return absl::OkStatus();
}

absl::Status ApplyTileEdit(Rom& rom, zelda3::Overworld& overworld,
                           const overworld::AreaTileLocation& location,
                           uint16_t tile_id, bool do_write, bool mock_rom,
                           const resources::ArgumentParser& parser,
                           resources::OutputFormatter& formatter) {
  TileBatchApplyOptions opts;
  opts.do_write = do_write;
  opts.mock_rom = mock_rom;
  opts.allow_placement_at = parser.GetString("allow-placement-at").value_or("");
  opts.fail_on_placement_error = parser.HasFlag("fail-on-placement-error");
  opts.check_placements =
      opts.fail_on_placement_error || parser.HasFlag("check-placements");
  return ApplyTileEdits(rom, overworld, {TileEdit{location, tile_id}}, opts,
                        formatter);
}

}  // namespace

absl::Status OverworldInspectSpecialEntrancesCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const int map_id,
                   ParseMapIdArg(parser, "map", TileCommandMapCount(rom)));
  zelda3::Overworld overworld(rom);
  RETURN_IF_ERROR(overworld.Load(rom));
  const auto inspection =
      zelda3::InspectSpecialEntrances(*rom, overworld, map_id);
  formatter.BeginObject("Special Entrances");
  formatter.AddField("available", inspection.available);
  formatter.AddField("provenance", inspection.provenance);
  formatter.AddField("limitation", inspection.limitation);
  formatter.AddField("overlay_may_replace_tiles",
                     inspection.overlay_may_replace_tiles);
  formatter.AddHexField("map_id", map_id, 2);
  formatter.AddHexField("parent_area", inspection.parent_area, 2);
  formatter.AddField("match_count",
                     static_cast<int>(inspection.matches.size()));
  formatter.BeginArray("matches");
  for (const auto& match : inspection.matches) {
    const auto& row = inspection.rows[match.row_index];
    formatter.BeginObject();
    formatter.AddHexField("screen_id", match.screen_id, 2);
    formatter.AddHexField("source_area", match.parent_area, 2);
    formatter.AddField("tile_x", match.tile_x);
    formatter.AddField("tile_y", match.tile_y);
    formatter.AddField("world_x", match.world_x);
    formatter.AddField("world_y", match.world_y);
    formatter.AddHexField("map16_id", match.tile16_id, 3);
    formatter.AddHexField("first_word", match.first_word, 4);
    formatter.AddHexField("masked_trigger", match.masked_trigger, 3);
    formatter.AddHexField("destination_marker", row.destination_marker, 4);
    formatter.AddHexField("arrival_direction", row.direction, 4);
    if (row.destination_area >= 0) {
      formatter.AddHexField("destination_area", row.destination_area, 2);
    } else {
      formatter.AddField("destination_area", "unresolved");
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();
  return absl::OkStatus();
}

namespace {

using ImportPaletteKey = std::pair<std::string, int>;

absl::StatusOr<int> ImportPaletteSetIndex(const zelda3::Overworld& world,
                                          const zelda3::GameData& data,
                                          int row) {
  const int64_t pc = world.version_constants().kOverworldMapPaletteGroup +
                     static_cast<int64_t>(row) * 4;
  const int64_t offset = pc - world.version_constants().kDungeonPalettesGroups;
  if (offset < 0 || offset % 4 ||
      offset / 4 >= static_cast<int64_t>(data.paletteset_ids.size()))
    return absl::FailedPreconditionError(
        "Palette group is outside the supported GameData table");
  return static_cast<int>(offset / 4);
}

absl::StatusOr<std::array<uint8_t, 4>> ImportPaletteSetBytes(
    const zelda3::Overworld& world, const zelda3::GameData& data, int row) {
  if (data.overworld_palette_layout &&
      data.overworld_palette_layout->has_palette_set_extension() &&
      row >= gfx::palette_group_internal::OverworldPaletteLayout::
                 kLegacyPaletteSetCount) {
    ASSIGN_OR_RETURN(
        const uint32_t pc,
        data.overworld_palette_layout->ResolvePaletteSetAddress(
            row, world.version_constants().kOverworldMapPaletteGroup,
            world.rom()->size()));
    std::array<uint8_t, 4> bytes{};
    for (int i = 0; i < 4; ++i) {
      bytes[i] = (*world.rom())[pc + i];
    }
    return bytes;
  }
  ASSIGN_OR_RETURN(const int index, ImportPaletteSetIndex(world, data, row));
  return data.paletteset_ids[index];
}

// LoadPalette reads the preceding physical raw row, not that page's inherited
// parent profile. Native per-screen appearance also changes the preceding ID.
absl::StatusOr<int> ImportPreviousPaletteRow(const zelda3::Overworld& world,
                                             int map) {
  const auto* page = world.overworld_map(map);
  if (page->parent() == 0)
    return 0;
  const int previous =
      (page->uses_native_screen_appearance() ? map : page->parent()) - 1;
  const auto layout = world.rom()->InspectLyraLayout();
  if (rom::IsNativeSpecialOverworldLayout(layout)) {
    const auto row = rom::LyraLayoutRecord(layout, world.rom()->data(),
                                           world.rom()->size(), 31, previous);
    if (!row)
      return absl::FailedPreconditionError(
          "Previous native palette row is unavailable");
    return (*row)[0];
  }
  const auto version = zelda3::OverworldVersionHelper::GetVersion(*world.rom());
  const int table = zelda3::OverworldVersionHelper::SupportsAreaEnum(version)
                        ? zelda3::kOverworldPalettesScreenToSetNew
                        : zelda3::kOverworldMapPaletteIds;
  ASSIGN_OR_RETURN(const auto row, world.rom()->ReadByte(table + previous));
  return row;
}

absl::StatusOr<std::set<int>> ImportPaletteRows(const zelda3::Overworld& world,
                                                const zelda3::GameData& data,
                                                int map) {
  const auto* page = world.overworld_map(map);
  std::set<int> rows = {page->area_palette()};
  ASSIGN_OR_RETURN(const auto selectors,
                   ImportPaletteSetBytes(world, data, page->area_palette()));
  if (page->area_render_properties().main_palette == 0xFF ||
      std::find(selectors.begin(), selectors.begin() + 3, 0xFF) !=
          selectors.begin() + 3) {
    ASSIGN_OR_RETURN(const int previous, ImportPreviousPaletteRow(world, map));
    rows.insert(previous);
  }
  return rows;
}

absl::StatusOr<std::set<ImportPaletteKey>> ImportPaletteDependencies(
    const zelda3::Overworld& world, const zelda3::GameData& data, int map) {
  std::set<ImportPaletteKey> result;
  const auto* page = world.overworld_map(map);
  ASSIGN_OR_RETURN(auto selectors,
                   ImportPaletteSetBytes(world, data, page->area_palette()));
  int main = page->area_render_properties().main_palette;
  if (main == 0xFF || std::find(selectors.begin(), selectors.begin() + 3,
                                0xFF) != selectors.begin() + 3) {
    ASSIGN_OR_RETURN(const int row, ImportPreviousPaletteRow(world, map));
    ASSIGN_OR_RETURN(const auto previous_selectors,
                     ImportPaletteSetBytes(world, data, row));
    for (int slot = 0; slot < 3; ++slot)
      if (selectors[slot] == 0xFF)
        selectors[slot] = previous_selectors[slot];
    // GetPalette applies the first selector of the previous row to any
    // remaining $FF auxiliary/main selector.
    for (int slot = 0; slot < 2; ++slot)
      if (selectors[slot] == 0xFF)
        selectors[slot] = previous_selectors[0];
    if (main == 0xFF)
      main = previous_selectors[0];
  }
  result.emplace("ow_main", main);
  for (int slot = 0; slot < 2; ++slot)
    result.emplace("ow_aux", selectors[slot]);
  const bool bound_anim = data.overworld_palette_layout &&
                          data.overworld_palette_layout->has_anim_extension();
  result.emplace("ow_animated", bound_anim ? static_cast<int>(selectors[2])
                                           : std::min<int>(selectors[2], 13));
  return result;
}

using ImportBackgroundPalette =
    std::map<ImportPaletteKey, std::vector<uint16_t>>;

absl::StatusOr<ImportBackgroundPalette> ImportBackgroundPaletteSnapshot(
    const zelda3::Overworld& world, const zelda3::GameData& data, int map) {
  ASSIGN_OR_RETURN(const auto dependencies,
                   ImportPaletteDependencies(world, data, map));
  ImportBackgroundPalette snapshot;
  for (const auto& key : dependencies) {
    const auto* group = data.palette_groups.get_group(key.first);
    if (!group || key.second < 0 || key.second >= group->size())
      return absl::OutOfRangeError(absl::StrFormat(
          "Map $%02X background palette %s/$%02X is unavailable", map,
          key.first, key.second));
    const auto& palette = group->palette_ref(key.second);
    auto& words = snapshot[key];
    for (int color = 0; color < palette.size(); ++color)
      words.push_back(palette[color].snes());
  }
  return snapshot;
}

absl::Status CheckImportInputUnchanged(const std::filesystem::path& path,
                                       const std::vector<uint8_t>& expected) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    return absl::FailedPreconditionError("Import input is no longer readable");
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
  if (bytes != expected)
    return absl::FailedPreconditionError(
        "Import input changed or has a copier header; nothing was published");
  return absl::OkStatus();
}

constexpr char kNativeSourceSchema[] =
    "yaze.special-overworld-native-source.experimental-v2";

int RequireJsonInt(const nlohmann::json& value, const char* field, int min,
                   int max) {
  if (!value.is_number_integer() || value.get<int64_t>() < min ||
      value.get<int64_t>() > max)
    throw std::out_of_range(absl::StrFormat(
        "%s must be an integer in range %d..%d", field, min, max));
  return value.get<int>();
}

// Special-page grid cell in the same order the native-source export writes
// `pages[].tiles`: row-major 32x32.
uint16_t& SpecialPageCell(zelda3::OverworldBlockset& grid, int map, int x,
                          int y) {
  return grid[(map % 8) * 32 + x][((map % 64) / 8) * 32 + y];
}

// Profile fields --apply-native-profiles may change, with their native
// directory tables: 1, 5, 6, 31, 410 and 411.
constexpr std::array<const char*, 6> kAppliedProfileFields = {
    "background_color", "subscreen_overlay", "graphics_sheets",
    "palette_set",      "appearance_flags",  "background_palette_words"};
constexpr std::array<uint16_t, 6> kAppliedProfileTables = {1,  5,   6,
                                                           31, 410, 411};

std::vector<std::string> ProfileDifferences(const nlohmann::json& expected,
                                            const nlohmann::json& recorded) {
  std::vector<std::string> fields;
  for (const auto& [key, value] : expected.items())
    if (!recorded.contains(key) || recorded.at(key) != value)
      fields.push_back(key);
  for (const auto& [key, value] : recorded.items())
    if (!expected.contains(key))
      fields.push_back(key);
  return fields;
}

// Sets the applied fields of `map` in `snapshot` from a requested profile.
// Values the model refuses (appearance flags, colors) are left to
// RestoreNativeAreaSnapshot.
void SetAppliedProfile(const nlohmann::json& requested, int map,
                       zelda3::OverworldAreaSnapshot& snapshot) {
  auto& page = snapshot.pages[map];
  page.background = static_cast<uint16_t>(RequireJsonInt(
      requested.at("background_color"), "background_color", 0, 0x7FFF));
  page.overlay = static_cast<uint16_t>(RequireJsonInt(
      requested.at("subscreen_overlay"), "subscreen_overlay", 0, 0xFFFF));
  const auto& sheets = requested.at("graphics_sheets");
  if (!sheets.is_array() || sheets.size() != page.graphics.size())
    throw std::out_of_range("graphics_sheets must list 8 sheets");
  for (size_t slot = 0; slot < page.graphics.size(); ++slot)
    page.graphics[slot] = static_cast<uint8_t>(
        RequireJsonInt(sheets[slot], "graphics_sheets", 0, 0xFF));
  snapshot.profiles[map].palette = static_cast<uint8_t>(
      RequireJsonInt(requested.at("palette_set"), "palette_set", 0, 0xFF));
  page.appearance_flags = static_cast<uint8_t>(RequireJsonInt(
      requested.at("appearance_flags"), "appearance_flags", 0, 0xFF));
  const auto& words = requested.at("background_palette_words");
  if (!words.is_array() || words.size() != page.appearance_bg_palette.size())
    throw std::out_of_range("background_palette_words must list 128 colors");
  for (size_t i = 0; i < page.appearance_bg_palette.size(); ++i)
    page.appearance_bg_palette[i] = static_cast<uint16_t>(
        RequireJsonInt(words[i], "background_palette_words", 0, 0xFFFF));
}

// Selected special pages from a native-source export: grids plus page Tile16
// definitions. Graphics and palette data are never written. A page whose
// recorded profile differs from the target is refused unless
// --apply-native-profiles is set; then the page's `expected_source_profile`
// must equal the target and only the applied fields may change.
absl::Status ImportNativeSourcePages(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& context,
    const project::YazeProject* project) {
  if (!parser.HasLyraWriteAdmission())
    return absl::FailedPreconditionError(
        "--native-source requires --allow-lyra-layout-writes (or "
        "--experimental-page-tile16)");
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError(
        "Target must be a loaded native overworld");
  const bool apply_profiles = parser.HasFlag("apply-native-profiles");
  const auto saved_addresses = core::RomSettings::Get().address_overrides();
  if (project)
    core::RomSettings::Get().SetAddressOverrides(
        project->rom_address_overrides);
  auto restore_addresses = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(saved_addresses); });
  ASSIGN_OR_RETURN(const auto output, resources::ResolveStableArtifactPath(
                                          *parser.GetString("output")));
  ASSIGN_OR_RETURN(
      const auto source_path,
      resources::ResolveStableArtifactPath(*parser.GetString("native-source")));
  RETURN_IF_ERROR(
      resources::RejectArtifactRomAliases("output", output, context));
  ASSIGN_OR_RETURN(const bool source_alias,
                   resources::PathsAlias(output, source_path));
  if (source_alias)
    return absl::InvalidArgumentError("--output aliases the native source");
  std::error_code ec;
  if (std::filesystem::exists(output, ec) || ec)
    return absl::AlreadyExistsError("--output must be a new file");

  constexpr uintmax_t kMaxSourceBytes = 8 * 1024 * 1024;
  const auto source_size = std::filesystem::file_size(source_path, ec);
  if (ec || source_size > kMaxSourceBytes)
    return absl::InvalidArgumentError(
        "--native-source must be a readable file of at most 8 MiB");
  std::ifstream source_file(source_path, std::ios::binary);
  if (!source_file)
    return absl::InvalidArgumentError("--native-source is not readable");
  const std::string text((std::istreambuf_iterator<char>(source_file)), {});
  if (text.size() != source_size)
    return absl::FailedPreconditionError(
        "--native-source changed while it was read");
  const std::string source_sha256 = core::ComputeSourceArtifactSha256(text);
  if (source_sha256 !=
      absl::AsciiStrToLower(*parser.GetString("native-source-sha256")))
    return absl::FailedPreconditionError(
        "--native-source does not match --native-source-sha256");

  Rom::LoadOptions rom_options;
  rom_options.load_resource_labels = false;
  Rom staged;
  RETURN_IF_ERROR(staged.LoadFromData(rom->vector(), rom_options));
  staged.EnableExperimentalPageTile16();
  const auto target_bytes = rom->vector();
  const auto layout = staged.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(layout) || layout.revision != 5 ||
      std::none_of(layout.entries.begin(), layout.entries.end(),
                   [](const auto& entry) {
                     return entry.id == rom::kNativePageTile16TableId;
                   }))
    return absl::FailedPreconditionError(
        "--native-source requires a native revision-5 overworld with page "
        "Tile16 storage");
  zelda3::Overworld target(&staged);
  RETURN_IF_ERROR(target.Load(&staged));
  ASSIGN_OR_RETURN(const auto snapshot, target.CaptureNativeAreaSnapshot());
  const int map_count = target.materialized_map_count();
  const int tile_count = static_cast<int>(target.tiles16().size());

  std::set<int> selected;
  for (absl::string_view part :
       absl::StrSplit(*parser.GetString("maps"), ',')) {
    int map = -1;
    if (!ParseHexString(std::string(part), &map) || map < 0x80 ||
        map >= map_count || !selected.insert(map).second)
      return absl::InvalidArgumentError(
          "--maps requires unique in-range hex special page IDs");
  }
  if (selected.empty())
    return absl::InvalidArgumentError("--maps is empty");

  // The whole manifest is validated before the model changes, including pages
  // outside the selection.
  std::map<int, std::vector<uint16_t>> source_tiles;
  auto desired = snapshot;
  try {
    const auto source = nlohmann::json::parse(text);
    if (!source.is_object() || source.at("schema") != kNativeSourceSchema ||
        source.at("directory_revision") != 5 ||
        source.at("materialized_map_count") != map_count ||
        source.at("runtime_supported") != false)
      return absl::FailedPreconditionError(
          "Native source must be an experimental-v2 revision-5 export for this "
          "map count");
    const auto& pages = source.at("pages");
    if (!pages.is_array() || pages.empty())
      return absl::InvalidArgumentError("Native source has no pages");
    std::map<int, const nlohmann::json*> by_map;
    for (const auto& page : pages) {
      if (!page.is_object())
        return absl::InvalidArgumentError(
            "Native source page is not an object");
      const int map =
          RequireJsonInt(page.at("map_id"), "map_id", 0x80, map_count - 1);
      RequireJsonInt(page.at("parent_map_id"), "parent_map_id", 0,
                     map_count - 1);
      if (!page.at("source_profile").is_object())
        return absl::InvalidArgumentError(
            "Native source page requires a source_profile");
      const auto& tiles = page.at("tiles");
      if (!tiles.is_array() || tiles.size() != 32 * 32)
        return absl::InvalidArgumentError(absl::StrFormat(
            "Native source page $%02X requires 1024 tiles", map));
      std::vector<uint16_t> cells;
      cells.reserve(tiles.size());
      for (const auto& tile : tiles)
        cells.push_back(static_cast<uint16_t>(
            RequireJsonInt(tile, "tile", 0, tile_count - 1)));
      if (!by_map.emplace(map, &page).second)
        return absl::InvalidArgumentError(
            absl::StrFormat("Native source repeats page $%02X", map));
      if (selected.count(map)) {
        source_tiles.emplace(map, std::move(cells));
      } else if (apply_profiles) {
        const auto preimage = page.contains("expected_source_profile")
                                  ? page.at("expected_source_profile")
                                  : zelda3::NativeSourcePageProfile(
                                        snapshot, layout.revision, map);
        if (page.at("source_profile") != preimage)
          return absl::FailedPreconditionError(absl::StrFormat(
              "Native source requests a profile change on unselected page "
              "$%02X",
              map));
      }
    }
    for (int map : selected) {
      const auto found = by_map.find(map);
      if (found == by_map.end())
        return absl::FailedPreconditionError(
            absl::StrFormat("Native source has no page $%02X", map));
      const int parent = target.overworld_map(map)->parent();
      for (int other = 0; other < map_count; ++other)
        if (target.overworld_map(other)->parent() == parent &&
            !selected.count(other))
          return absl::FailedPreconditionError(
              "Select every physical page of each imported area");
      if (found->second->at("parent_map_id") != parent)
        return absl::FailedPreconditionError(absl::StrFormat(
            "Native source page $%02X belongs to a different area", map));
      const auto expected =
          zelda3::NativeSourcePageProfile(snapshot, layout.revision, map);
      const auto& recorded = found->second->at("source_profile");
      if (!apply_profiles) {
        if (recorded != expected)
          return absl::FailedPreconditionError(absl::StrFormat(
              "Native source page $%02X profile differs from the target (%s); "
              "bind a matching graphics/profile before importing",
              map, absl::StrJoin(ProfileDifferences(expected, recorded), ",")));
        continue;
      }
      if (!found->second->contains("expected_source_profile"))
        return absl::FailedPreconditionError(
            absl::StrFormat("--apply-native-profiles requires page $%02X "
                            "expected_source_profile",
                            map));
      const auto& preimage = found->second->at("expected_source_profile");
      if (preimage != expected)
        return absl::FailedPreconditionError(absl::StrFormat(
            "Native source page $%02X expected_source_profile differs from "
            "the target (%s); the target changed since the profile was "
            "planned",
            map, absl::StrJoin(ProfileDifferences(expected, preimage), ",")));
      std::vector<std::string> other_fields;
      for (const auto& field : ProfileDifferences(expected, recorded))
        if (std::find(kAppliedProfileFields.begin(),
                      kAppliedProfileFields.end(),
                      field) == kAppliedProfileFields.end())
          other_fields.push_back(field);
      if (!other_fields.empty())
        return absl::FailedPreconditionError(
            absl::StrFormat("Native source page $%02X changes profile fields "
                            "--apply-native-profiles does not apply (%s)",
                            map, absl::StrJoin(other_fields, ",")));
      SetAppliedProfile(recorded, map, desired);
      if (zelda3::NativeSourcePageProfile(desired, layout.revision, map) !=
          recorded)
        return absl::InternalError(absl::StrFormat(
            "Native source page $%02X profile did not map onto the model",
            map));
    }
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(std::string("Invalid native source: ") +
                                      error.what());
  }

  // Requested sheets resolve as the exporter resolves them: the ROM's sheet
  // table or the project's bound graphics source.
  std::optional<core::GfxSheetSource> bound_source;
  if (apply_profiles) {
    Rom probe_rom;
    RETURN_IF_ERROR(probe_rom.LoadFromData(rom->vector(), rom_options));
    probe_rom.EnableExperimentalPageTile16();
    auto game_data = std::make_unique<zelda3::GameData>();
    RETURN_IF_ERROR(LoadNativeSourceGameData(probe_rom, project, *game_data));
    zelda3::Overworld probe(&probe_rom, game_data.get());
    RETURN_IF_ERROR(probe.Load(&probe_rom));
    RETURN_IF_ERROR(probe.RestoreNativeAreaSnapshot(desired));
    for (int map : selected) {
      for (int state = 0; state < 3; ++state) {
        auto resolved = *probe.overworld_map(map);
        resolved.set_game_state(state);
        resolved.LoadAreaGraphics();
        RETURN_IF_ERROR(
            CheckNativeResolvedSheets(resolved, *game_data, map, state));
      }
      // A child page of a large, wide or tall area draws with the area
      // parent's sheets, so the resolved check above never sees its own
      // stored row. That row is still written, so it must name real sheets
      // too ($FF means "world default").
      const auto& stored = desired.pages[map].graphics;
      const auto window_world = game_data->OverworldMapWindowWorld(map);
      for (size_t slot = 0; slot < stored.size(); ++slot) {
        if (stored[slot] != 0xFF &&
            !game_data->HasGraphicsSheetForWorld(stored[slot], window_world))
          return absl::OutOfRangeError(absl::StrFormat(
              "A stored native graphics sheet is unavailable: page $%02X "
              "slot %d sheet $%02X is in neither the ROM table nor the bound "
              "graphics source",
              map, static_cast<int>(slot), stored[slot]));
      }
    }
    if (game_data->gfx_sheet_source) {
      bound_source = game_data->gfx_sheet_source;
      RETURN_IF_ERROR(bound_source->CheckBinding(*project));
      RETURN_IF_ERROR(bound_source->CheckDisk());
    }
  }

  const auto before_global = target.tiles16();
  const auto before_rows = target.page_tile16();
  if (apply_profiles)
    RETURN_IF_ERROR(target.RestoreNativeAreaSnapshot(desired));
  auto grid = target.map_tiles();
  std::vector<uint16_t> maps(selected.begin(), selected.end());
  RETURN_IF_ERROR(zelda3::ImportNativePageTile16Source(target, text, maps));
  if (project) {
    ASSIGN_OR_RETURN(const auto pins,
                     overworld::LoadProjectTile16Protection(*project, staged));
    const auto protected_rows = [&pins](const auto& rows) {
      std::vector<rom::NativePageTile16Definition> result;
      std::copy_if(
          rows.begin(), rows.end(), std::back_inserter(result),
          [&pins](const auto& row) { return pins.contains(row.tile_id); });
      return result;
    };
    if (protected_rows(before_rows) != protected_rows(target.page_tile16())) {
      return absl::FailedPreconditionError(
          "Import would change a protected page Tile16 definition");
    }
  }
  int changed_cells = 0;
  for (const auto& [map, cells] : source_tiles) {
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 32; ++x) {
        const uint16_t tile = cells[y * 32 + x];
        auto& cell = SpecialPageCell(grid.special_world, map, x, y);
        if (cell == tile)
          continue;
        cell = tile;
        ++changed_cells;
        ASSIGN_OR_RETURN(const auto location,
                         overworld::LocateScreenTile(target, map, x, y));
        RETURN_IF_ERROR(overworld::WriteAreaTile(target, location, tile));
      }
    }
  }

  const auto old_flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = old_flags; });
  auto& flags = core::FeatureFlags::get();
  flags.overworld.kSaveOverworldMaps = true;
  flags.overworld.kSaveOverworldProperties = apply_profiles;
  flags.overworld.kSaveOverworldSprites = false;
  flags.overworld.kSaveOverworldEntrances = false;
  flags.overworld.kSaveOverworldExits = false;
  flags.overworld.kSaveOverworldItems = false;
  flags.kSaveAllPalettes = false;
  flags.kSaveGfxGroups = false;
  const auto allowed_ranges = target.GetProjectedWriteRanges();
  RETURN_IF_ERROR(target.SaveNativeTerrain());
  if (staged.size() != target_bytes.size())
    return absl::DataLossError("Import unexpectedly resized the target ROM");

  const auto before_layout =
      rom::InspectLyraLayout(target_bytes.data(), target_bytes.size());
  const auto after_layout = staged.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(after_layout) ||
      after_layout.capacity != before_layout.capacity ||
      after_layout.entries.size() != before_layout.entries.size())
    return absl::DataLossError("Import changed native directory identity");
  for (const auto& entry : before_layout.entries) {
    const auto found =
        std::find_if(after_layout.entries.begin(), after_layout.entries.end(),
                     [&](const auto& item) { return item.id == entry.id; });
    if (found == after_layout.entries.end() ||
        found->pc_address != entry.pc_address || found->count != entry.count ||
        found->stride != entry.stride)
      return absl::DataLossError(
          "Import relocated or reshaped a native directory entry");
    const bool terrain = entry.id == 20 || entry.id == 21 ||
                         (entry.id >= 210 && entry.id <= 213) ||
                         (entry.id >= 400 && entry.id <= 404) ||
                         entry.id == rom::kNativePageTile16TableId;
    const bool profile_table =
        apply_profiles &&
        std::find(kAppliedProfileTables.begin(), kAppliedProfileTables.end(),
                  entry.id) != kAppliedProfileTables.end();
    if (profile_table) {
      // Table 411 rows start at page $80, as the native writer indexes them.
      const int first_map = entry.id == 411 ? 0x80 : 0;
      for (int map = first_map; map < map_count; ++map) {
        if (selected.count(map))
          continue;
        const size_t row = map - first_map;
        const auto before =
            rom::LyraLayoutRecord(before_layout, target_bytes.data(),
                                  target_bytes.size(), entry.id, row);
        const auto after = rom::LyraLayoutRecord(after_layout, staged.data(),
                                                 staged.size(), entry.id, row);
        if (before.has_value() != after.has_value() ||
            (before && !std::equal(before->begin(), before->end(),
                                   after->begin(), after->end())))
          return absl::DataLossError(absl::StrFormat(
              "Import changed table %d of unselected page $%02X", entry.id,
              map));
      }
      continue;
    }
    const size_t length = size_t{entry.count} * entry.stride;
    if (!terrain &&
        !std::equal(target_bytes.begin() + entry.pc_address,
                    target_bytes.begin() + entry.pc_address + length,
                    staged.vector().begin() + entry.pc_address))
      return absl::DataLossError(absl::StrFormat(
          "Import changed preserved native table %d", entry.id));
  }
  size_t changed_bytes = 0;
  for (size_t pc = 0; pc < staged.size(); ++pc) {
    if (staged.vector()[pc] == target_bytes[pc])
      continue;
    ++changed_bytes;
    if (std::none_of(allowed_ranges.begin(), allowed_ranges.end(),
                     [pc](const auto& range) {
                       return pc >= range.first && pc < range.second;
                     }))
      return absl::DataLossError(absl::StrFormat(
          "Import changed unowned byte PC $%06X; nothing was published", pc));
  }

  Rom reopened;
  RETURN_IF_ERROR(reopened.LoadFromData(staged.vector(), rom_options));
  reopened.EnableExperimentalPageTile16();
  zelda3::Overworld fresh(&reopened);
  RETURN_IF_ERROR(fresh.Load(&reopened));
  if (fresh.tiles16() != before_global)
    return absl::DataLossError("Import changed the global Tile16 dictionary");
  if (fresh.page_tile16() != target.page_tile16())
    return absl::DataLossError(
        "Imported page Tile16 definitions did not read back exactly");
  int changed_rows = 0;
  for (const auto& row : fresh.page_tile16())
    changed_rows += selected.count(row.map_id) ? 1 : 0;
  std::vector<rom::NativePageTile16Definition> kept_before, kept_after;
  for (const auto& row : before_rows)
    if (!selected.count(row.map_id))
      kept_before.push_back(row);
  for (const auto& row : fresh.page_tile16())
    if (!selected.count(row.map_id))
      kept_after.push_back(row);
  if (kept_before != kept_after)
    return absl::DataLossError(
        "Import changed page Tile16 definitions of an unselected page");
  const auto saved = fresh.map_tiles();
  if (saved.light_world != grid.light_world ||
      saved.dark_world != grid.dark_world ||
      saved.special_world != grid.special_world)
    return absl::DataLossError("Imported terrain grid did not read back");
  ASSIGN_OR_RETURN(const auto saved_areas, fresh.CaptureNativeAreaSnapshot());
  if (saved_areas != desired)
    return absl::DataLossError(
        "Imported area profiles, geometry or sprites did not read back");

  if (bound_source) {
    RETURN_IF_ERROR(bound_source->CheckBinding(*project));
    RETURN_IF_ERROR(bound_source->CheckDisk());
  }
  RETURN_IF_ERROR(CheckImportInputUnchanged(
      source_path, std::vector<uint8_t>(text.begin(), text.end())));
  if (context.active_rom_path)
    RETURN_IF_ERROR(
        CheckImportInputUnchanged(*context.active_rom_path, target_bytes));
  if (parser.HasFlag("write")) {
    if (!context.active_rom_path)
      return absl::FailedPreconditionError(
          "Publishing requires an identified target input file");
    RETURN_IF_ERROR(project::WriteProjectFileAtomically(
        output.string(),
        absl::string_view(reinterpret_cast<const char*>(staged.data()),
                          staged.size()),
        false));
  }
  formatter.BeginObject("Overworld Map Import");
  formatter.AddField("source", "native-source");
  formatter.AddField("native_source_sha256", source_sha256);
  formatter.AddField("write_status",
                     parser.HasFlag("write") ? "new-output" : "dry-run");
  formatter.AddField("selected_physical_maps",
                     static_cast<int>(selected.size()));
  formatter.AddField("selected_page_rows", changed_rows);
  formatter.AddField("changed_cells", changed_cells);
  formatter.AddField("changed_bytes", static_cast<int>(changed_bytes));
  formatter.AddField("profile_writes", apply_profiles);
  formatter.AddField("applied_profile_pages",
                     apply_profiles ? static_cast<int>(selected.size()) : 0);
  formatter.AddField("verified_reload", true);
  formatter.AddField("output", output.string());
  formatter.EndObject();
  return absl::OkStatus();
}

// Endpoint plans select existing runtime rows; they never allocate or bind
// authoring placements. The normal native model remains the only writer.
using EndpointJson = nlohmann::json;

void EndpointKeys(const EndpointJson& value,
                  std::initializer_list<const char*> names) {
  if (!value.is_object() || value.size() != names.size())
    throw std::out_of_range("Endpoint plan has missing or unknown fields");
  for (const char* name : names)
    if (!value.contains(name))
      throw std::out_of_range("Endpoint plan has missing or unknown fields");
}

rom::NativeOverworldEntranceRow EndpointRow(const zelda3::OverworldEntrance& e,
                                            bool expanded) {
  return {static_cast<uint16_t>(expanded && !e.deleted
                                    ? (e.map_id_ & 0x7FFF) |
                                          (e.is_hole_ ? 0x8000 : 0)
                                    : e.map_id_),
          static_cast<uint16_t>(e.deleted ? 0xFFFF : e.map_pos_),
          e.entrance_id_};
}
rom::NativeOverworldReturnRow EndpointRow(const zelda3::OverworldExit& e) {
  return {e.room_id_,
          static_cast<uint8_t>(e.map_id_),
          e.map_pos_,
          e.y_scroll_,
          e.x_scroll_,
          static_cast<uint16_t>(e.deleted_ ? 0xFFFF : e.y_player_),
          static_cast<uint16_t>(e.deleted_ ? 0xFFFF : e.x_player_),
          e.y_camera_,
          e.x_camera_,
          e.scroll_mod_y_,
          e.scroll_mod_x_,
          e.door_type_1_,
          e.door_type_2_};
}
EndpointJson EndpointFields(const rom::NativeOverworldEntranceRow& e) {
  return {{"map_word", e.map_word},
          {"position", e.position},
          {"entrance_id", e.entrance_id}};
}
EndpointJson EndpointFields(const rom::NativeOverworldReturnRow& e) {
  return {{"room", e.room},
          {"map", e.map},
          {"vram", e.vram},
          {"scroll_y", e.scroll_y},
          {"scroll_x", e.scroll_x},
          {"player_y", e.player_y},
          {"player_x", e.player_x},
          {"camera_y", e.camera_y},
          {"camera_x", e.camera_x},
          {"scroll_mod_y", e.scroll_mod_y},
          {"scroll_mod_x", e.scroll_mod_x},
          {"door_type_1", e.door_type_1},
          {"door_type_2", e.door_type_2}};
}

// CRC is IEEE over complete on-disk row fields in the order below, little
// endian. It is an additional selected-row witness, not a replacement for SHA.
void CheckEndpointPreimage(const EndpointJson& operation,
                           const EndpointJson& actual, bool entrance) {
  const auto& expected = operation.at("expected");
  if (!expected.is_object() || expected.size() != actual.size())
    throw std::out_of_range("Endpoint expected must contain the complete row");
  const std::vector<std::pair<const char*, int>> fields =
      entrance
          ? std::vector<std::pair<const char*, int>>{{"map_word", 2},
                                                     {"position", 2},
                                                     {"entrance_id", 1}}
          : std::vector<std::pair<const char*, int>>{
                {"room", 2},         {"map", 1},          {"vram", 2},
                {"scroll_y", 2},     {"scroll_x", 2},     {"player_y", 2},
                {"player_x", 2},     {"camera_y", 2},     {"camera_x", 2},
                {"scroll_mod_y", 1}, {"scroll_mod_x", 1}, {"door_type_1", 2},
                {"door_type_2", 2}};
  std::vector<uint8_t> bytes;
  for (const auto& [name, width] : fields) {
    const int value =
        RequireJsonInt(expected.at(name), name, 0, width == 1 ? 0xFF : 0xFFFF);
    if (expected.at(name) != actual.at(name))
      throw std::out_of_range("Endpoint row preimage differs");
    for (int i = 0; i < width; ++i)
      bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
  }
  if (operation.at("expected_crc32") !=
      yaze::util::ComputeRomHash(bytes.data(), bytes.size()))
    throw std::out_of_range("Endpoint row CRC32 differs");
}

absl::Status ApplyNativeEndpointPlan(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& context,
    const project::YazeProject* project) {
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError("Target must be a loaded native ROM");
  // Preserve active project/scoped policy before copying the ROM. Format
  // admission is checked again on the explicitly opted-in staged instance.
  const auto policy = rom->CheckLayoutSaveable();
  if (absl::IsPermissionDenied(policy))
    return policy;
  if (project &&
      project->rom_metadata.write_policy == project::RomWritePolicy::kReadOnly)
    return absl::PermissionDeniedError(
        "Endpoint plan refused by read_only project policy");
  if (rom->has_lyra_private_reservation())
    return absl::FailedPreconditionError(
        "Endpoint plans do not change private reservations");
  const auto before = rom->vector();
  const auto saved_addresses = core::RomSettings::Get().address_overrides();
  if (project)
    core::RomSettings::Get().SetAddressOverrides(
        project->rom_address_overrides);
  auto restore_addresses = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(saved_addresses); });
  ASSIGN_OR_RETURN(const auto output, resources::ResolveStableArtifactPath(
                                          *parser.GetString("output")));
  ASSIGN_OR_RETURN(const auto plan_path, resources::ResolveStableArtifactPath(
                                             *parser.GetString("plan")));
  RETURN_IF_ERROR(
      resources::RejectArtifactRomAliases("output", output, context));
  ASSIGN_OR_RETURN(const bool alias, resources::PathsAlias(output, plan_path));
  if (alias)
    return absl::InvalidArgumentError("--output aliases the endpoint plan");
  std::error_code ec;
  if (std::filesystem::exists(output, ec) || ec)
    return absl::AlreadyExistsError("--output must be a new file");
  const auto size = std::filesystem::file_size(plan_path, ec);
  if (ec || size > 256 * 1024)
    return absl::InvalidArgumentError("Endpoint plan must be at most 256 KiB");
  std::ifstream file(plan_path, std::ios::binary);
  if (!file)
    return absl::InvalidArgumentError("Endpoint plan is not readable");
  const std::string text((std::istreambuf_iterator<char>(file)), {});
  if (text.size() != size ||
      core::ComputeSourceArtifactSha256(text) !=
          absl::AsciiStrToLower(*parser.GetString("plan-sha256")))
    return absl::FailedPreconditionError("Endpoint plan SHA256 differs");

  Rom staged;
  Rom::LoadOptions load_options;
  load_options.load_resource_labels = false;
  RETURN_IF_ERROR(staged.LoadFromData(before, load_options));
  if (parser.HasLyraWriteAdmission())
    staged.EnableExperimentalPageTile16();
  RETURN_IF_ERROR(staged.CheckLayoutSaveable());
  const auto layout = staged.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(layout))
    return absl::FailedPreconditionError(
        "Endpoint plan requires native layout");
  if (layout.revision == 5 && !parser.HasLyraWriteAdmission())
    return absl::FailedPreconditionError(
        "Revision5 requires --allow-lyra-layout-writes (or "
        "--experimental-page-tile16)");
  zelda3::Overworld target(&staged);
  RETURN_IF_ERROR(target.Load(&staged));
  const bool expanded = target.mutable_entrances()->size() == 256;
  const bool use_hole_bit = target.holes_merged_with_entrances();
  rom::NativeOverworldEndpointEdits edits;
  try {
    const auto plan = EndpointJson::parse(text);
    EndpointKeys(plan, {"schema", "source_rom_sha256", "entrance_layout",
                        "entrances", "returns"});
    if (plan.at("schema") != "yaze.overworld-endpoint-plan.v1" ||
        plan.at("source_rom_sha256") !=
            core::ComputeSourceArtifactSha256(
                std::string(before.begin(), before.end())) ||
        plan.at("entrance_layout") != (expanded ? "expanded256" : "legacy129"))
      return absl::FailedPreconditionError(
          "Endpoint plan source identity differs");
    for (const char* kind : {"entrances", "returns"}) {
      const bool entrance = std::string(kind) == "entrances";
      const auto& operations = plan.at(kind);
      const size_t count = entrance ? target.mutable_entrances()->size()
                                    : target.mutable_exits()->size();
      if (!operations.is_array() || operations.size() > count)
        throw std::out_of_range("Endpoint plan row list exceeds capacity");
      std::set<int> rows;
      for (const auto& operation : operations) {
        EndpointKeys(operation, {"row", "expected", "expected_crc32", "value"});
        const int row =
            RequireJsonInt(operation.at("row"), "row", 0, count - 1);
        if (!rows.insert(row).second)
          throw std::out_of_range("Endpoint plan repeats a row");
        const auto& value = operation.at("value");
        if (entrance)
          EndpointKeys(value, {"map_id", "x", "y", "entrance_id"});
        else
          EndpointKeys(value, {"map_id", "x", "y", "scroll_mod_y",
                               "scroll_mod_x", "door_type_1", "door_type_2"});
        const int map = RequireJsonInt(value.at("map_id"), "map_id", 0,
                                       target.materialized_map_count() - 1);
        const int x = RequireJsonInt(value.at("x"), "x", 0, 4095);
        const int y = RequireJsonInt(value.at("y"), "y", 0, 4095);
        if (entrance) {
          auto& e = target.mutable_entrances()->at(row);
          const auto old = EndpointRow(e, use_hole_bit);
          CheckEndpointPreimage(operation, EndpointFields(old), true);
          if (e.deleted || e.is_hole_ || (x & 15) || (y & 15))
            throw std::out_of_range(
                "Only live door rows at tile-aligned positions are supported");
          e.x_ = x;
          e.y_ = y;
          e.entrance_id_ =
              RequireJsonInt(value.at("entrance_id"), "entrance_id", 0, 255);
          e.UpdateMapProperties(map);
          if (x != (map % 8) * 512 + e.game_x_ * 16 ||
              y != ((map % 64) / 8) * 512 + e.game_y_ * 16)
            throw std::out_of_range("Entrance position is outside its area");
          edits.entrances.push_back(
              {static_cast<uint16_t>(row), old, EndpointRow(e, use_hole_bit)});
        } else {
          auto& e = target.mutable_exits()->at(row);
          const auto old = EndpointRow(e);
          CheckEndpointPreimage(operation, EndpointFields(old), false);
          if (e.deleted_ || e.is_hole_)
            throw std::out_of_range("Only live return rows are supported");
          e.x_ = x;
          e.y_ = y;
          e.is_automatic_ = true;
          e.scroll_mod_y_ =
              RequireJsonInt(value.at("scroll_mod_y"), "scroll_mod_y", 0, 255);
          e.scroll_mod_x_ =
              RequireJsonInt(value.at("scroll_mod_x"), "scroll_mod_x", 0, 255);
          e.door_type_1_ =
              RequireJsonInt(value.at("door_type_1"), "door_type_1", 0, 65535);
          e.door_type_2_ =
              RequireJsonInt(value.at("door_type_2"), "door_type_2", 0, 65535);
          e.UpdateMapProperties(map, &target);
          edits.returns.push_back(
              {static_cast<uint16_t>(row), old, EndpointRow(e)});
        }
      }
    }
  } catch (const std::exception& error) {
    return absl::InvalidArgumentError(error.what());
  }
  // This retained planner supplies the exact storage/geometry/alias fence.
  // It does not mutate bytes; SaveNativeTerrain below is the writer.
  ASSIGN_OR_RETURN(const auto writes,
                   rom::PlanNativeOverworldEndpointSave(before, edits));
  std::map<uint32_t, uint8_t> expected_bytes;
  for (const auto& write : writes)
    for (size_t i = 0; i < write.bytes.size(); ++i)
      if (!expected_bytes.emplace(write.address + i, write.bytes[i]).second)
        return absl::FailedPreconditionError("Endpoint write spans overlap");
  size_t changed = 0;
  for (const auto& [pc, value] : expected_bytes)
    changed += before.at(pc) != value;
  if (!changed)
    return absl::InvalidArgumentError("Endpoint plan makes no changes");
  const auto old_flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = old_flags; });
  auto& flags = core::FeatureFlags::get();
  flags.overworld.kSaveOverworldMaps = false;
  flags.overworld.kSaveOverworldProperties = false;
  flags.overworld.kSaveOverworldSprites = false;
  flags.overworld.kSaveOverworldEntrances = !edits.entrances.empty();
  flags.overworld.kSaveOverworldExits = !edits.returns.empty();
  flags.overworld.kSaveOverworldItems = false;
  flags.kSaveAllPalettes = false;
  flags.kSaveGfxGroups = false;
  flags.dungeon.kSavePalettes = false;
  RETURN_IF_ERROR(target.SaveNativeTerrain());
  if (staged.size() != before.size())
    return absl::DataLossError("Endpoint save resized ROM");
  for (size_t pc = 0; pc < before.size(); ++pc) {
    const auto found = expected_bytes.find(pc);
    const uint8_t expected =
        found == expected_bytes.end() ? before[pc] : found->second;
    if (staged.vector()[pc] != expected)
      return absl::DataLossError(
          "Endpoint save changed bytes outside the exact plan");
  }
  Rom reopened;
  RETURN_IF_ERROR(reopened.LoadFromData(staged.vector(), load_options));
  if (parser.HasLyraWriteAdmission())
    reopened.EnableExperimentalPageTile16();
  zelda3::Overworld fresh(&reopened);
  RETURN_IF_ERROR(fresh.Load(&reopened));
  if (fresh.mutable_entrances()->size() != target.mutable_entrances()->size() ||
      fresh.mutable_exits()->size() != target.mutable_exits()->size())
    return absl::DataLossError("Endpoint reload changed row counts");
  for (size_t i = 0; i < target.mutable_entrances()->size(); ++i)
    if (EndpointRow(fresh.mutable_entrances()->at(i), expanded) !=
        EndpointRow(target.mutable_entrances()->at(i), expanded))
      return absl::DataLossError("Entrance cold readback differs");
  for (size_t i = 0; i < target.mutable_exits()->size(); ++i)
    if (EndpointRow(fresh.mutable_exits()->at(i)) !=
        EndpointRow(target.mutable_exits()->at(i)))
      return absl::DataLossError("Return cold readback differs");
  if (rom->vector() != before)
    return absl::FailedPreconditionError(
        "Input model changed before publication");
  if (context.active_rom_path)
    RETURN_IF_ERROR(
        CheckImportInputUnchanged(*context.active_rom_path, before));
  RETURN_IF_ERROR(CheckImportInputUnchanged(
      plan_path, std::vector<uint8_t>(text.begin(), text.end())));
  if (parser.HasFlag("write")) {
    if (!context.active_rom_path)
      return absl::FailedPreconditionError(
          "Publishing requires an identified target input file");
    RETURN_IF_ERROR(project::WriteProjectFileAtomically(
        output.string(),
        absl::string_view(reinterpret_cast<const char*>(staged.data()),
                          staged.size()),
        false));
  }
  formatter.BeginObject("Overworld Endpoint Plan");
  formatter.AddField("write_status",
                     parser.HasFlag("write") ? "new-output" : "dry-run");
  formatter.AddField("changed_bytes", static_cast<int>(changed));
  formatter.AddField("verified_reload", true);
  formatter.AddField("output", output.string());
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace

absl::Status OverworldApplyEndpointPlanCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return parser.RequireArgs({"plan", "plan-sha256", "output"});
}
absl::Status OverworldApplyEndpointPlanCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext context;
  if (rom && !rom->filename().empty()) {
    context.source_rom_path = rom->filename();
    context.active_rom_path = rom->filename();
  }
  return ExecuteWithContext(rom, parser, formatter, context);
}
absl::Status OverworldApplyEndpointPlanCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& context) {
  return ApplyNativeEndpointPlan(rom, parser, formatter, context, project_);
}

absl::Status OverworldImportMapsCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"maps", "output"}));
  const bool donor = parser.GetString("donor").has_value();
  const bool native = parser.GetString("native-source").has_value();
  if (donor == native)
    return absl::InvalidArgumentError(
        "Use exactly one of --donor or --native-source");
  if (donor && parser.HasFlag("apply-native-profiles"))
    return absl::InvalidArgumentError(
        "--apply-native-profiles applies only to --native-source");
  if (native)
    return parser.RequireArgs({"native-source-sha256"});
  return absl::OkStatus();
}

absl::Status OverworldImportMapsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext context;
  if (rom && !rom->filename().empty()) {
    context.source_rom_path = rom->filename();
    context.active_rom_path = rom->filename();
  }
  return ExecuteWithContext(rom, parser, formatter, context);
}

absl::Status OverworldImportMapsCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& context) {
  if (parser.GetString("native-source").has_value())
    return ImportNativeSourcePages(rom, parser, formatter, context, project_);
  if (rom != nullptr && parser.HasLyraWriteAdmission())
    rom->EnableExperimentalPageTile16();
  if (!rom || !rom->is_loaded() ||
      !rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout()))
    return absl::FailedPreconditionError(
        "Target must be a loaded native overworld");
  // The staged copy below would carry unchecked bytes into a freshly sealed
  // output. Stale CRCs must be refreshed explicitly first.
  if (rom->InspectLyraLayout().has_stale_crcs())
    return absl::FailedPreconditionError(
        "Target special-overworld CRCs are stale. Run `z3ed lyra-crc-check "
        "--rom=<image>` and `z3ed lyra-crc-refresh --rom=<image> "
        "--out=<copy>` first.");
  ASSIGN_OR_RETURN(const auto output, resources::ResolveStableArtifactPath(
                                          *parser.GetString("output")));
  ASSIGN_OR_RETURN(const auto donor_path, resources::ResolveStableArtifactPath(
                                              *parser.GetString("donor")));
  RETURN_IF_ERROR(
      resources::RejectArtifactRomAliases("output", output, context));
  ASSIGN_OR_RETURN(const bool donor_alias,
                   resources::PathsAlias(output, donor_path));
  if (donor_alias)
    return absl::InvalidArgumentError("--output aliases the donor ROM");
  std::error_code ec;
  if (std::filesystem::exists(output, ec) || ec)
    return absl::AlreadyExistsError("--output must be a new file");

  const auto saved_addresses = core::RomSettings::Get().address_overrides();
  if (project_)
    core::RomSettings::Get().SetAddressOverrides(
        project_->rom_address_overrides);
  auto restore_addresses = absl::MakeCleanup(
      [&] { core::RomSettings::Get().SetAddressOverrides(saved_addresses); });

  Rom donor;
  Rom::LoadOptions rom_options;
  rom_options.load_resource_labels = false;
  RETURN_IF_ERROR(donor.LoadFromFile(donor_path.string(), rom_options));
  // The caller's loaded ROM is never a mutation target, even for --write.
  Rom staged;
  RETURN_IF_ERROR(staged.LoadFromData(rom->vector(), rom_options));
  if (parser.HasLyraWriteAdmission()) {
    donor.EnableExperimentalPageTile16();
    staged.EnableExperimentalPageTile16();
  }
  const auto target_bytes = rom->vector();
  const auto donor_bytes = donor.vector();
  zelda3::LoadOptions options;
  options.load_graphics = false;
  options.expand_rom = false;
  auto target_data_owner = std::make_unique<zelda3::GameData>(&staged);
  auto donor_data_owner = std::make_unique<zelda3::GameData>(&donor);
  auto& target_data = *target_data_owner;
  auto& donor_data = *donor_data_owner;
  RETURN_IF_ERROR(zelda3::LoadGameData(staged, target_data, options));
  RETURN_IF_ERROR(zelda3::LoadGameData(donor, donor_data, options));
  if (target_data.version != donor_data.version)
    return absl::FailedPreconditionError(
        "Donor and target ROM versions differ");
  zelda3::Overworld target(&staged, &target_data), source(&donor, &donor_data);
  RETURN_IF_ERROR(target.Load(&staged));
  RETURN_IF_ERROR(source.Load(&donor));
  std::set<int> selected;
  for (absl::string_view part :
       absl::StrSplit(*parser.GetString("maps"), ',')) {
    int map = -1;
    if (!ParseHexString(std::string(part), &map) || map < 0 ||
        map >= source.materialized_map_count() ||
        map >= target.materialized_map_count() || !selected.insert(map).second)
      return absl::InvalidArgumentError(
          "--maps requires unique in-range hex physical map IDs");
  }
  if (selected.empty())
    return absl::InvalidArgumentError("--maps is empty");

  std::set<int> referenced, changed_definitions, palette_rows;
  std::set<ImportPaletteKey> palette_records;
  for (int map : selected) {
    const auto* from = source.overworld_map(map);
    const auto* to = target.overworld_map(map);
    if (from->parent() != to->parent() ||
        from->area_size() != to->area_size() ||
        from->native_appearance_flags() || to->native_appearance_flags())
      return absl::FailedPreconditionError(
          "Import requires matching geometry and ordinary area appearance");
    if (from->roomset_source() !=
        zelda3::OverworldRoomsetSource::kCustomTileGroups)
      return absl::FailedPreconditionError(
          "Donor must expose ordinary custom eight-slot graphics assignments");
    const int defaults = zelda3::OverworldCustomDefaultGFXGroups +
                         ((from->parent() & 0xC0) >> 3);
    for (int slot = 0; slot < 8; ++slot)
      if (from->custom_tileset(slot) == 0xFF &&
          donor.data()[defaults + slot] != staged.data()[defaults + slot])
        return absl::FailedPreconditionError(
            "Inherited world graphics group differs; shared group import is "
            "unsupported");
    // A property assignment belongs to the whole area, never an arbitrary child.
    for (int other = 0; other < target.materialized_map_count(); ++other)
      if (target.overworld_map(other)->parent() == to->parent() &&
          !selected.count(other))
        return absl::FailedPreconditionError(
            "Select every physical page of each imported area");
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 32; ++x) {
        ASSIGN_OR_RETURN(const auto location,
                         overworld::LocateScreenTile(source, map, x, y));
        ASSIGN_OR_RETURN(const uint16_t tile,
                         overworld::ReadAreaTile(source, location));
        if (tile >= source.tiles16().size() || tile >= target.tiles16().size())
          return absl::FailedPreconditionError(
              "Referenced Tile16 definition is unavailable");
        referenced.insert(tile);
      }
    }
    palette_rows.insert(from->area_palette());
    ASSIGN_OR_RETURN(
        const int palette_index,
        ImportPaletteSetIndex(source, donor_data, from->area_palette()));
    const auto& selectors = donor_data.paletteset_ids[palette_index];
    if (from->main_palette() == 0xFF || selectors[0] == 0xFF ||
        selectors[1] == 0xFF || selectors[2] == 0xFF)
      return absl::FailedPreconditionError(
          "Selected area requires explicit main/auxiliary/animated palette "
          "selectors");
    ASSIGN_OR_RETURN(const auto dependencies,
                     ImportPaletteDependencies(source, donor_data, map));
    palette_records.insert(dependencies.begin(), dependencies.end());
  }
  for (int tile : referenced)
    if (target.tiles16()[tile] != source.tiles16()[tile])
      changed_definitions.insert(tile);
  if (project_ && !changed_definitions.empty()) {
    ASSIGN_OR_RETURN(const auto pins,
                     overworld::LoadProjectTile16Protection(*project_, staged));
    for (const int id : changed_definitions) {
      if (pins.contains(id)) {
        return absl::FailedPreconditionError(
            absl::StrFormat("Import would change protected Tile16 $%03X", id));
      }
    }
  }
  // Inspect every logical page, including native special pages absent in donor.
  for (int map = 0; map < target.materialized_map_count(); ++map) {
    if (selected.count(map))
      continue;
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 32; ++x) {
        ASSIGN_OR_RETURN(const auto location,
                         overworld::LocateScreenTile(target, map, x, y));
        ASSIGN_OR_RETURN(const uint16_t tile,
                         overworld::ReadAreaTile(target, location));
        if (changed_definitions.count(tile))
          return absl::FailedPreconditionError(absl::StrFormat(
              "Tile16 $%03X has unselected owner map $%02X", tile, map));
      }
    }
  }

  std::set<int> changed_rows;
  for (int row : palette_rows) {
    ASSIGN_OR_RETURN(const int to,
                     ImportPaletteSetIndex(target, target_data, row));
    ASSIGN_OR_RETURN(const int from,
                     ImportPaletteSetIndex(source, donor_data, row));
    if (target_data.paletteset_ids[to] != donor_data.paletteset_ids[from])
      changed_rows.insert(row);
  }
  std::set<ImportPaletteKey> changed_palettes;
  for (const auto& key : palette_records) {
    const auto* from = donor_data.palette_groups.get_group(key.first);
    const auto* to = target_data.palette_groups.get_group(key.first);
    if (!from || !to || key.second < 0 || key.second >= from->size() ||
        key.second >= to->size())
      return absl::FailedPreconditionError(
          "Palette dependency is unbound or unsupported");
    if (from->palette_ref(key.second) != to->palette_ref(key.second))
      changed_palettes.insert(key);
  }
  for (int map = 0; map < target.materialized_map_count(); ++map) {
    if (selected.count(map))
      continue;
    ASSIGN_OR_RETURN(const auto rows,
                     ImportPaletteRows(target, target_data, map));
    for (int row : rows)
      if (changed_rows.count(row))
        return absl::FailedPreconditionError(absl::StrFormat(
            "Palette group $%02X has unselected owner map $%02X", row, map));
    ASSIGN_OR_RETURN(const auto dependencies,
                     ImportPaletteDependencies(target, target_data, map));
    for (const auto& key : dependencies)
      if (changed_palettes.count(key))
        return absl::FailedPreconditionError(
            absl::StrFormat("Palette %s/$%02X has unselected owner map $%02X",
                            key.first, key.second, map));
  }
  // The OW selector table overlaps UnderworldPaletteSets. A room selecting a
  // changed row is a foreign owner even when its header bytes stay unchanged.
  const int room_count = zelda3::ResolveRoomCount(staged.vector());
  if (!changed_rows.empty()) {
    // LoadRoomHeaderFromRom returns a default room on invalid pointers. Check
    // its input spans first so that fallback cannot conceal a foreign owner.
    ASSIGN_OR_RETURN(const auto root,
                     staged.ReadLong(zelda3::kRoomHeaderPointer));
    ASSIGN_OR_RETURN(const auto bank,
                     staged.ReadByte(zelda3::kRoomHeaderPointerBank));
    const int table = SnesToPc(root);
    if (table < 0)
      return absl::FailedPreconditionError(
          "Dungeon header table is unavailable");
    for (int room = 0; room < room_count; ++room) {
      ASSIGN_OR_RETURN(const auto pointer, staged.ReadWord(table + room * 2));
      if (room >= zelda3::kNumberOfRooms && pointer < 0x8000u) {
        continue;
      }
      const int pc = SnesToPc((bank << 16) | pointer);
      if (pc < 0 || static_cast<size_t>(pc) + 14 > staged.size())
        return absl::FailedPreconditionError(
            "Dungeon palette ownership cannot be established");
    }
  }
  for (int row : changed_rows) {
    ASSIGN_OR_RETURN(const int index,
                     ImportPaletteSetIndex(target, target_data, row));
    for (int room = 0; room < room_count; ++room)
      if (zelda3::LoadRoomHeaderFromRom(&staged, room).palette() == index)
        return absl::FailedPreconditionError(
            absl::StrFormat("Palette group $%02X overlaps dungeon palette set "
                            "used by room $%03X",
                            row, room));
  }

  std::vector<ImportBackgroundPalette> preserved_palettes(
      target.materialized_map_count());
  for (int map = 0; map < target.materialized_map_count(); ++map) {
    if (selected.count(map))
      continue;
    ASSIGN_OR_RETURN(preserved_palettes[map],
                     ImportBackgroundPaletteSnapshot(target, target_data, map));
  }

  // All validation above precedes model mutation. The staged model and bytes
  // remain command-local if any serializer or verification step fails.
  for (int tile : changed_definitions)
    (*target.mutable_tiles16())[tile] = source.tiles16()[tile];
  for (int map : selected) {
    const auto* from = source.overworld_map(map);
    auto* to = target.mutable_overworld_map(map);
    to->set_area_graphics(from->area_graphics());
    to->set_area_palette(from->area_palette());
    to->set_main_palette(from->main_palette());
    for (int slot = 0; slot < 8; ++slot)
      to->set_custom_tileset(slot, from->custom_tileset(slot));
    for (int y = 0; y < 32; ++y) {
      for (int x = 0; x < 32; ++x) {
        ASSIGN_OR_RETURN(const auto from_location,
                         overworld::LocateScreenTile(source, map, x, y));
        ASSIGN_OR_RETURN(const auto to_location,
                         overworld::LocateScreenTile(target, map, x, y));
        ASSIGN_OR_RETURN(const uint16_t tile,
                         overworld::ReadAreaTile(source, from_location));
        RETURN_IF_ERROR(overworld::WriteAreaTile(target, to_location, tile));
      }
    }
  }
  std::vector<std::pair<uint32_t, uint32_t>> palette_ranges;
  for (int row : changed_rows) {
    ASSIGN_OR_RETURN(const int to,
                     ImportPaletteSetIndex(target, target_data, row));
    ASSIGN_OR_RETURN(const int from,
                     ImportPaletteSetIndex(source, donor_data, row));
    target_data.paletteset_ids[to] = donor_data.paletteset_ids[from];
    const uint32_t pc =
        target.version_constants().kDungeonPalettesGroups + to * 4;
    palette_ranges.emplace_back(pc, pc + 4);
  }
  for (const auto& key : changed_palettes) {
    auto* to = target_data.palette_groups.get_group(key.first)->mutable_palette(
        key.second);
    const auto& from =
        donor_data.palette_groups.get_group(key.first)->palette_ref(key.second);
    if (to->size() != from.size())
      return absl::FailedPreconditionError("Palette record shapes differ");
    for (int color = 0; color < to->size(); ++color) {
      ASSIGN_OR_RETURN(const auto pc,
                       gfx::palette_group_internal::ResolvePaletteColorAddress(
                           *target_data.overworld_palette_layout, key.first,
                           key.second, color, staged.size()));
      palette_ranges.emplace_back(pc, pc + 2);
      (*to)[color].set_snes(from[color].snes());
      (*to)[color].set_modified(true);
    }
  }
  const auto old_flags = core::FeatureFlags::get();
  auto restore_flags =
      absl::MakeCleanup([&] { core::FeatureFlags::get() = old_flags; });
  auto& flags = core::FeatureFlags::get();
  flags.overworld.kSaveOverworldMaps = true;
  flags.overworld.kSaveOverworldProperties = true;
  flags.overworld.kSaveOverworldSprites = false;
  flags.overworld.kSaveOverworldEntrances = false;
  flags.overworld.kSaveOverworldExits = false;
  flags.overworld.kSaveOverworldItems = false;
  flags.kSaveAllPalettes = true;
  flags.kSaveGfxGroups = true;
  auto allowed_ranges = target.GetProjectedWriteRanges();
  allowed_ranges.insert(allowed_ranges.end(), palette_ranges.begin(),
                        palette_ranges.end());
  RETURN_IF_ERROR(target.SaveNativeTerrain());
  RETURN_IF_ERROR(VerifyTileGridRoundTrip(staged, target));
  if (staged.size() != target_bytes.size())
    return absl::DataLossError("Import unexpectedly resized the target ROM");
  // Every non-terrain directory payload is immutable except the selected
  // ordinary graphics/palette profile rows. This includes native area metadata,
  // actor/event records, collision/transition profiles and all special pages.
  const auto before_layout = rom->InspectLyraLayout();
  const auto after_layout = staged.InspectLyraLayout();
  if (!rom::IsNativeSpecialOverworldLayout(after_layout) ||
      after_layout.capacity != before_layout.capacity ||
      after_layout.entries.size() != before_layout.entries.size())
    return absl::DataLossError("Import changed native directory identity");
  for (const auto& entry : before_layout.entries) {
    const auto found =
        std::find_if(after_layout.entries.begin(), after_layout.entries.end(),
                     [&](const auto& item) { return item.id == entry.id; });
    if (found == after_layout.entries.end() ||
        found->pc_address != entry.pc_address || found->count != entry.count ||
        found->stride != entry.stride)
      return absl::DataLossError(
          "Import relocated or reshaped a native directory entry");
    const bool terrain = entry.id == 20 || entry.id == 21 ||
                         (entry.id >= 210 && entry.id <= 213) ||
                         (entry.id >= 400 && entry.id <= 404);
    if (terrain)
      continue;
    for (size_t index = 0; index < entry.count; ++index) {
      const bool selected_profile =
          selected.count(index) &&
          (entry.id == 2 || entry.id == 6 || entry.id == 26 || entry.id == 27 ||
           entry.id == 31);
      if (selected_profile)
        continue;
      const size_t pc = entry.pc_address + index * entry.stride;
      if (!std::equal(target_bytes.begin() + pc,
                      target_bytes.begin() + pc + entry.stride,
                      staged.vector().begin() + pc))
        return absl::DataLossError(absl::StrFormat(
            "Import changed preserved native table %d record %d", entry.id,
            index));
    }
  }
  size_t changed_bytes = 0;
  for (size_t pc = 0; pc < staged.size(); ++pc) {
    if (staged.vector()[pc] == target_bytes[pc])
      continue;
    ++changed_bytes;
    if (std::none_of(allowed_ranges.begin(), allowed_ranges.end(),
                     [pc](const auto& range) {
                       return pc >= range.first && pc < range.second;
                     }))
      return absl::DataLossError(absl::StrFormat(
          "Import changed unowned byte PC $%06X; nothing was published", pc));
  }
  // Reload through the same bound palette owner, then check exact words.
  auto reopened_data_owner = std::make_unique<zelda3::GameData>(&staged);
  auto& reopened_data = *reopened_data_owner;
  options.overworld_palette_layout = target_data.overworld_palette_layout;
  RETURN_IF_ERROR(zelda3::LoadGameData(staged, reopened_data, options));
  for (const auto& key : palette_records)
    if (reopened_data.palette_groups.get_group(key.first)->palette_ref(
            key.second) !=
        donor_data.palette_groups.get_group(key.first)->palette_ref(key.second))
      return absl::DataLossError("Imported palette did not read back exactly");
  zelda3::Overworld reopened(&staged, &reopened_data);
  RETURN_IF_ERROR(reopened.Load(&staged));
  if (reopened.tiles16() != target.tiles16())
    return absl::DataLossError(
        "Imported Tile16 dictionary did not read back exactly");
  for (int map = 0; map < reopened.materialized_map_count(); ++map) {
    if (selected.count(map))
      continue;
    ASSIGN_OR_RETURN(const auto palette, ImportBackgroundPaletteSnapshot(
                                             reopened, reopened_data, map));
    if (palette != preserved_palettes[map])
      return absl::DataLossError(absl::StrFormat(
          "Import changed background palette of preserved map $%02X", map));
  }
  for (int map : selected) {
    const auto* got = reopened.overworld_map(map);
    const auto* want = source.overworld_map(map);
    if (got->area_graphics() != want->area_graphics() ||
        got->area_palette() != want->area_palette() ||
        got->main_palette() != want->main_palette())
      return absl::DataLossError(
          "Imported area profile did not read back exactly");
    for (int slot = 0; slot < 8; ++slot)
      if (got->custom_tileset(slot) != want->custom_tileset(slot))
        return absl::DataLossError(
            "Imported ordinary graphics assignment did not read back");
  }
  RETURN_IF_ERROR(CheckImportInputUnchanged(donor_path, donor_bytes));
  if (context.active_rom_path)
    RETURN_IF_ERROR(
        CheckImportInputUnchanged(*context.active_rom_path, target_bytes));
  if (parser.HasFlag("write")) {
    if (!context.active_rom_path)
      return absl::FailedPreconditionError(
          "Publishing requires an identified target input file");
    RETURN_IF_ERROR(project::WriteProjectFileAtomically(
        output.string(),
        absl::string_view(reinterpret_cast<const char*>(staged.data()),
                          staged.size()),
        false));
  }
  formatter.BeginObject("Overworld Map Import");
  formatter.AddField("write_status",
                     parser.HasFlag("write") ? "new-output" : "dry-run");
  formatter.AddField("selected_physical_maps",
                     static_cast<int>(selected.size()));
  formatter.AddField(
      "preserved_logical_maps",
      target.materialized_map_count() - static_cast<int>(selected.size()));
  formatter.AddField("referenced_definitions",
                     static_cast<int>(referenced.size()));
  formatter.AddField("changed_definitions",
                     static_cast<int>(changed_definitions.size()));
  formatter.AddField("changed_palette_records",
                     static_cast<int>(changed_palettes.size()));
  formatter.AddField("changed_bytes", static_cast<int>(changed_bytes));
  formatter.AddField("verified_reload", true);
  formatter.AddField("output", output.string());
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status OverworldGetTileCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom != nullptr && parser.HasLyraWriteAdmission())
    rom->EnableExperimentalPageTile16();
  ASSIGN_OR_RETURN(const int map_id,
                   ParseMapIdArg(parser, "map", TileCommandMapCount(rom)));
  ASSIGN_OR_RETURN(const int x, ParseCoordinateArg(parser, "x"));
  ASSIGN_OR_RETURN(const int y, ParseCoordinateArg(parser, "y"));

  zelda3::Overworld overworld(rom);
  RETURN_IF_ERROR(overworld.Load(rom));
  ASSIGN_OR_RETURN(const auto location,
                   overworld::ResolveAreaTileForMap(overworld, map_id, x, y));
  ASSIGN_OR_RETURN(const uint16_t tile,
                   overworld::ReadAreaTile(overworld, location));

  formatter.BeginObject("Overworld Tile");
  AddTileLocationFields(formatter, location);
  formatter.AddHexField("tile_id", tile, 4);
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status OverworldSetTileCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status OverworldSetTileCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  if (rom != nullptr && parser.HasLyraWriteAdmission())
    rom->EnableExperimentalPageTile16();
  ASSIGN_OR_RETURN(const int map_id,
                   ParseMapIdArg(parser, "map", TileCommandMapCount(rom)));
  ASSIGN_OR_RETURN(const int x, ParseCoordinateArg(parser, "x"));
  ASSIGN_OR_RETURN(const int y, ParseCoordinateArg(parser, "y"));
  ASSIGN_OR_RETURN(const int tile_value, ParseTileIdArg(parser));
  const bool do_write = parser.HasFlag("write");
  const bool mock_rom = parser.HasFlag("mock-rom");
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  if (auto path = parser.GetString("manifest"); path.has_value()) {
    core::HackManifest manifest;
    RETURN_IF_ERROR(manifest.LoadFromFile(*path));
    RETURN_IF_ERROR(rom->AttachLyraPrivateReservation(manifest));
  }

  // Same guard as the overworld sprite editors: never write a ROM that lives
  // in an Oracle of Secrets checkout unless the caller opts in explicitly.
  const auto active_path = invocation_context.active_rom_path.value_or(
      std::filesystem::path(rom->filename()));
  if (do_write && !mock_rom && !parser.HasFlag("allow-project-rom") &&
      IsOracleProjectRomPath(active_path)) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Refusing --write to %s: it is inside an Oracle of Secrets checkout "
        "(Oracle_main.asm next to its Roms/ folder). Copy the ROM (with "
        "Data/dungeons/custom_collision.json) and write the copy, or pass "
        "--allow-project-rom deliberately.",
        active_path.string()));
  }

  // Preview through the real serializer on an independent image. This keeps
  // dry runs usable when the active project ROM has a read-only command scope.
  std::optional<Rom> preview_rom;
  if (!do_write) {
    preview_rom.emplace(*rom);
    rom = &*preview_rom;
  }
  zelda3::Overworld overworld(rom);
  RETURN_IF_ERROR(overworld.Load(rom));
  ASSIGN_OR_RETURN(const auto location,
                   overworld::ResolveAreaTileForMap(overworld, map_id, x, y));
  const int tile16_count = static_cast<int>(overworld.tiles16().size());
  if (tile_value >= tile16_count) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Tile ID 0x%04X is past the last tile16 definition (0x%04X)",
        tile_value, tile16_count - 1));
  }
  ASSIGN_OR_RETURN(const uint16_t before,
                   overworld::ReadAreaTile(overworld, location));

  formatter.BeginObject("Overworld Tile Write");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  AddTileLocationFields(formatter, location);
  formatter.AddHexField("tile_before", before, 4);
  formatter.AddHexField("tile_after", tile_value, 4);
  const absl::Status status = ApplyTileEdit(
      *rom, overworld, location, static_cast<uint16_t>(tile_value), do_write,
      mock_rom, parser, formatter);
  if (!status.ok()) {
    formatter.AddField("error", std::string(status.message()));
  }
  formatter.EndObject();
  return status;
}

namespace {

// Map and tile ids are hex (numbers are taken as-is); coordinates are decimal
// unless 0x-prefixed. Mirrors the single-tile command's argument rules.
absl::StatusOr<int> JsonHexValue(const nlohmann::json& value,
                                 const std::string& what) {
  if (value.is_number_integer())
    return value.get<int>();
  int parsed = 0;
  if (value.is_string() && ParseHexString(value.get<std::string>(), &parsed))
    return parsed;
  return absl::InvalidArgumentError(
      absl::StrFormat("%s must be a hex string or an integer", what));
}

absl::StatusOr<int> JsonCoordinateValue(const nlohmann::json& value,
                                        const std::string& what) {
  if (value.is_number_integer())
    return value.get<int>();
  if (value.is_string()) {
    const std::string text = value.get<std::string>();
    int parsed = 0;
    if (absl::StartsWithIgnoreCase(text, "0x")) {
      if (ParseHexString(text, &parsed))
        return parsed;
    } else if (absl::SimpleAtoi(text, &parsed)) {
      return parsed;
    }
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "%s must be a decimal coordinate (or 0x-prefixed hex)", what));
}

struct LoadedTileBatchDoc {
  nlohmann::json changes = nlohmann::json::array();
  nlohmann::json fills = nlohmann::json::array();
  nlohmann::json stamps = nlohmann::json::array();
  std::optional<int> default_map;
  bool allow_override = false;
  bool reject_stamp_overlap = false;
  bool has_layered_ops = false;
};

absl::StatusOr<LoadedTileBatchDoc> LoadChangesJson(const std::string& arg) {
  std::string text = arg;
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos ||
      (text[first] != '[' && text[first] != '{')) {
    std::ifstream file(arg, std::ios::binary);
    if (!file) {
      return absl::NotFoundError(
          absl::StrFormat("Cannot read --changes file: %s", arg));
    }
    text.assign(std::istreambuf_iterator<char>(file),
                std::istreambuf_iterator<char>());
  }
  nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
  if (doc.is_discarded())
    return absl::InvalidArgumentError("--changes is not valid JSON");

  LoadedTileBatchDoc out;
  if (doc.is_array()) {
    if (doc.empty()) {
      return absl::InvalidArgumentError(
          "--changes must be a non-empty JSON array of {map, x, y, before?, "
          "after} (or an object with changes/fills/stamps)");
    }
    out.changes = std::move(doc);
    return out;
  }
  if (!doc.is_object()) {
    return absl::InvalidArgumentError(
        "--changes must be a JSON array or object");
  }
  if (doc.contains("default_map") && !doc["default_map"].is_null()) {
    ASSIGN_OR_RETURN(out.default_map,
                     JsonHexValue(doc["default_map"], "default_map"));
  }
  if (doc.contains("allow_override") && doc["allow_override"].is_boolean()) {
    out.allow_override = doc["allow_override"].get<bool>();
  }
  if (doc.contains("reject_stamp_overlap") &&
      doc["reject_stamp_overlap"].is_boolean()) {
    out.reject_stamp_overlap = doc["reject_stamp_overlap"].get<bool>();
  }
  if (doc.contains("changes")) {
    if (!doc["changes"].is_array()) {
      return absl::InvalidArgumentError("changes must be a JSON array");
    }
    out.changes = doc["changes"];
  }
  if (doc.contains("fills")) {
    if (!doc["fills"].is_array()) {
      return absl::InvalidArgumentError("fills must be a JSON array");
    }
    out.fills = doc["fills"];
    if (!out.fills.empty()) {
      out.has_layered_ops = true;
    }
  }
  if (doc.contains("stamps")) {
    if (!doc["stamps"].is_array()) {
      return absl::InvalidArgumentError("stamps must be a JSON array");
    }
    out.stamps = doc["stamps"];
    if (!out.stamps.empty()) {
      out.has_layered_ops = true;
    }
  }
  if (out.changes.empty() && out.fills.empty() && out.stamps.empty()) {
    return absl::InvalidArgumentError(
        "--changes object must contain at least one entry in changes, fills, "
        "or stamps");
  }
  return out;
}

bool IsTransparentStampCell(const nlohmann::json& cell, int transparent_val) {
  if (cell.is_null()) {
    return true;
  }
  if (cell.is_number_integer()) {
    return cell.get<int>() == transparent_val;
  }
  if (cell.is_string()) {
    const std::string s = absl::AsciiStrToLower(
        std::string(absl::StripAsciiWhitespace(cell.get<std::string>())));
    if (s.empty() || s == "." || s == "skip" || s == "null" || s == "-1") {
      return true;
    }
  }
  return false;
}

struct BatchTileChange {
  int index = 0;
  TileEdit edit;
  uint16_t current = 0;
  std::optional<int> expected_before;
};

}  // namespace

absl::Status OverworldSetTilesCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr) {
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status OverworldSetTilesCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  if (rom != nullptr && parser.HasLyraWriteAdmission())
    rom->EnableExperimentalPageTile16();
  const bool do_write = parser.HasFlag("write");
  const bool mock_rom = parser.HasFlag("mock-rom");
  const bool check_placements = parser.HasFlag("check-placements") ||
                                parser.HasFlag("fail-on-placement-error");
  const bool fail_on_placement_error =
      parser.HasFlag("fail-on-placement-error");
  const bool summary_only = parser.HasFlag("summary-only");
  const std::string output_path = parser.GetString("output").value_or("");
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  ASSIGN_OR_RETURN(const LoadedTileBatchDoc batch_doc,
                   LoadChangesJson(parser.GetString("changes").value_or("")));

  if (auto path = parser.GetString("manifest"); path.has_value()) {
    core::HackManifest manifest;
    RETURN_IF_ERROR(manifest.LoadFromFile(*path));
    RETURN_IF_ERROR(rom->AttachLyraPrivateReservation(manifest));
  }

  const auto active_path = !output_path.empty()
                               ? std::filesystem::path(output_path)
                               : invocation_context.active_rom_path.value_or(
                                     std::filesystem::path(rom->filename()));
  if (do_write && !mock_rom && !parser.HasFlag("allow-project-rom") &&
      IsOracleProjectRomPath(active_path)) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Refusing --write to %s: it is inside an Oracle of Secrets checkout "
        "(Oracle_main.asm next to its Roms/ folder). Copy the ROM and write "
        "the copy, or pass --allow-project-rom deliberately.",
        active_path.string()));
  }

  std::optional<Rom> preview_rom;
  if (!do_write) {
    preview_rom.emplace(*rom);
    rom = &*preview_rom;
  }
  zelda3::Overworld overworld(rom);
  RETURN_IF_ERROR(overworld.Load(rom));
  const int map_count = TileCommandMapCount(rom);
  const int tile16_count = static_cast<int>(overworld.tiles16().size());

  std::optional<int> default_map = batch_doc.default_map;
  if (const auto cli_map = parser.GetString("map");
      cli_map.has_value() && !cli_map->empty()) {
    ASSIGN_OR_RETURN(default_map, ParseMapIdArg(parser, "map", map_count));
  }
  if (default_map.has_value()) {
    RETURN_IF_ERROR(ValidateMapId(*default_map, map_count));
  }

  const bool allow_override = batch_doc.allow_override ||
                              batch_doc.has_layered_ops ||
                              parser.HasFlag("allow-override");
  const bool reject_stamp_overlap =
      batch_doc.reject_stamp_overlap || parser.HasFlag("reject-stamp-overlap");

  // Resolve and guard every entry before any edit: one bad entry refuses the
  // whole batch. When fills/stamps are present (or --allow-override), layers
  // resolve deterministically as fills -> changes -> stamps.
  std::vector<BatchTileChange> changes;
  std::vector<std::string> problems;
  std::map<std::array<int, 3>, size_t> seen;  // world, world_x, world_y -> pos
  std::map<std::array<int, 3>, std::string> stamp_owners;
  int next_index = 0;

  auto resolve_entry_map =
      [&](const nlohmann::json& entry) -> absl::StatusOr<int> {
    if (entry.contains("map") && !entry["map"].is_null()) {
      ASSIGN_OR_RETURN(const int m, JsonHexValue(entry["map"], "map"));
      RETURN_IF_ERROR(ValidateMapId(m, map_count));
      return m;
    }
    if (default_map.has_value()) {
      return *default_map;
    }
    return absl::InvalidArgumentError(
        "needs map (or default_map / --map flag)");
  };

  auto stage_cell = [&](int map_id, int x, int y, int after,
                        std::optional<int> expected_before,
                        const std::string& label,
                        const std::optional<std::string>& stamp_name) {
    if (after < 0 || after >= tile16_count) {
      problems.push_back(absl::StrFormat(
          "%s: tile 0x%04X is past the last tile16 definition (0x%04X)", label,
          after, tile16_count - 1));
      return;
    }
    auto location = overworld::ResolveAreaTileForMap(overworld, map_id, x, y);
    if (!location.ok()) {
      problems.push_back(
          absl::StrFormat("%s: %s", label, location.status().message()));
      return;
    }
    auto current = overworld::ReadAreaTile(overworld, *location);
    if (!current.ok()) {
      problems.push_back(
          absl::StrFormat("%s: %s", label, current.status().message()));
      return;
    }
    const std::array<int, 3> key = {location->world, location->world_x,
                                    location->world_y};
    if (stamp_name.has_value() && reject_stamp_overlap) {
      if (auto prev = stamp_owners.find(key); prev != stamp_owners.end()) {
        problems.push_back(absl::StrFormat(
            "%s: stamp '%s' overlaps stamp '%s' at map 0x%02X (%d,%d)", label,
            *stamp_name, prev->second, map_id, x, y));
        return;
      }
      stamp_owners.emplace(key, *stamp_name);
    }

    if (expected_before.has_value() && *expected_before != *current) {
      problems.push_back(absl::StrFormat(
          "%s: map 0x%02X (%d,%d) is 0x%04X, before says 0x%04X", label, map_id,
          x, y, *current, *expected_before));
    }

    if (auto it = seen.find(key); it != seen.end()) {
      if (!allow_override) {
        problems.push_back(absl::StrFormat("%s: same world tile as change %zu",
                                           label, it->second));
        return;
      }
      auto& existing = changes[it->second];
      existing.edit.tile_id = static_cast<uint16_t>(after);
      if (expected_before.has_value()) {
        existing.expected_before = expected_before;
      }
      return;
    }

    BatchTileChange change;
    change.index = next_index++;
    change.edit = TileEdit{*location, static_cast<uint16_t>(after)};
    change.current = *current;
    change.expected_before = expected_before;
    seen.emplace(key, changes.size());
    changes.push_back(change);
  };

  // Layer 1: rectangular fills (with optional only_if match list).
  int fill_cells_staged = 0;
  for (size_t fi = 0; fi < batch_doc.fills.size(); ++fi) {
    const auto& fill = batch_doc.fills[fi];
    const std::string label = absl::StrFormat("fill %zu", fi);
    if (!fill.is_object()) {
      problems.push_back(label + ": not an object");
      continue;
    }
    auto map_id = resolve_entry_map(fill);
    if (!map_id.ok()) {
      problems.push_back(
          absl::StrFormat("%s: %s", label, map_id.status().message()));
      continue;
    }
    const auto* after_key = fill.contains("after")  ? "after"
                            : fill.contains("tile") ? "tile"
                                                    : nullptr;
    const auto* w_key = fill.contains("w")       ? "w"
                        : fill.contains("width") ? "width"
                                                 : nullptr;
    const auto* h_key = fill.contains("h")        ? "h"
                        : fill.contains("height") ? "height"
                                                  : nullptr;
    if (!fill.contains("x") || !fill.contains("y") || w_key == nullptr ||
        h_key == nullptr || after_key == nullptr) {
      problems.push_back(label + ": needs x, y, w/width, h/height, and after");
      continue;
    }
    auto x0 = JsonCoordinateValue(fill["x"], "x");
    auto y0 = JsonCoordinateValue(fill["y"], "y");
    auto w = JsonCoordinateValue(fill[w_key], w_key);
    auto h = JsonCoordinateValue(fill[h_key], h_key);
    auto after = JsonHexValue(fill[after_key], after_key);
    if (!x0.ok() || !y0.ok() || !w.ok() || !h.ok() || !after.ok()) {
      for (const absl::Status& s :
           {x0.status(), y0.status(), w.status(), h.status(), after.status()}) {
        if (!s.ok())
          problems.push_back(absl::StrFormat("%s: %s", label, s.message()));
      }
      continue;
    }
    if (*w <= 0 || *h <= 0 || *w > 64 || *h > 64) {
      problems.push_back(label + ": w and h must be in 1..64");
      continue;
    }
    std::set<uint16_t> only_if;
    bool has_only_if = false;
    if (fill.contains("only_if") && !fill["only_if"].is_null()) {
      has_only_if = true;
      if (!fill["only_if"].is_array() || fill["only_if"].empty()) {
        problems.push_back(label + ": only_if must be a non-empty array");
        continue;
      }
      bool ok_only = true;
      for (const auto& item : fill["only_if"]) {
        auto tv = JsonHexValue(item, "only_if[]");
        if (!tv.ok() || *tv < 0 || *tv >= tile16_count) {
          problems.push_back(label + ": invalid tile in only_if");
          ok_only = false;
          break;
        }
        only_if.insert(static_cast<uint16_t>(*tv));
      }
      if (!ok_only)
        continue;
    }
    for (int dy = 0; dy < *h; ++dy) {
      for (int dx = 0; dx < *w; ++dx) {
        const int cx = *x0 + dx;
        const int cy = *y0 + dy;
        if (has_only_if) {
          auto loc =
              overworld::ResolveAreaTileForMap(overworld, *map_id, cx, cy);
          if (!loc.ok()) {
            problems.push_back(
                absl::StrFormat("%s: %s", label, loc.status().message()));
            continue;
          }
          uint16_t effective_cur = 0;
          const std::array<int, 3> key = {loc->world, loc->world_x,
                                          loc->world_y};
          if (auto prev = seen.find(key); prev != seen.end()) {
            effective_cur = changes[prev->second].edit.tile_id;
          } else {
            auto cur = overworld::ReadAreaTile(overworld, *loc);
            if (!cur.ok()) {
              problems.push_back(
                  absl::StrFormat("%s: %s", label, cur.status().message()));
              continue;
            }
            effective_cur = *cur;
          }
          if (!only_if.contains(effective_cur)) {
            continue;
          }
        }
        stage_cell(*map_id, cx, cy, *after, std::nullopt, label, std::nullopt);
        ++fill_cells_staged;
      }
    }
  }

  // Layer 2: explicit per-cell changes.
  for (size_t i = 0; i < batch_doc.changes.size(); ++i) {
    const auto& entry = batch_doc.changes[i];
    const std::string label = absl::StrFormat("change %zu", i);
    auto fail = [&](const std::string& message) {
      problems.push_back(absl::StrFormat("%s: %s", label, message));
    };
    if (!entry.is_object()) {
      fail("not an object");
      continue;
    }
    const auto* after_key = entry.contains("after")  ? "after"
                            : entry.contains("tile") ? "tile"
                                                     : nullptr;
    if ((!entry.contains("map") && !default_map.has_value()) ||
        !entry.contains("x") || !entry.contains("y") || after_key == nullptr) {
      fail("needs map, x, y and after");
      continue;
    }
    auto map_id = resolve_entry_map(entry);
    auto x = JsonCoordinateValue(entry["x"], "x");
    auto y = JsonCoordinateValue(entry["y"], "y");
    auto after = JsonHexValue(entry[after_key], after_key);
    for (const absl::Status& status :
         {map_id.status(), x.status(), y.status(), after.status()}) {
      if (!status.ok())
        fail(std::string(status.message()));
    }
    if (!map_id.ok() || !x.ok() || !y.ok() || !after.ok())
      continue;
    std::optional<int> expected_before;
    if (entry.contains("before") && !entry["before"].is_null()) {
      auto before = JsonHexValue(entry["before"], "before");
      if (!before.ok()) {
        fail(std::string(before.status().message()));
        continue;
      }
      expected_before = *before;
    }
    stage_cell(*map_id, *x, *y, *after, expected_before, label, std::nullopt);
  }

  // Layer 3: multi-tile 2D stamps (with transparent skips + optional overlap
  // rejection).
  int stamp_cells_staged = 0;
  for (size_t si = 0; si < batch_doc.stamps.size(); ++si) {
    const auto& stamp = batch_doc.stamps[si];
    const std::string name =
        (stamp.is_object() && stamp.contains("name") &&
         stamp["name"].is_string() && !stamp["name"].get<std::string>().empty())
            ? stamp["name"].get<std::string>()
            : absl::StrFormat("stamp_%zu", si);
    const std::string label = absl::StrFormat("stamp %zu (%s)", si, name);
    if (!stamp.is_object()) {
      problems.push_back(label + ": not an object");
      continue;
    }
    auto map_id = resolve_entry_map(stamp);
    if (!map_id.ok()) {
      problems.push_back(
          absl::StrFormat("%s: %s", label, map_id.status().message()));
      continue;
    }
    if (!stamp.contains("x") || !stamp.contains("y")) {
      problems.push_back(label + ": needs x and y");
      continue;
    }
    auto x0 = JsonCoordinateValue(stamp["x"], "x");
    auto y0 = JsonCoordinateValue(stamp["y"], "y");
    if (!x0.ok() || !y0.ok()) {
      if (!x0.ok())
        problems.push_back(
            absl::StrFormat("%s: %s", label, x0.status().message()));
      if (!y0.ok())
        problems.push_back(
            absl::StrFormat("%s: %s", label, y0.status().message()));
      continue;
    }
    int transparent_val = -1;
    if (stamp.contains("transparent") &&
        stamp["transparent"].is_number_integer()) {
      transparent_val = stamp["transparent"].get<int>();
    }

    int w = 0;
    int h = 0;
    std::vector<nlohmann::json> cells;
    if (stamp.contains("rows") && stamp["rows"].is_array() &&
        !stamp["rows"].empty()) {
      h = static_cast<int>(stamp["rows"].size());
      bool rows_ok = true;
      for (int r = 0; r < h; ++r) {
        if (!stamp["rows"][r].is_array() || stamp["rows"][r].empty()) {
          problems.push_back(label +
                             ": each row in rows must be a non-empty array");
          rows_ok = false;
          break;
        }
        if (r == 0) {
          w = static_cast<int>(stamp["rows"][r].size());
        } else if (static_cast<int>(stamp["rows"][r].size()) != w) {
          problems.push_back(label + ": rows must all have equal length");
          rows_ok = false;
          break;
        }
        for (const auto& cell : stamp["rows"][r]) {
          cells.push_back(cell);
        }
      }
      if (!rows_ok)
        continue;
    } else if (stamp.contains("tiles") && stamp["tiles"].is_array() &&
               stamp.contains("width") && stamp.contains("height")) {
      auto parsed_w = JsonCoordinateValue(stamp["width"], "width");
      auto parsed_h = JsonCoordinateValue(stamp["height"], "height");
      if (!parsed_w.ok() || !parsed_h.ok() || *parsed_w <= 0 ||
          *parsed_h <= 0) {
        problems.push_back(label +
                           ": width and height must be positive integers");
        continue;
      }
      w = *parsed_w;
      h = *parsed_h;
      if (static_cast<int>(stamp["tiles"].size()) != w * h) {
        problems.push_back(
            absl::StrFormat("%s: tiles length (%zu) != width*height (%d)",
                            label, stamp["tiles"].size(), w * h));
        continue;
      }
      for (const auto& cell : stamp["tiles"]) {
        cells.push_back(cell);
      }
    } else {
      problems.push_back(label +
                         ": needs either rows[][] or width + height + tiles[]");
      continue;
    }

    for (int dy = 0; dy < h; ++dy) {
      for (int dx = 0; dx < w; ++dx) {
        const auto& cell = cells[static_cast<size_t>(dy * w + dx)];
        if (IsTransparentStampCell(cell, transparent_val)) {
          continue;
        }
        auto tile_id = JsonHexValue(cell, "stamp tile");
        if (!tile_id.ok()) {
          problems.push_back(absl::StrFormat("%s (%d,%d): %s", label, dx, dy,
                                             tile_id.status().message()));
          continue;
        }
        stage_cell(*map_id, *x0 + dx, *y0 + dy, *tile_id, std::nullopt, label,
                   name);
        ++stamp_cells_staged;
      }
    }
  }

  formatter.BeginObject("Overworld Tiles Write");
  formatter.AddField("mode", do_write ? "write" : "dry-run");
  formatter.AddField("change_count",
                     batch_doc.has_layered_ops
                         ? static_cast<int>(changes.size())
                         : static_cast<int>(batch_doc.changes.size()));
  if (!batch_doc.fills.empty()) {
    formatter.AddField("fills_count", static_cast<int>(batch_doc.fills.size()));
    formatter.AddField("fill_cells_staged", fill_cells_staged);
  }
  if (!batch_doc.stamps.empty()) {
    formatter.AddField("stamps_count",
                       static_cast<int>(batch_doc.stamps.size()));
    formatter.AddField("stamp_cells_staged", stamp_cells_staged);
  }
  int to_change = 0;
  for (const auto& change : changes)
    to_change += change.current != change.edit.tile_id ? 1 : 0;
  formatter.AddField("tiles_to_change", to_change);
  if (!problems.empty()) {
    formatter.AddField("problem_count", static_cast<int>(problems.size()));
    formatter.BeginArray("problems");
    for (const auto& problem : problems)
      formatter.AddArrayItem(problem);
    formatter.EndArray();
    formatter.AddField("write_status", "refused");
    formatter.EndObject();
    return absl::FailedPreconditionError(absl::StrFormat(
        "%d problem(s) failed validation or guards; nothing was written. "
        "First: %s",
        static_cast<int>(problems.size()), problems.front()));
  }

  std::vector<TileEdit> edits;
  edits.reserve(changes.size());
  for (const auto& change : changes)
    edits.push_back(change.edit);
  TileBatchApplyOptions apply_opts;
  apply_opts.do_write = do_write;
  apply_opts.mock_rom = mock_rom;
  apply_opts.output_path = output_path;
  apply_opts.check_placements = check_placements;
  apply_opts.fail_on_placement_error = fail_on_placement_error;
  apply_opts.allow_placement_at =
      parser.GetString("allow-placement-at").value_or("");
  std::vector<uint16_t> readback;
  absl::Status status =
      ApplyTileEdits(*rom, overworld, edits, apply_opts, formatter, &readback);
  // The edit transaction can refuse a syntactically valid batch as a unit.
  // The per-actor breakdown is in placement_audit.
  formatter.AddField("problem_count", status.ok() ? 0 : 1);
  int readback_mismatches = 0;
  if (readback.size() == changes.size()) {
    if (!summary_only) {
      formatter.BeginArray("changes");
    }
    for (size_t i = 0; i < changes.size(); ++i) {
      const auto& change = changes[i];
      const auto& loc = change.edit.location;
      const bool matches = readback[i] == change.edit.tile_id;
      readback_mismatches += matches ? 0 : 1;
      if (!summary_only) {
        formatter.BeginObject();
        formatter.AddField("index", change.index);
        formatter.AddHexField("map_id", loc.map_id, 2);
        formatter.AddField("x", loc.area_x);
        formatter.AddField("y", loc.area_y);
        formatter.AddHexField("screen", loc.screen_id, 2);
        formatter.AddField("screen_x", loc.screen_x);
        formatter.AddField("screen_y", loc.screen_y);
        formatter.AddHexField("tile_before", change.current, 4);
        formatter.AddHexField("tile_after", change.edit.tile_id, 4);
        formatter.AddHexField("readback", readback[i], 4);
        formatter.AddField("readback_ok", matches);
        formatter.EndObject();
      }
    }
    if (!summary_only) {
      formatter.EndArray();
    }
    formatter.AddField("readback_mismatches", readback_mismatches);
    if (status.ok() && readback_mismatches > 0) {
      status = absl::DataLossError(absl::StrFormat(
          "%d edited tile(s) did not read back", readback_mismatches));
    }
  }
  if (!status.ok()) {
    formatter.AddField("error", std::string(status.message()));
  }
  formatter.EndObject();
  return status;
}

absl::Status OverworldFindTileCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const int tile_id, ParseTileIdArg(parser));

  overworld::TileSearchOptions options;
  if (parser.GetString("map").has_value()) {
    ASSIGN_OR_RETURN(const int map_id,
                     ParseMapIdArg(parser, "map", TileCommandMapCount(rom)));
    options.map_id = map_id;
  }
  if (auto world = parser.GetString("world"); world.has_value()) {
    ASSIGN_OR_RETURN(const int world_id,
                     overworld::ParseWorldSpecifier(*world));
    options.world = world_id;
  }

  // Load the Overworld from ROM
  zelda3::Overworld overworld(rom);
  auto ow_status = overworld.Load(rom);
  if (!ow_status.ok()) {
    return ow_status;
  }

  // Call the helper function to find tile matches
  auto matches_or = overworld::FindTileMatches(
      overworld, static_cast<uint16_t>(tile_id), options);
  if (!matches_or.ok()) {
    return matches_or.status();
  }
  const auto& matches = matches_or.value();

  // Format the output
  formatter.BeginObject("Overworld Tile Search");
  formatter.AddField("tile_id", absl::StrFormat("0x%04X", tile_id));
  formatter.AddField("matches_found", static_cast<int>(matches.size()));
  formatter.AddField("coordinates",
                     "x/y are area-relative (overworld-get-tile/set-tile "
                     "input); local_x/local_y are within map_id; "
                     "global_x/global_y index the world grid");

  formatter.BeginArray("matches");
  for (const auto& match : matches) {
    formatter.BeginObject();
    formatter.AddField("map_id", absl::StrFormat("0x%02X", match.map_id));
    formatter.AddField("world", overworld::WorldName(match.world));
    if (auto area = overworld::LocateScreenTile(overworld, match.map_id,
                                                match.local_x, match.local_y);
        area.ok()) {
      formatter.AddField("parent_area",
                         absl::StrFormat("0x%02X", area->parent_map));
      formatter.AddField("x", area->area_x);
      formatter.AddField("y", area->area_y);
    }
    formatter.AddField("local_x", match.local_x);
    formatter.AddField("local_y", match.local_y);
    formatter.AddField("global_x", match.global_x);
    formatter.AddField("global_y", match.global_y);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status OverworldDescribeMapCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  ASSIGN_OR_RETURN(const int screen_id,
                   ParseMapIdArg(parser, "screen", TileCommandMapCount(rom)));

  // Load the Overworld from ROM
  zelda3::Overworld overworld(rom);
  auto ow_status = overworld.Load(rom);
  if (!ow_status.ok()) {
    return ow_status;
  }

  // Call the helper function to build the map summary
  auto summary_or = overworld::BuildMapSummary(overworld, screen_id);
  if (!summary_or.ok()) {
    return summary_or.status();
  }
  const auto& summary = summary_or.value();

  // Format the output using OutputFormatter
  formatter.AddField("screen_id", absl::StrFormat("0x%02X", summary.map_id));
  formatter.AddField("world", overworld::WorldName(summary.world));

  formatter.BeginObject("grid");
  formatter.AddField("x", summary.map_x);
  formatter.AddField("y", summary.map_y);
  formatter.AddField("local_index", summary.local_index);
  formatter.EndObject();

  formatter.BeginObject("size");
  formatter.AddField("label", summary.area_size);
  formatter.AddField("is_large", summary.is_large_map);
  formatter.AddField("parent", absl::StrFormat("0x%02X", summary.parent_map));
  formatter.AddField("quadrant", summary.large_quadrant);
  // Coordinate bounds for overworld-get-tile/set-tile on this area.
  if (const auto* parent = overworld.overworld_map(summary.parent_map);
      parent != nullptr) {
    const auto [columns, rows] = overworld::AreaScreenSpan(*parent);
    formatter.AddField("area_tiles",
                       absl::StrFormat("%dx%d", columns * 32, rows * 32));
  }
  formatter.EndObject();

  formatter.AddField("message_id",
                     absl::StrFormat("0x%04X", summary.message_id));
  formatter.AddField("area_graphics",
                     absl::StrFormat("0x%02X", summary.area_graphics));
  formatter.AddField("area_palette",
                     absl::StrFormat("0x%02X", summary.area_palette));
  formatter.AddField("main_palette",
                     absl::StrFormat("0x%02X", summary.main_palette));
  formatter.AddField("animated_gfx",
                     absl::StrFormat("0x%02X", summary.animated_gfx));
  formatter.AddField("subscreen_overlay",
                     absl::StrFormat("0x%04X", summary.subscreen_overlay));
  formatter.AddField("area_specific_bg_color",
                     absl::StrFormat("0x%04X", summary.area_specific_bg_color));

  // Entrances
  formatter.BeginArray("entrances");
  auto entrances_or = zelda3::LoadEntrances(rom);
  if (entrances_or.ok()) {
    for (const auto& entrance : entrances_or.value()) {
      if (entrance.map_id_ == screen_id) {
        formatter.BeginObject();
        formatter.AddField("entrance_id", entrance.entrance_id_);
        formatter.AddField("x", entrance.x_);
        formatter.AddField("y", entrance.y_);
        formatter.AddField("is_hole", false);
        formatter.EndObject();
      }
    }
  }
  // Holes (as entrances)
  auto holes_or = zelda3::LoadHoles(rom);
  if (holes_or.ok()) {
    for (const auto& hole : holes_or.value()) {
      if (hole.map_id_ == screen_id) {
        formatter.BeginObject();
        formatter.AddField("entrance_id", hole.entrance_id_);
        formatter.AddField("x", hole.x_);
        formatter.AddField("y", hole.y_);
        formatter.AddField("is_hole", true);
        formatter.EndObject();
      }
    }
  }
  formatter.EndArray();

  // Exits
  formatter.BeginArray("exits");
  auto exits_or = zelda3::LoadExits(rom);
  if (exits_or.ok()) {
    for (const auto& exit : exits_or.value()) {
      if (exit.map_id_ == screen_id) {
        formatter.BeginObject();
        formatter.AddField("room_id", exit.room_id_);
        formatter.AddField("x", exit.x_);
        formatter.AddField("y", exit.y_);
        formatter.EndObject();
      }
    }
  }
  formatter.EndArray();

  formatter.BeginArray("sprite_graphics");
  for (uint8_t gfx : summary.sprite_graphics) {
    formatter.AddArrayItem(absl::StrFormat("0x%02X", gfx));
  }
  formatter.EndArray();

  formatter.BeginArray("sprite_palettes");
  for (uint8_t pal : summary.sprite_palettes) {
    formatter.AddArrayItem(absl::StrFormat("0x%02X", pal));
  }
  formatter.EndArray();

  formatter.BeginArray("area_music");
  for (uint8_t music : summary.area_music) {
    formatter.AddArrayItem(absl::StrFormat("0x%02X", music));
  }
  formatter.EndArray();

  formatter.BeginArray("static_graphics");
  for (uint8_t sgfx : summary.static_graphics) {
    formatter.AddArrayItem(absl::StrFormat("0x%02X", sgfx));
  }
  formatter.EndArray();

  formatter.BeginObject("overlay");
  formatter.AddField("enabled", summary.has_overlay);
  formatter.AddField("id", absl::StrFormat("0x%04X", summary.overlay_id));
  formatter.EndObject();

  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status OverworldListWarpsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto screen_id_str = parser.GetString("screen").value_or("all");

  // Validate the optional screen filter against native capacity before Load
  // so out-of-range tail IDs report Map ID errors instead of later load noise.
  overworld::WarpQuery query;
  if (screen_id_str != "all") {
    ASSIGN_OR_RETURN(const int map_id,
                     ParseMapIdArg(parser, "screen", TileCommandMapCount(rom)));
    query.map_id = map_id;
  }

  // Load the Overworld from ROM
  zelda3::Overworld overworld(rom);
  auto ow_status = overworld.Load(rom);
  if (!ow_status.ok()) {
    return ow_status;
  }

  // Call the helper function to collect warp entries
  auto warps_or = overworld::CollectWarpEntries(overworld, query);
  if (!warps_or.ok()) {
    return warps_or.status();
  }
  const auto& warps = warps_or.value();

  // Format the output
  formatter.BeginObject("Overworld Warps");
  formatter.AddField("screen_filter", screen_id_str);
  formatter.AddField("total_warps", static_cast<int>(warps.size()));

  formatter.BeginArray("warps");
  for (const auto& warp : warps) {
    formatter.BeginObject();
    formatter.AddField("type", overworld::WarpTypeName(warp.type));
    formatter.AddField("map_id", absl::StrFormat("0x%02X", warp.map_id));
    formatter.AddField("world", overworld::WorldName(warp.world));
    formatter.AddField("position",
                       absl::StrFormat("(%d,%d)", warp.pixel_x, warp.pixel_y));
    formatter.AddField("map_pos", absl::StrFormat("0x%04X", warp.map_pos));

    if (warp.entrance_id.has_value()) {
      formatter.AddField("entrance_id",
                         absl::StrFormat("0x%02X", warp.entrance_id.value()));
    }
    if (warp.entrance_name.has_value()) {
      formatter.AddField("entrance_name", warp.entrance_name.value());
    }
    if (warp.room_id.has_value()) {
      formatter.AddField("room_id",
                         absl::StrFormat("0x%04X", warp.room_id.value()));
    }

    formatter.AddField("deleted", warp.deleted);
    formatter.AddField("is_hole", warp.is_hole);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status OverworldListSpritesCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto screen_id_str = parser.GetString("screen").value_or("all");

  overworld::SpriteQuery query;
  std::string phase_filter = "all";
  if (auto phase_str = parser.GetString("phase"); phase_str.has_value()) {
    int phase = -1;
    if (!absl::SimpleAtoi(*phase_str, &phase) || phase < 0 || phase > 2) {
      return absl::InvalidArgumentError("--phase must be 0, 1, or 2");
    }
    query.phase = phase;
    phase_filter = *phase_str;
  }
  std::optional<int> sprite_filter;
  if (auto sprite_str = parser.GetString("sprite");
      sprite_str.has_value() && !sprite_str->empty()) {
    int sprite_id = -1;
    if (!ParseHexString(*sprite_str, &sprite_id) || sprite_id < 0 ||
        sprite_id > 0xFF) {
      return absl::InvalidArgumentError(
          "--sprite must be a hex ID in 0x00..0xFF");
    }
    sprite_filter = sprite_id;
  }

  // Load the Overworld from ROM
  zelda3::Overworld overworld(rom);
  auto ow_status = overworld.Load(rom);
  if (!ow_status.ok()) {
    return ow_status;
  }

  // Sprites are stored on the parent area; a child screen resolves to it.
  std::optional<int> requested_screen;
  if (screen_id_str != "all") {
    int map_id;
    if (!ParseHexString(screen_id_str, &map_id)) {
      return absl::InvalidArgumentError(
          "Invalid screen ID format. Must be hex.");
    }
    const auto* map = overworld.overworld_map(map_id);
    if (map == nullptr) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Screen 0x%02X is out of range", map_id));
    }
    requested_screen = map_id;
    query.map_id = map->parent();
  }

  auto sprites_or = overworld::CollectOverworldSprites(overworld, query);
  if (!sprites_or.ok()) {
    return sprites_or.status();
  }
  const auto& all_sprites = sprites_or.value();
  std::vector<overworld::OverworldSprite> sprites;
  sprites.reserve(all_sprites.size());
  for (const auto& sprite : all_sprites) {
    if (sprite_filter.has_value() &&
        static_cast<int>(sprite.sprite_id) != *sprite_filter) {
      continue;
    }
    sprites.push_back(sprite);
  }

  formatter.BeginObject("Overworld Sprites");
  formatter.AddField("screen_filter", screen_id_str);
  if (requested_screen.has_value()) {
    formatter.AddField("parent_area", absl::StrFormat("0x%02X", *query.map_id));
  }
  formatter.AddField("phase_filter", phase_filter);
  if (sprite_filter.has_value()) {
    formatter.AddField("sprite_filter",
                       absl::StrFormat("0x%02X", *sprite_filter));
  }
  formatter.AddField(
      "phase_legend",
      "0=beginning, 1=first_part, 2=second_part (vanilla: game state "
      "<2 / 2 / >=3; Oracle ZSOW: GameState 0-1 / GameState 2 day / night or "
      "GameState 3)");
  formatter.AddField("total_sprites", static_cast<int>(sprites.size()));

  formatter.BeginArray("sprites");
  for (const auto& sprite : sprites) {
    formatter.BeginObject();
    formatter.AddField("phase", sprite.phase);
    formatter.AddField("phase_name", overworld::SpritePhaseName(sprite.phase));
    formatter.AddField("list_index", sprite.list_index);
    formatter.AddField("sprite_id",
                       absl::StrFormat("0x%02X", sprite.sprite_id));
    formatter.AddField("map_id", absl::StrFormat("0x%02X", sprite.map_id));
    formatter.AddField("world", overworld::WorldName(sprite.world));
    formatter.AddField("position",
                       absl::StrFormat("(%d,%d)", sprite.x, sprite.y));
    formatter.AddField(
        "tile", absl::StrFormat("(%d,%d)", sprite.local_x, sprite.local_y));

    util::AddSpriteNameFields(formatter, sprite.sprite_id);

    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status OverworldListItemsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto screen_id_str = parser.GetString("screen").value_or("all");

  // Load the Overworld from ROM
  zelda3::Overworld overworld(rom);
  auto ow_status = overworld.Load(rom);
  if (!ow_status.ok()) {
    return ow_status;
  }

  // Optional screen filter
  std::optional<int> map_filter;
  if (screen_id_str != "all") {
    int map_id;
    if (!ParseHexString(screen_id_str, &map_id)) {
      return absl::InvalidArgumentError(
          "Invalid screen ID format. Must be hex.");
    }
    map_filter = map_id;
  }

  // Load() already resolved the native item directory. On compiled ROMs
  // the legacy pointer operand can be a JSL target instead of table data.
  const auto& items = overworld.all_items();

  formatter.BeginObject("Overworld Items");
  formatter.AddField("screen_filter", screen_id_str);

  formatter.BeginArray("items");
  int total_items = 0;
  for (const auto& item : items) {
    if (map_filter.has_value() &&
        static_cast<int>(item.room_map_id_) != map_filter.value()) {
      continue;
    }

    std::string world_name = "Unknown";
    auto world_or = overworld::InferWorldFromMapId(item.room_map_id_);
    if (world_or.ok()) {
      world_name = overworld::WorldName(world_or.value());
    }

    formatter.BeginObject();
    formatter.AddField("item_id", absl::StrFormat("0x%02X", item.id_));

    formatter.AddField("item_name", ResolveSecretItemName(item.id_));

    formatter.AddField("map_id", absl::StrFormat("0x%02X", item.room_map_id_));
    formatter.AddField("world", world_name);
    formatter.AddField("tile_pos",
                       absl::StrFormat("(%d,%d)", item.game_x_, item.game_y_));
    formatter.AddField("pixel_pos",
                       absl::StrFormat("(%d,%d)", item.x_, item.y_));
    formatter.EndObject();

    total_items++;
  }
  formatter.EndArray();
  formatter.AddField("total_items", total_items);
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status OverworldGetEntranceCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto entrance_id_str = parser.GetString("entrance").value();

  int entrance_id;
  if (!ParseHexString(entrance_id_str, &entrance_id) || entrance_id < 0 ||
      entrance_id > 0xFF) {
    return absl::InvalidArgumentError(
        "Invalid entrance ID. Must be hex in 0x00-0xFF.");
  }

  if (parser.HasLyraWriteAdmission())
    rom->EnableExperimentalPageTile16();
  ScopedRomReadOnly read_only(*rom);

  // Load the Overworld from ROM
  zelda3::Overworld overworld(rom);
  auto ow_status = overworld.Load(rom);
  if (!ow_status.ok()) {
    return ow_status;
  }

  // Call the helper function to get entrance details
  auto details_or = overworld::GetEntranceDetails(overworld, entrance_id);
  if (!details_or.ok()) {
    return details_or.status();
  }
  const auto& details = details_or.value();

  // Format the output
  formatter.BeginObject("Overworld Entrance");
  formatter.AddField("entrance_id",
                     absl::StrFormat("0x%02X", details.entrance_id));
  formatter.AddField("marker_index", details.marker_index);
  formatter.AddField("map_id", absl::StrFormat("0x%02X", details.map_id));
  formatter.AddField("world", overworld::WorldName(details.world));
  formatter.AddField("position",
                     absl::StrFormat("(%d,%d)", details.x, details.y));
  formatter.AddField("area_position", absl::StrFormat("(%d,%d)", details.area_x,
                                                      details.area_y));
  formatter.AddField("map_pos", absl::StrFormat("0x%04X", details.map_pos));
  formatter.AddField("is_hole", details.is_hole);

  if (details.entrance_name.has_value()) {
    formatter.AddField("name", details.entrance_name.value());
  }

  formatter.BeginArray("markers");
  for (const int index : details.marker_indices) {
    const auto& marker = overworld.entrances()[index];
    formatter.BeginObject();
    formatter.AddField("marker_index", index);
    formatter.AddField("map_id", absl::StrFormat("0x%02X", marker.map_id_));
    formatter.AddField("map_pos", absl::StrFormat("0x%04X", marker.map_pos_));
    formatter.EndObject();
  }
  formatter.EndArray();

  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status OverworldTileStatsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  overworld::TileUsageQuery query;
  const bool has_screen = parser.GetString("screen").has_value();
  const bool has_map = parser.GetString("map").has_value();
  if (has_screen || has_map) {
    const int map_count = TileCommandMapCount(rom);
    ASSIGN_OR_RETURN(
        const int map_id,
        ParseMapIdArg(parser, has_screen ? "screen" : "map", map_count));
    if (has_screen && has_map) {
      ASSIGN_OR_RETURN(const int other,
                       ParseMapIdArg(parser, "map", map_count));
      if (other != map_id) {
        return absl::InvalidArgumentError(
            "--screen and --map name different screens; pass one");
      }
    }
    query.map_id = map_id;
  }
  if (auto world = parser.GetString("world"); world.has_value()) {
    ASSIGN_OR_RETURN(const int world_id,
                     overworld::ParseWorldSpecifier(*world));
    query.world = world_id;
  }
  if (parser.GetString("tile").has_value()) {
    ASSIGN_OR_RETURN(const int tile_id, ParseTileIdArg(parser));
    query.tile_id = static_cast<uint16_t>(tile_id);
  }
  int top = 32;
  if (parser.GetString("top").has_value()) {
    auto top_or = parser.GetInt("top");
    if (!top_or.ok() || *top_or < 0) {
      return absl::InvalidArgumentError(
          "--top must be a non-negative count (0 lists every tile)");
    }
    top = *top_or;
  }
  const bool details = parser.HasFlag("details");
  if (details && !query.tile_id.has_value()) {
    return absl::InvalidArgumentError("--details describes one --tile");
  }

  // Graphics sources resolve only with game data; plain counts never load it.
  std::unique_ptr<zelda3::GameData> game_data;
  if (details) {
    game_data = std::make_unique<zelda3::GameData>();
    zelda3::LoadOptions options;
    options.expand_rom = false;
    RETURN_IF_ERROR(zelda3::LoadGameData(*rom, *game_data, options));
  }
  zelda3::Overworld overworld(rom, game_data.get());
  RETURN_IF_ERROR(overworld.Load(rom));
  ASSIGN_OR_RETURN(const auto summary,
                   overworld::CollectTileUsage(overworld, query));
  std::optional<overworld::Tile16Details> described;
  if (details) {
    std::vector<int> using_screens;
    for (const auto& screen : summary.screens) {
      if (screen.tile_count > 0)
        using_screens.push_back(screen.map_id);
    }
    ASSIGN_OR_RETURN(described, overworld::DescribeTile16(
                                    overworld, *query.tile_id, using_screens));
  }

  formatter.BeginObject("Overworld Tile Statistics");
  formatter.AddField("screen_filter",
                     query.map_id.has_value()
                         ? absl::StrFormat("0x%02X", *query.map_id)
                         : std::string("all"));
  formatter.AddField("world_filter", query.world.has_value()
                                         ? overworld::WorldName(*query.world)
                                         : std::string("all"));
  formatter.AddField("screens_scanned", summary.screens_scanned);
  formatter.AddField("total_tiles", summary.total_tiles);
  formatter.AddField("unique_tiles", static_cast<int>(summary.tiles.size()));

  if (query.tile_id.has_value()) {
    int count = 0;
    int screens = 0;
    for (const auto& usage : summary.tiles) {
      if (usage.tile_id == *query.tile_id) {
        count = usage.count;
        screens = usage.screens;
        break;
      }
    }
    formatter.BeginObject("tile");
    formatter.AddField("tile_id", absl::StrFormat("0x%04X", *query.tile_id));
    formatter.AddField("count", count);
    formatter.AddField("screens", screens);
    if (described.has_value()) {
      formatter.BeginArray("quadrants");
      for (const auto& q : described->quadrants) {
        formatter.BeginObject();
        formatter.AddHexField("word", q.word, 4);
        formatter.AddHexField("tile8_id", q.tile8_id, 3);
        formatter.AddField("palette", q.palette);
        formatter.AddField("priority", q.priority);
        formatter.AddField("flip_x", q.flip_x);
        formatter.AddField("flip_y", q.flip_y);
        if (q.tile_type.has_value())
          formatter.AddHexField("tile_type", *q.tile_type, 2);
        else
          formatter.AddField("tile_type", "unresolved");
        formatter.EndObject();
      }
      formatter.EndArray();
      formatter.AddField("graphics_preview", "not_applied");
      formatter.AddField("source_group_count",
                         static_cast<int>(described->source_groups.size()));
      formatter.BeginArray("source_groups");
      for (const auto& group : described->source_groups) {
        formatter.BeginObject();
        formatter.BeginArray("screens");
        for (const int screen : group.screens)
          formatter.AddArrayItem(absl::StrFormat("0x%02X", screen));
        formatter.EndArray();
        formatter.BeginArray("quadrants");
        for (const auto& source : group.sources) {
          formatter.BeginObject();
          formatter.AddField("kind",
                             overworld::GraphicsSourceKindName(source.kind));
          formatter.AddField("slot", source.slot);
          if (source.sheet >= 0) {
            formatter.AddField("sheet", source.sheet);
            formatter.AddField("sheet_override", source.sheet_override);
            formatter.AddField("palette_half",
                               source.high_palette_half ? "high" : "low");
          }
          formatter.EndObject();
        }
        formatter.EndArray();
        formatter.EndObject();
      }
      formatter.EndArray();
    }
    formatter.EndObject();
  }

  formatter.BeginArray("worlds");
  for (const auto& world : summary.worlds) {
    formatter.BeginObject();
    formatter.AddField("world", overworld::WorldName(world.world));
    formatter.AddField("screens", world.screens);
    formatter.AddField("total_tiles", world.total_tiles);
    formatter.AddField("unique_tiles", world.unique_tiles);
    formatter.EndObject();
  }
  formatter.EndArray();

  // Per screen: each 32x32 block of the world grid (child screens of a
  // multi-screen area are listed separately with their parent_area).
  formatter.BeginArray("screens");
  for (const auto& screen : summary.screens) {
    formatter.BeginObject();
    formatter.AddField("map_id", absl::StrFormat("0x%02X", screen.map_id));
    formatter.AddField("world", overworld::WorldName(screen.world));
    formatter.AddField("parent_area",
                       absl::StrFormat("0x%02X", screen.parent_map));
    formatter.AddField("total_tiles", screen.total_tiles);
    formatter.AddField("unique_tiles", screen.unique_tiles);
    formatter.AddField("top_tile", absl::StrFormat("0x%04X", screen.top_tile));
    formatter.AddField("top_tile_count", screen.top_tile_count);
    if (query.tile_id.has_value()) {
      formatter.AddField("tile_count", screen.tile_count);
    }
    formatter.EndObject();
  }
  formatter.EndArray();

  const size_t shown = top == 0 ? summary.tiles.size()
                                : std::min<size_t>(summary.tiles.size(), top);
  formatter.AddField("tile_counts_shown", static_cast<int>(shown));
  formatter.BeginArray("tile_counts");
  for (size_t i = 0; i < shown; ++i) {
    const auto& usage = summary.tiles[i];
    formatter.BeginObject();
    formatter.AddField("tile_id", absl::StrFormat("0x%04X", usage.tile_id));
    formatter.AddField("count", usage.count);
    formatter.AddField("screens", usage.screens);
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.EndObject();

  return absl::OkStatus();
}

absl::Status OverworldSetMosaicCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  return ExecuteWithContext(rom, parser, formatter, {});
}

absl::Status OverworldSetMosaicCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  if (rom == nullptr) {
    return absl::InvalidArgumentError("ROM is required");
  }
  uint32_t map_id = 0;
  if (!ParseHexString(parser.GetString("map").value(), &map_id)) {
    return absl::InvalidArgumentError("Invalid --map hex value");
  }
  if (map_id > 0xBF) {
    return absl::InvalidArgumentError("map must be $00-$BF");
  }
  const auto value_arg = parser.GetString("value");
  std::optional<uint32_t> value_opt;
  if (value_arg.has_value()) {
    uint32_t parsed_value = 0;
    if (!ParseHexString(*value_arg, &parsed_value)) {
      return absl::InvalidArgumentError("Invalid --value hex value");
    }
    if (parsed_value > 0x0F) {
      return absl::InvalidArgumentError(
          "value must be ....udlr in the low nibble ($00-$0F)");
    }
    value_opt = parsed_value;
  }
  const bool output_requested =
      parser.HasFlag("output") || parser.HasExplicitValue("output");
  std::string output_path;
  if (output_requested) {
    const auto output_arg = parser.GetString("output");
    if (!output_arg.has_value() ||
        absl::StripAsciiWhitespace(*output_arg).empty() ||
        absl::StartsWith(*output_arg, "--")) {
      return absl::InvalidArgumentError(
          "--output requires a non-empty file path");
    }
    output_path = *output_arg;
  }
  const bool write = parser.HasFlag("write");
  const bool dry_run_flag = parser.HasFlag("dry-run");
  if (write && dry_run_flag) {
    return absl::InvalidArgumentError(
        "Pass either --write or --dry-run, not both");
  }
  if (write && !value_opt.has_value()) {
    return absl::InvalidArgumentError("--write requires --value");
  }

  const auto layout = rom->InspectLyraLayout();
  if (layout.presence == rom::LyraLayoutPresence::kInvalid &&
      layout.error.find("explicit source-only prototype admission") !=
          std::string::npos) {
    return absl::FailedPreconditionError(
        "Revision5 mosaic requires --allow-lyra-layout-writes (or "
        "--experimental-page-tile16)");
  }

  const bool is_lyra_native =
      layout.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(layout);
  const auto ow_version = zelda3::OverworldVersionHelper::GetVersion(*rom);
  const bool is_zscustom_v3 =
      !is_lyra_native && ow_version == zelda3::OverworldVersion::kZSCustomV3;

  if (!is_lyra_native && !is_zscustom_v3) {
    return absl::FailedPreconditionError(
        "Native Lyra special-overworld descriptor or ZSCustomOverworld v3 "
        "required for mosaic access");
  }

  // Native builds route $02:AAD4 through Lyra_ReadMosaic ($46:C70C):
  //   - Maps $00-$9F branch to legacy Pool_MosaicTable ($28:8200, PC 0x140200),
  //     which SealNativeOverworldTerrain mirrors from directory entry id=3.
  //   - Tail maps $A0-$BF read directory entry id=3 directly ($46:8240 + map).
  //     PC 0x1402A0-0x1402BF belongs to Pool_AnimatedTable and is never read or
  //     written as mosaic on native builds.
  // Non-Lyra ZSCustomOverworld v3 ROMs read OverworldCustomMosaicArray
  // (0x140200, maps $00-$9F) gated by OverworldCustomMosaicEnabled (0x140142).
  constexpr size_t kZsMosaicPoolPc = zelda3::OverworldCustomMosaicArray;
  constexpr size_t kZsMosaicEnabledPc = zelda3::OverworldCustomMosaicEnabled;
  constexpr uint32_t kZsMosaicPoolCount = 0xA0;

  const rom::LyraLayoutEntry* mosaic = nullptr;
  size_t table_pc = kZsMosaicPoolPc;
  size_t at = 0;
  size_t pool_at = kZsMosaicPoolPc + map_id;
  bool pool_has_slot = map_id < kZsMosaicPoolCount;
  const char* storage_mode = is_lyra_native ? "lyra_native" : "zscustom_v3";

  if (is_lyra_native) {
    for (const auto& e : layout.entries) {
      if (e.id == 3) {
        mosaic = &e;
        break;
      }
    }
    if (mosaic == nullptr || mosaic->count < map_id + 1 ||
        mosaic->stride != 1) {
      return absl::FailedPreconditionError(
          "Lyra directory entry id=3 (mosaic) missing or too small");
    }
    table_pc = mosaic->pc_address;
    at = mosaic->pc_address + map_id;
    if (at >= rom->size() || (pool_has_slot && pool_at >= rom->size())) {
      return absl::OutOfRangeError("mosaic byte is outside the ROM");
    }
  } else {
    if (map_id >= kZsMosaicPoolCount) {
      return absl::InvalidArgumentError(
          "ZSCustomOverworld v3 mosaic maps must be $00-$9F");
    }
    at = pool_at;
    if (at >= rom->size() || kZsMosaicEnabledPc >= rom->size()) {
      return absl::OutOfRangeError("mosaic byte is outside the ROM");
    }
  }

  const uint8_t before = rom->data()[at];
  const std::optional<uint8_t> pool_before =
      pool_has_slot ? std::optional<uint8_t>(rom->data()[pool_at])
                    : std::nullopt;
  const std::optional<uint8_t> enabled_before =
      is_zscustom_v3 ? std::optional<uint8_t>(rom->data()[kZsMosaicEnabledPc])
                     : std::nullopt;

  // Guard project ROM writes inside an Oracle checkout unless explicitly
  // allowed, matching overworld-set-area-properties / overworld-set-tiles.
  if (write) {
    const auto active_path = !output_path.empty()
                                 ? std::filesystem::path(output_path)
                                 : invocation_context.active_rom_path.value_or(
                                       std::filesystem::path(rom->filename()));
    if (!parser.HasFlag("allow-project-rom") &&
        IsOracleProjectRomPath(active_path)) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "Refusing --write to %s: it is inside an Oracle of Secrets checkout "
          "(Oracle_main.asm next to its Roms/ folder). Copy the ROM and write "
          "the copy, or pass --allow-project-rom deliberately.",
          active_path.string()));
    }
  }

  // Fail before BeginObject so an error leaves the caller's JSON balanced.
  std::optional<uint8_t> after;
  std::optional<uint8_t> pool_after;
  std::optional<uint8_t> enabled_after;
  bool verified_reload = false;
  bool backup_required = false;
  const char* status_text = value_opt.has_value() ? "dry-run" : "inspect";

  if (write) {
    if (is_lyra_native && layout.revision == 5 &&
        !rom->experimental_page_tile16()) {
      return absl::FailedPreconditionError(
          "Revision5 mosaic writes require --allow-lyra-layout-writes (or "
          "--experimental-page-tile16)");
    }
    if (!output_path.empty()) {
      if (std::filesystem::exists(output_path)) {
        return absl::InvalidArgumentError(
            "--output must be a new file path (refusing overwrite)");
      }
    } else if (rom->filename().empty()) {
      return absl::InvalidArgumentError(
          "--write without --output requires a file-backed ROM");
    }

    const uint8_t target_value = static_cast<uint8_t>(*value_opt);
    const auto baseline = rom->vector();
    const std::vector<rom::NativeOverworldPropertyEdit> lyra_edits = {
        {3, static_cast<uint16_t>(map_id), {target_value}}};
    std::vector<uint8_t> sealed;
    if (is_lyra_native) {
      // Pass admission through: free SealNativeOverworldTerrain does not read
      // Rom::experimental_page_tile16_ on its own.
      ASSIGN_OR_RETURN(sealed,
                       rom::SealNativeOverworldTerrain(
                           baseline, baseline, lyra_edits, /*sprites=*/{},
                           /*baseline_metadata=*/nullptr,
                           /*publish_metadata=*/nullptr, /*palettes=*/nullptr,
                           /*endpoints=*/nullptr, /*page_tile16=*/nullptr,
                           /*allow_experimental_page_tile16=*/true));
      if (sealed.size() != baseline.size()) {
        return absl::InternalError("sealed image changed size");
      }
      if (pool_has_slot && pool_at >= sealed.size()) {
        return absl::OutOfRangeError("ZS mosaic pool byte is outside the ROM");
      }
      // Ownership proof: only the mosaic byte(s) and descriptor CRC block may
      // differ from the input.
      constexpr size_t kDescriptorPc = 0x147000;
      constexpr size_t kDescriptorSize = 1024;
      for (size_t pc = 0; pc < baseline.size(); ++pc) {
        if (baseline[pc] == sealed[pc]) {
          continue;
        }
        const bool owned =
            pc == at || (pool_has_slot && pc == pool_at) ||
            (pc >= kDescriptorPc && pc < kDescriptorPc + kDescriptorSize);
        if (!owned) {
          return absl::InternalError(absl::StrFormat(
              "mosaic seal changed an unowned byte at PC 0x%06X", pc));
        }
      }
      Rom sealed_check;
      RETURN_IF_ERROR(sealed_check.LoadFromData(sealed));
      if (layout.revision == 5 && rom->experimental_page_tile16()) {
        sealed_check.EnableExperimentalPageTile16();
      }
      const auto sealed_layout = sealed_check.InspectLyraLayout();
      if (sealed_layout.presence != rom::LyraLayoutPresence::kValid) {
        return absl::InternalError(
            "sealed image fails descriptor inspection: " + sealed_layout.error);
      }
      for (uint16_t id : sealed_layout.stale_crc_entry_ids) {
        if (std::find(layout.stale_crc_entry_ids.begin(),
                      layout.stale_crc_entry_ids.end(),
                      id) == layout.stale_crc_entry_ids.end()) {
          return absl::InternalError(
              absl::StrFormat("sealed image left entry %d CRC stale", id));
        }
      }
      if (sealed_layout.descriptor_crc_stale) {
        return absl::InternalError(
            "sealed image left the descriptor CRC stale");
      }
    } else {
      sealed = baseline;
      sealed[at] = target_value;
      if (sealed[kZsMosaicEnabledPc] == 0x00) {
        sealed[kZsMosaicEnabledPc] = 0x01;
      }
      for (size_t pc = 0; pc < baseline.size(); ++pc) {
        if (baseline[pc] == sealed[pc]) {
          continue;
        }
        if (pc != at && pc != kZsMosaicEnabledPc) {
          return absl::InternalError(absl::StrFormat(
              "mosaic write changed an unowned byte at PC 0x%06X", pc));
        }
      }
    }

    auto verify_disk_readback = [&](const std::string& path) -> absl::Status {
      std::error_code size_ec;
      const auto expected_file_size = static_cast<std::uintmax_t>(
          rom->copier_header().size() + sealed.size());
      const auto actual_file_size = std::filesystem::file_size(path, size_ec);
      if (size_ec || actual_file_size != expected_file_size) {
        return absl::DataLossError(absl::StrFormat(
            "Saved ROM file size mismatch: got %llu bytes, expected %llu",
            static_cast<unsigned long long>(actual_file_size),
            static_cast<unsigned long long>(expected_file_size)));
      }
      Rom reopened;
      RETURN_IF_ERROR(reopened.LoadFromFile(path));
      if (is_lyra_native && layout.revision == 5 &&
          rom->experimental_page_tile16()) {
        reopened.EnableExperimentalPageTile16();
      }
      if (reopened.copier_header() != rom->copier_header()) {
        return absl::DataLossError(
            "Saved ROM file copier header differs from source ROM");
      }
      if (reopened.vector() != sealed) {
        return absl::DataLossError(
            "Saved ROM file differs from the verified mosaic image");
      }
      if (reopened.data()[at] != target_value) {
        return absl::DataLossError(absl::StrFormat(
            "Mosaic cold readback mismatch at 0x%06X: got 0x%02X, expected "
            "0x%02X",
            at, reopened.data()[at], target_value));
      }
      if (pool_has_slot && reopened.data()[pool_at] != target_value) {
        return absl::DataLossError(absl::StrFormat(
            "ZS pool mosaic cold readback mismatch at 0x%06X: got 0x%02X, "
            "expected 0x%02X",
            pool_at, reopened.data()[pool_at], target_value));
      }
      if (is_zscustom_v3 && reopened.data()[kZsMosaicEnabledPc] == 0x00) {
        return absl::DataLossError(
            "ZSCustomOverworld v3 mosaic enable flag read back as disabled");
      }
      if (is_lyra_native) {
        const auto check_layout = reopened.InspectLyraLayout();
        if (check_layout.presence != rom::LyraLayoutPresence::kValid ||
            check_layout.descriptor_crc_stale) {
          return absl::DataLossError(
              "Cold readback failed Lyra descriptor verification");
        }
      }
      return absl::OkStatus();
    };

    if (!output_path.empty()) {
      auto discard = absl::MakeCleanup([&] {
        std::error_code ec;
        std::filesystem::remove(output_path, ec);
      });
      {
        std::ofstream out(output_path, std::ios::binary);
        if (!out) {
          return absl::InternalError("failed to open --output for write");
        }
        if (rom->has_copier_header()) {
          const auto& header = rom->copier_header();
          out.write(reinterpret_cast<const char*>(header.data()),
                    static_cast<std::streamsize>(header.size()));
        }
        out.write(reinterpret_cast<const char*>(sealed.data()),
                  static_cast<std::streamsize>(sealed.size()));
        if (!out) {
          return absl::InternalError("failed to write --output");
        }
      }
      RETURN_IF_ERROR(verify_disk_readback(output_path));
      std::move(discard).Cancel();
    } else {
      backup_required = true;
      ScopedRomTransaction transaction(*rom);
      if (is_lyra_native) {
        RETURN_IF_ERROR(
            rom->CommitNativeTerrainImage(baseline, baseline, lyra_edits));
      } else {
        for (size_t pc = 0; pc < sealed.size(); ++pc) {
          if (rom->data()[pc] != sealed[pc]) {
            RETURN_IF_ERROR(rom->WriteByte(static_cast<int>(pc), sealed[pc]));
          }
        }
      }
      Rom::SaveSettings save_settings;
      save_settings.filename = rom->filename();
      save_settings.require_backup = true;
      RETURN_IF_ERROR(rom->SaveToFile(save_settings));
      transaction.Commit();
      RETURN_IF_ERROR(verify_disk_readback(rom->filename()));
    }

    verified_reload = true;
    after = sealed[at];
    if (pool_has_slot) {
      pool_after = sealed[pool_at];
    }
    if (is_zscustom_v3) {
      enabled_after = sealed[kZsMosaicEnabledPc];
    }
    status_text = "written";
  }

  const uint8_t display_byte = after.value_or(before);
  formatter.BeginObject("Overworld Mosaic Write");
  formatter.AddHexField("map", map_id, 2);
  if (value_opt.has_value()) {
    formatter.AddHexField("value", *value_opt, 2);
  }
  formatter.AddHexField("before", before, 2);
  formatter.AddField("storage_mode", storage_mode);
  formatter.AddHexField("table_pc", table_pc, 6);
  formatter.AddHexField("entry_pc", at, 6);
  formatter.AddHexField("game_reads_pc", pool_has_slot ? pool_at : at, 6);
  formatter.AddField("pool_slot", pool_has_slot);
  if (pool_has_slot) {
    formatter.AddHexField("pool_pc", kZsMosaicPoolPc, 6);
    formatter.AddHexField("pool_before", *pool_before, 2);
  }
  if (enabled_before.has_value()) {
    formatter.AddHexField("mosaic_enabled_before", *enabled_before, 2);
  }
  formatter.BeginObject("directions");
  formatter.AddField("up", (display_byte & 0x08) != 0);
  formatter.AddField("down", (display_byte & 0x04) != 0);
  formatter.AddField("left", (display_byte & 0x02) != 0);
  formatter.AddField("right", (display_byte & 0x01) != 0);
  formatter.EndObject();
  formatter.AddField("write", write);
  if (!output_path.empty()) {
    formatter.AddField("output", output_path);
  } else if (write) {
    formatter.AddField("output", rom->filename());
  }
  if (after.has_value()) {
    formatter.AddHexField("after", *after, 2);
  }
  if (pool_after.has_value()) {
    formatter.AddHexField("pool_after", *pool_after, 2);
  }
  if (enabled_after.has_value()) {
    formatter.AddHexField("mosaic_enabled_after", *enabled_after, 2);
  }
  if (verified_reload) {
    formatter.AddField("verified_reload", true);
  }
  if (backup_required) {
    formatter.AddField("backup_required", true);
  }
  formatter.AddField("status", status_text);
  formatter.EndObject();
  return absl::OkStatus();
}

namespace {

std::string HexRow(const uint8_t* row, size_t n) {
  std::string out;
  for (size_t i = 0; i < n; ++i) {
    absl::StrAppendFormat(&out, "%s%02X", i == 0 ? "" : " ", row[i]);
  }
  return out;
}

}  // namespace

absl::Status OverworldSetGfxSlotCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr) {
    return absl::InvalidArgumentError("ROM is required");
  }
  uint32_t map_id = 0;
  uint32_t sheet = 0;
  int slot = -1;
  if (!ParseHexString(parser.GetString("map").value(), &map_id)) {
    return absl::InvalidArgumentError("Invalid --map hex value");
  }
  if (!ParseHexString(parser.GetString("sheet").value(), &sheet)) {
    return absl::InvalidArgumentError("Invalid --sheet hex value");
  }
  const std::string slot_text = parser.GetString("slot").value();
  if (!absl::SimpleAtoi(slot_text, &slot) || slot < 0 || slot > 7) {
    return absl::InvalidArgumentError("--slot must be a decimal 0-7");
  }
  if (map_id > 0xBF) {
    return absl::InvalidArgumentError("map must be $00-$BF");
  }
  if (sheet > 0xFF) {
    return absl::InvalidArgumentError(
        "sheet must be $00-$FF ($FF = inherit world default)");
  }
  const std::string output_path = parser.GetString("output").value();
  const bool write = parser.HasFlag("write");
  const auto layout = rom->InspectLyraLayout();
  if (layout.presence != rom::LyraLayoutPresence::kValid ||
      !rom::IsNativeSpecialOverworldLayout(layout)) {
    if (layout.error.find("explicit source-only prototype admission") !=
        std::string::npos) {
      return absl::FailedPreconditionError(
          "Revision5 graphics slot requires --allow-lyra-layout-writes (or "
          "--experimental-page-tile16)");
    }
    return absl::FailedPreconditionError(
        "Native special-overworld descriptor required for graphics slot "
        "writes");
  }
  constexpr uint16_t kGfxTableId = 6;
  constexpr size_t kGfxStride = 8;
  const rom::LyraLayoutEntry* gfx = nullptr;
  for (const auto& e : layout.entries) {
    if (e.id == kGfxTableId) {
      gfx = &e;
      break;
    }
  }
  if (gfx == nullptr || gfx->count < map_id + 1 || gfx->stride != kGfxStride) {
    return absl::FailedPreconditionError(
        "Directory entry id=6 (graphics) missing, too small or not stride 8");
  }
  // Maps $00-$9F: the game reads the legacy ZS pool table
  // (Pool_..._GfxTable, PC 0x140480, 8 bytes per map). Tail maps $A0-$BF
  // read directory entry id=6 only.
  constexpr size_t kZsGfxPoolPc = 0x140480;
  constexpr uint32_t kZsGfxPoolCount = 0xA0;
  const bool pool_has_slot = map_id < kZsGfxPoolCount;
  const size_t row_at = gfx->pc_address + map_id * kGfxStride;
  const size_t at = row_at + slot;
  const size_t pool_row_at = kZsGfxPoolPc + map_id * kGfxStride;
  const size_t pool_at = pool_row_at + slot;
  if (row_at + kGfxStride > rom->size() ||
      (pool_has_slot && pool_row_at + kGfxStride > rom->size())) {
    return absl::OutOfRangeError("graphics row is outside the ROM");
  }
  if (write) {
    if (!rom->experimental_page_tile16()) {
      return absl::FailedPreconditionError(
          "Revision5 graphics slot writes require --allow-lyra-layout-writes "
          "(or --experimental-page-tile16)");
    }
    if (std::filesystem::exists(output_path)) {
      return absl::InvalidArgumentError(
          "--output must be a new file path (refusing overwrite)");
    }
  }
  const auto baseline = rom->vector();
  std::vector<uint8_t> row(baseline.begin() + row_at,
                           baseline.begin() + row_at + kGfxStride);
  row[slot] = static_cast<uint8_t>(sheet);
  std::vector<rom::NativeOverworldPropertyEdit> edits = {
      {kGfxTableId, static_cast<uint16_t>(map_id), row}};
  ASSIGN_OR_RETURN(auto sealed,
                   rom::SealNativeOverworldTerrain(
                       baseline, baseline, edits, /*sprites=*/{},
                       /*baseline_metadata=*/nullptr,
                       /*publish_metadata=*/nullptr, /*palettes=*/nullptr,
                       /*endpoints=*/nullptr, /*page_tile16=*/nullptr,
                       /*allow_experimental_page_tile16=*/true));
  if (sealed.size() != baseline.size()) {
    return absl::InternalError("sealed image changed size");
  }
  if (pool_has_slot) {
    // The sealer mirrors the whole directory row into the pool. Keep the
    // other seven pool bytes as they were: the two tables may differ on
    // purpose, and this command owns one slot only.
    std::copy_n(baseline.begin() + pool_row_at, kGfxStride,
                sealed.begin() + pool_row_at);
    sealed[pool_at] = static_cast<uint8_t>(sheet);
  }
  // Ownership proof: only the slot byte(s) and the descriptor block (entry 6
  // CRC + descriptor CRC) may differ from the input.
  constexpr size_t kDescriptorPc = 0x147000;
  constexpr size_t kDescriptorSize = 1024;
  std::vector<size_t> changed;
  for (size_t pc = 0; pc < baseline.size(); ++pc) {
    if (baseline[pc] == sealed[pc]) {
      continue;
    }
    const bool owned =
        pc == at || (pool_has_slot && pc == pool_at) ||
        (pc >= kDescriptorPc && pc < kDescriptorPc + kDescriptorSize);
    if (!owned) {
      return absl::InternalError(absl::StrFormat(
          "graphics slot seal changed an unowned byte at PC 0x%06X", pc));
    }
    changed.push_back(pc);
  }
  const auto sealed_layout =
      rom::InspectLyraLayout(sealed.data(), sealed.size());
  if (sealed_layout.presence != rom::LyraLayoutPresence::kValid) {
    return absl::InternalError("sealed image fails descriptor inspection: " +
                               sealed_layout.error);
  }
  for (uint16_t id : sealed_layout.stale_crc_entry_ids) {
    if (std::find(layout.stale_crc_entry_ids.begin(),
                  layout.stale_crc_entry_ids.end(),
                  id) == layout.stale_crc_entry_ids.end()) {
      return absl::InternalError(
          absl::StrFormat("sealed image left entry %d CRC stale", id));
    }
  }
  if (sealed_layout.descriptor_crc_stale) {
    return absl::InternalError("sealed image left the descriptor CRC stale");
  }
  const char* status_text = "dry-run";
  if (write) {
    std::ofstream out(output_path, std::ios::binary);
    if (!out) {
      return absl::InternalError("failed to open --output for write");
    }
    out.write(reinterpret_cast<const char*>(sealed.data()),
              static_cast<std::streamsize>(sealed.size()));
    if (!out) {
      return absl::InternalError("failed to write --output");
    }
    status_text = "written";
  }
  formatter.BeginObject("Overworld Gfx Slot Write");
  formatter.AddHexField("map", map_id, 2);
  formatter.AddField("slot", slot);
  formatter.AddHexField("sheet", sheet, 2);
  formatter.AddHexField("table_pc", gfx->pc_address, 6);
  formatter.AddHexField("entry_pc", at, 6);
  formatter.AddHexField("before", baseline[at], 2);
  formatter.AddHexField("after", sealed[at], 2);
  formatter.AddField("row_before",
                     HexRow(baseline.data() + row_at, kGfxStride));
  formatter.AddField("row_after", HexRow(sealed.data() + row_at, kGfxStride));
  formatter.AddHexField("game_reads_pc", pool_has_slot ? pool_at : at, 6);
  formatter.AddField("pool_slot", pool_has_slot);
  if (pool_has_slot) {
    formatter.AddHexField("pool_pc", kZsGfxPoolPc, 6);
    formatter.AddHexField("pool_entry_pc", pool_at, 6);
    formatter.AddHexField("pool_before", baseline[pool_at], 2);
    formatter.AddHexField("pool_after", sealed[pool_at], 2);
    formatter.AddField("pool_row_before",
                       HexRow(baseline.data() + pool_row_at, kGfxStride));
    formatter.AddField("pool_row_after",
                       HexRow(sealed.data() + pool_row_at, kGfxStride));
  }
  formatter.AddField("changed_byte_count", static_cast<int>(changed.size()));
  formatter.BeginArray("changed_bytes");
  for (size_t pc : changed) {
    formatter.AddArrayItem(absl::StrFormat("0x%06X", pc));
  }
  formatter.EndArray();
  formatter.AddField("write", write);
  formatter.AddField("output", output_path);
  formatter.AddField("status", status_text);
  formatter.EndObject();
  return absl::OkStatus();
}

namespace {

absl::Status ValidateWriteDryRunFlags(const resources::ArgumentParser& parser,
                                      bool* write_out,
                                      std::string* output_path_out) {
  const bool write = parser.HasFlag("write");
  const bool dry_run = parser.HasFlag("dry-run");
  if (write && dry_run) {
    return absl::InvalidArgumentError("Cannot combine --write and --dry-run");
  }
  const std::string output_path = parser.GetString("output").value_or("");
  if (write) {
    if (output_path.empty()) {
      return absl::InvalidArgumentError("--write requires --output <new-rom>");
    }
    if (std::filesystem::exists(output_path)) {
      return absl::InvalidArgumentError(
          "--output must be a new file path (refusing overwrite)");
    }
  }
  *write_out = write;
  *output_path_out = output_path;
  return absl::OkStatus();
}

absl::Status WriteSealedRomFile(const std::string& output_path,
                                const std::vector<uint8_t>& image) {
  std::ofstream out(output_path, std::ios::binary);
  if (!out) {
    return absl::InternalError("failed to open --output for write");
  }
  out.write(reinterpret_cast<const char*>(image.data()),
            static_cast<std::streamsize>(image.size()));
  if (!out) {
    return absl::InternalError("failed to write --output");
  }
  return absl::OkStatus();
}

const char* OverworldVersionLabel(zelda3::OverworldVersion version) {
  switch (version) {
    case zelda3::OverworldVersion::kZSCustomV3:
      return "zscustom_v3";
    case zelda3::OverworldVersion::kZSCustomV2:
      return "zscustom_v2";
    case zelda3::OverworldVersion::kZSCustomV1:
      return "zscustom_v1";
    case zelda3::OverworldVersion::kVanilla:
      return "vanilla";
  }
  return "vanilla";
}

}  // namespace

absl::Status OverworldSetAreaPaletteCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr) {
    return absl::InvalidArgumentError("ROM is required");
  }
  uint32_t map_id = 0;
  if (!ParseHexString(parser.GetString("map").value(), &map_id)) {
    return absl::InvalidArgumentError("Invalid --map hex value");
  }

  std::optional<uint32_t> palette_opt;
  if (const auto raw = parser.GetString("palette"); raw.has_value()) {
    uint32_t val = 0;
    if (!ParseHexString(*raw, &val)) {
      return absl::InvalidArgumentError("Invalid --palette hex value");
    }
    palette_opt = val;
  }

  std::optional<uint32_t> main_opt;
  if (const auto raw = parser.GetString("main"); raw.has_value()) {
    uint32_t val = 0;
    if (!ParseHexString(*raw, &val)) {
      return absl::InvalidArgumentError("Invalid --main hex value");
    }
    main_opt = val;
  }

  bool write = false;
  std::string output_path;
  RETURN_IF_ERROR(ValidateWriteDryRunFlags(parser, &write, &output_path));

  using gfx::palette_group_internal::OverworldPaletteKind;
  using gfx::palette_group_internal::OverworldPaletteLayout;
  ASSIGN_OR_RETURN(
      const auto pal_layout,
      OverworldPaletteLayout::FromOverrides(
          core::RomSettings::Get().address_overrides(), rom->size()));

  constexpr uint32_t kLegacyPaletteGroupPc = 0x75504;
  if (palette_opt.has_value()) {
    const int max_pal_set = pal_layout.MaxPaletteSetSelector();
    if (*palette_opt > static_cast<uint32_t>(max_pal_set)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--palette 0x%02X exceeds max palette set 0x%02X",
                          *palette_opt, max_pal_set));
    }
    RETURN_IF_ERROR(
        pal_layout
            .ResolvePaletteSetAddress(static_cast<int>(*palette_opt),
                                      kLegacyPaletteGroupPc, rom->size())
            .status());
  }

  if (main_opt.has_value()) {
    const int main_count = pal_layout.RecordCount(OverworldPaletteKind::kMain);
    if (*main_opt != 0xFF && *main_opt >= static_cast<uint32_t>(main_count)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--main 0x%02X exceeds main palette count 0x%02X (or 0xFF inherit)",
          *main_opt, main_count));
    }
  }

  const auto layout = rom->InspectLyraLayout();
  if (layout.presence == rom::LyraLayoutPresence::kInvalid) {
    if (layout.error.find("explicit source-only prototype admission") !=
        std::string::npos) {
      return absl::FailedPreconditionError(
          "Revision5 area palette writes require --allow-lyra-layout-writes "
          "(or --experimental-page-tile16)");
    }
    return absl::FailedPreconditionError(
        "Invalid native special-overworld descriptor: " + layout.error);
  }

  const bool is_lyra_native =
      layout.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(layout);

  const auto baseline = rom->vector();
  std::vector<uint8_t> sealed = baseline;
  std::string storage_mode;
  std::vector<size_t> owned_pcs;

  std::optional<size_t> pal_table_pc;
  std::optional<size_t> pal_entry_pc;
  std::optional<size_t> pal_legacy_pc;
  std::optional<size_t> main_table_pc;
  std::optional<size_t> main_entry_pc;
  std::optional<size_t> main_legacy_pc;

  constexpr size_t kDescriptorPc = 0x147000;
  constexpr size_t kDescriptorSize = 1024;
  constexpr uint32_t kZsOverworldMapCount = 0xA0;

  if (is_lyra_native) {
    storage_mode = "lyra_native";
    if (map_id >= layout.capacity) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--map 0x%02X exceeds native map capacity 0x%02X",
                          map_id, layout.capacity));
    }
    if (write && layout.revision == 5 && !rom->experimental_page_tile16()) {
      return absl::FailedPreconditionError(
          "Revision5 area palette writes require --allow-lyra-layout-writes "
          "(or --experimental-page-tile16)");
    }

    auto find_entry = [&](uint16_t id) -> const rom::LyraLayoutEntry* {
      for (const auto& e : layout.entries) {
        if (e.id == id) {
          return &e;
        }
      }
      return nullptr;
    };

    std::vector<rom::NativeOverworldPropertyEdit> edits;
    if (palette_opt.has_value()) {
      constexpr uint16_t kAreaPaletteTableId = 31;
      const auto* entry = find_entry(kAreaPaletteTableId);
      if (entry == nullptr || entry->count < map_id + 1 || entry->stride != 1) {
        return absl::FailedPreconditionError(
            "Directory entry id=31 (area_palette) missing or too small");
      }
      pal_table_pc = entry->pc_address;
      pal_entry_pc = entry->pc_address + map_id;
      if (*pal_entry_pc >= baseline.size()) {
        return absl::OutOfRangeError("area_palette byte is outside the ROM");
      }
      owned_pcs.push_back(*pal_entry_pc);
      if (map_id < kZsOverworldMapCount) {
        pal_legacy_pc =
            static_cast<size_t>(zelda3::kOverworldPalettesScreenToSetNew) +
            map_id;
        if (*pal_legacy_pc >= baseline.size()) {
          return absl::OutOfRangeError(
              "legacy area_palette byte is outside the ROM");
        }
        owned_pcs.push_back(*pal_legacy_pc);
      }
      edits.push_back({kAreaPaletteTableId,
                       static_cast<uint16_t>(map_id),
                       {static_cast<uint8_t>(*palette_opt)}});
    }

    if (main_opt.has_value()) {
      constexpr uint16_t kMainPaletteTableId = 2;
      const auto* entry = find_entry(kMainPaletteTableId);
      if (entry == nullptr || entry->count < map_id + 1 || entry->stride != 1) {
        return absl::FailedPreconditionError(
            "Directory entry id=2 (main_palette) missing or too small");
      }
      main_table_pc = entry->pc_address;
      main_entry_pc = entry->pc_address + map_id;
      if (*main_entry_pc >= baseline.size()) {
        return absl::OutOfRangeError("main_palette byte is outside the ROM");
      }
      owned_pcs.push_back(*main_entry_pc);
      if (map_id < kZsOverworldMapCount) {
        main_legacy_pc =
            static_cast<size_t>(zelda3::OverworldCustomMainPaletteArray) +
            map_id;
        if (*main_legacy_pc >= baseline.size()) {
          return absl::OutOfRangeError(
              "legacy main_palette byte is outside the ROM");
        }
        owned_pcs.push_back(*main_legacy_pc);
      }
      edits.push_back({kMainPaletteTableId,
                       static_cast<uint16_t>(map_id),
                       {static_cast<uint8_t>(*main_opt)}});
    }

    ASSIGN_OR_RETURN(
        sealed, rom::SealNativeOverworldTerrain(
                    baseline, baseline, edits, /*sprites=*/{},
                    /*baseline_metadata=*/nullptr, /*publish_metadata=*/nullptr,
                    /*palettes=*/nullptr, /*endpoints=*/nullptr,
                    /*page_tile16=*/nullptr,
                    /*allow_experimental_page_tile16=*/layout.revision == 5));
    if (sealed.size() != baseline.size()) {
      return absl::InternalError("sealed image changed size");
    }
    const auto sealed_layout =
        rom::InspectLyraLayout(sealed.data(), sealed.size());
    if (sealed_layout.presence != rom::LyraLayoutPresence::kValid) {
      return absl::InternalError("sealed image fails descriptor inspection: " +
                                 sealed_layout.error);
    }
    for (uint16_t id : sealed_layout.stale_crc_entry_ids) {
      if (std::find(layout.stale_crc_entry_ids.begin(),
                    layout.stale_crc_entry_ids.end(),
                    id) == layout.stale_crc_entry_ids.end()) {
        return absl::InternalError(
            absl::StrFormat("sealed image left entry %d CRC stale", id));
      }
    }
    if (sealed_layout.descriptor_crc_stale) {
      return absl::InternalError("sealed image left the descriptor CRC stale");
    }
  } else {
    const auto version = zelda3::OverworldVersionHelper::GetVersion(*rom);
    storage_mode = OverworldVersionLabel(version);
    const bool use_zscustom_palette_table =
        zelda3::OverworldVersionHelper::SupportsCustomBGColors(version);
    const uint32_t max_maps = use_zscustom_palette_table ? 0xA0 : 0x80;
    if (map_id >= max_maps) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--map 0x%02X exceeds %s map range (0x00..0x%02X)",
                          map_id, storage_mode, max_maps - 1));
    }
    if (palette_opt.has_value()) {
      const size_t table_pc =
          use_zscustom_palette_table
              ? static_cast<size_t>(zelda3::kOverworldPalettesScreenToSetNew)
              : static_cast<size_t>(zelda3::kOverworldMapPaletteIds);
      const size_t entry_pc = table_pc + map_id;
      if (entry_pc >= sealed.size()) {
        return absl::OutOfRangeError("area_palette byte is outside the ROM");
      }
      pal_table_pc = table_pc;
      pal_entry_pc = entry_pc;
      owned_pcs.push_back(entry_pc);
      sealed[entry_pc] = static_cast<uint8_t>(*palette_opt);
    }
    if (main_opt.has_value()) {
      if (!use_zscustom_palette_table ||
          static_cast<size_t>(zelda3::OverworldCustomMainPaletteEnabled) >=
              sealed.size() ||
          sealed[zelda3::OverworldCustomMainPaletteEnabled] == 0x00) {
        return absl::FailedPreconditionError(
            "--main requires ZSCustomOverworld v2/v3 with custom main "
            "palettes enabled");
      }
      const size_t table_pc =
          static_cast<size_t>(zelda3::OverworldCustomMainPaletteArray);
      const size_t entry_pc = table_pc + map_id;
      if (entry_pc >= sealed.size()) {
        return absl::OutOfRangeError("main_palette byte is outside the ROM");
      }
      main_table_pc = table_pc;
      main_entry_pc = entry_pc;
      owned_pcs.push_back(entry_pc);
      sealed[entry_pc] = static_cast<uint8_t>(*main_opt);
    }
  }

  std::vector<size_t> changed;
  for (size_t pc = 0; pc < baseline.size(); ++pc) {
    if (baseline[pc] == sealed[pc]) {
      continue;
    }
    const bool in_owned =
        std::find(owned_pcs.begin(), owned_pcs.end(), pc) != owned_pcs.end();
    const bool in_descriptor = is_lyra_native && pc >= kDescriptorPc &&
                               pc < kDescriptorPc + kDescriptorSize;
    if (!in_owned && !in_descriptor) {
      return absl::InternalError(absl::StrFormat(
          "area palette write changed an unowned byte at PC 0x%06X", pc));
    }
    changed.push_back(pc);
  }

  const char* status_text = "dry-run";
  if (write) {
    RETURN_IF_ERROR(WriteSealedRomFile(output_path, sealed));
    status_text = "written";
  }

  formatter.BeginObject("Overworld Area Palette Write");
  formatter.AddHexField("map", map_id, 2);
  formatter.AddField("storage_mode", storage_mode);
  formatter.AddHexField("max_palette_set", pal_layout.MaxPaletteSetSelector(),
                        2);
  if (palette_opt.has_value()) {
    formatter.AddHexField("palette", *palette_opt, 2);
    formatter.AddHexField("table_pc", *pal_table_pc, 6);
    formatter.AddHexField("entry_pc", *pal_entry_pc, 6);
    formatter.AddHexField("before", baseline[*pal_entry_pc], 2);
    formatter.AddHexField("after", sealed[*pal_entry_pc], 2);
    formatter.AddField("legacy_mirror", pal_legacy_pc.has_value());
    if (pal_legacy_pc.has_value()) {
      formatter.AddHexField("legacy_pc", *pal_legacy_pc, 6);
      formatter.AddHexField("legacy_before", baseline[*pal_legacy_pc], 2);
      formatter.AddHexField("legacy_after", sealed[*pal_legacy_pc], 2);
    }
  }
  if (main_opt.has_value()) {
    formatter.AddHexField("main", *main_opt, 2);
    formatter.AddHexField("main_table_pc", *main_table_pc, 6);
    formatter.AddHexField("main_entry_pc", *main_entry_pc, 6);
    formatter.AddHexField("main_before", baseline[*main_entry_pc], 2);
    formatter.AddHexField("main_after", sealed[*main_entry_pc], 2);
    if (main_legacy_pc.has_value()) {
      formatter.AddHexField("main_legacy_pc", *main_legacy_pc, 6);
      formatter.AddHexField("main_legacy_before", baseline[*main_legacy_pc], 2);
      formatter.AddHexField("main_legacy_after", sealed[*main_legacy_pc], 2);
    }
  }
  formatter.AddField("changed_byte_count", static_cast<int>(changed.size()));
  formatter.BeginArray("changed_bytes");
  for (size_t pc : changed) {
    formatter.AddArrayItem(absl::StrFormat("0x%06X", pc));
  }
  formatter.EndArray();
  formatter.AddField("write", write);
  formatter.AddField("output", output_path);
  formatter.AddField("status", status_text);
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status OverworldSetPaletteGroupCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr) {
    return absl::InvalidArgumentError("ROM is required");
  }
  uint32_t group_id = 0;
  if (!ParseHexString(parser.GetString("group").value(), &group_id)) {
    return absl::InvalidArgumentError("Invalid --group hex value");
  }

  auto parse_opt_byte = [&](const std::string& flag,
                            std::optional<uint32_t>* out) -> absl::Status {
    if (const auto raw = parser.GetString(flag); raw.has_value()) {
      uint32_t val = 0;
      if (!ParseHexString(*raw, &val) || val > 0xFF) {
        return absl::InvalidArgumentError("Invalid --" + flag + " hex value");
      }
      *out = val;
    }
    return absl::OkStatus();
  };

  std::optional<uint32_t> aux1_opt;
  std::optional<uint32_t> aux2_opt;
  std::optional<uint32_t> anim_opt;
  RETURN_IF_ERROR(parse_opt_byte("aux1", &aux1_opt));
  RETURN_IF_ERROR(parse_opt_byte("aux2", &aux2_opt));
  RETURN_IF_ERROR(parse_opt_byte("anim", &anim_opt));

  bool write = false;
  std::string output_path;
  RETURN_IF_ERROR(ValidateWriteDryRunFlags(parser, &write, &output_path));

  using gfx::palette_group_internal::OverworldPaletteKind;
  using gfx::palette_group_internal::OverworldPaletteLayout;
  ASSIGN_OR_RETURN(
      const auto pal_layout,
      OverworldPaletteLayout::FromOverrides(
          core::RomSettings::Get().address_overrides(), rom->size()));

  const int max_group = pal_layout.MaxPaletteSetSelector();
  if (group_id > static_cast<uint32_t>(max_group)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--group 0x%02X exceeds max palette group 0x%02X",
                        group_id, max_group));
  }

  const int aux_count =
      pal_layout.RecordCount(OverworldPaletteKind::kAuxiliary);
  const int anim_count =
      pal_layout.RecordCount(OverworldPaletteKind::kAnimated);
  if (aux1_opt.has_value() && *aux1_opt != 0xFF &&
      *aux1_opt >= static_cast<uint32_t>(aux_count)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--aux1 0x%02X exceeds aux palette count 0x%02X (or 0xFF inherit)",
        *aux1_opt, aux_count));
  }
  if (aux2_opt.has_value() && *aux2_opt != 0xFF &&
      *aux2_opt >= static_cast<uint32_t>(aux_count)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--aux2 0x%02X exceeds aux palette count 0x%02X (or 0xFF inherit)",
        *aux2_opt, aux_count));
  }
  if (anim_opt.has_value() && *anim_opt != 0xFF &&
      *anim_opt >= static_cast<uint32_t>(anim_count)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--anim 0x%02X exceeds animated palette count 0x%02X (or 0xFF inherit)",
        *anim_opt, anim_count));
  }

  constexpr uint32_t kLegacyPaletteGroupPc = 0x75504;
  ASSIGN_OR_RETURN(
      const uint32_t row_pc,
      pal_layout.ResolvePaletteSetAddress(static_cast<int>(group_id),
                                          kLegacyPaletteGroupPc, rom->size()));

  const auto layout = rom->InspectLyraLayout();
  if (layout.presence == rom::LyraLayoutPresence::kInvalid) {
    if (layout.error.find("explicit source-only prototype admission") !=
        std::string::npos) {
      return absl::FailedPreconditionError(
          "Revision5 palette group writes require --allow-lyra-layout-writes "
          "(or --experimental-page-tile16)");
    }
    return absl::FailedPreconditionError(
        "Invalid native special-overworld descriptor: " + layout.error);
  }

  const bool is_lyra_native =
      layout.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(layout);

  const auto baseline = rom->vector();
  std::array<uint8_t, 4> row_before = {baseline[row_pc], baseline[row_pc + 1],
                                       baseline[row_pc + 2],
                                       baseline[row_pc + 3]};
  std::array<uint8_t, 4> row_after = row_before;
  if (aux1_opt.has_value()) {
    row_after[0] = static_cast<uint8_t>(*aux1_opt);
  }
  if (aux2_opt.has_value()) {
    row_after[1] = static_cast<uint8_t>(*aux2_opt);
  }
  if (anim_opt.has_value()) {
    row_after[2] = static_cast<uint8_t>(*anim_opt);
  }

  std::vector<uint8_t> sealed = baseline;
  std::string storage_mode;
  if (is_lyra_native) {
    storage_mode = "lyra_native";
    if (write && layout.revision == 5 && !rom->experimental_page_tile16()) {
      return absl::FailedPreconditionError(
          "Revision5 palette group writes require --allow-lyra-layout-writes "
          "(or --experimental-page-tile16)");
    }
    rom::NativeOverworldPaletteEdits pal_edits;
    pal_edits.layout = pal_layout;
    pal_edits.selectors.push_back(
        {static_cast<uint16_t>(group_id), row_before, row_after});
    ASSIGN_OR_RETURN(
        sealed, rom::SealNativeOverworldTerrain(
                    baseline, baseline, /*properties=*/{}, /*sprites=*/{},
                    /*baseline_metadata=*/nullptr, /*publish_metadata=*/nullptr,
                    &pal_edits, /*endpoints=*/nullptr, /*page_tile16=*/nullptr,
                    /*allow_experimental_page_tile16=*/layout.revision == 5));
    if (sealed.size() != baseline.size()) {
      return absl::InternalError("sealed image changed size");
    }
    const auto sealed_layout =
        rom::InspectLyraLayout(sealed.data(), sealed.size());
    if (sealed_layout.presence != rom::LyraLayoutPresence::kValid) {
      return absl::InternalError("sealed image fails descriptor inspection: " +
                                 sealed_layout.error);
    }
  } else {
    storage_mode =
        OverworldVersionLabel(zelda3::OverworldVersionHelper::GetVersion(*rom));
    for (size_t i = 0; i < 3; ++i) {
      sealed[row_pc + i] = row_after[i];
    }
  }

  std::vector<size_t> changed;
  for (size_t pc = 0; pc < baseline.size(); ++pc) {
    if (baseline[pc] == sealed[pc]) {
      continue;
    }
    const bool in_row = pc >= row_pc && pc < row_pc + 3;
    if (!in_row) {
      return absl::InternalError(absl::StrFormat(
          "palette group write changed an unowned byte at PC 0x%06X", pc));
    }
    changed.push_back(pc);
  }

  const char* status_text = "dry-run";
  if (write) {
    RETURN_IF_ERROR(WriteSealedRomFile(output_path, sealed));
    status_text = "written";
  }

  formatter.BeginObject("Overworld Palette Group Write");
  formatter.AddHexField("group", group_id, 2);
  formatter.AddField("storage_mode", storage_mode);
  formatter.AddField(
      "extended_group",
      group_id >= static_cast<uint32_t>(
                      OverworldPaletteLayout::kLegacyPaletteSetCount));
  formatter.AddHexField("max_group", max_group, 2);
  formatter.AddHexField("aux_palette_count", aux_count, 2);
  formatter.AddHexField("anim_palette_count", anim_count, 2);
  formatter.AddHexField("row_pc", row_pc, 6);
  formatter.AddHexField("aux1_before", row_before[0], 2);
  formatter.AddHexField("aux1_after", row_after[0], 2);
  formatter.AddHexField("aux2_before", row_before[1], 2);
  formatter.AddHexField("aux2_after", row_after[1], 2);
  formatter.AddHexField("anim_before", row_before[2], 2);
  formatter.AddHexField("anim_after", row_after[2], 2);
  formatter.AddHexField("reserved", row_before[3], 2);
  formatter.AddField("row_before", HexRow(row_before.data(), 4));
  formatter.AddField("row_after", HexRow(row_after.data(), 4));
  formatter.AddField("changed_byte_count", static_cast<int>(changed.size()));
  formatter.BeginArray("changed_bytes");
  for (size_t pc : changed) {
    formatter.AddArrayItem(absl::StrFormat("0x%06X", pc));
  }
  formatter.EndArray();
  formatter.AddField("write", write);
  formatter.AddField("output", output_path);
  formatter.AddField("status", status_text);
  formatter.EndObject();
  return absl::OkStatus();
}

namespace {

absl::StatusOr<uint16_t> ParseRgbToBgr555(const std::string& flag,
                                          const std::string& raw) {
  std::string hex = raw;
  if (!hex.empty() && hex[0] == '#') {
    hex = hex.substr(1);
  }
  if (hex.size() >= 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
    hex = hex.substr(2);
  }
  uint32_t rgb = 0;
  if (hex.size() != 6 || !ParseHexString(hex, &rgb) || rgb > 0xFFFFFF) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--%s must be a 6-digit RRGGBB hex color (got '%s')", flag, raw));
  }
  snes_color color;
  color.red = static_cast<uint16_t>((rgb >> 16) & 0xFF);
  color.green = static_cast<uint16_t>((rgb >> 8) & 0xFF);
  color.blue = static_cast<uint16_t>(rgb & 0xFF);
  return gfx::ConvertRgbToSnes(color);
}

std::string Bgr555Hex(uint16_t value) {
  const auto rgb = gfx::ConvertSnesToRgb(value);
  return absl::StrFormat("#%02X%02X%02X", rgb.red, rgb.green, rgb.blue);
}

}  // namespace

absl::Status OverworldSetPaletteColorCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  using gfx::palette_group_internal::OverworldPaletteKind;
  using gfx::palette_group_internal::OverworldPaletteLayout;

  const std::string family = parser.GetString("family").value();
  OverworldPaletteKind kind;
  rom::NativeOverworldPaletteKind native_kind;
  const char* group_name = nullptr;
  if (family == "main") {
    kind = OverworldPaletteKind::kMain;
    native_kind = rom::NativeOverworldPaletteKind::kMain;
    group_name = "ow_main";
  } else if (family == "aux") {
    kind = OverworldPaletteKind::kAuxiliary;
    native_kind = rom::NativeOverworldPaletteKind::kAuxiliary;
    group_name = "ow_aux";
  } else if (family == "anim") {
    kind = OverworldPaletteKind::kAnimated;
    native_kind = rom::NativeOverworldPaletteKind::kAnimated;
    group_name = "ow_animated";
  } else {
    return absl::InvalidArgumentError(
        "--family must be one of main, aux, anim");
  }

  uint32_t palette_id = 0;
  if (!ParseHexString(parser.GetString("palette").value(), &palette_id) ||
      palette_id > 0xFF) {
    return absl::InvalidArgumentError("Invalid --palette hex value");
  }
  std::optional<uint32_t> copy_from;
  if (const auto raw = parser.GetString("copy-from"); raw.has_value()) {
    uint32_t val = 0;
    if (!ParseHexString(*raw, &val) || val > 0xFF) {
      return absl::InvalidArgumentError("Invalid --copy-from hex value");
    }
    copy_from = val;
  }

  bool write = false;
  std::string output_path;
  RETURN_IF_ERROR(ValidateWriteDryRunFlags(parser, &write, &output_path));

  // Stale-input guard for every mode (--colors, --copy-from, --index): the
  // loaded ROM image must still be the one the caller previewed.
  auto image_sha256 = [](const std::vector<uint8_t>& image) {
    return core::ComputeSourceArtifactSha256(std::string_view(
        reinterpret_cast<const char*>(image.data()), image.size()));
  };
  const std::string input_sha256 = image_sha256(rom->vector());
  if (const auto expect = parser.GetString("expect-sha256");
      expect.has_value()) {
    if (absl::AsciiStrToLower(absl::StripAsciiWhitespace(*expect)) !=
        input_sha256) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "--expect-sha256 %s does not match the input ROM (%s); re-run the "
          "dry run against the current ROM",
          *expect, input_sha256));
    }
  }

  ASSIGN_OR_RETURN(
      const auto pal_layout,
      OverworldPaletteLayout::FromOverrides(
          core::RomSettings::Get().address_overrides(), rom->size()));
  const int record_count = pal_layout.RecordCount(kind);
  if (palette_id >= static_cast<uint32_t>(record_count)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--palette 0x%02X exceeds %s palette count 0x%02X",
                        palette_id, family, record_count));
  }
  ASSIGN_OR_RETURN(
      const auto target,
      pal_layout.Resolve(kind, static_cast<int>(palette_id), rom->size()));
  const int color_count = target.color_count();

  const auto baseline = rom->vector();
  auto read_color = [&](uint32_t pc) -> uint16_t {
    return static_cast<uint16_t>(baseline[pc] | (baseline[pc + 1] << 8));
  };
  std::vector<uint16_t> before(color_count);
  for (int i = 0; i < color_count; ++i) {
    ASSIGN_OR_RETURN(const uint32_t pc, target.ColorAddress(i));
    before[i] = read_color(pc);
  }
  std::vector<uint16_t> after = before;

  if (copy_from.has_value()) {
    if (*copy_from >= static_cast<uint32_t>(record_count)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--copy-from 0x%02X exceeds %s palette count 0x%02X",
                          *copy_from, family, record_count));
    }
    ASSIGN_OR_RETURN(
        const auto source,
        pal_layout.Resolve(kind, static_cast<int>(*copy_from), rom->size()));
    if (source.color_count() != color_count) {
      return absl::InternalError("--copy-from record has a different size");
    }
    for (int i = 0; i < color_count; ++i) {
      ASSIGN_OR_RETURN(const uint32_t pc, source.ColorAddress(i));
      after[i] = read_color(pc);
    }
  }

  std::vector<std::pair<int, uint16_t>> sets;
  if (const auto raw = parser.GetString("colors"); raw.has_value()) {
    for (absl::string_view item :
         absl::StrSplit(*raw, ',', absl::SkipWhitespace())) {
      const std::vector<std::string> kv =
          absl::StrSplit(absl::StripAsciiWhitespace(item), '=');
      int index = -1;
      if (kv.size() != 2 || !absl::SimpleAtoi(kv[0], &index)) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "--colors entries must be <index>=RRGGBB (got '%s')", item));
      }
      ASSIGN_OR_RETURN(const uint16_t value, ParseRgbToBgr555("colors", kv[1]));
      sets.emplace_back(index, value);
    }
  } else if (const auto raw_index = parser.GetString("index");
             raw_index.has_value()) {
    int index = -1;
    if (!absl::SimpleAtoi(*raw_index, &index)) {
      return absl::InvalidArgumentError("Invalid --index (decimal expected)");
    }
    ASSIGN_OR_RETURN(const uint16_t value,
                     ParseRgbToBgr555("color", *parser.GetString("color")));
    if (const auto expect = parser.GetString("expect-color");
        expect.has_value()) {
      ASSIGN_OR_RETURN(const uint16_t expected,
                       ParseRgbToBgr555("expect-color", *expect));
      if (index >= 0 && index < color_count && before[index] != expected) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "--expect-color %s does not match color %d (%s)",
            Bgr555Hex(expected), index, Bgr555Hex(before[index])));
      }
    }
    sets.emplace_back(index, value);
  }
  std::set<int> seen;
  for (const auto& [index, value] : sets) {
    if (index < 0 || index >= color_count) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Color index %d out of range [0, %d)", index, color_count));
    }
    if (!seen.insert(index).second) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Color index %d given twice", index));
    }
    after[index] = value;
  }

  // Palette-set rows that select this record (aux: either slot; anim: slot 2).
  // Main records are chosen per area (main_palette), not by palette-set rows,
  // so this scan does not apply to them; the result says so explicitly rather
  // than reporting an empty (seemingly unused) list.
  constexpr uint32_t kLegacyPaletteGroupPc = 0x75504;
  std::vector<int> selecting_rows;
  const bool consumers_computed = kind != OverworldPaletteKind::kMain;
  if (consumers_computed) {
    for (int row = 0; row < pal_layout.PaletteSetCount(); ++row) {
      const auto row_pc = pal_layout.ResolvePaletteSetAddress(
          row, kLegacyPaletteGroupPc, rom->size());
      if (!row_pc.ok()) {
        continue;
      }
      const bool selects = kind == OverworldPaletteKind::kAuxiliary
                               ? (baseline[*row_pc] == palette_id ||
                                  baseline[*row_pc + 1] == palette_id)
                               : baseline[*row_pc + 2] == palette_id;
      if (selects) {
        selecting_rows.push_back(row);
      }
    }
  }

  const auto layout = rom->InspectLyraLayout();
  if (layout.presence == rom::LyraLayoutPresence::kInvalid) {
    if (layout.error.find("explicit source-only prototype admission") !=
        std::string::npos) {
      return absl::FailedPreconditionError(
          "Revision5 palette color writes require --allow-lyra-layout-writes "
          "(or --experimental-page-tile16)");
    }
    return absl::FailedPreconditionError(
        "Invalid native special-overworld descriptor: " + layout.error);
  }
  const bool is_lyra_native =
      layout.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(layout);

  std::vector<uint8_t> sealed = baseline;
  std::string storage_mode;
  if (is_lyra_native) {
    storage_mode = "lyra_native";
    if (write && layout.revision == 5 && !rom->experimental_page_tile16()) {
      return absl::FailedPreconditionError(
          "Revision5 palette color writes require --allow-lyra-layout-writes "
          "(or --experimental-page-tile16)");
    }
    rom::NativeOverworldPaletteEdits pal_edits;
    pal_edits.layout = pal_layout;
    for (int i = 0; i < color_count; ++i) {
      if (after[i] != before[i]) {
        pal_edits.colors.push_back(
            {native_kind, static_cast<uint16_t>(palette_id),
             static_cast<uint16_t>(i), before[i], after[i]});
      }
    }
    if (!pal_edits.colors.empty()) {
      ASSIGN_OR_RETURN(
          sealed,
          rom::SealNativeOverworldTerrain(
              baseline, baseline, /*properties=*/{}, /*sprites=*/{},
              /*baseline_metadata=*/nullptr, /*publish_metadata=*/nullptr,
              &pal_edits, /*endpoints=*/nullptr, /*page_tile16=*/nullptr,
              /*allow_experimental_page_tile16=*/layout.revision == 5));
      if (sealed.size() != baseline.size()) {
        return absl::InternalError("sealed image changed size");
      }
      const auto sealed_layout =
          rom::InspectLyraLayout(sealed.data(), sealed.size());
      if (sealed_layout.presence != rom::LyraLayoutPresence::kValid) {
        return absl::InternalError(
            "sealed image fails descriptor inspection: " + sealed_layout.error);
      }
    }
  } else {
    storage_mode =
        OverworldVersionLabel(zelda3::OverworldVersionHelper::GetVersion(*rom));
    for (int i = 0; i < color_count; ++i) {
      ASSIGN_OR_RETURN(const uint32_t pc,
                       gfx::palette_group_internal::ResolvePaletteColorAddress(
                           pal_layout, group_name, static_cast<int>(palette_id),
                           i, rom->size()));
      sealed[pc] = static_cast<uint8_t>(after[i] & 0xFF);
      sealed[pc + 1] = static_cast<uint8_t>(after[i] >> 8);
    }
  }

  const uint32_t record_pc = target.pc_address();
  const uint32_t record_end =
      record_pc + static_cast<uint32_t>(color_count * 2);
  std::vector<size_t> changed;
  for (size_t pc = 0; pc < baseline.size(); ++pc) {
    if (baseline[pc] == sealed[pc]) {
      continue;
    }
    if (pc < record_pc || pc >= record_end) {
      return absl::InternalError(absl::StrFormat(
          "palette color write changed an unowned byte at PC 0x%06X", pc));
    }
    changed.push_back(pc);
  }

  const std::string output_sha256 = image_sha256(sealed);
  const char* status_text = "dry-run";
  std::vector<uint16_t> readback;
  if (write) {
    RETURN_IF_ERROR(WriteSealedRomFile(output_path, sealed));
    // Cold readback: the file on disk must be exactly the sealed image and
    // the record must hold the requested colors. A bad file is removed.
    auto discard = absl::MakeCleanup([&] {
      std::error_code ec;
      std::filesystem::remove(output_path, ec);
    });
    std::ifstream in(output_path, std::ios::binary);
    if (!in) {
      return absl::DataLossError("failed to reopen --output for readback");
    }
    const std::vector<uint8_t> on_disk((std::istreambuf_iterator<char>(in)),
                                       std::istreambuf_iterator<char>());
    if (on_disk.size() != sealed.size() ||
        image_sha256(on_disk) != output_sha256) {
      return absl::DataLossError(
          "--output readback differs from the sealed image; file removed");
    }
    for (int i = 0; i < color_count; ++i) {
      ASSIGN_OR_RETURN(const uint32_t pc, target.ColorAddress(i));
      readback.push_back(
          static_cast<uint16_t>(on_disk[pc] | (on_disk[pc + 1] << 8)));
    }
    if (readback != after) {
      return absl::DataLossError(
          "--output palette record readback differs from the requested "
          "colors; file removed");
    }
    std::move(discard).Cancel();
    status_text = "written";
  }

  formatter.BeginObject("Overworld Palette Color Write");
  formatter.AddField("family", family);
  formatter.AddHexField("palette", palette_id, 2);
  formatter.AddField("storage_mode", storage_mode);
  formatter.AddHexField("record_count", record_count, 2);
  formatter.AddHexField("record_pc", record_pc, 6);
  formatter.AddField("color_count", color_count);
  if (copy_from.has_value()) {
    formatter.AddHexField("copy_from", *copy_from, 2);
  }
  if (consumers_computed) {
    formatter.AddField("consumer_scan", "palette_set_rows");
    formatter.BeginArray("selecting_palette_sets");
    for (int row : selecting_rows) {
      formatter.AddArrayItem(absl::StrFormat("0x%02X", row));
    }
    formatter.EndArray();
  } else {
    // No selecting_palette_sets key: an empty list would read as "unused".
    formatter.AddField("consumer_scan", "not_computed");
    formatter.AddField(
        "consumer_scan_note",
        "main records are selected per area (main_palette), not by "
        "palette-set rows; check area main_palette before writing");
  }
  formatter.BeginArray("colors_before");
  for (uint16_t c : before) {
    formatter.AddArrayItem(Bgr555Hex(c));
  }
  formatter.EndArray();
  formatter.BeginArray("colors_after");
  for (uint16_t c : after) {
    formatter.AddArrayItem(Bgr555Hex(c));
  }
  formatter.EndArray();
  formatter.BeginArray("changed_colors");
  for (int i = 0; i < color_count; ++i) {
    if (after[i] != before[i]) {
      formatter.AddArrayItem(absl::StrFormat(
          "%d: %s -> %s", i, Bgr555Hex(before[i]), Bgr555Hex(after[i])));
    }
  }
  formatter.EndArray();
  formatter.AddField("changed_byte_count", static_cast<int>(changed.size()));
  formatter.AddField("input_sha256", input_sha256);
  formatter.AddField("output_sha256", output_sha256);
  if (write) {
    formatter.BeginArray("readback_colors");
    for (uint16_t c : readback) {
      formatter.AddArrayItem(Bgr555Hex(c));
    }
    formatter.EndArray();
    formatter.AddField("readback_ok", true);
  }
  formatter.AddField("write", write);
  formatter.AddField("output", output_path);
  formatter.AddField("status", status_text);
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status OverworldSetAreaPropertiesCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status OverworldSetAreaPropertiesCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  const bool has_screen = parser.GetString("screen").has_value();
  const bool has_map = parser.GetString("map").has_value();
  const int map_count = TileCommandMapCount(rom);
  ASSIGN_OR_RETURN(
      const int screen_id,
      ParseMapIdArg(parser, has_screen ? "screen" : "map", map_count));
  if (has_screen && has_map) {
    ASSIGN_OR_RETURN(const int other, ParseMapIdArg(parser, "map", map_count));
    if (other != screen_id) {
      return absl::InvalidArgumentError(
          "--screen and --map name different screens; pass one");
    }
  }

  auto parse_opt_hex = [&](const std::string& flag, uint32_t max_value,
                           std::optional<uint32_t>* out) -> absl::Status {
    if (const auto raw = parser.GetString(flag); raw.has_value()) {
      uint32_t val = 0;
      if (!ParseHexString(*raw, &val) || val > max_value) {
        return absl::InvalidArgumentError(
            absl::StrFormat("--%s must be a hex value in 0x0..0x%X (got '%s')",
                            flag, max_value, *raw));
      }
      *out = val;
    }
    return absl::OkStatus();
  };

  std::optional<uint32_t> area_palette_opt;
  std::optional<uint32_t> main_palette_opt;
  std::optional<uint32_t> area_graphics_opt;
  std::optional<uint32_t> animated_gfx_opt;
  std::optional<uint32_t> subscreen_overlay_opt;
  std::optional<uint32_t> area_specific_bg_color_opt;
  std::optional<uint32_t> sprite_graphics_opt;
  std::optional<uint32_t> sprite_palette_opt;

  RETURN_IF_ERROR(parse_opt_hex("area-palette", 0xFF, &area_palette_opt));
  RETURN_IF_ERROR(parse_opt_hex("main-palette", 0xFF, &main_palette_opt));
  RETURN_IF_ERROR(parse_opt_hex("area-graphics", 0xFF, &area_graphics_opt));
  RETURN_IF_ERROR(parse_opt_hex("animated-gfx", 0xFF, &animated_gfx_opt));
  RETURN_IF_ERROR(
      parse_opt_hex("subscreen-overlay", 0xFFFF, &subscreen_overlay_opt));
  RETURN_IF_ERROR(parse_opt_hex("area-specific-bg-color", 0x7FFF,
                                &area_specific_bg_color_opt));
  RETURN_IF_ERROR(parse_opt_hex("sprite-graphics", 0xFF, &sprite_graphics_opt));
  RETURN_IF_ERROR(parse_opt_hex("sprite-palette", 0xFF, &sprite_palette_opt));

  // Optional --phase <0|1|2|all> scopes --sprite-graphics / --sprite-palette.
  std::vector<int> sprite_phases;
  if (const auto phase_raw = parser.GetString("phase"); phase_raw.has_value()) {
    if (!sprite_graphics_opt.has_value() && !sprite_palette_opt.has_value()) {
      return absl::InvalidArgumentError(
          "--phase requires --sprite-graphics or --sprite-palette");
    }
    const std::string lower = absl::AsciiStrToLower(*phase_raw);
    if (lower == "all") {
      sprite_phases = {0, 1, 2};
    } else if (lower == "0" || lower == "1" || lower == "2") {
      sprite_phases = {lower[0] - '0'};
    } else {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--phase must be 0, 1, 2, or all (got '%s')", *phase_raw));
    }
  } else if (sprite_graphics_opt.has_value() ||
             sprite_palette_opt.has_value()) {
    sprite_phases = {0, 1, 2};
  }

  const bool do_write = parser.HasFlag("write");
  const bool dry_run_flag = parser.HasFlag("dry-run");
  const bool sync_children = parser.HasFlag("sync-children");
  if (do_write && dry_run_flag) {
    return absl::InvalidArgumentError(
        "Pass either --write or --dry-run, not both");
  }
  const std::string output_path = parser.GetString("output").value_or("");

  // Validate palette bounds against vanilla or project-extended counts.
  using gfx::palette_group_internal::OverworldPaletteKind;
  using gfx::palette_group_internal::OverworldPaletteLayout;
  ASSIGN_OR_RETURN(
      const auto pal_layout,
      OverworldPaletteLayout::FromOverrides(
          core::RomSettings::Get().address_overrides(), rom->size()));

  constexpr uint32_t kLegacyPaletteGroupPc = 0x75504;
  if (area_palette_opt.has_value()) {
    const int max_pal_set = pal_layout.MaxPaletteSetSelector();
    if (*area_palette_opt > static_cast<uint32_t>(max_pal_set)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--area-palette 0x%02X exceeds max palette set 0x%02X",
          *area_palette_opt, max_pal_set));
    }
    RETURN_IF_ERROR(
        pal_layout
            .ResolvePaletteSetAddress(static_cast<int>(*area_palette_opt),
                                      kLegacyPaletteGroupPc, rom->size())
            .status());
  }
  if (main_palette_opt.has_value()) {
    const int main_count = pal_layout.RecordCount(OverworldPaletteKind::kMain);
    if (*main_palette_opt != 0xFF &&
        *main_palette_opt >= static_cast<uint32_t>(main_count)) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--main-palette 0x%02X exceeds main palette count 0x%02X "
          "(or 0xFF inherit)",
          *main_palette_opt, main_count));
    }
  }

  // Same guard as overworld-set-tiles / overworld-add-sprite: never write a
  // ROM inside an Oracle of Secrets checkout unless --allow-project-rom.
  const auto active_path = !output_path.empty()
                               ? std::filesystem::path(output_path)
                               : invocation_context.active_rom_path.value_or(
                                     std::filesystem::path(rom->filename()));
  if (do_write && !parser.HasFlag("allow-project-rom") &&
      IsOracleProjectRomPath(active_path)) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Refusing --write to %s: it is inside an Oracle of Secrets checkout "
        "(Oracle_main.asm next to its Roms/ folder). Copy the ROM and write "
        "the copy, or pass --allow-project-rom deliberately.",
        active_path.string()));
  }

  const auto lyra_layout = rom->InspectLyraLayout();
  if (lyra_layout.presence == rom::LyraLayoutPresence::kInvalid) {
    if (lyra_layout.error.find("explicit source-only prototype admission") !=
        std::string::npos) {
      return absl::FailedPreconditionError(
          "Revision5 area property writes require --allow-lyra-layout-writes "
          "(or --experimental-page-tile16)");
    }
    return absl::FailedPreconditionError(
        "Invalid native special-overworld descriptor: " + lyra_layout.error);
  }
  const bool is_lyra_native =
      lyra_layout.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(lyra_layout);
  if (do_write && is_lyra_native && lyra_layout.revision == 5 &&
      !rom->experimental_page_tile16()) {
    return absl::FailedPreconditionError(
        "Revision5 area property writes require --allow-lyra-layout-writes "
        "(or --experimental-page-tile16)");
  }

  // Run dry-run previews through the real serializer on an independent copy so
  // the caller's ROM is never mutated during preview.
  std::optional<Rom> preview_rom;
  Rom* target_rom = rom;
  if (!do_write) {
    preview_rom.emplace(*rom);
    target_rom = &*preview_rom;
  }

  zelda3::Overworld overworld(target_rom);
  RETURN_IF_ERROR(overworld.Load(target_rom));
  RETURN_IF_ERROR(overworld.resolved_layout().CheckOperation(
      zelda3::OverworldLayoutDomain::kMapProperties,
      do_write ? zelda3::OverworldLayoutOperation::kMutateModel
               : zelda3::OverworldLayoutOperation::kInspect,
      screen_id, 0));

  const auto* screen_map = overworld.overworld_map(screen_id);
  if (screen_map == nullptr) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Map 0x%02X is out of range", screen_id));
  }
  const int target_map_id = screen_map->uses_native_screen_appearance()
                                ? screen_id
                                : screen_map->parent();
  auto* target_map = overworld.mutable_overworld_map(target_map_id);
  if (target_map == nullptr) {
    return absl::NotFoundError(
        absl::StrFormat("Parent map 0x%02X is unavailable", target_map_id));
  }

  std::string storage_mode;
  if (is_lyra_native) {
    storage_mode = "lyra_native";
  } else {
    const auto version =
        zelda3::OverworldVersionHelper::GetVersion(*target_rom);
    storage_mode = OverworldVersionLabel(version);
    const auto custom_flag_enabled = [&](int addr) -> bool {
      auto b = target_rom->ReadByte(addr);
      return b.ok() && *b != 0x00;
    };
    if (main_palette_opt.has_value() &&
        (!zelda3::OverworldVersionHelper::SupportsCustomBGColors(version) ||
         !custom_flag_enabled(zelda3::OverworldCustomMainPaletteEnabled))) {
      return absl::FailedPreconditionError(
          "--main-palette requires ZSCustomOverworld v2/v3 with custom main "
          "palettes enabled");
    }
    if (area_specific_bg_color_opt.has_value() &&
        (!zelda3::OverworldVersionHelper::SupportsCustomBGColors(version) ||
         !custom_flag_enabled(zelda3::OverworldCustomAreaSpecificBGEnabled))) {
      return absl::FailedPreconditionError(
          "--area-specific-bg-color requires ZSCustomOverworld v2/v3 with "
          "area-specific BG colors enabled");
    }
    if (subscreen_overlay_opt.has_value() &&
        (!zelda3::OverworldVersionHelper::SupportsAreaEnum(version) ||
         !custom_flag_enabled(
             zelda3::OverworldCustomSubscreenOverlayEnabled))) {
      return absl::FailedPreconditionError(
          "--subscreen-overlay requires ZSCustomOverworld v3 with custom "
          "subscreen overlays enabled");
    }
    if (animated_gfx_opt.has_value() &&
        (!zelda3::OverworldVersionHelper::SupportsAnimatedGFX(version) ||
         !custom_flag_enabled(zelda3::OverworldCustomAnimatedGFXEnabled))) {
      return absl::FailedPreconditionError(
          "--animated-gfx requires ZSCustomOverworld v3 with custom animated "
          "GFX enabled");
    }
  }

  const uint8_t before_area_palette = target_map->area_palette();
  const uint8_t before_main_palette = target_map->main_palette();
  const uint8_t before_area_graphics = target_map->area_graphics();
  const uint8_t before_animated_gfx = target_map->animated_gfx();
  const uint16_t before_subscreen_overlay = target_map->subscreen_overlay();
  const uint16_t before_area_specific_bg_color =
      target_map->area_specific_bg_color();
  const std::array<uint8_t, 3> before_sprite_graphics = {
      target_map->sprite_graphics(0), target_map->sprite_graphics(1),
      target_map->sprite_graphics(2)};
  const std::array<uint8_t, 3> before_sprite_palette = {
      target_map->sprite_palette(0), target_map->sprite_palette(1),
      target_map->sprite_palette(2)};

  // Revision 5 Special World pages have independent records for all three phases.
  const bool shared_sprite_phase =
      target_map_id >= 0x40 &&
      !(is_lyra_native &&
        (target_map_id >= 0xA0 ||
         (target_map_id >= 0x80 && lyra_layout.revision == 5)));
  if (shared_sprite_phase &&
      (sprite_graphics_opt.has_value() || sprite_palette_opt.has_value())) {
    if (const auto phase_raw = parser.GetString("phase");
        phase_raw.has_value() && absl::AsciiStrToLower(*phase_raw) != "all" &&
        *phase_raw != "0") {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Map 0x%02X (DW/Special) only stores sprite phase 0; pass --phase 0 "
          "or --phase all",
          target_map_id));
    }
    sprite_phases = {0};
  }
  if (is_lyra_native && target_map_id < 0x80 &&
      (sprite_palette_opt.has_value() ||
       (sprite_graphics_opt.has_value() &&
        (target_map_id >= 0x40 || lyra_layout.revision != 5)))) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Map 0x%02X: native LW/DW selectors support only revision 5 "
        "Light World --sprite-graphics",
        target_map_id));
  }

  auto apply_properties = [&](zelda3::OverworldMap* map, bool is_child) {
    if (area_palette_opt.has_value()) {
      const auto val = static_cast<uint8_t>(*area_palette_opt);
      map->set_area_palette(val);
      if (is_child) {
        map->SyncAreaInfoBaselineForSave(1, val);
      }
    }
    if (main_palette_opt.has_value()) {
      map->set_main_palette(static_cast<uint8_t>(*main_palette_opt));
    }
    if (area_graphics_opt.has_value()) {
      const auto val = static_cast<uint8_t>(*area_graphics_opt);
      map->set_area_graphics(val);
      if (is_child) {
        map->SyncAreaInfoBaselineForSave(0, val);
      }
    }
    if (animated_gfx_opt.has_value()) {
      map->set_animated_gfx(static_cast<uint8_t>(*animated_gfx_opt));
    }
    if (subscreen_overlay_opt.has_value()) {
      map->set_subscreen_overlay(static_cast<uint16_t>(*subscreen_overlay_opt));
    }
    if (area_specific_bg_color_opt.has_value()) {
      map->set_area_specific_bg_color(
          static_cast<uint16_t>(*area_specific_bg_color_opt));
    }
    const std::vector<int> write_phases =
        shared_sprite_phase ? std::vector<int>{0, 1, 2} : sprite_phases;
    if (sprite_graphics_opt.has_value()) {
      const auto val = static_cast<uint8_t>(*sprite_graphics_opt);
      for (int p : write_phases) {
        map->set_sprite_graphics(p, val);
        if (is_child) {
          map->SyncAreaInfoBaselineForSave(2 + p, val);
        }
      }
    }
    if (sprite_palette_opt.has_value()) {
      const auto val = static_cast<uint8_t>(*sprite_palette_opt);
      for (int p : write_phases) {
        map->set_sprite_palette(p, val);
        if (is_child) {
          map->SyncAreaInfoBaselineForSave(5 + p, val);
        }
      }
    }
  };

  apply_properties(target_map, /*is_child=*/false);

  std::vector<int> synced_children;
  if (sync_children) {
    const int total_maps = overworld.materialized_map_count();
    for (int i = 0; i < total_maps; ++i) {
      if (i == target_map_id) {
        continue;
      }
      auto* child_map = overworld.mutable_overworld_map(i);
      if (child_map == nullptr || child_map->parent() != target_map_id ||
          child_map->uses_native_screen_appearance()) {
        continue;
      }
      apply_properties(child_map, /*is_child=*/true);
      if (area_palette_opt.has_value() || area_graphics_opt.has_value()) {
        overworld.SyncNativeChildAreaProfile(
            i,
            area_palette_opt.has_value()
                ? std::optional<uint8_t>(
                      static_cast<uint8_t>(*area_palette_opt))
                : std::nullopt,
            area_graphics_opt.has_value()
                ? std::optional<uint8_t>(
                      static_cast<uint8_t>(*area_graphics_opt))
                : std::nullopt);
      }
      synced_children.push_back(i);
    }
  }

  const auto before_rom = target_rom->vector();
  ScopedRomTransaction transaction(*target_rom);

  if (is_lyra_native) {
    const auto old_flags = core::FeatureFlags::get();
    auto restore_flags =
        absl::MakeCleanup([&] { core::FeatureFlags::get() = old_flags; });
    auto& flags = core::FeatureFlags::get();
    flags.overworld.kSaveOverworldMaps = false;
    flags.overworld.kSaveOverworldProperties = true;
    flags.overworld.kSaveOverworldSprites = false;
    flags.overworld.kSaveOverworldEntrances = false;
    flags.overworld.kSaveOverworldExits = false;
    flags.overworld.kSaveOverworldItems = false;
    flags.kSaveAllPalettes = false;
    flags.kSaveGfxGroups = false;
    RETURN_IF_ERROR(overworld.SaveNativeTerrain());
  } else {
    if (area_palette_opt.has_value() || area_graphics_opt.has_value() ||
        sprite_graphics_opt.has_value() || sprite_palette_opt.has_value()) {
      RETURN_IF_ERROR(overworld.SaveMapProperties());
    }
    if (main_palette_opt.has_value() || animated_gfx_opt.has_value() ||
        subscreen_overlay_opt.has_value() ||
        area_specific_bg_color_opt.has_value()) {
      RETURN_IF_ERROR(overworld.SaveCustomOverworldData());
    }
  }

  int changed_bytes = 0;
  const auto& after_rom = target_rom->vector();
  if (after_rom.size() != before_rom.size()) {
    return absl::DataLossError("Area property save resized the ROM");
  }
  for (size_t pc = 0; pc < after_rom.size(); ++pc) {
    if (after_rom[pc] != before_rom[pc]) {
      ++changed_bytes;
    }
  }

  auto verify_map_fields = [&](const zelda3::Overworld& check_ow,
                               const Rom& check_rom, int check_map_id,
                               bool check_raw_child,
                               const char* phase_label) -> absl::Status {
    const auto* check_map = check_ow.overworld_map(check_map_id);
    if (check_map == nullptr) {
      return absl::DataLossError(absl::StrFormat(
          "%s: map 0x%02X missing on reload", phase_label, check_map_id));
    }
    if (area_palette_opt.has_value()) {
      const auto expected = static_cast<uint8_t>(*area_palette_opt);
      if (check_map->area_palette() != expected) {
        return absl::DataLossError(absl::StrFormat(
            "%s: map 0x%02X area_palette readback 0x%02X != expected 0x%02X",
            phase_label, check_map_id, check_map->area_palette(), expected));
      }
      if (check_raw_child) {
        if (is_lyra_native) {
          const auto check_layout = check_rom.InspectLyraLayout();
          const auto rec =
              rom::LyraLayoutRecord(check_layout, check_rom.data(),
                                    check_rom.size(), 31, check_map_id);
          if (!rec || rec->size() != 1 || (*rec)[0] != expected) {
            return absl::DataLossError(absl::StrFormat(
                "%s: child 0x%02X raw Lyra area_palette readback != 0x%02X",
                phase_label, check_map_id, expected));
          }
        } else if (check_map->area_palette_for_save() != expected) {
          return absl::DataLossError(absl::StrFormat(
              "%s: child 0x%02X raw area_palette readback 0x%02X != 0x%02X",
              phase_label, check_map_id, check_map->area_palette_for_save(),
              expected));
        }
      }
    }
    if (main_palette_opt.has_value() &&
        check_map->main_palette() != static_cast<uint8_t>(*main_palette_opt)) {
      return absl::DataLossError(absl::StrFormat(
          "%s: map 0x%02X main_palette readback 0x%02X != expected 0x%02X",
          phase_label, check_map_id, check_map->main_palette(),
          *main_palette_opt));
    }
    if (area_graphics_opt.has_value()) {
      const auto expected = static_cast<uint8_t>(*area_graphics_opt);
      if (check_map->area_graphics() != expected) {
        return absl::DataLossError(absl::StrFormat(
            "%s: map 0x%02X area_graphics readback 0x%02X != expected 0x%02X",
            phase_label, check_map_id, check_map->area_graphics(), expected));
      }
      if (check_raw_child) {
        if (is_lyra_native) {
          const auto check_layout = check_rom.InspectLyraLayout();
          const uint16_t gfx_table = check_map_id >= 128 ? 27 : 26;
          const auto rec =
              rom::LyraLayoutRecord(check_layout, check_rom.data(),
                                    check_rom.size(), gfx_table, check_map_id);
          if (!rec || rec->size() != 1 || (*rec)[0] != expected) {
            return absl::DataLossError(absl::StrFormat(
                "%s: child 0x%02X raw Lyra area_graphics readback != 0x%02X",
                phase_label, check_map_id, expected));
          }
        } else if (check_map->area_graphics_for_save() != expected) {
          return absl::DataLossError(absl::StrFormat(
              "%s: child 0x%02X raw area_graphics readback 0x%02X != 0x%02X",
              phase_label, check_map_id, check_map->area_graphics_for_save(),
              expected));
        }
      }
    }
    if (animated_gfx_opt.has_value() &&
        check_map->animated_gfx() != static_cast<uint8_t>(*animated_gfx_opt)) {
      return absl::DataLossError(absl::StrFormat(
          "%s: map 0x%02X animated_gfx readback 0x%02X != expected 0x%02X",
          phase_label, check_map_id, check_map->animated_gfx(),
          *animated_gfx_opt));
    }
    if (subscreen_overlay_opt.has_value() &&
        check_map->subscreen_overlay() !=
            static_cast<uint16_t>(*subscreen_overlay_opt)) {
      return absl::DataLossError(absl::StrFormat(
          "%s: map 0x%02X subscreen_overlay readback 0x%04X != expected 0x%04X",
          phase_label, check_map_id, check_map->subscreen_overlay(),
          *subscreen_overlay_opt));
    }
    if (area_specific_bg_color_opt.has_value() &&
        check_map->area_specific_bg_color() !=
            static_cast<uint16_t>(*area_specific_bg_color_opt)) {
      return absl::DataLossError(absl::StrFormat(
          "%s: map 0x%02X area_specific_bg_color readback 0x%04X != expected "
          "0x%04X",
          phase_label, check_map_id, check_map->area_specific_bg_color(),
          *area_specific_bg_color_opt));
    }
    if (sprite_graphics_opt.has_value()) {
      const auto expected = static_cast<uint8_t>(*sprite_graphics_opt);
      for (int p : sprite_phases) {
        if (check_map->sprite_graphics(p) != expected) {
          return absl::DataLossError(absl::StrFormat(
              "%s: map 0x%02X sprite_graphics[%d] readback 0x%02X != expected "
              "0x%02X",
              phase_label, check_map_id, p, check_map->sprite_graphics(p),
              expected));
        }
      }
    }
    if (sprite_palette_opt.has_value()) {
      const auto expected = static_cast<uint8_t>(*sprite_palette_opt);
      for (int p : sprite_phases) {
        if (check_map->sprite_palette(p) != expected) {
          return absl::DataLossError(absl::StrFormat(
              "%s: map 0x%02X sprite_palette[%d] readback 0x%02X != expected "
              "0x%02X",
              phase_label, check_map_id, p, check_map->sprite_palette(p),
              expected));
        }
      }
    }
    return absl::OkStatus();
  };

  auto verify_loaded = [&](zelda3::Overworld& check_ow, const Rom& check_rom,
                           const char* phase_label) -> absl::Status {
    RETURN_IF_ERROR(verify_map_fields(check_ow, check_rom, target_map_id,
                                      /*check_raw_child=*/false, phase_label));
    for (int child_id : synced_children) {
      RETURN_IF_ERROR(verify_map_fields(check_ow, check_rom, child_id,
                                        /*check_raw_child=*/true, phase_label));
    }
    return absl::OkStatus();
  };

  // Verify in-memory reload before committing to disk.
  {
    zelda3::Overworld reloaded(target_rom);
    RETURN_IF_ERROR(reloaded.Load(target_rom));
    RETURN_IF_ERROR(verify_loaded(reloaded, *target_rom, "in-memory reload"));
  }

  std::string dest_path;
  if (do_write) {
    dest_path = output_path.empty() ? target_rom->filename() : output_path;
    Rom::SaveSettings save_settings;
    save_settings.filename = dest_path;
    save_settings.require_backup = true;
    RETURN_IF_ERROR(target_rom->SaveToFile(save_settings));
    transaction.Commit();

    // Cold reopen from disk and verify exact bytes + model readback.
    Rom reopened;
    RETURN_IF_ERROR(reopened.LoadFromFile(dest_path));
    if (is_lyra_native && lyra_layout.revision == 5 &&
        target_rom->experimental_page_tile16()) {
      reopened.EnableExperimentalPageTile16();
    }
    if (reopened.vector() != target_rom->vector()) {
      return absl::DataLossError(
          "Saved ROM file differs from the verified image");
    }
    zelda3::Overworld cold(&reopened);
    RETURN_IF_ERROR(cold.Load(&reopened));
    RETURN_IF_ERROR(verify_loaded(cold, reopened, "cold disk reload"));
  }

  formatter.BeginObject("Overworld Area Properties");
  formatter.AddHexField("screen_id", screen_id, 2);
  formatter.AddHexField("parent_map", target_map_id, 2);
  formatter.AddField("storage_mode", storage_mode);
  formatter.AddField("sync_children", sync_children);
  if (sync_children) {
    formatter.BeginArray("synced_children");
    for (int child_id : synced_children) {
      formatter.AddArrayItem(absl::StrFormat("0x%02X", child_id));
    }
    formatter.EndArray();
  }

  formatter.BeginObject("changes");
  auto emit_change = [&](const std::string& name, uint32_t before_val,
                         uint32_t after_val, int digits) {
    formatter.BeginObject(name);
    formatter.AddHexField("before", before_val, digits);
    formatter.AddHexField("after", after_val, digits);
    formatter.AddField("changed", before_val != after_val);
    formatter.EndObject();
  };
  if (area_palette_opt.has_value()) {
    emit_change("area_palette", before_area_palette, *area_palette_opt, 2);
  }
  if (main_palette_opt.has_value()) {
    emit_change("main_palette", before_main_palette, *main_palette_opt, 2);
  }
  if (area_graphics_opt.has_value()) {
    emit_change("area_graphics", before_area_graphics, *area_graphics_opt, 2);
  }
  if (animated_gfx_opt.has_value()) {
    emit_change("animated_gfx", before_animated_gfx, *animated_gfx_opt, 2);
  }
  if (subscreen_overlay_opt.has_value()) {
    emit_change("subscreen_overlay", before_subscreen_overlay,
                *subscreen_overlay_opt, 4);
  }
  if (area_specific_bg_color_opt.has_value()) {
    emit_change("area_specific_bg_color", before_area_specific_bg_color,
                *area_specific_bg_color_opt, 4);
  }
  if (sprite_graphics_opt.has_value()) {
    for (int p : sprite_phases) {
      emit_change(absl::StrFormat("sprite_graphics_p%d", p),
                  before_sprite_graphics[p], *sprite_graphics_opt, 2);
    }
  }
  if (sprite_palette_opt.has_value()) {
    for (int p : sprite_phases) {
      emit_change(absl::StrFormat("sprite_palette_p%d", p),
                  before_sprite_palette[p], *sprite_palette_opt, 2);
    }
  }
  formatter.EndObject();

  formatter.AddField("changed_bytes", changed_bytes);
  formatter.AddField("write", do_write);
  formatter.AddField("write_status", do_write ? "saved" : "dry-run");
  if (do_write) {
    formatter.AddField("save_status", "saved");
    formatter.AddField("output_file", dest_path);
  }
  formatter.AddField("verified_reload", true);
  formatter.EndObject();
  return absl::OkStatus();
}

namespace {

absl::Status ParseBoolFlagOpt(const resources::ArgumentParser& parser,
                              const std::string& flag,
                              std::optional<bool>* out) {
  const auto raw = parser.GetString(flag);
  if (!raw.has_value()) {
    return absl::OkStatus();
  }
  const std::string lower = absl::AsciiStrToLower(*raw);
  if (lower == "true" || lower == "1" || lower == "yes") {
    *out = true;
    return absl::OkStatus();
  }
  if (lower == "false" || lower == "0" || lower == "no") {
    *out = false;
    return absl::OkStatus();
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("--%s must be true/false (got '%s')", flag, *raw));
}

absl::Status ParseIntFlagOpt(const resources::ArgumentParser& parser,
                             const std::string& flag, int min_v, int max_v,
                             std::optional<int>* out) {
  const auto raw = parser.GetString(flag);
  if (!raw.has_value()) {
    return absl::OkStatus();
  }
  int value = 0;
  if (absl::StartsWithIgnoreCase(*raw, "0x")) {
    uint32_t hex = 0;
    if (!ParseHexString(*raw, &hex) || static_cast<int>(hex) < min_v ||
        static_cast<int>(hex) > max_v) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--%s out of range %d..%d (got '%s')", flag, min_v, max_v, *raw));
    }
    value = static_cast<int>(hex);
  } else {
    if (!absl::SimpleAtoi(*raw, &value) || value < min_v || value > max_v) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--%s out of range %d..%d (got '%s')", flag, min_v, max_v, *raw));
    }
  }
  *out = value;
  return absl::OkStatus();
}

}  // namespace

absl::Status OverworldSetEntranceCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status OverworldSetEntranceCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  const bool do_write = parser.HasFlag("write");
  const bool dry_run_flag = parser.HasFlag("dry-run");
  if (do_write && dry_run_flag) {
    return absl::InvalidArgumentError(
        "Pass either --write or --dry-run, not both");
  }
  const std::string output_path = parser.GetString("output").value_or("");
  const auto active_path = !output_path.empty()
                               ? std::filesystem::path(output_path)
                               : invocation_context.active_rom_path.value_or(
                                     std::filesystem::path(rom->filename()));
  if (do_write && !parser.HasFlag("allow-project-rom") &&
      IsOracleProjectRomPath(active_path)) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Refusing --write to %s: it is inside an Oracle of Secrets checkout "
        "(Oracle_main.asm next to its Roms/ folder). Copy the ROM and write "
        "the copy, or pass --allow-project-rom deliberately.",
        active_path.string()));
  }

  const int map_count = TileCommandMapCount(rom);
  std::optional<int> index_opt;
  std::optional<int> entrance_sel_opt;
  std::optional<int> from_map_opt;
  std::optional<int> target_map_opt;
  std::optional<int> x_opt;
  std::optional<int> y_opt;
  std::optional<int> tile_x_opt;
  std::optional<int> tile_y_opt;
  std::optional<int> new_entrance_id_opt;
  std::optional<bool> hole_opt;
  std::optional<bool> deleted_opt;

  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "index", 0, 1024, &index_opt));
  RETURN_IF_ERROR(
      ParseIntFlagOpt(parser, "entrance", 0, 0xFF, &entrance_sel_opt));
  if (parser.GetString("from-map").has_value()) {
    ASSIGN_OR_RETURN(from_map_opt,
                     ParseMapIdArg(parser, "from-map", map_count));
  }
  if (parser.GetString("screen").has_value()) {
    ASSIGN_OR_RETURN(target_map_opt,
                     ParseMapIdArg(parser, "screen", map_count));
  } else if (parser.GetString("map").has_value()) {
    ASSIGN_OR_RETURN(target_map_opt, ParseMapIdArg(parser, "map", map_count));
  }
  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "x", 0, 4095, &x_opt));
  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "y", 0, 4095, &y_opt));
  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "tile-x", 0, 63, &tile_x_opt));
  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "tile-y", 0, 63, &tile_y_opt));
  RETURN_IF_ERROR(
      ParseIntFlagOpt(parser, "entrance-id", 0, 0xFF, &new_entrance_id_opt));
  RETURN_IF_ERROR(ParseBoolFlagOpt(parser, "hole", &hole_opt));
  RETURN_IF_ERROR(ParseBoolFlagOpt(parser, "deleted", &deleted_opt));

  if ((x_opt.has_value() || y_opt.has_value()) &&
      (tile_x_opt.has_value() || tile_y_opt.has_value())) {
    return absl::InvalidArgumentError(
        "Pass either --x/--y or --tile-x/--tile-y, not both");
  }

  std::optional<Rom> preview_rom;
  Rom* target_rom = rom;
  if (!do_write) {
    preview_rom.emplace(*rom);
    target_rom = &*preview_rom;
  }

  zelda3::Overworld overworld(target_rom);
  RETURN_IF_ERROR(overworld.Load(target_rom));
  auto* entrances = overworld.mutable_entrances();
  if (entrances == nullptr || entrances->empty()) {
    return absl::FailedPreconditionError("Overworld entrances not loaded");
  }

  size_t match_idx = 0;
  if (index_opt.has_value()) {
    if (static_cast<size_t>(*index_opt) >= entrances->size()) {
      return absl::OutOfRangeError(
          absl::StrFormat("--index %d out of range (count=%zu)", *index_opt,
                          entrances->size()));
    }
    match_idx = static_cast<size_t>(*index_opt);
  } else {
    std::vector<size_t> matches;
    for (size_t i = 0; i < entrances->size(); ++i) {
      const auto& e = (*entrances)[i];
      if (e.deleted)
        continue;
      if (e.entrance_id_ != static_cast<uint8_t>(*entrance_sel_opt))
        continue;
      if (from_map_opt.has_value() && e.map_id_ != *from_map_opt)
        continue;
      matches.push_back(i);
    }
    if (matches.empty()) {
      return absl::NotFoundError(absl::StrFormat(
          "No active overworld entrance found with entrance_id=0x%02X",
          *entrance_sel_opt));
    }
    if (matches.size() > 1) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Multiple active entrances (%zu) match entrance_id=0x%02X; pass "
          "--from-map or --index",
          matches.size(), *entrance_sel_opt));
    }
    match_idx = matches.front();
  }

  auto& entry = (*entrances)[match_idx];
  const uint16_t before_map = entry.map_id_;
  const int before_x = entry.x_;
  const int before_y = entry.y_;
  const uint8_t before_id = entry.entrance_id_;
  const bool before_hole = entry.is_hole_;
  const bool before_deleted = entry.deleted;

  const uint16_t new_map = target_map_opt.has_value()
                               ? static_cast<uint16_t>(*target_map_opt)
                               : entry.map_id_;
  int new_x = x_opt.value_or(entry.x_);
  int new_y = y_opt.value_or(entry.y_);
  if (tile_x_opt.has_value() || tile_y_opt.has_value()) {
    const uint8_t norm = static_cast<uint8_t>(new_map % 0x40);
    const int origin_x = (norm % 8) * 512;
    const int origin_y = (norm / 8) * 512;
    if (tile_x_opt.has_value())
      new_x = origin_x + (*tile_x_opt * 16);
    if (tile_y_opt.has_value())
      new_y = origin_y + (*tile_y_opt * 16);
  }
  if (new_entrance_id_opt.has_value()) {
    entry.entrance_id_ = static_cast<uint8_t>(*new_entrance_id_opt);
    entry.entity_id_ = entry.entrance_id_;
  }
  if (hole_opt.has_value())
    entry.is_hole_ = *hole_opt;
  if (deleted_opt.has_value())
    entry.deleted = *deleted_opt;
  entry.x_ = new_x;
  entry.y_ = new_y;
  entry.map_id_ = new_map;
  entry.UpdateMapProperties(new_map, &overworld);

  const uint16_t after_map = entry.map_id_;
  const int after_x = entry.x_;
  const int after_y = entry.y_;
  const uint8_t after_id = entry.entrance_id_;
  const uint16_t after_pos = entry.map_pos_;
  const bool after_hole = entry.is_hole_;
  const bool after_deleted = entry.deleted;

  const auto lyra_layout = target_rom->InspectLyraLayout();
  const bool is_lyra_native =
      lyra_layout.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(lyra_layout);
  if (do_write && is_lyra_native && lyra_layout.revision == 5 &&
      !target_rom->experimental_page_tile16()) {
    return absl::FailedPreconditionError(
        "Revision5 entrance writes require --allow-lyra-layout-writes "
        "(or --experimental-page-tile16)");
  }

  const std::vector<uint8_t> before_bytes = target_rom->vector();
  ScopedRomTransaction transaction(*target_rom);
  if (is_lyra_native) {
    const auto old_flags = core::FeatureFlags::get();
    auto restore_flags =
        absl::MakeCleanup([&] { core::FeatureFlags::get() = old_flags; });
    auto& flags = core::FeatureFlags::get();
    flags.overworld.kSaveOverworldMaps = false;
    flags.overworld.kSaveOverworldProperties = false;
    flags.overworld.kSaveOverworldSprites = false;
    flags.overworld.kSaveOverworldEntrances = true;
    flags.overworld.kSaveOverworldExits = false;
    flags.overworld.kSaveOverworldItems = false;
    flags.kSaveAllPalettes = false;
    flags.kSaveGfxGroups = false;
    RETURN_IF_ERROR(overworld.SaveNativeTerrain());
  } else {
    RETURN_IF_ERROR(overworld.SaveEntrances());
  }

  size_t changed_bytes = 0;
  const auto& after_bytes = target_rom->vector();
  for (size_t i = 0; i < std::min(before_bytes.size(), after_bytes.size());
       ++i) {
    if (before_bytes[i] != after_bytes[i])
      ++changed_bytes;
  }

  auto verify_loaded = [&](const zelda3::Overworld& check_ow,
                           const char* stage) -> absl::Status {
    const auto& check_list = check_ow.entrances();
    if (match_idx >= check_list.size()) {
      return absl::DataLossError(absl::StrFormat(
          "%s: entrance index %zu missing on reload", stage, match_idx));
    }
    const auto& c = check_list[match_idx];
    if (c.deleted != after_deleted) {
      return absl::DataLossError(
          absl::StrFormat("%s: deleted mismatch on reload", stage));
    }
    if (!after_deleted &&
        (c.map_id_ != after_map || c.entrance_id_ != after_id ||
         c.map_pos_ != after_pos || c.is_hole_ != after_hole)) {
      return absl::DataLossError(absl::StrFormat(
          "%s: entrance reload mismatch (got map=0x%02X id=0x%02X pos=0x%04X, "
          "expected map=0x%02X id=0x%02X pos=0x%04X)",
          stage, c.map_id_, c.entrance_id_, c.map_pos_, after_map, after_id,
          after_pos));
    }
    return absl::OkStatus();
  };

  {
    zelda3::Overworld reloaded(target_rom);
    RETURN_IF_ERROR(reloaded.Load(target_rom));
    RETURN_IF_ERROR(verify_loaded(reloaded, "in-memory reload"));
  }

  std::string dest_path;
  if (do_write) {
    dest_path = output_path.empty() ? target_rom->filename() : output_path;
    Rom::SaveSettings save_settings;
    save_settings.filename = dest_path;
    save_settings.require_backup = true;
    RETURN_IF_ERROR(target_rom->SaveToFile(save_settings));
    transaction.Commit();

    Rom reopened;
    RETURN_IF_ERROR(reopened.LoadFromFile(dest_path));
    if (is_lyra_native && lyra_layout.revision == 5 &&
        target_rom->experimental_page_tile16()) {
      reopened.EnableExperimentalPageTile16();
    }
    if (reopened.vector() != target_rom->vector()) {
      return absl::DataLossError(
          "Saved ROM file differs from the verified image");
    }
    zelda3::Overworld cold(&reopened);
    RETURN_IF_ERROR(cold.Load(&reopened));
    RETURN_IF_ERROR(verify_loaded(cold, "cold disk reload"));
  }

  formatter.BeginObject("Overworld Set Entrance");
  formatter.AddField("index", static_cast<int>(match_idx));
  formatter.BeginObject("before");
  formatter.AddHexField("map_id", before_map, 2);
  formatter.AddField("x", before_x);
  formatter.AddField("y", before_y);
  formatter.AddHexField("entrance_id", before_id, 2);
  formatter.AddField("is_hole", before_hole);
  formatter.AddField("deleted", before_deleted);
  formatter.EndObject();
  formatter.BeginObject("after");
  formatter.AddHexField("map_id", after_map, 2);
  formatter.AddField("x", after_x);
  formatter.AddField("y", after_y);
  formatter.AddHexField("entrance_id", after_id, 2);
  formatter.AddHexField("map_pos", after_pos, 4);
  formatter.AddField("is_hole", after_hole);
  formatter.AddField("deleted", after_deleted);
  formatter.EndObject();
  formatter.AddField("changed_bytes", static_cast<int>(changed_bytes));
  formatter.AddField("write", do_write);
  formatter.AddField("write_status", do_write ? "saved" : "dry-run");
  if (do_write) {
    formatter.AddField("output_file", dest_path);
  }
  formatter.AddField("verified_reload", true);
  formatter.EndObject();
  return absl::OkStatus();
}

absl::Status OverworldSetExitCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status OverworldSetExitCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  const bool do_write = parser.HasFlag("write");
  const bool dry_run_flag = parser.HasFlag("dry-run");
  if (do_write && dry_run_flag) {
    return absl::InvalidArgumentError(
        "Pass either --write or --dry-run, not both");
  }
  const std::string output_path = parser.GetString("output").value_or("");
  const auto active_path = !output_path.empty()
                               ? std::filesystem::path(output_path)
                               : invocation_context.active_rom_path.value_or(
                                     std::filesystem::path(rom->filename()));
  if (do_write && !parser.HasFlag("allow-project-rom") &&
      IsOracleProjectRomPath(active_path)) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Refusing --write to %s: it is inside an Oracle of Secrets checkout "
        "(Oracle_main.asm next to its Roms/ folder). Copy the ROM and write "
        "the copy, or pass --allow-project-rom deliberately.",
        active_path.string()));
  }

  const int map_count = TileCommandMapCount(rom);
  std::optional<int> index_opt;
  std::optional<int> room_sel_opt;
  std::optional<int> from_map_opt;
  std::optional<int> target_map_opt;
  std::optional<int> x_opt;
  std::optional<int> y_opt;
  std::optional<int> tile_x_opt;
  std::optional<int> tile_y_opt;
  std::optional<int> new_room_id_opt;
  std::optional<bool> deleted_opt;

  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "index", 0, 0xFF, &index_opt));
  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "room", 0, 0xFFFF, &room_sel_opt));
  if (parser.GetString("from-map").has_value()) {
    ASSIGN_OR_RETURN(from_map_opt,
                     ParseMapIdArg(parser, "from-map", map_count));
  }
  if (parser.GetString("screen").has_value()) {
    ASSIGN_OR_RETURN(target_map_opt,
                     ParseMapIdArg(parser, "screen", map_count));
  } else if (parser.GetString("map").has_value()) {
    ASSIGN_OR_RETURN(target_map_opt, ParseMapIdArg(parser, "map", map_count));
  }
  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "x", 0, 4095, &x_opt));
  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "y", 0, 4095, &y_opt));
  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "tile-x", 0, 63, &tile_x_opt));
  RETURN_IF_ERROR(ParseIntFlagOpt(parser, "tile-y", 0, 63, &tile_y_opt));
  RETURN_IF_ERROR(
      ParseIntFlagOpt(parser, "room-id", 0, 0xFFFF, &new_room_id_opt));
  RETURN_IF_ERROR(ParseBoolFlagOpt(parser, "deleted", &deleted_opt));

  if ((x_opt.has_value() || y_opt.has_value()) &&
      (tile_x_opt.has_value() || tile_y_opt.has_value())) {
    return absl::InvalidArgumentError(
        "Pass either --x/--y or --tile-x/--tile-y, not both");
  }

  std::optional<Rom> preview_rom;
  Rom* target_rom = rom;
  if (!do_write) {
    preview_rom.emplace(*rom);
    target_rom = &*preview_rom;
  }

  zelda3::Overworld overworld(target_rom);
  RETURN_IF_ERROR(overworld.Load(target_rom));
  auto* exits = overworld.mutable_exits();
  if (exits == nullptr || exits->empty()) {
    return absl::FailedPreconditionError("Overworld exits not loaded");
  }

  size_t match_idx = 0;
  if (index_opt.has_value()) {
    if (static_cast<size_t>(*index_opt) >= exits->size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "--index %d out of range (count=%zu)", *index_opt, exits->size()));
    }
    match_idx = static_cast<size_t>(*index_opt);
  } else {
    std::vector<size_t> matches;
    for (size_t i = 0; i < exits->size(); ++i) {
      const auto& ex = (*exits)[i];
      if (ex.deleted_)
        continue;
      if (ex.room_id_ != static_cast<uint16_t>(*room_sel_opt))
        continue;
      if (from_map_opt.has_value() && ex.map_id_ != *from_map_opt)
        continue;
      matches.push_back(i);
    }
    if (matches.empty()) {
      return absl::NotFoundError(absl::StrFormat(
          "No active overworld exit found with room_id=0x%04X", *room_sel_opt));
    }
    if (matches.size() > 1) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Multiple active exits (%zu) match room_id=0x%04X; pass --from-map "
          "or --index",
          matches.size(), *room_sel_opt));
    }
    match_idx = matches.front();
  }

  auto& ex = (*exits)[match_idx];
  const uint16_t before_map = ex.map_id_;
  const uint16_t before_room = ex.room_id_;
  const int before_x = ex.x_player_;
  const int before_y = ex.y_player_;
  const bool before_deleted = ex.deleted_;

  const uint16_t new_map = target_map_opt.has_value()
                               ? static_cast<uint16_t>(*target_map_opt)
                               : ex.map_id_;
  int new_x = x_opt.value_or(ex.x_player_);
  int new_y = y_opt.value_or(ex.y_player_);
  if (tile_x_opt.has_value() || tile_y_opt.has_value()) {
    const uint8_t norm = static_cast<uint8_t>(new_map % 0x40);
    const int origin_x = (norm % 8) * 512;
    const int origin_y = (norm / 8) * 512;
    if (tile_x_opt.has_value())
      new_x = origin_x + (*tile_x_opt * 16) + 8;
    if (tile_y_opt.has_value())
      new_y = origin_y + (*tile_y_opt * 16) - 8;
  }
  if (new_room_id_opt.has_value()) {
    ex.room_id_ = static_cast<uint16_t>(*new_room_id_opt);
  }
  if (deleted_opt.has_value())
    ex.deleted_ = *deleted_opt;
  ex.x_ = new_x;
  ex.y_ = new_y;
  ex.x_player_ = static_cast<uint16_t>(new_x);
  ex.y_player_ = static_cast<uint16_t>(new_y);
  ex.map_id_ = new_map;
  ex.is_automatic_ = true;
  ex.UpdateMapProperties(new_map, &overworld);

  const uint16_t after_map = ex.map_id_;
  const uint16_t after_room = ex.room_id_;
  const uint16_t after_x = ex.x_player_;
  const uint16_t after_y = ex.y_player_;
  const uint16_t after_scroll_x = ex.x_scroll_;
  const uint16_t after_scroll_y = ex.y_scroll_;
  const bool after_deleted = ex.deleted_;

  const auto lyra_layout = target_rom->InspectLyraLayout();
  const bool is_lyra_native =
      lyra_layout.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(lyra_layout);
  if (do_write && is_lyra_native && lyra_layout.revision == 5 &&
      !target_rom->experimental_page_tile16()) {
    return absl::FailedPreconditionError(
        "Revision5 exit writes require --allow-lyra-layout-writes "
        "(or --experimental-page-tile16)");
  }

  const std::vector<uint8_t> before_bytes = target_rom->vector();
  ScopedRomTransaction transaction(*target_rom);
  if (is_lyra_native) {
    const auto old_flags = core::FeatureFlags::get();
    auto restore_flags =
        absl::MakeCleanup([&] { core::FeatureFlags::get() = old_flags; });
    auto& flags = core::FeatureFlags::get();
    flags.overworld.kSaveOverworldMaps = false;
    flags.overworld.kSaveOverworldProperties = false;
    flags.overworld.kSaveOverworldSprites = false;
    flags.overworld.kSaveOverworldEntrances = false;
    flags.overworld.kSaveOverworldExits = true;
    flags.overworld.kSaveOverworldItems = false;
    flags.kSaveAllPalettes = false;
    flags.kSaveGfxGroups = false;
    RETURN_IF_ERROR(overworld.SaveNativeTerrain());
  } else {
    RETURN_IF_ERROR(overworld.SaveExits());
  }

  size_t changed_bytes = 0;
  const auto& after_bytes = target_rom->vector();
  for (size_t i = 0; i < std::min(before_bytes.size(), after_bytes.size());
       ++i) {
    if (before_bytes[i] != after_bytes[i])
      ++changed_bytes;
  }

  auto verify_loaded = [&](const zelda3::Overworld& check_ow,
                           const char* stage) -> absl::Status {
    const auto* check_list = check_ow.exits();
    if (check_list == nullptr || match_idx >= check_list->size()) {
      return absl::DataLossError(absl::StrFormat(
          "%s: exit index %zu missing on reload", stage, match_idx));
    }
    const auto& c = (*check_list)[match_idx];
    if (c.deleted_ != after_deleted) {
      return absl::DataLossError(
          absl::StrFormat("%s: deleted mismatch on reload", stage));
    }
    if (!after_deleted && (c.map_id_ != after_map || c.room_id_ != after_room ||
                           c.x_player_ != after_x || c.y_player_ != after_y)) {
      return absl::DataLossError(absl::StrFormat(
          "%s: exit reload mismatch (got map=0x%02X room=0x%04X x=%u y=%u, "
          "expected map=0x%02X room=0x%04X x=%u y=%u)",
          stage, c.map_id_, c.room_id_, c.x_player_, c.y_player_, after_map,
          after_room, after_x, after_y));
    }
    return absl::OkStatus();
  };

  {
    zelda3::Overworld reloaded(target_rom);
    RETURN_IF_ERROR(reloaded.Load(target_rom));
    RETURN_IF_ERROR(verify_loaded(reloaded, "in-memory reload"));
  }

  std::string dest_path;
  if (do_write) {
    dest_path = output_path.empty() ? target_rom->filename() : output_path;
    Rom::SaveSettings save_settings;
    save_settings.filename = dest_path;
    save_settings.require_backup = true;
    RETURN_IF_ERROR(target_rom->SaveToFile(save_settings));
    transaction.Commit();

    Rom reopened;
    RETURN_IF_ERROR(reopened.LoadFromFile(dest_path));
    if (is_lyra_native && lyra_layout.revision == 5 &&
        target_rom->experimental_page_tile16()) {
      reopened.EnableExperimentalPageTile16();
    }
    if (reopened.vector() != target_rom->vector()) {
      return absl::DataLossError(
          "Saved ROM file differs from the verified image");
    }
    zelda3::Overworld cold(&reopened);
    RETURN_IF_ERROR(cold.Load(&reopened));
    RETURN_IF_ERROR(verify_loaded(cold, "cold disk reload"));
  }

  formatter.BeginObject("Overworld Set Exit");
  formatter.AddField("index", static_cast<int>(match_idx));
  formatter.BeginObject("before");
  formatter.AddHexField("map_id", before_map, 2);
  formatter.AddHexField("room_id", before_room, 4);
  formatter.AddField("x", before_x);
  formatter.AddField("y", before_y);
  formatter.AddField("deleted", before_deleted);
  formatter.EndObject();
  formatter.BeginObject("after");
  formatter.AddHexField("map_id", after_map, 2);
  formatter.AddHexField("room_id", after_room, 4);
  formatter.AddField("x", static_cast<int>(after_x));
  formatter.AddField("y", static_cast<int>(after_y));
  formatter.AddHexField("x_scroll", after_scroll_x, 4);
  formatter.AddHexField("y_scroll", after_scroll_y, 4);
  formatter.AddField("deleted", after_deleted);
  formatter.EndObject();
  formatter.AddField("changed_bytes", static_cast<int>(changed_bytes));
  formatter.AddField("write", do_write);
  formatter.AddField("write_status", do_write ? "saved" : "dry-run");
  if (do_write) {
    formatter.AddField("output_file", dest_path);
  }
  formatter.AddField("verified_reload", true);
  formatter.EndObject();
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
