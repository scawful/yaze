#include "overworld.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <future>
#include <iostream>
#include <limits>
#include <ostream>
#include <set>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "app/gfx/debug/performance/performance_profiler.h"
#include "app/gfx/types/snes_tile.h"
#include "app/gfx/util/compression.h"
#include "core/features.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/native_overworld_authoring_metadata.h"
#include "rom/rom.h"
#include "rom/snes.h"
#include "rom/transaction.h"
#include "util/hex.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/common.h"
#include "zelda3/overworld/oosv_pins.h"
#include "zelda3/overworld/overworld_entrance.h"
#include "zelda3/overworld/overworld_exit.h"
#include "zelda3/overworld/overworld_geometry.h"
#include "zelda3/overworld/overworld_item.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_terrain_io.h"
#include "zelda3/overworld/overworld_version_helper.h"
#include "zelda3/overworld/physical_page_display.h"
#include "zelda3/overworld/zscream_custom_layout.h"
#include "zelda3/resource_labels.h"

namespace yaze::zelda3 {

namespace {

std::array<int, 8> ExpandedGeometryTables(
    const OverworldLayoutOptions& options) {
  return {options.Address(core::RomAddressKey::kOverworldScreenChange1Expanded,
                          kOverworldScreenTileMapChangeByScreen1Expanded),
          options.Address(core::RomAddressKey::kOverworldScreenChange2Expanded,
                          kOverworldScreenTileMapChangeByScreen2Expanded),
          options.Address(core::RomAddressKey::kOverworldScreenChange3Expanded,
                          kOverworldScreenTileMapChangeByScreen3Expanded),
          options.Address(core::RomAddressKey::kOverworldScreenChange4Expanded,
                          kOverworldScreenTileMapChangeByScreen4Expanded),
          options.Address(core::RomAddressKey::kOverworldTransitionPosYExpanded,
                          kOverworldTransitionPositionYExpanded),
          options.Address(core::RomAddressKey::kOverworldTransitionPosXExpanded,
                          kOverworldTransitionPositionXExpanded),
          transition_target_northExpanded,
          transition_target_westExpanded};
}

std::vector<uint8_t> PrivateOverlaySnapshot(
    const std::vector<OverworldMap>& maps) {
  std::vector<uint8_t> bytes;
  const auto append = [&bytes](uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<uint8_t>(value >> shift));
  };
  append(static_cast<uint32_t>(maps.size()));
  for (const auto& map : maps) {
    append(map.overlay_id());
    append(map.has_overlay() ? 1 : 0);
    append(map.subscreen_overlay());
    append(map.render_subscreen_overlay());
    append(static_cast<uint32_t>(map.overlay_data().size()));
    bytes.insert(bytes.end(), map.overlay_data().begin(),
                 map.overlay_data().end());
    const auto& event_ov = map.event_overlay();
    append(event_ov.dirty ? 1 : 0);
    append(event_ov.has_unparsed_code ? 1 : 0);
    append(static_cast<uint32_t>(event_ov.tiles.size()));
    for (const auto& tile : event_ov.tiles) {
      append((static_cast<uint32_t>(tile.x) << 24) |
             (static_cast<uint32_t>(tile.y) << 16) | tile.tile_id);
    }
  }
  return bytes;
}

struct Map32StorageLayout {
  std::array<int, 4> destinations{};
  int storage_bytes_per_quadrant = 0;
  int definition_capacity = 0;
  bool expanded = false;
};

absl::StatusOr<Map32StorageLayout> ResolveMap32StorageLayout(
    const Rom& rom, const zelda3_version_pointers& version_constants,
    const OverworldLayoutOptions& options) {
  const auto resolved = InspectOverworldLayout(rom, options);
  const auto profile = ToOverworldRomProfile(resolved);

  Map32StorageLayout layout;
  layout.expanded = profile.has_expanded_tile32;
  layout.destinations = {
      static_cast<int>(version_constants.kMap32TileTL),
      layout.expanded ? resolved.tile32_pcs[1].value
                      : static_cast<int>(version_constants.kMap32TileTR),
      layout.expanded ? resolved.tile32_pcs[2].value
                      : static_cast<int>(version_constants.kMap32TileBL),
      layout.expanded ? resolved.tile32_pcs[3].value
                      : static_cast<int>(version_constants.kMap32TileBR),
  };

  int usable_bytes = Map32StorageBytesForProfile(profile);
  for (int destination : layout.destinations) {
    if (destination < 0 || static_cast<size_t>(destination) >= rom.size()) {
      return absl::OutOfRangeError(absl::StrFormat(
          "Tile32 destination 0x%06X is outside the ROM", destination));
    }
    const size_t available = rom.size() - static_cast<size_t>(destination);
    usable_bytes = std::min(usable_bytes,
                            static_cast<int>(std::min<size_t>(
                                available, std::numeric_limits<int>::max())));
  }

  // ROM EOF is not the only boundary: quadrant tables must not grow into the
  // next configured destination. This matters for layouts such as the JP ROM,
  // whose vanilla TL/TR and BL/BR spans are 0x33C0 rather than 0x33F0 bytes.
  auto ordered_destinations = layout.destinations;
  std::sort(ordered_destinations.begin(), ordered_destinations.end());
  for (size_t i = 1; i < ordered_destinations.size(); ++i) {
    const int span = ordered_destinations[i] - ordered_destinations[i - 1];
    if (span <= 0) {
      return absl::FailedPreconditionError(
          "Tile32 destinations overlap or share the same address");
    }
    usable_bytes = std::min(usable_bytes, span);
  }

  // A partial packed group cannot store any additional definitions.
  usable_bytes -= usable_bytes % kMap32BytesPerPackedGroup;
  if (usable_bytes <= 0) {
    return absl::ResourceExhaustedError(
        "Tile32 destinations have no usable packed storage");
  }

  layout.storage_bytes_per_quadrant = usable_bytes;
  layout.definition_capacity =
      Map32DefinitionCapacityForStorageBytes(usable_bytes);
  return layout;
}

absl::Status ValidateMap32DefinitionCount(size_t definition_count,
                                          const Map32StorageLayout& layout) {
  if (definition_count % kMap32DefinitionsPerPackedGroup != 0) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Tile32 definition count %zu is not aligned to a packed group of %d",
        definition_count, kMap32DefinitionsPerPackedGroup));
  }
  if (definition_count > static_cast<size_t>(layout.definition_capacity)) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Number of unique Tiles32: %zu Out of: %d\n"
        "Unique Tile32 count exceeds the %s destination capacity; the ROM has "
        "not been written",
        definition_count, layout.definition_capacity,
        layout.expanded ? "expanded" : "vanilla"));
  }

  const size_t required_bytes =
      (definition_count / kMap32DefinitionsPerPackedGroup) *
      kMap32BytesPerPackedGroup;
  if (required_bytes > static_cast<size_t>(layout.storage_bytes_per_quadrant)) {
    return absl::ResourceExhaustedError(absl::StrFormat(
        "Tile32 definitions require %zu bytes per quadrant; destination "
        "capacity is %d bytes",
        required_bytes, layout.storage_bytes_per_quadrant));
  }
  return absl::OkStatus();
}

}  // namespace

void Overworld::set_game_state(int state) {
  game_state_ = std::clamp(state, 0, 2);
}

int Overworld::inspected_sprite_maps() const {
  int count = 0;
  for (int map = 0; map < materialized_map_count(); ++map) {
    if (sprite_maps_loaded_[0][map] || sprite_maps_loaded_[1][map] ||
        sprite_maps_loaded_[2][map])
      ++count;
  }
  return count;
}

absl::StatusOr<std::unique_ptr<const Overworld>> Overworld::InspectEntities(
    Rom* rom, bool sprites_only) {
  if (!rom || !rom->is_loaded()) {
    return absl::FailedPreconditionError("Entity inspection requires a ROM");
  }
  auto model = std::make_unique<Overworld>(rom);
  model->layout_inspect_options_ =
      OverworldLayoutOptions::WithProjectRomSettings();
  model->resolved_layout_ =
      InspectOverworldLayout(*rom, model->layout_inspect_options_);
  const auto& layout = model->resolved_layout_;
  for (auto domain :
       {OverworldLayoutDomain::kGeometry, OverworldLayoutDomain::kSprites,
        OverworldLayoutDomain::kEntities}) {
    RETURN_IF_ERROR(layout.CheckOperation(
        domain, OverworldLayoutOperation::kInspect, -1, 0));
  }
  model->descriptor_layout_ = layout.lyra_layout;
  model->cached_version_ = layout.version;
  RETURN_IF_ERROR(model->InitializeEntityMaps());
  RETURN_IF_ERROR(model->LoadSpriteLists());
  if (!sprites_only) {
    RETURN_IF_ERROR(model->LoadEntrancesHolesAndItems());
  }
  return model;
}

absl::Status Overworld::InitializeEntityMaps() {
  const auto& layout = descriptor_layout_;
  const bool native = rom::IsNativeSpecialOverworldLayout(layout);
  // Phase 3: Map Object Creation (fast)
  {
    gfx::ScopedTimer map_creation_timer("CreateOverworldMapObjects");
    const int map_count = resolved_layout_.materialized_model_slots;
    if (map_count != kNumOverworldMaps && map_count != kExpandedMapCount) {
      return absl::FailedPreconditionError(
          "Unsupported overworld model capacity");
    }
    const auto model_layout =
        native ? std::make_shared<const rom::LyraLayoutInspection>(layout)
               : nullptr;
    for (int map_index = 0; map_index < map_count; ++map_index) {
      if (native) {
        ASSIGN_OR_RETURN(
            auto map, OverworldMap::CreateFromLayout(map_index, rom_,
                                                     game_data_, model_layout));
        overworld_maps_.push_back(std::move(map));
      } else {
        overworld_maps_.emplace_back(map_index, rom_, game_data_,
                                     layout_inspect_options_.address_overrides);
      }
    }
  }

  // Phase 4: Map Configuration (uses cached_version_ for performance)
  if (OverworldVersionHelper::SupportsAreaEnum(cached_version_)) {
    AssignMapSizes(overworld_maps_);
  } else {
    FetchLargeMaps();
  }

  return absl::OkStatus();
}

absl::Status Overworld::LoadEntrancesHolesAndItems() {
  ASSIGN_OR_RETURN(
      all_entrances_,
      LoadEntrances(rom_, layout_inspect_options_.address_overrides));
  ASSIGN_OR_RETURN(all_holes_, LoadHoles(rom_));
  const bool native = rom::IsNativeSpecialOverworldLayout(descriptor_layout_);
  ASSIGN_OR_RETURN(
      all_items_,
      LoadItems(rom_, overworld_maps_, native ? &descriptor_layout_ : nullptr));
  return absl::OkStatus();
}

absl::Status Overworld::Load(Rom* rom) {
  gfx::ScopedTimer timer("Overworld::Load");

  if (!rom || rom->size() == 0) {
    return absl::InvalidArgumentError("ROM file not loaded");
  }
  if (const auto* manifest = GetResourceLabels().hack_manifest()) {
    RETURN_IF_ERROR(rom->AttachLyraPrivateReservation(*manifest));
  }
  const auto layout = rom->InspectLyraLayout();
  if (layout.presence == yaze::rom::LyraLayoutPresence::kInvalid) {
    return absl::FailedPreconditionError(
        "Invalid Lyra descriptor; overworld loading refused");
  }
  if (layout.has_stale_crcs()) {
    LOG_WARN("Overworld",
             "Special-overworld directory has %zu stale entry CRC(s)%s; "
             "another tool edited the ROM. Saving reseals them.",
             layout.stale_crc_entry_ids.size(),
             layout.descriptor_crc_stale ? " and a stale descriptor CRC" : "");
  }
  const bool native = layout.presence == rom::LyraLayoutPresence::kValid &&
                      rom::IsNativeSpecialOverworldLayout(layout);
  if (layout.presence == yaze::rom::LyraLayoutPresence::kValid && !native) {
    return absl::FailedPreconditionError(
        "Lyra descriptor canvas loading is not yet supported");
  }
  auto next_options = layout_options_bound_
                          ? layout_inspect_options_
                          : OverworldLayoutOptions::WithProjectRomSettings();
  if (game_data_)
    next_options.rom_version = game_data_->version;
  const auto next_layout = InspectOverworldLayout(*rom, next_options);
  for (const auto domain :
       {OverworldLayoutDomain::kTerrainPointers, OverworldLayoutDomain::kTile16,
        OverworldLayoutDomain::kTile32, OverworldLayoutDomain::kMapProperties,
        OverworldLayoutDomain::kGeometry, OverworldLayoutDomain::kMessages,
        OverworldLayoutDomain::kSprites, OverworldLayoutDomain::kMusic,
        OverworldLayoutDomain::kEntities}) {
    RETURN_IF_ERROR(next_layout.CheckOperation(
        domain, OverworldLayoutOperation::kInspect, -1, 0));
  }
  // Reload replaces ROM-derived state. In particular, CreateTile32Tilemap()
  // may have reordered the in-memory definitions during an unchanged save;
  // appending the ROM definitions would retain that stale index prefix.
  // Destroy preserves the bound GameData, selection and graphics preview.
  Destroy();
  tiles32_list_.clear();
  map_tiles_ = {};
  loaded_map_tiles_ = {};
  RollbackSavedMapTiles();
  expanded_tile16_ = false;
  expanded_tile32_ = false;
  descriptor_layout_ = {};
  if (native)
    descriptor_layout_ = layout;
  rom_ = rom;
  layout_inspect_options_ = std::move(next_options);
  layout_options_bound_ = true;
  ReResolveLayoutFromRom();
  RETURN_IF_ERROR(resolved_layout_.CheckOperation(
      OverworldLayoutDomain::kTerrainPointers,
      OverworldLayoutOperation::kInspect, -1, 0));
  const auto profile = ToOverworldRomProfile(resolved_layout_);
  // Cache ROM version to avoid repeated detection (called 160+ times otherwise)
  cached_version_ = profile.version;
  expanded_entrances_ = profile.has_expanded_entrances;
  holes_merged_with_entrances_ = profile.holes_merged_with_entrances;
  has_tail_map_expansion_ = profile.has_tail_map_expansion;

  // Phase 1: Tile Assembly (can be parallelized)
  {
    gfx::ScopedTimer assembly_timer("AssembleTiles");
    RETURN_IF_ERROR(AssembleMap32Tiles());
    RETURN_IF_ERROR(AssembleMap16Tiles());
    ASSIGN_OR_RETURN(oosv_header_, InspectOosvHeader(*rom_));
    oosv_inspected_ = true;
    if (native && layout.revision == 5) {
      const auto entry = std::find_if(
          layout.entries.begin(), layout.entries.end(),
          [](const auto& e) { return e.id == rom::kNativePageTile16TableId; });
      ASSIGN_OR_RETURN(page_tile16_, rom::DecodeNativePageTile16(
                                         {rom_->data() + entry->pc_address,
                                          entry->count * size_t{entry->stride}},
                                         layout.capacity));
    }
    loaded_page_tile16_ = page_tile16_;
  }

  // Phase 2: Map Decompression (major bottleneck - now parallelized)
  {
    gfx::ScopedTimer decompression_timer("DecompressAllMapTiles");
    RETURN_IF_ERROR(DecompressAllMapTilesParallel());
  }

  RETURN_IF_ERROR(InitializeEntityMaps());

  // Phase 5: Data Loading (with individual timing)
  {
    gfx::ScopedTimer data_loading_timer("LoadOverworldData");

    {
      gfx::ScopedTimer tile_types_timer("LoadTileTypes");
      LoadTileTypes();
    }

    {
      gfx::ScopedTimer diggable_tiles_timer("LoadDiggableTiles");
      RETURN_IF_ERROR(LoadDiggableTiles());
    }

    RETURN_IF_ERROR(LoadEntrancesHolesAndItems());

    {
      gfx::ScopedTimer exits_timer("LoadExits");
      ASSIGN_OR_RETURN(all_exits_, LoadExits(rom_));
    }

    {
      gfx::ScopedTimer overworld_maps_timer("LoadOverworldMaps");
      RETURN_IF_ERROR(ValidateDisplayPages(graphics_display_overrides_));
      RETURN_IF_ERROR(LoadOverworldMaps());
    }

    {
      gfx::ScopedTimer sprites_timer("LoadSprites");
      RETURN_IF_ERROR(LoadSprites());
    }
  }

  if (native && descriptor_layout_.has_authoring_metadata) {
    const auto it =
        std::find_if(descriptor_layout_.entries.begin(),
                     descriptor_layout_.entries.end(), [](const auto& e) {
                       return e.id == rom::kNativeAuthoringMetadataTableId;
                     });
    if (it != descriptor_layout_.entries.end() &&
        it->pc_address + rom::kNativeAuthoringMetadataSize <= rom_->size()) {
      ASSIGN_OR_RETURN(
          native_authoring_metadata_draft_,
          rom::DecodeNativeOverworldAuthoringMetadata(
              {rom_->data() + it->pc_address,
               rom::kNativeAuthoringMetadataSize},
              static_cast<uint16_t>(materialized_map_count()),
              static_cast<uint16_t>(resolved_layout_.exit_capacity)));
      native_authoring_metadata_baseline_ = native_authoring_metadata_draft_;
      RETURN_IF_ERROR(BindNativeEndpointPlacements());
    }
  }

  // Eagerly resolve per-map event overlays so SaveMapOverlays preserves
  // untouched maps even if they have never been rendered yet.
  for (auto& map : overworld_maps_)
    RETURN_IF_ERROR(map.LoadOverlay());

  if (rom_->has_lyra_private_reservation()) {
    private_loaded_overlays_ = PrivateOverlaySnapshot(overworld_maps_);
  }
  loaded_tiles16_ = tiles16_;
  loaded_world1_tiles16_ = world1_tiles16_;
  loaded_world2_tiles16_ = world2_tiles16_;
  if (native) {
    RETURN_IF_ERROR(LoadNativeAreaProfiles());
    native_nonterrain_baseline_ = {};
    native_nonterrain_baseline_ = CaptureNativeNonTerrainState();
  } else if (OverworldVersionHelper::SupportsAreaEnum(cached_version_)) {
    RETURN_IF_ERROR(CaptureExpandedGeometryBaseline());
  }
  loaded_map_tiles_ = map_tiles_;
  loaded_map_tiles_valid_ = true;
  is_loaded_ = true;
  return absl::OkStatus();
}

absl::Status Overworld::LoadLyraTerrainPreview(Rom* rom) {
  if (rom == nullptr || rom->size() == 0) {
    return absl::InvalidArgumentError("ROM file not loaded");
  }
  if (is_loaded_) {
    return absl::FailedPreconditionError(
        "Lyra terrain preview requires a fresh overworld model");
  }
  auto layout = rom->InspectLyraLayout();
  if (layout.presence != yaze::rom::LyraLayoutPresence::kValid) {
    return absl::FailedPreconditionError(
        "Valid Lyra descriptor required for terrain preview");
  }
  if (rom::IsNativeSpecialOverworldLayout(layout)) {
    return absl::FailedPreconditionError(
        "Native special overworld requires normal model integration; the "
        "revision-1/2 preview path does not apply");
  }
  return BuildLyraTerrainPreview(rom, std::move(layout));
}

absl::Status Overworld::BuildLyraTerrainPreview(
    Rom* rom, rom::LyraLayoutInspection layout) {
  // This path materializes descriptor terrain and render properties only.
  // Sprite display and every serializer remain unavailable for this format.
  rom_ = rom;
  descriptor_layout_ = std::move(layout);
  ReResolveLayoutFromRom();
  const auto profile = ToOverworldRomProfile(resolved_layout_);
  cached_version_ = profile.version;
  expanded_entrances_ = profile.has_expanded_entrances;
  holes_merged_with_entrances_ = profile.holes_merged_with_entrances;
  has_tail_map_expansion_ = profile.has_tail_map_expansion;
  tiles16_.clear();
  world1_tiles16_.clear();
  loaded_world1_tiles16_.clear();
  world2_tiles16_.clear();
  loaded_world2_tiles16_.clear();
  oost_header_.reset();
  oosv_header_.reset();
  oosv_inspected_ = false;
  page_tile16_.clear();
  loaded_page_tile16_.clear();
  staged_page_tile16_.reset();
  tiles32_unique_.clear();
  overworld_maps_.clear();
  built_map_lru_.clear();
  tileset_cache_.clear();
  RETURN_IF_ERROR(AssembleMap32Tiles());
  RETURN_IF_ERROR(AssembleMap16Tiles());
  ASSIGN_OR_RETURN(oosv_header_, InspectOosvHeader(*rom_));
  oosv_inspected_ = true;
  const auto model_layout =
      std::make_shared<const rom::LyraLayoutInspection>(descriptor_layout_);
  for (int map_index = 0; map_index < descriptor_layout_.capacity;
       ++map_index) {
    auto tiles = rom::LyraMapTile32(descriptor_layout_, rom_->data(),
                                    rom_->size(), map_index);
    if (!tiles) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Lyra map %02X stream is invalid", map_index));
    }
    if (map_index == 0xA0) {
      lyra_a0_tiles_ = *tiles;
    }
    const int local = map_index & 0x3F;
    const int sx = local % 8;
    const int sy = local / 8;
    auto& world = SelectWorldBlockset(WorldForOverworldMap(map_index));
    for (int y = 0; y < 16; ++y) {
      for (int x = 0; x < 16; ++x) {
        const int tile = (*tiles)[y * 16 + x];
        if (tile >= static_cast<int>(tiles32_unique_.size())) {
          return absl::FailedPreconditionError(
              "Lyra Tile32 definition unavailable");
        }
        AssignWorldTiles(x, y, sx, sy, tile, world);
      }
    }
    ASSIGN_OR_RETURN(auto map, OverworldMap::CreateFromLayout(
                                   map_index, rom_, game_data_, model_layout));
    overworld_maps_.push_back(std::move(map));
  }
  loaded_map_tiles_ = map_tiles_;
  loaded_map_tiles_valid_ = true;
  is_loaded_ = true;
  return absl::OkStatus();
}

absl::Status Overworld::SetLyraA0Tile32(int x, int y, uint16_t tile) {
  if (!lyra_a0_terrain_writable()) {
    return absl::FailedPreconditionError("Lyra A0 terrain is read-only");
  }
  if (x < 0 || x >= 16 || y < 0 || y >= 16 ||
      (tile != 0x2103 && tile != 0x20B2) || tile >= tiles32_unique_.size()) {
    return absl::InvalidArgumentError("Unsupported Lyra A0 terrain edit");
  }
  if ((x == 7 || x == 8) && (y == 7 || y == 8) && tile != 0x2103) {
    return absl::FailedPreconditionError(
        "Lyra A0 entry and return anchors must remain walkable");
  }
  if (lyra_a0_tiles_[y * 16 + x] == tile) {
    return absl::OkStatus();
  }
  // Reuse one existing Tile32 definition; never rebuild shared definitions.
  AssignWorldTiles(x, y, 0, 4, tile, map_tiles_.special_world);
  lyra_a0_tiles_[y * 16 + x] = tile;
  overworld_maps_[0xA0].SetNotBuilt();
  return absl::OkStatus();
}

