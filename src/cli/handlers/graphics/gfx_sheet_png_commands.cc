#include "cli/handlers/graphics/gfx_sheet_png_commands.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/gfx/types/graphics_sheet_constants.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_tile.h"
#include "app/service/project_render_data.h"
#include "cli/service/resources/review_png.h"
#include "core/catalog_placement.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/gfx_sheet_source.h"
#include "core/gfx_sheet_source_import.h"
#include "core/project.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "rom/rom_diff.h"
#include "util/hex.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_consumers.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/gfx_sheet_png.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/resource_labels.h"

namespace yaze {
namespace cli {
namespace {

absl::StatusOr<int> ParseNumber(absl::string_view text, const char* what) {
  text = absl::StripAsciiWhitespace(text);
  // yaze::util::ParseHexString instead of absl::SimpleHexAtoi: Ubuntu 22.04's
  // system Abseil (20210324) predates SimpleHexAtoi.
  const bool hex = absl::StartsWith(text, "0x") ||
                   absl::StartsWith(text, "0X") || absl::StartsWith(text, "$");
  int value = 0;
  const bool ok = hex ? yaze::util::ParseHexString(text, &value)
                      : absl::SimpleAtoi(text, &value);
  if (!ok) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s '%s' is not a number", what, std::string(text)));
  }
  return value;
}

absl::StatusOr<uint16_t> ParseSheetFlag(const resources::ArgumentParser& parser,
                                        const char* flag_name) {
  auto text = parser.GetString(flag_name);
  if (!text.has_value()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--%s is required", flag_name));
  }
  const std::string label = absl::StrFormat("--%s", flag_name);
  ASSIGN_OR_RETURN(int sheet, ParseNumber(*text, label.c_str()));
  if (sheet < 0 || sheet >= static_cast<int>(gfx::kGraphicsSheetCapacity)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--%s must be 0-%zu (0x00-0x%02zX)", flag_name,
        gfx::kGraphicsSheetCapacity - 1, gfx::kGraphicsSheetCapacity - 1));
  }
  if (zelda3::GetGfxSheetStorageKind(static_cast<uint16_t>(sheet)) ==
      zelda3::GfxSheetStorageKind::kCompressed2bpp) {
    return absl::UnimplementedError(
        "2bpp sheets (113, 114, 218+) are not supported");
  }
  return static_cast<uint16_t>(sheet);
}

absl::StatusOr<uint16_t> ParseSheet(const resources::ArgumentParser& parser) {
  return ParseSheetFlag(parser, "sheet");
}

absl::StatusOr<std::optional<zelda3::GfxSheetWindowWorld>> ParseOptionalWorld(
    const resources::ArgumentParser& parser) {
  auto text = parser.GetString("world");
  if (!text.has_value()) {
    return std::optional<zelda3::GfxSheetWindowWorld>{std::nullopt};
  }
  ASSIGN_OR_RETURN(auto world, zelda3::ParseGfxSheetWindowWorld(*text));
  return std::optional<zelda3::GfxSheetWindowWorld>{world};
}

absl::StatusOr<std::optional<zelda3::GfxSheetWindowWorld>>
ParseOptionalWorldFlag(const resources::ArgumentParser& parser,
                       const char* flag_name) {
  if (auto text = parser.GetString(flag_name); text.has_value()) {
    ASSIGN_OR_RETURN(auto world, zelda3::ParseGfxSheetWindowWorld(*text));
    return std::optional<zelda3::GfxSheetWindowWorld>{world};
  }
  return ParseOptionalWorld(parser);
}

absl::StatusOr<std::vector<int>> ParseCharList(absl::string_view text,
                                               const char* flag_name) {
  std::vector<int> chars;
  for (absl::string_view part : absl::StrSplit(text, ',')) {
    part = absl::StripAsciiWhitespace(part);
    if (part.empty()) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Empty char entry in %s", flag_name));
    }
    ASSIGN_OR_RETURN(const int ch, ParseNumber(part, flag_name));
    if (ch < 0 || ch >= 64) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s char 0x%02X is out of range (0x00-0x3F)", flag_name, ch));
    }
    chars.push_back(ch);
  }
  if (chars.empty()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("%s requires at least one char index", flag_name));
  }
  return chars;
}

absl::StatusOr<std::vector<std::pair<int, int>>> ParseIndexMap(
    absl::string_view text) {
  std::vector<std::pair<int, int>> mappings;
  for (absl::string_view entry : absl::StrSplit(text, ',')) {
    entry = absl::StripAsciiWhitespace(entry);
    if (entry.empty()) {
      return absl::InvalidArgumentError("Empty entry in --index-map");
    }
    std::vector<absl::string_view> pair;
    if (absl::StrContains(entry, "->")) {
      pair = absl::StrSplit(entry, "->");
    } else if (absl::StrContains(entry, ':')) {
      pair = absl::StrSplit(entry, ':');
    } else {
      pair = absl::StrSplit(entry, '=');
    }
    if (pair.size() != 2) {
      return absl::InvalidArgumentError(
          absl::StrFormat("--index-map entry '%s' must have form <src>:<dst>",
                          std::string(entry)));
    }
    ASSIGN_OR_RETURN(const int src, ParseNumber(pair[0], "--index-map src"));
    ASSIGN_OR_RETURN(const int dst, ParseNumber(pair[1], "--index-map dst"));
    mappings.emplace_back(src, dst);
  }
  return mappings;
}

absl::StatusOr<std::optional<zelda3::GfxSheetWindowLayout>>
ValidateWindowSheetSelection(const Rom& rom, uint16_t sheet,
                             std::optional<zelda3::GfxSheetWindowWorld> world,
                             bool require_world_in_window) {
  ASSIGN_OR_RETURN(const auto window, zelda3::ResolveGfxSheetWindowLayout(rom));
  if (!window.has_value()) {
    if (world.has_value()) {
      return absl::FailedPreconditionError(
          "ROM has no per-world graphics sheet window header at $0F:FED0 "
          "(PC 0x07FED0)");
    }
    const size_t usable_sheets = zelda3::ResolveUsableGfxSheetCount(rom);
    if (sheet >= usable_sheets) {
      if (usable_sheets == zelda3::kGfxSheetCount) {
        return absl::InvalidArgumentError("--sheet must be 0-222");
      }
      return absl::InvalidArgumentError(
          absl::StrFormat("--sheet must be 0-%zu (0x00-0x%02zX)",
                          usable_sheets - 1, usable_sheets - 1));
    }
    return window;
  }
  if (world.has_value() && !window->ContainsSheet(sheet)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "--world only applies to per-world window sheets 0x%02X-0x%02X; "
        "sheet 0x%02X is global",
        window->window_base,
        static_cast<uint16_t>(window->window_base) + window->window_count - 1,
        sheet));
  }
  if (require_world_in_window && window->ContainsSheet(sheet) &&
      !world.has_value()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Sheet 0x%02X is in the per-world window (0x%02X-0x%02X); pass "
        "--world <lw|dw|special|dungeon>",
        sheet, window->window_base,
        static_cast<uint16_t>(window->window_base) + window->window_count - 1));
  }
  return window;
}

absl::StatusOr<int> ParseIntArg(const resources::ArgumentParser& parser,
                                const char* name, int fallback) {
  auto text = parser.GetString(name);
  if (!text.has_value()) {
    return fallback;
  }
  return ParseNumber(*text, name);
}

// ow-area:<map>:<row>[:<slot>|low|high] -- the composed BG palette of an
// overworld area (project address overrides and palette layout included), row
// 0-7. The half follows the BG slot that loads `sheet` on that map, unless a
// slot or half is given (a sheet the map does not load yet).
absl::StatusOr<zelda3::SheetPalette> ResolveOverworldAreaPalette(
    Rom& rom, const std::string& spec, int sheet,
    const project::YazeProject* project, nlohmann::json* context) {
  const std::vector<std::string> parts = absl::StrSplit(spec, ':');
  if (parts.size() != 3 && parts.size() != 4) {
    return absl::InvalidArgumentError(
        "Overworld palettes are ow-area:<map>:<row>[:<slot>|low|high]");
  }
  ASSIGN_OR_RETURN(const int requested, ParseNumber(parts[1], "map"));
  ASSIGN_OR_RETURN(const int row, ParseNumber(parts[2], "row"));
  if (row < 0 || row > 7) {
    return absl::InvalidArgumentError("ow-area row must be 0-7 (BG rows)");
  }
  // Without a project the legacy palette layout is used: a native/expanded
  // overworld ROM's palettes (extended aux records, palette-set rows, address
  // overrides from its hack manifest) would resolve to the wrong colors.
  std::string no_project_warning;
  if (project == nullptr) {
    if (rom.InspectLyraLayout().presence != rom::LyraLayoutPresence::kAbsent) {
      return absl::FailedPreconditionError(
          "ow-area palettes on a native/expanded overworld ROM need "
          "--project-context <project.yaze>: its palette layout and hack "
          "manifest address overrides are not applied without it");
    }
    no_project_warning =
        "resolved without --project-context: hack manifest palette "
        "extensions (expanded aux palettes, palette-set rows) and address "
        "overrides are not applied; pass --project-context for a project ROM";
  }
  auto data = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(app::service::LoadProjectRenderGameData(rom, project, *data));
  auto ow = std::make_unique<zelda3::Overworld>(&rom, data.get());
  RETURN_IF_ERROR(ow->Load(&rom));
  if (requested < 0 || requested >= ow->materialized_map_count()) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Map 0x%02X was not materialized by the overworld loader", requested));
  }
  const int parent = ow->overworld_map(requested)->parent();
  RETURN_IF_ERROR(ow->EnsureMapBuilt(parent));
  if (requested != parent) {
    RETURN_IF_ERROR(ow->EnsureMapBuilt(requested));
  }
  const auto* map = ow->overworld_map(requested);
  const auto& cgram = map->current_palette();
  std::vector<int> slots_loading;
  for (int slot = 0; slot < 8; ++slot) {
    if (sheet >= 0 && map->static_graphics(slot) == sheet) {
      slots_loading.push_back(slot);
    }
  }
  bool high = false;
  std::string half_source;
  if (parts.size() == 4 && (parts[3] == "low" || parts[3] == "high")) {
    high = parts[3] == "high";
    half_source = "explicit";
  } else if (parts.size() == 4) {
    ASSIGN_OR_RETURN(const int slot, ParseNumber(parts[3], "slot"));
    if (slot < 0 || slot > 7) {
      return absl::InvalidArgumentError("ow-area slot must be 0-7");
    }
    high = zelda3::OverworldMap::SlotUsesHighPaletteHalf(slot);
    half_source = absl::StrFormat("slot %d", slot);
  } else {
    if (slots_loading.empty()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Map 0x%02X does not load sheet 0x%02X in BG slots 0-7; pass "
          "ow-area:<map>:<row>:<slot> or :low/:high for the half it will use",
          requested, sheet));
    }
    high = zelda3::OverworldMap::SlotUsesHighPaletteHalf(slots_loading[0]);
    for (int slot : slots_loading) {
      if (zelda3::OverworldMap::SlotUsesHighPaletteHalf(slot) != high) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "Map 0x%02X loads sheet 0x%02X in slots of both palette halves; "
            "pass :low or :high",
            requested, sheet));
      }
    }
    half_source = absl::StrFormat("slot %d", slots_loading[0]);
  }
  const int base = row * 16 + (high ? 8 : 0);
  if (cgram.size() < static_cast<size_t>(base + 8)) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Map 0x%02X palette resolved to %zu colors", requested, cgram.size()));
  }
  zelda3::SheetPalette palette;
  std::vector<int> cgram_indices;
  for (int i = 0; i < 8; ++i) {
    const auto rgb = gfx::ConvertSnesToRgb(cgram[base + i].snes());
    palette[i] = {static_cast<uint8_t>(rgb.red),
                  static_cast<uint8_t>(rgb.green),
                  static_cast<uint8_t>(rgb.blue)};
    cgram_indices.push_back(base + i);
  }
  if (context != nullptr) {
    *context = {{"map", requested},
                {"parent", parent},
                {"area_palette", map->area_palette()},
                {"main_palette", map->main_palette()},
                {"palette_row", row},
                {"palette_half", high ? "high" : "low"},
                {"half_from", half_source},
                {"slots_loading_sheet", slots_loading},
                {"raw_index_to_cgram", cgram_indices},
                {"colors_rgb", palette},
                {"transparent_index", 0},
                {"project_context", project != nullptr}};
    if (!no_project_warning.empty()) {
      (*context)["warning"] = no_project_warning;
    }
  }
  return palette;
}

