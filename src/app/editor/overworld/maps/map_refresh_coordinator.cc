// Related header
#include "app/editor/overworld/maps/map_refresh_coordinator.h"

#include <algorithm>
#include <new>
#include <set>

#include "absl/status/status.h"
#include "app/editor/overworld/tile16_editor.h"
#include "app/editor/overworld/ui/ui_constants.h"
#include "app/gfx/core/bitmap.h"
#include "app/gfx/render/tilemap.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/snes_palette.h"
#include "rom/rom.h"
#include "util/log.h"
#include "util/macro.h"
#include "zelda3/common.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/overworld_version_helper.h"

namespace yaze::editor {

namespace {

int WorldForMapIndex(int map_index) {
  if (map_index >= zelda3::kSpecialWorldMapIdStart) {
    return 2;
  }
  if (map_index >= zelda3::kDarkWorldMapIdStart) {
    return 1;
  }
  return 0;
}

zelda3::OverworldBlockset& MapTilesForMapIndex(zelda3::Overworld* overworld,
                                               int map_index) {
  return overworld->GetMapTiles(WorldForMapIndex(map_index));
}

// Match Overworld::BuildMapWithTilesetCache: page-local Tile16 rows must win
// over the shared global table when rebuilding GUI bitmaps.
absl::Status BuildMapTiles16GfxForRefresh(zelda3::Overworld* overworld,
                                          zelda3::OverworldMap* map,
                                          int map_index) {
  auto definitions = overworld->Tiles16ForMap(map_index);
  return map->BuildTiles16Gfx(definitions,
                              static_cast<int>(definitions.size()));
}

bool IsMapInCurrentWorld(int map_index, int current_world) {
  return WorldForMapIndex(map_index) == current_world;
}

int CurrentGameState(const MapRefreshContext& ctx) {
  return ctx.game_state ? std::clamp(*ctx.game_state, 0, 2) : 0;
}

void PrepareMapForRefresh(const MapRefreshContext& ctx,
                          zelda3::OverworldMap* map) {
  if (!map) {
    return;
  }
  map->set_game_state(CurrentGameState(ctx));
  // Child screens render with the area parent's main palette, animated GFX,
  // tile GFX groups, and subscreen overlay (the game reads them with $8A).
  if (ctx.overworld) {
    ctx.overworld->set_game_state(CurrentGameState(ctx));
    ctx.overworld->SyncAreaProperties(map->index());
  }
}

void SyncCurrentGraphicsBitmapForTile16Editor(const MapRefreshContext& ctx,
                                              const zelda3::OverworldMap& map) {
  if (!ctx.current_gfx_bmp) {
    return;
  }

  const auto& current_graphics = map.current_graphics();
  if (current_graphics.empty()) {
    return;
  }

  constexpr int kCurrentGfxBitmapWidth = 0x80;
  if (current_graphics.size() % kCurrentGfxBitmapWidth != 0) {
    LOG_WARN("MapRefreshCoordinator",
             "Current graphics size %zu is not divisible by bitmap width %d",
             current_graphics.size(), kCurrentGfxBitmapWidth);
    return;
  }

  const int bitmap_height =
      static_cast<int>(current_graphics.size() / kCurrentGfxBitmapWidth);
  const bool recreate_bitmap =
      !ctx.current_gfx_bmp->is_active() ||
      ctx.current_gfx_bmp->width() != kCurrentGfxBitmapWidth ||
      ctx.current_gfx_bmp->height() != bitmap_height ||
      ctx.current_gfx_bmp->depth() != 0x08;

  if (recreate_bitmap) {
    ctx.current_gfx_bmp->Create(kCurrentGfxBitmapWidth, bitmap_height, 0x08,
                                current_graphics);
  } else {
    ctx.current_gfx_bmp->set_data(current_graphics);
  }

  const auto command = ctx.current_gfx_bmp->texture()
                           ? gfx::Arena::TextureCommandType::UPDATE
                           : gfx::Arena::TextureCommandType::CREATE;
  gfx::Arena::Get().QueueTextureCommand(command, ctx.current_gfx_bmp);
}

void SyncTile16BlocksetBitmapForTile16Editor(
    const MapRefreshContext& ctx, const std::vector<uint8_t>& tile16_data,
    const gfx::SnesPalette& palette) {
  gfx::Bitmap* blockset_bmp =
      ctx.tile16_blockset_bmp
          ? ctx.tile16_blockset_bmp
          : (ctx.tile16_editor ? ctx.tile16_editor->tile16_blockset_bmp()
                               : nullptr);
  if (!blockset_bmp || tile16_data.empty()) {
    return;
  }

  constexpr int kTile16BlocksetWidth = 0x80;
  if (tile16_data.size() % kTile16BlocksetWidth != 0) {
    LOG_WARN("MapRefreshCoordinator",
             "Tile16 blockset size %zu is not divisible by bitmap width %d",
             tile16_data.size(), kTile16BlocksetWidth);
    return;
  }

  const int bitmap_height =
      static_cast<int>(tile16_data.size() / kTile16BlocksetWidth);
  const bool recreate_bitmap = !blockset_bmp->is_active() ||
                               blockset_bmp->width() != kTile16BlocksetWidth ||
                               blockset_bmp->height() != bitmap_height ||
                               blockset_bmp->depth() != 0x08;

  if (recreate_bitmap) {
    blockset_bmp->Create(kTile16BlocksetWidth, bitmap_height, 0x08,
                         tile16_data);
  } else {
    blockset_bmp->set_data(tile16_data);
  }
  blockset_bmp->SetPalette(palette);
  blockset_bmp->set_modified(true);

  const auto command = blockset_bmp->texture()
                           ? gfx::Arena::TextureCommandType::UPDATE
                           : gfx::Arena::TextureCommandType::CREATE;
  gfx::Arena::Get().QueueTextureCommand(command, blockset_bmp);
}

const OverworldRefreshMapRef* FindRefreshMap(
    absl::Span<const OverworldRefreshMapRef> maps, int id) {
  for (const auto& map : maps) {
    if (map.id == id) {
      return &map;
    }
  }
  return nullptr;
}

std::vector<int> AreaMapIds(absl::Span<const OverworldRefreshMapRef> maps,
                            int map_id) {
  const auto* self = FindRefreshMap(maps, map_id);
  if (!self) {
    return {};
  }
  const auto* parent = FindRefreshMap(maps, self->parent);
  if (!parent) {
    parent = self;
  }
  const int origin = parent->id;
  std::vector<int> ids;
  auto add = [&](int id) {
    if (FindRefreshMap(maps, id)) {
      ids.push_back(id);
    }
  };
  switch (parent->area_size) {
    case zelda3::AreaSizeEnum::LargeArea:
      add(origin);
      add(origin + 1);
      add(origin + 8);
      add(origin + 9);
      break;
    case zelda3::AreaSizeEnum::WideArea:
      add(origin);
      add(origin + 1);
      break;
    case zelda3::AreaSizeEnum::TallArea:
      add(origin);
      add(origin + 8);
      break;
    case zelda3::AreaSizeEnum::SmallArea:
    default:
      add(origin);
      break;
  }
  return ids;
}

bool SharesEditedTable(const OverworldRefreshMapRef& map,
                       OverworldVisualDirtyKind kind, int shared_id) {
  switch (kind) {
    case OverworldVisualDirtyKind::kSharedGraphicsGroup:
      return map.area_graphics == shared_id;
    case OverworldVisualDirtyKind::kSharedMainGfx:
      return map.main_gfx == shared_id;
    case OverworldVisualDirtyKind::kSharedAreaPalette:
      return map.area_palette == shared_id;
    case OverworldVisualDirtyKind::kSharedMainPalette:
      return map.main_palette == shared_id;
    case OverworldVisualDirtyKind::kArea:
      return false;
  }
  return false;
}

}  // namespace

std::vector<int> OverworldMapsNeedingRefresh(
    absl::Span<const OverworldRefreshMapRef> maps, int edited_map,
    OverworldVisualDirtyKind kind, int shared_id) {
  std::set<int> dirty;
  auto include_area = [&](int map_id) {
    for (int id : AreaMapIds(maps, map_id)) {
      dirty.insert(id);
    }
  };
  if (kind == OverworldVisualDirtyKind::kArea) {
    include_area(edited_map);
  } else {
    for (const auto& map : maps) {
      if (SharesEditedTable(map, kind, shared_id)) {
        include_area(map.id);
      }
    }
  }
  return {dirty.begin(), dirty.end()};
}

void MapRefreshCoordinator::InvalidateGraphicsCache(int map_id) {
  if (map_id < 0) {
    // Invalidate all maps - clear both editor cache and Overworld's tileset
    // cache
    ctx_.current_graphics_set->clear();
    ctx_.overworld->ClearGraphicsConfigCache();
  } else {
    // Invalidate specific map and its siblings in the Overworld's tileset cache
    ctx_.current_graphics_set->erase(map_id);
    ctx_.overworld->InvalidateSiblingMapCaches(map_id);
  }
}

void MapRefreshCoordinator::InvalidateTile16Definitions() {
  InvalidateGraphicsCache();
  for (int id = 0; id < ctx_.overworld->materialized_map_count(); ++id) {
    if (auto* map = ctx_.overworld->mutable_overworld_map(id)) {
      map->SetNotBuilt();
    }
    if (ctx_.maps_bmp && id < static_cast<int>(ctx_.maps_bmp->size())) {
      (*ctx_.maps_bmp)[id].set_modified(true);
    }
  }
}

void MapRefreshCoordinator::RefreshChildMap(int map_index) {
  auto* map = ctx_.overworld->mutable_overworld_map(map_index);
  if (!map) {
    return;
  }
  PrepareMapForRefresh(ctx_, map);
  map->LoadAreaGraphics();
  *ctx_.status = map->BuildTileset();
  PRINT_IF_ERROR(*ctx_.status);
  *ctx_.status = BuildMapTiles16GfxForRefresh(ctx_.overworld, map, map_index);
  PRINT_IF_ERROR(*ctx_.status);
  *ctx_.status =
      map->BuildBitmap(MapTilesForMapIndex(ctx_.overworld, map_index));
  (*ctx_.maps_bmp)[map_index].set_data(map->bitmap_data());
  (*ctx_.maps_bmp)[map_index].set_modified(true);
  PRINT_IF_ERROR(*ctx_.status);
}

void MapRefreshCoordinator::RefreshOverworldMap() {
  // Use the new on-demand refresh system
  RefreshOverworldMapOnDemand(*ctx_.current_map);
}

/**
 * @brief On-demand map refresh that only updates what's actually needed
 *
 * This method intelligently determines what needs to be refreshed based on
 * the type of change and only updates the necessary components, avoiding
 * expensive full rebuilds when possible.
 */
void MapRefreshCoordinator::RefreshOverworldMapOnDemand(int map_index) {
  if (map_index < 0 || map_index >= ctx_.overworld->materialized_map_count()) {
    return;
  }

  // Check if the map is actually visible or being edited
  bool is_current_map = (map_index == *ctx_.current_map);
  bool is_current_world = IsMapInCurrentWorld(map_index, *ctx_.current_world);

  // For non-current maps in non-current worlds, defer the refresh
  if (!is_current_map && !is_current_world) {
    // Mark for deferred refresh - will be processed when the map becomes
    // visible
    (*ctx_.maps_bmp)[map_index].set_modified(true);
    return;
  }

  // For visible maps, do immediate refresh
  RefreshChildMapOnDemand(map_index);
}

/**
 * @brief On-demand child map refresh with selective updates
 */
void MapRefreshCoordinator::RefreshChildMapOnDemand(int map_index) {
  auto* map = ctx_.overworld->mutable_overworld_map(map_index);
  if (!map) {
    return;  // Map not loaded yet (e.g. Overworld not fully initialized)
  }

  // Check what actually needs to be refreshed
  bool needs_graphics_rebuild = (*ctx_.maps_bmp)[map_index].modified();

  if (needs_graphics_rebuild) {
    // Only rebuild what's actually changed
    PrepareMapForRefresh(ctx_, map);
    map->LoadAreaGraphics();

    // Rebuild tileset only if graphics changed
    auto status = map->BuildTileset();
    if (!status.ok()) {
      LOG_ERROR("MapRefreshCoordinator",
                "Failed to build tileset for map %d: %s", map_index,
                status.message().data());
      return;
    }

    // Rebuild tiles16 graphics from per-map definitions (page overrides).
    status = BuildMapTiles16GfxForRefresh(ctx_.overworld, map, map_index);
    if (!status.ok()) {
      LOG_ERROR("MapRefreshCoordinator",
                "Failed to build tiles16 graphics for map %d: %s", map_index,
                status.message().data());
      return;
    }

    status = map->LoadPalette();
    if (!status.ok()) {
      LOG_ERROR("MapRefreshCoordinator",
                "Failed to load palette for map %d: %s", map_index,
                status.message().data());
      return;
    }

    // Rebuild bitmap
    status = map->BuildBitmap(MapTilesForMapIndex(ctx_.overworld, map_index));
    if (!status.ok()) {
      LOG_ERROR("MapRefreshCoordinator",
                "Failed to build bitmap for map %d: %s", map_index,
                status.message().data());
      return;
    }

    // Update bitmap data and palette before clearing modified flag
    (*ctx_.maps_bmp)[map_index].set_data(map->bitmap_data());
    (*ctx_.maps_bmp)[map_index].SetPalette(map->current_palette());
    (*ctx_.maps_bmp)[map_index].set_modified(false);

    // Validate surface synchronization to help debug crashes
    if (!(*ctx_.maps_bmp)[map_index].ValidateDataSurfaceSync()) {
      LOG_WARN("MapRefreshCoordinator",
               "Warning: Surface synchronization issue detected for map %d",
               map_index);
    }

    // Queue texture update to ensure changes are visible
    if ((*ctx_.maps_bmp)[map_index].texture()) {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::UPDATE, &(*ctx_.maps_bmp)[map_index]);
    } else {
      gfx::Arena::Get().QueueTextureCommand(
          gfx::Arena::TextureCommandType::CREATE, &(*ctx_.maps_bmp)[map_index]);
    }
  }

