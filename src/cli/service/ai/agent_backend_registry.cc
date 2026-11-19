#include "cli/service/ai/agent_backend_registry.h"

#include <future>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "cli/service/ai/cli_harness_service.h"
#include "cli/service/ai/subprocess_runner.h"

namespace yaze::cli {
namespace {

OpenAiHttpTransport& TestTransport() {
  static OpenAiHttpTransport transport;
  return transport;
}

std::string Brief(absl::string_view text) {
  std::string out(absl::StripAsciiWhitespace(text));
  if (out.size() > 240) {
    out.resize(240);
    out.append("...");
  }
  return out;
}

OpenAiHttpTransport ResolveTransport(const OpenAiHttpTransport& primary) {
  if (primary) {
    return primary;
  }
  return TestTransport();
}

AgentBackendStatus ProbeCli(const CliHarnessProfile& profile) {
  AgentBackendStatus status;
  status.provider_id = profile.provider_id;
  status.display_name = profile.display_name;
  status.kind = AgentBackendKind::kCliHarness;
  status.active_model = profile.default_model;
  status.endpoint_or_binary = profile.binary_name;
  auto binary_or = ResolveCliBinary(profile.binary_name);
  if (!binary_or.ok()) {
    status.detail = Brief(binary_or.status().message());
    return status;
  }
  status.available = true;
  status.reachable = true;
  status.endpoint_or_binary = *binary_or;
  status.models = GetFallbackCliModels(profile.provider_id);
  status.detail = profile.read_only_summary;
  return status;
}

AgentBackendStatus ProbeLocal(absl::string_view provider,
                              absl::string_view url_override, int timeout_ms,
                              bool probe,
                              const OpenAiHttpTransport& transport) {
  const LocalServerPreset preset = GetLocalServerPreset(provider);
  AgentBackendStatus status;
  status.provider_id = preset.provider_id;
  status.display_name = preset.display_name;
  status.kind = AgentBackendKind::kLocalOpenAiServer;
  const std::string configured = url_override.empty()
                                     ? preset.default_base_url
                                     : std::string(url_override);
  status.endpoint_or_binary = NormalizeOpenAiBaseUrl(configured);
  if (status.endpoint_or_binary.empty()) {
    status.endpoint_or_binary = configured;
  }
  if (!probe) {
    status.detail = "not probed";
    return status;
  }
  if (status.endpoint_or_binary.empty() ||
      !absl::StartsWithIgnoreCase(status.endpoint_or_binary, "http://")) {
    status.detail = "base URL is required";
    return status;
  }
  OpenAiCompatibleConfig config;
  config.provider = preset.provider_id;
  config.base_url = status.endpoint_or_binary;
  config.transport = transport;
  OpenAiCompatibleService service(std::move(config));
  auto health_or = service.ProbeHealth(timeout_ms);
  if (!health_or.ok()) {
    status.detail = Brief(health_or.status().message());
    return status;
  }
  status.available = true;
  status.reachable = true;
  status.models = *std::move(health_or);
  if (!status.models.empty()) {
    status.active_model = status.models.front().name;
    status.detail = absl::StrCat(status.models.size(), " models");
  } else {
    status.detail = "reachable, no models reported";
  }
  return status;
}

struct LocalTarget {
  std::string provider;
  std::string url;
};

}  // namespace

void SetAgentBackendTransportForTest(OpenAiHttpTransport transport) {
  TestTransport() = std::move(transport);
}

OpenAiHttpTransport GetAgentBackendTransportForTest() {
  return TestTransport();
}

std::vector<AgentBackendStatus> ProbeAgentBackends(
    const AgentBackendProbeOptions& options) {
  std::vector<AgentBackendStatus> statuses;
  if (options.probe_cli) {
    for (const CliHarnessProfile& profile : ListAllCliHarnessProfiles()) {
      statuses.push_back(ProbeCli(profile));
    }
  }
  const std::vector<LocalTarget> targets = {
      {kProviderLmStudio, options.lmstudio_url},
      {kProviderOllama, options.ollama_url},
      {kProviderLlamaCpp, options.llamacpp_url},
  };
  const OpenAiHttpTransport transport =
      ResolveTransport(options.local_transport);
  std::vector<LocalTarget> scheduled = targets;
  if (!absl::StripAsciiWhitespace(options.custom_endpoint).empty()) {
    scheduled.push_back({kProviderOpenAiCompatible, options.custom_endpoint});
  }
  // Injected transports are tests and must stay on the caller thread. Real
  // HTTP probes run in parallel so a 250ms budget is not multiplied by the
  // number of local servers.
  if (transport) {
    for (const LocalTarget& target : scheduled) {
      statuses.push_back(ProbeLocal(target.provider, target.url,
                                    options.timeout_ms, options.probe_local,
                                    transport));
    }
    return statuses;
  }
  std::vector<std::future<AgentBackendStatus>> local_probes;
  local_probes.reserve(scheduled.size());
  for (const LocalTarget& target : scheduled) {
    local_probes.push_back(std::async(
        std::launch::async,
        [target, timeout = options.timeout_ms, probe = options.probe_local] {
          return ProbeLocal(target.provider, target.url, timeout, probe,
                            OpenAiHttpTransport{});
        }));
  }
  for (auto& probe : local_probes) {
    statuses.push_back(probe.get());
  }
  return statuses;
}

absl::StatusOr<std::unique_ptr<AIService>> CreateAgentService(
    const AgentBackendConfig& config) {
  const std::string requested =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(config.provider));
  if (requested.empty()) {
    return absl::InvalidArgumentError("agent provider is required");
  }
  if (requested == kProviderMock) {
    return std::unique_ptr<AIService>(std::make_unique<MockAIService>());
  }

