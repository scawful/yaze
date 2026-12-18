#include "cli/handlers/tools/dungeon_doctor_commands.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <queue>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "cli/handlers/tools/diagnostic_types.h"
#include "core/project.h"
#include "rom/page_tile16_admission.h"
#include "rom/rom.h"
#include "util/macro.h"
#include "zelda3/dungeon/chest_edit.h"
#include "zelda3/dungeon/dimension_service.h"
#include "zelda3/dungeon/door_position.h"
#include "zelda3/dungeon/dungeon_room_diagnostics.h"
#include "zelda3/dungeon/dungeon_room_layout.h"
#include "zelda3/dungeon/dungeon_validator.h"
#include "zelda3/dungeon/object_layer_semantics.h"
#include "zelda3/dungeon/project_wall_kit_resolver.h"
#include "zelda3/dungeon/room.h"
#include "zelda3/dungeon/room_layout.h"
#include "zelda3/dungeon/room_object.h"

namespace yaze::cli {

namespace {

// Room header pointer table location
constexpr uint32_t kRoomHeaderPointer = 0x882D;

struct RoomDiagnostic {
  int room_id = 0;
  bool header_valid = false;
  bool objects_valid = false;
  bool sprites_valid = false;
  int object_count = 0;
  int sprite_count = 0;
  int chest_count = 0;
  std::vector<DiagnosticFinding> findings;

  bool IsValid() const {
    return header_valid && objects_valid && sprites_valid;
  }

