#ifndef YAZE_APP_EDITOR_OVERWORLDEDITOR_H
#define YAZE_APP_EDITOR_OVERWORLDEDITOR_H

#include <array>
#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <array>
#include "absl/status/status.h"
#include "app/editor/editor.h"
#include "app/editor/graphics/gfx_group_editor.h"

#include "app/editor/overworld/area_palette_preview.h"
#include "app/editor/overworld/canvas/canvas_navigation_manager.h"
#include "app/editor/overworld/canvas/overworld_canvas_layout.h"
#include "app/editor/overworld/canvas/overworld_canvas_renderer.h"
#include "app/editor/overworld/canvas/overworld_collision_overlay.h"
#include "app/editor/overworld/canvas/overworld_diagnostics_overlay.h"
#include "app/editor/overworld/canvas/overworld_split_view.h"
#include "app/editor/overworld/catalog_drop_state.h"
#include "app/editor/overworld/core/interaction_coordinator.h"
#include "app/editor/overworld/entity/entity_editing_target.h"
#include "app/editor/overworld/entity/entity_insertion_request.h"
#include "app/editor/overworld/entity/entity_mutation_service.h"
#include "app/editor/overworld/entity/entity_operations.h"
#include "app/editor/overworld/entity/entity_workbench.h"
#include "app/editor/overworld/entity/overworld_entity_renderer.h"
#include "app/editor/overworld/flight_path_overlay.h"
#include "app/editor/overworld/live_proposal.h"
#include "app/editor/overworld/lyra_terrain_canvas.h"
#include "app/editor/overworld/maps/map_properties.h"
#include "app/editor/overworld/maps/map_refresh_coordinator.h"
#include "app/editor/overworld/maps/map_texture_coordinator.h"
#include "app/editor/overworld/minish_terrain.h"
#include "app/editor/overworld/overworld_png_export.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/editor/overworld/painting/tile_painting_manager.h"
#include "app/editor/overworld/project_graphics_import.h"
#include "app/editor/overworld/project_graphics_source.h"
#include "app/editor/overworld/scratch_workspace.h"
#include "app/editor/overworld/shape_presets.h"
#include "app/editor/overworld/tile16/tile16_slot_index.h"
#include "app/editor/overworld/tile16_editor.h"
#include "app/editor/overworld/ui/debug/debug_window_card.h"
#include "app/editor/overworld/ui/debug/usage_statistics_card.h"
#include "app/editor/overworld/ui/navigation/overworld_sidebar.h"
#include "app/editor/overworld/ui/navigation/overworld_toolbar.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/editor/palette/palette_editor.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/render/tilemap.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/input.h"
#include "app/gui/layout/adaptive_sheet_layout.h"
#include "app/gui/widgets/tile_selector_widget.h"
#include "core/terrain_catalog.h"
#include "imgui/imgui.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_upgrade_system.h"

// =============================================================================
// Overworld Editor - UI Layer
// =============================================================================
//
// ARCHITECTURE OVERVIEW:
// ----------------------
// The OverworldEditor is the main UI class for editing overworld maps.
// It orchestrates several subsystems:
//
//   1. TILE EDITING SYSTEM
//      - Tile16Editor: Popup for editing individual 16x16 tiles
//      - Tile selection and painting on the main canvas
//      - Undo/Redo stack for paint operations
//
//   2. ENTITY SYSTEM
//      - OverworldEntityRenderer: Draws entities on the canvas
//      - entity_operations.cc: Insertion/deletion logic
//      - overworld_entity_interaction.cc: Drag/drop and click handling
//
//   3. MAP PROPERTIES SYSTEM
//      - MapPropertiesSystem: Toolbar and context menus
//      - OverworldSidebar: Property editing tabs
//      - Graphics, palettes, music per area
//
//   4. CANVAS SYSTEM
//      - ow_map_canvas_: Main overworld display (4096x4096)
//      - blockset_canvas_: Tile16 selector
//      - scratch_canvas_: Layout workspace
//
// EDITING MODES:
// --------------
// - DRAW_TILE: Left-click paints tiles, right-click opens tile16 editor
// - MOUSE: Left-click selects entities, right-click opens context menus
//
// KEY WORKFLOWS:
// --------------
// See README.md in this directory for complete workflow documentation.
//
// SUBSYSTEM ORGANIZATION:
// -----------------------
// The class is organized into logical sections marked with comment blocks.
// Each section groups related methods and state for a specific subsystem.
// =============================================================================

namespace yaze {
namespace editor {
namespace plan_art {
struct SurfacePlane;
}

struct GraphicsEditContext;
class OosvPanel;
struct BringInMap;
struct OverworldMapDocument;
struct OverworldMapSource;
struct OverworldItemsSnapshot;
struct PaletteHistoryLink;

// =============================================================================
// Constants
// =============================================================================

constexpr unsigned int k4BPP = 4;
constexpr unsigned int kByteSize = 3;
constexpr unsigned int kMessageIdSize = 5;
constexpr unsigned int kNumSheetsToLoad = zelda3::kNumGfxSheets;
constexpr ImVec2 kOverworldCanvasSize(kOverworldMapSize * 8,
                                      kOverworldMapSize * 8);
constexpr ImVec2 kCurrentGfxCanvasSize(0x100 + 1, 0x10 * 0x40 + 1);
constexpr ImVec2 kBlocksetCanvasSize(0x100 + 1, 0x4000 + 1);
constexpr ImVec2 kGraphicsBinCanvasSize(0x100 + 1, kNumSheetsToLoad * 0x40 + 1);

constexpr ImGuiTableFlags kOWMapFlags =
    ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable |
    ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;

constexpr absl::string_view kWorldList =
    "Light World\0Dark World\0Extra World\0";

constexpr absl::string_view kGamePartComboString = "Part 0\0Part 1\0Part 2\0";

constexpr absl::string_view kOWMapTable = "#MapSettingsTable";

/**
 * @class OverworldEditor
 * @brief Main UI class for editing overworld maps in A Link to the Past.
 *
 * The OverworldEditor orchestrates tile editing, entity management, and
 * map property configuration. It coordinates between the data layer
 * (zelda3::Overworld) and the UI components (canvas, panels, popups).
 *
 * Key subsystems:
 * - Tile16Editor: Individual tile editing with pending changes workflow
 * - MapPropertiesSystem: Toolbar, context menus, property panels
 * - Entity system: Entrances, exits, items, sprites
 * - Canvas system: Main map display and tile selection
 *
 * @see README.md in this directory for architecture documentation
 * @see zelda3/overworld/overworld.h for the data layer
 * @see tile16_editor.h for tile editing details
 */
class OverworldEditor : public Editor, public gfx::GfxContext {
  friend class OverworldCanvasRenderer;
  friend class OverworldScratchTestPeer;
  friend class Tile16SelectorSnapshotPeer;

 public:
  // ===========================================================================
  // Construction and Initialization
  // ===========================================================================

  explicit OverworldEditor(Rom* rom) : rom_(rom) {
    type_ = EditorType::kOverworld;
    gfx_group_editor_.SetRom(rom);
    gfx_group_editor_.SetUndoManager(&undo_manager_);
    // MapPropertiesSystem will be initialized after maps_bmp_ and canvas are
    // ready
  }

  explicit OverworldEditor(Rom* rom, const EditorDependencies& deps)
      : OverworldEditor(rom) {
    dependencies_ = deps;
  }
  ~OverworldEditor() override;
  void SetMainGraphicsUsageCallback(
      GfxGroupEditor::MainUsageCallback callback) {
    gfx_group_editor_.SetMainUsageCallback(std::move(callback));
  }
  void SetSpriteUsageCallback(GfxGroupEditor::SpriteUsageCallback callback) {
    gfx_group_editor_.SetSpriteUsageCallback(std::move(callback));
  }
  void SetRoomsetGraphicsUsageCallback(
      GfxGroupEditor::RoomsetUsageCallback callback) {
    gfx_group_editor_.SetRoomsetUsageCallback(std::move(callback));
  }
  void PrepareForSessionTeardown() override {
    gfx_group_editor_.DetachRuntimeContext();
  }

  void SetDependencies(const EditorDependencies& deps) override {
    Editor::SetDependencies(deps);
    gfx_group_editor_.SetWorkspaceState(deps.gfx_group_workspace);
  }

  void SetGameData(zelda3::GameData* game_data) override {
    game_data_ = game_data;
    overworld_.SetGameData(game_data);
    tile16_editor_.SetGameData(game_data);
    gfx_group_editor_.SetGameData(game_data);
  }

  // ===========================================================================
  // Editor Interface Implementation
  // ===========================================================================

  void Initialize() override;
  absl::Status Load() override;
  absl::Status Update() final;
  absl::Status Undo() override;
  absl::Status Redo() override;
  bool CanUndo() const override;
  bool CanRedo() const override;
  std::string GetUndoDescription() const override;
  std::string GetRedoDescription() const override;
  absl::Status Cut() override { return absl::UnimplementedError("Cut"); }
  absl::Status Copy() override;
  absl::Status Paste() override;
  /// Select `map_id` and apply a guarded stencil as one undoable paint.
  absl::StatusOr<int> ApplyTile16Stencil(
      int map_id, const std::vector<GuardedTileCell>& cells);

  // Catalog art dropped on the map (exact reuse only).
  //  - The canvas receiver (`AcceptCatalogArtDrop`) only records the drop and
  //    builds a read-only review; it never writes the document.
  //  - `DrawCatalogDropFootprint` / `DrawCatalogDropWindow` show the physical
  //    destination, a scaled preview, counts, the blocked reason, Place and
  //    Cancel.
  //  - `CommitCatalogDrop` is the only mutation: it re-resolves the art,
  //    recaptures the destination, re-plans, rejects any stale owner / page /
  //    anchor / pixels / grid, then applies one guarded all-or-none map
  //    transaction (one undo step). It never writes definitions or assets.
  void AcceptCatalogArtDrop(const gui::CanvasRuntime& canvas,
                            const OverworldCanvasLayout& layout);
  void DrawCatalogDropFootprint(const gui::CanvasRuntime& canvas,
                                const OverworldCanvasLayout& layout,
                                int displayed_world);
  void DrawCatalogDropWindow();
  absl::Status CommitCatalogDrop();
  void CancelCatalogDrop();
  // Opens the graphics catalog as a floating window so it stays visible
  // beside the map (a docked tab would hide the drag source).
  void ShowCatalogBesideMap();
  bool catalog_drop_active() const { return catalog_drop_.active; }
  const CatalogDropEditorState& catalog_drop_state() const {
    return catalog_drop_;
  }

