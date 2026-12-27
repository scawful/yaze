#include "cli/handlers/game/overworld_tile16_inventory_commands.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "cli/handlers/game/overworld_sprite_edit_commands.h"
#include "cli/handlers/game/overworld_tile16_refs.h"
#include "cli/util/hex_util.h"
#include "core/features.h"
#include "core/project.h"
#include "core/terrain_catalog.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/transaction.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_tile16_bank.h"
#include "zelda3/overworld/scratch_workspace.h"
#include "zelda3/overworld/tile16_inventory.h"
#include "zelda3/overworld/tile16_reuse_analyzer.h"
#include "zelda3/overworld/tile_abstraction_catalog.h"

namespace yaze::cli::handlers {
namespace {

std::string HexTile(uint16_t id) {
  return absl::StrFormat("0x%03X", id);
}

std::string HexMap(int map_id) {
  return absl::StrFormat("0x%02X", map_id);
}

absl::StatusOr<int> ParseHexIntArg(const std::string& raw,
                                   absl::string_view flag, int min_v,
                                   int max_v) {
  int val = -1;
  if (!util::ParseHexString(raw, &val) || val < min_v || val > max_v) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "%s must be a valid hex integer in 0x%X..0x%X (got '%s')", flag, min_v,
        max_v, raw));
  }
  return val;
}

absl::StatusOr<std::optional<int>> ParseWorldArg(const std::string& raw,
                                                 bool allow_all) {
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(raw));
  if (allow_all && (lower == "all" || lower == "global")) {
    return std::nullopt;
  }
  if (lower == "0" || lower == "lw" || lower == "light" || lower == "kalyxo") {
    return 0;
  }
  if (lower == "1" || lower == "dw" || lower == "dark" || lower == "abyss" ||
      lower == "eon-abyss") {
    return 1;
  }
  if (lower == "2" || lower == "sw" || lower == "special" || lower == "lyra") {
    return 2;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("Invalid --world '%s' (expected 0|lw, 1|dw|abyss, "
                      "2|sw%s)",
                      raw, allow_all ? ", or all" : ""));
}

absl::StatusOr<zelda3::Tile16InventorySort> ParseSortArg(
    const std::string& raw) {
  const std::string lower = absl::AsciiStrToLower(raw);
  if (lower == "freq-desc" || lower == "high-to-low" || lower == "usage") {
    return zelda3::Tile16InventorySort::kFreqHighToLow;
  }
  if (lower == "freq-asc" || lower == "low-to-high") {
    return zelda3::Tile16InventorySort::kFreqLowToHigh;
  }
  if (lower == "unused" || lower == "unused-first") {
    return zelda3::Tile16InventorySort::kUnusedFirst;
  }
  if (lower == "id" || lower == "tile-id") {
    return zelda3::Tile16InventorySort::kTileIdAsc;
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "Invalid --sort '%s' (expected freq-desc|freq-asc|unused|id)", raw));
}

absl::StatusOr<zelda3::Tile16InventoryUsageFilter> ParseUsageArg(
    const std::string& raw) {
  const std::string lower = absl::AsciiStrToLower(raw);
  if (lower == "all")
    return zelda3::Tile16InventoryUsageFilter::kAll;
  if (lower == "used")
    return zelda3::Tile16InventoryUsageFilter::kUsedOnly;
  if (lower == "unused" || lower == "0") {
    return zelda3::Tile16InventoryUsageFilter::kUnusedOnly;
  }
  if (lower == "single" || lower == "single-use") {
    return zelda3::Tile16InventoryUsageFilter::kSingleUse;
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "Invalid --usage '%s' (expected all|used|unused|single)", raw));
}

absl::StatusOr<zelda3::Tile16HazardFilter> ParseHazardArg(
    const std::string& raw) {
  const std::string lower = absl::AsciiStrToLower(raw);
  if (lower == "any" || lower == "all")
    return zelda3::Tile16HazardFilter::kAny;
  if (lower == "hazard" || lower == "any-hazard") {
    return zelda3::Tile16HazardFilter::kAnyHazard;
  }
  if (lower == "portal" || lower == "64" || lower == "0x64") {
    return zelda3::Tile16HazardFilter::kPortal64Only;
  }
  if (lower == "minish" || lower == "65" || lower == "0x65") {
    return zelda3::Tile16HazardFilter::kMinish65Only;
  }
  if (lower == "clean" || lower == "safe") {
    return zelda3::Tile16HazardFilter::kCleanOnly;
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "Invalid --hazard '%s' (expected any|hazard|portal|minish|clean)", raw));
}

absl::StatusOr<zelda3::Tile16PinFilter> ParsePinArg(const std::string& raw) {
  const std::string lower = absl::AsciiStrToLower(raw);
  if (lower == "any" || lower == "all" || lower == "include") {
    return zelda3::Tile16PinFilter::kAny;
  }
  if (lower == "only" || lower == "pinned") {
    return zelda3::Tile16PinFilter::kPinnedOnly;
  }
  if (lower == "exclude" || lower == "unpinned") {
    return zelda3::Tile16PinFilter::kUnpinnedOnly;
  }
  return absl::InvalidArgumentError(absl::StrFormat(
      "Invalid --pinned '%s' (expected any|include|only|exclude)", raw));
}

absl::StatusOr<zelda3::Tile16SwapMode> ParseSwapModeArg(
    const std::string& raw) {
  const std::string lower = absl::AsciiStrToLower(raw);
  if (lower == "swap-both" || lower == "both" || lower == "swap") {
    return zelda3::Tile16SwapMode::kSwapBoth;
  }
  if (lower == "swap-defs" || lower == "defs" || lower == "definitions") {
    return zelda3::Tile16SwapMode::kSwapDefinitionsOnly;
  }
  if (lower == "swap-refs") {
    return zelda3::Tile16SwapMode::kSwapReferencesOnly;
  }
  if (lower == "remap" || lower == "replace" || lower == "refs") {
    return zelda3::Tile16SwapMode::kRemapReferences;
  }
  if (lower == "relocate" || lower == "move") {
    return zelda3::Tile16SwapMode::kRelocate;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("Invalid --mode '%s' (expected "
                      "swap-both|swap-defs|swap-refs|remap|relocate)",
                      raw));
}

