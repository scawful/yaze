#ifndef YAZE_APP_ZELDA3_DUNGEON_OBJECT_DRAWER_H
#define YAZE_APP_ZELDA3_DUNGEON_OBJECT_DRAWER_H

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "absl/status/status.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "rom/rom.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/door_position.h"
#include "zelda3/dungeon/door_types.h"
#include "zelda3/dungeon/dungeon_state.h"
#include "zelda3/dungeon/dungeon_wall_profile.h"
#include "zelda3/dungeon/expanded_entity_catalog.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze {
namespace zelda3 {
class Room;
struct RoomArtTrace;

/**
 * @brief Draws dungeon objects to background buffers using game patterns
 *
 * This class interprets object IDs and draws them to BG1/BG2 buffers
 * using the patterns extracted from the game's drawing routines.
 * Based on ZScream's DungeonObjectData.cs and Subtype1_Draw.cs patterns.
 *
 * Architecture:
 * 1. Load tile data from ROM for the object
 * 2. Look up draw routine ID from object ID mapping
 * 3. Execute appropriate draw routine with size/orientation
 * 4. Write tiles to BackgroundBuffer according to pattern
 * 5. Handle palette coordination and graphics sheet access
 */
class ObjectDrawer {
 public:
  explicit ObjectDrawer(
      Rom* rom, int room_id, const uint8_t* room_gfx_buffer = nullptr,
      const CustomObjectRenderSnapshot* custom_objects = nullptr);

  /**
   * @brief Draw a room object to background buffers
   * @param object The object to draw
   * @param bg1 Background layer 1 buffer (object buffer)
   * @param bg2 Background layer 2 buffer (object buffer)
   * @param palette_group Current palette group for color mapping
   * @param layout_bg1 Optional upper layout owner for fixed-tilemap mutations
   * @param layout_bg2 Optional lower layout owner for fixed-tilemap mutations
   * @return Status of the drawing operation
   */
  absl::Status DrawObject(const RoomObject& object, gfx::BackgroundBuffer& bg1,
                          gfx::BackgroundBuffer& bg2,
                          const gfx::PaletteGroup& palette_group,
                          const DungeonState* state = nullptr,
                          gfx::BackgroundBuffer* layout_bg1 = nullptr,
                          gfx::BackgroundBuffer* layout_bg2 = nullptr);

  // USDASM RoomDraw_BG2MaskFull (type-3 0xFF3): fills the object's whole
  // layer with the tilemap erase word $01EC.
  absl::Status DrawLayerMaskFull(const RoomObject& object,
                                 gfx::BackgroundBuffer& target_bg,
                                 RoomObject::LayerType layer);
  // USDASM RoomDraw_LampCones (type-3 0xFAA): four fixed 12x12 blocks on BG2,
  // independent of the object's position, size and list.
  absl::Status DrawLampCones(const RoomObject& object,
                             gfx::BackgroundBuffer& bg2);

  // USDASM RoomDraw_AgahnimsWindows (type-3 0xFAE): fixed stores relative to
  // the object's tilemap offset, then a priority-only pass.
  absl::Status DrawAgahnimsWindows(const RoomObject& object,
                                   gfx::BackgroundBuffer& bg1,
                                   gfx::BackgroundBuffer& bg2,
                                   gfx::BackgroundBuffer* layout_bg1,
                                   gfx::BackgroundBuffer* layout_bg2);

  // USDASM RoomDraw_SomeBigDecors (Kholdstare 0xF95, Trinexx 0xFF2 shells):
  // a 10x8 row-major block on the object's layer from ROM offset data_pc.
  absl::Status DrawBigDecor10x8(const RoomObject& object,
                                gfx::BackgroundBuffer& target_bg,
                                RoomObject::LayerType layer, int data_pc);
  // USDASM RoomDraw_VitreousGooGraphics (0xFE2): 22x11 column-major on BG2
  // plus a 3x2 block.
  absl::Status DrawVitreousGoo(const RoomObject& object,
                               gfx::BackgroundBuffer& bg2);

  // USDASM RoomTag_ChestHoles0 (tag 0x22) / RoomTag_ChestHoles8 (tag 0x3B):
  // once chest 0 is open, Underworld_ApplyRoomOverlay draws that overlay's
  // pits onto BG1 ($7E2000). Draws nothing for other tags or a closed chest.
  void DrawChestHoleOverlay(int tag1, int tag2, const DungeonState* state,
                            gfx::BackgroundBuffer& bg1);

