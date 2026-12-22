#ifndef YAZE_APP_DATA_OVERWORLD_H
#define YAZE_APP_DATA_OVERWORLD_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "app/gfx/types/snes_tile.h"
#include "core/rom_settings.h"
#include "imgui.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/native_overworld_authoring_metadata.h"
#include "rom/native_overworld_endpoint_io.h"
#include "rom/native_overworld_item_io.h"
#include "rom/rom.h"
#include "zelda3/common.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/diggable_tiles.h"
#include "zelda3/overworld/oosv_overlay_table.h"
#include "zelda3/overworld/overworld_area_split.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_geometry.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/overworld_layout.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_sprite_io.h"
#include "zelda3/overworld/overworld_tile16_bank.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/overworld/zscream_custom_layout.h"
#include "zelda3/sprite/sprite.h"

// =============================================================================
// Overworld Data Layer
// =============================================================================
//
// ARCHITECTURE OVERVIEW:
// ----------------------
// The Overworld class is the central data manager for A Link to the Past's
// overworld system. It handles 160 map screens across three worlds:
//   - Light World: Maps 0x00-0x3F (64 maps)
//   - Dark World: Maps 0x40-0x7F (64 maps)
//   - Special World: Maps 0x80-0x9F (32 maps, expandable to 0xBF with patches)
//
// DATA ORGANIZATION:
// ------------------
// The overworld uses a hierarchical tile system:
//   - Tile32: 32x32 pixel blocks composed of four Tile16s
//   - Tile16: 16x16 pixel blocks composed of four Tile8s
//   - Tile8: 8x8 pixel base tiles from graphics sheets
//
// Map tile data is stored as arrays of Tile16 IDs in OverworldBlockset:
//   - map_tiles_.light_world: 64 maps of 32x32 tile16 IDs each
//   - map_tiles_.dark_world: 64 maps of 32x32 tile16 IDs each
//   - map_tiles_.special_world: 32+ maps of 32x32 tile16 IDs each
//
// SAVE SYSTEM DOCUMENTATION:
// --------------------------
// The save workflow is controlled by feature flags in OverworldEditor::Save().
// Each component saves independently but some have ordering dependencies.
//
// SAVE ORDER AND DEPENDENCIES:
//
// 1. TILE DEFINITIONS (must be saved first, others depend on these IDs):
//    - CreateTile32Tilemap(): Build tile32 from current tile16 data
//    - SaveMap32Tiles(): Write tile32 definitions to ROM
//    - SaveMap16Tiles(): Write tile16 definitions to ROM
//    - SaveOverworldMaps(): Write compressed map tile data
//
// 2. ENTITIES (independent, can save in any order):
//    - SaveEntrances(): Entrance warps to underworld
//    - SaveExits(): Exit points returning from underworld
//    - SaveItems(): Hidden items on overworld
//
// 3. PROPERTIES (independent, can save in any order):
//    - SaveMapProperties(): Graphics, palettes, messages per area
//    - SaveMusic(): Music IDs per area and game state
//    - SaveAreaSizes(): Area size enum for v3+ ROMs
//
// 4. CUSTOM FEATURES (v2+/v3+ only):
//    - SaveCustomOverworldASM(): Custom feature enable flags
//    - SaveAreaSpecificBGColors(): Per-area background colors (v2+)
//    - SaveMapOverlays(): Interactive overlay data
//
// TESTING SAVE FUNCTIONALITY:
// ---------------------------
// To test individual save components:
//   1. Enable only one feature flag at a time in core::FeatureFlags
//   2. Make changes to that component in the editor
//   3. Save ROM and verify changes in an emulator
//   4. Check for corruption by loading saved ROM back into editor
//
// Round-trip testing:
//   1. Load vanilla ROM
//   2. Make changes to all components
//   3. Save ROM
//   4. Close and reopen ROM
//   5. Verify all changes persisted correctly
//
// See app/editor/overworld/README.md for complete workflow documentation.
// =============================================================================

namespace yaze::zelda3 {

inline constexpr int kEssentialMapsPerWorld = 1;

constexpr int GravesYTilePos = 0x49968;          // short (0x0F entries)
constexpr int GravesXTilePos = 0x49986;          // short (0x0F entries)
constexpr int GravesTilemapPos = 0x499A4;        // short (0x0F entries)
constexpr int GravesGFX = 0x499C2;               // short (0x0F entries)
constexpr int GravesXPos = 0x4994A;              // short (0x0F entries)
constexpr int GravesYLine = 0x4993A;             // short (0x08 entries)
constexpr int GravesCountOnY = 0x499E0;          // Byte 0x09 entries
constexpr int GraveLinkSpecialHole = 0x46DD9;    // short
constexpr int GraveLinkSpecialStairs = 0x46DE0;  // short

constexpr int kOverworldMapPaletteIds = 0x7D1C;
constexpr int kOverworldSpritePaletteIds = 0x7B41;
constexpr int kOverworldSpritePaletteGroup = 0x75580;
constexpr int kOverworldSpriteset = 0x7A41;
constexpr int kOverworldSpecialGfxGroup = 0x16821;
constexpr int kOverworldSpecialPalGroup = 0x16831;
constexpr int kOverworldSpritesBeginning = 0x4C881;
constexpr int kOverworldSpritesAgahnim = 0x4CA21;
constexpr int kOverworldSpritesZelda = 0x4C901;

constexpr int kAreaGfxIdPtr = 0x7C9C;
constexpr int kOverworldMessageIds = 0x3F51D;

constexpr int kOverworldMusicBeginning = 0x14303;
constexpr int kOverworldMusicZelda = 0x14303 + 0x40;
constexpr int kOverworldMusicMasterSword = 0x14303 + 0x80;
constexpr int kOverworldMusicAgahnim = 0x14303 + 0xC0;
constexpr int kOverworldMusicDarkWorld = 0x14403;
constexpr int kOverworldEntranceAllowedTilesLeft = 0xDB8C1;
constexpr int kOverworldEntranceAllowedTilesRight = 0xDB917;

// 0x00 = small maps, 0x20 = large maps
constexpr int kOverworldMapSize = 0x12844;

// 0x01 = small maps, 0x03 = large maps
constexpr int kOverworldMapSizeHighByte = 0x12884;

// relative to the WORLD + 0x200 per map
// large map that are not == parent id = same position as their parent!
// eg for X position small maps :
// 0000, 0200, 0400, 0600, 0800, 0A00, 0C00, 0E00
// all Large map would be :
// 0000, 0000, 0400, 0400, 0800, 0800, 0C00, 0C00
constexpr int kOverworldMapParentId = 0x125EC;
constexpr int kOverworldTransitionPositionY = 0x128C4;
constexpr int kOverworldTransitionPositionX = 0x12944;
constexpr int kOverworldScreenSize = 0x1788D;
constexpr int kOverworldScreenSizeForLoading = 0x4C635;

constexpr int kOverworldScreenTileMapChangeByScreen1 = 0x12634;
constexpr int kOverworldScreenTileMapChangeByScreen2 = 0x126B4;
constexpr int kOverworldScreenTileMapChangeByScreen3 = 0x12734;
constexpr int kOverworldScreenTileMapChangeByScreen4 = 0x127B4;

constexpr int kOverworldMapDataOverflow = 0x130000;

constexpr int kTransitionTargetNorth = 0x13EE2;
constexpr int kTransitionTargetWest = 0x13F62;
constexpr int overworldCustomMosaicASM = 0x1301D0;
constexpr int overworldCustomMosaicArray = 0x1301F0;

// Expanded tile16 and tile32
constexpr int kMap16TilesExpanded = 0x1E8000;
constexpr int kMap32TileTRExpanded = 0x020000;
constexpr int kMap32TileBLExpanded = 0x1F0000;
constexpr int kMap32TileBRExpanded = 0x1F8000;
constexpr int kMap32TileCountExpanded = 0x0067E0;
constexpr int kMap32ExpandedFlagPos = 0x01772E;  // 0x04
constexpr int kMap16ExpandedFlagPos = 0x02FD28;  // 0x0F

constexpr int overworldSpritesBeginingExpanded = 0x141438;
constexpr int overworldSpritesZeldaExpanded = 0x141578;
constexpr int overworldSpritesAgahnimExpanded = 0x1416B8;
constexpr int overworldSpritesDataStartExpanded = 0x04C881;

constexpr int overworldSpecialSpriteGFXGroupExpandedTemp = 0x0166E1;
constexpr int overworldSpecialSpritePaletteExpandedTemp = 0x016701;

constexpr int ExpandedOverlaySpace = 0x120000;

// Expanded pointer table markers for tail map support (maps 0xA0-0xBF)
// Set by TailMapExpansion.asm patch after ZSCustomOverworld v3
constexpr int kExpandedPtrTableMarker = 0x1423FF;  // Location of marker byte
constexpr uint8_t kExpandedPtrTableMagic = 0xEA;   // Marker value when applied
constexpr int kExpandedPtrTableHigh = 0x142400;    // New high table location
constexpr int kExpandedPtrTableLow = 0x142640;     // New low table location
// kExpandedMapCount is defined in zelda3/common.h

constexpr int overworldTilesType = 0x071459;
constexpr int overworldMessages = 0x03F51D;
constexpr int overworldMessagesExpanded = 0x1417F8;

inline int GetMap16TilesExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldMap16Expanded, kMap16TilesExpanded));
}

