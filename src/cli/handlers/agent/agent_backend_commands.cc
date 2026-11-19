#include "cli/handlers/agent/agent_backend_commands.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "cli/service/ai/agent_backend_registry.h"
#include "cli/service/command_registry.h"

#if defined(YAZE_WITH_JSON)
#include "nlohmann/json.hpp"
#endif

namespace yaze::cli {
namespace {

absl::StatusOr<int> ReadIntOr(const resources::ArgumentParser& parser,
                              const std::string& name, int fallback) {
  if (!parser.GetString(name).has_value()) {
    return fallback;
  }
  return parser.GetInt(name);
}

bool ReadProbeEnabled(const resources::ArgumentParser& parser) {
  if (parser.HasFlag("no-probe")) {
    return false;
  }
  if (const auto value = parser.GetString("probe"); value.has_value()) {
    const std::string lower = absl::AsciiStrToLower(*value);
    return lower != "0" && lower != "false" && lower != "no" && lower != "off";
  }
  return true;
}

#if defined(YAZE_WITH_JSON)
nlohmann::json ModelsJson(const std::vector<ModelInfo>& models) {
  nlohmann::json array = nlohmann::json::array();
  for (const ModelInfo& model : models) {
    nlohmann::json item;
    item["name"] = model.name;
    item["display_name"] = model.display_name;
    item["provider"] = model.provider;
    item["family"] = model.family;
    item["parameter_size"] = model.parameter_size;
    item["quantization"] = model.quantization;
    item["size_bytes"] = model.size_bytes;
    item["is_local"] = model.is_local;
    array.push_back(std::move(item));
  }
  return array;
}

nlohmann::json StatusJson(const AgentBackendStatus& status) {
  nlohmann::json item;
  item["provider_id"] = status.provider_id;
  item["display_name"] = status.display_name;
  item["kind"] = AgentBackendKindName(status.kind);
  item["available"] = status.available;
  item["reachable"] = status.reachable;
  item["endpoint_or_binary"] = status.endpoint_or_binary;
  item["active_model"] = status.active_model;
  item["detail"] = status.detail;
  item["models"] = ModelsJson(status.models);
  return item;
}
#endif

void WriteBackendText(const AgentBackendStatus& status,
                      resources::OutputFormatter& formatter) {
  formatter.AddRawText(absl::StrFormat(
      "%s [%s] %s available=%s reachable=%s endpoint=%s model=%s detail=%s\n",
      status.display_name, status.provider_id,
      AgentBackendKindName(status.kind), status.available ? "yes" : "no",
      status.reachable ? "yes" : "no", status.endpoint_or_binary,
      status.active_model, status.detail));
}

}  // namespace

resources::CommandHandler::Descriptor AgentBackendsCommandHandler::Describe()
    const {
  Descriptor descriptor;
  descriptor.display_name = "Agent backends";
  descriptor.summary = "List CLI harnesses and local OpenAI-compatible servers";
  return descriptor;
}

absl::Status AgentBackendsCommandHandler::ValidateArgs(
    const resources::ArgumentParser&) {
  return absl::OkStatus();
}

absl::Status AgentBackendsCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto timeout_or = ReadIntOr(parser, "timeout-ms", 400);
  if (!timeout_or.ok()) {
    return timeout_or.status();
  }
  AgentBackendProbeOptions options;
  options.timeout_ms = std::max(*timeout_or, 1);
  options.probe_local = ReadProbeEnabled(parser);
  if (const auto url = parser.GetString("lmstudio-url"); url.has_value()) {
    options.lmstudio_url = *url;
  }
  if (const auto url = parser.GetString("ollama-url"); url.has_value()) {
    options.ollama_url = *url;
  }
  if (const auto url = parser.GetString("llamacpp-url"); url.has_value()) {
    options.llamacpp_url = *url;
  }
  if (const auto url = parser.GetString("custom-url"); url.has_value()) {
    options.custom_endpoint = *url;
  }
  options.local_transport = GetAgentBackendTransportForTest();
  const std::vector<AgentBackendStatus> statuses = ProbeAgentBackends(options);
  formatter.AddField("count", static_cast<int>(statuses.size()));
  if (formatter.IsJson()) {
#if defined(YAZE_WITH_JSON)
    nlohmann::json backends = nlohmann::json::array();
    for (const AgentBackendStatus& status : statuses) {
      backends.push_back(StatusJson(status));
    }
    formatter.AddRawJsonField("backends", backends.dump());
#else
    return absl::FailedPreconditionError("JSON support is not enabled");
#endif
  } else {
    for (const AgentBackendStatus& status : statuses) {
      WriteBackendText(status, formatter);
    }
  }
  return absl::OkStatus();
}

resources::CommandHandler::Descriptor AgentAskCommandHandler::Describe() const {
  Descriptor descriptor;
  descriptor.display_name = "Agent ask";
  descriptor.summary = "Send one prompt to a CLI harness or local server";
  return descriptor;
}

