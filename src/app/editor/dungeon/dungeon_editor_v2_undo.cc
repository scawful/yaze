// Undo/redo, clipboard, and room-state restore implementation for
// DungeonEditorV2. Split out of dungeon_editor_v2.cc to keep that
// translation unit within the editor source-size guardrail. Class
// declaration lives in dungeon_editor_v2.h.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <exception>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/types/span.h"
#include "app/editor/dungeon/castle_guard_preview.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/dungeon/inspectors/door_editor_content.h"
#include "app/editor/dungeon/inspectors/palette_editor_content.h"
#include "app/editor/dungeon/selectors/object_selector_content.h"
#include "app/editor/dungeon/sprite_key_pixels.h"
#include "app/editor/dungeon/ui/window/custom_collision_panel.h"
#include "app/editor/dungeon/ui/window/dungeon_entrances_panel.h"
#include "app/editor/dungeon/ui/window/item_editor_panel.h"
#include "app/editor/dungeon/ui/window/minecart_track_editor_panel.h"
#include "app/editor/dungeon/ui/window/object_tile_editor_panel.h"
#include "app/editor/dungeon/ui/window/overlay_manager_panel.h"
#include "app/editor/dungeon/ui/window/room_tag_editor_panel.h"
#include "app/editor/dungeon/ui/window/sprite_editor_panel.h"
#include "app/editor/dungeon/ui/window/water_fill_panel.h"
#include "app/editor/dungeon/widgets/dungeon_status_bar.h"
#include "app/editor/dungeon/workspace/dungeon_workbench_content.h"
#include "app/editor/dungeon/workspace/room_browser_content.h"
#include "app/editor/dungeon/workspace/room_graphics_content.h"
#include "app/editor/dungeon/workspace/room_matrix_content.h"
#include "app/editor/editor_manager.h"
#include "app/editor/events/core_events.h"
#include "app/editor/graphics/graphics_editor.h"
#include "app/editor/menu/status_bar.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/editor/system/session/hack_manifest_save_validation.h"
#include "app/editor/system/session/user_settings.h"
#include "app/editor/system/workspace/workspace_window_manager.h"
#include "app/emu/mesen/mesen_client_registry.h"
#include "app/emu/mesen/mesen_socket_client.h"
#include "app/emu/render/emulator_render_service.h"
#include "app/gfx/backend/irenderer.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/palette_manager.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/ui_config.h"
#include "core/features.h"
#include "core/project.h"
#include "dungeon_editor_v2.h"
#include "imgui/imgui.h"
#include "rom/snes.h"
#include "util/i18n/tr.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/dungeon_editor_system.h"
#include "zelda3/dungeon/dungeon_rom_addresses.h"
#include "zelda3/dungeon/dungeon_validator.h"
#include "zelda3/dungeon/object_dimensions.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/water_fill_zone.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {

namespace {

class RoomGraphicsSheetAction final : public UndoAction {
 public:
  using Apply = std::function<absl::Status(uint8_t, uint8_t)>;
  RoomGraphicsSheetAction(int group, int slot, uint8_t before, uint8_t after,
                          Apply apply)
      : group_(group),
        slot_(slot),
        before_(before),
        after_(after),
        apply_(std::move(apply)) {}
  absl::Status Undo() override { return apply_(after_, before_); }
  absl::Status Redo() override { return apply_(before_, after_); }
  std::string Description() const override {
    return absl::StrFormat("Room graphics group %02X slot %d", group_, slot_);
  }
  size_t MemoryUsage() const override { return sizeof(*this); }

 private:
  int group_;
  int slot_;
  uint8_t before_;
  uint8_t after_;
  Apply apply_;
};

}  // namespace

absl::Status DungeonEditorV2::EditRoomGraphicsSheet(int room_id, int slot,
                                                    int sheet_id) {
  if (!game_data_ || !rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("No loaded graphics session");
  }
  auto* room = rooms_.GetIfMaterialized(room_id);
  if (!room || slot < 3 || slot > 6 || sheet_id < 0 ||
      sheet_id >= zelda3::GraphicsSheetStore::kSheetCount) {
    return absl::InvalidArgumentError("Choose a roomset slot (3-6) and sheet");
  }
  if (sheet_id != 0 && (!game_data_->sheet_store.HasSheet(sheet_id) ||
                        zelda3::GetGfxSheetStorageKind(sheet_id) ==
                            zelda3::GfxSheetStorageKind::kCompressed2bpp)) {
    return absl::InvalidArgumentError(
        "Room backgrounds require a loaded 3bpp sheet");
  }
  const int group = room->blockset();
  if (group >= static_cast<int>(game_data_->room_blockset_ids.size())) {
    return absl::OutOfRangeError("Room graphics group is unavailable");
  }
  const uint8_t before = game_data_->room_blockset_ids[group][slot - 3];
  const auto after = static_cast<uint8_t>(sheet_id);
  if (before == after) {
    return absl::OkStatus();
  }
  FinalizePendingUndoActions();
  auto apply = [this, owner = game_data_, source_rom = rom_, group, slot](
                   uint8_t expected, uint8_t value) -> absl::Status {
    if (game_data_ != owner || rom_ != source_rom) {
      return absl::FailedPreconditionError(
          "Graphics assignment belongs to another session");
    }
    auto& assigned = game_data_->room_blockset_ids[group][slot - 3];
    if (assigned != expected) {
      return absl::FailedPreconditionError(
          "Graphics assignment changed elsewhere; Undo was not applied");
    }
    assigned = value;
    rooms_.ForEachMaterialized([group](int, zelda3::Room& affected) {
      if (affected.blockset() == group) {
        affected.MarkGraphicsDirty();
      }
    });
    rom_->set_dirty(true);
    return absl::OkStatus();
  };
  RETURN_IF_ERROR(apply(before, after));
  undo_manager_.Push(std::make_unique<RoomGraphicsSheetAction>(
      group, slot, before, after, std::move(apply)));
  return absl::OkStatus();
}

void DungeonEditorV2::FinalizePendingUndoActions() {
  // Closing history alone leaves a handler's drag/paint gesture running, so its
  // next movement could bypass the before-snapshot. End gestures first.
  room_viewers_.ForEach([](int, std::unique_ptr<DungeonCanvasViewer>& viewer) {
    if (viewer) {
      viewer->CancelMinecartGesture();
      viewer->object_interaction().HandleMouseRelease();
    }
  });
  for (auto* viewer :
       {workbench_viewer_.get(), workbench_compare_viewer_.get()}) {
    if (viewer) {
      viewer->CancelMinecartGesture();
      viewer->object_interaction().HandleMouseRelease();
    }
  }
  if (pending_undo_.room_id >= 0) {
    FinalizeUndoAction(pending_undo_.room_id);
  }
  if (pending_collision_undo_.room_id >= 0) {
    FinalizeCollisionUndoAction(pending_collision_undo_.room_id);
  }
  if (pending_water_fill_undo_.room_id >= 0) {
    FinalizeWaterFillUndoAction(pending_water_fill_undo_.room_id);
  }
  FinalizePendingEntityUndoActions();
  FinalizeSelectionUndoAction();
}

