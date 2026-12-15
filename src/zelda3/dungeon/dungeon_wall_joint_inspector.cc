#include "zelda3/dungeon/dungeon_wall_joint_inspector.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "app/gfx/render/background_buffer.h"
#include "app/gfx/types/snes_palette.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/custom_object.h"
#include "zelda3/dungeon/draw_routines/draw_routine_registry.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_wall_profile.h"
#include "zelda3/dungeon/entrance_layout.h"
#include "zelda3/dungeon/game_tilemap_comparison.h"
#include "zelda3/dungeon/object_drawer.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_collision.h"
#include "zelda3/dungeon/room_default_entrance.h"
#include "zelda3/dungeon/room_entrance.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/game_data.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::zelda3 {
namespace {

uint16_t TraceWord(const ObjectDrawer::TileTrace& trace) {
  uint16_t word = trace.tile_id & 0x03FF;
  word |= static_cast<uint16_t>((trace.flags >> 3) & 0x7) << 10;
  if (trace.flags & 0x4) {
    word |= 0x2000;
  }
  if (trace.flags & 0x1) {
    word |= 0x4000;
  }
  if (trace.flags & 0x2) {
    word |= 0x8000;
  }
  return word;
}

bool IsSpecialTableObject(const RoomObject& obj) {
  return (obj.options() & ObjectOption::Torch) != ObjectOption::Nothing ||
         (obj.options() & ObjectOption::Block) != ObjectOption::Nothing;
}

bool IsCustomBinaryObject(const RoomObject& obj) {
  return obj.id_ == 0x31 || obj.id_ == 0x32 || obj.id_ == 0x54 ||
         obj.id_ == 0x6E;
}

int PositiveMod(int value, int divisor) {
  if (divisor <= 0) {
    return 0;
  }
  int m = value % divisor;
  return m < 0 ? m + divisor : m;
}

struct PatternMatchInfo {
  std::optional<int> col;
  std::optional<int> row;
  std::optional<int> index;
  std::optional<uint32_t> pc_address;
  std::string class_label;
  std::string role_group;
  WallJointProvenance provenance = WallJointProvenance::kUnmodeledSource;
  bool inherited = false;
  bool unmodeled = false;
  std::string unmodeled_reason;
};

PatternMatchInfo ResolveObjectPatternMatch(
    Rom* rom, int16_t object_id, int object_x, int object_y,
    const ObjectDrawer::TileTrace& hit, int per_layer_trace_index,
    size_t per_layer_trace_count, const WallKitRoomProfile* active_profile,
    const DungeonTilePatterns* legacy_patterns, bool ignore_legacy_patterns,
    const std::map<uint32_t, uint16_t>* word_overrides) {
  PatternMatchInfo info;
  const uint16_t uid = static_cast<uint16_t>(object_id);
  const uint16_t actual_word = TraceWord(hit);
  const DungeonTilePatterns* effective_legacy =
      ignore_legacy_patterns ? nullptr : legacy_patterns;

  // Check if a resolved ROM pattern grid is also available for PC/role info.
  auto rom_grid_or = ResolveObjectTilePattern(rom, object_id, effective_legacy);
  const WallClassGridLayout class_grid = DescribeWallClassGrid(uid, 0);
  const bool known_wall_class = std::string(class_grid.role_group) != "Other";
  if (known_wall_class) {
    info.class_label = class_grid.label;
    info.role_group = class_grid.role_group;
  }

  auto match_grid_cells = [&](const std::vector<ResolvedTilePatternCell>& cells,
                              int cols, int rows, bool col_major) -> int {
    if (cells.empty() || cols <= 0 || rows <= 0) {
      return -1;
    }
    const int dx = hit.x_tile - object_x;
    const int dy = hit.y_tile - object_y;
    auto cell_at = [&](int c, int r) -> int {
      const int idx = col_major ? (c * rows + r) : (r * cols + c);
      return (idx >= 0 && idx < static_cast<int>(cells.size())) ? idx : -1;
    };
    auto effective_cell_word = [&](const ResolvedTilePatternCell& c) {
      if (c.pc_address != 0 && word_overrides != nullptr) {
        if (const auto it = word_overrides->find(c.pc_address);
            it != word_overrides->end()) {
          return it->second;
        }
      }
      return c.word;
    };

    if (per_layer_trace_count == cells.size() && per_layer_trace_index >= 0 &&
        per_layer_trace_index < static_cast<int>(cells.size())) {
      if (effective_cell_word(cells[per_layer_trace_index]) == actual_word) {
        return per_layer_trace_index;
      }
    }
    if (dx >= 0 && dx < cols && dy >= 0 && dy < rows) {
      const int idx = cell_at(dx, dy);
      if (idx >= 0 && effective_cell_word(cells[idx]) == actual_word) {
        return idx;
      }
    }
    if (cols > 1 || rows > 1) {
      const int mc = PositiveMod(dx, cols);
      const int mr = PositiveMod(dy, rows);
      const int idx = cell_at(mc, mr);
      if (idx >= 0 && effective_cell_word(cells[idx]) == actual_word) {
        return idx;
      }
    }
    if (!cells.empty() && per_layer_trace_index >= 0) {
      const int mod_idx =
          per_layer_trace_index % static_cast<int>(cells.size());
      if (effective_cell_word(cells[mod_idx]) == actual_word) {
        return mod_idx;
      }
    }
    for (size_t idx = 0; idx < cells.size(); ++idx) {
      if (effective_cell_word(cells[idx]) == actual_word) {
        return static_cast<int>(idx);
      }
    }
    return -1;
  };

  if (active_profile != nullptr) {
    if (const auto it = active_profile->class_words.find(uid);
        it != active_profile->class_words.end() && !it->second.empty()) {
      const auto layout = DescribeWallClassGrid(uid, it->second.size());
      info.class_label = layout.label;
      info.role_group = layout.role_group;
      std::vector<ResolvedTilePatternCell> cells;
      cells.reserve(it->second.size());
      for (size_t idx = 0; idx < it->second.size(); ++idx) {
        const int c = layout.column_major ? static_cast<int>(idx / layout.rows)
                                          : static_cast<int>(idx % layout.cols);
        const int r = layout.column_major ? static_cast<int>(idx % layout.rows)
                                          : static_cast<int>(idx / layout.cols);
        uint32_t pc = 0;
        if (rom_grid_or.ok() && idx < rom_grid_or->cells.size()) {
          pc = rom_grid_or->cells[idx].pc_address;
        }
        cells.push_back({c, r, pc, it->second[idx], true});
      }
      const int matched = match_grid_cells(cells, layout.cols, layout.rows,
                                           layout.column_major);
      if (matched >= 0) {
        info.col = cells[matched].col;
        info.row = cells[matched].row;
        info.index = matched;
        if (cells[matched].pc_address != 0) {
          info.pc_address = cells[matched].pc_address;
        }
      }
      info.provenance = WallJointProvenance::kWallProfileClassOverride;
      info.inherited = false;
      info.unmodeled = false;
      // ObjectDrawer emits just the first Tile8 for short profile payloads.
      // A real write at the anchor does not establish a complete assembly.
      if (per_layer_trace_count == 1) {
        const auto& registry = DrawRoutineRegistry::Get();
        const auto* routine =
            registry.GetRoutineInfo(registry.GetRoutineIdForObject(object_id));
        if (routine &&
            routine->min_tiles > static_cast<int>(it->second.size())) {
          info.unmodeled = true;
          info.unmodeled_reason = absl::StrFormat(
              "Single-tile fallback. Profile supplies %d of %d required words.",
              static_cast<int>(it->second.size()), routine->min_tiles);
        }
      }
      return info;
    }
  }

  if (rom_grid_or.ok()) {
    const auto& grid = *rom_grid_or;
    if (info.class_label.empty()) {
      info.class_label = grid.label;
    }
    if (info.role_group.empty()) {
      info.role_group = "ROM Object";
    }
    const int matched =
        match_grid_cells(grid.cells, grid.cols, grid.rows, grid.column_major);
    if (matched >= 0) {
      const auto& cell = grid.cells[matched];
      info.col = cell.col;
      info.row = cell.row;
      info.index = matched;
      if (cell.pc_address != 0) {
        info.pc_address = cell.pc_address;
      }
      const bool has_word_override = cell.pc_address != 0 &&
                                     word_overrides != nullptr &&
                                     word_overrides->contains(cell.pc_address);
      if (cell.overridden_by_patterns || has_word_override) {
        info.provenance = WallJointProvenance::kLegacyTilePatterns;
        info.inherited = false;
        info.unmodeled = false;
      } else if (grid.read_only_non_bank00) {
        info.provenance = WallJointProvenance::kUnmodeledSource;
        info.inherited = true;
        info.unmodeled = true;
        info.unmodeled_reason =
            "Pattern word is outside editable bank-00 RoomDrawObjectData";
      } else {
        info.provenance = WallJointProvenance::kInheritedVanillaRom;
        info.inherited = true;
        info.unmodeled = false;
      }
    } else {
      info.provenance = WallJointProvenance::kInheritedVanillaRom;
      info.inherited = true;
      info.unmodeled = true;
      info.unmodeled_reason = absl::StrFormat(
          "Traced word $%04X for object $%03X did not match static pattern "
          "grid",
          actual_word, uid);
    }
    return info;
  }

  if (IsCustomBinaryObject(RoomObject(object_id, object_x, object_y, 0)) &&
      CustomObjectManager::Get().HasCustomFileMap()) {
    info.provenance = WallJointProvenance::kCustomObjectBinary;
    info.inherited = false;
    info.unmodeled = true;
    info.unmodeled_reason = absl::StrFormat(
        "Object $%03X draws custom binary tiles (.bin) outside wall-profile "
        "classes",
        uid);
    return info;
  }

  info.provenance = WallJointProvenance::kUnmodeledSource;
  info.inherited = false;
  info.unmodeled = true;
  info.unmodeled_reason = std::string(rom_grid_or.status().message());
  return info;
}

PatternMatchInfo ResolveDoorPatternMatch(
    const Rom* rom, const Room::Door& door, const ObjectDrawer::TileTrace& hit,
    int per_layer_trace_index, size_t per_layer_trace_count,
    const DungeonTilePatterns* legacy_patterns, bool ignore_legacy_patterns,
    const std::map<uint32_t, uint16_t>* word_overrides) {
  PatternMatchInfo info;
  info.role_group = "Door";
  info.class_label = absl::StrFormat(
      "%s %s ($%02X)", GetDoorDirectionName(door.direction),
      GetDoorTypeName(door.type), static_cast<uint8_t>(door.type));

  const DungeonTilePatterns* effective_legacy =
      ignore_legacy_patterns ? nullptr : legacy_patterns;
  auto grid_or =
      ResolveDoorTilePattern(rom, door.direction, door.type, effective_legacy);
  if (!grid_or.ok()) {
    info.provenance = WallJointProvenance::kUnmodeledSource;
    info.inherited = true;
    info.unmodeled = true;
    info.unmodeled_reason = std::string(grid_or.status().message());
    return info;
  }

  const auto& grid = *grid_or;
  const uint16_t actual_word = TraceWord(hit);
  int matched = -1;
  if (per_layer_trace_count == grid.cells.size() &&
      per_layer_trace_index >= 0 &&
      per_layer_trace_index < static_cast<int>(grid.cells.size())) {
    const auto& cell = grid.cells[per_layer_trace_index];
    uint16_t expected = cell.word;
    if (cell.pc_address != 0 && word_overrides != nullptr) {
      if (const auto it = word_overrides->find(cell.pc_address);
          it != word_overrides->end()) {
        expected = it->second;
      }
    }
    if (expected == actual_word) {
      matched = per_layer_trace_index;
    }
  }
  if (matched < 0) {
    for (size_t idx = 0; idx < grid.cells.size(); ++idx) {
      uint16_t expected = grid.cells[idx].word;
      if (grid.cells[idx].pc_address != 0 && word_overrides != nullptr) {
        if (const auto it = word_overrides->find(grid.cells[idx].pc_address);
            it != word_overrides->end()) {
          expected = it->second;
        }
      }
      if (expected == actual_word) {
        matched = static_cast<int>(idx);
        break;
      }
    }
  }

  if (matched >= 0) {
    const auto& cell = grid.cells[matched];
    info.col = cell.col;
    info.row = cell.row;
    info.index = matched;
    if (cell.pc_address != 0) {
      info.pc_address = cell.pc_address;
    }
    const bool has_override = cell.pc_address != 0 &&
                              word_overrides != nullptr &&
                              word_overrides->contains(cell.pc_address);
    if (cell.overridden_by_patterns || has_override) {
      info.provenance = WallJointProvenance::kLegacyTilePatterns;
      info.inherited = false;
      info.unmodeled = false;
    } else if (grid.read_only_non_bank00) {
      info.provenance = WallJointProvenance::kUnmodeledSource;
      info.inherited = true;
      info.unmodeled = true;
      info.unmodeled_reason = "Door pattern word lies outside bank-00";
    } else {
      info.provenance = WallJointProvenance::kInheritedVanillaRom;
      info.inherited = true;
      info.unmodeled = false;
    }
  } else {
    info.provenance = WallJointProvenance::kInheritedVanillaRom;
    info.inherited = true;
    info.unmodeled = true;
    info.unmodeled_reason = absl::StrFormat(
        "Door tile word $%04X does not match static door table %s", actual_word,
        info.class_label);
  }
  return info;
}

std::string SafeTileTypeName(uint8_t attr,
                             const std::vector<std::string>& names) {
  if (static_cast<size_t>(attr) < names.size() && !names[attr].empty()) {
    return names[attr];
  }
  return absl::StrFormat("TileAttr $%02X", attr);
}

std::vector<int> OtherRoomsExcluding(std::vector<int> rooms, int current_room) {
  rooms.erase(std::remove(rooms.begin(), rooms.end(), current_room),
              rooms.end());
  std::sort(rooms.begin(), rooms.end());
  rooms.erase(std::unique(rooms.begin(), rooms.end()), rooms.end());
  return rooms;
}

}  // namespace

