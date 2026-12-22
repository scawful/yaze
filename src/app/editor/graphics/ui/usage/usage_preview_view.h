#ifndef YAZE_APP_EDITOR_GRAPHICS_UI_USAGE_USAGE_PREVIEW_VIEW_H
#define YAZE_APP_EDITOR_GRAPHICS_UI_USAGE_USAGE_PREVIEW_VIEW_H

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/editor/graphics/assembled_paint.h"
#include "app/editor/graphics/custom_gfx_preview_cache.h"
#include "app/editor/graphics/focused_tile_edit.h"
#include "app/editor/graphics/graphics_editor_state.h"
#include "app/editor/graphics/graphics_scratch_asset.h"
#include "app/editor/graphics/usage_preview.h"
#include "app/gfx/core/bitmap.h"
#include "core/custom_gfx_manifest.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_inventory.h"

namespace yaze::editor {

class GraphicsScratchView;

// Matches a traced shared-use entry against a user filter query (room hex like
// "$04A"/"0x4a"/"4a", object hex, or reason keywords like "pixels"/"palette").
bool MatchesSharedUseFilter(int room_id, uint16_t object_id, bool shares_pixels,
                            bool shares_palette, std::string_view query);

/**
 * @brief Shows how the game uses the current graphics sheet while it is
 * edited: a room that loads it, a sprite animation drawn from it, and the
 * tile16s that use the selected 8x8 tile.
 *
 * Renders from the session's sheet store (unsaved pixel edits) through
 * usage_preview's renderers, or the source editor's live context.
 * Re-renders at most 10 times a second while pixels change, and once more
 * when the stroke ends.
 */
class UsagePreviewView {
 public:
  explicit UsagePreviewView(GraphicsEditorState* state) : state_(state) {}

  void SetRom(Rom* rom);
  void SetGameData(zelda3::GameData* game_data);
  void SetHackName(std::string hack_name) { hack_name_ = std::move(hack_name); }

  void SetLiveRoomProvider(usage_preview::LiveRoomProvider provider) {
    live_rooms_provider_ = std::move(provider);
    InvalidateTables();
  }
  void SetLiveOverworldProvider(usage_preview::LiveOverworldProvider provider) {
    live_overworld_provider_ = std::move(provider);
    InvalidateTables();
  }
  using ScratchAssetProvider =
      std::function<const GraphicsScratchAsset*(uint64_t)>;
  void SetScratchAssetProvider(ScratchAssetProvider provider) {
    scratch_asset_provider_ = std::move(provider);
  }
  struct ActiveCustomAssetInfo {
    core::CustomGfxManifest manifest;
    core::CustomGfxAsset asset;
    size_t page_index = 0;
  };
  using ActiveCustomAssetProvider =
      std::function<std::optional<ActiveCustomAssetInfo>()>;
  void SetActiveCustomAssetProvider(ActiveCustomAssetProvider provider) {
    active_custom_asset_provider_ = std::move(provider);
  }
  void SetCustomPreviewCache(CustomGfxPreviewCache* cache) {
    custom_preview_cache_ = cache;
  }
  // The document that Assembled painting writes to. Without it the Assembled
  // view stays read-only.
  void SetScratchView(GraphicsScratchView* view) { scratch_view_ = view; }
  // Ends an Assembled stroke once the button is up, including when the tab was
  // hidden before the release. Undo, Redo and Save call it first.
  void FinishReleasedPaint();
  void RequestAssembledTab() {
    request_assembled_tab_ = true;
    mode_ = Mode::kMetatile;
  }
  void SetVanillaSpritePreviewId(int sprite_id) {
    vanilla_sprite_id_ = std::clamp(sprite_id, 0, 255);
    zsm_.reset();
    zsm_loaded_path_.clear();
    sprite_preview_.SetVanillaSprite(static_cast<uint8_t>(vanilla_sprite_id_));
    dirty_ = true;
  }
  bool IsAssembledMode() const { return mode_ == Mode::kMetatile; }
  int assembled_cols() const { return assembled_cols_; }
  int assembled_rows() const { return assembled_rows_; }
  void ApplyAssembledPreset(int cols, int rows);
  void AutoPopulateFromTileAnchor(int anchor_tx, int anchor_ty);
  void MirrorAssembledX();
  void Reset() { InvalidateTables(); }
  void Draw();
  // Compact single-pane preview for EmbeddedTool hosts (no tab chrome).
  void DrawCompact();
  // Both the inline view and Source tab use the same cache and renderer.
  // `force_live` is the focused source-edit surface: it ignores the Live
  // checkbox and the mouse-down render throttle so the context re-renders in
  // the same frame as a pixel write, and omits the room-scan diagnostics.
  void DrawSourcePreview(bool show_controls = true, bool force_live = false);
  // Where the last DrawSourcePreview() drew its image (screen space, plus the
  // image's pixel size). Invalid when nothing was drawn this frame. Lets the
  // focused editor map hover/click on the displayed map back to image pixels.
  const focused_tile::ImageRect& source_surface() const {
    return source_surface_;
  }

  static constexpr double kMinRenderInterval = 0.1;  // 10 renders/s