absl::StatusOr<zelda3::SheetPalette> ResolvePalette(
    Rom& rom, const resources::ArgumentParser& parser, int sheet = -1,
    std::optional<zelda3::RoomSheetPaletteContext>* context = nullptr,
    const project::YazeProject* project = nullptr,
    nlohmann::json* ow_context = nullptr, const char* flag = "palette") {
  const std::string spec = parser.GetString(flag).value_or("gray");
  if (absl::StartsWith(spec, "ow-area:")) {
    return ResolveOverworldAreaPalette(rom, spec, sheet, project, ow_context);
  }
  if (spec == "gray") {
    return zelda3::GrayscaleSheetPalette();
  }
  if (absl::StartsWith(spec, "rgb:")) {
    std::vector<std::string> parts = absl::StrSplit(spec.substr(4), ',');
    if (parts.size() != 8) {
      return absl::InvalidArgumentError("rgb: palettes need 8 colors");
    }
    zelda3::SheetPalette palette;
    for (int i = 0; i < 8; ++i) {
      absl::string_view hex = absl::StripAsciiWhitespace(parts[i]);
      absl::ConsumePrefix(&hex, "#");
      uint32_t rgb = 0;
      if (hex.size() != 6 ||
          !std::all_of(hex.begin(), hex.end(),
                       [](unsigned char c) { return std::isxdigit(c) != 0; }) ||
          !yaze::util::ParseHexString(hex, &rgb)) {
        return absl::InvalidArgumentError("rgb: colors are #RRGGBB");
      }
      palette[i] = {static_cast<uint8_t>(rgb >> 16),
                    static_cast<uint8_t>(rgb >> 8), static_cast<uint8_t>(rgb)};
    }
    return palette;
  }
  if (absl::StartsWith(spec, "room-slot:")) {
    const std::vector<std::string> parts = absl::StrSplit(spec, ':');
    if (parts.size() != 4 || sheet < 0) {
      return absl::InvalidArgumentError(
          "room-slot:<room>:<slot>:<row> requires a single --sheet; use "
          "gfx-room-export --out-dir for per-slot room palettes");
    }
    ASSIGN_OR_RETURN(const int room, ParseNumber(parts[1], "room"));
    ASSIGN_OR_RETURN(const int slot, ParseNumber(parts[2], "slot"));
    ASSIGN_OR_RETURN(const int row, ParseNumber(parts[3], "row"));
    auto data_owner = std::make_unique<zelda3::GameData>();
    auto& data = *data_owner;
    zelda3::LoadOptions options;
    options.load_graphics = false;
    options.expand_rom = false;
    RETURN_IF_ERROR(zelda3::LoadGameData(rom, data, options));
    ASSIGN_OR_RETURN(auto resolved, zelda3::ResolveRoomSheetPalette(
                                        rom, data, room, slot, row));
    if (resolved.background.sheets[slot] != sheet) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Room 0x%03X slot %d loads sheet 0x%02X, not --sheet 0x%02X", room,
          slot, resolved.background.sheets[slot], sheet));
    }
    if (context != nullptr)
      *context = resolved;
    return resolved.colors;
  }
  const bool background = absl::StartsWith(spec, "room-bg:");
  if (background || absl::StartsWith(spec, "room-sprite:")) {
    std::vector<std::string> parts = absl::StrSplit(spec, ':');
    if (parts.size() != 3) {
      return absl::InvalidArgumentError(
          "Room palettes are room-bg:<room>:<row> or room-sprite:<room>:<row>");
    }
    ASSIGN_OR_RETURN(int room, ParseNumber(parts[1], "room"));
    ASSIGN_OR_RETURN(int row, ParseNumber(parts[2], "row"));
    auto data_owner = std::make_unique<zelda3::GameData>();
    auto& data = *data_owner;
    zelda3::LoadOptions options;
    options.load_graphics = false;
    options.expand_rom = false;
    RETURN_IF_ERROR(zelda3::LoadGameData(rom, data, options));
    return background ? zelda3::RoomBackgroundSheetPalette(rom, data, room, row)
                      : zelda3::RoomSpriteSheetPalette(
                            rom, data, room, row,
                            sheet >= 0 && zelda3::IsHighHalfSpriteSheet(sheet));
  }
  return absl::InvalidArgumentError("Unknown --palette " + spec);
}

std::string PaletteText(const zelda3::SheetPalette& palette) {
  return absl::StrJoin(palette, ",", [](std::string* out, const auto& color) {
    out->append(absl::StrFormat("#%02X%02X%02X", color[0], color[1], color[2]));
  });
}

nlohmann::json PaletteContextJson(
    const zelda3::RoomSheetPaletteContext& context) {
  using Source = zelda3::RoomMainBlocksetSource;
  const char* main_source = "zero_fallback";
  switch (context.main.source) {
    case Source::kExplicitPreview:
      main_source = "explicit_preview";
      break;
    case Source::kDirectDefault:
      main_source = "direct_default";
      break;
    case Source::kInferredDefault:
      main_source = "inferred_default";
      break;
    case Source::kHeaderFallback:
      main_source = "header_fallback";
      break;
    case Source::kZeroFallback:
      break;
  }
  using EntranceSource = zelda3::RoomEntranceSource;
  const char* entrance_source = "none";
  switch (context.entrance.source) {
    case EntranceSource::kDirect:
      entrance_source = "direct";
      break;
    case EntranceSource::kDungeonMap:
      entrance_source = "dungeon_map";
      break;
    case EntranceSource::kNeighbour:
      entrance_source = "neighbour";
      break;
    case EntranceSource::kNone:
      break;
  }
  return {{"room", context.background.room},
          {"slot", context.slot},
          {"sheet", context.background.sheets[context.slot]},
          {"main_blockset", context.main.main_blockset},
          {"main_source", main_source},
          {"room_blockset", context.background.header_blockset},
          {"sheet_source", context.background.from_room_blockset[context.slot]
                               ? "room_blockset"
                               : "main_blockset"},
          {"entrance_id", context.entrance.entrance_id},
          {"entrance_source", entrance_source},
          {"entrance_via_room", context.entrance.via_room},
          {"palette_row", context.row},
          {"palette_half", context.palette_offset == 8 ? "right" : "left"},
          {"raw_index_to_cgram", context.cgram_indices},
          {"colors_rgb", context.colors},
          {"transparent_index", 0},
          {"animation_overlay_included", false}};
}

// Check all output aliases before the first write, including symlinks and hard
// links. PNG/JSON destinations must not destroy each other or the source ROM.
absl::Status ValidateExportPaths(const Rom& rom,
                                 const std::vector<std::string>& outputs) {
  std::vector<std::string> seen;
  if (!rom.filename().empty())
    seen.push_back(rom.filename());
  for (const auto& path : outputs) {
    if (path.empty())
      return absl::InvalidArgumentError("Empty export path");
    std::error_code ec;
    const auto canonical = std::filesystem::weakly_canonical(path, ec);
    if (ec)
      return absl::InvalidArgumentError("Invalid export path: " + path);
    for (const auto& other : seen) {
      const bool equivalent = std::filesystem::equivalent(path, other, ec);
      ec.clear();
      const auto other_canonical = std::filesystem::weakly_canonical(other, ec);
      if (equivalent || (!ec && canonical == other_canonical)) {
        return absl::InvalidArgumentError(
            "Export destinations must differ from each other and the input "
            "ROM");
      }
    }
    seen.push_back(path);
  }
  return absl::OkStatus();
}

absl::Status WriteJson(const std::string& path, const nlohmann::json& value) {
  const std::string text = value.dump(2) + "\n";
  return util::WriteBinaryFile(path, {text.begin(), text.end()});
}

std::string RangeText(const std::vector<std::pair<int, int>>& ranges) {
  return absl::StrJoin(ranges, " ", [](std::string* out, const auto& range) {
    out->append(
        absl::StrFormat("0x%03X-0x%03X", range.first, range.second - 1));
  });
}

struct RoomContext {
  std::unique_ptr<zelda3::GameData> data = std::make_unique<zelda3::GameData>();
  zelda3::RoomBackgroundSet set;
  int row = 2;
  zelda3::SheetPalette palette;
};

absl::StatusOr<RoomContext> LoadRoomContext(
    Rom& rom, const resources::ArgumentParser& parser) {
  auto room_text = parser.GetString("room");
  if (!room_text.has_value()) {
    return absl::InvalidArgumentError("--room is required");
  }
  ASSIGN_OR_RETURN(const int room, ParseNumber(*room_text, "--room"));
  const int room_count = zelda3::ResolveRoomCount(rom.vector());
  if (room < 0 || room >= room_count) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--room must be 0x000-0x%03X", room_count - 1));
  }
  RoomContext context;
  ASSIGN_OR_RETURN(context.row, ParseIntArg(parser, "row", 2));
  zelda3::LoadOptions options;
  options.load_graphics = false;
  options.expand_rom = false;
  RETURN_IF_ERROR(zelda3::LoadGameData(rom, *context.data, options));
  const auto rooms = zelda3::CollectRoomGfx(rom);
  const auto header = rooms.find(room);
  if (header == rooms.end()) {
    return absl::DataLossError(
        absl::StrFormat("Room 0x%03X header is unreadable", room));
  }
  context.set = zelda3::ResolveRoomBackgroundSet(*context.data, room,
                                                 header->second.blockset);
  if (parser.GetString("palette").has_value()) {
    ASSIGN_OR_RETURN(context.palette, ResolvePalette(rom, parser));
  } else {
    ASSIGN_OR_RETURN(context.palette,
                     zelda3::RoomBackgroundSheetPalette(rom, *context.data,
                                                        room, context.row));
  }
  return context;
}

