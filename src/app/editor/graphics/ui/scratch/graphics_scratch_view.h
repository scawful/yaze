#ifndef YAZE_APP_EDITOR_GRAPHICS_UI_SCRATCH_GRAPHICS_SCRATCH_VIEW_H_
#define YAZE_APP_EDITOR_GRAPHICS_UI_SCRATCH_GRAPHICS_SCRATCH_VIEW_H_

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_preview_image.h"
#include "app/editor/graphics/graphics_scratch_asset.h"
#include "app/editor/graphics/graphics_scratch_storage.h"
#include "app/editor/graphics/scratch_color_id_command.h"
#include "app/editor/registry/undo_manager.h"
#include "app/editor/system/editor_panel.h"
#include "app/editor/system/session/background_command_task.h"
#include "app/gui/canvas/canvas.h"
#include "app/gui/core/icons.h"
#include "core/actor_proposal.h"
#include "core/custom_gfx_manifest.h"

namespace yaze::editor {

using ScratchPreviewCallback =
    std::function<absl::StatusOr<usage_preview::PreviewImage>(
        const GraphicsScratchAsset&)>;

class GraphicsScratchView : public WindowContent {
  friend struct GraphicsScratchBinTestPeer;
  friend struct ScratchSpritePreviewTestPeer;

 public:
  static constexpr float kDefaultScratchListWidth = 220.0f;
  static constexpr float kMinScratchListWidth = 140.0f;
  static constexpr float kMaxScratchListWidth = 480.0f;

  enum class ScratchViewerZoomMode {
    kFit = 0,
    k1x,
    k2x,
    k4x,
    k6x,
    k8x,
    kCustom,
  };

  enum class ScratchPreviewPaletteSource {
    kAsset = 0,
    kSourceContext,
    kRomGroup,
    kGrayscale,
  };

  struct ScratchPreviewPaletteChoice {
    ScratchPreviewPaletteSource source = ScratchPreviewPaletteSource::kAsset;
    std::string group;
    int palette_index = 0;
    int row = 0;
    int half_offset = 0;

    bool operator==(const ScratchPreviewPaletteChoice&) const = default;
  };

  GraphicsScratchView(GraphicsEditorState* state, UndoManager* history,
                      std::string library_path = "");
  ~GraphicsScratchView() override;
  std::string GetId() const override { return "graphics.scratch"; }
  std::string GetDisplayName() const override { return "Graphics Scratch"; }
  std::string GetIcon() const override { return ICON_MD_BRUSH; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }
  int GetPriority() const override { return 28; }
  float GetPreferredWidth() const override { return 650; }
  void Draw(bool* p_open) override;
  bool HasPendingChanges() const {
    return dirty_ || stroke_.has_value() || pending_sync_.has_value() ||
           !failed_sync_asset_ids_.empty() || HasAnyUnsyncedCustomChanges();
  }
  bool HasActiveStroke() const { return stroke_.has_value(); }
  uint64_t selected_id() const { return selected_id_; }
  uint64_t revision() const { return revision_; }
  uint64_t source_revision() const { return source_revision_; }
  float scratch_list_width() const { return scratch_list_width_; }
  void set_scratch_list_width(float width);
  ScratchViewerZoomMode viewer_zoom_mode() const { return viewer_zoom_mode_; }
  void set_viewer_zoom_mode(ScratchViewerZoomMode mode);
  bool IsAssetSyncing(uint64_t asset_id) const {
    return pending_sync_.has_value() &&
           pending_sync_->scratch_asset_id == asset_id;
  }
  bool IsAssetDirty(uint64_t asset_id) const {
    return dirty_asset_ids_.count(asset_id) > 0 ||
           (stroke_.has_value() && stroke_asset_id_ == asset_id) ||
           IsAssetSyncing(asset_id) ||
           failed_sync_asset_ids_.count(asset_id) > 0 ||
           HasUnsyncedCustomChanges(asset_id);
  }
  absl::Status Flush();
  absl::StatusOr<uint64_t> CreateCharacterDraft(GraphicsScratchAsset asset);
  absl::StatusOr<uint64_t> CreateDetachedDraft(GraphicsScratchAsset asset,
                                               std::string source);
  // One history entry and one library write for the entire drawing.
  absl::StatusOr<uint64_t> CreateDetachedDrafts(
      std::vector<GraphicsScratchAsset> pages, const std::string& source);
  absl::Status ReplaceCharacterDraft(uint64_t id, std::vector<uint8_t> pixels);
  absl::Status SaveProjectPages(
      const std::function<absl::Status()>& save_project = {});
  bool HasIndependentPendingChanges() const;
  absl::Status ApplyCharacterPixels(
      uint64_t id, const std::vector<core::ActorPixel>& pixels);
  void FinishGesture();
  // Runtime-only link between a scratch asset and a custom graphics manifest
  // entry (not persisted into the strict v1 scratch library JSON schema).
  struct CustomSheetBinding {
    std::string asset_id;
    std::string asset_label;
    std::string page_label;
    std::string page_hex;
    size_t page_index = 0;
    size_t page_count = 1;
    std::string palette_label;
    std::string bin_path;
    uint64_t page_offset = 0;
    uint16_t allowed_index_mask = 0xFFFF;
    uint64_t editable_tiles = UINT64_MAX;
    std::optional<uint16_t> oosg_global_sheet;
    std::string sync_command;
    std::string sync_working_dir;
  };