  std::string FormatJson() const {
    std::string findings_json = "[";
    for (size_t i = 0; i < findings.size(); ++i) {
      if (i > 0)
        findings_json += ",";
      findings_json += findings[i].FormatJson();
    }
    findings_json += "]";

    return absl::StrFormat(
        R"({"room_id":%d,"header_valid":%s,"objects_valid":%s,"sprites_valid":%s,)"
        R"("object_count":%d,"sprite_count":%d,"chest_count":%d,"findings":%s})",
        room_id, header_valid ? "true" : "false",
        objects_valid ? "true" : "false", sprites_valid ? "true" : "false",
        object_count, sprite_count, chest_count, findings_json);
  }
};

// Finding ids emitted by the wall and layout lints below, listed in JSON output.
constexpr const char* kWallLintRuleIds[] = {
    "stacked_wall_face",
    "closed_wall_rim_no_ceiling_fill",
    "closed_wall_rim_incomplete_ceiling_fill",
    "wall_corner_missing_arm",
    "prop_overlaps_wall",
    "floor_overlaps_wall_or_stair",
    "wall_overwrites_stair",
    "swim_stair_water_polarity",
    "water_bleeds_outside_basin",
    "diagonal_wall_unmasked_back",
    "diagonal_wall_missing_join_wall",
};

constexpr int kRoomTile8Extent = 64;
constexpr int kRoomGridCells = kRoomTile8Extent * kRoomTile8Extent;

bool IsHorizontalWallFaceId(int16_t id) {
  return id == 0x001 || id == 0x002 || id == 0x003 || id == 0x004;
}

bool IsVerticalWallFaceId(int16_t id) {
  return id == 0x061 || id == 0x062 || id == 0x063 || id == 0x064;
}

bool IsWallCornerId(int16_t id) {
  return id >= 0x100 && id <= 0x11B;
}

bool IsWallRimObjectId(int16_t id) {
  return IsHorizontalWallFaceId(id) || IsVerticalWallFaceId(id) ||
         IsWallCornerId(id);
}

bool IsCeilingFillObjectId(int16_t id) {
  return id == 0x000 || id == 0x060 || id == 0x0C0 || id == 0x0C2 ||
         (id >= 0x0A0 && id <= 0x0A3);
}

bool IsFloorFillObjectId(int16_t id) {
  if ((id >= 0x0C3 && id <= 0x0CA) || (id >= 0x0D7 && id <= 0x0E8) ||
      (id >= 0x0B0 && id <= 0x0B4) || (id >= 0x08B && id <= 0x08E)) {
    return true;
  }
  switch (id) {
    case 0x033:
    case 0x034:
    case 0x049:
    case 0x04A:
    case 0x070:
    case 0x071:
    case 0x095:
    case 0x0A4:
    case 0x0B7:
    case 0x0C1:
    case 0x0CF:
    case 0x0D0:
    case 0x0D1:
    case 0x0D2:
      return true;
    default:
      return false;
  }
}

struct MeasuredRoomObject {
  size_t stream_index = 0;
  int16_t id = 0;
  bool is_lower = false;
  int x1 = 0;
  int y1 = 0;
  int x2 = 0;
  int y2 = 0;
};

void FillGridRect(std::array<int, kRoomGridCells>& grid, int x1, int y1, int x2,
                  int y2, int value) {
  const int cx1 = std::max(0, x1);
  const int cy1 = std::max(0, y1);
  const int cx2 = std::min(kRoomTile8Extent, x2);
  const int cy2 = std::min(kRoomTile8Extent, y2);
  for (int y = cy1; y < cy2; ++y) {
    const int row = y * kRoomTile8Extent;
    for (int x = cx1; x < cx2; ++x) {
      grid[row + x] = value;
    }
  }
}

void FillDiagonalCeilingTriangle(std::array<int, kRoomGridCells>& grid,
                                 const zelda3::RoomObject& obj, int value) {
  const int side = (obj.size_ & 0x0F) + 4;
  for (int row = 0; row < side; ++row) {
    int first_col = 0;
    int last_col = side - row - 1;
    int y = obj.y_ + row;
    switch (obj.id_) {
      case 0x0A0:  // TopLeft ◤
        break;
      case 0x0A1:  // BottomLeft ◣
        last_col = row;
        break;
      case 0x0A2:  // TopRight ◥
        first_col = row;
        last_col = side - 1;
        break;
      case 0x0A3:  // BottomRight ◢
        first_col = row;
        last_col = side - 1;
        y = obj.y_ - row;
        break;
      default:
        return;
    }
    if (y < 0 || y >= kRoomTile8Extent) {
      continue;
    }
    const int x1 = std::max(0, obj.x_ + first_col);
    const int x2 = std::min(kRoomTile8Extent - 1, obj.x_ + last_col);
    const int row_offset = y * kRoomTile8Extent;
    for (int x = x1; x <= x2; ++x) {
      grid[row_offset + x] = value;
    }
  }
}

bool IsFreeStandingFloorPropId(int16_t id) {
  switch (id) {
    case 0x03D:  // Tall torches
    case 0x05E:  // Push block
    case 0x089:  // Block
    case 0x092:  // Blue pegs (vertical)
    case 0x093:  // Orange pegs (vertical)
    case 0x0BC:  // Fake pots
    case 0x11D:  // Statue
    case 0x11F:  // Star tile
    case 0x134:  // Block
    case 0xF99:  // Chest
    case 0xFAF:  // Pot
    case 0xFB1:  // Big chest
      return true;
    default:
      return false;
  }
}

bool IsSolidFloorStampId(int16_t id) {
  // 0x0C4 (Floor 1) and 0x0C7 (Floor 4 / checkered dais) are opaque floor
  // stamps. 0x0C6 is Layer 2 mask (intentionally placed on list 2 over walls
  // to reveal BG2), and 0x0C5 is sunken basin floor.
  return id == 0x0C4 || id == 0x0C7;
}

bool IsDiagonalWallId(int16_t id) {
  return id >= 0x009 && id <= 0x010;
}

bool IsDiagonalCeilingId(int16_t id) {
  return id >= 0x0A0 && id <= 0x0A3;
}

bool IsLayer1WaterId(int16_t id) {
  return id == 0x0C9 || id == 0x0D9;
}

bool IsWaterCoverageId(int16_t id) {
  return id == 0x0C8 || id == 0x0C9 || id == 0x0D9;
}

// Compute physical draw order rank (list 0 -> 1 -> 2, stream index within list)
// and physical BG plane (0 = BG1 for list 0 & 2, 1 = BG2 for list 1).
int PhysicalBgOf(const zelda3::RoomObject& obj) {
  return obj.GetLayerValue() == 1 ? 1 : 0;
}

uint64_t DrawOrderKey(const zelda3::RoomObject& obj, size_t stream_index) {
  return (static_cast<uint64_t>(obj.GetLayerValue()) << 32) |
         static_cast<uint64_t>(stream_index);
}

void CheckWallFaceAndCeilingLint(const zelda3::Room& room, int room_id,
                                 std::vector<DiagnosticFinding>* findings) {
  const auto& objects = room.GetTileObjects();
  const auto& dims = zelda3::DimensionService::Get();

  std::vector<MeasuredRoomObject> measured;
  measured.reserve(objects.size());
  for (size_t i = 0; i < objects.size(); ++i) {
    const auto& obj = objects[i];
    if (!zelda3::UsesRoomObjectStream(obj)) {
      continue;
    }
    const auto bounds = dims.GetHitTestBounds(obj);
    const int x = std::get<0>(bounds);
    const int y = std::get<1>(bounds);
    const int w = std::get<2>(bounds);
    const int h = std::get<3>(bounds);
    if (w <= 0 || h <= 0) {
      continue;
    }
    measured.push_back(MeasuredRoomObject{
        i, obj.id_, obj.layer_ == zelda3::RoomObject::LayerType::BG2, x, y,
        x + w, y + h});
  }

  // (a) Flag same-ID wall faces stacked perpendicular to their run axis.
  for (size_t i = 0; i < measured.size(); ++i) {
    const auto& a = measured[i];
    const bool a_horiz = IsHorizontalWallFaceId(a.id);
    const bool a_vert = IsVerticalWallFaceId(a.id);
    if (!a_horiz && !a_vert) {
      continue;
    }
    for (size_t j = i + 1; j < measured.size(); ++j) {
      const auto& b = measured[j];
      if (a.id != b.id || a.is_lower != b.is_lower) {
        continue;
      }
      const bool stacked =
          a_horiz
              ? (std::min(a.x2, b.x2) > std::max(a.x1, b.x1) && a.y1 != b.y1 &&
                 std::min(a.y2, b.y2) >= std::max(a.y1, b.y1))
              : (std::min(a.y2, b.y2) > std::max(a.y1, b.y1) && a.x1 != b.x1 &&
                 std::min(a.x2, b.x2) >= std::max(a.x1, b.x1));
      if (!stacked) {
        continue;
      }
      DiagnosticFinding finding;
      finding.id = "stacked_wall_face";
      finding.severity = DiagnosticSeverity::kWarning;
      finding.message = absl::StrFormat(
          "Room 0x%02X stacks wall-face object 0x%03X at (%d,%d) and (%d,%d) "
          "instead of filling with ceiling tiles",
          room_id, a.id & 0xFFF, a.x1, a.y1, b.x1, b.y1);
      finding.location = absl::StrFormat("Room 0x%02X", room_id);
      finding.suggested_action =
          "Replace stacked wall-face strips with 0x0C0 (Ceiling) plus "
          "0x000/0x060 ceiling remainders.";
      finding.fixable = false;
      finding.finding_key =
          absl::StrFormat("dungeon_doctor.stacked_wall_face.%03X.%zu.%zu",
                          room_id, a.stream_index, b.stream_index);
      finding.jump_target = JumpTarget{"dungeon", room_id, b.x1, b.y1};
      findings->push_back(std::move(finding));
    }
  }

  // Rasterize ceiling and floor coverage across layers.
  std::array<int, kRoomGridCells> ceiling_grid{};
  ceiling_grid.fill(0);
  std::array<int, kRoomGridCells> floor_grid{};
  floor_grid.fill(0);
  for (const auto& m : measured) {
    if (IsCeilingFillObjectId(m.id)) {
      FillGridRect(ceiling_grid, m.x1, m.y1, m.x2, m.y2, 1);
    } else if (IsFloorFillObjectId(m.id)) {
      FillGridRect(floor_grid, m.x1, m.y1, m.x2, m.y2, 1);
    }
  }

  // (b) Detect closed wall rims enclosing an interior void per plane.
  for (int plane = 0; plane < 2; ++plane) {
    const bool want_lower = (plane == 1);
    std::array<int, kRoomGridCells> rim_owner{};
    rim_owner.fill(-1);
    int rim_object_count = 0;
    int plane_wall_faces = 0;
    for (size_t idx = 0; idx < measured.size(); ++idx) {
      const auto& m = measured[idx];
      if (!IsWallRimObjectId(m.id)) {
        continue;
      }
      const bool on_plane =
          (m.is_lower == want_lower) || (want_lower && IsWallCornerId(m.id));
      if (!on_plane) {
        continue;
      }
      if (m.is_lower == want_lower && !IsWallCornerId(m.id)) {
        ++plane_wall_faces;
      }
      ++rim_object_count;
      FillGridRect(rim_owner, m.x1, m.y1, m.x2, m.y2, static_cast<int>(idx));
    }
    if (rim_object_count < 4 || plane_wall_faces == 0) {
      continue;
    }

    std::array<uint8_t, kRoomGridCells> visited{};
    visited.fill(0);
    std::queue<int> bfs;
    for (int y = 0; y < kRoomTile8Extent; ++y) {
      for (int x = 0; x < kRoomTile8Extent; ++x) {
        if (x != 0 && x != kRoomTile8Extent - 1 && y != 0 &&
            y != kRoomTile8Extent - 1) {
          continue;
        }
        const int cell = y * kRoomTile8Extent + x;
        if (rim_owner[cell] < 0 && !visited[cell]) {
          visited[cell] = 1;
          bfs.push(cell);
        }
      }
    }
    constexpr int kDx[4] = {1, -1, 0, 0};
    constexpr int kDy[4] = {0, 0, 1, -1};
    while (!bfs.empty()) {
      const int cur = bfs.front();
      bfs.pop();
      const int cx = cur % kRoomTile8Extent;
      const int cy = cur / kRoomTile8Extent;
      for (int d = 0; d < 4; ++d) {
        const int nx = cx + kDx[d];
        const int ny = cy + kDy[d];
        if (nx < 0 || nx >= kRoomTile8Extent || ny < 0 ||
            ny >= kRoomTile8Extent) {
          continue;
        }
        const int next = ny * kRoomTile8Extent + nx;
        if (rim_owner[next] < 0 && !visited[next]) {
          visited[next] = 1;
          bfs.push(next);
        }
      }
    }

    for (int start = 0; start < kRoomGridCells; ++start) {
      if (rim_owner[start] >= 0 || visited[start]) {
        continue;
      }
      std::vector<int> component;
      std::unordered_set<int> border_owners;
      int min_x = kRoomTile8Extent;
      int min_y = kRoomTile8Extent;
      visited[start] = 1;
      bfs.push(start);
      while (!bfs.empty()) {
        const int cur = bfs.front();
        bfs.pop();
        component.push_back(cur);
        const int cx = cur % kRoomTile8Extent;
        const int cy = cur / kRoomTile8Extent;
        min_x = std::min(min_x, cx);
        min_y = std::min(min_y, cy);
        for (int d = 0; d < 4; ++d) {
          const int nx = cx + kDx[d];
          const int ny = cy + kDy[d];
          if (nx < 0 || nx >= kRoomTile8Extent || ny < 0 ||
              ny >= kRoomTile8Extent) {
            continue;
          }
          const int next = ny * kRoomTile8Extent + nx;
          if (rim_owner[next] >= 0) {
            border_owners.insert(rim_owner[next]);
          } else if (!visited[next]) {
            visited[next] = 1;
            bfs.push(next);
          }
        }
      }

      if (component.size() < 4u || border_owners.size() < 4u) {
        continue;
      }

      std::array<uint8_t, kRoomGridCells> in_component{};
      in_component.fill(0);
      int ceiling_cells = 0;
      int floor_cells = 0;
      int covered_cells = 0;
      for (int cell : component) {
        in_component[cell] = 1;
        const bool has_ceiling = ceiling_grid[cell] != 0;
        const bool has_floor = floor_grid[cell] != 0;
        if (has_ceiling) {
          ++ceiling_cells;
        }
        if (has_floor) {
          ++floor_cells;
        }
        if (has_ceiling || has_floor) {
          ++covered_cells;
        }
      }

      bool has_gameplay = false;
      for (const auto& sprite : room.GetSprites()) {
        const int sx = std::clamp(static_cast<int>(sprite.x()) * 2, 0,
                                  kRoomTile8Extent - 1);
        const int sy = std::clamp(static_cast<int>(sprite.y()) * 2, 0,
                                  kRoomTile8Extent - 1);
        if (in_component[sy * kRoomTile8Extent + sx]) {
          has_gameplay = true;
          break;
        }
      }
      // Doors are 3 Tile8 deep inside a 4-deep rim, and stairs or door
      // objects often stop at the interior edge, so anything within two
      // Tile8 cells of the enclosed area marks it reachable.
      constexpr int kGameplayMarginTiles = 2;
      const auto touches_component = [&](int x1, int y1, int x2, int y2) {
        const int cx1 = std::max(0, x1 - kGameplayMarginTiles);
        const int cy1 = std::max(0, y1 - kGameplayMarginTiles);
        const int cx2 = std::min(kRoomTile8Extent, x2 + kGameplayMarginTiles);
        const int cy2 = std::min(kRoomTile8Extent, y2 + kGameplayMarginTiles);
        for (int y = cy1; y < cy2; ++y) {
          for (int x = cx1; x < cx2; ++x) {
            if (in_component[y * kRoomTile8Extent + x]) {
              return true;
            }
          }
        }
        return false;
      };
      if (!has_gameplay) {
        for (const auto& door : room.GetDoors()) {
          const auto [px, py, pw, ph] =
              zelda3::DoorPositionManager::GetDoorEditorBounds(
                  door.position, door.direction, door.type);
          if (touches_component(px / 8, py / 8, (px + pw + 7) / 8,
                                (py + ph + 7) / 8)) {
            has_gameplay = true;
            break;
          }
        }
      }
      if (!has_gameplay) {
        for (const auto& m : measured) {
          if (IsWallRimObjectId(m.id) || IsCeilingFillObjectId(m.id)) {
            continue;
          }
          if (touches_component(m.x1, m.y1, m.x2, m.y2)) {
            has_gameplay = true;
            break;
          }
        }
      }

      if (has_gameplay) {
        continue;
      }

      const int uncovered_cells =
          static_cast<int>(component.size()) - covered_cells;
      const char* plane_label = want_lower ? "BG2" : "BG1";
      if (covered_cells == 0) {
        DiagnosticFinding finding;
        finding.id = "closed_wall_rim_no_ceiling_fill";
        finding.severity = DiagnosticSeverity::kWarning;
        finding.message = absl::StrFormat(
            "Room 0x%02X has a closed %s wall rim enclosing %zu Tile8 cells "
            "near (%d,%d) with no ceiling or floor fill",
            room_id, plane_label, component.size(), min_x, min_y);
        finding.location = absl::StrFormat("Room 0x%02X", room_id);
        finding.suggested_action =
            "Fill non-playable enclosed wall interiors with 0x0C0 (Ceiling) "
            "and 0x000/0x060 ceiling remainders, or add floor objects.";
        finding.fixable = false;
        finding.finding_key = absl::StrFormat(
            "dungeon_doctor.closed_wall_rim_no_ceiling_fill.%03X.%d.%d.%d",
            room_id, plane, min_x, min_y);
        finding.jump_target = JumpTarget{"dungeon", room_id, min_x, min_y};
        findings->push_back(std::move(finding));
      } else if (ceiling_cells > 0 && floor_cells == 0 &&
                 uncovered_cells >= 4) {
        DiagnosticFinding finding;
        finding.id = "closed_wall_rim_incomplete_ceiling_fill";
        finding.severity = DiagnosticSeverity::kWarning;
        finding.message = absl::StrFormat(
            "Room 0x%02X %s closed wall rim near (%d,%d) leaves %d of %zu "
            "interior Tile8 cells uncovered by ceiling fill",
            room_id, plane_label, min_x, min_y, uncovered_cells,
            component.size());
        finding.location = absl::StrFormat("Room 0x%02X", room_id);
        finding.suggested_action =
            "Cover remaining interior cells inside the closed rim using "
            "0x000/0x060 (2x2 ceiling) or adjusted 0x0C0.";
        finding.fixable = false;
        finding.finding_key = absl::StrFormat(
            "dungeon_doctor.closed_wall_rim_incomplete_ceiling_fill."
            "%03X.%d.%d.%d",
            room_id, plane, min_x, min_y);
        finding.jump_target = JumpTarget{"dungeon", room_id, min_x, min_y};
        findings->push_back(std::move(finding));
      }
    }
  }
}

// The two sides of a 4x4 wall corner that a wall run must join. Families
// 0x100-0x103 (concave) and 0x104-0x10B (convex, two families) were measured
// against every vanilla ALTTP room: with walls, layout walls, doors, stairs,
// diagonals, wall columns and the room edge counted as joins, no vanilla
// corner lacks an arm.
// 0x10C-0x10F join other object families and are not checked.
const char* WallCornerArmSides(int16_t id) {
  switch (id) {
    case 0x100:
      return "SE";
    case 0x101:
      return "NE";
    case 0x102:
      return "SW";
    case 0x103:
      return "NW";
    case 0x104:
      return "NW";
    case 0x105:
      return "SW";
    case 0x106:
      return "NE";
    case 0x107:
      return "SE";
    case 0x108:
      return "SE";
    case 0x109:
      return "NE";
    case 0x10A:
      return "SW";
    case 0x10B:
      return "NW";
    default:
      return nullptr;
  }
}

// Wall columns and deep walls (0x005-0x008) and diagonal walls (0x009-0x020).
bool IsWallStructureObjectId(int16_t id) {
  return id >= 0x005 && id <= 0x020;
}

bool CanJoinWallCorner(int16_t id) {
  return IsWallRimObjectId(id) || zelda3::IsStairObjectId(id) ||
         IsWallStructureObjectId(id);
}

struct Tile8Box {
  int x1 = 0;
  int y1 = 0;
  int x2 = 0;
  int y2 = 0;
};

bool BoxesOverlap(const Tile8Box& a, const Tile8Box& b) {
  return std::min(a.x2, b.x2) > std::max(a.x1, b.x1) &&
         std::min(a.y2, b.y2) > std::max(a.y1, b.y1);
}

// True when `other` touches `corner` across `side` (sharing part of that
// edge) or overlaps the corner's one-tile edge strip on that side.
bool JoinsCornerSide(const Tile8Box& corner, const Tile8Box& other, char side) {
  const bool x_overlap =
      std::min(corner.x2, other.x2) > std::max(corner.x1, other.x1);
  const bool y_overlap =
      std::min(corner.y2, other.y2) > std::max(corner.y1, other.y1);
  Tile8Box strip = corner;
  switch (side) {
    case 'N':
      if (other.y2 == corner.y1 && x_overlap)
        return true;
      strip.y2 = corner.y1 + 1;
      break;
    case 'S':
      if (other.y1 == corner.y2 && x_overlap)
        return true;
      strip.y1 = corner.y2 - 1;
      break;
    case 'W':
      if (other.x2 == corner.x1 && y_overlap)
        return true;
      strip.x2 = corner.x1 + 1;
      break;
    case 'E':
      if (other.x1 == corner.x2 && y_overlap)
        return true;
      strip.x1 = corner.x2 - 1;
      break;
    default:
      return false;
  }
  return BoxesOverlap(strip, other);
}

void CheckWallCornerArms(Rom* rom, const zelda3::Room& room, int room_id,
                         std::vector<DiagnosticFinding>* findings) {
  const auto& dims = zelda3::DimensionService::Get();
  const auto box_of = [&](const zelda3::RoomObject& obj) {
    const auto [x, y, w, h] = dims.GetHitTestBounds(obj);
    return Tile8Box{x, y, x + w, y + h};
  };

  // Joins can come from room objects on either layer, the room's fixed
  // layout (which draws most outer walls), and doors.
  std::vector<Tile8Box> joins;
  const auto& objects = room.GetTileObjects();
  for (const auto& obj : objects) {
    if (zelda3::UsesRoomObjectStream(obj) && CanJoinWallCorner(obj.id_)) {
      joins.push_back(box_of(obj));
    }
  }
  zelda3::RoomLayout layout(rom);
  if (layout.LoadLayout(room.layout_id()).ok()) {
    for (const auto& obj : layout.GetObjects()) {
      if (CanJoinWallCorner(obj.id_)) {
        joins.push_back(box_of(obj));
      }
    }
  }
  for (const auto& door : room.GetDoors()) {
    const auto [px, py, pw, ph] =
        zelda3::DoorPositionManager::GetDoorEditorBounds(
            door.position, door.direction, door.type);
    joins.push_back(
        Tile8Box{px / 8, py / 8, (px + pw + 7) / 8, (py + ph + 7) / 8});
  }

  for (size_t i = 0; i < objects.size(); ++i) {
    const auto& obj = objects[i];
    if (!zelda3::UsesRoomObjectStream(obj)) {
      continue;
    }
    const char* sides = WallCornerArmSides(obj.id_);
    if (sides == nullptr) {
      continue;
    }
    const Tile8Box corner = box_of(obj);
    std::string missing;
    for (const char* side = sides; *side != '\0'; ++side) {
      // An arm that runs off the 64x64 room needs nothing beyond the edge.
      bool joined = (*side == 'N' && corner.y1 <= 0) ||
                    (*side == 'S' && corner.y2 >= kRoomTile8Extent) ||
                    (*side == 'W' && corner.x1 <= 0) ||
                    (*side == 'E' && corner.x2 >= kRoomTile8Extent);
      for (size_t j = 0; j < joins.size() && !joined; ++j) {
        const auto& other = joins[j];
        const bool is_self = other.x1 == corner.x1 && other.y1 == corner.y1 &&
                             other.x2 == corner.x2 && other.y2 == corner.y2;
        joined = !is_self && JoinsCornerSide(corner, other, *side);
      }
      if (!joined) {
        missing.push_back(*side);
      }
    }
    if (missing.empty()) {
      continue;
    }
    DiagnosticFinding finding;
    finding.id = "wall_corner_missing_arm";
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = absl::StrFormat(
        "Room 0x%02X wall corner 0x%03X at (%d,%d) has no wall run joining "
        "its %s side",
        room_id, obj.id_ & 0xFFF, obj.x_, obj.y_, missing);
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.suggested_action =
        "Run a wall face, corner, stair or door into that side, or remove "
        "the corner. Convex 0x104-0x107 and concave 0x100-0x103 each need "
        "both arms.";
    finding.fixable = false;
    finding.finding_key = absl::StrFormat(
        "dungeon_doctor.wall_corner_missing_arm.%03X.%03X.%d.%d", room_id,
        obj.id_ & 0xFFF, obj.x_, obj.y_);
    finding.jump_target = JumpTarget{"dungeon", room_id, obj.x_, obj.y_};
    findings->push_back(std::move(finding));
  }
}

void FillDiagonalWallStrip(std::array<int, kRoomGridCells>& grid,
                           const zelda3::RoomObject& obj, int value) {
  const int count = (obj.size_ & 0x0F) + 6;
  const int dir = (obj.id_ - 0x009) & 3;
  const int y_step = (dir == 0 || dir == 3) ? -1 : 1;
  for (int step = 0; step < count; ++step) {
    const int tx = obj.x_ + step;
    const int ty = obj.y_ + step * y_step;
    if (tx < 0 || tx >= kRoomTile8Extent) {
      continue;
    }
    for (int row = 0; row < 5; ++row) {
      const int y = ty + row;
      if (y >= 0 && y < kRoomTile8Extent) {
        grid[y * kRoomTile8Extent + tx] = value;
      }
    }
  }
}

// Crystal pegs (0x092/0x093) are opaque 16x16 blocks that visibly clip into
// north wall brickwork if placed on the wall's bottom trim row (y2 - 1).
bool IsOpaqueWallSensitivePropId(int16_t id) {
  return id == 0x092 || id == 0x093;
}

// Returns the solid interior core of a wall face/corner, excluding its 1-tile
// floor-facing baseboard/transition lip where ALTTP rooms legitimately place
// flush props and floor fills. When `strict_north_trim` is true, horizontal
// north walls (0x001/0x003) keep their full 4-tile height so opaque pegs
// cannot bleed into wall brickwork.
Tile8Box WallSolidCore(int16_t id, const Tile8Box& box,
                       bool strict_north_trim = false) {
  Tile8Box core = box;
  switch (id) {
    case 0x001:
    case 0x003:
      if (!strict_north_trim) {
        core.y2 = std::max(core.y1, core.y2 - 1);
      }
      break;
    case 0x002:
    case 0x004:
      core.y1 = std::min(core.y2, core.y1 + 1);
      break;
    case 0x061:
    case 0x063:
      core.x2 = std::max(core.x1, core.x2 - 1);
      break;
    case 0x062:
    case 0x064:
      core.x1 = std::min(core.x2, core.x1 + 1);
      break;
    default:
      if (IsWallCornerId(id)) {
        // Inset 4x4 corners by 1 tile on all sides to exclude transition edges.
        if (core.x2 - core.x1 > 2) {
          core.x1 += 1;
          core.x2 -= 1;
        }
        if (core.y2 - core.y1 > 2) {
          core.y1 += 1;
          core.y2 -= 1;
        }
      }
      break;
  }
  return core;
}

void CheckRoomLayoutGeometryLint(Rom* rom, const zelda3::Room& room,
                                 int room_id,
                                 std::vector<DiagnosticFinding>* findings) {
  const auto& objects = room.GetTileObjects();
  const auto& dims = zelda3::DimensionService::Get();

  struct PlacedBox {
    size_t stream_index = 0;
    int16_t id = 0;
    uint8_t size = 0;
    int list = 0;
    int bg = 0;
    uint64_t order = 0;
    bool from_layout = false;
    Tile8Box box;
  };

  auto measure = [&](const zelda3::RoomObject& obj, size_t idx,
                     bool from_layout) -> std::optional<PlacedBox> {
    const auto [x, y, w, h] = dims.GetHitTestBounds(obj);
    if (w <= 0 || h <= 0) {
      return std::nullopt;
    }
    return PlacedBox{
        idx,
        obj.id_,
        obj.size_,
        obj.GetLayerValue(),
        from_layout ? 0 : PhysicalBgOf(obj),
        from_layout ? 0 : DrawOrderKey(obj, idx),
        from_layout,
        Tile8Box{x, y, x + w, y + h},
    };
  };

  std::vector<PlacedBox> placed;
  placed.reserve(objects.size());
  for (size_t i = 0; i < objects.size(); ++i) {
    const auto& obj = objects[i];
    if (!zelda3::UsesRoomObjectStream(obj) || obj.is_expanded_) {
      continue;
    }
    if (auto p = measure(obj, i, /*from_layout=*/false)) {
      placed.push_back(*p);
    }
  }

  std::vector<PlacedBox> layout_walls;
  zelda3::RoomLayout layout(rom);
  if (layout.LoadLayout(room.layout_id()).ok()) {
    const auto& layout_objs = layout.GetObjects();
    for (size_t i = 0; i < layout_objs.size(); ++i) {
      const auto& obj = layout_objs[i];
      if (!IsWallRimObjectId(obj.id_)) {
        continue;
      }
      if (auto p = measure(obj, i, /*from_layout=*/true)) {
        layout_walls.push_back(*p);
      }
    }
  }

  // Build water and flood-water grids, plus ceiling and non-layout wall masks.
  std::array<int, kRoomGridCells> water_grid{};
  std::array<int, kRoomGridCells> flood_water_grid{};
  std::array<int, kRoomGridCells> ceiling_grid{};
  std::array<int, kRoomGridCells> obj_wall_grid{};
  water_grid.fill(0);
  flood_water_grid.fill(0);
  ceiling_grid.fill(0);
  obj_wall_grid.fill(0);
  bool has_layer1_water = false;
  bool has_flood_water = false;

  for (const auto& p : placed) {
    if (IsWaterCoverageId(p.id)) {
      FillGridRect(water_grid, p.box.x1, p.box.y1, p.box.x2, p.box.y2, 1);
      if (IsLayer1WaterId(p.id)) {
        has_layer1_water = true;
      }
      if (p.id == 0x0C9) {
        has_flood_water = true;
        FillGridRect(flood_water_grid, p.box.x1, p.box.y1, p.box.x2, p.box.y2,
                     1);
      }
    }
    if (IsDiagonalCeilingId(p.id)) {
      FillDiagonalCeilingTriangle(ceiling_grid, objects[p.stream_index], 1);
    } else if (IsCeilingFillObjectId(p.id)) {
      FillGridRect(ceiling_grid, p.box.x1, p.box.y1, p.box.x2, p.box.y2, 1);
    }
    if (IsWallRimObjectId(p.id)) {
      FillGridRect(obj_wall_grid, p.box.x1, p.box.y1, p.box.x2, p.box.y2, 1);
    } else if (IsDiagonalWallId(p.id)) {
      FillDiagonalWallStrip(obj_wall_grid, objects[p.stream_index], 1);
    }
  }

  auto cell_at = [](const std::array<int, kRoomGridCells>& grid, int x,
                    int y) -> int {
    if (x < 0 || x >= kRoomTile8Extent || y < 0 || y >= kRoomTile8Extent) {
      return 0;
    }
    return grid[y * kRoomTile8Extent + x];
  };

  // (1) Free-standing floor props / crystal pegs overlapping a wall's solid
  //     brick core (excluding the 1-tile floor-facing baseboard row/column).
  for (const auto& prop : placed) {
    if (!IsFreeStandingFloorPropId(prop.id)) {
      continue;
    }
    bool reported = false;
    auto report_prop_overlap = [&](const PlacedBox& wall) {
      if (reported) {
        return;
      }
      reported = true;
      DiagnosticFinding finding;
      finding.id = "prop_overlaps_wall";
      finding.severity = DiagnosticSeverity::kWarning;
      finding.message = absl::StrFormat(
          "Room 0x%02X floor prop 0x%03X at (%d,%d) [%dx%d] overlaps %s wall "
          "0x%03X at (%d,%d)",
          room_id, prop.id & 0xFFF, prop.box.x1, prop.box.y1,
          prop.box.x2 - prop.box.x1, prop.box.y2 - prop.box.y1,
          wall.from_layout ? "layout" : "object", wall.id & 0xFFF, wall.box.x1,
          wall.box.y1);
      finding.location = absl::StrFormat("Room 0x%02X", room_id);
      finding.suggested_action =
          "Move the prop/peg inside the playable floor interior clear of wall "
          "faces and corners.";
      finding.fixable = false;
      finding.finding_key =
          absl::StrFormat("dungeon_doctor.prop_overlaps_wall.%03X.%zu.%03X",
                          room_id, prop.stream_index, wall.id & 0xFFF);
      finding.jump_target =
          JumpTarget{"dungeon", room_id, prop.box.x1, prop.box.y1};
      findings->push_back(std::move(finding));
    };

    const bool strict_north = IsOpaqueWallSensitivePropId(prop.id);
    if (prop.bg == 0) {
      for (const auto& lw : layout_walls) {
        if (BoxesOverlap(prop.box,
                         WallSolidCore(lw.id, lw.box, strict_north))) {
          report_prop_overlap(lw);
          break;
        }
      }
    }
    if (!reported) {
      for (const auto& other : placed) {
        if (other.stream_index == prop.stream_index ||
            other.list != prop.list || !IsWallRimObjectId(other.id)) {
          continue;
        }
        if (BoxesOverlap(prop.box,
                         WallSolidCore(other.id, other.box, strict_north))) {
          report_prop_overlap(other);
          break;
        }
      }
    }
  }

  // (2) Solid floor stamp drawn AFTER a wall/corner/stair on the same BG,
  //     clobbering the wall's solid core or a stair's tiles (e.g. checkered
  //     dais 0x0C7 overwriting lower wall 0x003 or stair 0xFB3).
  for (const auto& fl : placed) {
    if (!IsSolidFloorStampId(fl.id)) {
      continue;
    }
    for (const auto& target : placed) {
      if (target.stream_index == fl.stream_index || target.bg != fl.bg ||
          target.order >= fl.order) {
        continue;
      }
      const bool target_is_wall = IsWallRimObjectId(target.id);
      const bool target_is_stair = zelda3::IsStairObjectId(target.id);
      if (!target_is_wall && !target_is_stair) {
        continue;
      }
      const Tile8Box target_core =
          target_is_wall ? WallSolidCore(target.id, target.box) : target.box;
      if (!BoxesOverlap(fl.box, target_core)) {
        continue;
      }
      DiagnosticFinding finding;
      finding.id = "floor_overlaps_wall_or_stair";
      finding.severity = DiagnosticSeverity::kWarning;
      finding.message = absl::StrFormat(
          "Room 0x%02X floor stamp 0x%03X at (%d,%d) is drawn after %s 0x%03X "
          "at (%d,%d) on BG%d and overwrites it",
          room_id, fl.id & 0xFFF, fl.box.x1, fl.box.y1,
          target_is_stair ? "stair" : "wall", target.id & 0xFFF, target.box.x1,
          target.box.y1, fl.bg + 1);
      finding.location = absl::StrFormat("Room 0x%02X", room_id);
      finding.suggested_action =
          "Shrink/move the floor stamp clear of the wall/stair or draw it "
          "before the structure.";
      finding.fixable = false;
      finding.finding_key = absl::StrFormat(
          "dungeon_doctor.floor_overlaps_wall_or_stair.%03X.%zu.%zu", room_id,
          fl.stream_index, target.stream_index);
      finding.jump_target =
          JumpTarget{"dungeon", room_id, fl.box.x1, fl.box.y1};
      findings->push_back(std::move(finding));
      break;
    }
  }

  // (3) Wall face or corner drawn AFTER a stair on the same BG, overwriting it.
  for (const auto& wall : placed) {
    if (!IsWallRimObjectId(wall.id)) {
      continue;
    }
    for (const auto& stair : placed) {
      if (stair.stream_index == wall.stream_index || stair.bg != wall.bg ||
          stair.order >= wall.order || !zelda3::IsStairObjectId(stair.id)) {
        continue;
      }
      if (!BoxesOverlap(wall.box, stair.box)) {
        continue;
      }
      DiagnosticFinding finding;
      finding.id = "wall_overwrites_stair";
      finding.severity = DiagnosticSeverity::kWarning;
      finding.message = absl::StrFormat(
          "Room 0x%02X wall 0x%03X at (%d,%d) is drawn after stair 0x%03X at "
          "(%d,%d) on BG%d and overwrites it",
          room_id, wall.id & 0xFFF, wall.box.x1, wall.box.y1, stair.id & 0xFFF,
          stair.box.x1, stair.box.y1, wall.bg + 1);
      finding.location = absl::StrFormat("Room 0x%02X", room_id);
      finding.suggested_action =
          "Split the wall run around the stair opening or place the stair "
          "after the wall.";
      finding.fixable = false;
      finding.finding_key =
          absl::StrFormat("dungeon_doctor.wall_overwrites_stair.%03X.%zu.%zu",
                          room_id, wall.stream_index, stair.stream_index);
      finding.jump_target =
          JumpTarget{"dungeon", room_id, stair.box.x1, stair.box.y1};
      findings->push_back(std::move(finding));
      break;
    }
  }

  // (4) Swim stair water polarity (0x133 = dry N / water S, 0xFB3 = water N /
  //     dry S) in rooms with Layer 1 water. Checks any water coverage
  //     (0x0C9/0x0D9/0x0C8) on the expected wet side (handles shallow-drain
  //     basins with 0x0D9 only), and visible flood water (0x0C9) on the
  //     expected dry side (because 0x0D9 routinely extends 1-2 tiles under
  //     south dry walls in vanilla ALTTP).
  if (has_layer1_water) {
    const auto& dry_check_grid =
        has_flood_water ? flood_water_grid : water_grid;
    for (const auto& st : placed) {
      if (st.id != 0x133 && st.id != 0xFB3) {
        continue;
      }
      const int mid_x1 = st.box.x1 + 1;
      const int mid_x2 = std::max(mid_x1 + 1, st.box.x2 - 1);
      const int north_y = st.box.y1 - 1;
      const int south_y = st.box.y2;

      bool north_any_wet = false;
      bool south_any_wet = false;
      bool north_flood_wet = false;
      bool south_flood_wet = false;
      for (int x = mid_x1; x < mid_x2; ++x) {
        if (cell_at(water_grid, x, north_y) != 0) {
          north_any_wet = true;
        }
        if (cell_at(water_grid, x, south_y) != 0) {
          south_any_wet = true;
        }
        if (cell_at(dry_check_grid, x, north_y) != 0) {
          north_flood_wet = true;
        }
        if (cell_at(dry_check_grid, x, south_y) != 0) {
          south_flood_wet = true;
        }
      }

      std::string reason;
      if (st.id == 0x133) {
        if (north_flood_wet && !south_any_wet) {
          reason = "water is NORTH and dry floor is SOUTH (use 0xFB3 instead)";
        } else if (north_flood_wet) {
          reason = "north dry approach is submerged under Layer 1 water";
        } else if (!south_any_wet) {
          reason = "south swim landing has no water coverage";
        }
      } else {  // 0xFB3
        if (!north_any_wet && south_flood_wet) {
          reason = "dry floor is NORTH and water is SOUTH (use 0x133 instead)";
        } else if (!north_any_wet) {
          reason = "north swim entry has no water coverage";
        } else if (south_flood_wet) {
          reason = "south dry exit is submerged under Layer 1 water";
        }
      }

      if (!reason.empty()) {
        DiagnosticFinding finding;
        finding.id = "swim_stair_water_polarity";
        finding.severity = DiagnosticSeverity::kError;
        finding.message = absl::StrFormat(
            "Room 0x%02X swim stair 0x%03X at (%d,%d) has invalid water "
            "polarity: %s",
            room_id, st.id & 0xFFF, st.box.x1, st.box.y1, reason);
        finding.location = absl::StrFormat("Room 0x%02X", room_id);
        finding.suggested_action =
            "Use 0x133 on north banks (dry N / water S), 0xFB3 on south banks "
            "(water N / dry S), and trim 0x0C9/0x0D9 to the basin edge.";
        finding.fixable = false;
        finding.finding_key =
            absl::StrFormat("dungeon_doctor.swim_stair_water_polarity.%03X.%zu",
                            room_id, st.stream_index);
        finding.jump_target =
            JumpTarget{"dungeon", room_id, st.box.x1, st.box.y1};
        findings->push_back(std::move(finding));
      }
    }
  }

  // (5) Layer 1 flood water (0x0C9) bleeding over lower basin wall coping lips.
  //     0x003 coping is y1 (north edge); 0x004 coping is y2-1 (south edge);
  //     0x063 coping is x1 (west edge); 0x064 coping is x2-1 (east edge).
  if (has_flood_water) {
    for (const auto& w : placed) {
      if (w.bg != 0) {
        continue;
      }
      int bleed_cells = 0;
      int first_x = w.box.x1;
      int first_y = w.box.y1;
      const char* edge_label = nullptr;

      if (w.id == 0x003) {
        edge_label = "north coping";
        const int y = w.box.y1;
        for (int x = w.box.x1; x < w.box.x2; ++x) {
          if (cell_at(flood_water_grid, x, y) != 0) {
            if (bleed_cells++ == 0) {
              first_x = x;
              first_y = y;
            }
          }
        }
      } else if (w.id == 0x004) {
        // South basin wall (4 rows tall: y1..y1+2 submerged wall face, y2-1
        // dry stone coping). Flood water must never cover the dry coping row
        // (y2-1), and must not cut a partial horizontal stripe across the wall
        // face (covering y1 while leaving y1+2 un-tinted).
        edge_label = "south wall/coping";
        const int y_top = w.box.y1;
        const int y_mid_end = std::min(w.box.y2 - 2, w.box.y1 + 2);
        const int y_bot = w.box.y2 - 1;
        for (int x = w.box.x1; x < w.box.x2; ++x) {
          const bool top_wet = cell_at(flood_water_grid, x, y_top) != 0;
          const bool face_end_wet =
              cell_at(flood_water_grid, x, y_mid_end) != 0;
          const bool coping_wet = cell_at(flood_water_grid, x, y_bot) != 0;
          if (coping_wet) {
            if (bleed_cells++ == 0) {
              first_x = x;
              first_y = y_bot;
            }
          } else if (top_wet && !face_end_wet) {
            if (bleed_cells++ == 0) {
              first_x = x;
              first_y = y_top;
            }
          }
        }
      } else if (w.id == 0x063) {
        edge_label = "west coping";
        const int x = w.box.x1;
        for (int y = w.box.y1; y < w.box.y2; ++y) {
          if (cell_at(flood_water_grid, x, y) != 0) {
            if (bleed_cells++ == 0) {
              first_x = x;
              first_y = y;
            }
          }
        }
      } else if (w.id == 0x064) {
        edge_label = "east coping";
        const int x = w.box.x2 - 1;
        for (int y = w.box.y1; y < w.box.y2; ++y) {
          if (cell_at(flood_water_grid, x, y) != 0) {
            if (bleed_cells++ == 0) {
              first_x = x;
              first_y = y;
            }
          }
        }
      }

      if (edge_label != nullptr && bleed_cells > 0) {
        DiagnosticFinding finding;
        finding.id = "water_bleeds_outside_basin";
        finding.severity = DiagnosticSeverity::kWarning;
        finding.message = absl::StrFormat(
            "Room 0x%02X Layer 1 flood water (0x0C9) bleeds across %d tile(s) "
            "of lower wall 0x%03X %s near (%d,%d)",
            room_id, bleed_cells, w.id & 0xFFF, edge_label, first_x, first_y);
        finding.location = absl::StrFormat("Room 0x%02X", room_id);
        finding.suggested_action =
            "Trim Layer 1 0x0C9 flood water rectangles to stay inside the "
            "lower basin walls without covering dry stone coping.";
        finding.fixable = false;
        finding.finding_key = absl::StrFormat(
            "dungeon_doctor.water_bleeds_outside_basin.%03X.%zu", room_id,
            w.stream_index);
        finding.jump_target = JumpTarget{"dungeon", room_id, first_x, first_y};
        findings->push_back(std::move(finding));
      }
    }
  }

  // (6) Diagonal walls (0x009..0x010) whose outer back edge is left uncovered
  //     by diagonal/rect ceiling fill (0x0A0..0x0A3, 0x0C0, 0x000, 0x060) or
  //     adjacent non-layout room walls/diagonals. Layout straight outer walls
  //     do NOT count as masking a diagonal's back edge because unmasked layout
  //     walls behind a diagonal leave visible dark seams.
  for (const auto& diag : placed) {
    if (!IsDiagonalWallId(diag.id)) {
      continue;
    }
    const auto& obj = objects[diag.stream_index];
    const int count = (obj.size_ & 0x0F) + 6;
    const int dir = (diag.id - 0x009) & 3;  // 0=NW ◤, 1=SW ◣, 2=NE ◥, 3=SE ◢
    const int start_step = (dir == 2 || dir == 3) ? 1 : 0;
    const int end_step = (dir == 0 || dir == 1) ? (count - 1) : count;

    int uncovered = 0;
    int first_x = obj.x_;
    int first_y = obj.y_;
    for (int step = start_step; step < end_step; ++step) {
      int bx = obj.x_ + step;
      int by = obj.y_;
      switch (dir) {
        case 0:  // NW ◤: back edge is north of (x+step, y-step)
          by = obj.y_ - step - 1;
          break;
        case 1:  // SW ◣: back edge is south of (x+step, y+step+4)
          by = obj.y_ + step + 5;
          break;
        case 2:  // NE ◥: back edge is north of (x+step, y+step)
          by = obj.y_ + step - 1;
          break;
        case 3:  // SE ◢: back edge is south of (x+step, y-step+4)
          by = obj.y_ - step + 5;
          break;
      }
      if (bx < 2 || bx >= kRoomTile8Extent - 2 || by < 2 ||
          by >= kRoomTile8Extent - 2) {
        continue;
      }
      if (cell_at(ceiling_grid, bx, by) == 0 &&
          cell_at(obj_wall_grid, bx, by) == 0) {
        if (uncovered++ == 0) {
          first_x = bx;
          first_y = by;
        }
      }
    }

    if (uncovered >= 2) {
      const int expected_ceil = 0x0A0 + dir;
      DiagnosticFinding finding;
      finding.id = "diagonal_wall_unmasked_back";
      finding.severity = DiagnosticSeverity::kWarning;
      finding.message = absl::StrFormat(
          "Room 0x%02X diagonal wall 0x%03X at (%d,%d) sz=%d leaves %d back-"
          "edge tile(s) uncovered by ceiling fill near (%d,%d)",
          room_id, diag.id & 0xFFF, obj.x_, obj.y_, obj.size_, uncovered,
          first_x, first_y);
      finding.location = absl::StrFormat("Room 0x%02X", room_id);
      finding.suggested_action = absl::StrFormat(
          "Pair with aligned diagonal ceiling 0x%03X (size=%d) drawn after "
          "outer walls to mask the corner void cleanly.",
          expected_ceil, std::min(15, static_cast<int>(obj.size_) + 1));
      finding.fixable = false;
      finding.finding_key =
          absl::StrFormat("dungeon_doctor.diagonal_wall_unmasked_back.%03X.%zu",
                          room_id, diag.stream_index);
      finding.jump_target = JumpTarget{"dungeon", room_id, first_x, first_y};
      findings->push_back(std::move(finding));
    }

    // (7) Outer-edge diagonal walls (0x00D..0x010 at x=2 or x+count==62)
    //     overwrite the fixed RoomLayout vertical coping at their vertical
    //     junction; ALTTP rooms must redraw a vertical wall face (0x061 on W,
    //     0x062 on E) AFTER the diagonal to join cleanly without a jagged gap.
    const bool touches_west_outer = (dir == 0 || dir == 1) && obj.x_ == 2;
    const bool touches_east_outer =
        (dir == 2 || dir == 3) && (obj.x_ + count == kRoomTile8Extent - 2);
    if (touches_west_outer || touches_east_outer) {
      const int16_t want_wall = touches_west_outer ? 0x061 : 0x062;
      const int join_x = touches_west_outer ? 2 : 58;
      int join_y = obj.y_;
      switch (dir) {
        case 0:  // NW 0x00D: vertical west join starts at y + 1
          join_y = obj.y_ + 1;
          break;
        case 1:  // SW 0x00E: vertical west join ends at y + 3
          join_y = obj.y_ + 3;
          break;
        case 2:  // NE 0x00F: vertical east join starts at y + count
          join_y = obj.y_ + count;
          break;
        case 3:  // SE 0x010: vertical east join ends at y - count + 4
          join_y = obj.y_ - count + 4;
          break;
      }
      if (join_y >= 4 && join_y < kRoomTile8Extent - 4) {
        bool has_post_join = false;
        for (const auto& other : placed) {
          if (other.id != want_wall || other.bg != diag.bg ||
              other.order <= diag.order) {
            continue;
          }
          if (join_x >= other.box.x1 && join_x < other.box.x2 &&
              join_y >= other.box.y1 && join_y < other.box.y2) {
            has_post_join = true;
            break;
          }
        }
        if (!has_post_join) {
          DiagnosticFinding finding;
          finding.id = "diagonal_wall_missing_join_wall";
          finding.severity = DiagnosticSeverity::kWarning;
          finding.message = absl::StrFormat(
              "Room 0x%02X outer diagonal wall 0x%03X at (%d,%d) sz=%d lacks "
              "a post-diagonal %s wall 0x%03X joining (%d,%d)",
              room_id, diag.id & 0xFFF, obj.x_, obj.y_, obj.size_,
              touches_west_outer ? "west" : "east", want_wall, join_x, join_y);
          finding.location = absl::StrFormat("Room 0x%02X", room_id);
          finding.suggested_action = absl::StrFormat(
              "Draw wall 0x%03X after diagonal 0x%03X covering (%d,%d) so the "
              "vertical coping meets the 45-degree coping without a jagged "
              "step.",
              want_wall, diag.id & 0xFFF, join_x, join_y);
          finding.fixable = false;
          finding.finding_key = absl::StrFormat(
              "dungeon_doctor.diagonal_wall_missing_join_wall.%03X.%zu",
              room_id, diag.stream_index);
          finding.jump_target = JumpTarget{"dungeon", room_id, join_x, join_y};
          findings->push_back(std::move(finding));
        }
      }
    }
  }
}

// The project's source wall kits, for a ROM that carries no compiled kits.
absl::StatusOr<std::optional<zelda3::ProjectWallKitResolver>> SourceKitsFor(
    const Rom& rom, const project::YazeProject* project) {
  std::optional<zelda3::ProjectWallKitResolver> kits;
  if (project && !project->code_folder.empty()) {
    ASSIGN_OR_RETURN(auto compiled, zelda3::LoadWallKitMetadata(rom));
    if (!compiled) {
      ASSIGN_OR_RETURN(kits,
                       zelda3::ProjectWallKitResolver::LoadFromCodeFolder(
                           project->GetAbsolutePath(project->code_folder)));
    }
  }
  return kits;
}

// An earlier ROM the rooms are compared with, and which rooms it could serve.
struct PreviousVersion {
  Rom rom;
  std::optional<zelda3::ProjectWallKitResolver> kits;
  int room_count = 0;
  int rooms_compared = 0;
  std::vector<int> rooms_not_compared;
  std::vector<std::string> errors;
};

void AddConstructionFindings(
    const std::vector<zelda3::RoomConstructionFinding>& reviews, int room_id,
    std::vector<DiagnosticFinding>& findings) {
  for (const auto& review : reviews) {
    DiagnosticFinding finding;
    finding.id = review.id;
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = review.message;
    finding.location =
        absl::StrFormat("Room $%03X (%d,%d)", room_id, review.x, review.y);
    finding.fixable = false;
    finding.jump_target = JumpTarget{"dungeon", room_id, review.x, review.y};
    findings.push_back(std::move(finding));
  }
}

void CompareWithPreviousVersion(
    Rom& rom, const zelda3::Room& room, int room_id,
    const std::optional<zelda3::ProjectWallKitResolver>& project_kits,
    PreviousVersion& previous, std::vector<DiagnosticFinding>& findings) {
  // Nothing in an empty room can cover a wall.
  if (room.GetTileObjects().empty()) {
    ++previous.rooms_compared;
    return;
  }
  if (room_id < previous.room_count) {
    zelda3::Room earlier =
        zelda3::LoadRoomHeaderFromRom(&previous.rom, room_id);
    earlier.LoadObjects();
    // An empty earlier room has no walls, so everything would look new.
    if (earlier.object_load_status().ok() &&
        !earlier.GetTileObjects().empty()) {
      const auto reviews = zelda3::ReviewNewWallCovers(
          rom, room, project_kits ? &*project_kits : nullptr, previous.rom,
          earlier, previous.kits ? &*previous.kits : nullptr);
      if (reviews.ok()) {
        ++previous.rooms_compared;
        AddConstructionFindings(*reviews, room_id, findings);
        return;
      }
      previous.errors.push_back(
          absl::StrFormat("0x%02X: %s", room_id, reviews.status().message()));
    }
  }
  previous.rooms_not_compared.push_back(room_id);
}

RoomDiagnostic DiagnoseRoom(
    Rom* rom, int room_id,
    const std::optional<zelda3::ProjectWallKitResolver>& project_kits,
    PreviousVersion* previous) {
  RoomDiagnostic diag;
  diag.room_id = room_id;

  // Try to load room header
  zelda3::Room room = zelda3::LoadRoomHeaderFromRom(rom, room_id);

  // Check if header loaded correctly
  diag.header_valid =
      true;  // LoadRoomHeaderFromRom doesn't fail, it just returns empty

  // Load objects
  room.LoadObjects();
  if (!room.object_load_status().ok()) {
    DiagnosticFinding finding;
    finding.id = "object_load_failed";
    finding.severity = DiagnosticSeverity::kError;
    finding.message = std::string(room.object_load_status().message());
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.fixable = false;
    diag.findings.push_back(std::move(finding));
    if (previous != nullptr)
      previous->rooms_not_compared.push_back(room_id);
    return diag;
  }
  diag.object_count = static_cast<int>(room.GetTileObjects().size());

  // Load sprites
  room.LoadSprites();
  diag.sprite_count = static_cast<int>(room.GetSprites().size());

  // Use DungeonValidator for detailed checks
  zelda3::DungeonValidator validator;
  auto result = validator.ValidateRoom(room);

  diag.objects_valid = result.is_valid;
  diag.sprites_valid = result.is_valid;

  AddConstructionFindings(
      zelda3::ReviewRoomConstruction(*rom, room,
                                     project_kits ? &*project_kits : nullptr),
      room_id, diag.findings);
  if (previous != nullptr)
    CompareWithPreviousVersion(*rom, room, room_id, project_kits, *previous,
                               diag.findings);

  // Convert validation warnings to findings
  for (const auto& warning : result.warnings) {
    DiagnosticFinding finding;
    finding.id = "room_warning";
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = warning;
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.fixable = false;
    diag.findings.push_back(finding);
  }

  // Convert validation errors to findings
  for (const auto& error : result.errors) {
    DiagnosticFinding finding;
    finding.id = "room_error";
    finding.severity = DiagnosticSeverity::kError;
    finding.message = error;
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.fixable = false;
    diag.findings.push_back(finding);
    diag.objects_valid = false;
  }

  // Count chests
  for (const auto& obj : room.GetTileObjects()) {
    if (zelda3::UsesRoomObjectStream(obj) &&
        zelda3::IsStatefulChestObjectId(obj.id_)) {
      diag.chest_count++;
    }
  }

  // Compare stateful chest objects with chest-table records. The Nth chest
  // object opens the room's Nth record, so extra records are unreachable and
  // a chest object past the last record has no contents.
  room.LoadChests();
  const auto& objects = room.GetTileObjects();
  int chest_objects = 0;
  for (size_t i = 0; i < objects.size(); ++i) {
    if (zelda3::ChestIndexForObject(objects, i).has_value()) {
      ++chest_objects;
    }
  }
  const int chest_records = static_cast<int>(room.GetChests().size());
  if (chest_records > chest_objects) {
    DiagnosticFinding finding;
    finding.id = "chest_orphan_rows";
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = absl::StrFormat(
        "%d chest-table record(s) with no chest object (%d records, %d "
        "chest objects)",
        chest_records - chest_objects, chest_records, chest_objects);
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.suggested_action = absl::StrFormat(
        "z3ed dungeon-prune-chest-rows --room=0x%02X --write", room_id);
    finding.fixable = true;
    finding.finding_key =
        absl::StrFormat("dungeon_doctor.chest_orphan_rows.%03X", room_id);
    diag.findings.push_back(finding);
  } else if (chest_objects > chest_records) {
    DiagnosticFinding finding;
    finding.id = "chest_object_without_row";
    finding.severity = DiagnosticSeverity::kWarning;
    finding.message = absl::StrFormat(
        "%d chest object(s) with no chest-table record (%d chest objects, %d "
        "records)",
        chest_objects - chest_records, chest_objects, chest_records);
    finding.location = absl::StrFormat("Room 0x%02X", room_id);
    finding.suggested_action =
        "Remove the chest object, or re-place it with "
        "z3ed dungeon-place-object --chest-item";
    finding.finding_key = absl::StrFormat(
        "dungeon_doctor.chest_object_without_row.%03X", room_id);
    diag.findings.push_back(finding);
  }

  CheckWallFaceAndCeilingLint(room, room_id, &diag.findings);
  CheckWallCornerArms(rom, room, room_id, &diag.findings);
  CheckRoomLayoutGeometryLint(rom, room, room_id, &diag.findings);

  return diag;
}

void OutputTextBanner(bool is_json) {
  if (is_json)
    return;
  std::cout << "\n";
  std::cout
      << "╔═══════════════════════════════════════════════════════════════╗\n";
  std::cout
      << "║                    DUNGEON DOCTOR                             ║\n";
  std::cout
      << "║         Room Data Integrity Tool                              ║\n";
  std::cout
      << "╚═══════════════════════════════════════════════════════════════╝\n";
}

void OutputTextSummary(int total_rooms, int valid_rooms, int warning_rooms,
                       int error_rooms, int total_objects, int total_sprites) {
  std::cout << "\n";
  std::cout
      << "╔═══════════════════════════════════════════════════════════════╗\n";
  std::cout
      << "║                    DIAGNOSTIC SUMMARY                         ║\n";
  std::cout
      << "╠═══════════════════════════════════════════════════════════════╣\n";
  std::cout << absl::StrFormat("║  Rooms Analyzed: %-44d ║\n", total_rooms);
  std::cout << absl::StrFormat("║  Valid Rooms: %-47d ║\n", valid_rooms);
  std::cout << absl::StrFormat("║  Rooms with Warnings: %-39d ║\n",
                               warning_rooms);
  std::cout << absl::StrFormat("║  Rooms with Errors: %-41d ║\n", error_rooms);
  std::cout
      << "╠═══════════════════════════════════════════════════════════════╣\n";
  std::cout << absl::StrFormat("║  Total Objects: %-45d ║\n", total_objects);
  std::cout << absl::StrFormat("║  Total Sprites: %-45d ║\n", total_sprites);
  std::cout
      << "╚═══════════════════════════════════════════════════════════════╝\n";
}

void CheckUnusedRooms(const std::vector<RoomDiagnostic>& diagnostics,
                      std::vector<DiagnosticFinding>& findings) {
  for (const auto& diag : diagnostics) {
    if (diag.object_count == 0 && diag.sprite_count == 0) {
      DiagnosticFinding finding;
      finding.id = "unused_room";
      finding.severity = DiagnosticSeverity::kInfo;
      finding.message = "Room appears to be empty (0 objects, 0 sprites)";
      finding.location = absl::StrFormat("Room 0x%02X", diag.room_id);
      finding.suggested_action = "Verify if this room is intended to be empty.";
      finding.fixable = false;
      findings.push_back(finding);
    }
  }
}

}  // namespace

absl::Status DungeonDoctorCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  // Use the same source-kit fallback as dungeon-render for an authoring ROM.
  // Compiled metadata takes precedence. Resolve the project index once per scan.
  ASSIGN_OR_RETURN(const auto project_kits, SourceKitsFor(*rom, project_));
  std::optional<PreviousVersion> previous;
  if (const auto path = parser.GetString("baseline")) {
    previous.emplace();
    RETURN_IF_ERROR(
        previous->rom.LoadFromFile(*path, {.load_resource_labels = false}));
    if (previous->rom.vector() == rom->vector()) {
      return absl::InvalidArgumentError(
          "--baseline has the same bytes as --rom, so it cannot show a "
          "change. Pass an earlier version.");
    }
    if (rom::EnvRequestsExperimentalPageTile16())
      previous->rom.EnableExperimentalPageTile16();
    ASSIGN_OR_RETURN(previous->kits, SourceKitsFor(previous->rom, project_));
    previous->room_count = zelda3::ResolveRoomCount(previous->rom);
  }
  PreviousVersion* const previous_version = previous ? &*previous : nullptr;
  bool verbose = parser.HasFlag("verbose");
  bool all_rooms = parser.HasFlag("all");
  bool deep_scan = parser.HasFlag("deep");
  auto room_id_arg = parser.GetInt("room");
  bool is_json = formatter.IsJson();

