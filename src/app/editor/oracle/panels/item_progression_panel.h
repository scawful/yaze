#ifndef YAZE_APP_EDITOR_ORACLE_PANELS_ITEM_PROGRESSION_PANEL_H
#define YAZE_APP_EDITOR_ORACLE_PANELS_ITEM_PROGRESSION_PANEL_H

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/editor/oracle/planning_board_data.h"
#include "app/editor/oracle/planning_rom_change_tracker.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/core/icons.h"
#include "core/hack_manifest.h"
#include "core/project_plan.h"
#include "imgui/imgui.h"

namespace yaze {
class Rom;
namespace zelda3 {
struct GameData;
}  // namespace zelda3
}  // namespace yaze

namespace yaze::editor {

/**
 * @class ItemProgressionPanel
 * @brief Native Yaze progression explorer rendering Phase Beats, Swimlanes,
 *        Upgrade Ladders, Story Graph, Sortable Table, Quests, Trading Chain,
 *        and Bombers' Notebook Day/Night schedules from planning_board JSON.
 */
class ItemProgressionPanel : public WindowContent {
 public:
  enum class ViewTab {
    kPhaseBeats = 0,
    kLanes,
    kLadders,
    kStoryGraph,
    kTable,
    kQuestsAndTrading,
    kUses,
    kFocus,
    kUpdates,
  };

  enum class UpdateStatusFilter {
    kAll = 0,
    kNeedsYou,
    kBlocked,
    kWorking,
    kDone,
    kNote,
  };

  enum class QuestSubTab {
    kQuests = 0,
    kTradingChain,
    kSchedulesAndDayNight,
  };

  enum class KindFilter {
    kAll = 0,
    kRequired,
    kSong,
    kOptionalMini,
    kOptional,
    kRing,
    kMagic,
    kBottle,
    kMaple,
    kOpenOnly,
    kLandedOnly,
  };

  enum class SelectionKind {
    kNone = 0,
    kItem,
    kBeat,
    kQuest,
    kTradingStep,
    kOpenCall,
  };

  ItemProgressionPanel() = default;
  ~ItemProgressionPanel() override;

