#include "app/editor/dungeon/dungeon_overlay_controls.h"

#include <array>
#include <cstdio>
#include <stdexcept>

#include "app/editor/dungeon/d4_water_overlay.h"
#include "app/editor/dungeon/oracle_mechanic_previews.h"
#include "app/gui/automation/widget_auto_register.h"
#include "app/gui/core/icons.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "imgui/imgui.h"
#include "util/i18n/tr.h"

namespace yaze::editor {

namespace {

constexpr std::array<DungeonOverlayControlSpec, 14> kOverlaySpecs = {{
    {DungeonOverlayControlId::kChestContents, "Chest contents"},
    {DungeonOverlayControlId::kGrid, "Grid (8x8)"},
    {DungeonOverlayControlId::kObjectBounds, "Object Bounds"},
    {DungeonOverlayControlId::kHoverCoordinates, "Hover Coordinates"},
    {DungeonOverlayControlId::kEntranceCamera, "Entrance Camera"},
    {DungeonOverlayControlId::kCameraQuadrants, "Camera Quadrants"},
    {DungeonOverlayControlId::kTrackCollision, "Track Collision"},
    {DungeonOverlayControlId::kCustomCollision, "Custom Collision"},
    {DungeonOverlayControlId::kWaterFillOracle, "Water Fill (Oracle)"},
    {DungeonOverlayControlId::kMinecartPathing, "Minecart Pathing"},
    {DungeonOverlayControlId::kTrackGaps, "Track Gaps"},
    {DungeonOverlayControlId::kTrackRoutes, "Track Routes"},
    {DungeonOverlayControlId::kCustomObjects, "Custom Objects (Oracle)"},
    {DungeonOverlayControlId::kCrumbleFloor, "Crumble Floor (Oracle)"},
}};

}  // namespace

const std::array<DungeonOverlayControlSpec, 14>&
GetDungeonOverlayControlSpecs() {
  return kOverlaySpecs;
}

float DungeonLayerControlsWidth() {
  return ImGui::CalcTextSize("BG1").x + ImGui::CalcTextSize("BG2").x +
         ImGui::CalcTextSize(tr("Sprites")).x +
         ImGui::GetStyle().FramePadding.x * 6.0f +
         ImGui::GetStyle().ItemInnerSpacing.x * 2.0f;
}

void DrawDungeonLayerControls(DungeonCanvasViewer& viewer, int room_id,
                              float height) {
  const int room_count = viewer.rooms()
                             ? static_cast<int>(viewer.rooms()->size())
                             : zelda3::kNumberOfRooms;
  if (room_id < 0 || room_id >= room_count)
    return;
  gui::IdScope layers_scope("DungeonLayers");
  gui::AutoWidgetScope scope("Dungeon/Layers");
  const auto toggle = [&](const char* label, bool visible) {
    const auto& style = ImGui::GetStyle();
    gui::StyleColorGuard colors({
        {ImGuiCol_Button,
         style.Colors[visible ? ImGuiCol_Header : ImGuiCol_FrameBg]},
        {ImGuiCol_Text,
         style.Colors[visible ? ImGuiCol_Text : ImGuiCol_TextDisabled]},
    });
    const bool pressed = ImGui::Button(label, ImVec2(0, height));
    gui::AutoRegisterLastItem("button", label);
    ImGui::SetItemTooltip("%s %s", visible ? tr("Hide") : tr("Show"), label);
    return pressed;
  };
  const bool bg1 = viewer.IsBG1Visible(room_id);
  if (toggle("BG1", bg1))
    viewer.SetBG1Visible(room_id, !bg1);
  ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
  const bool bg2 = viewer.IsBG2Visible(room_id);
  if (toggle("BG2", bg2))
    viewer.SetBG2Visible(room_id, !bg2);
  ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
  const bool sprites = viewer.AreSpritesVisible();
  if (toggle(tr("Sprites"), sprites))
    viewer.SetSpritesVisible(!sprites);
}

void DrawDungeonAnimationControls(DungeonCanvasViewer& viewer) {
  gui::IdScope anim_scope("DungeonAnimTiles");
  gui::AutoWidgetScope scope("Dungeon/AnimTiles");
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const bool playing = viewer.animate_tiles();
  const char* play_label =
      playing ? ICON_MD_PAUSE "##AnimPlay" : ICON_MD_PLAY_ARROW "##AnimPlay";
  if (ImGui::SmallButton(play_label)) {
    viewer.SetAnimateTiles(!playing);
  }
  gui::AutoRegisterLastItem(
      "button", "anim_play_pause",
      playing ? "Pause animated tiles" : "Play animated tiles");
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", playing ? tr("Pause animated tiles")
                                    : tr("Play animated tiles (0/1/2)"));
  }
  const int current_frame = viewer.manual_anim_frame();
  for (int frame = 0; frame < 3; ++frame) {
    ImGui::SameLine(0.0f, 2.0f);
    char label[16];
    std::snprintf(label, sizeof(label), "%d##AnimF%d", frame, frame);
    const bool active = current_frame == frame;
    gui::StyleColorGuard tint(
        ImGuiCol_Button,
        active ? gui::ConvertColorToImVec4(theme.accent.WithAlpha(0.40f))
               : ImGui::GetStyleColorVec4(ImGuiCol_Button));
    if (ImGui::SmallButton(label)) {
      viewer.SetAnimatedFramePreview(frame);
    }
    char reg[16];
    std::snprintf(reg, sizeof(reg), "Anim %d", frame);
    gui::AutoRegisterLastItem("button", reg);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(tr("Preview animated tile frame %d"), frame);
    }
  }
}

