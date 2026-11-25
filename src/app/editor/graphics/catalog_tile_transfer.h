#ifndef YAZE_APP_EDITOR_GRAPHICS_CATALOG_TILE_TRANSFER_H_
#define YAZE_APP_EDITOR_GRAPHICS_CATALOG_TILE_TRANSFER_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core/sheet_associations.h"

namespace yaze::zelda3 {
struct GameData;
}

namespace yaze::editor {

class GraphicsEditorState;
class UndoManager;

struct CatalogAssemblyCell {
  int x = 0, y = 0, page = 0, page_tile = 0;
  bool h = false, v = false;

  bool operator==(const CatalogAssemblyCell&) const = default;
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
};

// Reads schema_version 1 references. Paths resolve relative to the catalog.
// Sheet bytes and their local source ROM must match their recorded hashes.
// Existing raw_path references retain their trusted, hash-checked source paths.
// New source_kind "indexed-png" references require checked 128x32 pages inside
// the catalog directory (or its explicit asset_root). Each page becomes one
// source; asset_id and page identify its logical multi-page assembly. A page
// binary_path must be 64 SNES planar tiles at the reference bpp that decode to
// the page's indices. resources_bound must be false when present.
// resource_kind ("overworld-tile", "dungeon-tile", "interior-tile",
// "sprite-pose", "other-sheet") is explicit or derives from category.
// Unrecognized fields are ignored. Entries without sheet payloads and
// explicitly non-sheet references are skipped.
absl::StatusOr<std::vector<CatalogSheetSource>> LoadCatalogSheetSources(
    const std::string& filename);

struct CatalogSourceFilter {
  std::optional<CatalogResourceKind> kind;
  // Palette view: sources that declare their own palette.
  bool palettes_only = false;
  std::string group, category, search;
};

// Case-insensitive search covers names, IDs and provenance text.
bool CatalogSourceMatches(const CatalogSheetSource& source,
                          const CatalogSourceFilter& filter);

// ROM sheet writers accept 3bpp catalog pages only.
absl::Status ValidateCatalogSourceForRomSheet(const CatalogSheetSource& source);

struct CatalogAssetPreview {
  int width = 0, height = 0, bpp = 3;
  std::vector<uint8_t> indexed_pixels;
  std::vector<uint16_t> palette;
};

// Reconstructs the complete logical asset from page-local 8x8 cells, including
// H/V flips. No page-local tile number is interpreted as a ROM tile ID.
absl::StatusOr<CatalogAssetPreview> AssembleCatalogAsset(
    const std::vector<CatalogSheetSource>& sources,
    const std::string& asset_id);

struct CatalogTileTransferPlan {
  uint16_t sheet_id;
  std::vector<uint8_t> before_pixels, after_pixels;
  std::vector<int> changed_tiles;
  // UI binds owner and the store revision when retaining the preview.
  const zelda3::GameData* destination_owner = nullptr;
  uint64_t destination_revision = 0;
};

// Copies the selected row-major 8x8 tile IDs in the supplied order into
// contiguous destination tile IDs, or preserves their source bounding-box layout
// when preserve_layout is true. Indices and unselected pixels survive.
absl::StatusOr<CatalogTileTransferPlan> PreviewCatalogTileTransfer(
    uint16_t destination_sheet, const std::vector<uint8_t>& destination_pixels,
    const std::vector<uint8_t>& source_pixels,
    const std::vector<int>& source_tiles, int first_destination_tile,
    bool preserve_layout = false);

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
