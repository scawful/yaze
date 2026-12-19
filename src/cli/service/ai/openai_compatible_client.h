#ifndef YAZE_SRC_CLI_SERVICE_AI_OPENAI_COMPATIBLE_CLIENT_H_
#define YAZE_SRC_CLI_SERVICE_AI_OPENAI_COMPATIBLE_CLIENT_H_

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "cli/service/ai/ai_service.h"

namespace yaze::cli {

struct OpenAiHttpRequest {
  std::string method = "GET";
  std::string url;
  std::string body;
  std::vector<std::pair<std::string, std::string>> headers;
  int timeout_ms = 10000;
  // Optional streaming body receiver. Return false to abort the transfer early.
  std::function<bool(absl::string_view)> on_body_chunk;
};

struct OpenAiHttpResponse {
  int status_code = 0;
  std::string body;
};

// Tests inject this callback. The default transport uses cpp-httplib.
using OpenAiHttpTransport =
    std::function<absl::StatusOr<OpenAiHttpResponse>(const OpenAiHttpRequest&)>;

struct OpenAiCompatibleConfig {
  std::string provider = kProviderOpenAiCompatible;
  std::string model;
  std::string base_url;
  // Direct bearer token. Prefer api_key_env for process-local secrets.
  // This service never writes either value to a project file.
  std::string api_key;
  std::string api_key_env;
  std::string system_instruction;
  double temperature = 0.2;
  double top_p = 1.0;
  int max_tokens = 1024;
  int timeout_seconds = 120;
  std::atomic<bool>* cancel_requested = nullptr;
  OpenAiHttpTransport transport;
};

struct LocalServerPreset {
  std::string provider_id;
  std::string display_name;
  std::string default_base_url;
  std::string models_path = "/v1/models";
  std::string chat_path = "/v1/chat/completions";
  std::string tags_path;
  std::string health_path;
  std::string props_path;
};

struct OpenAiChatRequest {
  std::string model;
  std::string system_instruction;
  std::vector<agent::ChatMessage> messages;
  double temperature = 0.2;
  double top_p = 1.0;
  int max_tokens = 0;
  bool stream = false;
};

struct OpenAiSseDelta {
  std::string content;
  std::string reasoning;
  std::string model;
  bool done = false;
};

// Maps aliases onto lmstudio, ollama, llamacpp, or openai-compatible.
std::string NormalizeOpenAiServerProviderId(absl::string_view provider);

// Drops a trailing /v1 or /v1/chat/completions and extra slashes.
std::string NormalizeOpenAiBaseUrl(absl::string_view url);

LocalServerPreset GetLocalServerPreset(absl::string_view provider);

std::string BuildOpenAiChatRequestJson(const OpenAiChatRequest& request);

absl::StatusOr<std::vector<ModelInfo>> ParseOpenAiModelsResponse(
    absl::string_view body, absl::string_view provider);

absl::StatusOr<std::vector<ModelInfo>> ParseOllamaTagsResponse(
    absl::string_view body);

absl::StatusOr<AgentResponse> ParseOpenAiChatResponse(
    absl::string_view body, absl::string_view provider,
    absl::string_view model);

// Parses one `data: ...` SSE line from an OpenAI-compatible streaming chat
// completion response. Returns std::nullopt for empty lines or SSE comments.
std::optional<OpenAiSseDelta> ParseOpenAiSseDataLine(absl::string_view line);

class OpenAiCompatibleService : public AIService {
 public:
  explicit OpenAiCompatibleService(OpenAiCompatibleConfig config);

  void SetRomContext(Rom* rom) override;
  absl::StatusOr<AgentResponse> GenerateResponse(
      const std::string& prompt) override;
  absl::StatusOr<AgentResponse> GenerateResponse(
      const std::vector<agent::ChatMessage>& history) override;
  absl::StatusOr<AgentResponse> GenerateResponseStreaming(
      const std::vector<agent::ChatMessage>& history,
      const StreamChunkCallback& on_chunk) override;
  absl::StatusOr<std::vector<ModelInfo>> ListAvailableModels() override;
  std::string GetProviderName() const override;

  // Confirms the server answers and returns every model it reported.
  absl::StatusOr<std::vector<ModelInfo>> ProbeHealth(int timeout_ms = 400);

  const OpenAiCompatibleConfig& config() const { return config_; }
  const LocalServerPreset& preset() const { return preset_; }
  const std::string& rom_context_summary() const {
    return rom_context_summary_;
  }

 private:
  absl::StatusOr<OpenAiHttpResponse> Send(const OpenAiHttpRequest& request);
  std::string EffectiveBaseUrl() const;
  std::string ResolveApiKey() const;

  OpenAiCompatibleConfig config_;
  LocalServerPreset preset_;
  std::string rom_context_summary_;
};

}  // namespace yaze::cli

#endif  // YAZE_SRC_CLI_SERVICE_AI_OPENAI_COMPATIBLE_CLIENT_H_