absl::Status DungeonEditorV2::Undo() {
  // While annotating, Undo belongs to the annotation history. The room's own
  // edit history is not read or changed.
  if (auto* viewer = GetViewerForRoom(current_room_id_);
      viewer != nullptr && viewer->annotation_tool().active()) {
    AnnotationCanvasTool& tool = viewer->annotation_tool();
    const bool had_change = tool.CanUndo();
    const absl::Status status = tool.Undo();
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          had_change ? (status.ok() ? tr("Undid annotation change")
                                    : std::string(status.message()))
                     : tr("No annotation change to undo. Leave Annotate to "
                          "undo room edits."),
          status.ok() || !had_change ? ToastType::kInfo : ToastType::kError,
          2.5f);
    }
    return had_change ? status : absl::OkStatus();
  }
  FinalizePendingUndoActions();
  const std::string description = undo_manager_.GetUndoDescription();
  undo_restore_triggered_ping_ = false;
  auto status = undo_manager_.Undo();
  if (status.ok()) {
    if (!undo_restore_triggered_ping_) {
      if (auto* viewer = GetViewerForRoom(current_room_id_)) {
        viewer->TriggerChangePing();
      }
    }
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          description.empty() ? "Undid last dungeon edit"
                              : absl::StrFormat("Undid: %s", description),
          ToastType::kInfo, 2.0f);
    }
  }
  undo_restore_triggered_ping_ = false;
  return status;
}

absl::Status DungeonEditorV2::Redo() {
  if (auto* viewer = GetViewerForRoom(current_room_id_);
      viewer != nullptr && viewer->annotation_tool().active()) {
    AnnotationCanvasTool& tool = viewer->annotation_tool();
    const bool had_change = tool.CanRedo();
    const absl::Status status = tool.Redo();
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          had_change ? (status.ok() ? tr("Redid annotation change")
                                    : std::string(status.message()))
                     : tr("No annotation change to redo. Leave Annotate to "
                          "redo room edits."),
          status.ok() || !had_change ? ToastType::kInfo : ToastType::kError,
          2.5f);
    }
    return had_change ? status : absl::OkStatus();
  }
  FinalizePendingUndoActions();
  const std::string description = undo_manager_.GetRedoDescription();
  undo_restore_triggered_ping_ = false;
  auto status = undo_manager_.Redo();
  if (status.ok()) {
    if (!undo_restore_triggered_ping_) {
      if (auto* viewer = GetViewerForRoom(current_room_id_)) {
        viewer->TriggerChangePing();
      }
    }
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          description.empty() ? "Redid last dungeon edit"
                              : absl::StrFormat("Redid: %s", description),
          ToastType::kInfo, 2.0f);
    }
  }
  undo_restore_triggered_ping_ = false;
  return status;
}

