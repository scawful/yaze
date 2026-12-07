#include "app/editor/overworld/entity/entity_mutation_service.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "app/editor/core/undo_manager.h"
#include "app/editor/overworld/entity/entity_operations.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "zelda3/overworld/overworld.h"

namespace yaze {
namespace editor {

std::string DescribeTailMapEntityLimitation(bool native_special_layout) {
  if (native_special_layout) {
    return "Entrances and returns use existing table rows. Sprites and hidden "
           "items use the native Save workflow. Pending placements need an "
           "explicit table-row assignment before they become playable "
           "connections.";
  }
  return "Entity support depends on the loaded ROM layout. Use an integrated "
         "special-overworld project for the native Save workflow.";
}

TailMapEntityCensus CensusTailMapEntities(const zelda3::Overworld& overworld,
                                          int map_id) {
  TailMapEntityCensus census;
  census.holes_merged = overworld.holes_merged_with_entrances();
  for (const auto& entrance : overworld.entrances()) {
    if (entrance.deleted || entrance.map_id_ != map_id) {
      continue;
    }
    TailMapEntityRef row{entrance.entrance_id_, entrance.x_, entrance.y_, -1,
                         entrance.is_hole_,     "entrance"};
    if (entrance.is_hole_) {
      census.hole_list.push_back(row);
    } else {
      census.entrance_list.push_back(row);
    }
  }
  census.entrances = static_cast<int>(census.entrance_list.size());
  // Merged layouts keep the old hole table as an unchanged source. The live
  // holes are the flagged entrance and exit rows.
  if (!overworld.holes_merged_with_entrances()) {
    for (const auto& hole : overworld.holes()) {
      if (!hole.deleted && hole.map_id_ == map_id) {
        census.hole_list.push_back(TailMapEntityRef{hole.entrance_id_, hole.x_,
                                                    hole.y_, -1, true, "hole"});
      }
    }
  }
  for (const auto& exit : *overworld.exits()) {
    if (exit.deleted_ || exit.map_id_ != map_id) {
      continue;
    }
    TailMapEntityRef row{exit.room_id_, exit.x_, exit.y_, -1,
                         exit.is_hole_, "exit"};
    if (exit.is_hole_) {
      census.hole_list.push_back(row);
    } else {
      census.exit_list.push_back(row);
    }
  }
  census.holes = static_cast<int>(census.hole_list.size());
  census.exits = static_cast<int>(census.exit_list.size());
  int* const phase_counts[] = {&census.sprites_beginning,
                               &census.sprites_pendants,
                               &census.sprites_crystals};
  for (int state = 0; state < 3; ++state) {
    for (const auto& sprite : overworld.sprites(state)) {
      if (!sprite.deleted() && sprite.map_id() == map_id) {
        ++*phase_counts[state];
        census.sprite_list.push_back(TailMapEntityRef{
            sprite.id(), sprite.x(), sprite.y(), state, false, "sprite"});
      }
    }
  }
  census.sprites = census.sprites_beginning + census.sprites_pendants +
                   census.sprites_crystals;
  for (const auto& item : overworld.all_items()) {
    if (!item.deleted && item.map_id_ == map_id) {
      census.item_list.push_back(
          TailMapEntityRef{item.id_, item.x_, item.y_, -1, false, "item"});
    }
  }
  census.items = static_cast<int>(census.item_list.size());
  return census;
}

EntityMutationService::EntityMutationService(
    zelda3::Overworld& overworld, UndoManager* history,
    std::function<void(zelda3::Sprite*)> notify)
    : overworld_(overworld),
      history_(history),
      sprite_notify_(std::move(notify)) {}

EntityMutationService::MutationResult EntityMutationService::InsertEntity(
    const std::string& type, const OverworldContextTarget& target,
    uint8_t item_id) {
  MutationResult result;
  const auto* map = overworld_.overworld_map(target.map_id);
  const bool is_project_terrain = target.map_id >= 0xA0 && target.map_id < 0xC0;
  if (!target.valid(zelda3::kExpandedMapCount) || !overworld_.is_loaded() ||
      (!map && !is_project_terrain) ||
      (map && GetParentMapId(map, target.map_id) != target.parent_map_id)) {
    result.status = absl::FailedPreconditionError(
        "The insertion target is no longer available. Open the map menu "
        "again.");
    result.error_message = std::string(result.status.message());
    return result;
  }
  return InsertEntity(type, target.world_position, target.map_id,
                      target.game_state, item_id);
}

EntityMutationService::MutationResult EntityMutationService::InsertEntity(
    const std::string& type, ImVec2 pos, int map_id, int game_state,
    uint8_t item_id) {
  MutationResult result;

  if (type == "entrance") {
    auto* records = overworld_.mutable_entrances();
    std::optional<size_t> free_row;
    std::optional<zelda3::OverworldEntrance> before_snapshot;
    if (records) {
      for (size_t i = 0; i < records->size(); ++i) {
        if (records->at(i).deleted) {
          free_row = i;
          before_snapshot = records->at(i);
          break;
        }
      }
    }
    auto res = editor::InsertEntrance(&overworld_, pos, map_id, false);
    if (res.ok()) {
      result.entity = *res;
      if (history_ && records && free_row && before_snapshot &&
          *free_row < records->size() && &records->at(*free_row) == *res) {
        const size_t row = *free_row;
        const zelda3::OverworldEntrance after = **res;
        auto restore =
            [records,
             row](const zelda3::OverworldEntrance& value) -> absl::Status {
          if (!records || row >= records->size()) {
            return absl::FailedPreconditionError(
                "The inserted entrance row is gone");
          }
          records->at(row) = value;
          return absl::OkStatus();
        };
        history_->Push(std::make_unique<
                       OverworldRecordEditAction<zelda3::OverworldEntrance>>(
            *before_snapshot, after, std::move(restore),
            "Insert overworld entrance"));
      }
      if (overworld_.rom()) {
        overworld_.rom()->set_dirty(true);
      }
    } else {
      result.status = res.status();
      result.error_message =
          "Cannot insert entrance: " + std::string(res.status().message());
    }
  } else if (type == "hole") {
    auto* records = overworld_.mutable_holes();
    std::optional<size_t> free_row;
    std::optional<zelda3::OverworldEntrance> before_snapshot;
    if (records) {
      for (size_t i = 0; i < records->size(); ++i) {
        if (records->at(i).deleted) {
          free_row = i;
          before_snapshot = records->at(i);
          break;
        }
      }
    }
    auto res = editor::InsertEntrance(&overworld_, pos, map_id, true);
    if (res.ok()) {
      result.entity = *res;
      if (history_ && records && free_row && before_snapshot &&
          *free_row < records->size() && &records->at(*free_row) == *res) {
        const size_t row = *free_row;
        const zelda3::OverworldEntrance after = **res;
        auto restore =
            [records,
             row](const zelda3::OverworldEntrance& value) -> absl::Status {
          if (!records || row >= records->size()) {
            return absl::FailedPreconditionError(
                "The inserted hole row is gone");
          }
          records->at(row) = value;
          return absl::OkStatus();
        };
        history_->Push(std::make_unique<
                       OverworldRecordEditAction<zelda3::OverworldEntrance>>(
            *before_snapshot, after, std::move(restore),
            "Insert overworld hole"));
      }
      if (overworld_.rom()) {
        overworld_.rom()->set_dirty(true);
      }
    } else {
      result.status = res.status();
      result.error_message =
          "Cannot insert hole: " + std::string(res.status().message());
    }
  } else if (type == "exit") {
    auto* records = overworld_.mutable_exits();
    std::optional<size_t> free_row;
    std::optional<zelda3::OverworldExit> before_snapshot;
    if (records) {
      for (size_t i = 0; i < records->size(); ++i) {
        if (records->at(i).deleted_) {
          free_row = i;
          before_snapshot = records->at(i);
          break;
        }
      }
    }
    auto res = editor::InsertExit(&overworld_, pos, map_id);
    if (res.ok()) {
      result.entity = *res;
      if (history_ && records && free_row && before_snapshot &&
          *free_row < records->size() && &records->at(*free_row) == *res) {
        const size_t row = *free_row;
        const zelda3::OverworldExit after = **res;
        auto restore =
            [records, row](const zelda3::OverworldExit& value) -> absl::Status {
          if (!records || row >= records->size()) {
            return absl::FailedPreconditionError(
                "The inserted exit row is gone");
          }
          records->at(row) = value;
          return absl::OkStatus();
        };
        history_->Push(
            std::make_unique<OverworldRecordEditAction<zelda3::OverworldExit>>(
                *before_snapshot, after, std::move(restore),
                "Insert overworld exit"));
      }
      if (overworld_.rom()) {
        overworld_.rom()->set_dirty(true);
      }
    } else {
      result.status = res.status();
      result.error_message =
          "Cannot insert exit: " + std::string(res.status().message());
    }
  } else if (type == "item") {
    auto res = editor::InsertItem(&overworld_, pos, map_id, item_id);
    if (res.ok()) {
      result.entity = *res;
    } else {
      result.status = res.status();
      result.error_message =
          "Cannot insert item: " + std::string(res.status().message());
    }
  } else if (type == "sprite") {
    return InsertSpriteAt(pos, map_id, game_state, 0);
  } else {
    result.status = absl::InvalidArgumentError("Unknown entity type: " + type);
  }

  return result;
}

EntityMutationService::MutationResult EntityMutationService::InsertSpriteAt(
    ImVec2 pos, int map_id, int game_state, uint8_t sprite_id, uint8_t x_flags,
    uint8_t y_flags) {
  MutationResult result;
  auto res = editor::InsertSprite(&overworld_, pos, map_id, game_state,
                                  sprite_id, x_flags, y_flags);
  if (res.ok()) {
    result.entity = *res;
    if (history_) {
      auto after = **res;
      auto before = after;
      before.set_deleted(true);
      const size_t row = *res - overworld_.mutable_sprites(game_state)->data();
      history_->Push(
          std::make_unique<OverworldRecordEditAction<zelda3::Sprite>>(
              before, after,
              MakeOverworldSpriteRestore(overworld_, game_state, row,
                                         after.placement_id(), sprite_notify_),
              "Insert overworld sprite"));
    }
    if (sprite_notify_)
      sprite_notify_(*res);
  } else {
    result.status = res.status();
    result.error_message =
        "Cannot insert sprite: " + std::string(res.status().message());
  }
  return result;
}

EntityMutationService::MutationResult EntityMutationService::DuplicateItem(
    const zelda3::OverworldItem& source, int offset_x, int offset_y) {
  MutationResult result;
  auto res =
      editor::DuplicateItemByIdentity(&overworld_, source, offset_x, offset_y);
  if (res.ok()) {
    result.entity = *res;
  } else {
    result.status = res.status();
    result.error_message = "Failed to duplicate overworld item: " +
                           std::string(res.status().message());
  }
  return result;
}

EntityMutationService::MutationResult EntityMutationService::DeleteItem(
    const zelda3::OverworldItem& item_identity) {
  MutationResult result;
  result.status = editor::RemoveItemByIdentity(&overworld_, item_identity);
  if (!result.status.ok()) {
    result.error_message = "Failed to delete selected item: " +
                           std::string(result.status.message());
  }
  return result;
}

EntityMutationService::MutationResult EntityMutationService::DeleteSprite(
    zelda3::Sprite* sprite, int game_state) {
  MutationResult result;
  if (!sprite) {
    result.status = absl::InvalidArgumentError("Sprite is null");
    return result;
  }

  if (game_state < 0 || game_state >= 3) {
    result.status = absl::InvalidArgumentError("Invalid sprite game state");
    return result;
  }
  auto& sprites = *overworld_.mutable_sprites(game_state);
  auto it =
      std::find_if(sprites.begin(), sprites.end(),
                   [sprite](const zelda3::Sprite& s) { return &s == sprite; });

  if (it != sprites.end()) {
    result.status = overworld_.PreflightLayoutOperation(
        zelda3::OverworldLayoutDomain::kSprites,
        zelda3::OverworldLayoutOperation::kMutateModel, sprite->map_id(),
        game_state);
    if (result.status.ok() && rom::IsNativeSpecialOverworldLayout(
                                  overworld_.rom()->InspectLyraLayout()))
      result.status = overworld_.rom()->CheckLayoutSaveable();
    if (!result.status.ok())
      return result;
    const auto before = *it;
    auto after = before;
    after.set_deleted(true);
    const size_t row = it - sprites.begin();
    auto restore = MakeOverworldSpriteRestore(
        overworld_, game_state, row, after.placement_id(), sprite_notify_);
    result.status = restore(after);
    if (result.status.ok() && history_ && !before.deleted())
      history_->Push(
          std::make_unique<OverworldRecordEditAction<zelda3::Sprite>>(
              before, after, std::move(restore), "Delete overworld sprite"));
  } else {
    result.status =
        absl::NotFoundError("Sprite not found in current game state");
  }
  return result;
}

namespace {

template <typename Record>
std::optional<size_t> FindRecordRow(const std::vector<Record>& records,
                                    const Record* target) {
  for (size_t i = 0; i < records.size(); ++i) {
    if (&records[i] == target)
      return i;
  }
  return std::nullopt;
}

template <typename Record>
absl::Status CommitRecordHistory(std::vector<Record>& records, size_t row,
                                 const Record& after, UndoManager* history,
                                 const char* description) {
  if (row >= records.size())
    return absl::FailedPreconditionError("The edited table row is gone");
  const Record before = records[row];
  auto restore = [&records, row](const Record& value) -> absl::Status {
    if (row >= records.size())
      return absl::FailedPreconditionError("The edited table row is gone");
    if constexpr (std::is_same_v<Record, zelda3::OverworldEntrance> ||
                  std::is_same_v<Record, zelda3::OverworldExit>) {
      if (records[row].authoring_placement_id != value.authoring_placement_id)
        return absl::FailedPreconditionError(
            "Endpoint history identity changed");
    }
    records[row] = value;
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(restore(after));
  if (history) {
    history->Push(std::make_unique<OverworldRecordEditAction<Record>>(
        before, after, std::move(restore), description));
  }
  return absl::OkStatus();
}

}  // namespace

EntityMutationService::MutationResult EntityMutationService::DeleteEntrance(
    zelda3::OverworldEntrance* entrance) {
  MutationResult result;
  if (!entrance) {
    result.status = absl::InvalidArgumentError("Entrance is null");
    return result;
  }
  auto* records = overworld_.mutable_entrances();
  bool legacy_holes = false;
  auto row = records ? FindRecordRow(*records, entrance) : std::nullopt;
  if (!row) {
    records = overworld_.mutable_holes();
    legacy_holes = true;
    row = records ? FindRecordRow(*records, entrance) : std::nullopt;
  }
  if (!records || !row) {
    result.status = absl::NotFoundError("Entrance row is no longer available");
    return result;
  }
  if (legacy_holes && overworld_.rom() &&
      zelda3::DetectOverworldRomProfile(*overworld_.rom())
          .holes_merged_with_entrances) {
    result.status = absl::FailedPreconditionError(
        "Select the hole's row in the expanded entrance table");
    return result;
  }
  auto draft = *entrance;
  draft.deleted = true;
  auto built = BuildOverworldEntranceEdit(overworld_, *records, *row, draft,
                                          legacy_holes);
  if (!built.ok()) {
    result.status = built.status();
    result.error_message = std::string(built.status().message());
    return result;
  }
  result.status = CommitRecordHistory(*records, *row, *built, history_,
                                      "Delete overworld entrance");
  if (result.status.ok() && overworld_.rom())
    overworld_.rom()->set_dirty(true);
  return result;
}

EntityMutationService::MutationResult EntityMutationService::DeleteExit(
    zelda3::OverworldExit* exit) {
  MutationResult result;
  if (!exit) {
    result.status = absl::InvalidArgumentError("Exit is null");
    return result;
  }
  auto* records = overworld_.mutable_exits();
  const auto row = records ? FindRecordRow(*records, exit) : std::nullopt;
  if (!records || !row) {
    result.status = absl::NotFoundError("Return row is no longer available");
    return result;
  }
  auto draft = *exit;
  draft.deleted_ = true;
  auto built = BuildOverworldExitEdit(overworld_, *records, *row, draft);
  if (!built.ok()) {
    result.status = built.status();
    result.error_message = std::string(built.status().message());
    return result;
  }
  result.status = CommitRecordHistory(*records, *row, *built, history_,
                                      "Delete overworld return");
  if (result.status.ok() && overworld_.rom())
    overworld_.rom()->set_dirty(true);
  return result;
}

zelda3::OverworldItem* EntityMutationService::ResolveNextSelection(
    const zelda3::OverworldItem& anchor_identity) {
  return editor::FindNearestItemForSelection(&overworld_, anchor_identity);
}

absl::Status EntityMutationService::CommitDoorCatalogEdit(
    const zelda3::OverworldDoorCatalog& before,
    const zelda3::OverworldDoorCatalog& after,
    zelda3::OverworldDoorCatalog* live_catalog,
    const std::string& description) {
  Rom* rom = overworld_.mutable_rom();
  if (!rom || !rom->is_loaded()) {
    return absl::FailedPreconditionError(
        "ROM must be loaded to edit overworld door tables");
  }
  auto apply_catalog =
      [rom, live_catalog](
          const zelda3::OverworldDoorCatalog& value) -> absl::Status {
    RETURN_IF_ERROR(zelda3::SaveOverworldDoorCatalog(rom, value));
    if (live_catalog != nullptr) {
      *live_catalog = value;
    }
    rom->set_dirty(true);
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(apply_catalog(after));
  if (history_ != nullptr) {
    history_->Push(std::make_unique<
                   OverworldRecordEditAction<zelda3::OverworldDoorCatalog>>(
        before, after, std::move(apply_catalog), description));
  }
  return absl::OkStatus();
}

}  // namespace editor
}  // namespace yaze
