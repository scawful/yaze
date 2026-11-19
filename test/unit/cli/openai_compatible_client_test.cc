#include "cli/service/ai/openai_compatible_client.h"

#include <string>
#include <utility>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "cli/service/ai/provider_ids.h"
#include "nlohmann/json.hpp"

namespace yaze::cli {
namespace {

using json = nlohmann::json;

OpenAiHttpResponse JsonResponse(int status, std::string body) {
  OpenAiHttpResponse response;
  response.status_code = status;
  response.body = std::move(body);
  return response;
}

std::string HeaderValue(const OpenAiHttpRequest& request,
                        absl::string_view name) {
  for (const auto& [key, value] : request.headers) {
    if (absl::EqualsIgnoreCase(key, name)) {
      return value;
    }
  }
  return "";
}

TEST(OpenAiCompatibleClientTest, NormalizesProviderIdsAndBaseUrls) {
  EXPECT_EQ(NormalizeOpenAiServerProviderId("LM-Studio"), kProviderLmStudio);
  EXPECT_EQ(NormalizeOpenAiServerProviderId("llama-server"), kProviderLlamaCpp);
  EXPECT_EQ(NormalizeOpenAiServerProviderId("custom-openai"),
            kProviderOpenAiCompatible);
  EXPECT_EQ(NormalizeOpenAiBaseUrl("http://127.0.0.1:1234/v1/"),
            "http://127.0.0.1:1234");
  EXPECT_EQ(
      NormalizeOpenAiBaseUrl("http://127.0.0.1:8080/v1/chat/completions/"),
      "http://127.0.0.1:8080");
  EXPECT_EQ(NormalizeOpenAiBaseUrl("http://example.com/proxy/v1"),
            "http://example.com/proxy");
  EXPECT_EQ(NormalizeOpenAiBaseUrl("http://example.com/v1beta"),
            "http://example.com/v1beta");
  EXPECT_EQ(NormalizeOpenAiBaseUrl("HTTP://127.0.0.1:9/V1/CHAT/COMPLETIONS"),
            "HTTP://127.0.0.1:9");

  const LocalServerPreset studio = GetLocalServerPreset("lm-studio");
  EXPECT_EQ(studio.provider_id, kProviderLmStudio);
  EXPECT_EQ(studio.display_name, "LM Studio");
  EXPECT_EQ(studio.default_base_url, "http://127.0.0.1:1234");
  EXPECT_EQ(studio.models_path, "/v1/models");
  EXPECT_EQ(studio.chat_path, "/v1/chat/completions");

  const LocalServerPreset ollama = GetLocalServerPreset(kProviderOllama);
  EXPECT_EQ(ollama.default_base_url, "http://127.0.0.1:11434");
  EXPECT_EQ(ollama.display_name, "Ollama");
  EXPECT_EQ(ollama.tags_path, "/api/tags");

  const LocalServerPreset llama = GetLocalServerPreset("llama-server");
  EXPECT_EQ(llama.provider_id, kProviderLlamaCpp);
  EXPECT_EQ(llama.display_name, "llama.cpp (llama-server)");
  EXPECT_EQ(llama.default_base_url, "http://127.0.0.1:8080");
  EXPECT_EQ(llama.health_path, "/health");
  EXPECT_EQ(llama.props_path, "/props");

  EXPECT_TRUE(IsLocalOpenAiServerProvider(kProviderLlamaServer));
  EXPECT_TRUE(IsModernAgentBackend(kProviderOllama));
  EXPECT_TRUE(IsModernAgentBackend("codex-cli"));
  EXPECT_FALSE(IsModernAgentBackend(kProviderGemini));
  EXPECT_FALSE(IsLocalOpenAiServerProvider(kProviderOpenAi));
}

TEST(OpenAiCompatibleClientTest, BuildsChatRequestJson) {
  OpenAiChatRequest request;
  request.model = "llama3:8b";
  request.system_instruction = "Be concise.";
  request.temperature = 0.2;
  request.top_p = 0.9;
  request.max_tokens = 128;
  request.messages.push_back(
      {agent::ChatMessage::Sender::kUser, "List dungeon rooms"});
  request.messages.push_back(
      {agent::ChatMessage::Sender::kAgent, "There are 296 rooms."});

  const json payload = json::parse(BuildOpenAiChatRequestJson(request));
  EXPECT_EQ(payload["model"], "llama3:8b");
  EXPECT_DOUBLE_EQ(payload["temperature"].get<double>(), 0.2);
  EXPECT_DOUBLE_EQ(payload["top_p"].get<double>(), 0.9);
  EXPECT_EQ(payload["max_tokens"], 128);
  ASSERT_EQ(payload["messages"].size(), 3u);
  EXPECT_EQ(payload["messages"][0]["role"], "system");
  EXPECT_EQ(payload["messages"][0]["content"], "Be concise.");
  EXPECT_EQ(payload["messages"][1]["role"], "user");
  EXPECT_EQ(payload["messages"][2]["role"], "assistant");
}

TEST(OpenAiCompatibleClientTest, ParsesModelsTagsPropsAndChatPayloads) {
  auto models_or = ParseOpenAiModelsResponse(
      R"({"data":[{"id":"local-model","owned_by":"lmstudio"}]})",
      kProviderLmStudio);
  ASSERT_TRUE(models_or.ok()) << models_or.status();
  ASSERT_EQ(models_or->size(), 1u);
  EXPECT_EQ(models_or->front().name, "local-model");
  EXPECT_EQ(models_or->front().provider, kProviderLmStudio);
  EXPECT_TRUE(models_or->front().is_local);

  auto tags_or = ParseOllamaTagsResponse(R"({
    "models": [{
      "name": "llama3:8b",
      "size": 4661224676,
      "details": {
        "family": "llama",
        "parameter_size": "8.0B",
        "quantization_level": "Q4_K_M"
      }
    }]
  })");
  ASSERT_TRUE(tags_or.ok()) << tags_or.status();
  EXPECT_EQ(tags_or->front().parameter_size, "8.0B");
  EXPECT_EQ(tags_or->front().quantization, "Q4_K_M");
  EXPECT_EQ(tags_or->front().family, "llama");
  EXPECT_EQ(tags_or->front().size_bytes, 4661224676ull);

