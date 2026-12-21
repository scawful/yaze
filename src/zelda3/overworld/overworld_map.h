#ifndef YAZE_APP_ZELDA3_OVERWORLD_MAP_H
#define YAZE_APP_ZELDA3_OVERWORLD_MAP_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/gfx/types/snes_palette.h"
#include "app/gfx/types/snes_tile.h"
#include "core/rom_settings.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "zelda3/game_data.h"
#include "zelda3/graphics/resolved_graphics_context.h"
#include "zelda3/overworld/graphics_preview.h"
#include "zelda3/overworld/oosv_overlay_table.h"
#include "zelda3/overworld/overworld_event_overlay.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze {
namespace zelda3 {

static constexpr int kTileOffsets[] = {0, 8, 4096, 4104};

// 2 bytes for each overworld area (0x140)
constexpr int OverworldCustomAreaSpecificBGPalette = 0x140000;

// 1 byte, not 0 if enabled
constexpr int OverworldCustomAreaSpecificBGEnabled = 0x140140;

// Additional v3 constants
constexpr int OverworldCustomSubscreenOverlayArray =
    0x140340;  // 2 bytes for each overworld area (0x140)
constexpr int OverworldCustomSubscreenOverlayEnabled =
    0x140144;  // 1 byte, not 0 if enabled
constexpr int OverworldCustomAnimatedGFXArray =
    0x1402A0;  // 1 byte for each overworld area (0xA0)
constexpr int OverworldCustomAnimatedGFXEnabled =
    0x140143;  // 1 byte, not 0 if enabled
constexpr int OverworldCustomTileGFXGroupArray =
    0x140480;  // 8 bytes for each overworld area (0x500)
constexpr int OverworldCustomTileGFXGroupEnabled =
    0x140148;  // 1 byte, not 0 if enabled
constexpr int OverworldCustomMosaicArray =
    0x140200;  // 1 byte for each overworld area (0xA0)
constexpr int OverworldCustomMosaicEnabled =
    0x140142;  // 1 byte, not 0 if enabled

// Vanilla overlay constants
constexpr int kOverlayPointers =
    0x77664;  // 2 bytes for each overworld area (0x100)
constexpr int kOverlayPointersBank = 0x0E;  // Bank for overlay pointers
constexpr int kOverlayData1 = 0x77676;      // Check for custom overlay code
constexpr int kOverlayData2 = 0x77677;      // Custom overlay data pointer
constexpr int kOverlayCodeStart = 0x77657;  // Start of overlay code

// 1 byte for each overworld area (0xA0)
constexpr int OverworldCustomMainPaletteArray = 0x140160;
// 1 byte, not 0 if enabled
constexpr int OverworldCustomMainPaletteEnabled = 0x140141;

// ZSCustomOverworld default GFX groups (8 sheets each for LW, DW, SW). The
// game falls back to the world's sheet 7 entry when an area's animated GFX
// value is 0x00 or 0xFF (ReadAnimatedTable).
constexpr int OverworldCustomDefaultGFXGroups = 0x140980;

// Number of bytes at the top of graphics slot 7 that come from the animated
// tile sheet rather than the area's sheet 7 (the first two tile rows, 32
// tiles, in the 8bpp 128px-wide layout). The game keeps the door frames in
// the bottom half and streams the animated water/lava frames into the top.
constexpr int kAnimatedSheetSlotBytes = 0x800;

// v3 expanded constants
constexpr int kOverworldMessagesExpanded = 0x1417F8;
constexpr int kOverworldMapParentIdExpanded = 0x140998;
constexpr int kOverworldTransitionPositionYExpanded = 0x140F38;
constexpr int kOverworldTransitionPositionXExpanded = 0x141078;
constexpr int kOverworldScreenTileMapChangeByScreen1Expanded = 0x140A38;
constexpr int kOverworldScreenTileMapChangeByScreen2Expanded = 0x140B78;
constexpr int kOverworldScreenTileMapChangeByScreen3Expanded = 0x140CB8;
constexpr int kOverworldScreenTileMapChangeByScreen4Expanded = 0x140DF8;

inline int GetOverworldMessagesExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldMessagesExpanded,
      kOverworldMessagesExpanded));
}

inline int GetOverworldMapParentIdExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldMapParentExpanded,
      kOverworldMapParentIdExpanded));
}

inline int GetOverworldTransitionPositionYExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldTransitionPosYExpanded,
      kOverworldTransitionPositionYExpanded));
}

inline int GetOverworldTransitionPositionXExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldTransitionPosXExpanded,
      kOverworldTransitionPositionXExpanded));
}

inline int GetOverworldScreenChange1Expanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldScreenChange1Expanded,
      kOverworldScreenTileMapChangeByScreen1Expanded));
}

inline int GetOverworldScreenChange2Expanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldScreenChange2Expanded,
      kOverworldScreenTileMapChangeByScreen2Expanded));
}

inline int GetOverworldScreenChange3Expanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldScreenChange3Expanded,
      kOverworldScreenTileMapChangeByScreen3Expanded));
}

inline int GetOverworldScreenChange4Expanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldScreenChange4Expanded,
      kOverworldScreenTileMapChangeByScreen4Expanded));
}

constexpr int kOverworldSpecialSpriteGFXGroup = 0x016811;
constexpr int kOverworldSpecialGFXGroup = 0x016821;
constexpr int kOverworldSpecialPALGroup = 0x016831;
constexpr int kOverworldSpecialSpritePalette = 0x016841;
constexpr int kOverworldPalettesScreenToSetNew = 0x4C635;
constexpr int kOverworldSpecialSpriteGfxGroupExpandedTemp = 0x0166E1;
constexpr int kOverworldSpecialSpritePaletteExpandedTemp = 0x016701;

constexpr int transition_target_northExpanded = 0x1411B8;
constexpr int transition_target_westExpanded = 0x1412F8;

constexpr int kDarkWorldMapIdStart = 0x40;
constexpr int kSpecialWorldMapIdStart = 0x80;

/**
 * @brief Represents tile32 data for the overworld.
 */
using OverworldBlockset = std::vector<std::vector<uint16_t>>;

/**
 * @brief Overworld map tile32 data.
 */
typedef struct OverworldMapTiles {
  OverworldBlockset light_world;    // 64 maps
  OverworldBlockset dark_world;     // 64 maps
  OverworldBlockset special_world;  // 32 maps
} OverworldMapTiles;

/**
 * @brief Per-area render settings the game reads with the area id ($8A).
 *
 * The game indexes the ZSCustomOverworld main palette, animated GFX, tile GFX
 * group, and subscreen overlay tables with $8A, which is the parent screen of
 * a large/wide/tall area. The child screens' own table entries are never
 * read, so child maps render with their parent's values. The child's raw
 * values stay untouched so saves round-trip byte-for-byte.
 */
struct AreaRenderProperties {
  uint8_t main_palette = 0;
  uint8_t animated_gfx = 0;
  std::array<uint8_t, 8> custom_gfx_ids = {};
  uint16_t subscreen_overlay = 0x00FF;
  uint16_t area_specific_bg_color = 0;
  /// Native revision-4 table 410/411 values of the area root.
  uint8_t appearance_flags = 0;
  std::array<uint16_t, 128> appearance_bg_palette = {};
};

/// Source of slots 3-6 for roomset impact reporting. Custom v3 background
/// groups replace all eight slots, including $FF world-default entries.
enum class OverworldRoomsetSource {
  kSharedSessionGroup,
  kCustomTileGroups,
  kIndependentRomGroup,
};

enum class OverworldMainSlotSource {
  kSharedSessionGroup,
  kIndependentRomGroup,
  kAreaOverride,
  kCustomTileGroups,
};

struct OverworldMainSlotProvenance {
  int main_group_id = 0;
  uint8_t main_sheet = 0;
  uint8_t effective_sheet = 0;
  OverworldMainSlotSource source =
      OverworldMainSlotSource::kIndependentRomGroup;
  // Overworld slot 7 retains the main/area sheet in the bottom half; its top
  // half is replaced with animated tiles when the map is rendered.
  bool bottom_half_only = false;
};

/// Overworld screen whose tilemap the game shows as BG1 for a subscreen
/// overlay id (0x93 curtains, 0x95 sky, 0x96 pyramid, 0x97/0x9D fog, 0x9C
/// lava, and hack-defined ids up to 0x9F), or -1 for none (0x00FF).
inline int SubscreenOverlayScreen(uint16_t overlay_id) {
  if (overlay_id >= kSpecialWorldMapIdStart && overlay_id < 0xA0) {
    return overlay_id;
  }
  return -1;
}

/// OOSV v1-aware overlay resolver: when the ROM carries a valid OOSV v1 header
/// with a populated relocated entry for `overlay_id`, returns `overlay_id`;
/// otherwise falls back cleanly to the legacy special-world screen range.
inline int SubscreenOverlayScreen(uint16_t overlay_id,
                                  const OosvOverlayHeader* oosv) {
  if (oosv != nullptr && oosv->HasRelocatedOverlay(overlay_id)) {
    return static_cast<int>(overlay_id);
  }
  return SubscreenOverlayScreen(overlay_id);
}

