#include "cli/handlers/game/overworld_map_diff_commands.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "cli/handlers/game/entity_diff.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "cli/util/hex_util.h"
#include "nlohmann/json.hpp"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::cli::handlers {

namespace {

using json = nlohmann::ordered_json;

std::string HexId(int value, int width = 2) {
  return absl::StrFormat("0x%0*X", width, value);
}

std::string MapIdText(int map_id) {
  return absl::StrFormat("0x%02X", map_id);
}

bool SameEntity(const MapDiffEntity& lhs, const MapDiffEntity& rhs) {
  return lhs.kind == rhs.kind && lhs.id == rhs.id && lhs.x == rhs.x &&
         lhs.y == rhs.y && lhs.detail == rhs.detail;
}

// "sprite 0x41 (Soldier)", "entrance 0x12", "hole 0x12",
// "exit to room 0x0012" or "item 0x05 (Bomb)".
std::string EntityNoun(const MapDiffEntity& entity) {
  std::string noun;
  if (entity.kind == "exit") {
    noun =
        absl::StrFormat("exit to room %s", HexId(entity.id, entity.id_width));
  } else {
    noun = absl::StrFormat("%s %s", entity.kind,
                           HexId(entity.id, entity.id_width));
  }
  if (!entity.name.empty()) {
    absl::StrAppend(&noun, " (", entity.name, ")");
  }
  return noun;
}

std::string DetailSuffix(const MapDiffEntity& entity) {
  return entity.detail.empty() ? std::string()
                               : absl::StrCat(", ", entity.detail);
}

// Appends the sentences of one entity list. `where` is empty or a trailing
// clause such as " in game state beginning".
void AppendEntitySentences(const MapDiffEntityResult& result,
                           const std::string& where,
                           std::vector<std::string>* lines) {
  for (const MapDiffEntityRef& ref : result.removed) {
    lines->push_back(absl::StrFormat(
        "%s removed from (%d,%d)%s%s", EntityNoun(ref.entity), ref.entity.x,
        ref.entity.y, DetailSuffix(ref.entity), where));
  }
  for (const MapDiffEntityRef& ref : result.added) {
    lines->push_back(absl::StrFormat(
        "%s added at (%d,%d)%s%s", EntityNoun(ref.entity), ref.entity.x,
        ref.entity.y, DetailSuffix(ref.entity), where));
  }
  for (const MapDiffEntityChange& change : result.moved) {
    std::string line = absl::StrFormat(
        "%s moved from (%d,%d) to (%d,%d)", EntityNoun(change.after.entity),
        change.before.entity.x, change.before.entity.y, change.after.entity.x,
        change.after.entity.y);
    if (change.before.entity.detail != change.after.entity.detail) {
      absl::StrAppend(&line, " and changed from ", change.before.entity.detail,
                      " to ", change.after.entity.detail);
    }
    absl::StrAppend(&line, where);
    lines->push_back(std::move(line));
  }
  for (const MapDiffEntityChange& change : result.changed) {
    lines->push_back(
        absl::StrFormat("%s at (%d,%d) changed from %s to %s%s",
                        EntityNoun(change.after.entity), change.after.entity.x,
                        change.after.entity.y, change.before.entity.detail,
                        change.after.entity.detail, where));
  }
}

json EntityJson(const MapDiffEntityRef& ref) {
  json out;
  out["index"] = ref.index;
  out["kind"] = ref.entity.kind;
  out["id"] = HexId(ref.entity.id, ref.entity.id_width);
  if (!ref.entity.name.empty()) {
    out["name"] = ref.entity.name;
  }
  out["x"] = ref.entity.x;
  out["y"] = ref.entity.y;
  if (!ref.entity.detail.empty()) {
    out["detail"] = ref.entity.detail;
  }
  return out;
}

json EntityPlaceJson(const MapDiffEntityRef& ref) {
  json out;
  out["index"] = ref.index;
  out["x"] = ref.entity.x;
  out["y"] = ref.entity.y;
  if (!ref.entity.detail.empty()) {
    out["detail"] = ref.entity.detail;
  }
  return out;
}

// Fills the shared keys of one entity list: counts, then added, removed,
// moved and changed.
void FillEntityResultJson(const MapDiffEntityResult& result, json* out) {
  (*out)["before_count"] = result.before_count;
  (*out)["after_count"] = result.after_count;
  (*out)["added"] = json::array();
  for (const MapDiffEntityRef& ref : result.added) {
    (*out)["added"].push_back(EntityJson(ref));
  }
  (*out)["removed"] = json::array();
  for (const MapDiffEntityRef& ref : result.removed) {
    (*out)["removed"].push_back(EntityJson(ref));
  }
  (*out)["moved"] = json::array();
  for (const MapDiffEntityChange& change : result.moved) {
    json entry;
    entry["kind"] = change.after.entity.kind;
    entry["id"] = HexId(change.after.entity.id, change.after.entity.id_width);
    if (!change.after.entity.name.empty()) {
      entry["name"] = change.after.entity.name;
    }
    entry["from"] = EntityPlaceJson(change.before);
    entry["to"] = EntityPlaceJson(change.after);
    (*out)["moved"].push_back(std::move(entry));
  }
  (*out)["changed"] = json::array();
  for (const MapDiffEntityChange& change : result.changed) {
    json entry;
    entry["kind"] = change.after.entity.kind;
    entry["id"] = HexId(change.after.entity.id, change.after.entity.id_width);
    if (!change.after.entity.name.empty()) {
      entry["name"] = change.after.entity.name;
    }
    entry["x"] = change.after.entity.x;
    entry["y"] = change.after.entity.y;
    entry["index_before"] = change.before.index;
    entry["index_after"] = change.after.index;
    entry["detail_before"] = change.before.entity.detail;
    entry["detail_after"] = change.after.entity.detail;
    (*out)["changed"].push_back(std::move(entry));
  }
}

json BuildMapDiffJson(const MapDiffResult& diff) {
  json out;
  out["map"] = MapIdText(diff.map_id);
  out["changed"] = diff.HasChanges();
  out["categories"] = diff.ChangedCategories();
  out["changes"] = MapDiffSentences(diff);
  out["presence"] = {{"before", diff.before_present},
                     {"after", diff.after_present}};
  out["parent"] = {{"before", MapIdText(diff.parent_before)},
                   {"after", MapIdText(diff.parent_after)}};

  json tile16;
  tile16["compared"] = diff.tile_note.empty();
  if (!diff.tile16_bank_before.empty() || !diff.tile16_bank_after.empty()) {
    tile16["bank"] = {
        {"before", diff.tile16_bank_before.empty() ? "Shared ($3D:8000)"
                                                   : diff.tile16_bank_before},
        {"after", diff.tile16_bank_after.empty() ? "Shared ($3D:8000)"
                                                 : diff.tile16_bank_after},
    };
  }
  tile16["changed_cells"] = diff.tiles.size();
  tile16["cells"] = json::array();
  for (const MapDiffTileChange& cell : diff.tiles) {
    json entry;
    entry["x"] = cell.x;
    entry["y"] = cell.y;
    entry["before"] = HexId(cell.before, 4);
    entry["after"] = HexId(cell.after, 4);
    tile16["cells"].push_back(std::move(entry));
  }
  out["tile16"] = std::move(tile16);

  out["sprites"] = json::array();
  for (int state = 0; state < kMapDiffSpriteStates; ++state) {
    json entry;
    entry["state"] = MapDiffStateName(state);
    entry["state_index"] = state;
    FillEntityResultJson(diff.sprites[state], &entry);
    out["sprites"].push_back(std::move(entry));
  }

  json entrances;
  FillEntityResultJson(diff.entrances, &entrances);
  out["entrances"] = std::move(entrances);
  json exits;
  FillEntityResultJson(diff.exits, &exits);
  out["exits"] = std::move(exits);
  json items;
  FillEntityResultJson(diff.items, &items);
  out["items"] = std::move(items);

  out["notes"] = MapDiffNotes(diff);
  return out;
}

absl::Status ParseMapId(const std::string& text, int* map_id) {
  if (!util::ParseHexString(text, map_id)) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid map ID format: %s", text));
  }
  if (*map_id < 0) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Map ID out of range: %s", text));
  }
  return absl::OkStatus();
}