absl::StatusOr<zelda3::Tile16SwapScope> ParseSwapScopeArg(
    const std::string& raw) {
  const std::string lower = absl::AsciiStrToLower(raw);
  if (lower == "map" || lower == "single-map") {
    return zelda3::Tile16SwapScope::kSingleMap;
  }
  if (lower == "world") {
    return zelda3::Tile16SwapScope::kWorld;
  }
  if (lower == "all" || lower == "global") {
    return zelda3::Tile16SwapScope::kAllWorlds;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("Invalid --scope '%s' (expected map|world|all)", raw));
}

absl::Status LoadOptionalCatalogAndPins(
    const Rom& rom, const project::YazeProject* project,
    const resources::ArgumentParser& parser,
    std::optional<zelda3::Tile16Catalog>* out_catalog,
    std::map<uint16_t, std::set<std::string>>* out_pins) {
  const auto asm_root = parser.GetString("asm-root");
  if (asm_root.has_value() && !asm_root->empty()) {
    std::error_code ec;
    if (!std::filesystem::is_directory(*asm_root, ec) || ec) {
      return absl::NotFoundError(
          absl::StrFormat("--asm-root %s is not a directory", *asm_root));
    }
  }

  // 1. Catalog: explicit --catalog flag or auto-discover in project / asm-root
  auto try_auto_catalog = [&](const std::filesystem::path& root_dir) {
    if (out_catalog->has_value() || root_dir.empty()) {
      return;
    }
    const auto auto_path =
        root_dir / "Data" / "overworld" / "abyss_tile16_catalog.json";
    std::error_code ec;
    if (std::filesystem::exists(auto_path, ec) && !ec) {
      auto loaded = zelda3::LoadTile16CatalogFromFile(auto_path.string());
      if (loaded.ok()) {
        *out_catalog = std::move(*loaded);
      }
    }
  };
  if (const auto catalog_arg = parser.GetString("catalog");
      catalog_arg.has_value() && !catalog_arg->empty()) {
    ASSIGN_OR_RETURN(*out_catalog,
                     zelda3::LoadTile16CatalogFromFile(*catalog_arg));
  } else {
    if (project != nullptr && !project->code_folder.empty()) {
      try_auto_catalog(std::filesystem::path(
          project->GetAbsolutePath(project->code_folder)));
    }
    if (asm_root.has_value() && !asm_root->empty()) {
      try_auto_catalog(std::filesystem::path(*asm_root));
    }
  }

  // 2. ASM / event_overlay / project pin protection
  ASSIGN_OR_RETURN(const auto resolved_pins,
                   overworld::ResolveTile16Protection(
                       rom, project, parser.GetString("project"), asm_root,
                       parser.GetStrings("pins")));
  for (const auto& [id, users] : resolved_pins) {
    (*out_pins)[id].insert(users.begin(), users.end());
  }
  return absl::OkStatus();
}

}  // namespace

// =============================================================================
// OverworldTile16StatsCommandHandler
// =============================================================================

absl::Status OverworldTile16StatsCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (const auto w = parser.GetString("world"); w.has_value() && !w->empty()) {
    RETURN_IF_ERROR(ParseWorldArg(*w, /*allow_all=*/true).status());
  }
  if (const auto m = parser.GetString("map"); m.has_value() && !m->empty()) {
    RETURN_IF_ERROR(
        ParseHexIntArg(*m, "--map", 0, zelda3::kExpandedMapCount - 1).status());
  }
  if (const auto s = parser.GetString("sort"); s.has_value() && !s->empty()) {
    RETURN_IF_ERROR(ParseSortArg(*s).status());
  }
  if (const auto u = parser.GetString("usage"); u.has_value() && !u->empty()) {
    RETURN_IF_ERROR(ParseUsageArg(*u).status());
  }
  if (const auto h = parser.GetString("hazard"); h.has_value() && !h->empty()) {
    RETURN_IF_ERROR(ParseHazardArg(*h).status());
  }
  if (const auto p = parser.GetString("pinned"); p.has_value() && !p->empty()) {
    RETURN_IF_ERROR(ParsePinArg(*p).status());
  }
  if (const auto lim = parser.GetString("limit");
      lim.has_value() && !lim->empty()) {
    int n = 0;
    if (!absl::SimpleAtoi(*lim, &n) || n < 0 || n > 4096) {
      return absl::InvalidArgumentError("--limit must be in 0..4096");
    }
  }
  return absl::OkStatus();
}

