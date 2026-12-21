#ifndef YAZE_APP_EDITOR_GRAPHICS_EDITOR_H
#define YAZE_APP_EDITOR_GRAPHICS_EDITOR_H

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <map>
#include <string_view>
#include "absl/status/status.h"
#include "app/editor/editor.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/graphics/gfx_group_editor.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_save_plan.h"
#include "app/editor/graphics/graphics_sheet_sync.h"
#include "app/editor/graphics/link_sprite_panel.h"
#include "app/editor/graphics/palette_controls_panel.h"
#include "app/editor/graphics/paletteset_editor_panel.h"
#include "app/editor/graphics/pixel_editor_panel.h"
#include "app/editor/graphics/polyhedral_editor_panel.h"
#include "app/editor/graphics/sheet_browser_panel.h"
#include "app/editor/graphics/trade_chain_panel.h"
#include "app/editor/graphics/ui/image_import/image_import_view.h"
#include "app/editor/graphics/ui/scratch/graphics_scratch_view.h"
#include "app/editor/graphics/ui/usage/usage_preview_view.h"
#include "app/editor/registry/event_bus.h"
#include "app/editor/shell/editor_frame.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/icons.h"
#include "app/gui/imgui_memory_editor.h"
#include "core/custom_gfx_manifest.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"

namespace yaze::zelda3 {
class OverworldMap;
class Room;
}  // namespace yaze::zelda3

namespace yaze {
namespace editor {

class GraphicsEditorSaveStoplossTestPeer;
class ProjectOpenResilienceTestPeer;

// Request published over EventBus to switch to GraphicsEditor (or open Pixel
// Editor directly) on `sheet_id` while preserving map/room palette and live
// preview context.
struct OpenGraphicsSheetRequestEvent : public Event {
  int sheet_id = 0;
  std::optional<GraphicsPaletteSelection> palette;
  std::optional<GraphicsEditContext> source_context;
  std::optional<zelda3::GfxSheetWindowWorld> oosg_world;
  bool switch_to_graphics = true;
  bool open_pixel_editor = true;
  bool open_sheet_browser = false;
};

struct OpenPalettesetRequestEvent : public Event {
  bool overworld = true;
  uint8_t palette_set_id = 0;
  bool switch_to_graphics = false;
};

std::optional<GraphicsPaletteSelection> MakeOverworldSlotPaletteSelection(
    const zelda3::OverworldMap& map, int slot,
    std::optional<int> palette_row_override = std::nullopt);

std::optional<GraphicsPaletteSelection> MakeDungeonSlotPaletteSelection(
    const zelda3::Room& room, int slot, const zelda3::GameData* owner,
    std::optional<int> palette_row_override = std::nullopt);

struct GraphicsWorkbenchViewCallbacks {
  std::function<void(float)> draw_sheets;
  std::function<void(float)> draw_scratch;
  std::function<void(float)> draw_palette;
  std::function<void(float)> draw_import;
  std::function<void(float)> draw_usage;
};

// Builds the 5-view EditorFrame layout specs for the unified Graphics Workbench:
// Left stack (`sheets`, `scratch`) and Right stack (`palette`, `import`,
// `usage`). Callbacks are optional so layout & persistence tests can run
// without instantiating the full GraphicsEditor panel suite.
std::vector<EditorViewSpec> BuildGraphicsWorkbenchSpecs(
    GraphicsWorkbenchViewCallbacks callbacks = {});

/**
 * @brief Unified EditorFrame-hosted workspace window for Graphics editing.
 */
class GraphicsWorkbenchPanel final : public WindowContent {
 public:
  using DrawCallback = std::function<void()>;

  explicit GraphicsWorkbenchPanel(DrawCallback draw_callback)
      : draw_callback_(std::move(draw_callback)) {}

