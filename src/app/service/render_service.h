#ifndef YAZE_APP_SERVICE_RENDER_SERVICE_H_
#define YAZE_APP_SERVICE_RENDER_SERVICE_H_

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/string_view.h"
#include "app/gfx/core/bitmap.h"
#include "hacks/oracle/abyss_gbc_style.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_wall_kit_gallery.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_state_manifest.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/graphics_preview.h"

namespace zelda3 {
class ExpandedEntityCatalog;
}

namespace yaze {
namespace app {
namespace service {

// Overlay bitmask — callers OR these together in RenderRequest::overlay_flags.
// Adding new overlays costs nothing for existing callers.
namespace RenderOverlay {
constexpr uint32_t kNone = 0;
constexpr uint32_t kCollision = 1 << 0;     // custom collision tile IDs
constexpr uint32_t kSprites = 1 << 1;       // sprite positions
constexpr uint32_t kObjects = 1 << 2;       // tile object extents
constexpr uint32_t kTrack = 1 << 3;         // minecart track tiles
constexpr uint32_t kCameraQuads = 1 << 4;   // camera quadrant boundaries
constexpr uint32_t kGrid = 1 << 5;          // 8×8 tile grid
constexpr uint32_t kTileTypes = 1 << 6;     // vanilla pits ($7F2000/$7F3000)
constexpr uint32_t kItems = 1 << 7;         // pot-item and key-drop indicators
constexpr uint32_t kSpriteLabels = 1 << 8;  // sprite boxes + "ID Name" text
// Tint each cell by its water class (shallow, deep, dive, unknown). The tint
// covers floor art, so kAll leaves it out; request it by name.
constexpr uint32_t kWater = 1 << 9;
constexpr uint32_t kAnnotations = 1 << 10;  // notes drawn on the room in yaze
// Static poses can obscure collision diagnostics. Request art explicitly.
constexpr uint32_t kSpriteArt = 1 << 11;
constexpr uint32_t kAll = ~0u & ~(kWater | kSpriteArt);
}  // namespace RenderOverlay

// Overworld overlay bitmask for OverworldRenderRequest::overlay_flags.
namespace OverworldOverlay {
constexpr uint32_t kNone = 0;
constexpr uint32_t kSprites = 1 << 0;    // sprite list entries (id labels)
constexpr uint32_t kEntrances = 1 << 1;  // entrance tiles (E + entrance id)
constexpr uint32_t kExits = 1 << 2;      // exit player spawns (X + room id)
constexpr uint32_t kHoles = 1 << 3;      // hole entrances (H + entrance id)
constexpr uint32_t kItems = 1 << 4;      // hidden items (I + item id)
constexpr uint32_t kGrid = 1 << 5;       // 16px grid + screen boundaries
// Tint each 8x8 BG quadrant whose Tile16 SNES priority bit (0x2000) is set.
// Kept opt-in (excluded from kAll), like RenderOverlay::kWater, so existing
// --overlays=all renders remain backward-compatible.
constexpr uint32_t kPriority = 1 << 6;
// Tint each 8x8 BG quadrant by its Tile8 OverworldTileTypes collision class
// (walkable untinted, solid red, deep water blue, shallow water cyan, ledge
// yellow, doorway/entrance/warp bright green, pit/hazard magenta, interactive
// orange, stairs mint). Opt-in (excluded from kAll) for backward compatibility.
constexpr uint32_t kCollision = 1 << 7;
constexpr uint32_t kQuests = 1 << 8;  // Source-only, explicit opt-in
constexpr uint32_t kAll = ~0u & ~kPriority & ~kCollision & ~kQuests;
}  // namespace OverworldOverlay

struct OverworldRenderRequest {
  int screen_id = 0;  // any screen in the area; children resolve to parent
  uint32_t overlay_flags = OverworldOverlay::kNone;
  int phase = -1;      // sprite game state 0..2; -1 draws every phase
  float scale = 1.0f;  // Finite [0.25, 8.0]; 1.0 = 512px per screen.
  // Composite the area's subscreen overlay (sky, fog, lava, canopy, ...) the
  // way the game layers it: background overlays show through backdrop pixels,
  // foreground overlays blend on top.
  bool area_overlay = true;
  // Raw runtime graphics (a project's [files] overworld_graphics_preview),
  // keyed by parent map. Applied to the area before drawing; empty = none.
  zelda3::OverworldGraphicsPreview graphics_preview;
  zelda3::OverworldGraphicsDisplayOverrides graphics_display_overrides;
};

// One overlay marker drawn on an overworld render, in area-local pixels.
struct OverworldRenderMarker {
  std::string kind;     // sprite, entrance, exit, hole, item
  int id = 0;           // sprite id, entrance id, exit room id, item id
  int phase = -1;       // sprites only
  int list_index = -1;  // sprites: index within the phase list
  int x = 0;
  int y = 0;
};

struct OverworldRenderResult {
  std::vector<uint8_t> png_data;
  int width = 0;
  int height = 0;
  int requested_screen = 0;
  int parent_screen = 0;
  std::string area_size;          // small, large, wide, tall
  int subscreen_overlay = -1;     // overlay screen composited, -1 = none
  bool graphics_preview = false;  // request's preview covered this area
  std::vector<int> screens;
  std::vector<OverworldRenderMarker> markers;
  std::vector<std::string> warnings;
};

// A connected line in unscaled room pixels (0-511).
using RenderPolyline = std::vector<std::pair<float, float>>;

struct RenderRequest {
  int room_id = 0;
  // Preview only. Index, position, direction, stored type and replacement.
  std::optional<std::array<int, 5>> preview_door;
  uint32_t overlay_flags = RenderOverlay::kNone;
  float scale = 1.0f;  // Finite [0.25, 8.0]; 1.0 = 512×512 native.
  // Unsaved sheet pixels (8bpp, 4096 bytes per sheet) to render instead of
  // GameData::graphics_buffer. See Room::SetGraphicsSheetOverrides().
  std::map<uint16_t, std::vector<uint8_t>> sheet_overrides;
  // 90-color dungeon palette to render instead of the room's ROM palette.
  // See Room::SetDungeonPaletteOverride().
  std::optional<gfx::SnesPalette> dungeon_palette_override;
  // Actual regular entrance ID in the selected ROM. When supplied, its room
  // must match room_id and its main graphics set supplies the render context.
  std::optional<int> entrance_id;
  // Actual entrance whose main graphics remain inherited while moving to
  // another room. Preview only; mutually exclusive with entrance_id.
  std::optional<int> graphics_entrance_id;
  // Suppress legacy CustomObjectManager dungeon_tile_patterns for this render.
  bool ignore_legacy_tile_patterns = false;
  // A plan preview must not publish diagnostic placeholders as authored art.
  bool require_drawn_objects = false;
  // Optional animated graphics sheet ID override for VRAM tiles $1B0-$1BF.
  // Preview only; does not modify the ROM animated sheet lookup table.
  std::optional<uint8_t> animated_sheet;
  // Animated tile frame index [0, 2] matching the 3-frame hardware cycle.
  int animated_frame = 0;
  // Render the room as one of its runtime states (see room_state_manifest.h)
  // instead of the saved room. Read-only: the state's object stream is drawn
  // from memory and its collision run list is applied to a copy of the maps.
  // With a state, the collision overlay shows the state's effective collision.
  std::optional<zelda3::ResolvedRoomState> room_state;
  // Render-only replacement object stream (two header bytes first), drawn from
  // memory without modifying any ROM image. Mutually exclusive with room_state.
  std::optional<std::vector<uint8_t>> object_stream_override;
  // Applied to the temporary render room only, after its three lists.
  struct AuthoredPlacement {
    zelda3::RoomObject object;
    std::vector<std::pair<int, uint8_t>> upper_stamps;
  };
  std::vector<AuthoredPlacement> authored_placements;
  std::vector<int> authored_stamp_outlines;
  // Outlines drawn on top when overlay_flags has kAnnotations. The caller
  // supplies them (z3ed reads the project's annotations.json), so the render
  // service needs no annotation model.
  std::vector<RenderPolyline> annotation_lines;
  // Render-only wall-kit try-on: these pages replace the room's wall sheets
  // and palette rows (zelda3::BuildWallKitRoomPreview). Preview only.
  std::vector<zelda3::WallKitPageSheet> wall_kit_pages;
  // Wall words for the try-on. Empty keeps the room's own words.
  std::map<uint16_t, std::vector<uint16_t>> wall_kit_class_words;
  // Read-only fallback profile from project files for uncompiled ROMs.
  // Ignored when the ROM carries compiled WKPM metadata.
  std::optional<zelda3::WallKitRoomProfile> project_wall_profile_fallback;
  // Optional explicit wall-kit preview mode (e.g. kDisabled for --abyss-gbc
  // when bypassing a dual-world Light-World kit).
  std::optional<zelda3::Room::WallKitPreviewMode> wall_kit_preview_mode;
  // Optional caller-resolved expanded object/door catalog (including
  // project-source JSON fallbacks for uncompiled ROMs).
  const zelda3::ExpandedEntityCatalog* expanded_catalog = nullptr;
  // Enables five-byte $F7 decoding for editable base ROMs whose project build
  // recipe or code-folder symbols install OOSO at build time.
  bool expanded_object_records = false;
  bool abyss_world_preview = false;
  std::shared_ptr<const zelda3::abyss_gbc::StyleView> abyss_style_preview;
  // Runtime graphics selected after the entrance and room header are read.
  // Applied to the temporary room only, before composing its style sheets.
  struct PreviewHeader {
    uint8_t main_blockset;
    uint8_t secondary_blockset;
    uint8_t palette;
  };
  std::optional<PreviewHeader> preview_header;