void Overworld::FetchLargeMaps() {
  // For vanilla/v1/v2 ROMs, parent IDs are already loaded from ROM in the
  // OverworldMap constructor. This function now uses those ROM values instead
  // of recalculating them, ensuring custom parent mappings are respected.
  //
  // The function determines large_index_ (quadrant) based on the relationship
  // between map index and its parent, rather than grid-walking.

  // First pass: Set up special world maps using ROM data
  for (int i = 128; i < materialized_map_count(); i++) {
    int parent = overworld_maps_[i].parent();

    if (overworld_maps_[i].is_large_map()) {
      // Calculate quadrant based on position relative to parent
      int quadrant = 0;
      if (i == parent) {
        quadrant = 0;  // Top-left (parent itself)
      } else if (i == parent + 1) {
        quadrant = 1;  // Top-right
      } else if (i == parent + 8) {
        quadrant = 2;  // Bottom-left
      } else if (i == parent + 9) {
        quadrant = 3;  // Bottom-right
      }
      // Use SetAsLargeMap but pass the ROM parent value, not a calculated one
      overworld_maps_[i].SetAsLargeMap(parent, quadrant);
    } else {
      overworld_maps_[i].SetAsSmallMap(i);
    }
  }

  // Track visited maps across LW/DW (0x00-0x7F)
  std::vector<bool> map_checked(materialized_map_count(), false);

  // Second pass: Process LW/DW maps using ROM parent values
  for (int world_offset = 0; world_offset < 128; world_offset += 64) {
    for (int local = 0; local < 64; local++) {
      int i = world_offset + local;

      if (map_checked[i])
        continue;

      int parent = overworld_maps_[i].parent();

      if (overworld_maps_[i].is_large_map()) {
        // This map is part of a large area - set up all 4 quadrants
        // The parent value from ROM tells us which map is the parent

        // Calculate quadrant based on position relative to parent
        int quadrant = 0;
        if (i == parent) {
          quadrant = 0;  // This IS the parent (top-left)
        } else if (i == parent + 1) {
          quadrant = 1;  // Top-right
        } else if (i == parent + 8) {
          quadrant = 2;  // Bottom-left
        } else if (i == parent + 9) {
          quadrant = 3;  // Bottom-right
        }

        overworld_maps_[i].SetAsLargeMap(parent, quadrant);
        map_checked[i] = true;

        // Mark siblings as checked and set their quadrants
        // Use the ROM parent value for all siblings
        // Ensure siblings stay within the same world to prevent cross-world issues
        std::array<int, 4> siblings = {parent, parent + 1, parent + 8,
                                       parent + 9};
        int world_start = world_offset;
        int world_end = world_offset + 64;
        for (int q = 0; q < 4; q++) {
          int sibling = siblings[q];
          // Check sibling is within the same world (LW: 0-63, DW: 64-127)
          if (sibling >= world_start && sibling < world_end &&
              !map_checked[sibling]) {
            overworld_maps_[sibling].SetAsLargeMap(parent, q);
            map_checked[sibling] = true;
          }
        }
      } else {
        // Small map - parent should be itself
        overworld_maps_[i].SetAsSmallMap(i);
        map_checked[i] = true;
      }
    }
  }
}

/**
 * @brief Loads all maps from ROM to see what size they are.
 * @param maps The maps to update (passed by reference)
 */
void Overworld::AssignMapSizes(std::vector<OverworldMap>& maps) {
  std::vector<bool> map_checked(maps.size(), false);

  int xx = 0;
  int yy = 0;
  int world = 0;

  while (true) {
    int i = world + xx + (yy * 8);

    if (i >= static_cast<int>(map_checked.size())) {
      break;
    }

    if (!map_checked[i]) {
      switch (maps[i].area_size()) {
        case AreaSizeEnum::SmallArea:
          map_checked[i] = true;
          maps[i].SetAreaSize(AreaSizeEnum::SmallArea);
          break;

        case AreaSizeEnum::LargeArea:
          map_checked[i] = true;
          maps[i].SetAsLargeMap(i, 0);

          if (i + 1 < static_cast<int>(maps.size())) {
            map_checked[i + 1] = true;
            maps[i + 1].SetAsLargeMap(i, 1);
          }

          if (i + 8 < static_cast<int>(maps.size())) {
            map_checked[i + 8] = true;
            maps[i + 8].SetAsLargeMap(i, 2);
          }

          if (i + 9 < static_cast<int>(maps.size())) {
            map_checked[i + 9] = true;
            maps[i + 9].SetAsLargeMap(i, 3);
          }

          xx++;
          break;

        case AreaSizeEnum::WideArea:
          map_checked[i] = true;
          // Map i is parent (left, quadrant 0), map i+1 is child (right,
          // quadrant 1).
          maps[i].SetAsWideMap(i, 0);

          if (i + 1 < static_cast<int>(maps.size())) {
            map_checked[i + 1] = true;
            maps[i + 1].SetAsWideMap(i, 1);
          }

          xx++;
          break;

        case AreaSizeEnum::TallArea:
          map_checked[i] = true;
          // Map i is parent (top, quadrant 0), map i+8 is child (bottom,
          // quadrant 2).
          maps[i].SetAsTallMap(i, 0);

          if (i + 8 < static_cast<int>(maps.size())) {
            map_checked[i + 8] = true;
            maps[i + 8].SetAsTallMap(i, 2);
          }
          break;
      }
    }

    xx++;
    if (xx >= 8) {
      xx = 0;
      yy += 1;

      if (yy >= 8) {
        yy = 0;
        world += 0x40;
      }
    }
  }
}

absl::Status Overworld::ConfigureMultiAreaMap(int parent_index,
                                              AreaSizeEnum size) {
  if (parent_index < 0 || parent_index >= materialized_map_count()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Invalid parent index: %d", parent_index));
  }
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kGeometry, OverworldLayoutOperation::kMutateModel,
      parent_index));
  if (rom::IsNativeSpecialOverworldLayout(descriptor_layout_)) {
    RETURN_IF_ERROR(rom_->CheckLayoutSaveable());
    return ConfigureNativeMultiAreaMap(parent_index, size);
  }
  RETURN_IF_ERROR(rom_->CheckLayoutWritable());

  // Version requirements:
  // - Vanilla (0xFF): Supports Small and Large only
  // - v1-v2: Supports Small and Large only
  // - v3+: Supports all 4 sizes (Small, Large, Wide, Tall)
  if ((size == AreaSizeEnum::WideArea || size == AreaSizeEnum::TallArea) &&
      !OverworldVersionHelper::SupportsAreaEnum(cached_version_)) {
    return absl::FailedPreconditionError(
        "Wide and Tall areas require ZSCustomOverworld v3+");
  }
  if (!OverworldVersionHelper::SupportsAreaEnum(cached_version_) &&
      !CanPersistLegacyMultiAreaMap(parent_index)) {
    return absl::FailedPreconditionError(
        "Special World multi-area changes require ZSCustomOverworld v3+");
  }

  LOG_DEBUG("Overworld",
            "ConfigureMultiAreaMap: parent=%d, current_size=%d, new_size=%d, "
            "version=%s",
            parent_index,
            static_cast<int>(overworld_maps_[parent_index].area_size()),
            static_cast<int>(size),
            OverworldVersionHelper::GetVersionName(cached_version_));

  // CRITICAL: First, get OLD siblings (before changing) so we can reset them
  std::vector<int> old_siblings;
  auto old_size = overworld_maps_[parent_index].area_size();
  int old_parent = overworld_maps_[parent_index].parent();

  switch (old_size) {
    case AreaSizeEnum::LargeArea:
      old_siblings = {old_parent, old_parent + 1, old_parent + 8,
                      old_parent + 9};
      break;
    case AreaSizeEnum::WideArea:
      old_siblings = {old_parent, old_parent + 1};
      break;
    case AreaSizeEnum::TallArea:
      old_siblings = {old_parent, old_parent + 8};
      break;
    default:
      old_siblings = {parent_index};  // Was small, just this map
      break;
  }

  // Validate the NEW sibling set before mutating so invalid edge maps do not
  // partially reset the old area.
  std::vector<int> new_siblings;
  switch (size) {
    case AreaSizeEnum::SmallArea:
      new_siblings = {parent_index};
      break;
    case AreaSizeEnum::LargeArea:
      new_siblings = {parent_index, parent_index + 1, parent_index + 8,
                      parent_index + 9};
      break;
    case AreaSizeEnum::WideArea:
      new_siblings = {parent_index, parent_index + 1};
      break;
    case AreaSizeEnum::TallArea:
      new_siblings = {parent_index, parent_index + 8};
      break;
  }
  for (int sibling : new_siblings) {
    if (sibling < 0 || sibling >= materialized_map_count() ||
        !IsSameOverworldWorld(parent_index, sibling)) {
      return absl::FailedPreconditionError(
          absl::StrFormat("Area size crosses an overworld boundary: parent=%d "
                          "sibling=%d",
                          parent_index, sibling));
    }
  }

  // Reset all old siblings to SmallArea first (clean slate).
  for (int old_sibling : old_siblings) {
    if (old_sibling >= 0 && old_sibling < materialized_map_count()) {
      overworld_maps_[old_sibling].SetAsSmallMap(old_sibling);
    }
  }

  // Now configure NEW siblings based on requested size.
  switch (size) {
    case AreaSizeEnum::SmallArea:
      overworld_maps_[parent_index].SetParent(parent_index);
      overworld_maps_[parent_index].SetAreaSize(AreaSizeEnum::SmallArea);
      break;

    case AreaSizeEnum::LargeArea:
      for (size_t i = 0; i < new_siblings.size(); ++i) {
        overworld_maps_[new_siblings[i]].SetAsLargeMap(parent_index, i);
      }
      break;

    case AreaSizeEnum::WideArea:
      overworld_maps_[new_siblings[0]].SetAsWideMap(parent_index, 0);
      overworld_maps_[new_siblings[1]].SetAsWideMap(parent_index, 1);
      break;

    case AreaSizeEnum::TallArea:
      overworld_maps_[new_siblings[0]].SetAsTallMap(parent_index, 0);
      overworld_maps_[new_siblings[1]].SetAsTallMap(parent_index, 2);
      break;
  }

  // Update ROM data for ALL affected siblings (old + new)
  std::set<int> all_affected;
  for (int sibling : old_siblings) {
    all_affected.insert(sibling);
  }
  for (int sibling : new_siblings) {
    all_affected.insert(sibling);
  }

  if (OverworldVersionHelper::SupportsAreaEnum(cached_version_)) {
    // v3+: Update expanded tables
    for (int sibling : all_affected) {
      if (sibling < 0 || sibling >= materialized_map_count())
        continue;

      RETURN_IF_ERROR(
          rom()->WriteByte(layout_inspect_options_.Address(
                               core::RomAddressKey::kOverworldMapParentExpanded,
                               kOverworldMapParentIdExpanded) +
                               sibling,
                           overworld_maps_[sibling].parent()));
      RETURN_IF_ERROR(rom()->WriteByte(
          kOverworldScreenSize + sibling,
          static_cast<uint8_t>(overworld_maps_[sibling].area_size())));
    }
  } else {
    // Vanilla/v1/v2: the parent and size tables are 64-entry legacy tables
    // shared by Light World and Dark World. Store local indices only; writing
    // full map ids would run into adjacent ROM data and cannot persist Special
    // World layout changes.
    for (int sibling : all_affected) {
      if (!CanPersistLegacyMultiAreaMap(sibling)) {
        continue;
      }

      const int parent_table_index = LegacyParentTableIndexForMap(sibling);
      RETURN_IF_ERROR(rom()->WriteByte(
          kOverworldMapParentId + parent_table_index,
          LegacyParentTableValueForMap(overworld_maps_[sibling].parent())));
      if (CanPersistLegacyScreenSize(sibling)) {
        const int screen_size_index = LegacyScreenSizeTableIndexForMap(sibling);
        RETURN_IF_ERROR(rom()->WriteByte(
            kOverworldScreenSize + screen_size_index,
            (overworld_maps_[sibling].area_size() == AreaSizeEnum::LargeArea)
                ? 0x00
                : 0x01));
      }
    }
  }

  LOG_DEBUG("Overworld",
            "Configured %s area: parent=%d, old_siblings=%zu, new_siblings=%zu",
            (size == AreaSizeEnum::LargeArea)  ? "Large"
            : (size == AreaSizeEnum::WideArea) ? "Wide"
            : (size == AreaSizeEnum::TallArea) ? "Tall"
                                               : "Small",
            parent_index, old_siblings.size(), new_siblings.size());

  return absl::OkStatus();
}

absl::StatusOr<uint16_t> Overworld::GetTile16ForTile32(
    int index, int quadrant, int dimension, const uint32_t* map32address) {
  ASSIGN_OR_RETURN(
      auto arg1, rom()->ReadByte(map32address[dimension] + quadrant + (index)));
  ASSIGN_OR_RETURN(auto arg2,
                   rom()->ReadByte(map32address[dimension] + (index) +
                                   (quadrant <= 1 ? 4 : 5)));
  return (uint16_t)(arg1 +
                    (((arg2 >> (quadrant % 2 == 0 ? 4 : 0)) & 0x0F) * 256));
}

absl::Status Overworld::AssembleMap32Tiles() {
  RETURN_IF_ERROR(PreflightLayoutOperation(OverworldLayoutDomain::kTile32,
                                           OverworldLayoutOperation::kInspect));
  constexpr int kMap32TilesLength = 0x33F0;
  int num_tile32 = kMap32TilesLength;
  uint32_t map32address[4] = {
      version_constants().kMap32TileTL, version_constants().kMap32TileTR,
      version_constants().kMap32TileBL, version_constants().kMap32TileBR};

  // Check if expanded tile32 data is actually present in ROM
  // The flag position should contain 0x04 for vanilla, something else for
  // expanded
  const auto profile = ToOverworldRomProfile(resolved_layout_);
  uint8_t expanded_flag = ReadRomByteOr(*rom(), kMap32ExpandedFlagPos, 0x04);
  util::logf("Expanded tile32 flag: %d", expanded_flag);
  if (profile.has_expanded_tile32) {
    // ROM has expanded tile32 data - use expanded addresses
    map32address[0] = resolved_layout_.tile32_pcs[0].value;
    map32address[1] = resolved_layout_.tile32_pcs[1].value;
    map32address[2] = resolved_layout_.tile32_pcs[2].value;
    map32address[3] = resolved_layout_.tile32_pcs[3].value;
    num_tile32 = kMap32TileCountExpanded;
    expanded_tile32_ = true;
  }
  // Otherwise use vanilla addresses (already set above)

  // Loop through each 32x32 pixel tile in the rom
  for (int i = 0; i < num_tile32; i += 6) {
    // Loop through each quadrant of the 32x32 pixel tile.
    for (int k = 0; k < 4; k++) {
      // Generate the 16-bit tile for the current quadrant of the current
      // 32x32 pixel tile.
      ASSIGN_OR_RETURN(
          uint16_t tl,
          GetTile16ForTile32(i, k, (int)Dimension::map32TilesTL, map32address));
      ASSIGN_OR_RETURN(
          uint16_t tr,
          GetTile16ForTile32(i, k, (int)Dimension::map32TilesTR, map32address));
      ASSIGN_OR_RETURN(
          uint16_t bl,
          GetTile16ForTile32(i, k, (int)Dimension::map32TilesBL, map32address));
      ASSIGN_OR_RETURN(
          uint16_t br,
          GetTile16ForTile32(i, k, (int)Dimension::map32TilesBR, map32address));

      // Add the generated 16-bit tiles to the tiles32 vector.
      tiles32_unique_.emplace_back(gfx::Tile32(tl, tr, bl, br));
    }
  }

  map_tiles_.light_world.resize(0x200);
  map_tiles_.dark_world.resize(0x200);
  map_tiles_.special_world.resize(0x200);
  for (int i = 0; i < 0x200; i++) {
    map_tiles_.light_world[i].resize(0x200);
    map_tiles_.dark_world[i].resize(0x200);
    map_tiles_.special_world[i].resize(0x200);
  }

  return absl::OkStatus();
}

absl::StatusOr<std::vector<gfx::Tile16>> ReadMap16Tiles(const Rom& rom,
                                                        bool* expanded) {
  return ReadMap16Tiles(rom, OverworldLayoutOptions::WithProjectRomSettings(),
                        expanded);
}

absl::StatusOr<std::vector<gfx::Tile16>> ReadMap16Tiles(
    const Rom& rom, const OverworldLayoutOptions& options, bool* expanded) {
  int tpos = kMap16Tiles;
  int num_tile16 = kNumTile16Individual;

  // Check if expanded tile16 data is actually present in ROM
  // The flag position should contain 0x0F for vanilla, something else for
  // expanded
  const auto layout = InspectOverworldLayout(rom, options);
  RETURN_IF_ERROR(layout.CheckOperation(OverworldLayoutDomain::kTile16,
                                        OverworldLayoutOperation::kInspect, -1,
                                        0));
  const auto profile = ToOverworldRomProfile(layout);
  uint8_t expanded_flag = ReadRomByteOr(rom, kMap16ExpandedFlagPos, 0x0F);
  util::logf("Expanded tile16 flag: %d", expanded_flag);
  if (expanded != nullptr) {
    *expanded = profile.has_expanded_tile16;
  }
  if (profile.has_expanded_tile16) {
    // ROM has expanded tile16 data - use expanded addresses
    tpos = layout.tile16_pc.value;
    num_tile16 = NumberOfMap16Ex;
  }
  // Otherwise use vanilla addresses (already set above)

  std::vector<gfx::Tile16> tiles16;
  tiles16.reserve(num_tile16);
  for (int i = 0; i < num_tile16; i += 1) {
    ASSIGN_OR_RETURN(auto t0_data, rom.ReadWord(tpos));
    gfx::TileInfo t0 = gfx::GetTilesInfo(t0_data);
    tpos += 2;
    ASSIGN_OR_RETURN(auto t1_data, rom.ReadWord(tpos));
    gfx::TileInfo t1 = gfx::GetTilesInfo(t1_data);
    tpos += 2;
    ASSIGN_OR_RETURN(auto t2_data, rom.ReadWord(tpos));
    gfx::TileInfo t2 = gfx::GetTilesInfo(t2_data);
    tpos += 2;
    ASSIGN_OR_RETURN(auto t3_data, rom.ReadWord(tpos));
    gfx::TileInfo t3 = gfx::GetTilesInfo(t3_data);
    tpos += 2;
    tiles16.emplace_back(t0, t1, t2, t3);
  }
  return tiles16;
}

absl::Status Overworld::AssembleMap16Tiles() {
  tiles16_.clear();
  world1_tiles16_.clear();
  world2_tiles16_.clear();
  oost_header_.reset();
  oosv_header_.reset();
  oosv_inspected_ = false;

  ASSIGN_OR_RETURN(auto oost, InspectOostHeader(*rom()));
  oost_header_ = oost;

  bool expanded = false;
  ASSIGN_OR_RETURN(auto tiles16,
                   ReadMap16Tiles(*rom(), layout_inspect_options_, &expanded));
  if (expanded) {
    expanded_tile16_ = true;
  }
  tiles16_ = std::move(tiles16);

  if (oost_header_.has_value() && oost_header_->world1_active()) {
    ASSIGN_OR_RETURN(world1_tiles16_,
                     ReadOostWorld1Table(*rom(), *oost_header_));
  }
  if (oost_header_.has_value() && oost_header_->world2_active()) {
    ASSIGN_OR_RETURN(world2_tiles16_,
                     ReadOostWorld2Table(*rom(), *oost_header_));
  }
  return absl::OkStatus();
}

void Overworld::AssignWorldTiles(int x, int y, int sx, int sy, int tpos,
                                 OverworldBlockset& world) {
  int position_x1 = (x * 2) + (sx * 32);
  int position_y1 = (y * 2) + (sy * 32);
  int position_x2 = (x * 2) + 1 + (sx * 32);
  int position_y2 = (y * 2) + 1 + (sy * 32);
  world[position_x1][position_y1] = tiles32_unique_[tpos].tile0_;
  world[position_x2][position_y1] = tiles32_unique_[tpos].tile1_;
  world[position_x1][position_y2] = tiles32_unique_[tpos].tile2_;
  world[position_x2][position_y2] = tiles32_unique_[tpos].tile3_;
}

OverworldBlockset& Overworld::SelectWorldBlockset(int world_type) {
  switch (world_type) {
    case 0:
      return map_tiles_.light_world;
    case 1:
      return map_tiles_.dark_world;
    default:
      return map_tiles_.special_world;
  }
}

void Overworld::FillBlankMapTiles(int map_index) {
  int world_type = 0;
  if (map_index >= kDarkWorldMapIdStart &&
      map_index < kSpecialWorldMapIdStart) {
    world_type = 1;
  } else if (map_index >= kSpecialWorldMapIdStart) {
    world_type = 2;
  }

  int local_index = map_index % 64;
  int sx = local_index % 8;
  int sy = local_index / 8;

  auto& world = SelectWorldBlockset(world_type);
  // Fill the 32x32 tile16 region for this map with tile 0
  for (int y = 0; y < 32; ++y) {
    for (int x = 0; x < 32; ++x) {
      world[(sx * 32) + x][(sy * 32) + y] = 0;
    }
  }
}

void Overworld::OrganizeMapTiles(std::vector<uint8_t>& bytes,
                                 std::vector<uint8_t>& bytes2, int i, int sx,
                                 int sy, int& ttpos) {
  for (int y = 0; y < 16; y++) {
    for (int x = 0; x < 16; x++) {
      auto tidD = (uint16_t)((bytes2[ttpos] << 8) + bytes[ttpos]);
      if (int tpos = tidD; tpos < tiles32_unique_.size()) {
        if (i >= 0 && static_cast<size_t>(i) < loaded_tile32_pages_.size() &&
            ttpos >= 0 && ttpos < 256) {
          loaded_tile32_pages_[i][ttpos] = tidD;
          loaded_tile32_high_water_ = std::max(loaded_tile32_high_water_,
                                               static_cast<size_t>(tpos) + 1);
        }
        if (i < kDarkWorldMapIdStart) {
          AssignWorldTiles(x, y, sx, sy, tpos, map_tiles_.light_world);
        } else if (i < kSpecialWorldMapIdStart && i >= kDarkWorldMapIdStart) {
          AssignWorldTiles(x, y, sx, sy, tpos, map_tiles_.dark_world);
        } else {
          AssignWorldTiles(x, y, sx, sy, tpos, map_tiles_.special_world);
        }
      }
      ttpos += 1;
    }
  }
}

