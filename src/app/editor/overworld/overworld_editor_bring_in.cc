// Puts one merged map into the open overworld as a single Undo step.

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/overworld/entity/entity_mutation_service.h"
#include "app/editor/overworld/entity/entity_operations.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/overworld_map_merge.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "util/macro.h"

namespace yaze::editor {

namespace {

// One side of a tile change: painted cells, shared Tile16 drawings and, where
// the layout has them, the drawings that belong to single pages.
struct TileSnapshot {
  struct Cell {
    int x;
    int y;
    uint16_t tile;
  };
  struct Definition {
    uint16_t tile;
    gfx::Tile16 value;
  };
  int world = 0;
  std::vector<Cell> cells;
  std::vector<Definition> definitions;
  std::vector<uint16_t> pages;
  std::vector<rom::NativePageTile16Definition> page_rows;
};

struct TilePlan {
  TileSnapshot before;
  TileSnapshot after;
};

OverworldCellWords WordsOf(const gfx::Tile16& tile) {
  return {gfx::TileInfoToWord(tile.tile0_), gfx::TileInfoToWord(tile.tile1_),
          gfx::TileInfoToWord(tile.tile2_), gfx::TileInfoToWord(tile.tile3_)};
}

gfx::Tile16 TileOf(const OverworldCellWords& words) {
  return gfx::Tile16(
      gfx::WordToTileInfo(words[0]), gfx::WordToTileInfo(words[1]),
      gfx::WordToTileInfo(words[2]), gfx::WordToTileInfo(words[3]));
}

// Maps outside `area` that draw a Tile16 from the same shared bank.
std::vector<int> OtherMapsUsing(zelda3::Overworld& overworld,
                                const OverworldMapDocument& area,
                                const std::vector<gfx::Tile16>* bank,
                                uint16_t tile) {
  std::vector<int> found;
  for (int map = 0; map < overworld.materialized_map_count(); ++map) {
    if (std::find(area.pages.begin(), area.pages.end(), map) !=
            area.pages.end() ||
        overworld.mutable_tiles16_for_world(map / 64) != bank ||
        overworld.HasPageTile16Override(map, tile))
      continue;
    const auto& tiles = overworld.GetMapTiles(map / 64);
    const int left = (map % 8) * 32;
    const int top = (map % 64 / 8) * 32;
    bool used = false;
    for (int x = left; x < left + 32 && x < static_cast<int>(tiles.size());
         ++x) {
      const auto& column = tiles[x];
      const int bottom = std::min(top + 32, static_cast<int>(column.size()));
      if (top < bottom &&
          std::find(column.begin() + top, column.begin() + bottom, tile) !=
              column.begin() + bottom) {
        used = true;
        break;
      }
    }
    if (used)
      found.push_back(map);
  }
  return found;
}

// Whether an area coming in at the same time shows this shared Tile16 only as
// `words`. A cell painted here with the old drawing says no.
bool WantsDrawing(const zelda3::Overworld& overworld,
                  const std::map<int, OverworldMapDocument>& together, int area,
                  uint16_t tile, const OverworldCellWords& words) {
  const auto found = together.find(area);
  if (found == together.end())
    return false;
  const auto& map = found->second;
  for (size_t i = 0; i < map.cells.size(); ++i) {
    if (map.cells[i].tile == tile && map.cells[i].words != words &&
        !overworld.HasPageTile16Override(
            map.pages[i / kOverworldMapCellsPerPage], tile))
      return false;
  }
  return true;
}

// Finds every cell and Tile16 drawing the merged map needs. A drawing other
// maps share is never changed under them, and nothing is changed here.
absl::StatusOr<TilePlan> PlanTiles(
    zelda3::Overworld& mine, const OverworldMapSource& source,
    const OverworldMapDocument& now, const OverworldMapDocument& target,
    const std::function<bool(int x, int y)>& is_terrain) {
  TilePlan plan;
  const int world = now.map_id / 64;
  plan.before.world = plan.after.world = world;
  auto* bank = mine.mutable_tiles16_for_world(world);
  const bool page_drawings =
      now.map_id >= 0x80 && mine.descriptor_layout().revision == 5;

  // Keyed by page and tile; shared drawings use page -1.
  std::map<std::pair<int, uint16_t>, OverworldCellWords> wanted;
  std::set<std::pair<int, uint16_t>> redrawn;
  for (size_t i = 0; i < target.cells.size(); ++i) {
    const auto& cell = target.cells[i];
    const auto [x, y] = OverworldMapCellPosition(target, i);
    if (cell.tile != now.cells[i].tile) {
      if (is_terrain(x, y)) {
        return absl::FailedPreconditionError(
            "Their tiles cover project terrain, which this can't change");
      }
      plan.before.cells.push_back({x, y, now.cells[i].tile});
      plan.after.cells.push_back({x, y, cell.tile});
    }
    if (cell.tile >= bank->size()) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Tile $%03X is not in this project's tile bank", cell.tile));
    }
    const int page = target.pages[i / kOverworldMapCellsPerPage];
    const std::pair key{page_drawings ? page : -1, cell.tile};
    const auto [it, added] = wanted.try_emplace(key, cell.words);
    if (!added && it->second != cell.words) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Tile $%03X is drawn differently in the two copies "
                          "and this map needs both",
                          cell.tile));
    }
    if (added) {
      const auto own = mine.HasPageTile16Override(page, cell.tile)
                           ? mine.FindPageTile16Definition(page, cell.tile)
                           : std::nullopt;
      if (WordsOf(own ? *own : (*bank)[cell.tile]) != cell.words)
        redrawn.insert(key);
    }
  }

  if (page_drawings) {
    std::set<uint16_t> pages;
    for (const auto& [page, tile] : redrawn)
      pages.insert(static_cast<uint16_t>(page));
    plan.before.pages.assign(pages.begin(), pages.end());
    plan.after.pages = plan.before.pages;
    for (const auto& row : mine.page_tile16()) {
      if (!pages.contains(row.map_id))
        continue;
      plan.before.page_rows.push_back(row);
      if (!redrawn.contains({row.map_id, row.tile_id}))
        plan.after.page_rows.push_back(row);
    }
    for (const auto& key : redrawn) {
      rom::NativePageTile16Definition row{};
      row.map_id = static_cast<uint16_t>(key.first);
      row.tile_id = key.second;
      row.words = wanted.at(key);
      plan.after.page_rows.push_back(row);
    }
    return plan;
  }

  for (const auto& key : redrawn) {
    const uint16_t tile = key.second;
    if (source.base) {
      const auto& old = source.base->tiles16_for_map_base(now.map_id);
      if (tile < old.size() && WordsOf(old[tile]) != WordsOf((*bank)[tile])) {
        return absl::FailedPreconditionError(
            absl::StrFormat("Tile $%03X was redrawn here too", tile));
      }
    }
    auto others = OtherMapsUsing(mine, now, bank, tile);
    std::erase_if(others, [&](int map) {
      return source.together &&
             WantsDrawing(mine, *source.together, OverworldAreaOf(mine, map),
                          tile, wanted.at(key));
    });
    if (!others.empty()) {
      std::vector<std::string> names;
      for (size_t i = 0; i < std::min<size_t>(others.size(), 4); ++i)
        names.push_back(absl::StrFormat("$%02X", others[i]));
      if (others.size() > names.size())
        names.push_back(
            absl::StrFormat("%zu more", others.size() - names.size()));
      return absl::FailedPreconditionError(
          absl::StrFormat("Tile $%03X was redrawn there, which also changes "
                          "map %s, which isn't taking that change",
                          tile, absl::StrJoin(names, ", ")));
    }
    plan.before.definitions.push_back({tile, (*bank)[tile]});
    plan.after.definitions.push_back({tile, TileOf(wanted.at(key))});
  }
  return plan;
}