absl::Status ExportRoomBundle(Rom& rom, RoomContext& context,
                              const std::string& directory,
                              resources::OutputFormatter& formatter) {
  if (directory.empty())
    return absl::InvalidArgumentError("Empty --out-dir");
  // Resolve and encode every supported slot before creating any output. Each
  // PNG keeps raw indices 0-7 while carrying that slot's display palette.
  std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
  nlohmann::json manifest = {{"schema_version", 1},
                             {"room", context.set.room},
                             {"palette_row", context.row},
                             {"source_rom", rom.filename()},
                             {"slots", nlohmann::json::array()}};
  ASSIGN_OR_RETURN(const auto window, zelda3::ResolveGfxSheetWindowLayout(rom));
  const size_t usable_sheets = zelda3::ResolveUsableGfxSheetCount(rom);
  for (int slot = 0; slot < 8; ++slot) {
    ASSIGN_OR_RETURN(
        const auto palette_context,
        zelda3::ResolveRoomSheetPalette(rom, *context.data, context.set.room,
                                        slot, context.row));
    auto entry = PaletteContextJson(palette_context);
    const uint16_t sheet = context.set.sheets[slot];
    if (sheet >= usable_sheets ||
        zelda3::GetGfxSheetStorageKind(sheet) ==
            zelda3::GfxSheetStorageKind::kCompressed2bpp) {
      entry["status"] = "unsupported_sheet_format";
    } else {
      std::vector<uint8_t> raw;
      if (window.has_value()) {
        ASSIGN_OR_RETURN(raw, zelda3::ReadGfxSheetDataForWorld(
                                  rom, sheet, *window,
                                  zelda3::GfxSheetWindowWorld::kDungeon));
      } else {
        ASSIGN_OR_RETURN(
            raw,
            zelda3::ReadGfxSheetData(
                rom, sheet, zelda3::ResolveActiveGfxSheetTables(rom, sheet)));
      }
      ASSIGN_OR_RETURN(
          auto png, zelda3::ExportSheetBlocksPng(raw, palette_context.colors));
      const std::string name =
          absl::StrFormat("slot-%d-sheet-%02X.png", slot, sheet);
      entry["status"] = "exported";
      entry["png"] = name;
      entry["palette_spec"] = absl::StrFormat(
          "room-slot:0x%03X:%d:%d", context.set.room, slot, context.row);
      files.emplace_back(name, std::move(png));
    }
    manifest["slots"].push_back(std::move(entry));
  }
  std::error_code ec;
  if (!std::filesystem::create_directory(directory, ec)) {
    return absl::FailedPreconditionError(
        "--out-dir must be a new directory in an existing parent: " +
        directory + (ec ? " (" + ec.message() + ")" : ""));
  }
  auto write = [&]() -> absl::Status {
    for (const auto& [name, png] : files) {
      RETURN_IF_ERROR(util::WriteBinaryFile(
          (std::filesystem::path(directory) / name).string(), png));
    }
    return WriteJson(
        (std::filesystem::path(directory) / "manifest.json").string(),
        manifest);
  };
  const absl::Status status = write();
  if (!status.ok()) {
    // This invocation created the directory; never clean up a preexisting one.
    std::filesystem::remove_all(directory, ec);
    return status;
  }
  formatter.AddField("out_dir", directory);
  formatter.AddRawJsonField("manifest", manifest.dump());
  return absl::OkStatus();
}

std::string HexIds(const std::vector<int>& ids) {
  return absl::StrJoin(ids, " ", [](std::string* out, int id) {
    out->append(absl::StrFormat("%03X", id));
  });
}

std::string LocalTile8List(const std::vector<int>& changed_tiles) {
  return absl::StrJoin(changed_tiles, ",", [](std::string* out, int id) {
    out->append(absl::StrFormat("%02X", id));
  });
}

std::vector<std::string> DungeonUsageArgv(
    const Rom& rom, const project::YazeProject* project, uint16_t sheet,
    std::optional<zelda3::GfxSheetWindowWorld> world,
    const std::vector<int>& changed_tiles) {
  std::vector<std::string> argv = {
      "z3ed",         "dungeon-tile8-catalog",
      "--rom",        rom.filename(),
      "--sheet",      absl::StrFormat("0x%02X", sheet),
      "--tiles",      LocalTile8List(changed_tiles),
      "--format=json"};
  if (world.has_value()) {
    argv.push_back(absl::StrFormat("--world=%d", static_cast<int>(*world)));
  }
  if (project != nullptr && !project->filepath.empty()) {
    argv.insert(argv.end(), {"--project-context", project->filepath});
  }
  return argv;
}

// Which CGRAM columns a room-sprite: palette read for this sheet, or nullopt
// for other palette specs.
std::optional<std::string> SpritePaletteHalf(
    const resources::ArgumentParser& parser, uint16_t sheet) {
  if (!absl::StartsWith(parser.GetString("palette").value_or(""),
                        "room-sprite:")) {
    return std::nullopt;
  }
  return zelda3::IsHighHalfSpriteSheet(sheet) ? "high (columns 8-15)"
                                              : "low (columns 0-7)";
}

// Every group, overworld area and room that loads `sheet`, so a dry run shows
// who else sees the edit. Empty lists are left out.
absl::StatusOr<nlohmann::json> SheetSharedBy(
    Rom& rom, uint16_t sheet, const zelda3::GfxSheetInventoryOptions& options,
    bool* reserved) {
  const auto areas = zelda3::CollectOverworldAreaGfx(rom);
  const auto rooms = zelda3::CollectRoomGfx(rom);
  ASSIGN_OR_RETURN(const auto inventory,
                   zelda3::BuildGfxSheetInventory(rom, areas, rooms, options));
  if (sheet >= inventory.sheets.size()) {
    return absl::OutOfRangeError(absl::StrFormat("No sheet 0x%02X", sheet));
  }
  const auto& entry = inventory.sheets[sheet];
  *reserved = entry.reserved;
  nlohmann::json shared = nlohmann::json::object();
  const std::pair<const char*, const std::vector<int>*> lists[] = {
      {"main_blocksets", &entry.usage.main_blocksets},
      {"room_blocksets", &entry.usage.room_blocksets},
      {"ow_areas_static", &entry.usage.ow_areas_static},
      {"spritesets", &entry.usage.spritesets},
      {"ow_areas_sprite", &entry.usage.ow_areas_sprite},
      {"rooms_sprite", &entry.usage.rooms_sprite}};
  for (const auto& [key, ids] : lists) {
    if (!ids->empty())
      shared[key] = *ids;
  }
  return shared;
}

// These commands use the US graphics pointer tables; on a Japanese ROM they
// would read and write the wrong sheets.
absl::Status RequireUsGfxTables(const Rom& rom) {
  if (zelda3::UsesJapaneseGfxSheetTables(rom)) {
    return absl::FailedPreconditionError(
        "This ROM uses the Japanese graphics pointer tables (header byte "
        "$7FD9 = 0); the gfx commands support US-table ROMs only");
  }
  return absl::OkStatus();
}

// The write policy (graphics free space, reserved sheets, ASM-owned bytes)
// comes only from --project-context. --project and --manifest look right but
// were silently ignored, so a grown sheet was refused with "no graphics free
// space is registered" even though the manifest registers some.
absl::Status RejectUnreadProjectFlags(const resources::ArgumentParser& parser) {
  for (const char* flag : {"project", "manifest"}) {
    if (parser.GetString(flag).has_value()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--%s is not read here; pass --project-context <path.yaze> so the "
          "project's hack manifest (graphics_sheet_regions) sets where a "
          "grown sheet may move",
          flag));
    }
  }
  return absl::OkStatus();
}

constexpr char kNoProjectHint[] =
    "no --project-context given, so no hack manifest free space was used";

// A project source sheet (source_sprite_sheets.json) is the authoring truth
// for its ID: the ROM's compiled copy may be stale, and the $DF-$FE rows the
// source build owns have no pointer row in the ROM at all.
struct ProjectSourceSheet {
  std::vector<uint8_t> snes_3bpp;
  std::string path;
  bool is_global = false;
};
absl::StatusOr<std::optional<ProjectSourceSheet>> ReadProjectSourceSheet(
    const project::YazeProject* project, uint16_t sheet,
    std::optional<zelda3::GfxSheetWindowWorld> world) {
  if (project == nullptr || !core::GfxSheetSource::Selected(*project))
    return std::optional<ProjectSourceSheet>{};
  ASSIGN_OR_RETURN(auto source, core::GfxSheetSource::Load(*project));
  std::optional<uint8_t> window_world;
  if (world.has_value())
    window_world = static_cast<uint8_t>(*world);
  const auto* found = source.FindSheet(sheet, window_world);
  if (found == nullptr)
    return std::optional<ProjectSourceSheet>{};
  return std::optional<ProjectSourceSheet>(
      ProjectSourceSheet{gfx::IndexedToSnesSheet(found->pixels, 3), found->path,
                         found->is_global});
}

}  // namespace

absl::Status GfxCatalogPlaceCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (parser.HasFlag("write") || parser.GetString("output"))
    return absl::InvalidArgumentError("Catalog placement is preview only");
  return parser.RequireArgs({"catalog", "asset", "sheet", "first"});
}