/// True for overlays the game places behind the area (sky, pyramid, lava):
/// they show only through backdrop (color 0) pixels. Other overlays (fog,
/// curtains, canopy, rain) sit in front of the area.
/// Includes 0x0094 for behind-terrain cloud backdrops drawn on BG2's backdrop.
inline bool IsBackgroundSubscreenOverlay(uint16_t overlay_id) {
  return overlay_id == 0x0094 || overlay_id == 0x0095 || overlay_id == 0x0096 ||
         overlay_id == 0x009C;
}

inline bool IsBackgroundSubscreenOverlay(uint16_t overlay_id,
                                         const OosvOverlayHeader* oosv) {
  if (oosv != nullptr) {
    if (const auto* entry = oosv->FindEntry(overlay_id);
        entry != nullptr && entry->profile.is_populated()) {
      return entry->profile.is_backdrop_only();
    }
  }
  return IsBackgroundSubscreenOverlay(overlay_id);
}

// Editable relocation requires both streams and an enabled runtime profile.
// Never reinterpret an incomplete relocation as a playable screen.
inline bool IsOosvOverlayReady(const OosvOverlayHeader* header, uint16_t id) {
  const auto* entry = header ? header->FindEntry(id) : nullptr;
  return entry && entry->overlay_id == id && header->profiles_active() &&
         entry->profile.is_populated() && entry->high_pc && entry->low_pc;
}

inline bool HasSubscreenSource(const OosvOverlayHeader* header, uint16_t id,
                               int host, int count) {
  if (host < 0 || host >= count)
    return false;
  if (header && header->HasRelocatedOverlay(id))
    return IsOosvOverlayReady(header, id);
  const int screen = SubscreenOverlayScreen(id);
  return screen >= 0 && screen != host && screen < count;
}

enum class SubscreenLayerPlacement {
  kAuto = 0,
  kBackground,
  kForeground,
};

inline bool ResolveSubscreenLayerIsBackground(
    uint16_t overlay_id, SubscreenLayerPlacement placement,
    const OosvOverlayHeader* header = nullptr) {
  switch (placement) {
    case SubscreenLayerPlacement::kBackground:
      return true;
    case SubscreenLayerPlacement::kForeground:
      return false;
    case SubscreenLayerPlacement::kAuto:
    default:
      return IsBackgroundSubscreenOverlay(overlay_id, header);
  }
}

/// True when an overworld bitmap pixel shows the backdrop (area BG color).
/// Overworld graphics are 3bpp; slots loaded with the +8 offset map pixel 0
/// to color 8, which the map palette also sets to the backdrop color.
inline bool IsOverworldBackdropPixel(uint8_t index) {
  return (index & 0x07) == 0;
}

/// Sheet ids that fully determine a map's 64KB tileset (current_graphics):
/// the 16 static sheets plus the animated sheet that fills the top of slot 7.
using OverworldTilesetKey = std::array<uint8_t, 17>;

/**
 * @brief Represents a single Overworld map screen.
 */
class OverworldMap : public gfx::GfxContext {
  friend class OverworldModelTestPeer;

 public:
  OverworldMap() = default;
  OverworldMap(int index, Rom* rom, GameData* game_data = nullptr);
  OverworldMap(int index, Rom* rom, GameData* game_data,
               const core::RomAddressOverrides& addresses);
  static absl::StatusOr<OverworldMap> CreateFromLayout(
      int index, Rom* rom, GameData* game_data,
      const rom::LyraLayoutInspection* layout);
  static absl::StatusOr<OverworldMap> CreateFromLayout(
      int index, Rom* rom, GameData* game_data,
      std::shared_ptr<const rom::LyraLayoutInspection> layout);
  // Searchable compatibility entry point for existing descriptor previews.
  static absl::StatusOr<OverworldMap> CreateLyraPreview(
      int index, Rom* rom, GameData* game_data,
      const rom::LyraLayoutInspection* layout) {
    return CreateFromLayout(index, rom, game_data, layout);
  }

  void SetGraphicsPreview(const AreaGraphicsPreview& preview) {
    if (graphics_preview_ == preview)
      return;
    graphics_preview_ = preview;
    built_ = false;
  }
  bool HasGraphicsPreview() const { return !graphics_preview_.empty(); }
  const AreaGraphicsPreview& graphics_preview() const {
    return graphics_preview_;
  }

