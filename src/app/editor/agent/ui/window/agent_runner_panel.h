#ifndef YAZE_APP_EDITOR_AGENT_UI_WINDOW_AGENT_RUNNER_PANEL_H_
#define YAZE_APP_EDITOR_AGENT_UI_WINDOW_AGENT_RUNNER_PANEL_H_

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "app/editor/agent/agent_ui_controller.h"
#include "app/editor/agent/review_board.h"
#include "app/editor/system/workspace/editor_panel.h"
#include "app/gui/core/icons.h"
#include "cli/service/ai/agent_backend_registry.h"

namespace yaze {

class Rom;

namespace project {
struct YazeProject;
}

namespace editor {

class ToastManager;

// Pure scroll-anchoring helper for streaming / multi-turn agent output.
// Keeps the viewport anchored to the bottom while the user is already near the
// bottom, and never yanks scroll away when the user scrolls up to read earlier
// messages.
struct ScrollAnchorState {
  static constexpr float kDefaultBottomThresholdPx = 24.0f;

  bool pinned_to_bottom = true;
  bool pending_scroll_to_bottom = false;
  bool has_unread_below = false;
  size_t observed_item_count = 0;

  // Returns true on frames where the caller should scroll to the bottom.
  bool Update(float scroll_y, float scroll_max_y, size_t item_count,
              float bottom_threshold_px = kDefaultBottomThresholdPx);
  void RequestJumpToBottom();
  void Reset();
};

struct AgentRunnerTurn {
  std::string prompt;
  AgentAutonomyMode autonomy_mode = AgentAutonomyMode::kSuggestOnly;
  std::optional<cli::AgentResponse> response;
  std::string error;
  std::vector<AgentReviewActionChip> native_actions;
};

// Pure multi-turn history builder for AgentRunnerView. Keeps the most recent
// `max_prior_turns` successful turns and appends `next_prompt` as the final
// user turn so both CLI harnesses and OpenAI-compatible servers get bounded
// conversational context.
std::vector<cli::agent::ChatMessage> BuildAgentConversationHistory(
    const std::vector<AgentRunnerTurn>& history, std::string_view next_prompt,
    size_t max_prior_turns = 8);

// Pure extractor that turns structured commands and inline room/map/sheet/
// sprite references in an agent response into deduplicated, bounds-checked
// native editor navigation chips (`dungeon.select`, `overworld.select`,
// `graphics.select`, `sprite.select`, `editor.switch`, `panel.open`,
// `proposal.load`).
std::vector<AgentReviewActionChip> ExtractNativeActionsFromAgentResponse(
    const cli::AgentResponse& response, size_t max_actions = 8);

// Pure JSON persistence helpers for AgentRunnerView chat transcripts.
std::string SerializeAgentTranscriptJson(
    const std::vector<AgentRunnerTurn>& history, size_t max_turns = 32);
std::vector<AgentRunnerTurn> DeserializeAgentTranscriptJson(
    std::string_view json_text, size_t max_turns = 32);

// Pure safety guard for 1-click suggested `z3ed` command execution from chat.
// Returns true only for read-only inspection commands free of shell syntax and
// mutating flags (`--write`, `--apply`, `--save`, `--delete`, etc.).
bool IsReadOnlyZ3edCommand(std::string_view command);
std::vector<std::string> SplitZ3edCommandArgs(std::string_view command);

// Formats multi-turn runner history as clean Markdown for clipboard/handoffs.
std::string FormatAgentTranscriptMarkdown(
    const std::vector<AgentRunnerTurn>& history);

enum class AgentSlashCommandKind {
  kHelp,
  kClear,
  kProbe,
  kAutonomy,
  kNativeAction,
  kRunZ3ed,
};

struct AgentSlashCommand {
  AgentSlashCommandKind kind = AgentSlashCommandKind::kHelp;
  AgentAutonomyMode autonomy_mode = AgentAutonomyMode::kSuggestOnly;
  AgentReviewActionChip native_action;
  std::string argument;
};

// Pure parser for local chat slash commands (`/room 0x65`, `/map 0x28`,
// `/sheet 0x3A`, `/sprite 0xE8`, `/editor dungeon`, `/panel overworld.proposals`,
// `/proposal proposals/patch.json`, `/run rom-info`, `/mode stage`, `/probe`,
// `/clear`, `/help`). Returns std::nullopt for normal prompts.
std::optional<AgentSlashCommand> ParseAgentSlashCommand(
    std::string_view prompt);

enum class AgentResponseBlockKind {
  kParagraph,
  kHeading,
  kBullet,
  kCodeBlock,
};

struct AgentResponseBlock {
  AgentResponseBlockKind kind = AgentResponseBlockKind::kParagraph;
  std::string text;
  std::string language;  // Populated for kCodeBlock when fence specifies one.
};

// Splits an LLM Markdown response into renderable blocks (headings, bullets,
// fenced code blocks, and paragraphs) for rich ImGui rendering with per-block
// copy actions.
std::vector<AgentResponseBlock> ParseAgentResponseBlocks(std::string_view text);

// Lean, non-blocking agent runner supporting all CLI harnesses and local
// OpenAI-compatible servers exposed by AgentBackendRegistry.
class AgentRunnerView {
 public:
  AgentRunnerView();
  ~AgentRunnerView();