absl::Status DungeonEditorV2::Cut() {
  if (auto* viewer = GetViewerForRoom(current_room_id_)) {
    RETURN_IF_ERROR(viewer->object_interaction().HandleCopySelected());
    return viewer->object_interaction().HandleDeleteSelected();
  }
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::Copy() {
  if (auto* viewer = GetViewerForRoom(current_room_id_)) {
    return viewer->object_interaction().HandleCopySelected();
  }
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::Paste() {
  if (auto* viewer = GetViewerForRoom(current_room_id_)) {
    return viewer->object_interaction().HandlePasteObjects();
  }
  return absl::OkStatus();
}

namespace {

bool IsEntityMutation(MutationDomain domain) {
  return domain == MutationDomain::kDoors ||
         domain == MutationDomain::kSprites || domain == MutationDomain::kItems;
}

size_t EntityDomainIndex(MutationDomain domain) {
  return static_cast<size_t>(domain) -
         static_cast<size_t>(MutationDomain::kDoors);
}

bool SameEntityData(const DungeonEntitySnapshot& a,
                    const DungeonEntitySnapshot& b) {
  return a.sprites == b.sprites && a.doors.size() == b.doors.size() &&
         std::equal(a.doors.begin(), a.doors.end(), b.doors.begin(),
                    [](const auto& x, const auto& y) {
                      return x.position == y.position && x.type == y.type &&
                             x.direction == y.direction && x.byte1 == y.byte1 &&
                             x.byte2 == y.byte2;
                    }) &&
         a.items.size() == b.items.size() &&
         std::equal(a.items.begin(), a.items.end(), b.items.begin(),
                    [](const auto& x, const auto& y) {
                      return x.position == y.position && x.item == y.item;
                    });
}

std::vector<SelectedEntity> ValidEntitySelection(
    const zelda3::Room& room, const std::vector<SelectedEntity>& selected) {
  std::vector<SelectedEntity> valid;
  for (const auto entity : selected) {
    if ((entity.type == EntityType::Door &&
         entity.index < room.GetDoors().size()) ||
        (entity.type == EntityType::Sprite &&
         entity.index < room.GetSprites().size()) ||
        (entity.type == EntityType::Item &&
         entity.index < room.GetPotItems().size())) {
      valid.push_back(entity);
    }
  }
  return valid;
}

}  // namespace

void DungeonEditorV2::ConfigureViewerUndoHooks(DungeonCanvasViewer* viewer) {
  viewer->object_interaction().SetSharedSelectionClipboard(
      &selection_clipboard_);
  viewer->SetRoomTransferCallbacks(
      [this](int id) { return ExportRoomDocument(id); },
      [this](int target, int source, const std::string& json,
             const DungeonRoomTransferOptions& options) {
        return PreviewRoomTransfer(target, source, json, options);
      },
      [this](const DungeonRoomTransferPlan& plan) {
        return ApplyRoomTransfer(plan);
      });
  viewer->SetDoorConnectionNavigationCallback(
      [this](int room_id, size_t index) {
        const auto* room = rooms_.GetIfLoaded(room_id);
        if (!room || room->rom() != rom_ || index >= room->GetDoors().size()) {
          return;
        }
        const auto door = room->GetDoors()[index];
        OnRoomSelected(room_id, true);
        if (auto* target = GetViewerForRoom(room_id)) {
          // Workbench navigation draws the new room on the following frame. Bind
          // its editing context now so the exact return selection survives that draw.
          target->object_interaction().SetCurrentRoom(&rooms_, room_id);
          target->object_interaction().ClearSelection();
          target->object_interaction().SelectEntity(EntityType::Door, index);
          const auto [x, y, width, height] = door.GetEditorBounds();
          target->ScrollToTile((x + width / 2) / 8, (y + height / 2) / 8);
          target->TriggerCanvasPingRect(x, y, width, height);
        }
      });
  viewer->SetDoorConnectionCallbacks(
      [this](const DungeonConnectionRequest& request) {
        return PreviewDoorConnection(request);
      },
      [this](const DungeonConnectionPlan& plan) {
        return ApplyDoorConnection(plan);
      });
  viewer->object_interaction().SetSelectionEditCallbacks(
      [this, viewer](const DungeonSelectionEditPlan& plan, bool continuous) {
        // Each drag increment was planned against the last preview. Only the
        // original spawn determines an untagged prison guard's saved job.
        const auto& pending = pending_selection_undo_.plan;
        if (continuous && plan.room_id == 0x64 && pending &&
            pending->room_id == plan.room_id &&
            plan.kind == DungeonSelectionEditKind::kMove &&
            (plan.domains & kSelectionSprites) &&
            viewer->object_interaction()
                .entity_coordinator()
                .sprite_handler()
                .guard_editing()) {
          const auto& start = pending->before.sprites;
          if (pending->after.sprites != plan.before.sprites ||
              start.size() != plan.after.sprites.size()) {
            return absl::FailedPreconditionError(
                "The guard roster changed. Release and start a new drag.");
          }
          std::optional<DungeonSelectionEditPlan> corrected;
          for (const auto& e : plan.after.selected_entities) {
            if (e.type != EntityType::Sprite || e.index >= start.size())
              continue;
            const auto& from = start[e.index];
            const auto& to = plan.after.sprites[e.index];
            const int subtype =
                castle_guard::MovedSubtype(plan.room_id, from.id, from.subtype,
                                           from.x, from.y, to.x, to.y);
            if (to.subtype == subtype)
              continue;
            if (!corrected)
              corrected = plan;
            corrected->after.sprites[e.index].subtype = subtype;
          }
          if (corrected)
            return CommitSelectionEdit(*corrected, true);
        }
        return CommitSelectionEdit(plan, continuous);
      },
      [this]() { FinalizeSelectionUndoAction(); },
      [this](const absl::Status& status) {
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(
              absl::StrFormat("Edit not applied: %s", status.message()),
              ToastType::kWarning, 4.0f);
        }
      });
  viewer->SetMetadataEditCallback(
      [this](int room_id, const RoomMetadataEdit& edit) {
        return EditRoomMetadata(room_id, edit);
      });
  viewer->SetMetadataBatchEditCallback(
      [this](const std::vector<RoomMetadataRequest>& requests) {
        return EditRoomMetadataBatch(requests);
      });
  viewer->SetChestEditCallback(
      [this](int room_id, size_t index, uint8_t item_id, bool big_chest) {
        return EditChest(room_id, index, item_id, big_chest);
      });
  viewer->SetChestDeleteCallback([this](int room_id, size_t index) {
    return DeleteChest(room_id, index);
  });
  viewer->object_interaction()
      .entity_coordinator()
      .tile_handler()
      .SetObjectMutationPreflight(
          [this](int room_id, const std::vector<zelda3::RoomObject>& objects,
                 const std::vector<chest_data>& chests) {
            return PreflightObjectMutation(room_id, objects, chests);
          });
  viewer->object_interaction()
      .entity_coordinator()
      .tile_handler()
      .SetBeforeObjectCommandCallback(
          [this]() { FinalizePendingUndoActions(); });
  viewer->object_interaction()
      .entity_coordinator()
      .tile_handler()
      .SetMutationErrorCallback([this](const absl::Status& status) {
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(
              absl::StrFormat("Edit not applied: %s", status.message()),
              ToastType::kWarning, 4.0f);
        }
      });
  viewer->object_interaction().SetBulkEditReportCallback(
      [this](const std::string& message, bool changed) {
        if (dependencies_.toast_manager) {
          dependencies_.toast_manager->Show(
              message, changed ? ToastType::kSuccess : ToastType::kInfo, 3.0f);
        }
      });
  auto& door_handler =
      viewer->object_interaction().entity_coordinator().door_handler();
  door_handler.SetDoorMutationPreflight(
      [this](int id, const std::vector<zelda3::Room::Door>& doors) {
        return PreflightDoorMutation(id, doors);
      });
  door_handler.SetMutationErrorCallback([this](const absl::Status& status) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          absl::StrFormat("Edit not applied: %s", status.message()),
          ToastType::kWarning, 4.0f);
    }
  });
  auto& sprite_handler =
      viewer->object_interaction().entity_coordinator().sprite_handler();
  sprite_handler.SetSpriteMutationPreflight(
      [this](int id, const std::vector<zelda3::Sprite>& sprites) {
        return PreflightSpriteMutation(id, sprites);
      });
  sprite_handler.SetMutationErrorCallback([this](const absl::Status& status) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          absl::StrFormat("Edit not applied: %s", status.message()),
          ToastType::kWarning, 4.0f);
    }
  });
  auto& item_handler =
      viewer->object_interaction().entity_coordinator().item_handler();
  item_handler.SetItemPlacementPreflight(
      [this](int id, const std::vector<zelda3::PotItem>& items) {
        return PreflightPotItemPlacement(id, items);
      });
  item_handler.SetMutationErrorCallback([this](const absl::Status& status) {
    if (dependencies_.toast_manager) {
      dependencies_.toast_manager->Show(
          absl::StrFormat("Edit not applied: %s", status.message()),
          ToastType::kWarning, 4.0f);
    }
  });
  viewer->object_interaction().SetCollisionBatchImportCallback(
      [this](const std::vector<zelda3::CustomCollisionRoomEntry>& entries) {
        return ApplyCustomCollisionImportBatch(entries);
      });
  // The interaction context is the mutation source of truth. A retained viewer
  // can change rooms, so do not capture the room ID from its creation time.
  viewer->object_interaction().SetMutationCallback([this, viewer]() {
    FinalizeSelectionUndoAction();
    const auto* ctx = viewer->object_interaction()
                          .entity_coordinator()
                          .tile_handler()
                          .context();
    const int rid = ctx ? ctx->current_room_id : -1;
    if (!IsValidRoomId(rid)) {
      return;
    }
    const auto domain = ctx->last_mutation_domain;
    if (domain == MutationDomain::kTileObjects) {
      BeginUndoSnapshot(rid);
    } else if (IsEntityMutation(domain)) {
      BeginEntityUndoSnapshot(rid, domain);
    } else if (domain == MutationDomain::kCustomCollision) {
      BeginCollisionUndoSnapshot(rid);
    } else if (domain == MutationDomain::kWaterFill) {
      BeginWaterFillUndoSnapshot(rid);
    }
  });
  viewer->object_interaction().SetCacheInvalidationCallback([this, viewer]() {
    const auto* ctx = viewer->object_interaction()
                          .entity_coordinator()
                          .tile_handler()
                          .context();
    const int rid = ctx ? ctx->current_room_id : -1;
    if (!IsValidRoomId(rid)) {
      return;
    }
    auto& interaction = viewer->object_interaction();
    const auto domain = ctx->last_invalidation_domain;
    const auto mode = interaction.mode_manager().GetMode();
    if (domain == MutationDomain::kTileObjects) {
      rooms_[rid].MarkObjectsDirty();
      rooms_[rid].RenderRoomGraphics();
      if (mode != InteractionMode::DraggingObjects) {
        FinalizeUndoAction(rid);
      }
    } else if (IsEntityMutation(domain)) {
      // Entity drags publish their invalidation only at release. Property,
      // placement and keyboard edits each publish a single completion.
      // Doors, pot indicators and sprite key drops all contribute pixels to
      // the object buffers. Save dirtiness alone does not refresh those pixels.
      auto& room = rooms_[rid];
      const auto& pending = pending_entity_undo_[EntityDomainIndex(domain)];
      if (domain != MutationDomain::kSprites || pending.room_id != rid ||
          SpriteKeyPixelsChanged(pending.before.sprites, room.GetSprites())) {
        room.MarkObjectsDirty();
        if (room.rom() == rom_ && rom_ && rom_->is_loaded()) {
          room.RenderRoomGraphics();
        }
      }
      FinalizeEntityUndoAction(rid, domain);
    } else if (domain == MutationDomain::kCustomCollision) {
      if (!(mode == InteractionMode::PaintCollision &&
            interaction.mode_manager().GetModeState().is_painting)) {
        FinalizeCollisionUndoAction(rid);
      }
    } else if (domain == MutationDomain::kWaterFill) {
      if (!(mode == InteractionMode::PaintWaterFill &&
            interaction.mode_manager().GetModeState().is_painting)) {
        FinalizeWaterFillUndoAction(rid);
      }
    }
  });
}