  // A caller may supply a project-specific sprite layout and its asset root.
  // Keep them local to this request so a second open project cannot inherit it.
  struct SpriteArtContext {
    std::string project_path;
    std::string assets_path;
    std::string hack_name;
    // Oracle keeps some sprite art beside the code that uploads it.
    std::string code_path;
  } sprite_art;
};

// Shared strict parser for CLI/API scale input. Rejects malformed, non-finite,
// and out-of-range values instead of silently clamping or using a default.
absl::StatusOr<float> ParseRenderScale(absl::string_view value);

struct RoomSpriteArt {
  int id;
  int origin_x;  // Room pixels before crop, scaling or clipping.
  int origin_y;
  std::string source;
  std::string status;
  std::string reason;
  int painted_pixels = 0;
};

struct RenderResult {
  std::vector<uint8_t> png_data;
  int width = 0;
  int height = 0;
  // Actual resolved context, captured after the room has rendered.
  int main_blockset = -1;
  std::string main_blockset_source;
  int effective_blockset = -1;
  int resolved_palette_id = -1;
  int resolved_animated_sheet = -1;
  // In sprite list order, including skipped or unavailable poses.
  std::vector<RoomSpriteArt> sprite_art;
  int animated_frame = 0;
  std::array<uint16_t, 8> graphics_sheets{};
  std::optional<zelda3::WallKitRoomProfile> wall_kit_profile;
  bool wall_kit_from_project = false;
  // Legacy CustomObjectManager dungeon_tile_patterns state observed for this
  // render (configured before suppression, active during draw, or ignored).
  bool legacy_tile_patterns_configured = false;
  bool legacy_tile_patterns_active = false;
  bool legacy_tile_patterns_ignored = false;
  // Objects in project-defined slots drawn without project data.
  int project_objects_without_data = 0;
  // Filled when a room state or the water overlay was requested: cells per
  // zelda3::WaterCellClass, and the cells the state's run list wrote.
  bool has_water_classes = false;
  std::array<int, zelda3::kWaterCellClassCount> water_cells{};
  int state_collision_cells = 0;
  // Wall-kit try-on: which sheets and palette rows the kit replaced.
  std::vector<std::string> wall_kit_notes;
};

// Metadata about a dungeon room — no rendering required.
struct RoomMetadata {
  int room_id = 0;
  uint8_t blockset = 0;
  uint8_t spriteset = 0;
  uint8_t palette = 0;
  int layout_id = 0;
  int effect = 0;
  int collision = 0;
  int tag1 = 0;
  int tag2 = 0;
  uint16_t message_id = 0;
  bool has_custom_collision = false;
  int object_count = 0;
  int sprite_count = 0;
};

// Renders dungeon rooms to PNG images headlessly (no ImGui or GPU required).
// rom and game_data are non-owning; caller must keep them alive.
// Thread-safe: each RenderDungeonRoom call is protected by an internal mutex.
class RenderService {
 public:
  RenderService(Rom* rom, zelda3::GameData* game_data);

