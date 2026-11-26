#include "app/editor/overworld/ui/window/overworld_flight_path_panel.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include "absl/strings/str_format.h"
#include "app/editor/core/panel_registration.h"
#include "app/editor/overworld/flight_path_overlay.h"
#include "app/editor/overworld/overworld_editor.h"
#include "app/editor/overworld/panels/overworld_panel_access.h"
#include "app/editor/registry/content_registry.h"
#include "app/gui/core/style_guard.h"
#include "app/gui/core/theme_manager.h"
#include "app/gui/core/ui_config.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "zelda3/overworld/overworld_flight_path.h"

namespace yaze::editor {
namespace {

constexpr const char* kDragDirItems[] = {"0: Up", "1: Down", "2: Left",
                                         "3: Right"};

void CopyStringToBuffer(const std::string& src, char* dst, size_t dst_size) {
  if (dst_size == 0) {
    return;
  }
  const size_t copy_len = std::min(src.size(), dst_size - 1);
  std::memcpy(dst, src.data(), copy_len);
  dst[copy_len] = '\0';
}

ImVec4 VerdictTextColor(const gui::Theme& theme,
                        zelda3::FlightLandingVerdict verdict) {
  switch (verdict) {
    case zelda3::FlightLandingVerdict::kWalkable:
      return static_cast<ImVec4>(theme.success);
    case zelda3::FlightLandingVerdict::kShallowWater:
      return static_cast<ImVec4>(theme.info);
    case zelda3::FlightLandingVerdict::kBlockedInteractive:
    case zelda3::FlightLandingVerdict::kUnavailable:
      return static_cast<ImVec4>(theme.warning);
    default:
      return static_cast<ImVec4>(theme.error);
  }
}

void DrawAnchorPhaseRow(const gui::Theme& theme, const char* label,
                        const zelda3::FlightPathAnchorSpriteMatch& match) {
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);
  ImGui::TextUnformatted(label);
  ImGui::TableSetColumnIndex(1);
  if (!match.present) {
    ImGui::TextColored(static_cast<ImVec4>(theme.error),
                       ICON_MD_ERROR " Missing");
  } else if (match.exact_aligned) {
    ImGui::TextColored(static_cast<ImVec4>(theme.success),
                       ICON_MD_CHECK_CIRCLE " Aligned (%d, %d)", match.sprite_x,
                       match.sprite_y);
  } else {
    ImGui::TextColored(static_cast<ImVec4>(theme.warning),
                       ICON_MD_WARNING " Offset (%+d, %+d) at (%d, %d)",
                       match.delta_x, match.delta_y, match.sprite_x,
                       match.sprite_y);
  }
}

}  // namespace

void OverworldFlightPathPanel::SyncBuffers(const FlightPathOverlay& overlay) {
  if (synced_path_ != overlay.loaded_path()) {
    synced_path_ = overlay.loaded_path();
    CopyStringToBuffer(synced_path_, path_buf_.data(), path_buf_.size());
  }
  const auto* spot = overlay.SelectedSpot();
  if (spot == nullptr) {
    synced_spot_index_ = -1;
    synced_spot_name_.clear();
    name_buf_[0] = '\0';
    return;
  }
  if (synced_spot_index_ != overlay.selected_spot_index() ||
      synced_spot_name_ != spot->name) {
    synced_spot_index_ = overlay.selected_spot_index();
    synced_spot_name_ = spot->name;
    CopyStringToBuffer(synced_spot_name_, name_buf_.data(), name_buf_.size());
  }
}