void DrawDungeonOverlayControls(DungeonCanvasViewer& viewer) {
  gui::AutoWidgetScope scope("Dungeon/ViewOptions");
  for (const auto& spec : GetDungeonOverlayControlSpecs()) {
    if (spec.id == DungeonOverlayControlId::kTrackCollision)
      ImGui::SeparatorText(tr("Authoring"));
    bool enabled = GetDungeonOverlayControlEnabled(viewer, spec.id);
    if (ImGui::Checkbox(tr(spec.label), &enabled))
      SetDungeonOverlayControlEnabled(viewer, spec.id, enabled);
    gui::AutoRegisterLastItem("checkbox", spec.label);
  }
  viewer.DrawBuildFootprintsControl();
  bool pots = viewer.ArePotItemsVisible();
  if (ImGui::Checkbox(tr("Pot items"), &pots))
    viewer.SetPotItemsVisible(pots);
  bool water_classes = viewer.show_water_class_overlay();
  if (ImGui::Checkbox(tr("Water classes"), &water_classes))
    viewer.set_show_water_class_overlay(water_classes);
  DrawWaterPreviewControls(viewer);
  if (viewer.project() && viewer.project()->IsOracleCompatible()) {
    const int room_id = viewer.current_room_id();
    auto& mech = oracle_mechanics::GetSharedOverlayState();
    ImGui::SeparatorText(tr("Oracle mechanic guides"));
    if (oracle_mechanics::SupportsRoomOverlay(room_id)) {
      ImGui::Checkbox(tr("Show room gates / plates"),
                      &mech.show_room_mechanics);
      ImGui::SetItemTooltip(
          "%s", tr("Preview hard-coded D5 Glacia gates ($BB/$CC/$DC/$12F) or "
                   "D7 Ship Somaria plate ($C3). Preview only."));
    }
    ImGui::Checkbox(tr("Gust Jar reach guide"), &mech.show_gust_guide);
    if (mech.show_gust_guide) {
      int tier_idx = std::clamp(mech.gust_tier - 1, 0, 2);
      const char* tiers[] = {"Tier 1 (40 px)", "Tier 2 (60 px)",
                             "Tier 3 (80 px)"};
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.5f);
      if (ImGui::Combo(tr("Tier##GustGuide"), &tier_idx, tiers, 3)) {
        mech.gust_tier = tier_idx + 1;
      }
      ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5f);
      const char* dirs[] = {"North", "South", "West", "East"};
      ImGui::Combo(tr("Facing##GustGuide"), &mech.gust_dir, dirs, 4);
      ImGui::TextDisabled(tr("Roc's Cape: %df flip · %df glide · %df boost"),
                          oracle_mechanics::kRocsCapeFlipFrames,
                          oracle_mechanics::kRocsCapeBaseFrames,
                          oracle_mechanics::kRocsCapeBoostFrames);
    }
  }
  ImGui::SeparatorText(tr("Animated Tiles"));
  DrawDungeonAnimationControls(viewer);
}