  // Render room_id to PNG with the requested overlays at the given scale.
  absl::StatusOr<RenderResult> RenderDungeonRoom(const RenderRequest& req);
  absl::StatusOr<RenderResult> RenderDungeonRoom(const RenderRequest& req,
                                                 zelda3::RoomArtTrace* art);

  // Render the whole overworld area containing screen_id (ZSCustomOverworld
  // large/wide/tall aware) from current ROM data, with optional overlays.
  absl::StatusOr<OverworldRenderResult> RenderOverworldArea(
      const OverworldRenderRequest& req);
  absl::StatusOr<OverworldRenderResult> RenderOverworldAreaWithQuests(
      const OverworldRenderRequest& req, const std::string& placements,
      const std::string& art);

  // Return metadata for a room without rendering.
  absl::StatusOr<RoomMetadata> GetDungeonRoomMetadata(int room_id);

 private:
  // Convert the composite Bitmap's indexed+palette surface to an RGBA buffer.
  absl::StatusOr<std::vector<uint8_t>> BitmapToRgba(const gfx::Bitmap& bitmap,
                                                    int width, int height);

  // Paint requested overlays into an RGBA buffer (CPU rasterizer).
  // `effective` is the room's full collision (with any room state applied);
  // null when no room state or water overlay was requested.
  void ApplyOverlays(std::vector<uint8_t>& rgba, int width, int height,
                     const zelda3::Room& room, uint32_t flags, float scale,
                     const zelda3::RoomStateCollision* effective = nullptr,
                     bool room_state_collision = false,
                     const std::vector<RenderPolyline>& annotation_lines = {});

  // Encode an RGBA buffer to PNG bytes.
  absl::StatusOr<std::vector<uint8_t>> EncodePng(
      const std::vector<uint8_t>& rgba, int width, int height);

  Rom* rom_;                     // non-owning
  zelda3::GameData* game_data_;  // non-owning
  mutable std::mutex mu_;
};

}  // namespace service
}  // namespace app
}  // namespace yaze

#endif  // YAZE_APP_SERVICE_RENDER_SERVICE_H_
