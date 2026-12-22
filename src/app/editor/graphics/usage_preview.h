#ifndef YAZE_APP_EDITOR_GRAPHICS_USAGE_PREVIEW_H
#define YAZE_APP_EDITOR_GRAPHICS_USAGE_PREVIEW_H

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "app/editor/graphics/graphics_edit_context.h"
#include "app/editor/graphics/graphics_preview_image.h"
#include "app/editor/sprite/zsprite.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/types/snes_tile.h"
#include "rom/rom.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::zelda3 {
class Overworld;
}

namespace yaze::editor::usage_preview {

/**
 * @file usage_preview.h
 * @brief Renders a graphics sheet the way the game uses it, from unsaved
 * sheet pixels, without writing the ROM or GameData.
 *
 * Every context reuses an existing renderer: rooms go through Room's
 * RenderRoomGraphics/RenderComposite, vanilla sprites through
 * Sprite::RenderPreviewGraphics, .zsm frames through SpriteDrawer, and tile16s
 * through OverworldMap::BuildTileset/BuildTiles16Gfx. Edited sheets reach them
 * through the renderers' SetGraphicsSheetOverrides() hooks.
 *
 * No ImGui here, so tests and offscreen captures drive the same code the
 * Usage Preview panel draws.
 */

constexpr size_t kSheetBytes = 4096;  // 128x32 8bpp sheet

/// Sheet id -> 4096 8bpp pixels (the GameData::graphics_buffer layout).
using SheetPixels = std::map<uint16_t, std::vector<uint8_t>>;

/// Compatibility reader for Arena display copies, not authoritative pixels.
/// Copies sheets in `ids`. Sheets
/// that are not loaded or not 128x32 8bpp are left out. Returns nothing when
/// the Arena holds another ROM's sheets (its owner is not `game_data`).
[[deprecated("Use SnapshotSessionSheets; Arena is a display cache")]]
SheetPixels SnapshotArenaSheets(const std::set<uint16_t>& ids,
                                const zelda3::GameData* game_data);

// Preferred preview source: this ROM session's authoritative raw pixels.
// Independent of whichever session currently occupies the global Arena.
SheetPixels SnapshotSessionSheets(const std::set<uint16_t>& ids,
                                  const zelda3::GameData* game_data);

/// Copies a palettized Bitmap (for example a room composite).
PreviewImage SnapshotBitmap(const gfx::Bitmap& bitmap);

// ---------------------------------------------------------------------------
// Room context
// ---------------------------------------------------------------------------

/// Graphics blocks (0-7 background, 8-15 sprites) per dungeon room, from
/// Room::LoadRoomGraphics() with each room's header blockset and spriteset.
/// Only the group tables are read; no room objects are loaded.
std::map<int, std::array<uint8_t, 16>> CollectRoomSheetBlocks(
    Rom* rom, zelda3::GameData* game_data,
    const std::map<int, zelda3::RoomGfxInfo>& rooms);

/// Rooms whose background blocks (or, with `include_sprites`, sprite blocks)
/// contain `sheet`. Sorted by room id.
std::vector<int> RoomsUsingSheet(
    const std::map<int, std::array<uint8_t, 16>>& room_blocks, uint16_t sheet,
    bool include_sprites);

struct SheetRoomUsage {
  int room_id = -1;
  uint8_t blockset = 0;
  uint8_t spriteset = 0;
  bool in_bg_roomset = false;
  bool in_spriteset = false;
  bool in_bg_main_default = false;
};

struct SheetAreaUsage {
  int area_id = -1;
  int world = 0;  // 0=Light World, 1=Dark World, 2=Special World
  int slot = -1;  // 0..7 static BG, 8..15 sprites, -1 if spriteset-only
  bool is_sprite = false;
};

/// Inspects `inventory` to list dungeon rooms that load `sheet_id` via room
/// blocksets, spritesets, or default main blockset 0. Sorted by room id.
std::vector<SheetRoomUsage> FindRoomsUsingSheetInInventory(
    const zelda3::GfxSheetInventory& inventory, uint16_t sheet_id);

/// Inspects `inventory` to list overworld areas that load `sheet_id` via
/// static area slots or sprite graphics sets. Sorted by area id.
std::vector<SheetAreaUsage> FindOverworldAreasUsingSheetInInventory(
    const zelda3::GfxSheetInventory& inventory, uint16_t sheet_id);

// Ephemeral pointers, resolved by the owning session before each view update.
struct LiveRoomContext {
  zelda3::Room* room = nullptr;
  std::string provenance;
  bool current = false;
  int entrance_slot = -1;
};
using LiveRoomContexts = std::map<int, LiveRoomContext>;
using LiveRoomProvider = std::function<LiveRoomContexts()>;
using LiveOverworldProvider = std::function<zelda3::Overworld*()>;
std::string RoomContextLabel(const LiveRoomContext* live);

struct RoomTileReference {
  size_t object_index = 0;
  uint16_t object_id = 0;
  uint16_t tile_word = 0;
  uint16_t sheet = 0;
  int slot = 0;
  // Loader-owned source addresses, not displayed palette-row identity.
  std::array<std::optional<zelda3::PaletteColorAddress>, 8> palette_colors{};
};

struct SourceObjectUse {
  size_t object_index = 0;
  uint16_t object_id = 0;
  bool shares_pixels = false;
  bool shares_palette = false;
  std::vector<RoomTileReference> references;
};

// Potential consumers of the selected source. Pixel identity is sheet + local
// tile; palette identity is the loader-owned group/index/color address. A match
// does not promise a visible change (raw indices and occlusion also matter).
std::vector<SourceObjectUse> FindSourceObjectUses(
    const std::vector<RoomTileReference>& references,
    const std::vector<GraphicsEditTarget>& targets,
    const zelda3::GameData* owner);

class RoomUsagePreview {
 public:
  /// Loads `room_id` on first use (or when it changes) and renders it with
  /// `sheets` swapped in. `objects_only` hides the floor and layout layers.
  absl::Status Render(Rom* rom, zelda3::GameData* game_data, int room_id,
                      const SheetPixels& sheets, bool objects_only,
                      zelda3::Room* live_room = nullptr);

