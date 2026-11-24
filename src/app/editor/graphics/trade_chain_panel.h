#ifndef YAZE_APP_EDITOR_GRAPHICS_TRADE_CHAIN_PANEL_H_
#define YAZE_APP_EDITOR_GRAPHICS_TRADE_CHAIN_PANEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/system/editor_panel.h"
#include "app/editor/system/session/background_command_task.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/core/icons.h"
#include "core/custom_gfx_manifest.h"
#include "core/project.h"
#include "core/trade_chain_manifest.h"

namespace yaze::editor {

// Generic manifest-driven Trade / Item Chain editor panel.
//
// Features:
// - Horizontal visual step strip (Step 1 -> Step 2 -> ... -> Reward) with
//   2BPP icon thumbnails (via CustomGfxPreviewCache when available), step
//   selection, add/remove, and Move Up / Move Down reordering.
// - Step inspector for editing labels (with 14-character menu banner preview),
//   2BPP icon asset/tiles/palette + "Edit Icon in Pixel Editor", giver sprite
//   ID/subtype/asset + "Preview Sprite" (focusing UsagePreviewView Assembled
//   tab), location (Overworld/Room + hex ID + jump hook), dialogue ID, and
//   reward item ID.
// - Atomic CAS manifest saves integrated with the custom-sheet Save & Sync
//   reliability flow.
class TradeChainPanel : public WindowContent {
 public:
  using ProjectGetter = std::function<const project::YazeProject*()>;
  using OpenIconCallback = std::function<absl::Status(
      const std::string& asset_id, const std::string& icon_source,
      size_t page_index)>;
  using PreviewSpriteCallback = std::function<absl::Status(
      int sprite_id, int subtype, const std::string& asset_id)>;
  using LocationJumpCallback = std::function<absl::Status(
      core::TradeLocationKind kind, int location_id)>;
  using SyncAssetCallback =
      std::function<absl::Status(const std::string& asset_id)>;
  using HasPendingSyncAssetCallback =
      std::function<bool(const std::string& asset_id)>;
  using SyncSnapshotGetter =
      std::function<std::optional<BackgroundCommandTask::Snapshot>()>;
  using SyncErrorGetter = std::function<std::string()>;
  using SyncCancelCallback = std::function<void()>;

  TradeChainPanel() = default;
  ~TradeChainPanel() override;

  // WindowContent identity & policy
  std::string GetId() const override { return "graphics.trade_chains"; }
  std::string GetDisplayName() const override { return "Trade Chains"; }
  std::string GetIcon() const override { return ICON_MD_SWAP_HORIZ; }
  std::string GetEditorCategory() const override { return "Graphics"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 42; }
  bool IsVisibleByDefault() const override { return false; }
  float GetPreferredWidth() const override { return 720.0f; }

  void Draw(bool* p_open) override;

  // Dependency & callback wiring
  void SetProjectGetter(ProjectGetter getter);
  void SetCustomPreviewCache(CustomGfxPreviewCache* cache) {
    external_preview_cache_ = cache;
  }
  void SetCustomGfxManifest(std::optional<core::CustomGfxManifest> manifest);
  void SetOpenIconCallback(OpenIconCallback callback) {
    open_icon_cb_ = std::move(callback);
  }
  void SetPreviewSpriteCallback(PreviewSpriteCallback callback) {
    preview_sprite_cb_ = std::move(callback);
  }
  void SetLocationJumpCallback(LocationJumpCallback callback) {
    location_jump_cb_ = std::move(callback);
  }
  void SetSyncCallbacks(SyncAssetCallback sync_cb,
                        HasPendingSyncAssetCallback has_pending_cb,
                        SyncSnapshotGetter snapshot_cb,
                        SyncErrorGetter error_cb,
                        SyncCancelCallback cancel_cb) {
    sync_asset_cb_ = std::move(sync_cb);
    has_pending_sync_asset_cb_ = std::move(has_pending_cb);
    sync_snapshot_getter_ = std::move(snapshot_cb);
    sync_error_getter_ = std::move(error_cb);
    sync_cancel_cb_ = std::move(cancel_cb);
  }

  // Manifest load/save lifecycle
  absl::Status LoadFromFile(const std::filesystem::path& manifest_path,
                            const std::filesystem::path& code_root = {});
  void SetManifest(core::TradeChainManifest manifest,
                   const std::filesystem::path& manifest_path = {},
                   const std::filesystem::path& code_root = {});
  absl::Status ReloadManifest();
  absl::Status CreateNewManifest(const std::filesystem::path& manifest_path,
                                 const std::filesystem::path& code_root = {});
  absl::Status SaveManifest();
  absl::Status SaveAndSync();
  void InvalidateRawIconPreviews() { raw_2bpp_cache_.clear(); }
  void NotifyCustomSheetSynced(const std::string& asset_id, size_t page_index);