DungeonEntitySnapshot DungeonEditorV2::CaptureRoomEntities(
    int room_id, MutationDomain domain) {
  DungeonEntitySnapshot state;
  const auto& room = rooms_[room_id];
  if (domain == MutationDomain::kDoors) {
    state.doors = room.GetDoors();
  } else if (domain == MutationDomain::kSprites) {
    for (const auto& sprite : room.GetSprites()) {
      state.sprites.push_back({sprite.id(), sprite.x(), sprite.y(),
                               sprite.subtype(), sprite.layer(),
                               sprite.key_drop(), sprite.deleted()});
    }
  } else if (domain == MutationDomain::kItems) {
    state.items = room.GetPotItems();
  }
  if (auto* viewer = GetViewerForRoom(room_id);
      viewer &&
      (!IsWorkbenchWorkflowEnabled() || viewer->object_interaction()
                                                .entity_coordinator()
                                                .tile_handler()
                                                .context()
                                                ->current_room_id == room_id)) {
    auto& interaction = viewer->object_interaction();
    state.entities = interaction.entity_coordinator().GetSelectedEntities();
    if (state.entities.empty() && interaction.HasEntitySelection()) {
      state.entities.push_back(interaction.GetSelectedEntity());
    }
    state.entities = ValidEntitySelection(room, state.entities);
    state.objects = interaction.GetSelectedObjectIndices();
  }
  return state;
}

void DungeonEditorV2::BeginEntityUndoSnapshot(int room_id,
                                              MutationDomain domain) {
  if (!IsValidRoomId(room_id) || !IsEntityMutation(domain)) {
    return;
  }
  auto& pending = pending_entity_undo_[EntityDomainIndex(domain)];
  if (pending.room_id >= 0) {
    FinalizeEntityUndoAction(pending.room_id, domain);
  }
  pending.room_id = room_id;
  pending.before = CaptureRoomEntities(room_id, domain);
}

void DungeonEditorV2::FinalizeEntityUndoAction(int room_id,
                                               MutationDomain domain) {
  if (!IsValidRoomId(room_id) || !IsEntityMutation(domain)) {
    return;
  }
  auto& pending = pending_entity_undo_[EntityDomainIndex(domain)];
  if (pending.room_id != room_id) {
    return;
  }
  auto after = CaptureRoomEntities(room_id, domain);
  if (SameEntityData(pending.before, after)) {
    pending = {};
    return;
  }
  // Deletion shifts vector indices. Do not let an old selected index silently
  // pick the next entity; undo restores the original selection explicitly.
  const bool removed = after.doors.size() < pending.before.doors.size() ||
                       after.sprites.size() < pending.before.sprites.size() ||
                       after.items.size() < pending.before.items.size();
  if (removed) {
    const auto type = domain == MutationDomain::kDoors     ? EntityType::Door
                      : domain == MutationDomain::kSprites ? EntityType::Sprite
                                                           : EntityType::Item;
    std::erase_if(after.entities,
                  [type](const auto& entity) { return entity.type == type; });
    if (auto* viewer = GetViewerForRoom(room_id);
        viewer && viewer->object_interaction()
                          .entity_coordinator()
                          .tile_handler()
                          .context()
                          ->current_room_id == room_id) {
      viewer->object_interaction().entity_coordinator().SetSelectedEntities(
          after.entities);
    }
  }
  if (auto* viewer = GetViewerForRoom(room_id);
      viewer && viewer->object_interaction()
                        .entity_coordinator()
                        .tile_handler()
                        .context()
                        ->current_room_id == room_id) {
    if (domain == MutationDomain::kDoors) {
      viewer->TriggerDoorChangePing(pending.before.doors, after.doors);
    } else if (domain == MutationDomain::kSprites) {
      auto materialize_sprites =
          [](const std::vector<DungeonSpriteSnapshot>& snapshots) {
            std::vector<zelda3::Sprite> sprites;
            sprites.reserve(snapshots.size());
            for (const auto& sprite : snapshots) {
              sprites.emplace_back(sprite.id, sprite.x, sprite.y,
                                   sprite.subtype, sprite.layer);
              sprites.back().set_key_drop(sprite.key_drop);
              sprites.back().set_deleted(sprite.deleted);
            }
            return sprites;
          };
      viewer->TriggerSpriteChangePing(
          materialize_sprites(pending.before.sprites),
          materialize_sprites(after.sprites));
    } else if (domain == MutationDomain::kItems) {
      viewer->TriggerItemChangePing(pending.before.items, after.items);
    }
  }
  undo_manager_.Push(std::make_unique<DungeonEntitiesAction>(
      room_id, domain, std::move(pending.before), std::move(after),
      [this](int rid, MutationDomain restored_domain,
             const DungeonEntitySnapshot& snapshot) {
        return RestoreRoomEntities(rid, restored_domain, snapshot);
      }));
  pending = {};
}

void DungeonEditorV2::FinalizePendingEntityUndoActions() {
  for (const auto domain : {MutationDomain::kDoors, MutationDomain::kSprites,
                            MutationDomain::kItems}) {
    const auto& pending = pending_entity_undo_[EntityDomainIndex(domain)];
    if (pending.room_id >= 0) {
      FinalizeEntityUndoAction(pending.room_id, domain);
    }
  }
}

