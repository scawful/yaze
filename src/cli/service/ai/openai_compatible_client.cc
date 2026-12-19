#include "cli/service/ai/openai_compatible_client.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "rom/rom.h"

#if defined(YAZE_WITH_JSON)
#include "nlohmann/json.hpp"
#endif

#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include "httplib.h"
#ifdef ERROR
#undef ERROR
#endif
#endif

namespace yaze::cli {
namespace {

bool EndsWithIgnoreCase(absl::string_view value, absl::string_view suffix) {
  if (value.size() < suffix.size()) {
    return false;
  }
  return absl::EqualsIgnoreCase(value.substr(value.size() - suffix.size()),
                                suffix);
}

std::string JoinUrl(std::string base, absl::string_view path) {
  while (!base.empty() && base.back() == '/') {
    base.pop_back();
  }
  if (path.empty()) {
    return base;
  }
  if (path.front() != '/') {
    return absl::StrCat(base, "/", path);
  }
  return absl::StrCat(base, path);
}

std::string BriefText(absl::string_view text) {
  std::string out(absl::StripAsciiWhitespace(text));
  if (out.size() > 240) {
    out.resize(240);
    out.append("...");
  }
  return out;
}

void AddCommand(std::vector<std::string>* commands, std::string command) {
  command = std::string(absl::StripAsciiWhitespace(command));
  if (absl::StartsWith(command, "z3ed ")) {
    command = std::string(absl::StripAsciiWhitespace(command.substr(5)));
  }
  if (command.empty()) {
    return;
  }
  if (std::find(commands->begin(), commands->end(), command) !=
      commands->end()) {
    return;
  }
  commands->push_back(std::move(command));
}

std::string StripThinkBlocks(std::string* text) {
  if (text == nullptr) {
    return "";
  }
  std::string thoughts;
  std::string kept;
  size_t cursor = 0;
  while (cursor < text->size()) {
    const size_t start = text->find("<think>", cursor);
    if (start == std::string::npos) {
      kept.append(text->substr(cursor));
      break;
    }
    kept.append(text->substr(cursor, start - cursor));
    const size_t inner = start + 7;
    const size_t end = text->find("</think>", inner);
    if (end == std::string::npos) {
      if (!thoughts.empty()) {
        thoughts.push_back('\n');
      }
      thoughts.append(text->substr(inner));
      break;
    }
    if (!thoughts.empty()) {
      thoughts.push_back('\n');
    }
    thoughts.append(text->substr(inner, end - inner));
    cursor = end + 8;
  }
  *text = std::string(absl::StripAsciiWhitespace(kept));
  return std::string(absl::StripAsciiWhitespace(thoughts));
}

#if defined(YAZE_WITH_JSON)
using json = nlohmann::json;

std::string JsonErrorMessage(const json& body) {
  if (!body.is_object() || !body.contains("error")) {
    return "";
  }
  const json& error = body["error"];
  if (error.is_string()) {
    return error.get<std::string>();
  }
  if (error.is_object()) {
    if (error.contains("message") && error["message"].is_string()) {
      return error["message"].get<std::string>();
    }
    return error.dump();
  }
  return "";
}

absl::Status HttpStatusError(const OpenAiHttpResponse& response) {
  json parsed = json::parse(response.body, nullptr, false);
  std::string message;
  if (!parsed.is_discarded()) {
    message = JsonErrorMessage(parsed);
  }
  if (message.empty()) {
    message = BriefText(response.body);
  }
  const std::string prefix = absl::StrCat("HTTP ", response.status_code);
  if (response.status_code == 401 || response.status_code == 403) {
    return absl::UnauthenticatedError(
        message.empty() ? prefix : absl::StrCat(prefix, ": ", message));
  }
  return absl::InternalError(
      message.empty() ? prefix : absl::StrCat(prefix, ": ", message));
}

std::string ContentToString(const json& content) {
  if (content.is_string()) {
    return content.get<std::string>();
  }
  if (content.is_null() || content.is_discarded()) {
    return "";
  }
  if (content.is_array()) {
    std::string out;
    for (const json& part : content) {
      if (part.is_string()) {
        absl::StrAppend(&out, part.get<std::string>());
      } else if (part.is_object() && part.contains("text") &&
                 part["text"].is_string()) {
        absl::StrAppend(&out, part["text"].get<std::string>());
      }
    }
    return out;
  }
  if (content.is_object() && content.contains("text") &&
      content["text"].is_string()) {
    return content["text"].get<std::string>();
  }
  return "";
}

void ReadUsage(const json& usage, AgentResponse* response) {
  if (!usage.is_object() || response == nullptr) {
    return;
  }
  for (const auto& [key, value] : usage.items()) {
    if (value.is_number_integer()) {
      response->parameters[key] = absl::StrCat(value.get<int64_t>());
    } else if (value.is_number_unsigned()) {
      response->parameters[key] = absl::StrCat(value.get<uint64_t>());
    } else if (value.is_number_float()) {
      response->parameters[key] = absl::StrFormat("%g", value.get<double>());
    } else if (value.is_string()) {
      response->parameters[key] = value.get<std::string>();
    }
  }
}

uint64_t ReadSizeBytes(const json& value) {
  if (value.is_number_unsigned()) {
    return value.get<uint64_t>();
  }
  if (value.is_number_integer() && value.get<int64_t>() > 0) {
    return static_cast<uint64_t>(value.get<int64_t>());
  }
  return 0;
}

ModelInfo ModelFromOpenAiObject(const json& item, absl::string_view provider) {
  ModelInfo info;
  info.provider = std::string(provider);
  info.is_local = true;
  if (item.contains("id") && item["id"].is_string()) {
    info.name = item["id"].get<std::string>();
  } else if (item.contains("name") && item["name"].is_string()) {
    info.name = item["name"].get<std::string>();
  }
  info.display_name = info.name;
  if (item.contains("owned_by") && item["owned_by"].is_string()) {
    info.description = item["owned_by"].get<std::string>();
  }
  return info;
}

void ApplyOllamaDetails(const json& item, ModelInfo* info) {
  if (info == nullptr || !item.is_object()) {
    return;
  }
  if (item.contains("size")) {
    const uint64_t size = ReadSizeBytes(item["size"]);
    if (size > 0) {
      info->size_bytes = size;
    }
  }
  if (!item.contains("details") || !item["details"].is_object()) {
    return;
  }
  const json& details = item["details"];
  if (details.contains("parameter_size") &&
      details["parameter_size"].is_string()) {
    info->parameter_size = details["parameter_size"].get<std::string>();
  }
  if (details.contains("quantization_level") &&
      details["quantization_level"].is_string()) {
    info->quantization = details["quantization_level"].get<std::string>();
  }
  if (details.contains("family") && details["family"].is_string()) {
    info->family = details["family"].get<std::string>();
  }
}

void EnrichFromTags(std::vector<ModelInfo>* models,
                    const std::vector<ModelInfo>& tags) {
  for (ModelInfo& model : *models) {
    for (const ModelInfo& tag : tags) {
      if (model.name != tag.name) {
        continue;
      }
      if (!tag.parameter_size.empty()) {
        model.parameter_size = tag.parameter_size;
      }
      if (!tag.quantization.empty()) {
        model.quantization = tag.quantization;
      }
      if (!tag.family.empty()) {
        model.family = tag.family;
      }
      if (tag.size_bytes > 0) {
        model.size_bytes = tag.size_bytes;
      }
    }
  }
}

void FlattenToolArguments(const json& arguments, ToolCall* call,
                          std::vector<std::string>* commands) {
  if (call == nullptr) {
    return;
  }
  json object = arguments;
  if (arguments.is_string()) {
    const std::string raw = arguments.get<std::string>();
    object = json::parse(raw, nullptr, false);
    if (object.is_discarded() || !object.is_object()) {
      if (call->tool_name == "z3ed" || absl::StartsWith(raw, "z3ed ")) {
        AddCommand(commands, raw);
      }
      if (!raw.empty()) {
        call->args["arguments"] = raw;
      }
      return;
    }
  }
  if (!object.is_object()) {
    return;
  }
  for (const auto& [key, value] : object.items()) {
    if (value.is_string()) {
      call->args[key] = value.get<std::string>();
    } else if (!value.is_null()) {
      call->args[key] = value.dump();
    }
  }
  if (call->args.count("command") != 0) {
    AddCommand(commands, call->args["command"]);
  }
}

void ExtractCommandsFromText(const std::string& text,
                             std::vector<std::string>* commands) {
  std::string trimmed(absl::StripAsciiWhitespace(text));
  if (absl::StartsWith(trimmed, "```json")) {
    trimmed = trimmed.substr(7);
  } else if (absl::StartsWith(trimmed, "```")) {
    trimmed = trimmed.substr(3);
  }
  if (absl::EndsWith(trimmed, "```")) {
    trimmed.resize(trimmed.size() - 3);
  }
  trimmed = std::string(absl::StripAsciiWhitespace(trimmed));
  json parsed = json::parse(trimmed, nullptr, false);
  if (!parsed.is_discarded() && parsed.is_object() &&
      parsed.contains("commands") && parsed["commands"].is_array()) {
    for (const json& command : parsed["commands"]) {
      if (command.is_string()) {
        AddCommand(commands, command.get<std::string>());
      }
    }
    return;
  }
  for (absl::string_view line : absl::StrSplit(text, '\n')) {
    const std::string row(absl::StripAsciiWhitespace(line));
    const size_t command_at = row.find("z3ed ");
    if (command_at != std::string::npos) {
      AddCommand(commands, row.substr(command_at));
    }
  }
}

std::string BaseName(absl::string_view path) {
  const size_t slash = path.find_last_of("/\\");
  if (slash == absl::string_view::npos) {
    return std::string(path);
  }
  return std::string(path.substr(slash + 1));
}

std::vector<ModelInfo> ModelsFromProps(const json& body,
                                       absl::string_view provider) {
  std::vector<ModelInfo> models;
  if (!body.is_object()) {
    return models;
  }
  ModelInfo info;
  info.provider = std::string(provider);
  info.is_local = true;
  if (body.contains("model") && body["model"].is_string()) {
    info.name = body["model"].get<std::string>();
  }
  if (body.contains("model_alias") && body["model_alias"].is_string()) {
    const std::string alias = body["model_alias"].get<std::string>();
    if (!alias.empty()) {
      info.display_name = alias;
      if (info.name.empty() || info.name.find('/') != std::string::npos ||
          info.name.find('\\') != std::string::npos) {
        info.name = alias;
      }
    }
  }
  if (info.name.empty() && body.contains("model_path") &&
      body["model_path"].is_string()) {
    info.name = BaseName(body["model_path"].get<std::string>());
  }
  if (info.display_name.empty()) {
    info.display_name = info.name;
  }
  if (!info.name.empty()) {
    models.push_back(std::move(info));
  }
  return models;
}

struct ParsedHttpUrl {
  std::string host;
  int port = 80;
  std::string path = "/";
};

absl::StatusOr<ParsedHttpUrl> ParseHttpUrl(absl::string_view url) {
  const std::string raw(absl::StripAsciiWhitespace(url));
  if (!absl::StartsWithIgnoreCase(raw, "http://")) {
    return absl::InvalidArgumentError(
        "local OpenAI-compatible endpoints must use http://");
  }
  const std::string rest = raw.substr(7);
  const size_t slash = rest.find('/');
  const std::string hostport =
      slash == std::string::npos ? rest : rest.substr(0, slash);
  ParsedHttpUrl parsed;
  parsed.path = slash == std::string::npos ? "/" : rest.substr(slash);
  if (hostport.empty()) {
    return absl::InvalidArgumentError("missing host in endpoint URL");
  }
  if (hostport.front() == '[') {
    const size_t end = hostport.find(']');
    if (end == std::string::npos) {
      return absl::InvalidArgumentError("invalid IPv6 endpoint host");
    }
    parsed.host = hostport.substr(1, end - 1);
    if (end + 1 < hostport.size() && hostport[end + 1] == ':') {
      int port = 0;
      if (!absl::SimpleAtoi(hostport.substr(end + 2), &port) || port <= 0) {
        return absl::InvalidArgumentError("invalid endpoint port");
      }
      parsed.port = port;
    }
  } else {
    const size_t colon = hostport.rfind(':');
    if (colon != std::string::npos) {
      parsed.host = hostport.substr(0, colon);
      int port = 0;
      if (!absl::SimpleAtoi(hostport.substr(colon + 1), &port) || port <= 0) {
        return absl::InvalidArgumentError("invalid endpoint port");
      }
      parsed.port = port;
    } else {
      parsed.host = hostport;
    }
  }
  if (parsed.host.empty()) {
    return absl::InvalidArgumentError("missing host in endpoint URL");
  }
  return parsed;
}
#endif  // YAZE_WITH_JSON

absl::StatusOr<OpenAiHttpResponse> DefaultOpenAiHttp(
    const OpenAiHttpRequest& request) {
#if defined(YAZE_WITH_JSON) && !defined(__EMSCRIPTEN__)
  try {
    auto parsed_or = ParseHttpUrl(request.url);
    if (!parsed_or.ok()) {
      return parsed_or.status();
    }
    const ParsedHttpUrl& parsed = *parsed_or;
    httplib::Client client(parsed.host, parsed.port);
    const int timeout_ms = std::max(request.timeout_ms, 1);
    client.set_connection_timeout(timeout_ms / 1000,
                                  (timeout_ms % 1000) * 1000);
    client.set_read_timeout(timeout_ms / 1000, (timeout_ms % 1000) * 1000);
    client.set_write_timeout(timeout_ms / 1000, (timeout_ms % 1000) * 1000);
    httplib::Headers headers;
    for (const auto& [key, value] : request.headers) {
      headers.emplace(key, value);
    }
    httplib::Result result;
    std::string streamed_body;
    if (absl::EqualsIgnoreCase(request.method, "POST")) {
      if (request.on_body_chunk) {
        result = client.Post(
            parsed.path, headers, request.body, "application/json",
            [&](const char* data, size_t len) -> bool {
              if (streamed_body.size() < 4 * 1024 * 1024) {
                streamed_body.append(data, len);
              }
              return request.on_body_chunk(absl::string_view(data, len));
            });
      } else {
        result =
            client.Post(parsed.path, headers, request.body, "application/json");
      }
    } else {
      result = client.Get(parsed.path, headers);
    }
    if (!result) {
      return absl::UnavailableError(
          absl::StrCat("connection failed: ", request.url));
    }
    OpenAiHttpResponse response;
    response.status_code = result->status;
    response.body =
        request.on_body_chunk ? std::move(streamed_body) : result->body;
    return response;
  } catch (const std::exception& ex) {
    return absl::UnavailableError(ex.what());
  }
#else
  (void)request;
  return absl::UnavailableError(
      "OpenAI-compatible HTTP transport is unavailable in this build");
#endif
}

}  // namespace

std::string NormalizeOpenAiServerProviderId(absl::string_view provider) {
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(provider));
  if (lower == kProviderLmStudio || lower == kProviderLmStudioDashed) {
    return kProviderLmStudio;
  }
  if (lower == kProviderOllama) {
    return kProviderOllama;
  }
  if (lower == kProviderLlamaCpp || lower == kProviderLlamaServer) {
    return kProviderLlamaCpp;
  }
  if (lower == kProviderOpenAiCompatible || lower == kProviderCustomOpenAi) {
    return kProviderOpenAiCompatible;
  }
  return lower;
}

