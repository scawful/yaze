#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROJECT_LABELS_H
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROJECT_LABELS_H

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "absl/strings/str_format.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor::dungeon_project_labels {

// Keep labels attached to the viewer's project, including while another ROM
// session owns the global label provider. The legacy provider setter accepts a
// mutable map; these local lookups only call its const query methods.
inline zelda3::ResourceLabelProvider LabelsForProject(
    const project::YazeProject* project) {
  zelda3::ResourceLabelProvider labels;
  if (project) {
    labels.SetProjectLabels(
        const_cast<zelda3::ResourceLabelProvider::ProjectLabels*>(
            &project->resource_labels));
    labels.SetHackManifest(&project->hack_manifest);
  }
  return labels;
}

inline std::string GetRoomTagLabel(const project::YazeProject* project,
                                   int id) {
  const auto labels = LabelsForProject(project);
  std::string label = labels.GetLabel(zelda3::ResourceType::kRoomTag, id);
  if (project) {
    const auto tag =
        project->hack_manifest.GetRoomTag(static_cast<uint8_t>(id));
    if (tag && !tag->enabled) {
      label += " (disabled)";
    }
  }
  return label;
}

inline const core::DungeonEntry* FindDungeonForRoom(
    const project::YazeProject* project, int room_id,
    size_t* dungeon_index = nullptr) {
  // Real Oracle .yaze projects can ship a project_registry (Docs/Dev/Planning/
  // dungeons.json) without an accompanying hack_manifest_v1.json — see
  // ProjectPathsTest::OpenInjectsOracleDungeonRoomLabelsIntoProjectFile. The
  // registry is the canonical source of room/dungeon names; the hack manifest
  // is an independent, optional add-on. Don't gate registry lookups on it.
  if (!project || !project->project_opened() ||
      !project->hack_manifest.HasProjectRegistry()) {
    return nullptr;
  }

  const auto& dungeons = project->hack_manifest.project_registry().dungeons;
  for (size_t i = 0; i < dungeons.size(); ++i) {
    const auto& dungeon = dungeons[i];
    for (const auto& room : dungeon.rooms) {
      if (room.id == room_id) {
        if (dungeon_index) {
          *dungeon_index = i;
        }
        return &dungeon;
      }
    }
  }
  return nullptr;
}

inline const core::DungeonRoom* FindDungeonRoom(
    const project::YazeProject* project, int room_id) {
  const core::DungeonEntry* dungeon = FindDungeonForRoom(project, room_id);
  if (!dungeon) {
    return nullptr;
  }
  for (const auto& room : dungeon->rooms) {
    if (room.id == room_id) {
      return &room;
    }
  }
  return nullptr;
}

inline std::string FormatDungeonName(const core::DungeonEntry& dungeon) {
  if (dungeon.id.empty()) {
    return dungeon.name;
  }
  if (dungeon.name.empty()) {
    return dungeon.id;
  }
  return absl::StrFormat("%s %s", dungeon.id, dungeon.name);
}

inline std::string GetDungeonNameForRoom(const project::YazeProject* project,
                                         int room_id) {
  const core::DungeonEntry* dungeon = FindDungeonForRoom(project, room_id);
  return dungeon ? FormatDungeonName(*dungeon) : std::string();
}

// Entrance IDs name vanilla locations only in vanilla ROMs. Associate a
// project entrance through its live target room, not its raw dungeon byte or
// a process-global label belonging to another session.
inline std::string GetEntranceLabel(const project::YazeProject* project,
                                    int entrance_id, int room_id) {
  if (const auto* dungeon = FindDungeonForRoom(project, room_id)) {
    return FormatDungeonName(*dungeon);
  }
  return project ? LabelsForProject(project).GetLabel(
                       zelda3::ResourceType::kEntrance, entrance_id)
                 : zelda3::GetEntranceLabel(entrance_id);
}

inline std::string GetRoomFloorLabel(const project::YazeProject* project,
                                     int room_id) {
  if (const core::DungeonRoom* room = FindDungeonRoom(project, room_id);
      room && !room->floor.empty()) {
    return room->floor;
  }
  return std::string();
}

// User renames live in their own label section ([labels_room_override]).
using zelda3::kRoomOverrideLabelType;

inline std::string FindRoomOverride(const project::YazeProject* project,
                                    int room_id) {
  if (!project) {
    return std::string();
  }
  const auto type_it = project->resource_labels.find(kRoomOverrideLabelType);
  if (type_it == project->resource_labels.end()) {
    return std::string();
  }
  const auto label_it = type_it->second.find(std::to_string(room_id));
  return label_it != type_it->second.end() ? label_it->second : std::string();
}