inline int GetMap32TileTRExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldMap32TrExpanded, kMap32TileTRExpanded));
}

inline int GetMap32TileBLExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldMap32BlExpanded, kMap32TileBLExpanded));
}

inline int GetMap32TileBRExpanded() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldMap32BrExpanded, kMap32TileBRExpanded));
}

inline int GetExpandedPtrTableMarker() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldExpandedPtrMarker,
      kExpandedPtrTableMarker));
}

inline uint8_t GetExpandedPtrTableMagic() {
  return static_cast<uint8_t>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldExpandedPtrMagic, kExpandedPtrTableMagic));
}

inline int GetExpandedPtrTableHigh() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldExpandedPtrHigh, kExpandedPtrTableHigh));
}

inline int GetExpandedPtrTableLow() {
  return static_cast<int>(core::RomSettings::Get().GetAddressOr(
      core::RomAddressKey::kOverworldExpandedPtrLow, kExpandedPtrTableLow));
}

constexpr int kOverworldCompressedMapPos = 0x058000;
constexpr int kOverworldCompressedOverflowPos = 0x137FFF;

constexpr int kNumTileTypes = 0x200;
constexpr int kMap16Tiles = 0x78000;

constexpr int kNumTile16Individual = 4096;
constexpr int Map32PerScreen = 256;
constexpr int NumberOfMap16 = 3752;    // 4096
constexpr int NumberOfMap16Ex = 4096;  // 4096
// Tile16 definitions SaveMap16Tiles/SaveMap16Expanded write. A vanilla ROM
// still loads 4096 entries, but the ones past 3752 are unrelated ROM data.
constexpr int SavableTile16Count(bool expanded_tile16) {
  return expanded_tile16 ? NumberOfMap16Ex : NumberOfMap16;
}
// Tile32 definitions are packed four-at-a-time into six bytes in each of the
// four quadrant tables. Keep byte spans and definition capacities distinct:
// the expanded table length is a byte count, not a Tile32 count.
constexpr int kMap32DefinitionsPerPackedGroup = 4;
constexpr int kMap32BytesPerPackedGroup = 6;
constexpr int kMap32TileStorageBytesVanilla = 0x33F0;
constexpr int kMap32TileStorageBytesExpanded = kMap32TileCountExpanded;

constexpr int Map32DefinitionCapacityForStorageBytes(int storage_bytes) {
  return storage_bytes <= 0 ? 0
                            : (storage_bytes / kMap32BytesPerPackedGroup) *
                                  kMap32DefinitionsPerPackedGroup;
}

constexpr int kMap32DefinitionCapacityVanilla =
    Map32DefinitionCapacityForStorageBytes(kMap32TileStorageBytesVanilla);
constexpr int kMap32DefinitionCapacityExpanded =
    Map32DefinitionCapacityForStorageBytes(kMap32TileStorageBytesExpanded);

// Compatibility alias for callers that still use the historical name.
constexpr int LimitOfMap32 = kMap32DefinitionCapacityVanilla;
constexpr int NumberOfOWSprites = 352;
constexpr int NumberOfMap32 = Map32PerScreen * kNumOverworldMaps;
constexpr int kNumMapsPerWorld = 0x40;

struct OverworldRomProfile {
  enum class LayoutKind {
    kLegacy,
    kOlderTailEa,
    kLyraOffline,
    kNativeSpecialOverworld,
    kZScreamPerSheet,
    kUnknownCustom,
  };
  LayoutKind layout_kind = LayoutKind::kLegacy;
  zscream::LayoutDialect zscream_layout = zscream::LayoutDialect::kUnmarked;
  rom::LyraLayoutInspection lyra_layout;
  uint8_t asm_version = 0xFF;
  OverworldVersion version = OverworldVersion::kVanilla;
  bool is_vanilla = true;
  bool supports_expanded_space = false;
  bool supports_area_enum = false;
  bool supports_custom_bg_colors = false;
  bool has_expanded_tile16 = false;
  bool has_expanded_tile32 = false;
  bool has_expanded_entrances = false;
  bool holes_merged_with_entrances = false;
  bool has_expanded_tables = false;
  bool has_tail_map_expansion = false;
  // Detected ROM map-slot storage (160 or 192). Not write authority.
  int editable_map_count = kSpecialWorldMapIdStart + 0x20;
  int materialized_map_count = kNumOverworldMaps;
  int special_storage_slots = 0x20;
};

inline int Map32StorageBytesForProfile(const OverworldRomProfile& profile) {
  return profile.has_expanded_tile32 ? kMap32TileStorageBytesExpanded
                                     : kMap32TileStorageBytesVanilla;
}

inline int Map32DefinitionCapacityForProfile(
    const OverworldRomProfile& profile) {
  return Map32DefinitionCapacityForStorageBytes(
      Map32StorageBytesForProfile(profile));
}

inline bool IsValidRomAddress(const Rom& rom, int address) {
  return address >= 0 && static_cast<size_t>(address) < rom.size();
}