absl::Status Overworld::DecompressAllMapTilesParallel() {
  loaded_tile32_definitions_.clear();
  loaded_tile32_pages_.clear();
  loaded_tile32_high_water_ = 0;
  const auto finalize_loaded_tile32_baseline = [this]() {
    if (oosv_header_.has_value() && oosv_header_->relocated_active() &&
        rom_ != nullptr) {
      for (const auto& entry : oosv_header_->entries) {
        if (!entry.populated || entry.profile.is_backdrop_only()) {
          continue;
        }
        auto decoded = DecodeOosvOverlayTile32(*rom_, entry);
        if (!decoded.ok()) {
          continue;
        }
        for (uint16_t id : *decoded) {
          if (id < tiles32_unique_.size()) {
            loaded_tile32_high_water_ = std::max(loaded_tile32_high_water_,
                                                 static_cast<size_t>(id) + 1);
          }
        }
      }
    }
    if (loaded_tile32_high_water_ > 0 &&
        loaded_tile32_high_water_ <= tiles32_unique_.size()) {
      loaded_tile32_definitions_.assign(
          tiles32_unique_.begin(),
          tiles32_unique_.begin() + loaded_tile32_high_water_);
    } else {
      loaded_tile32_definitions_.clear();
      loaded_tile32_pages_.clear();
      loaded_tile32_high_water_ = 0;
    }
  };
  if (descriptor_layout_.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(descriptor_layout_)) {
    loaded_tile32_pages_.assign(descriptor_layout_.capacity, {});
    for (int map = 0; map < descriptor_layout_.capacity; ++map) {
      const auto page = rom::LyraMapTile32(descriptor_layout_, rom_->data(),
                                           rom_->size(), map);
      if (!page)
        return absl::FailedPreconditionError(
            "Native special-overworld terrain stream is invalid");
      loaded_tile32_pages_[map] = *page;
      const int local = map % 64;
      auto& world = SelectWorldBlockset(WorldForOverworldMap(map));
      for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
          const uint16_t tid = (*page)[y * 16 + x];
          if (tid < tiles32_unique_.size()) {
            loaded_tile32_high_water_ = std::max(loaded_tile32_high_water_,
                                                 static_cast<size_t>(tid) + 1);
          }
          AssignWorldTiles(x, y, local % 8, local / 8, tid, world);
        }
    }
    finalize_loaded_tile32_baseline();
    return absl::OkStatus();
  }
  const auto get_ow_map_gfx_ptr = [this](int index, uint32_t map_ptr) {
    int p = (rom()->data()[map_ptr + 2 + (3 * index)] << 16) +
            (rom()->data()[map_ptr + 1 + (3 * index)] << 8) +
            (rom()->data()[map_ptr + (3 * index)]);
    return SnesToPc(p);
  };

  constexpr uint32_t kBaseLowest = 0x0FFFFF;
  constexpr uint32_t kBaseHighest = 0x0F8000;

  uint32_t lowest = kBaseLowest;
  uint32_t highest = kBaseHighest;
  int sx = 0;
  int sy = 0;
  int c = 0;
  // Tail maps (0xA0-0xBF) are enabled whenever validated EA pointer tables
  // and ScanMapStream-checked entries are present in the ROM, even if an older
  // project file has not synced kEnableSpecialWorldExpansion yet.
  const bool allow_special_tail = HasExpandedPointerTables();

  int ptr_high_base =
      static_cast<int>(version_constants().kCompressedAllMap32PointersHigh);
  int ptr_low_base =
      static_cast<int>(version_constants().kCompressedAllMap32PointersLow);
  if (resolved_layout_.has_validated_ea_tail()) {
    ptr_high_base = resolved_layout_.terrain_high_table_pc.value;
    ptr_low_base = resolved_layout_.terrain_low_table_pc.value;
  }

  loaded_tile32_pages_.assign(resolved_layout_.materialized_model_slots, {});
  for (int i = 0; i < resolved_layout_.materialized_model_slots; i++) {
    // Guard: skip building tail special maps unless expansion is available
    if (!allow_special_tail &&
        i >= kSpecialWorldMapIdStart + 0x20) {  // 0xA0-0xBF
      FillBlankMapTiles(i);
      sx++;
      if (sx >= 8) {
        sy++;
        sx = 0;
      }
      c++;
      if (c >= 64) {
        sx = 0;
        sy = 0;
        c = 0;
      }
      continue;
    }

    auto p1 = get_ow_map_gfx_ptr(i, static_cast<uint32_t>(ptr_high_base));
    auto p2 = get_ow_map_gfx_ptr(i, static_cast<uint32_t>(ptr_low_base));

    int ttpos = 0;

    bool pointers_valid =
        (p1 > 0 && p2 > 0 && p1 < rom()->size() && p2 < rom()->size());
    if (!pointers_valid) {
      // Missing/invalid pointers -> use blank map tiles to avoid crashes
      FillBlankMapTiles(i);
      sx++;
      if (sx >= 8) {
        sy++;
        sx = 0;
      }
      c++;
      if (c >= 64) {
        sx = 0;
        sy = 0;
        c = 0;
      }
      continue;
    }

    if (p1 >= highest)
      highest = p1;
    if (p2 >= highest)
      highest = p2;

    if (p1 <= lowest && p1 > kBaseHighest)
      lowest = p1;
    if (p2 <= lowest && p2 > kBaseHighest)
      lowest = p2;

    int size1, size2;
    size_t max_size_p2 = rom()->size() - p2;
    auto bytes =
        gfx::HyruleMagicDecompress(rom()->data() + p2, &size1, 1, max_size_p2);
    size_t max_size_p1 = rom()->size() - p1;
    auto bytes2 =
        gfx::HyruleMagicDecompress(rom()->data() + p1, &size2, 1, max_size_p1);

    // If decompression fails, use blank tiles to keep map index usable
    if (bytes.empty() || bytes2.empty()) {
      FillBlankMapTiles(i);
    } else {
      OrganizeMapTiles(bytes, bytes2, i, sx, sy, ttpos);
    }

    sx++;
    if (sx >= 8) {
      sy++;
      sx = 0;
    }

    c++;
    if (c >= 64) {
      sx = 0;
      sy = 0;
      c = 0;
    }
  }

  finalize_loaded_tile32_baseline();
  return absl::OkStatus();
}

absl::Status Overworld::LoadOverworldMaps() {
  [[maybe_unused]] auto size = tiles16_.size();  // native async path

  // Performance optimization: Only build essential maps initially
  // Essential maps are the first few maps of each world that are commonly
  // accessed
  constexpr int kLightWorldEssential = yaze::zelda3::kEssentialMapsPerWorld;
  constexpr int kDarkWorldEssential =
      kDarkWorldMapIdStart + yaze::zelda3::kEssentialMapsPerWorld;
  constexpr int kSpecialWorldEssential =
      kSpecialWorldMapIdStart + yaze::zelda3::kEssentialMapsPerWorld;
  std::vector<int> essential_map_ids;
  essential_map_ids.reserve(yaze::zelda3::kEssentialMapsPerWorld * 3);

  util::logf(
      "Building essential maps only (first %d maps per world) for faster "
      "loading",
      yaze::zelda3::kEssentialMapsPerWorld);

#ifdef __EMSCRIPTEN__
  // WASM: Use sequential loading to avoid spawning excessive Web Workers
  // and blocking the main thread. std::async creates new pthreads which
  // become Web Workers, and future.wait() blocks the main thread which
  // is dangerous in browsers.
  for (int i = 0; i < materialized_map_count(); ++i) {
    bool is_essential = false;

    if (i < kLightWorldEssential) {
      is_essential = true;
    } else if (i >= kDarkWorldMapIdStart && i < kDarkWorldEssential) {
      is_essential = true;
    } else if (i >= kSpecialWorldMapIdStart && i < kSpecialWorldEssential) {
      is_essential = true;
    }

    if (is_essential) {
      essential_map_ids.push_back(i);
      int world_type = 0;
      if (i >= kDarkWorldMapIdStart && i < kSpecialWorldMapIdStart) {
        world_type = 1;
      } else if (i >= kSpecialWorldMapIdStart) {
        world_type = 2;
      }

      // CRITICAL: Set game_state_ BEFORE LoadAreaGraphics() because
      // LoadSpritesBlocksets() uses game_state_ to determine static_graphics_[12-15]
      overworld_maps_[i].set_game_state(game_state_);

      // Apply large map child handling BEFORE computing hash
      // Must match LoadAreaInfo() logic exactly for SW maps
      auto* map = &overworld_maps_[i];
      if (map->is_large_map() &&
          cached_version_ == OverworldVersion::kVanilla) {
        if (map->parent() != i && !map->is_initialized()) {
          if (i >= kSpecialWorldMapIdStart && i <= 0x8A && i != 0x88) {
            // Zora's Domain children - also set sprite_graphics
            map->set_sprite_graphics(0, 0x0E);
            map->set_sprite_graphics(1, 0x0E);
            map->set_sprite_graphics(2, 0x0E);
            map->set_area_graphics(
                (*rom_)[kOverworldSpecialGfxGroup +
                        (map->parent() - kSpecialWorldMapIdStart)]);
            map->set_area_palette((*rom_)[kOverworldSpecialPalGroup + 1]);
          } else if (i == 0x88 || i == 0x93) {
            map->set_area_graphics(0x51);
            map->set_area_palette(0x00);
          } else if (i < kSpecialWorldMapIdStart) {
            // LW/DW large map child - use parent's graphics
            map->set_area_graphics((*rom_)[kAreaGfxIdPtr + map->parent()]);
            map->set_area_palette(
                (*rom_)[kOverworldMapPaletteIds + map->parent()]);
          }
          // Note: Other SW maps (>0x8A) keep their LoadAreaInfo values
        }
      }

      // Reuse cached tilesets to reduce load time on WASM
      SyncAreaProperties(i);
      RETURN_IF_ERROR(BuildMapWithTilesetCache(i, world_type));
      built_map_lru_.push_front(i);
    } else {
      overworld_maps_[i].SetNotBuilt();
    }
  }
#else
  // Native: Use parallel loading with std::async for faster performance
  std::vector<std::future<absl::Status>> futures;

  // Build essential maps only
  for (int i = 0; i < materialized_map_count(); ++i) {
    bool is_essential = false;

    // Check if this is an essential map
    if (i < kLightWorldEssential) {
      is_essential = true;
    } else if (i >= kDarkWorldMapIdStart && i < kDarkWorldEssential) {
      is_essential = true;
    } else if (i >= kSpecialWorldMapIdStart && i < kSpecialWorldEssential) {
      is_essential = true;
    }

    if (is_essential) {
      int world_type = 0;
      if (i >= kDarkWorldMapIdStart && i < kSpecialWorldMapIdStart) {
        world_type = 1;
      } else if (i >= kSpecialWorldMapIdStart) {
        world_type = 2;
      }

      SyncAreaProperties(i);
      auto task_function = [this, i, size, world_type]() {
        if (std::any_of(page_tile16_.begin(), page_tile16_.end(),
                        [i](const auto& row) { return row.map_id == i; })) {
          auto definitions = Tiles16ForMap(i);
          return overworld_maps_[i].BuildMap(
              static_cast<int>(definitions.size()), game_state_, world_type,
              definitions, GetMapTiles(world_type));
        }
        auto& world_defs = *mutable_tiles16_for_world(world_type);
        return overworld_maps_[i].BuildMap(static_cast<int>(world_defs.size()),
                                           game_state_, world_type, world_defs,
                                           GetMapTiles(world_type));
      };
      futures.emplace_back(std::async(std::launch::async, task_function));
    } else {
      // Mark non-essential maps as not built yet
      overworld_maps_[i].SetNotBuilt();
    }
  }

  // Wait for essential maps to complete
  for (auto& future : futures) {
    future.wait();
    RETURN_IF_ERROR(future.get());
  }

  built_map_lru_.clear();
  for (int map_index : essential_map_ids) {
    built_map_lru_.push_front(map_index);
  }
#endif

  util::logf("Essential maps built. Remaining maps will be built on-demand.");
  return absl::OkStatus();
}

absl::Status Overworld::EnsureMapBuilt(int map_index) {
  const bool descriptor_preview = is_lyra_preview();
  const bool native =
      descriptor_layout_.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(descriptor_layout_);
  const int map_count = materialized_map_count();
  if (map_index < 0 || map_index >= map_count) {
    return absl::InvalidArgumentError("Invalid map index");
  }

  // Tail maps (0xA0-0xBF) are enabled whenever validated EA pointer tables
  // and ScanMapStream-checked entries are present in the ROM, even if an older
  // project file has not synced kEnableSpecialWorldExpansion yet.
  const bool allow_special_tail = HasExpandedPointerTables();
  if (!descriptor_preview && !native && !allow_special_tail &&
      map_index >= kSpecialWorldMapIdStart + 0x20) {  // 0xA0-0xBF
    // Do not attempt to build disabled special-tail maps; keep them blank-safe.
    // This prevents pointer table corruption from attempting to access
    // non-existent entries beyond vanilla's 160-entry limit.
    FillBlankMapTiles(map_index);
    return absl::OkStatus();
  }

  // Check if map is already built
  if (overworld_maps_[map_index].is_built()) {
    // Move to front of LRU (most recently used)
    auto it =
        std::find(built_map_lru_.begin(), built_map_lru_.end(), map_index);
    if (it != built_map_lru_.end()) {
      built_map_lru_.erase(it);
    }
    built_map_lru_.push_front(map_index);
    return absl::OkStatus();
  }

  // Evict oldest maps if cache is full (LRU eviction)
  while (static_cast<int>(built_map_lru_.size()) >= kMaxBuiltMaps) {
    int oldest_map = built_map_lru_.back();
    built_map_lru_.pop_back();
    // Destroy the oldest map to free memory. Its shared tileset cache entry
    // stays: entries are keyed by sheet ids, not by map.
    overworld_maps_[oldest_map].Destroy();
  }

  // Build the map on-demand
  int world_type = 0;
  if (map_index >= kDarkWorldMapIdStart &&
      map_index < kSpecialWorldMapIdStart) {
    world_type = 1;
  } else if (map_index >= kSpecialWorldMapIdStart) {
    world_type = 2;
  }

  // CRITICAL: Set game_state_ BEFORE LoadAreaGraphics() because
  // LoadSpritesBlocksets() uses game_state_ to determine static_graphics_[12-15]
  overworld_maps_[map_index].set_game_state(game_state_);

  // Apply large map child handling BEFORE computing hash
  // This mirrors the logic in BuildMapWithCache that modifies area_graphics_
  // for large map children in vanilla ROMs - must happen before hash
  auto* map = &overworld_maps_[map_index];
  if (map->is_large_map() && cached_version_ == OverworldVersion::kVanilla) {
    if (map->parent() != map_index && !map->is_initialized()) {
      // Large map child in vanilla ROM - apply special graphics handling
      // Must match LoadAreaInfo() logic exactly for SW maps
      if (map_index >= kSpecialWorldMapIdStart && map_index <= 0x8A &&
          map_index != 0x88) {
        // Zora's Domain children - also set sprite_graphics
        map->set_sprite_graphics(0, 0x0E);
        map->set_sprite_graphics(1, 0x0E);
        map->set_sprite_graphics(2, 0x0E);
        map->set_area_graphics(
            (*rom_)[kOverworldSpecialGfxGroup +
                    (map->parent() - kSpecialWorldMapIdStart)]);
        map->set_area_palette((*rom_)[kOverworldSpecialPalGroup + 1]);
      } else if (map_index == 0x88 || map_index == 0x93) {
        map->set_area_graphics(0x51);
        map->set_area_palette(0x00);
      } else if (map_index < kSpecialWorldMapIdStart) {
        // LW/DW large map child - use parent's graphics
        map->set_area_graphics((*rom_)[kAreaGfxIdPtr + map->parent()]);
        map->set_area_palette((*rom_)[kOverworldMapPaletteIds + map->parent()]);
      }
      // Note: Other SW maps (>0x8A) keep their LoadAreaInfo values
    }
  }

  // Child screens render with the area parent's settings (game reads $8A).
  SyncAreaProperties(map_index);

  auto status = BuildMapWithTilesetCache(map_index, world_type);
  if (status.ok()) {
    // Add to front of LRU cache
    built_map_lru_.push_front(map_index);
  }
  return status;
}

uint64_t Overworld::Tiles16Fingerprint(int world_type) const {
  const auto& defs = tiles16_for_world(world_type);
  uint64_t hash = 0xcbf29ce484222325ULL;
  auto mix = [&hash](uint64_t value) {
    hash ^= value;
    hash *= 0x100000001b3ULL;
  };
  mix(HasDedicatedWorldTile16(world_type) ? static_cast<uint64_t>(world_type)
                                          : 0ULL);
  mix(defs.size());
  for (const auto& tile16 : defs) {
    for (const auto& info : tile16.tiles_info) {
      mix(static_cast<uint64_t>(info.id_) | (uint64_t{info.palette_} << 16) |
          (uint64_t{info.vertical_mirror_} << 24) |
          (uint64_t{info.horizontal_mirror_} << 25) |
          (uint64_t{info.over_} << 26));
    }
  }
  return hash;
}

bool Overworld::AnyTile16BankChanged() const {
  return tiles16_ != loaded_tiles16_ ||
         world1_tiles16_ != loaded_world1_tiles16_ ||
         world2_tiles16_ != loaded_world2_tiles16_;
}

// Builds a map, reusing the 64KB tileset and 1MB tile16 blockset of any
// earlier map that loaded the same 17 sheets. Only the palette, overlay data,
// and the map's own bitmap are rebuilt on a cache hit.
absl::Status Overworld::BuildMapWithTilesetCache(int map_index,
                                                 int world_type) {
  auto& map = overworld_maps_[map_index];
  map.LoadAreaGraphics();
  if (std::any_of(
          page_tile16_.begin(), page_tile16_.end(),
          [map_index](const auto& row) { return row.map_id == map_index; })) {
    auto definitions = Tiles16ForMap(map_index);
    return map.BuildMapWithCache(static_cast<int>(definitions.size()),
                                 game_state_, world_type, definitions,
                                 GetMapTiles(world_type), nullptr);
  }
  auto& world_defs = *mutable_tiles16_for_world(world_type);
  // Preview-only DMA pixels must never enter the shared ordinary-sheet cache.
  if (map.HasGraphicsPreview() || map.HasGraphicsDisplayOverride()) {
    return map.BuildMapWithCache(static_cast<int>(world_defs.size()),
                                 game_state_, world_type, world_defs,
                                 GetMapTiles(world_type), nullptr);
  }
  const TilesetCacheKey key = MakeTilesetCacheKey(map_index, map);
  const uint64_t fingerprint = Tiles16Fingerprint(world_type);

  const TilesetRevisions revisions = SheetRevisionsForKey(key);

  const std::vector<uint8_t>* cached_gfx = nullptr;
  const std::vector<uint8_t>* cached_blockset = nullptr;
  auto it = tileset_cache_.find(key);
  if (it != tileset_cache_.end() && it->second.sheet_revisions != revisions) {
    // An unsaved Graphics editor edit changed one of the key's sheets since
    // this entry was built; drop it so the map re-reads the store.
    tileset_cache_.erase(it);
    it = tileset_cache_.end();
  }
  if (it != tileset_cache_.end()) {
    cached_gfx = &it->second.current_gfx;
    if (it->second.tiles16_fingerprint == fingerprint &&
        !it->second.tile16_blockset.empty()) {
      cached_blockset = &it->second.tile16_blockset;
    }
  }

  RETURN_IF_ERROR(map.BuildMapWithCache(
      static_cast<int>(world_defs.size()), game_state_, world_type, world_defs,
      GetMapTiles(world_type), cached_gfx, cached_blockset));

  if (it == tileset_cache_.end()) {
    while (tileset_cache_.size() >= kMaxCachedTilesets) {
      auto oldest = tileset_cache_.begin();
      for (auto e = tileset_cache_.begin(); e != tileset_cache_.end(); ++e) {
        if (e->second.last_use < oldest->second.last_use) {
          oldest = e;
        }
      }
      tileset_cache_.erase(oldest);
    }
    it = tileset_cache_.emplace(key, TilesetCacheEntry{}).first;
    it->second.current_gfx = map.current_graphics();
    it->second.sheet_revisions = revisions;
  }
  if (cached_blockset == nullptr) {
    it->second.tile16_blockset = map.current_tile16_blockset();
    it->second.tiles16_fingerprint = fingerprint;
  }
  it->second.last_use = ++tileset_cache_clock_;
  return absl::OkStatus();
}

Overworld::TilesetCacheKey Overworld::MakeTilesetCacheKey(
    int map_index, const OverworldMap& map) const {
  uint8_t window_tag = 0xFF;
  const OverworldTilesetKey tileset_key = map.tileset_key();
  if (game_data_ != nullptr) {
    if (const auto w = game_data_->OverworldMapWindowWorld(map_index)) {
      if (game_data_->gfx_sheet_window.has_value()) {
        const auto& win = *game_data_->gfx_sheet_window;
        if (std::any_of(tileset_key.begin(), tileset_key.end(),
                        [&](uint8_t s) { return win.ContainsSheet(s); })) {
          window_tag = static_cast<uint8_t>(*w);
        }
      } else if (std::any_of(
                     tileset_key.begin(), tileset_key.end(), [&](uint8_t s) {
                       return game_data_->HasSourceWorldSheetForWorld(s, *w);
                     })) {
        window_tag = static_cast<uint8_t>(*w);
      }
    }
  }
  const int map_world = WorldForOverworldMap(map_index);
  const uint8_t tile16_bank_tag =
      HasDedicatedWorldTile16(map_world) ? static_cast<uint8_t>(map_world) : 0u;
  return {tileset_key, map.explicit_zero_bg_mask(), window_tag,
          tile16_bank_tag};
}

Overworld::TilesetRevisions Overworld::SheetRevisionsForKey(
    const TilesetCacheKey& key) const {
  TilesetRevisions revisions{};
  if (game_data_ == nullptr) {
    return revisions;
  }
  const auto& sheets = std::get<0>(key);
  const uint8_t mask = std::get<1>(key);
  const uint8_t window_tag = std::get<2>(key);
  const std::optional<GfxSheetWindowWorld> world =
      window_tag < kGfxSheetWindowMaxWorlds
          ? std::optional<GfxSheetWindowWorld>(
                static_cast<GfxSheetWindowWorld>(window_tag))
          : std::nullopt;
  for (size_t i = 0; i < sheets.size(); ++i) {
    if (sheets[i] != 0 || (i < 8 && (mask & (1U << i)) != 0)) {
      revisions[i] = game_data_->GraphicsSheetRevision(sheets[i], world);
    }
  }
  return revisions;
}

void Overworld::InvalidateTilesetCacheForSheet(int sheet) {
  for (auto it = tileset_cache_.begin(); it != tileset_cache_.end();) {
    const auto& key = it->first;
    const auto& sheets = std::get<0>(key);
    const uint8_t mask = std::get<1>(key);
    if ((sheet == 0 && mask != 0) ||
        (sheet != 0 &&
         std::find(sheets.begin(), sheets.end(), static_cast<uint8_t>(sheet)) !=
             sheets.end())) {
      it = tileset_cache_.erase(it);
    } else {
      ++it;
    }
  }
}

void Overworld::SetGraphicsPreview(OverworldGraphicsPreview preview) {
  graphics_preview_ = std::move(preview);
  for (int i = 0; i < static_cast<int>(overworld_maps_.size()); ++i) {
    SyncAreaProperties(i);
  }
}

absl::Status Overworld::ValidateDisplayPages(
    const OverworldGraphicsDisplayOverrides& overrides) const {
  for (const auto& [parent, area] : overrides) {
    for (const auto& [page, rules] : area.physical_pages) {
      if (page < 0 || page >= materialized_map_count() ||
          overworld_maps_[page].parent() != parent ||
          (page != parent && overrides.contains(page))) {
        return absl::FailedPreconditionError(absl::StrFormat(
            "Physical display page 0x%02X does not resolve to parent 0x%02X",
            page, parent));
      }
      const auto definitions = Tiles16ForMap(page);
      RETURN_IF_ERROR(ValidateDisplaySources(rules, definitions, page));
    }
  }
  return absl::OkStatus();
}

absl::Status Overworld::SetGraphicsDisplayOverrides(
    OverworldGraphicsDisplayOverrides overrides) {
  // Editor preview metadata may arrive before the ROM. Load validates it
  // once the page geometry and effective definitions are available.
  if (is_loaded_) {
    RETURN_IF_ERROR(ValidateDisplayPages(overrides));
  }
  graphics_display_overrides_ = std::move(overrides);
  for (int i = 0; i < static_cast<int>(overworld_maps_.size()); ++i) {
    SyncAreaProperties(i);
  }
  return absl::OkStatus();
}

void Overworld::SyncAreaProperties(int map_index) {
  if (map_index < 0 ||
      static_cast<size_t>(map_index) >= overworld_maps_.size()) {
    return;
  }
  auto& map = overworld_maps_[map_index];
  const int parent = map.parent();
  auto preview = graphics_preview_.find(map_index);
  if (preview == graphics_preview_.end()) {
    preview = graphics_preview_.find(parent);
  }
  map.SetGraphicsPreview(preview == graphics_preview_.end()
                             ? AreaGraphicsPreview{}
                             : preview->second);
  auto display_override = graphics_display_overrides_.find(map_index);
  if (display_override == graphics_display_overrides_.end()) {
    display_override = graphics_display_overrides_.find(parent);
  }
  map.SetGraphicsDisplayOverride(
      display_override == graphics_display_overrides_.end()
          ? AreaGraphicsDisplayOverride{}
          : display_override->second.ForPage(map_index));
  if (parent == map_index || parent < 0 ||
      static_cast<size_t>(parent) >= overworld_maps_.size()) {
    map.ClearInheritedAreaProperties();
    return;
  }
  map.InheritAreaProperties(overworld_maps_[parent]);
}