absl::Status OverworldTile16StatsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  std::optional<int> world_filter;
  if (const auto w = parser.GetString("world"); w.has_value() && !w->empty()) {
    ASSIGN_OR_RETURN(world_filter, ParseWorldArg(*w, /*allow_all=*/true));
  }
  std::optional<int> map_filter;
  if (const auto m = parser.GetString("map"); m.has_value() && !m->empty()) {
    ASSIGN_OR_RETURN(map_filter, ParseHexIntArg(*m, "--map", 0,
                                                zelda3::kExpandedMapCount - 1));
  }
  ASSIGN_OR_RETURN(
      const auto sort_mode,
      ParseSortArg(parser.GetString("sort").value_or("freq-desc")));
  ASSIGN_OR_RETURN(const auto usage_filter,
                   ParseUsageArg(parser.GetString("usage").value_or("all")));
  ASSIGN_OR_RETURN(const auto hazard_filter,
                   ParseHazardArg(parser.GetString("hazard").value_or("any")));
  const auto explicit_pinned_arg = parser.GetString("pinned");
  zelda3::Tile16PinFilter pin_filter = zelda3::Tile16PinFilter::kAny;
  if (explicit_pinned_arg.has_value() && !explicit_pinned_arg->empty()) {
    ASSIGN_OR_RETURN(pin_filter, ParsePinArg(*explicit_pinned_arg));
  } else if (usage_filter == zelda3::Tile16InventoryUsageFilter::kUnusedOnly) {
    pin_filter = zelda3::Tile16PinFilter::kUnpinnedOnly;
  }
  int limit = 64;
  if (const auto lim = parser.GetString("limit");
      lim.has_value() && !lim->empty()) {
    (void)absl::SimpleAtoi(*lim, &limit);
  }

  zelda3::Overworld overworld(rom);
  RETURN_IF_ERROR(overworld.Load(rom));

  std::optional<zelda3::Tile16Catalog> catalog;
  std::map<uint16_t, std::set<std::string>> pins;
  RETURN_IF_ERROR(
      LoadOptionalCatalogAndPins(*rom, project_, parser, &catalog, &pins));

  auto allocation_root = parser.GetString("asm-root");
  if (!allocation_root && project_ && !project_->code_folder.empty())
    allocation_root = project_->GetAbsolutePath(project_->code_folder);
  if (allocation_root) {
    ASSIGN_OR_RETURN(const auto allocation,
                     overworld::LoadTile16AllocationRefs(*allocation_root));
    for (const auto& [id, reasons] : allocation)
      pins[id].insert(reasons.begin(), reasons.end());
  }

  std::map<int, core::TerrainTileAnnotation> terrain_index;
  std::optional<core::TerrainCatalog> terrain_catalog;
  if (project_ != nullptr && !project_->terrain_catalog_file.empty()) {
    const std::string terrain_path =
        project_->GetAbsolutePath(project_->terrain_catalog_file);
    if (auto loaded = core::TerrainCatalog::LoadFromFile(terrain_path);
        loaded.ok()) {
      terrain_catalog = std::move(*loaded);
      terrain_index = terrain_catalog->IndexByTileId();
    }
  }

  zelda3::Tile16InventoryBuildOptions build_opts;
  build_opts.target_world = map_filter.has_value()
                                ? zelda3::WorldForOverworldMap(*map_filter)
                                : world_filter.value_or(0);
  build_opts.selected_map_id = map_filter;
  build_opts.catalog = catalog.has_value() ? &*catalog : nullptr;
  build_opts.external_pins = std::move(pins);
  build_opts.terrain_by_tile = terrain_index.empty() ? nullptr : &terrain_index;

  ASSIGN_OR_RETURN(const auto report,
                   zelda3::BuildTile16Inventory(overworld, build_opts));

  zelda3::Tile16InventoryQuery query;
  if (map_filter.has_value()) {
    query.scope = zelda3::Tile16InventoryScope::kSelectedMap;
  } else if (world_filter.has_value()) {
    switch (*world_filter) {
      case 0:
        query.scope = zelda3::Tile16InventoryScope::kWorld0;
        break;
      case 1:
        query.scope = zelda3::Tile16InventoryScope::kWorld1;
        break;
      case 2:
        query.scope = zelda3::Tile16InventoryScope::kWorld2;
        break;
      default:
        query.scope = zelda3::Tile16InventoryScope::kGlobal;
        break;
    }
  } else {
    query.scope = zelda3::Tile16InventoryScope::kGlobal;
  }
  query.sort = sort_mode;
  query.usage = usage_filter;
  query.category = parser.GetString("category").value_or("");
  query.material_tag = parser.GetString("material-tag").value_or("");
  query.hazard = hazard_filter;
  query.pin = pin_filter;
  query.search_text = parser.GetString("search").value_or("");

  const auto matched = zelda3::FilterAndSortTile16Inventory(report, query);
  const size_t emit_count =
      (limit > 0) ? std::min(matched.size(), static_cast<size_t>(limit))
                  : matched.size();

  formatter.AddField("scope", zelda3::Tile16InventoryScopeName(query.scope));
  formatter.AddField("active_bank", report.active_bank_label);
  formatter.AddField("oost_present", report.oost_present);
  formatter.AddField("oost_world1_active", report.oost_world1_active);
  formatter.AddField("oost_world1_split_16k",
                     overworld.oost_header().has_value() &&
                         overworld.oost_header()->world1_split_16k());
  formatter.AddField("oost_world2_active", report.oost_world2_active);
  formatter.AddField("oost_world2_split_16k",
                     overworld.oost_header().has_value() &&
                         overworld.oost_header()->world2_split_16k());
  if (overworld.oost_header().has_value()) {
    const auto& oost = *overworld.oost_header();
    formatter.AddField(
        "active_bank_snes",
        absl::StrFormat("$%06X",
                        oost.TableSnesForWorld(report.target_world, 0x3D8000)));
    formatter.AddField(
        "active_bank_pc",
        absl::StrFormat("0x%06X",
                        oost.TablePcForWorld(report.target_world, 0x1E8000)));
    if (report.target_world == 1 && oost.world1_active() &&
        oost.world1_split_16k()) {
      formatter.AddField("active_bank_hi_snes",
                         absl::StrFormat("$%06X", oost.world1_hi_snes));
      formatter.AddField("active_bank_hi_pc",
                         absl::StrFormat("0x%06X", oost.world1_hi_pc));
    } else if (report.target_world == 2 && oost.world2_active() &&
               oost.world2_split_16k()) {
      formatter.AddField("active_bank_hi_snes",
                         absl::StrFormat("$%06X", oost.world2_hi_snes));
      formatter.AddField("active_bank_hi_pc",
                         absl::StrFormat("0x%06X", oost.world2_hi_pc));
    }
  }
  formatter.AddField("catalog_loaded", report.catalog_loaded);
  if (report.catalog_loaded) {
    formatter.AddField("catalog_path", report.catalog_path);
    formatter.AddField("catalog_matched_tiles", report.catalog_matched_tiles);
  }
  formatter.AddField("total_tiles", report.total_tiles);
  formatter.AddField("used_tiles", report.used_tiles);
  formatter.AddField("unused_tiles", report.unused_tiles);
  formatter.AddField("single_use_tiles", report.single_use_tiles);
  formatter.AddField("pinned_tiles", report.pinned_tiles);
  formatter.AddField("portal_64_tiles", report.portal_64_tiles);
  formatter.AddField("minish_65_tiles", report.minish_65_tiles);
  formatter.AddField("matched_count", static_cast<int>(matched.size()));
  formatter.AddField("returned_count", static_cast<int>(emit_count));

  formatter.BeginObject("categories");
  for (const auto& [cat, count] : report.category_counts) {
    formatter.AddField(cat, count);
  }
  formatter.EndObject();

  formatter.AddField("terrain_catalog_loaded", report.terrain_catalog_loaded);
  formatter.AddField("terrain_matched_tiles", report.terrain_matched_tiles);
  formatter.BeginObject("material_tags");
  for (const auto& [tag, count] : report.material_tag_counts) {
    formatter.AddField(tag, count);
  }
  formatter.EndObject();

  formatter.BeginArray("tiles");
  for (size_t i = 0; i < emit_count; ++i) {
    const auto& e = report.entries[matched[i]];
    formatter.BeginObject();
    formatter.AddField("tile16", HexTile(e.tile_id));
    formatter.AddField("label", e.label);
    formatter.AddField("category", e.category);
    if (!e.subcategory.empty()) {
      formatter.AddField("subcategory", e.subcategory);
    }
    if (!e.material_tags.empty()) {
      formatter.BeginArray("material_tags");
      for (const auto& tag : e.material_tags) {
        formatter.AddArrayItem(tag);
      }
      formatter.EndArray();
    }
    if (e.has_terrain) {
      formatter.AddField("terrain_entry_id", e.terrain.entry_id);
      formatter.AddField("terrain_review_state", e.terrain.review_state);
    }
    formatter.AddField("count", e.CountForScope(query.scope));
    formatter.AddField("global_count", e.total_count);
    formatter.AddField("lw_count", e.world_counts[0]);
    formatter.AddField("dw_count", e.world_counts[1]);
    formatter.AddField("sw_count", e.world_counts[2]);
    if (map_filter.has_value()) {
      formatter.AddField("map_count", e.selected_map_count);
    }
    formatter.AddField("distinct_maps", e.distinct_map_count);
    formatter.AddField("hazard_portal_64", e.hazard_portal_64);
    formatter.AddField("hazard_minish_65", e.hazard_minish_65);
    formatter.AddField("hazard_minish_mixed", e.hazard_minish_mixed);
    formatter.AddField("asm_pinned", e.asm_pinned);
    if (!e.pin_sources.empty()) {
      formatter.AddField("pin_sources", absl::StrJoin(e.pin_sources, ", "));
    }
    if (!e.required_gfx_slots.empty()) {
      formatter.BeginArray("required_gfx_slots");
      for (uint8_t slot : e.required_gfx_slots) {
        formatter.AddArrayItem(absl::StrFormat("%d", slot));
      }
      formatter.EndArray();
    }
    formatter.BeginArray("tile_types");
    for (uint8_t tt : e.tile_types) {
      formatter.AddArrayItem(absl::StrFormat("0x%02X", tt));
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();

  return absl::OkStatus();
}

// =============================================================================
static absl::Status SaveTile16Terrain(zelda3::Overworld& overworld) {
  auto& flags = core::FeatureFlags::get();
  const auto saved_flags = flags;
  absl::Cleanup restore_flags([&]() { flags = saved_flags; });
  flags.overworld.kSaveOverworldMaps = true;
  flags.overworld.kSaveOverworldProperties = false;
  flags.overworld.kSaveOverworldSprites = false;
  flags.overworld.kSaveOverworldEntrances = false;
  flags.overworld.kSaveOverworldExits = false;
  flags.overworld.kSaveOverworldItems = false;
  flags.kSaveAllPalettes = false;
  flags.kSaveGfxGroups = false;
  return overworld.SaveNativeTerrain();
}

absl::Status OverworldInitTile16BankCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto world = parser.GetString("world").value_or("");
  if (world != "1" && world != "2")
    return absl::InvalidArgumentError("--world must be 1 or 2");
  if (parser.HasFlag("write") &&
      parser.GetString("output").value_or("").empty())
    return absl::InvalidArgumentError("--write requires --output");
  return absl::OkStatus();
}

