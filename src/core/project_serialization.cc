#include "core/project_internal.h"

#include <algorithm>
#include <vector>

namespace yaze {
namespace project {

using namespace project_internal;

namespace {

// Reopening can reorder hash tables. Sort references so an unchanged Save
// produces the same descriptor without copying label tables or asset lists.
template <typename Map>
auto EntriesByKey(const Map& map) {
  std::vector<const typename Map::value_type*> entries;
  entries.reserve(map.size());
  for (const auto& entry : map)
    entries.push_back(&entry);
  std::sort(entries.begin(), entries.end(),
            [](const auto* left, const auto* right) {
              return left->first < right->first;
            });
  return entries;
}

absl::Status ParseProjectInteger(const std::string& value,
                                 const std::string& section,
                                 const std::string& key, int* output) {
  int parsed;
  if (!absl::SimpleAtoi(value, &parsed)) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Invalid integer value for [%s] %s: '%s'", section, key, value));
  }
  *output = parsed;
  return absl::OkStatus();
}

bool ParseBool(const std::string& value) {
  return value == "true" || value == "1" || value == "yes";
}

float ParseFloat(const std::string& value) {
  try {
    return std::stof(value);
  } catch (...) {
    return 0.0f;
  }
}

std::vector<std::string> ParseStringList(const std::string& value) {
  std::vector<std::string> result;
  if (value.empty())
    return result;

  std::vector<std::string> parts = absl::StrSplit(value, ',');
  for (const auto& part : parts) {
    std::string trimmed = std::string(part);
    trimmed.erase(0, trimmed.find_first_not_of(" \t"));
    trimmed.erase(trimmed.find_last_not_of(" \t") + 1);
    if (!trimmed.empty()) {
      result.push_back(trimmed);
    }
  }
  return result;
}

std::vector<std::string> ParsePositionalStringList(const std::string& value) {
  std::vector<std::string> result;
  if (value.empty())
    return result;

  std::vector<std::string> parts = absl::StrSplit(value, ',');
  result.reserve(parts.size());
  for (const auto& part : parts) {
    std::string trimmed = part;
    trimmed.erase(0, trimmed.find_first_not_of(" \t"));
    trimmed.erase(trimmed.find_last_not_of(" \t") + 1);
    result.push_back(std::move(trimmed));
  }
  return result;
}

std::vector<uint16_t> ParseHexUintList(const std::string& value) {
  std::vector<uint16_t> result;
  if (value.empty()) {
    return result;
  }

  auto parts = ParseStringList(value);
  result.reserve(parts.size());
  for (const auto& part : parts) {
    std::string token = part;
    if (token.rfind("0x", 0) == 0 || token.rfind("0X", 0) == 0) {
      token = token.substr(2);
      try {
        result.push_back(static_cast<uint16_t>(std::stoul(token, nullptr, 16)));
      } catch (...) {
        // Ignore malformed entries
      }
    } else {
      try {
        result.push_back(static_cast<uint16_t>(std::stoul(token, nullptr, 10)));
      } catch (...) {
        // Ignore malformed entries
      }
    }
  }
  return result;
}

std::string FormatHexUintList(const std::vector<uint16_t>& values) {
  return absl::StrJoin(values, ",", [](std::string* out, uint16_t value) {
    out->append(absl::StrFormat("0x%02X", value));
  });
}

// Before 2026-09-25 the gfx group editor keyed blockset, roomset and
// spriteset labels as "0x" + decimal digits (spriteset 12 -> "0x12", which the
// label resolver reads as hex 18); the paletteset editor did the same until
// 2026-09-26. Canonical keys are decimal. On load:
// existing decimal keys win; "0x" + only decimal digits is that old format and
// is read as decimal; other hex keys ("0x0C") are read as hex.

std::map<uint16_t, std::vector<uint16_t>> ParseHexUintListMap(
    const std::string& value) {
  std::map<uint16_t, std::vector<uint16_t>> result;
  for (absl::string_view entry : absl::StrSplit(value, ';')) {
    const size_t colon = entry.find(':');
    if (colon == absl::string_view::npos) {
      continue;
    }
    const auto keys = ParseHexUintList(std::string(entry.substr(0, colon)));
    if (keys.size() != 1) {
      continue;
    }
    result[keys.front()] =
        ParseHexUintList(std::string(entry.substr(colon + 1)));
  }
  return result;
}

std::string FormatHexUintListMap(
    const std::map<uint16_t, std::vector<uint16_t>>& values) {
  return absl::StrJoin(values, ";", [](std::string* out, const auto& entry) {
    out->append(absl::StrFormat("0x%02X:", entry.first));
    out->append(absl::StrJoin(entry.second, ","));
  });
}

std::string FormatHexUint32(uint32_t value) {
  return absl::StrFormat("0x%06X", value);
}

}  // namespace

namespace {
// A '\r' not followed by '\n' is a classic-Mac line ending. The parser can
// normalize CRLF, but a lone CR would split a line somewhere it does not
// expect, so both directions refuse it.
bool ContainsLoneCarriageReturn(const std::string& content) {
  for (size_t i = 0; i < content.size(); ++i) {
    if (content[i] == '\r' &&
        (i + 1 >= content.size() || content[i + 1] != '\n')) {
      return true;
    }
  }
  return false;
}

constexpr absl::string_view kProjectFileFooter = "# End of YAZE Project File";

// Sections ParseFromString models. Everything else is passed through.
bool IsKnownProjectSection(absl::string_view name) {
  static constexpr absl::string_view kKnown[] = {"project",
                                                 "files",
                                                 "sprite_assets",
                                                 "rom",
                                                 "feature_flags",
                                                 "workspace",
                                                 "dungeon_overlay",
                                                 "graphics_sheets",
                                                 "atlas",
                                                 "planning",
                                                 "rom_addresses",
                                                 "custom_objects",
                                                 "agent_settings",
                                                 "build",
                                                 "keybindings",
                                                 "editor_visibility",
                                                 "zscream_compatibility",
                                                 "music"};
  if (absl::StartsWith(name, "labels_")) {
    return true;
  }
  return std::find(std::begin(kKnown), std::end(kKnown), name) !=
         std::end(kKnown);
}

// Comments SerializeToString writes itself; keeping them would duplicate
// them on every save.
bool IsGeneratedProjectComment(absl::string_view line, bool before_sections) {
  if (line == kProjectFileFooter) {
    return true;
  }
  if (!before_sections) {
    return false;
  }
  return absl::StartsWith(line, "# yaze Project File") ||
         absl::StartsWith(line, "# Format Version:") ||
         absl::StartsWith(line, "# Generated by YAZE") ||
         absl::StartsWith(line, "# Last Modified:");
}

ProjectFilePassthrough::Section& PassthroughSection(
    ProjectFilePassthrough& passthrough, const std::string& name) {
  for (auto& section : passthrough.sections) {
    if (section.name == name) {
      return section;
    }
  }
  passthrough.sections.push_back({name, false, {}});
  return passthrough.sections.back();
}

bool IsKeyLine(absl::string_view line) {
  return !line.empty() && line.front() != '#' &&
         line.find('=') != absl::string_view::npos;
}

// Writes `canonical` (SerializeToString's own output) with the passthrough
// lines put back. See ProjectFilePassthrough for the placement rules.
std::string MergeProjectFilePassthrough(
    const std::string& canonical, const ProjectFilePassthrough& passthrough) {
  if (passthrough.empty()) {
    return canonical;
  }
  using Kind = ProjectFilePassthrough::Line::Kind;

  struct CanonicalSection {
    std::string header;
    std::string name;
    std::vector<std::string> lines;
  };
  std::vector<std::string> preamble;
  std::vector<CanonicalSection> canonical_sections;
  bool has_footer = false;
  for (absl::string_view line : absl::StrSplit(canonical, '\n')) {
    if (line == kProjectFileFooter) {
      has_footer = true;
      continue;
    }
    if (line.size() >= 2 && line.front() == '[' && line.back() == ']') {
      canonical_sections.push_back(
          {std::string(line),
           std::string(line.substr(1, line.size() - 2)),
           {}});
      continue;
    }
    if (line.empty()) {
      continue;
    }
    (canonical_sections.empty() ? preamble : canonical_sections.back().lines)
        .push_back(std::string(line));
  }

  auto find_section =
      [&](absl::string_view name) -> const ProjectFilePassthrough::Section* {
    for (const auto& section : passthrough.sections) {
      if (section.name == name) {
        return &section;
      }
    }
    return nullptr;
  };

  std::ostringstream out;
  // Every comment and unknown line of `section`, in file order.
  auto write_all = [&](const ProjectFilePassthrough::Section& section) {
    for (const auto& line : section.lines) {
      if (line.kind != Kind::kKnownKey) {
        out << line.text << "\n";
      }
    }
  };

  for (const auto& line : preamble) {
    out << line << "\n";
  }
  out << "\n";
  if (const auto* before = find_section(""); before != nullptr) {
    write_all(*before);
    if (!before->lines.empty()) {
      out << "\n";
    }
  }

  std::vector<const ProjectFilePassthrough::Section*> merged;
  for (const auto& section : canonical_sections) {
    out << section.header << "\n";
    const auto* kept = find_section(section.name);
    if (kept == nullptr) {
      for (const auto& line : section.lines) {
        out << line << "\n";
      }
      out << "\n";
      continue;
    }
    merged.push_back(kept);

    // Comments belong to the next key line after them in the file.
    std::vector<std::pair<std::string, std::vector<std::string>>> anchored;
    std::vector<std::string> pending;
    std::vector<std::pair<std::string, std::vector<std::string>>> unknown;
    for (const auto& line : kept->lines) {
      if (line.kind == Kind::kComment) {
        pending.push_back(line.text);
      } else if (line.kind == Kind::kUnknownLine) {
        unknown.push_back({line.text, std::move(pending)});
        pending.clear();
      } else if (!pending.empty()) {
        anchored.push_back({line.key, std::move(pending)});
        pending.clear();
      }
    }
    std::vector<bool> anchor_written(anchored.size(), false);
    for (const auto& line : section.lines) {
      if (IsKeyLine(line)) {
        const std::string key = ParseKeyValue(line).first;
        for (size_t i = 0; i < anchored.size(); ++i) {
          if (!anchor_written[i] && anchored[i].first == key) {
            for (const auto& comment : anchored[i].second) {
              out << comment << "\n";
            }
            anchor_written[i] = true;
          }
        }
      }
      out << line << "\n";
    }
    for (const auto& [text, comments] : unknown) {
      for (const auto& comment : comments) {
        out << comment << "\n";
      }
      out << text << "\n";
    }
    // Comments whose key this build no longer writes, then trailing ones.
    for (size_t i = 0; i < anchored.size(); ++i) {
      if (!anchor_written[i]) {
        for (const auto& comment : anchored[i].second) {
          out << comment << "\n";
        }
      }
    }
    for (const auto& comment : pending) {
      out << comment << "\n";
    }
    out << "\n";
  }

  // Unknown sections, and known sections this build left out (for example
  // an emptied [graphics_sheets]) that still carry comments or unknown keys.
  for (const auto& section : passthrough.sections) {
    if (section.name.empty() ||
        std::find(merged.begin(), merged.end(), &section) != merged.end()) {
      continue;
    }
    const bool has_content = std::any_of(
        section.lines.begin(), section.lines.end(),
        [](const auto& line) { return line.kind != Kind::kKnownKey; });
    if (!has_content) {
      continue;
    }
    out << "[" << section.name << "]\n";
    write_all(section);
    out << "\n";
  }

  if (has_footer) {
    out << kProjectFileFooter << "\n";
  }
  return out.str();
}
}  // namespace

bool IsKnownProjectFileSection(absl::string_view name) {
  return IsKnownProjectSection(name);
}

absl::StatusOr<std::string> YazeProject::SerializeToString() const {
  std::ostringstream file;

  // Write header comment
  file << "# yaze Project File\n";
  file << "# Format Version: 2.0\n";
  file << "# Generated by YAZE " << metadata.yaze_version << "\n";
  file << "# Last Modified: " << metadata.last_modified << "\n\n";

  // Project section
  file << "[project]\n";
  file << "name=" << name << "\n";
  file << "description=" << metadata.description << "\n";
  file << "author=" << metadata.author << "\n";
  file << "license=" << metadata.license << "\n";
  file << "version=" << metadata.version << "\n";
  file << "created_date=" << metadata.created_date << "\n";
  file << "last_modified=" << metadata.last_modified << "\n";
  file << "yaze_version=" << metadata.yaze_version << "\n";
  file << "created_by=" << metadata.created_by << "\n";
  file << "project_id=" << metadata.project_id << "\n";
  if (!overlay_terrain.empty()) {
    if (overlay_terrain.find_first_of("\r\n") != std::string::npos)
      return absl::InvalidArgumentError("Invalid multiline overlay terrain");
    file << "overlay_terrain=" << overlay_terrain << "\n";
  }
  if (!minish_terrain.empty()) {
    if (minish_terrain.find_first_of("\r\n") != std::string::npos)
      return absl::InvalidArgumentError("Invalid multiline Minish terrain");
    file << "minish_terrain=" << minish_terrain << "\n";
  }
  file << "tags=" << absl::StrJoin(metadata.tags, ",") << "\n\n";

  // Files section
  file << "[files]\n";
  file << "rom_filename=" << GetRelativePath(rom_filename) << "\n";
  file << "rom_backup_folder=" << GetRelativePath(rom_backup_folder) << "\n";
  file << "code_folder=" << GetRelativePath(code_folder) << "\n";
  file << "assets_folder=" << GetRelativePath(assets_folder) << "\n";
  file << "patches_folder=" << GetRelativePath(patches_folder) << "\n";
  file << "labels_filename=" << GetRelativePath(labels_filename) << "\n";
  file << "symbols_filename=" << GetRelativePath(symbols_filename) << "\n";
  if (!overworld_graphics_preview.empty()) {
    file << "overworld_graphics_preview="
         << GetRelativePath(overworld_graphics_preview) << "\n";
  }
  if (!overworld_shape_presets.empty()) {
    file << "overworld_shape_presets="
         << GetRelativePath(GetAbsolutePath(overworld_shape_presets)) << "\n";
  }
  if (!overworld_scratch.empty()) {
    file << "overworld_scratch="
         << GetRelativePath(GetAbsolutePath(overworld_scratch)) << "\n";
  }
  if (!overworld_reference_books.empty()) {
    std::vector<std::string> paths;
    for (const auto& book : overworld_reference_books) {
      const auto path = GetRelativePath(GetAbsolutePath(book));
      if (path.empty() || path.find_first_of(",\r\n") != std::string::npos)
        return absl::InvalidArgumentError("Invalid reference book path");
      paths.push_back(path);
    }
    file << "overworld_reference_books=" << absl::StrJoin(paths, ",") << "\n";
  }
  if (!overworld_flight_paths.empty()) {
    file << "overworld_flight_paths="
         << GetRelativePath(GetAbsolutePath(overworld_flight_paths)) << "\n";
  }
  if (!sprite_requirements_file.empty()) {
    file << "sprite_requirements_file="
         << GetRelativePath(GetAbsolutePath(sprite_requirements_file)) << "\n";
  }
  if (!dungeon_tile_patterns.empty()) {
    file << "dungeon_tile_patterns="
         << GetRelativePath(GetAbsolutePath(dungeon_tile_patterns)) << "\n";
  }
  if (!cutscene_shots.empty()) {
    file << "cutscene_shots="
         << GetRelativePath(GetAbsolutePath(cutscene_shots)) << "\n";
  }
  if (!custom_collision_json.empty()) {
    file << "custom_collision_json="
         << GetRelativePath(GetAbsolutePath(custom_collision_json)) << "\n";
  }
  file << "output_folder=" << GetRelativePath(output_folder) << "\n";
  file << "custom_objects_folder=" << GetRelativePath(custom_objects_folder)
       << "\n";
  file << "palette_catalog_file="
       << GetRelativePath(GetAbsolutePath(palette_catalog_file)) << "\n";
  if (!art_catalog_file.empty()) {
    file << "art_catalog_file="
         << GetRelativePath(GetAbsolutePath(art_catalog_file)) << "\n";
  }
  file << "terrain_catalog_file="
       << GetRelativePath(GetAbsolutePath(terrain_catalog_file)) << "\n";
  if (!lyra_terrain_file.empty()) {
    file << "lyra_terrain_file="
         << GetRelativePath(GetAbsolutePath(lyra_terrain_file)) << "\n";
  }
  if (!lyra_build_request_file.empty()) {
    file << "lyra_build_request_file="
         << GetRelativePath(GetAbsolutePath(lyra_build_request_file)) << "\n";
  }
  if (!native_save_producer_file.empty()) {
    file << "native_save_producer_file="
         << GetRelativePath(GetAbsolutePath(native_save_producer_file)) << "\n";
  }
  if (!native_save_transfer_proof_file.empty()) {
    file << "native_save_transfer_proof_file="
         << GetRelativePath(GetAbsolutePath(native_save_transfer_proof_file))
         << "\n";
  }
  if (!native_save_receipt_file.empty()) {
    file << "native_save_receipt_file="
         << GetRelativePath(GetAbsolutePath(native_save_receipt_file)) << "\n";
  }
  file << "hack_manifest_file=" << GetRelativePath(hack_manifest_file) << "\n";
  file << "sprite_catalog_file="
       << GetRelativePath(GetAbsolutePath(sprite_catalog_file)) << "\n";
  file << "sprite_source_root="
       << GetRelativePath(GetAbsolutePath(sprite_source_root)) << "\n";
  file << "additional_roms=" << absl::StrJoin(additional_roms, ",") << "\n\n";

  file << "[sprite_assets]\n";
  for (size_t i = 0; i < sprite_assets.size(); ++i) {
    auto asset = sprite_assets[i];
    asset.zsm_path = GetRelativePath(GetAbsolutePath(asset.zsm_path));
    for (auto& source : asset.graphics_sources) {
      if (source.kind == "bin") {
        source.path = GetRelativePath(GetAbsolutePath(source.path));
      }
    }
    file << "asset_" << i << "=" << SpriteAssetToJson(asset).dump() << "\n";
  }
  file << "\n";

  // ROM metadata section
  file << "[rom]\n";
  file << "role=" << RomRoleToString(rom_metadata.role) << "\n";
  file << "expected_hash=" << rom_metadata.expected_hash << "\n";
  file << "write_policy=" << RomWritePolicyToString(rom_metadata.write_policy)
       << "\n";
  if (rom_metadata.adopt_hash_on_open) {
    file << "adopt_hash_on_open=true\n";
  }
  if (!rom_metadata.editor_lock_file.empty()) {
    file << "editor_lock_file=" << rom_metadata.editor_lock_file << "\n";
  }
  if (rom_metadata.editor_control) {
    file << "editor_control=true\n";
  }
  file << "\n";

  // Feature flags section
  file << "[feature_flags]\n";
  file << "load_custom_overworld="
       << (feature_flags.overworld.kLoadCustomOverworld ? "true" : "false")
       << "\n";
  file << "apply_zs_custom_overworld_asm="
       << (feature_flags.overworld.kApplyZSCustomOverworldASM ? "true"
                                                              : "false")
       << "\n";
  file << "enable_special_world_expansion="
       << (feature_flags.overworld.kEnableSpecialWorldExpansion ? "true"
                                                                : "false")
       << "\n";
  if (experimental_page_tile16)
    file << "experimental_page_tile16=true\n";
  file << "save_with_change_queue="
       << (feature_flags.kSaveWithChangeQueue ? "true" : "false") << "\n";
  file << "save_dungeon_maps="
       << (feature_flags.kSaveDungeonMaps ? "true" : "false") << "\n";
  file << "save_overworld_maps="
       << (feature_flags.overworld.kSaveOverworldMaps ? "true" : "false")
       << "\n";
  file << "save_overworld_entrances="
       << (feature_flags.overworld.kSaveOverworldEntrances ? "true" : "false")
       << "\n";
  file << "save_overworld_exits="
       << (feature_flags.overworld.kSaveOverworldExits ? "true" : "false")
       << "\n";
  file << "save_overworld_items="
       << (feature_flags.overworld.kSaveOverworldItems ? "true" : "false")
       << "\n";
  file << "save_overworld_sprites="
       << (feature_flags.overworld.kSaveOverworldSprites ? "true" : "false")
       << "\n";
  file << "save_overworld_properties="
       << (feature_flags.overworld.kSaveOverworldProperties ? "true" : "false")
       << "\n";
  file << "save_dungeon_objects="
       << (feature_flags.dungeon.kSaveObjects ? "true" : "false") << "\n";
  file << "save_dungeon_sprites="
       << (feature_flags.dungeon.kSaveSprites ? "true" : "false") << "\n";
  file << "save_dungeon_room_headers="
       << (feature_flags.dungeon.kSaveRoomHeaders ? "true" : "false") << "\n";
  file << "save_dungeon_torches="
       << (feature_flags.dungeon.kSaveTorches ? "true" : "false") << "\n";
  file << "save_dungeon_pits="
       << (feature_flags.dungeon.kSavePits ? "true" : "false") << "\n";
  file << "save_dungeon_blocks="
       << (feature_flags.dungeon.kSaveBlocks ? "true" : "false") << "\n";
  file << "save_dungeon_collision="
       << (feature_flags.dungeon.kSaveCollision ? "true" : "false") << "\n";
  file << "save_dungeon_water_fill_zones="
       << (feature_flags.dungeon.kSaveWaterFillZones ? "true" : "false")
       << "\n";
  file << "save_dungeon_chests="
       << (feature_flags.dungeon.kSaveChests ? "true" : "false") << "\n";
  file << "save_dungeon_pot_items="
       << (feature_flags.dungeon.kSavePotItems ? "true" : "false") << "\n";
  file << "save_dungeon_entrances="
       << (feature_flags.dungeon.kSaveEntrances ? "true" : "false") << "\n";
  file << "save_dungeon_palettes="
       << (feature_flags.dungeon.kSavePalettes ? "true" : "false") << "\n";
  file << "save_graphics_sheet="
       << (feature_flags.kSaveGraphicsSheet ? "true" : "false") << "\n";
  file << "save_all_palettes="
       << (feature_flags.kSaveAllPalettes ? "true" : "false") << "\n";
  file << "save_gfx_groups="
       << (feature_flags.kSaveGfxGroups ? "true" : "false") << "\n";
  file << "save_messages=" << (feature_flags.kSaveMessages ? "true" : "false")
       << "\n";
  file << "enable_custom_objects="
       << (feature_flags.kEnableCustomObjects ? "true" : "false") << "\n";
  file << "enable_object32_prison_slots="
       << (feature_flags.kEnableObject32PrisonSlots ? "true" : "false") << "\n";
  file << "enable_expanded_graphics_sheets="
       << (feature_flags.kEnableExpandedGraphicsSheets ? "true" : "false")
       << "\n";
  file << "enable_expanded_entrances="
       << (feature_flags.kEnableExpandedEntrances ? "true" : "false") << "\n";
  file << "enable_expanded_transports="
       << (feature_flags.kEnableExpandedTransports ? "true" : "false") << "\n";
  file << "enable_compiled_wall_kits="
       << (feature_flags.kEnableCompiledWallKits ? "true" : "false") << "\n\n";

  // Workspace settings section
  file << "[workspace]\n";
  if (!workspace_folders.app_data_folder.empty()) {
    file << "app_data_folder=" << workspace_folders.app_data_folder << "\n";
  }
  if (!workspace_folders.proposal_folder.empty()) {
    file << "proposal_folder=" << workspace_folders.proposal_folder << "\n";
  }
  if (!workspace_folders.sandbox_folder.empty()) {
    file << "sandbox_folder=" << workspace_folders.sandbox_folder << "\n";
  }
  file << "font_global_scale=" << workspace_settings.font_global_scale << "\n";
  file << "dark_mode=" << (workspace_settings.dark_mode ? "true" : "false")
       << "\n";
  file << "ui_theme=" << workspace_settings.ui_theme << "\n";
  file << "autosave_enabled="
       << (workspace_settings.autosave_enabled ? "true" : "false") << "\n";
  file << "autosave_interval_secs=" << workspace_settings.autosave_interval_secs
       << "\n";
  file << "backup_on_save="
       << (workspace_settings.backup_on_save ? "true" : "false") << "\n";
  file << "backup_retention_count=" << workspace_settings.backup_retention_count
       << "\n";
  file << "backup_keep_daily="
       << (workspace_settings.backup_keep_daily ? "true" : "false") << "\n";
  file << "backup_keep_daily_days=" << workspace_settings.backup_keep_daily_days
       << "\n";
  file << "show_grid=" << (workspace_settings.show_grid ? "true" : "false")
       << "\n";
  file << "show_collision="
       << (workspace_settings.show_collision ? "true" : "false") << "\n";
  file << "prefer_hmagic_names="
       << (workspace_settings.prefer_hmagic_names ? "true" : "false") << "\n";
  file << "last_layout_preset=" << workspace_settings.last_layout_preset
       << "\n";
  file << "saved_layouts="
       << absl::StrJoin(workspace_settings.saved_layouts, ",") << "\n";
  file << "recent_files=" << absl::StrJoin(workspace_settings.recent_files, ",")
       << "\n\n";

  // Dungeon overlay settings section
  auto track_tiles = dungeon_overlay.track_tiles;
  if (track_tiles.empty()) {
    for (uint16_t tile = 0xB0; tile <= 0xBE; ++tile) {
      track_tiles.push_back(tile);
    }
  }
  auto track_stop_tiles = dungeon_overlay.track_stop_tiles;
  if (track_stop_tiles.empty()) {
    track_stop_tiles = {0xB7, 0xB8, 0xB9, 0xBA};
  }
  auto track_switch_tiles = dungeon_overlay.track_switch_tiles;
  if (track_switch_tiles.empty()) {
    track_switch_tiles = {0xD0, 0xD1, 0xD2, 0xD3};
  }
  auto track_object_ids = dungeon_overlay.track_object_ids;
  if (track_object_ids.empty()) {
    track_object_ids = {0x31};
  }
  auto minecart_sprite_ids = dungeon_overlay.minecart_sprite_ids;
  if (minecart_sprite_ids.empty()) {
    minecart_sprite_ids = {0xA3};
  }
  file << "[dungeon_overlay]\n";
  file << "track_tiles=" << FormatHexUintList(track_tiles) << "\n";
  file << "track_stop_tiles=" << FormatHexUintList(track_stop_tiles) << "\n";
  file << "track_switch_tiles=" << FormatHexUintList(track_switch_tiles)
       << "\n";
  file << "track_object_ids=" << FormatHexUintList(track_object_ids) << "\n";
  file << "minecart_sprite_ids=" << FormatHexUintList(minecart_sprite_ids)
       << "\n\n";

  if (!graphics_sheets.empty()) {
    file << "[graphics_sheets]\n";
    if (!graphics_sheets.source_spec.empty())
      file << "source_spec=" << graphics_sheets.source_spec << "\n";
    if (!graphics_sheets.source_spec_sha1.empty())
      file << "source_spec_sha1=" << graphics_sheets.source_spec_sha1 << "\n";
    if (!graphics_sheets.custom_gfx_manifest.empty())
      file << "custom_gfx_manifest=" << graphics_sheets.custom_gfx_manifest
           << "\n";
    if (!graphics_sheets.sheet_associations_file.empty())
      file << "sheet_associations_file="
           << graphics_sheets.sheet_associations_file << "\n";
    file << "reserved_sheets="
         << FormatHexUintList(graphics_sheets.reserved_sheets) << "\n";
    file << "flagged_sheets="
         << FormatHexUintList(graphics_sheets.flagged_sheets) << "\n";
    file << "reserved_blocks="
         << FormatHexUintListMap(graphics_sheets.reserved_blocks) << "\n\n";
  }

  if (atlas.section_present || !atlas.IsDefault()) {
    file << "[atlas]\n";
    file << "annotations=" << absl::StrJoin(atlas.annotations, ",") << "\n";
    file << "defaults=" << atlas.defaults << "\n";
    file << "symbols=" << atlas.symbols << "\n";
    file << "export_folder=" << atlas.export_folder << "\n\n";
  }

  if (planning.section_present || !planning.IsDefault()) {
    file << "[planning]\n";
    file << "file=" << planning.file << "\n";
    if (!planning.queue_file.empty()) {
      file << "queue_file=" << planning.queue_file << "\n";
    }
    if (!planning.locks_file.empty()) {
      file << "locks_file=" << planning.locks_file << "\n";
    }
    if (!planning.review_boards_dir.empty()) {
      file << "review_boards_dir=" << planning.review_boards_dir << "\n";
    }
    if (!planning.proposals_dir.empty()) {
      file << "proposals_dir=" << planning.proposals_dir << "\n";
    }
    if (!planning.checkpoints_file.empty()) {
      file << "checkpoints_file=" << planning.checkpoints_file << "\n";
    }
    if (!planning.expectations_file.empty()) {
      file << "expectations_file=" << planning.expectations_file << "\n";
    }
    file << "\n";
  }

  if (!rom_address_overrides.addresses.empty()) {
    file << "[rom_addresses]\n";
    for (const auto* address : EntriesByKey(rom_address_overrides.addresses)) {
      const auto& [key, value] = *address;
      file << key << "=" << FormatHexUint32(value) << "\n";
    }
    file << "\n";
  }

  if (!custom_object_files.empty()) {
    file << "[custom_objects]\n";
    for (const auto* object : EntriesByKey(custom_object_files)) {
      const auto& [object_id, files] = *object;
      file << absl::StrFormat("object_0x%X", object_id) << "="
           << absl::StrJoin(files, ",") << "\n";
    }
    file << "\n";
  }

  if (!custom_object_asset_sha256.empty()) {
    file << "[custom_object_asset_sha256]\n";
    for (const auto* asset : EntriesByKey(custom_object_asset_sha256)) {
      const auto& [filename, digest] = *asset;
      file << filename << "=" << digest << "\n";
    }
    file << "\n";
  }

  // AI Agent settings section
  file << "[agent_settings]\n";
  file << "ai_provider=" << agent_settings.ai_provider << "\n";
  file << "ai_model=" << agent_settings.ai_model << "\n";
  file << "ollama_host=" << agent_settings.ollama_host << "\n";
  file << "gemini_api_key=" << agent_settings.gemini_api_key << "\n";
  file << "custom_system_prompt="
       << GetRelativePath(GetAbsolutePath(agent_settings.custom_system_prompt))
       << "\n";
  file << "use_custom_prompt="
       << (agent_settings.use_custom_prompt ? "true" : "false") << "\n";
  file << "show_reasoning="
       << (agent_settings.show_reasoning ? "true" : "false") << "\n";
  file << "verbose=" << (agent_settings.verbose ? "true" : "false") << "\n";
  file << "max_tool_iterations=" << agent_settings.max_tool_iterations << "\n";
  file << "max_retry_attempts=" << agent_settings.max_retry_attempts << "\n";
  file << "temperature=" << agent_settings.temperature << "\n";
  file << "top_p=" << agent_settings.top_p << "\n";
  file << "max_output_tokens=" << agent_settings.max_output_tokens << "\n";
  file << "stream_responses="
       << (agent_settings.stream_responses ? "true" : "false") << "\n";
  file << "favorite_models="
       << absl::StrJoin(agent_settings.favorite_models, ",") << "\n";
  file << "model_chain=" << absl::StrJoin(agent_settings.model_chain, ",")
       << "\n";
  file << "chain_mode=" << agent_settings.chain_mode << "\n";
  file << "enable_tool_resources="
       << (agent_settings.enable_tool_resources ? "true" : "false") << "\n";
  file << "enable_tool_dungeon="
       << (agent_settings.enable_tool_dungeon ? "true" : "false") << "\n";
  file << "enable_tool_overworld="
       << (agent_settings.enable_tool_overworld ? "true" : "false") << "\n";
  file << "enable_tool_messages="
       << (agent_settings.enable_tool_messages ? "true" : "false") << "\n";
  file << "enable_tool_dialogue="
       << (agent_settings.enable_tool_dialogue ? "true" : "false") << "\n";
  file << "enable_tool_gui="
       << (agent_settings.enable_tool_gui ? "true" : "false") << "\n";
  file << "enable_tool_music="
       << (agent_settings.enable_tool_music ? "true" : "false") << "\n";
  file << "enable_tool_sprite="
       << (agent_settings.enable_tool_sprite ? "true" : "false") << "\n";
  file << "enable_tool_emulator="
       << (agent_settings.enable_tool_emulator ? "true" : "false") << "\n";
  file << "enable_tool_memory_inspector="
       << (agent_settings.enable_tool_memory_inspector ? "true" : "false")
       << "\n";
  file << "builder_blueprint_path=" << agent_settings.builder_blueprint_path
       << "\n\n";

  // Custom keybindings section
  if (!workspace_settings.custom_keybindings.empty()) {
    file << "[keybindings]\n";
    for (const auto& [key, value] : workspace_settings.custom_keybindings) {
      file << key << "=" << value << "\n";
    }
    file << "\n";
  }

  // Editor visibility section
  if (!workspace_settings.editor_visibility.empty()) {
    file << "[editor_visibility]\n";
    for (const auto& [key, value] : workspace_settings.editor_visibility) {
      file << key << "=" << (value ? "true" : "false") << "\n";
    }
    file << "\n";
  }

  // Resource labels sections
  for (const auto* group : EntriesByKey(resource_labels)) {
    const auto& [type, labels] = *group;
    if (!labels.empty()) {
      file << "[labels_" << type << "]\n";
      for (const auto* label : EntriesByKey(labels)) {
        const auto& [key, value] = *label;
        file << key << "=" << value << "\n";
      }
      file << "\n";
    }
  }

  // Build settings section
  file << "[build]\n";
  file << "build_script=" << build_script << "\n";
  file << "run_script=" << run_script << "\n";
  file << "output_folder=" << GetRelativePath(output_folder) << "\n";
  file << "git_repository=" << git_repository << "\n";
  file << "track_changes=" << (track_changes ? "true" : "false") << "\n";
  file << "build_configurations=" << absl::StrJoin(build_configurations, ",")
       << "\n";
  file << "build_target=" << build_target << "\n";
  file << "asm_entry_point=" << asm_entry_point << "\n";
  file << "asm_sources=" << absl::StrJoin(asm_sources, ",") << "\n";
  file << "last_build_hash=" << last_build_hash << "\n";
  file << "build_number=" << build_number << "\n\n";

  // Music persistence section (for WASM/offline state)
  file << "[music]\n";
  file << "persist_custom_music="
       << (music_persistence.persist_custom_music ? "true" : "false") << "\n";
  file << "storage_key=" << music_persistence.storage_key << "\n";
  file << "last_saved_at=" << music_persistence.last_saved_at << "\n\n";

  // ZScream compatibility section
  if (!zscream_project_file.empty()) {
    file << "[zscream_compatibility]\n";
    file << "original_project_file=" << zscream_project_file << "\n";
    for (const auto& [key, value] : zscream_mappings) {
      file << key << "=" << value << "\n";
    }
    file << "\n";
  }

  file << "# End of YAZE Project File\n";

  // Refuse to WRITE what ParseFromString refuses to READ. Values are streamed
  // verbatim — metadata.description and resource labels injected from
  // hack_manifest.json among them — so a lone CR pasted from an old-Mac
  // source would round-trip through Save() and leave the project permanently
  // unopenable, with the previous good file already overwritten. Failing here
  // keeps that file intact.
  std::string serialized =
      MergeProjectFilePassthrough(file.str(), file_passthrough);
  if (ContainsLoneCarriageReturn(serialized)) {
    return absl::InvalidArgumentError(
        "Project contains a lone carriage return in a value; refusing to "
        "write a descriptor that could not be read back");
  }
  return serialized;
}

absl::Status YazeProject::ParseFromString(const std::string& content) {
  if (ContainsLoneCarriageReturn(content)) {
    return absl::InvalidArgumentError(
        "Project file contains unsupported lone carriage returns");
  }

  // A reused project must not import labels from the previous descriptor.
  // Publish only after parsing succeeds, keeping the bound map object stable.
  decltype(resource_labels) parsed_labels;
  run_script.clear();
  rom_metadata.write_policy = RomWritePolicy::kWarn;
  feature_flags.overworld.kSaveOverworldSprites = true;
  feature_flags.overworld.kEnableSpecialWorldExpansion = false;
  experimental_page_tile16 = false;
  feature_flags.kSaveWithChangeQueue = false;
  feature_flags.kEnableObject32PrisonSlots = false;
  feature_flags.kEnableExpandedGraphicsSheets = false;
  feature_flags.kEnableExpandedEntrances = false;
  feature_flags.kEnableExpandedTransports = false;
  feature_flags.kEnableCompiledWallKits = false;
  custom_object_asset_sha256.clear();
  sprite_catalog_file.clear();
  sprite_source_root.clear();
  sprite_assets.clear();
  terrain_catalog_file.clear();
  lyra_terrain_file.clear();
  overlay_terrain.clear();
  minish_terrain.clear();
  lyra_build_request_file.clear();
  native_save_producer_file.clear();
  native_save_transfer_proof_file.clear();
  native_save_receipt_file.clear();
  palette_catalog_file.clear();
  art_catalog_file.clear();
  graphics_sheets = GraphicsSheetSettings{};
  overworld_shape_presets.clear();
  overworld_scratch.clear();
  overworld_reference_books.clear();
  overworld_flight_paths.clear();
  sprite_requirements_file.clear();
  dungeon_tile_patterns.clear();
  file_passthrough = ProjectFilePassthrough{};
  atlas = AtlasSettings{};
  planning = PlanningSettings{};
  std::istringstream stream(content);
  std::string line;
  std::string current_section;
  ProjectFilePassthrough::Section* passthrough_section =
      &PassthroughSection(file_passthrough, "");

  while (std::getline(stream, line)) {
    // std::getline() consumes '\n' but preserves the '\r' in CRLF input.
    // Normalize that line ending before comment, section, or value parsing so
    // project safety flags have identical behavior across platforms.
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }

    if (line.find_first_not_of(" \t") == std::string::npos)
      continue;

    if (line[0] == '#') {
      if (!IsGeneratedProjectComment(line, current_section.empty())) {
        passthrough_section->lines.push_back(
            {ProjectFilePassthrough::Line::Kind::kComment, "", line});
      }
      continue;
    }

    if (line.front() == '[' && line.back() == ']') {
      current_section = line.substr(1, line.length() - 2);
      passthrough_section =
          &PassthroughSection(file_passthrough, current_section);
      passthrough_section->known = IsKnownProjectSection(current_section);
      if (current_section == "atlas") {
        atlas.section_present = true;
      } else if (current_section == "planning") {
        planning.section_present = true;
      }
      continue;
    }

    auto [key, value] = ParseKeyValue(line);
    // False when this build does not model the line; it is then kept verbatim
    // and written back on save.
    bool understood = !key.empty();
    if (key.empty()) {
      // No "key=value": nothing to parse.
    } else if (current_section == "project") {
      if (key == "overlay_terrain")
        overlay_terrain = value;
      else if (key == "minish_terrain")
        minish_terrain = value;
      else if (key == "name")
        name = value;
      else if (key == "description")
        metadata.description = value;
      else if (key == "author")
        metadata.author = value;
      else if (key == "license")
        metadata.license = value;
      else if (key == "version")
        metadata.version = value;
      else if (key == "created_date")
        metadata.created_date = value;
      else if (key == "last_modified")
        metadata.last_modified = value;
      else if (key == "yaze_version")
        metadata.yaze_version = value;
      else if (key == "created_by")
        metadata.created_by = value;
      else if (key == "tags")
        metadata.tags = ParseStringList(value);
      else if (key == "project_id")
        metadata.project_id = value;
      else
        understood = false;
    } else if (current_section == "files") {
      if (key == "rom_filename")
        rom_filename = value;
      else if (key == "rom_backup_folder")
        rom_backup_folder = value;
      else if (key == "code_folder")
        code_folder = value;
      else if (key == "assets_folder")
        assets_folder = value;
      else if (key == "patches_folder")
        patches_folder = value;
      else if (key == "labels_filename")
        labels_filename = value;
      else if (key == "symbols_filename")
        symbols_filename = value;
      else if (key == "overworld_graphics_preview")
        overworld_graphics_preview = value;
      else if (key == "overworld_shape_presets")
        overworld_shape_presets = value;
      else if (key == "overworld_scratch")
        overworld_scratch = value;
      else if (key == "overworld_reference_books")
        overworld_reference_books = ParsePositionalStringList(value);
      else if (key == "overworld_flight_paths")
        overworld_flight_paths = value;
      else if (key == "sprite_requirements_file")
        sprite_requirements_file = value;
      else if (key == "dungeon_tile_patterns")
        dungeon_tile_patterns = value;
      else if (key == "cutscene_shots")
        cutscene_shots = value;
      else if (key == "custom_collision_json")
        custom_collision_json = value;
      else if (key == "output_folder")
        output_folder = value;
      else if (key == "custom_objects_folder")
        custom_objects_folder = value;
      else if (key == "palette_catalog_file")
        palette_catalog_file = value;
      else if (key == "art_catalog_file")
        art_catalog_file = value;
      else if (key == "terrain_catalog_file")
        terrain_catalog_file = value;
      else if (key == "lyra_terrain_file")
        lyra_terrain_file = value;
      else if (key == "lyra_build_request_file")
        lyra_build_request_file = value;
      else if (key == "native_save_producer_file")
        native_save_producer_file = value;
      else if (key == "native_save_transfer_proof_file")
        native_save_transfer_proof_file = value;
      else if (key == "native_save_receipt_file")
        native_save_receipt_file = value;
      else if (key == "hack_manifest_file")
        hack_manifest_file = value;
      else if (key == "sprite_catalog_file")
        sprite_catalog_file = value;
      else if (key == "sprite_source_root")
        sprite_source_root = value;
      else if (key == "additional_roms")
        additional_roms = ParseStringList(value);
      else
        understood = false;
    } else if (current_section == "sprite_assets") {
      if (key.rfind("asset_", 0) != 0 || value.size() > 65536 ||
          sprite_assets.size() >= 4096)
        return absl::InvalidArgumentError("Invalid sprite_assets section");
      auto asset = ParseSpriteAssetBinding(value);
      if (!asset.ok())
        return asset.status();
      for (const auto& prior : sprite_assets)
        if (prior.zsm_path == asset->zsm_path)
          return absl::InvalidArgumentError("Duplicate sprite asset path");
      sprite_assets.push_back(std::move(*asset));
    } else if (current_section == "rom") {
      if (key == "role")
        rom_metadata.role = ParseRomRole(value);
      else if (key == "expected_hash")
        rom_metadata.expected_hash = value;
      else if (key == "write_policy")
        rom_metadata.write_policy = ParseRomWritePolicy(value);
      else if (key == "adopt_hash_on_open")
        rom_metadata.adopt_hash_on_open = ParseBool(value);
      else if (key == "editor_lock_file")
        rom_metadata.editor_lock_file = value;
      else if (key == "editor_control")
        rom_metadata.editor_control = ParseBool(value);
      else
        understood = false;
    } else if (current_section == "feature_flags") {
      if (key == "load_custom_overworld")
        feature_flags.overworld.kLoadCustomOverworld = ParseBool(value);
      else if (key == "apply_zs_custom_overworld_asm")
        feature_flags.overworld.kApplyZSCustomOverworldASM = ParseBool(value);
      else if (key == "enable_special_world_expansion")
        feature_flags.overworld.kEnableSpecialWorldExpansion = ParseBool(value);
      else if (key == "experimental_page_tile16")
        experimental_page_tile16 = ParseBool(value);
      else if (key == "save_with_change_queue")
        feature_flags.kSaveWithChangeQueue = ParseBool(value);
      else if (key == "save_dungeon_maps")
        feature_flags.kSaveDungeonMaps = ParseBool(value);
      else if (key == "save_overworld_maps")
        feature_flags.overworld.kSaveOverworldMaps = ParseBool(value);
      else if (key == "save_overworld_entrances")
        feature_flags.overworld.kSaveOverworldEntrances = ParseBool(value);
      else if (key == "save_overworld_exits")
        feature_flags.overworld.kSaveOverworldExits = ParseBool(value);
      else if (key == "save_overworld_items")
        feature_flags.overworld.kSaveOverworldItems = ParseBool(value);
      else if (key == "save_overworld_sprites")
        feature_flags.overworld.kSaveOverworldSprites = ParseBool(value);
      else if (key == "save_overworld_properties")
        feature_flags.overworld.kSaveOverworldProperties = ParseBool(value);
      else if (key == "save_dungeon_objects")
        feature_flags.dungeon.kSaveObjects = ParseBool(value);
      else if (key == "save_dungeon_sprites")
        feature_flags.dungeon.kSaveSprites = ParseBool(value);
      else if (key == "save_dungeon_room_headers")
        feature_flags.dungeon.kSaveRoomHeaders = ParseBool(value);
      else if (key == "save_dungeon_torches")
        feature_flags.dungeon.kSaveTorches = ParseBool(value);
      else if (key == "save_dungeon_pits")
        feature_flags.dungeon.kSavePits = ParseBool(value);
      else if (key == "save_dungeon_blocks")
        feature_flags.dungeon.kSaveBlocks = ParseBool(value);
      else if (key == "save_dungeon_collision")
        feature_flags.dungeon.kSaveCollision = ParseBool(value);
      else if (key == "save_dungeon_water_fill_zones")
        feature_flags.dungeon.kSaveWaterFillZones = ParseBool(value);
      else if (key == "save_dungeon_chests")
        feature_flags.dungeon.kSaveChests = ParseBool(value);
      else if (key == "save_dungeon_pot_items")
        feature_flags.dungeon.kSavePotItems = ParseBool(value);
      else if (key == "save_dungeon_entrances")
        feature_flags.dungeon.kSaveEntrances = ParseBool(value);
      else if (key == "save_dungeon_palettes")
        feature_flags.dungeon.kSavePalettes = ParseBool(value);
      else if (key == "save_graphics_sheet")
        feature_flags.kSaveGraphicsSheet = ParseBool(value);
      else if (key == "save_all_palettes")
        feature_flags.kSaveAllPalettes = ParseBool(value);
      else if (key == "save_gfx_groups")
        feature_flags.kSaveGfxGroups = ParseBool(value);
      else if (key == "save_messages")
        feature_flags.kSaveMessages = ParseBool(value);
      else if (key == "enable_custom_objects")
        feature_flags.kEnableCustomObjects = ParseBool(value);
      else if (key == "enable_object32_prison_slots")
        feature_flags.kEnableObject32PrisonSlots = ParseBool(value);
      else if (key == "enable_expanded_graphics_sheets")
        feature_flags.kEnableExpandedGraphicsSheets = ParseBool(value);
      else if (key == "enable_expanded_entrances")
        feature_flags.kEnableExpandedEntrances = ParseBool(value);
      else if (key == "enable_expanded_transports")
        feature_flags.kEnableExpandedTransports = ParseBool(value);
      else if (key == "enable_compiled_wall_kits")
        feature_flags.kEnableCompiledWallKits = ParseBool(value);
      else
        understood = false;
    } else if (current_section == "workspace") {
      if (key == "app_data_folder")
        workspace_folders.app_data_folder = value;
      else if (key == "proposal_folder")
        workspace_folders.proposal_folder = value;
      else if (key == "sandbox_folder")
        workspace_folders.sandbox_folder = value;
      else if (key == "font_global_scale")
        workspace_settings.font_global_scale = ParseFloat(value);
      else if (key == "dark_mode")
        workspace_settings.dark_mode = ParseBool(value);
      else if (key == "ui_theme")
        workspace_settings.ui_theme = value;
      else if (key == "autosave_enabled")
        workspace_settings.autosave_enabled = ParseBool(value);
      else if (key == "autosave_interval_secs")
        workspace_settings.autosave_interval_secs = ParseFloat(value);
      else if (key == "backup_on_save")
        workspace_settings.backup_on_save = ParseBool(value);
      else if (key == "backup_retention_count") {
        RETURN_IF_ERROR(
            ParseProjectInteger(value, current_section, key,
                                &workspace_settings.backup_retention_count));
      } else if (key == "backup_keep_daily")
        workspace_settings.backup_keep_daily = ParseBool(value);
      else if (key == "backup_keep_daily_days") {
        RETURN_IF_ERROR(
            ParseProjectInteger(value, current_section, key,
                                &workspace_settings.backup_keep_daily_days));
      } else if (key == "show_grid")
        workspace_settings.show_grid = ParseBool(value);
      else if (key == "show_collision")
        workspace_settings.show_collision = ParseBool(value);
      else if (key == "prefer_hmagic_names")
        workspace_settings.prefer_hmagic_names = ParseBool(value);
      else if (key == "last_layout_preset")
        workspace_settings.last_layout_preset = value;
      else if (key == "saved_layouts")
        workspace_settings.saved_layouts = ParseStringList(value);
      else if (key == "recent_files")
        workspace_settings.recent_files = ParseStringList(value);
      else
        understood = false;
    } else if (current_section == "dungeon_overlay") {
      if (key == "track_tiles")
        dungeon_overlay.track_tiles = ParseHexUintList(value);
      else if (key == "track_stop_tiles")
        dungeon_overlay.track_stop_tiles = ParseHexUintList(value);
      else if (key == "track_switch_tiles")
        dungeon_overlay.track_switch_tiles = ParseHexUintList(value);
      else if (key == "track_object_ids")
        dungeon_overlay.track_object_ids = ParseHexUintList(value);
      else if (key == "minecart_sprite_ids")
        dungeon_overlay.minecart_sprite_ids = ParseHexUintList(value);
      else
        understood = false;
    } else if (current_section == "graphics_sheets") {
      if (key == "source_spec")
        graphics_sheets.source_spec = value;
      else if (key == "source_spec_sha1")
        graphics_sheets.source_spec_sha1 = value;
      else if (key == "custom_gfx_manifest")
        graphics_sheets.custom_gfx_manifest = value;
      else if (key == "sheet_associations_file")
        graphics_sheets.sheet_associations_file = value;
      else if (key == "reserved_sheets")
        graphics_sheets.reserved_sheets = ParseHexUintList(value);
      else if (key == "flagged_sheets")
        graphics_sheets.flagged_sheets = ParseHexUintList(value);
      else if (key == "reserved_blocks")
        graphics_sheets.reserved_blocks = ParseHexUintListMap(value);
      else
        understood = false;
    } else if (current_section == "atlas") {
      if (key == "annotations")
        atlas.annotations = ParseStringList(value);
      else if (key == "defaults")
        atlas.defaults = value.empty() ? "vanilla" : value;
      else if (key == "symbols")
        atlas.symbols = value;
      else if (key == "export_folder")
        atlas.export_folder = value;
      else
        understood = false;
    } else if (current_section == "planning") {
      if (key == "file")
        planning.file = value;
      else if (key == "queue_file")
        planning.queue_file = value;
      else if (key == "locks_file")
        planning.locks_file = value;
      else if (key == "review_boards_dir")
        planning.review_boards_dir = value;
      else if (key == "proposals_dir")
        planning.proposals_dir = value;
      else if (key == "checkpoints_file")
        planning.checkpoints_file = value;
      else if (key == "expectations_file")
        planning.expectations_file = value;
      else
        understood = false;
    } else if (current_section == "rom_addresses") {
      auto parsed = ParseHexUint32(value);
      if (parsed.has_value()) {
        rom_address_overrides.addresses[key] = *parsed;
      } else {
        understood = false;
      }
    } else if (current_section == "custom_objects") {
      std::string id_token = key;
      if (absl::StartsWith(id_token, "object_")) {
        id_token = id_token.substr(7);
      }
      auto parsed = ParseHexUint32(id_token);
      if (parsed.has_value()) {
        custom_object_files[static_cast<int>(*parsed)] =
            ParsePositionalStringList(value);
      } else {
        understood = false;
      }
    } else if (current_section == "custom_object_asset_sha256") {
      if (!key.empty() && !value.empty()) {
        custom_object_asset_sha256[key] = value;
      } else {
        understood = false;
      }
    } else if (current_section == "agent_settings") {
      if (key == "ai_provider")
        agent_settings.ai_provider = value;
      else if (key == "ai_model")
        agent_settings.ai_model = value;
      else if (key == "ollama_host")
        agent_settings.ollama_host = value;
      else if (key == "gemini_api_key")
        agent_settings.gemini_api_key = value;
      else if (key == "custom_system_prompt")
        agent_settings.custom_system_prompt = value;
      else if (key == "use_custom_prompt")
        agent_settings.use_custom_prompt = ParseBool(value);
      else if (key == "show_reasoning")
        agent_settings.show_reasoning = ParseBool(value);
      else if (key == "verbose")
        agent_settings.verbose = ParseBool(value);
      else if (key == "max_tool_iterations") {
        RETURN_IF_ERROR(ParseProjectInteger(
            value, current_section, key, &agent_settings.max_tool_iterations));
      } else if (key == "max_retry_attempts") {
        RETURN_IF_ERROR(ParseProjectInteger(
            value, current_section, key, &agent_settings.max_retry_attempts));
      } else if (key == "temperature")
        agent_settings.temperature = ParseFloat(value);
      else if (key == "top_p")
        agent_settings.top_p = ParseFloat(value);
      else if (key == "max_output_tokens") {
        RETURN_IF_ERROR(ParseProjectInteger(value, current_section, key,
                                            &agent_settings.max_output_tokens));
      } else if (key == "stream_responses")
        agent_settings.stream_responses = ParseBool(value);
      else if (key == "favorite_models")
        agent_settings.favorite_models = ParseStringList(value);
      else if (key == "model_chain")
        agent_settings.model_chain = ParseStringList(value);
      else if (key == "chain_mode") {
        RETURN_IF_ERROR(ParseProjectInteger(value, current_section, key,
                                            &agent_settings.chain_mode));
      } else if (key == "enable_tool_resources")
        agent_settings.enable_tool_resources = ParseBool(value);
      else if (key == "enable_tool_dungeon")
        agent_settings.enable_tool_dungeon = ParseBool(value);
      else if (key == "enable_tool_overworld")
        agent_settings.enable_tool_overworld = ParseBool(value);
      else if (key == "enable_tool_messages")
        agent_settings.enable_tool_messages = ParseBool(value);
      else if (key == "enable_tool_dialogue")
        agent_settings.enable_tool_dialogue = ParseBool(value);
      else if (key == "enable_tool_gui")
        agent_settings.enable_tool_gui = ParseBool(value);
      else if (key == "enable_tool_music")
        agent_settings.enable_tool_music = ParseBool(value);
      else if (key == "enable_tool_sprite")
        agent_settings.enable_tool_sprite = ParseBool(value);
      else if (key == "enable_tool_emulator")
        agent_settings.enable_tool_emulator = ParseBool(value);
      else if (key == "enable_tool_memory_inspector")
        agent_settings.enable_tool_memory_inspector = ParseBool(value);
      else if (key == "builder_blueprint_path")
        agent_settings.builder_blueprint_path = value;
      else
        understood = false;
    } else if (current_section == "build") {
      if (key == "build_script")
        build_script = value;
      else if (key == "run_script")
        run_script = value;
      else if (key == "output_folder")
        output_folder = value;
      else if (key == "git_repository")
        git_repository = value;
      else if (key == "track_changes")
        track_changes = ParseBool(value);
      else if (key == "build_configurations")
        build_configurations = ParseStringList(value);
      else if (key == "build_target")
        build_target = value;
      else if (key == "asm_entry_point")
        asm_entry_point = value;
      else if (key == "asm_sources")
        asm_sources = ParseStringList(value);
      else if (key == "last_build_hash")
        last_build_hash = value;
      else if (key == "build_number") {
        RETURN_IF_ERROR(
            ParseProjectInteger(value, current_section, key, &build_number));
      } else
        understood = false;
    } else if (current_section.rfind("labels_", 0) == 0) {
      std::string label_type = current_section.substr(7);
      parsed_labels[label_type][key] = value;
    } else if (current_section == "keybindings") {
      workspace_settings.custom_keybindings[key] = value;
    } else if (current_section == "editor_visibility") {
      workspace_settings.editor_visibility[key] = ParseBool(value);
    } else if (current_section == "zscream_compatibility") {
      if (key == "original_project_file")
        zscream_project_file = value;
      else
        zscream_mappings[key] = value;
    } else if (current_section == "music") {
      if (key == "persist_custom_music")
        music_persistence.persist_custom_music = ParseBool(value);
      else if (key == "storage_key")
        music_persistence.storage_key = value;
      else if (key == "last_saved_at")
        music_persistence.last_saved_at = value;
      else
        understood = false;
    } else {
      understood = false;  // A section this build does not know.
    }
    passthrough_section->lines.push_back(
        understood
            ? ProjectFilePassthrough::
                  Line{ProjectFilePassthrough::Line::Kind::kKnownKey, key, ""}
            : ProjectFilePassthrough::Line{
                  ProjectFilePassthrough::Line::Kind::kUnknownLine, key, line});
  }