absl::Status AgentAskCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  if (!parser.GetString("provider").has_value()) {
    return absl::InvalidArgumentError("missing required argument: --provider");
  }
  if (!parser.GetString("prompt").has_value()) {
    return absl::InvalidArgumentError("missing required argument: --prompt");
  }
  return absl::OkStatus();
}

absl::Status AgentAskCommandHandler::Execute(
    Rom*, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  auto timeout_or = ReadIntOr(parser, "timeout", 120);
  if (!timeout_or.ok()) {
    return timeout_or.status();
  }
  AgentBackendConfig config;
  config.provider = parser.GetString("provider").value();
  config.model = parser.GetString("model").value_or("");
  config.endpoint = parser.GetString("endpoint").value_or("");
  config.api_key_env = parser.GetString("api-key-env").value_or("");
  config.working_directory = parser.GetString("workdir").value_or("");
  config.system_instruction = parser.GetString("system").value_or("");
  config.timeout_seconds = std::max(*timeout_or, 1);
  config.http_transport = GetAgentBackendTransportForTest();
  auto service_or = CreateAgentService(config);
  if (!service_or.ok()) {
    return service_or.status();
  }
  auto response_or =
      (*service_or)->GenerateResponse(parser.GetString("prompt").value());
  if (!response_or.ok()) {
    return response_or.status();
  }
  const AgentResponse& response = *response_or;
  formatter.AddField("provider", response.provider);
  formatter.AddField("model", response.model);
  formatter.AddField("text_response", response.text_response);
  formatter.AddField("reasoning", response.reasoning);
  if (formatter.IsJson()) {
    formatter.AddRawJsonField(
        "latency_seconds", absl::StrFormat("%.6f", response.latency_seconds));
  } else {
    formatter.AddField("latency_seconds",
                       absl::StrFormat("%.3f", response.latency_seconds));
  }
  formatter.BeginArray("commands");
  for (const std::string& command : response.commands) {
    formatter.AddArrayItem(command);
  }
  formatter.EndArray();
  if (!response.parameters.empty() && formatter.IsJson()) {
#if defined(YAZE_WITH_JSON)
    nlohmann::json usage = nlohmann::json::object();
    for (const auto& [key, value] : response.parameters) {
      usage[key] = value;
    }
    formatter.AddRawJsonField("usage", usage.dump());
#endif
  }
  return absl::OkStatus();
}

void RegisterAgentBackendCommands() {
  CommandRegistry& registry = CommandRegistry::Instance();
  if (registry.Get("agent-backends") == nullptr) {
    auto handler = std::make_unique<AgentBackendsCommandHandler>();
    CommandRegistry::CommandMetadata metadata;
    metadata.name = handler->GetName();
    metadata.category = "agent";
    metadata.description =
        "List CLI harnesses and local OpenAI-compatible servers";
    metadata.usage = handler->GetUsage();
    metadata.available_to_agent = false;
    metadata.requires_rom = false;
    metadata.examples = {"z3ed agent-backends --format=text",
                         "z3ed agent backends --timeout-ms=250"};
    registry.Register(std::move(handler), metadata);
  }
  if (registry.Get("agent-ask") == nullptr) {
    auto handler = std::make_unique<AgentAskCommandHandler>();
    CommandRegistry::CommandMetadata metadata;
    metadata.name = handler->GetName();
    metadata.category = "agent";
    metadata.description = "Send one prompt to a CLI harness or local server";
    metadata.usage = handler->GetUsage();
    metadata.available_to_agent = false;
    metadata.requires_rom = false;
    metadata.examples = {
        "z3ed agent-ask --provider=ollama --model=llama3 --prompt=\"List the "
        "dungeon rooms that use a locked door\"",
        "z3ed agent ask --provider=auto --endpoint=http://127.0.0.1:1234 "
        "--prompt=\"Summarize overworld map 0\""};
    registry.Register(std::move(handler), metadata);
  }
}

absl::Status DispatchAgentSubcommand(const std::vector<std::string>& args,
                                     std::string* captured_output) {
  if (args.empty()) {
    return absl::InvalidArgumentError("usage: z3ed agent backends|ask [flags]");
  }
  const std::string& subcommand = args[0];
  const std::vector<std::string> rest(args.begin() + 1, args.end());
  if (subcommand == "backends" || subcommand == "agent-backends") {
    AgentBackendsCommandHandler handler;
    return handler.Run(rest, nullptr, captured_output);
  }
  if (subcommand == "ask" || subcommand == "agent-ask") {
    AgentAskCommandHandler handler;
    return handler.Run(rest, nullptr, captured_output);
  }
  return absl::NotFoundError(absl::StrCat(
      "unknown agent subcommand: ", subcommand, " (expected backends or ask)"));
}

}  // namespace yaze::cli
