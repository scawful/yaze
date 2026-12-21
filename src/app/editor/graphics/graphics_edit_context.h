#ifndef YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_EDIT_CONTEXT_H_
#define YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_EDIT_CONTEXT_H_

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "app/editor/graphics/graphics_preview_image.h"
#include "app/editor/registry/undo_action.h"
#include "app/gfx/types/snes_palette.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/graphics/resolved_graphics_context.h"

namespace yaze::zelda3 {
struct GameData;
class OverworldMap;
}  // namespace yaze::zelda3

namespace yaze::editor {

// Addresses for raw 3bpp indices. Index zero is fixed transparency/backdrop and
// deliberately has no writable address. Every nonzero entry must be proven.
struct GraphicsPaletteAddressing {
  const zelda3::GameData* owner = nullptr;
  uint8_t row = 0;
  uint8_t half_offset = 0;
  std::array<std::optional<zelda3::PaletteColorAddress>, 8> colors{};
};

// A source editor supplies the resolved colors for raw sheet indices. The
// Graphics editor never infers a palette from a sheet ID in this workflow.
struct GraphicsEditTarget {
  uint16_t sheet_id = 0;
  uint16_t tile_index = 0;
  std::string label;
  gfx::SnesPalette palette;
  // Pattern uses of this source tile: bits 0/1/2/3 = normal/H/V/HV.
  // Zero means the source editor did not supply orientation information.
  uint8_t source_orientation_mask = 0;
  std::optional<GraphicsPaletteAddressing> writable_palette;
  std::string palette_address_limitation =
      "No loader-owned palette address mapping.";
  // True when editing a 4bpp project preview override rather than a 3bpp ROM
  // sheet. preview_pixels holds the 8x8 pixel indices (0..15) and
  // commit_preview_pixels pushes live updates back to the source editor.
  bool is_4bpp_preview = false;
  uint16_t preview_character_id = 0;
  std::array<uint8_t, 64> preview_pixels{};
  std::function<absl::Status(const std::array<uint8_t, 64>&)>
      commit_preview_pixels;