bool Same(const zelda3::OverworldEntrance& a,
          const zelda3::OverworldEntrance& b) {
  return a.is_hole_ == b.is_hole_ && a.map_id_ == b.map_id_ &&
         a.map_pos_ == b.map_pos_ && a.x_ == b.x_ && a.y_ == b.y_ &&
         a.entrance_id_ == b.entrance_id_;
}

bool Same(const zelda3::OverworldExit& a, const zelda3::OverworldExit& b) {
  return a.room_id_ == b.room_id_ && a.map_id_ == b.map_id_ &&
         a.map_pos_ == b.map_pos_ && a.x_player_ == b.x_player_ &&
         a.y_player_ == b.y_player_ && a.x_scroll_ == b.x_scroll_ &&
         a.y_scroll_ == b.y_scroll_ && a.x_camera_ == b.x_camera_ &&
         a.y_camera_ == b.y_camera_ && a.scroll_mod_x_ == b.scroll_mod_x_ &&
         a.scroll_mod_y_ == b.scroll_mod_y_ &&
         a.door_type_1_ == b.door_type_1_ && a.door_type_2_ == b.door_type_2_;
}

bool Deleted(const zelda3::OverworldEntrance& record) {
  return record.deleted;
}
bool Deleted(const zelda3::OverworldExit& record) {
  return record.deleted_;
}