// One ROM's overworld, loaded once with the loader overworld-describe-map
// and overworld-list-sprites use.
struct LoadedOverworld {
  std::unique_ptr<zelda3::Overworld> overworld;
  int map_count = 0;
  std::vector<overworld::OverworldSprite> sprites;
};

absl::Status LoadOverworldForDiff(Rom* rom, LoadedOverworld* out) {
  if (rom == nullptr || !rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM is not loaded");
  }
  out->overworld = std::make_unique<zelda3::Overworld>(rom);
  RETURN_IF_ERROR(out->overworld->Load(rom));
  out->map_count = out->overworld->materialized_map_count();
  ASSIGN_OR_RETURN(out->sprites,
                   overworld::CollectOverworldSprites(
                       *out->overworld, overworld::SpriteQuery{}));
  return absl::OkStatus();
}

MapDiffSnapshot MakeMapDiffSnapshot(Rom* rom, LoadedOverworld& loaded,
                                    int map_id) {
  MapDiffSnapshot snapshot;
  snapshot.map_id = map_id;
  snapshot.parent = map_id;
  zelda3::Overworld& ow = *loaded.overworld;
  const auto* map =
      map_id < loaded.map_count ? ow.overworld_map(map_id) : nullptr;
  if (map == nullptr) {
    snapshot.present = false;
    return snapshot;
  }
  snapshot.parent = map->parent();
  const int world = zelda3::WorldForOverworldMap(map_id);
  if (ow.HasDedicatedWorldTile16(world)) {
    snapshot.tile16_bank = ow.Tile16BankLabelForWorld(world);
  }

  // Tile16 cells: locate the screen's top-left cell once, then read the
  // 32x32 block next to it.
  const auto origin = overworld::LocateScreenTile(ow, map_id, 0, 0);
  if (!origin.ok()) {
    snapshot.tile_error = std::string(origin.status().message());
  } else {
    snapshot.tiles.reserve(kMapDiffScreenTiles * kMapDiffScreenTiles);
    for (int y = 0; y < kMapDiffScreenTiles && snapshot.tile_error.empty();
         ++y) {
      for (int x = 0; x < kMapDiffScreenTiles; ++x) {
        overworld::AreaTileLocation cell = *origin;
        cell.world_x += x;
        cell.world_y += y;
        const auto tile = overworld::ReadAreaTile(ow, cell);
        if (!tile.ok()) {
          snapshot.tile_error = std::string(tile.status().message());
          break;
        }
        snapshot.tiles.push_back(*tile);
      }
    }
    if (!snapshot.tile_error.empty()) {
      snapshot.tiles.clear();
    }
  }

  for (const overworld::OverworldSprite& sprite : loaded.sprites) {
    if (sprite.map_id != map_id || sprite.phase < 0 ||
        sprite.phase >= kMapDiffSpriteStates) {
      continue;
    }
    MapDiffEntity entity;
    entity.kind = "sprite";
    entity.id = sprite.sprite_id;
    entity.x = sprite.local_x;
    entity.y = sprite.local_y;
    entity.name = sprite.sprite_name.value_or("");
    snapshot.sprites[sprite.phase].push_back(std::move(entity));
  }

  const auto add_entrance = [&](const zelda3::OverworldEntrance& entrance,
                                bool is_hole) {
    if (entrance.deleted || static_cast<int>(entrance.map_id_) != map_id) {
      return;
    }
    MapDiffEntity entity;
    entity.kind = is_hole ? "hole" : "entrance";
    entity.id = entrance.entrance_id_;
    entity.x = entrance.game_x_;
    entity.y = entrance.game_y_;
    if (!is_hole) {
      const zelda3::RoomEntrance indoor(rom, entrance.entrance_id_);
      if (indoor.load_status().ok()) {
        entity.detail = absl::StrFormat(
            "room 0x%04X, blockset 0x%02X, entry pixel (%u,%u), "
            "camera scroll (%u,%u), camera trigger (%u,%u), "
            "return door tilemap 0x%04X",
            static_cast<uint16_t>(indoor.room_), indoor.blockset_,
            indoor.x_position_, indoor.y_position_, indoor.camera_x_,
            indoor.camera_y_, indoor.camera_trigger_x_,
            indoor.camera_trigger_y_, static_cast<uint16_t>(indoor.exit_));
      }
    }
    snapshot.entrances.push_back(std::move(entity));
  };
  for (const zelda3::OverworldEntrance& entrance : ow.entrances()) {
    add_entrance(entrance, false);
  }
  for (const zelda3::OverworldEntrance& hole : ow.holes()) {
    add_entrance(hole, true);
  }

  const auto* exits = ow.exits();
  if (exits != nullptr) {
    for (const zelda3::OverworldExit& exit : *exits) {
      if (exit.deleted_ || static_cast<int>(exit.map_id_) != map_id) {
        continue;
      }
      MapDiffEntity entity;
      entity.kind = "exit";
      entity.id = exit.room_id_;
      entity.id_width = 4;
      entity.x = exit.game_x_;
      entity.y = exit.game_y_;
      entity.detail = absl::StrFormat(
          "player pixel (%u,%u), door types 0x%04X/0x%04X, "
          "camera scroll (%u,%u), camera center (%u,%u), VRAM 0x%04X",
          exit.x_player_, exit.y_player_, exit.door_type_1_, exit.door_type_2_,
          exit.x_scroll_, exit.y_scroll_, exit.x_camera_, exit.y_camera_,
          exit.map_pos_);
      snapshot.exits.push_back(std::move(entity));
    }
  }

  const auto& item_names = zelda3::Zelda3Labels::GetItemNames();
  for (const zelda3::OverworldItem& item : ow.all_items()) {
    if (item.deleted || static_cast<int>(item.room_map_id_) != map_id) {
      continue;
    }
    MapDiffEntity entity;
    entity.kind = "item";
    entity.id = item.id_;
    entity.x = item.game_x_;
    entity.y = item.game_y_;
    entity.detail = item.bg2_ ? "bg2" : "bg1";
    if (item.id_ < item_names.size()) {
      entity.name = item_names[item.id_];
    }
    snapshot.items.push_back(std::move(entity));
  }
  return snapshot;
}

}  // namespace

