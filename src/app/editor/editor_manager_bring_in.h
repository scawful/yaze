#ifndef YAZE_APP_EDITOR_EDITOR_MANAGER_BRING_IN_H_
#define YAZE_APP_EDITOR_EDITOR_MANAGER_BRING_IN_H_

#include <memory>
#include <string>

#include "app/editor/dungeon/dungeon_bring_in.h"
#include "app/editor/dungeon/dungeon_bring_in_view.h"

namespace yaze::editor {

// Room changes from another copy of the project, shown inside the private ROM
// comparison window.
struct BringInPage {
  std::shared_ptr<DungeonBringIn> rooms;
  DungeonBringInView rooms_view;
  std::string unavailable;  // Why `rooms` is null.
  // Set when the other copy is the project's own file, changed on disk.
  std::string disk_path;
  std::string disk_sha256;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_EDITOR_MANAGER_BRING_IN_H_