absl::Status GfxCatalogPlaceCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (!rom || !rom->is_loaded())
    return absl::FailedPreconditionError("Load a destination ROM first");
  RETURN_IF_ERROR(RequireUsGfxTables(*rom));
  ASSIGN_OR_RETURN(const uint16_t sheet, ParseSheet(parser));
  ASSIGN_OR_RETURN(const auto world, ParseOptionalWorld(parser));
  const bool compare = parser.GetString("first") == "best";
  int first = 0;
  if (!compare) {
    ASSIGN_OR_RETURN(first, ParseIntArg(parser, "first", -1));
  }
  ASSIGN_OR_RETURN(const int scale, ParseIntArg(parser, "scale", 6));
  if (scale < 1 || scale > 8)
    return absl::InvalidArgumentError("Choose --scale=1..8");
  const auto catalog = *parser.GetString("catalog");
  const auto asset_id = *parser.GetString("asset");
  ASSIGN_OR_RETURN(const auto sources,
                   editor::LoadCatalogSheetSources(catalog));
  const auto source =
      std::find_if(sources.begin(), sources.end(), [&](const auto& row) {
        return (row.asset_id.empty() ? row.id : row.asset_id) == asset_id;
      });
  if (source == sources.end())
    return absl::NotFoundError("Catalog asset ID was not found");
  RETURN_IF_ERROR(editor::ValidateCatalogSourceForRomSheet(*source));
  ASSIGN_OR_RETURN(const auto asset,
                   editor::AssembleCatalogAsset(sources, asset_id));
  editor::CatalogArtRect crop{0, 0, asset.width, asset.height};
  if (auto spec = parser.GetString("crop")) {
    const std::vector<std::string> parts = absl::StrSplit(*spec, ',');
    if (parts.size() != 4 || !absl::SimpleAtoi(parts[0], &crop.x) ||
        !absl::SimpleAtoi(parts[1], &crop.y) ||
        !absl::SimpleAtoi(parts[2], &crop.width) ||
        !absl::SimpleAtoi(parts[3], &crop.height))
      return absl::InvalidArgumentError(
          "--crop expects decimal x,y,width,height in pixels");
  }

  ASSIGN_OR_RETURN(const auto bound,
                   ReadProjectSourceSheet(project_, sheet, world));
  std::vector<uint8_t> planar;
  if (bound) {
    planar = bound->snes_3bpp;
  } else {
    ASSIGN_OR_RETURN(const auto window,
                     ValidateWindowSheetSelection(
                         *rom, sheet, world, /*require_world_in_window=*/true));
    ASSIGN_OR_RETURN(
        planar,
        window.has_value()
            ? zelda3::ReadGfxSheetDataForWorld(*rom, sheet, *window, world)
            : zelda3::ReadGfxSheetData(
                  *rom, sheet,
                  zelda3::ResolveActiveGfxSheetTables(*rom, sheet)));
  }
  if (planar.size() != zelda3::kGfxSheet3bppBytes)
    return absl::FailedPreconditionError(
        "Destination needs a complete 3bpp sheet");
  const auto pixels = gfx::SnesTo8bppSheet(planar, 3);
  ASSIGN_OR_RETURN(
      const auto placement,
      compare
          ? core::CompareCatalogPositions(sheet, pixels, asset, crop)
          : core::PreviewCatalogPlacement(sheet, pixels, asset, crop, first));

  std::optional<zelda3::RoomSheetPaletteContext> context;
  nlohmann::json ow_context;
  ASSIGN_OR_RETURN(
      const auto palette,
      ResolvePalette(*rom, parser, sheet, &context, project_, &ow_context));
  auto options = core::BuildGfxSheetInventoryOptions(project_, world);
  options.window_world = world;
  ASSIGN_OR_RETURN(const auto areas,
                   zelda3::CollectOverworldAreaGfxChecked(*rom));
  ASSIGN_OR_RETURN(const auto inventory,
                   zelda3::BuildGfxSheetInventory(
                       *rom, areas, zelda3::CollectRoomGfx(*rom), options));
  if (sheet >= inventory.sheets.size())
    return absl::InvalidArgumentError(
        "Destination is outside the sheet inventory");
  const auto& entry = inventory.sheets[sheet];
  ASSIGN_OR_RETURN(const auto users,
                   zelda3::BuildGfxSheetConsumerReport(inventory, sheet));
  nlohmann::json reuse = nlohmann::json::array();
  for (const auto& ref : placement.reuse) {
    reuse.push_back({{"destination", ref.destination},
                     {"source", ref.source},
                     {"hflip", ref.hflip},
                     {"vflip", ref.vflip},
                     {"within_crop", ref.within_crop}});
  }
  const auto& copy = placement.copy;
  nlohmann::json report = {
      {"preview_only", true},
      {"catalog", catalog},
      {"asset", asset_id},
      {"credit", source->credit},
      {"game", source->game},
      {"source", source->source_origin},
      {"source_sha256", source->source_sha256},
      {"source_size", {asset.width, asset.height}},
      {"index_source", asset.is_rgba ? "quantized_from_rgba" : "indexed"},
      {"crop", {crop.x, crop.y, crop.width, crop.height}},
      {"sheet", sheet},
      {"first", placement.first},
      {"bpp", asset.bpp},
      {"selection", compare ? "minimize_occupied_changes" : "explicit"},
      {"indices_used_mask", placement.indices_used},
      {"destination_palette", palette},
      {"palette_changed", false},
      {"changed_tiles", copy.changed_tiles},
      {"changed_pixels", placement.changed_pixels},
      {"unchanged_tiles", placement.unchanged},
      {"occupied_tiles_changed", placement.occupied_changes},
      {"literal_planar_bytes_touched", copy.changed_tiles.size() * 24},
      {"additional_patterns_with_flips", placement.new_patterns},
      {"planar_bytes_with_reuse", placement.new_patterns * 24},
      {"reuse_candidates", reuse},
      {"areas_scanned", areas.size()},
      {"shared_domains", users.shared_sheet_domains},
      {"reserved", entry.reserved},
      {"engine_loaded", entry.engine_loaded},
      {"flagged", entry.flagged},
      {"reserved_blocks", entry.reserved_blocks},
      {"shared_pointers", entry.shares_pointer_with},
      {"usage",
       {{"static_maps", entry.usage.ow_areas_static},
        {"sprite_maps", entry.usage.ow_areas_sprite},
        {"sprite_rooms", entry.usage.rooms_sprite},
        {"room_blocksets", entry.usage.room_blocksets},
        {"main_blocksets", entry.usage.main_blocksets},
        {"spritesets", entry.usage.spritesets}}},
      {"note",
       "Literal indexed copy. Reuse needs a separate tilemap remap. Raw costs "
       "exclude compression, pointers and DMA. Usage is sheet-level and cannot "
       "approve allocation."}};
  if (bound)
    report["project_source"] = bound->path;
  if (!entry.error.empty())
    report["inventory_warning"] = entry.error;
  if (entry.stored_bytes)
    report["rom_stored_bytes_before"] = *entry.stored_bytes;
  if (world)
    report["world"] = std::string(zelda3::GfxSheetWindowWorldName(*world));
  if (context)
    report["room_context"] = PaletteContextJson(*context);
  if (!ow_context.is_null())
    report["palette_context"] = ow_context;
  if (source->is_mcgfx_entry) {
    const auto& box = source->source_bbox;
    report["source_bbox"] = {box.x, box.y, box.width, box.height};
    report["symmetry"] = source->symmetry_mode;
  }
  if (auto path = parser.GetString("png")) {
    RETURN_IF_ERROR(ValidateExportPaths(*rom, {*path}));
    std::error_code error;
    const auto type = std::filesystem::symlink_status(*path, error).type();
    if (type != std::filesystem::file_type::not_found ||
        std::filesystem::path(*path).extension() != ".png")
      return absl::InvalidArgumentError("Provide a new .png path");
    ASSIGN_OR_RETURN(const auto png,
                     zelda3::ExportSheetDiffPng(
                         planar, gfx::IndexedToSnesSheet(copy.after_pixels, 3),
                         palette, scale));
    RETURN_IF_ERROR(resources::WriteNewReviewPng(*path, png));
    report["png"] = *path;
    report["scale"] = scale;
  }
  for (const auto& [key, value] : report.items()) {
    if (formatter.IsJson())
      formatter.AddRawJsonField(key, value.dump());
    else
      formatter.AddField(key, value.dump());
  }
  return absl::OkStatus();
}

absl::Status GfxExportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return parser.RequireArgs({"sheet", "png"});
}

absl::Status GfxExportCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(RequireUsGfxTables(*rom));
  ASSIGN_OR_RETURN(const uint16_t sheet, ParseSheet(parser));
  ASSIGN_OR_RETURN(const auto world, ParseOptionalWorld(parser));
  ASSIGN_OR_RETURN(const int block, ParseIntArg(parser, "block", 0));
  ASSIGN_OR_RETURN(const int count, ParseIntArg(parser, "count", 16 - block));
  std::optional<zelda3::RoomSheetPaletteContext> context;
  nlohmann::json ow_context;
  ASSIGN_OR_RETURN(
      const auto palette,
      ResolvePalette(*rom, parser, sheet, &context, project_, &ow_context));
  const auto source_sheet = ReadProjectSourceSheet(project_, sheet, world);
  std::vector<uint8_t> data;
  std::string source_path;
  if (source_sheet.ok() && source_sheet->has_value()) {
    data = (*source_sheet)->snes_3bpp;
    source_path = (*source_sheet)->path;
  } else {
    // A broken source binding must not hide the ROM copy; report it only
    // when the ROM cannot supply the sheet either.
    const auto with_source_error = [&](const absl::Status& status) {
      if (source_sheet.ok())
        return status;
      return absl::Status(
          status.code(),
          absl::StrFormat("%s (project graphics source: %s)", status.message(),
                          source_sheet.status().message()));
    };
    const auto window_or = ValidateWindowSheetSelection(
        *rom, sheet, world, /*require_world_in_window=*/false);
    if (!window_or.ok())
      return with_source_error(window_or.status());
    const auto& window = *window_or;
    auto data_or =
        window.has_value()
            ? zelda3::ReadGfxSheetDataForWorld(*rom, sheet, *window, world)
            : zelda3::ReadGfxSheetData(
                  *rom, sheet,
                  zelda3::ResolveActiveGfxSheetTables(*rom, sheet));
    if (!data_or.ok()) {
      if (window.has_value() && window->ContainsSheet(sheet) &&
          !world.has_value() &&
          data_or.status().code() == absl::StatusCode::kNotFound) {
        return with_source_error(absl::NotFoundError(absl::StrFormat(
            "Sheet 0x%02X has an unclaimed global fallback row; pass --world "
            "<lw|dw|special|dungeon>",
            sheet)));
      }
      return with_source_error(data_or.status());
    }
    data = std::move(*data_or);
  }
  ASSIGN_OR_RETURN(const auto png,
                   zelda3::ExportSheetBlocksPng(data, palette, block, count));
  const std::string path = *parser.GetString("png");
  const auto json_path = parser.GetString("json");
  std::vector<std::string> outputs = {path};
  if (json_path.has_value())
    outputs.push_back(*json_path);
  RETURN_IF_ERROR(ValidateExportPaths(*rom, outputs));
  nlohmann::json metadata = {{"sheet", sheet},        {"png", path},
                             {"first_block", block},  {"block_count", count},
                             {"colors_rgb", palette}, {"transparent_index", 0}};
  if (world.has_value()) {
    metadata["world"] = std::string(zelda3::GfxSheetWindowWorldName(*world));
  }
  if (!source_path.empty())
    metadata["project_source"] = source_path;
  if (context.has_value())
    metadata["room_context"] = PaletteContextJson(*context);
  if (!ow_context.is_null())
    metadata["palette_context"] = ow_context;
  RETURN_IF_ERROR(util::WriteBinaryFile(path, png));
  if (json_path.has_value())
    RETURN_IF_ERROR(WriteJson(*json_path, metadata));

  formatter.AddField("sheet", absl::StrFormat("0x%02X", sheet));
  if (world.has_value()) {
    formatter.AddField("world",
                       std::string(zelda3::GfxSheetWindowWorldName(*world)));
  }
  formatter.AddField("png", path);
  if (!source_path.empty()) {
    formatter.AddField("project_source", source_path);
    formatter.AddField("hint",
                       "project source sheet: edit the full 128x32 export, "
                       "then gfx-sheet-source-import");
  }
  formatter.AddField("blocks",
                     absl::StrFormat("%d-%d", block, block + count - 1));
  formatter.AddField("width", std::min(count, 8) * 16);
  formatter.AddField("height", (count + 7) / 8 * 16);
  formatter.AddField("palette", PaletteText(palette));
  if (const auto half = SpritePaletteHalf(parser, sheet); half.has_value())
    formatter.AddField("palette_half", *half);
  if (context.has_value()) {
    formatter.AddRawJsonField("room_context", metadata["room_context"].dump());
  }
  if (!ow_context.is_null())
    formatter.AddRawJsonField("palette_context", ow_context.dump());
  return absl::OkStatus();
}

absl::Status GfxImportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"sheet", "png"}));
  RETURN_IF_ERROR(RejectUnreadProjectFlags(parser));
  const bool dry_run = parser.HasFlag("dry-run");
  const bool write = parser.HasFlag("write");
  if (dry_run == write) {
    return absl::InvalidArgumentError("Pass exactly one of --dry-run, --write");
  }
  if (write && !parser.GetString("out").has_value()) {
    return absl::InvalidArgumentError(
        "--write needs --out <rom file>; the input ROM is never overwritten");
  }
  const bool remap = parser.GetString("remap-to-palette").has_value();
  if (remap && parser.GetString("palette").has_value()) {
    return absl::InvalidArgumentError(
        "--remap-to-palette names the palette; drop --palette");
  }
  if (!remap) {
    for (const char* flag :
         {"remap-preview", "transparent-rgb", "preview-scale"}) {
      if (parser.GetString(flag).has_value()) {
        return absl::InvalidArgumentError(
            absl::StrFormat("--%s needs --remap-to-palette", flag));
      }
    }
    for (const char* flag : {"report", "allow-color-merge"}) {
      if (parser.HasFlag(flag)) {
        return absl::InvalidArgumentError(
            absl::StrFormat("--%s needs --remap-to-palette", flag));
      }
    }
  }
  return absl::OkStatus();
}

