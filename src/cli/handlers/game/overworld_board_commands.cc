#include "cli/handlers/game/overworld_board_commands.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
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
#include "app/service/headless_overlay_renderer.h"
#include "app/service/render_service.h"
#include "cli/handlers/game/overworld_inspect.h"
#include "cli/handlers/game/overworld_render_commands.h"
#include "rom/rom.h"
#include "util/hex.h"
#include "util/indexed_png.h"
#include "util/macro.h"
#include "zelda3/game_data.h"
#include "zelda3/overworld/overworld.h"

namespace yaze {
namespace cli {
namespace handlers {

namespace {

constexpr int kScreenPx = 512;  // one screen at render scale 1
constexpr int kTilePx = 16;     // one tile16
constexpr int kTilesPerScreen = kScreenPx / kTilePx;
constexpr int kMargin = 10;
constexpr int kTopMargin = 30;
constexpr int kGap = 10;
constexpr std::array<uint8_t, 3> kBoardBackground = {24, 24, 28};
constexpr std::array<uint8_t, 3> kTileChangeColor = {255, 48, 48};
constexpr std::array<uint8_t, 3> kPixelChangeColor = {255, 160, 0};
constexpr std::array<uint8_t, 3> kSeamColor = {255, 230, 0};

absl::StatusOr<std::vector<int>> ParseMapList(const std::string& text,
                                              const char* option) {
  std::vector<int> maps;
  for (absl::string_view part : absl::StrSplit(text, ',', absl::SkipEmpty())) {
    int value = 0;
    if (!util::ParseHexString(std::string(absl::StripAsciiWhitespace(part)),
                              &value)) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s entry '%s' is not hex", option, part));
    }
    maps.push_back(value);
  }
  if (maps.empty())
    return absl::InvalidArgumentError(
        absl::StrFormat("%s needs at least one map", option));
  return maps;
}

struct CropBox {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};

absl::StatusOr<CropBox> ParseCrop(const std::string& text) {
  std::vector<std::string> parts = absl::StrSplit(text, ',');
  CropBox box;
  if (parts.size() != 4 || !absl::SimpleAtoi(parts[0], &box.x) ||
      !absl::SimpleAtoi(parts[1], &box.y) ||
      !absl::SimpleAtoi(parts[2], &box.w) ||
      !absl::SimpleAtoi(parts[3], &box.h)) {
    return absl::InvalidArgumentError(
        "--crop must be x,y,w,h in canvas pixels");
  }
  if (box.x < 0 || box.y < 0 || box.w < 1 || box.h < 1)
    return absl::InvalidArgumentError("--crop needs x,y >= 0 and w,h >= 1");
  return box;
}

// One area placed on a canvas, in canvas pixels.
struct PlacedArea {
  int parent = 0;
  int cols = 1;
  int rows = 1;
  int px = 0;
  int py = 0;
};

// The tile16 drawn at one canvas tile, or parent -1 when no area covers it.
struct CanvasTile {
  int parent = -1;
  int area_x = 0;
  int area_y = 0;
  uint16_t tile16 = 0;
};

// A ROM opened once, shared by both sides when they read the same ROM.
struct BoardSource {
  Rom* rom = nullptr;
  const project::YazeProject* project = nullptr;
  std::unique_ptr<zelda3::Overworld> overworld;
  std::unique_ptr<zelda3::GameData> game_data;
  std::string gfx_source;  // project or rom
};

struct BoardSide {
  std::vector<PlacedArea> areas;
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
  std::vector<CanvasTile> tiles;  // row-major, width/16 per row
};

absl::Status OpenSource(BoardSource& source) {
  source.overworld = std::make_unique<zelda3::Overworld>(source.rom);
  RETURN_IF_ERROR(source.overworld->Load(source.rom));
  source.game_data = std::make_unique<zelda3::GameData>();
  source.gfx_source = source.project != nullptr ? "project" : "rom";
  return LoadNativeSourceGameData(*source.rom, source.project,
                                  *source.game_data);
}

// Dedupes the maps to their area parents and places them on a canvas that is
// the bounding box of the areas in world screen units.
absl::StatusOr<BoardSide> LayoutSide(const zelda3::Overworld& overworld,
                                     const std::vector<int>& maps,
                                     const char* option) {
  BoardSide side;
  std::set<int> parents;
  int world = -1;
  for (int map_id : maps) {
    if (map_id < 0 || map_id >= overworld.materialized_map_count()) {
      return absl::InvalidArgumentError(absl::StrFormat(
          "%s map 0x%02X is outside the loaded maps", option, map_id));
    }
    const auto* map = overworld.overworld_map(map_id);
    if (map == nullptr)
      return absl::InternalError("Overworld map missing after load");
    const int parent = map->parent();
    if (world >= 0 && parent / 64 != world) {
      return absl::InvalidArgumentError(
          absl::StrFormat("%s maps must all be in one world", option));
    }
    world = parent / 64;
    parents.insert(parent);
  }
  int min_c = 8, min_r = 8, max_c = 0, max_r = 0;
  for (int parent : parents) {
    const auto* parent_map = overworld.overworld_map(parent);
    if (parent_map == nullptr)
      return absl::InternalError("Overworld parent map missing after load");
    PlacedArea area;
    area.parent = parent;
    std::tie(area.cols, area.rows) = overworld::AreaScreenSpan(*parent_map);
    const int col = parent % 8;
    const int row = (parent % 64) / 8;
    min_c = std::min(min_c, col);
    min_r = std::min(min_r, row);
    max_c = std::max(max_c, col + area.cols);
    max_r = std::max(max_r, row + area.rows);
    area.px = col;  // screen units until the origin is known
    area.py = row;
    side.areas.push_back(area);
  }
  for (auto& area : side.areas) {
    area.px = (area.px - min_c) * kScreenPx;
    area.py = (area.py - min_r) * kScreenPx;
  }
  side.width = (max_c - min_c) * kScreenPx;
  side.height = (max_r - min_r) * kScreenPx;
  return side;
}

// Renders every area of a side onto its canvas and records the tile16 drawn
// at each canvas tile.
absl::Status DrawSide(BoardSource& source, BoardSide& side) {
  side.rgba.assign(static_cast<size_t>(side.width) * side.height * 4, 0);
  for (size_t i = 3; i < side.rgba.size(); i += 4)
    side.rgba[i] = 255;
  const int tiles_w = side.width / kTilePx;
  side.tiles.assign(static_cast<size_t>(tiles_w) * (side.height / kTilePx),
                    CanvasTile{});
  app::service::RenderService render_service(source.rom,
                                             source.game_data.get());
  for (const auto& area : side.areas) {
    app::service::OverworldRenderRequest req;
    req.screen_id = area.parent;
    ASSIGN_OR_RETURN(const auto render,
                     render_service.RenderOverworldArea(req));
    ASSIGN_OR_RETURN(const auto image, util::DecodePng(render.png_data));
    if (image.indexed || image.width != area.cols * kScreenPx ||
        image.height != area.rows * kScreenPx) {
      return absl::InternalError(absl::StrFormat(
          "Render of area 0x%02X has an unexpected size/format", area.parent));
    }
    for (int y = 0; y < image.height; ++y) {
      std::memcpy(
          &side.rgba[(static_cast<size_t>(area.py + y) * side.width + area.px) *
                     4],
          &image.rgba[static_cast<size_t>(y) * image.width * 4],
          static_cast<size_t>(image.width) * 4);
    }
    for (int ay = 0; ay < area.rows * kTilesPerScreen; ++ay) {
      for (int ax = 0; ax < area.cols * kTilesPerScreen; ++ax) {
        ASSIGN_OR_RETURN(const auto loc,
                         overworld::ResolveAreaTileForMap(*source.overworld,
                                                          area.parent, ax, ay));
        ASSIGN_OR_RETURN(const uint16_t tile16,
                         overworld::ReadAreaTile(*source.overworld, loc));
        auto& cell =
            side.tiles[static_cast<size_t>(area.py / kTilePx + ay) * tiles_w +
                       area.px / kTilePx + ax];
        cell = CanvasTile{area.parent, ax, ay, tile16};
      }
    }
  }
  return absl::OkStatus();
}

bool TilePixelsDiffer(const BoardSide& a, const BoardSide& b, int tx, int ty) {
  for (int y = ty * kTilePx; y < (ty + 1) * kTilePx; ++y) {
    const size_t row = (static_cast<size_t>(y) * a.width + tx * kTilePx) * 4;
    if (std::memcmp(&a.rgba[row], &b.rgba[row], kTilePx * 4) != 0)
      return true;
  }
  return false;
}

void Fill(std::vector<uint8_t>& rgba, int width, int x0, int y0, int w, int h,
          const std::array<uint8_t, 3>& c) {
  for (int y = y0; y < y0 + h; ++y) {
    for (int x = x0; x < x0 + w; ++x) {
      uint8_t* p = &rgba[(static_cast<size_t>(y) * width + x) * 4];
      p[0] = c[0];
      p[1] = c[1];
      p[2] = c[2];
      p[3] = 255;
    }
  }
}

// Copies the crop of a side into the board at (bx, by).
void BlitCrop(const BoardSide& side, const CropBox& crop,
              std::vector<uint8_t>& board, int board_w, int bx, int by) {
  for (int y = 0; y < crop.h; ++y) {
    std::memcpy(
        &board[(static_cast<size_t>(by + y) * board_w + bx) * 4],
        &side.rgba[(static_cast<size_t>(crop.y + y) * side.width + crop.x) * 4],
        static_cast<size_t>(crop.w) * 4);
  }
}

struct TileDiff {
  int tx = 0;
  int ty = 0;
  bool tile_changed = false;  // false: same tile16 id, pixels differ
};

}  // namespace

resources::CommandHandler::Descriptor OverworldBoardCommandHandler::Describe()
    const {
  Descriptor descriptor;
  descriptor.display_name = "Overworld Board";
  descriptor.summary =
      "Render overworld areas from two sources side by side in one PNG with "
      "a crop box and changed-tile outlines. The loaded ROM is the after "
      "panel. Read only; the change list feeds overworld-set-tiles.";
  descriptor.todo_reference = "todo#oracle-z3ed-behavior";
  descriptor.entries = {
      {"--maps", "Comma list of screens (hex) for the after panel", ""},
      {"--before", "Before ROM path; uses --maps unless --before-maps is set",
       ""},
      {"--before-maps",
       "Comma list of screens for the before panel; same canvas size as "
       "--maps",
       ""},
      {"--out", "Board PNG path", ""},
      {"--crop", "x,y,w,h in canvas pixels (default: whole canvas)", ""},
      {"--labels", "Panel labels, comma separated (default BEFORE,AFTER)", ""},
      {"--highlight", "outline (default), fill or none", ""},
      {"--max-changes", "Tile16 changes listed in JSON (default 256)", ""},
  };
  return descriptor;
}

absl::Status OverworldBoardCommandHandler::ValidateArgs(
    const resources::ArgumentParser& parser) {
  const auto maps = parser.GetString("maps");
  if (!maps.has_value())
    return absl::InvalidArgumentError("--maps is required (e.g. 58,5A)");
  RETURN_IF_ERROR(ParseMapList(*maps, "--maps").status());
  const auto before = parser.GetString("before");
  const auto before_maps = parser.GetString("before-maps");
  if (!before.has_value() && !before_maps.has_value()) {
    return absl::InvalidArgumentError(
        "Pass --before=<rom>, --before-maps=<hex,...>, or both");
  }
  if (before.has_value() && before->empty())
    return absl::InvalidArgumentError("--before needs a ROM path");
  if (before_maps.has_value())
    RETURN_IF_ERROR(ParseMapList(*before_maps, "--before-maps").status());
  const auto out = parser.GetString("out");
  if (!out.has_value() || out->empty())
    return absl::InvalidArgumentError("--out=<board.png> is required");
  if (const auto crop = parser.GetString("crop"); crop.has_value())
    RETURN_IF_ERROR(ParseCrop(*crop).status());
  if (const auto hl = parser.GetString("highlight");
      hl.has_value() && *hl != "outline" && *hl != "fill" && *hl != "none") {
    return absl::InvalidArgumentError(
        "--highlight must be outline, fill or none");
  }
  if (const auto mc = parser.GetString("max-changes"); mc.has_value()) {
    int value = 0;
    if (!absl::SimpleAtoi(*mc, &value) || value < 0)
      return absl::InvalidArgumentError("--max-changes must be an int >= 0");
  }
  return absl::OkStatus();
}

absl::Status OverworldBoardCommandHandler::Execute(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter) {
  resources::CommandInvocationContext invocation_context;
  if (rom != nullptr && !rom->filename().empty()) {
    invocation_context.source_rom_path = std::filesystem::path(rom->filename());
    invocation_context.active_rom_path = std::filesystem::path(rom->filename());
  }
  return ExecuteWithContext(rom, parser, formatter, invocation_context);
}

absl::Status OverworldBoardCommandHandler::ExecuteWithContext(
    Rom* rom, const resources::ArgumentParser& parser,
    resources::OutputFormatter& formatter,
    const resources::CommandInvocationContext& invocation_context) {
  RETURN_IF_ERROR(ValidateArgs(parser));
  if (rom == nullptr || !rom->is_loaded())
    return absl::FailedPreconditionError("ROM not loaded");

  ASSIGN_OR_RETURN(const auto after_maps,
                   ParseMapList(*parser.GetString("maps"), "--maps"));
  std::vector<int> before_maps = after_maps;
  if (const auto bm = parser.GetString("before-maps"); bm.has_value()) {
    ASSIGN_OR_RETURN(before_maps, ParseMapList(*bm, "--before-maps"));
  }
  std::optional<CropBox> crop;
  if (const auto c = parser.GetString("crop"); c.has_value()) {
    ASSIGN_OR_RETURN(crop, ParseCrop(*c));
  }
  const std::string highlight =
      parser.GetString("highlight").value_or("outline");
  int max_changes = 256;
  if (const auto mc = parser.GetString("max-changes"); mc.has_value())
    absl::SimpleAtoi(*mc, &max_changes);
  std::array<std::string, 2> labels = {"BEFORE", "AFTER"};
  if (const auto l = parser.GetString("labels"); l.has_value()) {
    std::vector<std::string> parts = absl::StrSplit(*l, ',');
    if (parts.size() != 2)
      return absl::InvalidArgumentError("--labels needs two names: A,B");
    labels = {absl::AsciiStrToUpper(parts[0]), absl::AsciiStrToUpper(parts[1])};
  }

  ASSIGN_OR_RETURN(const auto out_path, resources::ResolveStableArtifactPath(
                                            *parser.GetString("out")));
  RETURN_IF_ERROR(resources::RejectArtifactRomAliases("--out", out_path,
                                                      invocation_context));

  // Sources: the loaded ROM is always the after side. A separate --before
  // ROM renders from its own graphics (the project binding names the loaded
  // ROM, not this one).
  BoardSource after_source;
  after_source.rom = rom;
  after_source.project = project_;
  RETURN_IF_ERROR(OpenSource(after_source));
  Rom before_rom;
  BoardSource separate_before;
  BoardSource* before_source = &after_source;
  std::string before_label = "loaded rom";
  if (const auto before = parser.GetString("before"); before.has_value()) {
    ASSIGN_OR_RETURN(const bool out_aliases_before,
                     resources::PathsAlias(out_path, *before));
    if (out_aliases_before)
      return absl::InvalidArgumentError("--out must not overwrite --before");
    RETURN_IF_ERROR(before_rom.LoadFromFile(*before));
    // The invocation's page-Tile16 admission (CLI flag, env, or project
    // opt-in) covers both read-only sources; the runtime only applied it to
    // the loaded ROM.
    if (rom->experimental_page_tile16())
      before_rom.EnableExperimentalPageTile16();
    separate_before.rom = &before_rom;
    RETURN_IF_ERROR(OpenSource(separate_before));
    before_source = &separate_before;
    before_label = *before;
  }

  ASSIGN_OR_RETURN(BoardSide after,
                   LayoutSide(*after_source.overworld, after_maps, "--maps"));
  ASSIGN_OR_RETURN(
      BoardSide before_side,
      LayoutSide(*before_source->overworld, before_maps, "--before-maps"));
  if (after.width != before_side.width || after.height != before_side.height) {
    return absl::InvalidArgumentError(absl::StrFormat(
        "Before canvas %dx%d and after canvas %dx%d differ; pick maps that "
        "cover the same screen shape",
        before_side.width, before_side.height, after.width, after.height));
  }
  const CropBox box = crop.value_or(CropBox{0, 0, after.width, after.height});
  if (box.x + box.w > after.width || box.y + box.h > after.height) {
    return absl::InvalidArgumentError(
        absl::StrFormat("--crop %d,%d,%d,%d falls outside the %dx%d canvas",
                        box.x, box.y, box.w, box.h, after.width, after.height));
  }
  RETURN_IF_ERROR(DrawSide(*before_source, before_side));
  RETURN_IF_ERROR(DrawSide(after_source, after));

  // Diff every tile16 that overlaps the crop.
  const int tiles_w = after.width / kTilePx;
  std::vector<TileDiff> diffs;
  int tile_changes = 0;
  int pixel_only = 0;
  for (int ty = box.y / kTilePx; ty <= (box.y + box.h - 1) / kTilePx; ++ty) {
    for (int tx = box.x / kTilePx; tx <= (box.x + box.w - 1) / kTilePx; ++tx) {
      const auto& a = after.tiles[static_cast<size_t>(ty) * tiles_w + tx];
      const auto& b = before_side.tiles[static_cast<size_t>(ty) * tiles_w + tx];
      const bool ids_differ =
          a.parent >= 0 && b.parent >= 0 && a.tile16 != b.tile16;
      if (ids_differ) {
        diffs.push_back({tx, ty, true});
        ++tile_changes;
      } else if (TilePixelsDiffer(after, before_side, tx, ty)) {
        diffs.push_back({tx, ty, false});
        ++pixel_only;
      }
    }
  }

  // Compose: background, two cropped panels, seams, highlights, labels.
  const int board_w = kMargin * 2 + kGap + box.w * 2;
  const int board_h = kTopMargin + box.h + kMargin;
  std::vector<uint8_t> board(static_cast<size_t>(board_w) * board_h * 4);
  Fill(board, board_w, 0, 0, board_w, board_h, kBoardBackground);
  const std::array<int, 2> panel_x = {kMargin, kMargin + box.w + kGap};
  BlitCrop(before_side, box, board, board_w, panel_x[0], kTopMargin);
  BlitCrop(after, box, board, board_w, panel_x[1], kTopMargin);

  app::service::HeadlessOverlayRenderer draw(board, board_w, board_h);
  for (int p = 0; p < 2; ++p) {
    const BoardSide& side = p == 0 ? before_side : after;
    const float ox = static_cast<float>(panel_x[p] - box.x);
    const float oy = static_cast<float>(kTopMargin - box.y);
    // Area edges strictly inside the crop show where areas meet.
    for (const auto& area : side.areas) {
      const int edges_x[2] = {area.px, area.px + area.cols * kScreenPx};
      const int edges_y[2] = {area.py, area.py + area.rows * kScreenPx};
      const int y0 = std::max(box.y, area.py);
      const int y1 = std::min(box.y + box.h, edges_y[1]) - 1;
      const int x0 = std::max(box.x, area.px);
      const int x1 = std::min(box.x + box.w, edges_x[1]) - 1;
      for (int ex : edges_x) {
        if (ex > box.x && ex < box.x + box.w && y0 <= y1) {
          draw.DrawLine(ox + ex, oy + y0, ox + ex, oy + y1, kSeamColor[0],
                        kSeamColor[1], kSeamColor[2], 255);
        }
      }
      for (int ey : edges_y) {
        if (ey > box.y && ey < box.y + box.h && x0 <= x1) {
          draw.DrawLine(ox + x0, oy + ey, ox + x1, oy + ey, kSeamColor[0],
                        kSeamColor[1], kSeamColor[2], 255);
        }
      }
    }
    if (highlight == "none")
      continue;
    for (const auto& d : diffs) {
      const auto& c = d.tile_changed ? kTileChangeColor : kPixelChangeColor;
      // Clip the tile to the crop so marks never spill into the margin.
      const int x0 = std::max(box.x, d.tx * kTilePx);
      const int y0 = std::max(box.y, d.ty * kTilePx);
      const int x1 = std::min(box.x + box.w, (d.tx + 1) * kTilePx);
      const int y1 = std::min(box.y + box.h, (d.ty + 1) * kTilePx);
      if (highlight == "fill") {
        draw.DrawFilledRect(ox + x0, oy + y0, x1 - x0, y1 - y0, c[0], c[1],
                            c[2], 96);
      } else {
        draw.DrawRect(ox + x0, oy + y0, x1 - x0, y1 - y0, c[0], c[1], c[2],
                      255);
      }
    }
  }
  draw.DrawLabel(panel_x[0], 8, labels[0], 255, 255, 255);
  draw.DrawLabel(panel_x[1], 8, labels[1], 255, 255, 255);

  ASSIGN_OR_RETURN(const auto png,
                   util::EncodeRgbaPng(board_w, board_h, board));
  RETURN_IF_ERROR(util::WriteBinaryFile(out_path.string(), png));

  auto write_maps = [&](const char* key, const BoardSide& side) {
    formatter.BeginArray(key);
    for (const auto& area : side.areas)
      formatter.AddArrayItem(absl::StrFormat("0x%02X", area.parent));
    formatter.EndArray();
  };
  write_maps("after_parents", after);
  write_maps("before_parents", before_side);
  formatter.AddField("before_source", before_label);
  formatter.AddField("before_gfx", before_source->gfx_source);
  formatter.AddField("after_gfx", after_source.gfx_source);
  formatter.AddField("canvas_width", after.width);
  formatter.AddField("canvas_height", after.height);
  formatter.BeginObject("crop");
  formatter.AddField("x", box.x);
  formatter.AddField("y", box.y);
  formatter.AddField("w", box.w);
  formatter.AddField("h", box.h);
  formatter.EndObject();
  formatter.AddField("board_width", board_w);
  formatter.AddField("board_height", board_h);
  formatter.AddField("highlight", highlight);
  formatter.AddField("changed_tile_count", tile_changes);
  formatter.AddField("pixel_only_tile_count", pixel_only);
  formatter.AddField("changes_truncated", tile_changes > max_changes);
  // Same shape as overworld-set-tiles --changes, addressed to the before
  // maps: applying it to the before source turns those tiles into the after
  // tiles (with --before-maps, that copies the after tiles into those maps).
  formatter.BeginArray("changes");
  int listed = 0;
  for (const auto& d : diffs) {
    if (!d.tile_changed || listed >= max_changes)
      continue;
    const auto& a = after.tiles[static_cast<size_t>(d.ty) * tiles_w + d.tx];
    const auto& b =
        before_side.tiles[static_cast<size_t>(d.ty) * tiles_w + d.tx];
    formatter.BeginObject();
    formatter.AddField("map", absl::StrFormat("0x%02X", b.parent));
    formatter.AddField("x", b.area_x);
    formatter.AddField("y", b.area_y);
    formatter.AddField("before", absl::StrFormat("0x%04X", b.tile16));
    formatter.AddField("after", absl::StrFormat("0x%04X", a.tile16));
    formatter.EndObject();
    ++listed;
  }
  formatter.EndArray();
  formatter.AddField("png", "written");
  formatter.AddField("png_path", out_path.string());
  return absl::OkStatus();
}

}  // namespace handlers
}  // namespace cli
}  // namespace yaze