  std::string SourceOrientationLabel() const;
  bool IsHighHalf3bpp() const {
    return !is_4bpp_preview && writable_palette.has_value() &&
           writable_palette->half_offset >= 8;
  }
  std::string FormatBadge() const;
};

// A rendered object cell points at its actual physical source target. Cell
// coordinates are relative to the object's drawn bounds, in 8x8 tiles.
struct GraphicsSourceCell {
  int x = 0;
  int y = 0;
  size_t target = 0;
  bool hflip = false;
  bool vflip = false;
};

// Read-only validation against the owning session's current palette model.
// No fallback RGB lookup or palette/pixel mutation is performed.
absl::Status ValidateGraphicsPaletteAddressing(const GraphicsEditTarget& target,
                                               const zelda3::GameData* owner);
void ResolveGraphicsPaletteAddressing(
    GraphicsEditTarget& target, const zelda3::GameData* owner,
    const zelda3::PaletteAddressMap& addresses, int row, int half_offset);

// One navigation step requested by the focused editor. The source editor
// decides what the step means and re-resolves its whole context; nothing here
// writes pixels, palettes or the ROM.
struct GraphicsNavRequest {
  enum class Kind {
    kStepMap,           // delta = +/-1 on the displayed map
    kStepTile16,        // delta = +/-1 through the Tile16s used on that map
    kStepQuadrant,      // delta = +/-1 through the Tile16's quadrants
    kPickPreviewPixel,  // x,y = pixel of the source-owned preview image
    // Reversible palette-row preview of the focused quadrant. Never writes.
    kStepPalette,    // delta = +/-1 through the rows (wraps)
    kSetPalette,     // x = row 0..7 (a swatch click)
    kCancelPalette,  // drop the preview
    // The only palette request that writes: one native Tile16 history step.
    kApplyPalette,
    // Re-resolve the same target after a history step elsewhere. No write.
    kRefresh
  };
  Kind kind = Kind::kStepMap;
  int delta = 0;
  int x = 0;
  int y = 0;
};

// Read-only view of the focused quadrant's palette-row selector. Plain data
// that the source rebuilds with each re-resolved context; the panel only draws
// it and sends GraphicsNavRequest palette kinds back.
struct GraphicsPaletteView {
  bool available = false;
  std::string unavailable_reason;  // shown instead of the selector
  int saved = 0;                   // row stored in the Tile16 now
  int shown = 0;                   // row being drawn (preview or saved)
  bool dirty = false;              // shown != saved, Apply would write
  int swatch_count = 8;            // colors per row, 8 (3bpp) or 16 (4bpp)
  // Real colors of every row for this quadrant's sheet half or 4bpp override,
  // packed 0xAABBGGRR (ImGui IM_COL32 layout).
  std::array<std::array<uint32_t, 16>, 8> rows{};
  std::string scope;  // "Applies to every use of Tile16 $641 (3 on this map)"
};

// Session-local navigation and preview state, not ROM/project data. Callbacks
// belong to editors in the same EditorSet and are cleared on ROM replacement.
// Each surface can supply its own live renderer without another graphics cache.
struct GraphicsEditContext {
  const zelda3::GameData* owner = nullptr;
  std::string label;
  std::string limitation;
  zelda3::ResolvedGraphicsContext resolved;
  std::vector<GraphicsEditTarget> targets;
  size_t selected_target = 0;
  std::function<absl::StatusOr<usage_preview::PreviewImage>()> render_preview;
  std::function<void()> return_to_source;
  // Optional focused navigation. Called only between strokes. It may replace
  // the Graphics editor's source context, so callers must copy it first.
  std::function<absl::Status(const GraphicsNavRequest&)> navigate;
  // Short, human readable position, e.g. "Map $2A / Tile16 $641 / TL".
  std::string nav_summary;
  GraphicsPaletteView palette_nav;
  // Source history ordering. After a successful kApplyPalette the new context
  // hands out one marker to push on the Graphics history so Undo/Redo here
  // stays chronological with pixel strokes. The marker only delegates to the
  // source's own history and refuses when its step is not on top.
  std::function<std::unique_ptr<UndoAction>()> take_applied_history_step;
  // Bumped by the source whenever its history moved outside this panel. A
  // context whose value differs from `history_epoch_at_open` is stale.
  std::function<uint64_t()> history_epoch;
  uint64_t history_epoch_at_open = 0;
  // Cheap source-model identity for unsaved Tile16, placement, and object
  // edits. Sampled before rendering and again afterward because rendering can
  // itself advance a source cache revision. Never performs a ROM write.
  std::function<absl::StatusOr<uint64_t>()> preview_revision;
  // A physical world-specific jump must not silently retarget the source.
  // A pinned null world means shared art. Ordinary sources follow the editor.
  bool plane_pinned = false;
  std::optional<zelda3::GfxSheetWindowWorld> bound_world;
  std::string drawing_description;
  // Re-resolve display colors through the source loader without replacing
  // the selected raw sheet/tile or pending pixel edits.
  std::function<absl::Status(GraphicsEditContext&)> refresh_palettes;
  // Authoritative mutation boundary: resolve the owning live model, including
  // assignments and tile definitions. A cached preview is insufficient.
  // Missing callback means palette/pixel commands are unsupported.
  std::function<absl::Status(GraphicsEditContext&)> resolve_live_source;
  std::optional<uint64_t> palette_revision;
  std::string palette_error;
  int pattern_width = 0;
  int pattern_height = 0;
  std::vector<GraphicsSourceCell> pattern_cells;
  // A source-owned detached renderer. Supplied pixels never enter the store,
  // active room, undo history or ROM merely to draw an art candidate.
  std::function<absl::StatusOr<usage_preview::PreviewImage>(
      const std::map<uint16_t, std::vector<uint8_t>>&)>
      render_staged_preview;
  // Advisory only. Never use a partial scan to allocate or overwrite art.
  std::function<absl::StatusOr<std::string>(
      std::optional<zelda3::GfxSheetWindowWorld>)> query_tile_users;
  // Only Undo/Redo use this resolver. The command separately checks each
  // edited byte against its expected before/after value before writing.
  std::function<absl::Status(GraphicsEditContext&)> resolve_history_source;
  std::string tile_users;
};

// Applies fresh colors only when the source still addresses the same tiles.
// A source assignment change requires reopening rather than silently redirecting
// a pending stroke or paste to a different sheet.
absl::Status UpdateGraphicsContextPalettes(GraphicsEditContext& context,
                                           GraphicsEditContext refreshed);

// The room must already have its entrance context applied and be prepared for
// rendering. Animated spans are omitted until they have explicit source maps.
absl::StatusOr<GraphicsEditContext> MakeDungeonGraphicsEditContext(
    const zelda3::Room& room, const zelda3::RoomObject& object,
    const zelda3::GameData* owner);

// Same contract for dungeon doors: uses ObjectDrawer door tracing to populate
// every rendered door Tile8 cell into `targets` and `pattern_cells`.
absl::StatusOr<GraphicsEditContext> MakeDungeonDoorGraphicsEditContext(
    const zelda3::Room& room, const zelda3::Room::Door& door,
    const void* owner);

// Whole-sheet edit context for an Overworld static graphics slot (0..7) on
// `map`, preserving its role, CGRAM row, half-offset, and map palette.
absl::StatusOr<GraphicsEditContext> MakeOverworldSlotGraphicsEditContext(
    const zelda3::OverworldMap& map, int slot, const zelda3::GameData* owner,
    std::optional<int> palette_row_override = std::nullopt);

// Whole-sheet edit context for a Dungeon room graphics slot (0..15) on `room`,
// preserving BG half-offset/rendered palette (0..7) or sprite CGRAM palette
// (8..15) and slot role metadata.
absl::StatusOr<GraphicsEditContext> MakeDungeonSlotGraphicsEditContext(
    const zelda3::Room& room, int slot, const zelda3::GameData* owner,
    std::optional<int> palette_row_override = std::nullopt);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_GRAPHICS_EDIT_CONTEXT_H_