  void SetGraphicsDisplayOverride(
      const AreaGraphicsDisplayOverride& override_data) {
    if (graphics_display_override_ == override_data)
      return;
    graphics_display_override_ = override_data;
    built_ = false;
  }
  bool HasGraphicsDisplayOverride() const {
    return !graphics_display_override_.empty();
  }
  const AreaGraphicsDisplayOverride& graphics_display_override() const {
    return graphics_display_override_;
  }

  /// Ordinary 3bpp sheets in BG slots 0, 3, 4 and 5 use colors 8-15 of their
  /// palette row; the other slots use colors 0-7.
  static constexpr bool SlotUsesHighPaletteHalf(int slot) {
    return slot == 0 || slot == 3 || slot == 4 || slot == 5;
  }

  /// Where BuildTileset() takes one 8x8 graphics character from.
  struct GraphicsCharacterSource {
    enum class Kind { kNone, kSheet, kAnimatedSheet, kGraphicsPreview };
    Kind kind = Kind::kNone;
    int slot = 0;
    int sheet = -1;  // -1 for kNone and kGraphicsPreview
    bool sheet_override = false;
    bool high_palette_half = false;
  };
  /// `character` is 0-0x3FF (64 per slot). Requires LoadAreaGraphics().
  GraphicsCharacterSource GraphicsSourceForCharacter(int character) const;
  /// Source before resident preview transfers, including unsaved sheet edits.
  GraphicsCharacterSource BaseGraphicsSourceForCharacter(int character) const;

  const GameData* game_data() const { return game_data_; }
  void SetGameData(GameData* game_data) {
    if (game_data_ != game_data)
      palette_addresses_ = {};
    game_data_ = game_data;
  }

  /// Sheet pixels to use instead of GameData::graphics_buffer when
  /// BuildTileset() runs (8bpp, 4096 bytes per sheet). Lets a preview show
  /// unsaved graphics edits without writing the ROM or the shared GameData.
  /// Entries of the wrong size are ignored.
  void SetGraphicsSheetOverrides(
      std::map<uint16_t, std::vector<uint8_t>> overrides) {
    graphics_sheet_overrides_ = std::move(overrides);
  }

  /// True when resolved sheet assignments or source pixel revisions changed
  /// since BuildTileset(). Maps never built from the store report false.
  bool SourceSheetsChanged() const;

  absl::Status BuildMap(int count, int game_state, int world,
                        std::vector<gfx::Tile16>& tiles16,
                        OverworldBlockset& world_blockset);

  /**
   * @brief Build map with optional cached tileset for performance
   * @param cached_tileset Pre-computed tileset data (nullptr to build fresh)
   */
  absl::Status BuildMapWithCache(
      int count, int game_state, int world, std::vector<gfx::Tile16>& tiles16,
      OverworldBlockset& world_blockset,
      const std::vector<uint8_t>* cached_tileset,
      const std::vector<uint8_t>* cached_tile16_blockset = nullptr);

  void LoadAreaGraphics();
  friend ResolvedGraphicsContext DescribeOverworldGraphicsContext(
      const OverworldMap& map, const GraphicsContextIdentity& identity);
  absl::Status LoadPalette();
  absl::Status LoadOverlay();
  absl::Status LoadVanillaOverlayData();
  absl::Status BuildTileset();
  absl::Status BuildTiles16Gfx(std::vector<gfx::Tile16>& tiles16, int count);
  absl::Status BuildBitmap(OverworldBlockset& world_blockset);

  /**
   * @brief Build this area's subscreen overlay layer (512x512, 8bpp).
   *
   * The game draws the overlay screen's tilemap as BG1 with the current
   * area's graphics and palette, so the layer uses this map's tile16
   * blockset and indexes this map's palette. Pixels the overlay leaves
   * transparent are 0. For background overlays (sky, pyramid, lava) only
   * pixels where this map shows the backdrop are kept, so the layer can be
   * drawn on top of the map. Requires a built map.
   */
  absl::Status BuildSubscreenOverlayLayer(
      const OverworldBlockset& overlay_world_blockset, int overlay_screen,
      bool background, std::vector<uint8_t>* out) const;

  /// Changes every time BuildBitmap() produces new pixels (unique across
  /// maps), so views can tell when derived layers are stale.
  uint64_t bitmap_serial() const { return bitmap_serial_; }

