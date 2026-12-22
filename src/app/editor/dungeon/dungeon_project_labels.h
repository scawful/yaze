#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROJECT_LABELS_H
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_PROJECT_LABELS_H

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "app/gui/core/color.h"
#include "app/gui/core/theme_manager.h"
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

// Names follow room contents through a set of swaps. Returns the override each
// swapped room needs afterwards (empty: none). dungeons.json moves the names of
// rooms it lists, so only typed names and the names of unlisted rooms are
// carried here. Call before the dungeon list changes.
inline std::map<int, std::string> PlanSwappedRoomNames(
    const project::YazeProject& project,
    const std::vector<std::pair<int, int>>& swaps) {
  struct Name {
    std::string text;
    bool listed = false;
  };
  const auto plain = [](int room) {
    return absl::StrFormat("Room $%03X", room);
  };
  const auto file_label = [&](int room) {
    const auto& labels =
        project.hack_manifest.project_registry().unlisted_room_labels;
    const auto it = labels.find(std::to_string(room));
    return it != labels.end() && it->second != plain(room) ? it->second
                                                           : std::string();
  };
  std::map<int, Name> names;
  for (const auto& [first, second] : swaps) {
    for (const int room : {first, second}) {
      if (names.contains(room))
        continue;
      Name name{FindRoomOverride(&project, room),
                FindDungeonRoom(&project, room) != nullptr};
      if (name.text.empty() && !name.listed)
        name.text = file_label(room);
      if (name.text == plain(room))
        name.text.clear();
      names[room] = std::move(name);
    }
    // "Fairy Fountain — Room $008" takes the number of its new room.
    const auto renumber = [&](Name& name, int from, int to) {
      if (absl::EndsWith(name.text, plain(from))) {
        name.text.resize(name.text.size() - plain(from).size());
        name.text += plain(to);
      }
    };
    renumber(names[first], first, second);
    renumber(names[second], second, first);
    std::swap(names[first], names[second]);
  }
  std::map<int, std::string> overrides;
  for (const auto& [room, name] : names) {
    std::string text = name.text;
    if (!name.listed) {
      const auto shown = file_label(room);
      if (text == shown)
        text.clear();
      else if (text.empty())
        text = plain(room);  // Hides the name that left.
    }
    overrides[room] = std::move(text);
  }
  return overrides;
}

inline void ApplyRoomNames(project::YazeProject* project,
                           const std::map<int, std::string>& overrides) {
  for (const auto& [room, name] : overrides) {
    ClearRoomLabel(project, room);
    SetRoomLabel(project, room, name);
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

inline constexpr ImU32 PackRgbaU32(uint8_t r, uint8_t g, uint8_t b,
                                   uint8_t a = 255) {
  return (static_cast<ImU32>(a) << IM_COL32_A_SHIFT) |
         (static_cast<ImU32>(b) << IM_COL32_B_SHIFT) |
         (static_cast<ImU32>(g) << IM_COL32_G_SHIFT) |
         (static_cast<ImU32>(r) << IM_COL32_R_SHIFT);
}

inline ImU32 ColorToPackedU32(const gui::Color& color) {
  const auto to_u8 = [](float v) -> uint8_t {
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<uint8_t>(clamped * 255.0f + 0.5f);
  };
  return PackRgbaU32(to_u8(color.red), to_u8(color.green), to_u8(color.blue),
                     to_u8(color.alpha));
}

inline const std::array<ImU32, 16>& DungeonMatrixGroupPalette() {
  // 16-entry categorical palette aligned to RoomMatrixCensusOverlay's hue
  // families (teal, orange, red, blue, ice, brown, indigo, purple, pink, tan,
  // slate, maroon, pine, plum, deep blue, rust) with lightness calibrated
  // against the active theme surface so both dark and light themes stay crisp.
  struct HueSpec {
    float h;
    float s;
    float dark_l;
    float light_l;
  };
  static constexpr std::array<HueSpec, 16> kSpecs = {{
      {176.0f, 0.45f, 0.46f, 0.36f},  // teal
      {28.0f, 0.74f, 0.56f, 0.43f},   // orange
      {5.0f, 0.59f, 0.56f, 0.45f},    // red
      {217.0f, 0.61f, 0.56f, 0.44f},  // blue
      {195.0f, 0.65f, 0.65f, 0.42f},  // ice
      {33.0f, 0.44f, 0.45f, 0.37f},   // brown
      {231.0f, 0.44f, 0.56f, 0.45f},  // indigo
      {274.0f, 0.49f, 0.57f, 0.45f},  // purple
      {331.0f, 0.55f, 0.63f, 0.46f},  // pink
      {29.0f, 0.30f, 0.56f, 0.42f},   // tan
      {211.0f, 0.20f, 0.57f, 0.42f},  // slate
      {353.0f, 0.42f, 0.40f, 0.35f},  // maroon
      {161.0f, 0.27f, 0.41f, 0.33f},  // pine
      {311.0f, 0.29f, 0.43f, 0.36f},  // plum
      {206.0f, 0.47f, 0.38f, 0.33f},  // deep blue
      {22.0f, 0.58f, 0.47f, 0.39f},   // rust
  }};

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const bool light_surface = gui::RelativeLuminance(theme.surface) > 0.45f;
  thread_local bool initialized = false;
  thread_local bool cached_light = false;
  thread_local std::array<ImU32, 16> cached_palette{};
  if (!initialized || cached_light != light_surface) {
    for (size_t i = 0; i < kSpecs.size(); ++i) {
      const float l = light_surface ? kSpecs[i].light_l : kSpecs[i].dark_l;
      const gui::Color c = gui::Color::FromHSL(kSpecs[i].h, kSpecs[i].s, l);
      cached_palette[i] = ColorToPackedU32(c);
    }
    cached_light = light_surface;
    initialized = true;
  }
  return cached_palette;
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
  return PackRgbaU32(r, g, b, 255);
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
  const ImU32 hue = palette[dungeon_index % palette.size()];
  if (dungeon_index < palette.size() || !ImGui::GetCurrentContext())
    return hue;
  // More dungeons than hues: lean the second round toward the text color, so
  // it stays apart from the first on dark and light themes.
  constexpr float kLean = 0.4f;
  ImVec4 color = ImGui::ColorConvertU32ToFloat4(hue);
  const ImVec4& text = ImGui::GetStyleColorVec4(ImGuiCol_Text);
  color.x += (text.x - color.x) * kLean;
  color.y += (text.y - color.y) * kLean;
  color.z += (text.z - color.z) * kLean;
  return ImGui::ColorConvertFloat4ToU32(color);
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