  std::string GetId() const override { return "graphics.workbench"; }
  std::string GetDisplayName() const override { return "Graphics Workbench"; }
  std::string GetIcon() const override { return ICON_MD_WORKSPACES; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  std::string GetWorkflowGroup() const override { return "Core"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 5; }
  float GetPreferredWidth() const override { return 1200.0f; }
  bool PreferAutoHideTabBar() const override { return true; }

  void Draw(bool* p_open) override {
    (void)p_open;
    if (draw_callback_) {
      draw_callback_();
    }
  }

 private:
  DrawCallback draw_callback_;
};

// Super Donkey prototype graphics offsets (from leaked dev materials)
const std::string kSuperDonkeyTiles[] = {
    "97C05", "98219", "9871E", "98C00", "99084", "995AF", "99DE0", "9A27E",
    "9A741", "9AC31", "9B07E", "9B55C", "9B963", "9BB99", "9C009", "9C4B4",
    "9C92B", "9CDD6", "9D2C2", "9E037", "9E527", "9EA56", "9EF65", "9FCD1",
    "A0193", "A059E", "A0B17", "A0FB6", "A14A5", "A1988", "A1E66", "A232B",
    "A27F0", "A2B6E", "A302C", "A3453", "A38CA", "A42BB", "A470C", "A4BA9",
    "A5089", "A5385", "A5742", "A5BCC", "A6017", "A6361", "A66F8"};

const std::string kSuperDonkeySprites[] = {
    "A8E5D", "A9435", "A9934", "A9D83", "AA2F1", "AA6D4", "AABE4", "AB127",
    "AB65A", "ABBDD", "AC38D", "AC797", "ACCC8", "AD0AE", "AD245", "AD554",
    "ADAAC", "ADECC", "AE453", "AE9D2", "AEF40", "AF3C9", "AF92E", "AFE9D",
    "B03D2", "B09AC", "B0F0C", "B1430", "B1859", "B1E01", "B229A", "B2854",
    "B2D27", "B31D7", "B3B58", "B40B5", "B45A5", "B4D64", "B5031", "B555F",
    "B5F30", "B6858", "B70DD", "B7526", "B79EC", "B7C83", "B80F7", "B85CC",
    "B8A3F", "B8F97", "B94F2", "B9A20", "B9E9A", "BA3A2", "BA8F6", "BACDC",
    "BB1F9", "BB781", "BBCCA", "BC26D", "BC7D4", "BCBB0", "BD082", "BD5FC",
    "BE115", "BE5C2", "BEB63", "BF0CB", "BF607", "BFA55", "BFD71", "C017D",
    "C0567", "C0981", "C0BA7", "C116D", "C166A", "C1FE0", "C24CE", "C2B19"};

/**
 * @class GraphicsEditor
 * @brief Allows the user to edit graphics sheets from the game or view
 * prototype graphics.
 *
 * The GraphicsEditor class is responsible for providing functionality to edit
 * graphics sheets from the game or view prototype graphics of Link to the Past
 * from the CGX, SCR, and OBJ formats. It provides various methods to update
 * different components of the graphics editor, such as the graphics edit tab,
 * link graphics view, and prototype graphics viewer. It also includes import
 * functions for different file formats, as well as other utility functions for
 * drawing toolsets, palette controls, clipboard imports, experimental features,
 * and memory editor.
 */
class GraphicsEditor : public Editor {
 public:
  explicit GraphicsEditor(Rom* rom = nullptr) : rom_(rom) {
    type_ = EditorType::kGraphics;
    EnsureWorkbenchFrameStateLoaded();
  }

  void SetDependencies(const EditorDependencies& deps) override {
    if (dependencies_.user_settings != deps.user_settings) {
      workbench_frame_state_loaded_ = false;
    }
    Editor::SetDependencies(deps);
    if (gfx_group_panel_) {
      gfx_group_panel_->SetWorkspaceState(deps.gfx_group_workspace);
    }
    EnsureWorkbenchFrameStateLoaded();
  }