bool GetDungeonOverlayControlEnabled(const DungeonCanvasViewer& viewer,
                                     DungeonOverlayControlId id) {
  switch (id) {
    case DungeonOverlayControlId::kChestContents:
      return viewer.AreChestContentsVisible();
    case DungeonOverlayControlId::kGrid:
      return viewer.show_grid();
    case DungeonOverlayControlId::kObjectBounds:
      return viewer.show_object_bounds();
    case DungeonOverlayControlId::kHoverCoordinates:
      return viewer.show_coordinate_overlay();
    case DungeonOverlayControlId::kEntranceCamera:
      return viewer.show_entrance_camera();
    case DungeonOverlayControlId::kCameraQuadrants:
      return viewer.show_camera_quadrant_overlay();
    case DungeonOverlayControlId::kTrackCollision:
      return viewer.show_track_collision_overlay();
    case DungeonOverlayControlId::kCustomCollision:
      return viewer.show_custom_collision_overlay();
    case DungeonOverlayControlId::kWaterFillOracle:
      return viewer.show_water_fill_overlay();
    case DungeonOverlayControlId::kMinecartPathing:
      return viewer.show_minecart_sprite_overlay();
    case DungeonOverlayControlId::kTrackGaps:
      return viewer.show_track_gap_overlay();
    case DungeonOverlayControlId::kTrackRoutes:
      return viewer.show_track_route_overlay();
    case DungeonOverlayControlId::kCrumbleFloor:
      return viewer.show_crumble_floor();
    case DungeonOverlayControlId::kCustomObjects:
      return viewer.show_custom_objects_overlay();
  }

  throw std::invalid_argument("unknown DungeonOverlayControlId");
}

void SetDungeonOverlayControlEnabled(DungeonCanvasViewer& viewer,
                                     DungeonOverlayControlId id, bool enabled) {
  switch (id) {
    case DungeonOverlayControlId::kChestContents:
      viewer.SetChestContentsVisible(enabled);
      return;
    case DungeonOverlayControlId::kGrid:
      viewer.set_show_grid(enabled);
      return;
    case DungeonOverlayControlId::kObjectBounds:
      viewer.set_show_object_bounds(enabled);
      return;
    case DungeonOverlayControlId::kHoverCoordinates:
      viewer.set_show_coordinate_overlay(enabled);
      return;
    case DungeonOverlayControlId::kEntranceCamera:
      viewer.set_show_entrance_camera(enabled);
      return;
    case DungeonOverlayControlId::kCameraQuadrants:
      viewer.set_show_camera_quadrant_overlay(enabled);
      return;
    case DungeonOverlayControlId::kTrackCollision:
      viewer.set_show_track_collision_overlay(enabled);
      return;
    case DungeonOverlayControlId::kCustomCollision:
      viewer.set_show_custom_collision_overlay(enabled);
      return;
    case DungeonOverlayControlId::kWaterFillOracle:
      viewer.set_show_water_fill_overlay(enabled);
      return;
    case DungeonOverlayControlId::kMinecartPathing:
      viewer.set_show_minecart_sprite_overlay(enabled);
      return;
    case DungeonOverlayControlId::kTrackGaps:
      viewer.set_show_track_gap_overlay(enabled);
      return;
    case DungeonOverlayControlId::kTrackRoutes:
      viewer.set_show_track_route_overlay(enabled);
      return;
    case DungeonOverlayControlId::kCrumbleFloor:
      viewer.set_show_crumble_floor(enabled);
      return;
    case DungeonOverlayControlId::kCustomObjects:
      viewer.set_show_custom_objects_overlay(enabled);
      return;
  }

  throw std::invalid_argument("unknown DungeonOverlayControlId");
}

}  // namespace yaze::editor
