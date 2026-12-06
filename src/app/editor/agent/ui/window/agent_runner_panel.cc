#include "app/editor/agent/ui/window/agent_runner_panel.h"

#include <algorithm>
#include <filesystem>
#include <utility>

#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "app/editor/shell/feedback/toast_manager.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/ui_helpers.h"
#include "cli/service/ai/cli_harness_service.h"
#include "cli/service/ai/provider_ids.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "imgui/misc/cpp/imgui_stdlib.h"
#include "rom/rom.h"

namespace yaze::editor {
namespace {

const char* SpinnerGlyph(double elapsed_sec) {
  static constexpr const char* kFrames[] = {"|", "/", "-", "\\"};
  const size_t idx = static_cast<size_t>(elapsed_sec * 8.0) % 4;
  return kFrames[idx];
}

std::string LocalDisplayLabel(const cli::LocalServerPreset& preset) {
  if (preset.provider_id == cli::kProviderLmStudio) {
    return "LM Studio (:1234)";
  }
  if (preset.provider_id == cli::kProviderOllama) {
    return "Ollama (:11434)";
  }
  if (preset.provider_id == cli::kProviderLlamaCpp) {
    return "llama.cpp (:8080)";
  }
  return "Custom OpenAI";
}

}  // namespace

AgentRunnerView::AgentRunnerView() {
  InitDefaultCatalog();
}

AgentRunnerView::~AgentRunnerView() {
  Shutdown();
}

void AgentRunnerView::InitDefaultCatalog() {
  backends_.clear();
  for (const auto& profile : cli::ListAllCliHarnessProfiles()) {
    cli::AgentBackendStatus status;
    status.provider_id = profile.provider_id;
    status.display_name = profile.display_name;
    status.kind = cli::AgentBackendKind::kCliHarness;
    status.endpoint_or_binary = profile.binary_name;
    status.active_model = profile.default_model;
    status.models = cli::GetFallbackCliModels(profile.provider_id);
    status.detail = "not probed";
    backends_.push_back(std::move(status));
  }

  for (const char* local_id :
       {cli::kProviderLmStudio, cli::kProviderOllama, cli::kProviderLlamaCpp,
        cli::kProviderOpenAiCompatible}) {
    const auto preset = cli::GetLocalServerPreset(local_id);
    cli::AgentBackendStatus status;
    status.provider_id = preset.provider_id;
    status.display_name = LocalDisplayLabel(preset);
    status.kind = cli::AgentBackendKind::kLocalOpenAiServer;
    status.endpoint_or_binary = preset.default_base_url;
    status.detail = "not probed";
    backends_.push_back(std::move(status));
  }

  if (selected_provider_.empty() && !backends_.empty()) {
    SelectProvider(backends_.front().provider_id);
  }
}

void AgentRunnerView::Shutdown() {
  cancel_requested_.store(true);
  if (probe_thread_.joinable()) {
    probe_thread_.join();
  }
  if (run_thread_.joinable()) {
    run_thread_.join();
  }
  probing_.store(false);
  probe_done_.store(false);
  running_.store(false);
  run_done_.store(false);
}

void AgentRunnerView::PollAsyncResults() {
  if (probe_done_.exchange(false)) {
    if (probe_thread_.joinable()) {
      probe_thread_.join();
    }
    std::vector<cli::AgentBackendStatus> results;
    {
      std::lock_guard<std::mutex> lock(probe_mutex_);
      results = std::move(pending_probe_results_);
      pending_probe_results_.clear();
    }
    probing_.store(false);
    ApplyProbeResults(std::move(results));
  }

  if (run_done_.exchange(false)) {
    if (run_thread_.joinable()) {
      run_thread_.join();
    }
    std::optional<cli::AgentResponse> response;
    std::string error;
    {
      std::lock_guard<std::mutex> lock(run_mutex_);
      response = std::move(pending_response_);
      error = std::move(pending_error_);
      pending_response_.reset();
      pending_error_.clear();
    }
    running_.store(false);
    if (response.has_value()) {
      last_response_ = std::move(response);
      last_error_.clear();
    } else {
      last_error_ = std::move(error);
    }
  }
}

cli::AgentBackendProbeOptions AgentRunnerView::BuildProbeOptions() const {
  cli::AgentBackendProbeOptions opts;
  opts.timeout_ms = 400;
  opts.probe_cli = true;
  opts.probe_local = true;
  if (!endpoint_override_.empty()) {
    if (selected_provider_ == cli::kProviderLmStudio) {
      opts.lmstudio_url = endpoint_override_;
    } else if (selected_provider_ == cli::kProviderOllama) {
      opts.ollama_url = endpoint_override_;
    } else if (selected_provider_ == cli::kProviderLlamaCpp) {
      opts.llamacpp_url = endpoint_override_;
    } else if (selected_provider_ == cli::kProviderOpenAiCompatible) {
      opts.custom_endpoint = endpoint_override_;
    }
  }
  return opts;
}

void AgentRunnerView::ApplyProbeResults(
    std::vector<cli::AgentBackendStatus> results) {
  bool custom_present = false;
  for (auto& status : results) {
    if (status.kind == cli::AgentBackendKind::kLocalOpenAiServer) {
      status.display_name =
          LocalDisplayLabel(cli::GetLocalServerPreset(status.provider_id));
    }
    if (status.provider_id == cli::kProviderOpenAiCompatible) {
      custom_present = true;
    }
  }
  if (!custom_present) {
    const auto preset =
        cli::GetLocalServerPreset(cli::kProviderOpenAiCompatible);
    cli::AgentBackendStatus custom;
    custom.provider_id = preset.provider_id;
    custom.display_name = LocalDisplayLabel(preset);
    custom.kind = cli::AgentBackendKind::kLocalOpenAiServer;
    custom.endpoint_or_binary = endpoint_override_;
    custom.detail =
        endpoint_override_.empty() ? "enter base URL" : "not probed";
    results.push_back(std::move(custom));
  }

  backends_ = std::move(results);

  const cli::AgentBackendStatus* exact_current = nullptr;
  for (const auto& backend : backends_) {
    if (backend.provider_id == selected_provider_) {
      exact_current = &backend;
      break;
    }
  }
  if (!exact_current || !exact_current->available ||
      !exact_current->reachable) {
    // Prefer an available backend automatically if current is missing or off.
    for (const auto& candidate : backends_) {
      if (candidate.available && candidate.reachable) {
        SelectProvider(candidate.provider_id);
        return;
      }
    }
    if (!exact_current && !backends_.empty()) {
      SelectProvider(backends_.front().provider_id);
      return;
    }
  }
  if (exact_current) {
    if (selected_model_.empty() && !exact_current->active_model.empty()) {
      selected_model_ = exact_current->active_model;
    }
  }
}

void AgentRunnerView::StartProbeAsync() {
  PollAsyncResults();
  if (probing_.load()) {
    return;
  }
  if (probe_thread_.joinable()) {
    probe_thread_.join();
  }
  probing_.store(true);
  probe_done_.store(false);
  cli::AgentBackendProbeOptions opts = BuildProbeOptions();
  probe_thread_ = std::thread([this, opts = std::move(opts)]() {
    auto probed = cli::ProbeAgentBackends(opts);
    {
      std::lock_guard<std::mutex> lock(probe_mutex_);
      pending_probe_results_ = std::move(probed);
    }
    probe_done_.store(true);
  });
}

void AgentRunnerView::ProbeSyncForTest(
    const cli::AgentBackendProbeOptions& options) {
  auto_probed_once_ = true;
  ApplyProbeResults(cli::ProbeAgentBackends(options));
}

int AgentRunnerView::AvailableBackendCount() const {
  int count = 0;
  for (const auto& backend : backends_) {
    if (backend.available && backend.reachable) {
      ++count;
    }
  }
  return count;
}

const cli::AgentBackendStatus* AgentRunnerView::SelectedBackend() const {
  for (const auto& backend : backends_) {
    if (backend.provider_id == selected_provider_) {
      return &backend;
    }
  }
  return backends_.empty() ? nullptr : &backends_.front();
}

void AgentRunnerView::SelectProvider(const std::string& provider_id) {
  selected_provider_ = provider_id;
  const auto* backend = SelectedBackend();
  if (!backend) {
    return;
  }
  selected_model_ = backend->active_model;
  if (selected_model_.empty() && !backend->models.empty()) {
    selected_model_ = backend->models.front().name;
  }
  if (backend->kind == cli::AgentBackendKind::kLocalOpenAiServer) {
    const auto preset = cli::GetLocalServerPreset(backend->provider_id);
    endpoint_override_ = backend->endpoint_or_binary.empty()
                             ? preset.default_base_url
                             : backend->endpoint_or_binary;
  } else {
    endpoint_override_.clear();
  }
}

void AgentRunnerView::SeedPrompt(const std::string& title,
                                 const std::string& context,
                                 const std::string& prompt) {
  seeded_title_ = title;
  seeded_context_ = context;
  include_seeded_context_ = !context.empty();
  if (!prompt.empty()) {
    prompt_text_ = prompt;
  }
}

void AgentRunnerView::ClearSeededContext() {
  seeded_title_.clear();
  seeded_context_.clear();
  include_seeded_context_ = false;
}

cli::AgentContextSnapshot AgentRunnerView::CaptureContextSnapshot() const {
  cli::AgentContextSnapshot snap;
  if (include_project_rom_context_) {
    if (project_) {
      snap.project_name = project_->name;
      snap.project_path = project_->filepath;
    }
    if (rom_ && rom_->is_loaded()) {
      snap.rom_title = rom_->title();
      snap.rom_path = rom_->filename();
    }
  }
  if (include_plan_context_ && plan_summary_provider_) {
    snap.plan_summary = plan_summary_provider_();
  }
  if (include_seeded_context_ && !seeded_context_.empty()) {
    snap.extra_context = seeded_context_;
  }
  return snap;
}

void AgentRunnerView::StartRunAsync() {
  PollAsyncResults();
  if (running_.load()) {
    return;
  }
  const std::string prompt(absl::StripAsciiWhitespace(prompt_text_));
  if (prompt.empty()) {
    return;
  }
  if (run_thread_.joinable()) {
    run_thread_.join();
  }

  cli::AgentBackendConfig config;
  config.provider = selected_provider_.empty() ? std::string(cli::kProviderAuto)
                                               : selected_provider_;
  const std::string override_model(
      absl::StripAsciiWhitespace(custom_model_override_));
  config.model = override_model.empty() ? selected_model_ : override_model;
  if (const auto* backend = SelectedBackend();
      backend && backend->kind == cli::AgentBackendKind::kLocalOpenAiServer) {
    config.endpoint =
        std::string(absl::StripAsciiWhitespace(endpoint_override_));
    config.api_key_env = std::string(absl::StripAsciiWhitespace(api_key_env_));
  }
  if (project_ && !project_->filepath.empty()) {
    config.working_directory =
        std::filesystem::path(project_->filepath).parent_path().string();
  }
  config.system_instruction =
      cli::BuildAgentPromptContext(CaptureContextSnapshot());
  config.cancel_requested = &cancel_requested_;

  cancel_requested_.store(false);
  running_.store(true);
  run_done_.store(false);
  run_started_at_ = std::chrono::steady_clock::now();
  last_error_.clear();

  run_thread_ = std::thread([this, config = std::move(config), prompt]() {
    auto service_or = cli::CreateAgentService(config);
    if (!service_or.ok()) {
      std::lock_guard<std::mutex> lock(run_mutex_);
      pending_error_ = std::string(service_or.status().message());
      run_done_.store(true);
      return;
    }
    auto response_or = (*service_or)->GenerateResponse(prompt);
    {
      std::lock_guard<std::mutex> lock(run_mutex_);
      if (response_or.ok()) {
        pending_response_ = std::move(*response_or);
      } else {
        pending_error_ = std::string(response_or.status().message());
      }
    }
    run_done_.store(true);
  });
}

void AgentRunnerView::CancelRun() {
  cancel_requested_.store(true);
}

void AgentRunnerView::DrawBackendSelector(bool compact) {
  const auto* selected = SelectedBackend();
  const std::string preview =
      selected ? selected->display_name : std::string("Select backend");

  if (selected) {
    const bool ready = selected->available && selected->reachable;
    gui::ColoredText(ready ? ICON_MD_CHECK_CIRCLE : ICON_MD_ERROR,
                     ready ? gui::GetSuccessColor() : gui::GetErrorColor());
    if (ImGui::IsItemHovered() && !selected->detail.empty()) {
      ImGui::SetTooltip("%s", selected->detail.c_str());
    }
    ImGui::SameLine();
  }

  ImGui::SetNextItemWidth(compact ? -84.0f : -148.0f);
  if (ImGui::BeginCombo("##backend_combo", preview.c_str())) {
    ImGui::TextDisabled("CLI Harnesses");
    for (const auto& backend : backends_) {
      if (backend.kind != cli::AgentBackendKind::kCliHarness) {
        continue;
      }
      gui::IdScope backend_scope(backend.provider_id.c_str());
      const bool ready = backend.available && backend.reachable;
      const std::string label = absl::StrFormat(
          "%s %s  [%s]", ready ? ICON_MD_CHECK_CIRCLE : ICON_MD_ERROR,
          backend.display_name, ready ? "ready" : "off");
      if (ImGui::Selectable(label.c_str(),
                            backend.provider_id == selected_provider_)) {
        SelectProvider(backend.provider_id);
      }
    }
    ImGui::Separator();
    ImGui::TextDisabled("Local OpenAI-Compatible Servers");
    for (const auto& backend : backends_) {
      if (backend.kind != cli::AgentBackendKind::kLocalOpenAiServer) {
        continue;
      }
      gui::IdScope backend_scope(backend.provider_id.c_str());
      const bool ready = backend.available && backend.reachable;
      const std::string label = absl::StrFormat(
          "%s %s  [%s]", ready ? ICON_MD_CHECK_CIRCLE : ICON_MD_ERROR,
          backend.display_name, ready ? "ready" : "off");
      if (ImGui::Selectable(label.c_str(),
                            backend.provider_id == selected_provider_)) {
        SelectProvider(backend.provider_id);
      }
    }
    ImGui::EndCombo();
  }

  ImGui::SameLine();
  {
    gui::DisabledScope disabled_probe(probing_.load());
    if (ImGui::SmallButton(probing_.load() ? "Probing..."
                                           : (compact ? ICON_MD_REFRESH " Probe"
                                                      : ICON_MD_REFRESH
                                                  " Probe Backends"))) {
      StartProbeAsync();
    }
  }

  if (selected) {
    ImGui::TextDisabled("%s (%d/%zu ready)", selected->detail.c_str(),
                        AvailableBackendCount(), backends_.size());
  }

  // Local OpenAI server configuration (endpoint + optional API key env var).
  if (selected && selected->kind == cli::AgentBackendKind::kLocalOpenAiServer) {
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##endpoint_url",
                             "Endpoint URL (e.g. http://127.0.0.1:1234)",
                             &endpoint_override_);
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##api_key_env",
                             "API key env var (optional, e.g. OPENAI_API_KEY)",
                             &api_key_env_);
  }

  // Model selector + manual model override.
  if (selected) {
    const std::string model_preview = selected_model_.empty()
                                          ? std::string("(default model)")
                                          : selected_model_;
    ImGui::SetNextItemWidth(compact ? -1.0f
                                    : ImGui::GetContentRegionAvail().x * 0.52f);
    if (ImGui::BeginCombo("##model_combo", model_preview.c_str())) {
      if (ImGui::Selectable("(default model)", selected_model_.empty())) {
        selected_model_.clear();
      }
      for (const auto& model : selected->models) {
        const std::string display =
            model.display_name.empty() ? model.name : model.display_name;
        if (ImGui::Selectable(display.c_str(), selected_model_ == model.name)) {
          selected_model_ = model.name;
        }
      }
      ImGui::EndCombo();
    }
    if (!compact) {
      ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##model_override", "Manual model override",
                             &custom_model_override_);
  }
}