Overworld::SubscreenOverlayLayer Overworld::SubscreenBinding(
    int map_index) const {
  SubscreenOverlayLayer layer;
  const auto* map = overworld_map(map_index);
  if (!map)
    return layer;
  layer.overlay_id = map->render_subscreen_overlay();
  const auto* header = oosv_header_ptr();
  layer.background = ResolveSubscreenLayerIsBackground(
      layer.overlay_id, map->subscreen_layer_placement(), header);
  const auto* entry = header ? header->FindEntry(layer.overlay_id) : nullptr;
  if (!entry || !entry->populated || layer.background)
    return layer;
  layer.additive = header->profiles_active() && entry->profile.is_populated() &&
                   entry->profile.cgadsub == 0x32;
  if (descriptor_layout_.presence != rom::LyraLayoutPresence::kValid)
    return layer;
  // Resident Cove fog uses $80 characters and color. Lyra sunbeams reuse
  // the $10 forest mask without changing the host's own graphics slots.
  const bool cove = map_index == 0x81 || map_index == 0x82 ||
                    map_index == 0x89 || map_index == 0x8A;
  if (cove && map->parent() == 0x81 && layer.overlay_id == 0x97)
    layer.graphics_source = 0x80;
  else if (layer.overlay_id == 0x91 && map->parent() >= 0xA2 &&
           map->parent() <= 0xA5)
    layer.graphics_source = 0x10;
  return layer;
}

std::vector<uint8_t> Overworld::SubscreenOverlayLayer::AdditivePixels(
    const OverworldMap& host, const OverworldMap& source) const {
  const auto& terrain = host.bitmap_data();
  const auto& base = host.current_palette();
  const auto& light = source.current_palette();
  std::vector<uint8_t> rgba(pixels.size() * 4, 0);
  for (size_t i = 0; i < pixels.size() && i < terrain.size(); ++i) {
    const auto mask = pixels[i];
    if (!mask || mask >= light.size() || terrain[i] >= base.size())
      continue;
    const auto a = base[terrain[i]].rgb();
    const auto b = light[mask].rgb();
    rgba[i * 4] = std::min(255, int(a.x) + int(b.x));
    rgba[i * 4 + 1] = std::min(255, int(a.y) + int(b.y));
    rgba[i * 4 + 2] = std::min(255, int(a.z) + int(b.z));
    rgba[i * 4 + 3] = 255;
  }
  return rgba;
}

absl::StatusOr<Overworld::SubscreenOverlayLayer>
Overworld::BuildSubscreenOverlayLayer(int map_index) {
  if (map_index < 0 || map_index >= materialized_map_count()) {
    return absl::InvalidArgumentError("Invalid map index");
  }
  RETURN_IF_ERROR(EnsureMapBuilt(map_index));
  if (!oosv_inspected_ && rom_ != nullptr) {
    ASSIGN_OR_RETURN(oosv_header_, InspectOosvHeader(*rom_));
    oosv_inspected_ = true;
  }
  const auto& map = overworld_maps_[map_index];
  auto layer = SubscreenBinding(map_index);

  // OOSV v1 relocated overlay streams (Bank $5D:E000+): when present and
  // populated for this overlay ID, decode Map32 High/Low directly from OOSV
  // rather than reading playable special-world map tiles. This also allows a
  // reclaimed playable screen (e.g. $94) to render relocated overlay $94.
  if (rom_ != nullptr && oosv_header_.has_value()) {
    if (const auto* oosv_entry = oosv_header_->FindEntry(layer.overlay_id)) {
      ASSIGN_OR_RETURN(const auto tile32_grid,
                       DecodeOosvOverlayTile32(*rom_, *oosv_entry));
      OverworldBlockset overlay_blockset(32, std::vector<uint16_t>(32, 0));
      for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
          const uint16_t tpos = tile32_grid[static_cast<size_t>(y * 16 + x)];
          if (tpos < tiles32_unique_.size()) {
            const auto& t32 = tiles32_unique_[tpos];
            overlay_blockset[x * 2][y * 2] = t32.tile0_;
            overlay_blockset[x * 2 + 1][y * 2] = t32.tile1_;
            overlay_blockset[x * 2][y * 2 + 1] = t32.tile2_;
            overlay_blockset[x * 2 + 1][y * 2 + 1] = t32.tile3_;
          }
        }
      }
      layer.overlay_screen = static_cast<int>(layer.overlay_id);
      if (layer.graphics_source >= 0)
        RETURN_IF_ERROR(EnsureMapBuilt(layer.graphics_source));
      const auto& source = layer.graphics_source < 0
                               ? map
                               : overworld_maps_[layer.graphics_source];
      RETURN_IF_ERROR(source.BuildSubscreenOverlayLayer(
          overlay_blockset, 0, layer.background, &layer.pixels));
      return layer;
    }
  }

  // Legacy / vanilla fallback: read overlay tiles from the special-world screen.
  const int screen = SubscreenOverlayScreen(layer.overlay_id);
  if (screen < 0 || screen >= materialized_map_count() || screen == map_index) {
    return layer;
  }
  layer.overlay_screen = screen;
  layer.background = map.effective_subscreen_is_background();
  RETURN_IF_ERROR(
      map.BuildSubscreenOverlayLayer(GetMapTiles(WorldForOverworldMap(screen)),
                                     screen, layer.background, &layer.pixels));
  return layer;
}

void Overworld::LoadTileTypes() {
  all_tiles_types_.fill(0);
  if (!rom_) {
    return;
  }
  const auto layout = zscream::DetectLayout(*rom_);
  if (layout == zscream::LayoutDialect::kZScreamV5 ||
      layout == zscream::LayoutDialect::kUnknown) {
    // There is no global 512-byte collision table for this dialect. Consumers
    // must request the selected map's resolved sheets; never show vanilla bytes.
    return;
  }
  const size_t offset = version_constants().kOverworldTilesType;
  if (offset > rom_->vector().size() ||
      rom_->vector().size() - offset < all_tiles_types_.size()) {
    return;
  }
  std::copy_n(rom_->vector().begin() + offset, all_tiles_types_.size(),
              all_tiles_types_.begin());
}

absl::StatusOr<std::array<uint8_t, kNumTileTypes>>
Overworld::GetTile8CollisionTypes(int map_id) const {
  if (!rom_) {
    return absl::FailedPreconditionError("No ROM for collision preview");
  }
  if (map_id < 0 || map_id >= inspected_map_count()) {
    return absl::InvalidArgumentError("Invalid map ID for collision preview");
  }
  if (is_lyra_preview()) {
    return absl::FailedPreconditionError(
        "Descriptor collision preview is not supported by this reader");
  }
  const auto layout = zscream::DetectLayout(*rom_);
  if (layout == zscream::LayoutDialect::kUnknown) {
    return absl::FailedPreconditionError(
        "Unknown ZScream collision layout; no vanilla fallback");
  }

  const auto* map = overworld_map(map_id);
  std::array<uint8_t, kNumTileTypes> types{};
  if (layout == zscream::LayoutDialect::kZScreamV5) {
    RETURN_IF_ERROR(zscream::ValidateSheetCollisionTable(*rom_));
    if (!map) {
      return absl::FailedPreconditionError(
          "Map must be loaded before resolving per-sheet collisions");
    }
    zscream::ResolvedSheetIds sheets{};
    for (size_t slot = 0; slot < sheets.size(); ++slot) {
      // Public provenance resolves the same private ResolveStaticGraphics()
      // slots as the display. Slots 0..7 are BG PriorSheets; 8..15 are sprites.
      sheets[slot] =
          map->MainSlotProvenance(static_cast<int>(slot)).effective_sheet;
    }
    ASSIGN_OR_RETURN(types, zscream::ComposeTile8Collisions(*rom_, sheets));
  } else {
    const size_t offset = version_constants().kOverworldTilesType;
    if (offset > rom_->vector().size() ||
        rom_->vector().size() - offset < all_tiles_types_.size()) {
      return absl::OutOfRangeError("Incomplete legacy collision table");
    }
    std::copy_n(rom_->vector().begin() + offset, types.size(), types.begin());
  }

  if (game_data_ && game_data_->gfx_sheet_source.has_value()) {
    if (!map) {
      return absl::FailedPreconditionError(
          "Map must be loaded before composing source-sheet collisions");
    }
    zscream::ResolvedSheetIds sheets{};
    for (size_t slot = 0; slot < sheets.size(); ++slot) {
      sheets[slot] =
          map->MainSlotProvenance(static_cast<int>(slot)).effective_sheet;
    }
    RETURN_IF_ERROR(ApplySourceSheetCollisionOverrides(
        sheets, map->animated_sheet(), *game_data_->gfx_sheet_source, &types));
  }
  return types;
}

absl::Status Overworld::ApplySourceSheetCollisionOverrides(
    const zscream::ResolvedSheetIds& sheets, uint8_t animated_sheet,
    const core::GfxSheetSource& source,
    std::array<uint8_t, kNumTileTypes>* types) {
  if (types == nullptr) {
    return absl::InvalidArgumentError("Collision preview table is required");
  }
  // Capture baseline animated quarters before static slot 7 may overwrite them.
  constexpr size_t kAnimatedBegin = 448;
  constexpr size_t kAnimatedCount = 32;
  std::array<uint8_t, kAnimatedCount> baseline_animated{};
  std::copy_n(types->begin() + static_cast<std::ptrdiff_t>(kAnimatedBegin),
              kAnimatedCount, baseline_animated.begin());

  const auto& source_sheets = source.sheets();
  for (size_t slot = 0; slot < sheets.size(); ++slot) {
    const uint16_t sheet_id = sheets[slot];
    const auto found = source_sheets.find(sheet_id);
    if (found == source_sheets.end() ||
        !found->second.collision_attributes.has_value()) {
      // Absent optional pair preserves old behavior (Sky rows without attrs).
      continue;
    }
    const auto& attrs = *found->second.collision_attributes;
    if (attrs.size() != zscream::kCollisionsPerSheet) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Source sheet $%02X collision_attributes must be %zu bytes", sheet_id,
          zscream::kCollisionsPerSheet));
    }
    std::copy(attrs.begin(), attrs.end(),
              types->begin() + static_cast<std::ptrdiff_t>(
                                   slot * zscream::kCollisionsPerSheet));
  }

  // Active animation owns 448..479 even when static slot 7 has another sheet.
  const auto animated = source_sheets.find(animated_sheet);
  if (animated != source_sheets.end() &&
      animated->second.collision_attributes.has_value()) {
    const auto& attrs = *animated->second.collision_attributes;
    if (attrs.size() != zscream::kCollisionsPerSheet) {
      return absl::FailedPreconditionError(absl::StrFormat(
          "Animated sheet $%02X collision_attributes must be %zu bytes",
          animated_sheet, zscream::kCollisionsPerSheet));
    }
    std::copy_n(attrs.begin(), kAnimatedCount,
                types->begin() + static_cast<std::ptrdiff_t>(kAnimatedBegin));
  } else {
    // Static slot 7 payload never supplies the animated quarters.
    std::copy(baseline_animated.begin(), baseline_animated.end(),
              types->begin() + static_cast<std::ptrdiff_t>(kAnimatedBegin));
  }
  return absl::OkStatus();
}

void Overworld::InvalidateMapCache(int map_index) {
  if (map_index < 0 || map_index >= materialized_map_count()) {
    return;
  }

  // Drop the shared tileset entry for this map's sheet set so the next build
  // re-reads the graphics buffer.
  if (static_cast<size_t>(map_index) < overworld_maps_.size()) {
    const auto& map = overworld_maps_[map_index];
    tileset_cache_.erase(MakeTilesetCacheKey(map_index, map));
  }

  // Also mark the map as needing rebuild
  if (static_cast<size_t>(map_index) < overworld_maps_.size()) {
    overworld_maps_[map_index].SetNotBuilt();
  }
}

void Overworld::InvalidateSiblingMapCaches(int map_index) {
  if (map_index < 0 || map_index >= materialized_map_count()) {
    return;
  }

  auto* map = mutable_overworld_map(map_index);
  if (!map)
    return;

  // Get parent and determine all sibling maps
  int parent_id = map->parent();
  std::vector<int> siblings;

  bool use_v3_sizes = OverworldVersionHelper::SupportsAreaEnum(cached_version_);

  if (use_v3_sizes) {
    // v3: Use area_size enum
    switch (map->area_size()) {
      case AreaSizeEnum::LargeArea:
        siblings = {parent_id, parent_id + 1, parent_id + 8, parent_id + 9};
        break;
      case AreaSizeEnum::WideArea:
        siblings = {parent_id, parent_id + 1};
        break;
      case AreaSizeEnum::TallArea:
        siblings = {parent_id, parent_id + 8};
        break;
      default:
        siblings = {map_index};  // Small area - just this map
        break;
    }
  } else {
    // Vanilla/v1/v2: Use large_map flag
    if (map->is_large_map()) {
      siblings = {parent_id, parent_id + 1, parent_id + 8, parent_id + 9};
    } else {
      siblings = {map_index};  // Small area - just this map
    }
  }

  // Invalidate cache for all siblings
  for (int sibling : siblings) {
    if (sibling >= 0 && sibling < materialized_map_count()) {
      InvalidateMapCache(sibling);
    }
  }
}

absl::Status Overworld::LoadSprites() {
  RETURN_IF_ERROR(LoadSpriteLists());
  return BindNativeSpritePlacements();
}

absl::Status Overworld::LoadSpriteLists() {
  // Table locations and per-state map counts come from the ROM's ASM version:
  // vanilla has 64/144/144 entries; ZSCustomOverworld v3 expands every game
  // state to 160 entries (state 0 then covers the Dark World too).
  const auto layout = GetOverworldSpriteLayout(*rom_);

#ifdef __EMSCRIPTEN__
  // WASM: Sequential loading to avoid Web Worker explosion
  for (int state = 0; state < 3; ++state) {
    RETURN_IF_ERROR(
        LoadSpritesFromMap(layout.tables[state], layout.counts[state], state));
  }
#else
  // Native: Parallel loading for performance
  std::vector<std::future<absl::Status>> futures;
  for (int state = 0; state < 3; ++state) {
    futures.emplace_back(
        std::async(std::launch::async, [this, layout, state]() {
          return LoadSpritesFromMap(layout.tables[state], layout.counts[state],
                                    state);
        }));
  }

  for (auto& future : futures) {
    future.wait();
    RETURN_IF_ERROR(future.get());
  }
#endif
  return absl::OkStatus();
}

absl::Status Overworld::LoadSpritesFromMap(int sprites_per_gamestate_ptr,
                                           int num_maps_per_gamestate,
                                           int game_state) {
  if (!rom_ || game_state < 0 || game_state >= 3 ||
      num_maps_per_gamestate < 0 ||
      num_maps_per_gamestate > kExpandedMapCount ||
      overworld_maps_.size() < static_cast<size_t>(num_maps_per_gamestate)) {
    return absl::FailedPreconditionError(
        "Sprite loading requires initialized maps");
  }
  if (rom::IsNativeSpecialOverworldLayout(descriptor_layout_)) {
    const auto first = rom::LyraLayoutRecord(descriptor_layout_, rom_->data(),
                                             rom_->size(), 16 + game_state, 0);
    if (!first || first->data() - rom_->data() != sprites_per_gamestate_ptr)
      return absl::FailedPreconditionError(
          "Sprite table differs from the loaded native directory");
  }
  std::vector<Sprite> loaded;
  std::array<bool, kExpandedMapCount> loaded_maps{};
  for (int i = 0; i < num_maps_per_gamestate; ++i) {
    if (overworld_maps_[i].parent() != i)
      continue;
    ASSIGN_OR_RETURN(
        auto bytes,
        rom::IsNativeSpecialOverworldLayout(descriptor_layout_)
            ? ReadOverworldSpriteList(*rom_, descriptor_layout_, game_state, i)
            : ReadOverworldSpriteList(*rom_,
                                      sprites_per_gamestate_ptr + i * 2));
    loaded_maps[i] = true;
    const int screen = i % 64;
    for (size_t pos = 0; pos + 1 < bytes.size(); pos += 3) {
      const auto y = bytes[pos];
      const auto x = bytes[pos + 1];
      loaded.emplace_back(*overworld_maps_[i].mutable_current_graphics(),
                          static_cast<uint8_t>(i), bytes[pos + 2], x & 0x3F,
                          y & 0x3F, (x & 0x3F) * 16 + (screen % 8) * 512,
                          (y & 0x3F) * 16 + (screen / 8) * 512);
      loaded.back().set_overworld_coordinate_flags(x, y);
      if (!overworld_maps_[i].current_graphics().empty())
        loaded.back().Draw();
    }
  }
  all_sprites_[game_state] = std::move(loaded);
  sprite_maps_loaded_[game_state] = loaded_maps;
  return absl::OkStatus();
}

absl::Status Overworld::SaveSprites() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kSprites, OverworldLayoutOperation::kSerialize));
  ASSIGN_OR_RETURN(auto plan, PrepareSpriteSave());
  return ApplyOverworldSpriteSave(*rom_, plan);
}

void Overworld::ReResolveLayoutFromRom() {
  if (!rom_ || rom_->size() == 0) {
    resolved_layout_ = OverworldLayout{};
    has_tail_map_expansion_ = false;
    return;
  }
  if (!layout_options_bound_) {
    layout_inspect_options_ = OverworldLayoutOptions::WithProjectRomSettings();
    layout_options_bound_ = true;
  }
  if (game_data_)
    layout_inspect_options_.rom_version = game_data_->version;
  resolved_layout_ = InspectOverworldLayout(*rom_, layout_inspect_options_);
  has_tail_map_expansion_ = resolved_layout_.has_validated_ea_tail();
}

absl::Status Overworld::PreflightLayoutOperation(
    OverworldLayoutDomain domain, OverworldLayoutOperation operation,
    int map_id, int phase) {
  ReResolveLayoutFromRom();
  return resolved_layout_.CheckOperation(domain, operation, map_id, phase);
}

absl::Status Overworld::Save(Rom* rom) {
  if (rom == nullptr) {
    return absl::FailedPreconditionError("No ROM for overworld sprites");
  }
  if (rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
    if (rom != rom_)
      return absl::FailedPreconditionError(
          "Native model belongs to another ROM");
    return SaveNativeTerrain();
  }
  RETURN_IF_ERROR(rom->CheckLayoutWritable());
  rom_ = rom;
  ReResolveLayoutFromRom();
  RETURN_IF_ERROR(resolved_layout_.CheckOperation(
      OverworldLayoutDomain::kTerrainPointers,
      OverworldLayoutOperation::kSerialize, -1, 0));
  RETURN_IF_ERROR(ValidatePrivateNativeTerrainSave());
  ASSIGN_OR_RETURN(auto sprite_plan, PrepareSpriteSave());
  ScopedRomTransaction transaction(*rom_);
  RETURN_IF_ERROR(CreateTile32Tilemap())
  if (expanded_tile16_) {
    RETURN_IF_ERROR(SaveMap16Expanded())
  } else {
    RETURN_IF_ERROR(SaveMap16Tiles())
  }
  if (expanded_tile32_) {
    RETURN_IF_ERROR(SaveMap32Expanded())
  } else {
    RETURN_IF_ERROR(SaveMap32Tiles())
  }
  RETURN_IF_ERROR(SaveOverworldMaps())
  RETURN_IF_ERROR(SaveEntrances())
  RETURN_IF_ERROR(SaveExits())
  RETURN_IF_ERROR(SaveItems())
  RETURN_IF_ERROR(ApplyOverworldSpriteSave(*rom_, sprite_plan))
  RETURN_IF_ERROR(SaveMapOverlays())
  RETURN_IF_ERROR(SaveOverworldTilesType())
  RETURN_IF_ERROR(SaveDiggableTiles())
  RETURN_IF_ERROR(SaveMusic())
  RETURN_IF_ERROR(SaveCustomOverworldData())
  transaction.Commit();
  return absl::OkStatus();
}

absl::Status Overworld::ValidatePrivateNativeTerrainSave() const {
  if (!rom_ || !rom_->has_lyra_private_reservation())
    return absl::OkStatus();
  RETURN_IF_ERROR(rom_->ValidateLyraPrivateReservation());
  if (!MapTilesUnchanged() || AnyTile16BankChanged() ||
      page_tile16_ != loaded_page_tile16_) {
    return absl::FailedPreconditionError(
        "Private Lyra producer reservation refuses changed native terrain "
        "before serialization");
  }
  if (PrivateOverlaySnapshot(overworld_maps_) != private_loaded_overlays_) {
    return absl::FailedPreconditionError(
        "Private Lyra reservation refuses changed overlay model before "
        "serialization");
  }
  return absl::OkStatus();
}

bool Overworld::MapTilesUnchanged() const {
  return loaded_map_tiles_valid_ &&
         map_tiles_.light_world == loaded_map_tiles_.light_world &&
         map_tiles_.dark_world == loaded_map_tiles_.dark_world &&
         map_tiles_.special_world == loaded_map_tiles_.special_world;
}

void Overworld::StageSavedMapTiles() {
  staged_page_tile16_ = page_tile16_;
  staged_map_tiles_ = map_tiles_;
  staged_map_tiles_valid_ = true;
}

void Overworld::StageCommittedDescriptorLayout() {
  // A sprite save can grow table 100 and rewrite its directory count. Read
  // the stored directory back; CommitSavedMapTiles publishes it so later
  // reads of moved tail lists use the grown bound instead of the load-time
  // count.
  auto layout = rom_->InspectLyraLayout();
  if (layout.presence == rom::LyraLayoutPresence::kValid &&
      rom::IsNativeSpecialOverworldLayout(layout))
    staged_descriptor_layout_ = std::move(layout);
}

void Overworld::CommitSavedMapTiles() {
  if (staged_descriptor_layout_) {
    descriptor_layout_ = std::move(*staged_descriptor_layout_);
    staged_descriptor_layout_.reset();
  }
  if (staged_expanded_geometry_) {
    expanded_geometry_baseline_ = std::move(staged_expanded_geometry_);
    staged_expanded_geometry_.reset();
  }
  for (size_t i = 0; i < staged_native_endpoints_.size(); ++i) {
    if (staged_native_endpoints_[i]) {
      native_nonterrain_baseline_[i + 1] =
          std::move(*staged_native_endpoints_[i]);
      staged_native_endpoints_[i].reset();
    }
  }
  if (staged_native_authoring_metadata_) {
    auto draft = *native_authoring_metadata_draft_;
    for (const auto& published :
         staged_native_authoring_metadata_->placements) {
      if (!staged_native_authoring_domains_[published.value.index()])
        continue;
      const auto current =
          std::find_if(draft.placements.begin(), draft.placements.end(),
                       [&](const auto& p) { return p.id == published.id; });
      if (current != draft.placements.end())
        *current = published;
    }
    draft.schema_version =
        std::max(draft.schema_version,
                 staged_native_authoring_metadata_->schema_version);
    native_authoring_metadata_baseline_ = staged_native_authoring_metadata_;
    native_authoring_metadata_draft_ = std::move(draft);
    staged_native_authoring_metadata_.reset();
    staged_native_authoring_domains_ = {};
  }
  if (staged_native_geometry_) {
    native_geometry_baseline_ = std::move(*staged_native_geometry_);
    staged_native_geometry_.reset();
  }
  if (staged_native_items_) {
    if (CaptureNativeItemState() == *staged_native_items_) {
      all_items_.erase(std::remove_if(all_items_.begin(), all_items_.end(),
                                      [](const OverworldItem& item) {
                                        return item.deleted;
                                      }),
                       all_items_.end());
      for (auto& item : all_items_) {
        const int map = static_cast<int>(item.room_map_id_);
        if (map < 0 || map >= materialized_map_count() || item.x_ < 0 ||
            item.x_ >= 4096 || item.y_ < 0 || item.y_ >= 4096) {
          continue;
        }
        const int page =
            (map / 64) * 64 + (item.y_ / 512) * 8 + (item.x_ / 512);
        if (page >= 0 && page < materialized_map_count() &&
            (overworld_maps_[map].parent() != map ||
             overworld_maps_[page].parent() != map)) {
          item.UpdateMapProperties(static_cast<uint16_t>(page), this);
        }
      }
      native_nonterrain_baseline_[3] = CaptureNativeItemState();
    } else {
      native_nonterrain_baseline_[3] = std::move(*staged_native_items_);
    }
    staged_native_items_.reset();
  }
  if (staged_native_sprites_) {
    native_nonterrain_baseline_[4] = std::move(*staged_native_sprites_);
    staged_native_sprites_.reset();
  }
  if (staged_native_properties_) {
    native_nonterrain_baseline_[0] = std::move(*staged_native_properties_);
    staged_native_properties_.reset();
  }
  if (!staged_map_tiles_valid_) {
    return;
  }
  loaded_map_tiles_ = std::move(staged_map_tiles_);
  loaded_map_tiles_valid_ = true;
  loaded_tiles16_ = tiles16_;
  loaded_world1_tiles16_ = world1_tiles16_;
  loaded_world2_tiles16_ = world2_tiles16_;
  if (staged_page_tile16_) {
    loaded_page_tile16_ = std::move(*staged_page_tile16_);
    staged_page_tile16_.reset();
  }
  if (!staged_tiles32_unique_.empty()) {
    tiles32_unique_ = std::move(staged_tiles32_unique_);
    tiles32_list_ = std::move(staged_tiles32_list_);
  }
  if (!staged_tile32_definitions_.empty()) {
    loaded_tile32_definitions_ = std::move(staged_tile32_definitions_);
    loaded_tile32_pages_ = std::move(staged_tile32_pages_);
    loaded_tile32_high_water_ = loaded_tile32_definitions_.size();
  }
  staged_map_tiles_ = OverworldMapTiles{};
  staged_map_tiles_valid_ = false;
}