  const std::vector<RoomTileReference>& tile_references() const {
    return tile_references_;
  }
  size_t unknown_objects() const { return unknown_objects_; }

  int room_id() const { return room_id_; }
  const gfx::Bitmap& bitmap() const { return composite_; }
  gfx::Bitmap& mutable_bitmap() { return composite_; }
  PreviewImage Snapshot() const { return SnapshotBitmap(composite_); }

  /// Room graphics blocks (0-7 background, 8-15 sprites) of the loaded room.
  std::array<uint8_t, 16> blocks() const;
  /// Pixel rectangles of objects that draw at least one 8x8 tile from
  /// `sheet` (background blocks only).
  std::vector<SDL_Rect> ObjectRectsUsingSheet(uint16_t sheet) const;
  std::vector<SDL_Rect> ObjectRectsForObject(size_t index) const;
  // Explicit loaded-room scan; never loads another room from ROM or creates a
  // composite image. Rendering caches may refresh, authoring state is retained.
  absl::Status TraceLoadedRoom(Rom* rom, zelda3::GameData* game_data,
                               zelda3::Room* room);
  /// Clears the loaded room so the next Render() reloads it from the ROM.
  void Reset();

 private:
  void CaptureUsage(const zelda3::Room& room);
  std::unique_ptr<zelda3::Room> room_;
  std::array<uint8_t, 16> blocks_{};
  std::vector<RoomTileReference> tile_references_;
  std::map<size_t, SDL_Rect> object_rects_;
  size_t unknown_objects_ = 0;
  int room_id_ = -1;
  gfx::Bitmap composite_;
};

struct LoadedRoomSourceUses {
  int room_id = -1;
  std::vector<SourceObjectUse> objects;
  size_t unknown_objects = 0;
  std::string error;
};

std::vector<LoadedRoomSourceUses> FindLoadedRoomSourceUses(
    Rom* rom, zelda3::GameData* game_data, const LiveRoomContexts& rooms,
    const std::vector<GraphicsEditTarget>& targets);

// ---------------------------------------------------------------------------
// Sprite context
// ---------------------------------------------------------------------------

class SpriteUsagePreview {
 public:
  /// Sets the spriteset (sheets for OAM slots 4-7) and the palette source:
  /// the sprite palette of dungeon room `palette_room`, or the default sprite
  /// preview palettes when it is -1. `hack_name` selects project sprite
  /// layouts (SpriteOamRegistry::ResolvePreviewLayout).
  absl::Status Configure(Rom* rom, zelda3::GameData* game_data, int spriteset,
                         int palette_room, std::string hack_name = {});