void AgentRunnerView::DrawContextChips() {
  ImGui::Checkbox("Project/ROM", &include_project_rom_context_);
  ImGui::SameLine();
  ImGui::Checkbox("Active Plan", &include_plan_context_);
  if (!seeded_context_.empty()) {
    ImGui::SameLine();
    const std::string chip =
        seeded_title_.empty() ? "Seeded" : ("Seed: " + seeded_title_);
    ImGui::Checkbox(chip.c_str(), &include_seeded_context_);
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_CLEAR "##clear_seed")) {
      ClearSeededContext();
    }
    ImGui::SetItemTooltip("%s", "Clear the seeded context");
  }
}

void AgentRunnerView::DrawPromptInput(bool compact) {
  const float input_h = ImGui::GetTextLineHeight() * (compact ? 4.5f : 5.5f);
  ImGui::InputTextMultiline("##agent_prompt", &prompt_text_,
                            ImVec2(-1.0f, input_h));

  const bool is_running = running_.load();
  const bool can_run =
      !is_running && !absl::StripAsciiWhitespace(prompt_text_).empty();
  {
    gui::DisabledScope disabled_run(!can_run);
    if (ImGui::Button(ICON_MD_PLAY_ARROW " Run")) {
      StartRunAsync();
    }
  }

  if (is_running) {
    ImGui::SameLine();
    if (ImGui::Button(ICON_MD_STOP " Cancel")) {
      CancelRun();
    }
    ImGui::SameLine();
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                      run_started_at_)
            .count();
    gui::ColoredTextF(gui::GetInfoColor(), "%s Running... %.1fs",
                      SpinnerGlyph(elapsed), elapsed);
  } else if (compact && on_open_desk_) {
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_MD_OPEN_IN_NEW " Open Desk")) {
      on_open_desk_();
    }
  }
}