  void SetMainGraphicsUsageCallback(
      GfxGroupEditor::MainUsageCallback callback) {
    main_graphics_usage_ = std::move(callback);
    if (gfx_group_panel_)
      gfx_group_panel_->SetMainUsageCallback(main_graphics_usage_);
  }
  void SetRoomsetGraphicsUsageCallback(
      GfxGroupEditor::RoomsetUsageCallback callback) {
    roomset_graphics_usage_ = std::move(callback);
    if (gfx_group_panel_)
      gfx_group_panel_->SetRoomsetUsageCallback(roomset_graphics_usage_);
  }
  void SetSpriteUsageCallback(GfxGroupEditor::SpriteUsageCallback callback) {
    sprite_usage_ = std::move(callback);
    if (gfx_group_panel_)
      gfx_group_panel_->SetSpriteUsageCallback(sprite_usage_);
  }
  void SetRoomUsageProvider(usage_preview::LiveRoomProvider provider) {
    room_usage_provider_ = std::move(provider);
    if (usage_preview_view_)
      usage_preview_view_->SetLiveRoomProvider(room_usage_provider_);
  }
  void SetOverworldUsageProvider(
      usage_preview::LiveOverworldProvider provider) {
    overworld_usage_provider_ = std::move(provider);
    if (usage_preview_view_)
      usage_preview_view_->SetLiveOverworldProvider(overworld_usage_provider_);
  }
  void PrepareForSessionTeardown() override {
    if (gfx_group_panel_)
      gfx_group_panel_->DetachRuntimeContext();
    SetRoomUsageProvider({});
    SetOverworldUsageProvider({});
    main_graphics_usage_ = {};
    roomset_graphics_usage_ = {};
    sprite_usage_ = {};
  }
  void Initialize() override;
  absl::Status Load() override;
  absl::Status Save() override;
  // ROM serializer only; the caller owns scratch-asset publication separately.
  absl::Status SaveRomData();
  // Detached assets save independently of ROM sheet serialization settings.
  absl::Status SaveScratchAssets(
      const std::function<absl::Status()>& save_project = {});
  absl::Status ApplyCharacterSheet(uint16_t sheet,
                                   const std::vector<core::ActorPixel>& edits);
  void ShowCharacterDraft(uint64_t id);
  GraphicsScratchView* character_artwork() { return scratch_view_.get(); }
  GraphicsScratchView* scratch_view() { return scratch_view_.get(); }
  const GraphicsScratchView* scratch_view() const {
    return scratch_view_.get();
  }
  PixelEditorPanel* pixel_editor() { return pixel_editor_panel_.get(); }
  const PixelEditorPanel* pixel_editor() const {
    return pixel_editor_panel_.get();
  }
  float PixelEditorZoom() const;
  void SetPixelEditorZoom(float zoom);
  bool IsPixelEditorAtFitZoom() const;
  float ScratchListWidth() const;
  void SetScratchListWidth(float width);
  uint64_t sheet_edit_revision() const { return sheet_edit_revision_; }
  std::optional<uint16_t> last_modified_sheet() const {
    return last_modified_sheet_;
  }
  bool HasActivePixelStroke() const;
  bool IsLivePreviewEnabled() const;
  uint64_t source_artwork_revision() const {
    return scratch_view_ ? scratch_view_->source_revision() : 0;
  }
  bool HasIndependentPendingScratchChanges() const {
    return (scratch_view_ && scratch_view_->HasIndependentPendingChanges()) ||
           (trade_chain_panel_ && trade_chain_panel_->HasPendingChanges());
  }
  bool HasPendingScratchChanges() const {
    return (scratch_view_ && scratch_view_->HasPendingChanges()) ||
           (trade_chain_panel_ && trade_chain_panel_->HasPendingChanges());
  }
  absl::Status OpenCustomSheetPage(const core::CustomGfxManifest& manifest,
                                   const core::CustomGfxAsset& asset,
                                   size_t page_index);
  // Focuses `asset_id` in SheetBrowserPanel's Custom Sheets gallery and,
  // when `open_pixel_editor` or `page_index` is set, opens that page in Pixel
  // Editor.
  absl::Status OpenCustomAssetById(
      const std::string& asset_id,
      std::optional<size_t> page_index = std::nullopt,
      bool open_pixel_editor = true);
  const SheetBrowserPanel* sheet_browser_panel() const {
    return sheet_browser_panel_.get();
  }
  absl::Status OpenTradeIconInPixelEditor(const std::string& asset_id,
                                          const std::string& icon_source,
                                          size_t page_index);
  absl::Status OpenProjectSourceInPixelEditor(
      const std::filesystem::path& path, int bpp, size_t page,
      const gfx::SnesPalette& palette = {});
  absl::Status PreviewTradeSprite(int sprite_id, int subtype,
                                  const std::string& asset_id);
  bool HasPendingSourceChanges() const;
  bool HasPendingRomGraphicsChanges() const;
  absl::Status PrepareProjectSave();
  absl::StatusOr<core::GfxSheetSource::Plan> PrepareSourceProjectSave();
  absl::StatusOr<GraphicsScratchView::SpecPublishCallback>
  PrepareKitSourceUpdate(uint16_t sheet);
  void ProjectSourceSaveCommitted(core::GfxSheetSource::Plan plan,
                                  std::string descriptor);
  // With a graphics source bound, edits to vanilla sheets (IDs below the
  // source global range) that the source does not own are written into the
  // ROM in place when they fit, or relocated into manifest-registered free
  // space when they grow.
  absl::Status SaveRomOwnedSheetsInPlace();
  // True when `sheet_id` saves directly into the ROM under a bound graphics
  // source; those sheets are shared with every area that loads them.
  bool IsSharedRomSheet(uint16_t sheet_id) const;
  // True when a modified sheet is not owned by the bound graphics source.
  bool HasPendingSharedRomSheets() const;
  absl::Status Update() override;
  // Cut, Copy and Paste use the system clipboard as PNG (pixel editor).
  /**
   * @brief Graphics save preflight: every dirty sheet written to a scratch
   * copy of the ROM (placement, addresses, sizes, verification), and the
   * reason for any sheet the save would refuse. Does not touch the ROM.
   */
  absl::StatusOr<std::vector<GraphicsSavePlanEntry>> PlanGraphicsSave();

