#ifndef YAZE_APP_EDITOR_DUNGEON_INSPECTORS_DUNGEON_DESTINATION_EDITOR_H_
#define YAZE_APP_EDITOR_DUNGEON_INSPECTORS_DUNGEON_DESTINATION_EDITOR_H_

namespace yaze::editor {
class DungeonCanvasViewer;

enum class DestinationView { kRoom, kSelectedPit, kSelectedWarpTile };

// Keep the room and object inspectors on the same header mutation path.
void DrawDungeonDestinationEditor(
    DungeonCanvasViewer& viewer, DestinationView view = DestinationView::kRoom);

}  // namespace yaze::editor
#endif  // YAZE_APP_EDITOR_DUNGEON_INSPECTORS_DUNGEON_DESTINATION_EDITOR_H_