  // Live proposals: agent-offered Tile16 cells previewed as a canvas ghost.
  // Only the person at the editor accepts; acceptance is one undo step.
  absl::StatusOr<LiveProposalClassification> OfferLiveProposal(
      LiveProposal proposal);
  absl::StatusOr<LiveProposalClassification> ClassifyLiveProposalCells(
      const LiveProposal& proposal) const;
  // Live Tile16 at a map-local cell, including unsaved edits: the value an
  // offer classifies against. Same map rules as OfferLiveProposal.
  absl::StatusOr<uint16_t> ReadLiveMapCell(int map_id, int x, int y) const;
  // Decisions act on one group (index into LiveProposal::groups; v1 packets
  // have only group 0).
  absl::StatusOr<int> AcceptLiveProposal(std::string_view id, int group = 0);
  absl::Status RejectLiveProposal(std::string_view id, std::string comment,
                                  int group = 0);
  absl::Status CommentLiveProposal(
      std::string_view id, std::string comment, int group = 0,
      std::optional<LiveProposalCellRef> cell = std::nullopt);
  // "Done adjusting" (trigger "done_adjusting") for an accepted group.
  absl::StatusOr<int> RecordLiveProposalAdjustments(std::string_view id,
                                                    int group,
                                                    std::string_view trigger);
  // Save: an "adjusted" entry for every accepted group whose cells changed.
  void RecordLiveProposalAdjustmentsOnSave();
  // Jumps to the group's first map (group -1: the proposal's map).
  absl::Status FocusLiveProposal(std::string_view id, int group = -1);
  absl::Status FocusSelectedLiveProposalCell(size_t index);
  void DrawLiveProposalGhost();
  // After a successful Undo/Redo: an accepted proposal whose written cells all
  // read `expected` again was undone (back to pending, "undone" feedback);
  // an undone one whose cells all read `proposed` again was redone.
  void SyncLiveProposalsAfterHistory();
  // Editor callbacks for the LiveProposal decision functions. Accept writes
  // in the displayed world without moving the map selection; a map in another
  // world is selected only when no map is pinned (`switched` is then set).
  LiveProposalHooks MakeLiveProposalHooks(bool* switched = nullptr);
  LiveProposalInbox& live_proposals() { return live_proposals_; }
  absl::Status Find() override;
  bool CanFind() const override { return true; }
  bool ConsumeTile16InventorySearchFocus();
  absl::Status Save() override;
  // ROM serializer only; the caller owns scratch-asset publication separately.
  absl::Status SaveRomData();
  absl::Status SaveScratchAssets();
  absl::Status BeginSaveTransaction() override;
  void RollbackSaveTransaction() override;
  void CommitSaveTransaction() override;
  absl::Status Clear() override;
  bool HasPendingProjectDraftChanges() const {
    return (overlays_ && overlays_->dirty()) || (minish_ && minish_->dirty()) ||
           HasIndependentProjectDraftChanges();
  }
  // Minish pages are inline in the descriptor and join coordinated Save.
  // Other producers still require their own publication.
  bool HasIndependentProjectDraftChanges() const {
    return lyra_canvas_.dirty() || scratch_space_dirty_ ||
           (graphics_source_ && graphics_source_->any_dirty());
  }
  absl::Status PrepareMinishProjectSave(project::YazeProject* candidate) {
    if ((!minish_ || !minish_->dirty()) && (!overlays_ || !overlays_->dirty()))
      return absl::OkStatus();
    auto* owner = TerrainProject();
    if (!owner || !candidate || owner->filepath != candidate->filepath)
      return absl::FailedPreconditionError("Minish project is not active");
    if (overlays_) {
      auto status = overlays_->Prepare(candidate);
      if (!status.ok())
        return status;
    }
    return minish_ ? minish_->Prepare(candidate) : absl::OkStatus();
  }
  bool HasPendingNativeSpriteChanges() const {
    return overworld_.HasPendingNativeSpriteChanges();
  }
  bool HasPendingNativeEndpointChanges() const {
    return overworld_.HasPendingNativeEndpointChanges();
  }
  bool HasPendingNativeItemChanges() const {
    return overworld_.HasPendingNativeItemChanges();
  }
  bool HasUnpublishedProjectGraphics() const {
    return graphics_source_ && graphics_source_->any_dirty();
  }
  absl::Status OpenProjectGraphicsSource();
  absl::StatusOr<ProjectGraphicsImportPlan> PreviewProjectGraphicsImport(
      const std::string& pack, const ProjectGraphicsImportBindings& bindings);
  absl::Status ApplyProjectGraphicsImport(
      const std::string& pack, const ProjectGraphicsImportBindings& bindings);
  absl::Status PlaceProjectGraphicsImport(int world_x, int world_y);
  absl::Status PublishProjectGraphicsSource();
  void SetProjectContextProvider(
      std::function<project::YazeProject*()> provider) {
    project_context_provider_ = std::move(provider);
  }
  absl::Status PrepareProjectSave();
  void ProjectSaveCommitted() {
    lyra_canvas_.ProjectSaveCommitted();
    if (minish_)
      minish_->Committed(TerrainProject());
    if (overlays_)
      overlays_->Committed(TerrainProject());
  }
  void ContributeStatus(StatusBar* status_bar) override;
  struct MenuHostActions {
    std::function<void()> open_jump_to_map;
    std::string jump_to_map_shortcut;
    std::function<void()> open_proposals_inbox;
    std::string proposals_inbox_shortcut;
    std::function<bool()> can_open_proposals_inbox;
    std::function<void()> reset_overworld_layout;
    std::string reset_layout_shortcut;
    std::function<bool()> can_reset_overworld_layout;
  };
  bool HasEditorMenu() const override { return true; }
  void DrawEditorMenu() override;
  void DrawOverworldMenu(const MenuHostActions& host_actions);
  void DrawEditMenuItems() override;
  void DrawFocusedMapCanvas(int map_id,
                            const std::function<void()>& open_full_overworld);
  EditorContextSnapshot BuildContextSnapshot() const override;

  /// @brief Access the underlying Overworld data
  zelda3::Overworld& overworld() { return overworld_; }
  const zelda3::Overworld& overworld() const { return overworld_; }
  void RefreshPaletteVisuals() {
    if (!overworld_.is_loaded()) {
      return;
    }
    ForceRefreshGraphics(-1);
    RefreshOverworldMap();
    (void)RefreshTile16Blockset();
  }
  // One 512x512 overworld screen for tools that draw areas outside this
  // editor (the Cutscene Camera). Builds its texture on first use; nullptr
  // for an invalid ID or a screen that is not built yet.
  const gfx::Bitmap* AreaScreenBitmap(int map_id);

  int jump_to_tab() { return jump_to_tab_; }
  int jump_to_tab_ = -1;
  // Regular entrance IDs share numbers with room IDs but not meaning; the
  // dungeon editor resolves the entrance's room.
  int jump_to_entrance_ = -1;

  // ===========================================================================
  // ROM State
  // ===========================================================================

  bool IsRomLoaded() const override { return rom_ && rom_->is_loaded(); }
  std::string GetRomStatus() const override {
    if (!rom_)
      return "No ROM loaded";
    if (!rom_->is_loaded())
      return "ROM failed to load";
    return absl::StrFormat("ROM loaded: %s", rom_->title());
  }

  Rom* rom() const { return rom_; }
  absl::Status EditProjectMapAuthoring(core::LyraAuthoringState after) {
    return lyra_canvas_.EditAuthoring(std::move(after), overworld_,
                                      undo_manager_);
  }
  // Project ownership is resolved through the session provider. The manager
  // loads native assets before invoking either explicit lifecycle action.
  absl::Status CreateLyraTerrain();
  absl::Status OpenLyraTerrain(const std::string& path);
  absl::Status SaveProjectTerrainAs(project::YazeProject* project,
                                    const std::string& project_path);
  LyraTerrainCanvas lyra_canvas_;
  absl::Status lyra_canvas_status_;
  // Project terrain occupies the lower Special World rows without expanding
  // the ROM model or materializing legacy maps for those IDs.
  int DisplayedMapCount() const;
  bool IsProjectTerrainMap(int map_id) const;
  // Tile16 ids that can be selected and edited: the definitions Save writes,
  // or every id when project terrain supplies its own Tile16 atlas.
  int EditableTile16Count() const;
  bool IsMinishWorldActive() const { return MinishActive(); }
  bool is_lyra_preview() const { return overworld_.is_lyra_preview(); }
  bool lyra_a0_terrain_writable() const {
    return overworld_.lyra_a0_terrain_writable();
  }
  absl::Status PaintLyraA0Terrain(int map_id, int x, int y, uint16_t tile);
  absl::Status SaveLyraA0TerrainAs(const std::string& filename);
  // A Lyra preview retains pointers and caches derived from one ROM image.
  // Session replacement must be checked before the manager mutates the ROM.
  absl::Status CheckRomReplacement(const Rom& replacement) const;
  bool bg_subscreen_layer_enabled() const { return show_bg_subscreen_layer_; }
  bool fg_subscreen_layer_enabled() const { return show_fg_subscreen_layer_; }
  bool bg_subscreen_layer_enabled_for(int map_id) const;
  bool fg_subscreen_layer_enabled_for(int map_id) const;
  bool has_screen_subscreen_override(int map_id) const;
  void SetBgSubscreenLayerFor(int map_id, bool enabled);
  void SetFgSubscreenLayerFor(int map_id, bool enabled);
  void ClearScreenSubscreenOverrides();
  OverworldSubscreenVisibility CaptureSubscreenVisibility() const;
  void ApplySubscreenVisibility(const OverworldSubscreenVisibility& visibility);
  void ToggleBgSubscreenLayer() {
    show_bg_subscreen_layer_ = !show_bg_subscreen_layer_;
    auto vis = CaptureSubscreenVisibility();
    vis.ClearBackgroundOverrides();
    screen_subscreen_overrides_ = std::move(vis.per_screen);
  }
  void ToggleFgSubscreenLayer() {
    show_fg_subscreen_layer_ = !show_fg_subscreen_layer_;
    auto vis = CaptureSubscreenVisibility();
    vis.ClearForegroundOverrides();
    screen_subscreen_overrides_ = std::move(vis.per_screen);
  }
  void OpenPngExportDialog(OverworldPngExportTarget target);
  absl::StatusOr<OverworldPngImage> RenderPngExport(
      const OverworldPngExportOptions& options);
  absl::Status ExportPngToFileWithDialog(
      const OverworldPngExportOptions& options);
  absl::Status CopyPngExportToClipboard(
      const OverworldPngExportOptions& options,
      const std::string& pasteboard = "");
  void DrawPngExportModal();
  bool event_overlay_preview_enabled() const {
    return show_event_overlay_preview_;
  }
  void ToggleEventOverlayPreview() {
    show_event_overlay_preview_ = !show_event_overlay_preview_;
  }
  bool event_overlay_edit_mode() const { return event_overlay_edit_mode_; }
  void SetEventOverlayEditMode(bool enabled);
  void ToggleEventOverlayEditMode() {
    SetEventOverlayEditMode(!event_overlay_edit_mode_);
  }
  bool event_overlay_erase_tool() const { return event_overlay_erase_tool_; }
  void set_event_overlay_erase_tool(bool erase) {
    event_overlay_erase_tool_ = erase;
  }
  bool overlay_preview_enabled() const {
    return show_bg_subscreen_layer_ || show_fg_subscreen_layer_;
  }