std::string NormalizeOpenAiBaseUrl(absl::string_view url) {
  std::string out(absl::StripAsciiWhitespace(url));
  auto strip_slashes = [](std::string* value) {
    while (!value->empty() && value->back() == '/') {
      value->pop_back();
    }
  };
  strip_slashes(&out);
  if (EndsWithIgnoreCase(out, "/v1/chat/completions")) {
    out.resize(out.size() - std::string("/v1/chat/completions").size());
    strip_slashes(&out);
  }
  if (EndsWithIgnoreCase(out, "/v1")) {
    out.resize(out.size() - 3);
    strip_slashes(&out);
  }
  return out;
}

LocalServerPreset GetLocalServerPreset(absl::string_view provider) {
  const std::string id = NormalizeOpenAiServerProviderId(provider);
  LocalServerPreset preset;
  preset.provider_id = id;
  if (id == kProviderLmStudio) {
    preset.display_name = "LM Studio";
    preset.default_base_url = "http://127.0.0.1:1234";
    return preset;
  }
  if (id == kProviderOllama) {
    preset.display_name = "Ollama";
    preset.default_base_url = "http://127.0.0.1:11434";
    preset.tags_path = "/api/tags";
    return preset;
  }
  if (id == kProviderLlamaCpp) {
    preset.display_name = "llama.cpp (llama-server)";
    preset.default_base_url = "http://127.0.0.1:8080";
    preset.health_path = "/health";
    preset.props_path = "/props";
    return preset;
  }
  preset.provider_id = kProviderOpenAiCompatible;
  preset.display_name = "OpenAI-compatible";
  return preset;
}