  // Programmatic editing & action helpers (shared by UI buttons and tests)
  bool AddChain(const std::string& id = "", const std::string& title = "");
  bool SelectChain(size_t index);
  bool SelectStep(size_t index);
  bool AddStep();
  bool RemoveSelectedStep();
  bool MoveSelectedStep(int delta);
  absl::Status EditSelectedIconInPixelEditor();
  absl::Status PreviewSelectedSprite();
  absl::Status JumpToSelectedLocation();

  // State inspection
  bool HasManifest() const { return manifest_.has_value(); }
  bool HasPendingChanges() const { return dirty_; }
  bool dirty() const { return dirty_; }
  const std::optional<core::TradeChainManifest>& manifest() const {
    return manifest_;
  }
  core::TradeChainManifest* mutable_manifest() {
    return manifest_.has_value() ? &(*manifest_) : nullptr;
  }
  const core::TradeChainDefinition* SelectedChain() const;
  core::TradeChainDefinition* SelectedChain();
  const core::TradeChainStep* SelectedStep() const;
  core::TradeChainStep* SelectedStep();
  void MarkDirty() {
    dirty_ = true;
    ++inspector_sync_generation_;
  }
  size_t selected_chain_index() const { return selected_chain_index_; }
  size_t selected_step_index() const { return selected_step_index_; }
  const std::filesystem::path& manifest_path() const { return manifest_path_; }
  const std::filesystem::path& code_root() const { return code_root_; }
  const std::string& status_message() const { return status_message_; }
  bool status_is_error() const { return status_is_error_; }

 private:
  struct Raw2BppPreview {
    std::vector<uint8_t> pixels;
    int width = 0;
    int height = 0;
    bool loaded = false;
    bool failed = false;
  };

  void EnsureProjectContextLoaded();
  void RefreshCustomManifestFromProject();
  CustomGfxPreviewCache& PreviewCache();
  const Raw2BppPreview* GetOrLoadRaw2BppPreview(const std::string& icon_source);
  void DrawStepThumbnail(ImDrawList* draw, const core::TradeChainStep& step,
                         ImVec2 min, ImVec2 max);
  void DrawHeaderToolbar();
  void DrawChainMetadataRow(core::TradeChainDefinition& chain);
  void DrawChainStrip(core::TradeChainDefinition& chain);
  void DrawStepInspector(core::TradeChainDefinition& chain,
                         core::TradeChainStep& step);
  void SyncInspectorBuffers(bool force = false);
  void ClampSelection();
  void SetStatus(std::string message, bool is_error);
  std::string MakeUniqueChainId() const;

  ProjectGetter project_getter_;
  CustomGfxPreviewCache* external_preview_cache_ = nullptr;
  std::unique_ptr<CustomGfxPreviewCache> owned_preview_cache_;
  std::optional<core::CustomGfxManifest> custom_manifest_;
  bool explicit_custom_manifest_ = false;
  std::string loaded_project_key_;

  OpenIconCallback open_icon_cb_;
  PreviewSpriteCallback preview_sprite_cb_;
  LocationJumpCallback location_jump_cb_;
  SyncAssetCallback sync_asset_cb_;
  HasPendingSyncAssetCallback has_pending_sync_asset_cb_;
  SyncSnapshotGetter sync_snapshot_getter_;
  SyncErrorGetter sync_error_getter_;
  SyncCancelCallback sync_cancel_cb_;

  std::optional<core::TradeChainManifest> manifest_;
  std::filesystem::path manifest_path_;
  std::filesystem::path code_root_;
  std::optional<std::string> loaded_bytes_;
  std::map<std::string, Raw2BppPreview> raw_2bpp_cache_;

  bool dirty_ = false;
  size_t selected_chain_index_ = 0;
  size_t selected_step_index_ = 0;
  std::string status_message_;
  bool status_is_error_ = false;

  // Buffered text fields so hex/list inputs don't reset mid-keystroke.
  size_t buffered_chain_index_ = static_cast<size_t>(-1);
  size_t buffered_step_index_ = static_cast<size_t>(-1);
  uint64_t inspector_sync_generation_ = 1;
  uint64_t buffered_generation_ = 0;
  std::string save_address_buf_;
  std::string icon_tiles_buf_;
  std::string giver_sprite_buf_;
  std::string giver_subtype_buf_;
  std::string location_id_buf_;
  std::string dialogue_id_buf_;
  std::string reward_item_buf_;
  std::string field_parse_error_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_TRADE_CHAIN_PANEL_H_