  int ResolveEventOverlayOwnerMap(int map_id) const;
  absl::Status PaintEventOverlayTileAtWorld(int world, int world_x, int world_y,
                                            uint16_t tile_id);
  absl::Status EraseEventOverlayTileAtWorld(int world, int world_x,
                                            int world_y);
  void FinalizeEventOverlayEdit();
  void ClearEventOverlayForMap(int map_id);
  std::optional<uint16_t> LookupEventOverlayTileAtWorld(int world, int world_x,
                                                        int world_y) const;
  bool HasEventOverlayTileAtContext(const OverworldContextTarget& target) const;
  absl::Status EraseEventOverlayTileFromContext(
      const OverworldContextTarget& target);

  /// @brief Clamp a possibly stale world/map selection back into a valid
  /// overworld range.
  static bool NormalizeMapSelection(int& current_world, int& current_map,
                                    int map_count = zelda3::kNumOverworldMaps);

  /// @brief Set the current map for editing (also updates world)
  void set_current_map(int map_id) {
    if (map_id >= 0 && map_id < DisplayedMapCount()) {
      LeaveMinish();
      // Finalize any pending paint operation before switching maps
      FinalizePaintOperation();
      lyra_canvas_.FinishStroke(undo_manager_);
      if (current_map_ != map_id)
        ++selection_revision_;
      current_map_ = map_id;
      current_world_ = OverworldCanvasLayout::WorldForMap(map_id);
      if (const auto* map = overworld_.overworld_map(current_map_)) {
        current_parent_ = map->parent();
      } else {
        current_parent_ = current_map_;
      }
      if (!IsProjectTerrainMap(map_id)) {
        overworld_.set_current_map(current_map_);
        overworld_.set_current_world(current_world_);
      }
    }
  }
  void SetCurrentMap(int map_id) { set_current_map(map_id); }
  void SelectMapForEditing(int map_id, bool respect_pin = true);

  void set_current_tile16(int tile_id) {
    if (current_tile16_ != tile_id)
      ++selection_revision_;
    current_tile16_ = tile_id;
  }
  int current_tile16_id() const { return current_tile16_; }
  // Opens a Tile16's editable quadrants, focused on the requested quadrant.
  // The selected map at invocation supplies the sheet and palette context.
  absl::Status OpenGraphicsForTile16Quadrant(int tile16_id, int quadrant,
                                             bool stay_in_overworld = false);
  // Same as above for an explicit source map. `navigating` re-resolves the
  // focused Graphics context in place (focused map/Tile16/quadrant steps): it
  // never changes the Overworld selection, docks or window visibility.
  // `palette_preview` (0..7) draws that palette row for the focused quadrant of
  // every use of the Tile16 in the focused renderer only. It is display state:
  // nothing is written until the explicit Apply request.
  absl::Status OpenGraphicsForTile16QuadrantOnMap(
      int source_map_id, int tile16_id, int quadrant, bool stay_in_overworld,
      bool navigating, std::optional<int> palette_preview = std::nullopt);
  // Explicit palette Apply from the focused Graphics selector: one native
  // Tile16 document history step through Tile16Editor, then re-resolves.
  absl::Status ApplyFocusedQuadrantPalette(int source_map_id, int tile16_id,
                                           int quadrant,
                                           std::optional<int> preview_row,
                                           bool stay_in_overworld);
  // Uses the map/tile captured by the context menu, not the hovered or pinned
  // map. The clicked quadrant is focused first.
  absl::Status OpenGraphicsForContextTile16(
      const OverworldContextTarget& target);
  // Opens the clicked Tile16's sheet in a pinned floating Pixel Editor beside
  // the Overworld canvas so edits preview live on the map.
  absl::Status OpenGraphicsForContextTile16Live(
      const OverworldContextTarget& target);
  // Opens and pins the clicked map area's (or tile quadrant's) palette panel
  // floating beside the Overworld canvas so palette edits preview live.
  absl::Status OpenAreaPaletteForContext(const OverworldContextTarget& target);
  // Opens the current map's area palette floating beside the Overworld canvas.
  absl::Status OpenCurrentAreaPalette();
  const TilePaintingManager* tile_painting() const {
    return tile_painting_.get();
  }
  const gfx::Bitmap& map_bitmap(int map_id) const {
    return maps_bmp_.at(map_id);
  }
  struct ViewportSnapshot {
    int current_map = 0;
    int current_world = 0;
    bool map_pinned = false;
    ImVec2 scrolling{0.0f, 0.0f};
    float global_scale = 1.0f;
  };
  ViewportSnapshot CaptureViewportSnapshot() const;
  void RestoreViewportSnapshot(const ViewportSnapshot& snapshot);

  bool map_pinned() const { return current_map_lock_; }
  int current_map_id() const { return current_map_; }
  int current_world() const { return current_world_; }
  int current_world_id() const { return current_world_; }
  int hovered_map_id() const { return hovered_map_; }

  // ===========================================================================
  // Graphics Loading
  // ===========================================================================

  /**
   * @brief Load the Bitmap objects for each OverworldMap.
   *
   * Calls the Overworld class to load the image data and palettes from the Rom,
   * then renders the area graphics and tile16 blockset Bitmap objects before
   * assembling the OverworldMap Bitmap objects.
   */
  absl::Status LoadGraphics();
  absl::Status SyncProjectGraphicsPreview(bool force = false);
  absl::Status CommitGraphicsPreviewTile(int parent_map_id, uint16_t char_id,
                                         const std::array<uint8_t, 64>& pixels);

  // ===========================================================================
  // Entity Interaction API
  // ===========================================================================

  /// @brief Set the currently active entity for editing
  void SetCurrentEntity(zelda3::GameEntity* entity);
  zelda3::GameEntity* current_entity() const { return current_entity_; }

  /// @brief Notify that an entity has been modified, marking ROM as dirty
  void NotifyEntityModified(zelda3::GameEntity* entity);
  absl::Status ApplyEntranceEdit(zelda3::OverworldEntrance* target,
                                 const zelda3::OverworldEntrance& draft);
  absl::Status ApplyExitEdit(zelda3::OverworldExit* target,
                             const zelda3::OverworldExit& draft);
  // Explicitly links a planned native endpoint to an existing runtime row.
  // The model validates the binding; one record action owns Undo/Redo.
  absl::Status BindNativeEndpointPlacement(uint32_t id, uint16_t row);
  // Moves one connection's door and return rows together in one Undo step.
  absl::Status MoveEndpointPair(size_t door_row, size_t return_row,
                                const OverworldEndpointPairMove& move);
  absl::Status ValidateSpriteEdit(zelda3::Sprite* target,
                                  const zelda3::Sprite& draft);
  absl::Status ApplySpriteEdit(zelda3::Sprite* target,
                               const zelda3::Sprite& draft);
  void OpenEntityEditor(zelda3::GameEntity* entity);

  /// @brief Trigger a jump to a dungeon room
  void RequestJumpToRoom(int room_id) { jump_to_tab_ = room_id; }

  /// @brief Trigger a jump to a dungeon entrance
  void RequestJumpToEntrance(int entrance_id) {
    jump_to_entrance_ = entrance_id;
  }

  /// @brief Access the entity mutation service
  void ShowActorPreview(const std::shared_ptr<ActorCanvasPreview>& ghost) {
    if (entity_renderer_)
      entity_renderer_->character_preview = ghost;
  }
  EntityMutationService* entity_mutation_service() {
    return entity_mutation_service_.get();
  }

  /// @brief Access the interactive flight-path overlay state
  FlightPathOverlay* flight_path_overlay() {
    return flight_path_overlay_.get();
  }
  const FlightPathOverlay* flight_path_overlay() const {
    return flight_path_overlay_.get();
  }
  void DrawQuestControls(int map_id) {
    if (entity_renderer_)
      entity_renderer_->DrawQuestControls(
          map_id, TerrainProject() ? TerrainProject() : dependencies_.project);
  }
  /// @brief Access the toggleable collision, record413 & seam audit overlay
  OverworldCollisionOverlay* collision_overlay() {
    return collision_overlay_.get();
  }
  const OverworldCollisionOverlay* collision_overlay() const {
    return collision_overlay_.get();
  }

  /// @brief Access the toggleable live seam, cliff & GFX diagnostics overlay
  OverworldDiagnosticsOverlay* diagnostics_overlay() {
    return diagnostics_overlay_.get();
  }
  const OverworldDiagnosticsOverlay* diagnostics_overlay() const {
    return diagnostics_overlay_.get();
  }

  void InvalidateDiagnosticsCache(int map_id = -1) {
    if (diagnostics_overlay_) {
      diagnostics_overlay_->InvalidateMapAndNeighbors(map_id);
    }
  }
  /// @brief Apply an undoable map property edit from external inspector panels
  absl::Status ApplyMapPropertyEdit(const OverworldPropertyEdit& edit) {
    return ApplyOverworldPropertyEdit(edit, /*record_undo=*/true);
  }
  /// @brief Rebuild map properties and palette textures for an area panel
  /// Makes one area equal `target` as a single Undo step, or changes nothing.
  absl::Status BringInMap(const OverworldMapDocument& target,
                          const OverworldMapSource& source);
  /// Lets the canvas mark what another copy changed on the map under review.
  using MapReviewProvider = std::function<const struct BringInMap*(int map_id)>;
  void SetMapReview(MapReviewProvider provider) {
    map_review_ = std::move(provider);
    reviewed_map_ = -1;
  }
  /// Keeps `map_id` marked for this frame. -1 shows nothing.
  void ReviewMap(int map_id);
  void DrawMapReview();
  // Undoes the newest BringInMap steps of `maps` until `steps` are left.
  absl::Status TakeBackBringIns(size_t steps, const std::vector<int>& maps,
                                bool was_dirty);
  void RefreshAreaDisplay(int map_id) {
    RefreshMapProperties(map_id);
    (void)RefreshMapPalette(map_id);
  }
  absl::Status AlignFlightPathAnchorSprites(
      const zelda3::FlightPathSpot& spot,
      uint8_t sprite_id = zelda3::kDefaultFlightPathAnchorSpriteId) {
    return FlightPathOverlay::AlignAnchorSpritesForSpot(
        overworld_, rom_, &undo_manager_, spot,
        [this](zelda3::Sprite* sprite) { NotifyEntityModified(sprite); },
        sprite_id);
  }

  zelda3::OverworldEntrance& edit_entrance() { return edit_entrance_; }
  zelda3::OverworldExit& edit_exit() { return edit_exit_; }
  zelda3::OverworldItem& edit_item() { return edit_item_; }
  zelda3::Sprite& edit_sprite() { return edit_sprite_; }

