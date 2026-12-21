#include "app/editor/graphics/graphics_usage_palette.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <string_view>

#include "absl/strings/str_format.h"
#include "app/editor/graphics/graphics_palette_preview.h"
#include "app/gfx/resource/arena.h"
#include "app/gfx/types/graphics_sheet_constants.h"
#include "app/gfx/types/sheet_role_palette_table.h"
#include "core/custom_gfx_manifest.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_storage.h"
#include "zelda3/palette_constants.h"

namespace yaze::editor {
namespace {

constexpr const char* kAllPaletteGroupNames[] = {
    "ow_main",      "ow_aux",       "ow_animated",  "dungeon_main",
    "sprites_aux1", "sprites_aux2", "sprites_aux3", "global_sprites",
    "armors",       "swords",       "shields",      "hud",
    "grass",        "3d_object",    "ow_mini_map",
};

std::string ToLowerAscii(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

GraphicsPaletteSelection FromRole(gfx::SheetRole role) {
  const auto binding = gfx::DefaultBindingFor(role);
  GraphicsPaletteSelection selection;
  selection.group = std::string(binding.palette_group_name);
  selection.palette = binding.default_sub_index;
  selection.row = 0;
  return selection;
}

bool GroupExists(const zelda3::GameData* game_data, const std::string& group) {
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
  if (!group || index < 0 || index >= static_cast<int>(group->size())) {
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

gfx::SheetRole InferRoleFromGroupName(std::string_view group_name) {
  if (group_name == "ow_main")
    return gfx::SheetRole::kOverworldGfx;
  if (group_name == "ow_aux")
    return gfx::SheetRole::kOverworldAreaAux1;
  if (group_name == "ow_animated")
    return gfx::SheetRole::kOverworldAnimated;
  if (group_name == "dungeon_main")
    return gfx::SheetRole::kDungeonMain;
  if (group_name == "hud" || group_name == "ow_mini_map")
    return gfx::SheetRole::kHud;
  if (group_name == "sprites_aux1" || group_name == "sprites_aux2" ||
      group_name == "sprites_aux3" || group_name == "global_sprites" ||
      group_name == "armors" || group_name == "swords" ||
      group_name == "shields") {
    return gfx::SheetRole::kSpriteAux1;
  }
  return gfx::SheetRole::kUnclassified;
}

// Determines the dominant Overworld blockset slot (0..7) for `sheet_id` from
// area headers and main blockset tables. Returns -1 when absent.
int DominantOverworldSlotForSheet(uint16_t sheet_id,
                                  const zelda3::GfxSheetInventory& inventory) {
  std::array<int, 8> slot_counts{};
  for (const auto& [area_id, info] : inventory.overworld_areas) {
    (void)area_id;
    for (int slot = 0; slot < 8; ++slot) {
      if (info.static_graphics[slot] == sheet_id) {
        ++slot_counts[slot];
      }
    }
  }
  // Overworld main blocksets sit at indices 0x20..0x24 (32..36).
  for (size_t idx = 0x20; idx < inventory.main_blocksets.size(); ++idx) {
    for (int slot = 0; slot < 8; ++slot) {
      if (inventory.main_blocksets[idx][slot] == sheet_id) {
        ++slot_counts[slot];
      }
    }
  }
  int best_slot = -1;
  int best_count = 0;
  for (int slot = 0; slot < 8; ++slot) {
    if (slot_counts[slot] > best_count) {
      best_count = slot_counts[slot];
      best_slot = slot;
    }
  }
  return best_slot;
}

int CountRoomsUsingSheetInRoomset(uint16_t sheet_id,
                                  const zelda3::GfxSheetInventory& inventory) {
  if (sheet_id >= inventory.sheets.size()) {
    return 0;
  }
  const auto& rbs = inventory.sheets[sheet_id].usage.room_blocksets;
  if (rbs.empty()) {
    return 0;
  }
  int count = 0;
  for (const auto& [room_id, info] : inventory.rooms) {
    (void)room_id;
    if (std::find(rbs.begin(), rbs.end(), static_cast<int>(info.blockset)) !=
        rbs.end()) {
      ++count;
    }
  }
  return count;
}

std::optional<SheetSemanticCategory> CategoryFromAssociationKind(
    std::string_view kind_raw) {
  const std::string kind = ToLowerAscii(kind_raw);
  if (kind.empty()) {
    return std::nullopt;
  }
  if (kind.find("anim") != std::string::npos) {
    return SheetSemanticCategory::kAnimated;
  }
  if (kind.find("hud") != std::string::npos ||
      kind.find("font") != std::string::npos ||
      kind.find("menu") != std::string::npos) {
    return SheetSemanticCategory::kHudFontMenu;
  }
  if (kind.find("spr") != std::string::npos ||
      kind.find("actor") != std::string::npos ||
      kind.find("npc") != std::string::npos ||
      kind.find("enemy") != std::string::npos ||
      kind.find("boss") != std::string::npos) {
    return SheetSemanticCategory::kSprite;
  }
  if (kind.find("dun") != std::string::npos ||
      kind.find("wall") != std::string::npos ||
      kind.find("floor") != std::string::npos) {
    return SheetSemanticCategory::kDungeonWallFloor;
  }
  if (kind.find("ow") != std::string::npos ||
      kind.find("overworld") != std::string::npos ||
      kind.find("terrain") != std::string::npos) {
    return SheetSemanticCategory::kOverworldTerrain;
  }
  if (kind.find("custom") != std::string::npos ||
      kind.find("oracle") != std::string::npos ||
      kind.find("oos") != std::string::npos) {
    return SheetSemanticCategory::kCustomOracle;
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

const char* SheetSemanticCategoryLabel(SheetSemanticCategory category) {
  switch (category) {
    case SheetSemanticCategory::kDungeonWallFloor:
      return "Dungeon Wall/Floor";
    case SheetSemanticCategory::kOverworldTerrain:
      return "Overworld Terrain";
    case SheetSemanticCategory::kSprite:
      return "Sprite";
    case SheetSemanticCategory::kHudFontMenu:
      return "HUD/Font/Menu";
    case SheetSemanticCategory::kAnimated:
      return "Animated";
    case SheetSemanticCategory::kCustomOracle:
      return "Custom/Oracle";
  }
  return "Dungeon Wall/Floor";
}

const char* SheetSemanticCategoryBadge(SheetSemanticCategory category) {
  switch (category) {
    case SheetSemanticCategory::kDungeonWallFloor:
      return "WALL";
    case SheetSemanticCategory::kOverworldTerrain:
      return "OW";
    case SheetSemanticCategory::kSprite:
      return "SPR";
    case SheetSemanticCategory::kHudFontMenu:
      return "HUD";
    case SheetSemanticCategory::kAnimated:
      return "ANIM";
    case SheetSemanticCategory::kCustomOracle:
      return "OOS";
  }
  return "WALL";
}

SheetClassification ClassifyGraphicsSheet(
    uint16_t sheet_id, const zelda3::GameData* game_data,
    const std::optional<zelda3::GfxSheetInventory>& inventory,
    const core::SheetAssociations* sheet_associations) {
  SheetClassification out;
  const auto storage_kind = zelda3::GetGfxSheetStorageKind(sheet_id);
  const bool is_2bpp =
      storage_kind == zelda3::GfxSheetStorageKind::kCompressed2bpp;
  const bool is_raw_3bpp =
      storage_kind == zelda3::GfxSheetStorageKind::kRaw3bpp;
  out.bpp_label = is_2bpp ? "2bpp" : (is_raw_3bpp ? "3bpp (Raw)" : "3bpp");
  out.is_expanded_oracle = (sheet_id >= gfx::kGraphicsSheetWindowBase);

  bool source_is_global = false;
  bool source_is_png = false;
  if (game_data != nullptr && game_data->gfx_sheet_source.has_value() &&
      game_data->gfx_sheet_source->sheets().contains(sheet_id)) {
    const auto& src = game_data->gfx_sheet_source->sheets().at(sheet_id);
    out.is_source_backed = true;
    source_is_global = src.is_global;
    source_is_png = src.is_png;
  }

  if (out.is_source_backed) {
    out.provenance = absl::StrFormat(
        "%s (%s)", source_is_global ? "Expanded $DF-$FE" : "Source Override",
        source_is_png ? "Indexed PNG" : "Text Grid");
  } else if (is_2bpp) {
    out.provenance = "Engine-loaded 2bpp";
  } else if (is_raw_3bpp) {
    out.provenance = "ROM Raw 3bpp";
  } else if (out.is_expanded_oracle) {
    out.provenance = "Expanded OOSG ($DF-$FE)";
  } else {
    out.provenance = "ROM Compressed (LC-LZ2)";
  }

  const core::SheetAssociationEntry* assoc =
      sheet_associations != nullptr ? sheet_associations->Find(sheet_id)
                                    : nullptr;

  // Determine underlying SheetRole from inventory / associations / range.
  int ow_slot = -1;
  int ow_areas_bg = 0;
  int ow_main_blocks = 0;
  int dungeon_main_blocks = 0;
  int dungeon_room_blocks = 0;
  int dungeon_rooms_bg = 0;
  bool has_sprite_usage = false;

  if (inventory.has_value() && sheet_id < inventory->sheets.size()) {
    const auto& use = inventory->sheets[sheet_id].usage;
    ow_slot = DominantOverworldSlotForSheet(sheet_id, *inventory);
    for (int area_id : use.ow_areas_static) {
      const auto it = inventory->overworld_areas.find(area_id);
      if (it == inventory->overworld_areas.end()) {
        ++ow_areas_bg;
        continue;
      }
      bool in_bg_slot = false;
      for (int s = 0; s < 8; ++s) {
        if (it->second.static_graphics[s] == sheet_id) {
          in_bg_slot = true;
          break;
        }
      }
      if (in_bg_slot) {
        ++ow_areas_bg;
      }
    }
    for (int mb : use.main_blocksets) {
      if (mb >= 0x20) {
        ++ow_main_blocks;
      } else {
        ++dungeon_main_blocks;
      }
    }
    dungeon_room_blocks = static_cast<int>(use.room_blocksets.size());
    dungeon_rooms_bg = CountRoomsUsingSheetInRoomset(sheet_id, *inventory);
    has_sprite_usage = !use.spritesets.empty() ||
                       !use.ow_areas_sprite.empty() ||
                       !use.rooms_sprite.empty();
  }

  const bool is_sprite_range =
      sheet_id >= zelda3::kSpriteSheetBase &&
      sheet_id < zelda3::kSpriteSheetBase + zelda3::kSpriteSheetValueCount;
  const bool is_animated_range = (sheet_id >= 0x59 && sheet_id <= 0x5F);

  auto infer_palette_role = [&]() -> gfx::SheetRole {
    if (assoc != nullptr && assoc->default_palette.has_value()) {
      const auto r = InferRoleFromGroupName(assoc->default_palette->group);
      if (r != gfx::SheetRole::kUnclassified) {
        return r;
      }
    }
    if (is_2bpp)
      return gfx::SheetRole::kHud;
    if (is_animated_range || ow_slot == 7)
      return gfx::SheetRole::kOverworldAnimated;
    if (is_sprite_range ||
        (has_sprite_usage && ow_areas_bg == 0 && dungeon_room_blocks == 0)) {
      return gfx::SheetRole::kSpriteAux1;
    }
    if (ow_areas_bg > 0 || ow_main_blocks > 0) {
      if (ow_slot >= 0) {
        return gfx::RoleForBlocksetSlot(ow_slot);
      }
      return gfx::SheetRole::kOverworldAreaAux1;
    }
    if (dungeon_room_blocks > 0 || dungeon_main_blocks > 0) {
      return gfx::SheetRole::kDungeonMain;
    }
    if (sheet_id >= 0x20 && sheet_id <= 0x46) {
      return gfx::SheetRole::kOverworldAreaAux1;
    }
    return gfx::RoleForSheetId(sheet_id);
  };

  // Explicit SheetAssociations classification wins when provided.
  if (assoc != nullptr) {
    if (auto explicit_cat = CategoryFromAssociationKind(assoc->kind)) {
      out.category = *explicit_cat;
      out.role = infer_palette_role();
      out.label = SheetSemanticCategoryLabel(out.category);
      out.short_badge = SheetSemanticCategoryBadge(out.category);
      return out;
    }
  }

  if (is_2bpp) {
    out.category = SheetSemanticCategory::kHudFontMenu;
    out.role = gfx::SheetRole::kHud;
  } else if (out.is_expanded_oracle ||
             (out.is_source_backed && source_is_global)) {
    out.category = SheetSemanticCategory::kCustomOracle;
    out.role = infer_palette_role();
    if (ow_areas_bg > 0 && dungeon_rooms_bg > 0) {
      out.is_shared_with_other_domain = true;
      out.secondary_note = absl::StrFormat("Used in %d OW map(s) & %d room(s)",
                                           ow_areas_bg, dungeon_rooms_bg);
    }
  } else if (is_animated_range ||
             (ow_slot == 7 && ow_areas_bg > 0 && dungeon_room_blocks == 0 &&
              dungeon_main_blocks == 0)) {
    out.category = SheetSemanticCategory::kAnimated;
    out.role = gfx::SheetRole::kOverworldAnimated;
  } else if (is_sprite_range ||
             (has_sprite_usage && ow_areas_bg == 0 &&
              dungeon_room_blocks == 0 && dungeon_main_blocks == 0)) {
    out.category = SheetSemanticCategory::kSprite;
    out.role = gfx::SheetRole::kSpriteAux1;
  } else if (ow_areas_bg > 0 || ow_main_blocks > 0 || dungeon_room_blocks > 0 ||
             dungeon_main_blocks > 0) {
    const int ow_weight = ow_areas_bg + ow_main_blocks * 4;
    const int dun_weight =
        dungeon_rooms_bg + dungeon_room_blocks * 2 + dungeon_main_blocks * 8;
    if (ow_weight > 0 && dun_weight == 0) {
      out.category = SheetSemanticCategory::kOverworldTerrain;
      out.role = ow_slot >= 0 ? gfx::RoleForBlocksetSlot(ow_slot)
                              : gfx::SheetRole::kOverworldAreaAux1;
    } else if (dun_weight > 0 && ow_weight == 0) {
      out.category = SheetSemanticCategory::kDungeonWallFloor;
      out.role = gfx::SheetRole::kDungeonMain;
    } else if (ow_weight > dun_weight) {
      out.category = SheetSemanticCategory::kOverworldTerrain;
      out.role = ow_slot >= 0 ? gfx::RoleForBlocksetSlot(ow_slot)
                              : gfx::SheetRole::kOverworldAreaAux1;
      out.is_shared_with_other_domain = true;
      out.secondary_note =
          dungeon_rooms_bg > 0
              ? absl::StrFormat("Also in %d dungeon room(s)", dungeon_rooms_bg)
              : "Also in dungeon blocksets";
    } else {
      out.category = SheetSemanticCategory::kDungeonWallFloor;
      out.role = gfx::SheetRole::kDungeonMain;
      out.is_shared_with_other_domain = true;
      out.secondary_note =
          absl::StrFormat("Also in %d Overworld map(s)", ow_areas_bg);
    }
  } else if (assoc != nullptr && !assoc->linked_sprites.empty()) {
    out.category = SheetSemanticCategory::kSprite;
    out.role = gfx::SheetRole::kSpriteAux1;
  } else if (assoc != nullptr && !assoc->linked_maps.empty() &&
             assoc->linked_rooms.empty()) {
    out.category = SheetSemanticCategory::kOverworldTerrain;
    out.role = gfx::SheetRole::kOverworldAreaAux1;
  } else if (sheet_id >= 0x20 && sheet_id <= 0x46) {
    out.category = SheetSemanticCategory::kOverworldTerrain;
    out.role = gfx::SheetRole::kOverworldAreaAux1;
  } else {
    out.category = SheetSemanticCategory::kDungeonWallFloor;
    out.role = gfx::SheetRole::kDungeonMain;
  }

  out.label = SheetSemanticCategoryLabel(out.category);
  out.short_badge = SheetSemanticCategoryBadge(out.category);
  return out;
}

std::vector<CuratedPaletteGroup> BuildCuratedPaletteGroups(
    const SheetClassification& classification,
    const zelda3::GameData* game_data) {
  std::vector<const char*> preferred;
  switch (classification.category) {
    case SheetSemanticCategory::kDungeonWallFloor:
      preferred = {"dungeon_main", "ow_animated", "hud"};
      break;
    case SheetSemanticCategory::kOverworldTerrain:
      preferred = {"ow_main", "ow_aux", "ow_animated", "grass", "dungeon_main"};
      break;
    case SheetSemanticCategory::kSprite:
      preferred = {"sprites_aux1",   "sprites_aux2", "sprites_aux3",
                   "global_sprites", "armors",       "swords",
                   "shields",        "3d_object"};
      break;
    case SheetSemanticCategory::kHudFontMenu:
      preferred = {"hud", "ow_mini_map", "armors", "dungeon_main"};
      break;
    case SheetSemanticCategory::kAnimated:
      preferred = {"ow_animated", "ow_main", "ow_aux", "dungeon_main"};
      break;
    case SheetSemanticCategory::kCustomOracle:
      if (classification.role == gfx::SheetRole::kSpriteAux1) {
        preferred = {"sprites_aux1", "sprites_aux2", "sprites_aux3",
                     "global_sprites", "armors"};
      } else if (classification.role == gfx::SheetRole::kDungeonMain) {
        preferred = {"dungeon_main", "ow_aux", "ow_main", "sprites_aux1"};
      } else if (classification.role == gfx::SheetRole::kHud) {
        preferred = {"hud", "ow_mini_map", "dungeon_main"};
      } else {
        preferred = {"ow_aux",       "ow_main",      "ow_animated",
                     "dungeon_main", "sprites_aux1", "global_sprites"};
      }
      break;
  }

  std::vector<CuratedPaletteGroup> result;
  auto try_add = [&](const char* name, bool recommended) {
    if (std::any_of(result.begin(), result.end(),
                    [name](const CuratedPaletteGroup& g) {
                      return g.group_name == name;
                    })) {
      return;
    }
    if (game_data != nullptr && !GroupExists(game_data, name)) {
      return;
    }
    result.push_back({name, core::PaletteCatalog::DefaultGroupDisplayName(name),
                      recommended});
  };

  for (const char* name : preferred) {
    try_add(name, true);
  }
  for (const char* name : kAllPaletteGroupNames) {
    try_add(name, false);
  }
  return result;
}

std::string DescribePaletteEntry(const std::string& group_name,
                                 int palette_index,
                                 const core::PaletteCatalog* palette_catalog,
                                 const zelda3::GameData* game_data) {
  (void)game_data;
  if (group_name.empty()) {
    return absl::StrFormat("$%02X Custom", std::max(0, palette_index));
  }
  return core::PaletteCatalog::FormatPaletteLabel(palette_catalog, group_name,
                                                  palette_index);
}

std::string DescribeSubpaletteRow(const std::string& group_name,
                                  int palette_index, int row_index,
                                  const core::PaletteCatalog* palette_catalog) {
  if (palette_catalog != nullptr && !palette_catalog->HasCustomSubpaletteLabel(
                                        group_name, palette_index, row_index)) {
    if (const auto* entry =
            palette_catalog->FindEntry(group_name, palette_index)) {
      for (const auto& usage : entry->usages) {
        if (usage.obj_row == row_index && !usage.name.empty()) {
          return absl::StrFormat("Row %d: %s", row_index + 1, usage.name);
        }
      }
    }
  }
  return core::PaletteCatalog::FormatSubpaletteLabel(
      palette_catalog, group_name, palette_index, row_index);
}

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

  // 3. Structural 2bpp HUD/font/menu sheets always prefer HUD.
  if (zelda3::GetGfxSheetStorageKind(sheet_id) ==
      zelda3::GfxSheetStorageKind::kCompressed2bpp) {
    auto selection = FromRole(gfx::SheetRole::kHud);
    if (GroupExists(game_data, selection.group))
      return selection;
  }

  // 4. Prefer dominant consumer role when inventory knows how the sheet is used.
  const auto classification =
      ClassifyGraphicsSheet(sheet_id, game_data, inventory, sheet_associations);
  if (inventory && sheet_id < inventory->sheets.size()) {
    const auto& use = inventory->sheets[sheet_id].usage;
    if (classification.category == SheetSemanticCategory::kAnimated) {
      auto selection = FromRole(gfx::SheetRole::kOverworldAnimated);
      if (GroupExists(game_data, selection.group))
        return selection;
    }
    if (classification.category == SheetSemanticCategory::kSprite ||
        (!use.spritesets.empty() || !use.ow_areas_sprite.empty() ||
         !use.rooms_sprite.empty())) {
      // A sheet carries no OBJ palette bits. Without a scene or a project
      // binding use the first global OBJ row from the most common world.
      int light = 0;
      int dark = 0;
      for (int id : use.ow_areas_sprite) {
        if (id >= 0 && id < 0x40)
          ++light;
        if (id >= 0x40 && id < 0x80)
          ++dark;
      }
      const auto& globals = game_data->palette_groups.global_sprites;
      if (!globals.empty()) {
        return GraphicsPaletteSelection{
            .group = "global_sprites",
            .palette = dark > light && globals.size() > 1 ? 1 : 0,
            .row = 0};
      }
      auto selection = FromRole(gfx::SheetRole::kSpriteAux1);
      if (GroupExists(game_data, selection.group))
        return selection;
    }
    if (classification.category == SheetSemanticCategory::kOverworldTerrain ||
        (!use.ow_areas_static.empty() &&
         classification.category != SheetSemanticCategory::kDungeonWallFloor)) {
      const int ow_slot = DominantOverworldSlotForSheet(sheet_id, *inventory);
      const gfx::SheetRole ow_role = ow_slot >= 0
                                         ? gfx::RoleForBlocksetSlot(ow_slot)
                                         : gfx::SheetRole::kOverworldAreaAux1;
      auto selection = FromRole(ow_role);
      if (GroupExists(game_data, selection.group))
        return selection;
      selection = FromRole(gfx::SheetRole::kOverworldAreaAux1);
      if (GroupExists(game_data, selection.group))
        return selection;
      selection = FromRole(gfx::SheetRole::kOverworldMain);
      if (GroupExists(game_data, selection.group))
        return selection;
    }
    if (!use.room_blocksets.empty() || !use.main_blocksets.empty()) {
      auto selection = FromRole(gfx::SheetRole::kDungeonMain);
      if (GroupExists(game_data, selection.group))
        return selection;
    }
  }

  // 5. Role fallback derived from full sheet classification (fixes sprite sheets
  // >= 0x80 and OW sheets 0x20..0x46 vs dungeon sheets).
  if (classification.role != gfx::SheetRole::kUnclassified) {
    auto selection = FromRole(classification.role);
    if (GroupExists(game_data, selection.group))
      return selection;
  }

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

int SeedBrowserDefaultPalettes(
    GraphicsEditorState& state,
    const std::optional<zelda3::GfxSheetInventory>& inventory,
    const core::SheetAssociations* sheet_associations,
    const core::PaletteCatalog* palette_catalog) {
  if (!state.game_data ||
      gfx::Arena::Get().gfx_sheets_owner() != state.game_data) {
    return 0;
  }
  if ((state.source_context &&
       state.source_context->owner == state.game_data) ||
      state.browser_palette.has_value()) {
    return 0;
  }
  int seeded = 0;
  const auto& arena_sheets = gfx::Arena::Get().gfx_sheets();
  for (uint16_t sheet = 0;
       sheet < zelda3::kNumGfxSheets && sheet < arena_sheets.size(); ++sheet) {
    if (!arena_sheets[sheet].is_active() ||
        state.PreviewPalette(sheet) != nullptr) {
      continue;
    }
    if (ApplyUsageDefaultPaletteIfNeeded(state, sheet, inventory,
                                         sheet_associations, palette_catalog)
            .ok() &&
        state.PreviewPalette(sheet) != nullptr) {
      ++seeded;
    }
  }
  return seeded;
}

}  // namespace yaze::editor
