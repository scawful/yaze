#ifndef YAZE_APP_EDITOR_EDITOR_MANAGER_HISTORY_H_
#define YAZE_APP_EDITOR_EDITOR_MANAGER_HISTORY_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "app/editor/core/bring_in_view.h"
#include "app/editor/dungeon/dungeon_bring_in.h"
#include "app/editor/editor.h"
#include "app/editor/overworld/overworld_bring_in.h"

namespace yaze::editor {

// One saved version of the item. Exactly one of the two is set.
struct ItemVersion {
  std::string title;  // When, and what that copy is called.
  std::shared_ptr<DungeonBringIn> room;
  std::shared_ptr<OverworldBringIn> map;
};

// Older versions of one room or map, read from the project's saved copies.
// Newest first, with each distinct content listed once.
struct ItemHistory {
  struct Copy {
    std::string path;
    std::string title;
  };

  EditorType type = EditorType::kDungeon;
  int id = 0;
  std::string name;

  std::vector<Copy> copies;
  size_t next = 0;  // First copy not read yet.
  // Reading rests at either limit until the user asks to look further back.
  size_t copy_limit = 0;
  size_t version_limit = 0;
  bool reading = false;  // A read is queued for the end of this frame.
  int unreadable = 0;
  std::vector<uint8_t> last_bytes;

  std::vector<ItemVersion> versions;
  BringInView view;
  int shown = -1;  // The version the canvas compares with.

  bool Resting() const {
    return next >= copies.size() || next >= copy_limit ||
           versions.size() >= version_limit;
  }
  void LookFurtherBack() {
    copy_limit = next + 40;
    version_limit = versions.size() + 8;
  }
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_EDITOR_MANAGER_HISTORY_H_
