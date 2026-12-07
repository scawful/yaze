#include "app/editor/overworld/flight_path_overlay.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

#include "absl/strings/str_format.h"
#include "app/editor/core/undo_manager.h"
#include "app/editor/overworld/entity/entity_operations.h"
#include "app/editor/overworld/overworld_undo_actions.h"
#include "app/gui/core/theme_manager.h"
#include "core/project.h"
#include "imgui/imgui.h"
#include "rom/expanded_overworld_layout_descriptor.h"
#include "rom/rom.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/sprite/sprite.h"

namespace yaze::editor {
namespace {

constexpr float kHandleHitRadiusPx = 10.0f;
constexpr float kLabelMinScale = 0.35f;

ImU32 ColorToU32(const gui::Color& color, float alpha_scale = 1.0f) {
  return ImGui::ColorConvertFloat4ToU32(
      static_cast<ImVec4>(color.WithAlpha(color.alpha * alpha_scale)));
}

float DistanceSq(ImVec2 a, ImVec2 b) {
  const float dx = a.x - b.x;
  const float dy = a.y - b.y;
  return dx * dx + dy * dy;
}

void DrawArrowHead(ImDrawList* draw_list, ImVec2 from, ImVec2 to, ImU32 color,
                   float size) {
  const float dx = to.x - from.x;
  const float dy = to.y - from.y;
  const float len = std::hypot(dx, dy);
  if (len < size * 1.5f) {
    return;
  }
  const float ux = dx / len;
  const float uy = dy / len;
  const float px = -uy;
  const float py = ux;
  const ImVec2 tip(from.x + dx * 0.55f, from.y + dy * 0.55f);
  const ImVec2 left(tip.x - ux * size + px * (size * 0.55f),
                    tip.y - uy * size + py * (size * 0.55f));
  const ImVec2 right(tip.x - ux * size - px * (size * 0.55f),
                     tip.y - uy * size - py * (size * 0.55f));
  draw_list->AddTriangleFilled(tip, left, right, color);
}

void DrawOutlinedBadgeText(ImDrawList* draw_list, ImVec2 pos,
                           const std::string& text, ImU32 text_col,
                           ImU32 bg_col, ImU32 border_col) {
  const ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
  const float pad_x = 4.0f;
  const float pad_y = 2.0f;
  const ImVec2 p_min(pos.x, pos.y);
  const ImVec2 p_max(pos.x + text_size.x + pad_x * 2.0f,
                     pos.y + text_size.y + pad_y * 2.0f);
  draw_list->AddRectFilled(p_min, p_max, bg_col, 3.0f);
  draw_list->AddRect(p_min, p_max, border_col, 3.0f, 1.0f);
  draw_list->AddText(ImVec2(pos.x + pad_x, pos.y + pad_y), text_col,
                     text.c_str());
}

gui::Color LandingColorForVerdict(const gui::Theme& theme,
                                  zelda3::FlightLandingVerdict verdict) {
  switch (verdict) {
    case zelda3::FlightLandingVerdict::kWalkable:
      return theme.success;
    case zelda3::FlightLandingVerdict::kShallowWater:
      return theme.info;
    case zelda3::FlightLandingVerdict::kBlockedInteractive:
    case zelda3::FlightLandingVerdict::kUnavailable:
      return theme.warning;
    case zelda3::FlightLandingVerdict::kBlockedSolid:
    case zelda3::FlightLandingVerdict::kBlockedDeepWater:
    case zelda3::FlightLandingVerdict::kBlockedPit:
    case zelda3::FlightLandingVerdict::kBlockedLedge:
    case zelda3::FlightLandingVerdict::kOutOfBounds:
    default:
      return theme.error;
  }
}

}  // namespace

void FlightPathOverlay::SyncWithProject(const project::YazeProject* project) {
  std::string resolved;
  if (project != nullptr && project->project_opened()) {
    resolved = project->OverworldFlightPathsPath();
  }
  if (resolved == bound_project_path_ && loaded_) {
    return;
  }
  bound_project_path_ = resolved;
  if (resolved.empty()) {
    if (!loaded_) {
      loaded_path_.clear();
      status_message_ =
          "No [files] overworld_flight_paths configured; specify a path or "
          "create spots.";
      status_is_error_ = false;
    }
    return;
  }
  (void)LoadFromFile(std::filesystem::path(resolved));
}

absl::Status FlightPathOverlay::LoadFromFile(
    const std::filesystem::path& path) {
  loaded_path_ = path.string();
  loaded_bytes_.reset();
  CancelDrag();

  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    loaded_ = true;
    dirty_ = false;
    data_ = zelda3::OverworldFlightPathData{};
    selected_spot_index_ = -1;
    selected_leg_index_ = -1;
    status_message_ = absl::StrFormat(
        "%s does not exist yet; add spots and Save JSON to create it.",
        loaded_path_);
    status_is_error_ = false;
    return absl::OkStatus();
  }

