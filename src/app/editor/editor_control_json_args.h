#ifndef YAZE_APP_EDITOR_EDITOR_CONTROL_JSON_ARGS_H_
#define YAZE_APP_EDITOR_EDITOR_CONTROL_JSON_ARGS_H_

#ifdef YAZE_WITH_JSON

#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/strings/ascii.h"
#include "app/editor/agent/review_board.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
namespace editor_control_json {

inline int RequireStrictIntArg(const nlohmann::json& body, const char* field) {
  if (!body.contains(field) || body.at(field).is_null()) {
    throw std::invalid_argument(std::string("Missing required integer: ") +
                                field);
  }
  const auto& v = body.at(field);
  if (v.is_boolean() || !v.is_number_integer()) {
    throw std::invalid_argument(std::string(field) + " must be an integer");
  }
  const int64_t val = v.get<int64_t>();
  if (val < std::numeric_limits<int>::min() ||
      val > std::numeric_limits<int>::max()) {
    throw std::invalid_argument(std::string(field) + " is out of int range");
  }
  return static_cast<int>(val);
}

inline std::optional<int> OptionalStrictIntArg(const nlohmann::json& body,
                                               const char* field) {
  if (!body.contains(field) || body.at(field).is_null()) {
    return std::nullopt;
  }
  return RequireStrictIntArg(body, field);
}

inline std::string OptionalStringArg(const nlohmann::json& body,
                                     const char* field) {
  if (!body.contains(field) || body.at(field).is_null()) {
    return "";
  }
  if (!body.at(field).is_string()) {
    throw std::invalid_argument(std::string(field) + " must be a string");
  }
  return body.at(field).get<std::string>();
}

inline std::string RequireNonEmptyStringArg(const nlohmann::json& body,
                                            const char* field) {
  std::string value = OptionalStringArg(body, field);
  absl::StripAsciiWhitespace(&value);
  if (value.empty()) {
    throw std::invalid_argument(std::string(field) +
                                " must be a non-empty string");
  }
  return value;
}

inline bool OptionalBoolArg(const nlohmann::json& body, const char* field,
                            bool fallback) {
  if (!body.contains(field) || body.at(field).is_null()) {
    return fallback;
  }
  if (!body.at(field).is_boolean()) {
    throw std::invalid_argument(std::string(field) + " must be a boolean");
  }
  return body.at(field).get<bool>();
}

inline int HttpStatusForAbsl(const absl::Status& status,
                             int default_status = 422) {
  if (absl::IsInvalidArgument(status))
    return 400;
  if (absl::IsNotFound(status))
    return 404;
  if (absl::IsFailedPrecondition(status) || absl::IsAborted(status))
    return 409;
  return default_status;
}

inline absl::Status AbslStatusForHttp(int http_status,
                                      std::string_view message) {
  switch (http_status) {
    case 400:
      return absl::InvalidArgumentError(message);
    case 404:
      return absl::NotFoundError(message);
    case 409:
      return absl::FailedPreconditionError(message);
    default:
      return absl::UnavailableError(message);
  }
}

inline nlohmann::json SerializeReviewCardForControl(
    const AgentReviewCard& card) {
  nlohmann::json item =
      nlohmann::json::parse(SerializeAgentReviewCard(card), nullptr, false);
  if (!item.is_object()) {
    item = nlohmann::json::object();
  }
  if (!card.file_path.empty()) {
    item["file_path"] = card.file_path.string();
  }
  item["action_count"] = BuildEffectiveReviewActions(card).size();
  return item;
}

}  // namespace editor_control_json

using editor_control_json::AbslStatusForHttp;
using editor_control_json::HttpStatusForAbsl;
using editor_control_json::OptionalBoolArg;
using editor_control_json::OptionalStrictIntArg;
using editor_control_json::OptionalStringArg;
using editor_control_json::RequireNonEmptyStringArg;
using editor_control_json::RequireStrictIntArg;
using editor_control_json::SerializeReviewCardForControl;

}  // namespace yaze::editor

#endif  // YAZE_WITH_JSON

#endif  // YAZE_APP_EDITOR_EDITOR_CONTROL_JSON_ARGS_H_