 private:
  friend class UsagePreviewViewTestPeer;
  friend class AssembledPaintTestPeer;
  friend class AuthoringSaveWorkflowTestPeer;
  enum class Mode { kRoom, kSprite, kTile16, kMetatile };

  struct MetatileSlot {
    int tile = 0;
    bool h_flip = false;
    bool v_flip = false;
    int page = -1;
  };

  void SyncAssembledFromContext(
      const std::optional<ActiveCustomAssetInfo>& custom_asset);
  void ApplyPoseFrame(const core::CustomGfxPreviewPose& pose,
                      size_t frame_index);
  void StepPoseFrame(const core::CustomGfxPreviewPose& pose, int delta);
  void AdvancePosePlayback(const core::CustomGfxPreviewPose& pose,
                           float delta_ms);
  usage_preview::PreviewImage BuildAssembledPreviewImage(
      const GraphicsScratchAsset* scratch,
      const std::optional<ActiveCustomAssetInfo>& custom_asset,
      uint64_t* out_hash) const;

  assembled_paint::Figure ShownFigure(
      const std::optional<ActiveCustomAssetInfo>& custom_asset) const;
  // Open document behind a source page, or 0 when that page is not open.
  uint64_t PageDocument(
      uint64_t active_id,
      const std::optional<ActiveCustomAssetInfo>& custom_asset, int page) const;
  // The frame on screen when it is made of pieces, otherwise nullptr.
  const core::CustomGfxPreviewFrame* ShownPieceFrame(
      const std::optional<ActiveCustomAssetInfo>& custom_asset) const;
  // Colors for a piece on `page` with palette `key`, or nullptr when the
  // palette file cannot be read.
  const std::array<uint16_t, 16>* PiecePalette(
      const std::optional<ActiveCustomAssetInfo>& custom_asset, int page,
      const std::string& key) const;
  // Color index at a source pixel, or -1 when its page is not loaded.
  int SourceColorIndex(uint64_t active_id,
                       const std::optional<ActiveCustomAssetInfo>& custom_asset,
                       const assembled_paint::SourcePixel& pixel) const;
  std::optional<assembled_paint::SourcePixel> StrokePixelAt(
      uint64_t active_id,
      const std::optional<ActiveCustomAssetInfo>& custom_asset,
      const assembled_paint::Figure& figure, int x, int y);
  void DrawPieceColors(uint64_t active_id,
                       const std::optional<ActiveCustomAssetInfo>& custom_asset,
                       const assembled_paint::Figure& figure);
  void HandleAssembledPaint(
      uint64_t active_id,
      const std::optional<ActiveCustomAssetInfo>& custom_asset, ImVec2 origin,
      float zoom);
  bool BeginAssembledPaint(
      uint64_t active_id,
      const std::optional<ActiveCustomAssetInfo>& custom_asset,
      const assembled_paint::Figure& figure);
  void PaintAssembledLine(
      uint64_t active_id,
      const std::optional<ActiveCustomAssetInfo>& custom_asset,
      const assembled_paint::Figure& figure, int x, int y);
  void EndAssembledPaint();

  void EnsureTables();
  void RefreshRoomContexts();
  void DrawRoomContext(bool render_now);
  void DrawSpriteContext(bool render_now, float delta);
  void DrawTile16Context(bool render_now);
  void DrawMetatileAssembler();
  void DrawSharedUses();
  absl::Status ScanSharedUses(const usage_preview::LiveRoomContexts& rooms);
  uint64_t SharedUsesHash(const usage_preview::LiveRoomContexts& rooms) const;
  // Hash of the current, source-context, and modified session sheet pixels.
  uint64_t HashWatchedSheets(bool include_room_context) const;
  usage_preview::SheetPixels Snapshot() const;
  void ShowImage(gfx::Bitmap& bitmap, const usage_preview::PreviewImage& image);
  void DrawBitmapFit(gfx::Bitmap& bitmap, const std::vector<SDL_Rect>& rects,
                     float max_scale, bool fit_height = false,
                     focused_tile::ImageRect* out_rect = nullptr);
  int SelectedTileIndex() const;
  void InvalidateTables();

  GraphicsEditorState* state_ = nullptr;
  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  std::string hack_name_;

  Mode mode_ = Mode::kRoom;
  bool live_ = true;
  bool pin_target_ = false;
  int pinned_room_choice_ = 0;
  int pinned_spriteset_choice_ = 0;
  int pinned_area_choice_ = 0;
  bool dirty_ = true;
  uint64_t last_hash_ = 0;
  double last_render_time_ = -1.0;
  uint16_t last_sheet_ = 0xFFFF;
  std::string status_;

  // Group tables, built once per ROM.
  bool tables_ready_ = false;
  std::map<int, std::array<uint8_t, 16>> room_blocks_;
  std::map<int, zelda3::RoomGfxInfo> room_gfx_;
  std::optional<std::map<int, zelda3::OverworldAreaGfxInfo>> areas_;