  absl::Status Cut() override;
  absl::Status Copy() override;
  absl::Status Paste() override;
  absl::Status Undo() override;
  absl::Status Redo() override;
  absl::Status Find() override;
  bool CanFind() const override { return true; }
  void ContributeStatus(StatusBar* status_bar) override;
  bool HasEditorMenu() const override { return true; }
  void DrawEditorMenu() override;
  void DrawFocusedSheetCanvas(uint16_t sheet_id,
                              const std::function<void()>& open_full_graphics);
  EditorContextSnapshot BuildContextSnapshot() const override;

  bool HasPendingGraphicsChanges() const {
    return state_.HasUnsavedChanges() || state_.selection.is_floating ||
           (pixel_editor_panel_ && pixel_editor_panel_->HasActiveStroke()) ||
           (scratch_view_ && scratch_view_->HasPendingChanges()) ||
           (trade_chain_panel_ && trade_chain_panel_->HasPendingChanges()) ||
           (link_sprite_panel_ && link_sprite_panel_->HasUnsavedChanges()) ||
           (polyhedral_panel_ && polyhedral_panel_->dirty());
  }

  // Coordinated ROM save: Save() clears the modified-sheet set, so a failed
  // save elsewhere must put it back (the ROM bytes are restored separately).
  absl::Status BeginSaveTransaction() override;
  void RollbackSaveTransaction() override;
  void CommitSaveTransaction() override;

  // Live-reload lifecycle: invalidate cached ROM-backed state (even when the
  // Rom* address stays identical across an in-place reload) and rebuild it.
  void InvalidateRomBackedState();
  absl::Status RefreshRomBackedState();
  uint64_t rom_reload_generation() const { return rom_reload_generation_; }

  // Set the ROM pointer (propagates to panels that cache `Rom*`.)
  void set_rom(Rom* rom) {
    rom_ = rom;
    InvalidateRomBackedState();
  }