std::string BuildOpenAiChatRequestJson(const OpenAiChatRequest& request) {
#if !defined(YAZE_WITH_JSON)
  (void)request;
  return "{}";
#else
  json payload = json::object();
  payload["model"] = request.model;
  json messages = json::array();
  if (!absl::StripAsciiWhitespace(request.system_instruction).empty()) {
    messages.push_back({{"role", "system"},
                        {"content", std::string(absl::StripAsciiWhitespace(
                                        request.system_instruction))}});
  }
  for (const agent::ChatMessage& message : request.messages) {
    const char* role = message.sender == agent::ChatMessage::Sender::kUser
                           ? "user"
                           : "assistant";
    messages.push_back({{"role", role}, {"content", message.message}});
  }
  payload["messages"] = std::move(messages);
  payload["temperature"] = request.temperature;
  payload["top_p"] = request.top_p;
  if (request.max_tokens > 0) {
    payload["max_tokens"] = request.max_tokens;
  }
  if (request.stream) {
    payload["stream"] = true;
  }
  return payload.dump();
#endif
}

absl::StatusOr<std::vector<ModelInfo>> ParseOpenAiModelsResponse(
    absl::string_view body, absl::string_view provider) {
#if !defined(YAZE_WITH_JSON)
  (void)body;
  (void)provider;
  return absl::FailedPreconditionError("JSON support is not enabled");
#else
  json parsed = json::parse(body, nullptr, false);
  if (parsed.is_discarded()) {
    return absl::InvalidArgumentError("model list is not JSON");
  }
  const json* items = nullptr;
  if (parsed.is_array()) {
    items = &parsed;
  } else if (parsed.is_object()) {
    if (parsed.contains("data") && parsed["data"].is_array()) {
      items = &parsed["data"];
    } else if (parsed.contains("models") && parsed["models"].is_array()) {
      items = &parsed["models"];
    }
  }
  std::vector<ModelInfo> models;
  if (items == nullptr) {
    return models;
  }
  for (const json& item : *items) {
    if (!item.is_object() && !item.is_string()) {
      continue;
    }
    ModelInfo info = item.is_string()
                         ? ModelInfo{.name = item.get<std::string>(),
                                     .provider = std::string(provider),
                                     .is_local = true}
                         : ModelFromOpenAiObject(item, provider);
    if (item.is_string()) {
      info.display_name = info.name;
    }
    if (!info.name.empty()) {
      models.push_back(std::move(info));
    }
  }
  return models;
#endif
}