  if (deep_scan)
    all_rooms = true;

  const auto layout = zelda3::ResolveDungeonRoomLayout(rom->vector());
  if (!layout.ok()) {
    return layout.status();
  }
  const int room_count = layout->room_count;

  OutputTextBanner(is_json);

  std::vector<RoomDiagnostic> diagnostics;
  int total_objects = 0;
  int total_sprites = 0;
  int valid_rooms = 0;
  int warning_rooms = 0;
  int error_rooms = 0;
  bool is_default_sample_scope = false;

  if (room_id_arg.ok()) {
    // Single room mode
    int room_id = room_id_arg.value();
    if (room_id < 0 || room_id >= room_count) {
      return absl::InvalidArgumentError(
          absl::StrFormat("Room ID must be between 0 and %d", room_count - 1));
    }

    auto diag = DiagnoseRoom(rom, room_id, project_kits, previous_version);
    diagnostics.push_back(diag);
    total_objects = diag.object_count;
    total_sprites = diag.sprite_count;

    if (diag.IsValid() && diag.findings.empty()) {
      valid_rooms = 1;
    } else {
      bool has_errors = false;
      bool has_warnings = false;
      for (const auto& finding : diag.findings) {
        if (finding.severity == DiagnosticSeverity::kError ||
            finding.severity == DiagnosticSeverity::kCritical) {
          has_errors = true;
        } else if (finding.severity == DiagnosticSeverity::kWarning) {
          has_warnings = true;
        }
      }
      if (has_errors)
        error_rooms = 1;
      else if (has_warnings)
        warning_rooms = 1;
      else
        valid_rooms = 1;
    }

  } else if (all_rooms) {
    // All rooms mode
    if (!is_json) {
      std::cout << "\nAnalyzing all " << room_count << " rooms...\n";
    }

    for (int room_id = 0; room_id < room_count; ++room_id) {
      auto diag = DiagnoseRoom(rom, room_id, project_kits, previous_version);
      diagnostics.push_back(diag);
      total_objects += diag.object_count;
      total_sprites += diag.sprite_count;

      bool has_errors = false;
      bool has_warnings = false;
      for (const auto& finding : diag.findings) {
        if (finding.severity == DiagnosticSeverity::kError ||
            finding.severity == DiagnosticSeverity::kCritical) {
          has_errors = true;
        } else if (finding.severity == DiagnosticSeverity::kWarning) {
          has_warnings = true;
        }
      }

      if (has_errors) {
        error_rooms++;
      } else if (has_warnings) {
        warning_rooms++;
      } else {
        valid_rooms++;
      }
    }
  } else {
    is_default_sample_scope = true;
    // Default: sample key rooms
    std::vector<int> sample_rooms = {0,   1,   2,  3,
                                     4,   5,   6,  7,   // Eastern Palace
                                     32,  33,  34, 35,  // Desert Palace
                                     64,  65,  66, 67,  // Tower of Hera
                                     128, 129, 130};    // Dark rooms

    // Loud on stderr (JSON stdout stays parseable) so a default run is never
    // mistaken for whole-ROM coverage of custom dungeons.
    std::cerr << "WARNING: dungeon-doctor was run without --all or --room; "
              << "only the " << sample_rooms.size()
              << " default sample rooms (0x00..07, 0x20..23, 0x40..43, "
                 "0x80..82) are checked. A '0 errors' result says nothing "
                 "about any other room (custom dungeons included). Use --all "
                 "or --room <hex>.\n";

    if (!is_json) {
      std::cout << "\n[SCOPE WARNING] Checked " << sample_rooms.size()
                << " default sample rooms only; pass --all or --room=<hex> to "
                   "validate edited dungeon rooms\n";
      std::cout << "\nAnalyzing " << sample_rooms.size()
                << " sample rooms...\n";
      std::cout << "(Use --all to analyze all " << room_count << " rooms)\n";
    }

    for (int room_id : sample_rooms) {
      if (room_id >= room_count)
        continue;
      auto diag = DiagnoseRoom(rom, room_id, project_kits, previous_version);
      diagnostics.push_back(diag);
      total_objects += diag.object_count;
      total_sprites += diag.sprite_count;

      bool has_errors = false;
      bool has_warnings = false;
      for (const auto& finding : diag.findings) {
        if (finding.severity == DiagnosticSeverity::kError ||
            finding.severity == DiagnosticSeverity::kCritical) {
          has_errors = true;
        } else if (finding.severity == DiagnosticSeverity::kWarning) {
          has_warnings = true;
        }
      }

      if (has_errors) {
        error_rooms++;
      } else if (has_warnings) {
        warning_rooms++;
      } else {
        valid_rooms++;
      }
    }
  }