inline uint8_t ReadRomByteOr(const Rom& rom, int address, uint8_t fallback) {
  if (!IsValidRomAddress(rom, address)) {
    return fallback;
  }
  return rom.data()[address];
}

inline bool IsSpecialTailMapExpansionEnabled(const Rom& rom) {
  return InspectOverworldLayout(
             rom, OverworldLayoutOptions::WithProjectRomSettings())
      .has_validated_ea_tail();
}

inline OverworldRomProfile ToOverworldRomProfile(
    const OverworldLayout& layout) {
  OverworldRomProfile profile;
  profile.zscream_layout = layout.zscream_layout;
  profile.lyra_layout = layout.lyra_layout;
  profile.asm_version = layout.asm_version;
  profile.version = layout.version;
  profile.is_vanilla = layout.is_vanilla;
  profile.supports_expanded_space = layout.supports_expanded_space;
  profile.supports_area_enum = layout.supports_area_enum;
  profile.supports_custom_bg_colors = layout.supports_custom_bg_colors;
  profile.has_expanded_tile16 = layout.has_expanded_tile16;
  profile.has_expanded_tile32 = layout.has_expanded_tile32;
  profile.has_expanded_entrances = layout.has_expanded_entrances;
  profile.holes_merged_with_entrances = layout.holes_merged_with_entrances;
  profile.has_expanded_tables = layout.has_expanded_tables;
  profile.has_tail_map_expansion = layout.has_validated_ea_tail();
  switch (layout.layout_kind) {
    case OverworldLayout::LayoutKind::kLegacy:
      profile.layout_kind = OverworldRomProfile::LayoutKind::kLegacy;
      break;
    case OverworldLayout::LayoutKind::kOlderTailEa:
      profile.layout_kind = OverworldRomProfile::LayoutKind::kOlderTailEa;
      break;
    case OverworldLayout::LayoutKind::kLyraOffline:
      profile.layout_kind = OverworldRomProfile::LayoutKind::kLyraOffline;
      break;
    case OverworldLayout::LayoutKind::kNativeSpecialOverworld:
      profile.layout_kind =
          OverworldRomProfile::LayoutKind::kNativeSpecialOverworld;
      break;
    case OverworldLayout::LayoutKind::kZScreamPerSheet:
      profile.layout_kind = OverworldRomProfile::LayoutKind::kZScreamPerSheet;
      break;
    case OverworldLayout::LayoutKind::kUnknownCustom:
      profile.layout_kind = OverworldRomProfile::LayoutKind::kUnknownCustom;
      break;
  }
  profile.editable_map_count = layout.storage_slot_capacity;
  profile.materialized_map_count = layout.materialized_model_slots;
  profile.special_storage_slots = layout.special_storage_slots;
  return profile;
}

inline OverworldRomProfile DetectOverworldRomProfile(const Rom& rom) {
  return ToOverworldRomProfile(InspectOverworldLayout(
      rom, OverworldLayoutOptions::WithProjectRomSettings()));
}

inline int WorldForOverworldMap(int map_index) {
  if (map_index >= kSpecialWorldMapIdStart) {
    return 2;
  }
  if (map_index >= kDarkWorldMapIdStart) {
    return 1;
  }
  return 0;
}

inline bool IsSameOverworldWorld(int a, int b) {
  return WorldForOverworldMap(a) == WorldForOverworldMap(b);
}

inline bool CanPersistLegacyMultiAreaMap(int map_index) {
  return map_index >= 0 && map_index < kSpecialWorldMapIdStart;
}

inline bool CanPersistLegacyScreenSize(int map_index) {
  return map_index >= 0 && map_index < kSpecialWorldMapIdStart;
}

inline int LegacyParentTableIndexForMap(int map_index) {
  return map_index & 0x3F;
}

inline uint8_t LegacyParentTableValueForMap(int parent_index) {
  return static_cast<uint8_t>(parent_index & 0x3F);
}

inline int LegacyScreenSizeTableIndexForMap(int map_index) {
  return map_index;
}

/**
 * @brief Represents the full Overworld data, light and dark world.
 *
 * This class is responsible for loading and saving the overworld data,
 * as well as creating the tilesets and tilemaps for the overworld.
 *
 * The Overworld manages 160 map screens across three worlds and provides
 * the data layer that the OverworldEditor UI operates on.
 *
 * @see OverworldMap for individual map data
 * @see OverworldEditor for the UI layer
 * @see overworld_version_helper.h for version detection
 */

/// The 4096 tile16 definitions (vanilla table at kMap16Tiles, or the
/// expanded table when the ROM has one). `expanded` reports which was read.
absl::StatusOr<std::vector<gfx::Tile16>> ReadMap16Tiles(
    const Rom& rom, bool* expanded = nullptr);
absl::StatusOr<std::vector<gfx::Tile16>> ReadMap16Tiles(
    const Rom& rom, const OverworldLayoutOptions& options, bool* expanded);

// Room left in the native placement table. Every placement ever added holds a
// slot until it is deleted, saved and reopened, so the count of live sprites
// alone does not say how many more can be placed.
// A full table does not stop sprite adds: they go in without a placement ID.
struct NativePlacementCapacity {
  int total = 0;
  int available = 0;  // unused slots plus deleted sprites that can give theirs
  int held = 0;       // sprites deleted since opening; freed by save + reopen
};

// Empty while there is comfortable room for more sprites.
std::string NativePlacementCapacityWarning(
    const NativePlacementCapacity& capacity);
std::string NativeSpriteDataWarning(const rom::NativeSpriteDataRoom& room);

class Overworld {
  friend class OverworldModelTestPeer;

 public:
  Overworld(Rom* rom, GameData* game_data = nullptr)
      : rom_(rom), game_data_(game_data) {}

  void SetGameData(GameData* game_data) { game_data_ = game_data; }

  /// @brief Get version-specific ROM addresses
  zelda3_version_pointers version_constants() const {
    return kVersionConstantsMap.at(game_data_ ? game_data_->version
                                              : zelda3_version::US);
  }

  // ===========================================================================
  // Loading Methods
  // ===========================================================================

  /// @brief Load all overworld data from ROM
  absl::Status Load(Rom* rom);
  absl::Status Load(Rom* rom, const OverworldLayoutOptions& options) {
    set_layout_inspect_options(options);
    return Load(rom);
  }
  // Inspect runtime lists without binding authoring identities. Compiled patches
  // can deliberately replace source sprites while retaining their positions.
  static absl::StatusOr<std::unique_ptr<const Overworld>> InspectEntities(
      Rom* rom, bool sprites_only);
  int inspected_sprite_maps() const;
  // Historical revision-1/2 inspection path. Native special overworld uses normal Load.
  absl::Status LoadLyraTerrainPreview(Rom* rom);
  bool is_lyra_preview() const {
    return descriptor_layout_.presence == rom::LyraLayoutPresence::kValid &&
           !rom::IsNativeSpecialOverworldLayout(descriptor_layout_);
  }
  int materialized_map_count() const {
    return static_cast<int>(overworld_maps_.size());
  }
  int inspected_map_count() const {
    if (descriptor_layout_.presence == rom::LyraLayoutPresence::kValid) {
      return descriptor_layout_.capacity;
    }
    if (has_tail_map_expansion_) {
      return kExpandedMapCount;
    }
    return kNumOverworldMaps;
  }
  bool descriptor_sprite_display_available() const { return false; }
  bool lyra_a0_terrain_writable() const {
    return is_lyra_preview() && descriptor_layout_.a0_terrain_write_supported;
  }
  const std::array<uint16_t, 256>& lyra_a0_tiles() const {
    return lyra_a0_tiles_;
  }
  absl::Status SetLyraA0Tile32(int x, int y, uint16_t tile);

