#ifndef YAZE_APP_EDITOR_GRAPHICS_CATALOG_TILE_BROWSER_H_
#define YAZE_APP_EDITOR_GRAPHICS_CATALOG_TILE_BROWSER_H_

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "app/editor/graphics/catalog_object_transfer.h"
#include "app/editor/graphics/catalog_palette_preview.h"
#include "app/editor/graphics/catalog_tile_transfer.h"
#include "app/editor/graphics/pixel_index_command.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/drag_drop.h"
#include "core/catalog_placement.h"
#include "util/indexed_png.h"

namespace yaze::editor {
class GraphicsEditorState;
class UndoManager;

// Transient source selection; authored pixels remain in the session sheet store.
struct CatalogTileBrowserState {
  CatalogTileBrowserState() = default;
  ~CatalogTileBrowserState();
  CatalogTileBrowserState(const CatalogTileBrowserState&) = delete;
  CatalogTileBrowserState& operator=(const CatalogTileBrowserState&) = delete;
  std::string path;
  std::string project_art_catalog_path;
  std::string loaded_path;
  std::string search;
  std::string group_filter, category_filter;
  // 0 shows every kind; see CatalogKindFilterOptions in the browser.
  int kind_filter = 0;
  std::string palette_search;
  std::string status;
  std::vector<CatalogSheetSource> sources;
  std::vector<CatalogPreviewPalette> palettes;
  int source = -1;
  int palette = -1;  // -1 grayscale, -2 destination, -3 source asset colors.
  int first_destination_tile = 0;
  int placement_first = 0;
  std::optional<core::CatalogPlacement> placement;
  int last_source_tile = -1;
  int drag_start = -1;
  bool preserve_layout = true;
  std::set<int> selected;
  std::optional<CatalogTileTransferPlan> pending;
  const void* destination_owner = nullptr;
  int destination_sheet = -1;
  bool default_attempted = false;
  bool show_hover_details_ = false;
  bool show_grid_8x8 = false;
  bool show_grid_16x16 = false;
  bool mirror_h_preview = false;
  bool mirror_v_preview = false;
  CatalogArtRect nudge_bbox;
  std::string nudge_symmetry_mode;
  std::optional<std::pair<int, int>> active_sheet_size;
  std::string asset_cache_id;
  std::optional<CatalogAssetPreview> asset_preview;
  CatalogArtRect art_selection;
  int art_drag_x = -1, art_drag_y = -1;
  std::optional<PixelIndexPlan> object_pending;
  std::optional<uint64_t> candidate_source_revision;
  std::string candidate_source_id;
  CatalogArtRect candidate_selection;
  gfx::Bitmap staged_bitmap;
  gui::Canvas staged_canvas{"CatalogStagedPreview", ImVec2(256, 256),
                            gui::CanvasGridSize::k8x8};
  std::function<void(const std::string& file_path, const std::string& label)>
      open_file_in_image_import;
  std::function<void(util::PngImage png, const std::string& label, int bpp)>
      open_png_in_image_import;
};

// Transactional browser commands shared with automated UI tests. A failed
// catalog load retains the prior loaded library and candidate. Try is detached;
// Apply uses the existing fixed-palette multi-sheet pixel transaction.
absl::Status LoadCatalogTileBrowser(CatalogTileBrowserState& browser,
                                    const std::string& filename);
absl::Status TryCatalogArtOnObject(CatalogTileBrowserState& browser,
                                   GraphicsEditorState& destination);
absl::Status ApplyCatalogArtToObject(CatalogTileBrowserState& browser,
                                     GraphicsEditorState& destination,
                                     UndoManager& history);
void CancelCatalogArtPreview(CatalogTileBrowserState& browser);
absl::Status ValidateCatalogArtPreview(CatalogTileBrowserState& browser,
                                       const GraphicsEditorState& destination);

struct CatalogTileBrowserFocusRequest {
  std::string search;
  std::string asset_id_or_name;
  std::optional<CatalogResourceKind> kind;
  bool palettes_only = false;
  std::string catalog_path;
};

void RequestCatalogTileBrowserFocus(
    const CatalogTileBrowserFocusRequest& request);
std::optional<CatalogTileBrowserFocusRequest>
ConsumeCatalogTileBrowserFocusRequest();
void ClearCatalogTileBrowserFocusRequest();

int FindCatalogSourceMatchIndex(const std::vector<CatalogSheetSource>& sources,
                                const std::string& query);
int CatalogKindFilterIndexFor(std::optional<CatalogResourceKind> kind,
                              bool palettes_only = false);
bool HasActiveCatalogFilters(const CatalogTileBrowserState& browser);
void ClearCatalogFilters(CatalogTileBrowserState& browser);

void DrawCatalogTileBrowser(CatalogTileBrowserState& browser,
                            GraphicsEditorState& destination,
                            UndoManager* undo_manager,
                            const std::string& destination_usage);

// Resolves a YAZE_CATALOG_ART drag payload into its assembled indexed pixels.
absl::StatusOr<CatalogAssetPreview> ResolveCatalogArtPayload(
    const gui::CatalogArtDragPayload& payload);
}  // namespace yaze::editor
#endif
