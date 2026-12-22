#include "app/editor/overworld/entity/entity_workbench.h"
#include <cstdlib>
#include "app/editor/overworld/entity/exit_door_draw.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "util/i18n/tr.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"

#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/entity/entity.h"
#include "app/editor/overworld/entity/entity_mutation_service.h"
#include "app/editor/overworld/entity/entity_operations.h"
#include "app/editor/overworld/entity/overworld_entity_labels.h"
#include "app/editor/overworld/entity/overworld_entity_renderer.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/canvas/item_context_menu.h"
#include "app/gui/core/popup_id.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/native_overworld_authoring_metadata.h"
#include "zelda3/zelda3_labels.h"

namespace yaze {
namespace editor {

namespace {

bool SameRecord(const zelda3::OverworldEntrance& a,
                const zelda3::OverworldEntrance& b) {
  return std::tie(a.map_id_, a.x_, a.y_, a.game_x_, a.game_y_, a.map_pos_,
                  a.entrance_id_, a.is_hole_, a.deleted,
                  a.authoring_placement_id) ==
         std::tie(b.map_id_, b.x_, b.y_, b.game_x_, b.game_y_, b.map_pos_,
                  b.entrance_id_, b.is_hole_, b.deleted,
                  b.authoring_placement_id);
}

bool SameRecord(const zelda3::OverworldExit& a,
                const zelda3::OverworldExit& b) {
  return std::tie(a.map_id_, a.x_, a.y_, a.game_x_, a.game_y_, a.room_id_,
                  a.map_pos_, a.x_player_, a.y_player_, a.x_scroll_,
                  a.y_scroll_, a.x_camera_, a.y_camera_, a.scroll_mod_x_,
                  a.scroll_mod_y_, a.door_type_1_, a.door_type_2_,
                  a.is_automatic_, a.is_hole_, a.deleted_,
                  a.authoring_placement_id) ==
         std::tie(b.map_id_, b.x_, b.y_, b.game_x_, b.game_y_, b.room_id_,
                  b.map_pos_, b.x_player_, b.y_player_, b.x_scroll_,
                  b.y_scroll_, b.x_camera_, b.y_camera_, b.scroll_mod_x_,
                  b.scroll_mod_y_, b.door_type_1_, b.door_type_2_,
                  b.is_automatic_, b.is_hole_, b.deleted_,
                  b.authoring_placement_id);
}

bool SameRecord(const zelda3::Sprite& a, const zelda3::Sprite& b) {
  return a.map_id() == b.map_id() && a.id() == b.id() && a.x() == b.x() &&
         a.y() == b.y() && a.deleted() == b.deleted() &&
         a.overworld_x_flags() == b.overworld_x_flags() &&
         a.overworld_y_flags() == b.overworld_y_flags() &&
         a.placement_id() == b.placement_id();
}

template <typename Record>
std::optional<size_t> FindRecordRow(const std::vector<Record>& records,
                                    const Record* target) {
  for (size_t i = 0; i < records.size(); ++i) {
    if (&records[i] == target)
      return i;
  }
  return std::nullopt;
}

zelda3::GameEntity* ResolveWorkbenchEntity(OverworldEditor& editor,
                                           zelda3::GameEntity* entity) {
  if (!entity ||
      entity->entity_type_ != zelda3::GameEntity::EntityType::kExit) {
    return entity;
  }
  auto* exits = editor.overworld().mutable_exits();
  if (!exits) {
    return entity;
  }
  auto* exit_ptr = static_cast<zelda3::OverworldExit*>(entity);
  if (FindRecordRow(*exits, exit_ptr).has_value()) {
    return entity;
  }
  const int row = entity->entity_id_;
  if (row >= 0 && static_cast<size_t>(row) < exits->size()) {
    return &exits->at(static_cast<size_t>(row));
  }
  return entity;
}

std::pair<ImVec2, int> ComputeNewEntranceTarget(OverworldEditor& editor) {
  int map_id = editor.current_map_id();
  int world = OverworldCanvasLayout::WorldForMap(map_id);
  const auto& canvas = editor.ActiveOverworldCanvas();
  const auto* nav = editor.ActiveCanvasNav();
  const auto layout = editor.GetCanvasLayout();

  ImVec2 world_pos;
  if (nav != nullptr && nav->viewport_known() && canvas.global_scale() > 0.0f) {
    const float scale = canvas.global_scale();
    const ImVec2 viewport = nav->viewport_size();
    const ImVec2 scroll = canvas.scrolling();
    const ImVec2 canvas_center((-scroll.x + viewport.x * 0.5f) / scale,
                               (-scroll.y + viewport.y * 0.5f) / scale);
    const ImVec2 block_origin = layout.BlockOrigin(world);
    world_pos = ImVec2(canvas_center.x - block_origin.x,
                       canvas_center.y - block_origin.y);
  } else {
    const int local_map = (map_id >= 0x80)
                              ? (map_id - 0x80)
                              : (map_id % zelda3::kNumMapsPerWorld);
    world_pos = ImVec2(static_cast<float>((local_map % 8) * 512 + 256),
                       static_cast<float>((local_map / 8) * 512 + 256));
  }

  world_pos = ClampToOverworldBounds(SnapToEntityGrid(world_pos));
  const int tile_map_x = std::clamp(static_cast<int>(world_pos.x) / 512, 0, 7);
  const int tile_map_y = std::clamp(static_cast<int>(world_pos.y) / 512, 0, 7);
  const int candidate_map =
      world * zelda3::kNumMapsPerWorld + tile_map_y * 8 + tile_map_x;
  if (candidate_map >= 0 &&
      candidate_map < editor.overworld().materialized_map_count()) {
    map_id = candidate_map;
  }
  return {world_pos, map_id};
}

template <typename Record, typename Notify>
absl::Status CommitRecordEdit(std::vector<Record>& records, size_t row,
                              const Record& after, UndoManager& history,
                              Notify notify, const char* description,
                              zelda3::Overworld* world = nullptr,
                              int phase = 0) {
  const Record before = records[row];
  if (SameRecord(before, after))
    return absl::OkStatus();
  typename OverworldRecordEditAction<Record>::RestoreFn restore;
  if constexpr (std::is_same_v<Record, zelda3::Sprite>) {
    if (!world)
      return absl::FailedPreconditionError(
          "Sprite history owner is unavailable");
    restore = MakeOverworldSpriteRestore(*world, phase, row,
                                         before.placement_id(), notify);
  } else {
    restore = [&records, row, notify](const Record& value) -> absl::Status {
      if (row >= records.size()) {
        return absl::FailedPreconditionError("The edited table row is gone");
      }
      if constexpr (std::is_same_v<Record, zelda3::OverworldEntrance> ||
                    std::is_same_v<Record, zelda3::OverworldExit>) {
        if (records[row].authoring_placement_id != value.authoring_placement_id)
          return absl::FailedPreconditionError(
              "Endpoint history identity changed");
      }
      records[row] = value;
      notify(&records[row]);
      return absl::OkStatus();
    };
  }
  RETURN_IF_ERROR(restore(after));
  history.Push(std::make_unique<OverworldRecordEditAction<Record>>(
      before, after, std::move(restore), description));
  return absl::OkStatus();
}

const char* GetEntityTypeLabel(zelda3::GameEntity::EntityType type) {
  switch (type) {
    case zelda3::GameEntity::EntityType::kExit:
      return "Exit";
    case zelda3::GameEntity::EntityType::kEntrance:
      return "Entrance";
    case zelda3::GameEntity::EntityType::kItem:
      return "Item";
    case zelda3::GameEntity::EntityType::kSprite:
      return "Sprite";
    case zelda3::GameEntity::EntityType::kTransport:
      return "Transport";
    case zelda3::GameEntity::EntityType::kMusic:
      return "Music";
    case zelda3::GameEntity::EntityType::kTilemap:
      return "Tilemap";
    case zelda3::GameEntity::EntityType::kProperties:
      return "Properties";
    case zelda3::GameEntity::EntityType::kDungeonSprite:
      return "Dungeon Sprite";
    default:
      return "Unknown";
  }
}

void DrawNativeEndpointBinding(OverworldEditor& editor,
                               zelda3::GameEntity* entity) {
  auto& world = editor.overworld();
  const auto& metadata = world.native_authoring_metadata();
  if (!metadata || !entity)
    return;

  bool door = false;
  bool inactive = false;
  uint16_t target = 0;
  uint16_t owner = 0;
  std::optional<size_t> row;
  std::optional<uint32_t> bound_id;
  if (entity->entity_type_ == zelda3::GameEntity::kEntrance) {
    const auto* entrance = static_cast<zelda3::OverworldEntrance*>(entity);
    row = FindRecordRow(world.entrances(), entrance);
    if (!row || entrance->is_hole_)
      return;  // Legacy holes and hole-kind rows are not planned door bindings.
    door = true;
    inactive = entrance->deleted;
    target = entrance->entrance_id_;
    owner = entrance->map_id_;
    bound_id = entrance->authoring_placement_id;
  } else if (entity->entity_type_ == zelda3::GameEntity::kExit) {
    const auto* back = static_cast<zelda3::OverworldExit*>(entity);
    row = FindRecordRow(*world.exits(), back);
    if (!row)
      return;
    inactive = back->deleted_;
    target = back->room_id_;
    owner = back->map_id_;
    bound_id = back->authoring_placement_id;
  } else {
    return;
  }

  ImGui::Separator();
  ImGui::TextUnformatted("Planned connection");
  ImGui::Text("Selected %s row %zu", door ? "entrance" : "return", *row);
  if (bound_id) {
    ImGui::Text("Bound placement $%08X", *bound_id);
    return;
  }
  ImGui::TextWrapped(
      "Binding links this existing row to a planned connection. It does not "
      "move the row or create a room.");
  if (inactive) {
    ImGui::TextDisabled("Choose an active row before binding a placement.");
    return;
  }

  // A door row can carry its return row to the planned area. Return rows do
  // not offer this: entrance IDs are not unique, so the door is not derivable.
  struct PairRequest {
    size_t return_row;
    OverworldEndpointPairMove move;
  };
  std::optional<PairRequest> pair_request;
  if (door) {
    for (const auto& door_plan : metadata->placements) {
      const auto* door_value =
          std::get_if<rom::NativeAuthoringDoorPlacement>(&door_plan.value);
      if (door_plan.state != rom::NativePlacementState::kPending ||
          !door_value || door_value->entrance_id != target) {
        continue;
      }
      // A row already in the planned area binds directly.
      const auto* planned_page = world.overworld_map(door_value->map);
      if (!planned_page || planned_page->parent() == owner)
        continue;
      for (const auto& return_plan : metadata->placements) {
        const auto* return_value =
            std::get_if<rom::NativeAuthoringReturnPlacement>(
                &return_plan.value);
        if (return_plan.state != rom::NativePlacementState::kPending ||
            !return_value || !return_value->room_id ||
            return_value->map != door_value->map) {
          continue;
        }
        std::optional<size_t> return_row;
        bool ambiguous = false;
        const auto& exits = *world.exits();
        for (size_t i = 0; i < exits.size(); ++i) {
          if (exits[i].deleted_ || exits[i].room_id_ != *return_value->room_id)
            continue;
          ambiguous = return_row.has_value();
          return_row = i;
        }
        const std::string key =
            absl::StrFormat("move_%08X_%08X", door_plan.id, return_plan.id);
        gui::IdScope move_scope(key.c_str());
        if (!return_row || ambiguous) {
          ImGui::TextDisabled(
              "Planned return room $%03X needs exactly one row.",
              static_cast<unsigned>(*return_value->room_id));
        } else if (exits[*return_row].authoring_placement_id.has_value()) {
          ImGui::TextDisabled("Return row %zu is already bound.", *return_row);
        } else if (exits[*return_row].door_type_1_ != 0 ||
                   exits[*return_row].door_type_2_ != 0) {
          ImGui::TextDisabled(
              "Return row %zu has exit door animation, so it cannot move here.",
              *return_row);
        } else {
          ImGui::Text("Plan: map $%02X, door (%u,%u), return row %zu (%u,%u)",
                      static_cast<unsigned>(door_value->map),
                      static_cast<unsigned>(door_value->x),
                      static_cast<unsigned>(door_value->y), *return_row,
                      static_cast<unsigned>(return_value->x),
                      static_cast<unsigned>(return_value->y));
          if (ImGui::Button("Move with return row")) {
            pair_request =
                PairRequest{*return_row,
                            {door_value->map, door_value->x, door_value->y,
                             return_value->x, return_value->y}};
          }
        }
      }
    }
  }

  bool found = false;
  std::optional<uint32_t> requested;
  // Defer the mutation until enumeration finishes: the binder may replace
  // the metadata vector, invalidating placement references and iterators.
  for (const auto& placement : metadata->placements) {
    if (placement.state != rom::NativePlacementState::kPending)
      continue;
    uint8_t map = 0, x = 0, y = 0;
    if (door) {
      const auto* value =
          std::get_if<rom::NativeAuthoringDoorPlacement>(&placement.value);
      if (!value || (value->entrance_id && *value->entrance_id != target))
        continue;
      map = value->map;
      x = value->x;
      y = value->y;
    } else {
      const auto* value =
          std::get_if<rom::NativeAuthoringReturnPlacement>(&placement.value);
      if (!value || (value->room_id && *value->room_id != target))
        continue;
      map = value->map;
      x = value->x;
      y = value->y;
    }
    const auto* page = world.overworld_map(map);
    if (!page || page->parent() != owner)
      continue;
    found = true;
    const std::string key = absl::StrFormat("placement_%08X", placement.id);
    gui::IdScope placement_scope(key.c_str());
    ImGui::Text("Placement $%08X: map $%02X, tile (%u,%u)", placement.id,
                static_cast<unsigned>(map), static_cast<unsigned>(x),
                static_cast<unsigned>(y));
    if (ImGui::Button("Bind selected row"))
      requested = placement.id;
  }
  if (!found && !pair_request)
    ImGui::TextDisabled("No compatible pending placement for this row.");
  if (pair_request) {
    const auto status = editor.MoveEndpointPair(*row, pair_request->return_row,
                                                pair_request->move);
    editor.insert_error() = status.ok() ? "" : std::string(status.message());
  }
  if (requested) {
    const auto status = editor.BindNativeEndpointPlacement(
        *requested, static_cast<uint16_t>(*row));
    editor.insert_error() = status.ok() ? "" : std::string(status.message());
  }
  if (!editor.insert_error().empty())
    ImGui::TextWrapped("%s", editor.insert_error().c_str());
}

}  // namespace

absl::Status OverworldEditor::ValidateSpriteEdit(zelda3::Sprite* target,
                                                 const zelda3::Sprite& draft) {
  if (!target || !rom_)
    return absl::FailedPreconditionError("Select a current sprite");
  auto& records = *overworld_.mutable_sprites(game_state_);
  const auto row = FindRecordRow(records, target);
  if (!row)
    return absl::NotFoundError(
        "The selected sprite is no longer in this phase");
  RETURN_IF_ERROR(overworld_.PreflightLayoutOperation(
      zelda3::OverworldLayoutDomain::kSprites,
      zelda3::OverworldLayoutOperation::kMutateModel, target->map_id(),
      game_state_));
  if (rom::IsNativeSpecialOverworldLayout(rom_->InspectLyraLayout()))
    RETURN_IF_ERROR(rom_->CheckLayoutSaveable());
  if (draft.map_id() != target->map_id() || draft.x() % 16 || draft.y() % 16)
    return absl::InvalidArgumentError(
        "Keep the sprite on its area's 16-pixel grid");
  if (draft.placement_id() != target->placement_id())
    return absl::InvalidArgumentError(
        "Native stable placement identity cannot change");
  const int screen = OverworldCanvasLayout::MapIdFromLocal(
      OverworldCanvasLayout::WorldForMap(draft.map_id()), draft.x() / 512,
      draft.y() / 512);
  ASSIGN_OR_RETURN(auto position,
                   BuildOverworldSpriteForInsertion(
                       overworld_.overworld_maps(),
                       ImVec2(draft.x(), draft.y()), screen, draft.id()));
  if (position.map_id() != target->map_id() ||
      ((position.ny() & 0x3F) | draft.overworld_y_flags()) == 0xFF)
    return absl::InvalidArgumentError(
        "Sprite position is outside its parent area");
  return absl::OkStatus();
}

absl::Status OverworldEditor::ApplySpriteEdit(zelda3::Sprite* target,
                                              const zelda3::Sprite& draft) {
  RETURN_IF_ERROR(ValidateSpriteEdit(target, draft));
  auto& records = *overworld_.mutable_sprites(game_state_);
  const auto row = FindRecordRow(records, target);
  return CommitRecordEdit(
      records, *row, draft, undo_manager_,
      [this](zelda3::Sprite* value) {
        if (current_entity_ == value)
          edit_sprite_ = *value;
        NotifyEntityModified(value);
      },
      "Edit overworld sprite", &overworld_, game_state_);
}

namespace {

class OverworldEntranceKindSwapAction : public UndoAction {
 public:
  OverworldEntranceKindSwapAction(
      std::vector<zelda3::OverworldEntrance>* src_records, size_t src_row,
      zelda3::OverworldEntrance src_before, zelda3::OverworldEntrance src_after,
      std::vector<zelda3::OverworldEntrance>* dst_records, size_t dst_row,
      zelda3::OverworldEntrance dst_before, zelda3::OverworldEntrance dst_after,
      std::function<void(const zelda3::OverworldEntrance&)> notify,
      std::string description)
      : src_records_(src_records),
        src_row_(src_row),
        src_before_(std::move(src_before)),
        src_after_(std::move(src_after)),
        dst_records_(dst_records),
        dst_row_(dst_row),
        dst_before_(std::move(dst_before)),
        dst_after_(std::move(dst_after)),
        notify_(std::move(notify)),
        description_(std::move(description)) {}