absl::Status DungeonEditorV2::RestoreRoomEntities(
    int room_id, MutationDomain domain, const DungeonEntitySnapshot& snapshot) {
  if (!IsValidRoomId(room_id) || !IsEntityMutation(domain)) {
    return absl::InvalidArgumentError("Invalid dungeon entity undo target");
  }
  auto* room = rooms_.GetIfMaterialized(room_id);
  if (!room) {
    return absl::FailedPreconditionError(
        "Dungeon entity undo room is not loaded");
  }
  std::vector<zelda3::Room::Door> previous_doors;
  std::vector<zelda3::Sprite> previous_sprites;
  std::vector<zelda3::PotItem> previous_items;
  if (domain == MutationDomain::kDoors) {
    previous_doors = room->GetDoors();
    room->GetDoors() = snapshot.doors;
    room->MarkObjectStreamDirty();
  } else if (domain == MutationDomain::kSprites) {
    previous_sprites = room->GetSprites();
    std::vector<zelda3::Sprite> restored;
    restored.reserve(snapshot.sprites.size());
    for (const auto& sprite : snapshot.sprites) {
      restored.emplace_back(sprite.id, sprite.x, sprite.y, sprite.subtype,
                            sprite.layer);
      restored.back().set_key_drop(sprite.key_drop);
      restored.back().set_deleted(sprite.deleted);
    }
    room->GetSprites() = std::move(restored);
    room->MarkSpritesDirty();
  } else {
    previous_items = room->GetPotItems();
    room->GetPotItems() = snapshot.items;
    room->MarkPotItemsDirty();
  }
  if (domain != MutationDomain::kSprites ||
      SpriteKeyPixelsChanged(snapshot.sprites, previous_sprites)) {
    room->MarkObjectsDirty();
    if (room->rom() == rom_ && rom_ && rom_->is_loaded()) {
      room->RenderRoomGraphics();
    }
  }
  // An offscreen restore must not flash the currently displayed room.
  undo_restore_triggered_ping_ = true;
  if (auto* viewer = GetViewerForRoom(room_id)) {
    if (viewer->object_interaction()
            .entity_coordinator()
            .tile_handler()
            .context()
            ->current_room_id == room_id) {
      auto& interaction = viewer->object_interaction();
      interaction.CancelPlacement();
      std::vector<size_t> objects;
      for (size_t index : snapshot.objects) {
        if (index < room->GetTileObjects().size()) {
          objects.push_back(index);
        }
      }
      interaction.SetSelectedObjects(objects);
      interaction.entity_coordinator().SetSelectedEntities(
          ValidEntitySelection(*room, snapshot.entities));
      if (domain == MutationDomain::kDoors) {
        viewer->TriggerDoorChangePing(previous_doors, room->GetDoors());
      } else if (domain == MutationDomain::kSprites) {
        viewer->TriggerSpriteChangePing(previous_sprites, room->GetSprites());
      } else {
        viewer->TriggerItemChangePing(previous_items, room->GetPotItems());
      }
      undo_restore_triggered_ping_ = true;
    }
  }
  return absl::OkStatus();
}

void DungeonEditorV2::BeginUndoSnapshot(int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size()))
    return;

  // Detect leaked undo snapshots (double-Begin without Finalize).
  if (has_pending_undo_) {
    LOG_ERROR("DungeonEditor",
              "BeginUndoSnapshot called twice without FinalizeUndoAction. "
              "Previous snapshot for room %d is being leaked. Finalizing now.",
              pending_undo_.room_id);
    // Auto-finalize the leaked snapshot to prevent silent state loss.
    if (pending_undo_.room_id >= 0) {
      FinalizeUndoAction(pending_undo_.room_id);
    }
  }

  pending_undo_.room_id = room_id;
  pending_undo_.before_objects = rooms_[room_id].GetTileObjects();
  pending_undo_.before_chests = rooms_[room_id].GetChests();
  pending_undo_.dirty_before = rooms_[room_id].CaptureSaveDirtySnapshot();
  pending_undo_.before_selection.clear();
  if (auto* viewer = GetViewerForRoom(room_id);
      viewer &&
      (!IsWorkbenchWorkflowEnabled() || viewer->current_room_id() == room_id)) {
    pending_undo_.before_selection =
        viewer->object_interaction().GetSelectedObjectIndices();
  }
  has_pending_undo_ = true;
}

void DungeonEditorV2::FinalizeUndoAction(int room_id) {
  if (pending_undo_.room_id < 0 || pending_undo_.room_id != room_id)
    return;
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size()))
    return;

  auto after_objects = rooms_[room_id].GetTileObjects();
  std::vector<size_t> after_selection;
  if (auto* viewer = GetViewerForRoom(room_id);
      viewer &&
      (!IsWorkbenchWorkflowEnabled() || viewer->current_room_id() == room_id)) {
    after_selection = viewer->object_interaction().GetSelectedObjectIndices();
  }

  auto action = std::make_unique<DungeonObjectsAction>(
      room_id, pending_undo_.before_objects, pending_undo_.before_selection,
      after_objects, std::move(after_selection), pending_undo_.before_chests,
      rooms_[room_id].GetChests(),
      [this](int rid, const std::vector<zelda3::RoomObject>& objects,
             const std::vector<size_t>& selected_indices,
             const std::vector<chest_data>& chests) {
        return RestoreRoomObjects(rid, objects, selected_indices, chests);
      });
  auto paired = PairMinecartObjectCollision(
      room_id, pending_undo_.before_objects, after_objects, std::move(action));
  if (paired.ok()) {
    undo_manager_.Push(std::move(*paired));
    if (auto* viewer = GetViewerForRoom(room_id);
        viewer && (!IsWorkbenchWorkflowEnabled() ||
                   viewer->current_room_id() == room_id)) {
      viewer->TriggerObjectChangePing(pending_undo_.before_objects,
                                      after_objects);
    }
  } else {
    // The normal handlers preflight before mutation. Retain atomic rollback
    // for callers that finish an edit after its collision context changed.
    const auto restored = RestoreRoomObjects(
        room_id, pending_undo_.before_objects, pending_undo_.before_selection,
        pending_undo_.before_chests);
    if (restored.ok()) {
      rooms_[room_id].RestoreSaveDirtySnapshot(pending_undo_.dirty_before);
    }
    if (object_selector_panel_) {
      object_selector_panel_->SetPlacementError(
          std::string(paired.status().message()));
    }
    LOG_WARN("DungeonEditorV2", "Track collision edit refused: %s",
             paired.status().message());
  }
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->InvalidateRoomAudit();
  }

  pending_undo_.room_id = -1;
  pending_undo_.before_objects.clear();
  pending_undo_.before_chests.clear();
  pending_undo_.before_selection.clear();
  has_pending_undo_ = false;
}