  // Set the game data pointer
  void SetGameData(zelda3::GameData* game_data) override {
    Editor::SetGameData(game_data);
    game_data_ = game_data;
    AttachSheetStore(state_, game_data);
    if (sheet_browser_panel_) {
      sheet_browser_panel_->SetDataSources(
          rom_, game_data,
          [this]() -> const project::YazeProject* { return project(); });
    }
    if (gfx_group_panel_) {
      gfx_group_panel_->SetGameData(game_data);
    }
    if (paletteset_panel_) {
      paletteset_panel_->SetGameData(game_data);
    }
    if (usage_preview_view_) {
      usage_preview_view_->SetGameData(game_data);
    }
  }

  // Editor shortcuts
  void NextSheet();
  void OpenPalettesetEditor(bool overworld, uint8_t palette_set_id);
  void SetOnPalettesetChanged(std::function<void()> callback) {
    on_paletteset_changed_ = std::move(callback);
    if (paletteset_panel_) {
      paletteset_panel_->SetOnPaletteChanged(on_paletteset_changed_);
    }
  }
  // Keyboard shortcut targets (shortcut_configurator.cc).
  void SetPixelTool(PixelTool tool);
  void ZoomIn();
  void ZoomOut();
  void ResetZoom();
  void ToggleGrid();
  void PrevSheet();
  void SelectSheet(uint16_t sheet_id);
  // Prefer this OOSG window world when opening sheets from an overworld map.
  void SetOosgEditWorld(zelda3::GfxSheetWindowWorld world);
  zelda3::GfxSheetWindowWorld oosg_edit_world() const;
  // Selects `sheet_id`, optionally applies a map/room preview palette and
  // context-preserving source preview (live preview + return-to-source), and
  // focuses Pixel Editor.
  absl::Status OpenSheet(
      int sheet_id, std::optional<GraphicsPaletteSelection> pal = std::nullopt,
      std::optional<GraphicsEditContext> source_context = std::nullopt,
      bool open_pixel_editor = true);
  // Opens `sheet_id` while preserving its existing preview palette and any
  // active source_context that already targets `sheet_id`.
  absl::Status OpenSheetPreservingContext(int sheet_id,
                                          bool open_pixel_editor = true);
  absl::Status SelectLinkForm(int index);
  const LinkSpritePanel* link_sprite_panel() const {
    return link_sprite_panel_.get();
  }
  void FinishPixelGesture();
  // Opens only Pixel Editor and Usage Preview, retaining the source editor's
  // resolved colors and live preview for this ROM session.
  absl::Status OpenWorldContext(GraphicsEditContext context,
                                zelda3::GfxSheetWindowWorld world);
  absl::Status OpenInContext(GraphicsEditContext context);
  absl::Status ImportScratchBin(const std::string& path, int bpp, size_t offset,
                                const gfx::SnesPalette& palette = {});
  void SetScratchPreview(std::string label, ScratchPreviewCallback callback);
  // Callable command only; the existing controls own its future UI entry point.
  absl::Status ReorderSourcePalette(const std::vector<size_t>& targets,
                                    const std::array<uint8_t, 8>& permutation);
  void HighlightTile(uint16_t sheet_id, uint16_t tile_index,
                     const std::string& label = "", double duration_secs = 3.0);

  // EmbeddedTool hosts (Tile16 / dungeon object) share this session's state.
  void DrawEmbeddedPixelSurface();
  void DrawEmbeddedPaletteRail();
  void DrawEmbeddedPreview();
  void CaptureSelectionToScratch();
  void ToggleWorkbenchPanel(const char* window_id);
  bool IsWorkbenchPanelOpen(const char* window_id) const;
  void OpenNewGraphicModal();
  void DrawWorkbench();
  const EditorFrameState& workbench_frame_state() const {
    return workbench_frame_state_;
  }
  EditorFrameState& mutable_workbench_frame_state_for_testing() {
    EnsureWorkbenchFrameStateLoaded();
    return workbench_frame_state_;
  }

  // Get the ROM pointer
  Rom* rom() const { return rom_; }
  GraphicsEditorState& mutable_state() { return state_; }
  const GraphicsEditorState& state() const { return state_; }
  bool show_hover_details() const { return show_hover_details_; }
  void SetShowHoverDetails(bool show);