inline bool HasCustomRoomLabel(const project::YazeProject* project,
                               int room_id) {
  return !FindRoomOverride(project, room_id).empty();
}

inline void SetRoomLabel(project::YazeProject* project, int room_id,
                         const std::string& label) {
  if (!project || label.empty()) {
    return;
  }
  project->resource_labels[kRoomOverrideLabelType][std::to_string(room_id)] =
      label;
}

inline void ClearRoomLabel(project::YazeProject* project, int room_id) {
  if (!project) {
    return;
  }
  const auto type_it = project->resource_labels.find(kRoomOverrideLabelType);
  if (type_it == project->resource_labels.end()) {
    return;
  }
  type_it->second.erase(std::to_string(room_id));
  if (type_it->second.empty()) {
    project->resource_labels.erase(type_it);
  }
}

inline std::string GetRoomLabel(const project::YazeProject* project,
                                int room_id) {
  if (std::string custom = FindRoomOverride(project, room_id);
      !custom.empty()) {
    return custom;
  }
  if (const core::DungeonRoom* room = FindDungeonRoom(project, room_id);
      room && !room->name.empty()) {
    return room->name;
  }
  return LabelsForProject(project).GetLabel(zelda3::ResourceType::kRoom,
                                            room_id);
}

// Project-scoped dungeon group labels and custom matrix-matched group colors.
inline constexpr char kDungeonGroupLabelType[] = "dungeon_group";
inline constexpr char kDungeonGroupColorLabelType[] = "dungeon_group_color";

inline std::string FormatDungeonGroupStorageKey(
    const core::DungeonEntry& dungeon) {
  return !dungeon.id.empty() ? dungeon.id : dungeon.name;
}

inline std::string FormatBlocksetGroupStorageKey(uint8_t blockset) {
  return absl::StrFormat("blockset_%02X", blockset);
}

inline std::string FindDungeonGroupOverride(const project::YazeProject* project,
                                            const std::string& group_key) {
  if (!project || group_key.empty()) {
    return std::string();
  }
  const auto type_it = project->resource_labels.find(kDungeonGroupLabelType);
  if (type_it == project->resource_labels.end()) {
    return std::string();
  }
  const auto label_it = type_it->second.find(group_key);
  return label_it != type_it->second.end() ? label_it->second : std::string();
}

inline bool HasCustomDungeonGroupLabel(const project::YazeProject* project,
                                       const std::string& group_key) {
  return !FindDungeonGroupOverride(project, group_key).empty();
}

inline std::string GetDungeonGroupLabel(const project::YazeProject* project,
                                        const core::DungeonEntry& dungeon) {
  const std::string key = FormatDungeonGroupStorageKey(dungeon);
  if (std::string override_label = FindDungeonGroupOverride(project, key);
      !override_label.empty()) {
    return override_label;
  }
  return FormatDungeonName(dungeon);
}

inline void SetDungeonGroupLabel(project::YazeProject* project,
                                 const std::string& group_key,
                                 const std::string& label) {
  if (!project || group_key.empty() || label.empty()) {
    return;
  }
  project->resource_labels[kDungeonGroupLabelType][group_key] = label;
}

inline void ClearDungeonGroupLabel(project::YazeProject* project,
                                   const std::string& group_key) {
  if (!project || group_key.empty()) {
    return;
  }
  const auto type_it = project->resource_labels.find(kDungeonGroupLabelType);
  if (type_it == project->resource_labels.end()) {
    return;
  }
  type_it->second.erase(group_key);
  if (type_it->second.empty()) {
    project->resource_labels.erase(type_it);
  }
}