  /**
   * @brief Use a pre-computed tileset from cache instead of rebuilding
   * @param cached_gfx The cached current_gfx_ data (64KB)
   */
  void UseCachedTileset(const std::vector<uint8_t>& cached_gfx) {
    current_gfx_ = cached_gfx;
    if (HasGraphicsPreview()) {
      base_tileset_gfx_ = current_gfx_;
    } else {
      base_tileset_gfx_.clear();
    }
    ApplyGraphicsPreview(graphics_preview_, current_gfx_);
    // Overworld::BuildMapWithTilesetCache only hands out an entry whose
    // recorded sheet revisions match the store, so these pixels are current.
    RecordSourceSheetRevisions();
  }

  void DrawAnimatedTiles();

  const std::vector<uint8_t>& current_tile16_blockset() const {
    return current_blockset_;
  }
  const std::vector<uint8_t>& current_graphics() const { return current_gfx_; }
  const std::vector<uint8_t>& base_tileset_graphics() const {
    return base_tileset_gfx_;
  }
  const gfx::SnesPalette& current_palette() const { return current_palette_; }
  const std::string& sprite_palette_warning() const {
    return sprite_palette_warning_;
  }
  // Set by LoadAreaGraphics() when a BG slot uses a sheet that loads blank.
  const std::string& graphics_warning() const { return graphics_warning_; }
  const std::vector<uint8_t>& bitmap_data() const { return bitmap_data_; }
  auto is_large_map() const { return large_map_; }
  auto is_initialized() const { return initialized_; }
  auto is_built() const { return built_; }
  auto parent() const { return parent_; }
  int index() const { return index_; }
  auto mutable_mosaic() { return &mosaic_; }
  auto mutable_current_palette() {
    // A display/project override has not declared a writable model source.
    palette_addresses_ = {};
    return &current_palette_;
  }
  const PaletteAddressMap& palette_addresses() const {
    return palette_addresses_;
  }

  void SetNotBuilt() { built_ = false; }

  auto area_graphics() const { return area_graphics_; }
  OverworldRoomsetSource roomset_source() const;
  OverworldMainSlotProvenance MainSlotProvenance(int slot) const;
  auto area_palette() const { return area_palette_; }
  auto sprite_graphics(int i) const { return sprite_graphics_[i]; }
  auto sprite_palette(int i) const { return sprite_palette_[i]; }
  auto message_id() const { return message_id_; }
  auto area_music(int i) const { return area_music_[i]; }
  auto static_graphics(int i) const { return static_graphics_[i]; }
  auto large_index() const { return large_index_; }
  auto area_size() const { return area_size_; }
  auto main_gfx_id() const { return main_gfx_id_; }

  auto main_palette() const { return main_palette_; }
  void set_main_palette(uint8_t palette) { main_palette_ = palette; }

  auto area_specific_bg_color() const { return area_specific_bg_color_; }
  void set_area_specific_bg_color(uint16_t color) {
    area_specific_bg_color_ = color;
  }

  // Standard metadata is loaded through the area parent for editing/rendering.
  // Preserve the screen's original raw slot until that model value is edited.
  // Keeping both values also restores the original bytes after Save/Undo/Save.
  uint8_t area_graphics_for_save() const {
    return AreaInfoForSave(0, area_graphics_);
  }
  uint8_t area_palette_for_save() const {
    return AreaInfoForSave(1, area_palette_);
  }
  uint8_t sprite_graphics_for_save(int state) const {
    return AreaInfoForSave(2 + state, sprite_graphics_[state]);
  }
  uint8_t sprite_palette_for_save(int state) const {
    return AreaInfoForSave(5 + state, sprite_palette_[state]);
  }

  auto subscreen_overlay() const { return subscreen_overlay_; }
  void set_subscreen_overlay(uint16_t overlay) { subscreen_overlay_ = overlay; }

  auto animated_gfx() const { return animated_gfx_; }
  void set_animated_gfx(uint8_t gfx) { animated_gfx_ = gfx; }

  auto game_state() const { return game_state_; }
  void set_game_state(int state) { game_state_ = state; }

  auto custom_tileset(int index) const { return custom_gfx_ids_[index]; }

