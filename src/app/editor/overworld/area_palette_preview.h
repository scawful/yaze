#ifndef YAZE_APP_EDITOR_OVERWORLD_AREA_PALETTE_PREVIEW_H
#define YAZE_APP_EDITOR_OVERWORLD_AREA_PALETTE_PREVIEW_H

// Hover / compare / cancel / apply-once model for the overworld "Edit Area
// Palette" swatch picker. It mirrors the dungeon room palette gesture:
//   hover   -> show that set's colors on the open area only (render-only)
//   Space / Hold original -> show the baseline; release resumes the preview
//   Esc / popup close / target switch -> restore baseline, ROM dirty untouched
//   click   -> apply once, one undo entry
// The model owns no ImGui, bitmaps or ROM state. The editor injects the host
// callbacks, so the whole contract is unit-testable without a window.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "app/editor/overworld/maps/map_refresh_coordinator.h"
#include "util/macro.h"

namespace yaze::editor {

// What a click on a swatch would change. "Assign" is local to the open area;
// the colors inside the set are shared by every area that points at it.
struct AreaPaletteScope {
  int map_id = 0;
  std::vector<int> area_maps;     // Parent + children, redrawn by the preview.
  std::vector<int> sharing_maps;  // Other maps using the same set id today.
  std::string blocked;            // Non-empty: edits are disabled, with reason.

  std::string Summary(int set_id) const {
    if (!blocked.empty())
      return "Unavailable: " + blocked;
    std::string out = absl::StrFormat(
        "Assigns set $%02X to %d map(s) of this area only (all game phases "
        "of the stored value).",
        set_id, static_cast<int>(area_maps.size()));
    if (!sharing_maps.empty()) {
      out += absl::StrFormat(
          " Colors of the current set are also used by %d other map(s); "
          "assigning does not change them. Use Edit Set to change shared "
          "colors.",
          static_cast<int>(sharing_maps.size()));
    }
    return out;
  }
};

inline AreaPaletteScope ComputeAreaPaletteScope(
    const std::vector<OverworldRefreshMapRef>& maps, int map_id,
    int current_value, std::string blocked = {}) {
  AreaPaletteScope scope;
  scope.map_id = map_id;
  scope.blocked = std::move(blocked);
  const auto area = OverworldMapsNeedingRefresh(
      maps, map_id, OverworldVisualDirtyKind::kArea);
  const auto shared = OverworldMapsNeedingRefresh(
      maps, map_id, OverworldVisualDirtyKind::kSharedAreaPalette,
      current_value);
  const std::set<int> area_set(area.begin(), area.end());
  scope.area_maps = area;
  for (int id : shared) {
    if (!area_set.count(id))
      scope.sharing_maps.push_back(id);
  }
  return scope;
}

class AreaPalettePreview {
 public:
  struct Host {
    // Render-only: set the stored value and recolor. No undo, no dirty.
    std::function<absl::Status(int map, int value)> render;
    // Undoable apply (the existing property edit path).
    std::function<absl::Status(int map, int value)> commit;
    std::function<bool()> rom_dirty;
    std::function<void(bool)> set_rom_dirty;
    // Optional instrumentation hook, called once per visible change.
    std::function<void(int map, int value)> on_preview;
  };

  void SetHost(Host host) { host_ = std::move(host); }

  bool active() const { return active_; }
  int map() const { return map_; }
  int original() const { return original_; }
  bool comparing() const { return comparing_; }
  uint32_t session() const { return session_; }
  // The value currently on screen (baseline while comparing).
  int shown() const { return comparing_ ? original_ : preview_; }
  int last_preview() const { return preview_; }
  int render_count() const { return renders_; }
  int rejected_stale() const { return stale_; }

  // Opens a picker session. Any session on another map or value is cancelled
  // first, so switching target restores the earlier baseline. If that restore
  // fails the earlier session stays active (and keeps its baseline) instead.
  uint32_t Open(int map, int original) {
    if (active_ && (map != map_ || original != original_)) {
      if (!Cancel().ok())
        return 0;
    }
    if (active_)
      return session_;
    active_ = true;
    map_ = map;
    original_ = original;
    preview_ = original;
    shown_value_ = original;
    host_value_known_ = true;
    comparing_ = false;
    last_error_ = absl::OkStatus();
    return ++session_;
  }

