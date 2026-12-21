#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace yaze::zelda3 {
inline bool HasCrenelVineRule(std::string_view standard,
                              std::string_view fast) {
  // These files use semicolon comments. A commented-out dispatch is not
  // evidence of a vine rule, and Windows line endings should not hide one.
  const auto code = [](std::string_view text) {
    std::string result;
    bool comment = false;
    for (char c : text) {
      if (c == ';')
        comment = true;
      if (c == '\n')
        comment = false;
      if (!comment && c != '\r')
        result.push_back(c);
    }
    return result;
  };
  const auto normal = code(standard);
  const auto quick = code(fast);
  using S = std::string_view;
  return normal.find("CrenelVineTileType:") != S::npos &&
         normal.find("JML CrenelVineTileType|$800000") != S::npos &&
         normal.find("TXA : EOR.w #$009A : BEQ .passage") != S::npos &&
         normal.find("TXA : EOR.w #$016A : BNE .shared") != S::npos &&
         normal.find(".passage\n  LDA.w #$0065") != S::npos &&
         quick.find(
             "CMP.w #$0036 : BNE +\n    JSL "
             "Oracle_CrenelVineTileType|$800000") != S::npos;
}

// Graphics uses ten bits. Outdoor collision indexes a 512-entry table.
inline constexpr uint16_t OracleContactIndex(uint16_t tile8) {
  return tile8 & 0x1ffu;
}

inline bool IsCrenelVine(int parent, uint16_t tile8, bool source_rule) {
  tile8 = OracleContactIndex(tile8);
  return source_rule && parent == 0x36 && (tile8 == 0x09a || tile8 == 0x16a);
}
// Physical page data only. These labels never reclassify a tile or authorize
// a portal. Oracle's location list and form checks still run in the game.
inline const char* OracleContactName(uint8_t type) {
  switch (type) {
    case 0x64:
      return "Minish portal";
    case 0x65:
      return "Minish passage";
    case 0x22:
      return "Climb / stairs";
    case 0x20:
      return "Pit";
    case 0x08:
      return "Deep water";
    case 0x09:
      return "Shallow water";
    case 0x6c:
    case 0x6d:
    case 0x6e:
    case 0x6f:
      return "Rough water";
    default:
      return nullptr;
  }
}

inline bool OraclePassageShape(const std::array<uint8_t, 4>& types) {
  int open = 0;
  bool passage = false;
  for (uint8_t type : types) {
    switch (type) {
      case 0x65:
        passage = true;
        ++open;
        break;
      case 0:
      case 0x48:
        ++open;
        break;
      case 1:
      case 2:
        break;
      default:
        return false;
    }
  }
  return passage && open >= 2;
}

struct OracleContactFocus {
  bool oracle = false;
  bool vine_rule = false;
  int page = -1;
  int cell = -1;
  int filter = -1;
  bool pinned = false;
  int skipped = 0;

  void Reset(bool active, bool source_rule) {
    *this = {};
    oracle = active;
    vine_rule = active && source_rule;
  }

  void Follow(int map, int index) {
    if (!oracle || pinned || map < 0 || map >= 0xc0 || index < 0 ||
        index >= 1024)
      return;
    page = map;
    cell = index;
  }
  bool OnPage(int map) const {
    return oracle && page == map && cell >= 0 && cell < 1024;
  }
  bool Matches(uint8_t type) const {
    return oracle && filter >= 0 && filter == type;
  }
  template <typename Cell>
  bool Contains(const Cell& c) const {
    return oracle && c.resolved && filter >= 0 &&
           std::find(c.quad_tile_types.begin(), c.quad_tile_types.end(),
                     filter) != c.quad_tile_types.end();
  }
};
}  // namespace yaze::zelda3
