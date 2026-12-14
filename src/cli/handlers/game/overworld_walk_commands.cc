#include "cli/handlers/game/overworld_walk_commands.h"

#include <algorithm>
#include <array>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "app/service/render_service.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "nlohmann/json.hpp"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"
#include "zelda3/overworld/overworld_collision_audit.h"

namespace yaze {
namespace cli {

namespace {

template <typename CoordFn>
void CollectSideTile8Runs(const std::vector<int>& labels, int width, int edge,
                          int count, CoordFn coord_fn,
                          std::vector<WalkComponent>* components) {
  int prev_label = -1;
  int run_start = 0;
  for (int pos = 0; pos < count; ++pos) {
    const auto [x, y] = coord_fn(pos);
    const int label = labels[static_cast<size_t>(y) * width + x];
    if (label == prev_label) {
      continue;
    }
    if (prev_label >= 0) {
      (*components)[prev_label].edge_runs_tile8[edge].push_back(
          {run_start, pos - 1});
    }
    prev_label = label;
    run_start = pos;
  }
  if (prev_label >= 0) {
    (*components)[prev_label].edge_runs_tile8[edge].push_back(
        {run_start, count - 1});
  }
}

bool IsCellPassable(uint8_t cell, bool allow_bush, WalkBodyMode body_mode) {
  if (cell == kWalkOpen)
    return true;
  if (allow_bush && cell == kWalkBush)
    return true;
  if (cell == kWalkMinish)
    return body_mode != WalkBodyMode::kLink;
  return false;
}

}  // namespace

absl::StatusOr<WalkBodyMode> ParseWalkBodyMode(absl::string_view text) {
  const std::string lower =
      absl::AsciiStrToLower(absl::StripAsciiWhitespace(text));
  if (lower == "tile8")
    return WalkBodyMode::kTile8;
  if (lower == "link")
    return WalkBodyMode::kLink;
  if (lower == "minish")
    return WalkBodyMode::kMinish;
  return absl::InvalidArgumentError(
      absl::StrFormat("--body must be one of: tile8, link, minish (got '%s')",
                      std::string(text)));
}

const char* WalkBodyModeName(WalkBodyMode mode) {
  switch (mode) {
    case WalkBodyMode::kTile8:
      return "tile8";
    case WalkBodyMode::kLink:
      return "link";
    case WalkBodyMode::kMinish:
      return "minish";
  }
  return "tile8";
}

bool IsMinishTile16Passable(const std::array<uint8_t, 4>& quad_tile_types) {
  int walk_ok = 0;
  for (uint8_t type : quad_tile_types) {
    if (type == 0x65 || type == 0x48 || type == 0x00) {
      ++walk_ok;
    } else if (type != 0x01 && type != 0x02) {
      return false;
    }
  }
  return walk_ok >= 2;
}

bool CanLinkStep(const WalkGrid& grid, int px, int py, WalkDirection dir,
                 bool allow_bush, WalkBodyMode body_mode) {
  auto pixel_ok = [&](int qx, int qy) {
    if (qx < 0 || qy < 0)
      return false;
    const int cx = qx / 8;
    const int cy = qy / 8;
    if (cx >= grid.width || cy >= grid.height)
      return false;
    return IsCellPassable(grid.cells[static_cast<size_t>(cy) * grid.width + cx],
                          allow_bush, body_mode);
  };
  // ALTTP TileDetect_Movement offsets (usdasm/bank_07.asm $07CD7B-$07CD9A):
  // Vertical perpendicular X offsets: {0, 8, 15}.
  // Horizontal perpendicular Y offsets: {8, 16, 23}.
  constexpr std::array<int, 3> kPerpX = {0, 8, 15};
  constexpr std::array<int, 3> kPerpY = {8, 16, 23};
  switch (dir) {
    case WalkDirection::kUp:
      for (int ox : kPerpX) {
        if (!pixel_ok(px + ox, py + 7))
          return false;
      }
      return true;
    case WalkDirection::kDown:
      for (int ox : kPerpX) {
        if (!pixel_ok(px + ox, py + 24))
          return false;
      }
      return true;
    case WalkDirection::kLeft:
      for (int oy : kPerpY) {
        if (!pixel_ok(px - 1, py + oy))
          return false;
      }
      return true;
    case WalkDirection::kRight:
      for (int oy : kPerpY) {
        if (!pixel_ok(px + 16, py + oy))
          return false;
      }
      return true;
  }
  return false;
}

int WalkLinkUntilBlocked(const WalkGrid& grid, int px, int py,
                         WalkDirection dir, bool allow_bush,
                         WalkBodyMode body_mode, int max_steps) {
  int x = px;
  int y = py;
  for (int step = 0; step < max_steps; ++step) {
    if (!CanLinkStep(grid, x, y, dir, allow_bush, body_mode))
      break;
    switch (dir) {
      case WalkDirection::kUp:
        --y;
        break;
      case WalkDirection::kDown:
        ++y;
        break;
      case WalkDirection::kLeft:
        --x;
        break;
      case WalkDirection::kRight:
        ++x;
        break;
    }
  }
  return (dir == WalkDirection::kUp || dir == WalkDirection::kDown) ? y : x;
}

WalkFloodResult FloodWalkComponents(const WalkGrid& grid, bool allow_bush) {
  WalkFloodResult result;
  const int w = grid.width;
  const int h = grid.height;
  result.labels.assign(static_cast<size_t>(w) * h, -1);
  auto passable = [&](int x, int y) {
    return IsCellPassable(grid.cells[static_cast<size_t>(y) * w + x],
                          allow_bush, WalkBodyMode::kTile8);
  };
  std::deque<std::pair<int, int>> queue;
  for (int sy = 0; sy < h; ++sy) {
    for (int sx = 0; sx < w; ++sx) {
      if (!passable(sx, sy) || result.labels[sy * w + sx] >= 0)
        continue;
      WalkComponent comp;
      comp.id = static_cast<int>(result.components.size());
      comp.min_x = comp.max_x = sx;
      comp.min_y = comp.max_y = sy;
      result.labels[sy * w + sx] = comp.id;
      queue.push_back({sx, sy});
      auto widen = [](std::array<int, 2>& range, int v) {
        if (range[0] < 0 || v < range[0])
          range[0] = v;
        if (v > range[1])
          range[1] = v;
      };
      while (!queue.empty()) {
        const auto [x, y] = queue.front();
        queue.pop_front();
        ++comp.cells;
        comp.min_x = std::min(comp.min_x, x);
        comp.max_x = std::max(comp.max_x, x);
        comp.min_y = std::min(comp.min_y, y);
        comp.max_y = std::max(comp.max_y, y);
        if (y == 0)
          widen(comp.edge_tile16[0], x / 2);
        if (y == h - 1)
          widen(comp.edge_tile16[1], x / 2);
        if (x == 0)
          widen(comp.edge_tile16[2], y / 2);
        if (x == w - 1)
          widen(comp.edge_tile16[3], y / 2);
        constexpr std::array<std::array<int, 2>, 4> kSteps{
            {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
        for (const auto& step : kSteps) {
          const int nx = x + step[0];
          const int ny = y + step[1];
          if (nx < 0 || ny < 0 || nx >= w || ny >= h)
            continue;
          if (result.labels[ny * w + nx] >= 0 || !passable(nx, ny))
            continue;
          result.labels[ny * w + nx] = comp.id;
          queue.push_back({nx, ny});
        }
      }
      result.components.push_back(comp);
    }
  }
  if (w > 0 && h > 0) {
    // Border scans run in coordinate order so every run is sorted, disjoint,
    // and inclusive, with corner cells recorded on both intersecting sides.
    CollectSideTile8Runs(
        result.labels, w, /*edge=*/0, w,
        [](int x) { return std::pair<int, int>{x, 0}; }, &result.components);
    CollectSideTile8Runs(
        result.labels, w, /*edge=*/1, w,
        [h](int x) { return std::pair<int, int>{x, h - 1}; },
        &result.components);
    CollectSideTile8Runs(
        result.labels, w, /*edge=*/2, h,
        [](int y) { return std::pair<int, int>{0, y}; }, &result.components);
    CollectSideTile8Runs(
        result.labels, w, /*edge=*/3, h,
        [w](int y) { return std::pair<int, int>{w - 1, y}; },
        &result.components);
  }
  return result;
}

WalkFloodResult FloodWalkComponents(const WalkGrid& grid, bool allow_bush,
                                    WalkBodyMode body_mode) {
  if (body_mode == WalkBodyMode::kTile8) {
    return FloodWalkComponents(grid, allow_bush);
  }
  WalkFloodResult result;
  const int w = grid.width;
  const int h = grid.height;
  result.labels.assign(static_cast<size_t>(w) * h, -1);
  if (w < 2 || h < 2) {
    return result;
  }
  const int aw = w - 1;
  const int ah = h - 1;
  result.anchor_labels.assign(static_cast<size_t>(aw) * ah, -1);
  auto passable = [&](int x, int y) {
    return IsCellPassable(grid.cells[static_cast<size_t>(y) * w + x],
                          allow_bush, body_mode);
  };
  auto anchor_passable = [&](int ax, int ay) {
    return passable(ax, ay) && passable(ax + 1, ay) && passable(ax, ay + 1) &&
           passable(ax + 1, ay + 1);
  };
  auto widen = [](std::array<int, 2>& range, int v) {
    if (range[0] < 0 || v < range[0])
      range[0] = v;
    if (v > range[1])
      range[1] = v;
  };

  // An anchor (ax, ay) represents Link's 16x16 foot hitbox covering the 2x2
  // tile8 block [ax..ax+1] x [ay..ay+1]. Because collision is constant per 8x8
  // cell, 4-connectivity on valid 2x2 anchors matches 1-pixel ALTTP movement.
  std::vector<int> cell_stamp(static_cast<size_t>(w) * h, 0);
  int stamp_id = 0;
  std::deque<std::pair<int, int>> queue;
  for (int sy = 0; sy < ah; ++sy) {
    for (int sx = 0; sx < aw; ++sx) {
      const size_t sidx = static_cast<size_t>(sy) * aw + sx;
      if (!anchor_passable(sx, sy) || result.anchor_labels[sidx] >= 0)
        continue;
      WalkComponent comp;
      comp.id = static_cast<int>(result.components.size());
      comp.min_x = sx;
      comp.max_x = sx + 1;
      comp.min_y = sy;
      comp.max_y = sy + 1;
      const int cur_stamp = ++stamp_id;
      result.anchor_labels[sidx] = comp.id;
      queue.push_back({sx, sy});
      while (!queue.empty()) {
        const auto [ax, ay] = queue.front();
        queue.pop_front();
        for (int dy = 0; dy < 2; ++dy) {
          for (int dx = 0; dx < 2; ++dx) {
            const int cx = ax + dx;
            const int cy = ay + dy;
            const size_t cidx = static_cast<size_t>(cy) * w + cx;
            if (cell_stamp[cidx] != cur_stamp) {
              cell_stamp[cidx] = cur_stamp;
              ++comp.cells;
              comp.min_x = std::min(comp.min_x, cx);
              comp.max_x = std::max(comp.max_x, cx);
              comp.min_y = std::min(comp.min_y, cy);
              comp.max_y = std::max(comp.max_y, cy);
              if (cy == 0)
                widen(comp.edge_tile16[0], cx / 2);
              if (cy == h - 1)
                widen(comp.edge_tile16[1], cx / 2);
              if (cx == 0)
                widen(comp.edge_tile16[2], cy / 2);
              if (cx == w - 1)
                widen(comp.edge_tile16[3], cy / 2);
            }
            if (result.labels[cidx] < 0)
              result.labels[cidx] = comp.id;
          }
        }
        constexpr std::array<std::array<int, 2>, 4> kSteps{
            {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
        for (const auto& step : kSteps) {
          const int nx = ax + step[0];
          const int ny = ay + step[1];
          if (nx < 0 || ny < 0 || nx >= aw || ny >= ah)
            continue;
          const size_t nidx = static_cast<size_t>(ny) * aw + nx;
          if (result.anchor_labels[nidx] >= 0 || !anchor_passable(nx, ny))
            continue;
          result.anchor_labels[nidx] = comp.id;
          queue.push_back({nx, ny});
        }
      }
      result.components.push_back(std::move(comp));
    }
  }
  // Any two anchors touching the same border cell are 4-neighbors, so border
  // labels are unique across disconnected components.
  CollectSideTile8Runs(
      result.labels, w, /*edge=*/0, w,
      [](int x) { return std::pair<int, int>{x, 0}; }, &result.components);
  CollectSideTile8Runs(
      result.labels, w, /*edge=*/1, w,
      [h](int x) { return std::pair<int, int>{x, h - 1}; }, &result.components);
  CollectSideTile8Runs(
      result.labels, w, /*edge=*/2, h,
      [](int y) { return std::pair<int, int>{0, y}; }, &result.components);
  CollectSideTile8Runs(
      result.labels, w, /*edge=*/3, h,
      [w](int y) { return std::pair<int, int>{w - 1, y}; }, &result.components);
  return result;
}

std::vector<int> WalkComponentsAtTile16(const WalkFloodResult& flood,
                                        const WalkGrid& grid, int tile_x,
                                        int tile_y) {
  std::set<int> found;
  const int aw = grid.width - 1;
  const int ah = grid.height - 1;
  const bool use_anchors =
      !flood.anchor_labels.empty() && aw > 0 && ah > 0 &&
      flood.anchor_labels.size() == static_cast<size_t>(aw) * ah;
  auto take = [&](int x, int y) {
    if (x < 0 || y < 0 || x >= grid.width || y >= grid.height)
      return;
    if (use_anchors) {
      for (int ay = std::max(0, y - 1); ay <= std::min(ah - 1, y); ++ay) {
        for (int ax = std::max(0, x - 1); ax <= std::min(aw - 1, x); ++ax) {
          const int label =
              flood.anchor_labels[static_cast<size_t>(ay) * aw + ax];
          if (label >= 0)
            found.insert(label);
        }
      }
      return;
    }
    const int label = flood.labels[static_cast<size_t>(y) * grid.width + x];
    if (label >= 0)
      found.insert(label);
  };
  const int cx = tile_x * 2;
  const int cy = tile_y * 2;
  for (int dy = 0; dy < 2; ++dy)
    for (int dx = 0; dx < 2; ++dx)
      take(cx + dx, cy + dy);
  if (found.empty()) {
    for (int d = 0; d < 2; ++d) {
      take(cx + d, cy - 1);
      take(cx + d, cy + 2);
      take(cx - 1, cy + d);
      take(cx + 2, cy + d);
    }
  }
  return {found.begin(), found.end()};
}

namespace handlers {
namespace {

constexpr int kCellsPerScreen = 64;  // 32 tile16 = 64 tile8 per screen edge
constexpr std::array<const char*, 4> kEdgeNames = {"N", "S", "W", "E"};
// Overlay colors match the scratch walk.py palette (alpha 90).
constexpr std::array<std::array<uint8_t, 3>, 8> kComponentColors = {{
    {255, 0, 0},
    {0, 0, 255},
    {255, 0, 255},
    {255, 128, 0},
    {0, 200, 200},
    {255, 255, 0},
    {128, 0, 255},
    {0, 255, 0},
}};

absl::StatusOr<std::set<uint8_t>> ParseTypeList(const std::string& text,
                                                const char* flag) {
  std::set<uint8_t> types;
  for (absl::string_view part :
       absl::StrSplit(text, absl::ByAnyChar(", "), absl::SkipEmpty())) {
    int value = -1;
    if (!util::ParseHexString(std::string(part), &value) || value < 0 ||
        value > 0xFF) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s needs hex tile types 00-FF, got '%s'", flag, std::string(part)));
    }
    types.insert(static_cast<uint8_t>(value));
  }
  if (types.empty())
    return absl::InvalidArgumentError(
        absl::StrFormat("%s needs at least one tile type", flag));
  return types;
}

absl::StatusOr<nlohmann::json> LoadPointsJson(const std::string& arg) {
  std::string text = arg;
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos ||
      (text[first] != '[' && text[first] != '{')) {
    std::ifstream file(arg, std::ios::binary);
    if (!file) {
      return absl::NotFoundError(
          absl::StrFormat("Cannot read --points file: %s", arg));
    }
    text.assign(std::istreambuf_iterator<char>(file),
                std::istreambuf_iterator<char>());
  }
  nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
  if (doc.is_discarded())
    return absl::InvalidArgumentError("--points is not valid JSON");
  if (doc.is_object() && doc.contains("points"))
    doc = doc["points"];
  if (!doc.is_array())
    return absl::InvalidArgumentError(
        "--points must be a JSON array of {name, x, y, map?} (tile16 units)");
  return doc;
}

absl::StatusOr<int> JsonInt(const nlohmann::json& value, const char* what) {
  if (value.is_number_integer())
    return value.get<int>();
  if (value.is_string()) {
    int parsed = 0;
    if (util::ParseHexString(value.get<std::string>(), &parsed))
      return parsed;
  }
  return absl::InvalidArgumentError(
      absl::StrFormat("point %s must be an integer or hex string", what));
}

struct AreaLayout {
  int parent = 0;
  int cols = 1;
  int rows = 1;
  std::string size = "small";
  std::vector<int> screens;  // row-major
};

absl::StatusOr<AreaLayout> ResolveArea(const zelda3::Overworld& overworld,
                                       int map_id) {
  if (map_id < 0 || map_id >= overworld.materialized_map_count()) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--map 0x%02X is outside the loaded maps", map_id));
  }
  const auto* requested = overworld.overworld_map(map_id);
  if (requested == nullptr)
    return absl::InternalError("Overworld map missing after load");
  AreaLayout area;
  area.parent = requested->parent();
  const auto* parent_map = overworld.overworld_map(area.parent);
  if (parent_map == nullptr)
    return absl::InternalError("Overworld parent map missing after load");
  std::tie(area.cols, area.rows) = overworld::AreaScreenSpan(*parent_map);
  area.size = area.cols == 2 && area.rows == 2 ? "large"
              : area.cols == 2                 ? "wide"
              : area.rows == 2                 ? "tall"
                                               : "small";
  for (int dy = 0; dy < area.rows; ++dy) {
    for (int dx = 0; dx < area.cols; ++dx) {
      const int screen = area.parent + dx + dy * 8;
      if (screen >= overworld.materialized_map_count())
        return absl::InternalError("Overworld child map outside loaded range");
      area.screens.push_back(screen);
    }
  }
  return area;
}

struct WalkItem {
  std::string kind;  // entrance, exit, hole, point
  std::string name;
  int index = -1;
  int target = -1;
  int map_id = -1;
  int tile_x = 0;  // area-local tile16
  int tile_y = 0;
  uint16_t tile16 = 0;
  std::vector<int> components;
};

void BlendRect(std::vector<uint8_t>& rgba, int width, int height, int x0,
               int y0, int w, int h, const std::array<uint8_t, 3>& color,
               int alpha) {
  for (int y = std::max(0, y0); y < std::min(height, y0 + h); ++y) {
    for (int x = std::max(0, x0); x < std::min(width, x0 + w); ++x) {
      uint8_t* p = &rgba[(static_cast<size_t>(y) * width + x) * 4];
      for (int c = 0; c < 3; ++c) {
        p[c] = static_cast<uint8_t>(
            (p[c] * (255 - alpha) + color[c] * alpha + 127) / 255);
      }
      p[3] = 255;
    }
  }
}

void OutlineRect(std::vector<uint8_t>& rgba, int width, int height, int x0,
                 int y0, int w, int h, const std::array<uint8_t, 3>& color) {
  BlendRect(rgba, width, height, x0, y0, w, 1, color, 255);
  BlendRect(rgba, width, height, x0, y0 + h - 1, w, 1, color, 255);
  BlendRect(rgba, width, height, x0, y0, 1, h, color, 255);
  BlendRect(rgba, width, height, x0 + w - 1, y0, 1, h, color, 255);
}

}  // namespace

resources::CommandHandler::Descriptor OverworldWalkCommandHandler::Describe()
    const {
  Descriptor descriptor;
  descriptor.display_name = "Overworld Walk";
  descriptor.summary =
      "Flood the walkable tile8 cells of one overworld area and report which "
      "components reach each edge, the area's entrances/exits/holes and "
      "named points. Read only; --png draws the components on a render.";
  descriptor.todo_reference = "todo#oracle-z3ed-behavior";
  descriptor.entries = {
      {"--map", "Any screen in the area (hex); the whole area is flooded", ""},
      {"--body",
       "Body footprint and Minish tile mode: tile8 (default, 8px), link "
       "(16x16 ALTTP probes, $65 solid), minish (16x16 ALTTP probes, $65 "
       "passable)",
       ""},
      {"--walkable",
       "Hex tile types that count as open ground (default 00,22,48,64,65; "
       "00,22,48,64 in --body=link)",
       ""},
      {"--bushes", "Also walk through bush/liftable tile type 50", ""},
      {"--min-cells",
       "List components with at least this many tile8 cells (default 40)", ""},
      {"--points",
       "JSON file or inline JSON: [{name, x, y, map?}] in tile16 units "
       "(area-local, or map-local when map is given)",
       ""},
      {"--from",
       "Comma list of point names, or entrance:<i>/exit:<i>; adds a "
       "reachable flag to every item",
       ""},
      {"--png", "Write the area render with component overlays here", ""},
  };
  return descriptor;
}

absl::Status OverworldWalkCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto map = parser.GetString("map");
  int map_id = 0;
  if (!map.has_value() || !util::ParseHexString(*map, &map_id)) {
    return absl::InvalidArgumentError("--map must be hex (e.g. 0x58)");
  }
  if (const auto body = parser.GetString("body"); body.has_value()) {
    RETURN_IF_ERROR(ParseWalkBodyMode(*body).status());
  }
  if (const auto walkable = parser.GetString("walkable"); walkable.has_value())
    RETURN_IF_ERROR(ParseTypeList(*walkable, "--walkable").status());
  if (const auto min_cells = parser.GetString("min-cells");
      min_cells.has_value()) {
    int value = 0;
    if (!absl::SimpleAtoi(*min_cells, &value) || value < 1) {
      return absl::InvalidArgumentError("--min-cells must be a positive int");
    }
  }
  if (const auto png = parser.GetString("png");
      png.has_value() && png->empty()) {
    return absl::InvalidArgumentError("--png needs a path");
  }
  return absl::OkStatus();
}

absl::Status OverworldWalkCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status OverworldWalkCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded())
    return absl::FailedPreconditionError("ROM not loaded");