void Overworld::RollbackSavedMapTiles() {
  staged_page_tile16_.reset();
  staged_expanded_geometry_.reset();
  for (auto& staged : staged_native_endpoints_)
    staged.reset();
  staged_native_authoring_metadata_.reset();
  staged_native_authoring_domains_ = {};
  staged_native_geometry_.reset();
  staged_native_items_.reset();
  staged_native_sprites_.reset();
  staged_descriptor_layout_.reset();
  staged_native_properties_.reset();
  staged_map_tiles_ = OverworldMapTiles{};
  staged_map_tiles_valid_ = false;
  staged_tiles32_unique_.clear();
  staged_tiles32_list_.clear();
  staged_tile32_definitions_.clear();
  staged_tile32_pages_.clear();
}

absl::Status Overworld::SaveOverworldMaps() {
  RETURN_IF_ERROR(ValidatePrivateNativeTerrainSave());
  if (rom_ && rom_->has_lyra_private_reservation())
    return absl::OkStatus();
  ReResolveLayoutFromRom();
  RETURN_IF_ERROR(resolved_layout_.CheckOperation(
      OverworldLayoutDomain::kTerrainPointers,
      OverworldLayoutOperation::kSerialize, -1, 0));
  util::logf("Saving Overworld Maps");

  // Retail has hand-tuned transitions and special-world loading sizes.
  // Do not regenerate those tables for a paint-only save. Size changes
  // also update the parent/screen table eagerly, so compare the secondary
  // size table written only by SaveLargeMaps as well.
  const auto save_geometry = [this]() -> absl::Status {
    if (cached_version_ != OverworldVersion::kVanilla ||
        overworld_maps_.size() < kNumMapsPerWorld ||
        rom_->size() < kOverworldMapSizeHighByte + kNumMapsPerWorld)
      return SaveLargeMaps();
    for (int i = 0; i < kNumMapsPerWorld; ++i) {
      const bool large = overworld_maps_[i].is_large_map();
      if ((*rom_)[kOverworldMapParentId + i] != overworld_maps_[i].parent() ||
          (*rom_)[kOverworldMapSize + i] != (large ? 0x20 : 0x00) ||
          (*rom_)[kOverworldMapSizeHighByte + i] != (large ? 0x03 : 0x01))
        return SaveLargeMaps();
    }
    return absl::OkStatus();
  };

  if (MapTilesUnchanged()) {
    util::logf("Overworld tiles unchanged; preserving compressed map pointers");
    RETURN_IF_ERROR(save_geometry());
    StageSavedMapTiles();
    return absl::OkStatus();
  }

  if (tiles32_list_.size() < NumberOfMap32) {
    RETURN_IF_ERROR(CreateTile32Tilemap())
  }

  const int map_count = resolved_layout_.materialized_model_slots;
  if (tiles32_list_.size() < static_cast<size_t>(map_count) * 256) {
    return absl::FailedPreconditionError(
        "Overworld terrain model is incomplete");
  }
  std::vector<OverworldTerrainPage> pages(map_count);
  for (int map = 0; map < map_count; ++map) {
    std::copy_n(tiles32_list_.begin() + map * 256, 256, pages[map].begin());
  }
  OverworldTerrainStorage storage;
  storage.high_table_pc = resolved_layout_.terrain_high_table_pc.value;
  storage.low_table_pc = resolved_layout_.terrain_low_table_pc.value;
  storage.map_count = map_count;
  storage.stream_regions = {
      {kOverworldCompressedMapPos, 0x5FE70, "overworld bank0B streams"},
      {0x60000, 0x6411F, "overworld bank0C streams"}};
  if (rom_->size() >= kOverworldCompressedOverflowPos) {
    storage.stream_regions.push_back({kOverworldMapDataOverflow,
                                      kOverworldCompressedOverflowPos,
                                      "overworld overflow streams"});
  }
  ASSIGN_OR_RETURN(auto plan, PlanOverworldTerrainSave(*rom_, storage, pages));
  ScopedRomTransaction transaction(*rom_);
  RETURN_IF_ERROR(ApplyOverworldTerrainSave(*rom_, plan));
  RETURN_IF_ERROR(save_geometry());
  StageSavedMapTiles();
  transaction.Commit();
  return absl::OkStatus();
}

std::vector<std::pair<uint32_t, uint32_t>> Overworld::GetProjectedWriteRanges()
    const {
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  if (rom::IsNativeSpecialOverworldLayout(resolved_layout_.lyra_layout)) {
    if (core::FeatureFlags::get().overworld.kSaveOverworldMaps) {
      ranges = {{0x1794D, 0x1794D + 160 * 3},
                {0x17B2D, 0x17B2D + 160 * 3},
                {0x14701C, 0x147020}};
      const auto& entries = resolved_layout_.lyra_layout.entries;
      for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        if (e.id == 20 || e.id == 21 || (e.id >= 210 && e.id <= 213) ||
            (e.id >= 400 && e.id <= 404) ||
            (e.id == rom::kNativePageTile16TableId &&
             rom_->experimental_page_tile16())) {
          ranges.emplace_back(e.pc_address, e.pc_address + e.count * e.stride);
          ranges.emplace_back(0x147020 + i * 16 + 12, 0x147020 + i * 16 + 16);
        }
      }
    }
    const auto& flags = core::FeatureFlags::get().overworld;
    const auto endpoints = PrepareNativeEndpointSave(
        flags.kSaveOverworldEntrances, flags.kSaveOverworldExits);
    const auto properties =
        flags.kSaveOverworldProperties
            ? PrepareNativePropertySave()
            : absl::StatusOr<std::vector<rom::NativeOverworldPropertyEdit>>(
                  std::vector<rom::NativeOverworldPropertyEdit>{});
    const auto sprites =
        flags.kSaveOverworldSprites
            ? PrepareNativeSpriteSave()
            : absl::StatusOr<std::vector<rom::NativeOverworldSpriteEdit>>(
                  std::vector<rom::NativeOverworldSpriteEdit>{});
    const auto items = flags.kSaveOverworldItems
                           ? PrepareNativeItemSave()
                           : absl::StatusOr<rom::NativeOverworldItemEdits>(
                                 rom::NativeOverworldItemEdits{});
    std::optional<rom::NativeOverworldAuthoringMetadata> baseline_meta;
    std::optional<rom::NativeOverworldAuthoringMetadata> publish_meta;
    const rom::NativeOverworldAuthoringMetadata* baseline_ptr = nullptr;
    const rom::NativeOverworldAuthoringMetadata* publish_ptr = nullptr;
    if (properties.ok() && sprites.ok() &&
        resolved_layout_.lyra_layout.has_authoring_metadata &&
        (flags.kSaveOverworldSprites || flags.kSaveOverworldEntrances ||
         flags.kSaveOverworldExits)) {
      auto proposed = ProposeNativeAuthoringMetadataForSave(
          flags.kSaveOverworldSprites, flags.kSaveOverworldEntrances,
          flags.kSaveOverworldExits);
      if (native_authoring_metadata_baseline_ && proposed.ok()) {
        baseline_meta = native_authoring_metadata_baseline_;
        publish_meta = std::move(*proposed);
        baseline_ptr = &*baseline_meta;
        publish_ptr = &*publish_meta;
      }
    }
    auto palettes =
        game_data_
            ? PrepareNativeOverworldPaletteSave(
                  *rom_, *game_data_, core::FeatureFlags::get().kSaveGfxGroups,
                  core::FeatureFlags::get().kSaveAllPalettes ||
                      core::FeatureFlags::get().dungeon.kSavePalettes)
            : absl::StatusOr<rom::NativeOverworldPaletteEdits>(
                  rom::NativeOverworldPaletteEdits{});
    if (properties.ok() && sprites.ok() && items.ok() && palettes.ok() &&
        endpoints.ok()) {
      const auto* items_ptr = flags.kSaveOverworldItems ? &*items : nullptr;
      const auto candidate = rom::SealNativeOverworldTerrain(
          rom_->vector(), rom_->vector(), *properties, *sprites, baseline_ptr,
          publish_ptr, &*palettes, &*endpoints, nullptr,
          rom_->experimental_page_tile16(), items_ptr);
      if (candidate.ok()) {
        for (size_t pc = 0; pc < candidate->size();) {
          if ((*candidate)[pc] == rom_->vector()[pc]) {
            ++pc;
            continue;
          }
          const size_t begin = pc++;
          while (pc < candidate->size() &&
                 (*candidate)[pc] != rom_->vector()[pc])
            ++pc;
          ranges.emplace_back(begin, pc);
        }
      }
    }
    return ranges;
  }

  // 1) Map32 Tiles (4 quadrants)
  uint32_t map32address[4] = {
      version_constants().kMap32TileTL, version_constants().kMap32TileTR,
      version_constants().kMap32TileBL, version_constants().kMap32TileBR};
  int map32_len = 0x33F0;  // Vanilla length

  // Mirror AssembleMap32Tiles() logic: if expanded tile32 is present, the three
  // non-TL quadrants are relocated and the logical length changes.
  if (expanded_tile32_) {
    map32address[1] = resolved_layout_.tile32_pcs[1].value;
    map32address[2] = resolved_layout_.tile32_pcs[2].value;
    map32address[3] = resolved_layout_.tile32_pcs[3].value;
    map32_len = kMap32TileCountExpanded;
  }

  for (int i = 0; i < 4; ++i) {
    if (map32address[i] > 0) {  // Valid address
      ranges.emplace_back(map32address[i], map32address[i] + map32_len);
    }
  }

  // 2) Map16 Tiles
  int map16_addr = kMap16Tiles;
  int map16_len = kNumTile16Individual * 8;  // Vanilla: 4096 * 8 = 32KB
  if (expanded_tile16_) {
    map16_addr = resolved_layout_.tile16_pc.value;
    map16_len = NumberOfMap16Ex * 8;
  }
  ranges.emplace_back(map16_addr, map16_addr + map16_len);
  if (oost_header_.has_value()) {
    for (const auto& span : oost_header_->World1PcSpans()) {
      ranges.emplace_back(span.first, span.second);
    }
    for (const auto& span : oost_header_->World2PcSpans()) {
      ranges.emplace_back(span.first, span.second);
    }
  }

  // 3) Overworld map compressed pointer tables + data regions.
  // SaveOverworldMaps() writes two 3-byte pointer tables for all maps, plus the
  // compressed data itself. This is a conservative superset of the possible
  // write footprint.
  constexpr uint32_t kCompressedBank0bEnd = 0x5FE70;
  constexpr uint32_t kCompressedBank0cStart = 0x60000;
  constexpr uint32_t kCompressedBank0cEnd = 0x6411F;

  const uint32_t ptr_low = version_constants().kCompressedAllMap32PointersLow;
  const uint32_t ptr_high = version_constants().kCompressedAllMap32PointersHigh;
  ranges.emplace_back(ptr_low, ptr_low + (3 * kNumOverworldMaps));
  ranges.emplace_back(ptr_high, ptr_high + (3 * kNumOverworldMaps));

  ranges.emplace_back(kOverworldCompressedMapPos,
                      kCompressedBank0bEnd);                          // Bank 0B
  ranges.emplace_back(kCompressedBank0cStart, kCompressedBank0cEnd);  // Bank 0C
  if (rom_ && rom_->size() >= kOverworldCompressedOverflowPos) {
    ranges.emplace_back(kOverworldMapDataOverflow,
                        kOverworldCompressedOverflowPos);
  }

  return ranges;
}

absl::Status Overworld::SaveLargeMaps() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kGeometry, OverworldLayoutOperation::kSerialize));
  util::logf("Saving Large Maps");

  // Check if this is a v3+ ROM to use expanded transition system
  bool use_expanded_transitions =
      OverworldVersionHelper::SupportsAreaEnum(cached_version_);

  if (use_expanded_transitions) {
    // Use new v3+ complex transition system with neighbor awareness
    return SaveLargeMapsExpanded();
  }

  // Original vanilla/v2 logic preserved
  std::vector<uint8_t> checked_map;

  for (int i = 0; i < kNumMapsPerWorld; ++i) {
    int y_pos = i / 8;
    int x_pos = i % 8;
    int parent_y_pos = overworld_maps_[i].parent() / 8;
    int parent_x_pos = overworld_maps_[i].parent() % 8;

    // Always write the map parent since it should not matter
    RETURN_IF_ERROR(rom()->WriteByte(kOverworldMapParentId + i,
                                     overworld_maps_[i].parent()))

    if (std::find(checked_map.begin(), checked_map.end(), i) !=
        checked_map.end()) {
      continue;
    }

    // If it's large then save parent pos *
    // 0x200 otherwise pos * 0x200
    if (overworld_maps_[i].is_large_map()) {
      const uint8_t large_map_offsets[] = {0, 1, 8, 9};
      for (const auto& offset : large_map_offsets) {
        // Check 1
        RETURN_IF_ERROR(rom()->WriteByte(kOverworldMapSize + i + offset, 0x20));
        // Check 2
        RETURN_IF_ERROR(
            rom()->WriteByte(kOverworldMapSizeHighByte + i + offset, 0x03));
        // Check 3
        RETURN_IF_ERROR(
            rom()->WriteByte(kOverworldScreenSize + i + offset, 0x00));
        RETURN_IF_ERROR(
            rom()->WriteByte(kOverworldScreenSize + i + offset + 64, 0x00));
        // Check 4
        RETURN_IF_ERROR(rom()->WriteByte(
            kOverworldScreenSizeForLoading + i + offset, 0x04));
        RETURN_IF_ERROR(rom()->WriteByte(
            kOverworldScreenSizeForLoading + i + offset + kDarkWorldMapIdStart,
            0x04));
        RETURN_IF_ERROR(rom()->WriteByte(kOverworldScreenSizeForLoading + i +
                                             offset + kSpecialWorldMapIdStart,
                                         0x04));
      }

      // Check 5 and 6 - transition targets
      RETURN_IF_ERROR(
          rom()->WriteShort(kTransitionTargetNorth + (i * 2),
                            (uint16_t)((parent_y_pos * 0x200) - 0xE0)));
      RETURN_IF_ERROR(
          rom()->WriteShort(kTransitionTargetWest + (i * 2),
                            (uint16_t)((parent_x_pos * 0x200) - 0x100)));

      RETURN_IF_ERROR(
          rom()->WriteShort(kTransitionTargetNorth + (i * 2) + 2,
                            (uint16_t)((parent_y_pos * 0x200) - 0xE0)));
      RETURN_IF_ERROR(
          rom()->WriteShort(kTransitionTargetWest + (i * 2) + 2,
                            (uint16_t)((parent_x_pos * 0x200) - 0x100)));

      RETURN_IF_ERROR(
          rom()->WriteShort(kTransitionTargetNorth + (i * 2) + 16,
                            (uint16_t)((parent_y_pos * 0x200) - 0xE0)));
      RETURN_IF_ERROR(
          rom()->WriteShort(kTransitionTargetWest + (i * 2) + 16,
                            (uint16_t)((parent_x_pos * 0x200) - 0x100)));

      RETURN_IF_ERROR(
          rom()->WriteShort(kTransitionTargetNorth + (i * 2) + 18,
                            (uint16_t)((parent_y_pos * 0x200) - 0xE0)));
      RETURN_IF_ERROR(
          rom()->WriteShort(kTransitionTargetWest + (i * 2) + 18,
                            (uint16_t)((parent_x_pos * 0x200) - 0x100)));

      // Check 7 and 8 - transition positions
      RETURN_IF_ERROR(rom()->WriteShort(kOverworldTransitionPositionX + (i * 2),
                                        (parent_x_pos * 0x200)));
      RETURN_IF_ERROR(rom()->WriteShort(kOverworldTransitionPositionY + (i * 2),
                                        (parent_y_pos * 0x200)));

      RETURN_IF_ERROR(
          rom()->WriteShort(kOverworldTransitionPositionX + (i * 2) + 02,
                            (parent_x_pos * 0x200)));
      RETURN_IF_ERROR(
          rom()->WriteShort(kOverworldTransitionPositionY + (i * 2) + 02,
                            (parent_y_pos * 0x200)));

      RETURN_IF_ERROR(
          rom()->WriteShort(kOverworldTransitionPositionX + (i * 2) + 16,
                            (parent_x_pos * 0x200)));
      RETURN_IF_ERROR(
          rom()->WriteShort(kOverworldTransitionPositionY + (i * 2) + 16,
                            (parent_y_pos * 0x200)));

      RETURN_IF_ERROR(
          rom()->WriteShort(kOverworldTransitionPositionX + (i * 2) + 18,
                            (parent_x_pos * 0x200)));
      RETURN_IF_ERROR(
          rom()->WriteShort(kOverworldTransitionPositionY + (i * 2) + 18,
                            (parent_y_pos * 0x200)));

      // Check 9 - simple vanilla large area transitions
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen1 + (i * 2) + 00, 0x0060));
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen1 + (i * 2) + 02, 0x0060));

      // If parentX == 0 then lower submaps == 0x0060 too
      if (parent_x_pos == 0) {
        RETURN_IF_ERROR(rom()->WriteShort(
            kOverworldScreenTileMapChangeByScreen1 + (i * 2) + 16, 0x0060));
        RETURN_IF_ERROR(rom()->WriteShort(
            kOverworldScreenTileMapChangeByScreen1 + (i * 2) + 18, 0x0060));
      } else {
        // Otherwise lower submaps == 0x1060
        RETURN_IF_ERROR(rom()->WriteShort(
            kOverworldScreenTileMapChangeByScreen1 + (i * 2) + 16, 0x1060));
        RETURN_IF_ERROR(rom()->WriteShort(
            kOverworldScreenTileMapChangeByScreen1 + (i * 2) + 18, 0x1060));

        // If the area to the left is a large map, we don't need to add an
        // offset to it. otherwise leave it the same. Just to make sure where
        // don't try to read outside of the array.
        if ((i - 1) >= 0) {
          // If the area to the left is a large area.
          if (overworld_maps_[i - 1].is_large_map()) {
            // If the area to the left is the bottom right of a large area.
            if (overworld_maps_[i - 1].large_index() == 1) {
              RETURN_IF_ERROR(rom()->WriteShort(
                  kOverworldScreenTileMapChangeByScreen1 + (i * 2) + 16,
                  0x0060));
            }
          }
        }
      }

      // Always 0x0080
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen2 + (i * 2) + 00, 0x0080));
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen2 + (i * 2) + 2, 0x0080));
      // Lower always 0x1080
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen2 + (i * 2) + 16, 0x1080));
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen2 + (i * 2) + 18, 0x1080));

      // If the area to the right is a large map, we don't need to add an offset
      // to it. otherwise leave it the same. Just to make sure where don't try
      // to read outside of the array.
      if ((i + 2) < 64) {
        // If the area to the right is a large area.
        if (overworld_maps_[i + 2].is_large_map()) {
          // If the area to the right is the top left of a large area.
          if (overworld_maps_[i + 2].large_index() == 0) {
            RETURN_IF_ERROR(rom()->WriteShort(
                kOverworldScreenTileMapChangeByScreen2 + (i * 2) + 18, 0x0080));
          }
        }
      }

      // Always 0x1800
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen3 + (i * 2), 0x1800));
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen3 + (i * 2) + 16, 0x1800));
      // Right side is always 0x1840
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen3 + (i * 2) + 2, 0x1840));
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen3 + (i * 2) + 18, 0x1840));

      // If the area above is a large map, we don't need to add an offset to it.
      // otherwise leave it the same.
      // Just to make sure where don't try to read outside of the array.
      if (i - 8 >= 0) {
        // If the area just above us is a large area.
        if (overworld_maps_[i - 8].is_large_map()) {
          // If the area just above us is the bottom left of a large area.
          if (overworld_maps_[i - 8].large_index() == 2) {
            RETURN_IF_ERROR(rom()->WriteShort(
                kOverworldScreenTileMapChangeByScreen3 + (i * 2) + 02, 0x1800));
          }
        }
      }

      // Always 0x2000
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen4 + (i * 2) + 00, 0x2000));
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen4 + (i * 2) + 16, 0x2000));
      // Right side always 0x2040
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen4 + (i * 2) + 2, 0x2040));
      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen4 + (i * 2) + 18, 0x2040));

      // If the area below is a large map, we don't need to add an offset to it.
      // otherwise leave it the same.
      // Just to make sure where don't try to read outside of the array.
      if (i + 16 < 64) {
        // If the area just below us is a large area.
        if (overworld_maps_[i + 16].is_large_map()) {
          // If the area just below us is the top left of a large area.
          if (overworld_maps_[i + 16].large_index() == 0) {
            RETURN_IF_ERROR(rom()->WriteShort(
                kOverworldScreenTileMapChangeByScreen4 + (i * 2) + 18, 0x2000));
          }
        }
      }

      checked_map.emplace_back(i);
      checked_map.emplace_back((i + 1));
      checked_map.emplace_back((i + 8));
      checked_map.emplace_back((i + 9));

    } else {
      RETURN_IF_ERROR(rom()->WriteByte(kOverworldMapSize + i, 0x00));
      RETURN_IF_ERROR(rom()->WriteByte(kOverworldMapSizeHighByte + i, 0x01));

      RETURN_IF_ERROR(rom()->WriteByte(kOverworldScreenSize + i, 0x01));
      RETURN_IF_ERROR(rom()->WriteByte(kOverworldScreenSize + i + 64, 0x01));

      RETURN_IF_ERROR(
          rom()->WriteByte(kOverworldScreenSizeForLoading + i, 0x02));
      RETURN_IF_ERROR(rom()->WriteByte(
          kOverworldScreenSizeForLoading + i + kDarkWorldMapIdStart, 0x02));
      RETURN_IF_ERROR(rom()->WriteByte(
          kOverworldScreenSizeForLoading + i + kSpecialWorldMapIdStart, 0x02));

      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen1 + (i * 2), 0x0060));

      // If the area to the left is a large map, we don't need to add an offset
      // to it. otherwise leave it the same.
      // Just to make sure where don't try to read outside of the array.
      if (i - 1 >= 0 && parent_x_pos != 0) {
        if (overworld_maps_[i - 1].is_large_map()) {
          if (overworld_maps_[i - 1].large_index() == 3) {
            RETURN_IF_ERROR(rom()->WriteShort(
                kOverworldScreenTileMapChangeByScreen1 + (i * 2), 0xF060));
          }
        }
      }

      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen2 + (i * 2), 0x0040));

      if (i + 1 < 64 && parent_x_pos != 7) {
        if (overworld_maps_[i + 1].is_large_map()) {
          if (overworld_maps_[i + 1].large_index() == 2) {
            RETURN_IF_ERROR(rom()->WriteShort(
                kOverworldScreenTileMapChangeByScreen2 + (i * 2), 0xF040));
          }
        }
      }

      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen3 + (i * 2), 0x1800));

      // If the area above is a large map, we don't need to add an offset to it.
      // otherwise leave it the same.
      // Just to make sure where don't try to read outside of the array.
      if (i - 8 >= 0) {
        // If the area just above us is a large area.
        if (overworld_maps_[i - 8].is_large_map()) {
          // If we are under the bottom right of the large area.
          if (overworld_maps_[i - 8].large_index() == 3) {
            RETURN_IF_ERROR(rom()->WriteShort(
                kOverworldScreenTileMapChangeByScreen3 + (i * 2), 0x17C0));
          }
        }
      }

      RETURN_IF_ERROR(rom()->WriteShort(
          kOverworldScreenTileMapChangeByScreen4 + (i * 2), 0x1000));

      // If the area below is a large map, we don't need to add an offset to it.
      // otherwise leave it the same.
      // Just to make sure where don't try to read outside of the array.
      if (i + 8 < 64) {
        // If the area just below us is a large area.
        if (overworld_maps_[i + 8].is_large_map()) {
          // If we are on top of the top right of the large area.
          if (overworld_maps_[i + 8].large_index() == 1) {
            RETURN_IF_ERROR(rom()->WriteShort(
                kOverworldScreenTileMapChangeByScreen4 + (i * 2), 0x0FC0));
          }
        }
      }

      RETURN_IF_ERROR(rom()->WriteShort(kTransitionTargetNorth + (i * 2),
                                        (uint16_t)((y_pos * 0x200) - 0xE0)));
      RETURN_IF_ERROR(rom()->WriteShort(kTransitionTargetWest + (i * 2),
                                        (uint16_t)((x_pos * 0x200) - 0x100)));

      RETURN_IF_ERROR(rom()->WriteShort(kOverworldTransitionPositionX + (i * 2),
                                        (x_pos * 0x200)));
      RETURN_IF_ERROR(rom()->WriteShort(kOverworldTransitionPositionY + (i * 2),
                                        (y_pos * 0x200)));

      checked_map.emplace_back(i);
    }
  }

  // The legacy parent and transition tables are 64-entry local tables, but the
  // screen-size bytes are stored per Light/Dark world. The original loop above
  // mirrors Light World sizes into Dark World while calculating transitions;
  // correct those world-specific bytes from the actual map objects before
  // returning so a Light/Special edit cannot silently clobber Dark World sizes.
  const auto legacy_size_byte = [this](int map_index) -> uint8_t {
    return overworld_maps_[map_index].is_large_map() ? 0x00 : 0x01;
  };
  const auto legacy_loading_size_byte = [this](int map_index) -> uint8_t {
    return overworld_maps_[map_index].is_large_map() ? 0x04 : 0x02;
  };

  for (int map_index = 0; map_index < kSpecialWorldMapIdStart; ++map_index) {
    RETURN_IF_ERROR(rom()->WriteByte(kOverworldScreenSize + map_index,
                                     legacy_size_byte(map_index)));
    RETURN_IF_ERROR(rom()->WriteByte(kOverworldScreenSizeForLoading + map_index,
                                     legacy_loading_size_byte(map_index)));
  }

  for (int map_index = kSpecialWorldMapIdStart; map_index < kNumOverworldMaps;
       ++map_index) {
    RETURN_IF_ERROR(rom()->WriteByte(kOverworldScreenSizeForLoading + map_index,
                                     legacy_loading_size_byte(map_index)));
  }

  constexpr int OverworldScreenTileMapChangeMask = 0x1262C;

  RETURN_IF_ERROR(
      rom()->WriteShort(OverworldScreenTileMapChangeMask + 0, 0x1F80));
  RETURN_IF_ERROR(
      rom()->WriteShort(OverworldScreenTileMapChangeMask + 2, 0x1F80));
  RETURN_IF_ERROR(
      rom()->WriteShort(OverworldScreenTileMapChangeMask + 4, 0x007F));
  RETURN_IF_ERROR(
      rom()->WriteShort(OverworldScreenTileMapChangeMask + 6, 0x007F));

  return absl::OkStatus();
}