std::vector<MapDiffTileChange> DiffTile16Grids(
    const std::vector<uint16_t>& before, const std::vector<uint16_t>& after,
    int width) {
  std::vector<MapDiffTileChange> changes;
  if (width <= 0) {
    return changes;
  }
  const size_t count = std::min(before.size(), after.size());
  for (size_t index = 0; index < count; ++index) {
    if (before[index] == after[index]) {
      continue;
    }
    MapDiffTileChange change;
    change.x = static_cast<int>(index % static_cast<size_t>(width));
    change.y = static_cast<int>(index / static_cast<size_t>(width));
    change.before = before[index];
    change.after = after[index];
    changes.push_back(change);
  }
  return changes;
}

bool MapDiffEntityResult::HasChanges() const {
  return !added.empty() || !removed.empty() || !moved.empty() ||
         !changed.empty();
}

MapDiffEntityResult DiffMapEntities(const std::vector<MapDiffEntity>& before,
                                    const std::vector<MapDiffEntity>& after) {
  MapDiffEntityResult result;
  result.before_count = static_cast<int>(before.size());
  result.after_count = static_cast<int>(after.size());

  std::vector<size_t> before_left = AllEntityIndices(before.size());
  std::vector<size_t> after_left = AllEntityIndices(after.size());
  const auto ref = [](const std::vector<MapDiffEntity>& list, size_t index) {
    return MapDiffEntityRef{static_cast<int>(index), list[index]};
  };

  // Pass 1: identical entries are not changes.
  TakeExactPairs(before, after, &before_left, &after_left, SameEntity);

  // Pass 2: same kind, ID and place, different detail.
  for (const EntityPair& pair : TakeUniqueKeyPairs(
           before, after, &before_left, &after_left,
           [](const MapDiffEntity& entity) {
             return std::make_tuple(entity.kind, entity.id, entity.x, entity.y);
           })) {
    result.changed.push_back(
        {ref(before, pair.before), ref(after, pair.after)});
  }

  // Pass 3: same kind and ID, different place. Only when exactly one
  // candidate is left on each side.
  for (const EntityPair& pair :
       TakeUniqueKeyPairs(before, after, &before_left, &after_left,
                          [](const MapDiffEntity& entity) {
                            return std::make_tuple(entity.kind, entity.id);
                          })) {
    result.moved.push_back({ref(before, pair.before), ref(after, pair.after)});
  }

  for (size_t index : before_left) {
    result.removed.push_back(ref(before, index));
  }
  for (size_t index : after_left) {
    result.added.push_back(ref(after, index));
  }
  return result;
}