  // These commands are shared by the toolbar and future source navigation.
  absl::Status CaptureSheet();
  absl::Status CreateBlankAsset(const std::string& name, int bpp,
                                const std::array<uint16_t, 16>& palette,
                                const std::string& source = "New blank");
  absl::Status DuplicateSelected();
  absl::Status RenameSelected(const std::string& new_name);
  absl::Status ReplaceCustomPage(uint64_t id, const std::string& path);
  absl::Status PickReplacementPage(uint64_t id);
  void DrawReservedTiles(uint64_t id, ImDrawList* draw, ImVec2 origin,
                         float zoom) const;
  absl::Status ImportBin(const std::string& path, int bpp, size_t offset,
                         const gfx::SnesPalette& palette = {});
  absl::Status OpenProjectSourcePage(const std::string& path, int bpp,
                                     size_t offset,
                                     const gfx::SnesPalette& palette = {});
  bool IsProjectSourcePage(uint64_t id) const {
    return project_source_pages_.contains(id);
  }
  // Imports (or selects) a custom manifest page, loads its companion BGR555
  // palette, applies index guardrails, and binds its repo sync command.
  absl::Status OpenCustomSheetPage(const core::CustomGfxManifest& manifest,
                                   const core::CustomGfxAsset& asset,
                                   size_t page_index);
  // Opens or updates an in-memory 4bpp scratch buffer representing a project
  // preview tile (for example, Overworld HasGraphicsPreview overrides) so
  // PixelEditorPanel can inspect and edit all 16 colors live.
  //
  // A preview draft belongs to one numeric source identity (never a display
  // name, palette or quadrant): the owning parent area, the ROM reload
  // generation and the character id. Two sources that share a character id
  // therefore get separate drafts. Drafts are session-only: they are kept out
  // of the saved scratch library. History checks the original source before
  // changing a draft, even when a different preview is active.
  struct PreviewIdentity {
    int parent_id = -1;
    uint64_t rom_generation = 0;
    uint16_t character_id = 0;
    bool operator==(const PreviewIdentity& o) const {
      return parent_id == o.parent_id && rom_generation == o.rom_generation &&
             character_id == o.character_id;
    }
  };
  enum class PreviewOpenState {
    kSeeded,     // First open of this tile for this source.
    kRefreshed,  // Clean draft (or draft equal to the source) re-synced.
    kDraftKept,  // Draft is ahead of an unchanged source; caller may re-send.
    kConflict    // Draft and source both changed; draft kept, source not sent.
  };
  absl::StatusOr<uint64_t> OpenPreviewTargetAsset(
      const PreviewIdentity& identity, const std::string& name,
      uint16_t tile_index, const std::array<uint8_t, 64>& tile_pixels,
      const gfx::SnesPalette& palette, PreviewOpenState* open_state = nullptr);
  bool IsPreviewBridgeAsset(uint64_t id) const {
    return preview_bridge_assets_.contains(id);
  }
  using PreviewWriter =
      std::function<absl::Status(const GraphicsScratchAsset&)>;
  void BindPreviewWriter(uint64_t id, PreviewWriter writer) {
    if (auto it = preview_bindings_.find(id); it != preview_bindings_.end())
      it->second.write = std::move(writer);
  }
  std::optional<PreviewIdentity> PreviewIdentityFor(uint64_t id) const {
    const auto it = preview_bindings_.find(id);
    if (it == preview_bindings_.end())
      return std::nullopt;
    return it->second.identity;
  }
  // Records that the source now holds exactly `pixels` for `tile`, so the
  // draft is no longer ahead of it. Called by the owner after a successful
  // commit to the live source; nothing is retained for later.
  void NoteSourcePreviewTile(uint64_t id, uint16_t tile,
                             const std::array<uint8_t, 64>& pixels) {
    const auto it = preview_bindings_.find(id);
    if (it != preview_bindings_.end()) {
      it->second.seeded[static_cast<uint16_t>(tile % 64)] = pixels;
    }
  }
  void SetAssetMutatedCallback(std::function<void(uint64_t)> callback) {
    on_asset_mutated_ = std::move(callback);
  }
  // Stages the bound page into its `.bin` container with rollback protection
  // and runs the asset's sync command asynchronously via BackgroundCommandTask.
  // Published baselines, dirty state, and preview cache callbacks advance only
  // after the sync command exits cleanly (exit 0).
  absl::Status SaveAndSyncSelected();
  absl::Status SaveAndSyncAsset(uint64_t asset_id);
  absl::Status PollSync();
  BackgroundCommandTask::Snapshot GetSyncSnapshot() const {
    return sync_task_.GetSnapshot();
  }
  const std::string& sync_asset_label() const { return sync_asset_label_; }
  const std::string& last_sync_error() const { return sync_error_; }
  const std::string& last_error() const { return error_; }
  void CancelSync() { sync_task_.Cancel(); }
  absl::Status WaitForSync();
  // The open document for a custom manifest page, or null when that page has
  // not been opened in this session.
  const GraphicsScratchAsset* FindCustomSheetPage(const std::string& asset_id,
                                                  size_t page_index) const {
    for (auto it = library_.assets.rbegin(); it != library_.assets.rend();
         ++it) {
      const auto* binding = BindingFor(it->id);
      if (binding && binding->asset_id == asset_id &&
          binding->page_index == page_index)
        return &*it;
    }
    return nullptr;
  }
  const CustomSheetBinding* SelectedBinding() const {
    const auto* asset = Selected();
    return asset ? BindingFor(asset->id) : nullptr;
  }
  const CustomSheetBinding* BindingFor(uint64_t asset_id) const {
    const auto it = custom_bindings_.find(asset_id);
    return it == custom_bindings_.end() ? nullptr : &it->second;
  }
  GraphicsScratchAsset* AssetById(uint64_t asset_id) {
    for (auto& asset : library_.assets) {
      if (asset.id == asset_id)
        return &asset;
    }
    return nullptr;
  }
  const GraphicsScratchAsset* AssetById(uint64_t asset_id) const {
    for (const auto& asset : library_.assets) {
      if (asset.id == asset_id)
        return &asset;
    }
    return nullptr;
  }
  bool SelectAsset(uint64_t asset_id) {
    if (!AssetById(asset_id))
      return false;
    selected_id_ = asset_id;
    SyncRenameBuffer();
    return true;
  }
  bool CanEditPixel(uint64_t asset_id, int x, int y) const {
    const auto* asset = AssetById(asset_id);
    if (!asset || !asset->ContainsPixel(x, y))
      return false;
    const auto* binding = BindingFor(asset_id);
    return !binding ||
           (binding->editable_tiles & (uint64_t{1} << ((y / 8) * 16 + x / 8)));
  }
  bool IsColorAllowedForAsset(uint64_t asset_id, int index) const {
    const auto* asset = AssetById(asset_id);
    if (!asset || index < 0 || index >= (1 << asset->bpp))
      return false;
    const auto* binding = BindingFor(asset->id);
    return !binding ||
           core::IsCustomGfxIndexAllowed(binding->allowed_index_mask, index);
  }
  bool IsColorAllowedForSelected(int index) const {
    return IsColorAllowedForAsset(selected_id_, index);
  }
  // Mode-safety shortcut gate: shortcuts only fire when focused and no text
  // field or modal/context popup holds input.
  static bool CanHandleScratchShortcuts(bool focused, bool want_text_input,
                                        bool any_popup) {
    return focused && !want_text_input && !any_popup;
  }
  // Cancels an in-progress paint/external stroke, restoring pre-stroke pixels
  // and dirty state without pushing an Undo entry.
  bool CancelActiveStroke() {
    if (!stroke_)
      return false;
    const uint64_t canceled_id = stroke_asset_id_;
    const bool was_dirty = stroke_had_dirty_asset_;
    const auto extra_assets = std::move(stroke_extra_assets_);
    stroke_extra_assets_.clear();
    library_ = std::move(*stroke_);
    stroke_.reset();
    stroke_asset_id_ = 0;
    external_stroke_active_ = false;
    stroke_had_dirty_asset_ = false;
    if (canceled_id != 0 && !was_dirty) {
      dirty_asset_ids_.erase(canceled_id);
    }
    for (const auto& [id, extra_was_dirty] : extra_assets) {
      if (!extra_was_dirty)
        dirty_asset_ids_.erase(id);
    }
    ++revision_;
    if (canceled_id != 0 && on_asset_mutated_) {
      on_asset_mutated_(canceled_id);
    }
    for (const auto& [id, extra_was_dirty] : extra_assets) {
      if (on_asset_mutated_)
        on_asset_mutated_(id);
    }
    viewer_status_ = "Stroke canceled; pixels restored.";
    viewer_status_is_error_ = false;
    return true;
  }
  bool HasPendingRemoveConfirm() const {
    return confirm_remove_asset_id_ != 0 &&
           confirm_remove_asset_id_ == selected_id_;
  }
  void RequestRemoveConfirm(uint64_t asset_id) {
    confirm_remove_asset_id_ = asset_id;
  }
  void CancelRemoveConfirm() { confirm_remove_asset_id_ = 0; }
  absl::Status CopyTileFrom(uint64_t source_id, int source_tile,
                            int target_tile);
  absl::Status PaintSelectedPixel(int x, int y, int color_index);
  // External stroke bridge for unified PixelEditorPanel editing of 2/3/4bpp
  // scratch and custom manifest assets (single undo step per gesture).
  absl::Status BeginExternalStroke(uint64_t asset_id);
  void NotifyAssetPixelsMutated(uint64_t asset_id);
  // Writes one pixel inside the open external stroke, with the same editable
  // tile and allowed-index checks as sheet painting. The asset may be another
  // page than the one the stroke began on; the whole stroke stays one Undo.
  absl::Status WriteExternalStrokePixel(uint64_t asset_id, int x, int y,
                                        int color_index);
  void EndExternalStroke();
  absl::Status ApplyToSheet();
  absl::Status ApplyAssetToSheet(uint64_t asset_id);
  absl::Status ExportBin(const std::string& path);
  absl::Status ExportAssetBin(uint64_t asset_id, const std::string& path);
  absl::Status ExportPng(const std::string& path);
  absl::Status ExportAssetPng(
      uint64_t asset_id, const std::string& path,
      std::optional<std::array<uint16_t, 16>> palette_override = std::nullopt);
  std::array<uint16_t, 16> EffectivePaletteForAsset(
      const GraphicsScratchAsset& asset) const;
  void SetPreviewPaletteChoice(uint64_t asset_id,
                               ScratchPreviewPaletteChoice choice);
  const ScratchPreviewPaletteChoice* PreviewPaletteChoice(
      uint64_t asset_id) const;
  absl::Status ApplyPreviewPaletteToAsset(uint64_t asset_id);
  // One Undo step covers every affected asset; a no-op adds no history.
  absl::Status SwapColorIds(const std::vector<ScratchColorIdTarget>& targets,
                            const ColorIdPermutation& permutation);
  const GraphicsScratchLibrary& library() const { return library_; }
  // Binds a captured source pose to the currently imported asset, never another
  // library selection. The callback must own its captured input values.
  void SetAssociatedPreview(std::string label, ScratchPreviewCallback callback);
  void SetOpenInPixelEditorCallback(std::function<void(uint64_t)> callback) {
    open_in_pixel_editor_ = std::move(callback);
  }
  using SpecPublishCallback = std::function<absl::Status(const std::string&)>;
  using SpecPublishGuard =
      std::function<absl::StatusOr<SpecPublishCallback>(uint16_t)>;
  void SetSourceSpecUpdateGuard(SpecPublishGuard guard) {
    spec_publish_guard_ = std::move(guard);
  }
  void SetCustomSheetSavedCallback(
      std::function<void(const std::string&, size_t)> callback) {
    on_custom_sheet_saved_ = std::move(callback);
  }
  void SetApplyValidator(std::function<absl::Status(uint16_t)> validator) {
    apply_validator_ = std::move(validator);
  }
  void SetExportValidator(
      std::function<absl::Status(const std::string&)> validator) {
    export_validator_ = std::move(validator);
  }