void AgentRunnerView::DrawResponseArea(bool /*compact*/) {
  ImGui::Separator();
  ImGui::BeginChild("##agent_runner_response", ImVec2(0.0f, 0.0f),
                    ImGuiChildFlags_Borders);

  if (!last_error_.empty()) {
    gui::ColoredTextF(gui::GetErrorColor(), ICON_MD_ERROR " %s",
                      last_error_.c_str());
  }

  if (!last_response_.has_value()) {
    if (last_error_.empty()) {
      ImGui::TextDisabled(
          "Select a CLI harness or local server, choose context chips, and run "
          "a read-only prompt.");
    }
    ImGui::EndChild();
    return;
  }

  const auto& resp = *last_response_;
  gui::ColoredTextF(gui::GetSuccessColor(), "%s  |  %s  |  %.2fs",
                    resp.provider.empty() ? selected_provider_.c_str()
                                          : resp.provider.c_str(),
                    resp.model.empty() ? "-" : resp.model.c_str(),
                    resp.latency_seconds);
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_MD_CONTENT_COPY " Copy Response")) {
    ImGui::SetClipboardText(resp.text_response.c_str());
  }

  for (const auto& warning : resp.warnings) {
    gui::ColoredTextF(gui::GetWarningColor(), ICON_MD_WARNING " %s",
                      warning.c_str());
  }

  if (!resp.reasoning.empty()) {
    if (ImGui::CollapsingHeader("Reasoning")) {
      ImGui::TextWrapped("%s", resp.reasoning.c_str());
    }
  }

  ImGui::Spacing();
  ImGui::TextWrapped("%s", resp.text_response.c_str());

  if (!resp.commands.empty()) {
    ImGui::Spacing();
    ImGui::SeparatorText(absl::StrFormat(ICON_MD_TERMINAL
                                         " Suggested z3ed Commands (%zu)",
                                         resp.commands.size())
                             .c_str());
    for (size_t i = 0; i < resp.commands.size(); ++i) {
      gui::IdScope cmd_scope(static_cast<int>(i));
      const std::string full_cmd = absl::StartsWith(resp.commands[i], "z3ed ")
                                       ? resp.commands[i]
                                       : ("z3ed " + resp.commands[i]);
      if (ImGui::SmallButton(ICON_MD_CONTENT_COPY)) {
        ImGui::SetClipboardText(full_cmd.c_str());
      }
      ImGui::SetItemTooltip("%s", "Copy command");
      ImGui::SameLine();
      ImGui::TextWrapped("%s", full_cmd.c_str());
    }
  }

  ImGui::EndChild();
}

void AgentRunnerView::Draw() {
  PollAsyncResults();
  if (!auto_probed_once_) {
    auto_probed_once_ = true;
    StartProbeAsync();
  }
  DrawBackendSelector(/*compact=*/false);
  ImGui::Separator();
  DrawContextChips();
  DrawPromptInput(/*compact=*/false);
  DrawResponseArea(/*compact=*/false);
}

void AgentRunnerView::DrawCompact() {
  PollAsyncResults();
  if (!auto_probed_once_) {
    auto_probed_once_ = true;
    StartProbeAsync();
  }
  DrawBackendSelector(/*compact=*/true);
  ImGui::Separator();
  DrawContextChips();
  DrawPromptInput(/*compact=*/true);
  DrawResponseArea(/*compact=*/true);
}

}  // namespace yaze::editor
