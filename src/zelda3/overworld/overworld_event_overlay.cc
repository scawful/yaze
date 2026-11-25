#include "zelda3/overworld/overworld_event_overlay.h"

#include <algorithm>
#include <tuple>

#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {
namespace {

constexpr uint8_t kOpIncA = 0x1A;
constexpr uint8_t kOpRts = 0x60;
constexpr uint8_t kOpRtl = 0x6B;
constexpr uint8_t kOpStaAbs = 0x8D;
constexpr uint8_t kOpStaLong = 0x8F;
constexpr uint8_t kOpStaAbsX = 0x9D;
constexpr uint8_t kOpLdxImm = 0xA2;
constexpr uint8_t kOpLdaImm = 0xA9;
constexpr uint8_t kOpJsr = 0x20;
constexpr uint8_t kOpJsl = 0x22;
constexpr uint8_t kOpJmp = 0x4C;
constexpr uint8_t kOpRep = 0xC2;
constexpr uint8_t kOpSep = 0xE2;
constexpr size_t kMaxStreamBytes = 8192;

bool TileCoordLess(const EventOverlayTile& a, const EventOverlayTile& b) {
  return std::tie(a.y, a.x) < std::tie(b.y, b.x);
}

bool ValidOverlayCoord(int x, int y) {
  return x >= 0 && x < kEventOverlayGridSize && y >= 0 &&
         y < kEventOverlayGridSize;
}

uint16_t ReadLe16(const std::vector<uint8_t>& data, size_t offset) {
  return static_cast<uint16_t>(data[offset] | (data[offset + 1] << 8));
}

size_t LoRomSnesToPc(uint32_t snes) {
  return static_cast<size_t>(((snes & 0x7F0000u) >> 1) | (snes & 0x7FFFu));
}

bool TryRecordWramWrite(uint16_t wram_addr, uint16_t tile_id,
                        MapEventOverlay* overlay) {
  if (wram_addr < kEventOverlayWramBase || wram_addr > kEventOverlayWramEnd ||
      (wram_addr & 1u) != 0) {
    return false;
  }
  const int tile_index = (wram_addr - kEventOverlayWramBase) / 2;
  const int x = tile_index % kEventOverlayGridSize;
  const int y = tile_index / kEventOverlayGridSize;
  if (!ValidOverlayCoord(x, y)) {
    return false;
  }
  overlay->SetTile(x, y, tile_id, /*mark_dirty=*/false);
  return true;
}

}  // namespace

const EventOverlayTile* MapEventOverlay::FindTile(int x, int y) const {
  if (!ValidOverlayCoord(x, y)) {
    return nullptr;
  }
  const uint8_t tx = static_cast<uint8_t>(x);
  const uint8_t ty = static_cast<uint8_t>(y);
  for (const auto& tile : tiles) {
    if (tile.x == tx && tile.y == ty) {
      return &tile;
    }
  }
  return nullptr;
}

EventOverlayTile* MapEventOverlay::FindMutableTile(int x, int y) {
  if (!ValidOverlayCoord(x, y)) {
    return nullptr;
  }
  const uint8_t tx = static_cast<uint8_t>(x);
  const uint8_t ty = static_cast<uint8_t>(y);
  for (auto& tile : tiles) {
    if (tile.x == tx && tile.y == ty) {
      return &tile;
    }
  }
  return nullptr;
}

bool MapEventOverlay::SetTile(int x, int y, uint16_t tile_id, bool mark_dirty) {
  if (!ValidOverlayCoord(x, y)) {
    return false;
  }
  if (auto* existing = FindMutableTile(x, y)) {
    if (existing->tile_id == tile_id) {
      return false;
    }
    existing->tile_id = tile_id;
    if (mark_dirty) {
      dirty = true;
    }
    return true;
  }
  EventOverlayTile entry;
  entry.x = static_cast<uint8_t>(x);
  entry.y = static_cast<uint8_t>(y);
  entry.tile_id = tile_id;
  auto it = std::lower_bound(tiles.begin(), tiles.end(), entry, TileCoordLess);
  tiles.insert(it, entry);
  if (mark_dirty) {
    dirty = true;
  }
  return true;
}

bool MapEventOverlay::EraseTile(int x, int y, bool mark_dirty) {
  if (!ValidOverlayCoord(x, y)) {
    return false;
  }
  const uint8_t tx = static_cast<uint8_t>(x);
  const uint8_t ty = static_cast<uint8_t>(y);
  const auto it = std::find_if(tiles.begin(), tiles.end(),
                               [tx, ty](const EventOverlayTile& tile) {
                                 return tile.x == tx && tile.y == ty;
                               });
  if (it == tiles.end()) {
    return false;
  }
  tiles.erase(it);
  if (mark_dirty) {
    dirty = true;
  }
  return true;
}