absl::StatusOr<std::vector<ModelInfo>> ParseOllamaTagsResponse(
    absl::string_view body) {
#if !defined(YAZE_WITH_JSON)
  (void)body;
  return absl::FailedPreconditionError("JSON support is not enabled");
#else
  json parsed = json::parse(body, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object() ||
      !parsed.contains("models") || !parsed["models"].is_array()) {
    return absl::InvalidArgumentError(
        "Ollama tags response is not a model list");
  }
  std::vector<ModelInfo> models;
  for (const json& item : parsed["models"]) {
    if (!item.is_object()) {
      continue;
    }
    ModelInfo info;
    info.provider = kProviderOllama;
    info.is_local = true;
    if (item.contains("name") && item["name"].is_string()) {
      info.name = item["name"].get<std::string>();
    } else if (item.contains("model") && item["model"].is_string()) {
      info.name = item["model"].get<std::string>();
    }
    info.display_name = info.name;
    ApplyOllamaDetails(item, &info);
    if (!info.name.empty()) {
      models.push_back(std::move(info));
    }
  }
  return models;
#endif
}

absl::StatusOr<AgentResponse> ParseOpenAiChatResponse(
    absl::string_view body, absl::string_view provider,
    absl::string_view model) {
#if !defined(YAZE_WITH_JSON)
  (void)body;
  (void)provider;
  (void)model;
  return absl::FailedPreconditionError("JSON support is not enabled");
#else
  json parsed = json::parse(body, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    return absl::InvalidArgumentError("chat response is not a JSON object");
  }
  const bool has_choices = parsed.contains("choices") &&
                           parsed["choices"].is_array() &&
                           !parsed["choices"].empty();
  if (!has_choices) {
    const std::string message = JsonErrorMessage(parsed);
    return absl::InternalError(message.empty() ? "chat response has no choices"
                                               : message);
  }
  const json& choice = parsed["choices"][0];
  const json message = choice.is_object() && choice.contains("message")
                           ? choice["message"]
                           : json::object();
  AgentResponse response;
  response.provider = std::string(provider);
  response.model = std::string(model);
  if (parsed.contains("model") && parsed["model"].is_string()) {
    response.model = parsed["model"].get<std::string>();
  }
  response.text_response =
      message.is_object() ? ContentToString(message.value("content", json()))
                          : "";
  if (message.is_object() && message.contains("reasoning_content") &&
      message["reasoning_content"].is_string()) {
    response.reasoning = message["reasoning_content"].get<std::string>();
  } else if (message.is_object() && message.contains("reasoning") &&
             message["reasoning"].is_string()) {
    response.reasoning = message["reasoning"].get<std::string>();
  } else if (choice.is_object() && choice.contains("reasoning_content") &&
             choice["reasoning_content"].is_string()) {
    response.reasoning = choice["reasoning_content"].get<std::string>();
  }
  const std::string thoughts = StripThinkBlocks(&response.text_response);
  if (!thoughts.empty() && !absl::StrContains(response.reasoning, thoughts)) {
    if (!response.reasoning.empty()) {
      response.reasoning.push_back('\n');
    }
    response.reasoning.append(thoughts);
  }
  if (message.is_object() && message.contains("tool_calls") &&
      message["tool_calls"].is_array()) {
    for (const json& tool : message["tool_calls"]) {
      if (!tool.is_object()) {
        continue;
      }
      ToolCall call;
      const json function =
          tool.contains("function") && tool["function"].is_object()
              ? tool["function"]
              : json::object();
      if (function.contains("name") && function["name"].is_string()) {
        call.tool_name = function["name"].get<std::string>();
      } else if (tool.contains("name") && tool["name"].is_string()) {
        call.tool_name = tool["name"].get<std::string>();
      }
      if (call.tool_name.empty()) {
        continue;
      }
      if (function.contains("arguments")) {
        FlattenToolArguments(function["arguments"], &call, &response.commands);
      }
      response.tool_calls.push_back(std::move(call));
    }
  }
  ExtractCommandsFromText(response.text_response, &response.commands);
  if (parsed.contains("usage")) {
    ReadUsage(parsed["usage"], &response);
  }
  return response;
#endif
}

