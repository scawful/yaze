#ifndef YAZE_APP_EDITOR_OVERWORLD_ENTITY_OVERWORLD_ENTITY_LABELS_H
#define YAZE_APP_EDITOR_OVERWORLD_ENTITY_OVERWORLD_ENTITY_LABELS_H

#include <optional>
#include <string>

#include "absl/strings/str_format.h"
#include "zelda3/common.h"
#include "zelda3/resource_labels.h"
#include "zelda3/zelda3_labels.h"

namespace yaze::editor {

// Project entrance labels win. The vanilla string is kEntranceNames, which
// Zelda3Labels::GetEntranceNames copies into the label provider.
inline std::string OverworldEntranceDisplayName(int entrance_id) {
  const std::string name = zelda3::GetResourceLabels().GetLabel(
      zelda3::ResourceType::kEntrance, entrance_id);
  if (!name.empty()) {
    return name;
  }
  const int count = static_cast<int>(sizeof(zelda3::kEntranceNames) /
                                     sizeof(zelda3::kEntranceNames[0]));
  if (entrance_id >= 0 && entrance_id < count &&
      zelda3::kEntranceNames[entrance_id] != nullptr) {
    return zelda3::kEntranceNames[entrance_id];
  }
  return absl::StrFormat("0x%02X", entrance_id);
}

// Room name for an overworld exit, when the project or the vanilla room table
// has one. A bare "Room 010" fallback is not a name.
inline std::optional<std::string> OverworldExitDisplayName(int room_id) {
  const auto& labels = zelda3::GetResourceLabels();
  if (labels.HasProjectLabel(zelda3::ResourceType::kRoom, room_id)) {
    const std::string name =
        labels.GetLabel(zelda3::ResourceType::kRoom, room_id);
    if (!name.empty()) {
      return name;
    }
  }
  const auto& rooms = zelda3::Zelda3Labels::GetRoomNames();
  if (room_id < 0 || room_id >= static_cast<int>(rooms.size()) ||
      rooms[room_id].empty()) {
    return std::nullopt;
  }
  return labels.GetLabel(zelda3::ResourceType::kRoom, room_id);
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_ENTITY_OVERWORLD_ENTITY_LABELS_H