absl::Status DungeonEditorV2::RestoreRoomObjects(
    int room_id, const std::vector<zelda3::RoomObject>& objects,
    const std::vector<size_t>& selected_indices,
    const std::vector<chest_data>& chests) {
  auto* loaded_room = rooms_.GetIfLoaded(room_id);
  if (!loaded_room || loaded_room->rom() != rom_) {
    return absl::FailedPreconditionError("Room objects are not loaded");
  }
  auto& room = *loaded_room;
  if (room.GetChests().size() != chests.size() ||
      !std::equal(
          chests.begin(), chests.end(), room.GetChests().begin(),
          [](auto a, auto b) { return a.id == b.id && a.size == b.size; })) {
    room.GetChests() = chests;
    room.MarkChestsDirty();
  }
  const auto previous_objects = room.GetTileObjects();
  room.SetTileObjects(objects);
  room.RenderRoomGraphics();
  if (auto* viewer = GetViewerForRoom(room_id);
      viewer &&
      (!IsWorkbenchWorkflowEnabled() || viewer->current_room_id() == room_id)) {
    std::vector<size_t> valid_selection;
    for (size_t index : selected_indices) {
      if (index < objects.size()) {
        valid_selection.push_back(index);
      }
    }
    viewer->object_interaction().SetSelectedObjects(valid_selection);
    viewer->TriggerObjectChangePing(previous_objects, objects);
    undo_restore_triggered_ping_ = true;
  }
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->InvalidateRoomAudit();
  }
  undo_restore_triggered_ping_ = true;
  return absl::OkStatus();
}

void DungeonEditorV2::InvalidateConnectedRoomGraphs() {
  // A transport can target any open graph. Clear existing viewers only;
  // refreshing derived connections must not create viewers or navigate.
  room_viewers_.ForEach([](int, std::unique_ptr<DungeonCanvasViewer>& viewer) {
    if (viewer) {
      viewer->InvalidateConnectedRoomGraph();
    }
  });
  for (auto* viewer :
       {workbench_viewer_.get(), workbench_compare_viewer_.get()}) {
    if (viewer) {
      viewer->InvalidateConnectedRoomGraph();
    }
  }
}

void DungeonEditorV2::BeginCollisionUndoSnapshot(int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size()))
    return;

  if (pending_collision_undo_.room_id >= 0) {
    FinalizeCollisionUndoAction(pending_collision_undo_.room_id);
  }

  pending_collision_undo_.room_id = room_id;
  pending_collision_undo_.before = rooms_[room_id].custom_collision();
}

void DungeonEditorV2::FinalizeCollisionUndoAction(int room_id) {
  if (pending_collision_undo_.room_id < 0 ||
      pending_collision_undo_.room_id != room_id) {
    return;
  }
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size()))
    return;

  auto after = rooms_[room_id].custom_collision();
  if (pending_collision_undo_.before == after) {
    pending_collision_undo_.room_id = -1;
    pending_collision_undo_.before = {};
    return;
  }

  if (auto* viewer = GetViewerForRoom(room_id);
      viewer &&
      (!IsWorkbenchWorkflowEnabled() || viewer->current_room_id() == room_id)) {
    viewer->TriggerCollisionChangePing(pending_collision_undo_.before, after);
  }
  auto action = std::make_unique<DungeonCustomCollisionAction>(
      room_id, std::move(pending_collision_undo_.before), std::move(after),
      [this](int rid, const zelda3::CustomCollisionMap& map) {
        RestoreRoomCustomCollision(rid, map);
      });
  undo_manager_.Push(std::move(action));
  InvalidateConnectedRoomGraphs();
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->InvalidateRoomAudit();
  }

  pending_collision_undo_.room_id = -1;
  pending_collision_undo_.before = {};
}

void DungeonEditorV2::RestoreRoomCustomCollision(
    int room_id, const zelda3::CustomCollisionMap& map) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size()))
    return;

  auto& room = rooms_[room_id];
  const auto previous_map = room.custom_collision();
  room.custom_collision() = map;
  room.MarkCustomCollisionDirty();
  if (auto* viewer = GetViewerForRoom(room_id);
      viewer &&
      (!IsWorkbenchWorkflowEnabled() || viewer->current_room_id() == room_id)) {
    viewer->TriggerCollisionChangePing(previous_map, map);
    undo_restore_triggered_ping_ = true;
  }
  InvalidateConnectedRoomGraphs();
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->InvalidateRoomAudit();
  }
}

namespace {

bool HasAnyCustomCollision(const zelda3::CustomCollisionMap& map) {
  return map.has_data || map.HasOverrides();
}

bool CollisionMapsEqual(const zelda3::CustomCollisionMap& lhs,
                        const zelda3::CustomCollisionMap& rhs) {
  return lhs == rhs;
}

struct CollisionRollbackEntry {
  zelda3::Room* room = nullptr;
  zelda3::CustomCollisionMap map;
  bool dirty = false;
};

class CollisionBatchRollback {
 public:
  explicit CollisionBatchRollback(std::vector<CollisionRollbackEntry> entries)
      : entries_(std::move(entries)) {}

  ~CollisionBatchRollback() {
    if (committed_) {
      return;
    }
    for (const auto& entry : entries_) {
      entry.room->custom_collision() = entry.map;
      if (entry.dirty) {
        entry.room->MarkCustomCollisionDirty();
      } else {
        entry.room->ClearCustomCollisionDirty();
      }
    }
  }

  void Commit() { committed_ = true; }

 private:
  std::vector<CollisionRollbackEntry> entries_;
  bool committed_ = false;
};

}  // namespace

