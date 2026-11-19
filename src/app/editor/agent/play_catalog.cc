#include "app/editor/agent/play_catalog.h"

#include <cctype>
#include <optional>
#include <utility>

#include "nlohmann/json.hpp"

namespace yaze::editor {
namespace {

using nlohmann::json;

constexpr uint32_t kModule = 0x7E0010;
constexpr uint32_t kSubmodule = 0x7E0011;
constexpr uint32_t kIndoors = 0x7E001B;
constexpr uint32_t kRoom = 0x7E00A0;
constexpr uint32_t kBrightness = 0x7E0013;
constexpr uint32_t kHdma = 0x7E009B;
constexpr uint32_t kSubsub = 0x7E00B0;
constexpr uint32_t kEntrance = 0x7E010E;
constexpr uint32_t kContinue = 0x7E010A;
constexpr uint32_t kRespawn = 0x7E04AA;
constexpr uint32_t kSavedWorld = 0x7EF3CA;
constexpr uint32_t kWorldFlag = 0x7E0FFF;

std::string Trim(std::string_view text) {
  size_t begin = 0;
  while (begin < text.size() &&
         std::isspace(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  size_t end = text.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1]))) {
    --end;
  }
  return std::string(text.substr(begin, end - begin));
}

std::string Lower(std::string text) {
  for (char& c : text) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return text;
}

