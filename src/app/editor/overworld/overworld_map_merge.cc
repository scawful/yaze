#include "app/editor/overworld/overworld_map_merge.h"

#include <algorithm>
#include <set>
#include <tuple>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "util/macro.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {

namespace {

struct PropertyField {
  OverworldPropertyField field;
  int count;
};

// Area size is not a property here: it decides which maps an area covers.
constexpr PropertyField kFields[] = {
    {OverworldPropertyField::kAreaGraphics, 1},
    {OverworldPropertyField::kAreaPalette, 1},
    {OverworldPropertyField::kMainPalette, 1},
    {OverworldPropertyField::kSpriteGraphics, 3},
    {OverworldPropertyField::kSpritePalette, 3},
    {OverworldPropertyField::kAnimatedGraphics, 1},
    {OverworldPropertyField::kCustomTileset, 8},
    {OverworldPropertyField::kMessageId, 1},
    {OverworldPropertyField::kMusic, 4},
    {OverworldPropertyField::kMosaic, 1},
    {OverworldPropertyField::kMosaicExpanded, 4},
    {OverworldPropertyField::kAreaSpecificBgColor, 1},
    {OverworldPropertyField::kSubscreenOverlay, 1},
};
constexpr PropertyField kScreenFields[] = {
    {OverworldPropertyField::kScreenAppearance, 1},
    {OverworldPropertyField::kScreenColor, 128},
};

auto Key(const OverworldMapEntrance& entry) {
  const auto& r = entry.record;
  return std::tuple(r.is_hole_, r.map_id_, r.map_pos_, r.x_, r.y_,
                    r.entrance_id_);
}

auto Key(const OverworldMapExit& entry) {
  const auto& r = entry.record;
  return std::tuple(r.room_id_, r.map_id_, r.map_pos_, r.x_player_, r.y_player_,
                    r.x_scroll_, r.y_scroll_, r.x_camera_, r.y_camera_,
                    r.scroll_mod_x_, r.scroll_mod_y_, r.door_type_1_,
                    r.door_type_2_);
}

template <typename Record>
void SortRecords(std::vector<Record>& records) {
  std::stable_sort(
      records.begin(), records.end(),
      [](const Record& a, const Record& b) { return Key(a) < Key(b); });
}

template <typename Record>
bool SameRecords(const std::vector<Record>& a, const std::vector<Record>& b) {
  return std::equal(
      a.begin(), a.end(), b.begin(), b.end(),
      [](const Record& x, const Record& y) { return Key(x) == Key(y); });
}

// Who changed one value. The rule every part follows.
template <typename Same>
BringInPartState StateOf(bool has_base, Same same) {
  enum { kBase, kTheirs, kMine };
  const bool agree = same(kTheirs, kMine);
  if (!has_base)
    return agree ? BringInPartState::kSame : BringInPartState::kConflict;
  const bool theirs_changed = !same(kBase, kTheirs);
  if (agree) {
    return theirs_changed ? BringInPartState::kBroughtIn
                          : BringInPartState::kSame;
  }
  if (!theirs_changed)
    return BringInPartState::kMine;
  return same(kBase, kMine) ? BringInPartState::kTheirs
                            : BringInPartState::kConflict;
}

BringInPartState CellState(const OverworldMapDocument* base,
                           const OverworldMapDocument& theirs,
                           const OverworldMapDocument& mine, size_t cell) {
  return StateOf(base != nullptr, [&](int a, int b) {
    const auto& value = [&](int who) -> const OverworldMapCell& {
      return (who == 0 ? *base : who == 1 ? theirs : mine).cells[cell];
    };
    return value(a) == value(b);
  });
}

BringInPartState TilesState(const OverworldMapDocument* base,
                            const OverworldMapDocument& theirs,
                            const OverworldMapDocument& mine) {
  bool ready = false, brought = false, kept = false;
  for (size_t i = 0; i < mine.cells.size(); ++i) {
    switch (CellState(base, theirs, mine, i)) {
      case BringInPartState::kConflict:
        return BringInPartState::kConflict;
      case BringInPartState::kTheirs:
        ready = true;
        break;
      case BringInPartState::kBroughtIn:
        brought = true;
        break;
      case BringInPartState::kMine:
        kept = true;
        break;
      case BringInPartState::kSame:
        break;
    }
  }
  return ready     ? BringInPartState::kTheirs
         : brought ? BringInPartState::kBroughtIn
         : kept    ? BringInPartState::kMine
                   : BringInPartState::kSame;
}

void TakePart(OverworldMapPart part, const OverworldMapDocument& from,
              OverworldMapDocument* to) {
  switch (part) {
    case OverworldMapPart::kTiles:
      to->cells = from.cells;
      break;
    case OverworldMapPart::kSprites:
      to->sprites = from.sprites;
      break;
    case OverworldMapPart::kItems:
      to->items = from.items;
      break;
    case OverworldMapPart::kEntrances:
      to->entrances = from.entrances;
      break;
    case OverworldMapPart::kExits:
      to->exits = from.exits;
      break;
    case OverworldMapPart::kProperties:
      to->properties = from.properties;
      break;
  }
}

std::string CountChange(size_t from, size_t to, const char* noun) {
  return from == to ? absl::StrFormat("%zu %s changed", to, noun)
                    : absl::StrFormat("%zu > %zu %s", from, to, noun);
}

}  // namespace

