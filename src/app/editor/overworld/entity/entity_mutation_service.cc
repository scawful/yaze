#include "app/editor/overworld/entity/entity_mutation_service.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "app/editor/core/undo_manager.h"
#include "app/editor/overworld/entity/entity_operations.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/editor/registry/content_registry.h"
#include "core/project.h"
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

    const int resolved_map_id = (*res)->map_id();
    const std::string warning =
        FormatSpritePlacementWarning(resolved_map_id, game_state, sprite_id);
    if (!warning.empty()) {
      result.warning_code = "SPR-GFX-001";
      result.warning_message = warning;
    }
    const auto warn = [&result](const char* code, const std::string& text) {
      if (text.empty())
        return;
      if (result.warning_message.empty())
        result.warning_code = code;
      else
        result.warning_message += "\n";
      result.warning_message += text;
    };
    // A sprite added after the table filled up needs nothing from the designer,
    // so the count is only reported while adds still take slots.
    if (const auto capacity = overworld_.native_placement_capacity();
        capacity && (*res)->placement_id())
      warn("SPR-SLOT-001", zelda3::NativePlacementCapacityWarning(*capacity));
    if (resolved_map_id < 0xA0) {
      if (const auto room = overworld_.native_main_sprite_data())
        warn("SPR-DATA-001", zelda3::NativeSpriteDataWarning(*room));
    }
  } else {
    result.status = res.status();
    result.error_message =
        "Cannot insert sprite: " + std::string(res.status().message());
  }
  return result;
}

const zelda3::SpriteRequirementsCatalog*
EntityMutationService::ResolveSpriteRequirementsCatalog() const {
  if (sprite_requirements_ != nullptr) {
    return sprite_requirements_;
  }
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path candidate;
  fs::path code_root;

  if (auto* project = ContentRegistry::Context::current_project()) {
    const std::string req_path = project->SpriteRequirementsPath();
    if (!req_path.empty() && fs::is_regular_file(req_path, ec)) {
      candidate = fs::path(req_path);
      if (!project->code_folder.empty()) {
        code_root = fs::path(project->GetAbsolutePath(project->code_folder));
      } else {
        code_root = candidate.parent_path().parent_path().parent_path();
      }
    }
  }

  const Rom* rom = overworld_.rom();
  if (candidate.empty() && rom != nullptr && !rom->filename().empty()) {
    fs::path dir = fs::path(rom->filename()).parent_path();
    for (int depth = 0; depth < 4 && !dir.empty(); ++depth) {
      const fs::path probe = dir / zelda3::kProjectSpriteRequirementsPath;
      ec.clear();
      if (fs::is_regular_file(probe, ec)) {
        candidate = probe;
        code_root = dir;
        break;
      }
      const fs::path parent = dir.parent_path();
      if (parent == dir) {
        break;
      }
      dir = parent;
    }
  }

  if (candidate.empty()) {
    return nullptr;
  }

  ec.clear();
  const auto mtime = fs::last_write_time(candidate, ec);
  if (ec) {
    return nullptr;
  }

  struct CachedCatalog {
    std::mutex mutex;
    fs::path resolved_path;
    fs::path code_root;
    fs::file_time_type last_write_time{};
    bool loaded = false;
    zelda3::SpriteRequirementsCatalog catalog;
  };
  static CachedCatalog cache;
  std::lock_guard<std::mutex> lock(cache.mutex);
  if (cache.loaded && cache.resolved_path == candidate &&
      cache.code_root == code_root && cache.last_write_time == mtime) {
    return &cache.catalog;
  }

  auto loaded =
      zelda3::SpriteRequirementsCatalog::LoadFromFile(candidate, code_root);
  if (!loaded.ok()) {
    return nullptr;
  }
  cache.resolved_path = candidate;
  cache.code_root = code_root;
  cache.last_write_time = mtime;
  cache.catalog = std::move(*loaded);
  cache.loaded = true;
  return &cache.catalog;
}