void MapEventOverlay::Clear(bool mark_dirty) {
  const bool had_content =
      !tiles.empty() || has_unparsed_code || !raw_bytes.empty();
  tiles.clear();
  has_unparsed_code = false;
  raw_bytes.clear();
  if (mark_dirty && had_content) {
    dirty = true;
  }
}

void MapEventOverlay::SortCanonical() {
  std::stable_sort(tiles.begin(), tiles.end(), TileCoordLess);
  std::vector<EventOverlayTile> deduped;
  deduped.reserve(tiles.size());
  for (const auto& tile : tiles) {
    if (!deduped.empty() && deduped.back().x == tile.x &&
        deduped.back().y == tile.y) {
      // Keep the latest store for duplicate coordinates.
      deduped.back().tile_id = tile.tile_id;
    } else {
      deduped.push_back(tile);
    }
  }
  tiles = std::move(deduped);
}

MapEventOverlay DecodeEventOverlayStream(const Rom& rom, int map_id) {
  MapEventOverlay overlay;
  if (!rom.is_loaded() || map_id < 0 || map_id >= kEventOverlayTableMapCount) {
    return overlay;
  }
  const auto& data = rom.vector();
  if (data.size() <= static_cast<size_t>(kOverlayData1)) {
    return overlay;
  }

  uint32_t snes_address = 0;
  if (data[kOverlayData1] == kOpRtl) {
    const size_t ptr_offset =
        static_cast<size_t>(kOverlayData2) + static_cast<size_t>(map_id) * 3u;
    const size_t table_end =
        static_cast<size_t>(kOverlayData2) +
        static_cast<size_t>(kEventOverlayTableMapCount) * 3u;
    if (ptr_offset + 3u > table_end || ptr_offset + 3u > data.size()) {
      return overlay;
    }
    snes_address = static_cast<uint32_t>(data[ptr_offset]) |
                   (static_cast<uint32_t>(data[ptr_offset + 1]) << 8) |
                   (static_cast<uint32_t>(data[ptr_offset + 2]) << 16);
  } else {
    const size_t ptr_offset = static_cast<size_t>(kOverlayPointers) +
                              static_cast<size_t>(map_id) * 2u;
    if (ptr_offset + 2u > data.size()) {
      return overlay;
    }
    const uint16_t addr16 = ReadLe16(data, ptr_offset);
    snes_address = (static_cast<uint32_t>(kOverlayPointersBank) << 16) | addr16;
  }

  // LoROM ROM offsets reside in $8000-$FFFF of their bank. A zero or <$8000
  // pointer indicates no ROM overlay stream for this slot.
  if ((snes_address & 0x8000u) == 0) {
    return overlay;
  }

  size_t pc = LoRomSnesToPc(snes_address);
  if (pc >= data.size()) {
    return overlay;
  }

  uint16_t acc = 0;
  uint16_t x_reg = 0;
  while (pc < data.size() && overlay.raw_bytes.size() < kMaxStreamBytes) {
    const uint8_t op = data[pc];
    if (op == kOpRtl || op == kOpRts) {
      overlay.raw_bytes.push_back(op);
      break;
    }

    switch (op) {
      case kOpLdaImm: {
        if (pc + 2 >= data.size()) {
          overlay.has_unparsed_code = true;
          overlay.raw_bytes.push_back(op);
          pc = data.size();
          break;
        }
        overlay.raw_bytes.push_back(op);
        overlay.raw_bytes.push_back(data[pc + 1]);
        overlay.raw_bytes.push_back(data[pc + 2]);
        acc = ReadLe16(data, pc + 1);
        pc += 3;
        break;
      }
      case kOpLdxImm: {
        if (pc + 2 >= data.size()) {
          overlay.has_unparsed_code = true;
          overlay.raw_bytes.push_back(op);
          pc = data.size();
          break;
        }
        overlay.raw_bytes.push_back(op);
        overlay.raw_bytes.push_back(data[pc + 1]);
        overlay.raw_bytes.push_back(data[pc + 2]);
        x_reg = ReadLe16(data, pc + 1);
        pc += 3;
        break;
      }
      case kOpIncA: {
        overlay.raw_bytes.push_back(op);
        acc = static_cast<uint16_t>(acc + 1);
        pc += 1;
        break;
      }
      case kOpStaAbs: {
        if (pc + 2 >= data.size()) {
          overlay.has_unparsed_code = true;
          overlay.raw_bytes.push_back(op);
          pc = data.size();
          break;
        }
        overlay.raw_bytes.push_back(op);
        overlay.raw_bytes.push_back(data[pc + 1]);
        overlay.raw_bytes.push_back(data[pc + 2]);
        const uint16_t addr = ReadLe16(data, pc + 1);
        if (!TryRecordWramWrite(addr, acc, &overlay)) {
          overlay.has_unparsed_code = true;
        }
        pc += 3;
        break;
      }
      case kOpStaAbsX: {
        if (pc + 2 >= data.size()) {
          overlay.has_unparsed_code = true;
          overlay.raw_bytes.push_back(op);
          pc = data.size();
          break;
        }
        overlay.raw_bytes.push_back(op);
        overlay.raw_bytes.push_back(data[pc + 1]);
        overlay.raw_bytes.push_back(data[pc + 2]);
        const uint16_t base_addr = ReadLe16(data, pc + 1);
        const uint16_t eff_addr = static_cast<uint16_t>(base_addr + x_reg);
        if (!TryRecordWramWrite(eff_addr, acc, &overlay)) {
          overlay.has_unparsed_code = true;
        }
        pc += 3;
        break;
      }
      default: {
        overlay.has_unparsed_code = true;
        // Stop on uninitialized zero filler (BRK sequences) without consuming
        // unrelated ROM regions.
        if (op == 0x00 && (pc + 1 >= data.size() || data[pc + 1] == 0x00)) {
          pc = data.size();
          break;
        }
        size_t instr_len = 1;
        if (op == kOpRep || op == kOpSep) {
          instr_len = 2;
        } else if (op == kOpJsr || op == kOpJmp) {
          instr_len = 3;
        } else if (op == kOpStaLong || op == kOpJsl) {
          instr_len = 4;
        }
        const size_t avail = std::min(instr_len, data.size() - pc);
        for (size_t i = 0; i < avail; ++i) {
          overlay.raw_bytes.push_back(data[pc + i]);
        }
        pc += avail;
        break;
      }
    }
  }

  overlay.SortCanonical();
  overlay.dirty = false;
  return overlay;
}

