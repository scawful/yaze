#ifndef YAZE_APP_EDITOR_ORACLE_PANELS_PROGRESSION_DASHBOARD_PANEL_H
#define YAZE_APP_EDITOR_ORACLE_PANELS_PROGRESSION_DASHBOARD_PANEL_H

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include "util/i18n/tr.h"

#include "app/editor/core/content_registry.h"
#include "app/editor/hack/workflow/hack_workflow_backend.h"
#include "app/editor/system/editor_panel.h"
#include "app/emu/mesen/mesen_client_registry.h"
#include "app/gui/core/color.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_helpers.h"
#include "core/hack_manifest.h"
#include "core/oracle_progression.h"
#include "core/oracle_progression_loader.h"
#include "core/project.h"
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
  ~ProgressionDashboardPanel() override { DetachLiveListener(); }

  std::string GetId() const override { return "oracle.progression_dashboard"; }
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
      ImGui::TextDisabled("%s", GetDisabledTooltip().c_str());
      return;
    }

    RefreshLiveClientBinding();
    EnsureLiveSubscription();
    ProcessPendingLiveRefresh();

    // Lazily resolve the manifest from the project context.
    if (!manifest_) {
      auto* project = ContentRegistry::Context::current_project();
      if (auto* backend = GetWorkflowBackend()) {
        manifest_ = backend->ResolveManifest(project);
      } else if (project && project->hack_manifest.loaded()) {
        manifest_ = &project->hack_manifest;
      }
    }

    DrawSrmImportControls();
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

    PushStateToManifestIfNeeded();
  }

 private:
  static bool StatesEqual(const core::OracleProgressionState& a,
                          const core::OracleProgressionState& b) {
    return a.crystal_bitfield == b.crystal_bitfield &&
           a.game_state == b.game_state && a.oosprog == b.oosprog &&
           a.oosprog2 == b.oosprog2 && a.side_quest == b.side_quest &&
           a.pendants == b.pendants;
  }

  void DrawSrmImportControls() {
    ImGui::Text(tr("SRAM (.srm)"));

    util::FileDialogOptions options;
    options.filters = {
        {"SRAM (.srm)", "srm"},
        {"All Files", "*"},
    };

    if (ImGui::Button(tr("Import..."))) {
      std::string file_path =
          util::FileDialogWrapper::ShowOpenFileDialog(options);
      if (!file_path.empty()) {
        auto state_or =
            GetProgressionBackend()
                ? GetProgressionBackend()->LoadProgressionStateFromFile(
                      file_path)
                : core::LoadOracleProgressionFromSrmFile(file_path);
        if (state_or.ok()) {
          state_ = *state_or;
          game_state_slider_ = static_cast<int>(state_.game_state);
          loaded_srm_path_ = file_path;
          last_srm_error_.clear();
        } else {
          last_srm_error_ = std::string(state_or.status().message());
        }
      }
    }

    ImGui::SameLine();
    if (ImGui::Button(tr("Clear"))) {
      state_ = core::OracleProgressionState();
      game_state_slider_ = 0;
      loaded_srm_path_.clear();
      last_srm_error_.clear();
      if (manifest_) {
        if (auto* backend = GetProgressionBackend()) {
          backend->ClearProgressionState(*manifest_);
        } else {
          manifest_->ClearOracleProgressionState();
        }
      }
    }

    if (!loaded_srm_path_.empty()) {
      const std::filesystem::path p(loaded_srm_path_);
      ImGui::TextDisabled(tr("Loaded: %s"), p.filename().string().c_str());
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", loaded_srm_path_.c_str());
      }
    } else {
      ImGui::TextDisabled(tr("Loaded: (none)"));
    }

    if (!last_srm_error_.empty()) {
      ImGui::TextColored(gui::GetErrorColor(), tr("Error: %s"),
                         last_srm_error_.c_str());
    }

    DrawLiveSyncControls();
  }

  void DrawLiveSyncControls() {
    const bool connected = live_client_ && live_client_->IsConnected();

    ImGui::Spacing();
    ImGui::Text(tr("Live SRAM (Mesen2)"));
    ImGui::SameLine();
    if (connected) {
      ImGui::TextColored(gui::GetSuccessColor(), tr("Connected"));
    } else {
      ImGui::TextDisabled(tr("Disconnected"));
    }

    if (ImGui::SmallButton(tr("Sync from Mesen"))) {
      live_refresh_pending_.store(false);
      RefreshStateFromLiveSram();
    }
    ImGui::SameLine();
    ImGui::Checkbox(tr("Auto (event-driven)"), &live_sync_enabled_);
    if (live_sync_enabled_) {
      ImGui::SameLine();
      ImGui::SetNextItemWidth(70.0f);
      ImGui::SliderFloat("##LiveRefreshInterval",
                         &live_refresh_interval_seconds_, 0.05f, 0.5f, "%.2fs");
    }

    if (!connected) {
      ImGui::TextDisabled(tr("Use a Mesen panel to connect (shared client)."));
    }

    if (!live_sync_error_.empty()) {
      ImGui::TextColored(gui::GetWarningColor(), tr("Live sync: %s"),
                         live_sync_error_.c_str());
    }
  }

  void PushStateToManifestIfNeeded() {
    if (!manifest_ || !manifest_->loaded()) {
      return;
    }

    const auto existing = manifest_->oracle_progression_state();
    if (auto* backend = GetProgressionBackend()) {
      const auto backend_existing = backend->GetProgressionState(*manifest_);
      if (backend_existing.has_value() &&
          StatesEqual(*backend_existing, state_)) {
        return;
      }
      backend->SetProgressionState(*manifest_, state_);
      return;
    }

    if (existing.has_value() && StatesEqual(*existing, state_)) {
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

    ImGui::Dummy(ImVec2(0, 30));
    ImGui::Text(tr("Phase: %s"), state_.GetGameStateName().c_str());
  }

  void DrawDungeonGrid() {
    ImGui::Text(tr("Dungeon Completion"));
    ImGui::Spacing();

    const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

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

    if (ImGui::BeginTable("dungeon_grid", 2,
                          ImGuiTableFlags_SizingStretchSame)) {
      for (const auto& dungeon : dungeons) {
        bool complete = false;
        if (dungeon.number >= 1 && dungeon.number <= 7) {
          complete = state_.IsDungeonComplete(dungeon.number);
        }

        const ImVec4 color =
            gui::ConvertColorToImVec4(complete ? theme.success : theme.surface);

        ImGui::TableNextColumn();
        {
          gui::StyleColorGuard header_guard(ImGuiCol_Header, color);
          ImGui::Selectable(dungeon.label, complete,
                            ImGuiSelectableFlags_Disabled);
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
    }

    int crystal_int = state_.crystal_bitfield;
    if (ImGui::SliderInt(tr("Crystal Bits"), &crystal_int, 0, 127)) {
      state_.crystal_bitfield = static_cast<uint8_t>(crystal_int);
    }

    if (ImGui::Button(tr("Clear All"))) {
      state_ = core::OracleProgressionState();
      game_state_slider_ = 0;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Complete All"))) {
      state_.crystal_bitfield = 0x7F;
      state_.game_state = 3;
      game_state_slider_ = 3;
    }

    ImGui::TreePop();
  }

  void RefreshLiveClientBinding() {
    auto client = emu::mesen::MesenClientRegistry::GetClient();
    if (client == live_client_) {
      return;
    }

    DetachLiveListener();
    live_client_ = std::move(client);
    live_subscription_active_ = false;
    live_sync_error_.clear();

    if (live_client_ && live_client_->IsConnected()) {
      live_refresh_pending_.store(true);
    }
  }

  void EnsureLiveSubscription() {
    if (!live_sync_enabled_) {
      return;
    }
    if (!live_client_ || !live_client_->IsConnected()) {
      live_subscription_active_ = false;
      return;
    }

    if (live_listener_id_ == 0) {
      live_listener_id_ = live_client_->AddEventListener(
          [this](const emu::mesen::MesenEvent& event) {
            if (event.type == "frame_complete" ||
                event.type == "breakpoint_hit" || event.type == "all") {
              live_refresh_pending_.store(true);
            }
          });
    }

    if (live_subscription_active_) {
      return;
    }

    const double now = ImGui::GetTime();
    if ((now - last_subscribe_attempt_time_) < 1.0) {
      return;
    }
    last_subscribe_attempt_time_ = now;

    auto status = live_client_->Subscribe({"frame_complete", "breakpoint_hit"});
    if (!status.ok()) {
      live_sync_error_ = std::string(status.message());
      return;
    }

    live_subscription_active_ = true;
    live_sync_error_.clear();
    live_refresh_pending_.store(true);
  }

  void ProcessPendingLiveRefresh() {
    if (!live_sync_enabled_) {
      return;
    }
    if (!live_refresh_pending_.load()) {
      return;
    }
    const double now = ImGui::GetTime();
    if ((now - last_live_refresh_time_) < live_refresh_interval_seconds_) {
      return;
    }
    if (RefreshStateFromLiveSram()) {
      last_live_refresh_time_ = now;
    }
    live_refresh_pending_.store(false);
  }

  bool RefreshStateFromLiveSram() {
    if (!live_client_ || !live_client_->IsConnected()) {
      live_sync_error_ = "Mesen client is not connected";
      return false;
    }

    if (auto* backend = GetProgressionBackend()) {
      auto state_or = backend->ReadProgressionStateFromLiveSram(*live_client_);
      if (!state_or.ok()) {
        live_sync_error_ = std::string(state_or.status().message());
        return false;
      }
      state_ = *state_or;
      game_state_slider_ = static_cast<int>(state_.game_state);
      loaded_srm_path_ = "Mesen2 Live";
      last_srm_error_.clear();
      live_sync_error_.clear();
      return true;
    }

    constexpr uint32_t kBaseAddress = 0x7EF000;
    constexpr uint16_t kStartOffset =
        core::OracleProgressionState::kPendantOffset;
    constexpr uint16_t kEndOffset =
        core::OracleProgressionState::kSideQuestOffset;
    constexpr size_t kReadLength = kEndOffset - kStartOffset + 1;
    constexpr uint32_t kReadAddress = kBaseAddress + kStartOffset;

    auto bytes_or = live_client_->ReadBlock(kReadAddress, kReadLength);
    if (!bytes_or.ok()) {
      live_sync_error_ = std::string(bytes_or.status().message());
      return false;
    }
    if (bytes_or->size() < kReadLength) {
      live_sync_error_ = "SRAM read returned truncated data";
      return false;
    }

    const auto read_byte = [&](uint16_t offset) -> uint8_t {
      return (*bytes_or)[offset - kStartOffset];
    };

    state_.pendants = read_byte(core::OracleProgressionState::kPendantOffset);
    state_.crystal_bitfield =
        read_byte(core::OracleProgressionState::kCrystalOffset);
    state_.game_state =
        read_byte(core::OracleProgressionState::kGameStateOffset);
    state_.oosprog2 = read_byte(core::OracleProgressionState::kOosProg2Offset);
    state_.oosprog = read_byte(core::OracleProgressionState::kOosProgOffset);
    state_.side_quest =
        read_byte(core::OracleProgressionState::kSideQuestOffset);
    game_state_slider_ = static_cast<int>(state_.game_state);

    loaded_srm_path_ = "Mesen2 Live";
    last_srm_error_.clear();
    live_sync_error_.clear();
    return true;
  }

  void DetachLiveListener() {
    if (live_client_ && live_listener_id_ != 0) {
      live_client_->RemoveEventListener(live_listener_id_);
    }
    live_listener_id_ = 0;
    live_subscription_active_ = false;
  }

  workflow::HackWorkflowBackend* GetWorkflowBackend() const {
    return ContentRegistry::Context::hack_workflow_backend();
  }

  workflow::ProgressionCapability* GetProgressionBackend() const {
    return ContentRegistry::Context::hack_progression_backend();
  }

  core::OracleProgressionState state_;
  int game_state_slider_ = 0;

  core::HackManifest* manifest_ = nullptr;
  std::string loaded_srm_path_;
  std::string last_srm_error_;

  std::shared_ptr<emu::mesen::MesenSocketClient> live_client_;
  emu::mesen::EventListenerId live_listener_id_ = 0;
  bool live_sync_enabled_ = true;
  bool live_subscription_active_ = false;
  std::atomic<bool> live_refresh_pending_{false};
  float live_refresh_interval_seconds_ = 0.10f;
  double last_live_refresh_time_ = 0.0;
  double last_subscribe_attempt_time_ = 0.0;
  std::string live_sync_error_;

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
