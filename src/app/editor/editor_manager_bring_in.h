#ifndef YAZE_APP_EDITOR_EDITOR_MANAGER_BRING_IN_H_
#define YAZE_APP_EDITOR_EDITOR_MANAGER_BRING_IN_H_

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "app/editor/core/bring_in_view.h"
#include "app/editor/dungeon/dungeon_bring_in.h"
#include "app/editor/overworld/overworld_bring_in.h"
#include "app/editor/registry/undo_manager.h"
#include "rom/rom.h"

namespace yaze::editor {

// Room and map changes from another copy of the project, shown inside the private ROM
// comparison window.
struct BringInPage {
  std::string source;  // What the other copy is called.
  std::shared_ptr<DungeonBringIn> rooms;
  BringInView rooms_view;
  std::string unavailable;  // Why `rooms` is null.
  std::shared_ptr<OverworldBringIn> maps;
  BringInView maps_view;
  std::string maps_unavailable;  // Why `maps` is null.
  // Set when the other copy is the project's own file, changed on disk.
  std::string disk_path;
  std::string disk_sha256;
};

// The open project as it was before it moved onto its changed file, held until
// the save that moved it ends.
struct BeforeSavedFile {
  size_t session_id = 0;
  std::string path;
  Rom rom;  // Not loaded when the session still holds the open ROM.
  std::string backing_sha256;
  std::string joined_sha256;
  std::vector<RoomToKeep> unsaved;
  UndoManager history;
  size_t joined_steps = 0;  // History length right after the move.
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_EDITOR_MANAGER_BRING_IN_H_