  /// @brief Load overworld map tile data
  absl::Status LoadOverworldMaps();

  /// @brief Load tile type collision data
  void LoadTileTypes();
  // Resolve collision metadata for the selected map. Custom per-sheet data is
  // read-only until a matching writer has been qualified with the team editor.
  absl::StatusOr<std::array<uint8_t, kNumTileTypes>> GetTile8CollisionTypes(
      int map_id) const;

  // Overlay authenticated source-sheet collision attributes onto a composed
  // PriorSheets preview table. Absent optional attrs preserve baseline bytes.
  // Active animated_sheet owns indices 448..479 (first 32 attrs); static slot 7
  // never supplies those animated quarters.
  static absl::Status ApplySourceSheetCollisionOverrides(
      const zscream::ResolvedSheetIds& sheets, uint8_t animated_sheet,
      const core::GfxSheetSource& source,
      std::array<uint8_t, kNumTileTypes>* types);

  /// @brief Load sprite data for all game states
  absl::Status LoadSprites();
  absl::StatusOr<OverworldSpriteEdits> PrepareSpriteEdits() const;
  absl::StatusOr<std::vector<rom::NativeOverworldSpriteEdit>>
  PrepareNativeSpriteSave() const;
  absl::StatusOr<rom::NativeOverworldAuthoringMetadata>
  ProposeNativeAuthoringMetadataForSave(bool save_sprites = true,
                                        bool save_entrances = true,
                                        bool save_returns = true) const;
  const std::optional<rom::NativeOverworldAuthoringMetadata>&
  native_authoring_metadata() const {
    return native_authoring_metadata_draft_;
  }
  absl::Status BindNativeEndpointPlacement(uint32_t id, uint16_t row);
  // History restores a single existing endpoint identity, never the allocator
  // or other domains. Bound records must match their current model row.
  absl::Status RestoreNativeEndpointPlacement(
      const rom::NativeAuthoringPlacement& placement);
  absl::Status ReserveNativeAuthoringSpritePlacement(int phase, int map_id,
                                                     Sprite* sprite);
  // Empty for layouts without a placement table.
  std::optional<NativePlacementCapacity> native_placement_capacity() const;
  // Sprite list bytes for maps $00-$9F, counting unsaved edits. Unlike the
  // placement table, running out is only refused at Save.
  std::optional<rom::NativeSpriteDataRoom> native_main_sprite_data() const;
  absl::StatusOr<OverworldSpriteSavePlan> PrepareSpriteSave() const;
  absl::Status SaveSprites();

  /// @brief Load sprites from a specific map range
  absl::Status LoadSpritesFromMap(int sprite_start, int sprite_count,
                                  int sprite_index);

  // ===========================================================================
  // Lazy Loading / Caching
  // ===========================================================================

  /**
   * @brief Build a map on-demand if it hasn't been built yet
   *
   * Used for lazy loading optimization. Maps are built when first accessed
   * rather than all at once during Load().
   */
  absl::Status EnsureMapBuilt(int map_index);

  /**
   * @brief Copy the area parent's render settings (main palette, animated
   * GFX, tile GFX groups, subscreen overlay) onto a child screen.
   *
   * The game reads these tables with the area id ($8A), which is the parent
   * of a large/wide/tall area, so child screens must render with the
   * parent's values. Call before rebuilding a map's graphics or palette.
   */
  void SyncAreaProperties(int map_index);
  void SetGraphicsPreview(OverworldGraphicsPreview preview);
  const OverworldGraphicsPreview& graphics_preview() const {
    return graphics_preview_;
  }
  absl::Status SetGraphicsDisplayOverrides(
      OverworldGraphicsDisplayOverrides overrides);

  const std::optional<OosvOverlayHeader>& oosv_header() const {
    return oosv_header_;
  }
  const OosvOverlayHeader* oosv_header_ptr() const {
    return oosv_header_.has_value() ? &(*oosv_header_) : nullptr;
  }

  /// Subscreen overlay layer for one screen, in that screen's palette.
  struct SubscreenOverlayLayer {
    uint16_t overlay_id = 0x00FF;
    int overlay_screen = -1;      // -1: the area has no subscreen overlay
    bool background = false;      // drawn over backdrop pixels only
    std::vector<uint8_t> pixels;  // 512x512, 0 = transparent
    int graphics_source = -1;     // -1 uses the host's palette
    bool additive = false;
    // Unlit pixels remain transparent. The same calculation feeds the canvas,
    // the BG draft and native render exports.
    std::vector<uint8_t> AdditivePixels(const OverworldMap& host,
                                        const OverworldMap& source) const;
  };

  // Resolve host assignments independently of any saved or provisional grid.
  SubscreenOverlayLayer SubscreenBinding(int map_index) const;

  /**
   * @brief Build the subscreen overlay layer for a screen (builds the screen
   * if needed). The overlay comes from the area parent's overlay id.
   */
  absl::StatusOr<SubscreenOverlayLayer> BuildSubscreenOverlayLayer(
      int map_index);

  // ---------------------------------------------------------------------------
  // Shared tileset cache
  //
  // Maps with matching 17 sheet ids (16 static + animated) and explicit-zero
  // BG presence share the same 64KB tileset. With matching tile16 definitions
  // they also share the 1MB tile16 blockset, so a map build only redoes its
  // palette and its own 512x512 bitmap.
  // ---------------------------------------------------------------------------

  /// @brief Drop every cached tileset/blockset. Call after graphics buffer or
  /// tile16 edits that are not tied to one sheet.
  void ClearGraphicsConfigCache() { tileset_cache_.clear(); }

  /// @brief Drop cached tilesets that load @p sheet (graphics sheet edits).
  /// Built maps keep their pixels; mark them dirty/rebuild separately.
  void InvalidateTilesetCacheForSheet(int sheet);

  /// @brief Number of cached tileset entries (for tests and diagnostics).
  size_t tileset_cache_size() const { return tileset_cache_.size(); }

  /// @brief Invalidate cached tileset for a specific map
  /// @param map_index The map whose cache entry should be invalidated
  void InvalidateMapCache(int map_index);

  /// @brief Invalidate cached tilesets for a map and all its siblings
  /// @param map_index Any map in a multi-area group
  void InvalidateSiblingMapCaches(int map_index);

  // ===========================================================================
  // Save Methods - Tile Data (Order Matters!)
  // ===========================================================================
  // These methods must be called in order because later saves depend on
  // tile definitions being written first.
  //
  // Required order:
  //   1. CreateTile32Tilemap() - Build tile32 from tile16 data
  //   2. SaveMap32Tiles() - Write tile32 definitions
  //   3. SaveMap16Tiles() - Write tile16 definitions
  //   4. SaveOverworldMaps() - Write compressed map data