absl::Status OverworldInitTile16BankCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError("ROM not loaded");
  const int world = *parser.GetString("world") == "1" ? 1 : 2;
  ASSIGN_OR_RETURN(auto image, zelda3::PlanOostBankCopy(*rom, world));
  formatter.AddField("world", world);
  formatter.AddField("definitions", 4096);
  if (parser.HasFlag("clean-sheet")) {
    if (world != 1 || parser.GetString("catalog").value_or("").empty() ||
        parser.GetString("asm-root").value_or("").empty() ||
        parser.GetStrings("pins").empty())
      return absl::InvalidArgumentError(
          "Clean sheet requires world 1, catalog, asm-root and pins");
    Rom work;
    RETURN_IF_ERROR(work.LoadFromData(image));
    std::optional<zelda3::Tile16Catalog> catalog;
    std::map<uint16_t, std::set<std::string>> pins;
    RETURN_IF_ERROR(
        LoadOptionalCatalogAndPins(work, project_, parser, &catalog, &pins));
    if (!catalog)
      return absl::InvalidArgumentError("Missing catalog");
    auto ow = std::make_unique<zelda3::Overworld>(&work);
    RETURN_IF_ERROR(ow->Load(&work));
    const auto before = ow->GetMapTiles(1);
    const auto original = ow->tiles16_for_world(1);
    ASSIGN_OR_RETURN(const int count,
                     zelda3::PackWorld1Tile16Catalog(*ow, *catalog, pins));
    RETURN_IF_ERROR(SaveTile16Terrain(*ow));
    auto check = std::make_unique<zelda3::Overworld>(&work);
    RETURN_IF_ERROR(check->Load(&work));
    const auto& grid = check->GetMapTiles(1);
    const auto& defs = check->tiles16_for_world(1);
    if (grid != ow->GetMapTiles(1) || defs.size() != original.size())
      return absl::DataLossError("World 1 failed native readback");
    for (size_t x = 0; x < 8 * 32; ++x)
      for (size_t y = 0; y < 8 * 32; ++y) {
        const auto& a = original[before[x][y]];
        const auto& b = defs[grid[x][y]];
        if (gfx::TileInfoToWord(a.tile0_) != gfx::TileInfoToWord(b.tile0_) ||
            gfx::TileInfoToWord(a.tile1_) != gfx::TileInfoToWord(b.tile1_) ||
            gfx::TileInfoToWord(a.tile2_) != gfx::TileInfoToWord(b.tile2_) ||
            gfx::TileInfoToWord(a.tile3_) != gfx::TileInfoToWord(b.tile3_))
          return absl::DataLossError("Changed Tile8 definition during repack");
      }
    image = work.vector();
    formatter.AddField("world1_populated_entries", count);
  }
  if (!parser.HasFlag("write")) {
    formatter.AddField("written", false);
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(rom->CheckLayoutSaveable());
  if (rom->write_fence_depth() != 0)
    return absl::PermissionDeniedError(
        "Cannot initialize a bank within a write fence");
  const auto path = *parser.GetString("output");
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path, ec);
  if (status.type() != std::filesystem::file_type::not_found ||
      IsOracleProjectRomPath(std::filesystem::path(path)))
    return absl::PermissionDeniedError("Requires a new scratch output path");
  Rom candidate;
  RETURN_IF_ERROR(candidate.LoadFromData(image));
  Rom::SaveSettings settings;
  settings.filename = path;
  settings.require_backup = true;
  RETURN_IF_ERROR(candidate.SaveToFile(settings));
  Rom reopened;
  RETURN_IF_ERROR(reopened.LoadFromFile(path));
  if (reopened.vector() != image)
    return absl::DataLossError("Bank copy differs after reopening");
  formatter.AddField("written", true);
  formatter.AddField("verified_reload", true);
  return absl::OkStatus();
}

