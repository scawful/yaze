#include <algorithm>
#include <array>
#include <tuple>

#include "absl/strings/str_format.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "util/macro.h"
#include "zelda3/overworld/overworld.h"

namespace yaze::zelda3 {
namespace {

using Endpoint = OverworldAreaSplitEndpoint;

Endpoint::Values EntranceValues(const OverworldEntrance& e) {
  Endpoint::Values values;
  values.map = e.map_id_;
  values.position = e.map_pos_;
  return values;
}

Endpoint::Values ReturnValues(const OverworldExit& e) {
  return {e.map_id_,   e.map_pos_,  e.x_scroll_,
          e.y_scroll_, e.x_camera_, e.y_camera_};
}

// Stored fields only. Area-local tile coordinates are derived on demand.
bool SameEntrance(const OverworldEntrance& a, const OverworldEntrance& b) {
  return a.map_id_ == b.map_id_ && a.map_pos_ == b.map_pos_ &&
         a.entrance_id_ == b.entrance_id_ && a.is_hole_ == b.is_hole_ &&
         a.deleted == b.deleted && a.x_ == b.x_ && a.y_ == b.y_ &&
         a.authoring_placement_id == b.authoring_placement_id;
}

bool SameReturn(const OverworldExit& a, const OverworldExit& b) {
  return a.map_id_ == b.map_id_ && a.room_id_ == b.room_id_ &&
         a.map_pos_ == b.map_pos_ && a.y_scroll_ == b.y_scroll_ &&
         a.x_scroll_ == b.x_scroll_ && a.y_player_ == b.y_player_ &&
         a.x_player_ == b.x_player_ && a.y_camera_ == b.y_camera_ &&
         a.x_camera_ == b.x_camera_ && a.scroll_mod_y_ == b.scroll_mod_y_ &&
         a.scroll_mod_x_ == b.scroll_mod_x_ &&
         a.door_type_1_ == b.door_type_1_ && a.door_type_2_ == b.door_type_2_ &&
         a.is_hole_ == b.is_hole_ && a.deleted_ == b.deleted_ &&
         a.is_automatic_ == b.is_automatic_ && a.x_ == b.x_ && a.y_ == b.y_ &&
         a.authoring_placement_id == b.authoring_placement_id;
}

// The physical screen under a world position, or -1 when it has none.
int ScreenAt(int world, int x, int y, int count) {
  if (x < 0 || x >= 4096 || y < 0 || y >= 4096)
    return -1;
  const int screen = world * 64 + y / 512 * 8 + x / 512;
  return screen < count ? screen : -1;
}

template <typename Row>
void PutRows(std::vector<Row>& list,
             const std::vector<std::pair<size_t, Row>>& rows) {
  for (const auto& [row, value] : rows)
    list[row] = value;
}

template <typename Row, typename Same>
bool RowsMatch(const std::vector<Row>& list,
               const std::vector<std::pair<size_t, Row>>& rows, Same same) {
  return std::all_of(rows.begin(), rows.end(), [&](const auto& entry) {
    return entry.first < list.size() && same(list[entry.first], entry.second);
  });
}

struct Placement {
  size_t row;
  int screen;
};

}  // namespace

absl::StatusOr<OverworldAreaSplit> Overworld::SplitNativeLargeAreaIntoWides(
    int parent, bool accept_south_sprite_sets) {
  if (!rom_ || !is_loaded_ ||
      !rom::IsNativeSpecialOverworldLayout(descriptor_layout_))
    return absl::FailedPreconditionError(
        "Splitting a large area into two wide areas requires the native "
        "overworld layout");
  const int count = materialized_map_count();
  if (parent < 0 || parent >= count)
    return absl::InvalidArgumentError(
        absl::StrFormat("Map $%02X is outside the overworld", parent));
  RETURN_IF_ERROR(
      PreflightLayoutOperation(OverworldLayoutDomain::kGeometry,
                               OverworldLayoutOperation::kMutateModel, parent));
  RETURN_IF_ERROR(rom_->CheckLayoutSaveable());

  OverworldAreaSplit split;
  ASSIGN_OR_RETURN(split.before, CaptureNativeAreaSnapshot());
  split.after = split.before;
  ASSIGN_OR_RETURN(split.after.geometry,
                   SplitLargeAreaIntoWides(split.before.geometry, parent));
  split.north = parent;
  split.south = parent + 8;
  // The south half becomes an owner. It keeps the tileset, palette and music
  // it displayed as a child, so the split changes no terrain appearance.
  auto inherited = split.before.profiles[parent];
  if (overworld_maps_[split.south].uses_native_screen_appearance()) {
    inherited.graphics = split.before.profiles[split.south].graphics;
    inherited.palette = split.before.profiles[split.south].palette;
  }
  // Native Save cannot edit the sprite sets of the original 128 screens. The
  // new owner there falls back to the sets stored in its own slots.
  if (split.south < 128) {
    inherited.sprite_graphics =
        split.before.profiles[split.south].sprite_graphics;
    inherited.sprite_palettes =
        split.before.profiles[split.south].sprite_palettes;
  }
  split.after.profiles[split.south] = inherited;
  RETURN_IF_ERROR(PlanNativeAreaRegroup(split.before.geometry, &split.after));
  for (int phase = 0; phase < 3; ++phase) {
    int moved = 0;
    const auto& was = split.before.sprites[phase];
    const auto& now = split.after.sprites[phase];
    for (size_t row = 0; row < was.size() && row < now.size(); ++row)
      moved += was[row] != now[row] && !all_sprites_[phase][row].deleted();
    using Field = OverworldAreaSplitAppearance::Field;
    const auto& shown = split.before.profiles[parent];
    for (const auto& [field, before, after] :
         {std::tuple{Field::kSpriteGraphics, shown.sprite_graphics[phase],
                     inherited.sprite_graphics[phase]},
          std::tuple{Field::kSpritePalette, shown.sprite_palettes[phase],
                     inherited.sprite_palettes[phase]}}) {
      if (before == after)
        continue;
      split.appearance.push_back({field, phase, before, after, moved});
      if (moved > 0 && !accept_south_sprite_sets)
        return absl::FailedPreconditionError(absl::StrFormat(
            "Splitting area $%02X moves %d phase %d sprite(s) to $%02X, whose "
            "stored sprite %s $%02X differs from the $%02X they draw with "
            "now. Native Save cannot edit sprite sets on screens below $80; "
            "accept the south sprite sets to split anyway",
            parent, moved, phase, split.south,
            field == Field::kSpriteGraphics ? "graphics set" : "palette", after,
            before));
    }
  }

  const auto& before = split.before.geometry;
  const int world = parent / 64;
  auto on_area = [&](int map) {
    return map >= 0 && map < count && before[map].parent == parent;
  };
  // Every endpoint is checked against the current model before any change.
  std::array<std::vector<Placement>, 2> entrances;
  for (int kind = 0; kind < 2; ++kind) {
    const auto& list = kind == 0 ? all_entrances_ : all_holes_;
    const char* name = kind == 0 ? "Entrance" : "Hole";
    for (size_t row = 0; row < list.size(); ++row) {
      const auto& e = list[row];
      if (e.deleted || !on_area(e.map_id_))
        continue;
      if (e.map_id_ != parent)
        return absl::FailedPreconditionError(absl::StrFormat(
            "%s row %d ($%02X) is stored on child map $%02X instead of area "
            "owner $%02X; correct it before splitting",
            name, row, static_cast<int>(e.entrance_id_), e.map_id_, parent));
      const int screen = ScreenAt(world, e.x_, e.y_, count);
      if (!on_area(screen))
        return absl::FailedPreconditionError(absl::StrFormat(
            "%s row %d ($%02X) lies outside area $%02X; move it inside "
            "before splitting",
            name, row, static_cast<int>(e.entrance_id_), parent));
      auto placed = e;
      placed.UpdateMapProperties(e.map_id_, this);
      if (!SameEntrance(placed, e))
        return absl::FailedPreconditionError(absl::StrFormat(
            "%s row %d ($%02X) on area $%02X has a hand-set position that "
            "does not match its placement; correct it before splitting",
            name, row, static_cast<int>(e.entrance_id_), parent));
      entrances[kind].push_back({row, screen});
    }
  }
  std::vector<Placement> returns;
  for (size_t row = 0; row < all_exits_.size(); ++row) {
    const auto& e = all_exits_[row];
    if (e.deleted_ || !on_area(e.map_id_))
      continue;
    if (e.map_id_ != parent)
      return absl::FailedPreconditionError(absl::StrFormat(
          "Return row %d from room $%03X is stored on child map $%02X "
          "instead of area owner $%02X; correct it before splitting",
          row, e.room_id_, e.map_id_, parent));
    const int screen = ScreenAt(world, e.x_, e.y_, count);
    if (!on_area(screen))
      return absl::FailedPreconditionError(absl::StrFormat(
          "Return row %d from room $%03X lands outside area $%02X; move it "
          "inside before splitting",
          row, e.room_id_, parent));
    // Whether a return is automatic is not stored. It is automatic exactly
    // when its saved scroll, camera and tilemap values are the ones the
    // current area derives from the landing position. Anything else was tuned
    // by hand, and no rule says how a hand-tuned frame should move.
    auto framed = e;
    framed.is_automatic_ = true;
    framed.UpdateMapProperties(e.map_id_, this);
    framed.is_automatic_ = e.is_automatic_;
    if (!SameReturn(framed, e))
      return absl::FailedPreconditionError(absl::StrFormat(
          "Return row %d from room $%03X on area $%02X has hand-set scroll "
          "or camera values; reframe it by hand before splitting",
          row, e.room_id_, parent));
    returns.push_back({row, screen});
  }
  for (int kind = 0; kind < 2; ++kind) {
    const auto& list = kind == 0 ? all_entrances_ : all_holes_;
    auto& saved =
        kind == 0 ? split.rows_before.entrances : split.rows_before.holes;
    for (const auto& placement : entrances[kind])
      saved.emplace_back(placement.row, list[placement.row]);
  }
  for (const auto& placement : returns)
    split.rows_before.returns.emplace_back(placement.row,
                                           all_exits_[placement.row]);

  // All checks are done. The snapshot applies atomically or not at all.
  RETURN_IF_ERROR(RestoreNativeAreaSnapshot(split.after));
  // The model now has the split geometry, so each endpoint derives its owner
  // and stored values from its unchanged world position. This cannot fail.
  for (int kind = 0; kind < 2; ++kind) {
    auto& list = kind == 0 ? all_entrances_ : all_holes_;
    auto& saved =
        kind == 0 ? split.rows_after.entrances : split.rows_after.holes;
    for (const auto& placement : entrances[kind]) {
      auto& e = list[placement.row];
      Endpoint report;
      report.kind =
          kind == 0 ? Endpoint::Kind::kEntrance : Endpoint::Kind::kHole;
      report.row = placement.row;
      report.id = e.entrance_id_;
      report.world_x = e.x_;
      report.world_y = e.y_;
      report.before = EntranceValues(e);
      e.UpdateMapProperties(static_cast<uint16_t>(placement.screen), this);
      report.after = EntranceValues(e);
      split.endpoints.push_back(report);
      saved.emplace_back(placement.row, e);
    }
  }
  for (const auto& placement : returns) {
    auto& e = all_exits_[placement.row];
    Endpoint report;
    report.kind = Endpoint::Kind::kReturn;
    report.row = placement.row;
    report.id = e.room_id_;
    report.world_x = e.x_;
    report.world_y = e.y_;
    report.before = ReturnValues(e);
    const bool automatic = e.is_automatic_;
    e.is_automatic_ = true;
    e.UpdateMapProperties(static_cast<uint16_t>(placement.screen), this);
    e.is_automatic_ = automatic;
    report.after = ReturnValues(e);
    split.endpoints.push_back(report);
    split.rows_after.returns.emplace_back(placement.row, e);
  }
  for (int phase = 0; phase < 3; ++phase) {
    const auto& was = split.before.sprites[phase];
    const auto& now = split.after.sprites[phase];
    for (size_t row = 0; row < was.size() && row < now.size(); ++row)
      if (was[row] != now[row] && !all_sprites_[phase][row].deleted())
        split.actors.push_back(
            {phase, row, static_cast<uint8_t>(all_sprites_[phase][row].id()),
             was[row], now[row]});
  }
  for (size_t row = 0; row < split.before.items.size(); ++row)
    if (split.before.items[row] != split.after.items[row] &&
        !all_items_[row].deleted)
      split.items.push_back({row, all_items_[row].id_, split.before.items[row],
                             split.after.items[row]});
  // A full snapshot includes door ownership and derived camera fields. Record
  // the migrated rows so Undo compares against what was actually installed.
  CaptureNativeAreaEndpoints(split.after);
  return split;
}

absl::Status Overworld::UndoNativeAreaSplit(const OverworldAreaSplit& split) {
  if (!rom_ || !is_loaded_ ||
      !rom::IsNativeSpecialOverworldLayout(descriptor_layout_))
    return absl::FailedPreconditionError(
        "Load the native overworld before undoing an area split");
  ASSIGN_OR_RETURN(const auto current, CaptureNativeAreaSnapshot());
  if (current != split.after)
    return absl::FailedPreconditionError(
        "The overworld areas changed after the split; undo those edits first");
  if (!RowsMatch(all_entrances_, split.rows_after.entrances, SameEntrance) ||
      !RowsMatch(all_holes_, split.rows_after.holes, SameEntrance) ||
      !RowsMatch(all_exits_, split.rows_after.returns, SameReturn))
    return absl::FailedPreconditionError(
        "An entrance, hole or return on the split area changed after the "
        "split; undo those edits first");
  // Nothing has changed yet, and the snapshot restore is all-or-nothing.
  RETURN_IF_ERROR(RestoreNativeAreaSnapshot(split.before));
  PutRows(all_entrances_, split.rows_before.entrances);
  PutRows(all_holes_, split.rows_before.holes);
  PutRows(all_exits_, split.rows_before.returns);
  return absl::OkStatus();
}

}  // namespace yaze::zelda3
