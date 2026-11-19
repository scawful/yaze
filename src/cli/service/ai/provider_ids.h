#ifndef YAZE_SRC_CLI_SERVICE_AI_PROVIDER_IDS_H_
#define YAZE_SRC_CLI_SERVICE_AI_PROVIDER_IDS_H_

#include "absl/strings/string_view.h"

namespace yaze::cli {

inline constexpr char kProviderAuto[] = "auto";
inline constexpr char kProviderMock[] = "mock";
inline constexpr char kProviderOllama[] = "ollama";
inline constexpr char kProviderGemini[] = "gemini";
inline constexpr char kProviderAnthropic[] = "anthropic";
inline constexpr char kProviderOpenAi[] = "openai";
inline constexpr char kProviderHalext[] = "halext";
inline constexpr char kProviderAfsBridge[] = "afs-bridge";
inline constexpr char kProviderExternal[] = "external";

inline constexpr char kProviderClaude[] = "claude";
inline constexpr char kProviderAnthropicClaude[] = "anthropic-claude";
inline constexpr char kProviderSonnet[] = "sonnet";
inline constexpr char kProviderOpus[] = "opus";
inline constexpr char kProviderChatGpt[] = "chatgpt";
inline constexpr char kProviderGpt[] = "gpt";
inline constexpr char kProviderGoogle[] = "google";
inline constexpr char kProviderGoogleGemini[] = "google-gemini";
inline constexpr char kProviderLmStudio[] = "lmstudio";
inline constexpr char kProviderLmStudioDashed[] = "lm-studio";
inline constexpr char kProviderCustomOpenAi[] = "custom-openai";
inline constexpr char kProviderOpenAiCompatible[] = "openai-compatible";

// CLI harness providers (spawned directly via SubprocessRunner in read-only/plan mode)
inline constexpr char kProviderClaudeCode[] = "claude-code";
inline constexpr char kProviderClaudeCli[] = "claude-cli";
inline constexpr char kProviderCodex[] = "codex";
inline constexpr char kProviderCodexCli[] = "codex-cli";
inline constexpr char kProviderCursorAgent[] = "cursor-agent";
inline constexpr char kProviderCursor[] = "cursor";
inline constexpr char kProviderAgy[] = "agy";
inline constexpr char kProviderAntigravity[] = "antigravity";
inline constexpr char kProviderGeminiCli[] = "gemini-cli";
inline constexpr char kProviderLocalGemini[] = "local-gemini";

// Local OpenAI-compatible servers. llama-server is the llama.cpp HTTP binary.
inline constexpr char kProviderLlamaCpp[] = "llamacpp";
inline constexpr char kProviderLlamaServer[] = "llama-server";

inline bool IsCliHarnessProvider(absl::string_view provider) {
  return provider == kProviderClaudeCode || provider == kProviderClaudeCli ||
         provider == kProviderCodex || provider == kProviderCodexCli ||
         provider == kProviderCursorAgent || provider == kProviderCursor ||
         provider == kProviderAgy || provider == kProviderAntigravity ||
         provider == kProviderGeminiCli || provider == kProviderLocalGemini;
}

inline bool IsLocalOpenAiServerProvider(absl::string_view provider) {
  return provider == kProviderLmStudio || provider == kProviderLmStudioDashed ||
         provider == kProviderOllama || provider == kProviderLlamaCpp ||
         provider == kProviderLlamaServer ||
         provider == kProviderOpenAiCompatible ||
         provider == kProviderCustomOpenAi;
}

inline bool IsModernAgentBackend(absl::string_view provider) {
  return IsCliHarnessProvider(provider) ||
         IsLocalOpenAiServerProvider(provider);
}

}  // namespace yaze::cli

#endif  // YAZE_SRC_CLI_SERVICE_AI_PROVIDER_IDS_H_
