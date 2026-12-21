#ifndef YAZE_APP_EDITOR_GRAPHICS_CATALOG_TILE_TRANSFER_H_
#define YAZE_APP_EDITOR_GRAPHICS_CATALOG_TILE_TRANSFER_H_

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/catalog_search.h"
#include "core/sheet_associations.h"

namespace yaze::zelda3 {
struct GameData;
enum class GfxSheetWindowWorld : uint8_t;
}  // namespace yaze::zelda3

namespace yaze::editor {

class GraphicsEditorState;
class UndoManager;

struct CatalogAssemblyCell {
  int x = 0, y = 0, page = 0, page_tile = 0;
  bool h = false, v = false;

  bool operator==(const CatalogAssemblyCell&) const = default;
};

// A source-art crop or bounding box in pixels.
struct CatalogArtRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  bool operator==(const CatalogArtRect&) const = default;
};

enum class CatalogResourceKind {
  kOtherSheet,
  kOverworldTile,
  kDungeonTile,
  kInteriorTile,
  kSpritePose,
};

const char* CatalogResourceKindName(CatalogResourceKind kind);

struct CatalogSheetSource {
  // Keep these first four fields compatible with existing sheet consumers.
  std::string id, title, source_path;
  std::vector<uint8_t> indexed_pixels;
  std::string asset_id, group, name, category, material, game, source_kind;
  std::string credit, source_sha256, preview_path, source_origin, page_sha256;
  int bpp = 3, page = 0, page_count = 1;
  // Logical asset dimensions; the editable source page remains 128x32.
  int pixel_width = 128, pixel_height = 32;
  std::vector<uint16_t> palette;
  std::vector<CatalogAssemblyCell> assembly;
  // A catalog describes detached art, never a native resource allocation.
  bool resources_bound = false;
  CatalogResourceKind resource_kind = CatalogResourceKind::kOtherSheet;
  // Optional research provenance. Non-string values are ignored.
  std::string notes, conversion, behavior_status, provenance_status;
  std::string identification_confidence, source_url;
  bool color_reduction = false;
  // Planar page bytes, decoded at bpp and checked against the indexed page.
  std::string binary_path, binary_sha256;
  // Optional workflow status and associative links.
  std::string status;
  std::vector<core::AssociationLink> linked_maps;
  std::vector<core::AssociationLink> linked_rooms;
  std::vector<core::AssociationLink> linked_sprites;
  std::vector<core::AssociationLink> linked_sheets;
  std::vector<std::string> planning_targets;
  // MCGFX / GBC object catalog metadata & editable bounding-box provenance.
  std::string symmetry_mode;
  std::string alignment_note;
  CatalogArtRect source_bbox;
  std::string catalog_entry_id;
  std::string catalog_file_path;
  double h_sym = 0.0;
  double v_sym = 0.0;
  std::string system;
  std::vector<std::string> alttp_target_classes;
  bool is_mcgfx_entry = false;
  std::string resolved_source_sheet_path;
  std::string rebuild_spec_json;
  std::string assembly_parts_json;
};

// Reads schema_version 1 references and mcgfx_catalog v1 object catalogs
// (single JSON file, index JSON, or a directory containing catalog JSONs).
// For schema_version 1 references, paths resolve relative to the catalog and
// hashes are verified strictly. For mcgfx_catalog v1 JSONs, entries resolve
// source_sheet via sheet_inventory / source_roots / relative paths and
// reconstruct previews using bbox + symmetry_mode (full, mirror_h_half,
// mirror_v_half, subtile_8px) and optional rebuild_spec / assembly_parts.
absl::StatusOr<std::vector<CatalogSheetSource>> LoadCatalogSheetSources(
    const std::string& filename);

// Updates ONLY the matching entry's bbox and symmetry_mode (and tile_dims if
// present and 8px-aligned) inside an mcgfx_catalog v1 JSON file while
// preserving formatting, key ordering, and all other fields/entries.
absl::Status SaveCatalogEntryBbox(const std::string& catalog_file_path,
                                  const std::string& entry_id,
                                  const CatalogArtRect& new_bbox,
                                  const std::string& symmetry_mode);

struct CatalogSourceFilter {
  std::optional<CatalogResourceKind> kind;
  // Palette view: sources that declare their own palette.
  bool palettes_only = false;
  std::string group, category, search;
};

// Parse once per browser frame, not once per catalog page.
bool CatalogSourceMatches(const CatalogSheetSource& source,
                          const CatalogSourceFilter& filter,
                          const core::CatalogSearch& search);
bool CatalogSourceMatches(const CatalogSheetSource& source,
                          const CatalogSourceFilter& filter);