  std::optional<OverworldEntityInsertionRequest> TakePendingEntityInsertion() {
    auto request = std::move(pending_entity_insertion_);
    pending_entity_insertion_.reset();
    return request;
  }
  std::string& insert_error() { return insert_error_; }

  gui::Canvas& ow_map_canvas() { return ow_map_canvas_; }
  int game_state() const { return game_state_; }
  // Preview only; does not rewrite story progression or entity placements.
  void SetPreviewStoryState(int state);

  void SetSelectionBrush(TileBrush brush);
  void ClearSelectionBrush();
  const TileBrush* selection_brush() const;
  /// Arm a formation brush that can only be pasted where the live, cursor-
  /// bound check (formation_binding.h) verifies the whole footprint and its
  /// one-tile border on `dest_screen`. Raw painting stays a separate state:
  /// any SetSelectionBrush/ClearSelectionBrush disarms it.
  bool SetVerifiedFormationBrush(const TileBrush& brush, int source_screen,
                                 int dest_screen, std::string* error,
                                 std::string family = {},
                                 std::string pattern = {});
  bool verified_formation_active() const;
  std::string verified_formation_status() const;
  int GetTile16UsageCount(int tile_id) const;
  std::string GetTile16ScopeLabel() const;

  // ===========================================================================
  // Entity System - Insertion and Editing
  // ===========================================================================
  // Entity operations are delegated to entity_operations.cc helper functions.
  // Entity rendering is handled by OverworldEntityRenderer.
  // Entity interaction (drag/drop) is in overworld_entity_interaction.cc.

  /// @brief Handle entity insertion from context menu
  /// @param entity_type Type: "entrance", "hole", "exit", "item", "sprite"
  void HandleEntityInsertion(const std::string& entity_type,
                             const OverworldContextTarget& target);
  /// Insert Item opens the item catalog. A context-menu target places the
  /// chosen item there; otherwise the next map click places it.
  void RequestItemInsertPopup(
      const std::optional<OverworldContextTarget>& target);
  void DrawItemInsertPopup();
  bool PlanningArt() const;
  bool SketchHistoryAvailable(bool redo,
                              const plan_art::Surface* target = nullptr) const;
  absl::Status StepSketchHistory(bool redo,
                                 const plan_art::Surface* target = nullptr);
  void DrawSurfacePlanCanvas(const gui::CanvasRuntime& canvas,
                             const plan_art::SurfacePlane& plane);

  absl::Status OpenSubscreenGraphics(const plan_art::Surface& expected,
                                     int cell, int quadrant);
  enum class PlanUi { kCanvasSync, kWindow, kToggle, kOpenWindow };
  void DrawArtPlanTools(const plan_art::Surface* target = nullptr,
                        PlanUi ui = PlanUi::kWindow);
  void SyncArtPlan(const plan_art::Surface* target = nullptr) {
    DrawArtPlanTools(target, PlanUi::kCanvasSync);
  }
  std::optional<PlanUi> DrawArtPlanMenu();
  void DrawScratchPlan(PlanUi ui);
  bool DrawScratchCatalog();
  void DrawPlanArtWindow(bool* p_open = nullptr);
  void OnPlanArtWindowOpened();
  void OnPlanArtWindowClosed();
  void LeavePlanArt(bool paused_for_terrain = false);
  void DrawArtPlanCanvas(const gui::CanvasRuntime& canvas,
                         const OverworldCanvasLayout& layout, int world);
  absl::Status SketchAt(const gui::CatalogArtDragPayload& payload,
                        const OverworldContextTarget& target, bool moving);
  // Catalog drop helpers (catalog_drop_editor.cc).
  void BeginCatalogDrop(const gui::CatalogArtDragPayload& payload,
                        const OverworldContextTarget& target);
  CatalogDropDestinationFacts CatalogDropFactsFor(int map_id);
  absl::StatusOr<ProjectGraphicsImportContext> BuildCatalogDropContext(
      int map_id);
  bool IsWorldOnScreen(int world) const;
  absl::Status CheckCatalogDropPages(const CatalogDropReview& review);
  void PrepareCatalogDropPreview();
  bool TryPlaceArmedItem();

  /// @brief Handle tile16 editing from context menu (MOUSE mode)
  /// Opens the Tile16 captured at menu-open through the pending-edit guard.
  void HandleTile16Edit(const OverworldContextTarget& target);
  bool SampleContextTile16(const OverworldContextTarget& target);

  /// @brief Select an overworld item using value identity matching.
  bool SelectItemByIdentity(const zelda3::OverworldItem& item_identity);

  /// @brief Clear active item selection.
  void ClearSelectedItem();

  /// @brief Get current selected item identity snapshot.
  std::optional<zelda3::OverworldItem> selected_item_identity() const {
    return selected_item_identity_;
  }

  /// @brief Resolve selected item identity to the current live item pointer.
  zelda3::OverworldItem* GetSelectedItem();
  const zelda3::OverworldItem* GetSelectedItem() const;

  /// @brief Duplicate selected item with optional pixel offset.
  bool DuplicateSelectedItem(int offset_x = 16, int offset_y = 0);

  /// @brief Move selected item by signed pixel deltas.
  bool NudgeSelectedItem(int delta_x, int delta_y);

  /// @brief Delete selected item and preserve nearest-item selection continuity.
  bool DeleteSelectedItem();
  absl::Status DeletePickedEntity(zelda3::GameEntity* target, int phase);
  absl::Status ApplyItemEdit(zelda3::OverworldItem* target,
                             const zelda3::OverworldItem& draft);
  bool DeleteItemByIdentity(const zelda3::OverworldItem& item_identity);

  // ===========================================================================
  // Keyboard Shortcuts
  // ===========================================================================

  void ToggleBrushTool() {
    if (tile_painting_)
      tile_painting_->ToggleBrushTool();
  }
  void ActivateFillTool() {
    if (tile_painting_)
      tile_painting_->ActivateFillTool();
  }
  void CycleTileSelection(int delta);
  // Map/view toggles bound through ShortcutManager (F11, Cmd/Ctrl+L,
  // Cmd/Ctrl+T, Cmd/Ctrl+Shift+I).
  void ToggleMapLock();
  void ToggleCanvasFullscreen();
  void ToggleTile16EditorWindow();
  bool Tile16MenuEnabled() const;
  void ToggleItemListWindow();
  /// Tool change from the toolbar or keys 1/2: also leaves entity modes.
  void SetEditingMode(EditingMode mode);
  /// Alt+Arrow: select the neighbouring screen in the world grid and center it.
  void SelectAdjacentMap(int dx, int dy);
  /// Select @p map_id (switching world if needed) and center it; the context
  /// menu's Related Maps entries.
  void JumpToMap(int map_id);
  // Navigate to an inspected Tile16 without changing ROM or edit history.
  void LocateOverworldTile(int map_id, int world_x, int world_y);
  /// Draws the sprite picker thumbnail for @p sprite_id (square @p size px),
  /// rendered from @p map_id's current graphics and re-rendered when that
  /// map, its graphics or the palette change (never shared with canvas art). Returns false when nothing could be
  /// drawn (no graphics yet, or the sprite has no preview tiles).
  bool DrawSpriteThumbnail(int sprite_id, int map_id, float size);
  /// True when @p sprite (an occurrence in @p phase) fails the sheet-load
  /// check on its own parent map with that occurrence as the outgoing actor.
  /// Cached per (parent graphics, phase, map roster); the roster is hashed once
  /// per frame, not per sprite. Same evaluation as the picker's model.
  bool IsSpritePlacementInvalid(const zelda3::Sprite& sprite, int phase);
  void SwitchToWorld(int world);
  // View requests; applied when the canvas child begins (safe anywhere).
  void ZoomIn();
  void ZoomOut();
  void ZoomToFit();
  void SetZoomScale(float scale);
  void ResetOverworldView();
  void CenterOverworldView();
  OverworldCanvasLayoutMode canvas_layout_mode() const {
    return canvas_layout_mode_;
  }
  bool IsUnifiedCanvas() const {
    return canvas_layout_mode_ == OverworldCanvasLayoutMode::kUnified;
  }
  bool IsSplitView() const {
    return canvas_layout_mode_ == OverworldCanvasLayoutMode::kSplitView;
  }
  OverworldCanvasLayout GetCanvasLayout() const;
  void SetCanvasLayoutMode(OverworldCanvasLayoutMode mode);

  const OverworldSplitViewState& split_view() const { return split_view_; }
  OverworldSplitViewState& mutable_split_view() { return split_view_; }
  gui::Canvas& split_pane_canvas(OverworldSplitPane pane) {
    return pane == OverworldSplitPane::kLeft ? split_left_canvas_
                                             : split_right_canvas_;
  }
  const gui::Canvas& split_pane_canvas(OverworldSplitPane pane) const {
    return pane == OverworldSplitPane::kLeft ? split_left_canvas_
                                             : split_right_canvas_;
  }
  CanvasNavigationManager* split_pane_nav(OverworldSplitPane pane) const {
    return pane == OverworldSplitPane::kLeft ? split_left_nav_.get()
                                             : split_right_nav_.get();
  }
  int split_pane_hovered_map(OverworldSplitPane pane) const {
    return split_pane_hovered_maps_[pane == OverworldSplitPane::kLeft ? 0 : 1];
  }
  gui::Canvas& ActiveOverworldCanvas();
  const gui::Canvas& ActiveOverworldCanvas() const;
  gui::Canvas& HoverOrActiveCanvas();
  const gui::Canvas& HoverOrActiveCanvas() const;
  int HoverOrActiveWorld() const;
  CanvasNavigationManager* ActiveCanvasNav() const;
  void ActivateSplitPane(OverworldSplitPane pane);
  void SwitchSplitPaneWorld(OverworldSplitPane pane, int world,
                            bool center = true);
  void SelectSplitPaneMap(OverworldSplitPane pane, int map_id);
  void ApplySplitPresetLightSpecial();
  void ApplySplitPresetDarkSpecial();
  void SetSplitLinkZoom(bool enabled);
  void SyncSplitZoomFromPane(OverworldSplitPane source_pane);
  void ZoomInSplitPane(OverworldSplitPane pane);
  void ZoomOutSplitPane(OverworldSplitPane pane);
  void ZoomFitSplitPane(OverworldSplitPane pane);
  void SetSplitPaneZoomScale(OverworldSplitPane pane, float scale);
  void ResetSplitPaneView(OverworldSplitPane pane);
  void CenterSplitPane(OverworldSplitPane pane);
  void SyncSplitCanvasSettings();
  OverworldWorldVisibility unified_world_visibility() const {
    return unified_world_visibility_;
  }
  void SetUnifiedWorldVisibility(OverworldWorldVisibility visibility);
  /// Unified jumps and world-button presses show a hidden world instead of
  /// landing on an empty part of the canvas.
  void EnsureUnifiedWorldVisible(int world);
  void ScrollToWorldBlock(int world);
  void SwitchToWorldUnified(int world);
  bool ContributeHoverPosToStatusBar(StatusBar* status_bar) const;
  /// Entity focus (entrances/exits/items/sprites); NONE = all entities.
  void SetEntityEditMode(EntityEditMode mode);
  void ToggleEntityVisibility();
  void SetEntitiesVisible(bool visible);
  bool entities_visible() const { return show_entities_; }
  const OverworldEntityVisibility& entity_visibility() const {
    return entity_visibility_;
  }
  void SetEntityVisibility(OverworldEntityVisibility visibility);
  void ShowAllEntities();
  bool IsEntityVisible(const zelda3::GameEntity* entity) const {
    return show_entities_ && entity_visibility_.IsEntityVisible(entity);
  }
  void ToggleFlyLocations();
  bool fly_locations_visible() const;
  void ToggleGrid();
  bool grid_visible() const;
  /// Open and focus the docked Map Properties window (double-click a map,
  /// context menu "Map > Map Properties").
  void OpenMapPropertiesWindow();

