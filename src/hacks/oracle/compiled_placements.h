#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace yaze::oracle::placements {
struct Cell {
  int x, y, layer, value;
};
struct Placement {
  int room, ordinal, snes, id, x, y, param, flags;
  int width, height, flip, draw_payload;
  bool bg2_underlay;
  std::vector<Cell> tiles, writes;
};
// Merge across the entire list. Earlier art can sit under a later floor stamp.
inline std::map<int, int> UpperStampsWithoutArt(
    const std::vector<Placement>& records, int room) {
  std::map<int, int> stamps;
  for (const auto& p : records) {
    if (p.room != room) continue;
    for (const auto& c : p.writes)
      if (c.layer == 0) stamps[c.y * 64 + c.x] = c.value;
  }
  for (const auto& p : records) {
    if (p.room != room) continue;
    for (const auto& c : p.tiles)
      if (c.layer == 0) stamps.erase(c.y * 64 + c.x);
  }
  return stamps;
}

struct Result {
  std::vector<Placement> records;
  std::string error;
};

// Input is the receipt-verified compiled image. Pass SNES addresses from
// its own symbols. No scan, fallback to editable bytes or room-stream edits.
// Only admits the v1 contiguous list layout and the draw/collision modes
// used by the current extra lists. A malformed list invalidates the batch.
inline Result ReadPlacements(std::span<const uint8_t> rom, int directory,
                             int find_routine) {
  auto fail = [](std::string why) { return Result{{}, why}; };
  if (directory < 0x739010 || directory >= find_routine ||
      find_routine > 0x73d000 || rom.size() != 0x400000)
    return fail("Invalid placement symbols or image size");
  auto pc = [](int a) { return ((a >> 16) << 15) | (a & 0x7fff); };
  auto valid = [&](int a, int size) {
    return a >= 0 && a < 0x7e0000 && (a & 0x8000) &&
           (a & 0xffff) + size <= 65536 && pc(a) + size <= int(rom.size());
  };
  auto byte = [&](int a) { return int(rom[pc(a)]); };
  auto word = [&](int a) { return byte(a) | (byte(a + 1) << 8); };
  auto addr = [&](int a) { return word(a) | (byte(a + 2) << 16); };
  constexpr int h = 0x739000;
  if (word(h) != 0x4f4f || word(h + 2) != 0x4f53 || word(h + 4) != 1 ||
      word(h + 8) != 16 || word(h + 10) != 1 || addr(h + 12) != h + 16 ||
      h + 16 + word(h + 6) * 16 > directory)
    return fail("Missing or unsupported OOSO table");
  std::map<int, int> lists;
  std::map<int, int> rooms;
  int d = directory;
  while (d + 2 <= find_routine && word(d) != 0xffff) {
    if (d + 4 > find_routine) return fail("Truncated placement directory");
    int room = word(d), start = 0x730000 | word(d + 2);
    if (room >= 0x150 || start >= find_routine ||
        !rooms.emplace(room, start).second ||
        !lists.emplace(start, room).second)
      return fail("Invalid or duplicate placement directory entry");
    d += 4;
  }
  if (d + 2 > find_routine || lists.empty() || lists.begin()->first != d + 2)
    return fail("Missing list directory terminator or noncontiguous layout");
  Result out;
  for (auto [room, start] : rooms) {
    auto next = lists.upper_bound(start);
    int end = next == lists.end() ? find_routine : next->first;
    if (end - start < 2 || (end - start - 2) % 5 || word(end - 2) != 0xffff)
      return fail("Bad list boundary");
    for (int a = start; a < end - 2; a += 5) {
      if (byte(a) >= 0xfc || byte(a + 2) != 0xf7)
        return fail("Not an expanded object");
      Placement p{};
      p.room = room;
      p.ordinal = (a - start) / 5;
      p.snes = a;
      p.x = byte(a) >> 2;
      p.y = byte(a + 1) >> 2;
      p.param = ((byte(a) & 3) << 2) | (byte(a + 1) & 3);
      p.flags = byte(a + 4) >> 4;
      p.id = word(a + 3) & 4095;
      if (!p.id || p.id >= word(h + 6)) return fail("Unknown expanded id");
      int e = h + 16 + p.id * 16;
      p.width = byte(e + 2);
      p.height = byte(e + 3);
      if (!p.width || !p.height || p.width + p.x > 64 || p.height + p.y > 64)
        return fail("Invalid authored footprint");
      p.flip = p.flags & 3;
      p.draw_payload = addr(e + 8);
      if (byte(e) == 2) {
        int count = byte(e + 6);
        if (!count || !valid(p.draw_payload, 4 * count))
          return fail("Invalid variant table");
        int v = p.draw_payload + 4 * (p.param < count ? p.param : 0);
        p.flip ^= byte(v + 3) & 3;
        p.draw_payload = addr(v);
      } else if (byte(e) != 1)
        return fail("Unsupported draw kind");
      if (!valid(p.draw_payload, 2)) return fail("Invalid draw pointer");
      const int attributes = byte(e + 1);
      p.bg2_underlay = attributes & 16;
      const bool both = (attributes & 2) || (p.flags & 4);
      int cursor = p.draw_payload, offset = 0;
      for (;;) {
        if (!valid(p.draw_payload, cursor - p.draw_payload + 2))
          return fail("Unterminated tile stream");
        int segment = word(cursor);
        cursor += 2;
        if (!segment) break;
        int count = segment & 31;
        if (!count || (offset & 1) || !valid(cursor, 2 * count))
          return fail("Unsupported segment");
        for (int k = 0; k < count; k++, cursor += 2) {
          int tile = word(cursor);
          if (!tile) continue;
          int dx = ((offset + 2 * k) >> 1) & 63,
              dy = ((offset + 2 * k) >> 7) & 63;
          if (dx >= p.width || dy >= p.height)
            return fail("Tile outside declared footprint");
          int x = p.x + ((p.flip & 1) ? p.width - 1 - dx : dx);
          int y = p.y + ((p.flip & 2) ? p.height - 1 - dy : dy);
          int value = (tile | ((attributes & 4) ? 0x300 : 0)) ^ (p.flip << 14);
          p.tiles.push_back({x, y, 0, value});
          if (both) p.tiles.push_back({x, y, 1, value});
        }
        offset += segment >> 8;
      }
      if (p.tiles.empty()) return fail("Empty draw stream");
      if (!(p.flags & 8) && byte(e + 4)) {
        int kind = byte(e + 4), grid = addr(e + 11);
        if (kind != 1 && kind != 5) return fail("Unsupported collision");
        if (kind == 5 && !valid(grid, 2)) return fail("Invalid grid pointer");
        int w = kind == 5 ? byte(grid) : p.width,
            n = kind == 5 ? byte(grid + 1) : p.height;
        if (!w || !n || w > 64 || n > 64 ||
            (kind == 5 && !valid(grid, 2 + w * n)))
          return fail("Invalid grid dimensions");
        for (int j = 0; j < n; j++)
          for (int i = 0; i < w; i++) {
            int value = kind == 5 ? byte(grid + 2 + j * w + i) : byte(e + 5);
            if (kind == 5 && value == 255) continue;
            int x = p.x + ((p.flip & 1) ? w - i - 1 : i),
                y = p.y + ((p.flip & 2) ? n - j - 1 : j);
            if (x >= 64 || y >= 64) continue;
            p.writes.push_back({x, y, 0, value});
            if ((byte(e + 1) & 2) || (p.flags & 4))
              p.writes.push_back({x, y, 1, value});
          }
      }
      out.records.push_back(std::move(p));
    }
  }
  return out;
}
}  // namespace yaze::oracle::placements