  // Handle multi-area maps (large, wide, tall) with safe coordination
  // Use centralized version detection
  auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*ctx_.rom);
  bool use_v3_area_sizes =
      zelda3::OverworldVersionHelper::SupportsAreaEnum(rom_version);

  if (use_v3_area_sizes) {
    // Use v3 multi-area coordination
    RefreshMultiAreaMapsSafely(map_index, map);
  } else {
    // Legacy logic: only handle large maps for vanilla/v2
    if (map->is_large_map()) {
      RefreshMultiAreaMapsSafely(map_index, map);
    }
  }
}

/**
 * @brief Safely refresh multi-area maps without recursion
 *
 * This function handles the coordination of large, wide, and tall area maps
 * by using a non-recursive approach with explicit map list processing.
 * It always works from the parent perspective to ensure consistent behavior
 * whether the trigger map is the parent or a child.
 *
 * Key improvements:
 * - Uses parameter-based recursion guard instead of static set
 * - Always works from parent perspective for consistent sibling coordination
 * - Respects ZScream area size logic for v3+ ROMs
 * - Falls back to large_map flag for vanilla/v2 ROMs
 */
void MapRefreshCoordinator::RefreshMultiAreaMapsSafely(
    int map_index, zelda3::OverworldMap* map) {
  using zelda3::AreaSizeEnum;

  auto area_size = map->area_size();
  if (area_size == AreaSizeEnum::SmallArea) {
    return;  // No siblings to coordinate
  }

  // Always work from parent perspective for consistent coordination
  int parent_id = map->parent();

  // If we're not the parent, get the parent map to work from
  auto* parent_map = ctx_.overworld->mutable_overworld_map(parent_id);
  if (!parent_map) {
    LOG_WARN("MapRefreshCoordinator",
             "RefreshMultiAreaMapsSafely: Could not get parent map %d for "
             "map %d",
             parent_id, map_index);
    return;
  }

  LOG_DEBUG("MapRefreshCoordinator",
            "RefreshMultiAreaMapsSafely: Processing %s area from parent %d "
            "(trigger: %d)",
            (area_size == AreaSizeEnum::LargeArea)  ? "large"
            : (area_size == AreaSizeEnum::WideArea) ? "wide"
                                                    : "tall",
            parent_id, map_index);

  // Determine all maps that are part of this multi-area structure
  // based on the parent's position and area size
  std::vector<int> sibling_maps;

  switch (area_size) {
    case AreaSizeEnum::LargeArea:
      // Large Area: 2x2 grid (4 maps total)
      sibling_maps = {parent_id, parent_id + 1, parent_id + 8, parent_id + 9};
      break;

    case AreaSizeEnum::WideArea:
      // Wide Area: 2x1 grid (2 maps total, horizontally adjacent)
      sibling_maps = {parent_id, parent_id + 1};
      break;

    case AreaSizeEnum::TallArea:
      // Tall Area: 1x2 grid (2 maps total, vertically adjacent)
      sibling_maps = {parent_id, parent_id + 8};
      break;

    default:
      LOG_WARN("MapRefreshCoordinator",
               "RefreshMultiAreaMapsSafely: Unknown area size %d for map %d",
               static_cast<int>(area_size), map_index);
      return;
  }

  // Refresh all siblings (including self if different from trigger)
  // The trigger map (map_index) was already processed by the caller,
  // so we skip it to avoid double-processing
  for (int sibling : sibling_maps) {
    // Skip the trigger map - it was already processed by
    // RefreshChildMapOnDemand
    if (sibling == map_index) {
      continue;
    }

    // Bounds check
    if (sibling < 0 || sibling >= ctx_.overworld->materialized_map_count()) {
      continue;
    }

    // Check visibility - only immediately refresh visible maps
    bool is_current_map = (sibling == *ctx_.current_map);
    bool is_current_world = IsMapInCurrentWorld(sibling, *ctx_.current_world);

    // Always mark sibling as needing refresh to ensure consistency
    (*ctx_.maps_bmp)[sibling].set_modified(true);

    if (is_current_map || is_current_world) {
      LOG_DEBUG("MapRefreshCoordinator",
                "RefreshMultiAreaMapsSafely: Refreshing sibling map %d",
                sibling);

      // Direct refresh for visible siblings
      auto* sibling_map = ctx_.overworld->mutable_overworld_map(sibling);
      if (!sibling_map)
        continue;

      PrepareMapForRefresh(ctx_, sibling_map);
      sibling_map->LoadAreaGraphics();

      auto status = sibling_map->BuildTileset();
      if (!status.ok()) {
        LOG_ERROR("MapRefreshCoordinator",
                  "Failed to build tileset for sibling %d: %s", sibling,
                  status.message().data());
        continue;
      }

      status =
          BuildMapTiles16GfxForRefresh(ctx_.overworld, sibling_map, sibling);
      if (!status.ok()) {
        LOG_ERROR("MapRefreshCoordinator",
                  "Failed to build tiles16 for sibling %d: %s", sibling,
                  status.message().data());
        continue;
      }

      status = sibling_map->LoadPalette();
      if (!status.ok()) {
        LOG_ERROR("MapRefreshCoordinator",
                  "Failed to load palette for sibling %d: %s", sibling,
                  status.message().data());
        continue;
      }

      status = sibling_map->BuildBitmap(
          MapTilesForMapIndex(ctx_.overworld, sibling));
      if (!status.ok()) {
        LOG_ERROR("MapRefreshCoordinator",
                  "Failed to build bitmap for sibling %d: %s", sibling,
                  status.message().data());
        continue;
      }

      // Update bitmap data
      (*ctx_.maps_bmp)[sibling].set_data(sibling_map->bitmap_data());

      // Set palette if bitmap has a valid surface
      if ((*ctx_.maps_bmp)[sibling].is_active() &&
          (*ctx_.maps_bmp)[sibling].surface()) {
        (*ctx_.maps_bmp)[sibling].SetPalette(sibling_map->current_palette());
      }
      (*ctx_.maps_bmp)[sibling].set_modified(false);

      // Queue texture update/creation
      if ((*ctx_.maps_bmp)[sibling].texture()) {
        gfx::Arena::Get().QueueTextureCommand(
            gfx::Arena::TextureCommandType::UPDATE, &(*ctx_.maps_bmp)[sibling]);
      } else {
        if (ctx_.ensure_map_texture) {
          ctx_.ensure_map_texture(sibling);
        }
      }
    }
    // Non-visible siblings remain marked as modified for deferred refresh
  }
}

