#include "door_position.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace yaze {
namespace zelda3 {

namespace {

constexpr int TilemapOffsetToTileX(uint16_t offset) {
  return static_cast<int>((offset % 0x80) / 2);
}

constexpr int TilemapOffsetToTileY(uint16_t offset) {
  return static_cast<int>(offset / 0x80);
}

constexpr std::array<uint16_t, 12> kNorthDoorTilemapOffsets = {
    0x021C, 0x023C, 0x025C, 0x039C, 0x03BC, 0x03DC,
    0x121C, 0x123C, 0x125C, 0x139C, 0x13BC, 0x13DC};

constexpr std::array<uint16_t, 12> kSouthDoorTilemapOffsets = {
    0x0D1C, 0x0D3C, 0x0D5C, 0x0B9C, 0x0BBC, 0x0BDC,
    0x1D1C, 0x1D3C, 0x1D5C, 0x1B9C, 0x1BBC, 0x1BDC};

constexpr std::array<uint16_t, 12> kWestDoorTilemapOffsets = {
    0x0784, 0x0F84, 0x1784, 0x078A, 0x0F8A, 0x178A,
    0x07C4, 0x0FC4, 0x17C4, 0x07CA, 0x0FCA, 0x17CA};

constexpr std::array<uint16_t, 12> kEastDoorTilemapOffsets = {
    0x07B4, 0x0FB4, 0x17B4, 0x07AE, 0x0FAE, 0x17AE,
    0x07F4, 0x0FF4, 0x17F4, 0x07EE, 0x0FEE, 0x17EE};

const std::array<uint16_t, 12>& DoorTilemapOffsets(DoorDirection direction) {
  switch (direction) {
    case DoorDirection::North:
      return kNorthDoorTilemapOffsets;
    case DoorDirection::South:
      return kSouthDoorTilemapOffsets;
    case DoorDirection::West:
      return kWestDoorTilemapOffsets;
    case DoorDirection::East:
      return kEastDoorTilemapOffsets;
  }

  return kNorthDoorTilemapOffsets;
}

}  // namespace

// ROM addresses for door position tables (PC addresses, bank $00)
// Each direction has TWO consecutive tables for a total of 12 positions:
//   - Positions 0-5: Wall table (outer edges of room)
//   - Positions 6-11: Middle table (internal seams between quadrants)
//
// Table layout in ROM (consecutive in memory):
//   NorthWall ($997E): $021C,$023C,$025C,$039C,$03BC,$03DC (6 entries)
//   NorthMiddle ($998A): $121C,$123C,$125C,$139C,$13BC,$13DC (6 entries)
//   SouthMiddle ($9996): $0D1C,$0D3C,$0D5C,$0B9C,$0BBC,$0BDC,$1D1C,$1D3C,$1D5C (9 entries)
//   LowerLayerEntrance ($99A8): $1B9C,$1BBC,$1BDC (3 entries)
//   WestWall ($99AE): $0784,$0F84,$1784,$078A,$0F8A,$178A (6 entries)
//   WestMiddle ($99BA): $07C4,$0FC4,$17C4,$07CA,$0FCA,$17CA (6 entries)
//   EastMiddle ($99C6): $07B4,$0FB4,$17B4,$07AE,$0FAE,$17AE (6 entries)
//   EastWall ($99D2): $07F4,$0FF4,$17F4,$07EE,$0FEE,$17EE (6 entries)
//
// VRAM offset to editor-room tile conversion:
//   room_x = (offset % 0x80) / 2
//   room_y = (offset / 0x80)
// The editor's 64x64 room canvas already operates in room-space, so the
// vertical margin from the VRAM tables must not be subtracted a second time.
//
// Room layout: 64x64 tiles divided into 4 quadrants (32x32 each)
// X positions for N/S doors: 14, 30, 46 (left/center/right)
// Y positions for E/W doors: 15, 31, 47 (distributed across 64 tiles)
[[maybe_unused]] constexpr int kDoorPosNorthAddr = 0x197E;
[[maybe_unused]] constexpr int kDoorPosSouthAddr = 0x198A;
[[maybe_unused]] constexpr int kDoorPosWestAddr = 0x1996;
[[maybe_unused]] constexpr int kDoorPosEastAddr = 0x19A2;

std::vector<int> DoorPositionManager::GetSnapPositions(
    DoorDirection direction) {
  // Return valid placement rows/columns based on the actual ROM tilemap tables.
  // Outer and inner sections share the same three positions along their moving axis.
  switch (direction) {
    case DoorDirection::North:
      return {14, 30, 46};
    case DoorDirection::South:
      return {14, 30, 46};
    case DoorDirection::West:
      return {15, 31, 47};
    case DoorDirection::East:
      return {15, 31, 47};
  }
  return {};
}

uint8_t DoorPositionManager::SnapToNearestPosition(int canvas_x, int canvas_y,
                                                   DoorDirection direction) {
  // First detect which section (outer wall vs inner seam) we're on
  DoorDirection detected_dir;
  bool is_inner = false;
  if (!DetectWallSection(canvas_x, canvas_y, detected_dir, is_inner)) {
    // Fallback: use outer wall positions
    is_inner = false;
  }

  // Get the starting position index for this section
  uint8_t start_pos = GetSectionStartPosition(direction, is_inner);

  // Convert canvas pixels to tile coordinates
  int tile_x = canvas_x / kTileSize;
  int tile_y = canvas_y / kTileSize;

  // Determine which coordinate to snap based on direction
  // For North/South walls, we snap the X position (horizontal placement)
  // For East/West walls, we snap the Y position (vertical placement)
  int coord =
      (direction == DoorDirection::North || direction == DoorDirection::South)
          ? tile_x
          : tile_y;

  // Get valid snap positions for this direction
  auto valid_positions = GetSnapPositions(direction);
  if (valid_positions.empty()) {
    return start_pos;  // Fallback
  }

  // Find the nearest valid X/Y position (index 0, 1, or 2)
  int nearest_idx = 0;
  int min_dist = std::abs(coord - valid_positions[0]);
  for (size_t i = 1; i < valid_positions.size(); ++i) {
    int dist = std::abs(coord - valid_positions[i]);
    if (dist < min_dist) {
      min_dist = dist;
      nearest_idx = static_cast<int>(i);
    }
  }

  // Return position index offset by section start
  // Positions 0,1,2 and 3,4,5 have same X coords but different Y for layer variation
  // For simplicity, we return the base position (0,1,2 offset by start_pos)
  return static_cast<uint8_t>(start_pos + nearest_idx);
}

bool DoorPositionManager::IsManualSurround(uint8_t position,
                                           DoorDirection direction,
                                           DoorType type, int object_id, int x,
                                           int y, int size) {
  const int code = static_cast<uint8_t>(type);
  if (size < 0 || size > 1 || position >= 12 || code == 0x12 || code == 0x14 ||
      code == 0x16) {
    return false;
  }
  const bool horizontal =
      direction == DoorDirection::North || direction == DoorDirection::South;
  const bool jamb = horizontal ? (object_id == 0x05 || object_id == 0x06 ||
                                  object_id == 0x3A || object_id == 0x3B)
                               : (object_id == 0x65 || object_id == 0x66 ||
                                  object_id == 0x76 || object_id == 0x77 ||
                                  object_id == 0x81 || object_id == 0x82);
  if (!jamb)
    return false;
  auto matches = [&](uint8_t pos, DoorDirection face) {
    const auto [tx, ty] = PositionToTileCoords(pos, face);
    const int along = horizontal ? x - tx : y - ty;
    const int across = horizontal ? y - ty : x - tx;
    const int offset =
        face == DoorDirection::North || face == DoorDirection::West ? -1 : 1;
    return std::abs(across - offset) <= 1 &&
           (std::abs(along + 1) <= 1 || std::abs(along - 3) <= 1);
  };
  if (matches(position, direction))
    return true;
  if (position < 6)
    return false;
  if (direction == DoorDirection::North)
    return matches(position - 6, DoorDirection::South);
  if (direction == DoorDirection::West)
    return matches(position - 6, DoorDirection::East);
  return false;
}

std::pair<int, int> DoorPositionManager::PositionToTileCoords(
    uint8_t position, DoorDirection direction) {
  int pos_idx = position & 0x0F;
  if (pos_idx > 11) {
    pos_idx = 11;
  }

  const uint16_t offset = DoorTilemapOffsets(direction)[pos_idx];
  return {TilemapOffsetToTileX(offset), TilemapOffsetToTileY(offset)};
}

std::pair<int, int> DoorPositionManager::PositionToRenderTileCoords(
    uint8_t position, DoorDirection direction) {
  auto [tile_x, tile_y] = PositionToTileCoords(position, direction);
  if (direction == DoorDirection::South) {
    // USDASM RoomDraw_OneSidedShutters_South ($01:AABB) writes through
    // $CB/$D7/$DA, i.e. rows y+1..y+3 from DoorTilemapPositions_South*.
    ++tile_y;
  } else if (direction == DoorDirection::East) {
    // USDASM RoomDraw_OneSidedShutters_East ($01:AC13) advances the
    // tilemap destination by one word before writing its three columns.
    ++tile_x;
  }
  return {tile_x, tile_y};
}

std::pair<int, int> DoorPositionManager::PositionToPixelCoords(
    uint8_t position, DoorDirection direction) {
  auto [tile_x, tile_y] = PositionToTileCoords(position, direction);
  return {tile_x * kTileSize, tile_y * kTileSize};
}

std::pair<int, int> DoorPositionManager::PositionToRenderPixelCoords(
    uint8_t position, DoorDirection direction) {
  auto [tile_x, tile_y] = PositionToRenderTileCoords(position, direction);
  return {tile_x * kTileSize, tile_y * kTileSize};
}

int DoorPositionManager::GetWallEdge(DoorDirection direction) {
  switch (direction) {
    case DoorDirection::North:
      return 0;
    case DoorDirection::South:
      return kRoomHeightTiles - 3;  // 3 tiles from bottom for door height
    case DoorDirection::West:
      return 0;
    case DoorDirection::East:
      return kRoomWidthTiles - 3;  // 3 tiles from right for door width
  }
  return 0;
}

bool DoorPositionManager::IsValidPosition(uint8_t position,
                                          DoorDirection direction) {
  // ALTTP's door position tables expose 12 usable entries per direction:
  // 0-5 for one section and 6-11 for the paired wall/seam section.
  if (position >= DoorTilemapOffsets(direction).size()) {
    return false;
  }

  auto dims = GetDoorDimensions(direction);
  auto [tile_x, tile_y] = PositionToRenderTileCoords(position, direction);

  return tile_x >= 0 && tile_y >= 0 &&
         tile_x + dims.width_tiles <= kRoomWidthTiles &&
         tile_y + dims.height_tiles <= kRoomHeightTiles;
}

bool DoorPositionManager::DetectWallFromPosition(int canvas_x, int canvas_y,
                                                 DoorDirection& out_direction) {
  // Convert to tile coordinates
  int tile_x = canvas_x / kTileSize;
  int tile_y = canvas_y / kTileSize;

  // Check each wall edge with threshold
  int threshold = kWallDetectionThreshold;

  // North wall (top edge)
  if (tile_y < threshold) {
    out_direction = DoorDirection::North;
    return true;
  }

  // South wall (bottom edge)
  if (tile_y >= kRoomHeightTiles - threshold) {
    out_direction = DoorDirection::South;
    return true;
  }

  // West wall (left edge)
  if (tile_x < threshold) {
    out_direction = DoorDirection::West;
    return true;
  }

  // East wall (right edge)
  if (tile_x >= kRoomWidthTiles - threshold) {
    out_direction = DoorDirection::East;
    return true;
  }

  return false;
}

bool DoorPositionManager::DetectWallSection(int canvas_x, int canvas_y,
                                            DoorDirection& out_direction,
                                            bool& out_is_inner) {
  // Convert to tile coordinates
  int tile_x = canvas_x / kTileSize;
  int tile_y = canvas_y / kTileSize;

  // Room is 64x64 tiles, divided into 4 quadrants at tile 32
  constexpr int kMiddleSeam = 32;
  constexpr int kSeamThreshold = 6;  // Detection range around seam
  int threshold = kWallDetectionThreshold;

  // Check outer walls first (edges of room)
  // North wall (top edge)
  if (tile_y < threshold) {
    out_direction = DoorDirection::North;
    out_is_inner = false;
    return true;
  }

  // South wall (bottom edge)
  if (tile_y >= kRoomHeightTiles - threshold) {
    out_direction = DoorDirection::South;
    out_is_inner = false;  // South outer wall = positions 6-11
    return true;
  }

  // West wall (left edge)
  if (tile_x < threshold) {
    out_direction = DoorDirection::West;
    out_is_inner = false;
    return true;
  }

  // East wall (right edge)
  if (tile_x >= kRoomWidthTiles - threshold) {
    out_direction = DoorDirection::East;
    out_is_inner = false;  // East outer wall = positions 6-11
    return true;
  }

  // Check inner seams (middle of room between quadrants)
  // Horizontal seam at Y=32 (between top and bottom quadrants)
  if (std::abs(tile_y - kMiddleSeam) < kSeamThreshold) {
    // Determine if North or South based on which side of seam
    if (tile_y < kMiddleSeam) {
      out_direction = DoorDirection::North;
    } else {
      out_direction = DoorDirection::South;
    }
    out_is_inner = true;
    return true;
  }

  // Vertical seam at X=32 (between left and right quadrants)
  if (std::abs(tile_x - kMiddleSeam) < kSeamThreshold) {
    // Determine if West or East based on which side of seam
    if (tile_x < kMiddleSeam) {
      out_direction = DoorDirection::West;
    } else {
      out_direction = DoorDirection::East;
    }
    out_is_inner = true;
    return true;
  }

  return false;
}

uint8_t DoorPositionManager::GetSectionStartPosition(DoorDirection direction,
                                                     bool is_inner) {
  // Position ranges per direction:
  // - North: Outer (0-5), Inner (6-11)
  // - South: Inner (0-5), Outer (6-11)  <- inverted!
  // - West:  Outer (0-5), Inner (6-11)
  // - East:  Inner (0-5), Outer (6-11)  <- inverted!
  switch (direction) {
    case DoorDirection::North:
    case DoorDirection::West:
      return is_inner ? 6 : 0;

    case DoorDirection::South:
    case DoorDirection::East:
      // South/East have inverted mapping
      return is_inner ? 0 : 6;
  }
  return 0;
}

std::pair<uint8_t, uint8_t> DoorPositionManager::EncodeDoorBytes(
    uint8_t position, DoorType type, DoorDirection direction) {
  // Byte 1: position in bits 4-7, direction in bits 0-1
  // This matches FromRomBytes decoding: position = (b1 >> 4) & 0x0F,
  //                                      direction = b1 & 0x03
  uint8_t byte1 =
      ((position & 0x0F) << 4) | (static_cast<uint8_t>(direction) & 0x03);

  // Byte 2: door type (full byte, values 0x00, 0x02, 0x04, etc.)
  uint8_t byte2 = static_cast<uint8_t>(type);

  return {byte1, byte2};
}

std::tuple<int, int, int, int> DoorPositionManager::GetDoorBounds(
    uint8_t position, DoorDirection direction) {
  auto [pixel_x, pixel_y] = PositionToRenderPixelCoords(position, direction);
  auto dims = GetDoorDimensions(direction);

  return {pixel_x, pixel_y, dims.width_pixels(), dims.height_pixels()};
}

std::tuple<int, int, int, int> DoorPositionManager::GetDoorEditorBounds(
    uint8_t position, DoorDirection direction, DoorType type) {
  auto [tile_x, tile_y] = PositionToTileCoords(position, direction);
  const auto footprint = GetEditorDoorFootprint(direction, type);
  tile_x += footprint.offset_x_tiles;
  tile_y += footprint.offset_y_tiles;

  return {tile_x * kTileSize, tile_y * kTileSize,
          footprint.width_tiles * kTileSize,
          footprint.height_tiles * kTileSize};
}

}  // namespace zelda3
}  // namespace yaze
