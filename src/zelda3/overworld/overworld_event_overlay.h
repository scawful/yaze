#ifndef YAZE_ZELDA3_OVERWORLD_OVERWORLD_EVENT_OVERLAY_H_
#define YAZE_ZELDA3_OVERWORLD_OVERWORLD_EVENT_OVERLAY_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "rom/rom.h"

namespace yaze::zelda3 {

inline constexpr int kEventOverlayGridSize = 64;
inline constexpr int kEventOverlayTableMapCount = 0xA0;
inline constexpr uint16_t kEventOverlayWramBase = 0x2000;
inline constexpr uint16_t kEventOverlayWramEnd = 0x3FFE;

struct EventOverlayTile {
  uint8_t x = 0;
  uint8_t y = 0;
  uint16_t tile_id = 0;

  bool operator==(const EventOverlayTile& other) const = default;
};

struct MapEventOverlay {
  std::vector<EventOverlayTile> tiles;
  bool dirty = false;
  bool has_unparsed_code = false;
  std::vector<uint8_t> raw_bytes;

  bool empty() const { return tiles.empty(); }
  size_t size() const { return tiles.size(); }

  const EventOverlayTile* FindTile(int x, int y) const;
  EventOverlayTile* FindMutableTile(int x, int y);

  bool SetTile(int x, int y, uint16_t tile_id, bool mark_dirty = true);
  bool EraseTile(int x, int y, bool mark_dirty = true);
  void Clear(bool mark_dirty = true);
  void SortCanonical();

  bool operator==(const MapEventOverlay& other) const = default;
};

// Decodes the per-map Tile16 event overlay stream (drawbridge, waterfall,
// dam, gates, holes). Supports both ZScream custom 24-bit tables
// (rom[kOverlayData1] == 0x6B -> kOverlayData2 + map_id * 3) and vanilla
// bank $0E 16-bit pointer tables (kOverlayPointers + map_id * 2).
MapEventOverlay DecodeEventOverlayStream(const Rom& rom, int map_id);

// Encodes a compact 65816 event overlay stream ending in 0x6B (RTL).
std::vector<uint8_t> EncodeEventOverlayStream(const MapEventOverlay& overlay);

// Serializes bytes for ROM storage: preserves raw_bytes for unedited/unparsed
// custom streams and encodes canonical compact streams otherwise.
std::vector<uint8_t> SerializeEventOverlayMapBytes(
    const MapEventOverlay& overlay);

}  // namespace yaze::zelda3

#endif  // YAZE_ZELDA3_OVERWORLD_OVERWORLD_EVENT_OVERLAY_H_