 private:
  struct PreparedGraphicsSave {
    zelda3::GfxSheetWritePolicy policy;
    zelda3::GfxSheetPointerTables tables;
    std::vector<uint16_t> sheet_ids;           // sheets to write
    std::map<uint16_t, std::string> refusals;  // sheet -> reason
  };
  // Checks shared by Save and PlanGraphicsSave.
  absl::StatusOr<PreparedGraphicsSave> PrepareGraphicsSave();
  absl::StatusOr<zelda3::GfxSheetWriteResult> WriteEditedSheet(
      Rom& target, uint16_t sheet_id, const PreparedGraphicsSave& prepared);
  absl::Status VerifyEditedWorlds(const Rom& target, uint16_t sheet_id);
  absl::StatusOr<std::pair<core::CustomGfxManifest, core::CustomGfxAsset>>
  ResolveCustomAssetById(const std::string& asset_id) const;
  // Read-back check run on every written sheet. Tests replace it to force a
  // mismatch and exercise the abort path.
  std::function<absl::Status(const Rom&, uint16_t, const std::vector<uint8_t>&,
                             const zelda3::GfxSheetPointerTables&)>
      verify_written_sheet_ = VerifyWrittenSheetPixels;

  friend class EditorManagerLayoutTestPeer;
  friend class GraphicsEditorSaveStoplossTestPeer;
  friend class ProjectOpenResilienceTestPeer;
  class ProjectOpenResilienceTestPeer;
  friend class AuthoringSaveWorkflowTestPeer;
  friend class DungeonPaletteSourceTestPeer;
  friend class GraphicsEditorUnitTestPeer;

  void EnsureScratchView();
  void SyncPreviewTargetToScratch(size_t target_index);
  void HandleScratchAssetMutated(uint64_t asset_id);
  void ReportPartialSaveWarning(std::string warning);
  void EnsureWorkbenchFrameStateLoaded();
  void PersistWorkbenchFrameState();
  void RevealWorkbenchView(std::string_view view_id);
  bool IsWorkbenchWindowOpen() const;

  EditorFrameState workbench_frame_state_{};
  bool workbench_frame_state_loaded_ = false;

  // Applies `edit` to the active project (the copy that is saved) and to this
  // session's project snapshot, then marks the project dirty. Fails when no
  // project file backs this ROM session.
  absl::Status EditProject(
      const std::function<void(project::YazeProject&)>& edit);

  // --- Panel-Based Architecture ---
  GraphicsEditorState state_;
  std::optional<std::set<uint16_t>> save_transaction_modified_sheets_;
  std::optional<std::map<uint16_t, std::set<zelda3::GfxSheetWindowWorld>>>
      save_transaction_modified_worlds_;
  std::optional<std::set<uint16_t>> save_transaction_unclaimed_sheets_;
  bool save_transaction_link_dirty_ = false;
  bool save_transaction_polyhedral_dirty_ = false;
  std::string save_transaction_asm_owned_warning_;
  std::string save_transaction_refusal_warning_;
  std::string last_save_refusal_warning_;
  uint64_t rom_reload_generation_ = 0;
  std::unique_ptr<CustomGfxPreviewCache> custom_preview_cache_;
  std::unique_ptr<SheetBrowserPanel> sheet_browser_panel_;
  std::unique_ptr<PixelEditorPanel> pixel_editor_panel_;
  std::unique_ptr<PaletteControlsPanel> palette_controls_panel_;
  std::unique_ptr<LinkSpritePanel> link_sprite_panel_;
  std::unique_ptr<GfxGroupEditor> gfx_group_panel_;
  GfxGroupEditor::MainUsageCallback main_graphics_usage_;
  GfxGroupEditor::RoomsetUsageCallback roomset_graphics_usage_;
  GfxGroupEditor::SpriteUsageCallback sprite_usage_;
  std::unique_ptr<PalettesetEditorPanel> paletteset_panel_;
  std::unique_ptr<PolyhedralEditorPanel> polyhedral_panel_;
  std::unique_ptr<ImageImportView> image_import_view_;
  usage_preview::LiveRoomProvider room_usage_provider_;
  usage_preview::LiveOverworldProvider overworld_usage_provider_;
  std::unique_ptr<UsagePreviewView> usage_preview_view_;
  std::unique_ptr<GraphicsScratchView> scratch_view_;
  std::unique_ptr<TradeChainPanel> trade_chain_panel_;
  std::function<void()> on_paletteset_changed_;