std::pair<int, int> OverworldMapCellPosition(const OverworldMapDocument& map,
                                             size_t cell) {
  const int page = map.pages[cell / kOverworldMapCellsPerPage] % 64;
  const int local = static_cast<int>(cell % kOverworldMapCellsPerPage);
  return {(page % 8) * 32 + local % 32, (page / 8) * 32 + local / 32};
}

const char* OverworldMapPartName(OverworldMapPart part) {
  switch (part) {
    case OverworldMapPart::kTiles:
      return "Tiles";
    case OverworldMapPart::kSprites:
      return "Sprites";
    case OverworldMapPart::kItems:
      return "Items";
    case OverworldMapPart::kEntrances:
      return "Entrances";
    case OverworldMapPart::kExits:
      return "Exits";
    case OverworldMapPart::kProperties:
      return "Properties";
  }
  return "";
}

int OverworldAreaOf(const zelda3::Overworld& overworld, int map_id) {
  const auto* map = overworld.overworld_map(map_id);
  if (!map)
    return map_id;
  const int parent = map->parent();
  // Unused special maps can name a parent in another world. They stand alone.
  return overworld.overworld_map(parent) && parent / 64 == map_id / 64 ? parent
                                                                       : map_id;
}

OverworldMapReader::OverworldMapReader(zelda3::Overworld& overworld)
    : overworld_(overworld) {
  for (int phase = 0; phase < 3; ++phase)
    sprites_[phase] = overworld.sprites(phase);
}

std::vector<int> OverworldMapReader::Areas() const {
  std::set<int> areas;
  for (int map = 0; map < overworld_.materialized_map_count(); ++map)
    areas.insert(OverworldAreaOf(overworld_, map));
  return {areas.begin(), areas.end()};
}

OverworldCellWords OverworldMapReader::Words(int page, uint16_t tile) {
  const auto [it, added] = page_words_.try_emplace({page, tile});
  if (!added)
    return it->second;
  auto definition = overworld_.HasPageTile16Override(page, tile)
                        ? overworld_.FindPageTile16Definition(page, tile)
                        : std::nullopt;
  if (!definition) {
    const auto& bank = overworld_.tiles16_for_map_base(page);
    if (tile < bank.size())
      definition = bank[tile];
  }
  if (definition) {
    it->second = {gfx::TileInfoToWord(definition->tile0_),
                  gfx::TileInfoToWord(definition->tile1_),
                  gfx::TileInfoToWord(definition->tile2_),
                  gfx::TileInfoToWord(definition->tile3_)};
  }
  return it->second;
}

