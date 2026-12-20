#ifndef YAZE_APP_EDITOR_OVERWORLD_FOCUSED_QUADRANT_PALETTE_H
#define YAZE_APP_EDITOR_OVERWORLD_FOCUSED_QUADRANT_PALETTE_H

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>

#include "absl/status/status.h"
#include "app/editor/overworld/tile16_editor.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {

// Isolated palette preview for one quadrant of one Tile16, plus an explicit
// Apply. It never touches the model while previewing: the host renders
// ShownPalette() instead of the saved palette for every use of the tile and
// drops the state with Clear() or by letting Sync() notice a changed target.
// Apply goes through Tile16Editor::ApplyPaletteToQuadrant, so it is one native
// Tile16 history step with the usual undo, redo and Save/reopen path.
class FocusedQuadrantPalette {
 public:
  static constexpr int kPaletteCount = 8;

  struct Target {
    int tile16 = -1;
    int quadrant = -1;
    bool operator==(const Target&) const = default;
  };

  // Start (or restart) on the editor's current Tile16 and a quadrant 0..3.
  // Focusing a different target discards any preview; refocusing the same
  // target keeps it.
  bool Focus(const Tile16Editor& editor, int quadrant) {
    if (quadrant < 0 || quadrant > 3 || editor.current_tile16() < 0) {
      Clear();
      return false;
    }
    const Target next{editor.current_tile16(), quadrant};
    if (!active_ || !(next == target_))
      preview_.reset();
    target_ = next;
    saved_ = SavedPalette(editor, quadrant);
    active_ = true;
    return true;
  }

  // Call once per frame before drawing. Drops the preview when navigation
  // moved the editor off the target, and follows the model after undo/redo.
  void Sync(const Tile16Editor& editor) {
    if (!active_)
      return;
    if (editor.current_tile16() != target_.tile16) {
      Clear();
      return;
    }
    saved_ = SavedPalette(editor, target_.quadrant);
    if (preview_ && *preview_ == saved_)
      preview_.reset();
  }

  void Clear() {
    active_ = false;
    preview_.reset();
    target_ = {};
    saved_ = 0;
  }

  bool active() const { return active_; }
  const Target& target() const { return target_; }
  uint8_t saved_palette() const { return saved_; }
  std::optional<uint8_t> preview() const { return preview_; }
  // What the quadrant should be drawn with right now.
  uint8_t shown_palette() const { return preview_.value_or(saved_); }
  // True when Apply would change the model.
  bool dirty() const { return active_ && preview_ && *preview_ != saved_; }

  // Palette row to draw for this tile's quadrant, if a preview overrides it.
  // The override covers every map use of the tile (the Tile16 is shared).
  std::optional<uint8_t> OverrideFor(int tile16, int quadrant) const {
    if (!dirty() || tile16 != target_.tile16 || quadrant != target_.quadrant)
      return std::nullopt;
    return *preview_;
  }

  bool SetPreview(int palette) {
    if (!active_ || palette < 0 || palette >= kPaletteCount)
      return false;
    if (palette == saved_)
      preview_.reset();
    else
      preview_ = static_cast<uint8_t>(palette);
    return true;
  }

  // Prev/next or wheel. Wraps through the eight rows.
  bool Step(int delta) {
    if (!active_)
      return false;
    const int next =
        ((shown_palette() + delta) % kPaletteCount + kPaletteCount) %
        kPaletteCount;
    return SetPreview(next);
  }

  // Cancel the preview; the model was never changed.
  void Revert() { preview_.reset(); }

  // Number of map cells that display this Tile16, i.e. the shared scope shown
  // before Apply. The caller passes the loaded map tile ids.
  static int CountMapUses(std::span<const uint16_t> map_tiles, int tile16) {
    return static_cast<int>(std::count(map_tiles.begin(), map_tiles.end(),
                                       static_cast<uint16_t>(tile16)));
  }

  // Explicit write. No-op OK when nothing is pending. Refuses (leaving the
  // preview intact) if the editor left the target. Keeps the editor's current
  // brush palette, which ApplyPaletteToQuadrant would otherwise overwrite.
  absl::Status Apply(Tile16Editor& editor) {
    if (!active_)
      return absl::FailedPreconditionError("No quadrant is focused");
    if (editor.current_tile16() != target_.tile16)
      return absl::FailedPreconditionError(
          "The focused Tile16 is no longer the one being edited");
    if (!dirty())
      return absl::OkStatus();
    const int brush_palette = editor.current_palette();
    const absl::Status status =
        editor.ApplyPaletteToQuadrant(target_.quadrant, *preview_);
    editor.set_current_palette(brush_palette);
    if (!status.ok())
      return status;
    saved_ = SavedPalette(editor, target_.quadrant);
    preview_.reset();
    return absl::OkStatus();
  }

 private:
  static uint8_t SavedPalette(const Tile16Editor& editor, int quadrant) {
    return zelda3::Tile16QuadrantInfo(editor.current_tile16_data(), quadrant)
        .palette_;
  }

  bool active_ = false;
  Target target_;
  uint8_t saved_ = 0;
  std::optional<uint8_t> preview_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_FOCUSED_QUADRANT_PALETTE_H