void OverworldFlightPathPanel::DrawFileBar(FlightPathOverlay& overlay) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();

  bool show_overlay = overlay.visible();
  if (ImGui::Checkbox("Show Overlay", &show_overlay)) {
    overlay.set_visible(show_overlay);
  }
  ImGui::SameLine();
  bool snap_16 = overlay.snap_to_tile();
  if (ImGui::Checkbox("Snap 16px", &snap_16)) {
    overlay.set_snap_to_tile(snap_16);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Snap dragged handles to 16x16 tiles (hold Shift for 1px)");
  }

  // JSON file path + Load/Save/Copy buttons.
  ImGui::SetNextItemWidth(-1.0f);
  if (ImGui::InputTextWithHint(
          "##FlightPathFile", "Path to flight paths JSON...", path_buf_.data(),
          path_buf_.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
    const std::string entered(path_buf_.data());
    if (!entered.empty()) {
      (void)overlay.LoadFromFile(std::filesystem::path(entered));
      synced_path_ = overlay.loaded_path();
    }
  }

  const std::string current_path(path_buf_.data());
  const absl::Status validation =
      zelda3::ValidateFlightPathData(overlay.data());

  {
    gui::DisabledScope load_disabled(current_path.empty());
    if (ImGui::Button(ICON_MD_REFRESH " Reload")) {
      (void)overlay.LoadFromFile(std::filesystem::path(current_path));
      synced_path_ = overlay.loaded_path();
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope save_disabled(current_path.empty() || !validation.ok());
    const char* save_label = overlay.dirty() ? ICON_MD_SAVE " Save JSON*"
                                             : ICON_MD_SAVE " Save JSON";
    if (ImGui::Button(save_label)) {
      (void)overlay.SaveToPath(std::filesystem::path(current_path));
      synced_path_ = overlay.loaded_path();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) &&
        !validation.ok()) {
      ImGui::SetTooltip("Cannot save: %s",
                        std::string(validation.message()).c_str());
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope copy_disabled(!validation.ok());
    if (ImGui::Button(ICON_MD_CONTENT_COPY " Copy JSON")) {
      if (auto json = zelda3::SerializeFlightPathsJson(overlay.data());
          json.ok()) {
        ImGui::SetClipboardText(json->c_str());
        overlay.SetStatus("Copied flight path JSON to clipboard.", false);
      }
    }
  }

  if (!overlay.status_message().empty()) {
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(
        static_cast<ImVec4>(overlay.status_is_error() ? theme.error
                                                      : theme.text_secondary),
        "%s", overlay.status_message().c_str());
  }
  if (!validation.ok() && !overlay.data().spots.empty()) {
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(static_cast<ImVec4>(theme.error),
                       ICON_MD_WARNING " Validation: %s",
                       std::string(validation.message()).c_str());
  }
}

void OverworldFlightPathPanel::DrawSpotList(OverworldEditor& editor,
                                            FlightPathOverlay& overlay) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const auto& overworld = editor.overworld();

  const bool at_max = static_cast<int>(overlay.data().spots.size()) >=
                      zelda3::kMaxFlightPathSpots;
  {
    gui::DisabledScope add_disabled(at_max);
    if (ImGui::Button(ICON_MD_ADD " Add Spot")) {
      const int map_id =
          std::clamp(editor.current_map_id(), 0, zelda3::kMaxFlightPathMapId);
      int parent_map = map_id;
      if (const auto* map = overworld.overworld_map(map_id); map != nullptr) {
        parent_map = map->parent();
      }
      const int local_idx = map_id & 0x3F;
      const int center_x = (local_idx % 8) * 512 + 256;
      const int center_y = (local_idx / 8) * 512 + 256;
      overlay.AddSpot(static_cast<uint8_t>(parent_map), center_x, center_y);
      overlay.set_visible(true);
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope dup_disabled(overlay.SelectedSpot() == nullptr ||
                                    at_max);
    if (ImGui::Button("Duplicate")) {
      overlay.DuplicateSpot(overlay.selected_spot_index());
    }
  }
  ImGui::SameLine();
  {
    gui::DisabledScope rm_disabled(overlay.SelectedSpot() == nullptr);
    if (ImGui::Button(ICON_MD_DELETE " Remove")) {
      overlay.RemoveSpot(overlay.selected_spot_index());
    }
  }
  ImGui::SameLine();
  {
    const auto* sel = overlay.SelectedSpot();
    gui::DisabledScope jump_disabled(sel == nullptr || !overworld.is_loaded());
    if (ImGui::Button(ICON_MD_MY_LOCATION " Jump") && sel != nullptr) {
      const int world = zelda3::WorldForOverworldMap(sel->parent_map);
      const int phys_map = world * zelda3::kNumMapsPerWorld +
                           (sel->home_y / 512) * 8 + (sel->home_x / 512);
      editor.LocateOverworldTile(phys_map, sel->home_x / 16, sel->home_y / 16);
      overlay.set_visible(true);
    }
  }

  constexpr ImGuiTableFlags kSpotTableFlags =
      ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
      ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_ScrollY;
  const float table_height = std::min(
      gui::ScaledPx(160.0f),
      gui::ScaledPx(28.0f) + static_cast<float>(overlay.data().spots.size()) *
                                 gui::ScaledPx(22.0f));
  if (ImGui::BeginTable(
          "##FlightSpotsTable", 5, kSpotTableFlags,
          ImVec2(0.0f, std::max(gui::ScaledPx(72.0f), table_height)))) {
    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(24.0f));
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn("Map", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(42.0f));
    ImGui::TableSetupColumn("Land", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(42.0f));
    ImGui::TableSetupColumn("P1/P2", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(44.0f));
    ImGui::TableHeadersRow();

    for (int i = 0; i < static_cast<int>(overlay.data().spots.size()); ++i) {
      gui::IdScope row_id(i);
      const auto& spot = overlay.data().spots[static_cast<size_t>(i)];
      const bool selected = (i == overlay.selected_spot_index());
      const auto landing = zelda3::ValidateSpotLanding(overworld, spot);
      const auto spr = zelda3::InspectFlightPathAnchorSprites(overworld, spot);

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      const std::string idx_label = absl::StrFormat("%d", spot.index);
      if (ImGui::Selectable(idx_label.c_str(), selected,
                            ImGuiSelectableFlags_SpanAllColumns)) {
        overlay.set_selected_spot_index(i);
      }

      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(spot.name.c_str());

      ImGui::TableSetColumnIndex(2);
      ImGui::Text("$%02X", spot.parent_map);

      ImGui::TableSetColumnIndex(3);
      ImGui::TextColored(
          VerdictTextColor(theme, landing.verdict), "%s",
          landing.IsSafeLanding() ? ICON_MD_CHECK_CIRCLE : ICON_MD_WARNING);

      ImGui::TableSetColumnIndex(4);
      const gui::Color spr_col =
          spr.BothAligned() ? theme.success
                            : (spr.BothPresent() ? theme.warning : theme.error);
      ImGui::TextColored(static_cast<ImVec4>(spr_col), "%s/%s",
                         spr.phase1.present ? "1" : "-",
                         spr.phase2.present ? "2" : "-");
    }
    ImGui::EndTable();
  }
}