  auto chat_or = ParseOpenAiChatResponse(
      R"({
        "model": "llama3:8b",
        "choices": [{
          "message": {
            "role": "assistant",
            "content": "Hello <think>hidden reason</think> world\nz3ed dungeon-describe-room --room=4",
            "reasoning_content": "explicit reasoning",
            "tool_calls": [{
              "id": "call_1",
              "type": "function",
              "function": {
                "name": "z3ed",
                "arguments": "{\"command\":\"sprite-list --limit=5\"}"
              }
            }]
          }
        }],
        "usage": {"prompt_tokens": 10, "completion_tokens": 4, "total_tokens": 14}
      })",
      kProviderOllama, "llama3:8b");
  ASSERT_TRUE(chat_or.ok()) << chat_or.status();
  EXPECT_THAT(chat_or->text_response, testing::HasSubstr("Hello"));
  EXPECT_THAT(chat_or->text_response, testing::HasSubstr("world"));
  EXPECT_THAT(chat_or->text_response,
              testing::Not(testing::HasSubstr("hidden")));
  EXPECT_THAT(chat_or->reasoning, testing::HasSubstr("explicit reasoning"));
  EXPECT_THAT(chat_or->reasoning, testing::HasSubstr("hidden reason"));
  ASSERT_EQ(chat_or->tool_calls.size(), 1u);
  EXPECT_EQ(chat_or->tool_calls[0].tool_name, "z3ed");
  EXPECT_EQ(chat_or->tool_calls[0].args.at("command"), "sprite-list --limit=5");
  EXPECT_THAT(chat_or->commands,
              testing::Contains("dungeon-describe-room --room=4"));
  EXPECT_THAT(chat_or->commands, testing::Contains("sprite-list --limit=5"));
  EXPECT_EQ(chat_or->parameters.at("prompt_tokens"), "10");
  EXPECT_EQ(chat_or->parameters.at("total_tokens"), "14");
  EXPECT_EQ(chat_or->model, "llama3:8b");
}