  // A hover result for a session that is no longer current is dropped.
  bool Hover(uint32_t session, int value) {
    if (!active_ || session != session_) {
      ++stale_;
      return false;
    }
    last_error_ = absl::OkStatus();
    if (comparing_) {
      preview_ = value;  // Remembered; shown again on release.
      return false;
    }
    if (value == preview_ && host_value_known_)
      return false;
    return Show(value);
  }

  // Hold original: baseline on screen. Release: last preview resumes.
  void SetCompare(bool hold) {
    if (!active_ || hold == comparing_)
      return;
    comparing_ = hold;
    (void)Show(hold ? original_ : preview_, /*track=*/false);
  }

  // Esc, popup closed, picker target switched, Save or Undo. Puts the baseline
  // back. If the host cannot restore it the session stays active so the next
  // call retries; the error is returned and kept in last_error().
  absl::Status Cancel() {
    if (!active_)
      return absl::OkStatus();
    RETURN_IF_ERROR(Restore());
    Finish();
    return absl::OkStatus();
  }

  // Click on a swatch: one undo entry. The commit only runs after the baseline
  // is verifiably back, so the undo "before" value is real.
  absl::Status Apply(uint32_t session, int value) {
    if (!active_ || session != session_) {
      ++stale_;
      return absl::FailedPreconditionError("Stale palette picker session");
    }
    if (comparing_) {
      return absl::FailedPreconditionError("Release Hold original first");
    }
    const int map = map_;
    const int original = original_;
    RETURN_IF_ERROR(Restore());
    Finish();
    if (value == original || !host_.commit)
      return absl::OkStatus();
    return host_.commit(map, value);
  }

  // Frame bookkeeping so an abandoned picker cannot leave a preview behind.
  // The picker calls NoteDrawn() every frame it runs; the editor calls
  // EndFrame() once per frame before drawing. Not drawn last frame -> restore.
  void NoteDrawn() { drawn_ = true; }
  absl::Status EndFrame() {
    const bool drawn = drawn_;
    drawn_ = false;
    if (!active_ || drawn)
      return absl::OkStatus();
    return Cancel();
  }

  const absl::Status& last_error() const { return last_error_; }

 private:
  // Bring the host back to the baseline, trying again even when the value we
  // believe is shown already equals it (a failed render may have left the
  // host's stored value anywhere).
  absl::Status Restore() {
    if (shown_value_ == original_ && host_value_known_)
      return absl::OkStatus();
    if (!host_.render)
      return absl::OkStatus();
    return Render(original_, /*track=*/false);
  }

  // Runs the render hook. A render that fails or that dirties the ROM is
  // attributed to the preview: its dirty bit is undone, and a failed render
  // is rolled back to the last known-good value. Unrelated dirty set by other
  // edits is never touched because we only compare around our own call.
  absl::Status Render(int value, bool track) {
    const bool before = host_.rom_dirty ? host_.rom_dirty() : false;
    absl::Status st = host_.render(map_, value);
    if (host_.rom_dirty && host_.set_rom_dirty && !before &&
        host_.rom_dirty()) {
      host_.set_rom_dirty(false);
    }
    if (st.ok()) {
      shown_value_ = value;
      host_value_known_ = true;
      if (track)
        preview_ = value;
      ++renders_;
      return st;
    }
    last_error_ = st;
    // The host may have changed its stored value before failing. Put the last
    // good value back; if that also fails we no longer know what is stored.
    const int good = shown_value_;
    host_value_known_ = false;
    if (value != good) {
      absl::Status rb = host_.render(map_, good);
      if (host_.rom_dirty && host_.set_rom_dirty && !before &&
          host_.rom_dirty()) {
        host_.set_rom_dirty(false);
      }
      if (rb.ok())
        host_value_known_ = true;
    }
    return st;
  }

  bool Show(int value, bool track = true) {
    if (!host_.render)
      return false;
    if (host_.on_preview)
      host_.on_preview(map_, value);
    return Render(value, track).ok();
  }

  void Finish() {
    active_ = false;
    comparing_ = false;
    shown_value_ = original_;
    host_value_known_ = true;
  }

  Host host_;
  bool active_ = false;
  bool comparing_ = false;
  int map_ = -1;
  int original_ = 0;
  int preview_ = 0;
  int shown_value_ = 0;
  bool host_value_known_ = true;
  bool drawn_ = false;
  absl::Status last_error_;
  uint32_t session_ = 0;
  int renders_ = 0;
  int stale_ = 0;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_AREA_PALETTE_PREVIEW_H
