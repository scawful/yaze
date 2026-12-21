#pragma once

#include <map>
#include <span>
#include <string>

#include "hacks/oracle/compiled_placements.h"

namespace yaze::editor {

// Upper-map art and collision have independent writers. A zero stamp is
// explicit floor. Metadata belongs to the compiled list, never a room index.
struct AuthoredFootprints {
  struct Cell {
    int word = -1;
    int stamp = -1;
    int art_id = -1;
    int stamp_id = -1;
    int art_record = -1;
    int stamp_record = -1;
  };
  std::map<int, Cell> cells;
  std::string error;
  int count = 0;

  static AuthoredFootprints Decode(std::span<const uint8_t> bytes, int room,
                                   int directory, int find, int draw) {
    AuthoredFootprints result;
    if (bytes.size() != 0x400000 || bytes[0x8874] != 0x22 ||
        bytes[0x8878] != 0xea ||
        (bytes[0x8875] | bytes[0x8876] << 8 | bytes[0x8877] << 16) != draw) {
      result.error = "Missing third-list placement hook.";
      return result;
    }
    const auto plan =
        oracle::placements::ReadPlacements(bytes, directory, find);
    if (!plan.error.empty()) {
      result.error = plan.error;
      return result;
    }
    for (const auto& p : plan.records) {
      if (p.room != room)
        continue;
      ++result.count;
      for (const auto& tile : p.tiles) {
        if (tile.layer != 0)
          continue;
        auto& cell = result.cells[tile.y * 64 + tile.x];
        cell.word = tile.value;
        cell.art_id = p.id;
        cell.art_record = p.ordinal;
      }
      for (const auto& stamp : p.writes) {
        if (stamp.layer != 0) {
          result = {};
          result.error = "Lower-map stamps need a separate view.";
          return result;
        }
        auto& cell = result.cells[stamp.y * 64 + stamp.x];
        cell.stamp = stamp.value;
        cell.stamp_id = p.id;
        cell.stamp_record = p.ordinal;
      }
    }
    return result;
  }
};

}  // namespace yaze::editor