std::optional<OpenAiSseDelta> ParseOpenAiSseDataLine(absl::string_view line) {
#if !defined(YAZE_WITH_JSON)
  (void)line;
  return std::nullopt;
#else
  const absl::string_view trimmed = absl::StripAsciiWhitespace(line);
  if (trimmed.empty() || trimmed.front() == ':') {
    return std::nullopt;
  }
  if (!absl::StartsWith(trimmed, "data:")) {
    return std::nullopt;
  }
  const absl::string_view payload =
      absl::StripAsciiWhitespace(trimmed.substr(5));
  if (payload.empty()) {
    return std::nullopt;
  }
  if (payload == "[DONE]") {
    OpenAiSseDelta done_delta;
    done_delta.done = true;
    return done_delta;
  }
  json parsed = json::parse(payload, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object()) {
    return std::nullopt;
  }
  OpenAiSseDelta out;
  if (parsed.contains("model") && parsed["model"].is_string()) {
    out.model = parsed["model"].get<std::string>();
  }
  if (parsed.contains("choices") && parsed["choices"].is_array() &&
      !parsed["choices"].empty() && parsed["choices"][0].is_object()) {
    const json& choice = parsed["choices"][0];
    if (choice.contains("delta") && choice["delta"].is_object()) {
      const json& delta = choice["delta"];
      if (delta.contains("content") && delta["content"].is_string()) {
        out.content = delta["content"].get<std::string>();
      }
      if (delta.contains("reasoning_content") &&
          delta["reasoning_content"].is_string()) {
        out.reasoning = delta["reasoning_content"].get<std::string>();
      } else if (delta.contains("reasoning") &&
                 delta["reasoning"].is_string()) {
        out.reasoning = delta["reasoning"].get<std::string>();
      }
    }
    if (choice.contains("finish_reason") &&
        choice["finish_reason"].is_string() &&
        !choice["finish_reason"].get<std::string>().empty()) {
      out.done = true;
    }
  }
  return out;
#endif
}