  AgentRunnerView(const AgentRunnerView&) = delete;
  AgentRunnerView& operator=(const AgentRunnerView&) = delete;

  void SetProjectContext(project::YazeProject* project);
  void SetRomContext(Rom* rom) { rom_ = rom; }
  void SetToastManager(ToastManager* toast) { toast_manager_ = toast; }
  void SetPlanSummaryProvider(std::function<std::string()> provider) {
    plan_summary_provider_ = std::move(provider);
  }
  void SetOpenDeskCallback(std::function<void()> cb) {
    on_open_desk_ = std::move(cb);
  }
  void SetAutonomyModeChangedCallback(
      std::function<void(AgentAutonomyMode)> cb) {
    on_autonomy_mode_changed_ = std::move(cb);
  }
  void SetLiveEditorContextProvider(
      AgentUiController::LiveEditorContextProvider provider) {
    live_editor_context_provider_ = std::move(provider);
  }
  void SetNativeActionCallback(AgentUiController::ReviewActionCallback cb) {
    on_native_action_ = std::move(cb);
  }
  void SetBackendSelectionChangedCallback(
      std::function<void(const std::string& provider, const std::string& model)>
          cb) {
    on_backend_selection_changed_ = std::move(cb);
  }
  void SetCommandOutputCallback(
      std::function<void(const std::string& command, const std::string& output,
                         bool ok)>
          cb) {
    on_command_output_ = std::move(cb);
  }

  // Per-project chat transcript persistence.
  void SetTranscriptPath(std::string path);
  const std::string& transcript_path() const { return transcript_path_; }
  bool SaveTranscriptToFile(const std::string& path) const;
  bool LoadTranscriptFromFile(const std::string& path);

  // Launches a non-blocking read-only `z3ed` inspection command off the UI
  // thread and delivers output to `on_command_output_` during PollAsyncResults.
  bool StartReadOnlyCommandAsync(const std::string& command);
  bool is_running_command() const { return command_running_.load(); }

  // Adjustable autonomy mode (Suggest Only / Stage Proposal / Auto-Verify).
  void SetAutonomyMode(AgentAutonomyMode mode);
  AgentAutonomyMode autonomy_mode() const { return autonomy_mode_; }
  std::string BuildSystemInstruction() const;
  cli::AgentContextSnapshot CaptureContextSnapshot() const;