absl::Status MapRefreshCoordinator::RefreshPaletteUsers(
    const std::string& group, int palette_index) {
  if (group != "ow_main" && group != "ow_aux" && group != "ow_animated" &&
      group != "grass" && group != "hud" && group != "global_sprites" &&
      group != "sprites_aux1" && group != "sprites_aux2" &&
      group != "sprites_aux3") {
    return absl::OkStatus();
  }
  bool refreshed = false;
  for (int id = 0; id < ctx_.overworld->materialized_map_count(); ++id) {
    auto* map = ctx_.overworld->mutable_overworld_map(id);
    if (!map || map->current_palette().empty()) {
      continue;
    }
    if (group == "ow_main" && palette_index >= 0 &&
        map->render_main_palette() != palette_index) {
      continue;
    }
    RETURN_IF_ERROR(map->LoadPalette());
    auto& bitmap = (*ctx_.maps_bmp)[id];
    if (!bitmap.is_active() && ctx_.ensure_map_texture) {
      ctx_.ensure_map_texture(id);
    }
    if (bitmap.is_active() && bitmap.surface()) {
      bitmap.SetPalette(map->current_palette());
      gfx::Arena::Get().QueueTextureCommand(
          bitmap.texture() ? gfx::Arena::TextureCommandType::UPDATE
                           : gfx::Arena::TextureCommandType::CREATE,
          &bitmap);
      bitmap.set_modified(false);
    } else {
      bitmap.set_modified(true);
    }
    if (ctx_.current_graphics_set) {
      ctx_.current_graphics_set->erase(id);
    }
    refreshed = true;
  }
  if (ctx_.invalidate_overlay_layers) {
    ctx_.invalidate_overlay_layers();
  }
  if (ctx_.renderer && refreshed) {
    gfx::Arena::Get().ProcessTextureQueue(ctx_.renderer);
  }
  // This path updates display colors only. Do not invalidate/reload sheets or
  // repack Tile16/map data just because a palette word changed.
  return refreshed ? RefreshTile16Blockset() : absl::OkStatus();
}

