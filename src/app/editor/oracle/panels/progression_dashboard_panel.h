#ifndef YAZE_APP_EDITOR_ORACLE_PANELS_PROGRESSION_DASHBOARD_PANEL_H
#define YAZE_APP_EDITOR_ORACLE_PANELS_PROGRESSION_DASHBOARD_PANEL_H

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "util/i18n/tr.h"

#include "app/editor/events/core_events.h"
#include "app/editor/hack/workflow/hack_workflow_backend.h"
#include "app/editor/oracle/oracle_progression_sync.h"
#include "app/editor/oracle/oracle_workflow_navigation.h"
#include "app/editor/oracle/oracle_workflow_ui.h"
#include "app/editor/registry/content_registry.h"
#include "app/editor/system/editor_panel.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "app/gui/widgets/empty_state.h"
#include "core/hack_manifest.h"
#include "core/project.h"
#include "hacks/oracle/oracle_progression.h"
#include "hacks/oracle/oracle_progression_loader.h"
#include "imgui/imgui.h"
#include "util/file_util.h"

namespace yaze::editor {

/**
 * @class ProgressionDashboardPanel
 * @brief Visual dashboard of Oracle game state from SRAM data.
 *
 * Shows crystal tracker, game state phase, story flags, and dungeon
 * completion grid. Supports .srm file import and manual bit toggles
 * for testing.
 */
class ProgressionDashboardPanel : public WindowContent {
 public:
  ~ProgressionDashboardPanel() override = default;

  std::string GetId() const override { return "oracle.progression_dashboard"; }
  bool show_hover_details() const { return show_hover_details_; }
  std::string GetDisplayName() const override { return "Game State Dashboard"; }
  std::string GetIcon() const override { return ICON_MD_DASHBOARD; }
  std::string GetEditorCategory() const override { return "Agent"; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }
  std::string GetWorkflowGroup() const override { return "Game State"; }
  std::string GetWorkflowDescription() const override {
    return "Inspect progression, SRAM-derived flags, and live game state";
  }
  bool IsEnabled() const override {
    auto* project = ContentRegistry::Context::current_project();
    auto* backend = GetProgressionBackend();
    return project != nullptr && project->project_opened() &&
           backend != nullptr;
  }
  std::string GetDisabledTooltip() const override {
    return "Progression tools are not available for the active hack project";
  }
  WindowLifecycle GetWindowLifecycle() const override {
    return WindowLifecycle::CrossEditor;
  }
  float GetPreferredWidth() const override { return 400.0f; }

  void Draw(bool* p_open) override {
    (void)p_open;

    if (!IsEnabled()) {
      gui::DrawEmptyState({ICON_MD_DASHBOARD, "Game State Unavailable",
                           GetDisabledTooltip().c_str(), nullptr, nullptr,
                           true});
      return;
    }

    // Lazily resolve the manifest from the project context.
    if (!manifest_) {
      auto* project = ContentRegistry::Context::current_project();
      if (auto* backend = GetWorkflowBackend()) {
        manifest_ = backend->ResolveManifest(project);
      } else if (project && project->hack_manifest.loaded()) {
        manifest_ = &project->hack_manifest;
      }
    }
    if (!initialized_from_manifest_ && manifest_ != nullptr) {
      initialized_from_manifest_ = true;
      const auto existing =
          GetProgressionBackend()
              ? GetProgressionBackend()->GetProgressionState(*manifest_)
              : manifest_->oracle_progression_state();
      if (existing.has_value()) {
        state_ = *existing;
        game_state_slider_ = static_cast<int>(state_.game_state);
        has_active_state_ = true;
      }
    }

    DrawWorkflowPanelStrip("oracle.progression_dashboard");
    DrawHoverDetailsToggle(&show_hover_details_, "##ProgDashHover");
    ImGui::Separator();

    if (DrawProgressionSyncBar(sync_controller_, manifest_,
                               GetProgressionBackend(), &state_,
                               show_hover_details_, "prog_dash")) {
      game_state_slider_ = static_cast<int>(state_.game_state);
      has_active_state_ = !sync_controller_.loaded_srm_path.empty();
    }
    ImGui::Separator();

    DrawCrystalTracker();
    ImGui::Separator();
    DrawGameState();
    ImGui::Separator();
    DrawDungeonGrid();
    ImGui::Separator();
    DrawStoryFlags();
    ImGui::Separator();
    DrawManualControls();

    if (has_active_state_) {
      PushStateToManifestIfNeeded();
    }
  }