  struct DoorDef {
    DoorType type;
    DoorDirection direction;
    uint8_t position;

    // Helper to get visible render coordinates using DoorPositionManager.
    std::pair<int, int> GetTileCoords() const {
      return DoorPositionManager::PositionToRenderTileCoords(position,
                                                             direction);
    }

    // Helper to get door dimensions
    DoorDimensions GetDimensions() const {
      return GetDoorDimensions(direction);
    }
  };

  // Reset the chest-only and shared chest/big-key-lock room-event indexes.
  void ResetChestIndex() {
    current_chest_index_ = 0;
    current_room_event_index_ = 0;
  }
  void SetBG1RevealMaskSource(gfx::BG1RevealMaskSource source) {
    bg1_reveal_mask_source_ = source;
  }
  // Room objects 0xC4/0xDB copy the active Floor 1/Floor 2 pattern rather than
  // reading a normal object tile payload.
  // Room header tag2 ($AF), read by state-dependent routines such as
  // RoomDraw_EmptyWaterFace. -1 (default) means no room context.
  void SetRoomTag2(int tag2) { room_tag2_ = tag2; }

  // A cell a DFR1 kit door stamp drew. Oracle's EstateDoor_RestoreTerrain
  // keeps such a cell's collision from the word under the stamp while the
  // stamp is still the cell's last writer (`always`: grand exits re-assert).
  struct Dfr1StampedCell {
    const gfx::BackgroundBuffer* target = nullptr;
    int x = 0;
    int y = 0;
    uint16_t original_word = 0;
    uint16_t stamp_word = 0;
    bool always = false;
  };
  const std::vector<Dfr1StampedCell>& dfr1_stamped_cells() const {
    return dfr1_stamped_cells_;
  }

  // Room-backed callers use the same floor and world for draws and traces.
  void SetRoomGraphics(const Room& room);

  // RoomDraw_SinglePot ($01:B395) draws a second pot whenever $7EF3CA is set,
  // so rooms entered from the Abyss never show the object table's own pot.
  void SetAbyssWorldPreview(bool enabled) { abyss_world_preview_ = enabled; }

  void SetRoomFloorGraphics(uint8_t floor1, uint8_t floor2) {
    floor1_graphics_ = floor1 & 0x0F;
    floor2_graphics_ = floor2 & 0x0F;
    has_room_floor_graphics_ = true;
  }

  /**
   * @brief Draw a door to background buffers
   * @param door Door definition (type, direction, position)
   * @param bg1 Background layer 1 object buffer
   * @param bg2 Background layer 2 object buffer
   * @param layout_bg1 Optional upper-layer layout buffer. Door priority
   *        promotion is applied to both BG1 owners without repainting pixels.
   * @param layout_bg2 Optional lower-layer layout buffer for door routines that
   *        mutate existing BG2 priority.
   */
  void DrawDoor(const DoorDef& door, int door_index, gfx::BackgroundBuffer& bg1,
                gfx::BackgroundBuffer& bg2, const DungeonState* state = nullptr,
                gfx::BackgroundBuffer* layout_bg1 = nullptr,
                gfx::BackgroundBuffer* layout_bg2 = nullptr);

  struct TileTrace {
    uint16_t object_id = 0;
    uint8_t size = 0;
    uint8_t layer = 0;
    int16_t x_tile = 0;
    int16_t y_tile = 0;
    uint16_t tile_id = 0;
    uint8_t flags = 0;
    bool is_expanded = false;
    uint16_t expanded_id = 0;
  };

  // Traces all Tile8 cells drawn by `door` (relative room tile coords, tile ID,
  // palette, and H/V flip flags) without modifying any background buffers.
  std::vector<TileTrace> TraceDoorTiles(const DoorDef& door, int door_index = 0,
                                        const DungeonState* state = nullptr);

  /**
   * @brief Draw a pot item visualization
   * @param item_id Item ID
   * @param x X coordinate (pixels)
   * @param y Y coordinate (pixels)
   * @param bg Background buffer
   */
  void DrawPotItem(uint8_t item_id, int x, int y, gfx::BackgroundBuffer& bg);