  const std::string cli_id = NormalizeCliHarnessProviderId(requested);
  const std::string local_id = NormalizeOpenAiServerProviderId(requested);
  const bool wants_auto = requested == kProviderAuto;
  if (!wants_auto && GetCliHarnessProfile(cli_id).ok()) {
    CliHarnessConfig harness;
    harness.provider = cli_id;
    harness.model = config.model;
    harness.working_directory = config.working_directory;
    harness.binary_override = config.binary_override;
    harness.system_instruction = config.system_instruction;
    harness.timeout_seconds = config.timeout_seconds;
    harness.cancel_requested = config.cancel_requested;
    return std::unique_ptr<AIService>(
        std::make_unique<CliHarnessService>(std::move(harness)));
  }
  if (!wants_auto && IsLocalOpenAiServerProvider(local_id)) {
    OpenAiCompatibleConfig local;
    local.provider = local_id;
    local.model = config.model;
    local.base_url = config.endpoint;
    local.api_key = config.api_key;
    local.api_key_env = config.api_key_env;
    local.system_instruction = config.system_instruction;
    local.temperature = config.temperature;
    local.top_p = config.top_p;
    local.max_tokens = config.max_tokens;
    local.timeout_seconds = config.timeout_seconds;
    local.cancel_requested = config.cancel_requested;
    local.transport = ResolveTransport(config.http_transport);
    return std::unique_ptr<AIService>(
        std::make_unique<OpenAiCompatibleService>(std::move(local)));
  }
  if (!wants_auto) {
    return absl::InvalidArgumentError(
        absl::StrCat("unknown agent provider: ", config.provider));
  }

  if (!absl::StripAsciiWhitespace(config.endpoint).empty()) {
    AgentBackendConfig pinned = config;
    pinned.provider = kProviderOpenAiCompatible;
    return CreateAgentService(pinned);
  }

  AgentBackendProbeOptions probe;
  probe.timeout_ms = 400;
  probe.local_transport = ResolveTransport(config.http_transport);
  const std::vector<AgentBackendStatus> statuses = ProbeAgentBackends(probe);
  const AgentBackendStatus* selected = nullptr;
  for (const AgentBackendStatus& status : statuses) {
    if (status.kind == AgentBackendKind::kLocalOpenAiServer &&
        status.reachable) {
      selected = &status;
      break;
    }
  }
  if (selected == nullptr) {
    for (const AgentBackendStatus& status : statuses) {
      if (status.kind == AgentBackendKind::kCliHarness && status.available) {
        selected = &status;
        break;
      }
    }
  }
  if (selected == nullptr) {
    return absl::FailedPreconditionError(
        "no CLI harness or local OpenAI-compatible server is available");
  }
  AgentBackendConfig pinned = config;
  pinned.provider = selected->provider_id;
  if (pinned.model.empty()) {
    pinned.model = selected->active_model;
  }
  if (pinned.endpoint.empty() &&
      selected->kind == AgentBackendKind::kLocalOpenAiServer) {
    pinned.endpoint = selected->endpoint_or_binary;
  }
  return CreateAgentService(pinned);
}

std::string BuildAgentPromptContext(const AgentContextSnapshot& snapshot) {
  std::string out =
      "You are a ROM-hacking assistant for The Legend of Zelda: A Link to the "
      "Past, working through the yaze editor and the z3ed CLI. Inspect "
      "overworld maps, dungeon rooms, sprites, palettes, and messages. Prefer "
      "read-only checks. When a change is appropriate, propose explicit z3ed "
      "commands for the user to review. Stay inside the context below.\n";
  auto add = [&out](absl::string_view label, absl::string_view value) {
    const absl::string_view trimmed = absl::StripAsciiWhitespace(value);
    if (!trimmed.empty()) {
      absl::StrAppend(&out, label, ": ", trimmed, "\n");
    }
  };
  add("Project", snapshot.project_name);
  add("Project path", snapshot.project_path);
  add("ROM", snapshot.rom_title);
  add("ROM path", snapshot.rom_path);
  add("Active editor", snapshot.active_editor);
  if (snapshot.active_map_id >= 0) {
    absl::StrAppend(&out, "Active overworld map: ", snapshot.active_map_id,
                    "\n");
  }
  if (snapshot.active_room_id >= 0) {
    absl::StrAppend(&out, "Active dungeon room: ", snapshot.active_room_id,
                    "\n");
  }
  add("Plan", snapshot.plan_summary);
  add("Context", snapshot.extra_context);
  return out;
}

}  // namespace yaze::cli
