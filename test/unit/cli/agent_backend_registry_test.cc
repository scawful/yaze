#include "cli/service/ai/agent_backend_registry.h"

#include <atomic>
#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "cli/handlers/agent/agent_backend_commands.h"
#include "cli/service/ai/cli_harness_service.h"
#include "cli/service/ai/provider_ids.h"
#include "cli/service/command_registry.h"
#include "nlohmann/json.hpp"

namespace yaze::cli {
namespace {

using json = nlohmann::json;

class ScopedBackendTransport {
 public:
  explicit ScopedBackendTransport(OpenAiHttpTransport transport) {
    SetAgentBackendTransportForTest(std::move(transport));
  }
  ~ScopedBackendTransport() { SetAgentBackendTransportForTest(nullptr); }
};

OpenAiHttpResponse OkJson(std::string body) {
  OpenAiHttpResponse response;
  response.status_code = 200;
  response.body = std::move(body);
  return response;
}

OpenAiHttpTransport PresetTransport() {
  return [](const OpenAiHttpRequest& request)
             -> absl::StatusOr<OpenAiHttpResponse> {
    if (request.url.find(":1234") != std::string::npos) {
      return OkJson(R"({"data":[{"id":"studio-model"}]})");
    }
    if (request.url.find("/api/tags") != std::string::npos) {
      return OkJson(R"({"models":[{"name":"llama3:8b","details":{
        "family":"llama","parameter_size":"8B","quantization_level":"Q4_K_M"
      },"size":42}]})");
    }
    if (request.url.find(":11434") != std::string::npos &&
        request.method == "GET") {
      return OkJson(R"({"data":[{"id":"llama3:8b"}]})");
    }
    if (request.url.find("/props") != std::string::npos) {
      return OkJson(R"({"model_alias":"cpp-model"})");
    }
    if (request.url.find("/health") != std::string::npos) {
      return OkJson(R"({"status":"ok"})");
    }
    if (request.url.find(":8080") != std::string::npos &&
        request.method == "GET") {
      return OkJson(R"({"data":[]})");
    }
    if (request.method == "POST") {
      return OkJson(
          R"({"model":"llama3:8b","choices":[{"message":{
            "role":"assistant",
            "content":"Inspect the entrance.\nz3ed dungeon-describe-room --room=1",
            "reasoning_content":"room one is a good sample"
          }}],"usage":{"prompt_tokens":3,"completion_tokens":2}})");
    }
    return absl::UnavailableError("down");
  };
}

TEST(AgentBackendRegistryTest, BuildsGenericContextAndCreatesServices) {
  AgentContextSnapshot snapshot;
  snapshot.project_name = "castle-hack";
  snapshot.project_path = "/tmp/castle-hack";
  snapshot.rom_title = "ZELDA3";
  snapshot.rom_path = "/tmp/zelda3.sfc";
  snapshot.active_editor = "overworld";
  snapshot.active_map_id = 0;
  snapshot.active_room_id = -1;
  snapshot.plan_summary = "Inspect the castle approach.";
  const std::string context = BuildAgentPromptContext(snapshot);
  EXPECT_THAT(context, testing::HasSubstr("A Link to the Past"));
  EXPECT_THAT(context, testing::HasSubstr("z3ed"));
  EXPECT_THAT(context, testing::HasSubstr("castle-hack"));
  EXPECT_THAT(context, testing::HasSubstr("Active overworld map: 0"));
  EXPECT_THAT(context, testing::Not(testing::HasSubstr("Active dungeon room")));
  const std::string lower = absl::AsciiStrToLower(context);
  EXPECT_EQ(lower.find("secret"), std::string::npos);

  AgentBackendConfig mock_config;
  mock_config.provider = kProviderMock;
  auto mock_or = CreateAgentService(mock_config);
  ASSERT_TRUE(mock_or.ok()) << mock_or.status();
  EXPECT_EQ((*mock_or)->GetProviderName(), kProviderMock);

  AgentBackendConfig cursor;
  cursor.provider = "cursor";
  auto cursor_or = CreateAgentService(cursor);
  ASSERT_TRUE(cursor_or.ok()) << cursor_or.status();
  EXPECT_EQ((*cursor_or)->GetProviderName(), kProviderCursorAgent);

  ScopedBackendTransport transport(PresetTransport());
  AgentBackendConfig local;
  local.provider = "auto";
  local.endpoint = "http://127.0.0.1:9/v1";
  local.model = "custom-model";
  local.system_instruction = "Be concise.";
  auto local_or = CreateAgentService(local);
  ASSERT_TRUE(local_or.ok()) << local_or.status();
  EXPECT_EQ((*local_or)->GetProviderName(), kProviderOpenAiCompatible);
  auto answer_or = (*local_or)->GenerateResponse("describe room 1");
  ASSERT_TRUE(answer_or.ok()) << answer_or.status();
  EXPECT_THAT(answer_or->commands,
              testing::Contains("dungeon-describe-room --room=1"));
  EXPECT_THAT(answer_or->reasoning, testing::HasSubstr("room one"));

  AgentBackendConfig picked;
  picked.provider = kProviderAuto;
  picked.http_transport = PresetTransport();
  auto picked_or = CreateAgentService(picked);
  ASSERT_TRUE(picked_or.ok()) << picked_or.status();
  EXPECT_EQ((*picked_or)->GetProviderName(), kProviderLmStudio);

  AgentBackendConfig unknown;
  unknown.provider = "gemini";
  auto unknown_or = CreateAgentService(unknown);
  EXPECT_FALSE(unknown_or.ok());
}