  std::ifstream in(path, std::ios::binary);
  if (!in) {
    status_message_ =
        absl::StrFormat("Could not open flight path file: %s", loaded_path_);
    status_is_error_ = true;
    loaded_ = true;
    return absl::NotFoundError(status_message_);
  }
  const std::string raw_bytes((std::istreambuf_iterator<char>(in)), {});
  auto parsed = zelda3::ParseFlightPathsJson(raw_bytes);
  if (!parsed.ok()) {
    status_message_ = std::string(parsed.status().message());
    status_is_error_ = true;
    loaded_ = true;
    return parsed.status();
  }

  data_ = std::move(*parsed);
  loaded_bytes_ = raw_bytes;
  loaded_ = true;
  dirty_ = false;
  selected_spot_index_ = data_.spots.empty() ? -1 : 0;
  selected_leg_index_ = -1;
  status_message_ = absl::StrFormat("Loaded %zu flight spot(s) from %s",
                                    data_.spots.size(), loaded_path_);
  status_is_error_ = false;
  return absl::OkStatus();
}

absl::Status FlightPathOverlay::Reload() {
  if (loaded_path_.empty()) {
    status_message_ = "No flight path file selected.";
    status_is_error_ = true;
    return absl::FailedPreconditionError(status_message_);
  }
  return LoadFromFile(std::filesystem::path(loaded_path_));
}

absl::Status FlightPathOverlay::SaveToFile() {
  if (loaded_path_.empty()) {
    status_message_ = "Set a target JSON file path before saving.";
    status_is_error_ = true;
    return absl::FailedPreconditionError(status_message_);
  }
  return SaveToPath(std::filesystem::path(loaded_path_));
}

absl::Status FlightPathOverlay::SaveToPath(const std::filesystem::path& path) {
  ReindexSpots();
  auto serialized = zelda3::SerializeFlightPathsJson(data_);
  if (!serialized.ok()) {
    status_message_ = std::string(serialized.status().message());
    status_is_error_ = true;
    return serialized.status();
  }
  const absl::Status write_status = zelda3::SaveFlightPathsToFile(path, data_);
  if (!write_status.ok()) {
    status_message_ = std::string(write_status.message());
    status_is_error_ = true;
    return write_status;
  }
  loaded_path_ = path.string();
  loaded_bytes_ = *serialized;
  loaded_ = true;
  dirty_ = false;
  status_message_ = absl::StrFormat("Saved %zu flight spot(s) to %s",
                                    data_.spots.size(), loaded_path_);
  status_is_error_ = false;
  return absl::OkStatus();
}

void FlightPathOverlay::SetData(zelda3::OverworldFlightPathData data,
                                std::string path, bool mark_dirty) {
  data_ = std::move(data);
  ReindexSpots();
  if (!path.empty()) {
    loaded_path_ = std::move(path);
  }
  loaded_ = true;
  dirty_ = mark_dirty;
  selected_spot_index_ = data_.spots.empty() ? -1 : 0;
  selected_leg_index_ = -1;
  CancelDrag();
}

