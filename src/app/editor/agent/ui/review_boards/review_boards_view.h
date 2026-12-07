#ifndef YAZE_APP_EDITOR_AGENT_UI_REVIEW_BOARDS_REVIEW_BOARDS_VIEW_H_
#define YAZE_APP_EDITOR_AGENT_UI_REVIEW_BOARDS_REVIEW_BOARDS_VIEW_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "absl/time/time.h"
#include "app/editor/agent/play_catalog.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/core/icons.h"
#include "imgui/imgui.h"

namespace yaze::project {
struct YazeProject;
}  // namespace yaze::project

namespace yaze::editor {

inline constexpr float kReviewBoardViewerMinZoom = 0.10f;    // 10% physical
inline constexpr float kReviewBoardViewerMaxZoom = 16.0f;    // 1600% physical
inline constexpr float kReviewBoardViewerWheelStep = 1.25f;  // x1.25 per notch

struct ReviewBoardViewerState {
  bool fit_mode = true;
  float zoom = 1.0f;  // Physical pixels per image pixel (1.0 = 100%).
  ImVec2 pan = ImVec2(0.0f, 0.0f);  // Logical offset from canvas top-left.
};

struct ReviewBoardViewerLayout {
  float physical_zoom = 1.0f;
  ImVec2 logical_scale = ImVec2(1.0f, 1.0f);
  ImVec2 drawn_logical_size = ImVec2(0.0f, 0.0f);
  int target_physical_width = 1;
  int target_physical_height = 1;
  ImVec2 pan = ImVec2(0.0f, 0.0f);
  bool use_nearest_sampling = true;
  int zoom_percent = 100;
};

struct ReviewBoardRgbaMip {
  int width = 0;
  int height = 0;
  std::shared_ptr<const std::vector<uint8_t>> rgba;
};

// Pure helpers for DPI-aware zoom/pan geometry and area-filtered RGBA
// downscaling (unit-tested directly in review_board_test.cc).
ImVec2 SanitizeReviewBoardFramebufferScale(ImVec2 fb_scale);
float ComputeReviewBoardFitZoom(ImVec2 image_size, ImVec2 avail_logical,
                                ImVec2 fb_scale);
ImVec2 ClampReviewBoardViewerPan(ImVec2 pan, ImVec2 drawn_logical_size,
                                 ImVec2 avail_logical);
ReviewBoardViewerLayout ResolveReviewBoardViewerLayout(
    const ReviewBoardViewerState& state, ImVec2 image_size,
    ImVec2 avail_logical, ImVec2 fb_scale);
ReviewBoardViewerState ZoomReviewBoardAroundScreenPos(
    const ReviewBoardViewerState& state, float target_physical_zoom,
    ImVec2 anchor_screen_pos, ImVec2 canvas_p0, ImVec2 image_size,
    ImVec2 avail_logical, ImVec2 fb_scale);
ReviewBoardViewerState StepReviewBoardWheelZoom(
    const ReviewBoardViewerState& state, float wheel_y,
    ImVec2 anchor_screen_pos, ImVec2 canvas_p0, ImVec2 image_size,
    ImVec2 avail_logical, ImVec2 fb_scale);
ReviewBoardViewerState ToggleReviewBoardViewerFitOrActual(
    const ReviewBoardViewerState& state, ImVec2 anchor_screen_pos,
    ImVec2 canvas_p0, ImVec2 image_size, ImVec2 avail_logical, ImVec2 fb_scale);
bool ShouldHandleReviewBoardCanvasWheel(bool canvas_hovered,
                                        bool want_text_input, float wheel_y);

std::vector<uint8_t> BoxDownscaleRgba(std::span<const uint8_t> src_rgba,
                                      int src_w, int src_h, int dst_w,
                                      int dst_h);
std::vector<ReviewBoardRgbaMip> BuildReviewBoardMipChain(
    int width, int height, std::shared_ptr<const std::vector<uint8_t>> rgba);
std::vector<uint8_t> DownscaleReviewBoardFromMips(
    const std::vector<ReviewBoardRgbaMip>& mips, int dst_w, int dst_h);

/// Design boards agents want reviewed: structured v2 questions, images, notes,
/// and pinned comments. yaze writes only feedback-<id>.json next to each board.
class ReviewBoardsView : public WindowContent {
 public:
  ReviewBoardsView() = default;
  ~ReviewBoardsView() override;

