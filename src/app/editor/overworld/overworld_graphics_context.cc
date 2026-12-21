#include "app/editor/overworld/overworld_graphics_context.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "app/editor/graphics/focused_tile_edit.h"
#include "app/editor/graphics/graphics_edit_context.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_map.h"
#include "zelda3/overworld/tile16_metadata.h"

namespace yaze::editor {
namespace {

std::string Tile8FormatNote(const zelda3::OverworldMap& map,
                            const GraphicsEditTarget& target) {
  if (target.is_4bpp_preview) {
    return " Edits update the live [4BPP · 0-15 · Project Preview] buffer.";
  }
  if (map.HasGraphicsPreview()) {
    return " Preview-overridden tiles on this map use [4BPP · 0-15 · Project "
           "Preview].";
  }
  return {};
}

absl::StatusOr<GraphicsEditTarget> MakeOverworldPreviewTarget(
    const zelda3::OverworldMap& map, int tile8_id, int palette_row,
    std::optional<int> quadrant, std::optional<int> tile16_id,
    uint8_t orientation_mask, const zelda3::GameData* owner) {
  if (tile8_id < 0) {
    return absl::UnimplementedError(
        "This Tile8 does not address an overworld preview tile");
  }
  const uint16_t char_id = static_cast<uint16_t>(tile8_id);
  const auto preview_it = map.graphics_preview().find(char_id);
  if (preview_it == map.graphics_preview().end()) {
    return absl::NotFoundError("Tile8 is not in map graphics preview");
  }
  if (palette_row < 0 || palette_row >= 8) {
    return absl::FailedPreconditionError(
        "Selected map palette row is out of range");
  }
  const size_t base = static_cast<size_t>(palette_row) * 16;
  const auto& colors = map.current_palette();
  if (colors.size() < base + 16) {
    return absl::FailedPreconditionError(
        "Selected map palette is not resolved for 4bpp preview");
  }
  std::vector<gfx::SnesColor> display_colors;
  display_colors.reserve(16);
  for (int i = 0; i < 16; ++i) {
    display_colors.push_back(colors[base + i]);
  }
  display_colors[0].set_transparent(true);

  const int slot = tile8_id / 64;
  uint16_t sheet_id = 0;
  if (slot >= 0 && slot < 8 && map.GraphicsSlotHasSource(slot) &&
      map.static_graphics(slot) < zelda3::kNumGfxSheets) {
    sheet_id = map.static_graphics(slot);
  }
  std::string label;
  if (tile16_id.has_value() && quadrant.has_value()) {
    label = absl::StrFormat(
        "Tile16 %03X / quadrant %d / tile %03X / 4bpp preview / row %d [0-15]",
        *tile16_id, *quadrant + 1, tile8_id, palette_row);
  } else {
    label = absl::StrFormat("Tile8 %03X / 4bpp preview / row %d [0-15]",
                            tile8_id, palette_row);
  }
  GraphicsEditTarget target{
      .sheet_id = sheet_id,
      .tile_index = static_cast<uint16_t>(tile8_id % 64),
      .label = std::move(label),
      .palette = gfx::SnesPalette(display_colors),
      .source_orientation_mask = orientation_mask,
      .palette_address_limitation =
          "4bpp project preview uses full 16-color row [0-15]; edit palette "
          "colors via Area Palette.",
      .is_4bpp_preview = true,
      .preview_character_id = char_id,
      .preview_pixels = preview_it->second,
  };
  (void)owner;
  return target;
}

}  // namespace

// This page uses a copied renderer. Its template index is never a destination.
static absl::StatusOr<GraphicsEditContext> PhysicalQuadrant(
    const zelda3::OverworldMap& source, const gfx::Tile16& tile,
    int quadrant, const zelda3::GameData* owner) {
  const auto& info = zelda3::Tile16QuadrantInfo(tile, quadrant);
  if (gfx::TileInfoToWord(info) != gfx::TileInfoToWord(tile.tiles_info[quadrant]))
    return absl::FailedPreconditionError("Tile definition and rendered quadrant disagree");
  const auto backing = source.GraphicsSourceForCharacter(info.id_);
  using Kind = zelda3::OverworldMap::GraphicsCharacterSource::Kind;
  if (backing.slot >= 8 ||
      (backing.kind != Kind::kSheet && backing.kind != Kind::kAnimatedSheet) ||
      backing.sheet < 0 || backing.sheet >= zelda3::kNumGfxSheets ||
      !owner->sheet_store.HasSheet(backing.sheet) ||
      zelda3::GetGfxSheetStorageKind(backing.sheet) ==
          zelda3::GfxSheetStorageKind::kCompressed2bpp)
    return absl::FailedPreconditionError("No editable 3bpp source");
  const uint16_t sheet = backing.sheet;
  const int start = info.palette_ * 16 + (backing.high_palette_half ? 8 : 0);
  const auto& colors = source.current_palette();
  if (info.palette_ >= 8 || start + 8 > static_cast<int>(colors.size()))
    return absl::FailedPreconditionError("palette unavailable");
  GraphicsEditContext ctx;
  ctx.owner = owner;
  ctx.resolved.graphics_loaded = true;
  ctx.resolved.palette_colors_resolved = true;
  ctx.limitation = "Edits affect shared sheet pixels. Layout stays separate.";
  GraphicsEditTarget target;
  target.sheet_id = sheet;
  target.tile_index = info.id_ % 64;
  target.label = absl::StrFormat(
      "%s slot %d / sheet $%02X / tile $%02X / 3bpp / row %d %s",
      backing.kind == Kind::kAnimatedSheet ? "Animated" : "Static",
      backing.slot, sheet, target.tile_index, info.palette_,
      backing.high_palette_half ? "right" : "left");
  for (int i = 0; i < 8; ++i)
    target.palette.AddColor(colors[start + i]);
  target.source_orientation_mask =
      1 << ((info.horizontal_mirror_ ? 1 : 0) | (info.vertical_mirror_ ? 2 : 0));
  ctx.targets.push_back(std::move(target));
  ctx.pattern_width = ctx.pattern_height = 8;
  ctx.pattern_cells.push_back({0, 0, 0, bool(info.horizontal_mirror_),
                               bool(info.vertical_mirror_)});
  return ctx;
}

absl::StatusOr<GraphicsEditContext> MakeMinishGraphicsContext(
    const zelda3::OverworldMap& source, const gfx::Tile16& tile,
    int page, int tile_id, int quadrant, const zelda3::GameData* owner) {
  if (!owner || source.game_data() != owner ||
      page < zelda3::kMinishFirstArea ||
      page >= zelda3::kMinishFirstArea + zelda3::kMinishAreaCount ||
      tile_id < 0 || tile_id >= zelda3::kNumTile16Individual ||
      quadrant < 0 || quadrant >= 4)
    return absl::InvalidArgumentError("Invalid Minish source or quadrant");
  auto result = PhysicalQuadrant(source, tile, quadrant, owner);
  if (!result.ok())
    return result.status();
  auto& ctx = *result;
  ctx.label = absl::StrFormat("Minish $%02X / Tile16 $%03X / quadrant %d",
                              page, tile_id, quadrant + 1);
  ctx.nav_summary = ctx.label;
  ctx.resolved.surface = "minish";
  ctx.resolved.id = page;
  return result;
}

absl::StatusOr<GraphicsEditContext> MakeSubscreenGraphicsContext(
    const zelda3::OverworldMap& source, const gfx::Tile16& tile,
    int overlay, bool background, int tile_id, int quadrant,
    const zelda3::GameData* owner) {
  if (!owner || source.game_data() != owner || overlay < 0 ||
      overlay > 65535 || overlay == 0xff || tile_id < 0 ||
      tile_id >= zelda3::kNumTile16Individual || quadrant < 0 || quadrant > 3)
    return absl::InvalidArgumentError("Invalid subscreen source or quadrant");
  if (source.graphics_display_override().display_words.contains(
          static_cast<uint16_t>(tile_id)))
    return absl::FailedPreconditionError("Resolve the display override first");
  auto result = PhysicalQuadrant(source, tile, quadrant, owner);
  if (!result.ok())
    return result.status();
  result->resolved.surface = "relocated";
  result->resolved.id = overlay;
  result->resolved.parent_id = source.index();
  result->label = absl::StrFormat(
      "Host $%02X / %s $%02X / Tile16 $%03X / quadrant %d",
      source.index(), background ? "Background" : "Foreground",
      overlay, tile_id, quadrant + 1);
  result->nav_summary = result->label;
  return result;
}

// Resolve the raw sheet pixel source of one Tile16 quadrant. The map must be
// the selected, built screen: its static slots and palette already include
// parent-area, special-world, and alternate-palette resolution. Sheet pixels
// remain owned by GameData::sheet_store; these colors are display metadata.
absl::StatusOr<GraphicsEditTarget> ResolveOverworldQuadrantTarget(
    const zelda3::OverworldMap& map, const gfx::Tile16& tile16, int tile16_id,
    int quadrant, const zelda3::GameData* owner) {
  if (owner == nullptr || (map.game_data() && map.game_data() != owner)) {
    return absl::FailedPreconditionError(
        "Overworld graphics session is missing or mismatched");
  }
  if (quadrant < 0 || quadrant >= 4 || tile16_id < 0 ||
      tile16_id >= zelda3::kNumTile16Individual) {
    return absl::InvalidArgumentError("Invalid Tile16 quadrant");
  }
  gfx::TileInfo tile = zelda3::Tile16QuadrantInfo(tile16, quadrant);
  if (const auto override_it =
          map.graphics_display_override().display_words.find(
              static_cast<uint16_t>(tile16_id));
      override_it != map.graphics_display_override().display_words.end()) {
    tile = gfx::WordToTileInfo(override_it->second[quadrant]);
  }
  const uint8_t orientation_mask =
      static_cast<uint8_t>(1 << ((tile.horizontal_mirror_ ? 1 : 0) |
                                 (tile.vertical_mirror_ ? 2 : 0)));
  if (map.graphics_preview().contains(static_cast<uint16_t>(tile.id_))) {
    return MakeOverworldPreviewTarget(map, tile.id_, tile.palette_, quadrant,
                                      tile16_id, orientation_mask, owner);
  }
  if (tile.id_ >= 8 * 64) {
    return absl::UnimplementedError(
        "This Tile16 quadrant does not address an overworld background sheet");
  }
  const int slot = tile.id_ / 64;
  const int tile_index = tile.id_ % 64;
  if (slot == 7 && tile_index < 32) {
    return absl::UnimplementedError(
        "Animated slot 7 tiles need an explicit frame source");
  }
  const uint16_t sheet = map.static_graphics(slot);
  if (!map.GraphicsSlotHasSource(slot) || sheet >= zelda3::kNumGfxSheets ||
      zelda3::GetGfxSheetStorageKind(sheet) ==
          zelda3::GfxSheetStorageKind::kCompressed2bpp ||
      !owner->sheet_store.HasSheet(sheet)) {
    return absl::UnimplementedError(
        "This quadrant has no loaded editable 3bpp sheet");
  }

  // BuildTileset adds $88 to slots 0, 3, 4, and 5. BuildTiles16Gfx masks
  // with $0F and adds the quadrant's palette row. Thus raw pixel indices 0-7
  // resolve to the right palette half for those slots, left for the others.
  const bool right = slot == 0 || slot == 3 || slot == 4 || slot == 5;
  const size_t base = static_cast<size_t>(tile.palette_) * 16 + (right ? 8 : 0);
  const auto& colors = map.current_palette();
  if (tile.palette_ >= 8 || colors.size() < base + 8) {
    return absl::FailedPreconditionError(
        "Selected map palette is not resolved");
  }
  std::vector<gfx::SnesColor> display_colors;
  display_colors.reserve(8);
  for (int i = 0; i < 8; ++i) {
    display_colors.push_back(colors[base + i]);
  }
  GraphicsEditTarget target{
      .sheet_id = sheet,
      .tile_index = static_cast<uint16_t>(tile_index),
      .label = absl::StrFormat(
          "Tile16 %03X / quadrant %d / tile %03X / slot %d / sheet %02X / "
          "row %d %s",
          tile16_id, quadrant + 1, tile.id_, slot, sheet, tile.palette_,
          right ? "right" : "left"),
      .palette = gfx::SnesPalette(display_colors),
      .source_orientation_mask =
          static_cast<uint8_t>(1 << ((tile.horizontal_mirror_ ? 1 : 0) |
                                     (tile.vertical_mirror_ ? 2 : 0))),
  };
  if (map.game_data() == owner) {
    ResolveGraphicsPaletteAddressing(target, owner, map.palette_addresses(),
                                     tile.palette_, right ? 8 : 0);
  }
  return target;
}

absl::StatusOr<GraphicsEditContext> MakeOverworldGraphicsEditContext(
    const zelda3::OverworldMap& map, const gfx::Tile16& tile16, int tile16_id,
    int quadrant, const zelda3::GameData* owner) {
  auto target =
      ResolveOverworldQuadrantTarget(map, tile16, tile16_id, quadrant, owner);
  if (!target.ok()) {
    return target.status();
  }
  GraphicsEditContext context;
  context.owner = owner;
  context.label = absl::StrFormat(
      "Map %02X (area %02X) / Tile16 %03X / quadrant %d / palette %02X",
      map.index(), map.parent(), tile16_id, quadrant + 1,
      map.render_main_palette());
  context.limitation =
      "Map assignments are captured on entry; reopen from the overworld "
      "after changing assignments." +
      Tile8FormatNote(map, *target);
  context.resolved = zelda3::DescribeOverworldGraphicsContext(map);
  // Target zero is the selected quadrant, which need not be top left.
  // Keep the spatial mapping even when an animated neighbor is omitted.
  context.pattern_width = context.pattern_height = 16;
  auto add_quadrant = [&](int q, GraphicsEditTarget resolved) {
    const auto mask = resolved.source_orientation_mask;
    context.pattern_cells.push_back({q % 2, q / 2, context.targets.size(),
                                     (mask & 0x0A) != 0, (mask & 0x0C) != 0});
    context.targets.push_back(std::move(resolved));
  };
  add_quadrant(quadrant, std::move(*target));
  // Focus the requested quadrant, but keep the rest of this Tile16 available
  // without another trip through the source editor. Each quadrant retains its
  // own palette and orientation, even when two use the same physical tile.
  for (int other = 0; other < 4; ++other) {
    if (other == quadrant) {
      continue;
    }
    auto neighbor =
        ResolveOverworldQuadrantTarget(map, tile16, tile16_id, other, owner);
    if (!neighbor.ok()) {
      if (neighbor.status().code() != absl::StatusCode::kUnimplemented) {
        return neighbor.status();
      }
      context.limitation +=
          absl::StrFormat(" Quadrant %d is omitted: %s.", other + 1,
                          neighbor.status().message());
      continue;
    }
    add_quadrant(other, std::move(*neighbor));
  }
  return context;
}

absl::StatusOr<GraphicsEditTarget> ResolveOverworldTile8Target(
    const zelda3::OverworldMap& map, int tile8_id, int palette_row,
    const zelda3::GameData* owner) {
  if (owner == nullptr || (map.game_data() && map.game_data() != owner)) {
    return absl::FailedPreconditionError(
        "Overworld graphics session is missing or mismatched");
  }
  const int clamped_row = std::clamp(palette_row, 0, 7);
  if (tile8_id >= 0 &&
      map.graphics_preview().contains(static_cast<uint16_t>(tile8_id))) {
    return MakeOverworldPreviewTarget(map, tile8_id, clamped_row, std::nullopt,
                                      std::nullopt, 1, owner);
  }
  if (tile8_id < 0 || tile8_id >= 8 * 64) {
    return absl::UnimplementedError(
        "This Tile8 does not address an overworld background sheet");
  }
  const int slot = tile8_id / 64;
  const int tile_index = tile8_id % 64;
  if (slot == 7 && tile_index < 32) {
    return absl::UnimplementedError(
        "Animated slot 7 tiles need an explicit frame source");
  }
  const uint16_t sheet = map.static_graphics(slot);
  if (!map.GraphicsSlotHasSource(slot) || sheet >= zelda3::kNumGfxSheets ||
      zelda3::GetGfxSheetStorageKind(sheet) ==
          zelda3::GfxSheetStorageKind::kCompressed2bpp ||
      !owner->sheet_store.HasSheet(sheet)) {
    return absl::UnimplementedError(
        "This Tile8 has no loaded editable 3bpp sheet");
  }
  const bool right = slot == 0 || slot == 3 || slot == 4 || slot == 5;
  const size_t base = static_cast<size_t>(clamped_row) * 16 + (right ? 8 : 0);
  const auto& colors = map.current_palette();
  if (colors.size() < base + 8) {
    return absl::FailedPreconditionError(
        "Selected map palette is not resolved");
  }
  std::vector<gfx::SnesColor> display_colors;
  display_colors.reserve(8);
  for (int i = 0; i < 8; ++i) {
    display_colors.push_back(colors[base + i]);
  }
  GraphicsEditTarget target{
      .sheet_id = sheet,
      .tile_index = static_cast<uint16_t>(tile_index),
      .label = absl::StrFormat("Tile8 %03X / slot %d / sheet %02X / row %d %s",
                               tile8_id, slot, sheet, clamped_row,
                               right ? "right" : "left"),
      .palette = gfx::SnesPalette(display_colors),
      .source_orientation_mask = 1,
  };
  if (map.game_data() == owner) {
    ResolveGraphicsPaletteAddressing(target, owner, map.palette_addresses(),
                                     clamped_row, right ? 8 : 0);
  }
  return target;
}

absl::StatusOr<GraphicsEditContext> MakeOverworldTile8GraphicsEditContext(
    const zelda3::OverworldMap& map, int tile8_id, int palette_row,
    const zelda3::GameData* owner) {
  auto target = ResolveOverworldTile8Target(map, tile8_id, palette_row, owner);
  if (!target.ok()) {
    return target.status();
  }
  GraphicsEditContext context;
  context.owner = owner;
  context.label = absl::StrFormat(
      "Map %02X (area %02X) / Tile8 %03X / sheet %02X / palette %02X",
      map.index(), map.parent(), tile8_id, target->sheet_id,
      map.render_main_palette());
  context.limitation =
      "Map assignments are captured on entry; reopen from the overworld "
      "after changing assignments." +
      Tile8FormatNote(map, *target);
  context.resolved = zelda3::DescribeOverworldGraphicsContext(map);
  context.targets.push_back(std::move(*target));
  return context;
}

absl::StatusOr<OverworldPaletteTarget> ResolveOverworldPaletteTarget(
    const zelda3::OverworldMap& map, std::optional<gfx::Tile16> tile16,
    int quadrant, const zelda3::GameData* owner) {
  if (owner == nullptr || (map.game_data() && map.game_data() != owner)) {
    return absl::FailedPreconditionError(
        "Overworld palette session is missing or mismatched");
  }
  if (tile16.has_value() && quadrant >= 0 && quadrant < 4) {
    const auto& tile = zelda3::Tile16QuadrantInfo(*tile16, quadrant);
    if (tile.id_ < 8 * 64 && tile.palette_ < 8) {
      const int slot = tile.id_ / 64;
      const bool right = slot == 0 || slot == 3 || slot == 4 || slot == 5;
      const size_t base =
          static_cast<size_t>(tile.palette_) * 16 + (right ? 8 : 0);
      const auto& addresses = map.palette_addresses();
      for (int offset = 1; offset < 8; ++offset) {
        const size_t idx = base + static_cast<size_t>(offset);
        if (idx >= addresses.size() || !addresses[idx].has_value()) {
          continue;
        }
        const std::string group =
            zelda3::PaletteAddressGroupName(addresses[idx]->group);
        if (group == "ow_main" || group == "ow_aux" || group == "ow_animated") {
          return OverworldPaletteTarget{
              .group_name = group,
              .palette_index = addresses[idx]->palette_index,
              .color_index = addresses[idx]->color_index,
              .window_id = "palette." + group,
          };
        }
      }
    }
  }
  return OverworldPaletteTarget{
      .group_name = "ow_main",
      .palette_index = map.render_main_palette(),
      .color_index = -1,
      .window_id = "palette.ow_main",
  };
}

std::vector<int> UsedTile16IdsOnMap(
    const std::vector<std::vector<uint16_t>>& world_tiles, int map_id) {
  std::vector<int> ids;
  const int world = zelda3::WorldForOverworldMap(map_id);
  const int local = map_id - world * 0x40;
  if (local < 0) {
    return ids;
  }
  const int x0 = (local % 8) * 32;
  const int y0 = (local / 8) * 32;
  for (int x = x0; x < x0 + 32; ++x) {
    if (x >= static_cast<int>(world_tiles.size())) {
      break;
    }
    const auto& column = world_tiles[x];
    for (int y = y0; y < y0 + 32 && y < static_cast<int>(column.size()); ++y) {
      ids.push_back(column[y]);
    }
  }
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  return ids;
}

int StepOverworldMapId(int map_id, int delta, int map_count) {
  const int world = zelda3::WorldForOverworldMap(map_id);
  const int first = world * 0x40;
  const int last = std::min(first + 0x40, map_count);
  if (delta == 0 || map_id < first || map_id >= last) {
    return map_id;
  }
  const int span = last - first;
  const int step = delta > 0 ? 1 : -1;
  return first + ((map_id - first + step) % span + span) % span;
}

std::optional<OverworldNavState> PickOverworldPreviewPixel(
    const std::vector<std::vector<uint16_t>>& world_tiles, int map_id, int px,
    int py, int tile16_count) {
  if (px < 0 || py < 0 || px >= 512 || py >= 512) {
    return std::nullopt;
  }
  const int world = zelda3::WorldForOverworldMap(map_id);
  const int local = map_id - world * 0x40;
  if (local < 0) {
    return std::nullopt;
  }
  const int x = (local % 8) * 32 + px / 16;
  const int y = (local / 8) * 32 + py / 16;
  if (x >= static_cast<int>(world_tiles.size()) ||
      y >= static_cast<int>(world_tiles[x].size())) {
    return std::nullopt;
  }
  const int tile = world_tiles[x][y];
  if (tile < 0 || tile >= tile16_count) {
    return std::nullopt;
  }
  OverworldNavState state;
  state.map_id = map_id;
  state.tile16_id = tile;
  state.quadrant = (py % 16 >= 8 ? 2 : 0) + (px % 16 >= 8 ? 1 : 0);
  return state;
}

absl::StatusOr<OverworldNavState> ResolveOverworldNavigation(
    const OverworldNavState& current, const GraphicsNavRequest& request,
    const std::vector<std::vector<uint16_t>>& world_tiles, int map_count,
    int tile16_count) {
  OverworldNavState next = current;
  switch (request.kind) {
    case GraphicsNavRequest::Kind::kStepMap:
      next.map_id =
          StepOverworldMapId(current.map_id, request.delta, map_count);
      return next;
    case GraphicsNavRequest::Kind::kStepQuadrant:
      if (request.delta == 0) {
        return next;
      }
      next.quadrant =
          ((current.quadrant + (request.delta > 0 ? 1 : -1)) % 4 + 4) % 4;
      return next;
    case GraphicsNavRequest::Kind::kStepTile16: {
      std::vector<int> valid;
      for (int id : UsedTile16IdsOnMap(world_tiles, current.map_id)) {
        if (id >= 0 && id < tile16_count) {
          valid.push_back(id);
        }
      }
      const auto stepped = focused_tile::StepInSortedIds(
          valid, current.tile16_id, request.delta);
      if (!stepped) {
        return absl::NotFoundError("No Tile16s are used on this map");
      }
      next.tile16_id = *stepped;
      return next;
    }
    case GraphicsNavRequest::Kind::kPickPreviewPixel: {
      const auto picked = PickOverworldPreviewPixel(
          world_tiles, current.map_id, request.x, request.y, tile16_count);
      if (!picked) {
        return absl::OutOfRangeError("No Tile16 under that map position");
      }
      return *picked;
    }
    case GraphicsNavRequest::Kind::kStepPalette:
    case GraphicsNavRequest::Kind::kSetPalette:
    case GraphicsNavRequest::Kind::kCancelPalette:
    case GraphicsNavRequest::Kind::kApplyPalette:
    case GraphicsNavRequest::Kind::kRefresh:
      return absl::InvalidArgumentError(
          "Palette requests do not change the focused position");
  }
  return absl::InvalidArgumentError("Unknown navigation request");
}

gfx::Tile16 WithOverworldQuadrantPalette(gfx::Tile16 tile, int quadrant,
                                         int row) {
  if (quadrant >= 0 && quadrant < 4 && row >= 0 && row < 8) {
    zelda3::SetTile16QuadrantPalette(&tile, quadrant,
                                     static_cast<uint8_t>(row));
  }
  return tile;
}

std::optional<int> ResolveOverworldPalettePreview(
    int saved_row, std::optional<int> preview_row,
    const GraphicsNavRequest& request) {
  const int shown = preview_row.value_or(saved_row);
  std::optional<int> next;
  switch (request.kind) {
    case GraphicsNavRequest::Kind::kStepPalette:
      if (request.delta == 0) {
        next = preview_row;
      } else {
        next = ((shown + (request.delta > 0 ? 1 : -1)) % 8 + 8) % 8;
      }
      break;
    case GraphicsNavRequest::Kind::kSetPalette:
      next = (request.x >= 0 && request.x < 8) ? std::optional<int>(request.x)
                                               : preview_row;
      break;
    default:  // Cancel, Apply (after it wrote) and everything else.
      return std::nullopt;
  }
  if (next && *next == saved_row) {
    return std::nullopt;  // the saved row is not a preview
  }
  return next;
}

int CountTile16UsesOnMap(const std::vector<std::vector<uint16_t>>& world_tiles,
                         int map_id, int tile16_id) {
  const int world = zelda3::WorldForOverworldMap(map_id);
  const int local = map_id - world * 0x40;
  if (local < 0) {
    return 0;
  }
  const int x0 = (local % 8) * 32;
  const int y0 = (local / 8) * 32;
  int count = 0;
  for (int x = x0; x < x0 + 32 && x < static_cast<int>(world_tiles.size());
       ++x) {
    for (int y = y0; y < y0 + 32 && y < static_cast<int>(world_tiles[x].size());
         ++y) {
      count += world_tiles[x][y] == tile16_id ? 1 : 0;
    }
  }
  return count;
}

GraphicsPaletteView BuildOverworldPaletteView(const zelda3::OverworldMap& map,
                                              const gfx::Tile16& saved_tile,
                                              int tile16_id, int quadrant,
                                              std::optional<int> preview_row,
                                              int uses_on_map,
                                              const zelda3::GameData* owner) {
  GraphicsPaletteView view;
  const int saved =
      zelda3::Tile16QuadrantInfo(saved_tile, quadrant).palette_ & 7;
  view.saved = saved;
  view.shown = preview_row.value_or(saved);
  view.dirty = view.shown != saved;
  if (map.graphics_display_override().display_words.contains(
          static_cast<uint16_t>(tile16_id))) {
    view.unavailable_reason =
        "Palette preview is unavailable: this Tile16 shows a display override.";
    return view;
  }
  for (int row = 0; row < 8; ++row) {
    const auto target = ResolveOverworldQuadrantTarget(
        map, WithOverworldQuadrantPalette(saved_tile, quadrant, row), tile16_id,
        quadrant, owner);
    if (!target.ok()) {
      view.unavailable_reason =
          std::string("Palette preview is unavailable: ") +
          std::string(target.status().message());
      return view;
    }
    const size_t count = std::min<size_t>(target->palette.size(), 16);
    if (row == 0) {
      view.swatch_count = count > 8 ? 16 : 8;
    }
    for (size_t i = 0; i < count && i < static_cast<size_t>(view.swatch_count);
         ++i) {
      const auto rgb = target->palette[i].rgb();
      const auto channel = [](float v) {
        return static_cast<uint32_t>(std::clamp(v, 0.0f, 255.0f));
      };
      view.rows[row][i] = 0xFF000000u | (channel(rgb.z) << 16) |
                          (channel(rgb.y) << 8) | channel(rgb.x);
    }
  }
  view.available = true;
  view.scope =
      absl::StrFormat("Applies to every use of Tile16 $%03X (%d on this map)",
                      tile16_id, uses_on_map);
  return view;
}

PaletteHistoryRecord PaletteHistoryLink::RecordApply(size_t undo_depth,
                                                     std::string description) {
  live.erase(std::remove_if(live.begin(), live.end(),
                            [&](const PaletteHistoryRecord& r) {
                              return r.undo_depth >= undo_depth;
                            }),
             live.end());
  PaletteHistoryRecord record;
  record.undo_depth = undo_depth;
  record.description = std::move(description);
  record.id = next_id++;
  live.push_back(record);
  return record;
}

void PaletteHistoryLink::Observe() {
  if (history == nullptr) {
    live.clear();
    return;
  }
  live.erase(std::remove_if(live.begin(), live.end(),
                            [&](const PaletteHistoryRecord& r) {
                              if (!r.undone) {
                                // Resident on the undo stack: it can only have been vacated.
                                return history->UndoStackSize() < r.undo_depth;
                              }
                              // Undone by its marker: it must still sit in the redo stack, at
                              // (depth - undo size) from the top. Deeper applies undone with it
                              // stay listed. A native redo or a new edit makes it inert.
                              const size_t undo_size = history->UndoStackSize();
                              return undo_size >= r.undo_depth ||
                                     history->RedoStackSize() <
                                         r.undo_depth - undo_size;
                            }),
             live.end());
}

PaletteHistoryRecord* PaletteHistoryLink::Find(uint64_t id) {
  for (auto& record : live) {
    if (record.id == id)
      return &record;
  }
  return nullptr;
}

PaletteHistoryState ClassifyPaletteHistory(const UndoManager& history,
                                           const PaletteHistoryRecord& record,
                                           bool redo) {
  const size_t undo_size = history.UndoStackSize();
  if (!redo) {
    if (undo_size < record.undo_depth) {
      return PaletteHistoryState::kStale;  // cleared, reloaded or evicted
    }
    if (undo_size > record.undo_depth) {
      return PaletteHistoryState::kBlocked;  // newer source edits on top
    }
    return history.GetUndoDescription() == record.description
               ? PaletteHistoryState::kReady
               : PaletteHistoryState::kStale;  // a different step took its slot
  }
  // Redo: the step was undone, so it is the top redo entry and the undo stack
  // is exactly one shorter. Any new source edit clears the redo stack.
  if (!history.CanRedo() || undo_size + 1 != record.undo_depth ||
      history.GetRedoDescription() != record.description) {
    return PaletteHistoryState::kStale;
  }
  return PaletteHistoryState::kReady;
}

namespace {

class AppliedPaletteStep final : public UndoAction {
 public:
  AppliedPaletteStep(std::weak_ptr<PaletteHistoryLink> link,
                     PaletteHistoryRecord record, std::string label)
      : link_(std::move(link)),
        record_(std::move(record)),
        label_(std::move(label)) {}