bool MapDiffResult::HasSpriteChanges() const {
  for (const MapDiffEntityResult& state : sprites) {
    if (state.HasChanges()) {
      return true;
    }
  }
  return false;
}

bool MapDiffResult::HasChanges() const {
  return !ChangedCategories().empty();
}

std::vector<std::string> MapDiffResult::ChangedCategories() const {
  std::vector<std::string> categories;
  if (before_present != after_present) {
    categories.push_back("presence");
  }
  if (before_present && after_present && parent_before != parent_after) {
    categories.push_back("area");
  }
  if (!tiles.empty()) {
    categories.push_back("tile16");
  }
  if (HasSpriteChanges()) {
    categories.push_back("sprites");
  }
  if (entrances.HasChanges()) {
    categories.push_back("entrances");
  }
  if (exits.HasChanges()) {
    categories.push_back("exits");
  }
  if (items.HasChanges()) {
    categories.push_back("items");
  }
  return categories;
}

MapDiffResult DiffMapSnapshots(const MapDiffSnapshot& before,
                               const MapDiffSnapshot& after) {
  MapDiffResult diff;
  diff.map_id = after.map_id;
  diff.before_present = before.present;
  diff.after_present = after.present;
  diff.parent_before = before.parent;
  diff.parent_after = after.parent;
  diff.tile16_bank_before = before.tile16_bank;
  diff.tile16_bank_after = after.tile16_bank;
  if (!before.present || !after.present) {
    // A map that exists in only one ROM has nothing to compare against.
    return diff;
  }

  if (!before.tile_error.empty() || !after.tile_error.empty()) {
    if (!before.tile_error.empty()) {
      diff.tile_note = absl::StrCat("baseline ROM: ", before.tile_error);
    }
    if (!after.tile_error.empty()) {
      if (!diff.tile_note.empty()) {
        absl::StrAppend(&diff.tile_note, "; ");
      }
      absl::StrAppend(&diff.tile_note, "ROM: ", after.tile_error);
    }
  } else {
    diff.tiles =
        DiffTile16Grids(before.tiles, after.tiles, kMapDiffScreenTiles);
  }

  for (int state = 0; state < kMapDiffSpriteStates; ++state) {
    diff.sprites[state] =
        DiffMapEntities(before.sprites[state], after.sprites[state]);
  }
  diff.entrances = DiffMapEntities(before.entrances, after.entrances);
  diff.exits = DiffMapEntities(before.exits, after.exits);
  diff.items = DiffMapEntities(before.items, after.items);
  return diff;
}

