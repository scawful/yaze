#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_OBJECT_SELECTOR_H
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_OBJECT_SELECTOR_H

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "app/editor/dungeon/ui/workbench/dungeon_browser.h"

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/dungeon/custom_object_create_dialog.h"
#include "app/editor/dungeon/dungeon_room_store.h"
#include "app/editor/editor.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/canvas/canvas.h"
#include "rom/rom.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"
#include "zelda3/game_data.h"
// object_renderer.h removed - using ObjectDrawer for production rendering
#include "imgui/imgui.h"
#include "zelda3/dungeon/dungeon_object_registry.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/object_tile_editor.h"

namespace yaze {
namespace editor {

class ObjectTileEditorPanel;
struct DungeonObjectSelectorTestAccess;

struct DungeonObjectSelectorGridLayout {
  int columns = 1;
  float item_size = 1.0f;
  float leading_inset = 0.0f;
};

struct DungeonObjectPreviewFit {
  bool valid = false;
  float x = 0.0f;
  float y = 0.0f;
  float width = 0.0f;
  float height = 0.0f;
};

// Pure responsive-layout helpers shared by the selector and its unit tests.
DungeonObjectSelectorGridLayout ResolveDungeonObjectSelectorGridLayout(
    float available_width, float preferred_item_size, float item_spacing,
    float min_item_size = 32.0f);
DungeonObjectSelectorGridLayout ResolveObjectPreviewGrid(float width,
                                                         float preferred,
                                                         float spacing);
DungeonObjectPreviewFit ResolveDungeonObjectPreviewFit(float source_width,
                                                       float source_height,
                                                       float box_width,
                                                       float box_height);
bool MatchesDungeonObjectStreamFilter(int object_id, int selected_filter);
bool IsDungeonCustomObjectRuntimeSlot(int object_id, int subtype);
bool IsMinecartGraphicsRuntimeSlot(int object_id, int subtype);
std::string GetDungeonCustomObjectSlotName(int object_id, int subtype);

// ---------------------------------------------------------------------------
// Expanded ($F7) object browser helpers. Pure functions shared by the selector
// and its unit tests; none of them touch ImGui.
// ---------------------------------------------------------------------------

// Resolves the expanded entity catalog shared by dungeon UI surfaces. Order:
// injected catalog, process-wide active catalog, then a catalog decoded
// lazily from the loaded ROM (OOSO/OOSD tables). Returns null when none exists.
class ExpandedCatalogLookup {
 public:
  void SetInjected(const zelda3::ExpandedEntityCatalog* catalog) {
    injected_ = catalog;
  }
  const zelda3::ExpandedEntityCatalog* Resolve(const Rom* rom);
  // Same lookup, but the result keeps a ROM-decoded catalog alive for holders
  // (such as the canvas door handler) that outlive one frame. Injected and
  // active catalogs are returned as non-owning pointers.
  std::shared_ptr<const zelda3::ExpandedEntityCatalog> ResolveShared(
      const Rom* rom);
  void Invalidate();