absl::Status MapRefreshCoordinator::RefreshMapPalette(int map_id) {
  const int target_map = map_id < 0 ? *ctx_.current_map : map_id;
  auto* current_map = ctx_.overworld->mutable_overworld_map(target_map);
  if (!current_map) {
    return absl::FailedPreconditionError("Current overworld map not loaded");
  }
  PrepareMapForRefresh(ctx_, current_map);
  RETURN_IF_ERROR(current_map->LoadPalette());
  const auto current_map_palette = current_map->current_palette();
  bool queued_textures = false;
  auto update_map_bitmap_palette = [&](int idx, const gfx::SnesPalette& pal) {
    if (idx < 0 || idx >= static_cast<int>(ctx_.maps_bmp->size())) {
      return;
    }
    auto& bitmap = (*ctx_.maps_bmp)[idx];
    if (bitmap.is_active() && bitmap.surface()) {
      bitmap.SetPalette(pal);
      gfx::Arena::Get().QueueTextureCommand(
          bitmap.texture() ? gfx::Arena::TextureCommandType::UPDATE
                           : gfx::Arena::TextureCommandType::CREATE,
          &bitmap);
      bitmap.set_modified(false);
      queued_textures = true;
    } else {
      bitmap.set_modified(true);
    }
  };
  // Use centralized version detection
  auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*ctx_.rom);
  bool use_v3_area_sizes =
      zelda3::OverworldVersionHelper::SupportsAreaEnum(rom_version);

  if (use_v3_area_sizes) {
    // Use v3 area size system
    using zelda3::AreaSizeEnum;
    auto area_size = current_map->area_size();

    if (area_size != AreaSizeEnum::SmallArea) {
      // Get all sibling maps that need palette updates
      std::vector<int> sibling_maps;
      int parent_id = current_map->parent();

      switch (area_size) {
        case AreaSizeEnum::LargeArea:
          // 2x2 grid: parent, parent+1, parent+8, parent+9
          sibling_maps = {parent_id, parent_id + 1, parent_id + 8,
                          parent_id + 9};
          break;
        case AreaSizeEnum::WideArea:
          // 2x1 grid: parent, parent+1
          sibling_maps = {parent_id, parent_id + 1};
          break;
        case AreaSizeEnum::TallArea:
          // 1x2 grid: parent, parent+8
          sibling_maps = {parent_id, parent_id + 8};
          break;
        default:
          break;
      }

      // Update palette for all siblings - each uses its own loaded palette
      for (int sibling_index : sibling_maps) {
        if (sibling_index < 0 ||
            sibling_index >= ctx_.overworld->materialized_map_count()) {
          continue;
        }
        auto* sibling_map =
            ctx_.overworld->mutable_overworld_map(sibling_index);
        if (!sibling_map) {
          continue;
        }
        PrepareMapForRefresh(ctx_, sibling_map);
        RETURN_IF_ERROR(sibling_map->LoadPalette());
        update_map_bitmap_palette(sibling_index,
                                  sibling_map->current_palette());
        if (ctx_.current_graphics_set) {
          ctx_.current_graphics_set->erase(sibling_index);
        }
      }
    } else {
      // Small area - only update current map
      update_map_bitmap_palette(target_map, current_map_palette);
    }
  } else {
    // Legacy logic for vanilla and v2 ROMs
    if (current_map->is_large_map()) {
      // We need to update the map and its siblings if it's a large map
      for (int i = 1; i < 4; i++) {
        int sibling_index = current_map->parent() + i;
        if (i >= 2)
          sibling_index += 6;
        auto* sibling_map =
            ctx_.overworld->mutable_overworld_map(sibling_index);
        if (!sibling_map) {
          continue;
        }
        PrepareMapForRefresh(ctx_, sibling_map);
        RETURN_IF_ERROR(sibling_map->LoadPalette());

        // SAFETY: Only set palette if bitmap has a valid surface
        // Use sibling map's own loaded palette
        update_map_bitmap_palette(sibling_index,
                                  sibling_map->current_palette());
        if (ctx_.current_graphics_set) {
          ctx_.current_graphics_set->erase(sibling_index);
        }
      }
    }

    // SAFETY: Only set palette if bitmap has a valid surface
    update_map_bitmap_palette(target_map, current_map_palette);
  }

  if (ctx_.current_graphics_set) {
    ctx_.current_graphics_set->erase(target_map);
  }
  if (ctx_.invalidate_overlay_layers) {
    ctx_.invalidate_overlay_layers();
  }
  if (ctx_.renderer && queued_textures) {
    gfx::Arena::Get().ProcessTextureQueue(ctx_.renderer);
  }

  // The area above is the edit target; the selector and Tile16 preview still
  // belong to the current selection, which may have moved since the edit.
  return RefreshTile16Blockset();
}