absl::Status DungeonEditorV2::ApplyMinecartCollisionStamp(
    int room_id, const zelda3::CustomCollisionMap& expected,
    const MinecartCollisionStamp& stamp) {
  // Ending a gesture can generate rail collision and can retire the canvas
  // tool's original-map storage. Copy both inputs before that boundary.
  const auto expected_snapshot = expected;
  const auto stamp_snapshot = stamp;
  FinalizePendingUndoActions();
  auto* room = rooms_.GetIfMaterialized(room_id);
  if (!room || !rom_ ||
      !zelda3::HasCustomCollisionWriteSupport(rom_->vector().size())) {
    return absl::FailedPreconditionError(
        "Load a room with expanded collision support");
  }
  if (!CollisionMapsEqual(room->custom_collision(), expected_snapshot)) {
    return absl::FailedPreconditionError(
        "Collision changed; preview the stamp again");
  }
  if (stamp_snapshot.source &&
      (stamp_snapshot.size == 1 || stamp_snapshot.size == 2)) {
    const int x = stamp_snapshot.source->x;
    const int y = stamp_snapshot.source->y;
    if (x >= 0 && y >= 0 && x <= 64 - stamp_snapshot.size &&
        y <= 64 - stamp_snapshot.size) {
      for (const auto& sprite : room->GetSprites()) {
        if (sprite.deleted() || sprite.layer() != 0 || sprite.x() < 0 ||
            sprite.y() < 0 || sprite.x() > 31 || sprite.y() > 31)
          continue;
        const int actor_x = sprite.x() * 2;
        const int actor_y = sprite.y() * 2;
        if (actor_x < x || actor_y < y || actor_x >= x + stamp_snapshot.size ||
            actor_y >= y + stamp_snapshot.size)
          continue;
        const size_t offset = actor_y * 64 + actor_x;
        if (!expected_snapshot.HasOverride(offset))
          continue;
        const auto value = expected_snapshot.tiles[offset];
        if (sprite.id() == 0xA3 && value >= 0xB7 && value <= 0xBA)
          return absl::FailedPreconditionError(
              "Move this cart and its stop with the Cart Starts marker");
        if (sprite.id() == 0xB0 && value >= 0xD0 && value <= 0xD3)
          return absl::FailedPreconditionError(
              "Move this switch track with Tracks > Nodes");
      }
    }
  }
  ASSIGN_OR_RETURN(auto after, PreviewMinecartCollisionStamp(expected_snapshot,
                                                             stamp_snapshot));
  if (CollisionMapsEqual(expected_snapshot, after))
    return absl::OkStatus();
  // Finalizing another tool may invalidate overlays, so keep value snapshots.
  const auto before = expected_snapshot;
  auto action = std::make_unique<DungeonCustomCollisionAction>(
      room_id, before, after,
      [this](int rid, const zelda3::CustomCollisionMap& map) {
        RestoreRoomCustomCollision(rid, map);
      });
  CollisionBatchRollback rollback(
      {{room, before, room->custom_collision_dirty()}});
  room->custom_collision() = after;
  room->MarkCustomCollisionDirty();
  try {
    undo_manager_.Push(std::move(action));
  } catch (const std::exception& error) {
    return absl::InternalError(
        absl::StrFormat("Could not record rail undo: %s", error.what()));
  }
  rollback.Commit();
  InvalidateConnectedRoomGraphs();
  if (minecart_track_editor_panel_)
    minecart_track_editor_panel_->InvalidateRoomAudit();
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::ApplyMinecartCollisionBatch(
    const std::vector<zelda3::TrackCollisionResult>& preview,
    const zelda3::GeneratorOptions& options) {
  if (preview.empty()) {
    return absl::InvalidArgumentError("Minecart collision preview is empty");
  }

  std::unordered_set<int> seen_room_ids;
  std::vector<DungeonCustomCollisionSnapshot> before;
  std::vector<DungeonCustomCollisionSnapshot> after;
  std::vector<CollisionRollbackEntry> rollback_entries;
  before.reserve(preview.size());
  after.reserve(preview.size());
  rollback_entries.reserve(preview.size());

  // Validate the complete batch before changing rooms or undo history.
  for (const auto& expected : preview) {
    const int room_id = expected.room_id;
    if (!IsValidRoomId(room_id)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Minecart collision room 0x%03X is out of range", room_id));
    }
    if (!seen_room_ids.insert(room_id).second) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Minecart collision preview contains duplicate room 0x%03X",
          room_id));
    }

    zelda3::Room* room = rooms_.GetIfMaterialized(room_id);
    if (room == nullptr) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Minecart collision room 0x%03X is not loaded", room_id));
    }
    if (HasAnyCustomCollision(room->custom_collision())) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x%03X already has custom collision; generation will not "
          "replace it",
          room_id));
    }

    ASSIGN_OR_RETURN(auto current,
                     zelda3::GenerateTrackCollision(room, options));
    current.room_id = room_id;
    if (!current.collision_map.has_data || current.tiles_generated <= 0) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Room 0x%03X no longer contains supported minecart track pieces",
          room_id));
    }
    if (!CollisionMapsEqual(current.collision_map, expected.collision_map) ||
        current.tiles_generated != expected.tiles_generated ||
        current.stop_count != expected.stop_count ||
        current.corner_count != expected.corner_count ||
        current.switch_count != expected.switch_count) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Minecart collision preview for room 0x%03X is stale; preview "
          "again before applying",
          room_id));
    }

    before.push_back({room_id, room->custom_collision()});
    after.push_back({room_id, current.collision_map});
    rollback_entries.push_back(
        {room, room->custom_collision(), room->custom_collision_dirty()});
  }

  if (pending_selection_undo_.plan || pending_undo_.room_id >= 0 ||
      pending_collision_undo_.room_id >= 0 ||
      pending_water_fill_undo_.room_id >= 0 ||
      std::any_of(pending_entity_undo_.begin(), pending_entity_undo_.end(),
                  [](const auto& pending) { return pending.room_id >= 0; })) {
    return absl::FailedPreconditionError(
        "Finish the current dungeon edit before applying minecart collision");
  }

  auto action = std::make_unique<DungeonCustomCollisionBatchAction>(
      before, after,
      [this](const std::vector<DungeonCustomCollisionSnapshot>& snapshots) {
        return RestoreRoomCustomCollisionBatch(snapshots);
      });

  CollisionBatchRollback rollback(std::move(rollback_entries));
  for (const auto& snapshot : after) {
    auto* room = rooms_.GetIfMaterialized(snapshot.room_id);
    room->custom_collision() = snapshot.map;
    room->MarkCustomCollisionDirty();
  }
  try {
    undo_manager_.Push(std::move(action));
  } catch (const std::exception& error) {
    return absl::InternalError(absl::StrFormat(
        "Could not record minecart collision undo: %s", error.what()));
  }
  rollback.Commit();
  InvalidateConnectedRoomGraphs();
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->InvalidateRoomAudit();
  }

  for (size_t i = 0; i < after.size(); ++i) {
    if (auto* viewer = GetViewerForRoom(after[i].room_id)) {
      if (i < before.size() && before[i].room_id == after[i].room_id) {
        viewer->TriggerCollisionChangePing(before[i].map, after[i].map);
      } else {
        viewer->TriggerChangePing();
      }
    }
  }
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::ApplyCustomCollisionImportBatch(
    const std::vector<zelda3::CustomCollisionRoomEntry>& entries) {
  if (!rom_ || !rom_->is_loaded() ||
      !zelda3::HasCustomCollisionWriteSupport(rom_->vector().size())) {
    return absl::FailedPreconditionError(
        "Load a room with expanded collision support");
  }
  FinalizePendingUndoActions();

  std::unordered_set<int> seen_room_ids;
  for (const auto& entry : entries) {
    if (!IsValidRoomId(entry.room_id)) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Collision import room 0x%03X is out of range", entry.room_id));
    }
    if (!seen_room_ids.insert(entry.room_id).second) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Collision import contains duplicate room 0x%03X", entry.room_id));
    }
  }

  std::vector<DungeonCustomCollisionSnapshot> before;
  std::vector<DungeonCustomCollisionSnapshot> after;
  std::vector<CollisionRollbackEntry> rollback_entries;
  before.reserve(entries.size());
  after.reserve(entries.size());
  rollback_entries.reserve(entries.size());

  for (const auto& entry : entries) {
    const int room_id = entry.room_id;
    zelda3::Room& room = rooms_[room_id];
    if (!room.IsLoaded() && !room.custom_collision_dirty() &&
        !room.has_custom_collision()) {
      auto map_or = zelda3::LoadCustomCollisionMap(rom_, room_id);
      if (!map_or.ok()) {
        return absl::Status(map_or.status().code(),
                            absl::StrFormat("Room 0x%03X: %s", room_id,
                                            map_or.status().message()));
      }
      room.custom_collision() = std::move(*map_or);
    }

    zelda3::CustomCollisionMap imported_map;
    for (const auto& tile : entry.tiles) {
      if (tile.offset >= imported_map.tiles.size()) {
        continue;
      }
      imported_map.SetOverride(tile.offset, tile.value);
    }

    if (CollisionMapsEqual(room.custom_collision(), imported_map)) {
      continue;
    }

    before.push_back({room_id, room.custom_collision()});
    after.push_back({room_id, imported_map});
    rollback_entries.push_back(
        {&room, room.custom_collision(), room.custom_collision_dirty()});
  }

  if (after.empty()) {
    return absl::OkStatus();
  }

  auto action = std::make_unique<DungeonCustomCollisionBatchAction>(
      before, after,
      [this](const std::vector<DungeonCustomCollisionSnapshot>& snapshots) {
        return RestoreRoomCustomCollisionBatch(snapshots);
      });

  CollisionBatchRollback rollback(std::move(rollback_entries));
  for (const auto& snapshot : after) {
    auto& room = rooms_[snapshot.room_id];
    room.custom_collision() = snapshot.map;
    room.MarkCustomCollisionDirty();
  }
  try {
    undo_manager_.Push(std::move(action));
  } catch (const std::exception& error) {
    return absl::InternalError(absl::StrFormat(
        "Could not record collision import undo: %s", error.what()));
  }
  rollback.Commit();
  InvalidateConnectedRoomGraphs();
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->InvalidateRoomAudit();
  }

  for (size_t i = 0; i < after.size(); ++i) {
    if (auto* viewer = GetViewerForRoom(after[i].room_id)) {
      if (i < before.size() && before[i].room_id == after[i].room_id) {
        viewer->TriggerCollisionChangePing(before[i].map, after[i].map);
      } else {
        viewer->TriggerChangePing();
      }
    }
  }
  return absl::OkStatus();
}