  /// Single entry point for changing the active Tile16 (painting + editor).
  /// Uses `Tile16Editor::RequestTileSwitch` when graphics are ready so staged
  /// edits get the unsaved dialog; defers until `Load()` completes otherwise.
  void RequestTile16Selection(int tile_id);

  bool PickTile16FromHoveredCanvas();

  /// Open the Graphics editor focused on a single sheet (`0x00..0xFE`).
  absl::Status OpenSheetInGraphicsEditor(int sheet_id,
                                         bool stay_in_overworld = false);
  /// Sheet for one Tile8 in the current map's tileset, plus the tile inside it.
  Tile8SheetSource DescribeTile8Source(int tile8_id) const;
  absl::Status OpenTile8InGraphicsEditor(int tile8_id,
                                         bool stay_in_overworld = false);

  /// Global Tile16 usage (every map, plus overlay/ASM refs when they load).
  /// Rebuilt when dirty and the mouse is up, not every frame.
  void MarkTile16UsageDirty();
  const Tile16UsageSnapshot& tile16_usage_snapshot();
  uint64_t tile16_usage_snapshot_generation() const {
    return tile16_usage_snapshot_.generation;
  }
  Tile16UsageFilter tile16_usage_filter() const { return tile16_usage_filter_; }
  void SetTile16UsageFilter(Tile16UsageFilter filter);
  void PrepareTile16UsageForSelector();
  void ApplyTile16UsageFilter();
  /// Map id and placement count for one Tile16. Cached until the index rebuilds.
  std::vector<std::pair<int, int>> Tile16MapsUsing(int tile_id);
  absl::Status SelectNextUnusedTile16();
  absl::Status CloneTile16ToSlot(int dest_id);
  absl::Status CloneTile16ToFirstUnused();
  /// Rebinds the Tile16 editor document pointer to the active world's Tile16
  /// bank (shared $3D:8000 vs OOST v1 World-1 $5A:8000).
  void SyncTile16EditorWorldBinding();
  /// Opens the Tile16 Inventory Manager panel, optionally pre-filling Source A.
  void OpenTile16InventoryManager(
      std::optional<int> prefill_tile_a = std::nullopt);
  std::optional<int> ConsumeTile16InventoryPrefillA();
  /// Applies a safe Tile16 swap/replace/relocate as one Undoable action.
  absl::Status ApplyUndoableTile16Swap(
      const zelda3::Tile16SwapRequest& request);
  /// Auto-discovered or manually loaded abyss_tile16_catalog.json metadata.
  const zelda3::Tile16Catalog* tile16_catalog() const {
    return tile16_catalog_.has_value() ? &*tile16_catalog_ : nullptr;
  }
  absl::Status LoadTile16Catalog(const std::string& path);
  /// Project terrain catalog (material tags / semantic labels).
  const core::TerrainCatalog* terrain_catalog() const {
    return terrain_catalog_.has_value() ? &*terrain_catalog_ : nullptr;
  }
  core::TerrainCatalog* mutable_terrain_catalog() {
    return terrain_catalog_.has_value() ? &*terrain_catalog_ : nullptr;
  }
  const std::string& terrain_catalog_path() const {
    return terrain_catalog_path_;
  }
  absl::Status LoadTerrainCatalog(const std::string& path);
  absl::Status EnsureTerrainCatalogForEdit();
  absl::Status SaveTerrainCatalog();
  std::map<uint16_t, std::set<std::string>> CollectTile16PinSources() const;
  /// No-ops until a watched graphics sheet revision changes, then rebuilds the
  /// Tile16 preview from the new pixels.
  absl::Status SyncTile16PreviewWithGraphics();

  /// Undoable Area Graphics / ZSCustomOverworld flag & group slot edits.
  absl::Status SetZSCustomTileGfxGroupsEnabled(bool enabled,
                                               bool record_undo = true);
  absl::Status SetZSCustomMainPaletteEnabled(bool enabled,
                                             bool record_undo = true);
  absl::Status EditVanillaAreaGfxGroupSlot(int area_gfx_id, int slot_0_to_3,
                                           uint8_t sheet_id,
                                           bool record_undo = true);

  // ===========================================================================
  // WindowContent View Hooks
  // ===========================================================================
  // These are used by focused WindowContent wrappers around Overworld views.
  // Drawing is delegated to OverworldCanvasRenderer.

  absl::Status DrawAreaGraphics() {
    if (is_lyra_preview()) {
      ImGui::TextDisabled(
          "Read-only preview: area graphics editing unavailable");
      return absl::OkStatus();
    }
    NormalizeCurrentSelectionState();
    if (!canvas_renderer_)
      return absl::FailedPreconditionError("Renderer not initialized");
    return canvas_renderer_->DrawAreaGraphics();
  }
  absl::Status DrawTile16Selector() {
    if (is_lyra_preview()) {
      ImGui::TextDisabled("Read-only preview: Tile16 editing unavailable");
      return absl::OkStatus();
    }
    if (!canvas_renderer_)
      return absl::FailedPreconditionError("Renderer not initialized");
    return canvas_renderer_->DrawTile16Selector();
  }
  void DrawMapProperties() {
    if (is_lyra_preview()) {
      ImGui::TextDisabled(
          "Read-only preview: map properties editing unavailable");
      return;
    }
    NormalizeCurrentSelectionState();
    if (canvas_renderer_)
      canvas_renderer_->DrawMapProperties();
  }

  /// Clears in-progress native screen color picker state (map reload, etc.).
  void CancelScreenColorEdit();

  /// @brief Invalidate cached graphics for a specific map or all maps
  /// @param map_id The map to invalidate (-1 to invalidate all maps)
  /// Call this when palette or graphics settings change.
  void InvalidateGraphicsCache(int map_id = -1) {
    if (map_refresh_)
      map_refresh_->InvalidateGraphicsCache(map_id);
    InvalidateDiagnosticsCache(map_id);
  }
  absl::Status DrawScratchSpace();
  absl::Status DrawShapePresetsPanel();
  absl::Status LoadShapePresets();
  absl::Status SaveShapePresetAssets();
  absl::Status ActivateShapePreset(ShapePresetScope scope,
                                   absl::string_view id);
  void RequestSavePresetFromSelection();
  void RequestSavePresetFromScratch();
  void RequestEditShapePreset(ShapePresetScope scope, absl::string_view id);
  void OpenShapePresetsWindow();
  void DrawTile8Selector() {
    if (is_lyra_preview()) {
      ImGui::TextDisabled("Read-only preview: Tile8 editing unavailable");
      return;
    }
    if (canvas_renderer_)
      canvas_renderer_->DrawTile8Selector();
  }
  absl::Status UpdateGfxGroupEditor();
  void DrawV3Settings() {
    if (is_lyra_preview()) {
      ImGui::TextDisabled("Read-only preview: overworld settings unavailable");
      return;
    }
    NormalizeCurrentSelectionState();
    if (canvas_renderer_)
      canvas_renderer_->DrawV3Settings();
  }

  /// @brief Access usage statistics card for panel
  UsageStatisticsCard* usage_stats_card() { return usage_stats_card_.get(); }

  /// @brief Access debug window card for panel
  DebugWindowCard* debug_window_card() { return debug_window_card_.get(); }

  /// @brief Access the Tile16 Editor for panel integration
  Tile16Editor& tile16_editor() { return tile16_editor_; }
  const Tile16Editor& tile16_editor() const { return tile16_editor_; }
  bool show_tile_hover_tooltips() const {
    return canvas_renderer_ ? canvas_renderer_->show_tile_hover_tooltips()
                            : false;
  }
  void SetShowTileHoverTooltips(bool show) {
    if (canvas_renderer_) {
      canvas_renderer_->SetShowTileHoverTooltips(show);
    } else {
      tile16_editor_.SetShowHoverTooltips(show);
    }
  }

  /// @brief Read-only access for integration tests that verify refresh output.
  const gfx::Tilemap& tile16_blockset() const { return tile16_blockset_; }
  const gfx::Bitmap& current_gfx_bmp_for_testing() const {
    return current_gfx_bmp_;
  }

  /// @brief Resolve the entity workbench window content (may be null).
  OverworldEntityWorkbench* GetWorkbench();

  /// @brief Draw the main overworld canvas
  void DrawOverworldCanvas();
  bool CanUseTabletMap() const {
    return all_gfx_loaded_ && overworld_.is_loaded() && !is_lyra_preview();
  }
  void DrawTabletMap() {
    NormalizeCurrentSelectionState();
    if (canvas_renderer_)
      canvas_renderer_->DrawOverworldCanvas(false);
  }
  void FinishTabletStroke() { SuspendCanvasInteraction(); }