void FlightPathOverlay::Reset() {
  CancelDrag();
  loaded_ = false;
  dirty_ = false;
  bound_project_path_.clear();
  loaded_path_.clear();
  loaded_bytes_.reset();
  status_message_.clear();
  status_is_error_ = false;
  data_ = zelda3::OverworldFlightPathData{};
  selected_spot_index_ = -1;
  selected_leg_index_ = -1;
}

void FlightPathOverlay::set_selected_spot_index(int index) {
  if (index < 0 || index >= static_cast<int>(data_.spots.size())) {
    selected_spot_index_ = -1;
  } else {
    selected_spot_index_ = index;
  }
  selected_leg_index_ = -1;
}

zelda3::FlightPathSpot* FlightPathOverlay::SelectedSpot() {
  if (selected_spot_index_ < 0 ||
      selected_spot_index_ >= static_cast<int>(data_.spots.size())) {
    return nullptr;
  }
  return &data_.spots[static_cast<size_t>(selected_spot_index_)];
}

const zelda3::FlightPathSpot* FlightPathOverlay::SelectedSpot() const {
  if (selected_spot_index_ < 0 ||
      selected_spot_index_ >= static_cast<int>(data_.spots.size())) {
    return nullptr;
  }
  return &data_.spots[static_cast<size_t>(selected_spot_index_)];
}

void FlightPathOverlay::ReindexSpots() {
  for (size_t i = 0; i < data_.spots.size(); ++i) {
    data_.spots[i].index = static_cast<int>(i);
    if (static_cast<int>(data_.spots[i].legs.size()) != data_.legs_per_spot) {
      data_.spots[i].legs.resize(static_cast<size_t>(data_.legs_per_spot));
    }
  }
  if (data_.spots.empty()) {
    selected_spot_index_ = -1;
  } else if (selected_spot_index_ >= static_cast<int>(data_.spots.size())) {
    selected_spot_index_ = static_cast<int>(data_.spots.size()) - 1;
  }
}

int FlightPathOverlay::AddSpot(uint8_t parent_map, int home_x, int home_y,
                               std::string name) {
  if (static_cast<int>(data_.spots.size()) >= zelda3::kMaxFlightPathSpots) {
    status_message_ = absl::StrFormat("Maximum %d flight spots reached.",
                                      zelda3::kMaxFlightPathSpots);
    status_is_error_ = true;
    return -1;
  }
  const int new_index = static_cast<int>(data_.spots.size());
  zelda3::FlightPathSpot spot;
  spot.index = new_index;
  spot.name = name.empty() ? absl::StrFormat("Flight Spot %d", new_index)
                           : std::move(name);
  spot.parent_map = std::min<uint8_t>(parent_map, zelda3::kMaxFlightPathMapId);
  spot.sram_low = zelda3::FindNextAvailableSramLow(data_);
  spot.home_x = std::clamp(home_x, 0, zelda3::kMaxFlightPathCoord);
  spot.home_y = std::clamp(home_y, 0, zelda3::kMaxFlightPathCoord);
  spot.legs.assign(
      static_cast<size_t>(data_.legs_per_spot),
      zelda3::FlightPathLeg{
          .x_speed = 16, .y_speed = 0, .timer = 48, .drag_dir = 3});
  data_.spots.push_back(std::move(spot));
  selected_spot_index_ = new_index;
  selected_leg_index_ = -1;
  loaded_ = true;
  dirty_ = true;
  status_is_error_ = false;
  status_message_ = absl::StrFormat("Added spot #%d.", new_index);
  return new_index;
}

int FlightPathOverlay::DuplicateSpot(int spot_index) {
  if (spot_index < 0 || spot_index >= static_cast<int>(data_.spots.size()) ||
      static_cast<int>(data_.spots.size()) >= zelda3::kMaxFlightPathSpots) {
    return -1;
  }
  zelda3::FlightPathSpot copy = data_.spots[static_cast<size_t>(spot_index)];
  copy.index = static_cast<int>(data_.spots.size());
  copy.name = copy.name + " Copy";
  copy.sram_low = zelda3::FindNextAvailableSramLow(data_, copy.sram_low);
  copy.home_x = std::clamp(copy.home_x + 32, 0, zelda3::kMaxFlightPathCoord);
  data_.spots.push_back(std::move(copy));
  selected_spot_index_ = static_cast<int>(data_.spots.size()) - 1;
  selected_leg_index_ = -1;
  dirty_ = true;
  status_is_error_ = false;
  status_message_ = absl::StrFormat("Duplicated spot #%d.", spot_index);
  return selected_spot_index_;
}