TEST(OpenAiCompatibleClientTest, ProbesEachLocalPresetOffline) {
  OpenAiHttpTransport transport = [](const OpenAiHttpRequest& request)
      -> absl::StatusOr<OpenAiHttpResponse> {
    if (request.url.find(":1234") != std::string::npos) {
      return JsonResponse(200, R"({"data":[{"id":"studio-model"}]})");
    }
    if (request.url.find(":11434/api/tags") != std::string::npos) {
      return JsonResponse(200, R"({
        "models": [{
          "name": "llama3:8b",
          "size": 100,
          "details": {
            "family": "llama",
            "parameter_size": "8B",
            "quantization_level": "Q4_K_M"
          }
        }]
      })");
    }
    if (request.url.find(":11434") != std::string::npos) {
      return JsonResponse(200, R"({"data":[{"id":"llama3:8b"}]})");
    }
    if (request.url.find(":8080/props") != std::string::npos) {
      return JsonResponse(
          200, R"({"model_alias":"demo","model_path":"C:/models/demo.gguf"})");
    }
    if (request.url.find(":8080/health") != std::string::npos) {
      return JsonResponse(200, R"({"status":"ok"})");
    }
    if (request.url.find(":8080") != std::string::npos) {
      return JsonResponse(200, R"({"data":[]})");
    }
    return absl::UnavailableError("unexpected url");
  };

  OpenAiCompatibleConfig studio;
  studio.provider = "lm-studio";
  studio.transport = transport;
  auto studio_models = OpenAiCompatibleService(studio).ProbeHealth(50);
  ASSERT_TRUE(studio_models.ok()) << studio_models.status();
  ASSERT_EQ(studio_models->size(), 1u);
  EXPECT_EQ(studio_models->front().name, "studio-model");

  OpenAiCompatibleConfig ollama;
  ollama.provider = kProviderOllama;
  ollama.transport = transport;
  auto ollama_models = OpenAiCompatibleService(ollama).ProbeHealth(50);
  ASSERT_TRUE(ollama_models.ok()) << ollama_models.status();
  ASSERT_EQ(ollama_models->size(), 1u);
  EXPECT_EQ(ollama_models->front().parameter_size, "8B");
  EXPECT_EQ(ollama_models->front().quantization, "Q4_K_M");
  EXPECT_EQ(ollama_models->front().family, "llama");
  EXPECT_EQ(ollama_models->front().size_bytes, 100u);

  OpenAiCompatibleConfig llama;
  llama.provider = kProviderLlamaServer;
  llama.transport = transport;
  auto llama_models = OpenAiCompatibleService(llama).ProbeHealth(50);
  ASSERT_TRUE(llama_models.ok()) << llama_models.status();
  ASSERT_EQ(llama_models->size(), 1u);
  EXPECT_EQ(llama_models->front().name, "demo");
  EXPECT_EQ(OpenAiCompatibleService(llama).GetProviderName(),
            kProviderLlamaCpp);
}

TEST(OpenAiCompatibleClientTest, SendsAuthHeaderAndReportsHttpErrors) {
  std::string seen_url;
  std::string seen_auth;
  std::string seen_body;
  OpenAiCompatibleConfig config;
  config.provider = kProviderOpenAiCompatible;
  config.base_url = "http://127.0.0.1:9/v1/chat/completions/";
  config.model = "custom-model";
  config.api_key = "secret-token";
  config.system_instruction = "Be concise.";
  config.transport = [&](const OpenAiHttpRequest& request)
      -> absl::StatusOr<OpenAiHttpResponse> {
    seen_url = request.url;
    seen_auth = HeaderValue(request, "Authorization");
    seen_body = request.body;
    if (request.body.find("fail-please") != std::string::npos) {
      return JsonResponse(401, R"({"error":{"message":"invalid api key"}})");
    }
    return JsonResponse(
        200,
        R"({"choices":[{"message":{"role":"assistant","content":"ok"}}]})");
  };

  OpenAiCompatibleService service(config);
  auto ok_or = service.GenerateResponse("hello");
  ASSERT_TRUE(ok_or.ok()) << ok_or.status();
  EXPECT_EQ(seen_url, "http://127.0.0.1:9/v1/chat/completions");
  EXPECT_EQ(seen_auth, "Bearer secret-token");
  EXPECT_THAT(seen_body, testing::Not(testing::HasSubstr("secret-token")));
  const json payload = json::parse(seen_body);
  EXPECT_EQ(payload["messages"][0]["content"], "Be concise.");
  EXPECT_EQ(ok_or->text_response, "ok");
  EXPECT_EQ(ok_or->provider, kProviderOpenAiCompatible);
  EXPECT_GE(ok_or->latency_seconds, 0.0);

  auto denied_or = service.GenerateResponse("fail-please");
  EXPECT_FALSE(denied_or.ok());
  EXPECT_EQ(denied_or.status().code(), absl::StatusCode::kUnauthenticated);
  EXPECT_THAT(std::string(denied_or.status().message()),
              testing::HasSubstr("invalid api key"));

  config.transport = [](const OpenAiHttpRequest&) {
    return absl::UnavailableError("connection refused");
  };
  auto down_or = OpenAiCompatibleService(config).GenerateResponse("hello");
  EXPECT_FALSE(down_or.ok());
  EXPECT_THAT(std::string(down_or.status().message()),
              testing::HasSubstr("connection refused"));
}

}  // namespace
}  // namespace yaze::cli
