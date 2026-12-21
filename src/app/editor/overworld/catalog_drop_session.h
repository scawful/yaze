#ifndef YAZE_APP_EDITOR_OVERWORLD_CATALOG_DROP_SESSION_H_
#define YAZE_APP_EDITOR_OVERWORLD_CATALOG_DROP_SESSION_H_

// Pure, editor-independent logic for "drop catalog art on the overworld map".
//
// The canvas receiver only records a drop. Everything here is a function of
// values handed in (no overworld, ROM, ImGui frame or planner globals), so the
// review/commit rules are unit-testable with injected resolver and planner
// callbacks:
//
//   drop  -> BuildCatalogDropReview()   (read only; nothing is written)
//   Place -> RecheckCatalogDropReview() (re-resolve + re-plan + compare)
//         -> BuildCatalogDropStencil()  (expected/proposed cells for the
//                                        existing guarded map transaction)

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/graphics/catalog_tile_transfer.h"
#include "app/editor/overworld/catalog_drop_plan.h"
#include "app/gui/core/drag_drop.h"
#include "core/guarded_tile_cell.h"

namespace yaze::editor {

/// Physical destination: the map under the cursor when the drop was released,
/// never the selected or pinned map.
struct CatalogDropTarget {
  int map_id = -1;
  int parent_map_id = -1;
  int world = 0;
  int tile_x = 0;  // World Tile16 cell under the cursor (0..255).
  int tile_y = 0;
};

/// Live facts about the destination map that decide whether the planner's
/// result would match what the game renders. Any refusal is shown verbatim.
struct CatalogDropDestinationFacts {
  bool lyra_preview = false;
  bool project_terrain = false;
  bool map_present = false;
  bool map_built = false;
  bool graphics_loaded = false;  // >= 65536 resolved pixels, >= 128 colors.
  bool graphics_display_override = false;
  bool unpublished_graphics_draft = false;
  bool world_displayed = true;
};

/// First reason the destination cannot be trusted, or nullopt when it can.
std::optional<std::string> CatalogDropDestinationRefusal(
    const CatalogDropDestinationFacts& facts);

/// Where the art lands inside the destination's parent area.
struct CatalogDropGeometry {
  int world = 0;
  int parent_map_id = -1;
  int origin_x = 0;  // Parent area origin in world Tile16 cells.
  int origin_y = 0;
  int area_width = 0;  // Area size in Tile16 cells (32 or 64).
  int area_height = 0;
  int anchor_x = 0;  // Top-left of the art inside the area grid.
  int anchor_y = 0;
  int cells_w = 0;  // Art footprint in Tile16 cells (rounded up).
  int cells_h = 0;
};

/// Resolves the anchor of an art of `art_width` x `art_height` pixels dropped
/// on world cell (tile_x, tile_y). Refuses a footprint that leaves the parent
/// area: the planner only sees that area's grid, so nothing is clamped or
/// silently moved.
absl::StatusOr<CatalogDropGeometry> ResolveCatalogDropGeometry(
    const CatalogDropTarget& target, int area_width, int area_height,
    int art_width, int art_height);

/// Crops the resolved asset to the rectangle the payload dragged.
absl::StatusOr<CatalogAssetPreview> CropCatalogAssetToPayload(
    const CatalogAssetPreview& asset,
    const gui::CatalogArtDragPayload& payload);

/// Everything compared between the reviewed plan and the plan recomputed at
/// Place. A mismatch in any member refuses the commit.
struct CatalogDropFingerprint {
  const void* owner = nullptr;  // GameData the context was captured from.
  std::string catalog_path;     // Catalog "page".
  std::string source_id;
  int src_x = 0, src_y = 0, src_w = 0, src_h = 0, src_bpp = 0;
  uint64_t art = 0;          // Cropped catalog pixels and palette.
  uint64_t destination = 0;  // Characters, palette and Tile16 definitions.
  int world = 0;
  int map_id = -1;
  int parent_map_id = -1;
  int anchor_x = 0, anchor_y = 0;
  int grid_width = 0, grid_height = 0;
  uint64_t footprint = 0;  // Tile16 IDs under the footprint.
  uint64_t grid = 0;       // Whole parent-area grid.
  uint64_t plan = 0;       // Stamp, preview pixels, counts and reason.

  bool operator==(const CatalogDropFingerprint&) const = default;
};

/// Names the first member that differs ("owner", "catalog page", ...), or
/// nullopt when the fingerprints match.
std::optional<std::string> CatalogDropStaleReason(
    const CatalogDropFingerprint& reviewed, const CatalogDropFingerprint& now);

/// External dependencies, injected so tests need no catalog files or planner.
struct CatalogDropServices {
  std::function<absl::StatusOr<CatalogAssetPreview>(
      const gui::CatalogArtDragPayload&)>
      resolve_art;
  std::function<absl::StatusOr<CatalogDropPlan>(
      const CatalogAssetPreview&, const ProjectGraphicsImportContext&, int,
      int)>
      plan;
};

/// One reviewed drop. Holds copies only; it never refers to live editor data.
struct CatalogDropReview {
  gui::CatalogArtDragPayload payload;
  CatalogDropTarget target;
  CatalogDropGeometry geometry;
  CatalogAssetPreview art;  // Cropped to the payload.
  ProjectGraphicsImportContext context;
  CatalogDropPlan plan;
  CatalogDropFingerprint fingerprint;
  // Why Place is unavailable (planner reason, planner error, or a rule below).
  std::optional<std::string> blocked;
  bool preview_valid = false;  // plan.rgba matches the stamp size.
  int preview_width = 0;       // Pixels.
  int preview_height = 0;
};

/// Read-only: resolves the art, crops it, plans it against `context` and
/// fingerprints the result. Resolve/crop/geometry failures are returned;
/// planner failures and blocked plans are recorded in `blocked`.
absl::StatusOr<CatalogDropReview> BuildCatalogDropReview(
    const gui::CatalogArtDragPayload& payload, const CatalogDropTarget& target,
    ProjectGraphicsImportContext context, const CatalogDropServices& services);

/// Rules a plan must satisfy to be placed as an exact reuse: placeable, no new
/// characters or definitions, no resource or palette change, definitions that
/// already equal the live ones, and a stamp of the reviewed footprint.
std::optional<std::string> CatalogDropPlanRefusal(
    const CatalogDropPlan& plan, const ProjectGraphicsImportContext& context,
    const CatalogDropGeometry& geometry);

/// Re-resolves the art and re-plans against a freshly captured `context`.
/// Fails with FailedPrecondition naming the first stale member, or with the
/// recomputed block reason. The returned review is the one to commit.
absl::StatusOr<CatalogDropReview> RecheckCatalogDropReview(
    const CatalogDropReview& reviewed, ProjectGraphicsImportContext context,
    const CatalogDropServices& services);

struct CatalogDropCell {
  int map_id = 0;
  GuardedTileCell cell;  // Map-local x/y, expected (live) and proposed IDs.
};

/// Opaque stamp cells as guarded cells; transparent cells are skipped so the
/// current Tile16 stays. `expected` is the live ID from `review.context.grid`.
absl::StatusOr<std::vector<CatalogDropCell>> BuildCatalogDropStencil(
    const CatalogDropReview& review);

/// "reused cells 12 | reused characters 9 | new characters 0 | ..."
std::string CatalogDropCountsLine(const CatalogDropPlan& plan);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_CATALOG_DROP_SESSION_H_