  usage_preview::LiveRoomProvider live_rooms_provider_;
  usage_preview::LiveRoomContexts live_rooms_;
  usage_preview::LiveOverworldProvider live_overworld_provider_;
  std::map<int, std::array<uint8_t, 16>> fallback_room_blocks_;
  std::map<int, uint64_t> live_room_revisions_;
  uint64_t group_hash_ = 0;
  int current_live_room_ = -1;

  // Room context.
  usage_preview::RoomUsagePreview room_preview_;
  std::vector<int> rooms_for_sheet_;
  int room_choice_ = 0;
  bool objects_only_ = false;
  bool outline_objects_ = true;
  std::vector<SDL_Rect> object_rects_;

  // Sprite context.
  usage_preview::SpriteUsagePreview sprite_preview_;
  std::vector<int> spritesets_for_sheet_;
  int spriteset_choice_ = 0;
  int configured_spriteset_ = -1;
  int vanilla_sprite_id_ = 0xA7;  // Stalfos
  char zsm_path_[512] = {};
  std::string zsm_loaded_path_;
  std::optional<zsprite::ZSprite> zsm_;
  int zsm_animation_ = 0;
  bool playing_ = true;
  gfx::Bitmap sprite_bitmap_;

  // Tile16 context.
  usage_preview::Tile16UsagePreview tile16_preview_;
  std::vector<int> areas_for_sheet_;
  int area_choice_ = 0;
  uint64_t live_tile16_hash_ = 0;
  bool tile16_uses_live_source_ = false;
  int tile_index_ = 0;
  bool follow_selection_ = true;
  std::vector<int> tile16s_;
  std::vector<SDL_Rect> tile16_highlights_;
  gfx::Bitmap tile16_bitmap_;
  uint64_t source_context_revision_ = 0;
  uint64_t palette_revision_ = 0;
  uint64_t sprite_palette_revision_ = 0;
  gfx::Bitmap source_bitmap_;
  uint64_t rendered_source_revision_ = 0;
  uint64_t source_palette_revision_ = 0;
  uint64_t source_hash_ = 0;
  std::optional<uint64_t> source_model_revision_;
  double source_render_time_ = -1.0;
  bool source_dirty_ = true;
  focused_tile::ImageRect source_surface_;
  std::string source_status_;

  // Explicit loaded-room census. No background/full-ROM scan while drawing.
  bool shared_whole_pattern_ = true;
  bool shared_scan_ready_ = false;
  uint64_t shared_scan_hash_ = 0;
  std::string shared_scan_status_;
  char shared_use_filter_[64] = {};
  std::vector<GraphicsEditTarget> shared_targets_;
  std::vector<usage_preview::LoadedRoomSourceUses> shared_uses_;
  usage_preview::RoomUsagePreview shared_room_preview_;
  int shared_preview_room_ = -1;
  size_t shared_preview_object_ = 0;

  // Live multi-size assembled sprite/metatile preview (works for ROM sheets
  // and 2/3/4bpp scratch/custom manifest assets, with optional preview_poses).
  ScratchAssetProvider scratch_asset_provider_;
  ActiveCustomAssetProvider active_custom_asset_provider_;
  CustomGfxPreviewCache* custom_preview_cache_ = nullptr;
  static constexpr size_t kMaxAssembledSlots = 64;
  std::array<MetatileSlot, kMaxAssembledSlots> metatile_slots_ = [] {
    std::array<MetatileSlot, kMaxAssembledSlots> init{};
    init[0] = {0, false, false, -1};
    init[1] = {1, false, false, -1};
    init[2] = {16, false, false, -1};
    init[3] = {17, false, false, -1};
    return init;
  }();
  int assembled_cols_ = 2;
  int assembled_rows_ = 2;
  bool auto_follow_selection_ = true;
  bool request_assembled_tab_ = false;
  std::optional<uint64_t> last_active_scratch_id_;
  uint64_t last_assembled_source_key_ = 0;
  bool assembled_source_initialized_ = false;
  uint64_t last_assembled_selection_hash_ = 0;
  int active_pose_index_ = -1;
  size_t active_pose_frame_ = 0;
  bool pose_playing_ = true;
  double pose_elapsed_ms_ = 0.0;
  bool metatile_show_seams_ = true;
  float metatile_zoom_ = 6.0f;
  uint64_t metatile_hash_ = 0;
  gfx::Bitmap metatile_bitmap_;

  // Assembled painting. Pixels live only in the scratch document.
  GraphicsScratchView* scratch_view_ = nullptr;
  bool assembled_painting_ = false;
  bool assembled_wait_for_release_ = false;
  uint64_t assembled_paint_source_ = 0;
  int assembled_last_x_ = 0;
  int assembled_last_y_ = 0;
  std::string assembled_paint_error_;
  // Palette key of the piece last clicked or picked. The color strip shows it.
  std::string assembled_palette_;
  // Source pixel chosen for each assembled pixel of this stroke, so going over
  // a pixel twice does not reach the piece behind it.
  std::map<std::pair<int, int>, std::optional<assembled_paint::SourcePixel>>
      assembled_stroke_pixels_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_GRAPHICS_UI_USAGE_USAGE_PREVIEW_VIEW_H