absl::Status Overworld::CaptureExpandedGeometryBaseline() {
  ExpandedGeometryState state;
  if (!resolved_layout_
           .CheckOperation(OverworldLayoutDomain::kGeometry,
                           OverworldLayoutOperation::kSerialize, -1, 0)
           .ok()) {
    expanded_geometry_baseline_.reset();
    return absl::OkStatus();
  }
  const auto canonical = PlanExpandedOverworldGeometry(overworld_maps_);
  // A malformed scene remains inspectable. Its existing save preflight will
  // refuse invalid geometry; this preservation cache is not a new load gate.
  if (!canonical.ok()) {
    expanded_geometry_baseline_.reset();
    return absl::OkStatus();
  }
  state.canonical = *canonical;
  state.stored = state.canonical;
  state.word_tables = ExpandedGeometryTables(layout_inspect_options_);
  state.parent_table = layout_inspect_options_.Address(
      core::RomAddressKey::kOverworldMapParentExpanded,
      kOverworldMapParentIdExpanded);
  for (size_t i = 0; i < state.stored.size(); ++i) {
    for (size_t table = 0; table < state.word_tables.size(); ++table) {
      ASSIGN_OR_RETURN(state.stored[i].words[table],
                       rom()->ReadWord(state.word_tables[table] + i * 2));
    }
  }
  expanded_geometry_baseline_ = std::move(state);
  return absl::OkStatus();
}

absl::Status Overworld::SaveLargeMapsExpanded() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kGeometry, OverworldLayoutOperation::kSerialize));
  util::logf("Saving Large Maps (v3+ Expanded)");

  ExpandedGeometryState state;
  ASSIGN_OR_RETURN(state.canonical,
                   PlanExpandedOverworldGeometry(overworld_maps_));
  state.stored = state.canonical;
  state.word_tables = ExpandedGeometryTables(layout_inspect_options_);
  state.parent_table = layout_inspect_options_.Address(
      core::RomAddressKey::kOverworldMapParentExpanded,
      kOverworldMapParentIdExpanded);
  const auto& word_tables = state.word_tables;
  if (expanded_geometry_baseline_ &&
      (expanded_geometry_baseline_->word_tables != state.word_tables ||
       expanded_geometry_baseline_->parent_table != state.parent_table))
    return absl::FailedPreconditionError(
        "Reload the overworld after changing its geometry table bindings");
  const bool preserve =
      expanded_geometry_baseline_ &&
      expanded_geometry_baseline_->canonical.size() == state.canonical.size();
  if (preserve) {
    for (size_t i = 0; i < state.stored.size(); ++i)
      for (size_t table = 0; table < word_tables.size(); ++table)
        if (state.canonical[i].parent ==
                expanded_geometry_baseline_->canonical[i].parent &&
            state.canonical[i].size ==
                expanded_geometry_baseline_->canonical[i].size &&
            state.canonical[i].words[table] ==
                expanded_geometry_baseline_->canonical[i].words[table])
          state.stored[i].words[table] =
              expanded_geometry_baseline_->stored[i].words[table];
  }
  const auto& rows = state.stored;
  ScopedRomTransaction transaction(*rom_);
  for (size_t i = 0; i < rows.size(); ++i) {
    RETURN_IF_ERROR(rom()->WriteByte(state.parent_table + i, rows[i].parent));
    for (size_t table = 0; table < word_tables.size(); ++table)
      RETURN_IF_ERROR(
          rom()->WriteShort(word_tables[table] + i * 2, rows[i].words[table]));
  }
  staged_expanded_geometry_ = std::move(state);
  transaction.Commit();
  return absl::OkStatus();
}

std::vector<gfx::Tile16> Overworld::Tiles16ForMap(int map_id) const {
  auto definitions = tiles16_for_map_base(map_id);
  for (const auto& row : page_tile16_) {
    if (row.map_id != map_id || row.tile_id >= definitions.size())
      continue;
    definitions[row.tile_id] = gfx::Tile16(
        gfx::WordToTileInfo(row.words[0]), gfx::WordToTileInfo(row.words[1]),
        gfx::WordToTileInfo(row.words[2]), gfx::WordToTileInfo(row.words[3]));
  }
  return definitions;
}

bool Overworld::HasPageTile16Override(int map_id, uint16_t tile_id) const {
  return FindPageTile16Definition(map_id, tile_id).has_value();
}

std::optional<gfx::Tile16> Overworld::FindPageTile16Definition(
    int map_id, uint16_t tile_id) const {
  if (map_id < 0 || map_id >= materialized_map_count() ||
      tile_id >= tiles16_.size()) {
    return std::nullopt;
  }
  std::optional<gfx::Tile16> found;
  for (const auto& row : page_tile16_) {
    if (row.map_id == map_id && row.tile_id == tile_id) {
      found = gfx::Tile16(
          gfx::WordToTileInfo(row.words[0]), gfx::WordToTileInfo(row.words[1]),
          gfx::WordToTileInfo(row.words[2]), gfx::WordToTileInfo(row.words[3]));
    }
  }
  return found;
}

absl::Status Overworld::ValidatePageTile16DefinitionEdit(
    int map_id, uint16_t tile_id) const {
  if (!rom_ || !is_loaded_ || descriptor_layout_.revision != 5) {
    return absl::FailedPreconditionError(
        "Load a revision-5 source prototype first");
  }
  RETURN_IF_ERROR(rom_->CheckLayoutSaveable());
  if (map_id < 0 || map_id >= materialized_map_count() ||
      tile_id >= tiles16_.size()) {
    return absl::OutOfRangeError("Native page Tile16 target is out of range");
  }
  if (!HasPageTile16Override(map_id, tile_id)) {
    return absl::NotFoundError("Native page Tile16 override does not exist");
  }
  return absl::OkStatus();
}

absl::Status Overworld::SetPageTile16Definition(int map_id, uint16_t tile_id,
                                                const gfx::Tile16& tile) {
  RETURN_IF_ERROR(ValidatePageTile16DefinitionEdit(map_id, tile_id));
  const std::array<uint16_t, 4> words = {
      gfx::TileInfoToWord(tile.tile0_), gfx::TileInfoToWord(tile.tile1_),
      gfx::TileInfoToWord(tile.tile2_), gfx::TileInfoToWord(tile.tile3_)};
  bool changed = false;
  for (auto& row : page_tile16_) {
    if (row.map_id == map_id && row.tile_id == tile_id) {
      if (row.words != words) {
        row.words = words;
        changed = true;
      }
    }
  }
  if (changed) {
    overworld_maps_[map_id].SetNotBuilt();
    rom_->set_dirty(true);
  }
  return absl::OkStatus();
}

absl::Status Overworld::ImportPageTile16(
    std::span<const uint16_t> maps,
    std::span<const rom::NativePageTile16Definition> definitions) {
  if (!rom_ || !is_loaded_ || descriptor_layout_.revision != 5)
    return absl::FailedPreconditionError(
        "Load a revision-5 source prototype first");
  RETURN_IF_ERROR(rom_->CheckLayoutSaveable());
  std::set<uint16_t> selected;
  for (auto map : maps) {
    if (map < 0x80 || map >= materialized_map_count() ||
        !selected.insert(map).second)
      return absl::InvalidArgumentError("Native page Tile16 selection invalid");
  }
  if (selected.empty())
    return absl::InvalidArgumentError("Select at least one native page");
  for (const auto& row : definitions)
    if (!selected.contains(row.map_id))
      return absl::InvalidArgumentError(
          "Native page Tile16 row outside selection");
  std::vector<rom::NativePageTile16Definition> proposed;
  for (const auto& row : page_tile16_)
    if (!selected.contains(row.map_id))
      proposed.push_back(row);
  proposed.insert(proposed.end(), definitions.begin(), definitions.end());
  std::sort(proposed.begin(), proposed.end(), [](const auto& a, const auto& b) {
    return std::pair{a.map_id, a.tile_id} < std::pair{b.map_id, b.tile_id};
  });
  const auto entry = std::find_if(
      descriptor_layout_.entries.begin(), descriptor_layout_.entries.end(),
      [](const auto& e) { return e.id == rom::kNativePageTile16TableId; });
  RETURN_IF_ERROR(rom::EncodeNativePageTile16(
                      proposed, descriptor_layout_.capacity, entry->count)
                      .status());
  if (proposed == page_tile16_)
    return absl::OkStatus();
  page_tile16_ = std::move(proposed);
  for (auto map : selected)
    overworld_maps_[map].SetNotBuilt();
  rom_->set_dirty(true);
  return absl::OkStatus();
}

absl::Status Overworld::SaveNativeTerrain() {
  if (!rom_ || !is_loaded_ ||
      !rom::IsNativeSpecialOverworldLayout(descriptor_layout_))
    return absl::FailedPreconditionError(
        "Load the native overworld before saving");
  RETURN_IF_ERROR(rom_->CheckLayoutSaveable());
  const auto layout = rom_->InspectLyraLayout();
  if (materialized_map_count() != layout.capacity || tiles16_.size() != 4096)
    return absl::FailedPreconditionError("Native terrain model is incomplete");
  if (layout.revision == 5 || descriptor_layout_.revision == 5) {
    const auto find_page_record = [](const auto& descriptor) {
      return std::find_if(
          descriptor.entries.begin(), descriptor.entries.end(),
          [](const auto& e) { return e.id == rom::kNativePageTile16TableId; });
    };
    const auto current = find_page_record(layout);
    const auto loaded = find_page_record(descriptor_layout_);
    if (layout.revision != descriptor_layout_.revision ||
        current == layout.entries.end() ||
        loaded == descriptor_layout_.entries.end() ||
        current->snes_address != loaded->snes_address ||
        current->pc_address != loaded->pc_address ||
        current->count != loaded->count || current->stride != loaded->stride)
      return absl::FailedPreconditionError(
          "Reload the overworld after changing its page Tile16 binding");
  }
  const auto& flags = core::FeatureFlags::get().overworld;
  const std::array<bool, 7> enabled = {false,
                                       false,
                                       false,
                                       false,
                                       false,
                                       flags.kSaveOverworldProperties,
                                       flags.kSaveOverworldProperties};
  if (!flags.kSaveOverworldMaps && page_tile16_ != loaded_page_tile16_)
    return absl::FailedPreconditionError(
        "Enable map saving to publish pending page Tile16 definitions");
  RETURN_IF_ERROR(ValidateNativeGeometrySaveFlags());
  const auto current = CaptureNativeNonTerrainState();
  if (layout.revision >= 4 && !flags.kSaveOverworldProperties &&
      current[0] != native_nonterrain_baseline_[0])
    return absl::FailedPreconditionError(
        "Enable property saving to publish pending screen appearance");
  for (size_t i = 0; i < enabled.size(); ++i)
    if (enabled[i] && current[i] != native_nonterrain_baseline_[i])
      return absl::FailedPreconditionError(DescribeNativeNonTerrainRefusal(
          i, current[i], native_nonterrain_baseline_[i]));
  ASSIGN_OR_RETURN(auto endpoint_edits,
                   PrepareNativeEndpointSave(flags.kSaveOverworldEntrances,
                                             flags.kSaveOverworldExits));
  RollbackSavedMapTiles();
  std::optional<rom::NativeOverworldAuthoringMetadata>
      baseline_metadata_decoded;
  const rom::NativeOverworldAuthoringMetadata* baseline_metadata_ptr = nullptr;
  std::optional<rom::NativeOverworldAuthoringMetadata> publish_metadata_model;
  const rom::NativeOverworldAuthoringMetadata* publish_metadata_ptr = nullptr;
  if (layout.has_authoring_metadata &&
      (flags.kSaveOverworldSprites || flags.kSaveOverworldEntrances ||
       flags.kSaveOverworldExits)) {
    if (!native_authoring_metadata_baseline_)
      return absl::FailedPreconditionError(
          "Native authoring metadata baseline is unavailable");
    baseline_metadata_decoded = native_authoring_metadata_baseline_;
    baseline_metadata_ptr = &*baseline_metadata_decoded;
    ASSIGN_OR_RETURN(
        publish_metadata_model,
        ProposeNativeAuthoringMetadataForSave(flags.kSaveOverworldSprites,
                                              flags.kSaveOverworldEntrances,
                                              flags.kSaveOverworldExits));
    publish_metadata_ptr = &*publish_metadata_model;
  }
  std::vector<rom::NativeOverworldPropertyEdit> property_edits;
  if (flags.kSaveOverworldProperties) {
    ASSIGN_OR_RETURN(property_edits, PrepareNativePropertySave());
  }
  std::vector<rom::NativeOverworldSpriteEdit> sprite_edits;
  if (flags.kSaveOverworldSprites) {
    ASSIGN_OR_RETURN(sprite_edits, PrepareNativeSpriteSave());
  }
  rom::NativeOverworldItemEdits item_edits;
  if (flags.kSaveOverworldItems) {
    ASSIGN_OR_RETURN(item_edits, PrepareNativeItemSave());
  }
  const auto* item_edits_ptr =
      flags.kSaveOverworldItems ? &item_edits : nullptr;
  std::optional<rom::NativeOverworldPaletteEdits> palette_edits;
  if (game_data_) {
    ASSIGN_OR_RETURN(
        palette_edits,
        PrepareNativeOverworldPaletteSave(
            *rom_, *game_data_, core::FeatureFlags::get().kSaveGfxGroups,
            core::FeatureFlags::get().kSaveAllPalettes ||
                core::FeatureFlags::get().dungeon.kSavePalettes));
  }
  const auto* palette_ptr = palette_edits ? &*palette_edits : nullptr;
  const bool changed_maps = !MapTilesUnchanged();
  const rom::NativePageTile16Edits page_edits{loaded_page_tile16_,
                                              page_tile16_};
  const auto* page_edits_ptr =
      layout.revision == 5 && flags.kSaveOverworldMaps ? &page_edits : nullptr;
  if (!flags.kSaveOverworldMaps || (!changed_maps && !AnyTile16BankChanged())) {
    RETURN_IF_ERROR(rom_->CommitNativeTerrainImage(
        rom_->vector(), rom_->vector(), property_edits, sprite_edits,
        baseline_metadata_ptr, publish_metadata_ptr, palette_ptr,
        &endpoint_edits, page_edits_ptr, item_edits_ptr));
    StageCommittedDescriptorLayout();
    if (flags.kSaveOverworldEntrances)
      staged_native_endpoints_[0] = current[1];
    if (flags.kSaveOverworldExits)
      staged_native_endpoints_[1] = current[2];
    if (flags.kSaveOverworldMaps)
      StageSavedMapTiles();
    if (flags.kSaveOverworldProperties) {
      staged_native_properties_ = current[0];
      ASSIGN_OR_RETURN(staged_native_geometry_,
                       PlanExpandedOverworldGeometry(overworld_maps_));
    }
    if (flags.kSaveOverworldItems) {
      staged_native_items_ = current[3];
    }
    if (flags.kSaveOverworldSprites) {
      staged_native_sprites_ = current[4];
    }
    if (publish_metadata_model) {
      staged_native_authoring_metadata_ = std::move(*publish_metadata_model);
      staged_native_authoring_domains_ = {flags.kSaveOverworldSprites,
                                          flags.kSaveOverworldEntrances,
                                          flags.kSaveOverworldExits};
    }
    return absl::OkStatus();
  }
  auto candidate = rom_->vector();
  auto entry = [&](int id) -> const rom::LyraLayoutEntry& {
    return *std::find_if(layout.entries.begin(), layout.entries.end(),
                         [id](const auto& e) { return e.id == id; });
  };
  auto word = [&](size_t pc, uint16_t value) {
    candidate[pc] = static_cast<uint8_t>(value);
    candidate[pc + 1] = static_cast<uint8_t>(value >> 8);
  };
  const size_t definitions_pc = entry(400).pc_address;
  auto write_tile16_slice = [&](size_t base_pc,
                                const std::vector<gfx::Tile16>& defs,
                                size_t first, size_t count) {
    if (base_pc + count * 8 > candidate.size() || first + count > defs.size()) {
      return;
    }
    for (size_t i = 0; i < count; ++i) {
      const auto& t = defs[first + i];
      const std::array<uint16_t, 4> values = {
          gfx::TileInfoToWord(t.tile0_), gfx::TileInfoToWord(t.tile1_),
          gfx::TileInfoToWord(t.tile2_), gfx::TileInfoToWord(t.tile3_)};
      for (size_t q = 0; q < values.size(); ++q)
        word(base_pc + i * 8 + q * 2, values[q]);
    }
  };
  write_tile16_slice(definitions_pc, tiles16_, 0, tiles16_.size());
  if (HasDedicatedWorldTile16(1)) {
    if (oost_header_->world1_split_16k()) {
      const size_t lo_count =
          std::min<size_t>(world1_tiles16_.size(), kOostSplitHalfCount);
      write_tile16_slice(oost_header_->world1_pc, world1_tiles16_, 0, lo_count);
      if (world1_tiles16_.size() > kOostSplitHalfCount) {
        write_tile16_slice(oost_header_->world1_hi_pc, world1_tiles16_,
                           kOostSplitHalfCount,
                           world1_tiles16_.size() - kOostSplitHalfCount);
      }
    } else {
      write_tile16_slice(oost_header_->world1_pc, world1_tiles16_, 0,
                         world1_tiles16_.size());
    }
  }
  if (HasDedicatedWorldTile16(2)) {
    if (oost_header_->world2_split_16k()) {
      const size_t lo_count =
          std::min<size_t>(world2_tiles16_.size(), kOostSplitHalfCount);
      write_tile16_slice(oost_header_->world2_pc, world2_tiles16_, 0, lo_count);
      if (world2_tiles16_.size() > kOostSplitHalfCount) {
        write_tile16_slice(oost_header_->world2_hi_pc, world2_tiles16_,
                           kOostSplitHalfCount,
                           world2_tiles16_.size() - kOostSplitHalfCount);
      }
    } else {
      write_tile16_slice(oost_header_->world2_pc, world2_tiles16_, 0,
                         world2_tiles16_.size());
    }
  }
  std::vector<gfx::Tile32> definitions;
  std::vector<uint16_t> indices;
  std::vector<gfx::Tile32> next_baseline_defs;
  std::vector<OverworldTerrainPage> next_baseline_pages;
  if (changed_maps) {
    ASSIGN_OR_RETURN(auto pins, OosvPins(*rom_));
    OverworldTile32StableBaseline baseline{loaded_tile32_definitions_,
                                           loaded_tile32_pages_, pins};
    const OverworldTile32StableBaseline* baseline_ptr =
        loaded_tile32_definitions_.empty() && pins.empty() ? nullptr
                                                           : &baseline;
    ASSIGN_OR_RETURN(auto packing,
                     PlanOverworldTile32Packing(map_tiles_, layout.capacity,
                                                17728, nullptr, baseline_ptr));
    const size_t active_defs =
        std::min(packing.active_definition_count, packing.definitions.size());
    next_baseline_defs.assign(packing.definitions.begin(),
                              packing.definitions.begin() + active_defs);
    next_baseline_pages = packing.pages;
    definitions = std::move(packing.definitions);
    for (const auto& page : packing.pages)
      indices.insert(indices.end(), page.begin(), page.end());
    for (int q = 0; q < 4; ++q) {
      const auto& bytes = packing.quadrant_bytes[q];
      std::copy(bytes.begin(), bytes.end(),
                candidate.begin() + entry(401 + q).pc_address);
    }
    const auto& pages = packing.pages;
    ASSIGN_OR_RETURN(auto storage, ResolveNativeOverworldTerrainStorage(*rom_));
    ASSIGN_OR_RETURN(auto plan,
                     PlanOverworldTerrainSave(*rom_, storage, pages));
    for (const auto& write : plan.writes)
      std::copy(write.after.begin(), write.after.end(),
                candidate.begin() + write.pc);
  }
  RETURN_IF_ERROR(rom_->CommitNativeTerrainImage(
      rom_->vector(), std::move(candidate), property_edits, sprite_edits,
      baseline_metadata_ptr, publish_metadata_ptr, palette_ptr, &endpoint_edits,
      page_edits_ptr, item_edits_ptr));
  StageCommittedDescriptorLayout();
  if (flags.kSaveOverworldEntrances)
    staged_native_endpoints_[0] = current[1];
  if (flags.kSaveOverworldExits)
    staged_native_endpoints_[1] = current[2];
  StageSavedMapTiles();
  if (flags.kSaveOverworldProperties) {
    staged_native_properties_ = current[0];
    ASSIGN_OR_RETURN(staged_native_geometry_,
                     PlanExpandedOverworldGeometry(overworld_maps_));
  }
  if (flags.kSaveOverworldItems) {
    staged_native_items_ = current[3];
  }
  if (flags.kSaveOverworldSprites) {
    staged_native_sprites_ = current[4];
  }
  if (publish_metadata_model) {
    staged_native_authoring_metadata_ = std::move(*publish_metadata_model);
    staged_native_authoring_domains_ = {flags.kSaveOverworldSprites,
                                        flags.kSaveOverworldEntrances,
                                        flags.kSaveOverworldExits};
  }
  staged_tiles32_unique_ = std::move(definitions);
  staged_tiles32_list_ = std::move(indices);
  staged_tile32_definitions_ = std::move(next_baseline_defs);
  staged_tile32_pages_ = std::move(next_baseline_pages);
  return absl::OkStatus();
}