absl::StatusOr<OverworldMapDocument> OverworldMapReader::Read(int area) {
  const auto* parent = overworld_.overworld_map(area);
  if (!parent)
    return absl::NotFoundError(
        absl::StrFormat("Map $%02X is not in this copy", area));
  OverworldMapDocument out;
  out.map_id = area;
  out.area_size = static_cast<int>(parent->area_size());
  const int world_start = area / 64 * 64;
  const int world_end =
      std::min(world_start + 64, overworld_.materialized_map_count());
  for (int page = world_start; page < world_end; ++page) {
    if (OverworldAreaOf(overworld_, page) == area)
      out.pages.push_back(page);
  }
  const auto in_area = [&](int map_id) {
    return OverworldAreaOf(overworld_, map_id) == area;
  };

  const auto& tiles = overworld_.GetMapTiles(area / 64);
  out.cells.resize(out.pages.size() * kOverworldMapCellsPerPage);
  for (size_t i = 0; i < out.cells.size(); ++i) {
    const auto [x, y] = OverworldMapCellPosition(out, i);
    if (x >= static_cast<int>(tiles.size()) ||
        y >= static_cast<int>(tiles[x].size()))
      continue;
    auto& cell = out.cells[i];
    cell.tile = tiles[x][y];
    cell.words = Words(out.pages[i / kOverworldMapCellsPerPage], cell.tile);
  }

  for (int phase = 0; phase < 3; ++phase) {
    for (const auto& sprite : sprites_[phase]) {
      if (sprite.deleted() || !in_area(sprite.map_id()))
        continue;
      out.sprites.push_back({phase, sprite.nx(), sprite.ny(), sprite.id(),
                             sprite.overworld_x_flags(),
                             sprite.overworld_y_flags()});
    }
  }
  std::sort(out.sprites.begin(), out.sprites.end());

  for (const auto& item : overworld_.all_items()) {
    if (!item.deleted && in_area(item.room_map_id_)) {
      out.items.push_back(
          {item.x_, item.y_, item.room_map_id_, item.id_, item.bg2_});
    }
  }
  std::sort(out.items.begin(), out.items.end());

  const auto add_entrances = [&](const auto& records) {
    for (size_t row = 0; row < records.size(); ++row) {
      if (!records[row].deleted && in_area(records[row].map_id_))
        out.entrances.push_back({records[row], static_cast<int>(row)});
    }
  };
  add_entrances(*overworld_.mutable_entrances());
  // A merged layout keeps the retired hole table only to prove it untouched.
  if (!overworld_.holes_merged_with_entrances())
    add_entrances(*overworld_.mutable_holes());
  SortRecords(out.entrances);

  const auto& exits = *overworld_.exits();
  for (size_t row = 0; row < exits.size(); ++row) {
    if (!exits[row].deleted_ && in_area(exits[row].map_id_))
      out.exits.push_back({exits[row], static_cast<int>(row)});
  }
  SortRecords(out.exits);

  const MapPropertiesSystem properties(&overworld_, overworld_.rom());
  const auto read = [&](int page, const PropertyField& field) -> absl::Status {
    for (int index = 0; index < field.count; ++index) {
      ASSIGN_OR_RETURN(
          const int value,
          properties.ReadPropertyValue(
              {.map_id = page, .field = field.field, .index = index}));
      out.properties.push_back({page, field.field, index, value});
    }
    return absl::OkStatus();
  };
  for (int page : out.pages) {
    const auto* map = overworld_.overworld_map(page);
    const bool own_screen = map->uses_native_screen_appearance();
    // Other pages repeat their parent unless they carry their own look.
    if (page == area || own_screen) {
      for (const auto& field : kFields)
        RETURN_IF_ERROR(read(page, field));
    }
    if (own_screen) {
      for (const auto& field : kScreenFields)
        RETURN_IF_ERROR(read(page, field));
    }
  }
  return out;
}

bool SameOverworldMapPart(OverworldMapPart part, const OverworldMapDocument& a,
                          const OverworldMapDocument& b) {
  switch (part) {
    case OverworldMapPart::kTiles:
      return a.cells == b.cells;
    case OverworldMapPart::kSprites:
      return a.sprites == b.sprites;
    case OverworldMapPart::kItems:
      return a.items == b.items;
    case OverworldMapPart::kEntrances:
      return SameRecords(a.entrances, b.entrances);
    case OverworldMapPart::kExits:
      return SameRecords(a.exits, b.exits);
    case OverworldMapPart::kProperties:
      return a.properties == b.properties;
  }
  return true;
}

OverworldMapPartStates CompareOverworldMaps(const OverworldMapDocument* base,
                                            const OverworldMapDocument& theirs,
                                            const OverworldMapDocument& mine) {
  OverworldMapPartStates out{};
  for (size_t i = 0; i < kOverworldMapPartCount; ++i) {
    const auto part = static_cast<OverworldMapPart>(i);
    if (part == OverworldMapPart::kTiles) {
      out[i] = TilesState(base, theirs, mine);
      continue;
    }
    out[i] = StateOf(base != nullptr, [&](int a, int b) {
      const auto& value = [&](int who) -> const OverworldMapDocument& {
        return who == 0 ? *base : who == 1 ? theirs : mine;
      };
      return SameOverworldMapPart(part, value(a), value(b));
    });
  }
  return out;
}

