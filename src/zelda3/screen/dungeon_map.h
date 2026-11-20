#ifndef YAZE_APP_ZELDA3_SCREEN_DUNGEON_MAP_H
#define YAZE_APP_ZELDA3_SCREEN_DUNGEON_MAP_H

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/render/tilemap.h"
#include "core/rom_settings.h"
#include "rom/rom.h"

namespace yaze::zelda3 {

struct GameData;  // Forward declaration

constexpr int kDungeonMapRoomsPtr = 0x57605;  // 14 pointers of map data
constexpr int kDungeonMapFloors = 0x575D9;    // 14 words values

constexpr int kDungeonMapGfxPtr = 0x57BE4;  // 14 pointers of gfx data

// data start for floors/gfx MUST skip 575D9 to 57621 (pointers)
constexpr int kDungeonMapDataStart = 0x57039;
constexpr int kDungeonMapDataReservedStart = 0x575D9;
constexpr int kDungeonMapDataReservedEnd = 0x57620;
constexpr int kDungeonMapDataLimit = 0x57CE0;

// IF Byte = 0xB9 dungeon maps are not expanded
constexpr int kDungeonMapExpCheck = 0x56652;         // $0A:E652
constexpr int kDungeonMapTile16 = 0x57009;           // $0A:F009
constexpr int kDungeonMapTile16Expanded = 0x109010;  // $21:9010

inline int GetDungeonMapTile16Expanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kDungeonMapTile16Expanded,
      kDungeonMapTile16Expanded));
}

// 14 words values 0x000F = no boss
constexpr int kDungeonMapBossRooms = 0x56807;
constexpr int kDungeonMapBossFloors = 0x56E79;
constexpr int kTriforceVertices = 0x04FFD2;  // group of 3, X, Y ,Z
constexpr int kTriforceFaces = 0x04FFE4;     // group of 5

constexpr int kCrystalVertices = 0x04FF98;

constexpr int kNumDungeons = 14;
constexpr int kNumRooms = 25;
constexpr int kNumDungeonMapTile16 = 186;
constexpr int kNumDungeonMapTile16Expanded = 256;

struct DungeonMapTile16Layout {
  int pc_address;
  int template_count;
  bool relocated;
};

// Validate the ROM marker, complete artwork extent and fixed map-table owners.
// Loaders, selectors and writers must use the same resolved template count.
absl::StatusOr<DungeonMapTile16Layout> ResolveDungeonMapTile16Layout(
    const Rom& rom);

/**
 * @brief DungeonMap represents the map menu for a dungeon.
 */
struct DungeonMap {
  unsigned short boss_room = 0xFFFF;
  unsigned char nbr_of_floor = 0;
  unsigned char nbr_of_basement = 0;
  uint8_t floor_backdrop_flags = 0;
  std::vector<std::array<uint8_t, kNumRooms>> floor_rooms;
  std::vector<std::array<uint8_t, kNumRooms>> floor_gfx;

  DungeonMap(unsigned short boss_room, unsigned char nbr_of_floor,
             unsigned char nbr_of_basement,
             const std::vector<std::array<uint8_t, kNumRooms>>& floor_rooms,
             const std::vector<std::array<uint8_t, kNumRooms>>& floor_gfx,
             uint8_t floor_backdrop_flags = 0)
      : boss_room(boss_room),
        nbr_of_floor(nbr_of_floor),
        nbr_of_basement(nbr_of_basement),
        floor_backdrop_flags(floor_backdrop_flags),
        floor_rooms(floor_rooms),
        floor_gfx(floor_gfx) {}
};

using DungeonMapLabels =
    std::array<std::vector<std::array<std::string, kNumRooms>>, kNumDungeons>;

/**
 * @brief Load the dungeon maps from the ROM.
 *
 * @param rom
 * @param dungeon_map_labels
 * @return absl::StatusOr<std::vector<DungeonMap>>
 */
absl::StatusOr<std::vector<DungeonMap>> LoadDungeonMaps(
    Rom& rom, DungeonMapLabels& dungeon_map_labels);

// A complete, pure serialization plan. PC extents are half-open; payloads
// include both metadata and packed streams. Only SaveDungeonMaps applies it.
struct DungeonMapWrite {
  int pc_address;
  std::vector<uint8_t> data;
};
struct DungeonMapWritePlan {
  std::vector<DungeonMapWrite> writes;
};
absl::StatusOr<DungeonMapWritePlan> BuildDungeonMapWritePlan(
    const std::vector<DungeonMap>& dungeon_maps, size_t rom_size,
    bool relocated_tile16);

// Includes ROM layout-marker and relocated-artwork validation. Use this
// overload for save admission and write-range prediction.
absl::StatusOr<DungeonMapWritePlan> BuildDungeonMapWritePlan(
    Rom& rom, const std::vector<DungeonMap>& dungeon_maps);

/**
 * @brief Save the dungeon maps to the ROM.
 *
 * @param rom
 * @param dungeon_maps
 */
absl::Status SaveDungeonMaps(Rom& rom, std::vector<DungeonMap>& dungeon_maps);

/**
 * @brief Load the dungeon map tile16 from the ROM.
 *
 * @param tile16_blockset
 * @param rom
 * @param gfx_data
 * @param bin_mode
 */
absl::Status LoadDungeonMapTile16(gfx::Tilemap& tile16_blockset, Rom& rom,
                                  GameData* game_data,
                                  const std::vector<uint8_t>& gfx_data,
                                  bool bin_mode);

/**
 * @brief Save the dungeon map tile16 to the ROM.
 *
 * @param tile16_blockset
 * @param rom
 */
absl::Status SaveDungeonMapTile16(gfx::Tilemap& tile16_blockset, Rom& rom);

// Oracle of Secrets DMA's Dungeons/dungeon_maps.bin (8 KiB SNES 4bpp) over
// sheets 212-215. Four 128x32 8bpp sheets are 0x4000 bytes after conversion.
constexpr int kDungeonMapGfxSnesBytes = 0x2000;
constexpr int kDungeonMapGfx8bppBytes = 0x4000;

/**
 * @brief Load dungeon-map GFX from a SNES 4bpp BIN path into 8bpp sheet data.
 *
 * Writes the converted 8bpp buffer to gfx_8bpp (4 x 0x1000). Does not touch
 * ROM sheet storage; callers apply the pixels to Screen Editor bitmaps.
 */
absl::Status LoadDungeonMapGfxFromPath(const std::string& path,
                                       std::vector<uint8_t>& gfx_8bpp);

/**
 * @brief Pack 8bpp sheet pixels back to the 8 KiB SNES 4bpp BIN path.
 */
absl::Status SaveDungeonMapGfxToPath(const std::vector<uint8_t>& gfx_8bpp,
                                     const std::string& path);

/**
 * @brief Load the dungeon map gfx from a file dialog (legacy helper).
 */
absl::Status LoadDungeonMapGfxFromBinary(Rom& rom, GameData* game_data,
                                         gfx::Tilemap& tile16_blockset,
                                         std::array<gfx::Bitmap, 4>& sheets,
                                         std::vector<uint8_t>& gfx_bin_data);
}  // namespace yaze::zelda3

#endif  // YAZE_APP_ZELDA3_SCREEN_DUNGEON_MAP_H
