#include "app/editor/graphics/graphics_usage_palette.h"

#include <algorithm>
#include <filesystem>

#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "core/custom_gfx_manifest.h"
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

std::optional<GraphicsPaletteSelection> TryResolveGroupSelection(
    zelda3::GameData* game_data, const std::string& group_name, int index,
    int preferred_row, int half_offset, const std::string& label,
    const std::string& pal_file = {}) {
  if (!GroupExists(game_data, group_name)) {
    return std::nullopt;
  }
  const auto* group = game_data->palette_groups.get_group(group_name);
  if (!group || index < 0 || index >= group->size()) {
    return std::nullopt;
  }
  GraphicsPaletteSelection sel;
  sel.group = group_name;
  sel.palette = index;
  sel.row = std::max(0, preferred_row);
  sel.half_offset = (half_offset == 8) ? 8 : 0;
  sel.pal_file = pal_file;
  sel.label = label;
  if (ResolveGraphicsPreviewPalette(*game_data, sel).ok()) {
    return sel;
  }
  sel.row = 0;
  if (ResolveGraphicsPreviewPalette(*game_data, sel).ok()) {
    return sel;
  }
  return std::nullopt;
}

std::optional<GraphicsPaletteSelection> ResolveFromSheetAssociations(
    uint16_t sheet_id, zelda3::GameData* game_data,
    const core::SheetAssociations* sheet_associations) {
  if (!sheet_associations) {
    return std::nullopt;
  }
  const core::SheetAssociationEntry* entry = sheet_associations->Find(sheet_id);
  if (!entry || !entry->default_palette.has_value()) {
    return std::nullopt;
  }
  const auto& ref = *entry->default_palette;
  const std::string display_label =
      !ref.label.empty() ? ref.label : entry->label;

  std::string resolved_pal_path;
  if (!ref.pal_file.empty()) {
    const std::filesystem::path abs_pal =
        sheet_associations->ResolveAssetPath(ref.pal_file);
    if (!abs_pal.empty()) {
      resolved_pal_path = abs_pal.string();
    }
  }

  if (!ref.group.empty()) {
    if (auto sel = TryResolveGroupSelection(game_data, ref.group, ref.index,
                                            ref.row, ref.half_offset,
                                            display_label, resolved_pal_path)) {
      return sel;
    }
  }

  if (!resolved_pal_path.empty()) {
    auto pal_or = LoadBgr555SnesPaletteFile(resolved_pal_path);
    if (pal_or.ok()) {
      GraphicsPaletteSelection sel;
      sel.group.clear();
      sel.palette = 0;
      sel.row = std::max(0, ref.row);
      sel.half_offset = (ref.half_offset == 8) ? 8 : 0;
      sel.pal_file = resolved_pal_path;
      sel.label = display_label;
      sel.custom_palette = std::move(*pal_or);
      if (ResolveGraphicsPreviewPalette(*game_data, sel).ok()) {
        return sel;
      }
      sel.row = 0;
      if (ResolveGraphicsPreviewPalette(*game_data, sel).ok()) {
        return sel;
      }
    }
  }
  return std::nullopt;
}

std::optional<GraphicsPaletteSelection> ResolveFromPaletteCatalog(
    uint16_t sheet_id, zelda3::GameData* game_data,
    const core::PaletteCatalog* palette_catalog) {
  if (!palette_catalog) {
    return std::nullopt;
  }
  const int target_sheet = static_cast<int>(sheet_id);
  const int sprite_sheet_val = target_sheet >= 0x73 ? target_sheet - 0x73 : -1;

  for (const auto& entry : palette_catalog->entries()) {
    for (const auto& usage : entry.usages) {
      const bool direct_match =
          std::find(usage.sheets.begin(), usage.sheets.end(), target_sheet) !=
          usage.sheets.end();
      const bool sprite_match =
          sprite_sheet_val >= 0 &&
          std::find(usage.sprite_sheets.begin(), usage.sprite_sheets.end(),
                    sprite_sheet_val) != usage.sprite_sheets.end();
      if (!direct_match && !sprite_match) {
        continue;
      }
      const std::string label = usage.name.empty() ? entry.name : usage.name;
      if (auto sel = TryResolveGroupSelection(
              game_data, entry.group, entry.index, usage.obj_row, 0, label)) {
        return sel;
      }
    }
  }
  return std::nullopt;
}

}  // namespace

std::optional<GraphicsPaletteSelection> ResolveUsageDefaultPalette(
    uint16_t sheet_id, zelda3::GameData* game_data,
    const std::optional<zelda3::GfxSheetInventory>& inventory,
    const core::SheetAssociations* sheet_associations,
    const core::PaletteCatalog* palette_catalog) {
  if (!game_data)
    return std::nullopt;

  // 1. Explicit project sheet_associations default_palette.
  if (auto sel = ResolveFromSheetAssociations(sheet_id, game_data,
                                              sheet_associations)) {
    return sel;
  }

  // 2. Project palette_catalog usage matching sprite_sheets (+0x73) or sheets.
  if (auto sel =
          ResolveFromPaletteCatalog(sheet_id, game_data, palette_catalog)) {
    return sel;
  }

  // 3. Prefer a dominant consumer role when inventory knows how the sheet is used.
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

  // 4. Role fallback by sheet ID range.
  auto selection = FromRole(gfx::RoleForSheetId(sheet_id));
  if (!GroupExists(game_data, selection.group))
    return std::nullopt;
  return selection;
}

absl::Status ApplyUsageDefaultPaletteIfNeeded(
    GraphicsEditorState& state, uint16_t sheet_id,
    const std::optional<zelda3::GfxSheetInventory>& inventory,
    const core::SheetAssociations* sheet_associations,
    const core::PaletteCatalog* palette_catalog) {
  // Source context owns colors; do not clobber with a freestanding guess.
  if (state.source_context && state.source_context->owner == state.game_data)
    return absl::OkStatus();
  if (state.PreviewPalette(sheet_id) != nullptr)
    return absl::OkStatus();
  if (state.browser_palette)
    return absl::OkStatus();

  auto selection =
      ResolveUsageDefaultPalette(sheet_id, state.game_data, inventory,
                                 sheet_associations, palette_catalog);
  if (!selection)
    return absl::OkStatus();
  return SetGraphicsPreviewPalette(state, sheet_id, *selection);
}

}  // namespace yaze::editor