  absl::Status Undo() override {
    if (!src_records_ || !dst_records_ || src_row_ >= src_records_->size() ||
        dst_row_ >= dst_records_->size()) {
      return absl::FailedPreconditionError("Entrance table row is gone");
    }
    (*src_records_)[src_row_] = src_before_;
    (*dst_records_)[dst_row_] = dst_before_;
    if (notify_) {
      notify_(src_before_);
    }
    return absl::OkStatus();
  }

  absl::Status Redo() override {
    if (!src_records_ || !dst_records_ || src_row_ >= src_records_->size() ||
        dst_row_ >= dst_records_->size()) {
      return absl::FailedPreconditionError("Entrance table row is gone");
    }
    (*src_records_)[src_row_] = src_after_;
    (*dst_records_)[dst_row_] = dst_after_;
    if (notify_) {
      notify_(dst_after_);
    }
    return absl::OkStatus();
  }

  std::string Description() const override { return description_; }

  size_t MemoryUsage() const override { return sizeof(*this); }

 private:
  std::vector<zelda3::OverworldEntrance>* src_records_;
  size_t src_row_;
  zelda3::OverworldEntrance src_before_;
  zelda3::OverworldEntrance src_after_;
  std::vector<zelda3::OverworldEntrance>* dst_records_;
  size_t dst_row_;
  zelda3::OverworldEntrance dst_before_;
  zelda3::OverworldEntrance dst_after_;
  std::function<void(const zelda3::OverworldEntrance&)> notify_;
  std::string description_;
};

}  // namespace

absl::Status OverworldEditor::ApplyEntranceEdit(
    zelda3::OverworldEntrance* target, const zelda3::OverworldEntrance& draft) {
  if (overworld_.is_lyra_preview()) {
    return absl::FailedPreconditionError(
        "Native entity editing is unavailable in preview");
  }
  auto* records = overworld_.mutable_entrances();
  auto row = FindRecordRow(*records, target);
  if (!row) {
    records = overworld_.mutable_holes();
    row = FindRecordRow(*records, target);
    if (row && rom_ &&
        zelda3::DetectOverworldRomProfile(*rom_).holes_merged_with_entrances) {
      return absl::FailedPreconditionError(
          "Select the hole's row in the expanded entrance table");
    }
  }
  if (!row)
    return absl::NotFoundError("Select a current entrance table row");
  if (draft.authoring_placement_id != target->authoring_placement_id)
    return absl::InvalidArgumentError(
        "Change endpoint binding through its explicit binding action");
  if (draft.is_hole_ != target->is_hole_) {
    const bool holes_merged =
        overworld_.holes_merged_with_entrances() ||
        (rom_ &&
         zelda3::DetectOverworldRomProfile(*rom_).holes_merged_with_entrances);
    if (holes_merged) {
      return absl::FailedPreconditionError(
          "Entrance/hole kind is managed by the expanded entrance table");
    }
    if (target->authoring_placement_id.has_value()) {
      return absl::FailedPreconditionError(
          "Cannot convert a bound endpoint between entrance and hole");
    }
    const bool src_is_holes = (records == overworld_.mutable_holes());
    auto* dst_records = src_is_holes ? overworld_.mutable_entrances()
                                     : overworld_.mutable_holes();
    if (!dst_records) {
      return absl::FailedPreconditionError(
          "Destination entrance table is unavailable");
    }
    std::optional<size_t> free_dst_row;
    for (size_t i = 0; i < dst_records->size(); ++i) {
      if ((*dst_records)[i].deleted) {
        free_dst_row = i;
        break;
      }
    }
    if (!free_dst_row) {
      return absl::ResourceExhaustedError(
          src_is_holes ? "No free entrance slot available"
                       : "No free hole slot available");
    }
    auto src_delete_draft = *target;
    src_delete_draft.deleted = true;
    ASSIGN_OR_RETURN(auto src_after, BuildOverworldEntranceEdit(
                                         overworld_, *records, *row,
                                         src_delete_draft, src_is_holes));
    auto dst_draft = draft;
    dst_draft.deleted = false;
    dst_draft.is_hole_ = !src_is_holes;
    ASSIGN_OR_RETURN(
        auto dst_after,
        BuildOverworldEntranceEdit(overworld_, *dst_records, *free_dst_row,
                                   dst_draft, !src_is_holes));
    auto action = std::make_unique<OverworldEntranceKindSwapAction>(
        records, *row, *target, std::move(src_after), dst_records,
        *free_dst_row, (*dst_records)[*free_dst_row], std::move(dst_after),
        [this](const zelda3::OverworldEntrance& value) {
          edit_entrance_ = value;
          if (rom_) {
            rom_->set_dirty(true);
          }
        },
        dst_draft.is_hole_ ? "Convert overworld entrance to hole"
                           : "Convert overworld hole to entrance");
    RETURN_IF_ERROR(action->Redo());
    undo_manager_.Push(std::move(action));
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(auto after, BuildOverworldEntranceEdit(
                                   overworld_, *records, *row, draft,
                                   records == overworld_.mutable_holes()));
  return CommitRecordEdit(
      *records, *row, after, undo_manager_,
      [this](zelda3::OverworldEntrance* value) {
        if (current_entity_ == value)
          edit_entrance_ = *value;
        NotifyEntityModified(value);
      },
      "Edit overworld entrance");
}

absl::Status OverworldEditor::ApplyExitEdit(
    zelda3::OverworldExit* target, const zelda3::OverworldExit& draft) {
  if (overworld_.is_lyra_preview()) {
    return absl::FailedPreconditionError(
        "Native entity editing is unavailable in preview");
  }
  auto* records = overworld_.mutable_exits();
  if (entity_renderer_ && target == entity_renderer_->door_overlay_proxy()) {
    const size_t proxy_row = entity_renderer_->door_overlay_exit_index();
    entity_renderer_->ClearDoorOverlayDrag();
    if (!records || proxy_row >= records->size()) {
      return absl::NotFoundError("Select a current return table row");
    }
    zelda3::OverworldExit* real_exit = &records->at(proxy_row);
    const auto prev_geom =
        zelda3::DecodeExitDoorOverlay(*real_exit, &overworld_);
    if (!prev_geom.has_door()) {
      return absl::FailedPreconditionError(
          "Selected return has no active door overlay");
    }
    ASSIGN_OR_RETURN(auto after,
                     PlanExitDoorAtPixel(*real_exit, prev_geom.style, draft.x_,
                                         draft.y_, overworld_));
    ASSIGN_OR_RETURN(auto built, BuildOverworldExitEdit(overworld_, *records,
                                                        proxy_row, after));
    return CommitRecordEdit(
        *records, proxy_row, built, undo_manager_,
        [this, target](zelda3::OverworldExit* value) {
          if (current_entity_ == target || current_entity_ == value) {
            current_entity_ = value;
            edit_exit_ = *value;
          }
          NotifyEntityModified(value);
        },
        "Move exit door overlay");
  }

  const auto row = FindRecordRow(*records, target);
  if (!row)
    return absl::NotFoundError("Select a current return table row");
  if (draft.authoring_placement_id != target->authoring_placement_id)
    return absl::InvalidArgumentError(
        "Change endpoint binding through its explicit binding action");
  ASSIGN_OR_RETURN(auto after,
                   BuildOverworldExitEdit(overworld_, *records, *row, draft));
  return CommitRecordEdit(
      *records, *row, after, undo_manager_,
      [this](zelda3::OverworldExit* value) {
        if (current_entity_ == value)
          edit_exit_ = *value;
        NotifyEntityModified(value);
      },
      "Edit overworld return");
}

absl::Status OverworldEditor::BindNativeEndpointPlacement(uint32_t id,
                                                          uint16_t row) {
  const auto& metadata = overworld_.native_authoring_metadata();
  if (!metadata)
    return absl::FailedPreconditionError(
        "Native authoring placements are not loaded");
  const auto found =
      std::find_if(metadata->placements.begin(), metadata->placements.end(),
                   [id](const auto& placement) { return placement.id == id; });
  if (found == metadata->placements.end())
    return absl::NotFoundError("Select an existing planned endpoint");
  const rom::NativeAuthoringPlacement before = *found;
  RETURN_IF_ERROR(overworld_.BindNativeEndpointPlacement(id, row));
  const auto& updated = overworld_.native_authoring_metadata();
  if (!updated) {
    RETURN_IF_ERROR(overworld_.RestoreNativeEndpointPlacement(before));
    return absl::InternalError("Native authoring placements disappeared");
  }
  const auto after =
      std::find_if(updated->placements.begin(), updated->placements.end(),
                   [id](const auto& placement) { return placement.id == id; });
  if (after == updated->placements.end()) {
    RETURN_IF_ERROR(overworld_.RestoreNativeEndpointPlacement(before));
    return absl::InternalError("Bound endpoint identity disappeared");
  }
  if (before == *after)
    return absl::OkStatus();
  auto notify = [this]() {
    NotifyEntityModified(nullptr);
    if (!current_entity_)
      return;
    if (current_entity_->entity_type_ == zelda3::GameEntity::kEntrance) {
      auto* value = static_cast<zelda3::OverworldEntrance*>(current_entity_);
      if (FindRecordRow(*overworld_.mutable_entrances(), value)) {
        edit_entrance_ = *value;
      }
    } else if (current_entity_->entity_type_ == zelda3::GameEntity::kExit) {
      auto* value = static_cast<zelda3::OverworldExit*>(current_entity_);
      if (FindRecordRow(*overworld_.mutable_exits(), value)) {
        edit_exit_ = *value;
      }
    }
  };
  undo_manager_.Push(std::make_unique<
                     OverworldRecordEditAction<rom::NativeAuthoringPlacement>>(
      before, *after,
      [this, notify](const rom::NativeAuthoringPlacement& value) {
        RETURN_IF_ERROR(overworld_.RestoreNativeEndpointPlacement(value));
        notify();
        return absl::OkStatus();
      },
      "Bind planned overworld connection"));
  notify();
  return absl::OkStatus();
}

absl::Status OverworldEditor::MoveEndpointPair(
    size_t door_row, size_t return_row, const OverworldEndpointPairMove& move) {
  if (overworld_.is_lyra_preview()) {
    return absl::FailedPreconditionError(
        "Native entity editing is unavailable in preview");
  }
  auto* entrances = overworld_.mutable_entrances();
  auto* exits = overworld_.mutable_exits();
  if (!entrances || !exits)
    return absl::FailedPreconditionError("Connection tables are not loaded");
  ASSIGN_OR_RETURN(auto after, BuildOverworldEndpointPairMove(
                                   overworld_, *entrances, door_row, *exits,
                                   return_row, move));
  auto door_before = (*entrances)[door_row];
  auto back_before = (*exits)[return_row];
  if (SameRecord(door_before, after.door) &&
      SameRecord(back_before, after.back)) {
    return absl::OkStatus();
  }
  auto action = std::make_unique<OverworldEndpointPairEditAction>(
      std::move(door_before), std::move(after.door), std::move(back_before),
      std::move(after.back),
      [this, door_row](const zelda3::OverworldEntrance& value) -> absl::Status {
        auto* records = overworld_.mutable_entrances();
        if (!records || door_row >= records->size())
          return absl::FailedPreconditionError("The door row is gone");
        auto& record = (*records)[door_row];
        if (record.authoring_placement_id != value.authoring_placement_id)
          return absl::FailedPreconditionError(
              "Endpoint history identity changed");
        record = value;
        if (current_entity_ == &record)
          edit_entrance_ = record;
        NotifyEntityModified(&record);
        return absl::OkStatus();
      },
      [this, return_row](const zelda3::OverworldExit& value) -> absl::Status {
        auto* records = overworld_.mutable_exits();
        if (!records || return_row >= records->size())
          return absl::FailedPreconditionError("The return row is gone");
        auto& record = (*records)[return_row];
        if (record.authoring_placement_id != value.authoring_placement_id)
          return absl::FailedPreconditionError(
              "Endpoint history identity changed");
        record = value;
        if (current_entity_ == &record)
          edit_exit_ = record;
        NotifyEntityModified(&record);
        return absl::OkStatus();
      },
      "Move overworld connection");
  RETURN_IF_ERROR(action->Redo());
  undo_manager_.Push(std::move(action));
  return absl::OkStatus();
}

static void DrawExitDoorControls(OverworldEditor* editor,
                                 zelda3::OverworldExit* exit_ptr,
                                 OverworldDoorInspector& inspector) {
  gui::AutoWidgetScope scope("Overworld/DoorDrawing");
  const auto geom =
      zelda3::DecodeExitDoorOverlay(*exit_ptr, &editor->overworld());
  gui::TextWithSeparators("Door Overlay");
  int max_x = 63, max_y = 63;
  zelda3::GetExitAreaTileBounds(geom.parent_map_id, &editor->overworld(),
                                &max_x, &max_y);
  const auto commit_door =
      [&](const absl::StatusOr<zelda3::OverworldExit>& draft) {
        const auto status = draft.ok() ? editor->ApplyExitEdit(exit_ptr, *draft)
                                       : draft.status();
        if (!status.ok())
          editor->insert_error() = std::string(status.message());
      };
  int style_idx = static_cast<int>(geom.style);
  const std::array<const char*, 5> kStyleNames = {
      "None", "Wooden", "Bombable", "Sanctuary", "Castle / Palace"};
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0f);
  if (ImGui::Combo("Door Style", &style_idx, kStyleNames.data(),
                   static_cast<int>(kStyleNames.size()))) {
    const auto style = static_cast<zelda3::ExitDoorOverlayStyle>(style_idx);
    if (geom.has_door() || style == zelda3::ExitDoorOverlayStyle::kNone)
      commit_door(PlanExitDoorStyle(*exit_ptr, style, geom.local_tile_x,
                                    geom.local_tile_y, max_x, max_y));
    else
      commit_door(PlanExitDoorAtPixel(*exit_ptr, style, exit_ptr->x_,
                                      exit_ptr->y_, editor->overworld()));
  }

  if (geom.has_door()) {
    // The return is a player spawn. A palace animation instead starts
    // on the upper left tile of the physical 2x2 doorway.
    if (geom.style == zelda3::ExitDoorOverlayStyle::kPalace &&
        exit_ptr->door_type_1_ == 0 && (exit_ptr->door_type_2_ & 0x6001) == 0 &&
        !exit_ptr->authoring_placement_id.has_value()) {
      const int origin_x = geom.world_x - geom.local_tile_x * 16;
      const int origin_y = geom.world_y - geom.local_tile_y * 16;
      for (const auto& door : editor->overworld().entrances()) {
        if (door.deleted || door.is_hole_ || door.map_id_ != geom.parent_map_id)
          continue;
        const int dx = static_cast<int>(door.x_) - origin_x;
        const int dy = static_cast<int>(door.y_) - origin_y;
        if (dx < 0 || dy < 0 || dx % 16 || dy % 16 || dx / 16 >= max_x ||
            dy / 16 >= max_y ||
            std::abs(static_cast<int>(door.x_) -
                     static_cast<int>(exit_ptr->x_)) > 24 ||
            std::abs(static_cast<int>(door.y_) -
                     static_cast<int>(exit_ptr->y_)) > 24)
          continue;
        const int x = dx / 16, y = dy / 16;
        if (x == geom.local_tile_x && y == geom.local_tile_y)
          continue;
        const auto label = absl::StrFormat("Align animation to $%02X (%d,%d)",
                                           door.entrance_id_, x, y);
        ImGui::PushID(&door);
        const bool align = ImGui::SmallButton(label.c_str());
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip(
              "Move the 2x2 animation from (%d,%d). Keep the return and "
              "camera.",
              geom.local_tile_x, geom.local_tile_y);
        ImGui::PopID();
        if (align) {
          commit_door(PlanExitDoorDraw(*exit_ptr, x, y, max_x, max_y));
          break;
        }
      }
    }
    const int world = geom.parent_map_id / 64;
    const bool in_bank = geom.parent_map_id >= 0 && geom.parent_map_id < 0xC0 &&
                         editor->current_world() == world;
    ImGui::TextDisabled("Door draw   %d x %d Tile16", geom.width_px / 16,
                        geom.height_px / 16);
    if (in_bank) {
      const int active = editor->current_map_id();
      const auto* area =
          active >= 0 && active < editor->overworld().materialized_map_count()
              ? editor->overworld().overworld_map(active)
              : nullptr;
      const bool same_area = area && (active == geom.parent_map_id ||
                                      area->parent() == geom.parent_map_id);
      if (!same_area)
        ImGui::TextDisabled(tr("Locate Door to pick its graphics."));
      if (same_area) {
        if (geom.local_tile_x + geom.width_px / 16 > max_x + 1 ||
            geom.local_tile_y + geom.height_px / 16 > max_y + 1) {
          ImGui::TextDisabled("Outside area. Move the whole door inside.");
        } else {
          inspector.DrawDoorComparison(*editor, geom);
        }
      }
    }
    const auto nudge = [&](const char* name, int dx, int dy) {
      const int x = geom.local_tile_x + dx, y = geom.local_tile_y + dy;
      const auto next = PlanExitDoorDraw(*exit_ptr, x, y, max_x, max_y);
      gui::DisabledScope unavailable(!next.ok());
      if (ImGui::SmallButton(name))
        commit_door(next);
      gui::AutoRegisterLastItem("button", name);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (!next.ok())
          ImGui::SetTooltip("%s", std::string(next.status().message()).c_str());
        else
          ImGui::SetTooltip("Draw at (%d,%d). Keep the return and camera.", x,
                            y);
      }
    };
    nudge("Left", -1, 0);
    ImGui::SameLine();
    nudge("Right", 1, 0);
    ImGui::SameLine();
    nudge("Up", 0, -1);
    ImGui::SameLine();
    nudge("Down", 0, 1);
    int tile_x = geom.local_tile_x;
    int tile_y = geom.local_tile_y;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5);
    bool moved = ImGui::InputInt("Door X", &tile_x, 0, 0,
                                 ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5);
    moved |= ImGui::InputInt("Door Y", &tile_y, 0, 0,
                             ImGuiInputTextFlags_EnterReturnsTrue);
    if (moved)
      commit_door(PlanExitDoorDraw(*exit_ptr, tile_x, tile_y, max_x, max_y));
    ImGui::TextDisabled("World px (%d, %d) · D1 $%04X · D2 $%04X", geom.world_x,
                        geom.world_y, exit_ptr->door_type_1_,
                        exit_ptr->door_type_2_);
    if (ImGui::Button(ICON_MD_CENTER_FOCUS_STRONG " Locate Door")) {
      editor->LocateOverworldTile(geom.parent_map_id, geom.world_x / 16,
                                  geom.world_y / 16);
    }
    ImGui::SameLine();
  }
  if (ImGui::Button(ICON_MD_MY_LOCATION " Snap Door to Exit")) {
    const auto style =
        geom.has_door() ? geom.style : zelda3::ExitDoorOverlayStyle::kWooden;
    commit_door(PlanExitDoorAtPixel(*exit_ptr, style, exit_ptr->x_,
                                    exit_ptr->y_, editor->overworld()));
  }
  ImGui::Separator();
}