bool FlightPathOverlay::RemoveSpot(int spot_index) {
  if (spot_index < 0 || spot_index >= static_cast<int>(data_.spots.size())) {
    return false;
  }
  data_.spots.erase(data_.spots.begin() + spot_index);
  ReindexSpots();
  CancelDrag();
  dirty_ = true;
  status_is_error_ = false;
  status_message_ = absl::StrFormat("Removed spot #%d.", spot_index);
  return true;
}

ImVec2 FlightPathOverlay::WorldToScreen(const gui::CanvasRuntime& rt,
                                        const OverworldCanvasLayout& layout,
                                        int world, int wx, int wy) {
  const ImVec2 block_origin = layout.BlockOrigin(world);
  return ImVec2(
      rt.canvas_p0.x + rt.scrolling.x + (block_origin.x + wx) * rt.scale,
      rt.canvas_p0.y + rt.scrolling.y + (block_origin.y + wy) * rt.scale);
}

zelda3::FlightPoint FlightPathOverlay::ScreenToWorld(
    const gui::CanvasRuntime& rt, const OverworldCanvasLayout& layout,
    int world, ImVec2 screen_pos, bool snap_16px) {
  const ImVec2 block_origin = layout.BlockOrigin(world);
  const float scale = rt.scale > 0.0f ? rt.scale : 1.0f;
  const float wx =
      (screen_pos.x - rt.canvas_p0.x - rt.scrolling.x) / scale - block_origin.x;
  const float wy =
      (screen_pos.y - rt.canvas_p0.y - rt.scrolling.y) / scale - block_origin.y;
  int ix = static_cast<int>(std::llround(wx));
  int iy = static_cast<int>(std::llround(wy));
  if (snap_16px) {
    ix = static_cast<int>(std::llround(wx / 16.0f)) * 16;
    iy = static_cast<int>(std::llround(wy / 16.0f)) * 16;
  }
  ix = std::clamp(ix, 0, zelda3::kMaxFlightPathCoord);
  iy = std::clamp(iy, 0, zelda3::kMaxFlightPathCoord);
  return zelda3::FlightPoint{ix, iy};
}

bool FlightPathOverlay::ApplyHandlePosition(
    const HandleRef& handle, const zelda3::FlightPoint& world_pos,
    const zelda3::Overworld& overworld) {
  if (!handle.active() || handle.spot_index < 0 ||
      handle.spot_index >= static_cast<int>(data_.spots.size())) {
    return false;
  }
  auto& spot = data_.spots[static_cast<size_t>(handle.spot_index)];
  const int clamped_x = std::clamp(world_pos.x, 0, zelda3::kMaxFlightPathCoord);
  const int clamped_y = std::clamp(world_pos.y, 0, zelda3::kMaxFlightPathCoord);

  if (handle.kind == HandleKind::kHome) {
    if (spot.home_x == clamped_x && spot.home_y == clamped_y) {
      return false;
    }
    const int spot_world = zelda3::WorldForOverworldMap(spot.parent_map);
    spot.home_x = clamped_x;
    spot.home_y = clamped_y;
    const int phys_map = spot_world * zelda3::kNumMapsPerWorld +
                         (clamped_y / 512) * 8 + (clamped_x / 512);
    if (const auto* map = overworld.overworld_map(phys_map); map != nullptr) {
      spot.parent_map = static_cast<uint8_t>(map->parent());
    } else if (phys_map >= 0 && phys_map <= zelda3::kMaxFlightPathMapId) {
      spot.parent_map = static_cast<uint8_t>(phys_map);
    }
    dirty_ = true;
    return true;
  }

  if (handle.kind == HandleKind::kWaypoint) {
    const zelda3::FlightTrajectory traj =
        zelda3::SimulateFlightTrajectory(spot);
    if (handle.leg_index < 0 ||
        handle.leg_index >= static_cast<int>(spot.legs.size()) ||
        static_cast<size_t>(handle.leg_index + 1) >= traj.waypoints.size()) {
      return false;
    }
    std::vector<zelda3::FlightPoint> updated_waypoints;
    updated_waypoints.reserve(spot.legs.size());
    for (size_t k = 0; k < spot.legs.size(); ++k) {
      updated_waypoints.push_back(traj.waypoints[k + 1]);
    }
    if (updated_waypoints[static_cast<size_t>(handle.leg_index)].x ==
            clamped_x &&
        updated_waypoints[static_cast<size_t>(handle.leg_index)].y ==
            clamped_y) {
      return false;
    }
    updated_waypoints[static_cast<size_t>(handle.leg_index)] =
        zelda3::FlightPoint{clamped_x, clamped_y};
    spot.legs = zelda3::FitLegsToWaypoints(
        spot.home_x, spot.home_y, updated_waypoints, data_.legs_per_spot);
    dirty_ = true;
    return true;
  }

  return false;
}