  /// Plays a vanilla sprite (single pose from the sprite catalog).
  void SetVanillaSprite(uint8_t sprite_id);
  /// Plays animation `animation` of a .zsm (the preview keeps a copy).
  void SetZsm(const zsprite::ZSprite& zsm, int animation);
  bool has_zsm() const { return zsm_.has_value(); }

  /// Frames in the current animation (1 for vanilla sprites).
  int frame_count() const;
  int frame() const { return frame_; }
  void SetFrame(int frame);
  /// Advances by `seconds` at the animation's speed (60 ticks per second).
  /// Returns true when the frame changed.
  bool Advance(float seconds);

  /// Draws the current frame with `sheets` (edited pixels) over the ROM's.
  PreviewImage RenderFrame(const SheetPixels& sheets) const;

  const std::array<uint8_t, 8>& slots() const { return slots_; }
  bool UsesSheet(uint16_t sheet) const;

 private:
  std::vector<uint8_t> SheetOrRom(const SheetPixels& sheets,
                                  uint16_t sheet) const;

  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  std::array<uint8_t, 8> slots_{};
  std::array<SDL_Color, 256> colors_{};
  std::string hack_name_;
  uint8_t sprite_id_ = 0;
  std::optional<zsprite::ZSprite> zsm_;
  int animation_ = 0;
  int frame_ = 0;
  float remainder_ = 0.0f;
};

// ---------------------------------------------------------------------------
// Tile16 context
// ---------------------------------------------------------------------------

class Tile16UsagePreview {
 public:
  /// Loads overworld area `area` (graphics and palette) and the tile16 table.
  absl::Status Configure(Rom* rom, zelda3::GameData* game_data, int area);

  // Copies the selected live map and unsaved Tile16 definitions. The renderer
  // owns its copies, so preview overrides never mutate the source editor.
  absl::Status ConfigureFromLive(const zelda3::OverworldMap& map,
                                 const std::vector<gfx::Tile16>& definitions,
                                 const zelda3::GameData* owner);

  /// Tile16s in the loaded area's blockset that use 8x8 tile `tile_index`
  /// (0-63) of `sheet`, in any of the slots the area loads it into.
  std::vector<int> Tile16sUsingTile(uint16_t sheet, int tile_index) const;

  /// Draws `tile16s` in rows of 8 (16x16 each) with `sheets` swapped in.
  /// Quadrants that use `sheet`/`tile_index` are listed in `highlights` as
  /// pixel rectangles.
  PreviewImage Render(const SheetPixels& sheets,
                      const std::vector<int>& tile16s, uint16_t sheet,
                      int tile_index,
                      std::vector<SDL_Rect>* highlights = nullptr);

  int area() const { return area_; }

 private:
  std::vector<int> TileIdsFor(uint16_t sheet, int tile_index) const;

  Rom* rom_ = nullptr;
  zelda3::GameData* game_data_ = nullptr;
  int area_ = -1;
  std::unique_ptr<zelda3::OverworldMap> map_;
  std::vector<gfx::Tile16> tiles16_;
};

}  // namespace yaze::editor::usage_preview

#endif  // YAZE_APP_EDITOR_GRAPHICS_USAGE_PREVIEW_H