// Their play data in my row. Row bookkeeping stays with the row it describes.
void CopyPlayData(const zelda3::OverworldEntrance& theirs,
                  zelda3::OverworldEntrance* row) {
  row->x_ = theirs.x_;
  row->y_ = theirs.y_;
  row->game_x_ = theirs.game_x_;
  row->game_y_ = theirs.game_y_;
  row->map_id_ = theirs.map_id_;
  row->entity_id_ = theirs.entity_id_;
  row->map_pos_ = theirs.map_pos_;
  row->entrance_id_ = theirs.entrance_id_;
  row->is_hole_ = theirs.is_hole_;
  row->deleted = false;
}
void CopyPlayData(const zelda3::OverworldExit& theirs,
                  zelda3::OverworldExit* row) {
  const auto placement = row->authoring_placement_id;
  const int entity_id = row->entity_id_;
  *row = theirs;
  row->authoring_placement_id = placement;
  row->entity_id_ = entity_id;
}

// What has to leave and arrive, by content. Rows matched by both are left be.
template <typename Entry>
void Difference(const std::vector<Entry>& now, const std::vector<Entry>& target,
                std::vector<Entry>* leaving, std::vector<Entry>* arriving) {
  *arriving = target;
  for (const auto& entry : now) {
    const auto match = std::find_if(
        arriving->begin(), arriving->end(),
        [&](const Entry& other) { return Same(entry.record, other.record); });
    if (match == arriving->end())
      leaving->push_back(entry);
    else
      arriving->erase(match);
  }
}