  absl::Status Undo() override { return Step(false); }
  absl::Status Redo() override { return Step(true); }
  std::string Description() const override { return label_; }

 private:
  absl::Status Step(bool redo) {
    const auto link = link_.lock();
    if (!link || link->history == nullptr) {
      return absl::OkStatus();  // source session is gone: nothing to move
    }
    if (link->prepare) {
      const absl::Status prepared = link->prepare();
      if (!prepared.ok()) {
        return prepared;
      }
    }
    link->Observe();
    PaletteHistoryRecord* resident = link->Find(record_.id);
    if (resident == nullptr) {
      // Vacated or replaced (for example Apply A, undo A in the source, Apply
      // B at the same depth with the same description). Never touch it.
      return absl::OkStatus();
    }
    switch (ClassifyPaletteHistory(*link->history, *resident, redo)) {
      case PaletteHistoryState::kStale:
        return absl::OkStatus();  // can never match again; never pop others
      case PaletteHistoryState::kBlocked:
        return absl::FailedPreconditionError(
            "Newer Overworld edits sit above this palette step. Undo them in "
            "the Overworld first.");
      case PaletteHistoryState::kReady:
        break;
    }
    const absl::Status moved =
        redo ? link->history->Redo() : link->history->Undo();
    if (!moved.ok()) {
      return moved;
    }
    resident->undone = !redo;
    ++link->epoch;
    if (link->finished) {
      link->finished();
    }
    return absl::OkStatus();
  }

  std::weak_ptr<PaletteHistoryLink> link_;
  PaletteHistoryRecord record_;
  std::string label_;
};

}  // namespace

std::unique_ptr<UndoAction> MakeAppliedPaletteStep(
    std::weak_ptr<PaletteHistoryLink> link, PaletteHistoryRecord record,
    std::string label) {
  return std::make_unique<AppliedPaletteStep>(
      std::move(link), std::move(record), std::move(label));
}

std::string FormatOverworldNavSummary(const OverworldNavState& state) {
  static constexpr const char* kQuadrants[] = {"TL", "TR", "BL", "BR"};
  return absl::StrFormat("Map $%02X / Tile16 $%03X / %s", state.map_id,
                         state.tile16_id,
                         kQuadrants[((state.quadrant % 4) + 4) % 4]);
}

}  // namespace yaze::editor
