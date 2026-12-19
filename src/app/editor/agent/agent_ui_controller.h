#ifndef YAZE_APP_EDITOR_AGENT_AGENT_UI_CONTROLLER_H_
#define YAZE_APP_EDITOR_AGENT_AGENT_UI_CONTROLLER_H_

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "core/asar_wrapper.h"
#include "core/project.h"

namespace yaze {

class Rom;

namespace editor {

class ToastManager;
class ProposalDrawer;
class RightDrawerManager;
class WorkspaceWindowManager;
class UserSettings;
class AgentEditor;
class AgentUIContext;
class AgentDeskView;
class AgentRunnerView;
struct AgentReviewActionChip;

// Lightweight snapshot of the user's active native editor target, captured on
// demand when building agent prompts or rendering live context chips.
struct AgentLiveEditorContext {
  std::string active_editor;
  int active_map_id = -1;
  int active_room_id = -1;
  int active_sheet_id = -1;
  std::string selection_summary;
};

// Adjustable autonomy level governing how agent actions are framed and gated.
enum class AgentAutonomyMode {
  kSuggestOnly = 0,    // Read-only analysis & suggestions; never stages writes
  kStageProposal = 1,  // Stages reviewable proposals/packets for user sign-off
  kAutoVerify =
      2,  // Runs read-only verification checks & stages verified diffs
};

const char* AgentAutonomyModeLabel(AgentAutonomyMode mode);
const char* AgentAutonomyModeKey(AgentAutonomyMode mode);
const char* AgentAutonomyModeIcon(AgentAutonomyMode mode);
const char* AgentAutonomyModeDescription(AgentAutonomyMode mode);
const char* AgentAutonomyModePromptDirective(AgentAutonomyMode mode);
std::optional<AgentAutonomyMode> ParseAgentAutonomyMode(std::string_view token);

// Coordinates the modern Agent & Review Desk (`agent.desk`), Agent Runner
// (`agent.runner`), and Right Drawer agent/proposal views. Compiles to a
// clean no-op when YAZE_BUILD_AGENT_UI is disabled or on Emscripten builds.
class AgentUiController {
 public:
  AgentUiController();
  void SetCharacterProposalCallback(
      std::function<absl::Status(const std::string&)> open) {
    open_character_ = std::move(open);
  }
  ~AgentUiController();

  AgentUiController(const AgentUiController&) = delete;
  AgentUiController& operator=(const AgentUiController&) = delete;

  void Initialize(ToastManager* toast_manager, ProposalDrawer* proposal_drawer,
                  RightDrawerManager* right_drawer_manager,
                  WorkspaceWindowManager* window_manager,
                  UserSettings* user_settings);
  void ApplyUserSettingsDefaults(bool force = false);
  void SetRomContext(Rom* rom);
  void SetProjectContext(project::YazeProject* project);
  void SetAsarWrapperContext(core::AsarWrapper* asar_wrapper);
  void SetAssemblySymbolTableContext(
      const std::map<std::string, core::AsarSymbol>* symbols);
  absl::Status Update();
  void ShowAgent();
  void ShowChatHistory();
  bool IsAvailable() const;
  void DrawPopups();
  AgentEditor* GetAgentEditor();
  AgentUIContext* GetContext();
  const AgentUIContext* GetContext() const;

  // Embedded right-drawer helpers (return false when agent UI is disabled).
  bool DrawEmbeddedRunner();
  bool DrawEmbeddedInbox();

  // Cross-panel workflow helpers.
  void SeedRunnerPrompt(const std::string& title, const std::string& context,
                        const std::string& prompt, bool open_drawer = true);
  void RefreshInbox();
  void OpenReviewBoard(const std::string& board_id,
                       const std::string& boards_dir = "");
  void OpenReviewShowcase(const std::string& card_id = "",
                          bool force_rescan = true);
  using ReviewActionCallback =
      std::function<absl::Status(const AgentReviewActionChip&)>;
  void SetReviewActionCallback(ReviewActionCallback callback);
  using LiveEditorContextProvider = std::function<AgentLiveEditorContext()>;
  void SetLiveEditorContextProvider(LiveEditorContextProvider provider);
  void SetSettingsDirtyCallback(std::function<void()> callback) {
    on_settings_dirty_ = std::move(callback);
  }
  void OpenLiveProposals(int map_id = -1, const std::string& packet_path = "");
  void OpenFullDesk();
  bool IsRunnerBusy() const;

  // Adjustable autonomy mode persisted across runner/desk UI sessions.
  void SetAutonomyMode(AgentAutonomyMode mode);
  AgentAutonomyMode autonomy_mode() const { return autonomy_mode_; }

  AgentDeskView* desk_view() const { return desk_view_.get(); }
  AgentRunnerView* runner_view() const { return runner_view_.get(); }

 private:
  void SyncReviewBoardsViewContext(bool force_rescan_showcase = false);

  std::function<absl::Status(const std::string&)> open_character_;
  ReviewActionCallback review_action_callback_;
  LiveEditorContextProvider live_editor_context_provider_;
  std::function<void()> on_settings_dirty_;
  bool settings_applied_ = false;
  bool applying_user_settings_ = false;
  bool has_cached_project_ = false;
  std::string cached_filepath_;
  std::string cached_app_data_dir_;
  std::string cached_boards_dir_;
  std::string cached_proposals_dir_;
  std::string cached_proposal_folder_;
  bool review_view_synced_ = false;
  size_t review_view_synced_sid_ = 0;
  ToastManager* toast_manager_ = nullptr;
  ProposalDrawer* proposal_drawer_ = nullptr;
  RightDrawerManager* right_drawer_manager_ = nullptr;
  WorkspaceWindowManager* window_manager_ = nullptr;
  UserSettings* user_settings_ = nullptr;
  Rom* rom_ = nullptr;
  project::YazeProject* project_ = nullptr;
  bool initialized_ = false;
  AgentAutonomyMode autonomy_mode_ = AgentAutonomyMode::kSuggestOnly;

  std::shared_ptr<AgentDeskView> desk_view_;
  std::shared_ptr<AgentRunnerView> runner_view_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_AGENT_AGENT_UI_CONTROLLER_H_
