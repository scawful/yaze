#pragma once

#include <map>
#include <tuple>
#include <utility>

#include "app/editor/dungeon/inspectors/minecart_ride_inspector.h"

namespace yaze::editor {

// Oracle's remembered rubble stop restores the saved floor and heading,
// unlike a bumper. A placement is a candidate, never proof of a free berth.
inline const char* GoronRubbleReturnHint(
    bool oracle, int route, const zelda3::MinecartNetworkModel& network,
    const zelda3::MinecartRideTraceResult& ride) {
  if (!oracle ||
      ride.outcome != zelda3::MinecartRideOutcome::kBlockedByRubble ||
      !ride.blocking_rubble || !ride.blocking_rubble->is_registered_rubble ||
      ride.blocking_rubble->room_id != ride.end_room_id)
    return nullptr;
  const auto* room = network.FindRoom(ride.end_room_id);
  if (!room)
    return nullptr;
  const bool route10_r99 = (route == 10 && ride.end_room_id == 0x99);
  for (const auto& dock : room->docks) {
    if (dock.route_id == route) {
      return route10_r99
                 ? "On reload, the Route 10 cart can return where it stopped, "
                   "facing the same way. A nearby cart on that floor can block "
                   "it."
                 : "A matching cart placement exists in this room to restore "
                   "the rubble stop on reload.";
    }
  }
  return route10_r99
             ? "No Route 10 cart placed here to restore the rubble stop."
             : "No matching cart placement for this route here — abandoning "
               "at this rubble stop may lose cart custody on re-entry.";
}

inline void InvalidateRidePreview(MinecartRideInspectorState& state) {
  state.active_trace.reset();
  state.auto_selection_token = 0;
  state.has_switch_branches = false;
}

// Object indices can be reused after deletion, undo or a room reload.
inline void ReplaceRideNetwork(MinecartRideInspectorState& state,
                               zelda3::MinecartNetworkModel next) {
  using Rock = zelda3::MinecartRoadblockInfo;
  auto identity = [](const Rock& r) {
    return std::make_tuple(r.object_id, r.subtype, r.tile_x, r.tile_y, r.width,
                           r.height, r.layer, r.interactive_slot_index);
  };
  std::erase_if(state.preview_rubble_states, [&](const auto& entry) {
    const auto [room, index] = entry.first;
    auto lookup =
        [&](const zelda3::MinecartNetworkModel& model) -> const Rock* {
      const auto* view = model.FindRoom(room);
      if (!view)
        return nullptr;
      const Rock* result = nullptr;
      for (const auto& rock : view->roadblocks) {
        if (rock.object_index != index)
          continue;
        if (result || !rock.is_registered_rubble)
          return nullptr;
        result = &rock;
      }
      return result;
    };
    const auto* before = state.network ? lookup(*state.network) : nullptr;
    const auto* after = lookup(next);
    return entry.second == zelda3::RubbleSimState::kIntact || !before ||
           !after || identity(*before) != identity(*after);
  });
  InvalidateRidePreview(state);
  state.network = std::move(next);
}

}  // namespace yaze::editor