void OverworldFlightPathPanel::DrawSpotInspector(OverworldEditor& editor,
                                                 FlightPathOverlay& overlay,
                                                 zelda3::FlightPathSpot& spot) {
  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const auto& overworld = editor.overworld();

  ImGui::SeparatorText(
      absl::StrFormat("Spot #%d Properties", spot.index).c_str());

  if (ImGui::BeginTable("##SpotPropsTable", 2,
                        ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(92.0f));
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Name");
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputText("##SpotName", name_buf_.data(), name_buf_.size())) {
      spot.name = name_buf_.data();
      synced_spot_name_ = spot.name;
      overlay.MarkDirty();
    }

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Parent Map");
    ImGui::TableSetColumnIndex(1);
    int parent_map = static_cast<int>(spot.parent_map);
    const float num_field_w = gui::ScaledPx(96.0f);
    ImGui::SetNextItemWidth(num_field_w);
    if (ImGui::InputInt("##ParentMap", &parent_map, 1, 8,
                        ImGuiInputTextFlags_CharsHexadecimal)) {
      spot.parent_map = static_cast<uint8_t>(
          std::clamp(parent_map, 0, zelda3::kMaxFlightPathMapId));
      overlay.MarkDirty();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("World %d ($%02X)",
                        zelda3::WorldForOverworldMap(spot.parent_map),
                        spot.parent_map);

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("SRAM Low");
    ImGui::TableSetColumnIndex(1);
    int sram_low = static_cast<int>(spot.sram_low);
    ImGui::SetNextItemWidth(num_field_w);
    if (ImGui::InputInt("##SramLow", &sram_low, 1, 16,
                        ImGuiInputTextFlags_CharsHexadecimal)) {
      spot.sram_low = static_cast<uint8_t>(std::clamp(sram_low, 0, 0xFF));
      overlay.MarkDirty();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("$%04X%02X", overlay.data().sram_bank, spot.sram_low);

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Home (X, Y)");
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(num_field_w);
    if (ImGui::InputInt("##HomeX", &spot.home_x, 16, 64)) {
      spot.home_x = std::clamp(spot.home_x, 0, zelda3::kMaxFlightPathCoord);
      overlay.MarkDirty();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(num_field_w);
    if (ImGui::InputInt("##HomeY", &spot.home_y, 16, 64)) {
      spot.home_y = std::clamp(spot.home_y, 0, zelda3::kMaxFlightPathCoord);
      overlay.MarkDirty();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("T(%d,%d)", spot.home_x / 16, spot.home_y / 16);

    ImGui::EndTable();
  }

  // Per-leg kinematics table.
  ImGui::SeparatorText("Flight Legs (65816 Sprite_Move: 1/16 px/frame)");
  const auto traj = zelda3::SimulateFlightTrajectory(spot);

  constexpr ImGuiTableFlags kLegTableFlags = ImGuiTableFlags_Borders |
                                             ImGuiTableFlags_RowBg |
                                             ImGuiTableFlags_SizingStretchProp;
  if (ImGui::BeginTable("##FlightLegsTable", 6, kLegTableFlags)) {
    ImGui::TableSetupColumn("Leg", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(28.0f));
    ImGui::TableSetupColumn("VX", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(54.0f));
    ImGui::TableSetupColumn("VY", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(54.0f));
    ImGui::TableSetupColumn("Timer", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(54.0f));
    ImGui::TableSetupColumn("Drag", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(76.0f));
    ImGui::TableSetupColumn("End", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();

    for (size_t k = 0; k < spot.legs.size(); ++k) {
      gui::IdScope leg_id(static_cast<int>(k));
      auto& leg = spot.legs[k];
      ImGui::TableNextRow();

      ImGui::TableSetColumnIndex(0);
      ImGui::AlignTextToFramePadding();
      ImGui::Text("L%zu", k + 1);

      ImGui::TableSetColumnIndex(1);
      int vx = static_cast<int>(leg.x_speed);
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::DragInt("##vx", &vx, 1.0f, -128, 127)) {
        leg.x_speed = static_cast<int8_t>(std::clamp(vx, -128, 127));
        overlay.MarkDirty();
      }

      ImGui::TableSetColumnIndex(2);
      int vy = static_cast<int>(leg.y_speed);
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::DragInt("##vy", &vy, 1.0f, -128, 127)) {
        leg.y_speed = static_cast<int8_t>(std::clamp(vy, -128, 127));
        overlay.MarkDirty();
      }

      ImGui::TableSetColumnIndex(3);
      int tm = static_cast<int>(leg.timer);
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::DragInt("##tm", &tm, 1.0f, 0, 255)) {
        leg.timer = static_cast<uint8_t>(std::clamp(tm, 0, 255));
        overlay.MarkDirty();
      }

      ImGui::TableSetColumnIndex(4);
      int dd = std::clamp(static_cast<int>(leg.drag_dir), 0, 3);
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::Combo("##dd", &dd, kDragDirItems,
                       IM_ARRAYSIZE(kDragDirItems))) {
        leg.drag_dir = static_cast<uint8_t>(dd);
        overlay.MarkDirty();
      }

      ImGui::TableSetColumnIndex(5);
      if (k < traj.leg_traces.size()) {
        const auto& tr = traj.leg_traces[k];
        ImGui::Text("(%d,%d) [%+d,%+d]", tr.end.x, tr.end.y, tr.dx, tr.dy);
      }
    }
    ImGui::EndTable();
  }

  // Recompute after any inline leg edit for up-to-date readout.
  const auto live_traj = zelda3::SimulateFlightTrajectory(spot);
  const auto landing = zelda3::ValidateLandingTile(
      overworld, live_traj.landing.x, live_traj.landing.y,
      zelda3::WorldForOverworldMap(spot.parent_map));

  ImGui::SeparatorText("Trajectory & Landing Check");
  ImGui::Text("Total: (%+d, %+d) px | %d frames (%.2fs)", live_traj.total_dx,
              live_traj.total_dy, live_traj.total_frames,
              static_cast<double>(live_traj.total_frames) / 60.0);
  ImGui::Text(
      "Landing: (%d, %d) -> Map $%02X Tile (%d, %d)", live_traj.landing.x,
      live_traj.landing.y, std::max(0, landing.target_map_id),
      std::max(0, landing.local_tile_x), std::max(0, landing.local_tile_y));
  if (landing.tile16_id != 0xFFFF) {
    ImGui::TextDisabled("Tile16 $%03X | Quads TT [$%02X, $%02X, $%02X, $%02X]",
                        landing.tile16_id, landing.quadrant_tile_types[0],
                        landing.quadrant_tile_types[1],
                        landing.quadrant_tile_types[2],
                        landing.quadrant_tile_types[3]);
  }
  {
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(
        VerdictTextColor(theme, landing.verdict), "%s %s",
        landing.IsSafeLanding() ? ICON_MD_CHECK_CIRCLE : ICON_MD_WARNING,
        landing.summary.c_str());
  }
  if (live_traj.has_zero_timer_velocity_quirk) {
    gui::TextWrapScope wrap(0.0f);
    ImGui::TextColored(
        static_cast<ImVec4>(theme.warning), ICON_MD_WARNING
        " Leg with timer=0 and non-zero speed executes 1 velocity step on "
        "65816 hardware; set speed to 0 when muting a leg.");
  }

  // Paired Anchor Sprite ($07) P1 & P2 consistency check + one-click align.
  ImGui::SeparatorText("Paired Anchor Sprite ($07) — Phase 1 & Phase 2");
  const auto spr_report =
      zelda3::InspectFlightPathAnchorSprites(overworld, spot);
  if (ImGui::BeginTable(
          "##AnchorSpriteTable", 2,
          ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
    ImGui::TableSetupColumn("Phase", ImGuiTableColumnFlags_WidthFixed,
                            gui::ScaledPx(92.0f));
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch);
    DrawAnchorPhaseRow(theme, "Phase 1 (P1)", spr_report.phase1);
    DrawAnchorPhaseRow(theme, "Phase 2 (P2)", spr_report.phase2);
    ImGui::EndTable();
  }
  {
    const bool can_align = overworld.is_loaded() && !spr_report.BothAligned();
    gui::DisabledScope align_disabled(!can_align);
    if (ImGui::Button(ICON_MD_SYNC " Align Sprite $07 (P1 & P2)")) {
      const absl::Status status = editor.AlignFlightPathAnchorSprites(spot);
      if (status.ok()) {
        overlay.SetStatus(
            absl::StrFormat(
                "Aligned Sprite $07 on Map $%02X (%d, %d) for P1 & P2 "
                "(in-memory ROM entities updated).",
                spr_report.expected_parent_map, spr_report.target_x,
                spr_report.target_y),
            false);
      } else {
        overlay.SetStatus(std::string(status.message()), true);
      }
    }
  }
  ImGui::SameLine();
  ImGui::TextDisabled("Target ($%02X: %d, %d)", spr_report.expected_parent_map,
                      spr_report.target_x, spr_report.target_y);
}