 private:
  void PushStateToManifestIfNeeded() {
    if (!manifest_ || !manifest_->loaded()) {
      return;
    }

    const auto existing = manifest_->oracle_progression_state();
    if (auto* backend = GetProgressionBackend()) {
      const auto backend_existing = backend->GetProgressionState(*manifest_);
      if (backend_existing.has_value() &&
          OracleProgressionSyncController::StatesEqual(*backend_existing,
                                                       state_)) {
        return;
      }
      backend->SetProgressionState(*manifest_, state_);
      return;
    }

    if (existing.has_value() &&
        OracleProgressionSyncController::StatesEqual(*existing, state_)) {
      return;
    }
    manifest_->SetOracleProgressionState(state_);
  }

  void DrawCrystalTracker() {
    ImGui::Text(tr("Crystal Tracker"));
    ImGui::Spacing();

    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    float item_width = 44.0f;

    for (int d = 1; d <= 7; ++d) {
      uint8_t mask = core::OracleProgressionState::GetCrystalMask(d);
      bool complete = (state_.crystal_bitfield & mask) != 0;

      const gui::Color color =
          complete ? theme.success : theme.surface.WithAlpha(0.6f);

      {
        gui::StyleColorGuard crystal_guard(
            {{ImGuiCol_Button, gui::ConvertColorToImVec4(color)},
             {ImGuiCol_ButtonHovered,
              gui::ConvertColorToImVec4(color.Lighter(0.1f))}});

        char label[8];
        snprintf(label, sizeof(label), "D%d", d);
        if (ImGui::Button(label, ImVec2(item_width, 36.0f))) {
          // Toggle crystal bit for testing
          state_.crystal_bitfield ^= mask;
          has_active_state_ = true;
        }
        if (ImGui::IsItemHovered() &&
            ShouldShowHoverDetails(show_hover_details_)) {
          ImGui::SetTooltip("Crystal D%d (mask 0x%02X): %s", d, mask,
                            complete ? "Collected" : "Pending");
        }
      }

      if (d < 7)
        ImGui::SameLine();
    }

    ImGui::Text(tr("Crystals: %d / 7"), state_.GetCrystalCount());
  }