  /// @brief Master save method (calls sub-methods in correct order)
  absl::Status Save(Rom* rom);
  absl::Status SaveNativeTerrain();
  bool HasPendingNativeSpriteChanges() const;
  bool HasPendingNativeEndpointChanges() const;
  bool HasPendingNativeItemChanges() const;

  /// @brief Save compressed map tile data to ROM
  absl::Status SaveOverworldMaps();
  absl::Status ValidatePrivateNativeTerrainSave() const;

  // Map-grid identity for skipping recompression. SaveOverworldMaps stages the
  // grids it serialized; the editor save transaction publishes that stage only
  // after the ROM transaction and disk write both commit.
  void StageSavedMapTiles();
  void CommitSavedMapTiles();
  void RollbackSavedMapTiles();
  // The descriptor this model reads native tables through. A native save can
  // grow table 100; the new directory count is published on commit.
  const rom::LyraLayoutInspection& descriptor_layout() const {
    return descriptor_layout_;
  }

  /// @brief Save large map parent/sibling relationships
  absl::Status SaveLargeMaps();

  /// @brief Save expanded large map data (v1+ ROMs)
  absl::Status SaveLargeMapsExpanded();

  // ===========================================================================
  // Save Methods - Entities (Independent, any order)
  // ===========================================================================

  /// @brief Save entrance warp points to ROM
  absl::Status SaveEntrances();

  /// @brief Save exit return points to ROM
  absl::Status SaveExits();

  /// @brief Save hidden overworld items to ROM
  absl::Status SaveItems();

  /// @brief Save interactive overlay data to ROM
  absl::Status SaveMapOverlays();

  /// @brief Save tile type collision data to ROM
  absl::Status SaveOverworldTilesType();

  // ===========================================================================
  // Save Methods - Custom Features (v2+/v3+)
  // ===========================================================================

  /// @brief Save custom ASM feature enable flags
  absl::Status SaveCustomOverworldASM(bool enable_bg_color,
                                      bool enable_main_palette,
                                      bool enable_mosaic,
                                      bool enable_gfx_groups,
                                      bool enable_subscreen_overlay,
                                      bool enable_animated);

  /// @brief Save per-area background colors (v2+)
  absl::Status SaveAreaSpecificBGColors();

  /// @brief Save all v2/v3 property tables using the ROM's current feature flags
  absl::Status SaveCustomOverworldData();

  // ===========================================================================
  // Save Methods - Tile Definitions
  // ===========================================================================

  /// @brief Build tile32 tilemap from current tile16 data
  /// @note Must be called before SaveMap32Tiles()
  absl::Status CreateTile32Tilemap();

  /// @brief Save expanded tile16 definitions (v1+ ROMs)
  absl::Status SaveMap16Expanded();

  /// @brief Save tile16 definitions to ROM
  absl::Status SaveMap16Tiles();

  /// @brief Save expanded tile32 definitions (v1+ ROMs)
  absl::Status SaveMap32Expanded();

  /// @brief Save tile32 definitions to ROM
  absl::Status SaveMap32Tiles();

  // ===========================================================================
  // Save Methods - Properties
  // ===========================================================================

  /// @brief Save per-area graphics, palettes, and messages
  absl::Status SaveMapProperties();

  /// @brief Save per-area music IDs
  absl::Status SaveMusic();

  /// @brief Save area size enum data (v3+ only)
  absl::Status SaveAreaSizes();

  /// @brief Assign map sizes based on area size enum (v3+)
  void AssignMapSizes(std::vector<OverworldMap>& maps);

  /**
   * @brief Configure a multi-area map structure (Large/Wide/Tall)
   * @param parent_index The parent map index
   * @param size The area size to configure
   * @return Status of the configuration
   *
   * Properly sets up sibling relationships and updates ROM data for v3+.
   */
  absl::Status ConfigureMultiAreaMap(int parent_index, AreaSizeEnum size);
  absl::StatusOr<OverworldAreaSnapshot> CaptureNativeAreaSnapshot() const;
  absl::Status RestoreNativeAreaSnapshot(const OverworldAreaSnapshot& snapshot);
  // Regroups one complete large area into a north and a south wide area in
  // one model transaction. Entrances, holes, automatic return exits, items and
  // sprites follow their physical screen; nothing changes on refusal. Sprites
  // that would draw with a different sprite set on the south owner are refused
  // unless accept_south_sprite_sets is set.
  absl::StatusOr<OverworldAreaSplit> SplitNativeLargeAreaIntoWides(
      int parent, bool accept_south_sprite_sets = false);
  // Restores the exact state before `split`. Refuses, without changing the
  // model, when the area or its endpoints were edited after the split.
  absl::Status UndoNativeAreaSplit(const OverworldAreaSplit& split);
  absl::Status SyncTailMapGraphicsFromRom(std::span<const uint8_t> group_maps);

  auto rom() const { return rom_; }
  auto mutable_rom() { return rom_; }

  /**
   * @brief Get the projected write ranges (PC offsets) for overworld map saves.
   *
   * Returns a list of memory ranges (start, end) in PC offset space that are
   * expected to be written by saving overworld map data (Map32/Map16 plus
   * compressed map pointer tables and data). This is intended for detecting
   * conflicts with ASM-managed regions (HackManifest).
   */
  std::vector<std::pair<uint32_t, uint32_t>> GetProjectedWriteRanges() const;

  /**
   * @brief Check if the ROM has expanded pointer tables for tail maps
   *
   * Returns true if the TailMapExpansion.asm patch has been applied,
   * enabling support for maps 0xA0-0xBF. Detection is based on the
   * marker byte at 0x1423FF being 0xEA.
   */
  bool HasExpandedPointerTables() const {
    return resolved_layout_.has_validated_ea_tail();
  }

  void Destroy() {
    for (auto& map : overworld_maps_) {
      map.Destroy();
    }
    overworld_maps_.clear();
    all_entrances_.clear();
    all_exits_.clear();
    all_items_.clear();
    for (auto& sprites : all_sprites_) {
      sprites.clear();
    }
    sprite_maps_loaded_ = {};
    built_map_lru_.clear();
    tileset_cache_.clear();
    descriptor_layout_ = {};
    loaded_map_tiles_valid_ = false;
    tiles16_.clear();
    loaded_tiles16_.clear();
    world1_tiles16_.clear();
    loaded_world1_tiles16_.clear();
    world2_tiles16_.clear();
    loaded_world2_tiles16_.clear();
    oost_header_.reset();
    oosv_header_.reset();
    oosv_inspected_ = false;
    page_tile16_.clear();
    loaded_page_tile16_.clear();
    native_nonterrain_baseline_ = {};
    native_area_profiles_.clear();
    native_effective_area_profiles_.clear();
    native_geometry_baseline_.clear();
    expanded_geometry_baseline_.reset();
    native_authoring_metadata_draft_.reset();
    native_authoring_metadata_baseline_.reset();
    staged_native_authoring_metadata_.reset();
    RollbackSavedMapTiles();
    loaded_tile32_definitions_.clear();
    loaded_tile32_pages_.clear();
    loaded_tile32_high_water_ = 0;
    tiles32_.clear();
    tiles32_unique_.clear();
    is_loaded_ = false;
  }