OpenAiCompatibleService::OpenAiCompatibleService(OpenAiCompatibleConfig config)
    : config_(std::move(config)),
      preset_(GetLocalServerPreset(config_.provider)) {
  config_.provider = preset_.provider_id;
}

void OpenAiCompatibleService::SetRomContext(Rom* rom) {
  rom_context_summary_.clear();
  if (rom == nullptr || !rom->is_loaded()) {
    return;
  }
  rom_context_summary_ = absl::StrCat(
      "ROM context: title=", rom->title(), "; file=", rom->filename(),
      "; size=", absl::StrFormat("%lu", rom->size()), " bytes");
}

std::string OpenAiCompatibleService::GetProviderName() const {
  return config_.provider;
}

std::string OpenAiCompatibleService::EffectiveBaseUrl() const {
  std::string base = NormalizeOpenAiBaseUrl(
      config_.base_url.empty() ? preset_.default_base_url : config_.base_url);
  if (base.empty()) {
    base = NormalizeOpenAiBaseUrl(preset_.default_base_url);
  }
  return base;
}

std::string OpenAiCompatibleService::ResolveApiKey() const {
  if (!config_.api_key.empty()) {
    return config_.api_key;
  }
  if (config_.api_key_env.empty()) {
    return "";
  }
  const char* value = std::getenv(config_.api_key_env.c_str());
  return value == nullptr ? "" : std::string(value);
}

absl::StatusOr<OpenAiHttpResponse> OpenAiCompatibleService::Send(
    const OpenAiHttpRequest& request) {
  if (config_.cancel_requested != nullptr &&
      config_.cancel_requested->load(std::memory_order_relaxed)) {
    return absl::CancelledError("agent request cancelled");
  }
  OpenAiHttpTransport transport =
      config_.transport ? config_.transport : DefaultOpenAiHttp;
  return transport(request);
}