SpriteParentContext EntityMutationService::ResolveSpriteParent(
    int map_id, int phase) const {
  SpriteParentContext out;
  if (phase < 0 || phase >= 3 || map_id < 0) {
    return out;
  }
  const int max_maps = overworld_.inspected_map_count();
  const auto* ow_map = overworld_.overworld_map(map_id);
  int parent_id = map_id;
  if (ow_map != nullptr) {
    const int candidate_parent = static_cast<int>(ow_map->parent());
    if (candidate_parent >= 0 && candidate_parent < max_maps) {
      parent_id = candidate_parent;
    }
  }
  const auto* parent_map = overworld_.overworld_map(parent_id);
  if (parent_map == nullptr) {
    parent_map = ow_map;
  }
  if (parent_map == nullptr) {
    return out;
  }
  out.valid = true;
  out.parent_id = parent_id;
  out.spr_gfx = parent_map->sprite_graphics(phase);
  if (const Rom* rom = overworld_.rom(); rom != nullptr && rom->is_loaded()) {
    if (const auto raw = zelda3::ReadSpriteBlocksetRaw(*rom, out.spr_gfx);
        raw.ok()) {
      for (uint8_t b : *raw) {
        out.blockset_sig = (out.blockset_sig << 8) | b;
      }
    }
  }
  return out;
}

std::optional<zelda3::SpriteLoadEvaluation>
EntityMutationService::EvaluateSpritePlacement(
    int map_id, int phase, uint8_t sprite_id,
    const zelda3::Sprite* outgoing) const {
  constexpr uint8_t kMinOverlordSpriteId = 0xF3;
  const Rom* rom = overworld_.rom();
  if (rom == nullptr || !rom->is_loaded() || phase < 0 || phase >= 3 ||
      map_id < 0 || sprite_id >= kMinOverlordSpriteId) {
    return std::nullopt;
  }

  const SpriteParentContext parent = ResolveSpriteParent(map_id, phase);
  if (!parent.valid) {
    return std::nullopt;
  }
  const int parent_id = parent.parent_id;

  // Prospective roster: every live sprite on this map except the exact
  // outgoing occurrence (identity, not id), then the candidate.
  std::vector<uint8_t> present_ids;
  if (const auto* live = overworld_.mutable_sprites(phase)) {
    for (const auto& sprite : *live) {
      if (&sprite == outgoing) {
        continue;
      }
      if (!sprite.deleted() && sprite.map_id() == map_id) {
        present_ids.push_back(sprite.id());
      }
    }
  }
  present_ids.push_back(sprite_id);

  const auto* catalog = ResolveSpriteRequirementsCatalog();
  const uint8_t spr_gfx = parent.spr_gfx;
  const auto loc_ctx = zelda3::BuildOverworldSpriteLocationContext(
      *rom, map_id, parent_id, phase, spr_gfx, present_ids,
      /*apply_oracle_load_overrides=*/true,
      catalog ? &catalog->contracts() : nullptr);
  if (!loc_ctx.ok()) {
    return std::nullopt;
  }
  return zelda3::EvaluateSpriteLocationLoad(sprite_id, *loc_ctx, catalog);
}

std::string EntityMutationService::FormatSpritePlacementWarning(
    int map_id, int phase, uint8_t sprite_id,
    const zelda3::Sprite* outgoing) const {
  const auto eval = EvaluateSpritePlacement(map_id, phase, sprite_id, outgoing);
  if (!eval.has_value() ||
      eval->status != zelda3::SpriteLoadStatus::kMissingSheet) {
    return {};
  }
  return FormatSpriteLoadWarning(*eval, sprite_id, map_id);
}

SpritePickerModel EntityMutationService::BuildSpritePickerModel(
    int map_id, int phase, const zelda3::Sprite* outgoing) const {
  SpritePickerModel model;
  model.map_id = map_id;
  model.phase = phase;
  if (phase < 0 || phase >= 3 || map_id < 0) {
    return model;
  }
  model.valid = true;
  if (const auto* live = overworld_.mutable_sprites(phase)) {
    model.here = CountSpritesOnMap(*live, map_id);
  }
  model.assessments.resize(256);
  for (int id = 0; id < 256; ++id) {
    const auto eval = EvaluateSpritePlacement(
        map_id, phase, static_cast<uint8_t>(id), outgoing);
    model.assessments[id] =
        AssessSpritePlacement(eval, static_cast<uint8_t>(id), map_id);
    switch (model.assessments[id].cls) {
      case SpritePlacementClass::kPlaceable:
        ++model.placeable_count;
        break;
      case SpritePlacementClass::kIncompatible:
        ++model.incompatible_count;
        break;
      case SpritePlacementClass::kUnknown:
        ++model.unknown_count;
        break;
    }
  }
  return model;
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