const char* WallJointLayerFilterName(WallJointLayerFilter filter) {
  switch (filter) {
    case WallJointLayerFilter::kAuto:
      return "auto";
    case WallJointLayerFilter::kBg1:
      return "bg1";
    case WallJointLayerFilter::kBg2:
      return "bg2";
  }
  return "auto";
}

const char* WallJointProvenanceName(WallJointProvenance provenance) {
  switch (provenance) {
    case WallJointProvenance::kEmpty:
      return "empty";
    case WallJointProvenance::kWallProfileClassOverride:
      return "wall_profile_class_override";
    case WallJointProvenance::kLegacyTilePatterns:
      return "legacy_tile_patterns";
    case WallJointProvenance::kInheritedVanillaRom:
      return "inherited_vanilla_rom";
    case WallJointProvenance::kCustomObjectBinary:
      return "custom_object_binary";
    case WallJointProvenance::kUnmodeledSource:
      return "unmodeled_source";
  }
  return "unmodeled_source";
}

WallJointDecodedWord DecodeWallJointWord(uint16_t word) {
  WallJointDecodedWord decoded;
  decoded.word = word;
  decoded.tile_id = word & 0x03FF;
  decoded.palette = static_cast<uint8_t>((word >> 10) & 0x07);
  decoded.priority = (word & 0x2000) != 0;
  decoded.h_flip = (word & 0x4000) != 0;
  decoded.v_flip = (word & 0x8000) != 0;
  decoded.vram_slot = static_cast<int>(decoded.tile_id / 64);
  decoded.tile_in_sheet = static_cast<int>(decoded.tile_id % 64);
  decoded.in_bg_sheet_range = decoded.vram_slot >= 0 && decoded.vram_slot < 8;
  return decoded;
}