absl::StatusOr<std::vector<ModelInfo>> OpenAiCompatibleService::ProbeHealth(
    int timeout_ms) {
  const std::string base = EffectiveBaseUrl();
  if (base.empty()) {
    return absl::InvalidArgumentError(
        "OpenAI-compatible provider requires a base URL");
  }
  const std::string api_key = ResolveApiKey();
  auto get = [&](absl::string_view path) -> absl::StatusOr<OpenAiHttpResponse> {
    OpenAiHttpRequest request;
    request.method = "GET";
    request.url = JoinUrl(base, path);
    request.timeout_ms = std::max(timeout_ms, 1);
    request.headers.emplace_back("Accept", "application/json");
    if (!api_key.empty()) {
      request.headers.emplace_back("Authorization",
                                   absl::StrCat("Bearer ", api_key));
    }
    return Send(request);
  };

  std::vector<ModelInfo> models;
  bool confirmed = false;
  absl::Status failure = absl::UnavailableError("server probe failed");
  auto models_or = get(preset_.models_path);
  if (!models_or.ok()) {
    failure = models_or.status();
  } else if (models_or->status_code < 200 || models_or->status_code >= 300) {
    failure = HttpStatusError(*models_or);
  } else {
    auto parsed_or =
        ParseOpenAiModelsResponse(models_or->body, config_.provider);
    if (!parsed_or.ok()) {
      failure = parsed_or.status();
    } else {
      models = *std::move(parsed_or);
      confirmed = true;
    }
  }

  if (!preset_.tags_path.empty()) {
    auto tags_or = get(preset_.tags_path);
    if (tags_or.ok() && tags_or->status_code >= 200 &&
        tags_or->status_code < 300) {
      auto parsed_or = ParseOllamaTagsResponse(tags_or->body);
      if (parsed_or.ok()) {
        if (models.empty()) {
          models = *std::move(parsed_or);
        } else {
          EnrichFromTags(&models, *parsed_or);
        }
        confirmed = true;
      }
    } else if (!confirmed && tags_or.ok()) {
      failure = HttpStatusError(*tags_or);
    } else if (!confirmed && !tags_or.ok()) {
      failure = tags_or.status();
    }
  }

  if (models.empty() && !preset_.props_path.empty()) {
    if (!preset_.health_path.empty()) {
      auto health_or = get(preset_.health_path);
      if (health_or.ok() && health_or->status_code >= 200 &&
          health_or->status_code < 300) {
        confirmed = true;
      }
    }
    auto props_or = get(preset_.props_path);
    if (props_or.ok() && props_or->status_code >= 200 &&
        props_or->status_code < 300) {
#if defined(YAZE_WITH_JSON)
      json props = json::parse(props_or->body, nullptr, false);
      auto discovered = ModelsFromProps(props, config_.provider);
      if (!discovered.empty()) {
        models = std::move(discovered);
      }
#endif
      confirmed = true;
    }
  }

  if (!confirmed) {
    return failure;
  }
  return models;
}

absl::StatusOr<std::vector<ModelInfo>>
OpenAiCompatibleService::ListAvailableModels() {
  return ProbeHealth(std::max(config_.timeout_seconds, 1) * 1000);
}

absl::StatusOr<AgentResponse> OpenAiCompatibleService::GenerateResponse(
    const std::vector<agent::ChatMessage>& history) {
  const std::string base = EffectiveBaseUrl();
  if (base.empty()) {
    return absl::InvalidArgumentError(
        "OpenAI-compatible provider requires a base URL");
  }
  OpenAiChatRequest chat;
  chat.model = config_.model;
  chat.temperature = config_.temperature;
  chat.top_p = config_.top_p;
  chat.max_tokens = config_.max_tokens;
  chat.messages = history;
  chat.system_instruction = config_.system_instruction;
  if (!rom_context_summary_.empty()) {
    chat.system_instruction = chat.system_instruction.empty()
                                  ? rom_context_summary_
                                  : absl::StrCat(chat.system_instruction,
                                                 "\n\n", rom_context_summary_);
  }
  OpenAiHttpRequest request;
  request.method = "POST";
  request.url = JoinUrl(base, preset_.chat_path);
  request.body = BuildOpenAiChatRequestJson(chat);
  request.timeout_ms = std::clamp(config_.timeout_seconds, 1, 3600) * 1000;
  request.headers.emplace_back("Accept", "application/json");
  request.headers.emplace_back("Content-Type", "application/json");
  const std::string api_key = ResolveApiKey();
  if (!api_key.empty()) {
    request.headers.emplace_back("Authorization",
                                 absl::StrCat("Bearer ", api_key));
  }
  const auto started = std::chrono::steady_clock::now();
  auto http_or = Send(request);
  if (!http_or.ok()) {
    return http_or.status();
  }
  if (http_or->status_code < 200 || http_or->status_code >= 300) {
    return HttpStatusError(*http_or);
  }
  auto parsed_or =
      ParseOpenAiChatResponse(http_or->body, config_.provider, config_.model);
  if (!parsed_or.ok()) {
    return parsed_or.status();
  }
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started)
          .count();
  parsed_or->latency_seconds = seconds;
  if (parsed_or->provider.empty()) {
    parsed_or->provider = config_.provider;
  }
  if (parsed_or->model.empty()) {
    parsed_or->model = config_.model;
  }
  return parsed_or;
}

