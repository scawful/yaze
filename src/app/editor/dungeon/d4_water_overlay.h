#ifndef YAZE_APP_EDITOR_DUNGEON_D4_WATER_OVERLAY_H_
#define YAZE_APP_EDITOR_DUNGEON_D4_WATER_OVERLAY_H_

namespace yaze::gui {
struct CanvasRuntime;
}
namespace yaze::zelda3 {
class Room;
}

namespace yaze::editor {
class DungeonCanvasViewer;

namespace d4_water {
struct Sluice;
}

// The control rechecks the compiler source before issuing the move.
bool AlignFixedSluice(DungeonCanvasViewer& viewer,
                      const d4_water::Sluice& expected);
void DrawWaterPreviewControls(DungeonCanvasViewer& viewer);
void DrawWaterPreviewOverlay(DungeonCanvasViewer& viewer,
                             const gui::CanvasRuntime& rt,
                             const zelda3::Room& room, int room_id);

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_DUNGEON_D4_WATER_OVERLAY_H_