  MigrateGfxGroupLabelKeys(parsed_labels);
  resource_labels.swap(parsed_labels);

  if (metadata.project_id.empty()) {
    metadata.project_id = GenerateProjectId();
  }
  if (metadata.created_by.empty()) {
    metadata.created_by = "YAZE";
  }
  if (music_persistence.storage_key.empty()) {
    music_persistence.storage_key = MakeStorageKey("music");
  }

  return absl::OkStatus();
}

absl::Status YazeProject::LoadFromYazeFormat(const std::string& project_path) {
#ifdef __EMSCRIPTEN__
  auto storage_key = MakeStorageKey("project");
  auto storage_or = platform::WasmStorage::LoadProject(storage_key);
  if (storage_or.ok()) {
    return ParseFromString(storage_or.value());
  }
#endif  // __EMSCRIPTEN__

  std::ifstream file(project_path, std::ios::binary);
  if (!file.is_open()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Cannot open project file: %s", project_path));
  }

  std::string content{std::istreambuf_iterator<char>(file), {}};
  if (file.bad()) {
    return absl::DataLossError(
        absl::StrFormat("Cannot read project file: %s", project_path));
  }
  file.close();
  RETURN_IF_ERROR(ParseFromString(content));
  ResetDescriptorBaseline(std::move(content),
                          NormalizeDescriptorPath(project_path));
  return absl::OkStatus();
}