  int map_id = 0;
  util::ParseHexString(*parser.GetString("map"), &map_id);
  WalkBodyMode body_mode = WalkBodyMode::kTile8;
  if (const auto body = parser.GetString("body"); body.has_value()) {
    ASSIGN_OR_RETURN(body_mode, ParseWalkBodyMode(*body));
  }
  std::set<uint8_t> walkable =
      body_mode == WalkBodyMode::kLink
          ? std::set<uint8_t>{0x00, 0x22, 0x48, 0x64}
          : std::set<uint8_t>{0x00, 0x22, 0x48, 0x64, 0x65};
  if (const auto list = parser.GetString("walkable"); list.has_value()) {
    ASSIGN_OR_RETURN(walkable, ParseTypeList(*list, "--walkable"));
  }
  if (body_mode == WalkBodyMode::kLink) {
    // Tile $65 is Minish-only in Oracle (Masks/minish_form.asm:75-92) and
    // stays solid for human Link even if passed in --walkable.
    walkable.erase(0x65);
  }
  const bool bushes = parser.HasFlag("bushes");
  int min_cells = 40;
  if (const auto mc = parser.GetString("min-cells"); mc.has_value())
    absl::SimpleAtoi(*mc, &min_cells);

  std::optional<std::filesystem::path> png_path;
  if (const auto png = parser.GetString("png"); png.has_value()) {
    ASSIGN_OR_RETURN(png_path, resources::ResolveStableArtifactPath(*png));
    RETURN_IF_ERROR(resources::RejectArtifactRomAliases("--png", *png_path,
                                                        invocation_context));
  }

