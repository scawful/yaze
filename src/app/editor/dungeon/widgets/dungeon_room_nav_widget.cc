#include "app/editor/dungeon/widgets/dungeon_room_nav_widget.h"

#include <charconv>
#include <cstring>
#include <string>

#include "app/gui/core/font_roles.h"
#include "app/gui/core/style_guard.h"
#include "imgui/imgui.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/resource_labels.h"

namespace yaze::editor {

namespace {

constexpr int kRoomMatrixCols = 16;
std::optional<int> RoomIfValid(int candidate, int room_count) {
  if (candidate < 0 || candidate >= room_count) {
    return std::nullopt;
  }
  return candidate;
}

std::string MakeDisabledReason(int room_id, DungeonRoomNavWidget::Direction dir,
                               int room_count) {
  if (room_id < 0 || room_id >= room_count) {
    return "Room ID out of range";
  }
  switch (dir) {
    case DungeonRoomNavWidget::Direction::West:
      return "No room to the West (column 0 grid edge)";
    case DungeonRoomNavWidget::Direction::North:
      return "No room to the North (row 0 grid edge)";
    case DungeonRoomNavWidget::Direction::South:
      return "No room to the South (bottom grid edge)";
    case DungeonRoomNavWidget::Direction::East: {
      const int col = room_id % kRoomMatrixCols;
      if (col >= kRoomMatrixCols - 1) {
        return "No room to the East (column 15 grid edge)";
      }
      return "No room to the East (end of room table)";
    }
  }
  return "";
}

std::string MakeTooltip(int room_id, const std::optional<int>& target,
                        DungeonRoomNavWidget::Direction dir, int room_count) {
  if (!target.has_value()) {
    return MakeDisabledReason(room_id, dir, room_count);
  }
  const char* direction = "";
  switch (dir) {
    case DungeonRoomNavWidget::Direction::West:
      direction = "West";
      break;
    case DungeonRoomNavWidget::Direction::North:
      direction = "North";
      break;
    case DungeonRoomNavWidget::Direction::South:
      direction = "South";
      break;
    case DungeonRoomNavWidget::Direction::East:
      direction = "East";
      break;
  }
  const auto label = zelda3::GetRoomLabel(*target);
  char buf[192];
  snprintf(buf, sizeof(buf),
           "Room grid %s: [%03X] %s\nGrid position does not confirm a door "
           "connection.",
           direction, *target, label.c_str());
  return buf;
}

bool ArrowButtonWithTooltip(const char* id, ImGuiDir dir,
                            const std::optional<int>& target,
                            const std::string& tooltip,
                            const std::function<void(int)>& on_navigate) {
  const bool enabled = target.has_value();
  bool pressed = false;
  {
    gui::DisabledScope disabled(!enabled);
    pressed = ImGui::ArrowButton(id, dir);
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) &&
      !tooltip.empty()) {
    ImGui::SetTooltip("%s", tooltip.c_str());
  }
  if (pressed && enabled && on_navigate) {
    on_navigate(*target);
    return true;
  }
  return false;
}

}  // namespace

DungeonRoomNavWidget::Neighbors DungeonRoomNavWidget::GetNeighbors(
    int room_id, int room_count) {
  if (room_id < 0 || room_id >= room_count) {
    return {};
  }

  const int col = room_id % kRoomMatrixCols;
  const int row = room_id / kRoomMatrixCols;
  const int rows = (room_count + kRoomMatrixCols - 1) / kRoomMatrixCols;

  // Note: the matrix may have empty slots in the final row; RoomIfValid handles it.
  Neighbors out;
  out.west = RoomIfValid(col > 0 ? room_id - 1 : -1, room_count);
  out.east =
      RoomIfValid(col < (kRoomMatrixCols - 1) ? room_id + 1 : -1, room_count);
  out.north = RoomIfValid(row > 0 ? room_id - kRoomMatrixCols : -1, room_count);
  out.south = RoomIfValid(row < (rows - 1) ? room_id + kRoomMatrixCols : -1,
                          room_count);
  return out;
}

std::string DungeonRoomNavWidget::GetDirectionTooltip(int room_id,
                                                      Direction dir,
                                                      int room_count) {
  const Neighbors n = GetNeighbors(room_id, room_count);
  std::optional<int> target;
  switch (dir) {
    case Direction::West:
      target = n.west;
      break;
    case Direction::North:
      target = n.north;
      break;
    case Direction::South:
      target = n.south;
      break;
    case Direction::East:
      target = n.east;
      break;
  }
  return MakeTooltip(room_id, target, dir, room_count);
}

bool DungeonRoomNavWidget::Draw(const char* id, int room_id,
                                const std::function<void(int)>& on_navigate,
                                int room_count) {
  gui::IdScope nav_scope(id);

  char room_text[9];
  snprintf(room_text, sizeof(room_text), "%03X", room_id);
  bool submitted = false;
  {
    gui::ScopedTabularFont tabular_font;
    ImGui::SetNextItemWidth(ImGui::CalcTextSize("00000").x +
                            ImGui::GetStyle().FramePadding.x * 2.0f);
    submitted = ImGui::InputText("##RoomId", room_text, sizeof(room_text),
                                 ImGuiInputTextFlags_CharsHexadecimal |
                                     ImGuiInputTextFlags_EnterReturnsTrue);
  }
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip("Room ID (hexadecimal, 000-%03X). Press Enter to open.",
                      room_count - 1);
  }
  bool navigated = false;
  if (submitted && on_navigate) {
    int requested_room = -1;
    const auto parsed = std::from_chars(
        room_text, room_text + std::strlen(room_text), requested_room, 16);
    if (parsed.ec == std::errc{} &&
        parsed.ptr == room_text + std::strlen(room_text) &&
        requested_room != room_id && RoomIfValid(requested_room, room_count)) {
      on_navigate(requested_room);
      navigated = true;
    }
  }
  ImGui::SameLine();

  const Neighbors n = GetNeighbors(room_id, room_count);
  const std::string tip_w =
      MakeTooltip(room_id, n.west, Direction::West, room_count);
  const std::string tip_n =
      MakeTooltip(room_id, n.north, Direction::North, room_count);
  const std::string tip_s =
      MakeTooltip(room_id, n.south, Direction::South, room_count);
  const std::string tip_e =
      MakeTooltip(room_id, n.east, Direction::East, room_count);

  navigated |=
      ArrowButtonWithTooltip("West", ImGuiDir_Left, n.west, tip_w, on_navigate);
  ImGui::SameLine();
  navigated |=
      ArrowButtonWithTooltip("North", ImGuiDir_Up, n.north, tip_n, on_navigate);
  ImGui::SameLine();
  navigated |= ArrowButtonWithTooltip("South", ImGuiDir_Down, n.south, tip_s,
                                      on_navigate);
  ImGui::SameLine();
  navigated |= ArrowButtonWithTooltip("East", ImGuiDir_Right, n.east, tip_e,
                                      on_navigate);

  return navigated;
}

}  // namespace yaze::editor
