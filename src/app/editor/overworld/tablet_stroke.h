#pragma once
#include <bitset>
#include <set>
#include <string>
#include <vector>
#include "absl/status/statusor.h"
#include "core/guarded_tile_cell.h"
#include "nlohmann/json.hpp"

namespace yaze::editor {
inline absl::StatusOr<std::vector<GuardedTileCell>> TabletStroke(
    const std::string& body, const std::string& target,
    const std::string& revision, const std::vector<uint16_t>& tiles,
    int count) {
  using J = nlohmann::json;
  const auto bad = absl::InvalidArgumentError("Invalid tablet stroke");
  if (body.empty() || body.size() > 98304 ||
      body.find('\0') != std::string::npos || tiles.size() != 1024 ||
      count <= 0 || count > 65536 || target.empty() || revision.empty())
    return bad;
  std::set<std::string> keys[4];
  bool invalid = false;
  const auto root = J::parse(
      body,
      [&](int depth, J::parse_event_t kind, J& item) {
        if (depth >= 4) {
          invalid = true;
          return false;
        }
        if (kind == J::parse_event_t::object_start && depth < 3)
          keys[depth + 1].clear();
        if (kind == J::parse_event_t::key &&
            !keys[depth].insert(item.get<std::string>()).second)
          invalid = true;
        return true;
      },
      false);
  if (invalid || !root.is_object() || root.size() != 3 ||
      !root.contains("target") || !root.contains("revision") ||
      !root.contains("cells") || !root.at("target").is_string() ||
      !root.at("revision").is_string())
    return bad;
  if (root.at("target") != target || root.at("revision") != revision)
    return absl::AbortedError("Reload the current map");
  const auto& cells = root.at("cells");
  if (!cells.is_array() || cells.empty() || cells.size() > 1024)
    return bad;
  std::bitset<1024> seen;
  std::vector<GuardedTileCell> result;
  for (const auto& c : cells) {
    if (!c.is_object() || c.size() != 4)
      return bad;
    auto value = [&](const char* k, int limit) -> int {
      if (!c.contains(k) || !c.at(k).is_number_unsigned())
        return -1;
      auto v = c.at(k).get<uint64_t>();
      return v < static_cast<uint64_t>(limit) ? static_cast<int>(v) : -1;
    };
    int x = value("x", 32), y = value("y", 32), before = value("before", count),
        after = value("after", count);
    if (x < 0 || y < 0 || before < 0 || after < 0 || before == after)
      return bad;
    int i = 32 * y + x;
    if (seen.test(i))
      return bad;
    seen.set(i);
    if (tiles[i] != before)
      return absl::AbortedError("Map changed");
    result.push_back(
        {x, y, static_cast<uint16_t>(before), static_cast<uint16_t>(after)});
  }
  return result;
}
}  // namespace yaze::editor