namespace {

absl::StatusOr<zelda3::PngRect> ParseSrcRect(absl::string_view text) {
  const std::vector<absl::string_view> parts = absl::StrSplit(text, ',');
  if (parts.size() != 4) {
    return absl::InvalidArgumentError("--src-rect is <x>,<y>,<w>,<h>");
  }
  zelda3::PngRect rect;
  ASSIGN_OR_RETURN(rect.x, ParseNumber(parts[0], "--src-rect x"));
  ASSIGN_OR_RETURN(rect.y, ParseNumber(parts[1], "--src-rect y"));
  ASSIGN_OR_RETURN(rect.width, ParseNumber(parts[2], "--src-rect w"));
  ASSIGN_OR_RETURN(rect.height, ParseNumber(parts[3], "--src-rect h"));
  return rect;
}

absl::StatusOr<zelda3::SheetColor> ParseRgb(absl::string_view text,
                                            const char* flag) {
  text = absl::StripAsciiWhitespace(text);
  absl::ConsumePrefix(&text, "#");
  uint32_t rgb = 0;
  if (text.size() != 6 ||
      !std::all_of(text.begin(), text.end(),
                   [](unsigned char c) { return std::isxdigit(c) != 0; }) ||
      !yaze::util::ParseHexString(text, &rgb)) {
    return absl::InvalidArgumentError(absl::StrFormat("%s is #RRGGBB", flag));
  }
  return zelda3::SheetColor{static_cast<uint8_t>(rgb >> 16),
                            static_cast<uint8_t>(rgb >> 8),
                            static_cast<uint8_t>(rgb)};
}

// Sheet Tile8 a remapped 8x8 tile lands on, when the PNG is whole 16x16
// blocks placed from `first_block`; -1 otherwise.
int RemapTileToSheetTile8(const util::PngImage& png, int first_block, int x,
                          int y) {
  if (png.width % 16 != 0 || png.height % 16 != 0) {
    return -1;
  }
  const int columns = png.width / 16;
  const int block = first_block + (y / 16) * columns + x / 16;
  if (block < 0 || block >= 16) {
    return -1;
  }
  return (block / 8) * 32 + (block % 8) * 2 + ((y % 16) / 8) * 16 +
         (x % 16) / 8;
}

nlohmann::json RemapTileJson(const zelda3::PaletteRemapTile& tile,
                             const zelda3::PngRect& origin,
                             const util::PngImage& png, int first_block) {
  nlohmann::json entry = {
      {"donor_x", origin.x + tile.x},
      {"donor_y", origin.y + tile.y},
      {"opaque_pixels", tile.opaque_pixels},
      {"source_colors", tile.source_colors},
      {"used_indices", tile.used_indices},
      {"mean_error", std::round(tile.mean_error * 100.0) / 100.0},
      {"max_error", tile.max_error},
      {"over_budget", tile.over_budget},
      {"collapsed", tile.collapsed},
      {"merged_colors", tile.merged_colors}};
  const int sheet_tile =
      RemapTileToSheetTile8(png, first_block, tile.x, tile.y);
  if (sheet_tile >= 0) {
    entry["sheet_tile8"] = sheet_tile;
  }
  return entry;
}

}  // namespace

absl::Status GfxImportCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (parser.HasFlag("write") && project_ != nullptr &&
      project_->rom_metadata.write_policy ==
          project::RomWritePolicy::kReadOnly) {
    return absl::PermissionDeniedError(
        "Graphics import is disabled by the project's read-only policy");
  }
  RETURN_IF_ERROR(RequireUsGfxTables(*rom));
  ASSIGN_OR_RETURN(const uint16_t sheet, ParseSheet(parser));
  ASSIGN_OR_RETURN(const auto world, ParseOptionalWorld(parser));
  // The source build owns global source rows ($DF-$FE): a ROM write there
  // is refused by the writer and replaced by the next build anyway.
  const auto source_sheet = ReadProjectSourceSheet(project_, sheet, world);
  if (source_sheet.ok() && source_sheet->has_value() &&
      (*source_sheet)->is_global) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Sheet 0x%02X is a project source sheet (%s) that the build compiles "
        "into the ROM; use gfx-sheet-source-import --project-context "
        "<path.yaze> --sheet 0x%02X --png <file>",
        sheet, (*source_sheet)->path, sheet));
  }
  if (source_sheet.ok() && source_sheet->has_value()) {
    formatter.AddField(
        "project_source_warning",
        absl::StrFormat("Sheet 0x%02X is overridden by project source %s; "
                        "project renders show the source, not this ROM write",
                        sheet, (*source_sheet)->path));
  }
  ASSIGN_OR_RETURN(const auto window, ValidateWindowSheetSelection(
                                          *rom, sheet, world,
                                          /*require_world_in_window=*/true));
  ASSIGN_OR_RETURN(const int block, ParseIntArg(parser, "block", 0));
  const bool remap = parser.GetString("remap-to-palette").has_value();
  std::optional<zelda3::RoomSheetPaletteContext> context;
  nlohmann::json ow_context;
  ASSIGN_OR_RETURN(
      const auto palette,
      ResolvePalette(*rom, parser, sheet, &context, project_, &ow_context,
                     remap ? "remap-to-palette" : "palette"));
  if (context.has_value()) {
    formatter.AddRawJsonField("room_context",
                              PaletteContextJson(*context).dump());
  }
  if (!ow_context.is_null()) {
    formatter.AddRawJsonField("palette_context", ow_context.dump());
  }
  auto read_sheet =
      [&](const Rom& source) -> absl::StatusOr<std::vector<uint8_t>> {
    ASSIGN_OR_RETURN(const auto source_window,
                     zelda3::ResolveGfxSheetWindowLayout(source));
    return source_window.has_value()
               ? zelda3::ReadGfxSheetDataForWorld(source, sheet, *source_window,
                                                  world)
               : zelda3::ReadGfxSheetData(
                     source, sheet,
                     zelda3::ResolveActiveGfxSheetTables(source, sheet));
  };
  std::vector<uint8_t> current;
  {
    auto read_or = read_sheet(*rom);
    const bool unclaimed_new_slot =
        read_or.status().code() == absl::StatusCode::kNotFound &&
        ((window.has_value() && world.has_value() &&
          window->ContainsSheet(sheet)) ||
         (!window.has_value() && sheet >= zelda3::kGfxSheetCount));
    if (unclaimed_new_slot) {
      current.assign(zelda3::kGfxSheet3bppBytes, 0);
    } else if (!read_or.ok()) {
      return read_or.status();
    } else {
      current = std::move(*read_or);
    }
  }
  const std::string png_path = *parser.GetString("png");
  const auto diff_png = parser.GetString("diff-png");
  std::vector<std::string> paths = {png_path};
  if (project_ != nullptr && !project_->filepath.empty())
    paths.push_back(project_->filepath);
  if (parser.HasFlag("write"))
    paths.push_back(*parser.GetString("out"));
  if (diff_png.has_value())
    paths.push_back(*diff_png);
  const auto remap_preview = parser.GetString("remap-preview");
  if (remap_preview.has_value())
    paths.push_back(*remap_preview);
  RETURN_IF_ERROR(ValidateExportPaths(*rom, paths));
  ASSIGN_OR_RETURN(const auto png_bytes, util::ReadBinaryFile(png_path));
  ASSIGN_OR_RETURN(util::PngImage png, util::DecodePng(png_bytes));
  zelda3::PngRect origin{0, 0, png.width, png.height};
  if (auto rect_text = parser.GetString("src-rect"); rect_text.has_value()) {
    ASSIGN_OR_RETURN(origin, ParseSrcRect(*rect_text));
    ASSIGN_OR_RETURN(png, zelda3::CropPng(png, origin));
    formatter.AddField("src_rect",
                       absl::StrFormat("%d,%d,%d,%d", origin.x, origin.y,
                                       origin.width, origin.height));
  }
  if (remap) {
    zelda3::PaletteRemapOptions options;
    options.merge_over_budget = parser.HasFlag("allow-color-merge");
    if (auto key = parser.GetString("transparent-rgb"); key.has_value()) {
      ASSIGN_OR_RETURN(options.transparent_color,
                       ParseRgb(*key, "--transparent-rgb"));
    }
    const std::vector<zelda3::SheetColor> row(palette.begin(), palette.end());
    ASSIGN_OR_RETURN(const auto remapped,
                     zelda3::RemapPngToPalette(png, row, options));
    nlohmann::json over = nlohmann::json::array();
    for (int t : remapped.over_budget) {
      over.push_back(RemapTileJson(remapped.tiles[t], origin, png, block));
    }
    // Within-budget tiles whose distinct donor colors share an index: the
    // per-tile warning list (over-budget tiles are listed above).
    nlohmann::json collapsed = nlohmann::json::array();
    for (int t : remapped.collapsed) {
      if (!remapped.tiles[t].over_budget) {
        collapsed.push_back(
            RemapTileJson(remapped.tiles[t], origin, png, block));
      }
    }
    nlohmann::json summary = {
        {"palette_spec", *parser.GetString("remap-to-palette")},
        {"colors_available", remapped.colors_available},
        {"source_colors", remapped.source_colors},
        {"tiles", static_cast<int>(remapped.tiles.size())},
        {"opaque_pixels", remapped.opaque_pixels},
        {"mean_error", std::round(remapped.mean_error * 100.0) / 100.0},
        {"max_error", remapped.max_error},
        {"over_budget_count", static_cast<int>(remapped.over_budget.size())},
        {"over_budget_tiles", over},
        {"merged_over_budget",
         options.merge_over_budget && !remapped.over_budget.empty()},
        {"collapsed_count", static_cast<int>(collapsed.size())},
        {"collapsed_tiles", collapsed},
        {"merged_collapsed", options.merge_over_budget && !collapsed.empty()},
        {"refused", remapped.refused}};
    if (parser.HasFlag("report")) {
      nlohmann::json tiles = nlohmann::json::array();
      for (const auto& tile : remapped.tiles) {
        tiles.push_back(RemapTileJson(tile, origin, png, block));
      }
      summary["tile_report"] = std::move(tiles);
    }
    formatter.AddRawJsonField("remap", summary.dump());
    if (remap_preview.has_value()) {
      ASSIGN_OR_RETURN(const int scale,
                       ParseIntArg(parser, "preview-scale", 4));
      ASSIGN_OR_RETURN(const auto preview,
                       zelda3::ExportPaletteRemapPreviewPng(png, row, remapped,
                                                            options, scale));
      RETURN_IF_ERROR(util::WriteBinaryFile(*remap_preview, preview));
      formatter.AddField("remap_preview", *remap_preview);
    }
    if (remapped.refused) {
      std::vector<std::string> where;
      for (int t : remapped.collapsed) {
        const auto& tile = remapped.tiles[t];
        where.push_back(absl::StrFormat(
            "(%d,%d) %d colors -> %d indices%s", origin.x + tile.x,
            origin.y + tile.y, tile.source_colors, tile.used_indices,
            tile.over_budget ? " (over budget)" : ""));
      }
      if (where.size() > 12) {
        where.resize(12);
        where.push_back("...");
      }
      formatter.AddField("mode",
                         parser.HasFlag("dry-run") ? "dry-run" : "write");
      return absl::FailedPreconditionError(absl::StrFormat(
          "%zu tile(s) would merge distinct donor colors onto one index of "
          "palette row %s (%zu need more than its %d colors); nothing was "
          "imported (crop or recolor them, or pass --allow-color-merge). "
          "Tiles: %s",
          remapped.collapsed.size(), *parser.GetString("remap-to-palette"),
          remapped.over_budget.size(), remapped.colors_available,
          absl::StrJoin(where, ", ")));
    }
    png = remapped.image;
  }
  ASSIGN_OR_RETURN(const auto imported,
                   zelda3::ImportSheetBlocksPng(current, png, block, palette));
  if (diff_png.has_value()) {
    ASSIGN_OR_RETURN(
        const auto diff,
        zelda3::ExportSheetDiffPng(current, imported.snes_3bpp, palette));
    RETURN_IF_ERROR(util::WriteBinaryFile(*diff_png, diff));
  }
  bool reserved = false;
  auto inv_options = core::BuildGfxSheetInventoryOptions(project_, world);
  inv_options.window_world = world;
  const auto shared_by = SheetSharedBy(*rom, sheet, inv_options, &reserved);

  // Run the real writer on a copy of the ROM buffer; the diff is exactly
  // what --write would change.
  zelda3::GfxSheetWritePolicy policy;
  if (project_ != nullptr) {
    ASSIGN_OR_RETURN(policy, core::BuildGfxSheetWritePolicy(*project_));
  }
  Rom simulated = *rom;
  const auto written = zelda3::WriteGfxSheetForWorld(
      simulated, sheet, world, imported.snes_3bpp, policy);

  formatter.AddField("sheet", absl::StrFormat("0x%02X", sheet));
  if (world.has_value()) {
    formatter.AddField("world",
                       std::string(zelda3::GfxSheetWindowWorldName(*world)));
  }
  formatter.AddField("png", png_path);
  formatter.AddField("changed_blocks",
                     absl::StrJoin(imported.changed_blocks, " "));
  formatter.AddField("changed_tiles",
                     static_cast<int>(imported.changed_tiles.size()));
  formatter.AddRawJsonField("changed_tile8_ids",
                            nlohmann::json(imported.changed_tiles).dump());
  if (!imported.changed_tiles.empty()) {
    formatter.AddRawText("Changed Tile8 IDs (hex): " +
                         LocalTile8List(imported.changed_tiles) + "\n");
    formatter.AddRawJsonField(
        "dungeon_usage_argv",
        nlohmann::json(DungeonUsageArgv(*rom, project_, sheet, world,
                                        imported.changed_tiles))
            .dump());
  }
  formatter.AddField("sheet_byte_ranges", RangeText(imported.changed_ranges));
  if (const auto half = SpritePaletteHalf(parser, sheet); half.has_value())
    formatter.AddField("palette_half", *half);
  if (shared_by.ok()) {
    formatter.AddRawJsonField("shared_by", shared_by->dump());
  } else {
    formatter.AddField("shared_by_error",
                       std::string(shared_by.status().message()));
  }
  if (reserved) {
    formatter.AddField("reserved_sheet",
                       "The project reserves this sheet; check its owner "
                       "before writing");
  }
  if (diff_png.has_value())
    formatter.AddField("diff_png", *diff_png);
  if (!written.ok()) {
    // The preview still stands; say why the write would be refused, and fail
    // the command so scripts see the refusal in the exit code.
    formatter.AddField("write_status", std::string(written.status().message()));
    if (project_ == nullptr) {
      formatter.AddField("hint", kNoProjectHint);
    }
    if (parser.HasFlag("dry-run"))
      formatter.AddField("mode", "dry-run");
    return written.status();
  }
  formatter.AddField("write_status", "ok");
  const auto rom_diff =
      rom::ComputeDiffRanges(rom->vector(), simulated.vector());
  formatter.AddField("placement",
                     written->placement == zelda3::GfxSheetPlacement::kRelocated
                         ? "relocated"
                         : "in place");
  formatter.AddField("rom_pc", absl::StrFormat("0x%06X", written->new_pc));
  formatter.AddField("stored_bytes",
                     absl::StrFormat("%zu -> %zu", written->old_stored_size,
                                     written->new_stored_size));
  formatter.AddField("rom_bytes_changed",
                     static_cast<int>(rom_diff.total_bytes_changed));
  formatter.AddField(
      "rom_ranges",
      absl::StrJoin(rom_diff.ranges, " ",
                    [](std::string* out, const auto& range) {
                      out->append(absl::StrFormat("0x%06X-0x%06X", range.first,
                                                  range.second - 1));
                    }));

  if (parser.HasFlag("dry-run")) {
    formatter.AddField("mode", "dry-run");
    return absl::OkStatus();
  }
  const std::string out = *parser.GetString("out");
  std::error_code ec;
  if (!rom->filename().empty() &&
      std::filesystem::equivalent(out, rom->filename(), ec)) {
    return absl::InvalidArgumentError(
        "--out is the input ROM; write to a new file");
  }
  RETURN_IF_ERROR(util::WriteBinaryFile(out, simulated.vector()));
  formatter.AddField("mode", "write");
  formatter.AddField("out", out);
  // Read the sheet back from the file just written: it must decode to
  // exactly the imported pixels. A file that does not is removed, so no
  // unverified ROM is left at --out.
  auto discard_out = absl::MakeCleanup([&out] {
    std::error_code remove_ec;
    std::filesystem::remove(out, remove_ec);
  });
  Rom readback;
  if (auto load = readback.LoadFromFile(out); !load.ok()) {
    formatter.AddField("readback", std::string(load.message()));
    formatter.AddField("out_removed", true);
    return absl::DataLossError("Reopening the written ROM failed: " +
                               std::string(load.message()));
  }
  auto read_back = read_sheet(readback);
  if (!read_back.ok()) {
    formatter.AddField("readback", std::string(read_back.status().message()));
    formatter.AddField("out_removed", true);
    return absl::DataLossError("Readback of the written sheet failed: " +
                               std::string(read_back.status().message()));
  }
  if (*read_back != imported.snes_3bpp) {
    formatter.AddField("readback", "mismatch");
    formatter.AddField("out_removed", true);
    return absl::DataLossError(absl::StrFormat(
        "Sheet 0x%02X in %s does not read back as the imported pixels; the "
        "file was removed",
        sheet, out));
  }
  std::move(discard_out).Cancel();
  formatter.AddField("readback", "ok");
  return absl::OkStatus();
}