void OverworldFlightPathPanel::Draw(bool* p_open) {
  (void)p_open;
  auto* ow_editor = CurrentOverworldEditor();
  if (ow_editor == nullptr || ow_editor->flight_path_overlay() == nullptr) {
    ImGui::TextDisabled("Open the Overworld editor to edit flight paths.");
    return;
  }

  FlightPathOverlay& overlay = *ow_editor->flight_path_overlay();
  overlay.SyncWithProject(ContentRegistry::Context::current_project());
  SyncBuffers(overlay);

  gui::IdScope panel_id("OverworldFlightPathPanel");
  DrawFileBar(overlay);
  ImGui::Separator();
  DrawSpotList(*ow_editor, overlay);

  if (auto* spot = overlay.SelectedSpot(); spot != nullptr) {
    ImGui::Spacing();
    if (ImGui::BeginChild("##SpotInspectorScroll", ImVec2(0.0f, 0.0f),
                          ImGuiChildFlags_None)) {
      DrawSpotInspector(*ow_editor, overlay, *spot);
    }
    ImGui::EndChild();
  } else {
    ImGui::Spacing();
    ImGui::TextDisabled("Select or add a flight spot to inspect its legs.");
  }
}

REGISTER_PANEL(OverworldFlightPathPanel);

}  // namespace yaze::editor