void OverworldEntityWorkbench::Draw(bool* p_open) {
  (void)p_open;
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx)
    return;

  auto* editor = ctx.editor;
  if (editor->is_lyra_preview()) {
    ImGui::TextDisabled("Read-only preview: entity editing unavailable");
    return;
  }

  if (editor->current_map_id() >= 0xA0 && editor->current_map_id() < 0xC0) {
    {
      gui::StyleColorGuard header_text_guard(ImGuiCol_Text,
                                             gui::GetWarningColor());
      ImGui::Text(ICON_MD_INFO " Special Map $%02X Entities",
                  editor->current_map_id());
    }
    ImGui::TextWrapped(
        "%s", DescribeTailMapEntityLimitation(
                  rom::IsNativeSpecialOverworldLayout(
                      editor->overworld().resolved_layout().lyra_layout))
                  .c_str());
    if (editor->overworld().is_loaded()) {
      const auto census =
          CensusTailMapEntities(editor->overworld(), editor->current_map_id());
      {
        gui::StyleColorGuard counts(
            ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextWrapped(
            tr("Entrances %d   Holes %d   Exits %d   Sprites %d   Items %d"),
            census.entrances, census.holes, census.exits, census.sprites,
            census.items);
        ImGui::TextWrapped(
            tr("Sprites: Beginning %d   Pendants %d   Crystals %d"),
            census.sprites_beginning, census.sprites_pendants,
            census.sprites_crystals);
        if (census.holes_merged) {
          ImGui::TextWrapped(
              "%s", tr("Holes are entrance and exit rows flagged as holes. The "
                       "legacy hole table is not counted."));
        }
      }
    }
    ImGui::Separator();
  }

  // Special triggers are tile properties, not entrance entities. Keep their
  // on-demand inspector reachable even when no marker is selected.
  const Rom* rom = editor->rom();
  if (rom != inspected_rom_ ||
      (rom && (rom->data() != inspected_rom_data_ ||
               rom->filename() != inspected_filename_)) ||
      (special_entrances_ &&
       special_entrances_->inspected_map != editor->current_map_id())) {
    special_entrances_.reset();
  }
  if (ImGui::Button(special_entrances_ ? "Refresh special entrances"
                                       : "Inspect special entrances")) {
    special_entrances_ =
        rom ? std::optional<zelda3::SpecialEntranceInspection>(
                  zelda3::InspectSpecialEntrances(*rom, editor->overworld(),
                                                  editor->current_map_id()))
            : std::nullopt;
    inspected_rom_ = rom;
    inspected_rom_data_ = rom ? rom->data() : nullptr;
    inspected_filename_ = rom ? rom->filename() : "";
  }
  if (special_entrances_) {
    const auto& inspection = *special_entrances_;
    if (!inspection.available) {
      ImGui::TextWrapped("%s", inspection.provenance.c_str());
    } else {
      ImGui::Text("%zu matching positions", inspection.matches.size());
      for (size_t i = 0; i < inspection.matches.size(); ++i) {
        const auto& match = inspection.matches[i];
        const auto& row = inspection.rows[match.row_index];
        const int destination = row.destination_area;
        const std::string name =
            destination >= 0
                ? zelda3::Zelda3Labels::GetLabel(
                      "overworld_map", destination,
                      absl::StrFormat("Special area $%02X", destination))
                : "Unresolved destination";
        gui::IdScope match_scope(static_cast<int>(i));
        if (ImGui::Button(absl::StrFormat("%s ($%02X) - tile (%d,%d)", name,
                                          destination, match.world_x,
                                          match.world_y)
                              .c_str())) {
          editor->LocateOverworldTile(match.screen_id, match.world_x,
                                      match.world_y);
        }
      }
      if (ImGui::TreeNode("Technical details and provenance")) {
        ImGui::TextWrapped("%s", inspection.provenance.c_str());
        ImGui::TextWrapped("%s", inspection.limitation.c_str());
        if (inspection.overlay_may_replace_tiles) {
          ImGui::TextWrapped(
              "This area has an overlay; the runtime sampled "
              "tile may depend on overlay state.");
        }
        for (const auto& match : inspection.matches) {
          const auto& row = inspection.rows[match.row_index];
          ImGui::Text(
              "Screen $%02X parent $%02X at (%d,%d): Map16 $%03X, "
              "word $%04X, mask $%03X -> fake exit $%04X "
              "(arrival direction $%04X)",
              match.screen_id, match.parent_area, match.tile_x, match.tile_y,
              match.tile16_id, match.first_word, match.masked_trigger,
              row.destination_marker, row.direction);
        }
        if (ImGui::Button("Copy special entrance details")) {
          std::string details = inspection.provenance + "\n";
          for (const auto& match : inspection.matches) {
            const auto& row = inspection.rows[match.row_index];
            details += absl::StrFormat(
                "screen=$%02X parent=$%02X tile=(%d,%d) map16=$%03X "
                "word=$%04X mask=$%03X marker=$%04X\n",
                match.screen_id, match.parent_area, match.tile_x, match.tile_y,
                match.tile16_id, match.first_word, match.masked_trigger,
                row.destination_marker);
          }
          ImGui::SetClipboardText(details.c_str());
        }
        ImGui::TreePop();
      }
    }
    ImGui::Separator();
  }

  // Entrance creation toolbar: works even when no entity is selected.
  if (editor->overworld().is_loaded()) {
    const auto& entrances = editor->overworld().entrances();
    size_t used_slots = 0;
    for (const auto& ent : entrances) {
      if (!ent.deleted) {
        ++used_slots;
      }
    }
    const bool has_free_slot =
        zelda3::FindFirstAvailableEntranceSlot(entrances).has_value();
    if (ImGui::Button(ICON_MD_ADD_LOCATION " New Entrance")) {
      if (auto* mutator = editor->entity_mutation_service()) {
        const auto [spawn_pos, target_map] = ComputeNewEntranceTarget(*editor);
        auto res = mutator->InsertEntity("entrance", spawn_pos, target_map,
                                         editor->game_state());
        if (res.ok() && res.entity) {
          editor->SetCurrentEntity(res.entity);
          editor->NotifyEntityModified(res.entity);
          pending_open_editor_entity_ = res.entity;
        } else {
          editor->insert_error() = !res.error_message.empty()
                                       ? res.error_message
                                       : std::string(res.status.message());
        }
      }
    }
    ImGui::SameLine();
    if (has_free_slot) {
      ImGui::TextDisabled("%zu / %zu slots", used_slots, entrances.size());
    } else {
      gui::StyleColorGuard warn_guard(ImGuiCol_Text, gui::GetWarningColor());
      ImGui::Text("%zu / %zu slots (full)", used_slots, entrances.size());
    }
    ImGui::Separator();
  }

  auto* active_entity =
      ResolveWorkbenchEntity(*editor, editor->current_entity());
  if (active_entity != editor->current_entity()) {
    editor->SetCurrentEntity(active_entity);
  }
  if (active_entity == nullptr) {
    ImGui::TextDisabled(tr("No entity selected"));
  } else {
    ImGui::Text(tr("Type: %s"),
                GetEntityTypeLabel(active_entity->entity_type_));
    ImGui::Separator();

    DrawNativeEndpointBinding(*editor, active_entity);

    // A door's entrance ID is exact. A return row only identifies a room,
    // which can have several entrances with different player positions.
    if (active_entity->entity_type_ ==
        zelda3::GameEntity::EntityType::kEntrance) {
      const auto& door =
          *static_cast<const zelda3::OverworldEntrance*>(active_entity);
      if (!door.deleted && !door.is_hole_) {
        if (ImGui::Button(
                absl::StrFormat("Interior camera $%02X", door.entrance_id_)
                    .c_str()))
          editor->RequestJumpToEntrance(door.entrance_id_);
        gui::AutoRegisterLastItem("button", "OpenInteriorCamera");
      }
    }

    if (active_entity->entity_type_ == zelda3::GameEntity::EntityType::kExit) {
      auto* exit_ptr = static_cast<zelda3::OverworldExit*>(active_entity);
      if (!exit_ptr->deleted_ && exit_ptr->room_id_ != 0xFFFF &&
          ImGui::Button(
              absl::StrFormat("Open interior $%03X", exit_ptr->room_id_)
                  .c_str()))
        editor->RequestJumpToRoom(exit_ptr->room_id_);
      DrawExitDoorControls(editor, exit_ptr, door_inspector_);
    }

    if (ImGui::Button(ICON_MD_SETTINGS " Open Popup Editor")) {
      pending_open_editor_entity_ = active_entity;
    }
  }

  DrawSpritePickerPanel(*editor, active_entity);

  ImGui::Separator();
  door_inspector_.Draw(*editor);
}

