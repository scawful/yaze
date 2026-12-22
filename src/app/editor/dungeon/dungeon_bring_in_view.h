#ifndef YAZE_APP_EDITOR_DUNGEON_DUNGEON_BRING_IN_VIEW_H_
#define YAZE_APP_EDITOR_DUNGEON_DUNGEON_BRING_IN_VIEW_H_

#include <functional>
#include <string>

namespace yaze::editor {

class DungeonBringIn;
class DungeonEditorV2;
struct BringInRoom;

// Room list, per-part choices and the bring-in buttons, drawn into the current
// window. The caller owns the window and the comparison.
class DungeonBringInView {
 public:
  struct Host {
    // Null while another session is in front: the list stays readable, but
    // nothing can be changed.
    DungeonEditorV2* editor = nullptr;
    std::function<std::string(int room_id)> room_name;
    // Puts the room on the canvas beside their version.
    std::function<void(int room_id)> show_room;
  };

  void Draw(DungeonBringIn& changes, const Host& host);
  int selected_room() const { return selected_room_; }

 private:
  void DrawActions(DungeonBringIn& changes, const Host& host);
  void DrawRooms(const DungeonBringIn& changes, const Host& host, float height);
  void DrawParts(DungeonBringIn& changes, const Host& host);
  void BringIn(DungeonBringIn& changes, const Host& host, int room_id);

  int selected_room_ = -1;
  double next_refresh_ = 0.0;
  std::string message_;
  bool failed_ = false;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_DUNGEON_BRING_IN_VIEW_H_