 private:
  const zelda3::ExpandedEntityCatalog* injected_ = nullptr;
  std::shared_ptr<const zelda3::ExpandedEntityCatalog> owned_;
  const Rom* owned_rom_ = nullptr;
  bool attempted_ = false;
};

struct ExpandedObjectFilter {
  std::string query;
  std::string category;  // Empty means every category.
  bool sort_by_name = false;
};

struct ExpandedParamChoice {
  uint8_t value = 0;
  std::string label;
};

struct ExpandedResidentArtStatus {
  enum class State {
    kNotRequired,  // Entry declares no resident-art fingerprints.
    kUnknown,      // Fingerprints exist but no room graphics to compare.
    kMatches,
    kMismatch,
  };
  State state = State::kNotRequired;
  std::string message;
};

// True when the catalog holds at least one expanded object entry.
bool ExpandedCatalogHasObjects(const zelda3::ExpandedEntityCatalog* catalog);
bool ExpandedCatalogHasDoors(const zelda3::ExpandedEntityCatalog* catalog);
// Display name, falling back to the slug and then to the hex ID.
std::string ExpandedObjectDisplayName(const zelda3::ExpandedObjectDef& def);
// Sorted, de-duplicated, non-empty categories present in the catalog.
std::vector<std::string> ExpandedObjectCategories(
    const zelda3::ExpandedEntityCatalog& catalog);
// Matches slug, name, category, tags and hex ID ("0x00A", "$00A", "00a").
bool MatchesExpandedObjectSearch(const zelda3::ExpandedObjectDef& def,
                                 std::string_view query);
std::vector<const zelda3::ExpandedObjectDef*> FilterExpandedObjects(
    const zelda3::ExpandedEntityCatalog& catalog,
    const ExpandedObjectFilter& filter);
// Param variants selectable at placement time (value range 0..0x0F).
std::vector<ExpandedParamChoice> ResolveExpandedParamChoices(
    const zelda3::ExpandedObjectDef& def);
// True when the param is a free length rather than a fixed variant list.
bool ExpandedObjectUsesLengthParam(const zelda3::ExpandedObjectDef& def);
// Clamp a requested param into what this entry can place.
uint8_t NormalizeExpandedParam(const zelda3::ExpandedObjectDef& def,
                               int requested);
std::string FormatExpandedTile8Size(
    const zelda3::ExpandedEntityCatalog& catalog,
    const zelda3::ExpandedObjectDef& def, uint8_t param);
// Builds the placement object (RoomObject::MakeExpanded) for a catalog entry.
// Rejects unknown IDs; masks user flags to what the entry allows.
absl::StatusOr<zelda3::RoomObject> MakeExpandedPlacementObject(
    const zelda3::ExpandedEntityCatalog& catalog, uint16_t expanded_id,
    uint8_t param, uint8_t user_flags = 0);
ExpandedResidentArtStatus CheckExpandedObjectResidentArt(
    const zelda3::ExpandedEntityCatalog& catalog,
    const zelda3::ExpandedObjectDef& def, const zelda3::Room* room);

/**
 * @brief Handles object selection, preview, and editing UI
 */
class DungeonObjectSelector {
 public:
  explicit DungeonObjectSelector(Rom* rom = nullptr) : rom_(rom) {
    browser_state_.view = workbench::DungeonBrowserView::kIcons;
  }
  ~DungeonObjectSelector();

  // Unified context setter (preferred)
  void SetContext(EditorContext ctx) {
    rom_ = ctx.rom;
    game_data_ = ctx.game_data;
  }
  EditorContext context() const { return {rom_, game_data_}; }

  // Individual setters for compatibility
  void SetRom(Rom* rom) { rom_ = rom; }
  Rom* rom() const { return rom_; }
  void SetGameData(zelda3::GameData* game_data) { game_data_ = game_data; }
  zelda3::GameData* game_data() const { return game_data_; }

  // Room data access
  void set_rooms(DungeonRoomStore* rooms) { rooms_ = rooms; }
  DungeonRoomStore* get_rooms() { return rooms_; }
  void set_current_room_id(int room_id) { current_room_id_ = room_id; }

  // Palette access
  // Replace the active palette group used by preview rendering. The preview
  // cache is keyed on object identity plus room blockset, palette, and floor
  // graphics, none of which capture the *contents* of the palette group: switching
  // dungeons between two palette banks that happen to use the same numeric
  // slot value will keep cache hits valid by key but stale by color. Since
  // the cache rebuilds in well under a frame, we conservatively invalidate
  // on every palette-group swap rather than fingerprint the group.
  void SetCurrentPaletteGroup(const gfx::PaletteGroup& palette_group) {
    current_palette_group_ = palette_group;
    InvalidatePreviewCache();
  }
  // Object selection callbacks
  void SetObjectSelectedCallback(
      std::function<void(const zelda3::RoomObject&)> callback) {
    object_selected_callback_ = callback;
  }
  void SetPlacementInvalidatedCallback(std::function<void()> callback) {
    placement_invalidated_callback_ = std::move(callback);
  }

  // Get current preview object for placement
  const zelda3::RoomObject& GetPreviewObject() const { return preview_object_; }
  bool IsObjectLoaded() const { return object_loaded_; }

  // AssetBrowser-style object selection
  void DrawObjectAssetBrowser(float minimum_grid_height = 1.0f);
  void DrawWorkbenchBrowser();

  // Rail palette shares the room-context thumbnail cache and placement path.
  bool DrawMinecartPalette();

  // Programmatic selection
  void SelectObject(int obj_id, int subtype = -1);