std::string MapDiffStateName(int state) {
  return overworld::SpritePhaseName(state);
}

std::vector<std::string> MapDiffSentences(const MapDiffResult& diff) {
  std::vector<std::string> lines;
  if (diff.before_present != diff.after_present) {
    lines.push_back(diff.after_present ? "map exists only in the after ROM"
                                       : "map exists only in the baseline ROM");
    return lines;
  }
  if (!diff.before_present) {
    return lines;
  }
  if (diff.parent_before != diff.parent_after) {
    lines.push_back(absl::StrFormat("area parent changed from %s to %s",
                                    MapIdText(diff.parent_before),
                                    MapIdText(diff.parent_after)));
  }
  for (const MapDiffTileChange& cell : diff.tiles) {
    lines.push_back(absl::StrFormat("tile16 at (%d,%d) changed from %s to %s",
                                    cell.x, cell.y, HexId(cell.before, 4),
                                    HexId(cell.after, 4)));
  }
  for (int state = 0; state < kMapDiffSpriteStates; ++state) {
    AppendEntitySentences(
        diff.sprites[state],
        absl::StrCat(" in game state ", MapDiffStateName(state)), &lines);
  }
  AppendEntitySentences(diff.entrances, "", &lines);
  AppendEntitySentences(diff.exits, "", &lines);
  AppendEntitySentences(diff.items, "", &lines);
  return lines;
}

std::vector<std::string> MapDiffNotes(const MapDiffResult& diff) {
  std::vector<std::string> notes;
  if (diff.tile16_bank_before != diff.tile16_bank_after) {
    notes.push_back(absl::StrFormat(
        "active tile16 bank changed from %s to %s",
        diff.tile16_bank_before.empty() ? "Shared ($3D:8000)"
                                        : diff.tile16_bank_before,
        diff.tile16_bank_after.empty() ? "Shared ($3D:8000)"
                                       : diff.tile16_bank_after));
  }
  if (!diff.tile_note.empty()) {
    notes.push_back(
        absl::StrCat("tile16 cells were not compared: ", diff.tile_note));
  }
  if (diff.before_present && diff.after_present &&
      diff.parent_after != diff.map_id) {
    notes.push_back(absl::StrFormat(
        "this screen belongs to area %s; the sprites of a multi-screen area "
        "are stored on its parent map",
        MapIdText(diff.parent_after)));
  }
  return notes;
}