TEST(AgentBackendRegistryTest, ProbeListsHarnessesAndLocalServersOffline) {
  std::atomic<int> calls{0};
  ScopedBackendTransport transport([&calls](const OpenAiHttpRequest& request)
                                       -> absl::StatusOr<OpenAiHttpResponse> {
    calls.fetch_add(1, std::memory_order_relaxed);
    return PresetTransport()(request);
  });
  AgentBackendProbeOptions options;
  options.timeout_ms = 50;
  options.custom_endpoint = "http://127.0.0.1:9/v1";
  const std::vector<AgentBackendStatus> statuses = ProbeAgentBackends(options);
  ASSERT_EQ(statuses.size(), 9u);
  EXPECT_EQ(statuses[0].provider_id, kProviderClaudeCode);
  EXPECT_EQ(statuses[0].kind, AgentBackendKind::kCliHarness);
  EXPECT_EQ(statuses[5].provider_id, kProviderLmStudio);
  EXPECT_TRUE(statuses[5].reachable);
  EXPECT_EQ(statuses[5].active_model, "studio-model");
  EXPECT_EQ(statuses[6].provider_id, kProviderOllama);
  EXPECT_EQ(statuses[6].models.front().parameter_size, "8B");
  EXPECT_EQ(statuses[7].provider_id, kProviderLlamaCpp);
  EXPECT_EQ(statuses[7].display_name, "llama.cpp (llama-server)");
  EXPECT_EQ(statuses[7].active_model, "cpp-model");
  EXPECT_EQ(statuses[8].provider_id, kProviderOpenAiCompatible);
  EXPECT_GT(calls.load(), 0);

  options.probe_local = false;
  options.local_transport =
      [](const OpenAiHttpRequest&) -> absl::StatusOr<OpenAiHttpResponse> {
    ADD_FAILURE() << "disabled probe must not call HTTP";
    return absl::FailedPreconditionError("should not be called");
  };
  const std::vector<AgentBackendStatus> idle = ProbeAgentBackends(options);
  ASSERT_EQ(idle.size(), 9u);
  EXPECT_FALSE(idle[5].reachable);
  EXPECT_EQ(idle[5].detail, "not probed");
}

