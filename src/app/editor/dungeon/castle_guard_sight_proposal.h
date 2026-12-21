#ifndef YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_SIGHT_PROPOSAL_H_
#define YAZE_APP_EDITOR_DUNGEON_CASTLE_GUARD_SIGHT_PROPOSAL_H_

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/castle_guard_preview.h"
#include "core/canvas_annotation.h"

namespace yaze::editor::castle_guard {

// Offsets in the guard's local axes. A near/far width is the distance
// from the centerline on each side, matching the two runtime comparisons.
inline Point SightOffset(Facing facing, int forward, int side) {
  switch (facing) {
    case Facing::kWest:
      return {-forward, side};
    case Facing::kNorth:
      return {side, -forward};
    case Facing::kSouth:
      return {side, forward};
    default:
      return {forward, side};
  }
}

inline void DragSightHandle(SightProfile& profile, int handle, Point offset) {
  auto axis = SightOffset(profile.facing, 1, 0);
  int forward = offset.x * axis.x + offset.y * axis.y;
  int side = std::abs(axis.x ? offset.y : offset.x);
  if (handle == 0)
    profile.reach = std::clamp(forward, 32, 128);
  if (handle == 1)
    profile.near_half = std::clamp(side, 8, 64);
  if (handle == 2)
    profile.far_half = std::clamp(side, 8, 64);
}

inline std::string DescribeSight(const SightProfile& s) {
  return absl::StrFormat(
      "%s, reach %d px, half-width %d px through 24 px and %d px beyond",
      GuardChangeFacingName(s.facing), s.reach, s.near_half, s.far_half);
}

inline absl::StatusOr<std::string> SaveSightProposal(
    core::CanvasAnnotationStore& store, const Guard& guard, size_t index,
    int id, int subtype, const SightProfile& requested, std::string sha) {
  const auto current = CurrentSight(guard);
  if (guard.role == Role::kOrdinary || current == requested || sha.empty())
    return absl::FailedPreconditionError(
        "Select a guard and change its sight in a saved project.");
  core::CanvasAnnotation mark;
  mark.target = {core::AnnotationTargetKind::kRoom, guard.room};
  mark.category = "Guard sight";
  mark.rom_sha1 = std::move(sha);
  mark.shapes.push_back(
      {core::AnnotationShapeType::kMarker,
       {{(guard.spawn.x + 8) / 8.0, (guard.spawn.y + 8) / 8.0}}});
  mark.note = absl::StrFormat(
      "Guard sight proposal for room $%03X, sprite #%d $%02X, subtype $%02X, "
      "layer %d, %s at (%d,%d) in 16 px tiles. Current start facing and sight "
      "are %s. "
      "Requested start facing and sight are %s. Scope to this guard. Verify "
      "identity "
      "against the saved roster before editing. Preserve patrol, contact, "
      "cover, "
      "door protection and other guards. Check turns and blocked sight in the "
      "runtime "
      "and editor. Proposal only.",
      guard.room, index, id, subtype, guard.layer, RoleName(guard.role),
      guard.spawn.x / 16, guard.spawn.y / 16, DescribeSight(current),
      DescribeSight(requested));
  if (auto status = store.ReloadIfChanged(); !status.ok())
    return status;
  for (const auto* existing : store.ForTarget(mark.target)) {
    if (existing->status == core::AnnotationStatus::kOpen &&
        existing->rom_sha1 == mark.rom_sha1 && existing->note == mark.note)
      return existing->id;
  }
  return store.Add(std::move(mark));
}
}  // namespace yaze::editor::castle_guard
#endif