  // --- Prototype Viewer (Super Donkey / Dev Format Imports) ---
  void DrawPrototypeViewer();
  absl::Status DrawCgxImport();
  absl::Status DrawScrImport();
  absl::Status DrawFileImport();
  absl::Status DrawObjImport();
  absl::Status DrawTilemapImport();
  absl::Status DrawPaletteControls();
  absl::Status DrawClipboardImport();
  absl::Status DrawExperimentalFeatures();
  absl::Status DrawMemoryEditor();
  absl::Status DecompressImportData(int size);
  absl::Status DecompressSuperDonkey();

  // Prototype viewer state
  int current_palette_ = 0;
  uint64_t current_offset_ = 0;
  uint64_t current_palette_index_ = 0;
  int current_bpp_ = 0;
  int scr_mod_value_ = 0;
  uint64_t num_sheets_to_load_ = 1;
  uint64_t bin_size_ = 0;
  uint64_t clipboard_offset_ = 0;
  uint64_t clipboard_size_ = 0;
  bool refresh_graphics_ = false;
  bool open_memory_editor_ = false;
  bool gfx_loaded_ = false;
  bool is_open_ = false;
  bool show_hover_details_ = false;
  bool super_donkey_ = false;
  bool col_file_ = false;
  bool cgx_loaded_ = false;
  bool scr_loaded_ = false;
  bool obj_loaded_ = false;
  bool tilemap_loaded_ = false;

  std::string file_path_;
  std::string col_file_path_;
  std::string col_file_name_;
  std::string cgx_file_path_;
  std::string cgx_file_name_;
  std::string scr_file_path_;
  std::string scr_file_name_;
  std::string obj_file_path_;
  std::string tilemap_file_path_;
  std::string tilemap_file_name_;

  Rom temp_rom_;
  Rom tilemap_rom_;
  std::vector<uint8_t> import_data_;
  std::vector<uint8_t> decoded_cgx_;
  std::vector<uint8_t> cgx_data_;
  std::vector<uint8_t> extra_cgx_data_;
  std::vector<SDL_Color> decoded_col_;
  std::vector<uint8_t> scr_data_;
  std::vector<uint8_t> decoded_scr_data_;
  gfx::Bitmap cgx_bitmap_;
  gfx::Bitmap scr_bitmap_;
  gfx::Bitmap bin_bitmap_;
  std::array<gfx::Bitmap, zelda3::kNumGfxSheets> gfx_sheets_;
  gfx::PaletteGroup col_file_palette_group_;
  gfx::SnesPalette z3_rom_palette_;
  gfx::SnesPalette col_file_palette_;
  gui::Canvas import_canvas_;
  gui::Canvas scr_canvas_;
  gui::Canvas super_donkey_canvas_;
  std::map<uint16_t, std::unique_ptr<gui::Canvas>> focused_sheet_canvases_;
  bool focused_sheet_grid_ = true;
  gui::MemoryEditorWidget memory_editor_widget_;

  // Last prototype import error (shown inside the Prototype Research panel).
  std::string prototype_import_feedback_;
  std::optional<core::CustomGfxManifest> last_custom_manifest_;

  // Status tracking
  absl::Status status_;
  std::optional<float> pending_scratch_list_width_;
  uint64_t sheet_edit_revision_ = 0;
  std::optional<uint16_t> last_modified_sheet_;

  // Core references
  Rom* rom_;
  zelda3::GameData* game_data_ = nullptr;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_GRAPHICS_EDITOR_H