void OverworldEntityWorkbench::SetActiveEntity(zelda3::GameEntity* entity) {
  const auto ctx = CurrentOverworldWindowContext();
  if (ctx) {
    ctx.editor->SetCurrentEntity(ResolveWorkbenchEntity(*ctx.editor, entity));
  }
}

void OverworldEntityWorkbench::OpenEditorFor(zelda3::GameEntity* entity) {
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx || !entity)
    return;

  auto* editor = ctx.editor;
  editing_choice_ =
      EntityChoice::Find(editor->overworld(), editor->game_state(), entity);
  if (!editing_choice_ ||
      !editing_choice_->Resolve(editor->overworld(), editor->game_state()))
    return;
  BindChoiceContext(*editor);
  editor->SetCurrentEntity(entity);
  editing_entity_ = entity;

  switch (entity->entity_type_) {
    case zelda3::GameEntity::EntityType::kExit:
      editor->edit_exit() = *static_cast<zelda3::OverworldExit*>(entity);
      ImGui::OpenPopup(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Exit Editor")
              .c_str());
      break;
    case zelda3::GameEntity::EntityType::kEntrance:
      editor->edit_entrance() =
          *static_cast<zelda3::OverworldEntrance*>(entity);
      ImGui::OpenPopup(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Entrance Editor")
              .c_str());
      break;
    case zelda3::GameEntity::EntityType::kItem:
      editor->edit_item() = *static_cast<zelda3::OverworldItem*>(entity);
      ImGui::OpenPopup(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Item Editor")
              .c_str());
      break;
    case zelda3::GameEntity::EntityType::kSprite:
      editor->edit_sprite() = *static_cast<zelda3::Sprite*>(entity);
      ImGui::OpenPopup(
          gui::MakePopupId(gui::EditorNames::kOverworld, "Sprite Editor")
              .c_str());
      break;
    default:
      break;
  }
}