  /// Render-time values: the area parent's settings for child screens (what
  /// the game uses), this map's own values otherwise.
  AreaRenderProperties area_render_properties() const;
  void InheritAreaProperties(const OverworldMap& area_parent);
  void ClearInheritedAreaProperties() { inherited_area_.reset(); }
  bool has_inherited_area_properties() const {
    return inherited_area_.has_value();
  }
  uint8_t render_main_palette() const {
    return area_render_properties().main_palette;
  }
  uint16_t render_subscreen_overlay() const {
    return area_render_properties().subscreen_overlay;
  }
  /// Native revision-4 per-physical-page appearance flags (table 410); 0 if absent.
  uint8_t native_appearance_flags() const { return appearance_flags_; }
  /// True when this page's own table 410 BG profile is the effective one.
  /// By default only an area root qualifies: the game reads every page of a
  /// large, wide or tall area through $8A (the parent), so a child page's own
  /// profile rows stay stored but do not render. The overworld feature flag
  /// kPreviewChildScreenAppearance lets child pages preview their own rows.
  bool uses_native_screen_appearance() const;
  void set_native_appearance_flags(uint8_t flags) { appearance_flags_ = flags; }
  /// Raw authored colors persist independently of the override presence flag.
  void set_native_appearance_bg_palette(std::array<uint16_t, 128> row) {
    appearance_bg_palette_ = std::move(row);
  }
  const std::array<uint16_t, 128>& native_appearance_bg_palette() const {
    return appearance_bg_palette_;
  }

  /// Sheet whose top half is shown in graphics slot 7 (animated water/lava
  /// frame 0). Resolved by LoadAreaGraphics().
  uint8_t animated_sheet() const { return animated_sheet_; }
  OverworldTilesetKey tileset_key() const;
  /// Whether static slot 0..15 reads a sheet, including explicit BG sheet zero.
  bool GraphicsSlotHasSource(int slot) const;
  /// BG slots explicitly selecting real sheet zero rather than an empty slot.
  uint8_t explicit_zero_bg_mask() const;

  // Overlay accessors (interactive Tile16 event overlays)
  auto overlay_id() const { return overlay_id_; }
  auto has_overlay() const { return has_overlay_; }
  const auto& overlay_data() const { return overlay_data_; }
  const MapEventOverlay& event_overlay() const { return event_overlay_; }
  MapEventOverlay* mutable_event_overlay() { return &event_overlay_; }
  void set_event_overlay(MapEventOverlay overlay) {
    event_overlay_ = std::move(overlay);
    event_overlay_loaded_ = true;
    SyncEventOverlayCompat();
  }
  void SyncEventOverlayCompat() {
    overlay_data_ = event_overlay_.raw_bytes;
    has_overlay_ = !event_overlay_.empty() || event_overlay_.has_unparsed_code;
    overlay_id_ = has_overlay_ ? static_cast<uint16_t>(index_) : 0;
  }

  SubscreenLayerPlacement subscreen_layer_placement() const {
    return subscreen_layer_placement_;
  }
  void set_subscreen_layer_placement(SubscreenLayerPlacement placement) {
    subscreen_layer_placement_ = placement;
  }
  bool effective_subscreen_is_background() const {
    return ResolveSubscreenLayerIsBackground(render_subscreen_overlay(),
                                             subscreen_layer_placement_);
  }

  // Mosaic expanded accessors
  const std::array<bool, 4>& mosaic_expanded() const {
    return mosaic_expanded_;
  }
  void set_mosaic_expanded(int index, bool value) {
    mosaic_expanded_[index] = value;
  }
  void set_custom_tileset(int index, uint8_t value) {
    custom_gfx_ids_[index] = value;
  }

  auto mutable_current_graphics() { return &current_gfx_; }
  auto mutable_area_graphics() { return &area_graphics_; }
  auto mutable_area_palette() { return &area_palette_; }
  auto mutable_sprite_graphics(int i) { return &sprite_graphics_[i]; }
  auto mutable_sprite_palette(int i) { return &sprite_palette_[i]; }
  auto mutable_message_id() { return &message_id_; }
  auto mutable_main_palette() { return &main_palette_; }
  auto mutable_animated_gfx() { return &animated_gfx_; }
  auto mutable_subscreen_overlay() { return &subscreen_overlay_; }
  auto mutable_area_music(int i) { return &area_music_[i]; }
  auto mutable_static_graphics(int i) { return &static_graphics_[i]; }

  auto set_area_graphics(uint8_t value) { area_graphics_ = value; }
  auto set_area_palette(uint8_t value) { area_palette_ = value; }
  void SyncAreaInfoBaselineForSave(size_t field, uint8_t value) {
    if (area_info_baseline_valid_ && field < raw_area_info_.size()) {
      raw_area_info_[field] = value;
    }
  }
  auto set_sprite_graphics(int i, uint8_t value) {
    sprite_graphics_[i] = value;
  }
  auto set_sprite_palette(int i, uint8_t value) { sprite_palette_[i] = value; }
  auto set_message_id(uint16_t value) { message_id_ = value; }