absl::Status GfxSheetSourceImportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"sheet", "project-context"}));
  RETURN_IF_ERROR(RejectUnreadProjectFlags(parser));
  if (parser.GetString("png").has_value() ==
      parser.GetString("text").has_value()) {
    return absl::InvalidArgumentError(
        "Pass exactly one of --png <indexed 128x32 PNG>, --text <sheet text>");
  }
  if (parser.HasFlag("dry-run") && parser.HasFlag("write")) {
    return absl::InvalidArgumentError("Pass at most one of --dry-run, --write");
  }
  if (parser.GetString("out").has_value()) {
    return absl::InvalidArgumentError(
        "gfx-sheet-source-import writes the project's source files, not a ROM; "
        "--out is not read");
  }
  if (parser.HasFlag("rebind-project") &&
      !parser.GetString("source-root").has_value()) {
    return absl::InvalidArgumentError("--rebind-project needs --source-root");
  }
  return absl::OkStatus();
}

absl::Status GfxSheetSourceImportCommandHandler::Execute(
    Rom* /*rom*/, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  namespace fs = std::filesystem;
  const bool write = parser.HasFlag("write");
  ASSIGN_OR_RETURN(const uint16_t sheet, ParseSheet(parser));
  ASSIGN_OR_RETURN(const auto world, ParseOptionalWorld(parser));
  core::GfxSheetSourceImportRequest request;
  request.sheet = sheet;
  request.write = write;
  if (world.has_value())
    request.world = static_cast<uint8_t>(*world);
  if (const auto chars = parser.GetString("chars"); chars.has_value()) {
    // Char ids are written in hex everywhere else (receipts, sheet notes), and
    // a bare "24" would silently mean 0x18 here, so require the prefix.
    std::string normalized;
    for (absl::string_view part : absl::StrSplit(*chars, ',')) {
      part = absl::StripAsciiWhitespace(part);
      if (absl::ConsumePrefix(&part, "$")) {
        absl::StrAppend(&normalized, normalized.empty() ? "" : ",", "0x", part);
        continue;
      }
      if (!absl::StartsWithIgnoreCase(part, "0x")) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "--chars entries must be hex with a 0x or $ prefix (got '%s')",
            part));
      }
      absl::StrAppend(&normalized, normalized.empty() ? "" : ",", part);
    }
    ASSIGN_OR_RETURN(const auto list, ParseCharList(normalized, "--chars"));
    request.allowed_chars = std::set<int>(list.begin(), list.end());
  }
  request.expect_spec_sha1 = parser.GetString("expect-spec-sha1");
  request.expect_decoded_sha256 = parser.GetString("expect-sha256");

  const std::string input =
      parser.GetString("png").value_or(parser.GetString("text").value_or(""));
  ASSIGN_OR_RETURN(request.pixels, core::ReadGfxSheetSourceFile(input));

  const std::string project_path = *parser.GetString("project-context");
  project::YazeProject project;
  {
    const auto label_state = zelda3::GetResourceLabels().SnapshotState();
    const auto opened = project.Open(project_path);
    if (!opened.ok()) {
      zelda3::GetResourceLabels().RestoreState(label_state);
      return absl::FailedPreconditionError(
          absl::StrFormat("Failed to open project context '%s': %s",
                          project_path, opened.message()));
    }
  }
  std::error_code ec;
  const fs::path recorded_root =
      fs::weakly_canonical(project.GetAbsolutePath(project.code_folder), ec);
  bool rebound = false;
  if (const auto root = parser.GetString("source-root"); root.has_value()) {
    const fs::path override_root = fs::canonical(*root, ec);
    if (ec || !fs::is_directory(override_root)) {
      return absl::InvalidArgumentError("--source-root is not a directory: " +
                                        *root);
    }
    if (override_root != recorded_root) {
      if (write && !parser.HasFlag("rebind-project")) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "--source-root %s differs from the project's code_folder %s. "
            "--write saves the project descriptor, so it would rebind "
            "code_folder; pass --rebind-project to accept that (use a scratch "
            ".yaze), or set code_folder in the .yaze instead",
            override_root.string(), recorded_root.string()));
      }
      project.code_folder = override_root.string();
      rebound = true;
    }
  }
  // Preview first, refuse an input that aliases a file the import writes,
  // then publish pinned to the previewed spec and sheet hashes.
  auto preview_request = request;
  preview_request.write = false;
  ASSIGN_OR_RETURN(auto result,
                   core::ImportGfxSheetSource(project, preview_request));
  for (const auto& target : result.changed_files) {
    if (fs::equivalent(input, target, ec)) {
      return absl::InvalidArgumentError(
          "The import file is one of the files the import writes; export to "
          "a separate file first");
    }
    ec.clear();
  }
  if (write && !result.changes.empty() && result.refused_chars.empty()) {
    request.expect_spec_sha1 = result.spec_sha1_before;
    request.expect_decoded_sha256 = result.decoded_sha256_before;
    ASSIGN_OR_RETURN(result, core::ImportGfxSheetSource(project, request));
  }

  nlohmann::json changes = nlohmann::json::array();
  std::vector<std::string> changed_hex;
  for (const auto& change : result.changes) {
    changes.push_back({{"char", absl::StrFormat("0x%02X", change.ch)},
                       {"old_sha256", change.old_sha256},
                       {"new_sha256", change.new_sha256}});
    changed_hex.push_back(absl::StrFormat("0x%02X", change.ch));
  }
  std::vector<std::string> refused_hex;
  for (int ch : result.refused_chars)
    refused_hex.push_back(absl::StrFormat("0x%02X", ch));
  const char* mode = result.written                    ? "write"
                     : write && result.changes.empty() ? "write (no change)"
                                                       : "dry-run";
  nlohmann::json receipt = {
      {"sheet", absl::StrFormat("0x%02X", sheet)},
      {"project", project.filepath},
      {"code_folder", result.code_folder},
      {"source_root_override", rebound},
      {"spec", result.spec_path},
      {"source", result.source_path},
      {"source_format", result.source_is_png ? "png" : "text"},
      {"worlds", result.worlds},
      {"input", input},
      {"spec_sha1_before", result.spec_sha1_before},
      {"spec_sha1_after", result.spec_sha1_after},
      {"decoded_sha256_before", result.decoded_sha256_before},
      {"decoded_sha256_after", result.decoded_sha256_after},
      {"changed_chars", changed_hex},
      {"changes", changes},
      {"refused_chars", refused_hex},
      {"changed_files", result.changed_files},
      {"written", result.written},
      {"mode", mode}};
  if (request.allowed_chars) {
    std::vector<std::string> allowed;
    for (int ch : *request.allowed_chars)
      allowed.push_back(absl::StrFormat("0x%02X", ch));
    receipt["allowed_chars"] = allowed;
  }
  if (const auto json_path = parser.GetString("json"); json_path.has_value())
    RETURN_IF_ERROR(WriteJson(*json_path, receipt));
  for (const auto& [key, value] : receipt.items()) {
    if (value.is_string())
      formatter.AddField(key, value.get<std::string>());
    else
      formatter.AddRawJsonField(key, value.dump());
  }
  if (!result.refused_chars.empty()) {
    return absl::FailedPreconditionError(
        "Changes outside --chars refused; nothing written: " +
        absl::StrJoin(refused_hex, ","));
  }
  return absl::OkStatus();
}

