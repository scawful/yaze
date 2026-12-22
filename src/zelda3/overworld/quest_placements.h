#pragma once
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace yaze::zelda3 {
// A data-only Asar include. Every literal must belong to one group. Leave
// comments, whitespace and unrelated groups byte-identical when moving it.
struct QuestPlacements {
  struct Point {
    std::string key;
    int w = 0, h = 0, chr = -1, row = 0, x = 0, y = 0;
    int adjustment[2] = {};
  };
  struct Group {
    struct Offset {
      std::string key;
      int value;
    };
    std::string name;
    int area = 0;
    std::vector<Point> points;
    std::vector<Offset> offsets;
    int dx = 0, dy = 0;
    int MovedOffset(const Offset& offset) const {
      // One word per tile in the engine's 64-column Map16 buffer.
      return offset.value + 2 * (64 * dy + dx);
    }
    bool changed() const {
      return dx || dy ||
             std::any_of(points.begin(), points.end(), [](const Point& p) {
               return p.adjustment[0] || p.adjustment[1];
             });
    }
    void Reset() {
      dx = dy = 0;
      for (auto& p : points)
        p.adjustment[0] = p.adjustment[1] = 0;
    }
    int origin_x() const { return (area & 7) * 512; }
    int origin_y() const { return ((area & 63) >> 3) * 512; }
  };
  std::vector<Group> groups;
  std::string source;
  bool Parse(const std::string& bytes) {
    *this = {};
    source = bytes;
    struct Literal {
      int number;
      size_t width;
    };
    std::map<std::string, Literal> values;
    std::set<std::string> used;
    auto read = [&](const std::string& key, int& v, size_t width = 4) {
      if (!values.count(key) || !used.insert(key).second)
        return false;
      if (width && values.at(key).width != width)
        return false;
      v = values.at(key).number;
      return true;
    };
    std::istringstream in(bytes);
    std::string line;
    size_t start = 0;
    while (std::getline(in, line)) {
      auto pos = start;
      start += line.size() + 1;
      std::istringstream tokens(line);
      std::string op, key, extra;
      if (!(tokens >> op))
        continue;
      if (op[0] == '!') {
        std::string eq, lit;
        if (!(tokens >> eq >> lit) || eq != "=" || lit[0] != '$' ||
            (lit.size() != 3 && lit.size() != 5))
          return false;
        key = op.substr(1);
        int v = 0;
        auto end = lit.data() + lit.size();
        auto result = std::from_chars(lit.data() + 1, end, v, 16);
        if (result.ec != std::errc{} || result.ptr != end ||
            values.count(key) || v < 0)
          return false;
        values[key] = {v, lit.size() - 1};
        positions[key] = pos + line.find('$') + 1;
      } else if (op == ";") {
        if (!(tokens >> op) || op[0] != '@')
          continue;
        if (!(tokens >> key))
          return false;
        if (op == "@quest") {
          Group g;
          if (!read(key, g.area, 0) || g.area < 128 || g.area >= 192 ||
              !std::getline(tokens >> std::ws, g.name))
            return false;
          groups.push_back(g);
          continue;
        }
        if (groups.empty())
          return false;
        auto& g = groups.back();
        if (op == "@point") {
          Point p;
          p.key = key;
          if (!(tokens >> p.w >> p.h) || !p.w || !p.h || p.w < -512 ||
              p.w > 512 || p.h < -512 || p.h > 512 || !read(key + "X", p.x) ||
              !read(key + "Y", p.y))
            return false;
          tokens >> std::ws;
          if (!tokens.eof() &&
              (!(tokens >> std::hex >> p.chr >> p.row) || p.chr < 64 ||
               p.chr > 110 || p.chr % 16 == 15 || p.row < 0 || p.row > 7))
            return false;
          g.points.push_back(p);
        } else if (op == "@offset") {
          int tx, ty, v;
          if (g.points.empty() || !(tokens >> tx >> ty) || tx < 0 || ty < 0 ||
              tx >= 32 || ty >= 32 || !read(key, v))
            return false;
          const auto& p = g.points.front();
          const int x = (p.x - g.origin_x()) / 16 + tx,
                    y = (p.y - g.origin_y()) / 16 + ty;
          if (p.x % 16 || p.y % 16 || x >= 32 || y >= 32 ||
              v != 2 * (y * 64 + x))
            return false;
          g.offsets.push_back({key, v});
        } else
          return false;
      } else
        return false;
      if (tokens >> extra)
        return false;
    }
    if (groups.empty() || used.size() != values.size())
      return false;
    for (const auto& g : groups)
      if (g.points.empty() || !Fits(g))
        return false;
    return true;
  }
  static bool Fits(const Group& g) {
    if (g.dx < -31 || g.dy < -31 || g.dx > 31 || g.dy > 31)
      return false;
    for (const auto& offset : g.offsets) {
      const int tile = offset.value / 2;
      const int x = tile % 64 + g.dx, y = tile / 64 + g.dy;
      if (x < 0 || x >= 32 || y < 0 || y >= 32)
        return false;
    }
    for (const auto& p : g.points) {
      for (int delta : p.adjustment)
        if (delta < -511 || delta > 511 || (p.chr < 0 && delta))
          return false;
      int x = p.x - g.origin_x() + 16 * g.dx + p.adjustment[0],
          y = p.y - g.origin_y() + 16 * g.dy + p.adjustment[1];
      if (x + std::min(0, p.w) < 0 || y + std::min(0, p.h) < 0 ||
          x + std::abs(p.w) > 512 || y + std::abs(p.h) > 512)
        return false;
    }
    return true;
  }
  std::string Moved() const {
    std::string out = source;
    auto write = [&](size_t pos, int v) {
      char buf[5];
      std::snprintf(buf, sizeof buf, "%04X", static_cast<unsigned>(v));
      out.replace(pos, 4, buf);
    };
    for (const auto& g : groups) {
      if (!g.changed())
        continue;
      if (!Fits(g))
        return {};
      for (const auto& p : g.points) {
        write(positions.at(p.key + "X"), p.x + 16 * g.dx + p.adjustment[0]);
        write(positions.at(p.key + "Y"), p.y + 16 * g.dy + p.adjustment[1]);
      }
      for (const auto& offset : g.offsets)
        write(positions.at(offset.key), g.MovedOffset(offset));
    }
    return out;
  }

 private:
  std::map<std::string, size_t> positions;
};
}  // namespace yaze::zelda3