  std::string GetId() const override { return "oracle.item_progression"; }
  std::string GetDisplayName() const override { return "Item Progression"; }
  std::string GetIcon() const override { return ICON_MD_TIMELINE; }
  std::string GetEditorCategory() const override { return "Agent"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  WindowLifecycle GetWindowLifecycle() const override {
    return WindowLifecycle::CrossEditor;
  }
  std::string GetWorkflowGroup() const override { return "Planning"; }
  std::string GetWorkflowDescription() const override {
    return "Explore Oracle item progression, upgrade ladders, quests, and "
           "schedules";
  }
  float GetPreferredWidth() const override { return 980.0f; }

  void Draw(bool* p_open) override;
  void OnClose() override;

  struct ItemUsageSummary {
    const TrackerEntry* entry = nullptr;
    const TrackerBeat* pickup_beat = nullptr;
    std::vector<const TrackerBeat*> dependent_beats;
    std::vector<const TrackerEntry*> upgrade_peers;
    std::vector<const WorldQuest*> quests;
    std::vector<const OpenCall*> open_calls;
    std::vector<std::string> plan_needs;
    std::vector<NavigationTarget> targets;
  };

  struct BoardTypography {
    float title_px = 14.0f;
    float body_px = 13.0f;
    float caption_px = 11.0f;
  };

  // Pure responsive font helper for canvas boards: preserves readable
  // typography across 0.9x-1.5x UI scale and canvas zoom levels.
  static BoardTypography ComputeBoardTypography(float base_font_size,
                                                float zoom);

  // Helpers exposed for unit testing / external control
  void LoadFromDirectory(const std::filesystem::path& dir);
  const PlanningBoardSnapshot& snapshot() const { return snapshot_; }
  void SelectBeat(const std::string& beat_id);
  void SelectItem(const std::string& item_id);
  void SetViewTab(ViewTab tab) { active_view_ = tab; }
  ViewTab active_view() const { return active_view_; }
  void SetUsesItemId(const std::string& item_id) { uses_item_id_ = item_id; }
  const std::string& uses_item_id() const { return uses_item_id_; }
  void SetFocusBeatId(const std::string& beat_id) { focus_beat_id_ = beat_id; }
  const std::string& focus_beat_id() const { return focus_beat_id_; }
  void SetUpdateStatusFilter(UpdateStatusFilter filter) {
    update_status_filter_ = filter;
  }
  UpdateStatusFilter update_status_filter() const {
    return update_status_filter_;
  }
  void SetSearchQuery(const std::string& query) { search_query_ = query; }
  const std::string& search_query() const { return search_query_; }
  ItemUsageSummary BuildItemUsageSummary(
      const std::string& item_id,
      const core::ProjectPlan* plan = nullptr) const;
  bool MatchesUpdateFilter(const PlanningBoardUpdate& update) const;
  std::vector<const PlanningBoardUpdate*> FilteredUpdates() const;
  SelectionKind selection_kind() const { return selection_kind_; }
  const std::string& selected_id() const { return selected_id_; }

 private:
  void EnsureInitialized();
  void SyncWithLiveRom();
  bool IsLiveRomActive() const;
  void RefreshFromBoard();
  void ConsumeBridgeRequests();
  void RebuildIconTextures();
  void ReleaseIconTextures();

  bool MatchesFilter(const TrackerEntry& entry) const;
  ImVec4 ColorForKind(const std::string& kind) const;
  ImVec4 ColorForAct(int act) const;
  void DrawIconOrGlyph(ImDrawList* draw, const std::string& icon_key,
                       ImVec2 min, ImVec2 max, ImU32 fallback_color) const;
  void DrawInlineIcon(const std::string& icon_key, float size_px) const;

  void DrawToolbar();
  void DrawWorkflowMenuPopup();
  void DrawOptionsPopup();
  void DrawKindChipsRow();
  void DrawPhaseBeatsView();
  void DrawLanesView();
  void DrawLaddersView();
  void DrawStoryGraphView();
  void DrawTableView();
  void DrawQuestsAndTradingView();
  void DrawUsesView();
  void DrawFocusView();
  void DrawUpdatesView();
  void DrawQuestsSubTab();
  void DrawTradingChainSubTab();
  void DrawSchedulesSubTab();
  void DrawOpenCallsDrawer();
  void DrawDetailInspector();
  void DrawNavigationButtons(const std::vector<NavigationTarget>& targets,
                             const std::string& beat_hint,
                             const std::string& context_label);

  void HandleCanvasPanZoom(const char* canvas_id, ImVec2 canvas_pos,
                           ImVec2 canvas_size, float content_w, float content_h,
                           float& zoom, ImVec2& pan, bool* fit_requested);

  std::filesystem::path board_dir_;
  PlanningBoardSnapshot snapshot_;
  core::HackManifest* manifest_ = nullptr;
  bool initialized_ = false;
  uint64_t bridge_serial_ = 0;
  PlanningRomChangeTracker rom_changes_;
  const zelda3::GameData* live_game_data_ptr_ = nullptr;

  std::unordered_map<std::string, std::unique_ptr<gfx::Bitmap>> icon_bitmaps_;

  ViewTab active_view_ = ViewTab::kPhaseBeats;
  QuestSubTab quest_sub_tab_ = QuestSubTab::kQuests;
  KindFilter kind_filter_ = KindFilter::kAll;
  std::string search_query_;
  bool show_open_calls_ = false;
  bool show_kind_chips_ = false;
  bool show_early_ghosts_ = true;
  bool show_hover_details_ = false;

  // Graph view camera states (readable 1.0x default; Fit zooms to all bounds)
  float phase_zoom_ = 0.95f;
  ImVec2 phase_pan_{16.0f, 16.0f};
  bool phase_fit_pending_ = false;

  float ladder_zoom_ = 0.95f;
  ImVec2 ladder_pan_{16.0f, 16.0f};
  bool ladder_fit_pending_ = false;

  float story_zoom_ = 0.95f;
  ImVec2 story_pan_{16.0f, 16.0f};
  bool story_fit_pending_ = false;

  // Quests & Schedules filters
  std::string quest_category_filter_ = "all";
  bool quest_scheduled_only_ = false;
  bool day_night_diffs_only_ = true;

  // Uses / Focus / Updates state
  std::string uses_item_id_;
  std::string focus_beat_id_;
  UpdateStatusFilter update_status_filter_ = UpdateStatusFilter::kAll;
  std::optional<core::ProjectPlan> cached_project_plan_;
  std::string cached_plan_path_;
  bool cached_plan_attempted_ = false;

  // Current selection
  SelectionKind selection_kind_ = SelectionKind::kNone;
  std::string selected_id_;
  int selected_step_num_ = 0;
  std::string status_banner_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_PANELS_ITEM_PROGRESSION_PANEL_H