 private:
  std::shared_ptr<OosvPanel> subscreen_workspace_;
  void ResetSurfaceSketch();
  bool ScratchTerrainBlocked() const;
  bool ScratchTerrainPausedPlan() const;
  void ActivateScratchTerrain();
  void CloseSubscreenWorkspace();
  void DrawSubscreenWorkspace();
  absl::Status ResolveSubscreenPlan(plan_art::SurfacePlane& out,
                                    std::string* assignment = nullptr);
  void SuspendCanvasInteraction();
  void PersistUnifiedWorldVisibility();
  void FocusLyraTerrain();
  bool MinishAvailable() const;
  bool MinishActive() const { return minish_active_ && MinishAvailable(); }
  void EnterMinish(bool bg = false);
  bool bg_active_ = false;
  // Coordinates on this plane are independent of the selected playable map.
  int bg_world_ = 0, bg_map_ = 0;
  EditingMode before_bg_mode_ = EditingMode::DRAW_TILE;
  CanvasNavigationManager bg_navigation_;
  int bg_graphics_ = -1;
  uint64_t bg_serial_ = 0;
  int Tile16SourceMap() const {
    return bg_active_ && bg_graphics_ >= 0 ? bg_graphics_ : current_map_;
  }
  struct OverlayAtlas {
    gfx::Bitmap tiles;
    int host = -1;
    int source = -1;
    uint64_t serial = 0;
  };
  std::array<OverlayAtlas, MinishTerrain::kCount> overlay_atlases_;
  int OverlayHostFor(int slot, int preferred) const;
  absl::Status RefreshOverlayAtlas(int slot);
  void DrawOverlayCanvas();
  std::unique_ptr<MinishTerrain> overlays_;
  MinishTerrain* Surface() {
    return bg_active_ ? overlays_.get() : minish_.get();
  }
  gfx::Bitmap& SurfaceAtlas() {
    return bg_active_ ? overlay_atlases_[overlays_->index()].tiles
                      : minish_atlas_;
  }
  void LeaveMinish();
  void ResetMinish();
  void DrawMinishCanvas();
  void DrawMinishProperties();
  void AttachSurfaceUsers(GraphicsEditContext& context);
  absl::StatusOr<zelda3::OverworldMap> ResolveMinishLook(
      const MinishTerrain::Look& look);
  absl::StatusOr<zelda3::OverworldMap> ResolveMinishGraphics();
  absl::Status ResolveMinishPlan(plan_art::SurfacePlane& out);
  absl::Status OpenMinishGraphics(int tile, int quadrant);
  std::shared_ptr<int> minish_session_;
  int minish_quadrant_ = 0;
  std::string minish_graphics_error_;
  absl::Status RefreshMinishAtlas();
  std::unique_ptr<MinishTerrain> minish_;
  bool minish_active_ = false;
  bool minish_grid_ = false;
  bool minish_painting_ = false;
  bool minish_fit_ = false;
  std::string minish_copy_error_;
  gui::Canvas minish_canvas_{"OwMinish", ImVec2(512, 512),
                             gui::CanvasGridSize::k16x16};
  gfx::Bitmap minish_atlas_;
  std::string minish_visual_revision_;
  std::optional<MinishTerrain::Look> minish_atlas_look_;
  absl::Status minish_status_;
  project::YazeProject* TerrainProject() const {
    return project_context_provider_ ? project_context_provider_()
                                     : dependencies_.project;
  }
  std::function<project::YazeProject*()> project_context_provider_;
  friend class AuthoringSaveWorkflowTestPeer;
  friend class ProjectGraphicsImportSaveTestPeer;
  friend class ProjectGraphicsImportWorkflowTestPeer;
  friend class NativePropertySaveTestPeer;
  friend class OverworldEditorStateTestPeer;
  friend class ShapePresetsTestPeer;
  friend class Tile16InventoryPanel;
  friend void DrawAreaGraphicsControls(
      OverworldEditor* editor, const std::function<void()>& draw_tile8_tab);
  void DrawProjectGraphicsSource();
  void DrawProjectGraphicsImport();
  std::string ProjectGraphicsPath() const;
  absl::Status ReloadProjectGraphics();
  absl::Status RefreshPendingProjectGraphics();
  absl::StatusOr<ProjectGraphicsImportContext> GraphicsImportContext();
  std::shared_ptr<ProjectGraphicsSource> graphics_source_;
  const project::YazeProject* graphics_source_project_ = nullptr;
  bool graphics_source_open_ = false;
  bool graphics_import_applied_ = false;
  int graphics_source_tile_ = 0;
  int graphics_source_palette_ = 5;
  int graphics_source_index_ = 1;
  absl::Status graphics_source_status_;
  std::string graphics_source_message_;
  zelda3::OverworldGraphicsPreview graphics_preview_baseline_;
  zelda3::OverworldGraphicsDisplayOverrides graphics_display_overrides_;
  std::map<std::filesystem::path, std::filesystem::file_time_type>
      graphics_preview_file_mtimes_;
  std::chrono::steady_clock::time_point last_graphics_preview_poll_{};
  std::array<char, 1024> graphics_import_path_{};
  std::optional<ProjectGraphicsImportAsset> graphics_import_asset_;
  std::optional<ProjectGraphicsImportPlan> graphics_import_plan_;
  ProjectGraphicsImportBindings graphics_import_bindings_;
  ProjectGraphicsImportBindings graphics_import_applied_bindings_;
  std::string graphics_import_pack_;
  bool graphics_import_ranges_reviewed_ = false;
  int upgrade_target_version_ = 3;

  // Identifies the exact descriptor image bound to this model. The session
  // reload path may restore those bytes after a refused ROM replacement.
  std::string lyra_loaded_rom_sha1_;
  int lyra_terrain_brush_ = 0x2103;
  std::string graphics_preview_config_path_;
  // ===========================================================================
  // Entity Interaction System
  // ===========================================================================
  // Handles mouse interactions with entities in MOUSE mode.

  /// @brief Handle overworld keyboard shortcuts and edit-mode hotkeys

  /// @brief Clamp and synchronize stale map/world selection before panels draw.
  bool NormalizeCurrentSelectionState();

  // ===========================================================================
  // Map Refresh System (delegated to MapRefreshCoordinator)
  // ===========================================================================

  /// @brief Initialize the map refresh coordinator (called during Initialize)
  void InitMapRefreshCoordinator();
  void InitMapTextureCoordinator();
  void InitInteractionCoordinator();

  // Convenience delegation methods for internal use
  void RefreshChildMap(int map_index) {
    if (map_refresh_ && !IsProjectTerrainMap(map_index))
      map_refresh_->RefreshChildMap(map_index);
  }
  void RefreshOverworldMap() {
    if (map_refresh_ && !IsProjectTerrainMap(current_map_))
      map_refresh_->RefreshOverworldMap();
  }
  void RefreshOverworldMapOnDemand(int map_index) {
    if (map_refresh_ && !IsProjectTerrainMap(map_index))
      map_refresh_->RefreshOverworldMapOnDemand(map_index);
  }
  void RefreshChildMapOnDemand(int map_index) {
    if (map_refresh_ && !IsProjectTerrainMap(map_index))
      map_refresh_->RefreshChildMapOnDemand(map_index);
  }
  absl::Status RefreshMapPalette(int map_id = -1) {
    if (IsProjectTerrainMap(map_id < 0 ? current_map_ : map_id))
      return absl::OkStatus();
    if (map_refresh_)
      return map_refresh_->RefreshMapPalette(map_id);
    return absl::FailedPreconditionError(
        "MapRefreshCoordinator not initialized");
  }
  void RefreshMapProperties(int map_id = -1) {
    if (map_refresh_ &&
        !IsProjectTerrainMap(map_id < 0 ? current_map_ : map_id))
      map_refresh_->RefreshMapProperties(map_id);
  }
  absl::Status RefreshTile16Blockset() {
    if (bg_active_ && bg_graphics_ >= 0 && map_refresh_)
      return map_refresh_->RefreshTile16Blockset(bg_graphics_);
    if (IsProjectTerrainMap(current_map_))
      return absl::OkStatus();
    if (map_refresh_)
      return map_refresh_->RefreshTile16Blockset();
    return absl::FailedPreconditionError(
        "MapRefreshCoordinator not initialized");
  }
  void UpdateBlocksetWithPendingTileChanges() {
    if (map_refresh_ && !IsProjectTerrainMap(current_map_))
      map_refresh_->UpdateBlocksetWithPendingTileChanges();
  }
  void ForceRefreshGraphics(int map_index) {
    for (auto& atlas : overlay_atlases_)
      if (atlas.source == map_index || atlas.host == map_index)
        atlas.source = -1;
    if (map_refresh_ && !IsProjectTerrainMap(map_index))
      map_refresh_->ForceRefreshGraphics(map_index);
  }
  void RefreshSiblingMapGraphics(int map_index, bool include_self = false) {
    if (map_refresh_ && !IsProjectTerrainMap(map_index))
      map_refresh_->RefreshSiblingMapGraphics(map_index, include_self);
  }

  // ===========================================================================
  // Tile Editing System
  // ===========================================================================
  // Handles tile painting and selection on the main canvas.

  /// @brief Initialize the tile painting manager (called after graphics load)
  void InitTilePaintingManager();

  /// @brief Check for tile edits - delegates to TilePaintingManager
  void CheckForOverworldEdits();

  /// @brief Check for map changes and refresh if needed
  absl::Status CheckForCurrentMap();

  void HandleMapInteraction();
  void UpdateBlocksetSelectorState();

  /// @brief Scroll the blockset canvas to show the current selected tile16
  void ScrollBlocksetCanvasToCurrentTile();

  /// @brief Initialize the canvas navigation manager (called during Initialize)
  void InitCanvasNavigationManager();

  absl::Status OpenGraphicsForContextTile16WithMode(
      const OverworldContextTarget& target, bool stay_in_overworld);

  // Canvas navigation (delegated to CanvasNavigationManager)
  void DrawEntityPopups();
  void OpenEntityContextMenu(zelda3::GameEntity* entity);
  void DrawEntityContextMenu();
  zelda3::GameEntity* ResolveEditingEntity();

  // ===========================================================================
  // Texture and Graphics Loading
  // ===========================================================================

  /// @brief Create textures for deferred map bitmaps on demand
  void ProcessDeferredTextures();

  /// @brief Mark maps for a graphics rebuild when a sheet they use changed in
  /// the session's sheet store (an unsaved Graphics editor edit).
  void RefreshMapsForSheetEdits();

  /// @brief Ensure a specific map has its texture created
  void EnsureMapTexture(int map_index);
  void PrimeWorldMaps(int world, bool process_texture_queue = false);
  // ===========================================================================
  // Canvas Navigation (delegated to CanvasNavigationManager)
  // ===========================================================================

  // ===========================================================================
  // Canvas Automation API
  // ===========================================================================
  // Integration with automation testing system.

  void SetupCanvasAutomation();
  gui::Canvas* GetOverworldCanvas() { return &ow_map_canvas_; }
  /**
   * @brief Set a Tile16 cell via canvas automation.
   *
   * Coordinate interpretation depends on the active canvas layout mode:
   * - `Single` (`OverworldCanvasLayoutMode::kSingleWorld`): `x, y` are
   *   world-local Tile16 coordinates in `current_world_`.
   * - `Unified` (`OverworldCanvasLayoutMode::kUnified`): `x, y` are
   *   unified-canvas Tile16 coordinates (`(x * 16, y * 16)` in 1x canvas
   *   pixels), resolved to the target world and map via
   *   `OverworldCanvasLayout::MapAt` (gutters and the empty SE quadrant return
   *   `false`).
   */
  bool AutomationSetTile(int x, int y, int tile_id);

  /**
   * @brief Query a Tile16 cell via canvas automation.
   *
   * Uses the same layout-dependent `x, y` Tile16 coordinate space as
   * `AutomationSetTile`: world-local Tile16 coordinates in `Single` mode, and
   * unified-canvas Tile16 coordinates resolved via
   * `OverworldCanvasLayout::MapAt` in `Unified` mode (returning `-1` on gutters
   * or out-of-bounds coordinates).
   */
  int AutomationGetTile(int x, int y);

  // ===========================================================================
  // Scratch Space System
  // ===========================================================================
  // Workspace for planning tile layouts before placing them on the map.

