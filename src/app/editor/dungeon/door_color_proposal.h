#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"
#include "zelda3/dungeon/door_frame_word.h"

namespace yaze::editor {

inline constexpr char kDoorColorSchema[] = "yaze.door_color.v1";

// SNES background words store the palette in bits 10..12. Both terrain
// sentinels must survive the edit and must never be created by it.
inline std::vector<uint16_t> RecolorDoorWords(
    const std::vector<uint16_t>& words, int from, int to) {
  if (from < 0 || from > 7 || to < 0 || to > 7 || from == to)
    return {};
  auto result = words;
  for (auto& word : result) {
    if (zelda3::IsDoorFrameTerrainWord(word) || ((word >> 10) & 7) != from)
      continue;
    word = (word & ~0x1c00) | (to << 10);
    if (zelda3::IsDoorFrameTerrainWord(word))
      return {};
  }
  if (result == words)
    return {};
  return result;
}

// Only the requested palette rows and placement index come from the model.
// Bind them to the exact source observed locally when the report was sent.
inline nlohmann::json MakeDoorColorPacket(const nlohmann::json& request,
                                          const nlohmann::json& doors,
                                          int room) {
  using Json = nlohmann::json;
  if (!request.is_object() || !doors.is_array())
    return nullptr;
  for (auto key : {"target", "door", "from", "to"}) {
    if (!request.contains(key) || !request.at(key).is_number_integer() ||
        request.at(key) < 0 || request.at(key) > 65535)
      return nullptr;
  }
  if (request.at("target") != room || request.at("from") > 7 ||
      request.at("to") > 7 || request.at("from") == request.at("to"))
    return nullptr;
  for (const auto& door : doors) {
    if (door.at("door") != request.at("door") || door.at("room") != room)
      continue;
    for (const auto& row : door.at("rows")) {
      if (row == request.at("from"))
        return Json{{"schema", kDoorColorSchema},
                    {"source", door},
                    {"from", request.at("from")},
                    {"to", request.at("to")}};
    }
  }
  return nullptr;
}
}  // namespace yaze::editor