absl::StatusOr<WallJointInspectResult> InspectWallJoint(
    const WallJointInspectRequest& request) {
  if (request.rom == nullptr || !request.rom->is_loaded()) {
    return absl::FailedPreconditionError("ROM not loaded");
  }
  if (request.tile_x < 0 || request.tile_x >= 64 || request.tile_y < 0 ||
      request.tile_y >= 64) {
    return absl::OutOfRangeError(absl::StrFormat(
        "Tile coordinates (%d,%d) out of range (expected 0..63)",
        request.tile_x, request.tile_y));
  }
  if (request.neighborhood_radius < 0 || request.neighborhood_radius > 8) {
    return absl::OutOfRangeError("Neighborhood radius must be in 0..8");
  }
  if (request.entrance_id.has_value() &&
      request.graphics_entrance_id.has_value()) {
    return absl::InvalidArgumentError(
        "entrance_id and graphics_entrance_id are mutually exclusive");
  }

  Rom* rom = request.rom;
  const int room_count = ResolveRoomCount(rom->vector());
  if (request.room_id < 0 || request.room_id >= room_count) {
    return absl::OutOfRangeError(
        absl::StrFormat("Room ID 0x%03X is out of range (0x000..0x%03X)",
                        request.room_id, room_count - 1));
  }

  std::optional<uint8_t> entrance_blockset;
  const auto context_entrance = request.entrance_id.has_value()
                                    ? request.entrance_id
                                    : request.graphics_entrance_id;
  if (context_entrance.has_value()) {
    const int entrance_id = *context_entrance;
    ASSIGN_OR_RETURN(
        const auto entrance_layout,
        ResolveEntranceLayout(rom->vector(), EntranceLayoutAccess::kInspect));
    const int entrance_count = ActiveRegularEntranceCount(entrance_layout);
    if (entrance_id < 0 || entrance_id >= entrance_count) {
      return absl::OutOfRangeError(
          absl::StrFormat("Entrance 0x%02X is out of range (0x00..0x%02X)",
                          entrance_id, entrance_count - 1));
    }
    const RoomEntrance entrance(rom, static_cast<uint8_t>(entrance_id), false);
    RETURN_IF_ERROR(entrance.load_status());
    if (request.entrance_id.has_value() &&
        static_cast<int>(entrance.room_) != request.room_id) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "Entrance 0x%02X leads to room 0x%03X, not requested room 0x%03X",
          entrance_id, entrance.room_, request.room_id));
    }
    entrance_blockset = entrance.blockset_;
  }

  // Load project wall-kit metadata / assignments read-only if a code folder is given.
  std::optional<ProjectWallKitResolver> resolver;
  std::optional<DungeonStyleManifest> wall_manifest;
  if (!request.code_folder.empty()) {
    auto resolver_or =
        ProjectWallKitResolver::LoadFromCodeFolder(request.code_folder);
    if (resolver_or.ok() && resolver_or->has_value()) {
      resolver = std::move(**resolver_or);
    }
    for (const auto& candidate :
         DungeonStyleManifest::DiscoverForProject(request.code_folder)) {
      auto loaded = DungeonStyleManifest::LoadFromFile(candidate);
      if (loaded.ok() &&
          loaded->kind() == DungeonStyleManifest::Kind::kWallProfileGroups) {
        wall_manifest = std::move(*loaded);
        break;
      }
    }
  }

  ASSIGN_OR_RETURN(const auto compiled_meta, LoadWallKitMetadata(*rom));

  GameData owned_game_data;
  GameData* active_game_data = request.game_data;
  bool has_game_data = active_game_data != nullptr &&
                       !active_game_data->main_blockset_ids.empty();
  if (!has_game_data &&
      (request.loaded_room == nullptr || request.scan_character_usage)) {
    LoadOptions opts;
    if (LoadGameData(*rom, owned_game_data, opts).ok() &&
        !owned_game_data.main_blockset_ids.empty()) {
      active_game_data = &owned_game_data;
      has_game_data = true;
    }
  }

  std::optional<Room> owned_room;
  const Room* room = request.loaded_room;
  std::string kit_source_kind = "vanilla";
  std::optional<CompiledWallProfile> active_profile;
  std::string profile_name;
  std::string kit_name;
  std::string words_file;
  std::vector<int> kit_assigned_rooms;

  auto enrich_from_project = [&](int target_room_id,
                                 uint8_t target_profile_id) {
    if (wall_manifest.has_value()) {
      std::optional<std::string> found_name;
      if (target_profile_id != 0) {
        found_name = wall_manifest->ProfileNameForId(target_profile_id);
      }
      if (!found_name.has_value()) {
        if (const auto assign =
                wall_manifest->FindRoomAssignment(target_room_id);
            assign.has_value() && !assign->profile_name.empty()) {
          found_name = assign->profile_name;
        }
      }
      if (found_name.has_value()) {
        if (profile_name.empty()) {
          profile_name = *found_name;
        }
        for (const auto& p : wall_manifest->profiles()) {
          if (p.name == *found_name) {
            if (kit_name.empty()) {
              kit_name = p.kit;
            }
            if (words_file.empty() && !p.words_file.empty()) {
              if (resolver.has_value()) {
                words_file = resolver->WordsFileForProfile(p.name);
              }
              if (words_file.empty()) {
                const std::filesystem::path wf_rel(p.words_file);
                bool has_parent_ref = false;
                for (const auto& part : wf_rel) {
                  if (part == "..") {
                    has_parent_ref = true;
                    break;
                  }
                }
                if (!wf_rel.empty() && !wf_rel.is_absolute() &&
                    !has_parent_ref) {
                  std::error_code ec;
                  const auto candidate =
                      std::filesystem::path(request.code_folder) / "Dungeons" /
                      "Data" / "wall_profiles" / wf_rel;
                  if (std::filesystem::is_regular_file(candidate, ec)) {
                    words_file = candidate.string();
                  }
                }
              }
            }
            break;
          }
        }
        for (const auto& entry : wall_manifest->entries()) {
          if (entry.profile_name == *found_name) {
            for (int r : entry.rooms) {
              kit_assigned_rooms.push_back(r);
            }
          }
        }
      }
    }
    if (resolver.has_value()) {
      if (profile_name.empty() && resolver->HasRoom(target_room_id)) {
        profile_name = resolver->ProfileNameForRoom(target_room_id);
      }
      if (!profile_name.empty()) {
        if (kit_name.empty()) {
          kit_name = resolver->KitNameForProfile(profile_name);
        }
        if (words_file.empty()) {
          words_file = resolver->WordsFileForProfile(profile_name);
        }
        auto rooms = resolver->RoomsForProfile(profile_name);
        kit_assigned_rooms.insert(kit_assigned_rooms.end(), rooms.begin(),
                                  rooms.end());
      }
    }
  };

  if (room != nullptr) {
    bool has_override = false;
    RETURN_IF_ERROR(room->ResolveWallProfileOverrideForDraw(&has_override,
                                                            &active_profile));
    if (request.profile_override != nullptr) {
      active_profile = *request.profile_override;
      kit_source_kind = "preview_override";
    } else if (room->wall_kit_preview_mode() ==
               Room::WallKitPreviewMode::kCustomProfile) {
      kit_source_kind = "preview_override";
    } else if (room->wall_kit_preview_mode() ==
               Room::WallKitPreviewMode::kDisabled) {
      active_profile.reset();
      kit_source_kind = "vanilla";
    } else if (!has_override && room->wall_kit_preview_mode() ==
                                    Room::WallKitPreviewMode::kAuto) {
      if (compiled_meta.has_value()) {
        ASSIGN_OR_RETURN(active_profile,
                         compiled_meta->ResolveRoom(*rom, request.room_id,
                                                    room->blockset()));
        kit_source_kind =
            active_profile.has_value() ? "compiled_wkpm" : "vanilla";
      } else if (resolver.has_value() && resolver->HasRoom(request.room_id)) {
        ASSIGN_OR_RETURN(active_profile,
                         resolver->ResolveForRoom(request.room_id, *rom));
        kit_source_kind =
            active_profile.has_value() ? "project_wall_profiles" : "vanilla";
      }
    } else if (compiled_meta.has_value() && active_profile.has_value()) {
      kit_source_kind = "compiled_wkpm";
    } else if (active_profile.has_value()) {
      kit_source_kind = "project_wall_profiles";
    }
    const uint8_t pid = active_profile ? active_profile->profile_id : 0;
    if (compiled_meta.has_value() && pid > 0) {
      for (int r = 0; r < room_count; ++r) {
        auto rpid = compiled_meta->EffectiveProfileId(*rom, r);
        if (rpid.ok() && *rpid == pid) {
          kit_assigned_rooms.push_back(r);
        }
      }
    }
    enrich_from_project(request.room_id, pid);
  } else {
    owned_room.emplace(LoadRoomFromRom(rom, request.room_id));
    if (has_game_data) {
      owned_room->SetGameData(active_game_data);
    }
    if (entrance_blockset.has_value()) {
      owned_room->SetRenderEntranceBlockset(*entrance_blockset);
    }
    if (request.ignore_legacy_tile_patterns) {
      owned_room->SetIgnoreTilePatternsPreview(true);
    }
    if (request.tile_pattern_word_overrides != nullptr &&
        !request.tile_pattern_word_overrides->empty()) {
      owned_room->SetTilePatternWordOverrides(
          *request.tile_pattern_word_overrides);
    }

    if (request.profile_override != nullptr) {
      active_profile = *request.profile_override;
      kit_source_kind = "preview_override";
      owned_room->SetCustomWallProfilePreview(*active_profile);
    } else if (compiled_meta.has_value()) {
      ASSIGN_OR_RETURN(active_profile,
                       compiled_meta->ResolveRoom(*rom, request.room_id,
                                                  owned_room->blockset()));
      kit_source_kind =
          active_profile.has_value() ? "compiled_wkpm" : "vanilla";
      if (active_profile.has_value() && active_profile->profile_id > 0) {
        for (int r = 0; r < room_count; ++r) {
          auto rpid = compiled_meta->EffectiveProfileId(*rom, r);
          if (rpid.ok() && *rpid == active_profile->profile_id) {
            kit_assigned_rooms.push_back(r);
          }
        }
      }
    } else if (resolver.has_value() && resolver->HasRoom(request.room_id)) {
      ASSIGN_OR_RETURN(active_profile,
                       resolver->ResolveForRoom(request.room_id, *rom));
      kit_source_kind =
          active_profile.has_value() ? "project_wall_profiles" : "vanilla";
      owned_room->SetProjectWallProfileFallback(active_profile);
    }

    const uint8_t pid = active_profile ? active_profile->profile_id : 0;
    enrich_from_project(request.room_id, pid);

    if (has_game_data) {
      owned_room->LoadRoomGraphics(entrance_blockset);
      RETURN_IF_ERROR(owned_room->compiled_wall_profile_status());
      owned_room->RenderRoomGraphics();
    } else {
      owned_room->SetLoaded(true);
    }
    room = &*owned_room;
  }

  kit_assigned_rooms =
      OtherRoomsExcluding(std::move(kit_assigned_rooms), request.room_id);

  // Resolve legacy tile patterns snapshot for provenance attribution.
  std::shared_ptr<const DungeonTilePatterns> owned_legacy;
  const DungeonTilePatterns* legacy_ptr = request.legacy_patterns;
  if (legacy_ptr == nullptr && !request.ignore_legacy_tile_patterns) {
    auto pat_or = CustomObjectManager::Get().GetTilePatterns();
    if (pat_or.ok() && *pat_or) {
      owned_legacy = *pat_or;
      legacy_ptr = owned_legacy.get();
    }
  }

  // Compute bounding window around (tile_x, tile_y).
  const int r = request.neighborhood_radius;
  const int x_min = std::max(0, request.tile_x - r);
  const int x_max = std::min(63, request.tile_x + r);
  const int y_min = std::max(0, request.tile_y - r);
  const int y_max = std::min(63, request.tile_y + r);
  const int win_w = x_max - x_min + 1;
  const int win_h = y_max - y_min + 1;
  std::vector<std::vector<WallJointWriterEntry>> window_writers(
      static_cast<size_t>(win_w * win_h));

  auto in_window = [&](int x, int y) {
    return x >= x_min && x <= x_max && y >= y_min && y <= y_max;
  };
  auto win_index = [&](int x, int y) -> size_t {
    return static_cast<size_t>((y - y_min) * win_w + (x - x_min));
  };

  ObjectDrawer drawer(rom, request.room_id, room->get_gfx_buffer().data());
  if (active_profile.has_value() ||
      room->wall_kit_preview_mode() != Room::WallKitPreviewMode::kAuto) {
    drawer.SetCompiledWallProfileOverride(active_profile);
  }
  drawer.SetRoomFloorGraphics(room->floor1(), room->floor2());
  drawer.SetIgnoreTilePatterns(request.ignore_legacy_tile_patterns);
  if (request.tile_pattern_word_overrides != nullptr &&
      !request.tile_pattern_word_overrides->empty()) {
    drawer.SetTilePatternWordOverrides(request.tile_pattern_word_overrides);
  }
  drawer.SetRoomTag2(static_cast<int>(room->tag2()));

  gfx::BackgroundBuffer trace_bg1(512, 512);
  gfx::BackgroundBuffer trace_bg2(512, 512);
  gfx::BackgroundBuffer trace_layout_bg1(512, 512);
  gfx::BackgroundBuffer trace_layout_bg2(512, 512);
  if (!room->bg1_buffer().buffer().empty()) {
    trace_layout_bg1.buffer() = room->bg1_buffer().buffer();
  }
  if (!room->bg2_buffer().buffer().empty()) {
    trace_layout_bg2.buffer() = room->bg2_buffer().buffer();
  }
  gfx::PaletteGroup dummy_palette;
  std::vector<ObjectDrawer::TileTrace> obj_trace;
  drawer.SetTraceCollector(&obj_trace, /*trace_only=*/true);

  // Projects can supply their measured assemblies alongside other native
  // resources. Only collect complete object traces when measurements exist.
  auto contact_path = request.contact_library;
  if (contact_path.empty() && !request.code_folder.empty()) {
    auto candidate =
        request.code_folder / "Scripts/Rooms/data/dungeon_contact_library.json";
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec))
      contact_path = std::move(candidate);
  }
  std::vector<StairContactFamily> contacts;
  if (!contact_path.empty()) {
    ASSIGN_OR_RETURN(contacts, ReadStairContactLibrary(contact_path));
  }
  std::vector<StairContactTrace> contact_traces;
  int next_draw_order = 0;

  auto append_object_traces = [&](const RoomObject& obj,
                                  const std::string& source_kind,
                                  int list_index, int object_index) {
    std::array<int, 2> layer_counts{0, 0};
    for (const auto& t : obj_trace) {
      ++layer_counts[t.layer == RoomObject::BG2 ? 1 : 0];
    }
    std::array<int, 2> layer_cursors{0, 0};
    for (const auto& t : obj_trace) {
      const int bidx = t.layer == RoomObject::BG2 ? 1 : 0;
      const int per_layer_idx = layer_cursors[bidx]++;
      if (!in_window(t.x_tile, t.y_tile)) {
        continue;
      }
      WallJointWriterEntry entry;
      entry.draw_order = next_draw_order;
      entry.source_kind = source_kind;
      entry.list_index = list_index;
      entry.object_index = object_index;
      entry.object_id = static_cast<int>(static_cast<uint16_t>(obj.id_));
      entry.object_x = obj.x_;
      entry.object_y = obj.y_;
      entry.object_size = obj.size_;
      entry.target_layer = t.layer == RoomObject::BG2 ? "bg2" : "bg1";
      entry.tile = DecodeWallJointWord(TraceWord(t));

      const auto match = ResolveObjectPatternMatch(
          rom, obj.id_, obj.x_, obj.y_, t, per_layer_idx,
          static_cast<size_t>(layer_counts[bidx]),
          active_profile ? &*active_profile : nullptr, legacy_ptr,
          request.ignore_legacy_tile_patterns,
          request.tile_pattern_word_overrides);
      entry.pattern_col = match.col;
      entry.pattern_row = match.row;
      entry.pattern_index = match.index;
      entry.pattern_pc_address = match.pc_address;
      entry.class_label = match.class_label;
      entry.role_group = match.role_group;
      entry.provenance = match.provenance;
      entry.inherited = match.inherited;
      entry.unmodeled = match.unmodeled;
      entry.unmodeled_reason = match.unmodeled_reason;
      window_writers[win_index(t.x_tile, t.y_tile)].push_back(std::move(entry));
    }
    ++next_draw_order;
  };

  // Pass 0: fixed room layout objects (BG1).
  {
    std::optional<RoomLayout> fallback_layout;
    const auto* layout_objs_ptr = &room->GetLayout().GetObjects();
    if (layout_objs_ptr->empty()) {
      fallback_layout.emplace(rom);
      if (fallback_layout->LoadLayout(room->layout_id()).ok()) {
        layout_objs_ptr = &fallback_layout->GetObjects();
      }
    }
    const auto& layout_objs = *layout_objs_ptr;
    for (size_t i = 0; i < layout_objs.size(); ++i) {
      RoomObject render_obj = layout_objs[i];
      render_obj.SetRom(rom);
      render_obj.layer_ = RoomObject::LayerType::BG1;
      obj_trace.clear();
      (void)drawer.DrawObjectList({render_obj}, trace_bg1, trace_bg2,
                                  dummy_palette, room->GetDungeonState(),
                                  nullptr, /*reset_room_event_indices=*/i == 0,
                                  nullptr);
      append_object_traces(render_obj, "layout_object", -1,
                           static_cast<int>(i));
    }
  }

  // Pass 1: room stream objects in USDASM 3-list draw order (0 -> 1 -> 2).
  {
    const auto& objs = room->GetTileObjects();
    bool reset_events = true;
    for (int list = 0; list < 3; ++list) {
      for (size_t i = 0; i < objs.size(); ++i) {
        if (IsSpecialTableObject(objs[i])) {
          continue;
        }
        int obj_list = objs[i].GetLayerValue();
        if (obj_list > 2) {
          obj_list = 2;
        }
        if (obj_list != list) {
          continue;
        }
        RoomObject render_obj = objs[i];
        render_obj.SetRom(rom);
        render_obj.layer_ =
            MapRoomObjectListIndexToDrawLayer(static_cast<uint8_t>(obj_list));
        obj_trace.clear();
        (void)drawer.DrawObjectList({render_obj}, trace_bg1, trace_bg2,
                                    dummy_palette, room->GetDungeonState(),
                                    &trace_layout_bg1, reset_events,
                                    &trace_layout_bg2);
        reset_events = false;
        append_object_traces(render_obj, "room_object", list,
                             static_cast<int>(i));
        if (!contacts.empty() && !objs[i].is_expanded_) {
          contact_traces.push_back({static_cast<int>(i), objs[i].id_,
                                    objs[i].size(), list, objs[i].x(),
                                    objs[i].y(), obj_trace});
        }
      }
    }
  }

  // Pass 2: room doors.
  {
    const auto& doors = room->GetDoors();
    for (int i = 0; i < static_cast<int>(doors.size()); ++i) {
      const auto& door = doors[i];
      ObjectDrawer::DoorDef door_def;
      door_def.type = door.type;
      door_def.direction = door.direction;
      door_def.position = door.position;
      auto door_traces =
          drawer.TraceDoorTiles(door_def, i, room->GetDungeonState());
      std::array<int, 2> layer_counts{0, 0};
      for (const auto& t : door_traces) {
        ++layer_counts[t.layer == RoomObject::BG2 ? 1 : 0];
      }
      std::array<int, 2> layer_cursors{0, 0};
      for (const auto& t : door_traces) {
        const int bidx = t.layer == RoomObject::BG2 ? 1 : 0;
        const int per_layer_idx = layer_cursors[bidx]++;
        if (!in_window(t.x_tile, t.y_tile)) {
          continue;
        }
        WallJointWriterEntry entry;
        entry.draw_order = next_draw_order;
        entry.source_kind = "door";
        entry.door_index = i;
        entry.door_type = static_cast<int>(static_cast<uint8_t>(door.type));
        entry.door_direction =
            static_cast<int>(static_cast<uint8_t>(door.direction));
        entry.door_name =
            absl::StrFormat("%s %s", GetDoorDirectionName(door.direction),
                            GetDoorTypeName(door.type));
        entry.target_layer = t.layer == RoomObject::BG2 ? "bg2" : "bg1";
        entry.tile = DecodeWallJointWord(TraceWord(t));

        const auto match = ResolveDoorPatternMatch(
            rom, door, t, per_layer_idx,
            static_cast<size_t>(layer_counts[bidx]), legacy_ptr,
            request.ignore_legacy_tile_patterns,
            request.tile_pattern_word_overrides);
        entry.pattern_col = match.col;
        entry.pattern_row = match.row;
        entry.pattern_index = match.index;
        entry.pattern_pc_address = match.pc_address;
        entry.class_label = match.class_label;
        entry.role_group = match.role_group;
        entry.provenance = match.provenance;
        entry.inherited = match.inherited;
        entry.unmodeled = match.unmodeled;
        entry.unmodeled_reason = match.unmodeled_reason;
        window_writers[win_index(t.x_tile, t.y_tile)].push_back(
            std::move(entry));
      }
      ++next_draw_order;
    }
  }

  // Pass 3: special tables (torches / pushable blocks).
  {
    constexpr uint16_t kRoomDrawObj_PushableBlock = 0x0E52;
    constexpr uint16_t kRoomDrawObj_TorchUnlit = 0x0EC2;
    constexpr uint16_t kRoomDrawObj_TorchLit = 0x0ECA;
    const auto& objs = room->GetTileObjects();
    for (size_t i = 0; i < objs.size(); ++i) {
      const auto& obj = objs[i];
      if (!IsSpecialTableObject(obj)) {
        continue;
      }
      const uint16_t off =
          (obj.options() & ObjectOption::Block) != ObjectOption::Nothing
              ? kRoomDrawObj_PushableBlock
              : (obj.lit_ ? kRoomDrawObj_TorchLit : kRoomDrawObj_TorchUnlit);
      obj_trace.clear();
      (void)drawer.DrawRoomDrawObjectData2x2(static_cast<uint16_t>(obj.id_),
                                             obj.x_, obj.y_, obj.layer_, off,
                                             trace_bg1, trace_bg2);
      for (const auto& t : obj_trace) {
        if (!in_window(t.x_tile, t.y_tile)) {
          continue;
        }
        WallJointWriterEntry entry;
        entry.draw_order = next_draw_order;
        entry.source_kind = "special_table";
        entry.object_index = static_cast<int>(i);
        entry.object_id = static_cast<int>(static_cast<uint16_t>(obj.id_));
        entry.object_x = obj.x_;
        entry.object_y = obj.y_;
        entry.object_size = obj.size_;
        entry.target_layer = t.layer == RoomObject::BG2 ? "bg2" : "bg1";
        entry.tile = DecodeWallJointWord(TraceWord(t));
        entry.role_group = "Special Table";
        entry.class_label =
            (obj.options() & ObjectOption::Block) != ObjectOption::Nothing
                ? "Pushable Block ($0E52)"
                : (obj.lit_ ? "Lightable Torch Lit ($0ECA)"
                            : "Lightable Torch Unlit ($0EC2)");
        entry.provenance = WallJointProvenance::kUnmodeledSource;
        entry.inherited = true;
        entry.unmodeled = true;
        entry.unmodeled_reason =
            "Drawn from special ROM table outside wall-profile objects";
        window_writers[win_index(t.x_tile, t.y_tile)].push_back(
            std::move(entry));
      }
      ++next_draw_order;
    }
  }

  drawer.ClearTraceCollector();

  // Retrieve composed room tilemaps and collision tables.
  RoomTilemaps tilemaps = ComposeYazeRoomTilemaps(*room);
  const auto collision_input = MakeRoomCollisionInput(*room, tilemaps);
  RoomCollisionMaps collision_maps;
  if (kit_source_kind == "project_wall_profiles" && resolver &&
      resolver->HasRoom(request.room_id)) {
    // The editable ROM has no compiled wall selector. Apply the project's
    // tile types before the basic flip, object and door attribute passes.
    ASSIGN_OR_RETURN(const auto types,
                     resolver->TileTypesForRoom(request.room_id));
    auto table = LoadRoomTileAttributeTable(
        *rom, request.room_id,
        types.base_blockset.value_or(collision_input.blockset));
    for (const auto& [tile, attr] : types.overrides)
      table[tile] = attr;
    collision_maps =
        ComputeRoomCollisionMapsWithTable(*rom, collision_input, table);
  } else {
    collision_maps = ComputeRoomCollisionMaps(*rom, collision_input);
  }
  const auto tile_type_names =
      Zelda3Labels::GetTileTypeNames(DetectTileTypeNameSet(*rom));

  const auto& layer_merge = room->layer_merging();

  auto summarize_cell = [&](int cx, int cy,
                            std::vector<WallJointWriterEntry>* out_writers,
                            std::optional<WallJointWriterEntry>* out_bg1_writer,
                            std::optional<WallJointWriterEntry>* out_bg2_writer,
                            std::optional<WallJointWriterEntry>* out_eff_writer,
                            uint16_t* out_bg1_word, uint16_t* out_bg2_word,
                            std::string* out_eff_layer,
                            std::string* out_comp_mode,
                            int* out_overwritten_count, bool* out_bg_comp) {
    auto cell_writers = window_writers[win_index(cx, cy)];
    const size_t pos = static_cast<size_t>(cy * 64 + cx);
    uint16_t bg1_w = pos < tilemaps.bg1.size() ? tilemaps.bg1[pos] : 0;
    uint16_t bg2_w = pos < tilemaps.bg2.size() ? tilemaps.bg2[pos] : 0;

    // Fallback when Room ran without GameData (minimal test ROMs).
    int traced_last_bg1 = -1;
    int traced_last_bg2 = -1;
    for (int i = 0; i < static_cast<int>(cell_writers.size()); ++i) {
      if (cell_writers[i].target_layer == "bg2") {
        traced_last_bg2 = i;
      } else {
        traced_last_bg1 = i;
      }
    }
    if (bg1_w == 0 && traced_last_bg1 >= 0 && !has_game_data) {
      bg1_w = cell_writers[traced_last_bg1].tile.word;
    }
    if (bg2_w == 0 && traced_last_bg2 >= 0 && !has_game_data) {
      bg2_w = cell_writers[traced_last_bg2].tile.word;
    }

    auto reconcile_bg = [&](const std::string& bg_name, uint16_t final_word,
                            int& last_traced_idx) {
      if (final_word == 0) {
        return;
      }
      if (last_traced_idx >= 0 &&
          cell_writers[last_traced_idx].tile.word == final_word) {
        return;
      }
      WallJointWriterEntry extra;
      extra.draw_order = next_draw_order++;
      extra.source_kind =
          last_traced_idx >= 0 ? "unmodeled" : "layout_background";
      extra.target_layer = bg_name;
      extra.tile = DecodeWallJointWord(final_word);
      extra.provenance = WallJointProvenance::kUnmodeledSource;
      extra.unmodeled = true;
      extra.unmodeled_reason =
          last_traced_idx >= 0
              ? absl::StrFormat(
                    "Final %s tile word ($%04X) replaced traced writer ($%04X) "
                    "outside modeled object/door traces",
                    bg_name, final_word,
                    cell_writers[last_traced_idx].tile.word)
              : absl::StrFormat(
                    "Final %s tile word ($%04X) present in room tilemap "
                    "without a traced object/door writer",
                    bg_name, final_word);
      cell_writers.push_back(std::move(extra));
      last_traced_idx = static_cast<int>(cell_writers.size()) - 1;
    };

    reconcile_bg("bg1", bg1_w, traced_last_bg1);
    reconcile_bg("bg2", bg2_w, traced_last_bg2);

    int overwritten = 0;
    for (int i = 0; i < static_cast<int>(cell_writers.size()); ++i) {
      const bool is_bg2 = cell_writers[i].target_layer == "bg2";
      const int final_idx = is_bg2 ? traced_last_bg2 : traced_last_bg1;
      if (i == final_idx) {
        cell_writers[i].is_final_bg_writer = true;
        cell_writers[i].overwritten_same_layer = false;
      } else {
        cell_writers[i].is_final_bg_writer = false;
        cell_writers[i].overwritten_same_layer = true;
        ++overwritten;
      }
    }

    if (traced_last_bg1 >= 0) {
      *out_bg1_writer = cell_writers[traced_last_bg1];
    }
    if (traced_last_bg2 >= 0) {
      *out_bg2_writer = cell_writers[traced_last_bg2];
    }

    const bool bg_comp = (bg1_w != 0 && bg2_w != 0);
    std::string eff_layer = "none";
    if (request.layer == WallJointLayerFilter::kBg1) {
      eff_layer = bg1_w != 0 ? "bg1" : "none";
    } else if (request.layer == WallJointLayerFilter::kBg2) {
      eff_layer = bg2_w != 0 ? "bg2" : "none";
    } else {
      if (bg1_w != 0 && bg2_w == 0) {
        eff_layer = "bg1";
      } else if (bg2_w != 0 && bg1_w == 0) {
        eff_layer = "bg2";
      } else if (bg1_w != 0 && bg2_w != 0) {
        const bool bg1_pri = (bg1_w & 0x2000) != 0;
        const bool bg2_pri = (bg2_w & 0x2000) != 0;
        if (layer_merge.Layer2Visible && layer_merge.Layer2OnTop &&
            !(bg1_pri && !bg2_pri)) {
          eff_layer = "bg2";
        } else {
          eff_layer = "bg1";
        }
      }
    }

    if (eff_layer == "bg1" && out_bg1_writer->has_value()) {
      *out_eff_writer = *out_bg1_writer;
    } else if (eff_layer == "bg2" && out_bg2_writer->has_value()) {
      *out_eff_writer = *out_bg2_writer;
    }

    std::string comp_mode = "empty";
    if (eff_layer != "none") {
      if (overwritten > 0 && bg_comp) {
        comp_mode = "same_layer_overwrite_and_bg_composition";
      } else if (overwritten > 0) {
        comp_mode = "same_layer_overwrite";
      } else if (bg_comp) {
        comp_mode = "bg_composition";
      } else {
        comp_mode = "single_layer";
      }
    }

    *out_writers = std::move(cell_writers);
    *out_bg1_word = bg1_w;
    *out_bg2_word = bg2_w;
    *out_eff_layer = eff_layer;
    *out_comp_mode = comp_mode;
    *out_overwritten_count = overwritten;
    *out_bg_comp = bg_comp;
  };

  WallJointInspectResult result;
  result.room_id = request.room_id;
  result.tile_x = request.tile_x;
  result.tile_y = request.tile_y;
  result.layer_filter = request.layer;
  result.entrance_id = request.entrance_id;
  result.graphics_entrance_id = request.graphics_entrance_id;
  result.room_blockset = room->blockset();
  result.effective_blockset = room->EffectiveBlockset();
  result.main_blockset = room->resolved_main_blockset();
  result.palette_id = room->palette();
  const auto room_blocks = room->blocks();
  std::copy_n(room_blocks.begin(), result.graphics_sheets.size(),
              result.graphics_sheets.begin());

  result.kit_source_kind = kit_source_kind;
  result.profile_id = active_profile ? active_profile->profile_id : 0;
  result.profile_name = profile_name;
  result.kit_name = kit_name;
  result.words_file = words_file;
  result.kit_assigned_rooms = std::move(kit_assigned_rooms);

  result.layer_merge_id = layer_merge.ID;
  result.layer_merge_name = layer_merge.Name;
  result.layer2_on_top = layer_merge.Layer2OnTop;
  result.layer2_translucent = layer_merge.Layer2Translucent;
  result.layer2_visible = layer_merge.Layer2Visible;

  summarize_cell(request.tile_x, request.tile_y, &result.writers,
                 &result.final_bg1_writer, &result.final_bg2_writer,
                 &result.effective_writer, &result.bg1_word, &result.bg2_word,
                 &result.effective_layer, &result.composition_mode,
                 &result.same_layer_overwritten_count, &result.bg_composited);

  if (!contact_path.empty()) {
    result.contact_library = contact_path.string();
    auto owner = [](const std::optional<WallJointWriterEntry>& writer) {
      if (!writer || writer->source_kind == "unmodeled" ||
          writer->source_kind == "layout_background")
        return StairContactFinalOwner{};
      return StairContactFinalOwner{true, writer->source_kind == "room_object"
                                              ? writer->object_index
                                              : -1};
    };
    result.stair_contacts = InspectStairContactCell(
        contacts, contact_traces, request.tile_x, request.tile_y,
        {owner(result.final_bg1_writer), owner(result.final_bg2_writer)});
  }
  result.bg1_tile = DecodeWallJointWord(result.bg1_word);
  result.bg2_tile = DecodeWallJointWord(result.bg2_word);
  if (result.effective_layer == "bg1") {
    result.effective_tile = result.bg1_tile;
  } else if (result.effective_layer == "bg2") {
    result.effective_tile = result.bg2_tile;
  }

  if (result.effective_tile.in_bg_sheet_range &&
      result.effective_tile.vram_slot < 8) {
    result.source_sheet_id =
        result.graphics_sheets[result.effective_tile.vram_slot];
    if (active_profile.has_value()) {
      result.sheet_overridden =
          active_profile->sheet_overrides.contains(result.source_sheet_id);
      if (const auto remap_it =
              active_profile->sheet_window_remaps.find(result.source_sheet_id);
          remap_it != active_profile->sheet_window_remaps.end()) {
        result.sheet_remapped = true;
        result.remapped_target_sheet = remap_it->second.target_sheet;
        result.remapped_world = remap_it->second.world;
      }
    }
  }

  result.upper_attr = collision_maps.upper(request.tile_x, request.tile_y);
  result.upper_name = SafeTileTypeName(result.upper_attr, tile_type_names);
  result.upper_source = CollisionSourceName(
      collision_maps.sources[request.tile_y * 64 + request.tile_x]);
  result.lower_attr = collision_maps.lower(request.tile_x, request.tile_y);
  result.lower_name = SafeTileTypeName(result.lower_attr, tile_type_names);
  result.lower_source = CollisionSourceName(
      collision_maps
          .sources[kCollisionMapTiles + request.tile_y * 64 + request.tile_x]);
  if (room->HasCollisionOverride(request.tile_x, request.tile_y)) {
    result.has_custom_collision_override = true;
    result.custom_collision_tile =
        room->GetCollisionTile(request.tile_x, request.tile_y);
    result.custom_collision_name =
        SafeTileTypeName(result.custom_collision_tile, tile_type_names);
  }

  if (result.effective_writer.has_value()) {
    const auto& w = *result.effective_writer;
    result.provenance = w.provenance;
    result.inherited = w.inherited;
    result.unmodeled = w.unmodeled;
    result.unmodeled_reason = w.unmodeled_reason;
    if (w.provenance == WallJointProvenance::kWallProfileClassOverride &&
        !words_file.empty() && w.object_id >= 0) {
      result.editable_words_file = words_file;
      result.editable_class_id = static_cast<uint16_t>(w.object_id);
      result.editable_pattern_col = w.pattern_col;
      result.editable_pattern_row = w.pattern_row;
      result.editable_pattern_index = w.pattern_index;
      result.editable_pc_address = w.pattern_pc_address;
    } else if (w.source_kind == "room_object" && w.object_id >= 0) {
      result.editable_class_id = static_cast<uint16_t>(w.object_id);
      result.editable_pattern_col = w.pattern_col;
      result.editable_pattern_row = w.pattern_row;
      result.editable_pattern_index = w.pattern_index;
      result.editable_pc_address = w.pattern_pc_address;
    } else if (w.source_kind == "door" && w.door_type >= 0 &&
               w.door_direction >= 0) {
      result.editable_door_direction =
          static_cast<DoorDirection>(w.door_direction);
      result.editable_door_type = static_cast<DoorType>(w.door_type);
      result.editable_pattern_col = w.pattern_col;
      result.editable_pattern_row = w.pattern_row;
      result.editable_pattern_index = w.pattern_index;
      result.editable_pc_address = w.pattern_pc_address;
    }
  } else {
    result.provenance = WallJointProvenance::kEmpty;
  }

  // Populate neighborhood cells if requested.
  if (r > 0) {
    result.neighbors.reserve(static_cast<size_t>(win_w * win_h));
    for (int cy = y_min; cy <= y_max; ++cy) {
      for (int cx = x_min; cx <= x_max; ++cx) {
        std::vector<WallJointWriterEntry> nw;
        std::optional<WallJointWriterEntry> nb1, nb2, neff;
        uint16_t bw1 = 0, bw2 = 0;
        std::string elayer, cmode;
        int over_cnt = 0;
        bool bgc = false;
        summarize_cell(cx, cy, &nw, &nb1, &nb2, &neff, &bw1, &bw2, &elayer,
                       &cmode, &over_cnt, &bgc);
        WallJointNeighborCell cell;
        cell.tile_x = cx;
        cell.tile_y = cy;
        cell.bg1_word = bw1;
        cell.bg2_word = bw2;
        cell.effective_layer = elayer;
        cell.effective_tile = elayer == "bg2" ? DecodeWallJointWord(bw2)
                                              : DecodeWallJointWord(bw1);
        if (cell.effective_tile.in_bg_sheet_range &&
            cell.effective_tile.vram_slot < 8) {
          cell.source_sheet_id =
              result.graphics_sheets[cell.effective_tile.vram_slot];
        }
        if (neff.has_value()) {
          cell.final_object_id = neff->object_id;
          cell.final_source_kind = neff->source_kind;
          cell.provenance = WallJointProvenanceName(neff->provenance);
          cell.inherited = neff->inherited;
          cell.unmodeled = neff->unmodeled;
          cell.pattern_col = neff->pattern_col;
          cell.pattern_row = neff->pattern_row;
        } else {
          cell.provenance = "empty";
        }
        cell.has_custom_collision = room->HasCollisionOverride(cx, cy);
        cell.upper_attr = collision_maps.upper(cx, cy);
        cell.lower_attr = collision_maps.lower(cx, cy);
        result.neighbors.push_back(std::move(cell));
      }
    }
  }

  // Separate measured cross-room character usage scan (never conflated with
  // kit_assigned_rooms).
  if (request.scan_character_usage && result.effective_tile.tile_id != 0 &&
      has_game_data) {
    result.usage_scan_performed = true;
    const uint16_t target_tile_id = result.effective_tile.tile_id;
    const int target_slot = result.effective_tile.vram_slot;
    const int target_sheet = result.source_sheet_id;
    const bool check_sheet =
        result.effective_tile.in_bg_sheet_range && target_sheet >= 0;
    const int limit = request.max_usage_scan_rooms > 0
                          ? std::min(room_count, request.max_usage_scan_rooms)
                          : room_count;

    gfx::BackgroundBuffer scan_bg1(512, 512);
    gfx::BackgroundBuffer scan_bg2(512, 512);
    for (int cand_id = 0; cand_id < limit; ++cand_id) {
      if (cand_id == request.room_id) {
        continue;
      }
      ++result.rooms_scanned;
      Room cand = LoadRoomFromRom(rom, cand_id);
      std::optional<CompiledWallProfile> cand_profile;
      if (compiled_meta.has_value()) {
        auto rp = compiled_meta->ResolveRoom(*rom, cand_id, cand.blockset());
        if (rp.ok()) {
          cand_profile = std::move(*rp);
        }
      } else if (resolver.has_value() && resolver->HasRoom(cand_id)) {
        auto rp = resolver->ResolveForRoom(cand_id, *rom);
        if (rp.ok()) {
          cand_profile = std::move(*rp);
        }
      }

      if (check_sheet) {
        const uint8_t render_blockset =
            cand_profile && cand_profile->blockset != 0xFF
                ? cand_profile->blockset
                : cand.blockset();
        const auto mres = ResolveRoomMainBlockset(cand_id, cand.blockset(),
                                                  0xFF, *active_game_data);
        const uint8_t main_b = mres.main_blockset;
        if (main_b >= active_game_data->main_blockset_ids.size()) {
          continue;
        }
        uint8_t cand_sheet =
            active_game_data->main_blockset_ids[main_b][target_slot];
        if (target_slot >= 3 && target_slot <= 6 &&
            render_blockset < active_game_data->room_blockset_ids.size()) {
          const uint8_t rs =
              active_game_data
                  ->room_blockset_ids[render_blockset][target_slot - 3];
          if (rs != 0) {
            cand_sheet = rs;
          }
        }
        if (cand_sheet != target_sheet) {
          continue;
        }
      }

      // Fast trace-only tilemap reconstruction for candidate room.
      ObjectDrawer cand_drawer(rom, cand_id, nullptr);
      if (cand_profile.has_value()) {
        cand_drawer.SetCompiledWallProfileOverride(cand_profile);
      }
      cand_drawer.SetRoomFloorGraphics(cand.floor1(), cand.floor2());
      cand_drawer.SetIgnoreTilePatterns(request.ignore_legacy_tile_patterns);
      cand_drawer.SetRoomTag2(static_cast<int>(cand.tag2()));
      std::array<uint16_t, kRoomTilemapWords> cand_bg1{};
      std::array<uint16_t, kRoomTilemapWords> cand_bg2{};
      std::vector<ObjectDrawer::TileTrace> ctrace;
      cand_drawer.SetTraceCollector(&ctrace, /*trace_only=*/true);

      auto record_traces = [&]() {
        for (const auto& t : ctrace) {
          if (t.x_tile < 0 || t.x_tile >= 64 || t.y_tile < 0 ||
              t.y_tile >= 64) {
            continue;
          }
          const size_t p = static_cast<size_t>(t.y_tile * 64 + t.x_tile);
          (t.layer == RoomObject::BG2 ? cand_bg2 : cand_bg1)[p] = TraceWord(t);
        }
      };

      RoomLayout cand_layout(rom);
      if (cand_layout.LoadLayout(cand.layout_id()).ok()) {
        const auto& layout_objs = cand_layout.GetObjects();
        if (!layout_objs.empty()) {
          std::vector<RoomObject> lvec = layout_objs;
          for (auto& o : lvec) {
            o.SetRom(rom);
            o.layer_ = RoomObject::LayerType::BG1;
          }
          ctrace.clear();
          (void)cand_drawer.DrawObjectList(lvec, scan_bg1, scan_bg2,
                                           dummy_palette, nullptr, nullptr,
                                           true, nullptr);
          record_traces();
        }
      }
      bool reset_ev = true;
      for (int list = 0; list < 3; ++list) {
        std::vector<RoomObject> chunk;
        for (const auto& o : cand.GetTileObjects()) {
          if (IsSpecialTableObject(o)) {
            continue;
          }
          int lv = o.GetLayerValue();
          if (lv > 2) {
            lv = 2;
          }
          if (lv == list) {
            RoomObject ro = o;
            ro.SetRom(rom);
            ro.layer_ =
                MapRoomObjectListIndexToDrawLayer(static_cast<uint8_t>(lv));
            chunk.push_back(std::move(ro));
          }
        }
        if (!chunk.empty()) {
          ctrace.clear();
          (void)cand_drawer.DrawObjectList(chunk, scan_bg1, scan_bg2,
                                           dummy_palette, nullptr, nullptr,
                                           reset_ev, nullptr);
          reset_ev = false;
          record_traces();
        }
      }
      for (int di = 0; di < static_cast<int>(cand.GetDoors().size()); ++di) {
        const auto& d = cand.GetDoors()[di];
        ctrace = cand_drawer.TraceDoorTiles(
            ObjectDrawer::DoorDef{d.type, d.direction, d.position}, di,
            nullptr);
        record_traces();
      }

      int hits1 = 0;
      int hits2 = 0;
      for (size_t p = 0; p < kRoomTilemapWords; ++p) {
        if (cand_bg1[p] != 0 && (cand_bg1[p] & 0x03FF) == target_tile_id) {
          ++hits1;
        }
        if (cand_bg2[p] != 0 && (cand_bg2[p] & 0x03FF) == target_tile_id) {
          ++hits2;
        }
      }
      if (hits1 > 0 || hits2 > 0) {
        result.measured_character_uses.push_back({cand_id, hits1, hits2});
      }
    }
  }

  return result;
}

}  // namespace yaze::zelda3