std::vector<uint8_t> EncodeEventOverlayStream(const MapEventOverlay& overlay) {
  std::vector<EventOverlayTile> sorted;
  sorted.reserve(overlay.tiles.size());
  for (const auto& tile : overlay.tiles) {
    if (ValidOverlayCoord(tile.x, tile.y)) {
      sorted.push_back(tile);
    }
  }
  std::stable_sort(sorted.begin(), sorted.end(), TileCoordLess);

  std::vector<uint8_t> out;
  out.reserve(sorted.size() * 6 + 1);
  bool has_acc = false;
  uint16_t cur_acc = 0;
  for (const auto& tile : sorted) {
    const uint16_t target = tile.tile_id;
    if (!has_acc) {
      out.push_back(kOpLdaImm);
      out.push_back(static_cast<uint8_t>(target & 0xFF));
      out.push_back(static_cast<uint8_t>((target >> 8) & 0xFF));
      cur_acc = target;
      has_acc = true;
    } else if (target == cur_acc) {
      // Reuse accumulator value.
    } else if (target == static_cast<uint16_t>(cur_acc + 1)) {
      out.push_back(kOpIncA);
      cur_acc = target;
    } else {
      out.push_back(kOpLdaImm);
      out.push_back(static_cast<uint8_t>(target & 0xFF));
      out.push_back(static_cast<uint8_t>((target >> 8) & 0xFF));
      cur_acc = target;
    }

    const uint16_t wram_addr = static_cast<uint16_t>(
        kEventOverlayWramBase +
        (static_cast<int>(tile.y) * kEventOverlayGridSize +
         static_cast<int>(tile.x)) *
            2);
    out.push_back(kOpStaAbs);
    out.push_back(static_cast<uint8_t>(wram_addr & 0xFF));
    out.push_back(static_cast<uint8_t>((wram_addr >> 8) & 0xFF));
  }
  out.push_back(kOpRtl);
  return out;
}

std::vector<uint8_t> SerializeEventOverlayMapBytes(
    const MapEventOverlay& overlay) {
  if (!overlay.dirty) {
    if (overlay.has_unparsed_code && !overlay.raw_bytes.empty()) {
      return overlay.raw_bytes;
    }
    if (!overlay.raw_bytes.empty() && overlay.raw_bytes.back() == kOpRtl) {
      return overlay.raw_bytes;
    }
  }
  return EncodeEventOverlayStream(overlay);
}

}  // namespace yaze::zelda3