absl::Status YazeProject::SaveToYazeFormat(
    bool replace_existing, std::vector<core::SourceArtifactUpdate> updates,
    core::SourceArtifactReadbackValidator validator,
    std::optional<std::string> expected_descriptor,
    bool allow_external_descriptor_overwrite) {
  // Update last modified timestamp
  auto now = std::chrono::system_clock::now();
  auto time_t = std::chrono::system_clock::to_time_t(now);
  std::stringstream ss;
  ss << std::put_time(std::localtime(&time_t), "%Y-%m-%d %H:%M:%S");
  metadata.last_modified = ss.str();
  if (music_persistence.storage_key.empty()) {
    music_persistence.storage_key = MakeStorageKey("music");
  }

  // Ensure we serialize clean relative paths even if the user edited fields
  // into relative form (and avoid relying on cwd when opening later).
  NormalizePathsToAbsolute();

  ASSIGN_OR_RETURN(auto serialized, SerializeToString());

#ifdef __EMSCRIPTEN__
  if (!updates.empty())
    return absl::UnimplementedError(
        "Source publication requires filesystem storage");
  auto storage_status = platform::WasmStorage::SaveProject(
      MakeStorageKey("project"), serialized, replace_existing);
  if (!storage_status.ok()) {
    return storage_status;
  }
#else
  if (!updates.empty()) {
    if (filepath.empty())
      return absl::FailedPreconditionError(
          "Save the project before source publication");
    std::vector<std::filesystem::path> targets{filepath}, protected_inputs;
    for (const auto& update : updates) {
      if (update.before && *update.before == update.after)
        protected_inputs.push_back(update.target);
      else
        targets.push_back(update.target);
    }
    ASSIGN_OR_RETURN(
        auto lock, core::AcquireSourceArtifactPublicationLock(
                       targets, {"graphics source", "project graphics source"},
                       protected_inputs));
    std::error_code descriptor_error;
    if (!std::filesystem::is_regular_file(filepath, descriptor_error) ||
        descriptor_error ||
        std::filesystem::file_size(filepath, descriptor_error) >
            16 * 1024 * 1024 ||
        descriptor_error)
      return absl::FailedPreconditionError(
          "Project descriptor is missing, unreadable or oversized");
    std::string before;
    {
      std::ifstream input(filepath, std::ios::binary);
      if (!input)
        return absl::FailedPreconditionError(
            "Project descriptor is missing or unreadable");
      before.assign(std::istreambuf_iterator<char>(input),
                    std::istreambuf_iterator<char>());
      if (input.bad())
        return absl::DataLossError("Cannot read project descriptor");
    }
    if (expected_descriptor && before != *expected_descriptor)
      return absl::FailedPreconditionError(
          "Project descriptor changed on disk; source draft retained");
    updates.insert(updates.begin(),
                   {std::filesystem::absolute(filepath), before, serialized});
    RETURN_IF_ERROR(core::PublishSourceArtifacts(
        *lock, std::move(updates), core::ComputeSourceArtifactSha256(before),
        std::move(validator)));
    RecordSavedDescriptorBaseline(serialized, filepath);
  } else if (!filepath.empty()) {
    if (replace_existing && !allow_external_descriptor_overwrite) {
      RETURN_IF_ERROR(CheckDescriptorUnchangedOnDisk());
    }
    RETURN_IF_ERROR(
        WriteProjectFileAtomically(filepath, serialized, replace_existing));
    RecordSavedDescriptorBaseline(serialized, filepath);
  }
#endif

  return absl::OkStatus();
}

