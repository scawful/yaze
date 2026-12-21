#include "zelda3/dungeon/graphics_kit_index.h"

#include <algorithm>
#include <set>
#include <unordered_map>

#include "absl/strings/str_format.h"
#include "hacks/oracle/abyss_gbc_style.h"
#include "rom/rom.h"
#include "zelda3/dungeon/dungeon_limits.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/dungeon_wall_kit_metadata.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_default_entrance.h"
#include "zelda3/game_data.h"
#include "zelda3/gfx_sheet_inventory.h"
#include "zelda3/gfx_sheet_storage.h"

namespace yaze::zelda3 {
namespace {

void SortAndDeduplicate(std::vector<int>& values) {
  std::sort(values.begin(), values.end());
  values.erase(std::unique(values.begin(), values.end()), values.end());
}

void SortAndDeduplicate(std::vector<uint16_t>& values) {
  std::sort(values.begin(), values.end());
  values.erase(std::unique(values.begin(), values.end()), values.end());
}

void AbsorbWallKitProfileParts(const WallKitRoomProfile& profile,
                               GraphicsKitRecord* record) {
  if (!profile.class_words.empty()) {
    record->parts |= kPartWalls;
  }
  if (!profile.sheet_overrides.empty() ||
      !profile.sheet_window_remaps.empty()) {
    record->parts |= kPartSheets;
  }
  if (!profile.expanded_palette_words.empty() ||
      profile.palette != DungeonWallKitMetadata::kNoOverride) {
    record->parts |= kPartPalette;
  }
  for (const auto& [sheet_id, unused] : profile.sheet_overrides) {
    (void)unused;
    record->overridden_sheets.push_back(sheet_id);
  }
  for (const auto& [orig_sheet, remap] : profile.sheet_window_remaps) {
    (void)remap;
    record->overridden_sheets.push_back(orig_sheet);
  }
}

int DetermineSlotBpp(uint8_t sheet_id) {
  return GetGfxSheetStorageKind(sheet_id) ==
                 GfxSheetStorageKind::kCompressed2bpp
             ? 2
             : 3;
}

bool VectorContains(const std::vector<uint16_t>& values, uint16_t needle) {
  return std::find(values.begin(), values.end(), needle) != values.end();
}

}  // namespace

GraphicsKitIndex GraphicsKitIndex::Build(const Sources& sources) {
  GraphicsKitIndex index;
  std::map<std::string, size_t, std::less<>> profile_to_idx;

  auto find_or_create_kit =
      [&](std::string_view id, std::string_view display_name,
          std::string_view profile_name,
          GraphicsKitSourceKind kind) -> GraphicsKitRecord* {
    if (auto it = index.id_to_index_.find(id); it != index.id_to_index_.end()) {
      return &index.kits_[it->second];
    }
    if (!profile_name.empty()) {
      if (auto pit = profile_to_idx.find(profile_name);
          pit != profile_to_idx.end()) {
        return &index.kits_[pit->second];
      }
    }
    GraphicsKitRecord rec;
    rec.id = std::string(id);
    rec.display_name =
        display_name.empty() ? std::string(id) : std::string(display_name);
    rec.profile_name = std::string(profile_name);
    rec.source_kind = kind;
    const size_t new_idx = index.kits_.size();
    index.kits_.push_back(std::move(rec));
    index.id_to_index_.emplace(index.kits_.back().id, new_idx);
    if (!profile_name.empty()) {
      profile_to_idx.emplace(std::string(profile_name), new_idx);
    }
    return &index.kits_.back();
  };

  // 1. Declarative project style/wall-profile manifest.
  if (sources.style_manifest != nullptr &&
      sources.style_manifest->kind() ==
          DungeonStyleManifest::Kind::kWallProfileGroups) {
    for (const auto& profile : sources.style_manifest->profiles()) {
      const std::string kit_id =
          !profile.kit.empty() ? profile.kit : profile.name;
      if (kit_id.empty()) {
        continue;
      }
      auto* rec = find_or_create_kit(kit_id, kit_id, profile.name,
                                     GraphicsKitSourceKind::kProjectWallKit);
      rec->parts |= kPartWalls;
      if (profile.id != 0) {
        rec->compiled_profile_id = profile.id;
      }
    }
    for (const auto& entry : sources.style_manifest->entries()) {
      if (entry.world_filter == "abyss") {
        continue;
      }
      if (auto it = profile_to_idx.find(entry.profile_name);
          it != profile_to_idx.end()) {
        auto& rec = index.kits_[it->second];
        rec.rooms.insert(rec.rooms.end(), entry.rooms.begin(),
                         entry.rooms.end());
      } else if (!entry.profile_name.empty()) {
        auto* rec = find_or_create_kit(entry.profile_name, entry.profile_name,
                                       entry.profile_name,
                                       GraphicsKitSourceKind::kProjectWallKit);
        rec->parts |= kPartWalls;
        if (entry.profile_id != 0) {
          rec->compiled_profile_id = entry.profile_id;
        }
        rec->rooms.insert(rec->rooms.end(), entry.rooms.begin(),
                          entry.rooms.end());
      }
    }
  }

  // 2. ProjectWallKitResolver (wall_profiles.json + kits/*.kit.json).
  if (sources.wall_kits != nullptr && !sources.wall_kits->empty()) {
    for (const auto& kit_id : sources.wall_kits->ListKits()) {
      const std::string profile_name =
          sources.wall_kits->ProfileNameForKit(kit_id);
      auto* rec = find_or_create_kit(kit_id, kit_id, profile_name,
                                     GraphicsKitSourceKind::kProjectWallKit);
      rec->parts |= kPartWalls;
      if (sources.rom != nullptr && sources.rom->is_loaded()) {
        auto resolved = sources.wall_kits->ResolveForKit(kit_id, *sources.rom);
        if (resolved.ok() && resolved->has_value()) {
          if ((*resolved)->profile_id != 0) {
            rec->compiled_profile_id = (*resolved)->profile_id;
          }
          AbsorbWallKitProfileParts(**resolved, rec);
        }
      }
    }
    for (const auto& profile_name : sources.wall_kits->ListProfiles()) {
      const std::string kit_id =
          sources.wall_kits->KitNameForProfile(profile_name);
      const std::string rec_id = !kit_id.empty() ? kit_id : profile_name;
      auto* rec = find_or_create_kit(rec_id, rec_id, profile_name,
                                     GraphicsKitSourceKind::kProjectWallKit);
      rec->parts |= kPartWalls;
      if (sources.rom != nullptr && sources.rom->is_loaded() &&
          rec->overridden_sheets.empty()) {
        auto resolved =
            sources.wall_kits->ResolveForProfile(profile_name, *sources.rom);
        if (resolved.ok() && resolved->has_value()) {
          if ((*resolved)->profile_id != 0) {
            rec->compiled_profile_id = (*resolved)->profile_id;
          }
          AbsorbWallKitProfileParts(**resolved, rec);
        }
      }
    }
    for (int room_id = 0; room_id < kNumberOfRooms; ++room_id) {
      if (!sources.wall_kits->HasRoom(room_id)) {
        continue;
      }
      const std::string prof = sources.wall_kits->ProfileNameForRoom(room_id);
      const std::string kit = sources.wall_kits->KitNameForRoom(room_id);
      const std::string key = !kit.empty() ? kit : prof;
      if (key.empty()) {
        continue;
      }
      auto* rec = find_or_create_kit(key, key, prof,
                                     GraphicsKitSourceKind::kProjectWallKit);
      rec->parts |= kPartWalls;
      rec->rooms.push_back(room_id);
    }
  }

  // 3. Compiled ROM WKPM metadata.
  if (sources.wkpm != nullptr && sources.rom != nullptr &&
      sources.rom->is_loaded()) {
    std::map<uint8_t, std::vector<int>> compiled_rooms;
    const int room_limit =
        std::min<int>(sources.wkpm->room_count, kNumberOfRooms);
    for (int room_id = 0; room_id < room_limit; ++room_id) {
      auto pid_or = sources.wkpm->EffectiveProfileId(*sources.rom, room_id);
      if (!pid_or.ok() || *pid_or == 0) {
        continue;
      }
      compiled_rooms[*pid_or].push_back(room_id);
    }

    for (const auto& [profile_id, rooms] : compiled_rooms) {
      GraphicsKitRecord* rec = nullptr;
      std::optional<std::string> manifest_name;
      if (sources.style_manifest != nullptr) {
        manifest_name = sources.style_manifest->ProfileNameForId(profile_id);
      }
      if (manifest_name.has_value()) {
        if (auto it = profile_to_idx.find(*manifest_name);
            it != profile_to_idx.end()) {
          rec = &index.kits_[it->second];
        }
      }
      if (rec == nullptr) {
        for (auto& existing : index.kits_) {
          if (existing.compiled_profile_id == profile_id) {
            rec = &existing;
            break;
          }
        }
      }
      if (rec == nullptr) {
        const std::string id = absl::StrFormat("wkpm_profile_%02X", profile_id);
        const std::string name = manifest_name.value_or(
            absl::StrFormat("WKPM Profile %02X", profile_id));
        rec = find_or_create_kit(id, name, manifest_name.value_or(name),
                                 GraphicsKitSourceKind::kCompiledWkpm);
        rec->compiled_profile_id = profile_id;
      } else if (rec->source_kind == GraphicsKitSourceKind::kVanilla) {
        rec->source_kind = GraphicsKitSourceKind::kCompiledWkpm;
      }
      rec->rooms.insert(rec->rooms.end(), rooms.begin(), rooms.end());
      auto resolved = sources.wkpm->ResolveProfile(*sources.rom, profile_id);
      if (resolved.ok() && resolved->has_value()) {
        AbsorbWallKitProfileParts(**resolved, rec);
      }
    }
  }

  // 4. Alternate room styles (e.g., GBC style overlay configs + coverage).
  if (sources.alternate_styles != nullptr) {
    for (const auto& style : sources.alternate_styles->styles()) {
      const std::string id = "style:" + style.name;
      auto* rec = find_or_create_kit(id, style.name, style.name,
                                     GraphicsKitSourceKind::kAlternateStyle);
      rec->parts |= kPartSheets | kPartPalette;
      rec->rooms.insert(rec->rooms.end(), style.rooms.begin(),
                        style.rooms.end());
      rec->rooms.insert(rec->rooms.end(), style.more_rooms.begin(),
                        style.more_rooms.end());
      if (sources.alternate_coverage != nullptr) {
        if (const auto* cov =
                sources.alternate_coverage->FindStyle(style.name)) {
          rec->rooms.insert(rec->rooms.end(), cov->rooms.begin(),
                            cov->rooms.end());
          for (const auto& sheet : cov->sheets) {
            if (sheet.remapped && sheet.sheet_id >= 0 &&
                sheet.sheet_id <= 0xFF) {
              rec->overridden_sheets.push_back(
                  static_cast<uint16_t>(sheet.sheet_id));
            }
          }
        }
      }
    }
  } else if (sources.alternate_coverage != nullptr) {
    for (const auto& [name, cov] : sources.alternate_coverage->styles()) {
      const std::string id = "style:" + name;
      auto* rec = find_or_create_kit(id, name, name,
                                     GraphicsKitSourceKind::kAlternateStyle);
      rec->parts |= kPartSheets | kPartPalette;
      rec->rooms.insert(rec->rooms.end(), cov.rooms.begin(), cov.rooms.end());
      for (const auto& sheet : cov.sheets) {
        if (sheet.remapped && sheet.sheet_id >= 0 && sheet.sheet_id <= 0xFF) {
          rec->overridden_sheets.push_back(
              static_cast<uint16_t>(sheet.sheet_id));
        }
      }
    }
  }

  // Normalize all kit records.
  for (auto& kit : index.kits_) {
    SortAndDeduplicate(kit.rooms);
    SortAndDeduplicate(kit.overridden_sheets);
  }

  // 5. Sheet -> Rooms usage lookup from ROM headers + GameData blocksets.
  if (sources.rom != nullptr && sources.rom->is_loaded() &&
      sources.game_data != nullptr) {
    const auto room_gfx = CollectRoomGfx(
        *sources.rom, sources.game_data->project_direct_c9_row);
    const auto& main_ids = sources.game_data->main_blockset_ids;
    const auto& room_ids = sources.game_data->room_blockset_ids;
    const auto& sprite_ids = sources.game_data->spriteset_ids;
    for (const auto& [room_id, info] : room_gfx) {
      std::array<uint8_t, 16> sheets{};
      const auto main_res = ResolveRoomMainBlockset(
          room_id, info.blockset, /*requested_main_blockset=*/0xFF,
          *sources.game_data);
      const uint8_t main_blockset = main_res.main_blockset;
      if (main_blockset < main_ids.size()) {
        for (int s = 0; s < 8; ++s) {
          sheets[s] = main_ids[main_blockset][s];
        }
      }
      if (info.blockset < room_ids.size()) {
        for (int s = 3; s <= 6; ++s) {
          const uint8_t ov = room_ids[info.blockset][s - 3];
          if (ov != 0) {
            sheets[s] = ov;
          }
        }
      }
      sheets[8] = 115 + 0;
      sheets[9] = 115 + 10;
      sheets[10] = 115 + 6;
      sheets[11] = 115 + 7;
      const size_t sprite_idx = info.SpriteRow();
      if (sprite_idx < sprite_ids.size()) {
        for (int s = 0; s < 4; ++s) {
          sheets[12 + s] =
              static_cast<uint8_t>(sprite_ids[sprite_idx][s] + 115);
        }
      }
      std::set<uint8_t> seen_in_room;
      for (const uint8_t sheet_id : sheets) {
        if (seen_in_room.insert(sheet_id).second) {
          index.sheet_to_rooms_[sheet_id].push_back(room_id);
        }
      }
    }
    for (auto& [sheet_id, rooms] : index.sheet_to_rooms_) {
      (void)sheet_id;
      SortAndDeduplicate(rooms);
    }
  }

  index.RebuildLookups();
  return index;
}

void GraphicsKitIndex::RebuildLookups() {
  id_to_index_.clear();
  room_to_kits_.clear();
  for (size_t i = 0; i < kits_.size(); ++i) {
    id_to_index_.emplace(kits_[i].id, i);
    for (int room_id : kits_[i].rooms) {
      room_to_kits_[room_id].push_back(i);
    }
  }
}

const GraphicsKitRecord* GraphicsKitIndex::FindKit(std::string_view id) const {
  if (auto it = id_to_index_.find(id); it != id_to_index_.end()) {
    return &kits_[it->second];
  }
  for (const auto& kit : kits_) {
    if (kit.display_name == id || kit.profile_name == id) {
      return &kit;
    }
  }
  return nullptr;
}

std::vector<const GraphicsKitRecord*> GraphicsKitIndex::KitsForRoom(
    int room_id) const {
  std::vector<const GraphicsKitRecord*> out;
  auto it = room_to_kits_.find(room_id);
  if (it == room_to_kits_.end()) {
    return out;
  }
  out.reserve(it->second.size());
  for (size_t idx : it->second) {
    out.push_back(&kits_[idx]);
  }
  return out;
}

std::vector<int> GraphicsKitIndex::RoomsUsingSheet(uint8_t sheet_id) const {
  auto it = sheet_to_rooms_.find(sheet_id);
  if (it == sheet_to_rooms_.end()) {
    return {};
  }
  return it->second;
}

RoomGraphicsSummary GraphicsKitIndex::SummarizeRoom(const Room& room) const {
  RoomGraphicsSummary summary;
  summary.room_id = room.id();
  summary.main_blockset = room.resolved_main_blockset() != 0xFF
                              ? room.resolved_main_blockset()
                              : room.blockset();
  summary.room_blockset = room.blockset();
  summary.effective_blockset = room.EffectiveBlockset();
  summary.spriteset = room.spriteset();
  summary.palette = room.palette();

  const auto room_kits = KitsForRoom(room.id());
  for (const auto* kit : room_kits) {
    summary.active_kit_ids.push_back(kit->id);
  }
  if (const auto& abyss = room.abyss_style_preview()) {
    const std::string style_id = "style:" + abyss->style_name;
    if (std::find(summary.active_kit_ids.begin(), summary.active_kit_ids.end(),
                  style_id) == summary.active_kit_ids.end()) {
      summary.active_kit_ids.push_back(style_id);
    }
  }

  const auto blocks = room.blocks();
  const auto& active_profile = room.compiled_wall_profile();
  const auto& active_abyss = room.abyss_style_preview();

  for (int i = 0; i < 16; ++i) {
    auto& slot = summary.slots[static_cast<size_t>(i)];
    slot.slot = i;
    slot.sheet_id = blocks[static_cast<size_t>(i)];
    slot.bpp = DetermineSlotBpp(slot.sheet_id);
    if (auto it = sheet_to_rooms_.find(slot.sheet_id);
        it != sheet_to_rooms_.end()) {
      slot.shared_room_count = static_cast<int>(it->second.size());
    }

    if (room.HasGraphicsSheetOverride(slot.sheet_id)) {
      slot.source = RoomGraphicsSlotSource::kOverride;
      slot.source_label = "Room override";
      continue;
    }

    if (active_abyss &&
        active_abyss->sheet_overrides.count(slot.sheet_id) != 0) {
      slot.source = RoomGraphicsSlotSource::kAlternateStyle;
      slot.source_label = active_abyss->style_name;
      continue;
    }

    bool matched_profile = false;
    if (active_profile.has_value() &&
        (active_profile->sheet_overrides.count(slot.sheet_id) != 0 ||
         active_profile->sheet_window_remaps.count(slot.sheet_id) != 0)) {
      matched_profile = true;
      slot.source = RoomGraphicsSlotSource::kKit;
      slot.source_label = "Wall kit";
      for (const auto* kit : room_kits) {
        if (kit->source_kind != GraphicsKitSourceKind::kAlternateStyle) {
          slot.source_label = kit->display_name;
          break;
        }
      }
      continue;
    }

    if (!matched_profile) {
      for (const auto* kit : room_kits) {
        if (VectorContains(kit->overridden_sheets, slot.sheet_id)) {
          slot.source =
              kit->source_kind == GraphicsKitSourceKind::kAlternateStyle
                  ? RoomGraphicsSlotSource::kAlternateStyle
                  : RoomGraphicsSlotSource::kKit;
          slot.source_label = kit->display_name;
          matched_profile = true;
          break;
        }
      }
    }

    if (!matched_profile) {
      slot.source = RoomGraphicsSlotSource::kVanilla;
      slot.source_label = "Vanilla";
    }
  }

  return summary;
}

}  // namespace yaze::zelda3