  std::string GetId() const override { return "agent.review_boards"; }
  std::string GetDisplayName() const override { return "Review Boards"; }
  std::string GetIcon() const override { return ICON_MD_RATE_REVIEW; }
  std::string GetEditorCategory() const override { return "Agent"; }
  WindowScope GetScope() const override { return WindowScope::kGlobal; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  int GetPriority() const override { return 15; }
  float GetPreferredWidth() const override { return 1080.0f; }
  float GetPreferredHeight() const override { return 720.0f; }
  void Draw(bool* p_open) override;
  void OnClose() override;

  enum class ViewTab { kShowcase = 0, kBoards = 1 };
  using ActionHandler =
      std::function<absl::Status(const AgentReviewActionChip&)>;

  // Command palette & automation entry points.
  void ForceRefresh();
  void SelectNextWaiting();
  void SelectBoardById(const std::string& id);
  void SetBoardsDirectory(const std::filesystem::path& dir);
  void SetProjectContext(const project::YazeProject* project);
  int CountWaitingBoards();
  void SetReviewsDirectory(const std::filesystem::path& dir,
                           const std::filesystem::path& project_root = {});
  void SetActionHandler(ActionHandler handler);
  void OpenShowcase(const std::string& card_id = "", bool force_rescan = true);
  void SetActiveTab(ViewTab tab) { active_tab_ = tab; }
  ViewTab active_tab() const { return active_tab_; }
  void SetShowcaseExpanded(const std::string& card_id, bool expanded);
  bool IsShowcaseExpanded(const std::string& card_id) const;
  size_t LoadedShowcaseTextureCount() const {
    return showcase_textures_.size();
  }
  const AgentReviewCardScan& showcase_scan() const { return showcase_scan_; }
  bool show_hover_details() const { return show_hover_details_; }
  void set_show_hover_details(bool enabled) { show_hover_details_ = enabled; }
  void SetDraftAnswer(const std::string& board_id,
                      const std::string& question_id, ReviewBoardAnswer answer);
  bool IsDraftStaleAfterRepublish(const std::string& board_id) const;
  void ReloadDraftFromBoard(const ReviewBoard& board);
  void KeepDraftEditsOnUpdatedBoard(const ReviewBoard& board);

  const std::string& selected_id() const { return selected_id_; }
  const std::string& selected_showcase_id() const {
    return selected_showcase_id_;
  }
  ReviewBoardFilter filter() const { return filter_; }
  ReviewBoardSort sort_mode() const { return sort_; }
  const ReviewBoardScan& scan() const { return scan_; }
  const std::vector<int>& visible_indices() const { return visible_; }
  bool HasUnsavedDraft(const ReviewBoard& board) const;
  const ReviewBoardAnswerMap* DraftAnswersFor(
      const std::string& board_id) const;

 private:
  struct BoardDraft {
    ReviewBoardAnswerMap answers;
    ReviewBoardAnswerMap baseline_answers;
    std::unordered_map<std::string, bool> single_other_selected;
    std::unordered_map<std::string, std::string> number_inputs;
    std::string decision = "looks_good";
    std::string baseline_decision = "looks_good";
    std::string draft_board_sha256;
    int category = 0;  // 0 general, 1 layout
    char comment[2048] = {};
    int play_kind = 0;  // 0 none, 1 checkpoint, 2 entrance, 3 area, 4 savestate
    char play_id[96] = {};
    bool initialized = false;
    bool stale_after_republish = false;
  };

  struct DownscaleCacheEntry {
    size_t media_index = 0;
    int phys_width = 0;
    int phys_height = 0;
    uint64_t last_used_tick = 0;
    std::unique_ptr<gfx::Bitmap> bitmap;
  };

  void Rescan(bool reset_watcher);
  void PollIncrementalRescan();
  void SyncCleanDraftsAfterScan();
  void RefreshVisible(const std::string& keep_id);
  bool MatchesBoard(const ReviewBoard& board, ReviewBoardFilter filter) const;
  ReviewBoard* Selected();
  const ReviewBoard* Selected() const;
  void Select(const std::string& id);
  BoardDraft& EnsureDraft(const ReviewBoard& board);

  void EnsureImagesLoaded(const ReviewBoard& board);
  void EnsureImageMipsBuilt(size_t media_index);
  gfx::TextureHandle GetTextureForPhysicalSize(size_t media_index,
                                               int target_phys_w,
                                               int target_phys_h,
                                               bool* out_nearest_sampling);
  void ReleaseImages();
  void OpenImageViewer(int media_index);
  void DrawImageViewerModal(const ReviewBoard& board);

  struct ShowcaseTexture {
    int width = 0;
    int height = 0;
    std::unique_ptr<gfx::Bitmap> bitmap;
  };
  struct ShowcaseCardTextures {
    std::string source_key;
    std::vector<ShowcaseTexture> textures;
    std::vector<std::string> errors;
  };

  void DrawToolbar();
  void DrawList();
  void DrawDetail(ReviewBoard& board);
  void DrawShowcase();
  void RescanShowcase(bool reset_watcher);
  void EnsureShowcaseTexturesLoaded(const AgentReviewCard& card);
  void ReleaseShowcaseTextures();
  void ReleaseShowcaseCardTextures(const std::string& card_id);
  void DismissShowcaseCard(const std::string& card_id);
  static void DrawTrustCueRow(const TrustCalibrationCue& cue);
  void RequestDismissShowcaseCard(const std::string& card_id,
                                  const std::string& title);
  void CancelPendingShowcaseDismiss();
  void DrawShowcaseDismissConfirm();
  void TriggerActionChip(const AgentReviewActionChip& chip);
  bool ShouldShowHoverTooltip() const;
  std::string CachedBoardAge(const ReviewBoard& board);
  std::string CachedCardAge(const AgentReviewCard& card);
  void DrawQuestions(const ReviewBoard& board, BoardDraft& draft);
  void DrawOptionThumbnail(const ReviewBoard& board, int media_index);
  void DrawMedia(const ReviewBoard& board);
  void DrawConversation(const ReviewBoard& board);
  void DrawReply(ReviewBoard& board);
  void SubmitFeedback(ReviewBoard& board, BoardDraft& draft);
  void EnsurePlayCatalog();
  void NotifyToast(const std::string& message, bool is_error);

  std::filesystem::path dir_;
  std::string dir_error_;
  bool project_bound_ = false;
  bool scanned_ = false;
  absl::Time last_rescan_at_ = absl::InfinitePast();
  ReviewBoardScan scan_;
  ReviewBoardWatcherState watcher_state_;

  // Live agent showcase cards (<project>/.workspace/reviews/*.json).
  ViewTab active_tab_ = ViewTab::kBoards;
  bool force_select_view_tab_ = false;
  bool showcase_tab_pinned_ = false;
  std::filesystem::path reviews_dir_;
  std::filesystem::path project_root_;
  std::string reviews_dir_error_;
  bool showcase_scanned_ = false;
  absl::Time last_showcase_rescan_at_ = absl::InfinitePast();
  AgentReviewCardScan showcase_scan_;
  AgentReviewCardWatcherState showcase_watcher_;
  std::string selected_showcase_id_;
  std::unordered_set<std::string> expanded_showcase_cards_;
  std::unordered_map<std::string, ShowcaseCardTextures> showcase_textures_;
  ActionHandler action_handler_;
  std::string showcase_status_;
  bool showcase_status_is_error_ = false;
  std::string pending_dismiss_card_id_;
  std::string pending_dismiss_card_title_;
  bool open_dismiss_confirm_popup_ = false;
  bool show_hover_details_ = false;
  bool hide_board_list_ = false;
  bool show_reply_ = false;

  // Cached per-scan metadata & relative ages (rebuilt only on scan/30s).
  std::array<int, 5> cached_filter_counts_{};
  std::vector<std::string> cached_groups_;
  std::vector<std::string> cached_authors_;
  absl::Time cached_age_at_ = absl::InfinitePast();
  std::unordered_map<std::string, std::string> cached_board_ages_;
  std::unordered_map<std::string, std::string> cached_card_ages_;

  ReviewBoardFilter filter_ = ReviewBoardFilter::kWaitingOnYou;
  bool force_select_filter_tab_ = false;
  ReviewBoardSort sort_ = ReviewBoardSort::kNewest;
  char search_query_[256] = {};
  std::string group_filter_;
  std::string author_filter_;
  std::vector<int> visible_;  // sorted indices into scan_.boards
  std::string selected_id_;

  std::unordered_map<std::string, BoardDraft> drafts_;

  // Textures and lazy mip chains for the selected board; rebuilt when id +
  // board sha change.
  std::string images_for_;
  std::vector<std::unique_ptr<gfx::Bitmap>> images_;
  std::vector<ReviewBoardImage> image_sources_;
  std::vector<std::vector<ReviewBoardRgbaMip>> image_mips_;
  std::vector<DownscaleCacheEntry> downscale_cache_;
  uint64_t downscale_cache_tick_ = 0;
  std::vector<std::string> image_errors_;
  bool fit_width_ = true;

  // Full-image modal viewer state.
  bool open_image_viewer_popup_ = false;
  bool image_viewer_open_ = false;
  int viewer_media_index_ = 0;
  ReviewBoardViewerState viewer_state_;
  ImVec2 viewer_last_canvas_avail_ = ImVec2(0.0f, 0.0f);
  ImVec2 viewer_last_modal_size_ = ImVec2(0.0f, 0.0f);
  bool viewer_dragging_ = false;
  ImGuiMouseButton viewer_drag_button_ = ImGuiMouseButton_Left;
  ImVec2 viewer_drag_start_pan_ = ImVec2(0.0f, 0.0f);

  std::string status_for_;
  std::string status_;
  bool status_is_error_ = false;

  bool play_catalog_tried_ = false;
  PlayCatalog play_catalog_;
  std::string play_catalog_status_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_AGENT_UI_REVIEW_BOARDS_REVIEW_BOARDS_VIEW_H_