  /**
   * @brief Draw all objects in a room
   * @param objects Vector of room objects
   * @param bg1 Background layer 1 buffer (object buffer)
   * @param bg2 Background layer 2 buffer (object buffer)
   * @param palette_group Current palette group for color mapping
   * @param layout_bg1 Optional upper layout owner for fixed-tilemap mutations
   * @param reset_room_event_indices If true, reset the chest-only and shared
   *        chest/lock counters before drawing (set false on subsequent USDASM
   *        list passes; see Room::RenderObjectsToBackground)
   * @param layout_bg2 Optional lower layout owner for fixed-tilemap mutations.
   *        Kept after reset_room_event_indices for source compatibility with
   *        existing positional callers.
   * @return Status of the drawing operation
   */
  absl::Status DrawObjectListWithArt(
      const std::vector<RoomObject>& objects, gfx::BackgroundBuffer& bg1,
      gfx::BackgroundBuffer& bg2, const gfx::PaletteGroup& palette_group,
      const DungeonState* state, gfx::BackgroundBuffer* layout_bg1,
      bool reset_room_event_indices, gfx::BackgroundBuffer* layout_bg2,
      RoomArtTrace* art);

  absl::Status DrawObjectList(const std::vector<RoomObject>& objects,
                              gfx::BackgroundBuffer& bg1,
                              gfx::BackgroundBuffer& bg2,
                              const gfx::PaletteGroup& palette_group,
                              const DungeonState* state = nullptr,
                              gfx::BackgroundBuffer* layout_bg1 = nullptr,
                              bool reset_room_event_indices = true,
                              gfx::BackgroundBuffer* layout_bg2 = nullptr);

  /**
   * @brief Get draw routine ID for an object
   * @param object_id The object ID to look up
   * @return Draw routine ID (0-24) based on ZScream mapping
   */
  int GetDrawRoutineId(int16_t object_id) const;

  /**
   * @brief Get the total number of registered draw routines
   */
  int GetDrawRoutineCount() const {
    return static_cast<int>(draw_routines_.size());
  }

  /**
   * @brief Initialize draw routine registry
   * Must be called before drawing objects
   */
  void InitializeDrawRoutines();

  /**
   * @brief Draw a single tile directly to bitmap
   * @param bitmap Target bitmap to draw to
   * @param tile_info Tile information (ID, palette, mirroring)
   * @param pixel_x X pixel coordinate in bitmap
   * @param pixel_y Y pixel coordinate in bitmap
   * @param tiledata Source graphics data from ROM
   */
  void DrawTileToBitmap(gfx::Bitmap& bitmap, const gfx::TileInfo& tile_info,
                        int pixel_x, int pixel_y, const uint8_t* tiledata);

  /**
   * @brief Draw a fixed 2x2 (16x16) tile pattern from RoomDrawObjectData
   *
   * USDASM uses hardcoded offsets into RoomDrawObjectData for certain special
   * objects that are NOT part of the room object stream (e.g. pushable blocks
   * and lightable torches). See bank_01.asm: RoomDraw_PushableBlock and
   * RoomDraw_LightableTorch.
   *
   * @param object_id Identifier used only for tracing/debugging (not used for routine lookup)
   * @param tile_x Top-left X position in tiles
   * @param tile_y Top-left Y position in tiles
   * @param layer Target layer (BG1/BG2)
   * @param room_draw_object_data_offset Offset from RoomDrawObjectData base (not an absolute PC address)
   */
  absl::Status DrawRoomDrawObjectData2x2(uint16_t object_id, int tile_x,
                                         int tile_y,
                                         RoomObject::LayerType layer,
                                         uint16_t room_draw_object_data_offset,
                                         gfx::BackgroundBuffer& bg1,
                                         gfx::BackgroundBuffer& bg2);

  /**
   * @brief Calculate the dimensions (width, height) of an object in pixels
   * @param object The object to calculate dimensions for
   * @return Pair of (width, height) in pixels
   */
  std::pair<int, int> CalculateObjectDimensions(const RoomObject& object);

  void SetTraceCollector(std::vector<TileTrace>* collector,
                         bool trace_only = false);
  void ClearTraceCollector();
  bool TraceOnly() const { return trace_only_; }

  // Applies a pre-resolved wall-kit profile view (including std::nullopt to
  // disable compiled profile substitution for vanilla preview).
  void SetCompiledWallProfileOverride(
      std::optional<CompiledWallProfile> profile) {
    compiled_profile_ = std::move(profile);
    compiled_profile_loaded_ = true;
  }
  void ClearCompiledWallProfileOverride() {
    compiled_profile_ = std::nullopt;
    compiled_profile_loaded_ = false;
  }

  // Preview only: draw object tiles from the ROM, skipping the project's
  // dungeon_tile_patterns source overlay for this drawer.
  void SetIgnoreTilePatterns(bool ignore) { ignore_tile_patterns_ = ignore; }