namespace {
std::string ActiveDescriptor() {
  const auto* project = ContentRegistry::Context::current_project();
  return project ? project->filepath : std::string{};
}

std::string ChoiceLabel(
    const EntityChoice& hit,
    const std::map<int, zelda3::SpriteDirectoryEntry>* catalog = nullptr) {
  using Pool = EntityChoice::Pool;
  switch (hit.pool) {
    case Pool::kSprites: {
      const zelda3::SpriteDirectoryEntry* entry = nullptr;
      if (catalog != nullptr) {
        const auto it = catalog->find(hit.id);
        if (it != catalog->end()) {
          entry = &it->second;
        }
      }
      auto role = OverworldSpriteRole(entry, hit.map, hit.x, hit.y);
      return absl::StrFormat(
          "Sprite $%02X  %s", hit.id,
          role.empty() ? zelda3::GetSpriteLabel(hit.id) : role);
    }
    case Pool::kItems:
      return absl::StrFormat("Item $%02X  %s", hit.id,
                             hit.id < zelda3::kSecretItemNames.size()
                                 ? std::string(zelda3::kSecretItemNames[hit.id])
                                 : std::string{});
    case Pool::kEntrances:
    case Pool::kHoles:
      return absl::StrFormat(
          "%s $%02X  %s",
          hit.layer || hit.pool == Pool::kHoles ? "Hole" : "Entrance", hit.id,
          OverworldEntranceDisplayName(hit.id));
    case Pool::kExits:
      return absl::StrFormat("Exit to $%03X  %s", hit.id,
                             OverworldExitDisplayName(hit.id).value_or("Room"));
  }
  return {};
}
}  // namespace

const std::map<int, zelda3::SpriteDirectoryEntry>*
OverworldEntityWorkbench::EnsureSpriteCatalog() {
  const auto* project = ContentRegistry::Context::current_project();
  std::filesystem::path code_root;
  if (project != nullptr && !project->code_folder.empty()) {
    code_root = project->GetAbsolutePath(project->code_folder);
  }
  if (code_root != sprite_catalog_code_root_) {
    sprite_catalog_code_root_ = code_root.string();
    sprite_catalog_.clear();
    sprite_catalog_stamp_.reset();
    next_catalog_check_ = {};
  }
  const auto now = std::chrono::steady_clock::now();
  if (!code_root.empty() && now >= next_catalog_check_) {
    next_catalog_check_ = now + std::chrono::seconds(2);
    const auto file = code_root / zelda3::kProjectSpriteCatalogPath;
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(file, ec);
    if (ec) {
      sprite_catalog_.clear();
      sprite_catalog_stamp_.reset();
    } else if (stamp != sprite_catalog_stamp_) {
      sprite_catalog_.clear();
      auto loaded = zelda3::LoadProjectSpriteCatalog(file);
      if (loaded.ok()) {
        sprite_catalog_stamp_ = stamp;
        sprite_catalog_ = std::move(*loaded);
      }
    }
  }
  return sprite_catalog_.empty() ? nullptr : &sprite_catalog_;
}

const zelda3::SpriteDirectoryEntry*
OverworldEntityWorkbench::LookupSpriteCatalogEntry(int sprite_id) {
  const auto* catalog = EnsureSpriteCatalog();
  if (!catalog) {
    return nullptr;
  }
  const auto it = catalog->find(sprite_id);
  return it != catalog->end() ? &it->second : nullptr;
}

void OverworldEntityWorkbench::BindChoiceContext(
    const OverworldEditor& editor) {
  choice_editor_ = &editor;
  choice_rom_ = editor.rom();
  choice_project_ = ActiveDescriptor();
  choice_phase_ = editor.game_state();
}

bool OverworldEntityWorkbench::ChoiceContextCurrent(
    const OverworldEditor& editor) const {
  return choice_editor_ == &editor && choice_rom_ == editor.rom() &&
         choice_phase_ == editor.game_state() &&
         choice_project_ == ActiveDescriptor();
}

