#ifndef YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_GRAPHICS_CONTEXT_H_
#define YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_GRAPHICS_CONTEXT_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/graphics/graphics_edit_context.h"
#include "app/editor/registry/undo_manager.h"
#include "app/gfx/types/snes_tile.h"
namespace yaze::zelda3 {
class OverworldMap;
}
namespace yaze::editor {
// Resolved palette group, palette index, and optional color index for an
// overworld map area or specific Tile16 quadrant.
struct OverworldPaletteTarget {
  std::string group_name;  // "ow_main", "ow_aux", or "ow_animated"
  int palette_index = 0;
  int color_index = -1;   // -1 when opening the area's whole palette
  std::string window_id;  // "palette." + group_name
};

absl::StatusOr<GraphicsEditContext> MakeSubscreenGraphicsContext(
    const zelda3::OverworldMap& source, const gfx::Tile16& tile,
    int overlay, bool background, int tile_id, int quadrant,
    const zelda3::GameData* owner);

// This page uses a copied renderer. Its template index is never a destination.
absl::StatusOr<GraphicsEditContext> MakeMinishGraphicsContext(
    const zelda3::OverworldMap& source, const gfx::Tile16& tile,
    int page, int tile_id, int quadrant, const zelda3::GameData* owner);
// Uses the selected map's loaded sheet slots and exact raw-index palette.
// Resolves 4bpp project preview overrides directly when present in
// map.graphics_preview(), and otherwise resolves the underlying 3bpp sheet.
absl::StatusOr<GraphicsEditTarget> ResolveOverworldQuadrantTarget(
    const zelda3::OverworldMap& map, const gfx::Tile16& tile16, int tile16_id,
    int quadrant, const zelda3::GameData* owner);
// Opens the requested quadrant first and includes every other editable
// quadrant, retaining separate palette/flip context for each use.
absl::StatusOr<GraphicsEditContext> MakeOverworldGraphicsEditContext(
    const zelda3::OverworldMap& map, const gfx::Tile16& tile16, int tile16_id,
    int quadrant, const zelda3::GameData* owner);
// Resolves one Tile8 on the selected map using the chosen palette row (0-7).
absl::StatusOr<GraphicsEditTarget> ResolveOverworldTile8Target(
    const zelda3::OverworldMap& map, int tile8_id, int palette_row,
    const zelda3::GameData* owner);
// Opens a single Tile8's backing sheet in the selected map's live palette.
absl::StatusOr<GraphicsEditContext> MakeOverworldTile8GraphicsEditContext(
    const zelda3::OverworldMap& map, int tile8_id, int palette_row,
    const zelda3::GameData* owner);
// Resolves the writable palette group, palette index, and optional color index
// for an overworld map area (falling back to ow_main / render_main_palette).
absl::StatusOr<OverworldPaletteTarget> ResolveOverworldPaletteTarget(
    const zelda3::OverworldMap& map, std::optional<gfx::Tile16> tile16,
    int quadrant, const zelda3::GameData* owner);

// ---- Focused navigation (pure; no ROM, palette or pixel access) ------------
// A focused Tile16 quadrant position. quadrant: 0=TL 1=TR 2=BL 3=BR.
struct OverworldNavState {
  int map_id = 0;
  int tile16_id = 0;
  int quadrant = 0;
};
// Sorted unique Tile16 ids placed on `map_id`'s 32x32 block of its world grid
// (grid is indexed [x][y], as Overworld::GetMapTiles).
std::vector<int> UsedTile16IdsOnMap(
    const std::vector<std::vector<uint16_t>>& world_tiles, int map_id);
// Cyclic +/-1 step inside the map's own world (0 Light, 1 Dark, 2 Special),
// never past `map_count`.
int StepOverworldMapId(int map_id, int delta, int map_count);
// Tile16 and quadrant under a pixel of the 512x512 map preview. nullopt when
// the pixel is outside the map or the cell holds no valid Tile16.
std::optional<OverworldNavState> PickOverworldPreviewPixel(
    const std::vector<std::vector<uint16_t>>& world_tiles, int map_id, int px,
    int py, int tile16_count);
// Resolves one request to the next position. Map steps keep Tile16/quadrant so
// the same art can be compared across maps. `world_tiles` is the CURRENT map's
// world grid. The caller re-resolves the result through
// MakeOverworldGraphicsEditContext.
absl::StatusOr<OverworldNavState> ResolveOverworldNavigation(
    const OverworldNavState& current, const GraphicsNavRequest& request,
    const std::vector<std::vector<uint16_t>>& world_tiles, int map_count,
    int tile16_count);
std::string FormatOverworldNavSummary(const OverworldNavState& state);

// ---- Focused quadrant palette preview (pure; never writes) ------------------
// `tile` with `quadrant`'s palette row replaced. Out-of-range input is a no-op.
gfx::Tile16 WithOverworldQuadrantPalette(gfx::Tile16 tile, int quadrant,
                                         int row);
// Next preview row for a palette request. nullopt means "no preview" (Cancel,
// Apply, or a request that lands on the saved row). Steps start from the row
// being shown and wrap through 0..7.
std::optional<int> ResolveOverworldPalettePreview(
    int saved_row, std::optional<int> preview_row,
    const GraphicsNavRequest& request);
// Cells of the map's 32x32 block that display `tile16_id` (grid is [x][y]).
int CountTile16UsesOnMap(const std::vector<std::vector<uint16_t>>& world_tiles,
                         int map_id, int tile16_id);
// Selector data: real colors of all eight rows for this quadrant's sheet half
// (or 4bpp override), saved/shown rows and the shared-scope sentence.
// `saved_tile` must be the tile as stored, not with the preview applied.
GraphicsPaletteView BuildOverworldPaletteView(const zelda3::OverworldMap& map,
                                              const gfx::Tile16& saved_tile,
                                              int tile16_id, int quadrant,
                                              std::optional<int> preview_row,
                                              int uses_on_map,
                                              const zelda3::GameData* owner);

// --- Palette Apply ordering -------------------------------------------------
// The Tile16 write lives in the source (Overworld) history. The Graphics
// history gets one marker so Undo/Redo here is chronological with pixel
// strokes. The marker never owns data: it names the source step it expects on
// top, and refuses (leaving both stacks untouched) when anything else is.
struct PaletteHistoryRecord {
  size_t undo_depth = 0;    // source undo size right after the Apply
  std::string description;  // source undo description right after the Apply
  // Unique per Apply within one link, never reused (not a pointer). A marker
  // acts only while the link still lists its id as resident.
  uint64_t id = 0;
  bool undone = false;  // link-side: this step was undone by its own marker
};
// Owned by the source editor; markers hold only a weak_ptr, so a destroyed
// source session turns every marker into a harmless no-op.
struct PaletteHistoryLink {
  UndoManager* history = nullptr;
  uint64_t epoch = 0;  // bumped when a marker moved the source history
  std::optional<PaletteHistoryRecord> pending;  // handed to the next context
  // Before the guard: finalize pending source edits (they may push history).
  // A failure aborts the step. Optional.
  std::function<absl::Status()> prepare;
  // After a successful source Undo/Redo: refresh dependent source state.
  std::function<void()> finished;
  // Applies this link still believes sit in the source history (newest last).
  std::vector<PaletteHistoryRecord> live;
  uint64_t next_id = 1;

  // Register a fresh Apply that left the source undo stack at `undo_depth`.
  // A new push at this depth proves every record at or above it was vacated
  // (undone natively, then replaced), so those markers become inert. This is
  // what stops "Apply A, undo A in the source, Apply B (same description and
  // depth)" from letting A's marker pop B.
  PaletteHistoryRecord RecordApply(size_t undo_depth, std::string description);
  // Drop records the source history can no longer hold. Cheap; call once per
  // source frame and before every guarded step.
  void Observe();
  PaletteHistoryRecord* Find(uint64_t id);
};
enum class PaletteHistoryState { kReady, kStale, kBlocked };
// kReady: this record's step is exactly the top undo (or redo) entry.
// kStale: the source history was cleared/shorter, so it can never match.
// kBlocked: newer source edits sit above it; undo those in the source first.
PaletteHistoryState ClassifyPaletteHistory(const UndoManager& history,
                                           const PaletteHistoryRecord& record,
                                           bool redo);
std::unique_ptr<UndoAction> MakeAppliedPaletteStep(
    std::weak_ptr<PaletteHistoryLink> link, PaletteHistoryRecord record,
    std::string label);
}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_OVERWORLD_GRAPHICS_CONTEXT_H_
