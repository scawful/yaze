#include "app/editor/overworld/tile16/tile16_edit_session.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <tuple>

#include "absl/strings/str_format.h"
#include "app/editor/core/undo_action.h"
#include "app/gfx/resource/arena.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {
namespace {
std::optional<int> BoundDefinitionBank(
    zelda3::Overworld* world, const std::vector<gfx::Tile16>* definitions) {
  if (!world || !definitions)
    return std::nullopt;
  // Capture the vector actually edited, including the shared base bank.
  for (int bank : {0, 1, 2}) {
    if (world->mutable_tiles16_for_world(bank) == definitions)
      return bank;
  }
  return std::nullopt;
}

absl::Status ValidateDefinitionBank(
    std::optional<int> bank, const zelda3::Overworld* world,
    const std::vector<gfx::Tile16>* definitions) {
  if (bank && (!world || !definitions ||
               (*bank != 0 && !world->HasDedicatedWorldTile16(*bank)))) {
    return absl::FailedPreconditionError("Original Tile16 bank unavailable");
  }
  return absl::OkStatus();
}

bool SameDefinition(const gfx::Tile16& a, const gfx::Tile16& b) {
  for (int q = 0; q < 4; ++q) {
    if (gfx::TileInfoToShort(zelda3::Tile16QuadrantInfo(a, q)) !=
        gfx::TileInfoToShort(zelda3::Tile16QuadrantInfo(b, q))) {
      return false;
    }
  }
  return true;
}

bool ContainsTile(const std::vector<Tile16Commit>& edits,
                  const Tile16Commit& target) {
  return std::any_of(edits.begin(), edits.end(), [&target](const auto& edit) {
    return edit.tile_id == target.tile_id && edit.map_id == target.map_id &&
           edit.world_id == target.world_id;
  });
}

class Tile16DefinitionEditAction final : public UndoAction {
 public:
  using Apply = std::function<absl::Status(const std::vector<Tile16Commit>&)>;
  Tile16DefinitionEditAction(std::vector<Tile16Commit> before,
                             std::vector<Tile16Commit> after, Apply apply,
                             std::string description = {},
                             const void* owner = nullptr,
                             uint64_t edit_group = 0)
      : before_(std::move(before)),
        after_(std::move(after)),
        apply_(std::move(apply)),
        description_(std::move(description)),
        owner_(owner),
        edit_group_(edit_group) {}
  absl::Status Undo() override { return apply_(before_); }
  absl::Status Redo() override { return apply_(after_); }
  std::string Description() const override {
    if (!description_.empty())
      return description_;
    if (before_.size() == 1)
      return absl::StrFormat("Edit Tile16 0x%03X", before_.front().tile_id);
    return absl::StrFormat("Edit %zu Tile16 definitions", before_.size());
  }
  size_t MemoryUsage() const override {
    return (before_.size() + after_.size()) * sizeof(Tile16Commit);
  }
  bool CanMergeWith(const UndoAction& prev) const override {
    const auto* previous =
        dynamic_cast<const Tile16DefinitionEditAction*>(&prev);
    return edit_group_ != 0 && previous != nullptr &&
           previous->owner_ == owner_ && previous->edit_group_ == edit_group_;
  }
  // Keeps the earliest before state and the latest after state of each tile.
  void MergeWith(UndoAction& prev) override {
    auto& previous = static_cast<Tile16DefinitionEditAction&>(prev);
    std::vector<Tile16Commit> before = std::move(previous.before_);
    for (auto& edit : before_) {
      if (!ContainsTile(before, edit))
        before.push_back(std::move(edit));
    }
    for (auto& edit : previous.after_) {
      if (!ContainsTile(after_, edit))
        after_.push_back(std::move(edit));
    }
    before_ = std::move(before);
  }

 private:
  std::vector<Tile16Commit> before_, after_;
  Apply apply_;
  std::string description_;
  const void* owner_ = nullptr;
  uint64_t edit_group_ = 0;
};
}  // namespace

std::optional<int> Tile16EditSession::ActivePageOverrideMapId() const {
  return ActivePageOverrideMapIdFor(current_tile16_);
}

std::optional<int> Tile16EditSession::ActivePageOverrideMapIdFor(
    int tile_id) const {
  if (!document_definitions_ || !page_overworld_ || !active_map_provider_ ||
      tile_id < 0 || tile_id >= zelda3::kNumTile16Individual) {
    return std::nullopt;
  }
  const int map_id = active_map_provider_();
  if (page_overworld_->HasPageTile16Override(map_id,
                                             static_cast<uint16_t>(tile_id))) {
    return map_id;
  }
  return std::nullopt;
}