  int GetTileFromPosition(ImVec2 position) const {
    if (current_world_ == 0) {
      return map_tiles_.light_world[position.x][position.y];
    } else if (current_world_ == 1) {
      return map_tiles_.dark_world[position.x][position.y];
    } else {
      return map_tiles_.special_world[position.x][position.y];
    }
  }

  OverworldBlockset& GetMapTiles(int world_type) {
    switch (world_type) {
      case 0:
        return map_tiles_.light_world;
      case 1:
        return map_tiles_.dark_world;
      case 2:
        return map_tiles_.special_world;
      default:
        return map_tiles_.light_world;
    }
  }

  const std::vector<OverworldMap>& overworld_maps() const {
    return overworld_maps_;
  }
  auto overworld_map(int i) const {
    if (i < 0 || i >= static_cast<int>(overworld_maps_.size())) {
      return static_cast<const OverworldMap*>(nullptr);
    }
    return &overworld_maps_[i];
  }
  auto mutable_overworld_map(int i) {
    if (i < 0 || i >= static_cast<int>(overworld_maps_.size())) {
      return static_cast<OverworldMap*>(nullptr);
    }
    return &overworld_maps_[i];
  }
  void SyncNativeChildAreaProfile(int child_map_id,
                                  std::optional<uint8_t> area_palette,
                                  std::optional<uint8_t> area_graphics);
  auto exits() const { return &all_exits_; }
  auto mutable_exits() { return &all_exits_; }
  const std::vector<gfx::Tile16>& tiles16() const { return tiles16_; }
  auto tiles32_unique() const { return tiles32_unique_; }
  std::span<const gfx::Tile32> loaded_tile32_definitions() const {
    return loaded_tile32_definitions_;
  }
  std::span<const std::array<uint16_t, 256>> loaded_tile32_pages() const {
    return loaded_tile32_pages_;
  }
  auto mutable_tiles16() { return &tiles16_; }

  // OOST v1 per-world Tile16 bank metadata & accessors.
  // When OOST v1 is active for World 1 (Eon Abyss $40..$7F), World 1 uses its
  // dedicated 32 KiB Tile16 bank (default $55:8000 / PC 0x2A8000) while Worlds
  // 0 & 2 continue using the shared table ($3D:8000 / PC 0x1E8000). Vanilla/
  // legacy ROMs fall back transparently to `tiles16_`.
  const std::optional<OostTile16BankHeader>& oost_header() const {
    return oost_header_;
  }
  bool HasWorld1Tile16Bank() const {
    return oost_header_.has_value() && oost_header_->world1_active() &&
           !world1_tiles16_.empty();
  }
  bool HasWorld2Tile16Bank() const {
    return oost_header_.has_value() && oost_header_->world2_active() &&
           !world2_tiles16_.empty();
  }
  bool HasDedicatedWorldTile16(int world) const {
    if (!oost_header_.has_value()) {
      return false;
    }
    if (world == 1) {
      return oost_header_->world1_active() && !world1_tiles16_.empty();
    }
    if (world == 2) {
      return oost_header_->world2_active() && !world2_tiles16_.empty();
    }
    return false;
  }
  const std::vector<gfx::Tile16>& tiles16_for_world(int world) const {
    if (world == 1 && HasDedicatedWorldTile16(1)) {
      return world1_tiles16_;
    }
    if (world == 2 && HasDedicatedWorldTile16(2)) {
      return world2_tiles16_;
    }
    return tiles16_;
  }
  std::vector<gfx::Tile16>* mutable_tiles16_for_world(int world) {
    if (world == 1 && HasDedicatedWorldTile16(1)) {
      return &world1_tiles16_;
    }
    if (world == 2 && HasDedicatedWorldTile16(2)) {
      return &world2_tiles16_;
    }
    return &tiles16_;
  }
  const std::vector<gfx::Tile16>& tiles16_for_map_base(int map_id) const {
    return tiles16_for_world(WorldForOverworldMap(map_id));
  }
  std::string Tile16BankLabelForWorld(int world) const {
    return FormatTile16BankLabel(oost_header_, world, expanded_tile16_);
  }

  // Global/world definitions stay authoritative on every page without an
  // override.
  std::vector<gfx::Tile16> Tiles16ForMap(int map_id) const;
  bool HasPageTile16Override(int map_id, uint16_t tile_id) const;
  std::optional<gfx::Tile16> FindPageTile16Definition(int map_id,
                                                      uint16_t tile_id) const;
  absl::Status ValidatePageTile16DefinitionEdit(int map_id,
                                                uint16_t tile_id) const;
  absl::Status SetPageTile16Definition(int map_id, uint16_t tile_id,
                                       const gfx::Tile16& tile);
  const std::vector<rom::NativePageTile16Definition>& page_tile16() const {
    return page_tile16_;
  }
  // Replace only selected pages, including deletion by an empty page batch.
  // Validate the complete batch before changing the model. Normal Save owns
  // publication; callers can use the same method for Undo/Redo snapshots.
  absl::Status ImportPageTile16(
      std::span<const uint16_t> maps,
      std::span<const rom::NativePageTile16Definition> definitions);
  auto sprites(int state) const {
    if (state < 0 || state >= 3)
      return std::vector<Sprite>{};
    return all_sprites_[state];
  }
  auto mutable_sprites(int state) {
    if (state < 0 || state >= 3)
      return static_cast<std::vector<Sprite>*>(nullptr);
    return &all_sprites_[state];
  }
  const std::vector<uint8_t>& current_graphics() const {
    static const std::vector<uint8_t> kEmpty;
    if (!is_current_map_valid())
      return kEmpty;
    return overworld_maps_[current_map_].current_graphics();
  }
  const std::vector<OverworldEntrance>& entrances() const {
    return all_entrances_;
  }
  auto& entrances() { return all_entrances_; }
  auto mutable_entrances() { return &all_entrances_; }
  const std::vector<OverworldEntrance>& holes() const { return all_holes_; }
  auto& holes() { return all_holes_; }
  auto mutable_holes() { return &all_holes_; }
  auto deleted_entrances() const { return deleted_entrances_; }
  auto mutable_deleted_entrances() { return &deleted_entrances_; }
  const gfx::SnesPalette& current_area_palette() const {
    static const gfx::SnesPalette kEmpty;
    if (!is_current_map_valid())
      return kEmpty;
    return overworld_maps_[current_map_].current_palette();
  }
  const std::vector<uint8_t>& current_map_bitmap_data() const {
    static const std::vector<uint8_t> kEmpty;
    if (!is_current_map_valid())
      return kEmpty;
    return overworld_maps_[current_map_].bitmap_data();
  }
  const std::vector<uint8_t>& tile16_blockset_data() const {
    static const std::vector<uint8_t> kEmpty;
    if (!is_current_map_valid())
      return kEmpty;
    return overworld_maps_[current_map_].current_tile16_blockset();
  }