  zelda3::Overworld overworld(rom);
  RETURN_IF_ERROR(overworld.Load(rom));
  ASSIGN_OR_RETURN(const AreaLayout area, ResolveArea(overworld, map_id));

  WalkGrid grid;
  grid.width = area.cols * kCellsPerScreen;
  grid.height = area.rows * kCellsPerScreen;
  grid.cells.assign(static_cast<size_t>(grid.width) * grid.height,
                    kWalkBlocked);
  std::vector<WalkItem> items;
  std::set<std::pair<int, int>> seen_endpoints;  // (is_exit, entity index)
  for (size_t s = 0; s < area.screens.size(); ++s) {
    const int screen = area.screens[s];
    const int ox = static_cast<int>(s % area.cols) * 32;
    const int oy = static_cast<int>(s / area.cols) * 32;
    const auto audit =
        zelda3::AuditOverworldMapCollision(overworld, rom, screen);
    if (!audit.valid) {
      return absl::InternalError(absl::StrFormat(
          "Collision audit failed for map 0x%02X: %s", screen, audit.error));
    }
    for (int ty = 0; ty < 32; ++ty) {
      for (int tx = 0; tx < 32; ++tx) {
        const auto& cell = audit.Cell(tx, ty);
        const bool minish_tile_ok =
            body_mode == WalkBodyMode::kMinish &&
            IsMinishTile16Passable(cell.quad_tile_types);
        for (int q = 0; q < 4; ++q) {
          const uint8_t type = cell.quad_tile_types[q];
          uint8_t cls = kWalkBlocked;
          if (body_mode != WalkBodyMode::kTile8 && type == 0x65) {
            if (minish_tile_ok && walkable.contains(0x65)) {
              cls = kWalkMinish;
            }
          } else if (walkable.contains(type)) {
            cls = kWalkOpen;
          } else if (type == 0x50) {
            cls = kWalkBush;
          }
          const int cx = (ox + tx) * 2 + (q & 1);
          const int cy = (oy + ty) * 2 + (q >> 1);
          grid.cells[static_cast<size_t>(cy) * grid.width + cx] = cls;
        }
      }
    }
    for (const auto& ep : audit.endpoint_audits) {
      if (!seen_endpoints.insert({ep.is_exit ? 1 : 0, ep.entity_index}).second)
        continue;
      WalkItem item;
      item.kind = ep.is_exit ? "exit" : (ep.is_hole ? "hole" : "entrance");
      item.name = absl::StrFormat("%s:%d", ep.is_exit ? "exit" : "entrance",
                                  ep.entity_index);
      item.index = ep.entity_index;
      item.target = ep.target_id;
      item.map_id = screen;
      item.tile_x = ox + ep.local_tx;
      item.tile_y = oy + ep.local_ty;
      item.tile16 = ep.tile16_id;
      items.push_back(std::move(item));
    }
  }

