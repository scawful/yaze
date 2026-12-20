#include "app/editor/overworld/overworld_graphics_context.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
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

}  // namespace yaze::editor