absl::Status Overworld::CreateTile32Tilemap() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kTile32, OverworldLayoutOperation::kMutateModel));
  RETURN_IF_ERROR(ValidatePrivateNativeTerrainSave());
  if (rom_ && rom_->has_lyra_private_reservation())
    return absl::OkStatus();

  ASSIGN_OR_RETURN(const auto storage_layout,
                   ResolveMap32StorageLayout(*rom(), version_constants(),
                                             layout_inspect_options_));

  ASSIGN_OR_RETURN(auto pins, OosvPins(*rom_));
  OverworldTile32StableBaseline baseline{loaded_tile32_definitions_,
                                         loaded_tile32_pages_, pins};
  const OverworldTile32StableBaseline* baseline_ptr =
      loaded_tile32_definitions_.empty() && pins.empty() ? nullptr : &baseline;
  std::vector<gfx::Tile32> overflow_definitions;
  auto packing = PlanOverworldTile32Packing(
      map_tiles_, materialized_map_count(), storage_layout.definition_capacity,
      &overflow_definitions, baseline_ptr);
  if (!packing.ok()) {
    if (pins.empty() &&
        packing.status().code() == absl::StatusCode::kResourceExhausted) {
      tiles32_unique_ = std::move(overflow_definitions);
    }
    return packing.status();
  }
  const size_t active_defs =
      std::min(packing->active_definition_count, packing->definitions.size());
  staged_tile32_definitions_.assign(packing->definitions.begin(),
                                    packing->definitions.begin() + active_defs);
  staged_tile32_pages_ = packing->pages;
  tiles32_unique_ = std::move(packing->definitions);
  tiles32_list_.clear();
  for (const auto& page : packing->pages)
    tiles32_list_.insert(tiles32_list_.end(), page.begin(), page.end());

  RETURN_IF_ERROR(
      ValidateMap32DefinitionCount(tiles32_unique_.size(), storage_layout));

  if (core::FeatureFlags::get().kLogToConsole) {
    std::cout << "Number of unique Tiles32: " << tiles32_unique_.size()
              << " Saved:" << tiles32_unique_.size()
              << " Out of: " << storage_layout.definition_capacity << std::endl;
  }

  return absl::OkStatus();
}

absl::Status Overworld::SaveMap32Expanded() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kTile32, OverworldLayoutOperation::kSerialize));
  RETURN_IF_ERROR(ValidatePrivateNativeTerrainSave());
  if (rom_ && rom_->has_lyra_private_reservation())
    return absl::OkStatus();
  if (MapTilesUnchanged()) {
    util::logf("Overworld tiles unchanged; preserving expanded tile32");
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(const auto storage_layout,
                   ResolveMap32StorageLayout(*rom(), version_constants(),
                                             layout_inspect_options_));
  if (!storage_layout.expanded) {
    return absl::FailedPreconditionError(
        "Expanded Tile32 save requested for a vanilla Tile32 layout");
  }
  // Capacity and alignment must be checked before updating relocation pointers
  // or writing any quadrant bytes.
  RETURN_IF_ERROR(
      ValidateMap32DefinitionCount(tiles32_unique_.size(), storage_layout));

  const int bottomLeft = resolved_layout_.tile32_pcs[2].value;
  const int bottomRight = resolved_layout_.tile32_pcs[3].value;
  const int topRight = resolved_layout_.tile32_pcs[1].value;

  // Point the bank $02 tile32 loaders at the expanded quadrants. An operand
  // that already addresses its target is left alone: ZScream and Oracle of
  // Secrets write the FastROM mirror ($84:8000), and rewriting it as the
  // equivalent $04:8000 would change ASM-owned code bytes for no effect.
  const auto relocate = [this](int operand_pc, int target_pc) -> absl::Status {
    ASSIGN_OR_RETURN(const uint32_t current, rom()->ReadLong(operand_pc));
    if (SnesToPc(current) == static_cast<uint32_t>(target_pc)) {
      return absl::OkStatus();
    }
    return rom()->WriteLong(operand_pc, PcToSnes(target_pc));
  };
  constexpr int kTopRightOperands[] = {0x0176EC, 0x0176F3, 0x0176FA,
                                       0x017701, 0x017708, 0x01771A};
  constexpr int kBottomLeftOperands[] = {0x01772C, 0x017733, 0x01773A,
                                         0x017741, 0x017748, 0x01775A};
  constexpr int kBottomRightOperands[] = {0x01776C, 0x017773, 0x01777A,
                                          0x017781, 0x017788, 0x01779A};
  for (int i = 0; i < 6; ++i) {
    RETURN_IF_ERROR(relocate(kTopRightOperands[i], topRight + i));
    RETURN_IF_ERROR(relocate(kBottomLeftOperands[i], bottomLeft + i));
    RETURN_IF_ERROR(relocate(kBottomRightOperands[i], bottomRight + i));
  }

  int unique_tile_index = 0;
  const int encoded_bytes = static_cast<int>(tiles32_unique_.size() /
                                             kMap32DefinitionsPerPackedGroup) *
                            kMap32BytesPerPackedGroup;

  for (int i = 0; i < encoded_bytes; i += kMap32BytesPerPackedGroup) {
    // Top Left.
    auto top_left = version_constants().kMap32TileTL;
    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + i,
        (uint8_t)(tiles32_unique_[unique_tile_index].tile0_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 1),
        (uint8_t)(tiles32_unique_[unique_tile_index + 1].tile0_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 2),
        (uint8_t)(tiles32_unique_[unique_tile_index + 2].tile0_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 3),
        (uint8_t)(tiles32_unique_[unique_tile_index + 3].tile0_ & 0xFF)));

    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 4),
        (uint8_t)(((tiles32_unique_[unique_tile_index].tile0_ >> 4) & 0xF0) +
                  ((tiles32_unique_[unique_tile_index + 1].tile0_ >> 8) &
                   0x0F))));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 5),
        (uint8_t)(((tiles32_unique_[unique_tile_index + 2].tile0_ >> 4) &
                   0xF0) +
                  ((tiles32_unique_[unique_tile_index + 3].tile0_ >> 8) &
                   0x0F))));

    // Top Right.
    auto top_right = topRight;
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + i,
        (uint8_t)(tiles32_unique_[unique_tile_index].tile1_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 1),
        (uint8_t)(tiles32_unique_[unique_tile_index + 1].tile1_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 2),
        (uint8_t)(tiles32_unique_[unique_tile_index + 2].tile1_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 3),
        (uint8_t)(tiles32_unique_[unique_tile_index + 3].tile1_ & 0xFF)));

    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 4),
        (uint8_t)(((tiles32_unique_[unique_tile_index].tile1_ >> 4) & 0xF0) |
                  ((tiles32_unique_[unique_tile_index + 1].tile1_ >> 8) &
                   0x0F))));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 5),
        (uint8_t)(((tiles32_unique_[unique_tile_index + 2].tile1_ >> 4) &
                   0xF0) |
                  ((tiles32_unique_[unique_tile_index + 3].tile1_ >> 8) &
                   0x0F))));

    // Bottom Left.
    auto bottom_left = bottomLeft;
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_left + i,
        (uint8_t)(tiles32_unique_[unique_tile_index].tile2_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_left + (i + 1),
        (uint8_t)(tiles32_unique_[unique_tile_index + 1].tile2_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_left + (i + 2),
        (uint8_t)(tiles32_unique_[unique_tile_index + 2].tile2_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_left + (i + 3),
        (uint8_t)(tiles32_unique_[unique_tile_index + 3].tile2_ & 0xFF)));

    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_left + (i + 4),
        (uint8_t)(((tiles32_unique_[unique_tile_index].tile2_ >> 4) & 0xF0) |
                  ((tiles32_unique_[unique_tile_index + 1].tile2_ >> 8) &
                   0x0F))));
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_left + (i + 5),
        (uint8_t)(((tiles32_unique_[unique_tile_index + 2].tile2_ >> 4) &
                   0xF0) |
                  ((tiles32_unique_[unique_tile_index + 3].tile2_ >> 8) &
                   0x0F))));

    // Bottom Right.
    auto bottom_right = bottomRight;
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_right + i,
        (uint8_t)(tiles32_unique_[unique_tile_index].tile3_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_right + (i + 1),
        (uint8_t)(tiles32_unique_[unique_tile_index + 1].tile3_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_right + (i + 2),
        (uint8_t)(tiles32_unique_[unique_tile_index + 2].tile3_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_right + (i + 3),
        (uint8_t)(tiles32_unique_[unique_tile_index + 3].tile3_ & 0xFF)));

    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_right + (i + 4),
        (uint8_t)(((tiles32_unique_[unique_tile_index].tile3_ >> 4) & 0xF0) |
                  ((tiles32_unique_[unique_tile_index + 1].tile3_ >> 8) &
                   0x0F))));
    RETURN_IF_ERROR(rom()->WriteByte(
        bottom_right + (i + 5),
        (uint8_t)(((tiles32_unique_[unique_tile_index + 2].tile3_ >> 4) &
                   0xF0) |
                  ((tiles32_unique_[unique_tile_index + 3].tile3_ >> 8) &
                   0x0F))));

    unique_tile_index += 4;
  }

  return absl::OkStatus();
}

absl::Status Overworld::SaveMap32Tiles() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kTile32, OverworldLayoutOperation::kSerialize));
  RETURN_IF_ERROR(ValidatePrivateNativeTerrainSave());
  if (rom_ && rom_->has_lyra_private_reservation())
    return absl::OkStatus();
  if (MapTilesUnchanged()) {
    util::logf("Overworld tiles unchanged; preserving tile32 definitions");
    return absl::OkStatus();
  }
  util::logf("Saving Map32 Tiles");
  ASSIGN_OR_RETURN(const auto storage_layout,
                   ResolveMap32StorageLayout(*rom(), version_constants(),
                                             layout_inspect_options_));
  if (storage_layout.expanded) {
    return absl::FailedPreconditionError(
        "Vanilla Tile32 save requested for an expanded Tile32 layout");
  }
  RETURN_IF_ERROR(
      ValidateMap32DefinitionCount(tiles32_unique_.size(), storage_layout));

  int unique_tile_index = 0;
  const int encoded_bytes = static_cast<int>(tiles32_unique_.size() /
                                             kMap32DefinitionsPerPackedGroup) *
                            kMap32BytesPerPackedGroup;

  for (int i = 0; i < encoded_bytes; i += kMap32BytesPerPackedGroup) {
    // Top Left.
    auto top_left = version_constants().kMap32TileTL;

    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + i,
        (uint8_t)(tiles32_unique_[unique_tile_index].tile0_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 1),
        (uint8_t)(tiles32_unique_[unique_tile_index + 1].tile0_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 2),
        (uint8_t)(tiles32_unique_[unique_tile_index + 2].tile0_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 3),
        (uint8_t)(tiles32_unique_[unique_tile_index + 3].tile0_ & 0xFF)));

    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 4),
        (uint8_t)(((tiles32_unique_[unique_tile_index].tile0_ >> 4) & 0xF0) +
                  ((tiles32_unique_[unique_tile_index + 1].tile0_ >> 8) &
                   0x0F))));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_left + (i + 5),
        (uint8_t)(((tiles32_unique_[unique_tile_index + 2].tile0_ >> 4) &
                   0xF0) +
                  ((tiles32_unique_[unique_tile_index + 3].tile0_ >> 8) &
                   0x0F))));

    // Top Right.
    auto top_right = version_constants().kMap32TileTR;
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + i,
        (uint8_t)(tiles32_unique_[unique_tile_index].tile1_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 1),
        (uint8_t)(tiles32_unique_[unique_tile_index + 1].tile1_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 2),
        (uint8_t)(tiles32_unique_[unique_tile_index + 2].tile1_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 3),
        (uint8_t)(tiles32_unique_[unique_tile_index + 3].tile1_ & 0xFF)));

    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 4),
        (uint8_t)(((tiles32_unique_[unique_tile_index].tile1_ >> 4) & 0xF0) |
                  ((tiles32_unique_[unique_tile_index + 1].tile1_ >> 8) &
                   0x0F))));
    RETURN_IF_ERROR(rom()->WriteByte(
        top_right + (i + 5),
        (uint8_t)(((tiles32_unique_[unique_tile_index + 2].tile1_ >> 4) &
                   0xF0) |
                  ((tiles32_unique_[unique_tile_index + 3].tile1_ >> 8) &
                   0x0F))));

    // Bottom Left.
    const auto map32TilesBL = version_constants().kMap32TileBL;
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBL + i,
        (uint8_t)(tiles32_unique_[unique_tile_index].tile2_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBL + (i + 1),
        (uint8_t)(tiles32_unique_[unique_tile_index + 1].tile2_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBL + (i + 2),
        (uint8_t)(tiles32_unique_[unique_tile_index + 2].tile2_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBL + (i + 3),
        (uint8_t)(tiles32_unique_[unique_tile_index + 3].tile2_ & 0xFF)));

    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBL + (i + 4),
        (uint8_t)(((tiles32_unique_[unique_tile_index].tile2_ >> 4) & 0xF0) |
                  ((tiles32_unique_[unique_tile_index + 1].tile2_ >> 8) &
                   0x0F))));
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBL + (i + 5),
        (uint8_t)(((tiles32_unique_[unique_tile_index + 2].tile2_ >> 4) &
                   0xF0) |
                  ((tiles32_unique_[unique_tile_index + 3].tile2_ >> 8) &
                   0x0F))));

    // Bottom Right.
    const auto map32TilesBR = version_constants().kMap32TileBR;
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBR + i,
        (uint8_t)(tiles32_unique_[unique_tile_index].tile3_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBR + (i + 1),
        (uint8_t)(tiles32_unique_[unique_tile_index + 1].tile3_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBR + (i + 2),
        (uint8_t)(tiles32_unique_[unique_tile_index + 2].tile3_ & 0xFF)));
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBR + (i + 3),
        (uint8_t)(tiles32_unique_[unique_tile_index + 3].tile3_ & 0xFF)));

    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBR + (i + 4),
        (uint8_t)(((tiles32_unique_[unique_tile_index].tile3_ >> 4) & 0xF0) |
                  ((tiles32_unique_[unique_tile_index + 1].tile3_ >> 8) &
                   0x0F))));
    RETURN_IF_ERROR(rom()->WriteByte(
        map32TilesBR + (i + 5),
        (uint8_t)(((tiles32_unique_[unique_tile_index + 2].tile3_ >> 4) &
                   0xF0) |
                  ((tiles32_unique_[unique_tile_index + 3].tile3_ >> 8) &
                   0x0F))));

    unique_tile_index += 4;
  }

  return absl::OkStatus();
}

absl::Status Overworld::SaveMap16Expanded() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kTile16, OverworldLayoutOperation::kSerialize));
  RETURN_IF_ERROR(ValidatePrivateNativeTerrainSave());
  if (rom_ && rom_->has_lyra_private_reservation())
    return absl::OkStatus();
  if (!resolved_layout_.has_expanded_tile16) {
    return absl::FailedPreconditionError(
        "Expanded Tile16 save requested for a vanilla Tile16 layout");
  }
  const int map16_expanded = resolved_layout_.tile16_pc.value;
  const bool oost_present = oost_header_.has_value() && oost_header_->present;
  const auto write_pointer = [this, oost_present](
                                 int address, uint32_t target) -> absl::Status {
    // Do not clobber JSL hooks installed by OOST World-1 bank ASM.
    if (oost_present && address > 0) {
      ASSIGN_OR_RETURN(auto opcode, rom()->ReadByte(address - 1));
      if (opcode == 0x22) {
        return absl::OkStatus();
      }
    }
    ASSIGN_OR_RETURN(auto current, rom()->ReadLong(address));
    // FastROM and low-bank aliases address the same data. Retain the original
    // instruction operand when no relocation is needed.
    if (SnesToPc(current) == SnesToPc(target)) {
      return absl::OkStatus();
    }
    return rom()->WriteLong(address, target);
  };
  const auto write_short_operand =
      [this, oost_present](int address, uint16_t target) -> absl::Status {
    if (oost_present && address > 0) {
      ASSIGN_OR_RETURN(auto opcode, rom()->ReadByte(address - 1));
      if (opcode == 0x22) {
        return absl::OkStatus();
      }
    }
    ASSIGN_OR_RETURN(auto current, rom()->ReadWord(address));
    if (current == target) {
      return absl::OkStatus();
    }
    return rom()->WriteShort(address, target);
  };
  const auto write_bank = [this](int address, uint8_t bank) -> absl::Status {
    ASSIGN_OR_RETURN(auto current, rom()->ReadByte(address));
    if ((current & 0x7F) == (bank & 0x7F)) {
      return absl::OkStatus();
    }
    return rom()->WriteByte(address, bank);
  };
  RETURN_IF_ERROR(write_pointer(SnesToPc(0x008865), PcToSnes(map16_expanded)));
  RETURN_IF_ERROR(write_pointer(SnesToPc(0x0EDE4F), PcToSnes(map16_expanded)));
  RETURN_IF_ERROR(write_pointer(SnesToPc(0x0EDEE9), PcToSnes(map16_expanded)));

  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x1BBC2D), PcToSnes(map16_expanded + 2)));
  RETURN_IF_ERROR(write_pointer(SnesToPc(0x1BBC4C), PcToSnes(map16_expanded)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x1BBCC2), PcToSnes(map16_expanded + 4)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x1BBCCB), PcToSnes(map16_expanded + 6)));

  RETURN_IF_ERROR(write_pointer(SnesToPc(0x1BBEF6), PcToSnes(map16_expanded)));
  RETURN_IF_ERROR(write_pointer(SnesToPc(0x1BBF23), PcToSnes(map16_expanded)));
  RETURN_IF_ERROR(write_pointer(SnesToPc(0x1BC041), PcToSnes(map16_expanded)));
  RETURN_IF_ERROR(write_pointer(SnesToPc(0x1BC9B3), PcToSnes(map16_expanded)));

  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x1BC9BA), PcToSnes(map16_expanded + 2)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x1BC9C1), PcToSnes(map16_expanded + 4)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x1BC9C8), PcToSnes(map16_expanded + 6)));

  RETURN_IF_ERROR(write_pointer(SnesToPc(0x1BCA40), PcToSnes(map16_expanded)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x1BCA47), PcToSnes(map16_expanded + 2)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x1BCA4E), PcToSnes(map16_expanded + 4)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x1BCA55), PcToSnes(map16_expanded + 6)));

  RETURN_IF_ERROR(write_pointer(SnesToPc(0x02F457), PcToSnes(map16_expanded)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x02F45E), PcToSnes(map16_expanded + 2)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x02F467), PcToSnes(map16_expanded + 4)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x02F46E), PcToSnes(map16_expanded + 6)));
  RETURN_IF_ERROR(write_pointer(SnesToPc(0x02F51F), PcToSnes(map16_expanded)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x02F526), PcToSnes(map16_expanded + 4)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x02F52F), PcToSnes(map16_expanded + 2)));
  RETURN_IF_ERROR(
      write_pointer(SnesToPc(0x02F536), PcToSnes(map16_expanded + 6)));

  RETURN_IF_ERROR(write_short_operand(
      SnesToPc(0x02FE1C), static_cast<uint16_t>(PcToSnes(map16_expanded))));
  RETURN_IF_ERROR(write_short_operand(
      SnesToPc(0x02FE23), static_cast<uint16_t>(PcToSnes(map16_expanded + 4))));
  RETURN_IF_ERROR(write_short_operand(
      SnesToPc(0x02FE2C), static_cast<uint16_t>(PcToSnes(map16_expanded + 2))));
  RETURN_IF_ERROR(write_short_operand(
      SnesToPc(0x02FE33), static_cast<uint16_t>(PcToSnes(map16_expanded + 6))));

  RETURN_IF_ERROR(
      write_bank(SnesToPc(0x02FD28),
                 static_cast<uint8_t>(PcToSnes(map16_expanded) >> 16)));
  RETURN_IF_ERROR(
      write_bank(SnesToPc(0x02FD39),
                 static_cast<uint8_t>(PcToSnes(map16_expanded) >> 16)));

  RETURN_IF_ERROR(WriteMap16TableAtPc(
      rom(), static_cast<uint32_t>(map16_expanded), tiles16_, NumberOfMap16Ex));
  if (HasDedicatedWorldTile16(1)) {
    RETURN_IF_ERROR(
        WriteOostWorld1Table(rom(), *oost_header_, world1_tiles16_));
  }
  if (HasDedicatedWorldTile16(2)) {
    RETURN_IF_ERROR(
        WriteOostWorld2Table(rom(), *oost_header_, world2_tiles16_));
  }

  return absl::OkStatus();
}

absl::Status Overworld::SaveMap16Tiles() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kTile16, OverworldLayoutOperation::kSerialize));
  RETURN_IF_ERROR(ValidatePrivateNativeTerrainSave());
  if (rom_ && rom_->has_lyra_private_reservation())
    return absl::OkStatus();
  util::logf("Saving Map16 Tiles");
  RETURN_IF_ERROR(WriteMap16TableAtPc(rom(), static_cast<uint32_t>(kMap16Tiles),
                                      tiles16_, NumberOfMap16));
  if (HasDedicatedWorldTile16(1)) {
    RETURN_IF_ERROR(
        WriteOostWorld1Table(rom(), *oost_header_, world1_tiles16_));
  }
  if (HasDedicatedWorldTile16(2)) {
    RETURN_IF_ERROR(
        WriteOostWorld2Table(rom(), *oost_header_, world2_tiles16_));
  }
  return absl::OkStatus();
}

absl::Status Overworld::SaveEntrances() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kEntities, OverworldLayoutOperation::kSerialize));
  if (!rom_) {
    return absl::InvalidArgumentError("Cannot save entrances without a ROM");
  }
  const bool expanded = resolved_layout_.has_expanded_entrances;
  const bool holes_merged = resolved_layout_.holes_merged_with_entrances;
  if (holes_merged) {
    if (all_holes_.size() != kNumOverworldHoles) {
      return absl::FailedPreconditionError(
          "Legacy hole source rows are missing");
    }
    for (size_t i = 0; i < all_holes_.size(); ++i) {
      if (!all_holes_[i].HasUnchangedHoleSourceState(i)) {
        return absl::FailedPreconditionError(
            "Legacy holes were edited; use the expanded entrance table rows");
      }
    }
  }
  RETURN_IF_ERROR(
      ::yaze::zelda3::SaveEntrances(rom_, all_entrances_, expanded,
                                    layout_inspect_options_.address_overrides));
  if (!holes_merged) {
    RETURN_IF_ERROR(SaveHoles(rom_, all_holes_));
  }
  return absl::OkStatus();
}

absl::Status Overworld::SaveExits() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kEntities, OverworldLayoutOperation::kSerialize));
  RETURN_IF_ERROR(::yaze::zelda3::SaveExits(rom_, all_exits_));
  return absl::OkStatus();
}