void OverworldEntityWorkbench::OpenContextMenuFor(
    const std::vector<zelda3::GameEntity*>& hits) {
  auto* editor = CurrentOverworldEditor();
  if (!editor || hits.empty() ||
      ImGui::IsPopupOpen(
          nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
    return;
  BindChoiceContext(*editor);
  choices_.clear();
  context_choice_.reset();
  for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
    auto hit = EntityChoice::Find(editor->overworld(), choice_phase_, *it);
    if (hit && hit->Resolve(editor->overworld(), choice_phase_) &&
        editor->IsEntityVisible(*it) &&
        std::find(choices_.begin(), choices_.end(), *hit) == choices_.end())
      choices_.push_back(*hit);
  }
  if (choices_.empty())
    return;
  if (choices_.size() == 1)
    context_choice_ = choices_.front();
  ImGui::OpenPopup(kContextMenuPopupId);
}

void OverworldEntityWorkbench::RefreshSpritePicker(
    OverworldEditor& editor, const EntityMutationService& mutator, int map_id,
    const zelda3::Sprite* outgoing, SpritePickerModel& model,
    SpriteTableState& table, PickerSlot& slot) {
  const int phase = editor.game_state();
  uint64_t roster_hash = 1469598103934665603ull;
  const auto mix = [&](uint64_t value) {
    roster_hash = (roster_hash ^ value) * 1099511628211ull;
  };
  // The first occurrence drives Locate. A move within one map or a change
  // to its parent's graphics can invalidate the picker without changing IDs.
  // Same parent/graphics resolution as the canvas outline's cache.
  const SpriteParentContext parent = mutator.ResolveSpriteParent(map_id, phase);
  mix(parent.valid ? 1u : 0u);
  mix(static_cast<uint64_t>(parent.parent_id));
  mix(parent.spr_gfx);
  mix(parent.blockset_sig);
  if (const auto* live = editor.overworld().mutable_sprites(phase)) {
    for (const auto& sprite : *live) {
      if (sprite.map_id() == map_id) {
        mix(sprite.deleted() ? 0x100u : sprite.id());
        mix(sprite.x());
        mix(sprite.y());
      }
    }
  }
  if (!model.valid || outgoing != slot.outgoing || map_id != slot.map_id ||
      phase != slot.phase || roster_hash != slot.roster_hash) {
    model = mutator.BuildSpritePickerModel(map_id, phase, outgoing);
    slot = {outgoing, map_id, phase, roster_hash};
  }
  auto* editor_ptr = &editor;
  table.locate = [editor_ptr, map_id](const SpriteHereEntry& entry) {
    const auto target =
        SpriteLocateTargetFor(map_id, entry.first_x, entry.first_y);
    editor_ptr->LocateOverworldTile(target.screen_map, target.tile_x,
                                    target.tile_y);
  };
  table.draw_thumbnail = [this, editor_ptr, map_id](int id, float size) {
    return DrawPickerThumbnail(*editor_ptr, map_id, id, size);
  };
}

SpriteThumbChoice ChooseSpriteThumbLayout(int sprite_id, bool oracle_compatible,
                                          std::string_view hack_name,
                                          std::optional<uint16_t> map_id) {
  SpriteThumbChoice choice;
  if (!oracle_compatible || sprite_id < 0 || sprite_id > 0xFF) {
    return choice;  // Vanilla controls: layout == nullptr, vanilla art.
  }
  // Overworld table, not the dungeon one: $39 Zora Baby stays vanilla here.
  if (const auto* layout = zelda3::SpriteOamRegistry::GetProjectPreview(
          static_cast<uint8_t>(sprite_id), hack_name,
          {zelda3::SpritePreviewScope::kOverworld, std::nullopt, map_id})) {
    if (layout->unavailable_reason) {
      choice.source = SpriteThumbSource::kUnavailable;
      choice.reason = absl::StrFormat("Preview unavailable: %s. %s",
                                      layout->name, layout->unavailable_reason);
      return choice;
    }
    choice.source = SpriteThumbSource::kOverride;
    choice.layout = layout;
  }
  return choice;
}

bool OverworldEntityWorkbench::DrawPickerThumbnail(OverworldEditor& editor,
                                                   int map_id, int sprite_id,
                                                   float size) {
  if (sprite_id < 0 || sprite_id > 0xFF || size <= 0.0f) {
    return false;
  }
  const auto* map = editor.overworld().overworld_map(map_id);
  if (map == nullptr || map->current_graphics().empty()) {
    return false;  // Caller reserves the slot; nothing is drawn.
  }
  const gfx::SnesPalette& palette = map->current_palette();

  // Project context for Oracle OAM overrides; vanilla projects are untouched.
  const auto* project = editor.project();
  const bool oracle = project != nullptr && project->IsOracleCompatible();
  std::string hack_name;
  if (oracle) {
    hack_name = project->hack_manifest.hack_name();
    std::string lower = hack_name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    if (lower.find("oracle") == std::string::npos) {
      // Compatible via progression state: use the registry's Oracle name.
      hack_name = "Oracle of Secrets";
    }
  }
  const bool context_changed =
      oracle ? sprite_resources_.SetContext(
                   project->filepath,
                   project->GetAbsolutePath(project->assets_folder), hack_name,
                   project->GetAbsolutePath(project->code_folder))
             : sprite_resources_.SetContext({}, {}, {});
  if (context_changed) {
    thumb_cache_.clear();  // Different project or hack: nothing carries over.
  }
  auto* game_data = editor.game_data();
  const SpriteThumbChoice choice = ChooseSpriteThumbLayout(
      sprite_id, oracle, hack_name, static_cast<uint16_t>(map_id));
  const uint64_t revision =
      choice.layout ? choice.layout->SheetRevision(game_data) : 0;
  const uint64_t key = thumb_keys_.ContextKey(
      map_id, static_cast<uint64_t>(ImGui::GetFrameCount()),
      map->current_graphics(), [&palette] {
        std::vector<uint16_t> words;
        words.reserve(palette.size());
        for (size_t i = 0; i < palette.size(); ++i) {
          words.push_back(palette[i].snes());
        }
        return words;
      });
  if (!thumb_key_valid_ || key != thumb_key_) {
    thumb_cache_.clear();  // Map, sheets or palette changed: redraw lazily.
    thumb_key_ = key;
    thumb_key_valid_ = true;
  }
  auto it = thumb_cache_.find(sprite_id);
  if (it != thumb_cache_.end() && it->second.revision != revision) {
    thumb_cache_.erase(it);  // Layout art appeared or vanished.
    it = thumb_cache_.end();
  }
  if (it == thumb_cache_.end()) {
    SpriteThumb thumb;
    thumb.revision = revision;
    zelda3::Sprite sprite;
    sprite.set_id(static_cast<uint8_t>(sprite_id));
    const auto& gfx = map->current_graphics();
    std::span<const uint8_t> resource;
    const bool layout_needs_art =
        choice.layout != nullptr && choice.layout->NeedsArt();
    if (layout_needs_art) {
      resource = sprite_resources_.GetGraphics(choice.layout, game_data);
    }
    zelda3::SpritePreviewImage image;
    if (choice.source == SpriteThumbSource::kUnavailable) {
      image.status = zelda3::SpritePreviewStatus::kMissingResource;
      image.reason = choice.reason;
    } else if (layout_needs_art && resource.empty()) {
      image.status = zelda3::SpritePreviewStatus::kMissingResource;
      image.reason =
          "Preview unavailable: this Oracle sprite's art resource is missing "
          "from the project.";
    } else {
      // A vanilla choice carries no project layout, so use the game's own pose.
      const auto* layout =
          choice.layout ? choice.layout
                        : zelda3::SpriteOamRegistry::ResolvePreviewLayout(
                              static_cast<uint8_t>(sprite_id), {},
                              zelda3::SpritePreviewScope::kOverworld);
      image = zelda3::RenderSpritePreview(
          sprite, std::span<const uint8_t>(gfx.data(), gfx.size()), layout,
          resource);
      if (image.status != zelda3::SpritePreviewStatus::kOk &&
          image.reason.empty()) {
        image.reason = "Preview unavailable for this sprite.";
      }
    }
    thumb.status = image.status;
    thumb.reason = std::move(image.reason);
    thumb.width = image.width;
    thumb.height = image.height;
    thumb.indices = std::move(image.indices);
    if (thumb.status == zelda3::SpritePreviewStatus::kOk) {
      const uint8_t max_index =
          *std::max_element(thumb.indices.begin(), thumb.indices.end());
      if (max_index >= palette.size()) {
        thumb.status = zelda3::SpritePreviewStatus::kMissingResource;
        thumb.reason = "This area's palette has no sprite colors loaded";
        thumb.indices.clear();
      }
    }
    it = thumb_cache_.emplace(sprite_id, std::move(thumb)).first;
  }
  const SpriteThumb& thumb = it->second;

  const ImVec2 min = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(size, size));
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const ImVec2 max(min.x + size, min.y + size);
  if (thumb.status != zelda3::SpritePreviewStatus::kOk) {
    // Obvious "no art": warning-colored tinted slot with a slash, never a
    // blank cell. The explanation is a tooltip (see entity.cc, which defers
    // its row tooltip while the pointer is over this slot).
    const ImU32 warn = ImGui::ColorConvertFloat4ToU32(gui::GetWarningColor());
    draw->AddRectFilled(min, max, (warn & 0x00FFFFFFu) | 0x30000000u, 2.0f);
    draw->AddRect(min, max, warn, 2.0f, 1.5f);
    const float inset = size * 0.2f;
    draw->AddLine(ImVec2(min.x + inset, max.y - inset),
                  ImVec2(max.x - inset, min.y + inset), warn, 2.0f);
    if (ImGui::IsMouseHoveringRect(min, max) && !thumb.reason.empty()) {
      ImGui::SetTooltip("%s", thumb.reason.c_str());
    }
    return true;
  }
  const float scale = std::min(size / static_cast<float>(thumb.width),
                               size / static_cast<float>(thumb.height));
  const float draw_w = thumb.width * scale;
  const float draw_h = thumb.height * scale;
  const float ox = min.x + (size - draw_w) * 0.5f;
  const float oy = min.y + (size - draw_h) * 0.5f;
  const auto cgram = zelda3::SpriteCgramFromPalette(palette);
  for (int y = 0; y < thumb.height; ++y) {
    int x = 0;
    while (x < thumb.width) {
      const size_t row = static_cast<size_t>(y) * thumb.width;
      const uint8_t index = thumb.indices[row + x];
      if (index == 0) {
        ++x;
        continue;
      }
      int run = 1;
      while (x + run < thumb.width && thumb.indices[row + x + run] == index) {
        ++run;
      }
      const SDL_Color c = cgram[index];
      draw->AddRectFilled(ImVec2(ox + x * scale, oy + y * scale),
                          ImVec2(ox + (x + run) * scale, oy + (y + 1) * scale),
                          // yaze-lint: allow-color: Source pixels.
                          IM_COL32(c.r, c.g, c.b, 255));
      x += run;
    }
  }
  return true;
}

void OverworldEntityWorkbench::DrawSpriteBrowser() {
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx || !ctx.editor || !ctx.editor->overworld().is_loaded()) {
    ImGui::TextDisabled("Open a ROM to browse overworld sprites");
    return;
  }
  DrawSpritePickerPanel(*ctx.editor, ctx.editor->current_entity(),
                        /*standalone=*/true);
}

void OverworldSpriteBrowser::Draw(bool* /*p_open*/) {
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx || !ctx.editor) {
    ImGui::TextDisabled("Open a ROM to browse overworld sprites");
    return;
  }
  if (auto* workbench = ctx.editor->GetWorkbench()) {
    workbench->DrawSpriteBrowser();
  }
}

