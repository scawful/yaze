#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_RENDERING_HELPERS_H
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_RENDERING_HELPERS_H

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

#include "app/platform/sdl_compat.h"
#include "imgui/imgui.h"

namespace yaze::zelda3 {
class Room;
class SpritePreviewResourceCache;
struct GameData;
struct SpriteOamLayout;
}  // namespace yaze::zelda3

namespace yaze::editor {

enum class TrackDir : uint8_t { North, East, South, West };

constexpr uint8_t kTrackDirNorth = 1 << 0;
constexpr uint8_t kTrackDirEast = 1 << 1;
constexpr uint8_t kTrackDirSouth = 1 << 2;
constexpr uint8_t kTrackDirWest = 1 << 3;

struct TrackDirectionMasks {
  uint8_t primary = 0;
  uint8_t secondary = 0;
};

class DungeonRenderingHelpers {
 public:
  static TrackDirectionMasks GetTrackDirectionMasksForTrackIndex(size_t index);
  static TrackDirectionMasks GetTrackDirectionMasksForSwitchIndex(size_t index);
  static TrackDirectionMasks GetTrackDirectionMasksFromConfig(
      uint8_t tile, const std::vector<uint16_t>& track_tiles,
      const std::vector<uint16_t>& track_switches);

  static void DrawTrackArrowHead(ImDrawList* draw_list, const ImVec2& tip,
                                 TrackDir dir, float size, ImU32 color);
  static void DrawTrackDirectionMask(ImDrawList* draw_list, const ImVec2& min,
                                     float tile_size, uint8_t mask,
                                     ImU32 color);

  static std::pair<int, int> RoomToCanvasCoordinates(int room_x, int room_y);

  // Index 0 is the transparent pixel in sprite previews; BackgroundBuffer
  // pixels (door previews) use 255 instead and treat index 0 as visible.
  static constexpr uint8_t kSpritePreviewTransparentIndex = 0;
  static constexpr uint8_t kBackgroundBufferTransparentIndex = 255;

  // Draws a sprite preview into any ImGui draw list within the given bounding box.
  static bool DrawSpritePreview(
      ImDrawList* draw_list, const std::vector<uint8_t>& preview,
      const SDL_Rect& bounds, const ImVec2& box_min, const ImVec2& box_max,
      const std::array<SDL_Color, 256>& color_table,
      uint8_t transparent_index = kSpritePreviewTransparentIndex);

  // Maps a pot item code to its sprite OAM layout and sprite ID. Only codes
  // with a verified static layout resolve; unknown bytes (>= 28) and codes
  // without art return nullptr (sprite ID 0) so callers keep their fallback.
  // `hack_name` is the loaded project's hack name; its preview override wins.
  static const zelda3::SpriteOamLayout* GetPotItemSpriteLayout(
      uint8_t item_id, uint8_t* out_sprite_id = nullptr,
      std::string_view hack_name = {});

  // Generates rendered sprite pixels and bounds for a pot item in the context of
  // room gfx. `resources`/`game_data` resolve project-owned art for override
  // layouts; without them such layouts render nothing rather than room tiles.
  static bool BuildPotItemPreview(
      uint8_t item_id, const zelda3::Room& room,
      std::vector<uint8_t>& out_pixels, SDL_Rect& out_bounds,
      std::string_view hack_name = {},
      zelda3::SpritePreviewResourceCache* resources = nullptr,
      const zelda3::GameData* game_data = nullptr);

  // Overlay rendering structures
  struct TrackCollisionConfig {
    std::array<bool, 256> track_tiles{};
    std::array<bool, 256> stop_tiles{};
    std::array<bool, 256> switch_tiles{};

    bool IsEmpty() const {
      for (int i = 0; i < 256; ++i) {
        if (track_tiles[i] || stop_tiles[i] || switch_tiles[i])
          return false;
      }
      return true;
    }
  };

  struct CollisionOverlayEntry {
    uint8_t x, y, tile;
  };

  struct CollisionOverlayCache {
    bool has_data = false;
    std::vector<CollisionOverlayEntry> entries;
  };

  // Overlay rendering methods
  static void DrawTrackCollisionOverlay(
      ImDrawList* draw_list, const ImVec2& canvas_pos, float scale,
      const CollisionOverlayCache& cache, const TrackCollisionConfig& config,
      bool direction_map_enabled, const std::vector<uint16_t>& track_tile_order,
      const std::vector<uint16_t>& switch_tile_order, bool show_legend);

  static void DrawCustomCollisionOverlay(ImDrawList* draw_list,
                                         const ImVec2& canvas_pos, float scale,
                                         const zelda3::Room& room);

  static void DrawWaterFillOverlay(ImDrawList* draw_list,
                                   const ImVec2& canvas_pos, float scale,
                                   const zelda3::Room& room);

  static void DrawCameraQuadrantOverlay(ImDrawList* draw_list,
                                        const ImVec2& canvas_pos, float scale,
                                        const zelda3::Room& room);

  static void DrawMinecartSpriteOverlay(
      ImDrawList* draw_list, const ImVec2& canvas_pos, float scale,
      const zelda3::Room& room, const std::bitset<256>& minecart_sprite_ids,
      const TrackCollisionConfig& config);

  static void DrawTrackGapOverlay(ImDrawList* draw_list,
                                  const ImVec2& canvas_pos, float scale,
                                  const zelda3::Room& room,
                                  const CollisionOverlayCache& cache);

  static void DrawTrackRouteOverlay(ImDrawList* draw_list,
                                    const ImVec2& canvas_pos, float scale,
                                    const CollisionOverlayCache& cache);
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_RENDERING_HELPERS_H