inline const std::array<ImU32, 16>& DungeonMatrixGroupPalette() {
  // Matches RoomMatrixCensusOverlay::kOwnerPalette 16-entry categorical palette
  // so dungeon group headers align 1:1 with dungeon matrix owner colors.
  static constexpr std::array<ImU32, 16> kPalette = {{
      IM_COL32(64, 168, 161, 255),   // teal  // yaze-lint: allow-color
      IM_COL32(224, 135, 59, 255),   // orange  // yaze-lint: allow-color
      IM_COL32(209, 87, 77, 255),    // red  // yaze-lint: allow-color
      IM_COL32(74, 128, 212, 255),   // blue  // yaze-lint: allow-color
      IM_COL32(107, 194, 224, 255),  // ice  // yaze-lint: allow-color
      IM_COL32(166, 120, 64, 255),   // brown  // yaze-lint: allow-color
      IM_COL32(92, 107, 191, 255),   // indigo  // yaze-lint: allow-color
      IM_COL32(153, 92, 199, 255),   // purple  // yaze-lint: allow-color
      IM_COL32(212, 107, 158, 255),  // pink  // yaze-lint: allow-color
      IM_COL32(176, 140, 107, 255),  // tan  // yaze-lint: allow-color
      IM_COL32(122, 143, 166, 255),  // slate  // yaze-lint: allow-color
      IM_COL32(143, 59, 69, 255),    // maroon  // yaze-lint: allow-color
      IM_COL32(77, 133, 115, 255),   // pine  // yaze-lint: allow-color
      IM_COL32(140, 77, 128, 255),   // plum  // yaze-lint: allow-color
      IM_COL32(51, 102, 140, 255),   // deep blue  // yaze-lint: allow-color
      IM_COL32(191, 102, 51, 255),   // rust  // yaze-lint: allow-color
  }};
  return kPalette;
}

inline std::optional<ImU32> ParseGroupColorHex(const std::string& raw) {
  size_t offset = (!raw.empty() && raw[0] == '#') ? 1 : 0;
  if (raw.size() - offset != 6) {
    return std::nullopt;
  }
  uint32_t rgb = 0;
  for (size_t i = offset; i < raw.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(raw[i]);
    uint32_t nibble = 0;
    if (c >= '0' && c <= '9') {
      nibble = c - '0';
    } else if (c >= 'a' && c <= 'f') {
      nibble = 10 + (c - 'a');
    } else if (c >= 'A' && c <= 'F') {
      nibble = 10 + (c - 'A');
    } else {
      return std::nullopt;
    }
    rgb = (rgb << 4) | nibble;
  }
  const uint8_t r = static_cast<uint8_t>((rgb >> 16) & 0xFF);
  const uint8_t g = static_cast<uint8_t>((rgb >> 8) & 0xFF);
  const uint8_t b = static_cast<uint8_t>(rgb & 0xFF);
  return IM_COL32(r, g, b, 255);  // yaze-lint: allow-color
}

inline std::string FormatGroupColorHex(ImU32 color) {
  const int r = static_cast<int>((color >> IM_COL32_R_SHIFT) & 0xFF);
  const int g = static_cast<int>((color >> IM_COL32_G_SHIFT) & 0xFF);
  const int b = static_cast<int>((color >> IM_COL32_B_SHIFT) & 0xFF);
  return absl::StrFormat("#%02X%02X%02X", r, g, b);
}

inline std::optional<ImU32> FindGroupColorOverride(
    const project::YazeProject* project, const std::string& group_key) {
  if (!project || group_key.empty()) {
    return std::nullopt;
  }
  const auto type_it =
      project->resource_labels.find(kDungeonGroupColorLabelType);
  if (type_it == project->resource_labels.end()) {
    return std::nullopt;
  }
  const auto color_it = type_it->second.find(group_key);
  if (color_it == type_it->second.end()) {
    return std::nullopt;
  }
  return ParseGroupColorHex(color_it->second);
}

inline ImU32 GetDungeonGroupColor(const project::YazeProject* project,
                                  const core::DungeonEntry& dungeon,
                                  size_t dungeon_index) {
  const std::string key = FormatDungeonGroupStorageKey(dungeon);
  if (const auto custom = FindGroupColorOverride(project, key);
      custom.has_value()) {
    return *custom;
  }
  const auto& palette = DungeonMatrixGroupPalette();
  return palette[dungeon_index % palette.size()];
}

inline void SetGroupColorOverride(project::YazeProject* project,
                                  const std::string& group_key, ImU32 color) {
  if (!project || group_key.empty()) {
    return;
  }
  project->resource_labels[kDungeonGroupColorLabelType][group_key] =
      FormatGroupColorHex(color);
}

inline void ClearGroupColorOverride(project::YazeProject* project,
                                    const std::string& group_key) {
  if (!project || group_key.empty()) {
    return;
  }
  const auto type_it =
      project->resource_labels.find(kDungeonGroupColorLabelType);
  if (type_it == project->resource_labels.end()) {
    return;
  }
  type_it->second.erase(group_key);
  if (type_it->second.empty()) {
    project->resource_labels.erase(type_it);
  }
}

}  // namespace yaze::editor::dungeon_project_labels

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROJECT_LABELS_H