absl::Status DungeonEditorV2::RestoreRoomCustomCollisionBatch(
    const std::vector<DungeonCustomCollisionSnapshot>& snapshots) {
  std::unordered_set<int> seen_room_ids;
  for (const auto& snapshot : snapshots) {
    if (!IsValidRoomId(snapshot.room_id)) {
      return absl::OutOfRangeError("Collision undo room ID is out of range");
    }
    if (!seen_room_ids.insert(snapshot.room_id).second) {
      return absl::InvalidArgumentError(
          "Collision undo contains a duplicate room ID");
    }
    if (rooms_.GetIfMaterialized(snapshot.room_id) == nullptr) {
      return absl::FailedPreconditionError(
          "Collision undo target room is not loaded");
    }
  }

  for (const auto& snapshot : snapshots) {
    auto& room = *rooms_.GetIfMaterialized(snapshot.room_id);
    const auto previous_map = room.custom_collision();
    room.custom_collision() = snapshot.map;
    room.MarkCustomCollisionDirty();
    if (auto* viewer = GetViewerForRoom(snapshot.room_id)) {
      viewer->TriggerCollisionChangePing(previous_map, snapshot.map);
      undo_restore_triggered_ping_ = true;
    }
  }
  InvalidateConnectedRoomGraphs();
  if (minecart_track_editor_panel_) {
    minecart_track_editor_panel_->InvalidateRoomAudit();
  }
  return absl::OkStatus();
}

namespace {

WaterFillSnapshot MakeWaterFillSnapshot(const zelda3::Room& room) {
  WaterFillSnapshot snap;
  snap.sram_bit_mask = room.water_fill_sram_bit_mask();

  const auto& zone = room.water_fill_zone();
  // Preserve deterministic ordering (ascending offsets) for stable diffs.
  for (size_t i = 0; i < zone.tiles.size(); ++i) {
    if (zone.tiles[i] != 0) {
      snap.offsets.push_back(static_cast<uint16_t>(i));
    }
  }
  return snap;
}

}  // namespace

void DungeonEditorV2::BeginWaterFillUndoSnapshot(int room_id) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size()))
    return;

  if (pending_water_fill_undo_.room_id >= 0) {
    FinalizeWaterFillUndoAction(pending_water_fill_undo_.room_id);
  }

  pending_water_fill_undo_.room_id = room_id;
  pending_water_fill_undo_.before = MakeWaterFillSnapshot(rooms_[room_id]);
}

void DungeonEditorV2::FinalizeWaterFillUndoAction(int room_id) {
  if (pending_water_fill_undo_.room_id < 0 ||
      pending_water_fill_undo_.room_id != room_id) {
    return;
  }
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size()))
    return;

  auto after = MakeWaterFillSnapshot(rooms_[room_id]);
  if (pending_water_fill_undo_.before.sram_bit_mask == after.sram_bit_mask &&
      pending_water_fill_undo_.before.offsets == after.offsets) {
    pending_water_fill_undo_.room_id = -1;
    pending_water_fill_undo_.before = {};
    return;
  }

  if (auto* viewer = GetViewerForRoom(room_id);
      viewer &&
      (!IsWorkbenchWorkflowEnabled() || viewer->current_room_id() == room_id)) {
    viewer->TriggerWaterFillChangePing(pending_water_fill_undo_.before.offsets,
                                       after.offsets);
  }
  auto action = std::make_unique<DungeonWaterFillAction>(
      room_id, std::move(pending_water_fill_undo_.before), std::move(after),
      [this](int rid, const WaterFillSnapshot& snap) {
        RestoreRoomWaterFill(rid, snap);
      });
  undo_manager_.Push(std::move(action));

  pending_water_fill_undo_.room_id = -1;
  pending_water_fill_undo_.before = {};
}

void DungeonEditorV2::RestoreRoomWaterFill(int room_id,
                                           const WaterFillSnapshot& snap) {
  if (room_id < 0 || room_id >= static_cast<int>(rooms_.size()))
    return;

  auto& room = rooms_[room_id];
  const auto previous = MakeWaterFillSnapshot(room);
  room.ClearWaterFillZone();
  room.set_water_fill_sram_bit_mask(snap.sram_bit_mask);
  for (uint16_t off : snap.offsets) {
    const int x = static_cast<int>(off % 64);
    const int y = static_cast<int>(off / 64);
    room.SetWaterFillTile(x, y, /*filled=*/true);
  }
  room.MarkWaterFillDirty();
  if (auto* viewer = GetViewerForRoom(room_id);
      viewer &&
      (!IsWorkbenchWorkflowEnabled() || viewer->current_room_id() == room_id)) {
    viewer->TriggerWaterFillChangePing(previous.offsets, snap.offsets);
    undo_restore_triggered_ping_ = true;
  }
}

}  // namespace yaze::editor