void OverworldEntityWorkbench::DrawSpritePickerPanel(
    OverworldEditor& editor, zelda3::GameEntity* active_entity,
    bool standalone) {
  auto* mutator = editor.entity_mutation_service();
  if (!mutator || !editor.overworld().is_loaded()) {
    return;
  }
  zelda3::Sprite* selected = nullptr;
  if (active_entity &&
      active_entity->entity_type_ == zelda3::GameEntity::EntityType::kSprite) {
    selected = static_cast<zelda3::Sprite*>(active_entity);
  }
  int map_id = editor.current_map_id();
  if (selected) {
    map_id = selected->map_id();
  } else if (const auto* map = editor.overworld().overworld_map(map_id)) {
    const int parent = map->parent();
    if (parent >= 0 && parent < zelda3::kExpandedMapCount) {
      map_id = parent;
    }
  }
  if (!standalone) {
    ImGui::Separator();
    if (!ImGui::CollapsingHeader(ICON_MD_PETS " Sprites",
                                 ImGuiTreeNodeFlags_DefaultOpen)) {
      return;
    }
    ImGui::TextDisabled("Dock the full list: Window > Overworld > Sprites");
  }
  RefreshSpritePicker(editor, *mutator, map_id, selected, panel_picker_,
                      panel_table_, panel_picker_slot_);
  panel_table_.sprite_catalog = EnsureSpriteCatalog();
  panel_table_.picker = panel_picker_.valid ? &panel_picker_ : nullptr;
  if (!panel_table_.picker) {
    ImGui::TextDisabled("Sprite roster unavailable for this map");
    return;
  }
  if (selected) {
    panel_selected_id_ = selected->id();
    const auto* entry = LookupSpriteCatalogEntry(selected->id());
    const auto role = OverworldSpriteRole(entry, selected->map_id(),
                                          selected->x_, selected->y_);
    ImGui::TextWrapped("Replace %s",
                       role.empty() ? selected->name().c_str() : role.c_str());
    const auto warning = mutator->FormatSpritePlacementWarning(
        selected->map_id(), editor.game_state(), selected->id(), selected);
    if (!warning.empty()) {
      gui::StyleColorGuard warn_text(ImGuiCol_Text, gui::GetWarningColor());
      ImGui::TextWrapped(ICON_MD_WARNING " %s", warning.c_str());
    }
  } else {
    ImGui::TextDisabled("Select a sprite on the canvas to replace it");
  }
  // Fill whatever the window has left (never a fixed 320px that scrolls off
  // a 400x300 float); keep a floor so rows stay visible in the embedded view.
  const float list_floor = standalone ? 120.0f : 240.0f;
  const float list_height =
      std::max(ImGui::GetContentRegionAvail().y, list_floor);
  if (ImGui::BeginChild("##OverworldSpritePickerPanel", ImVec2(0, list_height),
                        ImGuiChildFlags_Borders)) {
    DrawSpriteTable(
        [&editor, selected](int id) {
          if (!selected || id < 0 || id > 0xFF) {
            return;
          }
          zelda3::Sprite draft = *selected;
          draft.set_id(static_cast<uint8_t>(id));
          draft.UpdateMapProperties(draft.map_id(), nullptr);
          const auto status = editor.ApplySpriteEdit(selected, draft);
          if (!status.ok()) {
            editor.insert_error() = std::string(status.message());
          } else {
            editor.NotifyEntityModified(selected);
          }
        },
        panel_selected_id_, &panel_table_);
  }
  ImGui::EndChild();
}