std::optional<int> Tile16EditSession::ResolveCommitTargetMapId(
    const Tile16Commit& edit, bool route_active_page_overrides) const {
  if (edit.map_id.has_value()) {
    return edit.map_id;
  }
  if (route_active_page_overrides) {
    return ActivePageOverrideMapIdFor(edit.tile_id);
  }
  return std::nullopt;
}

absl::StatusOr<gfx::Tile16> Tile16EditSession::ReadTargetTile(
    int id, std::optional<int> target_map_id) const {
  if (target_map_id.has_value()) {
    if (!document_definitions_ || !page_overworld_) {
      return absl::FailedPreconditionError(
          "No page-override Overworld document");
    }
    if (id < 0 || id >= static_cast<int>(document_definitions_->size())) {
      return absl::OutOfRangeError("Tile16 is outside the document");
    }
    const auto overridden = page_overworld_->FindPageTile16Definition(
        *target_map_id, static_cast<uint16_t>(id));
    if (!overridden.has_value()) {
      return absl::NotFoundError("Native page Tile16 override does not exist");
    }
    return *overridden;
  }
  if (document_definitions_) {
    if (id < 0 || id >= static_cast<int>(document_definitions_->size())) {
      return absl::OutOfRangeError("Tile16 is outside the document");
    }
    return (*document_definitions_)[id];
  }
  const auto it = document_edits_.find(id);
  if (it != document_edits_.end())
    return it->second;
  if (!rom_)
    return absl::FailedPreconditionError("No Tile16 document");
  return rom_->ReadTile16(id, zelda3::kTile16Ptr);
}

absl::StatusOr<gfx::Tile16> Tile16EditSession::ReadDocumentTile(int id) const {
  return ReadTargetTile(id, ActivePageOverrideMapIdFor(id));
}

absl::Status Tile16EditSession::ApplyDefinitions(
    const std::vector<Tile16Commit>& definitions) {
  if (definitions.empty())
    return absl::OkStatus();
  // Validate and render the complete batch before publishing any definition.
  // History stores metadata, not pixels tied to the map's graphics/palette.
  std::vector<gfx::Bitmap> bitmaps(definitions.size());
  for (size_t i = 0; i < definitions.size(); ++i) {
    const auto& edit = definitions[i];
    RETURN_IF_ERROR(ValidateDefinitionBank(edit.world_id, page_overworld_,
                                           document_definitions_));
    std::vector<gfx::Tile16>* target_defs = document_definitions_;
    if (edit.world_id.has_value() && page_overworld_ != nullptr) {
      target_defs = page_overworld_->mutable_tiles16_for_world(*edit.world_id);
    }
    if (edit.tile_id < 0 || edit.tile_id >= editable_tile16_count_ ||
        (target_defs &&
         edit.tile_id >= static_cast<int>(target_defs->size()))) {
      return absl::OutOfRangeError("Tile16 edit is outside the document");
    }
    RETURN_IF_ERROR(CheckWritable(edit.tile_id));
    if (edit.map_id.has_value()) {
      if (!document_definitions_ || !page_overworld_) {
        return absl::FailedPreconditionError(
            "No page-override Overworld document");
      }
      RETURN_IF_ERROR(page_overworld_->ValidatePageTile16DefinitionEdit(
          *edit.map_id, static_cast<uint16_t>(edit.tile_id)));
    }
    RETURN_IF_ERROR(BuildTile16BitmapFromData(edit.tile_data, &bitmaps[i]));
    bitmaps[i].SetPalette(current_tile16_bmp_.palette());
  }
  for (size_t i = 0; i < definitions.size(); ++i) {
    const auto& edit = definitions[i];
    std::vector<gfx::Tile16>* target_defs = document_definitions_;
    if (edit.world_id.has_value() && page_overworld_ != nullptr) {
      target_defs = page_overworld_->mutable_tiles16_for_world(*edit.world_id);
    }
    if (target_defs) {
      document_edits_.erase(edit.tile_id);
      edited_tile_bitmaps_.erase(edit.tile_id);
      if (edit.map_id.has_value()) {
        RETURN_IF_ERROR(page_overworld_->SetPageTile16Definition(
            *edit.map_id, static_cast<uint16_t>(edit.tile_id), edit.tile_data));
      } else {
        (*target_defs)[edit.tile_id] = edit.tile_data;
      }
    } else {
      document_edits_[edit.tile_id] = edit.tile_data;
      edited_tile_bitmaps_[edit.tile_id] = bitmaps[i];
    }
    const bool matches_active_bank = (target_defs == document_definitions_);
    if (matches_active_bank &&
        edit.map_id == ActivePageOverrideMapIdFor(edit.tile_id)) {
      CopyTileBitmapToBlockset(edit.tile_id, bitmaps[i]);
    }
  }
  tile8_usage_cache_dirty_ = true;
  preview_dirty_ = true;
  RETURN_IF_ERROR(SetCurrentTile(current_tile16_));
  if (on_document_changed_)
    on_document_changed_(definitions);
  if (rom_)
    rom_->set_dirty(true);
  if (HasTile16BlocksetBitmap()) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::UPDATE, tile16_blockset_bmp_);
  }
  if (tile16_blockset_ && tile16_blockset_->atlas.is_active()) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::UPDATE, &tile16_blockset_->atlas);
  }
  return absl::OkStatus();
}

