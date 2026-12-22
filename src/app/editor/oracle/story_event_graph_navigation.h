#ifndef YAZE_APP_EDITOR_ORACLE_STORY_EVENT_GRAPH_NAVIGATION_H
#define YAZE_APP_EDITOR_ORACLE_STORY_EVENT_GRAPH_NAVIGATION_H

#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "app/editor/events/core_events.h"
#include "core/story_event_graph.h"
#include "zelda3/common.h"

namespace yaze::editor {

inline std::optional<int> ParseStoryEventIntLoose(const std::string& input) {
  const size_t start = input.find_first_not_of(" \t\r\n");
  if (start == std::string::npos) {
    return std::nullopt;
  }
  const size_t end = input.find_last_not_of(" \t\r\n");
  std::string trimmed = input.substr(start, end - start + 1);
  if (!trimmed.empty() && trimmed[0] == '$') {
    trimmed = "0x" + trimmed.substr(1);
  }
  try {
    size_t idx = 0;
    const int value = std::stoi(trimmed, &idx, /*base=*/0);
    if (idx != trimmed.size()) {
      return std::nullopt;
    }
    return value;
  } catch (...) {
    return std::nullopt;
  }
}

inline bool IsValidOverworldMapJumpTarget(int map_id) {
  // This checks the address format. EditorActivator checks DisplayedMapCount()
  // after loading the current project's assets, including expanded worlds.
  return map_id >= 0 && map_id < zelda3::kExpandedMapCount;
}

inline std::optional<int> ResolveStoryLocationMapJumpTarget(
    const std::optional<int>& overworld_id,
    const std::optional<int>& special_world_id) {
  if (overworld_id.has_value() &&
      IsValidOverworldMapJumpTarget(*overworld_id)) {
    return overworld_id;
  }
  if (special_world_id.has_value() &&
      IsValidOverworldMapJumpTarget(*special_world_id)) {
    return special_world_id;
  }
  return std::nullopt;
}

inline CreateMessageRequestEvent BuildDraftMessageRequestForStoryNode(
    const core::StoryEventNode& node, size_t session_id = 0) {
  CreateMessageRequestEvent req;
  req.purpose = "Story Event";
  req.session_id = session_id;
  if (!node.id.empty() && !node.name.empty()) {
    req.quest_or_event = absl::StrCat(node.id, " ", node.name);
  } else if (!node.id.empty()) {
    req.quest_or_event = node.id;
  } else {
    req.quest_or_event = node.name;
  }

  std::vector<std::string> location_labels;
  for (const auto& loc : node.locations) {
    if (!loc.name.empty()) {
      location_labels.push_back(loc.name);
    }
    if (req.overworld_map_id < 0) {
      const auto ow = ParseStoryEventIntLoose(loc.overworld_id);
      const auto sw = ParseStoryEventIntLoose(loc.special_world_id);
      if (const auto map_target = ResolveStoryLocationMapJumpTarget(ow, sw)) {
        req.overworld_map_id = *map_target;
      }
    }
    if (req.dungeon_room_id < 0) {
      if (const auto room = ParseStoryEventIntLoose(loc.room_id);
          room.has_value() && *room >= 0 && *room <= 0x13F) {
        req.dungeon_room_id = *room;
      }
    }
  }
  if (!location_labels.empty()) {
    req.where = absl::StrJoin(location_labels, ", ");
  }

  std::vector<std::string> note_lines;
  if (!node.flags.empty()) {
    std::vector<std::string> flag_parts;
    for (const auto& flag : node.flags) {
      std::string part = flag.name;
      if (!flag.value.empty()) {
        absl::StrAppend(&part, "=", flag.value);
      }
      if (!flag.reg.empty() && flag.bit >= 0) {
        absl::StrAppend(&part, " (", flag.reg, " bit ", flag.bit, ")");
      }
      if (!part.empty()) {
        flag_parts.push_back(std::move(part));
      }
    }
    if (!flag_parts.empty()) {
      note_lines.push_back(
          absl::StrCat("Flags: ", absl::StrJoin(flag_parts, "; ")));
    }
  }
  if (!node.scripts.empty()) {
    note_lines.push_back(
        absl::StrCat("Scripts: ", absl::StrJoin(node.scripts, ", ")));
  }
  if (!node.notes.empty()) {
    note_lines.push_back(node.notes);
  }
  req.note = absl::StrJoin(note_lines, "\n");
  return req;
}

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_ORACLE_STORY_EVENT_GRAPH_NAVIGATION_H
