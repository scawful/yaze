#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_MOVABLE_BLOCK_OVERLAY_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_MOVABLE_BLOCK_OVERLAY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/dungeon/dungeon_canvas_transform.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::editor {

// Pushable blocks drawn by RoomDraw_PushableBlock ($01:B4D6) always occupy a
// 2x2 tile (16x16 room-pixel) footprint at (x * 8, y * 8).
inline constexpr float kMovableBlockFootprintPixels = 16.0f;

struct MovableBlockOverlayEntry {
  size_t object_index = 0;
  uint8_t tile_x = 0;
  uint8_t tile_y = 0;
  float pixel_x = 0.0f;
  float pixel_y = 0.0f;
  float width_px = kMovableBlockFootprintPixels;
  float height_px = kMovableBlockFootprintPixels;
  uint8_t draw_layer = 0;      // Bit 13: 0 = Upper (BG1), 1 = Lower (BG2)
  uint8_t behavior_layer = 0;  // Bit 14: 0 = Upper, 1 = Lower pit/collision
  int table_slot = zelda3::RoomObject::kBlockLoadOrderNew;
};

struct MovableBlockBadgeRect {
  ImVec2 min{0.0f, 0.0f};
  ImVec2 max{0.0f, 0.0f};
  bool visible = false;
};

struct MovableBlockHoverDescription {
  std::string title;
  std::string summary;
  std::string details;
};

// Returns true only for actual pushable-block entries from the special
// push-block table (ObjectOption::Block), excluding static room-stream "Block"
// objects, synthetic IDs without the Block flag, and torches.
[[nodiscard]] inline bool IsActualPushableBlock(
    const zelda3::RoomObject& object) {
  const zelda3::ObjectOption options = object.options();
  return (options & zelda3::ObjectOption::Block) !=
             zelda3::ObjectOption::Nothing &&
         (options & zelda3::ObjectOption::Torch) ==
             zelda3::ObjectOption::Nothing;
}

[[nodiscard]] inline std::vector<MovableBlockOverlayEntry>
CollectActualPushableBlocks(const std::vector<zelda3::RoomObject>& objects) {
  std::vector<MovableBlockOverlayEntry> entries;
  for (size_t i = 0; i < objects.size(); ++i) {
    const auto& obj = objects[i];
    if (!IsActualPushableBlock(obj)) {
      continue;
    }
    entries.push_back(MovableBlockOverlayEntry{
        .object_index = i,
        .tile_x = obj.x_,
        .tile_y = obj.y_,
        .pixel_x = static_cast<float>(obj.x_) * 8.0f,
        .pixel_y = static_cast<float>(obj.y_) * 8.0f,
        .width_px = kMovableBlockFootprintPixels,
        .height_px = kMovableBlockFootprintPixels,
        .draw_layer = obj.GetLayerValue(),
        .behavior_layer = obj.block_behavior_layer(),
        .table_slot = obj.block_load_order(),
    });
  }
  return entries;
}

[[nodiscard]] inline std::vector<MovableBlockOverlayEntry>
CollectActualPushableBlocks(const zelda3::Room& room) {
  return CollectActualPushableBlocks(room.GetTileObjects());
}

// Computes a subtle, compact corner badge tucked strictly inside the block's
// screen footprint so it never expands bounds, alters hitboxes, or obscures
// most of the block's tile art.
[[nodiscard]] inline MovableBlockBadgeRect ComputeMovableBlockBadgeRect(
    const ImVec2& block_min, const ImVec2& block_max) {
  const float block_w = block_max.x - block_min.x;
  const float block_h = block_max.y - block_min.y;
  const float block_side = std::min(block_w, block_h);
  if (block_side < 6.0f) {
    return MovableBlockBadgeRect{block_min, block_min, false};
  }

  const float inset = std::clamp(block_side * 0.06f, 1.0f, 2.0f);
  const float max_inner_side = std::max(0.0f, block_side - inset * 2.0f);
  const float badge_side =
      std::min(std::clamp(block_side * 0.44f, 5.0f, 12.0f), max_inner_side);
  if (badge_side < 4.0f) {
    return MovableBlockBadgeRect{block_min, block_min, false};
  }

  const float max_x = block_max.x - inset;
  const float min_y = block_min.y + inset;
  return MovableBlockBadgeRect{
      .min = ImVec2(max_x - badge_side, min_y),
      .max = ImVec2(max_x, min_y + badge_side),
      .visible = true,
  };
}

// Finds the topmost actual pushable block under `mouse_pos` within the clipped
// canvas viewport, using each block's exact 16x16 room-pixel footprint.
[[nodiscard]] inline std::optional<size_t> FindHoveredMovableBlock(
    const std::vector<MovableBlockOverlayEntry>& entries,
    const DungeonCanvasTransform& transform, const ImVec2& mouse_pos,
    const ImVec2& canvas_min, const ImVec2& canvas_max) {
  if (mouse_pos.x < canvas_min.x || mouse_pos.x >= canvas_max.x ||
      mouse_pos.y < canvas_min.y || mouse_pos.y >= canvas_max.y) {
    return std::nullopt;
  }

  std::optional<size_t> hovered_index;
  for (size_t i = 0; i < entries.size(); ++i) {
    const auto& entry = entries[i];
    const ImVec2 block_min =
        transform.RoomPixelsToScreen(ImVec2(entry.pixel_x, entry.pixel_y));
    const ImVec2 block_max = transform.RoomPixelsToScreen(ImVec2(
        entry.pixel_x + entry.width_px, entry.pixel_y + entry.height_px));
    const ImVec2 clipped_min(std::max(block_min.x, canvas_min.x),
                             std::max(block_min.y, canvas_min.y));
    const ImVec2 clipped_max(std::min(block_max.x, canvas_max.x),
                             std::min(block_max.y, canvas_max.y));
    if (clipped_max.x <= clipped_min.x || clipped_max.y <= clipped_min.y) {
      continue;
    }
    if (mouse_pos.x >= clipped_min.x && mouse_pos.x < clipped_max.x &&
        mouse_pos.y >= clipped_min.y && mouse_pos.y < clipped_max.y) {
      hovered_index = i;
    }
  }
  return hovered_index;
}

[[nodiscard]] inline const char* FormatMovableBlockDrawLayer(
    uint8_t draw_layer) {
  switch (draw_layer) {
    case 0:
      return "Upper (BG1)";
    case 1:
      return "Lower (BG2)";
    default:
      return "Invalid";
  }
}

[[nodiscard]] inline const char* FormatMovableBlockBehaviorLayer(
    uint8_t behavior_layer) {
  return (behavior_layer & 0x01) != 0 ? "Lower" : "Upper";
}

[[nodiscard]] inline MovableBlockHoverDescription
BuildMovableBlockHoverDescription(const MovableBlockOverlayEntry& entry) {
  MovableBlockHoverDescription desc;
  desc.title = "Pushable Block";
  desc.summary = "Movable block from room push-block table";
  const std::string slot_text = entry.table_slot >= 0
                                    ? absl::StrFormat("#%d", entry.table_slot)
                                    : std::string("Unsaved (new)");
  desc.details = absl::StrFormat(
      "Tile (%u, %u)  |  Draw: %s  |  Pit/Collision: %s  |  Table Slot: %s",
      entry.tile_x, entry.tile_y, FormatMovableBlockDrawLayer(entry.draw_layer),
      FormatMovableBlockBehaviorLayer(entry.behavior_layer), slot_text.c_str());
  return desc;
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_MOVABLE_BLOCK_OVERLAY_H_