bool FlightPathOverlay::DrawAndInteract(const gui::CanvasRuntime& rt,
                                        const OverworldCanvasLayout& layout,
                                        int current_world,
                                        const zelda3::Overworld& overworld,
                                        bool allow_interaction) {
  if (!visible_ || rt.draw_list == nullptr || data_.spots.empty()) {
    CancelDrag();
    return false;
  }

  const auto& theme = gui::ThemeManager::Get().GetCurrentTheme();
  const ImVec2 mouse_pos = ImGui::GetIO().MousePos;
  const bool shift_held = ImGui::GetIO().KeyShift;
  const float hit_radius_sq = kHandleHitRadiusPx * kHandleHitRadiusPx;

  // 1. Resolve hover hit-testing when not currently dragging.
  if (!drag_.active()) {
    hovered_ = {};
    if (allow_interaction && rt.hovered) {
      float best_dist_sq = hit_radius_sq + 1.0f;
      int best_priority = -1;
      for (int i = 0; i < static_cast<int>(data_.spots.size()); ++i) {
        const auto& spot = data_.spots[static_cast<size_t>(i)];
        const int spot_world = zelda3::WorldForOverworldMap(spot.parent_map);
        if (!layout.IsUnified() && spot_world != current_world) {
          continue;
        }
        const auto traj = zelda3::SimulateFlightTrajectory(spot);
        const int spot_priority = (i == selected_spot_index_) ? 2 : 0;

        // Check leg endpoints first (including landing), then home handle.
        for (int k = 0; k < static_cast<int>(spot.legs.size()); ++k) {
          const auto& wp = traj.waypoints[static_cast<size_t>(k + 1)];
          const ImVec2 sp = WorldToScreen(rt, layout, spot_world, wp.x, wp.y);
          const float d2 = DistanceSq(mouse_pos, sp);
          const int prio = spot_priority + 1;
          if (d2 <= hit_radius_sq &&
              (prio > best_priority ||
               (prio == best_priority && d2 < best_dist_sq))) {
            best_priority = prio;
            best_dist_sq = d2;
            hovered_ = HandleRef{HandleKind::kWaypoint, i, k};
          }
        }
        const ImVec2 home_sp =
            WorldToScreen(rt, layout, spot_world, spot.home_x, spot.home_y);
        const float home_d2 = DistanceSq(mouse_pos, home_sp);
        if (home_d2 <= hit_radius_sq &&
            (spot_priority > best_priority ||
             (spot_priority == best_priority && home_d2 < best_dist_sq))) {
          best_priority = spot_priority;
          best_dist_sq = home_d2;
          hovered_ = HandleRef{HandleKind::kHome, i, -1};
        }
      }
    }
  }

  // 2. Process interactive handle drag.
  if (allow_interaction) {
    if (!drag_.active() && hovered_.active() &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      drag_ = hovered_;
      selected_spot_index_ = drag_.spot_index;
      selected_leg_index_ = drag_.leg_index;
    }

    if (drag_.active()) {
      if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (drag_.spot_index >= 0 &&
            drag_.spot_index < static_cast<int>(data_.spots.size())) {
          const int spot_world = zelda3::WorldForOverworldMap(
              data_.spots[static_cast<size_t>(drag_.spot_index)].parent_map);
          const bool snap = snap_to_tile_ && !shift_held;
          const zelda3::FlightPoint world_pt =
              ScreenToWorld(rt, layout, spot_world, mouse_pos, snap);
          ApplyHandlePosition(drag_, world_pt, overworld);
        }
      } else {
        drag_ = {};
      }
    }
  } else if (drag_.active()) {
    drag_ = {};
  }

  // 3. Draw every visible spot's trajectory, handles, and landing badge.
  ImDrawList* dl = rt.draw_list;
  const ImU32 bg_badge = ColorToU32(theme.surface, 0.88f);
  const ImU32 border_dark = ColorToU32(theme.background, 0.95f);
  const ImU32 text_col = ColorToU32(theme.text_primary, 1.0f);

  std::string active_tooltip;
  for (int i = 0; i < static_cast<int>(data_.spots.size()); ++i) {
    const auto& spot = data_.spots[static_cast<size_t>(i)];
    const int spot_world = zelda3::WorldForOverworldMap(spot.parent_map);
    if (!layout.IsUnified() && spot_world != current_world) {
      continue;
    }
    const bool is_selected = (i == selected_spot_index_);
    const auto traj = zelda3::SimulateFlightTrajectory(spot);
    const auto landing = zelda3::ValidateLandingTile(
        overworld, traj.landing.x, traj.landing.y, spot_world);

    std::vector<ImVec2> screen_pts;
    screen_pts.reserve(traj.waypoints.size());
    for (const auto& pt : traj.waypoints) {
      screen_pts.push_back(WorldToScreen(rt, layout, spot_world, pt.x, pt.y));
    }

    const gui::Color line_base = is_selected ? theme.accent : theme.info;
    const ImU32 line_col = ColorToU32(line_base, is_selected ? 0.95f : 0.75f);
    const float line_thickness = is_selected ? 3.0f : 2.0f;

    // Draw leg polylines with shadows, arrowheads, and leg numbers.
    for (size_t k = 0; k + 1 < screen_pts.size(); ++k) {
      const ImVec2 a = screen_pts[k];
      const ImVec2 b = screen_pts[k + 1];
      dl->AddLine(a, b, border_dark, line_thickness + 2.0f);
      dl->AddLine(a, b, line_col, line_thickness);
      DrawArrowHead(dl, a, b, line_col, is_selected ? 8.0f : 6.0f);
      if (rt.scale >= kLabelMinScale) {
        const ImVec2 mid((a.x + b.x) * 0.5f + 4.0f, (a.y + b.y) * 0.5f - 8.0f);
        DrawOutlinedBadgeText(dl, mid, absl::StrFormat("L%zu", k + 1), text_col,
                              bg_badge, line_col);
      }
    }

    // Draw home marker (diamond handle).
    const ImVec2 home_sp = screen_pts.front();
    const bool home_active =
        (drag_.kind == HandleKind::kHome && drag_.spot_index == i) ||
        (hovered_.kind == HandleKind::kHome && hovered_.spot_index == i);
    const float r_home = (is_selected || home_active) ? 8.0f : 6.0f;
    const ImU32 home_fill =
        ColorToU32(home_active ? theme.text_highlight : theme.accent, 0.95f);
    const ImVec2 d_top(home_sp.x, home_sp.y - r_home);
    const ImVec2 d_right(home_sp.x + r_home, home_sp.y);
    const ImVec2 d_bot(home_sp.x, home_sp.y + r_home);
    const ImVec2 d_left(home_sp.x - r_home, home_sp.y);
    dl->AddQuadFilled(d_top, d_right, d_bot, d_left, home_fill);
    dl->AddQuad(d_top, d_right, d_bot, d_left, border_dark, 2.0f);

    if (rt.scale >= kLabelMinScale) {
      const std::string home_label =
          absl::StrFormat("#%d %s", spot.index, spot.name);
      DrawOutlinedBadgeText(dl,
                            ImVec2(home_sp.x + r_home + 4.0f, home_sp.y - 9.0f),
                            home_label, text_col, bg_badge, home_fill);
    }

    if (home_active) {
      active_tooltip = absl::StrFormat(
          "Flight Spot #%d: %s (Home)\nMap 0x%02X | World (%d, %d) | Tile (%d, "
          "%d)\n"
          "Drag to relocate home (hold Shift for 1px precision)",
          spot.index, spot.name, spot.parent_map, spot.home_x, spot.home_y,
          spot.home_x / 16, spot.home_y / 16);
    }

    // Draw intermediate leg endpoint handles & final landing badge.
    for (int k = 0; k < static_cast<int>(spot.legs.size()); ++k) {
      const bool is_landing = (k + 1 == static_cast<int>(spot.legs.size()));
      const ImVec2 sp = screen_pts[static_cast<size_t>(k + 1)];
      const bool wp_active =
          (drag_.kind == HandleKind::kWaypoint && drag_.spot_index == i &&
           drag_.leg_index == k) ||
          (hovered_.kind == HandleKind::kWaypoint && hovered_.spot_index == i &&
           hovered_.leg_index == k);

      if (is_landing) {
        const gui::Color land_color =
            LandingColorForVerdict(theme, landing.verdict);
        const ImU32 land_u32 = ColorToU32(land_color, 0.95f);
        const float r_land = (is_selected || wp_active) ? 9.0f : 7.0f;
        dl->AddCircleFilled(sp, r_land, land_u32);
        dl->AddCircle(sp, r_land + 1.5f, border_dark, 0, 2.0f);
        if (wp_active) {
          dl->AddCircle(sp, r_land + 4.0f, land_u32, 0, 2.0f);
        }
        if (rt.scale >= kLabelMinScale) {
          const std::string badge =
              landing.IsSafeLanding()
                  ? absl::StrFormat("Land #%d OK", spot.index)
                  : absl::StrFormat("Land #%d !", spot.index);
          DrawOutlinedBadgeText(dl, ImVec2(sp.x + r_land + 4.0f, sp.y - 9.0f),
                                badge, text_col, bg_badge, land_u32);
        }
        if (wp_active) {
          active_tooltip = absl::StrFormat(
              "Flight Spot #%d Landing (Leg %d end)\nWorld (%d, %d) | Delta "
              "(%+d, %+d) | %d frames\n"
              "%s\nDrag to re-fit leg speeds/timers (hold Shift for 1px)",
              spot.index, k + 1, traj.landing.x, traj.landing.y, traj.total_dx,
              traj.total_dy, traj.total_frames, landing.summary);
        }
      } else {
        const float r_wp = (is_selected || wp_active) ? 6.0f : 4.5f;
        const ImU32 wp_fill =
            ColorToU32(wp_active ? theme.text_highlight : theme.primary, 0.95f);
        dl->AddCircleFilled(sp, r_wp, wp_fill);
        dl->AddCircle(sp, r_wp + 1.0f, border_dark, 0, 1.5f);
        if (wp_active) {
          const auto& leg = spot.legs[static_cast<size_t>(k)];
          const auto& trace = traj.leg_traces[static_cast<size_t>(k)];
          active_tooltip = absl::StrFormat(
              "Spot #%d Leg %d End\nWorld (%d, %d) | Speed (%d, %d) | Timer %u "
              "| Dir %s\n"
              "Drag to re-fit legs (hold Shift for 1px)",
              spot.index, k + 1, trace.end.x, trace.end.y,
              static_cast<int>(leg.x_speed), static_cast<int>(leg.y_speed),
              leg.timer, zelda3::FlightDragDirectionName(leg.drag_dir));
        }
      }
    }
  }

  if (!active_tooltip.empty()) {
    ImGui::SetTooltip("%s", active_tooltip.c_str());
  }

  return IsCapturingPointer();
}

