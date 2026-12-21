#include "app/editor/graphics/graphics_editor.h"

#include <optional>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/gfx/types/sheet_role.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "app/gfx/types/snes_color.h"
#include "app/gfx/types/snes_palette.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld_map.h"

namespace yaze::editor {

std::optional<GraphicsPaletteSelection> MakeOverworldSlotPaletteSelection(
    const zelda3::OverworldMap& map, int slot,
    std::optional<int> palette_row_override) {
  if (slot < 0 || slot >= 8) {
    return std::nullopt;
  }
  const gfx::SheetRole role = gfx::RoleForBlocksetSlot(slot);
  const int row = palette_row_override.value_or(
      static_cast<int>(gfx::DefaultBindingFor(role).cgram_base_row));
  if (row < 0 || row >= 8) {
    return std::nullopt;
  }
  const int half_offset =
      zelda3::OverworldMap::SlotUsesHighPaletteHalf(slot) ? 8 : 0;
  const auto& colors = map.current_palette();
  if (colors.size() < static_cast<size_t>((row + 1) * 16)) {
    return std::nullopt;
  }
  gfx::SnesPalette full_cgram = colors;
  GraphicsPaletteSelection sel;
  sel.row = row;
  sel.half_offset = half_offset;
  sel.custom_palette = std::move(full_cgram);
  sel.label = absl::StrFormat("Map %02X Slot %d (row %d %s)", map.index(), slot,
                              row, half_offset == 8 ? "HI" : "LO");
  return sel;
}

std::optional<GraphicsPaletteSelection> MakeDungeonSlotPaletteSelection(
    const zelda3::Room& room, int slot, const zelda3::GameData* owner,
    std::optional<int> palette_row_override) {
  if (slot < 0 || slot >= 16) {
    return std::nullopt;
  }
  if (slot < 8) {
    const int row = palette_row_override.value_or(2);
    if (row < 0 || row >= 8) {
      return std::nullopt;
    }
    const int half_offset = room.BackgroundPaletteOffset(slot);
    std::vector<gfx::SnesColor> cgram_colors;
    const auto& rendered = room.rendered_palette();
    if (rendered.size() >= static_cast<size_t>((row + 1) * 16)) {
      cgram_colors.reserve(rendered.size());
      for (const auto& c : rendered) {
        cgram_colors.emplace_back(c.r, c.g, c.b);
      }
    } else {
      const gfx::SnesPalette active = room.ResolveActiveDungeonPalette();
      if (row < 2 || active.empty()) {
        return std::nullopt;
      }
      const auto built = zelda3::BuildDungeonRenderPalette(active);
      cgram_colors.reserve(built.size());
      for (const auto& c : built) {
        cgram_colors.emplace_back(c.r, c.g, c.b);
      }
    }
    if (cgram_colors.size() < static_cast<size_t>((row + 1) * 16)) {
      return std::nullopt;
    }
    GraphicsPaletteSelection sel;
    sel.row = row;
    sel.half_offset = half_offset;
    sel.custom_palette = gfx::SnesPalette(std::move(cgram_colors));
    sel.label = absl::StrFormat("Room %03X Slot %02d (row %d %s)", room.id(),
                                slot, row, half_offset == 8 ? "HI" : "LO");
    return sel;
  }

  if (owner == nullptr) {
    return std::nullopt;
  }
  const int default_row = slot < 12 ? 9 : slot == 12 ? 8 : slot == 13 ? 13 : 14;
  const int row = palette_row_override.value_or(default_row);
  if (row < 8 || row >= 16) {
    return std::nullopt;
  }
  const auto sprite_cgram =
      zelda3::BuildDungeonSpriteRenderPalette(room, owner);
  std::vector<gfx::SnesColor> cgram_colors;
  cgram_colors.reserve(sprite_cgram.size());
  for (const auto& c : sprite_cgram) {
    cgram_colors.emplace_back(c.r, c.g, c.b);
  }
  GraphicsPaletteSelection sel;
  sel.row = row;
  sel.half_offset = 0;
  sel.custom_palette = gfx::SnesPalette(std::move(cgram_colors));
  sel.label = absl::StrFormat("Room %03X Slot %02d (Sprite row %d)", room.id(),
                              slot, row - 8);
  return sel;
}

}  // namespace yaze::editor