std::optional<int> ParseHex(const json& value) {
  if (value.is_number_integer()) {
    return value.get<int>();
  }
  if (!value.is_string()) {
    return std::nullopt;
  }
  std::string text = Lower(Trim(value.get<std::string>()));
  if (text.empty()) {
    return std::nullopt;
  }
  if (text[0] == '$') {
    text = "0x" + text.substr(1);
  }
  try {
    size_t used = 0;
    int parsed = 0;
    if (text.rfind("0x", 0) == 0) {
      parsed = std::stoi(text.substr(2), &used, 16);
      used += 2;
    } else {
      parsed = std::stoi(text, &used, 16);
    }
    if (used != text.size()) {
      return std::nullopt;
    }
    return parsed;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::string HexByte(int value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  value &= 0xFF;
  std::string out = "0x";
  out.push_back(kDigits[(value >> 4) & 0xF]);
  out.push_back(kDigits[value & 0xF]);
  return out;
}

std::string Str(const json& obj, const char* key) {
  if (!obj.is_object() || !obj.contains(key) || obj.at(key).is_null()) {
    return {};
  }
  const auto& value = obj.at(key);
  if (value.is_string()) {
    return value.get<std::string>();
  }
  if (value.is_number_integer()) {
    return std::to_string(value.get<int>());
  }
  return {};
}

void AddPoke(std::vector<PlayWrite>& pokes, uint32_t addr, int value) {
  PlayWrite poke;
  poke.addr = addr;
  poke.op = "value";
  poke.operand = value & 0xFF;
  pokes.push_back(std::move(poke));
}

void AddWorldPokes(std::vector<PlayWrite>& pokes, int area) {
  if (area < 0 || area >= 0x80) {
    return;
  }
  const int world = area & 0x40;
  AddPoke(pokes, kSavedWorld, world);
  AddPoke(pokes, kWorldFlag, world != 0 ? 1 : 0);
}

bool UsesCachedExit(int room) {
  return room >= 0x100 && room < 0x180 && room != 0x104;
}

const json* FindObjectByHex(const json& rows, const char* key, int want) {
  if (!rows.is_array()) {
    return nullptr;
  }
  for (const auto& row : rows) {
    if (!row.is_object() || !row.contains(key)) {
      continue;
    }
    const auto parsed = ParseHex(row.at(key));
    if (parsed.has_value() && *parsed == want) {
      return &row;
    }
  }
  return nullptr;
}

PlayWrite ParseWrite(const json& write, std::string* error) {
  PlayWrite out;
  const auto addr = ParseHex(write.at("addr"));
  if (!addr.has_value() || *addr < 0) {
    *error = "write is missing a hex addr";
    return out;
  }
  out.addr = static_cast<uint32_t>(*addr);
  out.name = Str(write, "name");
  if (write.contains("value")) {
    const auto operand = ParseHex(write.at("value"));
    if (!operand.has_value()) {
      *error = "write value is not hex";
      return out;
    }
    out.op = "value";
    out.operand = *operand & 0xFF;
    return out;
  }
  if (write.contains("set_bits")) {
    const auto operand = ParseHex(write.at("set_bits"));
    if (!operand.has_value()) {
      *error = "write set_bits is not hex";
      return out;
    }
    out.op = "set_bits";
    out.operand = *operand & 0xFF;
    return out;
  }
  if (write.contains("clear_bits")) {
    const auto operand = ParseHex(write.at("clear_bits"));
    if (!operand.has_value()) {
      *error = "write clear_bits is not hex";
      return out;
    }
    out.op = "clear_bits";
    out.operand = *operand & 0xFF;
    return out;
  }
  *error = "write has no value, set_bits, or clear_bits";
  return out;
}

void FillEntranceWarp(PlayJump& jump, const json* entrance) {
  jump.kind = "warp-entrance";
  if (entrance == nullptr) {
    jump.method = "unsupported";
    jump.reason = "entrance is not in warps.json";
    return;
  }
  jump.id = Str(*entrance, "id");
  if (jump.label.empty()) {
    jump.label = Str(*entrance, "label");
  }
  const auto room = entrance->contains("room") ? ParseHex(entrance->at("room"))
                                               : std::nullopt;
  const auto area = entrance->contains("area") ? ParseHex(entrance->at("area"))
                                               : std::nullopt;
  if (!room.has_value()) {
    jump.method = "unsupported";
    jump.reason = "entrance has no room in warps.json";
    return;
  }
  if (UsesCachedExit(*room)) {
    jump.method = "unsupported";
    jump.reason =
        "house exit uses the overworld cache; use a savestate or a table exit";
    return;
  }
  const auto eid = ParseHex(entrance->at("id"));
  if (!eid.has_value()) {
    jump.method = "unsupported";
    jump.reason = "entrance id is not hex";
    return;
  }
  jump.method = "reload";
  if (area.has_value()) {
    AddWorldPokes(jump.warp_pokes, *area);
  }
  AddPoke(jump.warp_pokes, kEntrance, *eid);
  AddPoke(jump.warp_pokes, kEntrance + 1, 0);
  AddPoke(jump.warp_pokes, kContinue, 1);
  AddPoke(jump.warp_pokes, kRespawn, 0);
  AddPoke(jump.warp_pokes, kIndoors, 1);
  AddPoke(jump.warp_pokes, kSubmodule, 0);
  AddPoke(jump.warp_pokes, kSubsub, 0);
  AddPoke(jump.warp_pokes, kModule, 0x05);
}

void FillAreaWarp(PlayJump& jump, const json* area) {
  jump.kind = "warp-area";
  if (area == nullptr) {
    jump.method = "unsupported";
    jump.reason = "area is not in warps.json";
    return;
  }
  jump.id = Str(*area, "area");
  if (jump.label.empty()) {
    jump.label = Str(*area, "name");
  }
  const auto destination = ParseHex(area->at("area"));
  const auto via = area->contains("via_room") ? ParseHex(area->at("via_room"))
                                              : std::nullopt;
  if (!destination.has_value() || !via.has_value()) {
    jump.method = "unsupported";
    jump.reason = "area is missing area or via_room";
    return;
  }
  if (*destination < 0 || *destination >= 0x80) {
    jump.method = "unsupported";
    jump.reason =
        "special overworld areas are not loaded through the exit table";
    return;
  }
  if (UsesCachedExit(*via)) {
    jump.method = "unsupported";
    jump.reason = "area exit room uses the overworld cache";
    return;
  }
  jump.method = "area";
  AddWorldPokes(jump.warp_pokes, *destination);
  AddPoke(jump.warp_pokes, kRoom, *via);
  AddPoke(jump.warp_pokes, kRoom + 1, (*via >> 8) & 0xFF);
  AddPoke(jump.warp_pokes, kContinue, 0);
  AddPoke(jump.warp_pokes, kRespawn, 0);
  AddPoke(jump.warp_pokes, kBrightness, 0x80);
  AddPoke(jump.warp_pokes, kHdma, 0);
  AddPoke(jump.warp_pokes, kSubmodule, 0);
  AddPoke(jump.warp_pokes, kSubsub, 0);
  AddPoke(jump.warp_pokes, kModule, 0x08);
}

}  // namespace

int ApplyPlayWrite(int current, std::string_view op, int operand) {
  const int byte = current & 0xFF;
  const int bits = operand & 0xFF;
  if (op == "value") {
    return bits;
  }
  if (op == "set_bits") {
    return byte | bits;
  }
  if (op == "clear_bits") {
    return byte & ~bits & 0xFF;
  }
  return -1;
}

uint16_t StampSaveChecksum(uint8_t* block, size_t size) {
  if (block == nullptr || size < 0x500) {
    return 0;
  }
  uint32_t total = 0;
  for (size_t i = 0; i < 0x4FE; i += 2) {
    total = (total + block[i] + (static_cast<uint32_t>(block[i + 1]) << 8)) &
            0xFFFF;
  }
  const auto inverse = static_cast<uint16_t>((0x5A5A - total) & 0xFFFF);
  block[0x4FE] = static_cast<uint8_t>(inverse & 0xFF);
  block[0x4FF] = static_cast<uint8_t>(inverse >> 8);
  return inverse;
}

PlayCatalog ParsePlayCatalog(std::string_view checkpoints_json,
                             std::string_view warps_json) {
  PlayCatalog catalog;
  const json checkpoints = json::parse(checkpoints_json, nullptr, false);
  const json warps = json::parse(warps_json, nullptr, false);
  if (checkpoints.is_discarded() || !checkpoints.is_object()) {
    catalog.error = "checkpoints.json is not a JSON object";
    return catalog;
  }
  if (warps.is_discarded() || !warps.is_object()) {
    catalog.error = "warps.json is not a JSON object";
    return catalog;
  }
  const std::string checkpoint_schema = Str(checkpoints, "schema");
  if (!checkpoint_schema.empty() &&
      checkpoint_schema != kPlayCheckpointsSchema) {
    catalog.error = "unexpected checkpoints schema " + checkpoint_schema;
    return catalog;
  }
  const std::string warps_schema = Str(warps, "schema");
  if (!warps_schema.empty() && warps_schema != kPlayWarpsSchema) {
    catalog.error = "unexpected warps schema " + warps_schema;
    return catalog;
  }

  const json entrances =
      warps.contains("entrances") ? warps.at("entrances") : json::array();
  const json areas =
      warps.contains("areas") ? warps.at("areas") : json::array();
  if (entrances.is_array()) {
    for (const auto& row : entrances) {
      if (!row.is_object()) {
        continue;
      }
      PlayJump jump;
      jump.label = Str(row, "label");
      FillEntranceWarp(jump, &row);
      if (!jump.id.empty()) {
        catalog.entrances.push_back(std::move(jump));
      }
    }
  }
  if (areas.is_array()) {
    for (const auto& row : areas) {
      if (!row.is_object()) {
        continue;
      }
      PlayJump jump;
      jump.label = Str(row, "name");
      FillAreaWarp(jump, &row);
      if (!jump.id.empty()) {
        catalog.areas.push_back(std::move(jump));
      }
    }
  }

  json by_id = json::object();
  const json rows = checkpoints.contains("checkpoints")
                        ? checkpoints.at("checkpoints")
                        : json::array();
  if (rows.is_array()) {
    for (const auto& row : rows) {
      if (row.is_object() && !Str(row, "id").empty()) {
        by_id[Str(row, "id")] = row;
      }
    }
  }

  for (auto it = by_id.begin(); it != by_id.end(); ++it) {
    const std::string id = it.key();
    std::vector<std::string> chain_ids;
    std::vector<const json*> chain;
    std::string cursor = id;
    bool failed = false;
    while (!cursor.empty()) {
      for (const std::string& seen : chain_ids) {
        if (seen == cursor) {
          catalog.warnings.push_back("checkpoint chain loops at " + cursor);
          failed = true;
          break;
        }
      }
      if (failed) {
        break;
      }
      if (!by_id.contains(cursor)) {
        catalog.warnings.push_back("checkpoint " + id + " is after unknown " +
                                   cursor);
        failed = true;
        break;
      }
      chain_ids.push_back(cursor);
      chain.push_back(&by_id.at(cursor));
      cursor = Str(by_id.at(cursor), "after");
    }
    if (failed) {
      continue;
    }
    PlayJump jump;
    jump.kind = "checkpoint";
    jump.id = id;
    jump.label = Str(*chain.front(), "label");
    if (jump.label.empty()) {
      jump.label = id;
    }
    for (auto link = chain.rbegin(); link != chain.rend(); ++link) {
      jump.chain.push_back(Str(**link, "id"));
      if (!(**link).contains("writes") || !(**link).at("writes").is_array()) {
        continue;
      }
      for (const auto& write : (**link).at("writes")) {
        if (!write.is_object()) {
          continue;
        }
        std::string write_error;
        PlayWrite parsed = ParseWrite(write, &write_error);
        if (!write_error.empty()) {
          catalog.warnings.push_back(id + ": " + write_error);
          continue;
        }
        jump.story_writes.push_back(std::move(parsed));
      }
    }
    const json& self = *chain.front();
    const json location =
        self.contains("location") && self.at("location").is_object()
            ? self.at("location")
            : json::object();
    if (location.contains("entrance")) {
      const auto eid = ParseHex(location.at("entrance"));
      const json* entrance =
          eid.has_value() ? FindObjectByHex(entrances, "id", *eid) : nullptr;
      PlayJump warp;
      FillEntranceWarp(warp, entrance);
      jump.method = warp.method;
      jump.reason = warp.reason;
      jump.warp_pokes = std::move(warp.warp_pokes);
      if (entrance == nullptr && eid.has_value()) {
        jump.reason = "entrance " + HexByte(*eid) + " is not in warps.json";
      }
    } else if (location.contains("area")) {
      const auto area_id = ParseHex(location.at("area"));
      const json* area = area_id.has_value()
                             ? FindObjectByHex(areas, "area", *area_id)
                             : nullptr;
      PlayJump warp;
      FillAreaWarp(warp, area);
      jump.method = warp.method;
      jump.reason = warp.reason;
      jump.warp_pokes = std::move(warp.warp_pokes);
    } else {
      jump.method = "unsupported";
      jump.reason = "checkpoint has no entrance or area";
    }
    catalog.checkpoints.push_back(std::move(jump));
  }

  if (checkpoints.contains("todo") && checkpoints.at("todo").is_array()) {
    for (const auto& row : checkpoints.at("todo")) {
      if (!row.is_object()) {
        continue;
      }
      const std::string id = Str(row, "id");
      if (id.empty() || FindPlayJump(catalog, "checkpoint", id) != nullptr) {
        continue;
      }
      PlayJump todo;
      todo.kind = "checkpoint";
      todo.id = id;
      todo.label = Str(row, "reason");
      if (todo.label.empty()) {
        todo.label = id;
      }
      todo.todo = true;
      todo.method = "unsupported";
      todo.reason = todo.label;
      catalog.checkpoints.push_back(std::move(todo));
    }
  }
  return catalog;
}

const PlayJump* FindPlayJump(const PlayCatalog& catalog, std::string_view kind,
                             std::string_view id) {
  const std::string want = Lower(Trim(id));
  const auto scan = [&](const std::vector<PlayJump>& rows) -> const PlayJump* {
    for (const PlayJump& jump : rows) {
      if (jump.kind == kind && Lower(jump.id) == want) {
        return &jump;
      }
    }
    return nullptr;
  };
  if (kind == "checkpoint") {
    return scan(catalog.checkpoints);
  }
  if (kind == "warp-entrance") {
    return scan(catalog.entrances);
  }
  if (kind == "warp-area") {
    return scan(catalog.areas);
  }
  return nullptr;
}

}  // namespace yaze::editor