absl::Status YazeProject::ImportZScreamProject(
    const std::string& zscream_project_path) {
  // Basic ZScream project import (to be expanded based on ZScream format)
  zscream_project_file = zscream_project_path;
  format = ProjectFormat::kZScreamCompat;

  // Extract project name from path
  std::filesystem::path zs_path(zscream_project_path);
  name = zs_path.stem().string() + "_imported";

  // Set up basic mapping for common fields
  zscream_mappings["rom_file"] = "rom_filename";
  zscream_mappings["source_code"] = "code_folder";
  zscream_mappings["project_name"] = "name";

  ResetDescriptorBaseline();
  InitializeDefaults();

  // TODO: Implement actual ZScream format parsing when format is known
  // For now, just create a project structure that can be manually configured

  return absl::OkStatus();
}

absl::Status YazeProject::ExportForZScream(const std::string& target_path) {
  // Create a simplified project file that ZScream might understand
  std::ofstream file(target_path);
  if (!file.is_open()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("Cannot create ZScream project file: %s", target_path));
  }

  // Write in a simple format that ZScream might understand
  file << "# ZScream Compatible Project File\n";
  file << "# Exported from YAZE " << metadata.yaze_version << "\n\n";
  file << "name=" << name << "\n";
  file << "rom_file=" << rom_filename << "\n";
  file << "source_code=" << code_folder << "\n";
  file << "description=" << metadata.description << "\n";
  file << "author=" << metadata.author << "\n";
  file << "created_with=YAZE " << metadata.yaze_version << "\n";

  file.close();
  return absl::OkStatus();
}

absl::Status YazeProject::LoadAllSettings() {
  // Consolidated loading of all settings from project file
  // This replaces scattered config loading throughout the application
  return LoadFromYazeFormat(filepath);
}

absl::Status YazeProject::SaveAllSettings() {
  // Consolidated saving of all settings to project file
  return SaveToYazeFormat();
}

absl::Status YazeProject::ResetToDefaults() {
  InitializeDefaults();
  return Save();
}

}  // namespace project
}  // namespace yaze