absl::StatusOr<OverworldComparison> CompareOverworlds(Rom* before, Rom* after) {
  LoadedOverworld before_world;
  RETURN_IF_ERROR(LoadOverworldForDiff(before, &before_world));
  LoadedOverworld after_world;
  RETURN_IF_ERROR(LoadOverworldForDiff(after, &after_world));

  OverworldComparison result;
  const int map_count = std::max(before_world.map_count, after_world.map_count);
  result.maps.reserve(map_count);
  for (int map_id = 0; map_id < map_count; ++map_id) {
    const auto old_map = MakeMapDiffSnapshot(before, before_world, map_id);
    const auto new_map = MakeMapDiffSnapshot(after, after_world, map_id);
    result.maps.push_back(DiffMapSnapshots(old_map, new_map));
    if (old_map.tiles.empty() || old_map.tiles.size() != new_map.tiles.size())
      continue;
    const auto old_tiles = before_world.overworld->Tiles16ForMap(map_id);
    const auto new_tiles = after_world.overworld->Tiles16ForMap(map_id);
    int redrawn = 0;
    for (size_t i = 0; i < old_map.tiles.size(); ++i) {
      const uint16_t id = old_map.tiles[i];
      if (id == new_map.tiles[i] && id < old_tiles.size() &&
          id < new_tiles.size() && old_tiles[id] != new_tiles[id])
        ++redrawn;
    }
    if (redrawn)
      result.redrawn_cells[map_id] = redrawn;
  }
  return result;
}

std::string MapDiffJson(const MapDiffResult& diff) {
  return BuildMapDiffJson(diff).dump();
}

absl::Status OverworldMapDiffCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (!parser.GetString("baseline").has_value()) {
    return absl::InvalidArgumentError("Missing required --baseline argument");
  }
  if (parser.HasFlag("include-children") && !parser.GetString("map"))
    return absl::InvalidArgumentError("--include-children requires --map");
  const int selectors = (parser.GetString("map").has_value() ? 1 : 0) +
                        (parser.GetString("maps").has_value() ? 1 : 0) +
                        (parser.HasFlag("all") ? 1 : 0);
  if (selectors != 1) {
    return absl::InvalidArgumentError(
        "Pass exactly one of --map <hex id>, --maps <hex id,...> or --all");
  }
  return absl::OkStatus();
}