  uint8_t* mutable_custom_tileset(int index) { return &custom_gfx_ids_[index]; }

  void SetAsLargeMap(int parent_index, int quadrant) {
    parent_ = parent_index;
    large_index_ = quadrant;
    large_map_ = true;
    area_size_ = AreaSizeEnum::LargeArea;
  }

  // Wide areas use quadrants 0 (left) and 1 (right); tall areas use 0 (top)
  // and 2 (bottom). The transition savers read these values.
  void SetAsWideMap(int parent_index, int quadrant) {
    parent_ = parent_index;
    large_index_ = quadrant;
    large_map_ = false;
    area_size_ = AreaSizeEnum::WideArea;
  }

  void SetAsTallMap(int parent_index, int quadrant) {
    parent_ = parent_index;
    large_index_ = quadrant;
    large_map_ = false;
    area_size_ = AreaSizeEnum::TallArea;
  }

  void SetAsSmallMap(int index = -1) {
    if (index != -1)
      parent_ = index;
    else
      parent_ = index_;
    large_index_ = 0;
    large_map_ = false;
    area_size_ = AreaSizeEnum::SmallArea;
  }

  // Rectangular areas retain the 2x2 quadrant numbering: right=1, bottom=2.
  void SetAreaSize(AreaSizeEnum size, int quadrant = 0) {
    area_size_ = size;
    large_map_ = (size == AreaSizeEnum::LargeArea);
    large_index_ = quadrant;
  }

  void SetParent(int parent_index) { parent_ = parent_index; }

  /**
   * @brief Free memory-heavy data while preserving map identity
   *
   * This method is called by LRU eviction to free memory.
   * IMPORTANT: Do NOT reset index_, parent_, rom_, or other identity fields!
   * The map must be rebuildable using EnsureMapBuilt() after eviction.
   */
  void Destroy() {
    // Free memory-heavy data
    current_blockset_.clear();
    current_gfx_.clear();
    base_tileset_gfx_.clear();
    bitmap_data_.clear();
    map_tiles_.light_world.clear();
    map_tiles_.dark_world.clear();
    map_tiles_.special_world.clear();

    // Reset build state (allows rebuild)
    built_ = false;
    initialized_ = false;

    // Reset runtime state (will be recomputed on rebuild)
    world_ = 0;
    game_state_ = 0;
    main_gfx_id_ = 0;

    // NOTE: Do NOT reset these identity fields - they are needed for rebuild:
    // - index_: Map's position in overworld array (used for ROM lookups)
    // - parent_: Map's parent relationship (for large maps)
    // - rom_: ROM pointer (needed for data access)
    // - large_map_, large_index_, area_size_: Map structure info
    // - message_id_, area_graphics_, area_palette_, etc: Loaded from ROM on rebuild
  }

 private:
  OverworldMap(int index, Rom* rom, GameData* game_data, bool seed_area_parent,
               bool skip_legacy_data = false,
               const core::RomAddressOverrides* addresses = nullptr);
  absl::Status LoadLayoutProperties();
  void CopyAnimatedSheetIntoSlot7();
  void LoadAreaInfo();
  void CaptureAreaInfoBaseline();
  uint8_t AreaInfoForSave(size_t field, uint8_t value) const {
    return area_info_baseline_valid_ && parent_ == loaded_area_info_parent_ &&
                   value == loaded_area_info_[field]
               ? raw_area_info_[field]
               : value;
  }
  void LoadCustomOverworldData();
  void SetupCustomTileset(uint8_t asm_version);

  void LoadMainBlocksetId();
  int ComputeMainBlocksetId() const;
  bool UsesSessionMainGraphicsGroup() const;
  bool UsesSessionAreaGraphicsGroup() const;
  bool UsesSessionSpriteGraphicsGroup() const;
  std::array<uint8_t, 8> ResolveMainGraphicsGroup() const;
  std::array<uint8_t, 4> ResolveAreaGraphicsGroup() const;
  std::array<uint8_t, 4> ResolveSpriteGraphicsGroup() const;
  std::array<uint8_t, 16> ResolveStaticGraphics() const;
  void LoadDeathMountainGFX();
  uint8_t ComputeWorldBasedMainPalette() const;

  void ProcessGraphicsBuffer(int index, int static_graphics_offset, int size,
                             const uint8_t* all_gfx);
  absl::StatusOr<gfx::SnesPalette> GetPalette(const gfx::PaletteGroup& group,
                                              int index, int previous_index,
                                              int limit,
                                              int* resolved_index = nullptr);

