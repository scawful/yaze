#ifndef YAZE_APP_EDITOR_DUNGEON_WIDGETS_DUNGEON_ROOM_NAV_WIDGET_H
#define YAZE_APP_EDITOR_DUNGEON_WIDGETS_DUNGEON_ROOM_NAV_WIDGET_H

#include <functional>
#include <optional>
#include <string>

#include "zelda3/dungeon/dungeon_rom_addresses.h"

namespace yaze::editor {

// Small reusable widget that renders direct room entry and 4-way grid navigation.
// Intended for Workbench/toolbars (not tied to DungeonCanvasViewer).
class DungeonRoomNavWidget {
 public:
  enum class Direction { West, North, South, East };

  struct Neighbors {
    std::optional<int> west;
    std::optional<int> north;
    std::optional<int> south;
    std::optional<int> east;
  };

  static Neighbors GetNeighbors(int room_id,
                                int room_count = zelda3::kNumberOfRooms);

  // Returns the tooltip for a directional step button, including an explicit
  // disabled reason when the room sits on a grid edge or is out of range.
  static std::string GetDirectionTooltip(
      int room_id, Direction dir, int room_count = zelda3::kNumberOfRooms);

  // Draws a single-row navigation strip (hex room ID and W/N/S/E). Returns true if navigation
  // occurred (callback invoked).
  static bool Draw(const char* id, int room_id,
                   const std::function<void(int)>& on_navigate,
                   int room_count = zelda3::kNumberOfRooms);
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_WIDGETS_DUNGEON_ROOM_NAV_WIDGET_H