absl::Status OverworldMapDiffCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  const std::string baseline_path = parser.GetString("baseline").value_or("");
  Rom baseline;
  RETURN_IF_ERROR(baseline.LoadFromFile(baseline_path));
  // Both ROMs must decode expanded Tile16 pages the same way.
  const bool page_tile16 = parser.HasLyraWriteAdmission() ||
                           rom::EnvRequestsExperimentalPageTile16();
  if (page_tile16) {
    baseline.EnableExperimentalPageTile16();
    if (rom != nullptr) {
      rom->EnableExperimentalPageTile16();
    }
  }

  LoadedOverworld before_world;
  RETURN_IF_ERROR(LoadOverworldForDiff(&baseline, &before_world));
  LoadedOverworld after_world;
  RETURN_IF_ERROR(LoadOverworldForDiff(rom, &after_world));
  const int map_count = std::max(before_world.map_count, after_world.map_count);

  const bool all = parser.HasFlag("all");
  const bool single = parser.GetString("map").has_value();
  std::vector<int> map_ids;
  const auto check_range = [map_count](int map_id) {
    if (map_id >= map_count) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Map ID 0x%02X is out of range: both ROMs have at most 0x%02X maps",
          map_id, map_count));
    }
    return absl::OkStatus();
  };
  if (all) {
    for (int map_id = 0; map_id < map_count; ++map_id) {
      map_ids.push_back(map_id);
    }
  } else if (single) {
    int map_id = 0;
    RETURN_IF_ERROR(ParseMapId(*parser.GetString("map"), &map_id));
    RETURN_IF_ERROR(check_range(map_id));
    map_ids.push_back(map_id);
    if (parser.HasFlag("include-children")) {
      const auto belongs_to_target = [map_id](LoadedOverworld& loaded, int id) {
        const auto* screen = id < loaded.map_count
                                 ? loaded.overworld->overworld_map(id)
                                 : nullptr;
        return screen && screen->parent() == map_id;
      };
      for (int id = 0; id < map_count; ++id) {
        if (id != map_id && (belongs_to_target(before_world, id) ||
                             belongs_to_target(after_world, id)))
          map_ids.push_back(id);
      }
    }
  } else {
    const std::string list = parser.GetString("maps").value_or("");
    for (absl::string_view part :
         absl::StrSplit(list, ',', absl::SkipWhitespace())) {
      int map_id = 0;
      RETURN_IF_ERROR(
          ParseMapId(std::string(absl::StripAsciiWhitespace(part)), &map_id));
      RETURN_IF_ERROR(check_range(map_id));
      if (std::find(map_ids.begin(), map_ids.end(), map_id) == map_ids.end()) {
        map_ids.push_back(map_id);
      }
    }
    if (map_ids.empty()) {
      return absl::InvalidArgumentError("--maps needs at least one map ID");
    }
    std::sort(map_ids.begin(), map_ids.end());
  }

  std::vector<MapDiffResult> diffs;
  diffs.reserve(map_ids.size());
  for (int map_id : map_ids) {
    diffs.push_back(
        DiffMapSnapshots(MakeMapDiffSnapshot(&baseline, before_world, map_id),
                         MakeMapDiffSnapshot(rom, after_world, map_id)));
  }

  std::vector<std::string> changed_ids;
  for (const MapDiffResult& diff : diffs) {
    if (diff.HasChanges()) {
      changed_ids.push_back(MapIdText(diff.map_id));
    }
  }

  if (formatter.IsJson()) {
    json report;
    report["baseline"] = baseline_path;
    report["mode"] = all ? "all" : (single ? "map" : "maps");
    if (parser.HasFlag("include-children"))
      report["mode"] = "area";
    report["units"] =
        "x/y are 16px cells from the top-left of the map the entry is stored "
        "on; tile16 x/y are 0-31 inside the 32x32 screen";
    report["compared"] = diffs.size();
    report["changed_maps"] = changed_ids;
    if (all) {
      report["details"] = json::array();
      report["tile16_not_compared"] = json::array();
      for (const MapDiffResult& diff : diffs) {
        if (!diff.tile_note.empty()) {
          json entry;
          entry["map"] = MapIdText(diff.map_id);
          entry["reason"] = diff.tile_note;
          report["tile16_not_compared"].push_back(std::move(entry));
        }
        if (!diff.HasChanges()) {
          continue;
        }
        json entry;
        entry["map"] = MapIdText(diff.map_id);
        entry["categories"] = diff.ChangedCategories();
        report["details"].push_back(std::move(entry));
      }
    } else {
      report["maps"] = json::array();
      for (const MapDiffResult& diff : diffs) {
        report["maps"].push_back(BuildMapDiffJson(diff));
      }
    }
    for (auto it = report.begin(); it != report.end(); ++it) {
      formatter.AddRawJsonField(it.key(), it.value().dump());
    }
    return absl::OkStatus();
  }

  std::string text;
  if (all) {
    // Only the ids that differ, one per line. A map whose Tile16 cells could
    // not be read is named in a note so it is not mistaken for "unchanged".
    for (const std::string& id : changed_ids) {
      absl::StrAppend(&text, id, "\n");
    }
    for (const MapDiffResult& diff : diffs) {
      if (!diff.tile_note.empty()) {
        absl::StrAppend(&text, "note: map ", MapIdText(diff.map_id),
                        ": tile16 cells were not compared: ", diff.tile_note,
                        "\n");
      }
    }
  } else {
    for (const MapDiffResult& diff : diffs) {
      const std::string prefix =
          single ? std::string()
                 : absl::StrFormat("map %s: ", MapIdText(diff.map_id));
      const std::vector<std::string> lines = MapDiffSentences(diff);
      if (lines.empty()) {
        absl::StrAppend(&text, "map ", MapIdText(diff.map_id),
                        ": no changes\n");
      }
      for (const std::string& line : lines) {
        absl::StrAppend(&text, prefix, line, "\n");
      }
      for (const std::string& note : MapDiffNotes(diff)) {
        absl::StrAppend(&text, prefix, "note: ", note, "\n");
      }
    }
  }
  formatter.AddRawText(text);
  return absl::OkStatus();
}

}  // namespace yaze::cli::handlers
