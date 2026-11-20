#ifndef YAZE_APP_EDITOR_OVERWORLD_UI_WINDOW_OVERWORLD_FLIGHT_PATH_PANEL_H_
#define YAZE_APP_EDITOR_OVERWORLD_UI_WINDOW_OVERWORLD_FLIGHT_PATH_PANEL_H_

#include <array>
#include <string>

#include "app/editor/system/editor_panel.h"
#include "app/gui/core/icons.h"

namespace yaze::zelda3 {
struct FlightPathSpot;
}  // namespace yaze::zelda3

namespace yaze::editor {

class FlightPathOverlay;
class OverworldEditor;

// Interactive Overworld Flight-Path & Bean Spot Editor panel.
// Loads/saves project flight-path JSON ([files] overworld_flight_paths),
// edits spots and 65816 flight legs, previews landing tile walkability, and
// inspects/aligns paired Sprite $07 entities on Phase 1 and Phase 2.
class OverworldFlightPathPanel : public EditorPanel {
 public:
  OverworldFlightPathPanel() = default;

  std::string GetId() const override { return "overworld.flight_paths"; }
  std::string GetWorkflowGroup() const override { return "Editors"; }
  std::string GetDisplayName() const override { return "Flight Paths"; }
  std::string GetIcon() const override { return ICON_MD_ALT_ROUTE; }
  std::string GetEditorCategory() const override { return "Overworld"; }
  float GetPreferredWidth() const override { return 400.0f; }
  WindowPresentationPolicy GetPresentationPolicy() const override {
    return WindowPresentationPolicy::OptionalPopOut();
  }

  void Draw(bool* p_open) override;

 private:
  void DrawFileBar(FlightPathOverlay& overlay);
  void DrawSpotList(OverworldEditor& editor, FlightPathOverlay& overlay);
  void DrawSpotInspector(OverworldEditor& editor, FlightPathOverlay& overlay,
                         zelda3::FlightPathSpot& spot);
  void SyncBuffers(const FlightPathOverlay& overlay);

  std::array<char, 512> path_buf_{};
  std::string synced_path_;
  std::array<char, 128> name_buf_{};
  int synced_spot_index_ = -1;
  std::string synced_spot_name_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_OVERWORLD_UI_WINDOW_OVERWORLD_FLIGHT_PATH_PANEL_H_