absl::Status GfxRoomExportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"room"}));
  const bool bundle = parser.GetString("out-dir").has_value();
  if (bundle == parser.GetString("png").has_value()) {
    return absl::InvalidArgumentError("Pass exactly one of --png or --out-dir");
  }
  if (bundle && (parser.GetString("palette").has_value() ||
                 parser.GetString("json").has_value())) {
    return absl::InvalidArgumentError(
        "--out-dir resolves each slot's palette and writes manifest.json; "
        "do not pass --palette or --json");
  }
  return absl::OkStatus();
}

absl::Status GfxRoomExportCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  RETURN_IF_ERROR(RequireUsGfxTables(*rom));
  ASSIGN_OR_RETURN(auto context, LoadRoomContext(*rom, parser));
  if (const auto directory = parser.GetString("out-dir");
      directory.has_value()) {
    return ExportRoomBundle(*rom, context, *directory, formatter);
  }
  const auto& set = context.set;
  ASSIGN_OR_RETURN(const auto png,
                   zelda3::ExportRoomBackgroundPng(*rom, set, context.palette));
  const std::string png_path = *parser.GetString("png");
  std::vector<std::string> outputs = {png_path};
  if (const auto json_path = parser.GetString("json"); json_path.has_value()) {
    outputs.push_back(*json_path);
  }
  RETURN_IF_ERROR(ValidateExportPaths(*rom, outputs));
  RETURN_IF_ERROR(util::WriteBinaryFile(png_path, png));

  // Who else sees these sheets: an edit changes every one of these rooms.
  const auto all_sets =
      zelda3::ResolveAllRoomBackgroundSets(*rom, *context.data);
  std::vector<int> same_main, same_room_blockset;
  for (const auto& other : all_sets) {
    if (other.main_blockset == set.main_blockset) {
      same_main.push_back(other.room);
    }
    if (other.header_blockset == set.header_blockset) {
      same_room_blockset.push_back(other.room);
    }
  }
  nlohmann::json slots = nlohmann::json::array();
  for (int slot = 0; slot < 8; ++slot) {
    std::vector<int> rooms;
    for (const auto& other : all_sets) {
      if (std::find(other.sheets.begin(), other.sheets.end(),
                    set.sheets[slot]) != other.sheets.end()) {
        rooms.push_back(other.room);
      }
    }
    slots.push_back({{"slot", slot},
                     {"sheet", absl::StrFormat("0x%02X", set.sheets[slot])},
                     {"source", set.from_room_blockset[slot] ? "room_blockset"
                                                             : "main_blockset"},
                     {"png_y", slot * 32},
                     {"rooms_using_sheet", rooms}});
  }
  const std::string rom_path = rom->filename();
  const std::string import_command = absl::StrFormat(
      "z3ed gfx-room-import --rom %s --room 0x%03X --png %s --row %d --dry-run",
      rom_path, set.room, png_path, context.row);
  nlohmann::json sidecar = {
      {"room", absl::StrFormat("0x%03X", set.room)},
      {"main_blockset", set.main_blockset},
      {"room_blockset", set.header_blockset},
      {"palette_row", context.row},
      {"palette", PaletteText(context.palette)},
      {"palette_mode", "uniform_palette_all_slots"},
      {"png", png_path},
      {"slots", slots},
      {"rooms_with_same_main_blockset", same_main},
      {"rooms_with_same_room_blockset", same_room_blockset},
      {"reimport", import_command},
  };
  if (auto json_path = parser.GetString("json"); json_path.has_value()) {
    const std::string text = sidecar.dump(1) + "\n";
    RETURN_IF_ERROR(util::WriteBinaryFile(
        *json_path, std::vector<uint8_t>(text.begin(), text.end())));
  }
  for (const auto& [key, value] : sidecar.items()) {
    formatter.AddRawJsonField(key, value.dump());
  }
  return absl::OkStatus();
}

absl::Status GfxRoomImportCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(parser.RequireArgs({"room", "png"}));
  RETURN_IF_ERROR(RejectUnreadProjectFlags(parser));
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

absl::Status GfxRoomImportCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (parser.HasFlag("write") && project_ != nullptr &&
      project_->rom_metadata.write_policy ==
          project::RomWritePolicy::kReadOnly) {
    return absl::PermissionDeniedError(
        "Graphics import is disabled by the project's read-only policy");
  }
  RETURN_IF_ERROR(RequireUsGfxTables(*rom));
  const std::string png_path = *parser.GetString("png");
  std::vector<std::string> paths = {png_path};
  if (project_ != nullptr && !project_->filepath.empty())
    paths.push_back(project_->filepath);
  if (parser.HasFlag("write"))
    paths.push_back(*parser.GetString("out"));
  RETURN_IF_ERROR(ValidateExportPaths(*rom, paths));
  ASSIGN_OR_RETURN(auto context, LoadRoomContext(*rom, parser));
  ASSIGN_OR_RETURN(const auto png_bytes, util::ReadBinaryFile(png_path));
  ASSIGN_OR_RETURN(const auto png, util::DecodePng(png_bytes));
  ASSIGN_OR_RETURN(
      const auto imports,
      zelda3::ImportRoomBackgroundPng(*rom, context.set, png, context.palette));

  zelda3::GfxSheetWritePolicy policy;
  if (project_ != nullptr) {
    ASSIGN_OR_RETURN(policy, core::BuildGfxSheetWritePolicy(*project_));
  }
  Rom simulated = *rom;
  ASSIGN_OR_RETURN(const auto window,
                   zelda3::ResolveGfxSheetWindowLayout(*rom));
  const auto all_sets =
      zelda3::ResolveAllRoomBackgroundSets(*rom, *context.data);
  nlohmann::json sheets = nlohmann::json::array();
  std::string refusal;
  std::vector<int> affected_rooms;
  for (const auto& import : imports) {
    const std::optional<zelda3::GfxSheetWindowWorld> target_world =
        (window.has_value() && window->ContainsSheet(import.sheet))
            ? std::optional<
                  zelda3::GfxSheetWindowWorld>{zelda3::GfxSheetWindowWorld::
                                                   kDungeon}
            : std::nullopt;
    auto written = zelda3::WriteGfxSheetForWorld(
        simulated, import.sheet, target_world, import.result.snes_3bpp, policy);
    nlohmann::json entry = {
        {"sheet", absl::StrFormat("0x%02X", import.sheet)},
        {"slots", import.slots},
        {"changed_blocks", import.result.changed_blocks},
        {"changed_tiles", import.result.changed_tiles.size()},
        {"changed_tile8_ids", import.result.changed_tiles},
    };
    if (!import.result.changed_tiles.empty()) {
      formatter.AddRawText(absl::StrFormat(
          "Sheet $%02X changed Tile8 IDs (hex): %s\n", import.sheet,
          LocalTile8List(import.result.changed_tiles)));
      entry["dungeon_usage_argv"] =
          DungeonUsageArgv(*rom, project_, import.sheet, target_world,
                           import.result.changed_tiles);
    }
    if (written.ok()) {
      entry["placement"] =
          written->placement == zelda3::GfxSheetPlacement::kRelocated
              ? "relocated"
              : "in place";
      entry["stored_bytes"] = absl::StrFormat(
          "%zu -> %zu", written->old_stored_size, written->new_stored_size);
    } else {
      entry["write_status"] = std::string(written.status().message());
      if (refusal.empty()) {
        refusal = entry["write_status"];
      }
    }
    for (const auto& other : all_sets) {
      if (std::find(other.sheets.begin(), other.sheets.end(), import.sheet) !=
          other.sheets.end()) {
        affected_rooms.push_back(other.room);
      }
    }
    sheets.push_back(std::move(entry));
  }
  std::sort(affected_rooms.begin(), affected_rooms.end());
  affected_rooms.erase(
      std::unique(affected_rooms.begin(), affected_rooms.end()),
      affected_rooms.end());

  formatter.AddField("room", absl::StrFormat("0x%03X", context.set.room));
  formatter.AddRawJsonField("sheets", sheets.dump());
  formatter.AddField("rooms_affected", HexIds(affected_rooms));
  formatter.AddField("write_status", refusal.empty() ? "ok" : refusal);
  if (!refusal.empty() && project_ == nullptr) {
    formatter.AddField("hint", kNoProjectHint);
  }
  const auto rom_diff =
      rom::ComputeDiffRanges(rom->vector(), simulated.vector());
  formatter.AddField("rom_bytes_changed",
                     static_cast<int>(rom_diff.total_bytes_changed));
  if (parser.HasFlag("dry-run"))
    formatter.AddField("mode", "dry-run");
  // A dry run fails like the write would, so scripts see the refusal.
  if (!refusal.empty()) {
    return absl::FailedPreconditionError(refusal);
  }
  if (parser.HasFlag("dry-run"))
    return absl::OkStatus();
  const std::string out = *parser.GetString("out");
  std::error_code ec;
  if (!rom->filename().empty() &&
      std::filesystem::equivalent(out, rom->filename(), ec)) {
    return absl::InvalidArgumentError(
        "--out is the input ROM; write to a new file");
  }
  RETURN_IF_ERROR(util::WriteBinaryFile(out, simulated.vector()));
  formatter.AddField("mode", "write");
  formatter.AddField("out", out);
  return absl::OkStatus();
}

absl::Status GfxCopyCharsCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  RETURN_IF_ERROR(
      parser.RequireArgs({"from-sheet", "from-chars", "to-sheet", "to-chars"}));
  RETURN_IF_ERROR(RejectUnreadProjectFlags(parser));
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