// ROM sheet writers accept 3bpp catalog pages only.
absl::Status ValidateCatalogSourceForRomSheet(const CatalogSheetSource& source);

struct CatalogAssetPreview {
  int width = 0, height = 0, bpp = 3;
  std::vector<uint8_t> indexed_pixels;
  std::vector<uint16_t> palette;
  bool is_rgba = false;
  std::vector<uint8_t> rgba_pixels;
  // Metadata-only MCGFX previews also have a transparent canvas.
  bool rgba_source_loaded = false;
  // Detached catalog page IDs and assembly coordinates, never ROM IDs.
  std::vector<std::string> page_ids;
  std::vector<CatalogAssemblyCell> source_cells;
};

// Reconstructs the complete logical asset from page-local 8x8 cells, including
// H/V flips (or from source_sheet + bbox + symmetry_mode for MCGFX entries).
// No page-local tile number is interpreted as a ROM tile ID.
absl::StatusOr<CatalogAssetPreview> AssembleCatalogAsset(
    const std::vector<CatalogSheetSource>& sources,
    const std::string& asset_id);

// Resolve a new snapshot for each review or commit. Neither catalog nor
// sheet timestamps establish that the previously reviewed pixels still match.
// Revalidate the physical page, or the assembled preview with its current
// local adjustments. Never reuse the hover cache at a write boundary.
absl::Status CheckCatalogCopySource(const std::string& path,
                                    const CatalogSheetSource& selected,
                                    const CatalogAssetPreview* image,
                                    const CatalogArtRect& bbox,
                                    const std::string& symmetry, bool mirror_h,
                                    bool mirror_v);

absl::StatusOr<CatalogAssetPreview> ReadCatalogAssetForReview(
    const std::string& filename, const std::string& asset_id);

// Reconstructs a live preview from an MCGFX catalog source using an explicit
// source-sheet bounding box and symmetry_mode (full, mirror_h_half,
// mirror_v_half, subtile_8px). Rebuilds both crisp RGBA pixels and quantized
// 3bpp indexed pixels.
absl::StatusOr<CatalogAssetPreview> BuildMcgfxAssetPreview(
    const CatalogSheetSource& source, const CatalogArtRect& bbox,
    const std::string& symmetry_mode, bool use_assembly_parts = true);

// Applies half-canvas horizontal (left->right) and/or vertical (top->bottom)
// mirroring in place on both RGBA and indexed pixels of a preview image.
void ApplyCatalogPreviewMirror(CatalogAssetPreview& preview, bool mirror_h,
                               bool mirror_v);

// Returns the decoded/header width and height of an MCGFX source sheet PNG if
// resolved on disk, or std::nullopt when unavailable.
std::optional<std::pair<int, int>> InspectMcgfxSourceSheetSize(
    const CatalogSheetSource& source);

struct CatalogTileTransferPlan {
  uint16_t sheet_id;
  std::vector<uint8_t> before_pixels, after_pixels;
  std::vector<int> changed_tiles;
  // UI binds owner and the store revision when retaining the preview.
  const zelda3::GameData* destination_owner = nullptr;
  uint64_t destination_revision = 0;
  std::optional<zelda3::GfxSheetWindowWorld> destination_world;
};

// Capture the physical destination, including the world behind a shared ID.
absl::Status BindCatalogDestination(CatalogTileTransferPlan& plan,
                                    const GraphicsEditorState& state);

// Copies the selected row-major 8x8 tile IDs in the supplied order into
// contiguous destination tile IDs, or preserves their source bounding-box layout
// when preserve_layout is true. Indices and unselected pixels survive.
absl::StatusOr<CatalogTileTransferPlan> PreviewCatalogTileTransfer(
    uint16_t destination_sheet, const std::vector<uint8_t>& destination_pixels,
    const std::vector<uint8_t>& source_pixels,
    const std::vector<int>& source_tiles, int first_destination_tile,
    bool preserve_layout = false);

// Nonblank destination tiles whose pixels the preview would replace.
absl::StatusOr<std::vector<int>> CatalogOccupiedChanges(
    const CatalogTileTransferPlan& plan);

absl::Status ValidateCatalogTilePlan(const CatalogTileTransferPlan& plan);

// UI binds destination_owner and destination_revision when retaining a preview.
// Apply requires that owner/revision, selected sheet, no floating selection,
// matching before_pixels,
// and an UndoManager.
// Commits one GraphicsPixelEditAction; a no-op creates no history entry.
absl::Status ApplyCatalogTileTransfer(const CatalogTileTransferPlan& plan,
                                      GraphicsEditorState& state,
                                      UndoManager* undo_manager);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_CATALOG_TILE_TRANSFER_H_
