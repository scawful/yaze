#include "app/editor/dungeon/dungeon_editor_v2.h"
#include "app/editor/shell/feedback/toast_manager.h"

#include <array>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "app/editor/dungeon/dungeon_exchange_routes.h"
#include "app/editor/system/session/hack_manifest_save_validation.h"
#include "core/features.h"
#include "core/project.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/macro.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_stream_allocator.h"
#include "zelda3/dungeon/dungeon_torch_codec.h"
#include "zelda3/dungeon/pit_damage_table.h"
#include "zelda3/dungeon/water_fill_zone.h"

namespace yaze::editor {
namespace {

class RoomTransferAction final : public UndoAction {
 public:
  using Restore = std::function<absl::Status(const DungeonRoomDocument&)>;
  RoomTransferAction(DungeonRoomTransferPlan plan, Restore restore)
      : plan_(std::move(plan)), restore_(std::move(restore)) {}
  absl::Status Undo() override { return restore_(plan_.before); }
  absl::Status Redo() override { return restore_(plan_.after); }
  std::string Description() const override {
    return plan_.history_label.empty()
               ? absl::StrFormat("Replace room %03X contents",
                                 plan_.target_room_id)
               : plan_.history_label;
  }
  size_t MemoryUsage() const override {
    size_t bytes = sizeof(plan_);
    for (const auto* document : {&plan_.before, &plan_.after}) {
      const auto& c = document->contents;
      bytes += c.objects.size() * sizeof(zelda3::RoomObject) +
               c.chests.size() * sizeof(chest_data) +
               c.doors.size() * sizeof(zelda3::Room::Door) +
               c.sprites.size() * sizeof(DungeonSpriteSnapshot) +
               c.items.size() * sizeof(zelda3::PotItem);
    }
    return bytes;
  }