// OverworldTile16SwapCommandHandler
// =============================================================================

absl::Status OverworldTile16SwapCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto a_arg = parser.GetString("tile-a");
  const auto b_arg = parser.GetString("tile-b");
  if (!a_arg.has_value() || a_arg->empty()) {
    return absl::InvalidArgumentError("Missing required --tile-a <hex>");
  }
  if (!b_arg.has_value() || b_arg->empty()) {
    return absl::InvalidArgumentError("Missing required --tile-b <hex>");
  }
  ASSIGN_OR_RETURN(
      const int a,
      ParseHexIntArg(*a_arg, "--tile-a", 0, zelda3::kNumTile16Individual - 1));
  ASSIGN_OR_RETURN(
      const int b,
      ParseHexIntArg(*b_arg, "--tile-b", 0, zelda3::kNumTile16Individual - 1));
  if (a == b) {
    return absl::InvalidArgumentError("--tile-a and --tile-b must differ");
  }
  if (const auto m = parser.GetString("mode"); m.has_value() && !m->empty()) {
    RETURN_IF_ERROR(ParseSwapModeArg(*m).status());
  }
  const std::string scope_str = parser.GetString("scope").value_or("world");
  ASSIGN_OR_RETURN(const auto scope, ParseSwapScopeArg(scope_str));
  if (scope == zelda3::Tile16SwapScope::kSingleMap) {
    const auto map_arg = parser.GetString("map");
    if (!map_arg.has_value() || map_arg->empty()) {
      return absl::InvalidArgumentError("--scope=map requires --map <hex>");
    }
    RETURN_IF_ERROR(
        ParseHexIntArg(*map_arg, "--map", 0, zelda3::kExpandedMapCount - 1)
            .status());
  }
  if (const auto w = parser.GetString("world"); w.has_value() && !w->empty()) {
    RETURN_IF_ERROR(ParseWorldArg(*w, /*allow_all=*/false).status());
  }
  return absl::OkStatus();
}