void MapRefreshCoordinator::ForceRefreshGraphics(int map_index) {
  // Mark the bitmap as modified to force refresh on next update
  if (map_index >= 0 && map_index < ctx_.overworld->materialized_map_count()) {
    (*ctx_.maps_bmp)[map_index].set_modified(true);

    // Clear blockset cache
    *ctx_.current_blockset = 0xFF;
    if (ctx_.current_graphics_set) {
      ctx_.current_graphics_set->erase(map_index);
    }

    // Invalidate Overworld's tileset cache for this map and siblings
    // This ensures stale cached tilesets aren't reused after property changes
    ctx_.overworld->InvalidateSiblingMapCaches(map_index);

    LOG_DEBUG("MapRefreshCoordinator",
              "ForceRefreshGraphics: Map %d marked for refresh", map_index);
  }
}

void MapRefreshCoordinator::RefreshSiblingMapGraphics(int map_index,
                                                      bool include_self) {
  if (map_index < 0 || map_index >= ctx_.overworld->materialized_map_count()) {
    return;
  }
  if (ctx_.current_graphics_set) {
    ctx_.current_graphics_set->erase(map_index);
  }

  auto* map = ctx_.overworld->mutable_overworld_map(map_index);
  if (map->area_size() == zelda3::AreaSizeEnum::SmallArea) {
    return;  // No siblings for small areas
  }

  int parent_id = map->parent();
  std::vector<int> siblings;

  switch (map->area_size()) {
    case zelda3::AreaSizeEnum::LargeArea:
      siblings = {parent_id, parent_id + 1, parent_id + 8, parent_id + 9};
      break;
    case zelda3::AreaSizeEnum::WideArea:
      siblings = {parent_id, parent_id + 1};
      break;
    case zelda3::AreaSizeEnum::TallArea:
      siblings = {parent_id, parent_id + 8};
      break;
    default:
      return;
  }

  for (int sibling : siblings) {
    if (sibling >= 0 && sibling < ctx_.overworld->materialized_map_count()) {
      // Skip self unless include_self is true
      if (sibling == map_index && !include_self) {
        continue;
      }

      // Mark as modified FIRST before loading
      (*ctx_.maps_bmp)[sibling].set_modified(true);
      if (ctx_.current_graphics_set) {
        ctx_.current_graphics_set->erase(sibling);
      }

      // Load graphics from ROM
      auto* sibling_map = ctx_.overworld->mutable_overworld_map(sibling);
      if (!sibling_map) {
        continue;
      }
      PrepareMapForRefresh(ctx_, sibling_map);
      sibling_map->LoadAreaGraphics();

      // CRITICAL FIX: Bypass visibility check - force immediate refresh
      // Call RefreshChildMapOnDemand() directly instead of
      // RefreshOverworldMapOnDemand()
      RefreshChildMapOnDemand(sibling);

      LOG_DEBUG("MapRefreshCoordinator",
                "RefreshSiblingMapGraphics: Refreshed sibling map %d", sibling);
    }
  }
}