  // Two-step confirmation lifecycle for destructive Clear History action.
  void RequestClearHistory();
  bool ConfirmClearHistory();
  void CancelClearHistory();
  bool has_pending_clear_history() const { return pending_clear_history_; }
  bool HasClearableHistory() const {
    return !history_.empty() || last_response_.has_value() ||
           !last_error_.empty();
  }
  const std::vector<AgentRunnerTurn>& history() const { return history_; }
  void AppendHistoryTurnForTest(AgentRunnerTurn turn);
  ScrollAnchorState& scroll_anchor() { return scroll_anchor_; }
  const ScrollAnchorState& scroll_anchor() const { return scroll_anchor_; }

  // Cancels any in-flight work and joins background threads safely.
  void Shutdown();

  // Polls finished async probe/run worker threads and commits results.
  void PollAsyncResults();

  // Launches a non-blocking backend probe off the UI thread.
  void StartProbeAsync();

  // Synchronous probe helper for deterministic unit tests (no background thread).
  void ProbeSyncForTest(const cli::AgentBackendProbeOptions& options);

  // Seeds a task from Planning Ops or Agent Desk into the runner.
  void SeedPrompt(const std::string& title, const std::string& context,
                  const std::string& prompt);
  void ClearSeededContext();

  // Launches a non-blocking prompt execution on the selected backend.
  // Reports run without chat history. Return false if the active session
  // changed and the finished turn should stay out of its transcript.
  using RunCompletion = std::function<bool(AgentRunnerTurn&)>;
  void StartRunAsync(RunCompletion completion = {});
  void CancelRun();
  bool TryHandleSlashCommand(std::string_view prompt);

  // Draws the full workspace panel (`agent.runner`).
  void Draw();

  // Draws the streamlined drawer view inside RightDrawerManager.
  void DrawCompact();

  // Inspection / test accessors.
  bool is_probing() const { return probing_.load(); }
  bool is_running() const { return running_.load(); }
  int AvailableBackendCount() const;
  const std::string& selected_provider() const { return selected_provider_; }
  void SelectProvider(const std::string& provider_id);
  const std::string& selected_model() const { return selected_model_; }
  void SetSelectedModel(const std::string& model);
  bool include_chat_history() const { return include_chat_history_; }
  void SetIncludeChatHistory(bool include) { include_chat_history_ = include; }
  bool include_editor_context() const { return include_editor_context_; }
  void SetIncludeEditorContext(bool include) {
    include_editor_context_ = include;
  }
  const std::string& seeded_title() const { return seeded_title_; }
  const std::string& seeded_context() const { return seeded_context_; }
  const std::string& prompt_text() const { return prompt_text_; }
  void SetPromptText(std::string prompt) { prompt_text_ = std::move(prompt); }
  const std::vector<cli::AgentBackendStatus>& backends() const {
    return backends_;
  }
  const std::optional<cli::AgentResponse>& last_response() const {
    return last_response_;
  }
  const std::string& last_error() const { return last_error_; }

 private:
  void InitDefaultCatalog();
  void ApplyProbeResults(std::vector<cli::AgentBackendStatus> results);
  const cli::AgentBackendStatus* SelectedBackend() const;
  cli::AgentBackendProbeOptions BuildProbeOptions() const;
  void TriggerNativeAction(const AgentReviewActionChip& chip);
  void NotifyBackendSelectionChanged();

  void DrawBackendSelector(bool compact);
  void DrawAutonomySelector(bool compact);
  void DrawContextChips(const AgentLiveEditorContext& live_ctx);
  void DrawPromptInput(bool compact);
  void DrawStarterPrompts(const AgentLiveEditorContext& live_ctx);
  void DrawSlashCommandHints();
  void DrawFormattedResponseText(std::string_view text);
  void DrawNativeActionChips(const std::vector<AgentReviewActionChip>& actions);
  void DrawClearHistoryConfirm();
  void DrawResponseArea(bool compact, const AgentLiveEditorContext& live_ctx);