absl::Status OverworldTile16SwapCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  ASSIGN_OR_RETURN(const int tile_a,
                   ParseHexIntArg(*parser.GetString("tile-a"), "--tile-a", 0,
                                  zelda3::kNumTile16Individual - 1));
  ASSIGN_OR_RETURN(const int tile_b,
                   ParseHexIntArg(*parser.GetString("tile-b"), "--tile-b", 0,
                                  zelda3::kNumTile16Individual - 1));
  ASSIGN_OR_RETURN(
      const auto mode,
      ParseSwapModeArg(parser.GetString("mode").value_or("swap-both")));
  ASSIGN_OR_RETURN(
      const auto scope,
      ParseSwapScopeArg(parser.GetString("scope").value_or("world")));

  int target_world = 0;
  if (const auto w = parser.GetString("world"); w.has_value() && !w->empty()) {
    ASSIGN_OR_RETURN(const auto parsed_w,
                     ParseWorldArg(*w, /*allow_all=*/false));
    target_world = parsed_w.value_or(0);
  }
  int target_map = 0;
  if (const auto m = parser.GetString("map"); m.has_value() && !m->empty()) {
    ASSIGN_OR_RETURN(target_map, ParseHexIntArg(*m, "--map", 0,
                                                zelda3::kExpandedMapCount - 1));
    target_world = zelda3::WorldForOverworldMap(target_map);
  }

  const bool do_write = parser.HasFlag("write");
  const bool force = parser.HasFlag("force");
  const bool allow_pinned = parser.HasFlag("allow-pinned") || force;

  zelda3::Overworld overworld(rom);
  RETURN_IF_ERROR(overworld.Load(rom));

  std::optional<zelda3::Tile16Catalog> catalog;
  std::map<uint16_t, std::set<std::string>> pins;
  RETURN_IF_ERROR(
      LoadOptionalCatalogAndPins(*rom, project_, parser, &catalog, &pins));

  zelda3::Tile16SwapRequest req;
  req.tile_a = static_cast<uint16_t>(tile_a);
  req.tile_b = static_cast<uint16_t>(tile_b);
  req.mode = mode;
  req.scope = scope;
  req.target_world = target_world;
  req.target_map_id = target_map;
  req.reject_hazard_target = parser.HasFlag("reject-hazard-target");
  if (parser.HasFlag("maps") || parser.GetString("maps").has_value()) {
    const auto maps = parser.GetString("maps").value_or("");
    if (maps.empty() || maps.back() == ',' ||
        parser.GetString("map").has_value()) {
      return absl::InvalidArgumentError("Use --maps=0x60,0x61 without --map");
    }
    req.selected_maps.emplace();
    std::istringstream stream(maps);
    std::string token;
    while (std::getline(stream, token, ',')) {
      ASSIGN_OR_RETURN(
          const int id,
          ParseHexIntArg(token, "--maps", 0, zelda3::kExpandedMapCount - 1));
      req.selected_maps->insert(id);
    }
  }
  req.clear_source_on_relocate = parser.HasFlag("clear-source");
  req.allow_pinned = allow_pinned;
  req.allow_overwrite_used_target = force;
  req.catalog = catalog.has_value() ? &*catalog : nullptr;
  req.external_pins = std::move(pins);

  ASSIGN_OR_RETURN(const auto preview,
                   zelda3::PreviewTile16Swap(overworld, req));

  formatter.AddField("dry_run", !do_write);
  formatter.AddField("mode", zelda3::Tile16SwapModeName(preview.mode));
  formatter.AddField("scope", zelda3::Tile16SwapScopeName(preview.scope));
  formatter.AddField("tile_a", HexTile(preview.tile_a));
  formatter.AddField("tile_b", HexTile(preview.tile_b));
  formatter.AddField("target_world_bank", preview.target_world_bank);
  formatter.AddField("target_bank_label", preview.target_bank_label);
  formatter.AddField("modifies_definitions", preview.modifies_definitions);
  formatter.AddField("modifies_map_cells", preview.modifies_map_cells);
  formatter.AddField("affected_a_cells", preview.affected_a_cells);
  formatter.AddField("affected_b_cells", preview.affected_b_cells);
  formatter.AddField("total_affected_cells", preview.total_affected_cells);
  formatter.AddField("affected_map_count",
                     static_cast<int>(preview.affected_maps.size()));
  formatter.AddField("tile_a_pinned", preview.tile_a_pinned);
  formatter.AddField("tile_b_pinned", preview.tile_b_pinned);
  formatter.AddField("tile_a_hazard_64", preview.tile_a_hazard_64);
  formatter.AddField("tile_b_hazard_64", preview.tile_b_hazard_64);
  formatter.AddField("tile_a_hazard_65", preview.tile_a_hazard_65);
  formatter.AddField("tile_b_hazard_65", preview.tile_b_hazard_65);
  formatter.AddField("requires_force", preview.requires_force);

  formatter.BeginArray("warnings");
  for (const auto& w : preview.warnings) {
    formatter.AddArrayItem(w);
  }
  formatter.EndArray();

  formatter.BeginArray("affected_maps");
  for (const auto& [map_id, count] : preview.affected_maps) {
    formatter.BeginObject();
    formatter.AddField("map", HexMap(map_id));
    formatter.AddField("changed_cells", count);
    formatter.EndObject();
  }
  formatter.EndArray();

  if (preview.has_pin_warning && !allow_pinned) {
    formatter.AddField("written", false);
    return absl::FailedPreconditionError(
        "Refused: operation mutates a pinned or event-overlay Tile16 "
        "(pass --allow-pinned to override)");
  }

  if (!do_write) {
    formatter.AddField("written", false);
    return absl::OkStatus();
  }

  // Same guard as the other overworld writers: never write a ROM inside an
  // Oracle of Secrets checkout unless the caller opts in explicitly.
  const std::string dest_path =
      parser.GetString("output").value_or(rom->filename());
  if (!dest_path.empty() && !parser.HasFlag("allow-project-rom") &&
      IsOracleProjectRomPath(std::filesystem::path(dest_path))) {
    return absl::PermissionDeniedError(absl::StrFormat(
        "Refusing --write to %s: it is inside an Oracle of Secrets checkout. "
        "Write a copy with --output, or pass --allow-project-rom "
        "deliberately.",
        dest_path));
  }

  ASSIGN_OR_RETURN(const auto undo_record,
                   zelda3::ApplyTile16Swap(&overworld, req));

  // Persist changes using either native terrain path or conventional save path.
  const auto lyra_layout = rom->InspectLyraLayout();
  if (rom::IsNativeSpecialOverworldLayout(lyra_layout)) {
    RETURN_IF_ERROR(SaveTile16Terrain(overworld));
  } else {
    ScopedRomTransaction tx(*rom);
    if (preview.modifies_definitions) {
      if (overworld.expanded_tile16()) {
        RETURN_IF_ERROR(overworld.SaveMap16Expanded());
      } else {
        RETURN_IF_ERROR(overworld.SaveMap16Tiles());
      }
    }
    if (preview.modifies_map_cells && !undo_record.cell_changes.empty()) {
      RETURN_IF_ERROR(overworld.CreateTile32Tilemap());
      if (overworld.expanded_tile32()) {
        RETURN_IF_ERROR(overworld.SaveMap32Expanded());
      } else {
        RETURN_IF_ERROR(overworld.SaveMap32Tiles());
      }
      RETURN_IF_ERROR(overworld.SaveOverworldMaps());
    }
    tx.Commit();
  }

  if (!dest_path.empty()) {
    // A strict backup protects the file being replaced (none is made for a
    // new --output path), and the reopened file must match the image.
    Rom::SaveSettings settings;
    settings.filename = dest_path;
    settings.require_backup = true;
    RETURN_IF_ERROR(rom->SaveToFile(settings));
    formatter.AddField("output_file", dest_path);
    Rom reopened;
    RETURN_IF_ERROR(reopened.LoadFromFile(dest_path));
    if (reopened.vector() != rom->vector()) {
      return absl::DataLossError(
          "Saved ROM file differs from the swapped image");
    }
    formatter.AddField("verified_reload", true);
  }
  formatter.AddField("written", true);
  formatter.AddField("summary", undo_record.description);
  return absl::OkStatus();
}

// =============================================================================
// OverworldTile16WorkspaceCommandHandler
// =============================================================================

absl::Status OverworldTile16WorkspaceCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (const auto map = parser.GetString("map");
      map.has_value() && !map->empty()) {
    RETURN_IF_ERROR(
        ParseHexIntArg(*map, "--map", 0, zelda3::kExpandedMapCount - 1)
            .status());
  }
  if (const auto lim = parser.GetString("limit");
      lim.has_value() && !lim->empty()) {
    int n = 0;
    if (!absl::SimpleAtoi(*lim, &n) || n < 0) {
      return absl::InvalidArgumentError("--limit must be >= 0");
    }
  }
  return absl::OkStatus();
}

