#ifndef YAZE_APP_EDITOR_AGENT_UI_WINDOW_AGENT_RUNNER_PANEL_H_
#define YAZE_APP_EDITOR_AGENT_UI_WINDOW_AGENT_RUNNER_PANEL_H_

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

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

// Lean, non-blocking agent runner supporting all CLI harnesses and local
// OpenAI-compatible servers exposed by AgentBackendRegistry.
class AgentRunnerView {
 public:
  AgentRunnerView();
  ~AgentRunnerView();

  AgentRunnerView(const AgentRunnerView&) = delete;
  AgentRunnerView& operator=(const AgentRunnerView&) = delete;

  void SetProjectContext(project::YazeProject* project) { project_ = project; }
  void SetRomContext(Rom* rom) { rom_ = rom; }
  void SetToastManager(ToastManager* toast) { toast_manager_ = toast; }
  void SetPlanSummaryProvider(std::function<std::string()> provider) {
    plan_summary_provider_ = std::move(provider);
  }
  void SetOpenDeskCallback(std::function<void()> cb) {
    on_open_desk_ = std::move(cb);
  }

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
  void StartRunAsync();
  void CancelRun();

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
  cli::AgentContextSnapshot CaptureContextSnapshot() const;

  void DrawBackendSelector(bool compact);
  void DrawContextChips();
  void DrawPromptInput(bool compact);
  void DrawResponseArea(bool compact);

  project::YazeProject* project_ = nullptr;
  Rom* rom_ = nullptr;
  ToastManager* toast_manager_ = nullptr;
  std::function<std::string()> plan_summary_provider_;
  std::function<void()> on_open_desk_;

  std::vector<cli::AgentBackendStatus> backends_;
  std::string selected_provider_;
  std::string selected_model_;
  std::string custom_model_override_;
  std::string endpoint_override_;
  std::string api_key_env_;  // Env var name only — never plaintext secrets.

  bool include_project_rom_context_ = true;
  bool include_plan_context_ = true;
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
  std::thread run_thread_;
  std::mutex run_mutex_;
  std::optional<cli::AgentResponse> pending_response_;
  std::string pending_error_;

  std::optional<cli::AgentResponse> last_response_;
  std::string last_error_;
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