  project::YazeProject* project_ = nullptr;
  Rom* rom_ = nullptr;
  ToastManager* toast_manager_ = nullptr;
  std::function<std::string()> plan_summary_provider_;
  std::function<void()> on_open_desk_;
  std::function<void(AgentAutonomyMode)> on_autonomy_mode_changed_;
  AgentUiController::LiveEditorContextProvider live_editor_context_provider_;
  AgentUiController::ReviewActionCallback on_native_action_;
  std::function<void(const std::string&, const std::string&)>
      on_backend_selection_changed_;
  std::function<void(const std::string&, const std::string&, bool)>
      on_command_output_;
  AgentAutonomyMode autonomy_mode_ = AgentAutonomyMode::kSuggestOnly;

  std::vector<cli::AgentBackendStatus> backends_;
  std::string selected_provider_;
  std::string selected_model_;
  std::string custom_model_override_;
  std::string endpoint_override_;
  std::string api_key_env_;  // Env var name only — never plaintext secrets.
  bool compact_config_expanded_ = false;

  bool include_project_rom_context_ = true;
  bool include_editor_context_ = true;
  bool include_plan_context_ = true;
  bool include_chat_history_ = true;
  bool include_seeded_context_ = true;
  std::string seeded_title_;
  std::string seeded_context_;
  std::string prompt_text_;

  bool auto_probed_once_ = false;
  std::atomic<bool> probing_{false};
  std::atomic<bool> probe_done_{false};
  std::thread probe_thread_;
  std::mutex probe_mutex_;
  std::vector<cli::AgentBackendStatus> pending_probe_results_;

  std::atomic<bool> running_{false};
  std::atomic<bool> run_done_{false};
  std::atomic<bool> cancel_requested_{false};
  std::chrono::steady_clock::time_point run_started_at_{};
  RunCompletion active_completion_;
  std::string active_run_prompt_;
  AgentAutonomyMode active_run_autonomy_mode_ = AgentAutonomyMode::kSuggestOnly;
  std::thread run_thread_;
  std::mutex run_mutex_;
  std::optional<cli::AgentResponse> pending_response_;
  std::string pending_error_;
  std::mutex stream_mutex_;
  std::string streaming_text_;
  std::atomic<size_t> streaming_chunk_count_{0};

  std::vector<AgentRunnerTurn> history_;
  std::optional<cli::AgentResponse> last_response_;
  std::string last_error_;
  std::string transcript_path_;
  ScrollAnchorState scroll_anchor_;
  bool pending_clear_history_ = false;
  bool open_clear_history_popup_ = false;

  std::atomic<bool> command_running_{false};
  std::atomic<bool> command_done_{false};
  std::atomic<bool> command_cancel_requested_{false};
  std::thread command_thread_;
  std::mutex command_mutex_;
  std::string pending_command_label_;
  std::string pending_command_output_;
  bool pending_command_ok_ = false;
};

// Workspace window wrapper for AgentRunnerView (`agent.runner`).
class AgentRunnerPanel : public WindowContent {
 public:
  explicit AgentRunnerPanel(std::weak_ptr<AgentRunnerView> view)
      : view_(std::move(view)) {}

  std::string GetId() const override { return "agent.runner"; }
  std::string GetDisplayName() const override { return "Agent Runner"; }
  std::string GetIcon() const override { return ICON_MD_SMART_TOY; }
  std::string GetEditorCategory() const override { return "Agent"; }
  WindowScope GetScope() const override { return WindowScope::kGlobal; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::CoreWorkspace();
  }
  int GetPriority() const override { return 20; }
  float GetPreferredWidth() const override { return 460.0f; }
  float GetPreferredHeight() const override { return 560.0f; }
  void Draw(bool* /*p_open*/) override {
    if (auto view = view_.lock()) {
      view->Draw();
    }
  }

 private:
  std::weak_ptr<AgentRunnerView> view_;
};

}  // namespace editor
}  // namespace yaze

#endif  // YAZE_APP_EDITOR_AGENT_UI_WINDOW_AGENT_RUNNER_PANEL_H_