absl::Status FlightPathOverlay::AlignAnchorSpritesForSpot(
    zelda3::Overworld& overworld, Rom* rom, UndoManager* undo_manager,
    const zelda3::FlightPathSpot& spot,
    const std::function<void(zelda3::Sprite*)>& notify, uint8_t sprite_id) {
  if (!overworld.is_loaded() || rom == nullptr) {
    return absl::FailedPreconditionError(
        "Load a ROM and Overworld before aligning anchor sprites");
  }
  const auto report =
      zelda3::InspectFlightPathAnchorSprites(overworld, spot, sprite_id);
  const ImVec2 target_pos(static_cast<float>(report.target_x),
                          static_cast<float>(report.target_y));

  for (int phase : {1, 2}) {
    const auto& match = (phase == 1) ? report.phase1 : report.phase2;
    if (match.exact_aligned) {
      continue;
    }
    const auto allowed = overworld.PreflightLayoutOperation(
        zelda3::OverworldLayoutDomain::kSprites,
        zelda3::OverworldLayoutOperation::kMutateModel,
        report.expected_parent_map, phase);
    if (!allowed.ok()) {
      return allowed;
    }
    if (rom::IsNativeSpecialOverworldLayout(rom->InspectLyraLayout())) {
      const auto writable = rom->CheckLayoutSaveable();
      if (!writable.ok()) {
        return writable;
      }
    }

    auto* records = overworld.mutable_sprites(phase);
    if (records == nullptr) {
      return absl::InternalError("Sprite phase table unavailable");
    }

    if (match.present && match.sprite_index >= 0 &&
        match.sprite_index < static_cast<int>(records->size())) {
      const size_t row = static_cast<size_t>(match.sprite_index);
      const zelda3::Sprite before = (*records)[row];
      auto built = BuildOverworldSpriteForInsertion(
          overworld.overworld_maps(), target_pos, report.physical_map_id,
          before.id());
      if (!built.ok()) {
        return built.status();
      }
      if (built->map_id() != before.map_id() ||
          ((built->ny() & 0x3F) | before.overworld_y_flags()) == 0xFF) {
        return absl::InvalidArgumentError(
            "Target home coordinate is outside the sprite's parent area");
      }
      zelda3::Sprite after = before;
      after.set_x(built->x());
      after.set_y(built->y());
      after.UpdateCoordinates(built->x(), built->y());
      after.SetOverworldArea(static_cast<uint8_t>(built->map_id()), built->nx(),
                             built->ny());
      (*records)[row] = after;
      if (undo_manager != nullptr) {
        undo_manager->Push(
            std::make_unique<OverworldRecordEditAction<zelda3::Sprite>>(
                before, after,
                MakeOverworldSpriteRestore(overworld, phase, row,
                                           before.placement_id(), notify),
                absl::StrFormat("Align flight anchor sprite (P%d)", phase)));
      }
      if (notify) {
        notify(&(*records)[row]);
      }
    } else {
      auto inserted = InsertSprite(&overworld, target_pos,
                                   report.physical_map_id, phase, sprite_id);
      if (!inserted.ok()) {
        return inserted.status();
      }
      const size_t row = static_cast<size_t>(*inserted - records->data());
      const zelda3::Sprite after = **inserted;
      zelda3::Sprite before = after;
      before.set_deleted(true);
      if (undo_manager != nullptr) {
        undo_manager->Push(
            std::make_unique<OverworldRecordEditAction<zelda3::Sprite>>(
                before, after,
                MakeOverworldSpriteRestore(overworld, phase, row,
                                           after.placement_id(), notify),
                absl::StrFormat("Insert flight anchor sprite (P%d)", phase)));
      }
      if (notify) {
        notify(*inserted);
      }
    }
  }
  return absl::OkStatus();
}

}  // namespace yaze::editor
