#ifndef YAZE_APP_EDITOR_ORACLE_PANELS_APOTHECARY_PANEL_H_
#define YAZE_APP_EDITOR_ORACLE_PANELS_APOTHECARY_PANEL_H_

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "app/editor/oracle/oracle_progression_sync.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/editor/oracle/planning_board_data.h"
#include "app/editor/oracle/planning_rom_change_tracker.h"
#include "app/editor/system/editor_panel.h"
#include "app/gfx/core/bitmap.h"
#include "app/gui/core/icons.h"
#include "hacks/oracle/oracle_apothecary_index.h"
#include "hacks/oracle/oracle_progression.h"

namespace yaze::editor {

struct ApothecaryPreviewTexture {
  bool attempted = false;
  bool loaded = false;
  int width = 0;
  int height = 0;
  std::string source_label;
  std::string palette_label;
  std::string error;
  std::vector<uint16_t> bgr555_words;
  std::unique_ptr<gfx::Bitmap> bitmap;
};

// Native Live-ROM Apothecary inspector and curator panel.
// Decodes live ROM 3BPP/4BPP sprites, items, and custom planar sheets into
// GPU textures directly without static PNG caches for landed assets. Loads
// disk images solely for unlanded QUEUE.md donor candidates, integrates with
// OracleProgressionSyncController (B01_INTRO..B13_FORTRESS_FINALE), and
// provides inline bidirectional feedback synced to the local Planning Board.
class ApothecaryPanel : public WindowContent {
 public:
  ApothecaryPanel() = default;
  ~ApothecaryPanel() override;

  std::string GetId() const override { return "oracle.apothecary"; }
  std::string GetDisplayName() const override { return "Apothecary"; }
  std::string GetIcon() const override { return ICON_MD_SCIENCE; }
  std::string GetEditorCategory() const override { return "Agent"; }
  std::string GetWorkflowGroup() const override { return "Planning"; }
  WindowLifecycle GetWindowLifecycle() const override {
    return WindowLifecycle::CrossEditor;
  }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }

  void Draw(bool* p_open) override;

  // Cross-panel focus helper (e.g. from PlanningEditor or ItemProgression).
  static void RequestFocusEntry(std::string_view entry_id);
  static void RequestFocusSearch(std::string_view query);

 private:
  void EnsureLoaded();
  void RefreshIndex();
  void RetireAllTextures();
  void ConsumePendingFocus();

  const ApothecaryPreviewTexture* AcquireLivePreview(
      const core::ApothecaryEntry& entry, size_t page_index);
  const ApothecaryPreviewTexture* AcquireCandidatePreview(
      const core::ApothecaryCandidate& cand);

  bool MatchesFilters(const core::ApothecaryEntry& entry) const;
  void SelectEntry(const std::string& entry_id);
  void SyncFeedbackDraft(const core::ApothecaryEntry& entry);

  void DrawHeaderBar();
  void DrawFilterBar();
  void DrawEntryList(float height);
  void DrawDetailPane(float height);
  void DrawPreviewSection(const core::ApothecaryEntry& entry);
  void DrawPlacementsSection(const core::ApothecaryEntry& entry);
  void DrawFeedbackForm(core::ApothecaryEntry& entry);
  void DrawWorkflowMenuPopup();

  bool loaded_ = false;
  PlanningRomChangeTracker rom_changes_;
  std::string loaded_code_root_;
  std::string loaded_board_dir_;

  core::ApothecaryIndex index_;
  std::string selected_id_;
  size_t selected_page_ = 0;

  // Filters
  core::ApothecaryCategory category_filter_ = core::ApothecaryCategory::kAll;
  std::string format_filter_ = "all";  // all, 4bpp, 3bpp, candidate
  std::string world_filter_ = "all";   // all, world0, world1, sky, uw
  std::string beat_filter_;
  std::string verdict_filter_ = "all";  // all, has_feedback, none, or verdict
  bool only_with_candidate_ = false;
  std::array<char, 160> search_buf_{};

  // Progression state & sync
  OracleProgressionSyncController sync_controller_;
  core::OracleProgressionState prog_state_;
  bool prog_initialized_ = false;
  bool show_hover_details_ = false;

  // Feedback form draft state
  std::string draft_entry_id_;
  std::string draft_verdict_;
  std::string draft_beat_id_;
  std::array<char, 80> draft_target_world_{};
  std::array<char, 1024> draft_note_{};
  std::string feedback_status_message_;
  bool feedback_status_ok_ = true;

  // Live texture caches (retired cleanly on ROM reload / destruction)
  int decodes_remaining_ = 6;
  std::map<std::string, ApothecaryPreviewTexture> live_textures_;
  std::map<std::string, ApothecaryPreviewTexture> candidate_textures_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_PANELS_APOTHECARY_PANEL_H_