absl::Status OverworldTile16WorkspaceCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  std::optional<int> map_filter;
  if (const auto m = parser.GetString("map"); m.has_value() && !m->empty()) {
    ASSIGN_OR_RETURN(map_filter, ParseHexIntArg(*m, "--map", 0,
                                                zelda3::kExpandedMapCount - 1));
  }
  std::optional<int> world_filter;
  if (const auto w = parser.GetString("world"); w.has_value() && !w->empty()) {
    ASSIGN_OR_RETURN(world_filter, ParseWorldArg(*w, /*allow_all=*/false));
  }
  int limit = 128;
  if (const auto lim = parser.GetString("limit");
      lim.has_value() && !lim->empty()) {
    (void)absl::SimpleAtoi(*lim, &limit);
  }

  zelda3::Overworld overworld(rom);
  RETURN_IF_ERROR(overworld.Load(rom));

  std::optional<zelda3::Tile16Catalog> catalog;
  std::map<uint16_t, std::set<std::string>> pins;
  RETURN_IF_ERROR(
      LoadOptionalCatalogAndPins(*rom, project_, parser, &catalog, &pins));

  std::map<int, core::TerrainTileAnnotation> terrain_index;
  std::optional<core::TerrainCatalog> terrain_catalog;
  std::string terrain_path;
  if (const auto override_path = parser.GetString("terrain-catalog");
      override_path.has_value() && !override_path->empty()) {
    terrain_path = *override_path;
  } else if (project_ != nullptr && !project_->terrain_catalog_file.empty()) {
    terrain_path = project_->GetAbsolutePath(project_->terrain_catalog_file);
  }
  if (!terrain_path.empty()) {
    if (auto loaded = core::TerrainCatalog::LoadFromFile(terrain_path);
        loaded.ok()) {
      terrain_catalog = std::move(*loaded);
      terrain_index = terrain_catalog->IndexByTileId();
    }
  }

  zelda3::Tile16InventoryBuildOptions build_opts;
  build_opts.target_world = map_filter.has_value()
                                ? zelda3::WorldForOverworldMap(*map_filter)
                                : world_filter.value_or(0);
  build_opts.selected_map_id = map_filter;
  build_opts.catalog = catalog.has_value() ? &*catalog : nullptr;
  build_opts.external_pins = pins;
  build_opts.terrain_by_tile = terrain_index.empty() ? nullptr : &terrain_index;

  ASSIGN_OR_RETURN(auto report,
                   zelda3::BuildTile16Inventory(overworld, build_opts));

  if (map_filter.has_value()) {
    zelda3::Tile16ReuseAuditOptions reuse_opts;
    reuse_opts.map_id = *map_filter;
    for (const auto& [id, sources] : pins) {
      (void)sources;
      reuse_opts.protected_ids.insert(id);
    }
    if (auto reuse =
            zelda3::AnalyzeOverworldMapTile16Reuse(overworld, reuse_opts);
        reuse.ok()) {
      std::vector<zelda3::Tile16DuplicateGroupSummary> summaries;
      for (const auto& group : reuse->duplicate_groups) {
        zelda3::Tile16DuplicateGroupSummary summary;
        summary.canonical_id = group.canonical_id;
        summary.same_tile_types = group.same_tile_types;
        summary.member_ids = group.member_ids;
        summary.retireable_ids = group.retireable_ids;
        summaries.push_back(std::move(summary));
      }
      zelda3::AttachTile16DuplicateSummaries(&report, std::move(summaries));
    }
  }

  formatter.AddField("command", "overworld-tile16-workspace");
  formatter.AddField("active_bank", report.active_bank_label);
  formatter.AddField("target_world", report.target_world);
  if (map_filter.has_value()) {
    formatter.AddField("map_id", HexMap(*map_filter));
  }
  formatter.AddField("oost_present", report.oost_present);
  formatter.AddField("oost_world1_active", report.oost_world1_active);
  formatter.AddField("oost_world2_active", report.oost_world2_active);
  formatter.AddField("total_tiles", report.total_tiles);
  formatter.AddField("used_tiles", report.used_tiles);
  formatter.AddField("unused_tiles", report.unused_tiles);
  formatter.AddField("single_use_tiles", report.single_use_tiles);
  formatter.AddField("pinned_tiles", report.pinned_tiles);
  formatter.AddField("catalog_loaded", report.catalog_loaded);
  formatter.AddField("terrain_catalog_loaded", report.terrain_catalog_loaded);
  formatter.AddField("terrain_matched_tiles", report.terrain_matched_tiles);
  if (!terrain_path.empty()) {
    formatter.AddField("terrain_catalog_path", terrain_path);
  }

  formatter.BeginObject("categories");
  for (const auto& [cat, count] : report.category_counts) {
    formatter.AddField(cat, count);
  }
  formatter.EndObject();
  formatter.BeginObject("material_tags");
  for (const auto& [tag, count] : report.material_tag_counts) {
    formatter.AddField(tag, count);
  }
  formatter.EndObject();

  // Free Tile16 / CHR pressure from abstraction catalog (best-effort).
  if (auto abs_cat = zelda3::BuildTileAbstractionCatalog(overworld);
      abs_cat.ok()) {
    int free_tile16 = 0;
    for (const auto& entry : abs_cat->tile16_entries) {
      if (entry.status == zelda3::Tile16UsageStatus::kFree) {
        ++free_tile16;
      }
    }
    formatter.AddField("free_tile16_ids", free_tile16);
    formatter.AddField("tile32_free_capacity",
                       abs_cat->tile32_pool.free_capacity);
    int free_chr = 0;
    for (const auto& sheet : abs_cat->loaded_sheets) {
      free_chr += static_cast<int>(sheet.unused_chrs_on_loaded_sheets.size());
    }
    formatter.AddField("free_chr_on_loaded_sheets", free_chr);
  }

  formatter.BeginArray("duplicate_groups");
  for (const auto& group : report.duplicate_groups) {
    formatter.BeginObject();
    formatter.AddField("canonical_id", HexTile(group.canonical_id));
    formatter.AddField("same_tile_types", group.same_tile_types);
    formatter.BeginArray("member_ids");
    for (uint16_t id : group.member_ids) {
      formatter.AddArrayItem(HexTile(id));
    }
    formatter.EndArray();
    formatter.BeginArray("retireable_ids");
    for (uint16_t id : group.retireable_ids) {
      formatter.AddArrayItem(HexTile(id));
    }
    formatter.EndArray();
    formatter.EndObject();
  }
  formatter.EndArray();

  zelda3::Tile16InventoryQuery query;
  query.scope = map_filter.has_value()
                    ? zelda3::Tile16InventoryScope::kSelectedMap
                    : zelda3::Tile16InventoryScope::kGlobal;
  query.sort = zelda3::Tile16InventorySort::kTileIdAsc;
  const auto matched = zelda3::FilterAndSortTile16Inventory(report, query);
  const size_t emit_count =
      (limit > 0) ? std::min(matched.size(), static_cast<size_t>(limit))
                  : matched.size();
  formatter.AddField("labeled_tile_limit", limit);
  formatter.AddField("labeled_tile_count", static_cast<int>(emit_count));
  formatter.BeginArray("tiles");
  for (size_t i = 0; i < emit_count; ++i) {
    const auto& e = report.entries[matched[i]];
    if (!e.has_terrain && e.material_tags.empty() && !e.from_catalog &&
        !e.in_duplicate_group) {
      continue;
    }
    formatter.BeginObject();
    formatter.AddField("tile16", HexTile(e.tile_id));
    formatter.AddField("label", e.label);
    formatter.AddField("category", e.category);
    formatter.AddField("count", e.CountForScope(query.scope));
    if (!e.material_tags.empty()) {
      formatter.BeginArray("material_tags");
      for (const auto& tag : e.material_tags) {
        formatter.AddArrayItem(tag);
      }
      formatter.EndArray();
    }
    if (e.has_terrain) {
      formatter.AddField("terrain_entry_id", e.terrain.entry_id);
      formatter.AddField("terrain_review_state", e.terrain.review_state);
    }
    formatter.AddField("in_duplicate_group", e.in_duplicate_group);
    if (e.in_duplicate_group) {
      formatter.AddField("duplicate_canonical_id",
                         HexTile(e.duplicate_canonical_id));
      formatter.AddField("is_retireable_duplicate", e.is_retireable_duplicate);
      formatter.AddField("duplicate_same_tile_types",
                         e.duplicate_same_tile_types);
    }
    formatter.EndObject();
  }
  formatter.EndArray();

  const bool include_biome = parser.HasFlag("include-biome") ||
                             (parser.GetString("biome-catalog").has_value() &&
                              !parser.GetString("biome-catalog")->empty());
  if (include_biome) {
    std::string biome_path;
    if (const auto p = parser.GetString("biome-catalog");
        p.has_value() && !p->empty()) {
      biome_path = *p;
    } else if (project_ != nullptr && !project_->code_folder.empty()) {
      biome_path = (std::filesystem::path(
                        project_->GetAbsolutePath(project_->code_folder)) /
                    "Data" / "overworld" / "lyra_biome_catalog.json")
                       .string();
    }
    formatter.AddField("biome_catalog_path", biome_path);
    std::error_code ec;
    if (!biome_path.empty() && std::filesystem::exists(biome_path, ec) && !ec) {
      std::ifstream in(biome_path);
      if (in) {
        std::ostringstream ss;
        ss << in.rdbuf();
        auto j = nlohmann::json::parse(ss.str(), nullptr, false);
        if (!j.is_discarded() && j.is_object()) {
          formatter.BeginArray("biome_ids");
          if (j.contains("biomes") && j["biomes"].is_object()) {
            for (auto it = j["biomes"].begin(); it != j["biomes"].end(); ++it) {
              formatter.AddArrayItem(it.key());
            }
          }
          formatter.EndArray();
          formatter.AddField("biome_catalog_loaded", true);
        } else {
          formatter.AddField("biome_catalog_loaded", false);
        }
      }
    } else {
      formatter.AddField("biome_catalog_loaded", false);
    }
  }

  const bool include_scratch = parser.HasFlag("include-scratch") ||
                               (parser.GetString("scratch").has_value() &&
                                !parser.GetString("scratch")->empty());
  if (include_scratch) {
    const std::string scratch_path = parser.GetString("scratch").value_or("");
    formatter.AddField("scratch_path", scratch_path);
    if (!scratch_path.empty()) {
      zelda3::ScratchWorkspace ws;
      if (auto st = ws.Load(scratch_path); st.ok()) {
        formatter.AddField("scratch_loaded", true);
        formatter.BeginArray("scratch_pages");
        for (const auto& page : ws.state().pages) {
          formatter.BeginObject();
          formatter.AddField("id", static_cast<int>(page.id));
          formatter.AddField("name", page.name);
          formatter.AddField("category", page.category);
          if (!page.biome_id.empty()) {
            formatter.AddField("biome_id", page.biome_id);
          }
          formatter.AddField("width", page.width);
          formatter.AddField("height", page.height);
          formatter.AddField("source_map", page.source_map);
          formatter.BeginArray("tags");
          for (const auto& tag : page.tags) {
            formatter.AddArrayItem(tag);
          }
          formatter.EndArray();
          std::vector<uint16_t> tile_ids;
          for (int y = 0; y < page.height; ++y) {
            for (int x = 0; x < page.width; ++x) {
              const int cell = page.tile_data[x][y];
              if (cell >= 0) {
                tile_ids.push_back(static_cast<uint16_t>(cell));
              }
            }
          }
          std::sort(tile_ids.begin(), tile_ids.end());
          tile_ids.erase(std::unique(tile_ids.begin(), tile_ids.end()),
                         tile_ids.end());
          formatter.BeginArray("tile_ids");
          for (uint16_t id : tile_ids) {
            formatter.AddArrayItem(HexTile(id));
          }
          formatter.EndArray();
          formatter.EndObject();
        }
        formatter.EndArray();
      } else {
        formatter.AddField("scratch_loaded", false);
        formatter.AddField("scratch_error", std::string(st.message()));
      }
    } else {
      formatter.AddField("scratch_loaded", false);
    }
  }

  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