  if (const auto points = parser.GetString("points"); points.has_value()) {
    ASSIGN_OR_RETURN(const auto doc, LoadPointsJson(*points));
    for (size_t i = 0; i < doc.size(); ++i) {
      const auto& p = doc[i];
      if (!p.is_object() || !p.contains("x") || !p.contains("y")) {
        return absl::InvalidArgumentError(
            absl::StrFormat("point %zu needs x and y", i));
      }
      WalkItem item;
      item.kind = "point";
      item.index = static_cast<int>(i);
      item.name = p.value("name", absl::StrFormat("point:%zu", i));
      ASSIGN_OR_RETURN(item.tile_x, JsonInt(p["x"], "x"));
      ASSIGN_OR_RETURN(item.tile_y, JsonInt(p["y"], "y"));
      if (p.contains("map")) {
        ASSIGN_OR_RETURN(const int point_map, JsonInt(p["map"], "map"));
        const auto it =
            std::find(area.screens.begin(), area.screens.end(), point_map);
        if (it == area.screens.end()) {
          return absl::InvalidArgumentError(
              absl::StrFormat("point '%s' map 0x%02X is not in area 0x%02X",
                              item.name, point_map, area.parent));
        }
        const int s = static_cast<int>(it - area.screens.begin());
        item.map_id = point_map;
        item.tile_x += (s % area.cols) * 32;
        item.tile_y += (s / area.cols) * 32;
      }
      if (item.tile_x < 0 || item.tile_y < 0 || item.tile_x >= grid.width / 2 ||
          item.tile_y >= grid.height / 2) {
        return absl::InvalidArgumentError(absl::StrFormat(
            "point '%s' (%d,%d) is outside the %dx%d tile16 area", item.name,
            item.tile_x, item.tile_y, grid.width / 2, grid.height / 2));
      }
      if (item.map_id < 0) {
        item.map_id =
            area.screens[(item.tile_y / 32) * area.cols + item.tile_x / 32];
      }
      items.push_back(std::move(item));
    }
  }