absl::Status Tile16EditSession::ValidateDefinitionImport(
    const std::vector<Tile16Commit>& definitions) const {
  if (definitions.empty())
    return absl::OkStatus();
  if (!rom_ || !tile16_blockset_) {
    return absl::FailedPreconditionError(
        "Tile16 blockset or ROM not initialized");
  }
  std::set<std::tuple<std::optional<int>, std::optional<int>, int>>
      destinations;
  for (const auto& edit : definitions) {
    RETURN_IF_ERROR(ValidateDefinitionBank(edit.world_id, page_overworld_,
                                           document_definitions_));
    std::vector<gfx::Tile16>* target_defs = document_definitions_;
    if (edit.world_id.has_value() && page_overworld_ != nullptr) {
      target_defs = page_overworld_->mutable_tiles16_for_world(*edit.world_id);
    }
    if (edit.tile_id < 0 || edit.tile_id >= editable_tile16_count_ ||
        (target_defs &&
         edit.tile_id >= static_cast<int>(target_defs->size()))) {
      return absl::OutOfRangeError("Tile16 import is outside the document");
    }
    if (!destinations.insert({edit.world_id, edit.map_id, edit.tile_id})
             .second) {
      return absl::InvalidArgumentError(
          "Tile16 import contains a duplicate destination");
    }
    RETURN_IF_ERROR(CheckWritable(edit.tile_id));
    if (edit.map_id.has_value()) {
      if (!document_definitions_ || !page_overworld_) {
        return absl::FailedPreconditionError(
            "No page-override Overworld document");
      }
      RETURN_IF_ERROR(page_overworld_->ValidatePageTile16DefinitionEdit(
          *edit.map_id, static_cast<uint16_t>(edit.tile_id)));
    }
    ASSIGN_OR_RETURN(const auto original,
                     ReadTargetTile(edit.tile_id, edit.map_id));
    for (int q = 0; q < 4; ++q) {
      const auto& info = zelda3::Tile16QuadrantInfo(edit.tile_data, q);
      if (info.id_ >= 1024 ||
          info.id_ >= static_cast<int>(current_gfx_individual_.size()) ||
          info.palette_ > 7) {
        return absl::OutOfRangeError(
            "Tile16 import has invalid Tile8 metadata");
      }
    }
    gfx::Bitmap before, after;
    RETURN_IF_ERROR(BuildTile16BitmapFromData(original, &before));
    RETURN_IF_ERROR(BuildTile16BitmapFromData(edit.tile_data, &after));
  }
  // ApplyDefinitions refreshes the current selection after publishing. Check
  // that render now too, so its last fallible operation cannot partially apply
  // a batch. Redo/Undo repeat this preflight against the current source.
  ASSIGN_OR_RETURN(const auto current, ReadDocumentTile(current_tile16_));
  gfx::Bitmap preview;
  return BuildTile16BitmapFromData(current, &preview);
}