void OverworldEntityWorkbench::DrawPopups() {
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx)
    return;

  auto* editor = ctx.editor;
  if (pending_open_editor_entity_ != nullptr) {
    auto* target = pending_open_editor_entity_;
    pending_open_editor_entity_ = nullptr;
    OpenEditorFor(target);
  }
  if (!editor->insert_error().empty() &&
      !ImGui::IsPopupOpen("Entity Edit Error") &&
      !ImGui::IsPopupOpen("Entity Insert Error")) {
    ImGui::OpenPopup("Entity Edit Error");
  }
  if (editing_choice_) {
    editing_entity_ =
        ChoiceContextCurrent(*editor)
            ? editing_choice_->Resolve(editor->overworld(), choice_phase_)
            : nullptr;
    if (!editor->IsEntityVisible(editing_entity_)) {
      editing_entity_ = nullptr;
      editing_choice_.reset();
      editor->insert_error() =
          "The entity changed. Close the draft and select it again.";
    }
  }
  auto* editing_entity = editing_entity_;

  zelda3::GameEntity* entity_to_edit = nullptr;
  if (ImGui::IsPopupOpen(kContextMenuPopupId))
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(0, 0), ImVec2(ImGui::GetMainViewport()->WorkSize.x * 0.9f,
                             ImGui::GetTextLineHeightWithSpacing() * 13));
  if (ImGui::BeginPopup(kContextMenuPopupId)) {
    auto& world = editor->overworld();
    const bool fresh =
        ChoiceContextCurrent(*editor) &&
        std::all_of(choices_.begin(), choices_.end(), [&](const auto& hit) {
          return editor->IsEntityVisible(hit.Resolve(world, choice_phase_));
        });
    if (!fresh || choices_.empty()) {
      ImGui::CloseCurrentPopup();
    } else if (!context_choice_) {
      ImGui::TextDisabled("Choose an entity (%d)",
                          static_cast<int>(choices_.size()));
      ImGui::Separator();
      const auto* catalog = EnsureSpriteCatalog();
      for (size_t i = 0; i < choices_.size(); ++i) {
        const auto& hit = choices_[i];
        ImGui::PushID(static_cast<int>(i));
        const auto label =
            absl::StrFormat("%s  ·  #%d", ChoiceLabel(hit, catalog), hit.row);
        if (ImGui::Selectable(label.c_str(), false,
                              ImGuiSelectableFlags_NoAutoClosePopups))
          context_choice_ = hit;
        ImGui::PopID();
      }
    } else {
      auto* target = context_choice_->Resolve(world, choice_phase_);
      if (editor->current_entity() != target)
        editor->SetCurrentEntity(target);
      ImGui::TextUnformatted(
          ChoiceLabel(*context_choice_, EnsureSpriteCatalog()).c_str());
      ImGui::Separator();
      entity_to_edit = DrawEntityContextMenu();
      editing_entity = editing_entity_;
      if (choices_.size() > 1 &&
          ImGui::Selectable("Back to entities", false,
                            ImGuiSelectableFlags_NoAutoClosePopups))
        context_choice_.reset();
    }
    ImGui::EndPopup();
  }
  if (entity_to_edit) {
    OpenEditorFor(entity_to_edit);
  }

  if (ImGui::BeginPopupModal("Entity Insert Error", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextWrapped("%s", editor->insert_error().c_str());
    ImGui::Spacing();
    if (ImGui::Button(tr("OK"), ImVec2(120.0f, 0.0f))) {
      editor->insert_error().clear();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  if (DrawExitEditorPopup(editor->edit_exit(), &exit_popup_state_,
                          &editor->overworld())) {
    if (editing_entity &&
        editing_entity->entity_type_ == zelda3::GameEntity::EntityType::kExit) {
      const auto status = editor->ApplyExitEdit(
          static_cast<zelda3::OverworldExit*>(editing_entity),
          editor->edit_exit());
      if (!status.ok()) {
        editor->insert_error() = std::string(status.message());
        ImGui::OpenPopup("Entity Edit Error");
      }
    }
  }
  const bool holes_merged =
      editor->overworld().holes_merged_with_entrances() ||
      (editor->rom() && zelda3::DetectOverworldRomProfile(*editor->rom())
                            .holes_merged_with_entrances);
  const char* hole_lock_reason =
      holes_merged ? "Managed by expanded entrance table" : nullptr;
  if (DrawOverworldEntrancePopup(editor->edit_entrance(), !holes_merged,
                                 hole_lock_reason)) {
    if (editing_entity && editing_entity->entity_type_ ==
                              zelda3::GameEntity::EntityType::kEntrance) {
      auto* entrance_ptr =
          static_cast<zelda3::OverworldEntrance*>(editing_entity);
      const auto status =
          editor->ApplyEntranceEdit(entrance_ptr, editor->edit_entrance());
      if (!status.ok()) {
        editor->insert_error() = std::string(status.message());
        ImGui::OpenPopup("Entity Edit Error");
      } else if (entrance_ptr->deleted) {
        const auto& saved = editor->edit_entrance();
        auto* active_pool = saved.is_hole_
                                ? editor->overworld().mutable_holes()
                                : editor->overworld().mutable_entrances();
        editing_entity_ = nullptr;
        if (active_pool) {
          for (auto& candidate : *active_pool) {
            if (!candidate.deleted && candidate.map_id_ == saved.map_id_ &&
                candidate.entrance_id_ == saved.entrance_id_ &&
                candidate.x_ == saved.x_ && candidate.y_ == saved.y_ &&
                candidate.is_hole_ == saved.is_hole_) {
              editing_entity_ = &candidate;
              break;
            }
          }
        }
      }
    }
  }
  if (DrawItemEditorPopup(editor->edit_item())) {
    if (editing_entity &&
        editing_entity->entity_type_ == zelda3::GameEntity::EntityType::kItem) {
      const auto status = editor->ApplyItemEdit(
          static_cast<zelda3::OverworldItem*>(editing_entity),
          editor->edit_item());
      if (!status.ok()) {
        editor->insert_error() = std::string(status.message());
        ImGui::OpenPopup("Entity Edit Error");
      } else if (editor->edit_item().deleted) {
        // Erase invalidated the local pointer as well as the popup target.
        editing_entity = nullptr;
        editing_entity_ = nullptr;
        editing_choice_.reset();
      }
    }
  }
  if (editing_entity &&
      editing_entity->entity_type_ == zelda3::GameEntity::EntityType::kSprite) {
    // The live sprite being replaced: its occurrence (not its id) leaves the
    // prospective roster, so duplicates elsewhere on the map still count.
    const auto* outgoing = static_cast<const zelda3::Sprite*>(editing_entity);
    if (auto* mutator = editor->entity_mutation_service()) {
      sprite_popup_state_.placement_warning =
          mutator->FormatSpritePlacementWarning(
              editor->edit_sprite().map_id(), editor->game_state(),
              editor->edit_sprite().id(), outgoing);
      RefreshSpritePicker(*editor, *mutator, editor->edit_sprite().map_id(),
                          outgoing, sprite_popup_state_.picker,
                          sprite_popup_state_.table, popup_picker_slot_);
    } else {
      sprite_popup_state_.placement_warning.clear();
      sprite_popup_state_.picker = SpritePickerModel{};
    }
  } else {
    sprite_popup_state_.placement_warning.clear();
    sprite_popup_state_.picker = SpritePickerModel{};
    popup_picker_slot_ = {};
  }
  const auto* sprite_catalog = EnsureSpriteCatalog();
  sprite_popup_state_.sprite_catalog = sprite_catalog;
  sprite_popup_state_.table.sprite_catalog = sprite_catalog;
  if (DrawSpriteEditorPopup(editor->edit_sprite(), &sprite_popup_state_)) {
    if (editing_entity && editing_entity->entity_type_ ==
                              zelda3::GameEntity::EntityType::kSprite) {
      const auto status = editor->ApplySpriteEdit(
          static_cast<zelda3::Sprite*>(editing_entity), editor->edit_sprite());
      if (!status.ok()) {
        editor->insert_error() = std::string(status.message());
        ImGui::OpenPopup("Entity Edit Error");
      } else {
        editor->NotifyEntityModified(editing_entity);
        if (!editor->edit_sprite().deleted() &&
            !sprite_popup_state_.placement_warning.empty()) {
          if (auto* toasts = ContentRegistry::Context::toast_manager()) {
            toasts->Show(sprite_popup_state_.placement_warning,
                         ToastType::kWarning);
          }
        }
      }
    }
  }

  if (ImGui::BeginPopupModal("Entity Edit Error", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextWrapped("%s", editor->insert_error().c_str());
    if (ImGui::Button(tr("OK"))) {
      editor->insert_error().clear();
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  const bool exit_popup_open = ImGui::IsPopupOpen(
      gui::MakePopupId(gui::EditorNames::kOverworld, "Exit Editor").c_str());
  const bool entrance_popup_open = ImGui::IsPopupOpen(
      gui::MakePopupId(gui::EditorNames::kOverworld, "Entrance Editor")
          .c_str());
  const bool item_popup_open = ImGui::IsPopupOpen(
      gui::MakePopupId(gui::EditorNames::kOverworld, "Item Editor").c_str());
  const bool sprite_popup_open = ImGui::IsPopupOpen(
      gui::MakePopupId(gui::EditorNames::kOverworld, "Sprite Editor").c_str());
  if (!exit_popup_open && !entrance_popup_open && !item_popup_open &&
      !sprite_popup_open) {
    editing_entity_ = nullptr;
    editing_choice_.reset();
  }
}

void OverworldEntityWorkbench::ProcessPendingInsertion(
    EntityMutationService* mutation_service) {
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx || !mutation_service)
    return;

  auto* editor = ctx.editor;
  auto request = editor->TakePendingEntityInsertion();
  if (!request)
    return;

  auto res = mutation_service->InsertEntity(request->type, request->target,
                                            request->item_id);

  if (res.ok()) {
    OpenEditorFor(res.entity);
    editor->NotifyEntityModified(res.entity);
    if (res.has_warning()) {
      if (auto* toasts = ContentRegistry::Context::toast_manager()) {
        toasts->Show(res.warning_message, ToastType::kWarning);
      }
    }
  } else {
    editor->insert_error() = res.error_message;
    ImGui::OpenPopup("Entity Insert Error");
  }
}

absl::Status OverworldEditor::DeletePickedEntity(zelda3::GameEntity* target,
                                                 int phase) {
  if (!target || target != current_entity_ || phase != game_state() || !rom_ ||
      !entity_mutation_service_ || is_lyra_preview() || is_dragging_entity_) {
    return absl::FailedPreconditionError("Select a current editable entity.");
  }
  const auto hit = EntityChoice::Find(overworld_, phase, target);
  if (!hit || hit->Resolve(overworld_, phase) != target ||
      !IsEntityVisible(target)) {
    return absl::FailedPreconditionError("The selected row has changed.");
  }

  using Pool = EntityChoice::Pool;
  auto& service = *entity_mutation_service_;
  switch (hit->pool) {
    case Pool::kSprites:
      RETURN_IF_ERROR(
          service.DeleteSprite(static_cast<zelda3::Sprite*>(target), phase)
              .status);
      break;
    case Pool::kEntrances:
    case Pool::kHoles:
      RETURN_IF_ERROR(
          service
              .DeleteEntrance(static_cast<zelda3::OverworldEntrance*>(target))
              .status);
      break;
    case Pool::kExits:
      RETURN_IF_ERROR(
          service.DeleteExit(static_cast<zelda3::OverworldExit*>(target))
              .status);
      break;
    case Pool::kItems: {
      // Two stacked items can have identical serialized identity. Erase the
      // revalidated row, never the first item with matching properties.
      auto before = CaptureItemUndoSnapshot();
      auto* rows = overworld_.mutable_all_items();
      SetCurrentEntity(nullptr);
      rows->erase(rows->begin() + hit->row);
      PushItemUndoAction(std::move(before), "Delete overworld item");
      break;
    }
  }
  SetCurrentEntity(nullptr);
  dragged_entity_ = nullptr;
  dragged_entity_free_movement_ = false;
  editing_target_.reset();
  drag_item_snapshot_.reset();
  if (entity_renderer_) {
    entity_renderer_->SetSelectedEntity(nullptr);
    entity_renderer_->ResetHoveredEntity();
    entity_renderer_->ClearDoorOverlayDrag();
  }
  NotifyEntityModified(nullptr);
  return absl::OkStatus();
}

zelda3::GameEntity* OverworldEntityWorkbench::DrawEntityContextMenu() {
  const auto ctx = CurrentOverworldWindowContext();
  if (!ctx)
    return nullptr;

  auto* editor = ctx.editor;
  auto* active_entity = editor->current_entity();
  if (!active_entity)
    return nullptr;

  zelda3::GameEntity* entity_to_edit = nullptr;
  std::vector<gui::MenuItemSpec> items;
  items.emplace_back(
      "Edit Properties...", ICON_MD_EDIT,
      [&entity_to_edit, active_entity]() { entity_to_edit = active_entity; });

  items.emplace_back("Delete", ICON_MD_DELETE, [this, editor, active_entity]() {
    if (!context_choice_ || !ChoiceContextCurrent(*editor) ||
        context_choice_->Resolve(editor->overworld(), choice_phase_) !=
            active_entity) {
      editor->insert_error() =
          "The selection changed. Choose the entity again.";
      return;
    }
    const auto status =
        editor->DeletePickedEntity(active_entity, choice_phase_);
    if (!status.ok()) {
      editor->insert_error() = std::string(status.message());
      return;
    }
    choices_.clear();
    context_choice_.reset();
    pending_open_editor_entity_ = nullptr;
    editing_choice_.reset();
    editing_entity_ = nullptr;
  });

  if (active_entity->entity_type_ == zelda3::GameEntity::EntityType::kExit) {
    auto* exit = static_cast<zelda3::OverworldExit*>(active_entity);
    const auto* records = editor->overworld().mutable_exits();
    if (!editor->is_lyra_preview() && records &&
        FindRecordRow(*records, exit).has_value() && !exit->deleted_ &&
        !exit->is_hole_ && exit->room_id_ != 0xFFFF &&
        !exit->authoring_placement_id.has_value()) {
      if (ImGui::BeginMenu(tr("Door drawing"))) {
        DrawExitDoorControls(editor, exit, door_inspector_);
        ImGui::EndMenu();
      } else {
        gui::AutoRegisterLastItem("menu", "ExitDoorDrawing");
      }
    }
    items.emplace_back("Jump to Room", ICON_MD_LINK, [editor, exit]() {
      editor->RequestJumpToRoom(exit->room_id_);
    });
  } else if (active_entity->entity_type_ ==
             zelda3::GameEntity::EntityType::kEntrance) {
    auto* entrance = static_cast<zelda3::OverworldEntrance*>(active_entity);
    if (!entrance->deleted && !entrance->is_hole_) {
      const int id = entrance->entrance_id_;
      gui::RenderMenuItem(gui::MenuItemSpec(
          absl::StrFormat("Interior camera $%02X", id), ICON_MD_LINK,
          [editor, id]() { editor->RequestJumpToEntrance(id); }));
      gui::AutoRegisterLastItem("menu", "EntranceInteriorCamera");
      // An entrance and a return are separate records. Offer nearby doors
      // explicitly by room, never move one as a side effect of moving Link.
      auto& world = editor->overworld();
      auto* exits = world.mutable_exits();
      if (exits && !editor->is_lyra_preview()) {
        for (auto& row : *exits) {
          if (row.deleted_ || row.is_hole_ || row.room_id_ == 0xFFFF ||
              row.authoring_placement_id.has_value() ||
              std::abs(int(row.x_) - int(entrance->x_)) > 24 ||
              std::abs(int(row.y_) - int(entrance->y_)) > 24)
            continue;
          const auto geom = zelda3::DecodeExitDoorOverlay(row, &world);
          if (geom.parent_map_id != entrance->map_id_ ||
              geom.style != zelda3::ExitDoorOverlayStyle::kPalace)
            continue;
          const auto label =
              absl::StrFormat("Exit animation · room $%03X", row.room_id_);
          ImGui::PushID(&row);
          if (ImGui::BeginMenu(label.c_str())) {
            DrawExitDoorControls(editor, &row, door_inspector_);
            ImGui::EndMenu();
          }
          ImGui::PopID();
        }
      }
    } else if (!entrance->deleted) {
      items.emplace_back(
          "Jump to Entrance", ICON_MD_LINK, [editor, entrance]() {
            editor->RequestJumpToEntrance(entrance->entrance_id_);
          });
    }
    items.emplace_back(
        "Add Entrance", ICON_MD_ADD, [editor, entrance, &entity_to_edit]() {
          if (auto* mutator = editor->entity_mutation_service()) {
            auto res = mutator->InsertEntity(
                "entrance",
                ImVec2(static_cast<float>(entrance->x_) + 16.0f,
                       static_cast<float>(entrance->y_)),
                entrance->map_id_, editor->game_state());
            if (res.ok()) {
              editor->NotifyEntityModified(res.entity);
              entity_to_edit = res.entity;
            } else {
              editor->insert_error() = !res.error_message.empty()
                                           ? res.error_message
                                           : std::string(res.status.message());
            }
          }
        });
  }
  gui::RenderMenuItems(items);
  return entity_to_edit;
}

REGISTER_PANEL(OverworldEntityWorkbench);
REGISTER_PANEL(OverworldSpriteBrowser);

}  // namespace editor
}  // namespace yaze
