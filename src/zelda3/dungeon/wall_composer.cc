#include "zelda3/dungeon/wall_composer.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <set>
#include <utility>

#include "absl/strings/str_format.h"
#include "util/macro.h"

namespace yaze::zelda3 {
namespace {
constexpr int kDepth = 4;
constexpr int kRoomSize = 64;
struct Edge {
  WallPoint start;
  int dx, dy, length;
  int start_trim = 0, end_trim = 0;
};

bool Contains(WallBounds b, int x, int y) {
  return x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height;
}

absl::Status At(int x, int y, const std::string& message) {
  return absl::InvalidArgumentError(
      absl::StrFormat("Tile8 (%d,%d): %s", x, y, message));
}

int FaceId(const Edge& e, bool lower) {
  if (e.dx != 0)
    return (e.dx > 0 ? 0x001 : 0x002) + (lower ? 2 : 0);
  return (e.dy > 0 ? 0x062 : 0x061) + (lower ? 2 : 0);
}
absl::StatusOr<std::vector<Edge>> OutlineEdges(const WallOutline& outline) {
  auto points = outline.vertices;
  if (points.size() < (outline.closed ? 4 : 2) || points.size() > 4096 ||
      outline.object_list < 0 || outline.object_list > 2) {
    return absl::InvalidArgumentError(
        "Invalid wall vertex count or object list");
  }
  for (const auto p : points) {
    if (p.x < 0 || p.x > kRoomSize || p.y < 0 || p.y > kRoomSize)
      return At(p.x, p.y, "floor vertex outside 64 by 64 room");
  }

  if (outline.closed) {
    int twice_area = 0;
    for (size_t i = 0; i < points.size(); ++i) {
      const auto a = points[i], b = points[(i + 1) % points.size()];
      twice_area += a.x * b.y - b.x * a.y;
    }
    if (twice_area < 0)
      std::reverse(points.begin() + 1, points.end());
  }
  std::vector<Edge> edges;
  std::set<std::pair<int, int>> visited;
  for (size_t i = 0; i < points.size() - (outline.closed ? 0 : 1); ++i) {
    auto a = points[i], b = points[(i + 1) % points.size()];
    const int vx = b.x - a.x, vy = b.y - a.y;
    if ((vx == 0) == (vy == 0))
      return At(a.x, a.y,
                "each edge must be a nonzero horizontal or vertical run");
    const int length = std::abs(vx) + std::abs(vy);
    Edge e{a, vx / length, vy / length, length};
    for (int step = 0; step < length; ++step) {
      int x = a.x + step * e.dx, y = a.y + step * e.dy;
      if (!visited.emplace(x, y).second)
        return At(x, y, "outline intersects itself");
    }
    edges.push_back(e);
  }
  if (!outline.closed && visited.contains({points.back().x, points.back().y}))
    return At(points.back().x, points.back().y,
              "open endpoint touches its own wall");

  return edges;
}
}  // namespace

absl::Status ValidateFloorOutline(const WallOutline& outline) {
  return OutlineEdges(outline).status();
}

absl::StatusOr<std::vector<WallPiece>> ComposeDungeonWalls(
    const WallOutline& outline, const std::vector<WallObstacle>& obstacles) {
  ASSIGN_OR_RETURN(auto edges, OutlineEdges(outline));
  std::array<int, kRoomSize * kRoomSize> owner;
  owner.fill(-1);
  std::vector<WallPiece> pieces;
  auto check_cell = [&](int x, int y) -> absl::Status {
    if (x < 0 || y < 0 || x >= kRoomSize || y >= kRoomSize)
      return At(x, y, "wall or stair landing leaves the room");
    for (const auto& obstacle : obstacles) {
      if (Contains(obstacle.bounds, x, y))
        return At(x, y, "obstructs " + obstacle.label);
    }
    return absl::OkStatus();
  };
  auto place = [&](WallPiece piece) -> absl::Status {
    const auto b = piece.bounds;
    for (int y = b.y; y < b.y + b.height; ++y)
      for (int x = b.x; x < b.x + b.width; ++x) {
        RETURN_IF_ERROR(check_cell(x, y));
        auto& cell = owner[y * kRoomSize + x];
        if (cell != -1)
          return At(x, y, "wall faces overlap; give the recess more clearance");
        cell = static_cast<int>(pieces.size());
      }
    pieces.push_back(piece);
    return absl::OkStatus();
  };

  for (size_t i = outline.closed ? 0 : 1; i < edges.size(); ++i) {
    auto& in = edges[(i + edges.size() - 1) % edges.size()];
    auto& out = edges[i];
    int turn = in.dx * out.dy - in.dy * out.dx;
    if (!turn)
      return At(out.start.x, out.start.y,
                "remove the redundant or reversing vertex");
    const int ox = in.dy + out.dy, oy = -in.dx - out.dx;
    const int quadrant = (ox > 0 ? 2 : 0) + (oy > 0 ? 1 : 0);
    const int base = outline.lower ? 0x108 : 0x100;
    if (turn < 0) {
      in.end_trim = kDepth;
      out.start_trim = kDepth;
    }
    RETURN_IF_ERROR(
        place({base + (turn < 0 ? 4 : 0) + quadrant,
               0,
               outline.object_list,
               {out.start.x + std::min(ox, 0) * kDepth,
                out.start.y + std::min(oy, 0) * kDepth, kDepth, kDepth}}));
  }

  for (const auto& edge : edges) {
    const int span = edge.length - edge.start_trim - edge.end_trim;
    if (span < 0 || span % 2 != 0)
      return At(edge.start.x, edge.start.y,
                absl::StrFormat("edge has %d tiles after corner returns; "
                                "native faces need a nonnegative even span",
                                span));
    for (int offset = 0; offset < span;) {
      // Upper zero encodes a special long run. Use only sizes 1..15.
      const int count = std::min(span - offset, outline.lower ? 32 : 30);
      const int start = edge.start_trim + offset;
      int x = edge.start.x + start * edge.dx + std::min(edge.dx, 0) * count +
              std::min(edge.dy, 0) * kDepth;
      int y = edge.start.y + start * edge.dy + std::min(edge.dy, 0) * count +
              std::min(-edge.dx, 0) * kDepth;
      RETURN_IF_ERROR(
          place({FaceId(edge, outline.lower),
                 count / 2 - (outline.lower ? 1 : 0),
                 outline.object_list,
                 {x, y, edge.dx ? count : kDepth, edge.dy ? count : kDepth}}));
      offset += count;
    }
  }

  for (const auto& stair : outline.stairs) {
    const auto p = stair.anchor;
    if (p.x < 0 || p.y < 0 || p.x >= kRoomSize || p.y >= kRoomSize)
      return At(p.x, p.y, "stair anchor outside the room");
    const int host = (stair.north ? 1 : 2) + (outline.lower ? 2 : 0);
    // Validate both two-tile standing aprons as well as the four-tile cut.
    for (int y = p.y - 2; y < p.y + 6; ++y)
      for (int x = p.x; x < p.x + 4; ++x) {
        RETURN_IF_ERROR(check_cell(x, y));
        const int index = owner[y * kRoomSize + x];
        if (y < p.y || y >= p.y + 4) {
          if (index >= 0)
            return At(x, y, "stair landing blocked by another generated piece");
        } else {
          if (index < 0 || pieces[index].id != host)
            return At(x, y,
                      "stair mouth requires four clear tiles of matching "
                      "straight wall");
        }
      }
    for (int y = p.y; y < p.y + 4; ++y)
      for (int x = p.x; x < p.x + 4; ++x)
        owner[y * kRoomSize + x] = static_cast<int>(pieces.size());
    pieces.push_back({stair.north ? 0x132 : 0xF9C,
                      stair.north ? 0 : 3,
                      stair.north ? outline.object_list : 2,
                      {p.x, p.y, 4, 4}});
  }
  return pieces;
}
}  // namespace yaze::zelda3