absl::Status GfxCopyCharsCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  if (parser.HasFlag("write") && project_ != nullptr &&
      project_->rom_metadata.write_policy ==
          project::RomWritePolicy::kReadOnly) {
    return absl::PermissionDeniedError(
        "Graphics char copy is disabled by the project's read-only policy");
  }
  RETURN_IF_ERROR(RequireUsGfxTables(*rom));
  ASSIGN_OR_RETURN(const uint16_t from_sheet,
                   ParseSheetFlag(parser, "from-sheet"));
  ASSIGN_OR_RETURN(const uint16_t to_sheet, ParseSheetFlag(parser, "to-sheet"));
  ASSIGN_OR_RETURN(const auto from_world,
                   ParseOptionalWorldFlag(parser, "from-world"));
  ASSIGN_OR_RETURN(const auto to_world,
                   ParseOptionalWorldFlag(parser, "to-world"));
  ASSIGN_OR_RETURN(
      const auto from_window,
      ValidateWindowSheetSelection(*rom, from_sheet, from_world,
                                   /*require_world_in_window=*/false));
  ASSIGN_OR_RETURN(const auto to_window, ValidateWindowSheetSelection(
                                             *rom, to_sheet, to_world,
                                             /*require_world_in_window=*/true));
  ASSIGN_OR_RETURN(
      const auto from_chars,
      ParseCharList(*parser.GetString("from-chars"), "--from-chars"));
  ASSIGN_OR_RETURN(const auto to_chars,
                   ParseCharList(*parser.GetString("to-chars"), "--to-chars"));
  std::vector<std::pair<int, int>> index_map;
  if (const auto map_arg = parser.GetString("index-map"); map_arg.has_value()) {
    ASSIGN_OR_RETURN(index_map, ParseIndexMap(*map_arg));
  }

  const auto diff_png = parser.GetString("diff-png");
  const auto json_path = parser.GetString("json");
  std::vector<std::string> outputs;
  if (project_ != nullptr && !project_->filepath.empty()) {
    outputs.push_back(project_->filepath);
  }
  if (parser.HasFlag("write")) {
    outputs.push_back(*parser.GetString("out"));
  }
  if (diff_png.has_value()) {
    outputs.push_back(*diff_png);
  }
  if (json_path.has_value()) {
    outputs.push_back(*json_path);
  }
  RETURN_IF_ERROR(ValidateExportPaths(*rom, outputs));

  auto read_sheet =
      [&](uint16_t sheet,
          const std::optional<zelda3::GfxSheetWindowLayout>& win,
          std::optional<zelda3::GfxSheetWindowWorld> world,
          bool allow_unclaimed_new) -> absl::StatusOr<std::vector<uint8_t>> {
    auto read_or =
        win.has_value()
            ? zelda3::ReadGfxSheetDataForWorld(*rom, sheet, *win, world)
            : zelda3::ReadGfxSheetData(
                  *rom, sheet,
                  zelda3::ResolveActiveGfxSheetTables(*rom, sheet));
    if (allow_unclaimed_new &&
        read_or.status().code() == absl::StatusCode::kNotFound &&
        ((win.has_value() && world.has_value() && win->ContainsSheet(sheet)) ||
         (!win.has_value() && sheet >= zelda3::kGfxSheetCount))) {
      return std::vector<uint8_t>(zelda3::kGfxSheet3bppBytes, 0);
    }
    return read_or;
  };
  ASSIGN_OR_RETURN(const std::vector<uint8_t> src_3bpp,
                   read_sheet(from_sheet, from_window, from_world, false));
  std::vector<uint8_t> dst_3bpp;
  if (from_sheet == to_sheet && from_world == to_world) {
    dst_3bpp = src_3bpp;
  } else {
    ASSIGN_OR_RETURN(dst_3bpp, read_sheet(to_sheet, to_window, to_world, true));
  }

  ASSIGN_OR_RETURN(const auto copied,
                   zelda3::CopySheetChars(src_3bpp, dst_3bpp, from_chars,
                                          to_chars, index_map));
  if (diff_png.has_value()) {
    ASSIGN_OR_RETURN(const auto palette,
                     ResolvePalette(*rom, parser, to_sheet));
    ASSIGN_OR_RETURN(const auto diff, zelda3::ExportSheetDiffPng(
                                          dst_3bpp, copied.snes_3bpp, palette));
    RETURN_IF_ERROR(util::WriteBinaryFile(*diff_png, diff));
  }

  zelda3::GfxSheetWritePolicy policy;
  if (project_ != nullptr) {
    ASSIGN_OR_RETURN(policy, core::BuildGfxSheetWritePolicy(*project_));
  }
  // Placeholder must be a non-OK status: absl::StatusOr<T>(OkStatus()) is an
  // invalid construction (FATAL in Debug builds). Both branches below assign
  // `written` before it is read.
  absl::StatusOr<zelda3::GfxSheetWriteResult> written =
      absl::InternalError("gfx-copy-chars: write was not attempted");
  {
    absl::Status reserved_block_error;
    if (const auto rb_it = policy.reserved_blocks.find(to_sheet);
        rb_it != policy.reserved_blocks.end()) {
      const std::set<int> target_set(to_chars.begin(), to_chars.end());
      for (uint16_t block : rb_it->second) {
        for (int tile : zelda3::GfxSheetBlockTiles(block)) {
          if (target_set.count(tile) != 0) {
            reserved_block_error =
                absl::FailedPreconditionError(absl::StrFormat(
                    "Sheet 0x%02X 16x16 block %d is reserved by the project "
                    "(covers target char 0x%02X)",
                    to_sheet, block, tile));
            break;
          }
        }
        if (!reserved_block_error.ok()) {
          break;
        }
      }
    }
    if (!reserved_block_error.ok()) {
      written = reserved_block_error;
    } else {
      Rom simulated = *rom;
      written = zelda3::WriteGfxSheetForWorld(simulated, to_sheet, to_world,
                                              copied.snes_3bpp, policy);
      if (written.ok()) {
        const auto rom_diff =
            rom::ComputeDiffRanges(rom->vector(), simulated.vector());
        formatter.AddField(
            "placement",
            written->placement == zelda3::GfxSheetPlacement::kRelocated
                ? "relocated"
                : "in place");
        formatter.AddField("rom_pc",
                           absl::StrFormat("0x%06X", written->new_pc));
        formatter.AddField(
            "stored_bytes",
            absl::StrFormat("%zu -> %zu", written->old_stored_size,
                            written->new_stored_size));
        formatter.AddField("rom_bytes_changed",
                           static_cast<int>(rom_diff.total_bytes_changed));
        formatter.AddField(
            "rom_ranges",
            absl::StrJoin(
                rom_diff.ranges, " ", [](std::string* out, const auto& range) {
                  out->append(absl::StrFormat("0x%06X-0x%06X", range.first,
                                              range.second - 1));
                }));
        if (!parser.HasFlag("dry-run")) {
          const std::string out = *parser.GetString("out");
          std::error_code ec;
          if (!rom->filename().empty() &&
              std::filesystem::equivalent(out, rom->filename(), ec)) {
            return absl::InvalidArgumentError(
                "--out is the input ROM; write to a new file");
          }
          RETURN_IF_ERROR(util::WriteBinaryFile(out, simulated.vector()));
          formatter.AddField("out", out);
        }
      }
    }
  }

  auto bytes_sha256 = [](const uint8_t* ptr, size_t len) {
    return core::ComputeSourceArtifactSha256(
        std::string_view(reinterpret_cast<const char*>(ptr), len));
  };
  const std::string before_sha256 =
      bytes_sha256(dst_3bpp.data(), dst_3bpp.size());
  const std::string after_sha256 =
      bytes_sha256(copied.snes_3bpp.data(), copied.snes_3bpp.size());
  const std::string source_sheet_sha256 =
      bytes_sha256(src_3bpp.data(), src_3bpp.size());
  nlohmann::json mappings_json = nlohmann::json::array();
  for (size_t i = 0; i < copied.copied_to_chars.size(); ++i) {
    const int sc = copied.copied_from_chars[i];
    const int dc = copied.copied_to_chars[i];
    mappings_json.push_back({
        {"from_char", sc},
        {"from_char_hex", absl::StrFormat("0x%02X", sc)},
        {"to_char", dc},
        {"to_char_hex", absl::StrFormat("0x%02X", dc)},
        {"src_tile_sha256", bytes_sha256(src_3bpp.data() + sc * 24, 24)},
        {"dst_before_sha256", bytes_sha256(dst_3bpp.data() + dc * 24, 24)},
        {"dst_after_sha256",
         bytes_sha256(copied.snes_3bpp.data() + dc * 24, 24)},
    });
  }
  nlohmann::json index_map_json = nlohmann::json::object();
  for (const auto& [src_idx, dst_idx] : index_map) {
    index_map_json[std::to_string(src_idx)] = dst_idx;
  }
  const bool changed = dst_3bpp != copied.snes_3bpp;
  nlohmann::json receipt = {
      {"from_sheet", absl::StrFormat("0x%02X", from_sheet)},
      {"to_sheet", absl::StrFormat("0x%02X", to_sheet)},
      {"from_chars", copied.copied_from_chars},
      {"to_chars", copied.copied_to_chars},
      {"mappings", mappings_json},
      {"index_map", index_map_json},
      {"source_sheet_sha256", source_sheet_sha256},
      {"before_sha256", before_sha256},
      {"after_sha256", after_sha256},
      {"changed", changed},
      {"changed_chars", copied.changed_chars},
      {"changed_blocks", copied.changed_blocks},
      {"sheet_byte_ranges", RangeText(copied.changed_ranges)},
      {"untouched_bytes_preserved", copied.untouched_bytes_preserved},
  };
  if (from_world.has_value()) {
    receipt["from_world"] =
        std::string(zelda3::GfxSheetWindowWorldName(*from_world));
  }
  if (to_world.has_value()) {
    receipt["to_world"] =
        std::string(zelda3::GfxSheetWindowWorldName(*to_world));
  }

  bool reserved = false;
  auto inv_options = core::BuildGfxSheetInventoryOptions(project_, to_world);
  inv_options.window_world = to_world;
  const auto shared_by = SheetSharedBy(*rom, to_sheet, inv_options, &reserved);

  formatter.AddField("from_sheet", absl::StrFormat("0x%02X", from_sheet));
  formatter.AddField("to_sheet", absl::StrFormat("0x%02X", to_sheet));
  if (from_world.has_value()) {
    formatter.AddField(
        "from_world",
        std::string(zelda3::GfxSheetWindowWorldName(*from_world)));
  }
  if (to_world.has_value()) {
    formatter.AddField("to_world",
                       std::string(zelda3::GfxSheetWindowWorldName(*to_world)));
  }
  formatter.AddRawJsonField("from_chars",
                            nlohmann::json(copied.copied_from_chars).dump());
  formatter.AddRawJsonField("to_chars",
                            nlohmann::json(copied.copied_to_chars).dump());
  formatter.AddRawJsonField("mappings", mappings_json.dump());
  formatter.AddRawJsonField("index_map", index_map_json.dump());
  formatter.AddField("source_sheet_sha256", source_sheet_sha256);
  formatter.AddField("before_sha256", before_sha256);
  formatter.AddField("after_sha256", after_sha256);
  formatter.AddField("changed", changed);
  formatter.AddRawJsonField("changed_chars",
                            nlohmann::json(copied.changed_chars).dump());
  formatter.AddRawJsonField("changed_blocks",
                            nlohmann::json(copied.changed_blocks).dump());
  formatter.AddField("sheet_byte_ranges", RangeText(copied.changed_ranges));
  formatter.AddField("untouched_bytes_preserved",
                     copied.untouched_bytes_preserved);
  if (shared_by.ok()) {
    formatter.AddRawJsonField("shared_by", shared_by->dump());
    receipt["shared_by"] = *shared_by;
  } else {
    formatter.AddField("shared_by_error",
                       std::string(shared_by.status().message()));
  }
  if (reserved) {
    formatter.AddField("reserved_sheet",
                       "The project reserves this sheet; check its owner "
                       "before writing");
  }
  if (diff_png.has_value()) {
    formatter.AddField("diff_png", *diff_png);
    receipt["diff_png"] = *diff_png;
  }
  if (!written.ok()) {
    formatter.AddField("write_status", std::string(written.status().message()));
    receipt["write_status"] = std::string(written.status().message());
    if (project_ == nullptr) {
      formatter.AddField("hint", kNoProjectHint);
    }
    if (parser.HasFlag("dry-run")) {
      formatter.AddField("mode", "dry-run");
      receipt["mode"] = "dry-run";
    }
    if (json_path.has_value()) {
      RETURN_IF_ERROR(WriteJson(*json_path, receipt));
    }
    return written.status();
  }
  formatter.AddField("write_status", "ok");
  formatter.AddField("mode", parser.HasFlag("dry-run") ? "dry-run" : "write");
  receipt["write_status"] = "ok";
  receipt["mode"] = parser.HasFlag("dry-run") ? "dry-run" : "write";
  if (json_path.has_value()) {
    formatter.AddField("json", *json_path);
    RETURN_IF_ERROR(WriteJson(*json_path, receipt));
  }
  return absl::OkStatus();
}

}  // namespace cli
}  // namespace yaze