  absl::Status SaveCurrentSelectionToScratch();
  absl::Status SaveCurrentSelectionIntoActiveScratchPage();
  absl::Status LoadScratchToSelection();
  absl::Status ClearScratchSpace();
  void DrawScratchSpaceEdits();
  void DrawScratchSpacePattern();
  void DrawScratchSpaceSelection();
  void UpdateScratchBitmapTile(int tile_x, int tile_y, int tile_id);
  absl::Status LoadScratchPad();
  absl::Status SaveScratchPad();
  void BeginScratchEdit();
  void FinishScratchEdit(const std::string& description);
  absl::Status RestoreScratchState(const ScratchWorkspaceState& state);
  absl::Status FlushScratchPadIfDirty();
  absl::Status RebuildScratchBitmapFromTileData();
  void MarkScratchSpaceDirty();

  // ===========================================================================
  // Undo/Redo System
  // ===========================================================================
  // Tracks tile paint operations for undo/redo functionality.
  // Operations within 500ms are batched to reduce undo point count.

  struct OverworldUndoPoint {
    int map_id = 0;
    int world = 0;  // 0=Light, 1=Dark, 2=Special
    std::vector<std::pair<std::pair<int, int>, int>>
        tile_changes;  // ((x,y), old_tile_id)
    std::chrono::steady_clock::time_point timestamp;
  };

  void CreateUndoPoint(int map_id, int world, int x, int y, int old_tile_id);
  void FinalizePaintOperation();
  auto& GetWorldTiles(int world);
  OverworldItemsSnapshot CaptureItemUndoSnapshot() const;
  void RestoreItemUndoSnapshot(const OverworldItemsSnapshot& snapshot);
  void PushItemUndoAction(OverworldItemsSnapshot before,
                          std::string description);
  void RefreshNativeAreaEditState();
  absl::Status ApplyBringInMap(const OverworldMapDocument& now,
                               const OverworldMapDocument& target,
                               const OverworldMapSource& source);
  absl::Status ApplyOverworldPropertyEdit(const OverworldPropertyEdit& edit,
                                          bool record_undo = true);
  absl::Status ApplyOverworldPropertyEdits(
      const std::vector<OverworldPropertyEdit>& edits,
      const std::string& description, bool record_undo = true);
  friend class ProjectOpenResilienceTestPeer;
  absl::Status RenameProjectResourceLabelWithUndo(const std::string& type,
                                                  int id,
                                                  const std::string& label);

  // ===========================================================================
  // Editing Mode State
  // ===========================================================================

  EditingMode current_mode = EditingMode::DRAW_TILE;
  EditingMode previous_mode = EditingMode::DRAW_TILE;
  EntityEditMode entity_edit_mode_ = EntityEditMode::NONE;

  enum OverworldProperty {
    LW_AREA_GFX,
    DW_AREA_GFX,
    LW_AREA_PAL,
    DW_AREA_PAL,
    LW_SPR_GFX_PART1,
    LW_SPR_GFX_PART2,
    DW_SPR_GFX_PART1,
    DW_SPR_GFX_PART2,
    LW_SPR_PAL_PART1,
    LW_SPR_PAL_PART2,
    DW_SPR_PAL_PART1,
    DW_SPR_PAL_PART2,
  };

  // ===========================================================================
  // Current Selection State
  // ===========================================================================

  int current_world_ = 0;  // 0=Light, 1=Dark, 2=Special
  // Track committed selections only. Rendering the other split pane
  // temporarily swaps current_map_ without changing the user's selection.
  uint64_t selection_revision_ = 0;
  struct Tile16ReturnCursor {
    int map;
    int tile;
    int editor_tile;
    uint64_t revision;
    uint64_t active_brush;
    uint64_t last_brush;
    bool scratch_active;
    bool ordinary;

    bool operator==(const Tile16ReturnCursor&) const = default;
    bool StillCurrent(const Tile16ReturnCursor& live) const {
      return ordinary && *this == live;
    }
    bool CanReturn(int page, int target, bool draft, bool pending) const {
      if (map == page && tile == target && editor_tile == target)
        return true;
      return !draft && !pending && !scratch_active && !active_brush;
    }
  };
  Tile16ReturnCursor GraphicsReturnCursor() const {
    return {Tile16SourceMap(),
            current_tile16_,
            tile16_editor_.current_tile16(),
            selection_revision_,
            tile_painting_ ? tile_painting_->selection_id() : 0,
            tile_painting_ ? tile_painting_->last_selection_id() : 0,
            scratch_select_active_,
            (!MinishActive() || bg_active_) && !subscreen_workspace_};
  }

  int current_map_ = 0;     // Current map index (0-159)
  int current_parent_ = 0;  // Parent map for multi-area
  int hovered_map_ = -1;    // Physical screen under the cursor, or -1
  int current_blockset_ = 0;
  int game_state_ = 1;      // 0=Beginning, 1=Pendants, 2=Crystals
  int current_tile16_ = 0;  // Selected tile16 for painting
  int selected_entrance_ = 0;
  int selected_usage_map_ = 0xFFFF;

  // Selected tile IDs for rectangle selection
  std::vector<int> selected_tile16_ids_;

  // ===========================================================================
  // Loading State
  // ===========================================================================

  bool all_gfx_loaded_ = false;
  bool map_blockset_loaded_ = false;

  /// Selection requested before overworld gfx/blockset init; applied in
  /// `Load()` after `Tile16Editor::Initialize`.
  std::optional<int> pending_tile16_selection_after_gfx_;

  // ===========================================================================
  // Canvas Interaction State
  // ===========================================================================

  bool overworld_canvas_fullscreen_ = false;
  bool is_dragging_entity_ = false;
  /// Item state before an in-progress canvas drag (drag undo).
  std::optional<OverworldItemsSnapshot> drag_item_snapshot_;
  bool dragged_entity_free_movement_ = false;
  friend class OverworldEditorStateTestPeer;

  void InitSplitPaneNavigation(OverworldSplitPane pane);

  bool current_map_lock_ = false;
  OverworldCanvasLayoutMode canvas_layout_mode_ =
      OverworldCanvasLayoutMode::kSingleWorld;
  OverworldWorldVisibility unified_world_visibility_{};
  OverworldSplitViewState split_view_{};
  std::array<int, 2> split_pane_parents_{{0, 0x80}};
  std::array<int, 2> split_pane_hovered_maps_{{-1, -1}};
  bool syncing_split_zoom_ = false;
  bool pending_skipped_native_items_warning_ = false;
  float pre_unified_scale_ = 1.0f;

  // ===========================================================================
  // Property Windows (Standalone, Not PanelManager)
  // ===========================================================================

  bool show_custom_bg_color_editor_ = false;
  bool show_overlay_editor_ = false;
  // Area subscreen layers (background behind map vs foreground over map) are
  // shown by default, like the game; toolbar/view toggles hide them.
  bool show_bg_subscreen_layer_ = true;
  bool show_fg_subscreen_layer_ = true;
  std::map<int, ScreenSubscreenOverride> screen_subscreen_overrides_;
  struct PngExportDialogState {
    bool pending_open = false;
    OverworldPngExportOptions options;
    std::string status_message;
    bool status_is_error = false;
    std::vector<OverworldScreenOverlayInfo> overlay_cache;
    OverworldPngExportTarget cached_target = OverworldPngExportTarget::kKalyxo;
    size_t cached_map_count = 0;
    bool overlay_cache_valid = false;
  };
  PngExportDialogState png_export_dialog_;
  bool show_event_overlay_preview_ = false;
  bool event_overlay_edit_mode_ = false;
  bool event_overlay_erase_tool_ = false;
  std::optional<int> pending_event_overlay_map_id_;
  zelda3::MapEventOverlay pending_event_overlay_before_;
  bool show_entities_ = true;
  OverworldEntityVisibility entity_visibility_;
  void ClearHiddenEntitySelections();

  // ===========================================================================
  // UI Subsystem Components
  // ===========================================================================

  std::unique_ptr<OverworldCanvasRenderer> canvas_renderer_;
  std::unique_ptr<CanvasNavigationManager> canvas_nav_;
  std::unique_ptr<CanvasNavigationManager> split_left_nav_;
  std::unique_ptr<CanvasNavigationManager> split_right_nav_;
  std::unique_ptr<TilePaintingManager> tile_painting_;
  LiveProposalInbox live_proposals_;
  MapReviewProvider map_review_;
  int reviewed_map_ = -1;
  int reviewed_frame_ = -1;
  std::unique_ptr<zelda3::OverworldUpgradeSystem> upgrade_system_;
  std::unique_ptr<EntityMutationService> entity_mutation_service_;
  std::unique_ptr<OverworldInteractionCoordinator> interaction_coordinator_;
  std::unique_ptr<MapRefreshCoordinator> map_refresh_;
  std::unique_ptr<OverworldMapTextureCoordinator> map_texture_;
  std::unique_ptr<MapPropertiesSystem> map_properties_system_;
  std::unique_ptr<OverworldSidebar> sidebar_;

  // Sole owner of the focused-palette history link. Graphics markers hold only
  // a weak_ptr, so they go inert when this editor is destroyed.
  std::shared_ptr<PaletteHistoryLink> palette_history_link_;

  // Edit Area Palette swatch picker: hover/compare/cancel/apply-once model.
  AreaPalettePreview area_palette_preview_;
  bool area_palette_preview_hosted_ = false;
  void ConfigureAreaPalettePreview();
  AreaPaletteScope AreaPaletteScopeFor(int property_map) const;
  std::unique_ptr<OverworldEntityRenderer> entity_renderer_;
  std::unique_ptr<FlightPathOverlay> flight_path_overlay_;
  std::unique_ptr<OverworldCollisionOverlay> collision_overlay_;
  std::unique_ptr<OverworldDiagnosticsOverlay> diagnostics_overlay_;
  std::unique_ptr<OverworldToolbar> toolbar_;

  // ===========================================================================
  // Scratch Space System (Unified Single Workspace)
  // ===========================================================================

  ScratchWorkspace scratch_workspace_;
  gfx::Bitmap scratch_bitmap_;
  std::optional<ScratchWorkspaceState> scratch_edit_before_;
  bool scratch_space_dirty_ = false;
  absl::Status scratch_load_status_;
  absl::Status scratch_action_status_;
  absl::Status scratch_save_status_;
  bool scratch_initialized_ = false;
  std::filesystem::path scratch_path_;
  uint64_t scratch_name_id_ = 0;
  std::array<char, 129> scratch_name_buffer_{};
  uint64_t scratch_resize_id_ = 0;
  std::array<int, 2> scratch_resize_dimensions_{16, 16};
  int scratch_preview_map_ = -1;
  uint64_t scratch_preview_revision_ = 0;
  bool scratch_paint_gesture_owned_ = false;
  bool scratch_select_active_ = false;
  ImVec2 scratch_select_min_{-1, -1};
  ImVec2 scratch_select_max_{-1, -1};
  bool scratch_selecting_ = false;
  ImVec2 scratch_drag_start_{-1, -1};
  gui::AdaptiveSheetScaleMode scratch_scale_mode_ =
      gui::AdaptiveSheetScaleMode::kFit;