  // Expanded ($F7) objects backed by the OOSO catalog. The catalog is resolved
  // from the injected instance, the process-wide active catalog, or the loaded
  // ROM, in that order.
  void SetExpandedEntityCatalog(const zelda3::ExpandedEntityCatalog* catalog) {
    expanded_lookup_.SetInjected(catalog);
    expanded_art_cache_.clear();
  }
  const zelda3::ExpandedEntityCatalog* expanded_catalog() {
    return expanded_lookup_.Resolve(rom_);
  }
  // Selects an expanded object for placement. Without `param` the entry's
  // default variant is used. Fires the object-selected callback with a
  // RoomObject::MakeExpanded object.
  absl::Status SelectExpandedObject(
      uint16_t expanded_id, std::optional<uint8_t> param = std::nullopt);
  int selected_expanded_id_for_testing() const { return expanded_selected_id_; }

  void SetEditObjectTilesCallback(
      std::function<absl::Status(int, const zelda3::RoomObject&)> callback) {
    edit_object_tiles_callback_ = std::move(callback);
  }

  // Fixed-slot custom-object management actions.
  void SetTileEditorPanel(ObjectTileEditorPanel* panel) {
    tile_editor_panel_ = panel;
  }
  void SetOpenTileEditorWindowCallback(std::function<bool()> callback) {
    open_tile_editor_window_callback_ = std::move(callback);
  }
  void SetOpenMinecartEditorWindowCallback(std::function<bool()> callback) {
    open_minecart_editor_window_callback_ = std::move(callback);
  }
  // Project operations for "New custom object". Without a host the button is
  // disabled and says why.
  void SetCustomObjectAuthoringHost(CustomObjectAuthoringHost host) {
    create_dialog_.SetHost(std::move(host));
  }

  // Invalidate preview and layout caches (e.g., after new custom object added)
  void InvalidatePreviewCache();
  void SynchronizeCustomObjectGeneration();

  // Break references to one DungeonEditorV2 session without mutating the
  // process-wide custom-object manager used by other sessions.
  void DetachRuntimeContext();

  // Test-only inspection. Increments every time InvalidatePreviewCache runs
  // so unit tests can pin behavioral contracts (e.g. SetCurrentPaletteGroup
  // must invalidate) without needing a full rendering pipeline.
  std::size_t preview_cache_invalidations_for_testing() const {
    return preview_cache_invalidations_;
  }
  bool object_previews_enabled_for_testing() const {
    return enable_object_previews_;
  }
  int selected_object_id_for_testing() const { return selected_object_id_; }
  bool matches_object_filter_for_testing(int obj_id, int filter_type) {
    return MatchesObjectFilter(obj_id, filter_type);
  }
  std::string object_type_symbol_for_testing(int object_id) {
    return GetObjectTypeSymbol(object_id);
  }
  // Object selection state
  workbench::DungeonBrowserView browser_view() const {
    return browser_state_.view;
  }
  void set_show_hover_details(bool show) { show_hover_details_ = show; }
  bool show_hover_details() const { return show_hover_details_; }

  static bool IsRepresentableChestObjectId(int object_id);

 private:
  friend struct DungeonObjectSelectorTestAccess;
  enum class BrowserMode {
    kObjects,
    kCustomAssets,
    kExpanded,
  };

  bool MatchesObjectFilter(int obj_id, int filter_type);
  bool MatchesRoomUsage(int obj_id) const;
  bool MatchesObjectSearch(int obj_id, const std::string& name,
                           int subtype = -1) const;
  void CalculateObjectDimensions(const zelda3::RoomObject& object, int& width,
                                 int& height);
  bool DrawObjectPreview(const zelda3::RoomObject& object, ImVec2 top_left,
                         ImVec2 box_size);
  zelda3::RoomObject MakePreviewObject(int obj_id) const;
  void EnsureRegistryInitialized();
  ImU32 GetObjectTypeColor(int object_id);
  std::string GetObjectTypeSymbol(int object_id);
  absl::Status GetCustomObjectAssetStatus(int object_id, int subtype);
  void DrawCustomObjectAssetBrowser();
  void DrawWorkbenchCustomAssetPreview();
  void DrawReloadAssetsButton();
  absl::Status OpenExistingCustomObjectEditor(int16_t object_id, int subtype,
                                              int room_id);

  // Expanded ($F7) browser. `search` is the active query buffer; the shared
  // workbench controls own it there, so `draw_search` is false.
  void DrawExpandedObjectBrowser(char* search, bool draw_search,
                                 bool sort_by_name);
  void DrawExpandedObjectSummary(const zelda3::ExpandedEntityCatalog& catalog,
                                 const zelda3::ExpandedObjectDef& def,
                                 uint8_t param);
  void DrawExpandedObjectSelection(
      const zelda3::ExpandedEntityCatalog& catalog);
  ExpandedResidentArtStatus GetExpandedResidentArtStatus(
      const zelda3::ExpandedEntityCatalog& catalog,
      const zelda3::ExpandedObjectDef& def);