void MapRefreshCoordinator::RefreshMapProperties(int map_id) {
  const int target_map = map_id < 0 ? *ctx_.current_map : map_id;
  const auto* selected = ctx_.overworld->overworld_map(target_map);
  if (!selected) {
    return;
  }
  const auto* parent = ctx_.overworld->overworld_map(selected->parent());
  // Property edits target the parent even while cursor-follow selects a child.
  // Never overwrite siblings with the child's stale pre-edit values.
  const auto& current_ow_map = parent ? *parent : *selected;
  // Message editing and lookup use that parent directly. Child message slots
  // remain independent persistent data, even when graphics are refreshed.

  // Use centralized version detection
  auto rom_version = zelda3::OverworldVersionHelper::GetVersion(*ctx_.rom);
  bool use_v3_area_sizes =
      zelda3::OverworldVersionHelper::SupportsAreaEnum(rom_version);

  if (use_v3_area_sizes) {
    // Use v3 area size system
    using zelda3::AreaSizeEnum;
    auto area_size = current_ow_map.area_size();

    if (area_size != AreaSizeEnum::SmallArea) {
      // Get all sibling maps that need property updates
      std::vector<int> sibling_maps;
      int parent_id = current_ow_map.parent();

      switch (area_size) {
        case AreaSizeEnum::LargeArea:
          // 2x2 grid: parent+1, parent+8, parent+9 (skip parent itself)
          sibling_maps = {parent_id + 1, parent_id + 8, parent_id + 9};
          break;
        case AreaSizeEnum::WideArea:
          // 2x1 grid: parent+1 (skip parent itself)
          sibling_maps = {parent_id + 1};
          break;
        case AreaSizeEnum::TallArea:
          // 1x2 grid: parent+8 (skip parent itself)
          sibling_maps = {parent_id + 8};
          break;
        default:
          break;
      }

      // Copy properties from parent map to all siblings
      const int game_state = CurrentGameState(ctx_);
      for (int sibling_index : sibling_maps) {
        if (sibling_index < 0 ||
            sibling_index >= ctx_.overworld->materialized_map_count()) {
          continue;
        }
        auto& map = *ctx_.overworld->mutable_overworld_map(sibling_index);
        if (!map.uses_native_screen_appearance()) {
          map.set_area_graphics(current_ow_map.area_graphics());
          map.set_area_palette(current_ow_map.area_palette());
        }
        map.set_sprite_graphics(game_state,
                                current_ow_map.sprite_graphics(game_state));
        map.set_sprite_palette(game_state,
                               current_ow_map.sprite_palette(game_state));

        // CRITICAL FIX: Reload graphics after changing properties
        PrepareMapForRefresh(ctx_, &map);
        map.LoadAreaGraphics();
      }
    }
  } else {
    // Legacy logic for vanilla and v2 ROMs
    if (current_ow_map.is_large_map()) {
      // We need to copy the properties from the parent map to the children
      const int game_state = CurrentGameState(ctx_);
      for (int i = 1; i < 4; i++) {
        int sibling_index = current_ow_map.parent() + i;
        if (i >= 2) {
          sibling_index += 6;
        }
        auto& map = *ctx_.overworld->mutable_overworld_map(sibling_index);
        map.set_area_graphics(current_ow_map.area_graphics());
        map.set_area_palette(current_ow_map.area_palette());
        map.set_sprite_graphics(game_state,
                                current_ow_map.sprite_graphics(game_state));
        map.set_sprite_palette(game_state,
                               current_ow_map.sprite_palette(game_state));

        // CRITICAL FIX: Reload graphics after changing properties
        PrepareMapForRefresh(ctx_, &map);
        map.LoadAreaGraphics();
      }
    }
  }
}

