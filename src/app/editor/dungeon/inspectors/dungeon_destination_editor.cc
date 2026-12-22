#include "app/editor/dungeon/inspectors/dungeon_destination_editor.h"

#include <algorithm>
#include <cstdint>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_viewer.h"
#include "app/editor/dungeon/dungeon_project_labels.h"
#include "app/editor/dungeon/dungeon_room_edit.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/input.h"
#include "app/gui/core/style_guard.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/room_census.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_links.h"

namespace yaze::editor {

namespace {

// Persist the last explicit lookup in this inspector's ImGui storage.
enum StairLookupStatus {
  kNotInspected,
  kSlotFound,
  kNoTrigger,
  kCustomOverride,
  kStaleMapping,
  kUnreadableLayout,
};

// Fingerprint the authored inputs to the vanilla stair resolver. Rendering,
// palette refreshes, and destination header writes must not invalidate a
// selected stair's mapping; object/door/layout changes can.
uint64_t StairLookupSourceFingerprint(const zelda3::Room& room, bool blocked) {
  uint64_t hash = 1469598103934665603ULL;
  const auto mix = [&](uint64_t value) {
    hash ^= value;
    hash *= 1099511628211ULL;
  };
  mix(reinterpret_cast<uintptr_t>(room.rom()));
  mix(static_cast<uint64_t>(room.id()));
  mix(core::FeatureFlags::get().kEnableCustomObjects);
  mix(zelda3::CustomObjectManager::Get().asset_generation());
  const auto metadata = room.CaptureMetadataSnapshot();
  mix(metadata.blockset);
  mix(metadata.layout);
  mix(metadata.floor1);
  mix(metadata.floor2);
  mix(static_cast<uint8_t>(metadata.bg2));
  mix(metadata.layer2_mode);
  mix(metadata.layer_merging.ID);
  mix(static_cast<uint8_t>(metadata.collision));
  mix(static_cast<uint8_t>(metadata.effect));
  mix(static_cast<uint8_t>(metadata.tag1));
  mix(static_cast<uint8_t>(metadata.tag2));
  // Only the selected footprint matters. Painting a distant override must
  // neither invalidate the row nor force a scan of all 4096 cells per frame.
  mix(blocked);
  const auto mix_objects = [&](const std::vector<zelda3::RoomObject>& objects) {
    mix(objects.size());
    for (const auto& object : objects) {
      mix(static_cast<uint16_t>(object.id_));
      mix(object.x());
      mix(object.y());
      mix(object.size());
      mix(object.GetLayerValue());
      mix(static_cast<uint64_t>(object.options()));
      mix(object.block_behavior_layer());
      mix(object.torch_reserved_bit());
      mix(object.lit_);
    }
  };
  mix_objects(room.GetLayout().GetObjects());
  mix_objects(room.GetTileObjects());
  mix(room.GetDoors().size());
  for (const auto& door : room.GetDoors()) {
    mix(door.position);
    mix(static_cast<uint8_t>(door.direction));
    mix(static_cast<uint8_t>(door.type));
    mix(door.byte1);
    mix(door.byte2);
  }
  // ComposeYazeRoomTilemaps supplies the resolver's basic attribute pass.
  // Only tile number and flip bits influence that pass; palette and priority
  // bits can change during harmless presentation refreshes.
  const auto mix_tilemap = [&](const gfx::BackgroundBuffer& layout,
                               const gfx::BackgroundBuffer& objects) {
    const auto& layout_words = layout.buffer();
    const auto& object_words = objects.buffer();
    for (size_t i = 0; i < zelda3::kRoomTilemapWords; ++i) {
      const uint16_t object_word =
          i < object_words.size() ? object_words[i] : 0;
      const uint16_t layout_word =
          i < layout_words.size() ? layout_words[i] : 0;
      mix((object_word != 0 ? object_word : layout_word) & 0xC3FF);
    }
  };
  mix_tilemap(room.bg1_buffer(), room.object_bg1_buffer());
  mix_tilemap(room.bg2_buffer(), room.object_bg2_buffer());
  return hash;
}

}  // namespace

void DrawDungeonDestinationEditor(DungeonCanvasViewer& viewer,
                                  DestinationView view) {
  const int room_id = viewer.current_room_id();
  const auto* room =
      viewer.rooms() ? viewer.rooms()->GetIfLoaded(room_id) : nullptr;
  if (!room || room->rom() != viewer.rom()) {
    ImGui::TextWrapped("Open a room to edit its destinations.");
    return;
  }
  gui::AutoWidgetScope scope("Dungeon/Destinations");
  gui::IdScope viewer_scope(&viewer);
  gui::IdScope room_scope(room_id);
  const bool selected_trigger = view != DestinationView::kRoom;
  const bool pad = view == DestinationView::kSelectedWarpTile;
  gui::IdScope view_scope(static_cast<int>(view));
  auto* storage = ImGui::GetStateStorage();
  const auto route_key = ImGui::GetID("DestinationRoute");
  int route = storage->GetInt(route_key, 0);
  const auto selection = viewer.object_interaction().GetSelectedObjectIndices();
  const auto inspect_key = ImGui::GetID("StaircaseInspectResult");
  const auto selected_key = ImGui::GetID("StaircaseInspectSelection");
  const auto revision_low_key = ImGui::GetID("StaircaseInspectRevisionLow");
  const auto revision_high_key = ImGui::GetID("StaircaseInspectRevisionHigh");
  const auto auto_route_key = ImGui::GetID("StaircaseInspectAutoRoute");
  const int selected =
      selection.size() == 1 ? static_cast<int>(selection.front()) : -1;
  const auto& objects = room->GetTileObjects();
  const bool has_selection = selected >= 0 &&
                             static_cast<size_t>(selected) < objects.size() &&
                             zelda3::IsHeaderStairObject(objects[selected].id_);
  const bool blocked =
      has_selection && zelda3::StaircaseTouchesCustomCollision(
                           objects[selected], room->custom_collision());
  const uint64_t source = StairLookupSourceFingerprint(*room, blocked);
  const int revision_low = static_cast<int>(static_cast<uint32_t>(source));
  const int revision_high = static_cast<int>(source >> 32);
  if (storage->GetInt(selected_key, -1) != selected ||
      storage->GetInt(revision_low_key, -1) != revision_low ||
      storage->GetInt(revision_high_key, -1) != revision_high) {
    storage->SetInt(selected_key, selected);
    storage->SetInt(revision_low_key, revision_low);
    storage->SetInt(revision_high_key, revision_high);
    storage->SetInt(inspect_key, storage->GetBool(auto_route_key, false)
                                     ? kStaleMapping
                                     : kNotInspected);
  }
  bool inspect = false;
  if (!selected_trigger) {
    gui::DisabledScope disabled_stair(!has_selection || !room->rom() ||
                                      blocked);
    inspect = ImGui::Button("Find selected stair slot", ImVec2(-1, 0));
    gui::AutoRegisterLastItem("button", "FindStairSlot");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "Select a staircase object to find its header slot. Editing a "
          "destination does not place a stair or create a return link.");
    }
  }
  if (inspect) {
    // Explicit inspection avoids replaying the room on every ImGui frame.
    auto input = zelda3::MakeRoomCollisionInput(*room);
    // The loaded layout is a primary-list prefix ($018834), before the room
    // stream ($01884A). Preserve that order and the selected object's identity.
    zelda3::RoomLayout current_layout(room->rom());
    const auto layout_status = current_layout.LoadLayout(room->layout_id());
    const auto& layout = current_layout.GetObjects();
    input.objects.insert(input.objects.begin(), layout.begin(), layout.end());
    const bool custom_objects =
        std::any_of(input.objects.begin(), input.objects.end(),
                    zelda3::HasActiveCustomObjectOverride);
    const auto mappings =
        (custom_objects || !layout_status.ok())
            ? std::vector<zelda3::StaircaseSlotResolution>{}
            : zelda3::ResolveVanillaStaircaseSlots(*room->rom(), input);
    int found = -1;
    for (const auto& mapping : mappings) {
      if (mapping.object_index == selection.front() + layout.size() &&
          mapping.slot) {
        found = *mapping.slot;
        break;
      }
    }
    StairLookupStatus status = kNoTrigger;
    if (!layout_status.ok()) {
      status = kUnreadableLayout;
    } else if (custom_objects) {
      status = kCustomOverride;
    } else if (found >= 0) {
      status = kSlotFound;
    }
    storage->SetInt(inspect_key, status);
    if (found >= 0) {
      route = found + 1;
      storage->SetInt(route_key, route);
      storage->SetBool(auto_route_key, true);
    }
  }
  const int lookup_status = selected_trigger
                                ? kNotInspected
                                : storage->GetInt(inspect_key, kNotInspected);
  if (!selected_trigger && blocked) {
    ImGui::TextWrapped("Custom collision overlaps this stair.");
  } else if (lookup_status == kUnreadableLayout) {
    ImGui::TextWrapped(
        "Stair lookup is unavailable because the room layout could not be "
        "decoded.");
  } else if (lookup_status == kCustomOverride) {
    ImGui::TextWrapped(
        "Stair lookup is unavailable with active custom object overrides.");
  } else if (lookup_status == kSlotFound) {
    ImGui::TextWrapped("Selected stair: header slot %d (zero-based index %d).",
                       route, route - 1);
  } else if (lookup_status == kNoTrigger) {
    ImGui::TextWrapped(
        "No unambiguous staircase trigger was found. The selected "
        "object may not be a supported stair, or its trigger may "
        "be overwritten, overlapping, outside the room or overflowing.");
  } else if (lookup_status == kStaleMapping) {
    ImGui::TextWrapped(
        "Selected stair mapping is stale. Find the slot again. "
        "The rows below still edit their explicit header slots.");
  }
  // Every header slot is an explicit target. A selected stair lookup only
  // highlights a row; it never retargets the edits or hides other destinations.
  const auto error_key = ImGui::GetID("DestinationError");
  const bool editable =
      !viewer.header_read_only() && viewer.IsObjectInteractionEnabled();
  int navigate_to = -1;
  constexpr const char* planes[] = {"Upper BG1", "Lower BG1", "Lower BG2"};
  // Match the connected-room view, including a warp tag in the second
  // field. A vanilla room with the same tag number still has ordinary stairs.
  bool quadrant_warp = false;
  if (const auto* project = viewer.project()) {
    const auto tags =
        zelda3::RoomCensusWarpTagsFromManifest(project->hack_manifest);
    quadrant_warp = tags.contains(static_cast<uint8_t>(room->tag1())) ||
                    tags.contains(static_cast<uint8_t>(room->tag2()));
  }
  if (quadrant_warp) {
    if (selected_trigger) {
      ImGui::TextWrapped(
          "Edit the room for each quadrant. Pits and pads share the Pit "
          "arrival layer. Boundary pads can use a neighboring quadrant.");
    } else {
      ImGui::TextWrapped(
          "Pits and warp pads use the four stair slots by quadrant. "
          "Pit is the default destination.");
    }
  } else if (selected_trigger) {
    ImGui::TextWrapped("All pits and pads in this room share this header.");
  }
  if (ImGui::BeginTable(
          "##DestinationRows", 5,
          ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Route", ImGuiTableColumnFlags_WidthFixed, 49.0f);
    ImGui::TableSetupColumn("Header", ImGuiTableColumnFlags_WidthFixed, 48.0f);
    ImGui::TableSetupColumn("Target", ImGuiTableColumnFlags_WidthFixed, 52.0f);
    ImGui::TableSetupColumn("Arrival", ImGuiTableColumnFlags_WidthStretch,
                            1.0f);
    ImGui::TableSetupColumn("##Open", ImGuiTableColumnFlags_WidthFixed, 22.0f);
    ImGui::TableHeadersRow();
    const int row_count = selected_trigger && !quadrant_warp ? 1 : 5;
    for (int row = 0; row < row_count; ++row) {
      gui::IdScope row_scope(row);
      const bool pit = row == 0;
      const int index = pit ? 0 : row - 1;
      const auto room_field = pit ? RoomMetadataField::kHolewarp
                                  : RoomMetadataField::kStaircaseRoom;
      const auto plane_field = pit ? RoomMetadataField::kPitPlane
                                   : RoomMetadataField::kStaircasePlane;
      int destination = pit ? room->holewarp() : room->staircase_room(index);
      const int plane = pit ? room->CaptureMetadataSnapshot().pit_target_layer
                            : room->staircase_plane(index);
      auto edit = [&](RoomMetadataField field, int value) {
        const auto status =
            viewer.EditRoomMetadata(room_id, {field, value, index});
        storage->SetBool(error_key, !status.ok());
        return status.ok();
      };
      ImGui::TableNextRow();
      if (row == route && lookup_status == kSlotFound) {
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0,
                               ImGui::GetColorU32(ImGuiCol_Header));
      }
      ImGui::TableNextColumn();
      ImGui::AlignTextToFramePadding();
      if (pit) {
        ImGui::TextUnformatted(pad && !quadrant_warp ? "Pad" : "Pit");
      } else if (quadrant_warp) {
        constexpr const char* quadrants[] = {"NW", "NE", "SW", "SE"};
        ImGui::Text("%s %d", quadrants[index], row);
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "%s quadrant uses Stair %d. A project can redirect a pad "
              "on a quadrant boundary.",
              quadrants[index], row);
        }
      } else {
        ImGui::Text("Stair %d", row);
      }
      ImGui::TableNextColumn();
      {
        gui::DisabledScope disabled_edit(!editable);
        ImGui::SetNextItemWidth(-1);
        int requested = destination;
        if (gui::InputScalarDeferred(
                "##DestinationRoom", ImGuiDataType_S32, &requested, "%02X",
                ImGuiInputTextFlags_CharsHexadecimal,
                {reinterpret_cast<uintptr_t>(viewer.rooms()),
                 static_cast<uint64_t>(room_id), static_cast<uint64_t>(row)})) {
          if (edit(room_field, requested))
            destination = requested;
        }
        gui::AutoRegisterLastItem("input_hex", absl::StrFormat("Room/%d", row));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
          ImGui::SetTooltip(
              "Raw destination byte (00-FF). An active transition override can "
              "select a different destination.");
        }
      }
      zelda3::DungeonTransitionResolution target;
      if (room->rom()) {
        // WarpTag copies the selected stair byte into the hole slot. The
        // actual pad/pit transition uses slot zero, including overrides.
        const auto trigger = pad ? zelda3::DungeonTransitionTrigger::kWarpTile
                             : selected_trigger || pit
                                 ? zelda3::DungeonTransitionTrigger::kPit
                                 : zelda3::DungeonTransitionTrigger::kStair;
        target = zelda3::ResolveDungeonTransition(
            *room->rom(), room_id, selected_trigger ? 0 : row,
            static_cast<uint8_t>(destination), trigger);
      } else {
        // Detached room documents can still navigate their authored header.
        target.destination =
            zelda3::ResolveHeaderDestinationRoom(room_id, destination);
      }
      ImGui::TableNextColumn();
      if (target.destination >= 0)
        ImGui::Text("$%03X", target.destination);
      else
        ImGui::TextDisabled("Unknown");
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Header slot %d, byte $%02X, resolution %s", row, destination,
            room->rom() ? zelda3::DungeonTransitionMethodName(target.method)
                        : "header only");
      }
      if (selected_trigger && !pit) {
        ImGui::TableNextColumn();
        ImGui::TextDisabled("Shared");
      } else {
        gui::DisabledScope disabled_edit(!editable);
        ImGui::TableNextColumn();
        const auto plane_label = plane >= 0 && plane < 3
                                     ? std::string(planes[plane])
                                     : absl::StrFormat("%02X Unmapped", plane);
        ImGui::SetNextItemWidth(-1);
        const bool open =
            ImGui::BeginCombo("##DestinationPlane", plane_label.c_str());
        gui::AutoRegisterLastItem("combo", absl::StrFormat("Plane/%d", row));
        if (open) {
          for (int value = 0; value < 3; ++value) {
            if (ImGui::Selectable(planes[value], plane == value))
              edit(plane_field, value);
            gui::AutoRegisterLastItem(
                "selectable", absl::StrFormat("Plane/%d/%d", row, value));
          }
          ImGui::EndCombo();
        }
      }
      ImGui::TableNextColumn();
      const int destination_room = target.destination;
      {
        gui::DisabledScope disabled_nav(!viewer.CanNavigateRooms() ||
                                        destination_room < 0);
        if (ImGui::Button(">", ImVec2(-1, 0)))
          navigate_to = destination_room;
        gui::AutoRegisterLastItem("button", absl::StrFormat("Open/%d", row));
      }
      if (destination_room >= 0 &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Open %03X · %s", destination_room,
                          dungeon_project_labels::GetRoomLabel(viewer.project(),
                                                               destination_room)
                              .c_str());
      }
    }
    ImGui::EndTable();
  }
  if (storage->GetBool(error_key, false)) {
    ImGui::TextWrapped(
        "Destination edit rejected. Use room 00–FF and a supported arrival "
        "layer.");
  }
  if (!editable)
    ImGui::TextWrapped("This view is read-only.");
  // Navigation may change the current room/view. Do not access room state after it.
  if (navigate_to >= 0)
    viewer.NavigateToRoom(navigate_to);
}

}  // namespace yaze::editor