// Applies one table's change. `removed` builds the retired form of a row.
template <typename Record, typename Entry>
absl::Status ReplaceRecords(
    std::vector<Record>* records, std::vector<Entry> leaving,
    std::vector<Entry> arriving, const char* noun, UndoManager& history,
    const std::function<absl::StatusOr<Record>(size_t row)>& removed) {
  const auto commit = [&](size_t row, Record after) -> absl::Status {
    if (row >= records->size())
      return absl::NotFoundError("That row is not in this project");
    auto restore = [records, row](const Record& value) -> absl::Status {
      if (row >= records->size())
        return absl::FailedPreconditionError("That row is gone");
      (*records)[row] = value;
      return absl::OkStatus();
    };
    Record before = (*records)[row];
    RETURN_IF_ERROR(restore(after));
    history.Push(std::make_unique<OverworldRecordEditAction<Record>>(
        std::move(before), std::move(after), std::move(restore), noun));
    return absl::OkStatus();
  };
  const auto put = [&](size_t row, const Record& theirs) {
    Record after = (*records)[row];
    CopyPlayData(theirs, &after);
    return commit(row, std::move(after));
  };

  // A record they edited keeps its row, and so its place in the scan order.
  for (auto it = leaving.begin(); it != leaving.end();) {
    const auto match =
        std::find_if(arriving.begin(), arriving.end(), [&](const Entry& entry) {
          return entry.row == it->row &&
                 entry.record.is_hole_ == it->record.is_hole_;
        });
    if (match == arriving.end()) {
      ++it;
      continue;
    }
    RETURN_IF_ERROR(put(it->row, match->record));
    arriving.erase(match);
    it = leaving.erase(it);
  }
  for (const auto& entry : leaving) {
    ASSIGN_OR_RETURN(auto retired, removed(entry.row));
    RETURN_IF_ERROR(commit(entry.row, std::move(retired)));
  }
  for (const auto& entry : arriving) {
    const auto free = [&](size_t row) {
      return row < records->size() && Deleted((*records)[row]) &&
             (*records)[row].is_hole_ == entry.record.is_hole_;
    };
    size_t row = entry.row;
    for (size_t i = 0; !free(row) && i < records->size(); ++i)
      row = free(i) ? i : row;
    if (!free(row)) {
      return absl::ResourceExhaustedError(
          absl::StrFormat("No free %s row is left", noun));
    }
    // A reused row starts over: the placement it once belonged to is gone.
    Record after = (*records)[row];
    after.authoring_placement_id.reset();
    CopyPlayData(entry.record, &after);
    RETURN_IF_ERROR(commit(row, std::move(after)));
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status OverworldEditor::BringInMap(const OverworldMapDocument& target,
                                         const OverworldMapSource& source) {
  if (!overworld_.is_loaded() || !rom_ || !map_properties_system_ ||
      !entity_mutation_service_)
    return absl::FailedPreconditionError("Open the overworld first");
  if (is_lyra_preview())
    return absl::FailedPreconditionError("This overworld is read-only");
  if (is_dragging_entity_)
    return absl::FailedPreconditionError("Finish moving the entity first");
  RETURN_IF_ERROR(rom_->CheckLayoutSaveable());
  FinalizePaintOperation();
  lyra_canvas_.FinishStroke(undo_manager_);

  ASSIGN_OR_RETURN(const auto now,
                   OverworldMapReader(overworld_).Read(target.map_id));
  if (!now.SameArea(target))
    return absl::FailedPreconditionError("This map's size changed");
  const auto differs = [&](OverworldMapPart part) {
    return !SameOverworldMapPart(part, now, target);
  };
  const bool was_dirty = rom_->dirty();
  undo_manager_.BeginGroup();
  auto status = ApplyBringInMap(now, target, source);
  if (status.ok()) {
    // Whatever a step could not store exactly must not pass as brought in.
    const auto stored = OverworldMapReader(overworld_).Read(target.map_id);
    status = stored.status();
    std::vector<std::string> wrong;
    for (size_t i = 0; stored.ok() && i < kOverworldMapPartCount; ++i) {
      const auto part = static_cast<OverworldMapPart>(i);
      if (!SameOverworldMapPart(part, *stored, target))
        wrong.emplace_back(OverworldMapPartName(part));
    }
    if (!wrong.empty()) {
      status = absl::InternalError(absl::StrFormat(
          "%s could not be copied exactly", absl::StrJoin(wrong, ", ")));
    }
  }
  if (!status.ok()) {
    const auto undone = undo_manager_.CancelGroup();
    RefreshAreaDisplay(target.map_id);
    if (undone.ok())
      rom_->set_dirty(was_dirty);
    return status;
  }
  undo_manager_.EndGroup(absl::StrFormat("Bring in map $%02X", target.map_id));
  if (differs(OverworldMapPart::kSprites) ||
      differs(OverworldMapPart::kProperties))
    RefreshAreaDisplay(target.map_id);
  RefreshNativeAreaEditState();
  rom_->set_dirty(true);
  return absl::OkStatus();
}

absl::Status OverworldEditor::TakeBackBringIns(size_t steps,
                                               const std::vector<int>& maps,
                                               bool was_dirty) {
  RETURN_IF_ERROR(undo_manager_.DropBackTo(steps));
  for (const int map : maps)
    RefreshAreaDisplay(map);
  RefreshNativeAreaEditState();
  rom_->set_dirty(was_dirty);
  return absl::OkStatus();
}

absl::Status OverworldEditor::ApplyBringInMap(
    const OverworldMapDocument& now, const OverworldMapDocument& target,
    const OverworldMapSource& source) {
  // Properties first: they decide the graphics the rest is drawn with.
  std::vector<OverworldPropertyEdit> edits;
  for (size_t i = 0; i < target.properties.size(); ++i) {
    const auto& want = target.properties[i];
    if (i < now.properties.size() && now.properties[i] == want)
      continue;
    OverworldPropertyEdit edit{.map_id = want.page,
                               .field = want.field,
                               .index = want.index,
                               .value = want.value};
    RETURN_IF_ERROR(map_properties_system_->CheckPropertyEditSupported(edit));
    edits.push_back(std::move(edit));
  }
  if (!edits.empty())
    RETURN_IF_ERROR(ApplyOverworldPropertyEdits(edits, "Map properties"));

  if (!SameOverworldMapPart(OverworldMapPart::kTiles, now, target)) {
    const int world = now.map_id / 64;
    ASSIGN_OR_RETURN(
        auto plan,
        PlanTiles(overworld_, source, now, target, [&](int x, int y) {
          return tile_painting_ &&
                 tile_painting_->IsProjectTileForWorld(world, {x, y});
        }));
    const auto pages = now.pages;
    auto restore = [this, pages](const TileSnapshot& value) -> absl::Status {
      if (!value.pages.empty()) {
        RETURN_IF_ERROR(
            overworld_.ImportPageTile16(value.pages, value.page_rows));
      }
      auto* bank = overworld_.mutable_tiles16_for_world(value.world);
      for (const auto& definition : value.definitions) {
        if (definition.tile < bank->size())
          (*bank)[definition.tile] = definition.value;
      }
      auto& tiles = overworld_.GetMapTiles(value.world);
      for (const auto& cell : value.cells)
        tiles[cell.x][cell.y] = cell.tile;
      if (value.definitions.empty() && value.pages.empty()) {
        for (int page : pages) {
          maps_bmp_[page].set_modified(true);
          RefreshOverworldMapOnDemand(page);
        }
      } else {
        overworld_.ClearGraphicsConfigCache();
        ForceRefreshGraphics(-1);
        if (all_gfx_loaded_) {
          (void)RefreshTile16Blockset();
          RefreshOverworldMap();
          if (tile16_editor_.blockset_loaded()) {
            tile16_editor_.set_tile8_usage_cache_dirty(true);
            (void)tile16_editor_.SetCurrentTile(
                tile16_editor_.current_tile16());
          }
        }
      }
      MarkTile16UsageDirty();
      rom_->set_dirty(true);
      return absl::OkStatus();
    };
    RETURN_IF_ERROR(restore(plan.after));
    undo_manager_.Push(
        std::make_unique<OverworldRecordEditAction<TileSnapshot>>(
            std::move(plan.before), std::move(plan.after), std::move(restore),
            "Map tiles"));
  }

  if (!SameOverworldMapPart(OverworldMapPart::kSprites, now, target)) {
    std::vector<OverworldMapSprite> leaving, arriving;
    std::set_difference(now.sprites.begin(), now.sprites.end(),
                        target.sprites.begin(), target.sprites.end(),
                        std::back_inserter(leaving));
    std::set_difference(target.sprites.begin(), target.sprites.end(),
                        now.sprites.begin(), now.sprites.end(),
                        std::back_inserter(arriving));
    for (const auto& want : leaving) {
      auto& rows = *overworld_.mutable_sprites(want.phase);
      const auto row = std::find_if(rows.begin(), rows.end(), [&](auto& row) {
        return !row.deleted() && row.id() == want.id && row.nx() == want.x &&
               row.ny() == want.y && row.overworld_x_flags() == want.x_flags &&
               row.overworld_y_flags() == want.y_flags &&
               OverworldAreaOf(overworld_, row.map_id()) == now.map_id;
      });
      if (row == rows.end())
        return absl::NotFoundError("A sprite to remove is gone");
      RETURN_IF_ERROR(
          entity_mutation_service_->DeleteSprite(&*row, want.phase).status);
    }
    const int left = now.map_id % 8 * 512;
    const int top = now.map_id % 64 / 8 * 512;
    for (const auto& want : arriving) {
      const ImVec2 at(static_cast<float>(left + want.x * 16),
                      static_cast<float>(top + want.y * 16));
      RETURN_IF_ERROR(entity_mutation_service_
                          ->InsertSpriteAt(at, now.map_id, want.phase, want.id,
                                           want.x_flags, want.y_flags)
                          .status);
    }
  }

  if (!SameOverworldMapPart(OverworldMapPart::kItems, now, target)) {
    auto before = CaptureItemUndoSnapshot();
    std::vector<OverworldMapItem> leaving, arriving;
    std::set_difference(now.items.begin(), now.items.end(),
                        target.items.begin(), target.items.end(),
                        std::back_inserter(leaving));
    std::set_difference(target.items.begin(), target.items.end(),
                        now.items.begin(), now.items.end(),
                        std::back_inserter(arriving));
    auto& rows = *overworld_.mutable_all_items();
    int next_id = 0;
    for (const auto& row : rows)
      next_id = std::max(next_id, row.unique_id + 1);
    for (const auto& gone : leaving) {
      const auto row = std::find_if(rows.begin(), rows.end(), [&](auto& row) {
        return !row.deleted && row.x_ == gone.x && row.y_ == gone.y &&
               row.room_map_id_ == gone.map && row.id_ == gone.id &&
               row.bg2_ == gone.bg2;
      });
      if (row != rows.end())
        rows.erase(row);
    }
    for (const auto& item : arriving) {
      rows.emplace_back(item.id, item.map, item.x, item.y, item.bg2);
      rows.back().unique_id = next_id++;
    }
    PushItemUndoAction(std::move(before), "Map items");
  }

  if (!SameOverworldMapPart(OverworldMapPart::kEntrances, now, target)) {
    // Holes keep their own table unless this layout stores both together.
    const bool own_table = !overworld_.holes_merged_with_entrances();
    for (const bool holes : {false, true}) {
      auto* records = holes && own_table ? overworld_.mutable_holes()
                                         : overworld_.mutable_entrances();
      std::vector<OverworldMapEntrance> leaving, arriving;
      Difference(now.entrances, target.entrances, &leaving, &arriving);
      const auto other_kind = [&](const OverworldMapEntrance& entry) {
        return entry.record.is_hole_ != holes;
      };
      std::erase_if(leaving, other_kind);
      std::erase_if(arriving, other_kind);
      RETURN_IF_ERROR((ReplaceRecords<zelda3::OverworldEntrance>(
          records, std::move(leaving), std::move(arriving),
          holes ? "hole" : "entrance", undo_manager_,
          [&](size_t row) -> absl::StatusOr<zelda3::OverworldEntrance> {
            auto draft = records->at(row);
            draft.deleted = true;
            return BuildOverworldEntranceEdit(overworld_, *records, row, draft,
                                              holes && own_table);
          })));
    }
  }

  if (!SameOverworldMapPart(OverworldMapPart::kExits, now, target)) {
    auto* records = overworld_.mutable_exits();
    std::vector<OverworldMapExit> leaving, arriving;
    Difference(now.exits, target.exits, &leaving, &arriving);
    // The game returns from a room through one row only. If that row still
    // sits on a map they moved it away from, that map has to come in first.
    for (const auto& entry : arriving) {
      const uint16_t room = entry.record.room_id_;
      for (const auto& row : *records) {
        const int area = OverworldAreaOf(overworld_, row.map_id_);
        if (row.deleted_ || row.room_id_ != room || area == now.map_id)
          continue;
        const bool kept = std::any_of(
            source.exits.begin(), source.exits.end(), [&](const auto& other) {
              return !other.deleted_ && other.room_id_ == room &&
                     other.map_id_ == row.map_id_;
            });
        if (!kept) {
          return absl::FailedPreconditionError(absl::StrFormat(
              "Room $%03X still returns to map $%02X. Bring that map in first",
              room, area));
        }
      }
    }
    RETURN_IF_ERROR((ReplaceRecords<zelda3::OverworldExit>(
        records, std::move(leaving), std::move(arriving), "exit", undo_manager_,
        [&](size_t row) -> absl::StatusOr<zelda3::OverworldExit> {
          auto draft = records->at(row);
          draft.deleted_ = true;
          return BuildOverworldExitEdit(overworld_, *records, row, draft);
        })));
  }
  return absl::OkStatus();
}

}  // namespace yaze::editor