absl::Status MapRefreshCoordinator::RefreshTile16Blockset(int graphics_source) {
  LOG_DEBUG("MapRefreshCoordinator", "RefreshTile16Blockset called");
  if (!ctx_.tile16_editor || !ctx_.overworld || !ctx_.current_map) {
    return absl::FailedPreconditionError(
        "Tile16 refresh context is incomplete");
  }
  const int map_id = graphics_source >= 0 ? graphics_source : *ctx_.current_map;
  // Do not leave the preceding map's labels visible if a later build or
  // collision-layout read fails while switching maps.
  ctx_.tile16_editor->ClearCollisionTypes();
  if (!ctx_.overworld->overworld_map(map_id)) {
    return absl::FailedPreconditionError("Current overworld map not loaded");
  }
  if (auto* pre_map = ctx_.overworld->mutable_overworld_map(map_id)) {
    PrepareMapForRefresh(ctx_, pre_map);
  }
  RETURN_IF_ERROR(ctx_.overworld->EnsureMapBuilt(map_id));
  auto* current_map = ctx_.overworld->mutable_overworld_map(map_id);
  if (!current_map) {
    return absl::FailedPreconditionError("Current overworld map not loaded");
  }
  const auto collision_types = ctx_.overworld->GetTile8CollisionTypes(map_id);
  if (collision_types.ok()) {
    ctx_.tile16_editor->SetCollisionTypes(*collision_types);
  } else {
    LOG_WARN("MapRefreshCoordinator", "Collision labels unavailable: %s",
             collision_types.status().ToString().c_str());
  }
  // Area graphics ids are reused across worlds; refresh even when the id
  // matches so DW/SW base sheets and palettes do not inherit LW state.
  *ctx_.current_blockset = current_map->area_graphics();

  *ctx_.palette = current_map->current_palette();
  std::array<uint16_t, 8> slot_sheets{};
  for (int slot = 0; slot < 8; ++slot) {
    slot_sheets[slot] = current_map->static_graphics(slot);
  }
  ctx_.tile16_editor->SetSlotSheetIds(slot_sheets);
  // The Tile16 editor rebuilds selected-tile previews from current_gfx_bmp.
  // Keep that source data and any resident 4bpp display overrides aligned with
  // the current map before set_palette() reloads Tile8s and remaps the sheet.
  SyncCurrentGraphicsBitmapForTile16Editor(ctx_, *current_map);
  ctx_.tile16_editor->SetMapDisplayOverride(
      current_map->graphics_display_override().display_words,
      current_map->base_tileset_graphics());
  // Tile16Editor::set_palette refreshes the Tile8 source bitmap with the
  // selected brush palette. Keeping that remap intact makes the source sheet,
  // held Tile8 preview, and painted Tile16 pixels agree after blockset refresh.
  ctx_.tile16_editor->set_palette(*ctx_.palette);
  ctx_.tile16_editor->set_tile8_usage_cache_dirty(true);
  if (ctx_.tile16_editor->blockset_loaded() &&
      !ctx_.tile16_editor->has_pending_changes()) {
    (void)ctx_.tile16_editor->RebuildPreviewFromCurrentGraphics();
  }

  const auto& tile16_data = current_map->current_tile16_blockset();

  SyncTile16BlocksetBitmapForTile16Editor(ctx_, tile16_data, *ctx_.palette);
  gfx::UpdateTilemap(ctx_.renderer, *ctx_.tile16_blockset, tile16_data);
  ctx_.tile16_blockset->atlas.SetPalette(*ctx_.palette);

  // Queue texture update for the atlas
  if (ctx_.tile16_blockset->atlas.texture() &&
      ctx_.tile16_blockset->atlas.is_active()) {
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::UPDATE, &ctx_.tile16_blockset->atlas);
  } else if (!ctx_.tile16_blockset->atlas.texture() &&
             ctx_.tile16_blockset->atlas.is_active()) {
    // Create texture if it doesn't exist yet
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::CREATE, &ctx_.tile16_blockset->atlas);
  }

  return absl::OkStatus();
}