  const WalkFloodResult flood = FloodWalkComponents(grid, bushes, body_mode);
  for (auto& item : items) {
    item.components =
        WalkComponentsAtTile16(flood, grid, item.tile_x, item.tile_y);
  }

  // Seeds: named items whose components count as reachable.
  std::set<int> reachable;
  std::vector<std::string> missing_seeds;
  const auto from = parser.GetString("from");
  if (from.has_value()) {
    for (absl::string_view name :
         absl::StrSplit(*from, ',', absl::SkipEmpty())) {
      bool matched = false;
      for (const auto& item : items) {
        if (item.name == name) {
          matched = true;
          reachable.insert(item.components.begin(), item.components.end());
        }
      }
      if (!matched)
        missing_seeds.emplace_back(name);
    }
    if (!missing_seeds.empty()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "--from names no point/entrance/exit: %s", missing_seeds.front()));
    }
  }

  // Listed components keep walk.py's order-independent color by rank.
  std::map<int, int> listed_rank;
  for (const auto& comp : flood.components) {
    if (comp.cells >= min_cells) {
      const int rank = static_cast<int>(listed_rank.size());
      listed_rank[comp.id] = rank;
    }
  }

  std::string png_status = "not_requested";
  int png_width = 0;
  int png_height = 0;
  if (png_path.has_value()) {
    auto game_data = std::make_unique<zelda3::GameData>();
    RETURN_IF_ERROR(LoadNativeSourceGameData(*rom, project_, *game_data));
    app::service::RenderService render_service(rom, game_data.get());
    app::service::OverworldRenderRequest req;
    req.screen_id = area.parent;
    ASSIGN_OR_RETURN(const auto render,
                     render_service.RenderOverworldArea(req));
    ASSIGN_OR_RETURN(auto image, util::DecodePng(render.png_data));
    if (image.indexed || image.width != grid.width * 8 ||
        image.height != grid.height * 8) {
      return absl::InternalError("Area render has an unexpected size/format");
    }
    std::vector<uint8_t>& rgba = image.rgba;
    for (int y = 0; y < grid.height; ++y) {
      for (int x = 0; x < grid.width; ++x) {
        const int label = flood.labels[static_cast<size_t>(y) * grid.width + x];
        const auto it = listed_rank.find(label);
        if (it == listed_rank.end())
          continue;
        BlendRect(rgba, image.width, image.height, x * 8, y * 8, 8, 8,
                  kComponentColors[it->second % kComponentColors.size()], 90);
      }
    }
    for (const auto& item : items) {
      const std::array<uint8_t, 3> color =
          item.kind == "point"      ? std::array<uint8_t, 3>{0, 255, 255}
          : item.components.empty() ? std::array<uint8_t, 3>{0, 0, 0}
                                    : std::array<uint8_t, 3>{255, 255, 255};
      OutlineRect(rgba, image.width, image.height, item.tile_x * 16,
                  item.tile_y * 16, 16, 16, color);
      OutlineRect(rgba, image.width, image.height, item.tile_x * 16 + 1,
                  item.tile_y * 16 + 1, 14, 14, color);
    }
    ASSIGN_OR_RETURN(const auto png,
                     util::EncodeRgbaPng(image.width, image.height, rgba));
    RETURN_IF_ERROR(util::WriteBinaryFile(png_path->string(), png));
    png_status = "written";
    png_width = image.width;
    png_height = image.height;
  }

  formatter.AddField("map", absl::StrFormat("0x%02X", map_id));
  formatter.AddField("parent", absl::StrFormat("0x%02X", area.parent));
  formatter.AddField("area_size", area.size);
  formatter.BeginArray("screens");
  for (int screen : area.screens)
    formatter.AddArrayItem(absl::StrFormat("0x%02X", screen));
  formatter.EndArray();
  formatter.AddField("grid_cells_w", grid.width);
  formatter.AddField("grid_cells_h", grid.height);
  formatter.AddField(
      "coordinates",
      "cells are area-local tile8; tile_x/tile_y are area-local tile16");
  formatter.BeginArray("walkable_types");
  for (uint8_t type : walkable)
    formatter.AddArrayItem(absl::StrFormat("%02X", type));
  formatter.EndArray();
  formatter.AddField("bushes", bushes);
  if (body_mode != WalkBodyMode::kTile8) {
    formatter.AddField("body", WalkBodyModeName(body_mode));
  }
  formatter.AddField("min_cells", min_cells);
  formatter.AddField("component_count",
                     static_cast<int>(flood.components.size()));
  formatter.AddField("listed_component_count",
                     static_cast<int>(listed_rank.size()));
  formatter.BeginArray("components");
  for (const auto& comp : flood.components) {
    const auto rank = listed_rank.find(comp.id);
    if (rank == listed_rank.end())
      continue;
    formatter.BeginObject();
    formatter.AddField("id", comp.id);
    formatter.AddField("rank", rank->second);
    formatter.AddField("cells", comp.cells);
    formatter.AddField("min_cell_x", comp.min_x);
    formatter.AddField("min_cell_y", comp.min_y);
    formatter.AddField("max_cell_x", comp.max_x);
    formatter.AddField("max_cell_y", comp.max_y);
    if (from.has_value())
      formatter.AddField("reachable", reachable.contains(comp.id));
    formatter.BeginArray("edges");
    for (size_t e = 0; e < 4; ++e) {
      if (comp.edge_tile16[e][0] < 0)
        continue;
      formatter.AddArrayItem(absl::StrFormat("%s:%d-%d", kEdgeNames[e],
                                             comp.edge_tile16[e][0],
                                             comp.edge_tile16[e][1]));
    }
    formatter.EndArray();
    formatter.BeginObject("edge_runs_tile8");
    for (size_t e = 0; e < 4; ++e) {
      formatter.BeginArray(kEdgeNames[e]);
      for (const auto& run : comp.edge_runs_tile8[e]) {
        formatter.AddRawJsonArrayItem(
            absl::StrFormat("[%d,%d]", run[0], run[1]));
      }
      formatter.EndArray();
    }
    formatter.EndObject();
    formatter.EndObject();
  }
  formatter.EndArray();

  int unattached = 0;
  formatter.BeginArray("items");
  for (const auto& item : items) {
    formatter.BeginObject();
    formatter.AddField("kind", item.kind);
    formatter.AddField("name", item.name);
    if (item.target >= 0)
      formatter.AddField("target", absl::StrFormat("0x%02X", item.target));
    formatter.AddField("map", absl::StrFormat("0x%02X", item.map_id));
    formatter.AddField("tile_x", item.tile_x);
    formatter.AddField("tile_y", item.tile_y);
    if (item.kind != "point")
      formatter.AddField("tile16", absl::StrFormat("0x%03X", item.tile16));
    formatter.BeginArray("components");
    int largest = 0;
    for (int id : item.components) {
      formatter.AddArrayItem(absl::StrFormat("%d", id));
      largest = std::max(largest, flood.components[id].cells);
    }
    formatter.EndArray();
    formatter.AddField("component_cells", largest);
    if (item.components.empty())
      ++unattached;
    if (from.has_value()) {
      bool hit = false;
      for (int id : item.components)
        hit |= reachable.contains(id);
      formatter.AddField("reachable", hit);
    }
    formatter.EndObject();
  }
  formatter.EndArray();
  formatter.AddField("unattached_item_count", unattached);
  if (from.has_value()) {
    formatter.AddField("from", *from);
    int unreachable = 0;
    for (const auto& item : items) {
      bool hit = false;
      for (int id : item.components)
        hit |= reachable.contains(id);
      unreachable += hit ? 0 : 1;
    }
    formatter.AddField("unreachable_item_count", unreachable);
  }
  formatter.AddField("png", png_status);
  if (png_path.has_value()) {
    formatter.AddField("png_path", png_path->string());
    formatter.AddField("png_width", png_width);
    formatter.AddField("png_height", png_height);
  }
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