  // Helper to get version constants from game_data or default to US
  zelda3_version_pointers version_constants() const {
    return kVersionConstantsMap.at(game_data_ ? game_data_->version
                                              : zelda3_version::US);
  }

  Rom* rom_ = nullptr;
  GameData* game_data_ = nullptr;
  core::RomAddressOverrides address_overrides_;
  std::shared_ptr<const rom::LyraLayoutInspection> descriptor_layout_;

  bool built_ = false;
  bool large_map_ = false;
  bool initialized_ = false;
  bool mosaic_ = false;

  int index_ = 0;                                     // Map index
  int parent_ = 0;                                    // Parent map index
  int large_index_ = 0;                               // Quadrant ID [0-3]
  int world_ = 0;                                     // World ID [0-2]
  int game_state_ = 0;                                // Game state [0-2]
  int main_gfx_id_ = 0;                               // Main Gfx ID
  AreaSizeEnum area_size_ = AreaSizeEnum::SmallArea;  // Area size for v3

  uint16_t message_id_ = 0;
  uint8_t area_graphics_ = 0;
  uint8_t area_palette_ = 0;
  uint8_t main_palette_ = 0;        // Custom Overworld Main Palette ID
  uint8_t animated_gfx_ = 0;        // Custom Overworld Animated ID
  uint16_t subscreen_overlay_ = 0;  // Custom Overworld Subscreen Overlay ID
  uint16_t area_specific_bg_color_ =
      0;  // Custom Overworld Area-Specific Background Color
  uint8_t animated_sheet_ = 0;  // Sheet for the top half of slot 7
  uint64_t bitmap_serial_ = 0;
  std::optional<AreaRenderProperties> inherited_area_;
  /// Table 410 byte: bit0 = physical-page BG profile; bit1 = full BG128 palette row.
  uint8_t appearance_flags_ = 0;
  std::array<uint16_t, 128> appearance_bg_palette_{};
  std::array<uint8_t, 8> loaded_area_info_{};
  std::array<uint8_t, 8> raw_area_info_{};
  int loaded_area_info_parent_ = -1;
  bool area_info_baseline_valid_ = false;

  std::array<uint8_t, 8> custom_gfx_ids_ = {};
  std::array<uint8_t, 3> sprite_graphics_;
  std::array<uint8_t, 3> sprite_palette_;
  std::array<uint8_t, 4> area_music_;
  std::array<uint8_t, 16> static_graphics_;

  std::array<bool, 4> mosaic_expanded_;

  // Overlay support (interactive Tile16 event overlays)
  uint16_t overlay_id_ = 0;
  bool has_overlay_ = false;
  bool event_overlay_loaded_ = false;
  std::vector<uint8_t> overlay_data_;
  MapEventOverlay event_overlay_;
  SubscreenLayerPlacement subscreen_layer_placement_ =
      SubscreenLayerPlacement::kAuto;

  std::vector<uint8_t> current_blockset_;
  std::vector<uint8_t> current_gfx_;
  // Pre-preview ordinary tileset retained while a graphics preview is active so
  // BuildTiles16Gfx() can render Tile16s not remapped by display_words cleanly.
  std::vector<uint8_t> base_tileset_gfx_;
  std::vector<uint8_t> bitmap_data_;

  OverworldMapTiles map_tiles_;
  gfx::SnesPalette current_palette_;
  // Display-only diagnostic. Unavailable OBJ colors must not hide valid BG
  // terrain or rewrite the authored sprite palette selectors.
  std::string sprite_palette_warning_;
  // Display-only diagnostic for BG sheets with no table address or source row.
  std::string graphics_warning_;
  PaletteAddressMap palette_addresses_{};
  std::map<uint16_t, std::vector<uint8_t>> graphics_sheet_overrides_;
  AreaGraphicsPreview graphics_preview_;
  AreaGraphicsDisplayOverride graphics_display_override_;
  // Store revision of each static_graphics_ slot at the last BuildTileset();
  // 0 for slots not read from the store.
  static constexpr int kNumSourceSheets = 17;  // 16 slots + animated sheet
  std::array<uint64_t, kNumSourceSheets> source_sheet_revisions_{};
  bool source_assignments_recorded_ = false;
  uint8_t source_explicit_zero_bg_mask_ = 0;
  uint16_t SourceSheetForRevision(int i) const;
  bool HasSourceSheet(int i) const;
  void RecordSourceSheetRevisions();
};

}  // namespace zelda3
}  // namespace yaze

#endif