void MapRefreshCoordinator::RefreshOverworldVisualEdit(
    int edited_map, OverworldVisualDirtyKind kind, int shared_id,
    bool reload_graphics, bool reload_palette) {
  if (!ctx_.overworld || !ctx_.maps_bmp) {
    return;
  }
  std::vector<OverworldRefreshMapRef> refs;
  const int count = ctx_.overworld->materialized_map_count();
  refs.reserve(count);
  for (int id = 0; id < count; ++id) {
    const auto* map = ctx_.overworld->overworld_map(id);
    if (!map) {
      continue;
    }
    refs.push_back(OverworldRefreshMapRef{
        id, map->parent(), map->area_size(), map->area_graphics(),
        map->area_palette(), map->main_palette(), map->main_gfx_id()});
  }
  const auto dirty =
      OverworldMapsNeedingRefresh(refs, edited_map, kind, shared_id);
  for (int id : dirty) {
    auto* map = ctx_.overworld->mutable_overworld_map(id);
    if (!map) {
      continue;
    }
    PrepareMapForRefresh(ctx_, map);
    bool rebuilt = false;
    if (reload_graphics) {
      ctx_.overworld->InvalidateMapCache(id);
      map->LoadAreaGraphics();
      if (map->BuildTileset().ok() &&
          BuildMapTiles16GfxForRefresh(ctx_.overworld, map, id).ok() &&
          map->BuildBitmap(MapTilesForMapIndex(ctx_.overworld, id)).ok()) {
        rebuilt = true;
      }
    }
    if (reload_palette) {
      const auto status = map->LoadPalette();
      if (!status.ok()) {
        LOG_ERROR("MapRefreshCoordinator",
                  "Failed to load palette for map %d: %s", id,
                  status.message().data());
      }
    }
    auto& bitmap = (*ctx_.maps_bmp)[id];
    if (rebuilt && !map->bitmap_data().empty()) {
      try {
        if (!bitmap.is_active() || bitmap.width() != kOverworldMapSize ||
            bitmap.height() != kOverworldMapSize) {
          bitmap.Create(kOverworldMapSize, kOverworldMapSize, 8,
                        map->bitmap_data());
        } else {
          bitmap.set_data(map->bitmap_data());
        }
      } catch (const std::bad_alloc& error) {
        LOG_ERROR("MapRefreshCoordinator",
                  "Failed to allocate bitmap for map %d: %s", id, error.what());
        bitmap.set_modified(true);
        continue;
      }
    } else if (!bitmap.is_active() && ctx_.ensure_map_texture) {
      ctx_.ensure_map_texture(id);
    }
    if (bitmap.is_active()) {
      if (!map->current_palette().empty()) {
        bitmap.SetPalette(map->current_palette());
      }
      gfx::Arena::Get().QueueTextureCommand(
          bitmap.texture() ? gfx::Arena::TextureCommandType::UPDATE
                           : gfx::Arena::TextureCommandType::CREATE,
          &bitmap);
      bitmap.set_modified(false);
    } else {
      bitmap.set_modified(true);
    }
    if (ctx_.current_graphics_set) {
      ctx_.current_graphics_set->erase(id);
    }
  }
  if (ctx_.renderer) {
    gfx::Arena::Get().ProcessTextureQueue(ctx_.renderer);
  }
  if ((reload_graphics || reload_palette) && ctx_.tile16_editor) {
    const auto status = RefreshTile16Blockset();
    if (!status.ok() && ctx_.status) {
      *ctx_.status = status;
    }
  }
}

void MapRefreshCoordinator::UpdateBlocksetWithPendingTileChanges() {
  // Skip if blockset not loaded or no pending changes
  if (!*ctx_.map_blockset_loaded) {
    return;
  }

  if (!ctx_.tile16_editor->has_pending_changes()) {
    return;
  }

  // Validate the atlas bitmap before modifying
  if (!ctx_.tile16_blockset->atlas.is_active() ||
      ctx_.tile16_blockset->atlas.vector().empty() ||
      ctx_.tile16_blockset->atlas.width() == 0 ||
      ctx_.tile16_blockset->atlas.height() == 0) {
    return;
  }

  // Calculate tile positions in the atlas (8 tiles per row, each 16x16)
  constexpr int kTilesPerRow = 8;
  constexpr int kTileSize = 16;
  int atlas_width = ctx_.tile16_blockset->atlas.width();
  int atlas_height = ctx_.tile16_blockset->atlas.height();

  bool atlas_modified = false;

  // Iterate through all possible tile IDs to check for modifications
  // Note: This is a brute-force approach; a more efficient method would
  // maintain a list of modified tile IDs
  for (int tile_id = 0; tile_id < zelda3::kNumTile16Individual; ++tile_id) {
    if (!ctx_.tile16_editor->is_tile_modified(tile_id)) {
      continue;
    }

    // Get the pending bitmap for this tile
    const gfx::Bitmap* pending_bmp =
        ctx_.tile16_editor->GetPendingTileBitmap(tile_id);
    if (!pending_bmp || !pending_bmp->is_active() ||
        pending_bmp->vector().empty()) {
      continue;
    }

    // Calculate position in the atlas
    int tile_x = (tile_id % kTilesPerRow) * kTileSize;
    int tile_y = (tile_id / kTilesPerRow) * kTileSize;

    // Validate tile position is within atlas bounds
    if (tile_x + kTileSize > atlas_width || tile_y + kTileSize > atlas_height) {
      continue;
    }

    // Copy pending bitmap data into the atlas at the correct position
    auto& atlas_data = ctx_.tile16_blockset->atlas.mutable_data();
    const auto& pending_data = pending_bmp->vector();

    for (int y = 0; y < kTileSize && y < pending_bmp->height(); ++y) {
      for (int x = 0; x < kTileSize && x < pending_bmp->width(); ++x) {
        int atlas_idx = (tile_y + y) * atlas_width + (tile_x + x);
        int pending_idx = y * pending_bmp->width() + x;

        if (atlas_idx >= 0 && atlas_idx < static_cast<int>(atlas_data.size()) &&
            pending_idx >= 0 &&
            pending_idx < static_cast<int>(pending_data.size())) {
          atlas_data[atlas_idx] = pending_data[pending_idx];
          atlas_modified = true;
        }
      }
    }
  }

  // Only queue texture update if we actually modified something
  if (atlas_modified && ctx_.tile16_blockset->atlas.texture()) {
    ctx_.tile16_blockset->atlas.set_modified(true);
    gfx::Arena::Get().QueueTextureCommand(
        gfx::Arena::TextureCommandType::UPDATE, &ctx_.tile16_blockset->atlas);
  }
}

}  // namespace yaze::editor
