#include "app/editor/graphics/graphics_usage_palette.h"

#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "zelda3/game_data.h"

namespace yaze::editor {
namespace {

GraphicsPaletteSelection FromRole(gfx::SheetRole role) {
  const auto binding = gfx::DefaultBindingFor(role);
  GraphicsPaletteSelection selection;
  selection.group = std::string(binding.palette_group_name);
  selection.palette = binding.default_sub_index;
  selection.row = 0;
  return selection;
}

bool GroupExists(zelda3::GameData* game_data, const std::string& group) {
  if (!game_data || group.empty())
    return false;
  const auto* palettes = game_data->palette_groups.get_group(group);
  return palettes && !palettes->empty();
}

}  // namespace

std::optional<GraphicsPaletteSelection> ResolveUsageDefaultPalette(
    uint16_t sheet_id, zelda3::GameData* game_data,
    const std::optional<zelda3::GfxSheetInventory>& inventory) {
  if (!game_data)
    return std::nullopt;

  // Prefer a dominant consumer role when inventory knows how the sheet is used.
  if (inventory && sheet_id < inventory->sheets.size()) {
    const auto& use = inventory->sheets[sheet_id].usage;
    if (!use.spritesets.empty() || !use.ow_areas_sprite.empty() ||
        !use.rooms_sprite.empty()) {
      auto selection = FromRole(gfx::SheetRole::kSpriteAux1);
      if (GroupExists(game_data, selection.group))
        return selection;
    }
    if (!use.ow_areas_static.empty() || !use.main_blocksets.empty()) {
      // Static OW / main blockset sheets most often read as area aux or main.
      auto selection = FromRole(gfx::SheetRole::kOverworldAreaAux1);
      if (GroupExists(game_data, selection.group))
        return selection;
      selection = FromRole(gfx::SheetRole::kOverworldMain);
      if (GroupExists(game_data, selection.group))
        return selection;
    }
    if (!use.room_blocksets.empty()) {
      auto selection = FromRole(gfx::SheetRole::kDungeonMain);
      if (GroupExists(game_data, selection.group))
        return selection;
    }
  }

  auto selection = FromRole(gfx::RoleForSheetId(sheet_id));
  if (!GroupExists(game_data, selection.group))
    return std::nullopt;
  return selection;
}

absl::Status ApplyUsageDefaultPaletteIfNeeded(
    GraphicsEditorState& state, uint16_t sheet_id,
    const std::optional<zelda3::GfxSheetInventory>& inventory) {
  // Source context owns colors; do not clobber with a freestanding guess.
  if (state.source_context && state.source_context->owner == state.game_data)
    return absl::OkStatus();
  if (state.PreviewPalette(sheet_id) != nullptr)
    return absl::OkStatus();
  if (state.browser_palette)
    return absl::OkStatus();

  auto selection =
      ResolveUsageDefaultPalette(sheet_id, state.game_data, inventory);
  if (!selection)
    return absl::OkStatus();
  return SetGraphicsPreviewPalette(state, sheet_id, *selection);
}

}  // namespace yaze::editor
