#include "cli/handlers/game/dungeon_tile8_catalog.h"

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/handlers/game/dungeon_edit_commands.h"
#include "cli/handlers/game/dungeon_tile8_report.h"
#include "cli/handlers/game/dungeon_tile8_trace.h"
#if __has_include("yaze_build_commit.h")
#include "yaze_build_commit.h"
#else
#define YAZE_BUILD_COMMIT "unknown"
#endif
#include "cli/service/resources/command_context.h"
#include "cli/util/hex_util.h"
#include "core/gfx_sheet_policy_adapter.h"
#include "core/source_artifact_publisher.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "rom/snes.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_default_entrance.h"
#include "zelda3/game_data.h"

namespace yaze::cli::handlers {
namespace {
using Json = nlohmann::json;
using World = zelda3::GfxSheetWindowWorld;
using Bitmap = std::array<uint8_t, 64>;
using Cell = std::pair<std::string, int>;

struct Query {
  std::optional<int> room, character, sheet, world;
  std::set<int> tiles, rooms;
  std::optional<std::string> budget;
};

absl::StatusOr<int> Hex(std::string_view text, int maximum) {
  int id;
  if (!util::ParseHexString(text, &id) || id < 0 || id > maximum) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Expected hex ID in 0..%X, got '%s'", maximum, text));
  }
  return id;
}

absl::StatusOr<Query> ParseQuery(const resources::ArgumentParser& parser,
                                 int room_count) {
  Query q;
  q.budget = parser.GetString("budget");
  if ((q.budget && *q.budget != "protected" &&
       *q.budget != "discretionary_retirement_review" &&
       *q.budget != "unproven") ||
      (parser.HasFlag("budget") && !q.budget))
    return absl::InvalidArgumentError(
        "Expected --budget=protected|discretionary_retirement_review|unproven");
  auto optional_hex = [&](const char* key, int max,
                          std::optional<int>& result) -> absl::Status {
    if (auto value = parser.GetString(key)) {
      ASSIGN_OR_RETURN(result, Hex(*value, max));
    } else if (parser.HasFlag(key)) {
      return absl::InvalidArgumentError(
          absl::StrCat("--", key, " needs a value"));
    }
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(optional_hex("sheet", 0xfe, q.sheet));
  RETURN_IF_ERROR(optional_hex("world", 3, q.world));
  RETURN_IF_ERROR(optional_hex("room", room_count - 1, q.room));
  RETURN_IF_ERROR(optional_hex("character", 511, q.character));
  if (q.character && !q.room)
    return absl::InvalidArgumentError(
        "--character needs --room for sheet resolution");
  if (parser.GetString("tiles") && parser.GetString("tile"))
    return absl::InvalidArgumentError("Choose either --tile or --tiles");
  for (const char* key : {"tile", "tiles", "rooms"}) {
    const auto value = parser.GetString(key);
    if (!value) {
      if (parser.HasFlag(key))
        return absl::InvalidArgumentError(
            absl::StrCat("--", key, " needs a value"));
      continue;
    }
    const bool rooms = std::string_view(key) == "rooms";
    for (std::string_view part : absl::StrSplit(*value, ',')) {
      const auto split = rooms ? part.find('-') : part.npos;
      ASSIGN_OR_RETURN(int first,
                       Hex(part.substr(0, split), rooms ? room_count - 1 : 63));
      int last = first;
      if (split != part.npos) {
        ASSIGN_OR_RETURN(last, Hex(part.substr(split + 1), room_count - 1));
        if (last < first)
          return absl::InvalidArgumentError("Reversed room range");
      }
      for (int i = first; i <= last; ++i)
        (rooms ? q.rooms : q.tiles).insert(i);
    }
  }
  if (q.room && !q.rooms.empty() && !q.rooms.contains(*q.room))
    return absl::InvalidArgumentError("--room must be included in --rooms");
  if (q.character && !q.tiles.empty() && !q.tiles.contains(*q.character % 64))
    return absl::InvalidArgumentError(
        "--character disagrees with local tile filter");
  return q;
}

// References with the same owner and palette are grouped across placements.
// Keeping room counts permits a retirement decision without emitting all tilemap cells.
struct Owner {
  int object, palette;
  std::string name, role, source;
  bool operator<(const Owner& other) const {
    return std::tie(object, palette, name, role, source) <
           std::tie(other.object, other.palette, other.name, other.role,
                    other.source);
  }
};
struct ResidentSlot {
  int slot;
  uint64_t high_palette_tiles;
};
struct Sheet {
  Json identities = Json::array();
  std::set<std::tuple<int, int, std::string>> identity_keys;
  std::map<int, std::vector<ResidentSlot>> room_slots;
  std::array<Bitmap, 64> pixels;
  std::array<std::map<Owner, std::map<int, int>>, 64> uses;
};
struct Origin {
  std::string key, kind;
  int sheet, world = -1, pc = -1;
  const uint8_t* pixels = nullptr;
};

using RowStreams = std::map<std::pair<int, int>, int>;
absl::StatusOr<RowStreams> PrivateStreams(
    Rom& rom, const std::optional<zelda3::DungeonWallKitMetadata>& metadata) {
  RowStreams result;
  if (!metadata)
    return result;
  for (int i = 0; i < metadata->row_remap_count; ++i) {
    const size_t offset =
        metadata->row_remap_table.pc +
        i * zelda3::DungeonWallKitMetadata::kRowRemapEntryBytes;
    ASSIGN_OR_RETURN(int row, rom.ReadByte(offset));
    ASSIGN_OR_RETURN(int sheet, rom.ReadByte(offset + 1));
    ASSIGN_OR_RETURN(int addr, rom.ReadLong(offset + 2));
    result[{row, sheet}] = SnesToPc(addr);
  }
  return result;
}

absl::StatusOr<Origin> TableSheet(Rom& rom, const zelda3::GameData& data,
                                  int sheet, std::optional<World> world) {
  Origin out;
  out.sheet = sheet;
  if (!data.HasGraphicsSheetForWorld(out.sheet, world) ||
      data.IsUnclaimedGraphicsSheetForWorld(out.sheet, world))
    return absl::NotFoundError(
        absl::StrFormat("Unclaimed sheet %02X", out.sheet));
  const auto span = data.GraphicsSheetPixels(out.sheet, world);
  if (span.size() != 4096)
    return absl::DataLossError("Incomplete BG sheet");
  out.pixels = span.data();
  if (data.gfx_sheet_window &&
      data.gfx_sheet_window->ContainsSheet(out.sheet) && world) {
    out.kind = "oosg_world_plane";
    out.world = static_cast<int>(*world);
    ASSIGN_OR_RETURN(
        out.pc, zelda3::ReadGfxSheetPcForWorld(rom, out.sheet,
                                               *data.gfx_sheet_window, world));
  } else {
    out.kind = "global_sheet";
    const auto& t = data.gfx_sheet_table;
    zelda3::GfxSheetPointerTables tables{t.bank_pc, t.high_pc, t.low_pc,
                                         t.count, t.count};
    // LoadGameData already bound and validated the layout for this exact ROM.
    if (data.gfx_sheet_layout)
      tables = data.gfx_sheet_layout->tables;
    ASSIGN_OR_RETURN(out.pc, zelda3::ReadGfxSheetPc(rom, out.sheet, tables));
  }
  out.key = absl::StrFormat("pc:%06X", out.pc);
  return out;
}

absl::StatusOr<Origin> ResolveSheet(Rom& rom, const zelda3::GameData& data,
                                    const zelda3::Room& room, int slot,
                                    const RowStreams& streams,
                                    std::string_view project_kit) {
  Origin out;
  out.sheet = room.blocks()[slot];
  const auto& profile = room.compiled_wall_profile();
  World world = World::kDungeon;
  if (profile) {
    if (auto ov = profile->sheet_overrides.find(out.sheet);
        ov != profile->sheet_overrides.end()) {
      if (ov->second.size() != 4096)
        return absl::DataLossError("Invalid private BG sheet");
      out.pixels = ov->second.data();
      const int row =
          profile->blockset == 0xff ? room.blockset() : profile->blockset;
      if (auto ptr = streams.find({row, out.sheet}); ptr != streams.end()) {
        out.kind = "wkpm_row_stream";
        out.pc = ptr->second;
        out.key = absl::StrFormat("pc:%06X", out.pc);
      } else {
        if (project_kit.empty())
          return absl::DataLossError("Unidentified private row stream");
        out.kind = "project_kit";
        out.key = absl::StrFormat("project:%s:%02X", project_kit, out.sheet);
      }
      return out;
    }
    if (auto it = profile->sheet_window_remaps.find(out.sheet);
        it != profile->sheet_window_remaps.end()) {
      out.sheet = it->second.target_sheet;
      world = static_cast<World>(it->second.world);
    }
  }
  return TableSheet(rom, data, out.sheet, world);
}

void RecordSheet(Sheet& sheet, const Origin& origin, int room, int slot,
                 uint64_t high_palette_tiles = 0) {
  if (sheet.identities.empty()) {
    for (int tile = 0; tile < 64; ++tile)
      for (int y = 0; y < 8; ++y)
        std::copy_n(origin.pixels + (tile / 16 * 8 + y) * 128 + tile % 16 * 8,
                    8, sheet.pixels[tile].begin() + y * 8);
  }
  if (sheet.identity_keys.emplace(origin.sheet, origin.world, origin.kind)
          .second) {
    Json id = {{"sheet", origin.sheet}, {"source", origin.kind}};
    id["world"] = origin.world == -1 ? Json(nullptr) : Json(origin.world);
    id["storage_pc"] = origin.pc == -1 ? Json(nullptr) : Json(origin.pc);
    sheet.identities.push_back(std::move(id));
  }
  if (room >= 0)
    sheet.room_slots[room].push_back({slot, high_palette_tiles});
}

struct Catalog {
  std::map<std::string, Sheet> sheets;
  std::set<Cell> lens;
  Json incomplete = Json::array(), skipped = Json::array(),
       contexts = Json::array();
};

absl::Status CollectRoom(
    Rom& rom, int id, const Query& q, zelda3::GameData& data,
    const RowStreams& streams, bool oracle_project,
    const std::optional<zelda3::ProjectWallKitResolver>& project_kits,
    Catalog& catalog) {
  RETURN_IF_ERROR(ResolveRoomHeaderPcStrict(rom, id).status());
  RETURN_IF_ERROR(zelda3::InspectDungeonObjectStream(rom, id).status());
  auto room = zelda3::LoadRoomFromRom(&rom, id);
  room.SetGameData(&data);
  std::string kit;
  if (project_kits && project_kits->HasRoom(id)) {
    ASSIGN_OR_RETURN(auto fallback, project_kits->ResolveForRoom(id, rom));
    room.SetProjectWallProfileFallback(std::move(fallback));
    kit = project_kits->KitNameForRoom(id);
  }
  room.LoadRoomGraphics();
  RETURN_IF_ERROR(room.compiled_wall_profile_status());
  ASSIGN_OR_RETURN(auto trace,
                   TraceDungeonTile8Room(rom, room, oracle_project));
  for (const auto& warning : trace.unsupported)
    catalog.incomplete.push_back({{"room", id}, {"reason", warning}});
  std::array<std::string, 8> keys;
  Json slots = Json::array();
  for (int slot = 0; slot < 8; ++slot) {
    auto origin = ResolveSheet(rom, data, room, slot, streams, kit);
    if (!origin.ok()) {
      catalog.incomplete.push_back({{"room", id},
                                    {"slot", slot},
                                    {"reason", origin.status().ToString()}});
      continue;
    }
    keys[slot] = origin->key;
    uint64_t high = 0;
    if (zelda3::DungeonBackgroundPaletteOffset(room.resolved_main_blockset(),
                                               slot) == 8)
      high = ~uint64_t{0};
    else if (slot == 6 && room.compiled_wall_profile())
      high = room.compiled_wall_profile()->slot6_high_palette;
    RecordSheet(catalog.sheets[origin->key], *origin, id, slot, high);
    slots.push_back({{"slot", slot},
                     {"loaded_sheet", room.blocks()[slot]},
                     {"storage", origin->key}});
    if (q.room == id && (!q.character || *q.character / 64 == slot)) {
      for (int t = 0; t < 64; ++t)
        if (!q.character || t == *q.character % 64)
          catalog.lens.emplace(origin->key, t);
    }
  }
  std::set<int> unmapped_characters;
  for (const auto& ref : trace.references) {
    if (ref.character < 0 || ref.character >= 512) {
      unmapped_characters.insert(ref.character);
      continue;
    }
    const auto& key = keys[ref.character / 64];
    if (key.empty())
      continue;
    Owner owner{ref.object_id, ref.palette, ref.name, ref.role, ref.source};
    catalog.sheets[key].uses[ref.character % 64][owner][id]++;
  }
  if (!unmapped_characters.empty())
    catalog.incomplete.push_back(
        {{"room", id},
         {"reason", "Characters outside the eight static BG slots"},
         {"characters", unmapped_characters}});
  Json context = {{"room", id},
                  {"header_blockset", room.blockset()},
                  {"main_blockset", room.resolved_main_blockset()},
                  {"header_palette", room.palette()},
                  {"slots", slots}};
  if (static_cast<size_t>(id) < data.room_default_entrances.size()) {
    const auto& e = data.room_default_entrances[id];
    context["entrance"] = e.entrance_id;
    context["entrance_source"] = zelda3::RoomEntranceSourceName(e.source);
    Json alternatives = Json::array();
    for (const auto& candidate : e.candidates)
      if (candidate.main_blockset != room.resolved_main_blockset())
        alternatives.push_back({{"entrance", candidate.entrance_id},
                                {"main_blockset", candidate.main_blockset}});
    context["untraced_entrance_candidates"] = std::move(alternatives);
  }
  if (const auto& p = room.compiled_wall_profile()) {
    context["profile"] = p->profile_id;
    context["profile_blockset"] = p->blockset;
  }
  catalog.contexts.push_back(std::move(context));
  return absl::OkStatus();
}

bool MatchesQuery(const Sheet& sheet, const Query& q,
                  const zelda3::GameData& data) {
  if (!q.sheet && !q.world)
    return true;
  for (const auto& [id, world, kind] : sheet.identity_keys) {
    if (q.sheet && id != *q.sheet)
      continue;
    if (q.world && world != *q.world &&
        (kind != "global_sheet" ||
         (data.gfx_sheet_window && data.gfx_sheet_window->ContainsSheet(id))))
      continue;
    return true;
  }
  return false;
}

Json RoomCounts(const std::map<int, int>& counts) {
  Json result = Json::array();
  for (const auto& [room, count] : counts)
    result.push_back({{"room", room}, {"count", count}});
  return result;
}

bool Blank(const Bitmap& bitmap) {
  return std::all_of(bitmap.begin(), bitmap.end(),
                     [](uint8_t v) { return v == 0; });
}

struct Usage {
  Json references = Json::array();
  std::map<int, int> rooms;
  std::set<std::string> roles;
  int count = 0;
  std::string budget;
};
Usage DescribeUsage(const Sheet& sheet, int tile) {
  Usage use;
  for (const auto& [owner, counts] : sheet.uses[tile]) {
    int n = 0;
    for (const auto& [room, amount] : counts) {
      n += amount;
      use.rooms[room] += amount;
    }
    use.count += n;
    use.roles.insert(owner.role);
    use.references.push_back({{"id", owner.object},
                              {"name", owner.name},
                              {"role", owner.role},
                              {"source", owner.source},
                              {"palette", owner.palette},
                              {"count", n},
                              {"room_counts", RoomCounts(counts)}});
  }
  if (use.roles.empty())
    use.roles.insert("unknown");
  const bool protected_use = std::any_of(
      use.roles.begin(), use.roles.end(),
      [](const auto& role) { return role != "decal" && role != "unknown"; });
  if (protected_use)
    use.budget = "protected";
  else if (use.roles == std::set<std::string>{"decal"})
    use.budget = "discretionary_retirement_review";
  else
    use.budget = "unproven";
  return use;
}

using BitmapIndex = std::map<Bitmap, std::vector<Cell>>;
Json MatchingCells(const Catalog& catalog, const Cell& target,
                   const Sheet& sheet, const std::vector<Cell>& matches,
                   std::optional<int> selected_room, int& count) {
  Json rows = Json::array();
  for (const auto& match : matches) {
    if (match == target)
      continue;
    ++count;
    if (rows.size() >= 16)
      continue;
    const auto& other = catalog.sheets.at(match.first);
    Json common = Json::array();
    int common_count = 0, palette_half_matches = 0;
    bool selected_half = false;
    for (const auto& [room, slots] : sheet.room_slots) {
      auto resident = other.room_slots.find(room);
      if (resident == other.room_slots.end())
        continue;
      ++common_count;
      if (common.size() < 16)
        common.push_back(room);
      bool same_half = false;
      for (const auto& a : slots)
        for (const auto& b : resident->second)
          if (((a.high_palette_tiles >> target.second) & 1) ==
              ((b.high_palette_tiles >> match.second) & 1))
            same_half = true;
      if (same_half) {
        ++palette_half_matches;
        if (selected_room == room)
          selected_half = true;
      }
    }
    Json row = {{"storage", match.first},
                {"tile", match.second},
                {"identities", other.identities},
                {"same_storage_sheet", target.first == match.first},
                {"co_resident_room_count", common_count},
                {"co_resident_rooms_first_16", common},
                {"same_palette_half_room_count", palette_half_matches}};
    if (selected_room) {
      row["resident_in_selected_room"] =
          other.room_slots.contains(*selected_room);
      row["same_palette_half_in_selected_room"] = selected_half;
    }
    rows.push_back(std::move(row));
  }
  return rows;
}
}  // namespace

resources::CommandHandler::Descriptor
DungeonTile8CatalogCommandHandler::Describe() const {
  auto d = resources::CommandHandler::Describe();
  d.summary =
      "Trace dungeon BG Tile8 owners, resolved storage, replacement impact and "
      "reusable artwork";
  d.entries = {
      {"room", "Limit reported tiles to bindings resident in this room (hex)",
       ""},
      {"character", "Limit to one BG character 000..1FF in --room", ""},
      {"rooms",
       "Restrict traced room corpus to comma-separated hex IDs/ranges; default "
       "all",
       ""},
      {"sheet", "Resolved sheet ID (hex), including private row aliases", ""},
      {"budget",
       "Filter to protected, discretionary_retirement_review, or unproven", ""},
      {"world", "OOSG plane 0..3; global sheets are world-independent", ""},
      {"tile", "One sheet-local hex tile 00..3F", ""},
      {"tiles", "Comma-separated sheet-local hex tiles 00..3F", ""},
      {"strict", "Fail if any room, slot or draw owner could not be traced",
       ""}};
  return d;
}
absl::Status DungeonTile8CatalogCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  return ParseQuery(parser, 65536).status();
}
absl::Status DungeonTile8CatalogCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext context;
  return ExecuteWithContext(rom, parser, formatter, context);
}
absl::Status DungeonTile8CatalogCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation) {
  ASSIGN_OR_RETURN(const auto layout,
                   zelda3::ResolveDungeonRoomLayout(rom->vector()));
  ASSIGN_OR_RETURN(const auto q, ParseQuery(parser, layout.room_count));
  ASSIGN_OR_RETURN(const auto metadata, zelda3::LoadWallKitMetadata(*rom));
  ASSIGN_OR_RETURN(const auto streams, PrivateStreams(*rom, metadata));
  std::optional<zelda3::ProjectWallKitResolver> kits;
  zelda3::LoadOptions options;
  options.expand_rom = false;
  if (project_) {
    ASSIGN_OR_RETURN(auto gfx_layout,
                     invocation.compiled_build
                         ? core::ResolveGfxSheetLayout(
                               *rom, *project_, *invocation.compiled_build)
                         : core::ResolveGfxSheetLayout(*rom, *project_));
    if (gfx_layout.explicit_layout)
      options.gfx_sheet_layout = std::move(gfx_layout);
    if (!metadata && !project_->code_folder.empty()) {
      ASSIGN_OR_RETURN(kits,
                       zelda3::ProjectWallKitResolver::LoadFromCodeFolder(
                           project_->GetAbsolutePath(project_->code_folder)));
    }
  }
  auto data = std::make_unique<zelda3::GameData>();
  RETURN_IF_ERROR(zelda3::LoadGameData(*rom, *data, options));
  Catalog catalog;
  Json expanded = Json::array();
  const int sheet_capacity = data->gfx_sheet_layout
                                 ? data->gfx_sheet_layout->usable_sheet_count
                                 : data->gfx_sheet_table.count;
  const int first_expanded = data->gfx_sheet_window
                                 ? data->gfx_sheet_window->window_base
                                 : zelda3::kLegacyNumGfxSheets;
  const int expanded_count = data->gfx_sheet_window
                                 ? data->gfx_sheet_window->window_count
                                 : std::max(0, sheet_capacity - first_expanded);
  if (expanded_count > 0) {
    const int world_count =
        data->gfx_sheet_window ? data->gfx_sheet_window->world_count : 0;
    for (int plane = -1; plane < world_count; ++plane) {
      const auto world = plane < 0 ? std::optional<World>()
                                   : std::optional(static_cast<World>(plane));
      Json claimed = Json::array(), unclaimed = Json::array(),
           invalid = Json::array();
      for (int n = 0; n < expanded_count; ++n) {
        const int sheet = first_expanded + n;
        if (data->IsUnclaimedGraphicsSheetForWorld(sheet, world)) {
          unclaimed.push_back(sheet);
          continue;
        }
        auto origin = TableSheet(*rom, *data, sheet, world);
        if (origin.ok()) {
          RecordSheet(catalog.sheets[origin->key], *origin, -1, -1);
          claimed.push_back(sheet);
        } else {
          invalid.push_back(
              {{"sheet", sheet}, {"reason", origin.status().ToString()}});
          catalog.incomplete.push_back(
              {{"sheet", sheet},
               {"plane", plane},
               {"reason", origin.status().ToString()}});
        }
      }
      expanded.push_back({{"world", plane < 0 ? Json(nullptr) : Json(plane)},
                          {"capacity", expanded_count},
                          {"claimed_count", claimed.size()},
                          {"claimed", claimed},
                          {"unclaimed_count", unclaimed.size()},
                          {"unclaimed", unclaimed},
                          {"unresolved", invalid}});
    }
  }
  // A query about a sheet also reports non-resident global/world rows. A
  // private render row sharing its virtual ID remains a separate identity.
  if (q.sheet) {
    std::vector<std::optional<World>> planes;
    const bool window = data->gfx_sheet_window &&
                        data->gfx_sheet_window->ContainsSheet(*q.sheet);
    if (!window || !q.world)
      planes.push_back(std::nullopt);
    if (window) {
      for (int w = 0; w < data->gfx_sheet_window->world_count; ++w)
        if (!q.world || *q.world == w)
          planes.push_back(static_cast<World>(w));
    }
    for (auto plane : planes) {
      auto origin = TableSheet(*rom, *data, *q.sheet, plane);
      if (origin.ok())
        RecordSheet(catalog.sheets[origin->key], *origin, -1, -1);
      else
        catalog.incomplete.push_back(
            {{"sheet", *q.sheet},
             {"world", plane ? Json(static_cast<int>(*plane)) : Json(nullptr)},
             {"reason", origin.status().ToString()}});
    }
  }
  int requested = 0;
  for (int id = 0; id < layout.room_count; ++id) {
    if (!q.rooms.empty() && !q.rooms.contains(id))
      continue;
    ++requested;
    auto status =
        CollectRoom(*rom, id, q, *data, streams,
                    project_ && project_->IsOracleCompatible(), kits, catalog);
    if (!status.ok()) {
      if (q.room == id || !q.rooms.empty())
        return status;
      catalog.skipped.push_back({{"room", id}, {"reason", status.ToString()}});
    }
  }
  if (parser.HasFlag("strict") &&
      (!catalog.skipped.empty() || !catalog.incomplete.empty()))
    return absl::FailedPreconditionError(
        absl::StrFormat("%d skipped rooms, %d unresolved sources; rerun "
                        "without --strict for details",
                        catalog.skipped.size(), catalog.incomplete.size()));
  BitmapIndex index;
  for (const auto& [key, sheet] : catalog.sheets)
    for (int t = 0; t < 64; ++t)
      if (!Blank(sheet.pixels[t]))
        index[sheet.pixels[t]].emplace_back(key, t);
  Json tiles = Json::array();
  std::map<std::string, int> budget_counts;
  int with_matches = 0;
  for (const auto& [key, sheet] : catalog.sheets) {
    if (!MatchesQuery(sheet, q, *data))
      continue;
    for (int t = 0; t < 64; ++t) {
      if (!q.tiles.empty() && !q.tiles.contains(t))
        continue;
      if (q.room && !catalog.lens.contains({key, t}))
        continue;
      auto use = DescribeUsage(sheet, t);
      if (q.budget && use.budget != *q.budget)
        continue;
      int matches = 0;
      Json matching = Json::array();
      if (auto it = index.find(sheet.pixels[t]); it != index.end())
        matching = MatchingCells(catalog, {key, t}, sheet, it->second, q.room,
                                 matches);
      ++budget_counts[use.budget];
      if (matches)
        ++with_matches;
      Json tile = {
          {"storage", key},
          {"identities", sheet.identities},
          {"tile", t},
          {"roles", use.roles},
          {"budget", use.budget},
          {"reference_count", use.count},
          {"room_counts", RoomCounts(use.rooms)},
          {"references", std::move(use.references)},
          {"matching_tile_count", matches},
          {"matching_tiles", std::move(matching)},
          {"blank_indices", Blank(sheet.pixels[t])},
          {"resident_room_count", sheet.room_slots.size()},
          {"replacement_scope",
           sheet.identity_keys.size() > 1
               ? "aliased_backing_stream"
               : (sheet.identities[0]["source"] == "wkpm_row_stream" ||
                          sheet.identities[0]["source"] == "project_kit"
                      ? "private_kit_residents"
                      : "shared_sheet")}};
      if (q.room)
        tile["selected_room_reference_count"] = use.rooms[*q.room];
      tiles.push_back(std::move(tile));
    }
  }
  if (tiles.empty() && !q.budget)
    return absl::NotFoundError(
        "No resolved dungeon Tile8 matches these filters");
  Json coverage = {
      {"declared_rooms", layout.room_count},
      {"requested_rooms", requested},
      {"rooms_decoded", catalog.contexts.size()},
      {"skipped_rooms", catalog.skipped},
      {"unresolved_sources", catalog.incomplete},
      {"physical_sheets", catalog.sheets.size()},
      {"global_sheet_capacity", data->gfx_sheet_layout
                                    ? data->gfx_sheet_layout->usable_sheet_count
                                    : data->gfx_sheet_table.count},
      {"expanded_window", expanded},
      {"expanded_window_note",
       "Each unclaimed ID is one sheet table row, not 64 reusable Tile8 cells "
       "in a resident sheet."},
      {"scope",
       "Saved dungeon objects and ROM engine references under each room's "
       "default graphics entrance"},
      {"out_of_scope",
       {"alternate entrances and room states", "overworld/OBJ usage",
        "untraced custom assembly or animation"}},
      {"count_unit",
       "Unique owner/placed instance per character, source and palette in a "
       "room; aggregated over physical aliases"},
      {"matching",
       "Exact indexed 8x8 bitmap in traced or queried sheets; first 16 shown. "
       "Blank excluded. Same upload palette half is checked per co-resident "
       "room. No tilemap palette row, RGB, flip or behavioral equivalence "
       "assumed."}};
  Json report = {
      {"schema", "z3ed.dungeon-tile8-catalog.v1"},
      {"tool_revision", YAZE_BUILD_COMMIT},
      {"rom_role", invocation.compiled_build
                       ? "verified_compiled_output"
                       : (project_ ? "project_rom" : "standalone_rom")},
      {"rom_path", invocation.active_rom_path
                       ? invocation.active_rom_path->string()
                       : rom->filename()},
      {"rom_sha256",
       core::ComputeSourceArtifactSha256(std::string_view(
           reinterpret_cast<const char*>(rom->data()), rom->size()))},
      {"coverage", coverage},
      {"budget_counts", budget_counts},
      {"cells_with_existing_art_matches", with_matches},
      {"guidance",
       {{"protected",
         "Preserve live structural, interactive and engine graphics."},
        {"discretionary_retirement_review",
         "Review every named decoration and room before retiring shared art; "
         "an isolated kit limits replacement to its resident rooms."},
        {"unproven",
         "No proof of availability. Assess unresolved draw paths and other "
         "scenes before allocating."},
        {"reuse",
         "Inspect co-resident exact indexed matches first. Check palette "
         "row/half and behavior before reusing graphics."}}},
      {"room_bindings", std::move(catalog.contexts)},
      {"tiles", std::move(tiles)}};
  if (formatter.IsText()) {
    formatter.AddRawText(FormatDungeonTile8Report(report));
  } else {
    for (const auto& [k, v] : report.items())
      formatter.AddRawJsonField(k, v.dump());
  }
  return absl::OkStatus();
}
}  // namespace yaze::cli::handlers