 private:
  std::set<uint64_t> character_pages_;
  std::set<uint64_t> project_source_pages_;
  uint64_t source_revision_ = 0;
  struct CachedAssetBitmap {
    uint64_t hash = 0;
    gfx::Bitmap bitmap;
  };
  struct PendingSyncState {
    uint64_t scratch_asset_id = 0;
    std::string asset_id;
    size_t page_index = 0;
    std::string asset_label;
    std::vector<uint8_t> synced_pixels;
    int bpp = 0;
    std::string source_path;
    size_t source_offset = 0;
    graphics_scratch_storage::StagedBinPublication staged_bin;
    SpecPublishCallback finish_spec_update;
  };
  class LibraryEdit;
  void Load();
  absl::Status Record(GraphicsScratchLibrary before,
                      uint64_t modified_asset_id = 0,
                      std::vector<uint64_t> also_modified = {});
  absl::Status PrepareCommand();
  void RefreshPublishedBaselines();
  bool HasUnsyncedCustomChanges(uint64_t asset_id) const;
  bool HasAnyUnsyncedCustomChanges() const;
  absl::Status FinalizeSucceededSync();
  absl::Status FinalizeFailedSync(const absl::Status& failure,
                                  const BackgroundCommandTask::Snapshot& snap);
  void SetStatus(absl::Status status);
  void SyncRenameBuffer() {
    const auto* asset = Selected();
    if (!asset) {
      rename_asset_id_ = 0;
      rename_buffer_.clear();
      confirm_remove_asset_id_ = 0;
      return;
    }
    if (rename_asset_id_ != asset->id) {
      rename_asset_id_ = asset->id;
      rename_buffer_ = asset->name;
      confirm_remove_asset_id_ = 0;
    }
  }
  void RefreshAssetFilter(bool query_changed);
  void DrawAssetLibrary(bool compact_stacked, float width);
  void DrawSelectedAsset();
  void DrawPrimaryActions(GraphicsScratchAsset& asset);
  void DrawViewerToolbar(GraphicsScratchAsset& asset);
  void DrawPalettePreviewSelector(GraphicsScratchAsset& asset);
  void DrawToolsAndActions(GraphicsScratchAsset& asset);
  void DrawMetadataAndStorage(const GraphicsScratchAsset& asset);
  void DrawPixels(GraphicsScratchAsset& asset);
  void DrawCustomSheetControls(const GraphicsScratchAsset& asset);
  void DrawColorIdSwap(const GraphicsScratchAsset& selected);
  void DrawAssociatedPreview();
  void DrawAssetThumb(const GraphicsScratchAsset& asset, ImVec2 origin,
                      float width, float height);
  gfx::Bitmap* EnsureAssetBitmap(const GraphicsScratchAsset& asset);
  void RetireUnusedAssetBitmaps();
  void AcceptSheetDrops();
  GraphicsScratchAsset* Selected() { return AssetById(selected_id_); }
  const GraphicsScratchAsset* Selected() const {
    return AssetById(selected_id_);
  }
  void EnsureSelectedColorAllowed(const GraphicsScratchAsset& asset) {
    const int max_colors = 1 << asset.bpp;
    color_ = std::clamp(color_, 0, max_colors - 1);
    if (IsColorAllowedForSelected(color_))
      return;
    for (int i = 1; i < max_colors; ++i) {
      if (IsColorAllowedForSelected(i)) {
        color_ = i;
        return;
      }
    }
    if (IsColorAllowedForSelected(0))
      color_ = 0;
  }
  GraphicsEditorState* state_;
  UndoManager* history_;
  GraphicsScratchLibrary library_;
  std::optional<GraphicsScratchLibrary> stroke_;
  uint64_t stroke_asset_id_ = 0;
  bool external_stroke_active_ = false;
  bool stroke_had_dirty_asset_ = false;
  // Other pages written by the same external stroke -> dirty before it.
  std::map<uint64_t, bool> stroke_extra_assets_;
  bool suppress_paint_until_release_ = false;
  uint64_t selected_id_ = 0;
  uint64_t rename_asset_id_ = 0;
  uint64_t confirm_remove_asset_id_ = 0;
  uint64_t revision_ = 1;
  std::set<uint64_t> dirty_asset_ids_;
  std::string path_;
  std::string loaded_bytes_;
  bool existed_ = false;
  bool load_ok_ = false;
  bool dirty_ = false;
  std::string error_;
  std::string asset_filter_;
  std::vector<size_t> filtered_asset_indices_;
  uint64_t filter_revision_ = 0;
  std::string asset_name_ = "Untitled sheet";
  std::string rename_buffer_;
  std::string bin_path_;
  int bpp_ = 4;
  int bin_offset_ = 0;
  int color_ = 1;
  int swap_from_id_ = 1;
  int swap_to_id_ = 2;
  bool swap_all_at_depth_ = false;
  float scratch_list_width_ = kDefaultScratchListWidth;
  ScratchViewerZoomMode viewer_zoom_mode_ = ScratchViewerZoomMode::kFit;
  float zoom_ = 4.0f;
  float expected_zoom_ = 4.0f;
  bool show_grid_8x8_ = true;
  bool show_grid_16x16_ = true;
  std::map<uint64_t, ScratchPreviewPaletteChoice> preview_palette_overrides_;
  std::string viewer_status_;
  bool viewer_status_is_error_ = false;
  std::map<uint64_t, CustomSheetBinding> custom_bindings_;
  std::map<uint64_t, CachedAssetBitmap> asset_bitmaps_;
  BackgroundCommandTask sync_task_;
  std::optional<PendingSyncState> pending_sync_;
  std::set<uint64_t> failed_sync_asset_ids_;
  std::string sync_asset_label_;
  std::string sync_error_;
  std::function<void(uint64_t)> open_in_pixel_editor_;
  std::function<void(const std::string&, size_t)> on_custom_sheet_saved_;
  SpecPublishGuard spec_publish_guard_;
  std::function<void(uint64_t)> on_asset_mutated_;
  std::set<uint64_t> preview_bridge_assets_;
  // Per-draft source identity and the last tile pixels known to match the
  // source. The writer rejects a stale session before calling its source.
  struct PreviewBinding {
    PreviewIdentity identity;
    PreviewWriter write;
    std::map<uint16_t, std::array<uint8_t, 64>> seeded;
  };
  std::map<uint64_t, PreviewBinding> preview_bindings_;
  std::function<absl::Status(uint16_t)> apply_validator_;
  std::function<absl::Status(const std::string&)> export_validator_;
  ScratchPreviewCallback preview_callback_;
  std::string preview_label_;
  std::string preview_error_;
  uint64_t preview_asset_id_ = 0;
  std::optional<uint64_t> preview_hash_;
  gfx::Bitmap preview_bitmap_;
  gui::Canvas preview_canvas_{"ScratchSourcePreview", ImVec2(256, 256),
                              gui::CanvasGridSize::k8x8};
  // Export is an external write, not an Undoable pixel edit. Keep successful
  // CAS baselines current when an older pixel/history snapshot is restored.
  std::map<std::tuple<std::string, uint64_t, int>, std::vector<uint8_t>>
      published_chunks_;
};

// The editor owns scratch state and history targets across Initialize calls.
// Workspace replacement only replaces this callback, never the document.
class GraphicsScratchWindow : public WindowContent {
 public:
  explicit GraphicsScratchWindow(std::function<void()> draw)
      : draw_(std::move(draw)) {}
  std::string GetId() const override { return "graphics.scratch"; }
  std::string GetDisplayName() const override { return "Graphics Scratch"; }
  std::string GetIcon() const override { return ICON_MD_BRUSH; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }
  int GetPriority() const override { return 28; }
  float GetPreferredWidth() const override { return 650; }
  void Draw(bool*) override { draw_(); }

 private:
  std::function<void()> draw_;
};

}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_GRAPHICS_UI_SCRATCH_GRAPHICS_SCRATCH_VIEW_H_