TEST(AgentBackendCommandTest, BackendsAndAskHandlersUseMockTransport) {
  ScopedBackendTransport transport(PresetTransport());

  std::string listed;
  AgentBackendsCommandHandler backends;
  auto list_status = backends.Run({"--format=json", "--timeout-ms=50",
                                   "--custom-url=http://127.0.0.1:9/v1"},
                                  nullptr, &listed);
  ASSERT_TRUE(list_status.ok()) << list_status;
  const json list_body = json::parse(listed, nullptr, false);
  ASSERT_FALSE(list_body.is_discarded());
  EXPECT_EQ(list_body["count"].get<int>(), 9);
  ASSERT_TRUE(list_body["backends"].is_array());
  bool saw_ollama = false;
  for (const json& backend : list_body["backends"]) {
    if (backend["provider_id"] == kProviderOllama) {
      saw_ollama = true;
      EXPECT_EQ(backend["kind"], "local_openai_server");
      EXPECT_TRUE(backend["reachable"].get<bool>());
      ASSERT_TRUE(backend["models"].is_array());
      ASSERT_FALSE(backend["models"].empty());
      EXPECT_EQ(backend["models"][0]["quantization"], "Q4_K_M");
    }
  }
  EXPECT_TRUE(saw_ollama);

  std::string asked;
  auto ask_status = DispatchAgentSubcommand(
      {"ask", "--provider=ollama", "--model=llama3:8b",
       "--prompt=describe room 1", "--system=Be concise.", "--timeout=5",
       "--format=json"},
      &asked);
  ASSERT_TRUE(ask_status.ok()) << ask_status;
  const json ask_body = json::parse(asked, nullptr, false);
  ASSERT_FALSE(ask_body.is_discarded());
  EXPECT_EQ(ask_body["provider"], kProviderOllama);
  EXPECT_EQ(ask_body["model"], "llama3:8b");
  EXPECT_THAT(ask_body["text_response"].get<std::string>(),
              testing::HasSubstr("dungeon-describe-room"));
  EXPECT_THAT(ask_body["reasoning"].get<std::string>(),
              testing::HasSubstr("room one"));
  ASSERT_TRUE(ask_body["commands"].is_array());
  ASSERT_FALSE(ask_body["commands"].empty());
  EXPECT_EQ(ask_body["commands"][0].get<std::string>(),
            "dungeon-describe-room --room=1");
  EXPECT_TRUE(ask_body.contains("latency_seconds"));

  std::string text_out;
  auto text_status = DispatchAgentSubcommand(
      {"backends", "--format=text", "--probe=false"}, &text_out);
  ASSERT_TRUE(text_status.ok()) << text_status;
  EXPECT_THAT(text_out, testing::HasSubstr("LM Studio"));
  EXPECT_THAT(text_out, testing::HasSubstr("not probed"));

  auto missing = DispatchAgentSubcommand(
      {"ask", "--provider=ollama", "--format=json"}, nullptr);
  EXPECT_FALSE(missing.ok());
  EXPECT_THAT(std::string(missing.message()), testing::HasSubstr("--prompt"));
}

TEST(AgentBackendCommandTest, RegistersBackendCommands) {
  RegisterAgentBackendCommands();
  EXPECT_NE(CommandRegistry::Instance().Get("agent-backends"), nullptr);
  EXPECT_NE(CommandRegistry::Instance().Get("agent-ask"), nullptr);
  RegisterAgentBackendCommands();
  EXPECT_NE(CommandRegistry::Instance().Get("agent-backends"), nullptr);
}