  // Read-only live tile word overrides keyed by headerless bank-00 PC address.
  // Takes priority over dungeon_tile_patterns and ROM data during preview.
  void SetTilePatternWordOverrides(
      const std::map<uint32_t, uint16_t>* overrides) {
    tile_pattern_word_overrides_ = overrides;
  }

  // Optional non-owning catalog for OOSO expanded objects and OOSD doors.
  // When unset, ObjectDrawer decodes OOSO/OOSD tables from rom_ on demand.
  void SetExpandedEntityCatalog(const ExpandedEntityCatalog* catalog) {
    expanded_catalog_ = catalog;
  }

  // Active room frame metadata, including optional upper spiral replacements.
  const DoorFramePatternSet* ResolveDoorFrames();

 protected:
  // Draw routine function type
  using DrawRoutine = std::function<void(
      ObjectDrawer*, const RoomObject&, gfx::BackgroundBuffer&,
      std::span<const gfx::TileInfo>, const DungeonState*)>;

  // Core draw routines (based on ZScream's subtype1_routines table)
  void DrawChest(const RoomObject& obj, gfx::BackgroundBuffer& bg,
                 std::span<const gfx::TileInfo> tiles,
                 const DungeonState* state = nullptr);
  void DrawBigChest(const RoomObject& obj, gfx::BackgroundBuffer& bg,
                    std::span<const gfx::TileInfo> tiles,
                    const DungeonState* state = nullptr);
  void DrawBigKeyLock(const RoomObject& obj, gfx::BackgroundBuffer& bg,
                      std::span<const gfx::TileInfo> tiles,
                      const DungeonState* state = nullptr);

  void DrawNothing(const RoomObject& obj, gfx::BackgroundBuffer& bg,
                   std::span<const gfx::TileInfo> tiles,
                   const DungeonState* state = nullptr);
  void CustomDraw(const RoomObject& obj, gfx::BackgroundBuffer& bg,
                  std::span<const gfx::TileInfo> tiles,
                  const DungeonState* state = nullptr);
  void DrawRightwards4x4_1to16(const RoomObject& obj, gfx::BackgroundBuffer& bg,
                               std::span<const gfx::TileInfo> tiles,
                               const DungeonState* state = nullptr);
  void DrawRightwardsDecor4x3spaced4_1to16(const RoomObject& obj,
                                           gfx::BackgroundBuffer& bg,
                                           std::span<const gfx::TileInfo> tiles,
                                           const DungeonState* state = nullptr);

  // Type 3 / Special Routines
  void DrawLargeCanvasObject(const RoomObject& obj, gfx::BackgroundBuffer& bg,
                             std::span<const gfx::TileInfo> tiles, int width,
                             int height);

  // Custom Object Routine
  void DrawCustomObject(const RoomObject& obj, gfx::BackgroundBuffer& bg,
                        std::span<const gfx::TileInfo> tiles,
                        const DungeonState* state = nullptr);
  absl::Status DrawExpandedObject(
      const RoomObject& obj, gfx::BackgroundBuffer& target_bg,
      gfx::BackgroundBuffer& other_bg,
      const gfx::BackgroundBuffer* primary_layout_bg,
      const ExpandedEntityCatalog& catalog);
  const ExpandedEntityCatalog* ResolveExpandedCatalog();
  void DrawMissingCustomObjectPlaceholder(gfx::BackgroundBuffer& bg, int tile_x,
                                          int tile_y);

  // Utility methods
  // Execute a DrawRoutineRegistry routine (pure DrawContext function) but render
  // via ObjectDrawer::WriteTile8 so output hits the bitmap-backed buffers used
  // by RoomLayerManager compositing.
  void DrawUsingRegistryRoutine(int routine_id, const RoomObject& obj,
                                gfx::BackgroundBuffer& bg,
                                std::span<const gfx::TileInfo> tiles,
                                const DungeonState* state);
  void WriteTile8(gfx::BackgroundBuffer& bg, int tile_x, int tile_y,
                  const gfx::TileInfo& tile_info);
  bool IsValidTilePosition(int tile_x, int tile_y) const;

  // Check if a draw routine should render to both BG1 and BG2
  // Uses metadata instead of hardcoded routine IDs
  static bool RoutineDrawsToBothBGs(int routine_id);

  // Record a deferred BG1 reveal instead of mutating the raw BG1 pixels.
  void MarkBg1RectRevealed(gfx::BackgroundBuffer& bg1, int start_px,
                           int start_py, int pixel_width, int pixel_height);
  void MarkBg1OpaqueTilePixelsRevealed(gfx::BackgroundBuffer& bg1,
                                       const gfx::TileInfo& tile_info,
                                       int pixel_x, int pixel_y,
                                       const uint8_t* tiledata);
  static bool RequiresRectangularBg1Mask(const RoomObject& object);