  bool is_current_map_valid() const {
    return current_map_ >= 0 &&
           current_map_ < static_cast<int>(overworld_maps_.size());
  }
  auto is_loaded() const { return is_loaded_; }
  auto expanded_tile16() const { return expanded_tile16_; }
  auto expanded_tile32() const { return expanded_tile32_; }
  auto expanded_entrances() const { return expanded_entrances_; }
  bool holes_merged_with_entrances() const {
    return holes_merged_with_entrances_;
  }
  bool has_tail_map_expansion() const { return has_tail_map_expansion_; }
  // OK unless a saved sprite witness disagrees with the loaded sprite stream
  // (for example an ASM build patched sprite IDs). Sprite saves then refuse.
  const absl::Status& native_sprite_witness_status() const {
    return native_sprite_witness_status_;
  }
  void set_has_tail_map_expansion(bool v) { has_tail_map_expansion_ = v; }
  const OverworldLayout& resolved_layout() const { return resolved_layout_; }
  const OverworldLayoutOptions& layout_inspect_options() const {
    return layout_inspect_options_;
  }
  void set_layout_inspect_options(OverworldLayoutOptions options) {
    layout_inspect_options_ = std::move(options);
    layout_options_bound_ = true;
  }
  void ReResolveLayoutFromRom();
  absl::Status PreflightLayoutOperation(OverworldLayoutDomain domain,
                                        OverworldLayoutOperation operation,
                                        int map_id = -1, int phase = 0);
  int current_map_id() const { return current_map_; }
  int current_world() const { return current_world_; }
  void set_current_map(int i) { current_map_ = i; }
  void set_current_world(int world) { current_world_ = world; }
  // Select the state for future builds; editor refresh owns bitmap invalidation.
  void set_game_state(int state);
  uint16_t GetTile(int x, int y) const {
    if (current_world_ == 0) {
      return map_tiles_.light_world[x][y];
    } else if (current_world_ == 1) {
      return map_tiles_.dark_world[x][y];
    } else {
      return map_tiles_.special_world[x][y];
    }
  }
  void SetTile(int x, int y, uint16_t tile_id) {
    if (current_world_ == 0) {
      map_tiles_.light_world[x][y] = tile_id;
    } else if (current_world_ == 1) {
      map_tiles_.dark_world[x][y] = tile_id;
    } else {
      map_tiles_.special_world[x][y] = tile_id;
    }
  }
  auto map_tiles() const { return map_tiles_; }
  auto mutable_map_tiles() { return &map_tiles_; }
  const std::vector<OverworldItem>& all_items() const { return all_items_; }
  auto mutable_all_items() { return &all_items_; }
  auto all_tiles_types() const { return all_tiles_types_; }
  auto mutable_all_tiles_types() { return &all_tiles_types_; }
  auto all_sprites() const { return all_sprites_; }

  // Diggable tiles management
  const DiggableTiles& diggable_tiles() const { return diggable_tiles_; }
  DiggableTiles* mutable_diggable_tiles() { return &diggable_tiles_; }
  absl::Status LoadDiggableTiles();
  absl::Status SaveDiggableTiles();
  absl::Status AutoDetectDiggableTiles();

 private:
  enum Dimension {
    map32TilesTL = 0,
    map32TilesTR = 1,
    map32TilesBL = 2,
    map32TilesBR = 3
  };

  absl::Status InitializeEntityMaps();
  absl::Status LoadEntrancesHolesAndItems();
  void FetchLargeMaps();
  absl::StatusOr<uint16_t> GetTile16ForTile32(int index, int quadrant,
                                              int dimension,
                                              const uint32_t* map32address);
  absl::Status AssembleMap32Tiles();
  absl::Status AssembleMap16Tiles();
  void AssignWorldTiles(int x, int y, int sx, int sy, int tpos,
                        OverworldBlockset& world);
  void FillBlankMapTiles(int map_index);
  OverworldBlockset& SelectWorldBlockset(int world_type);
  void OrganizeMapTiles(std::vector<uint8_t>& bytes,
                        std::vector<uint8_t>& bytes2, int i, int sx, int sy,
                        int& ttpos);
  absl::Status DecompressAllMapTilesParallel();
  absl::Status BuildLyraTerrainPreview(Rom* rom,
                                       rom::LyraLayoutInspection layout);

  Rom* rom_;
  GameData* game_data_ = nullptr;

  bool is_loaded_ = false;
  bool expanded_tile16_ = false;
  bool expanded_tile32_ = false;
  bool expanded_entrances_ = false;
  bool holes_merged_with_entrances_ = false;
  bool has_tail_map_expansion_ = false;
  OverworldLayoutOptions layout_inspect_options_;
  bool layout_options_bound_ = false;
  OverworldLayout resolved_layout_;

  int game_state_ = 0;
  int current_map_ = 0;
  int current_world_ = 0;

  // Cached ROM version to avoid repeated detection during loading
  OverworldVersion cached_version_ = OverworldVersion::kVanilla;