absl::StatusOr<AgentResponse>
OpenAiCompatibleService::GenerateResponseStreaming(
    const std::vector<agent::ChatMessage>& history,
    const StreamChunkCallback& on_chunk) {
  const std::string base = EffectiveBaseUrl();
  if (base.empty()) {
    return absl::InvalidArgumentError(
        "OpenAI-compatible provider requires a base URL");
  }
  OpenAiChatRequest chat;
  chat.model = config_.model;
  chat.temperature = config_.temperature;
  chat.top_p = config_.top_p;
  chat.max_tokens = config_.max_tokens;
  chat.messages = history;
  chat.stream = true;
  chat.system_instruction = config_.system_instruction;
  if (!rom_context_summary_.empty()) {
    chat.system_instruction = chat.system_instruction.empty()
                                  ? rom_context_summary_
                                  : absl::StrCat(chat.system_instruction,
                                                 "\n\n", rom_context_summary_);
  }

  std::string line_buffer;
  std::string accumulated_text;
  std::string accumulated_reasoning;
  std::string resolved_model = config_.model;
  bool saw_sse_event = false;
  bool cancelled_mid_stream = false;

  auto consume_sse_bytes = [&](absl::string_view chunk) -> bool {
    if (config_.cancel_requested != nullptr &&
        config_.cancel_requested->load(std::memory_order_relaxed)) {
      cancelled_mid_stream = true;
      return false;
    }
    line_buffer.append(chunk.data(), chunk.size());
    size_t nl = 0;
    while ((nl = line_buffer.find('\n')) != std::string::npos) {
      std::string line = line_buffer.substr(0, nl);
      line_buffer.erase(0, nl + 1);
      auto delta_opt = ParseOpenAiSseDataLine(line);
      if (!delta_opt.has_value()) {
        continue;
      }
      saw_sse_event = true;
      if (!delta_opt->model.empty()) {
        resolved_model = delta_opt->model;
      }
      if (!delta_opt->reasoning.empty()) {
        accumulated_reasoning.append(delta_opt->reasoning);
      }
      if (!delta_opt->content.empty()) {
        accumulated_text.append(delta_opt->content);
        if (on_chunk) {
          on_chunk(delta_opt->content);
        }
      }
    }
    return true;
  };

  OpenAiHttpRequest request;
  request.method = "POST";
  request.url = JoinUrl(base, preset_.chat_path);
  request.body = BuildOpenAiChatRequestJson(chat);
  request.timeout_ms = std::clamp(config_.timeout_seconds, 1, 3600) * 1000;
  request.headers.emplace_back("Accept", "text/event-stream, application/json");
  request.headers.emplace_back("Content-Type", "application/json");
  request.on_body_chunk = consume_sse_bytes;
  const std::string api_key = ResolveApiKey();
  if (!api_key.empty()) {
    request.headers.emplace_back("Authorization",
                                 absl::StrCat("Bearer ", api_key));
  }

  const auto started = std::chrono::steady_clock::now();
  auto http_or = Send(request);
  if (cancelled_mid_stream ||
      (config_.cancel_requested != nullptr &&
       config_.cancel_requested->load(std::memory_order_relaxed))) {
    return absl::CancelledError("agent request cancelled");
  }
  if (!http_or.ok()) {
    return http_or.status();
  }
  if (http_or->status_code < 200 || http_or->status_code >= 300) {
    return HttpStatusError(*http_or);
  }

  // Handle transports/tests that returned the complete body without calling
  // on_body_chunk incrementally.
  if (!saw_sse_event && !http_or->body.empty()) {
    consume_sse_bytes(http_or->body);
    if (!line_buffer.empty()) {
      consume_sse_bytes("\n");
    }
  } else if (!line_buffer.empty()) {
    consume_sse_bytes("\n");
  }

  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started)
          .count();

  if (!saw_sse_event) {
    // Server ignored stream=true and returned a normal JSON completion object.
    auto parsed_or =
        ParseOpenAiChatResponse(http_or->body, config_.provider, config_.model);
    if (!parsed_or.ok()) {
      return parsed_or.status();
    }
    parsed_or->latency_seconds = seconds;
    if (parsed_or->provider.empty()) {
      parsed_or->provider = config_.provider;
    }
    if (parsed_or->model.empty()) {
      parsed_or->model = config_.model;
    }
    if (on_chunk && !parsed_or->text_response.empty()) {
      on_chunk(parsed_or->text_response);
    }
    return parsed_or;
  }

  AgentResponse response;
  response.provider = config_.provider;
  response.model = resolved_model;
  response.latency_seconds = seconds;
  response.text_response = std::move(accumulated_text);
  const std::string inline_thoughts = StripThinkBlocks(&response.text_response);
  if (!accumulated_reasoning.empty() && !inline_thoughts.empty()) {
    response.reasoning =
        absl::StrCat(accumulated_reasoning, "\n\n", inline_thoughts);
  } else if (!accumulated_reasoning.empty()) {
    response.reasoning = std::move(accumulated_reasoning);
  } else {
    response.reasoning = inline_thoughts;
  }
  ExtractCommandsFromText(response.text_response, &response.commands);
  return response;
}

absl::StatusOr<AgentResponse> OpenAiCompatibleService::GenerateResponse(
    const std::string& prompt) {
  std::vector<agent::ChatMessage> history(1);
  history[0].sender = agent::ChatMessage::Sender::kUser;
  history[0].message = prompt;
  return GenerateResponse(history);
}

}  // namespace yaze::cli
