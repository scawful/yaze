#ifndef YAZE_SRC_CLI_SERVICE_AI_AGENT_BACKEND_REGISTRY_H_
#define YAZE_SRC_CLI_SERVICE_AI_AGENT_BACKEND_REGISTRY_H_

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "cli/service/ai/ai_service.h"
#include "cli/service/ai/openai_compatible_client.h"

namespace yaze::cli {

enum class AgentBackendKind { kCliHarness, kLocalOpenAiServer };

inline const char* AgentBackendKindName(AgentBackendKind kind) {
  return kind == AgentBackendKind::kCliHarness ? "cli_harness"
                                               : "local_openai_server";
}

struct AgentBackendStatus {
  std::string provider_id;
  std::string display_name;
  AgentBackendKind kind = AgentBackendKind::kCliHarness;
  bool available = false;
  bool reachable = false;
  std::string endpoint_or_binary;
  std::string active_model;
  std::string detail;
  std::vector<ModelInfo> models;
};

struct AgentBackendConfig {
  std::string provider = kProviderAuto;
  std::string model;
  std::string endpoint;
  std::string api_key;
  std::string api_key_env;
  std::string binary_override;
  std::string working_directory;
  std::string system_instruction;
  double temperature = 0.2;
  double top_p = 1.0;
  int max_tokens = 1024;
  int timeout_seconds = 120;
  std::atomic<bool>* cancel_requested = nullptr;
  OpenAiHttpTransport http_transport;
};

struct AgentContextSnapshot {
  std::string project_name;
  std::string project_path;
  std::string rom_title;
  std::string rom_path;
  std::string active_editor;
  int active_map_id = -1;
  int active_room_id = -1;
  std::string plan_summary;
  std::string extra_context;
};

struct AgentBackendProbeOptions {
  int timeout_ms = 400;
  bool probe_cli = true;
  bool probe_local = true;
  std::string lmstudio_url;
  std::string ollama_url;
  std::string llamacpp_url;
  std::string custom_endpoint;
  OpenAiHttpTransport local_transport;
};

// Installed CLI harnesses plus LM Studio, Ollama, and llama.cpp.
// An injected local_transport keeps the probe off the network.
std::vector<AgentBackendStatus> ProbeAgentBackends(
    const AgentBackendProbeOptions& options = {});

absl::StatusOr<std::unique_ptr<AIService>> CreateAgentService(
    const AgentBackendConfig& config);

// Short ALTTP editing preamble. Contains no project-specific proper nouns.
std::string BuildAgentPromptContext(const AgentContextSnapshot& snapshot);

// Process-local test seam. Production leaves this empty.
void SetAgentBackendTransportForTest(OpenAiHttpTransport transport);
OpenAiHttpTransport GetAgentBackendTransportForTest();

}  // namespace yaze::cli

#endif  // YAZE_SRC_CLI_SERVICE_AI_AGENT_BACKEND_REGISTRY_H_