  // Door indicator fallback when graphics unavailable
  void DrawDoorIndicator(gfx::BackgroundBuffer& bg, int tile_x, int tile_y,
                         int width, int height, DoorType type,
                         DoorDirection direction);

  // Draw routine function array (indexed by routine ID from DrawRoutineRegistry)
  std::vector<DrawRoutine> draw_routines_;
  bool routines_initialized_ = false;

  struct TraceContext {
    uint16_t object_id = 0;
    uint8_t size = 0;
    uint8_t layer = 0;
    bool is_expanded = false;
    uint16_t expanded_id = 0;
  };

  void SetTraceContext(const RoomObject& object, RoomObject::LayerType layer);
  void PushTrace(int tile_x, int tile_y, const gfx::TileInfo& tile_info);
  static void TraceHookThunk(gfx::BackgroundBuffer* bg, int tile_x, int tile_y,
                             const gfx::TileInfo& tile_info, void* user_data);

  std::shared_ptr<const DungeonTilePatterns> ResolveActiveTilePatterns() const;
  void StampDfr1Pattern(
      gfx::BackgroundBuffer& target, const gfx::BackgroundBuffer* layout_bg,
      int origin_x, int origin_y, int width, int height, int sample_dx,
      int sample_dy, const std::vector<uint16_t>& words,
      const RoomObject* trace_obj = nullptr,
      RoomObject::LayerType trace_layer = RoomObject::LayerType::BG1,
      bool door_terrain = false, bool door_terrain_always = false);
  uint16_t ReadObjectDataWord(
      int pc_addr, const DungeonTilePatterns* patterns = nullptr) const;

  TraceContext trace_context_{};
  std::vector<TileTrace>* trace_collector_ = nullptr;
  bool trace_only_ = false;
  bool ignore_tile_patterns_ = false;
  bool abyss_world_preview_ = false;
  const std::map<uint32_t, uint16_t>* tile_pattern_word_overrides_ = nullptr;

  // Optional job-owned snapshot; caller keeps it alive through drawing.
  const CustomObjectRenderSnapshot* custom_objects_ = nullptr;
  const ExpandedEntityCatalog* expanded_catalog_ = nullptr;
  std::optional<ExpandedEntityCatalog> cached_expanded_catalog_;
  const Rom* cached_expanded_rom_ = nullptr;
  Rom* rom_;
  int room_id_;
  bool compiled_profile_loaded_ = false;
  absl::StatusOr<std::optional<CompiledWallProfile>> compiled_profile_{
      std::nullopt};
  mutable int current_chest_index_ = 0;
  mutable int current_room_event_index_ = 0;
  bool has_room_floor_graphics_ = false;
  int room_tag2_ = -1;
  std::vector<Dfr1StampedCell> dfr1_stamped_cells_;
  uint8_t floor1_graphics_ = 0;
  uint8_t floor2_graphics_ = 0;
  gfx::BackgroundBuffer* registry_secondary_bg_ = nullptr;
  // Object BG2 buffer: receives upper-tilemap writes past row 63.
  gfx::BackgroundBuffer* registry_bg2_ = nullptr;
  const gfx::BackgroundBuffer* registry_primary_layout_bg_ = nullptr;
  RoomObject::LayerType registry_primary_layer_ = RoomObject::LayerType::BG1;
  RoomObject::LayerType registry_secondary_layer_ = RoomObject::LayerType::BG2;
  gfx::BackgroundBuffer* active_object_bg1_mask_ = nullptr;
  gfx::BackgroundBuffer* active_layout_bg1_mask_ = nullptr;
  gfx::BackgroundBuffer* active_mask_source_bg_ = nullptr;
  gfx::BG1RevealMaskSource bg1_reveal_mask_source_ =
      gfx::BG1RevealMaskSource::kBG2Objects;
  const uint8_t*
      room_gfx_buffer_;  // Room-specific graphics buffer (current_gfx16_)

  // Canvas dimensions in tiles (64x64 = 512x512 pixels)
  static constexpr int kMaxTilesX = 64;
  static constexpr int kMaxTilesY = 64;
};

}  // namespace zelda3
}  // namespace yaze

#endif  // YAZE_APP_ZELDA3_DUNGEON_OBJECT_DRAWER_H
