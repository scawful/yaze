#pragma once

#include "absl/status/status.h"
#include "app/service/render_service.h"
#include "hacks/oracle/compiled_placements.h"

namespace yaze::app::service {

// Populate only a temporary render request. Compiled ordinals are not room
// stream indices. Refresh replaces the previous list, including on room change.
inline absl::Status SetAuthoredRoomPreview(
    const std::vector<oracle::placements::Placement>& records,
    RenderRequest& req) {
  std::vector<RenderRequest::AuthoredPlacement> placements;
  for (const auto& p : records) {
    if (p.room != req.room_id) continue;
    RenderRequest::AuthoredPlacement entry{
        zelda3::RoomObject::MakeExpanded(p.id, p.x, p.y, p.param, p.flags, 2),
        {}};
    for (const auto& cell : p.writes) {
      if (cell.layer != 0)
        return absl::UnimplementedError("Lower-map authored collision");
      entry.upper_stamps.emplace_back(cell.y * 64 + cell.x, cell.value);
    }
    placements.push_back(std::move(entry));
  }
  req.authored_placements = std::move(placements);
  req.authored_stamp_outlines.clear();
  for (const auto& entry :
       oracle::placements::UpperStampsWithoutArt(records, req.room_id))
    req.authored_stamp_outlines.push_back(entry.first);
  return absl::OkStatus();
}

}  // namespace yaze::app::service