  BrowserMode browser_mode_ = BrowserMode::kObjects;
  int custom_asset_family_id_ = 0x31;
  int custom_asset_subtype_ = 0;

  // Expanded ($F7) browser state.
  ExpandedCatalogLookup expanded_lookup_;
  int expanded_selected_id_ = -1;
  int expanded_param_ = 0;
  bool expanded_flip_h_ = false;
  bool expanded_flip_v_ = false;
  char expanded_search_buffer_[64] = {0};
  std::string expanded_category_;
  std::string expanded_error_;
  std::map<uint16_t, ExpandedResidentArtStatus> expanded_art_cache_;
  int expanded_art_cache_room_ = -1;
  uint64_t expanded_art_cache_revision_ = 0;

  // References for custom-object management.
  std::function<absl::Status(int, const zelda3::RoomObject&)>
      edit_object_tiles_callback_;
  void DrawNewObjectDialog();
  void DrawNewObjectMenuItem(int family_id);
  void DrawLibraryContextMenu();
  void DrawObjectContextMenu(int object_id, int subtype = -1);
  void DrawObjectDetails(int object_id, int subtype);
  ObjectTileEditorPanel* tile_editor_panel_ = nullptr;
  std::function<bool()> open_tile_editor_window_callback_;
  std::function<bool()> open_minecart_editor_window_callback_;
  std::string custom_object_action_error_;
  CustomObjectCreateDialog create_dialog_;

  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  uint64_t observed_custom_object_generation_ = 0;
  bool observed_custom_objects_enabled_ = false;
  std::map<uint32_t, absl::Status> custom_asset_status_cache_;

  // Room data
  DungeonRoomStore* rooms_ = nullptr;
  int current_room_id_ = 0;

  // Palette data
  gfx::PaletteGroup current_palette_group_;

  zelda3::DungeonObjectRegistry object_registry_;

  // Object preview system
  zelda3::RoomObject preview_object_{0, 0, 0, 0, 0};
  bool object_loaded_ = false;
  bool preview_uses_custom_override_ = false;

  // Callback for object selection
  std::function<void(const zelda3::RoomObject&)> object_selected_callback_;
  std::function<void()> placement_invalidated_callback_;

  // Object selection state
  workbench::DungeonBrowserState browser_state_;
  int selected_object_id_ = -1;

  // UI state for object browser filter
  int object_type_filter_ = 0;
  int object_stream_filter_ = 0;  // 0=All, 1=Type1, 2=Type2, 3=Type3
  bool used_here_only_ = false;
  int object_grid_density_ = 0;  // 0=Compact, 1=Medium, 2=Large
  char object_search_buffer_[64] = {0};

  // Registry initialization flag
  bool registry_initialized_ = false;

  // Performance: enable/disable graphical preview rendering
  bool enable_object_previews_ = true;
  bool show_hover_details_ = false;

  // Preview cache for object selector grid, keyed by object/subtype and the
  // room graphics context that can change its rendered tiles.
  // Value: BackgroundBuffer with rendered preview
  std::map<uint64_t, std::unique_ptr<gfx::BackgroundBuffer>> preview_cache_;
  std::set<uint64_t> failed_preview_keys_;  // cleared with preview_cache_
  uint8_t cached_preview_blockset_ = 0xFF;
  uint8_t cached_preview_entrance_blockset_ = 0xFF;
  uint8_t cached_preview_palette_ = 0xFF;
  uint8_t cached_preview_floor1_ = 0xFF;
  uint8_t cached_preview_floor2_ = 0xFF;
  int cached_preview_room_id_ = -1;
  uint64_t cached_preview_graphics_revision_ = 0;
  uint64_t cached_preview_object_tile_revision_ = 0;

  std::map<uint32_t, zelda3::ObjectTileLayout> layout_cache_;

  // Bumped by InvalidatePreviewCache() to give tests a way to assert the
  // cache invalidation contract without poking at the cache directly.
  std::size_t preview_cache_invalidations_ = 0;

  void RetirePreviewCache();
  void SynchronizePreviewCacheRoomContext(const zelda3::Room& room);
  static uint32_t MakeLayoutCacheKey(int object_id, uint8_t preview_size,
                                     const zelda3::Room* room);
  bool GetOrCreatePreview(const zelda3::RoomObject& object,
                          gfx::BackgroundBuffer** out);
};

}  // namespace editor
}  // namespace yaze

#endif