absl::Status Overworld::SaveItems() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kEntities, OverworldLayoutOperation::kSerialize));
  // A no-op item save must retain the existing allocation and pointer aliases.
  // Compare serialized fields (including duplicates and map identity). Record
  // order within each map controls the first matching secret, while
  // interleaving records from different maps has no effect. Read from current
  // ROM bytes so this also supports edits and Undo after an earlier successful
  // save.
  ASSIGN_OR_RETURN(auto stored_items, LoadItems(rom_, overworld_maps_));
  const auto serialized_items = [](const std::vector<OverworldItem>& items) {
    std::vector<std::array<int, 4>> records;
    for (const auto& item : items) {
      if (!item.deleted) {
        records.push_back(
            {item.room_map_id_, item.game_x_, item.game_y_, item.id_});
      }
    }
    std::stable_sort(records.begin(), records.end(),
                     [](const auto& a, const auto& b) { return a[0] < b[0]; });
    return records;
  };
  if (serialized_items(stored_items) == serialized_items(all_items_)) {
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(::yaze::zelda3::SaveItems(rom_, all_items_));

  // Compact the in-memory vector: physically remove items flagged as deleted
  // so they don't accumulate across save cycles or leak through the API.
  all_items_.erase(
      std::remove_if(all_items_.begin(), all_items_.end(),
                     [](const OverworldItem& item) { return item.deleted; }),
      all_items_.end());

  return absl::OkStatus();
}

absl::Status Overworld::SaveMapOverlays() {
  RETURN_IF_ERROR(
      PreflightLayoutOperation(OverworldLayoutDomain::kMapProperties,
                               OverworldLayoutOperation::kSerialize));
  if (rom_ && rom_->has_lyra_private_reservation()) {
    // This private transfer does not admit the legacy renderer generator.
    // Preserve a loaded no-op and reject edits rather than installing code.
    RETURN_IF_ERROR(ValidatePrivateNativeTerrainSave());
    return absl::OkStatus();
  }

  const int overlay_count = std::min<int>(
      kNumOverworldMaps, static_cast<int>(overworld_maps_.size()));
  bool any_dirty = false;
  for (int i = 0; i < overlay_count; ++i) {
    if (overworld_maps_[i].event_overlay().dirty) {
      any_dirty = true;
      break;
    }
  }
  if (!any_dirty) {
    return absl::OkStatus();
  }

  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("No ROM loaded for map overlay save");
  }

  util::logf("Saving Map Overlays");

  // Generate the custom overlay dispatch routine ($0E:F657).
  const std::vector<uint8_t> new_overlay_code = {
      0xC2, 0x30,              // REP #$30
      0xA5, 0x8A,              // LDA $8A
      0x0A, 0x18,              // ASL : CLC
      0x65, 0x8A,              // ADC $8A
      0xAA,                    // TAX
      0xBF, 0x00, 0x00, 0x00,  // LDA, X
      0x85, 0x00,              // STA $00
      0xBF, 0x00, 0x00, 0x00,  // LDA, X +2
      0x85, 0x02,              // STA $02
      0x4B,                    // PHK
      0xF4, 0x00, 0x00,        // PEA return - 1
      0xDC, 0x00, 0x00,        // JML [$0000]
      0xE2, 0x30,              // SEP #$30
      0xAB,                    // PLB
      0x6B,                    // RTL
  };

  constexpr int kOverlayCodeStart = 0x077657;
  constexpr int kExpandedOverlaySpace = 0x120000;
  const int ptr_start = kOverlayCodeStart + 0x20;
  if (static_cast<size_t>(ptr_start + overlay_count * 3) > rom_->size()) {
    return absl::OutOfRangeError(
        "ROM is too small for custom overlay dispatch table");
  }

  std::vector<std::vector<uint8_t>> streams(overlay_count);
  std::vector<int> stream_pcs(overlay_count, kExpandedOverlaySpace);
  int pos = kExpandedOverlaySpace;
  for (int i = 0; i < overlay_count; ++i) {
    streams[i] =
        SerializeEventOverlayMapBytes(overworld_maps_[i].event_overlay());
    if (streams[i].size() > 0x8000u) {
      return absl::ResourceExhaustedError(absl::StrFormat(
          "Event overlay stream for map 0x%02X exceeds single LoROM bank", i));
    }
    const int bank_rem = 0x8000 - (pos & 0x7FFF);
    if (static_cast<int>(streams[i].size()) > bank_rem) {
      pos = (pos + 0x7FFF) & ~0x7FFF;
    }
    stream_pcs[i] = pos;
    pos += static_cast<int>(streams[i].size());
  }
  if (static_cast<size_t>(pos) > rom_->size()) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Expanded ROM size 0x%zX too small for overlay streams ending at 0x%X",
        rom_->size(), pos));
  }
  if (oost_header_.has_value()) {
    auto check_oost_overlap =
        [&](const std::vector<std::pair<uint32_t, uint32_t>>& spans,
            const char* label) -> absl::Status {
      for (const auto& [span_begin, span_end] : spans) {
        if (static_cast<uint32_t>(kExpandedOverlaySpace) < span_end &&
            span_begin < static_cast<uint32_t>(pos)) {
          return absl::ResourceExhaustedError(absl::StrFormat(
              "Event overlay streams [0x%06X..0x%06X) overlap OOST %s Tile16 "
              "bank [0x%06X..0x%06X)",
              kExpandedOverlaySpace, pos, label, span_begin, span_end));
        }
      }
      return absl::OkStatus();
    };
    RETURN_IF_ERROR(
        check_oost_overlap(oost_header_->World1PcSpans(), "World-1"));
    RETURN_IF_ERROR(
        check_oost_overlap(oost_header_->World2PcSpans(), "World-2"));
  }

  RETURN_IF_ERROR(rom()->WriteVector(kOverlayCodeStart, new_overlay_code));

  const int snes_ptr_start = PcToSnes(ptr_start);
  RETURN_IF_ERROR(rom()->WriteLong(kOverlayCodeStart + 10, snes_ptr_start));
  RETURN_IF_ERROR(rom()->WriteLong(kOverlayCodeStart + 16, snes_ptr_start + 2));

  const int pea_addr = PcToSnes(kOverlayCodeStart + 27);
  RETURN_IF_ERROR(rom()->WriteShort(kOverlayCodeStart + 23, pea_addr));

  for (int i = 0; i < overlay_count; ++i) {
    const int ptr_pos = ptr_start + i * 3;
    const int snes_addr = PcToSnes(stream_pcs[i]);
    RETURN_IF_ERROR(rom()->WriteLong(ptr_pos, snes_addr & 0xFFFFFF));
    RETURN_IF_ERROR(rom()->WriteVector(stream_pcs[i], streams[i]));

    auto* ev = overworld_maps_[i].mutable_event_overlay();
    ev->raw_bytes = streams[i];
    ev->dirty = false;
    overworld_maps_[i].SyncEventOverlayCompat();
  }

  return absl::OkStatus();
}

absl::Status Overworld::SaveOverworldTilesType() {
  RETURN_IF_ERROR(
      PreflightLayoutOperation(OverworldLayoutDomain::kCollisions,
                               OverworldLayoutOperation::kSerialize));
  if (!rom_) {
    return absl::FailedPreconditionError("No ROM for collision save");
  }
  const auto layout = zscream::DetectLayout(*rom_);
  if (layout == zscream::LayoutDialect::kZScreamV5 ||
      layout == zscream::LayoutDialect::kUnknown) {
    return absl::FailedPreconditionError(
        "Legacy collision save is disabled for per-sheet or unknown ZScream "
        "layouts");
  }
  if (static_cast<size_t>(overworldTilesType) > rom_->vector().size() ||
      rom_->vector().size() - static_cast<size_t>(overworldTilesType) <
          all_tiles_types_.size()) {
    return absl::OutOfRangeError("Incomplete legacy collision save range");
  }
  util::logf("Saving Overworld Tiles Types");

  for (int i = 0; i < kNumTileTypes; i++) {
    RETURN_IF_ERROR(
        rom()->WriteByte(overworldTilesType + i, all_tiles_types_[i]));
  }

  return absl::OkStatus();
}

absl::Status Overworld::LoadDiggableTiles() {
  // Diggable tiles have no ROM storage yet. The addresses in
  // diggable_tiles.h are ZSCustomOverworld v3 data: 0x140149 sits in its
  // settings block, and 0x140980-0x1409BF is OverworldCustomDefaultGFXGroups
  // followed by the expanded parent table (kOverworldMapParentIdExpanded).
  // Reading them as a diggable bitfield yields garbage, so the table always
  // starts from the vanilla list.
  diggable_tiles_.SetVanillaDefaults();
  return absl::OkStatus();
}

absl::Status Overworld::SaveDiggableTiles() {
  RETURN_IF_ERROR(
      PreflightLayoutOperation(OverworldLayoutDomain::kMapProperties,
                               OverworldLayoutOperation::kSerialize));
  // Later steps of Save() read cached_version_.
  cached_version_ = OverworldVersionHelper::GetVersion(*rom_);
  // Writing the diggable table would overwrite the ZSCustomOverworld v3
  // tables described in LoadDiggableTiles(), corrupting default GFX groups
  // and the bridge color on hacks such as Oracle of Secrets. Diggable edits
  // ship through the exported ASM patch until a non-colliding table exists.
  return absl::OkStatus();
}

absl::Status Overworld::AutoDetectDiggableTiles() {
  util::logf("Auto-detecting Diggable Tiles");

  diggable_tiles_.Clear();

  // Iterate through all Map16 tiles and check if they're diggable
  for (uint16_t tile_id = 0; tile_id < static_cast<uint16_t>(tiles16_.size()) &&
                             tile_id < kMaxDiggableTileId;
       ++tile_id) {
    if (DiggableTiles::IsTile16Diggable(tiles16_[tile_id], all_tiles_types_)) {
      diggable_tiles_.SetDiggable(tile_id, true);
    }
  }

  util::logf("Auto-detected %d diggable tiles",
             diggable_tiles_.GetDiggableCount());
  return absl::OkStatus();
}

absl::Status Overworld::SaveCustomOverworldASM(bool enable_bg_color,
                                               bool enable_main_palette,
                                               bool enable_mosaic,
                                               bool enable_gfx_groups,
                                               bool enable_subscreen_overlay,
                                               bool enable_animated) {
  // Check ROM version - this function requires at least v2 for basic features
  if (cached_version_ == OverworldVersion::kVanilla ||
      cached_version_ == OverworldVersion::kZSCustomV1) {
    return absl::OkStatus();  // Cannot apply custom ASM settings to vanilla/v1
  }

  util::logf("Applying Custom Overworld ASM");

  const auto write_enable_flag = [this](int address,
                                        bool enabled) -> absl::Status {
    ASSIGN_OR_RETURN(const uint8_t current, rom()->ReadByte(address));
    if ((current != 0x00) == enabled) {
      return absl::OkStatus();
    }
    return rom()->WriteByte(address, enabled ? 0xFF : 0x00);
  };

  // v2+ features: BG color, main palette enable flags
  if (OverworldVersionHelper::SupportsCustomBGColors(cached_version_)) {
    RETURN_IF_ERROR(write_enable_flag(OverworldCustomAreaSpecificBGEnabled,
                                      enable_bg_color));
    RETURN_IF_ERROR(write_enable_flag(OverworldCustomMainPaletteEnabled,
                                      enable_main_palette));

    // Write the main palette table
    if (enable_main_palette) {
      for (int i = 0; i < kNumOverworldMaps; i++) {
        RETURN_IF_ERROR(rom()->WriteByte(OverworldCustomMainPaletteArray + i,
                                         overworld_maps_[i].main_palette()));
      }
    }
  }

  // v3+ features: mosaic, gfx groups, animated, overlays
  if (OverworldVersionHelper::SupportsAreaEnum(cached_version_)) {
    RETURN_IF_ERROR(
        write_enable_flag(OverworldCustomMosaicEnabled, enable_mosaic));
    RETURN_IF_ERROR(write_enable_flag(OverworldCustomTileGFXGroupEnabled,
                                      enable_gfx_groups));
    RETURN_IF_ERROR(
        write_enable_flag(OverworldCustomAnimatedGFXEnabled, enable_animated));
    RETURN_IF_ERROR(write_enable_flag(OverworldCustomSubscreenOverlayEnabled,
                                      enable_subscreen_overlay));

    // Write the mosaic table
    if (enable_mosaic) {
      for (int i = 0; i < kNumOverworldMaps; i++) {
        const auto& mosaic = overworld_maps_[i].mosaic_expanded();
        // .... udlr bit format
        uint8_t mosaic_byte = (mosaic[0] ? 0x08 : 0x00) |  // up
                              (mosaic[1] ? 0x04 : 0x00) |  // down
                              (mosaic[2] ? 0x02 : 0x00) |  // left
                              (mosaic[3] ? 0x01 : 0x00);   // right

        RETURN_IF_ERROR(
            rom()->WriteByte(OverworldCustomMosaicArray + i, mosaic_byte));
      }
    }

    if (enable_gfx_groups) {
      for (int i = 0; i < kNumOverworldMaps; i++) {
        for (int j = 0; j < 8; j++) {
          RETURN_IF_ERROR(
              rom()->WriteByte(OverworldCustomTileGFXGroupArray + (i * 8) + j,
                               overworld_maps_[i].custom_tileset(j)));
        }
      }
    }
    if (enable_animated) {
      for (int i = 0; i < kNumOverworldMaps; i++) {
        RETURN_IF_ERROR(rom()->WriteByte(OverworldCustomAnimatedGFXArray + i,
                                         overworld_maps_[i].animated_gfx()));
      }
    }

    // Write the subscreen overlay table
    if (enable_subscreen_overlay) {
      for (int i = 0; i < kNumOverworldMaps; i++) {
        RETURN_IF_ERROR(
            rom()->WriteShort(OverworldCustomSubscreenOverlayArray + (i * 2),
                              overworld_maps_[i].subscreen_overlay()));
      }
    }
  }

  return absl::OkStatus();
}

absl::Status Overworld::SaveAreaSpecificBGColors() {
  RETURN_IF_ERROR(
      PreflightLayoutOperation(OverworldLayoutDomain::kMapProperties,
                               OverworldLayoutOperation::kSerialize));
  // Only write to custom address space for v2+ ROMs
  if (!OverworldVersionHelper::SupportsCustomBGColors(cached_version_)) {
    return absl::OkStatus();  // Vanilla/v1 ROM - skip custom address writes
  }

  util::logf("Saving Area Specific Background Colors");

  // Write area-specific background colors if enabled
  for (int i = 0; i < kNumOverworldMaps; i++) {
    uint16_t bg_color = overworld_maps_[i].area_specific_bg_color();
    RETURN_IF_ERROR(rom()->WriteShort(
        OverworldCustomAreaSpecificBGPalette + (i * 2), bg_color));
  }

  return absl::OkStatus();
}

absl::Status Overworld::SaveCustomOverworldData() {
  RETURN_IF_ERROR(
      PreflightLayoutOperation(OverworldLayoutDomain::kMapProperties,
                               OverworldLayoutOperation::kSerialize));
  if (!rom_ || !rom_->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }

  cached_version_ = OverworldVersionHelper::GetVersion(*rom_);
  if (cached_version_ == OverworldVersion::kVanilla ||
      cached_version_ == OverworldVersion::kZSCustomV1) {
    return absl::OkStatus();
  }

  const auto enabled = [this](int address) {
    return ReadRomByteOr(*rom_, address, 0x00) != 0x00;
  };
  const bool bg_color_enabled = enabled(OverworldCustomAreaSpecificBGEnabled);
  const bool main_palette_enabled = enabled(OverworldCustomMainPaletteEnabled);
  const bool mosaic_enabled = enabled(OverworldCustomMosaicEnabled);
  const bool gfx_groups_enabled = enabled(OverworldCustomTileGFXGroupEnabled);
  const bool subscreen_overlay_enabled =
      enabled(OverworldCustomSubscreenOverlayEnabled);
  const bool animated_enabled = enabled(OverworldCustomAnimatedGFXEnabled);
  RETURN_IF_ERROR(SaveCustomOverworldASM(
      bg_color_enabled, main_palette_enabled, mosaic_enabled,
      gfx_groups_enabled, subscreen_overlay_enabled, animated_enabled));
  if (bg_color_enabled) {
    RETURN_IF_ERROR(SaveAreaSpecificBGColors());
  }
  RETURN_IF_ERROR(SaveAreaSizes());
  return absl::OkStatus();
}

absl::Status Overworld::SaveMapProperties() {
  RETURN_IF_ERROR(
      PreflightLayoutOperation(OverworldLayoutDomain::kMapProperties,
                               OverworldLayoutOperation::kSerialize));
  util::logf("Saving Map Properties");
  const auto version = OverworldVersionHelper::GetVersion(*rom_);
  const bool use_zscustom_palette_table =
      OverworldVersionHelper::SupportsCustomBGColors(version);
  const bool use_zscustom_special_tables =
      OverworldVersionHelper::SupportsAreaEnum(version);
  const int palette_table = use_zscustom_palette_table
                                ? kOverworldPalettesScreenToSetNew
                                : kOverworldMapPaletteIds;

  for (int i = 0; i < kDarkWorldMapIdStart; i++) {
    RETURN_IF_ERROR(rom()->WriteByte(
        kAreaGfxIdPtr + i, overworld_maps_[i].area_graphics_for_save()));
    RETURN_IF_ERROR(rom()->WriteByte(
        palette_table + i, overworld_maps_[i].area_palette_for_save()));
    RETURN_IF_ERROR(
        rom()->WriteByte(kOverworldSpriteset + i,
                         overworld_maps_[i].sprite_graphics_for_save(0)));
    RETURN_IF_ERROR(
        rom()->WriteByte(kOverworldSpriteset + kDarkWorldMapIdStart + i,
                         overworld_maps_[i].sprite_graphics_for_save(1)));
    RETURN_IF_ERROR(
        rom()->WriteByte(kOverworldSpriteset + kSpecialWorldMapIdStart + i,
                         overworld_maps_[i].sprite_graphics_for_save(2)));
    RETURN_IF_ERROR(
        rom()->WriteByte(kOverworldSpritePaletteIds + i,
                         overworld_maps_[i].sprite_palette_for_save(0)));
    RETURN_IF_ERROR(
        rom()->WriteByte(kOverworldSpritePaletteIds + kDarkWorldMapIdStart + i,
                         overworld_maps_[i].sprite_palette_for_save(1)));
    RETURN_IF_ERROR(rom()->WriteByte(
        kOverworldSpritePaletteIds + kSpecialWorldMapIdStart + i,
        overworld_maps_[i].sprite_palette_for_save(2)));
  }

  for (int i = kDarkWorldMapIdStart; i < kSpecialWorldMapIdStart; i++) {
    RETURN_IF_ERROR(rom()->WriteByte(
        kAreaGfxIdPtr + i, overworld_maps_[i].area_graphics_for_save()));
    RETURN_IF_ERROR(
        rom()->WriteByte(kOverworldSpriteset + kSpecialWorldMapIdStart + i,
                         overworld_maps_[i].sprite_graphics_for_save(0)));
    RETURN_IF_ERROR(rom()->WriteByte(
        palette_table + i, overworld_maps_[i].area_palette_for_save()));
    RETURN_IF_ERROR(rom()->WriteByte(
        kOverworldSpritePaletteIds + kSpecialWorldMapIdStart + i,
        overworld_maps_[i].sprite_palette_for_save(0)));
  }

  for (int i = kSpecialWorldMapIdStart; i < kSpecialWorldMapIdStart + 0x20;
       i++) {
    if (use_zscustom_special_tables) {
      RETURN_IF_ERROR(rom()->WriteByte(
          kAreaGfxIdPtr + i, overworld_maps_[i].area_graphics_for_save()));
    }
    if (use_zscustom_palette_table) {
      RETURN_IF_ERROR(rom()->WriteByte(
          palette_table + i, overworld_maps_[i].area_palette_for_save()));
    }

    const int local_index = i - kSpecialWorldMapIdStart;
    const int sprite_gfx_table =
        use_zscustom_special_tables
            ? kOverworldSpecialSpriteGfxGroupExpandedTemp
            : kOverworldSpecialSpriteGFXGroup;
    const int sprite_palette_table =
        use_zscustom_special_tables ? kOverworldSpecialSpritePaletteExpandedTemp
                                    : kOverworldSpecialSpritePalette;
    RETURN_IF_ERROR(
        rom()->WriteByte(sprite_gfx_table + local_index,
                         overworld_maps_[i].sprite_graphics_for_save(0)));
    RETURN_IF_ERROR(
        rom()->WriteByte(sprite_palette_table + local_index,
                         overworld_maps_[i].sprite_palette_for_save(0)));
  }

  return absl::OkStatus();
}

absl::Status Overworld::SaveMusic() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kMusic, OverworldLayoutOperation::kSerialize));
  util::logf("Saving Music Data");

  // Music is loaded and played by parent screen. A child of a large, wide, or
  // tall area carries its parent's track in memory, so writing that track into
  // the child slot replaces bytes the game does not use as music. Oracle keeps
  // overworld ASM hooks in part of the light-world beginning table.
  const auto owns_slot = [this](int map_index) {
    const int parent = overworld_maps_[map_index].parent();
    // A parent of 0xFF is not a table index. Music for that screen was not
    // loaded from its own slot, so leave the slot untouched.
    return parent == map_index;
  };

  for (int i = 0; i < kDarkWorldMapIdStart; i++) {
    if (!owns_slot(i)) {
      continue;
    }
    RETURN_IF_ERROR(rom()->WriteByte(kOverworldMusicBeginning + i,
                                     overworld_maps_[i].area_music(0)));
    RETURN_IF_ERROR(rom()->WriteByte(kOverworldMusicZelda + i,
                                     overworld_maps_[i].area_music(1)));
    RETURN_IF_ERROR(rom()->WriteByte(kOverworldMusicMasterSword + i,
                                     overworld_maps_[i].area_music(2)));
    RETURN_IF_ERROR(rom()->WriteByte(kOverworldMusicAgahnim + i,
                                     overworld_maps_[i].area_music(3)));
  }

  for (int i = kDarkWorldMapIdStart; i < kSpecialWorldMapIdStart; i++) {
    if (!owns_slot(i)) {
      continue;
    }
    RETURN_IF_ERROR(
        rom()->WriteByte(kOverworldMusicDarkWorld + (i - kDarkWorldMapIdStart),
                         overworld_maps_[i].area_music(0)));
  }

  return absl::OkStatus();
}

absl::Status Overworld::SaveAreaSizes() {
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kMessages, OverworldLayoutOperation::kSerialize));
  RETURN_IF_ERROR(PreflightLayoutOperation(
      OverworldLayoutDomain::kGeometry, OverworldLayoutOperation::kSerialize));
  util::logf("Saving V3 Area Sizes");

  // Check if this is a v3 ROM
  uint8_t asm_version = OverworldVersionHelper::GetAsmVersion(*rom_);
  if (asm_version < 3 || asm_version == 0xFF) {
    return absl::OkStatus();  // Not a v3 ROM, nothing to do
  }

  // Save area sizes to the expanded table
  for (int i = 0; i < kNumOverworldMaps; i++) {
    uint8_t area_size_byte =
        static_cast<uint8_t>(overworld_maps_[i].area_size());
    RETURN_IF_ERROR(rom()->WriteByte(kOverworldScreenSize + i, area_size_byte));
  }

  // Save message IDs to expanded table
  for (int i = 0; i < kNumOverworldMaps; i++) {
    uint16_t message_id = overworld_maps_[i].message_id();
    RETURN_IF_ERROR(
        rom()->WriteShort(layout_inspect_options_.Address(
                              core::RomAddressKey::kOverworldMessagesExpanded,
                              kOverworldMessagesExpanded) +
                              (i * 2),
                          message_id));
  }

  return absl::OkStatus();
}

}  // namespace yaze::zelda3