absl::StatusOr<std::unique_ptr<UndoAction>>
Tile16EditSession::PrepareDefinitionImport(
    const std::vector<Tile16Commit>& definitions, std::string description,
    bool route_active_page_overrides) {
  std::vector<Tile16Commit> resolved;
  resolved.reserve(definitions.size());
  for (const auto& edit : definitions) {
    Tile16Commit targeted = edit;
    if (!targeted.world_id)
      targeted.world_id =
          BoundDefinitionBank(page_overworld_, document_definitions_);
    targeted.map_id =
        ResolveCommitTargetMapId(edit, route_active_page_overrides);
    resolved.push_back(std::move(targeted));
  }
  RETURN_IF_ERROR(ValidateDefinitionImport(resolved));
  std::vector<Tile16Commit> before, after;
  for (const auto& edit : resolved) {
    // Explicit imports may address a different bank from the visible page.
    gfx::Tile16 original;
    if (edit.world_id && !edit.map_id) {
      original =
          page_overworld_->tiles16_for_world(*edit.world_id)[edit.tile_id];
    } else {
      ASSIGN_OR_RETURN(original, ReadTargetTile(edit.tile_id, edit.map_id));
    }
    auto normalized = edit.tile_data;
    zelda3::SyncTile16TilesInfo(&normalized);
    const auto target_world = edit.world_id;
    if (!SameDefinition(original, normalized)) {
      before.push_back(
          {edit.tile_id, std::move(original), edit.map_id, target_world});
      after.push_back(
          {edit.tile_id, std::move(normalized), edit.map_id, target_world});
    }
  }
  if (after.empty())
    return std::unique_ptr<UndoAction>{};
  return std::unique_ptr<UndoAction>(
      std::make_unique<Tile16DefinitionEditAction>(
          std::move(before), std::move(after),
          [this](const std::vector<Tile16Commit>& edits) {
            RETURN_IF_ERROR(ValidateDefinitionImport(edits));
            return ApplyDefinitions(edits);
          },
          std::move(description)));
}

absl::Status Tile16EditSession::ImportDefinitions(
    const std::vector<Tile16Commit>& definitions, std::string description,
    bool route_active_page_overrides) {
  ASSIGN_OR_RETURN(auto action,
                   PrepareDefinitionImport(definitions, std::move(description),
                                           route_active_page_overrides));
  if (!action)
    return absl::OkStatus();
  // Match RunEdit's chronological ordering without finalizing pending painting
  // for a refused/no-op preparation or for an externally owned action.
  if (before_edit_)
    before_edit_();
  RETURN_IF_ERROR(action->Redo());
  history_->Push(std::move(action));
  return absl::OkStatus();
}

absl::Status Tile16EditSession::RunEdit(
    const std::function<absl::Status()>& operation, uint64_t edit_group) {
  RETURN_IF_ERROR(CheckWritable(current_tile16_));
  // A map stroke must enter history before the following definition edit.
  if (before_edit_)
    before_edit_();
  const auto previous = document_edits_;
  const auto old_current = current_tile16_data_;
  const auto result = operation();
  const auto proposed = document_edits_;
  document_edits_ = previous;
  current_tile16_data_ = old_current;

  const auto bound_bank =
      BoundDefinitionBank(page_overworld_, document_definitions_);
  std::vector<Tile16Commit> before, after;
  for (const auto& [id, data] : proposed) {
    const auto target_map_id = ActivePageOverrideMapIdFor(id);
    auto original = ReadTargetTile(id, target_map_id);
    if (!original.ok()) {
      (void)SetCurrentTile(current_tile16_);
      return original.status();
    }
    if (!SameDefinition(*original, data)) {
      before.push_back({id, *original, target_map_id, bound_bank});
      after.push_back({id, data, target_map_id, bound_bank});
    }
  }
  if (!result.ok()) {
    // Restore derived previews changed by a failed render/stamp operation.
    for (const auto& edit : before) {
      gfx::Bitmap bitmap;
      if (BuildTile16BitmapFromData(edit.tile_data, &bitmap).ok()) {
        CopyTileBitmapToBlockset(edit.tile_id, bitmap);
      }
    }
    (void)SetCurrentTile(current_tile16_);
    return result;
  }
  if (after.empty())
    return SetCurrentTile(current_tile16_);
  const auto applied = ApplyDefinitions(after);
  if (!applied.ok()) {
    (void)ApplyDefinitions(before);
    document_edits_ = previous;
    return applied;
  }
  history_->Push(std::make_unique<Tile16DefinitionEditAction>(
      std::move(before), std::move(after),
      [this](const std::vector<Tile16Commit>& edits) {
        return ApplyDefinitions(edits);
      },
      std::string{}, this, edit_group));
  return absl::OkStatus();
}

absl::Status Tile16EditSession::ReplaceCurrentTile(const gfx::Tile16& data,
                                                   uint64_t edit_group) {
  return RunEdit(
      [&]() {
        current_tile16_data_ = data;
        zelda3::SyncTile16TilesInfo(&current_tile16_data_);
        RETURN_IF_ERROR(RegenerateTile16BitmapFromROM());
        MarkCurrentTileModified();
        return absl::OkStatus();
      },
      edit_group);
}
}  // namespace yaze::editor