  // Deep scan analysis
  std::vector<DiagnosticFinding> deep_findings;
  if (deep_scan) {
    CheckUnusedRooms(diagnostics, deep_findings);
  }

  // Output results
  // OOSR v2 ROMs resolve 336 rooms ($0000..$014F); rooms $0140..$014F come
  // from split tables, which LoadRoomHeaderFromRom/LoadObjects/LoadSprites
  // read through the same layout.
  formatter.AddField(
      "scope", room_id_arg.ok() ? "single_room"
                                : (all_rooms ? "all_rooms" : "default_sample"));
  if (is_default_sample_scope) {
    formatter.AddField(
        "scope_warning",
        absl::StrFormat("Checked %zu default sample rooms only; pass --all or "
                        "--room=<hex> to validate edited dungeon rooms",
                        diagnostics.size()));
  }
  formatter.AddField("room_layout_version", static_cast<int>(layout->version));
  formatter.AddField("room_capacity", room_count);
  formatter.AddField("total_rooms", static_cast<int>(diagnostics.size()));
  formatter.AddField("valid_rooms", valid_rooms);
  formatter.AddField("warning_rooms", warning_rooms);
  formatter.AddField("error_rooms", error_rooms);
  formatter.AddField("total_objects", total_objects);
  formatter.AddField("total_sprites", total_sprites);