  // ===========================================================================
  // Shape Presets System
  // ===========================================================================

  struct ShapePresetThumbnail {
    std::unique_ptr<gfx::Bitmap> bitmap;
    uint64_t revision = 0;
  };

  struct ShapePresetDraft {
    bool open_requested = false;
    bool open = false;
    bool editing_existing = false;
    std::string original_id;
    ShapePresetScope original_scope = ShapePresetScope::kProject;
    ShapePresetScope target_scope = ShapePresetScope::kProject;
    int width = 0;
    int height = 0;
    std::vector<int> original_tiles;
    std::vector<int> tiles;
    std::array<char, 129> name_buf{};
    std::array<char, 256> tags_buf{};
    bool restrict_world = false;
    int compat_world = 0;
    bool restrict_area_gfx = false;
    int compat_area_gfx = 0;
    std::array<char, 256> note_buf{};
    int mask_tile_idx = 0;
    std::string error_message;
  };

  void DrawSaveShapePresetModal();
  void RetireShapePresetThumbnails();
  gfx::Bitmap* EnsureShapePresetThumbnail(const ShapePreset& preset,
                                          const std::string& cache_key);
  absl::Status RebuildShapePresetBitmap(const ShapePreset& preset,
                                        gfx::Bitmap& bitmap,
                                        uint64_t& revision);
  absl::Status FlushShapePresetsIfDirty();
  absl::Status RestoreShapePresetState(const ShapePresetLibraryState& state);
  absl::Status ApplyShapePresetMutation(
      const std::string& description, const std::function<absl::Status()>& fn);
  void BeginSavePresetDraft(
      const TileBrush& brush, std::string suggested_name,
      std::vector<std::string> tags, ShapePresetCompatibility compat,
      bool editing_existing = false,
      ShapePresetScope existing_scope = ShapePresetScope::kProject,
      std::string existing_id = "");

  ShapePresetLibrary shape_presets_;
  std::unordered_set<int> saved_formation_ids_;
  absl::Status saved_formation_status_ =
      absl::FailedPreconditionError("Formation sources not checked");
  bool shape_presets_initialized_ = false;
  std::filesystem::path shape_presets_project_path_;
  absl::Status shape_preset_action_status_;
  int shape_preset_scope_filter_ = 0;
  std::string shape_preset_tag_filter_;
  std::array<char, 128> shape_preset_search_buf_{};
  std::optional<std::pair<ShapePresetScope, std::string>> active_shape_preset_;
  std::unordered_map<std::string, ShapePresetThumbnail>
      shape_preset_thumbnails_;
  std::unique_ptr<gfx::Bitmap> shape_preset_draft_bitmap_;
  uint64_t shape_preset_draft_revision_ = 0;
  ShapePresetDraft shape_preset_draft_;

  // ===========================================================================
  // Core Data References
  // ===========================================================================

  gfx::Tilemap tile16_blockset_;

  Rom* rom_;
  zelda3::GameData* game_data_ = nullptr;
  gfx::IRenderer* renderer_ = nullptr;

  // Sub-editors
  Tile16Editor tile16_editor_{rom_, &tile16_blockset_};
  GfxGroupEditor gfx_group_editor_;
  PaletteEditor palette_editor_;

  // ===========================================================================
  // Graphics Data
  // ===========================================================================

  gfx::SnesPalette palette_;
  gfx::Bitmap selected_tile_bmp_;
  gfx::Bitmap tile16_blockset_bmp_;
  gfx::Bitmap current_gfx_bmp_;
  gfx::Bitmap all_gfx_bmp;
  std::array<gfx::Bitmap, zelda3::kExpandedMapCount> maps_bmp_;
  gfx::BitmapTable current_graphics_set_;
  std::vector<gfx::Bitmap> picker_thumbs_;  // Per-id, keyed by map+gfx+palette
  SpriteThumbnailKeys picker_thumb_keys_;
  SpritePlacementFlagCache sprite_flag_cache_;

  // ===========================================================================
  // Overworld Data Layer
  // ===========================================================================

  zelda3::Overworld overworld_{rom_};
  bool map_tile_save_transaction_open_ = false;
  zelda3::OverworldBlockset refresh_blockset_;

  // ===========================================================================
  // Entity State
  // ===========================================================================

  zelda3::OverworldEntranceTileTypes entrance_tiletypes_ = {};

  zelda3::GameEntity* current_entity_ = nullptr;
  zelda3::GameEntity* dragged_entity_ = nullptr;
  std::optional<zelda3::OverworldItem> selected_item_identity_;
  std::optional<OverworldEntityEditingTarget> editing_target_;

  // Edit buffers for popups (session-specific)
  zelda3::OverworldEntrance edit_entrance_;
  zelda3::OverworldExit edit_exit_;
  zelda3::OverworldItem edit_item_;
  zelda3::Sprite edit_sprite_;

  // Deferred entity insertion (needed for popup flow from context menu)
  std::optional<OverworldEntityInsertionRequest> pending_entity_insertion_;
  std::optional<OverworldContextTarget> item_insert_target_;
  bool item_insert_popup_requested_ = false;
  CatalogDropEditorState catalog_drop_;
  bool item_placement_armed_ = false;
  uint8_t armed_item_id_ = 0;
  std::string insert_error_;

  // ===========================================================================
  // Canvas Components
  // ===========================================================================

  gui::Canvas ow_map_canvas_{"OwMap", kOverworldCanvasSize,
                             gui::CanvasGridSize::k64x64};
  gui::Canvas split_left_canvas_{"OwSplitLeft", kOverworldCanvasSize,
                                 gui::CanvasGridSize::k64x64};
  gui::Canvas split_right_canvas_{"OwSplitRight", kOverworldCanvasSize,
                                  gui::CanvasGridSize::k64x64};
  gui::Canvas current_gfx_canvas_{"CurrentGfx", kCurrentGfxCanvasSize,
                                  gui::CanvasGridSize::k32x32};
  gui::Canvas blockset_canvas_{"OwBlockset", kBlocksetCanvasSize,
                               gui::CanvasGridSize::k32x32};
  std::unique_ptr<gui::TileSelectorWidget> blockset_selector_;
  gui::Canvas graphics_bin_canvas_{"GraphicsBin", kGraphicsBinCanvasSize,
                                   gui::CanvasGridSize::k16x16};
  gui::Canvas properties_canvas_;
  gui::Canvas scratch_canvas_{"ScratchSpace", ImVec2(320, 480),
                              gui::CanvasGridSize::k16x16};
  std::unordered_map<int, std::unique_ptr<gui::Canvas>> focused_map_canvases_;
  bool focused_map_grid_ = true;

  // ===========================================================================
  // Panel Cards
  // ===========================================================================

  std::unique_ptr<UsageStatisticsCard> usage_stats_card_;
  std::unique_ptr<DebugWindowCard> debug_window_card_;

  absl::Status status_;

  // ===========================================================================
  // Undo/Redo State
  // ===========================================================================

  std::optional<OverworldUndoPoint> current_paint_operation_;

  // ===========================================================================
  // Event Listeners
  // ===========================================================================

  int palette_listener_id_ = -1;

  void LoadTile16Protection();
  void LoadDefaultTile16Catalog();
  void LoadDefaultTerrainCatalog();
  void RebuildTile16UsageSnapshot();
  void RebuildTile16AllocationGate(Tile16UsageSnapshot* snapshot);
  // Re-reads every usage and protection source now (clone use, redo).
  void RebuildTile16UsageSnapshotForAllocation();
  // Dedicated-W1 clone destinations -> the slot's definition BEFORE the clone.
  // A later write into a slot that is back at that definition (redo after undo)
  // is a fresh allocation and is revalidated; any other write is an edit of a
  // slot that already changed (undo, tweaks) and stays generic.
  std::unordered_map<int, Tile16Words> tile16_w1_clone_origin_;
  // Oracle-only: W1 allocation is restricted only for an Oracle-compatible
  // project whose W1 Tile16 bank is dedicated. Everything else is generic.
  bool Tile16W1AllocationRestricted();
  // `offered_as_free` is true when the caller was handed this ID as an
  // allocation (FirstUnused, or a cached snapshot that listed it): a placement
  // that appeared since then refuses instead of becoming a manual overwrite.
  absl::Status CloneTile16ToSlotChecked(int dest_id, bool offered_as_free);
  // ROM-backed original W0/W1 definitions (the baseline an unsaved edit is
  // compared with). Re-read by RebuildTile16UsageSnapshotForAllocation.
  std::vector<gfx::Tile16> tile16_baseline_w0_;
  std::vector<gfx::Tile16> tile16_baseline_w1_;
  std::string tile16_baseline_gap_;
  bool tile16_baseline_valid_ = false;
  // `proposed_clean_id` values found in the loaded catalog file (the catalog
  // loader drops that field). Gap text is set when the file cannot be read.
  std::unordered_set<int> tile16_catalog_proposed_ids_;
  std::string tile16_catalog_proposed_gap_;
  std::string tile16_catalog_proposed_path_;
  bool tile16_catalog_proposed_valid_ = false;
  void NoteTile16GraphicsBaseline();
  uint64_t Tile16GraphicsRevision() const;
  absl::Status RefreshTile16PreviewAfterGraphicsEdit();

  Tile16UsageSnapshot tile16_usage_snapshot_;
  std::unordered_map<int, std::string> protected_tile16_;
  absl::Status tile16_protection_status_;
  std::optional<zelda3::Tile16Catalog> tile16_catalog_;
  std::optional<core::TerrainCatalog> terrain_catalog_;
  std::string terrain_catalog_path_;
  std::optional<int> tile16_inventory_prefill_a_;
  bool tile16_inventory_focus_search_ = false;
  int tile16_bound_world_bank_ = -1;
  bool tile16_usage_maps_dirty_ = true;
  bool tile16_usage_asm_dirty_ = true;
  bool tile16_usage_scope_dirty_ = true;
  bool tile16_usage_duplicates_dirty_ = true;
  Tile16UsageFilter tile16_usage_filter_ = Tile16UsageFilter::kAll;
  int tile16_listed_id_ = -1;
  uint64_t tile16_listed_generation_ = 0;
  std::vector<std::pair<int, int>> tile16_listed_maps_;
  int last_dup_map_ = -1;
  bool last_dup_ready_ = false;
  uint64_t last_dup_gfx_revision_ = 0;
  uint64_t last_dup_tiles16_revision_ = 0;
  uint64_t last_dup_palette_hash_ = 0;
  uint64_t tile16_gfx_baseline_ = 0;
  bool tile16_gfx_baseline_set_ = false;
};
}  // namespace editor
}  // namespace yaze

#endif