 private:
  DungeonRoomTransferPlan plan_;
  Restore restore_;
};

absl::Status CheckTransferSaveFlags(const zelda3::Room& changed) {
  const auto& f = core::FeatureFlags::get().dungeon;
  if ((!f.kSaveObjects && (changed.object_stream_dirty() ||
                           changed.object_stream_header_dirty())) ||
      (!f.kSaveRoomHeaders && changed.header_dirty()) ||
      (!f.kSaveSprites && changed.sprites_dirty()) ||
      (!f.kSaveChests && changed.chests_dirty()) ||
      (!f.kSavePotItems && changed.pot_items_dirty()) ||
      (!f.kSaveTorches && changed.torches_dirty()) ||
      (!f.kSaveBlocks && changed.blocks_dirty()) ||
      (!f.kSaveCollision && changed.custom_collision_dirty()) ||
      (!f.kSaveWaterFillZones && changed.water_fill_dirty())) {
    return absl::FailedPreconditionError(
        "A changed room domain has saving disabled; enable it before "
        "replacement");
  }
  return absl::OkStatus();
}

absl::Status AssignTransferredWaterMask(Rom& rom, const DungeonRoomStore& rooms,
                                        DungeonRoomTransferPlan& plan,
                                        bool keep_theirs = false) {
  if (!(plan.options.domains & kTransferWater) || !plan.after.water.has_data)
    return absl::OkStatus();
  ASSIGN_OR_RETURN(const auto saved, zelda3::LoadWaterFillTable(&rom));
  std::map<int, uint8_t> masks;
  for (const auto& zone : saved)
    masks[zone.room_id] = zone.sram_bit_mask;
  rooms.ForEachMaterialized([&](int id, const zelda3::Room& room) {
    if (room.has_water_fill_zone())
      masks[id] = room.water_fill_sram_bit_mask();
    else if (room.water_fill_dirty())
      masks.erase(id);
  });
  uint8_t used = 0;
  for (const auto& [id, mask] : masks) {
    if (id != plan.target_room_id)
      used |= mask;
  }
  const auto free = [used](uint8_t bit) {
    return bit && !(bit & (bit - 1)) && !(used & bit);
  };
  if (keep_theirs && free(plan.after.water.sram_bit_mask))
    return absl::OkStatus();
  const auto prior = plan.before.water.sram_bit_mask;
  if (free(prior)) {
    plan.after.water.sram_bit_mask = prior;
    return absl::OkStatus();
  }
  for (unsigned bit = 1; bit <= 128; bit <<= 1) {
    if (!(used & bit)) {
      plan.after.water.sram_bit_mask = static_cast<uint8_t>(bit);
      return absl::OkStatus();
    }
  }
  return absl::ResourceExhaustedError(
      "No free water-fill save-state bit remains");
}

// A document from another copy keeps its save-state bit unless a room here
// already uses it. Returns what to tell the user when it had to change.
absl::StatusOr<std::string> AssignBroughtInWaterMask(
    Rom& rom, const DungeonRoomStore& rooms, DungeonRoomTransferPlan& plan) {
  const uint8_t wanted = plan.after.water.sram_bit_mask;
  RETURN_IF_ERROR(
      AssignTransferredWaterMask(rom, rooms, plan, /*keep_theirs=*/true));
  if (plan.after.water.sram_bit_mask == wanted)
    return std::string();
  if (!plan.changed()) {
    return absl::FailedPreconditionError(absl::StrFormat(
        "Another room here already uses water save-state bit $%02X. Keep your "
        "collision and water for this room, or free that bit first",
        wanted));
  }
  return absl::StrFormat(
      "Room $%03X's water uses save-state bit $%02X here. Another room already "
      "uses $%02X.",
      plan.target_room_id, plan.after.water.sram_bit_mask, wanted);
}

}  // namespace

absl::Status DungeonEditorV2::EnsureRoomTransferLoaded(int room_id) {
  if (!rom_ || !rom_->is_loaded() || !IsValidRoomId(room_id)) {
    return absl::InvalidArgumentError("Choose a room in the current ROM");
  }
  const auto* existing = rooms_.GetIfMaterialized(room_id);
  if (existing && existing->rom() != rom_) {
    return absl::FailedPreconditionError("Room belongs to another ROM");
  }
  if (existing &&
      ((!existing->AreTorchesLoaded() && existing->torches_dirty()) ||
       (!existing->AreBlocksLoaded() && existing->blocks_dirty()))) {
    return absl::FailedPreconditionError(
        "Finish loading the room's torch/block edits before copying it");
  }
  // Validate before invoking the legacy void loaders. Empty/truncated streams
  // must not become apparently valid empty source collections.
  if (!existing || !existing->AreTorchesLoaded()) {
    RETURN_IF_ERROR(zelda3::ValidateDungeonTorchTable(*rom_, room_id));
  }
  if (!existing || !existing->AreSpritesLoaded()) {
    if (existing && existing->sprites_dirty()) {
      return absl::FailedPreconditionError(
          "Finish loading the room's sprite edits first");
    }
    RETURN_IF_ERROR(zelda3::ReadDungeonSpriteStream(*rom_, room_id).status());
  }
  const int contiguous_room_count =
      zelda3::ResolveContiguousRoomCount(rom_->vector());
  if (!existing || !existing->ArePotItemsLoaded()) {
    if (existing && existing->pot_items_dirty()) {
      return absl::FailedPreconditionError(
          "Finish loading the room's pot-item edits first");
    }
    // Split-table rooms have no pot-item pointer. Room::LoadPotItems
    // materializes their empty list without reading the contiguous table.
    if (room_id < contiguous_room_count) {
      RETURN_IF_ERROR(
          zelda3::ReadDungeonPotItemStream(*rom_, room_id).status());
    }
  }
  if ((!existing || !existing->AreObjectsLoaded()) &&
      zelda3::HasCustomCollisionPointerTable(rom_->size(),
                                             contiguous_room_count)) {
    RETURN_IF_ERROR(zelda3::LoadCustomCollisionMap(rom_, room_id).status());
  }
  RETURN_IF_ERROR(EnsureConnectionRoomLoaded(room_id));
  auto& room = *rooms_.GetIfLoaded(room_id);
  room.EnsureSpritesLoaded();
  if (!room.AreSpritesLoaded()) {
    return absl::FailedPreconditionError("Room sprites did not load");
  }
  if (!room.AreChestsLoaded()) {
    if (room.chests_dirty()) {
      return absl::FailedPreconditionError(
          "Finish loading the room's chest edits first");
    }
    room.LoadChests();
  }
  room.EnsurePotItemsLoaded();
  if (!room.water_fill_dirty() && !room.has_water_fill_zone()) {
    ASSIGN_OR_RETURN(const auto zones, zelda3::LoadWaterFillTable(rom_));
    for (const auto& zone : zones) {
      if (zone.room_id != room_id)
        continue;
      room.set_water_fill_sram_bit_mask(zone.sram_bit_mask);
      for (const auto offset : zone.fill_offsets)
        room.SetWaterFillTile(offset % 64, offset / 64, true);
      room.ClearWaterFillDirty();
      break;
    }
  }
  if (!room.AreTorchesLoaded())
    room.LoadTorches();
  if (!room.AreBlocksLoaded())
    room.LoadBlocks();
  if (!room.AreChestsLoaded() || !room.ArePotItemsLoaded() ||
      !room.AreTorchesLoaded() || !room.AreBlocksLoaded()) {
    return absl::FailedPreconditionError(
        "Room data did not fully load; repair the source before copying it");
  }
  return absl::OkStatus();
}

absl::StatusOr<std::string> DungeonEditorV2::ExportRoomDocument(int room_id) {
  RETURN_IF_ERROR(EnsureRoomTransferLoaded(room_id));
  return SerializeDungeonRoomDocument(
      CaptureDungeonRoomDocument(*rooms_.GetIfLoaded(room_id)));
}

absl::StatusOr<DungeonRoomDocument> DungeonEditorV2::CaptureRoomDocument(
    int room_id) {
  RETURN_IF_ERROR(EnsureRoomTransferLoaded(room_id));
  return CaptureDungeonRoomDocument(*rooms_.GetIfLoaded(room_id));
}

absl::Status DungeonEditorV2::BringInRoom(int room_id,
                                          const DungeonRoomDocument& merged,
                                          uint16_t domains) {
  RETURN_IF_ERROR(EnsureRoomTransferLoaded(room_id));
  // A pending drag or property edit belongs to its own Undo step.
  FinalizePendingUndoActions();
  ASSIGN_OR_RETURN(
      auto plan,
      PlanDungeonRoomTransfer(*rooms_.GetIfLoaded(room_id), merged,
                              {.domains = domains, .copy_destinations = true}));
  if (!plan.changed())
    return absl::OkStatus();
  CaptureTransferSelection(plan);
  ASSIGN_OR_RETURN(const std::string water_note,
                   AssignBroughtInWaterMask(*rom_, rooms_, plan));
  plan.with_pending_rooms = true;
  plan.history_label = absl::StrFormat("Bring in room $%03X", room_id);
  RETURN_IF_ERROR(ApplyRoomTransfer(plan));
  if (!water_note.empty() && dependencies_.toast_manager)
    dependencies_.toast_manager->Show(water_note, ToastType::kInfo);
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::ReapplyRoom(int room_id,
                                          const DungeonRoomDocument& document,
                                          uint16_t domains) {
  RETURN_IF_ERROR(EnsureRoomTransferLoaded(room_id));
  ASSIGN_OR_RETURN(
      auto plan,
      PlanDungeonRoomTransfer(*rooms_.GetIfLoaded(room_id), document,
                              {.domains = domains, .copy_destinations = true}));
  if (!plan.changed())
    return absl::OkStatus();
  ASSIGN_OR_RETURN(const std::string water_note,
                   AssignBroughtInWaterMask(*rom_, rooms_, plan));
  plan.history_label = absl::StrFormat("Your edits to room $%03X", room_id);
  RETURN_IF_ERROR(PublishRoomTransfer(plan));
  if (!water_note.empty() && dependencies_.toast_manager)
    dependencies_.toast_manager->Show(water_note, ToastType::kInfo);
  return absl::OkStatus();
}

void DungeonEditorV2::CaptureTransferSelection(DungeonRoomTransferPlan& plan) {
  auto capture_selection = [&](DungeonCanvasViewer* viewer) {
    if (!viewer || viewer->current_room_id() != plan.target_room_id)
      return;
    plan.before.contents.selected_objects =
        viewer->object_interaction().GetSelectedObjectIndices();
    plan.before.contents.selected_entities = viewer->object_interaction()
                                                 .entity_coordinator()
                                                 .SelectedEntitiesForEdit();
  };
  room_viewers_.ForEach([&](int, std::unique_ptr<DungeonCanvasViewer>& viewer) {
    capture_selection(viewer.get());
  });
  capture_selection(workbench_compare_viewer_.get());
  capture_selection(workbench_viewer_.get());
}

absl::StatusOr<DungeonRoomTransferPlan> DungeonEditorV2::PreviewRoomTransfer(
    int target_room_id, int source_room_id, const std::string& json,
    const DungeonRoomTransferOptions& options) {
  if (source_room_id < -1) {
    return absl::InvalidArgumentError("Invalid source room");
  }
  if (source_room_id == target_room_id) {
    return absl::InvalidArgumentError("Choose a different source room");
  }
  DungeonRoomDocument source;
  if (source_room_id >= 0) {
    RETURN_IF_ERROR(EnsureRoomTransferLoaded(source_room_id));
    source = CaptureDungeonRoomDocument(*rooms_.GetIfLoaded(source_room_id));
  } else {
    ASSIGN_OR_RETURN(source, ParseDungeonRoomDocument(json));
  }
  RETURN_IF_ERROR(EnsureRoomTransferLoaded(target_room_id));
  ASSIGN_OR_RETURN(auto plan,
                   PlanDungeonRoomTransfer(*rooms_.GetIfLoaded(target_room_id),
                                           source, options));
  if (source_room_id >= 0) {
    plan.clone_source_room_id = source_room_id;
    plan.clone_source_before = std::move(source);
  }
  CaptureTransferSelection(plan);
  RETURN_IF_ERROR(AssignTransferredWaterMask(*rom_, rooms_, plan));
  if (plan.changed())
    RETURN_IF_ERROR(PreflightRoomTransfer(plan));
  return plan;
}

absl::Status DungeonEditorV2::PreflightRoomTransfer(
    const DungeonRoomTransferPlan& plan, const DungeonRoomTransferPlan* other) {
  Rom scratch(*rom_);
  // Only a detached model is visible to serializers: no live renderer, palette
  // state, history, source files or borrowed room buffers can be mutated here.
  // GameData is roughly 1.8 MB; keep it off small worker/WebAssembly stacks.
  // Declare it before the editor so borrowed state outlives editor teardown.
  auto scratch_game = std::make_unique<zelda3::GameData>();
  auto shadow = std::make_unique<DungeonEditorV2>(&scratch);
  if (game_data_)
    scratch_game->version = game_data_->version;
  shadow->SetGameData(scratch_game.get());
  shadow->dependencies_.project = dependencies_.project;
  rooms_.ForEachMaterialized([&](int id, const zelda3::Room& original) {
    auto& copy = shadow->rooms_[id];
    copy = zelda3::Room(id, &scratch, scratch_game.get());
    if (original.AreTorchesLoaded())
      copy.LoadTorches();
    if (original.AreBlocksLoaded())
      copy.LoadBlocks();
    ApplyDungeonRoomDocument(copy, CaptureDungeonRoomDocument(original));
    for (auto& object : copy.GetTileObjects())
      object.SetRom(&scratch);
    copy.SetLoaded(original.IsLoaded());
    copy.RestoreSaveDirtySnapshot(original.CaptureSaveDirtySnapshot());
  });
  // The water table is project-owned and may precede room materialization.
  // Include saved zones absent from the live room store in global preflight.
  ASSIGN_OR_RETURN(const auto saved_zones,
                   zelda3::LoadWaterFillTable(&scratch));
  for (const auto& zone : saved_zones) {
    if (shadow->rooms_.GetIfMaterialized(zone.room_id))
      continue;
    auto& copy = shadow->rooms_[zone.room_id];
    copy.set_water_fill_sram_bit_mask(zone.sram_bit_mask);
    for (const auto offset : zone.fill_offsets)
      copy.SetWaterFillTile(offset % 64, offset / 64, true);
    copy.ClearWaterFillDirty();
  }
  // Stage both documents before the first shared-table serializer runs.
  auto stage = [&](const DungeonRoomTransferPlan& side) -> absl::Status {
    auto& target = *shadow->rooms_.GetIfLoaded(side.target_room_id);
    // Check only newly changed domains; older unrelated unsaved edits retain
    // their normal Save behavior in the subsequent shared-table preflight.
    const auto prior_dirty = target.CaptureSaveDirtySnapshot();
    target.ClearSaveDirtyState();
    target.ClearCustomCollisionDirty();
    target.ClearWaterFillDirty();
    ApplyDungeonRoomDocument(target, side.after);
    RETURN_IF_ERROR(CheckTransferSaveFlags(target));
    const auto changed_dirty = target.CaptureSaveDirtySnapshot();
    target.RestoreSaveDirtySnapshot(prior_dirty);
    auto combined = prior_dirty;
    combined.header |= changed_dirty.header;
    combined.object_stream |= changed_dirty.object_stream;
    combined.object_stream_header |= changed_dirty.object_stream_header;
    combined.sprites |= changed_dirty.sprites;
    combined.chests |= changed_dirty.chests;
    combined.pot_items |= changed_dirty.pot_items;
    combined.torches |= changed_dirty.torches;
    combined.blocks |= changed_dirty.blocks;
    combined.custom_collision |= changed_dirty.custom_collision;
    combined.water_fill |= changed_dirty.water_fill;
    combined.water_fill_sram_bit_mask = side.after.water.sram_bit_mask;
    combined.block_load_orders = changed_dirty.block_load_orders;
    target.RestoreSaveDirtySnapshot(combined);
    if (core::FeatureFlags::get().dungeon.kSaveRoomHeaders &&
        target.header_dirty()) {
      RETURN_IF_ERROR(
          ValidateRoomHeaderOwnership(scratch, side.target_room_id));
    }
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(stage(plan));
  if (other) {
    RETURN_IF_ERROR(stage(*other));
    // A room header stores the warp destination. A separate table decides
    // whether the player takes damage instead. Never infer absence from a
    // detached editor or a partially initialized GameData.
    const auto pit_info = zelda3::PitDamageTable::InspectRomFormat(scratch);
    if (pit_info.format != zelda3::PitDamageTableFormat::kVanillaInline) {
      return absl::FailedPreconditionError(
          pit_info.format == zelda3::PitDamageTableFormat::kHookedExtended
              ? "Pit damage lookup is hooked (JML at PC 0x394A5); room swap "
                "cannot verify or move pit damage safely."
              : "Invalid pit damage table signature at PC 0x394A5.");
    }
    zelda3::PitDamageTable saved_pits;
    RETURN_IF_ERROR(zelda3::PitDamageTable::LoadFromRom(&scratch, &saved_pits));
    const int a = plan.target_room_id, b = other->target_room_id;
    const auto* live_pits =
        game_data_ ? &game_data_->pit_damage_table : nullptr;
    if (!live_pits || live_pits->room_ids().empty()) {
      if (saved_pits.Contains(a) || saved_pits.Contains(b))
        return absl::FailedPreconditionError(
            "Load the project's pit damage table before swapping these rooms.");
    } else {
      if (!live_pits->dirty() && live_pits->room_ids() != saved_pits.room_ids())
        return absl::FailedPreconditionError(
            "Pit damage changed in the ROM. Refresh the rooms before "
            "swapping.");
      auto& pits = scratch_game->pit_damage_table;
      pits = game_data_->pit_damage_table;
      if (pits.Contains(a) != pits.Contains(b)) {
        if (!core::FeatureFlags::get().dungeon.kSavePits ||
            rom::IsNativeSpecialOverworldLayout(scratch.InspectLyraLayout()))
          return absl::FailedPreconditionError(
              "Pit damage must move too. This save path cannot write it.");
        const bool from_a = pits.Contains(a);
        RETURN_IF_ERROR(pits.ReplaceRoomId(from_a ? a : b, from_a ? b : a));
        RETURN_IF_ERROR(pits.SaveToRom(&scratch));
      }
    }
  }
  if (other || plan.with_pending_rooms) {
    // A second swap can overlap the first before File > Save. Account for
    // every pending stream in native save order, including rooms outside
    // this pair, without invoking palette or entrance writers.
    RETURN_IF_ERROR(shadow->ValidateSaveScope(-1, true));
    ASSIGN_OR_RETURN(const auto stream_ranges,
                     shadow->PlanPendingRoomStreamRanges({}));
    if (dependencies_.project &&
        dependencies_.project->hack_manifest.loaded()) {
      RETURN_IF_ERROR(ValidateHackManifestSaveConflicts(
          dependencies_.project->hack_manifest,
          dependencies_.project->rom_metadata.write_policy, stream_ranges,
          other ? "matrix room swaps" : "bring in room", "DungeonEditorV2",
          nullptr));
    }
    // Write each pending room in ascending order, then write shared tables
    // once through the final room-only save. Never commit scratch bytes.
    std::vector<int> pending;
    shadow->rooms_.ForEachLoaded([&](int id, const zelda3::Room& room) {
      if (id == plan.target_room_id || (other && id == other->target_room_id) ||
          room.object_stream_dirty() || room.object_stream_header_dirty() ||
          room.sprites_dirty() || room.header_dirty())
        pending.push_back(id);
    });
    if (other && pending.size() < 2)
      return absl::FailedPreconditionError("Both rooms must remain loaded.");
    RETURN_IF_ERROR(shadow->ExchangePendingObjectSlots());
    for (size_t i = 0; i + 1 < pending.size(); ++i) {
      RETURN_IF_ERROR(shadow->SaveRoomData(pending[i]));
    }
    RETURN_IF_ERROR(shadow->SaveRoomImpl(pending.back(), true));
  } else {
    RETURN_IF_ERROR(shadow->SaveRoomImpl(plan.target_room_id, true));
  }
  for (const auto* side : {&plan, other}) {
    if (!side || !(side->options.domains & kTransferWater))
      continue;
    const auto* saved = shadow->rooms_.GetIfLoaded(side->target_room_id);
    // Auto is an allocation request. A pair preview writes only to scratch;
    // leave the live value at zero until the real save assigns it.
    if (other && side->after.water.has_data &&
        side->after.water.sram_bit_mask == 0 &&
        saved->water_fill_sram_bit_mask() != 0)
      continue;
    if (side->after.water.has_data &&
        saved->water_fill_sram_bit_mask() != side->after.water.sram_bit_mask)
      return absl::FailedPreconditionError(
          "Water-fill state bits changed. Preview again.");
  }
  bool changed_other_mask = false;
  rooms_.ForEachMaterialized([&](int id, const zelda3::Room& original) {
    const auto* copy = shadow->rooms_.GetIfMaterialized(id);
    if (id != plan.target_room_id && (!other || id != other->target_room_id) &&
        original.has_water_fill_zone() && copy &&
        (!other || original.water_fill_sram_bit_mask() != 0) &&
        original.water_fill_sram_bit_mask() != copy->water_fill_sram_bit_mask())
      changed_other_mask = true;
  });
  if (changed_other_mask) {
    return absl::FailedPreconditionError(
        "Replacement would reassign another room's water-fill state bit");
  }
  // Check the actual serialized changes as well as the save path's estimated
  // ranges, covering shared torch/block tables and allocator metadata.
  if (dependencies_.project && dependencies_.project->hack_manifest.loaded()) {
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    const auto& before = rom_->vector();
    const auto& after = scratch.vector();
    if (before.size() != after.size()) {
      return absl::FailedPreconditionError(
          "Room replacement cannot resize the ROM");
    }
    for (size_t i = 0; i < before.size();) {
      if (before[i] == after[i]) {
        ++i;
        continue;
      }
      const size_t start = i++;
      while (i < before.size() && before[i] != after[i])
        ++i;
      ranges.emplace_back(start, i);
    }
    RETURN_IF_ERROR(ValidateHackManifestSaveConflicts(
        dependencies_.project->hack_manifest,
        dependencies_.project->rom_metadata.write_policy, ranges,
        "room clone/import", "DungeonEditorV2", nullptr));
  }
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::ApplyRoomTransfer(
    const DungeonRoomTransferPlan& plan) {
  auto validate = [&]() -> absl::Status {
    const auto* target = rooms_.GetIfLoaded(plan.target_room_id);
    if (plan.rom != rom_ || !target || target->rom() != rom_ ||
        target->id() != plan.target_room_id ||
        !SameDungeonRoomDocument(CaptureDungeonRoomDocument(*target),
                                 plan.before)) {
      return absl::FailedPreconditionError(
          "Room changed since preview; preview again");
    }
    if (plan.clone_source_room_id >= 0) {
      const auto* source = rooms_.GetIfLoaded(plan.clone_source_room_id);
      if (!source || source->rom() != rom_ || !plan.clone_source_before ||
          !SameDungeonRoomDocument(CaptureDungeonRoomDocument(*source),
                                   *plan.clone_source_before)) {
        return absl::FailedPreconditionError(
            "Source room changed; preview again");
      }
    }
    ASSIGN_OR_RETURN(
        const auto checked,
        PlanDungeonRoomTransfer(*target, plan.after, plan.options));
    if (!SameDungeonRoomDocument(checked.after, plan.after)) {
      return absl::InvalidArgumentError(
          "Room preview does not match its copy options");
    }
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(validate());
  if (!plan.changed())
    return absl::OkStatus();
  RETURN_IF_ERROR(PreflightRoomTransfer(plan));
  FinalizePendingUndoActions();
  RETURN_IF_ERROR(validate());
  // Gesture finalization can alter shared-table occupancy in another room.
  RETURN_IF_ERROR(PreflightRoomTransfer(plan));
  return PublishRoomTransfer(plan);
}

absl::Status DungeonEditorV2::PublishRoomTransfer(
    const DungeonRoomTransferPlan& plan) {
  RETURN_IF_ERROR(RestoreRoomTransfer(plan.target_room_id, plan.after));
  auto history = plan;
  history.clone_source_before.reset();
  undo_manager_.Push(std::make_unique<RoomTransferAction>(
      std::move(history), [this, id = plan.target_room_id,
                           rom = rom_](const DungeonRoomDocument& state) {
        if (rom_ != rom)
          return absl::FailedPreconditionError(
              "Room history belongs to another ROM");
        return RestoreRoomTransfer(id, state);
      }));
  return absl::OkStatus();
}

namespace {
// Saving may assign physical block slots. Compare authored fields only so
// that a successful Save never invalidates the next Undo or Redo.
bool SameExchangeRoom(const zelda3::Room& room,
                      const DungeonRoomDocument& expected) {
  auto actual = CaptureDungeonRoomDocument(room);
  if (actual.contents.objects.size() != expected.contents.objects.size())
    return false;
  for (size_t i = 0; i < actual.contents.objects.size(); ++i)
    actual.contents.objects[i].set_block_load_order(
        expected.contents.objects[i].block_load_order());
  return SameDungeonRoomDocument(actual, expected);
}

// After a Save, bind each Auto zone to the bit actually allocated to it.
// Apply only during history replay, never to relax a stale preview check.
using ExchangePair = std::array<DungeonRoomTransferPlan, 2>;
absl::Status BindSavedWaterBits(
    Rom& rom, const DungeonRoomStore& rooms, ExchangePair& history,
    bool forward, bool exchange_pending,
    const std::unordered_map<int, uint8_t>& published) {
  for (size_t i = 0; i < history.size(); ++i) {
    auto& here = history[i];
    auto& expected = forward ? here.before.water : here.after.water;
    if (!expected.has_data || expected.sram_bit_mask != 0)
      continue;
    const auto* room = rooms.GetIfLoaded(here.target_room_id);
    // Two identical zones can both move away from their saved owners.
    // A shape and a unique bit alone cannot identify the last move.
    const auto last = published.find(here.target_room_id);
    const bool moved = exchange_pending && last != published.end();
    if (room && moved && last->second != room->water_fill_sram_bit_mask())
      return absl::FailedPreconditionError(
          "Water-fill state changed since the last room swap.");
    if (!room || !room->water_fill_sram_bit_mask())
      continue;
    const auto mask = room->water_fill_sram_bit_mask();
    if (mask & (mask - 1))
      continue;
    ASSIGN_OR_RETURN(const auto zones, zelda3::LoadWaterFillTable(&rom));
    // The second Undo can see an already moved zone. Follow its unique
    // saved bit, never a lookalike footprint or a still-owned bit.
    const zelda3::WaterFillZoneEntry* saved = nullptr;
    for (const auto& zone : zones) {
      if (zone.sram_bit_mask != mask)
        continue;
      if (saved)
        return absl::FailedPreconditionError("Ambiguous water-fill state bit.");
      saved = &zone;
    }
    if (!saved)
      continue;
    // Undoing an ordinary water edit marks even the restored zone dirty.
    // An exact match to this room's own saved bit and shape is sufficient.
    // Moving a saved bit between rooms also needs the last published move.
    if (saved->room_id != here.target_room_id) {
      const auto* prior = rooms.GetIfLoaded(saved->room_id);
      if (!moved || !room->water_fill_dirty() || !prior ||
          !prior->water_fill_dirty() ||
          (prior->has_water_fill_zone() &&
           prior->water_fill_sram_bit_mask() == mask))
        continue;
    }
    bool duplicate = false;
    rooms.ForEachMaterialized([&](int id, const zelda3::Room& other) {
      if (id != here.target_room_id && other.has_water_fill_zone() &&
          other.water_fill_sram_bit_mask() == mask)
        duplicate = true;
    });
    if (duplicate)
      continue;
    decltype(expected.tiles) restored{};
    for (const auto offset : saved->fill_offsets) {
      if (offset >= restored.size() || restored[offset])
        return absl::FailedPreconditionError("Invalid saved water-fill tile.");
      restored[offset] = 1;
    }
    if (restored != expected.tiles)
      continue;
    auto& peer = history[1 - i];
    auto& destination = forward ? peer.after.water : peer.before.water;
    destination.sram_bit_mask = expected.sram_bit_mask = mask;
  }
  return absl::OkStatus();
}

class RoomExchangeAction final : public UndoAction {
 public:
  using Publish = std::function<absl::Status(bool)>;
  RoomExchangeAction(Publish publish, std::string description, size_t bytes)
      : publish_(std::move(publish)),
        description_(std::move(description)),
        bytes_(bytes) {}
  absl::Status Undo() override { return publish_(false); }
  absl::Status Redo() override { return publish_(true); }
  std::string Description() const override { return description_; }
  size_t MemoryUsage() const override { return bytes_; }

 private:
  Publish publish_;
  std::string description_;
  size_t bytes_;
};
}  // namespace

absl::StatusOr<std::function<absl::Status()>>
DungeonEditorV2::PrepareRoomExchange(int first, int second,
                                     std::string* summary) {
  if (first == second || !summary)
    return absl::InvalidArgumentError("Choose two different rooms.");
  for (const int id : {first, second}) {
    if (rom_ && rom_->is_loaded() && IsValidRoomId(id))
      RETURN_IF_ERROR(exchange_routes::CheckRoom(*rom_, id));
  }
  RETURN_IF_ERROR(EnsureRoomTransferLoaded(first));
  RETURN_IF_ERROR(EnsureRoomTransferLoaded(second));
  if (zelda3::IsCompiledSplitTableRom(rom_->vector()))
    return absl::FailedPreconditionError(
        "Open the editable project to swap rooms.");
  // Looking up a viewer via GetViewerForRoom can instantiate a panel or
  // change the LRU. Only inspect the views that actually exist.
  // Standalone and workbench can both display this room. The permanent
  // read-only comparison pane isn't an editor and doesn't participate.
  auto current_view = [this](int id) -> absl::StatusOr<DungeonCanvasViewer*> {
    DungeonCanvasViewer* standalone = nullptr;
    room_viewers_.ForEach(
        [&](int, std::unique_ptr<DungeonCanvasViewer>& viewer) {
          if (viewer && viewer->current_room_id() == id)
            standalone = viewer.get();
        });
    auto* workbench = workbench_viewer_.get();
    if (workbench && workbench->current_room_id() != id)
      workbench = nullptr;
    for (auto* viewer : {standalone, workbench}) {
      if (viewer &&
          (viewer->header_read_only() || viewer->IsPreviewingRoomState(id)))
        return absl::FailedPreconditionError(absl::StrFormat(
            "Return to the editable room in %s for $%03X.",
            viewer == workbench ? "Workbench" : "the room panel", id));
    }
    if (standalone &&
        (focused_standalone_room_ == id || !IsWorkbenchWorkflowEnabled()))
      return standalone;
    return workbench ? workbench : standalone;
  };
  auto prepare = [&](int target,
                     int source) -> absl::StatusOr<DungeonRoomTransferPlan> {
    const auto* room = rooms_.GetIfLoaded(target);
    auto donor = CaptureDungeonRoomDocument(*rooms_.GetIfLoaded(source));
    ASSIGN_OR_RETURN(
        auto side, PlanDungeonRoomTransfer(*room, donor, {kTransferAll, true}));
    ASSIGN_OR_RETURN(auto* viewer, current_view(target));
    if (viewer) {
      auto& interaction = viewer->object_interaction();
      side.before.contents.selected_objects =
          interaction.GetSelectedObjectIndices();
      side.before.contents.selected_entities =
          interaction.entity_coordinator().SelectedEntitiesForEdit();
    }
    return side;
  };
  ASSIGN_OR_RETURN(auto a, prepare(first, second));
  ASSIGN_OR_RETURN(auto b, prepare(second, first));
  auto pit = [this](int id) {
    return game_data_ && game_data_->pit_damage_table.Contains(id);
  };
  const bool pit_a = pit(first), pit_b = pit(second);
  if (!a.changed() && !b.changed() && pit_a == pit_b)
    return absl::FailedPreconditionError("These rooms already match.");
  RETURN_IF_ERROR(PreflightRoomTransfer(a, &b));
  const auto inspect = [this, first, second]() {
    const bool oracle =
        dependencies_.project && dependencies_.project->IsOracleCompatible();
    auto review =
        exchange_routes::Inspect(*rom_, rooms_, first, second, oracle);
    review.arrivals = {RoomArrivalSlots(first), RoomArrivalSlots(second)};
    return review;
  };
  const auto reviewed = inspect();
  const auto describe = [&](const DungeonRoomTransferPlan& p) {
    const int id = p.target_room_id;
    const auto& data = p.before.contents;
    const int incoming =
        static_cast<int>(reviewed.arrivals[id == first ? 0 : 1].size());
    return absl::StrFormat(
               "$%03X   %zu objects, %zu doors, %zu sprites, %zu items, %zu "
               "chests%s%s%s\n"
               "%d entrance or spawn records stay here.",
               id, data.objects.size(), data.doors.size(), data.sprites.size(),
               data.items.size(), data.chests.size(),
               p.before.collision.has_data ? ", collision" : "",
               p.before.water.has_data ? ", water fill" : "",
               pit(id) ? ", pit damage" : "", incoming) +
           reviewed.Incoming(id);
  };
  *summary = describe(a) + "\n\n" + describe(b) + reviewed.warnings +
             DescribeSwapConnections(first, second);
  const size_t bytes = RoomTransferAction(a, {}).MemoryUsage() +
                       RoomTransferAction(b, {}).MemoryUsage();
  auto pair = std::make_shared<ExchangePair>(
      std::array<DungeonRoomTransferPlan, 2>{std::move(a), std::move(b)});
  const auto validate = [this, first, second, pit, pit_a, pit_b, current_view,
                         game = game_data_, project = dependencies_.project](
                            bool forward,
                            const ExchangePair& expected) -> absl::Status {
    if (game != game_data_ || project != dependencies_.project ||
        pit(first) != (forward ? pit_a : pit_b) ||
        pit(second) != (forward ? pit_b : pit_a))
      return absl::FailedPreconditionError("Project or pit damage changed.");
    for (const auto& side : expected) {
      const auto* room = rooms_.GetIfLoaded(side.target_room_id);
      if (!room || !rom_ || !rom_->is_loaded() || side.rom != rom_ ||
          room->rom() != rom_ || room->id() != side.target_room_id ||
          !SameExchangeRoom(*room, forward ? side.before : side.after))
        return absl::FailedPreconditionError(
            absl::StrFormat("Room $%03X changed. Review both rooms again.",
                            side.target_room_id));
      RETURN_IF_ERROR(current_view(side.target_room_id).status());
    }
    return absl::OkStatus();
  };
  auto used = std::make_shared<bool>(false);
  auto publish = [this, pair, validate, first, second, pit_a, used,
                  pit_b](bool forward) -> absl::Status {
    auto history = *pair;
    if (*used && rom_ && rom_->is_loaded() && history[0].rom == rom_) {
      RETURN_IF_ERROR(BindSavedWaterBits(*rom_, rooms_, history, forward,
                                         exchange_pending_,
                                         exchanged_water_masks_));
    }
    RETURN_IF_ERROR(validate(forward, history));
    auto changes = history;
    if (!forward)
      for (auto& side : changes)
        std::swap(side.before, side.after);
    RETURN_IF_ERROR(PreflightRoomTransfer(changes[0], &changes[1]));
    RETURN_IF_ERROR(validate(forward, history));
    // No callbacks or room changes until all fallible checks pass. Publish
    // both models first, so connected views never see a half-swapped pair.
    if (pit_a != pit_b) {
      const bool from_a = forward ? pit_a : pit_b;
      RETURN_IF_ERROR(game_data_->pit_damage_table.ReplaceRoomId(
          from_a ? first : second, from_a ? second : first));
    }
    for (const auto& side : changes) {
      auto& room = *rooms_.GetIfLoaded(side.target_room_id);
      ApplyDungeonRoomDocument(room, side.after);
      for (auto& object : room.GetTileObjects())
        object.SetRom(rom_);
      room.MarkObjectsDirty();
    }
    *pair = std::move(history);
    if (!exchange_pending_)
      exchanged_water_masks_.clear();
    for (const auto& side : changes) {
      if (side.after.water.has_data)
        exchanged_water_masks_[side.target_room_id] =
            side.after.water.sram_bit_mask;
      else
        exchanged_water_masks_.erase(side.target_room_id);
    }
    exchange_pending_ = true;
    TrackRoomSwap(first, second);
    InvalidateConnectedRoomGraphs();
    for (const auto& side : changes) {
      const int id = side.target_room_id;
      RefreshRoomMetadataViews(id);
      rooms_.GetIfLoaded(id)->RenderRoomGraphics();
      RefreshSelectionEditViews(id, &side.after.contents);
    }
    undo_restore_triggered_ping_ = true;
    return absl::OkStatus();
  };
  return std::function<absl::Status()>([this, first, second, validate, publish,
                                        bytes, inspect, reviewed, used,
                                        pair]() -> absl::Status {
    if (*used)
      return absl::FailedPreconditionError("Review the rooms again.");
    RETURN_IF_ERROR(validate(true, *pair));
    FinalizePendingUndoActions();
    RETURN_IF_ERROR(validate(true, *pair));
    if (!(inspect() == reviewed))
      return absl::FailedPreconditionError(
          "Arrivals or destinations changed. Review the rooms again.");
    RETURN_IF_ERROR(publish(true));
    *used = true;
    undo_manager_.Push(std::make_unique<RoomExchangeAction>(
        publish, absl::StrFormat("Swap rooms $%03X and $%03X", first, second),
        bytes));
    return absl::OkStatus();
  });
}

absl::Status DungeonEditorV2::RestoreRoomTransfer(
    int room_id, const DungeonRoomDocument& document) {
  auto* room = rooms_.GetIfLoaded(room_id);
  if (!room || room->rom() != rom_ || room->id() != room_id) {
    return absl::FailedPreconditionError(
        "Room replacement target is not loaded");
  }
  ApplyDungeonRoomDocument(*room, document);
  for (auto& object : room->GetTileObjects())
    object.SetRom(rom_);
  RefreshRoomMetadataViews(room_id);
  // Full document replacement also changes room geometry.
  room->MarkObjectsDirty();
  if (rom_ && room->rom() == rom_ && rom_->is_loaded())
    room->RenderRoomGraphics();
  RefreshSelectionEditViews(room_id, &document.contents);
  undo_restore_triggered_ping_ = true;
  return absl::OkStatus();
}

}  // namespace yaze::editor