  OverworldMapTiles map_tiles_;
  rom::LyraLayoutInspection descriptor_layout_;
  std::array<uint16_t, 256> lyra_a0_tiles_{};
  // Grids last published by a committed save, or captured at load. Recompressing
  // maps rewrites pointer tables that overlap Oracle overworld ASM hooks, and
  // resaving tile32 reorders expanded definitions. An unchanged grid leaves
  // both on disk. The staged copy is not this identity: a failed save rolls
  // the ROM back and must not treat the unsaved edit as already written.
  std::vector<gfx::Tile16> loaded_tiles16_;
  using NativeModelState = std::array<std::vector<int64_t>, 7>;
  std::vector<rom::NativeOverworldPropertyEdit> CaptureNativePropertyRecords()
      const;
  absl::StatusOr<std::vector<rom::NativeOverworldPropertyEdit>>
  PrepareNativePropertySave() const;
  NativeModelState CaptureNativeNonTerrainState() const;
  std::string DescribeNativeNonTerrainRefusal(
      size_t group, const std::vector<int64_t>& current,
      const std::vector<int64_t>& baseline) const;
  using NativeEndpointState = std::array<std::vector<int64_t>, 2>;
  NativeEndpointState CaptureNativeEndpointState() const;
  absl::StatusOr<rom::NativeOverworldEndpointEdits> PrepareNativeEndpointSave(
      bool save_entrances, bool save_returns) const;
  std::vector<int64_t> CaptureNativeItemState() const;
  absl::StatusOr<rom::NativeOverworldItemEdits> PrepareNativeItemSave() const;
  std::vector<int64_t> CaptureNativeSpriteState() const;
  absl::Status LoadSpriteLists();
  absl::Status BindNativeSpritePlacements();
  absl::Status MarkNativeSpriteWitnessStale(std::string reason);
  // Not OK when a bound sprite witness disagrees with the loaded stream.
  absl::Status native_sprite_witness_status_;
  absl::Status BindNativeEndpointPlacements();
  absl::Status ProposeNativeEndpointPlacements(
      rom::NativeOverworldAuthoringMetadata* metadata, bool save_entrances,
      bool save_returns) const;
  bool HasPendingNativeAuthoringMetadataChanges(size_t kind) const;
  absl::Status LoadNativeAreaProfiles();
  std::vector<OverworldAreaProfile> CaptureNativeAreaProfiles() const;
  void ApplyNativeAreaProfiles();
  absl::Status ConfigureNativeMultiAreaMap(int parent, AreaSizeEnum size);
  // Checks a complete regrouping and fills the item and sprite ownership of
  // `regrouped` without changing the model.
  absl::Status PlanNativeAreaRegroup(
      const std::vector<OverworldAreaGeometry>& before,
      OverworldAreaSnapshot* regrouped) const;
  void CaptureNativeAreaEndpoints(OverworldAreaSnapshot& snapshot) const;
  absl::StatusOr<std::vector<rom::NativeOverworldPropertyEdit>>
  PrepareNativeGeometrySave() const;
  absl::Status ValidateNativeGeometrySaveFlags() const;
  std::vector<rom::NativePageTile16Definition> page_tile16_;
  std::vector<rom::NativePageTile16Definition> loaded_page_tile16_;
  std::optional<std::vector<rom::NativePageTile16Definition>>
      staged_page_tile16_;
  std::vector<OverworldAreaProfile> native_area_profiles_;
  std::vector<OverworldAreaProfile> native_effective_area_profiles_;
  std::vector<OverworldGeometryRow> native_geometry_baseline_;
  std::optional<std::vector<OverworldGeometryRow>> staged_native_geometry_;
  // Conventional v3 keeps authored transition overrides separately from the
  // canonical topology plan. Unchanged contacts retain their loaded words.
  struct ExpandedGeometryState {
    std::vector<OverworldGeometryRow> canonical;
    std::vector<OverworldGeometryRow> stored;
    std::array<int, 8> word_tables{};
    int parent_table = 0;
  };
  absl::Status CaptureExpandedGeometryBaseline();
  std::optional<ExpandedGeometryState> expanded_geometry_baseline_;
  std::optional<ExpandedGeometryState> staged_expanded_geometry_;
  NativeModelState native_nonterrain_baseline_;
  std::optional<std::vector<int64_t>> staged_native_properties_;
  std::optional<std::vector<int64_t>> staged_native_items_;
  std::optional<std::vector<int64_t>> staged_native_sprites_;
  std::optional<rom::LyraLayoutInspection> staged_descriptor_layout_;
  void StageCommittedDescriptorLayout();
  std::array<std::optional<std::vector<int64_t>>, 2> staged_native_endpoints_;
  std::optional<rom::NativeOverworldAuthoringMetadata>
      native_authoring_metadata_draft_;
  std::optional<rom::NativeOverworldAuthoringMetadata>
      native_authoring_metadata_baseline_;
  std::optional<rom::NativeOverworldAuthoringMetadata>
      staged_native_authoring_metadata_;
  std::array<bool, 3> staged_native_authoring_domains_{};
  std::vector<gfx::Tile32> staged_tiles32_unique_;
  std::vector<uint16_t> staged_tiles32_list_;
  std::vector<gfx::Tile32> loaded_tile32_definitions_;
  std::vector<std::array<uint16_t, 256>> loaded_tile32_pages_;
  size_t loaded_tile32_high_water_ = 0;
  std::vector<gfx::Tile32> staged_tile32_definitions_;
  std::vector<std::array<uint16_t, 256>> staged_tile32_pages_;
  std::vector<uint8_t> private_loaded_overlays_;
  OverworldMapTiles loaded_map_tiles_;
  bool loaded_map_tiles_valid_ = false;
  OverworldMapTiles staged_map_tiles_;
  bool staged_map_tiles_valid_ = false;
  bool MapTilesUnchanged() const;

  // Thread safety for parallel operations
  mutable std::mutex map_tiles_mutex_;

  // LRU cache for built maps to prevent memory exhaustion.
  // Keep this aligned with the essential preload set so the default startup
  // world stays warm without permanently retaining dozens of maps.
  static constexpr int kMaxBuiltMaps = 8;
  std::deque<int> built_map_lru_;

  // Shared tileset cache (see ClearGraphicsConfigCache()).
  // GraphicsSheetStore revision of each sheet in an OverworldTilesetKey.
  using TilesetRevisions =
      std::array<uint64_t, std::tuple_size_v<OverworldTilesetKey>>;
  // (sheets, explicit_zero_bg_mask, window_world_tag or 0xFF when global,
  //  tile16_bank_tag: 0=shared, 1=OOST World 1, 2=OOST World 2)
  using TilesetCacheKey =
      std::tuple<OverworldTilesetKey, uint8_t, uint8_t, uint8_t>;
  TilesetCacheKey MakeTilesetCacheKey(int map_index,
                                      const OverworldMap& map) const;
  TilesetRevisions SheetRevisionsForKey(const TilesetCacheKey& key) const;

  struct TilesetCacheEntry {
    TilesetRevisions sheet_revisions{};    // store revisions when built
    std::vector<uint8_t> current_gfx;      // 64KB tileset
    std::vector<uint8_t> tile16_blockset;  // 1MB tile16 pixels (may be empty)
    uint64_t tiles16_fingerprint = 0;      // tile16 defs the blockset used
    uint64_t last_use = 0;
  };
  std::map<TilesetCacheKey, TilesetCacheEntry> tileset_cache_;
  uint64_t tileset_cache_clock_ = 0;
#ifdef __EMSCRIPTEN__
  static constexpr size_t kMaxCachedTilesets = 8;  // ~8.5MB
#else
  static constexpr size_t kMaxCachedTilesets = 24;  // ~26MB
#endif

  uint64_t Tiles16Fingerprint(int world_type = 0) const;
  absl::Status BuildMapWithTilesetCache(int map_index, int world_type);
  bool AnyTile16BankChanged() const;

  std::vector<OverworldMap> overworld_maps_;
  OverworldGraphicsPreview graphics_preview_;
  absl::Status ValidateDisplayPages(
      const OverworldGraphicsDisplayOverrides& overrides) const;
  OverworldGraphicsDisplayOverrides graphics_display_overrides_;
  std::vector<OverworldEntrance> all_entrances_;
  std::vector<OverworldEntrance> all_holes_;
  std::vector<OverworldExit> all_exits_;
  std::vector<OverworldItem> all_items_;

  std::optional<OostTile16BankHeader> oost_header_;
  std::optional<OosvOverlayHeader> oosv_header_;
  bool oosv_inspected_ = false;
  std::vector<gfx::Tile16> tiles16_;
  std::vector<gfx::Tile16> world1_tiles16_;
  std::vector<gfx::Tile16> loaded_world1_tiles16_;
  std::vector<gfx::Tile16> world2_tiles16_;
  std::vector<gfx::Tile16> loaded_world2_tiles16_;
  std::vector<gfx::Tile32> tiles32_;
  std::vector<gfx::Tile32> tiles32_unique_;

  std::vector<uint16_t> tiles32_list_;
  std::vector<uint64_t> deleted_entrances_;

  std::array<uint8_t, kNumTileTypes> all_tiles_types_ = {0};
  std::array<std::vector<Sprite>, 3> all_sprites_;
  std::array<std::array<bool, kExpandedMapCount>, 3> sprite_maps_loaded_{};
  DiggableTiles diggable_tiles_;
};

}  // namespace yaze::zelda3

#endif