  void DrawGameState() {
    ImGui::Text(tr("Game State"));
    ImGui::Spacing();

    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    const ImU32 active_fill = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.info.WithAlpha(0.86f)));
    const ImU32 inactive_fill = ImGui::GetColorU32(
        gui::ConvertColorToImVec4(theme.surface.WithAlpha(0.71f)));
    const ImU32 border_col =
        ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.border));
    const ImU32 text_col =
        ImGui::GetColorU32(gui::ConvertColorToImVec4(theme.text_primary));

    // Phase labels
    const char* phases[] = {"Start", "Loom Beach", "Kydrog Complete",
                            "Farore Rescued"};
    int phase_count = 4;

    float bar_width = ImGui::GetContentRegionAvail().x;
    float segment = bar_width / static_cast<float>(phase_count);

    ImVec2 bar_pos = ImGui::GetCursorScreenPos();
    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    for (int i = 0; i < phase_count; ++i) {
      ImVec2 seg_min(bar_pos.x + segment * i, bar_pos.y);
      ImVec2 seg_max(bar_pos.x + segment * (i + 1), bar_pos.y + 24.0f);

      ImU32 fill = (i <= state_.game_state) ? active_fill : inactive_fill;

      draw_list->AddRectFilled(seg_min, seg_max, fill, 3.0f);
      draw_list->AddRect(seg_min, seg_max, border_col, 3.0f);

      // Label
      ImVec2 text_pos(seg_min.x + 4, seg_min.y + 4);
      draw_list->AddText(text_pos, text_col, phases[i]);
    }

    ImGui::Dummy(ImVec2(bar_width, 28.0f));
    if (ImGui::IsItemHovered() && ShouldShowHoverDetails(show_hover_details_)) {
      ImGui::SetTooltip("GameState ($7EF3C5) = %u (%s)", state_.game_state,
                        state_.GetGameStateName().c_str());
    }
    ImGui::Text(tr("Phase: %s"), state_.GetGameStateName().c_str());
  }

  void DrawDungeonGrid() {
    ImGui::Text(tr("Dungeon Completion"));
    ImGui::SameLine();
    ImGui::TextDisabled(tr("(click to inspect)"));
    ImGui::Spacing();

    struct DungeonInfo {
      const char* label;
      int number;  // 0 means special (FOS/SOP/SOW)
    };

    DungeonInfo dungeons[] = {
        {"D1 Mushroom Grotto", 1},  {"D2 Tail Palace", 2},
        {"D3 Kalyxo Castle", 3},    {"D4 Zora Temple", 4},
        {"D5 Glacia Estate", 5},    {"D6 Goron Mines", 6},
        {"D7 Dragon Ship", 7},      {"FOS Fortress", 0},
        {"SOP Shrine of Power", 0}, {"SOW Shrine of Wisdom", 0},
    };

    const core::StoryEventGraph* story_graph = nullptr;
    if (manifest_ != nullptr) {
      if (auto* planning = ContentRegistry::Context::hack_planning_backend()) {
        story_graph = planning->GetStoryGraph(*manifest_);
      } else {
        story_graph = &manifest_->project_registry().story_events;
      }
    }

    if (ImGui::BeginTable("dungeon_grid", 2,
                          ImGuiTableFlags_SizingStretchSame)) {
      for (const auto& dungeon : dungeons) {
        bool complete = false;
        if (dungeon.number >= 1 && dungeon.number <= 7) {
          complete = state_.IsDungeonComplete(dungeon.number);
        }

        const auto entrance_room = ResolveDungeonEntranceRoom(
            dungeon.number, manifest_, dungeon.label);
        const auto story_id = ResolveStoryEventForDungeon(
            dungeon.number, dungeon.label, story_graph);

        ImGui::TableNextColumn();
        {
          gui::StyleColorGuard header_guard(
              ImGuiCol_Header, complete
                                   ? gui::GetSuccessColor()
                                   : ImGui::GetStyleColorVec4(ImGuiCol_Header));
          const std::string cell_label =
              complete ? std::string(ICON_MD_CHECK " ") + dungeon.label
                       : std::string(dungeon.label);
          if (ImGui::Selectable(cell_label.c_str(), complete)) {
            auto* bus = ContentRegistry::Context::event_bus();
            if (entrance_room.has_value() && bus != nullptr) {
              bus->Publish(JumpToRoomRequestEvent::Create(*entrance_room));
            } else if (story_id.has_value() && bus != nullptr) {
              bus->Publish(JumpToStoryEventRequestEvent::Create(*story_id));
              OpenWorkflowPanel("oracle.story_event_graph");
            } else {
              OpenWorkflowPanel("oracle.validation");
            }
          }
          if (ImGui::IsItemHovered() &&
              ShouldShowHoverDetails(show_hover_details_)) {
            if (entrance_room.has_value()) {
              ImGui::SetTooltip("Open entrance room $%02X", *entrance_room);
            } else if (story_id.has_value()) {
              ImGui::SetTooltip("Open story node '%s'", story_id->c_str());
            } else {
              ImGui::SetTooltip("Open Hack Validation");
            }
          }
        }
      }
      ImGui::EndTable();
    }
  }

  void DrawStoryFlags() {
    if (!ImGui::TreeNode("Story Flags"))
      return;

    // OOSPROG bits
    ImGui::Text(tr("OOSPROG ($7EF3D6): 0x%02X"), state_.oosprog);
    DrawBitGrid("oosprog", state_.oosprog, oosprog_labels_);

    ImGui::Spacing();

    // OOSPROG2 bits
    ImGui::Text(tr("OOSPROG2 ($7EF3C6): 0x%02X"), state_.oosprog2);
    DrawBitGrid("oosprog2", state_.oosprog2, oosprog2_labels_);

    ImGui::Spacing();

    // Side quest
    ImGui::Text(tr("SideQuest ($7EF3D7): 0x%02X"), state_.side_quest);

    ImGui::TreePop();
  }

  static void DrawBitGrid(const char* id_prefix, uint8_t value,
                          const char* const* labels) {
    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
    for (int bit = 0; bit < 8; ++bit) {
      bool set = (value & (1 << bit)) != 0;
      const ImVec4 color = gui::ConvertColorToImVec4(
          set ? theme.success : theme.surface.WithAlpha(0.6f));

      char buf[64];
      snprintf(buf, sizeof(buf), "%s##%s_%d", labels[bit], id_prefix, bit);

      {
        gui::StyleColorGuard bit_guard(ImGuiCol_Button, color);
        ImGui::SmallButton(buf);
      }
      if (bit < 7)
        ImGui::SameLine();
    }
  }

  void DrawManualControls() {
    if (!ImGui::TreeNode("Manual Controls"))
      return;

    ImGui::SliderInt(tr("Game State"), &game_state_slider_, 0, 3);
    if (game_state_slider_ != state_.game_state) {
      state_.game_state = static_cast<uint8_t>(game_state_slider_);
      has_active_state_ = true;
    }

    int crystal_int = state_.crystal_bitfield;
    if (ImGui::SliderInt(tr("Crystal Bits"), &crystal_int, 0, 127)) {
      state_.crystal_bitfield = static_cast<uint8_t>(crystal_int);
      has_active_state_ = true;
    }

    if (ImGui::Button(tr("Clear All"))) {
      sync_controller_.ClearState(manifest_, GetProgressionBackend());
      state_ = core::OracleProgressionState();
      game_state_slider_ = 0;
      has_active_state_ = false;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Complete All"))) {
      state_.crystal_bitfield = 0x7F;
      state_.game_state = 3;
      game_state_slider_ = 3;
      has_active_state_ = true;
    }

    ImGui::TreePop();
  }

  workflow::HackWorkflowBackend* GetWorkflowBackend() const {
    return ContentRegistry::Context::hack_workflow_backend();
  }

  workflow::ProgressionCapability* GetProgressionBackend() const {
    return ContentRegistry::Context::hack_progression_backend();
  }

  core::OracleProgressionState state_;
  int game_state_slider_ = 0;
  bool initialized_from_manifest_ = false;
  bool has_active_state_ = false;
  bool show_hover_details_ = false;

  core::HackManifest* manifest_ = nullptr;
  OracleProgressionSyncController sync_controller_;

  // Bit labels for flag grids
  static constexpr const char* oosprog_labels_[8] = {
      "Bit0",     "HallOfSecrets", "PendantQuest", "Bit3",
      "ElderMet", "Bit5",          "Bit6",         "FortressComplete",
  };

  static constexpr const char* oosprog2_labels_[8] = {
      "Bit0", "Bit1",          "KydrogEncounter",
      "Bit3", "DekuSoulFreed", "BookOfSecrets",
      "Bit6", "Bit7",
  };
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_PANELS_PROGRESSION_DASHBOARD_PANEL_H