absl::StatusOr<OverworldMapDocument> MergeOverworldMap(
    const OverworldMapDocument* base, const OverworldMapDocument& theirs,
    const OverworldMapDocument& mine, const OverworldMapPartChoices& choices) {
  if (!theirs.SameArea(mine) || (base && !base->SameArea(mine)))
    return absl::FailedPreconditionError(absl::StrFormat(
        "Map $%02X covers a different area in the two copies", mine.map_id));
  const auto states = CompareOverworldMaps(base, theirs, mine);
  std::vector<std::string> undecided;
  OverworldMapDocument out = mine;
  for (size_t i = 0; i < kOverworldMapPartCount; ++i) {
    const auto part = static_cast<OverworldMapPart>(i);
    if (choices[i] == BringInPartChoice::kMine ||
        (states[i] != BringInPartState::kTheirs &&
         states[i] != BringInPartState::kConflict))
      continue;
    if (states[i] == BringInPartState::kConflict &&
        choices[i] == BringInPartChoice::kDefault) {
      undecided.emplace_back(OverworldMapPartName(part));
      continue;
    }
    if (part != OverworldMapPart::kTiles) {
      TakePart(part, theirs, &out);
      continue;
    }
    for (size_t cell = 0; cell < out.cells.size(); ++cell) {
      const auto state = CellState(base, theirs, mine, cell);
      if (state == BringInPartState::kTheirs ||
          state == BringInPartState::kConflict)
        out.cells[cell] = theirs.cells[cell];
    }
  }
  if (!undecided.empty())
    return absl::FailedPreconditionError(absl::StrFormat(
        "Both sides changed map $%02X. Pick mine or theirs for: %s",
        mine.map_id, absl::StrJoin(undecided, ", ")));
  return out;
}

std::string DescribeOverworldMapPartChange(OverworldMapPart part,
                                           const OverworldMapDocument& from,
                                           const OverworldMapDocument& to) {
  if (SameOverworldMapPart(part, from, to))
    return "no change";
  switch (part) {
    case OverworldMapPart::kTiles: {
      size_t moved = 0, redrawn = 0;
      for (size_t i = 0; i < std::min(from.cells.size(), to.cells.size());
           ++i) {
        if (from.cells[i].tile != to.cells[i].tile)
          ++moved;
        else if (from.cells[i].words != to.cells[i].words)
          ++redrawn;
      }
      std::vector<std::string> out;
      if (moved)
        out.push_back(absl::StrFormat("%zu tiles", moved));
      if (redrawn)
        out.push_back(absl::StrFormat("%zu redrawn", redrawn));
      return absl::StrJoin(out, ", ");
    }
    case OverworldMapPart::kSprites: {
      std::vector<OverworldMapSprite> added, removed;
      std::set_difference(to.sprites.begin(), to.sprites.end(),
                          from.sprites.begin(), from.sprites.end(),
                          std::back_inserter(added));
      std::set_difference(from.sprites.begin(), from.sprites.end(),
                          to.sprites.begin(), to.sprites.end(),
                          std::back_inserter(removed));
      if (added.size() == 1 && removed.empty())
        return absl::StrCat(zelda3::ResolveSpriteName(added[0].id), " added");
      if (removed.size() == 1 && added.empty())
        return absl::StrCat(zelda3::ResolveSpriteName(removed[0].id),
                            " removed");
      return CountChange(from.sprites.size(), to.sprites.size(), "sprites");
    }
    case OverworldMapPart::kItems:
      return CountChange(from.items.size(), to.items.size(), "items");
    case OverworldMapPart::kEntrances:
      return CountChange(from.entrances.size(), to.entrances.size(),
                         "entrances");
    case OverworldMapPart::kExits:
      return CountChange(from.exits.size(), to.exits.size(), "exits");
    case OverworldMapPart::kProperties: {
      std::vector<std::string> names;
      for (size_t i = 0;
           i < std::min(from.properties.size(), to.properties.size()); ++i) {
        if (from.properties[i] == to.properties[i])
          continue;
        const std::string name =
            OverworldPropertyFieldName(to.properties[i].field);
        if (std::find(names.begin(), names.end(), name) == names.end())
          names.push_back(name);
      }
      return absl::StrJoin(names, ", ");
    }
  }
  return "";
}

}  // namespace yaze::editor
