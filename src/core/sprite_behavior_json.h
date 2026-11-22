#ifndef YAZE_CORE_SPRITE_BEHAVIOR_JSON_H_
#define YAZE_CORE_SPRITE_BEHAVIOR_JSON_H_

#include <stdexcept>

#include "absl/status/statusor.h"
#include "core/sprite_behavior.h"
#include "nlohmann/json.hpp"

namespace yaze::project {
namespace internal {
inline bool ParseOptionalNpcRoleAndTradeStep(const nlohmann::json& obj,
                                             std::string* npc_role,
                                             int* trade_step, bool* has_role,
                                             bool* has_step) {
  *has_role = obj.contains("npc_role");
  *has_step = obj.contains("trade_step");
  if (*has_role) {
    if (!obj.at("npc_role").is_string()) {
      return false;
    }
    *npc_role = obj.at("npc_role").get<std::string>();
    if (npc_role->size() > 32 ||
        npc_role->find_first_of("\r\n\0", 0, 3) != std::string::npos) {
      return false;
    }
  }
  if (*has_step) {
    if (!obj.at("trade_step").is_number_integer()) {
      return false;
    }
    *trade_step = obj.at("trade_step").get<int>();
    if (*trade_step < -1 || *trade_step > 255) {
      return false;
    }
  }
  return true;
}
}  // namespace internal

inline nlohmann::json SpriteBehaviorToJson(const SpriteBehavior& behavior) {
  auto actions = nlohmann::json::array();
  for (const auto& action : behavior.actions) {
    nlohmann::json item = {{"name", action.name},
                           {"animation", action.animation},
                           {"block_player", action.block_player},
                           {"message_id", action.message_id},
                           {"message_next", action.message_next},
                           {"move", action.move},
                           {"x_speed", action.x_speed},
                           {"y_speed", action.y_speed},
                           {"bounce_tiles", action.bounce_tiles},
                           {"timer_ticks", action.timer_ticks},
                           {"timer_next", action.timer_next}};
    if (!action.npc_role.empty()) {
      item["npc_role"] = action.npc_role;
    }
    if (action.trade_step >= 0) {
      item["trade_step"] = action.trade_step;
    }
    actions.push_back(std::move(item));
  }
  nlohmann::json result = {{"profile", behavior.profile},
                           {"source_sha256", behavior.source_sha256},
                           {"actions", actions}};
  if (!behavior.npc_role.empty()) {
    result["npc_role"] = behavior.npc_role;
  }
  if (behavior.trade_step >= 0) {
    result["trade_step"] = behavior.trade_step;
  }
  return result;
}

inline absl::StatusOr<SpriteBehavior> SpriteBehaviorFromJson(
    const nlohmann::json& json) {
  auto invalid = [] {
    return absl::InvalidArgumentError("Invalid Oracle action model");
  };
  try {
    if (!json.is_object())
      return invalid();
    SpriteBehavior behavior;
    bool has_top_role = false;
    bool has_top_step = false;
    if (!internal::ParseOptionalNpcRoleAndTradeStep(
            json, &behavior.npc_role, &behavior.trade_step, &has_top_role,
            &has_top_step)) {
      return invalid();
    }
    if (json.size() != 3 + (has_top_role ? 1 : 0) + (has_top_step ? 1 : 0) ||
        json.at("profile") != "oracle_actions_v1")
      return invalid();
    behavior.profile = "oracle_actions_v1";
    const auto& hashes = json.at("source_sha256");
    const auto& actions = json.at("actions");
    if (!hashes.is_array() || hashes.size() != 3 || !actions.is_array() ||
        actions.empty() || actions.size() > 16)
      return invalid();
    for (int i = 0; i < 3; ++i) {
      behavior.source_sha256[i] = hashes[i].get<std::string>();
      if (behavior.source_sha256[i].size() != 64 ||
          behavior.source_sha256[i].find_first_not_of("0123456789abcdef") !=
              std::string::npos)
        return invalid();
    }
    for (const auto& value : actions) {
      if (!value.is_object())
        return invalid();
      SpriteBehaviorAction action;
      bool has_act_role = false;
      bool has_act_step = false;
      if (!internal::ParseOptionalNpcRoleAndTradeStep(
              value, &action.npc_role, &action.trade_step, &has_act_role,
              &has_act_step) ||
          value.size() !=
              11 + (has_act_role ? 1 : 0) + (has_act_step ? 1 : 0)) {
        return invalid();
      }
      auto number = [&](const char* key, int low, int high) {
        const auto& n = value.at(key);
        if (!n.is_number_integer() || n < low || n > high)
          throw std::runtime_error("Action field out of range");
        return n.get<int>();
      };
      action.name = value.at("name").get<std::string>();
      if (action.name.empty() || action.name.size() > 80 ||
          action.name.find_first_of("\r\n\0", 0, 3) != std::string::npos)
        return invalid();
      action.animation = number("animation", 0, 255);
      action.block_player = value.at("block_player").get<bool>();
      action.message_id = number("message_id", -1, 65535);
      action.message_next = number("message_next", -1, actions.size() - 1);
      action.move = value.at("move").get<bool>();
      action.x_speed = number("x_speed", -128, 127);
      action.y_speed = number("y_speed", -128, 127);
      action.bounce_tiles = value.at("bounce_tiles").get<bool>();
      action.timer_ticks = number("timer_ticks", 0, 255);
      action.timer_next = number("timer_next", -1, actions.size() - 1);
      if ((action.message_id < 0 && action.message_next >= 0) ||
          (action.bounce_tiles && (!action.move || action.x_speed == -128 ||
                                   action.y_speed == -128)) ||
          (!action.move && (action.x_speed || action.y_speed)))
        return invalid();
      behavior.actions.push_back(std::move(action));
    }
    return behavior;
  } catch (const std::exception&) {
    return invalid();
  }
}
}  // namespace yaze::project
#endif