TEST(OpenAiStreamingTest, ParsesSseDeltasAndStreamsChunksWithCancellation) {
  EXPECT_FALSE(ParseOpenAiSseDataLine("").has_value());
  EXPECT_FALSE(ParseOpenAiSseDataLine(": keep-alive").has_value());
  const auto done = ParseOpenAiSseDataLine("data: [DONE]");
  ASSERT_TRUE(done.has_value());
  EXPECT_TRUE(done->done);

  const auto content_delta = ParseOpenAiSseDataLine(
      R"(data: {"model":"qwen2.5","choices":[{"delta":{"content":"Room 0x65","reasoning_content":"checking"},"finish_reason":null}]})");
  ASSERT_TRUE(content_delta.has_value());
  EXPECT_EQ(content_delta->model, "qwen2.5");
  EXPECT_EQ(content_delta->content, "Room 0x65");
  EXPECT_EQ(content_delta->reasoning, "checking");
  EXPECT_FALSE(content_delta->done);

  OpenAiCompatibleConfig cfg;
  cfg.provider = kProviderOllama;
  cfg.model = "qwen2.5";
  cfg.base_url = "http://127.0.0.1:11434";
  cfg.transport =
      [](const OpenAiHttpRequest& req) -> absl::StatusOr<OpenAiHttpResponse> {
    const std::string sse =
        "data: "
        "{\"model\":\"qwen2.5\",\"choices\":[{\"delta\":{\"reasoning_content\":"
        "\"trace \"}}]}\n\n"
        "data: "
        "{\"model\":\"qwen2.5\",\"choices\":[{\"delta\":{\"content\":\"Inspect "
        "room 0x65.\\n\"}}]}\n\n"
        "data: "
        "{\"model\":\"qwen2.5\",\"choices\":[{\"delta\":{\"content\":\"```"
        "\\nz3ed dungeon-describe-room --room=0x65\\n```\"}}]}\n\n"
        "data: [DONE]\n\n";
    if (req.on_body_chunk) {
      // Deliver in split chunks across line boundaries to exercise buffering.
      const size_t mid = sse.size() / 2;
      EXPECT_TRUE(req.on_body_chunk(absl::string_view(sse).substr(0, mid)));
      EXPECT_TRUE(req.on_body_chunk(absl::string_view(sse).substr(mid)));
    }
    return OpenAiHttpResponse{.status_code = 200, .body = sse};
  };

  OpenAiCompatibleService service(cfg);
  std::vector<std::string> streamed_chunks;
  std::vector<agent::ChatMessage> history = {
      {.sender = agent::ChatMessage::Sender::kUser,
       .message = "Inspect room 0x65"},
  };
  auto resp_or = service.GenerateResponseStreaming(
      history,
      [&](absl::string_view chunk) { streamed_chunks.emplace_back(chunk); });
  ASSERT_TRUE(resp_or.ok()) << resp_or.status();
  ASSERT_EQ(streamed_chunks.size(), 2u);
  EXPECT_EQ(streamed_chunks[0], "Inspect room 0x65.\n");
  EXPECT_THAT(resp_or->text_response, testing::HasSubstr("room 0x65"));
  EXPECT_EQ(resp_or->reasoning, "trace ");
  ASSERT_FALSE(resp_or->commands.empty());
  EXPECT_EQ(resp_or->commands[0], "dungeon-describe-room --room=0x65");

  // Mid-stream cancellation aborts immediately with CancelledError.
  std::atomic<bool> cancel{false};
  cfg.cancel_requested = &cancel;
  cfg.transport =
      [&](const OpenAiHttpRequest& req) -> absl::StatusOr<OpenAiHttpResponse> {
    if (req.on_body_chunk) {
      const std::string c1 =
          "data: {\"choices\":[{\"delta\":{\"content\":\"part1\"}}]}\n";
      EXPECT_TRUE(req.on_body_chunk(c1));
      cancel.store(true);
      const std::string c2 =
          "data: {\"choices\":[{\"delta\":{\"content\":\"part2\"}}]}\n";
      EXPECT_FALSE(req.on_body_chunk(c2));
    }
    return OpenAiHttpResponse{.status_code = 200, .body = ""};
  };
  OpenAiCompatibleService cancel_service(cfg);
  auto cancelled_or = cancel_service.GenerateResponseStreaming(history, {});
  EXPECT_TRUE(absl::IsCancelled(cancelled_or.status()));
}

TEST(CliHarnessStreamingTest, ExtractsJsonlAndPlainTextStreamLines) {
  EXPECT_EQ(
      ExtractCliHarnessStreamLineText(
          R"({"type":"content_block_delta","delta":{"type":"text_delta","text":"Checking room 0x65"}})"),
      "Checking room 0x65");
  EXPECT_EQ(
      ExtractCliHarnessStreamLineText(
          R"({"type":"item.completed","item":{"type":"agent_message","text":"Map 0x28 exits verified"}})"),
      "Map 0x28 exits verified\n");
  EXPECT_EQ(ExtractCliHarnessStreamLineText(
                R"({"type":"session.started","session_id":"abc"})"),
            "");
  EXPECT_EQ(ExtractCliHarnessStreamLineText("plain output line"),
            "plain output line\n");
}

}  // namespace
}  // namespace yaze::cli