  // A clean result must not be read as covering a comparison that did not run.
  formatter.AddField("previous_version_check", previous ? "run" : "not_run");
  const size_t not_compared =
      previous ? previous->rooms_not_compared.size() : diagnostics.size();
  if (not_compared == diagnostics.size()) {
    formatter.AddField("previous_version_note",
                       zelda3::kPreviousVersionNotComparedNote);
  } else if (not_compared > 0) {
    formatter.AddField(
        "previous_version_note",
        absl::StrFormat("%d room(s) could not be compared with the earlier "
                        "version. New ceilings or floors over walls were not "
                        "checked there.",
                        not_compared));
  }
  if (previous) {
    formatter.AddField("previous_version_rooms_compared",
                       previous->rooms_compared);
    formatter.BeginArray("previous_version_rooms_not_compared");
    for (int room_id : previous->rooms_not_compared)
      formatter.AddArrayItem(absl::StrFormat("0x%02X", room_id));
    formatter.EndArray();
    formatter.BeginArray("previous_version_errors");
    for (const auto& error : previous->errors)
      formatter.AddArrayItem(error);
    formatter.EndArray();
  }

  formatter.BeginArray("rooms");
  for (const auto& diag : diagnostics) {
    if (is_json) {
      formatter.AddArrayItem(diag.FormatJson());
    } else if (verbose || !diag.findings.empty()) {
      // In text mode, show rooms with issues or in verbose mode
      std::string status =
          diag.IsValid() && diag.findings.empty() ? "OK" : "ISSUES";
      formatter.AddArrayItem(absl::StrFormat(
          "Room 0x%02X: %s (objects=%d, sprites=%d, chests=%d)", diag.room_id,
          status, diag.object_count, diag.sprite_count, diag.chest_count));
    }
  }
  formatter.EndArray();

  // Collect all findings
  std::vector<DiagnosticFinding> all_findings;
  for (const auto& diag : diagnostics) {
    for (const auto& finding : diag.findings) {
      all_findings.push_back(finding);
    }
  }
  // Add deep scan findings
  for (const auto& finding : deep_findings) {
    all_findings.push_back(finding);
  }

  // Lets a caller tell a z3ed without the wall lint apart from a room with
  // no wall findings.
  formatter.BeginArray("wall_lint_rules");
  for (const char* rule : kWallLintRuleIds) {
    formatter.AddArrayItem(rule);
  }
  formatter.EndArray();

  formatter.BeginArray("findings");
  for (const auto& finding : all_findings) {
    formatter.AddArrayItem(finding.FormatJson());
  }
  formatter.EndArray();

  // Text summary
  if (!is_json) {
    OutputTextSummary(static_cast<int>(diagnostics.size()), valid_rooms,
                      warning_rooms, error_rooms, total_objects, total_sprites);

    if (!all_findings.empty()) {
      std::cout << "\n=== Issues Found ===\n";
      for (const auto& finding : all_findings) {
        std::cout << "  " << finding.FormatText() << "\n";
      }
    }
  }

  return absl::OkStatus();
}

}  // namespace yaze::cli
